/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015-2024 Robert Beckebans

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

#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
extern idCVar r_bakeStaleGuard;
#include "Model_local.h"
#include "ProcCooker.h"
#include "DestructCooker.h"
#include "../idlib/MapFile.h"
#include "../framework/BinaryContainer.h"
#include "../framework/Prefetch.h"
#include "../sound/snd_acousticfile.h"	//puncho - SB1b (R-SB1b-31): the SndStructure* helpers

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

extern idCVar dmap_phaseTimes; //puncho - TC0

// WP-SL5: brush sharelocks runtime stamping CVar & command
idCVar r_shareStamp( "r_shareStamp", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_INIT,
					 "WP-SL5: stamp shared copies into area models at load (0 = skip for testing)" );

CONSOLE_COMMAND( r_shareInfo, "WP-SL5: print per-area stamped sharelock copies, surfaces, vertices, and bytes", NULL )
{
	( void )args;
	const idRenderWorldLocal* world = tr.primaryWorld;
	if( world == NULL )
	{
		common->Printf( "r_shareInfo: no active primaryWorld\n" );
		return;
	}
	common->Printf( "r_shareInfo: map='%s' stamped=%i r_shareStamp=%i chunks=%i places=%i areaBounds=%i\n",
					world->mapName.c_str(), world->shareStamped ? 1 : 0, r_shareStamp.GetBool() ? 1 : 0,
					world->shareChunks.Num(), world->sharePlaces.Num(), world->shareAreaBounds.Num() );
	for( int i = 0; i < world->shareAreaStats.Num(); ++i )
	{
		const idRenderWorldLocal::shareAreaStats_t& st = world->shareAreaStats[ i ];
		common->Printf( "  area %3i: copies=%5i surfaces=%4i verts=%7i indexes=%8i bytes=%zu (%.2f KB)\n",
						st.areaNum, st.copies, st.surfaces, st.verts, st.indexes,
						st.bytes, ( double )st.bytes / 1024.0 );
	}
	common->Printf( "  total: copies=%i surfaces=%i verts=%i bytes=%zu (%.2f MB)\n",
					world->shareStampedCopies, world->shareStampedSurfaces, world->shareStampedVerts,
					world->shareStampedBytes, ( double )world->shareStampedBytes / ( 1024.0 * 1024.0 ) );
}


/*
================
idRenderWorldLocal::FreeWorld
================
*/
void idRenderWorldLocal::FreeWorld()
{
#if !defined( DMAP )
	backEnd.SsrRtInvalidateWorld( this );
#endif
	// SJ4-A (C1-MAJOR-3): clear loaded BPRC 'DSTR' cache when freeing a map world
	// (skip empty/GUI preview worlds, external bridges, and non-primary verification worlds).
	if( mapName.Length() > 0 && mapName != "<FREED>" && !isExternalBridge &&
		( tr.primaryWorld == NULL || tr.primaryWorld == this ) )
	{
		Destruct_ClearLoadedBprocObjects();
	}
	// this will free all the lightDefs and entityDefs
	FreeDefs();
	tightSpotBoundsState = -1;
	lightGridHasBakedFile = false;
	lightGridEmissiveProxiesBaked = false;
	loadedLightGridHasMapCRC = false;
	loadedLightGridMapCRC = 0;
	loadedLightGridSourceVersion = 0;
	emissiveProxyBakeOverride = false;
	isExternalBridge = false;

	// ---- TRACK J ( WP-J29 ): the light sets and their live atlases, before the areas go ----
	extern void R_LightSetsFree( idRenderWorldLocal* world );
	R_LightSetsFree( this );
	// ---- END TRACK J ----

	// ---- WP-RR11: sparse world-space splat atlas ----
	extern void R_WorldSplatsFree( idRenderWorldLocal* world );
	R_WorldSplatsFree( this );
	// ---- END WP-RR11 ----

	// free all the portals and check light/model references
	for( int i = 0; i < numPortalAreas; i++ )
	{
		portalArea_t*	area;
		portal_t*		portal, *nextPortal;

		area = &portalAreas[i];
		for( portal = area->portals; portal; portal = nextPortal )
		{
			nextPortal = portal->next;
			delete portal->w;
			R_StaticFree( portal );
		}

		// SRS - release the lightGridPoints idList or it will leak
		area->lightGrid.lightGridPoints.Clear();

		// there shouldn't be any remaining lightRefs or entityRefs
		if( area->lightRefs.areaNext != &area->lightRefs )
		{
			common->Error( "FreeWorld: unexpected remaining lightRefs" );
		}
		if( area->entityRefs.areaNext != &area->entityRefs )
		{
			common->Error( "FreeWorld: unexpected remaining entityRefs" );
		}
		FreeAreaEntityPack( area );
	}

	if( portalAreas )
	{
		R_StaticFree( portalAreas );
		portalAreas = NULL;
		numPortalAreas = 0;
		R_StaticFree( areaScreenRect );
		areaScreenRect = NULL;
	}

	if( doublePortals )
	{
		R_StaticFree( doublePortals );
		doublePortals = NULL;
		numInterAreaPortals = 0;
	}

	if( areaNodes )
	{
		R_StaticFree( areaNodes );
		areaNodes = NULL;
		numAreaNodes = 0;	//puncho - SB1b (R-SB1b-31): ClearWorld's dummy node stays uncounted, so GetMapCompileId gives 0
	}

	// free all the inline idRenderModels
	for( int i = 0; i < localModels.Num(); i++ )
	{
		renderModelManager->RemoveModel( localModels[i] );
		delete localModels[i];
	}
	localModels.Clear();
	FreeBprocOwned();

	// the chunk origins outlive FreeDefs, which the retain path runs, but not the map
	areaChunks.Clear();
	emissivePanels.Clear();
	areaSurfaceToPanel.Clear();
	decalProjs.Clear();
	decalProjRuntimes.Clear();
	areaSurfaceToDecalProj.Clear();
	causticSurfaces.Clear();
	shareChunks.Clear();
	sharePlaces.Clear();
	shareAreaBounds.Clear();
	shareAreaStats.Clear();
	shareStamped = false;
	shareStampedCopies = 0;
	shareStampedSurfaces = 0;
	shareStampedVerts = 0;
	shareStampedBytes = 0;

	areaReferenceAllocator.Shutdown();
	interactionAllocator.Shutdown();

	mapName = "<FREED>";
}

/*
================
idRenderWorldLocal::TouchWorldModels
================
*/
void idRenderWorldLocal::TouchWorldModels()
{
	for( int i = 0; i < localModels.Num(); i++ )
	{
		renderModelManager->CheckModel( localModels[i]->Name() );
	}
}

/*
================
idRenderWorldLocal::ReadBinaryShadowModel
================
*/
idRenderModel* idRenderWorldLocal::ReadBinaryModel( idFile* fileIn )
{
	idStrStatic< MAX_OSPATH > name;
	fileIn->ReadString( name );
	idRenderModel* model = renderModelManager->AllocModel();
	model->InitEmpty( name );

	// RB: declSourceTimeStamp is not important here
	if( model->LoadBinaryModel( fileIn, mapTimeStamp, 0 ) )
	{
		return model;
	}
	renderModelManager->FreeModel( model );
	return NULL;
}

extern idCVar binaryLoadRenderModels;

/*
================
idRenderWorldLocal::SetAreaChunk

The last model named _area<N> wins and overwrites the entry: dmap writes the entity
models before the world's area models (WriteOutputFile walks the entities from last to
first), so when a mapper's entity is named like an area, the world area arrives later
and must replace the entry. Such an impostor model is still moved by its own chunk
origin, which is zero for a model whose local bounds center lies within half a snap of
its entity origin. Stores nothing and returns when areaNum is negative, or PROC_MAX_AREA_CHUNKS
or more; areas the list grows past get origin 0, cleared bounds and valid false
until their own model arrives; AddWorldModelEntities errors on an area whose chunk is
not valid.
================
*/
void idRenderWorldLocal::SetAreaChunk( int areaNum, const idVec3& origin, const idBounds& absBounds )
{
	if( areaNum < 0 || areaNum >= PROC_MAX_AREA_CHUNKS )
	{
		return;
	}

	if( areaNum >= areaChunks.Num() )
	{
		areaChunk_t freeChunk;
		freeChunk.origin.Zero();
		freeChunk.absBounds.Clear();
		freeChunk.valid = false;
		areaChunks.AssureSize( areaNum + 1, freeChunk );
	}

	areaChunk_t& chunk = areaChunks[areaNum];
	chunk.origin = origin;
	chunk.absBounds = absBounds;
	chunk.valid = true;
}

static void ParseRawProcModel( idLexer* src, const int procVersion, procRawModelInput_t& rawModel )
{
	idToken token;

	src->ExpectTokenString( "{" );

	// parse the name
	src->ExpectAnyToken( &token );

	rawModel = procRawModelInput_t{};
	rawModel.name = token.c_str();

	const int numSurfaces = src->ParseInt();
	if( numSurfaces < 0 )
	{
		src->Error( "R_ParseModel: bad numSurfaces" );
	}

	rawModel.surfaces.resize( ( size_t )numSurfaces );
	for( int i = 0; i < numSurfaces; i++ )
	{
		src->ExpectTokenString( "{" );
		src->ExpectAnyToken( &token );

		procRawSurfaceInput_t& rs = rawModel.surfaces[ ( size_t )i ];
		rs.materialName = token.c_str();
		rs.numVerts = src->ParseInt();
		rs.numIndexes = src->ParseInt();
		if( rs.numVerts < 0 || rs.numIndexes < 0 || ( rs.numIndexes % 3 ) != 0 )
		{
			src->Error( "idRenderWorldLocal::ParseModel: model '%s' surface %i '%s': bad counts (%i verts, %i indexes)",
						rawModel.name.c_str(), i, rs.materialName.c_str(), rs.numVerts, rs.numIndexes );
		}

		// 004/005 name the vertex layout of each surface, 003 is always the basic one
		rs.vertexFormat = PROC_VERTEX_FORMAT_BASIC;
		if( procVersion >= 4 )
		{
			rs.vertexFormat = src->ParseInt();
			if( rs.vertexFormat != PROC_VERTEX_FORMAT_BASIC && rs.vertexFormat != PROC_VERTEX_FORMAT_COLOR )
			{
				src->Error( "idRenderWorldLocal::ParseModel: model '%s' surface %i '%s': bad vertexFormat %i",
							rawModel.name.c_str(), i, rs.materialName.c_str(), rs.vertexFormat );
			}
		}
		const int floatsPerVert = ( rs.vertexFormat == PROC_VERTEX_FORMAT_COLOR ) ? PROC_VERTEX_FLOATS_COLOR : PROC_VERTEX_FLOATS_BASIC;

		rs.verts.resize( ( size_t )rs.numVerts * ( size_t )floatsPerVert );
		for( int j = 0; j < rs.numVerts; j++ )
		{
			src->Parse1DMatrix( floatsPerVert, &rs.verts[ ( size_t )j * ( size_t )floatsPerVert ] );
		}

		rs.indexes.resize( ( size_t )rs.numIndexes );
		for( int j = 0; j < rs.numIndexes; j++ )
		{
			const int index = src->ParseInt();
			if( index < 0 || index >= rs.numVerts )
			{
				src->Error( "idRenderWorldLocal::ParseModel: model '%s' surface %i '%s': index %i out of range (%i verts)",
							rawModel.name.c_str(), i, rs.materialName.c_str(), index, rs.numVerts );
			}
			rs.indexes[ ( size_t )j ] = ( triIndex_t )index;
		}
		src->ExpectTokenString( "}" );
	}

	src->ExpectTokenString( "}" );
}

/*
================
idRenderWorldLocal::ParseModel
================
*/
idRenderModel* idRenderWorldLocal::ParseModel( idLexer* src, const char* mapName, ID_TIME_T mapTimeStamp, idFile* fileOut, const int procVersion )
{
	( void )mapName;
	( void )mapTimeStamp;
	( void )fileOut;

	procRawModelInput_t rawModel;
	ParseRawProcModel( src, procVersion, rawModel );

	const int parsedAreaNum = R_AreaNumForModelName( rawModel.name.c_str() );
	if( parsedAreaNum >= PROC_MAX_AREA_CHUNKS )
	{
		common->Warning( "%s is not treated as a world area: its area number is past PROC_MAX_AREA_CHUNKS", rawModel.name.c_str() );
		rawModel.isWorldArea = false;
		rawModel.areaNum = -1;
	}
	else if( parsedAreaNum >= 0 )
	{
		rawModel.isWorldArea = true;
		rawModel.areaNum = parsedAreaNum;
	}

	procCookedModel_t cooked;
	idStr cookErr;
	if( !Proc_CookModel( rawModel, cooked, &cookErr ) )
	{
		src->Error( "idRenderWorldLocal::ParseModel: %s", cookErr.c_str() );
		return NULL;
	}

	// Keep legacy last-wins SetAreaChunk semantics for ASCII .proc parsing
	if( cooked.isWorldArea && cooked.areaNum >= 0 )
	{
		SetAreaChunk( cooked.areaNum, cooked.chunkOrigin, cooked.absBounds );
	}

	return cooked.model;
}

/*
================
idRenderWorldLocal::SetupAreaRefs
================
*/
void idRenderWorldLocal::SetupAreaRefs()
{
	connectedAreaNum = 0;
	for( int i = 0; i < numPortalAreas; i++ )
	{
		portalAreas[i].areaNum = i;

		portalAreas[i].lightRefs.areaNext =
			portalAreas[i].lightRefs.areaPrev = &portalAreas[i].lightRefs;

		portalAreas[i].entityRefs.areaNext =
			portalAreas[i].entityRefs.areaPrev = &portalAreas[i].entityRefs;

		portalAreas[i].envprobeRefs.areaNext =
			portalAreas[i].envprobeRefs.areaPrev = &portalAreas[i].envprobeRefs;
	}
}

/*
================
idRenderWorldLocal::ParseInterAreaPortals
================
*/
void idRenderWorldLocal::ParseInterAreaPortals( idLexer* src, idFile* fileOut )
{
	src->ExpectTokenString( "{" );

	numPortalAreas = src->ParseInt();
	if( numPortalAreas < 0 )
	{
		src->Error( "R_ParseInterAreaPortals: bad numPortalAreas" );
		return;
	}

	if( fileOut != NULL )
	{
		// write out the type so the binary reader knows what to instantiate
		fileOut->WriteString( "interAreaPortals" );
	}


	portalAreas = ( portalArea_t* )R_ClearedStaticAlloc( numPortalAreas * sizeof( portalAreas[0] ) );
	areaScreenRect = ( idScreenRect* ) R_ClearedStaticAlloc( numPortalAreas * sizeof( idScreenRect ) );

	// set the doubly linked lists
	SetupAreaRefs();

	numInterAreaPortals = src->ParseInt();
	if( numInterAreaPortals < 0 )
	{
		src->Error( "R_ParseInterAreaPortals: bad numInterAreaPortals" );
		return;
	}

	if( fileOut != NULL )
	{
		fileOut->WriteBig( numPortalAreas );
		fileOut->WriteBig( numInterAreaPortals );
	}

	doublePortals = ( doublePortal_t* )R_ClearedStaticAlloc( numInterAreaPortals *
					sizeof( doublePortals [0] ) );

	for( int i = 0; i < numInterAreaPortals; i++ )
	{
		int		numPoints, a1, a2;
		idWinding*	w;
		portal_t*	p;

		numPoints = src->ParseInt();
		a1 = src->ParseInt();
		a2 = src->ParseInt();

		if( fileOut != NULL )
		{
			fileOut->WriteBig( numPoints );
			fileOut->WriteBig( a1 );
			fileOut->WriteBig( a2 );
		}

		w = new( TAG_RENDER_WINDING ) idWinding( numPoints );
		w->SetNumPoints( numPoints );
		for( int j = 0; j < numPoints; j++ )
		{
			src->Parse1DMatrix( 3, ( *w )[j].ToFloatPtr() );

			if( fileOut != NULL )
			{
				fileOut->WriteBig( ( *w )[j].x );
				fileOut->WriteBig( ( *w )[j].y );
				fileOut->WriteBig( ( *w )[j].z );
			}
			// no texture coordinates
			( *w )[j][3] = 0;
			( *w )[j][4] = 0;
		}

		// add the portal to a1
		p = ( portal_t* )R_ClearedStaticAlloc( sizeof( *p ) );
		p->intoArea = a2;
		p->doublePortal = &doublePortals[i];
		p->w = w;
		p->w->GetPlane( p->plane );

		p->next = portalAreas[a1].portals;
		portalAreas[a1].portals = p;

		doublePortals[i].portals[0] = p;

		// reverse it for a2
		p = ( portal_t* )R_ClearedStaticAlloc( sizeof( *p ) );
		p->intoArea = a1;
		p->doublePortal = &doublePortals[i];
		p->w = w->Reverse();
		p->w->GetPlane( p->plane );

		p->next = portalAreas[a2].portals;
		portalAreas[a2].portals = p;

		doublePortals[i].portals[1] = p;
	}

	src->ExpectTokenString( "}" );
}

/*
================
idRenderWorldLocal::ParseInterAreaPortals
================
*/
bool idRenderWorldLocal::ReadBinaryAreaPortals( idFile* file )
{
	if( portalAreas != NULL || doublePortals != NULL )
	{
		common->Warning( "ReadBinaryAreaPortals: duplicate interAreaPortals chunk" );
		return false;
	}

	int inNumPortalAreas = 0;
	int inNumInterAreaPortals = 0;
	if( file->ReadBig( inNumPortalAreas ) != sizeof( inNumPortalAreas ) ||
		file->ReadBig( inNumInterAreaPortals ) != sizeof( inNumInterAreaPortals ) )
	{
		common->Warning( "ReadBinaryAreaPortals: truncated portal header" );
		return false;
	}
	if( inNumPortalAreas < 0 || inNumPortalAreas > PROC_MAX_AREA_CHUNKS ||
		inNumInterAreaPortals < 0 || inNumInterAreaPortals > ( 1 << 20 ) ||
		( inNumPortalAreas == 0 && inNumInterAreaPortals > 0 ) )
	{
		common->Warning( "ReadBinaryAreaPortals: invalid counts (areas=%i portals=%i)", inNumPortalAreas, inNumInterAreaPortals );
		return false;
	}

	numPortalAreas = inNumPortalAreas;
	numInterAreaPortals = inNumInterAreaPortals;

	if( numPortalAreas > 0 )
	{
		portalAreas = ( portalArea_t* )R_ClearedStaticAlloc( ( size_t )numPortalAreas * sizeof( portalAreas[0] ) );
		areaScreenRect = ( idScreenRect* )R_ClearedStaticAlloc( ( size_t )numPortalAreas * sizeof( idScreenRect ) );
		SetupAreaRefs();
	}

	if( numInterAreaPortals > 0 )
	{
		doublePortals = ( doublePortal_t* )R_ClearedStaticAlloc( ( size_t )numInterAreaPortals * sizeof( doublePortals[0] ) );
	}

	for( int i = 0; i < numInterAreaPortals; i++ )
	{
		int numPoints = 0, a1 = -1, a2 = -1;
		if( file->ReadBig( numPoints ) != sizeof( numPoints ) ||
			file->ReadBig( a1 ) != sizeof( a1 ) ||
			file->ReadBig( a2 ) != sizeof( a2 ) )
		{
			common->Warning( "ReadBinaryAreaPortals: truncated portal[%i] header", i );
			return false;
		}
		if( numPoints < 3 || numPoints > 65536 ||
			a1 < 0 || a1 >= numPortalAreas ||
			a2 < 0 || a2 >= numPortalAreas )
		{
			common->Warning( "ReadBinaryAreaPortals: invalid portal[%i] (pts=%i a1=%i a2=%i)", i, numPoints, a1, a2 );
			return false;
		}
		const int64 remBytes = file->Length64() - file->Tell64();
		if( remBytes < ( int64 )numPoints * 3 * ( int64 )sizeof( float ) )
		{
			common->Warning( "ReadBinaryAreaPortals: truncated portal[%i] point data", i );
			return false;
		}

		idWinding* w = new( TAG_RENDER_WINDING ) idWinding( numPoints );
		w->SetNumPoints( numPoints );

		for( int j = 0; j < numPoints; j++ )
		{
			if( file->ReadBig( ( *w )[ j ][ 0 ] ) != sizeof( float ) ||
				file->ReadBig( ( *w )[ j ][ 1 ] ) != sizeof( float ) ||
				file->ReadBig( ( *w )[ j ][ 2 ] ) != sizeof( float ) ||
				!std::isfinite( ( *w )[ j ][ 0 ] ) ||
				!std::isfinite( ( *w )[ j ][ 1 ] ) ||
				!std::isfinite( ( *w )[ j ][ 2 ] ) )
			{
				delete w;
				common->Warning( "ReadBinaryAreaPortals: corrupt portal[%i] point[%i]", i, j );
				return false;
			}

			// no texture coordinates
			( *w )[ j ][ 3 ] = 0;
			( *w )[ j ][ 4 ] = 0;
		}

		// add the portal to a1
		portal_t* p = ( portal_t* )R_ClearedStaticAlloc( sizeof( *p ) );
		p->intoArea = a2;
		p->doublePortal = &doublePortals[i];
		p->w = w;
		p->w->GetPlane( p->plane );

		p->next = portalAreas[a1].portals;
		portalAreas[a1].portals = p;

		doublePortals[i].portals[0] = p;

		// reverse it for a2
		p = ( portal_t* )R_ClearedStaticAlloc( sizeof( *p ) );
		p->intoArea = a1;
		p->doublePortal = &doublePortals[i];
		p->w = w->Reverse();
		p->w->GetPlane( p->plane );

		p->next = portalAreas[a2].portals;
		portalAreas[a2].portals = p;

		doublePortals[i].portals[1] = p;
	}
	return true;
}


/*
================
idRenderWorldLocal::ParseNodes
================
*/
void idRenderWorldLocal::ParseNodes( idLexer* src, idFile* fileOut )
{
	src->ExpectTokenString( "{" );

	numAreaNodes = src->ParseInt();
	if( numAreaNodes < 0 )
	{
		src->Error( "R_ParseNodes: bad numAreaNodes" );
	}
	areaNodes = ( areaNode_t* )R_ClearedStaticAlloc( numAreaNodes * sizeof( areaNodes[0] ) );

	if( fileOut != NULL )
	{
		// write out the type so the binary reader knows what to instantiate
		fileOut->WriteString( "nodes" );
	}

	if( fileOut != NULL )
	{
		fileOut->WriteBig( numAreaNodes );
	}

	for( int i = 0; i < numAreaNodes; i++ )
	{
		areaNode_t*	node;

		node = &areaNodes[i];

		src->Parse1DMatrix( 4, node->plane.ToFloatPtr() );

		node->children[0] = src->ParseInt();
		node->children[1] = src->ParseInt();

		if( fileOut != NULL )
		{
			fileOut->WriteBig( node->plane[ 0 ] );
			fileOut->WriteBig( node->plane[ 1 ] );
			fileOut->WriteBig( node->plane[ 2 ] );
			fileOut->WriteBig( node->plane[ 3 ] );
			fileOut->WriteBig( node->children[ 0 ] );
			fileOut->WriteBig( node->children[ 1 ] );
		}

	}

	src->ExpectTokenString( "}" );
}

/*
================
idRenderWorldLocal::ReadBinaryNodes
================
*/
bool idRenderWorldLocal::ReadBinaryNodes( idFile* file )
{
	if( areaNodes != NULL )
	{
		common->Warning( "ReadBinaryNodes: duplicate nodes chunk" );
		return false;
	}

	int inNumNodes = 0;
	if( file->ReadBig( inNumNodes ) != sizeof( inNumNodes ) ||
		inNumNodes < 0 || ( uint32_t )inNumNodes > BPRC_MAX_AREA_NODES )
	{
		common->Warning( "ReadBinaryNodes: invalid numAreaNodes %i", inNumNodes );
		return false;
	}

	const int64 remBytes = file->Length64() - file->Tell64();
	if( remBytes < ( int64 )inNumNodes * ( int64 )sizeof( bprocDiskNode_t ) )
	{
		common->Warning( "ReadBinaryNodes: truncated node stream (%i nodes)", inNumNodes );
		return false;
	}

	std::vector<bprocDiskNode_t> diskNodes( ( size_t )inNumNodes );
	for( int i = 0; i < inNumNodes; i++ )
	{
		bprocDiskNode_t& n = diskNodes[ ( size_t )i ];
		if( file->ReadBig( n.plane[ 0 ] ) != sizeof( float ) ||
			file->ReadBig( n.plane[ 1 ] ) != sizeof( float ) ||
			file->ReadBig( n.plane[ 2 ] ) != sizeof( float ) ||
			file->ReadBig( n.plane[ 3 ] ) != sizeof( float ) ||
			file->ReadBig( n.children[ 0 ] ) != sizeof( int32_t ) ||
			file->ReadBig( n.children[ 1 ] ) != sizeof( int32_t ) )
		{
			common->Warning( "ReadBinaryNodes: truncated node[%i]", i );
			return false;
		}
	}

	idStr nodeErr;
	if( inNumNodes > 0 && !Proc_ValidateDiskNodes( diskNodes.data(), ( uint32_t )inNumNodes, -1, &nodeErr ) )
	{
		common->Warning( "ReadBinaryNodes: %s", nodeErr.c_str() );
		return false;
	}

	numAreaNodes = inNumNodes;
	if( numAreaNodes > 0 )
	{
		areaNodes = ( areaNode_t* )R_ClearedStaticAlloc( ( size_t )numAreaNodes * sizeof( areaNodes[0] ) );
		for( int i = 0; i < numAreaNodes; i++ )
		{
			areaNode_t* node = &areaNodes[ i ];
			node->plane[ 0 ]    = diskNodes[ ( size_t )i ].plane[ 0 ];
			node->plane[ 1 ]    = diskNodes[ ( size_t )i ].plane[ 1 ];
			node->plane[ 2 ]    = diskNodes[ ( size_t )i ].plane[ 2 ];
			node->plane[ 3 ]    = diskNodes[ ( size_t )i ].plane[ 3 ];
			node->children[ 0 ] = diskNodes[ ( size_t )i ].children[ 0 ];
			node->children[ 1 ] = diskNodes[ ( size_t )i ].children[ 1 ];
		}
	}
	return true;
}

/*
================
idRenderWorldLocal::GetMapCompileId

puncho - SB1b (R-SB1b-31). The structure id from the loaded world: the same integers dmap's
AcousticStructureId feeds, in the same order. The .proc's "numPoints a1 a2" are not kept as such: a1 is
the area portals[1] leads into and a2 the area portals[0] leads into, so the pair is read crosswise.
Nodes are in file order, which is dmap's preorder numbering, and children are the ints the parse stored.
Computed on every call and never cached; called once per load of a baked map.
================
*/
uint64 idRenderWorldLocal::GetMapCompileId() const
{
	if( areaNodes == NULL || numAreaNodes <= 0 )
	{
		return 0;
	}

	sndStructureHash_t state;
	SndStructureBegin( state, numPortalAreas, numInterAreaPortals );
	for( int i = 0; i < numInterAreaPortals; i++ )
	{
		const doublePortal_t& dp = doublePortals[i];
		// a half-loaded world (a parse that dropped midway) has portals not yet made: no id
		if( dp.portals[0] == NULL || dp.portals[1] == NULL )
		{
			return 0;
		}
		SndStructurePortal( state, dp.portals[0]->w->GetNumPoints(), dp.portals[1]->intoArea, dp.portals[0]->intoArea );
	}
	for( int i = 0; i < numAreaNodes; i++ )
	{
		SndStructureNode( state, areaNodes[i].children[0], areaNodes[i].children[1] );
	}
	return SndStructureEnd( state );
}

/*
================
idRenderWorldLocal::CommonChildrenArea_r
================
*/
int idRenderWorldLocal::CommonChildrenArea_r( areaNode_t* node )
{
	int	nums[2];

	for( int i = 0; i < 2; i++ )
	{
		if( node->children[i] <= 0 )
		{
			nums[i] = -1 - node->children[i];
		}
		else
		{
			nums[i] = CommonChildrenArea_r( &areaNodes[ node->children[i] ] );
		}
	}

	// solid nodes will match any area
	if( nums[0] == AREANUM_SOLID )
	{
		nums[0] = nums[1];
	}
	if( nums[1] == AREANUM_SOLID )
	{
		nums[1] = nums[0];
	}

	int	common;
	if( nums[0] == nums[1] )
	{
		common = nums[0];
	}
	else
	{
		common = CHILDREN_HAVE_MULTIPLE_AREAS;
	}

	node->commonChildrenArea = common;

	return common;
}

/*
=================
idRenderWorldLocal::ClearWorld

Sets up for a single area world
=================
*/
void idRenderWorldLocal::ClearWorld()
{
	numPortalAreas = 1;
	portalAreas = ( portalArea_t* )R_ClearedStaticAlloc( sizeof( portalAreas[0] ) );
	areaScreenRect = ( idScreenRect* ) R_ClearedStaticAlloc( sizeof( idScreenRect ) );

	SetupAreaRefs();

	// even though we only have a single area, create a node
	// that has both children pointing at it so we don't need to
	//
	areaNodes = ( areaNode_t* )R_ClearedStaticAlloc( sizeof( areaNodes[0] ) );
	areaNodes[0].plane[3] = 1;
	areaNodes[0].children[0] = -1;
	areaNodes[0].children[1] = -1;
	numAreaNodes = 0;	//puncho - SB1b (S3-1): the dummy node is never counted, whatever count a dropped load left
}

/*
=================
idRenderWorldLocal::InitForExternalBridge

Initializes a synthetic single-area world suitable for dynamic uncompiled
external-app geometry (SinkBroom, FX/material studios) with valid bounds,
portal state, and ShadowCache serial isolation.
=================
*/
bool idRenderWorldLocal::InitForExternalBridge( const char* sceneName, const idBounds& initialBounds )
{
	FreeWorld();
	isExternalBridge = true;
	if( sceneName != NULL && sceneName[0] != '\0' )
	{
		if( idStr::Icmpn( sceneName, "_bridge/", 8 ) == 0 )
		{
			mapName = sceneName;
		}
		else
		{
			mapName = va( "_bridge/%s", sceneName );
		}
	}
	else
	{
		mapName = "_bridge/scene";
	}
	mapTimeStamp = 0;
	shadowCacheWorldSerial++;

	ClearWorld();
	CommonChildrenArea_r( &areaNodes[0] );
	ClearPortalStates();

	if( portalAreas != NULL && numPortalAreas > 0 )
	{
		if( initialBounds.IsCleared() )
		{
			portalAreas[0].globalBounds = idBounds( idVec3( -16384.0f, -16384.0f, -16384.0f ), idVec3( 16384.0f, 16384.0f, 16384.0f ) );
		}
		else
		{
			portalAreas[0].globalBounds = initialBounds;
		}
	}

	tr.invalidateViewHistory = true;
	return true;
}

/*
=================
idRenderWorldLocal::SetExternalBridgeWorldBounds
=================
*/
void idRenderWorldLocal::SetExternalBridgeWorldBounds( const idBounds& bounds )
{
	if( portalAreas == NULL || numPortalAreas <= 0 || bounds.IsCleared() )
	{
		return;
	}
	if( portalAreas[0].globalBounds == bounds )
	{
		return;
	}
	portalAreas[0].globalBounds = bounds;

	// Refresh live envprobes so their box-projection globalProbeBounds stay in sync
	for( int i = 0; i < envprobeDefs.Num(); i++ )
	{
		RenderEnvprobeLocal* probe = envprobeDefs[i];
		if( probe != NULL )
		{
			R_FreeEnvprobeDefDerivedData( probe );
			R_CreateEnvprobeRefs( probe );
		}
	}
}

/*
=================
idRenderWorldLocal::SetExternalBridgeMapName
=================
*/
void idRenderWorldLocal::SetExternalBridgeMapName( const char* sceneName )
{
	if( !isExternalBridge || sceneName == NULL || sceneName[0] == '\0' )
	{
		return;
	}
	idStr nextName;
	if( idStr::Icmpn( sceneName, "_bridge/", 8 ) == 0 )
	{
		nextName = sceneName;
	}
	else
	{
		nextName = va( "_bridge/%s", sceneName );
	}
	if( mapName.Icmp( nextName ) == 0 )
	{
		return;
	}
	mapName = nextName;
	shProbesLoadedForMap.Clear();
	for( int i = 0; i < envprobeDefs.Num(); i++ )
	{
		RenderEnvprobeLocal* probe = envprobeDefs[i];
		if( probe != NULL )
		{
			R_FreeEnvprobeDefDerivedData( probe );
			R_CreateEnvprobeRefs( probe );
		}
	}
}

// ---- WP-E3 ( Wave 2C ): emissive panel table, .proc / .bproc v6 serialization, and .map dials ----

void idRenderWorldLocal::ParseEmissivePanels( idLexer* src, idFile* fileOut )
{
	emissivePanels.Clear();
	src->ExpectTokenString( "{" );

	const int numPanels = src->ParseInt();
	if( numPanels < 0 )
	{
		src->Error( "ParseEmissivePanels: bad numPanels" );
	}
	emissivePanels.SetNum( numPanels );

	idToken tok;
	for( int i = 0; i < numPanels; i++ )
	{
		emissivePanel_t& p = emissivePanels[i];
		src->ExpectTokenString( "{" );
		src->ReadToken( &tok );
		p.name = tok.c_str();
		src->ReadToken( &tok );
		p.geometryCRC = ( unsigned int )strtoul( tok.c_str(), NULL, 10 );
		p.color.Set( 1.0f, 1.0f, 1.0f );
		p.scale = 1.0f;
		p.bake = 1.0f;
		p.matched = false;

		const int numSurfs = src->ParseInt();
		if( numSurfs < 0 )
		{
			src->Error( "ParseEmissivePanels: bad numSurfs" );
		}
		p.surfaces.SetNum( numSurfs );
		for( int s = 0; s < numSurfs; s++ )
		{
			src->ExpectTokenString( "(" );
			p.surfaces[s].x = src->ParseInt();
			p.surfaces[s].y = src->ParseInt();
			src->ExpectTokenString( ")" );
		}
		src->ExpectTokenString( "}" );
	}
	src->ExpectTokenString( "}" );

	if( fileOut != NULL )
	{
		fileOut->WriteString( "emissivePanels" );
		const int sizePos = fileOut->Tell();
		uint32 chunkBytes = 0;
		fileOut->WriteBig( chunkBytes );

		fileOut->WriteBig( numPanels );
		for( int i = 0; i < numPanels; i++ )
		{
			const emissivePanel_t& p = emissivePanels[i];
			fileOut->WriteString( p.name );
			fileOut->WriteBig( p.geometryCRC );
			const int numSurfs = p.surfaces.Num();
			fileOut->WriteBig( numSurfs );
			for( int s = 0; s < numSurfs; s++ )
			{
				fileOut->WriteBig( p.surfaces[s].x );
				fileOut->WriteBig( p.surfaces[s].y );
			}
		}

		const int endPos = fileOut->Tell();
		chunkBytes = ( uint32 )( endPos - ( sizePos + ( int )sizeof( uint32 ) ) );
		fileOut->Seek( sizePos, FS_SEEK_SET );
		fileOut->WriteBig( chunkBytes );
		fileOut->Seek( endPos, FS_SEEK_SET );
	}
}

static bool R_ReadBoundedBinaryString( idFile* file, int64 chunkEnd, idStr& out )
{
	const int pos = file->Tell();
	if( pos < 0 || ( int64 )pos + ( int64 )sizeof( int ) > chunkEnd )
	{
		return false;
	}
	int len = 0;
	if( file->ReadInt( len ) != ( int )sizeof( len ) || len < 0
			|| ( int64 )pos + ( int64 )sizeof( len ) + ( int64 )len > chunkEnd )
	{
		return false;
	}
	out.Clear();
	if( len > 0 )
	{
		out.Fill( ' ', len );
		if( file->Read( &out[0], len ) != len )
		{
			out.Clear();
			return false;
		}
	}
	return true;
}

bool idRenderWorldLocal::ReadBinaryEmissivePanels( idFile* file )
{
	emissivePanels.Clear();
	uint32 chunkBytes = 0;
	if( file->ReadBig( chunkBytes ) != sizeof( chunkBytes ) || chunkBytes > 0x7fffffffu )
	{
		common->Warning( "ReadBinaryEmissivePanels: bad chunk size %u", chunkBytes );
		return false;
	}
	const int startPos = file->Tell();
	const int fileLen = file->Length();
	const int64 chunkEnd = ( int64 )startPos + ( int64 )chunkBytes;
	if( startPos < 0 || fileLen < 0 || chunkEnd > ( int64 )fileLen )
	{
		common->Warning( "ReadBinaryEmissivePanels: chunk exceeds file bounds" );
		return false;
	}

	int numPanels = 0;
	if( file->ReadBig( numPanels ) != sizeof( numPanels ) || numPanels < 0 || numPanels > ( 1 << 20 ) )
	{
		common->Warning( "ReadBinaryEmissivePanels: bad numPanels %i", numPanels );
		return false;
	}
	emissivePanels.SetNum( numPanels );

	for( int i = 0; i < numPanels; i++ )
	{
		emissivePanel_t& p = emissivePanels[i];
		int numSurfs = 0;
		if( !R_ReadBoundedBinaryString( file, chunkEnd, p.name )
				|| file->ReadBig( p.geometryCRC ) != sizeof( p.geometryCRC )
				|| file->ReadBig( numSurfs ) != sizeof( numSurfs )
				|| numSurfs < 0 || ( int64 )numSurfs > ( int64 )( chunkBytes / 8 ) )
		{
			common->Warning( "ReadBinaryEmissivePanels: corrupt panel header %i", i );
			emissivePanels.Clear();
			return false;
		}
		p.color.Set( 1.0f, 1.0f, 1.0f );
		p.scale = 1.0f;
		p.bake = 1.0f;
		p.matched = false;
		p.surfaces.SetNum( numSurfs );
		for( int s = 0; s < numSurfs; s++ )
		{
			if( file->ReadBig( p.surfaces[s].x ) != sizeof( p.surfaces[s].x )
					|| file->ReadBig( p.surfaces[s].y ) != sizeof( p.surfaces[s].y ) )
			{
				common->Warning( "ReadBinaryEmissivePanels: truncated surface %i in panel %i", s, i );
				emissivePanels.Clear();
				return false;
			}
		}
	}

	if( file->Tell() != startPos + ( int )chunkBytes )
	{
		if( file->Seek( startPos + ( int )chunkBytes, FS_SEEK_SET ) != 0 )
		{
			emissivePanels.Clear();
			return false;
		}
	}
	return true;
}

void idRenderWorldLocal::RebuildEmissivePanelLookup()
{
	areaSurfaceToPanel.Clear();
	if( emissivePanels.Num() == 0 || numPortalAreas <= 0 )
	{
		return;
	}
	idList<int, TAG_RENDER> areaSurfaceCounts;
	areaSurfaceCounts.SetNum( numPortalAreas );
	for( int i = 0; i < numPortalAreas; i++ )
	{
		areaSurfaceCounts[i] = 0;
	}
	for( int i = 0; i < localModels.Num(); i++ )
	{
		const int areaNum = R_AreaNumForModelName( localModels[i]->Name() );
		if( areaNum >= 0 && areaNum < numPortalAreas )
		{
			areaSurfaceCounts[areaNum] = localModels[i]->NumSurfaces();
		}
	}
	areaSurfaceToPanel.SetNum( numPortalAreas );
	for( int pIdx = 0; pIdx < emissivePanels.Num(); pIdx++ )
	{
		const emissivePanel_t& p = emissivePanels[pIdx];
		for( int s = 0; s < p.surfaces.Num(); s++ )
		{
			const int areaNum = p.surfaces[s].x;
			const int surfNum = p.surfaces[s].y;
			if( areaNum < 0 || areaNum >= numPortalAreas || surfNum < 0 || surfNum >= areaSurfaceCounts[areaNum] )
			{
				continue;
			}
			idList<int, TAG_RENDER>& areaMap = areaSurfaceToPanel[areaNum];
			if( surfNum >= areaMap.Num() )
			{
				const int oldNum = areaMap.Num();
				areaMap.SetNum( surfNum + 1 );
				for( int k = oldNum; k < areaMap.Num(); k++ )
				{
					areaMap[k] = -1;
				}
			}
			areaMap[surfNum] = pIdx;
		}
	}
}

void idRenderWorldLocal::ResetEmissivePanelDials()
{
	emissivePanelDialSerial++;
	for( int i = 0; i < emissivePanels.Num(); i++ )
	{
		emissivePanels[i].color.Set( 1.0f, 1.0f, 1.0f );
		emissivePanels[i].scale = 1.0f;
		emissivePanels[i].bake = 1.0f;
		emissivePanels[i].matched = false;
	}
}

void idRenderWorldLocal::SetEmissivePanelDials( const char* name, unsigned int geometryCRC, const idVec3& color, float scale, float bake )
{
	const bool hasName = ( name != NULL && name[0] != '\0' );
	const char* label = hasName ? name : "<unnamed>";
	int matchIdx = -1;
	if( hasName )
	{
		for( int i = 0; i < emissivePanels.Num(); i++ )
		{
			const emissivePanel_t& p = emissivePanels[i];
			if( !p.matched && p.geometryCRC == geometryCRC && p.name.Icmp( name ) == 0 )
			{
				matchIdx = i;
				break;
			}
		}
	}
	if( matchIdx < 0 )
	{
		for( int i = 0; i < emissivePanels.Num(); i++ )
		{
			const emissivePanel_t& p = emissivePanels[i];
			if( !p.matched && p.geometryCRC == geometryCRC )
			{
				matchIdx = i;
				break;
			}
		}
	}
	if( matchIdx >= 0 )
	{
		emissivePanel_t& p = emissivePanels[matchIdx];
		if( hasName )
		{
			p.name = name;
		}
		p.color = color;
		p.scale = Max( 0.0f, scale );
		p.bake = Max( 0.0f, bake );
		p.matched = true;
		emissivePanelDialSerial++;
		return;
	}
	common->Warning( "func_emissive '%s' (CRC %u): geometry not found in compiled .proc; re-run dmap to update", label, geometryCRC );
}

void idRenderWorldLocal::FinishEmissivePanelDials()
{
	emissivePanelDialSerial++;
	for( int i = 0; i < emissivePanels.Num(); i++ )
	{
		if( !emissivePanels[i].matched )
		{
			const char* label = ( emissivePanels[i].name.Length() > 0 ) ? emissivePanels[i].name.c_str() : "<unnamed>";
			common->Warning( "idRenderWorld: compiled emissive panel '%s' (CRC %u) missing from .map; re-run dmap", label, emissivePanels[i].geometryCRC );
		}
	}
	// WP-EMISSIVE-LIGHTS (SFX-D13, F1 P0-5): build Tier-1 proxy lights pre-first-view (before BeginInteractionTable)
	// so every proxy gets uniqueId < s.mapStartId (SHADOWCACHE_LONG_AGO) and fits interactionTableHeight cleanly.
	BuildEmissiveProxyLights();
}

int idRenderWorldLocal::AreaNumForWorldModel( const idRenderModel* worldModel ) const
{
	return ( worldModel != NULL ) ? R_AreaNumForModelName( worldModel->Name() ) : -1;
}

const emissivePanel_t* idRenderWorldLocal::FindEmissivePanelForAreaSurface( int areaNum, int surfaceNum ) const
{
	if( areaNum < 0 || areaNum >= areaSurfaceToPanel.Num() )
	{
		return NULL;
	}
	const idList<int, TAG_RENDER>& areaMap = areaSurfaceToPanel[areaNum];
	if( surfaceNum < 0 || surfaceNum >= areaMap.Num() )
	{
		return NULL;
	}
	const int idx = areaMap[surfaceNum];
	return ( idx >= 0 && idx < emissivePanels.Num() ) ? &emissivePanels[idx] : NULL;
}

// ---- WP-DL1 ( Wave 3D ): brush-blended func_decal .proc / .bproc v6 loader & chunk-shifted runtime lookup ----
static void R_ParseProcVec4( idLexer* src, idVec4& out )
{
	src->ExpectTokenString( "(" );
	out.x = src->ParseFloat();
	out.y = src->ParseFloat();
	out.z = src->ParseFloat();
	out.w = src->ParseFloat();
	src->ExpectTokenString( ")" );
}

static void R_WriteBinaryVec4( idFile* fileOut, const idVec4& v )
{
	fileOut->WriteBig( v.x );
	fileOut->WriteBig( v.y );
	fileOut->WriteBig( v.z );
	fileOut->WriteBig( v.w );
}

static bool R_ReadBinaryVec4( idFile* file, idVec4& v )
{
	return file->ReadBig( v.x ) == sizeof( v.x )
		   && file->ReadBig( v.y ) == sizeof( v.y )
		   && file->ReadBig( v.z ) == sizeof( v.z )
		   && file->ReadBig( v.w ) == sizeof( v.w );
}

void idRenderWorldLocal::ParseDecalProjs( idLexer* src, idFile* fileOut )
{
	decalProjs.Clear();

	src->ExpectTokenString( "{" );
	const int numProjs = src->ParseInt();
	if( numProjs < 0 || numProjs > 65536 )
	{
		src->Error( "ParseDecalProjs: bad numProjs" );
	}
	decalProjs.SetNum( numProjs );

	idToken tok;
	for( int i = 0; i < numProjs; i++ )
	{
		decalProj_t& dp = decalProjs[i];
		src->ExpectTokenString( "{" );
		src->ReadToken( &tok );
		dp.name = tok.c_str();
		src->ReadToken( &tok );
		dp.materialName = tok.c_str();
		R_ParseProcVec4( src, dp.sPlane );
		R_ParseProcVec4( src, dp.tPlane );
		R_ParseProcVec4( src, dp.farFadePlane );
		idVec4 normInv;
		R_ParseProcVec4( src, normInv );
		dp.projNormal = normInv.ToVec3();
		dp.invFadeDepth = normInv.w;
		dp.heightSharpness = idMath::ClampFloat( 0.01f, 0.45f, src->ParseFloat() );
		dp.opacity = idMath::ClampFloat( 0.0f, 1.0f, src->ParseFloat() );
		dp.decalMode = src->ParseInt();

		const int numSurfs = src->ParseInt();
		if( numSurfs < 0 || numSurfs > ( 1 << 20 ) )
		{
			src->Error( "ParseDecalProjs: bad numSurfs" );
		}
		dp.surfaces.SetNum( numSurfs );
		for( int s = 0; s < numSurfs; s++ )
		{
			src->ExpectTokenString( "(" );
			dp.surfaces[s].x = src->ParseInt();
			dp.surfaces[s].y = src->ParseInt();
			src->ExpectTokenString( ")" );
		}

		const int numFallback = src->ParseInt();
		if( numFallback < 0 || numFallback > ( 1 << 20 ) )
		{
			src->Error( "ParseDecalProjs: bad numFallbackSurfs" );
		}
		dp.fallbackSurfaces.SetNum( numFallback );
		for( int s = 0; s < numFallback; s++ )
		{
			src->ExpectTokenString( "(" );
			dp.fallbackSurfaces[s].x = src->ParseInt();
			dp.fallbackSurfaces[s].y = src->ParseInt();
			src->ExpectTokenString( ")" );
		}
		src->ExpectTokenString( "}" );
	}
	src->ExpectTokenString( "}" );

	if( fileOut != NULL )
	{
		fileOut->WriteString( "decalProj" );
		const int sizePos = fileOut->Tell();
		uint32 chunkBytes = 0;
		fileOut->WriteBig( chunkBytes );

		fileOut->WriteBig( numProjs );
		for( int i = 0; i < numProjs; i++ )
		{
			const decalProj_t& dp = decalProjs[i];
			fileOut->WriteString( dp.name );
			fileOut->WriteString( dp.materialName );
			R_WriteBinaryVec4( fileOut, dp.sPlane );
			R_WriteBinaryVec4( fileOut, dp.tPlane );
			R_WriteBinaryVec4( fileOut, dp.farFadePlane );
			idVec4 normInv( dp.projNormal.x, dp.projNormal.y, dp.projNormal.z, dp.invFadeDepth );
			R_WriteBinaryVec4( fileOut, normInv );
			fileOut->WriteBig( dp.heightSharpness );
			fileOut->WriteBig( dp.opacity );
			fileOut->WriteBig( dp.decalMode );

			const int numSurfs = dp.surfaces.Num();
			fileOut->WriteBig( numSurfs );
			for( int s = 0; s < numSurfs; s++ )
			{
				fileOut->WriteBig( dp.surfaces[s].x );
				fileOut->WriteBig( dp.surfaces[s].y );
			}

			const int numFallback = dp.fallbackSurfaces.Num();
			fileOut->WriteBig( numFallback );
			for( int s = 0; s < numFallback; s++ )
			{
				fileOut->WriteBig( dp.fallbackSurfaces[s].x );
				fileOut->WriteBig( dp.fallbackSurfaces[s].y );
			}
		}

		const int endPos = fileOut->Tell();
		chunkBytes = ( uint32 )( endPos - ( sizePos + ( int )sizeof( uint32 ) ) );
		fileOut->Seek( sizePos, FS_SEEK_SET );
		fileOut->WriteBig( chunkBytes );
		fileOut->Seek( endPos, FS_SEEK_SET );
	}
}

bool idRenderWorldLocal::ReadBinaryDecalProjs( idFile* file )
{
	decalProjs.Clear();
	uint32 chunkBytes = 0;
	if( file->ReadBig( chunkBytes ) != sizeof( chunkBytes ) || chunkBytes > 0x7fffffffu )
	{
		common->Warning( "ReadBinaryDecalProjs: bad chunk size %u", chunkBytes );
		return false;
	}
	const int startPos = file->Tell();
	const int fileLen = file->Length();
	const int64 chunkEnd = ( int64 )startPos + ( int64 )chunkBytes;
	if( startPos < 0 || fileLen < 0 || chunkEnd > ( int64 )fileLen )
	{
		common->Warning( "ReadBinaryDecalProjs: chunk exceeds file bounds" );
		return false;
	}

	int numProjs = 0;
	if( file->ReadBig( numProjs ) != sizeof( numProjs ) || numProjs < 0 || numProjs > ( 1 << 20 ) )
	{
		common->Warning( "ReadBinaryDecalProjs: bad numProjs %i", numProjs );
		return false;
	}
	decalProjs.SetNum( numProjs );

	for( int i = 0; i < numProjs; i++ )
	{
		decalProj_t& dp = decalProjs[i];
		idVec4 normInv;
		int numSurfs = 0;
		if( !R_ReadBoundedBinaryString( file, chunkEnd, dp.name )
				|| !R_ReadBoundedBinaryString( file, chunkEnd, dp.materialName )
				|| !R_ReadBinaryVec4( file, dp.sPlane )
				|| !R_ReadBinaryVec4( file, dp.tPlane )
				|| !R_ReadBinaryVec4( file, dp.farFadePlane )
				|| !R_ReadBinaryVec4( file, normInv )
				|| file->ReadBig( dp.heightSharpness ) != sizeof( dp.heightSharpness )
				|| file->ReadBig( dp.opacity ) != sizeof( dp.opacity )
				|| file->ReadBig( dp.decalMode ) != sizeof( dp.decalMode )
				|| file->ReadBig( numSurfs ) != sizeof( numSurfs )
				|| numSurfs < 0 || ( int64 )numSurfs > ( int64 )( chunkBytes / 8 ) )
		{
			common->Warning( "ReadBinaryDecalProjs: corrupt proj %i", i );
			decalProjs.Clear();
			return false;
		}
		if( !std::isfinite( dp.sPlane.x ) || !std::isfinite( dp.sPlane.y ) || !std::isfinite( dp.sPlane.z ) || !std::isfinite( dp.sPlane.w )
				|| !std::isfinite( dp.tPlane.x ) || !std::isfinite( dp.tPlane.y ) || !std::isfinite( dp.tPlane.z ) || !std::isfinite( dp.tPlane.w )
				|| !std::isfinite( dp.farFadePlane.x ) || !std::isfinite( dp.farFadePlane.y ) || !std::isfinite( dp.farFadePlane.z ) || !std::isfinite( dp.farFadePlane.w )
				|| !std::isfinite( normInv.x ) || !std::isfinite( normInv.y ) || !std::isfinite( normInv.z ) || !std::isfinite( normInv.w )
				|| !std::isfinite( dp.heightSharpness ) || !std::isfinite( dp.opacity ) )
		{
			common->Warning( "ReadBinaryDecalProjs: non-finite float in proj %i", i );
			decalProjs.Clear();
			return false;
		}
		dp.projNormal = normInv.ToVec3();
		dp.invFadeDepth = normInv.w;
		dp.heightSharpness = idMath::ClampFloat( 0.01f, 0.45f, dp.heightSharpness );
		dp.opacity = idMath::ClampFloat( 0.0f, 1.0f, dp.opacity );
		dp.surfaces.SetNum( numSurfs );
		for( int s = 0; s < numSurfs; s++ )
		{
			if( file->ReadBig( dp.surfaces[s].x ) != sizeof( dp.surfaces[s].x )
					|| file->ReadBig( dp.surfaces[s].y ) != sizeof( dp.surfaces[s].y ) )
			{
				common->Warning( "ReadBinaryDecalProjs: truncated host surface %i in proj %i", s, i );
				decalProjs.Clear();
				return false;
			}
		}

		int numFallback = 0;
		if( file->ReadBig( numFallback ) != sizeof( numFallback ) || numFallback < 0 || ( int64 )numFallback > ( int64 )( chunkBytes / 8 ) )
		{
			common->Warning( "ReadBinaryDecalProjs: bad fallback count in proj %i", i );
			decalProjs.Clear();
			return false;
		}
		dp.fallbackSurfaces.SetNum( numFallback );
		for( int s = 0; s < numFallback; s++ )
		{
			if( file->ReadBig( dp.fallbackSurfaces[s].x ) != sizeof( dp.fallbackSurfaces[s].x )
					|| file->ReadBig( dp.fallbackSurfaces[s].y ) != sizeof( dp.fallbackSurfaces[s].y ) )
			{
				common->Warning( "ReadBinaryDecalProjs: truncated fallback surface %i in proj %i", s, i );
				decalProjs.Clear();
				return false;
			}
		}
	}

	if( file->Tell() != startPos + ( int )chunkBytes )
	{
		if( file->Seek( startPos + ( int )chunkBytes, FS_SEEK_SET ) != 0 )
		{
			decalProjs.Clear();
			return false;
		}
	}
	return true;
}

void idRenderWorldLocal::RebuildDecalProjLookup()
{
	decalProjRuntimes.Clear();
	areaSurfaceToDecalProj.Clear();
	if( decalProjs.Num() == 0 || numPortalAreas <= 0 )
	{
		return;
	}

	idList<int, TAG_RENDER> areaSurfaceCounts;
	areaSurfaceCounts.SetNum( numPortalAreas );
	for( int i = 0; i < numPortalAreas; i++ )
	{
		areaSurfaceCounts[i] = 0;
	}
	for( int i = 0; i < localModels.Num(); i++ )
	{
		const int areaNum = R_AreaNumForModelName( localModels[i]->Name() );
		if( areaNum >= 0 && areaNum < numPortalAreas )
		{
			areaSurfaceCounts[areaNum] = localModels[i]->NumSurfaces();
		}
	}
	areaSurfaceToDecalProj.SetNum( numPortalAreas );

	auto ensureSlot = [&]( int areaNum, int surfNum ) -> int&
	{
		idList<int, TAG_RENDER>& areaMap = areaSurfaceToDecalProj[areaNum];
		if( surfNum >= areaMap.Num() )
		{
			const int oldNum = areaMap.Num();
			areaMap.SetNum( surfNum + 1 );
			for( int k = oldNum; k < areaMap.Num(); k++ )
			{
				areaMap[k] = 0;
			}
		}
		return areaMap[surfNum];
	};

	bool hitRuntimeLimit = false;
	for( int pIdx = 0; pIdx < decalProjs.Num(); pIdx++ )
	{
		const decalProj_t& dp = decalProjs[pIdx];
		const idMaterial* mat = declManager->FindMaterial( dp.materialName );
		idImage* bumpImg = NULL;
		idImage* specImg = NULL;
		idImage* diffImg = NULL;
		idImage* ambImg = NULL;
		bool hasRmaodB = false;

		if( mat != NULL )
		{
			for( int s = 0; s < mat->GetNumStages(); s++ )
			{
				const shaderStage_t* stage = mat->GetStage( s );
				if( stage->texture.image == NULL )
				{
					continue;
				}
				if( bumpImg == NULL && stage->lighting == SL_BUMP )
				{
					bumpImg = stage->texture.image;
				}
				else if( specImg == NULL && stage->lighting == SL_SPECULAR )
				{
					specImg = stage->texture.image;
				}
				else if( diffImg == NULL && stage->lighting == SL_DIFFUSE )
				{
					diffImg = stage->texture.image;
				}
				else if( ambImg == NULL && stage->lighting == SL_AMBIENT )
				{
					ambImg = stage->texture.image;
				}
			}
		}

		if( bumpImg == NULL )
		{
			bumpImg = globalImages->flatNormalMap;
		}
		const bool hasAuthoredSpec = ( specImg != NULL && specImg != globalImages->blackImage );
		if( hasAuthoredSpec )
		{
			const textureUsage_t u = specImg->GetUsage();
			if( u == TD_SPECULAR_PBR_RMAOD )
			{
				hasRmaodB = true;
			}
		}
		else
		{
			specImg = globalImages->defaultRmaoImage;
		}

		idImage* chosenDiff = ( diffImg != NULL ) ? diffImg : ambImg;
		if( chosenDiff == NULL )
		{
			chosenDiff = globalImages->whiteImage;
		}

		// One runtime entry per (projector, area) with planes shifted into the area model's chunk-local coordinates
		idList<idVec2i, TAG_RENDER> areaToRuntime;	// ( areaNum, 1-based runtimeId )
		for( int s = 0; s < dp.surfaces.Num(); s++ )
		{
			const int areaNum = dp.surfaces[s].x;
			const int surfNum = dp.surfaces[s].y;
			if( areaNum < 0 || areaNum >= numPortalAreas || surfNum < 0 || surfNum >= areaSurfaceCounts[areaNum] )
			{
				continue;
			}

			int runtimeId = 0;
			for( int k = 0; k < areaToRuntime.Num(); k++ )
			{
				if( areaToRuntime[k].x == areaNum )
				{
					runtimeId = areaToRuntime[k].y;
					break;
				}
			}
			if( runtimeId == 0 )
			{
				if( decalProjRuntimes.Num() >= 0xFFFF )
				{
					common->Warning( "RebuildDecalProjLookup: reached 65535 decalProj runtime limit" );
					hitRuntimeLimit = true;
					break;
				}
				const idVec3 chunkOrigin = ( areaNum < areaChunks.Num() ) ? areaChunks[areaNum].origin : vec3_zero;
				decalProjRuntime_t& rt = decalProjRuntimes.Alloc();
				rt.sPlane = dp.sPlane;
				rt.sPlane.w += rt.sPlane.ToVec3() * chunkOrigin;
				rt.tPlane = dp.tPlane;
				rt.tPlane.w += rt.tPlane.ToVec3() * chunkOrigin;
				rt.farFadePlane = dp.farFadePlane;
				rt.farFadePlane.w += rt.farFadePlane.ToVec3() * chunkOrigin;
				rt.projNormal = dp.projNormal;
				rt.invFadeDepth = dp.invFadeDepth;
				rt.heightSharpness = dp.heightSharpness;
				rt.opacity = dp.opacity;
				rt.decalMode = dp.decalMode;
				rt.material = mat;
				rt.bumpImage = bumpImg;
				rt.specularImage = specImg;
				rt.diffuseImage = chosenDiff;
				rt.diffuseColor.Set( 1.0f, 1.0f, 1.0f );
				if( hasAuthoredSpec )
				{
					rt.specularColor.Set( 1.0f, 1.0f, 1.0f );
				}
				else
				{
					rt.specularColor.Zero();
				}
				rt.hasRmaodB = hasRmaodB;

				runtimeId = decalProjRuntimes.Num();	// 1-based!
				areaToRuntime.Append( idVec2i( areaNum, runtimeId ) );
			}
			ensureSlot( areaNum, surfNum ) = runtimeId;
		}

		for( int s = 0; s < dp.fallbackSurfaces.Num(); s++ )
		{
			const int areaNum = dp.fallbackSurfaces[s].x;
			const int surfNum = dp.fallbackSurfaces[s].y;
			if( areaNum < 0 || areaNum >= numPortalAreas || surfNum < 0 || surfNum >= areaSurfaceCounts[areaNum] )
			{
				continue;
			}
			if( hitRuntimeLimit )
			{
				bool areaHasRuntime = false;
				for( int k = 0; k < areaToRuntime.Num(); k++ )
				{
					if( areaToRuntime[k].x == areaNum )
					{
						areaHasRuntime = true;
						break;
					}
				}
				if( !areaHasRuntime )
				{
					continue;
				}
			}
			int& slot = ensureSlot( areaNum, surfNum );
			if( slot == 0 )
			{
				slot = -1;
			}
		}
		if( hitRuntimeLimit )
		{
			break;
		}
	}
}

uint16 idRenderWorldLocal::FindDecalProjForAreaSurface( int areaNum, int surfaceNum, bool& isFallback ) const
{
	isFallback = false;
	if( areaNum < 0 || areaNum >= areaSurfaceToDecalProj.Num() )
	{
		return 0;
	}
	const idList<int, TAG_RENDER>& areaMap = areaSurfaceToDecalProj[areaNum];
	if( surfaceNum < 0 || surfaceNum >= areaMap.Num() )
	{
		return 0;
	}
	const int val = areaMap[surfaceNum];
	if( val < 0 )
	{
		isFallback = true;
		return 0;
	}
	return ( uint16 )val;
}

const decalProjRuntime_t* idRenderWorldLocal::GetDecalProjRuntime( uint16 decalProjId ) const
{
	if( decalProjId == 0 || ( int )decalProjId > decalProjRuntimes.Num() )
	{
		return NULL;
	}
	return &decalProjRuntimes[ ( int )decalProjId - 1 ];
}
// ---- END WP-DL1 ----

// ---- WP-SL5: ASCII .proc sharePlaces parser & Candidate (B) (material, 512-cell) area stamping ----

static double R_ParseExactProcDouble( idLexer* src )
{
	double val = 0.0;
	src->ParseFloat( NULL, &val );
	return val;
}

void idRenderWorldLocal::ParseSharePlaces( idLexer* src )
{
	shareChunks.Clear();
	sharePlaces.Clear();
	shareAreaBounds.Clear();
	shareAreaStats.Clear();
	shareStamped = false;
	shareStampedCopies = 0;
	shareStampedSurfaces = 0;
	shareStampedVerts = 0;
	shareStampedBytes = 0;

	src->ExpectTokenString( "{" );

	const int numChunks     = src->ParseInt();
	const int numPlaces     = src->ParseInt();
	const int numAreaBounds = src->ParseInt();
	if( numChunks < 0 || numChunks > ( 1 << 16 ) ||
		numPlaces < 0 || numPlaces > ( 1 << 22 ) ||
		numAreaBounds < 0 || numAreaBounds > PROC_MAX_AREA_CHUNKS )
	{
		src->Error( "ParseSharePlaces: invalid counts (chunks=%i places=%i areaBounds=%i)",
					numChunks, numPlaces, numAreaBounds );
		return;
	}

	idToken tok;
	shareChunks.SetNum( numChunks );
	for( int i = 0; i < numChunks; ++i )
	{
		src->ExpectTokenType( TT_STRING, 0, &tok );
		shareChunks[ i ].modelName = tok.c_str();
	}

	static constexpr double kMaxShareOriginCoord = ( double )MAX_WORLD_COORD * 4.0;
	sharePlaces.SetGranularity( 1024 );
	for( int i = 0; i < numPlaces; ++i )
	{
		sharePlace_t sp;
		src->ExpectTokenString( "(" );
		sp.chunkIndex = src->ParseInt();
		sp.flags      = ( uint32_t )src->ParseInt();
		sp.areaNum    = src->ParseInt();
		for( int k = 0; k < 3; ++k )
		{
			sp.origin[ k ] = R_ParseExactProcDouble( src );
		}
		for( int k = 0; k < 9; ++k )
		{
			sp.rotation[ k ] = R_ParseExactProcDouble( src );
		}
		src->ExpectTokenString( ")" );
		if( sp.chunkIndex < 0 || sp.chunkIndex >= numChunks )
		{
			src->Error( "ParseSharePlaces: place[%i] chunkIndex %i OOB (%i)", i, ( int )sp.chunkIndex, numChunks );
			return;
		}
		if( ( sp.flags & ~BPRC_KNOWN_SHARE_PLACE_FLAGS ) != 0u )
		{
			src->Error( "ParseSharePlaces: place[%i] unknown flags 0x%x", i, ( unsigned int )sp.flags );
			return;
		}
		if( sp.areaNum < -1 || ( numPortalAreas > 0 && sp.areaNum >= numPortalAreas ) )
		{
			src->Error( "ParseSharePlaces: place[%i] areaNum %i OOB (%i)", i, ( int )sp.areaNum, numPortalAreas );
			return;
		}
		for( int k = 0; k < 3; ++k )
		{
			if( !std::isfinite( sp.origin[ k ] ) || std::fabs( sp.origin[ k ] ) > kMaxShareOriginCoord )
			{
				src->Error( "ParseSharePlaces: place[%i] invalid origin[%i]", i, k );
				return;
			}
		}
		if( !MapShare_CheckRigid( sp.rotation ) )
		{
			src->Error( "ParseSharePlaces: place[%i] non-rigid rotation", i );
			return;
		}
		sharePlaces.Append( sp );
	}

	shareAreaBounds.SetNum( numAreaBounds );
	for( int i = 0; i < numAreaBounds; ++i )
	{
		shareAreaBounds_t& ab = shareAreaBounds[ i ];
		src->ExpectTokenString( "areaBounds" );
		src->ExpectTokenString( "(" );
		ab.areaNum = src->ParseInt();
		ab.bounds[ 0 ][ 0 ] = src->ParseFloat();
		ab.bounds[ 0 ][ 1 ] = src->ParseFloat();
		ab.bounds[ 0 ][ 2 ] = src->ParseFloat();
		ab.bounds[ 1 ][ 0 ] = src->ParseFloat();
		ab.bounds[ 1 ][ 1 ] = src->ParseFloat();
		ab.bounds[ 1 ][ 2 ] = src->ParseFloat();
		src->ExpectTokenString( ")" );
		if( ab.areaNum < 0 || ( numPortalAreas > 0 && ab.areaNum >= numPortalAreas ) )
		{
			src->Error( "ParseSharePlaces: areaBounds[%i] areaNum %i OOB (%i)", i, ( int )ab.areaNum, numPortalAreas );
			return;
		}
		for( int k = 0; k < 3; ++k )
		{
			if( !std::isfinite( ab.bounds[ 0 ][ k ] ) || !std::isfinite( ab.bounds[ 1 ][ k ] ) ||
				ab.bounds[ 0 ][ k ] > ab.bounds[ 1 ][ k ] )
			{
				src->Error( "ParseSharePlaces: areaBounds[%i] invalid bounds", i );
				return;
			}
		}
	}

	src->ExpectTokenString( "}" );
}

void idRenderWorldLocal::StampSharePlaces( bool registerNewAreaModels )
{
	// Gate SL5-D: never double-stamp on retained-map reload / restartMap
	if( shareStamped )
	{
		return;
	}

	shareAreaStats.Clear();
	shareStampedCopies   = 0;
	shareStampedSurfaces = 0;
	shareStampedVerts    = 0;
	shareStampedBytes    = 0;

	if( sharePlaces.Num() == 0 && shareAreaBounds.Num() == 0 )
	{
		shareStamped = true;
		return;
	}
	if( numPortalAreas <= 0 )
	{
		shareStamped = true;
		return;
	}

	// Build area -> idRenderModelStatic* map (last "_area<N>" in localModels wins, matching SetAreaChunk)
	std::vector<idRenderModelStatic*> areaModels( ( size_t )numPortalAreas, NULL );
	for( int i = 0; i < localModels.Num(); ++i )
	{
		idRenderModel* m = localModels[ i ];
		if( m == NULL )
		{
			continue;
		}
		const int a = R_AreaNumForModelName( m->Name() );
		if( a >= 0 && a < numPortalAreas )
		{
			areaModels[ ( size_t )a ] = m->AsStaticModel();
		}
	}

	auto ensureAreaModel = [&]( int areaNum ) -> idRenderModelStatic*
	{
		if( areaModels[ ( size_t )areaNum ] != NULL )
		{
			return areaModels[ ( size_t )areaNum ];
		}
		idRenderModelStatic* created = new( TAG_MODEL ) idRenderModelStatic();
		created->InitEmpty( va( "_area%i", areaNum ) );
		created->SetUbcProcModelData( bounds_zero, mapTimeStamp, true, false, false, false, false, false, false );
		if( registerNewAreaModels && renderModelManager != NULL )
		{
			renderModelManager->AddModel( created );
		}
		localModels.Append( created );
		areaModels[ ( size_t )areaNum ] = created;
		return created;
	};

	auto snapChunkOrigin = []( const idBounds& b ) -> idVec3
	{
		idVec3 origin = vec3_origin;
		if( !b.IsCleared() )
		{
			for( int k = 0; k < 3; ++k )
			{
				const double center = ( ( double )b[ 0 ][ k ] + ( double )b[ 1 ][ k ] ) * 0.5;
				origin[ k ] = ( float )( PROC_AREA_CHUNK_SNAP * std::floor( center / PROC_AREA_CHUNK_SNAP + 0.5 ) );
			}
		}
		return origin;
	};

	// Phase 1 — C-22 exact visible-hull area bounds (must run BEFORE AddWorldModelEntities derives globalBounds!)
	for( int i = 0; i < shareAreaBounds.Num(); ++i )
	{
		const shareAreaBounds_t& sab = shareAreaBounds[ i ];
		if( sab.areaNum < 0 || sab.areaNum >= numPortalAreas )
		{
			continue;
		}
		if( sab.bounds.IsCleared() ||
			!std::isfinite( sab.bounds[ 0 ][ 0 ] ) || !std::isfinite( sab.bounds[ 0 ][ 1 ] ) || !std::isfinite( sab.bounds[ 0 ][ 2 ] ) ||
			!std::isfinite( sab.bounds[ 1 ][ 0 ] ) || !std::isfinite( sab.bounds[ 1 ][ 1 ] ) || !std::isfinite( sab.bounds[ 1 ][ 2 ] ) )
		{
			continue;
		}

		idRenderModelStatic* areaModel = ensureAreaModel( sab.areaNum );
		const bool hadWorldSurfs = ( areaModel != NULL && areaModel->NumSurfaces() > 0 );
		const bool chunkValid    = ( sab.areaNum < areaChunks.Num() && areaChunks[ sab.areaNum ].valid );

		if( !chunkValid || !hadWorldSurfs )
		{
			// Copy-only area (no world surfaces of its own): establish snapped chunkOrigin and exact C-22 absBounds
			// without polluting bounds with the placeholder (0,0,0) box from an empty area model.
			const idVec3 chunkOrigin = snapChunkOrigin( sab.bounds );
			SetAreaChunk( sab.areaNum, chunkOrigin, sab.bounds );
		}
		else
		{
			// Existing area with world surfaces: preserve chunkOrigin (existing vertices are relative to it)
			// and expand absBounds to include exact C-22 visible-hull union.
			idBounds expanded = areaChunks[ sab.areaNum ].absBounds;
			expanded.AddBounds( sab.bounds );
			SetAreaChunk( sab.areaNum, areaChunks[ sab.areaNum ].origin, expanded );
		}
	}

	// WP-SL5 (BLOCKER-4): guarantee every portal area has an _area<N> model and valid areaChunks[a]
	// before any early return (e.g. r_shareStamp 0, caulk-only placements, or missing chunk models),
	// so AddWorldModelEntities() never aborts on a copy-only area omitted from MODL.
	for( int a = 0; a < numPortalAreas; ++a )
	{
		if( areaModels[ ( size_t )a ] == NULL )
		{
			ensureAreaModel( a );
		}
		if( a >= areaChunks.Num() || !areaChunks[ a ].valid )
		{
			SetAreaChunk( a, vec3_origin, bounds_zero );
		}
	}

	if( !r_shareStamp.GetBool() || sharePlaces.Num() == 0 )
	{
		shareStamped = true;
		return;
	}

	// Group eligible single-area share records first, then resolve ONLY chunks referenced by stampable records
	// from localModels front-to-back (SL3 §2.7.4 / Fable m1 & m8: never look up or warn on NOTHING_TO_DRAW chunks
	// and never call FindModel() which registers default placeholder models).
	static constexpr uint32_t kSkipPlaceFlags =
		PROC_SHARE_PLACE_EMITTED_IN_WORLD | PROC_SHARE_PLACE_NO_AREA | PROC_SHARE_PLACE_NOTHING_TO_DRAW;

	std::vector<uint8_t> chunkNeeded( ( size_t )shareChunks.Num(), 0u );
	for( int r = 0; r < sharePlaces.Num(); ++r )
	{
		const sharePlace_t& rec = sharePlaces[ r ];
		if( ( rec.flags & kSkipPlaceFlags ) != 0u )
		{
			continue;
		}
		if( rec.areaNum < 0 || rec.areaNum >= numPortalAreas )
		{
			continue;
		}
		if( rec.chunkIndex < 0 || rec.chunkIndex >= shareChunks.Num() )
		{
			continue;
		}
		chunkNeeded[ ( size_t )rec.chunkIndex ] = 1u;
	}

	std::vector<const idRenderModel*> chunkModels( ( size_t )shareChunks.Num(), NULL );
	for( int c = 0; c < shareChunks.Num(); ++c )
	{
		if( chunkNeeded[ ( size_t )c ] == 0u )
		{
			continue;
		}
		const char* cname = shareChunks[ c ].modelName.c_str();
		if( cname == NULL || cname[ 0 ] == '\0' )
		{
			continue;
		}
		const idRenderModel* found = NULL;
		for( int i = 0; i < localModels.Num(); ++i )
		{
			if( localModels[ i ] != NULL && idStr::Icmp( localModels[ i ]->Name(), cname ) == 0 )
			{
				found = localModels[ i ];
				break;
			}
		}
		if( found == NULL )
		{
			common->Warning( "StampSharePlaces: missing chunk model '%s'; skipping its placements", cname );
		}
		chunkModels[ ( size_t )c ] = found;
	}

	std::vector<std::vector<int>> areaRecords( ( size_t )numPortalAreas );
	for( int r = 0; r < sharePlaces.Num(); ++r )
	{
		const sharePlace_t& rec = sharePlaces[ r ];
		if( ( rec.flags & kSkipPlaceFlags ) != 0u )
		{
			continue;
		}
		if( rec.areaNum < 0 || rec.areaNum >= numPortalAreas )
		{
			continue;
		}
		if( rec.chunkIndex < 0 || rec.chunkIndex >= shareChunks.Num() )
		{
			continue;
		}
		if( chunkModels[ ( size_t )rec.chunkIndex ] == NULL )
		{
			continue;
		}
		areaRecords[ ( size_t )rec.areaNum ].push_back( r );
	}

	struct stampBucketKey_t
	{
		const idMaterial* material;
		int32_t           cellX;
		int32_t           cellY;
		int32_t           cellZ;

		bool operator==( const stampBucketKey_t& o ) const noexcept
		{
			return material == o.material && cellX == o.cellX && cellY == o.cellY && cellZ == o.cellZ;
		}
	};

	struct stampBucketKeyHash_t
	{
		size_t operator()( const stampBucketKey_t& k ) const noexcept
		{
			uint64_t h = 14695981039346656037ULL;
			const uintptr_t mp = reinterpret_cast<uintptr_t>( k.material );
			h = ( h ^ ( uint64_t )mp ) * 1099511628211ULL;
			h = ( h ^ ( uint64_t )( uint32_t )k.cellX ) * 1099511628211ULL;
			h = ( h ^ ( uint64_t )( uint32_t )k.cellY ) * 1099511628211ULL;
			h = ( h ^ ( uint64_t )( uint32_t )k.cellZ ) * 1099511628211ULL;
			return ( size_t )h;
		}
	};

	struct stampBucketChunk_t
	{
		uint32_t                chunkId = 0u;
		std::vector<idDrawVert> verts;
		std::vector<triIndex_t> indexes;
	};

	struct stampBucket_t
	{
		stampBucketKey_t                key;
		std::vector<stampBucketChunk_t> chunks;
	};

	struct vertRemapSlot_t
	{
		uint64_t   token = 0ULL;
		triIndex_t mappedIdx = 0u;
	};

	struct discreteStampSurf_t
	{
		const idMaterial*       material = NULL;
		std::vector<idDrawVert> verts;
		std::vector<triIndex_t> indexes;
	};

	static constexpr size_t kMaxVertsPerStampedSurface = 65535u;
	std::vector<idDrawVert>      transformedVerts;
	std::vector<vertRemapSlot_t> vertRemap;
	// WP-SL5 (BLOCKER-1): surfStampSeq MUST persist across portal areas because vertRemap is reused across areas.
	uint32_t                     surfStampSeq = 0u;

	// Phase 2 — C-8 (material, 512-cell) bucketed stamping per area
	for( int a = 0; a < numPortalAreas; ++a )
	{
		const std::vector<int>& recs = areaRecords[ ( size_t )a ];
		if( recs.empty() )
		{
			continue;
		}

		idRenderModelStatic* areaModel = ensureAreaModel( a );
		if( areaModel == NULL )
		{
			continue;
		}

		// Ensure areaChunks[a] has a valid chunk origin even if shareAreaBounds omitted area a
		if( a >= areaChunks.Num() || !areaChunks[ a ].valid )
		{
			const sharePlace_t& firstRec = sharePlaces[ recs[ 0 ] ];
			idBounds fallbackBounds;
			fallbackBounds.Clear();
			fallbackBounds.AddPoint( idVec3( ( float )firstRec.origin[ 0 ], ( float )firstRec.origin[ 1 ], ( float )firstRec.origin[ 2 ] ) );
			SetAreaChunk( a, snapChunkOrigin( fallbackBounds ), fallbackBounds );
		}

		const idVec3 chunkOriginF = areaChunks[ a ].origin;
		const double areaChunkOrigin[ 3 ] =
		{
			( double )chunkOriginF.x,
			( double )chunkOriginF.y,
			( double )chunkOriginF.z
		};

		std::unordered_map<stampBucketKey_t, size_t, stampBucketKeyHash_t> bucketIndexMap;
		std::vector<stampBucket_t> buckets;
		std::vector<discreteStampSurf_t> discreteSurfs;
		uint32_t nextChunkId = 1u;

		for( size_t ri = 0; ri < recs.size(); ++ri )
		{
			const sharePlace_t& rec = sharePlaces[ recs[ ri ] ];
			const idRenderModel* chunkModel = chunkModels[ ( size_t )rec.chunkIndex ];
			const double* R = rec.rotation;
			const double relOrigin[ 3 ] =
			{
				rec.origin[ 0 ] - areaChunkOrigin[ 0 ],
				rec.origin[ 1 ] - areaChunkOrigin[ 1 ],
				rec.origin[ 2 ] - areaChunkOrigin[ 2 ]
			};

			const int numChunkSurfs = chunkModel->NumSurfaces();
			for( int s = 0; s < numChunkSurfs; ++s )
			{
				const modelSurface_t* srcSurf = chunkModel->Surface( s );
				if( srcSurf == NULL || srcSurf->shader == NULL || srcSurf->geometry == NULL )
				{
					continue;
				}
				const srfTriangles_t* srcTri = srcSurf->geometry;
				if( srcTri->numVerts <= 0 || srcTri->numIndexes < 3 || srcTri->verts == NULL || srcTri->indexes == NULL )
				{
					continue;
				}

				// Transform all vertices of this chunk surface ONCE in IEEE-754 double matching MapShare_TransformPoint/Vector
				transformedVerts.resize( ( size_t )srcTri->numVerts );
				for( int v = 0; v < srcTri->numVerts; ++v )
				{
					const idDrawVert& sv = srcTri->verts[ v ];
					idDrawVert& dv = transformedVerts[ ( size_t )v ];
					dv.Clear();

					const double px = ( double )sv.xyz.x;
					const double py = ( double )sv.xyz.y;
					const double pz = ( double )sv.xyz.z;
					const double qx = ( R[ 0 ] * px + R[ 3 ] * py ) + R[ 6 ] * pz + relOrigin[ 0 ];
					const double qy = ( R[ 1 ] * px + R[ 4 ] * py ) + R[ 7 ] * pz + relOrigin[ 1 ];
					const double qz = ( R[ 2 ] * px + R[ 5 ] * py ) + R[ 8 ] * pz + relOrigin[ 2 ];
					dv.xyz.Set( ( float )qx, ( float )qy, ( float )qz );

					dv.SetTexCoordNative( sv.GetTexCoordNativeS(), sv.GetTexCoordNativeT() );

					const idVec3 sn = sv.GetNormal();
					double rnx = ( R[ 0 ] * ( double )sn.x + R[ 3 ] * ( double )sn.y ) + R[ 6 ] * ( double )sn.z;
					double rny = ( R[ 1 ] * ( double )sn.x + R[ 4 ] * ( double )sn.y ) + R[ 7 ] * ( double )sn.z;
					double rnz = ( R[ 2 ] * ( double )sn.x + R[ 5 ] * ( double )sn.y ) + R[ 8 ] * ( double )sn.z;
					const double nLen = std::sqrt( rnx * rnx + rny * rny + rnz * rnz );
					if( nLen > 1e-12 )
					{
						rnx /= nLen; rny /= nLen; rnz /= nLen;
					}
					dv.SetNormal( ( float )rnx, ( float )rny, ( float )rnz );
					dv.normal[ 3 ] = sv.normal[ 3 ];

					const idVec3 st = sv.GetTangent();
					double rtx = ( R[ 0 ] * ( double )st.x + R[ 3 ] * ( double )st.y ) + R[ 6 ] * ( double )st.z;
					double rty = ( R[ 1 ] * ( double )st.x + R[ 4 ] * ( double )st.y ) + R[ 7 ] * ( double )st.z;
					double rtz = ( R[ 2 ] * ( double )st.x + R[ 5 ] * ( double )st.y ) + R[ 8 ] * ( double )st.z;
					const double tLen = std::sqrt( rtx * rtx + rty * rty + rtz * rtz );
					if( tLen > 1e-12 )
					{
						rtx /= tLen; rty /= tLen; rtz /= tLen;
					}
					dv.SetTangent( ( float )rtx, ( float )rty, ( float )rtz );
					dv.tangent[ 3 ] = sv.tangent[ 3 ]; // preserves exact bitangent sign bit

					std::memcpy( dv.color,  sv.color,  sizeof( dv.color ) );
					std::memcpy( dv.color2, sv.color2, sizeof( dv.color2 ) );
				}

				// WP-SL5 (BLOCKER-2): discrete & deform shaders (tube, flare, autosprite, eyeball, turb, move, expand)
				// must never be split across 512-cell boundaries or merged across copies. Emit 1:1 verbatim copy.
				if( srcSurf->shader->IsDiscrete() || srcSurf->shader->Deform() != DFRM_NONE )
				{
					discreteStampSurf_t ds;
					ds.material = srcSurf->shader;
					ds.verts.assign( transformedVerts.begin(), transformedVerts.end() );
					ds.indexes.assign( srcTri->indexes, srcTri->indexes + srcTri->numIndexes );
					discreteSurfs.push_back( std::move( ds ) );
					continue;
				}

				if( vertRemap.size() < ( size_t )srcTri->numVerts )
				{
					vertRemap.resize( ( size_t )srcTri->numVerts );
				}
				if( surfStampSeq == UINT32_MAX )
				{
					for( size_t vi = 0; vi < vertRemap.size(); ++vi )
					{
						vertRemap[ vi ].token = 0ULL;
					}
					surfStampSeq = 0u;
				}
				++surfStampSeq;

				// Bucket every triangle by (material, floor(triCenterWorld / 512.0))
				for( int t = 0; t + 2 < srcTri->numIndexes; t += 3 )
				{
					const triIndex_t i0 = srcTri->indexes[ t + 0 ];
					const triIndex_t i1 = srcTri->indexes[ t + 1 ];
					const triIndex_t i2 = srcTri->indexes[ t + 2 ];
					if( ( int )i0 >= srcTri->numVerts || ( int )i1 >= srcTri->numVerts || ( int )i2 >= srcTri->numVerts )
					{
						continue;
					}
					const idVec3& p0 = transformedVerts[ i0 ].xyz;
					const idVec3& p1 = transformedVerts[ i1 ].xyz;
					const idVec3& p2 = transformedVerts[ i2 ].xyz;

					const double cx = ( ( double )p0.x + ( double )p1.x + ( double )p2.x ) * ( 1.0 / 3.0 ) + areaChunkOrigin[ 0 ];
					const double cy = ( ( double )p0.y + ( double )p1.y + ( double )p2.y ) * ( 1.0 / 3.0 ) + areaChunkOrigin[ 1 ];
					const double cz = ( ( double )p0.z + ( double )p1.z + ( double )p2.z ) * ( 1.0 / 3.0 ) + areaChunkOrigin[ 2 ];

					stampBucketKey_t key;
					key.material = srcSurf->shader;
					key.cellX    = ( int32_t )std::floor( cx / 512.0 );
					key.cellY    = ( int32_t )std::floor( cy / 512.0 );
					key.cellZ    = ( int32_t )std::floor( cz / 512.0 );

					size_t bucketIdx = 0;
					auto it = bucketIndexMap.find( key );
					if( it == bucketIndexMap.end() )
					{
						bucketIdx = buckets.size();
						bucketIndexMap.emplace( key, bucketIdx );
						buckets.emplace_back();
						buckets.back().key = key;
						buckets.back().chunks.emplace_back();
						buckets.back().chunks.back().chunkId = nextChunkId++;
					}
					else
					{
						bucketIdx = it->second;
					}

					stampBucket_t& bucket = buckets[ bucketIdx ];
					if( bucket.chunks.back().verts.size() + 3u > kMaxVertsPerStampedSurface )
					{
						bucket.chunks.emplace_back();
						bucket.chunks.back().chunkId = nextChunkId++;
					}
					stampBucketChunk_t& dstChunk = bucket.chunks.back();
					const uint64_t remapToken = ( ( uint64_t )surfStampSeq << 32 ) | ( uint64_t )dstChunk.chunkId;

					const triIndex_t srcTris[ 3 ] = { i0, i1, i2 };
					for( int k = 0; k < 3; ++k )
					{
						const triIndex_t svIdx = srcTris[ k ];
						vertRemapSlot_t& slot = vertRemap[ svIdx ];
						triIndex_t dstIdx = 0u;
						if( slot.token == remapToken )
						{
							dstIdx = slot.mappedIdx;
						}
						else
						{
							dstIdx = ( triIndex_t )dstChunk.verts.size();
							dstChunk.verts.push_back( transformedVerts[ svIdx ] );
							slot.token     = remapToken;
							slot.mappedIdx = dstIdx;
						}
						dstChunk.indexes.push_back( dstIdx );
					}
				}
			}
		}

		if( buckets.empty() && discreteSurfs.empty() )
		{
			continue;
		}

		// Deterministic output order: (materialName, cellX, cellY, cellZ)
		std::vector<size_t> bucketOrder( buckets.size() );
		for( size_t i = 0; i < buckets.size(); ++i )
		{
			bucketOrder[ i ] = i;
		}
		std::sort( bucketOrder.begin(), bucketOrder.end(), [&]( size_t lhs, size_t rhs ) -> bool
		{
			const stampBucketKey_t& ka = buckets[ lhs ].key;
			const stampBucketKey_t& kb = buckets[ rhs ].key;
			const int cmp = idStr::Cmp( ka.material->GetName(), kb.material->GetName() );
			if( cmp != 0 )
			{
				return cmp < 0;
			}
			if( ka.cellX != kb.cellX ) { return ka.cellX < kb.cellX; }
			if( ka.cellY != kb.cellY ) { return ka.cellY < kb.cellY; }
			return ka.cellZ < kb.cellZ;
		} );

		const bool areaIsBprocRef = IsBprocReferencedModel( areaModel );
		const int preStampNumSurfs = areaModel->NumSurfaces();
		shareAreaStats_t areaStat;
		areaStat.areaNum = a;
		areaStat.copies  = ( int )recs.size();

		auto emitStampedSurf = [&]( const idMaterial* material,
									const std::vector<idDrawVert>& verts,
									const std::vector<triIndex_t>& indexes )
		{
			if( verts.empty() || indexes.empty() )
			{
				return;
			}

			srfTriangles_t* tri = R_AllocStaticTriSurf();
			R_AllocStaticTriSurfVerts( tri, ( int )verts.size() );
			R_AllocStaticTriSurfIndexes( tri, ( int )indexes.size() );
			tri->numVerts           = ( int )verts.size();
			tri->numIndexes         = ( int )indexes.size();
			tri->tangentsCalculated = true;
			tri->generateNormals    = false;
			std::memcpy( tri->verts, verts.data(), verts.size() * sizeof( idDrawVert ) );
			std::memcpy( tri->indexes, indexes.data(), indexes.size() * sizeof( triIndex_t ) );

			R_BoundTriSurf( tri );
			R_CreateMaskedOcclusionCullingTris( tri );

			if( areaIsBprocRef )
			{
				TrackBprocStampedTri( tri );
			}

			modelSurface_t surf;
			surf.id       = areaModel->NumSurfaces();
			surf.shader   = material;
			surf.geometry = tri;
			const_cast<idMaterial*>( surf.shader )->AddReference();

			// Strictly append AFTER dmap's surfaces to preserve emissivePanels / decalProjs index tables!
			areaModel->AddSurface( surf );

			const size_t surfBytes = ( size_t )R_TriSurfMemory( tri );
			areaStat.surfaces += 1;
			areaStat.verts    += tri->numVerts;
			areaStat.indexes  += tri->numIndexes;
			areaStat.bytes    += surfBytes;
		};

		for( size_t oi = 0; oi < bucketOrder.size(); ++oi )
		{
			const stampBucket_t& bucket = buckets[ bucketOrder[ oi ] ];
			for( size_t ci = 0; ci < bucket.chunks.size(); ++ci )
			{
				const stampBucketChunk_t& ch = bucket.chunks[ ci ];
				emitStampedSurf( bucket.key.material, ch.verts, ch.indexes );
			}
		}

		for( size_t di = 0; di < discreteSurfs.size(); ++di )
		{
			const discreteStampSurf_t& ds = discreteSurfs[ di ];
			emitStampedSurf( ds.material, ds.verts, ds.indexes );
		}

		// Refresh area model bounds & whole-model rejection flags across ALL surfaces without re-sorting
		// (only widen deformed bounds on newly stamped surfaces so pre-existing dmap surfaces aren't widened twice!)
		if( areaModel->NumSurfaces() > preStampNumSurfs )
		{
			idBounds stampedOnlyBounds;
			R_BoundModelSurfaces( areaModel->surfaces.Ptr() + preStampNumSurfs,
								  areaModel->NumSurfaces() - preStampNumSurfs,
								  stampedOnlyBounds );
		}
		idBounds newLocalBounds;
		if( areaModel->NumSurfaces() == 0 )
		{
			newLocalBounds.Zero();
		}
		else
		{
			newLocalBounds.Clear();
			for( int si = 0; si < areaModel->NumSurfaces(); ++si )
			{
				const modelSurface_t* ms = areaModel->Surface( si );
				if( ms != NULL && ms->geometry != NULL )
				{
					newLocalBounds.AddBounds( ms->geometry->bounds );
				}
			}
			if( newLocalBounds.IsCleared() )
			{
				newLocalBounds.Zero();
			}
		}
		bool hasDraw        = false;
		bool hasInteract    = false;
		bool hasShadow      = false;
		bool hasOccluder    = false;
		bool hasShadowProxy = false;
		for( int si = 0; si < areaModel->NumSurfaces(); ++si )
		{
			const modelSurface_t* ms = areaModel->Surface( si );
			if( ms == NULL || ms->shader == NULL )
			{
				continue;
			}
			if( ms->shader->IsDrawn() )            { hasDraw        = true; }
			if( ms->shader->ReceivesLighting() )   { hasInteract    = true; }
			if( ms->shader->SurfaceCastsShadow() ) { hasShadow      = true; }
			if( ms->shader->IsOccluder() )         { hasOccluder    = true; }
			if( ms->shader->IsShadowProxy() )      { hasShadowProxy = true; }
		}
		areaModel->SetUbcProcModelData( newLocalBounds, areaModel->Timestamp(), true,
										hasDraw, hasInteract, hasShadow, hasOccluder, hasShadowProxy,
										areaIsBprocRef );

		shareAreaStats.Append( areaStat );
		shareStampedCopies   += areaStat.copies;
		shareStampedSurfaces += areaStat.surfaces;
		shareStampedVerts    += areaStat.verts;
		shareStampedBytes    += areaStat.bytes;
	}

	shareStamped = true;
}
// ---- END WP-SL5 ----

void R_ListEmissivePanels_f( const idCmdArgs& args )
{
	const idRenderWorldLocal* world = tr.primaryWorld;
	if( world == NULL )
	{
		common->Printf( "listEmissivePanels: no active primaryWorld\n" );
		return;
	}
	common->Printf( "emissive panels (%i):\n", world->emissivePanels.Num() );
	for( int i = 0; i < world->emissivePanels.Num(); i++ )
	{
		const emissivePanel_t& p = world->emissivePanels[i];
		const char* label = ( p.name.Length() > 0 ) ? p.name.c_str() : "<unnamed>";
		idStr surfStr;
		for( int s = 0; s < p.surfaces.Num(); s++ )
		{
			if( s > 0 )
			{
				surfStr += " ";
			}
			surfStr += va( "(_area%i:%i)", p.surfaces[s].x, p.surfaces[s].y );
		}
		common->Printf( "  [%i] %-24s crc=%u matched=%i color=(%.3f %.3f %.3f) scale=%.3f bake=%.3f surfs=[%s]\n",
						i, label, p.geometryCRC, p.matched ? 1 : 0, p.color.x, p.color.y, p.color.z, p.scale, p.bake, surfStr.c_str() );
	}
}
// ---- END WP-E3 ----

/*
=================
idRenderWorldLocal::FreeDefs

dump all the interactions
=================
*/
void idRenderWorldLocal::FreeDefs()
{
	shadowCacheWorldSerial++;
	generateAllInteractionsCalled = false;

	FreeInteractionIndex();

	// free all lightDefs
	for( int i = 0; i < lightDefs.Num(); i++ )
	{
		idRenderLightLocal* light = lightDefs[i];
		if( light != NULL && light->world == this )
		{
			FreeLightDef( i );
			lightDefs[i] = NULL;
		}
	}
	// WP-EMISSIVE-LIGHTS (F1 P0-2): lightDefs are already freed above; clear proxy metadata without re-freeing stale handles.
	ClearEmissiveProxyLights( false );

	// free all entityDefs
	for( int i = 0; i < entityDefs.Num(); i++ )
	{
		idRenderEntityLocal*	 mod = entityDefs[i];
		if( mod != NULL && mod->world == this )
		{
			FreeEntityDef( i );
			entityDefs[i] = NULL;
		}
	}

	// WP-AD2 (E2): retained-map reload calls FreeDefs() without FreeWorld(); reset pack counts keeping buffers and zero cullHot
	ResetAllAreaEntityPacksKeepBuffers();
	if( cullHot != NULL && cullHotCap > 0 )
	{
		memset( cullHot, 0, ( size_t )cullHotCap * sizeof( renderEntityCullHot_t ) );
	}
	ResetEntityWounds();

	// WP-RR11: retained-map reload clears active splats and areaHasSplats flags
	extern void R_WorldSplatsClear( idRenderWorldLocal* world );
	R_WorldSplatsClear( this );

	// RB: free all envprobeDefs
	for( int i = 0; i < envprobeDefs.Num(); i++ )
	{
		RenderEnvprobeLocal* ep = envprobeDefs[i];
		if( ep != NULL && ep->world == this )
		{
			FreeEnvprobeDef( i );
			envprobeDefs[i] = NULL;
		}
	}
	// RB end

	// ---- TRACK M ( WP-M1b ): free all placed fog volumes, and forget the test volumes made in this world ----
	for( int i = 0; i < mediaDefs.Num(); i++ )
	{
		if( mediaDefs[i] != NULL )
		{
			FreeMediaDef( i );
		}
	}
	mediaDefs.Clear();
	// review L-20: the element table is the map's too ( the primary world is one object reused by every map ): emptied, and its stamp
	// moved, so that no view keeps a volume's history across it
	memset( mediaElements, 0, sizeof( mediaElements ) );
	mediaElementStamp++;
	mediaElementDeclSerial = 0;
	pendingFieldEvents.Clear();
	dynamicEddies.Clear();
	lastStirTimeMs = -1;
	R_MediaVolumesWorldFreed( this );
	// ---- TRACK M end ----

	// ---- WP-SPRITE-FX ( Stage 4 ): free all placed 3D FX volumes ----
	for( int i = 0; i < fxVolumeDefs.Num(); i++ )
	{
		if( fxVolumeDefs[i] != NULL )
		{
			FreeFxVolumeDef( i );
		}
	}
	fxVolumeDefs.Clear();
	R_FxVolumesWorldFreed( this );
	// ---- END WP-SPRITE-FX ----

	// Reset decals and overlays
	for( int i = 0; i < decals.Num(); i++ )
	{
		decals[i].entityHandle = -1;
		decals[i].lastStartTime = 0;
	}
	for( int i = 0; i < overlays.Num(); i++ )
	{
		overlays[i].entityHandle = -1;
		overlays[i].lastStartTime = 0;
	}
}

/*
=================
R_ParseProcDestructObjects

SJ4-A (R1-m11): parses an optional text .proc 'destructObject { <ver> <byteSize> "<hex>"... }'
block into raw DSTR section bytes and validated destructObject_t records.
=================
*/
static void R_ParseProcDestructObjects( idLexer* src, idList<destructObject_t>& outObjects, std::vector<uint8_t>& outDstrBytes )
{
	outObjects.Clear();
	outDstrBytes.clear();

	src->ExpectTokenString( "{" );
	const int ver = src->ParseInt();
	const int byteSize = src->ParseInt();
	if( ver != 1 || byteSize < 0 || byteSize > ( 64 << 20 ) )
	{
		src->Error( "R_ParseProcDestructObjects: invalid version %d or size %d", ver, byteSize );
		return;
	}

	auto hexVal = []( char c ) -> int
	{
		if( c >= '0' && c <= '9' ) { return c - '0'; }
		if( c >= 'a' && c <= 'f' ) { return 10 + ( c - 'a' ); }
		if( c >= 'A' && c <= 'F' ) { return 10 + ( c - 'A' ); }
		return -1;
	};

	outDstrBytes.reserve( ( size_t )byteSize );
	idToken tok;
	while( true )
	{
		if( !src->ReadToken( &tok ) )
		{
			src->Error( "R_ParseProcDestructObjects: unexpected EOF before '}'" );
			return;
		}
		if( tok == "}" )
		{
			break;
		}
		if( tok.type != TT_STRING )
		{
			src->Error( "R_ParseProcDestructObjects: expected hex string chunk or '}', got '%s'", tok.c_str() );
			return;
		}
		const int len = tok.Length();
		if( ( len & 1 ) != 0 )
		{
			src->Error( "R_ParseProcDestructObjects: odd hex chunk length %d", len );
			return;
		}
		for( int i = 0; i < len; i += 2 )
		{
			const int hi = hexVal( tok[i] );
			const int lo = hexVal( tok[i + 1] );
			if( hi < 0 || lo < 0 )
			{
				src->Error( "R_ParseProcDestructObjects: invalid hex digit in chunk" );
				return;
			}
			outDstrBytes.push_back( uint8_t( ( hi << 4 ) | lo ) );
		}
	}

	if( outDstrBytes.size() != ( size_t )byteSize )
	{
		src->Error( "R_ParseProcDestructObjects: decoded size %zu != declared %d", outDstrBytes.size(), byteSize );
		outDstrBytes.clear();
		return;
	}

	if( !outDstrBytes.empty() )
	{
		idStr dstrErr;
		if( !Destruct_DeserializeDstrSection( outDstrBytes.data(), outDstrBytes.size(), outObjects, dstrErr ) )
		{
			src->Error( "R_ParseProcDestructObjects: invalid DSTR payload (%s)", dstrErr.c_str() );
			outObjects.Clear();
			outDstrBytes.clear();
		}
	}
}

/*
=================
idRenderWorldLocal::InitFromMap

A NULL or empty name will make a world without a map model, which
is still useful for displaying a bare model
=================
*/
bool idRenderWorldLocal::InitFromMap( const char* name )
{
	idLexer* 		src;
	idToken			token;
	idRenderModel* 	lastModel;

	// if this is an empty world, initialize manually
	if( !name || !name[0] )
	{
		FreeWorld();
		mapName.Clear();
		ClearWorld();
		return true;
	}

	//puncho - P2b.0.4b: only a map load is a span; a GUI's empty world above adds nothing
	idScopedLoadSpan procSpan( SPAN_RW_PROC );	// ends before SetupLightGrid, whose spans are LIGHTGRID_*

	// load it
	idStrStatic< MAX_OSPATH > filename = name;
	filename.SetFileExtension( PROC_FILE_EXT );

	// check for generated file
	idStrStatic< MAX_OSPATH > generatedFileName = filename;
	generatedFileName.Insert( "generated/", 0 );
	generatedFileName.SetFileExtension( "bproc" );

	// if we are reloading the same map, check the timestamp
	// and try to skip all the work
	ID_TIME_T currentTimeStamp = fileSystem->GetTimestamp( filename );

	if( name == mapName )
	{
		if( fileSystem->InProductionMode() || ( currentTimeStamp != FILE_NOT_FOUND_TIMESTAMP && currentTimeStamp != 0 && currentTimeStamp == mapTimeStamp ) )
		{
			common->Printf( "idRenderWorldLocal::InitFromMap: retaining existing map\n" );
			FreeDefs();
			TouchWorldModels();
			AddWorldModelEntities();
			ClearPortalStates();
			procSpan.End();
			SetupLightGrid();

			// a map restart is a camera cut too: the next main view drops the TAA history
			tr.invalidateViewHistory = true;
			return true;
		}
		common->Printf( "idRenderWorldLocal::InitFromMap: timestamp has changed, reloading.\n" );
	}

	{
		idScopedLoadSpan freeSpan( SPAN_FREE_RW );
		FreeWorld();
	}
	Destruct_ClearLoadedBprocObjects();

	// see if we have a generated version of this
	// versions: 1 BFG, 2 MOC data, 3 vertex colour (opaque white for a surface without), 4 the same
	// plus a chunk origin and absolute bounds after every model blob, 5 area tangents, 6 extensible
	// header flags + length-prefixed optional tagged chunks (emissivePanels, future decalProj).
	static const byte BPROC_VERSION_BFG = 1;
	static const byte BPROC_VERSION_MOC_DATA = 2;
	static const byte BPROC_VERSION_AREA_CHUNKS = 4;
	static const byte BPROC_VERSION_AREA_TANGENTS = 5;		// track F ( F7e ): a world area's tangents across its surfaces
	static const byte BPROC_VERSION_EXTENSIBLE = 6;			// WP-E3 ( Wave 2C ): extensible header flags + tagged optional chunks
	static const byte BPROC_VERSION = BPROC_VERSION_EXTENSIBLE;

	static const unsigned int BPROC_MAGIC_BFG = ( 'P' << 24 ) | ( 'R' << 16 ) | ( 'O' << 8 ) | BPROC_VERSION_BFG;
	static const unsigned int BPROC_MAGIC_MOC_DATA = ( 'P' << 24 ) | ( 'R' << 16 ) | ( 'O' << 8 ) | BPROC_VERSION_MOC_DATA;
	static const unsigned int BPROC_MAGIC_AREA_CHUNKS = ( 'P' << 24 ) | ( 'R' << 16 ) | ( 'O' << 8 ) | BPROC_VERSION_AREA_CHUNKS;		// track F ( F7e )
	static const unsigned int BPROC_MAGIC_AREA_TANGENTS = ( 'P' << 24 ) | ( 'R' << 16 ) | ( 'O' << 8 ) | BPROC_VERSION_AREA_TANGENTS;
	static const unsigned int BPROC_MAGIC = ( 'P' << 24 ) | ( 'R' << 16 ) | ( 'O' << 8 ) | BPROC_VERSION;

	static const uint32 BPROC_FLAG_AREA_TANGENTS = BIT( 0 );

	bool loaded = false;

	// Step 1: try generated/maps/<map>.bproc (scoped so handle closes before any Step 2 write)
	{
		idFileLocal file( fileSystem->OpenFileReadMemory( generatedFileName ) );
		if( file != NULL )
		{
			resolvedFile_t cacheLoc;
			memset( &cacheLoc, 0, sizeof( cacheLoc ) );
			const bool located = fileSystem->LocateFile( generatedFileName, cacheLoc, FSFLAG_SEARCH_DIRS );
			const bool cachedFromPack = located && ( cacheLoc.kind != 0 );
			const int cacheLayer = fileSystem->GetFileLayer( generatedFileName );
			const char* cachedLooseOSPath = ( located && cacheLoc.kind == 0 && cacheLoc.osPath[ 0 ] != '\0' ) ? cacheLoc.osPath : NULL;

			int64 memLen = 0;
			const byte* memPtr = file->GetMemoryBuffer( &memLen );
			bool startsWithUbc = false;
			bool hasUbcHdr = false;
			ubcHeader_t hdr;
			memset( &hdr, 0, sizeof( hdr ) );

			if( memPtr != NULL )
			{
				if( memLen >= 4 && memcmp( memPtr, UBC_MAGIC, 4 ) == 0 )
				{
					startsWithUbc = true;
					if( memLen >= ( int64 )sizeof( ubcHeader_t ) )
					{
						memcpy( &hdr, memPtr, sizeof( hdr ) );
						hasUbcHdr = true;
					}
				}
			}
			else
			{
				byte sniff[ 4 ] = {};
				if( file->Read( sniff, 4 ) == 4 && memcmp( sniff, UBC_MAGIC, 4 ) == 0 )
				{
					startsWithUbc = true;
					file->Seek64( 0, FS_SEEK_SET );
					if( file->Read( &hdr, ( int )sizeof( hdr ) ) == ( int )sizeof( hdr ) )
					{
						hasUbcHdr = true;
					}
				}
				file->Seek64( 0, FS_SEEK_SET );
			}

			if( startsWithUbc )
			{
				// Case 1A: UBC1 'BPRC' v2 single-slab zero-copy cache
				bcCacheFreshness_t fresh;
				BC_EvaluateCacheFreshness( generatedFileName, filename, hasUbcHdr ? &hdr : NULL,
										   cachedFromPack, cacheLayer, cachedLooseOSPath, fresh );
				const bool canUnlinkWriteLayerLoose = !cachedFromPack && cachedLooseOSPath != NULL &&
													  cacheLayer == fileSystem->GetWriteLayer();
				if( hasUbcHdr && ( fresh.useCached || fresh.useLegacyOrPackedFallback ) )
				{
					bool recipeMismatch = false;
					bool wasZeroCopy = false;
					const ID_TIME_T effectiveTs = fresh.hasSource ? fresh.sourceTimestamp : currentTimeStamp;
					if( LoadUbcProcFromFile( file, generatedFileName.c_str(), name, effectiveTs,
											 /*isCache=*/true, fresh.hasSource && !fresh.useLegacyOrPackedFallback,
											 /*registerModels=*/true, recipeMismatch, wasZeroCopy ) )
					{
						loaded = true;
						common->Printf( "idRenderWorldLocal::InitFromMap: loaded %s (UBC1 BPRC v2)\n", generatedFileName.c_str() );
					}
					else if( canUnlinkWriteLayerLoose && fresh.hasSource && !fresh.useLegacyOrPackedFallback )
					{
						FS_RemoveExplicitOSFile( cachedLooseOSPath );
					}
				}
				else if( !fresh.deletedStaleLoose && canUnlinkWriteLayerLoose && fresh.hasSource )
				{
					FS_RemoveExplicitOSFile( cachedLooseOSPath );
				}
			}
			else
			{
				// Case 1B: Frozen read-only legacy 'PRO\x01'..'PRO\x06' loader
				bcCacheFreshness_t fresh;
				BC_EvaluateCacheFreshness( generatedFileName, filename, NULL,
										   cachedFromPack, cacheLayer, cachedLooseOSPath, fresh );
				const bool canUnlinkWriteLayerLoose = !cachedFromPack && cachedLooseOSPath != NULL &&
													  cacheLayer == fileSystem->GetWriteLayer();
				const bool tryLegacyDevKeep = ( !fresh.useLegacyOrPackedFallback && !cachedFromPack &&
												fresh.hasSource && fresh.sourceLayer <= cacheLayer &&
												!bc_upgradeCaches.GetBool() );
				if( fresh.useLegacyOrPackedFallback || tryLegacyDevKeep )
				{
					int numEntries = 0;
					unsigned int magic = 0;
					bool hdrOk = ( file->ReadBig( magic ) == sizeof( magic ) );
					uint32 bprocFlags = 0;
					const bool isV6 = hdrOk && ( magic == BPROC_MAGIC );
					if( isV6 )
					{
						hdrOk = ( file->ReadBig( bprocFlags ) == sizeof( bprocFlags ) );
					}

					const bool tangentsMatch = isV6
						? ( ( ( bprocFlags & BPROC_FLAG_AREA_TANGENTS ) != 0 ) == r_areaTangents.GetBool() )
						: ( r_areaTangents.GetBool() ? ( magic == BPROC_MAGIC_AREA_TANGENTS ) : ( magic == BPROC_MAGIC_AREA_CHUNKS ) );
					const bool knownMagic = isV6 || magic == BPROC_MAGIC_AREA_TANGENTS || magic == BPROC_MAGIC_AREA_CHUNKS || magic == BPROC_MAGIC_MOC_DATA || magic == BPROC_MAGIC_BFG;
					const bool oldCache = knownMagic && ( !isV6 || !tangentsMatch );
					const bool hasChunks = isV6 || magic == BPROC_MAGIC_AREA_TANGENTS || magic == BPROC_MAGIC_AREA_CHUNKS;

					if( hdrOk && ( ( isV6 && tangentsMatch ) || ( oldCache && fresh.useLegacyOrPackedFallback ) ) )
					{
						const bool metaOk = ( file->ReadBig( numEntries ) == sizeof( numEntries ) ) &&
											( numEntries >= 0 && numEntries <= ( 1 << 20 ) ) &&
											( file->ReadString( mapName ) >= 0 ) &&
											( file->ReadBig( mapTimeStamp ) == sizeof( mapTimeStamp ) );
						loaded = metaOk;
						if( loaded && !fresh.useLegacyOrPackedFallback && r_bakeStaleGuard.GetBool() && !fileSystem->InProductionMode() &&
							currentTimeStamp != FILE_NOT_FOUND_TIMESTAMP && currentTimeStamp != 0 && mapTimeStamp != currentTimeStamp )
						{
							common->Printf( "%s is stale for %s, reparsing\n", generatedFileName.c_str(), filename.c_str() );
							loaded = false;
						}
						for( int i = 0; loaded && i < numEntries; i++ )
						{
							idStrStatic< MAX_OSPATH > type;
							if( file->ReadString( type ) <= 0 )
							{
								loaded = false;
								break;
							}
							type.ToLower();
							if( type == "model" )
							{
								idRenderModel* binModel = ReadBinaryModel( file );
								if( binModel == NULL )
								{
									loaded = false;
									break;
								}
								renderModelManager->AddModel( binModel );
								localModels.Append( binModel );

								if( hasChunks )
								{
									idVec3 chunkOrigin;
									idBounds absBounds;
									const int originBytes = file->ReadVec3( chunkOrigin );
									const size_t boundsBytes = file->ReadBigArray( absBounds.ToFloatPtr(), 6 );
									if( originBytes != ( int )sizeof( idVec3 ) || boundsBytes != 6 * sizeof( float ) ||
										!std::isfinite( chunkOrigin.x ) || !std::isfinite( chunkOrigin.y ) || !std::isfinite( chunkOrigin.z ) ||
										!std::isfinite( absBounds[0][0] ) || !std::isfinite( absBounds[0][1] ) || !std::isfinite( absBounds[0][2] ) ||
										!std::isfinite( absBounds[1][0] ) || !std::isfinite( absBounds[1][1] ) || !std::isfinite( absBounds[1][2] ) )
									{
										loaded = false;
										break;
									}
									const int areaNum = R_AreaNumForModelName( binModel->Name() );
									if( areaNum >= 0 && areaNum < PROC_MAX_AREA_CHUNKS )
									{
										SetAreaChunk( areaNum, chunkOrigin, absBounds );
									}
								}
							}
							else if( type == "shadowmodel" && magic == BPROC_MAGIC_BFG )
							{
								idRenderModel* binModel = ReadBinaryModel( file );
								if( binModel == NULL )
								{
									loaded = false;
									break;
								}
								renderModelManager->AddModel( binModel );
								localModels.Append( binModel );
							}
							else if( type == "interareaportals" )
							{
								if( !ReadBinaryAreaPortals( file ) )
								{
									loaded = false;
									break;
								}
							}
							else if( type == "nodes" )
							{
								if( !ReadBinaryNodes( file ) )
								{
									loaded = false;
									break;
								}
							}
							else if( type == "emissivepanels" )
							{
								if( !ReadBinaryEmissivePanels( file ) )
								{
									loaded = false;
									break;
								}
							}
							else if( type == "decalproj" )
							{
								if( !ReadBinaryDecalProjs( file ) )
								{
									loaded = false;
									break;
								}
							}
							else if( isV6 )
							{
								uint32 chunkBytes = 0;
								if( file->ReadBig( chunkBytes ) != sizeof( chunkBytes ) || file->Seek( chunkBytes, FS_SEEK_CUR ) != 0 )
								{
									loaded = false;
									break;
								}
							}
							else
							{
								common->Warning( "Binary proc file %s failed: unexpected type %s", generatedFileName.c_str(), type.c_str() );
								loaded = false;
								break;
							}
						}

						if( loaded && !hasChunks )
						{
							for( int i = 0; i < localModels.Num(); i++ )
							{
								const int areaNum = R_AreaNumForModelName( localModels[ i ]->Name() );
								if( areaNum >= 0 && areaNum < PROC_MAX_AREA_CHUNKS )
								{
									SetAreaChunk( areaNum, vec3_origin, localModels[ i ]->Bounds() );
								}
							}
						}

						if( loaded )
						{
							if( ( numPortalAreas == 0 && ( numAreaNodes != 0 || numInterAreaPortals != 0 ) ) ||
								( numPortalAreas > 0 && numAreaNodes <= 0 ) )
							{
								common->Warning( "Binary proc file %s failed: inconsistent portal/node counts", generatedFileName.c_str() );
								loaded = false;
							}
						}
						if( loaded && numAreaNodes > 0 )
						{
							for( int n = 0; n < numAreaNodes && loaded; ++n )
							{
								for( int c = 0; c < 2; ++c )
								{
									const int ch = areaNodes[ n ].children[ c ];
									if( ch < 0 )
									{
										const int area = -1 - ch;
										if( area < 0 || area >= numPortalAreas )
										{
											common->Warning( "Binary proc file %s failed: node[%i] area %i OOB", generatedFileName.c_str(), n, area );
											loaded = false;
											break;
										}
									}
								}
							}
						}
						if( loaded )
						{
							const int reqAreas = Max( numPortalAreas, 1 );
							std::vector<const idRenderModel*> areaModels( ( size_t )reqAreas, NULL );
							for( int i = 0; i < localModels.Num(); ++i )
							{
								const idRenderModel* m = localModels[ i ];
								if( m == NULL )
								{
									loaded = false;
									break;
								}
								for( int s = 0; s < m->NumSurfaces(); ++s )
								{
									if( m->Surface( s ) == NULL || m->Surface( s )->shader == NULL )
									{
										loaded = false;
										break;
									}
								}
								if( !loaded )
								{
									break;
								}
								const int a = R_AreaNumForModelName( m->Name() );
								if( a >= 0 && a < reqAreas )
								{
									areaModels[ ( size_t )a ] = m;
								}
							}
							for( int a = 0; loaded && a < reqAreas; ++a )
							{
								if( areaModels[ ( size_t )a ] == NULL ||
									!areaModels[ ( size_t )a ]->IsStaticWorldModel() ||
									a >= areaChunks.Num() || !areaChunks[ a ].valid )
								{
									common->Warning( "Binary proc file %s failed: missing or invalid area %i model/chunk", generatedFileName.c_str(), a );
									loaded = false;
								}
							}
						}

						if( loaded )
						{
							common->Printf( "idRenderWorldLocal::InitFromMap: loaded %s (legacy)\n", generatedFileName.c_str() );
						}
					}
					else
					{
						common->Printf( "idRenderWorldLocal::InitFromMap: %s is not a version %i .bproc, parsing %s\n", generatedFileName.c_str(), BPROC_VERSION, filename.c_str() );
					}

					if( !loaded && tryLegacyDevKeep && canUnlinkWriteLayerLoose )
					{
						FS_RemoveExplicitOSFile( cachedLooseOSPath );
					}
				}
				else if( canUnlinkWriteLayerLoose && fresh.hasSource )
				{
					FS_RemoveExplicitOSFile( cachedLooseOSPath );
				}
			}
		}
	}

	// Step 2: load from primary maps/<map>.proc (direct UBC1 'BPRC' v2 OR ASCII mapProcFile003/004/005)
	if( !loaded )
	{
		//puncho - TC0: cache hits never read the cvar or the clock.
		const bool loadPhaseTimes = dmap_phaseTimes.GetBool();
		const int loadPhaseStart = loadPhaseTimes ? Sys_Milliseconds() : 0;

		// a .bproc that failed part way may have recorded some models, areas or panels; free any partial state before reparsing
		if( localModels.Num() > 0 || portalAreas != NULL || doublePortals != NULL || areaNodes != NULL || bprocOwned != NULL )
		{
			FreeWorld();
		}
		areaChunks.Clear();
		emissivePanels.Clear();
		areaSurfaceToPanel.Clear();
		decalProjs.Clear();
		decalProjRuntimes.Clear();
		areaSurfaceToDecalProj.Clear();
		shareChunks.Clear();
		sharePlaces.Clear();
		shareAreaBounds.Clear();
		shareAreaStats.Clear();
		shareStamped = false;
		shareStampedCopies = 0;
		shareStampedSurfaces = 0;
		shareStampedVerts = 0;
		shareStampedBytes = 0;

		idFileLocal procFile( fileSystem->OpenFileReadMemory( filename ) );
		if( procFile == NULL )
		{
			common->Printf( "idRenderWorldLocal::InitFromMap: %s not found\n", filename.c_str() );
			ClearWorld();
			return false;
		}

		int64 procLen = 0;
		const byte* procBuf = procFile->GetMemoryBuffer( &procLen );
		bool procIsUbc = false;
		if( procBuf != NULL )
		{
			procIsUbc = ( procLen >= 4 && memcmp( procBuf, UBC_MAGIC, 4 ) == 0 );
		}
		else
		{
			byte sniff[ 4 ] = {};
			procIsUbc = ( procFile->Read( sniff, 4 ) == 4 && memcmp( sniff, UBC_MAGIC, 4 ) == 0 );
			procFile->Seek64( 0, FS_SEEK_SET );
		}

		if( procIsUbc )
		{
			// Case 2A: Direct binary UBC1 'BPRC' v2 maps/<map>.proc (no duplicate generated/<map>.bproc!)
			bool recipeMismatch = false;
			bool wasZeroCopy = false;
			if( !LoadUbcProcFromFile( procFile, filename.c_str(), name, currentTimeStamp,
									  /*isCache=*/false, /*hasSource=*/false, /*registerModels=*/true,
									  recipeMismatch, wasZeroCopy ) )
			{
				FreeWorld();
				ClearWorld();
				return false;
			}
			common->Printf( "idRenderWorldLocal::InitFromMap: loaded binary %s (UBC1 BPRC v2)\n", filename.c_str() );
		}
		else
		{
			// Case 2B: ASCII mapProcFile003/004/005
			const int64 lexLen = ( procBuf != NULL ) ? procLen : procFile->Length64();
			if( lexLen <= 0 || lexLen > ( int64 )INT_MAX )
			{
				common->Printf( "idRenderWorldLocal::InitFromMap: %s invalid size %lld\n", filename.c_str(), ( long long )lexLen );
				ClearWorld();
				return false;
			}

			struct scopedTempText_t
			{
				char* ptr = NULL;
				~scopedTempText_t()
				{
					if( ptr != NULL )
					{
						Mem_Free( ptr );
						ptr = NULL;
					}
				}
			} lexStorage;

			lexStorage.ptr = ( char* )Mem_Alloc( ( size_t )lexLen + 1u, TAG_TEMP );
			if( lexStorage.ptr == NULL )
			{
				ClearWorld();
				return false;
			}
			if( procBuf != NULL )
			{
				memcpy( lexStorage.ptr, procBuf, ( size_t )lexLen );
			}
			else if( procFile->Read( lexStorage.ptr, ( int )lexLen ) != ( int )lexLen )
			{
				ClearWorld();
				return false;
			}
			lexStorage.ptr[ lexLen ] = '\0';

			src = new( TAG_RENDER ) idLexer( lexStorage.ptr, ( int )lexLen, filename.c_str(), LEXFL_NOSTRINGCONCAT | LEXFL_NODOLLARPRECOMPILE );

			mapName = name;
			mapTimeStamp = currentTimeStamp;

			if( !src->ReadToken( &token ) || ProcFileVersion( token ) == 0 )
			{
				common->Printf( "idRenderWorldLocal::InitFromMap: bad id '%s' instead of '%s', '%s' or '%s'\n", token.c_str(), PROC_FILE_ID, PROC_FILE_ID_004, PROC_FILE_ID_003 );
				delete src;
				ClearWorld();
				return false;
			}
			const int procVersion = ProcFileVersion( token );

			// Parse the file, buffering raw models so world-area classification knows numPortalAreas
			// and matches dmap bit-for-bit even in the presence of impostor "_area<N>" inline entities.
			std::vector<procRawModelInput_t> rawModels;
			idList<destructObject_t> textProcDestructObjects;
			std::vector<uint8_t> textProcDstrBytes;
			while( 1 )
			{
				if( !src->ReadToken( &token ) )
				{
					break;
				}

				common->UpdateLevelLoadPacifier();

				if( token == "model" )
				{
					rawModels.emplace_back();
					ParseRawProcModel( src, procVersion, rawModels.back() );
					continue;
				}

				if( token == "shadowModel" )
				{
					src->SkipBracedSection();
					lastModel = NULL;
					continue;
				}

				if( token == "interAreaPortals" )
				{
					ParseInterAreaPortals( src, NULL );
					continue;
				}

				if( token == "nodes" )
				{
					ParseNodes( src, NULL );
					continue;
				}

				if( token == "emissivePanels" )
				{
					ParseEmissivePanels( src, NULL );
					continue;
				}

				if( token == "decalProj" )
				{
					ParseDecalProjs( src, NULL );
					continue;
				}

				if( token == "sharePlaces" )
				{
					ParseSharePlaces( src );
					continue;
				}

				if( token == "destructObject" )
				{
					R_ParseProcDestructObjects( src, textProcDestructObjects, textProcDstrBytes );
					continue;
				}

				src->Error( "idRenderWorldLocal::InitFromMap: bad token \"%s\"", token.c_str() );
			}

			delete src;

			// SJ4-A (R1-m11): preserve DSTR across ASCII .proc -> .bproc regeneration even when text .proc omits destructObject.
			if( textProcDstrBytes.empty() )
			{
				idStrStatic< MAX_OSPATH > mapFileName = name;
				mapFileName.SetFileExtension( ".map" );
				bool hasFuncDestruct = false;
				{
					idFileLocal mapRaw( fileSystem->OpenFileReadMemory( mapFileName ) );
					if( mapRaw != NULL )
					{
						int64 mapLen = 0;
						const byte* mapPtr = mapRaw->GetMemoryBuffer( &mapLen );
						std::vector<char> mapCopy;
						if( mapPtr == NULL )
						{
							mapLen = mapRaw->Length64();
							if( mapLen > 0 && mapLen <= ( int64 )( 128 << 20 ) )
							{
								mapCopy.resize( ( size_t )mapLen );
								if( mapRaw->Read( mapCopy.data(), ( int )mapLen ) == ( int )mapLen )
								{
									mapPtr = reinterpret_cast<const byte*>( mapCopy.data() );
								}
							}
						}
						if( mapPtr != NULL && mapLen >= 13 )
						{
							const char* p = reinterpret_cast<const char*>( mapPtr );
							const char* end = p + mapLen;
							static constexpr char kNeedle[] = "func_destruct";
							hasFuncDestruct = ( std::search(
								p, end, kNeedle, kNeedle + 13,
								[]( char a, char b ) { return std::tolower( ( unsigned char )a ) == std::tolower( ( unsigned char )b ); } ) != end );
						}
					}
				}
				if( hasFuncDestruct )
				{
					idMapFile mapFile;
					if( mapFile.Parse( mapFileName.c_str() ) )
					{
						if( mapFile.GetNumEntities() > 0 )
						{
							idMapEntity* worldEnt = mapFile.GetEntity( 0 );
							for( int e = 1; e < mapFile.GetNumEntities(); ++e )
							{
								idMapEntity* mapEnt = mapFile.GetEntity( e );
								if( mapEnt != NULL &&
									idStr::Icmp( mapEnt->epairs.GetString( "classname", "" ), "func_emissive" ) == 0 &&
									mapEnt->GetNumPrimitives() > 0 )
								{
									mapEnt->MovePrimitivesTo( worldEnt );
								}
							}
						}
						Destruct_CookMap( &mapFile, textProcDestructObjects );
						if( textProcDestructObjects.Num() > 0 &&
							!Destruct_SerializeDstrSection( textProcDestructObjects, textProcDstrBytes ) )
						{
							common->Warning( "idRenderWorldLocal::InitFromMap: Destruct_SerializeDstrSection failed for %s", name );
							textProcDstrBytes.clear();
						}
					}
				}
			}

			{
				const int areaLimit = Min( Max( numPortalAreas, 1 ), PROC_MAX_AREA_CHUNKS );
				std::vector<int> lastRawForArea( ( size_t )areaLimit, -1 );
				for( size_t i = 0; i < rawModels.size(); ++i )
				{
					const int a = R_AreaNumForModelName( rawModels[ i ].name.c_str() );
					if( a >= PROC_MAX_AREA_CHUNKS )
					{
						common->Warning( "%s is not treated as a world area: its area number is past PROC_MAX_AREA_CHUNKS", rawModels[ i ].name.c_str() );
					}
					else if( a >= 0 && a < areaLimit )
					{
						lastRawForArea[ ( size_t )a ] = ( int )i;
					}
				}
				for( size_t i = 0; i < rawModels.size(); ++i )
				{
					common->UpdateLevelLoadPacifier();
					procRawModelInput_t& rm = rawModels[ i ];
					const int a = R_AreaNumForModelName( rm.name.c_str() );
					if( a >= 0 && a < areaLimit && lastRawForArea[ ( size_t )a ] == ( int )i )
					{
						rm.isWorldArea = true;
						rm.areaNum     = a;
					}
					else
					{
						rm.isWorldArea = false;
						rm.areaNum     = -1;
					}

					procCookedModel_t cooked;
					idStr cookErr;
					if( !Proc_CookModel( rm, cooked, &cookErr ) )
					{
						common->Error( "idRenderWorldLocal::InitFromMap: %s", cookErr.c_str() );
					}
					lastModel = cooked.model;
					if( cooked.isWorldArea && cooked.areaNum >= 0 )
					{
						SetAreaChunk( cooked.areaNum, cooked.chunkOrigin, cooked.absBounds );
					}
					renderModelManager->AddModel( lastModel );
					localModels.Append( lastModel );
				}
			}

			// Emit derived UBC1 'BPRC' v2 cache unless suppressed (fs_resourceLoadPriority 1 pack or production mode)
			bcCacheFreshness_t writeFresh;
			BC_EvaluateCacheFreshness( generatedFileName, filename, NULL, false, -1, NULL, writeFresh );
			if( !writeFresh.suppressLooseWrite && !fileSystem->InProductionMode() )
			{
				procCookedWorld_t cacheView;
				cacheView.ownsModels         = false;
				cacheView.procSourceVersion  = ( uint32_t )procVersion;
				cacheView.mapFileGeometryCRC = 0u; // runtime-cached ASCII .proc
				cacheView.numPortalAreas     = ( numAreaNodes > 0 ) ? ( uint32_t )numPortalAreas : 0u;

				// Track last model index for each _area<N> to match legacy last-wins SetAreaChunk
				std::vector<int> lastModelForArea( ( size_t )Max( areaChunks.Num(), 0 ), -1 );
				for( int i = 0; i < localModels.Num(); ++i )
				{
					const int a = R_AreaNumForModelName( localModels[ i ]->Name() );
					if( a >= 0 && a < ( int )lastModelForArea.size() && areaChunks[ a ].valid )
					{
						lastModelForArea[ ( size_t )a ] = i;
					}
				}
				cacheView.models.reserve( ( size_t )localModels.Num() );
				for( int i = 0; i < localModels.Num(); ++i )
				{
					procCookedModel_t cm;
					cm.model = localModels[ i ];
					const int a = R_AreaNumForModelName( cm.model->Name() );
					if( a >= 0 && a < ( int )lastModelForArea.size() && lastModelForArea[ ( size_t )a ] == i )
					{
						cm.isWorldArea = true;
						cm.areaNum     = a;
						cm.chunkOrigin = areaChunks[ a ].origin;
						cm.absBounds   = areaChunks[ a ].absBounds;
					}
					else
					{
						cm.isWorldArea = false;
						cm.areaNum     = -1;
						cm.chunkOrigin = vec3_origin;
						cm.absBounds.Clear();
					}
					cacheView.models.push_back( cm );
				}
				if( cacheView.numPortalAreas > 0u )
				{
					cacheView.portals.reserve( ( size_t )numInterAreaPortals );
					for( int i = 0; i < numInterAreaPortals; ++i )
					{
						const doublePortal_t& dp = doublePortals[ i ];
						if( dp.portals[ 0 ] == NULL || dp.portals[ 1 ] == NULL || dp.portals[ 0 ]->w == NULL )
						{
							continue;
						}
						procPortalInput_t pi;
						pi.area0 = dp.portals[ 1 ]->intoArea;
						pi.area1 = dp.portals[ 0 ]->intoArea;
						const idWinding* w = dp.portals[ 0 ]->w;
						const int numPts = w->GetNumPoints();
						pi.points.reserve( ( size_t )numPts );
						for( int j = 0; j < numPts; ++j )
						{
							pi.points.push_back( ( *w )[ j ].ToVec3() );
						}
						cacheView.portals.push_back( std::move( pi ) );
					}
					cacheView.nodes.reserve( ( size_t )numAreaNodes );
					for( int i = 0; i < numAreaNodes; ++i )
					{
						bprocDiskNode_t dn;
						dn.plane[ 0 ]    = areaNodes[ i ].plane[ 0 ];
						dn.plane[ 1 ]    = areaNodes[ i ].plane[ 1 ];
						dn.plane[ 2 ]    = areaNodes[ i ].plane[ 2 ];
						dn.plane[ 3 ]    = areaNodes[ i ].plane[ 3 ];
						dn.children[ 0 ] = areaNodes[ i ].children[ 0 ];
						dn.children[ 1 ] = areaNodes[ i ].children[ 1 ];
						cacheView.nodes.push_back( dn );
					}
				}
				cacheView.emissivePanels.reserve( ( size_t )emissivePanels.Num() );
				for( int i = 0; i < emissivePanels.Num(); ++i )
				{
					procEmissivePanelInput_t ep;
					ep.name        = emissivePanels[ i ].name;
					ep.geometryCRC = emissivePanels[ i ].geometryCRC;
					ep.surfaces.reserve( ( size_t )emissivePanels[ i ].surfaces.Num() );
					for( int s = 0; s < emissivePanels[ i ].surfaces.Num(); ++s )
					{
						ep.surfaces.push_back( emissivePanels[ i ].surfaces[ s ] );
					}
					cacheView.emissivePanels.push_back( std::move( ep ) );
				}
				cacheView.decalProjs.reserve( ( size_t )decalProjs.Num() );
				for( int i = 0; i < decalProjs.Num(); ++i )
				{
					const decalProj_t& srcDp = decalProjs[ i ];
					procDecalProjInput_t dp;
					dp.name            = srcDp.name;
					dp.materialName    = srcDp.materialName;
					dp.sPlane          = srcDp.sPlane;
					dp.tPlane          = srcDp.tPlane;
					dp.farFadePlane    = srcDp.farFadePlane;
					dp.projNormal      = srcDp.projNormal;
					dp.invFadeDepth    = srcDp.invFadeDepth;
					dp.heightSharpness = srcDp.heightSharpness;
					dp.opacity         = srcDp.opacity;
					dp.decalMode       = srcDp.decalMode;
					dp.surfaces.reserve( ( size_t )srcDp.surfaces.Num() );
					for( int s = 0; s < srcDp.surfaces.Num(); ++s )
					{
						dp.surfaces.push_back( srcDp.surfaces[ s ] );
					}
					dp.fallbackSurfaces.reserve( ( size_t )srcDp.fallbackSurfaces.Num() );
					for( int s = 0; s < srcDp.fallbackSurfaces.Num(); ++s )
					{
						dp.fallbackSurfaces.push_back( srcDp.fallbackSurfaces[ s ] );
					}
					cacheView.decalProjs.push_back( std::move( dp ) );
				}
				cacheView.shareChunks.reserve( ( size_t )shareChunks.Num() );
				for( int i = 0; i < shareChunks.Num(); ++i )
				{
					procShareChunk_t sc;
					sc.modelName = shareChunks[ i ].modelName;
					cacheView.shareChunks.push_back( std::move( sc ) );
				}
				cacheView.sharePlaces.reserve( ( size_t )sharePlaces.Num() );
				for( int i = 0; i < sharePlaces.Num(); ++i )
				{
					procSharePlace_t sp;
					sp.chunkIndex = sharePlaces[ i ].chunkIndex;
					sp.flags      = sharePlaces[ i ].flags;
					sp.areaNum    = sharePlaces[ i ].areaNum;
					for( int k = 0; k < 3; ++k ) { sp.origin[ k ] = sharePlaces[ i ].origin[ k ]; }
					for( int k = 0; k < 9; ++k ) { sp.rotation[ k ] = sharePlaces[ i ].rotation[ k ]; }
					cacheView.sharePlaces.push_back( sp );
				}
				cacheView.shareAreaBounds.reserve( ( size_t )shareAreaBounds.Num() );
				for( int i = 0; i < shareAreaBounds.Num(); ++i )
				{
					procShareAreaBounds_t sab;
					sab.areaNum = shareAreaBounds[ i ].areaNum;
					sab.bounds  = shareAreaBounds[ i ].bounds;
					cacheView.shareAreaBounds.push_back( sab );
				}
				cacheView.dstrBytes = std::move( textProcDstrBytes );

				const ID_TIME_T srcTs = writeFresh.hasSource ? writeFresh.sourceTimestamp : procFile->Timestamp();
				const uint64_t srcLen = writeFresh.hasSource ? writeFresh.sourceLength : ( uint64_t )lexLen;
				idStr writeErr;
				if( !WriteUbcProcAtomic( generatedFileName.c_str(), "fs_basepath", cacheView,
										 /*fromSourceCache=*/true, ( int64_t )srcTs, srcLen,
										 /*durableSync=*/false, proc_binaryVerify.GetBool(), &writeErr ) )
				{
					common->Warning( "idRenderWorldLocal::InitFromMap: failed writing %s (%s)",
									 generatedFileName.c_str(), writeErr.c_str() );
				}
			}

			if( textProcDestructObjects.Num() > 0 && !isExternalBridge &&
				( tr.primaryWorld == NULL || tr.primaryWorld == this ) )
			{
				Destruct_SetLoadedBprocObjects( std::move( textProcDestructObjects ) );
			}

			//puncho - TC0: includes parsing, model finishing, and cache write.
			if( loadPhaseTimes )
			{
				common->Printf( "load phase bproc %i\n", Sys_Milliseconds() - loadPhaseStart );
			}
		}
	}

	// if it was a trivial map without any areas, create a single area
	if( !numPortalAreas )
	{
		ClearWorld();
	}

	RebuildEmissivePanelLookup();
	RebuildDecalProjLookup();

	// WP-SL5: apply C-22 visible-hull area bounds and stamp eligible copies into area models BEFORE AddWorldModelEntities()
	StampSharePlaces();

	// find the points where we can early-our of reference pushing into the BSP tree
	CommonChildrenArea_r( &areaNodes[0] );

	AddWorldModelEntities();
	ClearPortalStates();
	procSpan.End();
	SetupLightGrid();

	// the next main view drops the previous map's motion vector and TAA history; the loader never
	// writes backend state, so this frontend flag rides to the backend on that view's viewDef
	tr.invalidateViewHistory = true;

	// done!
	return true;
}

/*
=====================
idRenderWorldLocal::ClearPortalStates
=====================
*/
void idRenderWorldLocal::ClearPortalStates()
{
	// all portals start off open
	for( int i = 0; i < numInterAreaPortals; i++ )
	{
		doublePortals[i].blockingBits = PS_BLOCK_NONE;
	}

	// flood fill all area connections
	for( int i = 0; i < numPortalAreas; i++ )
	{
		for( int j = 0; j < NUM_PORTAL_ATTRIBUTES; j++ )
		{
			connectedAreaNum++;
			FloodConnectedAreas( &portalAreas[i], j );
		}
	}
}

/*
=====================
idRenderWorldLocal::AddWorldModelEntities
=====================
*/
void idRenderWorldLocal::AddWorldModelEntities()
{
	causticSurfaces.Clear();
	idList<const idMaterial*, TAG_TEMP> warnedNonLevelCaustics;

	// add the world model for each portal area
	// we can't just call AddEntityDef, because that would place the references
	// based on the bounding box, rather than explicitly into the correct area
	for( int i = 0; i < numPortalAreas; i++ )
	{
		common->UpdateLevelLoadPacifier();

		// try and reuse a free spot
		//puncho - render defs (2R R4.3): AddEntityDef's refusal, here too: a map with more portal areas than free
		// definitions stops before the list grows past its cap, and before the definition is allocated
		int index = entityDefs.FindNull();
		if( index == -1 && entityDefs.Num() >= MAX_RENDER_ENTITY_DEFS )
		{
			common->Error( "idRenderWorldLocal::AddWorldModelEntities: no free entity definition for area %i of %i", i, numPortalAreas );
		}

		idRenderEntityLocal*	 def = new( TAG_RENDER_ENTITY ) idRenderEntityLocal;

		if( index == -1 )
		{
			index = entityDefs.Append( def );
		}
		else
		{
			entityDefs[index] = def;
		}

		def->index = index;
		def->world = this;
		def->uniqueId = nextUniqueId++;	// X0 ( D44 ): the area models are entity defs too

		def->parms.hModel = renderModelManager->FindModel( va( "_area%i", i ) );
		if( def->parms.hModel->IsDefaultModel() || !def->parms.hModel->IsStaticWorldModel() )
		{
			common->Error( "idRenderWorldLocal::InitFromMap: bad area model lookup" );
		}

		idRenderModel* hModel = def->parms.hModel;

		for( int j = 0; j < hModel->NumSurfaces(); j++ )
		{
			const modelSurface_t* surf = hModel->Surface( j );

			if( surf->shader->GetName() == idStr( "textures/smf/portal_sky" ) ||
					surf->shader->IsPortalSky() )
			{
				def->needsPortalSky = true;
			}
		}

		if( i >= areaChunks.Num() || !areaChunks[i].valid )
		{
			common->Error( "idRenderWorldLocal::InitFromMap: no chunk origin for area %i", i );
		}
		const areaChunk_t& chunk = areaChunks[i];

		// WP-J16 ( Wave 4A ): collect static world water/transmitter surfaces carrying "caustics [amp]"
		for( int j = 0; j < hModel->NumSurfaces(); j++ )
		{
			const modelSurface_t* surf = hModel->Surface( j );
			if( surf->shader != NULL && surf->shader->GetCausticSurfaceAmp() > 0.0f && surf->geometry != NULL && surf->geometry->numVerts > 0 )
			{
				idBounds worldBounds = surf->geometry->bounds;
				worldBounds.TranslateSelf( chunk.origin );
				if( worldBounds[1].z - worldBounds[0].z > 2.0f )
				{
					if( warnedNonLevelCaustics.FindIndex( surf->shader ) < 0 )
					{
						warnedNonLevelCaustics.Append( surf->shader );
						common->Warning( "WP-J16: caustic material '%s' on non-level world surface (z span %g > 2); skipped",
							surf->shader->GetName(), worldBounds[1].z - worldBounds[0].z );
					}
					continue;
				}
				causticSurface_t cs;
				cs.bounds = worldBounds;
				cs.planeZ = 0.5f * ( worldBounds[0].z + worldBounds[1].z );
				cs.amp = surf->shader->GetCausticSurfaceAmp();
				causticSurfaces.Append( cs );
			}
		}

		// ParseModel moved the area model to its chunk origin, so the model bounds are local
		// to it; R_DeriveEntityData derives the global ones from them and the origin
		def->localReferenceBounds = def->parms.hModel->Bounds();

		def->parms.origin = chunk.origin;
		def->parms.axis[0][0] = 1.0f;
		def->parms.axis[1][1] = 1.0f;
		def->parms.axis[2][2] = 1.0f;

		// in case an explicit shader is used on the world, we don't
		// want it to have a 0 alpha or color
		def->parms.shaderParms[0] = 1.0f;
		def->parms.shaderParms[1] = 1.0f;
		def->parms.shaderParms[2] = 1.0f;
		def->parms.shaderParms[3] = 1.0f;

		R_DeriveEntityData( def );

		// WP-AD2 (E1): AddWorldModelEntities links directly via AddEntityRefToArea bypassing UpdateEntityDef
		EnsureCullHotCapacity( def->index + 1 );
		SyncEntityCullHot( def );

		portalArea_t* area = &portalAreas[i];
		AddEntityRefToArea( def, area );

		// RB: remember BSP area AABB for quick lookup later
		// derived as R_DeriveEntityData did it when area models sat at origin 0, from the absolute
		// bounds and never from the relocated def: the light grid origin and the auto-placed probe
		// bake keys come from globalBounds, so it must not move by an ulp
		idRenderMatrix areaModelMatrix;
		idRenderMatrix::CreateFromOriginAxis( vec3_origin, mat3_identity, areaModelMatrix );
		idRenderMatrix areaInverseBaseModelProject;
		idRenderMatrix::OffsetScaleForBounds( areaModelMatrix, chunk.absBounds, areaInverseBaseModelProject );
		idRenderMatrix::ProjectedBounds( area->globalBounds, areaInverseBaseModelProject, bounds_unitCube, false );
	}
}

/*
=====================
CheckAreaForPortalSky
=====================
*/
bool idRenderWorldLocal::CheckAreaForPortalSky( int areaNum )
{
	assert( areaNum >= 0 && areaNum < numPortalAreas );

	for( areaReference_t* ref = portalAreas[areaNum].entityRefs.areaNext; ref->entity; ref = ref->areaNext )
	{
		assert( ref->area == &portalAreas[areaNum] );

		if( ref->entity && ref->entity->needsPortalSky )
		{
			return true;
		}
	}

	return false;
}

/*
=====================
ResetLocalRenderModels
=====================
*/
void idRenderWorldLocal::ResetLocalRenderModels()
{
	localModels.Clear();	// Clear out the list when switching between expansion packs, so InitFromMap doesn't try to delete the list whose content has already been deleted by the model manager being re-started
	FreeBprocOwned();
}
