/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2020 Stephen Pridham (Mikkelsen tangent space support)
Copyright (C) 2021-2024 Robert Beckebans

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
#include "tr_trisurf_local.h"
#include <mikktspace.h>

/*
===================================================================================

WP-G1 ( Track G-Core ): 32-bit STAGING FINALIZATION

Importers collect one material group's welded vertexes and indexes into 32-bit
lists (idList<int> indexes, so a group may exceed the 16-bit triIndex_t limit).
R_FinalizeStagingTrianglesToChunks turns one staging pair into one or more
srfTriangles_t that each fit the R16_UINT index limit (65,535 verts) and the
static block byte budget, and adds them as surfaces to the model.

A group that already fits a single R16_UINT surface even after the mirror split
takes a bit-identical fast path: it emits one raw surface and lets FinishSurfaces
run the exact stock R_CleanupTriangles on it (Gate 1: retail Doom 3 models come
out byte for byte as before). Only a group that exceeds the limits runs the full
32-bit cleanup (degenerate filter, mirror split, normals/tangents derived across
the unsplit mesh) and is then partitioned into spatially tight chunks; those
chunks carry isAutoChunked so FinishSurfaces skips the re-cleanup.

===================================================================================
*/

// the R16_UINT index limit and the static block byte budget ( VERTCACHE_SIZE_MASK,
// defined directly so -DDMAP compiles without VertexCache.h )
static const int MAX_CHUNK_VERTS = 65535;
static const int STAGING_MAX_BLOCK_BYTES = 0x3fffff;

/*
===============
R_StagingFaceNegativePolarity

32-bit staging version of R_FaceNegativePolarity.
===============
*/
static bool R_StagingFaceNegativePolarity( const idList<idDrawVert, TAG_MODEL>& verts, const int* indexes, int firstIndex )
{
	const idDrawVert& a = verts[indexes[firstIndex + 0]];
	const idDrawVert& b = verts[indexes[firstIndex + 1]];
	const idDrawVert& c = verts[indexes[firstIndex + 2]];

	const idVec2 aST = a.GetTexCoord();
	const idVec2 bST = b.GetTexCoord();
	const idVec2 cST = c.GetTexCoord();

	const float area = ( bST[0] - aST[0] ) * ( cST[1] - aST[1] ) - ( bST[1] - aST[1] ) * ( cST[0] - aST[0] );
	return area < 0.0f;
}

/*
===============
R_StagingSilRemap

32-bit staging version of R_CreateSilRemap: silRemap[i] is the first vertex with
the same xyz (or i when r_useSilRemap is off).
===============
*/
static void R_StagingSilRemap( const idList<idDrawVert, TAG_MODEL>& verts, idList<int, TAG_MODEL>& silRemap )
{
	const int numVerts = verts.Num();

	silRemap.SetNum( numVerts );

	if( !r_useSilRemap.GetBool() )
	{
		for( int i = 0; i < numVerts; i++ )
		{
			silRemap[i] = i;
		}
		return;
	}

	idHashIndex hash( idMath::CeilPowerOfTwo( Max( numVerts, 1024 ) ), numVerts );

	for( int i = 0; i < numVerts; i++ )
	{
		const idDrawVert& v1 = verts[i];

		// Canonicalize -0.0f to +0.0f so vertices equal under IEEE == always share the same bucket
		const float cx = ( v1.xyz[0] == 0.0f ) ? 0.0f : v1.xyz[0];
		const float cy = ( v1.xyz[1] == 0.0f ) ? 0.0f : v1.xyz[1];
		const float cz = ( v1.xyz[2] == 0.0f ) ? 0.0f : v1.xyz[2];
		unsigned int bits[3];
		memcpy( &bits[0], &cx, sizeof( cx ) );
		memcpy( &bits[1], &cy, sizeof( cy ) );
		memcpy( &bits[2], &cz, sizeof( cz ) );
		const int hashKey = ( int )( bits[0] * 73856093u ^ bits[1] * 19349663u ^ bits[2] * 83492791u );
		int j;
		for( j = hash.First( hashKey ); j >= 0; j = hash.Next( j ) )
		{
			const idDrawVert& v2 = verts[j];
			if( v2.xyz[0] == v1.xyz[0] && v2.xyz[1] == v1.xyz[1] && v2.xyz[2] == v1.xyz[2] )
			{
				silRemap[i] = j;
				break;
			}
		}
		if( j < 0 )
		{
			silRemap[i] = i;
			hash.Add( hashKey, i );
		}
	}
}

/*
===============
R_StagingDuplicateMirroredVertexes

32-bit staging version of R_DuplicateMirroredVertexes: any vertex used by both
positive and negative texture polarity triangles is duplicated at the end of
verts, the negative-polarity corners are remapped to the duplicate, and silRemap
is extended for the appended mirror vertices.
===============
*/
static void R_StagingDuplicateMirroredVertexes( idList<idDrawVert, TAG_MODEL>& verts, idList<int, TAG_MODEL>& indexes,
		idList<int, TAG_MODEL>& silRemap )
{
	const int numVerts = verts.Num();

	idTempArray<tangentVert_t> tverts( numVerts );
	tverts.Zero();

	// mark each vert with the polarities it uses
	for( int i = 0; i + 2 < indexes.Num(); i += 3 )
	{
		const int polarity = R_StagingFaceNegativePolarity( verts, indexes.Ptr(), i ) ? 1 : 0;
		tverts[indexes[i + 0]].polarityUsed[polarity] = true;
		tverts[indexes[i + 1]].polarityUsed[polarity] = true;
		tverts[indexes[i + 2]].polarityUsed[polarity] = true;
	}

	// now create new vertex indices as needed
	int totalVerts = numVerts;
	for( int i = 0; i < numVerts; i++ )
	{
		if( tverts[i].polarityUsed[0] && tverts[i].polarityUsed[1] )
		{
			tverts[i].negativeRemap = totalVerts;
			totalVerts++;
		}
	}

	if( totalVerts == numVerts )
	{
		return;
	}

	// reserve exact final size up front so Append never reallocates quadratically
	if( totalVerts > verts.NumAllocated() )
	{
		verts.Resize( totalVerts );
	}
	if( totalVerts > silRemap.NumAllocated() )
	{
		silRemap.Resize( totalVerts );
	}

	// append the duplicates ( the mirror of i gets i's silRemap entry )
	for( int i = 0; i < numVerts; i++ )
	{
		if( tverts[i].negativeRemap )
		{
			const idDrawVert dup = verts[i];
			const int silDup = silRemap[i];
			verts.Append( dup );
			silRemap.Append( silDup );
		}
	}

	// change the negative-polarity corners to the duplicates
	for( int i = 0; i + 2 < indexes.Num(); i += 3 )
	{
		if( !R_StagingFaceNegativePolarity( verts, indexes.Ptr(), i ) )
		{
			continue;
		}
		for( int k = 0; k < 3; k++ )
		{
			const int j = tverts[indexes[i + k]].negativeRemap;
			if( j )
			{
				indexes[i + k] = j;
			}
		}
	}
}

/*
===============
R_StagingDeriveNormalsAndTangents

32-bit staging version of R_DeriveNormalsAndTangents (smoothed across dupVerts).
===============
*/
static void R_StagingDeriveNormalsAndTangents( idList<idDrawVert, TAG_MODEL>& verts, const idList<int, TAG_MODEL>& indexes,
		const idList<int, TAG_MODEL>& dupVerts )
{
	const int numVerts = verts.Num();

	idTempArray<idVec3> vertexNormals( numVerts );
	idTempArray<idVec3> vertexTangents( numVerts );
	idTempArray<idVec3> vertexBitangents( numVerts );

	vertexNormals.Zero();
	vertexTangents.Zero();
	vertexBitangents.Zero();

	for( int i = 0; i + 2 < indexes.Num(); i += 3 )
	{
		const int v0 = indexes[i + 0];
		const int v1 = indexes[i + 1];
		const int v2 = indexes[i + 2];

		const idDrawVert& a = verts[v0];
		const idDrawVert& b = verts[v1];
		const idDrawVert& c = verts[v2];

		const idVec2 aST = a.GetTexCoord();
		const idVec2 bST = b.GetTexCoord();
		const idVec2 cST = c.GetTexCoord();

		float d0[5];
		d0[0] = b.xyz[0] - a.xyz[0];
		d0[1] = b.xyz[1] - a.xyz[1];
		d0[2] = b.xyz[2] - a.xyz[2];
		d0[3] = bST[0] - aST[0];
		d0[4] = bST[1] - aST[1];

		float d1[5];
		d1[0] = c.xyz[0] - a.xyz[0];
		d1[1] = c.xyz[1] - a.xyz[1];
		d1[2] = c.xyz[2] - a.xyz[2];
		d1[3] = cST[0] - aST[0];
		d1[4] = cST[1] - aST[1];

		idVec3 normal;
		normal[0] = d1[1] * d0[2] - d1[2] * d0[1];
		normal[1] = d1[2] * d0[0] - d1[0] * d0[2];
		normal[2] = d1[0] * d0[1] - d1[1] * d0[0];

		const float f0 = idMath::InvSqrt( normal.x * normal.x + normal.y * normal.y + normal.z * normal.z );

		normal.x *= f0;
		normal.y *= f0;
		normal.z *= f0;

		// area sign bit
		const float area = d0[3] * d1[4] - d0[4] * d1[3];
		unsigned int areaBits;
		memcpy( &areaBits, &area, sizeof( areaBits ) );
		const unsigned int signBit = areaBits & ( 1u << 31 );

		idVec3 tangent;
		tangent[0] = d0[0] * d1[4] - d0[4] * d1[0];
		tangent[1] = d0[1] * d1[4] - d0[4] * d1[1];
		tangent[2] = d0[2] * d1[4] - d0[4] * d1[2];

		float f1 = idMath::InvSqrt( tangent.x * tangent.x + tangent.y * tangent.y + tangent.z * tangent.z );
		unsigned int f1Bits;
		memcpy( &f1Bits, &f1, sizeof( f1Bits ) );
		f1Bits ^= signBit;
		memcpy( &f1, &f1Bits, sizeof( f1 ) );

		tangent.x *= f1;
		tangent.y *= f1;
		tangent.z *= f1;

		idVec3 bitangent;
		bitangent[0] = d0[3] * d1[0] - d0[0] * d1[3];
		bitangent[1] = d0[3] * d1[1] - d0[1] * d1[3];
		bitangent[2] = d0[3] * d1[2] - d0[2] * d1[3];

		float f2 = idMath::InvSqrt( bitangent.x * bitangent.x + bitangent.y * bitangent.y + bitangent.z * bitangent.z );
		unsigned int f2Bits;
		memcpy( &f2Bits, &f2, sizeof( f2Bits ) );
		f2Bits ^= signBit;
		memcpy( &f2, &f2Bits, sizeof( f2 ) );

		bitangent.x *= f2;
		bitangent.y *= f2;
		bitangent.z *= f2;

		vertexNormals[v0] += normal;
		vertexTangents[v0] += tangent;
		vertexBitangents[v0] += bitangent;

		vertexNormals[v1] += normal;
		vertexTangents[v1] += tangent;
		vertexBitangents[v1] += bitangent;

		vertexNormals[v2] += normal;
		vertexTangents[v2] += tangent;
		vertexBitangents[v2] += bitangent;
	}

	// add the normal of a duplicated vertex to the normal of the first vertex with the same XYZ
	for( int i = 0; i + 1 < dupVerts.Num(); i += 2 )
	{
		vertexNormals[dupVerts[i + 0]] += vertexNormals[dupVerts[i + 1]];
	}

	// copy vertex normals to duplicated vertices
	for( int i = 0; i + 1 < dupVerts.Num(); i += 2 )
	{
		vertexNormals[dupVerts[i + 1]] = vertexNormals[dupVerts[i + 0]];
	}

	// Project the summed vectors onto the normal plane and normalize.
	for( int i = 0; i < numVerts; i++ )
	{
		const float normalScale = idMath::InvSqrt( vertexNormals[i].x * vertexNormals[i].x + vertexNormals[i].y * vertexNormals[i].y + vertexNormals[i].z * vertexNormals[i].z );
		vertexNormals[i].x *= normalScale;
		vertexNormals[i].y *= normalScale;
		vertexNormals[i].z *= normalScale;

		vertexTangents[i] -= ( vertexTangents[i] * vertexNormals[i] ) * vertexNormals[i];
		vertexBitangents[i] -= ( vertexBitangents[i] * vertexNormals[i] ) * vertexNormals[i];

		const float tangentScale = idMath::InvSqrt( vertexTangents[i].x * vertexTangents[i].x + vertexTangents[i].y * vertexTangents[i].y + vertexTangents[i].z * vertexTangents[i].z );
		vertexTangents[i].x *= tangentScale;
		vertexTangents[i].y *= tangentScale;
		vertexTangents[i].z *= tangentScale;

		const float bitangentScale = idMath::InvSqrt( vertexBitangents[i].x * vertexBitangents[i].x + vertexBitangents[i].y * vertexBitangents[i].y + vertexBitangents[i].z * vertexBitangents[i].z );
		vertexBitangents[i].x *= bitangentScale;
		vertexBitangents[i].y *= bitangentScale;
		vertexBitangents[i].z *= bitangentScale;
	}

	for( int i = 0; i < numVerts; i++ )
	{
		verts[i].SetNormal( vertexNormals[i] );
		verts[i].SetTangent( vertexTangents[i] );
		verts[i].SetBiTangent( vertexBitangents[i] );
	}
}

/*
===============
R_StagingDeriveTangentsWithoutNormals

32-bit staging version of the hand path of R_DeriveTangentsWithoutNormals.
===============
*/
static void R_StagingDeriveTangentsWithoutNormals( idList<idDrawVert, TAG_MODEL>& verts, const idList<int, TAG_MODEL>& indexes )
{
	const int numVerts = verts.Num();
	const int numIndexes = indexes.Num();

	idTempArray<idVec3> triangleTangents( numIndexes / 3 );
	idTempArray<idVec3> triangleBitangents( numIndexes / 3 );

	// calculate tangent vectors for each face in isolation
	for( int i = 0; i + 2 < numIndexes; i += 3 )
	{
		idVec3 temp;

		const idDrawVert& a = verts[indexes[i + 0]];
		const idDrawVert& b = verts[indexes[i + 1]];
		const idDrawVert& c = verts[indexes[i + 2]];

		const idVec2 aST = a.GetTexCoord();
		const idVec2 bST = b.GetTexCoord();
		const idVec2 cST = c.GetTexCoord();

		float d0[5];
		d0[0] = b.xyz[0] - a.xyz[0];
		d0[1] = b.xyz[1] - a.xyz[1];
		d0[2] = b.xyz[2] - a.xyz[2];
		d0[3] = bST[0] - aST[0];
		d0[4] = bST[1] - aST[1];

		float d1[5];
		d1[0] = c.xyz[0] - a.xyz[0];
		d1[1] = c.xyz[1] - a.xyz[1];
		d1[2] = c.xyz[2] - a.xyz[2];
		d1[3] = cST[0] - aST[0];
		d1[4] = cST[1] - aST[1];

		const float area = d0[3] * d1[4] - d0[4] * d1[3];
		if( fabs( area ) < 1e-20f )
		{
			triangleTangents[i / 3].Zero();
			triangleBitangents[i / 3].Zero();
			continue;
		}

		temp[0] = ( d0[0] * d1[4] - d0[4] * d1[0] );
		temp[1] = ( d0[1] * d1[4] - d0[4] * d1[1] );
		temp[2] = ( d0[2] * d1[4] - d0[4] * d1[2] );
		temp.Normalize();
		triangleTangents[i / 3] = temp;

		temp[0] = ( d0[3] * d1[0] - d0[0] * d1[3] );
		temp[1] = ( d0[3] * d1[1] - d0[1] * d1[3] );
		temp[2] = ( d0[3] * d1[2] - d0[2] * d1[3] );
		temp.Normalize();
		triangleBitangents[i / 3] = temp;
	}

	idTempArray<idVec3> vertexTangents( numVerts );
	idTempArray<idVec3> vertexBitangents( numVerts );

	for( int i = 0; i < numVerts; ++i )
	{
		vertexTangents[i].Zero();
		vertexBitangents[i].Zero();
	}

	// sum up the neighbors
	for( int i = 0; i + 2 < numIndexes; i += 3 )
	{
		for( int j = 0; j < 3; j++ )
		{
			vertexTangents[indexes[i + j]] += triangleTangents[i / 3];
			vertexBitangents[indexes[i + j]] += triangleBitangents[i / 3];
		}
	}

	// Project the summed vectors onto the normal plane and normalize.
	for( int i = 0; i < numVerts; i++ )
	{
		idVec3 normal = verts[i].GetNormal();
		normal.Normalize();

		vertexTangents[i] -= ( vertexTangents[i] * normal ) * normal;
		vertexTangents[i].Normalize();

		vertexBitangents[i] -= ( vertexBitangents[i] * normal ) * normal;
		vertexBitangents[i].Normalize();
	}

	for( int i = 0; i < numVerts; i++ )
	{
		verts[i].SetTangent( vertexTangents[i] );
		verts[i].SetBiTangent( vertexBitangents[i] );
	}
}

/*
===============
MikkTSpace staging callbacks

The same interface as mkGetPosition / mkGetNormal / mkGetTexCoord /
mkSetTSpaceBasic, but reading the 32-bit staging pair instead of a
srfTriangles_t (whose triIndex_t could not index a >65k staging mesh).
===============
*/

struct stagingMikkTSpaceData_t
{
	idList<idDrawVert, TAG_MODEL>*	verts;
	idList<int, TAG_MODEL>*			indexes;
};

static int mkStagingGetNumFaces( const SMikkTSpaceContext* pContext )
{
	const stagingMikkTSpaceData_t* data = reinterpret_cast<const stagingMikkTSpaceData_t*>( pContext->m_pUserData );
	return data->indexes->Num() / 3;
}

static int mkStagingGetNumVerticesOfFace( const SMikkTSpaceContext* pContext, const int iFace )
{
	return 3;
}

static void mkStagingGetPosition( const SMikkTSpaceContext* pContext, float fvPosOut[], const int iFace, const int iVert )
{
	const stagingMikkTSpaceData_t* data = reinterpret_cast<const stagingMikkTSpaceData_t*>( pContext->m_pUserData );

	const idDrawVert& vert = ( *data->verts )[ ( *data->indexes )[iFace * 3 + iVert] ];

	fvPosOut[0] = vert.xyz[0];
	fvPosOut[1] = vert.xyz[1];
	fvPosOut[2] = vert.xyz[2];
}

static void mkStagingGetNormal( const SMikkTSpaceContext* pContext, float fvNormOut[], const int iFace, const int iVert )
{
	const stagingMikkTSpaceData_t* data = reinterpret_cast<const stagingMikkTSpaceData_t*>( pContext->m_pUserData );

	const idDrawVert& vert = ( *data->verts )[ ( *data->indexes )[iFace * 3 + iVert] ];

	const idVec3 norm = vert.GetNormal();
	fvNormOut[0] = norm.x;
	fvNormOut[1] = norm.y;
	fvNormOut[2] = norm.z;
}

static void mkStagingGetTexCoord( const SMikkTSpaceContext* pContext, float fvTexcOut[], const int iFace, const int iVert )
{
	const stagingMikkTSpaceData_t* data = reinterpret_cast<const stagingMikkTSpaceData_t*>( pContext->m_pUserData );

	const idDrawVert& vert = ( *data->verts )[ ( *data->indexes )[iFace * 3 + iVert] ];

	const idVec2 texCoord = vert.GetTexCoord();
	fvTexcOut[0] = texCoord.x;
	fvTexcOut[1] = texCoord.y;
}

static void mkStagingSetTSpaceBasic( const SMikkTSpaceContext* pContext, const float fvTangent[], const float fSign, const int iFace, const int iVert )
{
	stagingMikkTSpaceData_t* data = reinterpret_cast<stagingMikkTSpaceData_t*>( pContext->m_pUserData );

	const int index = ( *data->indexes )[iFace * 3 + iVert];

	const idVec3 tangent( fvTangent[0], fvTangent[1], fvTangent[2] );
	( *data->verts )[index].SetTangent( tangent );
	( *data->verts )[index].SetBiTangentSign( fSign );
}

static bool R_StagingDeriveMikktspaceTangents( idList<idDrawVert, TAG_MODEL>& verts, idList<int, TAG_MODEL>& indexes )
{
	stagingMikkTSpaceData_t data;
	data.verts = &verts;
	data.indexes = &indexes;

	SMikkTSpaceInterface iface;
	memset( &iface, 0, sizeof( iface ) );
	iface.m_alloc = mkAlloc;
	iface.m_free = mkFree;
	iface.m_getNumFaces = mkStagingGetNumFaces;
	iface.m_getNumVerticesOfFace = mkStagingGetNumVerticesOfFace;
	iface.m_getPosition = mkStagingGetPosition;
	iface.m_getNormal = mkStagingGetNormal;
	iface.m_getTexCoord = mkStagingGetTexCoord;
	iface.m_setTSpaceBasic = mkStagingSetTSpaceBasic;

	SMikkTSpaceContext context;
	memset( &context, 0, sizeof( context ) );
	context.m_pInterface = &iface;
	context.m_pUserData = &data;

	return ( genTangSpaceDefault( &context ) != 0 );
}

/*
===============
R_StagingBuildDominantTris

32-bit staging version of R_BuildDominantTris: the largest triangle using each
vertex, with int vertex indexes ( dominantTri_t's v2/v3 are 16-bit, too small
for a staging mesh ).
===============
*/
struct stagingDominantTri_t
{
	int		v2, v3;
	float	normalizationScale[3];
};

static void R_StagingBuildDominantTris( const idList<idDrawVert, TAG_MODEL>& verts, const idList<int, TAG_MODEL>& indexes,
		idList<stagingDominantTri_t>& domTris )
{
	const int numIndexes = indexes.Num();

	idTempArray<indexSort_t> ind( numIndexes );
	for( int i = 0; i < numIndexes; i++ )
	{
		ind[i].vertexNum = indexes[i];
		ind[i].faceNum = i / 3;
	}
	qsort( ind.Ptr(), numIndexes, sizeof( indexSort_t ), IndexSort );

	domTris.SetNum( verts.Num() );
	memset( domTris.Ptr(), 0, verts.Num() * sizeof( domTris[0] ) );

	for( int i = 0; i < numIndexes; )
	{
		float maxArea = 0;
		const int vertNum = ind[i].vertexNum;
		int j;
		for( j = 0; i + j < numIndexes && ind[i + j].vertexNum == vertNum; j++ )
		{
			float d0[5], d1[5];
			idVec3 normal, tangent, bitangent;

			const int i1 = indexes[ind[i + j].faceNum * 3 + 0];
			const int i2 = indexes[ind[i + j].faceNum * 3 + 1];
			const int i3 = indexes[ind[i + j].faceNum * 3 + 2];

			const idDrawVert& a = verts[i1];
			const idDrawVert& b = verts[i2];
			const idDrawVert& c = verts[i3];

			const idVec2 aST = a.GetTexCoord();
			const idVec2 bST = b.GetTexCoord();
			const idVec2 cST = c.GetTexCoord();

			d0[0] = b.xyz[0] - a.xyz[0];
			d0[1] = b.xyz[1] - a.xyz[1];
			d0[2] = b.xyz[2] - a.xyz[2];
			d0[3] = bST[0] - aST[0];
			d0[4] = bST[1] - aST[1];

			d1[0] = c.xyz[0] - a.xyz[0];
			d1[1] = c.xyz[1] - a.xyz[1];
			d1[2] = c.xyz[2] - a.xyz[2];
			d1[3] = cST[0] - aST[0];
			d1[4] = cST[1] - aST[1];

			normal[0] = ( d1[1] * d0[2] - d1[2] * d0[1] );
			normal[1] = ( d1[2] * d0[0] - d1[0] * d0[2] );
			normal[2] = ( d1[0] * d0[1] - d1[1] * d0[0] );

			float area = normal.Length();

			if( area < maxArea )
			{
				continue;
			}
			maxArea = area;

			if( i1 == vertNum )
			{
				domTris[vertNum].v2 = i2;
				domTris[vertNum].v3 = i3;
			}
			else if( i2 == vertNum )
			{
				domTris[vertNum].v2 = i3;
				domTris[vertNum].v3 = i1;
			}
			else
			{
				domTris[vertNum].v2 = i1;
				domTris[vertNum].v3 = i2;
			}

			float len = area;
			if( len < 0.001f )
			{
				len = 0.001f;
			}
			domTris[vertNum].normalizationScale[2] = 1.0f / len;		// normal

			// texture area
			area = d0[3] * d1[4] - d0[4] * d1[3];

			tangent[0] = ( d0[0] * d1[4] - d0[4] * d1[0] );
			tangent[1] = ( d0[1] * d1[4] - d0[4] * d1[1] );
			tangent[2] = ( d0[2] * d1[4] - d0[4] * d1[2] );
			len = tangent.Length();
			if( len < 0.001f )
			{
				len = 0.001f;
			}
			domTris[vertNum].normalizationScale[0] = ( area > 0 ? 1 : -1 ) / len;	// tangents[0]

			bitangent[0] = ( d0[3] * d1[0] - d0[0] * d1[3] );
			bitangent[1] = ( d0[3] * d1[1] - d0[1] * d1[3] );
			bitangent[2] = ( d0[3] * d1[2] - d0[2] * d1[3] );
			len = bitangent.Length();
			if( len < 0.001f )
			{
				len = 0.001f;
			}
#ifdef DERIVE_UNSMOOTHED_BITANGENT
			domTris[vertNum].normalizationScale[1] = ( area > 0 ? 1 : -1 );
#else
			domTris[vertNum].normalizationScale[1] = ( area > 0 ? 1 : -1 ) / len;	// tangents[1]
#endif
		}
		i += j;
	}
}

/*
===============
R_StagingDeriveUnsmoothedNormalsAndTangents

32-bit staging version of R_DeriveUnsmoothedNormalsAndTangents.
===============
*/
static void R_StagingDeriveUnsmoothedNormalsAndTangents( idList<idDrawVert, TAG_MODEL>& verts, const idList<stagingDominantTri_t>& domTris )
{
	for( int i = 0; i < verts.Num(); i++ )
	{
		float d0, d1, d2, d3, d4;
		float d5, d6, d7, d8, d9;
		float s0, s1, s2;
		float n0, n1, n2;
		float t0, t1, t2;
		float t3, t4, t5;

		const stagingDominantTri_t& dt = domTris[i];

		idDrawVert& a = verts[i];
		const idDrawVert& b = verts[dt.v2];
		const idDrawVert& c = verts[dt.v3];

		const idVec2 aST = a.GetTexCoord();
		const idVec2 bST = b.GetTexCoord();
		const idVec2 cST = c.GetTexCoord();

		d0 = b.xyz[0] - a.xyz[0];
		d1 = b.xyz[1] - a.xyz[1];
		d2 = b.xyz[2] - a.xyz[2];
		d3 = bST[0] - aST[0];
		d4 = bST[1] - aST[1];

		d5 = c.xyz[0] - a.xyz[0];
		d6 = c.xyz[1] - a.xyz[1];
		d7 = c.xyz[2] - a.xyz[2];
		d8 = cST[0] - aST[0];
		d9 = cST[1] - aST[1];

		s0 = dt.normalizationScale[0];
		s1 = dt.normalizationScale[1];
		s2 = dt.normalizationScale[2];

		n0 = s2 * ( d6 * d2 - d7 * d1 );
		n1 = s2 * ( d7 * d0 - d5 * d2 );
		n2 = s2 * ( d5 * d1 - d6 * d0 );

		t0 = s0 * ( d0 * d9 - d4 * d5 );
		t1 = s0 * ( d1 * d9 - d4 * d6 );
		t2 = s0 * ( d2 * d9 - d4 * d7 );

#ifndef DERIVE_UNSMOOTHED_BITANGENT
		t3 = s1 * ( d3 * d5 - d0 * d8 );
		t4 = s1 * ( d3 * d6 - d1 * d8 );
		t5 = s1 * ( d3 * d7 - d2 * d8 );
#else
		t3 = s1 * ( n2 * t1 - n1 * t2 );
		t4 = s1 * ( n0 * t2 - n2 * t0 );
		t5 = s1 * ( n1 * t0 - n0 * t1 );
#endif

		a.SetNormal( n0, n1, n2 );
		a.SetTangent( t0, t1, t2 );
		a.SetBiTangent( t3, t4, t5 );
	}
}

/*
=================
R_EmitStagingSurface

One srfTriangles_t from a whole staging pair that already fits the R16_UINT
limits. tangentsCalculated is !fastLoad: the 32-bit cleanup already derived
normals/tangents and the sil data is rebuilt per chunk; on fastLoad nothing is
derived at all (FinishSurfaces only bounds the model).
=================
*/
static srfTriangles_t* R_EmitStagingSurface( const idList<idDrawVert, TAG_MODEL>& verts, const idList<int, TAG_MODEL>& indexes,
		bool tangentsCalculated )
{
	srfTriangles_t* tri = R_AllocStaticTriSurf();

	tri->numVerts = verts.Num();
	R_AllocStaticTriSurfVerts( tri, tri->numVerts );
	memcpy( tri->verts, verts.Ptr(), tri->numVerts * sizeof( tri->verts[0] ) );

	tri->numIndexes = indexes.Num();
	R_AllocStaticTriSurfIndexes( tri, tri->numIndexes );
	for( int i = 0; i < tri->numIndexes; i++ )
	{
		tri->indexes[i] = ( triIndex_t )indexes[i];
	}

	tri->generateNormals = false;
	tri->tangentsCalculated = tangentsCalculated;
	tri->isAutoChunked = false;

	R_BoundTriSurf( tri );

	if( !tangentsCalculated )
	{
		// fastLoad: FinishSurfaces only bounds the model, so nothing else to do
		return tri;
	}

	R_CreateSilIndexes( tri );
	R_CreateDupVerts( tri );

	return tri;
}

/*
=================
R_FinalizeStagingPass

Runs the 32-bit cleanup (degenerate filter, mirror split, normals/tangents or
MikkTSpace across the unsplit mesh) and partitions a single staging side into
<= 65,535-vert R16_UINT chunks.
=================
*/
static void R_FinalizeStagingPass( idList<idDrawVert, TAG_MODEL>& verts, idList<int, TAG_MODEL>& indexes,
		bool generateNormals, bool useUnsmoothedTangents, bool useMikktspace, bool fastLoad,
		const idMaterial* shader, idRenderModel* outModel, int& nextSurfId, bool skipMirroredVertSplit )
{
	// ---- full 32-bit cleanup before chunking into R16_UINT surfaces ----
	if( !fastLoad )
	{
		// a. 32-bit silRemap, and filter out the degenerate triangles it finds
		idList<int, TAG_MODEL> silRemap;
		R_StagingSilRemap( verts, silRemap );

		int w = 0;
		for( int i = 0; i + 2 < indexes.Num(); i += 3 )
		{
			const int s0 = silRemap[indexes[i + 0]];
			const int s1 = silRemap[indexes[i + 1]];
			const int s2 = silRemap[indexes[i + 2]];
			if( s0 == s1 || s1 == s2 || s2 == s0 )
			{
				continue;
			}
			indexes[w++] = indexes[i + 0];
			indexes[w++] = indexes[i + 1];
			indexes[w++] = indexes[i + 2];
		}
		indexes.SetNum( w );
		if( indexes.Num() == 0 )
		{
			return;
		}

		// b. 32-bit mirror split, keeping silRemap aligned with the appended verts
		if( !skipMirroredVertSplit )
		{
			R_StagingDuplicateMirroredVertexes( verts, indexes, silRemap );
		}

		// dupVerts pairs (i, silRemap[i]) for the normal smoothing below
		int dupCount = 0;
		for( int i = 0; i < verts.Num(); i++ )
		{
			if( silRemap[i] != i )
			{
				dupCount++;
			}
		}
		idList<int, TAG_MODEL> dupVerts;
		if( dupCount > 0 )
		{
			dupVerts.Resize( dupCount * 2 );
			for( int i = 0; i < verts.Num(); i++ )
			{
				if( silRemap[i] != i )
				{
					dupVerts.Append( i );
					dupVerts.Append( silRemap[i] );
				}
			}
		}

		// c. normals and tangents derived across the whole unsplit 32-bit mesh
		if( useUnsmoothedTangents )
		{
			idList<stagingDominantTri_t> domTris;
			R_StagingBuildDominantTris( verts, indexes, domTris );
			R_StagingDeriveUnsmoothedNormalsAndTangents( verts, domTris );
		}
		else if( !generateNormals )
		{
			bool mikkOk = false;
			if( useMikktspace )
			{
				mikkOk = R_StagingDeriveMikktspaceTangents( verts, indexes );
				if( !mikkOk )
				{
					idLib::Warning( "Mikkelsen tangent space calculation failed" );
				}
			}
			if( !mikkOk )
			{
				R_StagingDeriveTangentsWithoutNormals( verts, indexes );
			}
		}
		else
		{
			R_StagingDeriveNormalsAndTangents( verts, indexes, dupVerts );
		}
	}

	// still one surface after the cleanup ( or the whole fastLoad group )?
	if( verts.Num() <= MAX_CHUNK_VERTS
			&& verts.Num() * ( int )sizeof( idDrawVert ) <= STAGING_MAX_BLOCK_BYTES
			&& indexes.Num() * ( int )sizeof( triIndex_t ) <= STAGING_MAX_BLOCK_BYTES )
	{
		srfTriangles_t* tri = R_EmitStagingSurface( verts, indexes, !fastLoad );

		modelSurface_t surf;
		surf.id = nextSurfId++;
		surf.shader = shader;
		surf.geometry = tri;
		outModel->AddSurface( surf );
		return;
	}

	// ---- spatial triangle ordering, then greedy partition into <= 65,535-vert chunks ----
	idBounds triBounds;
	SIMDProcessor->MinMax( triBounds[0], triBounds[1], verts.Ptr(), verts.Num() );
	const idVec3 size = triBounds[1] - triBounds[0];
	int axis = 0;
	if( size[1] > size[axis] )
	{
		axis = 1;
	}
	if( size[2] > size[axis] )
	{
		axis = 2;
	}

	// bucket the triangles along the longest axis so the chunks stay spatially tight
	static const int NUM_BUCKETS = 1024;
	const int numTris = indexes.Num() / 3;
	const float scale = ( size[axis] > 0.0f ) ? ( float )( NUM_BUCKETS - 1 ) / size[axis] : 0.0f;

	idTempArray<int> bucketStart( NUM_BUCKETS + 1 );
	memset( bucketStart.Ptr(), 0, ( NUM_BUCKETS + 1 ) * sizeof( int ) );

	idList<int, TAG_MODEL> triOrder;
	triOrder.SetNum( numTris );
	{
		// counting sort by bucket
		idTempArray<int> bucketOf( numTris );
		for( int t = 0; t < numTris; t++ )
		{
			const float c = ( verts[indexes[t * 3 + 0]].xyz[axis] + verts[indexes[t * 3 + 1]].xyz[axis] + verts[indexes[t * 3 + 2]].xyz[axis] ) * ( 1.0f / 3.0f );
			int b = ( int )( ( c - triBounds[0][axis] ) * scale );
			if( b < 0 )
			{
				b = 0;
			}
			if( b >= NUM_BUCKETS )
			{
				b = NUM_BUCKETS - 1;
			}
			bucketOf[t] = b;
			bucketStart[b + 1]++;
		}
		for( int b = 0; b < NUM_BUCKETS; b++ )
		{
			bucketStart[b + 1] += bucketStart[b];
		}
		for( int t = 0; t < numTris; t++ )
		{
			triOrder[bucketStart[bucketOf[t]]++] = t;
		}
	}

	// greedy partition with a timestamped vertRemap ( O(chunkTris) per chunk, no full clear )
	idList<int, TAG_MODEL> vertRemap;
	vertRemap.SetNum( verts.Num() );
	idTempArray<int> vertStamp( verts.Num() );
	memset( vertStamp.Ptr(), 0, verts.Num() * sizeof( int ) );
	int stamp = 1;

	idList<idDrawVert, TAG_MODEL> chunkVerts;
	idList<int, TAG_MODEL> chunkIndexes;
	chunkVerts.Resize( Min( verts.Num(), MAX_CHUNK_VERTS ) );
	chunkIndexes.Resize( Min( indexes.Num(), 65536 ) );
	int chunkTris = 0;

	idList<srfTriangles_t*, TAG_MODEL> emitted;

	for( int ti = 0; ti < numTris; ti++ )
	{
		const int t = triOrder[ti];
		const int cv[3] = { indexes[t * 3 + 0], indexes[t * 3 + 1], indexes[t * 3 + 2] };

		int r[3];
		int newV[3];
		int nNew;

		// map the corners into the current chunk, counting the new vertexes
		nNew = 0;
		for( int k = 0; k < 3; k++ )
		{
			const int v = cv[k];
			if( vertStamp[v] != stamp )
			{
				vertStamp[v] = stamp;
				vertRemap[v] = chunkVerts.Num() + nNew;
				newV[nNew] = v;
				nNew++;
			}
			r[k] = vertRemap[v];
		}

		// would this triangle overflow the chunk?
		if( chunkTris > 0 && ( chunkVerts.Num() + nNew > MAX_CHUNK_VERTS
				|| ( chunkVerts.Num() + nNew ) * ( int )sizeof( idDrawVert ) > STAGING_MAX_BLOCK_BYTES
				|| ( chunkIndexes.Num() + 3 ) * ( int )sizeof( triIndex_t ) > STAGING_MAX_BLOCK_BYTES ) )
		{
			emitted.Append( R_EmitStagingSurface( chunkVerts, chunkIndexes, !fastLoad ) );
			chunkVerts.SetNum( 0 );
			chunkIndexes.SetNum( 0 );
			chunkTris = 0;
			stamp++;

			// re-map this triangle into the fresh chunk
			nNew = 0;
			for( int k = 0; k < 3; k++ )
			{
				const int v = cv[k];
				if( vertStamp[v] != stamp )
				{
					vertStamp[v] = stamp;
					vertRemap[v] = nNew;
					newV[nNew] = v;
					nNew++;
				}
				r[k] = vertRemap[v];
			}
		}

		for( int k = 0; k < nNew; k++ )
		{
			chunkVerts.Append( verts[newV[k]] );
		}
		const int needIdx = chunkIndexes.Num() + 3;
		const int capIdx = chunkIndexes.NumAllocated();
		if( needIdx > capIdx )
		{
			const int growIdx = ( capIdx > 0 && capIdx <= INT_MAX / 2 ) ? Max( needIdx, capIdx * 2 ) : needIdx;
			chunkIndexes.Resize( growIdx );
		}
		chunkIndexes.Append( r[0] );
		chunkIndexes.Append( r[1] );
		chunkIndexes.Append( r[2] );
		chunkTris++;
	}
	if( chunkTris > 0 )
	{
		emitted.Append( R_EmitStagingSurface( chunkVerts, chunkIndexes, !fastLoad ) );
	}

	// the whole group was split: mark every chunk so FinishSurfaces treats chunked bounds atomically
	const bool autoChunked = ( emitted.Num() > 1 );
	for( int i = 0; i < emitted.Num(); i++ )
	{
		srfTriangles_t* tri = emitted[i];
		tri->isAutoChunked = autoChunked;

		modelSurface_t surf;
		surf.id = nextSurfId++;
		surf.shader = shader;
		surf.geometry = tri;
		outModel->AddSurface( surf );
	}
}

void R_FinalizeStagingTrianglesToChunks( idList<idDrawVert, TAG_MODEL>& verts, idList<int, TAG_MODEL>& indexes,
		bool generateNormals, bool useUnsmoothedTangents, bool useMikktspace, bool fastLoad,
		const idMaterial* shader, idRenderModel* outModel, int& nextSurfId, bool skipMirroredVertSplit )
{
	if( verts.Num() == 0 || indexes.Num() < 3 )
	{
		return;
	}

	// ---- bit-identical 0-parity fast path ( !fastLoad ) ----
	// the group fits one R16_UINT surface even after the mirror split: emit it raw and
	// let FinishSurfaces run the exact stock R_CleanupTriangles (and ShouldCreateBackSides) on it
	if( !fastLoad )
	{
		// estimate the mirror split in one quick pass over the triangle polarities
		int estimatedMirroredVerts = 0;
		if( !skipMirroredVertSplit )
		{
			idTempArray<byte> polarity( verts.Num() );
			memset( polarity.Ptr(), 0, verts.Num() );
			for( int i = 0; i + 2 < indexes.Num(); i += 3 )
			{
				const byte bit = R_StagingFaceNegativePolarity( verts, indexes.Ptr(), i ) ? 2 : 1;
				polarity[indexes[i + 0]] |= bit;
				polarity[indexes[i + 1]] |= bit;
				polarity[indexes[i + 2]] |= bit;
			}
			for( int i = 0; i < verts.Num(); i++ )
			{
				if( ( polarity[i] & 3 ) == 3 )
				{
					estimatedMirroredVerts++;
				}
			}
		}

		if( verts.Num() <= MAX_CHUNK_VERTS
				&& verts.Num() + estimatedMirroredVerts <= MAX_CHUNK_VERTS
				&& verts.Num() * ( int )sizeof( idDrawVert ) <= STAGING_MAX_BLOCK_BYTES
				&& ( int64 )indexes.Num() * ( int64 )sizeof( triIndex_t ) <= STAGING_MAX_BLOCK_BYTES )
		{
			srfTriangles_t* tri = R_AllocStaticTriSurf();

			tri->numVerts = verts.Num();
			R_AllocStaticTriSurfVerts( tri, tri->numVerts );
			memcpy( tri->verts, verts.Ptr(), tri->numVerts * sizeof( tri->verts[0] ) );

			tri->numIndexes = indexes.Num();
			R_AllocStaticTriSurfIndexes( tri, tri->numIndexes );
			for( int i = 0; i < tri->numIndexes; i++ )
			{
				tri->indexes[i] = ( triIndex_t )indexes[i];
			}

			tri->generateNormals = generateNormals;
			tri->tangentsCalculated = false;
			tri->isAutoChunked = false;

			R_BoundTriSurf( tri );

			modelSurface_t surf;
			surf.id = nextSurfId++;
			surf.shader = shader;
			surf.geometry = tri;
			outModel->AddSurface( surf );
			return;
		}
	}

	// generate two-sided back faces at the 32-bit staging stage before mirror-split & chunking so
	// back-side chunks keep smooth cross-chunk tangents and never exceed the 65,535-vert limit
	const bool createBackSides = ( !fastLoad && shader != NULL && shader->ShouldCreateBackSides() );
	idList<idDrawVert, TAG_MODEL>	backVerts;
	idList<int, TAG_MODEL>			backIndexes;
	if( createBackSides )
	{
		backVerts = verts;
		backIndexes = indexes;
		for( int i = 0; i < backVerts.Num(); i++ )
		{
			backVerts[i].SetNormal( vec3_origin - backVerts[i].GetNormal() );
		}
		for( int i = 0; i + 2 < backIndexes.Num(); i += 3 )
		{
			SwapValues( backIndexes[i + 0], backIndexes[i + 1] );
		}
	}

	R_FinalizeStagingPass( verts, indexes, generateNormals, useUnsmoothedTangents, useMikktspace, fastLoad, shader, outModel, nextSurfId, skipMirroredVertSplit );

	if( createBackSides )
	{
		R_FinalizeStagingPass( backVerts, backIndexes, generateNormals, useUnsmoothedTangents, useMikktspace, fastLoad, shader, outModel, nextSurfId, skipMirroredVertSplit );
	}
}


/*
===================================================================================

VERTEX / INDEX CACHING

===================================================================================
*/

#if !defined( DMAP )

/*
===================
R_InitDrawSurfFromTri
===================
*/
void R_InitDrawSurfFromTri( drawSurf_t& ds, srfTriangles_t& tri, nvrhi::ICommandList* commandList )
{
	if( tri.numIndexes == 0 )
	{
		ds.numIndexes = 0;
		return;
	}

	// copy verts and indexes to this frame's hardware memory if they aren't already there
	//
	// deformed surfaces will not have any vertices but the ambient cache will have already
	// been created for them.
	if( ( tri.verts == NULL ) && !tri.referencedIndexes )
	{
		// pre-generated shadow models will not have any verts, just shadowVerts
		tri.ambientCache = 0;
	}
	else if( !vertexCache.CacheIsCurrent( tri.ambientCache ) )
	{
		tri.ambientCache = vertexCache.AllocVertex( tri.verts, tri.numVerts, sizeof( idDrawVert ), commandList );
	}
	if( !vertexCache.CacheIsCurrent( tri.indexCache ) )
	{
		tri.indexCache = vertexCache.AllocIndex( tri.indexes, tri.numIndexes, sizeof( triIndex_t ), commandList );
	}

	ds.numIndexes = tri.numIndexes;
	ds.ambientCache = tri.ambientCache;
	ds.indexCache = tri.indexCache;
	ds.jointCache = 0;
}

/*
===================
R_CreateStaticBuffersForTri

For static surfaces, the indexes, ambient, and shadow buffers can be pre-created at load
time, rather than being re-created each frame in the frame temporary buffers.
===================
*/
void R_CreateStaticBuffersForTri( srfTriangles_t& tri, nvrhi::ICommandList* commandList )
{
	//puncho start - static arena (P2b.1.8): a retained model keeps its static buffers (StaticHandleValid, false at
	// r_staticArenaSplit 0, so every load uploads as before); in EndLevelLoad's preflight this only measures
	const int indexBytes = ( tri.indexes != NULL ) ? ( int )( tri.numIndexes * sizeof( tri.indexes[0] ) ) : 0;
	const int vertexBytes = ( tri.verts != NULL ) ? ( int )( tri.numVerts * sizeof( tri.verts[0] ) ) : 0;
	if( !vertexCache.StaticUploadNeeded( tri.indexCache, indexBytes, tri.ambientCache, vertexBytes ) )
	{
		return;
	}
	//puncho end
	tri.indexCache = 0;
	tri.ambientCache = 0;
	tri.staticBlockVertex = 0;		// track F ( F7k ): a block of its own

	// index cache
	if( tri.indexes != NULL )
	{
		tri.indexCache = vertexCache.AllocStaticIndex( tri.indexes, tri.numIndexes * sizeof( tri.indexes[0] ), commandList );
	}

	// vertex cache
	if( tri.verts != NULL )
	{
		tri.ambientCache = vertexCache.AllocStaticVertex( tri.verts, tri.numVerts * sizeof( tri.verts[0] ), commandList );
	}
}

idCVar r_staticAreaBlocks( "r_staticAreaBlocks", "1", CVAR_RENDERER | CVAR_BOOL, "upload a world area's surfaces in shared static blocks, so the backend can draw neighbouring surfaces as one ( r_joinDraws ); 0 = a block each surface; read at a level's load" );

/*
===================
R_ClearStaleStaticBlockHandles

WP-G2: a surface that keeps handles from a previous load's block packing ( it was
not the block's first surface, or the block's byte sizes differ from its own )
must not let StaticUploadNeeded keep those handles when the packing changes
( r_staticModelBlocks / r_staticAreaBlocks toggled between loads ): reset them so
the surface uploads a block of its own below.
===================
*/
static void R_ClearStaleStaticBlockHandles( srfTriangles_t* tri )
{
	if( tri->staticBlockVertex != 0
			|| ( tri->indexCache != 0 && ( int )idVertexCache::CacheSizeBytes( tri->indexCache ) != ( int )( tri->numIndexes * sizeof( tri->indexes[0] ) ) )
			|| ( tri->ambientCache != 0 && ( int )idVertexCache::CacheSizeBytes( tri->ambientCache ) != ( int )( tri->numVerts * sizeof( tri->verts[0] ) ) ) )
	{
		tri->indexCache = 0;
		tri->ambientCache = 0;
		tri->staticBlockVertex = 0;
	}
}

/*
===================
R_CreateStaticBuffersForAreaModel

Track F ( F7k ): a world area model's surfaces uploaded in blocks: the vertexes of consecutive surfaces back to back in one
static vertex allocation, their indexes in one static index allocation, each surface's indexes rebased by its first vertex
in the block ( the GPU copy only: tri->indexes stay the surface's own, for the CPU's readers ). A block holds at most 65,536
vertexes ( 16-bit indexes ) and 4 MB of indexes ( a handle's size field ). Each surface's ambientCache is the block's vertex
handle, its indexCache the block's index handle moved to its own first index ( as GuiModel.cpp's sub-ranges ), and
staticBlockVertex its first vertex in the block. A surface without vertexes or indexes keeps a block of its own.
===================
*/
void R_CreateStaticBuffersForAreaModel( idRenderModel* model, nvrhi::ICommandList* commandList )
{
	R_CreateStaticBuffersForStaticModel( model, commandList, r_staticAreaBlocks.GetBool() );
}

/*
===================
R_CreateStaticBuffersForStaticModel

WP-G2: the same block packing generalized to any static model ( world areas and
DM_STATIC props ). When useBlocks is false, every surface keeps a block of its
own, as before the blocks existed.
===================
*/
void R_CreateStaticBuffersForStaticModel( idRenderModel* model, nvrhi::ICommandList* commandList, bool useBlocks )
{
	const int numSurfaces = model->NumSurfaces();
	static const int MAX_BLOCK_VERTS = 0x10000;
	static const int MAX_BLOCK_INDEX_BYTES = VERTCACHE_SIZE_MASK & ~15;
	//puncho start - renderer join v0001.3w: a STATIC handle's offset field counts STATIC_OFFSET_UNIT ( 16 ) bytes ( 2R R3.1,
	// VertexCache.h ), so a surface's indexes in the block must start on a unit for its indexCache to say where. Each
	// surface's run is padded to RUN_ALIGN indexes, a whole number of triangles and of units, with degenerate triangles
	// ( its own last index repeated ); the surface still draws only its own numIndexes
	static const int RUN_ALIGN = STATIC_BLOCK_RUN_ALIGN;		// shared with RB_JoinTouching ( RenderCommon.h )
	compile_time_assert( RUN_ALIGN % 3 == 0 && ( RUN_ALIGN * sizeof( triIndex_t ) ) % STATIC_OFFSET_UNIT == 0 );
	auto paddedRun = []( int numTriIndexes )
	{
		return ( ( numTriIndexes + RUN_ALIGN - 1 ) / RUN_ALIGN ) * RUN_ALIGN;
	};
	//puncho end
	int first = 0;
	while( first < numSurfaces )
	{
		srfTriangles_t* head = model->Surface( first )->geometry;
		if( head == NULL )
		{
			// WP-G2: a surface without geometry ( a lightgem-style surface ) has nothing to upload
			first++;
			continue;
		}
		if( !useBlocks || head->verts == NULL || head->indexes == NULL || head->numVerts <= 0 || head->numIndexes <= 0 )
		{
			R_ClearStaleStaticBlockHandles( head );		// WP-G2: the blocks were toggled off; drop any block handles
			R_CreateStaticBuffersForTri( *head, commandList );
			vertexCache.FlushStaticUploads( commandList );		//puncho - static index (2R R3.3): behind each surface (renderer join v0001.3w)
			first++;
			continue;
		}

		// the block: surfaces [ first, last ), each with vertexes and indexes
		int numVerts = 0;
		int numIndexes = 0;
		int last = first;
		for( ; last < numSurfaces; last++ )
		{
			const srfTriangles_t* tri = model->Surface( last )->geometry;
			if( tri == NULL || tri->verts == NULL || tri->indexes == NULL || tri->numVerts <= 0 || tri->numIndexes <= 0 ||		// WP-G2: NULL geometry ends the block
					numVerts + tri->numVerts > MAX_BLOCK_VERTS || ( int )( ( numIndexes + paddedRun( tri->numIndexes ) ) * sizeof( triIndex_t ) ) > MAX_BLOCK_INDEX_BYTES )	//puncho - renderer join v0001.3w: padded runs
			{
				break;
			}
			numVerts += tri->numVerts;
			numIndexes += paddedRun( tri->numIndexes );		//puncho - renderer join v0001.3w
		}
		if( last == first || ( last == first + 1 && !model->IsStaticWorldModel() ) )
		{
			// F7m ( review O1-S S-1 ): a surface alone past a block's limits keeps a block of its own ( and the
			// allocation's own error, as before F7k ), so the loop moves on.
			// WP-G2: a lone surface of a prop ( not a world area ) takes R_CreateStaticBuffersForTri directly -
			// a one-surface block would only copy the geometry for nothing
			R_ClearStaleStaticBlockHandles( head );
			R_CreateStaticBuffersForTri( *head, commandList );
			vertexCache.FlushStaticUploads( commandList );		//puncho - static index (2R R3.3): behind each surface (renderer join v0001.3w)
			first++;
			continue;
		}

		// the block's upload test as one call: a kept block's first surface holds its handles ( the preflight measures here )
		const int indexBytes = numIndexes * ( int )sizeof( triIndex_t );
		const int vertexBytes = numVerts * ( int )sizeof( idDrawVert );
		if( head->staticBlockVertex != 0
				|| ( head->indexCache != 0 && ( int )idVertexCache::CacheSizeBytes( head->indexCache ) != indexBytes )
				|| ( head->ambientCache != 0 && ( int )idVertexCache::CacheSizeBytes( head->ambientCache ) != vertexBytes ) )
		{
			// WP-G2: the block packing changed since the last load ( the toggle flipped, or the surface list moved ):
			// head's handles point into an old block; make StaticUploadNeeded ask for the new one
			head->indexCache = 0;
			head->ambientCache = 0;
		}
		if( vertexCache.StaticUploadNeeded( head->indexCache, indexBytes, head->ambientCache, vertexBytes ) )
		{
			idDrawVert* verts = ( idDrawVert* )Mem_Alloc16( vertexBytes, TAG_TEMP );
			triIndex_t* indexes = ( triIndex_t* )Mem_Alloc16( ALIGN( indexBytes, 16 ), TAG_TEMP );
			int v = 0;
			int n = 0;
			for( int j = first; j < last; j++ )
			{
				const srfTriangles_t* tri = model->Surface( j )->geometry;
				memcpy( verts + v, tri->verts, tri->numVerts * sizeof( idDrawVert ) );
				for( int k = 0; k < tri->numIndexes; k++ )
				{
					indexes[n + k] = ( triIndex_t )( tri->indexes[k] + v );
				}
				//puncho start - renderer join v0001.3w: the run's pad, degenerate triangles of its own last vertex
				const int padded = paddedRun( tri->numIndexes );
				for( int k = tri->numIndexes; k < padded; k++ )
				{
					indexes[n + k] = indexes[n + tri->numIndexes - 1];
				}
				//puncho end
				v += tri->numVerts;
				n += padded;		//puncho - renderer join v0001.3w
			}
			const vertCacheHandle_t indexBlock = vertexCache.AllocStaticIndex( indexes, indexBytes, commandList );
			const vertCacheHandle_t vertexBlock = vertexCache.AllocStaticVertex( verts, vertexBytes, commandList );
			Mem_Free16( indexes );
			Mem_Free16( verts );

			v = 0;
			n = 0;
			for( int j = first; j < last; j++ )
			{
				srfTriangles_t* tri = model->Surface( j )->geometry;
				tri->ambientCache = vertexBlock;
				//puncho - renderer join v0001.3w: the offset in the handle's 16-byte units ( n is a whole number of RUN_ALIGN ); the size
				// from the surface's first index to the block's end ( the block's size less its n indexes before ), so that the handles
				// of one block end alike ( RB_JoinTouching )
				tri->indexCache = indexBlock + ( ( vertCacheHandle_t )( n * sizeof( triIndex_t ) / STATIC_OFFSET_UNIT ) << VERTCACHE_OFFSET_SHIFT )
								  - ( ( vertCacheHandle_t )( n * sizeof( triIndex_t ) ) << VERTCACHE_SIZE_SHIFT );
				tri->staticBlockVertex = v;
				v += tri->numVerts;
				n += paddedRun( tri->numIndexes );		//puncho - renderer join v0001.3w
			}
			//puncho - static index (2R R3.3), carried into F7k's block loop: the list is executed whenever 32 MiB of static
			// uploads wait in it, behind each block ( one area model of an outdoor map holds far more than that )
			vertexCache.FlushStaticUploads( commandList );
		}
		first = last;
	}
}

#endif



// RB: Determines the closest point between a point and a triangle
idVec3 R_ClosestPointPointTriangle( const idVec3& point, const idVec3& vertex1, const idVec3& vertex2, const idVec3& vertex3 )
{
	idVec3 result;

	// Source: Real-Time Collision Detection by Christer Ericson
	// Reference: Page 136

	// check if P in vertex region outside A
	idVec3 ab = vertex2 - vertex1;
	idVec3 ac = vertex3 - vertex1;
	idVec3 ap = point - vertex1;

	float d1 = ( ab * ap );
	float d2 = ( ac * ap );
	if( d1 <= 0.0f && d2 <= 0.0f )
	{
		result = vertex1; //Barycentric coordinates (1,0,0)
		return result;
	}

	// Check if P in vertex region outside B
	idVec3 bp = point - vertex2;
	float d3 = ( ab * bp );
	float d4 = ( ac * bp );
	if( d3 >= 0.0f && d4 <= d3 )
	{
		result = vertex2; // barycentric coordinates (0,1,0)
		return result;
	}

	// Check if P in edge region of AB, if so return projection of P onto AB
	float vc = d1 * d4 - d3 * d2;
	if( vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f )
	{
		float v = d1 / ( d1 - d3 );
		result = vertex1 + v * ab; //Barycentric coordinates (1-v,v,0)
		return result;
	}

	// Check if P in vertex region outside C
	idVec3 cp = point - vertex3;
	float d5 = ( ab * cp );
	float d6 = ( ac * cp );
	if( d6 >= 0.0f && d5 <= d6 )
	{
		result = vertex3; //Barycentric coordinates (0,0,1)
		return result;
	}

	// Check if P in edge region of AC, if so return projection of P onto AC
	float vb = d5 * d2 - d1 * d6;
	if( vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f )
	{
		float w = d2 / ( d2 - d6 );
		result = vertex1 + w * ac; //Barycentric coordinates (1-w,0,w)
		return result;
	}

	// Check if P in edge region of BC, if so return projection of P onto BC
	float va = d3 * d6 - d5 * d4;
	if( va <= 0.0f && ( d4 - d3 ) >= 0.0f && ( d5 - d6 ) >= 0.0f )
	{
		float w = ( d4 - d3 ) / ( ( d4 - d3 ) + ( d5 - d6 ) );
		result = vertex2 + w * ( vertex3 - vertex2 ); //Barycentric coordinates (0,1-w,w)
		return result;
	}

	// P inside face region. Compute Q through its barycentric coordinates (u,v,w)
	float denom = 1.0f / ( va + vb + vc );
	float v2 = vb * denom;
	float w2 = vc * denom;
	result = vertex1 + ab * v2 + ac * w2; //= u*vertex1 + v*vertex2 + w*vertex3, u = va * denom = 1.0f - v - w

	return result;
}

idVec3 R_ClosestPointOnLineSegment( const idVec3& point, const idVec3& lineStart, const idVec3& lineEnd, float& t )
{
	idVec3 lineDirection = lineEnd - lineStart;
	float lineLengthSquared = lineDirection.LengthSqr();

	if( lineLengthSquared == 0.0f )
	{
		// the line segment is actually a point
		t = 0.0f;
		return lineStart;
	}

	// calculate the projection of the point onto the line
	t = ( ( point - lineStart ) * lineDirection ) / lineLengthSquared;

	// clamp t to the range [0, 1] to ensure the closest point is on the line segment
	t = idMath::ClampFloat( 0, 1, t );

	// calculate the closest point on the line segment
	return lineStart + t * lineDirection;
}

void R_CreateMaskedOcclusionCullingTris( srfTriangles_t* tri, bool forceRefresh )
{
	if( tri == NULL || tri->verts == NULL || tri->indexes == NULL || tri->numVerts <= 0 || tri->numIndexes <= 0 )
	{
		return;
	}

	if( forceRefresh )
	{
		if( tri->mocVerts != NULL && !tri->referencedVerts )
		{
			Mem_Free( tri->mocVerts );
			tri->mocVerts = NULL;
		}
		if( tri->mocIndexes != NULL && !tri->referencedIndexes )
		{
			Mem_Free( tri->mocIndexes );
			tri->mocIndexes = NULL;
		}
	}

	//assert( tri->mocVerts == NULL );
	if( tri->mocVerts == NULL )
	{
		R_AllocStaticTriSurfMocVerts( tri, tri->numVerts );

		for( int i = 0; i < tri->numVerts; i++ )
		{
			tri->mocVerts[i].ToVec3() = tri->verts[i].xyz;
			tri->mocVerts[i].w = 1.0f;
		}
	}

	if( tri->mocIndexes == NULL )
	{
		R_AllocStaticTriSurfMocIndexes( tri, tri->numIndexes );

		for( int i = 0; i < tri->numIndexes; i++ )
		{
			tri->mocIndexes[i] = tri->indexes[i];
		}
	}
}
// RB end
