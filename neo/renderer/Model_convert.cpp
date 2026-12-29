/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2016 Kot in Action Creative Artel
Copyright (C) 2012-2024 Robert Beckebans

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
#include "Model_local.h"
#include "Model_ase.h"
#include "Model_lwo.h"
#include "Model_ma.h"
#include "Model_obj.h"

typedef struct matchVert_s
{
	struct matchVert_s*	next;
	int		v, tv;
	byte	color[4];
	idVec3	normal;
} matchVert_t;

// WP-G1 ( Track G-Core ): one material group's 32-bit staging pair. The importers weld each
// sub-object with int indexes and append it into its group in O(N); after all objects are
// read, R_FinalizeStagingTrianglesToChunks turns each group into R16_UINT surfaces,
// auto-chunking any group past the 65,535-vert limit (no more uint16 R_MergeTriangles).
struct stagingGroup_t
{
	idList<idDrawVert, TAG_MODEL>	verts;
	idList<int, TAG_MODEL>			indexes;
	const idMaterial*				shader;
	bool							generateNormals;
};

/*
================
GetStagingGroup

Find the staging group of a material in O(1) with an idHashIndex on the material
pointer (instead of scanning this->surfaces per object), or create one. Discrete
materials (flares, autosprites) and r_mergeModelSurfaces 0 never merge.
================
*/
static int GetStagingGroup( idList<stagingGroup_t, TAG_MODEL>& groups, idHashIndex& shaderHash,
		const idMaterial* shader, bool mergeGroups, bool generateNormals )
{
	if( mergeGroups && !shader->IsDiscrete() )
	{
		const int key = ( int )( ( uintptr_t )shader ^ ( ( uintptr_t )shader >> 16 ) );
		for( int i = shaderHash.First( key ); i != -1; i = shaderHash.Next( i ) )
		{
			if( groups[i].shader == shader && groups[i].generateNormals == generateNormals )
			{
				return i;
			}
		}
		const int index = groups.Num();
		stagingGroup_t& group = groups.Alloc();
		group.shader = shader;
		group.generateNormals = generateNormals;
		shaderHash.Add( key, index );
		return index;
	}
	const int index = groups.Num();
	stagingGroup_t& group = groups.Alloc();
	group.shader = shader;
	group.generateNormals = generateNormals;
	return index;
}

/*
================
AppendToStagingGroup

Append one welded object's vertices and indexes into a staging group in amortized
O(N) using geometric capacity growth instead of idList's granularity-16 Append.
================
*/
static void AppendToStagingGroup( stagingGroup_t& group, const idList<idDrawVert, TAG_MODEL>& objVerts,
		const idList<int, TAG_MODEL>& objIndexes )
{
	const int vertBase = group.verts.Num();
	const int addV = objVerts.Num();
	if( addV > 0 )
	{
		const int needV = vertBase + addV;
		const int capV = group.verts.NumAllocated();
		if( needV > capV )
		{
			const int growV = ( capV > 0 && capV <= INT_MAX / 2 ) ? Max( needV, capV * 2 ) : needV;
			group.verts.Resize( growV );
		}
		group.verts.SetNum( needV );
		memcpy( group.verts.Ptr() + vertBase, objVerts.Ptr(), ( size_t )addV * sizeof( idDrawVert ) );
	}

	const int idxBase = group.indexes.Num();
	const int addI = objIndexes.Num();
	if( addI > 0 )
	{
		const int needI = idxBase + addI;
		const int capI = group.indexes.NumAllocated();
		if( needI > capI )
		{
			const int growI = ( capI > 0 && capI <= INT_MAX / 2 ) ? Max( needI, capI * 2 ) : needI;
			group.indexes.Resize( growI );
		}
		group.indexes.SetNum( needI );
		int* dst = group.indexes.Ptr() + idxBase;
		const int* src = objIndexes.Ptr();
		for( int i = 0; i < addI; i++ )
		{
			dst[i] = src[i] + vertBase;
		}
	}
}

/*
================
FinalizeStagingGroups

Hand every material group to R_FinalizeStagingTrianglesToChunks once all objects
are collected. fileMikktspace matches idRenderModelStatic::InitFromFile's min2016
check (the Convert* functions set timeStamp from the source's timestamp first).
================
*/
static void FinalizeStagingGroups( idRenderModelStatic* model, idList<stagingGroup_t, TAG_MODEL>& groups,
		bool fileMikktspace, bool fastLoad )
{
	int nextSurfId = model->NumSurfaces();
	for( int i = 0; i < groups.Num(); i++ )
	{
		stagingGroup_t& group = groups[i];
		const bool skipMirrored = R_DeformSkipsMirroredVertSplit( group.shader );
		R_FinalizeStagingTrianglesToChunks( group.verts, group.indexes, group.generateNormals,
											group.shader->UseUnsmoothedTangents(), fileMikktspace || group.shader->UseMikkTSpace(),
											fastLoad, group.shader, model, nextSurfId, skipMirrored );
	}
}

/*
=================
idRenderModelStatic::ConvertOBJToModelSurfaces
=================
*/
bool idRenderModelStatic::ConvertOBJToModelSurfaces( const objModel_t* model )
{
	objObject_t* 	mesh;
	const idMaterial* im1;
	int				objectNum;
	int				i, j;
	int				v, tv;
	int* 			vRemap;
	int* 			tvRemap;
	matchVert_t* 	mvTable;	// all of the match verts
	matchVert_t** 	mvHash;		// points inside mvTable for each xyz index
	matchVert_t* 	lastmv;
	matchVert_t* 	mv;
	idVec3			normal;
	byte* 			color;
	static byte	identityColor[4] = { 255, 255, 255, 255 };

	if( !model )
	{
		return false;
	}
	if( model->objects.Num() < 1 )
	{
		return false;
	}

	timeStamp = model->timeStamp;

	// the modeling programs can save out multiple surfaces with a common
	// material; collect each material group into one 32-bit staging pair, welded
	// per object, and finalize them into R16_UINT surfaces after all objects
	idList<stagingGroup_t, TAG_MODEL>	groups;
	idHashIndex							shaderHash( 1024, model->objects.Num() );
	const bool							mergeGroups = r_mergeModelSurfaces.GetBool();

	idVectorSubset<idVec3, 3> vertexSubset;
	idVectorSubset<idVec2, 2> texCoordSubset;

	// build the surfaces
	for( objectNum = 0; objectNum < model->objects.Num(); objectNum++ )
	{
		mesh = model->objects[objectNum];

		im1 = declManager->FindMaterial( mesh->material );

		bool normalsParsed = mesh->normals.Num();

		// completely ignore any explict normals on surfaces with a renderbump command
		// which will guarantee the best contours and least vertexes.
		const char* rb = im1->GetRenderBump();
		if( rb != NULL && rb[0] != '\0' )
		{
			normalsParsed = false;
		}

		const int groupNum = GetStagingGroup( groups, shaderHash, im1, mergeGroups, !normalsParsed );

		// It seems like the tools our artists are using often generate
		// verts and texcoords slightly separated that should be merged
		// note that we really should combine the surfaces with common materials
		// before doing this operation, because we can miss a slop combination
		// if they are in different surfaces

		vRemap = ( int* )R_StaticAlloc( mesh->vertexes.Num() * sizeof( vRemap[0] ), TAG_MODEL );

		if( fastLoad )
		{
			// renderbump doesn't care about vertex count
			for( j = 0; j < mesh->vertexes.Num(); j++ )
			{
				vRemap[j] = j;
			}
		}
		else
		{
			float vertexEpsilon = r_slopVertex.GetFloat();
			float expand = 2 * 32 * vertexEpsilon;
			idVec3 mins, maxs;

			SIMDProcessor->MinMax( mins, maxs, &mesh->vertexes[0], mesh->vertexes.Num() );

			mins -= idVec3( expand, expand, expand );
			maxs += idVec3( expand, expand, expand );

			vertexSubset.Init( mins, maxs, 32, 1024 );
			for( j = 0; j < mesh->vertexes.Num(); j++ )
			{
				vRemap[j] = vertexSubset.FindVector( &mesh->vertexes[0], j, vertexEpsilon );
			}
		}

		tvRemap = ( int* )R_StaticAlloc( mesh->texcoords.Num() * sizeof( tvRemap[0] ), TAG_MODEL );

		if( fastLoad )
		{
			// renderbump doesn't care about vertex count
			for( j = 0; j < mesh->texcoords.Num(); j++ )
			{
				tvRemap[j] = j;
			}
		}
		else
		{
			float texCoordEpsilon = r_slopTexCoord.GetFloat();
			float expand = 2 * 32 * texCoordEpsilon;
			idVec2 mins, maxs;

			SIMDProcessor->MinMax( mins, maxs, &mesh->texcoords[0], mesh->texcoords.Num() );

			mins -= idVec2( expand, expand );
			maxs += idVec2( expand, expand );

			texCoordSubset.Init( mins, maxs, 32, 1024 );

			for( j = 0; j < mesh->texcoords.Num(); j++ )
			{
				tvRemap[j] = texCoordSubset.FindVector( &mesh->texcoords[0], j, texCoordEpsilon );
			}
		}

		// we need to find out how many unique vertex / texcoord combinations
		// there are, because ASE tracks them separately but we need them unified

		// the maximum possible number of combined vertexes is the number of indexes
		mvTable = ( matchVert_t* )R_ClearedStaticAlloc( mesh->indexes.Num() * sizeof( mvTable[0] ) );

		// we will have a hash chain based on the xyz values
		mvHash = ( matchVert_t** )R_ClearedStaticAlloc( mesh->vertexes.Num() * sizeof( mvHash[0] ) );

		// weld this object with 32-bit indexes (the group's staging pair is 32-bit, so a
		// material group may exceed the 16-bit triIndex_t limit before finalization)
		idList<idDrawVert, TAG_MODEL>	objVerts;
		idList<int, TAG_MODEL>			objIndexes;
		objIndexes.Resize( mesh->indexes.Num() );
		int								numObjVerts = 0;

		// init default normal, color and tex coord index
		normal.Zero();
		color = identityColor;
		tv = 0;

		// find all the unique combinations
		float normalEpsilon = 1.0f - r_slopNormal.GetFloat();

		for( j = 0; j < ( mesh->indexes.Num() / 3 ); j++ )
		{
			// construct triangles in reverse order
			for( int k = 2; k >= 0; k-- )
			{
				int index = j * 3 + k;

				if( index < 0 || index >= mesh->vertexes.Num() )
				{
					common->Error( "ConvertOBJToModelSurfaces: bad vertex index in ASE file %s", name.c_str() );
				}

				// collapse the position if it was slightly offset
				v = vRemap[index];

				// we may or may not have texcoords to compare
				if( mesh->texcoords.Num() != 0 )
				{
					tv = index;
					//tv = mesh->faces[j].tVertexNum[k];

					if( tv < 0 || tv >= mesh->texcoords.Num() )
					{
						common->Error( "ConvertOBJToModelSurfaces: bad tex coord index in ASE file %s", name.c_str() );
					}
					// collapse the tex coord if it was slightly offset
					tv = tvRemap[tv];
				}

				// we may or may not have normals to compare
				if( normalsParsed )
				{
					normal = mesh->normals[ index ];
				}

				// we may or may not have colors to compare
				/*
				if( mesh->colorsParsed )
				{
					color = mesh->faces[j].vertexColors[k];
				}
				*/

				// find a matching vert
				for( lastmv = NULL, mv = mvHash[v]; mv != NULL; lastmv = mv, mv = mv->next )
				{
					if( mv->tv != tv )
					{
						continue;
					}
					if( *( unsigned* )mv->color != *( unsigned* )color )
					{
						continue;
					}
					if( !normalsParsed )
					{
						// if we are going to create the normals, just
						// matching texcoords is enough
						break;
					}
					if( mv->normal * normal > normalEpsilon )
					{
						break;		// we already have this one
					}
				}
				if( !mv )
				{
					// allocate a new match vert and link to hash chain
					mv = &mvTable[ numObjVerts ];
					mv->v = v;
					mv->tv = tv;
					mv->normal = normal;
					*( unsigned* )mv->color = *( unsigned* )color;
					mv->next = NULL;
					if( lastmv )
					{
						lastmv->next = mv;
					}
					else
					{
						mvHash[v] = mv;
					}
					numObjVerts++;
				}

				objIndexes.Append( mv - mvTable );
			}
		}

		// the weld cannot produce more vertexes than there are corners
		if( objIndexes.Num() > mesh->indexes.Num() )
		{
			common->FatalError( "ConvertOBJToModelSurfaces: index miscount in OBJ file %s", name.c_str() );
		}
		if( numObjVerts > mesh->indexes.Num() )
		{
			common->FatalError( "ConvertOBJToModelSurfaces: vertex miscount in OBJ file %s", name.c_str() );
		}

		// now allocate and generate the combined vertexes
		objVerts.SetNum( numObjVerts );

		for( j = 0; j < numObjVerts; j++ )
		{
			mv = &mvTable[j];
			objVerts[ j ].Clear();
			objVerts[ j ].xyz = mesh->vertexes[ mv->v ];
			objVerts[ j ].SetNormal( mv->normal );

			*( unsigned* )objVerts[j].color = *( unsigned* )mv->color;

			if( mesh->texcoords.Num() != 0 )
			{
				const idVec2& tv = mesh->texcoords[ mv->tv ];
				float u = tv.x;
				float v = tv.y;
				objVerts[j].SetTexCoord( u, v );
			}
		}

		R_StaticFree( mvTable );
		R_StaticFree( mvHash );
		R_StaticFree( tvRemap );
		R_StaticFree( vRemap );

		// append this object's welded geometry into its material group's staging pair
		AppendToStagingGroup( groups[groupNum], objVerts, objIndexes );
	}

	// one pass over the whole file's timestamp decides mikktspace, as in InitFromFile
	FinalizeStagingGroups( this, groups, timeStamp > 1451638800, fastLoad );

	return true;
}
// RB end

/*
=================
idRenderModelStatic::ConvertASEToModelSurfaces
=================
*/
bool idRenderModelStatic::ConvertASEToModelSurfaces( const struct aseModel_s* ase )
{
	aseObject_t* 	object;
	aseMesh_t* 		mesh;
	aseMaterial_t* 	material;
	const idMaterial* im1;
	int				objectNum;
	int				j, k;
	int				v, tv;
	int* 			vRemap;
	int* 			tvRemap;
	matchVert_t* 	mvTable;	// all of the match verts
	matchVert_t** 	mvHash;		// points inside mvTable for each xyz index
	matchVert_t* 	lastmv;
	matchVert_t* 	mv;
	idVec3			normal;
	float			uOffset, vOffset, textureSin, textureCos;
	float			uTiling, vTiling;
	byte* 			color;
	static byte	identityColor[4] = { 255, 255, 255, 255 };

	if( !ase )
	{
		return false;
	}
	if( ase->objects.Num() < 1 )
	{
		return false;
	}

	timeStamp = ase->timeStamp;

	// WP-G1: collect each material group into one 32-bit staging pair in O(N) instead of
	// quadratic R_MergeTriangles + _alloca
	idList<stagingGroup_t, TAG_MODEL>	groups;
	idHashIndex							shaderHash( 1024, ase->objects.Num() );
	const bool							mergeGroups = r_mergeModelSurfaces.GetBool();

	idVectorSubset<idVec3, 3> vertexSubset;
	idVectorSubset<idVec2, 2> texCoordSubset;

	// build the surfaces
	for( objectNum = 0; objectNum < ase->objects.Num(); objectNum++ )
	{
		object = ase->objects[objectNum];
		mesh = &object->mesh;
		// caedes dhewm3 fix for ASE meshes without materials (a lot of Doom 3 mods have this issue) 05-18-2021
		if( ase->materials.Num() == 0 )
		{
#if defined( DMAP )
			im1 = declManager->FindMaterial( "_default", false );
#else
			im1 = tr.defaultMaterial;
#endif
		}
		else
		{
			material = ( object->materialRef >= 0 && ase->materials.Num() > object->materialRef ) ? ase->materials[object->materialRef] : NULL;
			im1 = declManager->FindMaterial( material ? material->name : NULL );
		}

		bool normalsParsed = mesh->normalsParsed;

		// completely ignore any explict normals on surfaces with a renderbump command
		// which will guarantee the best contours and least vertexes.
		const char* rb = im1->GetRenderBump();
		if( rb != NULL && rb[0] != '\0' )
		{
			normalsParsed = false;
		}

		const int groupNum = GetStagingGroup( groups, shaderHash, im1, mergeGroups || ase->materials.Num() == 0, !normalsParsed );

		// It seems like the tools our artists are using often generate
		// verts and texcoords slightly separated that should be merged
		// note that we really should combine the surfaces with common materials
		// before doing this operation, because we can miss a slop combination
		// if they are in different surfaces

		vRemap = ( int* )R_StaticAlloc( mesh->numVertexes * sizeof( vRemap[0] ), TAG_MODEL );

		if( fastLoad )
		{
			// renderbump doesn't care about vertex count
			for( j = 0; j < mesh->numVertexes; j++ )
			{
				vRemap[j] = j;
			}
		}
		else
		{
			float vertexEpsilon = r_slopVertex.GetFloat();
			float expand = 2 * 32 * vertexEpsilon;
			idVec3 mins, maxs;

			SIMDProcessor->MinMax( mins, maxs, mesh->vertexes, mesh->numVertexes );
			mins -= idVec3( expand, expand, expand );
			maxs += idVec3( expand, expand, expand );
			vertexSubset.Init( mins, maxs, 32, 1024 );
			for( j = 0; j < mesh->numVertexes; j++ )
			{
				vRemap[j] = vertexSubset.FindVector( mesh->vertexes, j, vertexEpsilon );
			}
		}

		tvRemap = ( int* )R_StaticAlloc( mesh->numTVertexes * sizeof( tvRemap[0] ), TAG_MODEL );

		if( fastLoad )
		{
			// renderbump doesn't care about vertex count
			for( j = 0; j < mesh->numTVertexes; j++ )
			{
				tvRemap[j] = j;
			}
		}
		else
		{
			float texCoordEpsilon = r_slopTexCoord.GetFloat();
			float expand = 2 * 32 * texCoordEpsilon;
			idVec2 mins, maxs;

			SIMDProcessor->MinMax( mins, maxs, mesh->tvertexes, mesh->numTVertexes );
			mins -= idVec2( expand, expand );
			maxs += idVec2( expand, expand );
			texCoordSubset.Init( mins, maxs, 32, 1024 );
			for( j = 0; j < mesh->numTVertexes; j++ )
			{
				tvRemap[j] = texCoordSubset.FindVector( mesh->tvertexes, j, texCoordEpsilon );
			}
		}

		// we need to find out how many unique vertex / texcoord combinations
		// there are, because ASE tracks them separately but we need them unified

		// the maximum possible number of combined vertexes is the number of indexes
		mvTable = ( matchVert_t* )R_ClearedStaticAlloc( mesh->numFaces * 3 * sizeof( mvTable[0] ) );

		// we will have a hash chain based on the xyz values
		mvHash = ( matchVert_t** )R_ClearedStaticAlloc( mesh->numVertexes * sizeof( mvHash[0] ) );

		idList<idDrawVert, TAG_MODEL>	objVerts;
		idList<int, TAG_MODEL>			objIndexes;
		objIndexes.Resize( mesh->numFaces * 3 );
		int								numObjVerts = 0;

		// init default normal, color and tex coord index
		normal.Zero();
		color = identityColor;
		tv = 0;

		// find all the unique combinations
		float normalEpsilon = 1.0f - r_slopNormal.GetFloat();
		for( j = 0; j < mesh->numFaces; j++ )
		{
			for( k = 0; k < 3; k++ )
			{
				v = mesh->faces[j].vertexNum[k];

				if( v < 0 || v >= mesh->numVertexes )
				{
					common->Error( "ConvertASEToModelSurfaces: bad vertex index in ASE file %s", name.c_str() );
				}

				// collapse the position if it was slightly offset
				v = vRemap[v];

				// we may or may not have texcoords to compare
				if( mesh->numTVFaces == mesh->numFaces && mesh->numTVertexes != 0 )
				{
					tv = mesh->faces[j].tVertexNum[k];
					if( tv < 0 || tv >= mesh->numTVertexes )
					{
						common->Error( "ConvertASEToModelSurfaces: bad tex coord index in ASE file %s", name.c_str() );
					}
					// collapse the tex coord if it was slightly offset
					tv = tvRemap[tv];
				}

				// we may or may not have normals to compare
				if( normalsParsed )
				{
					normal = mesh->faces[j].vertexNormals[k];
				}

				// we may or may not have colors to compare
				if( mesh->colorsParsed )
				{
					color = mesh->faces[j].vertexColors[k];
				}

				// find a matching vert
				for( lastmv = NULL, mv = mvHash[v]; mv != NULL; lastmv = mv, mv = mv->next )
				{
					if( mv->tv != tv )
					{
						continue;
					}
					if( *( unsigned* )mv->color != *( unsigned* )color )
					{
						continue;
					}
					if( !normalsParsed )
					{
						// if we are going to create the normals, just
						// matching texcoords is enough
						break;
					}
					if( mv->normal * normal > normalEpsilon )
					{
						break;		// we already have this one
					}
				}
				if( !mv )
				{
					// allocate a new match vert and link to hash chain
					mv = &mvTable[ numObjVerts ];
					mv->v = v;
					mv->tv = tv;
					mv->normal = normal;
					*( unsigned* )mv->color = *( unsigned* )color;
					mv->next = NULL;
					if( lastmv )
					{
						lastmv->next = mv;
					}
					else
					{
						mvHash[v] = mv;
					}
					numObjVerts++;
				}

				objIndexes.Append( mv - mvTable );
			}
		}

		// allocate space for the indexes and copy them
		if( objIndexes.Num() > mesh->numFaces * 3 )
		{
			common->FatalError( "ConvertASEToModelSurfaces: index miscount in ASE file %s", name.c_str() );
		}
		if( numObjVerts > mesh->numFaces * 3 )
		{
			common->FatalError( "ConvertASEToModelSurfaces: vertex miscount in ASE file %s", name.c_str() );
		}

		// an ASE allows the texture coordinates to be scaled, translated, and rotated
		material = ( ase->materials.Num() > 0 && object->materialRef >= 0 && object->materialRef < ase->materials.Num() ) ? ase->materials[object->materialRef] : NULL;
		if( material == NULL )
		{
			uOffset = vOffset = 0.0f;
			uTiling = vTiling = 1.0f;
			textureSin = 0.0f;
			textureCos = 1.0f;
		}
		else
		{
			uOffset = -material->uOffset;
			vOffset = material->vOffset;
			uTiling = material->uTiling;
			vTiling = material->vTiling;
			textureSin = idMath::Sin( material->angle );
			textureCos = idMath::Cos( material->angle );
		}

		// now allocate and generate the combined vertexes
		objVerts.SetNum( numObjVerts );

		for( j = 0; j < numObjVerts; j++ )
		{
			mv = &mvTable[j];
			objVerts[ j ].Clear();
			objVerts[ j ].xyz = mesh->vertexes[ mv->v ];
			objVerts[ j ].SetNormal( mv->normal );
			*( unsigned* )objVerts[j].color = *( unsigned* )mv->color;
			if( mesh->numTVFaces == mesh->numFaces && mesh->numTVertexes != 0 )
			{
				const idVec2& tv = mesh->tvertexes[ mv->tv ];
				float u = tv.x * uTiling + uOffset;
				float v = tv.y * vTiling + vOffset;
				objVerts[j].SetTexCoord( u * textureCos + v * textureSin, u * -textureSin + v * textureCos );
			}
		}

		R_StaticFree( mvTable );
		R_StaticFree( mvHash );
		R_StaticFree( tvRemap );
		R_StaticFree( vRemap );

		AppendToStagingGroup( groups[groupNum], objVerts, objIndexes );
	}

	FinalizeStagingGroups( this, groups, timeStamp > 1451638800, fastLoad );

	return true;
}

/*
=================
idRenderModelStatic::ConvertLWOToModelSurfaces
=================
*/
bool idRenderModelStatic::ConvertLWOToModelSurfaces( const struct st_lwObject* lwo )
{
	const idMaterial* im1;
	lwSurface* 		lwoSurf;
	int				numTVertexes;
	int				i, j, k;
	int				v, tv;
	idVec3* 		vList;
	int* 			vRemap;
	idVec2* 		tvList;
	int* 			tvRemap;
	matchVert_t* 	mvTable;	// all of the match verts
	matchVert_t** 	mvHash;		// points inside mvTable for each xyz index
	matchVert_t* 	lastmv;
	matchVert_t* 	mv;
	idVec3			normal;
	byte			color[4];

	if( !lwo )
	{
		return false;
	}
	if( lwo->surf == NULL )
	{
		return false;
	}

	timeStamp = lwo->timeStamp;

	// count the number of surfaces
	int numLwoSurfs = 0;
	for( lwoSurf = lwo->surf; lwoSurf; lwoSurf = lwoSurf->next )
	{
		numLwoSurfs++;
	}

	idList<stagingGroup_t, TAG_MODEL>	groups;
	idHashIndex							shaderHash( 1024, numLwoSurfs );
	const bool							mergeGroups = r_mergeModelSurfaces.GetBool();

	idVectorSubset<idVec3, 3> vertexSubset;
	idVectorSubset<idVec2, 2> texCoordSubset;

	// we only ever use the first layer
	lwLayer* layer = lwo->layer;

	// vertex positions
	if( layer->point.count <= 0 )
	{
		common->Warning( "ConvertLWOToModelSurfaces: model \'%s\' has bad or missing vertex data", name.c_str() );
		return false;
	}

	vList = ( idVec3* )R_StaticAlloc( layer->point.count * sizeof( vList[0] ), TAG_MODEL );
	for( j = 0; j < layer->point.count; j++ )
	{
		vList[j].x = layer->point.pt[j].pos[0];
		vList[j].y = layer->point.pt[j].pos[2];
		vList[j].z = layer->point.pt[j].pos[1];
	}

	// vertex texture coords
	numTVertexes = 0;

	if( layer->nvmaps )
	{
		for( lwVMap* vm = layer->vmap; vm; vm = vm->next )
		{
			if( vm->type == LWID_( 'T', 'X', 'U', 'V' ) )
			{
				numTVertexes += vm->nverts;
			}
		}
	}

	if( numTVertexes )
	{
		tvList = ( idVec2* )Mem_Alloc( numTVertexes * sizeof( tvList[0] ), TAG_MODEL );
		int offset = 0;
		for( lwVMap* vm = layer->vmap; vm; vm = vm->next )
		{
			if( vm->type == LWID_( 'T', 'X', 'U', 'V' ) )
			{
				vm->offset = offset;
				for( k = 0; k < vm->nverts; k++ )
				{
					tvList[k + offset].x = vm->val[k][0];
					tvList[k + offset].y = 1.0f - vm->val[k][1];	// invert the t
				}
				offset += vm->nverts;
			}
		}
	}
	else
	{
		common->Warning( "ConvertLWOToModelSurfaces: model \'%s\' has bad or missing uv data", name.c_str() );
		numTVertexes = 1;
		tvList = ( idVec2* )Mem_ClearedAlloc( numTVertexes * sizeof( tvList[0] ), TAG_MODEL );
	}

	// It seems like the tools our artists are using often generate
	// verts and texcoords slightly separated that should be merged
	// note that we really should combine the surfaces with common materials
	// before doing this operation, because we can miss a slop combination
	// if they are in different surfaces

	vRemap = ( int* )R_StaticAlloc( layer->point.count * sizeof( vRemap[0] ), TAG_MODEL );

	if( fastLoad )
	{
		// renderbump doesn't care about vertex count
		for( j = 0; j < layer->point.count; j++ )
		{
			vRemap[j] = j;
		}
	}
	else
	{
		float vertexEpsilon = r_slopVertex.GetFloat();
		float expand = 2 * 32 * vertexEpsilon;
		idVec3 mins, maxs;

		SIMDProcessor->MinMax( mins, maxs, vList, layer->point.count );
		mins -= idVec3( expand, expand, expand );
		maxs += idVec3( expand, expand, expand );
		vertexSubset.Init( mins, maxs, 32, 1024 );
		for( j = 0; j < layer->point.count; j++ )
		{
			vRemap[j] = vertexSubset.FindVector( vList, j, vertexEpsilon );
		}
	}

	tvRemap = ( int* )R_StaticAlloc( numTVertexes * sizeof( tvRemap[0] ), TAG_MODEL );

	if( fastLoad )
	{
		// renderbump doesn't care about vertex count
		for( j = 0; j < numTVertexes; j++ )
		{
			tvRemap[j] = j;
		}
	}
	else
	{
		float texCoordEpsilon = r_slopTexCoord.GetFloat();
		float expand = 2 * 32 * texCoordEpsilon;
		idVec2 mins, maxs;

		SIMDProcessor->MinMax( mins, maxs, tvList, numTVertexes );
		mins -= idVec2( expand, expand );
		maxs += idVec2( expand, expand );
		texCoordSubset.Init( mins, maxs, 32, 1024 );
		for( j = 0; j < numTVertexes; j++ )
		{
			tvRemap[j] = texCoordSubset.FindVector( tvList, j, texCoordEpsilon );
		}
	}

	// WP-G1: bucket layer polygons by lwoSurf in a single O(P) pass instead of scanning every
	// polygon for every surface (which made loading O(S * P) and over-allocated per surface)
	idList<lwSurface*, TAG_MODEL>			lwoSurfPtrs;
	idHashIndex								lwoSurfHash( 1024, numLwoSurfs );
	idList< idList<int, TAG_MODEL>, TAG_MODEL > surfPolys;
	lwoSurfPtrs.SetNum( numLwoSurfs );
	surfPolys.SetNum( numLwoSurfs );
	for( lwoSurf = lwo->surf, i = 0; lwoSurf; lwoSurf = lwoSurf->next, i++ )
	{
		lwoSurfPtrs[i] = lwoSurf;
		const int key = ( int )( ( uintptr_t )lwoSurf ^ ( ( uintptr_t )lwoSurf >> 16 ) );
		lwoSurfHash.Add( key, i );
	}
	idTempArray<int> polySurf( layer->polygon.count );
	idTempArray<int> surfPolyCounts( numLwoSurfs );
	surfPolyCounts.Zero();
	for( j = 0; j < layer->polygon.count; j++ )
	{
		lwSurface* ptr = ( lwSurface* )layer->polygon.pol[j].surf.ptr;
		const int key = ( int )( ( uintptr_t )ptr ^ ( ( uintptr_t )ptr >> 16 ) );
		int foundIdx = -1;
		for( int idx = lwoSurfHash.First( key ); idx != -1; idx = lwoSurfHash.Next( idx ) )
		{
			if( lwoSurfPtrs[idx] == ptr )
			{
				foundIdx = idx;
				surfPolyCounts[idx]++;
				break;
			}
		}
		polySurf[j] = foundIdx;
	}
	for( i = 0; i < numLwoSurfs; i++ )
	{
		if( surfPolyCounts[i] > 0 )
		{
			surfPolys[i].Resize( surfPolyCounts[i] );
		}
	}
	for( j = 0; j < layer->polygon.count; j++ )
	{
		const int idx = polySurf[j];
		if( idx >= 0 )
		{
			surfPolys[idx].Append( j );
		}
	}

	// build the surfaces
	for( lwoSurf = lwo->surf, i = 0; lwoSurf; lwoSurf = lwoSurf->next, i++ )
	{
		im1 = declManager->FindMaterial( lwoSurf->name );

		bool normalsParsed = true;

		// completely ignore any explict normals on surfaces with a renderbump command
		// which will guarantee the best contours and least vertexes.
		const char* rb = im1->GetRenderBump();
		if( rb && rb[0] )
		{
			normalsParsed = false;
		}

		const int groupNum = GetStagingGroup( groups, shaderHash, im1, mergeGroups, !normalsParsed );

		const idList<int, TAG_MODEL>& polyIdxList = surfPolys[i];
		const int maxSurfIndexes = Max( 1, polyIdxList.Num() * 3 );

		// we need to find out how many unique vertex / texcoord combinations there are
		mvTable = ( matchVert_t* )R_ClearedStaticAlloc( maxSurfIndexes * sizeof( mvTable[0] ) );

		// we will have a hash chain based on the xyz values
		mvHash = ( matchVert_t** )R_ClearedStaticAlloc( layer->point.count * sizeof( mvHash[0] ) );

		idList<idDrawVert, TAG_MODEL>	objVerts;
		idList<int, TAG_MODEL>			objIndexes;
		objIndexes.Resize( polyIdxList.Num() * 3 );
		int								numObjVerts = 0;

		// find all the unique combinations
		float	normalEpsilon;
		if( fastLoad )
		{
			normalEpsilon = 1.0f;	// don't merge unless completely exact
		}
		else
		{
			normalEpsilon = 1.0f - r_slopNormal.GetFloat();
		}
		for( int pj = 0; pj < polyIdxList.Num(); pj++ )
		{
			lwPolygon* poly = &layer->polygon.pol[polyIdxList[pj]];

			if( poly->nverts != 3 )
			{
				common->Warning( "ConvertLWOToModelSurfaces: model %s has too many verts for a poly! Make sure you triplet it down", name.c_str() );
				continue;
			}

			for( k = 0; k < 3; k++ )
			{

				v = vRemap[poly->v[k].index];

				normal.x = poly->v[k].norm[0];
				normal.y = poly->v[k].norm[2];
				normal.z = poly->v[k].norm[1];

				// LWO models aren't all that pretty when it comes down to the floating point values they store
				normal.FixDegenerateNormal();

				tv = 0;

				color[0] = lwoSurf->color.rgb[0] * 255;
				color[1] = lwoSurf->color.rgb[1] * 255;
				color[2] = lwoSurf->color.rgb[2] * 255;
				color[3] = 255;

				// first set attributes from the vertex
				lwPoint*	pt = &layer->point.pt[poly->v[k].index];
				int nvm;
				for( nvm = 0; nvm < pt->nvmaps; nvm++ )
				{
					lwVMapPt* vm = &pt->vm[nvm];

					if( vm->vmap->type == LWID_( 'T', 'X', 'U', 'V' ) )
					{
						tv = tvRemap[vm->index + vm->vmap->offset];
					}
					if( vm->vmap->type == LWID_( 'R', 'G', 'B', 'A' ) )
					{
						for( int chan = 0; chan < 4; chan++ )
						{
							color[chan] = 255 * vm->vmap->val[vm->index][chan];
						}
					}
				}

				// then override with polygon attributes
				for( nvm = 0; nvm < poly->v[k].nvmaps; nvm++ )
				{
					lwVMapPt* vm = &poly->v[k].vm[nvm];

					if( vm->vmap->type == LWID_( 'T', 'X', 'U', 'V' ) )
					{
						tv = tvRemap[vm->index + vm->vmap->offset];
					}
					if( vm->vmap->type == LWID_( 'R', 'G', 'B', 'A' ) )
					{
						for( int chan = 0; chan < 4; chan++ )
						{
							color[chan] = 255 * vm->vmap->val[vm->index][chan];
						}
					}
				}

				// find a matching vert
				for( lastmv = NULL, mv = mvHash[v]; mv != NULL; lastmv = mv, mv = mv->next )
				{
					if( mv->tv != tv )
					{
						continue;
					}
					if( *( unsigned* )mv->color != *( unsigned* )color )
					{
						continue;
					}
					if( !normalsParsed )
					{
						// if we are going to create the normals, just
						// matching texcoords is enough
						break;
					}
					if( mv->normal * normal > normalEpsilon )
					{
						break;		// we already have this one
					}
				}
				if( !mv )
				{
					// allocate a new match vert and link to hash chain
					mv = &mvTable[ numObjVerts ];
					mv->v = v;
					mv->tv = tv;
					mv->normal = normal;
					*( unsigned* )mv->color = *( unsigned* )color;
					mv->next = NULL;
					if( lastmv )
					{
						lastmv->next = mv;
					}
					else
					{
						mvHash[v] = mv;
					}
					numObjVerts++;
				}

				objIndexes.Append( mv - mvTable );
			}
		}

		// allocate space for the indexes and copy them
		if( objIndexes.Num() > polyIdxList.Num() * 3 )
		{
			common->FatalError( "ConvertLWOToModelSurfaces: index miscount in LWO file %s", name.c_str() );
		}
		if( numObjVerts > polyIdxList.Num() * 3 )
		{
			common->FatalError( "ConvertLWOToModelSurfaces: vertex miscount in LWO file %s", name.c_str() );
		}

		// now allocate and generate the combined vertexes
		objVerts.SetNum( numObjVerts );

		for( j = 0; j < numObjVerts; j++ )
		{
			mv = &mvTable[j];
			objVerts[ j ].Clear();
			objVerts[ j ].xyz = vList[ mv->v ];
			objVerts[ j ].SetTexCoord( tvList[ mv->tv ] );
			objVerts[ j ].SetNormal( mv->normal );
			*( unsigned* )objVerts[j].color = *( unsigned* )mv->color;
		}

		R_StaticFree( mvTable );
		R_StaticFree( mvHash );

		AppendToStagingGroup( groups[groupNum], objVerts, objIndexes );
	}

	R_StaticFree( tvRemap );
	R_StaticFree( vRemap );
	R_StaticFree( tvList );
	R_StaticFree( vList );

	FinalizeStagingGroups( this, groups, timeStamp > 1451638800, fastLoad );

	return true;
}

/*
=================
idRenderModelStatic::ConvertLWOToASE
=================
*/
struct aseModel_s* idRenderModelStatic::ConvertLWOToASE( const struct st_lwObject* obj, const char* fileName )
{
	int j, k;
	aseModel_t* ase;

	if( !obj )
	{
		return NULL;
	}

	// NOTE: using new operator because aseModel_t contains idList class objects
	ase = new( TAG_MODEL ) aseModel_t;
	ase->timeStamp = obj->timeStamp;
	ase->objects.Resize( obj->nlayers, obj->nlayers );

	int materialRef = 0;

	for( lwSurface* surf = obj->surf; surf; surf = surf->next )
	{

		aseMaterial_t* mat = ( aseMaterial_t* )Mem_ClearedAlloc( sizeof( *mat ), TAG_MODEL );
		strcpy( mat->name, surf->name );
		mat->uTiling = mat->vTiling = 1;
		mat->angle = mat->uOffset = mat->vOffset = 0;
		ase->materials.Append( mat );

		lwLayer* layer = obj->layer;

		aseObject_t* object = ( aseObject_t* )Mem_ClearedAlloc( sizeof( *object ), TAG_MODEL );
		object->materialRef = materialRef++;

		aseMesh_t* mesh = &object->mesh;
		ase->objects.Append( object );

		mesh->numFaces = layer->polygon.count;
		mesh->numTVFaces = mesh->numFaces;
		mesh->faces = ( aseFace_t* )Mem_Alloc( mesh->numFaces  * sizeof( mesh->faces[0] ), TAG_MODEL );

		mesh->numVertexes = layer->point.count;
		mesh->vertexes = ( idVec3* )Mem_Alloc( mesh->numVertexes * sizeof( mesh->vertexes[0] ), TAG_MODEL );

		// vertex positions
		if( layer->point.count <= 0 )
		{
			common->Warning( "ConvertLWOToASE: model \'%s\' has bad or missing vertex data", name.c_str() );
		}

		for( j = 0; j < layer->point.count; j++ )
		{
			mesh->vertexes[j].x = layer->point.pt[j].pos[0];
			mesh->vertexes[j].y = layer->point.pt[j].pos[2];
			mesh->vertexes[j].z = layer->point.pt[j].pos[1];
		}

		// vertex texture coords
		mesh->numTVertexes = 0;

		if( layer->nvmaps )
		{
			for( lwVMap* vm = layer->vmap; vm; vm = vm->next )
			{
				if( vm->type == LWID_( 'T', 'X', 'U', 'V' ) )
				{
					mesh->numTVertexes += vm->nverts;
				}
			}
		}

		if( mesh->numTVertexes )
		{
			mesh->tvertexes = ( idVec2* )Mem_Alloc( mesh->numTVertexes * sizeof( mesh->tvertexes[0] ), TAG_MODEL );
			int offset = 0;
			for( lwVMap* vm = layer->vmap; vm; vm = vm->next )
			{
				if( vm->type == LWID_( 'T', 'X', 'U', 'V' ) )
				{
					vm->offset = offset;
					for( k = 0; k < vm->nverts; k++ )
					{
						mesh->tvertexes[k + offset].x = vm->val[k][0];
						mesh->tvertexes[k + offset].y = 1.0f - vm->val[k][1];	// invert the t
					}
					offset += vm->nverts;
				}
			}
		}
		else
		{
			common->Warning( "ConvertLWOToASE: model \'%s\' has bad or missing uv data", fileName );
			mesh->numTVertexes = 1;
			mesh->tvertexes = ( idVec2* )Mem_ClearedAlloc( mesh->numTVertexes * sizeof( mesh->tvertexes[0] ), TAG_MODEL );
		}

		mesh->normalsParsed = true;
		mesh->colorsParsed = true;	// because we are falling back to the surface color

		// triangles
		int faceIndex = 0;
		for( j = 0; j < layer->polygon.count; j++ )
		{
			lwPolygon* poly = &layer->polygon.pol[j];

			if( poly->surf.ptr != surf )
			{
				continue;
			}

			if( poly->nverts != 3 )
			{
				common->Warning( "ConvertLWOToASE: model %s has too many verts for a poly! Make sure you triplet it down", fileName );
				continue;
			}

			mesh->faces[faceIndex].faceNormal.x = poly->norm[0];
			mesh->faces[faceIndex].faceNormal.y = poly->norm[2];
			mesh->faces[faceIndex].faceNormal.z = poly->norm[1];

			for( k = 0; k < 3; k++ )
			{

				mesh->faces[faceIndex].vertexNum[k] = poly->v[k].index;

				mesh->faces[faceIndex].vertexNormals[k].x = poly->v[k].norm[0];
				mesh->faces[faceIndex].vertexNormals[k].y = poly->v[k].norm[2];
				mesh->faces[faceIndex].vertexNormals[k].z = poly->v[k].norm[1];

				// complete fallbacks
				mesh->faces[faceIndex].tVertexNum[k] = 0;

				mesh->faces[faceIndex].vertexColors[k][0] = surf->color.rgb[0] * 255;
				mesh->faces[faceIndex].vertexColors[k][1] = surf->color.rgb[1] * 255;
				mesh->faces[faceIndex].vertexColors[k][2] = surf->color.rgb[2] * 255;
				mesh->faces[faceIndex].vertexColors[k][3] = 255;

				// first set attributes from the vertex
				lwPoint*	pt = &layer->point.pt[poly->v[k].index];
				int nvm;
				for( nvm = 0; nvm < pt->nvmaps; nvm++ )
				{
					lwVMapPt* vm = &pt->vm[nvm];

					if( vm->vmap->type == LWID_( 'T', 'X', 'U', 'V' ) )
					{
						mesh->faces[faceIndex].tVertexNum[k] = vm->index + vm->vmap->offset;
					}
					if( vm->vmap->type == LWID_( 'R', 'G', 'B', 'A' ) )
					{
						for( int chan = 0; chan < 4; chan++ )
						{
							mesh->faces[faceIndex].vertexColors[k][chan] = 255 * vm->vmap->val[vm->index][chan];
						}
					}
				}

				// then override with polygon attributes
				for( nvm = 0; nvm < poly->v[k].nvmaps; nvm++ )
				{
					lwVMapPt* vm = &poly->v[k].vm[nvm];

					if( vm->vmap->type == LWID_( 'T', 'X', 'U', 'V' ) )
					{
						mesh->faces[faceIndex].tVertexNum[k] = vm->index + vm->vmap->offset;
					}
					if( vm->vmap->type == LWID_( 'R', 'G', 'B', 'A' ) )
					{
						for( int chan = 0; chan < 4; chan++ )
						{
							mesh->faces[faceIndex].vertexColors[k][chan] = 255 * vm->vmap->val[vm->index][chan];
						}
					}
				}
			}

			faceIndex++;
		}

		mesh->numFaces = faceIndex;
		mesh->numTVFaces = faceIndex;

		aseFace_t* newFaces = ( aseFace_t* )Mem_Alloc( mesh->numFaces * sizeof( mesh->faces[0] ), TAG_MODEL );
		memcpy( newFaces, mesh->faces, sizeof( mesh->faces[0] ) * mesh->numFaces );
		Mem_Free( mesh->faces );
		mesh->faces = newFaces;
	}

	return ase;
}

/*
=================
idRenderModelStatic::ConvertMAToModelSurfaces
=================
*/
bool idRenderModelStatic::ConvertMAToModelSurfaces( const struct maModel_s* ma )
{

	maObject_t* 	object;
	maMesh_t* 		mesh;
	maMaterial_t* 	material;

	const idMaterial* im1;
	int				objectNum;
	int				j, k;
	int				v, tv;
	int* 			vRemap;
	int* 			tvRemap;
	matchVert_t* 	mvTable;	// all of the match verts
	matchVert_t** 	mvHash;		// points inside mvTable for each xyz index
	matchVert_t* 	lastmv;
	matchVert_t* 	mv;
	idVec3			normal;
	float			uOffset, vOffset, textureSin, textureCos;
	float			uTiling, vTiling;
	byte* 			color;
	static byte	identityColor[4] = { 255, 255, 255, 255 };

	if( !ma )
	{
		return false;
	}
	if( ma->objects.Num() < 1 )
	{
		return false;
	}

	timeStamp = ma->timeStamp;

	// WP-G1: collect each material group into one 32-bit staging pair in O(N) instead of
	// quadratic R_MergeTriangles + _alloca
	idList<stagingGroup_t, TAG_MODEL>	groups;
	idHashIndex							shaderHash( 1024, ma->objects.Num() );
	const bool							mergeGroups = r_mergeModelSurfaces.GetBool();

	idVectorSubset<idVec3, 3> vertexSubset;
	idVectorSubset<idVec2, 2> texCoordSubset;

	// build the surfaces
	for( objectNum = 0; objectNum < ma->objects.Num(); objectNum++ )
	{
		object = ma->objects[objectNum];
		mesh = &object->mesh;
		if( ma->materials.Num() == 0 || object->materialRef < 0 || object->materialRef >= ma->materials.Num() )
		{
#if defined( DMAP )
			im1 = declManager->FindMaterial( "_default", false );
#else
			im1 = tr.defaultMaterial;
#endif
		}
		else
		{
			material = ma->materials[object->materialRef];
			im1 = declManager->FindMaterial( material->name );
		}

		bool normalsParsed = mesh->normalsParsed;

		// completely ignore any explict normals on surfaces with a renderbump command
		// which will guarantee the best contours and least vertexes.
		const char* rb = im1->GetRenderBump();
		if( rb != NULL && rb[0] != '\0' )
		{
			normalsParsed = false;
		}

		const int groupNum = GetStagingGroup( groups, shaderHash, im1, mergeGroups || ma->materials.Num() == 0, !normalsParsed );

		// It seems like the tools our artists are using often generate
		// verts and texcoords slightly separated that should be merged
		// note that we really should combine the surfaces with common materials
		// before doing this operation, because we can miss a slop combination
		// if they are in different surfaces

		vRemap = ( int* )R_StaticAlloc( mesh->numVertexes * sizeof( vRemap[0] ), TAG_MODEL );

		if( fastLoad )
		{
			// renderbump doesn't care about vertex count
			for( j = 0; j < mesh->numVertexes; j++ )
			{
				vRemap[j] = j;
			}
		}
		else
		{
			float vertexEpsilon = r_slopVertex.GetFloat();
			float expand = 2 * 32 * vertexEpsilon;
			idVec3 mins, maxs;

			SIMDProcessor->MinMax( mins, maxs, mesh->vertexes, mesh->numVertexes );
			mins -= idVec3( expand, expand, expand );
			maxs += idVec3( expand, expand, expand );
			vertexSubset.Init( mins, maxs, 32, 1024 );
			for( j = 0; j < mesh->numVertexes; j++ )
			{
				vRemap[j] = vertexSubset.FindVector( mesh->vertexes, j, vertexEpsilon );
			}
		}

		tvRemap = ( int* )R_StaticAlloc( mesh->numTVertexes * sizeof( tvRemap[0] ), TAG_MODEL );

		if( fastLoad )
		{
			// renderbump doesn't care about vertex count
			for( j = 0; j < mesh->numTVertexes; j++ )
			{
				tvRemap[j] = j;
			}
		}
		else
		{
			float texCoordEpsilon = r_slopTexCoord.GetFloat();
			float expand = 2 * 32 * texCoordEpsilon;
			idVec2 mins, maxs;

			SIMDProcessor->MinMax( mins, maxs, mesh->tvertexes, mesh->numTVertexes );
			mins -= idVec2( expand, expand );
			maxs += idVec2( expand, expand );
			texCoordSubset.Init( mins, maxs, 32, 1024 );
			for( j = 0; j < mesh->numTVertexes; j++ )
			{
				tvRemap[j] = texCoordSubset.FindVector( mesh->tvertexes, j, texCoordEpsilon );
			}
		}

		// we need to find out how many unique vertex / texcoord / color combinations
		// there are, because MA tracks them separately but we need them unified

		// the maximum possible number of combined vertexes is the number of indexes
		mvTable = ( matchVert_t* )R_ClearedStaticAlloc( mesh->numFaces * 3 * sizeof( mvTable[0] ) );

		// we will have a hash chain based on the xyz values
		mvHash = ( matchVert_t** )R_ClearedStaticAlloc( mesh->numVertexes * sizeof( mvHash[0] ) );

		idList<idDrawVert, TAG_MODEL>	objVerts;
		idList<int, TAG_MODEL>			objIndexes;
		objIndexes.Resize( mesh->numFaces * 3 );
		int								numObjVerts = 0;

		// init default normal, color and tex coord index
		normal.Zero();
		color = identityColor;
		tv = 0;

		// find all the unique combinations
		float normalEpsilon = 1.0f - r_slopNormal.GetFloat();
		for( j = 0; j < mesh->numFaces; j++ )
		{
			for( k = 0; k < 3; k++ )
			{
				v = mesh->faces[j].vertexNum[k];

				if( v < 0 || v >= mesh->numVertexes )
				{
					common->Error( "ConvertMAToModelSurfaces: bad vertex index in MA file %s", name.c_str() );
				}

				// collapse the position if it was slightly offset
				v = vRemap[v];

				// we may or may not have texcoords to compare
				if( mesh->numTVertexes != 0 )
				{
					tv = mesh->faces[j].tVertexNum[k];
					if( tv < 0 || tv >= mesh->numTVertexes )
					{
						common->Error( "ConvertMAToModelSurfaces: bad tex coord index in MA file %s", name.c_str() );
					}
					// collapse the tex coord if it was slightly offset
					tv = tvRemap[tv];
				}

				// we may or may not have normals to compare
				if( normalsParsed )
				{
					normal = mesh->faces[j].vertexNormals[k];
				}

				//BSM: Todo: Fix the vertex colors
				// we may or may not have colors to compare
				if( mesh->faces[j].vertexColors[k] != -1 && mesh->faces[j].vertexColors[k] != -999 )
				{

					color = &mesh->colors[mesh->faces[j].vertexColors[k] * 4];
				}

				// find a matching vert
				for( lastmv = NULL, mv = mvHash[v]; mv != NULL; lastmv = mv, mv = mv->next )
				{
					if( mv->tv != tv )
					{
						continue;
					}
					if( *( unsigned* )mv->color != *( unsigned* )color )
					{
						continue;
					}
					if( !normalsParsed )
					{
						// if we are going to create the normals, just
						// matching texcoords is enough
						break;
					}
					if( mv->normal * normal > normalEpsilon )
					{
						break;		// we already have this one
					}
				}
				if( !mv )
				{
					// allocate a new match vert and link to hash chain
					mv = &mvTable[ numObjVerts ];
					mv->v = v;
					mv->tv = tv;
					mv->normal = normal;
					*( unsigned* )mv->color = *( unsigned* )color;
					mv->next = NULL;
					if( lastmv )
					{
						lastmv->next = mv;
					}
					else
					{
						mvHash[v] = mv;
					}
					numObjVerts++;
				}

				objIndexes.Append( mv - mvTable );
			}
		}

		// allocate space for the indexes and copy them
		if( objIndexes.Num() > mesh->numFaces * 3 )
		{
			common->FatalError( "ConvertMAToModelSurfaces: index miscount in MA file %s", name.c_str() );
		}
		if( numObjVerts > mesh->numFaces * 3 )
		{
			common->FatalError( "ConvertMAToModelSurfaces: vertex miscount in MA file %s", name.c_str() );
		}

		// an MA allows the texture coordinates to be scaled, translated, and rotated
		//BSM: Todo: Does Maya support this and if so how
		//if ( ase->materials.Num() == 0 ) {
		uOffset = vOffset = 0.0f;
		uTiling = vTiling = 1.0f;
		textureSin = 0.0f;
		textureCos = 1.0f;
		//} else {
		//	material = ase->materials[object->materialRef];
		//	uOffset = -material->uOffset;
		//	vOffset = material->vOffset;
		//	uTiling = material->uTiling;
		//	vTiling = material->vTiling;
		//	textureSin = idMath::Sin( material->angle );
		//	textureCos = idMath::Cos( material->angle );
		//}

		// now allocate and generate the combined vertexes
		objVerts.SetNum( numObjVerts );

		for( j = 0; j < numObjVerts; j++ )
		{
			mv = &mvTable[j];
			objVerts[ j ].Clear();
			objVerts[ j ].xyz = mesh->vertexes[ mv->v ];
			objVerts[ j ].SetNormal( mv->normal );
			*( unsigned* )objVerts[j].color = *( unsigned* )mv->color;
			if( mesh->numTVertexes != 0 )
			{
				const idVec2& tv = mesh->tvertexes[ mv->tv ];
				float u = tv.x * uTiling + uOffset;
				float v = tv.y * vTiling + vOffset;
				objVerts[j].SetTexCoord( u * textureCos + v * textureSin, u * -textureSin + v * textureCos );
			}
		}

		R_StaticFree( mvTable );
		R_StaticFree( mvHash );
		R_StaticFree( tvRemap );
		R_StaticFree( vRemap );

		AppendToStagingGroup( groups[groupNum], objVerts, objIndexes );
	}

	FinalizeStagingGroups( this, groups, timeStamp > 1451638800, fastLoad );

	return true;
}

/*
=================
idRenderModelStatic::LoadASE
=================
*/
bool idRenderModelStatic::LoadASE( const char* fileName, ID_TIME_T* sourceTimeStamp )
{
	aseModel_t* ase;

	ase = ASE_Load( fileName );
	if( ase == NULL )
	{
		return false;
	}

	// RB
	*sourceTimeStamp = ase->timeStamp;

	ConvertASEToModelSurfaces( ase );

	ASE_Free( ase );

	return true;
}

/*
=================
idRenderModelStatic::LoadLWO
=================
*/
bool idRenderModelStatic::LoadLWO( const char* fileName, ID_TIME_T* sourceTimeStamp )
{
	unsigned int failID;
	int failPos;
	lwObject* lwo;

	lwo = lwGetObject( fileName, &failID, &failPos );
	if( lwo == NULL )
	{
		return false;
	}

	// RB
	*sourceTimeStamp = fileSystem->GetTimestamp( fileName );
	lwo->timeStamp = *sourceTimeStamp;

	ConvertLWOToModelSurfaces( lwo );

	lwFreeObject( lwo );

	return true;
}

/*
=================
idRenderModelStatic::LoadMA
=================
*/
bool idRenderModelStatic::LoadMA( const char* fileName, ID_TIME_T* sourceTimeStamp )
{
	maModel_t* ma;

	ma = MA_Load( fileName );
	if( ma == NULL )
	{
		return false;
	}

	// RB
	*sourceTimeStamp = ma->timeStamp;

	ConvertMAToModelSurfaces( ma );

	MA_Free( ma );

	return true;
}

/*
=================
idRenderModelStatic::LoadOBJ
=================
*/
bool idRenderModelStatic::LoadOBJ( const char* fileName, ID_TIME_T* sourceTimeStamp )
{
	objModel_t* obj;

	obj = OBJ_Load( fileName );
	if( obj == NULL )
	{
		return false;
	}

	// RB
	*sourceTimeStamp = obj->timeStamp;

	ConvertOBJToModelSurfaces( obj );

	OBJ_Free( obj );

	return true;
}
// RB end
