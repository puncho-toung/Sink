/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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

#ifndef __AASFILE_H__
#define __AASFILE_H__

/*
===============================================================================

	AAS File

===============================================================================
*/

#define AAS_FILEID					"DewmAAS"
#define AAS_FILEVERSION				"1.07"

// travel flags
#define TFL_INVALID					BIT(0)		// not valid
#define TFL_WALK					BIT(1)		// walking
#define TFL_CROUCH					BIT(2)		// crouching
#define TFL_WALKOFFLEDGE			BIT(3)		// walking of a ledge
#define TFL_BARRIERJUMP				BIT(4)		// jumping onto a barrier
#define TFL_JUMP					BIT(5)		// jumping
#define TFL_LADDER					BIT(6)		// climbing a ladder
#define TFL_SWIM					BIT(7)		// swimming
#define TFL_WATERJUMP				BIT(8)		// jump out of the water
#define TFL_TELEPORT				BIT(9)		// teleportation
#define TFL_ELEVATOR				BIT(10)		// travel by elevator
#define TFL_FLY						BIT(11)		// fly
#define TFL_SPECIAL					BIT(12)		// special
#define TFL_WATER					BIT(21)		// travel through water
#define TFL_AIR						BIT(22)		// travel through air

// face flags
#define FACE_SOLID					BIT(0)		// solid at the other side
#define FACE_LADDER					BIT(1)		// ladder surface
#define FACE_FLOOR					BIT(2)		// standing on floor when on this face
#define FACE_LIQUID					BIT(3)		// face seperating two areas with liquid
#define FACE_LIQUIDSURFACE			BIT(4)		// face seperating liquid and air

// area flags
#define AREA_FLOOR					BIT(0)		// AI can stand on the floor in this area
#define AREA_GAP					BIT(1)		// area has a gap
#define AREA_LEDGE					BIT(2)		// if entered the AI bbox partly floats above a ledge
#define AREA_LADDER					BIT(3)		// area contains one or more ladder faces
#define AREA_LIQUID					BIT(4)		// area contains a liquid
#define AREA_CROUCH					BIT(5)		// AI cannot walk but can only crouch in this area
#define AREA_REACHABLE_WALK			BIT(6)		// area is reachable by walking or swimming
#define AREA_REACHABLE_FLY			BIT(7)		// area is reachable by flying

// area contents flags
#define AREACONTENTS_SOLID			BIT(0)		// solid, not a valid area
#define AREACONTENTS_WATER			BIT(1)		// area contains water
#define AREACONTENTS_CLUSTERPORTAL	BIT(2)		// area is a cluster portal
#define AREACONTENTS_OBSTACLE		BIT(3)		// area contains (part of) a dynamic obstacle
#define AREACONTENTS_TELEPORTER		BIT(4)		// area contains (part of) a teleporter trigger

// bits for different bboxes
#define AREACONTENTS_BBOX_BIT		24

//puncho start - R2 widening: the reachabilities leaving one area. idReachability::number and the routing cache's
// selector (d3xp/ai/AAS_local.h, idRoutingCache::reachabilities) are 16 bits wide; the cap fills AAS_REACH_BITS of them
//puncho - Phase 2C P5 fix F2: 12 bits, was 10 (the air area over a Voronoi terrain of 8192 x 8192 has 2,571). The game
// keeps out * in travel times of 2 bytes for an area: 32 MiB for one area at the cap. The AAS compiler writes no file
// with an area over the cap or with more travel times than MAX_AREA_TRAVEL_TIMES (tools/compilers/aas/AASReach.cpp);
// the bake program's own copies of the cap are in libs/aasrouterbake/src/rd_native.h and input5.h
#define AAS_REACH_BITS				12
#define MAX_REACH_PER_AREA			( 1 << AAS_REACH_BITS )
// the sum over the reachable areas of ( reachabilities out ) * ( reachabilities in ): the game's table of 16 bit times
#define MAX_AREA_TRAVEL_TIMES		( INT_MAX / ( int )sizeof( unsigned short ) )
//puncho end - R2 widening
#define LEDGE_TRAVELTIME_PANALTY	250		//puncho - R2 router: moved here from d3xp/ai/AAS_routing.cpp; the router map (AASFile_router.cpp) charges the same
#define MAX_AAS_TREE_DEPTH			128

#define MAX_AAS_BOUNDING_BOXES		4

// reachability to another area
class idReachability
{
public:
	int							travelType;			// type of travel required to get to the area
	int							toAreaNum;			// number of the reachable area	//puncho - R2 widening: was short
	int							fromAreaNum;		// number of area the reachability starts	//puncho - R2 widening: was short
	idVec3						start;				// start point of inter area movement
	idVec3						end;				// end point of inter area movement
	int							edgeNum;			// edge crossed by this reachability
	unsigned short				travelTime;			// travel time of the inter area movement
	unsigned short				number;				// reachability number within the fromAreaNum (must be < MAX_REACH_PER_AREA)	//puncho - R2 widening: was byte
	byte						disableCount;		// number of times this reachability has been disabled
	idReachability* 			next;				// next reachability in list
	idReachability* 			rev_next;			// next reachability in reversed list
	unsigned short* 			areaTravelTimes;	// travel times within the fromAreaNum from reachabilities that lead towards this area
public:
	void						CopyBase( idReachability& reach );
};

class idReachability_Walk : public idReachability
{
};

class idReachability_BarrierJump : public idReachability
{
};

class idReachability_WaterJump : public idReachability
{
};

class idReachability_WalkOffLedge : public idReachability
{
};

class idReachability_Swim : public idReachability
{
};

class idReachability_Fly : public idReachability
{
};

class idReachability_Special : public idReachability
{
public:
	idDict						dict;
};

// WP-AD3: Flat CSR reachability representation
static constexpr uint32 AAS_REACH_NONE = 0xFFFFFFFFu;

struct aasReachHot_t
{
	int32						travelType;			// 0..3   immutable base travel flags
	int32						toAreaNum;			// 4..7
	int32						fromAreaNum;		// 8..11
	uint16						travelTime;			// 12..13
	uint16						number;				// 14..15 == reachId - areaReachOffset[fromAreaNum]
};
compile_time_assert( sizeof( aasReachHot_t ) == 16 );

struct aasRevReachHot_t
{
	int32						fromAreaNum;		// 0..3   read sequentially by UpdateAreaRoutingCache
	int32						travelType;			// 4..7   immutable base travel flags
	uint32						reachId;			// 8..11  canonical forward index
	uint16						travelTime;			// 12..13
	uint16						number;				// 14..15 ordinal in fromAreaNum (for routing cache selector)
};
compile_time_assert( sizeof( aasRevReachHot_t ) == 16 );

struct aasReachCold_t
{
	idVec3						start;				// 0..11
	idVec3						end;				// 12..23
	int32						edgeNum;			// 24..27
};
compile_time_assert( sizeof( aasReachCold_t ) == 28 );

struct aasReachSpecial_t
{
	uint32						reachId;			// strictly sorted ascending for O(log S) binary search
	idDict						dict;
};

// WP-AD7: Flat binary .baas container header & section directory
// Bump BAAS_FORMAT_VERSION whenever FinishAreas(), AreaReachableGoal(), Trace(), or BAAS_FLAG_RUNTIME_FIXES_F5 changes
// the prebaked area centers/bounds algorithm so stale prebaked .baas files are not trusted across incompatible builds.
static constexpr char BAAS_MAGIC[4] = { 'B', 'A', 'A', 'S' };
static constexpr uint32 BAAS_FORMAT_VERSION = 1u;
static constexpr uint32 BAAS_FLAG_CENTERS_BOUNDS = ( 1u << 0 );
static constexpr uint32 BAAS_FLAG_RUNTIME_FIXES_F5 = ( 1u << 1 );
static constexpr uint32 BAAS_FLAG_HAS_SECTIONS = ( 1u << 2 );

struct baasHeader_t
{
	char						magic[4];			// 0..3   'BAAS'
	uint32						formatVersion;		// 4..7   1
	uint32						flags;				// 8..11  BAAS_FLAG_*
	uint32						geometryCRC;		// 12..15 FIXED OFFSET 12: raw mapFile->GetGeometryCRC()
	uint64						contentHash64;		// 16..23 FNV-1a over parsed values only
	uint32						buildNumber;		// 24..27 diagnostic BUILD_NUMBER
	uint32						settingsHash32;		// 28..31 idAASSettings::ComputeHash32()
	uint32						numPlanes;			// 32..35
	uint32						numVertices;		// 36..39
	uint32						numEdges;			// 40..43
	uint32						numEdgeIndex;		// 44..47
	uint32						numFaces;			// 48..51
	uint32						numFaceIndex;		// 52..55
	uint32						numAreas;			// 56..59
	uint32						numNodes;			// 60..63
	uint32						numPortals;			// 64..67
	uint32						numPortalIndex;		// 68..71
	uint32						numClusters;		// 72..75
	uint32						numReach;			// 76..79
	uint32						numSpecialReach;	// 80..83
	uint32						numSections;		// 84..87
	uint64						sectionDirOffset;	// 88..95 16-byte aligned trailing section directory
	uint32						maxTreeDepth;		// 96..99 pre-verified <= MAX_AAS_TREE_DEPTH
	uint32						headerCRC32;		// 100..103 CRC32 of bytes 0..99
	uint32						sectionsCRC32;		// 104..107 CRC32 of trailing sectionDir[]
	uint32						propBakeCRC;		// 108..111 WP-AD8 reserved slot (0 in WP-AD7)
	uint32						reserved[4];		// 112..127 must be 0
};
compile_time_assert( sizeof( baasHeader_t ) == 128 );
compile_time_assert( offsetof( baasHeader_t, geometryCRC ) == 12 );
compile_time_assert( offsetof( baasHeader_t, contentHash64 ) == 16 );
compile_time_assert( offsetof( baasHeader_t, settingsHash32 ) == 28 );
compile_time_assert( offsetof( baasHeader_t, sectionDirOffset ) == 88 );
compile_time_assert( offsetof( baasHeader_t, maxTreeDepth ) == 96 );
compile_time_assert( offsetof( baasHeader_t, headerCRC32 ) == 100 );
compile_time_assert( offsetof( baasHeader_t, sectionsCRC32 ) == 104 );
compile_time_assert( offsetof( baasHeader_t, propBakeCRC ) == 108 );

struct baasSectionDirEntry_t
{
	char						fourCC[4];			// 0..3
	uint32						flags;				// 4..7 (0 in v1)
	uint64						offset;				// 8..15 16-byte aligned
	uint64						size;				// 16..23 unpadded byte size
	uint32						crc32;				// 24..27 CRC32 of section payload bytes [0..size)
	uint32						reserved;			// 28..31 must be 0
};
compile_time_assert( sizeof( baasSectionDirEntry_t ) == 32 );

// WP-AD8: Optional trailing 'PROP' section for static prop footprints (< aas_propBakeMinRadius)
static constexpr uint32 BAAS_PROP_VERSION = 1u;
static constexpr uint16 BAAS_PROP_FLAG_SOLID = ( 1u << 0 );
static constexpr uint16 BAAS_PROP_FLAG_FORCE_OBSTACLE = ( 1u << 1 );
static constexpr uint16 BAAS_PROP_MAX_HULL_VERTS = 16u;

struct baasPropSectionHeader_t
{
	uint32						version;			// 0..3   BAAS_PROP_VERSION (1)
	uint32						numProps;			// 4..7
	uint32						numHullVerts;		// 8..11
	uint32						numAreaPropIds;		// 12..15
};
compile_time_assert( sizeof( baasPropSectionHeader_t ) == 16 );

struct baasPropRecord_t
{
	int32						mapEntityIndex;		// 0..3   entity index in .map (>= 1)
	idVec2						boundsMin;			// 4..11  world XY AABB min
	idVec2						boundsMax;			// 12..19 world XY AABB max
	float						minZ;				// 20..23 world Z min
	float						maxZ;				// 24..27 world Z max
	uint32						firstHullVert;		// 28..31 offset into propHullVerts[]
	uint16						numHullVerts;		// 32..33 3..BAAS_PROP_MAX_HULL_VERTS (CCW 2D convex hull)
	uint16						flags;				// 34..35 BAAS_PROP_FLAG_*
	uint32						reserved;			// 36..39 must be 0
};
compile_time_assert( sizeof( baasPropRecord_t ) == 40 );
compile_time_assert( sizeof( idVec2 ) == 8 );
compile_time_assert( sizeof( uint32 ) == 4 );

// index
typedef int aasIndex_t;

// vertex
typedef idVec3 aasVertex_t;

// edge
typedef struct aasEdge_s
{
	int							vertexNum[2];		// numbers of the vertexes of this edge
} aasEdge_t;

// area boundary face
typedef struct aasFace_s
{
	int							planeNum;			// number of the plane this face is on	//puncho - R2 widening: was unsigned short
	unsigned short				flags;				// face flags
	int							numEdges;			// number of edges in the boundary of the face
	int							firstEdge;			// first edge in the edge index
	int							areas[2];			// area at the front and back of this face	//puncho - R2 widening: was short
} aasFace_t;

// area with a boundary of faces
typedef struct aasArea_s
{
	int							numFaces;			// number of faces used for the boundary of the area
	int							firstFace;			// first face in the face index used for the boundary of the area
	idBounds					bounds;				// bounds of the area
	idVec3						center;				// center of the area an AI can move towards
	unsigned short				flags;				// several area flags
	unsigned short				contents;			// contents of the area
	int							cluster;			// cluster the area belongs to, if negative it's a portal	//puncho - R2 widening: was short
	int							clusterAreaNum;		// number of the area in the cluster	//puncho - R2 widening: was short
	int							travelFlags;		// travel flags for traveling through this area
	idReachability* 			legacyReach;		// reachabilities that start from this area (legacy linked list)
	idReachability* 			legacyRevReach;		// reachabilities that lead to this area (legacy linked list)
} aasArea_t;

// nodes of the bsp tree
typedef struct aasNode_s
{
	int							planeNum;			// number of the plane that splits the subspace at this node	//puncho - R2 widening: was unsigned short
	int							children[2];		// child nodes, zero is solid, negative is -(area number)
} aasNode_t;

// cluster portal
typedef struct aasPortal_s
{
	int							areaNum;			// number of the area that is the actual portal	//puncho - R2 widening: was short
	int							clusters[2];		// number of cluster at the front and back of the portal	//puncho - R2 widening: was short
	int							clusterAreaNum[2];	// number of this portal area in the front and back cluster	//puncho - R2 widening: was short
	unsigned short				maxAreaTravelTime;	// maximum travel time through the portal area
} aasPortal_t;

// cluster
typedef struct aasCluster_s
{
	int							numAreas;			// number of areas in the cluster
	int							numReachableAreas;	// number of areas with reachabilities
	int							numPortals;			// number of cluster portals
	int							firstPortal;		// first cluster portal in the index
} aasCluster_t;

// trace through the world
typedef struct aasTrace_s
{
	// parameters
	int							flags;				// areas with these flags block the trace
	int							travelFlags;		// areas with these travel flags block the trace
	int							maxAreas;			// size of the 'areas' array
	int							getOutOfSolid;		// trace out of solid if the trace starts in solid
	// output
	float						fraction;			// fraction of trace completed
	idVec3						endpos;				// end position of trace
	int							planeNum;			// plane hit
	int							lastAreaNum;		// number of last area the trace went through
	int							blockingAreaNum;	// area that could not be entered
	int							numAreas;			// number of areas the trace went through
	int* 						areas;				// array to store areas the trace went through
	idVec3* 					points;				// points where the trace entered each new area
	aasTrace_s()
	{
		areas = NULL;
		points = NULL;
		getOutOfSolid = false;
		flags = travelFlags = maxAreas = 0;
	}
} aasTrace_t;

// settings
class idAASSettings
{
public:
	// collision settings
	int							numBoundingBoxes;
	idBounds					boundingBoxes[MAX_AAS_BOUNDING_BOXES];
	bool						usePatches;
	bool						writeBrushMap;
	bool						playerFlood;
	bool						noOptimize;
	bool						allowSwimReachabilities;
	bool						allowFlyReachabilities;
	idStr						fileExtension;
	// physics settings
	idVec3						gravity;
	idVec3						gravityDir;
	idVec3						invGravityDir;
	float						gravityValue;
	float						maxStepHeight;
	float						maxBarrierHeight;
	float						maxWaterJumpHeight;
	float						maxFallHeight;
	float						minFloorCos;
	// fixed travel times
	int							tt_barrierJump;
	int							tt_startCrouching;
	int							tt_waterJump;
	int							tt_startWalkOffLedge;

public:
	idAASSettings();

	bool						FromFile( const idStr& fileName );
	bool						FromParser( idLexer& src );
	bool						FromDict( const char* name, const idDict* dict );
	bool						WriteToFile( idFile* fp ) const;
	uint32						ComputeHash32() const;
	bool						ValidForBounds( const idBounds& bounds ) const;
	bool						ValidEntity( const char* classname ) const;

private:
	bool						ParseBool( idLexer& src, bool& b );
	bool						ParseInt( idLexer& src, int& i );
	bool						ParseFloat( idLexer& src, float& f );
	bool						ParseVector( idLexer& src, idVec3& vec );
	bool						ParseBBoxes( idLexer& src );
};


/*

-	when a node child is a solid leaf the node child number is zero
-	two adjacent areas (sharing a plane at opposite sides) share a face
	this face is a portal between the areas
-	when an area uses a face from the faceindex with a positive index
	then the face plane normal points into the area
-	the face edges are stored counter clockwise using the edgeindex
-	two adjacent convex areas (sharing a face) only share One face
	this is a simple result of the areas being convex
-	the areas can't have a mixture of ground and gap faces
	other mixtures of faces in one area are allowed
-	areas with the AREACONTENTS_CLUSTERPORTAL in the settings have
	the cluster number set to the negative portal number
-	edge zero is a dummy
-	face zero is a dummy
-	area zero is a dummy
-	node zero is a dummy
-	portal zero is a dummy
-	cluster zero is a dummy

*/


class idAASFile
{
public:
	idAASFile() : crc( 0 ), fileTime( 0 ), flatReachBuilt( false ), legacyReachBuilt( false ), loadedBinary( false ), bakedRuntimeFixes( false ), contentHash64( 0 ), sectionsCRC32( 0 ), propBakeCRC( 0 ) {}
	virtual 					~idAASFile() {}

	const char* 				GetName() const
	{
		return name.c_str();
	}
	unsigned int				GetCRC() const
	{
		return crc;
	}
	//puncho start - R2 router review: the time of the file that Load read; 0 when no file was read
	ID_TIME_T				GetFileTime() const
	{
		return fileTime;
	}
	//puncho end - R2 router review

	// WP-AD7: Binary container metadata and verification helpers
	const char* 				GetLoadedPath() const
	{
		return loadedPath.c_str();
	}
	bool						LoadedFromBinary() const
	{
		return loadedBinary;
	}
	uint64						GetContentHash64() const
	{
		return contentHash64;
	}
	uint32						GetSectionsCRC32() const
	{
		return sectionsCRC32;
	}
	uint32						GetPropBakeCRC() const
	{
		return propBakeCRC;
	}
	bool						WasBakedWithRuntimeFixes() const
	{
		return bakedRuntimeFixes;
	}
	virtual bool				DumpText( const idStr& outFileName ) const = 0;
	static bool					ReadBinaryHeader( const char* baasPath, baasHeader_t& outHeader );
	static bool					ShouldPreferBinary( const char* aasCanonicalPath, unsigned int expectedGeometryCRC, bool warnIfShadowed, baasHeader_t* outHeader = NULL, ID_TIME_T* outBinaryTime = NULL );
	static bool					VerifyBinaryFile( const char* aasPath, idStr& outReport );

	int							GetNumPlanes() const
	{
		return planeList.Num();
	}
	const idPlane& 				GetPlane( int index ) const
	{
		return planeList[index];
	}
	int							GetNumVertices() const
	{
		return vertices.Num();
	}
	const aasVertex_t& 			GetVertex( int index ) const
	{
		return vertices[index];
	}
	int							GetNumEdges() const
	{
		return edges.Num();
	}
	const aasEdge_t& 			GetEdge( int index ) const
	{
		return edges[index];
	}
	int							GetNumEdgeIndexes() const
	{
		return edgeIndex.Num();
	}
	const aasIndex_t& 			GetEdgeIndex( int index ) const
	{
		return edgeIndex[index];
	}
	int							GetNumFaces() const
	{
		return faces.Num();
	}
	const aasFace_t& 			GetFace( int index ) const
	{
		return faces[index];
	}
	int							GetNumFaceIndexes() const
	{
		return faceIndex.Num();
	}
	const aasIndex_t& 			GetFaceIndex( int index ) const
	{
		return faceIndex[index];
	}
	int							GetNumAreas() const
	{
		return areas.Num();
	}
	const aasArea_t& 			GetArea( int index ) const
	{
		return areas[index];
	}
	int							GetNumNodes() const
	{
		return nodes.Num();
	}
	const aasNode_t& 			GetNode( int index ) const
	{
		return nodes[index];
	}
	int							GetNumPortals() const
	{
		return portals.Num();
	}
	const aasPortal_t& 			GetPortal( int index ) const
	{
		return portals[index];
	}
	int							GetNumPortalIndexes() const
	{
		return portalIndex.Num();
	}
	const aasIndex_t& 			GetPortalIndex( int index ) const
	{
		return portalIndex[index];
	}
	int							GetNumClusters() const
	{
		return clusters.Num();
	}
	const aasCluster_t& 		GetCluster( int index ) const
	{
		return clusters[index];
	}

	const idAASSettings& 		GetSettings() const
	{
		return settings;
	}

	// WP-AD3: Immutable flat-CSR reachability accessors
	bool						HasFlatReach() const
	{
		return flatReachBuilt;
	}
	bool						HasLegacyReach() const
	{
		return legacyReachBuilt;
	}
	int							GetNumReachabilities() const
	{
		return reachHot.Num();
	}
	uint32						GetAreaReachBegin( int areaNum ) const
	{
		return areaReachOffset[areaNum];
	}
	uint32						GetAreaReachEnd( int areaNum ) const
	{
		return areaReachOffset[areaNum + 1];
	}
	uint32						GetAreaReachCount( int areaNum ) const
	{
		return areaReachOffset[areaNum + 1] - areaReachOffset[areaNum];
	}
	uint32						GetAreaRevReachBegin( int areaNum ) const
	{
		return revReachOffset[areaNum];
	}
	uint32						GetAreaRevReachEnd( int areaNum ) const
	{
		return revReachOffset[areaNum + 1];
	}
	uint32						GetAreaRevReachCount( int areaNum ) const
	{
		return revReachOffset[areaNum + 1] - revReachOffset[areaNum];
	}
	const aasReachHot_t& 		GetReachHot( uint32 reachId ) const
	{
		return reachHot[( int )reachId];
	}
	const aasReachHot_t* 		GetReachHotPtr() const
	{
		return reachHot.Ptr();
	}
	const aasRevReachHot_t& 	GetRevReachHot( uint32 revIdx ) const
	{
		return revReachHot[( int )revIdx];
	}
	const aasRevReachHot_t* 	GetRevReachHotPtr() const
	{
		return revReachHot.Ptr();
	}
	const aasReachCold_t& 		GetReachCold( uint32 reachId ) const
	{
		return reachCold[( int )reachId];
	}
	const aasReachCold_t* 		GetReachColdPtr() const
	{
		return reachCold.Ptr();
	}
	const idDict* 				GetReachSpecialDict( uint32 reachId ) const;

	// WP-AD8: Baked runtime static prop footprints ('PROP' section)
	int							GetNumPropRecords() const
	{
		return propRecords.Num();
	}
	const baasPropRecord_t& 	GetPropRecord( int index ) const
	{
		return propRecords[index];
	}
	const baasPropRecord_t* 	GetPropRecordsPtr() const
	{
		return propRecords.Ptr();
	}
	int							GetNumPropHullVerts() const
	{
		return propHullVerts.Num();
	}
	const idVec2* 				GetPropHullVertsPtr() const
	{
		return propHullVerts.Ptr();
	}
	bool						HasAreaPropCSR() const
	{
		return ( propRecords.Num() > 0 && areaPropOffset.Num() == areas.Num() + 1 );
	}
	uint32						GetAreaPropBegin( int areaNum ) const
	{
		return areaPropOffset[areaNum];
	}
	uint32						GetAreaPropEnd( int areaNum ) const
	{
		return areaPropOffset[areaNum + 1];
	}
	uint32						GetAreaPropId( uint32 idx ) const
	{
		return areaPropIds[( int )idx];
	}

	void						SetPortalMaxTravelTime( int index, int time )
	{
		portals[index].maxAreaTravelTime = time;
	}
	void						SetAreaTravelFlag( int index, int flag )
	{
		areas[index].travelFlags |= flag;
	}
	void						RemoveAreaTravelFlag( int index, int flag )
	{
		areas[index].travelFlags &= ~flag;
	}

	virtual idVec3				EdgeCenter( int edgeNum ) const = 0;
	virtual idVec3				FaceCenter( int faceNum ) const = 0;
	virtual idVec3				AreaCenter( int areaNum ) const = 0;

	virtual idBounds			EdgeBounds( int edgeNum ) const = 0;
	virtual idBounds			FaceBounds( int faceNum ) const = 0;
	virtual idBounds			AreaBounds( int areaNum ) const = 0;

	virtual int					PointAreaNum( const idVec3& origin ) const = 0;
	virtual int					PointReachableAreaNum( const idVec3& origin, const idBounds& searchBounds, const int areaFlags, const int excludeTravelFlags ) const = 0;
	virtual int					BoundsReachableAreaNum( const idBounds& bounds, const int areaFlags, const int excludeTravelFlags ) const = 0;
	virtual void				GetBoundsAreas_r( int nodeNum, const idBounds& bounds, idList<int>& outAreas ) const = 0;
	virtual void				PushPointIntoAreaNum( int areaNum, idVec3& point ) const = 0;
	virtual bool				Trace( aasTrace_t& trace, const idVec3& start, const idVec3& end ) const = 0;
	virtual void				PrintInfo() const = 0;
	virtual int					MemorySize() const = 0;	//puncho - P2b.0.2: for idAAS::FileBytes

protected:
	idStr						name;
	unsigned int				crc;
	ID_TIME_T				fileTime;		//puncho - R2 router review: see GetFileTime

	idPlaneSet					planeList;
	idList<aasVertex_t, TAG_AAS>			vertices;
	idList<aasEdge_t, TAG_AAS>			edges;
	idList<aasIndex_t, TAG_AAS>			edgeIndex;
	idList<aasFace_t, TAG_AAS>			faces;
	idList<aasIndex_t, TAG_AAS>			faceIndex;
	idList<aasArea_t, TAG_AAS>			areas;
	idList<aasNode_t, TAG_AAS>			nodes;
	idList<aasPortal_t, TAG_AAS>			portals;
	idList<aasIndex_t, TAG_AAS>			portalIndex;
	idList<aasCluster_t, TAG_AAS>		clusters;
	idAASSettings				settings;

	// WP-AD3: Flat CSR reachability storage
	bool									flatReachBuilt;
	bool									legacyReachBuilt;
	idList<uint32, TAG_AAS>					areaReachOffset;
	idList<aasReachHot_t, TAG_AAS>			reachHot;
	idList<uint32, TAG_AAS>					revReachOffset;
	idList<aasRevReachHot_t, TAG_AAS>		revReachHot;
	idList<aasReachCold_t, TAG_AAS>			reachCold;
	idList<aasReachSpecial_t, TAG_AAS>		specialReaches;

	// WP-AD7: Binary .baas metadata
	idStr									loadedPath;
	bool									loadedBinary;
	bool									bakedRuntimeFixes;
	uint64									contentHash64;
	uint32									sectionsCRC32;
	uint32									propBakeCRC;

	// WP-AD8: Baked runtime static prop footprints ('PROP' section)
	idList<baasPropRecord_t, TAG_AAS>		propRecords;
	idList<idVec2, TAG_AAS>					propHullVerts;
	idList<uint32, TAG_AAS>					areaPropOffset;
	idList<uint32, TAG_AAS>					areaPropIds;
};

// WP-AD0: AAS load/parse/link/traveltime/router/free & R2-A12 probe telemetry (defined in AASFile.cpp)
struct aasLoadCensus_t
{
	uint64 parseTotalUs;
	uint64 parseReachUs;
	uint64 linkRevReachUs;
	uint64 finishAreasUs;
	uint64 calcTravelTimesUs;
	uint64 routerMapBuildUs;
	uint64 freeAasUs;
	uint64 obstacleRegisterUs;
	uint64 giantClusterRefloodUs;
	uint64 numAreas;
	uint64 numReach;
	uint64 reachHeapBytesEst;
	uint64 travelTimesBytes;
};

extern idCVar aasLoadCensus;
extern aasLoadCensus_t g_aasLoadCensus;

// WP-AD3: Flat CSR reachability storage & verification toggles (defined in AASFile.cpp)
extern idCVar aas_flatReach;
extern idCVar aas_flatReachVerify;

// WP-AD4 (OD-1): Strict AAS settings hash validation vs aas.def (defined in AASFile.cpp)
extern idCVar aas_strictSettings;

// WP-AD7: Flat binary .baas container toggles (defined in AASFile.cpp)
extern idCVar aas_writeBinary;
extern idCVar aas_writeText;
extern idCVar aas_loadBinary;
extern idCVar aas_baasVerify;

// WP-AD8: Static prop bake threshold and shared eligibility / CRC helpers (defined in AASFile.cpp)
extern idCVar aas_propBakeMinRadius;

class idCollisionModelManager;

struct aasMapStaticRef_t
{
	const idKeyValue*			value;
	int							entity;
};

void AAS_BuildMapStaticRefs( const idMapFile* mapFile, idHashIndex& hash, idList<aasMapStaticRef_t>& refs );
bool AAS_ExtractMapEntityTransform( const idDict& args, idVec3& origin, idMat3& axis, bool& hasNonUnitScale, bool& hasNonOrthonormalRot, idVec3& outScaleVec );
bool AAS_IsMapEntityMeshProp( const idMapEntity* mapEnt, const idDict& args );
bool AAS_TypeListContains( const char* aasTypesStr, const char* typeExt );
bool AAS_MapStaticPropRowEligible( const idMapFile* mapFile, int entityIdx, const idHashIndex& refHash, const idList<aasMapStaticRef_t>& refs, const idDict* entityDefDict, idStr& outReason );
uint32 AAS_ComputeStaticPropBaseCRC( const idMapFile* mapFile, idCollisionModelManager* cmMgr, int overrideStaticPropRows = -1, const idHashIndex* prebuiltRefHash = NULL, const idList<aasMapStaticRef_t>* prebuiltRefs = NULL );
uint32 AAS_FinalizeStaticPropBakeCRC( uint32 baseCRC, const char* aasFileExtension );
uint32 AAS_ComputeStaticPropBakeCRC( const idMapFile* mapFile, idCollisionModelManager* cmMgr, const char* aasFileExtension, int overrideStaticPropRows = -1 );
bool AAS_IsStrictlyConvexCCWHull2D( const idVec2* verts, int numVerts );

static ID_INLINE bool AAS_FlatReachVerifyEnabled()
{
#if defined( ID_RETAIL )
	return false;
#else
	return aas_flatReachVerify.GetBool();
#endif
}

#endif /* !__AASFILE_H__ */
