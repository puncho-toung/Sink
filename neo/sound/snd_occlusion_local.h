/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2016 Robert Beckebans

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

#ifndef __SND_OCCLUSION_LOCAL_H__
#define __SND_OCCLUSION_LOCAL_H__

// Sound-occlusion private shared declarations for:
//   snd_occlusion.cpp, snd_occlusion_walls.cpp, snd_occlusion_routes.cpp, snd_occlusion_ways.cpp.
// Never include this header from snd_occlusion.h or snd_local.h.

//puncho - SA3-E (R-SA3-25, DR-193): natural alignment, indexed by the emitter's current index
struct sndOccLogSlot_t
{
	const idSoundEmitterLocal*	owner;
	sndOccLogVoice_t				record;
	uint32							frame;
	uint32							pad;
};
compile_time_assert( sizeof( sndOccLogSlot_t ) == 32 );

inline constexpr int	SND_OCC_MAX_HOPS = 10;			// today's MAX_PORTAL_TRACE_DEPTH (snd_world.cpp): a label of 10 hops has no child
inline constexpr int	SND_OCC_SHUT_BITS = PS_BLOCK_VIEW | PS_BLOCK_AIR;	// today's shut test; PS_BLOCK_LOCATION alone is open
inline constexpr float	SND_OCC_MIN_SEGMENT = 1.0f;		// DR-183, units: a shorter segment has no direction of its own
inline constexpr int	SND_OCC_BEND_ROWS = 6;

extern const float		sndOccBendDeg[ SND_OCC_BEND_ROWS ];
extern const float		sndOccBendDb[ SND_OCC_BEND_ROWS ][ 3 ];

extern idCVar			s_occlusionMaxLossDb;
extern idCVar			s_occlusionEdge;

#if defined( USE_SOUND_MIXER )

#include "snd_roomroute.h"

//puncho start - PB2b (AXPB2AP-1): ResolveZoneRoute's last resolution, on a map whose zones split (several rooms a
// group, each resolving its group's route). The core's input is the group's candidates (CollectZone of the snapshot,
// itself fixed by the flood's stamp and requested range and the snapshot's label count), the range, the listener, the
// aperture and the held state (heldDir only when hasHeld). The next room of the same flood and group reuses the
// candidates the scratch still holds; with the same other inputs, bit for bit, it reuses the output too. Rooms of one
// group follow each other in the preparation's and the shadow pass's order (a group's extra rooms are consecutive ids)
//puncho - PB4 (AXPB2BP-1's remainder): the range left the key. The core reads it once, as the test dist < range on each
// candidate (snd_roomroute.cpp, SndRoute_Resolve step 1), so two ranges that pass the same candidates give the same output
// bit for bit: a resolution is kept with the interval ( rangeLow, rangeHigh ] in which its candidates' test does not change
// (the largest candidate dist below its range, the least at or above it), and a range inside it reuses the output. A
// larger range that admits no further exit is a hit; one that admits one is not (PB3's "not bit-identical" stands for it)
struct sndRouteMemoKey_t
{
	float			listener[3];
	float			aperture;
	float			heldDir[3];		// 0 without hasHeld: the core reads it only with
	int				hasHeld;
};
struct sndRouteMemo_t
{
	int				group;			// the group whose candidates routeCandidates holds; -1 none
	uint32			stamp;			// the flood's
	float			requested;
	int				labels;			// snapshotLabels
	int				numCandidates;
	int				hasOut;			// key, out and result are one resolution's
	sndRouteMemoKey_t key;
	float			rangeLow;		//puncho - PB4: the ranges in ( rangeLow, rangeHigh ] give this output
	float			rangeHigh;
	int				result;
	sndRouteOut_t	out;
};
//puncho end

inline constexpr float	SND_WALL_NEAR = 16.0f;
inline constexpr float	SND_LEG_MOVE = 2.0f;		// D2: a first leg starts this far from its portal toward the sound, off the jamb
inline constexpr int	SND_LEG_FULL = 0;			// WallLeg: the centre ray and, when it counts a hit, the three side rays
inline constexpr int	SND_LEG_CENTRE = 1;			// the centre ray alone
inline constexpr int	SND_LEG_EDGE = 2;			//puncho - NPD: (D2) centre ray + stateless Maekawa edge probes
inline constexpr int	SND_LEG_NONE = -1;			// RouteLeg: never traced (no carry held)
inline constexpr int	SND_LEG_CLEAR = 0;			// held, nothing fitted (no loss)
inline constexpr int	SND_LEG_LOSS = 1;			// held, mean written

extern idCVar			s_occlusionRouteWallTraces;
extern idCVar			s_occlusionWays;
extern idCVar			s_occlusionStraightTraces;

// DR-772 (2): a charged leg adds per band only what it exceeds the route's bend at the leg's own portal by (the jamb that
// turns the route is the wall the ray meets); the high band takes the mid's mean, as the log's
ID_INLINE void SndLeg_Add( const float mean[2], const float bend[3], float loss[3] )
{
	const float leg[3] = { mean[0], mean[1], mean[1] };
	for( int b = 0; b < 3; b++ )
	{
		loss[b] += Max( 0.0f, leg[b] - bend[b] );
	}
}

#endif // USE_SOUND_MIXER

#endif // __SND_OCCLUSION_LOCAL_H__
