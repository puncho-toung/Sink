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

#ifndef __MAPTERRAIN_H__
#define __MAPTERRAIN_H__

/*
===============================================================================

	Phase 2C stage 2C-2 (plan rev R, WP2.3; contracts TC5, TC7, TC9, TC10): the terrain fold seam.

	A func_terrain entity carries one 1024 x 1024 tile of terrain as in-map rows (TC5); it has no primitives and the game
	never spawns it (func.def: dmapOnly). A compiler that calls idMapFile::SetFoldTerrain( true ) before Parse gets, at the
	end of Parse, one structural worldspawn brush per (column, triangle, span) of every tile, appended after every authored
	and func_group primitive: the shared exact core's fold (neo/idlib/exact/ExactTerrain.h, FoldTile per tile on worker
	threads, committed in ascending (origin Y, origin X)), each side built by idMapBrushSide::SetValve220, the helper the
	Valve 220 parser calls, so the brushes equal ParseValve220( WriteBrushText ) bit for bit. The game never folds; its
	collision fallback reparses with the fold (CollisionModel_load.cpp). A map without a func_terrain is untouched.

	Everything the fold reads from the map comes from the map: the rows and worldspawn's terrain_xsplit (0 by default).
	The geometry CRC of a func_terrain is RowsCrc of its rows; a map with terrain XORs FoldIdentityCrc once more, so a
	change of TERRAIN_FOLD_VERSION or terrain_xsplit re-keys the .cm and .aas caches (2C README section 3).

===============================================================================
*/

namespace exact
{
namespace terrain
{
struct Tile;
}
}

class idMapFile;
class idMapEntity;
struct idMapTerrainData;

// TC4 I7 as amended by CR5.2: the full material name ("textures/" included); true when the material may be terrain: caulk's
// contents exactly, neither twoSided nor backSided, opaque. NULL: every material passes (a caller without decls).
typedef bool ( *terrainMaterialTest_t )( const char* material );

struct terrainFoldSettings_t
{
	terrainMaterialTest_t	materialTest;
	bool					selfTest;		// dmap_terrainSelfTest: each tile's brushes against ParseValve220( WriteBrushText )
	int						numWorkers;		// 0: the logical cores, at most 16; 1: the calling thread only
};

// TC7's provenance of one generated worldspawn primitive (piece widened to 16 bits by rev R; tileEntity is the
// func_terrain's entity number, an int rather than TC7's int16 because a map may hold more than 32,767 entities)
struct terrainProvenance_t
{
	uint32				tileId;
	uint32				spanId;
	uint32				generation;
	uint16				column;
	uint8				tri;
	uint16				piece;
	int					tileEntity;
};

static const int TERRAIN_SIDE_BURIED = 1;	// GetSideRole flags: the side is wholly covered (MAT_CAULK, common/caulk)

class idMapTerrain
{
public:
	static const char* const	CLASSNAME;				// "func_terrain"
	static const unsigned int	LOG_VERSION = 2;		// .terrainlog (TC10 as amended by rev R)
	static const unsigned int	COMPILER_VERSION = 1;	// the engine side's part of the .terrainlog cache key

	static bool					IsTerrainEntity( const idMapEntity* mapEnt );
	// TC5's RowsCrc over the entity's keys in their order; 0 for an entity that is not a func_terrain
	static unsigned int			RowsCrc( const idMapEntity* mapEnt );
	// worldspawn's terrain_xsplit, 0 when absent (TC7: the fold parameters come from the map, never from a cvar)
	static int					XSplit( const idMapFile* mapFile );
	// TERRAIN_FOLD_VERSION and terrain_xsplit as one CRC, XORed once into the geometry CRC of a map with terrain
	static unsigned int			FoldIdentityCrc( int xsplit );

	idMapTerrain();
	~idMapTerrain();

	// decodes, validates and folds every func_terrain of the map (TC7 steps 1-3 and 6-8) and appends the brushes to its
	// worldspawn. False when the terrain is refused: nothing was appended and the findings say why (TC11)
	bool						Fold( idMapFile* mapFile, const terrainFoldSettings_t& settings );

	bool						IsRefused() const;
	int							GetNumFindings() const;			// every finding, including ones not kept
	const char*					GetFinding( int i ) const;		// "terrain <tile> <code> span <id> sample <id> ..."
	void						PrintFindings( bool asWarnings ) const;

	int							GetNumTiles() const;			// in entity order
	const exact::terrain::Tile* GetTile( int i ) const;			// valid for the idMapFile's lifetime
	int							GetTileEntity( int i ) const;
	int							GetFirstPrimitive() const;		// worldspawn primitive number of the first generated brush, -1 if none
	int							GetNumPrimitives() const;
	const terrainProvenance_t*	GetProvenance( int worldPrimitive ) const;	// NULL for a primitive the fold did not make
	bool						GetSideRole( int worldPrimitive, int side, int& role, int& flags ) const;	// TC7 role, TERRAIN_SIDE_*

	// the fold's line for a compiler's log: "fold tiles %u brushes %u sides %u planes %u ms %u workers %u scratchPeak %u"
	idStr						GetFoldLine() const;
	// <mapName>.terrainlog (TC10 v2), written to the save path; mapCrc is the map's geometry CRC
	bool						WriteLog( const char* mapName, unsigned int mapCrc ) const;

private:
	idMapTerrainData*			data;

	idMapTerrain( const idMapTerrain& ) = delete;
	idMapTerrain& 				operator=( const idMapTerrain& ) = delete;
};

#endif /* !__MAPTERRAIN_H__ */
