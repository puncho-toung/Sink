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

#include "CollisionModel_ubc.h"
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

extern idCollisionModelManagerLocal	collisionModelManagerLocal;

void	CM_GetNodeBounds( idBounds* bounds, cm_node_t* node );
int		CM_GetNodeContents( cm_node_t* node );

idCVar cm_writeBinary( "cm_writeBinary", "0", CVAR_SYSTEM | CVAR_BOOL,
					   "WP-BC1: 0 = write canonical ASCII .cm + UBC1 generated/*.bcm (default until Gate BC-FLOAT); 1 = write direct UBC1 CMBF v2 binary .cm" );
idCVar cm_binaryVerify( "cm_binaryVerify", "0", CVAR_SYSTEM | CVAR_BOOL,
						"WP-BC1: verify written UBC1 collision containers against in-memory models" );

namespace
{

static constexpr uint16_t CM_UBC_SECTION_VERSION     = 1u;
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

// Recomputes all section CRCs, sectionsCRC32, and headerCRC32 in a raw UBC1 buffer (for fuzz tests).
bool RecomputeAllUbcCRCs( std::vector<byte>& buf )
{
	if( buf.size() < sizeof( ubcHeader_t ) )
	{
		return false;
	}
	ubcHeader_t hdr;
	std::memcpy( &hdr, buf.data(), sizeof( hdr ) );
	const size_t dirBytes = ( size_t )hdr.numSections * sizeof( ubcSectionEntry_t );
	if( hdr.numSections > UBC_MAX_SECTIONS || sizeof( ubcHeader_t ) + dirBytes > buf.size() )
	{
		return false;
	}
	for( uint16_t i = 0; i < hdr.numSections; ++i )
	{
		ubcSectionEntry_t sec;
		const size_t entryOff = sizeof( ubcHeader_t ) + ( size_t )i * sizeof( ubcSectionEntry_t );
		std::memcpy( &sec, buf.data() + entryOff, sizeof( sec ) );
		if( ( sec.flags & UBC_SEC_FLAG_HAS_CRC32 ) != 0 &&
			sec.size <= buf.size() && sec.offset <= buf.size() - sec.size )
		{
			sec.crc32 = UbcCRC32( buf.data() + ( size_t )sec.offset, ( size_t )sec.size );
			std::memcpy( buf.data() + entryOff, &sec, sizeof( sec ) );
		}
	}
	hdr.totalFileBytes = ( uint64_t )buf.size();
	hdr.sectionsCRC32 = ( dirBytes > 0 ) ? UbcCRC32( buf.data() + sizeof( ubcHeader_t ), dirBytes ) : UbcCRC32( NULL, 0 );
	hdr.headerCRC32 = UbcCRC32( &hdr, offsetof( ubcHeader_t, headerCRC32 ) );
	std::memcpy( buf.data(), &hdr, sizeof( hdr ) );
	return true;
}

bool FindRawSection( const std::vector<byte>& buf, const char fourCC[ 4 ], ubcSectionEntry_t& outSec )
{
	if( buf.size() < sizeof( ubcHeader_t ) )
	{
		return false;
	}
	ubcHeader_t hdr;
	std::memcpy( &hdr, buf.data(), sizeof( hdr ) );
	const size_t dirBytes = ( size_t )hdr.numSections * sizeof( ubcSectionEntry_t );
	if( hdr.numSections > UBC_MAX_SECTIONS || sizeof( ubcHeader_t ) + dirBytes > buf.size() )
	{
		return false;
	}
	for( uint16_t i = 0; i < hdr.numSections; ++i )
	{
		ubcSectionEntry_t sec;
		std::memcpy( &sec, buf.data() + sizeof( ubcHeader_t ) + ( size_t )i * sizeof( ubcSectionEntry_t ), sizeof( sec ) );
		if( std::memcmp( sec.fourCC, fourCC, 4 ) == 0 )
		{
			outSec = sec;
			return true;
		}
	}
	return false;
}

bool ModelHasNullPolygonMaterial( const cm_model_t* model )
{
	if( model == NULL || model->node == NULL )
	{
		return false;
	}
	std::vector<const cm_node_t*> stack;
	stack.push_back( model->node );
	while( !stack.empty() )
	{
		const cm_node_t* n = stack.back();
		stack.pop_back();
		for( const cm_polygonRef_t* pref = n->polygons; pref != NULL; pref = pref->next )
		{
			if( pref->p != NULL && pref->p->material == NULL )
			{
				return true;
			}
		}
		if( n->planeType != -1 )
		{
			if( n->children[ 1 ] != NULL )
			{
				stack.push_back( n->children[ 1 ] );
			}
			if( n->children[ 0 ] != NULL )
			{
				stack.push_back( n->children[ 0 ] );
			}
		}
	}
	return false;
}

// Writes an empty model block (node == NULL) cleanly in ASCII .cm syntax.
void WriteEmptyCollisionModelText( idFile* fp, const cm_model_t* model )
{
	fp->WriteFloatString( "collisionModel \"%s\" {\n", model->GetName() );
	fp->WriteFloatString( "\tvertices { /* numVertices = */ 0\n\t}\n" );
	fp->WriteFloatString( "\tedges { /* numEdges = */ 0\n\t}\n" );
	fp->WriteFloatString( "\tnodes {\n\t( -1 0 )\n\t}\n" );
	fp->WriteFloatString( "\tpolygons /* polygonMemory = */ 0 {\n\t}\n" );
	fp->WriteFloatString( "\tbrushes /* brushMemory = */ 0 {\n\t}\n" );
	fp->WriteFloatString( "}\n" );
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

/*
===============================================================================
	idCollisionModelManagerLocal::VerifyBinaryCommand (`cmVerifyBinary`)
===============================================================================
*/
void idCollisionModelManagerLocal::VerifyBinaryCommand( const idCmdArgs& args )
{
	( void )args;

	int failures = 0;
	auto reportLine = [&]( const char* name, bool ok, const char* detail = NULL )
	{
		if( ok )
		{
			if( detail != NULL && detail[ 0 ] != '\0' )
			{
				common->Printf( "  [PASS] %s (%s)\n", name, detail );
			}
			else
			{
				common->Printf( "  [PASS] %s\n", name );
			}
		}
		else
		{
			++failures;
			if( detail != NULL && detail[ 0 ] != '\0' )
			{
				common->Printf( "  [FAIL] %s: %s\n", name, detail );
			}
			else
			{
				common->Printf( "  [FAIL] %s\n", name );
			}
		}
	};

	common->Printf( "=== cmVerifyBinary (WP-BC1 / WP-CQ6 / UBC1 v%u) ===\n", ( unsigned int )CM_UBC_FORMAT_VERSION );

	// RAII owner for temporary cm_model_t* arrays freed via FreeModel
	struct scopedModels_t
	{
		idCollisionModelManagerLocal* mgr;
		std::vector<cm_model_t*>      list;

		explicit scopedModels_t( idCollisionModelManagerLocal* inMgr ) : mgr( inMgr ) {}
		~scopedModels_t() { Clear(); }

		void Clear()
		{
			for( size_t i = 0; i < list.size(); ++i )
			{
				if( list[ i ] != NULL )
				{
					mgr->FreeModel( list[ i ] );
					list[ i ] = NULL;
				}
			}
			list.clear();
		}
	};

	auto pickSolidMaterial = [&]() -> const idMaterial*
	{
		const idMaterial* mat = NULL;
		if( declManager != NULL )
		{
			mat = declManager->FindMaterial( "textures/common/caulk", false );
			if( mat == NULL || mat->GetContentFlags() == 0 )
			{
				mat = declManager->FindMaterial( "_default" );
			}
		}
		return mat;
	};

	// Synthesize a valid solid box model (8 verts, 13 edges, 6 polys, 1 brush, 3-node BSP tree)
	auto buildSyntheticSolidBox = [&]( const char* name ) -> cm_model_t*
	{
		const idMaterial* solidMat = pickSolidMaterial();
		const int solidContents = ( solidMat != NULL ) ? solidMat->GetContentFlags() : CONTENTS_SOLID;

		cm_model_t* m = AllocModel();
		m->name     = name;
		m->isConvex = false;

		m->numVertices = 8;
		m->maxVertices = 8;
		m->vertices = ( cm_vertex_t* )Mem_ClearedAlloc( 8 * sizeof( cm_vertex_t ), TAG_COLLISION );
		const float coords[ 8 ][ 3 ] =
		{
			{ -16.0f, -16.0f, -16.0f }, {  16.0f, -16.0f, -16.0f },
			{  16.0f,  16.0f, -16.0f }, { -16.0f,  16.0f, -16.0f },
			{ -16.0f, -16.0f,  16.0f }, {  16.0f, -16.0f,  16.0f },
			{  16.0f,  16.0f,  16.0f }, { -16.0f,  16.0f,  16.0f }
		};
		for( int i = 0; i < 8; ++i )
		{
			m->vertices[ i ].p.Set( coords[ i ][ 0 ], coords[ i ][ 1 ], coords[ i ][ 2 ] );
		}

		// Edge 0 is dummy; edges 1..12 are the 12 cube edges
		m->numEdges = 13;
		m->maxEdges = 13;
		m->edges = ( cm_edge_t* )Mem_ClearedAlloc( 13 * sizeof( cm_edge_t ), TAG_COLLISION );
		const int edgeVerts[ 12 ][ 2 ] =
		{
			{ 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 }, // bottom: 1..4
			{ 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 }, // top:    5..8
			{ 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 }  // sides:  9..12
		};
		for( int i = 0; i < 12; ++i )
		{
			m->edges[ i + 1 ].vertexNum[ 0 ] = edgeVerts[ i ][ 0 ];
			m->edges[ i + 1 ].vertexNum[ 1 ] = edgeVerts[ i ][ 1 ];
			m->edges[ i + 1 ].internal = 0;
			m->edges[ i + 1 ].numUsers = 2;
		}

		// 3-node axial BSP tree split at x = 0
		cm_node_t* root = AllocNode( m, NODE_BLOCK_SIZE_SMALL );
		cm_node_t* c0   = AllocNode( m, NODE_BLOCK_SIZE_SMALL );
		cm_node_t* c1   = AllocNode( m, NODE_BLOCK_SIZE_SMALL );
		root->planeType = 0;
		root->planeDist = 0.0f;
		root->parent    = NULL;
		root->children[ 0 ] = c0;
		root->children[ 1 ] = c1;
		c0->planeType = -1;
		c0->planeDist = 0.0f;
		c0->parent    = root;
		c1->planeType = -1;
		c1->planeDist = 0.0f;
		c1->parent    = root;
		m->node     = root;
		m->numNodes = 3;

		struct faceDef_t
		{
			int   e[ 4 ];
			float n[ 3 ];
			float dist;
		};
		const faceDef_t faces[ 6 ] =
		{
			{ {  1,  2,  3,  4 }, {  0.0f,  0.0f, -1.0f }, 16.0f }, // -Z
			{ {  5,  6,  7,  8 }, {  0.0f,  0.0f,  1.0f }, 16.0f }, // +Z
			{ {  1, 10, -5, -9 }, {  0.0f, -1.0f,  0.0f }, 16.0f }, // -Y
			{ {  3, 12, -7,-11 }, {  0.0f,  1.0f,  0.0f }, 16.0f }, // +Y
			{ {  2, 11, -6,-10 }, {  1.0f,  0.0f,  0.0f }, 16.0f }, // +X
			{ {  4,  9, -8,-12 }, { -1.0f,  0.0f,  0.0f }, 16.0f }  // -X
		};

		for( int fi = 0; fi < 6; ++fi )
		{
			cm_polygon_t* p = AllocPolygon( m, 4 );
			p->numEdges   = 4;
			p->checkIndex = -1;
			p->material   = solidMat;
			p->contents   = solidContents;
			p->plane.SetNormal( idVec3( faces[ fi ].n[ 0 ], faces[ fi ].n[ 1 ], faces[ fi ].n[ 2 ] ) );
			p->plane.SetDist( faces[ fi ].dist );
			p->bounds.Clear();
			for( int k = 0; k < 4; ++k )
			{
				p->edges[ k ] = faces[ fi ].e[ k ];
				const int ae = ( p->edges[ k ] < 0 ) ? -p->edges[ k ] : p->edges[ k ];
				p->bounds.AddPoint( m->vertices[ m->edges[ ae ].vertexNum[ 0 ] ].p );
				p->bounds.AddPoint( m->vertices[ m->edges[ ae ].vertexNum[ 1 ] ].p );
			}
			R_FilterPolygonIntoTree( m, m->node, NULL, p );
		}

		// 1 solid brush (NULL material) with 6 planes
		cm_brush_t* b = AllocBrush( m, 6 );
		b->checkIndex   = -1;
		b->contents     = CONTENTS_SOLID;
		b->material     = NULL;
		b->primitiveNum = 0;
		b->numPlanes    = 6;
		b->bounds[ 0 ].Set( -16.0f, -16.0f, -16.0f );
		b->bounds[ 1 ].Set(  16.0f,  16.0f,  16.0f );
		for( int fi = 0; fi < 6; ++fi )
		{
			b->planes[ fi ].SetNormal( idVec3( faces[ fi ].n[ 0 ], faces[ fi ].n[ 1 ], faces[ fi ].n[ 2 ] ) );
			b->planes[ fi ].SetDist( faces[ fi ].dist );
		}
		R_FilterBrushIntoTree( m, m->node, NULL, b );

		CalculateEdgeNormals( m, m->node );
		CM_GetNodeBounds( &m->bounds, m->node );
		m->contents = CM_GetNodeContents( m->node );
		m->usedMemory = ( int )(
			( size_t )m->numVertices * sizeof( cm_vertex_t ) +
			( size_t )m->numEdges * sizeof( cm_edge_t ) +
			( size_t )m->polygonMemory +
			( size_t )m->brushMemory +
			( size_t )m->numNodes * sizeof( cm_node_t ) +
			( size_t )m->numPolygonRefs * sizeof( cm_polygonRef_t ) +
			( size_t )m->numBrushRefs * sizeof( cm_brushRef_t ) );
		NumberPolygons( m );
		AssignCheckIndices( m );
		return m;
	};

	// Synthesize a valid model containing a NULL-material polygon, a solid-material polygon,
	// a NULL-material brush, isConvex=true, and a 3-node BSP tree.
	auto buildSyntheticMixedModel = [&]( const char* name ) -> cm_model_t*
	{
		const idMaterial* solidMat = pickSolidMaterial();
		const int solidContents = ( solidMat != NULL ) ? solidMat->GetContentFlags() : CONTENTS_SOLID;

		cm_model_t* m = AllocModel();
		m->name     = name;
		m->isConvex = true;

		m->numVertices = 4;
		m->maxVertices = 4;
		m->vertices = ( cm_vertex_t* )Mem_ClearedAlloc( 4 * sizeof( cm_vertex_t ), TAG_COLLISION );
		m->vertices[ 0 ].p.Set( -8.0f, -8.0f, 0.0f );
		m->vertices[ 1 ].p.Set(  8.0f, -8.0f, 0.0f );
		m->vertices[ 2 ].p.Set(  8.0f,  8.0f, 0.0f );
		m->vertices[ 3 ].p.Set( -8.0f,  8.0f, 0.0f );

		m->numEdges = 5;
		m->maxEdges = 5;
		m->edges = ( cm_edge_t* )Mem_ClearedAlloc( 5 * sizeof( cm_edge_t ), TAG_COLLISION );
		const int ev[ 4 ][ 2 ] = { { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 } };
		for( int i = 0; i < 4; ++i )
		{
			m->edges[ i + 1 ].vertexNum[ 0 ] = ev[ i ][ 0 ];
			m->edges[ i + 1 ].vertexNum[ 1 ] = ev[ i ][ 1 ];
			m->edges[ i + 1 ].internal = 0;
			m->edges[ i + 1 ].numUsers = 2;
		}

		cm_node_t* root = AllocNode( m, NODE_BLOCK_SIZE_SMALL );
		cm_node_t* c0   = AllocNode( m, NODE_BLOCK_SIZE_SMALL );
		cm_node_t* c1   = AllocNode( m, NODE_BLOCK_SIZE_SMALL );
		root->planeType = 0;
		root->planeDist = 0.0f;
		root->parent    = NULL;
		root->children[ 0 ] = c0;
		root->children[ 1 ] = c1;
		c0->planeType = -1;
		c0->planeDist = 0.0f;
		c0->parent    = root;
		c1->planeType = -1;
		c1->planeDist = 0.0f;
		c1->parent    = root;
		m->node     = root;
		m->numNodes = 3;

		// Filter solid polygon FIRST, then NULL-material polygon SECOND so AddPolygonToNode
		// prepending places NULL-material polygon at head (OQ-B4 id 0) and solid at id 1.
		cm_polygon_t* p1 = AllocPolygon( m, 4 );
		p1->numEdges   = 4;
		p1->checkIndex = -1;
		p1->material   = solidMat;
		p1->contents   = solidContents;
		p1->plane.SetNormal( idVec3( 0.0f, 0.0f, -1.0f ) );
		p1->plane.SetDist( 0.0f );
		p1->bounds[ 0 ].Set( -8.0f, -8.0f, 0.0f );
		p1->bounds[ 1 ].Set(  8.0f,  8.0f, 0.0f );
		p1->edges[ 0 ] = -4; p1->edges[ 1 ] = -3; p1->edges[ 2 ] = -2; p1->edges[ 3 ] = -1;
		R_FilterPolygonIntoTree( m, m->node, NULL, p1 );

		cm_polygon_t* p0 = AllocPolygon( m, 4 );
		p0->numEdges   = 4;
		p0->checkIndex = -1;
		p0->material   = NULL;
		p0->contents   = CONTENTS_SOLID;
		p0->plane.SetNormal( idVec3( 0.0f, 0.0f, 1.0f ) );
		p0->plane.SetDist( 0.0f );
		p0->bounds[ 0 ].Set( -8.0f, -8.0f, 0.0f );
		p0->bounds[ 1 ].Set(  8.0f,  8.0f, 0.0f );
		p0->edges[ 0 ] = 1; p0->edges[ 1 ] = 2; p0->edges[ 2 ] = 3; p0->edges[ 3 ] = 4;
		R_FilterPolygonIntoTree( m, m->node, NULL, p0 );

		// Brush 0: NULL material
		cm_brush_t* b = AllocBrush( m, 6 );
		b->checkIndex   = -1;
		b->contents     = CONTENTS_SOLID;
		b->material     = NULL;
		b->primitiveNum = 3;
		b->numPlanes    = 6;
		b->bounds[ 0 ].Set( -8.0f, -8.0f, -8.0f );
		b->bounds[ 1 ].Set(  8.0f,  8.0f,  8.0f );
		b->planes[ 0 ] = idPlane(  1.0f,  0.0f,  0.0f, -8.0f );
		b->planes[ 1 ] = idPlane( -1.0f,  0.0f,  0.0f, -8.0f );
		b->planes[ 2 ] = idPlane(  0.0f,  1.0f,  0.0f, -8.0f );
		b->planes[ 3 ] = idPlane(  0.0f, -1.0f,  0.0f, -8.0f );
		b->planes[ 4 ] = idPlane(  0.0f,  0.0f,  1.0f, -8.0f );
		b->planes[ 5 ] = idPlane(  0.0f,  0.0f, -1.0f, -8.0f );
		R_FilterBrushIntoTree( m, m->node, NULL, b );

		CalculateEdgeNormals( m, m->node );
		CM_GetNodeBounds( &m->bounds, m->node );
		m->contents = CM_GetNodeContents( m->node );
		m->usedMemory = ( int )(
			( size_t )m->numVertices * sizeof( cm_vertex_t ) +
			( size_t )m->numEdges * sizeof( cm_edge_t ) +
			( size_t )m->polygonMemory +
			( size_t )m->brushMemory +
			( size_t )m->numNodes * sizeof( cm_node_t ) +
			( size_t )m->numPolygonRefs * sizeof( cm_polygonRef_t ) +
			( size_t )m->numBrushRefs * sizeof( cm_brushRef_t ) );
		NumberPolygons( m );
		AssignCheckIndices( m );
		return m;
	};

	auto makeAlignedMemFile = []( const void* srcData, size_t len, idFile_Memory& outMemFile ) -> bool
	{
		if( len == 0u || srcData == NULL )
		{
			return false;
		}
		byte* aligned = ( byte* )Mem_AllocAligned( len, 64, TAG_IDFILE );
		if( aligned == NULL )
		{
			return false;
		}
		std::memcpy( aligned, srcData, len );
		outMemFile.SetData( ( const char* )aligned, ( int )len );
		outMemFile.TakeDataOwnership( 64 );
		return true;
	};

	auto verifyPolygonIdLockstep = [&]( const cm_model_t* srcM, const cm_model_t* rtM, idStr& outErr ) -> bool
	{
		if( ( srcM->node == NULL ) != ( rtM->node == NULL ) )
		{
			outErr = "root node NULL mismatch in PolygonId check";
			return false;
		}
		if( srcM->node == NULL )
		{
			return true;
		}
		struct pair_t { const cm_node_t* a; const cm_node_t* b; };
		std::vector<pair_t> stack;
		stack.push_back( { srcM->node, rtM->node } );
		while( !stack.empty() )
		{
			const pair_t cur = stack.back();
			stack.pop_back();
			const cm_polygonRef_t* pa = cur.a->polygons;
			const cm_polygonRef_t* pb = cur.b->polygons;
			while( pa != NULL && pb != NULL )
			{
				while( pa != NULL && pa->p == NULL ) { pa = pa->next; }
				while( pb != NULL && pb->p == NULL ) { pb = pb->next; }
				if( pa == NULL || pb == NULL )
				{
					break;
				}
				const int idA = PolygonId( srcM, pa->p );
				const int idB = PolygonId( rtM, pb->p );
				if( idA < 0 || idA != idB )
				{
					outErr.Format( "OQ-B4 PolygonId mismatch (%d vs %d)", idA, idB );
					return false;
				}
				pa = pa->next;
				pb = pb->next;
			}
			if( cur.a->planeType != -1 )
			{
				stack.push_back( { cur.a->children[ 1 ], cur.b->children[ 1 ] } );
				stack.push_back( { cur.a->children[ 0 ], cur.b->children[ 0 ] } );
			}
		}
		return true;
	};

	// Choose source models (currently loaded models, or synthesized test models when numModels == 0)
	scopedModels_t syntheticOwned( this );
	std::vector<cm_model_t*> srcModels;
	const bool usingSynthetic = ( numModels <= 0 || models == NULL );
	if( !usingSynthetic )
	{
		srcModels.reserve( ( size_t )numModels );
		for( int i = 0; i < numModels; ++i )
		{
			if( models[ i ] != NULL )
			{
				srcModels.push_back( models[ i ] );
			}
		}
	}
	if( srcModels.empty() )
	{
		cm_model_t* s0 = buildSyntheticSolidBox( "cmVerify_solid" );
		cm_model_t* s1 = buildSyntheticMixedModel( "cmVerify_nullMat" );
		syntheticOwned.list.push_back( s0 );
		syntheticOwned.list.push_back( s1 );
		srcModels.push_back( s0 );
		srcModels.push_back( s1 );
	}

	static constexpr uint32_t kTestMapCRC = 0x12345678u;
	idFile_Memory cmbfRawMem( "cmVerify_cmbf_raw.bcm" );

	// -------------------------------------------------------------------------
	// Check 1 — Round-trip exact parity (CMBF v2 multi-model + CMBM v2 single-model)
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		idStr detail;
		idStr err;

		if( !WriteUbcCollisionToMemory( &cmbfRawMem, CM_UBC_ASSET_MAP,
										srcModels.data(), ( int )srcModels.size(),
										kTestMapCRC, false, 0, 0, &err ) )
		{
			ok = false;
			detail.Format( "WriteUbcCollisionToMemory(CMBF) failed: %s", err.c_str() );
		}

		// Verify ubcHeader_t::sourceCRC @ offset 12 == 0x12345678u
		if( ok )
		{
			if( cmbfRawMem.Length64() < ( int64 )sizeof( ubcHeader_t ) )
			{
				ok = false;
				detail = "CMBF output shorter than 64-byte header";
			}
			else
			{
				uint32_t crcAt12 = 0u;
				std::memcpy( &crcAt12, cmbfRawMem.GetDataPtr() + 12, sizeof( crcAt12 ) );
				if( crcAt12 != kTestMapCRC )
				{
					ok = false;
					detail.Format( "sourceCRC @ 12 mismatch (0x%08x != 0x%08x)",
								   ( unsigned int )crcAt12, ( unsigned int )kTestMapCRC );
				}
			}
		}

		// Round-trip CMBF v2 via 64-B-aligned idFile_Memory (TakeDataOwnership(64))
		if( ok )
		{
			idFile_Memory alignedMem( "cmVerify_cmbf_rt.bcm" );
			if( !makeAlignedMemFile( cmbfRawMem.GetDataPtr(), ( size_t )cmbfRawMem.Length64(), alignedMem ) )
			{
				ok = false;
				detail = "failed allocating 64-B aligned CMBF copy";
			}
			else
			{
				scopedModels_t rtGuard( this );
				rtGuard.list.assign( srcModels.size(), NULL );
				int rtCount = 0;
				if( !LoadUbcCollisionModelsFromFile( &alignedMem, CM_UBC_ASSET_MAP, kTestMapCRC,
													 rtGuard.list.data(), ( int )rtGuard.list.size(), rtCount, &err ) )
				{
					ok = false;
					detail.Format( "LoadUbcCollisionModelsFromFile(CMBF) failed: %s", err.c_str() );
				}
				else if( rtCount != ( int )srcModels.size() )
				{
					ok = false;
					detail.Format( "CMBF loaded count %d != %d", rtCount, ( int )srcModels.size() );
				}
				else
				{
					for( int i = 0; i < rtCount && ok; ++i )
					{
						float maxDelta = 0.0f;
						idStr diff;
						if( !CompareCollisionModels( srcModels[ ( size_t )i ], rtGuard.list[ ( size_t )i ], 0.0f, &maxDelta, &diff, true ) )
						{
							ok = false;
							detail.Format( "CMBF model[%d] '%s' diff: %s", i, srcModels[ ( size_t )i ]->GetName(), diff.c_str() );
						}
						else if( !verifyPolygonIdLockstep( srcModels[ ( size_t )i ], rtGuard.list[ ( size_t )i ], diff ) )
						{
							ok = false;
							detail.Format( "CMBF model[%d] '%s': %s", i, srcModels[ ( size_t )i ]->GetName(), diff.c_str() );
						}
					}
				}
			}
		}

		// Round-trip model 0 as CMBM v2
		if( ok )
		{
			idFile_Memory cmbmRawMem( "cmVerify_cmbm_raw.bcmodel" );
			cm_model_t* singleArr[ 1 ] = { srcModels[ 0 ] };
			if( !WriteUbcCollisionToMemory( &cmbmRawMem, CM_UBC_ASSET_MODEL,
											singleArr, 1, kTestMapCRC, true, 1700000000LL, 4096ULL, &err ) )
			{
				ok = false;
				detail.Format( "WriteUbcCollisionToMemory(CMBM) failed: %s", err.c_str() );
			}
			else
			{
				idFile_Memory alignedCmbm( "cmVerify_cmbm_rt.bcmodel" );
				if( !makeAlignedMemFile( cmbmRawMem.GetDataPtr(), ( size_t )cmbmRawMem.Length64(), alignedCmbm ) )
				{
					ok = false;
					detail = "failed allocating 64-B aligned CMBM copy";
				}
				else
				{
					scopedModels_t rtSingle( this );
					rtSingle.list.assign( 1u, NULL );
					int rtCount = 0;
					if( !LoadUbcCollisionModelsFromFile( &alignedCmbm, CM_UBC_ASSET_MODEL, kTestMapCRC,
														 rtSingle.list.data(), 1, rtCount, &err ) ||
						rtCount != 1 )
					{
						ok = false;
						detail.Format( "LoadUbcCollisionModelsFromFile(CMBM) failed: %s", err.c_str() );
					}
					else
					{
						float maxDelta = 0.0f;
						idStr diff;
						if( !CompareCollisionModels( srcModels[ 0 ], rtSingle.list[ 0 ], 0.0f, &maxDelta, &diff, true ) )
						{
							ok = false;
							detail.Format( "CMBM model[0] diff: %s", diff.c_str() );
						}
						else if( !verifyPolygonIdLockstep( srcModels[ 0 ], rtSingle.list[ 0 ], diff ) )
						{
							ok = false;
							detail.Format( "CMBM model[0]: %s", diff.c_str() );
						}
					}
				}
			}
		}

		if( ok )
		{
			detail.Format( "CMBF %d models + CMBM model[0], sourceCRC=0x%08x, 0.0f delta",
						   ( int )srcModels.size(), ( unsigned int )kTestMapCRC );
		}
		reportLine( "1. Round-trip exact parity (CMBF v2 + CMBM v2 + OQ-B4 + P2b.7.0)", ok, detail.c_str() );
	}

	// -------------------------------------------------------------------------
	// Check 2 — Gate BC-MEM-1 Post-Open Alloc Ceiling
	// -------------------------------------------------------------------------
	{
		bool ok = ( cmbfRawMem.Length64() >= ( int64 )sizeof( ubcHeader_t ) );
		idStr detail;

		if( ok )
		{
			idFile_Memory alignedMem( "cmVerify_mem_ceiling.bcm" );
			if( !makeAlignedMemFile( cmbfRawMem.GetDataPtr(), ( size_t )cmbfRawMem.Length64(), alignedMem ) )
			{
				ok = false;
				detail = "failed allocating 64-B aligned CMBF buffer";
			}
			else
			{
				scopedModels_t rtGuard( this );
				rtGuard.list.assign( srcModels.size(), NULL );
				idStr err;
				int rtCount = 0;

				const unsigned int beforeTotal  = Mem_GetAllocationCount();
				const unsigned int beforeColl   = Mem_GetTagAllocationCount( TAG_COLLISION );
				const unsigned int beforeIdFile = Mem_GetTagAllocationCount( TAG_IDFILE );

				const bool loadedOk = LoadUbcCollisionModelsFromFile( &alignedMem, CM_UBC_ASSET_MAP, kTestMapCRC,
																	  rtGuard.list.data(), ( int )rtGuard.list.size(),
																	  rtCount, &err );

				const unsigned int afterTotal   = Mem_GetAllocationCount();
				const unsigned int afterColl    = Mem_GetTagAllocationCount( TAG_COLLISION );
				const unsigned int afterIdFile  = Mem_GetTagAllocationCount( TAG_IDFILE );

				const unsigned int totalDelta  = afterTotal - beforeTotal;
				const unsigned int collDelta   = afterColl - beforeColl;
				const unsigned int idFileDelta = afterIdFile - beforeIdFile;

				if( !loadedOk || rtCount != ( int )srcModels.size() )
				{
					ok = false;
					detail.Format( "load failed: %s", err.c_str() );
				}
				else if( collDelta > 2u || totalDelta > 2u || idFileDelta != 0u )
				{
					ok = false;
					detail.Format( "ceiling exceeded: collDelta=%u totalDelta=%u idFileDelta=%u (expected coll<=2, total<=2, idFile==0)",
								   collDelta, totalDelta, idFileDelta );
				}
				else
				{
					detail.Format( "collDelta=%u totalDelta=%u idFileDelta=%u models=%d",
								   collDelta, totalDelta, idFileDelta, rtCount );
				}
			}
		}
		else
		{
			detail = "skipped (Check 1 CMBF buffer unavailable)";
		}

		reportLine( "2. Gate BC-MEM-1 post-open alloc ceiling (single-slab + zero-copy)", ok, detail.c_str() );
	}

	// -------------------------------------------------------------------------
	// Check 3 — 15-Case Malformed CMBF v2 Fuzz + Optional MBVH + Required CMSH + materialIdx==-1
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		idStr detail;
		int casesPassed = 0;

		scopedModels_t fuzzBaseOwned( this );
		cm_model_t* fuzzModel = buildSyntheticMixedModel( "cmVerify_fuzz" );
		fuzzBaseOwned.list.push_back( fuzzModel );
		cm_model_t* fuzzArr[ 1 ] = { fuzzModel };

		auto loadRawBuffer = [&]( const std::vector<byte>& buf, const char* expectedType, int& outCount, scopedModels_t& outGuard ) -> bool
		{
			outCount = 0;
			outGuard.Clear();
			outGuard.list.assign( 4u, NULL );
			idFile_Memory mf( "cmVerify_fuzz.bcm", ( const char* )buf.data(), ( int )buf.size() );
			idStr err;
			return LoadUbcCollisionModelsFromFile( &mf, expectedType, 0u, outGuard.list.data(), ( int )outGuard.list.size(), outCount, &err );
		};

		auto expectReject = [&]( const char* caseName, const std::vector<byte>& mutated, const char* expectedType = CM_UBC_ASSET_MAP )
		{
			scopedModels_t tmpGuard( this );
			int cnt = -1;
			const bool accepted = loadRawBuffer( mutated, expectedType, cnt, tmpGuard );
			if( accepted || cnt != 0 )
			{
				ok = false;
				if( detail.IsEmpty() )
				{
					detail.Format( "%s was not cleanly rejected (accepted=%d outNumModels=%d)",
								   caseName, accepted ? 1 : 0, cnt );
				}
			}
			else
			{
				++casesPassed;
			}
		};

		// Build baseline CMBF v2 buffer (with materialIdx == -1 poly & brush)
		idFile_Memory baseMem( "cmVerify_fuzz_base.bcm" );
		idStr baseErr;
		std::vector<byte> baseline;
		if( !WriteUbcCollisionToMemory( &baseMem, CM_UBC_ASSET_MAP, fuzzArr, 1, 0u, false, 0, 0, &baseErr ) )
		{
			ok = false;
			detail.Format( "failed building fuzz baseline: %s", baseErr.c_str() );
		}
		else
		{
			baseline.assign( ( const byte* )baseMem.GetDataPtr(),
							 ( const byte* )baseMem.GetDataPtr() + ( size_t )baseMem.Length64() );
		}

		// Case 1: Baseline opens cleanly and accepts materialIdx == -1 -> NULL material (poly & brush)
		if( ok )
		{
			scopedModels_t g( this );
			int cnt = 0;
			if( !loadRawBuffer( baseline, CM_UBC_ASSET_MAP, cnt, g ) || cnt != 1 ||
				g.list[ 0 ] == NULL || g.list[ 0 ]->numPolygonIds < 2 ||
				g.list[ 0 ]->polygonsById[ 0 ]->material != NULL ||
				g.list[ 0 ]->node == NULL || g.list[ 0 ]->node->brushes == NULL ||
				g.list[ 0 ]->node->brushes->b->material != NULL )
			{
				ok = false;
				detail = "case01_baseline_null_material failed";
			}
			else
			{
				++casesPassed;
			}
		}

		// Case 2: Optional 'MBVH' section (without UBC_SEC_FLAG_REQUIRED) -> ACCEPTED
		if( ok )
		{
			idFile_Memory mbvhMem( "cmVerify_mbvh.bcm" );
			idBinContainerWriter w;
			const byte dummyMbvh[ 16 ] = {};
			if( !w.BeginMemory( &mbvhMem, CM_UBC_ASSET_MAP, CM_UBC_FORMAT_VERSION, 13u,
								UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH ) ||
				!WriteUbcCollisionModelsToWriter( w, CM_UBC_ASSET_MAP, fuzzArr, 1, 0u, 0, 0, NULL, &baseErr ) ||
				!w.WriteSection( "MBVH", dummyMbvh, sizeof( dummyMbvh ), 1u, UBC_SEC_FLAG_HAS_CRC32, 0u ) ||
				!w.Commit() )
			{
				ok = false;
				detail = "case02_optional_MBVH write failed";
			}
			else
			{
				std::vector<byte> buf( ( const byte* )mbvhMem.GetDataPtr(),
									   ( const byte* )mbvhMem.GetDataPtr() + ( size_t )mbvhMem.Length64() );
				scopedModels_t g( this );
				int cnt = 0;
				if( !loadRawBuffer( buf, CM_UBC_ASSET_MAP, cnt, g ) || cnt != 1 )
				{
					ok = false;
					detail = "case02_optional_MBVH was unexpectedly rejected";
				}
				else
				{
					++casesPassed;
				}
			}
		}

		// Case 3: Unknown 'XXXX' section WITH UBC_SEC_FLAG_REQUIRED -> REJECTED
		//         AND stray/unflagged 'CMSH' without CM_UBC_MODEL_FLAG_SHARE_STAMPED -> REJECTED
		if( ok )
		{
			idFile_Memory xxxxMem( "cmVerify_xxxx.bcm" );
			idBinContainerWriter w;
			const byte dummyXxxx[ 16 ] = {};
			if( !w.BeginMemory( &xxxxMem, CM_UBC_ASSET_MAP, CM_UBC_FORMAT_VERSION, 13u,
								UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH ) ||
				!WriteUbcCollisionModelsToWriter( w, CM_UBC_ASSET_MAP, fuzzArr, 1, 0u, 0, 0, NULL, &baseErr ) ||
				!w.WriteSection( "XXXX", dummyXxxx, sizeof( dummyXxxx ), 1u,
								 UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED, 0u ) ||
				!w.Commit() )
			{
				ok = false;
				detail = "case03_required_unknown_XXXX write failed";
			}
			else
			{
				std::vector<byte> buf( ( const byte* )xxxxMem.GetDataPtr(),
									   ( const byte* )xxxxMem.GetDataPtr() + ( size_t )xxxxMem.Length64() );
				expectReject( "case03_required_unknown_XXXX", buf );
			}
		}
		if( ok )
		{
			idFile_Memory cmshMem( "cmVerify_unflagged_cmsh.bcm" );
			idBinContainerWriter w;
			const byte dummyCmsh[ 16 ] = {};
			if( !w.BeginMemory( &cmshMem, CM_UBC_ASSET_MAP, CM_UBC_FORMAT_VERSION, 13u,
								UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH ) ||
				!WriteUbcCollisionModelsToWriter( w, CM_UBC_ASSET_MAP, fuzzArr, 1, 0u, 0, 0, NULL, &baseErr ) ||
				!w.WriteSection( "CMSH", dummyCmsh, sizeof( dummyCmsh ), 1u,
								 UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED, 0u ) ||
				!w.Commit() )
			{
				ok = false;
				detail = "case03b_unflagged_CMSH write failed";
			}
			else
			{
				std::vector<byte> buf( ( const byte* )cmshMem.GetDataPtr(),
									   ( const byte* )cmshMem.GetDataPtr() + ( size_t )cmshMem.Length64() );
				expectReject( "case03b_unflagged_CMSH", buf );
			}
		}

		if( ok )
		{
			ubcSectionEntry_t secModl{}, secStrt{}, secEdge{}, secPoly{}, secPedg{}, secNode{}, secPref{}, secBref{};
			const bool foundSecs =
				FindRawSection( baseline, "MODL", secModl ) &&
				FindRawSection( baseline, "STRT", secStrt ) &&
				FindRawSection( baseline, "EDGE", secEdge ) &&
				FindRawSection( baseline, "POLY", secPoly ) &&
				FindRawSection( baseline, "PEDG", secPedg ) &&
				FindRawSection( baseline, "NODE", secNode ) &&
				FindRawSection( baseline, "PREF", secPref ) &&
				FindRawSection( baseline, "BREF", secBref );

			if( !foundSecs )
			{
				ok = false;
				detail = "baseline missing expected sections";
			}
			else
			{
				// Case 4: Truncated header (< 64 B)
				{
					std::vector<byte> m( baseline.begin(), baseline.begin() + 32 );
					expectReject( "case04_truncated_header", m );
				}

				// Case 5: Wrong assetType ("XXXX")
				{
					std::vector<byte> m = baseline;
					ubcHeader_t h;
					std::memcpy( &h, m.data(), sizeof( h ) );
					std::memcpy( h.assetType, "XXXX", 4 );
					std::memcpy( m.data(), &h, sizeof( h ) );
					RecomputeAllUbcCRCs( m );
					expectReject( "case05_wrong_assetType", m, CM_UBC_ASSET_MAP );
				}

				// Case 6: Bad formatVersion (99)
				{
					std::vector<byte> m = baseline;
					ubcHeader_t h;
					std::memcpy( &h, m.data(), sizeof( h ) );
					h.formatVersion = 99u;
					std::memcpy( m.data(), &h, sizeof( h ) );
					RecomputeAllUbcCRCs( m );
					expectReject( "case06_bad_formatVersion", m );
				}

				// Case 7: Non-zero cmUbcModelDesc_t::reserved[0]
				{
					std::vector<byte> m = baseline;
					cmUbcModelDesc_t d;
					std::memcpy( &d, m.data() + ( size_t )secModl.offset, sizeof( d ) );
					d.reserved[ 0 ] = 1u;
					std::memcpy( m.data() + ( size_t )secModl.offset, &d, sizeof( d ) );
					RecomputeAllUbcCRCs( m );
					expectReject( "case07_nonzero_model_reserved", m );
				}

				// Case 8: OOB materialIndex (999)
				{
					std::vector<byte> m = baseline;
					cmUbcPolygon_t p;
					std::memcpy( &p, m.data() + ( size_t )secPoly.offset, sizeof( p ) );
					p.materialIndex = 999;
					std::memcpy( m.data() + ( size_t )secPoly.offset, &p, sizeof( p ) );
					RecomputeAllUbcCRCs( m );
					expectReject( "case08_oob_materialIndex", m );
				}

				// Case 9: OOB edgeNum (INT32_MIN and numEdges + 5)
				{
					std::vector<byte> m1 = baseline;
					const int32_t badMin = INT32_MIN;
					std::memcpy( m1.data() + ( size_t )secPedg.offset, &badMin, sizeof( badMin ) );
					RecomputeAllUbcCRCs( m1 );
					expectReject( "case09a_edgeNum_INT32_MIN", m1 );

					std::vector<byte> m2 = baseline;
					const int32_t badHigh = ( int32_t )( fuzzModel->numEdges + 5 );
					std::memcpy( m2.data() + ( size_t )secPedg.offset, &badHigh, sizeof( badHigh ) );
					RecomputeAllUbcCRCs( m2 );
					expectReject( "case09b_edgeNum_oob_high", m2 );
				}

				// Case 10: OOB vertexNum (numVertices + 1)
				{
					std::vector<byte> m = baseline;
					cmUbcEdge_t e;
					const size_t e1Off = ( size_t )secEdge.offset + sizeof( cmUbcEdge_t );
					std::memcpy( &e, m.data() + e1Off, sizeof( e ) );
					e.vertexNum[ 0 ] = fuzzModel->numVertices + 1;
					std::memcpy( m.data() + e1Off, &e, sizeof( e ) );
					RecomputeAllUbcCRCs( m );
					expectReject( "case10_oob_vertexNum", m );
				}

				// Case 11: numEdges > CM_MAX_POLYGON_EDGES (CM_MAX_POLYGON_EDGES + 1)
				{
					std::vector<byte> m = baseline;
					cmUbcPolygon_t p;
					std::memcpy( &p, m.data() + ( size_t )secPoly.offset, sizeof( p ) );
					p.numEdges = ( uint16_t )( CM_MAX_POLYGON_EDGES + 1 );
					std::memcpy( m.data() + ( size_t )secPoly.offset, &p, sizeof( p ) );
					RecomputeAllUbcCRCs( m );
					expectReject( "case11_poly_numEdges_gt_max", m );
				}

				// Case 12: Unbalanced node tree (internal node missing child + extra trailing node)
				{
					// 12a: turn last leaf (node 2) into internal node -> missing 2 children
					std::vector<byte> m1 = baseline;
					cmUbcNode_t n2;
					const size_t n2Off = ( size_t )secNode.offset + 2u * sizeof( cmUbcNode_t );
					std::memcpy( &n2, m1.data() + n2Off, sizeof( n2 ) );
					n2.planeType = 0;
					std::memcpy( m1.data() + n2Off, &n2, sizeof( n2 ) );
					RecomputeAllUbcCRCs( m1 );
					expectReject( "case12a_unbalanced_missing_child", m1 );

					// 12b: turn root (node 0) into leaf -> nodes 1 & 2 are extra trailing nodes
					std::vector<byte> m2 = baseline;
					cmUbcNode_t n0;
					std::memcpy( &n0, m2.data() + ( size_t )secNode.offset, sizeof( n0 ) );
					n0.planeType = -1;
					std::memcpy( m2.data() + ( size_t )secNode.offset, &n0, sizeof( n0 ) );
					RecomputeAllUbcCRCs( m2 );
					expectReject( "case12b_unbalanced_trailing_nodes", m2 );
				}

				// Case 13: OOB polyRef (numPolygons + 1)
				{
					std::vector<byte> m = baseline;
					const uint32_t badPolyRef = ( uint32_t )( fuzzModel->numPolygons + 1 );
					std::memcpy( m.data() + ( size_t )secPref.offset, &badPolyRef, sizeof( badPolyRef ) );
					RecomputeAllUbcCRCs( m );
					expectReject( "case13_oob_polyRef", m );
				}

				// Case 14: OOB brushRef (numBrushes + 1)
				{
					std::vector<byte> m = baseline;
					const uint32_t badBrushRef = ( uint32_t )( fuzzModel->numBrushes + 1 );
					std::memcpy( m.data() + ( size_t )secBref.offset, &badBrushRef, sizeof( badBrushRef ) );
					RecomputeAllUbcCRCs( m );
					expectReject( "case14_oob_brushRef", m );
				}

				// Case 15: Embedded NUL in STRT string
				{
					std::vector<byte> m = baseline;
					cmUbcModelDesc_t d;
					std::memcpy( &d, m.data() + ( size_t )secModl.offset, sizeof( d ) );
					if( d.nameLength < 2u )
					{
						ok = false;
						detail = "case15_embedded_nul setup failed (nameLength < 2)";
					}
					else
					{
						m[ ( size_t )secStrt.offset + ( size_t )d.nameOffset + 1u ] = 0u;
						RecomputeAllUbcCRCs( m );
						expectReject( "case15_embedded_nul_strt", m );
					}
				}

				// Case 16: numNodes == 0 on CMBM/CMBF model must be rejected cleanly (never leave model->node == NULL)
				{
					idFile_Memory emptyNodeMem( "cmVerify_case16.bcm" );
					idBinContainerWriter w;
					cmUbcModelDesc_t zDesc;
					std::memset( &zDesc, 0, sizeof( zDesc ) );
					zDesc.nameOffset = 0u;
					zDesc.nameLength = 4u;
					const char zStrt[ 5 ] = "zero";
					const uint16_t secFl = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
					bool wrote16 = w.BeginMemory( &emptyNodeMem, CM_UBC_ASSET_MAP, CM_UBC_FORMAT_VERSION, 12u, UBC_FLAG_ALIGN_64 ) &&
								   w.WriteSection( "MODL", &zDesc, sizeof( zDesc ), CM_UBC_SECTION_VERSION, secFl, 1u ) &&
								   w.WriteSection( "STRT", zStrt, sizeof( zStrt ), CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "MATS", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "VERT", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "EDGE", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "POLY", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "PEDG", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "BRSH", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "BPLN", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "NODE", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "PREF", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "BREF", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u );
					if( wrote16 )
					{
						w.SetMetadata( 0u, 0ULL, 0, 0 );
						wrote16 = w.Commit();
					}
					if( wrote16 )
					{
						std::vector<byte> m( ( const byte* )emptyNodeMem.GetDataPtr(),
											 ( const byte* )emptyNodeMem.GetDataPtr() + ( size_t )emptyNodeMem.Length64() );
						expectReject( "case16_zero_nodes", m );
					}
					else
					{
						ok = false;
						detail = "case16_zero_nodes setup failed";
					}
				}

				// Case 17: Excessive BSP tree depth (> CM_MAX_BSP_TREE_DEPTH) must be rejected cleanly
				{
					const uint32_t badDepth = ( uint32_t )( CM_MAX_BSP_TREE_DEPTH + 4 );
					std::vector<cmUbcNode_t> deepNodes;
					deepNodes.reserve( ( size_t )badDepth * 2u + 1u );
					for( uint32_t d = 0; d < badDepth; ++d )
					{
						cmUbcNode_t internalN, leafN;
						std::memset( &internalN, 0, sizeof( internalN ) );
						std::memset( &leafN, 0, sizeof( leafN ) );
						internalN.planeType = 0;
						leafN.planeType = -1;
						deepNodes.push_back( internalN );
						deepNodes.push_back( leafN );
					}
					cmUbcNode_t finalLeaf;
					std::memset( &finalLeaf, 0, sizeof( finalLeaf ) );
					finalLeaf.planeType = -1;
					deepNodes.push_back( finalLeaf );

					cmUbcModelDesc_t dDesc;
					std::memset( &dDesc, 0, sizeof( dDesc ) );
					dDesc.nameOffset = 0u;
					dDesc.nameLength = 4u;
					dDesc.numNodes   = ( uint32_t )deepNodes.size();
					const char dStrt[ 5 ] = "deep";

					idFile_Memory deepMem( "cmVerify_case17.bcm" );
					idBinContainerWriter w;
					const uint16_t secFl = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
					bool wrote17 = w.BeginMemory( &deepMem, CM_UBC_ASSET_MAP, CM_UBC_FORMAT_VERSION, 12u, UBC_FLAG_ALIGN_64 ) &&
								   w.WriteSection( "MODL", &dDesc, sizeof( dDesc ), CM_UBC_SECTION_VERSION, secFl, 1u ) &&
								   w.WriteSection( "STRT", dStrt, sizeof( dStrt ), CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "MATS", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "VERT", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "EDGE", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "POLY", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "PEDG", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "BRSH", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "BPLN", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "NODE", deepNodes.data(), deepNodes.size() * sizeof( cmUbcNode_t ), CM_UBC_SECTION_VERSION, secFl, ( uint32_t )deepNodes.size() ) &&
								   w.WriteSection( "PREF", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "BREF", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u );
					if( wrote17 )
					{
						w.SetMetadata( 0u, 0ULL, 0, 0 );
						wrote17 = w.Commit();
					}
					if( wrote17 )
					{
						std::vector<byte> m( ( const byte* )deepMem.GetDataPtr(),
											 ( const byte* )deepMem.GetDataPtr() + ( size_t )deepMem.Length64() );
						expectReject( "case17_excessive_bsp_depth", m );
					}
					else
					{
						ok = false;
						detail = "case17_excessive_bsp_depth setup failed";
					}
				}

				// Case 18: Overlapping CMBF model slice ranges (slab amplification bomb) must be rejected cleanly
				{
					cmUbcModelDesc_t dupDescs[ 2 ];
					std::memset( dupDescs, 0, sizeof( dupDescs ) );
					dupDescs[ 0 ].nameOffset = 0u;
					dupDescs[ 0 ].nameLength = 3u;
					dupDescs[ 0 ].numNodes   = 1u;
					dupDescs[ 1 ] = dupDescs[ 0 ]; // overlaps node[0] instead of starting at node[1]
					cmUbcNode_t oneLeaf;
					std::memset( &oneLeaf, 0, sizeof( oneLeaf ) );
					oneLeaf.planeType = -1;
					const char oStrt[ 4 ] = "dup";

					idFile_Memory ovMem( "cmVerify_case18.bcm" );
					idBinContainerWriter w;
					const uint16_t secFl = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
					bool wrote18 = w.BeginMemory( &ovMem, CM_UBC_ASSET_MAP, CM_UBC_FORMAT_VERSION, 12u, UBC_FLAG_ALIGN_64 ) &&
								   w.WriteSection( "MODL", dupDescs, sizeof( dupDescs ), CM_UBC_SECTION_VERSION, secFl, 2u ) &&
								   w.WriteSection( "STRT", oStrt, sizeof( oStrt ), CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "MATS", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "VERT", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "EDGE", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "POLY", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "PEDG", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "BRSH", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "BPLN", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "NODE", &oneLeaf, sizeof( oneLeaf ), CM_UBC_SECTION_VERSION, secFl, 1u ) &&
								   w.WriteSection( "PREF", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u ) &&
								   w.WriteSection( "BREF", NULL, 0u, CM_UBC_SECTION_VERSION, secFl, 0u );
					if( wrote18 )
					{
						w.SetMetadata( 0u, 0ULL, 0, 0 );
						wrote18 = w.Commit();
					}
					if( wrote18 )
					{
						std::vector<byte> m( ( const byte* )ovMem.GetDataPtr(),
											 ( const byte* )ovMem.GetDataPtr() + ( size_t )ovMem.Length64() );
						expectReject( "case18_overlapping_model_ranges", m );
					}
					else
					{
						ok = false;
						detail = "case18_overlapping_model_ranges setup failed";
					}
				}

				// Case 19: Unknown required 'PIDS' section must be rejected (no parser -> must not be whitelisted)
				{
					idFile_Memory pidsMem( "cmVerify_case19.bcm" );
					idBinContainerWriter w;
					const uint32_t dummyPid = 0u;
					if( w.BeginMemory( &pidsMem, CM_UBC_ASSET_MAP, CM_UBC_FORMAT_VERSION, 13u,
									   UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH ) &&
						WriteUbcCollisionModelsToWriter( w, CM_UBC_ASSET_MAP, fuzzArr, 1, 0u, 0, 0, NULL, &baseErr ) &&
						w.WriteSection( "PIDS", &dummyPid, sizeof( dummyPid ), CM_UBC_SECTION_VERSION,
										UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED, 1u ) &&
						w.Commit() )
					{
						std::vector<byte> m( ( const byte* )pidsMem.GetDataPtr(),
											 ( const byte* )pidsMem.GetDataPtr() + ( size_t )pidsMem.Length64() );
						expectReject( "case19_required_pids_rejected", m );
					}
					else
					{
						ok = false;
						detail = "case19_required_pids_rejected setup failed";
					}
				}

				// Case 20: Legacy 0x424F0064 loader malformed fuzz (truncated + 0-node)
				{
					idFile_Memory legTrunc( "cmVerify_case20a.bcmodel" );
					const unsigned int legMagic = CM_UBC_LEGACY_BCM_MAGIC;
					legTrunc.WriteBig( legMagic );
					legTrunc.MakeReadOnly();
					cm_model_t* lm1 = LoadLegacyBinaryModelFromFile( &legTrunc, 0, false );
					if( lm1 != NULL )
					{
						FreeModel( lm1 );
						ok = false;
						detail = "case20a_legacy_truncated unexpectedly accepted";
					}
					else
					{
						// 0-node legacy model (header complete, 0 verts/edges/polys/brushes/nodes, EOF)
						idFile_Memory legZero( "cmVerify_case20b.bcmodel" );
						const ID_TIME_T ts0 = 0;
						const idStr nm0( "zero_leg" );
						const idBounds b0( vec3_origin, vec3_origin );
						const int z = 0;
						const bool bFalse = false;
						legZero.WriteBig( legMagic );
						legZero.WriteBig( ts0 );
						legZero.WriteString( nm0 );
						legZero.WriteBig( b0 );
						legZero.WriteBig( z ); // contents
						legZero.WriteBig( bFalse ); // isConvex
						for( int f = 0; f < 11; ++f )
						{
							legZero.WriteBig( z ); // counts
						}
						legZero.WriteBig( z ); // polygonMemory
						legZero.WriteBig( z ); // brushMemory
						legZero.WriteBig( z ); // numMaterials
						legZero.MakeReadOnly();
						cm_model_t* lm2 = LoadLegacyBinaryModelFromFile( &legZero, 0, false );
						if( lm2 != NULL )
						{
							FreeModel( lm2 );
							ok = false;
							detail = "case20b_legacy_zero_nodes unexpectedly accepted";
						}
						else
						{
							++casesPassed;
						}
					}
				}
			}
		}

		if( ok )
		{
			detail.Format( "%d/23 fuzz/feature sub-checks passed", casesPassed );
		}
		reportLine( "3. 20-case malformed CMBF/legacy fuzz + MBVH/XXXX/CMSH/PIDS/materialIdx==-1", ok, detail.c_str() );
	}

	// -------------------------------------------------------------------------
	// Check 4 — Gate BC-FLOAT Parity (Branch A CanonicalizeModelsViaText vs Branch B ASCII Readback)
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		idStr detail;
		idStr err;

		// Select up to 8 ASCII-serializable models (non-NULL polygon materials)
		std::vector<cm_model_t*> textSrcModels;
		for( size_t i = 0; i < srcModels.size() && textSrcModels.size() < 8u; ++i )
		{
			if( srcModels[ i ] != NULL && srcModels[ i ]->node != NULL && !ModelHasNullPolygonMaterial( srcModels[ i ] ) )
			{
				textSrcModels.push_back( srcModels[ i ] );
			}
		}
		if( textSrcModels.empty() )
		{
			cm_model_t* fallback = buildSyntheticSolidBox( "cmVerify_textFallback" );
			syntheticOwned.list.push_back( fallback );
			textSrcModels.push_back( fallback );
		}

		// Path A (Branch A cm_writeBinary 1): CanonicalizeModelsViaText -> UBC1 bufA
		idList<cm_model_t*> branchAModels;
		scopedModels_t branchAGuard( this );
		if( !CanonicalizeModelsViaText( textSrcModels.data(), ( int )textSrcModels.size(), kTestMapCRC, branchAModels ) )
		{
			ok = false;
			detail = "CanonicalizeModelsViaText (Branch A) failed";
		}
		else
		{
			for( int k = 0; k < branchAModels.Num(); ++k )
			{
				branchAGuard.list.push_back( branchAModels[ k ] );
			}
		}

		// Path B (Branch B cm_writeBinary 0): ASCII text -> ParseSingleCollisionModel -> UBC1 bufB
		idFile_Memory textMem( "cmVerify_text.cm" );
		scopedModels_t parsedGuard( this );
		scopedModels_t rtGuard( this );
		if( ok )
		{
			textMem.WriteFloatString( "CM \"1.00\"\n\n%u\n\n", ( unsigned int )kTestMapCRC );
			for( size_t i = 0; i < textSrcModels.size(); ++i )
			{
				WriteCollisionModel( &textMem, textSrcModels[ i ] );
			}

			const std::string asciiText( textMem.GetDataPtr(), ( size_t )textMem.Length64() );
			idLexer lex( LEXFL_NOSTRINGCONCAT | LEXFL_NODOLLARPRECOMPILE |
						 LEXFL_NOERRORS | LEXFL_NOWARNINGS | LEXFL_NOFATALERRORS );
			if( !lex.LoadMemory( asciiText.c_str(), ( int )asciiText.size(), "cmVerify_text.cm" ) )
			{
				ok = false;
				detail = "idLexer::LoadMemory failed";
			}
			else
			{
				idToken token;
				if( !lex.ExpectTokenString( "CM" ) ||
					!lex.ReadToken( &token ) || token != "1.00" ||
					!lex.ExpectTokenType( TT_NUMBER, TT_INTEGER, &token ) )
				{
					ok = false;
					detail = "failed parsing ASCII CM header";
				}
				else
				{
					while( lex.ReadToken( &token ) )
					{
						if( token == "collisionModel" )
						{
							cm_model_t* pm = ParseSingleCollisionModel( &lex );
							if( pm == NULL || lex.HadError() )
							{
								if( pm != NULL )
								{
									FreeModel( pm );
								}
								ok = false;
								detail = "ParseSingleCollisionModel failed";
								break;
							}
							parsedGuard.list.push_back( pm );
						}
						else
						{
							ok = false;
							detail.Format( "unexpected ASCII token '%s'", token.c_str() );
							break;
						}
					}
				}
			}
		}

		if( ok && parsedGuard.list.size() != textSrcModels.size() )
		{
			ok = false;
			detail.Format( "parsed model count %llu != %llu",
						   ( unsigned long long )parsedGuard.list.size(),
						   ( unsigned long long )textSrcModels.size() );
		}

		// Compare Branch A (bufA) vs Branch B (bufB) vs Branch B slab reload -> re-serialize (bufC): 0-byte diff required
		uint64_t hashA = 0ULL;
		if( ok )
		{
			idFile_Memory bufA( "cmVerify_branchA.cm" );
			idFile_Memory bufB( "cmVerify_branchB.bcm" );
			idFile_Memory bufC( "cmVerify_branchC.bcm" );
			if( !WriteUbcCollisionToMemory( &bufA, CM_UBC_ASSET_MAP,
											branchAGuard.list.data(), ( int )branchAGuard.list.size(),
											kTestMapCRC, false, 0, 0, &err ) )
			{
				ok = false;
				detail.Format( "WriteUbcCollisionToMemory(bufA) failed: %s", err.c_str() );
			}
			else if( !WriteUbcCollisionToMemory( &bufB, CM_UBC_ASSET_MAP,
												 parsedGuard.list.data(), ( int )parsedGuard.list.size(),
												 kTestMapCRC, false, 0, 0, &err ) )
			{
				ok = false;
				detail.Format( "WriteUbcCollisionToMemory(bufB) failed: %s", err.c_str() );
			}
			else if( bufA.Length64() != bufB.Length64() ||
					 std::memcmp( bufA.GetDataPtr(), bufB.GetDataPtr(), ( size_t )bufA.Length64() ) != 0 )
			{
				ok = false;
				detail.Format( "Branch A vs Branch B byte mismatch (%lld vs %lld bytes)",
							   ( long long )bufA.Length64(), ( long long )bufB.Length64() );
			}
			else
			{
				idFile_Memory alignedB( "cmVerify_bufB_aligned.bcm" );
				if( !makeAlignedMemFile( bufB.GetDataPtr(), ( size_t )bufB.Length64(), alignedB ) )
				{
					ok = false;
					detail = "failed allocating aligned bufB copy";
				}
				else
				{
					rtGuard.list.assign( parsedGuard.list.size(), NULL );
					int rtCount = 0;
					if( !LoadUbcCollisionModelsFromFile( &alignedB, CM_UBC_ASSET_MAP, kTestMapCRC,
														 rtGuard.list.data(), ( int )rtGuard.list.size(),
														 rtCount, &err ) ||
						rtCount != ( int )parsedGuard.list.size() )
					{
						ok = false;
						detail.Format( "LoadUbcCollisionModelsFromFile(bufB) failed: %s", err.c_str() );
					}
					else if( !WriteUbcCollisionToMemory( &bufC, CM_UBC_ASSET_MAP,
														 rtGuard.list.data(), rtCount,
														 kTestMapCRC, false, 0, 0, &err ) )
					{
						ok = false;
						detail.Format( "WriteUbcCollisionToMemory(bufC) failed: %s", err.c_str() );
					}
					else if( bufB.Length64() != bufC.Length64() ||
							 std::memcmp( bufB.GetDataPtr(), bufC.GetDataPtr(), ( size_t )bufB.Length64() ) != 0 )
					{
						ok = false;
						detail.Format( "bufB vs bufC byte mismatch (%lld vs %lld bytes)",
									   ( long long )bufB.Length64(), ( long long )bufC.Length64() );
					}
					else
					{
						ubcHeader_t hdrA, hdrB, hdrC;
						std::memcpy( &hdrA, bufA.GetDataPtr(), sizeof( hdrA ) );
						std::memcpy( &hdrB, bufB.GetDataPtr(), sizeof( hdrB ) );
						std::memcpy( &hdrC, bufC.GetDataPtr(), sizeof( hdrC ) );
						hashA = hdrA.contentHash64;
						if( hdrA.contentHash64 != hdrB.contentHash64 || hdrB.contentHash64 != hdrC.contentHash64 )
						{
							ok = false;
							detail.Format( "contentHash64 mismatch (0x%016llx / 0x%016llx / 0x%016llx)",
										   ( unsigned long long )hdrA.contentHash64,
										   ( unsigned long long )hdrB.contentHash64,
										   ( unsigned long long )hdrC.contentHash64 );
						}
					}
				}
			}
		}

		if( ok )
		{
			detail.Format( "%d model(s), 0-byte diff (BranchA==BranchB==Reload), hash=0x%016llx",
						   ( int )textSrcModels.size(), ( unsigned long long )hashA );
		}
		reportLine( "4. Gate BC-FLOAT BranchA vs BranchB canonical parity", ok, detail.c_str() );
	}

	// -------------------------------------------------------------------------
	// Check 5 — WP-SL4 'CMSH' Sharelock Round-Trip + Gate SL4-F 1-Byte Mutation Rejection
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		idStr detail;

		const idMaterial* solidMat = pickSolidMaterial();
		const int solidContents = ( solidMat != NULL ) ? ( solidMat->GetContentFlags() & CONTENTS_REMOVE_UTIL ) : CONTENTS_SOLID;
		const char* solidMatName = ( solidMat != NULL ) ? solidMat->GetName() : "";

		// Build a synthetic sharelocked world model:
		//   - 1 world-base solid box at (0, 0, 0), half-extent 16
		//   - 2 sharelocked copies of a chunk box (half-extent 8):
		//       rec 0: origin (128, 0, 0), identity rotation
		//       rec 1: origin (256, 64, 0), 90-deg Z rotation
		cmShareEncodeInput_t shareInput;
		shareInput.textCanonFloats = false;
		shareInput.localWindings   = false;
		shareInput.doubleWindings  = false;
		shareInput.mapPointsDouble = true;

		// Chunk 0: 6-sided Valve220 cube [-8, 8]^3 (points ordered so FromPoints(p0,p1,p2) has outward normal)
		cmShareChunkDef_t chunk0;
		cmShareChunkBrush_t cBrush;
		cBrush.contents = solidContents;
		struct sidePts_t { double p[3][3]; };
		const sidePts_t cubeSides[ 6 ] =
		{
			{ { { -8, -8, -8 }, {  8, -8, -8 }, {  8,  8, -8 } } }, // -Z (normal 0,0,-1)
			{ { { -8, -8,  8 }, { -8,  8,  8 }, {  8,  8,  8 } } }, // +Z (normal 0,0,+1)
			{ { { -8, -8, -8 }, { -8, -8,  8 }, {  8, -8,  8 } } }, // -Y (normal 0,-1,0)
			{ { { -8,  8, -8 }, {  8,  8, -8 }, {  8,  8,  8 } } }, // +Y (normal 0,+1,0)
			{ { {  8, -8, -8 }, {  8, -8,  8 }, {  8,  8,  8 } } }, // +X (normal +1,0,0)
			{ { { -8, -8, -8 }, { -8,  8, -8 }, { -8,  8,  8 } } }  // -X (normal -1,0,0)
		};
		cBrush.sides.resize( 6u );
		for( int s = 0; s < 6; ++s )
		{
			cBrush.sides[ ( size_t )s ].materialName = solidMatName;
			cBrush.sides[ ( size_t )s ].sideFlags    = CMSH_SIDE_VALVE220 | CMSH_SIDE_SOLID;
			std::memcpy( cBrush.sides[ ( size_t )s ].pts, cubeSides[ s ].p, sizeof( cubeSides[ s ].p ) );
		}
		chunk0.brushes.push_back( cBrush );
		shareInput.chunks.push_back( chunk0 );

		cmShareRecordDef_t rec0, rec1;
		rec0.chunkIndex = 0u;
		rec0.origin[ 0 ] = 128.0; rec0.origin[ 1 ] = 0.0; rec0.origin[ 2 ] = 0.0;
		rec1.chunkIndex = 0u;
		rec1.origin[ 0 ] = 256.0; rec1.origin[ 1 ] = 64.0; rec1.origin[ 2 ] = 0.0;
		rec1.rotation[ 0 ] =  0.0; rec1.rotation[ 1 ] = 1.0; rec1.rotation[ 2 ] = 0.0;
		rec1.rotation[ 3 ] = -1.0; rec1.rotation[ 4 ] = 0.0; rec1.rotation[ 5 ] = 0.0;
		rec1.rotation[ 6 ] =  0.0; rec1.rotation[ 7 ] = 0.0; rec1.rotation[ 8 ] = 1.0;
		shareInput.records.push_back( rec0 );
		shareInput.records.push_back( rec1 );

		// Build M_U with 3 disjoint boxes (24 verts, 37 edges, 18 polys, 3 brushes)
		scopedModels_t shareSrcOwned( this );
		cm_model_t* mU = AllocModel();
		shareSrcOwned.list.push_back( mU );
		mU->name        = "worldMap";
		mU->isConvex    = false;
		mU->numVertices = 24;
		mU->maxVertices = 24;
		mU->vertices    = ( cm_vertex_t* )Mem_ClearedAlloc( 24 * sizeof( cm_vertex_t ), TAG_COLLISION );
		mU->numEdges    = 37; // edge 0 dummy + 12 edges * 3 boxes
		mU->maxEdges    = 37;
		mU->edges       = ( cm_edge_t* )Mem_ClearedAlloc( 37 * sizeof( cm_edge_t ), TAG_COLLISION );

		cm_node_t* root = AllocNode( mU, NODE_BLOCK_SIZE_SMALL );
		cm_node_t* c0   = AllocNode( mU, NODE_BLOCK_SIZE_SMALL );
		cm_node_t* c1   = AllocNode( mU, NODE_BLOCK_SIZE_SMALL );
		root->planeType = 0; root->planeDist = 64.0f; root->parent = NULL;
		root->children[ 0 ] = c0; root->children[ 1 ] = c1;
		c0->planeType = -1; c0->planeDist = 0.0f; c0->parent = root;
		c1->planeType = -1; c1->planeDist = 0.0f; c1->parent = root;
		mU->node = root; mU->numNodes = 3;

		const double baseOrigin[ 3 ] = { 0.0, 0.0, 0.0 };
		const double identRot[ 9 ]   = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
		const double* boxOrigins[ 3 ] = { baseOrigin, rec0.origin, rec1.origin };
		const double* boxRots[ 3 ]    = { identRot,   rec0.rotation, rec1.rotation };
		const double  boxHalf[ 3 ]    = { 16.0, 8.0, 8.0 };

		const double unitVerts[ 8 ][ 3 ] =
		{
			{ -1, -1, -1 }, {  1, -1, -1 }, {  1,  1, -1 }, { -1,  1, -1 },
			{ -1, -1,  1 }, {  1, -1,  1 }, {  1,  1,  1 }, { -1,  1,  1 }
		};
		const int unitEdges[ 12 ][ 2 ] =
		{
			{ 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 },
			{ 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 },
			{ 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 }
		};
		const int unitFaces[ 6 ][ 4 ] =
		{
			{  1,  2,  3,  4 }, {  5,  6,  7,  8 }, {  1, 10, -5, -9 },
			{  3, 12, -7,-11 }, {  2, 11, -6,-10 }, {  4,  9, -8,-12 }
		};

		for( int bIdx = 0; bIdx < 3; ++bIdx )
		{
			const int vBase = bIdx * 8;
			const int eBase = 1 + bIdx * 12;
			for( int v = 0; v < 8; ++v )
			{
				const double lp[ 3 ] = { unitVerts[ v ][ 0 ] * boxHalf[ bIdx ], unitVerts[ v ][ 1 ] * boxHalf[ bIdx ], unitVerts[ v ][ 2 ] * boxHalf[ bIdx ] };
				double wp[ 3 ];
				MapShare_TransformPoint( boxRots[ bIdx ], boxOrigins[ bIdx ], lp, wp );
				mU->vertices[ vBase + v ].p.Set( ( float )wp[ 0 ], ( float )wp[ 1 ], ( float )wp[ 2 ] );
			}
			for( int e = 0; e < 12; ++e )
			{
				mU->edges[ eBase + e ].vertexNum[ 0 ] = vBase + unitEdges[ e ][ 0 ];
				mU->edges[ eBase + e ].vertexNum[ 1 ] = vBase + unitEdges[ e ][ 1 ];
				mU->edges[ eBase + e ].internal       = 0;
				mU->edges[ eBase + e ].numUsers       = 2;
			}

			cm_brush_t* br = AllocBrush( mU, 6 );
			br->checkIndex   = -1;
			br->contents     = solidContents;
			br->material     = NULL;
			br->primitiveNum = 0;
			br->numPlanes    = 6;
			br->bounds.Clear();
			for( int v = 0; v < 8; ++v )
			{
				br->bounds.AddPoint( mU->vertices[ vBase + v ].p );
			}

			for( int fi = 0; fi < 6; ++fi )
			{
				idVec3 fp[ 3 ];
				for( int k = 0; k < 3; ++k )
				{
					const double lp[ 3 ] =
					{
						( cubeSides[ fi ].p[ k ][ 0 ] / 8.0 ) * boxHalf[ bIdx ],
						( cubeSides[ fi ].p[ k ][ 1 ] / 8.0 ) * boxHalf[ bIdx ],
						( cubeSides[ fi ].p[ k ][ 2 ] / 8.0 ) * boxHalf[ bIdx ]
					};
					double wp[ 3 ];
					MapShare_TransformPoint( boxRots[ bIdx ], boxOrigins[ bIdx ], lp, wp );
					fp[ k ].Set( ( float )wp[ 0 ], ( float )wp[ 1 ], ( float )wp[ 2 ] );
				}
				idPlane pl;
				pl.FromPoints( fp[ 0 ], fp[ 1 ], fp[ 2 ] );
				pl.FixDegeneracies( DEGENERATE_DIST_EPSILON );
				br->planes[ fi ] = pl;

				cm_polygon_t* p = AllocPolygon( mU, 4 );
				p->numEdges   = 4;
				p->checkIndex = -1;
				p->material   = solidMat;
				p->contents   = ( solidMat != NULL ) ? solidMat->GetContentFlags() : solidContents;
				p->plane      = pl;
				p->bounds.Clear();
				for( int k = 0; k < 4; ++k )
				{
					const int rawE = unitFaces[ fi ][ k ];
					const int signedE = ( rawE > 0 ) ? ( eBase + rawE - 1 ) : -( eBase + ( -rawE ) - 1 );
					p->edges[ k ] = signedE;
					const int ae = ( signedE < 0 ) ? -signedE : signedE;
					p->bounds.AddPoint( mU->vertices[ mU->edges[ ae ].vertexNum[ 0 ] ].p );
					p->bounds.AddPoint( mU->vertices[ mU->edges[ ae ].vertexNum[ 1 ] ].p );
				}
				R_FilterPolygonIntoTree( mU, mU->node, NULL, p );
			}
			R_FilterBrushIntoTree( mU, mU->node, NULL, br );
		}

		CalculateEdgeNormals( mU, mU->node );
		CM_GetNodeBounds( &mU->bounds, mU->node );
		mU->contents = CM_GetNodeContents( mU->node );
		mU->usedMemory =
			( int64 )mU->numVertices * ( int64 )sizeof( cm_vertex_t ) +
			( int64 )mU->numEdges * ( int64 )sizeof( cm_edge_t ) +
			( int64 )mU->polygonMemory +
			( int64 )mU->brushMemory +
			( int64 )mU->numNodes * ( int64 )sizeof( cm_node_t ) +
			( int64 )mU->numPolygonRefs * ( int64 )sizeof( cm_polygonRef_t ) +
			( int64 )mU->numBrushRefs * ( int64 )sizeof( cm_brushRef_t );
		NumberPolygons( mU );
		AssignCheckIndices( mU );

		const uint64_t srcDigest = CM_ComputeModelDigest64( mU );
		idFile_Memory cmshRawMem( "cmVerify_cmsh_rt.bcm" );
		idStr err;
		cm_model_t* mUArr[ 1 ] = { mU };
		if( !WriteUbcCollisionToMemory( &cmshRawMem, CM_UBC_ASSET_MAP, mUArr, 1,
										kTestMapCRC, false, 0, 0, &err, &shareInput ) )
		{
			ok = false;
			detail.Format( "WriteUbcCollisionToMemory(CMSH) failed: %s", err.c_str() );
		}

		std::vector<byte> cmshBuf;
		ubcSectionEntry_t secCmsh{};
		ubcSectionEntry_t secModl{};
		if( ok )
		{
			cmshBuf.assign( ( const byte* )cmshRawMem.GetDataPtr(),
							( const byte* )cmshRawMem.GetDataPtr() + ( size_t )cmshRawMem.Length64() );
			if( !FindRawSection( cmshBuf, CM_UBC_SEC_CMSH, secCmsh ) ||
				!FindRawSection( cmshBuf, "MODL", secModl ) )
			{
				ok = false;
				detail = "serialized CMBF missing 'CMSH' or 'MODL' section";
			}
			else if( ( secCmsh.flags & UBC_SEC_FLAG_REQUIRED ) == 0u )
			{
				ok = false;
				detail = "'CMSH' section missing UBC_SEC_FLAG_REQUIRED";
			}
			else
			{
				cmUbcModelDesc_t d0;
				std::memcpy( &d0, cmshBuf.data() + ( size_t )secModl.offset, sizeof( d0 ) );
				if( ( d0.flags & CM_UBC_MODEL_FLAG_SHARE_STAMPED ) == 0u ||
					d0.numVertices >= ( uint32_t )mU->numVertices ||
					d0.numEdges >= ( uint32_t )mU->numEdges ||
					d0.numPolygons >= ( uint32_t )mU->numPolygons ||
					d0.numBrushes >= ( uint32_t )mU->numBrushes )
				{
					ok = false;
					detail.Format( "'CMSH' deduplication did not shrink base arrays (v:%u/%d e:%u/%d p:%u/%d b:%u/%d)",
								   ( unsigned int )d0.numVertices, mU->numVertices,
								   ( unsigned int )d0.numEdges, mU->numEdges,
								   ( unsigned int )d0.numPolygons, mU->numPolygons,
								   ( unsigned int )d0.numBrushes, mU->numBrushes );
				}
			}
		}

		// Round-trip load into 64-B-aligned single slab & verify 0 diffs + exact 64-bit digest + OQ-B4 lockstep
		if( ok )
		{
			idFile_Memory alignedCmsh( "cmVerify_cmsh_aligned.bcm" );
			if( !makeAlignedMemFile( cmshBuf.data(), cmshBuf.size(), alignedCmsh ) )
			{
				ok = false;
				detail = "failed allocating 64-B aligned CMSH copy";
			}
			else
			{
				scopedModels_t rtGuard( this );
				rtGuard.list.assign( 1u, NULL );
				int rtCount = 0;
				if( !LoadUbcCollisionModelsFromFile( &alignedCmsh, CM_UBC_ASSET_MAP, kTestMapCRC,
													 rtGuard.list.data(), 1, rtCount, &err ) ||
					rtCount != 1 || rtGuard.list[ 0 ] == NULL )
				{
					ok = false;
					detail.Format( "CMSH reload failed: %s", err.c_str() );
				}
				else
				{
					const uint64_t rtDigest = CM_ComputeModelDigest64( rtGuard.list[ 0 ] );
					float maxDelta = 0.0f;
					idStr diff;
					if( rtDigest != srcDigest )
					{
						ok = false;
						detail.Format( "CMSH digest mismatch (0x%016llx vs 0x%016llx)",
									   ( unsigned long long )rtDigest, ( unsigned long long )srcDigest );
					}
					else if( !CompareCollisionModels( mU, rtGuard.list[ 0 ], 0.0f, &maxDelta, &diff, false ) )
					{
						ok = false;
						detail.Format( "CMSH model diff: %s", diff.c_str() );
					}
					else if( !verifyPolygonIdLockstep( mU, rtGuard.list[ 0 ], diff ) )
					{
						ok = false;
						detail.Format( "CMSH PolygonId check failed: %s", diff.c_str() );
					}
				}
			}
		}

		// Gate SL4-F: 1-byte mutation of fullModelDigest64 inside 'CMSH' header -> clean B-30 rejection
		if( ok )
		{
			std::vector<byte> mutDigest = cmshBuf;
			mutDigest[ ( size_t )secCmsh.offset + offsetof( cmshHeader_t, fullModelDigest64 ) ] ^= 0x01u;
			RecomputeAllUbcCRCs( mutDigest );
			idFile_Memory mf( "cmVerify_cmsh_mutDigest.bcm", ( const char* )mutDigest.data(), ( int )mutDigest.size() );
			scopedModels_t g( this );
			g.list.assign( 1u, NULL );
			int cnt = -1;
			idStr mutErr;
			const bool accepted = LoadUbcCollisionModelsFromFile( &mf, CM_UBC_ASSET_MAP, kTestMapCRC, g.list.data(), 1, cnt, &mutErr );
			if( accepted || cnt != 0 )
			{
				ok = false;
				detail = "Gate SL4-F digest 1-byte tamper was not cleanly rejected";
			}
		}

		// Gate SL4-F: 1-byte mutation inside 'CMSH' payload body -> clean rejection with zero leaks/crashes
		if( ok && secCmsh.size > sizeof( cmshHeader_t ) + 8u )
		{
			std::vector<byte> mutBody = cmshBuf;
			mutBody[ ( size_t )secCmsh.offset + sizeof( cmshHeader_t ) + 4u ] ^= 0xFFu;
			RecomputeAllUbcCRCs( mutBody );
			idFile_Memory mf( "cmVerify_cmsh_mutBody.bcm", ( const char* )mutBody.data(), ( int )mutBody.size() );
			scopedModels_t g( this );
			g.list.assign( 1u, NULL );
			int cnt = -1;
			idStr mutErr;
			const bool accepted = LoadUbcCollisionModelsFromFile( &mf, CM_UBC_ASSET_MAP, kTestMapCRC, g.list.data(), 1, cnt, &mutErr );
			if( accepted || cnt != 0 )
			{
				ok = false;
				detail = "Gate SL4-F CMSH payload 1-byte mutation was not cleanly rejected";
			}
		}

		if( ok )
		{
			const cmShareStats_t& st = CM_ShareGetLastStats();
			detail.Format( "cmsh=%llu B, base v=%u/%u e=%u/%u p=%u/%u b=%u/%u, digest=0x%016llx, 2/2 SL4-F tamper rejected",
						   ( unsigned long long )secCmsh.size,
						   ( unsigned int )st.baseVertices, ( unsigned int )st.totalVertices,
						   ( unsigned int )st.baseEdges, ( unsigned int )st.totalEdges,
						   ( unsigned int )st.basePolygons, ( unsigned int )st.totalPolygons,
						   ( unsigned int )st.baseBrushes, ( unsigned int )st.totalBrushes,
						   ( unsigned long long )srcDigest );
		}
		reportLine( "5. WP-SL4 'CMSH' round-trip + Gate SL4-F 1-byte tamper rejection", ok, detail.c_str() );
	}

	if( failures == 0 )
	{
		common->Printf( "cmVerifyBinary: PASS\n" );
	}
	else
	{
		common->Printf( "cmVerifyBinary: FAIL (%d failures)\n", failures );
	}
}

/*
===============================================================================
	idCollisionModelManagerLocal::DumpTextCommand (`cmDumpText`)
===============================================================================
*/
void idCollisionModelManagerLocal::DumpTextCommand( const idCmdArgs& args )
{
	bool useOS = false;
	idStr inPath;
	idStr outPath;

	for( int i = 1; i < args.Argc(); ++i )
	{
		const char* a = args.Argv( i );
		if( idStr::Cmp( a, "--os" ) == 0 )
		{
			useOS = true;
		}
		else if( inPath.IsEmpty() )
		{
			inPath = a;
		}
		else if( outPath.IsEmpty() )
		{
			outPath = a;
		}
	}

	if( inPath.IsEmpty() )
	{
		common->Printf( "Usage: cmDumpText [--os] <inPath> [outPath]\n" );
		return;
	}
	if( outPath.IsEmpty() )
	{
		outPath = inPath;
		outPath += ".txt";
	}

	// Open input file (VFS OpenFileReadMemory, or explicit OS path via idPositionedFile)
	struct scopedVfsFile_t
	{
		idFile* f = NULL;
		~scopedVfsFile_t()
		{
			if( f != NULL && fileSystem != NULL )
			{
				fileSystem->CloseFile( f );
				f = NULL;
			}
		}
	} vfsGuard;
	idFile_Memory osMemFile( inPath.c_str() );
	idFile* inFile = NULL;

	if( useOS )
	{
		idPositionedFile pf;
		if( !pf.Open( inPath.c_str() ) )
		{
			common->Warning( "cmDumpText: failed to open OS file '%s'", inPath.c_str() );
			return;
		}
		uint64 fileSize = 0;
		ID_TIME_T mtime = 0;
		if( !pf.GetFileSizeAndTime( fileSize, mtime ) || fileSize == 0 || fileSize > 0x7FFFFFFFULL )
		{
			common->Warning( "cmDumpText: invalid size (%llu) for '%s'",
							 ( unsigned long long )fileSize, inPath.c_str() );
			return;
		}
		byte* aligned = ( byte* )Mem_AllocAligned( ( size_t )fileSize, 64, TAG_IDFILE );
		if( aligned == NULL )
		{
			common->Warning( "cmDumpText: out of memory reading '%s' (%llu bytes)",
							 inPath.c_str(), ( unsigned long long )fileSize );
			return;
		}
		const int64 got = pf.ReadAt( 0, aligned, ( size_t )fileSize, false );
		pf.Close();
		if( got != ( int64 )fileSize )
		{
			Mem_FreeAligned( aligned );
			common->Warning( "cmDumpText: short read on '%s'", inPath.c_str() );
			return;
		}
		osMemFile.SetData( ( const char* )aligned, ( int )fileSize );
		osMemFile.TakeDataOwnership( 64 );
		inFile = &osMemFile;
	}
	else
	{
		if( fileSystem == NULL )
		{
			common->Warning( "cmDumpText: fileSystem not initialized" );
			return;
		}
		idFile* f = fileSystem->OpenFileReadMemory( inPath.c_str() );
		if( f == NULL )
		{
			common->Warning( "cmDumpText: failed to open VFS file '%s'", inPath.c_str() );
			return;
		}
		vfsGuard.f = f;
		inFile = f;
	}

	const int64 totalLen = inFile->Length64();
	if( totalLen < 4 )
	{
		common->Warning( "cmDumpText: '%s' is too small (%lld bytes)", inPath.c_str(), ( long long )totalLen );
		return;
	}

	byte sniff[ 8 ] = {};
	const int sniffBytes = ( totalLen >= 8 ) ? 8 : 4;
	if( inFile->Read( sniff, sniffBytes ) != sniffBytes )
	{
		common->Warning( "cmDumpText: failed reading header of '%s'", inPath.c_str() );
		return;
	}
	inFile->Seek64( 0, FS_SEEK_SET );

	// RAII container for loaded models
	struct dumpGuard_t
	{
		idCollisionModelManagerLocal* mgr;
		std::vector<cm_model_t*>      models;

		explicit dumpGuard_t( idCollisionModelManagerLocal* inMgr ) : mgr( inMgr ) {}
		~dumpGuard_t()
		{
			for( size_t i = 0; i < models.size(); ++i )
			{
				if( models[ i ] != NULL )
				{
					mgr->FreeModel( models[ i ] );
				}
			}
		}
	} loaded( this );

	unsigned int mapCRC = 0u;
	bool okLoad = false;

	if( std::memcmp( sniff, UBC_MAGIC, 4 ) == 0 && sniffBytes == 8 )
	{
		char assetType[ 5 ] = { ( char )sniff[ 4 ], ( char )sniff[ 5 ], ( char )sniff[ 6 ], ( char )sniff[ 7 ], '\0' };
		if( std::memcmp( assetType, CM_UBC_ASSET_MAP, 4 ) != 0 &&
			std::memcmp( assetType, CM_UBC_ASSET_MODEL, 4 ) != 0 )
		{
			common->Warning( "cmDumpText: unsupported UBC1 assetType '%s' in '%s'", assetType, inPath.c_str() );
			return;
		}
		loaded.models.assign( ( size_t )CM_MODEL_MAX_NORMAL, NULL );
		int numLoaded = 0;
		ubcHeader_t hdr;
		std::memset( &hdr, 0, sizeof( hdr ) );
		idStr err;
		okLoad = LoadUbcCollisionFromFile( inFile, assetType, 0u,
										   loaded.models.data(), CM_MODEL_MAX_NORMAL,
										   numLoaded, &hdr, &err );
		if( !okLoad )
		{
			common->Warning( "cmDumpText: failed loading UBC1 '%s': %s", inPath.c_str(), err.c_str() );
			return;
		}
		loaded.models.resize( ( size_t )numLoaded );
		mapCRC = ( unsigned int )hdr.sourceCRC;
	}
	else
	{
		const uint32_t magicBE = ( ( uint32_t )sniff[ 0 ] << 24 ) |
								 ( ( uint32_t )sniff[ 1 ] << 16 ) |
								 ( ( uint32_t )sniff[ 2 ] << 8 ) |
								 ( uint32_t )sniff[ 3 ];
		if( magicBE == CM_UBC_LEGACY_BCM_MAGIC )
		{
			// Legacy single-model .bcmodel
			cm_model_t* m = LoadLegacyBinaryModelFromFile( inFile, 0, false );
			if( m == NULL )
			{
				common->Warning( "cmDumpText: failed loading legacy binary model '%s'", inPath.c_str() );
				return;
			}
			loaded.models.push_back( m );
			okLoad = true;
		}
		else
		{
			// Legacy multi-model map .bcm
			int numEntries = 0;
			idStr storedMapName;
			unsigned int crc = 0u;
			idStr fileID;
			idStr fileVersion;
			if( inFile->ReadBig( numEntries ) == sizeof( numEntries ) &&
				CacheFile_ReadString( inFile, storedMapName, 1024 ) &&
				inFile->ReadBig( crc ) == sizeof( crc ) &&
				CacheFile_ReadString( inFile, fileID, 64 ) &&
				CacheFile_ReadString( inFile, fileVersion, 64 ) &&
				fileID == "CM" && fileVersion == "1.00" &&
				numEntries > 0 && numEntries <= CM_MODEL_MAX_NORMAL )
			{
				mapCRC = crc;
				loaded.models.reserve( ( size_t )numEntries );
				okLoad = true;
				for( int i = 0; i < numEntries; ++i )
				{
					cm_model_t* m = LoadLegacyBinaryModelFromFile( inFile, 0, false );
					if( m == NULL )
					{
						common->Warning( "cmDumpText: failed reading legacy model %d/%d from '%s'",
										 i, numEntries, inPath.c_str() );
						okLoad = false;
						break;
					}
					loaded.models.push_back( m );
				}
			}
			else
			{
				common->Warning( "cmDumpText: unrecognized binary collision format in '%s'", inPath.c_str() );
				return;
			}
		}
	}

	if( !okLoad || loaded.models.empty() )
	{
		return;
	}

	// Stage output via idAtomicFileStage + idFile_WriteBuffer + WriteCollisionModel
	idAtomicFileStage stage;
	const bool stageOk = useOS
		? stage.BeginExplicitOS( outPath.c_str(), NULL, false )
		: stage.BeginRelative( outPath.c_str(), "fs_savepath", false );
	if( !stageOk )
	{
		common->Warning( "cmDumpText: failed to stage output '%s'", outPath.c_str() );
		return;
	}

	idFile* stagedRaw = stage.DetachFile();
	if( stagedRaw == NULL )
	{
		stage.Abort();
		common->Warning( "cmDumpText: failed detaching staged file for '%s'", outPath.c_str() );
		return;
	}

	idFile_WriteBuffer bufferedOut;
	bufferedOut.Init( stagedRaw );
	bufferedOut.WriteFloatString( "CM \"1.00\"\n\n" );
	bufferedOut.WriteFloatString( "%u\n\n", mapCRC );

	for( size_t i = 0; i < loaded.models.size(); ++i )
	{
		cm_model_t* m = loaded.models[ i ];
		if( m->node == NULL )
		{
			WriteEmptyCollisionModelText( &bufferedOut, m );
		}
		else
		{
			WriteCollisionModel( &bufferedOut, m );
		}
	}

	if( !bufferedOut.Close() )
	{
		stage.Abort();
		common->Warning( "cmDumpText: write failed for '%s'", outPath.c_str() );
		return;
	}

	if( !stage.CommitClosed() )
	{
		common->Warning( "cmDumpText: atomic commit failed for '%s'", outPath.c_str() );
		return;
	}

	common->Printf( "cmDumpText: dumped %d model(s) from '%s' to '%s'\n",
					( int )loaded.models.size(), inPath.c_str(), outPath.c_str() );
}

CONSOLE_COMMAND( cmVerifyBinary, "Verify UBC1 collision container round-trip, Gate BC-MEM-1 alloc ceiling, fuzz safety, and Gate BC-FLOAT determinism", NULL )
{
	collisionModelManagerLocal.VerifyBinaryCommand( args );
}

CONSOLE_COMMAND( cmDumpText, "Dump a binary collision file (.bcm/.bcmodel, UBC1 or legacy) to ASCII .cm text", NULL )
{
	collisionModelManagerLocal.DumpTextCommand( args );
}
