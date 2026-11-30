/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Phillip Melnichenko

This file is part of the Doom 3 GPL Source Code ("Doom 3 Source Code").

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
#include "dress_terrain_core.h"
#include "../../../idlib/exact/ExactTerrain.h"


/*

  Terrain blends and creases (Phase 2C stage 2C-4b, WP4.3). The fold (idMapTerrain) turns a
  func_terrain's rows into worldspawn brushes, so the world's groups hold the terrain's cap
  faces like any brushwork; this pass gives them what the rows say beyond the geometry:

  - the painted blend of each sample (TC3 Sample::blend, 0 = layer A, 255 = layer B) as the
    vertex colour (rgb = blend, alpha 255) of every vertex of a terrain cap face, at the
    vertex's written position: the cap is found by position and facing (terrainmap::FindCap)
    and the blend is the exact barycentric of its three samples (terrainmap::BlendAt), so a
    lattice vertex carries its sample's blend and a vertex a cut put inside a cap the blend
    there;
  - the optimizer kept off a group whose blends vary (optimizeGroup_t::keepVerts): it would
    re-triangulate the group and drop the vertices that carry the blend; a group of one blend
    (a fitted plateau) is optimized as stock;
  - the crease bits of a cap's edges (TC3 Span::flags, 0..2 top, 3..5 bottom) as hard edges
    of the smoothing pass (dress_smooth.cpp asks DressTerrainHardEdges for each tri).

  Which groups: the world's non-discrete groups whose material is one of the terrain's
  materials (a tile's material table) and reads vertex colour (a stage with vertexColor or
  inverseVertexColor): "coloured terrain materials". Their every vertex is written with
  colour; a vertex that is no cap's (a side face, a hand brush with the same material) keeps
  the colour generator's value (dress_color.cpp) or opaque white. On a cap the painted blend
  wins over a generator (counted as genIgnored, plan Q4.2).

  The cvar dmap_terrainShade 0, a map without func_terrain, or a terrain whose materials do
  not read vertex colour and carry no crease: the pass does nothing and every output is the
  stock one. No .cm or .aas byte depends on it (only .proc vertex colours, the kept groups'
  tris and the hard edges' normals change).

*/

idCVar dmap_terrainShade( "dmap_terrainShade", "1", CVAR_TOOL | CVAR_BOOL, "0 = dmap ignores the terrain's painted blends and creases (Phase 2C 2C-4b): no vertex colour on terrain caps, the optimizer on every terrain group, no hard crease edge for the smoothing pass" );

// the blend of a vertex that is no cap's, for keepVerts' uniformity test only
static const int TERRAIN_NO_BLEND = 256;

static bool									terrainBuilt;		// the index was built (or found empty) this compile
static terrainmap::Index*					terrainIndex;		// NULL: no terrain, the pass off or the index refused
static std::vector<terrainmap::Tile>		terrainTiles;		// (origin Y, origin X) order, as the index wants
static std::vector<terrainmap::Column>		terrainColumns;		// the compact copies the index borrows
static std::vector<terrainmap::Span>		terrainSpans;
static std::vector<terrainmap::Sample>		terrainSamples;
static idStrList							terrainMaterialNames;	// "textures/<token>" of every tile's material table, once each
static uint32_t								terrainCaps;

struct terrainMaterial_t
{
	const idMaterial*	material;
	bool				coloured;
};
static idList<terrainMaterial_t>			terrainMaterials;	// one entry a material looked at this compile

/*
====================
DressTerrainReset
====================
*/
void DressTerrainReset()
{
	delete terrainIndex;
	terrainIndex = NULL;
	terrainBuilt = false;
	terrainTiles.clear();
	terrainColumns.clear();
	terrainSpans.clear();
	terrainSamples.clear();
	terrainMaterialNames.Clear();
	terrainMaterials.Clear();
	terrainCaps = 0;
}

/*
====================
TerrainIndex

The S4.2 index over the map's folded tiles, built at the first call of a compile: compact
copies of each tile's columns, spans and samples (TC3 fields only) in (origin Y, origin X)
order, and the names of the tiles' materials. NULL when the pass is off or the map has no
terrain.
====================
*/
static const terrainmap::Index* TerrainIndex()
{
	if( terrainBuilt )
	{
		return terrainIndex;
	}
	terrainBuilt = true;
	const idMapFile* mapFile = dmapGlobals.dmapFile;
	if( !dmap_terrainShade.GetBool() || mapFile == NULL || mapFile->GetNumTerrainTiles() <= 0 )
	{
		return NULL;
	}

	const int numTiles = mapFile->GetNumTerrainTiles();
	idList<int> order;
	order.SetNum( numTiles );
	size_t numColumns = 0, numSpans = 0, numSamples = 0;
	for( int i = 0; i < numTiles; i++ )
	{
		const exact::terrain::Tile* t = mapFile->GetTerrainTile( i );
		order[i] = i;
		numColumns += t->numCols;
		numSpans += t->numSpans;
		numSamples += t->numSamples;
		for( uint32_t m = 0; m < t->numMaterials; m++ )
		{
			// the fold names a side's material "textures/<token>" (MapTerrain.cpp; a token runs to the next space of the
			// terrain_mat text, MaterialTokenLength); a map holds a few
			idStr name = "textures/";
			name.Append( t->materials[m], int( exact::terrain::detail::MaterialTokenLength( t->materials[m] ) ) );
			bool found = false;
			for( int h = 0; h < terrainMaterialNames.Num() && !found; h++ )
			{
				found = !terrainMaterialNames[h].Icmp( name );
			}
			if( !found )
			{
				terrainMaterialNames.Append( name );
			}
		}
	}
	// the index wants (origin Y, origin X); ties keep the map's tile order
	std::stable_sort( order.Ptr(), order.Ptr() + numTiles, [mapFile]( int a, int b )
	{
		const exact::terrain::Tile* ta = mapFile->GetTerrainTile( a );
		const exact::terrain::Tile* tb = mapFile->GetTerrainTile( b );
		return ta->origin[1] != tb->origin[1] ? ta->origin[1] < tb->origin[1] : ta->origin[0] < tb->origin[0];
	} );

	terrainColumns.resize( numColumns );
	terrainSpans.resize( numSpans );
	terrainSamples.resize( numSamples );
	terrainTiles.resize( numTiles );
	size_t c = 0, s = 0, v = 0;
	for( int i = 0; i < numTiles; i++ )
	{
		const exact::terrain::Tile* t = mapFile->GetTerrainTile( order[i] );
		terrainmap::Tile& out = terrainTiles[i];
		out.origin[0] = t->origin[0];
		out.origin[1] = t->origin[1];
		out.origin[2] = t->origin[2];
		out.step = t->step;
		out.cols = terrainColumns.data() + c;
		out.numCols = t->numCols;
		out.spans = terrainSpans.data() + s;
		out.numSpans = t->numSpans;
		out.samples = terrainSamples.data() + v;
		out.numSamples = t->numSamples;
		for( uint32_t k = 0; k < t->numCols; k++, c++ )
		{
			const exact::terrain::Column& in = t->cols[k];
			terrainColumns[c] = terrainmap::Column{ { in.first[0], in.first[1] }, { in.count[0], in.count[1] }, in.diagonal, in.flags };
			terrainCaps += 2u * ( in.count[0] + in.count[1] );
		}
		for( uint32_t k = 0; k < t->numSpans; k++, s++ )
		{
			const exact::terrain::Span& in = t->spans[k];
			terrainSpans[s] = terrainmap::Span{ { in.sample[0], in.sample[1], in.sample[2], in.sample[3], in.sample[4], in.sample[5] }, in.flags };
		}
		for( uint32_t k = 0; k < t->numSamples; k++, v++ )
		{
			const exact::terrain::Sample& in = t->samples[k];
			terrainSamples[v] = terrainmap::Sample{ in.x, in.y, in.z, in.blend };
		}
	}

	terrainIndex = new terrainmap::Index;
	if( !terrainIndex->Build( terrainTiles.data(), ( uint32_t )numTiles ) )
	{
		// the fold accepted these tiles, so this is the core's own limit (more than 4,096 tiles)
		common->Warning( "dmap terrain: the blend and crease index refused the map's %i tiles, no terrain shading", numTiles );
		delete terrainIndex;
		terrainIndex = NULL;
	}
	return terrainIndex;
}

/*
====================
TerrainColoured

A coloured terrain material: one of the terrain's materials (a tile's material table), not
discrete, with a stage that reads vertex colour. Warns once when it is not noFragment (a
fragment of a kept group would show the blend's vertices). Looked up once a material a compile.
====================
*/
static bool TerrainColoured( const idMaterial* material )
{
	if( material == NULL )
	{
		return false;
	}
	for( int i = 0; i < terrainMaterials.Num(); i++ )
	{
		if( terrainMaterials[i].material == material )
		{
			return terrainMaterials[i].coloured;
		}
	}

	terrainMaterial_t entry = { material, false };
	bool terrain = false;
	for( int h = 0; h < terrainMaterialNames.Num() && !terrain; h++ )
	{
		terrain = !terrainMaterialNames[h].Icmp( material->GetName() );
	}
	if( terrain && !material->IsDiscrete() )
	{
		for( int s = 0; s < material->GetNumStages(); s++ )
		{
			if( material->GetStage( s )->vertexColor != SVC_IGNORE )
			{
				entry.coloured = true;
				break;
			}
		}
	}
	if( entry.coloured && !material->NoFragment() )
	{
		common->Warning( "terrain material '%s' reads vertex colour but is not noFragment", material->GetName() );
	}
	terrainMaterials.Append( entry );
	return entry.coloured;
}

/*
====================
TerrainPoint

A position on dmap's 1/32 grid as the core takes it (map frame; the world's origin is 0).
False beyond the core's bound.
====================
*/
static bool TerrainPoint( const idVec3& xyz, int64_t p[3] )
{
	for( int axis = 0; axis < 3; axis++ )
	{
		const double step = floor( ( double )xyz[axis] * 32.0 + 0.5 );
		if( !( step < 8388608.0 && step > -8388608.0 ) )
		{
			return false;
		}
		p[axis] = ( int64_t )step;
	}
	return true;
}

/*
====================
TerrainBlend

The blend at one vertex of a face with the given outward normal, or TERRAIN_NO_BLEND when no
cap matches it.
====================
*/
static int TerrainBlend( const terrainmap::Index& index, const idVec3& xyz, const idVec3& normal )
{
	int64_t p[3];
	if( !TerrainPoint( xyz, p ) )
	{
		return TERRAIN_NO_BLEND;
	}
	const float n[3] = { normal[0], normal[1], normal[2] };
	terrainmap::CapRef cap;
	if( !terrainmap::FindCap( index, p, n, &cap ) )
	{
		return TERRAIN_NO_BLEND;
	}
	return terrainmap::BlendAt( index, cap, p );
}

/*
====================
DressTerrainPreOptimize

World only, from DressAreasPreOptimize (inside dmap_groupIndex's window: it reads the tris and
sets keepVerts, which is no group key): a group of a coloured terrain material whose vertices
do not all carry the same blend (a vertex no cap matches counts as its own value) keeps its
vertices: OptimizeAreaGroups skips its OptimizeOptList, the T-junction fixes still run.
====================
*/
void DressTerrainPreOptimize( uEntity_t* e )
{
	if( dmapGlobals.entityNum != 0 )
	{
		return;
	}
	const terrainmap::Index* index = TerrainIndex();
	if( index == NULL )
	{
		return;
	}

	int numKept = 0, numGroups = 0;
	for( int a = 0; a < e->numAreas; a++ )
	{
		for( optimizeGroup_t* group = e->areas[a].groups; group; group = group->nextGroup )
		{
			if( group->planeNum < 0 || !TerrainColoured( group->material ) )
			{
				continue;
			}
			numGroups++;
			const idVec3& normal = dmapGlobals.mapPlanes[group->planeNum].Normal();
			int first = -1;
			bool uniform = true;
			for( const mapTri_t* tri = group->triList; tri && uniform; tri = tri->next )
			{
				for( int k = 0; k < 3 && uniform; k++ )
				{
					const int blend = TerrainBlend( *index, tri->v[k].xyz, normal );
					if( first < 0 )
					{
						first = blend;
					}
					uniform = blend == first;
				}
			}
			if( !uniform )
			{
				group->keepVerts = true;
				numKept++;
			}
		}
	}
	if( numGroups > 0 )
	{
		common->Printf( "dmap terrain: %u tiles %u caps %u creases, %i coloured groups %i kept from the optimizer\n",
						index->NumTiles(), terrainCaps, terrainmap::NumCreaseSegments( *index ), numGroups, numKept );
	}
}

/*
====================
DressTerrainHardEdges

For the smoothing pass: bit k set when the tri's edge from corner k to corner k + 1 lies on a
crease (positions on the 1/32 grid, as dress_smooth.cpp gives them). World tris only.
====================
*/
uint8_t DressTerrainHardEdges( const int64_t p[3][3] )
{
	if( dmapGlobals.entityNum != 0 )
	{
		return 0;
	}
	const terrainmap::Index* index = TerrainIndex();
	if( index == NULL || terrainmap::NumCreaseSegments( *index ) == 0 )
	{
		return 0;
	}
	uint8_t hard = 0;
	for( int k = 0; k < 3; k++ )
	{
		if( terrainmap::EdgeOnCrease( *index, p[k], p[( k + 1 ) % 3] ) )
		{
			hard |= uint8_t( 1u << k );
		}
	}
	return hard;
}

/*
====================
DressTerrainPostTjunction

World only, from DressAreasPostTjunction after the colour generators: every vertex of a
group of a coloured terrain material gets its cap's blend at its written position (rgb =
blend, alpha 255), or keeps the generator's colour, or opaque white when no generator coloured
the group; the group is written with vertex colour.
====================
*/
void DressTerrainPostTjunction( uEntity_t* e )
{
	if( dmapGlobals.entityNum != 0 )
	{
		return;
	}
	const terrainmap::Index* index = TerrainIndex();
	if( index == NULL )
	{
		return;
	}

	const dword white = PackColorRound( idVec4( 1.0f, 1.0f, 1.0f, 1.0f ) );
	int numGroups = 0, numVerts = 0, numMatched = 0, numUnmatched = 0, numGenIgnored = 0, numKept = 0;
	for( int a = 0; a < e->numAreas; a++ )
	{
		for( optimizeGroup_t* group = e->areas[a].groups; group; group = group->nextGroup )
		{
			if( group->planeNum < 0 || !TerrainColoured( group->material ) )
			{
				continue;
			}
			const idVec3& normal = dmapGlobals.mapPlanes[group->planeNum].Normal();
			const bool generated = group->vertexColor;	// the colour generators coloured it already
			for( mapTri_t* tri = group->triList; tri; tri = tri->next )
			{
				for( int k = 0; k < 3; k++ )
				{
					const int blend = TerrainBlend( *index, tri->v[k].xyz, normal );
					numVerts++;
					if( blend == TERRAIN_NO_BLEND )
					{
						numUnmatched++;
						if( !generated )
						{
							tri->v[k].SetColor( white );
						}
						continue;
					}
					numMatched++;
					numGenIgnored += generated ? 1 : 0;
					const float w = ( float )blend / 255.0f;
					tri->v[k].SetColor( PackColorRound( idVec4( w, w, w, 1.0f ) ) );
				}
			}
			group->vertexColor = true;
			numKept += group->keepVerts ? 1 : 0;
			numGroups++;
		}
	}
	if( numGroups > 0 )
	{
		common->Printf( "dmap terrain: %i groups %i verts %i matched %i unmatched %i keepGroups %u creases %i genIgnored\n",
						numGroups, numVerts, numMatched, numUnmatched, numKept, terrainmap::NumCreaseSegments( *index ), numGenIgnored );
	}
}
