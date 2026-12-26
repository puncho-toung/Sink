/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2014 Robert Beckebans
Copyright (C) 2016-2017 Dustin Land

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
#include "TraceSkinCache.h"

#if defined(USE_INTRINSICS_SSE)
static const __m128 vector_float_posInfinity		= { idMath::INFINITUM, idMath::INFINITUM, idMath::INFINITUM, idMath::INFINITUM };
static const __m128 vector_float_negInfinity		= { -idMath::INFINITUM, -idMath::INFINITUM, -idMath::INFINITUM, -idMath::INFINITUM };
#endif

static const char* MD5_SnapshotName = "_MD5_Snapshot_";

static const byte MD5B_VERSION_LEGACY_106 = 106;
static const unsigned int MD5B_MAGIC_106 = ( '5' << 24 ) | ( 'D' << 16 ) | ( 'M' << 8 ) | MD5B_VERSION_LEGACY_106;
static const byte MD5B_VERSION = 107;
static const unsigned int MD5B_MAGIC = ( '5' << 24 ) | ( 'D' << 16 ) | ( 'M' << 8 ) | MD5B_VERSION;

idCVar r_useGPUSkinning( "r_useGPUSkinning", "1", CVAR_INTEGER | CVAR_NOCHEAT, "animate normals and tangents instead of deriving" );

/***********************************************************************

	idMD5Mesh

***********************************************************************/

static int c_numVerts = 0;
static int c_numWeights = 0;
static int c_numWeightJoints = 0;

struct vertexWeight_t
{
	int							joint;
	idVec3						offset;
	float						jointWeight;
};

/*
====================
idMD5Mesh::idMD5Mesh
====================
*/
idMD5Mesh::idMD5Mesh()
{
	shader				= NULL;
	numVerts			= 0;
	numTris				= 0;
	meshJoints			= NULL;
	numMeshJoints		= 0;
	maxJointVertDist	= 0.0f;
	deformInfo			= NULL;
	surfaceNum			= 0;
}

/*
====================
idMD5Mesh::~idMD5Mesh
====================
*/
idMD5Mesh::~idMD5Mesh()
{
	if( meshJoints != NULL )
	{
		Mem_Free( meshJoints );
		meshJoints = NULL;
	}
	if( deformInfo != NULL )
	{
		R_FreeDeformInfo( deformInfo );
		deformInfo = NULL;
	}
}

/*
====================
idMD5Mesh::ParseMesh
====================
*/
void idMD5Mesh::ParseMesh( idLexer& parser, int numJoints, const idJointMat* joints )
{
	idToken		token;
	idToken		name;

	parser.ExpectTokenString( "{" );

	//
	// parse name
	//
	if( parser.CheckTokenString( "name" ) )
	{
		parser.ReadToken( &name );
	}

	//
	// parse shader
	//
	parser.ExpectTokenString( "shader" );

	parser.ReadToken( &token );
	idStr shaderName = token;

	shader = declManager->FindMaterial( shaderName );

	//
	// parse texture coordinates
	//
	parser.ExpectTokenString( "numverts" );
	int count = parser.ParseInt();
	if( count < 0 )
	{
		parser.Error( "Invalid size: %s", token.c_str() );
	}

	this->numVerts = count;

	idList<idVec2> texCoords;
	idList<int> firstWeightForVertex;
	idList<int> numWeightsForVertex;

	texCoords.SetNum( count );
	firstWeightForVertex.SetNum( count );
	numWeightsForVertex.SetNum( count );

	int numWeights = 0;
	int maxweight = 0;
	for( int i = 0; i < texCoords.Num(); i++ )
	{
		parser.ExpectTokenString( "vert" );
		parser.ParseInt();

		parser.Parse1DMatrix( 2, texCoords[ i ].ToFloatPtr() );

		firstWeightForVertex[ i ]	= parser.ParseInt();
		numWeightsForVertex[ i ]	= parser.ParseInt();

		if( numWeightsForVertex[ i ] <= 0 )
		{
			parser.Error( "Vertex without any joint weights." );
		}
		// a negative first weight would be read before the list, a negative count would write before weightIndex
		if( firstWeightForVertex[ i ] < 0 )
		{
			parser.Error( "Vertex %d: first weight %d below 0", i, firstWeightForVertex[ i ] );
		}

		numWeights += numWeightsForVertex[ i ];
		if( numWeightsForVertex[ i ] + firstWeightForVertex[ i ] > maxweight )
		{
			maxweight = numWeightsForVertex[ i ] + firstWeightForVertex[ i ];
		}
	}

	//
	// parse tris
	//
	parser.ExpectTokenString( "numtris" );
	count = parser.ParseInt();
	if( count < 0 )
	{
		parser.Error( "Invalid size: %d", count );
	}

	idList<int> tris;
	tris.SetNum( count * 3 );
	numTris = count;
	for( int i = 0; i < count; i++ )
	{
		parser.ExpectTokenString( "tri" );
		parser.ParseInt();

		tris[ i * 3 + 0 ] = parser.ParseInt();
		tris[ i * 3 + 1 ] = parser.ParseInt();
		tris[ i * 3 + 2 ] = parser.ParseInt();
	}

	//
	// parse weights
	//
	parser.ExpectTokenString( "numweights" );
	count = parser.ParseInt();
	if( count < 0 )
	{
		parser.Error( "Invalid size: %d", count );
	}

	if( maxweight > count )
	{
		// the weights past the list would be read below, and their joint numbers turned into offsets into the joints
		parser.Error( "Vertices reference out of range weights in model (%d of %d weights).", maxweight, count );
	}

	idList<vertexWeight_t> tempWeights;
	tempWeights.SetNum( count );
	if( numJoints > 256 )
	{
		parser.Error( "idMD5Mesh::ParseMesh: numJoints (%d) exceeds 256-joint byte limit", numJoints );
	}
	assert( numJoints <= 256 );		// so we can pack into bytes

	for( int i = 0; i < count; i++ )
	{
		parser.ExpectTokenString( "weight" );
		parser.ParseInt();

		int jointnum = parser.ParseInt();
		if( ( jointnum < 0 ) || ( jointnum >= numJoints ) )
		{
			parser.Error( "Joint Index out of range(%d): %d", numJoints, jointnum );
		}

		tempWeights[ i ].joint			= jointnum;
		tempWeights[ i ].jointWeight	= parser.ParseFloat();

		parser.Parse1DMatrix( 3, tempWeights[ i ].offset.ToFloatPtr() );
	}

	// create pre-scaled weights and an index for the vertex/joint lookup
	idVec4* scaledWeights = ( idVec4* ) Mem_Alloc16( numWeights * sizeof( scaledWeights[0] ), TAG_MD5_WEIGHT );
	int* weightIndex = ( int* ) Mem_Alloc16( numWeights * 2 * sizeof( weightIndex[0] ), TAG_MD5_INDEX );
	memset( weightIndex, 0, numWeights * 2 * sizeof( weightIndex[0] ) );

	count = 0;
	for( int i = 0; i < texCoords.Num(); i++ )
	{
		int num = firstWeightForVertex[i];
		for( int j = 0; j < numWeightsForVertex[i]; j++, num++, count++ )
		{
			scaledWeights[count].ToVec3() = tempWeights[num].offset * tempWeights[num].jointWeight;
			scaledWeights[count].w = tempWeights[num].jointWeight;
			weightIndex[count * 2 + 0] = tempWeights[num].joint * sizeof( idJointMat );
		}
		weightIndex[count * 2 - 1] = 1;
	}

	parser.ExpectTokenString( "}" );

	// update counters
	c_numVerts += texCoords.Num();
	c_numWeights += numWeights;
	c_numWeightJoints++;
	for( int i = 0; i < numWeights; i++ )
	{
		c_numWeightJoints += weightIndex[i * 2 + 1];
	}

	//
	// build a base pose that can be used for skinning
	//
	idDrawVert* basePose = ( idDrawVert* )Mem_ClearedAlloc( texCoords.Num() * sizeof( *basePose ), TAG_MD5_BASE );
	for( int j = 0, i = 0; i < texCoords.Num(); i++ )
	{
		idVec3 v = ( *( idJointMat* )( ( byte* )joints + weightIndex[j * 2 + 0] ) ) * scaledWeights[j];
		while( weightIndex[j * 2 + 1] == 0 )
		{
			j++;
			v += ( *( idJointMat* )( ( byte* )joints + weightIndex[j * 2 + 0] ) ) * scaledWeights[j];
		}
		j++;

		basePose[i].Clear();
		basePose[i].xyz = v;
		basePose[i].SetTexCoord( texCoords[i] );
	}

	// build the weights and bone indexes into the verts, so they will be duplicated
	// as necessary at mirror seems

	// M3: track dropped >4-weight counts per mesh (was unprinted function-local statics)
	int maxWeightsPerVert = 0;
	float maxResidualWeight = 0.0f;
	int numVertsOverFour = 0;

	const int MAX_VERTEX_WEIGHTS = 4;

	idList< bool > jointIsUsed;
	jointIsUsed.SetNum( numJoints );
	for( int i = 0; i < jointIsUsed.Num(); i++ )
	{
		jointIsUsed[i] = false;
	}

	numMeshJoints = 0;
	maxJointVertDist = 0.0f;

	//-----------------------------------------
	// new-style setup for fixed four weights and normal / tangent deformation
	//
	// Several important models have >25% residual weight in joints after the
	// first four, which is worrisome for using a fixed four joint deformation.
	//-----------------------------------------
	for( int i = 0; i < texCoords.Num(); i++ )
	{
		idDrawVert& dv = basePose[i];

		// some models do have >4 joint weights, so it is necessary to sort and renormalize

		// sort the weights and take the four largest
		// bounded insertion scan: no allocation, and O( numWeights * MAX_VERTEX_WEIGHTS ) instead
		// of the O( numWeights^2 ) bubble sort. The strict > keeps the scan stable, so equal
		// weights stay in file order just like the old bubble sort did.
		int topWeights[MAX_VERTEX_WEIGHTS] = { 0 };
		const int numWeights = numWeightsForVertex[ i ];
		int usedWeights = 0;
		float totalWeight = 0.0f;
		for( int j = 0; j < numWeights; j++ )
		{
			const int weightIdx = firstWeightForVertex[i] + j;
			const float w = tempWeights[weightIdx].jointWeight;
			totalWeight += w;

			int insertPos = usedWeights;
			while( insertPos > 0 && w > tempWeights[topWeights[insertPos - 1]].jointWeight )
			{
				insertPos--;
			}
			if( insertPos < MAX_VERTEX_WEIGHTS )
			{
				const int newCount = Min( usedWeights + 1, MAX_VERTEX_WEIGHTS );
				for( int k = newCount - 1; k > insertPos; k-- )
				{
					topWeights[k] = topWeights[k - 1];
				}
				topWeights[insertPos] = weightIdx;
				usedWeights = newCount;
			}
		}

		if( numWeights > maxWeightsPerVert )
		{
			maxWeightsPerVert = numWeights;
		}
		if( numWeights > MAX_VERTEX_WEIGHTS )
		{
			numVertsOverFour++;
		}

		assert( totalWeight > 0.999f && totalWeight < 1.001f );

		float usedWeight = 0.0f;
		for( int j = 0; j < usedWeights; j++ )
		{
			usedWeight += tempWeights[topWeights[j]].jointWeight;
		}
		if( usedWeight <= 0.0f )
		{
			usedWeight = 1.0f;
		}

		const float residualWeight = totalWeight - usedWeight;
		if( residualWeight > maxResidualWeight )
		{
			maxResidualWeight = residualWeight;
		}

		byte finalWeights[MAX_VERTEX_WEIGHTS] = { 0 };
		byte finalJointIndecies[MAX_VERTEX_WEIGHTS] = { 0 };
		for( int j = 0; j < usedWeights; j++ )
		{
			const vertexWeight_t& weight = tempWeights[topWeights[j]];
			const int jointIndex = weight.joint;
			const float fw = weight.jointWeight;
			assert( fw >= 0.0f && fw <= 1.0f );
			const float normalizedWeight = fw / usedWeight;
			finalWeights[j] = idMath::Ftob( normalizedWeight * 255.0f );
			finalJointIndecies[j] = ( byte )jointIndex;
		}

		// WP-F2: preserve retail v106 truncation-remainder assignment (highest float weight lane 0)
		// before canonical descending-weight / ascending-joint tie-break normalization so v107 == normalize(v106) bit-for-bit
		if( usedWeights > 0 )
		{
			const int wSum = finalWeights[0] + finalWeights[1] + finalWeights[2] + finalWeights[3];
			if( wSum < 255 )
			{
				finalWeights[0] = ( byte )( finalWeights[0] + ( 255 - wSum ) );
			}
		}
		R_NormalizeSkinWeights( finalJointIndecies, finalWeights, numJoints );

		dv.color[0] = finalJointIndecies[0];
		dv.color[1] = finalJointIndecies[1];
		dv.color[2] = finalJointIndecies[2];
		dv.color[3] = finalJointIndecies[3];

		dv.color2[0] = finalWeights[0];
		dv.color2[1] = finalWeights[1];
		dv.color2[2] = finalWeights[2];
		dv.color2[3] = finalWeights[3];

		for( int j = 0; j < 4; j++ )
		{
			if( dv.color2[j] == 0 )
			{
				assert( dv.color[j] == 0 );
				continue;
			}
			const int jointIdx = dv.color[j];
			if( !jointIsUsed[jointIdx] )
			{
				jointIsUsed[jointIdx] = true;
				numMeshJoints++;
			}
			const idJointMat& joint = joints[jointIdx];
			float dist = ( dv.xyz - joint.GetTranslation() ).Length();
			if( dist > maxJointVertDist )
			{
				maxJointVertDist = dist;
			}
		}
	}

	if( numVertsOverFour > 0 )
	{
		parser.Warning( "%d vertices have more than %d weights ( up to %d ): the %d largest are kept and renormalised, up to %.1f%% of a vertex's weight is dropped",
						numVertsOverFour, MAX_VERTEX_WEIGHTS, maxWeightsPerVert, MAX_VERTEX_WEIGHTS, maxResidualWeight * 100.0f );
	}

	meshJoints = ( byte* ) Mem_Alloc( Max( numMeshJoints, 1 ) * sizeof( meshJoints[0] ), TAG_MODEL );
	numMeshJoints = 0;
	for( int i = 0; i < numJoints; i++ )
	{
		if( jointIsUsed[i] )
		{
			meshJoints[numMeshJoints++] = i;
		}
	}

	// build the deformInfo and collect a final base pose with the mirror
	// seam verts properly including the bone weights
	deformInfo = R_BuildDeformInfo( texCoords.Num(), basePose, tris.Num(), tris.Ptr(),
									shader->UseUnsmoothedTangents() );

	for( int i = 0; i < deformInfo->numOutputVerts; i++ )
	{
		for( int j = 0; j < 4; j++ )
		{
			if( deformInfo->verts[i].color[j] >= numJoints )
			{
				idLib::FatalError( "Bad joint index" );
			}
		}
	}

	Mem_Free( basePose );
}

/*
============
TransformVertsAndTangents
============
*/
void TransformVertsAndTangents( idDrawVert* targetVerts, const int numVerts, const idDrawVert* baseVerts, const idJointMat* joints )
{
	for( int i = 0; i < numVerts; i++ )
	{
		const idDrawVert& base = baseVerts[i];

		const idJointMat& j0 = joints[base.color[0]];
		const idJointMat& j1 = joints[base.color[1]];
		const idJointMat& j2 = joints[base.color[2]];
		const idJointMat& j3 = joints[base.color[3]];

		const float w0 = base.color2[0] * ( 1.0f / 255.0f );
		const float w1 = base.color2[1] * ( 1.0f / 255.0f );
		const float w2 = base.color2[2] * ( 1.0f / 255.0f );
		const float w3 = base.color2[3] * ( 1.0f / 255.0f );

		idJointMat accum;
		idJointMat::Mul( accum, j0, w0 );
		idJointMat::Mad( accum, j1, w1 );
		idJointMat::Mad( accum, j2, w2 );
		idJointMat::Mad( accum, j3, w3 );

		targetVerts[i].xyz = accum * idVec4( base.xyz.x, base.xyz.y, base.xyz.z, 1.0f );
		targetVerts[i].SetNormal( accum * base.GetNormal() );
		targetVerts[i].SetTangent( accum * base.GetTangent() );
		targetVerts[i].tangent[3] = base.tangent[3];
	}
}

/*
====================
idMD5Mesh::UpdateSurface
====================
*/
void idMD5Mesh::UpdateSurface( const struct renderEntity_s* ent, const idJointMat* entJoints,
							   const idJointMat* entJointsInverted, modelSurface_t* surf )
{

	tr.pc.c_deformedSurfaces++;
	tr.pc.c_deformedVerts += deformInfo->numOutputVerts;
	tr.pc.c_deformedIndexes += deformInfo->numIndexes;

	surf->shader = shader;

	if( surf->geometry != NULL )
	{
		// if the number of verts and indexes are the same we can re-use the triangle surface
		if( surf->geometry->numVerts == deformInfo->numOutputVerts && surf->geometry->numIndexes == deformInfo->numIndexes )
		{
			R_FreeStaticTriSurfVertexCaches( surf->geometry );
		}
		else
		{
			R_FreeStaticTriSurf( surf->geometry );
			surf->geometry = R_AllocStaticTriSurf();
		}
	}
	else
	{
		surf->geometry = R_AllocStaticTriSurf();
	}

	srfTriangles_t* tri = surf->geometry;

	// note that some of the data is referenced, and should not be freed
	tri->referencedIndexes = true;
	tri->numIndexes = deformInfo->numIndexes;
	tri->indexes = deformInfo->indexes;
	tri->silIndexes = deformInfo->silIndexes;
	tri->numMirroredVerts = deformInfo->numMirroredVerts;
	tri->mirroredVerts = deformInfo->mirroredVerts;
	tri->numDupVerts = deformInfo->numDupVerts;
	tri->dupVerts = deformInfo->dupVerts;

	tri->indexCache = deformInfo->staticIndexCache;

	tri->numVerts = deformInfo->numOutputVerts;

	// RB: added check wether GPU skinning is available at all
	if( r_useGPUSkinning.GetBool() )
	{
		if( tri->verts != NULL && tri->verts != deformInfo->verts )
		{
			R_FreeStaticTriSurfVerts( tri );
		}
		tri->verts = deformInfo->verts;
		tri->ambientCache = deformInfo->staticAmbientCache;
		tri->referencedVerts = true;
	}
	else
	{
		if( tri->verts == NULL || tri->verts == deformInfo->verts )
		{
			tri->verts = NULL;
			R_AllocStaticTriSurfVerts( tri, deformInfo->numOutputVerts );
			assert( tri->verts != NULL );	// quiet analyze warning
			memcpy( tri->verts, deformInfo->verts, deformInfo->numOutputVerts * sizeof( deformInfo->verts[0] ) );	// copy over the texture coordinates
		}
		TransformVertsAndTangents( tri->verts, deformInfo->numOutputVerts, deformInfo->verts, entJointsInverted );
		tri->referencedVerts = false;
	}
	tri->tangentsCalculated = true;
	tri->pprPlanarityCache = 0;

	CalculateBounds( entJoints, tri->bounds );
}

/*
====================
idMD5Mesh::CalculateBounds
====================
*/
void idMD5Mesh::CalculateBounds( const idJointMat* entJoints, idBounds& bounds ) const
{
#if defined(USE_INTRINSICS_SSE)

	__m128 minX = vector_float_posInfinity;
	__m128 minY = vector_float_posInfinity;
	__m128 minZ = vector_float_posInfinity;
	__m128 maxX = vector_float_negInfinity;
	__m128 maxY = vector_float_negInfinity;
	__m128 maxZ = vector_float_negInfinity;
	for( int i = 0; i < numMeshJoints; i++ )
	{
		const idJointMat& joint = entJoints[meshJoints[i]];
		__m128 x = _mm_load_ps( joint.ToFloatPtr() + 0 * 4 );
		__m128 y = _mm_load_ps( joint.ToFloatPtr() + 1 * 4 );
		__m128 z = _mm_load_ps( joint.ToFloatPtr() + 2 * 4 );
		minX = _mm_min_ps( minX, x );
		minY = _mm_min_ps( minY, y );
		minZ = _mm_min_ps( minZ, z );
		maxX = _mm_max_ps( maxX, x );
		maxY = _mm_max_ps( maxY, y );
		maxZ = _mm_max_ps( maxZ, z );
	}
	__m128 expand = _mm_splat_ps( _mm_load_ss( & maxJointVertDist ), 0 );
	minX = _mm_sub_ps( minX, expand );
	minY = _mm_sub_ps( minY, expand );
	minZ = _mm_sub_ps( minZ, expand );
	maxX = _mm_add_ps( maxX, expand );
	maxY = _mm_add_ps( maxY, expand );
	maxZ = _mm_add_ps( maxZ, expand );
	_mm_store_ss( bounds.ToFloatPtr() + 0, _mm_splat_ps( minX, 3 ) );
	_mm_store_ss( bounds.ToFloatPtr() + 1, _mm_splat_ps( minY, 3 ) );
	_mm_store_ss( bounds.ToFloatPtr() + 2, _mm_splat_ps( minZ, 3 ) );
	_mm_store_ss( bounds.ToFloatPtr() + 3, _mm_splat_ps( maxX, 3 ) );
	_mm_store_ss( bounds.ToFloatPtr() + 4, _mm_splat_ps( maxY, 3 ) );
	_mm_store_ss( bounds.ToFloatPtr() + 5, _mm_splat_ps( maxZ, 3 ) );

#else

	bounds.Clear();
	for( int i = 0; i < numMeshJoints; i++ )
	{
		const idJointMat& joint = entJoints[meshJoints[i]];
		bounds.AddPoint( joint.GetTranslation() );
	}
	bounds.ExpandSelf( maxJointVertDist );

#endif
}

/*
====================
idMD5Mesh::NearestJoint
====================
*/
int idMD5Mesh::NearestJoint( int a, int b, int c ) const
{
	// duplicated vertices might not have weights
	int vertNum;
	if( a >= 0 && a < numVerts )
	{
		vertNum = a;
	}
	else if( b >= 0 && b < numVerts )
	{
		vertNum = b;
	}
	else if( c >= 0 && c < numVerts )
	{
		vertNum = c;
	}
	else
	{
		// all vertices are duplicates which shouldn't happen
		return 0;
	}

	const idDrawVert& v = deformInfo->verts[vertNum];

	int bestWeight = 0;
	int bestJoint = 0;
	for( int i = 0; i < 4; i++ )
	{
		if( v.color2[i] > bestWeight )
		{
			bestWeight = v.color2[i];
			bestJoint = v.color[i];
		}
	}

	return bestJoint;
}

/***********************************************************************

	idRenderModelMD5

***********************************************************************/

/*
====================
idRenderModelMD5::idRenderModelMD5
====================
*/
idRenderModelMD5::idRenderModelMD5()
	: binaryDeformPool( NULL )
	, binaryDeformPoolCount( 0 )
	, binaryDeformPoolBytes( 0 )
	, binaryJointsPool( NULL )
	, binaryJointsPoolCount( 0 )
	, binaryMeshesPool( NULL )
	, binaryMeshesPoolCount( 0 )
	, binarySkinBoundsPool( NULL )
	, binarySkinBoundsPoolCount( 0 )
{
}

/*
====================
idRenderModelMD5::~idRenderModelMD5
====================
*/
idRenderModelMD5::~idRenderModelMD5()
{
	R_TraceSkinCache_PurgeModel( this );
	// Clear MD5-specific allocations and slab/deform pool before ~idRenderModelStatic() runs PurgeModel().
	ClearMD5Data();
}

void idRenderModelMD5::ClearMD5Data()
{
	sharesRigWithBase = false;

	const uintptr_t slabBegin = reinterpret_cast<uintptr_t>( binarySlab.Data() );
	const uintptr_t slabEnd = slabBegin + binarySlab.Size();

	for( int i = 0; i < meshes.Num(); i++ )
	{
		idMD5Mesh& mesh = meshes[i];
		if( IsBinaryPooledDeform( mesh.deformInfo ) )
		{
			mesh.deformInfo->staticIndexCache = 0;
			mesh.deformInfo->staticAmbientCache = 0;
			mesh.deformInfo = NULL;
		}
		if( mesh.meshJoints != NULL )
		{
			const uintptr_t p = reinterpret_cast<uintptr_t>( mesh.meshJoints );
			if( p >= slabBegin && p < slabEnd )
			{
				mesh.meshJoints = NULL;
			}
		}
	}

	joints.Clear();
	defaultPose.Clear();
	invertedDefaultPose.Clear();
	meshes.Clear();
	surfaceSkinBounds.Clear();

	if( binaryMeshesPool != NULL )
	{
		for( int i = 0; i < binaryMeshesPoolCount; i++ )
		{
			binaryMeshesPool[i].~idMD5Mesh();
		}
		binaryMeshesPool = NULL;
		binaryMeshesPoolCount = 0;
	}
	if( binarySkinBoundsPool != NULL )
	{
		for( int i = 0; i < binarySkinBoundsPoolCount; i++ )
		{
			binarySkinBoundsPool[i].~surfaceSkinBounds_t();
		}
		binarySkinBoundsPool = NULL;
		binarySkinBoundsPoolCount = 0;
	}
	if( binaryJointsPool != NULL )
	{
		for( int i = 0; i < binaryJointsPoolCount; i++ )
		{
			binaryJointsPool[i].~idMD5Joint();
		}
		binaryJointsPool = NULL;
		binaryJointsPoolCount = 0;
	}

	if( binaryDeformPool != NULL )
	{
		Mem_Free( binaryDeformPool );
		binaryDeformPool = NULL;
		binaryDeformPoolCount = 0;
		binaryDeformPoolBytes = 0;
	}

	binarySlab.Reset();
}

/*
====================
idRenderModelMD5::BuildSurfaceSkinBounds
====================
*/
void idRenderModelMD5::BuildSurfaceSkinBounds()
{
	surfaceSkinBounds.SetGranularity( 1 );
	surfaceSkinBounds.SetNum( meshes.Num() );
	for( int i = 0; i < meshes.Num(); i++ )
	{
		const deformInfo_t* deform = meshes[i].deformInfo;
		if( deform != NULL && deform->verts != NULL && deform->numOutputVerts > 0 && joints.Num() > 0 && invertedDefaultPose.Num() >= joints.Num() )
		{
			R_BuildSurfaceSkinBounds( deform->verts, deform->numOutputVerts, invertedDefaultPose.Ptr(), joints.Num(), surfaceSkinBounds[i] );
		}
		else
		{
			surfaceSkinBounds[i].Clear();
		}
	}
}

/*
====================
idRenderModelMD5::ParseJoint
====================
*/
void idRenderModelMD5::ParseJoint( idLexer& parser, idMD5Joint* joint, idJointQuat* defaultPose )
{
	//
	// parse name
	//
	idToken	token;
	parser.ReadToken( &token );
	joint->name = token;

	//
	// parse parent
	//
	int num = parser.ParseInt();
	if( num < 0 )
	{
		joint->parent = NULL;
	}
	else
	{
		if( num >= joints.Num() - 1 )
		{
			parser.Error( "Invalid parent for joint '%s'", joint->name.c_str() );
		}
		joint->parent = &joints[ num ];
	}

	//
	// parse default pose
	//
	parser.Parse1DMatrix( 3, defaultPose->t.ToFloatPtr() );
	parser.Parse1DMatrix( 3, defaultPose->q.ToFloatPtr() );
	defaultPose->q.w = defaultPose->q.CalcW();
	defaultPose->w = 0.0f;
}

/*
====================
idRenderModelMD5::InitFromFile
====================
*/
void idRenderModelMD5::InitFromFile( const char* fileName, const idImportOptions* options )
{
	name = fileName;
	LoadModel();
}

static ID_INLINE uint32_t Md5PadAlignElems( uint32_t count, uint32_t alignElems ) noexcept
{
	if( count == 0u || alignElems <= 1u )
	{
		return count;
	}
	return ( count + alignElems - 1u ) & ~( alignElems - 1u );
}

static ID_INLINE bool Md5VertWeightsAreCanonical( const idDrawVert& dv, int numJoints ) noexcept
{
	const int wsum = ( int )dv.color2[0] + ( int )dv.color2[1] + ( int )dv.color2[2] + ( int )dv.color2[3];
	if( wsum != 255 )
	{
		return false;
	}
	for( int k = 0; k < 4; ++k )
	{
		if( dv.color2[k] == 0 )
		{
			if( dv.color[k] != 0 )
			{
				return false;
			}
		}
		else if( ( int )dv.color[k] >= numJoints )
		{
			return false;
		}
	}
	for( int k = 0; k < 3; ++k )
	{
		if( dv.color2[k] < dv.color2[k + 1] )
		{
			return false;
		}
		if( dv.color2[k] == dv.color2[k + 1] && dv.color2[k] > 0 && dv.color[k] >= dv.color[k + 1] )
		{
			return false;
		}
	}
	return true;
}

static bool Md5AlignCursor( size_t& cursor, size_t bytes, size_t align, size_t& outOff ) noexcept
{
	const size_t a = ( align > 1u ) ? align : 1u;
	if( cursor > SIZE_MAX - ( a - 1u ) )
	{
		return false;
	}
	const size_t aligned = ( cursor + a - 1u ) & ~( a - 1u );
	if( bytes > SIZE_MAX - aligned )
	{
		return false;
	}
	outOff = aligned;
	cursor = aligned + bytes;
	return true;
}

/*
========================
idRenderModelMD5::LoadUbcBmd5Model
========================
*/
bool idRenderModelMD5::LoadUbcBmd5Model( idFile* file, const ID_TIME_T sourceTimeStamp )
{
	if( file == NULL )
	{
		return false;
	}

	idBinContainerReader reader;
	if( !reader.OpenFromFile( file, UBC_MODEL_ASSET_BMD5, UBC_BMD5_FORMAT_VERSION, UBC_BMD5_FORMAT_VERSION ) )
	{
		common->Warning( "binary model %s: UBC1 BMD5 open failed (%s): the cache is not used", file->GetName(), reader.GetLastError() );
		return false;
	}

	static const char* const kKnownSections[] =
	{
		"META", "STRS", "JNTS", "DPOS", "IPOS", "MESH", "MJNT", "VERT", "INDX", "SILX", "MIRV", "DUPV", "SBND"
	};
	if( !reader.ValidateRequiredSections( kKnownSections, ( int )( sizeof( kKnownSections ) / sizeof( kKnownSections[0] ) ) ) )
	{
		common->Warning( "binary model %s: %s: the cache is not used", file->GetName(), reader.GetLastError() );
		return false;
	}

	const ubcHeader_t& hdr = reader.GetHeader();

	idBinSpanReader metaSpan;
	ubcBmd5Meta_t meta;
	if( !reader.GetSectionSpan( "META", metaSpan ) ||
		metaSpan.Size() != sizeof( meta ) ||
		!metaSpan.ReadPOD( meta ) )
	{
		common->Warning( "binary model %s: missing or invalid META section: the cache is not used", file->GetName() );
		return false;
	}
	if( !R_AllFiniteFloats( meta.bounds, 6 ) ||
		meta.numJoints > 256u ||
		meta.numMeshes > ( 1u << 12 ) ||
		( meta.modelFlags & ~UBC_MODEL_KNOWN_FLAGS ) != 0u ||
		meta.reserved[0] != 0u || meta.reserved[1] != 0u )
	{
		common->Warning( "binary model %s: invalid BMD5 META fields: the cache is not used", file->GetName() );
		return false;
	}
	if( meta.numJoints == 0u && meta.numMeshes > 0u )
	{
		common->Warning( "binary model %s: BMD5 has meshes with 0 joints: the cache is not used", file->GetName() );
		return false;
	}

	const int strsIdx = reader.FindSection( "STRS" );
	const int meshIdx = reader.FindSection( "MESH" );
	const int mjntIdx = reader.FindSection( "MJNT" );
	const int vertIdx = reader.FindSection( "VERT" );
	const int indxIdx = reader.FindSection( "INDX" );
	if( strsIdx < 0 || meshIdx < 0 || mjntIdx < 0 || vertIdx < 0 || indxIdx < 0 )
	{
		common->Warning( "binary model %s: missing required BMD5 sections: the cache is not used", file->GetName() );
		return false;
	}

	uint64_t strsSize = 0, meshSize = 0, mjntSize = 0, vertSize = 0, indxSize = 0;
	const byte* strsPtr = reader.GetSectionPtr( strsIdx, &strsSize );
	const byte* meshPtr = reader.GetSectionPtr( meshIdx, &meshSize );
	const byte* mjntPtr = reader.GetSectionPtr( mjntIdx, &mjntSize );
	const byte* vertPtr = reader.GetSectionPtr( vertIdx, &vertSize );
	const byte* indxPtr = reader.GetSectionPtr( indxIdx, &indxSize );

	if( strsPtr == NULL || strsSize == 0ULL || strsPtr[0] != 0u ||
		!R_ValidateUbcStringOffset( strsPtr, strsSize, meta.nameStrOff, 1024u ) )
	{
		common->Warning( "binary model %s: invalid BMD5 STRS pool: the cache is not used", file->GetName() );
		return false;
	}

	const char* metaNameCheck = reinterpret_cast<const char*>( strsPtr + meta.nameStrOff );
	const char* srcNameCheck = ( !name.IsEmpty() && name.Icmp( "<undefined>" ) != 0 ) ? name.c_str() : metaNameCheck;
	const bool preferPacked = R_CheckLegacyModelFallbackAllowed( srcNameCheck, file->GetName(), sourceTimeStamp );
	if( !fileSystem->InProductionMode() &&
		sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP && sourceTimeStamp != 0 &&
		hdr.sourceTimestamp != ( int64_t )sourceTimeStamp &&
		!preferPacked )
	{
		return false;
	}

	ubcRiggedSkeletonView_t skelView;
	idStr skelErr;
	if( !R_ValidateRiggedSkeletonUBC( reader, strsPtr, strsSize, meta.numJoints, meta.numMeshes, skelView, &skelErr ) )
	{
		common->Warning( "binary model %s: %s: the cache is not used", file->GetName(), skelErr.c_str() );
		return false;
	}

	const ubcSectionEntry_t& meshSec = reader.GetSection( meshIdx );
	const ubcSectionEntry_t& mjntSec = reader.GetSection( mjntIdx );
	const ubcSectionEntry_t& vertSec = reader.GetSection( vertIdx );
	const ubcSectionEntry_t& indxSec = reader.GetSection( indxIdx );

	if( meshSec.elemCount != meta.numMeshes ||
		meshSize != ( uint64_t )meta.numMeshes * sizeof( ubcMd5MeshDesc_t ) ||
		( meta.numMeshes > 0u && ( reinterpret_cast<uintptr_t>( meshPtr ) % alignof( ubcMd5MeshDesc_t ) ) != 0u ) ||
		mjntSize != ( uint64_t )mjntSec.elemCount ||
		vertSize != ( uint64_t )vertSec.elemCount * sizeof( idDrawVert ) ||
		( vertSec.elemCount > 0u && ( reinterpret_cast<uintptr_t>( vertPtr ) % 16u ) != 0u ) ||
		indxSize != ( uint64_t )indxSec.elemCount * sizeof( triIndex_t ) ||
		( indxSec.elemCount > 0u && ( reinterpret_cast<uintptr_t>( indxPtr ) % 16u ) != 0u ) )
	{
		common->Warning( "binary model %s: BMD5 MESH/MJNT/VERT/INDX size or align mismatch: the cache is not used", file->GetName() );
		return false;
	}

	const int silxIdx = reader.FindSection( "SILX" );
	const int mirvIdx = reader.FindSection( "MIRV" );
	const int dupvIdx = reader.FindSection( "DUPV" );

	uint64_t silxOff = 0, mirvOff = 0, dupvOff = 0;
	uint32_t totalSilx = 0, totalMirv = 0, totalDupPairs = 0;
	const triIndex_t* diskSilx = NULL;
	const int32_t* diskMirv = NULL;
	const int32_t* diskDupv = NULL;

	if( silxIdx >= 0 )
	{
		uint64_t sz = 0;
		const byte* p = reader.GetSectionPtr( silxIdx, &sz );
		const ubcSectionEntry_t& sec = reader.GetSection( silxIdx );
		if( sz != ( uint64_t )sec.elemCount * sizeof( triIndex_t ) ||
			( sec.elemCount > 0u && ( reinterpret_cast<uintptr_t>( p ) % 16u ) != 0u ) )
		{
			common->Warning( "binary model %s: BMD5 SILX size/align mismatch: the cache is not used", file->GetName() );
			return false;
		}
		silxOff = sec.offset;
		totalSilx = sec.elemCount;
		diskSilx = ( sec.elemCount > 0u ) ? reinterpret_cast<const triIndex_t*>( p ) : NULL;
	}
	if( mirvIdx >= 0 )
	{
		uint64_t sz = 0;
		const byte* p = reader.GetSectionPtr( mirvIdx, &sz );
		const ubcSectionEntry_t& sec = reader.GetSection( mirvIdx );
		if( sz != ( uint64_t )sec.elemCount * sizeof( int32_t ) ||
			( sec.elemCount > 0u && ( reinterpret_cast<uintptr_t>( p ) % alignof( int32_t ) ) != 0u ) )
		{
			common->Warning( "binary model %s: BMD5 MIRV size/align mismatch: the cache is not used", file->GetName() );
			return false;
		}
		mirvOff = sec.offset;
		totalMirv = sec.elemCount;
		diskMirv = ( sec.elemCount > 0u ) ? reinterpret_cast<const int32_t*>( p ) : NULL;
	}
	if( dupvIdx >= 0 )
	{
		uint64_t sz = 0;
		const byte* p = reader.GetSectionPtr( dupvIdx, &sz );
		const ubcSectionEntry_t& sec = reader.GetSection( dupvIdx );
		if( ( sec.elemCount % 2u ) != 0u ||
			sz != ( uint64_t )sec.elemCount * sizeof( int32_t ) ||
			( sec.elemCount > 0u && ( reinterpret_cast<uintptr_t>( p ) % alignof( int32_t ) ) != 0u ) )
		{
			common->Warning( "binary model %s: BMD5 DUPV size/align mismatch: the cache is not used", file->GetName() );
			return false;
		}
		dupvOff = sec.offset;
		totalDupPairs = sec.elemCount / 2u;
		diskDupv = ( sec.elemCount > 0u ) ? reinterpret_cast<const int32_t*>( p ) : NULL;
	}

	const ubcMd5MeshDesc_t* diskMeshes = ( meta.numMeshes > 0u )
		? reinterpret_cast<const ubcMd5MeshDesc_t*>( meshPtr )
		: NULL;
	const idDrawVert* diskVerts = ( vertSec.elemCount > 0u )
		? reinterpret_cast<const idDrawVert*>( vertPtr )
		: NULL;
	const triIndex_t* diskIndx = ( indxSec.elemCount > 0u )
		? reinterpret_cast<const triIndex_t*>( indxPtr )
		: NULL;

	uint32_t runMjnt = 0u, runVert = 0u, runIdx = 0u, runSil = 0u, runMir = 0u, runDup = 0u;
	bool anyWeightViolation = false;

	for( uint32_t i = 0u; i < meta.numMeshes; ++i )
	{
		const ubcMd5MeshDesc_t& d = diskMeshes[i];
		if( !R_ValidateUbcStringOffset( strsPtr, strsSize, d.shaderStrOff, 1024u ) ||
			( d.meshFlags & ~UBC_MD5_MESH_KNOWN_FLAGS ) != 0u ||
			!std::isfinite( d.maxJointVertDist ) ||
			d.numVerts > 65536u || d.numTris > ( 1u << 24 ) ||
			d.numSourceVerts != d.numVerts ||
			d.numMirroredVerts > 65536u ||
			d.numOutputVerts != d.numSourceVerts + d.numMirroredVerts ||
			d.numOutputVerts > 65536u ||
			d.numIndexes != d.numTris * 3u ||
			d.numDupVerts > d.numOutputVerts ||
			d.numMeshJoints > meta.numJoints )
		{
			common->Warning( "binary model %s: BMD5 mesh[%u] invalid counts/flags: the cache is not used", file->GetName(), ( unsigned int )i );
			return false;
		}

		if( d.firstMeshJoint != runMjnt || d.numMeshJoints > mjntSec.elemCount - runMjnt )
		{
			common->Warning( "binary model %s: BMD5 mesh[%u] MJNT slice out of range: the cache is not used", file->GetName(), ( unsigned int )i );
			return false;
		}
		for( uint32_t j = 0u; j < d.numMeshJoints; ++j )
		{
			if( mjntPtr[ d.firstMeshJoint + j ] >= meta.numJoints )
			{
				common->Warning( "binary model %s: BMD5 mesh[%u] meshJoint OOB: the cache is not used", file->GetName(), ( unsigned int )i );
				return false;
			}
		}
		runMjnt += d.numMeshJoints;

		if( d.firstVert != runVert || d.numOutputVerts > vertSec.elemCount - runVert )
		{
			common->Warning( "binary model %s: BMD5 mesh[%u] VERT slice out of range: the cache is not used", file->GetName(), ( unsigned int )i );
			return false;
		}
		for( uint32_t v = 0u; v < d.numOutputVerts; ++v )
		{
			const idDrawVert& dv = diskVerts[ d.firstVert + v ];
			int wsum = 0;
			for( int k = 0; k < 4; ++k )
			{
				wsum += dv.color2[k];
				if( dv.color2[k] > 0 && ( uint32_t )dv.color[k] >= meta.numJoints )
				{
					common->Warning( "binary model %s: BMD5 mesh[%u] vertex joint index OOB: the cache is not used", file->GetName(), ( unsigned int )i );
					return false;
				}
			}
			if( wsum == 0 )
			{
				common->Warning( "binary model %s: BMD5 mesh[%u] vertex has zero total weight: the cache is not used", file->GetName(), ( unsigned int )i );
				return false;
			}
			if( !Md5VertWeightsAreCanonical( dv, ( int )meta.numJoints ) )
			{
				anyWeightViolation = true;
			}
		}
		runVert += d.numOutputVerts;

		const uint32_t paddedIdx = Md5PadAlignElems( d.numIndexes, UBC_MODEL_TRI_IDX_ALIGN_ELEMS );
		if( ( d.firstIndex % UBC_MODEL_TRI_IDX_ALIGN_ELEMS ) != 0u ||
			d.firstIndex != runIdx || paddedIdx > indxSec.elemCount - runIdx )
		{
			common->Warning( "binary model %s: BMD5 mesh[%u] INDX slice invalid: the cache is not used", file->GetName(), ( unsigned int )i );
			return false;
		}
		for( uint32_t k = 0u; k < d.numIndexes; ++k )
		{
			if( ( uint32_t )diskIndx[ d.firstIndex + k ] >= d.numOutputVerts )
			{
				common->Warning( "binary model %s: BMD5 mesh[%u] index OOB: the cache is not used", file->GetName(), ( unsigned int )i );
				return false;
			}
		}
		for( uint32_t k = d.numIndexes; k < paddedIdx; ++k )
		{
			if( diskIndx[ d.firstIndex + k ] != 0u )
			{
				common->Warning( "binary model %s: BMD5 mesh[%u] INDX non-zero alignment pad: the cache is not used", file->GetName(), ( unsigned int )i );
				return false;
			}
		}
		runIdx += paddedIdx;

		const bool hasSil = ( d.meshFlags & UBC_MD5_MESH_FLAG_HAS_SIL_INDEXES ) != 0u;
		if( hasSil && d.numIndexes > 0u )
		{
			if( silxIdx < 0 || ( d.firstSilIndex % UBC_MODEL_TRI_IDX_ALIGN_ELEMS ) != 0u ||
				d.firstSilIndex != runSil || paddedIdx > totalSilx - runSil )
			{
				common->Warning( "binary model %s: BMD5 mesh[%u] SILX slice invalid: the cache is not used", file->GetName(), ( unsigned int )i );
				return false;
			}
			for( uint32_t k = 0u; k < d.numIndexes; ++k )
			{
				if( ( uint32_t )diskSilx[ d.firstSilIndex + k ] >= d.numOutputVerts )
				{
					common->Warning( "binary model %s: BMD5 mesh[%u] silIndex OOB: the cache is not used", file->GetName(), ( unsigned int )i );
					return false;
				}
			}
			for( uint32_t k = d.numIndexes; k < paddedIdx; ++k )
			{
				if( diskSilx[ d.firstSilIndex + k ] != 0u )
				{
					common->Warning( "binary model %s: BMD5 mesh[%u] SILX non-zero alignment pad: the cache is not used", file->GetName(), ( unsigned int )i );
					return false;
				}
			}
			runSil += paddedIdx;
		}
		else if( d.firstSilIndex != runSil )
		{
			common->Warning( "binary model %s: BMD5 mesh[%u] firstSilIndex cursor mismatch: the cache is not used", file->GetName(), ( unsigned int )i );
			return false;
		}

		if( d.numMirroredVerts > 0u )
		{
			if( mirvIdx < 0 || d.firstMirroredVert != runMir || d.numMirroredVerts > totalMirv - runMir )
			{
				common->Warning( "binary model %s: BMD5 mesh[%u] MIRV slice invalid: the cache is not used", file->GetName(), ( unsigned int )i );
				return false;
			}
			for( uint32_t k = 0u; k < d.numMirroredVerts; ++k )
			{
				const int32_t mv = diskMirv[ d.firstMirroredVert + k ];
				if( mv < 0 || ( uint32_t )mv >= d.numSourceVerts )
				{
					common->Warning( "binary model %s: BMD5 mesh[%u] mirroredVert OOB: the cache is not used", file->GetName(), ( unsigned int )i );
					return false;
				}
			}
			runMir += d.numMirroredVerts;
		}
		else if( d.firstMirroredVert != runMir )
		{
			common->Warning( "binary model %s: BMD5 mesh[%u] firstMirroredVert cursor mismatch: the cache is not used", file->GetName(), ( unsigned int )i );
			return false;
		}

		if( d.numDupVerts > 0u )
		{
			if( dupvIdx < 0 || d.firstDupVert != runDup || d.numDupVerts > totalDupPairs - runDup )
			{
				common->Warning( "binary model %s: BMD5 mesh[%u] DUPV slice invalid: the cache is not used", file->GetName(), ( unsigned int )i );
				return false;
			}
			for( uint32_t k = 0u; k < d.numDupVerts * 2u; ++k )
			{
				const int32_t dv = diskDupv[ ( size_t )d.firstDupVert * 2u + k ];
				if( dv < 0 || ( uint32_t )dv >= d.numOutputVerts )
				{
					common->Warning( "binary model %s: BMD5 mesh[%u] dupVert OOB: the cache is not used", file->GetName(), ( unsigned int )i );
					return false;
				}
			}
			runDup += d.numDupVerts;
		}
		else if( d.firstDupVert != runDup )
		{
			common->Warning( "binary model %s: BMD5 mesh[%u] firstDupVert cursor mismatch: the cache is not used", file->GetName(), ( unsigned int )i );
			return false;
		}
	}

	if( runMjnt != mjntSec.elemCount || runVert != vertSec.elemCount || runIdx != indxSec.elemCount ||
		runSil != totalSilx || runMir != totalMirv || runDup != totalDupPairs )
	{
		common->Warning( "binary model %s: BMD5 bulk sections have unreferenced trailing elements: the cache is not used", file->GetName() );
		return false;
	}

	if( anyWeightViolation && !preferPacked )
	{
		common->Warning( "binary model %s: BMD5 v108 vertex weights violated canonical invariants: the cache is not used", file->GetName() );
		return false;
	}

	// Capture section file offsets before DetachSlab invalidates reader
	const uint64_t strsOff = reader.GetSection( strsIdx ).offset;
	const uint64_t meshOff = meshSec.offset;
	const uint64_t mjntOff = mjntSec.offset;
	const uint64_t vertOff = vertSec.offset;
	const uint64_t indxOff = indxSec.offset;
	const uint32_t totalMjnt = mjntSec.elemCount;
	const uint32_t totalVerts = vertSec.elemCount;
	const uint32_t totalIndx = indxSec.elemCount;

	// Compute ONE single TAG_MODEL pool holding:
	//   [ deformInfo_t[numMeshes] | idMD5Joint[numJoints] | idMD5Mesh[numMeshes] | surfaceSkinBounds_t[numMeshes] ]
	size_t poolCursor = 0u;
	size_t deformOff = 0u, jntsPoolOff = 0u, meshesPoolOff = 0u, sbndPoolOff = 0u;
	if( !Md5AlignCursor( poolCursor, ( size_t )meta.numMeshes * sizeof( deformInfo_t ), alignof( deformInfo_t ), deformOff ) ||
		!Md5AlignCursor( poolCursor, ( size_t )meta.numJoints * sizeof( idMD5Joint ), alignof( idMD5Joint ), jntsPoolOff ) ||
		!Md5AlignCursor( poolCursor, ( size_t )meta.numMeshes * sizeof( idMD5Mesh ), alignof( idMD5Mesh ), meshesPoolOff ) ||
		!Md5AlignCursor( poolCursor, ( size_t )meta.numMeshes * sizeof( surfaceSkinBounds_t ), alignof( surfaceSkinBounds_t ), sbndPoolOff ) )
	{
		return false;
	}

	common->UpdateLevelLoadPacifier();

	// PurgeModel() does not clear name, so no pre-purge idStr copy is needed.
	PurgeModel();

	if( !reader.DetachSlab( binarySlab ) )
	{
		return false;
	}

	byte* rawPool = NULL;
	if( poolCursor > 0u )
	{
		rawPool = ( byte* )Mem_ClearedAlloc( poolCursor, TAG_MODEL );
		if( rawPool == NULL )
		{
			binarySlab.Reset();
			return false;
		}
		binaryDeformPool = reinterpret_cast<deformInfo_t*>( rawPool + deformOff );
		binaryDeformPoolCount = ( int )meta.numMeshes;
		binaryDeformPoolBytes = poolCursor;
	}

	byte* const slabBase = binarySlab.MutableData();
	const char* const strs = reinterpret_cast<const char*>( slabBase + strsOff );

	if( meta.numJoints > 0u )
	{
		binaryJointsPool = reinterpret_cast<idMD5Joint*>( rawPool + jntsPoolOff );
		binaryJointsPoolCount = ( int )meta.numJoints;
		if( meta.numMeshes > 0u )
		{
			binarySkinBoundsPool = reinterpret_cast<surfaceSkinBounds_t*>( rawPool + sbndPoolOff );
			binarySkinBoundsPoolCount = ( int )meta.numMeshes;
		}

		idJointQuat* dposSlabPtr = NULL;
		idJointMat* iposSlabPtr = NULL;
		R_BindRiggedSkeletonFromSlab( slabBase, strsOff, skelView,
									  binaryJointsPool, binarySkinBoundsPool,
									  dposSlabPtr, iposSlabPtr );
		joints.SetExternal( binaryJointsPool, ( int )meta.numJoints );
		defaultPose.SetExternal( dposSlabPtr, ( int )meta.numJoints );
		invertedDefaultPose.SetExternal( iposSlabPtr, ( int )skelView.numInvJoints );
		if( meta.numMeshes > 0u )
		{
			surfaceSkinBounds.SetExternal( binarySkinBoundsPool, ( int )meta.numMeshes );
		}
	}

	if( meta.numMeshes > 0u )
	{
		binaryMeshesPool = reinterpret_cast<idMD5Mesh*>( rawPool + meshesPoolOff );
		binaryMeshesPoolCount = ( int )meta.numMeshes;
		const ubcMd5MeshDesc_t* const descs = reinterpret_cast<const ubcMd5MeshDesc_t*>( slabBase + meshOff );
		byte*       const slabMjnt = ( totalMjnt > 0u )     ? ( slabBase + mjntOff ) : NULL;
		idDrawVert* const slabVert = ( totalVerts > 0u )    ? reinterpret_cast<idDrawVert*>( slabBase + vertOff ) : NULL;
		triIndex_t* const slabIndx = ( totalIndx > 0u )     ? reinterpret_cast<triIndex_t*>( slabBase + indxOff ) : NULL;
		triIndex_t* const slabSilx = ( totalSilx > 0u )     ? reinterpret_cast<triIndex_t*>( slabBase + silxOff ) : NULL;
		int*        const slabMirv = ( totalMirv > 0u )     ? reinterpret_cast<int*>( slabBase + mirvOff ) : NULL;
		int*        const slabDupv = ( totalDupPairs > 0u ) ? reinterpret_cast<int*>( slabBase + dupvOff ) : NULL;

		for( uint32_t i = 0u; i < meta.numMeshes; ++i )
		{
			new( &binaryMeshesPool[i] ) idMD5Mesh();
			idMD5Mesh& mesh = binaryMeshesPool[i];
			const ubcMd5MeshDesc_t& d = descs[i];
			const char* shaderName = strs + d.shaderStrOff;
			mesh.shader = ( shaderName[0] != '\0' ) ? declManager->FindMaterial( shaderName ) : NULL;
			mesh.numVerts = ( int )d.numVerts;
			mesh.numTris = ( int )d.numTris;
			mesh.numMeshJoints = ( int )d.numMeshJoints;
			mesh.meshJoints = ( d.numMeshJoints > 0u ) ? ( slabMjnt + d.firstMeshJoint ) : NULL;
			mesh.maxJointVertDist = d.maxJointVertDist;
			mesh.surfaceNum = d.surfaceNum;

			deformInfo_t& deform = binaryDeformPool[i];
			deform.numSourceVerts = ( int )d.numSourceVerts;
			deform.numOutputVerts = ( int )d.numOutputVerts;
			deform.verts = ( d.numOutputVerts > 0u ) ? ( slabVert + d.firstVert ) : NULL;
			deform.numIndexes = ( int )d.numIndexes;
			deform.indexes = ( d.numIndexes > 0u ) ? ( slabIndx + d.firstIndex ) : NULL;
			deform.silIndexes = ( ( d.meshFlags & UBC_MD5_MESH_FLAG_HAS_SIL_INDEXES ) != 0u && d.numIndexes > 0u ) ? ( slabSilx + d.firstSilIndex ) : NULL;
			deform.numMirroredVerts = ( int )d.numMirroredVerts;
			deform.mirroredVerts = ( d.numMirroredVerts > 0u ) ? ( slabMirv + d.firstMirroredVert ) : NULL;
			deform.numDupVerts = ( int )d.numDupVerts;
			deform.dupVerts = ( d.numDupVerts > 0u ) ? ( slabDupv + ( size_t )d.firstDupVert * 2u ) : NULL;
			deform.staticIndexCache = 0;
			deform.staticAmbientCache = 0;
			deform.referencedData = true;
			mesh.deformInfo = &deform;
		}
		meshes.SetExternal( binaryMeshesPool, ( int )meta.numMeshes );
	}

	bounds[0].Set( meta.bounds[0], meta.bounds[1], meta.bounds[2] );
	bounds[1].Set( meta.bounds[3], meta.bounds[4], meta.bounds[5] );
	timeStamp = ( ID_TIME_T )hdr.sourceTimestamp;
	if( name.IsEmpty() || name.Icmp( "<undefined>" ) == 0 )
	{
		name = strs + meta.nameStrOff;
	}
	isStaticWorldModel       = ( meta.modelFlags & UBC_MODEL_FLAG_STATIC_WORLD ) != 0u;
	defaulted                = ( meta.modelFlags & UBC_MODEL_FLAG_DEFAULTED ) != 0u;
	fastLoad                 = ( meta.modelFlags & UBC_MODEL_FLAG_FAST_LOAD ) != 0u;
	reloadable               = ( meta.modelFlags & UBC_MODEL_FLAG_RELOADABLE ) != 0u;
	levelLoadReferenced      = ( meta.modelFlags & UBC_MODEL_FLAG_LEVEL_REFERENCED ) != 0u;
	hasDrawingSurfaces       = ( meta.modelFlags & UBC_MODEL_FLAG_HAS_DRAW ) != 0u;
	hasInteractingSurfaces   = ( meta.modelFlags & UBC_MODEL_FLAG_HAS_INTERACT ) != 0u;
	hasShadowCastingSurfaces = ( meta.modelFlags & UBC_MODEL_FLAG_HAS_SHADOW ) != 0u;
	referencedSurfaces       = false;
	purged                   = false;

	// Sourceless / packed repair fallback if vertex weights violated canonical WP-F2 invariants
	if( anyWeightViolation && joints.Num() > 0 )
	{
		common->Warning( "binary model %s: sourceless BMD5 v108 vertex weights violated canonical invariants and were repaired in-place", file->GetName() );
		idJointMat bindMats[256];
		for( int j = 0; j < joints.Num(); ++j )
		{
			bindMats[j].SetRotation( defaultPose[j].q.ToMat3() );
			bindMats[j].SetTranslation( defaultPose[j].t );
			if( joints[j].parent != NULL )
			{
				const int parentIdx = ( int )( joints[j].parent - joints.Ptr() );
				bindMats[j] *= bindMats[parentIdx];
			}
		}
		const uintptr_t sBegin = reinterpret_cast<uintptr_t>( binarySlab.Data() );
		const uintptr_t sEnd = sBegin + binarySlab.Size();
		for( int i = 0; i < meshes.Num(); ++i )
		{
			idMD5Mesh& mesh = meshes[i];
			bool meshRepaired = false;
			if( mesh.deformInfo != NULL && mesh.deformInfo->verts != NULL )
			{
				for( int v = 0; v < mesh.deformInfo->numOutputVerts; ++v )
				{
					idDrawVert& dv = mesh.deformInfo->verts[v];
					if( R_NormalizeSkinWeights( dv.color, dv.color2, joints.Num() ) )
					{
						meshRepaired = true;
					}
				}
			}
			if( meshRepaired )
			{
				bool jointUsed[256];
				memset( jointUsed, 0, sizeof( jointUsed ) );
				float maxDist = 0.0f;
				for( int v = 0; v < mesh.deformInfo->numOutputVerts; ++v )
				{
					const idDrawVert& dv = mesh.deformInfo->verts[v];
					for( int k = 0; k < 4; ++k )
					{
						if( dv.color2[k] > 0 )
						{
							jointUsed[ dv.color[k] ] = true;
							const float dist = ( dv.xyz - bindMats[ dv.color[k] ].GetTranslation() ).Length();
							if( dist > maxDist )
							{
								maxDist = dist;
							}
						}
					}
				}
				int activeCount = 0;
				for( int j = 0; j < joints.Num(); ++j )
				{
					if( jointUsed[j] ) { activeCount++; }
				}
				if( mesh.meshJoints != NULL )
				{
					const uintptr_t mp = reinterpret_cast<uintptr_t>( mesh.meshJoints );
					if( mp < sBegin || mp >= sEnd )
					{
						Mem_Free( mesh.meshJoints );
					}
					mesh.meshJoints = NULL;
				}
				mesh.meshJoints = ( byte* )Mem_Alloc( Max( activeCount, 1 ), TAG_MODEL );
				int wIdx = 0;
				for( int j = 0; j < joints.Num(); ++j )
				{
					if( jointUsed[j] ) { mesh.meshJoints[wIdx++] = ( byte )j; }
				}
				mesh.numMeshJoints = activeCount;
				mesh.maxJointVertDist = maxDist;
				if( i < surfaceSkinBounds.Num() )
				{
					R_BuildSurfaceSkinBounds( mesh.deformInfo->verts, mesh.deformInfo->numOutputVerts,
											  invertedDefaultPose.Ptr(), joints.Num(), surfaceSkinBounds[i] );
					surfaceSkinBounds[i].untrusted = true;
				}
			}
		}
	}

	hasOccluderSurfaces = false;
	hasShadowProxySurfaces = false;
	for( int i = 0; i < meshes.Num(); i++ )
	{
		if( meshes[i].shader != NULL )
		{
			if( meshes[i].shader->IsOccluder() )
			{
				hasOccluderSurfaces = true;
			}
			if( meshes[i].shader->IsShadowProxy() )
			{
				hasShadowProxySurfaces = true;
			}
		}
	}

	return true;
}

/*
========================
idRenderModelMD5::LoadBinaryModel
========================
*/
bool idRenderModelMD5::LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp )
{
	if( file == NULL )
	{
		return false;
	}

	// WP-BC3: Sniff "UBC1" BEFORE calling legacy idRenderModelStatic::LoadBinaryModel!
	const int64 startPos = file->Tell64();
	byte sniff[4] = {};
	bool haveSniff = false;
	if( startPos == 0 )
	{
		int64 memLen = 0;
		const byte* memPtr = file->GetMemoryBuffer( &memLen );
		if( memPtr != NULL )
		{
			if( memLen >= 4 && memcmp( memPtr, UBC_MAGIC, 4 ) == 0 )
			{
				return LoadUbcBmd5Model( file, sourceTimeStamp );
			}
		}
		else
		{
			if( file->Read( sniff, 4 ) != 4 )
			{
				return false;
			}
			haveSniff = true;
			if( memcmp( sniff, UBC_MAGIC, 4 ) == 0 )
			{
				file->Seek64( 0, FS_SEEK_SET );
				return LoadUbcBmd5Model( file, sourceTimeStamp );
			}
		}
	}

	// Legacy chained BRM + MD5B v106 / v107 read-only fallback:
	// Reject when loose .md5mesh source exists and !preferPacked so it regenerates standalone UBC1 'BMD5' v108.
	const idStr srcNameCheck = ( !name.IsEmpty() && name.Icmp( "<undefined>" ) != 0 ) ? name : idStr();
	if( !srcNameCheck.IsEmpty() &&
		!R_CheckLegacyModelFallbackAllowed( srcNameCheck.c_str(), file->GetName(), sourceTimeStamp ) )
	{
		return false;
	}

	struct md5BinaryFields_t
	{
		idStr		name;
		idStr		declModelDefName;
		idBounds	bounds;
		ID_TIME_T	timeStamp;
		ID_TIME_T	declTimeStamp;
		int			overlaysAdded;
		int			lastModifiedFrame;
		int			lastArchivedFrame;
		bool		isStaticWorldModel;
		bool		defaulted;
		bool		purged;
		bool		fastLoad;
		bool		reloadable;
		bool		levelLoadReferenced;
		bool		hasDrawingSurfaces;
		bool		hasInteractingSurfaces;
		bool		hasShadowCastingSurfaces;
		bool		hasOccluderSurfaces;
		bool		hasShadowProxySurfaces;
	};
	const md5BinaryFields_t before =
	{
		name, declModelDefName, bounds, timeStamp, declTimeStamp,
		overlaysAdded, lastModifiedFrame, lastArchivedFrame,
		isStaticWorldModel, defaulted, purged, fastLoad, reloadable,
		levelLoadReferenced, hasDrawingSurfaces, hasInteractingSurfaces,
		hasShadowCastingSurfaces, hasOccluderSurfaces, hasShadowProxySurfaces
	};
	auto refuse = [&]()
	{
		name = before.name;
		declModelDefName = before.declModelDefName;
		bounds = before.bounds;
		timeStamp = before.timeStamp;
		declTimeStamp = before.declTimeStamp;
		overlaysAdded = before.overlaysAdded;
		lastModifiedFrame = before.lastModifiedFrame;
		lastArchivedFrame = before.lastArchivedFrame;
		isStaticWorldModel = before.isStaticWorldModel;
		defaulted = before.defaulted;
		purged = before.purged;
		fastLoad = before.fastLoad;
		reloadable = before.reloadable;
		levelLoadReferenced = before.levelLoadReferenced;
		hasDrawingSurfaces = before.hasDrawingSurfaces;
		hasInteractingSurfaces = before.hasInteractingSurfaces;
		hasShadowCastingSurfaces = before.hasShadowCastingSurfaces;
		hasOccluderSurfaces = before.hasOccluderSurfaces;
		hasShadowProxySurfaces = before.hasShadowProxySurfaces;
		PurgeModel();
	};

	( void )declSourceTimeStamp;
	if( !LoadLegacyBrmModel( file, sourceTimeStamp, true, haveSniff ? sniff : NULL ) )
	{
		return false;
	}
	if( !before.name.IsEmpty() && before.name.Icmp( "<undefined>" ) != 0 )
	{
		name = before.name;
	}

	unsigned int magic = 0;
	if( file->ReadBig( magic ) != sizeof( magic ) )
	{
		refuse();
		return false;
	}
	const bool isV107 = ( magic == MD5B_MAGIC );
	const bool isV106 = ( magic == MD5B_MAGIC_106 );
	if( !isV107 && !isV106 )
	{
		refuse();
		return false;
	}

	const idStr& srcName = ( !before.name.IsEmpty() && before.name.Icmp( "<undefined>" ) != 0 ) ? before.name : name;
	const bool preferPacked = R_CheckLegacyModelFallbackAllowed( srcName.c_str(), file->GetName(), sourceTimeStamp );
	if( !preferPacked )
	{
		refuse();
		return false;
	}
	const int sourceLayer = ( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP && !srcName.IsEmpty() ) ? fileSystem->GetFileLayer( srcName.c_str() ) : -1;

	// P2-1: validate every count and index against remaining bytes and hard limits before allocating or reading
	const int MAX_NAME = 1024;
	idList<bool> meshRepaired;
	bool anyRepaired = false;
	auto readMD5 = [&]() -> const char*
	{
		if( surfaces.Num() != 0 )
		{
			return "static surfaces in an md5 model";
		}
		int numJoints = 0;
		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its joints";
		}
		file->ReadBig( numJoints );
		if( !CacheFile_Fits( file, numJoints, 8, 256 ) )
		{
			return "a joint count out of range";
		}
		joints.SetNum( numJoints );
		for( int i = 0; i < joints.Num(); i++ )
		{
			if( !CacheFile_ReadString( file, joints[i].name, MAX_NAME ) || CacheFile_BytesLeft( file ) < 4 )
			{
				return "a joint name out of range";
			}
			int offset = -1;
			file->ReadBig( offset );
			if( ( i == 0 ) ? ( offset != -1 ) : ( offset < -1 || offset >= i ) )
			{
				return "a joint parent out of order";
			}
			joints[i].parent = ( offset >= 0 ) ? ( joints.Ptr() + offset ) : NULL;
		}

		int num = 0;
		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its default pose";
		}
		file->ReadBig( num );
		if( num != joints.Num() || !CacheFile_Fits( file, num, 7 * sizeof( float ), 256 ) )
		{
			return "a default pose of another joint count";
		}
		defaultPose.SetNum( num );
		for( int i = 0; i < defaultPose.Num(); i++ )
		{
			file->ReadBig( defaultPose[i].q.x );
			file->ReadBig( defaultPose[i].q.y );
			file->ReadBig( defaultPose[i].q.z );
			file->ReadBig( defaultPose[i].q.w );
			file->ReadVec3( defaultPose[i].t );
			defaultPose[i].w = 0.0f;
		}

		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its inverted pose";
		}
		file->ReadBig( num );
		if( num != SIMD_ROUND_JOINTS( joints.Num() ) || !CacheFile_Fits( file, num, JOINTMAT_TYPESIZE * sizeof( float ), SIMD_ROUND_JOINTS( 256 ) ) )
		{
			return "an inverted pose of another joint count";
		}
		invertedDefaultPose.SetNum( num );
		for( int i = 0; i < invertedDefaultPose.Num(); i++ )
		{
			file->ReadBigArray( invertedDefaultPose[ i ].ToFloatPtr(), JOINTMAT_TYPESIZE );
		}
		SIMD_INIT_LAST_JOINT( invertedDefaultPose.Ptr(), joints.Num() );

		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its meshes";
		}
		file->ReadBig( num );
		if( !CacheFile_Fits( file, num, 4 + 12 + 4 + 24 + 4, 1 << 12 ) )
		{
			return "a mesh count out of range";
		}
		meshes.SetNum( num );
		meshRepaired.SetNum( num );
		for( int i = 0; i < num; i++ )
		{
			meshRepaired[i] = false;
		}
		for( int i = 0; i < meshes.Num(); i++ )
		{
			idMD5Mesh& mesh = meshes[i];
			idStr materialName;
			if( !CacheFile_ReadString( file, materialName, MAX_NAME ) )
			{
				return "a material name out of range";
			}
			mesh.shader = materialName.IsEmpty() ? NULL : declManager->FindMaterial( materialName );

			if( CacheFile_BytesLeft( file ) < 12 )
			{
				return "cut short in a mesh";
			}
			file->ReadBig( mesh.numVerts );
			file->ReadBig( mesh.numTris );
			file->ReadBig( mesh.numMeshJoints );
			if( !CacheFile_Fits( file, mesh.numMeshJoints, 1, joints.Num() ) )
			{
				return "a mesh joint count out of range";
			}
			mesh.meshJoints = ( byte* ) Mem_Alloc( Max( mesh.numMeshJoints, 1 ) * sizeof( mesh.meshJoints[0] ), TAG_MODEL );
			file->ReadBigArray( mesh.meshJoints, mesh.numMeshJoints );
			for( int j = 0; j < mesh.numMeshJoints; j++ )
			{
				if( mesh.meshJoints[j] >= joints.Num() )
				{
					return "a mesh joint past the joints";
				}
			}
			if( CacheFile_BytesLeft( file ) < 4 + 24 )
			{
				return "cut short in a mesh";
			}
			file->ReadBig( mesh.maxJointVertDist );

			mesh.deformInfo = ( deformInfo_t* )R_ClearedStaticAlloc( sizeof( deformInfo_t ) );
			deformInfo_t& deform = *mesh.deformInfo;
			int numSilEdges = 0;
			file->ReadBig( deform.numSourceVerts );
			file->ReadBig( deform.numOutputVerts );
			file->ReadBig( deform.numIndexes );
			file->ReadBig( deform.numMirroredVerts );
			file->ReadBig( deform.numDupVerts );
			file->ReadBig( numSilEdges );

			// Bound every count before any addition or multiplication to prevent signed overflow
			if( mesh.numVerts < 0 || mesh.numVerts > 65536 || mesh.numTris < 0 || mesh.numTris > ( 1 << 24 )
					|| deform.numSourceVerts != mesh.numVerts || deform.numMirroredVerts < 0 || deform.numMirroredVerts > 65536
					|| deform.numOutputVerts != deform.numSourceVerts + deform.numMirroredVerts || deform.numOutputVerts > 65536
					|| deform.numIndexes != mesh.numTris * 3 || deform.numDupVerts < 0 || deform.numDupVerts > deform.numOutputVerts
					|| numSilEdges < 0 || numSilEdges > ( 1 << 24 ) )
			{
				return "a mesh count out of range";
			}
			const int64 meshBytes = ( int64 )deform.numOutputVerts * sizeof( idDrawVert ) + ( int64 )deform.numIndexes * 2 * sizeof( triIndex_t )
									+ ( int64 )deform.numMirroredVerts * sizeof( int ) + ( int64 )deform.numDupVerts * 2 * sizeof( int )
									+ ( int64 )numSilEdges * 4 * sizeof( triIndex_t ) + sizeof( int );
			if( meshBytes > CacheFile_BytesLeft( file ) )
			{
				return "more mesh data than bytes";
			}

			srfTriangles_t tri;
			memset( &tri, 0, sizeof( srfTriangles_t ) );

			if( deform.numOutputVerts > 0 )
			{
				R_AllocStaticTriSurfVerts( &tri, deform.numOutputVerts );
				deform.verts = tri.verts;
				file->ReadBigArray( deform.verts, deform.numOutputVerts );
				for( int v = 0; v < deform.numOutputVerts; v++ )
				{
					idDrawVert& dv = deform.verts[v];
					int wsum = 0;
					for( int k = 0; k < 4; k++ )
					{
						wsum += dv.color2[k];
						if( dv.color2[k] > 0 && dv.color[k] >= joints.Num() )
						{
							return "a vertex weight past the joints";
						}
					}
					if( wsum == 0 )
					{
						return "a vertex weight past the joints";
					}
					if( R_NormalizeSkinWeights( dv.color, dv.color2, joints.Num() ) )
					{
						meshRepaired[i] = true;
						anyRepaired = true;
					}
				}
			}

			if( deform.numIndexes > 0 )
			{
				R_AllocStaticTriSurfIndexes( &tri, deform.numIndexes );
				R_AllocStaticTriSurfSilIndexes( &tri, deform.numIndexes );
				deform.indexes = tri.indexes;
				deform.silIndexes = tri.silIndexes;
				file->ReadBigArray( deform.indexes, deform.numIndexes );
				file->ReadBigArray( deform.silIndexes, deform.numIndexes );
				for( int j = 0; j < deform.numIndexes; j++ )
				{
					if( ( int )deform.indexes[j] >= deform.numOutputVerts || ( int )deform.silIndexes[j] >= deform.numOutputVerts )
					{
						return "an index past the vertices";
					}
				}
			}

			if( deform.numMirroredVerts > 0 )
			{
				R_AllocStaticTriSurfMirroredVerts( &tri, deform.numMirroredVerts );
				deform.mirroredVerts = tri.mirroredVerts;
				file->ReadBigArray( deform.mirroredVerts, deform.numMirroredVerts );
				for( int j = 0; j < deform.numMirroredVerts; j++ )
				{
					if( deform.mirroredVerts[j] < 0 || deform.mirroredVerts[j] >= deform.numSourceVerts )
					{
						return "a mirrored vertex out of range";
					}
				}
			}

			if( deform.numDupVerts > 0 )
			{
				R_AllocStaticTriSurfDupVerts( &tri, deform.numDupVerts );
				deform.dupVerts = tri.dupVerts;
				file->ReadBigArray( deform.dupVerts, deform.numDupVerts * 2 );
				for( int j = 0; j < deform.numDupVerts * 2; j++ )
				{
					if( deform.dupVerts[j] < 0 || deform.dupVerts[j] >= deform.numOutputVerts )
					{
						return "a duplicated vertex out of range";
					}
				}
			}
			// jmarshall - compatibility
			for( int j = 0; j < numSilEdges; j++ )
			{
				triIndex_t stub;
				file->ReadBig( stub );
				file->ReadBig( stub );
				file->ReadBig( stub );
				file->ReadBig( stub );
			}
			// jmarshall end

			file->ReadBig( mesh.surfaceNum );
		}
		if( CacheFile_BytesLeft( file ) != 0 )
		{
			return "bytes after the model";
		}
		return NULL;
	};

	const char* refusal = readMD5();
	if( refusal != NULL )
	{
		common->Warning( "binary model %s: %s: the cache is not used", file->GetName(), refusal );
		refuse();
		return false;
	}

	if( isV107 && anyRepaired && sourceLayer >= 0 && !preferPacked )
	{
		common->Warning( "binary model %s: v107 vertex weights violated canonical invariants: the cache is not used", file->GetName() );
		refuse();
		return false;
	}

	// WP-F2 Contract 3.2: on retail v106 or sourceless repaired v107 loads, verify meshJoints matches active
	// non-zero-weight joints; only rebuild meshJoints/maxJointVertDist when the active joint set actually changed
	// (eliminates ULP drift and unnecessary heap churn on unmodified retail meshes).
	if( ( isV106 || anyRepaired ) && joints.Num() > 0 )
	{
		idJointMat bindMats[256];
		bool bindMatsBuilt = false;
		for( int i = 0; i < meshes.Num(); i++ )
		{
			idMD5Mesh& mesh = meshes[i];
			bool jointUsed[256];
			memset( jointUsed, 0, sizeof( jointUsed ) );
			if( mesh.deformInfo != NULL && mesh.deformInfo->verts != NULL )
			{
				for( int v = 0; v < mesh.deformInfo->numOutputVerts; v++ )
				{
					const idDrawVert& dv = mesh.deformInfo->verts[v];
					for( int k = 0; k < 4; k++ )
					{
						if( dv.color2[k] > 0 )
						{
							jointUsed[dv.color[k]] = true;
						}
					}
				}
			}
			int activeCount = 0;
			for( int j = 0; j < joints.Num(); j++ )
			{
				if( jointUsed[j] )
				{
					activeCount++;
				}
			}

			bool jointSetMatches = ( mesh.numMeshJoints == activeCount && ( activeCount == 0 || mesh.meshJoints != NULL ) );
			if( jointSetMatches && activeCount > 0 )
			{
				int readIdx = 0;
				for( int j = 0; j < joints.Num(); j++ )
				{
					if( jointUsed[j] )
					{
						if( mesh.meshJoints[readIdx++] != ( byte )j )
						{
							jointSetMatches = false;
							break;
						}
					}
				}
			}
			if( jointSetMatches )
			{
				continue;
			}

			if( !bindMatsBuilt )
			{
				for( int j = 0; j < joints.Num(); j++ )
				{
					bindMats[j].SetRotation( defaultPose[j].q.ToMat3() );
					bindMats[j].SetTranslation( defaultPose[j].t );
					if( joints[j].parent != NULL )
					{
						const int parentIdx = ( int )( joints[j].parent - joints.Ptr() );
						bindMats[j] *= bindMats[parentIdx];
					}
				}
				bindMatsBuilt = true;
			}

			float maxDist = 0.0f;
			if( mesh.deformInfo != NULL && mesh.deformInfo->verts != NULL )
			{
				for( int v = 0; v < mesh.deformInfo->numOutputVerts; v++ )
				{
					const idDrawVert& dv = mesh.deformInfo->verts[v];
					for( int k = 0; k < 4; k++ )
					{
						if( dv.color2[k] > 0 )
						{
							const float dist = ( dv.xyz - bindMats[dv.color[k]].GetTranslation() ).Length();
							if( dist > maxDist )
							{
								maxDist = dist;
							}
						}
					}
				}
			}
			if( mesh.meshJoints != NULL )
			{
				Mem_Free( mesh.meshJoints );
				mesh.meshJoints = NULL;
			}
			mesh.meshJoints = ( byte* )Mem_Alloc( Max( activeCount, 1 ) * sizeof( mesh.meshJoints[0] ), TAG_MODEL );
			int writeIdx = 0;
			for( int j = 0; j < joints.Num(); j++ )
			{
				if( jointUsed[j] )
				{
					mesh.meshJoints[writeIdx++] = ( byte )j;
				}
			}
			mesh.numMeshJoints = activeCount;
			mesh.maxJointVertDist = maxDist;
		}
	}

	BuildSurfaceSkinBounds();
	if( isV107 && anyRepaired )
	{
		common->Warning( "binary model %s: sourceless v107 vertex weights violated canonical invariants and were repaired in-place", file->GetName() );
		for( int i = 0; i < surfaceSkinBounds.Num() && i < meshRepaired.Num(); i++ )
		{
			if( meshRepaired[i] )
			{
				surfaceSkinBounds[i].untrusted = true;
			}
		}
	}

	hasOccluderSurfaces = false;
	hasShadowProxySurfaces = false;
	for( int i = 0; i < meshes.Num(); i++ )
	{
		if( meshes[i].shader != NULL )
		{
			if( meshes[i].shader->IsOccluder() )
			{
				hasOccluderSurfaces = true;
			}
			if( meshes[i].shader->IsShadowProxy() )
			{
				hasShadowProxySurfaces = true;
			}
		}
	}

	return true;
}

/*
========================
idRenderModelMD5::WriteBinaryModelWithLength
========================
*/
bool idRenderModelMD5::WriteBinaryModelWithLength( idFile* file, ID_TIME_T sourceTimeStamp, uint64 sourceLength ) const
{
	if( file == NULL )
	{
		return false;
	}

	const int numJoints = joints.Num();
	const int numMeshes = meshes.Num();
	if( numJoints < 0 || numJoints > 256 || numMeshes < 0 )
	{
		return false;
	}

	ubcStringPoolBuilder_t strs;

	ubcBmd5Meta_t meta;
	memset( &meta, 0, sizeof( meta ) );
	meta.bounds[0] = bounds[0][0];
	meta.bounds[1] = bounds[0][1];
	meta.bounds[2] = bounds[0][2];
	meta.bounds[3] = bounds[1][0];
	meta.bounds[4] = bounds[1][1];
	meta.bounds[5] = bounds[1][2];
	meta.numJoints = ( uint32_t )numJoints;
	meta.numMeshes = ( uint32_t )numMeshes;

	uint32_t mFlags = 0u;
	if( isStaticWorldModel )       { mFlags |= UBC_MODEL_FLAG_STATIC_WORLD; }
	if( defaulted )                { mFlags |= UBC_MODEL_FLAG_DEFAULTED; }
	if( fastLoad )                 { mFlags |= UBC_MODEL_FLAG_FAST_LOAD; }
	if( reloadable )               { mFlags |= UBC_MODEL_FLAG_RELOADABLE; }
	if( levelLoadReferenced )      { mFlags |= UBC_MODEL_FLAG_LEVEL_REFERENCED; }
	if( hasDrawingSurfaces )       { mFlags |= UBC_MODEL_FLAG_HAS_DRAW; }
	if( hasInteractingSurfaces )   { mFlags |= UBC_MODEL_FLAG_HAS_INTERACT; }
	if( hasShadowCastingSurfaces ) { mFlags |= UBC_MODEL_FLAG_HAS_SHADOW; }
	if( hasOccluderSurfaces )      { mFlags |= UBC_MODEL_FLAG_HAS_OCCLUDER; }
	if( hasShadowProxySurfaces )   { mFlags |= UBC_MODEL_FLAG_HAS_SHADOW_PROXY; }
	meta.modelFlags = mFlags;
	meta.nameStrOff = strs.Add( name.c_str() );

	ubcJointDesc_t jointDescs[ 256 ];
	for( int i = 0; i < numJoints; ++i )
	{
		jointDescs[i].nameStrOff = strs.Add( joints[i].name.c_str() );
		jointDescs[i].parentIndex = ( joints[i].parent != NULL ) ? ( int32_t )( joints[i].parent - joints.Ptr() ) : -1;
	}

	idList<ubcMd5MeshDesc_t, TAG_TEMP> meshDescs;
	meshDescs.SetGranularity( 1 );
	meshDescs.SetNum( numMeshes );

	uint32_t totalMjnt = 0u, totalVerts = 0u, totalIdx = 0u, totalSil = 0u, totalMir = 0u, totalDup = 0u;
	for( int i = 0; i < numMeshes; ++i )
	{
		const idMD5Mesh& m = meshes[i];
		if( m.deformInfo == NULL )
		{
			return false;
		}
		const deformInfo_t& df = *m.deformInfo;
		if( m.numVerts < 0 || m.numTris < 0 || m.numMeshJoints < 0 ||
			df.numSourceVerts < 0 || df.numOutputVerts < 0 || df.numIndexes < 0 ||
			df.numMirroredVerts < 0 || df.numDupVerts < 0 )
		{
			return false;
		}

		ubcMd5MeshDesc_t& d = meshDescs[i];
		memset( &d, 0, sizeof( d ) );
		const char* shaderName = ( m.shader != NULL && m.shader->GetName() != NULL ) ? m.shader->GetName() : "";
		d.shaderStrOff = strs.Add( shaderName );
		d.surfaceNum = m.surfaceNum;
		d.numVerts = ( uint32_t )m.numVerts;
		d.numTris = ( uint32_t )m.numTris;
		d.numMeshJoints = ( m.numMeshJoints > 0 && m.meshJoints != NULL ) ? ( uint32_t )m.numMeshJoints : 0u;
		d.firstMeshJoint = totalMjnt;
		totalMjnt += d.numMeshJoints;
		d.maxJointVertDist = m.maxJointVertDist;

		d.numSourceVerts = ( uint32_t )df.numSourceVerts;
		d.numOutputVerts = ( uint32_t )df.numOutputVerts;
		d.numIndexes = ( uint32_t )df.numIndexes;
		d.numMirroredVerts = ( df.numMirroredVerts > 0 && df.mirroredVerts != NULL ) ? ( uint32_t )df.numMirroredVerts : 0u;
		d.numDupVerts = ( df.numDupVerts > 0 && df.dupVerts != NULL ) ? ( uint32_t )df.numDupVerts : 0u;

		d.firstVert = totalVerts;
		totalVerts += d.numOutputVerts;

		const uint32_t paddedIdx = Md5PadAlignElems( d.numIndexes, UBC_MODEL_TRI_IDX_ALIGN_ELEMS );
		d.firstIndex = totalIdx;
		totalIdx += paddedIdx;

		d.firstSilIndex = totalSil;
		if( d.numIndexes > 0u && df.silIndexes != NULL )
		{
			d.meshFlags |= UBC_MD5_MESH_FLAG_HAS_SIL_INDEXES;
			totalSil += paddedIdx;
		}

		d.firstMirroredVert = totalMir;
		totalMir += d.numMirroredVerts;

		d.firstDupVert = totalDup;
		totalDup += d.numDupVerts;
	}

	uint16_t numSections = 6u; // META, STRS, MESH, MJNT, VERT, INDX
	if( numJoints > 0 )  { numSections += 4u; } // JNTS, DPOS, IPOS, SBND
	if( totalSil > 0u )  { numSections++; }
	if( totalMir > 0u )  { numSections++; }
	if( totalDup > 0u )  { numSections++; }

	const size_t reserveBytes =
		sizeof( ubcHeader_t ) + ( size_t )numSections * sizeof( ubcSectionEntry_t ) +
		sizeof( meta ) + ( size_t )strs.Size() +
		( size_t )numJoints * ( sizeof( ubcJointDesc_t ) + sizeof( idJointQuat ) ) +
		( size_t )SIMD_ROUND_JOINTS( numJoints ) * sizeof( idJointMat ) +
		( size_t )numMeshes * ( sizeof( ubcMd5MeshDesc_t ) + sizeof( ubcSurfaceSkinBoundsDesc_t ) + 16u ) +
		( size_t )totalMjnt +
		( size_t )totalVerts * sizeof( idDrawVert ) +
		( size_t )( totalIdx + totalSil ) * sizeof( triIndex_t ) +
		( size_t )( totalMir + totalDup * 2u ) * sizeof( int32_t ) + 1024u;

	idFile_Memory mem( "bmd5_ubc" );
	idBinContainerWriter writer;
	if( !writer.BeginMemory( &mem, UBC_MODEL_ASSET_BMD5, UBC_BMD5_FORMAT_VERSION, numSections,
							 UBC_FLAG_FROM_SOURCE_CACHE | UBC_FLAG_ALIGN_64 | UBC_FLAG_SECTION_CRCS,
							 reserveBytes ) )
	{
		return false;
	}
	writer.SetMetadata( 0u, 0ULL, ( int64_t )sourceTimeStamp, ( uint64_t )sourceLength, 0u );

	static const byte kZeroPad[ 16 ] = {};
	const uint16_t kMeta = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
	const uint16_t kBulk = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED | UBC_SEC_FLAG_BULK_MEDIA;
	const uint16_t kBulk64 = kBulk | UBC_SEC_FLAG_ALIGN_64;

	bool ok = writer.WriteSection( "META", &meta, sizeof( meta ), 1, kMeta, 0 ) &&
			  writer.WriteSection( "STRS", strs.Data(), strs.Size(), 1, kMeta, 0 );

	if( ok && numJoints > 0 )
	{
		ok = R_WriteRiggedSkeletonUBC( writer,
									   joints.Ptr(), numJoints,
									   defaultPose.Ptr(), defaultPose.Num(),
									   invertedDefaultPose.Ptr(), invertedDefaultPose.Num(),
									   ( surfaceSkinBounds.Num() == numMeshes ) ? surfaceSkinBounds.Ptr() : NULL,
									   numMeshes,
									   jointDescs );
	}

	ok = ok && writer.WriteSection( "MESH", ( numMeshes > 0 ) ? meshDescs.Ptr() : NULL,
									( uint64_t )numMeshes * sizeof( ubcMd5MeshDesc_t ), 1, kMeta, ( uint32_t )numMeshes );

	if( ok )
	{
		ok = writer.BeginSection( "MJNT", 1, kMeta, totalMjnt );
		for( int i = 0; ok && i < numMeshes; ++i )
		{
			if( meshDescs[i].numMeshJoints > 0u )
			{
				ok = writer.WriteSectionBytes( meshes[i].meshJoints, ( uint64_t )meshDescs[i].numMeshJoints );
			}
		}
		ok = ok && writer.EndSection();
	}

	if( ok )
	{
		ok = writer.BeginSection( "VERT", 1, kBulk64, totalVerts );
		for( int i = 0; ok && i < numMeshes; ++i )
		{
			if( meshDescs[i].numOutputVerts > 0u )
			{
				ok = writer.WriteSectionBytes( meshes[i].deformInfo->verts, ( uint64_t )meshDescs[i].numOutputVerts * sizeof( idDrawVert ) );
			}
		}
		ok = ok && writer.EndSection();
	}

	if( ok )
	{
		ok = writer.BeginSection( "INDX", 1, kBulk, totalIdx );
		for( int i = 0; ok && i < numMeshes; ++i )
		{
			if( meshDescs[i].numIndexes > 0u )
			{
				ok = writer.WriteSectionBytes( meshes[i].deformInfo->indexes, ( uint64_t )meshDescs[i].numIndexes * sizeof( triIndex_t ) );
				const uint32_t padded = Md5PadAlignElems( meshDescs[i].numIndexes, UBC_MODEL_TRI_IDX_ALIGN_ELEMS );
				if( ok && padded > meshDescs[i].numIndexes )
				{
					ok = writer.WriteSectionBytes( kZeroPad, ( uint64_t )( padded - meshDescs[i].numIndexes ) * sizeof( triIndex_t ) );
				}
			}
		}
		ok = ok && writer.EndSection();
	}

	if( ok && totalSil > 0u )
	{
		ok = writer.BeginSection( "SILX", 1, kBulk, totalSil );
		for( int i = 0; ok && i < numMeshes; ++i )
		{
			if( ( meshDescs[i].meshFlags & UBC_MD5_MESH_FLAG_HAS_SIL_INDEXES ) != 0u && meshDescs[i].numIndexes > 0u )
			{
				ok = writer.WriteSectionBytes( meshes[i].deformInfo->silIndexes, ( uint64_t )meshDescs[i].numIndexes * sizeof( triIndex_t ) );
				const uint32_t padded = Md5PadAlignElems( meshDescs[i].numIndexes, UBC_MODEL_TRI_IDX_ALIGN_ELEMS );
				if( ok && padded > meshDescs[i].numIndexes )
				{
					ok = writer.WriteSectionBytes( kZeroPad, ( uint64_t )( padded - meshDescs[i].numIndexes ) * sizeof( triIndex_t ) );
				}
			}
		}
		ok = ok && writer.EndSection();
	}

	if( ok && totalMir > 0u )
	{
		ok = writer.BeginSection( "MIRV", 1, kBulk, totalMir );
		for( int i = 0; ok && i < numMeshes; ++i )
		{
			if( meshDescs[i].numMirroredVerts > 0u )
			{
				ok = writer.WriteSectionBytes( meshes[i].deformInfo->mirroredVerts, ( uint64_t )meshDescs[i].numMirroredVerts * sizeof( int32_t ) );
			}
		}
		ok = ok && writer.EndSection();
	}

	if( ok && totalDup > 0u )
	{
		ok = writer.BeginSection( "DUPV", 1, kBulk, totalDup * 2u );
		for( int i = 0; ok && i < numMeshes; ++i )
		{
			if( meshDescs[i].numDupVerts > 0u )
			{
				ok = writer.WriteSectionBytes( meshes[i].deformInfo->dupVerts, ( uint64_t )meshDescs[i].numDupVerts * 2ULL * sizeof( int32_t ) );
			}
		}
		ok = ok && writer.EndSection();
	}

	ok = ok && writer.Commit();
	if( !ok )
	{
		common->Warning( "idRenderModelMD5::WriteBinaryModelWithLength(%s): %s", name.c_str(), writer.GetLastError() );
		return false;
	}

	return R_WriteUbcMemoryToFile( mem, file );
}

/*
========================
idRenderModelMD5::WriteBinaryModel
========================
*/
void idRenderModelMD5::WriteBinaryModel( idFile* file, ID_TIME_T* _timeStamp ) const
{
	const ID_TIME_T ts = ( _timeStamp != NULL ) ? *_timeStamp : timeStamp;
	WriteBinaryModelWithLength( file, ts, 0ULL );
}

/*
====================
idRenderModelMD5::LoadModel

used for initial loads, reloadModel, and reloading the data of purged models
Upon exit, the model will absolutely be valid, but possibly as a default model
====================
*/
void idRenderModelMD5::LoadModel()
{

	int			version;
	int			num;
	int			parentNum;
	idToken		token;
	idLexer		parser( LEXFL_ALLOWPATHNAMES | LEXFL_NOSTRINGESCAPECHARS );

	if( !purged )
	{
		PurgeModel();
	}
	else if( reloadable && !name.IsEmpty() )
	{
		r_modelReloadGen.Increment();
	}
	purged = false;

	if( !parser.LoadFile( name ) )
	{
		MakeDefaultModel();
		return;
	}

	parser.ExpectTokenString( MD5_VERSION_STRING );
	version = parser.ParseInt();

	if( version != MD5_VERSION )
	{
		parser.Error( "Invalid version %d.  Should be version %d\n", version, MD5_VERSION );
	}

	//
	// skip commandline
	//
	parser.ExpectTokenString( "commandline" );
	parser.ReadToken( &token );

	// parse num joints
	parser.ExpectTokenString( "numJoints" );
	num  = parser.ParseInt();
	if( num < 0 || num > 256 )
	{
		parser.Error( "idRenderModelMD5::LoadModel: invalid numJoints %d (max 256)", num );
	}
	joints.SetGranularity( 1 );
	joints.SetNum( num );
	defaultPose.SetGranularity( 1 );
	defaultPose.SetNum( num );

	// parse num meshes
	parser.ExpectTokenString( "numMeshes" );
	num = parser.ParseInt();
	if( num < 0 )
	{
		parser.Error( "Invalid size: %d", num );
	}
	meshes.SetGranularity( 1 );
	meshes.SetNum( num );

	//
	// parse joints
	//
	parser.ExpectTokenString( "joints" );
	parser.ExpectTokenString( "{" );
	idJointMat* poseMat = ( idJointMat* )_alloca16( joints.Num() * sizeof( poseMat[0] ) );
	for( int i = 0; i < joints.Num(); i++ )
	{
		idMD5Joint* joint = &joints[i];
		idJointQuat*	 pose = &defaultPose[i];

		ParseJoint( parser, joint, pose );
		poseMat[ i ].SetRotation( pose->q.ToMat3() );
		poseMat[ i ].SetTranslation( pose->t );
		if( joint->parent )
		{
			parentNum = joint->parent - joints.Ptr();
			pose->q = ( poseMat[ i ].ToMat3() * poseMat[ parentNum ].ToMat3().Transpose() ).ToQuat();
			pose->t = ( poseMat[ i ].ToVec3() - poseMat[ parentNum ].ToVec3() ) * poseMat[ parentNum ].ToMat3().Transpose();
		}
	}
	parser.ExpectTokenString( "}" );

	//-----------------------------------------
	// create the inverse of the base pose joints to support tech6 style deformation
	// of base pose vertexes, normals, and tangents.
	//
	// vertex * joints * inverseJoints == vertex when joints is the base pose
	// When the joints are in another pose, it gives the animated vertex position
	//-----------------------------------------
	invertedDefaultPose.SetNum( SIMD_ROUND_JOINTS( joints.Num() ) );
	for( int i = 0; i < joints.Num(); i++ )
	{
		invertedDefaultPose[i] = poseMat[i];
		invertedDefaultPose[i].Invert();
	}
	SIMD_INIT_LAST_JOINT( invertedDefaultPose.Ptr(), joints.Num() );

	hasOccluderSurfaces = false;
	hasShadowProxySurfaces = false;
	for( int i = 0; i < meshes.Num(); i++ )
	{
		parser.ExpectTokenString( "mesh" );
		meshes[i].ParseMesh( parser, defaultPose.Num(), poseMat );
		meshes[i].surfaceNum = i;
		if( meshes[i].shader != NULL )
		{
			if( meshes[i].shader->IsOccluder() )
			{
				hasOccluderSurfaces = true;
			}
			if( meshes[i].shader->IsShadowProxy() )
			{
				hasShadowProxySurfaces = true;
			}
		}
	}

	// calculate the bounds of the model
	bounds.Clear();
	for( int i = 0; i < meshes.Num(); i++ )
	{
		idBounds meshBounds;
		meshes[i].CalculateBounds( poseMat, meshBounds );
		bounds.AddBounds( meshBounds );
	}

	BuildSurfaceSkinBounds();

	// set the timestamp for reloadmodels
	fileSystem->ReadFile( name, NULL, &timeStamp );

	common->UpdateLevelLoadPacifier();
}

void idRenderModelMD5::CreateBuffers( nvrhi::ICommandList* commandList )
{
	for( int i = 0; i < meshes.Num(); i++ )
	{
		auto& deform = *meshes[i].deformInfo;
		R_CreateDeformStaticVertices( meshes[i].deformInfo, commandList );
	}
}

void idRenderModelMD5::FreeVertexCache()
{
	idRenderModelStatic::FreeVertexCache();
	for( int i = 0; i < meshes.Num(); i++ )
	{
		if( meshes[i].deformInfo != NULL )
		{
			meshes[i].deformInfo->staticAmbientCache = 0;
			meshes[i].deformInfo->staticIndexCache = 0;
		}
	}
}

/*
==============
idRenderModelMD5::Print
==============
*/
void idRenderModelMD5::Print() const
{
	common->Printf( "%s\n", name.c_str() );
	common->Printf( "Dynamic model.\n" );
	common->Printf( "Generated smooth normals.\n" );
	common->Printf( "    verts  tris weights material\n" );
	int	totalVerts = 0;
	int	totalTris = 0;
	const idMD5Mesh* mesh = meshes.Ptr();
	for( int i = 0; i < meshes.Num(); i++, mesh++ )
	{
		totalVerts += mesh->NumVerts();
		totalTris += mesh->NumTris();
		common->Printf( "%2i: %5i %5i %s\n", i, mesh->NumVerts(), mesh->NumTris(), mesh->shader->GetName() );
	}
	common->Printf( "-----\n" );
	common->Printf( "%4i verts.\n", totalVerts );
	common->Printf( "%4i tris.\n", totalTris );
	common->Printf( "%4i joints.\n", joints.Num() );
}

/*
==============
idRenderModelMD5::List
==============
*/
void idRenderModelMD5::List() const
{
	int			i;
	const idMD5Mesh*	mesh;
	int			totalTris = 0;
	int			totalVerts = 0;

	for( mesh = meshes.Ptr(), i = 0; i < meshes.Num(); i++, mesh++ )
	{
		totalTris += mesh->numTris;
		totalVerts += mesh->NumVerts();
	}
	common->Printf( " %4ik %3i %4i %4i %s(MD5)", Memory() / 1024, meshes.Num(), totalVerts, totalTris, Name() );

	if( defaulted )
	{
		common->Printf( " (DEFAULTED)" );
	}

	common->Printf( "\n" );
}

/*
====================
idRenderModelMD5::Bounds

This calculates a rough bounds by using the joint radii without
transforming all the points
====================
*/
idBounds idRenderModelMD5::Bounds( const renderEntity_t* ent ) const
{
	if( ent == NULL )
	{
		// this is the bounds for the reference pose
		return bounds;
	}

	return ent->bounds;
}

/*
====================
idRenderModelMD5::DrawJoints
====================
*/
void idRenderModelMD5::DrawJoints( const renderEntity_t* ent, const viewDef_t* view ) const
{
	int					i;
	int					num;
	idVec3				pos;
	const idJointMat*	joint;
	const idMD5Joint*	md5Joint;
	int					parentNum;

	num = ent->numJoints;
	joint = ent->joints;
	md5Joint = joints.Ptr();
	for( i = 0; i < num; i++, joint++, md5Joint++ )
	{
		pos = ent->origin + joint->ToVec3() * ent->axis;
		if( md5Joint->parent )
		{
			parentNum = md5Joint->parent - joints.Ptr();
			common->RW()->DebugLine( colorWhite, ent->origin + ent->joints[ parentNum ].ToVec3() * ent->axis, pos );
		}

		common->RW()->DebugLine( colorRed,	pos, pos + joint->ToMat3()[ 0 ] * 2.0f * ent->axis );
		common->RW()->DebugLine( colorGreen, pos, pos + joint->ToMat3()[ 1 ] * 2.0f * ent->axis );
		common->RW()->DebugLine( colorBlue,	pos, pos + joint->ToMat3()[ 2 ] * 2.0f * ent->axis );
	}

	idBounds bounds;

	bounds.FromTransformedBounds( ent->bounds, vec3_zero, ent->axis );
	common->RW()->DebugBounds( colorMagenta, bounds, ent->origin );

	if( ( r_jointNameScale.GetFloat() != 0.0f ) && ( bounds.Expand( 128.0f ).ContainsPoint( view->renderView.vieworg - ent->origin ) ) )
	{
		idVec3	offset( 0, 0, r_jointNameOffset.GetFloat() );
		float	scale;

		scale = r_jointNameScale.GetFloat();
		joint = ent->joints;
		num = ent->numJoints;
		for( i = 0; i < num; i++, joint++ )
		{
			pos = ent->origin + joint->ToVec3() * ent->axis;
			common->RW()->DrawText( joints[ i ].name, pos + offset, scale, colorWhite, view->renderView.viewaxis, 1 );
		}
	}
}

/*
====================
TransformJoints
====================
*/
static void TransformJoints( idJointMat* __restrict outJoints, const int numJoints, const idJointMat* __restrict inJoints1, const idJointMat* __restrict inJoints2 )
{

	float* outFloats = outJoints->ToFloatPtr();
	const float* inFloats1 = inJoints1->ToFloatPtr();
	const float* inFloats2 = inJoints2->ToFloatPtr();

	assert_16_byte_aligned( outFloats );
	assert_16_byte_aligned( inFloats1 );
	assert_16_byte_aligned( inFloats2 );

#if defined(USE_INTRINSICS_SSE)

	const __m128 mask_keep_last = __m128c( _mm_set_epi32( 0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000 ) );

	for( int i = 0; i < numJoints; i += 2, inFloats1 += 2 * 12, inFloats2 += 2 * 12, outFloats += 2 * 12 )
	{
		__m128 m1a0 = _mm_load_ps( inFloats1 + 0 * 12 + 0 );
		__m128 m1b0 = _mm_load_ps( inFloats1 + 0 * 12 + 4 );
		__m128 m1c0 = _mm_load_ps( inFloats1 + 0 * 12 + 8 );
		__m128 m1a1 = _mm_load_ps( inFloats1 + 1 * 12 + 0 );
		__m128 m1b1 = _mm_load_ps( inFloats1 + 1 * 12 + 4 );
		__m128 m1c1 = _mm_load_ps( inFloats1 + 1 * 12 + 8 );

		__m128 m2a0 = _mm_load_ps( inFloats2 + 0 * 12 + 0 );
		__m128 m2b0 = _mm_load_ps( inFloats2 + 0 * 12 + 4 );
		__m128 m2c0 = _mm_load_ps( inFloats2 + 0 * 12 + 8 );
		__m128 m2a1 = _mm_load_ps( inFloats2 + 1 * 12 + 0 );
		__m128 m2b1 = _mm_load_ps( inFloats2 + 1 * 12 + 4 );
		__m128 m2c1 = _mm_load_ps( inFloats2 + 1 * 12 + 8 );

		__m128 tj0 = _mm_and_ps( m1a0, mask_keep_last );
		__m128 tk0 = _mm_and_ps( m1b0, mask_keep_last );
		__m128 tl0 = _mm_and_ps( m1c0, mask_keep_last );
		__m128 tj1 = _mm_and_ps( m1a1, mask_keep_last );
		__m128 tk1 = _mm_and_ps( m1b1, mask_keep_last );
		__m128 tl1 = _mm_and_ps( m1c1, mask_keep_last );

		__m128 ta0 = _mm_splat_ps( m1a0, 0 );
		__m128 td0 = _mm_splat_ps( m1b0, 0 );
		__m128 tg0 = _mm_splat_ps( m1c0, 0 );
		__m128 ta1 = _mm_splat_ps( m1a1, 0 );
		__m128 td1 = _mm_splat_ps( m1b1, 0 );
		__m128 tg1 = _mm_splat_ps( m1c1, 0 );

		__m128 ra0 = _mm_add_ps( tj0, _mm_mul_ps( ta0, m2a0 ) );
		__m128 rd0 = _mm_add_ps( tk0, _mm_mul_ps( td0, m2a0 ) );
		__m128 rg0 = _mm_add_ps( tl0, _mm_mul_ps( tg0, m2a0 ) );
		__m128 ra1 = _mm_add_ps( tj1, _mm_mul_ps( ta1, m2a1 ) );
		__m128 rd1 = _mm_add_ps( tk1, _mm_mul_ps( td1, m2a1 ) );
		__m128 rg1 = _mm_add_ps( tl1, _mm_mul_ps( tg1, m2a1 ) );

		__m128 tb0 = _mm_splat_ps( m1a0, 1 );
		__m128 te0 = _mm_splat_ps( m1b0, 1 );
		__m128 th0 = _mm_splat_ps( m1c0, 1 );
		__m128 tb1 = _mm_splat_ps( m1a1, 1 );
		__m128 te1 = _mm_splat_ps( m1b1, 1 );
		__m128 th1 = _mm_splat_ps( m1c1, 1 );

		__m128 rb0 = _mm_add_ps( ra0, _mm_mul_ps( tb0, m2b0 ) );
		__m128 re0 = _mm_add_ps( rd0, _mm_mul_ps( te0, m2b0 ) );
		__m128 rh0 = _mm_add_ps( rg0, _mm_mul_ps( th0, m2b0 ) );
		__m128 rb1 = _mm_add_ps( ra1, _mm_mul_ps( tb1, m2b1 ) );
		__m128 re1 = _mm_add_ps( rd1, _mm_mul_ps( te1, m2b1 ) );
		__m128 rh1 = _mm_add_ps( rg1, _mm_mul_ps( th1, m2b1 ) );

		__m128 tc0 = _mm_splat_ps( m1a0, 2 );
		__m128 tf0 = _mm_splat_ps( m1b0, 2 );
		__m128 ti0 = _mm_splat_ps( m1c0, 2 );
		__m128 tf1 = _mm_splat_ps( m1b1, 2 );
		__m128 ti1 = _mm_splat_ps( m1c1, 2 );
		__m128 tc1 = _mm_splat_ps( m1a1, 2 );

		__m128 rc0 = _mm_add_ps( rb0, _mm_mul_ps( tc0, m2c0 ) );
		__m128 rf0 = _mm_add_ps( re0, _mm_mul_ps( tf0, m2c0 ) );
		__m128 ri0 = _mm_add_ps( rh0, _mm_mul_ps( ti0, m2c0 ) );
		__m128 rc1 = _mm_add_ps( rb1, _mm_mul_ps( tc1, m2c1 ) );
		__m128 rf1 = _mm_add_ps( re1, _mm_mul_ps( tf1, m2c1 ) );
		__m128 ri1 = _mm_add_ps( rh1, _mm_mul_ps( ti1, m2c1 ) );

		_mm_store_ps( outFloats + 0 * 12 + 0, rc0 );
		_mm_store_ps( outFloats + 0 * 12 + 4, rf0 );
		_mm_store_ps( outFloats + 0 * 12 + 8, ri0 );
		_mm_store_ps( outFloats + 1 * 12 + 0, rc1 );
		_mm_store_ps( outFloats + 1 * 12 + 4, rf1 );
		_mm_store_ps( outFloats + 1 * 12 + 8, ri1 );
	}

#else

	for( int i = 0; i < numJoints; i++ )
	{
		idJointMat::Multiply( outJoints[i], inJoints1[i], inJoints2[i] );
	}

#endif
}

/*
====================
idRenderModelMD5::InstantiateDynamicModel
====================
*/
idRenderModel* idRenderModelMD5::InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel )
{
	const bool skinProfile = ( R_SkinProfileFrontendMode() > 0 );
	skinInstScope_t skinScope( skinProfile );

	if( cachedModel != NULL && !r_useCachedDynamicModels.GetBool() )
	{
		delete cachedModel;
		cachedModel = NULL;
	}

	if( purged )
	{
		common->DWarning( "model %s instantiated while purged", Name() );
		LoadModel();
	}

	if( !ent->joints )
	{
		common->Printf( "idRenderModelMD5::InstantiateDynamicModel: NULL joints on renderEntity for '%s'\n", Name() );
		delete cachedModel;
		return NULL;
	}
	else if( ent->numJoints != joints.Num() )
	{
		common->Printf( "idRenderModelMD5::InstantiateDynamicModel: renderEntity has different number of joints than model for '%s'\n", Name() );
		delete cachedModel;
		return NULL;
	}

	tr.pc.c_generateMd5++;

	idRenderModelStatic* staticModel;
	if( cachedModel != NULL )
	{
		assert( dynamic_cast<idRenderModelStatic*>( cachedModel ) != NULL );
		assert( idStr::Icmp( cachedModel->Name(), MD5_SnapshotName ) == 0 );
		staticModel = static_cast<idRenderModelStatic*>( cachedModel );
	}
	else
	{
		staticModel = new( TAG_MODEL ) idRenderModelStatic;
		staticModel->InitEmpty( MD5_SnapshotName );
	}

	staticModel->bounds.Clear();

	if( r_showSkel.GetInteger() )
	{
		if( ( view != NULL ) && ( !r_skipSuppress.GetBool() || !ent->suppressSurfaceInViewID || ( ent->suppressSurfaceInViewID != view->renderView.viewID ) ) )
		{
			// only draw the skeleton
			DrawJoints( ent, view );
		}

		if( r_showSkel.GetInteger() > 1 )
		{
			// turn off the model when showing the skeleton
			staticModel->InitEmpty( MD5_SnapshotName );
			if( unlikely( skinProfile ) )
			{
				R_SkinProfileRecordInst( SKIN_INST_MD5, 0, skinScope.Finish() );
			}
			return staticModel;
		}
	}

	// update the GPU joints array
	const int numInvertedJoints = SIMD_ROUND_JOINTS( joints.Num() );
	if( staticModel->jointsInverted == NULL )
	{
		staticModel->numInvertedJoints = numInvertedJoints;
		staticModel->jointsInverted = ( idJointMat* )Mem_ClearedAlloc( numInvertedJoints * sizeof( idJointMat ), TAG_JOINTMAT );
		staticModel->jointsInvertedBuffer = 0;
	}
	else
	{
		assert( staticModel->numInvertedJoints == numInvertedJoints );
	}

	TransformJoints( staticModel->jointsInverted, joints.Num(), ent->joints, invertedDefaultPose.Ptr() );

	// create all the surfaces
	// surfaces are looked up by id through an index table instead of the O( S^2 )
	// FindSurfaceWithId / DeleteSurfaceWithId scans. Surfaces with a negative id, and ids
	// outside the mesh range, are left alone, and the relative order of the surfaces is kept.
	// Note: never mutate shared meshes[i].surfaceNum here — parallel R_AddSingleModel jobs run
	// concurrently on the same idRenderModelMD5, and NearestJoint indexes meshes[] by surf->id directly.
	const int numMeshes = meshes.Num();
	const int numStaticSurfs = staticModel->surfaces.Num();

	// Steady-state fast path: zero allocations when every mesh already maps 1:1 and stays active
	bool fastPath = ( numStaticSurfs == numMeshes );
	for( int i = 0; fastPath && i < numMeshes; i++ )
	{
		if( staticModel->surfaces[i].id != i )
		{
			fastPath = false;
			break;
		}
		const idMaterial* shader = R_RemapShaderBySkin( meshes[i].shader, ent->customSkin, ent->customShader );
		if( !shader || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
		{
			fastPath = false;
			break;
		}
	}

	if( fastPath )
	{
		uint64 instVerts = 0;
		for( int i = 0; i < numMeshes; i++ )
		{
			modelSurface_t* surf = &staticModel->surfaces[i];
			meshes[i].UpdateSurface( ent, ent->joints, staticModel->jointsInverted, surf );
			assert( surf->geometry != NULL );	// to get around compiler warning
			instVerts += ( uint64 )surf->geometry->numVerts;
			surf->geometry->staticModelWithJoints = staticModel;
			staticModel->bounds.AddBounds( surf->geometry->bounds );
		}
		staticModel->SetHasShadowProxySurfaces( hasShadowProxySurfaces );
		if( unlikely( skinProfile ) )
		{
			R_SkinProfileRecordInst( SKIN_INST_MD5, instVerts, skinScope.Finish() );
		}
		return staticModel;
	}

	// General path (first instantiation or custom-skin visibility change): 64-entry stack arrays with
	// thread-safe R_FrameAlloc fallback (zero heap allocs / zero allocator contention in parallel jobs).
	static const int STACK_SURFS = 64;
	int surfIndexByIdStack[STACK_SURFS];
	const idMaterial* resolvedShadersStack[STACK_SURFS];
	byte keepSurfStack[STACK_SURFS];

	int* surfIndexById = ( numMeshes <= STACK_SURFS ) ? surfIndexByIdStack : ( int* )R_FrameAlloc( numMeshes * ( int )sizeof( int ), FRAME_ALLOC_UNKNOWN );
	const idMaterial** resolvedShaders = ( numMeshes <= STACK_SURFS ) ? resolvedShadersStack : ( const idMaterial** )R_FrameAlloc( numMeshes * ( int )sizeof( const idMaterial* ), FRAME_ALLOC_UNKNOWN );
	byte* keepSurf = ( numStaticSurfs <= STACK_SURFS ) ? keepSurfStack : ( byte* )R_FrameAlloc( numStaticSurfs * ( int )sizeof( byte ), FRAME_ALLOC_UNKNOWN );

	for( int i = 0; i < numMeshes; i++ )
	{
		surfIndexById[i] = -1;
		resolvedShaders[i] = NULL;
	}
	for( int s = 0; s < numStaticSurfs; s++ )
	{
		keepSurf[s] = 1;

		const int id = staticModel->surfaces[s].id;
		if( id >= 0 && id < numMeshes )
		{
			surfIndexById[id] = s;
		}
	}

	// pass 1: resolve the shaders and drop the surfaces that end up as a nodraw due to skin remapping
	bool anyDeleted = false;
	for( int i = 0; i < numMeshes; i++ )
	{
		const idMaterial* shader = R_RemapShaderBySkin( meshes[i].shader, ent->customSkin, ent->customShader );

		if( !shader || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
		{
			resolvedShaders[i] = NULL;

			if( surfIndexById[i] >= 0 )
			{
				R_FreeStaticTriSurf( staticModel->surfaces[surfIndexById[i]].geometry );
				staticModel->surfaces[surfIndexById[i]].geometry = NULL;
				keepSurf[surfIndexById[i]] = 0;
				anyDeleted = true;
			}
		}
		else
		{
			resolvedShaders[i] = shader;
		}
	}

	if( anyDeleted )
	{
		int writeIdx = 0;
		for( int s = 0; s < numStaticSurfs; s++ )
		{
			if( !keepSurf[s] )
			{
				continue;
			}
			if( writeIdx != s )
			{
				staticModel->surfaces[writeIdx] = staticModel->surfaces[s];
			}
			writeIdx++;
		}
		staticModel->surfaces.SetNum( writeIdx );

		for( int i = 0; i < numMeshes; i++ )
		{
			surfIndexById[i] = -1;
		}
		for( int s = 0; s < staticModel->surfaces.Num(); s++ )
		{
			const int id = staticModel->surfaces[s].id;
			if( id >= 0 && id < numMeshes )
			{
				surfIndexById[id] = s;
			}
		}
	}

	// pass 2: deform the surviving surfaces
	uint64 instVerts = 0;
	for( int i = 0; i < numMeshes; i++ )
	{
		if( resolvedShaders[i] == NULL )
		{
			continue;
		}

		modelSurface_t* surf;

		const int surfaceNum = surfIndexById[i];
		if( surfaceNum >= 0 )
		{
			surf = &staticModel->surfaces[surfaceNum];
		}
		else
		{
			surf = &staticModel->surfaces.Alloc();
			surf->geometry = NULL;
			surf->shader = NULL;
			surf->id = i;
		}

		meshes[i].UpdateSurface( ent, ent->joints, staticModel->jointsInverted, surf );
		assert( surf->geometry != NULL );	// to get around compiler warning
		instVerts += ( uint64 )surf->geometry->numVerts;

		// the deformation of the tangents can be deferred until each surface is added to the view
		surf->geometry->staticModelWithJoints = staticModel;

		staticModel->bounds.AddBounds( surf->geometry->bounds );
	}

	staticModel->SetHasShadowProxySurfaces( hasShadowProxySurfaces );
	if( unlikely( skinProfile ) )
	{
		R_SkinProfileRecordInst( SKIN_INST_MD5, instVerts, skinScope.Finish() );
	}
	return staticModel;
}

/*
====================
idRenderModelMD5::IsDynamicModel
====================
*/
dynamicModel_t idRenderModelMD5::IsDynamicModel() const
{
	return DM_CACHED;
}

/*
====================
idRenderModelMD5::NumJoints
====================
*/
int idRenderModelMD5::NumJoints() const
{
	return joints.Num();
}

/*
====================
idRenderModelMD5::GetJoints
====================
*/
const idMD5Joint* idRenderModelMD5::GetJoints() const
{
	return joints.Ptr();
}

/*
====================
idRenderModelMD5::GetDefaultPose
====================
*/
const idJointQuat* idRenderModelMD5::GetDefaultPose() const
{
	return defaultPose.Ptr();
}

/*
====================
idRenderModelMD5::GetJointHandle
====================
*/
jointHandle_t idRenderModelMD5::GetJointHandle( const char* name ) const
{
	const idMD5Joint* joint = joints.Ptr();
	for( int i = 0; i < joints.Num(); i++, joint++ )
	{
		if( idStr::Icmp( joint->name.c_str(), name ) == 0 )
		{
			return ( jointHandle_t )i;
		}
	}

	return INVALID_JOINT;
}

/*
=====================
idRenderModelMD5::GetJointName
=====================
*/
const char* idRenderModelMD5::GetJointName( jointHandle_t handle ) const
{
	if( ( handle < 0 ) || ( handle >= joints.Num() ) )
	{
		return "<invalid joint>";
	}

	return joints[ handle ].name;
}

/*
====================
idRenderModelMD5::NearestJoint
====================
*/
int idRenderModelMD5::NearestJoint( int surfaceNum, int a, int b, int c ) const
{
	if( surfaceNum > meshes.Num() )
	{
		common->Error( "idRenderModelMD5::NearestJoint: surfaceNum > meshes.Num()" );
	}

	// RenderWorld passes surf->id, which InstantiateDynamicModel sets to the mesh index i.
	if( surfaceNum >= 0 && surfaceNum < meshes.Num() )
	{
		return meshes[surfaceNum].NearestJoint( a, b, c );
	}
	return 0;
}

int idRenderModelMD5::NumRtSkinSurfaces() const
{
	return purged ? 0 : meshes.Num();
}

bool idRenderModelMD5::GetRtSkinSurface( int index, rtSkinSurface_t& out ) const
{
	if( purged || index < 0 || index >= meshes.Num() )
	{
		return false;
	}
	const idMD5Mesh& m = meshes[index];
	if( m.deformInfo == NULL || m.shader == NULL || m.deformInfo->verts == NULL || m.deformInfo->indexes == NULL || m.deformInfo->numOutputVerts <= 0 || m.deformInfo->numIndexes < 3 )
	{
		return false;
	}
	out.shader = m.shader;
	out.verts = m.deformInfo->verts;
	out.indexes = m.deformInfo->indexes;
	out.numVerts = m.deformInfo->numOutputVerts;
	out.numIndexes = m.deformInfo->numIndexes;
	out.ambientCache = m.deformInfo->staticAmbientCache;
	return true;
}

const idJointMat* idRenderModelMD5::GetInvertedDefaultPose() const
{
	return ( !purged && invertedDefaultPose.Num() > 0 ) ? invertedDefaultPose.Ptr() : NULL;
}

bool idRenderModelMD5::TraceSurfaceBounds( int surfaceNum, const struct renderEntity_s* ent, idBounds& outLocalBounds ) const
{
	if( purged || ent == NULL )
	{
		outLocalBounds.Clear();
		return false;
	}
	return R_ComputePosedSurfaceSkinBounds( GetSurfaceSkinBounds( surfaceNum ), ent->joints, joints.Num(), ent->numJoints, outLocalBounds );
}

int idRenderModelMD5::NumTraceSurfaces() const
{
	return purged ? 0 : meshes.Num();
}

bool idRenderModelMD5::GetTraceSurface( int surfaceNum, traceSurface_t& out ) const
{
	if( purged || surfaceNum < 0 || surfaceNum >= meshes.Num() )
	{
		return false;
	}
	const idMD5Mesh& m = meshes[surfaceNum];
	if( m.deformInfo == NULL || m.deformInfo->verts == NULL || m.deformInfo->indexes == NULL ||
		m.deformInfo->numOutputVerts <= 0 || m.deformInfo->numIndexes < 3 )
	{
		return false;
	}
	out.shader = m.shader;
	out.verts = m.deformInfo->verts;
	out.indexes = m.deformInfo->indexes;
	out.numVerts = m.deformInfo->numOutputVerts;
	out.numIndexes = m.deformInfo->numIndexes;
	out.surfaceId = surfaceNum;
	out.geometry = NULL;
	return true;
}

/*
====================
idRenderModelMD5::TouchData

models that are already loaded at level start time
will still touch their materials to make sure they
are kept loaded
====================
*/
void idRenderModelMD5::TouchData()
{
	for( int i = 0; i < meshes.Num(); i++ )
	{
		declManager->FindMaterial( meshes[i].shader->GetName() );
	}
}

/*
===================
idRenderModelMD5::PurgeModel

frees all the data, but leaves the class around for dangling references,
which can regenerate the data with LoadModel()
===================
*/
void idRenderModelMD5::PurgeModel()
{
	R_TraceSkinCache_PurgeModel( this );
	ClearMD5Data();
	idRenderModelStatic::PurgeModel();
}

/*
===================
idRenderModelMD5::Memory
===================
*/
int	idRenderModelMD5::Memory() const
{
	int total = sizeof( *this );
	total += name.DynamicMemoryUsed();
	total += declModelDefName.DynamicMemoryUsed();

	if( binarySlab.Data() != NULL )
	{
		total += ( int )binarySlab.Size();
		total += ( int )binaryDeformPoolBytes;

		const uintptr_t slabBegin = reinterpret_cast<uintptr_t>( binarySlab.Data() );
		const uintptr_t slabEnd = slabBegin + binarySlab.Size();
		for( int i = 0; i < joints.Num(); i++ )
		{
			total += joints[i].name.DynamicMemoryUsed();
		}
		for( int i = 0; i < surfaceSkinBounds.Num(); i++ )
		{
			if( surfaceSkinBounds[i].slabJoints == NULL )
			{
				total += ( int )surfaceSkinBounds[i].joints.MemoryUsed();
			}
		}
		for( int i = 0; i < meshes.Num(); i++ )
		{
			const idMD5Mesh* mesh = &meshes[i];
			if( mesh->meshJoints != NULL )
			{
				const uintptr_t mp = reinterpret_cast<uintptr_t>( mesh->meshJoints );
				if( mp < slabBegin || mp >= slabEnd )
				{
					total += mesh->numMeshJoints * sizeof( mesh->meshJoints[0] );
				}
			}
			if( mesh->deformInfo != NULL && !IsBinaryPooledDeform( mesh->deformInfo ) )
			{
				total += R_DeformInfoMemoryUsed( mesh->deformInfo );
			}
		}
		return total;
	}

	total += ( int )( joints.MemoryUsed() + defaultPose.MemoryUsed() + invertedDefaultPose.MemoryUsed() + meshes.MemoryUsed() + surfaceSkinBounds.MemoryUsed() );
	for( int i = 0; i < surfaceSkinBounds.Num(); i++ )
	{
		total += ( int )surfaceSkinBounds[i].JointsMemoryUsed();
	}

	// count up strings
	for( int i = 0; i < joints.Num(); i++ )
	{
		total += joints[i].name.DynamicMemoryUsed();
	}

	// count up meshes
	for( int i = 0; i < meshes.Num(); i++ )
	{
		const idMD5Mesh* mesh = &meshes[i];

		total += mesh->numMeshJoints * sizeof( mesh->meshJoints[0] );

		// sum up deform info
		total += sizeof( mesh->deformInfo );
		if( mesh->deformInfo != NULL )
		{
			total += R_DeformInfoMemoryUsed( mesh->deformInfo );
		}
	}
	return total;
}


// RB begin
void idRenderModelMD5::ExportOBJ( idFile* objFile, idFile* mtlFile, ID_TIME_T* _timeStamp )
{
	if( objFile == NULL || mtlFile == NULL )
	{
		common->Printf( "Failed to ExportOBJ\n" );
		return;
	}

	renderEntity_t			ent;

	memset( &ent, 0, sizeof( ent ) );

	ent.bounds.Clear();
	ent.suppressSurfaceInViewID = 0;

	ent.numJoints = NumJoints();
	if( ent.numJoints > 0 )
	{
		ent.joints = ( idJointMat* )Mem_ClearedAlloc( SIMD_ROUND_JOINTS( ent.numJoints ) * sizeof( *ent.joints ), TAG_JOINTMAT );

		SIMD_INIT_LAST_JOINT( ent.joints, ent.numJoints );

		idRenderModel* newmodel = InstantiateDynamicModel( &ent, NULL, NULL );
		newmodel->ExportOBJ( objFile, mtlFile, _timeStamp );

		Mem_Free16( ent.joints );
		ent.joints = NULL;

		delete newmodel;
	}
}
// RB end

#if !defined( DMAP ) && !defined( ID_RETAIL )

void R_AuditSkinnedSurfaceVerts( const char* modelName, int surfIdx, const idDrawVert* verts, int numVerts,
								 const idJointMat* invPose, const idJointMat* posedJoints, const idJointMat* skinMats,
								 int numJoints, const surfaceSkinBounds_t* ssb,
								 int& outVerts, int& outViolations, int& outUntrusted, int& maxLogRemaining )
{
	auto report = [&]( const char* reason, int detailA, int detailB )
	{
		outViolations++;
		if( maxLogRemaining > 0 )
		{
			maxLogRemaining--;
			common->Warning( "auditSkinnedModels: %s surf %d: %s (%d, %d)", modelName, surfIdx, reason, detailA, detailB );
		}
	};

	bool inSsb[256];
	memset( inSsb, 0, sizeof( inSsb ) );
	bool ssbValid = false;
	idBounds posedSurfaceBounds;
	posedSurfaceBounds.Clear();

	if( ssb == NULL )
	{
		report( "missing surfaceSkinBounds", surfIdx, 0 );
	}
	else if( ssb->untrusted )
	{
		outUntrusted++;
		if( maxLogRemaining > 0 )
		{
			maxLogRemaining--;
			common->Warning( "auditSkinnedModels: %s surf %d: surfaceSkinBounds marked untrusted (TSB_UNTRUSTED)", modelName, surfIdx );
		}
	}
	else
	{
		if( ssb->NumJoints() <= 0 || !std::isfinite( ssb->maxDist ) )
		{
			report( "trusted surfaceSkinBounds has empty joints or non-finite maxDist", ssb->NumJoints(), 0 );
		}
		else
		{
			ssbValid = true;
			int prevJ = -1;
			const byte* activeJoints = ssb->JointPtr();
			for( int j = 0; j < ssb->NumJoints(); j++ )
			{
				const int jIdx = activeJoints[j];
				if( jIdx <= prevJ || jIdx >= numJoints )
				{
					report( "surfaceSkinBounds joints unsorted or out of range", jIdx, numJoints );
					ssbValid = false;
					break;
				}
				inSsb[jIdx] = true;
				if( posedJoints != NULL )
				{
					posedSurfaceBounds.AddPoint( posedJoints[jIdx].GetTranslation() );
				}
				prevJ = jIdx;
			}
			if( ssbValid && posedJoints != NULL )
			{
				posedSurfaceBounds.ExpandSelf( ssb->maxDist + 1e-3f );
			}
		}
	}

	if( verts == NULL || numVerts <= 0 )
	{
		return;
	}

	for( int v = 0; v < numVerts; v++ )
	{
		outVerts++;
		const idDrawVert& dv = verts[v];

		const int wsum = dv.color2[0] + dv.color2[1] + dv.color2[2] + dv.color2[3];
		if( wsum != 255 )
		{
			report( "vertex weight sum != 255", v, wsum );
		}

		for( int k = 0; k < 3; k++ )
		{
			if( dv.color2[k] < dv.color2[k + 1] )
			{
				report( "vertex weights not descending", v, k );
				break;
			}
			if( dv.color2[k] == dv.color2[k + 1] && dv.color2[k] > 0 && dv.color[k] >= dv.color[k + 1] )
			{
				report( "equal weights not sorted ascending by unique joint index", v, k );
				break;
			}
		}

		idVec3 skinnedPos( 0.0f, 0.0f, 0.0f );
		const bool testPosed = ( ssbValid && skinMats != NULL && posedJoints != NULL );

		for( int k = 0; k < 4; k++ )
		{
			if( dv.color2[k] == 0 )
			{
				if( dv.color[k] != 0 )
				{
					report( "zero-weight lane has non-zero joint index", v, dv.color[k] );
				}
			}
			else
			{
				const int jIdx = dv.color[k];
				if( jIdx >= numJoints )
				{
					report( "active joint index out of range", v, jIdx );
				}
				else
				{
					if( ssbValid && invPose != NULL )
					{
						if( !inSsb[jIdx] )
						{
							report( "active joint missing from surfaceSkinBounds.joints", v, jIdx );
						}
						const float d = ( invPose[jIdx] * idVec4( dv.xyz.x, dv.xyz.y, dv.xyz.z, 1.0f ) ).Length();
						if( !std::isfinite( d ) || d > ssb->maxDist + 1e-3f )
						{
							report( "vertex distance exceeds surfaceSkinBounds.maxDist", v, jIdx );
						}
					}
					if( testPosed )
					{
						idVec3 jp;
						skinMats[jIdx].Transform( jp, dv.xyz );
						skinnedPos += jp * ( ( float )dv.color2[k] * ( 1.0f / 255.0f ) );
					}
				}
			}
		}

		if( testPosed && !posedSurfaceBounds.ContainsPoint( skinnedPos ) )
		{
			report( "posed CPU-skinned vertex escaped projected TraceSurfaceBounds AABB", v, surfIdx );
		}

		byte testC[4] = { dv.color[0], dv.color[1], dv.color[2], dv.color[3] };
		byte testW[4] = { dv.color2[0], dv.color2[1], dv.color2[2], dv.color2[3] };
		if( R_NormalizeSkinWeights( testC, testW, numJoints ) )
		{
			report( "R_NormalizeSkinWeights not idempotent on vertex", v, 0 );
		}

		if( ssbValid )
		{
			for( int axis = 0; axis < 3; axis++ )
			{
				if( dv.xyz[axis] < ssb->staticBounds[0][axis] - 1e-4f || dv.xyz[axis] > ssb->staticBounds[1][axis] + 1e-4f )
				{
					report( "vertex xyz outside surfaceSkinBounds.staticBounds", v, axis );
					break;
				}
			}
		}
	}
}

void idRenderModelMD5::AuditSkinnedInvariants( int& outSurfaces, int& outVerts, int& outViolations, int& outUntrusted, int& maxLogRemaining ) const
{
	if( purged || defaulted || joints.Num() <= 0 )
	{
		return;
	}

	for( int j = 0; j < defaultPose.Num(); j++ )
	{
		if( defaultPose[j].w != 0.0f )
		{
			outViolations++;
			if( maxLogRemaining > 0 )
			{
				maxLogRemaining--;
				common->Warning( "auditSkinnedModels: %s: defaultPose[%d].w != 0.0f", Name(), j );
			}
		}
	}

	if( surfaceSkinBounds.Num() != meshes.Num() )
	{
		outViolations++;
		if( maxLogRemaining > 0 )
		{
			maxLogRemaining--;
			common->Warning( "auditSkinnedModels: %s: surfaceSkinBounds.Num() (%d) != meshes.Num() (%d)", Name(), surfaceSkinBounds.Num(), meshes.Num() );
		}
	}

	const idJointMat* invPose = GetInvertedDefaultPose();
	const int numJoints = joints.Num();
	idJointMat posedJoints[256];
	idJointMat skinMats[256];
	const bool havePose = ( invPose != NULL && numJoints > 0 && numJoints <= 256 );
	if( havePose )
	{
		for( int j = 0; j < numJoints; j++ )
		{
			const float ang = 15.0f + 7.0f * ( float )j;
			const idAngles ea( ang * 0.5f, ang, ang * 0.25f );
			posedJoints[j].SetRotation( ea.ToMat3() );
			posedJoints[j].SetTranslation( idVec3( 10.0f * idMath::Sin( ( float )j ), 10.0f * idMath::Cos( ( float )j ), 5.0f * idMath::Sin( 2.0f * ( float )j ) ) );
			idJointMat::Multiply( skinMats[j], posedJoints[j], invPose[j] );
		}
	}

	for( int i = 0; i < meshes.Num(); i++ )
	{
		outSurfaces++;
		const deformInfo_t* deform = meshes[i].deformInfo;
		const idDrawVert* verts = ( deform != NULL ) ? deform->verts : NULL;
		const int numVerts = ( deform != NULL ) ? deform->numOutputVerts : 0;
		R_AuditSkinnedSurfaceVerts( Name(), i, verts, numVerts, invPose,
									havePose ? posedJoints : NULL, havePose ? skinMats : NULL,
									numJoints, GetSurfaceSkinBounds( i ),
									outVerts, outViolations, outUntrusted, maxLogRemaining );
	}
}

#endif // !defined( DMAP ) && !defined( ID_RETAIL )
