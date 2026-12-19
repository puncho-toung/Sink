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

#ifndef __ACOUSTIC_ROOMS_LOCAL_H__
#define __ACOUSTIC_ROOMS_LOCAL_H__

#if !defined( DMAP ) && defined( USE_STEAMAUDIO_BAKE )

inline constexpr int	ROOM_LINK_SEGMENTS		= 5;
//puncho - PB1r1 (AXPB1M-1): links and adjacency are counted in int64 and refused past this; the stamps restart at the top
inline constexpr int64	ROOM_MAX_COUNT			= 0x7fffffff / 2;
inline constexpr int	ROOM_QUERY_MAX			= 0x7fffffff;
inline constexpr double	ROOM_GRID_MARGIN		= 1.0;		// units past the clearance round the linked probes (AXPB1P-1)
inline constexpr int	ROOM_OPENING_RAYS		= 16;

struct roomCell_t
{
	int32		cell[3];
	int32		probe;
};

inline int Room_CompareCell( const int32* x, const int32* y )
{
	for( int k = 2; k >= 0; k-- )
	{
		if( x[k] != y[k] )
		{
			return ( x[k] < y[k] ) ? -1 : 1;
		}
	}
	return 0;
}

class idSortRoomCell : public idSort_Quick< roomCell_t, idSortRoomCell >
{
public:
	int Compare( const roomCell_t& x, const roomCell_t& y ) const
	{
		const int cells = Room_CompareCell( x.cell, y.cell );
		if( cells != 0 )
		{
			return cells;
		}
		return ( x.probe < y.probe ) ? -1 : ( ( x.probe > y.probe ) ? 1 : 0 );
	}
};

inline int Room_Find( int* parent, int probe )
{
	while( parent[probe] != probe )
	{
		parent[probe] = parent[parent[probe]];
		probe = parent[probe];
	}
	return probe;
}

bool	Room_LinkBundle( const double a[3], const double b[3], double clearance, double u[3], double v[3] );
int		Room_TraceLink( roomGrid_t& grid, const sndMeshProbe_t& from, const sndMeshProbe_t& to, double clearance );
int		Room_LowerBound( const roomCell_t* sorted, int num, const int32 cell[3] );
void	Room_Openings( const acousticRoomsInput_t& in, const sndRoomLimits_t& limits, const int* zone, acousticRooms_t& out );
void	Room_OpeningsAll( const acousticRoomsInput_t& in, const sndRoomLimits_t& limits, const int* zone, acousticRooms_t& out );

#endif // !DMAP && USE_STEAMAUDIO_BAKE

#endif // __ACOUSTIC_ROOMS_LOCAL_H__
