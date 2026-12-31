/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2016 Robert Beckebans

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

/*
===============================================================================

	Trace model vs. polygonal model collision detection.

	It is more important to minimize the number of collision polygons
	than it is to minimize the number of edges used for collision
	detection (total edges - internal edges).

	Stitching the world tends to minimize the number of edges used
	for collision detection (more internal edges). However stitching
	also results in more collision polygons which usually makes a
	stitched world slower.

	In an average map over 30% of all edges is internal.

===============================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "CollisionModel_local.h"
#include "CollisionModel_world.h"
#include "CollisionModel_load_local.h"
#include "CollisionModel_ubc.h"
#include "../framework/BinaryContainer.h"
#include "../framework/Prefetch.h"
#include "../tools/compilers/compiler_public.h" //puncho - TC1
#include "../tools/compilers/dmap/CompilerPhase.h" //puncho - TC0
#include "../renderer/Model_gltf.h"
#include "../renderer/ProcCooker.h"
#include <cmath>
#include <cstdlib>
#include <climits>
#include <cstring>

idCollisionModelManagerLocal	collisionModelManagerLocal;
idCollisionModelManager* 		collisionModelManager = &collisionModelManagerLocal;

cm_windingList_t* 				cm_windingList;
cm_windingList_t* 				cm_outList;
cm_windingList_t* 				cm_tmpList;

idHashIndex* 					cm_vertexHash;
idHashIndex* 					cm_edgeHash;

idBounds						cm_modelBounds;
int								cm_vertexShift;

idCVar preLoad_Collision( "preLoad_Collision", "1", CVAR_SYSTEM | CVAR_BOOL, "preload collision beginlevelload" );

/*
===============================================================================

Proc BSP tree for data pruning

===============================================================================
*/

/*
================
idCollisionModelManagerLocal::ParseProcNodes
================
*/
void idCollisionModelManagerLocal::ParseProcNodes( idLexer* src )
{
	int i;

	src->ExpectTokenString( "{" );

	numProcNodes = src->ParseInt();
	if( numProcNodes < 0 )
	{
		src->Error( "ParseProcNodes: bad numProcNodes" );
	}
	procNodes = ( cm_procNode_t* )Mem_ClearedAlloc( numProcNodes * sizeof( cm_procNode_t ), TAG_COLLISION );

	for( i = 0; i < numProcNodes; i++ )
	{
		cm_procNode_t* node;

		node = &procNodes[i];

		src->Parse1DMatrix( 4, node->plane.ToFloatPtr() );
		node->children[0] = src->ParseInt();
		node->children[1] = src->ParseInt();
	}

	src->ExpectTokenString( "}" );
}

/*
================
idCollisionModelManagerLocal::LoadProcBSP

  FIXME: if the nodes would be at the start of the .proc file it would speed things up considerably
================
*/
void idCollisionModelManagerLocal::LoadProcBSP( const char* name )
{
	idStr filename;
	idToken token;
	idLexer* src;

	// load it
	filename = name;
	filename.SetFileExtension( PROC_FILE_EXT );

	// WP-BC2: O(1) 'NODE' seek for UBC1 BPRC v2 .proc or fresh generated/*.bproc
	{
		idList<bprocDiskNode_t> ubcNodes;
		bool wasUbc = false;
		bool tooOld = false;
		if( ReadUbcProcNodesFromPath( filename.c_str(), 0, false, ubcNodes, wasUbc, tooOld ) )
		{
			numProcNodes = ubcNodes.Num();
			if( numProcNodes > 0 )
			{
				procNodes = ( cm_procNode_t* )Mem_ClearedAlloc( ( size_t )numProcNodes * sizeof( cm_procNode_t ), TAG_COLLISION );
				for( int i = 0; i < numProcNodes; i++ )
				{
					procNodes[ i ].plane[ 0 ]    = ubcNodes[ i ].plane[ 0 ];
					procNodes[ i ].plane[ 1 ]    = ubcNodes[ i ].plane[ 1 ];
					procNodes[ i ].plane[ 2 ]    = ubcNodes[ i ].plane[ 2 ];
					procNodes[ i ].plane[ 3 ]    = ubcNodes[ i ].plane[ 3 ];
					procNodes[ i ].children[ 0 ] = ubcNodes[ i ].children[ 0 ];
					procNodes[ i ].children[ 1 ] = ubcNodes[ i ].children[ 1 ];
				}
			}
			return;
		}
		if( wasUbc )
		{
			return;
		}
	}

	src = new( TAG_COLLISION ) idLexer( filename, LEXFL_NOSTRINGCONCAT | LEXFL_NODOLLARPRECOMPILE );
	if( !src->IsLoaded() )
	{
		common->Warning( "idCollisionModelManagerLocal::LoadProcBSP: couldn't load %s", filename.c_str() );
		delete src;
		return;
	}

	if( !src->ReadToken( &token ) || ProcFileVersion( token ) == 0 )
	{
		common->Warning( "idCollisionModelManagerLocal::LoadProcBSP: bad id '%s' instead of '%s', '%s' or '%s'", token.c_str(), PROC_FILE_ID, PROC_FILE_ID_004, PROC_FILE_ID_003 );
		delete src;
		return;
	}

	// parse the file
	while( 1 )
	{
		if( !src->ReadToken( &token ) )
		{
			break;
		}

		if( token == "model" )
		{
			src->SkipBracedSection();
			continue;
		}

		if( token == "shadowModel" )
		{
			src->SkipBracedSection();
			continue;
		}

		if( token == "interAreaPortals" )
		{
			src->SkipBracedSection();
			continue;
		}

		if( token == "nodes" )
		{
			ParseProcNodes( src );
			break;
		}

		src->Error( "idCollisionModelManagerLocal::LoadProcBSP: bad token \"%s\"", token.c_str() );
	}

	delete src;
}

/*
===============================================================================

Free map

===============================================================================
*/

/*
================
idCollisionModelManagerLocal::idCollisionModelManagerLocal
================
*/
idCollisionModelManagerLocal::idCollisionModelManagerLocal() :
	mapFileTime( 0 ),
	loaded( 0 ),
	numMergesRefused( 0 ),
	numPolygonsRefused( 0 ),
	maxModels( 0 ),
	numModels( 0 ),
	models( NULL ),
	numModelsHashed( 0 ),
	cachedTrmMaterial( NULL ),
	mainQueryCtx( NULL ),
	numProcNodes( 0 ),
	procNodes( NULL )
{
}

/*
================
idCollisionModelManagerLocal::~idCollisionModelManagerLocal
================
*/
idCollisionModelManagerLocal::~idCollisionModelManagerLocal()
{
	if( mainQueryCtx != NULL )
	{
		FreeQueryContext( mainQueryCtx );
		mainQueryCtx = NULL;
	}
}

/*
================
idCollisionModelManagerLocal::Clear
================
*/
void idCollisionModelManagerLocal::Clear()
{
	mapName.Clear();
	mapFileTime = 0;
	loaded = 0;
	numMergesRefused = numPolygonsRefused = 0;
	maxModels = 0;
	numModels = 0;
	models = NULL;
	modelNameHash.Free();
	numModelsHashed = 0;
	cachedTrmMaterial = NULL;
	numProcNodes = 0;
	procNodes = NULL;
}

/*
================
idCollisionModelManagerLocal::RemovePolygonReferences_r
================
*/
void idCollisionModelManagerLocal::RemovePolygonReferences_r( cm_node_t* node, cm_polygon_t* p ) const
{
	cm_polygonRef_t* pref;

	while( node )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			if( pref->p == p )
			{
				pref->p = NULL;
				// cannot return here because we can have links down the tree due to polygon merging
				//return;
			}
		}
		// if leaf node
		if( node->planeType == -1 )
		{
			break;
		}
		if( p->bounds[0][node->planeType] > node->planeDist )
		{
			node = node->children[0];
		}
		else if( p->bounds[1][node->planeType] < node->planeDist )
		{
			node = node->children[1];
		}
		else
		{
			RemovePolygonReferences_r( node->children[1], p );
			node = node->children[0];
		}
	}
}

/*
================
idCollisionModelManagerLocal::RemoveBrushReferences_r
================
*/
void idCollisionModelManagerLocal::RemoveBrushReferences_r( cm_node_t* node, cm_brush_t* b ) const
{
	cm_brushRef_t* bref;

	while( node )
	{
		for( bref = node->brushes; bref; bref = bref->next )
		{
			if( bref->b == b )
			{
				bref->b = NULL;
				return;
			}
		}
		// if leaf node
		if( node->planeType == -1 )
		{
			break;
		}
		if( b->bounds[0][node->planeType] > node->planeDist )
		{
			node = node->children[0];
		}
		else if( b->bounds[1][node->planeType] < node->planeDist )
		{
			node = node->children[1];
		}
		else
		{
			RemoveBrushReferences_r( node->children[1], b );
			node = node->children[0];
		}
	}
}

/*
================
idCollisionModelManagerLocal::FreeNode
================
*/
void idCollisionModelManagerLocal::FreeNode( cm_node_t* node ) const
{
	// don't free the node here
	// the nodes are allocated in blocks which are freed when the model is freed
}

/*
================
idCollisionModelManagerLocal::FreePolygonReference
================
*/
void idCollisionModelManagerLocal::FreePolygonReference( cm_polygonRef_t* pref ) const
{
	// don't free the polygon reference here
	// the polygon references are allocated in blocks which are freed when the model is freed
}

/*
================
idCollisionModelManagerLocal::FreeBrushReference
================
*/
void idCollisionModelManagerLocal::FreeBrushReference( cm_brushRef_t* bref ) const
{
	// don't free the brush reference here
	// the brush references are allocated in blocks which are freed when the model is freed
}

/*
================
idCollisionModelManagerLocal::FreePolygon
================
*/
void idCollisionModelManagerLocal::FreePolygon( cm_model_t* model, cm_polygon_t* poly ) const
{
	model->numPolygons--;
	model->polygonMemory -= ( int )CM_AlignedPolygonSize( poly->numEdges );
	const uintptr_t polyAddr = ( uintptr_t )poly;
	const bool inBlock = ( model->polygonBlock != NULL ) &&
						 ( polyAddr >= ( uintptr_t )( ( ( const byte* )model->polygonBlock ) + sizeof( cm_polygonBlock_t ) ) ) &&
						 ( polyAddr < ( uintptr_t )model->polygonBlock->end );
	if( !inBlock )
	{
		Mem_Free( poly );
	}
}

/*
================
idCollisionModelManagerLocal::FreeBrush
================
*/
void idCollisionModelManagerLocal::FreeBrush( cm_model_t* model, cm_brush_t* brush ) const
{
	model->numBrushes--;
	model->brushMemory -= ( int )CM_AlignedBrushSize( brush->numPlanes );
	const uintptr_t brushAddr = ( uintptr_t )brush;
	const bool inBlock = ( model->brushBlock != NULL ) &&
						 ( brushAddr >= ( uintptr_t )( ( ( const byte* )model->brushBlock ) + sizeof( cm_brushBlock_t ) ) ) &&
						 ( brushAddr < ( uintptr_t )model->brushBlock->end );
	if( !inBlock )
	{
		Mem_Free( brush );
	}
}

/*
================
idCollisionModelManagerLocal::FreeTree_r
================
*/
void idCollisionModelManagerLocal::FreeTree_r( cm_model_t* model, cm_node_t* headNode, cm_node_t* node ) const
{
	cm_polygonRef_t* pref;
	cm_polygon_t* p;
	cm_brushRef_t* bref;
	cm_brush_t* b;

	// free all polygons at this node
	for( pref = node->polygons; pref; pref = node->polygons )
	{
		p = pref->p;
		if( p )
		{
			// remove all other references to this polygon
			RemovePolygonReferences_r( headNode, p );
			FreePolygon( model, p );
		}
		node->polygons = pref->next;
		FreePolygonReference( pref );
	}
	// free all brushes at this node
	for( bref = node->brushes; bref; bref = node->brushes )
	{
		b = bref->b;
		if( b )
		{
			// remove all other references to this brush
			RemoveBrushReferences_r( headNode, b );
			FreeBrush( model, b );
		}
		node->brushes = bref->next;
		FreeBrushReference( bref );
	}
	// recurse down the tree
	if( node->planeType != -1 )
	{
		FreeTree_r( model, headNode, node->children[0] );
		node->children[0] = NULL;
		FreeTree_r( model, headNode, node->children[1] );
		node->children[1] = NULL;
	}
	FreeNode( node );
}

/*
================
idCollisionModelManagerLocal::FreeModel
================
*/
void idCollisionModelManagerLocal::FreeModel( cm_model_t* model ) const
{
	if( model == NULL )
	{
		return;
	}

	// WP-BC1: single-slab UBC1 fast path -- destroy placement-new model and release shared slab on last ref
	if( model->fileSlab != NULL )
	{
		cm_fileSlab_t* slab = model->fileSlab;
		model->~cm_model_t();
		if( slab->refCount.fetch_sub( 1, std::memory_order_acq_rel ) == 1 )
		{
			slab->~cm_fileSlab_t();
			Mem_FreeAligned( slab );
		}
		return;
	}

	cm_polygonRefBlock_t* polygonRefBlock, *nextPolygonRefBlock;
	cm_brushRefBlock_t* brushRefBlock, *nextBrushRefBlock;
	cm_nodeBlock_t* nodeBlock, *nextNodeBlock;

	// free the tree structure
	if( model->node )
	{
		FreeTree_r( model, model->node, model->node );
	}
	// free blocks with polygon references
	for( polygonRefBlock = model->polygonRefBlocks; polygonRefBlock; polygonRefBlock = nextPolygonRefBlock )
	{
		nextPolygonRefBlock = polygonRefBlock->next;
		Mem_Free( polygonRefBlock );
	}
	// free blocks with brush references
	for( brushRefBlock = model->brushRefBlocks; brushRefBlock; brushRefBlock = nextBrushRefBlock )
	{
		nextBrushRefBlock = brushRefBlock->next;
		Mem_Free( brushRefBlock );
	}
	// free blocks with nodes
	for( nodeBlock = model->nodeBlocks; nodeBlock; nodeBlock = nextNodeBlock )
	{
		nextNodeBlock = nodeBlock->next;
		Mem_Free( nodeBlock );
	}
	// free block allocated polygons
	Mem_Free( model->polygonBlock );
	// free block allocated brushes
	Mem_Free( model->brushBlock );
	// free edges
	Mem_Free( model->edges );
	// free vertices
	Mem_Free( model->vertices );
	Mem_Free( model->polygonsById );	//puncho - OQ-B4 (the id hash goes with the model)
	// free the model
	delete model;
}

/*
================
idCollisionModelManagerLocal::FreeMap
================
*/
void idCollisionModelManagerLocal::FreeMap()
{
	idScopedLoadSpan freeSpan( SPAN_FREE_CM );
	int i;

	if( mainQueryCtx != NULL )
	{
		FreeQueryContext( mainQueryCtx );
		mainQueryCtx = NULL;
	}

	// by the table, not by "loaded": LoadModel makes a table of its own when it is asked before any map is there ( a def
	// that names a mesh, parsed in the level load's first steps ), and Clear() alone dropped that table and its models
	if( models == NULL )
	{
		Clear();
		return;
	}

	for( i = 0; i < maxModels; i++ )
	{
		if( !models[i] )
		{
			continue;
		}
		FreeModel( models[i] );
	}

	Mem_Free( models );

	Clear();

	ShutdownHash();
}

/*
================
idCollisionModelManagerLocal::GetMainQueryContext
================
*/
cmQueryContext_t* idCollisionModelManagerLocal::GetMainQueryContext() const
{
	if( mainQueryCtx == NULL )
	{
		mainQueryCtx = AllocQueryContext();
		mainQueryCtx->isMainCtx = true;
	}
	return mainQueryCtx;
}

/*
================
idCollisionModelManagerLocal::ResolveModel
================
*/
const cm_model_t* idCollisionModelManagerLocal::ResolveModel( const cmQueryContext_t* ctx, cmHandle_t handle ) const
{
	if( handle == CM_HANDLE_CTX_TRM )
	{
		return ( ctx != NULL ) ? ctx->trmModel : NULL;
	}
	if( handle == CM_MODEL_TRACE )
	{
		return ( mainQueryCtx != NULL ) ? mainQueryCtx->trmModel : NULL;
	}
	if( models == NULL || handle < 0 || handle >= maxModels || handle >= MAX_CM_MODELS )
	{
		return NULL;
	}
	return models[ handle ];
}

/*
================
idCollisionModelManagerLocal::InitContextTrmModel
================
*/
void idCollisionModelManagerLocal::InitContextTrmModel( cmQueryContext_t* ctx ) const
{
	if( ctx == NULL || ctx->trmModel != NULL )
	{
		return;
	}

	cm_model_t* model = AllocModel();
	cm_node_t* node = AllocNode( model, 1 );
	node->planeType = -1;
	model->node = node;
	model->numNodes = 1;

	model->numVertices = 0;
	model->maxVertices = MAX_TRACEMODEL_VERTS;
	model->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( model->maxVertices * sizeof( cm_vertex_t ), TAG_COLLISION );
	model->numEdges = 0;
	model->maxEdges = MAX_TRACEMODEL_EDGES + 1;
	model->edges = ( cm_edge_t* ) Mem_ClearedAlloc( model->maxEdges * sizeof( cm_edge_t ), TAG_COLLISION );

	ctx->trmMaterial = cachedTrmMaterial;
	if( ctx->trmMaterial == NULL && declManager != NULL )
	{
		ctx->trmMaterial = declManager->FindMaterial( "_tracemodel", false );
	}

	for( int i = 0; i < MAX_TRACEMODEL_POLYS; i++ )
	{
		ctx->trmPolygons[ i ] = AllocPolygonReference( model, MAX_TRACEMODEL_POLYS );
		ctx->trmPolygons[ i ]->p = AllocPolygon( model, MAX_TRACEMODEL_POLYEDGES );
		ctx->trmPolygons[ i ]->p->bounds.Clear();
		ctx->trmPolygons[ i ]->p->plane.Zero();
		ctx->trmPolygons[ i ]->p->checkIndex = i;
		ctx->trmPolygons[ i ]->p->contents = -1;
		ctx->trmPolygons[ i ]->p->material = ctx->trmMaterial;
		ctx->trmPolygons[ i ]->p->numEdges = 0;
	}
	//puncho start - OQ-B4: polygon i holds the trace model's polygon i, so that is its id
	AllocPolygonIds( model, MAX_TRACEMODEL_POLYS );
	for( int i = 0; i < MAX_TRACEMODEL_POLYS; i++ )
	{
		AddPolygonId( model, ctx->trmPolygons[ i ]->p );
	}
	//puncho end

	ctx->trmBrushes[ 0 ] = AllocBrushReference( model, 1 );
	ctx->trmBrushes[ 0 ]->b = AllocBrush( model, MAX_TRACEMODEL_POLYS );
	ctx->trmBrushes[ 0 ]->b->primitiveNum = 0;
	ctx->trmBrushes[ 0 ]->b->bounds.Clear();
	ctx->trmBrushes[ 0 ]->b->checkIndex = 0;
	ctx->trmBrushes[ 0 ]->b->contents = -1;
	ctx->trmBrushes[ 0 ]->b->material = ctx->trmMaterial;
	ctx->trmBrushes[ 0 ]->b->numPlanes = 0;

	model->numCheckPolys = 0;
	model->numCheckBrushes = 0;
	ctx->trmModel = model;
}

/*
================
idCollisionModelManagerLocal::FreeContextTrmModel
================
*/
void idCollisionModelManagerLocal::FreeContextTrmModel( cmQueryContext_t* ctx ) const
{
	if( ctx == NULL || ctx->trmModel == NULL )
	{
		return;
	}

	cm_model_t* model = ctx->trmModel;
	for( int i = 0; i < MAX_TRACEMODEL_POLYS; i++ )
	{
		if( ctx->trmPolygons[ i ] != NULL )
		{
			if( ctx->trmPolygons[ i ]->p != NULL )
			{
				FreePolygon( model, ctx->trmPolygons[ i ]->p );
				ctx->trmPolygons[ i ]->p = NULL;
			}
			ctx->trmPolygons[ i ] = NULL;
		}
	}
	if( ctx->trmBrushes[ 0 ] != NULL )
	{
		if( ctx->trmBrushes[ 0 ]->b != NULL )
		{
			FreeBrush( model, ctx->trmBrushes[ 0 ]->b );
			ctx->trmBrushes[ 0 ]->b = NULL;
		}
		ctx->trmBrushes[ 0 ] = NULL;
	}
	if( model->node != NULL )
	{
		model->node->polygons = NULL;
		model->node->brushes = NULL;
	}
	FreeModel( model );
	ctx->trmModel = NULL;
	ctx->trmMaterial = NULL;
}

/*
================
idCollisionModelManagerLocal::AllocQueryContext
================
*/
cmQueryContext_t* idCollisionModelManagerLocal::AllocQueryContext() const
{
	void* mem = Mem_AllocAligned( sizeof( cmQueryContext_t ), alignof( cmQueryContext_t ), TAG_COLLISION );
	cmQueryContext_t* ctx = new( mem ) cmQueryContext_t();
	InitContextTrmModel( ctx );
	if( models != NULL && maxModels > 0 && models[0] != NULL )
	{
		ctx->EnsureModelCapacity( models[0] );
	}
	return ctx;
}

/*
================
idCollisionModelManagerLocal::FreeQueryContext
================
*/
void idCollisionModelManagerLocal::FreeQueryContext( cmQueryContext_t* ctx ) const
{
	if( ctx == NULL )
	{
		return;
	}
	FreeContextTrmModel( ctx );
	ctx->~cmQueryContext_t();
	Mem_FreeAligned( ctx );
}

/*
================
idCollisionModelManagerLocal::AssignCheckIndices
================
*/
void idCollisionModelManagerLocal::AssignCheckIndices( cm_model_t* model )
{
	if( model == NULL )
	{
		return;
	}
	model->numCheckPolys = 0;
	model->numCheckBrushes = 0;
	if( model->node == NULL )
	{
		return;
	}

	cmVisitedSet_t visitedPolys;
	cmVisitedSet_t visitedBrushes;
	visitedPolys.Reserve( model->numPolygons );
	visitedBrushes.Reserve( model->numBrushes );

	idList< cm_node_t* > stack;
	stack.Append( model->node );
	while( stack.Num() > 0 )
	{
		cm_node_t* node = stack[ stack.Num() - 1 ];
		stack.SetNum( stack.Num() - 1 );

		for( cm_polygonRef_t* pref = node->polygons; pref != NULL; pref = pref->next )
		{
			cm_polygon_t* p = pref->p;
			if( p != NULL && visitedPolys.Visit( p ) )
			{
				p->checkIndex = model->numCheckPolys++;
			}
		}
		for( cm_brushRef_t* bref = node->brushes; bref != NULL; bref = bref->next )
		{
			cm_brush_t* b = bref->b;
			if( b != NULL && visitedBrushes.Visit( b ) )
			{
				b->checkIndex = model->numCheckBrushes++;
			}
		}
		if( node->planeType != -1 )
		{
			if( node->children[ 1 ] != NULL )
			{
				stack.Append( node->children[ 1 ] );
			}
			if( node->children[ 0 ] != NULL )
			{
				stack.Append( node->children[ 0 ] );
			}
		}
	}
}


/*
===============================================================================

Edge normals

===============================================================================
*/

/*
================
idCollisionModelManagerLocal::CalculateEdgeNormals_r
================
*/
#define SHARP_EDGE_DOT	-0.7f

void idCollisionModelManagerLocal::CalculateEdgeNormals_r( cm_model_t* model, cm_node_t* node, cmVisitedSet_t& visited )
{
	cm_polygonRef_t* pref;
	cm_polygon_t* p;
	cm_edge_t* edge;
	float dot, s;
	int i, edgeNum;
	idVec3 dir;

	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			p = pref->p;
			// if we checked this polygon already
			if( !visited.Visit( p ) )
			{
				continue;
			}

			for( i = 0; i < p->numEdges; i++ )
			{
				edgeNum = p->edges[i];
				edge = model->edges + abs( edgeNum );
				if( edge->normal[0] == 0.0f && edge->normal[1] == 0.0f && edge->normal[2] == 0.0f )
				{
					// if the edge is only used by this polygon
					if( edge->numUsers == 1 )
					{
						dir = model->vertices[ edge->vertexNum[edgeNum < 0]].p - model->vertices[ edge->vertexNum[edgeNum > 0]].p;
						edge->normal = p->plane.Normal().Cross( dir );
						edge->normal.Normalize();
					}
					else
					{
						// the edge is used by more than one polygon
						edge->normal = p->plane.Normal();
					}
				}
				else
				{
					dot = edge->normal * p->plane.Normal();
					// if the two planes make a very sharp edge
					if( dot < SHARP_EDGE_DOT )
					{
						// max length normal pointing outside both polygons
						dir = model->vertices[ edge->vertexNum[edgeNum > 0]].p - model->vertices[ edge->vertexNum[edgeNum < 0]].p;
						edge->normal = edge->normal.Cross( dir ) + p->plane.Normal().Cross( -dir );
						edge->normal *= ( 0.5f / ( 0.5f + 0.5f * SHARP_EDGE_DOT ) ) / edge->normal.Length();
						model->numSharpEdges++;
					}
					else
					{
						s = 0.5f / ( 0.5f + 0.5f * dot );
						edge->normal = s * ( edge->normal + p->plane.Normal() );
					}
				}
			}
		}
		// if leaf node
		if( node->planeType == -1 )
		{
			break;
		}
		CalculateEdgeNormals_r( model, node->children[1], visited );
		node = node->children[0];
	}
}

/*
================
idCollisionModelManagerLocal::CalculateEdgeNormals
================
*/
void idCollisionModelManagerLocal::CalculateEdgeNormals( cm_model_t* model, cm_node_t* node )
{
	if( model == NULL || node == NULL )
	{
		return;
	}
	cmVisitedSet_t visited;
	visited.Reserve( model->numPolygons );
	CalculateEdgeNormals_r( model, node, visited );
}

/*
===============================================================================

Trace model to general collision model

===============================================================================
*/

/*
================
idCollisionModelManagerLocal::AllocModel
================
*/
cm_model_t* idCollisionModelManagerLocal::AllocModel() const
{
	cm_model_t* model;

	model = new( TAG_COLLISION ) cm_model_t;
	model->contents = 0;
	model->isConvex = false;
	model->maxVertices = 0;
	model->numVertices = 0;
	model->vertices = NULL;
	model->maxEdges = 0;
	model->numEdges = 0;
	model->edges = NULL;
	model->node = NULL;
	model->nodeBlocks = NULL;
	model->polygonRefBlocks = NULL;
	model->brushRefBlocks = NULL;
	model->polygonBlock = NULL;
	model->brushBlock = NULL;
	model->maxPolygonIds = model->numPolygonIds = 0;	//puncho - OQ-B4
	model->polygonsById = NULL;
	model->numCheckPolys = 0;
	model->numCheckBrushes = 0;
	model->numPolygons = model->polygonMemory =
							 model->numBrushes = model->brushMemory =
										 model->numNodes = model->numBrushRefs =
												 model->numPolygonRefs = model->numInternalEdges =
														 model->numSharpEdges = model->numRemovedPolys =
																 model->numMergedPolys = 0;
	model->usedMemory = 0;
	model->fileSlab = NULL;
	model->slabName = NULL;

	return model;
}

/*
================
idCollisionModelManagerLocal::AllocNode
================
*/
cm_node_t* idCollisionModelManagerLocal::AllocNode( cm_model_t* model, int blockSize ) const
{
	int i;
	cm_node_t* node;
	cm_nodeBlock_t* nodeBlock;

	if( !model->nodeBlocks || !model->nodeBlocks->nextNode )
	{
		nodeBlock = ( cm_nodeBlock_t* ) Mem_ClearedAlloc( sizeof( cm_nodeBlock_t ) + blockSize * sizeof( cm_node_t ), TAG_COLLISION );
		nodeBlock->nextNode = ( cm_node_t* )( ( ( byte* ) nodeBlock ) + sizeof( cm_nodeBlock_t ) );
		nodeBlock->next = model->nodeBlocks;
		model->nodeBlocks = nodeBlock;
		node = nodeBlock->nextNode;
		for( i = 0; i < blockSize - 1; i++ )
		{
			node->parent = node + 1;
			node = node->parent;
		}
		node->parent = NULL;
	}

	node = model->nodeBlocks->nextNode;
	model->nodeBlocks->nextNode = node->parent;
	node->parent = NULL;

	return node;
}

/*
================
idCollisionModelManagerLocal::AllocPolygonReference
================
*/
cm_polygonRef_t* idCollisionModelManagerLocal::AllocPolygonReference( cm_model_t* model, int blockSize ) const
{
	int i;
	cm_polygonRef_t* pref;
	cm_polygonRefBlock_t* prefBlock;

	if( !model->polygonRefBlocks || !model->polygonRefBlocks->nextRef )
	{
		prefBlock = ( cm_polygonRefBlock_t* ) Mem_ClearedAlloc( sizeof( cm_polygonRefBlock_t ) + blockSize * sizeof( cm_polygonRef_t ), TAG_COLLISION );
		prefBlock->nextRef = ( cm_polygonRef_t* )( ( ( byte* ) prefBlock ) + sizeof( cm_polygonRefBlock_t ) );
		prefBlock->next = model->polygonRefBlocks;
		model->polygonRefBlocks = prefBlock;
		pref = prefBlock->nextRef;
		for( i = 0; i < blockSize - 1; i++ )
		{
			pref->next = pref + 1;
			pref = pref->next;
		}
		pref->next = NULL;
	}

	pref = model->polygonRefBlocks->nextRef;
	model->polygonRefBlocks->nextRef = pref->next;

	return pref;
}

/*
================
idCollisionModelManagerLocal::AllocBrushReference
================
*/
cm_brushRef_t* idCollisionModelManagerLocal::AllocBrushReference( cm_model_t* model, int blockSize ) const
{
	int i;
	cm_brushRef_t* bref;
	cm_brushRefBlock_t* brefBlock;

	if( !model->brushRefBlocks || !model->brushRefBlocks->nextRef )
	{
		brefBlock = ( cm_brushRefBlock_t* ) Mem_ClearedAlloc( sizeof( cm_brushRefBlock_t ) + blockSize * sizeof( cm_brushRef_t ), TAG_COLLISION );
		brefBlock->nextRef = ( cm_brushRef_t* )( ( ( byte* ) brefBlock ) + sizeof( cm_brushRefBlock_t ) );
		brefBlock->next = model->brushRefBlocks;
		model->brushRefBlocks = brefBlock;
		bref = brefBlock->nextRef;
		for( i = 0; i < blockSize - 1; i++ )
		{
			bref->next = bref + 1;
			bref = bref->next;
		}
		bref->next = NULL;
	}

	bref = model->brushRefBlocks->nextRef;
	model->brushRefBlocks->nextRef = bref->next;

	return bref;
}

/*
================
idCollisionModelManagerLocal::AllocPolygon
================
*/
cm_polygon_t* idCollisionModelManagerLocal::AllocPolygon( cm_model_t* model, int numEdges ) const
{
	cm_polygon_t* poly;
	const size_t size = CM_AlignedPolygonSize( numEdges );
	if( size > ( size_t )INT_MAX )
	{
		common->Error( "idCollisionModelManagerLocal::AllocPolygon: size overflow for %d edges", numEdges );
	}

	model->numPolygons++;
	model->polygonMemory += ( int )size;
	if( model->polygonBlock != NULL && model->polygonBlock->bytesRemaining >= 0 && ( size_t )model->polygonBlock->bytesRemaining >= size )
	{
		poly = ( cm_polygon_t* ) model->polygonBlock->next;
		model->polygonBlock->next += size;
		model->polygonBlock->bytesRemaining -= ( int )size;
	}
	else
	{
		poly = ( cm_polygon_t* ) Mem_ClearedAlloc( size, TAG_COLLISION );
	}
	poly->checkIndex = -1;
	return poly;
}

/*
================
idCollisionModelManagerLocal::AllocBrush
================
*/
cm_brush_t* idCollisionModelManagerLocal::AllocBrush( cm_model_t* model, int numPlanes ) const
{
	cm_brush_t* brush;
	const size_t size = CM_AlignedBrushSize( numPlanes );
	if( size > ( size_t )INT_MAX )
	{
		common->Error( "idCollisionModelManagerLocal::AllocBrush: size overflow for %d planes", numPlanes );
	}

	model->numBrushes++;
	model->brushMemory += ( int )size;
	if( model->brushBlock != NULL && model->brushBlock->bytesRemaining >= 0 && ( size_t )model->brushBlock->bytesRemaining >= size )
	{
		brush = ( cm_brush_t* ) model->brushBlock->next;
		model->brushBlock->next += size;
		model->brushBlock->bytesRemaining -= ( int )size;
	}
	else
	{
		brush = ( cm_brush_t* ) Mem_ClearedAlloc( size, TAG_COLLISION );
	}
	brush->checkIndex = -1;
	return brush;
}

/*
================
idCollisionModelManagerLocal::AddPolygonToNode
================
*/
void idCollisionModelManagerLocal::AddPolygonToNode( cm_model_t* model, cm_node_t* node, cm_polygon_t* p )
{
	cm_polygonRef_t* pref;

	pref = AllocPolygonReference( model, model->numPolygonRefs < REFERENCE_BLOCK_SIZE_SMALL ? REFERENCE_BLOCK_SIZE_SMALL : REFERENCE_BLOCK_SIZE_LARGE );
	pref->p = p;
	pref->next = node->polygons;
	node->polygons = pref;
	model->numPolygonRefs++;
}

/*
================
idCollisionModelManagerLocal::AddBrushToNode
================
*/
void idCollisionModelManagerLocal::AddBrushToNode( cm_model_t* model, cm_node_t* node, cm_brush_t* b )
{
	cm_brushRef_t* bref;

	bref = AllocBrushReference( model, model->numBrushRefs < REFERENCE_BLOCK_SIZE_SMALL ? REFERENCE_BLOCK_SIZE_SMALL : REFERENCE_BLOCK_SIZE_LARGE );
	bref->b = b;
	bref->next = node->brushes;
	node->brushes = bref;
	model->numBrushRefs++;
}

/*
================
idCollisionModelManagerLocal::SetupTrmModelWithContext

Trace models (item boxes, etc) are converted to collision models on the fly, using the caller's
per-worker cmQueryContext_t reusable scratch model.
================
*/
cmHandle_t idCollisionModelManagerLocal::SetupTrmModelWithContext( cmQueryContext_t* ctx, const idTraceModel& trm, const idMaterial* material ) const
{
	int i, j;
	cm_vertex_t* vertex;
	cm_edge_t* edge;
	cm_polygon_t* poly;
	cm_model_t* model;
	const traceModelVert_t* trmVert;
	const traceModelEdge_t* trmEdge;
	const traceModelPoly_t* trmPoly;

	if( ctx == NULL )
	{
		return CM_HANDLE_CTX_TRM;
	}
	if( ctx->trmModel == NULL )
	{
		InitContextTrmModel( ctx );
	}

	if( material == NULL )
	{
		material = ( ctx->trmMaterial != NULL ) ? ctx->trmMaterial : cachedTrmMaterial;
	}

	model = ctx->trmModel;
	model->node->brushes = NULL;
	model->node->polygons = NULL;
	// if not a valid trace model
	if( trm.type == TRM_INVALID || !trm.numPolys )
	{
		model->numVertices = 0;
		model->numEdges = 0;
		model->numPolygons = 0;
		model->numCheckPolys = 0;
		model->numCheckBrushes = 0;
		model->bounds.Zero();
		model->isConvex = false;
		return CM_HANDLE_CTX_TRM;
	}
	// vertices
	model->numVertices = trm.numVerts;
	vertex = model->vertices;
	trmVert = trm.verts;
	for( i = 0; i < trm.numVerts; i++, vertex++, trmVert++ )
	{
		vertex->p = *trmVert;
	}
	// edges
	model->numEdges = trm.numEdges;
	edge = model->edges + 1;
	trmEdge = trm.edges + 1;
	for( i = 0; i < trm.numEdges; i++, edge++, trmEdge++ )
	{
		edge->vertexNum[0] = trmEdge->v[0];
		edge->vertexNum[1] = trmEdge->v[1];
		edge->normal = trmEdge->normal;
		edge->internal = false;
	}
	// polygons
	model->numPolygons = trm.numPolys;
	model->numCheckPolys = trm.numPolys;
	trmPoly = trm.polys;
	for( i = 0; i < trm.numPolys; i++, trmPoly++ )
	{
		poly = ctx->trmPolygons[i]->p;
		poly->checkIndex = i;
		poly->numEdges = trmPoly->numEdges;
		for( j = 0; j < trmPoly->numEdges; j++ )
		{
			poly->edges[j] = trmPoly->edges[j];
		}
		poly->plane.SetNormal( trmPoly->normal );
		poly->plane.SetDist( trmPoly->dist );
		poly->bounds = trmPoly->bounds;
		poly->material = material;
		// link polygon at node
		ctx->trmPolygons[i]->next = model->node->polygons;
		model->node->polygons = ctx->trmPolygons[i];
	}
	// if the trace model is convex
	model->numCheckBrushes = 1;
	if( trm.isConvex )
	{
		// setup brush for position test
		ctx->trmBrushes[0]->b->checkIndex = 0;
		ctx->trmBrushes[0]->b->numPlanes = trm.numPolys;
		for( i = 0; i < trm.numPolys; i++ )
		{
			ctx->trmBrushes[0]->b->planes[i] = ctx->trmPolygons[i]->p->plane;
		}
		ctx->trmBrushes[0]->b->bounds = trm.bounds;
		// link brush at node
		ctx->trmBrushes[0]->next = model->node->brushes;
		ctx->trmBrushes[ 0 ]->b->material = material;
		model->node->brushes = ctx->trmBrushes[0];
	}
	// model bounds
	model->bounds = trm.bounds;
	// convex
	model->isConvex = trm.isConvex;

	return CM_HANDLE_CTX_TRM;
}

/*
================
idCollisionModelManagerLocal::SetupTrmModel

Legacy serial wrapper: populates mainQueryCtx->trmModel and returns CM_MODEL_TRACE so
existing serial callers (e.g. idClip::CountHandle) preserve exact handle semantics.
================
*/
cmHandle_t idCollisionModelManagerLocal::SetupTrmModel( const idTraceModel& trm, const idMaterial* material )
{
	SetupTrmModelWithContext( GetMainQueryContext(), trm, material );
	return CM_MODEL_TRACE;
}

/*
================
idCollisionModelManagerLocal::FindModel
================
*/
// The key of a model name: as idStr::IcmpPath compares, the case of a letter and the direction of a slash do not count.
static int CM_ModelNameKey( const char* name )
{
	int key = 0;
	for( int i = 0; name[i] != '\0'; i++ )
	{
		const int c = ( name[i] == '\\' ) ? '/' : idStr::ToLower( name[i] );
		key += c * ( i + 119 );
	}
	return key;
}

cmHandle_t idCollisionModelManagerLocal::FindModel( const char* name )
{
	// A model name is an entity's name or a file's path. models\x.lwo and models/x.lwo are one file and have one cache
	// file, so they are one model here too: compared with Icmp, the second spelling was not found, and every LoadModel
	// for it loaded the cache file again into one more slot. The plain walk compared up to 783 names an alphalabs4
	// lookup, three lookups an entity at a load.
	if( numModelsHashed <= 0 || numModelsHashed > numModels )
	{
		// nothing is listed, or models were taken out behind the index: build it again from nothing. The 0 is what
		// whoever takes a model out sets ( CollisionModel_local.h ); idHashIndex::Add must never see an index twice,
		// it would close that index's chain into a ring and the walk below would not end.
		modelNameHash.Clear();
		numModelsHashed = 0;
	}
	for( ; numModelsHashed < numModels; numModelsHashed++ )
	{
		modelNameHash.Add( CM_ModelNameKey( models[numModelsHashed]->GetName() ), numModelsHashed );
	}

	// the lowest handle of the name, as the walk from the front gave it
	int found = -1;
	for( int i = modelNameHash.First( CM_ModelNameKey( name ) ); i != -1; i = modelNameHash.Next( i ) )
	{
		if( ( found == -1 || i < found ) && idStr::IcmpPath( models[i]->GetName(), name ) == 0 )
		{
			found = i;
		}
	}
#ifdef _DEBUG
	// the index must answer as the walk does: it does not if a model left models[] or was renamed without numModelsHashed = 0
	int walked = -1;
	for( int i = 0; i < numModels && walked == -1; i++ )
	{
		if( idStr::IcmpPath( models[i]->GetName(), name ) == 0 )
		{
			walked = i;
		}
	}
	assert( walked == found );
#endif
	return found;
}

/*
==================
idCollisionModelManagerLocal::PrintModelInfo
==================
*/
void idCollisionModelManagerLocal::PrintModelInfo( const cm_model_t* model )
{
	common->Printf( "%6i vertices (%i KB)\n", model->numVertices, ( model->numVertices * sizeof( cm_vertex_t ) ) >> 10 );
	common->Printf( "%6i edges (%i KB)\n", model->numEdges, ( model->numEdges * sizeof( cm_edge_t ) ) >> 10 );
	common->Printf( "%6i polygons (%i KB)\n", model->numPolygons, model->polygonMemory >> 10 );
	common->Printf( "%6i brushes (%i KB)\n", model->numBrushes, model->brushMemory >> 10 );
	common->Printf( "%6i nodes (%i KB)\n", model->numNodes, ( model->numNodes * sizeof( cm_node_t ) ) >> 10 );
	common->Printf( "%6i polygon refs (%i KB)\n", model->numPolygonRefs, ( model->numPolygonRefs * sizeof( cm_polygonRef_t ) ) >> 10 );
	common->Printf( "%6i brush refs (%i KB)\n", model->numBrushRefs, ( model->numBrushRefs * sizeof( cm_brushRef_t ) ) >> 10 );
	common->Printf( "%6i internal edges\n", model->numInternalEdges );
	common->Printf( "%6i sharp edges\n", model->numSharpEdges );
	common->Printf( "%6i contained polygons removed\n", model->numRemovedPolys );
	common->Printf( "%6i polygons merged\n", model->numMergedPolys );
	common->Printf( "%6lld KB total memory used\n", ( long long )( model->usedMemory >> 10 ) );
}

/*
================
idCollisionModelManagerLocal::AccumulateModelInfo
================
*/
void idCollisionModelManagerLocal::AccumulateModelInfo( cm_model_t* model )
{
	int i;

	//puncho start - OQ-B4: the counters one by one, since cm_model_t holds an idHashIndex that a memset would clobber
	model->numVertices = model->numEdges = model->numPolygons = model->polygonMemory = 0;
	model->numBrushes = model->brushMemory = model->numNodes = model->numBrushRefs = model->numPolygonRefs = 0;
	model->numInternalEdges = model->numSharpEdges = model->numRemovedPolys = model->numMergedPolys = 0;
	model->usedMemory = 0;
	//puncho end
	// accumulate statistics of all loaded models
	for( i = 0; i < numModels; i++ )
	{
		model->numVertices += models[i]->numVertices;
		model->numEdges += models[i]->numEdges;
		model->numPolygons += models[i]->numPolygons;
		model->polygonMemory += models[i]->polygonMemory;
		model->numBrushes += models[i]->numBrushes;
		model->brushMemory += models[i]->brushMemory;
		model->numNodes += models[i]->numNodes;
		model->numBrushRefs += models[i]->numBrushRefs;
		model->numPolygonRefs += models[i]->numPolygonRefs;
		model->numInternalEdges += models[i]->numInternalEdges;
		model->numSharpEdges += models[i]->numSharpEdges;
		model->numRemovedPolys += models[i]->numRemovedPolys;
		model->numMergedPolys += models[i]->numMergedPolys;
		model->usedMemory += models[i]->usedMemory;
	}
}

/*
================
idCollisionModelManagerLocal::GetModelMemory
================
*/
int64 idCollisionModelManagerLocal::GetModelMemory() const
{
	int64 bytes = 0;
	for( int i = 0; i < numModels; i++ )
	{
		if( models[i] != NULL )
		{
			bytes += models[i]->usedMemory;
		}
	}
	return bytes;
}

/*
================
idCollisionModelManagerLocal::GetPolygonIdMemory
================
*/
int64 idCollisionModelManagerLocal::GetPolygonIdMemory() const
{
	int64 bytes = 0;
	for( int i = 0; i < numModels; i++ )
	{
		bytes += ( int64 )models[i]->maxPolygonIds * sizeof( cm_polygon_t* ) + models[i]->polygonIdHash.Allocated();
	}
	return bytes;
}

/*
================
idCollisionModelManagerLocal::ModelInfo
================
*/
void idCollisionModelManagerLocal::ModelInfo( cmHandle_t model )
{
	cm_model_t modelInfo;

	//puncho start - R1.3: keep the aggregate selector separate and validate the table before indexing
	if( model == CM_MODEL_INFO_ALL )
	{
		AccumulateModelInfo( &modelInfo );
		PrintModelInfo( &modelInfo );
		return;
	}
	const cm_model_t* cm = ResolveModel( mainQueryCtx, model );
	if( cm == NULL )
	{
		common->Printf( "idCollisionModelManagerLocal::ModelInfo: invalid model\n" );
		return;
	}
	//puncho end

	PrintModelInfo( cm );
}

/*
================
idCollisionModelManagerLocal::ListModels
================
*/
void idCollisionModelManagerLocal::ListModels()
{
	int i;
	int64 totalMemory;

	totalMemory = 0;
	for( i = 0; i < numModels; i++ )
	{
		common->Printf( "%4d: %5lld KB   %s\n", i, ( long long )( models[i]->usedMemory >> 10 ), models[i]->GetName() );
		totalMemory += models[i]->usedMemory;
	}
	common->Printf( "%4lld KB in %d models\n", ( long long )( totalMemory >> 10 ), numModels );
}

/*
================
idCollisionModelManagerLocal::BuildModels
================
*/
//puncho start - Phase 2C 2C-2 (WP2.6)
/*
================
CM_TerrainMaterialTest

TC4 I7 as amended by CR5.2: a terrain material has caulk's contents exactly (the buried sides are caulk), is neither
twoSided nor backSided, and is opaque
================
*/
bool CM_TerrainMaterialTest( const char* material )
{
	const idMaterial* caulk = declManager->FindMaterial( "textures/common/caulk" );
	const idMaterial* mat = declManager->FindMaterial( material );
	return caulk != NULL && mat != NULL && mat->GetContentFlags() == caulk->GetContentFlags() && mat->GetCullType() == CT_FRONT_SIDED &&
		   mat->Coverage() == MC_OPAQUE;
}

/*
================
CM_FoldedTerrainMap

TC7's collision fallback: the game's map is never folded, so when its .cm is refused and the map has func_terrain tiles,
the models are built from a private parse with the fold, its map-only helpers stripped as the game strips them (the .cm
must agree with dmap's). The geometry CRC is the same (taken before the fold). NULL when there is nothing to fold
(refusal empty) or when the fold fails: then refusal says why and the findings are printed as warnings (review F1: the
collision is never built without the terrain)
================
*/
static idMapFile* CM_FoldedTerrainMap( const idMapFile* mapFile, idStr& refusal )	//puncho - Phase 2C review F1: refusal
{
	refusal.Clear();	//puncho - Phase 2C review F1
	if( mapFile->GetTerrain() != NULL || mapFile->GetNumTerrainEntities() == 0 )
	{
		return NULL;
	}
	idMapFile* folded = new( TAG_COLLISION ) idMapFile;
	terrainFoldSettings_t settings;
	settings.materialTest = CM_TerrainMaterialTest;
	settings.selfTest = false;
	settings.numWorkers = 0;
	folded->SetFoldTerrain( true, &settings );
	if( mapFile->GetExpandShare() )
	{
		folded->SetExpandShare( true );
	}
	//puncho start - Phase 2C review F1: the reason, for BuildModels' error
	if( !folded->Parse( mapFile->GetName() ) )
	{
		refusal = "its parse with the fold failed";
	}
	else if( folded->GetTerrain() == NULL )
	{
		refusal = "the fold made no terrain";
	}
	else if( folded->GetTerrain()->IsRefused() )
	{
		folded->GetTerrain()->PrintFindings( true );
		refusal = va( "the fold refused it (findings %d; the first: %s)", folded->GetTerrain()->GetNumFindings(), folded->GetTerrain()->GetFinding( 0 ) );
	}
	else if( folded->GetGeometryCRC() != mapFile->GetGeometryCRC() )
	{
		refusal = va( "the folded parse's geometry CRC 0x%08x is not the map's 0x%08x", folded->GetGeometryCRC(), mapFile->GetGeometryCRC() );
	}
	if( refusal.Length() > 0 )
	{
		delete folded;
		return NULL;
	}
	//puncho end
	for( int i = 1; i < folded->GetNumEntities(); i++ )
	{
		idMapEntity* mapEnt = folded->GetEntity( i );
		const char* classname = mapEnt->epairs.GetString( "classname" );
		if( idStr::Icmp( classname, "func_emissive" ) == 0 )
		{
			mapEnt->MovePrimitivesTo( folded->GetEntity( 0 ) );
		}
		else if( mapEnt->GetNumPrimitives() > 0 &&
				 ( idDeclEntityDef::IsMapOnlyClass( classname ) || idDeclEntityDef::IsDestructClass( classname ) || idDeclEntityDef::IsFluidBrushClass( classname ) ) )
		{
			mapEnt->RemovePrimitiveData();
		}
	}
	common->Printf( "collision: terrain %s\n", folded->GetTerrain()->GetFoldLine().c_str() );
	return folded;
}
//puncho end

bool idCollisionModelManagerLocal::BuildModels( const idMapFile* mapFile, bool ignoreOldCollisionFile )
{
	bool written = true; //puncho - TC1: report output status after the normal load diagnostics
	int i;
	const idMapEntity* mapEnt;

	idTimer timer;
	timer.Start();

	if( ignoreOldCollisionFile || !LoadCollisionModelFile( mapFile->GetName(), mapFile->GetGeometryCRC() ) )
	{
		if( !mapFile->GetNumEntities() )
		{
			return true;
		}

		// WP-SL4 / SL2 A-26: game runtime parses .map without expanding sharelocked brushes.
		// Never silently compile or write a hole-ridden .cm under the map's valid geometry CRC.
		if( mapFile->GetNumSharePlaces() > 0 && !mapFile->GetExpandShare() )
		{
			loaded = true;
			FreeMap();
			common->Error( "idCollisionModelManagerLocal::LoadMap: map '%s' has %d sharelocked placement(s) and no up-to-date compiled collision file (.cm/.bcm); compile the map with rbdmap first",
						   mapFile->GetName(), mapFile->GetNumSharePlaces() );
			return false;
		}

		//puncho - Phase 2C 2C-2 (WP2.6, TC7): the game's map with terrain builds from a folded private parse
		idStr foldRefusal;	//puncho - Phase 2C review F1
		idMapFile* foldedMap = CM_FoldedTerrainMap( mapFile, foldRefusal );
		//puncho start - Phase 2C review F1: a collision built without the terrain would be written with the map's own
		// geometry CRC, so every later load would accept the .cm and the player would fall through the terrain until someone
		// deleted it. So the load stops here, as at the model cap below, and writes nothing; what LoadMapChecked set up (the
		// model table, the trace model, the hash) is released first, as FreeMap releases a loaded map
		if( foldRefusal.Length() > 0 )
		{
			loaded = true;
			FreeMap();
			common->Error( "%s: the collision needs the terrain, and %s. Compile the map with dmap, which writes the .cm", mapFile->GetName(), foldRefusal.c_str() );
			return false;
		}
		//puncho end
		const idMapFile* sourceMap = foldedMap ? foldedMap : mapFile;

		//puncho - TC0: only actual construction, never the cache-hit load path.
		const bool phaseTimes = dmap_phaseTimes.GetBool();
		int phaseStart = phaseTimes ? Sys_Milliseconds() : 0;

		// load the .proc file bsp for data optimisation
		LoadProcBSP( mapFile->GetName() );

		// convert brushes and patches to collision data
		for( i = 0; i < sourceMap->GetNumEntities(); i++ )
		{
			mapEnt = sourceMap->GetEntity( i );
			// SJ4-A (R1-m10) / SJ4-B: func_destruct builds its own runtime clip/compound shapes from DSTR, and func_fluid* seed brushes have no solid _CM_ model, matching dmap.
			if( i > 0 )
			{
				const char* classname = mapEnt->epairs.GetString( "classname" );
				if( idDeclEntityDef::IsDestructClass( classname ) || idDeclEntityDef::IsFluidBrushClass( classname ) )
				{
					continue;
				}
			}
			//puncho start - R1.3: point entities consume no slot; refuse a real model before storing into the trace slot
			cm_model_t* model = CollisionModelForMapEntity( mapEnt );
			if( model == NULL )
			{
				continue;
			}
			if( numModels >= CM_MODEL_MAX_NORMAL )
			{
				FreeModel( model );
				delete foldedMap;	//puncho - Phase 2C review (package F3): the Error below leaves this function, which deletes it after the loop
				foldedMap = NULL;
				common->Error( "idCollisionModelManagerLocal::BuildModels: %s: collision model %d refused, %d loaded (CM_MODEL_MAX_NORMAL %d of MAX_CM_MODELS %d)", mapFile->GetName(), numModels + 1, numModels, CM_MODEL_MAX_NORMAL, MAX_CM_MODELS );
				break;
			}
			models[numModels] = model;
			numModels++;
			//puncho end
		}

		// free the proc bsp which is only used for data optimization
		Mem_Free( procNodes );
		procNodes = NULL;

		//puncho - TC0
		if( phaseTimes )
		{
			const int now = Sys_Milliseconds();
			DmapPhaseAdd( DP_CM_BUILD, now - phaseStart );
			phaseStart = now;
		}
		// write the collision models to a file (pass sourceMap while alive if sharelocked copies are expanded)
		const idMapFile* shareMapForWrite = ( sourceMap->GetNumSharePlaces() > 0 && sourceMap->GetExpandShare() ) ? sourceMap : NULL;
		written = WriteCollisionModelsToFile( mapFile->GetName(), 0, numModels, mapFile->GetGeometryCRC(), shareMapForWrite ); //puncho - TC1
		delete foldedMap;	//puncho - Phase 2C 2C-2
		if( phaseTimes )
		{
			DmapPhaseAdd( DP_CM_WRITE, Sys_Milliseconds() - phaseStart );
		}
	}

	timer.Stop();

	// print statistics on collision data
	cm_model_t model;
	AccumulateModelInfo( &model );
	common->Printf( "collision data:\n" );
	common->Printf( "%6i models\n", numModels );
	PrintModelInfo( &model );
	common->Printf( "%.0f msec to load collision data.\n", timer.Milliseconds() );
	if( numMergesRefused || numPolygonsRefused )
	{
		common->Printf( "cm: mergesRefused %d polygonsRefused %d\n", numMergesRefused, numPolygonsRefused );
	}
	return written;
}


/*
================
idCollisionModelManagerLocal::Preload
================
*/
void idCollisionModelManagerLocal::Preload( const char* mapName )
{

	if( !preLoad_Collision.GetBool() )
	{
		return;
	}
	idStrStatic< MAX_OSPATH > manifestName = mapName;
	manifestName.Replace( "game/", "maps/" );
	manifestName.Replace( "maps/maps/", "maps/" );
	manifestName.SetFileExtension( ".preload" );
	idPreloadManifest manifest;
	manifest.LoadManifest( manifestName );
	if( manifest.NumResources() >= 0 )
	{
		common->Printf( "Preloading collision models...\n" );
		int	start = Sys_Milliseconds();
		int numLoaded = 0;
		for( int i = 0; i < manifest.NumResources(); i++ )
		{
			const preloadEntry_s& p = manifest.GetPreloadByIndex( i );
			if( p.resType == PRELOAD_COLLISION )
			{
				//puncho start - R1.3: count only successful loads, including the world's handle 0
				cmHandle_t handle;
				if( LoadModel( p.resourceName, false, handle ) )
				{
					numLoaded++;
				}
				//puncho end
			}
		}
		int	end = Sys_Milliseconds();
		common->Printf( "%05d collision models preloaded ( or were already loaded ) in %5.1f seconds\n", numLoaded, ( end - start ) * 0.001 );
		common->Printf( "----------------------------------------\n" );
	}
}

/*
================
idCollisionModelManagerLocal::LoadMap
================
*/
//puncho - TC1: game loads keep the rebuilt models even when saving the .cm fails.
void idCollisionModelManagerLocal::LoadMap( const idMapFile* mapFile, bool ignoreOldCollisionFile )
{
	LoadMapChecked( mapFile, ignoreOldCollisionFile );
}

bool CM_CompileMap( const idMapFile* mapFile )
{
	const bool written = collisionModelManagerLocal.LoadMapChecked( mapFile, true );
	collisionModelManagerLocal.FreeMap();
	return written;
}

bool idCollisionModelManagerLocal::LoadMapChecked( const idMapFile* mapFile, bool ignoreOldCollisionFile )
{

	if( mapFile == NULL )
	{
		common->Error( "idCollisionModelManagerLocal::LoadMap: NULL mapFile" );
		return false;
	}

	// check whether we can keep the current collision map based on the mapName and mapFileTime
	if( loaded )
	{
		if( mapName.Icmp( mapFile->GetName() ) == 0 )
		{
			if( mapFile->GetFileTime() == mapFileTime )
			{
				common->DPrintf( "Using loaded version\n" );
				return true;
			}
			common->DPrintf( "Reloading modified map\n" );
		}
	}
	// also with no map loaded: models asked for before the first map sit in a table that FreeMap frees
	FreeMap();

	// clear the collision map
	Clear();

	// models
	//puncho start - R1.3: allocate the whole table with the final slot excluded from ordinary capacity
	maxModels = CM_MODEL_MAX_NORMAL;
	numModels = 0;
	models = ( cm_model_t** ) Mem_ClearedAlloc( MAX_CM_MODELS * sizeof( cm_model_t* ), TAG_COLLISION );
	//puncho end

	// setup hash to speed up finding shared vertices and edges
	SetupHash();

	common->UpdateLevelLoadPacifier();

	// cache _tracemodel material on the main thread and warm mainQueryCtx
	cachedTrmMaterial = declManager->FindMaterial( "_tracemodel", false );
	if( !cachedTrmMaterial )
	{
		common->FatalError( "_tracemodel material not found" );
	}
	GetMainQueryContext();

	common->UpdateLevelLoadPacifier();

	// build collision models
	const bool written = BuildModels( mapFile, ignoreOldCollisionFile ); //puncho - TC1

	common->UpdateLevelLoadPacifier();

	// save name and time stamp
	mapName = mapFile->GetName();
	mapFileTime = mapFile->GetFileTime();
	loaded = true;

	// shutdown the hash
	ShutdownHash();
	return written; //puncho - TC1: loaded is set, so FreeMap can release every model
}

/*
===================
idCollisionModelManagerLocal::GetModelName
===================
*/
const char* idCollisionModelManagerLocal::GetModelName( cmHandle_t model ) const
{
	if( model < 0 || model >= MAX_CM_MODELS || model >= numModels || !models[model] )	//puncho - R1.3: bound the table while requiring an ordinary loaded model
	{
		common->Printf( "idCollisionModelManagerLocal::GetModelBounds: invalid model handle\n" );
		return "";
	}
	return models[model]->GetName();
}

/*
===================
idCollisionModelManagerLocal::GetModelBounds
===================
*/
bool idCollisionModelManagerLocal::GetModelBounds( cmHandle_t model, idBounds& bounds ) const
{

	if( model < 0 || model >= MAX_CM_MODELS || model >= numModels || !models[model] )	//puncho - R1.3: bound the table while requiring an ordinary loaded model
	{
		common->Printf( "idCollisionModelManagerLocal::GetModelBounds: invalid model handle\n" );
		return false;
	}

	bounds = models[model]->bounds;
	return true;
}

/*
===================
idCollisionModelManagerLocal::GetModelContents
===================
*/
bool idCollisionModelManagerLocal::GetModelContents( cmHandle_t model, int& contents ) const
{
	if( model < 0 || model >= MAX_CM_MODELS || model >= numModels || !models[model] )	//puncho - R1.3: bound the table while requiring an ordinary loaded model
	{
		common->Printf( "idCollisionModelManagerLocal::GetModelContents: invalid model handle\n" );
		return false;
	}

	contents = models[model]->contents;

	return true;
}

/*
===================
idCollisionModelManagerLocal::GetModelNumVertices
===================
*/
int idCollisionModelManagerLocal::GetModelNumVertices( cmHandle_t model ) const
{
	if( model < 0 || model >= MAX_CM_MODELS || model >= numModels || models == NULL || !models[model] )
	{
		return 0;
	}
	return models[model]->numVertices;
}

/*
===================
idCollisionModelManagerLocal::GetModelNumPolygons
===================
*/
int idCollisionModelManagerLocal::GetModelNumPolygons( cmHandle_t model ) const
{
	if( model < 0 || model >= MAX_CM_MODELS || model >= numModels || models == NULL || !models[model] )
	{
		return 0;
	}
	return models[model]->numPolygonIds;
}

/*
===================
idCollisionModelManagerLocal::GetModelVertexWithContext
===================
*/
bool idCollisionModelManagerLocal::GetModelVertexWithContext( cmQueryContext_t* ctx, cmHandle_t model, int vertexNum, idVec3& vertex ) const
{
	const cm_model_t* cm = ResolveModel( ctx, model );
	if( cm == NULL )
	{
		common->Printf( "idCollisionModelManagerLocal::GetModelVertex: invalid model handle\n" );
		return false;
	}

	if( vertexNum < 0 || vertexNum >= cm->numVertices )
	{
		common->Printf( "idCollisionModelManagerLocal::GetModelVertex: invalid vertex number\n" );
		return false;
	}

	vertex = cm->vertices[vertexNum].p;

	return true;
}

/*
===================
idCollisionModelManagerLocal::GetModelVertex
===================
*/
bool idCollisionModelManagerLocal::GetModelVertex( cmHandle_t model, int vertexNum, idVec3& vertex ) const
{
	return GetModelVertexWithContext( ( model == CM_HANDLE_CTX_TRM ) ? GetMainQueryContext() : mainQueryCtx, model, vertexNum, vertex );
}

/*
===================
idCollisionModelManagerLocal::GetModelEdgeWithContext
===================
*/
bool idCollisionModelManagerLocal::GetModelEdgeWithContext( cmQueryContext_t* ctx, cmHandle_t model, int edgeNum, idVec3& start, idVec3& end ) const
{
	const cm_model_t* cm = ResolveModel( ctx, model );
	if( cm == NULL )
	{
		common->Printf( "idCollisionModelManagerLocal::GetModelEdge: invalid model handle\n" );
		return false;
	}

	const bool isTrm = ( model == CM_HANDLE_CTX_TRM || model == CM_MODEL_TRACE );
	const int edgeLimit = isTrm ? Min( cm->numEdges + 1, cm->maxEdges ) : cm->numEdges;
	edgeNum = abs( edgeNum );
	if( edgeNum < 0 || edgeNum >= edgeLimit )
	{
		common->Printf( "idCollisionModelManagerLocal::GetModelEdge: invalid edge number\n" );
		return false;
	}

	start = cm->vertices[cm->edges[edgeNum].vertexNum[0]].p;
	end = cm->vertices[cm->edges[edgeNum].vertexNum[1]].p;

	return true;
}

/*
===================
idCollisionModelManagerLocal::GetModelEdge
===================
*/
bool idCollisionModelManagerLocal::GetModelEdge( cmHandle_t model, int edgeNum, idVec3& start, idVec3& end ) const
{
	return GetModelEdgeWithContext( ( model == CM_HANDLE_CTX_TRM ) ? GetMainQueryContext() : mainQueryCtx, model, edgeNum, start, end );
}

// The final table already numbers each polygon once, in binary cache order.
// A BSP walk would revisit split leaves and touch shared trace checkcounts.
bool idCollisionModelManagerLocal::ExportModelTransformed( cmHandle_t handle, int mask, const idVec3& origin, const idMat3& axis, cmWorldSnapshot_t& snapshot, int& failedPolygon, bool append ) const
{
	failedPolygon = -1;
	if( !loaded || !models || handle < 0 || handle >= CM_MODEL_MAX_NORMAL || handle >= numModels || !models[handle] )
	{
		return false;
	}
	auto isFiniteFloat = []( float v ) -> bool
	{
		return std::isfinite( v );
	};
	if( !isFiniteFloat( origin.x ) || !isFiniteFloat( origin.y ) || !isFiniteFloat( origin.z ) )
	{
		return false;
	}
	for( int r = 0; r < 3; ++r )
	{
		if( !isFiniteFloat( axis[r].x ) || !isFiniteFloat( axis[r].y ) || !isFiniteFloat( axis[r].z ) )
		{
			return false;
		}
	}
	const bool rotated = axis.IsRotated();
	const bool translated = ( origin != vec3_origin );
	if( append || rotated )
	{
		for( int k = 0; k < 3; ++k )
		{
			if( std::fabs( axis[k].LengthSqr() - 1.0f ) > 1.0e-3f )
			{
				return false;
			}
		}
		if( std::fabs( axis[0] * axis[1] ) > 1.0e-3f ||
			std::fabs( axis[0] * axis[2] ) > 1.0e-3f ||
			std::fabs( axis[1] * axis[2] ) > 1.0e-3f ||
			( axis[0].Cross( axis[1] ) * axis[2] ) < 0.99f )
		{
			return false;
		}
	}
	const cm_model_t& model = *models[handle];
	if( ( handle == CM_MODEL_WORLD && idStr::Icmp( model.GetName(), "worldMap" ) ) || model.numPolygonIds < 0 || model.numPolygonIds > model.maxPolygonIds ||
		model.numVertices < 0 || model.numVertices > model.maxVertices || model.numEdges < 0 || model.numEdges > model.maxEdges ||
		( model.numPolygonIds && ( !model.polygonsById || !model.edges || !model.vertices ) ) ||
		model.numPolygonIds > INT_MAX / CM_MAX_POLYGON_EDGES || ( model.numVertices && !model.vertices ) )
	{
		return false;
	}

	if( !append )
	{
		snapshot.maxPlaneError = 0;
		snapshot.worstPolygon = -1;
		snapshot.worldPolygons = ~0u;
		snapshot.polygons.SetNum( 0 );
		snapshot.indices.SetNum( 0 );
		snapshot.vertices.SetNum( 0 );
	}

	const int initialVertices = snapshot.vertices.Num();
	const int initialIndices = snapshot.indices.Num();
	const int initialPolygons = snapshot.polygons.Num();
	const float initialMaxPlaneError = snapshot.maxPlaneError;
	const int initialWorstPolygon = snapshot.worstPolygon;

	if( model.numVertices > INT_MAX - initialVertices || model.numPolygonIds > INT_MAX - initialPolygons )
	{
		return false;
	}

	unsigned basePolygonId = 0u;
	if( append && initialPolygons > 0 )
	{
		const unsigned prevId = snapshot.polygons[initialPolygons - 1].polygonID;
		if( prevId == UINT_MAX || unsigned( model.numPolygonIds ) > UINT_MAX - ( prevId + 1u ) )
		{
			return false;
		}
		basePolygonId = prevId + 1u;
	}

	auto rollback = [&]()
	{
		snapshot.vertices.SetNum( initialVertices );
		snapshot.indices.SetNum( initialIndices );
		snapshot.polygons.SetNum( initialPolygons );
		snapshot.maxPlaneError = initialMaxPlaneError;
		snapshot.worstPolygon = initialWorstPolygon;
	};

	const unsigned baseVertex = unsigned( initialVertices );

	snapshot.vertices.SetNum( initialVertices + model.numVertices );
	for( int i = 0; i < model.numVertices; ++i )
	{
		const idVec3 v = rotated ? ( origin + model.vertices[i].p * axis ) : ( translated ? ( origin + model.vertices[i].p ) : model.vertices[i].p );
		if( !isFiniteFloat( v.x ) || !isFiniteFloat( v.y ) || !isFiniteFloat( v.z ) )
		{
			rollback();
			return false;
		}
		memcpy( snapshot.vertices[initialVertices + i].xyz, v.ToFloatPtr(), sizeof( snapshot.vertices[initialVertices + i].xyz ) );
	}

	if( initialPolygons + model.numPolygonIds > snapshot.polygons.NumAllocated() )
	{
		snapshot.polygons.Resize( initialPolygons + model.numPolygonIds );
	}
	int capacity = snapshot.indices.NumAllocated();
	const int desiredIndices = initialIndices + Min( model.numPolygonIds * 4, INT_MAX - initialIndices );
	if( desiredIndices > capacity )
	{
		capacity = desiredIndices;
		snapshot.indices.Resize( capacity );
	}

	for( int i = 0; i < model.numPolygonIds; ++i )
	{
		failedPolygon = i;
		// Variable-length records may be only four-byte aligned even on
		// 64-bit hosts. Do not dereference the packed material pointer.
		const byte* record = reinterpret_cast<const byte*>( model.polygonsById[i] );
		if( !record )
		{
			rollback();
			return false;
		}
		cm_polygon_t p;
		const size_t header = offsetof( cm_polygon_t, edges );
		memcpy( static_cast<void*>( &p ), record, header );
		if( !( p.contents & mask ) )
		{
			continue;
		}
		if( p.numEdges < 3 || p.numEdges > CM_MAX_POLYGON_EDGES || !p.material )
		{
			rollback();
			return false;
		}
		const int first = snapshot.indices.Num();
		if( p.numEdges > INT_MAX - first )
		{
			rollback();
			return false;
		}
		if( first + p.numEdges > capacity )
		{
			capacity = Max( first + p.numEdges, capacity + Min( Max( capacity / 2, 1 ), INT_MAX - capacity ) );
			snapshot.indices.Resize( capacity );
		}
		idVec3 n = rotated ? ( p.plane.Normal() * axis ) : p.plane.Normal();
		if( rotated )
		{
			if( n.Normalize() == 0.0f )
			{
				rollback();
				return false;
			}
		}
		if( !isFiniteFloat( n.x ) || !isFiniteFloat( n.y ) || !isFiniteFloat( n.z ) )
		{
			rollback();
			return false;
		}
		idVec3 worldPlaneOrigin = vec3_origin;
		if( rotated || translated )
		{
			const float localNormLenSq = p.plane.Normal().LengthSqr();
			if( !( localNormLenSq > 0.0f ) || !isFiniteFloat( localNormLenSq ) || !isFiniteFloat( p.plane.Dist() ) )
			{
				rollback();
				return false;
			}
			// idPlane stores a*x + b*y + c*z + d == 0 with Dist() == -d, so Normal() * x == Dist().
			const idVec3 localPlaneOrigin = p.plane.Normal() * ( p.plane.Dist() / localNormLenSq );
			worldPlaneOrigin = rotated ? ( origin + localPlaneOrigin * axis ) : ( origin + localPlaneOrigin );
			if( !isFiniteFloat( worldPlaneOrigin.x ) || !isFiniteFloat( worldPlaneOrigin.y ) || !isFiniteFloat( worldPlaneOrigin.z ) )
			{
				rollback();
				return false;
			}
		}
		const unsigned polyId = basePolygonId + unsigned( i );
		int last = -1;
		for( int j = 0; j < p.numEdges; ++j )
		{
			int index;
			memcpy( &index, record + header + j * sizeof( index ), sizeof( index ) );
			if( !index || index <= -model.numEdges || index >= model.numEdges )
			{
				rollback();
				return false;
			}
			const cm_edge_t& edge = model.edges[abs( index )];
			const int from = edge.vertexNum[index < 0];
			const int to = edge.vertexNum[index >= 0];
			if( from < 0 || from >= model.numVertices || to < 0 || to >= model.numVertices || ( j && from != last ) )
			{
				rollback();
				return false;
			}
			float delta;
			if( rotated || translated )
			{
				const sjMapVertex_t& wv = snapshot.vertices[baseVertex + unsigned( from )];
				const idVec3 worldVert( wv.xyz[0], wv.xyz[1], wv.xyz[2] );
				delta = idMath::Fabs( n * ( worldVert - worldPlaneOrigin ) );
			}
			else
			{
				delta = idMath::Fabs( p.plane.Distance( model.vertices[from].p ) );
			}
			if( delta > snapshot.maxPlaneError )
			{
				snapshot.maxPlaneError = delta;
				snapshot.worstPolygon = ( polyId <= unsigned( INT_MAX ) ) ? int( polyId ) : -1;
			}
			snapshot.indices.Append( baseVertex + unsigned( from ) );
			last = to;
		}
		if( baseVertex + unsigned( last ) != snapshot.indices[first] )
		{
			rollback();
			return false;
		}
		snapshot.polygons.Append( { unsigned( first ), unsigned( p.numEdges ), polyId,
			unsigned( p.contents ), unsigned( p.material->Index() ), { n.x, n.y, n.z } } );
	}
	failedPolygon = -1;
	return true;
}

bool idCollisionModelManagerLocal::ExportModel( cmHandle_t handle, int mask, cmWorldSnapshot_t& snapshot, int& failedPolygon ) const
{
	return ExportModelTransformed( handle, mask, vec3_origin, mat3_identity, snapshot, failedPolygon, false );
}

bool CM_ExportWorld( int mask, cmWorldSnapshot_t& snapshot, int& failedPolygon )
{
	return collisionModelManagerLocal.ExportModel( CM_MODEL_WORLD, mask, snapshot, failedPolygon );
}

bool CM_ExportCollider( cmHandle_t handle, int mask, cmWorldSnapshot_t& snapshot, int& failedPolygon )
{
	failedPolygon = -1;
	return handle > CM_MODEL_WORLD && collisionModelManagerLocal.ExportModel( handle, mask, snapshot, failedPolygon );
}

bool CM_AppendModel( cmHandle_t handle, int mask, const idVec3& origin, const idMat3& axis, cmWorldSnapshot_t& snapshot, int& failedPolygon )
{
	failedPolygon = -1;
	return handle > CM_MODEL_WORLD && collisionModelManagerLocal.ExportModelTransformed( handle, mask, origin, axis, snapshot, failedPolygon, true );
}

/*
===================
idCollisionModelManagerLocal::GetModelPolygonWithContext
===================
*/
bool idCollisionModelManagerLocal::GetModelPolygonWithContext( cmQueryContext_t* ctx, cmHandle_t model, int polygonNum, idFixedWinding& winding ) const
{
	int i, edgeNum;
	const cm_polygon_t* poly;

	const cm_model_t* cm = ResolveModel( ctx, model );
	if( cm == NULL )
	{
		common->Printf( "idCollisionModelManagerLocal::GetModelPolygon: invalid model handle\n" );
		return false;
	}

	//puncho start - OQ-B4: an id, looked up and range-checked: a contact from an older save holds a truncated address
	const bool isTrm = ( model == CM_HANDLE_CTX_TRM || model == CM_MODEL_TRACE );
	const int polyLimit = isTrm ? Min( cm->numPolygons, cm->numPolygonIds ) : cm->numPolygonIds;
	if( polygonNum < 0 || polygonNum >= polyLimit || cm->polygonsById == NULL )
	{
		common->Printf( "idCollisionModelManagerLocal::GetModelPolygon: invalid polygon number\n" );
		return false;
	}
	poly = cm->polygonsById[ polygonNum ];
	if( poly == NULL )
	{
		return false;
	}
	//puncho end
	winding.Clear();
	for( i = 0; i < poly->numEdges; i++ )
	{
		edgeNum = poly->edges[i];
		winding += cm->vertices[ cm->edges[abs( edgeNum )].vertexNum[INT32_SIGNBITSET( edgeNum )] ].p;
	}

	return true;
}

/*
===================
idCollisionModelManagerLocal::GetModelPolygon
===================
*/
bool idCollisionModelManagerLocal::GetModelPolygon( cmHandle_t model, int polygonNum, idFixedWinding& winding ) const
{
	return GetModelPolygonWithContext( ( model == CM_HANDLE_CTX_TRM ) ? GetMainQueryContext() : mainQueryCtx, model, polygonNum, winding );
}

void CM_GetNodeBounds( idBounds* bounds, cm_node_t* node );
int CM_GetNodeContents( cm_node_t* node );

const float idCollisionModelManager::CM_SCALE_MIN = 0.01f;
const float idCollisionModelManager::CM_SCALE_MAX = 65536.0f;
const float idCollisionModelManager::CM_SCALE_UNIT_EPS = 1e-4f;

/*
==================
idCollisionModelManager::IsValidModelScale
==================
*/
bool idCollisionModelManager::IsValidModelScale( const idVec3& scale )
{
	return std::isfinite( scale.x ) && std::isfinite( scale.y ) && std::isfinite( scale.z ) &&
		   scale.x > CM_SCALE_MIN && scale.y > CM_SCALE_MIN && scale.z > CM_SCALE_MIN &&
		   scale.x <= CM_SCALE_MAX && scale.y <= CM_SCALE_MAX && scale.z <= CM_SCALE_MAX;
}

/*
==================
idCollisionModelManager::IsUnitModelScale
==================
*/
bool idCollisionModelManager::IsUnitModelScale( const idVec3& scale )
{
	return idMath::Fabs( scale.x - 1.0f ) <= CM_SCALE_UNIT_EPS &&
		   idMath::Fabs( scale.y - 1.0f ) <= CM_SCALE_UNIT_EPS &&
		   idMath::Fabs( scale.z - 1.0f ) <= CM_SCALE_UNIT_EPS;
}

/*
==================
CM_ParseStrictFloat
==================
*/
static bool CM_ParseStrictFloat( const char* str, const char** outNext, float& outVal )
{
	if( str == NULL || str[0] == '\0' )
	{
		return false;
	}
	// Require strict positive decimal float syntax (no whitespace, signs, or hex-floats)
	const unsigned char c0 = ( unsigned char )str[0];
	if( !( ( c0 >= '0' && c0 <= '9' ) || c0 == '.' ) )
	{
		return false;
	}
	char* endPtr = NULL;
	const float val = strtof( str, &endPtr );
	if( endPtr == str || !std::isfinite( val ) )
	{
		return false;
	}
	for( const char* q = str; q < endPtr; q++ )
	{
		if( *q == 'x' || *q == 'X' )
		{
			return false;
		}
	}
	outVal = val;
	if( outNext != NULL )
	{
		*outNext = endPtr;
	}
	return true;
}

/*
==================
idCollisionModelManager::FormatScaledModelName
==================
*/
bool idCollisionModelManager::FormatScaledModelName( const char* baseName, const idVec3& scale, idStr& outName, idVec3* outCanonScale )
{
	if( baseName == NULL || baseName[0] == '\0' )
	{
		return false;
	}
	if( strstr( baseName, "?scale=" ) != NULL )
	{
		return false;
	}
	if( !IsValidModelScale( scale ) )
	{
		return false;
	}
	if( IsUnitModelScale( scale ) )
	{
		outName = baseName;
		if( outCanonScale != NULL )
		{
			outCanonScale->Set( 1.0f, 1.0f, 1.0f );
		}
		return true;
	}

	const float sx = ( idMath::Fabs( scale.x - 1.0f ) <= 1e-5f ) ? 1.0f : scale.x;
	const float sy = ( idMath::Fabs( scale.y - 1.0f ) <= 1e-5f ) ? 1.0f : scale.y;
	const float sz = ( idMath::Fabs( scale.z - 1.0f ) <= 1e-5f ) ? 1.0f : scale.z;

	char scaleBuf[96];
	idStr::snPrintf( scaleBuf, sizeof( scaleBuf ), "%.9g,%.9g,%.9g", sx, sy, sz );

	idVec3 parsed;
	const char* p = scaleBuf;
	if( !CM_ParseStrictFloat( p, &p, parsed.x ) || *p != ',' )
	{
		return false;
	}
	p++;
	if( !CM_ParseStrictFloat( p, &p, parsed.y ) || *p != ',' )
	{
		return false;
	}
	p++;
	if( !CM_ParseStrictFloat( p, &p, parsed.z ) || *p != '\0' )
	{
		return false;
	}
	if( !IsValidModelScale( parsed ) )
	{
		return false;
	}

	outName = va( "%s?scale=%s", baseName, scaleBuf );
	if( outCanonScale != NULL )
	{
		*outCanonScale = parsed;
	}
	return true;
}

/*
==================
idCollisionModelManager::ParseScaledModelName
==================
*/
bool idCollisionModelManager::ParseScaledModelName( const char* modelName, idStr& outBaseName, idVec3& outScale )
{
	if( modelName == NULL || modelName[0] == '\0' )
	{
		return false;
	}
	const char* tag = strstr( modelName, "?scale=" );
	if( tag == NULL || tag == modelName )
	{
		return false;
	}
	const char* spec = tag + 7;
	if( strstr( spec, "?scale=" ) != NULL )
	{
		return false;
	}

	idVec3 parsed;
	const char* p = spec;
	if( !CM_ParseStrictFloat( p, &p, parsed.x ) || *p != ',' )
	{
		return false;
	}
	p++;
	if( !CM_ParseStrictFloat( p, &p, parsed.y ) || *p != ',' )
	{
		return false;
	}
	p++;
	if( !CM_ParseStrictFloat( p, &p, parsed.z ) || *p != '\0' )
	{
		return false;
	}
	if( !IsValidModelScale( parsed ) )
	{
		return false;
	}

	outBaseName.CopyRange( modelName, 0, ( int )( tag - modelName ) );
	outScale = parsed;
	return true;
}

/*
==================
CM_ScalePlaneCofactor
==================
*/
static idPlane CM_ScalePlaneCofactor( const idPlane& srcPlane, const idVec3& scale )
{
	const float a = srcPlane[0];
	const float b = srcPlane[1];
	const float c = srcPlane[2];
	const float d = srcPlane[3];

	// Exact axial fast-path avoids 1-ULP drift on non-binary scale factors
	if( b == 0.0f && c == 0.0f && a != 0.0f )
	{
		const double absA = std::fabs( ( double )a );
		return idPlane( a > 0.0f ? 1.0f : -1.0f, 0.0f, 0.0f, ( float )( ( ( double )d * ( double )scale.x ) / absA ) );
	}
	if( a == 0.0f && c == 0.0f && b != 0.0f )
	{
		const double absB = std::fabs( ( double )b );
		return idPlane( 0.0f, b > 0.0f ? 1.0f : -1.0f, 0.0f, ( float )( ( ( double )d * ( double )scale.y ) / absB ) );
	}
	if( a == 0.0f && b == 0.0f && c != 0.0f )
	{
		const double absC = std::fabs( ( double )c );
		return idPlane( 0.0f, 0.0f, c > 0.0f ? 1.0f : -1.0f, ( float )( ( ( double )d * ( double )scale.z ) / absC ) );
	}

	const double nx = ( double )a / ( double )scale.x;
	const double ny = ( double )b / ( double )scale.y;
	const double nz = ( double )c / ( double )scale.z;
	const double lenSqr = nx * nx + ny * ny + nz * nz;
	if( !( lenSqr > 0.0 ) || !std::isfinite( lenSqr ) )
	{
		return srcPlane;
	}
	const double invLen = 1.0 / std::sqrt( lenSqr );
	return idPlane( ( float )( nx * invLen ), ( float )( ny * invLen ), ( float )( nz * invLen ), ( float )( ( double )d * invLen ) );
}

/*
==================
CM_ComputeScaledPolygonPlane

Reconstructs the scaled polygon plane via double-precision centroid Newell normal with
cofactor orientation lock and fallback so merged-polygon residuals cannot explode at large scales.
==================
*/
static idPlane CM_ComputeScaledPolygonPlane( const cm_model_t* dst, const cm_polygon_t* dstPoly, const idPlane& srcPlane, const idVec3& scale )
{
	const idPlane cofactor = CM_ScalePlaneCofactor( srcPlane, scale );
	const double cnx = ( double )cofactor[0];
	const double cny = ( double )cofactor[1];
	const double cnz = ( double )cofactor[2];

	const int numEdges = dstPoly->numEdges;
	if( numEdges < 3 || dst->vertices == NULL || dst->edges == NULL )
	{
		return cofactor;
	}

	double vx[CM_MAX_POLYGON_EDGES];
	double vy[CM_MAX_POLYGON_EDGES];
	double vz[CM_MAX_POLYGON_EDGES];
	int count = 0;
	double cx = 0.0;
	double cy = 0.0;
	double cz = 0.0;

	for( int k = 0; k < numEdges && count < CM_MAX_POLYGON_EDGES; k++ )
	{
		const int edgeNum = dstPoly->edges[k];
		const int absEdge = abs( edgeNum );
		if( absEdge <= 0 || absEdge >= dst->numEdges )
		{
			return cofactor;
		}
		const int vIdx = dst->edges[absEdge].vertexNum[INT32_SIGNBITSET( edgeNum )];
		if( vIdx < 0 || vIdx >= dst->numVertices )
		{
			return cofactor;
		}
		const idVec3& p = dst->vertices[vIdx].p;
		vx[count] = ( double )p.x;
		vy[count] = ( double )p.y;
		vz[count] = ( double )p.z;
		cx += vx[count];
		cy += vy[count];
		cz += vz[count];
		count++;
	}

	if( count < 3 )
	{
		return cofactor;
	}

	const double invCount = 1.0 / ( double )count;
	cx *= invCount;
	cy *= invCount;
	cz *= invCount;

	double nx = 0.0;
	double ny = 0.0;
	double nz = 0.0;
	for( int k = 0; k < count; k++ )
	{
		const int kn = ( k + 1 < count ) ? ( k + 1 ) : 0;
		const double ax = vx[k] - cx;
		const double ay = vy[k] - cy;
		const double az = vz[k] - cz;
		const double bx = vx[kn] - cx;
		const double by = vy[kn] - cy;
		const double bz = vz[kn] - cz;
		nx += ay * bz - az * by;
		ny += az * bx - ax * bz;
		nz += ax * by - ay * bx;
	}

	const double nLenSqr = nx * nx + ny * ny + nz * nz;
	if( nLenSqr > 1e-12 && std::isfinite( nLenSqr ) )
	{
		const double invLen = 1.0 / std::sqrt( nLenSqr );
		nx *= invLen;
		ny *= invLen;
		nz *= invLen;
		if( nx * cnx + ny * cny + nz * cnz < 0.0 )
		{
			nx = -nx;
			ny = -ny;
			nz = -nz;
		}
		const double d = -( nx * cx + ny * cy + nz * cz );
		if( std::isfinite( nx ) && std::isfinite( ny ) && std::isfinite( nz ) && std::isfinite( d ) )
		{
			return idPlane( ( float )nx, ( float )ny, ( float )nz, ( float )d );
		}
	}

	const double d = -( cnx * cx + cny * cy + cnz * cz );
	if( std::isfinite( d ) )
	{
		return idPlane( ( float )cnx, ( float )cny, ( float )cnz, ( float )d );
	}
	return cofactor;
}

static int CM_ClonePointerKey( const void* pointer, const idHashIndex& hash )
{
	const uint64 bits = ( uint64 )( uintptr_t )pointer;
	return hash.GenerateKey( ( int )( ( bits * 0x9E3779B97F4A7C15ULL ) >> 32 ) );
}

template< typename T >
static void CM_CloneAddUnique( idList< const T* >& list, idHashIndex& hash, const T* pointer )
{
	if( pointer == NULL )
	{
		return;
	}
	if( list.Num() < 64 )
	{
		if( list.FindIndex( pointer ) != -1 )
		{
			return;
		}
		const int idx = list.Append( pointer );
		if( list.Num() == 64 )
		{
			for( int i = 0; i < list.Num(); i++ )
			{
				hash.Add( CM_ClonePointerKey( list[i], hash ), i );
			}
		}
		( void )idx;
		return;
	}
	const int key = CM_ClonePointerKey( pointer, hash );
	for( int i = hash.First( key ); i != -1; i = hash.Next( i ) )
	{
		if( list[i] == pointer )
		{
			return;
		}
	}
	const int idx = list.Append( pointer );
	hash.Add( key, idx );
}

static void CM_CollectUniquePrimitives_r( const cm_node_t* node,
		idList< const cm_polygon_t* >& polys, idHashIndex& polyHash,
		idList< const cm_brush_t* >& brushes, idHashIndex& brushHash )
{
	while( node != NULL )
	{
		for( const cm_polygonRef_t* pref = node->polygons; pref != NULL; pref = pref->next )
		{
			CM_CloneAddUnique( polys, polyHash, pref->p );
		}
		for( const cm_brushRef_t* bref = node->brushes; bref != NULL; bref = bref->next )
		{
			CM_CloneAddUnique( brushes, brushHash, bref->b );
		}
		if( node->planeType == -1 )
		{
			break;
		}
		CM_CollectUniquePrimitives_r( node->children[0], polys, polyHash, brushes, brushHash );
		node = node->children[1];
	}
}

/*
==================
idCollisionModelManagerLocal::CloneScaledModel

Clones src strictly via its read-only logical graph (never mutating src checkcounts or touching
src block/slab internals), scales vertices/planes/bounds, rebuilds the axial BSP tree, recomputes
edge normals & sharp edges, and populates OQ-B4 polygon IDs.
==================
*/
cm_model_t* idCollisionModelManagerLocal::CloneScaledModel( const cm_model_t* src, const char* canonicalName, const idVec3& scale )
{
	if( src == NULL || canonicalName == NULL || canonicalName[0] == '\0' || !IsValidModelScale( scale ) )
	{
		return NULL;
	}

	idList< const cm_polygon_t* > srcPolys;
	idHashIndex polyHash;
	idList< const cm_brush_t* > srcBrushes;
	idHashIndex brushHash;

	if( src->node != NULL )
	{
		CM_CollectUniquePrimitives_r( src->node, srcPolys, polyHash, srcBrushes, brushHash );
	}

	size_t totalPolyBytes = 0;
	for( int i = 0; i < srcPolys.Num(); i++ )
	{
		const cm_polygon_t* sp = srcPolys[i];
		if( sp->numEdges < 3 || sp->numEdges > CM_MAX_POLYGON_EDGES )
		{
			return NULL;
		}
		const size_t polySize = CM_AlignedPolygonSize( sp->numEdges );
		if( totalPolyBytes > ( size_t )INT_MAX - sizeof( cm_polygonBlock_t ) - polySize )
		{
			return NULL;
		}
		totalPolyBytes += polySize;
	}

	size_t totalBrushBytes = 0;
	for( int i = 0; i < srcBrushes.Num(); i++ )
	{
		const cm_brush_t* sb = srcBrushes[i];
		if( sb->numPlanes < 1 )
		{
			return NULL;
		}
		const size_t brushSize = CM_AlignedBrushSize( sb->numPlanes );
		if( totalBrushBytes > ( size_t )INT_MAX - sizeof( cm_brushBlock_t ) - brushSize )
		{
			return NULL;
		}
		totalBrushBytes += brushSize;
	}

	cm_model_t* dst = AllocModel();
	dst->name = canonicalName;
	dst->isConvex = src->isConvex;
	dst->numRemovedPolys = src->numRemovedPolys;
	dst->numMergedPolys = src->numMergedPolys;

	// Clone & scale vertices
	if( src->numVertices > 0 )
	{
		if( src->vertices == NULL )
		{
			FreeModel( dst );
			return NULL;
		}
		dst->maxVertices = src->numVertices;
		dst->numVertices = src->numVertices;
		dst->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( dst->numVertices * sizeof( cm_vertex_t ), TAG_COLLISION );
		for( int i = 0; i < dst->numVertices; i++ )
		{
			const idVec3& sp = src->vertices[i].p;
			const float px = sp.x * scale.x;
			const float py = sp.y * scale.y;
			const float pz = sp.z * scale.z;
			if( !std::isfinite( px ) || !std::isfinite( py ) || !std::isfinite( pz ) )
			{
				FreeModel( dst );
				return NULL;
			}
			dst->vertices[i].p.Set( px, py, pz );
		}
	}

	// Clone edges (preserving internal & numUsers; zeroing normal for CalculateEdgeNormals)
	if( src->numEdges > 0 )
	{
		if( src->edges == NULL )
		{
			FreeModel( dst );
			return NULL;
		}
		dst->maxEdges = src->numEdges;
		dst->numEdges = src->numEdges;
		dst->edges = ( cm_edge_t* ) Mem_ClearedAlloc( dst->numEdges * sizeof( cm_edge_t ), TAG_COLLISION );
		int numInternal = 0;
		for( int i = 0; i < dst->numEdges; i++ )
		{
			dst->edges[i].internal = src->edges[i].internal;
			dst->edges[i].numUsers = src->edges[i].numUsers;
			dst->edges[i].vertexNum[0] = src->edges[i].vertexNum[0];
			dst->edges[i].vertexNum[1] = src->edges[i].vertexNum[1];
			dst->edges[i].normal.Zero();
			if( i > 0 && dst->edges[i].internal )
			{
				numInternal++;
			}
		}
		dst->numInternalEdges = numInternal;
	}

	// Pre-allocate exact polygon & brush blocks (leave numPolygons/polygonMemory/numBrushes/brushMemory == 0)
	if( totalPolyBytes > 0 )
	{
		dst->polygonBlock = ( cm_polygonBlock_t* ) Mem_ClearedAlloc( sizeof( cm_polygonBlock_t ) + totalPolyBytes, TAG_COLLISION );
		dst->polygonBlock->bytesRemaining = ( int )totalPolyBytes;
		dst->polygonBlock->next = ( ( byte* ) dst->polygonBlock ) + sizeof( cm_polygonBlock_t );
		dst->polygonBlock->end = dst->polygonBlock->next + totalPolyBytes;
	}
	if( totalBrushBytes > 0 )
	{
		dst->brushBlock = ( cm_brushBlock_t* ) Mem_ClearedAlloc( sizeof( cm_brushBlock_t ) + totalBrushBytes, TAG_COLLISION );
		dst->brushBlock->bytesRemaining = ( int )totalBrushBytes;
		dst->brushBlock->next = ( ( byte* ) dst->brushBlock ) + sizeof( cm_brushBlock_t );
		dst->brushBlock->end = dst->brushBlock->next + totalBrushBytes;
	}

	// Allocate single root node before rebuilding axial BSP
	dst->node = AllocNode( dst, NODE_BLOCK_SIZE_SMALL );
	memset( dst->node, 0, sizeof( cm_node_t ) );
	dst->node->planeType = -1;
	dst->numNodes = 1;

	// Clone polygons
	for( int i = 0; i < srcPolys.Num(); i++ )
	{
		const cm_polygon_t* sp = srcPolys[i];
		cm_polygon_t* dp = AllocPolygon( dst, sp->numEdges );
		dp->checkIndex = -1;
		dp->contents = sp->contents;
		dp->material = sp->material;
		dp->numEdges = sp->numEdges;

		dp->bounds.Clear();
		bool hasVertBounds = false;
		for( int e = 0; e < sp->numEdges; e++ )
		{
			const int edgeNum = sp->edges[e];
			dp->edges[e] = edgeNum;
			const int absEdge = abs( edgeNum );
			if( absEdge > 0 && absEdge < dst->numEdges )
			{
				const int v0 = dst->edges[absEdge].vertexNum[0];
				const int v1 = dst->edges[absEdge].vertexNum[1];
				if( v0 >= 0 && v0 < dst->numVertices )
				{
					dp->bounds.AddPoint( dst->vertices[v0].p );
					hasVertBounds = true;
				}
				if( v1 >= 0 && v1 < dst->numVertices )
				{
					dp->bounds.AddPoint( dst->vertices[v1].p );
					hasVertBounds = true;
				}
			}
		}
		if( !hasVertBounds )
		{
			for( int k = 0; k < 3; k++ )
			{
				dp->bounds[0][k] = sp->bounds[0][k] * scale[k];
				dp->bounds[1][k] = sp->bounds[1][k] * scale[k];
			}
		}
		for( int k = 0; k < 3; k++ )
		{
			if( !std::isfinite( dp->bounds[0][k] ) || !std::isfinite( dp->bounds[1][k] ) )
			{
				FreeModel( dst );
				return NULL;
			}
		}

		dp->plane = CM_ComputeScaledPolygonPlane( dst, dp, sp->plane, scale );
		if( !std::isfinite( dp->plane[0] ) || !std::isfinite( dp->plane[1] ) ||
			!std::isfinite( dp->plane[2] ) || !std::isfinite( dp->plane[3] ) )
		{
			FreeModel( dst );
			return NULL;
		}
		AddPolygonToNode( dst, dst->node, dp );
	}

	// Clone brushes
	for( int i = 0; i < srcBrushes.Num(); i++ )
	{
		const cm_brush_t* sb = srcBrushes[i];
		cm_brush_t* db = AllocBrush( dst, sb->numPlanes );
		db->checkIndex = -1;
		db->contents = sb->contents;
		db->material = sb->material;
		db->primitiveNum = sb->primitiveNum;
		db->numPlanes = sb->numPlanes;

		for( int k = 0; k < 3; k++ )
		{
			db->bounds[0][k] = sb->bounds[0][k] * scale[k];
			db->bounds[1][k] = sb->bounds[1][k] * scale[k];
			if( !std::isfinite( db->bounds[0][k] ) || !std::isfinite( db->bounds[1][k] ) )
			{
				FreeModel( dst );
				return NULL;
			}
		}
		for( int p = 0; p < sb->numPlanes; p++ )
		{
			db->planes[p] = CM_ScalePlaneCofactor( sb->planes[p], scale );
			if( !std::isfinite( db->planes[p][0] ) || !std::isfinite( db->planes[p][1] ) ||
				!std::isfinite( db->planes[p][2] ) || !std::isfinite( db->planes[p][3] ) )
			{
				FreeModel( dst );
				return NULL;
			}
		}
		AddBrushToNode( dst, dst->node, db );
	}

	// Rebuild axial BSP tree on scaled AABBs for exact FreeTree_r & spatial subdivision parity
	if( dst->numPolygons > 0 || dst->numBrushes > 0 )
	{
		dst->node = CreateAxialBSPTree( dst, dst->node );
	}

	// Recompute mitered edge normals and sharp edge count for scaled geometry
	dst->numSharpEdges = 0;
	CalculateEdgeNormals( dst, dst->node );

	// Finalize bounds, contents, memory accounting, OQ-B4 polygon IDs, and dense check indices
	CM_GetNodeBounds( &dst->bounds, dst->node );
	if( dst->bounds.IsCleared() )
	{
		dst->bounds.Zero();
	}
	dst->contents = CM_GetNodeContents( dst->node );
	dst->usedMemory = ( int64 )dst->numVertices * ( int64 )sizeof( cm_vertex_t ) +
					  ( int64 )dst->numEdges * ( int64 )sizeof( cm_edge_t ) +
					  ( int64 )dst->polygonMemory +
					  ( int64 )dst->brushMemory +
					  ( int64 )dst->numNodes * ( int64 )sizeof( cm_node_t ) +
					  ( int64 )dst->numPolygonRefs * ( int64 )sizeof( cm_polygonRef_t ) +
					  ( int64 )dst->numBrushRefs * ( int64 )sizeof( cm_brushRef_t );
	NumberPolygons( dst );
	AssignCheckIndices( dst );

	return dst;
}

/*
==================
idCollisionModelManagerLocal::LoadScaledModel
==================
*/
bool idCollisionModelManagerLocal::LoadScaledModel( const char* modelName, const idVec3& scale, const bool precache, cmHandle_t& outHandle )
{
	if( modelName == NULL || modelName[0] == '\0' )
	{
		return false;
	}
	if( !IsValidModelScale( scale ) )
	{
		common->Warning( "idCollisionModelManagerLocal::LoadScaledModel: invalid scale (%.6g, %.6g, %.6g) for '%s'", scale.x, scale.y, scale.z, modelName );
		return false;
	}
	if( IsUnitModelScale( scale ) )
	{
		return LoadModel( modelName, precache, outHandle );
	}

	idStr canonicalName;
	idVec3 canonScale;
	if( !FormatScaledModelName( modelName, scale, canonicalName, &canonScale ) )
	{
		common->Warning( "idCollisionModelManagerLocal::LoadScaledModel: failed to format scaled name for '%s'", modelName );
		return false;
	}

	const cmHandle_t existing = FindModel( canonicalName.c_str() );
	if( existing >= 0 )
	{
		outHandle = existing;
		return true;
	}

	// Precache-only passes only warm the base .cm/.bcmodel and never clone into RAM
	if( precache )
	{
		cmHandle_t dummy = 0;
		LoadModel( modelName, true, dummy );
		return false;
	}

	cmHandle_t baseHandle = 0;
	if( !LoadModel( modelName, false, baseHandle ) )
	{
		return false;
	}
	if( baseHandle < 0 || baseHandle >= numModels || baseHandle == CM_MODEL_TRACE || models == NULL || models[baseHandle] == NULL )
	{
		return false;
	}

	// Re-check capacity AFTER loading the base model so we never overwrite CM_MODEL_TRACE
	if( numModels >= CM_MODEL_MAX_NORMAL )
	{
		common->Error( "idCollisionModelManagerLocal::LoadScaledModel: %s: collision model %d refused, %d loaded (CM_MODEL_MAX_NORMAL %d of MAX_CM_MODELS %d)", canonicalName.c_str(), numModels + 1, numModels, CM_MODEL_MAX_NORMAL, MAX_CM_MODELS );
		return false;
	}

	cm_model_t* cloned = CloneScaledModel( models[baseHandle], canonicalName.c_str(), canonScale );
	if( cloned == NULL )
	{
		common->Warning( "idCollisionModelManagerLocal::LoadScaledModel: CloneScaledModel failed for '%s'", canonicalName.c_str() );
		return false;
	}

	models[numModels] = cloned;
	outHandle = numModels++;
	return true;
}

/*
==================
idCollisionModelManagerLocal::LoadModel
==================
*/
static bool CM_FileStartsWithUbcMagic( const char* relPath )
{
	const int layer = fileSystem->GetFileLayer( relPath );
	if( layer < 0 )
	{
		return false;
	}
	char magic[ 4 ] = {};
	return ( fileSystem->ReadFilePrefix( relPath, magic, 4, layer ) == 4 ) && ( memcmp( magic, UBC_MAGIC, 4 ) == 0 );
}

//puncho start - R1.3: separate load status from handle 0 and keep every append below the trace slot
bool idCollisionModelManagerLocal::LoadModel( const char* modelName, const bool precache, cmHandle_t& outHandle )
{
	int handle;

	if( modelName == NULL || modelName[0] == '\0' )
	{
		return false;
	}

	handle = FindModel( modelName );
	if( handle >= 0 )
	{
		outHandle = handle;
		return true;
	}

	if( strstr( modelName, "?scale=" ) != NULL )
	{
		idStr baseName;
		idVec3 scale;
		if( !ParseScaledModelName( modelName, baseName, scale ) )
		{
			common->Warning( "idCollisionModelManagerLocal::LoadModel: malformed scaled model name '%s'", modelName );
			return false;
		}
		return LoadScaledModel( baseName.c_str(), scale, precache, outHandle );
	}

	if( numModels >= CM_MODEL_MAX_NORMAL )
	{
		common->Error( "idCollisionModelManagerLocal::LoadModel: %s: collision model %d refused, %d loaded (CM_MODEL_MAX_NORMAL %d of MAX_CM_MODELS %d)", modelName, numModels + 1, numModels, CM_MODEL_MAX_NORMAL, MAX_CM_MODELS );
		return false;
	}

	idStr generatedFileName = CM_BuildGeneratedCollisionFileName( modelName );

	const bool isGltf = gltfManager::IsGltfFile( modelName );
	idStr sourceRelPath;
	if( isGltf )
	{
		int id = -1;
		idStr tmp;
		idStr file = modelName;
		gltfManager::ExtractIdentifier( file, id, tmp );
		sourceRelPath = file;
	}
	else
	{
		sourceRelPath = modelName;
	}

	ID_TIME_T sourceTimeStamp = FILE_NOT_FOUND_TIMESTAMP;
	uint64 sourceLength = 0;
	resolvedFile_t srcLoc;
	memset( &srcLoc, 0, sizeof( srcLoc ) );
	if( fileSystem->LocateFile( sourceRelPath.c_str(), srcLoc, FSFLAG_SEARCH_DIRS ) )
	{
		sourceTimeStamp = srcLoc.timestamp;
		sourceLength = srcLoc.length;
	}

	if( models == NULL )
	{
		// raynorpat: best clear this if there are no models ( hit by dmap )
		maxModels = CM_MODEL_MAX_NORMAL;
		numModels = 0;
		models = ( cm_model_t** ) Mem_ClearedAlloc( MAX_CM_MODELS * sizeof( cm_model_t* ), TAG_COLLISION );
	}

	// WP-BC1 / WP-CQ6 section 4.2: companion <model>.cm precedence over loose/older .bcmodel
	// (including glTF models whose base path was resolved via ExtractIdentifier above).
	idStr cmCandidate = sourceRelPath;
	cmCandidate.SetFileExtension( "cm" );
	resolvedFile_t cmLoc;
	memset( &cmLoc, 0, sizeof( cmLoc ) );
	const bool cmExists = fileSystem->LocateFile( cmCandidate.c_str(), cmLoc, FSFLAG_SEARCH_DIRS );
	bool cmIsDirectUbc = false;
	bool checkedCmUbc = false;
	bool packBcWins = false;
	bool triedCmFirst = false;

	if( cmExists )
	{
		resolvedFile_t bcLoc;
		memset( &bcLoc, 0, sizeof( bcLoc ) );
		const bool bcExists = fileSystem->LocateFile( generatedFileName.c_str(), bcLoc, FSFLAG_SEARCH_DIRS );

		if( bcExists && bcLoc.kind != 0 )
		{
			if( fileSystem->InProductionMode() )
			{
				packBcWins = true;
			}
			else if( cvarSystem->GetCVarInteger( "fs_resourceLoadPriority" ) == 1 )
			{
				const int cmLayer = fileSystem->GetFileLayer( cmCandidate.c_str() );
				const int bcLayer = fileSystem->GetFileLayer( generatedFileName.c_str() );
				if( cmLayer <= bcLayer )
				{
					packBcWins = true;
				}
			}
		}

		if( !packBcWins )
		{
			cmIsDirectUbc = CM_FileStartsWithUbcMagic( cmCandidate.c_str() );
			checkedCmUbc = true;
			if( cmIsDirectUbc )
			{
				// Direct binary UBC1 'CMBF' .cm loads straight into a single slab without a redundant .bcmodel
				triedCmFirst = true;
				const int firstModel = numModels;
				if( LoadCollisionModelFile( modelName, 0 ) )
				{
					handle = FindModel( modelName );
					if( handle >= 0 && handle < numModels )
					{
						outHandle = handle;
						return true;
					}
					common->Warning( "idCollisionModelManagerLocal::LoadModel: collision file for '%s' contains different model", modelName );
					while( numModels > firstModel )
					{
						FreeModel( models[--numModels] );
						models[numModels] = NULL;
					}
					numModelsHashed = 0;
				}
			}
		}
	}

	const bool useCmAsSource = cmExists && !packBcWins && !cmIsDirectUbc;
	const char* bcSourcePath = useCmAsSource ? cmCandidate.c_str() : sourceRelPath.c_str();
	const ID_TIME_T bcSourceTime = useCmAsSource ? cmLoc.timestamp : sourceTimeStamp;
	const uint64 bcSourceLen = useCmAsSource ? cmLoc.length : sourceLength;

	models[ numModels ] = LoadBinaryModelWithSource( generatedFileName, bcSourcePath, bcSourceTime, bcSourceLen, modelName );
	if( models[ numModels ] != NULL )
	{
		numModels++;
		if( cvarSystem->GetCVarBool( "fs_buildresources" ) )
		{
			// for resource gathering write this model to the preload file for this map
			fileSystem->AddCollisionPreload( modelName );
		}
		outHandle = numModels - 1;
		return true;
	}

	// When a companion <model>.cm was deleted in dev mode, purge any orphaned loose generated/<model>.bcm
	// so it cannot resurrect deleted .cm geometry or poison generated/collision/<model>.bcmodel.
	bool allowPackedBcmFallback = false;
	if( !cmExists )
	{
		idStrStatic< MAX_OSPATH > orphanBcmName = sourceRelPath;
		orphanBcmName.Insert( "generated/", 0 );
		orphanBcmName.SetFileExtension( "bcm" );
		resolvedFile_t bcmLoc;
		memset( &bcmLoc, 0, sizeof( bcmLoc ) );
		if( fileSystem->LocateFile( orphanBcmName.c_str(), bcmLoc, FSFLAG_SEARCH_DIRS ) )
		{
			if( bcmLoc.kind != 0 || fileSystem->InProductionMode() )
			{
				allowPackedBcmFallback = true;
			}
			else if( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP && bcmLoc.osPath[ 0 ] != '\0' )
			{
				FS_RemoveExplicitOSFile( bcmLoc.osPath );
			}
		}
	}

	// try to load a .cm file (or packed/production .bcm fallback when no loose .cm exists)
	if( !triedCmFirst && ( cmExists || allowPackedBcmFallback ) )
	{
		const int firstModel = numModels;
		if( LoadCollisionModelFile( modelName, 0 ) )
		{
			handle = FindModel( modelName );
			if( handle >= 0 && handle < numModels )
			{
				cm_model_t* cm = models[ handle ];
				if( cmExists && !checkedCmUbc )
				{
					cmIsDirectUbc = CM_FileStartsWithUbcMagic( cmCandidate.c_str() );
					checkedCmUbc = true;
				}
				if( cmExists && !cmIsDirectUbc )
				{
					WriteBinaryModelWithSource( cm, generatedFileName, cmCandidate.c_str(), cmLoc.timestamp, cmLoc.length );
				}
				outHandle = handle;
				return true;
			}
			else
			{
				common->Warning( "idCollisionModelManagerLocal::LoadModel: collision file for '%s' contains different model", modelName );
				// the file is read again for the next name it lacks (each mesh of a glTF file): keep none of its models
				while( numModels > firstModel )
				{
					FreeModel( models[--numModels] );
					models[numModels] = NULL;
				}
				numModelsHashed = 0;	// FindModel listed them above
			}
		}
	}

	// if only precaching .cm files do not waste memory converting render models
	if( precache )
	{
		return false;
	}

	// The container may have filled the table without containing the requested name.
	if( numModels >= CM_MODEL_MAX_NORMAL )
	{
		common->Error( "idCollisionModelManagerLocal::LoadModel: %s: collision model %d refused, %d loaded (CM_MODEL_MAX_NORMAL %d of MAX_CM_MODELS %d)", modelName, numModels + 1, numModels, CM_MODEL_MAX_NORMAL, MAX_CM_MODELS );
		return false;
	}

	// try to load a .ASE or .LWO or glTF model and convert it to a collision model (binary cache already checked above)
	models[ numModels ] = LoadRenderModel( modelName, false );
	if( models[ numModels ] != NULL )
	{
		numModels++;
		outHandle = numModels - 1;
		return true;
	}

	return false;
}
//puncho end

/*
==================
idCollisionModelManagerLocal::TrmFromModel_r
==================
*/
bool idCollisionModelManagerLocal::TrmFromModel_r( idTraceModel& trm, const cm_node_t* node, cmVisitedSet_t& visited )
{
	const cm_polygonRef_t* pref;
	const cm_polygon_t* p;
	int i;

	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			p = pref->p;

			if( !visited.Visit( p ) )
			{
				continue;
			}

			// a collision polygon may have up to CM_MAX_POLYGON_EDGES ( 64 ) edges, a trace model polygon holds
			// MAX_TRACEMODEL_POLYEDGES ( 16 ): a flat two-sided plate of 19 to 32 corners passed the vertex and edge
			// totals and was copied past traceModelPoly_t::edges into the next polygon and past the trace model
			if( trm.numPolys >= MAX_TRACEMODEL_POLYS || p->numEdges > MAX_TRACEMODEL_POLYEDGES )
			{
				return false;
			}
			// copy polygon properties
			trm.polys[ trm.numPolys ].bounds = p->bounds;
			trm.polys[ trm.numPolys ].normal = p->plane.Normal();
			trm.polys[ trm.numPolys ].dist = p->plane.Dist();
			trm.polys[ trm.numPolys ].numEdges = p->numEdges;
			// copy edge index
			for( i = 0; i < p->numEdges; i++ )
			{
				trm.polys[ trm.numPolys ].edges[ i ] = p->edges[ i ];
			}
			trm.numPolys++;
		}
		if( node->planeType == -1 )
		{
			break;
		}
		if( !TrmFromModel_r( trm, node->children[1], visited ) )
		{
			return false;
		}
		node = node->children[0];
	}
	return true;
}

// F1-02: diagnostic helper to surface twoSided/acousticThin materials when TrmFromModel rejects an open/doubled hull
static const char* CM_FindBackSidedMaterial_r( const cm_node_t* node )
{
	while( node != NULL )
	{
		for( const cm_polygonRef_t* pref = node->polygons; pref; pref = pref->next )
		{
			if( pref->p != NULL && pref->p->material != NULL && CM_HasBackSide( pref->p->material ) )
			{
				return pref->p->material->GetName();
			}
		}
		if( node->planeType == -1 )
		{
			break;
		}
		const char* found = CM_FindBackSidedMaterial_r( node->children[1] );
		if( found != NULL )
		{
			return found;
		}
		node = node->children[0];
	}
	return NULL;
}

/*
==================
SetupFallbackTraceModel

  A model that does not fit a trace model hull, or that is not an enclosed hull, used to make
  TrmFromModel fail, and idMoveable and idMoveableItem took the game down with common->Error.
  A box around the model keeps the object moving and the game running.
==================
*/
static bool SetupFallbackTraceModel( const cm_model_t* model, idTraceModel& trm, const char* reason )
{
	if( model == NULL || model->bounds.IsCleared() )
	{
		return false;
	}

	idBounds	fallbackBounds = model->bounds;

	// a box with no thickness in an axis cannot be traced against
	for( int axis = 0; axis < 3; axis++ )
	{
		if( fallbackBounds[1][axis] - fallbackBounds[0][axis] < 0.1f )
		{
			const float mid = 0.5f * ( fallbackBounds[0][axis] + fallbackBounds[1][axis] );
			fallbackBounds[0][axis] = mid - 0.5f;
			fallbackBounds[1][axis] = mid + 0.5f;
		}
	}

	// common->Warning adds the newline itself
	common->Warning( "idCollisionModelManagerLocal::TrmFromModel: model %s (%s) exceeds trace model hull limits; using bounding-box collision fallback",
					 model->GetName(), reason );

	// SetupBox builds the whole hull: 8 verts, 12 edges, 6 polys, edge normals, offset and isConvex
	trm.SetupBox( fallbackBounds );

	return true;
}

/*
==================
idCollisionModelManagerLocal::TrmFromModel

  NOTE: polygon merging can merge colinear edges and as such might cause dangling edges.
==================
*/
bool idCollisionModelManagerLocal::TrmFromModel( const cm_model_t* model, idTraceModel& trm )
{
	int i, j, numEdgeUsers[MAX_TRACEMODEL_EDGES + 1];

	// if the model has too many vertices to fit in a trace model
	if( model->numVertices > MAX_TRACEMODEL_VERTS )
	{
		PrintModelInfo( model );
		return SetupFallbackTraceModel( model, trm, "too many vertices" );
	}

	// plus one because the collision model accounts for the first unused edge
	if( model->numEdges > MAX_TRACEMODEL_EDGES + 1 )
	{
		const char* backSidedMat = CM_FindBackSidedMaterial_r( model->node );
		common->Printf( "idCollisionModelManagerLocal::TrmFromModel: model %s has too many edges%s%s.\n", model->GetName(),
						backSidedMat ? " (twoSided/acousticThin material: " : "", backSidedMat ? va( "%s)", backSidedMat ) : "" );
		PrintModelInfo( model );
		return SetupFallbackTraceModel( model, trm, "too many edges" );
	}

	trm.type = TRM_CUSTOM;
	trm.numVerts = 0;
	trm.numEdges = 1;
	trm.numPolys = 0;
	trm.bounds.Clear();

	// copy polygons
	cmVisitedSet_t visited;
	visited.Reserve( model->numPolygons );
	if( !TrmFromModel_r( trm, model->node, visited ) )
	{
		// TrmFromModel_r stops at the first polygon that does not fit: with room left for a polygon, it was its edge count
		const char* reason = ( trm.numPolys >= MAX_TRACEMODEL_POLYS ) ? "too many polygons" : "a polygon with too many edges";
		const char* backSidedMat = CM_FindBackSidedMaterial_r( model->node );
		common->Printf( "idCollisionModelManagerLocal::TrmFromModel: model %s has %s%s%s.\n", model->GetName(), reason,
						backSidedMat ? " (twoSided/acousticThin material: " : "", backSidedMat ? va( "%s)", backSidedMat ) : "" );
		PrintModelInfo( model );
		return SetupFallbackTraceModel( model, trm, reason );
	}

	// copy vertices
	for( i = 0; i < model->numVertices; i++ )
	{
		trm.verts[ i ] = model->vertices[ i ].p;
		trm.bounds.AddPoint( trm.verts[ i ] );
	}
	trm.numVerts = model->numVertices;

	// copy edges
	for( i = 0; i < model->numEdges; i++ )
	{
		trm.edges[ i ].v[0] = model->edges[ i ].vertexNum[0];
		trm.edges[ i ].v[1] = model->edges[ i ].vertexNum[1];
	}
	// minus one because the collision model accounts for the first unused edge
	trm.numEdges = model->numEdges - 1;

	// each edge should be used exactly twice
	memset( numEdgeUsers, 0, sizeof( numEdgeUsers ) );
	for( i = 0; i < trm.numPolys; i++ )
	{
		for( j = 0; j < trm.polys[i].numEdges; j++ )
		{
			numEdgeUsers[ abs( trm.polys[i].edges[j] ) ]++;
		}
	}
	for( i = 1; i <= trm.numEdges; i++ )
	{
		if( numEdgeUsers[i] != 2 )
		{
			PrintModelInfo( model );
			return SetupFallbackTraceModel( model, trm, "dangling edges, the model has to be an enclosed hull" );
		}
	}

	// assume convex
	trm.isConvex = true;
	// check if really convex
	for( i = 0; i < trm.numPolys; i++ )
	{
		// to be convex no vertices should be in front of any polygon plane
		for( j = 0; j < trm.numVerts; j++ )
		{
			if( trm.polys[ i ].normal * trm.verts[ j ] - trm.polys[ i ].dist > 0.01f )
			{
				trm.isConvex = false;
				break;
			}
		}
		if( j < trm.numVerts )
		{
			break;
		}
	}

	// offset to center of model
	trm.offset = trm.bounds.GetCenter();

	trm.GenerateEdgeNormals();

	return true;
}

/*
==================
idCollisionModelManagerLocal::TrmFromModel
==================
*/
bool idCollisionModelManagerLocal::TrmFromModel( const char* modelName, idTraceModel& trm )
{
	cmHandle_t handle;

	if( !LoadModel( modelName, false, handle ) )	//puncho - R1.3: a loaded world's handle 0 is a valid conversion source
	{
		common->Printf( "idCollisionModelManagerLocal::TrmFromModel: model %s not found.\n", modelName );
		return false;
	}

	return TrmFromModel( models[ handle ], trm );
}
