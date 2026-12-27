/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2012-2016 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel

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

#include "precompiled.h"
#pragma hdrstop

#include "Common_local.h"
#include "Prefetch.h"
#include "../renderer/Image.h"
#include "../sys/DeviceManager.h"
#include "../imgui/SystemOptionsPanel.h"
#if defined( USE_SOUND_MIXER )
#include "../tools/imgui/soundeditor/SoundEditor.h"	//puncho - DLE r3 (AXDLEBR-5, -8): the sound editor's frame boundary
#endif
#include <atomic>
#include <math.h>
#if defined(_WIN32)
	#if defined(_MSC_VER)
		#pragma warning( push )
		#pragma warning( disable : 4091 )
	#endif
	#include <dbghelp.h>
	#if defined(_MSC_VER)
		#pragma warning( pop )
	#endif
#else
	#include <errno.h>
	#include <time.h>
#endif

// System Options panel ( 2026-11-26 ): the panel writes cvars from Draw, which runs in the game thread beside the
// render backend when com_smp is on; while it is open the frame runs synchronously, as it does for the editors. Chosen
// once a frame, because the three places that act on it must agree and the panel can close inside Draw
static bool frameSynchronous = true;

// RB begin
#if defined(USE_DOOMCLASSIC)
	#include "../../doomclassic/doom/doomlib.h"
	#include "../../doomclassic/doom/globaldata.h"
#endif
// RB end

/*

New for tech4x:

Unlike previous SMP work, the actual GPU command drawing is done in the main thread, which avoids the
OpenGL problems with needing windows to be created by the same thread that creates the context, as well
as the issues with passing context ownership back and forth on the 360.

The game tic and the generation of the draw command list is now run in a separate thread, and overlapped
with the interpretation of the previous draw command list.

While the game tic should be nicely contained, the draw command generation winds through the user interface
code, and is potentially hazardous.  For now, the overlap will be restricted to the renderer back end,
which should also be nicely contained.

*/
#define DEFAULT_FIXED_TIC "0"
#define DEFAULT_NO_SLEEP "0"

idCVar com_deltaTimeClamp( "com_deltaTimeClamp", "50", CVAR_INTEGER, "don't process more than this time in a single frame" );

idCVar com_fixedTic( "com_fixedTic", DEFAULT_FIXED_TIC, CVAR_BOOL, "run a single game frame per render frame" );
idCVar com_noSleep( "com_noSleep", DEFAULT_NO_SLEEP, CVAR_BOOL, "don't sleep if the game is running too fast" );
idCVar com_smp( "com_smp", "1", CVAR_BOOL | CVAR_SYSTEM | CVAR_NOCHEAT, "run the game and draw code in a separate thread" );
idCVar com_skipGameDraw( "com_skipGameDraw", "0", CVAR_SYSTEM | CVAR_BOOL, "" );

idCVar com_sleepGame( "com_sleepGame", "0", CVAR_SYSTEM | CVAR_INTEGER, "intentionally add a sleep in the game time" );
idCVar com_sleepDraw( "com_sleepDraw", "0", CVAR_SYSTEM | CVAR_INTEGER, "intentionally add a sleep in the draw time" );
idCVar com_sleepRender( "com_sleepRender", "0", CVAR_SYSTEM | CVAR_INTEGER, "intentionally add a sleep in the render time" );

idCVar net_drawDebugHud( "net_drawDebugHud", "0", CVAR_SYSTEM | CVAR_INTEGER, "0 = None, 1 = Hud 1, 2 = Hud 2, 3 = Snapshots" );

idCVar timescale( "timescale", "1", CVAR_SYSTEM | CVAR_FLOAT, "Number of game frames to run per render frame", 0.001f, 100.0f );

// WP-RR8 (T1.12): Always-armed per-frame hitch counter-delta autopsy threshold.
idCVar com_hitchThresholdMs( "com_hitchThresholdMs", "40.0", CVAR_SYSTEM | CVAR_FLOAT | CVAR_NOCHEAT, "Log counter-delta autopsy whenever a frame exceeds this duration in ms (0 = off)" );

extern idCVar r_vrrPacing;
extern idCVar r_swapInterval;
extern glconfig_t glConfig;
extern DeviceManager* deviceManager;

extern idCVar com_transitionOverlayMs;	// Common_load.cpp

/*
================================================================================================

	WP-RR8 (T1.4): Sub-Millisecond High-Resolution Frame Pacer Timer

================================================================================================
*/

static const double PACER_SPIN_LEAD_US = 600.0; // Sleep until deadline - 0.6 ms, then spin finish.

#if defined(_WIN32)
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
	#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

static HANDLE	g_pacerWaitableTimer = NULL;
static bool		g_pacerTimerInitialized = false;

static HANDLE GetPacerWaitableTimer()
{
	if( !g_pacerTimerInitialized )
	{
		g_pacerTimerInitialized = true;
		g_pacerWaitableTimer = CreateWaitableTimerExW( NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS );
		if( g_pacerWaitableTimer == NULL )
		{
			g_pacerWaitableTimer = CreateWaitableTimerExW( NULL, NULL, 0, TIMER_ALL_ACCESS );
		}
	}
	return g_pacerWaitableTimer;
}

void ShutdownFramePacer()
{
	if( g_pacerWaitableTimer != NULL )
	{
		CloseHandle( g_pacerWaitableTimer );
		g_pacerWaitableTimer = NULL;
	}
	g_pacerTimerInitialized = false;
}

static void PacerSleepUntilUs( uint64 targetUs )
{
	const uint64 nowUs = Sys_Microseconds();
	if( nowUs >= targetUs )
	{
		return;
	}
	const double remUs = ( double )( targetUs - nowUs );
	if( remUs > PACER_SPIN_LEAD_US + 100.0 )
	{
		HANDLE timer = GetPacerWaitableTimer();
		const double sleepUs = remUs - PACER_SPIN_LEAD_US;
		if( timer != NULL )
		{
			LARGE_INTEGER dueTime;
			dueTime.QuadPart = -( LONGLONG )( sleepUs * 10.0 );
			if( dueTime.QuadPart < 0 && SetWaitableTimer( timer, &dueTime, 0, NULL, NULL, FALSE ) )
			{
				WaitForSingleObject( timer, INFINITE );
			}
		}
		else if( sleepUs >= 1500.0 )
		{
			Sys_Sleep( ( int )( ( sleepUs - 1000.0 ) / 1000.0 ) );
		}
	}
	while( Sys_Microseconds() < targetUs )
	{
		YieldProcessor();
	}
}
#else
void ShutdownFramePacer()
{
}

static void PacerSleepUntilUs( uint64 targetUs )
{
	const uint64 nowUs = Sys_Microseconds();
	if( nowUs >= targetUs )
	{
		return;
	}
	const double remUs = ( double )( targetUs - nowUs );
	if( remUs > PACER_SPIN_LEAD_US + 100.0 )
	{
		const uint64 sleepUs = ( uint64 )( remUs - PACER_SPIN_LEAD_US );
		struct timespec req;
		req.tv_sec = ( time_t )( sleepUs / 1000000ULL );
		req.tv_nsec = ( long )( ( sleepUs % 1000000ULL ) * 1000ULL );
		struct timespec rem = {};
		while( nanosleep( &req, &rem ) == -1 && errno == EINTR )
		{
			req = rem;
		}
	}
	while( Sys_Microseconds() < targetUs )
	{
#if defined( __x86_64__ ) || defined( __i386__ )
		__asm__ volatile( "pause" ::: "memory" );
#elif defined( __aarch64__ ) || defined( __arm__ )
		__asm__ volatile( "yield" ::: "memory" );
#else
		Sys_Yield();
#endif
	}
}
#endif

/*
================================================================================================

	WP-RR8 (T1.12): Always-Armed Hitch Counter-Delta Autopsy & >5 s Render Stall Watchdog

================================================================================================
*/

struct hitchFrameSnapshot_t
{
	uint64	frameEndUs;
	uint64	pipelineCompiles;
	uint64	pipelineCompileUs;
	uint64	imageLoadBytes;
	uint64	vmaAllocs;
	uint64	gpuTexAllocs;
	uint64	frontendJobWaitUs;
	uint64	swapAcquireUs;
	uint64	ssrRtUs;
	uint64	rbCmdsUs;
	uint64	presentUs;
	uint64	cinematicUs;
	uint64	bakeCount;
	bool	mapSpawned;
	bool	activeApp;
	bool	frameSynchronous;
	int		frameNumber;
	int		graceFrames;
	bool	valid;
};

static hitchFrameSnapshot_t g_hitchSnap = {};

static std::atomic<uint64>	g_drawGameUs( 0 );
static std::atomic<uint64>	g_drawImGuiUs( 0 );
static std::atomic<uint64>	g_drawConsoleUs( 0 );

static std::atomic<int>		g_wdPhase( 0 );			// 0 = idle, 1 = SwapCommandBuffers/Present, 2 = RenderCommandBuffers/GPU
static std::atomic<uint64>	g_wdEnterUs( 0 );
static std::atomic<uint32>	g_wdHeartbeat( 0 );
static std::atomic<bool>	g_wdStop( false );
static std::atomic<bool>	g_wdReportReady( false );

struct scopedRenderWatchdogPhase_t
{
	explicit scopedRenderWatchdogPhase_t( int phase )
	{
		g_wdEnterUs.store( Sys_Microseconds(), std::memory_order_relaxed );
		g_wdHeartbeat.fetch_add( 1, std::memory_order_relaxed );
		g_wdPhase.store( phase, std::memory_order_release );
	}
	~scopedRenderWatchdogPhase_t()
	{
		g_wdPhase.store( 0, std::memory_order_release );
		g_wdHeartbeat.fetch_add( 1, std::memory_order_relaxed );
	}
};

#if defined(_WIN32)
static const uint64	RENDER_WATCHDOG_STALL_US = 5000000ULL;
static const uint64	RENDER_WATCHDOG_REPEAT_US = 30000000ULL;
static const int	RENDER_WATCHDOG_MAX_FRAMES = 32;

static HANDLE		g_wdThread = NULL;
static HANDLE		g_wdWakeEvent = NULL;
static HANDLE		g_wdMainThread = NULL;
static HANDLE		g_wdGameThread = NULL;
static bool			g_wdStarted = false;
static bool			g_wdSymInitialized = false;
static char			g_wdReportBuf[4096];

static const SIZE_T	RENDER_WATCHDOG_STACK_SNAP_BYTES = 16384;

#if defined(_M_X64) || defined(_M_AMD64)
static SIZE_T CopyStackSnapshotSafe( DWORD64 rsp, BYTE* dst, SIZE_T maxBytes )
{
	if( rsp < 0x10000ULL || dst == NULL || maxBytes == 0 )
	{
		return 0;
	}
	static const DWORD kReadableProtect = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY
										  | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
	SIZE_T copied = 0;
	PVOID stackAllocBase = NULL;
	while( copied < maxBytes )
	{
		const DWORD64 addr = rsp + copied;
		if( addr < rsp )
		{
			break;
		}
		MEMORY_BASIC_INFORMATION mbi = {};
		if( VirtualQuery( reinterpret_cast<LPCVOID>( static_cast<uintptr_t>( addr ) ), &mbi, sizeof( mbi ) ) == 0 )
		{
			break;
		}
		if( copied == 0 )
		{
			stackAllocBase = mbi.AllocationBase;
			if( stackAllocBase == NULL )
			{
				break;
			}
		}
		else if( mbi.AllocationBase != stackAllocBase )
		{
			break;
		}
		if( mbi.State != MEM_COMMIT
				|| ( mbi.Protect & ( PAGE_NOACCESS | PAGE_GUARD ) ) != 0
				|| ( mbi.Protect & kReadableProtect ) == 0 )
		{
			break;
		}
		const DWORD64 regionBase = static_cast<DWORD64>( reinterpret_cast<uintptr_t>( mbi.BaseAddress ) );
		const DWORD64 regionEnd = regionBase + static_cast<DWORD64>( mbi.RegionSize );
		if( regionEnd <= addr )
		{
			break;
		}
		const DWORD64 avail = regionEnd - addr;
		const SIZE_T rem = maxBytes - copied;
		const SIZE_T chunk = ( avail < static_cast<DWORD64>( rem ) ) ? static_cast<SIZE_T>( avail ) : rem;
		if( chunk == 0 )
		{
			break;
		}
		memcpy( dst + copied, reinterpret_cast<const void*>( static_cast<uintptr_t>( addr ) ), chunk );
		copied += chunk;
	}
	return copied;
}

static void RemapContextStackPtrs( CONTEXT& ctx, DWORD64 rangeStart, DWORD64 rangeEnd, intptr_t delta )
{
	auto remap = [rangeStart, rangeEnd, delta]( DWORD64& reg )
	{
		if( reg >= rangeStart && reg <= rangeEnd )
		{
			reg = static_cast<DWORD64>( static_cast<intptr_t>( reg ) + delta );
		}
	};
	remap( ctx.Rax );
	remap( ctx.Rcx );
	remap( ctx.Rdx );
	remap( ctx.Rbx );
	remap( ctx.Rsp );
	remap( ctx.Rbp );
	remap( ctx.Rsi );
	remap( ctx.Rdi );
	remap( ctx.R8 );
	remap( ctx.R9 );
	remap( ctx.R10 );
	remap( ctx.R11 );
	remap( ctx.R12 );
	remap( ctx.R13 );
	remap( ctx.R14 );
	remap( ctx.R15 );
}

static int UnwindContextFromSnapshotX64( CONTEXT* ctx, const BYTE* stackBuf, SIZE_T copiedBytes, DWORD64 origRsp, DWORD64* outPcs, int maxFrames )
{
	int count = 0;
	const DWORD64 snapStart = static_cast<DWORD64>( reinterpret_cast<uintptr_t>( stackBuf ) );
	const DWORD64 snapEnd = snapStart + static_cast<DWORD64>( copiedBytes );
	const intptr_t toSnapDelta = static_cast<intptr_t>( snapStart ) - static_cast<intptr_t>( origRsp );
#if defined(_MSC_VER)
	__try
#endif
	{
		while( count < maxFrames && ctx->Rip != 0 )
		{
			outPcs[count++] = ctx->Rip;

			const DWORD64 prevRip = ctx->Rip;
			const DWORD64 prevRsp = ctx->Rsp;
			if( copiedBytes < sizeof( DWORD64 ) || ctx->Rsp < origRsp || ctx->Rsp >= origRsp + copiedBytes )
			{
				break;
			}

			DWORD64 imageBase = 0;
			PRUNTIME_FUNCTION func = RtlLookupFunctionEntry( ctx->Rip, &imageBase, NULL );
			if( func != NULL )
			{
				CONTEXT stepCtx = *ctx;
				RemapContextStackPtrs( stepCtx, origRsp, origRsp + copiedBytes, toSnapDelta );
				const DWORD64 prevStepRsp = stepCtx.Rsp;

				PVOID handlerData = NULL;
				DWORD64 establisherFrame = 0;
				RtlVirtualUnwind( UNW_FLAG_NHANDLER, imageBase, stepCtx.Rip, func, &stepCtx, &handlerData, &establisherFrame, NULL );

				if( stepCtx.Rsp < prevStepRsp || stepCtx.Rsp > snapEnd )
				{
					break;
				}
				RemapContextStackPtrs( stepCtx, snapStart, snapEnd, -toSnapDelta );
				*ctx = stepCtx;
			}
			else
			{
				if( ( ctx->Rsp & 0x7ULL ) != 0 || ctx->Rsp + sizeof( DWORD64 ) > origRsp + copiedBytes )
				{
					break;
				}
				DWORD64 retAddr = 0;
				memcpy( &retAddr, stackBuf + static_cast<SIZE_T>( ctx->Rsp - origRsp ), sizeof( DWORD64 ) );
				ctx->Rip = retAddr;
				ctx->Rsp += sizeof( DWORD64 );
			}

			if( ctx->Rip == prevRip && ctx->Rsp == prevRsp )
			{
				break;
			}
		}
	}
#if defined(_MSC_VER)
	__except( EXCEPTION_EXECUTE_HANDLER )
	{
	}
#endif
	return count;
}
#endif

static int CaptureSuspendedThreadStack( HANDLE hThread, DWORD64* outPcs, int maxFrames )
{
	if( hThread == NULL || maxFrames <= 0 )
	{
		return 0;
	}

	// P0-3: While target thread is suspended, ONLY capture CONTEXT and a bounded raw stack
	// snapshot, then ResumeThread() IMMEDIATELY so RtlLookupFunctionEntry / RtlVirtualUnwind
	// never touch loader or symbol locks while any thread is suspended.
	CONTEXT ctx = {};
	ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
	bool gotContext = false;
#if defined(_M_X64) || defined(_M_AMD64)
	BYTE stackSnapshot[RENDER_WATCHDOG_STACK_SNAP_BYTES];
	SIZE_T copiedBytes = 0;
	DWORD64 origRsp = 0;
#endif

	if( SuspendThread( hThread ) != ( DWORD )-1 )
	{
		if( GetThreadContext( hThread, &ctx ) )
		{
			gotContext = true;
#if defined(_M_X64) || defined(_M_AMD64)
			origRsp = ctx.Rsp;
			copiedBytes = CopyStackSnapshotSafe( origRsp, stackSnapshot, sizeof( stackSnapshot ) );
#endif
		}
		ResumeThread( hThread );
	}

	if( !gotContext )
	{
		return 0;
	}

#if defined(_M_X64) || defined(_M_AMD64)
	return UnwindContextFromSnapshotX64( &ctx, stackSnapshot, copiedBytes, origRsp, outPcs, maxFrames );
#else
	outPcs[0] = ( DWORD64 )ctx.Eip;
	return 1;
#endif
}

static void WatchdogAppendFmt( char* dst, int dstSize, int& used, const char* fmt, ... )
{
	if( dst == NULL || dstSize <= 1 || used < 0 || used >= dstSize - 1 )
	{
		return;
	}
	va_list args;
	va_start( args, fmt );
	const int written = vsnprintf( dst + used, static_cast<size_t>( dstSize - used ), fmt, args );
	va_end( args );
	if( written > 0 )
	{
		if( written >= dstSize - used )
		{
			used = dstSize - 1;
		}
		else
		{
			used += written;
		}
	}
	dst[dstSize - 1] = '\0';
}

static void AppendSymbolizedStack( char* dst, int dstSize, int& used, const char* label, const DWORD64* pcs, int count )
{
	if( used >= dstSize - 1 )
	{
		return;
	}
	WatchdogAppendFmt( dst, dstSize, used, "  [%s stack (%d frames)]\n", label, count );

	HANDLE proc = GetCurrentProcess();
	BYTE symStorage[sizeof( SYMBOL_INFO ) + 256];
	SYMBOL_INFO* sym = reinterpret_cast< SYMBOL_INFO* >( symStorage );

	for( int i = 0; i < count && used < dstSize - 1; i++ )
	{
		memset( sym, 0, sizeof( SYMBOL_INFO ) );
		sym->SizeOfStruct = sizeof( SYMBOL_INFO );
		sym->MaxNameLen = 255;

		DWORD64 disp = 0;
		const char* symName = "<unknown>";
		if( g_wdSymInitialized && SymFromAddr( proc, pcs[i], &disp, sym ) )
		{
			symName = sym->Name;
		}

		IMAGEHLP_LINE64 line = {};
		line.SizeOfStruct = sizeof( IMAGEHLP_LINE64 );
		DWORD lineDisp = 0;
		if( g_wdSymInitialized && SymGetLineFromAddr64( proc, pcs[i], &lineDisp, &line ) && line.FileName != NULL )
		{
			WatchdogAppendFmt( dst, dstSize, used, "    #%02d 0x%016llx %s+0x%llx (%s:%lu)\n",
							   i, ( unsigned long long )pcs[i], symName, ( unsigned long long )disp, line.FileName, ( unsigned long )line.LineNumber );
		}
		else
		{
			WatchdogAppendFmt( dst, dstSize, used, "    #%02d 0x%016llx %s+0x%llx\n",
							   i, ( unsigned long long )pcs[i], symName, ( unsigned long long )disp );
		}
	}
}

static DWORD WINAPI RenderWatchdogThreadProc( LPVOID )
{
	uint32 lastReportedHb = 0;
	uint64 lastReportUs = 0;

	while( !g_wdStop.load( std::memory_order_acquire ) )
	{
		WaitForSingleObject( g_wdWakeEvent, 500 );
		if( g_wdStop.load( std::memory_order_acquire ) )
		{
			break;
		}
		if( IsDebuggerPresent() )
		{
			continue;
		}

		const int phase = g_wdPhase.load( std::memory_order_acquire );
		if( phase == 0 )
		{
			lastReportedHb = 0;
			lastReportUs = 0;
			continue;
		}

		const uint32 hb = g_wdHeartbeat.load( std::memory_order_acquire );
		const uint64 enterUs = g_wdEnterUs.load( std::memory_order_relaxed );
		const uint64 nowUs = Sys_Microseconds();
		if( enterUs == 0 || nowUs <= enterUs || ( nowUs - enterUs ) < RENDER_WATCHDOG_STALL_US )
		{
			continue;
		}

		// Re-check phase/heartbeat to avoid capturing a call that already exited.
		if( g_wdPhase.load( std::memory_order_acquire ) != phase || g_wdHeartbeat.load( std::memory_order_acquire ) != hb )
		{
			continue;
		}

		if( hb == lastReportedHb && lastReportUs != 0 && ( nowUs - lastReportUs ) < RENDER_WATCHDOG_REPEAT_US )
		{
			continue;
		}

		// Step 1: Capture CONTEXT + raw stack snapshot while suspended, then unwind AFTER ResumeThread.
		DWORD64 mainPcs[RENDER_WATCHDOG_MAX_FRAMES] = {};
		DWORD64 gamePcs[RENDER_WATCHDOG_MAX_FRAMES] = {};
		const int mainCount = CaptureSuspendedThreadStack( g_wdMainThread, mainPcs, RENDER_WATCHDOG_MAX_FRAMES );
		const int gameCount = CaptureSuspendedThreadStack( g_wdGameThread, gamePcs, RENDER_WATCHDOG_MAX_FRAMES );

		// Step 2: Symbolize AFTER all threads have resumed.
		if( !g_wdSymInitialized )
		{
			SymSetOptions( SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES );
			g_wdSymInitialized = ( SymInitialize( GetCurrentProcess(), NULL, TRUE ) != FALSE );
		}

		char localReport[4096];
		localReport[0] = '\0';
		const char* phaseName = ( phase == 1 ) ? "SwapCommandBuffers/Present" : "RenderCommandBuffers/GPU";
		const double stallSec = ( double )( nowUs - enterUs ) * 1e-6;
		int used = 0;
		WatchdogAppendFmt( localReport, ( int )sizeof( localReport ), used,
						   "RENDER WATCHDOG: Main/Render thread stalled %.2fs in %s (frame=%d)\n",
						   stallSec, phaseName, idLib::frameNumber );
		AppendSymbolizedStack( localReport, ( int )sizeof( localReport ), used, "Main/Render", mainPcs, mainCount );
		if( gameCount > 0 )
		{
			AppendSymbolizedStack( localReport, ( int )sizeof( localReport ), used, "Game/Draw", gamePcs, gameCount );
		}

		OutputDebugStringA( localReport );
		fputs( localReport, stderr );
		fflush( stderr );

		if( !g_wdReportReady.load( std::memory_order_acquire ) )
		{
			const size_t copyLen = ( used > 0 && ( size_t )used < sizeof( g_wdReportBuf ) ) ? ( size_t )used : ( sizeof( g_wdReportBuf ) - 1 );
			memcpy( g_wdReportBuf, localReport, copyLen );
			g_wdReportBuf[copyLen] = '\0';
			g_wdReportReady.store( true, std::memory_order_release );
		}

		lastReportedHb = hb;
		lastReportUs = nowUs;
	}
	return 0;
}

static void EnsureRenderWatchdogStarted( uintptr_t gameThreadHandle )
{
	if( g_wdStarted )
	{
		return;
	}
	g_wdStarted = true;
	g_wdStop.store( false, std::memory_order_release );
	g_wdWakeEvent = CreateEvent( NULL, TRUE, FALSE, NULL );
	if( g_wdWakeEvent == NULL )
	{
		g_wdStarted = false;
		return;
	}
	HANDLE proc = GetCurrentProcess();
	const DWORD access = THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION;
	DuplicateHandle( proc, GetCurrentThread(), proc, &g_wdMainThread, access, FALSE, 0 );
	if( gameThreadHandle != 0 )
	{
		DuplicateHandle( proc, ( HANDLE )gameThreadHandle, proc, &g_wdGameThread, access, FALSE, 0 );
	}
	// P0-3: Use standard 1 MB stack so dbghelp.dll SymInitialize/SymFromAddr and stack snapshots never overflow.
	g_wdThread = CreateThread( NULL, 0, RenderWatchdogThreadProc, NULL, 0, NULL );
}

static void FlushRenderWatchdogReport()
{
	if( g_wdReportReady.load( std::memory_order_acquire ) )
	{
		common->Warning( "%s", g_wdReportBuf );
		g_wdReportReady.store( false, std::memory_order_release );
	}
}

void ShutdownRenderWatchdog()
{
	if( !g_wdStarted )
	{
		return;
	}
	g_wdPhase.store( 0, std::memory_order_release );
	g_wdStop.store( true, std::memory_order_release );
	if( g_wdWakeEvent != NULL )
	{
		SetEvent( g_wdWakeEvent );
	}
	if( g_wdThread != NULL )
	{
		const DWORD waitRes = WaitForSingleObject( g_wdThread, 5000 );
		if( waitRes != WAIT_OBJECT_0 )
		{
			// P0-3: Watchdog thread did not exit in time; keep handles and dbghelp state alive to avoid UAF.
			g_wdStarted = false;
			return;
		}
		CloseHandle( g_wdThread );
		g_wdThread = NULL;
	}
	if( g_wdWakeEvent != NULL )
	{
		CloseHandle( g_wdWakeEvent );
		g_wdWakeEvent = NULL;
	}
	if( g_wdMainThread != NULL )
	{
		CloseHandle( g_wdMainThread );
		g_wdMainThread = NULL;
	}
	if( g_wdGameThread != NULL )
	{
		CloseHandle( g_wdGameThread );
		g_wdGameThread = NULL;
	}
	if( g_wdSymInitialized )
	{
		SymCleanup( GetCurrentProcess() );
		g_wdSymInitialized = false;
	}
	g_wdStarted = false;
}
#else
static void EnsureRenderWatchdogStarted( uintptr_t ) {}
static void FlushRenderWatchdogReport() {}
void ShutdownRenderWatchdog() {}
#endif


//puncho - P2b.0.1g: NOCHEAT, as a cvar without it is a cheat that every multiplayer map load resets
// (ResetFlaggedVariables( CVAR_CHEAT )): mid-way through a loopback gate's logs, before a joiner's gate lines
idCVar com_gateLines( "com_gateLines", "0", CVAR_SYSTEM | CVAR_BOOL | CVAR_NOCHEAT, "print the gate lines to the console" );
idCVar com_gateTimingLog( "com_gateTimingLog", "", CVAR_SYSTEM | CVAR_NOCHEAT, "write per-frame timing to gatetiming/<plain name>.csv" );
static idFile* gateTimingFile;
static char gateTimingName[128];
static char gateTimingBuffer[65536];
static int gateTimingUsed;
static int gateTimingFlushTime;

/*
========================
CloseGateTimingLog

Writes the buffered tail and closes; also called from idCommonLocal::CloseLogFile.
========================
*/
void CloseGateTimingLog()
{
	if( gateTimingFile != NULL )
	{
		gateTimingFile->Write( gateTimingBuffer, gateTimingUsed );
		fileSystem->CloseFile( gateTimingFile );
		gateTimingFile = NULL;
		common->Printf( "gate timing CSV closed: %s\n", gateTimingName );
	}
	gateTimingName[0] = 0;
	gateTimingUsed = 0;
}

/*
========================
LogGateTiming

One row per frame of DrawFPS's timing arithmetic (Console.cpp) and nothing else. The same
code is patched into every binary a gate compares, so it must cost the same in each; it
runs on the main thread after WaitForThread, before mainFrameTiming takes this frame, so
the game columns are the previous frame's (as on the HUD) while tics is this frame's.
usRB/usGPU are the last swap's (an out-of-sequence UpdateScreen re-latches them).
========================
*/
static void LogGateTiming( int tics )
{
	// registration and every Set mark the cvar modified, so the default costs two inline tests
	if( gateTimingFile == NULL && !com_gateTimingLog.IsModified() )
	{
		return;
	}
	com_gateTimingLog.ClearModified();
	const char* name = com_gateTimingLog.GetString();
	if( idStr::Cmp( name, gateTimingName ) )
	{
		CloseGateTimingLog();
		if( name[0] )
		{
			// ValidDiagnosticName's rule, carried here because the base binary lacks it
			bool plain = strlen( name ) < sizeof( gateTimingName );
			for( const char* p = name; plain && *p; p++ )
			{
				plain = ( *p >= 'a' && *p <= 'z' ) || ( *p >= 'A' && *p <= 'Z' ) || ( *p >= '0' && *p <= '9' ) || *p == '_' || *p == '-';
			}
			if( !plain )
			{
				common->Warning( "com_gateTimingLog requires a plain name" );
				com_gateTimingLog.SetString( "" );
				return;
			}
			char path[160];
			idStr::snPrintf( path, sizeof( path ), "gatetiming/%s.csv", name );
			gateTimingFile = fileSystem->OpenFileWrite( path, "fs_savepath" );
			if( gateTimingFile == NULL )
			{
				com_gateTimingLog.SetString( "" );
				return;
			}
			idStr::Copynz( gateTimingName, name, sizeof( gateTimingName ) );
			// into the buffer, not idFile::Printf, which allocates and writes \r\n
			gateTimingUsed = idStr::snPrintf( gateTimingBuffer, sizeof( gateTimingBuffer ), "frame,ms,tics,usFrameBusy,usFrameIdle,usGameRF,usGame,usRF,usRB,usGPU\n" );
			gateTimingFlushTime = Sys_Milliseconds();
			common->Printf( "gate timing CSV opened: %s\n", path );
		}
	}
	if( gateTimingFile == NULL )
	{
		return;
	}
	// a row is at most 183 characters
	if( gateTimingUsed + 256 > ( int )sizeof( gateTimingBuffer ) )
	{
		gateTimingFile->Write( gateTimingBuffer, gateTimingUsed );
		gateTimingUsed = 0;
	}
	// DrawFPS's arithmetic under DrawFPS's names (Console.cpp)
	const frameTiming_t& m = commonLocal.mainFrameTiming;
	const frameTiming_t& f = commonLocal.frameTiming;
	const uint64 gameThreadTotalTime = m.finishDrawTime - m.startGameTime;
	const uint64 gameThreadGameTime = m.finishGameTime - m.startGameTime;
	const uint64 gameThreadRenderTime = m.finishDrawTime - m.finishGameTime;
	const uint64 rendererBackEndTime = commonLocal.GetRendererBackEndMicroseconds();
	const uint64 rendererGPUTime = commonLocal.GetRendererGPUMicroseconds();
	const int64 frameIdleTime = int64( m.startGameTime ) - int64( m.finishSyncTime );
	const int64 frameBusyTime = int64( f.finishSyncTime ) - int64( m.startGameTime );
	const int now = Sys_Milliseconds();
	gateTimingUsed += idStr::snPrintf( gateTimingBuffer + gateTimingUsed, 256, "%d,%d,%d,%lld,%lld,%lld,%lld,%lld,%lld,%lld\n", idLib::frameNumber, now, tics, ( long long )frameBusyTime, ( long long )frameIdleTime, ( long long )gameThreadTotalTime, ( long long )gameThreadGameTime, ( long long )gameThreadRenderTime, ( long long )rendererBackEndTime, ( long long )rendererGPUTime );
	// Write without Flush: Flush is FlushFileBuffers on Windows, a disk sync inside the next frame
	if( now - gateTimingFlushTime >= 1000 )
	{
		gateTimingFile->Write( gateTimingBuffer, gateTimingUsed );
		gateTimingUsed = 0;
		gateTimingFlushTime = now;
	}
}

//puncho - P2b.0.1g: NOCHEAT, as the gate cvars above
idCVar com_mapRowsLog( "com_mapRowsLog", "", CVAR_SYSTEM | CVAR_NOCHEAT, "write per-frame MAP counters to maprows/<plain name>.csv" );
static idFile* mapRowsFile;
static char mapRowsName[128];
static char mapRowsBuffer[65536];
static int mapRowsUsed;
static int mapRowsFlushTime;
static unsigned int mapMainAllocations;

//puncho start - P0: one captured switch for the frame's diagnostic sites
idCVar com_concurrencyStats( "com_concurrencyStats", "0", CVAR_BOOL | CVAR_SYSTEM, "collect concurrency timings and avoidance input hit rates" );
static uint64 concurrencyFrameEnd, concurrencyRenderStart;
static int concurrencyEndFrame;
// Renderer Init allocates these in order: frontend (lights/models), utility bake A, utility bake B.
// The print-relay developer test frees its temporary list before this frame snapshot.
// Keep the CSV schema fixed even when opened before renderer startup or between renderer restarts.
static const int MAP_ROWS_JOBLIST_COUNT = 3;
compile_time_assert( MAP_ROWS_JOBLIST_COUNT <= MAX_JOBLISTS );
//puncho end

bool ValidDiagnosticName( const char* name )
{
	if( !name[0] || strlen( name ) >= 128 )
	{
		return false;
	}
	for( const char* p = name; *p; p++ )
	{
		if( !( ( *p >= 'a' && *p <= 'z' ) || ( *p >= 'A' && *p <= 'Z' ) ||
			( *p >= '0' && *p <= '9' ) || *p == '_' || *p == '-' ) ) { return false; }
	}
	return true;
}

void idCommonLocal::FormatMapRows( char rows[MAP_STAT_ROWS][MAP_STAT_ROW_CHARS], bool high[MAP_STAT_ROWS] ) const
{
	renderMapStats_t r = {};
	mapGameStats_t g = {};
	renderSystem->GetMapStats( r );
	if( game != NULL )
	{
		game->GetMapStats( g );
	}
	const int cap = g.skipStaticsCap;
	//puncho - static index (2R R3.3): the caps follow; the row's old text is its prefix
	idStr::snPrintf( rows[0], 256, "MAP static vtx %llu/%llu idx %llu/%llu KB frame %llu/65536 KB cap vtx %llu idx %llu KB", ( unsigned long long )( r.staticVertexBytes / 1024 ), ( unsigned long long )( r.staticVertexCapacity / 1024 ), ( unsigned long long )( r.staticIndexBytes / 1024 ), ( unsigned long long )( r.staticIndexCapacity / 1024 ), ( unsigned long long )( r.frameBytes / 1024 ), ( unsigned long long )( r.staticVertexCap / 1024 ), ( unsigned long long )( r.staticIndexCap / 1024 ) );
	idStr::snPrintf( rows[1], 256, "MAP handles entities %d/%d lights %d/%d probes %d/%d interactions %llu KB %dx%d", r.entityDefs, r.entityCapacity, r.lightDefs, r.lightCapacity, r.envprobeDefs, r.probeCapacity, ( unsigned long long )( r.interactionBytes / 1024 ), r.interactionWidth, r.interactionHeight );
	idStr::snPrintf( rows[2], 256, "MAP world areas %d portals %d/20800 pvs %llu KB %d ms lightgrid %llu KB", r.areas, r.portals, ( unsigned long long )( g.pvsBytes / 1024 ), g.pvsMilliseconds, ( unsigned long long )( r.lightGridBytes / 1024 ) );
	idStr::snPrintf( rows[3], 256, "MAP game entities %d/%d active %d nonrep %d/%d cm %d/%d statics %d/%d", g.entities, g.entityCapacity, g.activeEntities, g.nonReplicated, g.nonReplicatedCapacity, g.cmModels, g.cmModelsCap, g.skipStatics, cap );	//puncho - R1.3: display the ordinary collision capacity reported by the manager
	idStr::snPrintf( rows[4], 256, "MAP clip/tic trans %u rot %u motion %u cont %u contacts %u gathers %u cand %u rmt %u us %u", g.clipTrans, g.clipRot, g.clipMotion, g.clipContents, g.clipContacts, g.clipGathers, g.clipCandidates, g.clipRmt, g.clipUs );
	idStr::snPrintf( rows[5], 256, "MAP alloc game %u/tic main %u/frame ent_hw %i refused %lld aasCache %lld KB evictions %lld saturated %lld ev_hw %d/%d ev_pass_hw %d", g.allocGameTic, mapMainAllocations, g.entityHighWater, ( long long )g.entityRefused, ( long long )( g.aasCacheBytes / 1024 ), ( long long )g.aasCacheEvictions, ( long long )g.aasTravelSaturated, g.eventHighWater, g.eventCapacity, g.eventPassHighWater );	//puncho - R1.1: display event ownership and completed-pass high waters
	if( g.recordMaps > 0 )
	{
		const int used = idStr::Length( rows[3] );
		idStr::snPrintf( rows[3] + used, 256 - used, " rec %d/%d/%d %dKB drop%d commit/apply %.2f/%.2fms corpse %d/%d", g.recordMaps, g.recordEntries, g.recordCreated, g.recordBytes / 1024, g.recordDropped, g.recordCommitUs * 0.001, g.recordApplyUs * 0.001, g.corpseLive, g.corpseEvicted );
	}
	high[0] = r.staticVertexBytes * 4 >= r.staticVertexCap * 3 || r.staticIndexBytes * 4 >= r.staticIndexCap * 3 || r.frameBytes >= 48 * 1024 * 1024;	//puncho - static index (2R R3.3): against the caps; the capacity grows
	high[1] = ( r.entityCapacity > 0 && r.entityDefs * 4 >= r.entityCapacity * 3 ) || ( r.lightCapacity > 0 && r.lightDefs * 4 >= r.lightCapacity * 3 ) || ( r.probeCapacity > 0 && r.envprobeDefs * 4 >= r.probeCapacity * 3 );
	high[2] = r.portals >= 15600;
	high[3] = ( g.entityCapacity > 0 && ( int64 )g.entities * 4 >= ( int64 )g.entityCapacity * 3 ) || ( g.nonReplicatedCapacity > 0 && ( int64 )g.nonReplicated * 4 >= ( int64 )g.nonReplicatedCapacity * 3 ) || ( g.cmModelsCap > 0 && ( int64 )g.cmModels * 4 >= ( int64 )g.cmModelsCap * 3 ) || ( cap > 0 && g.skipStatics * 4 >= cap * 3 );	//puncho - R1.3: highlight at three quarters of live capacity, never for cleared 0/0
	high[4] = high[5] = false;
}

void idCommonLocal::CloseMapRowsLog()
{
	if( mapRowsFile != NULL )
	{
		mapRowsFile->Write( mapRowsBuffer, mapRowsUsed );
		fileSystem->CloseFile( mapRowsFile );
		mapRowsFile = NULL;
		Printf( "MAP CSV closed: %s\n", mapRowsName );
	}
	mapRowsName[0] = 0;
	mapRowsUsed = 0;
}

void idCommonLocal::LogMapRows( int tics, bool concurrencyStats ) //puncho - P0
{
	const char* name = com_mapRowsLog.GetString();
	if( idStr::Cmp( name, mapRowsName ) )
	{
		CloseMapRowsLog();
		if( name[0] )
		{
			if( !ValidDiagnosticName( name ) )
			{
				Warning( "com_mapRowsLog requires a plain name" );
				com_mapRowsLog.SetString( "" );
				return;
			}
			char path[160];
			idStr::snPrintf( path, sizeof( path ), "maprows/%s.csv", name );
			mapRowsFile = fileSystem->OpenFileWrite( path, "fs_savepath" );
			if( mapRowsFile == NULL )
			{
				com_mapRowsLog.SetString( "" ); return;
			}
			idStr::Copynz( mapRowsName, name, sizeof( mapRowsName ) );
			mapRowsFile->Printf( "frame,ms,tics,usFrameBusy,usFrameIdle,usGameRF,usGame,usRF,usRB,usGPU,usMOC,views,draws,tris,shadowViews,shadowDraws,shadowTris,atlasPct,viewEntities,shadowEntities,viewLights,staticVtxKB,staticIdxKB,frameKB,entityDefs,lightDefs,envprobeDefs,interactionKB,areas,portals,pvsKB,lightGridKB,entities,activeEntities,nonReplicated,cmModels,cmModelsCap,clipTrans,clipRot,clipMotion,clipContents,clipContacts,clipGathers,clipCandidates,clipUs,allocGameTic,allocMainFrame,probesConsidered,drawSurfs,drawSurfsClamped,atlasFailed,lightRefsWalked,contactedCapHits,skipStatics,usFindView,usAddLights,cullDistEntities,cullPixelEntities,cullLights,fadedLights,cullShadowSkips,lightRefsWalkedMax,gatherAreas,gatherMismatch,lodEntities1,lodEntities2,lodEntities3,lodTrisSaved,lodSwitches,lodThrash,lodCacheBuilds,mocOccluderTris,mocSkippedSize,mocSkippedBudget,mocSpotTests,mocSpotCulls,viewEntsUnder4px,viewEntsUnder16px,viewEntsBeyond8k,ent_highWater,ent_refused,spawnStaticsSkipped,aasCacheBytes,aasCacheEvictions,aasTravelSaturated,bud_debris_live,bud_debris_evicted,bud_debris_refused,bud_fx_live,bud_fx_evicted,bud_fx_refused,bud_item_live,bud_item_evicted,bud_item_refused,bud_gib_live,bud_gib_evicted,bud_gib_refused,itab_mode,itab_entries,itab_capacity,itab_maxProbe,itab_mismatches,itab_lateInserts,gai_ms,rec_maps,rec_entries,rec_created,rec_bytes,rec_dropped,rec_commitUs,rec_applyUs,corpse_live,corpse_evicted,dg_transitions,dg_refused,dg_inhibited,dg_prefetches,md5Skins" );	//puncho - R1.3: log ordinary capacity immediately after the loaded count
			//puncho start - P0: preserve every existing column, then the frozen backend/shadow contract
			for( int pass = 0; pass < BP_COUNT; pass++ )
			{
				mapRowsFile->Printf( ",bpUs_%s,bpDraws_%s", backendPassNames[pass], backendPassNames[pass] );
			}
			mapRowsFile->Printf( ",shSidePairs,shSideTotal,shSide1,shSide2,shSide3,shSide4,shSide5,shSide6,avoidDue,avoidEnrolled,avoidHits,avoidMisses,avoidUnenrolled,usTic,usThink,usEvents,usMainTail" );
			for( int i = 0; i < MAP_ROWS_JOBLIST_COUNT; i++ )
			{
				mapRowsFile->Printf( ",jl%i_execUs,jl%i_wallUs,jl%i_waitUs,jl%i_jobs,jl%i_submits", i, i, i, i, i );
			}
			// track F ( F7a ): the model jobs' wall time and pairs; the GPU times of the frame's first depth pre-pass,
			// forward pass and shadow atlas pass ( one frame old, as usGPU; a subview's, when a subview draws first, F7i O2-11 )
			mapRowsFile->Printf( ",usAddModels,surfLightPairs,gpuDepth,gpuFwd,gpuShadow" );
			// track V ( V6, rows 181, 182, 158 ): the fog's two blocks and its zones ( r_volumetricFogZones 1 ), the atlas's fog
			// counts, the fog lights, the fog portals, the frontend's fog work
			mapRowsFile->Printf( ",gpuFog,gpuFogApply,gpuFogSky,gpuFogCol,gpuFogMedia,gpuFogInject,gpuFogResolve,gpuFogInteg" );
			mapRowsFile->Printf( ",fogOnlyLights,fogOnlyTexels,fogOnlyRefused,surfaceRefused,fogLightsFroxel,fogLightsFogPass,fogUnfogged" );
			mapRowsFile->Printf( ",fogPortals,fogPortalsNoCull,usFogFE,usFogCasters,fogChangedCasters,fogRecords,fogIdle" );
			// track G: the bloom chain's GPU time and the tonemap block that contains it ( gpuToneMap
			// includes gpuBloom: only the main view is timed, the backend switches the timers off for
			// every other view )
			mapRowsFile->Printf( ",gpuBloom,gpuToneMap" );
			// TAA REPAIR: the motion-vector block and the temporal resolve ( 0 in a frame without TAA )
			mapRowsFile->Printf( ",gpuMotionVectors,gpuTAA" );
			// TRACK J ( WP-J32 ): supersampling's shrink ( 0 in a frame without a scaled view )
			mapRowsFile->Printf( ",gpuSupersample" );
			// TRACK J ( WP-J17 ): the blocks MSAA's timing reads beside the ones above ( the G-buffer's normals, the Hi-Z, SSAO,
			// the legacy lit passes, the stage passes, which hold the nested fog apply and lit translucents, the fog lights ),
			// a multisampled main view's prepass, its colour resolve, its sample count, whether it was seeded, its reflection copy
			// and its seed ( phase B; until then the last column was the depth and normals resolve )
			mapRowsFile->Printf( ",gpuGbuffer,gpuHiZ,gpuSSAO,gpuInter,gpuStages,gpuFogLights,gpuMsaaDepth,gpuMsaaResolve,msaaSamples,msaaSeed,gpuMsaaCopy,gpuMsaaSeed" );
			// ---- MS ( S-0 ) ----
			// the translucent per-light interactions ( MRB_DRAW_INTERACTIONS_TRANSLUCENT ); the opaque ones are gpuInter above
			mapRowsFile->Printf( ",gpuInteractT" );
			// TRACK K ( WP-K4 ): the reflections' depth pyramid and colour chain ( 0 without a tagged surface in view )
			mapRowsFile->Printf( ",gpuSsr" );
			// TRACK K ( WP-K5 ): the four passes apart ( gpuSsr is their sum )
			mapRowsFile->Printf( ",gpuSsrDepth,gpuSsrColor,gpuSsrTrace,gpuSsrResolve" );
			// TRACK K ( WP-K6 ): the frame's first copies of the screen into _currentRender, and the 3D views that made none
			mapRowsFile->Printf( ",sceneCopies,sceneCopiesSkipped" );
			// Stage 0 RT reflection profiling zones (r_ssrRtProfile 1)
			mapRowsFile->Printf( ",gpuSsrHiZTrace,gpuSsrRtBlas,gpuSsrRtTlas,gpuSsrRtClassify,gpuSsrRtMiss,gpuSsrRtSkin" );
			// ---- END MS ----
			mapRowsFile->Printf( "\n" );
			//puncho end
			mapRowsFlushTime = Sys_Milliseconds();
			Printf( "MAP CSV opened: %s\n", path );
		}
	}
	if( mapRowsFile == NULL )
	{
		return;
	}
	renderMapStats_t r = {};
	mapGameStats_t g = {};
	renderSystem->GetMapStats( r );
	if( game != NULL )
	{
		game->GetMapStats( g );
	}
	const int64 values[] = {
		idLib::frameNumber, Sys_Milliseconds(), tics,
		( int64 )frameTiming.finishSyncTime - ( int64 )mainFrameTiming.startGameTime,
		( int64 )mainFrameTiming.startGameTime - ( int64 )mainFrameTiming.finishSyncTime,
		( int64 )mainFrameTiming.finishDrawTime - ( int64 )mainFrameTiming.startGameTime,
		( int64 )mainFrameTiming.finishGameTime - ( int64 )mainFrameTiming.startGameTime,
		( int64 )mainFrameTiming.finishDrawTime - ( int64 )mainFrameTiming.finishGameTime,
		( int64 )GetRendererBackEndMicroseconds(), ( int64 )GetRendererGPUMicroseconds(), ( int64 )GetRendererMaskedOcclusionRasterizationMicroseconds(),
		stats_frontend.c_numViews, stats_backend.c_drawElements + stats_backend.c_shadowElements,
		( stats_backend.c_drawIndexes + stats_backend.c_shadowIndexes ) / 3,
		stats_backend.c_shadowViews, stats_backend.c_shadowElements, stats_backend.c_shadowIndexes / 3,
		( int64 )( 100.0 * stats_backend.c_shadowAtlasUsage / Square( r_shadowMapAtlasSize.GetInteger() ) ),
		stats_frontend.c_visibleViewEntities, stats_frontend.c_shadowViewEntities, stats_frontend.c_viewLights,
		( int64 )( r.staticVertexBytes / 1024 ), ( int64 )( r.staticIndexBytes / 1024 ), ( int64 )( r.frameBytes / 1024 ),
		r.entityDefs, r.lightDefs, r.envprobeDefs, ( int64 )( r.interactionBytes / 1024 ), r.areas, r.portals,
		( int64 )( g.pvsBytes / 1024 ), ( int64 )( r.lightGridBytes / 1024 ), g.entities, g.activeEntities, g.nonReplicated, g.cmModels, g.cmModelsCap,	//puncho - R1.3: keep the capacity value aligned with its CSV header
		g.clipTrans, g.clipRot, g.clipMotion, g.clipContents, g.clipContacts, g.clipGathers, g.clipCandidates, g.clipUs, g.allocGameTic, mapMainAllocations,
		stats_frontend.c_probesConsidered, stats_frontend.c_drawSurfs, stats_frontend.c_drawSurfsClamped, stats_backend.c_shadowAtlasFailed,
		stats_frontend.c_lightRefsWalked, stats_frontend.c_contactedCapHits, g.skipStatics,
		( int64 )stats_frontend.usFindView, ( int64 )stats_frontend.usAddLights,
		stats_frontend.c_cullDistEntities,
		stats_frontend.c_cullPixelEntities,
		stats_frontend.c_cullLights,
		stats_frontend.c_fadedLights,
		stats_frontend.c_cullShadowSkips,
		stats_frontend.c_lightRefsWalkedMax,
		stats_frontend.c_gatherAreas,
		stats_frontend.c_gatherMismatch,
		stats_frontend.c_lodEntities1,
		stats_frontend.c_lodEntities2,
		stats_frontend.c_lodEntities3,
		stats_frontend.c_lodTrisSaved,
		stats_frontend.c_lodSwitches,
		stats_frontend.c_lodThrash,
		stats_frontend.c_lodCacheBuilds,
		stats_frontend.c_mocOccluderTris,
		stats_frontend.c_mocSkippedSize,
		stats_frontend.c_mocSkippedBudget,
		stats_frontend.c_mocSpotTests,
		stats_frontend.c_mocSpotCulls,
		stats_frontend.c_viewEntsUnder4px,
		stats_frontend.c_viewEntsUnder16px,
		stats_frontend.c_viewEntsBeyond8k,
		g.entityHighWater,
		g.entityRefused,
		g.spawnStaticsSkipped,
		g.aasCacheBytes,
		g.aasCacheEvictions,
		g.aasTravelSaturated,
		g.budgetLive[0],
		g.budgetEvicted[0],
		g.budgetRefused[0],
		g.budgetLive[1],
		g.budgetEvicted[1],
		g.budgetRefused[1],
		g.budgetLive[2],
		g.budgetEvicted[2],
		g.budgetRefused[2],
		g.budgetLive[3],
		g.budgetEvicted[3],
		g.budgetRefused[3],
		r.interactionMode,
		r.interactionEntries,
		r.interactionCapacity,
		r.interactionMaxProbe,
		r.interactionMismatches,
		r.interactionLateInserts,
		r.interactionGenerateMS,
		g.recordMaps, g.recordEntries, g.recordCreated, g.recordBytes, g.recordDropped,
		g.recordCommitUs, g.recordApplyUs, g.corpseLive, g.corpseEvicted,
		g.dungeonTransitions, g.dungeonRefused, g.dungeonInhibited, g.dungeonPrefetches,
		stats_frontend.c_generateMd5	//puncho - P2b.0.1g: md5Skins, one frame behind like every stats_frontend column; a plain int incremented from parallel R_AddSingleModel jobs
	};
	char row[8192]; //puncho - P0: room for the appended per-pass and shadow columns ( V6: and the fog's 22 )
	int length = 0;
	for( int i = 0; i < ( int )( sizeof( values ) / sizeof( values[0] ) ); i++ )
	{
		length += idStr::snPrintf( row + length, sizeof( row ) - length, "%s%lld", i ? "," : "", ( long long )values[i] );
	}
	//puncho start - P0: disabled columns are zero, even when the renderer holds an older enabled sample
	uint32 concurrencyValues[2 * BP_COUNT + 16] = {};
	uint64 mainTail = 0;
	if( concurrencyStats )
	{
		for( int pass = 0; pass < BP_COUNT; pass++ )
		{
			concurrencyValues[2 * pass] = stats_backend.passMicroSec[pass];
			concurrencyValues[2 * pass + 1] = stats_backend.passDraws[pass];
		}
		concurrencyValues[2 * BP_COUNT] = stats_frontend.c_shadowSidePairs;
		concurrencyValues[2 * BP_COUNT + 1] = stats_frontend.c_shadowSideTotal;
		for( int side = 0; side < 6; side++ )
		{
			concurrencyValues[2 * BP_COUNT + 2 + side] = stats_frontend.c_shadowSideHist[side];
		}
		concurrencyValues[2 * BP_COUNT + 8] = g.avoidDue;
		concurrencyValues[2 * BP_COUNT + 9] = g.avoidEnrolled;
		concurrencyValues[2 * BP_COUNT + 10] = g.avoidHits;
		concurrencyValues[2 * BP_COUNT + 11] = g.avoidMisses;
		concurrencyValues[2 * BP_COUNT + 12] = g.avoidUnenrolled;
		concurrencyValues[2 * BP_COUNT + 13] = g.concurrencyUsTic;
		concurrencyValues[2 * BP_COUNT + 14] = g.concurrencyUsThink;
		concurrencyValues[2 * BP_COUNT + 15] = g.concurrencyUsEvents;
		// Row N holds frame N - 1's tail: its backend timestamp is latched at this frame's swap,
		// and concurrencyFrameEnd was captured at the end of that same frame N - 1.
		// A loading-screen swap or a disabled frame cannot reuse a stale endpoint.
		if( concurrencyEndFrame == idLib::frameNumber - 1 && stats_backend.timedEndMicroSec != 0 &&
			stats_backend.timedEndMicroSec >= concurrencyRenderStart && stats_backend.timedEndMicroSec <= concurrencyFrameEnd )
		{
			mainTail = concurrencyFrameEnd - stats_backend.timedEndMicroSec;
		}
	}
	for( int i = 0; i < 2 * BP_COUNT + 16; i++ )
	{
		length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%u", concurrencyValues[i] );
	}
	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%llu", ( unsigned long long )mainTail );
	if( concurrencyStats )
	{
		for( int i = 0; i < MAP_ROWS_JOBLIST_COUNT; i++ )
		{
			const jobListFrameStats_t& stats = stats_jobLists[i];
			length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%llu,%llu,%llu,%i,%i",
				( unsigned long long )stats.execUs, ( unsigned long long )stats.wallUs,
				( unsigned long long )stats.waitUs, stats.jobs, stats.submits );
		}
	}
	else
	{
		for( int i = 0; i < MAP_ROWS_JOBLIST_COUNT; i++ )
		{
			length += idStr::snPrintf( row + length, sizeof( row ) - length, ",0,0,0,0,0" );
		}
	}
	//puncho end
	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%llu,%i,%llu,%llu,%llu", ( unsigned long long )stats_frontend.usAddModels,		// track F ( F7a )
							   stats_frontend.c_surfLightPairs, ( unsigned long long )GetRendererGpuEarlyZMicroseconds(),
							   ( unsigned long long )GetRendererGpuForwardPassMicroseconds(), ( unsigned long long )GetRendererGpuShadowAtlasPassMicroseconds() );
	// track V ( V6 ): the fog's columns, in the header's order
	const uint64* fogZone = stats_backend.gpuFogZoneMicroSec;
	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu", ( unsigned long long )GetRendererGpuVolumetricsMicroseconds(),
							   ( unsigned long long )GetRendererGpuVolumetricsApplyMicroseconds(), ( unsigned long long )fogZone[0], ( unsigned long long )fogZone[1],
							   ( unsigned long long )fogZone[2], ( unsigned long long )fogZone[3], ( unsigned long long )fogZone[4], ( unsigned long long )fogZone[5] );
	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%i,%i,%i,%i,%i,%i,%i", stats_backend.c_shadowAtlasFogOnlyLights, stats_backend.c_shadowAtlasFogOnlyTexels,
							   stats_backend.c_shadowAtlasFogOnlyRefused, stats_backend.c_shadowAtlasSurfaceRefused, stats_backend.c_fogLightsFroxel, stats_backend.c_fogLightsFogPass,
							   stats_backend.c_fogStagesUnfogged );
	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%i,%i,%llu,%llu,%i,%i,%i", stats_frontend.c_fogPortalsMedium, stats_frontend.c_fogPortalsNeverCulled,
							   ( unsigned long long )stats_frontend.usFogFE, ( unsigned long long )stats_frontend.usFogCasters, stats_frontend.c_fogChangedCasters, stats_frontend.c_fogRecords,
							   stats_frontend.c_fogIdleViews );
	// track G: the bloom chain and the tonemap block that contains it, in the header's order
	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%llu,%llu", ( unsigned long long )GetRendererGpuBloomMicroseconds(),
							   ( unsigned long long )GetRendererGpuToneMapPassMicroseconds() );
	// TAA REPAIR: in the header's order
	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%llu,%llu", ( unsigned long long )GetRendererGpuMotionVectorsMicroseconds(),
							   ( unsigned long long )GetRendererGpuTAAMicroseconds() );
	// TRACK J ( WP-J32 ): in the header's order
	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%llu", ( unsigned long long )GetRendererGpuSupersampleMicroseconds() );
	// TRACK J ( WP-J17 ): in the header's order
	const uint64 shaderPassRaw = GetRendererGpuShaderPassMicroseconds();
	const uint64 shaderPassNested = ( shaderPassRaw > 0 ) ? ( GetRendererGpuVolumetricsApplyMicroseconds() + GetRendererGpuInteractionsTranslucentMicroseconds() + GetRendererGpuForwardTranslucentMicroseconds() + GetRendererGpuSsrColorPreTransMicroseconds() ) : 0;
	const uint64 shaderPassSelf = ( shaderPassRaw > shaderPassNested ) ? ( shaderPassRaw - shaderPassNested ) : 0;
	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%i,%i", ( unsigned long long )GetRendererGpuGeometryMicroseconds(),
							   ( unsigned long long )GetRendererGpuHiZMicroseconds(), ( unsigned long long )GetRendererGpuSSAOMicroseconds(),
							   ( unsigned long long )GetRendererGpuInteractionsMicroseconds(), ( unsigned long long )shaderPassSelf,
							   ( unsigned long long )GetRendererGpuFogAllLightsMicroseconds(), ( unsigned long long )GetRendererGpuMsaaDepthMicroseconds(),
							   ( unsigned long long )GetRendererGpuMsaaResolveMicroseconds(), stats_backend.c_msaaSamples, stats_backend.c_msaaSeeded );
	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%llu,%llu", ( unsigned long long )GetRendererGpuMsaaCopyMicroseconds(),
							   ( unsigned long long )GetRendererGpuMsaaSeedMicroseconds() );
	// ---- MS ( S-0 ) ----
	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%llu", ( unsigned long long )GetRendererGpuInteractionsTranslucentMicroseconds() );
	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%llu", ( unsigned long long )GetRendererGpuSsrMicroseconds() );	// TRACK K ( WP-K4 )
	// TRACK K ( WP-K5 ): the four passes apart
	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%llu,%llu,%llu,%llu", ( unsigned long long )stats_backend.gpuSsrDepthMicroSec,
							   ( unsigned long long )stats_backend.gpuSsrColorMicroSec, ( unsigned long long )stats_backend.gpuSsrTraceMicroSec,
							   ( unsigned long long )stats_backend.gpuSsrResolveMicroSec );
	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%i,%i", stats_backend.c_ssrSceneCopies, stats_backend.c_ssrSceneCopiesSkipped );	// TRACK K ( WP-K6 )
	const uint64* rtZone = GetRendererGpuSsrRtZoneMicroseconds();
	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%llu,%llu,%llu,%llu,%llu,%llu",
							   ( unsigned long long )rtZone[0], ( unsigned long long )rtZone[1], ( unsigned long long )rtZone[2],
							   ( unsigned long long )rtZone[3], ( unsigned long long )rtZone[4], ( unsigned long long )rtZone[5] );
	// ---- END MS ----
	// review CN1-3: about 3.65 KB at most since F7a; V6's 22 columns ( V6h: fogIdle ) add at most 22 x 21; WP-J32's one and
	// WP-J17's twelve ( phase B ) at most 13 x 21: about 4.4 KB of the 8 KB ( MS S-0's one column: 21 more )
	assert( length < ( int )sizeof( row ) - 1 );
	row[length++] = '\n';
	if( mapRowsUsed + length > ( int )sizeof( mapRowsBuffer ) )
	{
		mapRowsFile->Write( mapRowsBuffer, mapRowsUsed );
		mapRowsUsed = 0;
	}
	memcpy( mapRowsBuffer + mapRowsUsed, row, length );
	mapRowsUsed += length;
	if( Sys_Milliseconds() - mapRowsFlushTime >= 1000 )
	{
		mapRowsFile->Write( mapRowsBuffer, mapRowsUsed );
		mapRowsFile->Flush();
		mapRowsUsed = 0;
		mapRowsFlushTime = Sys_Milliseconds();
	}
}

extern idCVar in_useJoystick;
extern idCVar in_joystickRumble;

/*
===============
idGameThread::Run

Run in a background thread for performance, but can also
be called directly in the foreground thread for comparison.
===============
*/
extern void RunPrintRelayTest();

//puncho start - L-D1 (E-R4-4, E-TDM-1): an idException that left this function on the game thread ended the process
// (idlib/Thread.cpp:257). It is kept, and the main thread raises it again after WaitForThread (RaiseError). On the main
// thread (com_smp 0) it goes on up as it always did: idCommonLocal::Error has stopped the game there
int idGameThread::Run()
{
	try
	{
		return RunWork();
	}
	catch( idException& ex )
	{
		if( idLib::IsMainThread() )
		{
			throw;
		}
		idStr::Copynz( errorText, ex.GetError(), sizeof( errorText ) );
		hasError = true;
	}
	return 0;
}

/*
===============
idGameThread::RaiseError

On the main thread, after WaitForThread: an error the game thread kept is raised with idCommonLocal::Error, which stops the
game and throws to Frame's catch. No job of a list the game thread submitted may still run when the map is unloaded
===============
*/
void idGameThread::RaiseError()
{
	if( !hasError )
	{
		return;
	}
	hasError = false;
	parallelJobManager->WaitForAllJobLists();
	common->Error( "%s", errorText );
}
//puncho end

int idGameThread::RunWork()
{
	InitGameThreadFpState(); //puncho - C1a: once per calling OS thread
	RunPrintRelayTest();
	commonLocal.frameTiming.startGameTime = Sys_Microseconds();

	threadScratchStack = &commonLocal.gameScratchStack;	//puncho - MP-A4 (K27): the main thread's arena too; the two never run game code at once

	// debugging tool to test frame dropping behavior
	if( com_sleepGame.GetInteger() )
	{
		Sys_Sleep( com_sleepGame.GetInteger() );
	}

	if( numGameFrames == 0 )
	{
		// Ensure there's no stale gameReturn data from a paused game
		ret = gameReturn_t();
	}

	if( isClient )
	{
		// run the game logic
		for( int i = 0; i < numGameFrames; i++ )
		{
			SCOPED_PROFILE_EVENT( "Client Prediction" );
			if( userCmdMgr )
			{
				game->ClientRunFrame( *userCmdMgr, ( i == numGameFrames - 1 ), ret );
				game->FinishMapTicStats();
				commonLocal.gameScratchStack.EndTic();	//puncho - MP-A4 (K28)
			}
			if( ret.syncNextGameFrame || ret.sessionCommand[0] != 0 )
			{
				break;
			}
		}
	}
	else
	{
		// run the game logic
		for( int i = 0; i < numGameFrames; i++ )
		{
			SCOPED_PROFILE_EVENT( "GameTic" );
			if( userCmdMgr )
			{
				game->RunFrame( *userCmdMgr, ret );
				game->FinishMapTicStats();
				commonLocal.gameScratchStack.EndTic();	//puncho - MP-A4 (K28)
			}
			if( ret.syncNextGameFrame || ret.sessionCommand[0] != 0 )
			{
				break;
			}
		}
	}

	// we should have consumed all of our usercmds
	if( userCmdMgr )
	{
		// RB begin
#if defined(USE_DOOMCLASSIC)
		if( userCmdMgr->HasUserCmdForPlayer( game->GetLocalClientNum() ) && common->GetCurrentGame() == DOOM3_BFG )
#else
		if( userCmdMgr->HasUserCmdForPlayer( game->GetLocalClientNum() ) )
#endif
			// RB end
		{
			idLib::Printf( "idGameThread::Run: didn't consume all usercmds\n" );
		}
	}

	commonLocal.frameTiming.finishGameTime = Sys_Microseconds();

	SetThreadGameTime( ( commonLocal.frameTiming.finishGameTime - commonLocal.frameTiming.startGameTime ) / 1000 );

	// build render commands and geometry
	{
		SCOPED_PROFILE_EVENT( "Draw" );
		commonLocal.Draw();
	}

	commonLocal.frameTiming.finishDrawTime = Sys_Microseconds();

	SetThreadRenderTime( ( commonLocal.frameTiming.finishDrawTime - commonLocal.frameTiming.finishGameTime ) / 1000 );

	SetThreadTotalTime( ( commonLocal.frameTiming.finishDrawTime - commonLocal.frameTiming.startGameTime ) / 1000 );

	return 0;
}

/*
===============
idGameThread::RunGameAndDraw

===============
*/
gameReturn_t idGameThread::RunGameAndDraw( int numGameFrames_, idUserCmdMgr& userCmdMgr_, bool isClient_, int startGameFrame )
{
	// this should always immediately return
	this->WaitForThread();

	// save the usercmds for the background thread to pick up
	userCmdMgr = &userCmdMgr_;

	isClient = isClient_;

	// grab the return value created by the last thread execution
	gameReturn_t latchedRet = ret;

	numGameFrames = numGameFrames_;

	// start the thread going
	// foresthale 2014-05-12: also check com_editors as many of them are not particularly thread-safe (editLights for example)
#if defined( USE_SOUND_MIXER )
	frameSynchronous = frameSynchronous || com_editors != 0;
#endif
	if( frameSynchronous )
	{
		// run it in the main thread so PIX profiling catches everything
		Run();
	}
	else
	{
		this->SignalWork();
	}

	// return the latched result while the thread runs in the background
	return latchedRet;
}


/*
===============
idCommonLocal::DrawWipeModel

Draw the fade material over everything that has been drawn
===============
*/
void idCommonLocal::DrawWipeModel()
{

	if( wipeStartTime >= wipeStopTime )
	{
		return;
	}

	int currentTime = Sys_Milliseconds();

	if( !wipeHold && currentTime > wipeStopTime )
	{
		return;
	}

	float fade = ( float )( currentTime - wipeStartTime ) / ( wipeStopTime - wipeStartTime );
	renderSystem->SetColor4( 1, 1, 1, fade );
	renderSystem->DrawStretchPic( 0, 0, renderSystem->GetVirtualWidth(), renderSystem->GetVirtualHeight(), 0, 0, 1, 1, wipeMaterial );
}

// RB begin
void idCommonLocal::DrawLoadPacifierProgressbar()
{
	if( loadPacifierExpectedCount <= 0 )
	{
		return;
	}

	float loadPacifierProgress = float( loadPacifierCount ) / loadPacifierExpectedCount;

	// draw our basic overlay
	renderSystem->SetColor( idVec4( 0.55f, 0.0f, 0.0f, 1.0f ) );
	renderSystem->DrawStretchPic( 0, renderSystem->GetVirtualHeight() - 64, renderSystem->GetVirtualWidth(), 16, 0, 0, 1, 1, whiteMaterial );
	//renderSystem->SetColor( idVec4( 0.0f, 0.5f, 0.8f, 1.0f ) );
	renderSystem->SetColor( colorGold );
	renderSystem->DrawStretchPic( 0, renderSystem->GetVirtualHeight() - 64, loadPacifierProgress * renderSystem->GetVirtualWidth(), 16, 0, 0, 1, 1, whiteMaterial );

	renderSystem->DrawSmallStringExt( 0, renderSystem->GetVirtualHeight() - 64, loadPacifierStatus, idVec4( 1.0f, 1.0f, 1.0f, 1.0f ), true );
}
// RB end

/*
===============
idCommonLocal::Draw
===============
*/
void idCommonLocal::Draw()
{
	g_drawGameUs.store( 0, std::memory_order_relaxed );
	g_drawImGuiUs.store( 0, std::memory_order_relaxed );
	g_drawConsoleUs.store( 0, std::memory_order_relaxed );

	// P1-PACER-HUD: When TakeScreenshot() calls Draw() out-of-sequence inside RunEventLoop(),
	// suppress false views=0 hitch autopsy logs for the screenshot & settling frames and ensure
	// finishSyncTime is not stale relative to mainFrameTiming.
	if( renderSystem != NULL && renderSystem->IsTakingScreenshot() )
	{
		g_hitchSnap.graceFrames = Max( g_hitchSnap.graceFrames, 3 );
		if( frameTiming.finishSyncTime < mainFrameTiming.finishSyncTime_EndFrame )
		{
			frameTiming.finishSyncTime = Sys_Microseconds();
		}
	}

	// debugging tool to test frame dropping behavior
	if( com_sleepDraw.GetInteger() )
	{
		Sys_Sleep( com_sleepDraw.GetInteger() );
	}

	if( insideExecuteMapChange && IsGameDrivenLoad() && transitionLoadStartTime != 0 &&
		com_transitionOverlayMs.GetInteger() >= 0 && Sys_Milliseconds() - transitionLoadStartTime < com_transitionOverlayMs.GetInteger() )
	{
		renderSystem->SetColor( colorBlack );
		renderSystem->DrawStretchPic( 0, 0, renderSystem->GetVirtualWidth(), renderSystem->GetVirtualHeight(), 0, 0, 1, 1, whiteMaterial );
	}
	else if( loadPacifierBinarizeActive || LoadPacifierRunning() )
	{
		// foresthale 2014-05-30: when binarizing an asset we show a special
		// overlay indicating progress
		renderSystem->SetColor( colorBlack );
		renderSystem->DrawStretchPic( 0, 0, renderSystem->GetVirtualWidth(), renderSystem->GetVirtualHeight(), 0, 0, 1, 1, whiteMaterial );

		// render the loading gui (idSWF actually) if it is loaded
		// (we want to see progress of the loading gui binarize too)
		if( loadGUI != NULL )
		{
			loadGUI->Render( renderSystem, Sys_Milliseconds() );
		transitionGuiDraws++;
		}

		// draw general progress bar
		DrawLoadPacifierProgressbar();

		if( loadPacifierBinarizeActive )
		{
			// update our progress estimates
			int time = Sys_Milliseconds();
			if( loadPacifierBinarizeProgress > 0.0f )
			{
				loadPacifierBinarizeTimeLeft = ( 1.0 - loadPacifierBinarizeProgress ) * ( time - loadPacifierBinarizeStartTime ) * 0.001f / loadPacifierBinarizeProgress;
			}
			else
			{
				loadPacifierBinarizeTimeLeft = -1.0f;
			}

			// prepare our strings
			idStr text;
			if( loadPacifierBinarizeTimeLeft >= 99.5f )
			{
				text = va( "Binarizing %3.0f%% ETA %2.0f minutes", loadPacifierBinarizeProgress * 100.0f, loadPacifierBinarizeTimeLeft / 60.0f );
			}
			else if( loadPacifierBinarizeTimeLeft )
			{
				text = va( "Binarizing %3.0f%% ETA %2.0f seconds", loadPacifierBinarizeProgress * 100.0f, loadPacifierBinarizeTimeLeft );
			}
			else
			{
				text = va( "Binarizing %3.0f%%", loadPacifierBinarizeProgress * 100.0f );
			}

			// draw our basic overlay
			renderSystem->SetColor( idVec4( 0.0f, 0.0f, 0.0f, 0.75f ) );
			renderSystem->DrawStretchPic( 0, renderSystem->GetVirtualHeight() - 48, renderSystem->GetVirtualWidth(), 48, 0, 0, 1, 1, whiteMaterial );
			//renderSystem->SetColor( idVec4( 0.0f, 0.5f, 0.8f, 1.0f ) );
			renderSystem->SetColor( colorBrown );
			renderSystem->DrawStretchPic( 0, renderSystem->GetVirtualHeight() - 48, loadPacifierBinarizeProgress * renderSystem->GetVirtualWidth(), 16, 0, 0, 1, 1, whiteMaterial );
			renderSystem->DrawSmallStringExt( 0, renderSystem->GetVirtualHeight() - 48, loadPacifierBinarizeFilename.c_str(), idVec4( 1.0f, 1.0f, 1.0f, 1.0f ), true );
			renderSystem->DrawSmallStringExt( 0, renderSystem->GetVirtualHeight() - 32, va( "%s %d/%d lvls", loadPacifierBinarizeInfo.c_str(), loadPacifierBinarizeMiplevel, loadPacifierBinarizeMiplevelTotal ), idVec4( 1.0f, 1.0f, 1.0f, 1.0f ), true );
			renderSystem->DrawSmallStringExt( 0, renderSystem->GetVirtualHeight() - 16, text, idVec4( 1.0f, 1.0f, 1.0f, 1.0f ), true );
		}
	}
	else if( loadGUI != NULL )
	{
		// foresthale 2014-05-30: showing a black background looks better than flickering in widescreen
		renderSystem->SetColor( colorBlack );
		renderSystem->DrawStretchPic( 0, 0, renderSystem->GetVirtualWidth(), renderSystem->GetVirtualHeight(), 0, 0, 1, 1, whiteMaterial );

		loadGUI->Render( renderSystem, Sys_Milliseconds() );
		transitionGuiDraws++;
	}
	// RB begin
#if defined(USE_DOOMCLASSIC)
	else if( currentGame == DOOM_CLASSIC || currentGame == DOOM2_CLASSIC )
	{
		const float sysWidth = renderSystem->GetWidth() * renderSystem->GetPixelAspect();
		const float sysHeight = renderSystem->GetHeight();
		const float sysAspect = sysWidth / sysHeight;
		const float doomAspect = 4.0f / 3.0f;
		const float adjustment = sysAspect / doomAspect;
		const float barHeight = ( adjustment >= 1.0f ) ? 0.0f : ( 1.0f - adjustment ) * ( float )renderSystem->GetVirtualHeight() * 0.25f;
		const float barWidth = ( adjustment <= 1.0f ) ? 0.0f : ( adjustment - 1.0f ) * ( float )renderSystem->GetVirtualWidth() * 0.25f;
		if( barHeight > 0.0f )
		{
			renderSystem->SetColor( colorBlack );
			renderSystem->DrawStretchPic( 0, 0, renderSystem->GetVirtualWidth(), barHeight, 0, 0, 1, 1, whiteMaterial );
			renderSystem->DrawStretchPic( 0, renderSystem->GetVirtualHeight() - barHeight, renderSystem->GetVirtualWidth(), barHeight, 0, 0, 1, 1, whiteMaterial );
		}
		if( barWidth > 0.0f )
		{
			renderSystem->SetColor( colorBlack );
			renderSystem->DrawStretchPic( 0, 0, barWidth, renderSystem->GetVirtualHeight(), 0, 0, 1, 1, whiteMaterial );
			renderSystem->DrawStretchPic( renderSystem->GetVirtualWidth() - barWidth, 0, barWidth, renderSystem->GetVirtualHeight(), 0, 0, 1, 1, whiteMaterial );
		}
		renderSystem->SetColor4( 1, 1, 1, 1 );
		renderSystem->DrawStretchPic( barWidth, barHeight, renderSystem->GetVirtualWidth() - barWidth * 2.0f, renderSystem->GetVirtualHeight() - barHeight * 2.0f, 0, 0, 1, 1, doomClassicMaterial );
	}
#endif
	// RB end
	else if( game && game->Shell_IsActive() )
	{
		const uint64 drawGameStartUs = Sys_Microseconds();
		bool gameDraw = game->Draw( game->GetLocalClientNum() );
		const uint64 drawGameEndUs = Sys_Microseconds();
		g_drawGameUs.store( ( drawGameEndUs >= drawGameStartUs ) ? ( drawGameEndUs - drawGameStartUs ) : 0, std::memory_order_relaxed );
		if( gameDraw )
		{
			RecordTransitionDraw();
		}
		if( !gameDraw )
		{
			renderSystem->SetColor( colorBlack );
			renderSystem->DrawStretchPic( 0, 0, renderSystem->GetVirtualWidth(), renderSystem->GetVirtualHeight(), 0, 0, 1, 1, whiteMaterial );
		}
		// while the System Options panel shows the game through ( Preview held, or a section being adjusted ), the pause
		// menu is not drawn ( nor updated: the panel takes every event meanwhile ), so that the picture shows undimmed
		if( !( gameDraw && SystemOptions::HidesShell() ) )
		{
			game->Shell_Render();
		}
	}
	else if( mapSpawned )
	{
		bool gameDraw = false;

		// D20 / plan 3.9: the light editor's per-frame tool logic, after the player has moved and before
		// the scene is drawn; latched inside on idLib::frameNumber, as Draw() runs more than once a
		// frame, and never from an out-of-sequence UpdateScreen redraw that comes before the tics (EA-10)
		if( ( com_editors & EDITOR_LIGHT ) && !insideUpdateScreen )
		{
			ImGuiTools::RunToolFrame();
		}

		// normal drawing for both single and multi player
		if( !com_skipGameDraw.GetBool() && Game()->GetLocalClientNum() >= 0 )
		{
			// draw the game view
			const uint64 drawGameStartUs = Sys_Microseconds();
			int	start = Sys_Milliseconds();
			if( game )
			{
				gameDraw = game->Draw( Game()->GetLocalClientNum() );
				if( gameDraw )
				{
					RecordTransitionDraw();
				}
			}
			int end = Sys_Milliseconds();
			const uint64 drawGameEndUs = Sys_Microseconds();
			g_drawGameUs.store( ( drawGameEndUs >= drawGameStartUs ) ? ( drawGameEndUs - drawGameStartUs ) : 0, std::memory_order_relaxed );
			time_gameDraw += ( end - start );	// note time used for com_speeds
		}
		if( !gameDraw )
		{
			renderSystem->SetColor( colorBlack );
			renderSystem->DrawStretchPic( 0, 0, renderSystem->GetVirtualWidth(), renderSystem->GetVirtualHeight(), 0, 0, 1, 1, whiteMaterial );
		}
	}
	else
	{
		renderSystem->SetColor4( 0, 0, 0, 1 );
		renderSystem->DrawStretchPic( 0, 0, renderSystem->GetVirtualWidth(), renderSystem->GetVirtualHeight(), 0, 0, 1, 1, whiteMaterial );
	}

	{
		SCOPED_PROFILE_EVENT( "Post-Draw" );

		// Submit ImGui performance stats before ImGuiHook::Render() so they render in the same
		// frame using the main thread's ImGuiHook::NewFrame() instead of falling back on gameThread.
		const uint64 drawImGuiStartUs = Sys_Microseconds();
		console->DrawImGuiStats();

		// draw Imgui before the console
		ImGuiHook::Render();
		const uint64 drawImGuiEndUs = Sys_Microseconds();
		const uint64 drawImGuiUs = ( drawImGuiEndUs >= drawImGuiStartUs ) ? ( drawImGuiEndUs - drawImGuiStartUs ) : 0;
		const uint64 conImGuiUs = console->GetLastImGuiDrawMicroSec();
		g_drawImGuiUs.store( drawImGuiUs - Min( drawImGuiUs, conImGuiUs ), std::memory_order_relaxed );

		// draw the wipe material on top of this if it hasn't completed yet
		DrawWipeModel();

		Dialog().Render( loadGUI != NULL );

		// draw the half console / notify console on top of everything
		const uint64 drawConsoleStartUs = Sys_Microseconds();
		console->Draw( false );
		const uint64 drawConsoleEndUs = Sys_Microseconds();
		const uint64 drawConsoleUs = ( drawConsoleEndUs >= drawConsoleStartUs ) ? ( drawConsoleEndUs - drawConsoleStartUs ) : 0;
		g_drawConsoleUs.store( drawConsoleUs + conImGuiUs, std::memory_order_relaxed );

		// old CRT TV simulation has to be last or it breaks the immersion
		renderSystem->DrawCRTPostFX();
	}
}

//puncho start - E-R43-18 (2R R4.3 follow-up)
/*
===============
idCommonLocal::DrawPendingFrame

A draw out of the frame's order went into the frame memory that still held the game thread's frame: a view of more
than half of it ended the process at a save, a load or a map change, and before that the two views were drawn as one
frame. A frame that waits for the back end is closed and drawn first. It is drawn, not dropped: StartWipe's capture of
the screen is in that list
===============
*/
void idCommonLocal::DrawPendingFrame()
{
	gameThread.WaitForThread();
	if( renderSystem->HasPendingView() )
	{
		const emptyCommand_t* cmd = renderSystem->SwapCommandBuffers( &time_frontend, &time_backend, &time_moc, &time_gpu, &stats_backend, &stats_frontend );
		renderSystem->RenderCommandBuffers( cmd );
	}
}
//puncho end

/*
===============
idCommonLocal::UpdateScreen

This is an out-of-sequence screen update, not the normal game rendering
===============
*/
// DG: added possibility to *not* release mouse in UpdateScreen(), it fucks up the view angle for screenshots
void idCommonLocal::UpdateScreen( bool captureToImage, bool releaseMouse )
{
	if( insideUpdateScreen || com_shuttingDown )
	{
		return;
	}
	insideUpdateScreen = true;

	// make sure the game / draw thread has completed
	gameThread.WaitForThread();
	DrainPrintRelay();
	//puncho - E-R43-18 (2R R4.3 follow-up): the game thread's frame may still wait for the back end here (a console
	// command, a save, a load, a map change and the console's Enter run before the main loop's swap); it is drawn first,
	// and this draw goes into empty frame memory
	DrawPendingFrame();

	// release the mouse capture back to the desktop
	if( releaseMouse )
	{
		Sys_GrabMouseCursor( false );
	}
	// DG end

	// ---- TRACK J ( bake prep, ruling 12; Neon's review A1 ): a bake's progress bar and print refreshes draw the player's
	// view and the GUIs here, with the sound system's amplitude; the bake's fixed level ( Material.cpp ) is put back after ----
	extern float materialBakeSoundLevel;
	const float bakeSoundLevel = materialBakeSoundLevel;
	materialBakeSoundLevel = -1.0f;
	// ---- END TRACK J ----

	// P1-PACER-HUD: Update finishSyncTime BEFORE Draw() so out-of-sequence UpdateScreen() calls
	// (e.g. console commands / screenshots inside RunEventLoop before Frame's SwapCommandBuffers)
	// never leave frameTiming.finishSyncTime older than mainFrameTiming and produce negative HUD Sync/Total.
	frameTiming.finishSyncTime = Sys_Microseconds();
	g_hitchSnap.graceFrames = Max( g_hitchSnap.graceFrames, 3 );

	// build all the draw commands without running a new game tic
	Draw();
	frameTiming.finishDrawTime = Sys_Microseconds();    // SRS - Added frame timing for out-of-sequence updates (e.g. used in timedemo "twice" mode)

	// foresthale 2014-03-01: note: the only place that has captureToImage=true is idAutoRender::StartBackgroundAutoSwaps
	if( captureToImage )
	{
		renderSystem->CaptureRenderToImage( "_currentRender", false );
	}

	// this should exit right after vsync, with the GPU idle and ready to draw
	frameTiming.startRenderTime = Sys_Microseconds();   // SRS - Added frame timing for out-of-sequence updates (e.g. used in timedemo "twice" mode)
	const emptyCommand_t* cmd = renderSystem->SwapCommandBuffers( &time_frontend, &time_backend, &time_moc, &time_gpu, &stats_backend, &stats_frontend );

	// get the GPU busy with new commands
	renderSystem->RenderCommandBuffers( cmd );
	frameTiming.finishRenderTime = Sys_Microseconds();  // SRS - Added frame timing for out-of-sequence updates (e.g. used in timedemo "twice" mode)

	materialBakeSoundLevel = bakeSoundLevel;		// TRACK J ( bake prep, ruling 12 )

	insideUpdateScreen = false;
}
/*
================
idCommonLocal::ProcessGameReturn
================
*/
void idCommonLocal::ProcessGameReturn( const gameReturn_t& ret )
{
	// set joystick rumble
	if( in_useJoystick.GetBool() && in_joystickRumble.GetBool() && !game->Shell_IsActive() && session->GetSignInManager().GetMasterInputDevice() >= 0 )
	{
		Sys_SetRumble( session->GetSignInManager().GetMasterInputDevice(), ret.vibrationLow, ret.vibrationHigh );		// Only set the rumble on the active controller
	}
	else
	{
		for( int i = 0; i < MAX_INPUT_DEVICES; i++ )
		{
			Sys_SetRumble( i, 0, 0 );
		}
	}

	syncNextGameFrame = ret.syncNextGameFrame;

	if( ret.sessionCommand[0] )
	{
		idCmdArgs args;

		args.TokenizeString( ret.sessionCommand, false );
		const bool transitionCommand = !idStr::Icmp( args.Argv( 0 ), "map" ) || !idStr::Icmp( args.Argv( 0 ), "transition" );
		if( transitionCommand && IsMultiplayer() && session->GetActingGameStateLobbyBase().HasActivePeers() && cvarSystem->GetCVarBool( "net_coopTransitions" ) )
		{
			if( !BeginCoopTransition( args.Argv( 1 ) ) )
			{
				Warning( "co-op transition request refused" );
				//puncho - transitions (stage 3 review): the game committed this crossing; a refusal releases it, or every
				// later exit and save is refused and each respawn restores the departure inventory
				game->ClearMapTransition();
			}
			return;
		}

		//puncho - transitions (stage 3 review): the acting game-state lobby, as the co-op branch above, the transition hold
		// and the game's BeginMapTransition use, and a refusal releases the committed crossing
		if( game->RefusesMapWithPeers() && IsMultiplayer() &&
			session->GetActingGameStateLobbyBase().HasActivePeers() &&
			( !idStr::Icmp( args.Argv( 0 ), "map" ) || !idStr::Icmp( args.Argv( 0 ), "transition" ) || !idStr::Icmp( args.Argv( 0 ), "devmap" ) ) )
		{
			Warning( "map change to '%s' refused: peers in the session (co-op transitions are P2.3.5)", args.Argv( 1 ) );
			game->ClearMapTransition();
			return;
		}


		if( !idStr::Icmp( args.Argv( 0 ), "map" ) || !idStr::Icmp( args.Argv( 0 ), "transition" ) )
		{
			BeginTransitionTimeline( args.Argv( 0 ) );
			MoveToNewMap( args.Argv( 1 ), false );
		}
		else if( !idStr::Icmp( args.Argv( 0 ), "devmap" ) )
		{
			MoveToNewMap( args.Argv( 1 ), true );
		}
		else if( !idStr::Icmp( args.Argv( 0 ), "died" ) )
		{
			if( !IsMultiplayer() )
			{
				game->Shell_Show( true );
			}
		}
		else if( !idStr::Icmp( args.Argv( 0 ), "disconnect" ) )
		{
			cmdSystem->BufferCommandText( CMD_EXEC_INSERT, "stoprecording ; disconnect" );
		}
		else if( !idStr::Icmp( args.Argv( 0 ), "endOfDemo" ) )
		{
			cmdSystem->BufferCommandText( CMD_EXEC_NOW, "endOfDemo" );
		}
	}
}

extern idCVar com_forceGenericSIMD;
extern idCVar com_simdMode;

extern idCVar com_pause;
extern idCVar com_activeApp;

#if defined( USE_SOUND_MIXER )
//puncho - DLE r3 (AXDLEBR-8): the held saves' replay at the frame boundary; its body is Common_load.cpp's, beside the
// save entry it calls
void DleRunPostedSaves();
#endif

/*
=================
idCommonLocal::Frame
=================
*/
void idCommonLocal::Frame()
{
	const uint64 frameWallStartUs = Sys_Microseconds();
	const unsigned int frameAllocStart = Mem_GetAllocationCount();
	try
	{
		SCOPED_PROFILE_EVENT( "Common::Frame" );

		// This is the only place this is incremented
		idLib::frameNumber++;

		// WP-RR8 (T1.4 & T1.12): Sync VRR/display pacing state and pump render stall watchdog.
		Sys_SyncDisplayPacingState();
		EnsureRenderWatchdogStarted( gameThread.GetThreadHandle() );
		FlushRenderWatchdogReport();

		//OPTICK_TAG( "N", idLib::frameNumber );

		// allow changing SIMD usage on the fly
		if( com_forceGenericSIMD.IsModified() || com_simdMode.IsModified() )
		{
			idSIMD::InitProcessor( "doom", com_forceGenericSIMD.GetBool() );
			com_forceGenericSIMD.ClearModified();
		}

		// RB begin
#if defined(USE_DOOMCLASSIC)
		// Do the actual switch between Doom 3 and the classics here so
		// that things don't get confused in the middle of the frame.
		PerformGameSwitch();
#endif
		// RB end

		const uint64 mtEvStartUs = Sys_Microseconds();
		// pump all the events
		Sys_GenerateEvents();

		// write config file if anything changed
		WriteConfiguration();

		eventLoop->RunEventLoop();
		const uint64 mtEvEndUs = Sys_Microseconds();
		const uint64 evUs = ( mtEvEndUs >= mtEvStartUs ) ? ( mtEvEndUs - mtEvStartUs ) : 0;

#if defined( USE_SOUND_MIXER )
		//puncho - DLE r3 (AXDLEBR-5, -8): the sound editor's main-thread boundary, after this frame's events and console
		// commands and before its game tic: a focus loss drops the panel's queued input and gives the panel its cursor
		// back, and a held save the editor released runs here (one a frame), never through the command buffer
		ImGuiTools::SoundEditor::Instance().ObserveFocus( com_activeApp.GetBool() );
		ImGuiTools::SoundEditor::Instance().PostResolvedSaves();
		DleRunPostedSaves();
#endif

		//puncho - P0: console commands have run; capture once for this frame's sites
		const bool concurrencyStats = com_concurrencyStats.GetBool();
		parallelJobManager->SetCollectFrameStats( concurrencyStats ); //puncho - P0
		//puncho - P0 RO-04: all list owners are idle; discard totals left by an early return or error.
		if( concurrencyStats )
		{
			jobListFrameStats_t discardedStats;
			for( int i = 0; i < parallelJobManager->GetNumJobLists(); i++ )
			{
				parallelJobManager->ReadAndClearJobListFrameStats( i, discardedStats );
			}
		}
		renderSystem->OnFrame();

		if( console != NULL )
		{
			console->ServiceMainThreadActions();
		}

		// DG: prepare new ImGui frame - I guess this is a good place, as all new events should be available?
		ImGuiHook::NewFrame();

		// Activate the shell if it's been requested
		if( showShellRequested && game )
		{
			game->Shell_Show( true );
			showShellRequested = false;
		}

		// if the console or another gui is down, we don't need to hold the mouse cursor
		bool chatting = false;

		// DG: Add pause from com_pause cvar
		// RB begin
#if defined(USE_DOOMCLASSIC)
		const bool sessionInhibit = com_pause.GetInteger() || console->Active() || Dialog().IsDialogActive() || session->IsSystemUIShowing()
									|| ( game && game->InhibitControls() && !IsPlayingDoomClassic() );
#else
		const bool sessionInhibit = com_pause.GetInteger() || console->Active() || Dialog().IsDialogActive() || session->IsSystemUIShowing()
									|| ( game && game->InhibitControls() );
#endif
		if( sessionInhibit && ImGuiHook::RightMouseActive() )
		{
			// Console (~) or system dialog intercepted RMB release: cancel viewport look and restore cursor
			ImGuiHook::ResetInputLatches();
			ImGuiTools::SetReleaseToolMouse( true );
		}
		const bool toolRelease = ImGuiTools::ReleaseMouseForTools();
		if( sessionInhibit || toolRelease )
			// RB end, DG end
		{
			// RB: don't release the mouse when opening a PDA or menu
			// SRS - but always release at main menu after exiting game or demo
			if( console->Active() || !mapSpawned || toolRelease )
			{
				Sys_GrabMouseCursor( false );
			}
			const bool allowToolMove = !sessionInhibit && toolRelease && ImGuiTools::ToolAllowsMoveWhileReleased();
			usercmdGen->InhibitUsercmd( INHIBIT_SESSION, !allowToolMove );
			chatting = !allowToolMove;
		}
		else
		{
			Sys_GrabMouseCursor( true );
			usercmdGen->InhibitUsercmd( INHIBIT_SESSION, false );
		}

		// RB begin
#if defined(USE_DOOMCLASSIC)
		const bool pauseGame = ( !mapSpawned
								 || ( !IsMultiplayer()
									  && ( Dialog().IsDialogPausing() || session->IsSystemUIShowing()
										   || ( game && game->Shell_IsActive() ) || com_pause.GetInteger() ) ) )
							   && !IsPlayingDoomClassic();
#else
		const bool pauseGame = ( !mapSpawned
								 || ( !IsMultiplayer()
									  && ( Dialog().IsDialogPausing() || session->IsSystemUIShowing()
										   || ( game && game->Shell_IsActive() ) || com_pause.GetInteger() ) ) );
#endif
		// RB end

		//puncho - Optick capture commands: a capture starts, stops and is saved here, with the game thread and the job threads idle
		OptickCapture_Frame( mapSpawned, pauseGame );
		InputReplay_BeginFrame( mapSpawned, pauseGame );
#if USE_OPTICK
		if( InputReplay_IsRecording() || InputReplay_IsPlaying() )
		{
			OPTICK_TAG( "InputReplayMode", InputReplay_GetOptickMode() );
			OPTICK_TAG( "InputReplayTic", ( int32_t )InputReplay_GetOptickTic() );
			OPTICK_TAG( "InputReplayFrame", ( int32_t )idLib::frameNumber );
			OPTICK_TAG( "InputReplayGameMs", ( int32_t )InputReplay_GetOptickGameMs() );
			char replayMark[128];
			if( InputReplay_ConsumeOptickMark( replayMark, sizeof( replayMark ) ) )
			{
				OPTICK_TAG( "InputReplayMark", replayMark );
			}
		}
#endif

		//--------------------------------------------
		// wait for the GPU to finish drawing
		//
		// It is imporant to minimize the time spent between this
		// section and the call to renderSystem->RenderCommandBuffers(),
		// because the GPU is completely idle.
		//--------------------------------------------
		// this should exit right after vsync, with the GPU idle and ready to draw
		// This may block if the GPU isn't finished renderng the previous frame.
		frameTiming.startSyncTime = Sys_Microseconds();
		const emptyCommand_t* renderCommands = NULL;

		// foresthale 2014-05-12: also check com_editors as many of them are not particularly thread-safe (editLights for example)
		frameSynchronous = !com_smp.GetBool() || com_editors != 0 || SystemOptions::IsOpen() || console->IsModalOpen();
		if( !frameSynchronous )
		{
			scopedRenderWatchdogPhase_t wdScope( 1 );
			renderCommands = renderSystem->SwapCommandBuffers( &time_frontend, &time_backend, &time_moc, &time_gpu, &stats_backend, &stats_frontend );
		}
		else
		{
			// the GPU will stay idle through command generation for minimal
			// input latency
			//puncho - E-R43-18 (2R R4.3 follow-up): the first frame after com_smp goes from 1 to 0 finds the game thread's
			// frame still waiting, and the game's draw below would go into the same frame memory: it is drawn first
			DrawPendingFrame();
			scopedRenderWatchdogPhase_t wdScope( 1 );
			renderSystem->SwapCommandBuffers_FinishRendering( &time_frontend, &time_backend, &time_moc, &time_gpu, &stats_backend, &stats_frontend );
		}
		frameTiming.finishSyncTime = Sys_Microseconds();
		const int frameAtSwap = renderSystem->GetFrameCount();	//puncho - E-R43-18: the swap's frame, tested before the list is drawn

		// RB: slow down engine in background so it does not eat up so many resources along other 3D tools
		if( !com_activeApp.GetBool() && !IsServer() && !InputReplay_IsPlaying() /* and not VR */ )
		{
			const float backgroundEngineHz = 15.0f;
			com_engineHz_denominator = 100LL * backgroundEngineHz;
			com_engineHz_latched = backgroundEngineHz;
		}
#if defined(USE_DOOMCLASSIC)
		else if( IsPlayingDoomClassic() )
		{
			com_engineHz_denominator = 100LL * DOOM_CLASSIC_HZ;
			com_engineHz_latched = DOOM_CLASSIC_HZ;
		}
#endif
		else
		{
			// allow com_engineHz to be changed between map loads
			com_engineHz_denominator = 100LL * com_engineHz.GetFloat();
			com_engineHz_latched = com_engineHz.GetFloat();
		}
		// RB end

		//--------------------------------------------
		// Determine how many game tics we are going to run,
		// now that the previous frame is completely finished.
		//
		// It is important that any waiting on the GPU be done
		// before this, or there will be a bad stuttering when
		// dropping frames for performance management.
		//--------------------------------------------

		// input:
		// thisFrameTime
		// com_noSleep
		// com_engineHz
		// com_fixedTic
		// com_deltaTimeClamp
		// IsMultiplayer
		//
		// in/out state:
		// gameFrame
		// gameTimeResidual
		// lastFrameTime
		// syncNextFrame
		//
		// Output:
		// numGameFrames

		// How many game frames to run
		int numGameFrames = 0;

		const uint64 mtPaceStartUs = Sys_Microseconds();
		{

			OPTICK_CATEGORY( "Wait for Frame", Optick::Category::Wait );

			static bool		s_wasSubMsPacer = false;
			static uint64	s_lastPacerMicroSec = 0;
			static uint64	s_pacerOriginUs = 0;
			static double	s_pacerDeadlineRelUs = 0.0;
			static double	s_gameTimeResidualUs = 0.0;
			static double	s_vsyncSimDebtUs = 0.0;
			static bool		s_hwVsyncBypassDisabled = false;
			static int		s_lastVsyncInterval = -1;
			static double	s_lastDisplayHz = 0.0;
			static bool		s_lastActiveApp = false;
			static int		s_lastVrrPacing = -1;

			if( r_vrrPacing.GetInteger() != 0 )
			{
				// WP-RR8 (T1.4): Sub-ms QPC frame pacer with high-res waitable timer (deadline - 0.6 ms)
				// + spin finish, drift-free rational refresh divisor lock on fixed panels, and overrun reset.
				double targetHz = Max( 1.0, ( double )com_engineHz_latched );
				double displayHz = 0.0;
				if( glConfig.displayRefreshNumerator > 0 && glConfig.displayRefreshDenominator > 0 )
				{
					displayHz = ( double )glConfig.displayRefreshNumerator / ( double )glConfig.displayRefreshDenominator;
				}
				else if( glConfig.displayFrequency > 0 )
				{
					displayHz = ( double )glConfig.displayFrequency;
				}

				const int curVsyncInterval = r_swapInterval.GetInteger();
				const int curVrrPacing = r_vrrPacing.GetInteger();
				const bool curActiveApp = com_activeApp.GetBool();
				if( curVsyncInterval != s_lastVsyncInterval
						|| fabs( displayHz - s_lastDisplayHz ) > 0.05
						|| curVrrPacing != s_lastVrrPacing
						|| ( curActiveApp && !s_lastActiveApp ) )
				{
					s_vsyncSimDebtUs = 0.0;
					s_hwVsyncBypassDisabled = false;
				}
				s_lastVsyncInterval = curVsyncInterval;
				s_lastDisplayHz = displayHz;
				s_lastVrrPacing = curVrrPacing;
				s_lastActiveApp = curActiveApp;

				const double ts = Max( 0.001, ( double )timescale.GetFloat() );
				if( !IsMultiplayer() && !glConfig.displayIsVRR && displayHz >= 24.0 && curActiveApp && fabs( ts - 1.0 ) < 1e-4 )
				{
					const double ratio = displayHz / targetHz;
					const double nearestDiv = floor( ratio + 0.5 );
					if( nearestDiv >= 1.0 && fabs( ratio - nearestDiv ) / nearestDiv < 0.015 )
					{
						targetHz = displayHz / nearestDiv;
					}
				}

				const double periodUs = 1000000.0 / targetHz;
				const double maxClampUs = ( double )Max( 1, com_deltaTimeClamp.GetInteger() ) * 1000.0;

				const uint64 entryUs = Sys_Microseconds();
				const bool isFirstPacerSample = ( !s_wasSubMsPacer || s_lastPacerMicroSec == 0 || entryUs < s_lastPacerMicroSec );
				if( isFirstPacerSample )
				{
					s_wasSubMsPacer = true;
					s_lastPacerMicroSec = entryUs;
					s_pacerOriginUs = entryUs;
					s_pacerDeadlineRelUs = 0.0;
					s_gameTimeResidualUs = ( double )gameTimeResidual * 1000.0;
				}

				const bool hwVsyncPaced = !s_hwVsyncBypassDisabled
										  && ( deviceManager != NULL )
										  && ( ( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::D3D12
												 && cvarSystem->GetCVarInteger( "r_dxMaxFrameLatency" ) > 0 )
											   || deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN );

				if( InputReplay_IsPlaying() && mapSpawned && !pauseGame && InputReplay_IsBenchUncapped() )
				{
					// InputReplay bench mode: uncapped 1:1 tic-to-render-frame without pacing sleep
					numGameFrames = 1;
					gameFrame += 1;
					gameTimeResidual = 0;
					s_gameTimeResidualUs = 0.0;
					s_lastPacerMicroSec = entryUs;
					s_pacerOriginUs = entryUs;
					s_pacerDeadlineRelUs = 0.0;
					s_vsyncSimDebtUs = 0.0;
				}
				else if( com_fixedTic.GetInteger() > 0 )
				{
					numGameFrames = com_fixedTic.GetInteger();
					gameFrame += numGameFrames;
					gameTimeResidual = 0;
					s_gameTimeResidualUs = 0.0;
					s_lastPacerMicroSec = entryUs;
					s_pacerOriginUs = entryUs;
					s_pacerDeadlineRelUs = 0.0;
					s_vsyncSimDebtUs = 0.0;
				}
				else if( syncNextGameFrame )
				{
					syncNextGameFrame = false;
					gameFrame++;
					numGameFrames++;
					gameTimeResidual = 0;
					s_gameTimeResidualUs = 0.0;
					s_lastPacerMicroSec = entryUs;
					s_pacerOriginUs = entryUs;
					s_pacerDeadlineRelUs = 0.0;
					s_vsyncSimDebtUs = 0.0;
				}
				else if( hwVsyncPaced
						 && !IsMultiplayer()
						 && curVsyncInterval == 2 && !glConfig.displayIsVRR && curActiveApp
						 && displayHz >= 24.0 && fabs( targetHz - displayHz ) < 0.5 && fabs( ts - 1.0 ) < 1e-4 )
				{
					// Hardware VSync (DX12 waitable swapchain or Vulkan eFifo with r_swapInterval 2) at native
					// fixed-refresh rate already paces presentation to VBlank inside SwapCommandBuffers/Present;
					// skip CPU sleep to avoid phase-ratcheting, while tracking sim-time conservation debt to
					// catch driver-forced VSync off / Fast Sync / non-blocking Present.
					const double deltaUs = ( entryUs >= s_lastPacerMicroSec ) ? ( double )( entryUs - s_lastPacerMicroSec ) : 0.0;
					s_lastPacerMicroSec = entryUs;
					const double clampedDeltaUs = Min( deltaUs, maxClampUs );
					s_gameTimeResidualUs += clampedDeltaUs * ts;
					const double preSnapResidualUs = s_gameTimeResidualUs;

					if( s_gameTimeResidualUs >= periodUs * 0.90 && s_gameTimeResidualUs <= periodUs * 1.10 )
					{
						// Healthy single-VBlank cadence (within +/-10% jitter): emit exactly 1 tic with zero drift.
						numGameFrames = 1;
						gameFrame++;
						s_gameTimeResidualUs = 0.0;
					}
					else
					{
						while( s_gameTimeResidualUs >= periodUs )
						{
							s_gameTimeResidualUs -= periodUs;
							gameFrame++;
							numGameFrames++;
						}
						if( numGameFrames > 0 && s_gameTimeResidualUs >= periodUs * 0.95 )
						{
							// Multi-VBlank frame waking slightly shy of an integer multiple of periodUs: complete the tic.
							s_gameTimeResidualUs = 0.0;
							gameFrame++;
							numGameFrames++;
						}
						else if( numGameFrames == 0 )
						{
							// Early VBlank wake / swapchain FIFO refill: emit 1 tic without sleeping in-branch so
							// the hardware swapchain FIFO fills naturally; sim-time debt below catches broken VSync.
							numGameFrames = 1;
							gameFrame++;
							s_gameTimeResidualUs = 0.0;
						}
					}

					if( !isFirstPacerSample )
					{
						const double errUs = ( ( double )numGameFrames * periodUs + s_gameTimeResidualUs ) - preSnapResidualUs;
						s_vsyncSimDebtUs = Max( 0.0, s_vsyncSimDebtUs + errUs - periodUs * 0.005 );
						if( s_vsyncSimDebtUs > periodUs * 4.5 )
						{
							s_hwVsyncBypassDisabled = true;
						}
					}

					gameTimeResidual = ( int )( s_gameTimeResidualUs * 0.001 );
					s_pacerOriginUs = entryUs;
					s_pacerDeadlineRelUs = 0.0;
				}
				else
				{
					const double realStepUs = periodUs / ts;
					bool waitedForDeadline = false;

					if( !com_noSleep.GetBool() )
					{
						// Couple the sleep deadline to the accumulated game-time residual so residual
						// carryover cannot drift independently of s_pacerDeadlineRelUs and cause 2-tic spikes.
						const double elapsedSinceLastUs = ( entryUs >= s_lastPacerMicroSec ) ? ( double )( entryUs - s_lastPacerMicroSec ) : 0.0;
						const double projResUs = s_gameTimeResidualUs + Min( elapsedSinceLastUs, maxClampUs ) * ts;
						if( projResUs >= periodUs )
						{
							// A full game tic is already due: do not sleep; re-anchor phase cleanly.
							s_pacerOriginUs = entryUs;
							s_pacerDeadlineRelUs = 0.0;
							waitedForDeadline = false;
						}
						else
						{
							const double neededFromEntryUs = ( periodUs - projResUs ) / ts;
							s_pacerDeadlineRelUs += realStepUs;
							const double nowRelUs = ( entryUs >= s_pacerOriginUs ) ? ( double )( entryUs - s_pacerOriginUs ) : 0.0;
							const double coupledDeadlineRelUs = nowRelUs + neededFromEntryUs;
							if( nowRelUs >= s_pacerDeadlineRelUs )
							{
								s_pacerOriginUs = entryUs;
								s_pacerDeadlineRelUs = neededFromEntryUs;
							}
							else if( s_pacerDeadlineRelUs > coupledDeadlineRelUs )
							{
								s_pacerDeadlineRelUs = coupledDeadlineRelUs;
							}
							const uint64 targetUs = s_pacerOriginUs + ( uint64 )llround( s_pacerDeadlineRelUs );
							PacerSleepUntilUs( targetUs );
							waitedForDeadline = true;
						}
					}

					for( ;; )
					{
						const uint64 wakeUs = Sys_Microseconds();
						const double deltaUs = ( wakeUs >= s_lastPacerMicroSec ) ? ( double )( wakeUs - s_lastPacerMicroSec ) : 0.0;
						s_lastPacerMicroSec = wakeUs;

						const double clampedDeltaUs = Min( deltaUs, maxClampUs );
						s_gameTimeResidualUs += clampedDeltaUs * ts;

						if( waitedForDeadline && s_gameTimeResidualUs < periodUs && s_gameTimeResidualUs >= periodUs * 0.90 )
						{
							s_gameTimeResidualUs = periodUs;
						}
						waitedForDeadline = false;

						while( s_gameTimeResidualUs >= periodUs )
						{
							s_gameTimeResidualUs -= periodUs;
							gameFrame++;
							numGameFrames++;
						}

						if( numGameFrames > 0 )
						{
							break;
						}

						if( com_noSleep.GetBool() )
						{
							numGameFrames = 1;
							gameFrame += numGameFrames;
							s_gameTimeResidualUs = 0.0;
							s_pacerOriginUs = wakeUs;
							s_pacerDeadlineRelUs = 0.0;
							break;
						}

						const double needUs = Max( 100.0, ( periodUs - s_gameTimeResidualUs ) / ts );
						const uint64 targetUs = wakeUs + ( uint64 )llround( needUs );
						PacerSleepUntilUs( targetUs );
						s_pacerOriginUs = targetUs;
						s_pacerDeadlineRelUs = 0.0;
						waitedForDeadline = true;
					}

					gameTimeResidual = ( int )( s_gameTimeResidualUs * 0.001 );
				}
			}
			else
			{
				s_wasSubMsPacer = false;
				s_vsyncSimDebtUs = 0.0;
				s_hwVsyncBypassDisabled = false;
				s_lastVrrPacing = 0;
				for( ;; )
				{
					const int thisFrameTime = Sys_Milliseconds();
					static int lastFrameTime = thisFrameTime;	// initialized only the first time
					const int deltaMilliseconds = thisFrameTime - lastFrameTime;
					lastFrameTime = thisFrameTime;

					// if there was a large gap in time since the last frame, or the frame
					// rate is very very low, limit the number of frames we will run
					const int clampedDeltaMilliseconds = Min( deltaMilliseconds, com_deltaTimeClamp.GetInteger() );

					gameTimeResidual += clampedDeltaMilliseconds * timescale.GetFloat();

					// InputReplay bench mode: uncapped 1:1 tic-to-render-frame without pacing sleep
					if( InputReplay_IsPlaying() && mapSpawned && !pauseGame && InputReplay_IsBenchUncapped() )
					{
						numGameFrames = 1;
						gameFrame += 1;
						gameTimeResidual = 0;
						break;
					}

					// debug cvar to force multiple game tics
					if( com_fixedTic.GetInteger() > 0 )
					{
						numGameFrames = com_fixedTic.GetInteger();
						gameFrame += numGameFrames;
						gameTimeResidual = 0;
						break;
					}

					if( syncNextGameFrame )
					{
						// don't sleep at all
						syncNextGameFrame = false;
						gameFrame++;
						numGameFrames++;
						gameTimeResidual = 0;
						break;
					}

					for( ;; )
					{
						// How much time to wait before running the next frame,
						// based on com_engineHz
						const int frameDelay = FRAME_TO_MSEC( gameFrame + 1 ) - FRAME_TO_MSEC( gameFrame );
						if( gameTimeResidual < frameDelay )
						{
							break;
						}
						gameTimeResidual -= frameDelay;
						gameFrame++;
						numGameFrames++;
						// if there is enough residual left, we may run additional frames
					}

					if( numGameFrames > 0 )
					{
						// ready to actually run them
						break;
					}

					// if we are vsyncing, we always want to run at least one game
					// frame and never sleep, which might happen due to scheduling issues
					// if we were just looking at real time.
					if( com_noSleep.GetBool() )
					{
						numGameFrames = 1;
						gameFrame += numGameFrames;
						gameTimeResidual = 0;
						break;
					}

					// not enough time has passed to run a frame, as might happen if
					// we don't have vsync on, or the monitor is running at 120hz while
					// com_engineHz is 60, so sleep a bit and check again
					Sys_Sleep( 0 );
				}
			}
		}
		const uint64 mtPaceEndUs = Sys_Microseconds();
		const uint64 paceUs = ( mtPaceEndUs >= mtPaceStartUs ) ? ( mtPaceEndUs - mtPaceStartUs ) : 0;

		// don't run any frames when paused
		// RB: reset numGameFrames here so we use the sleep above
		// and don't run as many frames as possible on the GPU
		if( pauseGame )
		{
			numGameFrames = 0;
		}
		else if( InputReplay_IsPlaying() && mapSpawned && numGameFrames > 1 )
		{
			// Realtime replay mode: clamp to 1 tic per render frame to keep replay 1:1 deterministic
			gameFrame -= ( numGameFrames - 1 );
			numGameFrames = 1;
		}

		//--------------------------------------------
		// It would be better to push as much of this as possible
		// either before or after the renderSystem->SwapCommandBuffers(),
		// because the GPU is completely idle.
		//--------------------------------------------

		uint64 pumpUs = 0;
		const uint64 mtPump1StartUs = Sys_Microseconds();
		// Update session and syncronize to the new session state after sleeping
		session->UpdateSignInManager();
		session->Pump();
		session->ProcessSnapAckQueue();
		const bool hadMapBeforeTransitionPump = mapSpawned;
		PumpMapTransition();
		if( hadMapBeforeTransitionPump && !mapSpawned )
		{
			// A timeout can LeaveGame here. Its UpdateScreen advances frame buffers,
			// invalidating renderCommands and the tic count captured earlier this frame.
			return;
		}

		if( session->GetState() == idSession::LOADING )
		{
			// If the session reports we should be loading a map, load it!
			ExecuteMapChange();
			mapSpawnData.savegameFile = NULL;
			mapSpawnData.stringTableFile = NULL;
			if( !saveInProgress )
			{
				saveFile.Clear( true );
				stringsFile.Clear( true );
			}
			mapSpawnData.persistentPlayerInfo.Clear();
			mapSpawnData.worldTimeBase = 0;
			if( loadTransition == 0 )
			{
				mapSpawnData.gameDriven = false;
			}
			return;
		}
		else if( session->GetState() != idSession::INGAME && mapSpawned && loadTransition == 0 )
		{
			// If the game is running, but the session reports we are not in a game, disconnect
			// This happens when a server disconnects us or we sign out
			LeaveGame();
			return;
		}

		if( mapSpawned && !pauseGame )
		{
			if( IsClient() )
			{
				RunNetworkSnapshotFrame();
			}
		}

		ExecuteReliableMessages();
		if( loadTransition != 0 )
		{
			numGameFrames = 0;
			gameTimeResidual = 0;
		}

		// send frame and mouse events to active guis
		GuiFrameEvents();
		const uint64 mtPump1EndUs = Sys_Microseconds();
		if( mtPump1EndUs > mtPump1StartUs )
		{
			pumpUs += ( mtPump1EndUs - mtPump1StartUs );
		}

		//--------------------------------------------
		// Prepare usercmds and kick off the game processing
		// in a background thread
		//--------------------------------------------

		// get the previous usercmd for bypassed head tracking transform
		const usercmd_t	previousCmd = usercmdGen->GetCurrentUsercmd();

		// WP-RR8 (T1.2): Just-in-time pre-frontend RawInput drain right before building the usercmd
		// so the latest raw mouse reports feed GameTic -> R_RenderView without any post-frontend rotation.
		Sys_DrainRawMouseInput();

		// build a new usercmd
		int deviceNum = session->GetSignInManager().GetMasterInputDevice();
		usercmdGen->BuildCurrentUsercmd( deviceNum );
		if( deviceNum == -1 )
		{
			for( int i = 0; i < MAX_INPUT_DEVICES; i++ )
			{
				Sys_PollJoystickInputEvents( i );
				Sys_EndJoystickInputEvents();
			}
		}
		if( pauseGame )
		{
			usercmdGen->Clear();
		}

		usercmd_t newCmd = usercmdGen->GetCurrentUsercmd();

		// Store server game time - don't let time go past last SS time in case we are extrapolating
		if( IsClient() )
		{
			newCmd.serverGameMilliseconds = Min( Game()->GetServerGameTimeMs(), Game()->GetSSEndTime() );
		}
		else
		{
			newCmd.serverGameMilliseconds = Game()->GetServerGameTimeMs();
		}

		userCmdMgr.MakeReadPtrCurrentForPlayer( Game()->GetLocalClientNum() );

		// Stuff a copy of this userCmd for each game frame we are going to run.
		// Ideally, the usercmds would be built in another thread so you could
		// still get 60hz control accuracy when the game is running slower.
#if defined(USE_DOOMCLASSIC)
		const bool allowInputReplay = mapSpawned && !pauseGame && loadTransition == 0 && !IsPlayingDoomClassic();
#else
		const bool allowInputReplay = mapSpawned && !pauseGame && loadTransition == 0;
#endif
		if( allowInputReplay && InputReplay_IsPlaying() )
		{
			int executedTics = 0;
			for( int i = 0; i < numGameFrames; i++ )
			{
				const int ticGameFrame = gameFrame - numGameFrames + i + 1;
				usercmd_t replayCmd;
				if( !InputReplay_NextReplayTic( replayCmd, ticGameFrame ) )
				{
					break;
				}
				InputReplay_ObserveSubmittedCmd( replayCmd );
				userCmdMgr.PutUserCmdForPlayer( game->GetLocalClientNum(), replayCmd );
				executedTics++;
			}
			if( executedTics < numGameFrames )
			{
				gameFrame -= ( numGameFrames - executedTics );
				numGameFrames = executedTics;
			}
		}
		else
		{
			for( int i = 0 ; i < numGameFrames ; i++ )
			{
				const int ticGameFrame = gameFrame - numGameFrames + i + 1;
				newCmd.clientGameMilliseconds = FRAME_TO_MSEC( ticGameFrame );
				if( allowInputReplay )
				{
					if( InputReplay_IsRecording() )
					{
						InputReplay_RecordTic( newCmd, ticGameFrame );
					}
					InputReplay_ObserveSubmittedCmd( newCmd );
				}
				userCmdMgr.PutUserCmdForPlayer( game->GetLocalClientNum(), newCmd );
			}
		}

		// RB begin
#if defined(USE_DOOMCLASSIC)
		// If we're in Doom or Doom 2, run tics and upload the new texture.
		// SRS - Add check for com_pause cvar to make sure window is in focus - if not classic game should be paused
		if( ( GetCurrentGame() == DOOM_CLASSIC || GetCurrentGame() == DOOM2_CLASSIC ) && !( Dialog().IsDialogPausing() || session->IsSystemUIShowing() || com_pause.GetInteger() ) )
		{
			RunDoomClassicFrame();
		}
#endif
		// RB end

		//puncho start - E-R43-18 (Opus reviewer C of the R4.3 follow-up): a draw out of the frame's order since the swap above (a
		// co-op wipe: StartWipe draws its own frame at once) swapped and drew a newer frame; the list the swap above returned is
		// older, and drawing it now would draw it after that frame with no present between. It is dropped, as the error drop
		// and the early returns above drop a list made stale
		if( renderSystem->GetFrameCount() != frameAtSwap )
		{
			renderCommands = NULL;
		}
		//puncho end

		// start the game / draw command generation thread going in the background
		const uint64 mtSignalWorkUs = Sys_Microseconds();
		gameReturn_t ret = gameThread.RunGameAndDraw( numGameFrames, userCmdMgr, IsClient(), gameFrame - numGameFrames );

		frameTiming.startRenderTime = Sys_Microseconds();

		// foresthale 2014-05-12: also check com_editors as many of them are not particularly thread-safe (editLights for example)
		if( frameSynchronous )
		{
			// in non-smp mode, run the commands we just generated, instead of
			// frame-delayed ones from a background thread
			renderCommands = renderSystem->SwapCommandBuffers_FinishCommandBuffers();
		}

		//----------------------------------------
		// Run the render back end, getting the GPU busy with new commands
		// ASAP to minimize the pipeline bubble.
		//----------------------------------------
		{
			scopedRenderWatchdogPhase_t wdScope( 2 );
			renderSystem->RenderCommandBuffers( renderCommands );
		}
		if( com_sleepRender.GetInteger() > 0 )
		{
			// debug tool to test frame adaption
			Sys_Sleep( com_sleepRender.GetInteger() );
		}
		frameTiming.finishRenderTime = Sys_Microseconds();

		// make sure the game / draw thread has completed
		// This may block if the game is taking longer than the render back end
		const uint64 mtWaitStartUs = Sys_Microseconds();
		gameThread.WaitForThread();
		const uint64 mtWaitThreadEndUs = Sys_Microseconds();
		DrainPrintRelay();
		//puncho - L-D1 (E-R4-4): an error the game thread kept (its tic's, or one of its front end's jobs') is raised here,
		// on the main thread, into this function's catch; the frame it was drawing is never drawn
		gameThread.RaiseError();
		FlushTransitionTimeline();
		Prefetch_Pump();
		if( mapSpawned )
		{
			renderWorld->FinishInteractionSlice();
		}

		// SRS - Use finishSyncTime_EndFrame to record timing just after gameThread.WaitForThread()
		frameTiming.finishSyncTime_EndFrame = Sys_Microseconds();
		const uint64 waitUs = ( frameTiming.finishSyncTime_EndFrame >= mtWaitStartUs ) ? ( frameTiming.finishSyncTime_EndFrame - mtWaitStartUs ) : 0;

		// Send local usermds to the server.
		// This happens after the game frame has run so that prediction data is up to date.
		SendUsercmds( Game()->GetLocalClientNum() );

		// Now that we have an updated game frame, we can send out new snapshots to our clients
		const uint64 mtPump2StartUs = Sys_Microseconds();
		session->Pump(); // Pump to get updated usercmds to relay
		if( loadTransition != 1 && loadTransition != 3 )
		{
			SendSnapshots();
		}
		const uint64 mtPump2EndUs = Sys_Microseconds();
		if( mtPump2EndUs > mtPump2StartUs )
		{
			pumpUs += ( mtPump2EndUs - mtPump2StartUs );
		}

		// Render the sound system using the latest commands from the game thread
		if( pauseGame )
		{
			soundWorld->Pause();
			soundSystem->SetPlayingSoundWorld( menuSoundWorld );
			soundSystem->SetMute( false );
		}
		else
		{
			soundWorld->UnPause();
			soundSystem->SetPlayingSoundWorld( soundWorld );
			soundSystem->SetMute( false );
		}
		// SRS - Mute all sound output when dialog waiting or window not in focus (mutes Doom3, Classic, Cinematic Audio)
		if( Dialog().IsDialogPausing() || session->IsSystemUIShowing() || com_pause.GetInteger() )
		{
			soundSystem->SetMute( true );
		}

		frameTiming.startSoundTime = Sys_Microseconds();	//puncho - R-E6-31: the Sound row, out of Sync
		soundSystem->Render();
		frameTiming.finishSoundTime = Sys_Microseconds();

		if( InputReplay_IsRecording() || InputReplay_IsPlaying() )
		{
			const uint64 frameWallUs = ( frameTiming.finishSoundTime >= frameWallStartUs ) ? ( frameTiming.finishSoundTime - frameWallStartUs ) : 0;
			const uint64 gameUs = ( frameTiming.finishGameTime >= frameTiming.startGameTime ) ? ( frameTiming.finishGameTime - frameTiming.startGameTime ) : 0;
			const uint64 frontendUs = ( frameTiming.finishDrawTime >= frameTiming.finishGameTime ) ? ( frameTiming.finishDrawTime - frameTiming.finishGameTime ) : 0;
			const uint64 syncUs = ( frameTiming.finishSyncTime >= frameTiming.startSyncTime ) ? ( frameTiming.finishSyncTime - frameTiming.startSyncTime ) : 0;
			const uint64 soundUs = ( frameTiming.finishSoundTime >= frameTiming.startSoundTime ) ? ( frameTiming.finishSoundTime - frameTiming.startSoundTime ) : 0;
			InputReplay_EndFrame( frameWallUs, gameUs, frontendUs, time_backend, time_gpu, syncUs, soundUs );
		}

		// process the game return for map changes, etc
		const uint64 mtTailStartUs = Sys_Microseconds();
		ProcessGameReturn( ret );
		const uint64 mtTailEndUs = Sys_Microseconds();
		const uint64 tailUs = ( mtTailEndUs >= mtTailStartUs ) ? ( mtTailEndUs - mtTailStartUs ) : 0;

		idLobbyBase& lobby = session->GetActivePlatformLobbyBase();
		if( lobby.HasActivePeers() )
		{
			if( net_drawDebugHud.GetInteger() == 1 )
			{
				lobby.DrawDebugNetworkHUD();
			}
			if( net_drawDebugHud.GetInteger() == 2 )
			{
				lobby.DrawDebugNetworkHUD2();
			}
			lobby.DrawDebugNetworkHUD_ServerSnapshotMetrics( net_drawDebugHud.GetInteger() == 3 );
		}

		// report timing information
		if( com_speeds.GetBool() )
		{
			static int lastTime = Sys_Milliseconds();
			int	nowTime = Sys_Milliseconds();
			int	com_frameMsec = nowTime - lastTime;
			lastTime = nowTime;
			//puncho - MP-A4 (K26): scratch: the last tic's high-water in the game's scratch arena, read after WaitForThread
			Printf( "frame:%d all:%3d gfr:%3d rf:%3lld bk:%3lld scratch:%4dKB\n", idLib::frameNumber, com_frameMsec, time_gameFrame, time_frontend / 1000, time_backend / 1000, gameScratchStack.GetTicHighWater() >> 10 );
			time_gameFrame = 0;
			time_gameDraw = 0;
		}

		// the FPU stack better be empty at this point or some bad code or compiler bug left values on the stack
		if( !Sys_FPU_StackIsEmpty() )
		{
			Printf( "%s", Sys_FPU_GetState() );
			FatalError( "idCommon::Frame: the FPU stack is not empty at the end of the frame\n" );
		}

		//puncho - P0: all owners have finished; drain once even with no CSV open.
		if( concurrencyStats )
		{
			memset( stats_jobLists, 0, sizeof( stats_jobLists ) );
			for( int i = 0; i < parallelJobManager->GetNumJobLists(); i++ )
			{
				parallelJobManager->ReadAndClearJobListFrameStats( i, stats_jobLists[i] );
			}
		}

		mapMainAllocations = Mem_GetAllocationCount() - frameAllocStart;
		LogMapRows( numGameFrames, concurrencyStats ); //puncho - P0
		LogGateTiming( numGameFrames );

		// WP-RR8 (T1.12): Always-armed per-frame counter-delta hitch autopsy.
		{
			const uint64 hitchNowUs = Sys_Microseconds();
			renderHitchCounters_t curRenderCounters = {};
			R_GetHitchCounters( curRenderCounters );
			renderHitchPhaseCounters_t curPhaseCounters = {};
			R_GetHitchPhaseCounters( curPhaseCounters );
			const uint64 curFeWaitUs = ParallelJob_GetFrontendWaitMicroSec();
			const uint64 curBakeCount = R_GetBakeCount();
			const bool activeAppNow = com_activeApp.GetBool();
			const float thresholdMs = com_hitchThresholdMs.GetFloat();
			const bool loadingOrPaused = pauseGame || !mapSpawned || loadTransition != 0 || insideExecuteMapChange
										 || loadGUI != NULL || LoadPacifierRunning() || loadPacifierBinarizeActive || !activeAppNow
										 || R_IsTakingEnvprobe() || R_IsBaking() || R_IsPipelineWarmUpActive() || renderSystem->IsTakingScreenshot()
										 || ( console != NULL && console->IsModalOpen() );

			if( !g_hitchSnap.valid || g_hitchSnap.frameNumber + 1 != idLib::frameNumber
					|| g_hitchSnap.mapSpawned != mapSpawned || g_hitchSnap.activeApp != activeAppNow
					|| g_hitchSnap.frameSynchronous != frameSynchronous
					|| g_hitchSnap.bakeCount != curBakeCount || loadingOrPaused )
			{
				g_hitchSnap.graceFrames = 3;
			}
			else if( g_hitchSnap.graceFrames > 0 )
			{
				g_hitchSnap.graceFrames--;
			}
			else if( thresholdMs > 0.0f && hitchNowUs > g_hitchSnap.frameEndUs )
			{
				const double frameMs = ( double )( hitchNowUs - g_hitchSnap.frameEndUs ) * 0.001;
				const double expectedPeriodMs = ( com_engineHz_latched > 1.0f ) ? ( 1000.0 / ( double )com_engineHz_latched ) : 16.67;
				if( frameMs > ( double )thresholdMs && frameMs > expectedPeriodMs + 10.0 )
				{
					const uint64 dPso = curRenderCounters.pipelineCompiles - g_hitchSnap.pipelineCompiles;
					const uint64 dPsoUs = curRenderCounters.pipelineCompileUs - g_hitchSnap.pipelineCompileUs;
					const uint64 dImgBytes = curRenderCounters.imageLoadBytes - g_hitchSnap.imageLoadBytes;
					const uint64 dVma = curRenderCounters.vmaAllocs - g_hitchSnap.vmaAllocs;
					const uint64 dTex = curRenderCounters.gpuTexAllocs - g_hitchSnap.gpuTexAllocs;
					const uint64 dFeWaitUs = curFeWaitUs - g_hitchSnap.frontendJobWaitUs;
					const uint64 dSwapAcqUs = ( curPhaseCounters.swapAcquireUs >= g_hitchSnap.swapAcquireUs ) ? ( curPhaseCounters.swapAcquireUs - g_hitchSnap.swapAcquireUs ) : 0;
					const uint64 dSsrRtUs = ( curPhaseCounters.ssrRtUs >= g_hitchSnap.ssrRtUs ) ? ( curPhaseCounters.ssrRtUs - g_hitchSnap.ssrRtUs ) : 0;
					const uint64 dRbCmdsUs = ( curPhaseCounters.rbCmdsUs >= g_hitchSnap.rbCmdsUs ) ? ( curPhaseCounters.rbCmdsUs - g_hitchSnap.rbCmdsUs ) : 0;
					const uint64 dPresentUs = ( curPhaseCounters.presentUs >= g_hitchSnap.presentUs ) ? ( curPhaseCounters.presentUs - g_hitchSnap.presentUs ) : 0;
					const uint64 dCinUs = ( curPhaseCounters.cinematicUs >= g_hitchSnap.cinematicUs ) ? ( curPhaseCounters.cinematicUs - g_hitchSnap.cinematicUs ) : 0;
					const uint64 syncBlockUs = ( frameTiming.finishSyncTime >= frameTiming.startSyncTime ) ? ( frameTiming.finishSyncTime - frameTiming.startSyncTime ) : 0;
					const uint64 renderCpuUs = ( frameTiming.finishRenderTime >= frameTiming.startRenderTime ) ? ( frameTiming.finishRenderTime - frameTiming.startRenderTime ) : 0;
					const uint64 sndUs = ( frameTiming.finishSoundTime >= frameTiming.startSoundTime ) ? ( frameTiming.finishSoundTime - frameTiming.startSoundTime ) : 0;
					const int subViews = Max( 0, stats_frontend.c_numViews - 1 );
					const double gtWakeMs = ( frameTiming.startGameTime >= mtSignalWorkUs ) ? ( double )( frameTiming.startGameTime - mtSignalWorkUs ) * 0.001 : 0.0;
					const double gtDrawMs = ( frameTiming.finishDrawTime >= frameTiming.finishGameTime ) ? ( double )( frameTiming.finishDrawTime - frameTiming.finishGameTime ) * 0.001 : 0.0;
					const double gtGameDrawMs = ( double )g_drawGameUs.load( std::memory_order_relaxed ) * 0.001;
					const double gtImGuiMs = ( double )g_drawImGuiUs.load( std::memory_order_relaxed ) * 0.001;
					const double gtConsoleMs = ( double )g_drawConsoleUs.load( std::memory_order_relaxed ) * 0.001;
					const double wPostMs = ( frameTiming.finishSyncTime_EndFrame >= mtWaitThreadEndUs ) ? ( double )( frameTiming.finishSyncTime_EndFrame - mtWaitThreadEndUs ) * 0.001 : 0.0;

					Printf( "HITCH frame=%d total=%.2fms (thr=%.1fms) | syncBlock=%.2fms feWait=%.2fms prevFe=%.2fms prevRb=%.2fms prevGpu=%.2fms renderCpu=%.2fms game=%dms | pso=%llu(%.2fms) imgLoad=%lluKB vma=%llu tex=%llu | views=%d(sub=%d) shViews=%d shCache(reused=%d,patched=%d,rebuilt=%d,uncached=%d) | bk(acq=%.2fms rt=%.2fms rb=%.2fms cin=%.2fms sub=%.2fms) | mt(ev=%.2fms pace=%.2fms pump=%.2fms wait=%.2fms snd=%.2fms tail=%.2fms) | gt(wake=%.2fms draw=%.2fms gD=%.2fms im=%.2fms con=%.2fms) wPost=%.2fms\n",
							idLib::frameNumber, frameMs, thresholdMs,
							( double )syncBlockUs * 0.001, ( double )dFeWaitUs * 0.001,
							( double )time_frontend * 0.001, ( double )time_backend * 0.001,
							( double )time_gpu * 0.001, ( double )renderCpuUs * 0.001,
							gameThread.GetThreadGameTime(),
							( unsigned long long )dPso, ( double )dPsoUs * 0.001,
							( unsigned long long )( dImgBytes / 1024ULL ),
							( unsigned long long )dVma, ( unsigned long long )dTex,
							stats_frontend.c_numViews, subViews, stats_backend.c_shadowViews,
							stats_frontend.c_shadowCacheUnitsReused, stats_frontend.c_shadowCacheUnitsPatched,
							stats_frontend.c_shadowCacheUnitsRebuilt, stats_frontend.c_shadowCacheUnitsUncached,
							( double )dSwapAcqUs * 0.001, ( double )dSsrRtUs * 0.001,
							( double )dRbCmdsUs * 0.001, ( double )dCinUs * 0.001, ( double )dPresentUs * 0.001,
							( double )evUs * 0.001, ( double )paceUs * 0.001,
							( double )pumpUs * 0.001, ( double )waitUs * 0.001,
							( double )sndUs * 0.001, ( double )tailUs * 0.001,
							gtWakeMs, gtDrawMs, gtGameDrawMs, gtImGuiMs, gtConsoleMs, wPostMs );
				}
			}

			g_hitchSnap.frameEndUs = hitchNowUs;
			g_hitchSnap.pipelineCompiles = curRenderCounters.pipelineCompiles;
			g_hitchSnap.pipelineCompileUs = curRenderCounters.pipelineCompileUs;
			g_hitchSnap.imageLoadBytes = curRenderCounters.imageLoadBytes;
			g_hitchSnap.vmaAllocs = curRenderCounters.vmaAllocs;
			g_hitchSnap.gpuTexAllocs = curRenderCounters.gpuTexAllocs;
			g_hitchSnap.frontendJobWaitUs = curFeWaitUs;
			g_hitchSnap.swapAcquireUs = curPhaseCounters.swapAcquireUs;
			g_hitchSnap.ssrRtUs = curPhaseCounters.ssrRtUs;
			g_hitchSnap.rbCmdsUs = curPhaseCounters.rbCmdsUs;
			g_hitchSnap.presentUs = curPhaseCounters.presentUs;
			g_hitchSnap.cinematicUs = curPhaseCounters.cinematicUs;
			g_hitchSnap.bakeCount = curBakeCount;
			g_hitchSnap.mapSpawned = mapSpawned;
			g_hitchSnap.activeApp = activeAppNow;
			g_hitchSnap.frameSynchronous = frameSynchronous;
			g_hitchSnap.frameNumber = idLib::frameNumber;
			g_hitchSnap.valid = true;
		}

		mainFrameTiming = frameTiming;

		session->GetSaveGameManager().Pump();
		//puncho - P0: endpoint after the save-manager pump, logging and all ordinary frame work
		if( concurrencyStats )
		{
			concurrencyFrameEnd = Sys_Microseconds();
			concurrencyRenderStart = frameTiming.startRenderTime;
			concurrencyEndFrame = idLib::frameNumber;
		}
	}
	catch( idException& )
	{
		DrainPrintRelay();
		//puncho - concurrency RA2-04: a bake that this error unwound restores its settings and frees what it held
		extern void R_BakeEndAfterError();
		R_BakeEndAfterError();
		// an ERP_DROP was thrown
		LoadPhase( LOAD_PHASE_COUNT );	//puncho - P2b.0.4b: a load it cut short ends its timeline unwritten, the span switch with it
#if defined(USE_DOOMCLASSIC)
		if( currentGame == DOOM_CLASSIC || currentGame == DOOM2_CLASSIC )
		{
			return;
		}
#endif

		// kill loading gui
		delete loadGUI;
		loadGUI = NULL;

		//puncho start - R4: the frame the game drew before the error may still wait for the back end, and idCommonLocal::Error
		// has stopped the game, which freed the world that frame points at. LeaveGame's UpdateScreen would draw it: with
		// 32,760 entities freed, the back end read freed memory in RenderInteractions (a full entity table's "no free
		// entities", thrown from a console command). Take the waiting list off the renderer undrawn, as this function's
		// early return does with a list that a transition's LeaveGame made stale
		gameThread.WaitForThread();
		gameThread.ClearError();	//puncho - L-D1 (E-R4-4): an error the game thread kept as well is dropped with this one
		Prefetch_Clear();
		renderSystem->SwapCommandBuffers( &time_frontend, &time_backend, &time_moc, &time_gpu, &stats_backend, &stats_frontend );
		//puncho end

		//puncho - DLE6r2 (AXR2M-R1-2): an error that unwound a load (a damaged save among them) skips the frame's own
		// clear of the load's file pointers after ExecuteMapChange; they would point at the dead load's files, and the next
		// map or New Game would read them as a save to restore
		mapSpawnData.savegameFile = NULL;
		mapSpawnData.stringTableFile = NULL;
		if( !saveInProgress )
		{
			saveFile.Clear( true );
			stringsFile.Clear( true );
		}

		// drop back to main menu
		LeaveGame();

		// force the console open to show error messages
		console->Open();
		return;
	}
}

// RB begin
#if defined(USE_DOOMCLASSIC)

/*
=================
idCommonLocal::RunDoomClassicFrame
=================
*/
void idCommonLocal::RunDoomClassicFrame()
{
	static int doomTics = 0;

	if( DoomLib::expansionDirty )
	{

		// re-Initialize the Doom Engine.
		DoomLib::Interface.Shutdown();
		DoomLib::Interface.Startup( 1, false );
		DoomLib::expansionDirty = false;
	}


	if( DoomLib::Interface.Frame( doomTics, &userCmdMgr ) )
	{
		Globals* data = ( Globals* )DoomLib::GetGlobalData( 0 );

		idArray< unsigned int, 256 > palette;
		std::copy( data->XColorMap, data->XColorMap + palette.Num(), palette.Ptr() );

		// Do the palette lookup.
		for( int row = 0; row < DOOMCLASSIC_RENDERHEIGHT; ++row )
		{
			for( int column = 0; column < DOOMCLASSIC_RENDERWIDTH; ++column )
			{
				const int doomScreenPixelIndex = row * DOOMCLASSIC_RENDERWIDTH + column;
				const byte paletteIndex = data->screens[0][doomScreenPixelIndex];
				const unsigned int paletteColor = palette[paletteIndex];
				const byte red = ( paletteColor & 0xFF000000 ) >> 24;
				const byte green = ( paletteColor & 0x00FF0000 ) >> 16;
				const byte blue = ( paletteColor & 0x0000FF00 ) >> 8;

				const int imageDataPixelIndex = row * DOOMCLASSIC_RENDERWIDTH * DOOMCLASSIC_BYTES_PER_PIXEL + column * DOOMCLASSIC_BYTES_PER_PIXEL;
				doomClassicImageData[imageDataPixelIndex]		= red;
				doomClassicImageData[imageDataPixelIndex + 1]	= green;
				doomClassicImageData[imageDataPixelIndex + 2]	= blue;
				doomClassicImageData[imageDataPixelIndex + 3]	= 255;
			}
		}
	}

	renderSystem->UploadImage( "_doomClassic", doomClassicImageData.Ptr(), DOOMCLASSIC_RENDERWIDTH, DOOMCLASSIC_RENDERHEIGHT );
	doomTics++;
}

#endif
// RB end

