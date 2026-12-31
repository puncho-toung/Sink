/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2024-2026 Robert Beckebans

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

#include "CollisionModel_ubc_local.h"
#include "CollisionModel_share.h"
#include "../framework/BinaryContainer.h"
#include "../idlib/hashing/FNV64.h"

#include <climits>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

idCVar cm_writeBinary( "cm_writeBinary", "0", CVAR_SYSTEM | CVAR_BOOL,
					   "WP-BC1: 0 = write canonical ASCII .cm + UBC1 generated/*.bcm (default until Gate BC-FLOAT); 1 = write direct UBC1 CMBF v2 binary .cm" );
idCVar cm_binaryVerify( "cm_binaryVerify", "0", CVAR_SYSTEM | CVAR_BOOL,
						"WP-BC1: verify written UBC1 collision containers against in-memory models" );

namespace
{

static constexpr uint32_t CM_UBC_MAX_BRUSH_PLANES    = ( uint32_t )CM_MAX_BRUSH_PLANES;
static constexpr int      CM_UBC_CORE_SECTION_COUNT  = 12;
static constexpr int      CM_UBC_KNOWN_SECTION_COUNT = 13;

enum cmUbcSectionId_t
{
	SEC_MODL = 0,
	SEC_STRT,
	SEC_MATS,
	SEC_VERT,
	SEC_EDGE,
	SEC_POLY,
	SEC_PEDG,
	SEC_BRSH,
	SEC_BPLN,
	SEC_NODE,
	SEC_PREF,
	SEC_BREF
};

static const char* const kCmUbcCoreFourCCs[ CM_UBC_CORE_SECTION_COUNT ] =
{
	"MODL", "STRT", "MATS", "VERT", "EDGE", "POLY",
	"PEDG", "BRSH", "BPLN", "NODE", "PREF", "BREF"
};

static const char* const kCmUbcKnownFourCCs[ CM_UBC_KNOWN_SECTION_COUNT ] =
{
	"MODL", "STRT", "MATS", "VERT", "EDGE", "POLY",
	"PEDG", "BRSH", "BPLN", "NODE", "PREF", "BREF",
	CM_UBC_SEC_CMSH
};

void SetErrorFmt( idStr* outError, const char* fmt, ... )
{
	if( outError == NULL )
	{
		return;
	}
	char buf[ 512 ];
	va_list args;
	va_start( args, fmt );
	idStr::vsnPrintf( buf, sizeof( buf ), fmt, args );
	va_end( args );
	buf[ sizeof( buf ) - 1 ] = '\0';
	*outError = buf;
}

bool ValidateStrtEntry( const byte* strt, uint64_t strtSize, uint32_t offset, uint32_t length, bool allowEmpty ) noexcept
{
	if( !allowEmpty && length == 0 )
	{
		return false;
	}
	if( strt == NULL || ( uint64_t )offset >= strtSize )
	{
		return false;
	}
	if( ( uint64_t )length >= strtSize - ( uint64_t )offset )
	{
		return false;
	}
	const byte* s = strt + offset;
	if( s[ length ] != 0 )
	{
		return false;
	}
	if( length > 0 && std::memchr( s, '\0', ( size_t )length ) != NULL )
	{
		return false;
	}
	return true;
}

template< typename T >
ID_INLINE T ReadElem( const byte* base, uint32_t index ) noexcept
{
	T value;
	std::memcpy( &value, base + ( size_t )index * sizeof( T ), sizeof( T ) );
	return value;
}

ID_INLINE bool SliceInBounds( uint32_t first, uint32_t count, uint32_t total ) noexcept
{
	return first <= total && count <= total - first;
}

bool SlabReserve( size_t& cursor, size_t bytes, size_t align, size_t* outOffset = NULL ) noexcept
{
	const size_t effAlign = ( align > 1u ) ? align : 1u;
	if( cursor > SIZE_MAX - ( effAlign - 1u ) )
	{
		return false;
	}
	const size_t aligned = ( cursor + effAlign - 1u ) & ~( effAlign - 1u );
	if( bytes > SIZE_MAX - aligned )
	{
		return false;
	}
	if( outOffset != NULL )
	{
		*outOffset = aligned;
	}
	cursor = aligned + bytes;
	return true;
}

struct cmUbcNodeStackEntry_t
{
	cm_node_t*	parent;
	int			childIdx;
};

struct cmScopedScratchMem_t
{
	byte* ptr = NULL;

	~cmScopedScratchMem_t()
	{
		if( ptr != NULL )
		{
			Mem_Free( ptr );
			ptr = NULL;
		}
	}
};

// Read-only canonical pre-order collection matching OQ-B4 NumberPolygons and P2b.7.0 ref order.
bool CollectModelPrimitives( const cm_node_t* root,
							 std::vector<const cm_polygon_t*>& outPolys,
							 std::unordered_map<const cm_polygon_t*, uint32_t>& outPolyIndex,
							 std::vector<const cm_brush_t*>& outBrushes,
							 std::unordered_map<const cm_brush_t*, uint32_t>& outBrushIndex,
							 idStr* outError )
{
	outPolys.clear();
	outPolyIndex.clear();
	outBrushes.clear();
	outBrushIndex.clear();

	if( root == NULL )
	{
		return true;
	}

	std::vector<const cm_node_t*> stack;
	stack.reserve( 64 );
	stack.push_back( root );

	while( !stack.empty() )
	{
		const cm_node_t* node = stack.back();
		stack.pop_back();
		if( node == NULL )
		{
			SetErrorFmt( outError, "null child node in BSP tree" );
			return false;
		}
		if( node->planeType < -1 || node->planeType > 2 )
		{
			SetErrorFmt( outError, "invalid node planeType %d", node->planeType );
			return false;
		}

		for( const cm_polygonRef_t* pref = node->polygons; pref != NULL; pref = pref->next )
		{
			const cm_polygon_t* p = pref->p;
			if( p == NULL )
			{
				continue;
			}
			if( outPolyIndex.find( p ) == outPolyIndex.end() )
			{
				if( outPolys.size() >= ( size_t )INT_MAX )
				{
					SetErrorFmt( outError, "polygon count exceeds INT_MAX" );
					return false;
				}
				const uint32_t idx = ( uint32_t )outPolys.size();
				outPolys.push_back( p );
				outPolyIndex.emplace( p, idx );
			}
		}

		for( const cm_brushRef_t* bref = node->brushes; bref != NULL; bref = bref->next )
		{
			const cm_brush_t* b = bref->b;
			if( b == NULL )
			{
				continue;
			}
			if( outBrushIndex.find( b ) == outBrushIndex.end() )
			{
				if( outBrushes.size() >= ( size_t )INT_MAX )
				{
					SetErrorFmt( outError, "brush count exceeds INT_MAX" );
					return false;
				}
				const uint32_t idx = ( uint32_t )outBrushes.size();
				outBrushes.push_back( b );
				outBrushIndex.emplace( b, idx );
			}
		}

		if( node->planeType != -1 )
		{
			if( node->children[ 0 ] == NULL || node->children[ 1 ] == NULL )
			{
				SetErrorFmt( outError, "internal BSP node missing child pointer" );
				return false;
			}
			stack.push_back( node->children[ 1 ] );
			stack.push_back( node->children[ 0 ] );
		}
	}

	return true;
}

bool CompareFloatVal( float fa, float fb, float eps, float& maxDelta, const char* label, idStr* outDiff )
{
	if( std::isnan( fa ) || std::isnan( fb ) )
	{
		if( std::isnan( fa ) && std::isnan( fb ) )
		{
			return true;
		}
		SetErrorFmt( outDiff, "%s NaN mismatch", label );
		return false;
	}
	if( std::isinf( fa ) || std::isinf( fb ) )
	{
		if( fa == fb )
		{
			return true;
		}
		SetErrorFmt( outDiff, "%s Inf mismatch (%g vs %g)", label, ( double )fa, ( double )fb );
		return false;
	}
	const float delta = std::fabs( fa - fb );
	if( delta > maxDelta )
	{
		maxDelta = delta;
	}
	if( delta > eps )
	{
		SetErrorFmt( outDiff, "%s mismatch (%g vs %g, delta=%g > eps=%g)",
					 label, ( double )fa, ( double )fb, ( double )delta, ( double )eps );
		return false;
	}
	return true;
}

bool CompareBoundsVal( const idBounds& a, const idBounds& b, float eps, float& maxDelta, const char* label, idStr* outDiff )
{
	for( int i = 0; i < 2; ++i )
	{
		for( int j = 0; j < 3; ++j )
		{
			if( !CompareFloatVal( a[ i ][ j ], b[ i ][ j ], eps, maxDelta, label, outDiff ) )
			{
				return false;
			}
		}
	}
	return true;
}

bool ComparePlaneVal( const idPlane& a, const idPlane& b, float eps, float& maxDelta, const char* label, idStr* outDiff )
{
	for( int i = 0; i < 4; ++i )
	{
		if( !CompareFloatVal( a[ i ], b[ i ], eps, maxDelta, label, outDiff ) )
		{
			return false;
		}
	}
	return true;
}

bool CompareVec3Val( const idVec3& a, const idVec3& b, float eps, float& maxDelta, const char* label, idStr* outDiff )
{
	for( int i = 0; i < 3; ++i )
	{
		if( !CompareFloatVal( a[ i ], b[ i ], eps, maxDelta, label, outDiff ) )
		{
			return false;
		}
	}
	return true;
}

bool CompareMaterialPtr( const idMaterial* a, const idMaterial* b, const char* label, idStr* outDiff )
{
	if( ( a == NULL ) != ( b == NULL ) )
	{
		SetErrorFmt( outDiff, "%s material NULL mismatch (%s vs %s)",
					 label,
					 ( a != NULL ) ? a->GetName() : "<NULL>",
					 ( b != NULL ) ? b->GetName() : "<NULL>" );
		return false;
	}
	if( a != NULL && idStr::Cmp( a->GetName(), b->GetName() ) != 0 )
	{
		SetErrorFmt( outDiff, "%s material name mismatch ('%s' vs '%s')",
					 label, a->GetName(), b->GetName() );
		return false;
	}
	return true;
}

} // namespace

/*
===============================================================================
	WriteUbcCollisionModelsToWriter
===============================================================================
*/
bool WriteUbcCollisionModelsToWriter( idBinContainerWriter& writer,
									  const char assetType[ 4 ],
									  cm_model_t* const* modelArray,
									  int modelCount,
									  uint32_t mapFileCRC,
									  int64_t sourceTimestamp,
									  uint64_t sourceLength,
									  uint64_t* outContentHash64,
									  idStr* outError,
									  const cmShareEncodeInput_t* shareInput )
{
	if( outError != NULL )
	{
		outError->Clear();
	}
	if( outContentHash64 != NULL )
	{
		*outContentHash64 = 0ULL;
	}

	if( !writer.IsOpen() )
	{
		SetErrorFmt( outError, "idBinContainerWriter is not open" );
		return false;
	}
	if( assetType == NULL || !UbcIsPrintableFourCC( assetType ) )
	{
		SetErrorFmt( outError, "invalid assetType FourCC" );
		return false;
	}
	const bool isCmbm = ( std::memcmp( assetType, CM_UBC_ASSET_MODEL, 4 ) == 0 );
	if( modelCount < 0 || ( modelCount > 0 && modelArray == NULL ) )
	{
		SetErrorFmt( outError, "invalid modelArray or negative modelCount (modelCount=%d)", modelCount );
		return false;
	}
	if( isCmbm && modelCount != 1 )
	{
		SetErrorFmt( outError, "CMBM container requires exactly 1 model (got %d)", modelCount );
		return false;
	}

	std::vector<cmUbcModelDesc_t> modlVec;
	std::vector<char>             strtVec;
	std::vector<cmUbcStringRef_t> matsVec;
	std::vector<cmUbcVertex_t>    vertVec;
	std::vector<cmUbcEdge_t>      edgeVec;
	std::vector<cmUbcPolygon_t>   polyVec;
	std::vector<int32_t>          pedgVec;
	std::vector<cmUbcBrush_t>     brshVec;
	std::vector<float>            bplnVec;
	std::vector<cmUbcNode_t>      nodeVec;
	std::vector<uint32_t>         prefVec;
	std::vector<uint32_t>         brefVec;

	modlVec.reserve( ( size_t )modelCount );

	std::unordered_map<std::string, cmUbcStringRef_t> strtMap;
	std::unordered_map<std::string, int32_t>          matMap;

	auto addString = [&]( const char* rawStr, cmUbcStringRef_t& outRef ) -> bool
	{
		const char* s = ( rawStr != NULL ) ? rawStr : "";
		const size_t len = std::strlen( s );
		if( len > ( size_t )( UINT32_MAX - 1u ) )
		{
			SetErrorFmt( outError, "string exceeds UINT32_MAX" );
			return false;
		}
		std::string key( s, len );
		auto it = strtMap.find( key );
		if( it != strtMap.end() )
		{
			outRef = it->second;
			return true;
		}
		if( strtVec.size() > ( size_t )UINT32_MAX - len - 1u )
		{
			SetErrorFmt( outError, "STRT section size exceeds UINT32_MAX" );
			return false;
		}
		cmUbcStringRef_t ref;
		ref.nameOffset = ( uint32_t )strtVec.size();
		ref.nameLength = ( uint32_t )len;
		strtVec.insert( strtVec.end(), s, s + len );
		strtVec.push_back( '\0' );
		strtMap.emplace( std::move( key ), ref );
		outRef = ref;
		return true;
	};

	auto addMaterial = [&]( const idMaterial* mat, int32_t& outMatIdx ) -> bool
	{
		if( mat == NULL )
		{
			outMatIdx = -1;
			return true;
		}
		const char* matName = mat->GetName();
		if( matName == NULL || matName[ 0 ] == '\0' )
		{
			outMatIdx = -1;
			return true;
		}
		std::string key( matName );
		auto it = matMap.find( key );
		if( it != matMap.end() )
		{
			outMatIdx = it->second;
			return true;
		}
		if( matsVec.size() >= ( size_t )INT32_MAX )
		{
			SetErrorFmt( outError, "material count exceeds INT32_MAX" );
			return false;
		}
		cmUbcStringRef_t ref;
		if( !addString( matName, ref ) )
		{
			return false;
		}
		const int32_t idx = ( int32_t )matsVec.size();
		matsVec.push_back( ref );
		matMap.emplace( std::move( key ), idx );
		outMatIdx = idx;
		return true;
	};

	std::vector<const cm_polygon_t*>                 modelPolys;
	std::unordered_map<const cm_polygon_t*, uint32_t> polyIndexMap;
	std::vector<const cm_brush_t*>                   modelBrushes;
	std::unordered_map<const cm_brush_t*, uint32_t>  brushIndexMap;
	std::vector<const cm_node_t*>                    nodeWalkStack;

	const bool emitCmsh = ( !isCmbm && modelCount > 0 && shareInput != NULL &&
							!shareInput->chunks.empty() && !shareInput->records.empty() );
	cmShareEncodedModel_t encodedShare;

	for( int m = 0; m < modelCount; ++m )
	{
		const cm_model_t* model = modelArray[ m ];
		if( model == NULL )
		{
			SetErrorFmt( outError, "modelArray[%d] is NULL", m );
			return false;
		}
		if( model->numVertices < 0 || model->numEdges < 0 ||
			model->numInternalEdges < 0 || model->numSharpEdges < 0 ||
			model->numRemovedPolys < 0 || model->numMergedPolys < 0 )
		{
			SetErrorFmt( outError, "model[%d] '%s' has negative count/stat", m, model->GetName() );
			return false;
		}

		cmUbcModelDesc_t desc;
		std::memset( &desc, 0, sizeof( desc ) );

		desc.bounds[ 0 ] = model->bounds[ 0 ][ 0 ];
		desc.bounds[ 1 ] = model->bounds[ 0 ][ 1 ];
		desc.bounds[ 2 ] = model->bounds[ 0 ][ 2 ];
		desc.bounds[ 3 ] = model->bounds[ 1 ][ 0 ];
		desc.bounds[ 4 ] = model->bounds[ 1 ][ 1 ];
		desc.bounds[ 5 ] = model->bounds[ 1 ][ 2 ];
		desc.contents    = model->contents;
		desc.flags       = model->isConvex ? CM_UBC_MODEL_FLAG_CONVEX : 0u;

		cmUbcStringRef_t nameRef;
		if( !addString( model->GetName(), nameRef ) )
		{
			return false;
		}
		desc.nameOffset = nameRef.nameOffset;
		desc.nameLength = nameRef.nameLength;

		// Collect unique polygons & brushes in canonical pre-order (OQ-B4 order)
		if( !CollectModelPrimitives( model->node, modelPolys, polyIndexMap, modelBrushes, brushIndexMap, outError ) )
		{
			return false;
		}
		if( model->numVertices == 0 && !modelPolys.empty() )
		{
			SetErrorFmt( outError, "model[%d] has polygons with numVertices=0", m );
			return false;
		}
		if( model->numVertices > 0 && model->vertices == NULL )
		{
			SetErrorFmt( outError, "model[%d] has numVertices=%d with NULL vertices", m, model->numVertices );
			return false;
		}
		if( model->numEdges > 0 && model->edges == NULL )
		{
			SetErrorFmt( outError, "model[%d] has numEdges=%d with NULL edges", m, model->numEdges );
			return false;
		}

		const bool isShareModel0 = ( m == 0 && emitCmsh );
		if( isShareModel0 )
		{
			if( !CM_ShareEncodeModel0( model, modelPolys, modelBrushes, mapFileCRC, *shareInput,
									   addMaterial, encodedShare, outError ) )
			{
				return false;
			}
			desc.flags |= CM_UBC_MODEL_FLAG_SHARE_STAMPED;
		}

		// Vertices (full for ordinary models; base subset only for 'CMSH' model 0)
		const size_t emitVertCount = isShareModel0 ? encodedShare.baseVertIndices.size() : ( size_t )model->numVertices;
		if( emitVertCount > ( size_t )UINT32_MAX - vertVec.size() )
		{
			SetErrorFmt( outError, "total vertex count exceeds UINT32_MAX" );
			return false;
		}
		desc.firstVertex = ( uint32_t )vertVec.size();
		desc.numVertices = ( uint32_t )emitVertCount;
		for( size_t idx = 0; idx < emitVertCount; ++idx )
		{
			const uint32_t vi = isShareModel0 ? encodedShare.baseVertIndices[ idx ] : ( uint32_t )idx;
			cmUbcVertex_t v;
			v.p[ 0 ] = model->vertices[ vi ].p[ 0 ];
			v.p[ 1 ] = model->vertices[ vi ].p[ 1 ];
			v.p[ 2 ] = model->vertices[ vi ].p[ 2 ];
			vertVec.push_back( v );
		}

		// Edges (full for ordinary models; base subset only for 'CMSH' model 0)
		const size_t emitEdgeCount = isShareModel0 ? encodedShare.baseEdgeIndices.size() : ( size_t )model->numEdges;
		if( emitEdgeCount > ( size_t )UINT32_MAX - edgeVec.size() )
		{
			SetErrorFmt( outError, "total edge count exceeds UINT32_MAX" );
			return false;
		}
		desc.firstEdge = ( uint32_t )edgeVec.size();
		desc.numEdges  = ( uint32_t )emitEdgeCount;
		for( size_t idx = 0; idx < emitEdgeCount; ++idx )
		{
			const uint32_t ei = isShareModel0 ? encodedShare.baseEdgeIndices[ idx ] : ( uint32_t )idx;
			const cm_edge_t& srcE = model->edges[ ei ];
			if( model->numVertices > 0 )
			{
				if( srcE.vertexNum[ 0 ] < 0 || srcE.vertexNum[ 0 ] >= model->numVertices ||
					srcE.vertexNum[ 1 ] < 0 || srcE.vertexNum[ 1 ] >= model->numVertices )
				{
					SetErrorFmt( outError, "model[%d] edge[%u] vertexNum (%d,%d) OOB for numVertices=%d",
								 m, ( unsigned int )ei, srcE.vertexNum[ 0 ], srcE.vertexNum[ 1 ], model->numVertices );
					return false;
				}
			}
			else if( !( model->numEdges == 1 && ei == 0u &&
						srcE.vertexNum[ 0 ] == 0 && srcE.vertexNum[ 1 ] == 0 &&
						srcE.internal == 0 && srcE.numUsers == 0 ) )
			{
				SetErrorFmt( outError, "model[%d] has non-dummy edge[%u] with numVertices=0", m, ( unsigned int )ei );
				return false;
			}
			cmUbcEdge_t e;
			e.vertexNum[ 0 ] = srcE.vertexNum[ 0 ];
			e.vertexNum[ 1 ] = srcE.vertexNum[ 1 ];
			e.normal[ 0 ]    = srcE.normal[ 0 ];
			e.normal[ 1 ]    = srcE.normal[ 1 ];
			e.normal[ 2 ]    = srcE.normal[ 2 ];
			e.internal       = srcE.internal;
			e.numUsers       = srcE.numUsers;
			edgeVec.push_back( e );
		}

		// Polygons + PEDG (full for ordinary models; base subset only for 'CMSH' model 0)
		const size_t emitPolyCount = isShareModel0 ? encodedShare.basePolyIndices.size() : modelPolys.size();
		if( emitPolyCount > ( size_t )UINT32_MAX - polyVec.size() )
		{
			SetErrorFmt( outError, "total polygon count exceeds UINT32_MAX" );
			return false;
		}
		desc.firstPolygon  = ( uint32_t )polyVec.size();
		desc.numPolygons   = ( uint32_t )emitPolyCount;
		desc.firstPolyEdge = ( uint32_t )pedgVec.size();

		for( size_t idx = 0; idx < emitPolyCount; ++idx )
		{
			const uint32_t pi = isShareModel0 ? encodedShare.basePolyIndices[ idx ] : ( uint32_t )idx;
			const cm_polygon_t* p = modelPolys[ pi ];
			if( p->numEdges < 0 || p->numEdges > CM_MAX_POLYGON_EDGES )
			{
				SetErrorFmt( outError, "model[%d] poly[%u] invalid numEdges=%d",
							 m, ( unsigned int )pi, p->numEdges );
				return false;
			}
			if( ( size_t )p->numEdges > ( size_t )UINT32_MAX - pedgVec.size() )
			{
				SetErrorFmt( outError, "total poly edge count exceeds UINT32_MAX" );
				return false;
			}
			int32_t matIdx = -1;
			if( !addMaterial( p->material, matIdx ) )
			{
				return false;
			}
			cmUbcPolygon_t dp;
			std::memset( &dp, 0, sizeof( dp ) );
			dp.materialIndex = matIdx;
			dp.contents      = p->contents;
			dp.numEdges      = ( uint16_t )p->numEdges;
			dp.pad           = 0u;
			dp.bounds[ 0 ]   = p->bounds[ 0 ][ 0 ];
			dp.bounds[ 1 ]   = p->bounds[ 0 ][ 1 ];
			dp.bounds[ 2 ]   = p->bounds[ 0 ][ 2 ];
			dp.bounds[ 3 ]   = p->bounds[ 1 ][ 0 ];
			dp.bounds[ 4 ]   = p->bounds[ 1 ][ 1 ];
			dp.bounds[ 5 ]   = p->bounds[ 1 ][ 2 ];
			dp.plane[ 0 ]    = p->plane[ 0 ];
			dp.plane[ 1 ]    = p->plane[ 1 ];
			dp.plane[ 2 ]    = p->plane[ 2 ];
			dp.plane[ 3 ]    = p->plane[ 3 ];
			polyVec.push_back( dp );

			for( int eIdx = 0; eIdx < p->numEdges; ++eIdx )
			{
				const int32_t edgeNum = p->edges[ eIdx ];
				if( edgeNum == INT32_MIN )
				{
					SetErrorFmt( outError, "model[%d] poly[%u] edge[%d] == INT32_MIN",
								 m, ( unsigned int )pi, eIdx );
					return false;
				}
				const int absEdge = ( edgeNum < 0 ) ? -edgeNum : edgeNum;
				if( absEdge >= model->numEdges )
				{
					SetErrorFmt( outError, "model[%d] poly[%u] edge[%d]=%d OOB for numEdges=%d",
								 m, ( unsigned int )pi, eIdx, edgeNum, model->numEdges );
					return false;
				}
				pedgVec.push_back( edgeNum );
			}
		}
		desc.numPolyEdges = ( uint32_t )( pedgVec.size() - desc.firstPolyEdge );

		// Brushes + BPLN (full for ordinary models; base subset only for 'CMSH' model 0)
		const size_t emitBrushCount = isShareModel0 ? encodedShare.baseBrushIndices.size() : modelBrushes.size();
		if( emitBrushCount > ( size_t )UINT32_MAX - brshVec.size() )
		{
			SetErrorFmt( outError, "total brush count exceeds UINT32_MAX" );
			return false;
		}
		desc.firstBrush      = ( uint32_t )brshVec.size();
		desc.numBrushes      = ( uint32_t )emitBrushCount;
		desc.firstBrushPlane = ( uint32_t )( bplnVec.size() / 4u );

		for( size_t idx = 0; idx < emitBrushCount; ++idx )
		{
			const uint32_t bi = isShareModel0 ? encodedShare.baseBrushIndices[ idx ] : ( uint32_t )idx;
			const cm_brush_t* b = modelBrushes[ bi ];
			if( b->numPlanes < 0 || ( uint32_t )b->numPlanes > CM_UBC_MAX_BRUSH_PLANES )
			{
				SetErrorFmt( outError, "model[%d] brush[%u] invalid numPlanes=%d",
							 m, ( unsigned int )bi, b->numPlanes );
				return false;
			}
			const size_t curPlanes = bplnVec.size() / 4u;
			if( ( size_t )b->numPlanes > ( size_t )UINT32_MAX - curPlanes )
			{
				SetErrorFmt( outError, "total brush plane count exceeds UINT32_MAX" );
				return false;
			}
			int32_t matIdx = -1;
			if( !addMaterial( b->material, matIdx ) )
			{
				return false;
			}
			cmUbcBrush_t db;
			std::memset( &db, 0, sizeof( db ) );
			db.materialIndex = matIdx;
			db.contents      = b->contents;
			db.primitiveNum  = b->primitiveNum;
			db.numPlanes     = ( uint32_t )b->numPlanes;
			db.bounds[ 0 ]   = b->bounds[ 0 ][ 0 ];
			db.bounds[ 1 ]   = b->bounds[ 0 ][ 1 ];
			db.bounds[ 2 ]   = b->bounds[ 0 ][ 2 ];
			db.bounds[ 3 ]   = b->bounds[ 1 ][ 0 ];
			db.bounds[ 4 ]   = b->bounds[ 1 ][ 1 ];
			db.bounds[ 5 ]   = b->bounds[ 1 ][ 2 ];
			brshVec.push_back( db );

			for( int pIdx = 0; pIdx < b->numPlanes; ++pIdx )
			{
				bplnVec.push_back( b->planes[ pIdx ][ 0 ] );
				bplnVec.push_back( b->planes[ pIdx ][ 1 ] );
				bplnVec.push_back( b->planes[ pIdx ][ 2 ] );
				bplnVec.push_back( b->planes[ pIdx ][ 3 ] );
			}
		}
		desc.numBrushPlanes = ( uint32_t )( ( bplnVec.size() / 4u ) - desc.firstBrushPlane );

		// Nodes + PREF + BREF (iterative pre-order preserving exact P2b.7.0 head-to-tail order)
		desc.firstNode     = ( uint32_t )nodeVec.size();
		desc.firstPolyRef  = ( uint32_t )prefVec.size();
		desc.firstBrushRef = ( uint32_t )brefVec.size();

		if( model->node != NULL )
		{
			nodeWalkStack.clear();
			nodeWalkStack.push_back( model->node );
			while( !nodeWalkStack.empty() )
			{
				const cm_node_t* n = nodeWalkStack.back();
				nodeWalkStack.pop_back();

				if( nodeVec.size() >= ( size_t )UINT32_MAX )
				{
					SetErrorFmt( outError, "total node count exceeds UINT32_MAX" );
					return false;
				}
				cmUbcNode_t dn;
				std::memset( &dn, 0, sizeof( dn ) );
				dn.planeType = n->planeType;
				dn.planeDist = n->planeDist;

				dn.firstPolyRef = ( uint32_t )( prefVec.size() - desc.firstPolyRef );
				for( const cm_polygonRef_t* pref = n->polygons; pref != NULL; pref = pref->next )
				{
					if( pref->p == NULL )
					{
						continue;
					}
					if( prefVec.size() >= ( size_t )UINT32_MAX )
					{
						SetErrorFmt( outError, "total polyRef count exceeds UINT32_MAX" );
						return false;
					}
					auto it = polyIndexMap.find( pref->p );
					if( it == polyIndexMap.end() )
					{
						SetErrorFmt( outError, "model[%d] missing polygon index mapping", m );
						return false;
					}
					prefVec.push_back( it->second );
				}
				dn.numPolyRefs = ( uint32_t )( prefVec.size() - desc.firstPolyRef ) - dn.firstPolyRef;

				dn.firstBrushRef = ( uint32_t )( brefVec.size() - desc.firstBrushRef );
				for( const cm_brushRef_t* bref = n->brushes; bref != NULL; bref = bref->next )
				{
					if( bref->b == NULL )
					{
						continue;
					}
					if( brefVec.size() >= ( size_t )UINT32_MAX )
					{
						SetErrorFmt( outError, "total brushRef count exceeds UINT32_MAX" );
						return false;
					}
					auto it = brushIndexMap.find( bref->b );
					if( it == brushIndexMap.end() )
					{
						SetErrorFmt( outError, "model[%d] missing brush index mapping", m );
						return false;
					}
					brefVec.push_back( it->second );
				}
				dn.numBrushRefs = ( uint32_t )( brefVec.size() - desc.firstBrushRef ) - dn.firstBrushRef;

				nodeVec.push_back( dn );

				if( n->planeType != -1 )
				{
					nodeWalkStack.push_back( n->children[ 1 ] );
					nodeWalkStack.push_back( n->children[ 0 ] );
				}
			}
		}
		else
		{
			// Guarantee every serialized model has at least 1 leaf node (matching WriteCollisionModel ASCII "( -1 0 )")
			if( nodeVec.size() >= ( size_t )UINT32_MAX )
			{
				SetErrorFmt( outError, "total node count exceeds UINT32_MAX" );
				return false;
			}
			cmUbcNode_t leaf;
			std::memset( &leaf, 0, sizeof( leaf ) );
			leaf.planeType = -1;
			leaf.planeDist = 0.0f;
			nodeVec.push_back( leaf );
		}

		desc.numNodes         = ( uint32_t )( nodeVec.size() - desc.firstNode );
		desc.numPolyRefs      = ( uint32_t )( prefVec.size() - desc.firstPolyRef );
		desc.numBrushRefs     = ( uint32_t )( brefVec.size() - desc.firstBrushRef );
		desc.numInternalEdges = ( uint32_t )model->numInternalEdges;
		desc.numSharpEdges    = ( uint32_t )model->numSharpEdges;
		desc.numRemovedPolys  = ( uint32_t )model->numRemovedPolys;
		desc.numMergedPolys   = ( uint32_t )model->numMergedPolys;
		desc.reserved[ 0 ]    = 0u;
		desc.reserved[ 1 ]    = 0u;
		desc.reserved[ 2 ]    = 0u;
		desc.reserved[ 3 ]    = 0u;

		modlVec.push_back( desc );
	}

	struct sectionEmit_t
	{
		const char* fourCC;
		const void* data;
		uint64_t    size;
		uint32_t    elemCount;
	};

	const sectionEmit_t emits[ CM_UBC_CORE_SECTION_COUNT ] =
	{
		{ "MODL", modlVec.empty() ? NULL : modlVec.data(), ( uint64_t )modlVec.size() * sizeof( cmUbcModelDesc_t ), ( uint32_t )modlVec.size() },
		{ "STRT", strtVec.empty() ? NULL : strtVec.data(), ( uint64_t )strtVec.size(), 0u },
		{ "MATS", matsVec.empty() ? NULL : matsVec.data(), ( uint64_t )matsVec.size() * sizeof( cmUbcStringRef_t ), ( uint32_t )matsVec.size() },
		{ "VERT", vertVec.empty() ? NULL : vertVec.data(), ( uint64_t )vertVec.size() * sizeof( cmUbcVertex_t ),    ( uint32_t )vertVec.size() },
		{ "EDGE", edgeVec.empty() ? NULL : edgeVec.data(), ( uint64_t )edgeVec.size() * sizeof( cmUbcEdge_t ),      ( uint32_t )edgeVec.size() },
		{ "POLY", polyVec.empty() ? NULL : polyVec.data(), ( uint64_t )polyVec.size() * sizeof( cmUbcPolygon_t ),   ( uint32_t )polyVec.size() },
		{ "PEDG", pedgVec.empty() ? NULL : pedgVec.data(), ( uint64_t )pedgVec.size() * sizeof( int32_t ),          ( uint32_t )pedgVec.size() },
		{ "BRSH", brshVec.empty() ? NULL : brshVec.data(), ( uint64_t )brshVec.size() * sizeof( cmUbcBrush_t ),     ( uint32_t )brshVec.size() },
		{ "BPLN", bplnVec.empty() ? NULL : bplnVec.data(), ( uint64_t )bplnVec.size() * sizeof( float ),            ( uint32_t )( bplnVec.size() / 4u ) },
		{ "NODE", nodeVec.empty() ? NULL : nodeVec.data(), ( uint64_t )nodeVec.size() * sizeof( cmUbcNode_t ),      ( uint32_t )nodeVec.size() },
		{ "PREF", prefVec.empty() ? NULL : prefVec.data(), ( uint64_t )prefVec.size() * sizeof( uint32_t ),         ( uint32_t )prefVec.size() },
		{ "BREF", brefVec.empty() ? NULL : brefVec.data(), ( uint64_t )brefVec.size() * sizeof( uint32_t ),         ( uint32_t )brefVec.size() }
	};

	// Deterministic contentHash64 over canonical section payloads (identical when !emitCmsh)
	uint64_t contentHash = FNV64_Init();
	contentHash = FNV64_Update( contentHash, assetType, 4 );
	contentHash = FNV64_UpdateU16( contentHash, CM_UBC_FORMAT_VERSION );
	for( int i = 0; i < CM_UBC_CORE_SECTION_COUNT; ++i )
	{
		contentHash = FNV64_Update( contentHash, emits[ i ].fourCC, 4 );
		contentHash = FNV64_UpdateU64( contentHash, emits[ i ].size );
		contentHash = FNV64_UpdateU32( contentHash, emits[ i ].elemCount );
		if( emits[ i ].size > 0 && emits[ i ].data != NULL )
		{
			contentHash = FNV64_Update( contentHash, emits[ i ].data, ( size_t )emits[ i ].size );
		}
	}
	if( emitCmsh )
	{
		const uint64_t cmshBytes = ( uint64_t )encodedShare.cmshPayload.size();
		const uint32_t cmshElems = ( uint32_t )shareInput->records.size();
		contentHash = FNV64_Update( contentHash, CM_UBC_SEC_CMSH, 4 );
		contentHash = FNV64_UpdateU64( contentHash, cmshBytes );
		contentHash = FNV64_UpdateU32( contentHash, cmshElems );
		if( cmshBytes > 0u )
		{
			contentHash = FNV64_Update( contentHash, encodedShare.cmshPayload.data(), ( size_t )cmshBytes );
		}
	}

	writer.SetMetadata( mapFileCRC, contentHash, sourceTimestamp, sourceLength, 0u );

	const uint16_t secFlags = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
	for( int i = 0; i < CM_UBC_CORE_SECTION_COUNT; ++i )
	{
		if( !writer.WriteSection( emits[ i ].fourCC, emits[ i ].data, emits[ i ].size,
								  CM_UBC_SECTION_VERSION, secFlags, emits[ i ].elemCount ) )
		{
			SetErrorFmt( outError, "WriteSection('%s') failed: %s", emits[ i ].fourCC, writer.GetLastError() );
			return false;
		}
	}
	if( emitCmsh )
	{
		if( !writer.WriteSection( CM_UBC_SEC_CMSH,
								  encodedShare.cmshPayload.empty() ? NULL : encodedShare.cmshPayload.data(),
								  ( uint64_t )encodedShare.cmshPayload.size(),
								  CM_UBC_SECTION_VERSION, secFlags,
								  ( uint32_t )shareInput->records.size() ) )
		{
			SetErrorFmt( outError, "WriteSection('CMSH') failed: %s", writer.GetLastError() );
			return false;
		}
	}

	if( outContentHash64 != NULL )
	{
		*outContentHash64 = contentHash;
	}
	return true;
}

/*
===============================================================================
	WriteUbcCollisionFile
===============================================================================
*/
bool WriteUbcCollisionFile( const char* relPath,
							const char* basePath,
							const char assetType[ 4 ],
							cm_model_t* const* modelArray,
							int modelCount,
							uint32_t mapFileCRC,
							bool fromSourceCache,
							int64_t sourceTimestamp,
							uint64_t sourceLength,
							bool durableSync,
							idStr* outError,
							const cmShareEncodeInput_t* shareInput )
{
	if( outError != NULL )
	{
		outError->Clear();
	}
	const bool isCmbm = ( assetType != NULL && std::memcmp( assetType, CM_UBC_ASSET_MODEL, 4 ) == 0 );
	const bool emitCmsh = ( !isCmbm && modelCount > 0 && shareInput != NULL &&
							!shareInput->chunks.empty() && !shareInput->records.empty() );
	const uint16_t numSections = emitCmsh
		? ( uint16_t )( CM_UBC_CORE_SECTION_COUNT + 1 )
		: ( uint16_t )CM_UBC_CORE_SECTION_COUNT;
	const uint16_t containerFlags = UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH |
									( fromSourceCache ? UBC_FLAG_FROM_SOURCE_CACHE : 0u );
	idBinContainerWriter writer;
	if( !writer.BeginRelative( relPath, basePath, assetType, CM_UBC_FORMAT_VERSION,
							   numSections, containerFlags, durableSync ) )
	{
		SetErrorFmt( outError, "BeginRelative('%s') failed: %s",
					 ( relPath != NULL ) ? relPath : "", writer.GetLastError() );
		return false;
	}

	if( !WriteUbcCollisionModelsToWriter( writer, assetType, modelArray, modelCount,
										  mapFileCRC, sourceTimestamp, sourceLength, NULL, outError, shareInput ) )
	{
		writer.Abort();
		return false;
	}

	if( !writer.Commit() )
	{
		SetErrorFmt( outError, "Commit('%s') failed: %s",
					 ( relPath != NULL ) ? relPath : "", writer.GetLastError() );
		return false;
	}
	return true;
}

/*
===============================================================================
	WriteUbcCollisionToMemory
===============================================================================
*/
bool WriteUbcCollisionToMemory( idFile_Memory* targetMemFile,
								const char assetType[ 4 ],
								cm_model_t* const* modelArray,
								int modelCount,
								uint32_t mapFileCRC,
								bool fromSourceCache,
								int64_t sourceTimestamp,
								uint64_t sourceLength,
								idStr* outError,
								const cmShareEncodeInput_t* shareInput )
{
	if( outError != NULL )
	{
		outError->Clear();
	}
	const bool isCmbm = ( assetType != NULL && std::memcmp( assetType, CM_UBC_ASSET_MODEL, 4 ) == 0 );
	const bool emitCmsh = ( !isCmbm && modelCount > 0 && shareInput != NULL &&
							!shareInput->chunks.empty() && !shareInput->records.empty() );
	const uint16_t numSections = emitCmsh
		? ( uint16_t )( CM_UBC_CORE_SECTION_COUNT + 1 )
		: ( uint16_t )CM_UBC_CORE_SECTION_COUNT;
	const uint16_t containerFlags = UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH |
									( fromSourceCache ? UBC_FLAG_FROM_SOURCE_CACHE : 0u );
	idBinContainerWriter writer;
	if( !writer.BeginMemory( targetMemFile, assetType, CM_UBC_FORMAT_VERSION,
							 numSections, containerFlags ) )
	{
		SetErrorFmt( outError, "BeginMemory failed: %s", writer.GetLastError() );
		return false;
	}

	if( !WriteUbcCollisionModelsToWriter( writer, assetType, modelArray, modelCount,
										  mapFileCRC, sourceTimestamp, sourceLength, NULL, outError, shareInput ) )
	{
		writer.Abort();
		return false;
	}

	if( !writer.Commit() )
	{
		SetErrorFmt( outError, "Commit(memory) failed: %s", writer.GetLastError() );
		return false;
	}
	return true;
}

/*
===============================================================================
	LoadUbcCollisionFromReader (Single-Slab Gate BC-MEM-1 Loader)

	Zero heap containers on the read path: validates 100% of invariants in
	Pass 1, then allocates ONE 64-byte-aligned TAG_COLLISION slab owning all
	N models, their vertices, edges, aligned polygons, polygonsById, aligned
	brushes, nodes, refs, and NUL-terminated slabName strings.
===============================================================================
*/
bool LoadUbcCollisionFromReader( const idBinContainerReader& reader,
								 const char expectedAssetType[ 4 ],
								 unsigned int expectedMapCRC,
								 cm_model_t** outModels,
								 int maxOutModels,
								 int& outNumModels,
								 idStr* outError )
{
	outNumModels = 0;
	if( outError != NULL )
	{
		outError->Clear();
	}

	if( !reader.IsValid() )
	{
		SetErrorFmt( outError, "UBC1 reader is not valid" );
		return false;
	}
	if( expectedAssetType == NULL || !UbcIsPrintableFourCC( expectedAssetType ) )
	{
		SetErrorFmt( outError, "invalid expectedAssetType" );
		return false;
	}
	if( maxOutModels < 0 || ( maxOutModels > 0 && outModels == NULL ) )
	{
		SetErrorFmt( outError, "invalid outModels buffer (maxOutModels=%d)", maxOutModels );
		return false;
	}

	const ubcHeader_t& hdr = reader.GetHeader();
	if( std::memcmp( hdr.assetType, expectedAssetType, 4 ) != 0 )
	{
		SetErrorFmt( outError, "assetType '%.4s' != expected '%.4s'", hdr.assetType, expectedAssetType );
		return false;
	}
	if( hdr.formatVersion != CM_UBC_FORMAT_VERSION )
	{
		SetErrorFmt( outError, "formatVersion %u != %u",
					 ( unsigned int )hdr.formatVersion, ( unsigned int )CM_UBC_FORMAT_VERSION );
		return false;
	}
	if( hdr.assetFlags != 0u )
	{
		SetErrorFmt( outError, "non-zero assetFlags 0x%08x", ( unsigned int )hdr.assetFlags );
		return false;
	}
	if( expectedMapCRC != 0u && hdr.sourceCRC != ( uint32_t )expectedMapCRC )
	{
		SetErrorFmt( outError, "sourceCRC 0x%08x != expected 0x%08x",
					 ( unsigned int )hdr.sourceCRC, expectedMapCRC );
		return false;
	}
	if( !reader.ValidateRequiredSections( kCmUbcKnownFourCCs, CM_UBC_KNOWN_SECTION_COUNT ) )
	{
		SetErrorFmt( outError, "ValidateRequiredSections failed: %s", reader.GetLastError() );
		return false;
	}

	// Locate and validate exact byte sizes of all 12 core sections
	static const size_t kStrides[ CM_UBC_CORE_SECTION_COUNT ] =
	{
		sizeof( cmUbcModelDesc_t ), // MODL
		0u,                         // STRT (raw byte blob)
		sizeof( cmUbcStringRef_t ), // MATS
		sizeof( cmUbcVertex_t ),    // VERT
		sizeof( cmUbcEdge_t ),      // EDGE
		sizeof( cmUbcPolygon_t ),   // POLY
		sizeof( int32_t ),          // PEDG
		sizeof( cmUbcBrush_t ),     // BRSH
		4u * sizeof( float ),       // BPLN
		sizeof( cmUbcNode_t ),      // NODE
		sizeof( uint32_t ),         // PREF
		sizeof( uint32_t )          // BREF
	};

	const byte* secPtr[ CM_UBC_CORE_SECTION_COUNT ] = {};
	uint64_t    secSize[ CM_UBC_CORE_SECTION_COUNT ] = {};
	uint32_t    secCount[ CM_UBC_CORE_SECTION_COUNT ] = {};

	for( int i = 0; i < CM_UBC_CORE_SECTION_COUNT; ++i )
	{
		const int idx = reader.FindSection( kCmUbcCoreFourCCs[ i ] );
		if( idx < 0 )
		{
			SetErrorFmt( outError, "missing required section '%s'", kCmUbcCoreFourCCs[ i ] );
			return false;
		}
		const ubcSectionEntry_t& entry = reader.GetSection( idx );
		if( entry.sectionVersion != CM_UBC_SECTION_VERSION )
		{
			SetErrorFmt( outError, "section '%s' unsupported sectionVersion %u",
						 kCmUbcCoreFourCCs[ i ], ( unsigned int )entry.sectionVersion );
			return false;
		}
		uint64_t actualSz = 0;
		const byte* ptr = reader.GetSectionPtr( idx, &actualSz );
		if( ptr == NULL || actualSz != entry.size )
		{
			SetErrorFmt( outError, "section '%s' pointer/size mismatch", kCmUbcCoreFourCCs[ i ] );
			return false;
		}
		if( kStrides[ i ] > 0u )
		{
			if( entry.elemCount > ( uint32_t )INT_MAX )
			{
				SetErrorFmt( outError, "section '%s' elemCount %u exceeds INT_MAX",
							 kCmUbcCoreFourCCs[ i ], ( unsigned int )entry.elemCount );
				return false;
			}
			const uint64_t expectedSz = ( uint64_t )entry.elemCount * ( uint64_t )kStrides[ i ];
			if( entry.size != expectedSz )
			{
				SetErrorFmt( outError, "section '%s' size %llu != elemCount(%u) * stride(%llu)",
							 kCmUbcCoreFourCCs[ i ],
							 ( unsigned long long )entry.size,
							 ( unsigned int )entry.elemCount,
							 ( unsigned long long )kStrides[ i ] );
				return false;
			}
		}
		secPtr[ i ]   = ptr;
		secSize[ i ]  = entry.size;
		secCount[ i ] = entry.elemCount;
	}

	const uint32_t numModels     = secCount[ SEC_MODL ];
	const uint32_t numMaterials  = secCount[ SEC_MATS ];
	const uint32_t totalVertices = secCount[ SEC_VERT ];
	const uint32_t totalEdges    = secCount[ SEC_EDGE ];
	const uint32_t totalPolys    = secCount[ SEC_POLY ];
	const uint32_t totalPolyEdge = secCount[ SEC_PEDG ];
	const uint32_t totalBrushes  = secCount[ SEC_BRSH ];
	const uint32_t totalBPlanes  = secCount[ SEC_BPLN ];
	const uint32_t totalNodes    = secCount[ SEC_NODE ];
	const uint32_t totalPolyRefs = secCount[ SEC_PREF ];
	const uint32_t totalBrushRef = secCount[ SEC_BREF ];

	const int   cmshSecIdx = reader.FindSection( CM_UBC_SEC_CMSH );
	const byte* cmshPtr    = NULL;
	uint64_t    cmshSize   = 0ULL;
	if( cmshSecIdx >= 0 )
	{
		const ubcSectionEntry_t& entry = reader.GetSection( cmshSecIdx );
		if( entry.sectionVersion != CM_UBC_SECTION_VERSION )
		{
			SetErrorFmt( outError, "section 'CMSH' unsupported sectionVersion %u", ( unsigned int )entry.sectionVersion );
			return false;
		}
		uint64_t actualSz = 0ULL;
		cmshPtr = reader.GetSectionPtr( cmshSecIdx, &actualSz );
		if( cmshPtr == NULL || actualSz != entry.size )
		{
			SetErrorFmt( outError, "section 'CMSH' pointer/size mismatch" );
			return false;
		}
		cmshSize = entry.size;
	}

	const bool isCmbm = ( std::memcmp( expectedAssetType, CM_UBC_ASSET_MODEL, 4 ) == 0 );
	if( isCmbm && numModels != 1u )
	{
		SetErrorFmt( outError, "CMBM container has %u models (expected 1)", ( unsigned int )numModels );
		return false;
	}
	if( isCmbm && cmshSecIdx >= 0 )
	{
		SetErrorFmt( outError, "CMBM container must not contain 'CMSH' section" );
		return false;
	}
	if( numModels == 0u )
	{
		if( cmshSecIdx >= 0 || totalVertices != 0u || totalEdges != 0u || totalPolys != 0u || totalPolyEdge != 0u ||
			totalBrushes != 0u || totalBPlanes != 0u || totalNodes != 0u || totalPolyRefs != 0u ||
			totalBrushRef != 0u )
		{
			SetErrorFmt( outError, "0-model CMBF container has non-empty geometry sections" );
			return false;
		}
		outNumModels = 0;
		return true;
	}
	if( numModels > ( uint32_t )maxOutModels )
	{
		SetErrorFmt( outError, "MODL count %u exceeds maxOutModels %d", ( unsigned int )numModels, maxOutModels );
		return false;
	}

	const byte* const strtPtr  = secPtr[ SEC_STRT ];
	const uint64_t    strtSize = secSize[ SEC_STRT ];

	// Pass 1a: Validate every MATS string table entry
	for( uint32_t i = 0; i < numMaterials; ++i )
	{
		const cmUbcStringRef_t ref = ReadElem<cmUbcStringRef_t>( secPtr[ SEC_MATS ], i );
		if( !ValidateStrtEntry( strtPtr, strtSize, ref.nameOffset, ref.nameLength, false ) )
		{
			SetErrorFmt( outError, "MATS[%u] invalid STRT ref (off=%u len=%u)",
						 ( unsigned int )i, ( unsigned int )ref.nameOffset, ( unsigned int )ref.nameLength );
			return false;
		}
	}

	// Pass 1b: Validate every model slice, edge, polygon, brush, node tree, and compute exact slab size
	size_t slabCursor = 0;
	if( !SlabReserve( slabCursor, sizeof( cm_fileSlab_t ), alignof( cm_fileSlab_t ) ) ||
		!SlabReserve( slabCursor, ( size_t )numModels * sizeof( cm_model_t ), alignof( cm_model_t ) ) )
	{
		SetErrorFmt( outError, "slab header size overflow" );
		return false;
	}

	uint32_t maxModelBrushes = 0u;
	uint32_t maxNodeStackDepth = 1u;

	uint32_t runVertices    = 0u;
	uint32_t runEdges       = 0u;
	uint32_t runPolys       = 0u;
	uint32_t runPolyEdges   = 0u;
	uint32_t runBrushes     = 0u;
	uint32_t runBrushPlanes = 0u;
	uint32_t runNodes       = 0u;
	uint32_t runPolyRefs    = 0u;
	uint32_t runBrushRefs   = 0u;

	bool                 hasShareModel0 = false;
	cmShareDecodedPlan_t sharePlan;

	for( uint32_t m = 0; m < numModels; ++m )
	{
		const cmUbcModelDesc_t desc = ReadElem<cmUbcModelDesc_t>( secPtr[ SEC_MODL ], m );

		if( desc.reserved[ 0 ] != 0u || desc.reserved[ 1 ] != 0u ||
			desc.reserved[ 2 ] != 0u || desc.reserved[ 3 ] != 0u )
		{
			SetErrorFmt( outError, "model[%u] has non-zero reserved field", ( unsigned int )m );
			return false;
		}
		if( ( desc.flags & ~CM_UBC_KNOWN_MODEL_FLAGS ) != 0u )
		{
			SetErrorFmt( outError, "model[%u] has unknown flags 0x%08x",
						 ( unsigned int )m, ( unsigned int )desc.flags );
			return false;
		}
		const bool flagShare = ( ( desc.flags & CM_UBC_MODEL_FLAG_SHARE_STAMPED ) != 0u );
		if( m == 0u )
		{
			if( flagShare != ( cmshSecIdx >= 0 ) )
			{
				SetErrorFmt( outError, "model[0] SHARE_STAMPED flag (%d) disagrees with 'CMSH' section presence (%d)",
							 flagShare ? 1 : 0, ( cmshSecIdx >= 0 ) ? 1 : 0 );
				return false;
			}
			hasShareModel0 = flagShare;
		}
		else if( flagShare )
		{
			SetErrorFmt( outError, "model[%u] must not set CM_UBC_MODEL_FLAG_SHARE_STAMPED", ( unsigned int )m );
			return false;
		}
		if( !ValidateStrtEntry( strtPtr, strtSize, desc.nameOffset, desc.nameLength, true ) )
		{
			SetErrorFmt( outError, "model[%u] invalid STRT name (off=%u len=%u)",
						 ( unsigned int )m, ( unsigned int )desc.nameOffset, ( unsigned int )desc.nameLength );
			return false;
		}

		// Require contiguous non-overlapping model ranges (prevents CMBF slab amplification bombs)
		if( desc.firstVertex != runVertices || desc.firstEdge != runEdges ||
			desc.firstPolygon != runPolys || desc.firstPolyEdge != runPolyEdges ||
			desc.firstBrush != runBrushes || desc.firstBrushPlane != runBrushPlanes ||
			desc.firstNode != runNodes || desc.firstPolyRef != runPolyRefs ||
			desc.firstBrushRef != runBrushRefs )
		{
			SetErrorFmt( outError, "model[%u] non-contiguous or overlapping section slice", ( unsigned int )m );
			return false;
		}

		if( !SliceInBounds( desc.firstVertex,     desc.numVertices,    totalVertices ) ||
			!SliceInBounds( desc.firstEdge,       desc.numEdges,       totalEdges ) ||
			!SliceInBounds( desc.firstPolygon,    desc.numPolygons,    totalPolys ) ||
			!SliceInBounds( desc.firstPolyEdge,   desc.numPolyEdges,   totalPolyEdge ) ||
			!SliceInBounds( desc.firstBrush,      desc.numBrushes,     totalBrushes ) ||
			!SliceInBounds( desc.firstBrushPlane, desc.numBrushPlanes, totalBPlanes ) ||
			!SliceInBounds( desc.firstNode,       desc.numNodes,       totalNodes ) ||
			!SliceInBounds( desc.firstPolyRef,    desc.numPolyRefs,    totalPolyRefs ) ||
			!SliceInBounds( desc.firstBrushRef,   desc.numBrushRefs,   totalBrushRef ) )
		{
			SetErrorFmt( outError, "model[%u] slice out of section bounds", ( unsigned int )m );
			return false;
		}

		runVertices    += desc.numVertices;
		runEdges       += desc.numEdges;
		runPolys       += desc.numPolygons;
		runPolyEdges   += desc.numPolyEdges;
		runBrushes     += desc.numBrushes;
		runBrushPlanes += desc.numBrushPlanes;
		runNodes       += desc.numNodes;
		runPolyRefs    += desc.numPolyRefs;
		runBrushRefs   += desc.numBrushRefs;

		if( desc.numVertices > ( uint32_t )INT_MAX || desc.numEdges > ( uint32_t )INT_MAX ||
			desc.numPolygons > ( uint32_t )INT_MAX || desc.numBrushes > ( uint32_t )INT_MAX ||
			desc.numNodes > ( uint32_t )INT_MAX || desc.numPolyRefs > ( uint32_t )INT_MAX ||
			desc.numBrushRefs > ( uint32_t )INT_MAX || desc.numInternalEdges > ( uint32_t )INT_MAX ||
			desc.numSharpEdges > ( uint32_t )INT_MAX || desc.numRemovedPolys > ( uint32_t )INT_MAX ||
			desc.numMergedPolys > ( uint32_t )INT_MAX )
		{
			SetErrorFmt( outError, "model[%u] count exceeds INT_MAX", ( unsigned int )m );
			return false;
		}

		if( desc.numNodes == 0u )
		{
			SetErrorFmt( outError, "model[%u] has numNodes=0 (root node required)", ( unsigned int )m );
			return false;
		}

		const bool isShareModel0 = ( m == 0u && hasShareModel0 );
		if( isShareModel0 )
		{
			if( !CM_ShareParseAndValidate( cmshPtr, cmshSize, desc,
										   secPtr[ SEC_POLY ], secPtr[ SEC_BRSH ],
										   numMaterials, expectedMapCRC, sharePlan, outError ) )
			{
				return false;
			}
		}

		const uint32_t effNumVertices = isShareModel0 ? sharePlan.header.totalVertices : desc.numVertices;
		const uint32_t effNumEdges    = isShareModel0 ? sharePlan.header.totalEdges    : desc.numEdges;
		const uint32_t effNumPolygons = isShareModel0 ? sharePlan.header.totalPolygons : desc.numPolygons;
		const uint32_t effNumBrushes  = isShareModel0 ? sharePlan.header.totalBrushes  : desc.numBrushes;

		// Validate EDGE (against total vertex count for 'CMSH' model 0)
		for( uint32_t ei = 0; ei < desc.numEdges; ++ei )
		{
			const cmUbcEdge_t e = ReadElem<cmUbcEdge_t>( secPtr[ SEC_EDGE ], desc.firstEdge + ei );
			if( effNumVertices > 0u )
			{
				if( e.vertexNum[ 0 ] < 0 || ( uint32_t )e.vertexNum[ 0 ] >= effNumVertices ||
					e.vertexNum[ 1 ] < 0 || ( uint32_t )e.vertexNum[ 1 ] >= effNumVertices )
				{
					SetErrorFmt( outError, "model[%u] edge[%u] vertexNum (%d,%d) OOB for numVertices=%u",
								 ( unsigned int )m, ( unsigned int )ei,
								 e.vertexNum[ 0 ], e.vertexNum[ 1 ], ( unsigned int )effNumVertices );
					return false;
				}
			}
			else
			{
				// Allow only Doom 3 OptimizeArrays' canonical dummy edge 0 on 0-polygon models
				if( !( effNumEdges == 1u && ei == 0u && effNumPolygons == 0u &&
					   e.vertexNum[ 0 ] == 0 && e.vertexNum[ 1 ] == 0 &&
					   e.internal == 0u && e.numUsers == 0u ) )
				{
					SetErrorFmt( outError, "model[%u] has edge[%u] with numVertices=0",
								 ( unsigned int )m, ( unsigned int )ei );
					return false;
				}
			}
		}

		// Validate POLY + PEDG (against total edge count for 'CMSH' model 0)
		uint64_t polyEdgeCursor = 0ULL;
		size_t   modelPolyBytes = 0u;
		for( uint32_t pi = 0; pi < desc.numPolygons; ++pi )
		{
			const cmUbcPolygon_t dp = ReadElem<cmUbcPolygon_t>( secPtr[ SEC_POLY ], desc.firstPolygon + pi );
			if( dp.materialIndex < -1 || ( dp.materialIndex >= 0 && ( uint32_t )dp.materialIndex >= numMaterials ) )
			{
				SetErrorFmt( outError, "model[%u] poly[%u] materialIndex %d OOB (numMaterials=%u)",
							 ( unsigned int )m, ( unsigned int )pi, dp.materialIndex, ( unsigned int )numMaterials );
				return false;
			}
			if( dp.pad != 0u )
			{
				SetErrorFmt( outError, "model[%u] poly[%u] non-zero pad %u",
							 ( unsigned int )m, ( unsigned int )pi, ( unsigned int )dp.pad );
				return false;
			}
			if( dp.numEdges > ( uint16_t )CM_MAX_POLYGON_EDGES )
			{
				SetErrorFmt( outError, "model[%u] poly[%u] numEdges %u > %d",
							 ( unsigned int )m, ( unsigned int )pi, ( unsigned int )dp.numEdges, CM_MAX_POLYGON_EDGES );
				return false;
			}
			if( ( uint64_t )dp.numEdges > ( uint64_t )desc.numPolyEdges - polyEdgeCursor )
			{
				SetErrorFmt( outError, "model[%u] poly[%u] exceeds model numPolyEdges",
							 ( unsigned int )m, ( unsigned int )pi );
				return false;
			}
			for( uint16_t k = 0; k < dp.numEdges; ++k )
			{
				const int32_t edgeNum = ReadElem<int32_t>( secPtr[ SEC_PEDG ], desc.firstPolyEdge + ( uint32_t )polyEdgeCursor + ( uint32_t )k );
				if( edgeNum == INT32_MIN )
				{
					SetErrorFmt( outError, "model[%u] poly[%u] edge[%u] == INT32_MIN",
								 ( unsigned int )m, ( unsigned int )pi, ( unsigned int )k );
					return false;
				}
				const int absEdge = ( edgeNum < 0 ) ? -edgeNum : edgeNum;
				if( ( uint32_t )absEdge >= effNumEdges )
				{
					SetErrorFmt( outError, "model[%u] poly[%u] edge[%u]=%d OOB (numEdges=%u)",
								 ( unsigned int )m, ( unsigned int )pi, ( unsigned int )k,
								 edgeNum, ( unsigned int )effNumEdges );
					return false;
				}
			}
			polyEdgeCursor += ( uint64_t )dp.numEdges;

			const size_t polySize = CM_AlignedPolygonSize( ( int )dp.numEdges );
			if( modelPolyBytes > ( size_t )INT_MAX - polySize )
			{
				SetErrorFmt( outError, "model[%u] polygonMemory exceeds INT_MAX", ( unsigned int )m );
				return false;
			}
			modelPolyBytes += polySize;
		}
		if( polyEdgeCursor != ( uint64_t )desc.numPolyEdges )
		{
			SetErrorFmt( outError, "model[%u] polyEdgeCursor %llu != numPolyEdges %u",
						 ( unsigned int )m, ( unsigned long long )polyEdgeCursor, ( unsigned int )desc.numPolyEdges );
			return false;
		}

		// Validate BRSH + BPLN
		uint64_t brushPlaneCursor = 0ULL;
		size_t   modelBrushBytes  = 0u;
		for( uint32_t bi = 0; bi < desc.numBrushes; ++bi )
		{
			const cmUbcBrush_t db = ReadElem<cmUbcBrush_t>( secPtr[ SEC_BRSH ], desc.firstBrush + bi );
			if( db.materialIndex < -1 || ( db.materialIndex >= 0 && ( uint32_t )db.materialIndex >= numMaterials ) )
			{
				SetErrorFmt( outError, "model[%u] brush[%u] materialIndex %d OOB (numMaterials=%u)",
							 ( unsigned int )m, ( unsigned int )bi, db.materialIndex, ( unsigned int )numMaterials );
				return false;
			}
			if( db.numPlanes > CM_UBC_MAX_BRUSH_PLANES )
			{
				SetErrorFmt( outError, "model[%u] brush[%u] numPlanes %u > %u",
							 ( unsigned int )m, ( unsigned int )bi, ( unsigned int )db.numPlanes, ( unsigned int )CM_UBC_MAX_BRUSH_PLANES );
				return false;
			}
			if( ( uint64_t )db.numPlanes > ( uint64_t )desc.numBrushPlanes - brushPlaneCursor )
			{
				SetErrorFmt( outError, "model[%u] brush[%u] exceeds model numBrushPlanes",
							 ( unsigned int )m, ( unsigned int )bi );
				return false;
			}
			brushPlaneCursor += ( uint64_t )db.numPlanes;

			const size_t brushSize = CM_AlignedBrushSize( ( int )db.numPlanes );
			if( modelBrushBytes > ( size_t )INT_MAX - brushSize )
			{
				SetErrorFmt( outError, "model[%u] brushMemory exceeds INT_MAX", ( unsigned int )m );
				return false;
			}
			modelBrushBytes += brushSize;
		}
		if( brushPlaneCursor != ( uint64_t )desc.numBrushPlanes )
		{
			SetErrorFmt( outError, "model[%u] brushPlaneCursor %llu != numBrushPlanes %u",
						 ( unsigned int )m, ( unsigned long long )brushPlaneCursor, ( unsigned int )desc.numBrushPlanes );
			return false;
		}

		const size_t effPolyBytes  = isShareModel0 ? sharePlan.totalPolyBytes  : modelPolyBytes;
		const size_t effBrushBytes = isShareModel0 ? sharePlan.totalBrushBytes : modelBrushBytes;

		// Validate NODE + PREF + BREF + exact pre-order binary tree balance & bounded depth (zero heap allocs)
		{
			uint16_t depthStack[ CM_MAX_BSP_TREE_DEPTH + 4 ];
			uint32_t depthTop     = 0u;
			depthStack[ depthTop++ ] = 0u;
			uint64_t sumPolyRefs  = 0ULL;
			uint64_t sumBrushRefs = 0ULL;

			for( uint32_t ni = 0; ni < desc.numNodes; ++ni )
			{
				if( depthTop == 0u )
				{
					SetErrorFmt( outError, "model[%u] extra trailing node[%u] after completed tree",
								 ( unsigned int )m, ( unsigned int )ni );
					return false;
				}
				if( depthTop > maxNodeStackDepth )
				{
					maxNodeStackDepth = depthTop;
				}
				const uint16_t curDepth = depthStack[ --depthTop ];
				if( curDepth > ( uint16_t )CM_MAX_BSP_TREE_DEPTH )
				{
					SetErrorFmt( outError, "model[%u] node[%u] BSP tree depth %u exceeds maximum %d",
								 ( unsigned int )m, ( unsigned int )ni, ( unsigned int )curDepth, CM_MAX_BSP_TREE_DEPTH );
					return false;
				}

				const cmUbcNode_t dn = ReadElem<cmUbcNode_t>( secPtr[ SEC_NODE ], desc.firstNode + ni );
				if( dn.planeType < -1 || dn.planeType > 2 )
				{
					SetErrorFmt( outError, "model[%u] node[%u] invalid planeType %d",
								 ( unsigned int )m, ( unsigned int )ni, dn.planeType );
					return false;
				}
				if( dn.planeType != -1 )
				{
					if( curDepth >= ( uint16_t )CM_MAX_BSP_TREE_DEPTH || depthTop + 2u > ( uint32_t )( CM_MAX_BSP_TREE_DEPTH + 4 ) )
					{
						SetErrorFmt( outError, "model[%u] node[%u] BSP tree depth exceeds maximum %d",
									 ( unsigned int )m, ( unsigned int )ni, CM_MAX_BSP_TREE_DEPTH );
						return false;
					}
					depthStack[ depthTop++ ] = ( uint16_t )( curDepth + 1u );
					depthStack[ depthTop++ ] = ( uint16_t )( curDepth + 1u );
					if( depthTop > maxNodeStackDepth )
					{
						maxNodeStackDepth = depthTop;
					}
				}
				if( !SliceInBounds( dn.firstPolyRef, dn.numPolyRefs, desc.numPolyRefs ) )
				{
					SetErrorFmt( outError, "model[%u] node[%u] polyRef slice (%u+%u) OOB (%u)",
								 ( unsigned int )m, ( unsigned int )ni,
								 ( unsigned int )dn.firstPolyRef, ( unsigned int )dn.numPolyRefs,
								 ( unsigned int )desc.numPolyRefs );
					return false;
				}
				if( !SliceInBounds( dn.firstBrushRef, dn.numBrushRefs, desc.numBrushRefs ) )
				{
					SetErrorFmt( outError, "model[%u] node[%u] brushRef slice (%u+%u) OOB (%u)",
								 ( unsigned int )m, ( unsigned int )ni,
								 ( unsigned int )dn.firstBrushRef, ( unsigned int )dn.numBrushRefs,
								 ( unsigned int )desc.numBrushRefs );
					return false;
				}
				sumPolyRefs  += ( uint64_t )dn.numPolyRefs;
				sumBrushRefs += ( uint64_t )dn.numBrushRefs;

				for( uint32_t k = 0; k < dn.numPolyRefs; ++k )
				{
					const uint32_t pIdx = ReadElem<uint32_t>( secPtr[ SEC_PREF ], desc.firstPolyRef + dn.firstPolyRef + k );
					if( pIdx >= effNumPolygons )
					{
						SetErrorFmt( outError, "model[%u] node[%u] polyRef[%u]=%u OOB (%u)",
									 ( unsigned int )m, ( unsigned int )ni, ( unsigned int )k,
									 ( unsigned int )pIdx, ( unsigned int )effNumPolygons );
						return false;
					}
				}
				for( uint32_t k = 0; k < dn.numBrushRefs; ++k )
				{
					const uint32_t bIdx = ReadElem<uint32_t>( secPtr[ SEC_BREF ], desc.firstBrushRef + dn.firstBrushRef + k );
					if( bIdx >= effNumBrushes )
					{
						SetErrorFmt( outError, "model[%u] node[%u] brushRef[%u]=%u OOB (%u)",
									 ( unsigned int )m, ( unsigned int )ni, ( unsigned int )k,
									 ( unsigned int )bIdx, ( unsigned int )effNumBrushes );
						return false;
					}
				}
			}

			if( depthTop != 0u )
			{
				SetErrorFmt( outError, "model[%u] truncated BSP tree (%u missing child node(s))",
							 ( unsigned int )m, ( unsigned int )depthTop );
				return false;
			}
			if( sumPolyRefs != ( uint64_t )desc.numPolyRefs || sumBrushRefs != ( uint64_t )desc.numBrushRefs )
			{
				SetErrorFmt( outError, "model[%u] node ref totals mismatch (poly %llu/%u brush %llu/%u)",
							 ( unsigned int )m,
							 ( unsigned long long )sumPolyRefs, ( unsigned int )desc.numPolyRefs,
							 ( unsigned long long )sumBrushRefs, ( unsigned int )desc.numBrushRefs );
				return false;
			}
		}

		// Verify usedMemory fits in int64 (SL4 §2.9)
		const uint64_t usedMem64 =
			( uint64_t )effNumVertices * ( uint64_t )sizeof( cm_vertex_t ) +
			( uint64_t )effNumEdges * ( uint64_t )sizeof( cm_edge_t ) +
			( uint64_t )effPolyBytes +
			( uint64_t )effBrushBytes +
			( uint64_t )desc.numNodes * ( uint64_t )sizeof( cm_node_t ) +
			( uint64_t )desc.numPolyRefs * ( uint64_t )sizeof( cm_polygonRef_t ) +
			( uint64_t )desc.numBrushRefs * ( uint64_t )sizeof( cm_brushRef_t );
		if( usedMem64 > ( uint64_t )INT64_MAX )
		{
			SetErrorFmt( outError, "model[%u] usedMemory exceeds INT64_MAX", ( unsigned int )m );
			return false;
		}

		if( effNumBrushes > maxModelBrushes )
		{
			maxModelBrushes = effNumBrushes;
		}

		// Reserve exact single-slab layout for model m (identical order to Pass 2)
		if( !SlabReserve( slabCursor, ( size_t )desc.nameLength + 1u, 1u ) )
		{
			SetErrorFmt( outError, "model[%u] slab size overflow (name)", ( unsigned int )m );
			return false;
		}
		if( effNumVertices > 0u &&
			!SlabReserve( slabCursor, ( size_t )effNumVertices * sizeof( cm_vertex_t ), alignof( cm_vertex_t ) ) )
		{
			SetErrorFmt( outError, "model[%u] slab size overflow (vertices)", ( unsigned int )m );
			return false;
		}
		if( effNumEdges > 0u &&
			!SlabReserve( slabCursor, ( size_t )effNumEdges * sizeof( cm_edge_t ), alignof( cm_edge_t ) ) )
		{
			SetErrorFmt( outError, "model[%u] slab size overflow (edges)", ( unsigned int )m );
			return false;
		}
		if( effNumPolygons > 0u &&
			( !SlabReserve( slabCursor, ( size_t )effNumPolygons * sizeof( cm_polygon_t* ), alignof( cm_polygon_t* ) ) ||
			  !SlabReserve( slabCursor, effPolyBytes, alignof( cm_polygon_t ) ) ) )
		{
			SetErrorFmt( outError, "model[%u] slab size overflow (polygons)", ( unsigned int )m );
			return false;
		}
		if( effNumBrushes > 0u &&
			!SlabReserve( slabCursor, effBrushBytes, alignof( cm_brush_t ) ) )
		{
			SetErrorFmt( outError, "model[%u] slab size overflow (brushes)", ( unsigned int )m );
			return false;
		}
		if( desc.numNodes > 0u &&
			!SlabReserve( slabCursor, ( size_t )desc.numNodes * sizeof( cm_node_t ), alignof( cm_node_t ) ) )
		{
			SetErrorFmt( outError, "model[%u] slab size overflow (nodes)", ( unsigned int )m );
			return false;
		}
		if( desc.numPolyRefs > 0u &&
			!SlabReserve( slabCursor, ( size_t )desc.numPolyRefs * sizeof( cm_polygonRef_t ), alignof( cm_polygonRef_t ) ) )
		{
			SetErrorFmt( outError, "model[%u] slab size overflow (polyRefs)", ( unsigned int )m );
			return false;
		}
		if( desc.numBrushRefs > 0u &&
			!SlabReserve( slabCursor, ( size_t )desc.numBrushRefs * sizeof( cm_brushRef_t ), alignof( cm_brushRef_t ) ) )
		{
			SetErrorFmt( outError, "model[%u] slab size overflow (brushRefs)", ( unsigned int )m );
			return false;
		}
	}

	if( runVertices != totalVertices || runEdges != totalEdges || runPolys != totalPolys ||
		runPolyEdges != totalPolyEdge || runBrushes != totalBrushes || runBrushPlanes != totalBPlanes ||
		runNodes != totalNodes || runPolyRefs != totalPolyRefs || runBrushRefs != totalBrushRef )
	{
		SetErrorFmt( outError, "model slice totals do not match section element counts" );
		return false;
	}

	const size_t totalSlabBytes = slabCursor;
	if( numMaterials > 0u && declManager == NULL )
	{
		SetErrorFmt( outError, "declManager is NULL with %u materials", ( unsigned int )numMaterials );
		return false;
	}

	// Prepare stack scratch buffers (zero heap allocs for normal maps; at most 1 combined TAG_TEMP fallback)
	static constexpr uint32_t kStackMats    = 1024u;
	static constexpr uint32_t kStackBrushes = 2048u;
	static constexpr uint32_t kStackNodes   = 1024u;

	const idMaterial*     stackMats[ kStackMats ];
	cm_brush_t*           stackBrushes[ kStackBrushes ];
	cmUbcNodeStackEntry_t stackNodes[ kStackNodes ];

	const idMaterial**     matTable   = stackMats;
	cm_brush_t**           brushTable = stackBrushes;
	cmUbcNodeStackEntry_t* nodeStack  = stackNodes;

	cmScopedScratchMem_t scratchGuard;
	const bool needHeapMats    = ( numMaterials > kStackMats );
	const bool needHeapBrushes = ( maxModelBrushes > kStackBrushes );
	const bool needHeapNodes   = ( maxNodeStackDepth > kStackNodes );

	if( needHeapMats || needHeapBrushes || needHeapNodes )
	{
		size_t scratchCursor = 0;
		size_t matsOff = 0, brushesOff = 0, nodesOff = 0;
		if( needHeapMats &&
			!SlabReserve( scratchCursor, ( size_t )numMaterials * sizeof( const idMaterial* ), alignof( const idMaterial* ), &matsOff ) )
		{
			SetErrorFmt( outError, "scratch overflow (materials)" );
			return false;
		}
		if( needHeapBrushes &&
			!SlabReserve( scratchCursor, ( size_t )maxModelBrushes * sizeof( cm_brush_t* ), alignof( cm_brush_t* ), &brushesOff ) )
		{
			SetErrorFmt( outError, "scratch overflow (brushes)" );
			return false;
		}
		if( needHeapNodes &&
			!SlabReserve( scratchCursor, ( size_t )maxNodeStackDepth * sizeof( cmUbcNodeStackEntry_t ), alignof( cmUbcNodeStackEntry_t ), &nodesOff ) )
		{
			SetErrorFmt( outError, "scratch overflow (nodeStack)" );
			return false;
		}
		scratchGuard.ptr = ( byte* )Mem_Alloc( scratchCursor, TAG_TEMP );
		if( scratchGuard.ptr == NULL )
		{
			SetErrorFmt( outError, "failed to allocate %llu-byte scratch buffer", ( unsigned long long )scratchCursor );
			return false;
		}
		if( needHeapMats )
		{
			matTable = ( const idMaterial** )( scratchGuard.ptr + matsOff );
		}
		if( needHeapBrushes )
		{
			brushTable = ( cm_brush_t** )( scratchGuard.ptr + brushesOff );
		}
		if( needHeapNodes )
		{
			nodeStack = ( cmUbcNodeStackEntry_t* )( scratchGuard.ptr + nodesOff );
		}
	}

	// Resolve all referenced materials directly from STRT (zero string copies)
	for( uint32_t i = 0; i < numMaterials; ++i )
	{
		const cmUbcStringRef_t ref = ReadElem<cmUbcStringRef_t>( secPtr[ SEC_MATS ], i );
		const char* matName = ( const char* )( strtPtr + ref.nameOffset );
		matTable[ i ] = declManager->FindMaterial( matName );
	}

	// Single 64-byte-aligned TAG_COLLISION slab allocation for all N models
	byte* const slabMem = ( byte* )Mem_AllocAligned( totalSlabBytes, 64, TAG_COLLISION );
	if( slabMem == NULL )
	{
		SetErrorFmt( outError, "Mem_AllocAligned(%llu, 64, TAG_COLLISION) failed",
					 ( unsigned long long )totalSlabBytes );
		return false;
	}

	size_t writeCursor = 0;
	size_t slabHdrOff = 0;
	size_t modelsArrOff = 0;
	SlabReserve( writeCursor, sizeof( cm_fileSlab_t ), alignof( cm_fileSlab_t ), &slabHdrOff );
	assert( slabHdrOff == 0u );
	SlabReserve( writeCursor, ( size_t )numModels * sizeof( cm_model_t ), alignof( cm_model_t ), &modelsArrOff );

	cm_fileSlab_t* const slab = new( slabMem + slabHdrOff ) cm_fileSlab_t;
	slab->refCount.store( numModels, std::memory_order_relaxed );
	slab->slabBytes = totalSlabBytes;

	cm_model_t* const modelsBase = ( cm_model_t* )( slabMem + modelsArrOff );
	uint32_t constructedModels = 0u;

	auto abortSlab = [&]()
	{
		for( uint32_t k = 0; k < constructedModels; ++k )
		{
			modelsBase[ k ].~cm_model_t();
			outModels[ k ] = NULL;
		}
		slab->~cm_fileSlab_t();
		Mem_FreeAligned( slabMem );
		outNumModels = 0;
	};

	// Pass 2: Populate all N models in-place inside slabMem
	for( uint32_t m = 0; m < numModels; ++m )
	{
		const cmUbcModelDesc_t desc = ReadElem<cmUbcModelDesc_t>( secPtr[ SEC_MODL ], m );
		const bool isShareModel0 = ( m == 0u && hasShareModel0 );
		const uint32_t effNumVertices = isShareModel0 ? sharePlan.header.totalVertices : desc.numVertices;
		const uint32_t effNumEdges    = isShareModel0 ? sharePlan.header.totalEdges    : desc.numEdges;
		const uint32_t effNumPolygons = isShareModel0 ? sharePlan.header.totalPolygons : desc.numPolygons;
		const uint32_t effNumBrushes  = isShareModel0 ? sharePlan.header.totalBrushes  : desc.numBrushes;

		cm_model_t* const model = new( modelsBase + m ) cm_model_t();
		constructedModels = m + 1u;

		model->fileSlab = slab;
		model->bounds[ 0 ].Set( desc.bounds[ 0 ], desc.bounds[ 1 ], desc.bounds[ 2 ] );
		model->bounds[ 1 ].Set( desc.bounds[ 3 ], desc.bounds[ 4 ], desc.bounds[ 5 ] );
		model->contents         = desc.contents;
		model->isConvex         = ( ( desc.flags & CM_UBC_MODEL_FLAG_CONVEX ) != 0u );
		model->maxVertices      = ( int )effNumVertices;
		model->numVertices      = ( int )effNumVertices;
		model->vertices         = NULL;
		model->maxEdges         = ( int )effNumEdges;
		model->numEdges         = ( int )effNumEdges;
		model->edges            = NULL;
		model->node             = NULL;
		model->nodeBlocks       = NULL;
		model->polygonRefBlocks = NULL;
		model->brushRefBlocks   = NULL;
		model->polygonBlock     = NULL;
		model->brushBlock       = NULL;
		model->maxPolygonIds    = ( int )effNumPolygons;
		model->numPolygonIds    = ( int )effNumPolygons;
		model->polygonsById     = NULL;
		model->numCheckPolys    = ( int )effNumPolygons;
		model->numCheckBrushes  = ( int )effNumBrushes;
		model->numPolygons      = ( int )effNumPolygons;
		model->polygonMemory    = 0;
		model->numBrushes       = ( int )effNumBrushes;
		model->brushMemory      = 0;
		model->numNodes         = ( int )desc.numNodes;
		model->numBrushRefs     = ( int )desc.numBrushRefs;
		model->numPolygonRefs   = ( int )desc.numPolyRefs;
		model->numInternalEdges = ( int )desc.numInternalEdges;
		model->numSharpEdges    = ( int )desc.numSharpEdges;
		model->numRemovedPolys  = ( int )desc.numRemovedPolys;
		model->numMergedPolys   = ( int )desc.numMergedPolys;
		model->usedMemory       = 0;

		// slabName
		size_t nameOff = 0;
		SlabReserve( writeCursor, ( size_t )desc.nameLength + 1u, 1u, &nameOff );
		char* const nameDst = ( char* )( slabMem + nameOff );
		if( desc.nameLength > 0u )
		{
			std::memcpy( nameDst, strtPtr + desc.nameOffset, ( size_t )desc.nameLength );
		}
		nameDst[ desc.nameLength ] = '\0';
		model->slabName = nameDst;

		// Vertices
		if( effNumVertices > 0u )
		{
			size_t vertOff = 0;
			SlabReserve( writeCursor, ( size_t )effNumVertices * sizeof( cm_vertex_t ), alignof( cm_vertex_t ), &vertOff );
			model->vertices = ( cm_vertex_t* )( slabMem + vertOff );
			if( !isShareModel0 )
			{
				for( uint32_t vi = 0; vi < desc.numVertices; ++vi )
				{
					const cmUbcVertex_t v = ReadElem<cmUbcVertex_t>( secPtr[ SEC_VERT ], desc.firstVertex + vi );
					cm_vertex_t& dstV = model->vertices[ vi ];
					dstV.p.Set( v.p[ 0 ], v.p[ 1 ], v.p[ 2 ] );
				}
			}
		}

		// Edges
		if( effNumEdges > 0u )
		{
			size_t edgeOff = 0;
			SlabReserve( writeCursor, ( size_t )effNumEdges * sizeof( cm_edge_t ), alignof( cm_edge_t ), &edgeOff );
			model->edges = ( cm_edge_t* )( slabMem + edgeOff );
			if( !isShareModel0 )
			{
				for( uint32_t ei = 0; ei < desc.numEdges; ++ei )
				{
					const cmUbcEdge_t e = ReadElem<cmUbcEdge_t>( secPtr[ SEC_EDGE ], desc.firstEdge + ei );
					cm_edge_t& dstE = model->edges[ ei ];
					dstE.internal       = e.internal;
					dstE.numUsers       = e.numUsers;
					dstE.vertexNum[ 0 ] = e.vertexNum[ 0 ];
					dstE.vertexNum[ 1 ] = e.vertexNum[ 1 ];
					dstE.normal.Set( e.normal[ 0 ], e.normal[ 1 ], e.normal[ 2 ] );
				}
			}
		}

		// Polygons + polygonsById (strictly ascending addresses in OQ-B4 file order)
		bool anyPolyContentsChanged = false;
		int  liveContents = 0;
		if( effNumPolygons > 0u )
		{
			size_t polyIdsOff = 0;
			SlabReserve( writeCursor, ( size_t )effNumPolygons * sizeof( cm_polygon_t* ), alignof( cm_polygon_t* ), &polyIdsOff );
			model->polygonsById = ( cm_polygon_t** )( slabMem + polyIdsOff );

			SlabReserve( writeCursor, 0u, alignof( cm_polygon_t ) );
			size_t polyBytes = 0u;

			if( isShareModel0 )
			{
				// Pre-lay out all totalPolygons slots in strictly ascending slot order 0..N-1 (OQ-B4 binary-search invariant!)
				for( uint32_t pi = 0; pi < effNumPolygons; ++pi )
				{
					const size_t polySize = CM_AlignedPolygonSize( ( int )sharePlan.polyEdgeCounts[ pi ] );
					cm_polygon_t* const p = ( cm_polygon_t* )( slabMem + writeCursor );
					writeCursor += polySize;
					polyBytes   += polySize;
					model->polygonsById[ pi ] = p;
				}
			}
			else
			{
				uint32_t pedgCursor = 0u;
				for( uint32_t pi = 0; pi < desc.numPolygons; ++pi )
				{
					const cmUbcPolygon_t dp = ReadElem<cmUbcPolygon_t>( secPtr[ SEC_POLY ], desc.firstPolygon + pi );
					const size_t polySize = CM_AlignedPolygonSize( ( int )dp.numEdges );
					cm_polygon_t* const p = ( cm_polygon_t* )( slabMem + writeCursor );
					writeCursor += polySize;
					polyBytes   += polySize;

					p->bounds[ 0 ].Set( dp.bounds[ 0 ], dp.bounds[ 1 ], dp.bounds[ 2 ] );
					p->bounds[ 1 ].Set( dp.bounds[ 3 ], dp.bounds[ 4 ], dp.bounds[ 5 ] );
					p->checkIndex = ( int )pi;
					p->material   = ( dp.materialIndex >= 0 ) ? matTable[ dp.materialIndex ] : NULL;
					p->contents   = ( p->material != NULL ) ? p->material->GetContentFlags() : dp.contents;
					liveContents |= p->contents;
					if( p->contents != dp.contents )
					{
						anyPolyContentsChanged = true;
					}
					p->plane[ 0 ] = dp.plane[ 0 ];
					p->plane[ 1 ] = dp.plane[ 1 ];
					p->plane[ 2 ] = dp.plane[ 2 ];
					p->plane[ 3 ] = dp.plane[ 3 ];
					p->numEdges   = ( int )dp.numEdges;

					if( dp.numEdges == 0u )
					{
						p->edges[ 0 ] = 0;
					}
					else
					{
						for( uint16_t k = 0; k < dp.numEdges; ++k )
						{
							p->edges[ k ] = ReadElem<int32_t>( secPtr[ SEC_PEDG ], desc.firstPolyEdge + pedgCursor + ( uint32_t )k );
						}
						pedgCursor += ( uint32_t )dp.numEdges;
					}

					model->polygonsById[ pi ] = p;
				}
			}
			model->polygonMemory = ( int )polyBytes;
		}

		// Brushes
		if( effNumBrushes > 0u )
		{
			SlabReserve( writeCursor, 0u, alignof( cm_brush_t ) );
			size_t brushBytes = 0u;

			if( isShareModel0 )
			{
				for( uint32_t bi = 0; bi < effNumBrushes; ++bi )
				{
					const size_t brushSize = CM_AlignedBrushSize( ( int )sharePlan.brushPlaneCounts[ bi ] );
					cm_brush_t* const b = new( slabMem + writeCursor ) cm_brush_t();
					writeCursor += brushSize;
					brushBytes  += brushSize;
					brushTable[ bi ] = b;
				}
			}
			else
			{
				uint32_t bplnCursor = 0u;
				for( uint32_t bi = 0; bi < desc.numBrushes; ++bi )
				{
					const cmUbcBrush_t db = ReadElem<cmUbcBrush_t>( secPtr[ SEC_BRSH ], desc.firstBrush + bi );
					const size_t brushSize = CM_AlignedBrushSize( ( int )db.numPlanes );
					cm_brush_t* const b = new( slabMem + writeCursor ) cm_brush_t();
					writeCursor += brushSize;
					brushBytes  += brushSize;

					b->checkIndex   = ( int )bi;
					b->bounds[ 0 ].Set( db.bounds[ 0 ], db.bounds[ 1 ], db.bounds[ 2 ] );
					b->bounds[ 1 ].Set( db.bounds[ 3 ], db.bounds[ 4 ], db.bounds[ 5 ] );
					b->contents     = db.contents;
					liveContents   |= b->contents;
					b->material     = ( db.materialIndex >= 0 ) ? matTable[ db.materialIndex ] : NULL;
					b->primitiveNum = db.primitiveNum;
					b->numPlanes    = ( int )db.numPlanes;

					if( db.numPlanes == 0u )
					{
						b->planes[ 0 ].Zero();
					}
					else
					{
						for( uint32_t k = 0; k < db.numPlanes; ++k )
						{
							float pl[ 4 ];
							std::memcpy( pl, secPtr[ SEC_BPLN ] + ( size_t )( desc.firstBrushPlane + bplnCursor + k ) * ( 4u * sizeof( float ) ), sizeof( pl ) );
							b->planes[ k ][ 0 ] = pl[ 0 ];
							b->planes[ k ][ 1 ] = pl[ 1 ];
							b->planes[ k ][ 2 ] = pl[ 2 ];
							b->planes[ k ][ 3 ] = pl[ 3 ];
						}
						bplnCursor += db.numPlanes;
					}

					brushTable[ bi ] = b;
				}
			}
			model->brushMemory = ( int )brushBytes;
		}

		// Nodes + PREF + BREF (iterative pre-order preserving exact P2b.7.0 head-to-tail order)
		cm_node_t* nodesBase = NULL;
		cm_polygonRef_t* polyRefsBase = NULL;
		cm_brushRef_t* brushRefsBase = NULL;

		if( desc.numNodes > 0u )
		{
			size_t nodesOff = 0;
			SlabReserve( writeCursor, ( size_t )desc.numNodes * sizeof( cm_node_t ), alignof( cm_node_t ), &nodesOff );
			nodesBase = ( cm_node_t* )( slabMem + nodesOff );
		}
		if( desc.numPolyRefs > 0u )
		{
			size_t prefOff = 0;
			SlabReserve( writeCursor, ( size_t )desc.numPolyRefs * sizeof( cm_polygonRef_t ), alignof( cm_polygonRef_t ), &prefOff );
			polyRefsBase = ( cm_polygonRef_t* )( slabMem + prefOff );
		}
		if( desc.numBrushRefs > 0u )
		{
			size_t brefOff = 0;
			SlabReserve( writeCursor, ( size_t )desc.numBrushRefs * sizeof( cm_brushRef_t ), alignof( cm_brushRef_t ), &brefOff );
			brushRefsBase = ( cm_brushRef_t* )( slabMem + brefOff );
		}

		if( desc.numNodes > 0u )
		{
			uint32_t stackTop   = 0u;
			uint32_t prefCursor = 0u;
			uint32_t brefCursor = 0u;

			nodeStack[ stackTop++ ] = { NULL, 0 };

			for( uint32_t ni = 0; ni < desc.numNodes; ++ni )
			{
				if( stackTop == 0u )
				{
					abortSlab();
					SetErrorFmt( outError, "internal error: nodeStack underflow on model[%u]", ( unsigned int )m );
					return false;
				}
				const cmUbcNodeStackEntry_t entry = nodeStack[ --stackTop ];
				const cmUbcNode_t dn = ReadElem<cmUbcNode_t>( secPtr[ SEC_NODE ], desc.firstNode + ni );

				cm_node_t* const node = nodesBase + ni;
				node->planeType     = dn.planeType;
				node->planeDist     = dn.planeDist;
				node->polygons      = NULL;
				node->brushes       = NULL;
				node->parent        = entry.parent;
				node->children[ 0 ] = NULL;
				node->children[ 1 ] = NULL;

				if( entry.parent == NULL )
				{
					model->node = node;
				}
				else
				{
					entry.parent->children[ entry.childIdx ] = node;
				}

				// Preserve exact P2b.7.0 head-to-tail polygon reference order
				cm_polygonRef_t** polyTail = &node->polygons;
				for( uint32_t k = 0; k < dn.numPolyRefs; ++k )
				{
					const uint32_t pIdx = ReadElem<uint32_t>( secPtr[ SEC_PREF ], desc.firstPolyRef + dn.firstPolyRef + k );
					cm_polygonRef_t* const pref = polyRefsBase + prefCursor++;
					pref->p    = model->polygonsById[ pIdx ];
					pref->next = NULL;
					*polyTail  = pref;
					polyTail   = &pref->next;
				}

				// Preserve exact P2b.7.0 head-to-tail brush reference order
				cm_brushRef_t** brushTail = &node->brushes;
				for( uint32_t k = 0; k < dn.numBrushRefs; ++k )
				{
					const uint32_t bIdx = ReadElem<uint32_t>( secPtr[ SEC_BREF ], desc.firstBrushRef + dn.firstBrushRef + k );
					cm_brushRef_t* const bref = brushRefsBase + brefCursor++;
					bref->b    = brushTable[ bIdx ];
					bref->next = NULL;
					*brushTail = bref;
					brushTail  = &bref->next;
				}

				if( dn.planeType != -1 )
				{
					nodeStack[ stackTop++ ] = { node, 1 };
					nodeStack[ stackTop++ ] = { node, 0 };
				}
			}

			if( stackTop != 0u )
			{
				abortSlab();
				SetErrorFmt( outError, "internal error: unbalanced nodeStack after model[%u]", ( unsigned int )m );
				return false;
			}
		}

		// WP-SL4: Stamp base + sharelocked records into pre-laid-out model 0 slab and run mandatory B-30 digest check
		if( isShareModel0 )
		{
			if( !CM_ShareStampAndVerifyModel0( sharePlan, model, brushTable, matTable, desc,
											   secPtr[ SEC_VERT ], secPtr[ SEC_EDGE ],
											   secPtr[ SEC_POLY ], secPtr[ SEC_PEDG ],
											   secPtr[ SEC_BRSH ], secPtr[ SEC_BPLN ],
											   cmshSize, outError ) )
			{
				abortSlab();
				return false;
			}
		}
		else if( anyPolyContentsChanged )
		{
			// Non-recursive live material contents refresh (avoids CM_GetNodeContents stack recursion)
			model->contents = liveContents;
		}

		model->usedMemory =
			( int64 )model->numVertices * ( int64 )sizeof( cm_vertex_t ) +
			( int64 )model->numEdges * ( int64 )sizeof( cm_edge_t ) +
			( int64 )model->polygonMemory +
			( int64 )model->brushMemory +
			( int64 )model->numNodes * ( int64 )sizeof( cm_node_t ) +
			( int64 )model->numPolygonRefs * ( int64 )sizeof( cm_polygonRef_t ) +
			( int64 )model->numBrushRefs * ( int64 )sizeof( cm_brushRef_t );

		outModels[ m ] = model;
	}

	assert( writeCursor == totalSlabBytes );
	outNumModels = ( int )numModels;
	return true;
}

/*
===============================================================================
	LoadUbcCollisionFromFile
===============================================================================
*/
bool LoadUbcCollisionFromFile( idFile* file,
							   const char expectedAssetType[ 4 ],
							   unsigned int expectedMapCRC,
							   cm_model_t** outModels,
							   int maxOutModels,
							   int& outNumModels,
							   ubcHeader_t* outHeader,
							   idStr* outError )
{
	outNumModels = 0;
	if( outError != NULL )
	{
		outError->Clear();
	}
	if( file == NULL )
	{
		SetErrorFmt( outError, "null idFile pointer" );
		return false;
	}
	if( expectedAssetType == NULL || !UbcIsPrintableFourCC( expectedAssetType ) )
	{
		SetErrorFmt( outError, "invalid expectedAssetType" );
		return false;
	}

	char expectedFourCC[ 5 ] =
	{
		expectedAssetType[ 0 ],
		expectedAssetType[ 1 ],
		expectedAssetType[ 2 ],
		expectedAssetType[ 3 ],
		'\0'
	};

	idBinContainerReader reader;
	if( !reader.OpenFromFile( file, expectedFourCC, CM_UBC_FORMAT_VERSION, CM_UBC_FORMAT_VERSION ) )
	{
		SetErrorFmt( outError, "OpenFromFile failed: %s", reader.GetLastError() );
		return false;
	}

	if( outHeader != NULL )
	{
		*outHeader = reader.GetHeader();
	}

	return LoadUbcCollisionFromReader( reader, expectedAssetType, expectedMapCRC,
									   outModels, maxOutModels, outNumModels, outError );
}

/*
===============================================================================
	CompareCollisionModels
	Deep structural, geometry, OQ-B4 polygon-ID, and P2b.7.0 ref-order comparator.
===============================================================================
*/
bool CompareCollisionModels( const cm_model_t* a,
							 const cm_model_t* b,
							 float floatEps,
							 float* outMaxFloatDelta,
							 idStr* outDiff,
							 bool allowLiveMaterialContentsRefresh )
{
	float maxDelta = 0.0f;
	auto finish = [&]( bool eq ) -> bool
	{
		if( outMaxFloatDelta != NULL )
		{
			*outMaxFloatDelta = maxDelta;
		}
		return eq;
	};

	if( outDiff != NULL )
	{
		outDiff->Clear();
	}
	if( a == NULL || b == NULL )
	{
		SetErrorFmt( outDiff, "NULL model pointer (%p vs %p)", ( const void* )a, ( const void* )b );
		return finish( false );
	}

	if( idStr::Cmp( a->GetName(), b->GetName() ) != 0 )
	{
		SetErrorFmt( outDiff, "model name mismatch ('%s' vs '%s')", a->GetName(), b->GetName() );
		return finish( false );
	}
	if( !CompareBoundsVal( a->bounds, b->bounds, floatEps, maxDelta, "model.bounds", outDiff ) )
	{
		return finish( false );
	}
	if( a->isConvex != b->isConvex )
	{
		SetErrorFmt( outDiff, "model.isConvex mismatch (%d vs %d)", a->isConvex ? 1 : 0, b->isConvex ? 1 : 0 );
		return finish( false );
	}
	if( a->numVertices != b->numVertices || a->numEdges != b->numEdges ||
		a->numPolygons != b->numPolygons || a->numBrushes != b->numBrushes ||
		a->numNodes != b->numNodes || a->numPolygonRefs != b->numPolygonRefs ||
		a->numBrushRefs != b->numBrushRefs || a->numInternalEdges != b->numInternalEdges ||
		a->numSharpEdges != b->numSharpEdges || a->numRemovedPolys != b->numRemovedPolys ||
		a->numMergedPolys != b->numMergedPolys || a->numPolygonIds != b->numPolygonIds )
	{
		SetErrorFmt( outDiff,
					 "model counts mismatch (v:%d/%d e:%d/%d p:%d/%d b:%d/%d n:%d/%d pr:%d/%d br:%d/%d ie:%d/%d se:%d/%d rp:%d/%d mp:%d/%d pids:%d/%d)",
					 a->numVertices, b->numVertices, a->numEdges, b->numEdges,
					 a->numPolygons, b->numPolygons, a->numBrushes, b->numBrushes,
					 a->numNodes, b->numNodes, a->numPolygonRefs, b->numPolygonRefs,
					 a->numBrushRefs, b->numBrushRefs, a->numInternalEdges, b->numInternalEdges,
					 a->numSharpEdges, b->numSharpEdges, a->numRemovedPolys, b->numRemovedPolys,
					 a->numMergedPolys, b->numMergedPolys, a->numPolygonIds, b->numPolygonIds );
		return finish( false );
	}

	// Vertices
	if( a->numVertices > 0 && ( a->vertices == NULL || b->vertices == NULL ) )
	{
		SetErrorFmt( outDiff, "NULL vertices array with numVertices=%d", a->numVertices );
		return finish( false );
	}
	for( int i = 0; i < a->numVertices; ++i )
	{
		if( !CompareVec3Val( a->vertices[ i ].p, b->vertices[ i ].p, floatEps, maxDelta, "vertex.p", outDiff ) )
		{
			return finish( false );
		}
	}

	// Edges
	if( a->numEdges > 0 && ( a->edges == NULL || b->edges == NULL ) )
	{
		SetErrorFmt( outDiff, "NULL edges array with numEdges=%d", a->numEdges );
		return finish( false );
	}
	for( int i = 0; i < a->numEdges; ++i )
	{
		const cm_edge_t& ea = a->edges[ i ];
		const cm_edge_t& eb = b->edges[ i ];
		if( ea.vertexNum[ 0 ] != eb.vertexNum[ 0 ] || ea.vertexNum[ 1 ] != eb.vertexNum[ 1 ] ||
			ea.internal != eb.internal || ea.numUsers != eb.numUsers )
		{
			SetErrorFmt( outDiff, "edge[%d] mismatch (v:%d,%d/%d,%d int:%u/%u users:%u/%u)",
						 i, ea.vertexNum[ 0 ], ea.vertexNum[ 1 ], eb.vertexNum[ 0 ], eb.vertexNum[ 1 ],
						 ( unsigned int )ea.internal, ( unsigned int )eb.internal,
						 ( unsigned int )ea.numUsers, ( unsigned int )eb.numUsers );
			return finish( false );
		}
		if( !CompareVec3Val( ea.normal, eb.normal, floatEps, maxDelta, "edge.normal", outDiff ) )
		{
			return finish( false );
		}
	}

	// Collect canonical unique primitives (OQ-B4 order)
	std::vector<const cm_polygon_t*>                 polysA, polysB;
	std::unordered_map<const cm_polygon_t*, uint32_t> polyIdxA, polyIdxB;
	std::vector<const cm_brush_t*>                   brushesA, brushesB;
	std::unordered_map<const cm_brush_t*, uint32_t>  brushIdxA, brushIdxB;

	if( !CollectModelPrimitives( a->node, polysA, polyIdxA, brushesA, brushIdxA, outDiff ) ||
		!CollectModelPrimitives( b->node, polysB, polyIdxB, brushesB, brushIdxB, outDiff ) )
	{
		return finish( false );
	}
	if( polysA.size() != polysB.size() || brushesA.size() != brushesB.size() )
	{
		SetErrorFmt( outDiff, "collected primitive counts mismatch (polys %llu/%llu brushes %llu/%llu)",
					 ( unsigned long long )polysA.size(), ( unsigned long long )polysB.size(),
					 ( unsigned long long )brushesA.size(), ( unsigned long long )brushesB.size() );
		return finish( false );
	}

	// Verify OQ-B4 polygonsById ordering and strictly ascending address invariant for slab models
	if( a->numPolygonIds != ( int )polysA.size() || b->numPolygonIds != ( int )polysB.size() )
	{
		SetErrorFmt( outDiff, "numPolygonIds mismatch vs tree polygons (%d/%llu vs %d/%llu)",
					 a->numPolygonIds, ( unsigned long long )polysA.size(),
					 b->numPolygonIds, ( unsigned long long )polysB.size() );
		return finish( false );
	}
	for( size_t i = 0; i < polysA.size(); ++i )
	{
		if( a->polygonsById == NULL || a->polygonsById[ i ] != polysA[ i ] )
		{
			SetErrorFmt( outDiff, "model A polygonsById[%llu] does not match OQ-B4 order", ( unsigned long long )i );
			return finish( false );
		}
		if( b->polygonsById == NULL || b->polygonsById[ i ] != polysB[ i ] )
		{
			SetErrorFmt( outDiff, "model B polygonsById[%llu] does not match OQ-B4 order", ( unsigned long long )i );
			return finish( false );
		}
		if( b->fileSlab != NULL && i > 0u && !( b->polygonsById[ i - 1u ] < b->polygonsById[ i ] ) )
		{
			SetErrorFmt( outDiff, "slab model B polygonsById[%llu] addresses not strictly ascending", ( unsigned long long )i );
			return finish( false );
		}
	}

	// Verify dense checkIndex table invariants (WP-CQ4)
	if( a->numCheckPolys != ( int )polysA.size() || b->numCheckPolys != ( int )polysB.size() ||
		a->numCheckBrushes != ( int )brushesA.size() || b->numCheckBrushes != ( int )brushesB.size() )
	{
		SetErrorFmt( outDiff, "checkIndex counts mismatch (polys %d/%llu vs %d/%llu, brushes %d/%llu vs %d/%llu)",
					 a->numCheckPolys, ( unsigned long long )polysA.size(),
					 b->numCheckPolys, ( unsigned long long )polysB.size(),
					 a->numCheckBrushes, ( unsigned long long )brushesA.size(),
					 b->numCheckBrushes, ( unsigned long long )brushesB.size() );
		return finish( false );
	}

	// Compare every polygon
	bool anyLiveRefresh = false;
	int expectedModelContents = 0;
	for( size_t i = 0; i < polysA.size(); ++i )
	{
		const cm_polygon_t* pa = polysA[ i ];
		const cm_polygon_t* pb = polysB[ i ];
		if( pa->checkIndex < 0 || pa->checkIndex >= a->numCheckPolys ||
			pb->checkIndex < 0 || pb->checkIndex >= b->numCheckPolys )
		{
			SetErrorFmt( outDiff, "poly[%llu] invalid checkIndex (%d/%d vs %d/%d)",
						 ( unsigned long long )i, pa->checkIndex, a->numCheckPolys, pb->checkIndex, b->numCheckPolys );
			return finish( false );
		}
		if( !CompareMaterialPtr( pa->material, pb->material, "polygon", outDiff ) )
		{
			return finish( false );
		}
		const int expectedPolyContents = ( allowLiveMaterialContentsRefresh && pa->material != NULL )
											 ? pa->material->GetContentFlags()
											 : pa->contents;
		if( expectedPolyContents != pa->contents )
		{
			anyLiveRefresh = true;
		}
		expectedModelContents |= expectedPolyContents;
		if( pb->contents != expectedPolyContents || pa->numEdges != pb->numEdges )
		{
			SetErrorFmt( outDiff, "poly[%llu] contents/numEdges mismatch (0x%x/%d vs 0x%x/%d)",
						 ( unsigned long long )i,
						 ( unsigned int )expectedPolyContents, pa->numEdges,
						 ( unsigned int )pb->contents, pb->numEdges );
			return finish( false );
		}
		for( int e = 0; e < pa->numEdges; ++e )
		{
			if( pa->edges[ e ] != pb->edges[ e ] )
			{
				SetErrorFmt( outDiff, "poly[%llu].edges[%d] mismatch (%d vs %d)",
							 ( unsigned long long )i, e, pa->edges[ e ], pb->edges[ e ] );
				return finish( false );
			}
		}
		if( !CompareBoundsVal( pa->bounds, pb->bounds, floatEps, maxDelta, "polygon.bounds", outDiff ) ||
			!ComparePlaneVal( pa->plane, pb->plane, floatEps, maxDelta, "polygon.plane", outDiff ) )
		{
			return finish( false );
		}
	}

	// Compare every brush
	for( size_t i = 0; i < brushesA.size(); ++i )
	{
		const cm_brush_t* ba = brushesA[ i ];
		const cm_brush_t* bb = brushesB[ i ];
		if( ba->checkIndex < 0 || ba->checkIndex >= a->numCheckBrushes ||
			bb->checkIndex < 0 || bb->checkIndex >= b->numCheckBrushes )
		{
			SetErrorFmt( outDiff, "brush[%llu] invalid checkIndex (%d/%d vs %d/%d)",
						 ( unsigned long long )i, ba->checkIndex, a->numCheckBrushes, bb->checkIndex, b->numCheckBrushes );
			return finish( false );
		}
		if( !CompareMaterialPtr( ba->material, bb->material, "brush", outDiff ) )
		{
			return finish( false );
		}
		expectedModelContents |= ba->contents;
		if( ba->contents != bb->contents || ba->primitiveNum != bb->primitiveNum || ba->numPlanes != bb->numPlanes )
		{
			SetErrorFmt( outDiff, "brush[%llu] header mismatch (c:0x%x/0x%x prim:%d/%d planes:%d/%d)",
						 ( unsigned long long )i,
						 ( unsigned int )ba->contents, ( unsigned int )bb->contents,
						 ba->primitiveNum, bb->primitiveNum, ba->numPlanes, bb->numPlanes );
			return finish( false );
		}
		if( !CompareBoundsVal( ba->bounds, bb->bounds, floatEps, maxDelta, "brush.bounds", outDiff ) )
		{
			return finish( false );
		}
		for( int p = 0; p < ba->numPlanes; ++p )
		{
			if( !ComparePlaneVal( ba->planes[ p ], bb->planes[ p ], floatEps, maxDelta, "brush.plane", outDiff ) )
			{
				return finish( false );
			}
		}
	}

	const int expectedModelC = ( allowLiveMaterialContentsRefresh && anyLiveRefresh )
								   ? expectedModelContents
								   : a->contents;
	if( b->contents != expectedModelC )
	{
		SetErrorFmt( outDiff, "model.contents mismatch (0x%x vs 0x%x)",
					 ( unsigned int )expectedModelC, ( unsigned int )b->contents );
		return finish( false );
	}

	// Lockstep iterative pre-order BSP tree & P2b.7.0 ref-order comparison
	if( ( a->node == NULL ) != ( b->node == NULL ) )
	{
		SetErrorFmt( outDiff, "root node NULL mismatch" );
		return finish( false );
	}
	if( a->node != NULL )
	{
		struct nodeCmpEntry_t
		{
			const cm_node_t* na;
			const cm_node_t* nb;
			const cm_node_t* parentA;
			const cm_node_t* parentB;
		};
		std::vector<nodeCmpEntry_t> stack;
		stack.reserve( 64 );
		stack.push_back( { a->node, b->node, NULL, NULL } );

		uint32_t nodeIdx = 0u;
		while( !stack.empty() )
		{
			const nodeCmpEntry_t cur = stack.back();
			stack.pop_back();

			if( cur.na->parent != cur.parentA || cur.nb->parent != cur.parentB )
			{
				SetErrorFmt( outDiff, "node[%u] parent pointer mismatch", ( unsigned int )nodeIdx );
				return finish( false );
			}
			if( cur.na->planeType != cur.nb->planeType )
			{
				SetErrorFmt( outDiff, "node[%u] planeType mismatch (%d vs %d)",
							 ( unsigned int )nodeIdx, cur.na->planeType, cur.nb->planeType );
				return finish( false );
			}
			if( !CompareFloatVal( cur.na->planeDist, cur.nb->planeDist, floatEps, maxDelta, "node.planeDist", outDiff ) )
			{
				return finish( false );
			}

			// Exact P2b.7.0 head-to-tail polygon reference order
			const cm_polygonRef_t* prefA = cur.na->polygons;
			const cm_polygonRef_t* prefB = cur.nb->polygons;
			uint32_t prPos = 0u;
			while( prefA != NULL || prefB != NULL )
			{
				while( prefA != NULL && prefA->p == NULL )
				{
					prefA = prefA->next;
				}
				while( prefB != NULL && prefB->p == NULL )
				{
					prefB = prefB->next;
				}
				if( ( prefA == NULL ) != ( prefB == NULL ) )
				{
					SetErrorFmt( outDiff, "node[%u] polyRef chain length mismatch at pos %u",
								 ( unsigned int )nodeIdx, ( unsigned int )prPos );
					return finish( false );
				}
				if( prefA == NULL )
				{
					break;
				}
				const uint32_t idA = polyIdxA[ prefA->p ];
				const uint32_t idB = polyIdxB[ prefB->p ];
				if( idA != idB )
				{
					SetErrorFmt( outDiff, "node[%u] polyRef[%u] P2b.7.0 order mismatch (poly %u vs %u)",
								 ( unsigned int )nodeIdx, ( unsigned int )prPos,
								 ( unsigned int )idA, ( unsigned int )idB );
					return finish( false );
				}
				prefA = prefA->next;
				prefB = prefB->next;
				++prPos;
			}

			// Exact P2b.7.0 head-to-tail brush reference order
			const cm_brushRef_t* brefA = cur.na->brushes;
			const cm_brushRef_t* brefB = cur.nb->brushes;
			uint32_t brPos = 0u;
			while( brefA != NULL || brefB != NULL )
			{
				while( brefA != NULL && brefA->b == NULL )
				{
					brefA = brefA->next;
				}
				while( brefB != NULL && brefB->b == NULL )
				{
					brefB = brefB->next;
				}
				if( ( brefA == NULL ) != ( brefB == NULL ) )
				{
					SetErrorFmt( outDiff, "node[%u] brushRef chain length mismatch at pos %u",
								 ( unsigned int )nodeIdx, ( unsigned int )brPos );
					return finish( false );
				}
				if( brefA == NULL )
				{
					break;
				}
				const uint32_t idA = brushIdxA[ brefA->b ];
				const uint32_t idB = brushIdxB[ brefB->b ];
				if( idA != idB )
				{
					SetErrorFmt( outDiff, "node[%u] brushRef[%u] P2b.7.0 order mismatch (brush %u vs %u)",
								 ( unsigned int )nodeIdx, ( unsigned int )brPos,
								 ( unsigned int )idA, ( unsigned int )idB );
					return finish( false );
				}
				brefA = brefA->next;
				brefB = brefB->next;
				++brPos;
			}

			if( cur.na->planeType != -1 )
			{
				if( cur.na->children[ 0 ] == NULL || cur.na->children[ 1 ] == NULL ||
					cur.nb->children[ 0 ] == NULL || cur.nb->children[ 1 ] == NULL )
				{
					SetErrorFmt( outDiff, "node[%u] internal node has NULL child", ( unsigned int )nodeIdx );
					return finish( false );
				}
				stack.push_back( { cur.na->children[ 1 ], cur.nb->children[ 1 ], cur.na, cur.nb } );
				stack.push_back( { cur.na->children[ 0 ], cur.nb->children[ 0 ], cur.na, cur.nb } );
			}
			++nodeIdx;
		}
	}

	return finish( true );
}

/*
===============================================================================
	idCollisionModelManagerLocal UBC1 Wrappers
===============================================================================
*/
bool idCollisionModelManagerLocal::WriteUbcCollisionModelsFile( const char* relPath,
																const char* basePath,
																const char assetType[ 4 ],
																cm_model_t* const* modelArray,
																int modelCount,
																unsigned int mapFileCRC,
																bool fromSourceCache,
																ID_TIME_T sourceTimestamp,
																uint64 sourceLength,
																bool durableSync,
																idStr* outError )
{
	return WriteUbcCollisionFile( relPath, basePath, assetType, modelArray, modelCount,
								  ( uint32_t )mapFileCRC, fromSourceCache,
								  ( int64_t )sourceTimestamp, ( uint64_t )sourceLength,
								  durableSync, outError );
}

bool idCollisionModelManagerLocal::LoadUbcCollisionModelsFromFile( idFile* file,
																   const char expectedAssetType[ 4 ],
																   unsigned int expectedMapCRC,
																   cm_model_t** outModels,
																   int maxOutModels,
																   int& outNumModels,
																   idStr* outError )
{
	return LoadUbcCollisionFromFile( file, expectedAssetType, expectedMapCRC,
									 outModels, maxOutModels, outNumModels, NULL, outError );
}

