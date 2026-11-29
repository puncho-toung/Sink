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

#include "precompiled.h"
#pragma hdrstop

#include "MapTerrain.h"
// the shared exact core (TC8); the engine copy is the master that sinkbroom vendors byte for byte. The fold path is integer
// only; the core's one float replica (EngineFloatPlane, IsFloor) is not called here
#include "exact/ExactTerrain.h"

// the fold's workers are the standard library's threads, as the AAS compiler's (tools/compilers/aas/AASParallel.h): rbdmap
// starts no job system, links no idSysThread support (DumpPrintRelay) and its Sys_CPUCount is a stub. idlib/Str.h turns
// strcmp and strncmp into other names; the standard headers are read without that
#pragma push_macro( "strcmp" )
#pragma push_macro( "strncmp" )
#undef strcmp
#undef strncmp
#include <thread>
#include <vector>
#pragma pop_macro( "strncmp" )
#pragma pop_macro( "strcmp" )

namespace et = exact::terrain;

const char* const idMapTerrain::CLASSNAME = "func_terrain";

static const int TERRAIN_KEPT_FINDINGS = 256;		// findings kept as text; every finding is counted
static const int TERRAIN_TILE_DIAGS = 64;			// diagnostics read per tile
static const char* const TERRAIN_CAULK = "textures/common/caulk";

// one decoded tile: its records and copies of the strings the Tile points into, so the Tile outlives any change to the
// entity's keys
struct terrainTile_t
{
	et::Tile					tile;
	idList<et::Column>			cols;
	idList<et::Span>			spans;
	idList<et::Sample>			samples;
	idList<const char*>			mats;			// into matText, as DecodeRows sets them
	idStr						name;
	idStr						matText;
	idStrList					materials;		// "textures/<token>", index order: the sides' material names
	int							entity;
};

struct terrainTileLog_t
{
	idStr						name;
	unsigned int				textCrc;
	unsigned int				brushes;
	unsigned int				planes;
};

struct idMapTerrainData
{
	idList<terrainTile_t*>		tiles;			// entity order
	idStrList					findings;		// the first TERRAIN_KEPT_FINDINGS
	idStrList					refusedLines;	// .terrainlog "refused" lines, as kept
	int							numFindings;
	bool						refused;

	int							firstPrimitive;
	int							numPrimitives;
	idList<terrainProvenance_t>	provenance;		// per generated primitive
	idList<int>					firstRole;		// per generated primitive: its first side in roles
	idList<byte>				roles;			// per generated side: TC7 role | flags << 4

	int							xsplit;
	unsigned int				numBrushes;
	unsigned int				numSides;
	unsigned int				numPlanes;
	int							totalMs;
	int							decodeMs;
	int							validateMs;
	int							foldMs;
	int							workers;
	size_t						scratchPeak;
	idList<terrainTileLog_t>	tileLog;		// commit order
	// WP2.10: the X-split's totals (xsplit 1); keys = the map's distinct keys of cut faces
	unsigned int				xFaces, xCrossings, xAccepted, xSkipped, xPieces, xKeys;

	idMapTerrainData()
	{
		numFindings = 0;
		refused = false;
		firstPrimitive = -1;
		numPrimitives = 0;
		xsplit = 0;
		numBrushes = numSides = numPlanes = 0;
		totalMs = decodeMs = validateMs = foldMs = 0;
		workers = 0;
		scratchPeak = 0;
		xFaces = xCrossings = xAccepted = xSkipped = xPieces = xKeys = 0;
	}
	~idMapTerrainData()
	{
		tiles.DeleteContents( true );
	}
};

/*
================
TerrainKeyValues

the entity's keys in their order, as the core's row functions read them; name and terrain_mat point at copies when given
================
*/
static void TerrainKeyValues( const idDict& epairs, idList<et::KeyValue>& kv, const char* name, const char* matText )
{
	kv.SetNum( epairs.GetNumKeyVals() );
	for( int i = 0; i < epairs.GetNumKeyVals(); i++ )
	{
		const idKeyValue* pair = epairs.GetKeyVal( i );
		kv[i].key = pair->GetKey().c_str();
		kv[i].value = pair->GetValue().c_str();
		if( name != NULL && idStr::Cmp( kv[i].key, "name" ) == 0 )
		{
			kv[i].value = name;
		}
		else if( matText != NULL && idStr::Cmp( kv[i].key, "terrain_mat" ) == 0 )
		{
			kv[i].value = matText;
		}
	}
}

/*
================
idMapTerrain statics
================
*/
bool idMapTerrain::IsTerrainEntity( const idMapEntity* mapEnt )
{
	return mapEnt != NULL && idStr::Icmp( mapEnt->epairs.GetString( "classname" ), CLASSNAME ) == 0;
}

unsigned int idMapTerrain::RowsCrc( const idMapEntity* mapEnt )
{
	if( !IsTerrainEntity( mapEnt ) )
	{
		return 0;
	}
	idList<et::KeyValue> kv;
	TerrainKeyValues( mapEnt->epairs, kv, NULL, NULL );
	return et::RowsCrc( kv.Ptr(), ( uint32_t )kv.Num() );
}

int idMapTerrain::XSplit( const idMapFile* mapFile )
{
	if( mapFile == NULL || mapFile->GetNumEntities() == 0 )
	{
		return 0;
	}
	return mapFile->GetEntity( 0 )->epairs.GetInt( "terrain_xsplit", "0" );
}

unsigned int idMapTerrain::FoldIdentityCrc( int xsplit )
{
	const idStr text = va( "terrain fold %u xsplit %d", et::FOLD_VERSION, xsplit );
	return exact::Crc32( 0, text.c_str(), ( size_t )text.Length() );
}

/*
================
idMapTerrain
================
*/
idMapTerrain::idMapTerrain()
{
	data = new( TAG_IDLIB ) idMapTerrainData;
}

idMapTerrain::~idMapTerrain()
{
	delete data;
}

bool idMapTerrain::IsRefused() const
{
	return data->refused;
}

int idMapTerrain::GetNumFindings() const
{
	return data->numFindings;
}

const char* idMapTerrain::GetFinding( int i ) const
{
	return ( i >= 0 && i < data->findings.Num() ) ? data->findings[i].c_str() : "";
}

void idMapTerrain::PrintFindings( bool asWarnings ) const
{
	for( int i = 0; i < data->findings.Num(); i++ )
	{
		if( asWarnings )
		{
			idLib::common->Warning( "%s", data->findings[i].c_str() );
		}
		else
		{
			idLib::common->Printf( "%s\n", data->findings[i].c_str() );
		}
	}
	if( data->numFindings > data->findings.Num() )
	{
		idLib::common->Printf( "terrain: %d more findings not printed\n", data->numFindings - data->findings.Num() );
	}
}

int idMapTerrain::GetNumTiles() const
{
	return data->tiles.Num();
}

const exact::terrain::Tile* idMapTerrain::GetTile( int i ) const
{
	return ( i >= 0 && i < data->tiles.Num() ) ? &data->tiles[i]->tile : NULL;
}

int idMapTerrain::GetTileEntity( int i ) const
{
	return ( i >= 0 && i < data->tiles.Num() ) ? data->tiles[i]->entity : -1;
}

int idMapTerrain::GetFirstPrimitive() const
{
	return data->firstPrimitive;
}

int idMapTerrain::GetNumPrimitives() const
{
	return data->numPrimitives;
}

const terrainProvenance_t* idMapTerrain::GetProvenance( int worldPrimitive ) const
{
	const int i = worldPrimitive - data->firstPrimitive;
	if( data->firstPrimitive < 0 || i < 0 || i >= data->numPrimitives )
	{
		return NULL;
	}
	return &data->provenance[i];
}

bool idMapTerrain::GetSideRole( int worldPrimitive, int side, int& role, int& flags ) const
{
	const int i = worldPrimitive - data->firstPrimitive;
	if( data->firstPrimitive < 0 || i < 0 || i >= data->numPrimitives || side < 0 )
	{
		return false;
	}
	const int end = ( i + 1 < data->numPrimitives ) ? data->firstRole[i + 1] : data->roles.Num();
	const int k = data->firstRole[i] + side;
	if( k >= end )
	{
		return false;
	}
	role = data->roles[k] & 15;
	flags = data->roles[k] >> 4;
	return true;
}

idStr idMapTerrain::GetFoldLine() const
{
	idStr line = va( "fold tiles %u brushes %u sides %u planes %u ms %u workers %u scratchPeak %u", ( unsigned int )data->tiles.Num(),
					 data->numBrushes, data->numSides, data->numPlanes, ( unsigned int )data->totalMs, ( unsigned int )data->workers,
					 ( unsigned int )data->scratchPeak );
	if( data->xsplit )
	{
		line += va( " xsplit faces %u crossings %u accepted %u skipped %u pieces %u keys %u", data->xFaces, data->xCrossings, data->xAccepted,
					data->xSkipped, data->xPieces, data->xKeys );
	}
	return line;
}

bool idMapTerrain::WriteLog( const char* mapName, unsigned int mapCrc ) const
{
	idStr path = mapName;
	path.SetFileExtension( "terrainlog" );
	// the save path: a diagnostic beside the build, never into the base path's shared data
	idFile* f = idLib::fileSystem->OpenFileWrite( path );
	if( f == NULL )
	{
		idLib::common->Warning( "terrain: cannot write %s", path.c_str() );
		return false;
	}
	f->Printf( "terrainlog %u\n", LOG_VERSION );
	f->Printf( "mapCrc 0x%08x compilerVersion %u foldVersion %u xsplit %u\n", mapCrc, COMPILER_VERSION, et::FOLD_VERSION, ( unsigned int )data->xsplit );
	if( data->refused )
	{
		for( int i = 0; i < data->refusedLines.Num(); i++ )
		{
			f->Printf( "%s\n", data->refusedLines[i].c_str() );
		}
		f->Printf( "refusedTotal %d\n", data->numFindings );
	}
	else
	{
		f->Printf( "%s\n", GetFoldLine().c_str() );
		f->Printf( "phases decodeMs %d validateMs %d foldMs %d\n", data->decodeMs, data->validateMs, data->foldMs );
		if( data->xsplit )
		{
			// TC10 as amended by rev R: the X-split's line (WP2.10)
			f->Printf( "xsplit faces %u crossings %u accepted %u skipped %u pieces %u keys %u\n", data->xFaces, data->xCrossings,
					   data->xAccepted, data->xSkipped, data->xPieces, data->xKeys );
		}
		for( int i = 0; i < data->tileLog.Num(); i++ )
		{
			const terrainTileLog_t& t = data->tileLog[i];
			f->Printf( "tile %s 0x%08x brushes %u planes %u\n", t.name.c_str(), t.textCrc, t.brushes, t.planes );
		}
	}
	idLib::fileSystem->CloseFile( f );
	return true;
}

/*
================
TerrainAddFinding
================
*/
static void TerrainAddFinding( idMapTerrainData* d, const char* tileName, const char* code, uint32 spanId, uint32 sampleId, uint32 generation,
							   int a, int b, const char* note )
{
	d->refused = true;
	d->numFindings++;
	if( d->findings.Num() >= TERRAIN_KEPT_FINDINGS )
	{
		return;
	}
	// TC11's line, then the record's generation (the stroke) and the code's two numbers (SC2.1)
	d->findings.Append( va( "terrain %s %s span %u sample %u gen %u a %d b %d%s%s", tileName, code, spanId, sampleId, generation, a, b,
							note[0] ? " " : "", note ) );
	d->refusedLines.Append( va( "refused %s %s span %u sample %u", tileName, code, spanId, sampleId ) );
}

static void TerrainAddDiag( idMapTerrainData* d, const char* tileName, const et::Diag& diag, const char* note = "" )
{
	TerrainAddFinding( d, tileName, et::DiagWord( diag.code ), diag.spanId, diag.sampleId, diag.generation, diag.a, diag.b, note );
}

/*
================
TerrainAxes

TC7's texture axes by the dominant component of the outward integer normal, exactly as WriteBrushText writes them
================
*/
static void TerrainAxes( const exact::Plane& p, float valve[2][4] )
{
	const uint64_t a = exact::detail::AbsU64( p.a ), b = exact::detail::AbsU64( p.b ), c = exact::detail::AbsU64( p.c );
	static const float z[2][4] = { { 1, 0, 0, 0 }, { 0, -1, 0, 0 } };
	static const float x[2][4] = { { 0, 1, 0, 0 }, { 0, 0, -1, 0 } };
	static const float y[2][4] = { { 1, 0, 0, 0 }, { 0, 0, -1, 0 } };
	const float ( *axes )[4] = ( c >= a && c >= b ) ? z : ( a >= b ? x : y );
	memcpy( valve, axes, sizeof( float[2][4] ) );
}

/*
===============================================================================

	The parallel fold: FoldTile per tile on workers, batch by batch; the calling thread commits each batch in tile order.

===============================================================================
*/

struct terrainTileResult_t
{
	int							tileIndex;
	exact::Status				status;
	et::Diag					diag;
	uint32_t					numDiag;
	unsigned int				textCrc;
	unsigned int				numSides;
	size_t						scratch;
	idList<idMapBrush*>			brushes;
	idList<terrainProvenance_t>	provenance;
	idList<byte>				roles;
	idList<exact::Plane>		planes;			// the tile's own keys, for the map's unique-plane count
	idList<char>				text;			// WriteBrushText, kept for the self-test only
	// WP2.10: the tile's X-split totals (FoldOut's x*) and the distinct keys of its cut faces
	uint32_t					xFaces, xCrossings, xAccepted, xSkipped, xPieces;
	idList<exact::Plane>		cutPlanes;
};

static bool TerrainPlaneEqual( const exact::Plane& a, const exact::Plane& b )
{
	return a.a == b.a && a.b == b.b && a.c == b.c && a.d == b.d;
}

struct terrainFoldJob_t
{
	const et::Tile*				tiles;
	uint32_t					numTiles;
	const et::TileIndex*		index;
	et::FoldParams				params;
	terrainTile_t* const*		tileData;
	terrainTileResult_t*		results;
	int							count;
	idSysInterlockedInteger*	next;
	bool						keepText;
};

// one worker: its scratch and output buffers live across tiles and batches. Workers write only their own result slots
// and allocate (Mem_Alloc is thread-safe); nothing they call raises an error
class idTerrainFoldWorker
{
public:
	terrainFoldJob_t*			job;

	idTerrainFoldWorker() : job( NULL ) {}

	void						Run()
	{
		while( job != NULL )
		{
			const int k = job->next->Increment() - 1;
			if( k >= job->count )
			{
				break;
			}
			FoldOne( job->results[k] );
		}
	}

private:
	idList<byte>				scratch;
	idList<exact::Plane>		planes;
	idList<et::FoldSide>		sides;
	idList<et::FoldBrush>		brushes;
	idList<char>				text;

	void						FoldOne( terrainTileResult_t& r );
};

void idTerrainFoldWorker::FoldOne( terrainTileResult_t& r )
{
	const int ti = r.tileIndex;
	const et::Tile& tile = job->tiles[ti];
	const terrainTile_t& td = *job->tileData[ti];

	// xsplit 0: the raw fold's exact bounds (5 keys and sides a span, one brush). xsplit 1 (WP2.10): the pieces of a split
	// triangle are not bounded by the span count, so start at 4 times that and 1,024 pieces a triangle and grow on CAPACITY
	const bool xsplit = job->params.xsplit != 0;
	uint32_t maxRecords = tile.numSpans * 5, maxBrushes = tile.numSpans, maxPieces = 1024;
	if( xsplit )
	{
		maxRecords *= 4;
		maxBrushes *= 4;
	}
	et::FoldOut out = {};
	for( int attempt = 0; ; attempt++ )
	{
		r.scratch = xsplit ? et::FoldTileScratchBytesX( tile, maxPieces, maxRecords ) : et::FoldTileScratchBytes( tile );
		scratch.AssureSize( int( r.scratch ) + 16 );
		planes.AssureSize( int( maxRecords ) + 1 );
		sides.AssureSize( int( maxRecords ) + 1 );
		brushes.AssureSize( int( maxBrushes ) + 1 );
		out = et::FoldOut{ planes.Ptr(), 0, maxRecords, sides.Ptr(), 0, maxRecords, brushes.Ptr(), 0, maxBrushes, 0, 0, 0, 0, 0, 0 };
		r.numDiag = 0;
		r.status = et::FoldTile( job->tiles, job->numTiles, *job->index, uint32_t( ti ), job->params, scratch.Ptr(), size_t( scratch.Num() ),
								 &out, &r.diag, 1, &r.numDiag );
		if( r.status != exact::CAPACITY || r.numDiag != 0 || !xsplit || attempt == 8 )
		{
			break;
		}
		maxRecords *= 2;
		maxBrushes *= 2;
		maxPieces *= 2;
	}
	if( r.status != exact::OK )
	{
		return;
	}
	r.xFaces = out.xFaces;
	r.xCrossings = out.xCrossings;
	r.xAccepted = out.xAccepted;
	r.xSkipped = out.xSkipped;
	r.xPieces = out.xPieces;
	// the keys of cut faces (INTERNAL), for the map's count of the keys the X-split adds
	r.cutPlanes.SetNum( 0 );
	for( uint32_t s = 0; s < out.numSides; s++ )
	{
		if( out.sides[s].role == et::ROLE_INTERNAL )
		{
			const exact::Plane& key = out.planes[out.sides[s].plane];
			int c = 0;
			while( c < r.cutPlanes.Num() && !TerrainPlaneEqual( r.cutPlanes[c], key ) )
			{
				c++;
			}
			if( c == r.cutPlanes.Num() )
			{
				r.cutPlanes.Append( key );
			}
		}
	}

	// the tile's text: its CRC is the .terrainlog tile key (X4's), and the self-test parses it back
	const uint32_t bytes = et::WriteBrushText( out, job->tiles, NULL, 0 );
	text.AssureSize( int( bytes ) + 1 );
	et::WriteBrushText( out, job->tiles, text.Ptr(), bytes + 1 );
	r.textCrc = exact::Crc32( 0, text.Ptr(), bytes );
	if( job->keepText )
	{
		// with its NUL: idLexer reads a loaded buffer up to the terminator, not only up to its length
		r.text.SetNum( int( bytes ) + 1 );
		memcpy( r.text.Ptr(), text.Ptr(), bytes );
		r.text[int( bytes )] = 0;
	}

	r.planes.SetNum( int( out.numPlanes ) );
	memcpy( r.planes.Ptr(), out.planes, out.numPlanes * sizeof( exact::Plane ) );

	// the brushes, each side through the parser's own set-up (TC7: bit for bit the parse of the text above)
	r.brushes.SetNum( int( out.numBrushes ) );
	r.provenance.SetNum( int( out.numBrushes ) );
	r.roles.SetNum( int( out.numSides ) );
	r.numSides = out.numSides;
	for( uint32_t b = 0; b < out.numBrushes; b++ )
	{
		const et::FoldBrush& fb = out.brushes[b];
		idMapBrush* brush = new( TAG_IDLIB ) idMapBrush();
		for( uint32_t k = 0; k < fb.numSides; k++ )
		{
			const et::FoldSide& fs = out.sides[fb.firstSide + k];
			idVec3 points[3];
			double pointsDouble[3][3];
			for( int v = 0; v < 3; v++ )
			{
				// TC2: integer coordinates below 2^19, exact in float and in double
				points[v].Set( float( fs.triple.p[v].x ), float( fs.triple.p[v].y ), float( fs.triple.p[v].z ) );
				pointsDouble[v][0] = double( fs.triple.p[v].x );
				pointsDouble[v][1] = double( fs.triple.p[v].y );
				pointsDouble[v][2] = double( fs.triple.p[v].z );
			}
			float valve[2][4];
			TerrainAxes( out.planes[fs.plane], valve );
			static const float scale[2] = { 1.0f, 1.0f };
			const bool buried = ( fs.flags & et::FSF_BURIED ) != 0;
			idMapBrushSide* side = new( TAG_IDLIB ) idMapBrushSide();
			side->SetValve220( points, pointsDouble, vec3_origin, buried ? TERRAIN_CAULK : td.materials[fs.material].c_str(), valve, scale );
			brush->AddSide( side );
			r.roles[fb.firstSide + k] = byte( fs.role | ( buried ? TERRAIN_SIDE_BURIED << 4 : 0 ) );
		}
		r.brushes[b] = brush;
		terrainProvenance_t& p = r.provenance[b];
		p.tileId = fb.tile;
		p.spanId = fb.spanId;
		p.generation = fb.generation;
		p.column = fb.column;
		p.tri = fb.tri;
		p.piece = fb.piece;
		p.tileEntity = td.entity;
	}
}

/*
================
TerrainSidesEqual

the self-test's equality: every field ParseValve220 sets
================
*/
static bool TerrainSidesEqual( const idMapBrushSide* a, const idMapBrushSide* b, idStr& why )
{
	const idPlane& pa = a->GetPlane();
	const idPlane& pb = b->GetPlane();
	const char* field = NULL;
	if( memcmp( &pa, &pb, sizeof( idPlane ) ) != 0 )
	{
		field = "plane";
	}
	else if( idStr::Cmp( a->GetMaterial(), b->GetMaterial() ) != 0 )
	{
		field = "material";
	}
	else if( memcmp( a->planepts, b->planepts, sizeof( a->planepts ) ) != 0 )
	{
		field = "planepts";
	}
	else if( memcmp( a->texValve, b->texValve, sizeof( a->texValve ) ) != 0 )
	{
		field = "texValve";
	}
	else if( memcmp( &a->texScale, &b->texScale, sizeof( a->texScale ) ) != 0 || a->projection != b->projection )
	{
		field = "texScale";
	}
	else if( a->HasPlanePointsDouble() != b->HasPlanePointsDouble() || memcmp( &a->GetOrigin(), &b->GetOrigin(), sizeof( idVec3 ) ) != 0 )
	{
		field = "doublePoints";
	}
	if( field != NULL )
	{
		why = va( "%s: parsed (%g %g %g %g) %s, built (%g %g %g %g) %s", field, pa[0], pa[1], pa[2], pa[3], a->GetMaterial(), pb[0], pb[1],
				  pb[2], pb[3], b->GetMaterial() );
	}
	return field == NULL;
}

/*
================
TerrainSelfTest

ParseValve220( WriteBrushText ) against the brushes the fold built; returns the first brush that differs, -1 when all agree
================
*/
static int TerrainSelfTest( const terrainTileResult_t& r, idStr& why )
{
	idLexer src( LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );
	if( r.text.Num() < 1 || !src.LoadMemory( r.text.Ptr(), r.text.Num() - 1, "terrain self-test" ) )
	{
		return 0;
	}
	idToken token;
	for( int b = 0; b < r.brushes.Num(); b++ )
	{
		if( !src.ReadToken( &token ) || token != "{" )
		{
			return b;
		}
		idMapBrush* parsed = idMapBrush::ParseValve220( src, vec3_origin );
		bool same = parsed != NULL && parsed->GetNumSides() == r.brushes[b]->GetNumSides();
		if( !same )
		{
			why = va( "sides: parsed %d, built %d", parsed ? parsed->GetNumSides() : -1, r.brushes[b]->GetNumSides() );
		}
		for( int k = 0; same && k < parsed->GetNumSides(); k++ )
		{
			same = TerrainSidesEqual( parsed->GetSide( k ), r.brushes[b]->GetSide( k ), why );
			if( !same )
			{
				why = va( "side %d %s", k, why.c_str() );
			}
		}
		delete parsed;
		if( !same )
		{
			return b;
		}
	}
	return src.ReadToken( &token ) ? r.brushes.Num() : -1;
}

/*
================
idMapTerrain::Fold
================
*/
bool idMapTerrain::Fold( idMapFile* mapFile, const terrainFoldSettings_t& settings )
{
	idMapTerrainData* d = data;
	const int startTime = Sys_Milliseconds();
	if( mapFile == NULL || mapFile->GetNumEntities() == 0 )
	{
		return true;
	}
	idMapEntity* world = mapFile->GetEntity( 0 );
	d->xsplit = XSplit( mapFile );

	// (1) decode every func_terrain in entity order (TC5)
	idStrList testedMaterials;
	idList<bool> testedResults;
	for( int e = 1; e < mapFile->GetNumEntities(); e++ )
	{
		const idMapEntity* mapEnt = mapFile->GetEntity( e );
		if( !IsTerrainEntity( mapEnt ) )
		{
			continue;
		}
		const char* entName = mapEnt->epairs.GetString( "name", va( "entity%d", e ) );
		if( mapEnt->GetNumPrimitives() > 0 )
		{
			TerrainAddFinding( d, entName, "decode", 0, 0, 0, mapEnt->GetNumPrimitives(), 0, "(a func_terrain holds no primitives, TC5)" );
			continue;
		}
		terrainTile_t* td = new( TAG_IDLIB ) terrainTile_t;
		td->entity = e;
		td->name = mapEnt->epairs.GetString( "name" );
		td->matText = mapEnt->epairs.GetString( "terrain_mat" );
		idList<et::KeyValue> kv;
		TerrainKeyValues( mapEnt->epairs, kv, td->name.c_str(), td->matText.c_str() );
		uint32_t numCols = 0, numSpans = 0, numSamples = 0, numMaterials = 0;
		et::Diag diag = {};
		exact::Status status = et::RowCounts( kv.Ptr(), uint32_t( kv.Num() ), &numCols, &numSpans, &numSamples, &numMaterials );
		if( status == exact::OK )
		{
			td->cols.SetNum( int( numCols ) + 1 );
			td->spans.SetNum( int( numSpans ) + 1 );
			td->samples.SetNum( int( numSamples ) + 1 );
			td->mats.SetNum( int( numMaterials ) + 1 );
			status = et::DecodeRowsDiag( kv.Ptr(), uint32_t( kv.Num() ), &td->tile, td->cols.Ptr(), td->spans.Ptr(), td->samples.Ptr(), td->mats.Ptr(), &diag );
		}
		else
		{
			const char* scratchMats[1] = { NULL };
			et::Tile scratchTile = {};
			et::DecodeRowsDiag( kv.Ptr(), uint32_t( kv.Num() ), &scratchTile, NULL, NULL, NULL, scratchMats, &diag );
		}
		if( status != exact::OK )
		{
			TerrainAddDiag( d, entName, diag );
			delete td;
			continue;
		}
		// (I7) the materials, through the caller's decl test, each name once
		for( uint32_t m = 0; m < td->tile.numMaterials; m++ )
		{
			const char* token = td->tile.materials[m];
			idStr material = "textures/";
			material.Append( token, int( et::detail::MaterialTokenLength( token ) ) );
			td->materials.Append( material );
			if( settings.materialTest == NULL )
			{
				continue;
			}
			int t = testedMaterials.FindIndex( material );
			if( t < 0 )
			{
				t = testedMaterials.Append( material );
				testedResults.Append( settings.materialTest( material ) );
			}
			if( !testedResults[t] )
			{
				TerrainAddFinding( d, td->name, "material", 0, 0, 0, int( m ), int( td->tile.numMaterials ),
								   va( "(%s: not caulk's contents, front-sided and opaque; TC4 I7)", material.c_str() ) );
			}
		}
		d->tiles.Append( td );
	}
	if( d->tiles.Num() == 0 && !d->refused )
	{
		return true;
	}
	if( d->xsplit != 0 && d->xsplit != 1 )
	{
		TerrainAddFinding( d, "worldspawn", "version", 0, 0, 0, d->xsplit, 1, "(terrain_xsplit is 0 or 1)" );
	}
	const int decodeEnd = Sys_Milliseconds();
	d->decodeMs = decodeEnd - startTime;
	if( d->refused )
	{
		d->totalMs = decodeEnd - startTime;
		return false;
	}

	// (2) validate (TC4 I1-I8, I11) against the map's tile index
	const int n = d->tiles.Num();
	idList<et::Tile> tiles;
	tiles.SetNum( n );
	for( int i = 0; i < n; i++ )
	{
		tiles[i] = d->tiles[i]->tile;
	}
	uint32_t cap = 8;
	while( cap < uint32_t( 8 * n ) )
	{
		cap <<= 1;
	}
	idList<uint32_t> table;
	table.SetNum( int( cap ) );
	et::TileIndex index = {};
	if( et::BuildTileIndex( tiles.Ptr(), uint32_t( n ), table.Ptr(), cap, &index ) != exact::OK )
	{
		TerrainAddFinding( d, "worldspawn", "caps", 0, 0, 0, n, 0, "(the tile index could not be built)" );
		return false;
	}
	et::Diag diags[TERRAIN_TILE_DIAGS];
	for( int i = 0; i < n; i++ )
	{
		const uint32_t found = et::ValidateTile( tiles.Ptr(), uint32_t( n ), index, uint32_t( i ), diags, TERRAIN_TILE_DIAGS );
		for( uint32_t k = 0; k < found && k < uint32_t( TERRAIN_TILE_DIAGS ); k++ )
		{
			TerrainAddDiag( d, d->tiles[i]->name, diags[k] );
		}
		if( found > uint32_t( TERRAIN_TILE_DIAGS ) )
		{
			d->numFindings += int( found ) - TERRAIN_TILE_DIAGS;
		}
	}
	const int validateEnd = Sys_Milliseconds();
	d->validateMs = validateEnd - decodeEnd;
	if( d->refused )
	{
		d->totalMs = validateEnd - startTime;
		return false;
	}

	// (3, 6-8) fold per tile on workers, commit in ascending (origin Y, origin X)
	// the core's own order (Fold's), so the engine's commit order cannot drift from the shared fold's
	idList<uint32_t> order;
	order.SetNum( n );
	et::detail::MSortTiles( tiles.Ptr(), order.Ptr(), uint32_t( n ) );

	int workers = settings.numWorkers;
	if( workers <= 0 )
	{
		workers = idMath::ClampInt( 1, 16, int( std::thread::hardware_concurrency() ) );
	}
	workers = Min( workers, n );
	d->workers = workers;

	// worker 0 is the calling thread; the others are started per batch and joined before its commit
	idList<idTerrainFoldWorker> pool;
	pool.SetNum( workers );

	terrainTile_t** tileData = d->tiles.Ptr();
	const int batchSize = Max( 1, workers * 16 );
	idList<terrainTileResult_t> results;
	results.SetNum( batchSize );

	uint32_t totalSpans = 0;
	for( int i = 0; i < n; i++ )
	{
		totalSpans += tiles[i].numSpans;
	}
	int hashSize = 1024;
	while( hashSize < int( totalSpans ) && hashSize < ( 1 << 20 ) )
	{
		hashSize <<= 1;
	}
	idHashIndex planeHash( hashSize, hashSize );
	idHashIndex cutHash( 1024, 1024 );
	idList<exact::Plane> cutPlanes;
	idList<exact::Plane> mapPlanes;
	mapPlanes.SetGranularity( 4096 );

	d->firstPrimitive = world->GetNumPrimitives();
	idList<idMapBrush*> committed;
	// every list that grows a brush or a side at a time is sized up front: idList grows by its granularity, so a list
	// appended to half a million times from a small one copies itself quadratically (58 s for 2,048 tiles before)
	const int growth = Max( 1024, int( totalSpans / 4 ) );
	committed.SetGranularity( growth );
	committed.Resize( int( totalSpans ) );
	d->provenance.SetGranularity( growth );
	d->provenance.Resize( int( totalSpans ) );
	d->firstRole.SetGranularity( growth );
	d->firstRole.Resize( int( totalSpans ) );
	d->roles.SetGranularity( growth * 5 );
	d->roles.Resize( int( totalSpans ) * 5 );
	d->tileLog.Resize( n );
	cutPlanes.SetGranularity( 4096 );
	int failedTile = -1;
	for( int first = 0; first < n && failedTile < 0; first += batchSize )
	{
		const int count = Min( batchSize, n - first );
		for( int k = 0; k < count; k++ )
		{
			terrainTileResult_t& r = results[k];
			r.tileIndex = int( order[first + k] );
			r.status = exact::OK;
			r.numDiag = 0;
			r.brushes.SetNum( 0 );
			r.provenance.SetNum( 0 );
			r.roles.SetNum( 0 );
			r.planes.SetNum( 0 );
			r.text.SetNum( 0 );
		}
		idSysInterlockedInteger next;
		terrainFoldJob_t job = { tiles.Ptr(), uint32_t( n ), &index, et::FoldParams{ uint8_t( d->xsplit ) }, tileData, results.Ptr(), count, &next, settings.selfTest };
		for( int w = 0; w < workers; w++ )
		{
			pool[w].job = &job;
		}
		{
			std::vector<std::thread> threads;
			for( int w = 1; w < Min( workers, count ); w++ )
			{
				idTerrainFoldWorker* worker = &pool[w];
				threads.emplace_back( [worker]() { worker->Run(); } );
			}
			pool[0].Run();
			for( size_t w = 0; w < threads.size(); w++ )
			{
				threads[w].join();
			}
		}
		for( int w = 0; w < workers; w++ )
		{
			pool[w].job = NULL;
		}

		// commit in order
		for( int k = 0; k < count; k++ )
		{
			terrainTileResult_t& r = results[k];
			const terrainTile_t& td = *tileData[r.tileIndex];
			if( r.status != exact::OK )
			{
				if( r.numDiag > 0 )
				{
					TerrainAddDiag( d, td.name, r.diag, "(fold)" );
				}
				else
				{
					TerrainAddFinding( d, td.name, "overflow", 0, 0, 0, int( r.status ), 0, "(fold: the core refused the tile)" );
				}
				failedTile = k;
				break;
			}
			if( settings.selfTest )
			{
				idStr why;
				const int bad = TerrainSelfTest( r, why );
				if( bad >= 0 )
				{
					const terrainProvenance_t* p = bad < r.provenance.Num() ? &r.provenance[bad] : NULL;
					TerrainAddFinding( d, td.name, "nonconforming", p ? p->spanId : 0, 0, p ? p->generation : 0, bad, 0,
									   va( "(self-test: brush %d differs from ParseValve220( WriteBrushText ): %s)", bad, why.c_str() ) );
					failedTile = k;
					break;
				}
			}
			if( r.scratch > d->scratchPeak )
			{
				d->scratchPeak = r.scratch;
			}
			// the roles in the fold's side order, which is brush after brush
			const int roleBase = d->roles.Num();
			if( roleBase + r.roles.Num() > d->roles.NumAllocated() )
			{
				d->roles.Resize( d->roles.NumAllocated() + Max( growth * 5, r.roles.Num() ) );	// xsplit 1 only: more sides than 5 a span
			}
			d->roles.SetNum( roleBase + r.roles.Num() );
			memcpy( d->roles.Ptr() + roleBase, r.roles.Ptr(), size_t( r.roles.Num() ) );
			int sideCursor = roleBase;
			for( int b = 0; b < r.brushes.Num(); b++ )
			{
				d->firstRole.Append( sideCursor );
				sideCursor += r.brushes[b]->GetNumSides();
				committed.Append( r.brushes[b] );
				d->provenance.Append( r.provenance[b] );
			}
			d->numPrimitives += r.brushes.Num();
			d->numBrushes += uint32( r.brushes.Num() );
			d->numSides += r.numSides;
			for( int p = 0; p < r.planes.Num(); p++ )
			{
				const exact::Plane& key = r.planes[p];
				const int hash = int( exact::PlaneHash( key ) & 0x7fffffff );
				int j;
				for( j = planeHash.First( hash ); j >= 0; j = planeHash.Next( j ) )
				{
					const exact::Plane& other = mapPlanes[j];
					if( other.a == key.a && other.b == key.b && other.c == key.c && other.d == key.d )
					{
						break;
					}
				}
				if( j < 0 )
				{
					planeHash.Add( hash, mapPlanes.Append( key ) );
				}
			}
			// WP2.10: the X-split's totals and the map's distinct cut keys
			d->xFaces += r.xFaces;
			d->xCrossings += r.xCrossings;
			d->xAccepted += r.xAccepted;
			d->xSkipped += r.xSkipped;
			d->xPieces += r.xPieces;
			for( int p = 0; p < r.cutPlanes.Num(); p++ )
			{
				const exact::Plane& key = r.cutPlanes[p];
				const int hash = int( exact::PlaneHash( key ) & 0x7fffffff );
				int j;
				for( j = cutHash.First( hash ); j >= 0; j = cutHash.Next( j ) )
				{
					if( TerrainPlaneEqual( cutPlanes[j], key ) )
					{
						break;
					}
				}
				if( j < 0 )
				{
					cutHash.Add( hash, cutPlanes.Append( key ) );
				}
			}
			terrainTileLog_t& log = d->tileLog.Alloc();
			log.name = td.name;
			log.textCrc = r.textCrc;
			log.brushes = uint32( r.brushes.Num() );
			log.planes = uint32( r.planes.Num() );
			r.brushes.SetNum( 0 );		// committed owns them now
		}
	}
	if( failedTile >= 0 )
	{
		// refused: nothing reaches the world
		for( int k = 0; k < results.Num(); k++ )
		{
			results[k].brushes.DeleteContents( true );
		}
		committed.DeleteContents( true );
		d->firstPrimitive = -1;
		d->numPrimitives = 0;
		d->numBrushes = d->numSides = 0;
		d->provenance.Clear();
		d->firstRole.Clear();
		d->roles.Clear();
		d->tileLog.Clear();
	}
	else
	{
		// TC7: after every authored and func_group primitive, so stock primitive numbers never move
		world->primitives.Resize( world->primitives.Num() + committed.Num() );
		for( int b = 0; b < committed.Num(); b++ )
		{
			world->AddPrimitive( committed[b] );
		}
	}
	d->numPlanes = uint32( mapPlanes.Num() );
	d->xKeys = uint32( cutPlanes.Num() );
	const int endTime = Sys_Milliseconds();
	d->foldMs = endTime - validateEnd;
	d->totalMs = endTime - startTime;
	if( d->numPrimitives == 0 )
	{
		d->firstPrimitive = -1;
	}
	return !d->refused;
}
