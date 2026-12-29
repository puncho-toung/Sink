/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2022 Harrie van Ginneken
Copyright (C) 2022-2026 Robert Beckebans & Unified Renderer contributors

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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include "Model_local.h"
#include "Model_gltf.h"
#include "Model_gltf_local.h"

#include <cmath>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static void ComputeNormalMatrixInverseTranspose( const idMat4& m, idMat4& outNormalMat4, float& outDet )
{
	const float a00 = m[0][0], a01 = m[0][1], a02 = m[0][2];
	const float a10 = m[1][0], a11 = m[1][1], a12 = m[1][2];
	const float a20 = m[2][0], a21 = m[2][1], a22 = m[2][2];

	const float c00 =  ( a11 * a22 - a12 * a21 );
	const float c01 = -( a10 * a22 - a12 * a20 );
	const float c02 =  ( a10 * a21 - a11 * a20 );
	const float c10 = -( a01 * a22 - a02 * a21 );
	const float c11 =  ( a00 * a22 - a02 * a20 );
	const float c12 = -( a00 * a21 - a01 * a20 );
	const float c20 =  ( a01 * a12 - a02 * a11 );
	const float c21 = -( a00 * a12 - a02 * a10 );
	const float c22 =  ( a00 * a11 - a01 * a10 );

	outDet = a00 * c00 + a01 * c01 + a02 * c02;
	float invDet = ( idMath::Fabs( outDet ) > 1e-12f ) ? ( 1.0f / outDet ) : 1.0f;

	outNormalMat4 = idMat4(
		c00 * invDet, c01 * invDet, c02 * invDet, 0.0f,
		c10 * invDet, c11 * invDet, c12 * invDet, 0.0f,
		c20 * invDet, c21 * invDet, c22 * invDet, 0.0f,
		0.0f,         0.0f,         0.0f,         1.0f );
}

static void CollectSubtreeMeshes_r( const cgltf_node* node, idList<const cgltf_node*>& outNodes )
{
	if( !node )
	{
		return;
	}
	if( node->mesh != NULL )
	{
		outNodes.AddUnique( node );
	}
	for( cgltf_size i = 0; i < node->children_count; i++ )
	{
		CollectSubtreeMeshes_r( node->children[i], outNodes );
	}
}

static bool SubtreeContainsNode( const cgltf_node* root, const cgltf_node* target )
{
	if( root == target )
	{
		return true;
	}
	for( cgltf_size i = 0; i < root->children_count; i++ )
	{
		if( SubtreeContainsNode( root->children[i], target ) )
		{
			return true;
		}
	}
	return false;
}

static const cgltf_skin* FindSkinForSubtree( const cgltf_data* data, const cgltf_node* root )
{
	for( cgltf_size i = 0; i < data->nodes_count; i++ )
	{
		const cgltf_node* n = &data->nodes[i];
		if( n->skin != NULL && ( root == NULL || SubtreeContainsNode( root, n ) ) )
		{
			return n->skin;
		}
	}
	return NULL;
}

// ============================================================================
// Mesh & Primitive Ingestion
// ============================================================================

struct gltfStagingGroup_t
{
	idList<idDrawVert, TAG_MODEL>	verts;
	idList<int, TAG_MODEL>			indexes;
	const idMaterial*				shader;
	bool							generateNormals;
	bool							hasTangents;
};

static int GetGltfStagingGroup( idList<gltfStagingGroup_t, TAG_MODEL>& groups, idHashIndex& shaderHash,
								 const idMaterial* shader, bool generateNormals, bool hasTangents, bool mergeGroups )
{
	if( mergeGroups && !shader->IsDiscrete() )
	{
		const int key = ( int )( ( uintptr_t )shader ^ ( ( uintptr_t )shader >> 16 ) );
		for( int i = shaderHash.First( key ); i != -1; i = shaderHash.Next( i ) )
		{
			if( groups[i].shader == shader
					&& groups[i].generateNormals == generateNormals
					&& groups[i].hasTangents == hasTangents )
			{
				return i;
			}
		}
		const int index = groups.Num();
		gltfStagingGroup_t& group = groups.Alloc();
		group.shader = shader;
		group.generateNormals = generateNormals;
		group.hasTangents = hasTangents;
		shaderHash.Add( key, index );
		return index;
	}

	const int index = groups.Num();
	gltfStagingGroup_t& group = groups.Alloc();
	group.shader = shader;
	group.generateNormals = generateNormals;
	group.hasTangents = hasTangents;
	return index;
}

static const cgltf_accessor* FindPrimAttribute( const cgltf_primitive* prim, cgltf_attribute_type type, cgltf_int index = 0 )
{
	for( cgltf_size i = 0; i < prim->attributes_count; i++ )
	{
		if( prim->attributes[i].type == type && prim->attributes[i].index == index )
		{
			return prim->attributes[i].data;
		}
	}
	return NULL;
}

static byte Float01ToByte( float v )
{
	if( v <= 0.0f )
	{
		return 0;
	}
	if( v >= 1.0f )
	{
		return 255;
	}
	return ( byte )idMath::Ftoi( v * 255.0f + 0.5f );
}

static void AppendCgltfPrimitiveToStaging( const char* debugModelName, const cgltf_primitive* prim, const idMat4& transform, bool isSkinned,
										   const idList<int>* skinToDoomJoint, const idList<idMat4>* skinBindDoom,
										   int fallbackJoint, int numTargetJoints,
										   idList<gltfStagingGroup_t, TAG_MODEL>& groups, idHashIndex& shaderHash,
										   bool mergeGroups,
										   int* outClampedJointRefs = NULL, int* outMaxClampedJoint = NULL )
{
	if( prim->type != cgltf_primitive_type_triangles )
	{
		common->Warning( "idRenderModelGLTF: skipping non-triangle primitive (mode %d) in '%s'", ( int )prim->type, debugModelName ? debugModelName : "" );
		return;
	}

	const cgltf_accessor* posAcc = FindPrimAttribute( prim, cgltf_attribute_type_position, 0 );
	if( posAcc == NULL || posAcc->count == 0 )
	{
		return;
	}
	if( posAcc->count > ( cgltf_size )10000000 )
	{
		common->Warning( "idRenderModelGLTF: primitive vertex count %llu exceeds limit in '%s'", ( unsigned long long )posAcc->count, debugModelName ? debugModelName : "" );
		return;
	}
	const cgltf_size rawIdxCount = ( prim->indices != NULL ) ? prim->indices->count : posAcc->count;
	if( rawIdxCount > ( cgltf_size )30000000 )
	{
		common->Warning( "idRenderModelGLTF: primitive index count %llu exceeds limit in '%s'", ( unsigned long long )rawIdxCount, debugModelName ? debugModelName : "" );
		return;
	}

	auto validAttr = [&]( const cgltf_accessor* acc ) -> const cgltf_accessor*
	{
		return ( acc != NULL && acc->count >= posAcc->count ) ? acc : NULL;
	};

	const cgltf_accessor* nrmAcc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_normal, 0 ) );
	const cgltf_accessor* uv0Acc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_texcoord, 0 ) );
	const cgltf_accessor* tanAcc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_tangent, 0 ) );
	const cgltf_accessor* colAcc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_color, 0 ) );
	const cgltf_accessor* jnt0Acc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_joints, 0 ) );
	const cgltf_accessor* wgt0Acc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_weights, 0 ) );
	const cgltf_accessor* jnt1Acc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_joints, 1 ) );
	const cgltf_accessor* wgt1Acc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_weights, 1 ) );

	const idMaterial* shader = NULL;
	if( !gltf_forceBspMeshTexture.GetBool() && prim->material != NULL && prim->material->name != NULL && prim->material->name[0] != '\0' )
	{
		shader = declManager->FindMaterial( prim->material->name );
	}
	else if( gltf_forceBspMeshTexture.GetBool() )
	{
		shader = declManager->FindMaterial( "textures/base_wall/snpanel2rust" );
	}
	else
	{
		shader = declManager->FindMaterial( "_default" );
	}

	idList<float> sparsePos, sparseNrm, sparseUv0, sparseTan, sparseCol, sparseWgt0, sparseWgt1, sparseJnt0, sparseJnt1;
	auto unpackSparse = [&]( const cgltf_accessor* acc, idList<float>& buf )
	{
		if( acc != NULL && acc->is_sparse && acc->count > 0 )
		{
			const cgltf_size comps = cgltf_num_components( acc->type );
			buf.SetNum( ( int )( acc->count * comps ) );
			if( cgltf_accessor_unpack_floats( acc, buf.Ptr(), ( cgltf_size )buf.Num() ) == 0 )
			{
				buf.Clear();
			}
		}
	};
	unpackSparse( posAcc, sparsePos );
	unpackSparse( nrmAcc, sparseNrm );
	unpackSparse( uv0Acc, sparseUv0 );
	unpackSparse( tanAcc, sparseTan );
	unpackSparse( colAcc, sparseCol );
	unpackSparse( wgt0Acc, sparseWgt0 );
	unpackSparse( wgt1Acc, sparseWgt1 );
	unpackSparse( jnt0Acc, sparseJnt0 );
	unpackSparse( jnt1Acc, sparseJnt1 );

	auto readFloatAttr = []( const cgltf_accessor* acc, const idList<float>& sparseBuf, int idx, float* out, int reqComps ) -> bool
	{
		if( acc == NULL || idx < 0 || ( cgltf_size )idx >= acc->count )
		{
			return false;
		}
		if( acc->is_sparse )
		{
			const int nc = ( int )cgltf_num_components( acc->type );
			if( sparseBuf.Num() < ( idx + 1 ) * nc )
			{
				return false;
			}
			const int copyCount = Min( reqComps, nc );
			for( int k = 0; k < copyCount; k++ )
			{
				out[k] = sparseBuf[idx * nc + k];
			}
			return true;
		}
		return cgltf_accessor_read_float( acc, ( cgltf_size )idx, out, ( cgltf_size )reqComps ) != 0;
	};

	const int numVerts = ( int )posAcc->count;

	// WP-F2: pre-scan tangent validity BEFORE GetGltfStagingGroup so tangent-bearing primitives
	// never merge with non-tangent primitives
	bool primAllTangents = ( tanAcc != NULL );
	if( primAllTangents )
	{
		for( int i = 0; i < numVerts; i++ )
		{
			float t[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			if( !readFloatAttr( tanAcc, sparseTan, i, t, 4 )
					|| !std::isfinite( t[0] ) || !std::isfinite( t[1] ) || !std::isfinite( t[2] ) || !std::isfinite( t[3] ) )
			{
				primAllTangents = false;
				break;
			}
			const float rawLenSqr = t[0] * t[0] + t[1] * t[1] + t[2] * t[2];
			if( !( rawLenSqr > 1e-16f ) )
			{
				primAllTangents = false;
				break;
			}
			if( !isSkinned )
			{
				const idVec3 tt = ( transform * idVec4( t[0], t[1], t[2], 0.0f ) ).ToVec3();
				const float transLenSqr = tt.LengthSqr();
				if( !std::isfinite( transLenSqr ) || !( transLenSqr > 1e-16f ) )
				{
					primAllTangents = false;
					break;
				}
			}
		}
	}

	const int groupNum = GetGltfStagingGroup( groups, shaderHash, shader, ( nrmAcc == NULL ), primAllTangents, mergeGroups );
	gltfStagingGroup_t& group = groups[groupNum];

	const idMat4& primRefMat = ( skinBindDoom != NULL && skinBindDoom->Num() > 0 ) ? ( *skinBindDoom )[0] : transform;
	idMat4 primNormalMat4;
	float primDet = 1.0f;
	ComputeNormalMatrixInverseTranspose( primRefMat, primNormalMat4, primDet );
	const bool flipWinding = ( primDet >= 0.0f );

	const int vertBase = group.verts.Num();
	const int needVerts = vertBase + numVerts;
	const int capVerts = group.verts.NumAllocated();
	if( needVerts > capVerts )
	{
		const int growVerts = ( capVerts > 0 && capVerts <= INT_MAX / 2 ) ? Max( needVerts, capVerts * 2 ) : needVerts;
		group.verts.Resize( growVerts );
	}
	group.verts.SetNum( needVerts );
	const int maxJointIdxLimit = ( numTargetJoints > 0 ) ? Min( 255, numTargetJoints - 1 ) : 255;
	const int safeFallbackJoint = ( numTargetJoints > 0 ) ? idMath::ClampInt( 0, maxJointIdxLimit, fallbackJoint ) : 0;

	for( int i = 0; i < numVerts; i++ )
	{
		idDrawVert& dv = group.verts[vertBase + i];
		dv.Clear();

		idMat4 vMat = transform;
		idMat4 vNormalMat4 = primNormalMat4;
		float vDet = primDet;

		if( isSkinned )
		{
			int rawSkinJoint[8] = { 0 };
			int rawDoomJoint[8] = { 0 };
			float rawWeight[8] = { 0.0f };
			int count = 0;

			auto readFour = [&]( const cgltf_accessor* jAcc, const idList<float>& sparseJ,
								 const cgltf_accessor* wAcc, const idList<float>& sparseW )
			{
				if( !jAcc || !wAcc )
				{
					return;
				}
				cgltf_uint jv[4] = { 0, 0, 0, 0 };
				float wv[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
				if( !jAcc->is_sparse )
				{
					if( !cgltf_accessor_read_uint( jAcc, ( cgltf_size )i, jv, 4 ) )
					{
						return;
					}
				}
				else
				{
					float jf[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
					if( !readFloatAttr( jAcc, sparseJ, i, jf, 4 ) )
					{
						return;
					}
					for( int k = 0; k < 4; k++ )
					{
						const float jval = ( std::isfinite( jf[k] ) && jf[k] > 0.0f ) ? Min( jf[k] + 0.5f, 65535.0f ) : 0.0f;
						jv[k] = ( cgltf_uint )jval;
					}
				}
				if( !readFloatAttr( wAcc, sparseW, i, wv, 4 ) )
				{
					return;
				}
				for( int k = 0; k < 4; k++ )
				{
					if( std::isfinite( wv[k] ) && wv[k] > 0.0f && count < 8 )
					{
						int rawS = ( int )jv[k];
						int mapped = safeFallbackJoint;
						if( skinToDoomJoint != NULL )
						{
							if( rawS >= 0 && rawS < skinToDoomJoint->Num() )
							{
								mapped = ( *skinToDoomJoint )[rawS];
							}
						}
						else
						{
							mapped = rawS;
						}
						if( mapped > 255 )
						{
							if( outClampedJointRefs != NULL )
							{
								( *outClampedJointRefs )++;
							}
							if( outMaxClampedJoint != NULL && mapped > *outMaxClampedJoint )
							{
								*outMaxClampedJoint = mapped;
							}
							mapped = maxJointIdxLimit;
						}
						if( mapped < 0 || ( numTargetJoints > 0 && mapped >= numTargetJoints ) )
						{
							mapped = safeFallbackJoint;
						}
						if( skinBindDoom != NULL && ( rawS < 0 || rawS >= skinBindDoom->Num() ) )
						{
							rawS = 0;
						}
						rawSkinJoint[count] = rawS;
						rawDoomJoint[count] = mapped;
						rawWeight[count] = wv[k];
						count++;
					}
				}
			};

			readFour( jnt0Acc, sparseJnt0, wgt0Acc, sparseWgt0 );
			readFour( jnt1Acc, sparseJnt1, wgt1Acc, sparseWgt1 );

			if( count == 0 )
			{
				dv.color[0] = ( byte )idMath::ClampInt( 0, 255, safeFallbackJoint );
				dv.color2[0] = 255;
			}
			else
			{
				// Sort descending by weight before truncating to top 4
				for( int a = 0; a < count - 1; a++ )
				{
					for( int b = a + 1; b < count; b++ )
					{
						if( rawWeight[b] > rawWeight[a] )
						{
							SwapValues( rawWeight[a], rawWeight[b] );
							SwapValues( rawDoomJoint[a], rawDoomJoint[b] );
							SwapValues( rawSkinJoint[a], rawSkinJoint[b] );
						}
					}
				}
				const int usedRaw = Min( count, 4 );
				float rawWeightSum = 0.0f;
				for( int k = 0; k < usedRaw; k++ )
				{
					rawWeightSum += rawWeight[k];
				}
				if( rawWeightSum <= 0.0f )
				{
					dv.color[0] = ( byte )idMath::ClampInt( 0, 255, safeFallbackJoint );
					dv.color2[0] = 255;
				}
				else
				{
					// Bake exact glTF bind pose matrix B_v = sum_k w_k * (globalTransform * W_joint_k * IBM_k)
					if( skinBindDoom != NULL && skinBindDoom->Num() > 0 )
					{
						const idMat4& m0 = ( *skinBindDoom )[rawSkinJoint[0]];
						const float w0 = rawWeight[0] / rawWeightSum;
						vMat = m0 * w0;
						for( int k = 1; k < usedRaw; k++ )
						{
							const float wk = rawWeight[k] / rawWeightSum;
							vMat += ( *skinBindDoom )[rawSkinJoint[k]] * wk;
						}
						vMat[3][0] = 0.0f; vMat[3][1] = 0.0f; vMat[3][2] = 0.0f; vMat[3][3] = 1.0f;
						ComputeNormalMatrixInverseTranspose( vMat, vNormalMat4, vDet );
					}

					// Merge duplicate Doom joint references for runtime skinning
					int mergedJoint[4] = { 0 };
					float mergedWeight[4] = { 0.0f };
					int mergedCount = 0;
					for( int k = 0; k < usedRaw; k++ )
					{
						bool found = false;
						for( int m = 0; m < mergedCount; m++ )
						{
							if( mergedJoint[m] == rawDoomJoint[k] )
							{
								mergedWeight[m] += rawWeight[k];
								found = true;
								break;
							}
						}
						if( !found )
						{
							mergedJoint[mergedCount] = rawDoomJoint[k];
							mergedWeight[mergedCount] = rawWeight[k];
							mergedCount++;
						}
					}

					byte finalW[4] = { 0, 0, 0, 0 };
					byte finalJ[4] = { 0, 0, 0, 0 };
					const int maxJointIdx = maxJointIdxLimit;
					for( int k = 0; k < mergedCount; k++ )
					{
						if( mergedJoint[k] > 255 )
						{
							if( outClampedJointRefs != NULL )
							{
								( *outClampedJointRefs )++;
							}
							if( outMaxClampedJoint != NULL && mergedJoint[k] > *outMaxClampedJoint )
							{
								*outMaxClampedJoint = mergedJoint[k];
							}
						}
						finalJ[k] = ( byte )idMath::ClampInt( 0, maxJointIdx, mergedJoint[k] );
						finalW[k] = idMath::Ftob( ( mergedWeight[k] / rawWeightSum ) * 255.0f );
					}
					// WP-F2: single canonical weight-sort owner after Ftob quantization
					R_NormalizeSkinWeights( finalJ, finalW, numTargetJoints );
					for( int k = 0; k < 4; k++ )
					{
						dv.color[k] = finalJ[k];
						dv.color2[k] = finalW[k];
					}
				}
			}
		}
		else
		{
			if( colAcc != NULL )
			{
				float c[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
				readFloatAttr( colAcc, sparseCol, i, c, colAcc->type == cgltf_type_vec3 ? 3 : 4 );
				dv.color[0] = Float01ToByte( c[0] );
				dv.color[1] = Float01ToByte( c[1] );
				dv.color[2] = Float01ToByte( c[2] );
				dv.color[3] = Float01ToByte( c[3] );
			}
			else
			{
				dv.SetColor( 0xFFFFFFFF );
			}
		}

		float p[3] = { 0.0f, 0.0f, 0.0f };
		readFloatAttr( posAcc, sparsePos, i, p, 3 );
		dv.xyz = vMat * idVec3( p[0], p[1], p[2] );

		if( nrmAcc != NULL )
		{
			float n[3] = { 0.0f, 0.0f, 1.0f };
			readFloatAttr( nrmAcc, sparseNrm, i, n, 3 );
			idVec3 tn = ( vNormalMat4 * idVec4( n[0], n[1], n[2], 0.0f ) ).ToVec3();
			if( tn.Normalize() == 0.0f )
			{
				tn.Set( 0.0f, 0.0f, 1.0f );
			}
			dv.SetNormal( tn );
		}

		if( uv0Acc != NULL )
		{
			float uv[2] = { 0.0f, 0.0f };
			readFloatAttr( uv0Acc, sparseUv0, i, uv, 2 );
			dv.SetTexCoord( uv[0], uv[1] );
		}

		if( primAllTangents )
		{
			float t[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
			bool wroteTangent = false;
			if( readFloatAttr( tanAcc, sparseTan, i, t, 4 ) )
			{
				idVec3 tt = ( vMat * idVec4( t[0], t[1], t[2], 0.0f ) ).ToVec3();
				if( std::isfinite( tt.x ) && std::isfinite( tt.y ) && std::isfinite( tt.z ) && tt.Normalize() > 0.0f )
				{
					dv.SetTangent( tt );
					const bool vFlipWinding = ( vDet >= 0.0f );
					dv.SetBiTangentSign( vFlipWinding ? t[3] : -t[3] );
					wroteTangent = true;
				}
			}
			if( !wroteTangent )
			{
				// Synthesize a deterministic unit tangent orthogonal to dv.GetNormal() rather than
				// mutating group.hasTangents on a merged staging group.
				const idVec3 n = dv.GetNormal();
				const idVec3 refAxis = ( idMath::Fabs( n.z ) < 0.999f ) ? idVec3( 0.0f, 0.0f, 1.0f ) : idVec3( 1.0f, 0.0f, 0.0f );
				idVec3 fallbackT = refAxis.Cross( n );
				if( fallbackT.Normalize() == 0.0f )
				{
					fallbackT.Set( 1.0f, 0.0f, 0.0f );
				}
				dv.SetTangent( fallbackT );
				dv.SetBiTangentSign( ( vDet >= 0.0f ) ? 1.0f : -1.0f );
			}
		}
	}

	const int numIndices = ( prim->indices != NULL ) ? ( int )prim->indices->count : numVerts;
	const int triCount = numIndices / 3;
	const int idxBase = group.indexes.Num();
	const int needIndexes = idxBase + triCount * 3;
	const int capIndexes = group.indexes.NumAllocated();
	if( needIndexes > capIndexes )
	{
		const int growIndexes = ( capIndexes > 0 && capIndexes <= INT_MAX / 2 ) ? Max( needIndexes, capIndexes * 2 ) : needIndexes;
		group.indexes.Resize( growIndexes );
	}
	group.indexes.SetNum( needIndexes );

	bool warnedBadIndex = false;
	for( int t = 0; t < triCount; t++ )
	{
		int i0 = ( prim->indices != NULL ) ? ( int )cgltf_accessor_read_index( prim->indices, ( cgltf_size )( t * 3 + 0 ) ) : ( t * 3 + 0 );
		int i1 = ( prim->indices != NULL ) ? ( int )cgltf_accessor_read_index( prim->indices, ( cgltf_size )( t * 3 + 1 ) ) : ( t * 3 + 1 );
		int i2 = ( prim->indices != NULL ) ? ( int )cgltf_accessor_read_index( prim->indices, ( cgltf_size )( t * 3 + 2 ) ) : ( t * 3 + 2 );

		if( ( i0 < 0 || i0 >= numVerts || i1 < 0 || i1 >= numVerts || i2 < 0 || i2 >= numVerts ) && !warnedBadIndex )
		{
			common->Warning( "idRenderModelGLTF: out-of-range triangle index in '%s' (numVerts %d)", debugModelName ? debugModelName : "", numVerts );
			warnedBadIndex = true;
		}
		if( i0 < 0 || i0 >= numVerts ) i0 = 0;
		if( i1 < 0 || i1 >= numVerts ) i1 = 0;
		if( i2 < 0 || i2 >= numVerts ) i2 = 0;

		if( flipWinding )
		{
			group.indexes[idxBase + t * 3 + 0] = vertBase + i2;
			group.indexes[idxBase + t * 3 + 1] = vertBase + i1;
			group.indexes[idxBase + t * 3 + 2] = vertBase + i0;
		}
		else
		{
			group.indexes[idxBase + t * 3 + 0] = vertBase + i0;
			group.indexes[idxBase + t * 3 + 1] = vertBase + i1;
			group.indexes[idxBase + t * 3 + 2] = vertBase + i2;
		}
	}
}

void idRenderModelGLTF::InitFromFile( const char* fileName, const idImportOptions* options )
{
	idStr savedName = name;
	if( savedName.IsEmpty() )
	{
		savedName = fileName;
	}
	const idStr savedResolvedSource = resolvedGltfSource;

	hasAnimations = false;
	rootID = -1;
	maxJointVertDist = 1.0f;
	name = savedName;
	gltfFileName = !savedResolvedSource.IsEmpty() ? savedResolvedSource : idStr( fileName );
	model_state = DM_STATIC;

	int meshID = -1;
	gltfManager::ExtractIdentifier( gltfFileName, meshID, rootName );
	StripGltfOptionsSuffix( gltfFileName );

	idImportOptions localOpts;
	const idImportOptions* useOptions = options;
	if( options != NULL )
	{
		commandLine = options->commandLine;
		declModelDefName = options->modelDefName;
		declTimeStamp = options->declSourceTimeStamp;
	}
	else if( !commandLine.IsEmpty() )
	{
		localOpts.Init( commandLine.c_str(), fileName );
		useOptions = &localOpts;
	}

	// Preserve non-asset state across PurgeModel
	idStr savedCmdLine = commandLine;
	idStr savedDeclName = declModelDefName;
	ID_TIME_T savedDeclTime = declTimeStamp;
	idStr savedGltfFileName = gltfFileName;
	idStr savedRootName = rootName;

	PurgeModel();

	name = savedName;
	resolvedGltfSource = savedResolvedSource;
	gltfFileName = savedGltfFileName;
	rootName = savedRootName;
	commandLine = savedCmdLine;
	declModelDefName = savedDeclName;
	declTimeStamp = savedDeclTime;

	cgltf_data* cdata = NULL;
	if( !LoadCgltfFromVfs( gltfFileName.c_str(), &cdata ) )
	{
		MakeDefaultModel();
		return;
	}

	if( gltfFileName.CheckExtension( ".gltf" ) )
	{
		timeStamp = ComputeSourceTimestampFromCgltf( gltfFileName.c_str(), cdata );
	}
	else
	{
		timeStamp = fileSystem->GetTimestamp( gltfFileName.c_str() );
	}

	// Locate target skin and/or root node
	const cgltf_skin* targetSkin = NULL;
	const cgltf_node* targetRootNode = NULL;
	bool explicitSubtreeFilter = false;

	if( useOptions != NULL && !useOptions->armature.IsEmpty() )
	{
		targetSkin = FindSkinByArmatureName( cdata, useOptions->armature.c_str() );
		if( targetSkin == NULL )
		{
			common->Warning( "idRenderModelGLTF::InitFromFile: armature '%s' not found in '%s'", useOptions->armature.c_str(), fileName );
		}
		else if( targetSkin->skeleton != NULL )
		{
			targetRootNode = targetSkin->skeleton;
		}
		else if( targetSkin->joints_count > 0 && targetSkin->joints[0] != NULL )
		{
			const cgltf_node* p = targetSkin->joints[0]->parent;
			if( p != NULL && p->name && idStr::Icmp( p->name, useOptions->armature.c_str() ) == 0 )
			{
				targetRootNode = p;
			}
		}
	}

	if( meshID >= 0 && ( cgltf_size )meshID < cdata->nodes_count )
	{
		targetRootNode = &cdata->nodes[meshID];
		explicitSubtreeFilter = true;
	}
	else if( !rootName.IsEmpty() )
	{
		const cgltf_node* namedRoot = FindNodeByName( cdata, rootName.c_str() );
		if( namedRoot != NULL )
		{
			targetRootNode = namedRoot;
		}
		explicitSubtreeFilter = true;
	}

	if( targetSkin == NULL )
	{
		targetSkin = FindSkinForSubtree( cdata, targetRootNode );
		if( targetSkin == NULL && targetRootNode == NULL && cdata->skins_count > 0 )
		{
			targetSkin = &cdata->skins[0];
		}
	}

	rootID = FindNodeIndex( cdata, targetRootNode );

	idList<const cgltf_node*> meshNodes;
	if( explicitSubtreeFilter )
	{
		if( targetRootNode != NULL )
		{
			CollectSubtreeMeshes_r( targetRootNode, meshNodes );
		}
	}
	else if( useOptions != NULL && !useOptions->armature.IsEmpty() && targetSkin != NULL )
	{
		if( targetRootNode != NULL )
		{
			CollectSubtreeMeshes_r( targetRootNode, meshNodes );
		}
		for( cgltf_size i = 0; i < cdata->nodes_count; i++ )
		{
			const cgltf_node* n = &cdata->nodes[i];
			if( n->mesh == NULL )
			{
				continue;
			}
			if( n->skin == targetSkin )
			{
				meshNodes.AddUnique( n );
			}
			else if( n->skin == NULL )
			{
				// Include unskinned meshes attached under any joint of targetSkin
				const cgltf_node* anc = n->parent;
				while( anc != NULL )
				{
					bool onSkin = false;
					for( cgltf_size j = 0; j < targetSkin->joints_count; j++ )
					{
						if( targetSkin->joints[j] == anc )
						{
							onSkin = true;
							break;
						}
					}
					if( onSkin )
					{
						meshNodes.AddUnique( n );
						break;
					}
					anc = anc->parent;
				}
			}
		}
	}
	else
	{
		// Unfiltered load: include all scene meshes (multi-skin + bone-parented unskinned attachments)
		const cgltf_scene* scene = cdata->scene ? cdata->scene : ( cdata->scenes_count > 0 ? &cdata->scenes[0] : NULL );
		if( scene != NULL )
		{
			for( cgltf_size i = 0; i < scene->nodes_count; i++ )
			{
				CollectSubtreeMeshes_r( scene->nodes[i], meshNodes );
			}
		}
		else
		{
			for( cgltf_size i = 0; i < cdata->nodes_count; i++ )
			{
				if( cdata->nodes[i].mesh != NULL )
				{
					meshNodes.AddUnique( &cdata->nodes[i] );
				}
			}
		}
	}

	if( meshNodes.Num() == 0 )
	{
		common->Warning( "idRenderModelGLTF::InitFromFile: no mesh nodes found in '%s'", fileName );
		cgltf_free( cdata );
		MakeDefaultModel();
		return;
	}

	idMat4 globalTransform;
	idMat3 globalRotMat;
	float globalScale = 1.0f;
	ComputeGlobalTransform( useOptions, globalTransform, globalRotMat, globalScale );
	( void )globalRotMat;
	( void )globalScale;

	idList<const cgltf_skin*> usedSkins;
	if( targetSkin != NULL )
	{
		for( int m = 0; m < meshNodes.Num(); m++ )
		{
			if( meshNodes[m]->skin == targetSkin )
			{
				usedSkins.AddUnique( targetSkin );
				break;
			}
		}
	}
	for( int m = 0; m < meshNodes.Num(); m++ )
	{
		if( meshNodes[m]->skin != NULL )
		{
			usedSkins.AddUnique( meshNodes[m]->skin );
		}
	}

	// Determine whether model is skinned / animated (only classify unskinned scenes rigid-animated if an animation targets meshNodes or their ancestors)
	bool animTargetsMeshNodes = false;
	if( usedSkins.Num() == 0 && cdata->animations_count > 0 )
	{
		auto isMeshOrAncestor = [&]( const cgltf_node* tgt ) -> bool
		{
			for( int m = 0; m < meshNodes.Num(); m++ )
			{
				const cgltf_node* cur = meshNodes[m];
				while( cur != NULL )
				{
					if( cur == tgt ) return true;
					cur = cur->parent;
				}
			}
			return false;
		};
		for( cgltf_size a = 0; a < cdata->animations_count && !animTargetsMeshNodes; a++ )
		{
			const cgltf_animation& anim = cdata->animations[a];
			for( cgltf_size c = 0; c < anim.channels_count; c++ )
			{
				if( anim.channels[c].target_node != NULL && isMeshOrAncestor( anim.channels[c].target_node ) )
				{
					animTargetsMeshNodes = true;
					break;
				}
			}
		}
	}
	hasAnimations = ( usedSkins.Num() > 0 && cdata->animations_count > 0 ) || animTargetsMeshNodes;
	const bool isRigidAnimated = ( usedSkins.Num() == 0 && animTargetsMeshNodes );
	const bool isSkinned = ( usedSkins.Num() > 0 ) || isRigidAnimated;

	// Build unified skeleton joint table across all used skins
	idList<gltfJointEntry_t> jointEntries;

	if( usedSkins.Num() > 0 )
	{
		for( int u = 0; u < usedSkins.Num(); u++ )
		{
			const cgltf_skin* sk = usedSkins[u];
			for( cgltf_size s = 0; s < sk->joints_count; s++ )
			{
				const cgltf_node* jn = sk->joints[s];
				bool exists = false;
				for( int e = 0; e < jointEntries.Num(); e++ )
				{
					if( jointEntries[e].node == jn )
					{
						exists = true;
						break;
					}
				}
				if( !exists )
				{
					gltfJointEntry_t je;
					je.node = jn;
					je.skinJointIdx = jointEntries.Num();
					je.name = ( jn && jn->name && jn->name[0] ) ? jn->name : va( "joint_%d", jointEntries.Num() );
					je.sourceNodeName = je.name;
					je.parentIdx = -1;
					jointEntries.Append( je );
				}
			}
		}

		const int mergedJointCount = jointEntries.Num();
		for( int s = 0; s < mergedJointCount; s++ )
		{
			const cgltf_node* pNode = jointEntries[s].node ? jointEntries[s].node->parent : NULL;
			while( pNode != NULL )
			{
				int pIdx = -1;
				for( int k = 0; k < mergedJointCount; k++ )
				{
					if( jointEntries[k].node == pNode )
					{
						pIdx = k;
						break;
					}
				}
				if( pIdx >= 0 )
				{
					jointEntries[s].parentIdx = pIdx;
					break;
				}
				pNode = pNode->parent;
			}
		}

		// Ensure parent-before-child ordering
		TopologicalSortJoints( jointEntries );

		if( useOptions != NULL )
		{
			if( useOptions->keepjoints.Num() > 0 && !MatchesKeepList( cdata, useOptions->keepjoints, jointEntries ) )
			{
				common->Warning( "idRenderModelGLTF::InitFromFile: keepjoints matched no joints in '%s'", fileName );
				cgltf_free( cdata );
				MakeDefaultModel();
				return;
			}
			if( useOptions->addOrigin && jointEntries.Num() > 0 && idStr::Icmp( jointEntries[0].name.c_str(), "origin" ) != 0 )
			{
				gltfJointEntry_t orig;
				orig.name = "origin";
				orig.sourceNodeName = "origin";
				// Parent of root joint (usually Blender Armature node) represents the armature origin
				const cgltf_node* armParent = jointEntries[0].node ? jointEntries[0].node->parent : NULL;
				orig.node = armParent;
				orig.parentIdx = -1;
				orig.skinJointIdx = -1;

				for( int j = 0; j < jointEntries.Num(); j++ )
				{
					jointEntries[j].parentIdx = ( jointEntries[j].parentIdx < 0 ) ? 0 : ( jointEntries[j].parentIdx + 1 );
				}
				jointEntries.Insert( orig, 0 );
			}
			if( useOptions->remapjoints.Num() > 0 )
			{
				for( int r = 0; r < useOptions->remapjoints.Num(); r++ )
				{
					int childIdx = -1, parIdx = -1;
					for( int j = 0; j < jointEntries.Num(); j++ )
					{
						if( idStr::Icmp( jointEntries[j].name.c_str(), useOptions->remapjoints[r].from.c_str() ) == 0 )
						{
							childIdx = j;
						}
						if( idStr::Icmp( jointEntries[j].name.c_str(), useOptions->remapjoints[r].to.c_str() ) == 0 )
						{
							parIdx = j;
						}
					}
					if( childIdx >= 0 && parIdx >= 0 && childIdx != parIdx )
					{
						jointEntries[childIdx].parentIdx = parIdx;
					}
				}
				TopologicalSortJoints( jointEntries );
			}
			if( useOptions->renamejoints.Num() > 0 )
			{
				for( int r = 0; r < useOptions->renamejoints.Num(); r++ )
				{
					for( int j = 0; j < jointEntries.Num(); j++ )
					{
						if( idStr::Icmp( jointEntries[j].name.c_str(), useOptions->renamejoints[r].from.c_str() ) == 0 )
						{
							jointEntries[j].name = useOptions->renamejoints[r].to;
						}
					}
				}
			}
		}

		// Ensure single root (join extra roots under joint 0)
		for( int j = 1; j < jointEntries.Num(); j++ )
		{
			if( jointEntries[j].parentIdx < 0 )
			{
				jointEntries[j].parentIdx = 0;
			}
		}
	}
	else if( isRigidAnimated )
	{
		// Assign one joint per animated mesh node
		for( int m = 0; m < meshNodes.Num(); m++ )
		{
			const cgltf_node* mn = meshNodes[m];
			gltfJointEntry_t entry;
			entry.node = mn;
			entry.name = ( mn->name && mn->name[0] ) ? mn->name : va( "mesh_%d", m );
			entry.sourceNodeName = entry.name;
			entry.parentIdx = ( m == 0 ) ? -1 : 0;
			entry.skinJointIdx = -1;
			jointEntries.Append( entry );
		}
	}

	const int numJoints = jointEntries.Num();
	if( numJoints > 256 )
	{
		cgltf_free( cdata );
		common->Warning( "idRenderModelGLTF::InitFromFile: '%s' has %d joints (max 256)", fileName, numJoints );
		MakeDefaultModel();
		return;
	}

	// Build md5joints, defaultPose, invertedDefaultPose
	if( numJoints > 0 )
	{
		md5joints.SetGranularity( 1 );
		md5joints.SetNum( numJoints );
		defaultPose.SetGranularity( 1 );
		defaultPose.SetNum( numJoints );

		for( int j = 0; j < numJoints; j++ )
		{
			md5joints[j].name = jointEntries[j].name;
			md5joints[j].parent = ( jointEntries[j].parentIdx >= 0 ) ? &md5joints[jointEntries[j].parentIdx] : NULL;
		}

		idTempArray<idJointMat> poseMat( numJoints );
		invertedDefaultPose.SetNum( SIMD_ROUND_JOINTS( numJoints ) );

		int scaledJoint = -1;
		float scaledBy = 1.0f, scaledWorst = 0.0f;
		for( int j = 0; j < numJoints; j++ )
		{
			idMat4 nodeWorld = mat4_identity;
			if( jointEntries[j].node != NULL )
			{
				cgltf_float wm[16];
				cgltf_node_transform_world( jointEntries[j].node, wm );
				nodeWorld = ColumnMajorToIdMat4( wm );
			}
			float jointScale;
			const float deviation = GltfScaleDeviation( nodeWorld, jointScale );
			if( deviation > GLTF_SCALE_WARN_EPSILON && deviation > scaledWorst )
			{
				scaledWorst = deviation;
				scaledBy = jointScale;
				scaledJoint = j;
			}
			const idMat4 doomWorld = globalTransform * nodeWorld;
			poseMat[j] = OrthonormalizeToRigidJointMat( doomWorld );

			if( jointEntries[j].parentIdx < 0 )
			{
				defaultPose[j] = poseMat[j].ToJointQuat();
			}
			else
			{
				idJointMat localMat = poseMat[j];
				localMat /= poseMat[jointEntries[j].parentIdx];
				defaultPose[j] = localMat.ToJointQuat();
			}
			defaultPose[j].q = CanonicalizePositiveW( defaultPose[j].q );
			defaultPose[j].w = 0.0f;

			// Exact rigid inverse of poseMat[j]; vertex positions already bake globalTransform * W_joint * IBM
			invertedDefaultPose[j] = poseMat[j];
			invertedDefaultPose[j].Invert();
		}
		SIMD_INIT_LAST_JOINT( invertedDefaultPose.Ptr(), numJoints );
		if( scaledJoint >= 0 )
		{
			common->Warning( "idRenderModelGLTF: '%s': joint '%s' is scaled by %.3f in the rest pose; md5 joints are rigid, so the scale is dropped",
							 fileName, jointEntries[scaledJoint].name.c_str(), scaledBy );
		}
	}

	// Build per-skin joint remap and exact Doom bind-pose skinning matrices
	idList< idList<int> > skinToDoomJoints;
	idList< idList<idMat4> > skinBindDooms;
	idList< idList<idMat4> > skinIbms;
	if( usedSkins.Num() > 0 && numJoints > 0 )
	{
		skinToDoomJoints.SetNum( usedSkins.Num() );
		skinBindDooms.SetNum( usedSkins.Num() );
		skinIbms.SetNum( usedSkins.Num() );
		for( int u = 0; u < usedSkins.Num(); u++ )
		{
			const cgltf_skin* sk = usedSkins[u];
			const int skJoints = ( int )sk->joints_count;
			skinToDoomJoints[u].SetNum( skJoints );
			skinBindDooms[u].SetNum( skJoints );
			skinIbms[u].SetNum( skJoints );

			idList<float> sparseIbm;
			if( sk->inverse_bind_matrices != NULL && sk->inverse_bind_matrices->is_sparse && sk->inverse_bind_matrices->count > 0 )
			{
				sparseIbm.SetNum( ( int )( sk->inverse_bind_matrices->count * 16 ) );
				if( cgltf_accessor_unpack_floats( sk->inverse_bind_matrices, sparseIbm.Ptr(), ( cgltf_size )sparseIbm.Num() ) == 0 )
				{
					sparseIbm.Clear();
				}
			}

			for( int s = 0; s < skJoints; s++ )
			{
				int doomIdx = -1;
				for( int j = 0; j < numJoints; j++ )
				{
					if( jointEntries[j].node == sk->joints[s] )
					{
						doomIdx = j;
						break;
					}
				}
				if( doomIdx < 0 )
				{
					const cgltf_node* anc = sk->joints[s] ? sk->joints[s]->parent : NULL;
					while( anc != NULL && doomIdx < 0 )
					{
						for( int j = 0; j < numJoints; j++ )
						{
							if( jointEntries[j].node == anc )
							{
								doomIdx = j;
								break;
							}
						}
						anc = anc->parent;
					}
				}
				skinToDoomJoints[u][s] = ( doomIdx >= 0 ) ? doomIdx : 0;

				idMat4 jWorld = mat4_identity;
				if( sk->joints[s] != NULL )
				{
					cgltf_float wm[16];
					cgltf_node_transform_world( sk->joints[s], wm );
					jWorld = ColumnMajorToIdMat4( wm );
				}
				idMat4 ibm = mat4_identity;
				if( sk->inverse_bind_matrices != NULL && ( cgltf_size )s < sk->inverse_bind_matrices->count )
				{
					if( sk->inverse_bind_matrices->is_sparse )
					{
						if( sparseIbm.Num() >= ( s + 1 ) * 16 )
						{
							ibm = ColumnMajorToIdMat4( &sparseIbm[s * 16] );
						}
					}
					else
					{
						cgltf_float ibm16[16];
						if( cgltf_accessor_read_float( sk->inverse_bind_matrices, ( cgltf_size )s, ibm16, 16 ) )
						{
							ibm = ColumnMajorToIdMat4( ibm16 );
						}
					}
				}
				skinBindDooms[u][s] = globalTransform * jWorld * ibm;
				skinIbms[u][s] = ibm;
			}
		}

		// A joint a skin names is bound by that skin's inverse bind matrix, not by its rest pose: the rest pose ( the
		// default pose above ) need not be the bind pose. Its inverted default pose becomes the first such skin's IBM in the
		// engine's space, S * IBM * G^-1 ( S the uniform import scale, which the rigid joint transforms leave out ), and
		// that skin's vertices are taken as stored, G * v; a later skin naming the joint with another IBM is baked against
		// the first, G * IBM_first^-1 * IBM. Skinning is then G * sum_j w_j * anim_j * IBM_j * v for every pose, as glTF
		// defines it; with the rest pose as the bind pose this is what the rest-pose baking gave. Joints no skin names
		// directly ( the origin, ancestors ) keep the rest-pose binding
		idList<int> refSkin;
		idList<int> refSkinJoint;
		refSkin.SetNum( numJoints );
		refSkinJoint.SetNum( numJoints );
		for( int j = 0; j < numJoints; j++ )
		{
			refSkin[j] = -1;
			refSkinJoint[j] = -1;
		}
		idMat4 importScale( mat4_identity );
		importScale[0][0] = globalScale;
		importScale[1][1] = globalScale;
		importScale[2][2] = globalScale;
		const idMat4 globalInverse = globalTransform.Inverse();
		for( int u = 0; u < usedSkins.Num(); u++ )
		{
			const cgltf_skin* sk = usedSkins[u];
			for( int s = 0; s < ( int )sk->joints_count; s++ )
			{
				const int j = skinToDoomJoints[u][s];
				if( j < 0 || j >= numJoints || jointEntries[j].node != sk->joints[s] )
				{
					continue;
				}
				if( refSkin[j] < 0 )
				{
					refSkin[j] = u;
					refSkinJoint[j] = s;
					const idMat4 inverted = importScale * skinIbms[u][s] * globalInverse;
					float* d = invertedDefaultPose[j].ToFloatPtr();
					for( int r = 0; r < 3; r++ )
					{
						for( int c = 0; c < 4; c++ )
						{
							d[r * 4 + c] = inverted[r][c];
						}
					}
					skinBindDooms[u][s] = globalTransform;
				}
				else
				{
					skinBindDooms[u][s] = globalTransform * skinIbms[refSkin[j]][refSkinJoint[j]].Inverse() * skinIbms[u][s];
				}
			}
		}
		SIMD_INIT_LAST_JOINT( invertedDefaultPose.Ptr(), numJoints );
	}

	model_state = ( numJoints > 0 ) ? DM_CACHED : DM_STATIC;

	// Extract geometry primitives into staging groups
	idList<gltfStagingGroup_t, TAG_MODEL> groups;
	idHashIndex shaderHash( 1024, Max( 1, meshNodes.Num() ) );
	const bool mergeGroups = ( model_state == DM_STATIC ) ? r_mergeModelSurfaces.GetBool() : r_gltfMergeSkinnedSurfaces.GetBool();

	float unusedExtraFps = 0.0f;
	int unusedExtraFrames = 0;
	bool legacyDoomTangents = false;
	ParseClipExtrasFromJson( cdata, NULL, unusedExtraFps, unusedExtraFrames, &legacyDoomTangents );
	const bool useMikktspace = ( useOptions != NULL && useOptions->noMikktspace ) ? false : !legacyDoomTangents;

	const bool effectiveSkinned = isSkinned && ( numJoints > 0 );
	int maxSkinJointCount = 0;
	for( int u = 0; u < usedSkins.Num(); u++ )
	{
		if( usedSkins[u] != NULL && ( int )usedSkins[u]->joints_count > maxSkinJointCount )
		{
			maxSkinJointCount = ( int )usedSkins[u]->joints_count;
		}
	}
	if( maxSkinJointCount > 256 )
	{
		common->Warning( "idRenderModelGLTF: '%s': skin has %d joints (>256 uint8 joint-index limit); vertex joint indices are remapped/clamped to [0..%d]",
						 fileName, maxSkinJointCount, Max( 0, Min( 255, numJoints - 1 ) ) );
	}
	int clampedJointRefs = 0;
	int maxClampedJoint = 0;
	for( int m = 0; m < meshNodes.Num(); m++ )
	{
		const cgltf_node* mn = meshNodes[m];
		if( mn->mesh == NULL )
		{
			continue;
		}

		idMat4 primTransform = globalTransform;
		if( mn->skin == NULL || !effectiveSkinned )
		{
			cgltf_float wm[16];
			cgltf_node_transform_world( mn, wm );
			primTransform = globalTransform * ColumnMajorToIdMat4( wm );
		}

		int fallbackJoint = 0;
		if( effectiveSkinned )
		{
			const cgltf_node* anc = mn;
			while( anc != NULL )
			{
				bool found = false;
				for( int j = 0; j < numJoints; j++ )
				{
					if( jointEntries[j].node == anc )
					{
						fallbackJoint = j;
						found = true;
						break;
					}
				}
				if( found )
				{
					break;
				}
				anc = anc->parent;
			}
		}

		const idList<int>* useSkinRemap = NULL;
		const idList<idMat4>* useSkinBind = NULL;
		if( mn->skin != NULL && effectiveSkinned )
		{
			for( int u = 0; u < usedSkins.Num(); u++ )
			{
				if( usedSkins[u] == mn->skin )
				{
					useSkinRemap = &skinToDoomJoints[u];
					useSkinBind = &skinBindDooms[u];
					break;
				}
			}
		}

		for( cgltf_size p = 0; p < mn->mesh->primitives_count; p++ )
		{
			AppendCgltfPrimitiveToStaging(
				fileName,
				&mn->mesh->primitives[p],
				primTransform,
				effectiveSkinned,
				useSkinRemap,
				useSkinBind,
				fallbackJoint,
				numJoints,
				groups,
				shaderHash,
				mergeGroups,
				&clampedJointRefs,
				&maxClampedJoint );
		}
	}
	if( clampedJointRefs > 0 )
	{
		common->Warning( "idRenderModelGLTF: '%s': %d vertex joint indices exceeded 255 (max %d) and were clamped to avoid uint8 wraparound",
						 fileName, clampedJointRefs, maxClampedJoint );
	}

	int nextSurfId = this->NumSurfaces();
	for( int i = 0; i < groups.Num(); i++ )
	{
		gltfStagingGroup_t& g = groups[i];
		const bool preserveAuthoredTangents = g.hasTangents && !g.generateNormals && !g.shader->UseUnsmoothedTangents();
		const bool stagingFastLoad = fastLoad || preserveAuthoredTangents;
		const bool skipMirrored = R_DeformSkipsMirroredVertSplit( g.shader );
		const int prevSurfCount = surfaces.Num();
		R_FinalizeStagingTrianglesToChunks( g.verts, g.indexes, g.generateNormals, g.shader->UseUnsmoothedTangents(),
											useMikktspace || g.shader->UseMikkTSpace(), stagingFastLoad, g.shader, this, nextSurfId,
											skipMirrored );
		if( preserveAuthoredTangents && !fastLoad )
		{
			const int preBackSurfCount = surfaces.Num();
			for( int sIdx = prevSurfCount; sIdx < preBackSurfCount; sIdx++ )
			{
				srfTriangles_t* tri = surfaces[sIdx].geometry;
				if( tri != NULL && !tri->tangentsCalculated )
				{
					if( g.shader != NULL && g.shader->ShouldCreateBackSides() )
					{
						srfTriangles_t* backTri = R_CopyStaticTriSurf( tri );
						R_ReverseTriangles( backTri );
						for( int v = 0; v < backTri->numVerts; v++ )
						{
							backTri->verts[v].SetBiTangentSign( -backTri->verts[v].GetBiTangentSign() );
						}
						R_RangeCheckIndexes( backTri );
						R_CreateSilIndexes( backTri );
						R_RemoveDegenerateTriangles( backTri );
						if( backTri->numIndexes == 0 )
						{
							R_FreeStaticTriSurf( backTri );
						}
						else
						{
							R_CreateDupVerts( backTri );
							R_BoundTriSurf( backTri );
							backTri->tangentsCalculated = true;
							backTri->isAutoChunked = tri->isAutoChunked;
							modelSurface_t backSurf;
							backSurf.id = nextSurfId++;
							backSurf.shader = g.shader;
							backSurf.geometry = backTri;
							AddSurface( backSurf );
						}
					}
					R_RangeCheckIndexes( tri );
					R_CreateSilIndexes( tri );
					R_RemoveDegenerateTriangles( tri );
					if( tri->numIndexes == 0 )
					{
						R_FreeStaticTriSurf( tri );
						surfaces[sIdx].geometry = NULL;
					}
					else
					{
						R_CreateDupVerts( tri );
						R_BoundTriSurf( tri );
						tri->tangentsCalculated = true;
					}
				}
			}
		}
	}

	// Compact any all-degenerate surfaces dropped by R_RemoveDegenerateTriangles so surf->id == index holds strictly
	{
		int writeIdx = 0;
		for( int s = 0; s < surfaces.Num(); s++ )
		{
			if( surfaces[s].geometry != NULL )
			{
				if( writeIdx != s )
				{
					surfaces[writeIdx] = surfaces[s];
				}
				surfaces[writeIdx].id = writeIdx;
				writeIdx++;
			}
		}
		if( writeIdx != surfaces.Num() )
		{
			surfaces.SetNum( writeIdx );
		}
	}

	if( surfaces.Num() <= 0 )
	{
		common->Warning( "idRenderModelGLTF::InitFromFile: failed to build surfaces for '%s'", name.c_str() );
		cgltf_free( cdata );
		MakeDefaultModel();
		return;
	}

	FinishSurfaces( useMikktspace );

	// Compute accurate maxJointVertDist for skinned/rigged culling & SSR bounds
	if( numJoints > 0 )
	{
		BuildSurfaceSkinBounds();

		float computedMaxDist = 0.0f;
		for( int s = 0; s < surfaces.Num(); s++ )
		{
			if( s < surfaceSkinBounds.Num() && !surfaceSkinBounds[s].untrusted )
			{
				if( std::isfinite( surfaceSkinBounds[s].maxDist ) && surfaceSkinBounds[s].maxDist > computedMaxDist )
				{
					computedMaxDist = surfaceSkinBounds[s].maxDist;
				}
				continue;
			}

			const srfTriangles_t* tri = surfaces[s].geometry;
			if( !tri || !tri->verts )
			{
				continue;
			}
			for( int v = 0; v < tri->numVerts; v++ )
			{
				const idDrawVert& dv = tri->verts[v];
				for( int k = 0; k < 4; k++ )
				{
					if( dv.color2[k] > 0 && dv.color[k] < numJoints )
					{
						// the vertex in its joint's space, which the joint's motion keeps ( the bind pose: where it is not the rest
						// pose, the distance to the rest-pose joint would be another one )
						const float d = ( invertedDefaultPose[dv.color[k]] * idVec4( dv.xyz.x, dv.xyz.y, dv.xyz.z, 1.0f ) ).Length();
						if( std::isfinite( d ) && d > computedMaxDist )
						{
							computedMaxDist = d;
						}
					}
				}
			}
		}
		maxJointVertDist = Max( 1.0f, computedMaxDist + 0.5f );
	}

	cgltf_free( cdata );
	purged = false;
	common->UpdateLevelLoadPacifier();
}
