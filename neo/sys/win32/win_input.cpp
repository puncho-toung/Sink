/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2012 Robert Beckebans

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
#include "../sys_session_local.h"

#include "win_local.h"

#include <atomic>

#define DINPUT_BUFFERSIZE           256

idCVar in_rawMouse( "in_rawMouse", "1", CVAR_SYSTEM | CVAR_ARCHIVE | CVAR_BOOL, "Use WM_INPUT + batched GetRawInputBuffer mouse input (0 = legacy DirectInput8)" );
idCVar in_rawMouseDebug( "in_rawMouseDebug", "0", CVAR_SYSTEM | CVAR_BOOL, "Log diagnostic RawInput Win32 message-pump lag warnings when >100 ms" );

// WP-RR8 (T1.2): Lock-free RawInput mouse accumulator & monotonic button-press counters
namespace
{
	static const int RAW_MOUSE_NUM_BUTTONS = 5;
	static const int RAW_INPUT_BATCH_BYTES = 32 * 1024;
	static const int RAW_INPUT_MAX_BATCHES = 64;

	struct rawMouseState_t
	{
		std::atomic<int64_t>	deltaX{ 0 };
		std::atomic<int64_t>	deltaY{ 0 };
		std::atomic<int>		wheelDelta{ 0 };
		std::atomic<uint32_t>	pressCount[RAW_MOUSE_NUM_BUTTONS];
		std::atomic<uint32_t>	releaseCount[RAW_MOUSE_NUM_BUTTONS];
		std::atomic<uint32_t>	downMask{ 0 };

		// Consumed on main thread only inside Sys_PollMouseInputEvents / reset
		uint32_t				consumedPress[RAW_MOUSE_NUM_BUTTONS] = {};
		uint32_t				consumedRelease[RAW_MOUSE_NUM_BUTTONS] = {};
		bool					emittedDown[RAW_MOUSE_NUM_BUTTONS] = {};
		int						wheelRemainder = 0;

		// Diagnostics
		uint64					packetsTotal = 0;
		uint64					batchesTotal = 0;
		uint32					maxBatchPackets = 0;
		uint64					pumpLagWarnings = 0;
		DWORD					lastLagWarnTick = 0;
		DWORD					activateTick = 0;

		rawMouseState_t()
		{
			for( int i = 0; i < RAW_MOUSE_NUM_BUTTONS; i++ )
			{
				pressCount[i].store( 0, std::memory_order_relaxed );
				releaseCount[i].store( 0, std::memory_order_relaxed );
			}
		}
	};

	rawMouseState_t s_rawMouse;
}

static void IN_ResetRawMouseState()
{
	s_rawMouse.deltaX.store( 0, std::memory_order_release );
	s_rawMouse.deltaY.store( 0, std::memory_order_release );
	s_rawMouse.wheelDelta.store( 0, std::memory_order_release );
	s_rawMouse.downMask.store( 0, std::memory_order_release );
	for( int b = 0; b < RAW_MOUSE_NUM_BUTTONS; b++ )
	{
		s_rawMouse.consumedPress[b] = s_rawMouse.pressCount[b].load( std::memory_order_acquire );
		s_rawMouse.consumedRelease[b] = s_rawMouse.releaseCount[b].load( std::memory_order_acquire );
		s_rawMouse.emittedDown[b] = false;
	}
	s_rawMouse.wheelRemainder = 0;
}

static void IN_ProcessRawMousePacket( const RAWINPUT* raw )
{
	if( raw == NULL || raw->header.dwType != RIM_TYPEMOUSE )
	{
		return;
	}

	s_rawMouse.packetsTotal++;
	if( !win32.mouseGrabbed )
	{
		return;
	}

	const RAWMOUSE& m = raw->data.mouse;

	// Only accumulate true relative hardware deltas; ignore absolute pointer packets (e.g. RDP/tablet)
	if( ( m.usFlags & MOUSE_MOVE_ABSOLUTE ) == 0 )
	{
		if( m.lLastX != 0 )
		{
			s_rawMouse.deltaX.fetch_add( ( int64_t )m.lLastX, std::memory_order_relaxed );
		}
		if( m.lLastY != 0 )
		{
			s_rawMouse.deltaY.fetch_add( ( int64_t )m.lLastY, std::memory_order_relaxed );
		}
	}

	const USHORT flags = m.usButtonFlags;
	if( flags != 0 )
	{
		static const USHORT kDownFlags[RAW_MOUSE_NUM_BUTTONS] =
		{
			RI_MOUSE_BUTTON_1_DOWN,
			RI_MOUSE_BUTTON_2_DOWN,
			RI_MOUSE_BUTTON_3_DOWN,
			RI_MOUSE_BUTTON_4_DOWN,
			RI_MOUSE_BUTTON_5_DOWN
		};
		static const USHORT kUpFlags[RAW_MOUSE_NUM_BUTTONS] =
		{
			RI_MOUSE_BUTTON_1_UP,
			RI_MOUSE_BUTTON_2_UP,
			RI_MOUSE_BUTTON_3_UP,
			RI_MOUSE_BUTTON_4_UP,
			RI_MOUSE_BUTTON_5_UP
		};

		const bool swapButtons = ( ::GetSystemMetrics( SM_SWAPBUTTON ) != 0 );
		for( int b = 0; b < RAW_MOUSE_NUM_BUTTONS; b++ )
		{
			const int dst = ( b < 2 && swapButtons ) ? ( 1 - b ) : b;
			if( ( flags & kDownFlags[b] ) != 0 )
			{
				s_rawMouse.pressCount[dst].fetch_add( 1u, std::memory_order_release );
				s_rawMouse.downMask.fetch_or( 1u << dst, std::memory_order_release );
			}
			if( ( flags & kUpFlags[b] ) != 0 )
			{
				s_rawMouse.releaseCount[dst].fetch_add( 1u, std::memory_order_release );
				s_rawMouse.downMask.fetch_and( ~( 1u << dst ), std::memory_order_release );
			}
		}

		if( ( flags & RI_MOUSE_WHEEL ) != 0 )
		{
			const int wheel = ( int )( SHORT )m.usButtonData;
			if( wheel != 0 )
			{
				s_rawMouse.wheelDelta.fetch_add( wheel, std::memory_order_relaxed );
			}
		}
	}
}

void IN_DrainRawInputBuffer()
{
	if( !win32.rawMouseActive || !win32.rawMouseRegistered )
	{
		return;
	}

	alignas( 8 ) static BYTE rawBuf[RAW_INPUT_BATCH_BYTES];

	for( int batch = 0; batch < RAW_INPUT_MAX_BATCHES; batch++ )
	{
		UINT cbSize = sizeof( rawBuf );
		const UINT count = GetRawInputBuffer( reinterpret_cast<PRAWINPUT>( rawBuf ), &cbSize, sizeof( RAWINPUTHEADER ) );
		if( count == 0 || count == ( UINT )-1 )
		{
			break;
		}

		s_rawMouse.batchesTotal++;
		if( count > s_rawMouse.maxBatchPackets )
		{
			s_rawMouse.maxBatchPackets = count;
		}

		PRAWINPUT pRaw = reinterpret_cast<PRAWINPUT>( rawBuf );
		const uintptr_t rawEnd = reinterpret_cast<uintptr_t>( rawBuf ) + sizeof( rawBuf );
		for( UINT i = 0; i < count; i++ )
		{
			IN_ProcessRawMousePacket( pRaw );
			if( pRaw->header.dwSize < sizeof( RAWINPUTHEADER ) )
			{
				break;
			}
			const uintptr_t nextAddr = ( reinterpret_cast<uintptr_t>( pRaw ) + pRaw->header.dwSize + ( sizeof( void* ) - 1u ) ) & ~( sizeof( void* ) - 1u );
			if( nextAddr + sizeof( RAWINPUTHEADER ) > rawEnd )
			{
				break;
			}
			pRaw = reinterpret_cast<PRAWINPUT>( nextAddr );
		}
	}
}

void IN_HandleRawInputMessage( LPARAM lParam )
{
	if( !win32.rawMouseActive )
	{
		return;
	}

	// Detect severe Win32 message-pump starvation (>100 ms lag from kernel enqueue to dispatch)
	// while actively grabbed and past the post-grab/map-load grace period. Avoid <100 ms thresholds
	// because GetTickCount() has 15.625 ms granularity (two ticks = 31 ms on a normal 60 Hz frame).
	if( win32.mouseGrabbed && win32.activeApp )
	{
		const DWORD nowTick = GetTickCount();
		if( nowTick - s_rawMouse.activateTick >= 500 )
		{
			const DWORD msgTime = GetMessageTime();
			const DWORD lagMs = nowTick - msgTime;
			if( lagMs > 100 && lagMs < 60000 )
			{
				s_rawMouse.pumpLagWarnings++;
				if( in_rawMouseDebug.GetBool() && nowTick - s_rawMouse.lastLagWarnTick >= 500 )
				{
					s_rawMouse.lastLagWarnTick = nowTick;
					common->DPrintf( "in_rawMouse: Win32 message-pump lag %u ms (total lag events: %llu)\n",
									 ( unsigned int )lagMs, ( unsigned long long )s_rawMouse.pumpLagWarnings );
				}
			}
		}
	}

	alignas( 8 ) BYTE packetBuf[128];
	UINT cbSize = sizeof( packetBuf );
	const UINT bytes = GetRawInputData( reinterpret_cast<HRAWINPUT>( lParam ), RID_INPUT, packetBuf, &cbSize, sizeof( RAWINPUTHEADER ) );
	if( bytes != ( UINT )-1 && bytes >= sizeof( RAWINPUTHEADER ) )
	{
		IN_ProcessRawMousePacket( reinterpret_cast<const RAWINPUT*>( packetBuf ) );
	}

	// Drain any remaining queued WM_INPUT packets in batched kernel calls
	IN_DrainRawInputBuffer();
}

void IN_UpdateRawMouseClip()
{
	if( !win32.rawMouseActive || !win32.mouseGrabbed || win32.hWnd == NULL )
	{
		return;
	}

	RECT rect;
	if( GetClientRect( win32.hWnd, &rect ) && rect.right > rect.left && rect.bottom > rect.top )
	{
		POINT tl = { rect.left, rect.top };
		POINT br = { rect.right, rect.bottom };
		ClientToScreen( win32.hWnd, &tl );
		ClientToScreen( win32.hWnd, &br );
		RECT clipRect = { tl.x, tl.y, br.x, br.y };
		ClipCursor( &clipRect );
	}
}

bool IN_IsRawMouseActive()
{
	return win32.rawMouseActive;
}

bool IN_IsRawMouseGrabbed()
{
	return win32.rawMouseActive && win32.mouseGrabbed;
}

static bool IN_InitRawMouse()
{
	if( win32.hWnd == NULL )
	{
		return false;
	}

	RAWINPUTDEVICE rid = {};
	rid.usUsagePage = 0x01; // HID_USAGE_PAGE_GENERIC
	rid.usUsage = 0x02;     // HID_USAGE_GENERIC_MOUSE
	rid.dwFlags = 0;        // Foreground only (no RIDEV_INPUTSINK, keep legacy WM_* for ungrabbed UI/ImGui)
	rid.hwndTarget = win32.hWnd;

	if( !RegisterRawInputDevices( &rid, 1, sizeof( rid ) ) )
	{
		common->Printf( "mouse: RegisterRawInputDevices failed (error %lu), falling back to DirectInput8\n", GetLastError() );
		return false;
	}

	win32.rawMouseRegistered = true;
	win32.rawMouseActive = true;
	IN_ResetRawMouseState();
	IN_DrainRawInputBuffer();
	IN_ResetRawMouseState();

	common->Printf( "mouse: RawInput (WM_INPUT + batched GetRawInputBuffer) initialized.\n" );
	return true;
}

static void IN_ShutdownRawMouse()
{
	if( win32.rawMouseRegistered )
	{
		RAWINPUTDEVICE rid = {};
		rid.usUsagePage = 0x01;
		rid.usUsage = 0x02;
		rid.dwFlags = RIDEV_REMOVE;
		rid.hwndTarget = NULL;
		RegisterRawInputDevices( &rid, 1, sizeof( rid ) );
		win32.rawMouseRegistered = false;
	}
	win32.rawMouseActive = false;
	ClipCursor( NULL );
	IN_ResetRawMouseState();
}

/*
============================================================

DIRECT INPUT KEYBOARD CONTROL

============================================================
*/

bool IN_StartupKeyboard()
{
	HRESULT hr;
	bool    bExclusive;
	bool    bForeground;
	bool    bImmediate;
	bool    bDisableWindowsKey;
	DWORD   dwCoopFlags;

	if( !win32.g_pdi )
	{
		common->Printf( "keyboard: DirectInput has not been started\n" );
		return false;
	}

	if( win32.g_pKeyboard )
	{
		win32.g_pKeyboard->Release();
		win32.g_pKeyboard = NULL;
	}

	// Detrimine where the buffer would like to be allocated
	bExclusive         = false;
	bForeground        = true;
	bImmediate         = false;
	bDisableWindowsKey = true;

	if( bExclusive )
	{
		dwCoopFlags = DISCL_EXCLUSIVE;
	}
	else
	{
		dwCoopFlags = DISCL_NONEXCLUSIVE;
	}

	if( bForeground )
	{
		dwCoopFlags |= DISCL_FOREGROUND;
	}
	else
	{
		dwCoopFlags |= DISCL_BACKGROUND;
	}

	// Disabling the windows key is only allowed only if we are in foreground nonexclusive
	if( bDisableWindowsKey && !bExclusive && bForeground )
	{
		dwCoopFlags |= DISCL_NOWINKEY;
	}

	// Obtain an interface to the system keyboard device.
	if( FAILED( hr = win32.g_pdi->CreateDevice( GUID_SysKeyboard, &win32.g_pKeyboard, NULL ) ) )
	{
		common->Printf( "keyboard: couldn't find a keyboard device\n" );
		return false;
	}

	// Set the data format to "keyboard format" - a predefined data format
	//
	// A data format specifies which controls on a device we
	// are interested in, and how they should be reported.
	//
	// This tells DirectInput that we will be passing an array
	// of 256 bytes to IDirectInputDevice::GetDeviceState.
	if( FAILED( hr = win32.g_pKeyboard->SetDataFormat( &c_dfDIKeyboard ) ) )
	{
		return false;
	}

	// Set the cooperativity level to let DirectInput know how
	// this device should interact with the system and with other
	// DirectInput applications.
	hr = win32.g_pKeyboard->SetCooperativeLevel( win32.hWnd, dwCoopFlags );
	if( hr == DIERR_UNSUPPORTED && !bForeground && bExclusive )
	{
		common->Printf( "keyboard: SetCooperativeLevel() returned DIERR_UNSUPPORTED.\nFor security reasons, background exclusive keyboard access is not allowed.\n" );
		return false;
	}

	if( FAILED( hr ) )
	{
		return false;
	}

	if( !bImmediate )
	{
		// IMPORTANT STEP TO USE BUFFERED DEVICE DATA!
		//
		// DirectInput uses unbuffered I/O (buffer size = 0) by default.
		// If you want to read buffered data, you need to set a nonzero
		// buffer size.
		//
		// Set the buffer size to DINPUT_BUFFERSIZE (defined above) elements.
		//
		// The buffer size is a DWORD property associated with the device.
		DIPROPDWORD dipdw;

		dipdw.diph.dwSize       = sizeof( DIPROPDWORD );
		dipdw.diph.dwHeaderSize = sizeof( DIPROPHEADER );
		dipdw.diph.dwObj        = 0;
		dipdw.diph.dwHow        = DIPH_DEVICE;
		dipdw.dwData            = DINPUT_BUFFERSIZE; // Arbitary buffer size

		if( FAILED( hr = win32.g_pKeyboard->SetProperty( DIPROP_BUFFERSIZE, &dipdw.diph ) ) )
		{
			return false;
		}
	}

	// Acquire the newly created device
	win32.g_pKeyboard->Acquire();

	common->Printf( "keyboard: DirectInput initialized.\n" );
	return true;
}

/*
==========================
IN_DeactivateKeyboard
==========================
*/
void IN_DeactivateKeyboard()
{
	if( !win32.g_pKeyboard )
	{
		return;
	}
	win32.g_pKeyboard->Unacquire();
}

/*
============================================================

DIRECT INPUT MOUSE CONTROL

============================================================
*/

/*
========================
IN_InitDirectInput
========================
*/

void IN_InitDirectInput()
{
	HRESULT		hr;

	common->Printf( "Initializing DirectInput...\n" );

	if( win32.g_pdi != NULL )
	{
		win32.g_pdi->Release();			// if the previous window was destroyed we need to do this
		win32.g_pdi = NULL;
	}

	// Register with the DirectInput subsystem and get a pointer
	// to a IDirectInput interface we can use.
	// Create the base DirectInput object
	if( FAILED( hr = DirectInput8Create( GetModuleHandle( NULL ), DIRECTINPUT_VERSION, IID_IDirectInput8, ( void** )&win32.g_pdi, NULL ) ) )
	{
		common->Printf( "DirectInputCreate failed\n" );
	}
}

/*
========================
IN_InitDIMouse
========================
*/
bool IN_InitDIMouse()
{
	HRESULT		hr;

	if( win32.g_pdi == NULL )
	{
		return false;
	}

	// obtain an interface to the system mouse device.
	hr = win32.g_pdi->CreateDevice( GUID_SysMouse, &win32.g_pMouse, NULL );

	if( FAILED( hr ) )
	{
		common->Printf( "mouse: Couldn't open DI mouse device\n" );
		return false;
	}

	// Set the data format to "mouse format" - a predefined data format
	//
	// A data format specifies which controls on a device we
	// are interested in, and how they should be reported.
	//
	// This tells DirectInput that we will be passing a
	// DIMOUSESTATE2 structure to IDirectInputDevice::GetDeviceState.
	if( FAILED( hr = win32.g_pMouse->SetDataFormat( &c_dfDIMouse2 ) ) )
	{
		common->Printf( "mouse: Couldn't set DI mouse format\n" );
		return false;
	}

	// set the cooperativity level.
	hr = win32.g_pMouse->SetCooperativeLevel( win32.hWnd, DISCL_EXCLUSIVE | DISCL_FOREGROUND );

	if( FAILED( hr ) )
	{
		common->Printf( "mouse: Couldn't set DI coop level\n" );
		return false;
	}


	// IMPORTANT STEP TO USE BUFFERED DEVICE DATA!
	//
	// DirectInput uses unbuffered I/O (buffer size = 0) by default.
	// If you want to read buffered data, you need to set a nonzero
	// buffer size.
	//
	// Set the buffer size to SAMPLE_BUFFER_SIZE (defined above) elements.
	//
	// The buffer size is a DWORD property associated with the device.
	DIPROPDWORD dipdw;
	dipdw.diph.dwSize       = sizeof( DIPROPDWORD );
	dipdw.diph.dwHeaderSize = sizeof( DIPROPHEADER );
	dipdw.diph.dwObj        = 0;
	dipdw.diph.dwHow        = DIPH_DEVICE;
	dipdw.dwData            = DINPUT_BUFFERSIZE; // Arbitary buffer size

	if( FAILED( hr = win32.g_pMouse->SetProperty( DIPROP_BUFFERSIZE, &dipdw.diph ) ) )
	{
		common->Printf( "mouse: Couldn't set DI buffersize\n" );
		return false;
	}

	IN_ActivateMouse();

	// clear any pending samples
	int	mouseEvents[MAX_MOUSE_EVENTS][2];
	Sys_PollMouseInputEvents( mouseEvents );

	common->Printf( "mouse: DirectInput initialized.\n" );
	return true;
}


/*
==========================
IN_ActivateMouse
==========================
*/
void IN_ActivateMouse()
{
	int i;
	HRESULT hr;

	if( !win32.in_mouse.GetBool() || win32.mouseGrabbed )
	{
		return;
	}

	if( win32.rawMouseActive )
	{
		win32.mouseGrabbed = true;
		for( i = 0; i < 10; i++ )
		{
			if( ::ShowCursor( false ) < 0 )
			{
				break;
			}
		}
		IN_UpdateRawMouseClip();
		IN_DrainRawInputBuffer();
		IN_ResetRawMouseState();
		static const int kVkMouseButtons[RAW_MOUSE_NUM_BUTTONS] =
		{
			VK_LBUTTON,
			VK_RBUTTON,
			VK_MBUTTON,
			VK_XBUTTON1,
			VK_XBUTTON2
		};
		const bool swapButtons = ( ::GetSystemMetrics( SM_SWAPBUTTON ) != 0 );
		uint32_t seedMask = 0u;
		for( int b = 0; b < RAW_MOUSE_NUM_BUTTONS; b++ )
		{
			if( idKeyInput::IsDown( K_MOUSE1 + b ) )
			{
				const int vk = kVkMouseButtons[( b < 2 && swapButtons ) ? ( 1 - b ) : b];
				if( ( GetAsyncKeyState( vk ) & 0x8000 ) != 0 )
				{
					s_rawMouse.emittedDown[b] = true;
					seedMask |= ( 1u << b );
				}
				else
				{
					Sys_QueEvent( SE_KEY, K_MOUSE1 + b, 0, 0, NULL, 0 );
				}
			}
		}
		if( seedMask != 0u )
		{
			s_rawMouse.downMask.fetch_or( seedMask, std::memory_order_release );
		}
		s_rawMouse.activateTick = GetTickCount();
		return;
	}

	if( !win32.g_pMouse )
	{
		return;
	}

	win32.mouseGrabbed = true;
	for( i = 0; i < 10; i++ )
	{
		if( ::ShowCursor( false ) < 0 )
		{
			break;
		}
	}

	// we may fail to reacquire if the window has been recreated
	hr = win32.g_pMouse->Acquire();
	if( FAILED( hr ) )
	{
		return;
	}

	// set the cooperativity level.
	hr = win32.g_pMouse->SetCooperativeLevel( win32.hWnd, DISCL_EXCLUSIVE | DISCL_FOREGROUND );
}

/*
==========================
IN_DeactivateMouse
==========================
*/
void IN_DeactivateMouse()
{
	int i;

	if( !win32.mouseGrabbed )
	{
		return;
	}

	if( win32.rawMouseActive )
	{
		ClipCursor( NULL );
		IN_ResetRawMouseState();
		for( i = 0; i < 10; i++ )
		{
			if( ::ShowCursor( true ) >= 0 )
			{
				break;
			}
		}
		win32.mouseGrabbed = false;
		return;
	}

	if( !win32.g_pMouse )
	{
		return;
	}

	win32.g_pMouse->Unacquire();

	for( i = 0; i < 10; i++ )
	{
		if( ::ShowCursor( true ) >= 0 )
		{
			break;
		}
	}
	win32.mouseGrabbed = false;
}

/*
==========================
IN_DeactivateMouseIfWindowed
==========================
*/
void IN_DeactivateMouseIfWindowed()
{
	if( !win32.cdsFullscreen )
	{
		IN_DeactivateMouse();
	}
}

/*
============================================================

  MOUSE CONTROL

============================================================
*/


/*
===========
Sys_ShutdownInput
===========
*/
void Sys_ShutdownInput()
{
	IN_DeactivateMouse();
	IN_ShutdownRawMouse();
	IN_DeactivateKeyboard();
	if( win32.g_pKeyboard )
	{
		win32.g_pKeyboard->Release();
		win32.g_pKeyboard = NULL;
	}

	if( win32.g_pMouse )
	{
		win32.g_pMouse->Release();
		win32.g_pMouse = NULL;
	}

	if( win32.g_pdi )
	{
		win32.g_pdi->Release();
		win32.g_pdi = NULL;
	}
}

/*
===========
Sys_InitInput
===========
*/
void Sys_InitInput()
{
	common->Printf( "\n------- Input Initialization -------\n" );
	IN_InitDirectInput();
	if( win32.in_mouse.GetBool() )
	{
		bool rawOk = false;
		if( in_rawMouse.GetBool() )
		{
			rawOk = IN_InitRawMouse();
		}
		if( !rawOk )
		{
			IN_InitDIMouse();
		}
		// don't grab the mouse on initialization
		Sys_GrabMouseCursor( false );
	}
	else
	{
		common->Printf( "Mouse control not active.\n" );
	}
	IN_StartupKeyboard();

	common->Printf( "------------------------------------\n" );
	win32.in_mouse.ClearModified();
	in_rawMouse.ClearModified();
}

/*
==================
IN_Frame

Called every frame, even if not generating commands
==================
*/
void IN_Frame()
{
	if( in_rawMouse.IsModified() )
	{
		in_rawMouse.ClearModified();
		const bool wantRaw = in_rawMouse.GetBool();
		if( wantRaw != win32.rawMouseActive && win32.in_mouse.GetBool() )
		{
			const bool wasGrabbed = win32.mouseGrabbed;
			if( wasGrabbed )
			{
				IN_DeactivateMouse();
			}
			if( wantRaw )
			{
				if( win32.g_pMouse != NULL )
				{
					win32.g_pMouse->Release();
					win32.g_pMouse = NULL;
				}
				if( !IN_InitRawMouse() )
				{
					IN_InitDIMouse();
				}
			}
			else
			{
				IN_ShutdownRawMouse();
				IN_InitDIMouse();
			}
			if( wasGrabbed )
			{
				IN_ActivateMouse();
			}
		}
	}

	bool	shouldGrab = true;

	if( !win32.in_mouse.GetBool() || !win32.activeApp )
	{
		shouldGrab = false;
	}
	// if fullscreen and active, we always want the mouse
	if( !win32.cdsFullscreen )
	{
		if( win32.mouseReleased )
		{
			shouldGrab = false;
		}
		if( win32.movingWindow )
		{
			shouldGrab = false;
		}
	}

	if( shouldGrab != win32.mouseGrabbed )
	{
		// Only keep held WASD movement keys across active-app editor cursor/RMB transitions;
		// always clear mouse buttons so DirectInput latches never stick after ungrab.
		const bool keepToolMove = win32.activeApp && !win32.movingWindow && !console->Active()
								  && ImGuiTools::ToolAllowsMoveWhileReleased();
		if( usercmdGen != NULL )
		{
			if( !keepToolMove )
			{
				usercmdGen->Clear();
			}
			else
			{
				usercmdGen->ClearMouseButtons();
			}
		}

		if( win32.mouseGrabbed )
		{
			IN_DeactivateMouse();
		}
		else
		{
			IN_ActivateMouse();

#if 0	// if we can't reacquire, try reinitializing
			if( !IN_InitDIMouse() )
			{
				win32.in_mouse.SetBool( false );
				return;
			}
#endif
		}
	}
}


void	Sys_GrabMouseCursor( bool grabIt )
{
	win32.mouseReleased = !grabIt;
	if( !grabIt )
	{
		// release it right now
		IN_Frame();
	}
}

//=====================================================================================

static DIDEVICEOBJECTDATA polled_didod[ DINPUT_BUFFERSIZE ];  // Receives buffered data

static int diFetch;
static byte toggleFetch[2][ 256 ];


#if 1
// I tried doing the full-state get to address a keyboard problem on one system,
// but it didn't make any difference

/*
====================
Sys_PollKeyboardInputEvents
====================
*/
int Sys_PollKeyboardInputEvents()
{
	DWORD              dwElements;
	HRESULT            hr;

	if( win32.g_pKeyboard == NULL )
	{
		return 0;
	}

	dwElements = DINPUT_BUFFERSIZE;
	hr = win32.g_pKeyboard->GetDeviceData( sizeof( DIDEVICEOBJECTDATA ),
										   polled_didod, &dwElements, 0 );
	if( hr != DI_OK )
	{
		// We got an error or we got DI_BUFFEROVERFLOW.
		//
		// Either way, it means that continuous contact with the
		// device has been lost, either due to an external
		// interruption, or because the buffer overflowed
		// and some events were lost.
		hr = win32.g_pKeyboard->Acquire();



		// nuke the garbage
		if( !FAILED( hr ) )
		{
			//Bug 951: The following command really clears the garbage input.
			//The original will still process keys in the buffer and was causing
			//some problems.
			win32.g_pKeyboard->GetDeviceData( sizeof( DIDEVICEOBJECTDATA ), NULL, &dwElements, 0 );
			dwElements = 0;
		}
		// hr may be DIERR_OTHERAPPHASPRIO or other errors.  This
		// may occur when the app is minimized or in the process of
		// switching, so just try again later
	}

	if( FAILED( hr ) )
	{
		return 0;
	}

	return dwElements;
}

#else

/*
====================
Sys_PollKeyboardInputEvents

Fake events by getting the entire device state
and checking transitions
====================
*/
int Sys_PollKeyboardInputEvents()
{
	HRESULT            hr;

	if( win32.g_pKeyboard == NULL )
	{
		return 0;
	}

	hr = win32.g_pKeyboard->GetDeviceState( sizeof( toggleFetch[ diFetch ] ), toggleFetch[ diFetch ] );
	if( hr != DI_OK )
	{
		// We got an error or we got DI_BUFFEROVERFLOW.
		//
		// Either way, it means that continuous contact with the
		// device has been lost, either due to an external
		// interruption, or because the buffer overflowed
		// and some events were lost.
		hr = win32.g_pKeyboard->Acquire();

		// nuke the garbage
		if( !FAILED( hr ) )
		{
			hr = win32.g_pKeyboard->GetDeviceState( sizeof( toggleFetch[ diFetch ] ), toggleFetch[ diFetch ] );
		}
		// hr may be DIERR_OTHERAPPHASPRIO or other errors.  This
		// may occur when the app is minimized or in the process of
		// switching, so just try again later
	}

	if( FAILED( hr ) )
	{
		return 0;
	}

	// build faked events
	int		numChanges = 0;

	for( int i = 0 ; i < 256 ; i++ )
	{
		if( toggleFetch[0][i] != toggleFetch[1][i] )
		{
			polled_didod[ numChanges ].dwOfs = i;
			polled_didod[ numChanges ].dwData = toggleFetch[ diFetch ][i] ? 0x80 : 0;
			numChanges++;
		}
	}

	diFetch ^= 1;

	return numChanges;
}

#endif

/*
====================
Sys_PollKeyboardInputEvents
====================
*/
int Sys_ReturnKeyboardInputEvent( const int n, int& ch, bool& state )
{
	ch = polled_didod[ n ].dwOfs;
	state = ( polled_didod[ n ].dwData & 0x80 ) == 0x80;
	if( ch == K_PRINTSCREEN || ch == K_LCTRL || ch == K_LALT || ch == K_RCTRL || ch == K_RALT )
	{
		// for windows, add a keydown event for print screen here, since
		// windows doesn't send keydown events to the WndProc for this key.
		// ctrl and alt are handled here to get around windows sending ctrl and
		// alt messages when the right-alt is pressed on non-US 102 keyboards.
		Sys_QueEvent( SE_KEY, ch, state, 0, NULL, 0 );
	}
	return ch;
}


void Sys_EndKeyboardInputEvents()
{
}

//=====================================================================================


void Sys_DrainRawMouseInput()
{
	if( !win32.rawMouseActive || !win32.mouseGrabbed || win32.hWnd == NULL )
	{
		return;
	}

	// Drain queued RawInput reports directly from the kernel via GetRawInputBuffer without calling
	// PeekMessage/DispatchMessage, which can synchronously dispatch inter-thread QS_SENDMESSAGE
	// traffic and stall the main thread mid-frame.
	IN_DrainRawInputBuffer();
}

int Sys_PollMouseInputEvents( int mouseEvents[MAX_MOUSE_EVENTS][2] )
{
	if( win32.rawMouseActive )
	{
		if( !win32.mouseGrabbed )
		{
			return 0;
		}

		// Sweep any queued RawInput reports right before building usercmd
		IN_DrainRawInputBuffer();

		int numEvents = 0;

		const int64_t dx64 = s_rawMouse.deltaX.exchange( 0, std::memory_order_acq_rel );
		const int64_t dy64 = s_rawMouse.deltaY.exchange( 0, std::memory_order_acq_rel );
		const int64_t clampedX64 = ( dx64 < -32768 ) ? -32768 : ( ( dx64 > 32767 ) ? 32767 : dx64 );
		const int64_t clampedY64 = ( dy64 < -32768 ) ? -32768 : ( ( dy64 > 32767 ) ? 32767 : dy64 );
		const int dx = ( int )clampedX64;
		const int dy = ( int )clampedY64;

		if( dx != 0 && numEvents < MAX_MOUSE_EVENTS )
		{
			mouseEvents[numEvents][0] = M_DELTAX;
			mouseEvents[numEvents][1] = dx;
			numEvents++;
		}
		if( dy != 0 && numEvents < MAX_MOUSE_EVENTS )
		{
			mouseEvents[numEvents][0] = M_DELTAY;
			mouseEvents[numEvents][1] = dy;
			numEvents++;
		}
		if( dx != 0 || dy != 0 )
		{
			Sys_QueEvent( SE_MOUSE, dx, dy, 0, NULL, 0 );
		}

		// Reconcile monotonic press/release counters with physical downMask ground truth:
		// - UP->DOWN->UP within 1 frame emits DOWN this poll and UP on the next poll (never stuck firing).
		// - DOWN->UP->DOWN within 1 frame emits UP then DOWN (or re-presses on next poll if buffer full, never dropping a held button).
		// - UP->DOWN->UP->DOWN within 1 frame emits DOWN and stays cleanly held.
		const uint32_t downMask = s_rawMouse.downMask.load( std::memory_order_acquire );
		for( int b = 0; b < RAW_MOUSE_NUM_BUTTONS && numEvents < MAX_MOUSE_EVENTS; b++ )
		{
			const uint32_t presses = s_rawMouse.pressCount[b].load( std::memory_order_acquire );
			const uint32_t releases = s_rawMouse.releaseCount[b].load( std::memory_order_acquire );
			const uint32_t newPresses = presses - s_rawMouse.consumedPress[b];
			const uint32_t newReleases = releases - s_rawMouse.consumedRelease[b];
			const bool physDown = ( ( downMask & ( 1u << b ) ) != 0u );

			if( !s_rawMouse.emittedDown[b] )
			{
				if( newPresses > 0 || physDown )
				{
					mouseEvents[numEvents][0] = M_ACTION1 + b;
					mouseEvents[numEvents][1] = 1;
					numEvents++;
					Sys_QueEvent( SE_KEY, K_MOUSE1 + b, true, 0, NULL, 0 );
					s_rawMouse.emittedDown[b] = true;
					s_rawMouse.consumedPress[b] = presses;
					s_rawMouse.consumedRelease[b] = releases;
					// If !physDown (UP->DOWN->UP within one frame), the next poll sees
					// emittedDown && !physDown and emits the paired UP cleanly.
				}
				else if( newReleases > 0 )
				{
					s_rawMouse.consumedRelease[b] = releases;
				}
			}
			else
			{
				if( newReleases > 0 || !physDown )
				{
					mouseEvents[numEvents][0] = M_ACTION1 + b;
					mouseEvents[numEvents][1] = 0;
					numEvents++;
					Sys_QueEvent( SE_KEY, K_MOUSE1 + b, false, 0, NULL, 0 );
					s_rawMouse.emittedDown[b] = false;
					s_rawMouse.consumedRelease[b] = releases;

					if( newPresses > 0 || physDown )
					{
						// DOWN->UP->DOWN (or DOWN->UP->DOWN->UP) within one frame:
						// re-press immediately if room remains (next poll emits final UP if !physDown),
						// otherwise leave consumedPress unadvanced so next poll emits the pending press.
						if( numEvents < MAX_MOUSE_EVENTS )
						{
							mouseEvents[numEvents][0] = M_ACTION1 + b;
							mouseEvents[numEvents][1] = 1;
							numEvents++;
							Sys_QueEvent( SE_KEY, K_MOUSE1 + b, true, 0, NULL, 0 );
							s_rawMouse.emittedDown[b] = true;
							s_rawMouse.consumedPress[b] = presses;
						}
					}
				}
				else if( newPresses > 0 )
				{
					s_rawMouse.consumedPress[b] = presses;
				}
			}
		}

		const int rawWheel = s_rawMouse.wheelDelta.exchange( 0, std::memory_order_acq_rel ) + s_rawMouse.wheelRemainder;
		const int wheelSteps = rawWheel / WHEEL_DELTA;
		s_rawMouse.wheelRemainder = rawWheel - wheelSteps * WHEEL_DELTA;
		if( wheelSteps != 0 && numEvents < MAX_MOUSE_EVENTS )
		{
			const int clampedSteps = idMath::ClampInt( -32, 32, wheelSteps );
			mouseEvents[numEvents][0] = M_DELTAZ;
			mouseEvents[numEvents][1] = clampedSteps;
			numEvents++;

			const int key = clampedSteps < 0 ? K_MWHEELDOWN : K_MWHEELUP;
			const int iterations = abs( clampedSteps );
			for( int w = 0; w < iterations; w++ )
			{
				Sys_QueEvent( SE_KEY, key, true, 0, NULL, 0 );
				Sys_QueEvent( SE_KEY, key, false, 0, NULL, 0 );
			}
		}

		return numEvents;
	}

	DWORD				dwElements;
	HRESULT				hr;

	if( !win32.g_pMouse || !win32.mouseGrabbed )
	{
		return 0;
	}

	dwElements = DINPUT_BUFFERSIZE;
	hr = win32.g_pMouse->GetDeviceData( sizeof( DIDEVICEOBJECTDATA ), polled_didod, &dwElements, 0 );

	if( hr != DI_OK )
	{
		hr = win32.g_pMouse->Acquire();
		// clear the garbage
		if( !FAILED( hr ) )
		{
			win32.g_pMouse->GetDeviceData( sizeof( DIDEVICEOBJECTDATA ), polled_didod, &dwElements, 0 );
		}
	}

	if( FAILED( hr ) )
	{
		return 0;
	}

	if( dwElements > MAX_MOUSE_EVENTS )
	{
		dwElements = MAX_MOUSE_EVENTS;
	}

	for( DWORD i = 0; i < dwElements; i++ )
	{
		mouseEvents[i][0] = M_INVALID;
		mouseEvents[i][1] = 0;

		if( polled_didod[i].dwOfs >= DIMOFS_BUTTON0 && polled_didod[i].dwOfs <= DIMOFS_BUTTON7 )
		{
			const int mouseButton = ( polled_didod[i].dwOfs - DIMOFS_BUTTON0 );
			const bool mouseDown = ( polled_didod[i].dwData & 0x80 ) == 0x80;
			mouseEvents[i][0] = M_ACTION1 + mouseButton;
			mouseEvents[i][1] = mouseDown;
			Sys_QueEvent( SE_KEY, K_MOUSE1 + mouseButton, mouseDown, 0, NULL, 0 );
		}
		else
		{
			// RB: replaced switch enum for MinGW
			int diaction = polled_didod[i].dwOfs;

			if( diaction == DIMOFS_X )
			{
				mouseEvents[i][0] = M_DELTAX;
				mouseEvents[i][1] = polled_didod[i].dwData;
				Sys_QueEvent( SE_MOUSE, polled_didod[i].dwData, 0, 0, NULL, 0 );
			}
			else if( diaction == DIMOFS_Y )
			{
				mouseEvents[i][0] = M_DELTAY;
				mouseEvents[i][1] = polled_didod[i].dwData;
				Sys_QueEvent( SE_MOUSE, 0, polled_didod[i].dwData, 0, NULL, 0 );
			}
			else if( diaction == DIMOFS_Z )
			{
				mouseEvents[i][0] = M_DELTAZ;
				mouseEvents[i][1] = ( int )polled_didod[i].dwData / WHEEL_DELTA;
				{
					const int value = ( int )polled_didod[i].dwData / WHEEL_DELTA;
					const int key = value < 0 ? K_MWHEELDOWN : K_MWHEELUP;
					const int iterations = abs( value );
					for( int i = 0; i < iterations; i++ )
					{
						Sys_QueEvent( SE_KEY, key, true, 0, NULL, 0 );
						Sys_QueEvent( SE_KEY, key, false, 0, NULL, 0 );
					}
				}
			}
			// RB end
		}
	}

	return dwElements;
}

//=====================================================================================
//	Joystick Input Handling
//=====================================================================================

void Sys_SetRumble( int device, int low, int hi )
{
	return win32.g_Joystick.SetRumble( device, low, hi );
}

int Sys_PollJoystickInputEvents( int deviceNum )
{
	return win32.g_Joystick.PollInputEvents( deviceNum );
}


int Sys_ReturnJoystickInputEvent( const int n, int& action, int& value )
{
	return win32.g_Joystick.ReturnInputEvent( n, action, value );
}


void Sys_EndJoystickInputEvents()
{
}


/*
========================
JoystickSamplingThread
========================
*/
static int	threadTimeDeltas[256];
static int	threadPacket[256];
static int	threadCount;
void JoystickSamplingThread( void* data )
{
	static int prevTime = 0;
	static uint64 nextCheck[MAX_JOYSTICKS] = { 0 };
	const uint64 waitTime = 5000000; // poll every 5 seconds to see if a controller was connected
	while( 1 )
	{
		// hopefully we see close to 4000 usec each loop
		int	now = Sys_Microseconds();
		int	delta;
		if( prevTime == 0 )
		{
			delta = 4000;
		}
		else
		{
			delta = now - prevTime;
		}
		prevTime = now;
		threadTimeDeltas[threadCount & 255] = delta;
		threadCount++;

		{
			XINPUT_STATE	joyData[MAX_JOYSTICKS];
			bool			validData[MAX_JOYSTICKS];
			for( int i = 0 ; i < MAX_JOYSTICKS ; i++ )
			{
				if( now >= nextCheck[i] )
				{
					// XInputGetState might block... for a _really_ long time..
					validData[i] = XInputGetState( i, &joyData[i] ) == ERROR_SUCCESS;

					// allow an immediate data poll if the input device is connected else
					// wait for some time to see if another device was reconnected.
					// Checking input state infrequently for newly connected devices prevents
					// severe slowdowns on PC, especially on WinXP64.
					if( validData[i] )
					{
						nextCheck[i] = 0;
					}
					else
					{
						nextCheck[i] = now + waitTime;
					}
				}
			}

			// do this short amount of processing inside a critical section
			idScopedCriticalSection cs( win32.g_Joystick.mutexXis );

			for( int i = 0 ; i < MAX_JOYSTICKS ; i++ )
			{
				controllerState_t* cs = &win32.g_Joystick.controllers[i];

				if( !validData[i] )
				{
					cs->valid = false;
					continue;
				}
				cs->valid = true;

				XINPUT_STATE& current = joyData[i];

				cs->current = current;

				// Switch from using cs->current to current to reduce chance of Load-Hit-Store on consoles

				threadPacket[threadCount & 255] = current.dwPacketNumber;
#if 0
				if( xis.dwPacketNumber == oldXis[ inputDeviceNum ].dwPacketNumber )
				{
					return numEvents;
				}
#endif
				cs->buttonBits |= current.Gamepad.wButtons;
			}
		}

		// we want this to be processed at least 250 times a second
		WaitForSingleObject( win32.g_Joystick.timer, INFINITE );
	}
}


/*
========================
idJoystickWin32::idJoystickWin32
========================
*/
idJoystickWin32::idJoystickWin32()
{
	numEvents = 0;
	memset( &events, 0, sizeof( events ) );
	memset( &controllers, 0, sizeof( controllers ) );
	memset( buttonStates, 0, sizeof( buttonStates ) );
	memset( joyAxis, 0, sizeof( joyAxis ) );
}

/*
========================
idJoystickWin32::Init
========================
*/
bool idJoystickWin32::Init()
{
	idJoystick::Init();

	// setup the timer that the high frequency thread will wait on
	// to fire every 4 msec
	timer = CreateWaitableTimer( NULL, FALSE, "JoypadTimer" );
	LARGE_INTEGER dueTime;
	dueTime.QuadPart = -1;
	if( !SetWaitableTimer( timer, &dueTime, 4, NULL, NULL, FALSE ) )
	{
		idLib::FatalError( "SetWaitableTimer for joystick failed" );
	}

	// spawn the high frequency joystick reading thread
	Sys_CreateThread( ( xthread_t )JoystickSamplingThread, NULL, THREAD_HIGHEST, "Joystick", CORE_1A );

	return false;
}

/*
========================
idJoystickWin32::SetRumble
========================
*/
void idJoystickWin32::SetRumble( int inputDeviceNum, int rumbleLow, int rumbleHigh )
{
	if( inputDeviceNum < 0 || inputDeviceNum >= MAX_JOYSTICKS )
	{
		return;
	}
	if( !controllers[inputDeviceNum].valid )
	{
		return;
	}
	XINPUT_VIBRATION vibration;
	vibration.wLeftMotorSpeed = idMath::ClampInt( 0, 65535, rumbleLow );
	vibration.wRightMotorSpeed = idMath::ClampInt( 0, 65535, rumbleHigh );
	DWORD err = XInputSetState( inputDeviceNum, &vibration );
	if( err != ERROR_SUCCESS )
	{
		idLib::Warning( "XInputSetState error: 0x%x", err );
	}
}

/*
========================
idJoystickWin32::PostInputEvent
========================
*/
void idJoystickWin32::PostInputEvent( int inputDeviceNum, int event, int value, int range )
{
	// These events are used for GUI button presses
	if( ( event >= J_ACTION1 ) && ( event <= J_ACTION_MAX ) )
	{
		PushButton( inputDeviceNum, K_JOY1 + ( event - J_ACTION1 ), value != 0 );
	}
	else if( event == J_AXIS_LEFT_X )
	{
		PushButton( inputDeviceNum, K_JOY_STICK1_LEFT, ( value < -range ) );
		PushButton( inputDeviceNum, K_JOY_STICK1_RIGHT, ( value > range ) );
	}
	else if( event == J_AXIS_LEFT_Y )
	{
		PushButton( inputDeviceNum, K_JOY_STICK1_UP, ( value < -range ) );
		PushButton( inputDeviceNum, K_JOY_STICK1_DOWN, ( value > range ) );
	}
	else if( event == J_AXIS_RIGHT_X )
	{
		PushButton( inputDeviceNum, K_JOY_STICK2_LEFT, ( value < -range ) );
		PushButton( inputDeviceNum, K_JOY_STICK2_RIGHT, ( value > range ) );
	}
	else if( event == J_AXIS_RIGHT_Y )
	{
		PushButton( inputDeviceNum, K_JOY_STICK2_UP, ( value < -range ) );
		PushButton( inputDeviceNum, K_JOY_STICK2_DOWN, ( value > range ) );
	}
	else if( ( event >= J_DPAD_UP ) && ( event <= J_DPAD_RIGHT ) )
	{
		PushButton( inputDeviceNum, K_JOY_DPAD_UP + ( event - J_DPAD_UP ), value != 0 );
	}
	else if( event == J_AXIS_LEFT_TRIG )
	{
		PushButton( inputDeviceNum, K_JOY_TRIGGER1, ( value > range ) );
	}
	else if( event == J_AXIS_RIGHT_TRIG )
	{
		PushButton( inputDeviceNum, K_JOY_TRIGGER2, ( value > range ) );
	}
	if( event >= J_AXIS_MIN && event <= J_AXIS_MAX )
	{
		int axis = event - J_AXIS_MIN;
		int percent = ( value * 16 ) / range;
		if( joyAxis[inputDeviceNum][axis] != percent )
		{
			joyAxis[inputDeviceNum][axis] = percent;
			Sys_QueEvent( SE_JOYSTICK, axis, percent, 0, NULL, inputDeviceNum );
		}
	}

	// These events are used for actual game input
	events[numEvents].event = event;
	events[numEvents].value = value;
	numEvents++;
}

/*
========================
idJoystickWin32::PollInputEvents
========================
*/
int idJoystickWin32::PollInputEvents( int inputDeviceNum )
{
	numEvents = 0;

	if( !win32.activeApp )
	{
		return numEvents;
	}

	assert( inputDeviceNum < 4 );

//	if ( inputDeviceNum > in_joystick.GetInteger() ) {
//		return numEvents;
//	}

	controllerState_t* cs = &controllers[ inputDeviceNum ];

	// grab the current packet under a critical section
	XINPUT_STATE xis;
	XINPUT_STATE old;
	int		orBits;
	{
		idScopedCriticalSection crit( mutexXis );
		xis = cs->current;
		old = cs->previous;
		cs->previous = xis;
		// fetch or'd button bits
		orBits = cs->buttonBits;
		cs->buttonBits = 0;
	}
#if 0
	if( XInputGetState( inputDeviceNum, &xis ) != ERROR_SUCCESS )
	{
		return numEvents;
	}
#endif
	for( int i = 0 ; i < 32 ; i++ )
	{
		int	bit = 1 << i;

		if( ( ( xis.Gamepad.wButtons | old.Gamepad.wButtons ) & bit ) == 0
				&& ( orBits & bit ) )
		{
			idLib::Printf( "Dropped button press on bit %i\n", i );
		}
	}

	if( session->IsSystemUIShowing() )
	{
		// memset xis so the current input does not get latched if the UI is showing
		memset( &xis, 0, sizeof( XINPUT_STATE ) );
	}

	int joyRemap[16] =
	{
		J_DPAD_UP,		J_DPAD_DOWN,	// Up, Down
		J_DPAD_LEFT,	J_DPAD_RIGHT,	// Left, Right
		J_ACTION9,		J_ACTION10,		// Start, Back
		J_ACTION7,		J_ACTION8,		// Left Stick Down, Right Stick Down
		J_ACTION5,		J_ACTION6,		// Black, White (Left Shoulder, Right Shoulder)
		0,				0,				// Unused
		J_ACTION1,		J_ACTION2,		// A, B
		J_ACTION3,		J_ACTION4,		// X, Y
	};

	// Check the digital buttons
	for( int i = 0; i < 16; i++ )
	{
		int mask = ( 1 << i );
		if( ( xis.Gamepad.wButtons & mask ) != ( old.Gamepad.wButtons & mask ) )
		{
			PostInputEvent( inputDeviceNum, joyRemap[i], ( xis.Gamepad.wButtons & mask ) > 0 );
		}
	}

	// Check the triggers
	if( xis.Gamepad.bLeftTrigger != old.Gamepad.bLeftTrigger )
	{
		PostInputEvent( inputDeviceNum, J_AXIS_LEFT_TRIG, xis.Gamepad.bLeftTrigger * 128 );
	}
	if( xis.Gamepad.bRightTrigger != old.Gamepad.bRightTrigger )
	{
		PostInputEvent( inputDeviceNum, J_AXIS_RIGHT_TRIG, xis.Gamepad.bRightTrigger * 128 );
	}

	if( xis.Gamepad.sThumbLX != old.Gamepad.sThumbLX )
	{
		PostInputEvent( inputDeviceNum, J_AXIS_LEFT_X, xis.Gamepad.sThumbLX );
	}
	if( xis.Gamepad.sThumbLY != old.Gamepad.sThumbLY )
	{
		PostInputEvent( inputDeviceNum, J_AXIS_LEFT_Y, -xis.Gamepad.sThumbLY );
	}
	if( xis.Gamepad.sThumbRX != old.Gamepad.sThumbRX )
	{
		PostInputEvent( inputDeviceNum, J_AXIS_RIGHT_X, xis.Gamepad.sThumbRX );
	}
	if( xis.Gamepad.sThumbRY != old.Gamepad.sThumbRY )
	{
		PostInputEvent( inputDeviceNum, J_AXIS_RIGHT_Y, -xis.Gamepad.sThumbRY );
	}

	return numEvents;
}


/*
========================
idJoystickWin32::ReturnInputEvent
========================
*/
int idJoystickWin32::ReturnInputEvent( const int n, int& action, int& value )
{
	if( ( n < 0 ) || ( n >= MAX_JOY_EVENT ) )
	{
		return 0;
	}

	action = events[ n ].event;
	value = events[ n ].value;

	return 1;
}

/*
========================
idJoystickWin32::PushButton
========================
*/
void idJoystickWin32::PushButton( int inputDeviceNum, int key, bool value )
{
	// So we don't keep sending the same SE_KEY message over and over again
	if( buttonStates[inputDeviceNum][key] != value )
	{
		buttonStates[inputDeviceNum][key] = value;
		Sys_QueEvent( SE_KEY, key, value, 0, NULL, inputDeviceNum );
	}
}
