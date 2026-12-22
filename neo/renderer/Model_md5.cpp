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
{
}

/*
====================
idRenderModelMD5::~idRenderModelMD5
====================
*/
idRenderModelMD5::~idRenderModelMD5()
{
	// Clear MD5-specific allocations only; ~idRenderModelStatic() calls idRenderModelStatic::PurgeModel() once.
	ClearMD5Data();
}

void idRenderModelMD5::ClearMD5Data()
{
	sharesRigWithBase = false;
	joints.Clear();
	defaultPose.Clear();
	invertedDefaultPose.Clear();
	meshes.Clear();
	surfaceSkinBounds.Clear();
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

/*
========================
idRenderModelMD5::LoadBinaryModel
========================
*/
bool idRenderModelMD5::LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp )
{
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

	if( !idRenderModelStatic::LoadBinaryModel( file, sourceTimeStamp, declSourceTimeStamp ) )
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

	// WP-F2 Contract 3.2: zero-I/O layer/pack check (never call FindFile, which destroys Prefetch_Take buffers).
	// Reject loose v106 caches when a live .md5mesh source exists, while preserving read-only retail .resources fallback.
	const idStr& srcName = ( !before.name.IsEmpty() && before.name.Icmp( "<undefined>" ) != 0 ) ? before.name : name;
	const int sourceLayer = ( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP && !srcName.IsEmpty() ) ? fileSystem->GetFileLayer( srcName.c_str() ) : -1;
	const char* cacheName = file->GetName();
	const int cacheLayer = ( cacheName != NULL && cacheName[0] != '\0' ) ? fileSystem->GetFileLayer( cacheName ) : -1;
	idResourceCacheEntry rc;
	const bool inResource = ( cacheLayer >= 0 ) && fileSystem->UsingResourceFiles()
		&& fileSystem->GetResourceCacheEntry( cacheName, rc, cacheLayer );
	const bool preferPacked = fileSystem->InProductionMode()
		|| ( inResource && cvarSystem->GetCVarInteger( "fs_resourceLoadPriority" ) == 1 && sourceLayer <= cacheLayer );
	if( isV106 && sourceLayer >= 0 && !preferPacked )
	{
		refuse();
		return false;
	}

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
idRenderModelMD5::WriteBinaryModel
========================
*/
void idRenderModelMD5::WriteBinaryModel( idFile* file, ID_TIME_T* _timeStamp ) const
{

	idRenderModelStatic::WriteBinaryModel( file );

	if( file == NULL )
	{
		return;
	}

	file->WriteBig( MD5B_MAGIC );

	file->WriteBig( joints.Num() );
	for( int i = 0; i < joints.Num(); i++ )
	{
		file->WriteString( joints[i].name );
		int offset = -1;
		if( joints[i].parent != NULL )
		{
			offset = joints[i].parent - joints.Ptr();
		}
		file->WriteBig( offset );
	}

	file->WriteBig( defaultPose.Num() );
	for( int i = 0; i < defaultPose.Num(); i++ )
	{
		file->WriteBig( defaultPose[i].q.x );
		file->WriteBig( defaultPose[i].q.y );
		file->WriteBig( defaultPose[i].q.z );
		file->WriteBig( defaultPose[i].q.w );
		file->WriteVec3( defaultPose[i].t );
	}

	file->WriteBig( invertedDefaultPose.Num() );
	for( int i = 0; i < invertedDefaultPose.Num(); i++ )
	{
		file->WriteBigArray( invertedDefaultPose[ i ].ToFloatPtr(), JOINTMAT_TYPESIZE );
	}

	file->WriteBig( meshes.Num() );
	for( int i = 0; i < meshes.Num(); i++ )
	{

		if( meshes[i].shader != NULL && meshes[i].shader->GetName() != NULL )
		{
			file->WriteString( meshes[i].shader->GetName() );
		}
		else
		{
			file->WriteString( "" );
		}

		file->WriteBig( meshes[i].numVerts );
		file->WriteBig( meshes[i].numTris );

		file->WriteBig( meshes[i].numMeshJoints );
		file->WriteBigArray( meshes[i].meshJoints, meshes[i].numMeshJoints );
		file->WriteBig( meshes[i].maxJointVertDist );

		deformInfo_t& deform = *meshes[i].deformInfo;

		file->WriteBig( deform.numSourceVerts );
		file->WriteBig( deform.numOutputVerts );
		file->WriteBig( deform.numIndexes );
		file->WriteBig( deform.numMirroredVerts );
		file->WriteBig( deform.numDupVerts );
		int silDummy = 0;
		file->WriteBig( silDummy ); // deform.numSilEdges

		if( deform.numOutputVerts > 0 )
		{
			file->WriteBigArray( deform.verts, deform.numOutputVerts );
		}

		if( deform.numIndexes > 0 )
		{
			file->WriteBigArray( deform.indexes, deform.numIndexes );
			file->WriteBigArray( deform.silIndexes, deform.numIndexes );
		}

		if( deform.numMirroredVerts > 0 )
		{
			file->WriteBigArray( deform.mirroredVerts, deform.numMirroredVerts );
		}

		if( deform.numDupVerts > 0 )
		{
			file->WriteBigArray( deform.dupVerts, deform.numDupVerts * 2 );
		}

		file->WriteBig( meshes[i].surfaceNum );
	}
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
	return true;
}

const idJointMat* idRenderModelMD5::GetInvertedDefaultPose() const
{
	return ( !purged && invertedDefaultPose.Num() > 0 ) ? invertedDefaultPose.Ptr() : NULL;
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
	idRenderModelStatic::PurgeModel();
	ClearMD5Data();
}

/*
===================
idRenderModelMD5::Memory
===================
*/
int	idRenderModelMD5::Memory() const
{
	int total = sizeof( *this );
	total += ( int )( joints.MemoryUsed() + defaultPose.MemoryUsed() + invertedDefaultPose.MemoryUsed() + meshes.MemoryUsed() + surfaceSkinBounds.MemoryUsed() );
	for( int i = 0; i < surfaceSkinBounds.Num(); i++ )
	{
		total += ( int )surfaceSkinBounds[i].joints.MemoryUsed();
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
		total += R_DeformInfoMemoryUsed( mesh->deformInfo );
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
		if( ssb->joints.Num() <= 0 || !std::isfinite( ssb->maxDist ) )
		{
			report( "trusted surfaceSkinBounds has empty joints or non-finite maxDist", ssb->joints.Num(), 0 );
		}
		else
		{
			ssbValid = true;
			int prevJ = -1;
			for( int j = 0; j < ssb->joints.Num(); j++ )
			{
				const int jIdx = ssb->joints[j];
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
