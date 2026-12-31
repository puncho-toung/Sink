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

===========================================================================
*/

#ifndef __DESTRUCTIBLE_LOCAL_H__
#define __DESTRUCTIBLE_LOCAL_H__

#include <cmath>
#include "Game_local.h"
#include "Destructible.h"

inline constexpr int		DESTRUCT_SHARD_SOLID_MS		= 2000;
inline constexpr int		DESTRUCT_SHARD_LIFETIME_MS	= 5000;
inline constexpr float		DESTRUCT_MAX_LIN_SPEED		= 600.0f;
inline constexpr float		DESTRUCT_MAX_ANG_SPEED		= 20.0f;
inline constexpr const char* DESTRUCT_SNAPSHOT_MODEL	= "_Destruct_Snapshot_";

static ID_INLINE void Destruct_ClampBoxHalfExtents( const idBounds& inBounds, idBounds& outBounds )
{
	if( inBounds.IsCleared() )
	{
		outBounds[0].Set( -1.0f, -1.0f, -1.0f );
		outBounds[1].Set( 1.0f, 1.0f, 1.0f );
		return;
	}
	outBounds = inBounds;
	const idVec3 center = outBounds.GetCenter();
	for( int axis = 0; axis < 3; ++axis )
	{
		const float half = 0.5f * ( outBounds[1][axis] - outBounds[0][axis] );
		if( half < 0.125f )
		{
			outBounds[0][axis] = center[axis] - 0.125f;
			outBounds[1][axis] = center[axis] + 0.125f;
		}
	}
}

static ID_INLINE void Destruct_ClampVelocities( idVec3& linVel, idVec3& angVel )
{
	const float linSpeed = linVel.Length();
	if( !std::isfinite( linSpeed ) )
	{
		linVel.Zero();
	}
	else if( linSpeed > DESTRUCT_MAX_LIN_SPEED )
	{
		linVel *= ( DESTRUCT_MAX_LIN_SPEED / linSpeed );
	}

	const float angSpeed = angVel.Length();
	if( !std::isfinite( angSpeed ) )
	{
		angVel.Zero();
	}
	else if( angSpeed > DESTRUCT_MAX_ANG_SPEED )
	{
		angVel *= ( DESTRUCT_MAX_ANG_SPEED / angSpeed );
	}
}

static ID_INLINE void Destruct_WriteU16( idSaveGame* savefile, uint16_t val )
{
	savefile->WriteShort( static_cast<short>( val ) );
}

static ID_INLINE void Destruct_ReadU16( idRestoreGame* savefile, uint16_t& out )
{
	short tmp = 0;
	savefile->ReadShort( tmp );
	out = static_cast<uint16_t>( tmp );
}

static ID_INLINE void Destruct_WriteU32( idSaveGame* savefile, uint32_t val )
{
	savefile->WriteInt( static_cast<int>( val ) );
}

static ID_INLINE void Destruct_ReadU32( idRestoreGame* savefile, uint32_t& out )
{
	int tmp = 0;
	savefile->ReadInt( tmp );
	out = static_cast<uint32_t>( tmp );
}

static ID_INLINE void Destruct_WriteUint64( idSaveGame* savefile, uint64_t val )
{
	Destruct_WriteU32( savefile, static_cast<uint32_t>( val & 0xFFFFFFFFull ) );
	Destruct_WriteU32( savefile, static_cast<uint32_t>( ( val >> 32 ) & 0xFFFFFFFFull ) );
}

static ID_INLINE void Destruct_ReadUint64( idRestoreGame* savefile, uint64_t& out )
{
	uint32_t lo = 0, hi = 0;
	Destruct_ReadU32( savefile, lo );
	Destruct_ReadU32( savefile, hi );
	out = ( static_cast<uint64_t>( hi ) << 32 ) | static_cast<uint64_t>( lo );
}

static ID_INLINE void Destruct_WritePlaneSafe( idSaveGame* savefile, const idPlane& pl )
{
	savefile->WriteVec4( pl.ToVec4() );
}

static ID_INLINE void Destruct_ReadPlaneSafe( idRestoreGame* savefile, idPlane& pl )
{
	idVec4 v;
	savefile->ReadVec4( v );
	pl.ToVec4() = v;
}

#endif /* !__DESTRUCTIBLE_LOCAL_H__ */
