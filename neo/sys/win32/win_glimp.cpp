/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2023 Robert Beckebans
Copyright (C) 2022 Stephen Pridham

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
/*
** WIN_GLIMP.C
**
** This file contains ALL Win32 specific stuff having to do with the
** OpenGL refresh.  When a port is being made the following functions
** must be implemented by the port:
**
** GLimp_SwapBuffers
** GLimp_Init
** GLimp_Shutdown
** GLimp_SetGamma
**
** Note that the GLW_xxx functions are Windows specific GL-subsystem
** related functions that are relevant ONLY to win_glimp.c
*/
#include "precompiled.h"
#pragma hdrstop

#include "win_local.h"
#include "rc/doom_resource.h"
#include "../../renderer/RenderCommon.h"

#include <atomic>
#include <vector>
#include <cmath>

#include <sys/DeviceManager.h>
extern DeviceManager* deviceManager;
extern idCVar r_rayTracing;		// WP-RTSSR, DeviceManager.cpp; read by the Vulkan device only
extern idCVar r_bakeRayTracing;	// TRACK J ( WP-J33 ), DeviceManager.cpp; read by the Vulkan device only

// ============================================================================
// WP-RR8 (T1.4): Rational Display Refresh (QueryDisplayConfig) & Auto-VRR Probe (D3DKMT)
// ============================================================================
namespace
{
	typedef LONG D3DKMT_NTSTATUS_LOCAL;
	typedef UINT D3DKMT_HANDLE_LOCAL;
	typedef UINT D3DDDI_VIDPNSOURCEID_LOCAL;

	struct D3DKMT_OPENADAPTERFROMLUID_LOCAL
	{
		LUID				AdapterLuid;
		D3DKMT_HANDLE_LOCAL	hAdapter;
	};

	struct D3DKMT_WAITFORVERTICALBLANKEVENT_LOCAL
	{
		D3DKMT_HANDLE_LOCAL			hAdapter;
		D3DKMT_HANDLE_LOCAL			hDevice;
		D3DDDI_VIDPNSOURCEID_LOCAL	VidPnSourceId;
	};

	struct D3DKMT_CLOSEADAPTER_LOCAL
	{
		D3DKMT_HANDLE_LOCAL	hAdapter;
	};

	typedef D3DKMT_NTSTATUS_LOCAL( APIENTRY* PFN_D3DKMTOpenAdapterFromLuid )( D3DKMT_OPENADAPTERFROMLUID_LOCAL* );
	typedef D3DKMT_NTSTATUS_LOCAL( APIENTRY* PFN_D3DKMTWaitForVerticalBlankEvent )( const D3DKMT_WAITFORVERTICALBLANKEVENT_LOCAL* );
	typedef D3DKMT_NTSTATUS_LOCAL( APIENTRY* PFN_D3DKMTCloseAdapter )( const D3DKMT_CLOSEADAPTER_LOCAL* );

	// Local ABI-matched Win7+ DisplayConfig definitions so compilation does not depend on precompiled.h's _WIN32_WINNT.
	static const UINT32 RR8_QDC_ONLY_ACTIVE_PATHS = 0x00000002;
	static const UINT32 RR8_DISPLAYCONFIG_PATH_ACTIVE = 0x00000001;
	static const UINT32 RR8_DISPLAYCONFIG_MODE_INFO_TYPE_TARGET = 2;
	static const UINT32 RR8_DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME = 1;

	struct RR8_DISPLAYCONFIG_RATIONAL
	{
		UINT32	Numerator;
		UINT32	Denominator;
	};

	struct RR8_DISPLAYCONFIG_2DREGION
	{
		UINT32	cx;
		UINT32	cy;
	};

	struct RR8_DISPLAYCONFIG_VIDEO_SIGNAL_INFO
	{
		UINT64						pixelRate;
		RR8_DISPLAYCONFIG_RATIONAL	hSyncFreq;
		RR8_DISPLAYCONFIG_RATIONAL	vSyncFreq;
		RR8_DISPLAYCONFIG_2DREGION	activeSize;
		RR8_DISPLAYCONFIG_2DREGION	totalSize;
		UINT32						videoStandard;
		UINT32						scanLineOrdering;
	};

	struct RR8_DISPLAYCONFIG_MODE_INFO
	{
		UINT32	infoType;
		UINT32	id;
		LUID	adapterId;
		union
		{
			RR8_DISPLAYCONFIG_VIDEO_SIGNAL_INFO	targetVideoSignalInfo;
			BYTE								rawBytes[48];
		};
	};

	struct RR8_DISPLAYCONFIG_PATH_SOURCE_INFO
	{
		LUID	adapterId;
		UINT32	id;
		UINT32	modeInfoIdx;
		UINT32	statusFlags;
	};

	struct RR8_DISPLAYCONFIG_PATH_TARGET_INFO
	{
		LUID						adapterId;
		UINT32						id;
		UINT32						modeInfoIdx;
		UINT32						outputTechnology;
		UINT32						rotation;
		UINT32						scaling;
		RR8_DISPLAYCONFIG_RATIONAL	refreshRate;
		UINT32						scanLineOrdering;
		BOOL						targetAvailable;
		UINT32						statusFlags;
	};

	struct RR8_DISPLAYCONFIG_PATH_INFO
	{
		RR8_DISPLAYCONFIG_PATH_SOURCE_INFO	sourceInfo;
		RR8_DISPLAYCONFIG_PATH_TARGET_INFO	targetInfo;
		UINT32								flags;
	};

	struct RR8_DISPLAYCONFIG_DEVICE_INFO_HEADER
	{
		UINT32	type;
		UINT32	size;
		LUID	adapterId;
		UINT32	id;
	};

	struct RR8_DISPLAYCONFIG_SOURCE_DEVICE_NAME
	{
		RR8_DISPLAYCONFIG_DEVICE_INFO_HEADER	header;
		WCHAR									viewGdiDeviceName[CCHDEVICENAME];
	};

	static_assert( sizeof( RR8_DISPLAYCONFIG_MODE_INFO ) == 64, "RR8_DISPLAYCONFIG_MODE_INFO ABI size mismatch" );
	static_assert( sizeof( RR8_DISPLAYCONFIG_PATH_INFO ) == 72, "RR8_DISPLAYCONFIG_PATH_INFO ABI size mismatch" );
	static_assert( sizeof( RR8_DISPLAYCONFIG_SOURCE_DEVICE_NAME ) == 84, "RR8_DISPLAYCONFIG_SOURCE_DEVICE_NAME ABI size mismatch" );

	typedef LONG( WINAPI* PFN_GetDisplayConfigBufferSizes )( UINT32, UINT32*, UINT32* );
	typedef LONG( WINAPI* PFN_QueryDisplayConfig )( UINT32, UINT32*, RR8_DISPLAYCONFIG_PATH_INFO*, UINT32*, RR8_DISPLAYCONFIG_MODE_INFO*, UINT32* );
	typedef LONG( WINAPI* PFN_DisplayConfigGetDeviceInfo )( RR8_DISPLAYCONFIG_DEVICE_INFO_HEADER* );

	struct rationalRefreshInfo_t
	{
		uint32	numerator = 60;
		uint32	denominator = 1;
		int		displayHz = 60;
		LUID	adapterLuid = { 0, 0 };
		uint32	vidPnSourceId = 0;
		bool	hasDisplayConfig = false;
	};

	struct vrrProbeStartArgs_t
	{
		uint32	gen;
		LUID	adapterLuid;
		uint32	vidPnSourceId;
		uint32	refreshNum;
		uint32	refreshDen;
	};

	struct vrrProbeState_t
	{
		HANDLE					threadHandle = NULL;
		std::atomic<uint32>		threadGen{ 0 };
		std::atomic<bool>		stopRequested{ false };
		std::atomic<bool>		displayChanged{ false };
		std::atomic<bool>		probedVrr{ false };
		std::atomic<bool>		probeSettled{ false };
		std::atomic<bool>		probeFailed{ false };
		std::atomic<int>		lastDeviations{ 0 };
		std::atomic<int>		lastWindowCount{ 0 };
		std::atomic<uint32>		lastErrorStatus{ 0 };
		std::atomic<uint64>		lastVBlankUs{ 0 };
		std::atomic<uint32>		logGeneration{ 0 };

		// Snapshot synced on main thread
		HMONITOR				lastMonitor = NULL;
		rationalRefreshInfo_t	lastRefreshInfo;
		bool					hasLastRefreshInfo = false;
		bool					stopTimedOut = false;
		uint32					loggedGeneration = 0;
		bool					lastLoggedVrr = false;
		bool					hasLoggedAny = false;
	};

	vrrProbeState_t s_vrrProbe;

	bool QueryRationalDisplayRefresh( HWND hWnd, const char* fallbackDeviceName, rationalRefreshInfo_t& outInfo )
	{
		outInfo = {};

		WCHAR targetGdiName[CCHDEVICENAME] = {};
		bool haveTargetName = false;

		if( hWnd != NULL )
		{
			HMONITOR hMon = MonitorFromWindow( hWnd, MONITOR_DEFAULTTOPRIMARY );
			MONITORINFOEXW mi = {};
			mi.cbSize = sizeof( mi );
			if( hMon != NULL && GetMonitorInfoW( hMon, &mi ) )
			{
				wcsncpy( targetGdiName, mi.szDevice, CCHDEVICENAME - 1 );
				targetGdiName[CCHDEVICENAME - 1] = L'\0';
				haveTargetName = true;
			}
		}
		if( !haveTargetName && fallbackDeviceName != NULL && fallbackDeviceName[0] != '\0' )
		{
			if( MultiByteToWideChar( CP_ACP, 0, fallbackDeviceName, -1, targetGdiName, CCHDEVICENAME ) > 0 )
			{
				targetGdiName[CCHDEVICENAME - 1] = L'\0';
				haveTargetName = true;
			}
		}

		// QueryDisplayConfig( QDC_ONLY_ACTIVE_PATHS ) gives exact rational refresh (e.g. 60000/1001, 144000/1000)
		// plus adapter LUID and VidPnSourceId for D3DKMT vblank probing.
		HMODULE hUser32 = GetModuleHandleA( "user32.dll" );
		auto fnGetSizes = hUser32 ? reinterpret_cast<PFN_GetDisplayConfigBufferSizes>( GetProcAddress( hUser32, "GetDisplayConfigBufferSizes" ) ) : NULL;
		auto fnQueryConfig = hUser32 ? reinterpret_cast<PFN_QueryDisplayConfig>( GetProcAddress( hUser32, "QueryDisplayConfig" ) ) : NULL;
		auto fnGetDevInfo = hUser32 ? reinterpret_cast<PFN_DisplayConfigGetDeviceInfo>( GetProcAddress( hUser32, "DisplayConfigGetDeviceInfo" ) ) : NULL;

		UINT32 numPaths = 0;
		UINT32 numModes = 0;
		std::vector<RR8_DISPLAYCONFIG_PATH_INFO> paths;
		std::vector<RR8_DISPLAYCONFIG_MODE_INFO> modes;

		LONG qdcRes = ERROR_GEN_FAILURE;
		if( fnGetSizes != NULL && fnQueryConfig != NULL && fnGetDevInfo != NULL )
		{
			for( int attempt = 0; attempt < 4; attempt++ )
			{
				qdcRes = fnGetSizes( RR8_QDC_ONLY_ACTIVE_PATHS, &numPaths, &numModes );
				if( qdcRes != ERROR_SUCCESS || numPaths == 0 )
				{
					break;
				}
				paths.resize( numPaths );
				modes.resize( numModes );
				qdcRes = fnQueryConfig( RR8_QDC_ONLY_ACTIVE_PATHS, &numPaths, paths.data(), &numModes, modes.data(), NULL );
				if( qdcRes != ERROR_INSUFFICIENT_BUFFER )
				{
					break;
				}
			}
		}

		if( qdcRes == ERROR_SUCCESS )
		{
			for( UINT32 i = 0; i < numPaths; i++ )
			{
				const RR8_DISPLAYCONFIG_PATH_INFO& path = paths[i];
				if( ( path.flags & RR8_DISPLAYCONFIG_PATH_ACTIVE ) == 0 )
				{
					continue;
				}

				RR8_DISPLAYCONFIG_SOURCE_DEVICE_NAME srcName = {};
				srcName.header.type = RR8_DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
				srcName.header.size = sizeof( srcName );
				srcName.header.adapterId = path.sourceInfo.adapterId;
				srcName.header.id = path.sourceInfo.id;

				if( fnGetDevInfo( &srcName.header ) != ERROR_SUCCESS )
				{
					continue;
				}

				const bool matched = !haveTargetName || ( _wcsicmp( srcName.viewGdiDeviceName, targetGdiName ) == 0 );
				if( !matched )
				{
					continue;
				}

				UINT32 num = path.targetInfo.refreshRate.Numerator;
				UINT32 den = path.targetInfo.refreshRate.Denominator;
				if( path.targetInfo.modeInfoIdx < numModes && modes[path.targetInfo.modeInfoIdx].infoType == RR8_DISPLAYCONFIG_MODE_INFO_TYPE_TARGET )
				{
					const RR8_DISPLAYCONFIG_RATIONAL& vs = modes[path.targetInfo.modeInfoIdx].targetVideoSignalInfo.vSyncFreq;
					if( vs.Numerator > 0 && vs.Denominator > 0 )
					{
						const double vsHz = ( double )vs.Numerator / ( double )vs.Denominator;
						if( vsHz >= 20.0 && vsHz <= 1000.0 )
						{
							num = vs.Numerator;
							den = vs.Denominator;
						}
					}
				}
				if( num > 0 && den > 0 )
				{
					const double hz = ( double )num / ( double )den;
					if( hz >= 20.0 && hz <= 1000.0 )
					{
						outInfo.numerator = num;
						outInfo.denominator = den;
						outInfo.displayHz = ( int )llround( hz );
						outInfo.adapterLuid = path.sourceInfo.adapterId;
						outInfo.vidPnSourceId = path.sourceInfo.id;
						outInfo.hasDisplayConfig = true;
						return true;
					}
				}
			}
		}

		// Safe fallback to EnumDisplaySettings integer Hz
		DEVMODEW dm = {};
		dm.dmSize = sizeof( dm );
		const LPCWSTR queryDev = haveTargetName ? targetGdiName : NULL;
		if( EnumDisplaySettingsW( queryDev, ENUM_CURRENT_SETTINGS, &dm ) && dm.dmDisplayFrequency >= 20 )
		{
			outInfo.numerator = dm.dmDisplayFrequency;
			outInfo.denominator = 1;
			outInfo.displayHz = ( int )dm.dmDisplayFrequency;
			return true;
		}

		return false;
	}

	DWORD WINAPI VrrProbeThreadProc( LPVOID param )
	{
		vrrProbeStartArgs_t args = {};
		if( param != NULL )
		{
			vrrProbeStartArgs_t* pArgs = reinterpret_cast<vrrProbeStartArgs_t*>( param );
			args = *pArgs;
			delete pArgs;
		}
		const uint32 myGen = args.gen;
		auto isCurrent = [myGen]() -> bool
		{
			return !s_vrrProbe.stopRequested.load( std::memory_order_acquire )
				   && s_vrrProbe.threadGen.load( std::memory_order_acquire ) == myGen;
		};

		if( !isCurrent() )
		{
			return 0;
		}

		// Prevent Windows EcoQoS efficiency-core throttling from introducing >1 ms vblank wakeup jitter.
		Sys_DisableCurrentThreadEcoQoS();

		HMODULE hGdi32 = GetModuleHandleA( "gdi32.dll" );
		if( hGdi32 == NULL )
		{
			if( isCurrent() )
			{
				s_vrrProbe.probeFailed.store( true, std::memory_order_release );
				s_vrrProbe.logGeneration.fetch_add( 1u, std::memory_order_release );
			}
			return 0;
		}

		auto fnOpenFromLuid = reinterpret_cast<PFN_D3DKMTOpenAdapterFromLuid>( GetProcAddress( hGdi32, "D3DKMTOpenAdapterFromLuid" ) );
		auto fnWaitVBlank = reinterpret_cast<PFN_D3DKMTWaitForVerticalBlankEvent>( GetProcAddress( hGdi32, "D3DKMTWaitForVerticalBlankEvent" ) );
		auto fnCloseAdapter = reinterpret_cast<PFN_D3DKMTCloseAdapter>( GetProcAddress( hGdi32, "D3DKMTCloseAdapter" ) );

		if( fnOpenFromLuid == NULL || fnWaitVBlank == NULL || fnCloseAdapter == NULL )
		{
			if( isCurrent() )
			{
				s_vrrProbe.probeFailed.store( true, std::memory_order_release );
				s_vrrProbe.logGeneration.fetch_add( 1u, std::memory_order_release );
			}
			return 0;
		}

		D3DKMT_OPENADAPTERFROMLUID_LOCAL openArgs = {};
		openArgs.AdapterLuid = args.adapterLuid;
		const D3DKMT_NTSTATUS_LOCAL openStatus = fnOpenFromLuid( &openArgs );
		if( openStatus < 0 || openArgs.hAdapter == 0 )
		{
			if( isCurrent() )
			{
				s_vrrProbe.lastErrorStatus.store( ( uint32 )openStatus, std::memory_order_relaxed );
				s_vrrProbe.probeFailed.store( true, std::memory_order_release );
				s_vrrProbe.logGeneration.fetch_add( 1u, std::memory_order_release );
			}
			return 0;
		}

		const double nominalHz = ( args.refreshNum > 0 && args.refreshDen > 0 )
								 ? ( ( double )args.refreshNum / ( double )args.refreshDen )
								 : 60.0;

		D3DKMT_WAITFORVERTICALBLANKEVENT_LOCAL waitArgs = {};
		waitArgs.hAdapter = openArgs.hAdapter;
		waitArgs.hDevice = 0;
		waitArgs.VidPnSourceId = args.vidPnSourceId;

		static const uint32 STATUS_GRAPHICS_PRESENT_OCCLUDED_LOCAL = 0xC01E0006u;
		static const int INIT_WINDOW = 64;
		static const int LIVE_WINDOW = 256;
		// Discard initial ~1.5s of vblanks so startup / shader-compile CPU spikes cannot poison classification.
		const int warmupDiscard = idMath::ClampInt( 60, 360, ( int )( nominalHz * 1.5 ) );
		int warmupSeen = 0;
		uint8_t ring[LIVE_WINDOW] = {};
		int ringPos = 0;
		int ringCount = 0;
		int ringDeviations = 0;
		int lastRingIdx = -1;
		int liveWindowSamples = 0;
		int consecutiveLiveAgree = 0;
		bool pendingLiveVrr = false;
		int consecutiveFast = 0;
		int consecutiveErrors = 0;
		bool hasPrev = false;
		uint64 prevUs = 0;
		bool initDone = false;
		bool lastClassifiedVrr = false;

		while( isCurrent() )
		{
			const D3DKMT_NTSTATUS_LOCAL st = fnWaitVBlank( &waitArgs );
			if( !isCurrent() )
			{
				break;
			}
			if( st < 0 )
			{
				const uint32 uSt = ( uint32 )st;
				if( uSt == STATUS_GRAPHICS_PRESENT_OCCLUDED_LOCAL )
				{
					// Transient display occlusion (e.g. monitor off, alt-tab, lock screen): wait and retry cleanly.
					hasPrev = false;
					consecutiveFast = 0;
					Sleep( 100 );
					continue;
				}
				if( ++consecutiveErrors < 4 )
				{
					hasPrev = false;
					consecutiveFast = 0;
					Sleep( 50 );
					continue;
				}
				if( isCurrent() )
				{
					s_vrrProbe.lastErrorStatus.store( uSt, std::memory_order_relaxed );
					s_vrrProbe.probeFailed.store( true, std::memory_order_release );
					s_vrrProbe.logGeneration.fetch_add( 1u, std::memory_order_release );
				}
				break;
			}
			consecutiveErrors = 0;

			const uint64 nowUs = Sys_Microseconds();
			if( !isCurrent() )
			{
				break;
			}
			s_vrrProbe.lastVBlankUs.store( nowUs, std::memory_order_release );
			if( !hasPrev )
			{
				prevUs = nowUs;
				hasPrev = true;
				continue;
			}
			const uint64 dtUs = ( nowUs > prevUs ) ? ( nowUs - prevUs ) : 0;
			prevUs = nowUs;

			// Guard against dummy/non-blocking vblank drivers so we never spin a core
			if( dtUs < 200 )
			{
				if( ++consecutiveFast >= 16 )
				{
					if( isCurrent() )
					{
						s_vrrProbe.probeFailed.store( true, std::memory_order_release );
						s_vrrProbe.logGeneration.fetch_add( 1u, std::memory_order_release );
					}
					break;
				}
				continue;
			}
			consecutiveFast = 0;

			// Skip sleep/alt-tab/monitor-off gaps (> 500 ms)
			if( dtUs > 500000 )
			{
				lastRingIdx = -1;
				continue;
			}

			if( warmupSeen < warmupDiscard )
			{
				warmupSeen++;
				continue;
			}

			const double dtSec = ( double )dtUs * 1e-6;
			const double cycles = dtSec * nominalHz;
			const double err = fabs( cycles - floor( cycles + 0.5 ) );

			// On a real VRR panel, vblank intervals are always >= 1 / maxHz (cycles >= 1.0).
			// A short recovery tick (cycles < 0.85) is the signature of a delayed OS wakeup on a
			// fixed-refresh panel (T + delta followed by T - delta): clear the prior jitter mark
			// and treat this sample as non-deviated so 240-360 Hz fixed panels never false-positive.
			uint8_t deviated = 0;
			if( cycles < 0.85 )
			{
				if( lastRingIdx >= 0 && ring[lastRingIdx] != 0 )
				{
					ring[lastRingIdx] = 0;
					ringDeviations--;
				}
				deviated = 0;
			}
			else
			{
				deviated = ( err > 0.25 ) ? 1 : 0;
			}

			const int writeIdx = ringPos;
			if( ringCount < LIVE_WINDOW )
			{
				ring[writeIdx] = deviated;
				ringDeviations += deviated;
				ringCount++;
			}
			else
			{
				ringDeviations -= ring[writeIdx];
				ring[writeIdx] = deviated;
				ringDeviations += deviated;
			}
			lastRingIdx = writeIdx;
			ringPos = ( ringPos + 1 ) & ( LIVE_WINDOW - 1 );

			if( !initDone && ringCount >= INIT_WINDOW )
			{
				initDone = true;
				// Require >= 25% sustained non-integer vblanks (16 / 64) for initial VRR classification.
				lastClassifiedVrr = ( ringDeviations >= 16 );
				liveWindowSamples = 0;
				consecutiveLiveAgree = 0;
				if( isCurrent() )
				{
					s_vrrProbe.probedVrr.store( lastClassifiedVrr, std::memory_order_release );
					s_vrrProbe.lastDeviations.store( ringDeviations, std::memory_order_relaxed );
					s_vrrProbe.lastWindowCount.store( ringCount, std::memory_order_relaxed );
					s_vrrProbe.probeSettled.store( true, std::memory_order_release );
					s_vrrProbe.logGeneration.fetch_add( 1u, std::memory_order_release );
				}
			}
			else if( initDone && ringCount == LIVE_WINDOW )
			{
				liveWindowSamples++;
				// Evaluate non-overlapping full LIVE_WINDOW epochs with hysteresis and require
				// 2 consecutive agreeing epochs before flipping classification mid-game.
				if( liveWindowSamples >= LIVE_WINDOW )
				{
					liveWindowSamples = 0;
					const bool candidateVrr = lastClassifiedVrr ? ( ringDeviations > 16 ) : ( ringDeviations >= 64 );
					if( candidateVrr != lastClassifiedVrr )
					{
						if( consecutiveLiveAgree > 0 && pendingLiveVrr == candidateVrr )
						{
							consecutiveLiveAgree++;
						}
						else
						{
							pendingLiveVrr = candidateVrr;
							consecutiveLiveAgree = 1;
						}
						if( consecutiveLiveAgree >= 2 && isCurrent() )
						{
							consecutiveLiveAgree = 0;
							lastClassifiedVrr = candidateVrr;
							s_vrrProbe.probedVrr.store( candidateVrr, std::memory_order_release );
							s_vrrProbe.lastDeviations.store( ringDeviations, std::memory_order_relaxed );
							s_vrrProbe.lastWindowCount.store( LIVE_WINDOW, std::memory_order_relaxed );
							s_vrrProbe.logGeneration.fetch_add( 1u, std::memory_order_release );
						}
					}
					else
					{
						consecutiveLiveAgree = 0;
						if( isCurrent() )
						{
							s_vrrProbe.lastDeviations.store( ringDeviations, std::memory_order_relaxed );
							s_vrrProbe.lastWindowCount.store( LIVE_WINDOW, std::memory_order_relaxed );
						}
					}
				}
			}
		}

		D3DKMT_CLOSEADAPTER_LOCAL closeArgs = { openArgs.hAdapter };
		fnCloseAdapter( &closeArgs );
		return 0;
	}

	void StopVrrProbeThread( bool isShutdown = false )
	{
		s_vrrProbe.threadGen.fetch_add( 1u, std::memory_order_acq_rel );
		s_vrrProbe.stopRequested.store( true, std::memory_order_release );
		if( s_vrrProbe.threadHandle != NULL )
		{
			// Wait cleanly up to 2000 ms on shutdown, 250 ms once at runtime, and 0 ms on subsequent
			// per-frame polls if a prior stop already timed out inside a hung kernel vblank wait.
			const DWORD timeoutMs = isShutdown ? 2000u : ( s_vrrProbe.stopTimedOut ? 0u : 250u );
			const DWORD waitRes = WaitForSingleObject( s_vrrProbe.threadHandle, timeoutMs );
			if( waitRes == WAIT_OBJECT_0 )
			{
				CloseHandle( s_vrrProbe.threadHandle );
				s_vrrProbe.threadHandle = NULL;
				s_vrrProbe.stopTimedOut = false;
			}
			else if( waitRes == WAIT_TIMEOUT )
			{
				s_vrrProbe.stopTimedOut = true;
			}
		}
	}

	void StartVrrProbeThread( const rationalRefreshInfo_t& info )
	{
		StopVrrProbeThread( false );

		s_vrrProbe.lastMonitor = ( win32.hWnd != NULL ) ? MonitorFromWindow( win32.hWnd, MONITOR_DEFAULTTOPRIMARY ) : NULL;
		s_vrrProbe.lastRefreshInfo = info;
		s_vrrProbe.hasLastRefreshInfo = true;

		// Only spawn the VRR probe thread in auto mode (r_vrrPacing == 1); modes 0 (off),
		// 2 (force VRR), and 3 (force fixed) do not need background D3DKMT vblank polling.
		if( r_vrrPacing.GetInteger() != 1 )
		{
			s_vrrProbe.probeSettled.store( false, std::memory_order_release );
			s_vrrProbe.probeFailed.store( false, std::memory_order_release );
			s_vrrProbe.probedVrr.store( false, std::memory_order_release );
			return;
		}

		// If a previous probe thread is still stuck inside a hung kernel vblank wait,
		// do not overwrite its handle or spawn a second concurrent probe thread.
		if( s_vrrProbe.threadHandle != NULL )
		{
			if( WaitForSingleObject( s_vrrProbe.threadHandle, 0 ) == WAIT_OBJECT_0 )
			{
				CloseHandle( s_vrrProbe.threadHandle );
				s_vrrProbe.threadHandle = NULL;
				s_vrrProbe.stopTimedOut = false;
			}
			else
			{
				return;
			}
		}

		const uint32 myGen = s_vrrProbe.threadGen.fetch_add( 1u, std::memory_order_acq_rel ) + 1u;
		s_vrrProbe.stopRequested.store( false, std::memory_order_release );
		s_vrrProbe.probeSettled.store( false, std::memory_order_release );
		s_vrrProbe.probeFailed.store( false, std::memory_order_release );
		s_vrrProbe.probedVrr.store( false, std::memory_order_release );
		s_vrrProbe.lastDeviations.store( 0, std::memory_order_relaxed );
		s_vrrProbe.lastWindowCount.store( 0, std::memory_order_relaxed );
		s_vrrProbe.lastErrorStatus.store( 0, std::memory_order_relaxed );

		if( !info.hasDisplayConfig )
		{
			s_vrrProbe.probeFailed.store( true, std::memory_order_release );
			s_vrrProbe.logGeneration.fetch_add( 1u, std::memory_order_release );
			return;
		}

		vrrProbeStartArgs_t* pArgs = new vrrProbeStartArgs_t();
		pArgs->gen = myGen;
		pArgs->adapterLuid = info.adapterLuid;
		pArgs->vidPnSourceId = info.vidPnSourceId;
		pArgs->refreshNum = info.numerator;
		pArgs->refreshDen = info.denominator;

		DWORD tid = 0;
		s_vrrProbe.threadHandle = CreateThread( NULL, 0, VrrProbeThreadProc, pArgs, 0, &tid );
		if( s_vrrProbe.threadHandle != NULL )
		{
			s_vrrProbe.stopTimedOut = false;
			// Use ABOVE_NORMAL priority (never BELOW_NORMAL) so vblank timestamp measurements
			// are not preempted by shader compilation or heavy game-thread bursts.
			SetThreadPriority( s_vrrProbe.threadHandle, THREAD_PRIORITY_ABOVE_NORMAL );
		}
		else
		{
			delete pArgs;
		}
	}

	void ApplyDisplayRefreshToConfig( const rationalRefreshInfo_t& info )
	{
		glConfig.displayRefreshNumerator = info.numerator;
		glConfig.displayRefreshDenominator = ( info.denominator > 0 ) ? info.denominator : 1;
		glConfig.displayFrequency = ( info.displayHz > 0 ) ? info.displayHz : 60;

		const int mode = r_vrrPacing.GetInteger();
		if( mode == 2 )
		{
			glConfig.displayIsVRR = true;
		}
		else if( mode == 1 )
		{
			glConfig.displayIsVRR = s_vrrProbe.probedVrr.load( std::memory_order_acquire );
		}
		else
		{
			glConfig.displayIsVRR = false;
		}
	}
}

void GLimp_OnDisplayChanged()
{
	s_vrrProbe.displayChanged.store( true, std::memory_order_release );
}

uint64 Sys_GetLastVBlankMicroSec()
{
	return s_vrrProbe.lastVBlankUs.load( std::memory_order_acquire );
}

void Sys_SyncDisplayPacingState()
{
	const HMONITOR curMon = ( win32.hWnd != NULL ) ? MonitorFromWindow( win32.hWnd, MONITOR_DEFAULTTOPRIMARY ) : NULL;
	if( curMon != NULL && curMon != s_vrrProbe.lastMonitor )
	{
		s_vrrProbe.displayChanged.store( true, std::memory_order_release );
	}

	if( s_vrrProbe.displayChanged.exchange( false, std::memory_order_acq_rel ) )
	{
		if( curMon != NULL )
		{
			s_vrrProbe.lastMonitor = curMon;
		}
		s_vrrProbe.probeFailed.store( false, std::memory_order_release );

		rationalRefreshInfo_t info;
		if( QueryRationalDisplayRefresh( win32.hWnd, NULL, info ) )
		{
			ApplyDisplayRefreshToConfig( info );
			common->Printf( "Display refresh updated: %.3f Hz (%u/%u)\n",
							( double )info.numerator / ( double )info.denominator,
							info.numerator, info.denominator );
			StartVrrProbeThread( info );
		}
		else
		{
			if( s_vrrProbe.threadHandle != NULL )
			{
				StopVrrProbeThread( false );
			}
			s_vrrProbe.hasLastRefreshInfo = false;
			s_vrrProbe.probedVrr.store( false, std::memory_order_release );
			s_vrrProbe.probeFailed.store( true, std::memory_order_release );
		}
	}

	const int mode = r_vrrPacing.GetInteger();
	if( mode != 1 )
	{
		if( s_vrrProbe.threadHandle != NULL )
		{
			StopVrrProbeThread( false );
		}
	}
	else
	{
		if( s_vrrProbe.stopTimedOut && s_vrrProbe.threadHandle != NULL )
		{
			StopVrrProbeThread( false );
		}
		if( s_vrrProbe.threadHandle == NULL && !s_vrrProbe.probeFailed.load( std::memory_order_acquire ) )
		{
			rationalRefreshInfo_t info;
			if( s_vrrProbe.hasLastRefreshInfo )
			{
				info = s_vrrProbe.lastRefreshInfo;
				StartVrrProbeThread( info );
			}
			else
			{
				if( curMon != NULL )
				{
					s_vrrProbe.lastMonitor = curMon;
				}
				if( QueryRationalDisplayRefresh( win32.hWnd, NULL, info ) )
				{
					ApplyDisplayRefreshToConfig( info );
					StartVrrProbeThread( info );
				}
				else
				{
					s_vrrProbe.probeFailed.store( true, std::memory_order_release );
				}
			}
		}
	}

	const bool detectedVrr = s_vrrProbe.probedVrr.load( std::memory_order_acquire );
	const bool effectiveVrr = ( mode == 2 ) ? true : ( mode == 1 ) ? detectedVrr : false;
	glConfig.displayIsVRR = effectiveVrr;

	const uint32 gen = s_vrrProbe.logGeneration.load( std::memory_order_acquire );
	if( gen != s_vrrProbe.loggedGeneration )
	{
		s_vrrProbe.loggedGeneration = gen;
		const double hz = ( glConfig.displayRefreshDenominator > 0 )
						  ? ( ( double )glConfig.displayRefreshNumerator / ( double )glConfig.displayRefreshDenominator )
						  : ( double )glConfig.displayFrequency;
		if( s_vrrProbe.probeFailed.load( std::memory_order_acquire ) )
		{
			common->Printf( "VRR probe: D3DKMT vblank unavailable (status=0x%08x), defaulting to fixed-refresh (%.3f Hz = %u/%u)\n",
							s_vrrProbe.lastErrorStatus.load( std::memory_order_relaxed ),
							hz, glConfig.displayRefreshNumerator, glConfig.displayRefreshDenominator );
		}
		else if( s_vrrProbe.probeSettled.load( std::memory_order_acquire ) )
		{
			if( !s_vrrProbe.hasLoggedAny || detectedVrr != s_vrrProbe.lastLoggedVrr )
			{
				s_vrrProbe.hasLoggedAny = true;
				s_vrrProbe.lastLoggedVrr = detectedVrr;
				common->Printf( "VRR probe: classified display as %s (%.3f Hz = %u/%u, deviations %d/%d)\n",
								detectedVrr ? "VRR" : "fixed-refresh",
								hz, glConfig.displayRefreshNumerator, glConfig.displayRefreshDenominator,
								s_vrrProbe.lastDeviations.load( std::memory_order_relaxed ),
								s_vrrProbe.lastWindowCount.load( std::memory_order_relaxed ) );
			}
		}
	}
}



/*
========================
GLimp_GetOldGammaRamp
========================
*/
static void GLimp_SaveGamma()
{
	HDC			hDC;
	BOOL		success;

	hDC = GetDC( GetDesktopWindow() );
	success = GetDeviceGammaRamp( hDC, win32.oldHardwareGamma );
	common->DPrintf( "...getting default gamma ramp: %s\n", success ? "success" : "failed" );
	ReleaseDC( GetDesktopWindow(), hDC );
}

/*
========================
GLimp_RestoreGamma
========================
*/
static void GLimp_RestoreGamma()
{
	HDC hDC;
	BOOL success;

	// if we never read in a reasonable looking
	// table, don't write it out
	if( win32.oldHardwareGamma[0][255] == 0 )
	{
		return;
	}

	hDC = GetDC( GetDesktopWindow() );
	success = SetDeviceGammaRamp( hDC, win32.oldHardwareGamma );
	common->DPrintf( "...restoring hardware gamma: %s\n", success ? "success" : "failed" );
	ReleaseDC( GetDesktopWindow(), hDC );
}


/*
========================
GLimp_SetGamma

The renderer calls this when the user adjusts r_gamma or r_brightness
========================
*/
void GLimp_SetGamma( unsigned short red[256], unsigned short green[256], unsigned short blue[256] )
{
	if( deviceManager != nullptr && deviceManager->IsHeadless() )
	{
		return;
	}
	unsigned short table[3][256];
	int i;

	if( !win32.hDC )
	{
		return;
	}

	for( i = 0; i < 256; i++ )
	{
		table[0][i] = red[i];
		table[1][i] = green[i];
		table[2][i] = blue[i];
	}

	if( !SetDeviceGammaRamp( win32.hDC, table ) )
	{
		common->Printf( "WARNING: SetDeviceGammaRamp failed.\n" );
	}
}

/*
====================
GLW_CreateWindowClasses
====================
*/
static void GLW_CreateWindowClasses()
{
	WNDCLASS wc;

	//
	// register the window class if necessary
	//
	if( win32.windowClassRegistered )
	{
		return;
	}

	memset( &wc, 0, sizeof( wc ) );

	wc.style         = 0;
	wc.lpfnWndProc   = ( WNDPROC ) MainWndProc;
	wc.cbClsExtra    = 0;
	wc.cbWndExtra    = 0;
	wc.hInstance     = win32.hInstance;
	wc.hIcon         = LoadIcon( win32.hInstance, MAKEINTRESOURCE( IDI_ICON1 ) );
	wc.hCursor       = NULL;
	wc.hbrBackground = ( struct HBRUSH__* )COLOR_GRAYTEXT;
	wc.lpszMenuName  = 0;
	wc.lpszClassName = WIN32_WINDOW_CLASS_NAME;

	if( !RegisterClass( &wc ) )
	{
		common->FatalError( "GLW_CreateWindowClasses: could not register window class" );
	}
	common->Printf( "...registered window class\n" );

	win32.windowClassRegistered = true;
}

/*
========================
GetDisplayName
========================
*/
static const char* GetDisplayName( const int deviceNum )
{
	static DISPLAY_DEVICE	device;
	device.cb = sizeof( device );
	if( !EnumDisplayDevices(
				0,			// lpDevice
				deviceNum,
				&device,
				0 /* dwFlags */ ) )
	{
		return NULL;
	}
	return device.DeviceName;
}

/*
========================
GetDeviceName
========================
*/
static idStr GetDeviceName( const int deviceNum )
{
	DISPLAY_DEVICE	device = {};
	device.cb = sizeof( device );
	if( !EnumDisplayDevices(
				0,			// lpDevice
				deviceNum,
				&device,
				0 /* dwFlags */ ) )
	{
		return idStr();
	}

	// get the monitor for this display
	if( !( device.StateFlags & ( DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | DISPLAY_DEVICE_PRIMARY_DEVICE ) ) )
	{
		return idStr();
	}

	return idStr( device.DeviceName );
}

/*
========================
GetDisplayCoordinates
========================
*/
static bool GetDisplayCoordinates( const int deviceNum, int& x, int& y, int& width, int& height, int& displayHz )
{
	bool verbose = false;

	DISPLAY_DEVICE	device = {};
	device.cb = sizeof( device );
	if( !EnumDisplayDevices(
				0,			// lpDevice
				deviceNum,
				&device,
				0 /* dwFlags */ ) )
	{
		return false;
	}

	DISPLAY_DEVICE	monitor;
	monitor.cb = sizeof( monitor );
	if( !EnumDisplayDevices(
				device.DeviceName,
				0,
				&monitor,
				0 /* dwFlags */ ) )
	{
		return false;
	}

	DEVMODE	devmode;
	devmode.dmSize = sizeof( devmode );
	if( !EnumDisplaySettings( device.DeviceName, ENUM_CURRENT_SETTINGS, &devmode ) )
	{
		return false;
	}

	if( verbose )
	{
		common->Printf( "display device: %i\n", deviceNum );
		common->Printf( "  DeviceName  : %s\n", device.DeviceName );
		common->Printf( "  DeviceString: %s\n", device.DeviceString );
		common->Printf( "  StateFlags  : 0x%x\n", device.StateFlags );
		common->Printf( "  DeviceID    : %s\n", device.DeviceID );
		common->Printf( "  DeviceKey   : %s\n", device.DeviceKey );
		common->Printf( "      DeviceName  : %s\n", monitor.DeviceName );
		common->Printf( "      DeviceString: %s\n", monitor.DeviceString );
		common->Printf( "      StateFlags  : 0x%x\n", monitor.StateFlags );
		common->Printf( "      DeviceID    : %s\n", monitor.DeviceID );
		common->Printf( "      DeviceKey   : %s\n", monitor.DeviceKey );
		common->Printf( "          dmPosition.x      : %i\n", devmode.dmPosition.x );
		common->Printf( "          dmPosition.y      : %i\n", devmode.dmPosition.y );
		common->Printf( "          dmBitsPerPel      : %i\n", devmode.dmBitsPerPel );
		common->Printf( "          dmPelsWidth       : %i\n", devmode.dmPelsWidth );
		common->Printf( "          dmPelsHeight      : %i\n", devmode.dmPelsHeight );
		common->Printf( "          dmDisplayFlags    : 0x%x\n", devmode.dmDisplayFlags );
		common->Printf( "          dmDisplayFrequency: %i\n", devmode.dmDisplayFrequency );
	}

	x = devmode.dmPosition.x;
	y = devmode.dmPosition.y;
	width = devmode.dmPelsWidth;
	height = devmode.dmPelsHeight;
	displayHz = devmode.dmDisplayFrequency;

	return true;
}

/*
====================
DMDFO
====================
*/
static const char* DMDFO( int dmDisplayFixedOutput )
{
	switch( dmDisplayFixedOutput )
	{
		case DMDFO_DEFAULT:
			return "DMDFO_DEFAULT";
		case DMDFO_CENTER:
			return "DMDFO_CENTER";
		case DMDFO_STRETCH:
			return "DMDFO_STRETCH";
	}
	return "UNKNOWN";
}

/*
====================
PrintDevMode
====================
*/
static void PrintDevMode( DEVMODE& devmode )
{
	common->Printf( "          dmPosition.x        : %i\n", devmode.dmPosition.x );
	common->Printf( "          dmPosition.y        : %i\n", devmode.dmPosition.y );
	common->Printf( "          dmBitsPerPel        : %i\n", devmode.dmBitsPerPel );
	common->Printf( "          dmPelsWidth         : %i\n", devmode.dmPelsWidth );
	common->Printf( "          dmPelsHeight        : %i\n", devmode.dmPelsHeight );
	common->Printf( "          dmDisplayFixedOutput: %s\n", DMDFO( devmode.dmDisplayFixedOutput ) );
	common->Printf( "          dmDisplayFlags      : 0x%x\n", devmode.dmDisplayFlags );
	common->Printf( "          dmDisplayFrequency  : %i\n", devmode.dmDisplayFrequency );
}

/*
====================
DumpAllDisplayDevices
====================
*/
void DumpAllDisplayDevices()
{
	common->Printf( "\n" );
	for( int deviceNum = 0 ; ; deviceNum++ )
	{
		DISPLAY_DEVICE	device = {};
		device.cb = sizeof( device );
		if( !EnumDisplayDevices(
					0,			// lpDevice
					deviceNum,
					&device,
					0 /* dwFlags */ ) )
		{
			break;
		}

		common->Printf( "display device: %i\n", deviceNum );
		common->Printf( "  DeviceName  : %s\n", device.DeviceName );
		common->Printf( "  DeviceString: %s\n", device.DeviceString );
		common->Printf( "  StateFlags  : 0x%x\n", device.StateFlags );
		common->Printf( "  DeviceID    : %s\n", device.DeviceID );
		common->Printf( "  DeviceKey   : %s\n", device.DeviceKey );

		for( int monitorNum = 0 ; ; monitorNum++ )
		{
			DISPLAY_DEVICE	monitor = {};
			monitor.cb = sizeof( monitor );
			if( !EnumDisplayDevices(
						device.DeviceName,
						monitorNum,
						&monitor,
						0 /* dwFlags */ ) )
			{
				break;
			}

			common->Printf( "      DeviceName  : %s\n", monitor.DeviceName );
			common->Printf( "      DeviceString: %s\n", monitor.DeviceString );
			common->Printf( "      StateFlags  : 0x%x\n", monitor.StateFlags );
			common->Printf( "      DeviceID    : %s\n", monitor.DeviceID );
			common->Printf( "      DeviceKey   : %s\n", monitor.DeviceKey );

			DEVMODE	currentDevmode = {};
			if( !EnumDisplaySettings( device.DeviceName, ENUM_CURRENT_SETTINGS, &currentDevmode ) )
			{
				common->Printf( "ERROR:  EnumDisplaySettings(ENUM_CURRENT_SETTINGS) failed!\n" );
			}
			common->Printf( "          -------------------\n" );
			common->Printf( "          ENUM_CURRENT_SETTINGS\n" );
			PrintDevMode( currentDevmode );

			DEVMODE	registryDevmode = {};
			if( !EnumDisplaySettings( device.DeviceName, ENUM_REGISTRY_SETTINGS, &registryDevmode ) )
			{
				common->Printf( "ERROR:  EnumDisplaySettings(ENUM_CURRENT_SETTINGS) failed!\n" );
			}
			common->Printf( "          -------------------\n" );
			common->Printf( "          ENUM_CURRENT_SETTINGS\n" );
			PrintDevMode( registryDevmode );

			for( int modeNum = 0 ; ; modeNum++ )
			{
				DEVMODE	devmode = {};

				if( !EnumDisplaySettings( device.DeviceName, modeNum, &devmode ) )
				{
					break;
				}

				if( devmode.dmBitsPerPel != 32 )
				{
					continue;
				}
				if( devmode.dmDisplayFrequency < 60 )
				{
					continue;
				}
				if( devmode.dmPelsHeight < 720 )
				{
					continue;
				}
				common->Printf( "          -------------------\n" );
				common->Printf( "          modeNum             : %i\n", modeNum );
				PrintDevMode( devmode );
			}
		}
	}
	common->Printf( "\n" );
}

// RB: moved out of R_GetModeListForDisplay
class idSort_VidMode : public idSort_Quick< vidMode_t, idSort_VidMode >
{
public:
	int Compare( const vidMode_t& a, const vidMode_t& b ) const
	{
		int wd = a.width - b.width;
		int hd = a.height - b.height;
		int fd = a.displayHz - b.displayHz;
		return ( hd != 0 ) ? hd : ( wd != 0 ) ? wd : fd;
	}
};
// RB end

/*
====================
R_GetModeListForDisplay
====================
*/
bool R_GetModeListForDisplay( const int requestedDisplayNum, idList<vidMode_t>& modeList )
{
	modeList.Clear();

	bool	verbose = false;

	for( int displayNum = requestedDisplayNum; ; displayNum++ )
	{
		DISPLAY_DEVICE	device;
		device.cb = sizeof( device );
		if( !EnumDisplayDevices(
					0,			// lpDevice
					displayNum,
					&device,
					0 /* dwFlags */ ) )
		{
			return false;
		}

		// get the monitor for this display
		if( !( device.StateFlags & ( DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | DISPLAY_DEVICE_PRIMARY_DEVICE ) ) )
		{
			// SRS - If requested display number is not attached to desktop, skip this device. In this case we
			//       return true with an empty mode list for this display number.  This can result in non-contiguous
			//       display numbers on Windows, but is better than undefined behaviour for "filled-in" false displays.
			return true;
		}

		DISPLAY_DEVICE	monitor;
		monitor.cb = sizeof( monitor );
		if( !EnumDisplayDevices(
					device.DeviceName,
					0,
					&monitor,
					0 /* dwFlags */ ) )
		{
			// SRS - If EnumDisplayDevices() returns false for device, no monitor is detected.  In this case we
			//       return true with an empty mode list for this display number.  This can result in non-contiguous
			//       display numbers on Windows, but is better than undefined behaviour for "filled-in" false displays.
			return true;
		}

		DEVMODE	devmode;
		devmode.dmSize = sizeof( devmode );

		if( verbose )
		{
			common->Printf( "display device: %i\n", displayNum );
			common->Printf( "  DeviceName  : %s\n", device.DeviceName );
			common->Printf( "  DeviceString: %s\n", device.DeviceString );
			common->Printf( "  StateFlags  : 0x%x\n", device.StateFlags );
			common->Printf( "  DeviceID    : %s\n", device.DeviceID );
			common->Printf( "  DeviceKey   : %s\n", device.DeviceKey );
			common->Printf( "      DeviceName  : %s\n", monitor.DeviceName );
			common->Printf( "      DeviceString: %s\n", monitor.DeviceString );
			common->Printf( "      StateFlags  : 0x%x\n", monitor.StateFlags );
			common->Printf( "      DeviceID    : %s\n", monitor.DeviceID );
			common->Printf( "      DeviceKey   : %s\n", monitor.DeviceKey );
		}

		for( int modeNum = 0 ; ; modeNum++ )
		{
			if( !EnumDisplaySettings( device.DeviceName, modeNum, &devmode ) )
			{
				break;
			}

			if( devmode.dmBitsPerPel != 32 )
			{
				continue;
			}
			if( ( devmode.dmDisplayFrequency != 60 ) &&
					( devmode.dmDisplayFrequency != 120 ) &&
					( devmode.dmDisplayFrequency != 144 ) &&
					( devmode.dmDisplayFrequency != 165 ) &&
					( devmode.dmDisplayFrequency != 240 ) )
			{
				continue;
			}
			if( devmode.dmPelsHeight < 720 )
			{
				continue;
			}
			if( verbose )
			{
				common->Printf( "          -------------------\n" );
				common->Printf( "          modeNum             : %i\n", modeNum );
				common->Printf( "          dmPosition.x        : %i\n", devmode.dmPosition.x );
				common->Printf( "          dmPosition.y        : %i\n", devmode.dmPosition.y );
				common->Printf( "          dmBitsPerPel        : %i\n", devmode.dmBitsPerPel );
				common->Printf( "          dmPelsWidth         : %i\n", devmode.dmPelsWidth );
				common->Printf( "          dmPelsHeight        : %i\n", devmode.dmPelsHeight );
				common->Printf( "          dmDisplayFixedOutput: %s\n", DMDFO( devmode.dmDisplayFixedOutput ) );
				common->Printf( "          dmDisplayFlags      : 0x%x\n", devmode.dmDisplayFlags );
				common->Printf( "          dmDisplayFrequency  : %i\n", devmode.dmDisplayFrequency );
			}
			vidMode_t mode;
			mode.width = devmode.dmPelsWidth;
			mode.height = devmode.dmPelsHeight;
			mode.displayHz = devmode.dmDisplayFrequency;
			modeList.AddUnique( mode );
		}

		if( modeList.Num() > 0 )
		{
			// sort with lowest resolution first
			modeList.SortWithTemplate( idSort_VidMode() );

			return true;
		}
	}
	// Never gets here
}

/*
====================
Helper Functions
====================
*/
int DisplayMax()
{
	DISPLAY_DEVICE dd;
	dd.cb = sizeof( DISPLAY_DEVICE );

	int deviceNum = 0;
	int deviceMax = -1;
	while( EnumDisplayDevices( NULL, deviceNum, &dd, 0 ) )
	{
		if( dd.StateFlags & ( DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | DISPLAY_DEVICE_PRIMARY_DEVICE ) )
		{
			deviceMax = deviceNum;
		}
		deviceNum++;
	}
	return deviceMax;
}

int DisplayPrimary()
{
	DISPLAY_DEVICE dd;
	dd.cb = sizeof( DISPLAY_DEVICE );

	int deviceNum = 0;
	int deviceMin = -1;
	while( EnumDisplayDevices( NULL, deviceNum, &dd, 0 ) )
	{
		if( dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE )
		{
			return deviceNum;
		}

		// SRS - save first device attached to desktop as fallback if primary device not found
		if( deviceMin < 0 && ( dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP ) )
		{
			deviceMin = deviceNum;
		}
		deviceNum++;
	}
	return deviceMin;
}

/*
====================
GetDisplayNum
====================
*/
// SRS - Function to get display number for both fullscreen and windowed modes
static int GetDisplayNum( glimpParms_t parms )
{
	int displayNum = -1;
	int displayMax = DisplayMax();

	if( parms.fullScreen > 0 )
	{
		if( parms.fullScreen - 1 <= displayMax )
		{
			int x, y, w, h, displayHz = 0;
			if( GetDisplayCoordinates( parms.fullScreen - 1, x, y, w, h, displayHz ) )
			{
				displayNum = parms.fullScreen - 1;		// first display for Windows is 0, in parms it's 1
			}
		}
	}
	else // 0, -1, -2 == windowed and borderless window modes
	{
		// SRS - Find display containing the center of the window, return -1 if not found
		int windowPosX = parms.x + parms.width / 2;
		int windowPosY = parms.y + parms.height / 2;

		for( int i = 0 ; i <= displayMax; i++ )
		{
			int x, y, w, h, displayHz = 0;
			if( !GetDisplayCoordinates( i, x, y, w, h, displayHz ) )
			{
				continue;
			}

			if( windowPosX >= x && windowPosX < ( x + w ) && windowPosY >= y && windowPosY < ( y + h ) )
			{
				displayNum = i;
				break;
			}
		}
	}

	return displayNum;
}

/*
====================
GLW_GetWindowDimensions
====================
*/
static bool GLW_GetWindowDimensions( const glimpParms_t parms, int& x, int& y, int& w, int& h )
{
	//
	// compute width and height
	//

	bool displayNotFound = false;

	// SRS - get the display number from parms.fullScreen / window position
	int displayNum = GetDisplayNum( parms );
	if( displayNum < 0 )
	{
		displayNotFound = true;
		displayNum = DisplayPrimary();
		common->Warning( "Window position out of bounds, falling back to primary display %d", displayNum + 1 );
	}

	// get the current monitor position and size on the desktop, assuming
	// any required ChangeDisplaySettings has already been done
	int displayHz = 0;
	if( !GetDisplayCoordinates( displayNum, x, y, w, h, displayHz ) )
	{
		return false;
	}

	// SRS - for windowed modes use specified parms coordinates, otherwise skip and return display coordinates from above
	if( parms.fullScreen == 0 || parms.fullScreen == -1 )
	{
		// If couldn't find display number and center of window is out of bounds for the desktop, center on primary monitor
		int offsetX = 0, offsetY = 0;
		if( displayNotFound )
		{
			offsetX = ( w - parms.width ) / 2 - parms.x;
			offsetY = ( h - parms.height ) / 2 - parms.y;
		}

		if( parms.fullScreen == -1 )
		{
			// borderless window at specific location, as for spanning
			// multiple monitor outputs
			x = parms.x + offsetX;  // SRS - Apply offsets for centering window on primary if requested display not found
			y = parms.y + offsetY;
			w = parms.width;
			h = parms.height;
		}
		else // windowed mode 0
		{
			RECT	r;

			// adjust width and height for window border
			r.bottom = parms.height;
			r.left = 0;
			r.top = 0;
			r.right = parms.width;

			AdjustWindowRect( &r, WINDOW_STYLE | WS_SYSMENU, FALSE );

			w = r.right - r.left;
			h = r.bottom - r.top;

			x = parms.x + offsetX;  // SRS - Apply offsets for centering window on primary if requested display not found
			y = parms.y + offsetY;
		}
	}

	return true;
}

static bool GetCenteredWindowDimensions( int& x, int& y, int& w, int& h )
{
	// get position and size of primary display for windowed mode (parms.fullScreen = 0)
	int displayX, displayY, displayW, displayH, displayHz = 0;
	if( !GetDisplayCoordinates( DisplayPrimary(), displayX, displayY, displayW, displayH, displayHz ) )
	{
		return false;
	}

	// find the centered position not exceeding primary display bounds
	const int centreX = displayX + displayW / 2;
	const int centreY = displayY + displayH / 2;
	const int left = centreX - w / 2;
	const int right = left + w;
	const int top = centreY - h / 2;
	const int bottom = top + h;
	x = Max( left, displayX );
	y = Max( top, displayY );
	w = Min( right - left, displayW );
	h = Min( bottom - top, displayH );

	return true;
}

bool DeviceManager::CreateWindowDeviceAndSwapChain( const glimpParms_t& parms, const char* windowTitle )
{
	if( common != nullptr && common->IsRenderBridge() )
	{
		m_DeviceParams.headless = true;
		windowInstance = win32.hInstance;
		windowHandle = nullptr;
		win32.hWnd = NULL;
		win32.hDC = NULL;
		m_windowVisible = true;
		m_DeviceParams.backBufferWidth = ( uint32_t )Max( 16, parms.width );
		m_DeviceParams.backBufferHeight = ( uint32_t )Max( 16, parms.height );
		m_DeviceParams.backBufferSampleCount = parms.multiSamples;
		m_RequestedVSync = 0;
		m_DeviceParams.vsyncEnabled = 0;
		m_DeviceParams.enableRayTracingExtensions = r_rayTracing.GetBool() || r_bakeRayTracing.GetBool();
		m_DeviceParams.refreshRate = 60u;
		m_DeviceParams.refreshRateNumerator = 60u;
		m_DeviceParams.refreshRateDenominator = 1u;
		return CreateDeviceAndSwapChain();
	}

	int x, y, w, h;
	if( !GLW_GetWindowDimensions( parms, x, y, w, h ) )
	{
		return false;
	}

	// SRS - if in windowed mode, start with centered on primary display, afterwards use r_windowX / r_windowY
	if( parms.fullScreen == 0 )
	{
		if( !GetCenteredWindowDimensions( x, y, w, h ) )
		{
			return false;
		}
	}

	int	stylebits;
	int	exstyle;

	if( parms.fullScreen != 0 )
	{
		exstyle = WS_EX_TOPMOST;
		stylebits = WS_POPUP | WS_VISIBLE | WS_SYSMENU;
	}
	else
	{
		exstyle = 0;
		stylebits = WINDOW_STYLE | WS_SYSMENU;
	}

	win32.hWnd = CreateWindowEx(
					 exstyle,
					 WIN32_WINDOW_CLASS_NAME,
					 GAME_NAME,
					 stylebits,
					 x, y, w, h,
					 NULL,
					 NULL,
					 win32.hInstance,
					 NULL );

	windowInstance = win32.hInstance;
	windowHandle = win32.hWnd;

	if( !win32.hWnd )
	{
		common->Printf( "^3CreateWindowDeviceAndSwapChain() - Couldn't create window^0\n" );
		return false;
	}

	::SetTimer( win32.hWnd, 0, 100, NULL );

	ShowWindow( win32.hWnd, SW_SHOW );
	UpdateWindow( win32.hWnd );
	common->Printf( "...created window @ %d,%d (%dx%d)\n", x, y, w, h );

	// makeCurrent NULL frees the DC, so get another
	win32.hDC = GetDC( win32.hWnd );
	if( !win32.hDC )
	{
		common->Printf( "^3CreateWindowDeviceAndSwapChain() - GetDC() failed^0\n" );
		return false;
	}

	// SRS - Get window's client area dimensions to set initial swapchain size
	RECT rect;
	if( !GetClientRect( win32.hWnd, &rect ) )
	{
		common->Printf( "^3CreateWindowDeviceAndSwapChain() - GetClientRect() failed^0\n" );
		return false;
	}

	m_DeviceParams.backBufferWidth = rect.right - rect.left;
	m_DeviceParams.backBufferHeight = rect.bottom - rect.top;

	// RB
	m_DeviceParams.backBufferSampleCount = parms.multiSamples;
	m_RequestedVSync = r_swapInterval.GetInteger();
	m_DeviceParams.vsyncEnabled = m_RequestedVSync;
	m_DeviceParams.enableRayTracingExtensions = r_rayTracing.GetBool() || r_bakeRayTracing.GetBool();	// TRACK J ( WP-J33 ) + WP-RTSSR

	// WP-RR8 (T1.4): Query exact rational display refresh via QueryDisplayConfig before swapchain creation
	{
		rationalRefreshInfo_t refreshInfo;
		if( QueryRationalDisplayRefresh( win32.hWnd, NULL, refreshInfo ) )
		{
			m_DeviceParams.refreshRate = ( uint32_t )refreshInfo.displayHz;
			m_DeviceParams.refreshRateNumerator = refreshInfo.numerator;
			m_DeviceParams.refreshRateDenominator = refreshInfo.denominator;
		}
		else
		{
			m_DeviceParams.refreshRate = ( parms.displayHz > 0 ) ? ( uint32_t )parms.displayHz : 60u;
			m_DeviceParams.refreshRateNumerator = m_DeviceParams.refreshRate;
			m_DeviceParams.refreshRateDenominator = 1u;
		}
	}

	if( !CreateDeviceAndSwapChain() )
	{
		return false;
	}

	SetForegroundWindow( win32.hWnd );
	SetFocus( win32.hWnd );

	return true;
}

void DeviceManager::UpdateWindowSize( const glimpParms_t& parms )
{
	m_windowVisible = true;

	if( int( m_DeviceParams.backBufferWidth ) != parms.width ||
			int( m_DeviceParams.backBufferHeight ) != parms.height ||
			( !m_DeviceParams.headless && ( m_DeviceParams.vsyncEnabled != m_RequestedVSync || NeedsSwapChainRecreate() ) && GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN ) )
	{
		if( parms.width <= 0 || parms.height <= 0 || !CanResizeSwapChain() )
		{
			return;
		}

		// window is not minimized, and the size has changed
		if( m_DeviceParams.headless && GetDevice() != nullptr )
		{
			GetDevice()->waitForIdle();
		}

		BackBufferResizing();

		m_DeviceParams.backBufferWidth = parms.width;
		m_DeviceParams.backBufferHeight = parms.height;
		m_DeviceParams.backBufferSampleCount = parms.multiSamples;
		m_DeviceParams.vsyncEnabled = m_RequestedVSync;

		ResizeSwapChain();

		// SRS - Get actual swapchain dimensions to set new render size
		deviceManager->GetWindowDimensions( glConfig.nativeScreenWidth, glConfig.nativeScreenHeight );

		BackBufferResized();

		if( m_DeviceParams.headless && GetDevice() != nullptr )
		{
			GetDevice()->waitForIdle();
		}
	}
	else
	{
		m_DeviceParams.vsyncEnabled = m_RequestedVSync;
	}
}

/*
===================
PrintCDSError
===================
*/
static void PrintCDSError( int value )
{
	switch( value )
	{
		case DISP_CHANGE_RESTART:
			common->Printf( "restart required\n" );
			break;
		case DISP_CHANGE_BADPARAM:
			common->Printf( "bad param\n" );
			break;
		case DISP_CHANGE_BADFLAGS:
			common->Printf( "bad flags\n" );
			break;
		case DISP_CHANGE_FAILED:
			common->Printf( "DISP_CHANGE_FAILED\n" );
			break;
		case DISP_CHANGE_BADMODE:
			common->Printf( "bad mode\n" );
			break;
		case DISP_CHANGE_NOTUPDATED:
			common->Printf( "not updated\n" );
			break;
		default:
			common->Printf( "unknown error %d\n", value );
			break;
	}
}

/*
===================
GLW_ChangeDislaySettingsIfNeeded

Optionally ChangeDisplaySettings to get a different fullscreen resolution.
Default uses the full desktop resolution.
===================
*/
static bool GLW_ChangeDislaySettingsIfNeeded( glimpParms_t parms )
{
	// If we had previously changed the display settings on a different monitor,
	// go back to standard.
	if( win32.cdsFullscreen != 0 && win32.cdsFullscreen != parms.fullScreen )
	{
		win32.cdsFullscreen = 0;
		ChangeDisplaySettings( 0, 0 );
		Sys_Sleep( 1000 ); // Give the driver some time to think about this change
	}

	// 0 is dragable mode on desktop, -1 is borderless window on desktop, -2 is fullscreen borderless window on current monitor at desktop resolution
	if( parms.fullScreen <= 0 )
	{
		// SRS - Set zero value to skip next settings reset and enable windowed mode input handling (i.e. mouse, ALT-tab)
		win32.cdsFullscreen = 0;
		return true;
	}

	// if we are already on the right display in the right resolution, don't do a ChangeDisplaySettings
	int x, y, width, height, displayHz;

	if( !GetDisplayCoordinates( parms.fullScreen - 1, x, y, width, height, displayHz ) )
	{
		return false;
	}
	if( win32.cdsFullscreen == parms.fullScreen && width == parms.width && height == parms.height && ( displayHz == parms.displayHz || parms.displayHz == 0 ) )
	{
		return true;
	}

	DEVMODE dm = {};

	dm.dmSize = sizeof( dm );

	dm.dmPelsWidth  = parms.width;
	dm.dmPelsHeight = parms.height;
	dm.dmBitsPerPel = 32;
	dm.dmFields     = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
	if( parms.displayHz != 0 )
	{
		dm.dmDisplayFrequency = parms.displayHz;
		dm.dmFields |= DM_DISPLAYFREQUENCY;
	}

	common->Printf( "...calling CDS: " );

	const char* const deviceName = GetDisplayName( parms.fullScreen - 1 );

	int		cdsRet;
	if( ( cdsRet = ChangeDisplaySettingsEx(
					   deviceName,
					   &dm,
					   NULL,
					   CDS_FULLSCREEN,
					   NULL ) ) == DISP_CHANGE_SUCCESSFUL )
	{
		common->Printf( "ok\n" );
		win32.cdsFullscreen = parms.fullScreen;
		return true;
	}

	common->Printf( "^3failed^0, " );
	PrintCDSError( cdsRet );
	return false;
}

void DeviceManager::SetWindowTitle( const char* title )
{
	SetWindowTextA( ( HWND )windowHandle, title );
}

void GLimp_PreInit()
{
	// DG: not needed on this platform, so just do nothing
}

// SRS - Function to get display frequency of monitor hosting the current window
static int GetDisplayFrequency( glimpParms_t parms )
{
	HMONITOR hMonitor = MonitorFromWindow( win32.hWnd, MONITOR_DEFAULTTOPRIMARY );

	MONITORINFOEX minfo;
	minfo.cbSize = sizeof( minfo );
	if( !GetMonitorInfo( hMonitor, &minfo ) )
	{
		return parms.displayHz;
	}

	DEVMODE devmode;
	devmode.dmSize = sizeof( devmode );
	if( !EnumDisplaySettings( minfo.szDevice, ENUM_CURRENT_SETTINGS, &devmode ) )
	{
		return parms.displayHz;
	}

	return devmode.dmDisplayFrequency;
}

/*
===================
GLimp_Init

This is the platform specific OpenGL initialization function.  It
is responsible for loading OpenGL, initializing it,
creating a window of the appropriate size, doing
fullscreen manipulations, etc.  Its overall responsibility is
to make sure that a functional OpenGL subsystem is operating
when it returns to the ref.

If there is any failure, the renderer will revert back to safe
parameters and try again.
===================
*/
bool GLimp_Init( glimpParms_t parms )
{
	if( common != nullptr && common->IsRenderBridge() )
	{
		if( !deviceManager->CreateWindowDeviceAndSwapChain( parms, GAME_NAME ) )
		{
			GLimp_Shutdown();
			return false;
		}
		glConfig.isFullscreen = 0;
		deviceManager->GetWindowDimensions( glConfig.nativeScreenWidth, glConfig.nativeScreenHeight );
		glConfig.displayFrequency = 60;
		glConfig.displayRefreshNumerator = 60u;
		glConfig.displayRefreshDenominator = 1u;
		glConfig.displayIsVRR = false;
		glConfig.multisamples = parms.multiSamples;
		glConfig.pixelAspect = 1.0f;
		glConfig.physicalScreenWidthInCentimeters = 100.0f;
		return true;
	}

	HDC		hDC;

	// check our desktop attributes
	hDC = GetDC( GetDesktopWindow() );
	win32.desktopBitsPixel = GetDeviceCaps( hDC, BITSPIXEL );
	win32.desktopWidth = GetDeviceCaps( hDC, HORZRES );
	win32.desktopHeight = GetDeviceCaps( hDC, VERTRES );
	ReleaseDC( GetDesktopWindow(), hDC );

	// we can't run in a window unless it is 32 bpp
	if( win32.desktopBitsPixel < 32 && parms.fullScreen <= 0 )
	{
		common->Printf( "^3Windowed mode requires 32 bit desktop depth^0\n" );
		return false;
	}

	// save the hardware gamma so it can be
	// restored on exit
	GLimp_SaveGamma();

	// create our window classes if we haven't already
	GLW_CreateWindowClasses();

	// Optionally ChangeDisplaySettings to get a different fullscreen resolution.
	if( !GLW_ChangeDislaySettingsIfNeeded( parms ) )
	{
		GLimp_Shutdown();
		return false;
	}

	// try to create a window with the correct pixel format
	// and init the renderer context
	if( !deviceManager->CreateWindowDeviceAndSwapChain( parms, GAME_NAME ) )
	{
		//deviceManager->Shutdown();
		GLimp_Shutdown();
		return false;
	}

	glConfig.isFullscreen = parms.fullScreen;

	if( parms.fullScreen )
	{
		// SRS - Get window's client area dimensions to set initial render size for fullscreen modes
		RECT rect;
		if( !GetClientRect( win32.hWnd, &rect ) )
		{
			common->Printf( "^3GLimp_Init() - GetClientRect() failed^0\n" );
			GLimp_Shutdown();
			return false;
		}

		glConfig.nativeScreenWidth = rect.right - rect.left;
		glConfig.nativeScreenHeight = rect.bottom - rect.top;
	}
	else
	{
		// SRS - Get actual swapchain dimensions to set initial render size for windowed mode
		deviceManager->GetWindowDimensions( glConfig.nativeScreenWidth, glConfig.nativeScreenHeight );
	}

	{
		rationalRefreshInfo_t refreshInfo;
		if( QueryRationalDisplayRefresh( win32.hWnd, NULL, refreshInfo ) )
		{
			ApplyDisplayRefreshToConfig( refreshInfo );
			common->Printf( "Display refresh: %.3f Hz (%u/%u via %s)\n",
							( double )refreshInfo.numerator / ( double )refreshInfo.denominator,
							refreshInfo.numerator, refreshInfo.denominator,
							refreshInfo.hasDisplayConfig ? "QueryDisplayConfig" : "EnumDisplaySettings" );
			StartVrrProbeThread( refreshInfo );
		}
		else
		{
			s_vrrProbe.lastMonitor = ( win32.hWnd != NULL ) ? MonitorFromWindow( win32.hWnd, MONITOR_DEFAULTTOPRIMARY ) : NULL;
			s_vrrProbe.probeFailed.store( true, std::memory_order_release );
			glConfig.displayFrequency = GetDisplayFrequency( parms );
			glConfig.displayRefreshNumerator = ( glConfig.displayFrequency > 0 ) ? ( uint32 )glConfig.displayFrequency : 60u;
			glConfig.displayRefreshDenominator = 1u;
			glConfig.displayIsVRR = ( r_vrrPacing.GetInteger() == 2 );
		}
	}
	glConfig.multisamples = parms.multiSamples;

	glConfig.pixelAspect = 1.0f;	// FIXME: some monitor modes may be distorted
	// should side-by-side stereo modes be consider aspect 0.5?

	// get the screen size, which may not be reliable...
	// If we use the windowDC, I get my 30" monitor, even though the window is
	// on a 27" monitor, so get a dedicated DC for the full screen device name.
	const idStr deviceName = GetDeviceName( Max( 0, parms.fullScreen - 1 ) );

	HDC deviceDC = CreateDC( deviceName.c_str(), deviceName.c_str(), NULL, NULL );
	const int mmWide = GetDeviceCaps( win32.hDC, HORZSIZE );
	DeleteDC( deviceDC );

	if( mmWide == 0 )
	{
		glConfig.physicalScreenWidthInCentimeters = 100.0f;
	}
	else
	{
		glConfig.physicalScreenWidthInCentimeters = 0.1f * mmWide;
	}

	return true;
}

/*
===================
GLimp_SetScreenParms

Sets up the screen based on passed parms..
===================
*/
bool GLimp_SetScreenParms( glimpParms_t parms )
{
	if( deviceManager != nullptr && deviceManager->IsHeadless() )
	{
		const int maxDim = Min( 8192, ( glConfig.maxTextureSize2D > 0 ) ? glConfig.maxTextureSize2D : 8192 );
		glimpParms_t clamped = parms;
		clamped.width = idMath::ClampInt( 16, maxDim, parms.width );
		clamped.height = idMath::ClampInt( 16, maxDim, parms.height );
		deviceManager->UpdateWindowSize( clamped );
		glConfig.isFullscreen = 0;
		glConfig.pixelAspect = 1.0f;
		glConfig.multisamples = clamped.multiSamples;
		return true;
	}

	// Optionally ChangeDisplaySettings to get a different fullscreen resolution.
	if( !GLW_ChangeDislaySettingsIfNeeded( parms ) )
	{
		return false;
	}

	int x, y, w, h;
	if( !GLW_GetWindowDimensions( parms, x, y, w, h ) )
	{
		return false;
	}

	int exstyle;
	int stylebits;

	if( parms.fullScreen )
	{
		exstyle = WS_EX_TOPMOST;
		stylebits = WS_POPUP | WS_VISIBLE | WS_SYSMENU;
	}
	else
	{
		exstyle = 0;
		stylebits = WINDOW_STYLE | WS_SYSMENU;
	}

	// TODO(Stephen): Update the swap chain.
	SetWindowLong( win32.hWnd, GWL_STYLE, stylebits );
	SetWindowLong( win32.hWnd, GWL_EXSTYLE, exstyle );
	// SRS - only fullscreen modes > 0 are set as topmost so alt-tab works with windowed & borderless modes <= 0
	SetWindowPos( win32.hWnd, parms.fullScreen > 0 ? HWND_TOPMOST : HWND_NOTOPMOST, x, y, w, h, SWP_SHOWWINDOW );

	glConfig.isFullscreen = parms.fullScreen;
	glConfig.pixelAspect = 1.0f;	// FIXME: some monitor modes may be distorted

	// SRS - Get window's client area dimensions to set new render size
	RECT rect;
	if( !GetClientRect( win32.hWnd, &rect ) )
	{
		common->Printf( "^3GLimp_SetScreenParms() - GetClientRect() failed^0\n" );
		return false;
	}

	glConfig.nativeScreenWidth = rect.right - rect.left;
	glConfig.nativeScreenHeight = rect.bottom - rect.top;

	{
		rationalRefreshInfo_t refreshInfo;
		if( QueryRationalDisplayRefresh( win32.hWnd, NULL, refreshInfo ) )
		{
			ApplyDisplayRefreshToConfig( refreshInfo );
			StartVrrProbeThread( refreshInfo );
		}
		else
		{
			s_vrrProbe.lastMonitor = ( win32.hWnd != NULL ) ? MonitorFromWindow( win32.hWnd, MONITOR_DEFAULTTOPRIMARY ) : NULL;
			s_vrrProbe.probeFailed.store( true, std::memory_order_release );
			glConfig.displayFrequency = GetDisplayFrequency( parms );
			glConfig.displayRefreshNumerator = ( glConfig.displayFrequency > 0 ) ? ( uint32 )glConfig.displayFrequency : 60u;
			glConfig.displayRefreshDenominator = 1u;
		}
	}
	glConfig.multisamples = parms.multiSamples;

	return true;
}

void DeviceManager::Shutdown()
{
	DestroyDeviceAndSwapChain();

	const char* success[] = { "failed", "success" };
	int retVal;

	// release DC
	if( win32.hDC )
	{
		retVal = ReleaseDC( win32.hWnd, win32.hDC ) != 0;
		common->Printf( "...releasing DC: %s\n", success[retVal] );
		win32.hDC = NULL;
	}

	// destroy window
	if( windowHandle )
	{
		common->Printf( "...destroying window\n" );
		ShowWindow( ( HWND )windowHandle, SW_HIDE );
		DestroyWindow( ( HWND )windowHandle );
		windowHandle = nullptr;
		win32.hWnd = NULL;
	}
}

/*
===================
GLimp_Shutdown

This routine does all OS specific shutdown procedures for the OpenGL
subsystem.
===================
*/
void GLimp_Shutdown()
{
	const bool wasHeadless = ( deviceManager != nullptr && deviceManager->IsHeadless() );
	StopVrrProbeThread( true );

	if( deviceManager )
	{
		deviceManager->Shutdown();
	}

	if( wasHeadless )
	{
		return;
	}

	// reset display settings
	if( win32.cdsFullscreen )
	{
		common->Printf( "...resetting display\n" );
		ChangeDisplaySettings( 0, 0 );
		win32.cdsFullscreen = 0;
	}

	// restore gamma
	GLimp_RestoreGamma();
}




