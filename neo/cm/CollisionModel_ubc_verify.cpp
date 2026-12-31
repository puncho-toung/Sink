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

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace
{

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
