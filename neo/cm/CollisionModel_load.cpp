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
#include "../tools/compilers/compiler_public.h" //puncho - TC1
#include "../tools/compilers/dmap/CompilerPhase.h" //puncho - TC0
#include "../renderer/Model_gltf.h"

#define CMODEL_BINARYFILE_EXT	"bcmodel"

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
idCollisionModelManagerLocal::Clear
================
*/
void idCollisionModelManagerLocal::Clear()
{
	mapName.Clear();
	mapFileTime = 0;
	loaded = 0;
	numMergesRefused = numPolygonsRefused = 0;
	checkCount = 0;
	maxModels = 0;
	numModels = 0;
	models = NULL;
	modelNameHash.Free();
	numModelsHashed = 0;
	memset( trmPolygons, 0, sizeof( trmPolygons ) );
	trmBrushes[0] = NULL;
	trmMaterial = NULL;
	numProcNodes = 0;
	procNodes = NULL;
	getContacts = false;
	contacts = NULL;
	maxContacts = 0;
	numContacts = 0;
}

/*
================
idCollisionModelManagerLocal::RemovePolygonReferences_r
================
*/
void idCollisionModelManagerLocal::RemovePolygonReferences_r( cm_node_t* node, cm_polygon_t* p )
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
void idCollisionModelManagerLocal::RemoveBrushReferences_r( cm_node_t* node, cm_brush_t* b )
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
void idCollisionModelManagerLocal::FreeNode( cm_node_t* node )
{
	// don't free the node here
	// the nodes are allocated in blocks which are freed when the model is freed
}

/*
================
idCollisionModelManagerLocal::FreePolygonReference
================
*/
void idCollisionModelManagerLocal::FreePolygonReference( cm_polygonRef_t* pref )
{
	// don't free the polygon reference here
	// the polygon references are allocated in blocks which are freed when the model is freed
}

/*
================
idCollisionModelManagerLocal::FreeBrushReference
================
*/
void idCollisionModelManagerLocal::FreeBrushReference( cm_brushRef_t* bref )
{
	// don't free the brush reference here
	// the brush references are allocated in blocks which are freed when the model is freed
}

/*
================
idCollisionModelManagerLocal::FreePolygon
================
*/
void idCollisionModelManagerLocal::FreePolygon( cm_model_t* model, cm_polygon_t* poly )
{
	model->numPolygons--;
	model->polygonMemory -= CM_PolygonByteSize( poly->numEdges );
	if( model->polygonBlock == NULL )
	{
		Mem_Free( poly );
	}
	else
	{
		const uintptr_t blockStart = ( uintptr_t )( ( ( byte* )model->polygonBlock ) + sizeof( cm_polygonBlock_t ) );
		const uintptr_t blockEnd = ( uintptr_t )model->polygonBlock->next;
		if( ( uintptr_t )poly < blockStart || ( uintptr_t )poly >= blockEnd )
		{
			Mem_Free( poly );
		}
	}
}

/*
================
idCollisionModelManagerLocal::FreeBrush
================
*/
void idCollisionModelManagerLocal::FreeBrush( cm_model_t* model, cm_brush_t* brush )
{
	model->numBrushes--;
	model->brushMemory -= CM_BrushByteSize( brush->numPlanes );
	if( model->brushBlock == NULL )
	{
		Mem_Free( brush );
	}
	else
	{
		const uintptr_t blockStart = ( uintptr_t )( ( ( byte* )model->brushBlock ) + sizeof( cm_brushBlock_t ) );
		const uintptr_t blockEnd = ( uintptr_t )model->brushBlock->next;
		if( ( uintptr_t )brush < blockStart || ( uintptr_t )brush >= blockEnd )
		{
			Mem_Free( brush );
		}
	}
}

/*
================
idCollisionModelManagerLocal::FreeTree_r
================
*/
void idCollisionModelManagerLocal::FreeTree_r( cm_model_t* model, cm_node_t* headNode, cm_node_t* node )
{
	cm_polygonRef_t* pref;
	cm_polygon_t* p;
	cm_brushRef_t* bref;
	cm_brush_t* b;

	if( node == NULL )
	{
		return;
	}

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
void idCollisionModelManagerLocal::FreeModel( cm_model_t* model )
{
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

	FreeTrmModelStructure();

	Mem_Free( models );

	Clear();

	ShutdownHash();
}

/*
================
idCollisionModelManagerLocal::FreeTrmModelStructure
================
*/
void idCollisionModelManagerLocal::FreeTrmModelStructure()
{
	int i;

	assert( models );
	//puncho start - R1.3: free the reusable scratch model from its reserved slot
	if( !models[CM_MODEL_TRACE] )
	{
		return;
	}

	for( i = 0; i < MAX_TRACEMODEL_POLYS; i++ )
	{
		FreePolygon( models[CM_MODEL_TRACE], trmPolygons[i]->p );
	}
	FreeBrush( models[CM_MODEL_TRACE], trmBrushes[0]->b );

	models[CM_MODEL_TRACE]->node->polygons = NULL;
	models[CM_MODEL_TRACE]->node->brushes = NULL;
	FreeModel( models[CM_MODEL_TRACE] );
	//puncho end
}


/*
===============================================================================

Edge normals

===============================================================================
*/

/*
================
idCollisionModelManagerLocal::CalculateEdgeNormals
================
*/
#define SHARP_EDGE_DOT	-0.7f

void idCollisionModelManagerLocal::CalculateEdgeNormals( cm_model_t* model, cm_node_t* node )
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
			if( p->checkcount == checkCount )
			{
				continue;
			}
			p->checkcount = checkCount;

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
		CalculateEdgeNormals( model, node->children[1] );
		node = node->children[0];
	}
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
cm_model_t* idCollisionModelManagerLocal::AllocModel()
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
	model->numPolygons = model->polygonMemory =
							 model->numBrushes = model->brushMemory =
										 model->numNodes = model->numBrushRefs =
												 model->numPolygonRefs = model->numInternalEdges =
														 model->numSharpEdges = model->numRemovedPolys =
																 model->numMergedPolys = model->usedMemory = 0;

	return model;
}

/*
================
idCollisionModelManagerLocal::AllocNode
================
*/
cm_node_t* idCollisionModelManagerLocal::AllocNode( cm_model_t* model, int blockSize )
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
cm_polygonRef_t* idCollisionModelManagerLocal::AllocPolygonReference( cm_model_t* model, int blockSize )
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
cm_brushRef_t* idCollisionModelManagerLocal::AllocBrushReference( cm_model_t* model, int blockSize )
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
cm_polygon_t* idCollisionModelManagerLocal::AllocPolygon( cm_model_t* model, int numEdges )
{
	cm_polygon_t* poly;
	int size;

	size = CM_PolygonByteSize( numEdges );
	model->numPolygons++;
	model->polygonMemory += size;
	if( model->polygonBlock && model->polygonBlock->bytesRemaining >= size )
	{
		poly = ( cm_polygon_t* ) model->polygonBlock->next;
		model->polygonBlock->next += size;
		model->polygonBlock->bytesRemaining -= size;
	}
	else
	{
		poly = ( cm_polygon_t* ) Mem_ClearedAlloc( size, TAG_COLLISION );
	}
	return poly;
}

/*
================
idCollisionModelManagerLocal::AllocBrush
================
*/
cm_brush_t* idCollisionModelManagerLocal::AllocBrush( cm_model_t* model, int numPlanes )
{
	cm_brush_t* brush;
	int size;

	size = CM_BrushByteSize( numPlanes );
	model->numBrushes++;
	model->brushMemory += size;
	if( model->brushBlock && model->brushBlock->bytesRemaining >= size )
	{
		brush = ( cm_brush_t* ) model->brushBlock->next;
		model->brushBlock->next += size;
		model->brushBlock->bytesRemaining -= size;
	}
	else
	{
		brush = ( cm_brush_t* ) Mem_ClearedAlloc( size, TAG_COLLISION );
	}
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
idCollisionModelManagerLocal::SetupTrmModelStructure
================
*/
void idCollisionModelManagerLocal::SetupTrmModelStructure()
{
	int i;
	cm_node_t* node;
	cm_model_t* model;

	// setup model
	model = AllocModel();

	assert( models );
	models[CM_MODEL_TRACE] = model;	//puncho - R1.3: reserve the last slot for the reusable scratch model
	// create node to hold the collision data
	node = ( cm_node_t* ) AllocNode( model, 1 );
	node->planeType = -1;
	model->node = node;
	// allocate vertex and edge arrays
	model->numVertices = 0;
	model->maxVertices = MAX_TRACEMODEL_VERTS;
	model->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( model->maxVertices * sizeof( cm_vertex_t ), TAG_COLLISION );
	model->numEdges = 0;
	model->maxEdges = MAX_TRACEMODEL_EDGES + 1;
	model->edges = ( cm_edge_t* ) Mem_ClearedAlloc( model->maxEdges * sizeof( cm_edge_t ), TAG_COLLISION );
	// create a material for the trace model polygons
	trmMaterial = declManager->FindMaterial( "_tracemodel", false );
	if( !trmMaterial )
	{
		common->FatalError( "_tracemodel material not found" );
	}

	// allocate polygons
	for( i = 0; i < MAX_TRACEMODEL_POLYS; i++ )
	{
		trmPolygons[i] = AllocPolygonReference( model, MAX_TRACEMODEL_POLYS );
		trmPolygons[i]->p = AllocPolygon( model, MAX_TRACEMODEL_POLYEDGES );
		trmPolygons[i]->p->bounds.Clear();
		trmPolygons[i]->p->plane.Zero();
		trmPolygons[i]->p->checkcount = 0;
		trmPolygons[i]->p->contents = -1;		// all contents
		trmPolygons[i]->p->material = trmMaterial;
		trmPolygons[i]->p->numEdges = 0;
	}
	//puncho start - OQ-B4: polygon i holds the trace model's polygon i, so that is its id
	AllocPolygonIds( model, MAX_TRACEMODEL_POLYS );
	for( i = 0; i < MAX_TRACEMODEL_POLYS; i++ )
	{
		AddPolygonId( model, trmPolygons[i]->p );
	}
	//puncho end
	// allocate brush for position test
	trmBrushes[0] = AllocBrushReference( model, 1 );
	trmBrushes[0]->b = AllocBrush( model, MAX_TRACEMODEL_POLYS );
	trmBrushes[0]->b->primitiveNum = 0;
	trmBrushes[0]->b->bounds.Clear();
	trmBrushes[0]->b->checkcount = 0;
	trmBrushes[0]->b->contents = -1;		// all contents
	trmBrushes[ 0 ]->b->material = trmMaterial;
	trmBrushes[0]->b->numPlanes = 0;
}

/*
================
idCollisionModelManagerLocal::SetupTrmModel

Trace models (item boxes, etc) are converted to collision models on the fly, using the last model slot
as a reusable temporary buffer
================
*/
cmHandle_t idCollisionModelManagerLocal::SetupTrmModel( const idTraceModel& trm, const idMaterial* material )
{
	int i, j;
	cm_vertex_t* vertex;
	cm_edge_t* edge;
	cm_polygon_t* poly;
	cm_model_t* model;
	const traceModelVert_t* trmVert;
	const traceModelEdge_t* trmEdge;
	const traceModelPoly_t* trmPoly;

	assert( models );

	if( material == NULL )
	{
		material = trmMaterial;
	}

	model = models[CM_MODEL_TRACE];	//puncho - R1.3: reuse the scratch model outside the ordinary handle range
	model->node->brushes = NULL;
	model->node->polygons = NULL;
	// if not a valid trace model
	if( trm.type == TRM_INVALID || !trm.numPolys )
	{
		return CM_MODEL_TRACE;	//puncho - R1.3: return the reserved scratch handle even for an empty trace model
	}
	// vertices
	model->numVertices = trm.numVerts;
	vertex = model->vertices;
	trmVert = trm.verts;
	for( i = 0; i < trm.numVerts; i++, vertex++, trmVert++ )
	{
		vertex->p = *trmVert;
		vertex->sideSet = 0;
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
		edge->sideSet = 0;
	}
	// polygons
	model->numPolygons = trm.numPolys;
	trmPoly = trm.polys;
	for( i = 0; i < trm.numPolys; i++, trmPoly++ )
	{
		poly = trmPolygons[i]->p;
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
		trmPolygons[i]->next = model->node->polygons;
		model->node->polygons = trmPolygons[i];
	}
	// if the trace model is convex
	if( trm.isConvex )
	{
		// setup brush for position test
		trmBrushes[0]->b->numPlanes = trm.numPolys;
		for( i = 0; i < trm.numPolys; i++ )
		{
			trmBrushes[0]->b->planes[i] = trmPolygons[i]->p->plane;
		}
		trmBrushes[0]->b->bounds = trm.bounds;
		// link brush at node
		trmBrushes[0]->next = model->node->brushes;
		trmBrushes[ 0 ]->b->material = material;
		model->node->brushes = trmBrushes[0];
	}
	// model bounds
	model->bounds = trm.bounds;
	// convex
	model->isConvex = trm.isConvex;

	return CM_MODEL_TRACE;	//puncho - R1.3: expose the reserved scratch handle to trace callers
}

/*
===============================================================================

Optimisation, removal of polygons contained within brushes or solid

===============================================================================
*/

/*
============
idCollisionModelManagerLocal::R_ChoppedAwayByProcBSP
============
*/
int idCollisionModelManagerLocal::R_ChoppedAwayByProcBSP( int nodeNum, idFixedWinding* w, const idVec3& normal, const idVec3& origin, const float radius )
{
	int res;
	idFixedWinding back;
	cm_procNode_t* node;
	float dist;

	do
	{
		node = procNodes + nodeNum;
		dist = node->plane.Normal() * origin + node->plane[3];
		if( dist > radius )
		{
			res = SIDE_FRONT;
		}
		else if( dist < -radius )
		{
			res = SIDE_BACK;
		}
		else
		{
			res = w->Split( &back, node->plane, CHOP_EPSILON );
		}
		if( res == SIDE_FRONT )
		{
			nodeNum = node->children[0];
		}
		else if( res == SIDE_BACK )
		{
			nodeNum = node->children[1];
		}
		else if( res == SIDE_ON )
		{
			// continue with the side the winding faces
			if( node->plane.Normal() * normal > 0.0f )
			{
				nodeNum = node->children[0];
			}
			else
			{
				nodeNum = node->children[1];
			}
		}
		else
		{
			// if either node is not solid
			if( node->children[0] < 0 || node->children[1] < 0 )
			{
				return false;
			}
			// only recurse if the node is not solid
			if( node->children[1] > 0 )
			{
				if( !R_ChoppedAwayByProcBSP( node->children[1], &back, normal, origin, radius ) )
				{
					return false;
				}
			}
			nodeNum = node->children[0];
		}
	}
	while( nodeNum > 0 );
	if( nodeNum < 0 )
	{
		return false;
	}
	return true;
}

/*
============
idCollisionModelManagerLocal::ChoppedAwayByProcBSP
============
*/
int idCollisionModelManagerLocal::ChoppedAwayByProcBSP( const idFixedWinding& w, const idPlane& plane, int contents )
{
	idFixedWinding neww;
	idBounds bounds;
	float radius;
	idVec3 origin;

	// if the .proc file has no BSP tree
	if( procNodes == NULL )
	{
		return false;
	}
	// don't chop if the polygon is not solid
	if( !( contents & CONTENTS_SOLID ) )
	{
		return false;
	}
	// make a local copy of the winding
	neww = w;
	neww.GetBounds( bounds );
	origin = ( bounds[1] - bounds[0] ) * 0.5f;
	radius = origin.Length() + CHOP_EPSILON;
	origin = bounds[0] + origin;
	//
	return R_ChoppedAwayByProcBSP( 0, &neww, plane.Normal(), origin, radius );
}

/*
=============
idCollisionModelManagerLocal::ChopWindingWithBrush

  returns the least number of winding fragments outside the brush
=============
*/
void idCollisionModelManagerLocal::ChopWindingListWithBrush( cm_windingList_t* list, cm_brush_t* b )
{
	int i, k, res, startPlane, planeNum, bestNumWindings;
	idFixedWinding back, front;
	idPlane plane;
	bool chopped;
	int sidedness[MAX_POINTS_ON_WINDING];
	float dist;

	if( b->numPlanes > MAX_POINTS_ON_WINDING )
	{
		return;
	}

	// get sidedness for the list of windings
	for( i = 0; i < b->numPlanes; i++ )
	{
		plane = -b->planes[i];

		dist = plane.Distance( list->origin );
		if( dist > list->radius )
		{
			sidedness[i] = SIDE_FRONT;
		}
		else if( dist < -list->radius )
		{
			sidedness[i] = SIDE_BACK;
		}
		else
		{
			sidedness[i] = list->bounds.PlaneSide( plane );
			if( sidedness[i] == PLANESIDE_FRONT )
			{
				sidedness[i] = SIDE_FRONT;
			}
			else if( sidedness[i] == PLANESIDE_BACK )
			{
				sidedness[i] = SIDE_BACK;
			}
			else
			{
				sidedness[i] = SIDE_CROSS;
			}
		}
	}

	cm_outList->numWindings = 0;
	for( k = 0; k < list->numWindings; k++ )
	{
		//
		startPlane = 0;
		bestNumWindings = 1 + b->numPlanes;
		chopped = false;
		do
		{
			front = list->w[k];
			cm_tmpList->numWindings = 0;
			for( planeNum = startPlane, i = 0; i < b->numPlanes; i++, planeNum++ )
			{

				if( planeNum >= b->numPlanes )
				{
					planeNum = 0;
				}

				res = sidedness[planeNum];

				if( res == SIDE_CROSS )
				{
					plane = -b->planes[planeNum];
					res = front.Split( &back, plane, CHOP_EPSILON );
				}

				// NOTE:	disabling this can create gaps at places where Z-fighting occurs
				//			Z-fighting should not occur but what if there is a decal brush side
				//			with exactly the same size as another brush side ?
				// only leave windings on a brush if the winding plane and brush side plane face the same direction
				if( res == SIDE_ON && list->primitiveNum >= 0 && ( list->normal * b->planes[planeNum].Normal() ) > 0 )
				{
					// return because all windings in the list will be on this brush side plane
					return;
				}

				if( res == SIDE_BACK )
				{
					if( cm_outList->numWindings >= MAX_WINDING_LIST )
					{
						common->Warning( "idCollisionModelManagerLocal::ChopWindingWithBrush: primitive %d more than %d windings", list->primitiveNum, MAX_WINDING_LIST );
						return;
					}
					// winding and brush didn't intersect, store the original winding
					cm_outList->w[cm_outList->numWindings] = list->w[k];
					cm_outList->numWindings++;
					chopped = false;
					break;
				}

				if( res == SIDE_CROSS )
				{
					if( cm_tmpList->numWindings >= MAX_WINDING_LIST )
					{
						common->Warning( "idCollisionModelManagerLocal::ChopWindingWithBrush: primitive %d more than %d windings", list->primitiveNum, MAX_WINDING_LIST );
						return;
					}
					// store the front winding in the temporary list
					cm_tmpList->w[cm_tmpList->numWindings] = back;
					cm_tmpList->numWindings++;
					chopped = true;
				}

				// if already found a start plane which generates less fragments
				if( cm_tmpList->numWindings >= bestNumWindings )
				{
					break;
				}
			}

			// find the best start plane to get the least number of fragments outside the brush
			if( cm_tmpList->numWindings < bestNumWindings )
			{
				bestNumWindings = cm_tmpList->numWindings;
				// store windings from temporary list in the out list
				for( i = 0; i < cm_tmpList->numWindings; i++ )
				{
					if( cm_outList->numWindings + i >= MAX_WINDING_LIST )
					{
						common->Warning( "idCollisionModelManagerLocal::ChopWindingWithBrush: primitive %d more than %d windings", list->primitiveNum, MAX_WINDING_LIST );
						return;
					}
					cm_outList->w[cm_outList->numWindings + i] = cm_tmpList->w[i];
				}
				// if only one winding left then we can't do any better
				if( bestNumWindings == 1 )
				{
					break;
				}
			}

			// try the next start plane
			startPlane++;

		}
		while( chopped && startPlane < b->numPlanes );
		//
		if( chopped )
		{
			cm_outList->numWindings += bestNumWindings;
		}
	}
	for( k = 0; k < cm_outList->numWindings; k++ )
	{
		list->w[k] = cm_outList->w[k];
	}
	list->numWindings = cm_outList->numWindings;
}

/*
============
idCollisionModelManagerLocal::R_ChopWindingListWithTreeBrushes
============
*/
void idCollisionModelManagerLocal::R_ChopWindingListWithTreeBrushes( cm_windingList_t* list, cm_node_t* node )
{
	int i;
	cm_brushRef_t* bref;
	cm_brush_t* b;

	while( 1 )
	{
		for( bref = node->brushes; bref; bref = bref->next )
		{
			b = bref->b;
			// if we checked this brush already
			if( b->checkcount == checkCount )
			{
				continue;
			}
			b->checkcount = checkCount;
			// if the windings in the list originate from this brush
			if( b->primitiveNum == list->primitiveNum )
			{
				continue;
			}
			// if brush has a different contents
			if( b->contents != list->contents )
			{
				continue;
			}
			// brush bounds and winding list bounds should overlap
			for( i = 0; i < 3; i++ )
			{
				if( list->bounds[0][i] > b->bounds[1][i] )
				{
					break;
				}
				if( list->bounds[1][i] < b->bounds[0][i] )
				{
					break;
				}
			}
			if( i < 3 )
			{
				continue;
			}
			// chop windings in the list with brush
			ChopWindingListWithBrush( list, b );
			// if all windings are chopped away we're done
			if( !list->numWindings )
			{
				return;
			}
		}
		// if leaf node
		if( node->planeType == -1 )
		{
			break;
		}
		if( list->bounds[0][node->planeType] > node->planeDist )
		{
			node = node->children[0];
		}
		else if( list->bounds[1][node->planeType] < node->planeDist )
		{
			node = node->children[1];
		}
		else
		{
			R_ChopWindingListWithTreeBrushes( list, node->children[1] );
			if( !list->numWindings )
			{
				return;
			}
			node = node->children[0];
		}
	}
}

/*
============
idCollisionModelManagerLocal::WindingOutsideBrushes

  Returns one winding which is not fully contained in brushes.
  We always favor less polygons over a stitched world.
  If the winding is partly contained and the contained pieces can be chopped off
  without creating multiple winding fragments then the chopped winding is returned.
============
*/
idFixedWinding* idCollisionModelManagerLocal::WindingOutsideBrushes( idFixedWinding* w, const idPlane& plane, int contents, int primitiveNum, cm_node_t* headNode )
{
	int i, windingLeft;

	cm_windingList->bounds.Clear();
	for( i = 0; i < w->GetNumPoints(); i++ )
	{
		cm_windingList->bounds.AddPoint( ( *w )[i].ToVec3() );
	}

	cm_windingList->origin = ( cm_windingList->bounds[1] - cm_windingList->bounds[0] ) * 0.5;
	cm_windingList->radius = cm_windingList->origin.Length() + CHOP_EPSILON;
	cm_windingList->origin = cm_windingList->bounds[0] + cm_windingList->origin;
	cm_windingList->bounds[0] -= idVec3( CHOP_EPSILON, CHOP_EPSILON, CHOP_EPSILON );
	cm_windingList->bounds[1] += idVec3( CHOP_EPSILON, CHOP_EPSILON, CHOP_EPSILON );

	cm_windingList->w[0] = *w;
	cm_windingList->numWindings = 1;
	cm_windingList->normal = plane.Normal();
	cm_windingList->contents = contents;
	cm_windingList->primitiveNum = primitiveNum;
	//
	NextCheckCount();
	R_ChopWindingListWithTreeBrushes( cm_windingList, headNode );
	//
	if( !cm_windingList->numWindings )
	{
		return NULL;
	}
	if( cm_windingList->numWindings == 1 )
	{
		return &cm_windingList->w[0];
	}
	// if not the world model
	if( numModels != 0 )
	{
		return w;
	}
	// check if winding fragments would be chopped away by the proc BSP tree
	windingLeft = -1;
	for( i = 0; i < cm_windingList->numWindings; i++ )
	{
		if( !ChoppedAwayByProcBSP( cm_windingList->w[i], plane, contents ) )
		{
			if( windingLeft >= 0 )
			{
				return w;
			}
			windingLeft = i;
		}
	}
	if( windingLeft >= 0 )
	{
		return &cm_windingList->w[windingLeft];
	}
	return NULL;
}

/*
===============================================================================

Merging polygons

===============================================================================
*/

/*
=============
idCollisionModelManagerLocal::ReplacePolygons

  does not allow for a node to have multiple references to the same polygon
=============
*/
void idCollisionModelManagerLocal::ReplacePolygons( cm_model_t* model, cm_node_t* node, cm_polygon_t* p1, cm_polygon_t* p2, cm_polygon_t* newp )
{
	cm_polygonRef_t* pref, *lastpref, *nextpref;
	cm_polygon_t* p;
	bool linked;

	while( 1 )
	{
		linked = false;
		lastpref = NULL;
		for( pref = node->polygons; pref; pref = nextpref )
		{
			nextpref = pref->next;
			//
			p = pref->p;
			// if this polygon reference should change
			if( p == p1 || p == p2 )
			{
				// if the new polygon is already linked at this node
				if( linked )
				{
					if( lastpref )
					{
						lastpref->next = nextpref;
					}
					else
					{
						node->polygons = nextpref;
					}
					FreePolygonReference( pref );
					model->numPolygonRefs--;
				}
				else
				{
					pref->p = newp;
					linked = true;
					lastpref = pref;
				}
			}
			else
			{
				lastpref = pref;
			}
		}
		// if leaf node
		if( node->planeType == -1 )
		{
			break;
		}
		if( p1->bounds[0][node->planeType] > node->planeDist && p2->bounds[0][node->planeType] > node->planeDist )
		{
			node = node->children[0];
		}
		else if( p1->bounds[1][node->planeType] < node->planeDist && p2->bounds[1][node->planeType] < node->planeDist )
		{
			node = node->children[1];
		}
		else
		{
			ReplacePolygons( model, node->children[1], p1, p2, newp );
			node = node->children[0];
		}
	}
}

/*
=============
idCollisionModelManagerLocal::TryMergePolygons
=============
*/
#define	CONTINUOUS_EPSILON	0.005f
#define NORMAL_EPSILON		0.01f
#define CM_MERGE_PLANE_EPSILON	0.05f	//puncho - Phase 2C P2 (F1d): a merged polygon's vertices lie this close to the other polygon's plane
extern idCVar cm_brushLocalWindings;	//puncho - Phase 2C P2 (F1d)

cm_polygon_t* idCollisionModelManagerLocal::TryMergePolygons( cm_model_t* model, cm_polygon_t* p1, cm_polygon_t* p2 )
{
	int i, j, nexti, prevj;
	int p1BeforeShare, p1AfterShare, p2BeforeShare, p2AfterShare;
	int newEdges[2 * CM_MAX_POLYGON_EDGES + 2], newNumEdges;
	int edgeNum, edgeNum1, edgeNum2, newEdgeNum1, newEdgeNum2;
	cm_edge_t* edge;
	cm_polygon_t* newp;
	idVec3 delta, normal;
	float dot;
	bool keep1, keep2;

	if( p1->material != p2->material )
	{
		return NULL;
	}
	if( idMath::Fabs( p1->plane.Dist() - p2->plane.Dist() ) > NORMAL_EPSILON )
	{
		return NULL;
	}
	for( i = 0; i < 3; i++ )
	{
		if( idMath::Fabs( p1->plane.Normal()[i] - p2->plane.Normal()[i] ) > NORMAL_EPSILON )
		{
			return NULL;
		}
		if( p1->bounds[0][i] > p2->bounds[1][i] )
		{
			return NULL;
		}
		if( p1->bounds[1][i] < p2->bounds[0][i] )
		{
			return NULL;
		}
	}
	//puncho start - Phase 2C P2 (F1d), Opus A review: the plane test above compares components to 0.01, which far from the origin passes planes that are
	// units apart at the polygons; with F1b's welded corners such neighbours share an edge and merge, and the merged
	// polygon (p1's plane) leaves the other face's area up to a unit off the drawn surface. Every vertex of each
	// polygon must also lie on the other's plane.
	if( cm_brushLocalWindings.GetBool() )
	{
		for( int k = 0; k < 2; k++ )
		{
			const cm_polygon_t* a = k ? p2 : p1;
			const cm_polygon_t* b = k ? p1 : p2;
			for( i = 0; i < a->numEdges; i++ )
			{
				const cm_edge_t* e = model->edges + abs( a->edges[i] );
				if( idMath::Fabs( b->plane.Distance( model->vertices[e->vertexNum[0]].p ) ) > CM_MERGE_PLANE_EPSILON
						|| idMath::Fabs( b->plane.Distance( model->vertices[e->vertexNum[1]].p ) ) > CM_MERGE_PLANE_EPSILON )
				{
					return NULL;
				}
			}
		}
	}
	//puncho end
	// this allows for merging polygons with multiple shared edges
	// polygons with multiple shared edges probably never occur tho ;)
	p1BeforeShare = p1AfterShare = p2BeforeShare = p2AfterShare = -1;
	for( i = 0; i < p1->numEdges; i++ )
	{
		nexti = ( i + 1 ) % p1->numEdges;
		for( j = 0; j < p2->numEdges; j++ )
		{
			prevj = ( j + p2->numEdges - 1 ) % p2->numEdges;
			//
			if( abs( p1->edges[i] ) != abs( p2->edges[j] ) )
			{
				// if the next edge of p1 and the previous edge of p2 are the same
				if( abs( p1->edges[nexti] ) == abs( p2->edges[prevj] ) )
				{
					// if both polygons don't use the edge in the same direction
					if( p1->edges[nexti] != p2->edges[prevj] )
					{
						p1BeforeShare = i;
						p2AfterShare = j;
					}
					break;
				}
			}
			// if both polygons don't use the edge in the same direction
			else if( p1->edges[i] != p2->edges[j] )
			{
				// if the next edge of p1 and the previous edge of p2 are not the same
				if( abs( p1->edges[nexti] ) != abs( p2->edges[prevj] ) )
				{
					p1AfterShare = nexti;
					p2BeforeShare = prevj;
					break;
				}
			}
		}
	}
	if( p1BeforeShare < 0 || p1AfterShare < 0 || p2BeforeShare < 0 || p2AfterShare < 0 )
	{
		return NULL;
	}

	// check if the new polygon would still be convex
	edgeNum = p1->edges[p1BeforeShare];
	edge = model->edges + abs( edgeNum );
	delta = model->vertices[edge->vertexNum[INT32_SIGNBITNOTSET( edgeNum )]].p -
			model->vertices[edge->vertexNum[INT32_SIGNBITSET( edgeNum )]].p;
	normal = p1->plane.Normal().Cross( delta );
	normal.Normalize();

	edgeNum = p2->edges[p2AfterShare];
	edge = model->edges + abs( edgeNum );
	delta = model->vertices[edge->vertexNum[INT32_SIGNBITNOTSET( edgeNum )]].p -
			model->vertices[edge->vertexNum[INT32_SIGNBITSET( edgeNum )]].p;

	dot = delta * normal;
	if( dot < -CONTINUOUS_EPSILON )
	{
		return NULL;    // not a convex polygon
	}
	keep1 = ( bool )( dot > CONTINUOUS_EPSILON );

	edgeNum = p2->edges[p2BeforeShare];
	edge = model->edges + abs( edgeNum );
	delta = model->vertices[edge->vertexNum[INT32_SIGNBITNOTSET( edgeNum )]].p -
			model->vertices[edge->vertexNum[INT32_SIGNBITSET( edgeNum )]].p;
	normal = p1->plane.Normal().Cross( delta );
	normal.Normalize();

	edgeNum = p1->edges[p1AfterShare];
	edge = model->edges + abs( edgeNum );
	delta = model->vertices[edge->vertexNum[INT32_SIGNBITNOTSET( edgeNum )]].p -
			model->vertices[edge->vertexNum[INT32_SIGNBITSET( edgeNum )]].p;

	dot = delta * normal;
	if( dot < -CONTINUOUS_EPSILON )
	{
		return NULL;    // not a convex polygon
	}
	keep2 = ( bool )( dot > CONTINUOUS_EPSILON );

	newEdgeNum1 = newEdgeNum2 = 0;
	// get new edges if we need to replace colinear ones
	if( !keep1 )
	{
		edgeNum1 = p1->edges[p1BeforeShare];
		edgeNum2 = p2->edges[p2AfterShare];
		GetEdge( model, model->vertices[model->edges[abs( edgeNum1 )].vertexNum[INT32_SIGNBITSET( edgeNum1 )]].p,
				 model->vertices[model->edges[abs( edgeNum2 )].vertexNum[INT32_SIGNBITNOTSET( edgeNum2 )]].p,
				 &newEdgeNum1, -1 );
		if( newEdgeNum1 == 0 )
		{
			keep1 = true;
		}
	}
	if( !keep2 )
	{
		edgeNum1 = p2->edges[p2BeforeShare];
		edgeNum2 = p1->edges[p1AfterShare];
		GetEdge( model, model->vertices[model->edges[abs( edgeNum1 )].vertexNum[INT32_SIGNBITSET( edgeNum1 )]].p,
				 model->vertices[model->edges[abs( edgeNum2 )].vertexNum[INT32_SIGNBITNOTSET( edgeNum2 )]].p,
				 &newEdgeNum2, -1 );
		if( newEdgeNum2 == 0 )
		{
			keep2 = true;
		}
	}
	// set edges for new polygon
	newNumEdges = 0;
	if( !keep2 )
	{
		newEdges[newNumEdges++] = newEdgeNum2;
	}
	if( p1AfterShare < p1BeforeShare )
	{
		for( i = p1AfterShare + ( !keep2 ); i <= p1BeforeShare - ( !keep1 ); i++ )
		{
			newEdges[newNumEdges++] = p1->edges[i];
		}
	}
	else
	{
		for( i = p1AfterShare + ( !keep2 ); i < p1->numEdges; i++ )
		{
			newEdges[newNumEdges++] = p1->edges[i];
		}
		for( i = 0; i <= p1BeforeShare - ( !keep1 ); i++ )
		{
			newEdges[newNumEdges++] = p1->edges[i];
		}
	}
	if( !keep1 )
	{
		newEdges[newNumEdges++] = newEdgeNum1;
	}
	if( p2AfterShare < p2BeforeShare )
	{
		for( i = p2AfterShare + ( !keep1 ); i <= p2BeforeShare - ( !keep2 ); i++ )
		{
			newEdges[newNumEdges++] = p2->edges[i];
		}
	}
	else
	{
		for( i = p2AfterShare + ( !keep1 ); i < p2->numEdges; i++ )
		{
			newEdges[newNumEdges++] = p2->edges[i];
		}
		for( i = 0; i <= p2BeforeShare - ( !keep2 ); i++ )
		{
			newEdges[newNumEdges++] = p2->edges[i];
		}
	}

	// two zero-area triangles merge into a line there and back, which is no polygon
	if( newNumEdges < 3 || newNumEdges > CM_MAX_POLYGON_EDGES )
	{
		// GetEdge already counted the proposed collinear replacements as users.
		if( !keep1 )
		{
			model->edges[abs( newEdgeNum1 )].numUsers--;
		}
		if( !keep2 )
		{
			model->edges[abs( newEdgeNum2 )].numUsers--;
		}
		numMergesRefused++;
		return NULL;
	}

	newp = AllocPolygon( model, newNumEdges );
	memcpy( newp, p1, sizeof( cm_polygon_t ) );
	memcpy( newp->edges, newEdges, newNumEdges * sizeof( int ) );
	newp->numEdges = newNumEdges;
	newp->checkcount = 0;
	// increase usage count for the edges of this polygon
	for( i = 0; i < newp->numEdges; i++ )
	{
		if( !keep1 && newp->edges[i] == newEdgeNum1 )
		{
			continue;
		}
		if( !keep2 && newp->edges[i] == newEdgeNum2 )
		{
			continue;
		}
		model->edges[abs( newp->edges[i] )].numUsers++;
	}
	// create new bounds from the merged polygons
	newp->bounds = p1->bounds + p2->bounds;

	return newp;
}

/*
=============
idCollisionModelManagerLocal::MergePolygonWithTreePolygons
=============
*/
bool idCollisionModelManagerLocal::MergePolygonWithTreePolygons( cm_model_t* model, cm_node_t* node, cm_polygon_t* polygon )
{
	int i;
	cm_polygonRef_t* pref;
	cm_polygon_t* p, *newp;

	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			p = pref->p;
			//
			if( p == polygon )
			{
				continue;
			}
			//
			newp = TryMergePolygons( model, polygon, p );
			// if polygons were merged
			if( newp )
			{
				model->numMergedPolys++;
				// replace links to the merged polygons with links to the new polygon
				ReplacePolygons( model, model->node, polygon, p, newp );
				// decrease usage count for edges of both merged polygons
				for( i = 0; i < polygon->numEdges; i++ )
				{
					model->edges[abs( polygon->edges[i] )].numUsers--;
				}
				for( i = 0; i < p->numEdges; i++ )
				{
					model->edges[abs( p->edges[i] )].numUsers--;
				}
				// free merged polygons
				FreePolygon( model, polygon );
				FreePolygon( model, p );

				return true;
			}
		}
		// if leaf node
		if( node->planeType == -1 )
		{
			break;
		}
		if( polygon->bounds[0][node->planeType] > node->planeDist )
		{
			node = node->children[0];
		}
		else if( polygon->bounds[1][node->planeType] < node->planeDist )
		{
			node = node->children[1];
		}
		else
		{
			if( MergePolygonWithTreePolygons( model, node->children[1], polygon ) )
			{
				return true;
			}
			node = node->children[0];
		}
	}
	return false;
}

/*
=============
idCollisionModelManagerLocal::MergeTreePolygons

  try to merge any two polygons with the same surface flags and the same contents
=============
*/
void idCollisionModelManagerLocal::MergeTreePolygons( cm_model_t* model, cm_node_t* node )
{
	cm_polygonRef_t* pref;
	cm_polygon_t* p;
	bool merge;

	while( 1 )
	{
		do
		{
			merge = false;
			for( pref = node->polygons; pref; pref = pref->next )
			{
				p = pref->p;
				// if we checked this polygon already
				if( p->checkcount == checkCount )
				{
					continue;
				}
				p->checkcount = checkCount;
				// try to merge this polygon with other polygons in the tree
				if( MergePolygonWithTreePolygons( model, model->node, p ) )
				{
					merge = true;
					break;
				}
			}
		}
		while( merge );
		// if leaf node
		if( node->planeType == -1 )
		{
			break;
		}
		MergeTreePolygons( model, node->children[1] );
		node = node->children[0];
	}
}

/*
===============================================================================

Find internal edges

===============================================================================
*/

/*

	if (two polygons have the same contents)
		if (the normals of the two polygon planes face towards each other)
			if (an edge is shared between the polygons)
				if (the edge is not shared in the same direction)
					then this is an internal edge
			else
				if (this edge is on the plane of the other polygon)
					if (this edge if fully inside the winding of the other polygon)
						then this edge is an internal edge

*/

/*
=============
idCollisionModelManagerLocal::PointInsidePolygon
=============
*/
bool idCollisionModelManagerLocal::PointInsidePolygon( cm_model_t* model, cm_polygon_t* p, idVec3& v )
{
	int i, edgeNum;
	idVec3* v1, *v2, dir1, dir2, vec;
	cm_edge_t* edge;

	for( i = 0; i < p->numEdges; i++ )
	{
		edgeNum = p->edges[i];
		edge = model->edges + abs( edgeNum );
		//
		v1 = &model->vertices[edge->vertexNum[INT32_SIGNBITSET( edgeNum )]].p;
		v2 = &model->vertices[edge->vertexNum[INT32_SIGNBITNOTSET( edgeNum )]].p;
		dir1 = ( *v2 ) - ( *v1 );
		vec = v - ( *v1 );
		dir2 = dir1.Cross( p->plane.Normal() );
		if( vec * dir2 > VERTEX_EPSILON )
		{
			return false;
		}
	}
	return true;
}

/*
=============
idCollisionModelManagerLocal::FindInternalEdgesOnPolygon
=============
*/
void idCollisionModelManagerLocal::FindInternalEdgesOnPolygon( cm_model_t* model, cm_polygon_t* p1, cm_polygon_t* p2 )
{
	int i, j, k, edgeNum;
	cm_edge_t* edge;
	idVec3* v1, *v2, dir1, dir2;
	float d;

	// bounds of polygons should overlap or touch
	for( i = 0; i < 3; i++ )
	{
		if( p1->bounds[0][i] > p2->bounds[1][i] )
		{
			return;
		}
		if( p1->bounds[1][i] < p2->bounds[0][i] )
		{
			return;
		}
	}
	//
	// FIXME: doubled geometry causes problems
	//
	for( i = 0; i < p1->numEdges; i++ )
	{
		edgeNum = p1->edges[i];
		edge = model->edges + abs( edgeNum );
		// if already an internal edge
		if( edge->internal )
		{
			continue;
		}
		//
		v1 = &model->vertices[edge->vertexNum[INT32_SIGNBITSET( edgeNum )]].p;
		v2 = &model->vertices[edge->vertexNum[INT32_SIGNBITNOTSET( edgeNum )]].p;
		// if either of the two vertices is outside the bounds of the other polygon
		for( k = 0; k < 3; k++ )
		{
			d = p2->bounds[1][k] + VERTEX_EPSILON;
			if( ( *v1 )[k] > d || ( *v2 )[k] > d )
			{
				break;
			}
			d = p2->bounds[0][k] - VERTEX_EPSILON;
			if( ( *v1 )[k] < d || ( *v2 )[k] < d )
			{
				break;
			}
		}
		if( k < 3 )
		{
			continue;
		}
		//
		k = abs( edgeNum );
		for( j = 0; j < p2->numEdges; j++ )
		{
			if( k == abs( p2->edges[j] ) )
			{
				break;
			}
		}
		// if the edge is shared between the two polygons
		if( j < p2->numEdges )
		{
			// if the edge is used by more than 2 polygons
			if( edge->numUsers > 2 )
			{
				// could still be internal but we'd have to test all polygons using the edge
				continue;
			}
			// if the edge goes in the same direction for both polygons
			if( edgeNum == p2->edges[j] )
			{
				// the polygons can lay ontop of each other or one can obscure the other
				continue;
			}
		}
		// the edge was not shared
		else
		{
			// both vertices should be on the plane of the other polygon
			d = p2->plane.Distance( *v1 );
			if( idMath::Fabs( d ) > VERTEX_EPSILON )
			{
				continue;
			}
			d = p2->plane.Distance( *v2 );
			if( idMath::Fabs( d ) > VERTEX_EPSILON )
			{
				continue;
			}
		}
		// the two polygon plane normals should face towards each other
		dir1 = ( *v2 ) - ( *v1 );
		dir2 = p1->plane.Normal().Cross( dir1 );
		if( p2->plane.Normal() * dir2 < 0 )
		{
			//continue;
			break;
		}
		// if the edge was not shared
		if( j >= p2->numEdges )
		{
			// both vertices of the edge should be inside the winding of the other polygon
			if( !PointInsidePolygon( model, p2, *v1 ) )
			{
				continue;
			}
			if( !PointInsidePolygon( model, p2, *v2 ) )
			{
				continue;
			}
		}
		// we got another internal edge
		edge->internal = true;
		model->numInternalEdges++;
	}
}

// F1-01/F1-02: shared predicate for back-side collision polygon generation and internal-edge exemption
static ID_INLINE bool CM_HasBackSide( const idMaterial* m, bool allowAcousticThin = true )
{
	return m->GetCullType() == CT_TWO_SIDED || m->ShouldCreateBackSides() || ( allowAcousticThin && ( m->GetSurfaceFlags() & SURF_ACOUSTIC_THIN ) != 0 );
}

/*
=============
idCollisionModelManagerLocal::FindInternalPolygonEdges
=============
*/
void idCollisionModelManagerLocal::FindInternalPolygonEdges( cm_model_t* model, cm_node_t* node, cm_polygon_t* polygon )
{
	cm_polygonRef_t* pref;
	cm_polygon_t* p;

	if( CM_HasBackSide( polygon->material ) )
	{
		return;
	}

	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			p = pref->p;
			//
			// FIXME: use some sort of additional checkcount because currently
			//			polygons can be checked multiple times
			//
			// if the polygons don't have the same contents
			if( p->contents != polygon->contents )
			{
				continue;
			}
			if( p == polygon )
			{
				continue;
			}
			FindInternalEdgesOnPolygon( model, polygon, p );
		}
		// if leaf node
		if( node->planeType == -1 )
		{
			break;
		}
		if( polygon->bounds[0][node->planeType] > node->planeDist )
		{
			node = node->children[0];
		}
		else if( polygon->bounds[1][node->planeType] < node->planeDist )
		{
			node = node->children[1];
		}
		else
		{
			FindInternalPolygonEdges( model, node->children[1], polygon );
			node = node->children[0];
		}
	}
}

/*
=============
idCollisionModelManagerLocal::FindContainedEdges
=============
*/
void idCollisionModelManagerLocal::FindContainedEdges( cm_model_t* model, cm_polygon_t* p )
{
	int i, edgeNum;
	cm_edge_t* edge;
	idFixedWinding w;

	for( i = 0; i < p->numEdges; i++ )
	{
		edgeNum = p->edges[i];
		edge = model->edges + abs( edgeNum );
		if( edge->internal )
		{
			continue;
		}
		w.Clear();
		w += model->vertices[edge->vertexNum[INT32_SIGNBITSET( edgeNum )]].p;
		w += model->vertices[edge->vertexNum[INT32_SIGNBITNOTSET( edgeNum )]].p;
		if( ChoppedAwayByProcBSP( w, p->plane, p->contents ) )
		{
			edge->internal = true;
		}
	}
}

/*
=============
idCollisionModelManagerLocal::FindInternalEdges
=============
*/
void idCollisionModelManagerLocal::FindInternalEdges( cm_model_t* model, cm_node_t* node )
{
	cm_polygonRef_t* pref;
	cm_polygon_t* p;

	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			p = pref->p;
			// if we checked this polygon already
			if( p->checkcount == checkCount )
			{
				continue;
			}
			p->checkcount = checkCount;

			FindInternalPolygonEdges( model, model->node, p );

			//FindContainedEdges( model, p );
		}
		// if leaf node
		if( node->planeType == -1 )
		{
			break;
		}
		FindInternalEdges( model, node->children[1] );
		node = node->children[0];
	}
}

/*
===============================================================================

Spatial subdivision

===============================================================================
*/

/*
================
CM_FindSplitter
================
*/
static int CM_FindSplitter( const cm_node_t* node, const idBounds& bounds, int* planeType, float* planeDist )
{
	int i, j, type, axis[3], polyCount;
	float dist, t, bestt, size[3];
	cm_brushRef_t* bref;
	cm_polygonRef_t* pref;
	const cm_node_t* n;
	bool forceSplit = false;

	for( i = 0; i < 3; i++ )
	{
		size[i] = bounds[1][i] - bounds[0][i];
		axis[i] = i;
	}
	// sort on largest axis
	for( i = 0; i < 2; i++ )
	{
		if( size[i] < size[i + 1] )
		{
			t = size[i];
			size[i] = size[i + 1];
			size[i + 1] = t;
			j = axis[i];
			axis[i] = axis[i + 1];
			axis[i + 1] = j;
			i = -1;
		}
	}
	// if the node is too small for further splits
	if( size[0] < MIN_NODE_SIZE )
	{
		polyCount = 0;
		for( pref = node->polygons; pref; pref = pref->next )
		{
			polyCount++;
		}
		if( polyCount > MAX_NODE_POLYGONS )
		{
			forceSplit = true;
		}
	}
	// find an axial aligned splitter
	for( i = 0; i < 3; i++ )
	{
		// start with the largest axis first
		type = axis[i];
		bestt = size[i];
		// if the node is small anough in this axis direction
		if( !forceSplit && bestt < MIN_NODE_SIZE )
		{
			break;
		}
		// find an axial splitter from the brush bounding boxes
		// also try brushes from parent nodes
		for( n = node; n; n = n->parent )
		{
			for( bref = n->brushes; bref; bref = bref->next )
			{
				for( j = 0; j < 2; j++ )
				{
					dist = bref->b->bounds[j][type];
					// if the splitter is already used or outside node bounds
					if( dist >= bounds[1][type] || dist <= bounds[0][type] )
					{
						continue;
					}
					// find the most centered splitter
					t = abs( ( bounds[1][type] - dist ) - ( dist - bounds[0][type] ) );
					if( t < bestt )
					{
						bestt = t;
						*planeType = type;
						*planeDist = dist;
					}
				}
			}
		}
		// find an axial splitter from the polygon bounding boxes
		// also try brushes from parent nodes
		for( n = node; n; n = n->parent )
		{
			for( pref = n->polygons; pref; pref = pref->next )
			{
				for( j = 0; j < 2; j++ )
				{
					dist = pref->p->bounds[j][type];
					// if the splitter is already used or outside node bounds
					if( dist >= bounds[1][type] || dist <= bounds[0][type] )
					{
						continue;
					}
					// find the most centered splitter
					t = abs( ( bounds[1][type] - dist ) - ( dist - bounds[0][type] ) );
					if( t < bestt )
					{
						bestt = t;
						*planeType = type;
						*planeDist = dist;
					}
				}
			}
		}
		// if we found a splitter on the largest axis
		if( bestt < size[i] )
		{
			// if forced split due to lots of polygons
			if( forceSplit )
			{
				return true;
			}
			// don't create splitters real close to the bounds
			if( bounds[1][type] - *planeDist > ( MIN_NODE_SIZE * 0.5f ) &&
					*planeDist - bounds[0][type] > ( MIN_NODE_SIZE * 0.5f ) )
			{
				return true;
			}
		}
	}
	return false;
}

/*
================
CM_R_InsideAllChildren
================
*/
static int CM_R_InsideAllChildren( cm_node_t* node, const idBounds& bounds )
{
	assert( node != NULL );
	if( node->planeType != -1 )
	{
		if( bounds[0][node->planeType] >= node->planeDist )
		{
			return false;
		}
		if( bounds[1][node->planeType] <= node->planeDist )
		{
			return false;
		}
		if( !CM_R_InsideAllChildren( node->children[0], bounds ) )
		{
			return false;
		}
		if( !CM_R_InsideAllChildren( node->children[1], bounds ) )
		{
			return false;
		}
	}
	return true;
}

/*
================
idCollisionModelManagerLocal::R_FilterPolygonIntoTree
================
*/
void idCollisionModelManagerLocal::R_FilterPolygonIntoTree( cm_model_t* model, cm_node_t* node, cm_polygonRef_t* pref, cm_polygon_t* p )
{
	assert( node != NULL );
	while( node->planeType != -1 )
	{
		if( CM_R_InsideAllChildren( node, p->bounds ) )
		{
			break;
		}
		if( p->bounds[0][node->planeType] >= node->planeDist )
		{
			node = node->children[0];
		}
		else if( p->bounds[1][node->planeType] <= node->planeDist )
		{
			node = node->children[1];
		}
		else
		{
			R_FilterPolygonIntoTree( model, node->children[1], NULL, p );
			node = node->children[0];
		}
	}
	if( pref )
	{
		pref->next = node->polygons;
		node->polygons = pref;
	}
	else
	{
		AddPolygonToNode( model, node, p );
	}
}

/*
================
idCollisionModelManagerLocal::R_FilterBrushIntoTree
================
*/
void idCollisionModelManagerLocal::R_FilterBrushIntoTree( cm_model_t* model, cm_node_t* node, cm_brushRef_t* pref, cm_brush_t* b )
{
	assert( node != NULL );
	while( node->planeType != -1 )
	{
		if( CM_R_InsideAllChildren( node, b->bounds ) )
		{
			break;
		}
		if( b->bounds[0][node->planeType] >= node->planeDist )
		{
			node = node->children[0];
		}
		else if( b->bounds[1][node->planeType] <= node->planeDist )
		{
			node = node->children[1];
		}
		else
		{
			R_FilterBrushIntoTree( model, node->children[1], NULL, b );
			node = node->children[0];
		}
	}
	if( pref )
	{
		pref->next = node->brushes;
		node->brushes = pref;
	}
	else
	{
		AddBrushToNode( model, node, b );
	}
}

/*
================
idCollisionModelManagerLocal::R_CreateAxialBSPTree

  a brush or polygon is linked in the node closest to the root where
  the brush or polygon is inside all children
================
*/
cm_node_t* idCollisionModelManagerLocal::R_CreateAxialBSPTree( cm_model_t* model, cm_node_t* node, const idBounds& bounds )
{
	int planeType;
	float planeDist;
	cm_polygonRef_t* pref, *nextpref, *prevpref;
	cm_brushRef_t* bref, *nextbref, *prevbref;
	cm_node_t* frontNode, *backNode, *n;
	idBounds frontBounds, backBounds;

	if( !CM_FindSplitter( node, bounds, &planeType, &planeDist ) )
	{
		node->planeType = -1;
		return node;
	}
	// create two child nodes
	frontNode = AllocNode( model, NODE_BLOCK_SIZE_LARGE );
	memset( frontNode, 0, sizeof( cm_node_t ) );
	frontNode->parent = node;
	frontNode->planeType = -1;
	//
	backNode = AllocNode( model, NODE_BLOCK_SIZE_LARGE );
	memset( backNode, 0, sizeof( cm_node_t ) );
	backNode->parent = node;
	backNode->planeType = -1;
	//
	model->numNodes += 2;
	// set front node bounds
	frontBounds = bounds;
	frontBounds[0][planeType] = planeDist;
	// set back node bounds
	backBounds = bounds;
	backBounds[1][planeType] = planeDist;
	//
	node->planeType = planeType;
	node->planeDist = planeDist;
	node->children[0] = frontNode;
	node->children[1] = backNode;
	// filter polygons and brushes down the tree if necesary
	for( n = node; n; n = n->parent )
	{
		prevpref = NULL;
		for( pref = n->polygons; pref; pref = nextpref )
		{
			nextpref = pref->next;
			// if polygon is not inside all children
			if( !CM_R_InsideAllChildren( n, pref->p->bounds ) )
			{
				// filter polygon down the tree
				R_FilterPolygonIntoTree( model, n, pref, pref->p );
				if( prevpref )
				{
					prevpref->next = nextpref;
				}
				else
				{
					n->polygons = nextpref;
				}
			}
			else
			{
				prevpref = pref;
			}
		}
		prevbref = NULL;
		for( bref = n->brushes; bref; bref = nextbref )
		{
			nextbref = bref->next;
			// if brush is not inside all children
			if( !CM_R_InsideAllChildren( n, bref->b->bounds ) )
			{
				// filter brush down the tree
				R_FilterBrushIntoTree( model, n, bref, bref->b );
				if( prevbref )
				{
					prevbref->next = nextbref;
				}
				else
				{
					n->brushes = nextbref;
				}
			}
			else
			{
				prevbref = bref;
			}
		}
	}
	R_CreateAxialBSPTree( model, frontNode, frontBounds );
	R_CreateAxialBSPTree( model, backNode, backBounds );
	return node;
}

/*
int cm_numSavedPolygonLinks;
int cm_numSavedBrushLinks;

int CM_R_CountChildren( cm_node_t *node ) {
	if ( node->planeType == -1 ) {
		return 0;
	}
	return 2 + CM_R_CountChildren(node->children[0]) + CM_R_CountChildren(node->children[1]);
}

void CM_R_TestOptimisation( cm_node_t *node ) {
	int polyCount, brushCount, numChildren;
	cm_polygonRef_t *pref;
	cm_brushRef_t *bref;

	if ( node->planeType == -1 ) {
		return;
	}
	polyCount = 0;
	for ( pref = node->polygons; pref; pref = pref->next) {
		polyCount++;
	}
	brushCount = 0;
	for ( bref = node->brushes; bref; bref = bref->next) {
		brushCount++;
	}
	if ( polyCount || brushCount ) {
		numChildren = CM_R_CountChildren( node );
		cm_numSavedPolygonLinks += (numChildren - 1) * polyCount;
		cm_numSavedBrushLinks += (numChildren - 1) * brushCount;
	}
	CM_R_TestOptimisation( node->children[0] );
	CM_R_TestOptimisation( node->children[1] );
}
*/

/*
================
idCollisionModelManagerLocal::CreateAxialBSPTree
================
*/
cm_node_t* idCollisionModelManagerLocal::CreateAxialBSPTree( cm_model_t* model, cm_node_t* node )
{
	cm_polygonRef_t* pref;
	cm_brushRef_t* bref;
	idBounds bounds;

	// get head node bounds
	bounds.Clear();
	for( pref = node->polygons; pref; pref = pref->next )
	{
		bounds += pref->p->bounds;
	}
	for( bref = node->brushes; bref; bref = bref->next )
	{
		bounds += bref->b->bounds;
	}

	// create axial BSP tree from head node
	node = R_CreateAxialBSPTree( model, node, bounds );

	return node;
}

/*
================
idCollisionModelManagerLocal::R_SplitAxialBSPLeaves

  splits the leaves of a tree that took more polygons or brushes since it was created. CreateAxialBSPTree on its root would
  put two new children in the place of the old ones, and lose all that is linked below them
================
*/
void idCollisionModelManagerLocal::R_SplitAxialBSPLeaves( cm_model_t* model, cm_node_t* node, const idBounds& bounds )
{
	if( node->planeType == -1 )
	{
		R_CreateAxialBSPTree( model, node, bounds );
		return;
	}
	idBounds childBounds = bounds;
	childBounds[0][node->planeType] = node->planeDist;
	R_SplitAxialBSPLeaves( model, node->children[0], childBounds );
	childBounds = bounds;
	childBounds[1][node->planeType] = node->planeDist;
	R_SplitAxialBSPLeaves( model, node->children[1], childBounds );
}

/*
===============================================================================

Raw polygon and brush data

===============================================================================
*/

/*
================
idCollisionModelManagerLocal::SetupHash
================
*/
void idCollisionModelManagerLocal::SetupHash()
{
	if( !cm_vertexHash )
	{
		cm_vertexHash = new( TAG_COLLISION ) idHashIndex( VERTEX_HASH_SIZE, 1024 );
	}
	if( !cm_edgeHash )
	{
		cm_edgeHash = new( TAG_COLLISION ) idHashIndex( EDGE_HASH_SIZE, 1024 );
	}
	// init variables used during loading and optimization
	if( !cm_windingList )
	{
		cm_windingList = new( TAG_COLLISION ) cm_windingList_t;
	}
	if( !cm_outList )
	{
		cm_outList = new( TAG_COLLISION ) cm_windingList_t;
	}
	if( !cm_tmpList )
	{
		cm_tmpList = new( TAG_COLLISION ) cm_windingList_t;
	}
}

/*
================
idCollisionModelManagerLocal::ShutdownHash
================
*/
void idCollisionModelManagerLocal::ShutdownHash()
{
	delete cm_vertexHash;
	cm_vertexHash = NULL;
	delete cm_edgeHash;
	cm_edgeHash = NULL;
	delete cm_tmpList;
	cm_tmpList = NULL;
	delete cm_outList;
	cm_outList = NULL;
	delete cm_windingList;
	cm_windingList = NULL;
}

/*
================
idCollisionModelManagerLocal::ClearHash
================
*/
void idCollisionModelManagerLocal::ClearHash( idBounds& bounds )
{
	int i;
	float f, max;

	cm_vertexHash->Clear();
	cm_edgeHash->Clear();

	cm_modelBounds = bounds;
	max = bounds[1].x - bounds[0].x;
	f = bounds[1].y - bounds[0].y;
	if( f > max )
	{
		max = f;
	}
	cm_vertexShift = ( float ) max / VERTEX_HASH_BOXSIZE;
	for( i = 0; ( 1 << i ) < cm_vertexShift; i++ )
	{
	}
	if( i == 0 )
	{
		cm_vertexShift = 1;
	}
	else
	{
		cm_vertexShift = i;
	}
}

/*
================
idCollisionModelManagerLocal::HashVec
================
*/
ID_INLINE int idCollisionModelManagerLocal::HashVec( const idVec3& vec )
{
	/*
	int x, y;

	x = (((int)(vec[0] - cm_modelBounds[0].x + 0.5 )) >> cm_vertexShift) & (VERTEX_HASH_BOXSIZE-1);
	y = (((int)(vec[1] - cm_modelBounds[0].y + 0.5 )) >> cm_vertexShift) & (VERTEX_HASH_BOXSIZE-1);

	assert (x >= 0 && x < VERTEX_HASH_BOXSIZE && y >= 0 && y < VERTEX_HASH_BOXSIZE);

	return y * VERTEX_HASH_BOXSIZE + x;
	*/
	int x, y, z;

	x = ( ( ( int )( vec[0] - cm_modelBounds[0].x + 0.5 ) ) + 2 ) >> 2;
	y = ( ( ( int )( vec[1] - cm_modelBounds[0].y + 0.5 ) ) + 2 ) >> 2;
	z = ( ( ( int )( vec[2] - cm_modelBounds[0].z + 0.5 ) ) + 2 ) >> 2;
	return ( x + y * VERTEX_HASH_BOXSIZE + z ) & ( VERTEX_HASH_SIZE - 1 );
}

/*
================
idCollisionModelManagerLocal::GetVertex
================
*/
int idCollisionModelManagerLocal::GetVertex( cm_model_t* model, const idVec3& v, int* vertexNum )
{
	int i, hashKey, vn;
	idVec3 vert, *p;

	for( i = 0; i < 3; i++ )
	{
		if( idMath::Fabs( v[i] - idMath::Rint( v[i] ) ) < INTEGRAL_EPSILON )
		{
			vert[i] = idMath::Rint( v[i] );
		}
		else
		{
			vert[i] = v[i];
		}
	}

	hashKey = HashVec( vert );

	for( vn = cm_vertexHash->First( hashKey ); vn >= 0; vn = cm_vertexHash->Next( vn ) )
	{
		p = &model->vertices[vn].p;
		// first compare z-axis because hash is based on x-y plane
		if( idMath::Fabs( vert[2] - ( *p )[2] ) < VERTEX_EPSILON &&
				idMath::Fabs( vert[0] - ( *p )[0] ) < VERTEX_EPSILON &&
				idMath::Fabs( vert[1] - ( *p )[1] ) < VERTEX_EPSILON )
		{
			*vertexNum = vn;
			return true;
		}
	}

	if( model->numVertices >= model->maxVertices )
	{
		cm_vertex_t* oldVertices;

		// resize vertex array
		model->maxVertices = ( float ) model->maxVertices * 1.5f + 1;
		oldVertices = model->vertices;
		model->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( model->maxVertices * sizeof( cm_vertex_t ), TAG_COLLISION );
		memcpy( model->vertices, oldVertices, model->numVertices * sizeof( cm_vertex_t ) );
		Mem_Free( oldVertices );

		cm_vertexHash->ResizeIndex( model->maxVertices );
	}
	model->vertices[model->numVertices].p = vert;
	model->vertices[model->numVertices].checkcount = 0;
	*vertexNum = model->numVertices;
	// add vertice to hash
	cm_vertexHash->Add( hashKey, model->numVertices );
	//
	model->numVertices++;
	return false;
}

/*
================
idCollisionModelManagerLocal::GetEdge
================
*/
int idCollisionModelManagerLocal::GetEdge( cm_model_t* model, const idVec3& v1, const idVec3& v2, int* edgeNum, int v1num )
{
	int v2num, hashKey, e;
	int found, *vertexNum;

	// the first edge is a dummy
	if( model->numEdges == 0 )
	{
		model->numEdges = 1;
	}

	if( v1num != -1 )
	{
		found = 1;
	}
	else
	{
		found = GetVertex( model, v1, &v1num );
	}
	found &= GetVertex( model, v2, &v2num );
	// if both vertices are the same or snapped onto each other
	if( v1num == v2num )
	{
		*edgeNum = 0;
		return true;
	}
	hashKey = cm_edgeHash->GenerateKey( v1num, v2num );
	// if both vertices where already stored
	if( found )
	{
		for( e = cm_edgeHash->First( hashKey ); e >= 0; e = cm_edgeHash->Next( e ) )
		{
			// NOTE: only allow at most two users that use the edge in opposite direction
			if( model->edges[e].numUsers != 1 )
			{
				continue;
			}

			vertexNum = model->edges[e].vertexNum;
			if( vertexNum[0] == v2num )
			{
				if( vertexNum[1] == v1num )
				{
					// negative for a reversed edge
					*edgeNum = -e;
					break;
				}
			}
			/*
			else if ( vertexNum[0] == v1num ) {
				if ( vertexNum[1] == v2num ) {
					*edgeNum = e;
					break;
				}
			}
			*/
		}
		// if edge found in hash
		if( e >= 0 )
		{
			model->edges[e].numUsers++;
			return true;
		}
	}
	if( model->numEdges >= model->maxEdges )
	{
		cm_edge_t* oldEdges;

		// resize edge array
		model->maxEdges = ( float ) model->maxEdges * 1.5f + 1;
		oldEdges = model->edges;
		model->edges = ( cm_edge_t* ) Mem_ClearedAlloc( model->maxEdges * sizeof( cm_edge_t ), TAG_COLLISION );
		memcpy( model->edges, oldEdges, model->numEdges * sizeof( cm_edge_t ) );
		Mem_Free( oldEdges );

		cm_edgeHash->ResizeIndex( model->maxEdges );
	}
	// setup edge
	model->edges[model->numEdges].vertexNum[0] = v1num;
	model->edges[model->numEdges].vertexNum[1] = v2num;
	model->edges[model->numEdges].internal = false;
	model->edges[model->numEdges].checkcount = 0;
	model->edges[model->numEdges].numUsers = 1; // used by one polygon atm
	model->edges[model->numEdges].normal.Zero();
	//
	*edgeNum = model->numEdges;
	// add edge to hash
	cm_edgeHash->Add( hashKey, model->numEdges );

	model->numEdges++;

	return false;
}

/*
================
idCollisionModelManagerLocal::CreatePolygon
================
*/
void idCollisionModelManagerLocal::CreatePolygon( cm_model_t* model, idFixedWinding* w, const idPlane& plane, const idMaterial* material, int primitiveNum )
{
	int i, j, edgeNum, v1num;
	int numPolyEdges, polyEdges[MAX_POINTS_ON_WINDING];
	idBounds bounds;
	cm_polygon_t* p;

	// turn the winding into a sequence of edges
	numPolyEdges = 0;
	v1num = -1;		// first vertex unknown
	for( i = 0, j = 1; i < w->GetNumPoints(); i++, j++ )
	{
		if( j >= w->GetNumPoints() )
		{
			j = 0;
		}
		GetEdge( model, ( *w )[i].ToVec3(), ( *w )[j].ToVec3(), &polyEdges[numPolyEdges], v1num );
		if( polyEdges[numPolyEdges] )
		{
			// last vertex of this edge is the first vertex of the next edge
			v1num = model->edges[ abs( polyEdges[numPolyEdges] ) ].vertexNum[ INT32_SIGNBITNOTSET( polyEdges[numPolyEdges] ) ];
			// this edge is valid so keep it
			numPolyEdges++;
		}
	}
	// should have at least 3 edges
	if( numPolyEdges < 3 )
	{
		return;
	}
	// the polygon is invalid if some edge is found twice
	for( i = 0; i < numPolyEdges; i++ )
	{
		for( j = i + 1; j < numPolyEdges; j++ )
		{
			if( abs( polyEdges[i] ) == abs( polyEdges[j] ) )
			{
				return;
			}
		}
	}
	// don't overflow max edges
	if( numPolyEdges > CM_MAX_POLYGON_EDGES )
	{
		common->Warning( "idCollisionModelManagerLocal::CreatePolygon: polygon has more than %d edges", numPolyEdges );
		numPolyEdges = CM_MAX_POLYGON_EDGES;
	}

	w->GetBounds( bounds );

	p = AllocPolygon( model, numPolyEdges );
	p->numEdges = numPolyEdges;
	p->contents = material->GetContentFlags();
	p->material = material;
	p->checkcount = 0;
	p->plane = plane;
	p->bounds = bounds;
	for( i = 0; i < numPolyEdges; i++ )
	{
		edgeNum = polyEdges[i];
		p->edges[i] = edgeNum;
	}
	R_FilterPolygonIntoTree( model, model->node, NULL, p );
}

/*
================
idCollisionModelManagerLocal::PolygonFromWinding

  NOTE: for patches primitiveNum < 0 and abs(primitiveNum) is the real number
================
*/
void idCollisionModelManagerLocal::PolygonFromWinding( cm_model_t* model, idFixedWinding* w, const idPlane& plane, const idMaterial* material, int primitiveNum, bool allowAcousticThinBackSide )
{
	int contents;

	contents = material->GetContentFlags();

	// if this polygon is part of the world model
	if( numModels == 0 )
	{
		// if the polygon is fully chopped away by the proc bsp tree
		if( ChoppedAwayByProcBSP( *w, plane, contents ) )
		{
			model->numRemovedPolys++;
			return;
		}
	}

	// get one winding that is not or only partly contained in brushes
	w = WindingOutsideBrushes( w, plane, contents, primitiveNum, model->node );

	// if the polygon is fully contained within a brush
	if( !w )
	{
		model->numRemovedPolys++;
		return;
	}

	if( w->IsHuge() )
	{
		common->Warning( "idCollisionModelManagerLocal::PolygonFromWinding: model %s primitive %d is degenerate", model->name.c_str(), abs( primitiveNum ) );
		return;
	}

	CreatePolygon( model, w, plane, material, primitiveNum );

	if( CM_HasBackSide( material, allowAcousticThinBackSide ) )
	{
		w->ReverseSelf();
		CreatePolygon( model, w, -plane, material, primitiveNum );
	}
}

/*
=================
idCollisionModelManagerLocal::CreatePatchPolygons
=================
*/
void idCollisionModelManagerLocal::CreatePatchPolygons( cm_model_t* model, idSurface_Patch& mesh, const idMaterial* material, int primitiveNum )
{
	int i, j;
	float dot;
	int v1, v2, v3, v4;
	idFixedWinding w;
	idPlane plane;
	idVec3 d1, d2;

	for( i = 0; i < mesh.GetWidth() - 1; i++ )
	{
		for( j = 0; j < mesh.GetHeight() - 1; j++ )
		{

			v1 = j * mesh.GetWidth() + i;
			v2 = v1 + 1;
			v3 = v1 + mesh.GetWidth() + 1;
			v4 = v1 + mesh.GetWidth();

			d1 = mesh[v2].xyz - mesh[v1].xyz;
			d2 = mesh[v3].xyz - mesh[v1].xyz;
			plane.SetNormal( d1.Cross( d2 ) );
			if( plane.Normalize() != 0.0f )
			{
				plane.FitThroughPoint( mesh[v1].xyz );
				dot = plane.Distance( mesh[v4].xyz );
				// if we can turn it into a quad
				if( idMath::Fabs( dot ) < 0.1f )
				{
					w.Clear();
					w += mesh[v1].xyz;
					w += mesh[v2].xyz;
					w += mesh[v3].xyz;
					w += mesh[v4].xyz;

					PolygonFromWinding( model, &w, plane, material, -primitiveNum );
					continue;
				}
				else
				{
					// create one of the triangles
					w.Clear();
					w += mesh[v1].xyz;
					w += mesh[v2].xyz;
					w += mesh[v3].xyz;

					PolygonFromWinding( model, &w, plane, material, -primitiveNum );
				}
			}
			// create the other triangle
			d1 = mesh[v3].xyz - mesh[v1].xyz;
			d2 = mesh[v4].xyz - mesh[v1].xyz;
			plane.SetNormal( d1.Cross( d2 ) );
			if( plane.Normalize() != 0.0f )
			{
				plane.FitThroughPoint( mesh[v1].xyz );

				w.Clear();
				w += mesh[v1].xyz;
				w += mesh[v3].xyz;
				w += mesh[v4].xyz;

				PolygonFromWinding( model, &w, plane, material, -primitiveNum );
			}
		}
	}
}

/*
=================
CM_EstimateVertsAndEdges
=================
*/
static void CM_EstimateVertsAndEdges( const idMapEntity* mapEnt, int* numVerts, int* numEdges )
{
	int j, width, height;

	*numVerts = *numEdges = 0;
	for( j = 0; j < mapEnt->GetNumPrimitives(); j++ )
	{
		const idMapPrimitive* mapPrim;
		mapPrim = mapEnt->GetPrimitive( j );
		if( mapPrim->GetType() == idMapPrimitive::TYPE_PATCH )
		{
			// assume maximum tesselation without adding verts
			width = static_cast<const idMapPatch*>( mapPrim )->GetWidth();
			height = static_cast<const idMapPatch*>( mapPrim )->GetHeight();
			*numVerts += width * height;
			*numEdges += ( width - 1 ) * height + width * ( height - 1 ) + ( width - 1 ) * ( height - 1 );
			continue;
		}
		if( mapPrim->GetType() == idMapPrimitive::TYPE_BRUSH )
		{
			// assume cylinder with a polygon with (numSides - 2) edges ontop and on the bottom
			*numVerts += ( static_cast<const idMapBrush*>( mapPrim )->GetNumSides() - 2 ) * 2;
			*numEdges += ( static_cast<const idMapBrush*>( mapPrim )->GetNumSides() - 2 ) * 3;
			continue;
		}
		// RB begin
		if( mapPrim->GetType() == idMapPrimitive::TYPE_MESH )
		{
			const MapPolygonMesh* mesh = static_cast<const MapPolygonMesh*>( mapPrim );

			// assume cylinder with a polygon with (numSides - 2) edges ontop and on the bottom
			*numVerts += mesh->GetNumVertices();

			for( int i = 0; i < mesh->GetNumPolygons(); i++ )
			{
				const MapPolygon& poly = mesh->GetFace( i );

				*numEdges += ( poly.GetIndexes().Num() - 2 ) * 3;
			}
			continue;
		}
		// RB end
	}
}

/*
=================
idCollisionModelManagerLocal::ConverPatch
=================
*/
void idCollisionModelManagerLocal::ConvertPatch( cm_model_t* model, const idMapPatch* patch, int primitiveNum )
{
	const idMaterial* material;
	idSurface_Patch* cp;

	material = declManager->FindMaterial( patch->GetMaterial() );
	if( !( material->GetContentFlags() & CONTENTS_REMOVE_UTIL ) )
	{
		return;
	}

	// copy the patch
	cp = new( TAG_COLLISION ) idSurface_Patch( *patch );

	// if the patch has an explicit number of subdivisions use it to avoid cracks
	if( patch->GetExplicitlySubdivided() )
	{
		cp->SubdivideExplicit( patch->GetHorzSubdivisions(), patch->GetVertSubdivisions(), false, true );
	}
	else
	{
		cp->Subdivide( DEFAULT_CURVE_MAX_ERROR_CD, DEFAULT_CURVE_MAX_ERROR_CD, DEFAULT_CURVE_MAX_LENGTH_CD, false );
	}

	// create collision polygons for the patch
	CreatePatchPolygons( model, *cp, material, primitiveNum );

	delete cp;
}

#define CM_DUP_NORMAL_EPSILON	0.00001f	//puncho - Phase 2C P2 (F1c): dmap's FindFloatPlane tolerances
#define CM_DUP_DIST_EPSILON		0.01f
//puncho start - Phase 2C P2 (F1b)
idCVar cm_brushLocalWindings( "cm_brushLocalWindings", "1", CVAR_SYSTEM | CVAR_BOOL, "1 = a non-axial brush's collision polygons and bounds are clipped from a square sized to the brush in a brush-local frame (as dmap_brushBaseWindings, a Valve 220 side's plane from its map points as dmap_brushSourcePlanes; duplicate side planes make one polygon), so copies of one corner merge at any distance from the origin; 0 = stock windings from 2^18 squares" );
//puncho start - Phase 2C P2.4
idCVar cm_mapPointsDouble( "cm_mapPointsDouble", "1", CVAR_SYSTEM | CVAR_BOOL, "with cm_brushLocalWindings 1: a Valve 220 side's local plane is made from its map points as the map's text has them (the parser keeps them in double where float does not hold them); 0 = the points rounded to float, as in v0001.7l" );
//puncho end

/*
================
CM_LocalSourcePlane

As dmap's LocalSourcePlane (S5b): a non-axial Valve 220 side whose three map points, moved by -offset and by the entity
origin the parser took off before making the plane (Phase 2C P2.1, Opus A review), each lie within
BRUSHFRAME_SOURCE_PLANE_EPSILON of its plane gets its local plane (for p = c + q) from those points in double, without
the float rounding of the stored plane (off by an ulp of its distance far from the origin); the rule is
idBrushFrame::PlaneFromPoints (Phase 2C P2.1). Returns false, leaving `local` unset, otherwise (another format, an
axial plane, points that do not define the plane, collinear points).
================
*/
static bool CM_LocalSourcePlane( const idMapBrushSide* side, const idPlane& plane, const idVec3& offset, const idBrushFrame& frame, idPlane& local )
{
	if( side->GetProjectionType() != idMapBrushSide::PROJECTION_VALVE220 )
	{
		return false;
	}
	//puncho start - Phase 2C P2.4: the points as the map's text has them
	double points[3][3];
	side->GetPlanePoints( points, cm_mapPointsDouble.GetBool() );
	return frame.PlaneFromPoints( points, offset + side->GetOrigin(), plane, local );
	//puncho end
}

/*
================
CM_SidePlanesAgree

Phase 2C P2.1, Opus A review: two sides of one brush make one collision face when their stored planes agree within
dmap's plane-set tolerances (F1c), or when they have the same material and their local planes agree within
CM_NEAR_NORMAL_EPSILON per normal component and CM_DUP_DIST_EPSILON in distance and so lie within CM_MERGE_PLANE_EPSILON
of each other everywhere in the brush (the frame's bounds hold the brush, so a brush point q has |q| <= diagonal / 2 +
0.87 <= h / 2 + 1 in the frame, and the two planes differ there by at most |dn| |q| + |dd|). Clipped in float, two sides
a few thousandths of a degree apart meet along an ill-conditioned edge whose ends land up to a unit off, and the gap
between the two polygons let traces through (generated rock sets g_vi_s2, g_vq_s2: 230 and 409 probe rays).
================
*/
#define CM_NEAR_NORMAL_EPSILON	0.0001f
static bool CM_SidePlanesAgree( const idPlane& a, const idPlane& b, const idPlane& localA, const idPlane& localB, const float halfSize, const idMaterial* materialA, const idMaterial* materialB, const bool nearClause )	//puncho - Phase 2C P2.2: nearClause
{
	if( a.Compare( b, CM_DUP_NORMAL_EPSILON, CM_DUP_DIST_EPSILON ) )
	{
		return true;
	}
	//puncho start - Phase 2C P2.2: windings clipped in double (cm_brushWindingsDouble) meet two near-coplanar sides along an
	// edge exact to the final rounding, so both polygons are kept and nothing passes between them (inv B: 0 holes on 50
	// maps with the clause off; float windings with it off: up to 1,280)
	if( !nearClause )
	{
		return false;
	}
	//puncho end
	if( materialA != materialB || !localA.Compare( localB, CM_NEAR_NORMAL_EPSILON, CM_DUP_DIST_EPSILON ) )
	{
		return false;
	}
	const float dn = ( localA.Normal() - localB.Normal() ).Length();
	const float dd = idMath::Fabs( localA[3] - localB[3] );
	return dn * ( 0.5f * halfSize + 1.0f ) + dd <= CM_MERGE_PLANE_EPSILON;
}

/*
================
CM_LocalPlanes

The brush's planes re-expressed for p = c + q: a Valve 220 side's from its map points (CM_LocalSourcePlane), any
other plane moved with the large terms summed in double.
================
*/
static void CM_LocalPlanes( const idMapBrush* mapBrush, const idVec3& offset, const idPlane* planes, const int numPlanes, const idBrushFrame& frame, idPlane* localPlanes )
{
	for( int i = 0; i < numPlanes; i++ )
	{
		if( CM_LocalSourcePlane( mapBrush->GetSide( i ), planes[i], offset, frame, localPlanes[i] ) )
		{
			continue;
		}
		localPlanes[i] = frame.MovePlane( planes[i] );
	}
}

//puncho start - Phase 2C P2.2: the collision windings in double
idCVar cm_brushWindingsDouble( "cm_brushWindingsDouble", "1", CVAR_SYSTEM | CVAR_BOOL, "with cm_brushLocalWindings 1: a non-axial brush's collision polygons and bounds are clipped in double in its frame (the planes kept in double, a Valve 220 side's from its map points) and rounded once per coordinate, and near-coplanar sides each keep their polygon; 0 = float clipping, near-coplanar sides of one material merged" );

/*
================
CM_LocalPlanesDouble

CM_LocalPlanes with the planes kept in double (idBrushFrame::PlaneFromPointsDouble, MovePlaneDouble).
================
*/
static void CM_LocalPlanesDouble( const idMapBrush* mapBrush, const idVec3& offset, const idPlane* planes, const int numPlanes, const idBrushFrame& frame, idDPlane* localPlanes )
{
	for( int i = 0; i < numPlanes; i++ )
	{
		const idMapBrushSide* side = mapBrush->GetSide( i );
		//puncho start - Phase 2C P2.4: the points as the map's text has them (only a Valve 220 side has points)
		if( side->GetProjectionType() == idMapBrushSide::PROJECTION_VALVE220 )
		{
			double points[3][3];
			side->GetPlanePoints( points, cm_mapPointsDouble.GetBool() );
			if( frame.PlaneFromPointsDouble( points, offset + side->GetOrigin(), planes[i], localPlanes[i] ) )
			{
				continue;
			}
		}
		//puncho end
		localPlanes[i] = frame.MovePlaneDouble( planes[i] );
	}
}

/*
================
CM_LocalWindingDouble

The local winding of side `side`, as BaseForPlane( -localPlanes[side], halfSize ) and ClipInPlace( -localPlanes[j], 0 )
for every other side not in `skip` (NULL: none) make it, clipped in double (idDWinding); the points written to `w`
in world coordinates (c + q rounded once). Returns false, leaving `w` unchanged, when a clip overflows: the caller then
takes its float path.
================
*/
static bool CM_LocalWindingDouble( const idDPlane* localPlanes, const int numPlanes, const int side, const bool* skip, const idBrushFrame& frame, idFixedWinding& w )
{
	idDWinding dw;
	dw.BaseForPlane( -localPlanes[side], frame.HalfSize() );
	bool left = true;
	for( int j = 0; j < numPlanes && left; j++ )
	{
		if( j == side || ( skip != NULL && skip[j] ) )
		{
			continue;
		}
		left = dw.Clip( -localPlanes[j], 0.0, false );
	}
	// an idFixedWinding holds at most MAX_POINTS_ON_WINDING points and drops the rest (Opus A review: a 72-sided prism
	// lost a wedge of its caps, 8,538 collision holes): such a face takes the float path, as before
	if( dw.Overflowed() || dw.GetNumPoints() > MAX_POINTS_ON_WINDING )
	{
		return false;
	}
	dw.ToFixedWinding( frame.Centre(), w );
	return true;
}
//puncho end

/*
================
CM_BrushLocalFrame

For a brush with a non-axial plane: the bounds of its stock windings (every side but the last, as ConvertBrush
takes them), the frame they give (idBrushFrame::FromBounds: their rounded centre c, a base half size h, a power of two
at least the bounds' diagonal) and the planes re-expressed for p = c + q, the large terms summed in double (a Valve 220
side's from its map points, as CM_LocalSourcePlane). `planes` are the brush's planes after the degeneracy fix and the
move by -offset. Returns false, leaving the outputs unset, when every plane is axial (the stock clip is exact there) or
the stock windings bound nothing.
================
*/
static bool CM_BrushLocalFrame( const idMapBrush* mapBrush, const idVec3& offset, const idPlane* planes, const int numPlanes, idBrushFrame& frame, idPlane* localPlanes )
{
	int i, j;

	for( i = 0; i < numPlanes; i++ )
	{
		if( planes[i].Type() >= PLANETYPE_TRUEAXIAL )
		{
			break;
		}
	}
	if( i == numPlanes )
	{
		return false;
	}

	idBounds bounds;
	bounds.Clear();
	idFixedWinding w;
	for( i = 0; i < numPlanes - 1; i++ )
	{
		w.BaseForPlane( -planes[i] );
		for( j = 0; j < numPlanes && w.GetNumPoints(); j++ )
		{
			if( i == j )
			{
				continue;
			}
			w.ClipInPlace( -planes[j], 0 );
		}
		for( j = 0; j < w.GetNumPoints(); j++ )
		{
			bounds.AddPoint( w[j].ToVec3() );
		}
	}
	if( bounds.IsCleared() )
	{
		return false;
	}

	frame.FromBounds( bounds );
	CM_LocalPlanes( mapBrush, offset, planes, numPlanes, frame, localPlanes );
	return true;
}

// ConvertBrush's frame of a brush, by primitive number, for ConvertBrushSides of the same entity:
// CollisionModelForMapEntity converts every brush before any brush's sides, from the same planes, so the frame
// (one more stock windings pass) is not made twice
struct cmBrushFrame_t
{
	const idMapBrush*	brush;
	bool				local;
	idBrushFrame		frame;
};
static idList<cmBrushFrame_t> cm_brushFrames;
//puncho end

/*
================
idCollisionModelManagerLocal::ConvertBrushSides
================
*/
void idCollisionModelManagerLocal::ConvertBrushSides( cm_model_t* model, const idMapBrush* mapBrush, int primitiveNum, const idVec3& originOffset )
{
	int i, j;
	idMapBrushSide* mapSide;
	idFixedWinding w;
	idPlane* planes;
	const idMaterial* material;

	// fix degenerate planes
	planes = ( idPlane* ) _alloca16( mapBrush->GetNumSides() * sizeof( planes[0] ) );
	for( i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		planes[i] = mapBrush->GetSide( i )->GetPlane();
		planes[i].FixDegeneracies( DEGENERATE_DIST_EPSILON );

		// Admer: also offset em
		idVec3 reverseOriginOffset = originOffset * -1.0f;
		planes[i].TranslateSelf( reverseOriginOffset );
	}

	//puncho start - Phase 2C P2 (F1b): a non-axial brush's windings in a brush-local frame (ConvertBrush's, when it made it)
	idBrushFrame localFrame;	//puncho - Phase 2C P2.1: the frame rule is idlib's (geometry/BrushFrame.h)
	idPlane* localPlanes = ( idPlane* ) _alloca16( mapBrush->GetNumSides() * sizeof( localPlanes[0] ) );
	bool local;
	if( cm_brushLocalWindings.GetBool() && primitiveNum >= 0 && primitiveNum < cm_brushFrames.Num() && cm_brushFrames[primitiveNum].brush == mapBrush )
	{
		const cmBrushFrame_t& slot = cm_brushFrames[primitiveNum];
		local = slot.local;
		if( local )
		{
			localFrame = slot.frame;
			CM_LocalPlanes( mapBrush, originOffset, planes, mapBrush->GetNumSides(), localFrame, localPlanes );
		}
	}
	else
	{
		local = cm_brushLocalWindings.GetBool() && CM_BrushLocalFrame( mapBrush, originOffset, planes, mapBrush->GetNumSides(), localFrame, localPlanes );
	}
	//puncho end
	//puncho start - Phase 2C P2.1: each side's material, and whether the side made a polygon (CM_SidePlanesAgree's users)
	const idMaterial** sideMaterials = ( const idMaterial** ) _alloca16( mapBrush->GetNumSides() * sizeof( sideMaterials[0] ) );
	bool* kept = ( bool* ) _alloca16( mapBrush->GetNumSides() * sizeof( kept[0] ) );
	for( i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		sideMaterials[i] = declManager->FindMaterial( mapBrush->GetSide( i )->GetMaterial() );
		kept[i] = false;
	}
	//puncho end
	// F1-02: closed brushes already have opposing outer faces; skip inward SURF_ACOUSTIC_THIN back-sides on them
	// so closed hulls don't double polygons or break TrmFromModel volume/convexity/limits.
	int solidSides = 0;
	for( i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		if( sideMaterials[i]->GetContentFlags() & CONTENTS_REMOVE_UTIL )
		{
			solidSides++;
		}
	}
	const bool closedBrush = ( solidSides == mapBrush->GetNumSides() );
	//puncho start - Phase 2C P2.2: the local planes kept in double, and per side the sides it is not clipped by
	const bool dbl = local && cm_brushWindingsDouble.GetBool();
	idDPlane* dPlanes = NULL;
	bool* skip = NULL;
	if( dbl )
	{
		dPlanes = ( idDPlane* ) _alloca16( mapBrush->GetNumSides() * sizeof( dPlanes[0] ) );
		skip = ( bool* ) _alloca16( mapBrush->GetNumSides() * sizeof( skip[0] ) );
		CM_LocalPlanesDouble( mapBrush, originOffset, planes, mapBrush->GetNumSides(), localFrame, dPlanes );
	}
	//puncho end

	// create a collision polygon for each brush side
	for( i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		mapSide = mapBrush->GetSide( i );
		material = declManager->FindMaterial( mapSide->GetMaterial() );
		if( !( material->GetContentFlags() & CONTENTS_REMOVE_UTIL ) )
		{
			continue;
		}
		//puncho start - Phase 2C P2 (F1b)
		if( local )
		{
			//puncho start - Phase 2C P2 (F1c): a side whose plane repeats an earlier side's (collinear map points) makes no second polygon,
			// and no side is clipped by a copy of its own plane (float noise kept or removed the polygon at random)
			// Phase 2C P2.1, Opus A review: only an earlier side that made a polygon stands in for this one; with three
			// near-coplanar sides A ~ B ~ C (A and C not agreeing) C was dropped for B, which had itself been dropped for A,
			// and nothing covered C's part of the face
			for( j = 0; j < i; j++ )
			{
				if( kept[j] && CM_SidePlanesAgree( planes[j], planes[i], localPlanes[j], localPlanes[i], localFrame.HalfSize(), sideMaterials[j], material, !dbl ) )	//puncho - Phase 2C P2.1, P2.2
				{
					break;
				}
			}
			if( j < i )
			{
				continue;
			}
			//puncho end
			//puncho start - Phase 2C P2.2: in double, the float clip below only if a clip overflows
			bool made = false;
			if( dbl )
			{
				for( j = 0; j < mapBrush->GetNumSides(); j++ )
				{
					skip[j] = CM_SidePlanesAgree( planes[j], planes[i], localPlanes[j], localPlanes[i], localFrame.HalfSize(), sideMaterials[j], material, false );
				}
				made = CM_LocalWindingDouble( dPlanes, mapBrush->GetNumSides(), i, skip, localFrame, w );
			}
			if( !made )
			{
			//puncho end
			w.BaseForPlane( -localPlanes[i], localFrame.HalfSize() );
			for( j = 0; j < mapBrush->GetNumSides() && w.GetNumPoints(); j++ )
			{
				if( i == j || CM_SidePlanesAgree( planes[j], planes[i], localPlanes[j], localPlanes[i], localFrame.HalfSize(), sideMaterials[j], material, true ) )	//puncho - Phase 2C P2 (F1c), P2.1, P2.2: the float clip keeps the near clause (Opus A review)
				{
					continue;
				}
				w.ClipInPlace( -localPlanes[j], 0 );
			}
			localFrame.ToWorld( w );
			}	//puncho - Phase 2C P2.2
			// the tip of a cone or many-sided spire is cut by every side plane that meets there: a cluster of points closer
			// than the cm vertex weld, which CreatePolygon turns into a repeated edge and drops the polygon silently
			w.RemoveEqualPoints( VERTEX_EPSILON );	//puncho - Phase 2C P2 (F1c)
		}
		else
		{
			w.BaseForPlane( -planes[i] );
			for( j = 0; j < mapBrush->GetNumSides() && w.GetNumPoints(); j++ )
			{
				if( i == j )
				{
					continue;
				}
				w.ClipInPlace( -planes[j], 0 );
			}
		}
		//puncho end

		if( w.GetNumPoints() )
		{
			PolygonFromWinding( model, &w, planes[i], material, primitiveNum, !closedBrush );
			kept[i] = true;	//puncho - Phase 2C P2.1
		}
	}
}

/*
================
idCollisionModelManagerLocal::ConvertBrush
================
*/
void idCollisionModelManagerLocal::ConvertBrush( cm_model_t* model, const idMapBrush* mapBrush, int primitiveNum, const idVec3& originOffset )
{
	int i, j, contents;
	idBounds bounds;
	idMapBrushSide* mapSide;
	cm_brush_t* brush;
	idPlane* planes;
	idFixedWinding w;
	const idMaterial* material = NULL;

	contents = 0;
	bounds.Clear();

	// fix degenerate planes
	planes = ( idPlane* ) _alloca16( mapBrush->GetNumSides() * sizeof( planes[0] ) );
	for( i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		planes[i] = mapBrush->GetSide( i )->GetPlane();
		planes[i].FixDegeneracies( DEGENERATE_DIST_EPSILON );

		// Admer: also offset em
		idVec3 reverseOriginOffset = originOffset * -1.0f;
		planes[i].TranslateSelf( reverseOriginOffset );
	}

	//puncho start - Phase 2C P2 (F1b): a non-axial brush's bounds from windings in a brush-local frame; the frame is kept
	// for ConvertBrushSides
	idBrushFrame localFrame;	//puncho - Phase 2C P2.1: the frame rule is idlib's (geometry/BrushFrame.h)
	idPlane* localPlanes = ( idPlane* ) _alloca16( mapBrush->GetNumSides() * sizeof( localPlanes[0] ) );
	const bool local = cm_brushLocalWindings.GetBool() && CM_BrushLocalFrame( mapBrush, originOffset, planes, mapBrush->GetNumSides(), localFrame, localPlanes );
	if( primitiveNum >= 0 && primitiveNum < cm_brushFrames.Num() )
	{
		cmBrushFrame_t& slot = cm_brushFrames[primitiveNum];
		slot.brush = mapBrush;
		slot.local = local;
		slot.frame = localFrame;
	}
	//puncho end
	//puncho start - Phase 2C P2.2: the local planes kept in double for the bounds windings
	idDPlane* dPlanes = NULL;
	if( local && cm_brushWindingsDouble.GetBool() )
	{
		dPlanes = ( idDPlane* ) _alloca16( mapBrush->GetNumSides() * sizeof( dPlanes[0] ) );
		CM_LocalPlanesDouble( mapBrush, originOffset, planes, mapBrush->GetNumSides(), localFrame, dPlanes );
	}
	//puncho end

	// we are only getting the bounds for the brush so there's no need
	// to create a winding for the last brush side
	for( i = 0; i < mapBrush->GetNumSides() - 1; i++ )
	{
		mapSide = mapBrush->GetSide( i );
		material = declManager->FindMaterial( mapSide->GetMaterial() );
		contents |= ( material->GetContentFlags() & CONTENTS_REMOVE_UTIL );
		//puncho start - Phase 2C P2 (F1b)
		if( local )
		{
			//puncho start - Phase 2C P2.2: in double (the points come back in world coordinates), the float clip below only
			// if a clip overflows
			if( dPlanes != NULL && CM_LocalWindingDouble( dPlanes, mapBrush->GetNumSides(), i, NULL, localFrame, w ) )
			{
				for( j = 0; j < w.GetNumPoints(); j++ )
				{
					bounds.AddPoint( w[j].ToVec3() );
				}
				continue;
			}
			//puncho end
			w.BaseForPlane( -localPlanes[i], localFrame.HalfSize() );
			for( j = 0; j < mapBrush->GetNumSides() && w.GetNumPoints(); j++ )
			{
				if( i == j )
				{
					continue;
				}
				w.ClipInPlace( -localPlanes[j], 0 );
			}
			for( j = 0; j < w.GetNumPoints(); j++ )
			{
				bounds.AddPoint( localFrame.Centre() + w[j].ToVec3() );
			}
			continue;
		}
		//puncho end
		w.BaseForPlane( -planes[i] );
		for( j = 0; j < mapBrush->GetNumSides() && w.GetNumPoints(); j++ )
		{
			if( i == j )
			{
				continue;
			}
			w.ClipInPlace( -planes[j], 0 );
		}

		for( j = 0; j < w.GetNumPoints(); j++ )
		{
			bounds.AddPoint( w[j].ToVec3() );
		}
	}
	if( !contents )
	{
		return;
	}
	// create brush for position test
	brush = AllocBrush( model, mapBrush->GetNumSides() );
	brush->checkcount = 0;
	brush->contents = contents;
	brush->material = material;
	brush->primitiveNum = primitiveNum;
	brush->bounds = bounds;
	brush->numPlanes = mapBrush->GetNumSides();
	for( i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		brush->planes[i] = planes[i];
	}
	AddBrushToNode( model, model->node, brush );
}

// RB begin
void idCollisionModelManagerLocal::ConvertMesh( cm_model_t* model, const MapPolygonMesh* mesh, int primitiveNum )
{
	const idList<idDrawVert>& verts = mesh->GetDrawVerts();

	int numVerts = 0;

	idFixedWinding w;
	for( int i = 0; i < mesh->GetNumPolygons(); i++ )
	{
		const MapPolygon& poly = mesh->GetFace( i );

		const idMaterial* material = declManager->FindMaterial( poly.GetMaterial() );

		const idList<int>& indexes = poly.GetIndexes();

		w.SetNumPoints( indexes.Num() );

		//for( int j = indexes.Num() -1; j >= 0; j-- )

		for( int j = 0; j < indexes.Num(); j++ )
		{
			int index = indexes[j];

			// reverse order
			w[ indexes.Num() - 1 - j ] = verts[index].xyz;
		}

		if( w.GetNumPoints() )
		{
			idPlane plane;
			w.GetPlane( plane );

			PolygonFromWinding( model, &w, -plane, material, primitiveNum );
		}
	}
}
// RB end

/*
================
CM_CountNodeBrushes
================
*/
static int CM_CountNodeBrushes( const cm_node_t* node )
{
	int count;
	cm_brushRef_t* bref;

	count = 0;
	for( bref = node->brushes; bref; bref = bref->next )
	{
		count++;
	}
	return count;
}

/*
================
CM_R_GetModelBounds
================
*/
static void CM_R_GetNodeBounds( idBounds* bounds, cm_node_t* node )
{
	cm_polygonRef_t* pref;
	cm_brushRef_t* bref;

	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			bounds->AddPoint( pref->p->bounds[0] );
			bounds->AddPoint( pref->p->bounds[1] );
		}
		for( bref = node->brushes; bref; bref = bref->next )
		{
			bounds->AddPoint( bref->b->bounds[0] );
			bounds->AddPoint( bref->b->bounds[1] );
		}
		if( node->planeType == -1 )
		{
			break;
		}
		CM_R_GetNodeBounds( bounds, node->children[1] );
		node = node->children[0];
	}
}

/*
================
CM_GetNodeBounds
================
*/
void CM_GetNodeBounds( idBounds* bounds, cm_node_t* node )
{
	bounds->Clear();
	CM_R_GetNodeBounds( bounds, node );
	if( bounds->IsCleared() )
	{
		bounds->Zero();
	}
}

/*
================
CM_GetNodeContents
================
*/
int CM_GetNodeContents( cm_node_t* node )
{
	int contents;
	cm_polygonRef_t* pref;
	cm_brushRef_t* bref;

	contents = 0;
	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			contents |= pref->p->contents;
		}
		for( bref = node->brushes; bref; bref = bref->next )
		{
			contents |= bref->b->contents;
		}
		if( node->planeType == -1 )
		{
			break;
		}
		contents |= CM_GetNodeContents( node->children[1] );
		node = node->children[0];
	}
	return contents;
}

/*
==================
idCollisionModelManagerLocal::RemapEdges
==================
*/
void idCollisionModelManagerLocal::RemapEdges( cm_node_t* node, int* edgeRemap )
{
	cm_polygonRef_t* pref;
	cm_polygon_t* p;
	int i;

	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			p = pref->p;
			// if we checked this polygon already
			if( p->checkcount == checkCount )
			{
				continue;
			}
			p->checkcount = checkCount;
			for( i = 0; i < p->numEdges; i++ )
			{
				if( p->edges[i] < 0 )
				{
					p->edges[i] = -edgeRemap[ abs( p->edges[i] ) ];
				}
				else
				{
					p->edges[i] = edgeRemap[ p->edges[i] ];
				}
			}
		}
		if( node->planeType == -1 )
		{
			break;
		}

		RemapEdges( node->children[1], edgeRemap );
		node = node->children[0];
	}
}

/*
==================
idCollisionModelManagerLocal::OptimizeArrays

  due to polygon merging and polygon removal the vertex and edge array
  can have a lot of unused entries.
==================
*/
void idCollisionModelManagerLocal::OptimizeArrays( cm_model_t* model )
{
	int i, newNumVertices, newNumEdges, *v;
	int* remap;
	cm_edge_t* oldEdges;
	cm_vertex_t* oldVertices;

	remap = ( int* ) Mem_ClearedAlloc( Max( model->numVertices, model->numEdges ) * sizeof( int ), TAG_COLLISION );
	// get all used vertices
	for( i = 0; i < model->numEdges; i++ )
	{
		remap[ model->edges[i].vertexNum[0] ] = true;
		remap[ model->edges[i].vertexNum[1] ] = true;
	}
	// create remap index and move vertices
	newNumVertices = 0;
	for( i = 0; i < model->numVertices; i++ )
	{
		if( remap[ i ] )
		{
			remap[ i ] = newNumVertices;
			model->vertices[ newNumVertices ] = model->vertices[ i ];
			newNumVertices++;
		}
	}
	model->numVertices = newNumVertices;
	// change edge vertex indexes
	for( i = 1; i < model->numEdges; i++ )
	{
		v = model->edges[i].vertexNum;
		v[0] = remap[ v[0] ];
		v[1] = remap[ v[1] ];
	}

	// create remap index and move edges
	newNumEdges = 1;
	for( i = 1; i < model->numEdges; i++ )
	{
		// if the edge is used
		if( model->edges[ i ].numUsers )
		{
			remap[ i ] = newNumEdges;
			model->edges[ newNumEdges ] = model->edges[ i ];
			newNumEdges++;
		}
	}
	// change polygon edge indexes
	NextCheckCount();
	RemapEdges( model->node, remap );
	model->numEdges = newNumEdges;

	Mem_Free( remap );

	// realloc vertices
	oldVertices = model->vertices;
	model->maxVertices = model->numVertices;
	model->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( model->numVertices * sizeof( cm_vertex_t ), TAG_COLLISION );
	if( oldVertices )
	{
		memcpy( model->vertices, oldVertices, model->numVertices * sizeof( cm_vertex_t ) );
		Mem_Free( oldVertices );
	}

	// realloc edges
	oldEdges = model->edges;
	model->maxEdges = model->numEdges;
	model->edges = ( cm_edge_t* ) Mem_ClearedAlloc( model->numEdges * sizeof( cm_edge_t ), TAG_COLLISION );
	if( oldEdges )
	{
		memcpy( model->edges, oldEdges, model->numEdges * sizeof( cm_edge_t ) );
		Mem_Free( oldEdges );
	}
}

/*
===============================================================================

Polygon ids

OQ-B4: a contact with a model polygon (CONTACT_TRMVERTEX, and CONTACT_TRMEDGE, the position test's trm edge in a polygon)
names it in modelFeature by an id, its index in polygonsById. It was the polygon's address cast to int,
which a 64-bit build truncates. The ids are rebuilt at every load and never stored, so no file changes;
the address hash stands in for an id field, since a bigger cm_polygon_t would change the polygonMemory
that the .cm and .bcm files record.

===============================================================================
*/

//puncho start - OQ-B4
/*
================
CM_PolygonIdKey

The low bits of a polygon address are alignment. A multiply by the golden ratio mixes every address bit into the high
half of the product, and the key is that half, which the hash then masks to its size.
================
*/
static ID_INLINE int CM_PolygonIdKey( const cm_polygon_t* p )
{
	return ( int )( ( ( uint64 )( uintptr_t )p * 0x9E3779B97F4A7C15ULL ) >> 32 );
}

/*
================
idCollisionModelManagerLocal::AllocPolygonIds
================
*/
void idCollisionModelManagerLocal::AllocPolygonIds( cm_model_t* model, int numPolygons )
{
	numPolygons = Max( numPolygons, 1 );
	Mem_Free( model->polygonsById );
	model->polygonsById = ( cm_polygon_t** ) Mem_ClearedAlloc( numPolygons * sizeof( cm_polygon_t* ), TAG_COLLISION );
	model->maxPolygonIds = numPolygons;
	model->numPolygonIds = 0;
	model->polygonIdHash.Clear( idMath::CeilPowerOfTwo( numPolygons ), numPolygons );
}

/*
================
idCollisionModelManagerLocal::AddPolygonId
================
*/
void idCollisionModelManagerLocal::AddPolygonId( cm_model_t* model, cm_polygon_t* p )
{
	if( model->numPolygonIds >= model->maxPolygonIds )
	{
		common->Error( "AddPolygonId: model '%s' has more polygons than its %d ids", model->name.c_str(), model->maxPolygonIds );
	}
	model->polygonsById[ model->numPolygonIds ] = p;
	model->polygonIdHash.Add( CM_PolygonIdKey( p ), model->numPolygonIds );
	model->numPolygonIds++;
}

/*
================
idCollisionModelManagerLocal::NumberPolygons_r

The walk of BuildUniqueLists in WriteBinaryModelToFile: a node's references in list order, then children[0],
then children[1], each polygon numbered where it is first seen. It leaves every checkcount alone, since the
.bcm stores them.
================
*/
void idCollisionModelManagerLocal::NumberPolygons_r( cm_model_t* model, cm_node_t* node )
{
	for( cm_polygonRef_t* pref = node->polygons; pref != NULL; pref = pref->next )
	{
		if( PolygonId( model, pref->p ) == -1 )
		{
			AddPolygonId( model, pref->p );
		}
	}
	if( node->planeType != -1 )
	{
		NumberPolygons_r( model, node->children[0] );
		NumberPolygons_r( model, node->children[1] );
	}
}

/*
================
idCollisionModelManagerLocal::NumberPolygons

For a model whose polygons are final: built (FinishModel) or parsed from a .cm file. A model read from a .bcm
takes each polygon's file index instead, which is the same id.
================
*/
void idCollisionModelManagerLocal::NumberPolygons( cm_model_t* model )
{
	AllocPolygonIds( model, model->numPolygons );
	if( model->node != NULL )
	{
		NumberPolygons_r( model, model->node );
	}
}

/*
================
idCollisionModelManagerLocal::PolygonId

-1 for a polygon the model never numbered.
================
*/
int idCollisionModelManagerLocal::PolygonId( const cm_model_t* model, const cm_polygon_t* p ) const
{
	for( int id = model->polygonIdHash.First( CM_PolygonIdKey( p ) ); id != -1; id = model->polygonIdHash.Next( id ) )
	{
		if( model->polygonsById[ id ] == p )
		{
			return id;
		}
	}
	return -1;
}
//puncho end

/*
================
idCollisionModelManagerLocal::FinishModel
================
*/
void idCollisionModelManagerLocal::FinishModel( cm_model_t* model )
{
	// try to merge polygons
	NextCheckCount();
	MergeTreePolygons( model, model->node );
	// find internal edges (no mesh can ever collide with internal edges)
	NextCheckCount();
	FindInternalEdges( model, model->node );
	// calculate edge normals
	NextCheckCount();
	CalculateEdgeNormals( model, model->node );

	//common->Printf( "%s vertex hash spread is %d\n", model->name.c_str(), cm_vertexHash->GetSpread() );
	//common->Printf( "%s edge hash spread is %d\n", model->name.c_str(), cm_edgeHash->GetSpread() );

	// remove all unused vertices and edges
	OptimizeArrays( model );
	// get model bounds from brush and polygon bounds
	CM_GetNodeBounds( &model->bounds, model->node );
	// get model contents
	model->contents = CM_GetNodeContents( model->node );
	// total memory used by this model
	model->usedMemory = model->numVertices * sizeof( cm_vertex_t ) +
						model->numEdges * sizeof( cm_edge_t ) +
						model->polygonMemory +
						model->brushMemory +
						model->numNodes * sizeof( cm_node_t ) +
						model->numPolygonRefs * sizeof( cm_polygonRef_t ) +
						model->numBrushRefs * sizeof( cm_brushRef_t );

	NumberPolygons( model );	//puncho - OQ-B4: after the merges, when the polygons are final
}

static const byte BCM_VERSION = 100;
static const unsigned int BCM_MAGIC = ( 'B' << 24 ) | ( 'C' << 16 ) | ( 'M' << 16 ) | BCM_VERSION;

static ID_INLINE bool CM_FloatsHaveInfOrNan( const float* values, int count )
{
	for( int i = 0; i < count; i++ )
	{
		if( IEEE_FLT_IS_INF_NAN( values[i] ) )
		{
			return true;
		}
	}
	return false;
}

static ID_INLINE bool CM_ReadExact( idFile* file, void* dst, int byteCount )
{
	if( byteCount == 0 )
	{
		return true;
	}
	return ( byteCount > 0 ) && ( file->Read( dst, byteCount ) == byteCount );
}

static ID_INLINE bool CM_WriteExact( idFile* file, const void* src, int byteCount )
{
	if( byteCount == 0 )
	{
		return true;
	}
	return ( byteCount > 0 ) && ( file->Write( src, byteCount ) == byteCount );
}

// Which materials of a model cache's table give its polygons a back side (CM_HasBackSide). The cache holds the polygons made
// from that, and the render model's time stamp does not move when a .mtr does. 0 when none does, as in a file from before this.
static uint32 CM_BackSideHash( const idList< const idMaterial*, TAG_COLLISION >& materials )
{
	uint32 hash = 0;
	for( int i = 0; i < materials.Num(); i++ )
	{
		if( materials[i] != NULL && CM_HasBackSide( materials[i] ) )
		{
			hash = ( hash ^ ( uint32 )( i + 1 ) ) * 16777619u;
		}
	}
	return hash;
}

static const uint32 CM_SOURCE_MATERIALS_MAGIC = ( 'M' << 24 ) | ( 'S' << 16 ) | ( 'M' << 8 ) | 'C';	// "CMSM" in the file
static const uint32 CM_MAX_SOURCE_MATERIALS = 65536;

// What LoadRenderModel chooses and shapes a model's polygons by, over the materials of all its surfaces
static uint32 CM_SourceMaterialsHash( const idList< const idMaterial*, TAG_COLLISION >& materials )
{
	uint32 hash = 2166136261u;
	for( int i = 0; i < materials.Num(); i++ )
	{
		hash = ( hash ^ ( uint32 )( materials[i]->GetContentFlags() & CONTENTS_REMOVE_UTIL ) ) * 16777619u;
		hash = ( hash ^ ( ( materials[i]->GetSurfaceFlags() & SURF_COLLISION ) != 0 ? 2u : 0u ) ^ ( CM_HasBackSide( materials[i] ) ? 1u : 0u ) ) * 16777619u;
	}
	return hash;
}

// The materials of every surface of a .bcmodel's source, after the model, where older builds do not read: the model's own table
// lacks the surfaces that were left out, so it cannot tell that one of them would collide now
static bool CM_WriteSourceMaterials( idFile* file, const idRenderModel* source )
{
	idList< const idMaterial*, TAG_COLLISION > materials;
	for( int i = 0; i < source->NumSurfaces(); i++ )
	{
		materials.AddUnique( source->Surface( i )->shader );
	}
	uint32 head[3] = { CM_SOURCE_MATERIALS_MAGIC, CM_SourceMaterialsHash( materials ), ( uint32 )materials.Num() };
	idSwap::LittleArray( head, 3 );
	bool written = CM_WriteExact( file, head, sizeof( head ) );
	for( int i = 0; i < materials.Num(); i++ )
	{
		const char* name = materials[i]->GetName();
		const uint32 length = ( uint32 )idStr::Length( name );
		uint32 leLength = length;
		idSwap::Little( leLength );
		written = written && CM_WriteExact( file, &leLength, sizeof( leLength ) ) && CM_WriteExact( file, name, ( int )length );
	}
	return written;
}

// false as well for a file from before the list, which is made again once
static bool CM_SourceMaterialsAreSame( idFile* file )
{
	uint32 head[3];
	if( !CM_ReadExact( file, head, sizeof( head ) ) )
	{
		return false;
	}
	idSwap::LittleArray( head, 3 );
	if( head[0] != CM_SOURCE_MATERIALS_MAGIC || head[2] > CM_MAX_SOURCE_MATERIALS )
	{
		return false;
	}
	idList< const idMaterial*, TAG_COLLISION > materials;
	for( uint32 i = 0; i < head[2]; i++ )
	{
		uint32 length = 0;
		char name[CMBM_MAX_NAME_LEN + 1];
		if( !CM_ReadExact( file, &length, sizeof( length ) ) )
		{
			return false;
		}
		idSwap::Little( length );
		if( length > ( uint32 )CMBM_MAX_NAME_LEN || !CM_ReadExact( file, name, ( int )length ) )
		{
			return false;
		}
		name[length] = '\0';
		materials.Append( declManager->FindMaterial( name ) );
	}
	return CM_SourceMaterialsHash( materials ) == head[1];
}

static ID_INLINE void CM_SwapModelHeaderLittle( cmbmModelHeader_t& hdr )
{
	idSwap::Little( hdr.version );
	idSwap::Little( hdr.sourceTimeStamp );
	idSwap::LittleArray( ( uint32* )&hdr.bounds[0], 24 );
}

template< typename T >
static bool CM_ReadTable32( idFile* file, idList< T, TAG_COLLISION >& out, uint32 count )
{
	compile_time_assert( ( sizeof( T ) % sizeof( uint32 ) ) == 0 );
	if( count == 0 )
	{
		out.Clear();
		return true;
	}
	out.SetNum( ( int )count );
	const int bytes = ( int )( ( size_t )count * sizeof( T ) );
	if( file->Read( out.Ptr(), bytes ) != bytes )
	{
		return false;
	}
	idSwap::LittleArray( ( uint32* )out.Ptr(), bytes / ( int )sizeof( uint32 ) );
	return true;
}

template< typename T >
static bool CM_WriteTable32( idFile* file, idList< T, TAG_COLLISION >& table )
{
	compile_time_assert( ( sizeof( T ) % sizeof( uint32 ) ) == 0 );
	const int bytes = table.Num() * ( int )sizeof( T );
	if( bytes == 0 )
	{
		return true;
	}
	idSwap::LittleArray( ( uint32* )table.Ptr(), bytes / ( int )sizeof( uint32 ) );
	return file->Write( table.Ptr(), bytes ) == bytes;
}

bool CM_ReadStringV100( idFile* file, idStr& out, int maxLen )
{
	int len = 0;
	const int avail = ( file != NULL ) ? ( file->Length() - file->Tell() ) : 0;
	if( avail < ( int )sizeof( len ) || file->ReadInt( len ) != ( int )sizeof( len ) || len < 0 || len > maxLen || len > avail - ( int )sizeof( len ) )
	{
		return false;
	}
	out.Fill( ' ', len );
	return ( len == 0 ) || ( file->Read( &out[0], len ) == len );
}

cmFileKind_t CM_SniffCollisionFile( idFile* file, const char* label, bool warnOnInvalid )
{
	const char* name = ( label != NULL && label[0] != '\0' ) ? label : ( file != NULL ? file->GetName() : "<null>" );
	if( file == NULL )
	{
		return CM_KIND_INVALID;
	}
	const int startPos = file->Tell();
	const int fileLen = file->Length();
	if( startPos < 0 || fileLen <= startPos )
	{
		if( warnOnInvalid )
		{
			common->Warning( "%s: empty collision file", name );
		}
		return CM_KIND_INVALID;
	}
	const int avail = fileLen - startPos;
	if( avail < 4 )
	{
		if( warnOnInvalid )
		{
			common->Warning( "%s: truncated collision file (%d bytes)", name, avail );
		}
		return CM_KIND_INVALID;
	}

	unsigned char peek[32];
	const int peekLen = Min( avail, ( int )sizeof( peek ) );
	const int got = file->Read( peek, peekLen );
	file->Seek( startPos, FS_SEEK_SET );
	if( got != peekLen )
	{
		if( warnOnInvalid )
		{
			common->Warning( "%s: failed reading collision file header", name );
		}
		return CM_KIND_INVALID;
	}

	if( memcmp( peek, "CMBF", 4 ) == 0 )
	{
		return CM_KIND_CMBF;
	}
	if( memcmp( peek, "CMBM", 4 ) == 0 )
	{
		return CM_KIND_CMBM;
	}

	const uint32 beWord = ( ( uint32 )peek[0] << 24 ) | ( ( uint32 )peek[1] << 16 ) | ( ( uint32 )peek[2] << 8 ) | ( uint32 )peek[3];
	if( beWord == BCM_MAGIC )
	{
		return CM_KIND_BCMODEL_V100;
	}

	// every binary header has a zero byte here; comments and white space may stand before the text's "CM", so its parser looks for that
	if( memchr( peek, '\0', ( size_t )peekLen ) == NULL )
	{
		return CM_KIND_TEXT_CM;
	}

	if( avail >= 26 && beWord >= 1u && beWord <= ( uint32 )CM_MODEL_MAX_NORMAL )
	{
		const uint32 nameLen = ( uint32 )peek[4] | ( ( uint32 )peek[5] << 8 ) | ( ( uint32 )peek[6] << 16 ) | ( ( uint32 )peek[7] << 24 );
		if( nameLen <= CMBM_MAX_NAME_LEN && ( int )nameLen <= avail - 26 )
		{
			return CM_KIND_BCM_V100;
		}
	}

	if( warnOnInvalid )
	{
		common->Warning( "%s: unrecognized collision file header", name );
	}
	return CM_KIND_INVALID;
}

struct cmV100Reader_t
{
	idFile*	file;
	bool	ok;

	explicit cmV100Reader_t( idFile* f ) : file( f ), ok( f != NULL ) {}

	template< typename T >
	void Big( T& v )
	{
		if( ok && file->ReadBig( v ) != sizeof( v ) )
		{
			ok = false;
		}
	}

	template< typename T >
	void BigArray( T* dst, int count )
	{
		if( ok && count > 0 && file->ReadBigArray( dst, count ) != ( size_t )count * sizeof( T ) )
		{
			ok = false;
		}
	}

	void Str( idStr& out, int maxLen )
	{
		if( ok && !CM_ReadStringV100( file, out, maxLen ) )
		{
			ok = false;
		}
	}
};

/*
================
idCollisionModelManagerLocal::LoadBinaryModelFromFile_V100

Kept solely for reading legacy version 100 .bcm and .bcmodel entries inside stock .resources archives.
================
*/
cm_model_t* idCollisionModelManagerLocal::LoadBinaryModelFromFile_V100( idFile* file, ID_TIME_T sourceTimeStamp )
{
	if( file == NULL || file->Length() - file->Tell() < ( int )( sizeof( unsigned int ) + sizeof( ID_TIME_T ) ) )
	{
		return NULL;
	}
	cmV100Reader_t r( file );
	unsigned int magic = 0;
	ID_TIME_T storedTimeStamp = FILE_NOT_FOUND_TIMESTAMP;
	r.Big( magic );
	r.Big( storedTimeStamp );
	if( !r.ok || magic != BCM_MAGIC )
	{
		return NULL;
	}

	// RB: source might be from .resources, so we ignore the time stamp and assume a release build
	// A source with a time stamp is a file of its own: the cache beside it is an older build's, not a stock archive's, and does not
	// say which materials had a back side (CM_BackSideHash), so it is made again once, whatever time stamp it holds
	if( !fileSystem->InProductionMode() && ( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP ) && ( sourceTimeStamp != 0 ) )
	{
		return NULL;
	}
	// RB end

	idStr modelName;
	idBounds bounds;
	int contents = 0;
	bool isConvex = false;
	int numVertices = 0, numEdges = 0, diskNumPolygons = 0, diskNumBrushes = 0;
	int numNodes = 0, numBrushRefs = 0, numPolygonRefs = 0;
	int numInternalEdges = 0, numSharpEdges = 0, numRemovedPolys = 0, numMergedPolys = 0;

	r.Str( modelName, ( int )CMBM_MAX_NAME_LEN );
	r.Big( bounds );
	r.Big( contents );
	r.Big( isConvex );
	r.Big( numVertices );
	r.Big( numEdges );
	r.Big( diskNumPolygons );
	r.Big( diskNumBrushes );
	r.Big( numNodes );
	r.Big( numBrushRefs );
	r.Big( numPolygonRefs );
	r.Big( numInternalEdges );
	r.Big( numSharpEdges );
	r.Big( numRemovedPolys );
	r.Big( numMergedPolys );
	if( !r.ok ||
		numVertices < 0 || ( uint32 )numVertices > CMBM_MAX_VERTICES ||
		numEdges < 0 || ( uint32 )numEdges > CMBM_MAX_EDGES ||
		diskNumPolygons < 0 || ( uint32 )diskNumPolygons > CMBM_MAX_POLYGONS ||
		diskNumBrushes < 0 || ( uint32 )diskNumBrushes > CMBM_MAX_BRUSHES ||
		numNodes < 0 || ( uint32 )numNodes > CMBM_MAX_NODES ||
		numBrushRefs < 0 || ( uint32 )numBrushRefs > CMBM_MAX_REFS ||
		numPolygonRefs < 0 || ( uint32 )numPolygonRefs > CMBM_MAX_REFS )
	{
		common->Warning( "BCM v100 %s: invalid or truncated model header", file->GetName() );
		return NULL;
	}

	const uint64 left = ( uint64 )Max( 0, file->Length() - file->Tell() );
	if( 24ULL * ( uint64 )numVertices + 36ULL * ( uint64 )numEdges + 56ULL * ( uint64 )diskNumPolygons +
		44ULL * ( uint64 )diskNumBrushes + 16ULL * ( uint64 )numNodes +
		4ULL * ( uint64 )numPolygonRefs + 4ULL * ( uint64 )numBrushRefs > left )
	{
		common->Warning( "BCM v100 %s: model counts exceed remaining file bytes", file->GetName() );
		return NULL;
	}

	cm_model_t* model = AllocModel();
	auto fail = [&]( const char* reason ) -> cm_model_t*
	{
		common->Warning( "BCM v100 %s: %s", file->GetName(), reason );
		FreeModel( model );
		return NULL;
	};

	model->name = modelName;
	model->bounds = bounds;
	model->contents = contents;
	model->isConvex = isConvex;
	model->numVertices = numVertices;
	model->numEdges = numEdges;
	model->numNodes = numNodes;
	model->numBrushRefs = numBrushRefs;
	model->numPolygonRefs = numPolygonRefs;
	model->numInternalEdges = numInternalEdges;
	model->numSharpEdges = numSharpEdges;
	model->numRemovedPolys = numRemovedPolys;
	model->numMergedPolys = numMergedPolys;

	model->maxVertices = model->numVertices;
	if( model->maxVertices > 0 )
	{
		model->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( ( size_t )model->maxVertices * sizeof( cm_vertex_t ), TAG_COLLISION );
	}
	for( int i = 0; i < model->numVertices && r.ok; i++ )
	{
		unsigned int s0 = 0, s1 = 0, s2 = 0;
		r.Big( model->vertices[i].p );
		r.Big( s0 );
		r.Big( s1 );
		r.Big( s2 );
	}
	if( !r.ok )
	{
		return fail( "truncated vertex table" );
	}

	model->maxEdges = model->numEdges;
	if( model->maxEdges > 0 )
	{
		model->edges = ( cm_edge_t* ) Mem_ClearedAlloc( ( size_t )model->maxEdges * sizeof( cm_edge_t ), TAG_COLLISION );
	}
	for( int i = 0; i < model->numEdges && r.ok; i++ )
	{
		unsigned int s0 = 0, s1 = 0, s2 = 0;
		r.Big( s0 );
		r.Big( model->edges[i].internal );
		r.Big( model->edges[i].numUsers );
		r.Big( s1 );
		r.Big( s2 );
		r.Big( model->edges[i].vertexNum[0] );
		r.Big( model->edges[i].vertexNum[1] );
		r.Big( model->edges[i].normal );
		if( r.ok )
		{
			const bool dummyOk = ( i == 0 && model->numVertices == 0 && model->edges[i].vertexNum[0] == 0 && model->edges[i].vertexNum[1] == 0 );
			if( !dummyOk && ( model->edges[i].vertexNum[0] < 0 || model->edges[i].vertexNum[0] >= model->numVertices ||
							  model->edges[i].vertexNum[1] < 0 || model->edges[i].vertexNum[1] >= model->numVertices ) )
			{
				return fail( "edge vertex index out of range" );
			}
		}
	}
	if( !r.ok )
	{
		return fail( "truncated edge table" );
	}

	int diskPolygonMemory = 0;
	r.Big( diskPolygonMemory );
	const uint64 leftAfterPolyMem = ( uint64 )Max( 0, file->Length() - file->Tell() );
	if( !r.ok || diskPolygonMemory < 0 || ( uint64 )diskPolygonMemory > leftAfterPolyMem + 8ULL * ( uint64 )diskNumPolygons )
	{
		return fail( "invalid polygonMemory" );
	}
	const uint64 polyBlockBytes64 = ( uint64 )diskPolygonMemory + ( uint64 )diskNumPolygons * ( uint64 )( ( sizeof( idMaterial* ) - sizeof( int ) ) + alignof( cm_polygon_t ) );
	if( polyBlockBytes64 > ( uint64 )( INT32_MAX - ( int )sizeof( cm_polygonBlock_t ) ) )
	{
		return fail( "polygonMemory overflow" );
	}
	model->polygonBlock = ( cm_polygonBlock_t* ) Mem_ClearedAlloc( sizeof( cm_polygonBlock_t ) + ( size_t )polyBlockBytes64, TAG_COLLISION );
	model->polygonBlock->bytesRemaining = ( int )polyBlockBytes64;
	model->polygonBlock->next = ( ( byte* ) model->polygonBlock ) + sizeof( cm_polygonBlock_t );

	int diskBrushMemory = 0;
	r.Big( diskBrushMemory );
	const uint64 leftAfterBrushMem = ( uint64 )Max( 0, file->Length() - file->Tell() );
	if( !r.ok || diskBrushMemory < 0 || ( uint64 )diskBrushMemory > leftAfterBrushMem + 8ULL * ( uint64 )diskNumBrushes )
	{
		return fail( "invalid brushMemory" );
	}
	const uint64 brushBlockBytes64 = ( uint64 )diskBrushMemory + ( uint64 )diskNumBrushes * ( uint64 )( ( sizeof( idMaterial* ) - sizeof( int ) ) + alignof( cm_brush_t ) );
	if( brushBlockBytes64 > ( uint64 )( INT32_MAX - ( int )sizeof( cm_brushBlock_t ) ) )
	{
		return fail( "brushMemory overflow" );
	}
	model->brushBlock = ( cm_brushBlock_t* ) Mem_ClearedAlloc( sizeof( cm_brushBlock_t ) + ( size_t )brushBlockBytes64, TAG_COLLISION );
	model->brushBlock->bytesRemaining = ( int )brushBlockBytes64;
	model->brushBlock->next = ( ( byte* ) model->brushBlock ) + sizeof( cm_brushBlock_t );

	int numMaterials = 0;
	r.Big( numMaterials );
	if( !r.ok || numMaterials < 0 || numMaterials > diskNumPolygons + diskNumBrushes ||
		( uint64 )numMaterials * 4ULL > ( uint64 )Max( 0, file->Length() - file->Tell() ) )
	{
		return fail( "invalid numMaterials" );
	}

	idStrList materialNames;
	materialNames.SetNum( numMaterials );
	for( int i = 0; i < numMaterials && r.ok; i++ )
	{
		r.Str( materialNames[i], MAX_STRING_CHARS - 1 );
	}
	if( !r.ok )
	{
		return fail( "invalid material table" );
	}

	model->numPolygons = 0;
	model->polygonMemory = 0;
	model->numBrushes = 0;
	model->brushMemory = 0;

	idList< cm_polygon_t*, TAG_COLLISION > polys;
	idList< cm_brush_t*, TAG_COLLISION > brushes;
	idList< int, TAG_COLLISION > polyMaterials;
	idList< int, TAG_COLLISION > brushMaterials;
	polys.SetNum( diskNumPolygons );
	brushes.SetNum( diskNumBrushes );
	polyMaterials.SetNum( diskNumPolygons );
	brushMaterials.SetNum( diskNumBrushes );
	for( int i = 0; i < polys.Num(); i++ )
	{
		int polyNumEdges = 0;
		unsigned int scratchCheck = 0;
		polyMaterials[i] = -1;
		r.Big( polyMaterials[i] );
		r.Big( polyNumEdges );
		if( !r.ok || polyMaterials[i] < -1 || polyMaterials[i] >= numMaterials )
		{
			return fail( "invalid polygon header" );
		}
		if( polyNumEdges < CM_MIN_POLYGON_EDGES || polyNumEdges > CM_MAX_POLYGON_EDGES )
		{
			numPolygonsRefused++;
			return fail( "polygon edge count out of range" );
		}
		// outside the block only the tree would free it, and a refused file has no whole tree
		if( CM_PolygonByteSize( polyNumEdges ) > model->polygonBlock->bytesRemaining )
		{
			return fail( "polygonMemory too small for the polygons" );
		}
		polys[i] = AllocPolygon( model, polyNumEdges );
		polys[i]->numEdges = polyNumEdges;
		r.Big( polys[i]->bounds );
		r.Big( scratchCheck );
		r.Big( polys[i]->contents );
		r.Big( polys[i]->plane );
		r.BigArray( polys[i]->edges, polyNumEdges );
		if( !r.ok )
		{
			return fail( "truncated polygon payload" );
		}
		polys[i]->checkcount = 0;
		for( int e = 0; e < polyNumEdges; e++ )
		{
			const int edgeNum = polys[i]->edges[e];
			if( edgeNum == 0 || edgeNum == INT32_MIN || abs( edgeNum ) >= model->numEdges )
			{
				return fail( "polygon edge index out of range" );
			}
		}
	}

	for( int i = 0; i < brushes.Num(); i++ )
	{
		int numPlanes = 0;
		unsigned int scratchCheck = 0;
		brushMaterials[i] = -1;
		r.Big( brushMaterials[i] );
		r.Big( numPlanes );
		if( !r.ok || brushMaterials[i] < -1 || brushMaterials[i] >= numMaterials || numPlanes < 1 || ( uint32 )numPlanes > CMBM_MAX_BRUSH_PLANES )
		{
			return fail( "invalid brush header" );
		}
		if( CM_BrushByteSize( numPlanes ) > model->brushBlock->bytesRemaining )
		{
			return fail( "brushMemory too small for the brushes" );
		}
		brushes[i] = AllocBrush( model, numPlanes );
		brushes[i]->numPlanes = numPlanes;
		r.Big( scratchCheck );
		r.Big( brushes[i]->bounds );
		r.Big( brushes[i]->contents );
		r.Big( brushes[i]->primitiveNum );
		r.BigArray( brushes[i]->planes, numPlanes );
		if( !r.ok )
		{
			return fail( "truncated brush payload" );
		}
		brushes[i]->checkcount = 0;
	}

	struct v100NodeSlot_t
	{
		cm_node_t**	link;
		cm_node_t*	parent;
		int			depth;
	};
	const int nodeBlockCapacity = Max( 1, model->numNodes + 1 );
	idList< v100NodeSlot_t, TAG_COLLISION > stack;
	v100NodeSlot_t rootSlot = { &model->node, NULL, 0 };
	stack.Append( rootSlot );
	int parsedNodes = 0;
	uint32 parsedPolyRefs = 0, parsedBrushRefs = 0;
	while( stack.Num() > 0 )
	{
		const v100NodeSlot_t slot = stack[ stack.Num() - 1 ];
		stack.SetNum( stack.Num() - 1 );
		if( ( uint32 )parsedNodes >= CMBM_MAX_NODES || slot.depth > CMBM_MAX_TREE_DEPTH )
		{
			return fail( "node tree exceeds count or depth limit" );
		}
		cm_node_t* node = AllocNode( model, nodeBlockCapacity );
		node->planeType = -1;
		node->planeDist = 0.0f;
		node->parent = slot.parent;
		node->polygons = NULL;
		node->brushes = NULL;
		node->children[0] = NULL;
		node->children[1] = NULL;
		*slot.link = node;
		parsedNodes++;

		int planeType = -1;
		float planeDist = 0.0f;
		r.Big( planeType );
		r.Big( planeDist );
		if( !r.ok || ( planeType != -1 && ( planeType < 0 || planeType >= 3 ) ) || IEEE_FLT_IS_INF_NAN( planeDist ) )
		{
			return fail( "invalid or truncated node tree" );
		}
		node->planeType = planeType;
		node->planeDist = planeDist;

		int refIdx = -1;
		//puncho start - P2b.7.0: preserve written head-to-tail order
		cm_polygonRef_t** polygonTail = &node->polygons;
		while( true )
		{
			r.Big( refIdx );
			if( !r.ok )
			{
				return fail( "truncated node polygon refs" );
			}
			if( refIdx < 0 )
			{
				break;
			}
			if( refIdx >= polys.Num() || ++parsedPolyRefs > CMBM_MAX_REFS )
			{
				return fail( "node polygon ref out of range" );
			}
			cm_polygonRef_t* pref = AllocPolygonReference( model, Max( 1, model->numPolygonRefs ) );
			pref->p = polys[refIdx];
			pref->next = NULL;
			*polygonTail = pref;
			polygonTail = &pref->next;
		}
		cm_brushRef_t** brushTail = &node->brushes;
		while( true )
		{
			r.Big( refIdx );
			if( !r.ok )
			{
				return fail( "truncated node brush refs" );
			}
			if( refIdx < 0 )
			{
				break;
			}
			if( refIdx >= brushes.Num() || ++parsedBrushRefs > CMBM_MAX_REFS )
			{
				return fail( "node brush ref out of range" );
			}
			cm_brushRef_t* bref = AllocBrushReference( model, Max( 1, model->numBrushRefs ) );
			bref->b = brushes[refIdx];
			bref->next = NULL;
			*brushTail = bref;
			brushTail = &bref->next;
		}
		//puncho end
		if( node->planeType != -1 )
		{
			v100NodeSlot_t child1 = { &node->children[1], node, slot.depth + 1 };
			v100NodeSlot_t child0 = { &node->children[0], node, slot.depth + 1 };
			stack.Append( child1 );
			stack.Append( child0 );
		}
	}

	// looked up only now: a name that is not found becomes a default material for good, and a refused model shall leave none
	idList< const idMaterial*, TAG_COLLISION > materials;
	materials.SetNum( numMaterials );
	for( int i = 0; i < numMaterials; i++ )
	{
		materials[i] = !materialNames[i].IsEmpty() ? declManager->FindMaterial( materialNames[i] ) : NULL;
	}
	for( int i = 0; i < polys.Num(); i++ )
	{
		polys[i]->material = ( polyMaterials[i] >= 0 ) ? materials[ polyMaterials[i] ] : NULL;
	}
	for( int i = 0; i < brushes.Num(); i++ )
	{
		brushes[i]->material = ( brushMaterials[i] >= 0 ) ? materials[ brushMaterials[i] ] : NULL;
	}

	//puncho start - OQ-B4: file index equals polygon id
	AllocPolygonIds( model, polys.Num() );
	for( int i = 0; i < polys.Num(); i++ )
	{
		AddPolygonId( model, polys[i] );
	}
	//puncho end

	assert( model->polygonBlock->bytesRemaining >= 0 );
	assert( model->brushBlock->bytesRemaining >= 0 );

	model->usedMemory = model->numVertices * sizeof( cm_vertex_t ) +
						model->numEdges * sizeof( cm_edge_t ) +
						model->polygonMemory +
						model->brushMemory +
						model->numNodes * sizeof( cm_node_t ) +
						model->numPolygonRefs * sizeof( cm_polygonRef_t ) +
						model->numBrushRefs * sizeof( cm_brushRef_t );
	return model;
}

static cm_model_t* CM_RefuseV2( const char* label, const char* modelName, const char* fmt, ... )
{
	char msg[512];
	va_list args;
	va_start( args, fmt );
	idStr::vsnPrintf( msg, sizeof( msg ), fmt, args );
	va_end( args );
	if( modelName != NULL && modelName[0] != '\0' )
	{
		common->Warning( "CMBM %s (model '%s'): %s", label, modelName, msg );
	}
	else
	{
		common->Warning( "CMBM %s: %s", label, msg );
	}
	return NULL;
}

/*
================
idCollisionModelManagerLocal::ReadBinaryModelV2

Reads and validates a CMBM v2 collision model record before allocating cm_model_t, leaving no partial state on failure.
================
*/
cm_model_t* idCollisionModelManagerLocal::ReadBinaryModelV2( idFile* file, const char* debugName, ID_TIME_T sourceTimeStamp, bool checkTimeStamp, bool silentTimeStampMiss, idList< const idMaterial*, TAG_COLLISION >* changedMaterials )
{
	const char* label = ( debugName != NULL && debugName[0] != '\0' ) ? debugName : ( file != NULL ? file->GetName() : "<memory>" );
	if( file == NULL )
	{
		return NULL;
	}
	const int fileLen = file->Length();
	const int startPos = file->Tell();
	if( fileLen < 0 || startPos < 0 || startPos > fileLen || ( fileLen - startPos ) < ( int )sizeof( cmbmModelHeader_t ) )
	{
		return CM_RefuseV2( label, NULL, "truncated model header (%d bytes remaining)", ( fileLen >= startPos && startPos >= 0 ) ? ( fileLen - startPos ) : 0 );
	}

	cmbmModelHeader_t hdr;
	if( !CM_ReadExact( file, &hdr, sizeof( hdr ) ) )
	{
		return CM_RefuseV2( label, NULL, "failed reading model header" );
	}
	CM_SwapModelHeaderLittle( hdr );

	if( memcmp( hdr.magic, "CMBM", 4 ) != 0 )
	{
		return CM_RefuseV2( label, NULL, "invalid model magic" );
	}
	if( hdr.version != CMBM_VERSION )
	{
		return CM_RefuseV2( label, NULL, "unsupported model version %u (expected %u)", hdr.version, CMBM_VERSION );
	}
	if( ( hdr.flags & ~CMBM_FLAG_IS_CONVEX ) != 0 )
	{
		return CM_RefuseV2( label, NULL, "unknown model flags (0x%x)", hdr.flags );
	}
	const bool checkSource = checkTimeStamp && !fileSystem->InProductionMode() &&
		( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP ) && ( sourceTimeStamp != 0 );
	if( checkSource && ( int64 )sourceTimeStamp != hdr.sourceTimeStamp )
	{
		if( !silentTimeStampMiss )
		{
			common->Printf( "%s is out of date\n", label );
		}
		return NULL;
	}
	if( CM_FloatsHaveInfOrNan( hdr.bounds, 6 ) ||
		hdr.bounds[0] > hdr.bounds[3] || hdr.bounds[1] > hdr.bounds[4] || hdr.bounds[2] > hdr.bounds[5] )
	{
		return CM_RefuseV2( label, NULL, "invalid model bounds" );
	}
	if( hdr.nameLen > CMBM_MAX_NAME_LEN ||
		hdr.numVertices > CMBM_MAX_VERTICES ||
		hdr.numEdges > CMBM_MAX_EDGES ||
		hdr.numPolygons > CMBM_MAX_POLYGONS ||
		hdr.totalPolyEdges > CMBM_MAX_TOTAL_POLY_EDGES ||
		hdr.numBrushes > CMBM_MAX_BRUSHES ||
		hdr.numMaterials > hdr.numPolygons + hdr.numBrushes ||
		hdr.totalBrushPlanes > CMBM_MAX_TOTAL_BRUSH_PLANES ||
		hdr.numNodes == 0 || ( hdr.numNodes & 1u ) == 0 || hdr.numNodes > CMBM_MAX_NODES ||
		hdr.numPolygonRefs > CMBM_MAX_REFS ||
		hdr.numBrushRefs > CMBM_MAX_REFS ||
		( uint64 )hdr.totalPolyEdges < ( uint64 )hdr.numPolygons * ( uint64 )CM_MIN_POLYGON_EDGES ||
		( uint64 )hdr.totalPolyEdges > ( uint64 )hdr.numPolygons * ( uint64 )CM_MAX_POLYGON_EDGES ||
		( hdr.numBrushes == 0 && hdr.totalBrushPlanes != 0 ) ||
		( hdr.numBrushes > 0 && hdr.totalBrushPlanes < hdr.numBrushes ) ||
		( hdr.numPolygons == 0 && hdr.numPolygonRefs != 0 ) ||
		( hdr.numBrushes == 0 && hdr.numBrushRefs != 0 ) )
	{
		return CM_RefuseV2( label, NULL, "corrupt or inconsistent header counts" );
	}

	const uint64 availAfterHdr = ( uint64 )( fileLen - file->Tell() );
	const uint64 minPayloadBytes =
		( uint64 )hdr.nameLen +
		sizeof( uint32 ) + ( ( uint64 )hdr.numMaterials + 1ULL ) * sizeof( uint32 ) +
		( uint64 )hdr.numVertices * sizeof( cmDiskVertex_t ) +
		( uint64 )hdr.numEdges * sizeof( cmDiskEdge_t ) +
		( uint64 )hdr.numPolygons * sizeof( cmDiskPolygon_t ) +
		( uint64 )hdr.totalPolyEdges * sizeof( int32 ) +
		( uint64 )hdr.numBrushes * sizeof( cmDiskBrush_t ) +
		( uint64 )hdr.totalBrushPlanes * 4ULL * sizeof( float ) +
		( uint64 )hdr.numNodes * sizeof( cmDiskNode_t ) +
		( uint64 )hdr.numPolygonRefs * sizeof( int32 ) +
		( uint64 )hdr.numBrushRefs * sizeof( int32 );
	if( minPayloadBytes > availAfterHdr )
	{
		return CM_RefuseV2( label, NULL, "truncated model payload (need %llu, have %llu)", ( unsigned long long )minPayloadBytes, ( unsigned long long )availAfterHdr );
	}

	idStr modelName;
	if( hdr.nameLen > 0 )
	{
		idList< char, TAG_COLLISION > nameBuf;
		nameBuf.SetNum( ( int )hdr.nameLen );
		if( !CM_ReadExact( file, nameBuf.Ptr(), ( int )hdr.nameLen ) || memchr( nameBuf.Ptr(), '\0', ( size_t )hdr.nameLen ) != NULL )
		{
			return CM_RefuseV2( label, NULL, "invalid model name" );
		}
		modelName.Append( nameBuf.Ptr(), ( int )hdr.nameLen );
	}
	const char* mname = modelName.c_str();

	uint32 totalStringBytes = 0;
	if( !CM_ReadExact( file, &totalStringBytes, sizeof( totalStringBytes ) ) )
	{
		return CM_RefuseV2( label, mname, "failed reading material string table size" );
	}
	idSwap::Little( totalStringBytes );
	if( totalStringBytes > CMBM_MAX_STRING_BYTES || ( minPayloadBytes + ( uint64 )totalStringBytes ) > availAfterHdr )
	{
		return CM_RefuseV2( label, mname, "material string blob truncated or oversized (%u bytes)", totalStringBytes );
	}

	idList< uint32, TAG_COLLISION > matOffsets;
	if( !CM_ReadTable32( file, matOffsets, hdr.numMaterials + 1u ) )
	{
		return CM_RefuseV2( label, mname, "failed reading material offsets" );
	}
	idList< char, TAG_COLLISION > matBlob;
	if( totalStringBytes > 0 )
	{
		matBlob.SetNum( ( int )totalStringBytes );
		if( !CM_ReadExact( file, matBlob.Ptr(), ( int )totalStringBytes ) )
		{
			return CM_RefuseV2( label, mname, "failed reading material string blob" );
		}
	}
	if( matOffsets[0] != 0 || matOffsets[ ( int )hdr.numMaterials ] != totalStringBytes )
	{
		return CM_RefuseV2( label, mname, "corrupt material offset table bounds" );
	}

	for( uint32 m = 0; m < hdr.numMaterials; m++ )
	{
		const uint32 startOff = matOffsets[ ( int )m ];
		const uint32 endOff = matOffsets[ ( int )m + 1 ];
		if( startOff > endOff || endOff > totalStringBytes || endOff - startOff >= MAX_STRING_CHARS )
		{
			return CM_RefuseV2( label, mname, "corrupt material %u offset [%u..%u)", m, startOff, endOff );
		}
		if( endOff > startOff && memchr( matBlob.Ptr() + startOff, '\0', ( size_t )( endOff - startOff ) ) != NULL )
		{
			return CM_RefuseV2( label, mname, "embedded NUL in material %u name", m );
		}
	}

	idList< cmDiskVertex_t, TAG_COLLISION > diskVerts;
	idList< cmDiskEdge_t, TAG_COLLISION > diskEdges;
	idList< cmDiskPolygon_t, TAG_COLLISION > diskPolys;
	idList< int32, TAG_COLLISION > polyEdges;
	idList< cmDiskBrush_t, TAG_COLLISION > diskBrushes;
	idList< float, TAG_COLLISION > brushPlanes;
	idList< cmDiskNode_t, TAG_COLLISION > diskNodes;
	idList< int32, TAG_COLLISION > nodePolyRefs;
	idList< int32, TAG_COLLISION > nodeBrushRefs;

	if( !CM_ReadTable32( file, diskVerts, hdr.numVertices ) ||
		!CM_ReadTable32( file, diskEdges, hdr.numEdges ) ||
		!CM_ReadTable32( file, diskPolys, hdr.numPolygons ) ||
		!CM_ReadTable32( file, polyEdges, hdr.totalPolyEdges ) ||
		!CM_ReadTable32( file, diskBrushes, hdr.numBrushes ) ||
		!CM_ReadTable32( file, brushPlanes, hdr.totalBrushPlanes * 4u ) ||
		!CM_ReadTable32( file, diskNodes, hdr.numNodes ) ||
		!CM_ReadTable32( file, nodePolyRefs, hdr.numPolygonRefs ) ||
		!CM_ReadTable32( file, nodeBrushRefs, hdr.numBrushRefs ) )
	{
		return CM_RefuseV2( label, mname, "truncated payload table" );
	}

	for( int i = 0; i < diskVerts.Num(); i++ )
	{
		if( CM_FloatsHaveInfOrNan( diskVerts[i].p, 3 ) )
		{
			return CM_RefuseV2( label, mname, "non-finite vertex %d", i );
		}
	}

	for( uint32 i = 0; i < hdr.numEdges; i++ )
	{
		const cmDiskEdge_t& de = diskEdges[ ( int )i ];
		if( CM_FloatsHaveInfOrNan( de.normal, 3 ) )
		{
			return CM_RefuseV2( label, mname, "non-finite edge %u normal", i );
		}
		const bool dummyOk = ( i == 0 && hdr.numVertices == 0 && de.vertexNum[0] == 0 && de.vertexNum[1] == 0 );
		if( !dummyOk && ( de.vertexNum[0] < 0 || ( uint32 )de.vertexNum[0] >= hdr.numVertices ||
						  de.vertexNum[1] < 0 || ( uint32 )de.vertexNum[1] >= hdr.numVertices ) )
		{
			return CM_RefuseV2( label, mname, "edge %u vertex index (%d, %d) out of range", i, de.vertexNum[0], de.vertexNum[1] );
		}
	}

	uint64 totalAlignedPolyBytes = 0;
	uint64 edgeSum = 0;
	for( uint32 i = 0; i < hdr.numPolygons; i++ )
	{
		const cmDiskPolygon_t& dp = diskPolys[ ( int )i ];
		if( dp.materialIndex < -1 || ( dp.materialIndex >= 0 && ( uint32 )dp.materialIndex >= hdr.numMaterials ) )
		{
			return CM_RefuseV2( label, mname, "polygon %u materialIndex %d out of range", i, dp.materialIndex );
		}
		if( dp.numEdges < CM_MIN_POLYGON_EDGES || dp.numEdges > CM_MAX_POLYGON_EDGES )
		{
			numPolygonsRefused++;
			return CM_RefuseV2( label, mname, "polygon %u has %u edges (valid %d..%d)", i, dp.numEdges, CM_MIN_POLYGON_EDGES, CM_MAX_POLYGON_EDGES );
		}
		if( CM_FloatsHaveInfOrNan( dp.bounds, 6 ) || CM_FloatsHaveInfOrNan( dp.plane, 4 ) )
		{
			return CM_RefuseV2( label, mname, "non-finite polygon %u bounds or plane", i );
		}
		edgeSum += dp.numEdges;
		totalAlignedPolyBytes += ( uint64 )CM_PolygonByteSize( ( int )dp.numEdges );
	}
	if( edgeSum != hdr.totalPolyEdges || totalAlignedPolyBytes > ( uint64 )( INT32_MAX - ( int )sizeof( cm_polygonBlock_t ) ) )
	{
		return CM_RefuseV2( label, mname, "polygon edge sum or block size mismatch" );
	}
	for( uint32 k = 0; k < hdr.totalPolyEdges; k++ )
	{
		const int32 edgeNum = polyEdges[ ( int )k ];
		if( edgeNum == 0 || edgeNum == INT32_MIN || ( uint32 )abs( edgeNum ) >= hdr.numEdges )
		{
			return CM_RefuseV2( label, mname, "polyEdge[%u] = %d out of range", k, edgeNum );
		}
	}

	uint64 totalAlignedBrushBytes = 0;
	uint64 planeSum = 0;
	for( uint32 i = 0; i < hdr.numBrushes; i++ )
	{
		const cmDiskBrush_t& db = diskBrushes[ ( int )i ];
		if( db.materialIndex < -1 || ( db.materialIndex >= 0 && ( uint32 )db.materialIndex >= hdr.numMaterials ) ||
			db.numPlanes < 1 || db.numPlanes > CMBM_MAX_BRUSH_PLANES ||
			CM_FloatsHaveInfOrNan( db.bounds, 6 ) )
		{
			return CM_RefuseV2( label, mname, "invalid brush %u", i );
		}
		planeSum += db.numPlanes;
		totalAlignedBrushBytes += ( uint64 )CM_BrushByteSize( ( int )db.numPlanes );
	}
	if( planeSum != hdr.totalBrushPlanes || totalAlignedBrushBytes > ( uint64 )( INT32_MAX - ( int )sizeof( cm_brushBlock_t ) ) ||
		CM_FloatsHaveInfOrNan( brushPlanes.Ptr(), brushPlanes.Num() ) )
	{
		return CM_RefuseV2( label, mname, "brush plane sum, block size or float check failed" );
	}

	for( uint32 k = 0; k < hdr.numPolygonRefs; k++ )
	{
		if( nodePolyRefs[ ( int )k ] < 0 || ( uint32 )nodePolyRefs[ ( int )k ] >= hdr.numPolygons )
		{
			return CM_RefuseV2( label, mname, "nodePolyRefs[%u] out of range", k );
		}
	}
	for( uint32 k = 0; k < hdr.numBrushRefs; k++ )
	{
		if( nodeBrushRefs[ ( int )k ] < 0 || ( uint32 )nodeBrushRefs[ ( int )k ] >= hdr.numBrushes )
		{
			return CM_RefuseV2( label, mname, "nodeBrushRefs[%u] out of range", k );
		}
	}

	// Pre-validate exact pre-order full binary tree balance, depth bound, and contiguous ref slices before allocating cm_model_t.
	idList< int, TAG_COLLISION > depthStack;
	depthStack.Append( 0 );
	uint32 nextPoly = 0;
	uint32 nextBrush = 0;
	for( uint32 n = 0; n < hdr.numNodes; n++ )
	{
		if( depthStack.Num() == 0 )
		{
			return CM_RefuseV2( label, mname, "trailing unreachable nodes at index %u", n );
		}
		const int depth = depthStack[ depthStack.Num() - 1 ];
		depthStack.SetNum( depthStack.Num() - 1 );
		if( depth > CMBM_MAX_TREE_DEPTH )
		{
			return CM_RefuseV2( label, mname, "node tree depth exceeds %d", CMBM_MAX_TREE_DEPTH );
		}
		const cmDiskNode_t& dn = diskNodes[ ( int )n ];
		if( ( dn.planeType != -1 && ( dn.planeType < 0 || dn.planeType >= 3 ) ) || IEEE_FLT_IS_INF_NAN( dn.planeDist ) )
		{
			return CM_RefuseV2( label, mname, "invalid node %u plane", n );
		}
		if( dn.firstPolyRef != nextPoly || dn.numPolyRefs > hdr.numPolygonRefs - nextPoly ||
			dn.firstBrushRef != nextBrush || dn.numBrushRefs > hdr.numBrushRefs - nextBrush )
		{
			return CM_RefuseV2( label, mname, "node %u ref slice out of order or out of range", n );
		}
		nextPoly += dn.numPolyRefs;
		nextBrush += dn.numBrushRefs;
		if( dn.planeType != -1 )
		{
			depthStack.Append( depth + 1 );
			depthStack.Append( depth + 1 );
		}
	}
	if( depthStack.Num() != 0 || nextPoly != hdr.numPolygonRefs || nextBrush != hdr.numBrushRefs )
	{
		return CM_RefuseV2( label, mname, "unbalanced pre-order node tree or unreferenced ref entries" );
	}

	// Every count, offset, index, float, depth and tree link is verified. Build cm_model_t in memory.
	// Not before: a name that is not found becomes a default material for good, and a refused model shall leave none.
	idList< const idMaterial*, TAG_COLLISION > materials;
	materials.SetNum( ( int )hdr.numMaterials );
	idStr matName;
	for( int m = 0; m < materials.Num(); m++ )
	{
		matName.Clear();
		matName.Append( matBlob.Ptr() + matOffsets[m], ( int )( matOffsets[m + 1] - matOffsets[m] ) );
		materials[m] = !matName.IsEmpty() ? declManager->FindMaterial( matName ) : NULL;
	}
	if( checkSource && hdr.backSideHash != CM_BackSideHash( materials ) )
	{
		if( !silentTimeStampMiss )
		{
			common->Printf( "%s is out of date\n", label );
		}
		return NULL;	// a material gained or lost its back side since
	}

	cm_model_t* model = AllocModel();
	model->name = modelName;
	model->bounds[0].Set( hdr.bounds[0], hdr.bounds[1], hdr.bounds[2] );
	model->bounds[1].Set( hdr.bounds[3], hdr.bounds[4], hdr.bounds[5] );
	model->contents = hdr.contents;
	model->isConvex = ( hdr.flags & CMBM_FLAG_IS_CONVEX ) != 0;
	model->numInternalEdges = ( int )hdr.numInternalEdges;
	model->numSharpEdges = ( int )hdr.numSharpEdges;
	model->numRemovedPolys = ( int )hdr.numRemovedPolys;
	model->numMergedPolys = ( int )hdr.numMergedPolys;

	model->numVertices = ( int )hdr.numVertices;
	model->maxVertices = model->numVertices;
	if( model->maxVertices > 0 )
	{
		model->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( ( size_t )model->maxVertices * sizeof( cm_vertex_t ), TAG_COLLISION );
		for( int i = 0; i < model->numVertices; i++ )
		{
			model->vertices[i].p.Set( diskVerts[i].p[0], diskVerts[i].p[1], diskVerts[i].p[2] );
		}
	}

	model->numEdges = ( int )hdr.numEdges;
	model->maxEdges = model->numEdges;
	if( model->maxEdges > 0 )
	{
		model->edges = ( cm_edge_t* ) Mem_ClearedAlloc( ( size_t )model->maxEdges * sizeof( cm_edge_t ), TAG_COLLISION );
		for( int i = 0; i < model->numEdges; i++ )
		{
			model->edges[i].vertexNum[0] = diskEdges[i].vertexNum[0];
			model->edges[i].vertexNum[1] = diskEdges[i].vertexNum[1];
			model->edges[i].normal.Set( diskEdges[i].normal[0], diskEdges[i].normal[1], diskEdges[i].normal[2] );
			model->edges[i].internal = ( unsigned short )( diskEdges[i].internalAndUsers & 0xFFFFu );
			model->edges[i].numUsers = ( unsigned short )( diskEdges[i].internalAndUsers >> 16 );
		}
	}

	if( totalAlignedPolyBytes > 0 )
	{
		model->polygonBlock = ( cm_polygonBlock_t* ) Mem_ClearedAlloc( sizeof( cm_polygonBlock_t ) + ( size_t )totalAlignedPolyBytes, TAG_COLLISION );
		model->polygonBlock->bytesRemaining = ( int )totalAlignedPolyBytes;
		model->polygonBlock->next = ( ( byte* )model->polygonBlock ) + sizeof( cm_polygonBlock_t );
	}

	idList< cm_polygon_t*, TAG_COLLISION > polys;
	polys.SetNum( ( int )hdr.numPolygons );
	bool materialContentsChanged = false;
	uint32 polyEdgeCursor = 0;
	for( int i = 0; i < polys.Num(); i++ )
	{
		const cmDiskPolygon_t& dp = diskPolys[i];
		cm_polygon_t* p = AllocPolygon( model, ( int )dp.numEdges );
		p->bounds[0].Set( dp.bounds[0], dp.bounds[1], dp.bounds[2] );
		p->bounds[1].Set( dp.bounds[3], dp.bounds[4], dp.bounds[5] );
		p->checkcount = 0;
		p->material = ( dp.materialIndex >= 0 ) ? materials[dp.materialIndex] : NULL;
		p->contents = ( p->material != NULL ) ? p->material->GetContentFlags() : dp.contents;
		if( p->contents != dp.contents )
		{
			materialContentsChanged = true;
			// opaque is no contents anything collides with: it follows how the material is drawn
			if( changedMaterials != NULL && ( ( p->contents ^ dp.contents ) & CONTENTS_REMOVE_UTIL & ~CONTENTS_OPAQUE ) != 0 )
			{
				changedMaterials->AddUnique( p->material );
			}
		}
		memcpy( p->plane.ToFloatPtr(), dp.plane, 4 * sizeof( float ) );
		p->numEdges = ( int )dp.numEdges;
		for( int e = 0; e < p->numEdges; e++ )
		{
			p->edges[e] = polyEdges[ ( int )( polyEdgeCursor + ( uint32 )e ) ];
		}
		polyEdgeCursor += dp.numEdges;
		polys[i] = p;
	}
	assert( model->polygonBlock == NULL || model->polygonBlock->bytesRemaining == 0 );

	if( totalAlignedBrushBytes > 0 )
	{
		model->brushBlock = ( cm_brushBlock_t* ) Mem_ClearedAlloc( sizeof( cm_brushBlock_t ) + ( size_t )totalAlignedBrushBytes, TAG_COLLISION );
		model->brushBlock->bytesRemaining = ( int )totalAlignedBrushBytes;
		model->brushBlock->next = ( ( byte* )model->brushBlock ) + sizeof( cm_brushBlock_t );
	}

	idList< cm_brush_t*, TAG_COLLISION > brushes;
	brushes.SetNum( ( int )hdr.numBrushes );
	uint32 brushPlaneCursor = 0;
	for( int i = 0; i < brushes.Num(); i++ )
	{
		const cmDiskBrush_t& db = diskBrushes[i];
		cm_brush_t* b = AllocBrush( model, ( int )db.numPlanes );
		b->checkcount = 0;
		b->bounds[0].Set( db.bounds[0], db.bounds[1], db.bounds[2] );
		b->bounds[1].Set( db.bounds[3], db.bounds[4], db.bounds[5] );
		b->contents = db.contents;
		b->material = ( db.materialIndex >= 0 ) ? materials[db.materialIndex] : NULL;
		b->primitiveNum = db.primitiveNum;
		b->numPlanes = ( int )db.numPlanes;
		memcpy( b->planes[0].ToFloatPtr(), brushPlanes.Ptr() + ( size_t )brushPlaneCursor * 4u, ( size_t )db.numPlanes * 4u * sizeof( float ) );
		brushPlaneCursor += db.numPlanes;
		brushes[i] = b;
	}
	assert( model->brushBlock == NULL || model->brushBlock->bytesRemaining == 0 );

	struct cmNodeBuildSlot_t
	{
		cm_node_t**	link;
		cm_node_t*	parent;
	};
	idList< cmNodeBuildSlot_t, TAG_COLLISION > stack;
	cmNodeBuildSlot_t rootSlot = { &model->node, NULL };
	stack.Append( rootSlot );

	const int nodeBlockSize = ( int )hdr.numNodes;
	const int polyRefBlockSize = ( int )hdr.numPolygonRefs;
	const int brushRefBlockSize = ( int )hdr.numBrushRefs;
	for( uint32 n = 0; n < hdr.numNodes; n++ )
	{
		const cmNodeBuildSlot_t slot = stack[ stack.Num() - 1 ];
		stack.SetNum( stack.Num() - 1 );

		const cmDiskNode_t& dn = diskNodes[ ( int )n ];
		cm_node_t* node = AllocNode( model, nodeBlockSize );
		node->planeType = dn.planeType;
		node->planeDist = dn.planeDist;
		node->polygons = NULL;
		node->brushes = NULL;
		node->parent = slot.parent;
		node->children[0] = NULL;
		node->children[1] = NULL;
		*slot.link = node;

		cm_polygonRef_t** polyTail = &node->polygons;
		for( uint32 r = 0; r < dn.numPolyRefs; r++ )
		{
			cm_polygonRef_t* pref = AllocPolygonReference( model, polyRefBlockSize );
			pref->p = polys[ nodePolyRefs[ ( int )( dn.firstPolyRef + r ) ] ];
			pref->next = NULL;
			*polyTail = pref;
			polyTail = &pref->next;
		}

		cm_brushRef_t** brushTail = &node->brushes;
		for( uint32 r = 0; r < dn.numBrushRefs; r++ )
		{
			cm_brushRef_t* bref = AllocBrushReference( model, brushRefBlockSize );
			bref->b = brushes[ nodeBrushRefs[ ( int )( dn.firstBrushRef + r ) ] ];
			bref->next = NULL;
			*brushTail = bref;
			brushTail = &bref->next;
		}

		if( node->planeType != -1 )
		{
			cmNodeBuildSlot_t child1 = { &node->children[1], node };
			cmNodeBuildSlot_t child0 = { &node->children[0], node };
			stack.Append( child1 );
			stack.Append( child0 );
		}
	}
	assert( stack.Num() == 0 );

	model->numNodes = ( int )hdr.numNodes;
	model->numPolygonRefs = ( int )hdr.numPolygonRefs;
	model->numBrushRefs = ( int )hdr.numBrushRefs;

	AllocPolygonIds( model, polys.Num() );
	for( int i = 0; i < polys.Num(); i++ )
	{
		AddPolygonId( model, polys[i] );
	}

	if( materialContentsChanged && model->node != NULL )
	{
		model->contents = CM_GetNodeContents( model->node );
	}

	assert( model->nodeBlocks != NULL && model->nodeBlocks->next == NULL && model->nodeBlocks->nextNode == NULL );
	assert( model->brushRefBlocks == NULL || ( model->brushRefBlocks->next == NULL && model->brushRefBlocks->nextRef == NULL ) );
	assert( model->polygonRefBlocks == NULL || ( model->polygonRefBlocks->next == NULL && model->polygonRefBlocks->nextRef == NULL ) );

	model->usedMemory = model->numVertices * sizeof( cm_vertex_t ) +
						model->numEdges * sizeof( cm_edge_t ) +
						model->polygonMemory +
						model->brushMemory +
						model->numNodes * sizeof( cm_node_t ) +
						model->numPolygonRefs * sizeof( cm_polygonRef_t ) +
						model->numBrushRefs * sizeof( cm_brushRef_t );
	return model;
}

/*
================
idCollisionModelManagerLocal::LoadBinaryModelFromFile
================
*/
cm_model_t* idCollisionModelManagerLocal::LoadBinaryModelFromFile( idFile* file, ID_TIME_T sourceTimeStamp )
{
	if( file == NULL )
	{
		return NULL;
	}
	const cmFileKind_t kind = CM_SniffCollisionFile( file, file->GetName(), true );
	if( kind == CM_KIND_CMBM )
	{
		return ReadBinaryModelV2( file, file->GetName(), sourceTimeStamp, true, true );
	}
	if( kind == CM_KIND_BCMODEL_V100 )
	{
		return LoadBinaryModelFromFile_V100( file, sourceTimeStamp );
	}
	if( kind != CM_KIND_INVALID )
	{
		common->Warning( "CMBM %s: unexpected collision format in binary model file", file->GetName() );
	}
	return NULL;
}

/*
================
idCollisionModelManagerLocal::LoadBinaryModel
================
*/
static idStr CM_BuildGeneratedCollisionFileName( const char* modelName, const bool olderName );

/*
================
idCollisionModelManagerLocal::LoadBinaryModel

  The model's cache file under this build's name, then under the name older builds and the stock archives use.
  Two sources can share the older name ( binder2.lwo and binder2.ase, two glTF meshes whose names differ in a replaced
  character ), so a file is only taken when the model in it carries the name asked for: taken without that test, the
  second source was served the first one's geometry under the first one's name, FindModel never found it, and every
  spawn loaded one more copy until the model table was full.
================
*/
cm_model_t* idCollisionModelManagerLocal::LoadBinaryModel( const char* modelName, ID_TIME_T sourceTimeStamp )
{
	idStr thisBuildsName;
	for( int olderName = 0; olderName < 2; olderName++ )
	{
		const idStr fileName = CM_BuildGeneratedCollisionFileName( modelName, olderName != 0 );
		if( olderName == 0 )
		{
			thisBuildsName = fileName;
		}
		else if( fileName.Icmp( thisBuildsName ) == 0 )
		{
			break;	// a name without an extension has one cache name
		}
		idFileLocal file( fileSystem->OpenFileReadMemory( fileName ) );
		if( file == NULL )
		{
			continue;
		}
		cm_model_t* model = LoadBinaryModelFromFile( file, sourceTimeStamp );
		if( model == NULL )
		{
			continue;
		}
		if( model->name.IcmpPath( modelName ) != 0 )
		{
			FreeModel( model );
			continue;
		}
		if( !fileSystem->InProductionMode() && sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP && sourceTimeStamp != 0 && !CM_SourceMaterialsAreSame( file ) )
		{
			// a .mtr made a surface of the source solid, nonsolid or a collision surface since
			FreeModel( model );
			continue;
		}
		return model;
	}
	return NULL;
}

//puncho start - TC1b: hashes only find indices; the list still assigns first-encounter numbering.
static int CM_WritePointerKey( const void* pointer, const idHashIndex& hash )
{
	const uint64 bits = ( uint64 )( uintptr_t )pointer;
	return hash.GenerateKey( ( int )( ( bits * 0x9E3779B97F4A7C15ULL ) >> 32 ) );
}

template< typename T >
static int CM_WriteFindIndex( const idList< T*, TAG_COLLISION >& list, const idHashIndex& hash, T* pointer )
{
	if( list.Num() < 64 )
	{
		for( int i = 0; i < list.Num(); i++ )
		{
			if( list[i] == pointer )
			{
				return i;
			}
		}
		return -1;
	}
	for( int i = hash.First( CM_WritePointerKey( pointer, hash ) ); i != -1; i = hash.Next( i ) )
	{
		if( list[i] == pointer )
		{
			return i;
		}
	}
	return -1;
}

template< typename T >
static void CM_WriteAddUnique( idList< T*, TAG_COLLISION >& list, idHashIndex& hash, T* pointer )
{
	if( CM_WriteFindIndex( list, hash, pointer ) != -1 )
	{
		return;
	}
	const int index = list.Append( pointer );
	if( list.Num() == 64 )
	{
		// The first 63 entries use no hash allocation or initialization.
		for( int i = 0; i < list.Num(); i++ )
		{
			hash.Add( CM_WritePointerKey( list[i], hash ), i );
		}
	}
	else if( list.Num() > 64 )
	{
		hash.Add( CM_WritePointerKey( pointer, hash ), index );
	}
}
//puncho end

/*
================
idCollisionModelManagerLocal::WriteBinaryModelV2

Serializes a single cm_model_t in CMBM v2 little-endian bulk format without runtime scratch fields.
================
*/
bool idCollisionModelManagerLocal::WriteBinaryModelV2( const cm_model_t* model, idFile* file, ID_TIME_T sourceTimeStamp )
{
	if( model == NULL || model->node == NULL || file == NULL )
	{
		return false;
	}

	idHashIndex polyIndex( idMath::FloorPowerOfTwo( Max( 1, model->numPolygons ) ), Max( 64, model->numPolygons ) );
	idHashIndex brushIndex( idMath::FloorPowerOfTwo( Max( 1, model->numBrushes ) ), Max( 64, model->numBrushes ) );
	idList< const cm_polygon_t*, TAG_COLLISION > polys;
	idList< const cm_brush_t*, TAG_COLLISION > brushes;
	idList< cmDiskNode_t, TAG_COLLISION > diskNodes;
	idList< int32, TAG_COLLISION > nodePolyRefs;
	idList< int32, TAG_COLLISION > nodeBrushRefs;

	// the model's own counts size the lists once: grown 16 at a time, a world model ( alphalabs4: 31,102 polygons, 73,843
	// polygon refs ) cost 13,558 reallocations and 1.5 GB of copying a write. The counts are only a first size: the second
	// argument is the step a list grows by, so a count that is short ( a built model's numNodes leaves out the root ) costs
	// one more step and never a wrong file. The bytes written do not change.
	polys.Resize( Max( 16, model->numPolygons ), Max( 16, model->numPolygons ) );
	brushes.Resize( Max( 16, model->numBrushes ), Max( 16, model->numBrushes ) );
	diskNodes.Resize( Max( 16, model->numNodes + 1 ), Max( 16, model->numNodes + 1 ) );
	nodePolyRefs.Resize( Max( 16, model->numPolygonRefs ), Max( 16, model->numPolygonRefs ) );
	nodeBrushRefs.Resize( Max( 16, model->numBrushRefs ), Max( 16, model->numBrushRefs ) );

	idList< const cm_node_t*, TAG_COLLISION > nodeStack;
	nodeStack.Append( model->node );
	while( nodeStack.Num() > 0 )
	{
		const cm_node_t* node = nodeStack[ nodeStack.Num() - 1 ];
		nodeStack.SetNum( nodeStack.Num() - 1 );

		cmDiskNode_t dn;
		dn.planeType = ( int32 )node->planeType;
		dn.planeDist = node->planeDist;
		dn.firstPolyRef = ( uint32 )nodePolyRefs.Num();
		for( const cm_polygonRef_t* pr = node->polygons; pr != NULL; pr = pr->next )
		{
			CM_WriteAddUnique( polys, polyIndex, ( const cm_polygon_t* )pr->p );
			nodePolyRefs.Append( ( int32 )CM_WriteFindIndex( polys, polyIndex, ( const cm_polygon_t* )pr->p ) );
		}
		dn.numPolyRefs = ( uint32 )nodePolyRefs.Num() - dn.firstPolyRef;

		dn.firstBrushRef = ( uint32 )nodeBrushRefs.Num();
		for( const cm_brushRef_t* br = node->brushes; br != NULL; br = br->next )
		{
			CM_WriteAddUnique( brushes, brushIndex, ( const cm_brush_t* )br->b );
			nodeBrushRefs.Append( ( int32 )CM_WriteFindIndex( brushes, brushIndex, ( const cm_brush_t* )br->b ) );
		}
		dn.numBrushRefs = ( uint32 )nodeBrushRefs.Num() - dn.firstBrushRef;
		diskNodes.Append( dn );

		if( node->planeType != -1 )
		{
			nodeStack.Append( node->children[1] );
			nodeStack.Append( node->children[0] );
		}
	}

	assert( polys.Num() == model->numPolygons );
	assert( brushes.Num() == model->numBrushes );
#ifdef _DEBUG
	if( model->numPolygonIds == polys.Num() )
	{
		for( int i = 0; i < polys.Num(); i++ )
		{
			assert( model->polygonsById[i] == polys[i] );
		}
	}
#endif

	idList< const idMaterial*, TAG_COLLISION > materials;
	idHashIndex materialIndex( 256, 256 );
	for( int i = 0; i < polys.Num(); i++ )
	{
		if( polys[i]->material != NULL )
		{
			CM_WriteAddUnique( materials, materialIndex, polys[i]->material );
		}
	}
	for( int i = 0; i < brushes.Num(); i++ )
	{
		if( brushes[i]->material != NULL )
		{
			CM_WriteAddUnique( materials, materialIndex, brushes[i]->material );
		}
	}

	uint64 totalMatBytes64 = 0;
	for( int i = 0; i < materials.Num(); i++ )
	{
		totalMatBytes64 += ( uint64 )idStr::Length( materials[i]->GetName() );
	}
	if( totalMatBytes64 > CMBM_MAX_STRING_BYTES )
	{
		return false;
	}
	const uint32 totalStringBytes = ( uint32 )totalMatBytes64;
	idList< uint32, TAG_COLLISION > matOffsets;
	matOffsets.SetNum( materials.Num() + 1 );
	idList< char, TAG_COLLISION > matBlob;
	matBlob.SetNum( ( int )totalStringBytes );
	uint32 matCursor = 0;
	for( int i = 0; i < materials.Num(); i++ )
	{
		matOffsets[i] = matCursor;
		const char* mName = materials[i]->GetName();
		const int mLen = idStr::Length( mName );
		if( mLen > 0 )
		{
			memcpy( matBlob.Ptr() + matCursor, mName, ( size_t )mLen );
			matCursor += ( uint32 )mLen;
		}
	}
	matOffsets[ materials.Num() ] = matCursor;

	idList< cmDiskVertex_t, TAG_COLLISION > diskVerts;
	diskVerts.SetNum( model->numVertices );
	for( int i = 0; i < model->numVertices; i++ )
	{
		diskVerts[i].p[0] = model->vertices[i].p[0];
		diskVerts[i].p[1] = model->vertices[i].p[1];
		diskVerts[i].p[2] = model->vertices[i].p[2];
	}

	idList< cmDiskEdge_t, TAG_COLLISION > diskEdges;
	diskEdges.SetNum( model->numEdges );
	for( int i = 0; i < model->numEdges; i++ )
	{
		diskEdges[i].vertexNum[0] = ( int32 )model->edges[i].vertexNum[0];
		diskEdges[i].vertexNum[1] = ( int32 )model->edges[i].vertexNum[1];
		diskEdges[i].normal[0] = model->edges[i].normal[0];
		diskEdges[i].normal[1] = model->edges[i].normal[1];
		diskEdges[i].normal[2] = model->edges[i].normal[2];
		diskEdges[i].internalAndUsers = ( ( uint32 )model->edges[i].internal & 0xFFFFu ) | ( ( ( uint32 )model->edges[i].numUsers & 0xFFFFu ) << 16 );
	}

	uint64 totalPolyEdges64 = 0;
	for( int i = 0; i < polys.Num(); i++ )
	{
		if( polys[i]->numEdges < CM_MIN_POLYGON_EDGES || polys[i]->numEdges > CM_MAX_POLYGON_EDGES )
		{
			return false;
		}
		totalPolyEdges64 += ( uint64 )polys[i]->numEdges;
	}
	if( totalPolyEdges64 > CMBM_MAX_TOTAL_POLY_EDGES )
	{
		return false;
	}

	idList< cmDiskPolygon_t, TAG_COLLISION > diskPolys;
	idList< int32, TAG_COLLISION > polyEdges;
	diskPolys.SetNum( polys.Num() );
	polyEdges.SetNum( ( int )totalPolyEdges64 );
	int polyEdgeWrite = 0;
	for( int i = 0; i < polys.Num(); i++ )
	{
		const cm_polygon_t* p = polys[i];
		cmDiskPolygon_t& dp = diskPolys[i];
		dp.materialIndex = ( p->material != NULL ) ? ( int32 )CM_WriteFindIndex( materials, materialIndex, p->material ) : -1;
		dp.contents = ( int32 )p->contents;
		dp.numEdges = ( uint32 )p->numEdges;
		memcpy( &dp.bounds[0], p->bounds[0].ToFloatPtr(), 3 * sizeof( float ) );
		memcpy( &dp.bounds[3], p->bounds[1].ToFloatPtr(), 3 * sizeof( float ) );
		memcpy( &dp.plane[0], p->plane.ToFloatPtr(), 4 * sizeof( float ) );
		for( int e = 0; e < p->numEdges; e++ )
		{
			polyEdges[polyEdgeWrite++] = ( int32 )p->edges[e];
		}
	}

	uint64 totalBrushPlanes64 = 0;
	for( int i = 0; i < brushes.Num(); i++ )
	{
		if( brushes[i]->numPlanes < 1 || ( uint32 )brushes[i]->numPlanes > CMBM_MAX_BRUSH_PLANES )
		{
			return false;
		}
		totalBrushPlanes64 += ( uint64 )brushes[i]->numPlanes;
	}
	if( totalBrushPlanes64 > CMBM_MAX_TOTAL_BRUSH_PLANES )
	{
		return false;
	}

	idList< cmDiskBrush_t, TAG_COLLISION > diskBrushes;
	idList< float, TAG_COLLISION > brushPlanes;
	diskBrushes.SetNum( brushes.Num() );
	brushPlanes.SetNum( ( int )( totalBrushPlanes64 * 4ULL ) );
	int brushPlaneWrite = 0;
	for( int i = 0; i < brushes.Num(); i++ )
	{
		const cm_brush_t* b = brushes[i];
		cmDiskBrush_t& db = diskBrushes[i];
		db.materialIndex = ( b->material != NULL ) ? ( int32 )CM_WriteFindIndex( materials, materialIndex, b->material ) : -1;
		db.contents = ( int32 )b->contents;
		db.primitiveNum = ( int32 )b->primitiveNum;
		db.numPlanes = ( uint32 )b->numPlanes;
		memcpy( &db.bounds[0], b->bounds[0].ToFloatPtr(), 3 * sizeof( float ) );
		memcpy( &db.bounds[3], b->bounds[1].ToFloatPtr(), 3 * sizeof( float ) );
		memcpy( brushPlanes.Ptr() + brushPlaneWrite, b->planes[0].ToFloatPtr(), ( size_t )b->numPlanes * 4u * sizeof( float ) );
		brushPlaneWrite += b->numPlanes * 4;
	}

	cmbmModelHeader_t hdr;
	memset( &hdr, 0, sizeof( hdr ) );
	memcpy( hdr.magic, "CMBM", 4 );
	hdr.version = CMBM_VERSION;
	hdr.sourceTimeStamp = ( int64 )sourceTimeStamp;
	memcpy( &hdr.bounds[0], model->bounds[0].ToFloatPtr(), 3 * sizeof( float ) );
	memcpy( &hdr.bounds[3], model->bounds[1].ToFloatPtr(), 3 * sizeof( float ) );
	hdr.contents = ( int32 )model->contents;
	hdr.flags = model->isConvex ? CMBM_FLAG_IS_CONVEX : 0u;
	hdr.numVertices = ( uint32 )model->numVertices;
	hdr.numEdges = ( uint32 )model->numEdges;
	hdr.numPolygons = ( uint32 )polys.Num();
	hdr.totalPolyEdges = ( uint32 )polyEdges.Num();
	hdr.numBrushes = ( uint32 )brushes.Num();
	hdr.totalBrushPlanes = ( uint32 )totalBrushPlanes64;
	hdr.numNodes = ( uint32 )diskNodes.Num();
	hdr.numPolygonRefs = ( uint32 )nodePolyRefs.Num();
	hdr.numBrushRefs = ( uint32 )nodeBrushRefs.Num();
	hdr.numMaterials = ( uint32 )materials.Num();
	hdr.numInternalEdges = ( uint32 )model->numInternalEdges;
	hdr.numSharpEdges = ( uint32 )model->numSharpEdges;
	hdr.numRemovedPolys = ( uint32 )model->numRemovedPolys;
	hdr.numMergedPolys = ( uint32 )model->numMergedPolys;
	hdr.nameLen = ( uint32 )model->name.Length();
	hdr.backSideHash = ( sourceTimeStamp != 0 ) ? CM_BackSideHash( materials ) : 0u;

	uint32 leTotalStringBytes = totalStringBytes;
	idSwap::Little( leTotalStringBytes );
	CM_SwapModelHeaderLittle( hdr );

	return CM_WriteExact( file, &hdr, sizeof( hdr ) ) &&
		CM_WriteExact( file, model->name.c_str(), model->name.Length() ) &&
		CM_WriteExact( file, &leTotalStringBytes, sizeof( leTotalStringBytes ) ) &&
		CM_WriteTable32( file, matOffsets ) &&
		CM_WriteExact( file, matBlob.Ptr(), matBlob.Num() ) &&
		CM_WriteTable32( file, diskVerts ) &&
		CM_WriteTable32( file, diskEdges ) &&
		CM_WriteTable32( file, diskPolys ) &&
		CM_WriteTable32( file, polyEdges ) &&
		CM_WriteTable32( file, diskBrushes ) &&
		CM_WriteTable32( file, brushPlanes ) &&
		CM_WriteTable32( file, diskNodes ) &&
		CM_WriteTable32( file, nodePolyRefs ) &&
		CM_WriteTable32( file, nodeBrushRefs );
}

/*
================
idCollisionModelManagerLocal::WriteBinaryModelToFile
================
*/
void idCollisionModelManagerLocal::WriteBinaryModelToFile( cm_model_t* model, idFile* file, ID_TIME_T sourceTimeStamp )
{
	if( !WriteBinaryModelV2( model, file, sourceTimeStamp ) )
	{
		common->Warning( "Error serializing binary collision model '%s'", model != NULL ? model->name.c_str() : "<null>" );
	}
}

/*
================
idCollisionModelManagerLocal::WriteBinaryModel
================
*/
void idCollisionModelManagerLocal::WriteBinaryModel( cm_model_t* model, const idRenderModel* source, const char* fileName, ID_TIME_T sourceTimeStamp )
{
	idFile* file = fileSystem->OpenFileWrite( fileName, "fs_basepath" );
	if( file == NULL )
	{
		common->Printf( "Failed to open %s\n", fileName );
		return;
	}
	//puncho - TC1: model caches use the same checked writer as the map cache.
	idFile_WriteBuffer bufferedFile;
	bufferedFile.Init( file );
	WriteBinaryModelToFile( model, &bufferedFile, sourceTimeStamp );
	CM_WriteSourceMaterials( &bufferedFile, source );
	if( !bufferedFile.Close() )
	{
		common->Warning( "Error writing %s", fileName );
	}
}

/*
================
CM_BuildGeneratedCollisionFileName

  olderName: generated/collision/<model without its extension>.bcmodel, as older builds and the stock archives name the
  file. It drops the source's extension and turns eleven characters of a glTF mesh name into '_', so x.lwo and x.ase, or
  the meshes "Cube 1" and "Cube_1", meet in one file. It is only read ( LoadBinaryModel ), never written.

  This build's name keeps the extension ( x.lwo.bcmodel ) and, where a character of a mesh name was replaced, adds a hash
  of the name as it was. Nothing rests on that hash being unique: LoadBinaryModel compares the name stored in the file,
  and two names that did meet would only rewrite each other's file.
================
*/
static idStr CM_BuildGeneratedCollisionFileName( const char* modelName, const bool olderName )
{
	idStrStatic< MAX_OSPATH > generatedFileName = "generated/collision/";
	if( gltfManager::IsGltfFile( modelName ) )
	{
		idStr baseFile = modelName;
		int meshId = -1;
		idStr meshName;
		const bool hasIdent = gltfManager::ExtractIdentifier( baseFile, meshId, meshName );
		if( olderName )
		{
			baseFile.StripFileExtension();
		}
		generatedFileName.AppendPath( baseFile );
		if( hasIdent )
		{
			if( !meshName.IsEmpty() )
			{
				idStr safeName = meshName;
				bool replaced = false;
				for( int c = 0; c < safeName.Length(); c++ )
				{
					const char ch = safeName[c];
					if( ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '\"' || ch == '<' || ch == '>' || ch == '|' || ch == '#' || ch == ' ' )
					{
						safeName[c] = '_';
						replaced = true;
					}
				}
				generatedFileName += ".";
				generatedFileName += safeName;
				if( replaced && !olderName )
				{
					// FNV-1a over the name without case: model names are compared without case, and so are file names here
					uint32 hash = 2166136261u;
					for( int c = 0; c < meshName.Length(); c++ )
					{
						hash = ( hash ^ ( byte )idStr::ToLower( meshName[c] ) ) * 16777619u;
					}
					generatedFileName += va( "~%08x", hash );
				}
			}
			else if( meshId >= 0 )
			{
				generatedFileName += va( ".%d", meshId );
			}
		}
		generatedFileName += ".";
		generatedFileName += CMODEL_BINARYFILE_EXT;
		return idStr( generatedFileName.c_str() );
	}
	generatedFileName.AppendPath( modelName );
	if( olderName )
	{
		generatedFileName.SetFileExtension( CMODEL_BINARYFILE_EXT );
	}
	else
	{
		generatedFileName += ".";
		generatedFileName += CMODEL_BINARYFILE_EXT;
	}
	return idStr( generatedFileName.c_str() );
}

/*
================
idCollisionModelManagerLocal::LoadRenderModel
================
*/
cm_model_t* idCollisionModelManagerLocal::LoadRenderModel( const char* fileName, ID_TIME_T cacheAskedWith )
{
	int i, j;
	idRenderModel* renderModel;
	const modelSurface_t* surf;
	idFixedWinding w;
	cm_node_t* node;
	cm_model_t* model;
	idPlane plane;
	idBounds bounds;
	bool collisionSurface;
	idStr extension;

	// only load ASE and LWO models (strip optional #identifier for glTF fragments)
	idStr extPath( fileName );
	gltfManager::StripIdentifier( extPath );
	extPath.ExtractFileExtension( extension );

	// RB: DAE and OBJ support
	if( ( extension.Icmp( "glb" ) != 0 ) && ( extension.Icmp( "gltf" ) != 0 ) && ( extension.Icmp( "ase" ) != 0 ) && ( extension.Icmp( "lwo" ) != 0 ) && ( extension.Icmp( "ma" ) != 0 ) && ( extension.Icmp( "dae" ) != 0 ) && ( extension.Icmp( "obj" ) != 0 ) )
	{
		return NULL;
	}

	renderModel = renderModelManager->CheckModelLegacy( fileName );
	if( !renderModel )
	{
		return NULL;
	}

	idStr generatedFileName = CM_BuildGeneratedCollisionFileName( fileName, false );

	ID_TIME_T sourceTimeStamp = renderModel->Timestamp();
	if( sourceTimeStamp != cacheAskedWith )
	{
		// LoadModel asked the cache with the source file's own time; the render model knows another ( it came from a
		// binary of its own ): ask with that. With equal times the answer was the same refusal, read from disk again.
		model = LoadBinaryModel( fileName, sourceTimeStamp );
		if( model != NULL )
		{
			return model;
		}
	}
	idLib::Printf( "Writing %s\n", generatedFileName.c_str() );

	model = AllocModel();
	model->name = fileName;
	node = AllocNode( model, NODE_BLOCK_SIZE_SMALL );
	node->planeType = -1;
	model->node = node;

	model->maxVertices = 0;
	model->numVertices = 0;
	model->maxEdges = 0;
	model->numEdges = 0;

	bounds = renderModel->Bounds( NULL );

	collisionSurface = false;
	for( i = 0; i < renderModel->NumSurfaces(); i++ )
	{
		surf = renderModel->Surface( i );
		if( surf->shader->GetSurfaceFlags() & SURF_COLLISION )
		{
			collisionSurface = true;
		}
	}

	for( i = 0; i < renderModel->NumSurfaces(); i++ )
	{
		surf = renderModel->Surface( i );
		// if this surface has no contents
		if( !( surf->shader->GetContentFlags() & CONTENTS_REMOVE_UTIL ) )
		{
			continue;
		}
		// if the model has a collision surface and this surface is not a collision surface
		if( collisionSurface && !( surf->shader->GetSurfaceFlags() & SURF_COLLISION ) )
		{
			continue;
		}
		// get max verts and edges
		model->maxVertices += surf->geometry->numVerts;
		model->maxEdges += surf->geometry->numIndexes;
	}

	model->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( model->maxVertices * sizeof( cm_vertex_t ), TAG_COLLISION );
	model->edges = ( cm_edge_t* ) Mem_ClearedAlloc( model->maxEdges * sizeof( cm_edge_t ), TAG_COLLISION );

	// setup hash to speed up finding shared vertices and edges
	SetupHash();

	cm_vertexHash->ResizeIndex( model->maxVertices );
	cm_edgeHash->ResizeIndex( model->maxEdges );

	ClearHash( bounds );

	for( i = 0; i < renderModel->NumSurfaces(); i++ )
	{
		surf = renderModel->Surface( i );
		// if this surface has no contents
		if( !( surf->shader->GetContentFlags() & CONTENTS_REMOVE_UTIL ) )
		{
			continue;
		}
		// if the model has a collision surface and this surface is not a collision surface
		if( collisionSurface && !( surf->shader->GetSurfaceFlags() & SURF_COLLISION ) )
		{
			continue;
		}

		for( j = 0; j < surf->geometry->numIndexes; j += 3 )
		{
			w.Clear();
			w += surf->geometry->verts[ surf->geometry->indexes[ j + 2 ] ].xyz;
			w += surf->geometry->verts[ surf->geometry->indexes[ j + 1 ] ].xyz;
			w += surf->geometry->verts[ surf->geometry->indexes[ j + 0 ] ].xyz;
			w.GetPlane( plane );
			plane = -plane;
			PolygonFromWinding( model, &w, plane, surf->shader, 1 );
		}
	}

	// create a BSP tree for the model
	model->node = CreateAxialBSPTree( model, model->node );

	model->isConvex = false;

	FinishModel( model );

	// shutdown the hash
	ShutdownHash();

	WriteBinaryModel( model, renderModel, generatedFileName, sourceTimeStamp );

	return model;
}

/*
================
idCollisionModelManagerLocal::CollisionModelForMapEntity
================
*/
cm_model_t* idCollisionModelManagerLocal::CollisionModelForMapEntity( const idMapEntity* mapEnt )
{

	cm_model_t* model;
	idBounds bounds;
	idVec3 originOffset = mapEnt->originOffset;
	const char* name;
	int i, brushCount;

	// if the entity has no primitives
	if( mapEnt->GetNumPrimitives() < 1 )
	{
		return NULL;
	}

	// get a name for the collision model
	mapEnt->epairs.GetString( "model", "", &name );
	if( !name[0] )
	{
		mapEnt->epairs.GetString( "name", "", &name );
		if( !name[0] )
		{
			if( !numModels )
			{
				// first model is always the world
				name = "worldMap";
			}
			else
			{
				name = "unnamed inline model";
			}
		}
	}

	model = AllocModel();
	model->node = AllocNode( model, NODE_BLOCK_SIZE_SMALL );

	CM_EstimateVertsAndEdges( mapEnt, &model->maxVertices, &model->maxEdges );
	model->numVertices = 0;
	model->numEdges = 0;
	model->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( model->maxVertices * sizeof( cm_vertex_t ), TAG_COLLISION );
	model->edges = ( cm_edge_t* ) Mem_ClearedAlloc( model->maxEdges * sizeof( cm_edge_t ), TAG_COLLISION );

	cm_vertexHash->ResizeIndex( model->maxVertices );
	cm_edgeHash->ResizeIndex( model->maxEdges );

	model->name = name;
	model->isConvex = false;

	// convert brushes
	bool hasMeshes = false;

	//puncho start - Phase 2C P2 (F1b): one frame slot a primitive, filled by ConvertBrush, read by ConvertBrushSides
	cm_brushFrames.SetNum( mapEnt->GetNumPrimitives() );
	for( int k = 0; k < cm_brushFrames.Num(); k++ )	//puncho - Phase 2C P2.1: no memset over a class (GCC -Wclass-memaccess)
	{
		cm_brushFrames[k].brush = NULL;
		cm_brushFrames[k].local = false;
	}
	//puncho end

	bounds.Clear();
	for( i = 0; i < mapEnt->GetNumPrimitives(); i++ )
	{
		idMapPrimitive*	mapPrim;

		mapPrim = mapEnt->GetPrimitive( i );
		if( mapPrim->GetType() == idMapPrimitive::TYPE_BRUSH )
		{
			ConvertBrush( model, static_cast<idMapBrush*>( mapPrim ), i, originOffset );
			continue;
		}

		// RB: support new map format
		if( mapPrim->GetType() == idMapPrimitive::TYPE_MESH )
		{
			idBounds primBounds;

			static_cast<MapPolygonMesh*>( mapPrim )->GetBounds( primBounds );

			bounds.AddBounds( primBounds );

			hasMeshes = true;
			continue;
		}
	}

	// create an axial bsp tree for the model if it has more than just a bunch brushes
	brushCount = CM_CountNodeBrushes( model->node );

	if( brushCount > 4 )
	{
		model->node = CreateAxialBSPTree( model, model->node );
	}
	else
	{
		model->node->planeType = -1;
	}

	// get bounds for hash
	if( !hasMeshes )
	{
		if( brushCount )
		{
			CM_GetNodeBounds( &bounds, model->node );
		}
		else
		{
			bounds[0].Set( -256, -256, -256 );
			bounds[1].Set( 256, 256, 256 );
		}
	}

	// different models do not share edges and vertices with each other, so clear the hash
	ClearHash( bounds );

	// create polygons from patches and brushes
	for( i = 0; i < mapEnt->GetNumPrimitives(); i++ )
	{
		idMapPrimitive*	mapPrim;

		mapPrim = mapEnt->GetPrimitive( i );
		if( mapPrim->GetType() == idMapPrimitive::TYPE_PATCH )
		{
			ConvertPatch( model, static_cast<idMapPatch*>( mapPrim ), i );
			continue;
		}
		if( mapPrim->GetType() == idMapPrimitive::TYPE_BRUSH )
		{
			ConvertBrushSides( model, static_cast<idMapBrush*>( mapPrim ), i, originOffset );
			continue;
		}

		// RB: support new map format
		if( mapPrim->GetType() == idMapPrimitive::TYPE_MESH )
		{
			ConvertMesh( model, static_cast<MapPolygonMesh*>( mapPrim ), i );
			hasMeshes = true;
			continue;
		}
	}
	cm_brushFrames.Clear();	//puncho - Phase 2C P2 (F1b)

	// RB: always create axial BSP tree for mesh based entities
	if( hasMeshes )
	{
		CM_GetNodeBounds( &bounds, model->node );
		R_SplitAxialBSPLeaves( model, model->node, bounds );	// more than four brushes have split the root already
	}

	FinishModel( model );

	return model;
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
		modelNameHash.Add( CM_ModelNameKey( models[numModelsHashed]->name.c_str() ), numModelsHashed );
	}

	// the lowest handle of the name, as the walk from the front gave it
	int found = -1;
	for( int i = modelNameHash.First( CM_ModelNameKey( name ) ); i != -1; i = modelNameHash.Next( i ) )
	{
		if( ( found == -1 || i < found ) && models[i]->name.IcmpPath( name ) == 0 )
		{
			found = i;
		}
	}
#ifdef _DEBUG
	// the index must answer as the walk does: it does not if a model left models[] or was renamed without numModelsHashed = 0
	int walked = -1;
	for( int i = 0; i < numModels && walked == -1; i++ )
	{
		if( models[i]->name.IcmpPath( name ) == 0 )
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
	common->Printf( "%6i KB total memory used\n", model->usedMemory >> 10 );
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
		bytes += models[i]->usedMemory;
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
	if( model < 0 || model >= MAX_CM_MODELS || model > maxModels )
	{
		common->Printf( "idCollisionModelManagerLocal::ModelInfo: invalid model handle\n" );
		return;
	}
	if( !models || !models[model] )
	{
		common->Printf( "idCollisionModelManagerLocal::ModelInfo: invalid model\n" );
		return;
	}
	//puncho end

	PrintModelInfo( models[model] );
}

/*
================
idCollisionModelManagerLocal::ListModels
================
*/
void idCollisionModelManagerLocal::ListModels()
{
	int i, totalMemory;

	totalMemory = 0;
	for( i = 0; i < numModels; i++ )
	{
		common->Printf( "%4d: %5d KB   %s\n", i, ( models[i]->usedMemory >> 10 ), models[i]->name.c_str() );
		totalMemory += models[i]->usedMemory;
	}
	common->Printf( "%4d KB in %d models\n", ( totalMemory >> 10 ), numModels );
}

/*
================
CM_MapCollisionCRC

  What a map's collision file carries to say which state of the map it was made from.
  idMapFile::GetGeometryCRC alone cannot say it: it is an XOR of plane floats and of a weak string value, in which equal
  values cancel. A centred box made larger, or a box given another material on all six sides ( solid to nonsolid ), kept
  its value, and the game went on with the old collision without a word. The identity's brushes value is a sum of
  CRC32s over every primitive's planes, points and materials and the entity that owns it ( idMapFile::SetGeometryCRC ),
  the value the .proc is already compared by.

  Files written before this carry the plain value and cannot be written again ( the stock archives ), so the readers
  take either: an older file is as current as it was, a file of this build is never taken for a changed map.
  0 tells every reader not to compare, so it is never the value of a map.
================
*/
static unsigned int CM_MapCollisionCRC( const idMapFile* mapFile )
{
	const unsigned int crc = mapFile->GetGeometryCRC() ^ mapFile->GetIdentity().brushes;
	return ( crc != 0 ) ? crc : 1;
}

/*
================
idCollisionModelManagerLocal::BuildModels
================
*/
bool idCollisionModelManagerLocal::BuildModels( const idMapFile* mapFile, bool ignoreOldCollisionFile )
{
	bool written = true; //puncho - TC1: report output status after the normal load diagnostics
	int i;
	const idMapEntity* mapEnt;

	idTimer timer;
	timer.Start();

	const unsigned int plainCRC = mapFile->GetGeometryCRC();
	const unsigned int mapCRC = CM_MapCollisionCRC( mapFile );
	if( ignoreOldCollisionFile || !LoadCollisionModelFile( mapFile->GetName(), mapCRC, plainCRC ) )
	{
		if( !mapFile->GetNumEntities() )
		{
			return true;
		}

		//puncho - TC0: only actual construction, never the cache-hit load path.
		const bool phaseTimes = dmap_phaseTimes.GetBool();
		int phaseStart = phaseTimes ? Sys_Milliseconds() : 0;

		// load the .proc file bsp for data optimisation; what was solid in an old one would chop away a room built there since
		if( !mapFile->ProcIsOld() )
		{
			LoadProcBSP( mapFile->GetName() );
		}

		// convert brushes and patches to collision data
		for( i = 0; i < mapFile->GetNumEntities(); i++ )
		{
			mapEnt = mapFile->GetEntity( i );
			//puncho start - R1.3: point entities consume no slot; refuse a real model before storing into the trace slot
			cm_model_t* model = CollisionModelForMapEntity( mapEnt );
			if( model == NULL )
			{
				continue;
			}
			if( numModels >= CM_MODEL_MAX_NORMAL )
			{
				FreeModel( model );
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
		// write the collision models to a file
		written = WriteCollisionModelsToFile( mapFile->GetName(), 0, numModels, mapCRC, plainCRC ); //puncho - TC1
		if( phaseTimes )
		{
			DmapPhaseAdd( DP_CM_WRITE, Sys_Milliseconds() - phaseStart );
		}

		// The session that built the models went on with them as built, and every later session with what the parser
		// makes of the file written here. The two are not the same models: the text form holds no node lists, the
		// parser files each polygon into the tree anew and puts each reference first, so every node's list comes out
		// in reverse file order, and the polygons are numbered by walking those lists. No trace ended elsewhere for
		// it ( 0 of 2,000 ), but 362 named another polygon id and 3 ties fell the other way, and a game saved in the
		// building session stored contact ids that no later session has. So the game goes on with what it wrote.
		// The compiler does not: it frees everything on its next line.
		if( written && !ignoreOldCollisionFile )
		{
			idList< cm_model_t*, TAG_COLLISION > built;
			built.SetNum( numModels );
			for( i = 0; i < numModels; i++ )
			{
				built[i] = models[i];
				models[i] = NULL;
			}
			numModels = 0;
			numModelsHashed = 0;
			// read into the empty table; only the value just written counts, no older cache may stand in for the file
			if( LoadCollisionModelFile( mapFile->GetName(), mapCRC, mapCRC ) )
			{
				for( i = 0; i < built.Num(); i++ )
				{
					FreeModel( built[i] );
				}
			}
			else
			{
				// a failed read appends nothing. Every later session will be refused this file too: a .cm in a search
				// path ahead of the one written shadows it, or the text cannot be read back
				common->Warning( "idCollisionModelManagerLocal::BuildModels: %s was written but cannot be read back; this session keeps the models as built", mapFile->GetName() );
				for( i = 0; i < built.Num(); i++ )
				{
					models[i] = built[i];
				}
				numModels = built.Num();
				numModelsHashed = 0;
			}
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
	if( mapFile != NULL )
	{
		mapFile->LevelLoaded();		// every level load brings its parsed map here once
	}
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

	// setup trace model structure
	SetupTrmModelStructure();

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
	return models[model]->name.c_str();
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
idCollisionModelManagerLocal::GetModelVertex
===================
*/
bool idCollisionModelManagerLocal::GetModelVertex( cmHandle_t model, int vertexNum, idVec3& vertex ) const
{
	if( model < 0 || model >= MAX_CM_MODELS || model >= numModels || !models[model] )	//puncho - R1.3: bound the table while requiring an ordinary loaded model
	{
		common->Printf( "idCollisionModelManagerLocal::GetModelVertex: invalid model handle\n" );
		return false;
	}

	if( vertexNum < 0 || vertexNum >= models[model]->numVertices )
	{
		common->Printf( "idCollisionModelManagerLocal::GetModelVertex: invalid vertex number\n" );
		return false;
	}

	vertex = models[model]->vertices[vertexNum].p;

	return true;
}

/*
===================
idCollisionModelManagerLocal::GetModelEdge
===================
*/
bool idCollisionModelManagerLocal::GetModelEdge( cmHandle_t model, int edgeNum, idVec3& start, idVec3& end ) const
{
	if( model < 0 || model >= MAX_CM_MODELS || model >= numModels || !models[model] )	//puncho - R1.3: bound the table while requiring an ordinary loaded model
	{
		common->Printf( "idCollisionModelManagerLocal::GetModelEdge: invalid model handle\n" );
		return false;
	}

	edgeNum = abs( edgeNum );
	if( edgeNum >= models[model]->numEdges )
	{
		common->Printf( "idCollisionModelManagerLocal::GetModelEdge: invalid edge number\n" );
		return false;
	}

	start = models[model]->vertices[models[model]->edges[edgeNum].vertexNum[0]].p;
	end = models[model]->vertices[models[model]->edges[edgeNum].vertexNum[1]].p;

	return true;
}

/*
===================
idCollisionModelManagerLocal::GetModelPolygon
===================
*/
bool idCollisionModelManagerLocal::GetModelPolygon( cmHandle_t model, int polygonNum, idFixedWinding& winding ) const
{
	int i, edgeNum;
	cm_polygon_t* poly;

	if( model < 0 || model >= MAX_CM_MODELS || model >= numModels || !models[model] )	//puncho - R1.3: bound the table while requiring an ordinary loaded model
	{
		common->Printf( "idCollisionModelManagerLocal::GetModelPolygon: invalid model handle\n" );
		return false;
	}

	//puncho start - OQ-B4: an id, looked up and range-checked: a contact from an older save holds a truncated address
	const cm_model_t* cm = models[model];
	if( polygonNum < 0 || polygonNum >= cm->numPolygonIds )
	{
		common->Printf( "idCollisionModelManagerLocal::GetModelPolygon: invalid polygon number\n" );
		return false;
	}
	poly = cm->polygonsById[ polygonNum ];
	//puncho end
	winding.Clear();
	for( i = 0; i < poly->numEdges; i++ )
	{
		edgeNum = poly->edges[i];
		winding += models[model]->vertices[ models[model]->edges[abs( edgeNum )].vertexNum[INT32_SIGNBITSET( edgeNum )] ].p;
	}

	return true;
}

/*
==================
idCollisionModelManagerLocal::LoadModel
==================
*/
//puncho start - R1.3: separate load status from handle 0 and keep every append below the trace slot
bool idCollisionModelManagerLocal::LoadModel( const char* modelName, const bool precache, cmHandle_t& outHandle )
{
	int handle;

	handle = FindModel( modelName );
	if( handle >= 0 )
	{
		outHandle = handle;
		return true;
	}

	if( numModels >= CM_MODEL_MAX_NORMAL )
	{
		common->Error( "idCollisionModelManagerLocal::LoadModel: %s: collision model %d refused, %d loaded (CM_MODEL_MAX_NORMAL %d of MAX_CM_MODELS %d)", modelName, numModels + 1, numModels, CM_MODEL_MAX_NORMAL, MAX_CM_MODELS );
		return false;
	}

	ID_TIME_T sourceTimeStamp;

	if( gltfManager::IsGltfFile( modelName ) )
	{
		int id;
		idStr tmp;
		idStr file = modelName;
		gltfManager::ExtractIdentifier( file, id, tmp );

		// the time the render model has and the cache file stores: the newest of the .gltf and its buffer files. With the
		// .gltf's own time a newer .bin made every load refuse the file here and take it in LoadRenderModel, and a later
		// change of the .bin alone was never noticed.
		sourceTimeStamp = idRenderModelGLTF::GetSourceTimestamp( file );
	}
	else
	{
		sourceTimeStamp = fileSystem->GetTimestamp( modelName );
	}

	if( models == NULL )
	{
		// raynorpat: best clear this if there are no models ( hit by dmap )
		maxModels = CM_MODEL_MAX_NORMAL;
		numModels = 0;
		models = ( cm_model_t** ) Mem_ClearedAlloc( MAX_CM_MODELS * sizeof( cm_model_t* ), TAG_COLLISION );
	}

	// Check companion .cm (or stripped .cmb / legacy .bcm) first so binary .cm loads directly without stale .bcmodel drift.
	const int firstModel = numModels;
	if( LoadCollisionModelFile( modelName, 0, 0 ) )
	{
		handle = FindModel( modelName );
		if( handle >= 0 && handle < numModels )
		{
			if( cvarSystem->GetCVarBool( "fs_buildresources" ) )
			{
				fileSystem->AddCollisionPreload( modelName );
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

	models[ numModels ] = LoadBinaryModel( modelName, sourceTimeStamp );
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

	// A shipped game cannot convert a render model at the precache, and need not: its cache files are in the archives.
	// A tree of loose files can and must: left for the first LoadModel that is not a precache, a model whose cache file is
	// missing or old was built and written in the game tic of its first spawn ( the write alone 0.7 to 1.8 ms, and two
	// of 180 measured took 68 and 84 ms ).
	// The price: a static mesh under a model* key is now converted, written and from then on loaded at each level load
	// that names it, also where no spawn takes its collision from the mesh ( a def with size, mins and maxs or a
	// clipmodel of its own; a key like model_gib ): at most 84 of the 1,107 def-named meshes of the stock game, each
	// one model slot and one conversion a tree. No rule at the precache can tell the two kinds apart: a map entity's
	// keys are cached before its def is merged, and every entity class has its own rule.
	if( precache && fileSystem->InProductionMode() )
	{
		return false;
	}

	// try to load a .ASE or .LWO model and convert it to a collision model
	models[ numModels ] = LoadRenderModel( modelName, sourceTimeStamp );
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
bool idCollisionModelManagerLocal::TrmFromModel_r( idTraceModel& trm, cm_node_t* node )
{
	cm_polygonRef_t* pref;
	cm_polygon_t* p;
	int i;

	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			p = pref->p;

			if( p->checkcount == checkCount )
			{
				continue;
			}

			p->checkcount = checkCount;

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
		if( !TrmFromModel_r( trm, node->children[1] ) )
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
					 model->name.c_str(), reason );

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
		common->Printf( "idCollisionModelManagerLocal::TrmFromModel: model %s has too many edges%s%s.\n", model->name.c_str(),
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
	NextCheckCount();
	if( !TrmFromModel_r( trm, model->node ) )
	{
		// TrmFromModel_r stops at the first polygon that does not fit: with room left for a polygon, it was its edge count
		const char* reason = ( trm.numPolys >= MAX_TRACEMODEL_POLYS ) ? "too many polygons" : "a polygon with too many edges";
		const char* backSidedMat = CM_FindBackSidedMaterial_r( model->node );
		common->Printf( "idCollisionModelManagerLocal::TrmFromModel: model %s has %s%s%s.\n", model->name.c_str(), reason,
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

static void CM_ClearNodeCheckCounts_r( cm_node_t* node )
{
	while( node != NULL )
	{
		for( cm_polygonRef_t* ref = node->polygons; ref; ref = ref->next )
		{
			ref->p->checkcount = 0;
		}
		for( cm_brushRef_t* ref = node->brushes; ref; ref = ref->next )
		{
			ref->b->checkcount = 0;
		}
		if( node->planeType == -1 )
		{
			break;
		}
		CM_ClearNodeCheckCounts_r( node->children[0] );
		node = node->children[1];
	}
}

void idCollisionModelManagerLocal::ClearCheckCounts()
{
	const uint64 start = Sys_Microseconds();
	int cleared = 0;
	if( models != NULL )
	{
		// Clear full capacity: a later trace model may use previously inactive vertices/edges.
		// Its edges include slot numEdges; ordinary models count the dummy edge in numEdges.
		for( int i = 0; i <= maxModels; i++ )
		{
			cm_model_t* model = models[i];
			if( model == NULL )
			{
				continue;
			}
			for( int j = 0; j < model->maxVertices; j++ )
			{
				model->vertices[j].checkcount = 0;
			}
			for( int j = 0; j < model->maxEdges; j++ )
			{
				model->edges[j].checkcount = 0;
			}
			CM_ClearNodeCheckCounts_r( model->node );
			cleared++;
		}
	}
	for( int i = 0; i < MAX_TRACEMODEL_POLYS; i++ )
	{
		if( trmPolygons[i] != NULL )
		{
			trmPolygons[i]->p->checkcount = 0;
		}
	}
	if( trmBrushes[0] != NULL )
	{
		trmBrushes[0]->b->checkcount = 0;
	}
	common->Printf( "checkCount wrapped: %d models cleared in %d us\n", cleared, ( int )( Sys_Microseconds() - start ) );
}

void idCollisionModelManagerLocal::NextCheckCount()
{
	if( ++checkCount == 0 )
	{
		ClearCheckCounts();
		checkCount = 1;
	}
}
