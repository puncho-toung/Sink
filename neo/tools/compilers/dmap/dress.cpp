/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Phillip Melnichenko

This file is part of the Doom 3 GPL Source Code (?Doom 3 Source Code?).

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "dress.h"

/*

  The contract every dress pass keeps:

  A pass walks the areas of the world and collects the tris it generates into a
  local list; it inserts them (AddMapTriToAreas, or whole groups prepended to an
  area's list, as the chunk pass does) only after the walk is done.
  AddMapTriToAreas ends in AddTriListToArea, which merges into a matching
  optimizeGroup_t or prepends a new one to the area's group list, so inserting
  while the pass still iterates that list would make it visit its own output.

  Randomness comes from idRandom seeded with DressSeed, never from the order of
  a list.

  A pass that inserts whole groups made from scratch (memset) sets
  optimizeGroup_t::notBrushSides when its tris are not brush sides, or the smoothing
  pass takes them as brush faces; a group copied from another (the chunk pass, light
  carving) keeps its source's flag.

*/

// the dmap_* material keywords some dress pass reads, NULL terminated: dmap_smoothAngle
// (dress_smooth.cpp) and dmap_colorGen (dress_color.cpp). The scatter pass will add
// dmap_surfaceModel and dmap_foliage, the tessellation pass dmap_tessSize
static const char* const dressKeywords[] = { "dmap_smoothAngle", "dmap_colorGen", NULL };

// the classes of map-only (dmapOnly) entities some dress pass bakes, NULL terminated. The
// passes match the classname exactly: a def that inherits one of them is not baked
static const char* const dressEntityClasses[] = { FUNC_DECAL_CLASSNAME, FUNC_VERTEXCOLOR_CLASSNAME, "func_emissive", NULL };

// the classes of map-only entities that no dress pass bakes because another reader takes their keys
// straight from the .map: the map graph's landmarks, carry volumes and landings (the game, at map
// load) and the light-grid hints (bakeLightGrids). NULL terminated. bakeLightGrids matches its
// classname exactly; the game reads the map graph's three by their entityDef's mapOnlyKind
// (idMapLandmarks::MapOnlyKind), so DressCheckMapOnlyEntities also takes any class whose def names
// one of those kinds, a class that inherits one of the three among them
// Phase 2C 2C-2: func_terrain's rows are read at the parse (idMapTerrain), not by a dress pass
// Phase 2C H12: the AAS compiler reads func_aas_solid's brushes (AASBuild.cpp, AddBrushesForMapFile) and, matched by the
// prefix "aas_seed" below, the flood seeds aas_seed and aas_seed_<type> (CheckForEntities)
// WP-SL2: func_sharechunk and info_shareplace are read at parse by idMapFile
static const char* const mapReadEntityClasses[] = { "info_landmark", "trigger_transition", "info_landing", "info_lightgrid_hint", "func_terrain", "func_aas_solid", "func_sharechunk", "info_shareplace", NULL };

// the mapOnlyKind values the game reads (idMapLandmarks::MapOnlyKind), NULL terminated
static const char* const mapReadKinds[] = { "landmark", "volume", "landing", NULL };

/*
====================
DressCheckMaterialKeywords

The renderer keeps every dmap_* keyword of a material as text without judging it;
only dmap knows which ones a pass reads. Every other one is ignored, with one warning
per material and keyword.
====================
*/
static void DressCheckMaterialKeywords( uEntity_t* e )
{
	idList<const idMaterial*>	materials;

	for( int i = 0; i < e->numAreas; i++ )
	{
		for( optimizeGroup_t* group = e->areas[i].groups; group; group = group->nextGroup )
		{
			materials.AddUnique( group->material );
		}
	}

	for( int i = 0; i < materials.Num(); i++ )
	{
		const idList<dmapKeyword_t, TAG_MATERIAL>& args = materials[i]->GetDmapArgs();

		for( int j = 0; j < args.Num(); j++ )
		{
			int k;
			for( k = 0; dressKeywords[k] != NULL; k++ )
			{
				if( !args[j].keyword.Icmp( dressKeywords[k] ) )
				{
					break;
				}
			}
			if( dressKeywords[k] != NULL )
			{
				continue;
			}

			// a keyword the material repeats has already warned
			int m;
			for( m = 0; m < j; m++ )
			{
				if( !args[m].keyword.Icmp( args[j].keyword ) )
				{
					break;
				}
			}
			if( m < j )
			{
				continue;
			}

			common->Warning( "material '%s': unknown dmap keyword '%s' ignored", materials[i]->GetName(), args[j].keyword.c_str() );
		}
	}
}

/*
====================
DressCheckMapOnlyEntities

The game inhibits every dmapOnly entity and dmap strips its primitives, so one that
no pass bakes and no other reader takes from the .map is lost without a trace; say so
once per entity.
====================
*/
static void DressCheckMapOnlyEntities()
{
	for( int i = 1; i < dmapGlobals.numEntities; i++ )
	{
		if( !dmapGlobals.uEntities[i].dmapOnly )
		{
			continue;
		}

		const idDict& epairs = dmapGlobals.uEntities[i].mapEntity->epairs;
		const char* classname = epairs.GetString( "classname" );
		if( idDeclEntityDef::IsDestructClass( classname ) || idDeclEntityDef::IsFluidBrushClass( classname ) )
		{
			continue;
		}
		int k;
		for( k = 0; dressEntityClasses[k] != NULL; k++ )
		{
			if( !idStr::Icmp( classname, dressEntityClasses[k] ) )
			{
				break;
			}
		}
		if( dressEntityClasses[k] != NULL )
		{
			continue;
		}

		for( k = 0; mapReadEntityClasses[k] != NULL; k++ )
		{
			if( !idStr::Icmp( classname, mapReadEntityClasses[k] ) )
			{
				break;
			}
		}
		if( mapReadEntityClasses[k] != NULL || !idStr::Icmpn( classname, "aas_seed", 8 ) )	// Phase 2C H12: the AAS flood seeds
		{
			continue;
		}

		// the plain def, inheritance merged, as the game's lookup reads it (no map keys, no _mp variant)
		const idDeclEntityDef* def = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, classname, false ) );
		const char* kind = def != NULL ? def->dict.GetString( "mapOnlyKind" ) : "";
		for( k = 0; mapReadKinds[k] != NULL; k++ )
		{
			if( !idStr::Icmp( kind, mapReadKinds[k] ) )
			{
				break;
			}
		}
		if( mapReadKinds[k] == NULL )
		{
			common->Warning( "map-only entity '%s' (%s): no dmap pass handles this class, it bakes nothing", epairs.GetString( "name", va( "entity %i", i ) ), classname );
		}
	}
}

/*
====================
DressBeginCompile
====================
*/
void DressBeginCompile()
{
	DressSmoothReset();
	DressColorReset();
	DressTerrainReset();
}

/*
====================
DressAreasPreOptimize

Between PutPrimitivesInAreas and Prelight. Passes collect first and insert after
their walk, see the contract above.
====================
*/
void DressAreasPreOptimize( uEntity_t* e )
{
	// world only, like the inlined static models
	if( dmapGlobals.entityNum != 0 )
	{
		return;
	}

	// first, while the groups still carry only the map's own materials
	DressCheckMaterialKeywords( e );

	DressDecalsPreOptimize( e );

	// Phase 2C 2C-4b: the terrain groups whose blends vary keep their vertices (reads tris, sets keepVerts only)
	DressTerrainPreOptimize( e );

	DressCheckMapOnlyEntities();
}

/*
====================
DressAreasPostOptimize

After OptimizeEntity, before FixGlobalTjunctions. Passes collect first and insert
after their walk, see the contract above.
====================
*/
void DressAreasPostOptimize( uEntity_t* e )
{
	if( dmapGlobals.entityNum != 0 )
	{
		return;
	}

	// after the optimizer, which would merge the pieces again, and before the T-junction fix,
	// which repairs the seams the cut leaves against the groups it does not cut
	DressChunkWorldSurfaces( e );
}

/*
====================
DressAreasPostTjunction

After FixGlobalTjunctions: nothing changes the world's tris after this before
WriteOutputFile. Passes collect first and insert after their walk, see the contract
above.
====================
*/
void DressAreasPostTjunction( uEntity_t* e )
{
	// every entity: they only rewrite normals and colours, so brush models smooth and colour
	// like the world. The colours read the smoothed normals, so smoothing goes first
	DressSmoothPostTjunction( e );
	DressColorPostTjunction( e );
	// Phase 2C 2C-4b, world only: the terrain caps' painted blends, over the generators' colours
	DressTerrainPostTjunction( e );

	if( dmapGlobals.entityNum != 0 )
	{
		return;
	}

	DressDecalsPostTjunction( e );
}

/*
====================
DressParseNumbers
====================
*/
int DressParseNumbers( const char* text, float* values, int maxValues )
{
	int		count = 0;
	bool	negate = false;

	const char* p = text;
	while( *p != '\0' )
	{
		if( isspace( ( unsigned char )*p ) )
		{
			p++;
			continue;
		}

		// one word
		const char* end = p;
		while( *end != '\0' && !isspace( ( unsigned char )*end ) )
		{
			end++;
		}
		const int length = ( int )( end - p );

		if( length == 1 && ( *p == '(' || *p == ')' ) )
		{
			p = end;
			continue;
		}
		if( length == 1 && *p == '-' )
		{
			// the lexer's minus before the number it belongs to; a second one is not a number
			if( negate )
			{
				return -1;
			}
			negate = true;
			p = end;
			continue;
		}

		// the whole word, and a plain finite number (strtod also reads "inf" and "nan")
		char* parsed;
		const double value = strtod( p, &parsed );
		if( parsed != end || !( value > -1.0e30 && value < 1.0e30 ) || count == maxValues )
		{
			return -1;
		}
		values[count++] = ( float )( negate ? -value : value );
		negate = false;
		p = end;
	}

	// a trailing minus with no number after it
	return negate ? -1 : count;
}

/*
====================
DressSeed

idRandom is a 32 bit LCG that returns the low 15 bits of its state, and those depend
only on the low 15 bits of the seed. A sum or a shift of the indices would leave most
input bits out of them and give neighbouring primitives related sequences, so each
index is folded in with the murmur3 32 bit finalizer, which spreads every input bit
over every output bit.
====================
*/
int DressSeed( int entityNum, int primitiveNum, int side )
{
	const unsigned int keys[3] = { ( unsigned int )entityNum, ( unsigned int )primitiveNum, ( unsigned int )side };

	// a non-zero start, so ( 0, 0, 0 ) does not seed with 0
	unsigned int h = 0x9E3779B9u;
	for( int i = 0; i < 3; i++ )
	{
		h ^= keys[i];
		h ^= h >> 16;
		h *= 0x85EBCA6Bu;
		h ^= h >> 13;
		h *= 0xC2B2AE35u;
		h ^= h >> 16;
	}

	return ( int )h;
}
