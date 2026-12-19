/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013 Robert Beckebans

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

#ifndef __MX_SOUNDHARDWARE_LOCAL_H__
#define __MX_SOUNDHARDWARE_LOCAL_H__

#if defined( USE_SOUND_MIXER )

//puncho - R2c r4 (DR-526): a thread clock for the take on Windows on x86 (QueryThreadCycleTime counts the thread's
// cycles of the time-stamp counter); elsewhere none, and the room line prints no thread time
#if defined( _WIN32 ) && defined( _MSC_VER ) && ( defined( _M_X64 ) || defined( _M_IX86 ) )
	#define MIXER_THREAD_CLOCK
#endif

//puncho - R2c r6 (DR-529): a pool arena owns its pages. A Windows lock is per page and not counted, so an arena that
// shared a page with another block lost that page's lock at the other's unlock, and the load's trim paged it out.
// Each block is over-allocated with Mem_Alloc16 by a page, its arena aligned to a page inside it, and only the arena's
// range rounded up to whole pages is locked and unlocked: no other allocation holds a byte on those pages. The engine
// gives no page size (no call in sys_public.h or idLib), so 4,096: the page of Windows on x86, x64 and ARM64, the one
// system where the lock acts (posix's Sys_LockMemory is a stub).
inline constexpr size_t ROOM_PAGE_BYTES = 4096;
inline size_t Mixer_RoomPages( size_t bytes )	// an arena's locked range: its bytes rounded up to whole pages
{
	return ( bytes + ROOM_PAGE_BYTES - 1 ) & ~( ROOM_PAGE_BYTES - 1 );
}
inline size_t Mixer_RoomBacking( size_t bytes )	// the block Mem_Alloc16 makes for an arena: its pages and one more
{
	return Mixer_RoomPages( bytes ) + ROOM_PAGE_BYTES;
}
inline void* Mixer_RoomArena( void* block )	// the block's first page boundary, under a page into it; NULL: NULL
{
	return ( void* )( ( ( uintptr_t )block + ROOM_PAGE_BYTES - 1 ) & ~( uintptr_t )( ROOM_PAGE_BYTES - 1 ) );
}

extern idCVar s_meterTopTime;
extern idCVar s_showMixer;
extern idCVar s_volume_dB;
extern idCVar s_roomHeadphones;

bool Mixer_ZoneFailed( const int zone, const int numZones, const unsigned char* bits );
bool Mixer_ZoneSilentDone( const idSoundReverbMix& pool, const unsigned int mapSerial, const int zone, const int numZones );
void Mixer_CapturePublication( sndRoomCapPub_t& pub, const sndMixFrame_t& frame, const idSoundReverbMix& pool, const sndMixRoom_t* rooms,
							   const sndMixStatus_t& status, const mixerRoomMerge_t& m, const unsigned char* bits, const int numZones );
unsigned int Mixer_RingMedian( const unsigned int ring[64], unsigned int count, unsigned int& largest );

#endif // USE_SOUND_MIXER

#endif // __MX_SOUNDHARDWARE_LOCAL_H__
