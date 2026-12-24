/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2015 Robert Beckebans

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

===============================================================================
*/

#ifndef __COLLISIONMODEL_LOCAL_H__
#define __COLLISIONMODEL_LOCAL_H__

#include "CollisionModel.h"
#include <climits>
#include <new>
#include <type_traits>
#include <unordered_set>

struct cm_fileSlab_t;
struct ubcHeader_t;
class idBinContainerReader;
class idBinContainerWriter;

#define MIN_NODE_SIZE						64.0f
#define MAX_NODE_POLYGONS					128
#define CM_MAX_POLYGON_EDGES				64
#define CM_MAX_BRUSH_PLANES					4096
#define CM_MAX_BSP_TREE_DEPTH				512
#define CIRCLE_APPROXIMATION_LENGTH			64.0f

//puncho start - R1.3: reserve the last slot so ordinary loads never overwrite the trace model
// Use the whole bit width like entity numbers (d3xp/Game_local.h GENTITYNUM_BITS); world 0 is among ordinary handles [0, CM_MODEL_MAX_NORMAL).
// The last slot is SetupTrmModel's reusable scratch model, which no load reaches.
// cmHandle_t stays a plain int, never saved or sent: saves store model names.
#define CM_MODEL_BITS						13
#define MAX_CM_MODELS						( 1 << CM_MODEL_BITS )
#define CM_MODEL_WORLD						0
#define CM_MODEL_TRACE						( MAX_CM_MODELS - 1 )
#define CM_MODEL_MAX_NORMAL					( MAX_CM_MODELS - 1 )
compile_time_assert( CM_MODEL_TRACE == CM_MODEL_MAX_NORMAL );
compile_time_assert( CM_MODEL_WORLD < CM_MODEL_MAX_NORMAL );
//puncho end

#define VERTEX_HASH_BOXSIZE					(1<<6)	// must be power of 2
#define VERTEX_HASH_SIZE					(VERTEX_HASH_BOXSIZE*VERTEX_HASH_BOXSIZE)
#define EDGE_HASH_SIZE						(1<<14)

#define NODE_BLOCK_SIZE_SMALL				8
#define NODE_BLOCK_SIZE_LARGE				256
#define REFERENCE_BLOCK_SIZE_SMALL			8
#define REFERENCE_BLOCK_SIZE_LARGE			256

#define MAX_WINDING_LIST					128		// quite a few are generated at times
#define INTEGRAL_EPSILON					0.01f
#define VERTEX_EPSILON						0.1f
#define CHOP_EPSILON						0.1f


typedef struct cm_windingList_s
{
	int					numWindings;			// number of windings
	idFixedWinding		w[MAX_WINDING_LIST];	// windings
	idVec3				normal;					// normal for all windings
	idBounds			bounds;					// bounds of all windings in list
	idVec3				origin;					// origin for radius
	float				radius;					// radius relative to origin for all windings
	int					contents;				// winding surface contents
	int					primitiveNum;			// number of primitive the windings came from
} cm_windingList_t;

/*
===============================================================================

Collision model

===============================================================================
*/

typedef struct cm_vertex_s
{
	idVec3					p;					// vertex point
} cm_vertex_t;
static_assert( sizeof( cm_vertex_t ) == 12, "cm_vertex_t must be 12 bytes" );

typedef struct cm_edge_s
{
	unsigned short			internal;			// a trace model can never collide with internal edges
	unsigned short			numUsers;			// number of polygons using this edge
	int						vertexNum[2];		// start and end point of edge
	idVec3					normal;				// edge normal
} cm_edge_t;
static_assert( sizeof( cm_edge_t ) == 24, "cm_edge_t must be 24 bytes" );

typedef struct cm_polygonBlock_s
{
	int						bytesRemaining;
	byte* 					next;
	byte*					end;
} cm_polygonBlock_t;

typedef struct cm_polygon_s
{
	idBounds				bounds;				// polygon bounds
	int						checkIndex;			// dense per-model index [0..numCheckPolys-1] for thread-local stamp tables
	int						contents;			// contents behind polygon
	const idMaterial* 		material;			// material
	idPlane					plane;				// polygon plane
	int						numEdges;			// number of edges
	int						edges[1];			// variable sized, indexes into cm_edge_t list
} cm_polygon_t;

typedef struct cm_polygonRef_s
{
	cm_polygon_t* 			p;					// pointer to polygon
	struct cm_polygonRef_s* next;				// next polygon in chain
} cm_polygonRef_t;

typedef struct cm_polygonRefBlock_s
{
	cm_polygonRef_t* 		nextRef;			// next polygon reference in block
	struct cm_polygonRefBlock_s* next;			// next block with polygon references
} cm_polygonRefBlock_t;

typedef struct cm_brushBlock_s
{
	int						bytesRemaining;
	byte* 					next;
	byte*					end;
} cm_brushBlock_t;

typedef struct cm_brush_s
{
	cm_brush_s()
	{
		checkIndex = -1;
		contents = 0;
		material = NULL;
		primitiveNum = 0;
		numPlanes = 0;
	}
	int						checkIndex;			// dense per-model index [0..numCheckBrushes-1] for thread-local stamp tables
	idBounds				bounds;				// brush bounds
	int						contents;			// contents of brush
	const idMaterial* 		material;			// material
	int						primitiveNum;		// number of brush primitive
	int						numPlanes;			// number of bounding planes
	idPlane					planes[1];			// variable sized
} cm_brush_t;

static_assert( sizeof( cm_polygonBlock_t ) % alignof( cm_polygon_t ) == 0, "cm_polygonBlock_t must preserve cm_polygon_t alignment" );
static_assert( sizeof( cm_brushBlock_t ) % alignof( cm_brush_t ) == 0, "cm_brushBlock_t must preserve cm_brush_t alignment" );

static ID_INLINE size_t CM_AlignedPolygonSize( int numEdges )
{
	const size_t raw = sizeof( cm_polygon_t ) + ( size_t )( Max( numEdges, 1 ) - 1 ) * sizeof( int );
	return ( raw + alignof( cm_polygon_t ) - 1 ) & ~( alignof( cm_polygon_t ) - 1 );
}

static ID_INLINE size_t CM_AlignedBrushSize( int numPlanes )
{
	const size_t raw = sizeof( cm_brush_t ) + ( size_t )( Max( numPlanes, 1 ) - 1 ) * sizeof( idPlane );
	return ( raw + alignof( cm_brush_t ) - 1 ) & ~( alignof( cm_brush_t ) - 1 );
}

typedef struct cm_brushRef_s
{
	cm_brush_t* 			b;					// pointer to brush
	struct cm_brushRef_s* 	next;				// next brush in chain
} cm_brushRef_t;

typedef struct cm_brushRefBlock_s
{
	cm_brushRef_t* 			nextRef;			// next brush reference in block
	struct cm_brushRefBlock_s* next;			// next block with brush references
} cm_brushRefBlock_t;

typedef struct cm_node_s
{
	int						planeType;			// node axial plane type
	float					planeDist;			// node plane distance
	cm_polygonRef_t* 		polygons;			// polygons in node
	cm_brushRef_t* 			brushes;			// brushes in node
	struct cm_node_s* 		parent;				// parent of this node
	struct cm_node_s* 		children[2];		// node children
} cm_node_t;

typedef struct cm_nodeBlock_s
{
	cm_node_t* 				nextNode;			// next node in block
	struct cm_nodeBlock_s* next;				// next block with nodes
} cm_nodeBlock_t;

typedef struct cm_model_s
{
	idStr					name;				// model name
	idBounds				bounds;				// model bounds
	int						contents;			// all contents of the model ored together
	bool					isConvex;			// set if model is convex
	// model geometry
	int						maxVertices;		// size of vertex array
	int						numVertices;		// number of vertices
	cm_vertex_t* 			vertices;			// array with all vertices used by the model
	int						maxEdges;			// size of edge array
	int						numEdges;			// number of edges
	cm_edge_t* 				edges;				// array with all edges used by the model
	cm_node_t* 				node;				// first node of spatial subdivision
	// blocks with allocated memory
	cm_nodeBlock_t* 		nodeBlocks;			// list with blocks of nodes
	cm_polygonRefBlock_t* 	polygonRefBlocks;	// list with blocks of polygon references
	cm_brushRefBlock_t* 	brushRefBlocks;		// list with blocks of brush references
	cm_polygonBlock_t* 		polygonBlock;		// memory block with all polygons
	cm_brushBlock_t* 		brushBlock;			// memory block with all brushes
	//puncho start - OQ-B4: polygon ids, a contact's modelFeature for a polygon. Numbered once the model is final, in
	// the order WriteBinaryModelToFile stores the polygons, so a model read back from its .bcm keeps them
	int						maxPolygonIds;		// size of the id table
	int						numPolygonIds;		// ids given; in the trace model slot the first numPolygons are in use
	cm_polygon_t** 			polygonsById;		// polygon id -> polygon
	idHashIndex				polygonIdHash;		// polygon address -> id, keyed by CM_PolygonIdKey
	//puncho end
	// WP-CQ4: dense per-model checkIndex table sizes (immutable after AssignCheckIndices)
	int						numCheckPolys = 0;
	int						numCheckBrushes = 0;
	// statistics
	int						numPolygons;
	int						polygonMemory;
	int						numBrushes;
	int						brushMemory;
	int						numNodes;
	int						numBrushRefs;
	int						numPolygonRefs;
	int						numInternalEdges;
	int						numSharpEdges;
	int						numRemovedPolys;
	int						numMergedPolys;
	int64					usedMemory;
	// WP-BC1: single-slab UBC1 ownership (non-NULL when backed by a shared cm_fileSlab_t)
	cm_fileSlab_t*			fileSlab = NULL;
	const char*				slabName = NULL;
	const char*				GetName() const
	{
		return ( slabName != NULL ) ? slabName : name.c_str();
	}
} cm_model_t;

/*
===============================================================================

Per-worker collision query context & local visited-set helper (WP-CQ4)

===============================================================================
*/

struct cmSideCacheEntry_t
{
	uint32					stamp;
	uint32					side;
	uint32					sideSet;
};
static_assert( sizeof( cmSideCacheEntry_t ) == 12, "cmSideCacheEntry_t must be 12 bytes" );

struct alignas( 128 ) cmQueryContext_t
{
	uint32					checkCount = 0;

	uint32*					polyStamps = NULL;
	int						polyStampsCap = 0;

	uint32*					brushStamps = NULL;
	int						brushStampsCap = 0;

	cmSideCacheEntry_t*		vertexSideCache = NULL;
	int						vertexSideCap = 0;

	cmSideCacheEntry_t*		edgeSideCache = NULL;
	int						edgeSideCap = 0;

	// Per-context reusable trace model (avoids shared models[CM_MODEL_TRACE])
	cm_model_t*				trmModel = NULL;
	cm_polygonRef_t*		trmPolygons[ MAX_TRACEMODEL_POLYS ] = {};
	cm_brushRef_t*			trmBrushes[ 1 ] = {};
	const idMaterial*		trmMaterial = NULL;

	bool					isMainCtx = false;
#ifdef _DEBUG
	bool					debugEntered = false;
#endif
#if !defined( ID_RETAIL )
	bool					selfTestFullTraversal = false;
#endif

	cmQueryContext_t() = default;
	cmQueryContext_t( const cmQueryContext_t& ) = delete;
	cmQueryContext_t& operator=( const cmQueryContext_t& ) = delete;

	~cmQueryContext_t()
	{
		if( polyStamps != NULL )
		{
			Mem_FreeAligned( polyStamps );
			polyStamps = NULL;
		}
		if( brushStamps != NULL )
		{
			Mem_FreeAligned( brushStamps );
			brushStamps = NULL;
		}
		if( vertexSideCache != NULL )
		{
			Mem_FreeAligned( vertexSideCache );
			vertexSideCache = NULL;
		}
		if( edgeSideCache != NULL )
		{
			Mem_FreeAligned( edgeSideCache );
			edgeSideCache = NULL;
		}
		polyStampsCap = 0;
		brushStampsCap = 0;
		vertexSideCap = 0;
		edgeSideCap = 0;
	}

	ID_INLINE void ResetStamps()
	{
		if( polyStamps != NULL && polyStampsCap > 0 )
		{
			memset( polyStamps, 0, ( size_t )polyStampsCap * sizeof( uint32 ) );
		}
		if( brushStamps != NULL && brushStampsCap > 0 )
		{
			memset( brushStamps, 0, ( size_t )brushStampsCap * sizeof( uint32 ) );
		}
		if( vertexSideCache != NULL && vertexSideCap > 0 )
		{
			memset( vertexSideCache, 0, ( size_t )vertexSideCap * sizeof( cmSideCacheEntry_t ) );
		}
		if( edgeSideCache != NULL && edgeSideCap > 0 )
		{
			memset( edgeSideCache, 0, ( size_t )edgeSideCap * sizeof( cmSideCacheEntry_t ) );
		}
	}

	// Advances checkCount by 2 so every query owns two distinct non-zero stamps:
	//   initStamp = checkCount - 1 (odd: side-cache reset for this query, edge/vertex still active)
	//   doneStamp = checkCount     (even: polygon/brush/edge/vertex fully checked)
	// On wrap past 0xFFFFFFFEu, resets ONLY this context's stamp arrays to 0 and restarts at 2u.
	ID_INLINE uint32 NextCheckCount()
	{
		if( checkCount >= 0xFFFFFFFEu )
		{
			ResetStamps();
			checkCount = 2u;
			return checkCount;
		}
		checkCount += 2u;
		return checkCount;
	}

	template< typename T >
	static void GrowAlignedBuffer( T*& ptr, int& cap, int needed )
	{
		if( needed <= cap )
		{
			return;
		}
		int newCap = ( cap > 0 ) ? cap : needed;
		while( newCap < needed )
		{
			newCap = ( newCap <= ( INT_MAX / 2 ) ) ? ( newCap * 2 ) : needed;
		}
		const size_t bytes = ( size_t )newCap * sizeof( T );
		T* newBuf = ( T* )Mem_AllocAligned( bytes, 64, TAG_COLLISION );
		memset( newBuf, 0, bytes );
		if( ptr != NULL )
		{
			Mem_FreeAligned( ptr );
		}
		ptr = newBuf;
		cap = newCap;
	}

	void EnsureModelCapacity( const cm_model_t* model )
	{
		if( model == NULL )
		{
			return;
		}
		GrowAlignedBuffer( polyStamps, polyStampsCap, model->numCheckPolys );
		GrowAlignedBuffer( brushStamps, brushStampsCap, model->numCheckBrushes );
		GrowAlignedBuffer( vertexSideCache, vertexSideCap, model->numVertices );
		// +1 covers trace models whose edges occupy [1 .. numEdges] inclusive
		const int neededEdges = ( model->numEdges > 0 ) ? ( model->numEdges + 1 ) : 0;
		GrowAlignedBuffer( edgeSideCache, edgeSideCap, neededEdges );
	}
};
static_assert( alignof( cmQueryContext_t ) >= 128, "cmQueryContext_t must be >= 128-byte aligned" );

// Local visited-pointer set for non-query traversals (build/merge/write/debug/checkIndex assignment).
// Uses an inline 64-entry stack buffer for small traversals (zero heap allocs) and spills to std::unordered_set.
struct cmVisitedSet_t
{
	static constexpr int				SMALL_CAP = 64;
	const void*							smallItems[ SMALL_CAP ];
	int									smallCount = 0;
	std::unordered_set< const void* >*	overflow = NULL;

	cmVisitedSet_t() = default;
	cmVisitedSet_t( const cmVisitedSet_t& ) = delete;
	cmVisitedSet_t& operator=( const cmVisitedSet_t& ) = delete;

	~cmVisitedSet_t()
	{
		delete overflow;
	}

	void Reserve( int expected )
	{
		if( expected > SMALL_CAP && overflow == NULL )
		{
			overflow = new( TAG_COLLISION ) std::unordered_set< const void* >();
			overflow->reserve( ( size_t )expected );
			for( int i = 0; i < smallCount; i++ )
			{
				overflow->insert( smallItems[ i ] );
			}
		}
	}

	// Returns true if ptr was not yet visited (and records it as visited).
	bool Visit( const void* ptr )
	{
		if( overflow != NULL )
		{
			return overflow->insert( ptr ).second;
		}
		for( int i = 0; i < smallCount; i++ )
		{
			if( smallItems[ i ] == ptr )
			{
				return false;
			}
		}
		if( smallCount < SMALL_CAP )
		{
			smallItems[ smallCount++ ] = ptr;
			return true;
		}
		overflow = new( TAG_COLLISION ) std::unordered_set< const void* >();
		overflow->reserve( 256 );
		for( int i = 0; i < smallCount; i++ )
		{
			overflow->insert( smallItems[ i ] );
		}
		return overflow->insert( ptr ).second;
	}

	// Removes a freed pointer so subsequent allocator address reuse is treated as unvisited.
	void Erase( const void* ptr )
	{
		if( overflow != NULL )
		{
			overflow->erase( ptr );
			return;
		}
		for( int i = 0; i < smallCount; i++ )
		{
			if( smallItems[ i ] == ptr )
			{
				smallItems[ i ] = smallItems[ --smallCount ];
				return;
			}
		}
	}
};

/*
===============================================================================

Data used during collision detection calculations

===============================================================================
*/

typedef struct cm_trmVertex_s
{
	int used;										// true if this vertex is used for collision detection
	idVec3 p;										// vertex position
	idVec3 endp;									// end point of vertex after movement
	int polygonSide;								// side of polygon this vertex is on (rotational collision)
	idPluecker pl;									// pluecker coordinate for vertex movement
	idVec3 rotationOrigin;							// rotation origin for this vertex
	idBounds rotationBounds;						// rotation bounds for this vertex
} cm_trmVertex_t;

typedef struct cm_trmEdge_s
{
	int used;										// true when vertex is used for collision detection
	idVec3 start;									// start of edge
	idVec3 end;										// end of edge
	int vertexNum[2];								// indexes into cm_traceWork_t->vertices
	idPluecker pl;									// pluecker coordinate for edge
	idVec3 cross;									// (z,-y,x) of cross product between edge dir and movement dir
	idBounds rotationBounds;						// rotation bounds for this edge
	idPluecker plzaxis;								// pluecker coordinate for rotation about the z-axis
	unsigned short bitNum;							// vertex bit number
} cm_trmEdge_t;

typedef struct cm_trmPolygon_s
{
	int used;
	idPlane plane;									// polygon plane
	int numEdges;									// number of edges
	int edges[MAX_TRACEMODEL_POLYEDGES];			// index into cm_traceWork_t->edges
	idBounds rotationBounds;						// rotation bounds for this polygon
} cm_trmPolygon_t;

typedef struct cm_traceWork_s
{
	int numVerts;
	cm_trmVertex_t vertices[MAX_TRACEMODEL_VERTS];	// trm vertices
	int numEdges;
	cm_trmEdge_t edges[MAX_TRACEMODEL_EDGES + 1];		// trm edges
	int numPolys;
	cm_trmPolygon_t polys[MAX_TRACEMODEL_POLYS];	// trm polygons
	cmQueryContext_t* ctx;							// per-worker collision query context
	const cm_model_t* model;						// model colliding with
	idVec3 start;									// start of trace
	idVec3 end;										// end of trace
	idVec3 dir;										// trace direction
	idBounds bounds;								// bounds of full trace
	idBounds size;									// bounds of transformed trm relative to start
	idVec3 extents;									// largest of abs(size[0]) and abs(size[1]) for BSP trace
	int contents;									// ignore polygons that do not have any of these contents flags
	trace_t trace;									// collision detection result

	bool rotation;									// true if calculating rotational collision
	bool pointTrace;								// true if only tracing a point
	bool positionTest;								// true if not tracing but doing a position test
	bool isConvex;									// true if the trace model is convex
	bool axisIntersectsTrm;							// true if the rotation axis intersects the trace model
	bool getContacts;								// true if retrieving contacts
	bool quickExit;									// set to quickly stop the collision detection calculations

	idVec3 origin;									// origin of rotation in model space
	idVec3 axis;									// rotation axis in model space
	idMat3 matrix;									// rotates axis of rotation to the z-axis
	float angle;									// angle for rotational collision
	float maxTan;									// max tangent of half the positive angle used instead of fraction
	float radius;									// rotation radius of trm start
	idRotation modelVertexRotation;					// inverse rotation for model vertices

	contactInfo_t* contacts;						// array with contacts
	int maxContacts;								// max size of contact array
	int numContacts;								// number of contacts found

	idPlane heartPlane1;							// polygons should be near anough the trace heart planes
	float maxDistFromHeartPlane1;
	idPlane heartPlane2;
	float maxDistFromHeartPlane2;
	idPluecker polygonEdgePlueckerCache[CM_MAX_POLYGON_EDGES + 1];
	idPluecker polygonVertexPlueckerCache[CM_MAX_POLYGON_EDGES + 1];
	idVec3 polygonRotationOriginCache[CM_MAX_POLYGON_EDGES + 1];
} cm_traceWork_t;

/*
===============================================================================

Collision Map

===============================================================================
*/

typedef struct cm_procNode_s
{
	idPlane plane;
	int children[2];				// negative numbers are (-1 - areaNumber), 0 = solid
} cm_procNode_t;

class idCollisionModelManagerLocal : public idCollisionModelManager
{
public:
	idCollisionModelManagerLocal();
	virtual ~idCollisionModelManagerLocal();

	int GetNumModels() const { return numModels; }
	int GetMaxModels() const { return maxModels; }	//puncho - R1.3: expose ordinary capacity, including the cleared state
	int64			GetModelMemory() const;
	int64			GetPolygonIdMemory() const;
#if !defined( ID_RETAIL )
	void SelfTest( int count, int seed );
	unsigned int SelfTestDigest( int count, int seed );
#endif
	// load collision models from a map file
	void			LoadMap( const idMapFile* mapFile, bool ignoreOldCollisionFile );
	bool			LoadMapChecked( const idMapFile* mapFile, bool ignoreOldCollisionFile ); //puncho - TC1
	// frees all the collision models
	void			FreeMap();
	bool			IsMapLoaded() const
	{
		return loaded != 0;
	}

	void			Preload( const char* mapName );
	//puncho start - R1.3: true sets outHandle, the world's 0 included; false leaves it unchanged
	bool			LoadModel( const char* modelName, const bool precache, cmHandle_t& outHandle );
	//puncho end
	bool			LoadScaledModel( const char* modelName, const idVec3& scale, const bool precache, cmHandle_t& outHandle );
	// sets up a trace model for collision with other trace models
	cmHandle_t		SetupTrmModel( const idTraceModel& trm, const idMaterial* material );
	// create trace model from a collision model, returns true if succesfull
	bool			TrmFromModel( const char* modelName, idTraceModel& trm );

	virtual int		PointContents( const idVec3 p, cmHandle_t model );
	virtual int		TransformedPointContentsMask( const idVec3& p, int contentMask, cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis );

	// name of the model
	const char* 	GetModelName( cmHandle_t model ) const;
	// bounds of the model
	bool			GetModelBounds( cmHandle_t model, idBounds& bounds ) const;
	// all contents flags of brushes and polygons ored together
	bool			GetModelContents( cmHandle_t model, int& contents ) const;
	// number of vertices of a model
	int				GetModelNumVertices( cmHandle_t model ) const;
	// number of polygons of a model
	int				GetModelNumPolygons( cmHandle_t model ) const;
	// get the vertex of a model
	bool			GetModelVertex( cmHandle_t model, int vertexNum, idVec3& vertex ) const;
	// get the edge of a model
	bool			GetModelEdge( cmHandle_t model, int edgeNum, idVec3& start, idVec3& end ) const;
	// get the polygon of a model
	bool			ExportModel( cmHandle_t handle, int mask, struct cmWorldSnapshot_t& snapshot, int& failedPolygon ) const;
	bool			ExportModelTransformed( cmHandle_t handle, int mask, const idVec3& origin, const idMat3& axis, struct cmWorldSnapshot_t& snapshot, int& failedPolygon, bool append ) const;
	bool			GetModelPolygon( cmHandle_t model, int polygonNum, idFixedWinding& winding ) const;

	// translates a trm and reports the first collision if any
	void			Translation( trace_t* results, const idVec3& start, const idVec3& end,
								 const idTraceModel* trm, const idMat3& trmAxis, int contentMask,
								 cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis );
	// rotates a trm and reports the first collision if any
	void			Rotation( trace_t* results, const idVec3& start, const idRotation& rotation,
							  const idTraceModel* trm, const idMat3& trmAxis, int contentMask,
							  cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis );
	// returns the contents the trm is stuck in or 0 if the trm is in free space
	int				Contents( const idVec3& start,
							  const idTraceModel* trm, const idMat3& trmAxis, int contentMask,
							  cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis );
	// stores all contact points of the trm with the model, returns the number of contacts
	int				Contacts( contactInfo_t* contacts, const int maxContacts, const idVec3& start, const idVec6& dir, const float depth,
							  const idTraceModel* trm, const idMat3& trmAxis, int contentMask,
							  cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis );
	// test collision detection
	void			DebugOutput( const idVec3& origin );
	// draw a model
	void			DrawModel( cmHandle_t model, const idVec3& origin, const idMat3& axis,
							   const idVec3& viewOrigin, const float radius );
	// print model information, use -1 handle for accumulated model info
	void			ModelInfo( cmHandle_t model );
	// list all loaded models
	void			ListModels();
	// write a collision model file for the map entity
	bool			WriteCollisionModelForMapEntity( const idMapEntity* mapEnt, const char* filename, const bool testTraceModel = true );

	// WP-CQ4: thread-safe per-worker collision query context API
	cmQueryContext_t*	AllocQueryContext() const;
	void				FreeQueryContext( cmQueryContext_t* ctx ) const;
	cmHandle_t			SetupTrmModelWithContext( cmQueryContext_t* ctx, const idTraceModel& trm, const idMaterial* material ) const;
	void				TranslationWithContext( cmQueryContext_t* ctx, trace_t* results, const idVec3& start, const idVec3& end,
												const idTraceModel* trm, const idMat3& trmAxis, int contentMask,
												cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis ) const;
	void				RotationWithContext( cmQueryContext_t* ctx, trace_t* results, const idVec3& start, const idRotation& rotation,
											 const idTraceModel* trm, const idMat3& trmAxis, int contentMask,
											 cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis ) const;
	int					ContentsWithContext( cmQueryContext_t* ctx, const idVec3& start,
											 const idTraceModel* trm, const idMat3& trmAxis, int contentMask,
											 cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis ) const;
	int					ContactsWithContext( cmQueryContext_t* ctx, contactInfo_t* contacts, const int maxContacts,
											 const idVec3& start, const idVec6& dir, const float depth,
											 const idTraceModel* trm, const idMat3& trmAxis, int contentMask,
											 cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis ) const;
	bool				GetModelVertexWithContext( cmQueryContext_t* ctx, cmHandle_t model, int vertexNum, idVec3& vertex ) const;
	bool				GetModelEdgeWithContext( cmQueryContext_t* ctx, cmHandle_t model, int edgeNum, idVec3& start, idVec3& end ) const;
	bool				GetModelPolygonWithContext( cmQueryContext_t* ctx, cmHandle_t model, int polygonNum, idFixedWinding& winding ) const;

	// WP-BC1 / WP-CQ6: UBC1 single-slab container I/O and verification/dump commands
	bool			WriteUbcCollisionModelsFile( const char* relPath, const char* basePath, const char assetType[4],
												 cm_model_t* const* modelArray, int modelCount, unsigned int mapFileCRC,
												 bool fromSourceCache, ID_TIME_T sourceTimestamp, uint64 sourceLength,
												 bool durableSync, idStr* outError = NULL );
	bool			LoadUbcCollisionModelsFromFile( idFile* file, const char expectedAssetType[4], unsigned int expectedMapCRC,
													cm_model_t** outModels, int maxOutModels, int& outNumModels, idStr* outError = NULL );
	void			VerifyBinaryCommand( const idCmdArgs& args );
	void			DumpTextCommand( const idCmdArgs& args );
	void			FreeCollisionModelPublic( cm_model_t* model ) { FreeModel( model ); }
	void			CalculateEdgeNormalsPublic( cm_model_t* model, cm_node_t* node ) { CalculateEdgeNormals( model, node ); }

private:			// CollisionMap_translate.cpp
	int				TranslateEdgeThroughEdge( idVec3& cross, idPluecker& l1, idPluecker& l2, float* fraction ) const;
	void			TranslateTrmEdgeThroughPolygon( cm_traceWork_t* tw, const cm_polygon_t* poly, cm_trmEdge_t* trmEdge ) const;
	void			TranslateTrmVertexThroughPolygon( cm_traceWork_t* tw, const cm_polygon_t* poly, cm_trmVertex_t* v, int bitNum ) const;
	void			TranslatePointThroughPolygon( cm_traceWork_t* tw, const cm_polygon_t* poly, cm_trmVertex_t* v ) const;
	void			TranslateVertexThroughTrmPolygon( cm_traceWork_t* tw, cm_trmPolygon_t* trmpoly, const cm_polygon_t* poly, const cm_vertex_t* v, cmSideCacheEntry_t* vCache, idVec3& endp, idPluecker& pl ) const;
	bool			TranslateTrmThroughPolygon( cm_traceWork_t* tw, const cm_polygon_t* p ) const;
	void			SetupTranslationHeartPlanes( cm_traceWork_t* tw ) const;
	void			SetupTrm( cm_traceWork_t* tw, const idTraceModel* trm ) const;
	void			TranslationInternal( cmQueryContext_t* ctx, trace_t* results, const idVec3& start, const idVec3& end,
										 const idTraceModel* trm, const idMat3& trmAxis, int contentMask,
										 cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis,
										 bool getContacts, contactInfo_t* contacts, int maxContacts, int* outNumContacts ) const;

private:			// CollisionMap_rotate.cpp
	int				CollisionBetweenEdgeBounds( cm_traceWork_t* tw, const idVec3& va, const idVec3& vb,
			const idVec3& vc, const idVec3& vd, float tanHalfAngle,
			idVec3& collisionPoint, idVec3& collisionNormal ) const;
	int				RotateEdgeThroughEdge( cm_traceWork_t* tw, const idPluecker& pl1,
										   const idVec3& vc, const idVec3& vd,
										   const float minTan, float& tanHalfAngle ) const;
	int				EdgeFurthestFromEdge( cm_traceWork_t* tw, const idPluecker& pl1,
										  const idVec3& vc, const idVec3& vd,
										  float& tanHalfAngle, float& dir ) const;
	void			RotateTrmEdgeThroughPolygon( cm_traceWork_t* tw, const cm_polygon_t* poly, cm_trmEdge_t* trmEdge ) const;
	int				RotatePointThroughPlane( const cm_traceWork_t* tw, const idVec3& point, const idPlane& plane,
			const float angle, const float minTan, float& tanHalfAngle ) const;
	int				PointFurthestFromPlane( const cm_traceWork_t* tw, const idVec3& point, const idPlane& plane,
											const float angle, float& tanHalfAngle, float& dir ) const;
	int				RotatePointThroughEpsilonPlane( const cm_traceWork_t* tw, const idVec3& point, const idVec3& endPoint,
			const idPlane& plane, const float angle, const idVec3& origin,
			float& tanHalfAngle, idVec3& collisionPoint, idVec3& endDir ) const;
	void			RotateTrmVertexThroughPolygon( cm_traceWork_t* tw, const cm_polygon_t* poly, cm_trmVertex_t* v, int vertexNum ) const;
	void			RotateVertexThroughTrmPolygon( cm_traceWork_t* tw, cm_trmPolygon_t* trmpoly, const cm_polygon_t* poly,
			const cm_vertex_t* v, idVec3& rotationOrigin ) const;
	bool			RotateTrmThroughPolygon( cm_traceWork_t* tw, const cm_polygon_t* p ) const;
	void			BoundsForRotation( const idVec3& origin, const idVec3& axis, const idVec3& start, const idVec3& end, idBounds& bounds ) const;
	void			Rotation180( cmQueryContext_t* ctx, trace_t* results, const idVec3& rorg, const idVec3& axis,
								 const float startAngle, const float endAngle, const idVec3& start,
								 const idTraceModel* trm, const idMat3& trmAxis, int contentMask,
								 cmHandle_t model, const idVec3& origin, const idMat3& modelAxis ) const;

private:			// CollisionMap_contents.cpp
	bool			TestTrmVertsInBrush( cm_traceWork_t* tw, const cm_brush_t* b ) const;
	bool			TestTrmInPolygon( cm_traceWork_t* tw, const cm_polygon_t* p ) const;
	const cm_node_t* PointNode( const idVec3& p, const cm_model_t* model ) const;
	int				PointContentsInNode( const idVec3& p, const cm_node_t* node ) const;	//puncho - P2b F2: one node's brushes, v0001.8's PointContents loop
	int				PointContentsModel( const idVec3& p, const cm_model_t* model ) const;
	int				TransformedPointContentsModel( const idVec3& p, const cm_model_t* model, const idVec3& origin, const idMat3& modelAxis ) const;
	int				TransformedPointContents( const idVec3& p, cmHandle_t model, const idVec3& origin, const idMat3& modelAxis ) const;
	int				ContentsTrm( cmQueryContext_t* ctx, trace_t* results, const idVec3& start,
								 const idTraceModel* trm, const idMat3& trmAxis, int contentMask,
								 cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis ) const;

private:			// CollisionMap_trace.cpp
	void			TraceTrmThroughNode( cm_traceWork_t* tw, const cm_node_t* node ) const;
	void			TraceThroughAxialBSPTree_r( cm_traceWork_t* tw, const cm_node_t* node, float p1f, float p2f, idVec3& p1, idVec3& p2 ) const;
	void			TraceThroughModel( cm_traceWork_t* tw ) const;
#if !defined( ID_RETAIL )
	void			TraceAllNodes_r( cm_traceWork_t* tw, const cm_node_t* node ) const;
#endif
	void			RecurseProcBSP_r( trace_t* results, int parentNodeNum, int nodeNum, float p1f, float p2f, const idVec3& p1, const idVec3& p2 );

private:			// CollisionMap_load.cpp
	void			Clear();
	cmQueryContext_t* GetMainQueryContext() const;
	const cm_model_t* ResolveModel( const cmQueryContext_t* ctx, cmHandle_t handle ) const;
	void			InitContextTrmModel( cmQueryContext_t* ctx ) const;
	void			FreeContextTrmModel( cmQueryContext_t* ctx ) const;
	void			AssignCheckIndices( cm_model_t* model );
	// model deallocation
	void			RemovePolygonReferences_r( cm_node_t* node, cm_polygon_t* p ) const;
	void			RemoveBrushReferences_r( cm_node_t* node, cm_brush_t* b ) const;
	void			FreeNode( cm_node_t* node ) const;
	void			FreePolygonReference( cm_polygonRef_t* pref ) const;
	void			FreeBrushReference( cm_brushRef_t* bref ) const;
	void			FreePolygon( cm_model_t* model, cm_polygon_t* poly ) const;
	void			FreeBrush( cm_model_t* model, cm_brush_t* brush ) const;
	void			FreeTree_r( cm_model_t* model, cm_node_t* headNode, cm_node_t* node ) const;
	void			FreeModel( cm_model_t* model ) const;
	//puncho start - OQ-B4: polygon ids
	void			AllocPolygonIds( cm_model_t* model, int numPolygons ) const;
	void			AddPolygonId( cm_model_t* model, cm_polygon_t* p ) const;
	void			NumberPolygons_r( cm_model_t* model, cm_node_t* node );
	void			NumberPolygons( cm_model_t* model );
	int				PolygonId( const cm_model_t* model, const cm_polygon_t* p ) const;
	//puncho end
	// merging polygons
	void			ReplacePolygons( cm_model_t* model, cm_node_t* node, cm_polygon_t* p1, cm_polygon_t* p2, cm_polygon_t* newp );
	cm_polygon_t* 	TryMergePolygons( cm_model_t* model, cm_polygon_t* p1, cm_polygon_t* p2 );
	bool			MergePolygonWithTreePolygons( cm_model_t* model, cm_node_t* node, cm_polygon_t* polygon, cmVisitedSet_t& visited );
	void			MergeTreePolygons_r( cm_model_t* model, cm_node_t* node, cmVisitedSet_t& visited );
	void			MergeTreePolygons( cm_model_t* model, cm_node_t* node );
	// finding internal edges
	bool			PointInsidePolygon( cm_model_t* model, cm_polygon_t* p, idVec3& v );
	void			FindInternalEdgesOnPolygon( cm_model_t* model, cm_polygon_t* p1, cm_polygon_t* p2 );
	void			FindInternalPolygonEdges( cm_model_t* model, cm_node_t* node, cm_polygon_t* polygon );
	void			FindInternalEdges_r( cm_model_t* model, cm_node_t* node, cmVisitedSet_t& visited );
	void			FindInternalEdges( cm_model_t* model, cm_node_t* node );
	void			FindContainedEdges( cm_model_t* model, cm_polygon_t* p );
	// loading of proc BSP tree
	void			ParseProcNodes( idLexer* src );
	void			LoadProcBSP( const char* name );
	// removal of contained polygons
	int				R_ChoppedAwayByProcBSP( int nodeNum, idFixedWinding* w, const idVec3& normal, const idVec3& origin, const float radius );
	int				ChoppedAwayByProcBSP( const idFixedWinding& w, const idPlane& plane, int contents );
	void			ChopWindingListWithBrush( cm_windingList_t* list, cm_brush_t* b );
	void			R_ChopWindingListWithTreeBrushes( cm_windingList_t* list, cm_node_t* node, cmVisitedSet_t& visited );
	idFixedWinding* WindingOutsideBrushes( idFixedWinding* w, const idPlane& plane, int contents, int patch, cm_node_t* headNode );
	// creation of axial BSP tree
	cm_model_t* 	AllocModel() const;
	cm_node_t* 		AllocNode( cm_model_t* model, int blockSize ) const;
	cm_polygonRef_t* AllocPolygonReference( cm_model_t* model, int blockSize ) const;
	cm_brushRef_t* 	AllocBrushReference( cm_model_t* model, int blockSize ) const;
	cm_polygon_t* 	AllocPolygon( cm_model_t* model, int numEdges ) const;
	cm_brush_t* 	AllocBrush( cm_model_t* model, int numPlanes ) const;
	void			AddPolygonToNode( cm_model_t* model, cm_node_t* node, cm_polygon_t* p );
	void			AddBrushToNode( cm_model_t* model, cm_node_t* node, cm_brush_t* b );
	void			R_FilterPolygonIntoTree( cm_model_t* model, cm_node_t* node, cm_polygonRef_t* pref, cm_polygon_t* p );
	void			R_FilterBrushIntoTree( cm_model_t* model, cm_node_t* node, cm_brushRef_t* pref, cm_brush_t* b );
	cm_node_t* 		R_CreateAxialBSPTree( cm_model_t* model, cm_node_t* node, const idBounds& bounds );
	cm_node_t* 		CreateAxialBSPTree( cm_model_t* model, cm_node_t* node );
	// creation of raw polygons
	void			SetupHash();
	void			ShutdownHash();
	void			ClearHash( idBounds& bounds );
	int				HashVec( const idVec3& vec );
	int				GetVertex( cm_model_t* model, const idVec3& v, int* vertexNum );
	int				GetEdge( cm_model_t* model, const idVec3& v1, const idVec3& v2, int* edgeNum, int v1num );
	void			CreatePolygon( cm_model_t* model, idFixedWinding* w, const idPlane& plane, const idMaterial* material, int primitiveNum );
	void			PolygonFromWinding( cm_model_t* model, idFixedWinding* w, const idPlane& plane, const idMaterial* material, int primitiveNum, bool allowAcousticThinBackSide = true );
	void			CalculateEdgeNormals_r( cm_model_t* model, cm_node_t* node, cmVisitedSet_t& visited );
	void			CalculateEdgeNormals( cm_model_t* model, cm_node_t* node );
	void			CreatePatchPolygons( cm_model_t* model, idSurface_Patch& mesh, const idMaterial* material, int primitiveNum );
	void			ConvertPatch( cm_model_t* model, const idMapPatch* patch, int primitiveNum );
	void			ConvertBrushSides( cm_model_t* model, const idMapBrush* mapBrush, int primitiveNum, const idVec3& originOffset );
	void			ConvertBrush( cm_model_t* model, const idMapBrush* mapBrush, int primitiveNum, const idVec3& originOffset );
	// RB: support new .map format
	void			ConvertMesh( cm_model_t* model, const MapPolygonMesh* mesh, int primitiveNum );
	// RB end
	void			PrintModelInfo( const cm_model_t* model );
	void			AccumulateModelInfo( cm_model_t* model );
	void			RemapEdges_r( cm_node_t* node, int* edgeRemap, cmVisitedSet_t& visited );
	void			RemapEdges( cm_node_t* node, int* edgeRemap, int expectedPolygons = 0 );
	void			OptimizeArrays( cm_model_t* model );
	void			FinishModel( cm_model_t* model );
	bool			BuildModels( const idMapFile* mapFile, bool ignoreOldCollisionFile );
	cmHandle_t		FindModel( const char* name );
	cm_model_t* 	CollisionModelForMapEntity( const idMapEntity* mapEnt );	// brush/patch model from .map
	cm_model_t* 	LoadRenderModel( const char* fileName, bool checkBinaryCache = true );	// ASE/LWO/glTF models
	cm_model_t* 	CloneScaledModel( const cm_model_t* src, const char* canonicalName, const idVec3& scale );
#if !defined( ID_RETAIL )
	int				SelfTestScaledModels();
#endif
	cm_model_t* 	LoadBinaryModel( const char* fileName, ID_TIME_T sourceTimeStamp );
	cm_model_t* 	LoadBinaryModelWithSource( const char* fileName, const char* sourceRelPath, ID_TIME_T sourceTimeStamp, uint64 sourceLength, const char* expectedModelName = NULL );
	cm_model_t* 	LoadBinaryModelFromFile( idFile* fileIn, ID_TIME_T sourceTimeStamp );
	cm_model_t* 	LoadLegacyBinaryModelFromFile( idFile* fileIn, ID_TIME_T sourceTimeStamp, bool checkTimestamp );
	void			WriteBinaryModel( cm_model_t* model, const char* fileName, ID_TIME_T sourceTimeStamp );
	void			WriteBinaryModelWithSource( cm_model_t* model, const char* fileName, const char* sourceRelPath, ID_TIME_T sourceTimeStamp, uint64 sourceLength );
	void			WriteBinaryModelToFile( cm_model_t* model, idFile* fileOut, ID_TIME_T sourceTimeStamp );
	bool			TrmFromModel_r( idTraceModel& trm, const cm_node_t* node, cmVisitedSet_t& visited );
	bool			TrmFromModel( const cm_model_t* model, idTraceModel& trm );

private:			// CollisionMap_files.cpp
	// writing
	void			WriteNodes( idFile* fp, cm_node_t* node );
	int				CountPolygonMemory_r( const cm_node_t* node, cmVisitedSet_t& visited ) const;
	int				CountPolygonMemory( cm_node_t* node, int expectedPolygons = 0 ) const;
	void			WritePolygons_r( idFile* fp, const cm_node_t* node, cmVisitedSet_t& visited );
	void			WritePolygons( idFile* fp, cm_node_t* node, int expectedPolygons = 0 );
	int				CountBrushMemory_r( const cm_node_t* node, cmVisitedSet_t& visited ) const;
	int				CountBrushMemory( cm_node_t* node, int expectedBrushes = 0 ) const;
	void			WriteBrushes_r( idFile* fp, const cm_node_t* node, cmVisitedSet_t& visited );
	void			WriteBrushes( idFile* fp, cm_node_t* node, int expectedBrushes = 0 );
	void			WriteCollisionModel( idFile* fp, cm_model_t* model );
	bool			WriteCollisionModelsToFile( const char* filename, int firstModel, int lastModel, unsigned int mapFileCRC, const idMapFile* shareMapFile = NULL );
	bool			CanonicalizeModelsViaText( cm_model_t* const* srcModels, int count, unsigned int mapFileCRC, idList< cm_model_t* >& outModels );
	// loading
	cm_node_t* 		ParseNodes( idLexer* src, cm_model_t* model, cm_node_t* parent, int depth = 0 );
	void			ParseVertices( idLexer* src, cm_model_t* model );
	void			ParseEdges( idLexer* src, cm_model_t* model );
	bool			ParsePolygons( idLexer* src, cm_model_t* model );
	bool			ParseBrushes( idLexer* src, cm_model_t* model );
	cm_model_t* 	ParseSingleCollisionModel( idLexer* src );
	cm_model_t* 	ParseCollisionModel( idLexer* src );
	bool			LoadCollisionModelFile( const char* name, unsigned int mapFileCRC );

private:			// CollisionMap_debug
	int				ContentsFromString( const char* string ) const;
	const char* 	StringFromContents( const int contents ) const;
	void			DrawEdge( const cm_model_t* model, int edgeNum, const idVec3& origin, const idMat3& axis );
	void			DrawPolygon( const cm_model_t* model, const cm_polygon_t* p, const idVec3& origin, const idMat3& axis,
								 const idVec3& viewOrigin, idList< byte >& visitedEdges );
	void			DrawNodePolygons( const cm_model_t* model, const cm_node_t* node, const idVec3& origin, const idMat3& axis,
									  const idVec3& viewOrigin, const float radius, cmVisitedSet_t& visitedPolys, idList< byte >& visitedEdges );

private:			// collision map data
	idStr			mapName;
	ID_TIME_T		mapFileTime;
	int				loaded;
	int				numMergesRefused;
	int				numPolygonsRefused;
	// models
	int				maxModels;
	int				numModels;
	cm_model_t** 	models;
	// FindModel's index of models[] by name. FindModel brings it up to date itself: whoever appends to models[] has nothing
	// to do, whoever takes a model out of models[] or changes a listed model's name sets numModelsHashed to 0.
	idHashIndex		modelNameHash;
	int				numModelsHashed;	// models[0 .. numModelsHashed) are in modelNameHash
	// WP-CQ4: cached default _tracemodel material (main thread) and lazily-allocated main-thread query context
	const idMaterial*		cachedTrmMaterial;
	mutable cmQueryContext_t* mainQueryCtx;
	// for data pruning
	int				numProcNodes;
	cm_procNode_t* 	procNodes;
};

// for debugging
extern idCVar cm_debugCollision;

#endif /* !__COLLISIONMODEL_LOCAL_H__ */
