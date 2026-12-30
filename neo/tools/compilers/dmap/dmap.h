/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2015 Robert Beckebans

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

// guarded since dress.h includes it and dmap.cpp includes both
#ifndef __DMAP_H__
#define __DMAP_H__

#include "../../../renderer/RenderCommon.h"
#include "../../../renderer/DestructCooker.h"

// DMAP TODO
#define DMAP_INLINE_MODELS 1

typedef struct primitive_s
{
	struct primitive_s* next;

	// only one of these will be non-NULL
	struct bspBrush_s* 	brush;			// can be structural or translucent
	struct mapTri_s*	curveTris;		// never structural
	struct mapTri_s*	polyTris;		// RB: new and contribute to BSP, same as brush
} primitive_t;


typedef struct
{
	struct optimizeGroup_s*	groups;
	// we might want to add other fields later
} uArea_t;

typedef struct
{
	idMapEntity* 		mapEntity;		// points into mapFile_t data

	idVec3				origin;
	primitive_t* 		primitives;
	bool				hasPolyTris;	// true if any of the primitives are polyTris
	bool				dmapOnly;		// its entityDef says dmapOnly: compile-time helper, no primitives
	bool				isShareChunk;	// WP-SL3: compiled chunk model (kept outside uEntities[])
	struct tree_s* 		tree;

	int					numAreas;
	uArea_t* 			areas;
} uEntity_t;


// chains of mapTri_t are the general unit of processing
typedef struct mapTri_s
{
	struct mapTri_s* 	next;

	const idMaterial* 	material;
	void* 				mergeGroup;		// we want to avoid merging triangles
	int					emissivePanel;		// 1-based index into dmapGlobals.emissivePanels (0 = not a panel surface); memset keeps it 0
	int					decalProj;			// 1-based index into dmapGlobals.decalProjs for WP-DL1 host surface; memset keeps it 0
	int					decalFallback;		// 1-based index into dmapGlobals.decalProjs for discrete fallback surface; memset keeps it 0

	// RB begin
	int					polygonId;		// n-gon number from original face used for area portal construction

	const MapPolygonMesh*	originalMapMesh;
	// RB end

	// from different fixed groups, like guiSurfs and mirrors
	int					planeNum;			// not set universally, just in some areas

	idDrawVert			v[3];
	//puncho start - camera-relative dmap st: v[].st are stored relative to these whole tiles, see TriListForSide
	idVec2				stBase;
	//puncho end
	const struct hashVert_s* hashVert[3];
	struct optVertex_s* optVert[3];
} mapTri_t;

typedef struct
{
	int					width, height;
	idDrawVert* 		verts;
} mesh_t;


#define	MAX_PATCH_SIZE	32

#define	PLANENUM_LEAF		-1

typedef struct parseMesh_s
{
	struct parseMesh_s* next;
	mesh_t				mesh;
	const idMaterial* 	material;
} parseMesh_t;

typedef struct bspFace_s
{
	struct bspFace_s* 	next;
	int					planenum;
	bool				portal;			// all portals will be selected before
	bool				simpleBSP;		// RB: true if the face is part of a simple structural BSP
	// any non-portals
	bool				checked;		// used by SelectSplitPlaneNum()
	idWinding* 			w;
} bspFace_t;

typedef struct
{
	idVec4		v[2];		// the offset value will always be in the 0.0 to 1.0 range
} textureVectors_t;

typedef struct side_s
{
	int					planenum;
	int					sourceSide;		//puncho - Phase 2C P2 (S5b): this side's index in dmapSourceBrush (in the padding after planenum)

	const idMaterial* 	material;
	textureVectors_t	texVec;
	idVec2i				texSize;
	bool				texValve220;	// RB
	bool				hasSourcePts;	//puncho - Phase 2C P2 (S5b): a Valve 220 side whose map points sourceSide names (in the padding after texValve220)
	uint16				emissivePanel;	// 1-based index into dmapGlobals.emissivePanels (0 = not a panel surface); fills the 2-byte tail pad, so side_t does not grow

	idWinding* 			winding;		// only clipped to the other sides of the brush
	idWinding* 			visibleHull;	// also clipped to the solid parts of the world
} side_t;


typedef struct bspBrush_s
{
	struct bspBrush_s* 	next;
	struct bspBrush_s* 	original;			// chopped up brushes will reference the originals

	int					entitynum;			// editor numbering for messages
	int					brushnum;			// editor numbering for messages
	int					shareRecord;		// WP-SL3: index into idMapFile::sharePlaces (-1 = ordinary brush)
	int					shareSource;		// WP-SL3: chunk primitive index (-1 = ordinary brush)

	const idMaterial* 	contentShader;		// one face's shader will determine the volume attributes

	int					contents;
	bool				opaque;
	int					outputNumber;		// set when the brush is written to the file list
	bool                substractive;       // RB: invert windings when building structural facelist
	bool                simpleBSP;          // RB: hint that the BSP only uses this brush which is the AABB of the non-worldspawn model

	idBounds			bounds;
	int					numsides;
	side_t				sides[6];			// variably sized
} uBrush_t;


typedef struct drawSurfRef_s
{
	struct drawSurfRef_s* 	nextRef;
	int						outputNumber;
} drawSurfRef_t;


typedef struct node_s
{
	// both leafs and nodes
	int					planenum;	// -1 = leaf node
	struct node_s* 		parent;
	idBounds			bounds;		// valid after portalization

	// nodes only
	struct node_s* 		children[2];
	int					nodeNumber;	// set after pruning

	// leafs only
	bool				opaque;		// view can never be inside

	// RB: needed for areaportal construction
	uBrush_t* 			brushlist;	// fragments of all brushes in this leaf
	mapTri_t*			areaPortalTris;
	// --

	int					area;		// determined by flood filling up to areaportals
	int					occupied;	// 1 or greater can reach entity
	uEntity_t* 			occupant;	// for leak file testing

	struct uPortal_s* 	portals;	// also on nodes during construction
} node_t;


typedef struct uPortal_s
{
	idPlane		plane;
	node_t*		onnode;			// NULL = outside box
	node_t*		nodes[2];		// [0] = front side of plane
	struct uPortal_s*	next[2];
	idWinding*	winding;
} uPortal_t;

// a tree_t is created by FaceBSP()
typedef struct tree_s
{
	node_t*		headnode;
	node_t		outside_node;
	idBounds	bounds;
	bool		simpleBSP;		// RB: made by only 1 brush which is the AABB of the non-worldspawn model
} tree_t;

#define	MAX_QPATH			256			// max length of a game pathname

typedef struct
{
	idRenderLightLocal	def;

	idPlane				frustumPlanes[6];		// RB: should be calculated after R_DeriveLightData()
} mapLight_t;

#define	MAX_GROUP_LIGHTS	16

typedef struct optimizeGroup_s
{
	struct optimizeGroup_s*	nextGroup;

	idBounds			bounds;			// set in CarveGroupsByLight

	// all of these must match to add a triangle to the triList
	bool				smoothed;				// curves will never merge with brushes
	int					planeNum;
	int					areaNum;
	const idMaterial* 	material;
	int					numGroupLights;
	mapLight_t* 		groupLights[MAX_GROUP_LIGHTS];	// lights effecting this list
	void* 				mergeGroup;		// if this differs (guiSurfs, mirrors, etc), the
	// groups will not be combined into model surfaces
	// after optimization
	int					emissivePanel;	// 1-based index into dmapGlobals.emissivePanels (0 = not a panel surface); memset keeps it 0
	int					decalProj;		// 1-based index into dmapGlobals.decalProjs for WP-DL1 host surface; memset keeps it 0
	int					decalFallback;	// 1-based index into dmapGlobals.decalProjs for discrete fallback surface; memset keeps it 0
	textureVectors_t	texVec;
	//puncho start - camera-relative dmap st
	idVec2				stBase;			// the mapTri_t::stBase of every triangle in the group
	//puncho end

	bool				surfaceEmited;
	bool				vertexColor;		// the tris carry a meaningful vertex colour: written as .proc vertexFormat 1
	bool				keepVerts;			// Phase 2C 2C-4b: OptimizeAreaGroups leaves the tris as they are (the terrain's blends vary over the group, dress_terrain.cpp); still T-junction fixed
	bool				notBrushSides;		//puncho - Phase 2C P3: some tri came in through AddMapTriToAreas (a patch, mesh, inlined model or dress pass), not from a brush side: it may carry normals of its own, so the smoothing pass leaves the group alone

	mapTri_t* 			triList;
	mapTri_t* 			regeneratedTris;	// after each island optimization
	idVec3				axis[2];			// orthogonal to the plane, so optimization can be 2D
} optimizeGroup_t;

// all primitives from the map are added to optimzeGroups, creating new ones as needed
// each optimizeGroup is then split into the map areas, creating groups in each area
// each optimizeGroup is then divided by each light, creating more groups
// the final list of groups is then tjunction fixed against all groups, then optimized internally
// multiple optimizeGroups will be merged together into .proc surfaces, but no further optimization
// is done on them


//=============================================================================

// dmap.cpp

typedef enum
{
	SO_NONE,			// 0
	SO_MERGE_SURFACES,	// 1
	SO_CULL_OCCLUDED,	// 2
	SO_CLIP_OCCLUDERS,	// 3
	SO_CLIP_SILS,		// 4
	SO_SIL_OPTIMIZE		// 5
} shadowOptLevel_t;

// one func_emissive panel: its primitives were folded into worldspawn, and its dials are read
// from the .map at load. geometryCRC is the panel entity's CRC taken before the fold, so the
// game can match a panel's dials to the surfaces dmap recorded under it in the .proc table.
typedef struct
{
	idStr			name;
	uint32			geometryCRC;
	idList<idVec2i>	surfaces;		// ( areaNum, surfaceNum ) on worldspawn
} dmapEmissivePanel_t;

// one WP-DL1 brush-blend func_decal projector: host surfaces carry planar Layer-B projection
// in Forward+ / G-buffer _xdual without extra draw calls; discrete fallback surfaces still
// compile so r_decalBrushBlend 0 restores exact discrete rendering without re-baking.
typedef struct
{
	idStr				name;
	const idMaterial*	material;
	idVec4				sPlane;
	idVec4				tPlane;
	idVec4				farFadePlane;		// normalized midpoint plane: abs(dot(p4, plane)) <= 1 inside box
	idVec3				projNormal;
	float				invFadeDepth;		// halfDepth / fade, or 0 for hard edge
	float				heightSharpness;
	float				opacity;
	int					decalMode;			// 0 = full, 1 = normalAO, 2 = heightPbr
	idList<idVec2i>		surfaces;			// ( areaNum, surfaceNum ) on host world geometry
	idList<idVec2i>		fallbackSurfaces;	// ( areaNum, surfaceNum ) on discrete fallback geometry
} dmapDecalProj_t;

// WP-SL3: sharelocked prefab flags (must match PROC_SHARE_PLACE_* in ProcCooker.h)
static constexpr uint32 DMAP_SHARE_PLACE_EMITTED_IN_WORLD = ( 1u << 0 );
static constexpr uint32 DMAP_SHARE_PLACE_NO_AREA          = ( 1u << 1 );
static constexpr uint32 DMAP_SHARE_PLACE_NOTHING_TO_DRAW  = ( 1u << 2 );

// WP-SL3: one referenced func_sharechunk compiled once in its own chunk-local coordinates
typedef struct
{
	int			chunkIndex;			// index into idMapFile::shareChunks
	idStr		name;				// chunk model name
	uEntity_t	entity;				// compiled chunk entity (isShareChunk = true)
	int			numPlaces;			// total placements referencing this chunk
	int			numNoArea;			// placements touching 0 areas
	int			numSingleArea;		// placements kept shared in 1 area
	int			numStraddle;		// placements touching >1 areas
	int			numEmittedInWorld;	// placements emitted as unique world faces
	bool		hasDrawnGeometry;	// false for caulk/portal-only chunks (C-14)
	int			numOutSurfaces;		// emitted surfaces for dmap_shareReport
	int			numOutTris;			// emitted triangles for dmap_shareReport
} dmapShareChunk_t;

// WP-SL3: one placement record classified by the world area census
typedef struct
{
	int			chunkIndex;			// index into dmapGlobals.shareChunks
	uint32		flags;				// DMAP_SHARE_PLACE_*
	int			areaNum;			// >= 0 for single-area shared copy, -1 otherwise
	double		origin[3];
	double		rotation[9];		// row-major 3x3 matching idMapSharePlace
} dmapSharePlace_t;

typedef struct
{
	// mapFileBase will contain the qpath without any extension: "maps/test_box"
	char		mapFileBase[1024];

	idMapFile*	dmapFile;

	idPlaneSet	mapPlanes;
	idHashTableT<int, int>	splitPlanesCounter;

	int			numEntities;
	uEntity_t*	uEntities;

	int			entityNum;

	idList<mapLight_t*>	mapLights;

	bool	exportDebugVisuals;
	bool	exportObj;			// write Wavefront OBJ of .proc file for Blender
	bool	asciiTree;			// BSP tree visualization in the .proc file
	bool	noOptimize;
	bool	verboseentities;
	bool	noCurves;
	bool	fullCarve;
	bool	noModelBrushes;
	bool	noTJunc;
	bool	noMerge;
	bool	noFlood;
	bool	noClipSides;		// don't cut sides by solid leafs, use the entire thing
	bool	noLightCarve;		// extra triangle subdivision by light frustums

	idBounds	drawBounds;
	bool	drawflag;

	bool	bspAlternateSplitWeights;
	idVec3	blockSize;			// size of the blocks used for splitting
	int		chunkGrid;			// -chunkGrid: the world's lit surfaces are cut on this grid ( dress_chunk.cpp ), 0 = not cut, -1 = not given ( the worldspawn key chunkGrid decides )

	int		totalInlinedModels;

	idList<dmapEmissivePanel_t>	emissivePanels;	// func_emissive panels folded into worldspawn; filled in LoadDMapFile before the dress passes
	idList<dmapDecalProj_t>		decalProjs;		// WP-DL1 brush-blended func_decal projectors; filled in DressDecalsPreOptimize

	// WP-SL3: kept separate from uEntities[] so dmapGlobals.numEntities == dmapFile->GetNumEntities() always holds (AcousticStageA)
	bool						loadRefused;		// true when LoadDMapFile refused a map (share errors / dmap_shareExpand 0)
	idList<dmapShareChunk_t>	shareChunks;		// referenced chunks compiled once each
	idList<dmapSharePlace_t>	sharePlaces;		// per-record area census classification
	idList<idBounds>			shareAreaBounds;	// C-22: per-area exact visible-hull union of world + copy drawn faces
	idList<destructObject_t>	destructObjects;	// SJ4-A: cooked func_destruct fracture objects for 'DSTR'
} dmapGlobals_t;

extern dmapGlobals_t dmapGlobals;
extern idCVar dmap_shareExpand;
extern idCVar dmap_shareStraddle;
extern idCVar dmap_shareReport;
extern const idMapBrush* dmapSourceBrush;	//puncho - Phase 2C P2 (S5b): the map brush ParseBrush is turning into buildBrush, else NULL
extern idCVar dmap_blockSplitFix;	//puncho - Phase 2C P2.5: facebsp.cpp's; LeakFill (ubrush.cpp) acts only with it
extern idCVar dmap_brushBaseWindings;	//puncho - Phase 2C P2.1: ubrush.cpp's; dmap_visibleHullFix (usurface.cpp) acts only with it
extern idCVar dmap_groupIndex;	//puncho - Phase 2C wave 2: usurface.cpp's; WriteOutputSurfaces (output.cpp) and DressChunkWorldSurfaces (dress_chunk.cpp) read it too

extern idCVar dmap_maxSurfaceVerts;
//puncho start - P2b.1.10g: dmap.cpp's; OptimizeGroupList counts its groups and the largest group's tris when
// dmap_phaseTimes is set
extern idCVar dmap_phaseTimes;
extern int dmapOptimizeGroups;
extern int dmapMaxGroupTris;
//puncho end
//puncho start - R1.4: componentwise compile maxima of per-group cursors
extern int dmapMaxGroupVerts;
extern int dmapMaxGroupEdges;
//puncho end

int FindFloatPlane( const idPlane& plane, bool* fixedDegeneracies = NULL );


//=============================================================================

// brush.cpp

#ifndef CLIP_EPSILON
	#define	CLIP_EPSILON	0.1f
#endif

#define	PSIDE_FRONT			1
#define	PSIDE_BACK			2
#define	PSIDE_BOTH			(PSIDE_FRONT|PSIDE_BACK)
#define	PSIDE_FACING		4

extern int c_nodes;	//puncho - P2b.1.10g: ubrush.cpp's; only FreeTree_r writes it (c_nodes--), nothing increments or reads it

int	CountBrushList( uBrush_t* brushes );
uBrush_t* AllocBrush( int numsides );
void FreeBrush( uBrush_t* brushes );
void FreeBrushList( uBrush_t* brushes );
uBrush_t* CopyBrush( uBrush_t* brush );
void PrintBrush( uBrush_t* brush );
bool BoundBrush( uBrush_t* brush );
bool CreateBrushWindings( uBrush_t* brush );
uBrush_t*	BrushFromBounds( const idBounds& bounds );
float BrushVolume( uBrush_t* brush );
void WriteBspBrushMap( const char* name, uBrush_t* list );

void FilterBrushesIntoTree( uEntity_t* e );

void SplitBrush( uBrush_t* brush, int planenum, uBrush_t** front, uBrush_t** back );
node_t* AllocNode();


//=============================================================================

// map.cpp

bool 		LoadDMapFile( const char* filename );
void		FreeOptimizeGroupList( optimizeGroup_t* groups );
void		FreeDMapFile();

//=============================================================================

// portals.cpp

#define	MAX_INTER_AREA_PORTALS	1024

struct interAreaPortal_t
{
	int				area0, area1;
	side_t*			side = NULL;

	// RB begin
	int				polygonId;
	idFixedWinding	w;
	// RB end
};

extern idList<interAreaPortal_t> interAreaPortals;

bool PlaceOccupant( node_t* headnode, idVec3 origin, uEntity_t* occupant );
bool FloodEntities( tree_t* tree );
bool LeakFill( uEntity_t* e );	//puncho - Phase 2C P2.5: ubrush.cpp
void FillOutside( uEntity_t* e );
void FloodAreas( uEntity_t* e );
void MakeTreePortals( tree_t* tree );
void MakeTreePortals_r( node_t* node );	//puncho - Phase 2C P2.3: the leaf repair portalizes the node a leaf becomes
void FreePortal( uPortal_t* p );
bool Portal_Passable( uPortal_t*  p );

//=============================================================================

//puncho start - Phase 2C 2C-7 K1/K2: portalcheck.cpp, the unsealed-visportal check and the portal summary
// FloodAreas begins the record for the world entity; the area flood records every portal a visportal refused
// (once, from the portal's front leaf); ProcessModel calls PortalCheck right after FloodAreas, which reports and
// frees the record. Nothing here changes the tree, the areas or the inter-area portals.
extern bool dmapPortalRecording;
void PortalCheckBegin();
void PortalCheckRecord( uPortal_t* p, const side_t* side, const uBrush_t* brush, const mapTri_t* tri );
void PortalCheck( uEntity_t* e );
void PortalCheckStaleFiles();
//puncho end

//=============================================================================

// glfile.cpp -- write a debug file to be viewd with glview.exe

idVec4 PickDebugColor( int area );
void WriteGLViewBSP( tree_t* tree, const char* source, int entityNum, bool force = false );
void WriteGLViewFacelist( bspFace_t* list, const char* source, bool force = false );

//=============================================================================

// leakfile.cpp

void LeakFile( tree_t* tree );

//=============================================================================

// facebsp.cpp

tree_t* AllocTree();
void FreeTree( tree_t* tree );

void FreeTree_r( node_t* node );
void FreeTreePortals_r( node_t* node );

void PrintTree_r( node_t* node, int depth );


bspFace_t*	MakeStructuralBspFaceList( primitive_t* list );
//bspface_t*	MakeVisibleBspFaceList( primitive_t* list );
tree_t*		FaceBSP( bspFace_t* list );

node_t*		NodeForPoint( node_t* node, const idVec3& origin );

//=============================================================================

// surface.cpp

mapTri_t* CullTrisInOpaqueLeafs( mapTri_t* triList, tree_t* tree );
void	ClipSidesByTree( uEntity_t* e );
void	ShareCensusAndBounds( uEntity_t* e );	// WP-SL3 / WP-SL6: area census (C-14) and visible-hull area bounds (C-22)
void	SplitTrisToSurfaces( mapTri_t* triList, tree_t* tree );
void	PutPrimitivesInAreas( uEntity_t* e );
void	GroupIndexEnd();	//puncho - Phase 2C wave 2 (dmap_groupIndex): ends the group index PutPrimitivesInAreas begins; ProcessModel calls it after DressAreasPreOptimize
// clips one tri into the non-opaque areas of e's tree and adds copies of the pieces to the
// areas' optimize groups; the caller keeps tri. Used for curves, inlined models and the dress passes
void	AddMapTriToAreas( mapTri_t* tri, uEntity_t* e );
void	Prelight( uEntity_t* e );

// RB begin
void	FilterMeshesIntoTree( uEntity_t* e );
// RB end

//=============================================================================

// tritjunction.cpp

extern const int tjunctionHashHeadBytes;	//puncho - R1.4

struct hashVert_s*	GetHashVert( idVec3& v );
void	HashTriangles( optimizeGroup_t* groupList );
void	FreeTJunctionHash();
int		CountGroupListTris( const optimizeGroup_t* groupList );
void	FixEntityTjunctions( uEntity_t* e );
void	FixAreaGroupsTjunctions( optimizeGroup_t* groupList );
void	FixGlobalTjunctions( uEntity_t* e );

//=============================================================================

// optimize.cpp -- triangle mesh reoptimization

//puncho start - R1.4: optimizer caps fill whole bit widths
#define OPT_VERTEX_BITS			16
#define MAX_OPT_VERTEXES		( 1 << OPT_VERTEX_BITS )
#define OPT_EDGE_BITS			18
#define MAX_OPT_EDGES			( 1 << OPT_EDGE_BITS )
// one optimizer group's working set (Q1.4a): the fixed vertex/edge arrays, the T-junction bucket heads, the group's
// input tris and everything allocated inside the group, in requested bytes
#define OPT_WORKING_SET_BITS	25
#define MAX_OPT_WORKING_SET		( 1ull << OPT_WORKING_SET_BITS )

extern uint64	optWorkingSetLive;		// requested bytes; between groups the fixed arrays and hash heads only
extern uint64	optWorkingSetPeak;		// highest live of any group this compile, 0 with no group
void	ResetOptWorkingSet();				// before each compile (an Error can leave a group open in the engine's dmap)
void	ReserveOptWorkingSet( uint64 bytes );	// inside a group, before the caller allocates; refuses past the cap
void	ReleaseOptWorkingSet( uint64 bytes );	// inside a group, as the caller frees what it reserved
//puncho end

// the shadow volume optimizer call internal optimizer routines, normal triangles
// will just be done by OptimizeEntity()


typedef struct optVertex_s
{
	idDrawVert	v;
	idVec3	pv;					// projected against planar axis, third value is 0
	struct optEdge_s* edges;
	struct optVertex_s*	islandLink;
	bool	addedToIsland;
	bool	emited;			// when regenerating triangles
} optVertex_t;

typedef struct optEdge_s
{
	optVertex_t*	v1, *v2;
	struct optEdge_s*	islandLink;
	bool	addedToIsland;
	bool	created;		// not one of the original edges
	bool	combined;		// combined from two or more colinear edges
	struct optTri_s*	frontTri, *backTri;
	struct optEdge_s* v1link, *v2link;
} optEdge_t;

typedef struct optTri_s
{
	struct optTri_s*	next;
	idVec3		midpoint;
	optVertex_t*	v[3];
	bool	filled;
} optTri_t;

typedef struct
{
	optimizeGroup_t*	group;
	optVertex_t*	verts;
	optEdge_t*	edges;
	optTri_t*	tris;
} optIsland_t;


void	OptimizeEntity( uEntity_t* e );
void	OptimizeGroupList( optimizeGroup_t* groupList );

//=============================================================================

// tritools.cpp

mapTri_t*	AllocTri();
void		FreeTri( mapTri_t* tri );
int			CountTriList( const mapTri_t* list );
mapTri_t*	MergeTriLists( mapTri_t* a, mapTri_t* b );
mapTri_t*	CopyTriList( const mapTri_t* a );
void		FreeTriList( mapTri_t* a );
mapTri_t*	CopyMapTri( const mapTri_t* tri );
float		MapTriArea( const mapTri_t* tri );
mapTri_t*	RemoveBadTris( const mapTri_t* tri );
void		BoundTriList( const mapTri_t* list, idBounds& b );
void		FlipTriList( mapTri_t* tris );
void		TriVertsFromOriginal( mapTri_t* tri, const mapTri_t* original );
void		PlaneForTri( const mapTri_t* tri, idPlane& plane );
idWinding*	WindingForTri( const mapTri_t* tri );
mapTri_t*	WindingToTriList( const idWinding* w, const mapTri_t* originalTri );
void		ClipTriList( const mapTri_t* list, const idPlane& plane, float epsilon, mapTri_t** front, mapTri_t** back );

//=============================================================================

// output.cpp

// RB: slightly changed variant from output.cpp to number both nodes and leafs
int			NumberNodes_r( node_t* node, int nextNode, int& nextLeaf );
int			NumberNodes_r( node_t* node, int nextNumber );

srfTriangles_t*	ShareMapTriVerts( const mapTri_t* tris, const int maxVerts, const mapTri_t** rest, const bool carriesColor, idList<idVec2>& texCoords );	//puncho - camera-relative dmap st: texCoords gets the full st of each vertex
bool WriteOutputFile(); //puncho - TC1

//=============================================================================

#endif /* !__DMAP_H__ */
