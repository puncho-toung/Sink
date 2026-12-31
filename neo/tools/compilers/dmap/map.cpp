/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2021 Robert Beckebans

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

#include "dmap.h"

/*

  After parsing, there will be a list of entities that each has
  a list of primitives.

  Primitives are either brushes, triangle soups, or model references.

  Curves are tesselated to triangle soups at load time, but model
  references are
  Brushes will have

	brushes, each of which has a side definition.

*/

//
// private declarations
//

//puncho start - R1.4: every slot in the brush side buffer is usable
#define BUILD_SIDE_BITS		9
#define MAX_BUILD_SIDES		( 1 << BUILD_SIDE_BITS )
//puncho end

static	int		entityPrimitive;		// to track editor brush numbers
static	int		c_numMapPatches;
static	int		c_areaportals;
static	int		c_dmapOnlyEntities;

static	uEntity_t*	uEntity;

// brushes are parsed into a temporary array of sides,
// which will have duplicates removed before the final brush is allocated
static	uBrush_t*	buildBrush;
const idMapBrush*	dmapSourceBrush;	//puncho - Phase 2C P2 (S5b): see dmap.h

/*
===========
ShareBrushLabel

WP-SL2 §2.5: formats a human-readable identity for brush warnings/errors,
naming the info_shareplace file number, chunk name, and chunk brush index for copies.
===========
*/
static idStr ShareBrushLabel( const uBrush_t* b )
{
	if( b != NULL && b->shareRecord >= 0 && dmapGlobals.dmapFile != NULL
			&& b->shareRecord < dmapGlobals.dmapFile->GetNumSharePlaces() )
	{
		const idMapSharePlace& rec = dmapGlobals.dmapFile->GetSharePlace( b->shareRecord );
		const char* cname = ( rec.chunkIndex >= 0 && rec.chunkIndex < dmapGlobals.dmapFile->GetNumShareChunks() )
							? dmapGlobals.dmapFile->GetShareChunk( rec.chunkIndex ).name.c_str()
							: "<unknown>";
		return idStr( va( "Entity %i (info_shareplace chunk '%s'), Brush %i", rec.fileNumber, cname, b->shareSource ) );
	}
	if( uEntity != NULL && uEntity->isShareChunk )
	{
		const char* cname = ( uEntity->mapEntity != NULL ) ? uEntity->mapEntity->epairs.GetString( "name", "<chunk>" ) : "<chunk>";
		return idStr( va( "ShareChunk '%s', Brush %i", cname, b ? b->brushnum : entityPrimitive ) );
	}
	return idStr( va( "Entity %i, Brush %i", b ? b->entitynum : ( dmapGlobals.numEntities - 1 ), b ? b->brushnum : entityPrimitive ) );
}


#define	NORMAL_EPSILON			0.00001f
#define	DIST_EPSILON			0.01f


/*
===========
FindFloatPlane
===========
*/
int FindFloatPlane( const idPlane& plane, bool* fixedDegeneracies )
{
	idPlane p = plane;
	bool fixed = p.FixDegeneracies( DIST_EPSILON );
	if( fixed && fixedDegeneracies )
	{
		*fixedDegeneracies = true;
	}
	return dmapGlobals.mapPlanes.FindPlane( p, NORMAL_EPSILON, DIST_EPSILON );
}

/*
===========
SetBrushContents

The contents on all sides of a brush should be the same
Sets contentsShader, contents, opaque
===========
*/
static int c_side0NonOpaque;

static void SetBrushContents( uBrush_t* b )
{
	int			contents, c2;
	side_t*		s;
	int			i;
	bool	mixed;

	s = &b->sides[0];
	contents = s->material->GetContentFlags();

	b->contentShader = s->material;
	mixed = false;

	// a brush is only opaque if all sides are opaque
	b->opaque = true;

	for( i = 1 ; i < b->numsides ; i++, s++ )
	{
		s = &b->sides[i];

		if( !s->material )
		{
			continue;
		}

		c2 = s->material->GetContentFlags();
		if( c2 != contents )
		{
			mixed = true;
			contents |= c2;
		}

		if( s->material->Coverage() != MC_OPAQUE || s->material->IsShadowProxy() )
		{
			b->opaque = false;
		}
	}

	if( b->opaque && ( b->sides[0].material->Coverage() != MC_OPAQUE || b->sides[0].material->IsShadowProxy() ) )
	{
		b->opaque = false;
		c_side0NonOpaque++;
	}

	if( contents & CONTENTS_AREAPORTAL )
	{
		c_areaportals++;
	}

	b->contents = contents;
}


//============================================================================

/*
===============
FreeBuildBrush
===============
*/
static void FreeBuildBrush()
{
	int		i;

	for( i = 0 ; i < buildBrush->numsides ; i++ )
	{
		if( buildBrush->sides[i].winding )
		{
			delete buildBrush->sides[i].winding;
		}
	}
	buildBrush->numsides = 0;
}

/*
===============
FinishBrush

Produces a final brush based on the buildBrush->sides array
and links it to the current entity
===============
*/
static uBrush_t* FinishBrush()
{
	uBrush_t*	b;
	primitive_t*	prim;

	// create windings for sides and bounds for brush
	if( !CreateBrushWindings( buildBrush ) )
	{
		// don't keep this brush
		FreeBuildBrush();
		return NULL;
	}

	if( buildBrush->contents & CONTENTS_AREAPORTAL )
	{
		if( uEntity != &dmapGlobals.uEntities[0] )
		{
			// WP-SL3: suppress warning on share chunks; their areaportals are emitted by the expanded copies in worldspawn
			if( !uEntity->isShareChunk )
			{
				// a warning, not a print: if this drops every brush of the entity, its inline
				// model is missing from the .proc and the game draws a default cube instead
				common->Warning( "Entity %i, Brush %i: areaportals only allowed in world"
								 ,  dmapGlobals.numEntities - 1, entityPrimitive );
			}
			FreeBuildBrush();
			return NULL;
		}
	}

	// keep it
	b = CopyBrush( buildBrush );

	FreeBuildBrush();

	b->entitynum = ( uEntity->isShareChunk && uEntity->mapEntity != NULL ) ? uEntity->mapEntity->GetFileNumber() : ( dmapGlobals.numEntities - 1 );
	b->brushnum = entityPrimitive;

	b->original = b;

	prim = ( primitive_t* )Mem_Alloc( sizeof( *prim ), TAG_TOOLS );
	memset( prim, 0, sizeof( *prim ) );
	prim->next = uEntity->primitives;
	uEntity->primitives = prim;

	prim->brush = b;

	return b;
}

/*
================
AdjustEntityForOrigin
================
*/
/*
static void AdjustEntityForOrigin( uEntity_t* ent )
{
	primitive_t*	prim;
	uBrush_t*	b;
	int			i;
	side_t*		s;

	for( prim = ent->primitives ; prim ; prim = prim->next )
	{
		b = prim->brush;
		if( !b )
		{
			continue;
		}
		for( i = 0; i < b->numsides; i++ )
		{
			idPlane plane;

			s = &b->sides[i];

			plane = dmapGlobals.mapPlanes[s->planenum];
			plane[3] += plane.Normal() * ent->origin;

			s->planenum = FindFloatPlane( plane );

			s->texVec.v[0][3] += DotProduct( ent->origin, s->texVec.v[0] );
			s->texVec.v[1][3] += DotProduct( ent->origin, s->texVec.v[1] );

			// remove any integral shift
			s->texVec.v[0][3] -= floor( s->texVec.v[0][3] );
			s->texVec.v[1][3] -= floor( s->texVec.v[1][3] );
		}
		CreateBrushWindings( b );
	}
}
*/

/*
=================
RemoveDuplicateBrushPlanes

Returns false if the brush has a mirrored set of planes,
meaning it encloses no volume.
Also removes planes without any normal
=================
*/
static bool RemoveDuplicateBrushPlanes( uBrush_t* b )
{
	int			i, j, k;
	side_t*		sides;

	sides = b->sides;

	for( i = 1 ; i < b->numsides ; i++ )
	{

		// check for a degenerate plane
		if( sides[i].planenum == -1 )
		{
			common->Printf( "%s: degenerate plane\n", ShareBrushLabel( b ).c_str() );
			// remove it
			for( k = i + 1 ; k < b->numsides ; k++ )
			{
				sides[k - 1] = sides[k];
			}
			b->numsides--;
			i--;
			continue;
		}

		// check for duplication and mirroring
		for( j = 0 ; j < i ; j++ )
		{
			if( sides[i].planenum == sides[j].planenum )
			{
				common->Printf( "%s: duplicate plane\n", ShareBrushLabel( b ).c_str() );
				// remove the second duplicate
				for( k = i + 1 ; k < b->numsides ; k++ )
				{
					sides[k - 1] = sides[k];
				}
				b->numsides--;
				i--;
				break;
			}

			if( sides[i].planenum == ( sides[j].planenum ^ 1 ) )
			{
				// mirror plane, brush is invalid
				common->Printf( "%s: mirrored plane\n", ShareBrushLabel( b ).c_str() );
				return false;
			}
		}
	}
	return true;
}


/*
=================
ParseBrush
=================
*/
static void ParseBrush( const idMapBrush* mapBrush, int primitiveNum )
{
	uBrush_t*	b;
	side_t*		s;
	const idMapBrushSide*	ms;
	int			i;
	bool		fixedDegeneracies = false;

	buildBrush->entitynum = ( uEntity->isShareChunk && uEntity->mapEntity != NULL ) ? uEntity->mapEntity->GetFileNumber() : ( dmapGlobals.numEntities - 1 );
	buildBrush->brushnum = entityPrimitive;
	buildBrush->shareRecord = mapBrush->GetShareRecord();
	buildBrush->shareSource = mapBrush->GetShareSource();
	//puncho start - R1.4: check before copying into the fixed side buffer
	if( mapBrush->GetNumSides() > MAX_BUILD_SIDES )
	{
		common->Error( "ParseBrush: %s has %d sides, MAX_BUILD_SIDES is %d", ShareBrushLabel( buildBrush ).c_str(), mapBrush->GetNumSides(), MAX_BUILD_SIDES );
		return;
	}
	//puncho end
	buildBrush->numsides = mapBrush->GetNumSides();
	const int brushEmissivePanel = mapBrush->epairs.GetInt( "_emissivePanel", "0" );	// 1-based func_emissive panel, 0 = world
	for( i = 0 ; i < mapBrush->GetNumSides() ; i++ )
	{
		s = &buildBrush->sides[i];
		ms = mapBrush->GetSide( i );

		memset( s, 0, sizeof( *s ) );
		s->emissivePanel = ( uint16 )brushEmissivePanel;
		s->planenum = FindFloatPlane( ms->GetPlane(), &fixedDegeneracies );
		s->material = declManager->FindMaterial( ms->GetMaterial() );

		ms->GetTextureVectors( s->texVec.v );

		// RB: Valve 220 projection support
		s->texValve220 = ( ms->GetProjectionType() == idMapBrushSide::PROJECTION_VALVE220 );

		// RB: we don't need this info if we are actually compiling maps in the original format
		// we only load this for the engine in the case we want to convert it to the Valve 220 format
		if( s->texValve220 )
		{
			//puncho start - Phase 2C P2 (S5b): the points the plane was made from (before any entity origin was subtracted)
			s->hasSourcePts = true;
			s->sourceSide = i;	// the points stay in the map brush: side_t does not grow
			//puncho end
			s->texSize = ms->GetTextureSize();

			idImage* image = s->material->GetEditorImage();
			if( image != NULL )
			{
				s->texSize.x = image->GetUploadWidth();
				s->texSize.y = image->GetUploadHeight();
			}
		}
		// RB end

		// remove any integral shift, which will help with grouping
		if( !s->texValve220 )
		{
			s->texVec.v[0][3] -= floor( s->texVec.v[0][3] );
			s->texVec.v[1][3] -= floor( s->texVec.v[1][3] );
		}
	}

	// if there are mirrored planes, the entire brush is invalid
	if( !RemoveDuplicateBrushPlanes( buildBrush ) )
	{
		return;
	}

	// get the content for the entire brush
	SetBrushContents( buildBrush );

	dmapSourceBrush = mapBrush;	//puncho - Phase 2C P2 (S5b): read by LocalSourcePlane through CreateBrushWindings
	b = FinishBrush();
	dmapSourceBrush = NULL;	//puncho - Phase 2C P2 (S5b)
	if( !b )
	{
		return;
	}

	if( fixedDegeneracies && dmapGlobals.verboseentities )
	{
		common->Warning( "%s has degenerate plane equations", ShareBrushLabel( b ).c_str() );
	}
}

/*
================
ParseSurface
================
*/
static void ParseSurface( const idMapPatch* patch, const idSurface* surface, const idMaterial* material )
{
	int				i;
	mapTri_t*		tri;
	primitive_t*		prim;

	prim = ( primitive_t* )Mem_Alloc( sizeof( *prim ), TAG_TOOLS );
	memset( prim, 0, sizeof( *prim ) );
	prim->next = uEntity->primitives;
	uEntity->primitives = prim;

	for( i = 0; i < surface->GetNumIndexes(); i += 3 )
	{
		tri = AllocTri();

		tri->v[0] = ( *surface )[surface->GetIndexes()[i + 1]];
		tri->v[1] = ( *surface )[surface->GetIndexes()[i + 2]];
		tri->v[2] = ( *surface )[surface->GetIndexes()[i + 0]];

		tri->material = material;
		tri->next = prim->curveTris;
		prim->curveTris = tri;
	}

	// set merge groups if needed, to prevent multiple sides from being
	// merged into a single surface in the case of gui shaders, mirrors, and autosprites
	const int patchEmissivePanel = patch->epairs.GetInt( "_emissivePanel", "0" );	// 1-based func_emissive panel, 0 = world
	if( material->IsDiscrete() )
	{
		if( patchEmissivePanel > 0 && material->IsEmissive() )
		{
			common->Warning( "func_emissive: discrete material '%s' cannot join an emissive panel group", material->GetName() );
		}
		for( tri = prim->curveTris ; tri ; tri = tri->next )
		{
			tri->mergeGroup = ( void* )patch;
		}
	}
	else if( patchEmissivePanel > 0 && material->IsEmissive() )
	{
		// the whole patch joins its panel's merge group so it stays a panel surface
		for( tri = prim->curveTris ; tri ; tri = tri->next )
		{
			tri->mergeGroup = &dmapGlobals.emissivePanels[ patchEmissivePanel - 1 ];
			tri->emissivePanel = patchEmissivePanel;
		}
	}
}

/*
================
ParsePatch
================
*/
static void ParsePatch( const idMapPatch* patch, int primitiveNum )
{
	const idMaterial* mat;

	if( dmapGlobals.noCurves )
	{
		return;
	}

	c_numMapPatches++;

	mat = declManager->FindMaterial( patch->GetMaterial() );

	idSurface_Patch* cp = new idSurface_Patch( *patch );

	if( patch->GetExplicitlySubdivided() )
	{
		cp->SubdivideExplicit( patch->GetHorzSubdivisions(), patch->GetVertSubdivisions(), true );
	}
	else
	{
		cp->Subdivide( DEFAULT_CURVE_MAX_ERROR, DEFAULT_CURVE_MAX_ERROR, DEFAULT_CURVE_MAX_LENGTH, true );
	}

	ParseSurface( patch, cp, mat );

	delete cp;
}


// RB begin
static int ParsePolygonMesh( const MapPolygonMesh* mesh, int primitiveNum, int numPolygons )
{
	primitive_t* prim = ( primitive_t* )Mem_Alloc( sizeof( *prim ), TAG_TOOLS );
	memset( prim, 0, sizeof( *prim ) );
	prim->next = uEntity->primitives;
	uEntity->primitives = prim;
	uEntity->hasPolyTris = true;

	const int meshEmissivePanel = mesh->epairs.GetInt( "_emissivePanel", "0" );	// 1-based func_emissive panel, 0 = world
	bool warnedDiscreteEmissive = false;	// a discrete emissive material cannot join a panel: report it once per mesh

	const idList<idDrawVert>& verts = mesh->GetDrawVerts();

	for( int i = 0; i < mesh->GetNumPolygons(); i++ )
	{
		const MapPolygon& poly = mesh->GetFace( i );

		const idMaterial* mat = declManager->FindMaterial( poly.GetMaterial() );

		const idList<int>& indexes = poly.GetIndexes();

		//idList<int> unique;
		//for( int j = 0; j < indexes.Num(); j++ )
		//{
		//	unique.AddUnique( indexes[j] );
		//}

		// FIXME: avoid triangulization and use polygons

		// TODO use WindingToTriList instead ?

		if( indexes.Num() == 3 )
		{
			// RB: glTF2 workflow insists to use triangles instead of n-gons or quads
			mapTri_t* tri = AllocTri();

			// reverse order because Doom 3 can't handle inside facing polygons for BSP building
			tri->v[0] = verts[ indexes[ 2 ] ];
			tri->v[1] = verts[ indexes[ 1 ] ];
			tri->v[2] = verts[ indexes[ 0 ] ];

#if 0
			idLib::Printf( "indices: ( %i %i %i )\n", indexes[ 0 ], indexes[ 1 ], indexes[ 2 ] );

			idLib::Printf( "verts: ( %i %i %i ) ( %i %i %i ) ( %i %i %i )\n",
						   int( tri->v[0].xyz.x ), int( tri->v[0].xyz.y ), int( tri->v[0].xyz.z ),
						   int( tri->v[1].xyz.x ), int( tri->v[1].xyz.y ), int( tri->v[1].xyz.z ),
						   int( tri->v[2].xyz.x ), int( tri->v[2].xyz.y ), int( tri->v[2].xyz.z ) );
#endif

			idPlane plane;
			plane.FromPoints( tri->v[0].xyz, tri->v[1].xyz, tri->v[2].xyz );

			bool fixedDegeneracies = false;
			tri->planeNum = FindFloatPlane( plane, &fixedDegeneracies );

			tri->polygonId = numPolygons + i;

			tri->material = mat;
			tri->next = prim->polyTris;
			prim->polyTris = tri;

			tri->originalMapMesh = mesh;

			// set merge groups if needed, to prevent multiple sides from being
			// merged into a single surface in the case of gui shaders, mirrors, and autosprites
			if( mat->IsDiscrete() )
			{
				if( meshEmissivePanel > 0 && mat->IsEmissive() && !warnedDiscreteEmissive )
				{
					common->Warning( "func_emissive: discrete material '%s' cannot join an emissive panel group", mat->GetName() );
					warnedDiscreteEmissive = true;
				}
				tri->mergeGroup = ( void* )mesh;
			}
			else if( meshEmissivePanel > 0 && mat->IsEmissive() )
			{
				// only the new tri joins the panel: the list may already hold tris of other materials
				tri->mergeGroup = &dmapGlobals.emissivePanels[ meshEmissivePanel - 1 ];
				tri->emissivePanel = meshEmissivePanel;
			}
		}
		else
		{
			for( int j = 1; j < indexes.Num() - 1; j++ )
			{
				mapTri_t* tri = AllocTri();

				tri->v[0] = verts[ indexes[ j + 1] ];
				tri->v[1] = verts[ indexes[ j + 0] ];
				tri->v[2] = verts[ indexes[ 0 ] ];

				idPlane plane;
				plane.FromPoints( tri->v[0].xyz, tri->v[1].xyz, tri->v[2].xyz );

				bool fixedDegeneracies = false;
				tri->planeNum = FindFloatPlane( plane, &fixedDegeneracies );

				tri->polygonId = numPolygons + i;

				tri->material = mat;
				tri->next = prim->polyTris;
				prim->polyTris = tri;

				tri->originalMapMesh = mesh;

				// set merge groups if needed, to prevent multiple sides from being
				// merged into a single surface in the case of gui shaders, mirrors, and autosprites
				if( mat->IsDiscrete() )
				{
					if( meshEmissivePanel > 0 && mat->IsEmissive() && !warnedDiscreteEmissive )
					{
						common->Warning( "func_emissive: discrete material '%s' cannot join an emissive panel group", mat->GetName() );
						warnedDiscreteEmissive = true;
					}
					tri->mergeGroup = ( void* )mesh;
				}
				else if( meshEmissivePanel > 0 && mat->IsEmissive() )
				{
					// only the new tri joins the panel: the list may already hold tris of other materials
					tri->mergeGroup = &dmapGlobals.emissivePanels[ meshEmissivePanel - 1 ];
					tri->emissivePanel = meshEmissivePanel;
				}
			}
		}
	}

	return mesh->GetNumPolygons();
}
// RB end

/*
================
ProcessMapEntity
================
*/
static bool	ProcessMapEntity( idMapEntity* mapEnt )
{
	idMapPrimitive*	prim;

	uEntity = &dmapGlobals.uEntities[dmapGlobals.numEntities];
	memset( uEntity, 0, sizeof( *uEntity ) );
	uEntity->mapEntity = mapEnt;
	dmapGlobals.numEntities++;

	// a map-only helper (idDeclEntityDef::IsMapOnlyClass) keeps mapEntity but gets no primitives, so nothing of it reaches the .proc
	// SJ4-A (C1-MINOR-4) / SJ4-B: func_destruct cooks its own DSTR fracture geometry from dmapFile in Destruct_CookMap, and func_fluid*
	// seeds its runtime 16u height-field liquid grid in SJ_FluidCaptureMapBrushes, so skip parsing their brushes into uEntity and strip
	// their mapEntity primitives before CM_CompileMap.
	const char* classname = mapEnt->epairs.GetString( "classname" );
	if( idDeclEntityDef::IsMapOnlyClass( classname ) || idDeclEntityDef::IsDestructClass( classname ) || idDeclEntityDef::IsFluidBrushClass( classname ) )
	{
		uEntity->dmapOnly = true;
		c_dmapOnlyEntities++;
	}

	int numPolygons = 0;

	for( entityPrimitive = 0; !uEntity->dmapOnly && entityPrimitive < mapEnt->GetNumPrimitives(); entityPrimitive++ )
	{
		prim = mapEnt->GetPrimitive( entityPrimitive );

		if( prim->GetType() == idMapPrimitive::TYPE_BRUSH )
		{
			ParseBrush( static_cast<idMapBrush*>( prim ), entityPrimitive );
		}
		else if( prim->GetType() == idMapPrimitive::TYPE_PATCH )
		{
			ParsePatch( static_cast<idMapPatch*>( prim ), entityPrimitive );
		}
		// RB begin
		else if( prim->GetType() == idMapPrimitive::TYPE_MESH )
		{
			numPolygons += ParsePolygonMesh( static_cast<MapPolygonMesh*>( prim ), entityPrimitive, numPolygons );
		}
		// RB end
	}

	// never put an origin on the world, even if the editor left one there
	if( dmapGlobals.numEntities != 1 )
	{
		uEntity->mapEntity->epairs.GetVector( "origin", "", uEntity->origin );
	}

	return true;
}

//===================================================================

#if defined( DMAP )
/*
================
idGameEdit::ParseSpawnArgsToRenderLight

parse the light parameters
this is the canonical renderLight parm parsing,
which should be used by dmap and the editor
================
*/
static void ParseSpawnArgsToRenderLight( const idDict* args, renderLight_t* renderLight )
{
	bool	gotTarget, gotUp, gotRight;
	const char*	texture;
	idVec3	color;

	memset( renderLight, 0, sizeof( *renderLight ) );

	if( !args->GetVector( "light_origin", "", renderLight->origin ) )
	{
		args->GetVector( "origin", "", renderLight->origin );
	}

	//puncho start - G3D: the emitter part of this parse mirrors the game's, idGameEdit::ParseSpawnArgsToRenderLight
	// ( d3xp/Light.cpp ); change both together. The block itself is the game's own EM_ParseFromDict
	// ( renderer/Emitter.cpp, compiled into rbdmap ). An emitter reads none of the five frustum vectors,
	// so stale ones neither reject it nor shape it
	EM_ParseFromDict( args, &renderLight->emitter );
	// TRACK J ( WP-J26 ): as the game's parse: emit_texture 1 and 2 take the "texture" material, 2 reads the texture light's keys
	const idMaterial* emitterTexture = EM_ResolveTextureMaterial( args, &renderLight->emitter );
	const bool isEmitter = EM_ShadesAsEmitter( renderLight->emitter );

	gotTarget = gotUp = gotRight = false;
	if( !isEmitter )
	{
		gotTarget = args->GetVector( "light_target", "", renderLight->target );
		gotUp = args->GetVector( "light_up", "", renderLight->up );
		gotRight = args->GetVector( "light_right", "", renderLight->right );
		args->GetVector( "light_start", "0 0 0", renderLight->start );
		if( !args->GetVector( "light_end", "", renderLight->end ) )
		{
			renderLight->end = renderLight->target;
		}
	}

	// we should have all of the target/right/up or none of them; an emitter has none
	if( ( gotTarget || gotUp || gotRight ) != ( gotTarget && gotUp && gotRight ) )
	{
		idLib::Printf( "Light at (%f,%f,%f) has bad target info\n",
					   renderLight->origin[0], renderLight->origin[1], renderLight->origin[2] );
		return;
	}
	//puncho end

	if( !gotTarget )
	{
		renderLight->pointLight = true;

		//puncho - an emitter reads light_radius and light_center in its branch below, as the game's parse does
		if( !isEmitter )
		{
			// allow an optional relative center of light and shadow offset
			args->GetVector( "light_center", "0 0 0", renderLight->lightCenter );

			// create a point light
			if( !args->GetVector( "light_radius", "300 300 300", renderLight->lightRadius ) )
			{
				float radius;

				args->GetFloat( "light", "300", radius );
				renderLight->lightRadius[0] = renderLight->lightRadius[1] = renderLight->lightRadius[2] = radius;
			}
		}
	}

	// get the rotation matrix in either full form, or single angle form
	idAngles angles;
	idMat3 mat;
	if( !args->GetMatrix( "light_rotation", "1 0 0 0 1 0 0 0 1", mat ) )
	{
		if( !args->GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", mat ) )
		{
			// RB: light_angles is specific for lights that have been modified by the editLights command
			// these lights have a static model and are not proper grouped using func_group
			if( args->GetAngles( "light_angles", "0 0 0", angles ) )
			{
				angles[ 0 ] = idMath::AngleNormalize360( angles[ 0 ] );
				angles[ 1 ] = idMath::AngleNormalize360( angles[ 1 ] );
				angles[ 2 ] = idMath::AngleNormalize360( angles[ 2 ] );

				mat = angles.ToMat3();
			}
			// RB: TrenchBroom interop
			// support "angles" like in Quake 3
			else if( args->GetAngles( "angles", "0 0 0", angles ) )
			{
				angles[ 0 ] = idMath::AngleNormalize360( angles[ 0 ] );
				angles[ 1 ] = idMath::AngleNormalize360( angles[ 1 ] );
				angles[ 2 ] = idMath::AngleNormalize360( angles[ 2 ] );

				mat = angles.ToMat3();
			}
			else
			{
				args->GetFloat( "angle", "0", angles[ 1 ] );
				angles[ 0 ] = 0;
				angles[ 1 ] = idMath::AngleNormalize360( angles[ 1 ] );
				angles[ 2 ] = 0;
				mat = angles.ToMat3();
			}
		}
	}

	// fix degenerate identity matrices
	mat[0].FixDegenerateNormal();
	mat[1].FixDegenerateNormal();
	mat[2].FixDegenerateNormal();

	renderLight->axis = mat;

	// check for other attributes
	args->GetVector( "_color", "1 1 1", color );
	renderLight->shaderParms[ SHADERPARM_RED ]		= color[0];
	renderLight->shaderParms[ SHADERPARM_GREEN ]	= color[1];
	renderLight->shaderParms[ SHADERPARM_BLUE ]		= color[2];
	args->GetFloat( "shaderParm3", "1", renderLight->shaderParms[ SHADERPARM_TIMESCALE ] );
	if( !args->GetFloat( "shaderParm4", "0", renderLight->shaderParms[ SHADERPARM_TIMEOFFSET ] ) )
	{
		// offset the start time of the shader to sync it to the game time
		renderLight->shaderParms[ SHADERPARM_TIMEOFFSET ] = 0; //-MS2SEC( gameLocal.time );
	}

	args->GetFloat( "shaderParm5", "0", renderLight->shaderParms[5] );
	args->GetFloat( "shaderParm6", "0", renderLight->shaderParms[6] );
	args->GetFloat( "shaderParm7", "0", renderLight->shaderParms[ SHADERPARM_MODE ] );
	args->GetBool( "noshadows", "0", renderLight->noShadows );
	args->GetBool( "nospecular", "0", renderLight->noSpecular );
	//puncho start - G3D: as the game's parse, an emitter reads neither parallel nor texture; its shape
	// sets the one and its material is fixed below
	if( !isEmitter )
	{
		args->GetBool( "parallel", "0", renderLight->parallel );

		// TRACK J ( WP-J26, Carbon's review 4 and 6 ): at emit_texture 2 as the game's parse: the material EM_ResolveTextureMaterial found,
		// or the light kind's default where the name does not resolve
		if( EM_TakesLightTexture( renderLight->emitter ) )
		{
			renderLight->shader = ( emitterTexture != NULL ) ? emitterTexture : declManager->FindMaterial( renderLight->pointLight ? "lights/defaultPointLight" : "lights/defaultProjectedLight" );
		}
		else
		{
			args->GetString( "texture", "lights/squarelight1", &texture );

			// allow this to be NULL
			renderLight->shader = declManager->FindMaterial( texture, false );
		}
		// TRACK J end
	}
	else
	{
		renderLight->shader = ( emitterTexture != NULL ) ? emitterTexture : declManager->FindMaterial( "lights/defaultPointLight", false );		// TRACK J ( WP-J26 ): emit_texture 1, as the game's parse

		// R_DeriveLightData ( renderlight.cpp ) builds a spot's cone from the range and the block
		idVec3 radius;
		args->GetVector( "light_radius", "300 300 300", radius );
		radius.x = Max( radius.x, 1.0f );
		radius.y = Max( radius.y, 1.0f );
		radius.z = Max( radius.z, 1.0f );

		if( renderLight->emitter.shape == EM_SPOT )
		{
			const float range = EM_Range( radius );
			renderLight->pointLight = false;
			renderLight->parallel = false;
			renderLight->lightRadius.Set( range, range, range );
			renderLight->lightCenter.Zero();
		}
		else
		{
			// omni: a point box, light_center moves the bulb; sun: a parallel box, light_center points at the sun
			renderLight->pointLight = true;
			renderLight->parallel = ( renderLight->emitter.shape == EM_SUN );
			renderLight->lightRadius = radius;
			args->GetVector( "light_center", "0 0 0", renderLight->lightCenter );
		}
	}
	//puncho end
}
#endif

/*
==============
CreateMapLight
==============
*/
static void CreateMapLight( const idMapEntity* mapEnt )
{
	mapLight_t*	light;
	bool	dynamic;

	// designers can add the "noPrelight" flag to signal that
	// the lights will move around, so we don't want
	// to bother chopping up the surfaces under it or creating
	// shadow volumes
	mapEnt->epairs.GetBool( "noPrelight", "0", dynamic );
	if( dynamic )
	{
		return;
	}

	light = new mapLight_t;

	// parse parms exactly as the game do
	// use the game's epair parsing code so
	// we can use the same renderLight generation
#if defined( DMAP )
	ParseSpawnArgsToRenderLight( &mapEnt->epairs, &light->def.parms );
#else
	gameEdit->ParseSpawnArgsToRenderLight( &mapEnt->epairs, &light->def.parms );
#endif

	R_DeriveLightData( &light->def );

	// RB begin
	idRenderMatrix::GetFrustumPlanes( light->frustumPlanes, light->def.baseLightProject, true, true );

	// the DOOM 3 frustum planes point outside the frustum
	for( int i = 0; i < 6; i++ )
	{
		light->frustumPlanes[i] = -light->frustumPlanes[i];
	}
	// RB end

#if 0
	// use the renderer code to get the bounding planes for the light
	// based on all the parameters
	R_RenderLightFrustum( light->parms, light->frustum );
	light->lightShader = light->parms.shader;
#endif

	dmapGlobals.mapLights.Append( light );

}

/*
==============
CreateMapLights

==============
*/
static void CreateMapLights( const idMapFile* dmapFile )
{
	int		i;
	const idMapEntity* mapEnt;
	const char*	value;

	for( i = 0 ; i < dmapFile->GetNumEntities() ; i++ )
	{
		mapEnt = dmapFile->GetEntity( i );
		mapEnt->epairs.GetString( "classname", "", &value );
		if( !idStr::Icmp( value, "light" ) )
		{
			CreateMapLight( mapEnt );
		}

	}

}

//puncho start - Phase 2C 2C-2 (WP2.6)
idCVar dmap_terrainSelfTest( "dmap_terrainSelfTest", "0", CVAR_TOOL | CVAR_BOOL, "Phase 2C terrain: check every folded tile's brushes against the parse of its own Valve 220 text, bit for bit (TC7); a difference refuses the map" );
idCVar dmap_terrainWorkers( "dmap_terrainWorkers", "0", CVAR_TOOL | CVAR_INTEGER, "Phase 2C terrain: worker threads of the fold, 0 = the logical cores (at most 16); changes no output", 0.0f, 64.0f );

/*
================
Dmap_TerrainReport

After a parse with the fold: the .terrainlog beside the map (save path; dmap only), the fold line, and on a refusal the
findings, one per line, then ERROR: refused: terrain <n> (TC11), which ends the compile with exit 1 before any output
================
*/
void Dmap_TerrainReport( const idMapFile* mapFile, bool writeLog )
{
	const idMapTerrain* terrain = mapFile ? mapFile->GetTerrain() : NULL;
	if( terrain == NULL )
	{
		return;
	}
	if( writeLog )
	{
		terrain->WriteLog( mapFile->GetName(), mapFile->GetGeometryCRC() );
	}
	if( terrain->IsRefused() )
	{
		terrain->PrintFindings( false );
		common->Error( "refused: terrain %d", terrain->GetNumFindings() );
	}
	common->Printf( "terrain: %s\n", terrain->GetFoldLine().c_str() );
}
//puncho end

/*
================
LoadDMapFile
================
*/
bool LoadDMapFile( const char* filename )
{
	primitive_t*	prim;
	idBounds	mapBounds;
	int			brushes, triSurfs;
	int			i;
	int			size;

	common->Printf( "--- LoadDMapFile ---\n" );
	common->Printf( "loading %s\n", filename );

	// load and parse the map file into canonical form
	dmapGlobals.dmapFile = new idMapFile();
	//puncho start - Phase 2C 2C-2 (WP2.6, TC7): dmap folds; the cm build below gets the folded map
	terrainFoldSettings_t terrainSettings;
	terrainSettings.materialTest = CM_TerrainMaterialTest;
	terrainSettings.selfTest = dmap_terrainSelfTest.GetBool();
	terrainSettings.numWorkers = dmap_terrainWorkers.GetInteger();
	dmapGlobals.dmapFile->SetFoldTerrain( true, &terrainSettings );
	//puncho end
	// WP-SL2 / WP-SL3: expand sharelocked placements into worldspawn when dmap_shareExpand > 0
	if( dmap_shareExpand.GetInteger() > 0 )
	{
		dmapGlobals.dmapFile->SetExpandShare( true );
	}
	if( !dmapGlobals.dmapFile->Parse( filename ) )
	{
		delete dmapGlobals.dmapFile;
		dmapGlobals.dmapFile = NULL;
		common->Warning( "Couldn't load map file: '%s'", filename );
		return false;
	}
	if( dmapGlobals.dmapFile->HasShareErrors() )
	{
		const idStrList& errs = dmapGlobals.dmapFile->GetShareErrors();
		for( int e = 0; e < errs.Num(); e++ )
		{
			common->Warning( "dmap share error: %s", errs[e].c_str() );
		}
		delete dmapGlobals.dmapFile;
		dmapGlobals.dmapFile = NULL;
		dmapGlobals.loadRefused = true;
		return false;
	}
	if( dmapGlobals.dmapFile->GetNumSharePlaces() > 0 && dmap_shareExpand.GetInteger() == 0 )
	{
		common->Warning( "dmap: dmap_shareExpand 0 refuses maps with %d sharelocked placements", dmapGlobals.dmapFile->GetNumSharePlaces() );
		delete dmapGlobals.dmapFile;
		dmapGlobals.dmapFile = NULL;
		dmapGlobals.loadRefused = true;
		return false;
	}
	// WP-SL3 (Fable m8): reject func_sharechunk names that collide with _area<N> or any entity name/model in the .proc namespace
	if( dmapGlobals.dmapFile->GetNumShareChunks() > 0 )
	{
		for( int c = 0; c < dmapGlobals.dmapFile->GetNumShareChunks(); c++ )
		{
			const idMapShareChunk& mc = dmapGlobals.dmapFile->GetShareChunk( c );
			bool collides = ( idStr::Icmpn( mc.name.c_str(), "_area", 5 ) == 0 );
			for( int e = 1; !collides && e < dmapGlobals.dmapFile->GetNumEntities(); e++ )
			{
				const idMapEntity* me = dmapGlobals.dmapFile->GetEntity( e );
				if( me != NULL &&
					( idStr::Icmp( me->epairs.GetString( "name" ), mc.name.c_str() ) == 0 ||
					  idStr::Icmp( me->epairs.GetString( "model" ), mc.name.c_str() ) == 0 ) )
				{
					collides = true;
				}
			}
			if( collides )
			{
				common->Warning( "dmap share error: func_sharechunk '%s' (entity %d) collides with _area<N> or another entity model name",
								 mc.name.c_str(), mc.fileNumber );
				delete dmapGlobals.dmapFile;
				dmapGlobals.dmapFile = NULL;
				dmapGlobals.loadRefused = true;
				return false;
			}
		}
	}
	Dmap_TerrainReport( dmapGlobals.dmapFile, true );	//puncho - Phase 2C 2C-2 (WP2.6)

	dmapGlobals.mapPlanes.Clear();
	dmapGlobals.mapPlanes.SetGranularity( 1024 );

	// process the canonical form into utility form
	dmapGlobals.numEntities = 0;
	c_numMapPatches = 0;
	c_areaportals = 0;
	c_side0NonOpaque = 0;
	c_dmapOnlyEntities = 0;
	dmapGlobals.emissivePanels.Clear();
	dmapGlobals.decalProjs.Clear();
	dmapGlobals.destructObjects.Clear();

	size = dmapGlobals.dmapFile->GetNumEntities() * sizeof( dmapGlobals.uEntities[0] );
	dmapGlobals.uEntities = ( uEntity_t* )Mem_Alloc( size, TAG_TOOLS );
	memset( dmapGlobals.uEntities, 0, size );

	// allocate a very large temporary brush for building
	// the brushes as they are loaded
	buildBrush = AllocBrush( MAX_BUILD_SIDES );

	// fold every func_emissive panel into worldspawn before any entity is processed, so its
	// brushes, patches and meshes compile as world geometry. Each panel keeps a record (name,
	// geometry CRC taken before the fold) and stamps its primitives with a 1-based panel id that
	// ParseBrush/ParseSurface/ParsePolygonMesh read back to tag their triangles. No panels are
	// added after this loop, so &emissivePanels[i] stays fixed for the rest of dmap.
	{
		idMapEntity* worldEnt = dmapGlobals.dmapFile->GetEntity( 0 );
		for( i = 1 ; i < dmapGlobals.dmapFile->GetNumEntities() ; i++ )
		{
			idMapEntity* mapEnt = dmapGlobals.dmapFile->GetEntity( i );
			if( idStr::Icmp( mapEnt->epairs.GetString( "classname" ), "func_emissive" ) != 0 )
			{
				continue;
			}
			if( mapEnt->GetNumPrimitives() <= 0 )
			{
				continue;
			}
			if( mapEnt->epairs.GetVector( "origin", "0 0 0" ) != vec3_zero )
			{
				common->Warning( "func_emissive '%s' has an 'origin' key; panel primitives use world coordinates", mapEnt->epairs.GetString( "name", "" ) );
			}
			const uint32 crc = mapEnt->GetEmissivePanelCRC();	// MUST take CRC BEFORE moving!
			const int panelIdx = dmapGlobals.emissivePanels.Num();
			dmapEmissivePanel_t& panel = dmapGlobals.emissivePanels.Alloc();
			panel.name = mapEnt->epairs.GetString( "name", "" );
			panel.geometryCRC = crc;
			const int panelId = panelIdx + 1;	// 1-based!
			for( int p = 0; p < mapEnt->GetNumPrimitives(); p++ )
			{
				mapEnt->GetPrimitive( p )->epairs.SetInt( "_emissivePanel", panelId );
			}
			mapEnt->MovePrimitivesTo( worldEnt );
		}
	}

	for( i = 0 ; i < dmapGlobals.dmapFile->GetNumEntities() ; i++ )
	{
		ProcessMapEntity( dmapGlobals.dmapFile->GetEntity( i ) );
	}

	// WP-SL3: warn on unused sharelocked chunks and build separate chunk uEntity_t list when dmap_shareExpand == 1.
	// Keeping chunk entities outside uEntities[] preserves dmapGlobals.numEntities == dmapFile->GetNumEntities() (AcousticStageA).
	dmapGlobals.shareChunks.Clear();
	dmapGlobals.sharePlaces.Clear();
	dmapGlobals.shareAreaBounds.Clear();
	{
		const int numMapChunks = dmapGlobals.dmapFile->GetNumShareChunks();
		const int numMapPlaces = dmapGlobals.dmapFile->GetNumSharePlaces();
		if( numMapChunks > 0 )
		{
			idList<int> refCounts;
			refCounts.SetNum( numMapChunks );
			for( int c = 0; c < numMapChunks; c++ )
			{
				refCounts[c] = 0;
			}
			for( int r = 0; r < numMapPlaces; r++ )
			{
				const idMapSharePlace& rec = dmapGlobals.dmapFile->GetSharePlace( r );
				if( ( rec.flags & 1u ) == 0 && rec.chunkIndex >= 0 && rec.chunkIndex < numMapChunks )
				{
					refCounts[rec.chunkIndex]++;
				}
			}

			idList<int> mapChunkToCompiled;
			mapChunkToCompiled.SetNum( numMapChunks );
			int numReferenced = 0;
			for( int c = 0; c < numMapChunks; c++ )
			{
				if( refCounts[c] == 0 )
				{
					const idMapShareChunk& mc = dmapGlobals.dmapFile->GetShareChunk( c );
					common->Warning( "func_sharechunk '%s' (entity %d): unused (0 placements), nothing compiled",
									 mc.name.c_str(), mc.fileNumber );
					mapChunkToCompiled[c] = -1;
				}
				else
				{
					mapChunkToCompiled[c] = numReferenced++;
				}
			}

			if( dmap_shareExpand.GetInteger() == 1 && numMapPlaces > 0 && numReferenced > 0 )
			{
				dmapGlobals.shareChunks.SetNum( numReferenced );
				for( int c = 0; c < numMapChunks; c++ )
				{
					const int dstIdx = mapChunkToCompiled[c];
					if( dstIdx < 0 )
					{
						continue;
					}
					const idMapShareChunk& mc = dmapGlobals.dmapFile->GetShareChunk( c );
					dmapShareChunk_t& sc = dmapGlobals.shareChunks[dstIdx];
					sc.chunkIndex = c;
					sc.name = mc.name;
					memset( &sc.entity, 0, sizeof( sc.entity ) );
					sc.entity.mapEntity = mc.entity;
					sc.entity.isShareChunk = true;
					sc.numPlaces = 0;
					sc.numNoArea = 0;
					sc.numSingleArea = 0;
					sc.numStraddle = 0;
					sc.numEmittedInWorld = 0;
					sc.hasDrawnGeometry = false;
					sc.numOutSurfaces = 0;
					sc.numOutTris = 0;

					if( mc.entity != NULL )
					{
						if( mc.entity->epairs.GetVector( "origin", "0 0 0" ) != vec3_zero )
						{
							common->Warning( "func_sharechunk '%s' (entity %d) has non-zero 'origin'; chunk geometry is compiled in chunk-local coordinates",
											 mc.name.c_str(), mc.fileNumber );
						}
						uEntity = &sc.entity;
						for( entityPrimitive = 0; entityPrimitive < mc.entity->GetNumPrimitives(); entityPrimitive++ )
						{
							idMapPrimitive* cprim = mc.entity->GetPrimitive( entityPrimitive );
							if( cprim->GetType() == idMapPrimitive::TYPE_BRUSH )
							{
								ParseBrush( static_cast<idMapBrush*>( cprim ), entityPrimitive );
							}
						}
					}
				}
				uEntity = NULL;

				dmapGlobals.sharePlaces.SetNum( numMapPlaces );
				for( int r = 0; r < numMapPlaces; r++ )
				{
					const idMapSharePlace& src = dmapGlobals.dmapFile->GetSharePlace( r );
					dmapSharePlace_t& dst = dmapGlobals.sharePlaces[r];
					dst.chunkIndex = ( src.chunkIndex >= 0 && src.chunkIndex < numMapChunks ) ? mapChunkToCompiled[src.chunkIndex] : -1;
					dst.flags = 0;
					dst.areaNum = -1;
					memcpy( dst.origin, src.origin, sizeof( dst.origin ) );
					memcpy( dst.rotation, src.rotation, sizeof( dst.rotation ) );
					if( dst.chunkIndex >= 0 && dst.chunkIndex < dmapGlobals.shareChunks.Num() )
					{
						dmapGlobals.shareChunks[dst.chunkIndex].numPlaces++;
					}
				}
			}
		}
	}

	CreateMapLights( dmapGlobals.dmapFile );

	Destruct_CookMap( dmapGlobals.dmapFile, dmapGlobals.destructObjects );
	if( dmapGlobals.destructObjects.Num() > 0 )
	{
		common->Printf( "%5i func_destruct objects cooked\n", dmapGlobals.destructObjects.Num() );
	}

	brushes = 0;
	triSurfs = 0;

	mapBounds.Clear();
	for( prim = dmapGlobals.uEntities[0].primitives ; prim ; prim = prim->next )
	{
		if( prim->brush )
		{
			brushes++;
			mapBounds.AddBounds( prim->brush->bounds );
		}
		else if( prim->curveTris )
		{
			triSurfs++;
		}
		// RB begin
		else if( prim->polyTris )
		{
			for( mapTri_t* tri = prim->polyTris ; tri ; tri = tri->next )
			{
				mapBounds.AddPoint( tri->v[0].xyz );
				mapBounds.AddPoint( tri->v[1].xyz );
				mapBounds.AddPoint( tri->v[2].xyz );
			}

			triSurfs++;
		}
		// RB end
	}

	common->Printf( "%5i total world brushes\n", brushes );
	common->Printf( "%5i brushes made non-opaque by side 0\n", c_side0NonOpaque );
	common->Printf( "%5i total world triSurfs\n", triSurfs );
	common->Printf( "%5i patches\n", c_numMapPatches );
	common->Printf( "%5i entities\n", dmapGlobals.numEntities );
	common->Printf( "%5i map-only entities\n", c_dmapOnlyEntities );
	common->Printf( "%5i planes\n", dmapGlobals.mapPlanes.Num() );
	common->Printf( "%5i areaportals\n", c_areaportals );
	common->Printf( "size: %5.0f,%5.0f,%5.0f to %5.0f,%5.0f,%5.0f\n", mapBounds[0][0], mapBounds[0][1], mapBounds[0][2],
					mapBounds[1][0], mapBounds[1][1], mapBounds[1][2] );

	return true;
}

/*
================
FreeOptimizeGroupList
================
*/
void FreeOptimizeGroupList( optimizeGroup_t* groups )
{
	optimizeGroup_t*	next;

	for( ; groups ; groups = next )
	{
		next = groups->nextGroup;
		FreeTriList( groups->triList );
		Mem_Free( groups );
	}
}

/*
================
FreeDMapFile
================
*/
void FreeDMapFile()
{
	int		i, j;

	FreeBrush( buildBrush );
	buildBrush = NULL;

	// free the entities and brushes
	for( i = 0 ; i < dmapGlobals.numEntities ; i++ )
	{
		uEntity_t*	ent;
		primitive_t*	prim, *nextPrim;

		ent = &dmapGlobals.uEntities[i];

		FreeTree( ent->tree );

		// free primitives
		for( prim = ent->primitives ; prim ; prim = nextPrim )
		{
			nextPrim = prim->next;

			if( prim->brush )
			{
				FreeBrush( prim->brush );
			}

			if( prim->curveTris )
			{
				FreeTriList( prim->curveTris );
			}

			if( prim->polyTris )
			{
				FreeTriList( prim->polyTris );
			}

			Mem_Free( prim );
		}

		// free area surfaces
		if( ent->areas )
		{
			for( j = 0 ; j < ent->numAreas ; j++ )
			{
				uArea_t*	area;

				area = &ent->areas[j];
				FreeOptimizeGroupList( area->groups );

			}
			Mem_Free( ent->areas );
		}
	}

	Mem_Free( dmapGlobals.uEntities );

	dmapGlobals.numEntities = 0;

	// WP-SL3: free sharelocked chunk trees, primitives, and area groups (mapEntity belongs to idMapFile)
	for( i = 0; i < dmapGlobals.shareChunks.Num(); i++ )
	{
		uEntity_t* ent = &dmapGlobals.shareChunks[i].entity;
		FreeTree( ent->tree );
		ent->tree = NULL;

		primitive_t* prim, *nextPrim;
		for( prim = ent->primitives; prim; prim = nextPrim )
		{
			nextPrim = prim->next;
			if( prim->brush )
			{
				FreeBrush( prim->brush );
			}
			if( prim->curveTris )
			{
				FreeTriList( prim->curveTris );
			}
			if( prim->polyTris )
			{
				FreeTriList( prim->polyTris );
			}
			Mem_Free( prim );
		}
		ent->primitives = NULL;

		if( ent->areas )
		{
			for( j = 0; j < ent->numAreas; j++ )
			{
				FreeOptimizeGroupList( ent->areas[j].groups );
			}
			Mem_Free( ent->areas );
			ent->areas = NULL;
		}
		ent->numAreas = 0;
	}
	dmapGlobals.shareChunks.Clear();
	dmapGlobals.sharePlaces.Clear();
	dmapGlobals.shareAreaBounds.Clear();

	// free the map lights
	for( i = 0; i < dmapGlobals.mapLights.Num(); i++ )
	{
		R_FreeLightDefDerivedData( &dmapGlobals.mapLights[i]->def );
	}
	dmapGlobals.mapLights.DeleteContents( true );

	dmapGlobals.emissivePanels.Clear();
	dmapGlobals.decalProjs.Clear();
	dmapGlobals.destructObjects.Clear();
}
