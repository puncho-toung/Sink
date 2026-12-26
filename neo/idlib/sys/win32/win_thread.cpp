/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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

/*
================================================================================================
================================================================================================
*/

#define MS_VC_EXCEPTION 0x406D1388

#ifndef STACK_SIZE_PARAM_IS_A_RESERVATION
	// MinGW doesn't seem to have this
	#define STACK_SIZE_PARAM_IS_A_RESERVATION 0x00010000
#endif

// WP-RR8 (T1.6): Dynamic Win10/11 EcoQoS opt-out and WaitOnAddress resolution.
// Resolved dynamically so idlib/rbdmap do not require linking Synchronization.lib and stay
// clean across Windows SDK versions.
typedef struct rr8_THREAD_POWER_THROTTLING_STATE
{
	ULONG Version;
	ULONG ControlMask;
	ULONG StateMask;
} rr8_THREAD_POWER_THROTTLING_STATE;

static const DWORD RR8_ThreadPowerThrottling = 3; // THREAD_INFORMATION_CLASS::ThreadPowerThrottling
static const ULONG RR8_THREAD_POWER_THROTTLING_CURRENT_VERSION = 1;
static const ULONG RR8_THREAD_POWER_THROTTLING_EXECUTION_SPEED = 0x1;

typedef BOOL ( WINAPI* PFN_SetThreadInformation )( HANDLE, DWORD, LPVOID, DWORD );
typedef BOOL ( WINAPI* PFN_WaitOnAddress )( volatile VOID*, PVOID, SIZE_T, DWORD );
typedef VOID ( WINAPI* PFN_WakeByAddressSingle )( PVOID );
typedef VOID ( WINAPI* PFN_WakeByAddressAll )( PVOID );

static INIT_ONCE					g_winThreadApiOnce = INIT_ONCE_STATIC_INIT;
static PFN_SetThreadInformation		g_pSetThreadInformation = NULL;
static PFN_WaitOnAddress			g_pWaitOnAddress = NULL;
static PFN_WakeByAddressSingle		g_pWakeByAddressSingle = NULL;
static PFN_WakeByAddressAll			g_pWakeByAddressAll = NULL;
static bool							g_hasWaitOnAddress = false;
static bool							g_enableSignalSpin = false;
static LARGE_INTEGER				g_qpcFreq = {};

static BOOL CALLBACK InitWinThreadApisOnce( PINIT_ONCE, PVOID, PVOID* )
{
	QueryPerformanceFrequency( &g_qpcFreq );

	SYSTEM_INFO sysInfo = {};
	GetSystemInfo( &sysInfo );
	g_enableSignalSpin = ( sysInfo.dwNumberOfProcessors >= 8 );

	HMODULE hKernel32 = GetModuleHandleA( "kernel32.dll" );
	if( hKernel32 != NULL )
	{
		g_pSetThreadInformation = ( PFN_SetThreadInformation )GetProcAddress( hKernel32, "SetThreadInformation" );
	}

	HMODULE hSynch = GetModuleHandleA( "kernelbase.dll" );
	if( hSynch != NULL )
	{
		g_pWaitOnAddress = ( PFN_WaitOnAddress )GetProcAddress( hSynch, "WaitOnAddress" );
		g_pWakeByAddressSingle = ( PFN_WakeByAddressSingle )GetProcAddress( hSynch, "WakeByAddressSingle" );
		g_pWakeByAddressAll = ( PFN_WakeByAddressAll )GetProcAddress( hSynch, "WakeByAddressAll" );
	}
	if( g_pWaitOnAddress == NULL || g_pWakeByAddressSingle == NULL || g_pWakeByAddressAll == NULL )
	{
		HMODULE hApiSet = LoadLibraryA( "api-ms-win-core-synch-l1-2-0.dll" );
		if( hApiSet != NULL )
		{
			g_pWaitOnAddress = ( PFN_WaitOnAddress )GetProcAddress( hApiSet, "WaitOnAddress" );
			g_pWakeByAddressSingle = ( PFN_WakeByAddressSingle )GetProcAddress( hApiSet, "WakeByAddressSingle" );
			g_pWakeByAddressAll = ( PFN_WakeByAddressAll )GetProcAddress( hApiSet, "WakeByAddressAll" );
		}
	}
	g_hasWaitOnAddress = ( g_pWaitOnAddress != NULL && g_pWakeByAddressSingle != NULL && g_pWakeByAddressAll != NULL );
	return TRUE;
}

static ID_INLINE void InitWinThreadApis()
{
	InitOnceExecuteOnce( &g_winThreadApiOnce, InitWinThreadApisOnce, NULL, NULL );
}

static void Sys_DisableThreadEcoQoS( HANDLE hThread )
{
	InitWinThreadApis();
	if( g_pSetThreadInformation == NULL || hThread == NULL )
	{
		return;
	}
	rr8_THREAD_POWER_THROTTLING_STATE throttling;
	throttling.Version = RR8_THREAD_POWER_THROTTLING_CURRENT_VERSION;
	throttling.ControlMask = RR8_THREAD_POWER_THROTTLING_EXECUTION_SPEED;
	throttling.StateMask = 0; // Explicitly opt out of EcoQoS throttling; never hard-pin core affinity.
	g_pSetThreadInformation( hThread, RR8_ThreadPowerThrottling, &throttling, sizeof( throttling ) );
}

void Sys_DisableCurrentThreadEcoQoS()
{
	Sys_DisableThreadEcoQoS( GetCurrentThread() );
}

typedef struct tagTHREADNAME_INFO
{
	DWORD dwType;		// Must be 0x1000.
	LPCSTR szName;		// Pointer to name (in user addr space).
	DWORD dwThreadID;	// Thread ID (-1=caller thread).
	DWORD dwFlags;		// Reserved for future use, must be zero.
} THREADNAME_INFO;

/*
========================
Sys_SetThreadName

caedes: This should be seen as a helper-function for Sys_CreateThread() only.
        (re)setting the name of a running thread seems like a bad idea and
        currently (fresh d3 bfg source) isn't done anyway.
        Furthermore SDL doesn't support it

========================
*/
static void Sys_SetThreadName( DWORD threadID, const char* name )
{
#ifdef _MSC_VER
	// this ugly mess is the official way to set a thread name on windows..
	// see http://msdn.microsoft.com/en-us/library/xcb2z8hs.aspx


	THREADNAME_INFO info;
	info.dwType = 0x1000;
	info.szName = name;
	info.dwThreadID = threadID;
	info.dwFlags = 0;

	__try
	{
		RaiseException( MS_VC_EXCEPTION, 0, sizeof( info ) / sizeof( DWORD ), ( const ULONG_PTR* )&info );
	}
	// this much is just to keep /analyze quiet
	__except( GetExceptionCode() == MS_VC_EXCEPTION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH )
	{
		info.dwFlags = 0;
	}
#endif
}

/*
========================
Sys_Createthread
========================
*/
uintptr_t Sys_CreateThread( xthread_t function, void* parms, xthreadPriority priority, const char* name, core_t core, int stackSize, bool suspended )
{

	DWORD flags = ( suspended ? CREATE_SUSPENDED : 0 );
	// Without this flag the 'dwStackSize' parameter to CreateThread specifies the "Stack Commit Size"
	// and the "Stack Reserve Size" is set to the value specified at link-time.
	// With this flag the 'dwStackSize' parameter to CreateThread specifies the "Stack Reserve Size"
	// and the �Stack Commit Size� is set to the value specified at link-time.
	// For various reasons (some of which historic) we reserve a large amount of stack space in the
	// project settings. By setting this flag and by specifying 64 kB for the "Stack Commit Size" in
	// the project settings we can create new threads with a much smaller reserved (and committed)
	// stack space. It is very important that the "Stack Commit Size" is set to a small value in
	// the project settings. If it is set to a large value we may be both reserving and committing
	// a lot of memory by setting the STACK_SIZE_PARAM_IS_A_RESERVATION flag. There are some
	// 50 threads allocated for normal game play. If, for instance, the commit size is set to 16 MB
	// then by adding this flag we would be reserving and committing 50 x 16 = 800 MB of memory.
	// On the other hand, if this flag is not set and the "Stack Reserve Size" is set to 16 MB in the
	// project settings, then we would still be reserving 50 x 16 = 800 MB of virtual address space.
	flags |= STACK_SIZE_PARAM_IS_A_RESERVATION;

	DWORD threadId;
	HANDLE handle = CreateThread(	NULL,	// LPSECURITY_ATTRIBUTES lpsa, //-V513
									stackSize,
									( LPTHREAD_START_ROUTINE )function,
									parms,
									flags,
									&threadId );
	if( handle == 0 )
	{
		idLib::common->FatalError( "CreateThread error: %i", GetLastError() );
		return ( uintptr_t )0;
	}
	// TODO: when writing the SDL backend, just use this name when creating the thread
	Sys_SetThreadName( threadId, name );
	if( priority == THREAD_HIGHEST )
	{
		SetThreadPriority( ( HANDLE )handle, THREAD_PRIORITY_HIGHEST );		//  we better sleep enough to do this
	}
	else if( priority == THREAD_ABOVE_NORMAL )
	{
		SetThreadPriority( ( HANDLE )handle, THREAD_PRIORITY_ABOVE_NORMAL );
	}
	else if( priority == THREAD_BELOW_NORMAL )
	{
		SetThreadPriority( ( HANDLE )handle, THREAD_PRIORITY_BELOW_NORMAL );
	}
	else if( priority == THREAD_LOWEST )
	{
		SetThreadPriority( ( HANDLE )handle, THREAD_PRIORITY_LOWEST );
	}

	// WP-RR8 (T1.6): Opt frame-critical threads (NORMAL+ workers and Game/Draw) out of Win11 EcoQoS
	// execution-speed throttling without hard-pinning P/E core affinity masks. Background pools
	// (e.g. JOBLIST_BACKGROUND / JLBkg_*) remain BELOW_NORMAL and EcoQoS-eligible.
	if( priority >= THREAD_NORMAL || ( name != NULL && idStr::Cmp( name, "Game/Draw" ) == 0 ) )
	{
		Sys_DisableThreadEcoQoS( handle );
	}

	// Under Windows, we don't set the thread affinity and let the OS deal with scheduling

	return ( uintptr_t )handle;
}


/*
========================
Sys_GetCurrentThreadID
========================
*/
uintptr_t Sys_GetCurrentThreadID()
{
	return GetCurrentThreadId();
}

/*
========================
Sys_DestroyThread
========================
*/
void Sys_DestroyThread( uintptr_t threadHandle )
{
	if( threadHandle == 0 )
	{
		return;
	}
	WaitForSingleObject( ( HANDLE )threadHandle, INFINITE );
	CloseHandle( ( HANDLE )threadHandle );
}

/*
========================
Sys_Yield
========================
*/
void Sys_Yield()
{
	SwitchToThread();
}

/*
================================================================================================

	Signal

================================================================================================
*/

// P0-2: Pack { signaled (bit 0), waiters (bits 1..15, max 32767), generation (bits 16..31) }
// into one 32-bit atomic word so Sys_SignalRaise() performs ONE CAS and NEVER dereferences *s
// afterward (a woken waiter may immediately destroy *s on stack or heap).
static const uint32 WIN_SIGNAL_SIGNALED_BIT = 0x00000001u;
static const uint32 WIN_SIGNAL_WAITERS_SHIFT = 1u;
static const uint32 WIN_SIGNAL_WAITERS_MASK = 0x00007FFFu;
static const uint32 WIN_SIGNAL_WAITERS_STEP = ( 1u << WIN_SIGNAL_WAITERS_SHIFT );
static const uint32 WIN_SIGNAL_GEN_SHIFT = 16u;

struct alignas( 64 ) winSignalState_t
{
	volatile LONG	stateWord;			// bit 0: signaled, bits 1..15: waiters, bits 16..31: generation (manual-reset)
	bool			manualReset;
	bool			useWaitOnAddress;
	HANDLE			fallbackEvent;
};

static_assert( sizeof( winSignalState_t ) <= 64, "winSignalState_t must fit inside one 64-byte cache line" );
static_assert( sizeof( signalHandle_t ) >= 128, "signalHandle_t must hold a 64-byte-aligned winSignalState_t" );

static ID_INLINE winSignalState_t* GetWinSignalState( signalHandle_t& handle )
{
	const uintptr_t raw = reinterpret_cast< uintptr_t >( handle.storage );
	const uintptr_t aligned = ( raw + 63u ) & ~static_cast< uintptr_t >( 63u );
	return reinterpret_cast< winSignalState_t* >( aligned );
}

/*
========================
Sys_SignalCreate
========================
*/
void Sys_SignalCreate( signalHandle_t& handle, bool manualReset )
{
	InitWinThreadApis();
	memset( handle.storage, 0, sizeof( handle.storage ) );
	winSignalState_t* s = GetWinSignalState( handle );
	s->stateWord = 0;
	s->manualReset = manualReset;
	s->useWaitOnAddress = g_hasWaitOnAddress;
	s->fallbackEvent = g_hasWaitOnAddress ? NULL : CreateEvent( NULL, manualReset, FALSE, NULL );
}

/*
========================
Sys_SignalDestroy
========================
*/
void Sys_SignalDestroy( signalHandle_t& handle )
{
	winSignalState_t* s = GetWinSignalState( handle );
	if( s->fallbackEvent != NULL )
	{
		CloseHandle( s->fallbackEvent );
		s->fallbackEvent = NULL;
	}
	s->stateWord = 0;
}

/*
========================
Sys_SignalRaise
========================
*/
void Sys_SignalRaise( signalHandle_t& handle )
{
	winSignalState_t* s = GetWinSignalState( handle );
	const bool manualReset = s->manualReset;
	const bool useWaitOnAddress = s->useWaitOnAddress;
	if( !useWaitOnAddress )
	{
		SetEvent( s->fallbackEvent );
		return;
	}

	// Capture the wait address before the atomic transition; after the CAS succeeds, a woken
	// waiter may immediately destroy *s, so *s MUST NOT be read or written again.
	// Windows WakeByAddressSingle/All only hash the pointer value and never dereference it.
	LONG* const addr = const_cast< LONG* >( &s->stateWord );

	LONG oldWord = InterlockedCompareExchange( &s->stateWord, 0, 0 );
	for( ;; )
	{
		const uint32 oldU = static_cast< uint32 >( oldWord );
		uint32 nextU = oldU | WIN_SIGNAL_SIGNALED_BIT;
		if( manualReset )
		{
			const uint32 nextGen = ( ( oldU >> WIN_SIGNAL_GEN_SHIFT ) + 1u ) & 0xFFFFu;
			nextU = ( nextU & 0x0000FFFFu ) | ( nextGen << WIN_SIGNAL_GEN_SHIFT );
		}
		const LONG nextWord = static_cast< LONG >( nextU );
		const LONG prev = InterlockedCompareExchange( &s->stateWord, nextWord, oldWord );
		if( prev == oldWord )
		{
			const uint32 oldWaiters = ( oldU >> WIN_SIGNAL_WAITERS_SHIFT ) & WIN_SIGNAL_WAITERS_MASK;
			if( oldWaiters > 0u )
			{
				if( manualReset )
				{
					g_pWakeByAddressAll( addr );
				}
				else
				{
					g_pWakeByAddressSingle( addr );
				}
			}
			return;
		}
		oldWord = prev;
	}
}

/*
========================
Sys_SignalClear
========================
*/
void Sys_SignalClear( signalHandle_t& handle )
{
	winSignalState_t* s = GetWinSignalState( handle );
	if( !s->useWaitOnAddress )
	{
		ResetEvent( s->fallbackEvent );
		return;
	}

	LONG oldWord = InterlockedCompareExchange( &s->stateWord, 0, 0 );
	for( ;; )
	{
		const uint32 oldU = static_cast< uint32 >( oldWord );
		if( ( oldU & WIN_SIGNAL_SIGNALED_BIT ) == 0u )
		{
			return;
		}
		const LONG nextWord = static_cast< LONG >( oldU & ~WIN_SIGNAL_SIGNALED_BIT );
		const LONG prev = InterlockedCompareExchange( &s->stateWord, nextWord, oldWord );
		if( prev == oldWord )
		{
			return;
		}
		oldWord = prev;
	}
}

/*
========================
Sys_SignalWait
========================
*/
bool Sys_SignalWait( signalHandle_t& handle, int timeout )
{
	winSignalState_t* s = GetWinSignalState( handle );
	if( !s->useWaitOnAddress )
	{
		DWORD result = WaitForSingleObject( s->fallbackEvent, timeout == idSysSignal::WAIT_INFINITE ? INFINITE : timeout );
		assert( result == WAIT_OBJECT_0 || ( timeout != idSysSignal::WAIT_INFINITE && result == WAIT_TIMEOUT ) );
		return ( result == WAIT_OBJECT_0 );
	}

	const bool manualReset = s->manualReset;

	auto tryAcquireAuto = [s]() -> bool
	{
		LONG cur = InterlockedCompareExchange( &s->stateWord, 0, 0 );
		for( ;; )
		{
			const uint32 curU = static_cast< uint32 >( cur );
			if( ( curU & WIN_SIGNAL_SIGNALED_BIT ) == 0u )
			{
				return false;
			}
			const LONG nextWord = static_cast< LONG >( curU & ~WIN_SIGNAL_SIGNALED_BIT );
			const LONG prev = InterlockedCompareExchange( &s->stateWord, nextWord, cur );
			if( prev == cur )
			{
				return true;
			}
			cur = prev;
		}
	};

	// Fast user-space acquire path (zero kernel transitions).
	// For manual-reset signals, capture the 16-bit generation atomically with signaled so a concurrent
	// Raise()+Clear() pulse after we begin waiting is always observed via gen != startGen.
	const uint32 initU = static_cast< uint32 >( InterlockedCompareExchange( &s->stateWord, 0, 0 ) );
	const uint32 startGen = ( initU >> WIN_SIGNAL_GEN_SHIFT ) & 0xFFFFu;
	if( manualReset )
	{
		if( ( initU & WIN_SIGNAL_SIGNALED_BIT ) != 0u )
		{
			return true;
		}
	}
	else if( ( initU & WIN_SIGNAL_SIGNALED_BIT ) != 0u )
	{
		if( tryAcquireAuto() )
		{
			return true;
		}
	}

	if( timeout == 0 )
	{
		return false;
	}

	// Short user-space spin on >= 8 logical core systems to absorb sub-microsecond job-wakeup latency.
	if( g_enableSignalSpin )
	{
		for( int spin = 0; spin < 100; spin++ )
		{
			const uint32 curU = static_cast< uint32 >( s->stateWord );
			if( manualReset )
			{
				if( ( curU & WIN_SIGNAL_SIGNALED_BIT ) != 0u || ( ( curU >> WIN_SIGNAL_GEN_SHIFT ) & 0xFFFFu ) != startGen )
				{
					const uint32 acqU = static_cast< uint32 >( InterlockedCompareExchange( &s->stateWord, 0, 0 ) );
					if( ( acqU & WIN_SIGNAL_SIGNALED_BIT ) != 0u || ( ( acqU >> WIN_SIGNAL_GEN_SHIFT ) & 0xFFFFu ) != startGen )
					{
						return true;
					}
				}
			}
			else if( ( curU & WIN_SIGNAL_SIGNALED_BIT ) != 0u )
			{
				if( tryAcquireAuto() )
				{
					return true;
				}
			}
			YieldProcessor();
		}
	}

	const bool infinite = ( timeout == idSysSignal::WAIT_INFINITE || timeout < 0 );
	LONGLONG deadlineTicks = 0;
	if( !infinite && g_qpcFreq.QuadPart > 0 )
	{
		LARGE_INTEGER now = {};
		QueryPerformanceCounter( &now );
		deadlineTicks = now.QuadPart + ( ( LONGLONG )timeout * g_qpcFreq.QuadPart ) / 1000LL;
	}

	auto unregisterAndTryAcquire = [s, manualReset, startGen]( bool waiterRegistered ) -> bool
	{
		LONG post = InterlockedCompareExchange( &s->stateWord, 0, 0 );
		for( ;; )
		{
			const uint32 postU = static_cast< uint32 >( post );
			const uint32 w = ( postU >> WIN_SIGNAL_WAITERS_SHIFT ) & WIN_SIGNAL_WAITERS_MASK;
			uint32 nextU = ( waiterRegistered && w > 0u ) ? ( postU - WIN_SIGNAL_WAITERS_STEP ) : postU;
			bool tryAcquire = false;
			if( manualReset )
			{
				tryAcquire = ( ( postU & WIN_SIGNAL_SIGNALED_BIT ) != 0u )
							 || ( ( ( postU >> WIN_SIGNAL_GEN_SHIFT ) & 0xFFFFu ) != startGen );
			}
			else if( ( postU & WIN_SIGNAL_SIGNALED_BIT ) != 0u )
			{
				nextU &= ~WIN_SIGNAL_SIGNALED_BIT;
				tryAcquire = true;
			}
			const LONG nextWord = static_cast< LONG >( nextU );
			const LONG prev = InterlockedCompareExchange( &s->stateWord, nextWord, post );
			if( prev == post )
			{
				return tryAcquire;
			}
			post = prev;
		}
	};

	for( ;; )
	{
		// Atomically either acquire (if signaled / generation advanced) or register as a waiter.
		LONG registeredWord = 0;
		bool acquired = false;
		bool waiterRegistered = false;
		LONG cur = InterlockedCompareExchange( &s->stateWord, 0, 0 );
		for( ;; )
		{
			const uint32 curU = static_cast< uint32 >( cur );
			if( manualReset )
			{
				if( ( curU & WIN_SIGNAL_SIGNALED_BIT ) != 0u || ( ( curU >> WIN_SIGNAL_GEN_SHIFT ) & 0xFFFFu ) != startGen )
				{
					acquired = true;
					break;
				}
			}
			else if( ( curU & WIN_SIGNAL_SIGNALED_BIT ) != 0u )
			{
				const LONG consumed = static_cast< LONG >( curU & ~WIN_SIGNAL_SIGNALED_BIT );
				const LONG prev = InterlockedCompareExchange( &s->stateWord, consumed, cur );
				if( prev == cur )
				{
					acquired = true;
					break;
				}
				cur = prev;
				continue;
			}

			const uint32 curWaiters = ( curU >> WIN_SIGNAL_WAITERS_SHIFT ) & WIN_SIGNAL_WAITERS_MASK;
			assert( curWaiters < WIN_SIGNAL_WAITERS_MASK );
			const bool canInc = ( curWaiters < WIN_SIGNAL_WAITERS_MASK );
			const LONG nextWord = static_cast< LONG >( canInc ? ( curU + WIN_SIGNAL_WAITERS_STEP ) : curU );
			const LONG prev = InterlockedCompareExchange( &s->stateWord, nextWord, cur );
			if( prev == cur )
			{
				registeredWord = nextWord;
				waiterRegistered = canInc;
				break;
			}
			cur = prev;
		}
		if( acquired )
		{
			return true;
		}

		DWORD waitMs = INFINITE;
		if( !infinite )
		{
			if( g_qpcFreq.QuadPart > 0 )
			{
				LARGE_INTEGER now = {};
				QueryPerformanceCounter( &now );
				const LONGLONG remTicks = deadlineTicks - now.QuadPart;
				if( remTicks <= 0 )
				{
					return unregisterAndTryAcquire( waiterRegistered );
				}
				const LONGLONG remMs = ( remTicks * 1000LL + g_qpcFreq.QuadPart - 1LL ) / g_qpcFreq.QuadPart;
				waitMs = ( remMs > ( LONGLONG )0xFFFFFFFEu ) ? 0xFFFFFFFEu : static_cast< DWORD >( remMs );
			}
			else
			{
				waitMs = static_cast< DWORD >( timeout );
			}
		}

		LONG expected = registeredWord;
		const BOOL ok = g_pWaitOnAddress( &s->stateWord, &expected, sizeof( LONG ), waitMs );
		const DWORD err = ok ? ERROR_SUCCESS : GetLastError();

		if( unregisterAndTryAcquire( waiterRegistered ) )
		{
			return true;
		}

		if( !infinite && !ok && err == ERROR_TIMEOUT )
		{
			if( g_qpcFreq.QuadPart <= 0 )
			{
				return false;
			}
			LARGE_INTEGER now = {};
			QueryPerformanceCounter( &now );
			if( now.QuadPart >= deadlineTicks )
			{
				return false;
			}
		}
	}
}

/*
================================================================================================

	Mutex

================================================================================================
*/

/*
========================
Sys_MutexCreate
========================
*/
void Sys_MutexCreate( mutexHandle_t& handle )
{
	InitializeCriticalSection( &handle );
}

/*
========================
Sys_MutexDestroy
========================
*/
void Sys_MutexDestroy( mutexHandle_t& handle )
{
	DeleteCriticalSection( &handle );
}

/*
========================
Sys_MutexLock
========================
*/
bool Sys_MutexLock( mutexHandle_t& handle, bool blocking )
{
	if( TryEnterCriticalSection( &handle ) == 0 )
	{
		if( !blocking )
		{
			return false;
		}
		EnterCriticalSection( &handle );
	}
	return true;
}

/*
========================
Sys_MutexUnlock
========================
*/
void Sys_MutexUnlock( mutexHandle_t& handle )
{
	LeaveCriticalSection( & handle );
}

/*
================================================================================================

	Interlocked Integer

================================================================================================
*/

/*
========================
Sys_InterlockedIncrement
========================
*/
interlockedInt_t Sys_InterlockedIncrement( interlockedInt_t& value )
{
	// TODO: SDL_AtomicIncRef
#ifdef InterlockedIncrementAcquire
	// googling suggests that some experimental mingw code supports this too..
	return InterlockedIncrementAcquire( & value );
#elif defined(__GNUC__)
	return __sync_add_and_fetch( &value, 1 );
#endif
}

/*
========================
Sys_InterlockedDecrement
========================
*/
interlockedInt_t Sys_InterlockedDecrement( interlockedInt_t& value )
{
	// TODO: SDL_AtomicDecRef
#ifdef InterlockedDecrementRelease
	return InterlockedDecrementRelease( & value );
#elif defined(__GNUC__)
	return __sync_sub_and_fetch( &value, 1 );
#endif
}

/*
========================
Sys_InterlockedAdd
========================
*/
interlockedInt_t Sys_InterlockedAdd( interlockedInt_t& value, interlockedInt_t i )
{
	return InterlockedExchangeAdd( & value, i ) + i;
}

/*
========================
Sys_InterlockedSub
========================
*/
interlockedInt_t Sys_InterlockedSub( interlockedInt_t& value, interlockedInt_t i )
{
	return InterlockedExchangeAdd( & value, - i ) - i;
}

/*
========================
Sys_InterlockedExchange
========================
*/
interlockedInt_t Sys_InterlockedExchange( interlockedInt_t& value, interlockedInt_t exchange )
{
	return InterlockedExchange( & value, exchange );
}

/*
========================
Sys_InterlockedCompareExchange
========================
*/
interlockedInt_t Sys_InterlockedCompareExchange( interlockedInt_t& value, interlockedInt_t comparand, interlockedInt_t exchange )
{
	return InterlockedCompareExchange( & value, exchange, comparand );
}

/*
================================================================================================

	Interlocked Pointer

================================================================================================
*/

/*
========================
Sys_InterlockedExchangePointer
========================
*/
void* Sys_InterlockedExchangePointer( void*& ptr, void* exchange )
{
	return InterlockedExchangePointer( & ptr, exchange );
}

/*
========================
Sys_InterlockedCompareExchangePointer
========================
*/
void* Sys_InterlockedCompareExchangePointer( void*& ptr, void* comparand, void* exchange )
{
	return InterlockedCompareExchangePointer( & ptr, exchange, comparand );
}
