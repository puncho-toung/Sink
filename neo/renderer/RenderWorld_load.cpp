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
#include "../sound/snd_acousticfile.h"	//puncho - SB1b (R-SB1b-31): the SndStructure* helpers

extern idCVar dmap_phaseTimes; //puncho - TC0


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
	// this will free all the lightDefs and entityDefs
	FreeDefs();
	tightSpotBoundsState = -1;
	lightGridHasBakedFile = false;
	lightGridEmissiveProxiesBaked = false;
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

	// the chunk origins outlive FreeDefs, which the retain path runs, but not the map
	areaChunks.Clear();
	emissivePanels.Clear();
	areaSurfaceToPanel.Clear();
	decalProjs.Clear();
	decalProjRuntimes.Clear();
	areaSurfaceToDecalProj.Clear();
	causticSurfaces.Clear();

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

// track F ( F7e, row 202 ): a world area's tangents derived across its surfaces ( R_DeriveAreaTangents ), so the copies of a
// vertex on a chunk seam hold the same tangent; 0 = per surface, as before. The binary cache's version says which it
// holds ( 5 across an area, 4 per surface; F7i, review O1-2 ): beside its .proc, a cache of the other kind is parsed again
idCVar r_areaTangents( "r_areaTangents", "1", CVAR_RENDERER | CVAR_BOOL, "derive a world area's tangents across its surfaces, so a seam's two copies of a vertex agree; 0 = per surface" );
idCVar r_areaTangentsLog( "r_areaTangentsLog", "0", CVAR_RENDERER | CVAR_BOOL, "print, per world area at load, the vertex copies another surface holds at the same place and how many differ in tangent" );

/*
================
R_AreaNumForModelName

Returns N for a model named exactly "_area<N>", the name dmap writes and
AddWorldModelEntities looks up, else -1. The "_area" prefix test in
idRenderModelStatic::InitEmpty also takes an inline model a mapper named "_area...",
and only world area models may move to a chunk origin.
================
*/
static int R_AreaNumForModelName( const char* name )
{
	if( idStr::Cmpn( name, "_area", 5 ) != 0 )
	{
		return -1;
	}

	// only what va( "_area%i", N ) prints for N >= 0: digits, no sign, no leading zero,
	// and at most nine of them so the number fits an int
	const char* digits = name + 5;
	const int numDigits = idStr::Length( digits );
	if( numDigits < 1 || numDigits > 9 || ( digits[0] == '0' && numDigits > 1 ) )
	{
		return -1;
	}

	int areaNum = 0;
	for( int i = 0; i < numDigits; i++ )
	{
		if( digits[i] < '0' || digits[i] > '9' )
		{
			return -1;
		}
		areaNum = areaNum * 10 + ( digits[i] - '0' );
	}
	return areaNum;
}

// The chunk origin snap. A coarser snap lets neighbouring areas share an origin, so a seam
// they share is drawn with one matrix and stays bit-identical; the cost is larger local
// coordinates, whose float transform error grows with them (about 1e-7 of the largest local
// coordinate: under 0.001 units at 8192, the same as any map within 8192 units of the
// origin today). Must stay an integer: an integer origin comes off dmap's 1/32 vertex grid
// exactly, so the subtraction is exact for a vertex on the grid; the vertices dmap leaves off
// the grid ( discrete materials: decal fragments, blood decals, autosprites ) may round by half
// an ulp of the local coordinate, inside the error figure above. A .bproc cache stores each
// area's origin beside its vertices, so a cache written with another snap stays valid and keeps
// its own origins until the .proc is parsed again.
static const double AREA_CHUNK_SNAP = 8192.0;

// sanity cap on the area number a model name may claim, so a name cannot make the chunk list allocate without bound
static const int MAX_AREA_CHUNKS = 65536;

/*
================
idRenderWorldLocal::SetAreaChunk

The last model named _area<N> wins and overwrites the entry: dmap writes the entity
models before the world's area models (WriteOutputFile walks the entities from last to
first), so when a mapper's entity is named like an area, the world area arrives later
and must replace the entry. Such an impostor model is still moved by its own chunk
origin, which is zero for a model whose local bounds center lies within half a snap of
its entity origin. Stores nothing and returns when areaNum is negative, or MAX_AREA_CHUNKS
or more; areas the list grows past get origin 0, cleared bounds and valid false
until their own model arrives; AddWorldModelEntities errors on an area whose chunk is
not valid.
================
*/
void idRenderWorldLocal::SetAreaChunk( int areaNum, const idVec3& origin, const idBounds& absBounds )
{
	if( areaNum < 0 || areaNum >= MAX_AREA_CHUNKS )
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

/*
================
idRenderWorldLocal::ParseModel
================
*/
idRenderModel* idRenderWorldLocal::ParseModel( idLexer* src, const char* mapName, ID_TIME_T mapTimeStamp, idFile* fileOut, const int procVersion )
{
	idToken token;

	src->ExpectTokenString( "{" );

	// parse the name
	src->ExpectAnyToken( &token );

	idRenderModel* model = renderModelManager->AllocModel();
	model->InitEmpty( token );

	if( fileOut != NULL )
	{
		// write out the type so the binary reader knows what to instantiate
		fileOut->WriteString( "model" );
		fileOut->WriteString( token );
	}

	int numSurfaces = src->ParseInt();
	if( numSurfaces < 0 )
	{
		src->Error( "R_ParseModel: bad numSurfaces" );
	}

	for( int i = 0; i < numSurfaces; i++ )
	{
		src->ExpectTokenString( "{" );

		src->ExpectAnyToken( &token );

		modelSurface_t surf;
		surf.id = i; //puncho - D21: stable, unique nonnegative surface id
		surf.shader = declManager->FindMaterial( token );

		( ( idMaterial* )surf.shader )->AddReference();

		srfTriangles_t* tri = R_AllocStaticTriSurf();
		surf.geometry = tri;

		tri->numVerts = src->ParseInt();
		tri->numIndexes = src->ParseInt();

		// 004 names the vertex layout of each surface, 003 is always the basic one
		int vertexFormat = PROC_VERTEX_FORMAT_BASIC;
		if( procVersion >= 4 )
		{
			vertexFormat = src->ParseInt();
			if( vertexFormat != PROC_VERTEX_FORMAT_BASIC && vertexFormat != PROC_VERTEX_FORMAT_COLOR )
			{
				src->Error( "idRenderWorldLocal::ParseModel: model '%s' surface %i '%s': bad vertexFormat %i", model->Name(), i, surf.shader->GetName(), vertexFormat );
			}
		}
		const int floatsPerVert = ( vertexFormat == PROC_VERTEX_FORMAT_COLOR ) ? PROC_VERTEX_FLOATS_COLOR : PROC_VERTEX_FLOATS_BASIC;

		// parse the vertices
		idTempArray<float> verts( tri->numVerts * floatsPerVert );
		for( int j = 0; j < tri->numVerts; j++ )
		{
			src->Parse1DMatrix( floatsPerVert, &verts[j * floatsPerVert] );
		}

		// parse the indices; triIndex_t would wrap a bad one silently, and the island
		// search below indexes vertIslands with them
		idTempArray<triIndex_t> indexes( tri->numIndexes );
		for( int j = 0; j < tri->numIndexes; j++ )
		{
			const int index = src->ParseInt();
			if( index < 0 || index >= tri->numVerts )
			{
				src->Error( "idRenderWorldLocal::ParseModel: model '%s' surface %i '%s': index %i out of range (%i verts)", model->Name(), i, surf.shader->GetName(), index, tri->numVerts );
			}
			indexes[j] = ( triIndex_t )index;
		}

#if 1
		// find the island that each vertex belongs to
		idTempArray<int> vertIslands( tri->numVerts );
		idTempArray<bool> trisVisited( tri->numIndexes );
		vertIslands.Zero();
		trisVisited.Zero();
		int numIslands = 0;

		//puncho - WP-G1: CSR vertex to triangle adjacency. The BFS used to test every triangle of
		// the surface against every triangle pulled off the queue, which is quadratic on a big
		// surface; walking only the triangles that share a vertex with it is linear.
		// adjTris holds the triangle start offsets, so every entry is a multiple of three.
		idTempArray<int> vertTriCount( tri->numVerts );
		idTempArray<int> vertTriOffset( tri->numVerts + 1 );
		idTempArray<int> vertTriCursor( tri->numVerts );
		idTempArray<int> adjTris( tri->numIndexes );
		vertTriCount.Zero();
		for( int t = 0; t < tri->numIndexes; t += 3 )
		{
			vertTriCount[indexes[t + 0]]++;
			vertTriCount[indexes[t + 1]]++;
			vertTriCount[indexes[t + 2]]++;
		}
		vertTriOffset[0] = 0;
		for( int v = 0; v < tri->numVerts; v++ )
		{
			vertTriOffset[v + 1] = vertTriOffset[v] + vertTriCount[v];
		}
		for( int v = 0; v < tri->numVerts; v++ )
		{
			vertTriCursor[v] = vertTriOffset[v];
		}
		for( int t = 0; t < tri->numIndexes; t += 3 )
		{
			adjTris[vertTriCursor[indexes[t + 0]]++] = t;
			adjTris[vertTriCursor[indexes[t + 1]]++] = t;
			adjTris[vertTriCursor[indexes[t + 2]]++] = t;
		}

		idTempArray<int> queue( Max( tri->numIndexes / 3, 1 ) );
		for( int j = 0; j < tri->numIndexes; j += 3 )
		{
			if( trisVisited[j] )
			{
				continue;
			}

			int islandNum = ++numIslands;
			vertIslands[indexes[j + 0]] = islandNum;
			vertIslands[indexes[j + 1]] = islandNum;
			vertIslands[indexes[j + 2]] = islandNum;
			trisVisited[j] = true;

			int queueHead = 0;
			int queueTail = 0;
			queue[queueTail++] = j;
			while( queueHead < queueTail )
			{
				const int t = queue[queueHead++];
				for( int c = 0; c < 3; c++ )
				{
					const int v = indexes[t + c];
					for( int a = vertTriOffset[v]; a < vertTriOffset[v + 1]; a++ )
					{
						const int k = adjTris[a];
						if( trisVisited[k] )
						{
							continue;
						}
						vertIslands[indexes[k + 0]] = islandNum;
						vertIslands[indexes[k + 1]] = islandNum;
						vertIslands[indexes[k + 2]] = islandNum;
						trisVisited[k] = true;
						queue[queueTail++] = k;
					}
				}
			}
		}

		// center the texture coordinates for each island for maximum 16-bit precision
		if( numIslands > 0 )
		{
			struct islandUvBounds_t
			{
				float	minS, maxS;
				float	minT, maxT;
			};
			idTempArray<islandUvBounds_t> islandBounds( numIslands + 1 );
			for( int j = 1; j <= numIslands; j++ )
			{
				islandBounds[j].minS = idMath::INFINITUM;
				islandBounds[j].minT = idMath::INFINITUM;
				islandBounds[j].maxS = -idMath::INFINITUM;
				islandBounds[j].maxT = -idMath::INFINITUM;
			}
			for( int k = 0; k < tri->numVerts; k++ )
			{
				const int island = vertIslands[k];
				if( island >= 1 && island <= numIslands )
				{
					islandUvBounds_t& b = islandBounds[island];
					const float s = verts[k * floatsPerVert + 3];
					const float t = verts[k * floatsPerVert + 4];
					b.minS = Min( b.minS, s );
					b.maxS = Max( b.maxS, s );
					b.minT = Min( b.minT, t );
					b.maxT = Max( b.maxT, t );
				}
			}
			for( int j = 1; j <= numIslands; j++ )
			{
				islandBounds[j].minS = ( float )idMath::Ftoi( ( islandBounds[j].minS + islandBounds[j].maxS ) * 0.5f );
				islandBounds[j].minT = ( float )idMath::Ftoi( ( islandBounds[j].minT + islandBounds[j].maxT ) * 0.5f );
			}
			for( int k = 0; k < tri->numVerts; k++ )
			{
				const int island = vertIslands[k];
				if( island >= 1 && island <= numIslands )
				{
					verts[k * floatsPerVert + 3] -= islandBounds[island].minS;
					verts[k * floatsPerVert + 4] -= islandBounds[island].minT;
				}
			}
		}
#endif

		// the verts come from an uncleared allocation, so a surface without colour used to draw and
		// cache whatever color and color2 bytes were left in it; the basic format is opaque white
		const dword opaqueWhite = PackColor( colorWhite );

		R_AllocStaticTriSurfVerts( tri, tri->numVerts );
		for( int j = 0; j < tri->numVerts; j++ )
		{
			tri->verts[j].Clear();
			tri->verts[j].xyz[0] = verts[j * floatsPerVert + 0];
			tri->verts[j].xyz[1] = verts[j * floatsPerVert + 1];
			tri->verts[j].xyz[2] = verts[j * floatsPerVert + 2];
			tri->verts[j].SetTexCoord( verts[j * floatsPerVert + 3], verts[j * floatsPerVert + 4] );
			tri->verts[j].SetNormal( verts[j * floatsPerVert + 5], verts[j * floatsPerVert + 6], verts[j * floatsPerVert + 7] );
			if( vertexFormat == PROC_VERTEX_FORMAT_COLOR )
			{
				// rounded: dmap wrote byte / 255 with six decimals, which can parse a hair below the byte
				tri->verts[j].SetColor( PackColorRound( idVec4( verts[j * floatsPerVert + 8], verts[j * floatsPerVert + 9], verts[j * floatsPerVert + 10], verts[j * floatsPerVert + 11] ) ) );
			}
			else
			{
				tri->verts[j].SetColor( opaqueWhite );
			}
		}

		R_AllocStaticTriSurfIndexes( tri, tri->numIndexes );
		for( int j = 0; j < tri->numIndexes; j++ )
		{
			tri->indexes[j] = indexes[j];
		}
		src->ExpectTokenString( "}" );

		// add the completed surface to the model
		model->AddSurface( surf );
	}

	src->ExpectTokenString( "}" );

	// a world area model moves to its chunk origin here, before FinishSurfaces derives
	// the bounds, the MOC triangles and the .bproc blob from its vertices
	idVec3 chunkOrigin = vec3_origin;
	idBounds absBounds;
	absBounds.Clear();
	int areaNum = R_AreaNumForModelName( model->Name() );
	if( areaNum >= MAX_AREA_CHUNKS )
	{
		// past the cap the model cannot index the chunk list: non-area path, vertices stay put
		common->Warning( "%s is not treated as a world area: its area number is past MAX_AREA_CHUNKS", model->Name() );
		areaNum = -1;
	}
	if( areaNum >= 0 )
	{
		// the bounds FinishSurfaces would give the absolute vertices: R_BoundTriSurf as
		// R_CleanupTriangles runs it, then the shared pass. The back-side copies and mirrored
		// vertices FinishSurfaces adds repeat existing positions and cannot change the result
		const int numAreaSurfaces = model->NumSurfaces();
		idTempArray<modelSurface_t> areaSurfaces( numAreaSurfaces );
		for( int i = 0; i < numAreaSurfaces; i++ )
		{
			areaSurfaces[i] = *model->Surface( i );
			R_BoundTriSurf( areaSurfaces[i].geometry );
		}
		R_BoundModelSurfaces( areaSurfaces.Ptr(), numAreaSurfaces, absBounds );

		// snap the centre to AREA_CHUNK_SNAP in double: an integer origin comes off dmap's
		// 1/32 grid exactly ( see AREA_CHUNK_SNAP for the vertices that are off it )
		if( !absBounds.IsCleared() )
		{
			for( int i = 0; i < 3; i++ )
			{
				const double center = ( ( double )absBounds[0][i] + ( double )absBounds[1][i] ) * 0.5;
				chunkOrigin[i] = ( float )( AREA_CHUNK_SNAP * floor( center / AREA_CHUNK_SNAP + 0.5 ) );
			}
		}

		for( int i = 0; i < numAreaSurfaces; i++ )
		{
			srfTriangles_t* tri = areaSurfaces[i].geometry;
			for( int j = 0; j < tri->numVerts; j++ )
			{
				tri->verts[j].xyz -= chunkOrigin;
			}
		}

		SetAreaChunk( areaNum, chunkOrigin, absBounds );
	}

	// RB: FIXME add check for mikktspace
	model->FinishSurfaces( false );

	// track F ( F7e, row 202 ): a world area's tangents across its surfaces, before the binary cache keeps them
	if( areaNum >= 0 && r_areaTangents.GetBool() )
	{
		R_DeriveAreaTangents( model );
	}
	if( areaNum >= 0 && r_areaTangentsLog.GetBool() )
	{
		int copies = 0;
		int differ = 0;
		R_CountAreaTangentSeams( model, &copies, &differ );
		common->Printf( "area tangents: %s: %i surfaces, %i vertex copies another surface holds at the same position, normal and material, %i of them with other tangent bytes ( r_areaTangents %i )\n", model->Name(), model->NumSurfaces(), copies, differ, r_areaTangents.GetInteger() );
	}

	if( fileOut != NULL && model->SupportsBinaryModel() && binaryLoadRenderModels.GetBool() )
	{
		model->WriteBinaryModel( fileOut, &mapTimeStamp );

		// .bproc v4 (BPROC_VERSION_AREA_CHUNKS): every model blob is followed by its chunk origin and absolute bounds,
		// zero and cleared for a model that is not a world area, so read and write mirror
		fileOut->WriteVec3( chunkOrigin );
		fileOut->WriteBigArray( absBounds.ToFloatPtr(), 6 );
	}

	return model;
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
void idRenderWorldLocal::ReadBinaryAreaPortals( idFile* file )
{

	file->ReadBig( numPortalAreas );
	file->ReadBig( numInterAreaPortals );

	portalAreas = ( portalArea_t* )R_ClearedStaticAlloc( numPortalAreas * sizeof( portalAreas[0] ) );
	areaScreenRect = ( idScreenRect* ) R_ClearedStaticAlloc( numPortalAreas * sizeof( idScreenRect ) );

	// set the doubly linked lists
	SetupAreaRefs();

	doublePortals = ( doublePortal_t* )R_ClearedStaticAlloc( numInterAreaPortals * sizeof( doublePortals [0] ) );

	for( int i = 0; i < numInterAreaPortals; i++ )
	{
		int		numPoints, a1, a2;
		idWinding*	w;
		portal_t*	p;

		file->ReadBig( numPoints );
		file->ReadBig( a1 );
		file->ReadBig( a2 );

		w = new( TAG_RENDER_WINDING ) idWinding( numPoints );
		w->SetNumPoints( numPoints );

		for( int j = 0; j < numPoints; j++ )
		{
			file->ReadBig( ( *w )[ j ][ 0 ] );
			file->ReadBig( ( *w )[ j ][ 1 ] );
			file->ReadBig( ( *w )[ j ][ 2 ] );

			// no texture coordinates
			( *w )[ j ][ 3 ] = 0;
			( *w )[ j ][ 4 ] = 0;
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
void idRenderWorldLocal::ReadBinaryNodes( idFile* file )
{
	file->ReadBig( numAreaNodes );
	areaNodes = ( areaNode_t* )R_ClearedStaticAlloc( numAreaNodes * sizeof( areaNodes[0] ) );
	for( int i = 0; i < numAreaNodes; i++ )
	{
		areaNode_t* node = &areaNodes[ i ];
		file->ReadBig( node->plane[ 0 ] );
		file->ReadBig( node->plane[ 1 ] );
		file->ReadBig( node->plane[ 2 ] );
		file->ReadBig( node->plane[ 3 ] );
		file->ReadBig( node->children[ 0 ] );
		file->ReadBig( node->children[ 1 ] );
	}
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
		dp.projNormal = normInv.ToVec3();
		dp.invFadeDepth = normInv.w;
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
		if( fileSystem->InProductionMode() || ( currentTimeStamp != FILE_NOT_FOUND_TIMESTAMP && currentTimeStamp == mapTimeStamp ) )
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
	static const uint32 BPROC_FLAG_EMISSIVE_PANELS = BIT( 1 );
	static const uint32 BPROC_FLAG_DECAL_PROJ = BIT( 2 );	// Phase 3 WP-DL1: compile-time brush-blended func_decal projections

	bool loaded = false;
	idFileLocal file( fileSystem->OpenFileReadMemory( generatedFileName ) );
	if( file != NULL )
	{
		int numEntries = 0;
		unsigned int magic = 0;
		file->ReadBig( magic );
		uint32 bprocFlags = 0;
		const bool isV6 = ( magic == BPROC_MAGIC );
		if( isV6 )
		{
			file->ReadBig( bprocFlags );
		}

		const bool tangentsMatch = isV6
			? ( ( ( bprocFlags & BPROC_FLAG_AREA_TANGENTS ) != 0 ) == r_areaTangents.GetBool() )
			: ( r_areaTangents.GetBool() ? ( magic == BPROC_MAGIC_AREA_TANGENTS ) : ( magic == BPROC_MAGIC_AREA_CHUNKS ) );
		const bool knownMagic = isV6 || magic == BPROC_MAGIC_AREA_TANGENTS || magic == BPROC_MAGIC_AREA_CHUNKS || magic == BPROC_MAGIC_MOC_DATA || magic == BPROC_MAGIC_BFG;
		const bool oldCache = knownMagic && ( !isV6 || !tangentsMatch );
		const bool hasChunks = isV6 || magic == BPROC_MAGIC_AREA_TANGENTS || magic == BPROC_MAGIC_AREA_CHUNKS;

		if( ( isV6 && tangentsMatch ) || ( oldCache && ( fileSystem->InProductionMode() || currentTimeStamp == FILE_NOT_FOUND_TIMESTAMP ) ) )
		{
			file->ReadBig( numEntries );
			file->ReadString( mapName );
			file->ReadBig( mapTimeStamp );
			loaded = true;
			if( r_bakeStaleGuard.GetBool() && !fileSystem->InProductionMode() && currentTimeStamp != FILE_NOT_FOUND_TIMESTAMP && mapTimeStamp != currentTimeStamp )
			{
				common->Printf( "%s is stale for %s, reparsing\n", generatedFileName.c_str(), filename.c_str() );
				loaded = false;
			}
			for( int i = 0; loaded && i < numEntries; i++ )
			{
				idStrStatic< MAX_OSPATH > type;
				file->ReadString( type );
				type.ToLower();
				if( type == "model" )
				{
					idRenderModel* lastModel = ReadBinaryModel( file );
					if( lastModel == NULL )
					{
						loaded = false;
						break;
					}
					renderModelManager->AddModel( lastModel );
					localModels.Append( lastModel );

					// the chunk origin and absolute bounds ParseModel wrote after the blob; an old cache has none
					// ( track F, F7e: v4/v5 caches have them too )
					if( hasChunks )
					{
						idVec3 chunkOrigin;
						idBounds absBounds;
						const int originBytes = file->ReadVec3( chunkOrigin );
						const size_t boundsBytes = file->ReadBigArray( absBounds.ToFloatPtr(), 6 );
						if( originBytes != ( int )sizeof( idVec3 ) || boundsBytes != 6 * sizeof( float ) )
						{
							loaded = false;
							break;
						}
						const int areaNum = R_AreaNumForModelName( lastModel->Name() );
						if( areaNum >= 0 )
						{
							SetAreaChunk( areaNum, chunkOrigin, absBounds );
						}
					}
				}
				else if( type == "shadowmodel" && magic == BPROC_MAGIC_BFG )
				{
					// RB: the original BFG .bproc just saved all models as "shadowmodel"
					idRenderModel* lastModel = ReadBinaryModel( file );
					if( lastModel == NULL )
					{
						loaded = false;
						break;
					}
					renderModelManager->AddModel( lastModel );
					localModels.Append( lastModel );
				}
				else if( type == "interareaportals" )
				{
					ReadBinaryAreaPortals( file );
				}
				else if( type == "nodes" )
				{
					ReadBinaryNodes( file );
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
					// forward-compatibility for optional tagged v6 chunks (e.g. Phase 3 decalProj)
					uint32 chunkBytes = 0;
					if( file->ReadBig( chunkBytes ) != sizeof( chunkBytes ) || file->Seek( chunkBytes, FS_SEEK_CUR ) != 0 )
					{
						loaded = false;
						break;
					}
				}
				else
				{
					idLib::Error( "Binary proc file failed, unexpected type %s\n", type.c_str() );
				}
			}

			// an old cache's area models kept their absolute vertices: chunk origin 0, and the absolute
			// bounds are the model's own, as before chunk origins
			if( loaded && !hasChunks )		// track F ( F7e ): v4/v5/v6 caches have chunks
			{
				for( int i = 0; i < localModels.Num(); i++ )
				{
					const int areaNum = R_AreaNumForModelName( localModels[i]->Name() );
					if( areaNum >= 0 )
					{
						SetAreaChunk( areaNum, vec3_origin, localModels[i]->Bounds() );
					}
				}
			}

			if( loaded )
			{
				common->Printf( "idRenderWorldLocal::InitFromMap: loaded %s\n", generatedFileName.c_str() );
			}
		}
		else
		{
			common->Printf( "idRenderWorldLocal::InitFromMap: %s is not a version %i .bproc, parsing %s\n", generatedFileName.c_str(), BPROC_VERSION, filename.c_str() );
		}
	}

	if( !loaded )
	{
		//puncho - TC0: cache hits never read the cvar or the clock.
		const bool loadPhaseTimes = dmap_phaseTimes.GetBool();
		const int loadPhaseStart = loadPhaseTimes ? Sys_Milliseconds() : 0;

		// a .bproc that failed part way may have recorded some models, areas or panels; free any partial state before reparsing
		if( localModels.Num() > 0 || portalAreas != NULL || doublePortals != NULL || areaNodes != NULL )
		{
			FreeWorld();
		}
		areaChunks.Clear();
		emissivePanels.Clear();
		areaSurfaceToPanel.Clear();
		decalProjs.Clear();
		decalProjRuntimes.Clear();
		areaSurfaceToDecalProj.Clear();

		src = new( TAG_RENDER ) idLexer( filename, LEXFL_NOSTRINGCONCAT | LEXFL_NODOLLARPRECOMPILE );
		if( !src->IsLoaded() )
		{
			common->Printf( "idRenderWorldLocal::InitFromMap: %s not found\n", filename.c_str() );
			ClearWorld();
			return false;
		}


		mapName = name;
		mapTimeStamp = currentTimeStamp;

		if( !src->ReadToken( &token ) || ProcFileVersion( token ) == 0 )
		{
			common->Printf( "idRenderWorldLocal::InitFromMap: bad id '%s' instead of '%s', '%s' or '%s'\n", token.c_str(), PROC_FILE_ID, PROC_FILE_ID_004, PROC_FILE_ID_003 );
			delete src;
			return false;
		}
		const int procVersion = ProcFileVersion( token );

		//puncho - TC0: close the output before taking the end timestamp.
		{
		int numEntries = 0;
		uint32 bprocFlags = r_areaTangents.GetBool() ? BPROC_FLAG_AREA_TANGENTS : 0;
		idFileLocal outputFile( fileSystem->OpenFileWrite( generatedFileName, "fs_basepath" ) );
		if( outputFile != NULL )
		{
			unsigned int magic = BPROC_MAGIC;
			outputFile->WriteBig( magic );
			outputFile->WriteBig( bprocFlags );
			outputFile->WriteBig( numEntries );
			outputFile->WriteString( mapName );
			outputFile->WriteBig( mapTimeStamp );
		}

		// parse the file
		while( 1 )
		{
			if( !src->ReadToken( &token ) )
			{
				break;
			}

			common->UpdateLevelLoadPacifier();


			if( token == "model" )
			{
				lastModel = ParseModel( src, name, currentTimeStamp, outputFile, procVersion );

				// add it to the model manager list
				renderModelManager->AddModel( lastModel );

				// save it in the list to free when clearing this map
				localModels.Append( lastModel );

				numEntries++;

				continue;
			}

			if( token == "shadowModel" )
			{
				// RB: just parse the model but don't do anything with it
				//lastModel = ParseShadowModel( src, outputFile );
				src->SkipBracedSection();
				lastModel = NULL;
				continue;
			}

			if( token == "interAreaPortals" )
			{
				ParseInterAreaPortals( src, outputFile );

				numEntries++;
				continue;
			}

			if( token == "nodes" )
			{
				ParseNodes( src, outputFile );

				numEntries++;
				continue;
			}

			if( token == "emissivePanels" )
			{
				ParseEmissivePanels( src, outputFile );
				if( emissivePanels.Num() > 0 )
				{
					bprocFlags |= BPROC_FLAG_EMISSIVE_PANELS;
				}
				numEntries++;
				continue;
			}

			if( token == "decalProj" )
			{
				ParseDecalProjs( src, outputFile );
				if( decalProjs.Num() > 0 )
				{
					bprocFlags |= BPROC_FLAG_DECAL_PROJ;
				}
				numEntries++;
				continue;
			}

			src->Error( "idRenderWorldLocal::InitFromMap: bad token \"%s\"", token.c_str() );
		}

		delete src;

		if( outputFile != NULL )
		{
			outputFile->Seek( 0, FS_SEEK_SET );
			unsigned int magic = BPROC_MAGIC;
			outputFile->WriteBig( magic );
			outputFile->WriteBig( bprocFlags );
			outputFile->WriteBig( numEntries );
		}

		} //puncho - outputFile closes here

		//puncho - TC0: includes parsing, model finishing, header patch and close.
		if( loadPhaseTimes )
		{
			common->Printf( "load phase bproc %i\n", Sys_Milliseconds() - loadPhaseStart );
		}
	}

	RebuildEmissivePanelLookup();
	RebuildDecalProjLookup();



	// if it was a trivial map without any areas, create a single area
	if( !numPortalAreas )
	{
		ClearWorld();
	}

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
}
