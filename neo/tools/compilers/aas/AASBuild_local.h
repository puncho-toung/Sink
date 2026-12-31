/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2022 Harrie van Ginneken
Copyright (C) 2022 Robert Beckebans

This file is part of the Doom 3 GPL Source Code (?Doom 3 Source Code?).

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#ifndef __AASBUILD_LOCAL_H__
#define __AASBUILD_LOCAL_H__

#include "../../../aas/AASFile.h"
#include "../../../aas/AASFile_local.h"

#include "Brush.h"
#include "BrushBSP.h"
#include "AASReach.h"
#include "AASCluster.h"


//===============================================================
//
//	idAASBuild
//
//===============================================================

typedef struct aasProcNode_s
{
	idPlane plane;
	int children[2];		// negative numbers are (-1 - areaNumber), 0 = solid
} aasProcNode_t;


class idLedge
{

public:
	idVec3					start;
	idVec3					end;
	idBrushBSPNode* 		node;
	int						numExpandedPlanes;
	int						numSplitPlanes;
	int						numPlanes;
	idPlane					planes[8];
	int						wallSource;		//puncho - Phase 2C H3: the cut source of the face beyond the ledge's edge, -1 = none

public:
	idLedge();
	idLedge( const idVec3& v1, const idVec3& v2, const idVec3& gravityDir, idBrushBSPNode* n );
	void					AddPoint( const idVec3& v );
	void					CreateBevels( const idVec3& gravityDir );
	void					Expand( const idBounds& bounds, float maxStepHeight );
	idWinding* 				ChopWinding( const idWinding* winding ) const;
	bool					PointBetweenBounds( const idVec3& v ) const;
};


//puncho - Phase 2C 2C-6 WP6.4: an internal node the air split made of a leaf node (set after its Split, so its pieces do
// not inherit it); several branches share such a node, StoreFile's size estimate counts it from its own parent only
#define NODE_AIRSPLIT		BIT(29)
//puncho - Phase 2C 2C-6 (F7): StoreTree_r stored this air split node; its area number holds the node number it returned
#define NODE_AIRSTORED		BIT(28)

//puncho - TC1: skipped types keep their old behavior; only output failure fails a command.
enum aasBuildResult_t
{
	AAS_BUILD_OK,
	AAS_BUILD_SKIPPED,
	AAS_BUILD_WRITE_FAILED,
	AAS_BUILD_UNUSED,	//puncho - R2 router: no entity uses the type, no file written (with seeds: the file was removed)
	AAS_BUILD_REFUSED	//puncho - Phase 2C P5 fix F2: the reachabilities are more than the game loads (idAASReach::Build); no file written, the command fails
};

// WP-AD8: Static model prop (< aas_propBakeMinRadius) deferred to .baas 'PROP' section
struct aasBuildPendingProp_t
{
	int32						mapEntityIndex;
	idVec2						boundsMin;
	idVec2						boundsMax;
	float						minZ;
	float						maxZ;
	uint16						flags;
	int							numHullVerts;
	idVec2						hullVerts[BAAS_PROP_MAX_HULL_VERTS];
};

class idAASBuild
{

public:
	idAASBuild();
	~idAASBuild();
//puncho start - P2b.3.8: useSeeds; TC1: the result
	aasBuildResult_t	Build( const idStr& fileName, const idAASSettings* settings, bool useSeeds = false );
//puncho end - P2b.3.8
	aasBuildResult_t	BuildReachability( const idStr& fileName, const idAASSettings* settings );
	void					Shutdown();
	void					ClearCachedPropCRC() { cachedCRCMapName.Clear(); cachedCRCGeom = 0; cachedBasePropCRC = 0u; hasCachedBasePropCRC = false; }

private:
	const idAASSettings* 	aasSettings;
	idAASFileLocal* 		file;
	aasProcNode_t* 			procNodes;
	int						numProcNodes;
	int						numGravitationalSubdivisions;
	int						numMergedLeafNodes;
	int						numLedgeSubdivisions;
	idList<idLedge>			ledgeList;
	idBrushMap* 			ledgeMap;
	bool					forceSolidContents;	//puncho - Phase 2C H12: set by AddBrushesForMapFile while it reads a func_aas_solid that lists the type
	//puncho start - Phase 2C H3: the cut sources (Brush.h, idAASCutSources; AASBuild_vis.cpp)
	const idMapFile*		brushMapFile;		// the map AddBrushesForMapFile reads: the terrain fold's records, entity names
	bool					cutTerrain;			// AddBrushesForMapEntity: the primitive is a brush the terrain fold made
	idList<int>				faceCutSource;		// per file face: its portal's cut source ( StoreFile, while aasCutSources is set )
	struct aasVisCuts_s*	visCuts;			// the floor edges' sources, taken before Optimize, for the overlay
	//puncho end
	idList<aasBuildPendingProp_t>	pendingProps;	// WP-AD8: < aas_propBakeMinRadius static props emitted into .baas 'PROP'

private:	// map loading
	void					ParseProcNodes( idLexer* src );
	bool					LoadProcBSP( const char* name, ID_TIME_T minFileTime );
	void					DeleteProcBSP();
	bool					ChoppedAwayByProcBSP( int nodeNum, idFixedWinding* w, const idVec3& normal, const idVec3& origin, const float radius );
	void					ClipBrushSidesWithProcBSP( idBrushList& brushList );
	int						ContentsForAAS( int contents );
	idBrushList				AddBrushesForMapBrush( const idMapBrush* mapBrush, const idVec3& origin, const idMat3& axis, int entityNum, int primitiveNum, idBrushList brushList );
	idBrushList				AddBrushesForMapPatch( const idMapPatch* mapPatch, const idVec3& origin, const idMat3& axis, int entityNum, int primitiveNum, idBrushList brushList );
	idBrushList				AddBrushesForMapPolygonMesh( const MapPolygonMesh* mapMesh, const idVec3& origin, const idMat3& axis, int entityNum, int primitiveNum, idBrushList brushList );
	idBrushList				AddBrushesForMapEntity( const idMapEntity* mapEnt, int entityNum, idBrushList brushList );
	idBrushList				AddBrushesForMapFile( const idMapFile* mapFile, idBrushList brushList, const idHashIndex* refHash = NULL, const idList<aasMapStaticRef_t>* refs = NULL );
	void					CollectModelProps( const idMapFile* mapFile, idBrushList* brushList, const idHashIndex* refHash = NULL, const idList<aasMapStaticRef_t>* refs = NULL );
	void					PopulatePropSection( const idMapFile* mapFile, const idHashIndex* refHash = NULL, const idList<aasMapStaticRef_t>* refs = NULL, bool isReachRebuild = false, bool prevLoadedBinary = false, uint32 prevPropBakeCRC = 0u );
	//puncho start - Phase 2C H3
	void					SetPieceCutSources( idBrush* brush, int prim );
	idStr					EditorEntityName( int fileEntity ) const;
	static idVec3			CutCentroid( const idList<idVec3>& points );	// aasvis::PointCentroid ( AASBuild_vis.cpp )
	//puncho end
	uint32					CacheOrComputeBasePropCRC( const idMapFile* mapFile, const idHashIndex* refHash, const idList<aasMapStaticRef_t>* refs );
	idStr					cachedCRCMapName;
	unsigned int			cachedCRCGeom;
	uint32					cachedBasePropCRC;
	bool					hasCachedBasePropCRC;
//puncho start - P2b.3.8
	bool					CheckForEntities( const idMapFile* mapFile, idStrList& entityClassNames, bool useSeeds ) const;
//puncho end - P2b.3.8
	void					ChangeMultipleBoundingBoxContents_r( idBrushBSPNode* node, int mask );

private:	// gravitational subdivision
	void					SetPortalFlags_r( idBrushBSPNode* node );
	bool					PortalIsGap( idBrushBSPPortal* portal, int side );
	void					GravSubdivLeafNode( idBrushBSPNode* node );
	void					GravSubdiv_r( idBrushBSPNode* node );
	void					GravitationalSubdivision( idBrushBSP& bsp );

private:	// ledge subdivision
	void					LedgeSubdivFlood_r( idBrushBSPNode* node, const idLedge* ledge );
	void					LedgeSubdivLeafNodes_r( idBrushBSPNode* node, const idLedge* ledge );
	void					LedgeSubdiv( idBrushBSPNode* root );
	bool					IsLedgeSide_r( idBrushBSPNode* node, idFixedWinding* w, const idPlane& plane, const idVec3& normal, const idVec3& origin, const float radius );
	void					AddLedge( const idVec3& v1, const idVec3& v2, idBrushBSPNode* node, int wallSource = -1 );	//puncho - Phase 2C H3: wallSource
	void					FindLeafNodeLedges( idBrushBSPNode* root, idBrushBSPNode* node );
	void					FindLedges_r( idBrushBSPNode* root, idBrushBSPNode* node );
	void					LedgeSubdivision( idBrushBSP& bsp );
	void					WriteLedgeMap( const idStr& fileName, const idStr& ext );

private:	// merging
	bool					AllGapsLeadToOtherNode( idBrushBSPNode* nodeWithGaps, idBrushBSPNode* otherNode );
	bool					MergeWithAdjacentLeafNodes( idBrushBSP& bsp, idBrushBSPNode* node );
	void					MergeLeafNodes_r( idBrushBSP& bsp, idBrushBSPNode* node );
	void					MergeLeafNodes( idBrushBSP& bsp );

private:	// air split (Phase 2C 2C-6 WP6.4, AASBuild_air.cpp)
	void					AirSplit( idBrushBSP& bsp );

private:	// storing file
	void					SetupHash();
	void					ShutdownHash();
	void					ClearHash( const idBounds& bounds );
	int						HashVec( const idVec3& vec );
	bool					GetVertex( const idVec3& v, int* vertexNum );
	bool					GetEdge( const idVec3& v1, const idVec3& v2, int* edgeNum, int v1num );
	bool					GetFaceForPortal( idBrushBSPPortal* portal, int side, int* faceNum );
	bool					GetAreaForLeafNode( idBrushBSPNode* node, int* areaNum );
	int						StoreTree_r( idBrushBSPNode* node );
	void					GetSizeEstimate_r( idBrushBSPNode* parent, idBrushBSPNode* node, struct sizeEstimate_s& size );
	void					SetSizeEstimate( const idBrushBSP& bsp, idAASFileLocal* file );
	bool					StoreFile( const idBrushBSP& bsp );

private:	// the AAS visualizer's overlay (Phase 2C K5.4, AASBuild_vis.cpp)
	bool					WriteAASOutputs( const idStr& aasName, unsigned int mapFileCRC, const idMapFile* mapFile, const idAASReach& reach, int treeDepth = 0, const idHashIndex* refHash = NULL, const idList<aasMapStaticRef_t>* refs = NULL, bool isReachRebuild = false, bool prevLoadedBinary = false, uint32 prevPropBakeCRC = 0u );
	bool					WriteVisOverlay( const idStr& aasName, const idMapFile* mapFile, const idAASReach& reach, bool refused, int treeDepth = 0, const char* stageTmpPath = NULL, const char* sizeSourcePath = NULL );
	//puncho start - Phase 2C H3: the cut sources
	void					CaptureCutSources();	// after StoreFile: each floor and ladder edge's source; frees the table
	void					FreeCutSources();
	//puncho end

};

//puncho - Phase 2C K5.4: deletes <aas file>.aasvis (AASBuild_vis.cpp)
void						AASVis_RemoveOverlay( const idStr& aasName );

// WP-AD8 / WP-BC0 (Gate AAS-D3): Thin forwarder to ToolCancelGuard_RegisterHandlers()
// for process-group / job-object router bake cancellation and staged .tmp cleanup.
void						AASBuild_RegisterCancelHandlers();


// Shared RAII staged temp path tracker (out-of-line methods defined in AASBuild.cpp)
struct aasScopedTmpPath_t
{
	idStr	relTmp;
	int		slot;
	bool	committed;

	aasScopedTmpPath_t() : slot( -1 ), committed( true ) {}
	explicit aasScopedTmpPath_t( const idStr& inRelTmp );
	~aasScopedTmpPath_t();
	void	Reset( const idStr& inRelTmp );
	bool	Commit( const char* finalRelPath );
	void	ReleaseWithoutDelete();
};

// Dual-target (-DDMAP / gameEdit) entityDef lookup & func_aas_solid filter (defined in AASBuild.cpp)
const idDict*	AASBuild_FindEntityDefDict( const char* name, bool makeDefault );
bool			AASBuild_SolidListsType( const idMapEntity* mapEnt, int entityNum, const idStr& type );

// Router bake CVars & staging helpers (defined in AASBuild_router.cpp)
extern idCVar	aas_routerBake;
extern idCVar	aas_routerFormatVersion;
extern idCVar	aas_routerBakeFly;

void	AASBuild_RemoveRouterLists( const char* listsName );
void	AASBuild_RemoveRouterArtifactsOnly( const idStr& aasName );
void	AASBuild_RemoveRouterFiles( const idStr& aasName );
bool	AASBuild_StageProfileForFile(
	const idStr& aasName,
	idAASFileLocal* file,
	int profile,
	bool bake,
	bool keepMaps,
	bool commitOutput,
	int requestedFmt,
	aasScopedTmpPath_t& outScopedListsTmp,
	aasScopedTmpPath_t& outScopedCertTmp,
	idStr& outFinalListsName,
	int& outBakedFmt,
	bool& outDidBake );

#endif /* !__AASBUILD_LOCAL_H__ */
