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

#ifndef __AASFILE_VIS_H__
#define __AASFILE_VIS_H__

/*
===============================================================================

	Phase 2C K5 (plans/map-graph/phase2c/stages/2C-7/aasvis/00-SPEC.md): the AAS visualizer's input from an AAS
	file in memory. One fill for the map compiler's overlay ( tools/compilers/aas/AASBuild_vis.cpp ) and the game's
	view ( d3xp/ai/AAS_vis.cpp ), so both hand the core ( AasVis.h, planner A's, vendored byte for byte ) the same
	numbers from the same file.

===============================================================================
*/

#include "AasVis.h"	// planner A's core, vendored byte for byte ( after precompiled.h and AASFile.h: no name in it is an engine or Windows macro )

class idAASFile;
class idMapFile;

//puncho start - Phase 2C H3: the compiler's cut sources ( rbdmap only, tools/compilers/aas/AASBuild_vis.cpp ). An area's
// face slots are its face list in order; Optimize keeps every area's list and each floor and ladder face's edge order, so
// what was taken before it still holds after it.
typedef struct aasVisCuts_s
{
	std::vector<aasvis::Prim>	prims;
	std::vector<aasvis::Cut>	cuts;
	std::vector<int32_t>		areaSlot;		// per area: its first face slot ( where its face list began before Optimize )
	std::vector<uint32_t>		slotFirst;		// per face slot: its first edge source in edgeCut; UINT32_MAX = none ( no floor or ladder )
	std::vector<uint32_t>		edgeCut;		// each floor or ladder face's edge sources, in the face's edge order: into cuts
} aasVisCuts_t;
//puncho end

typedef struct aasVisFill_s
{
	const idMapFile* 		mapFile;		// the seeds come from its entities; NULL = none
	bool					refused;		// the compiler refused the file (idAASReach::Build): state refused
	bool					boxes;			// the compiler's file before Optimize wrote it: the bounds of the areas without floor
	bool					fileFloats;		// the compiler's file: vertices and reachability points as the written text gives them back
	bool					liveFlags;		// the game: every area's travel flags as they are now ( doors and obstacles: TFL_INVALID )
	bool					listFly;		// the game, a mask with TFL_FLY: the fly reaches listed too ( the core takes them as edges ), not only counted
	unsigned int			reachCap;		// the cap the compiler held the file against ( aas_fault 8: 256 )
	unsigned int			airTrigger;		// aas_airSplitTrigger of the compile; 0 = unknown
	unsigned int			cacheKB;		// aas_routingCacheKB
	const aasVisCuts_t*		cuts;			//puncho - Phase 2C H3: the compiler's cut sources; NULL = none ( the game )
} aasVisFill_t;

void	AASVis_InitFill( aasVisFill_t& how );
// the map name an overlay and a dump carry: maps/k5/foo.map or maps/k5/foo.aas48 -> k5/foo
idStr	AASVis_MapName( const char* fileName );
// fills data from the file: areas, floors, every non-fly reachability ( listFly: every one ), adjacency, split groups, clusters and the seeds
void	AASVis_FillData( idAASFile* file, const char* mapName, const char* type, unsigned int crc, const aasVisFill_t& how, aasvis::Data& data );

#endif /* !__AASFILE_VIS_H__ */
