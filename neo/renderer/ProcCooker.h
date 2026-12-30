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

#ifndef __PROC_COOKER_H__
#define __PROC_COOKER_H__

/*
===============================================================================

	UBC1 'BPRC' v2 Wire Format, Shared Pure-CPU Proc Cooker, and O(1) 'NODE' Seek
	- Pure CPU: zero idRenderWorldLocal / RenderWorld_local.h / tr / backEnd /
	  deviceManager / NVRHI dependencies; links cleanly into BOTH RBDoom3BFG
	  and rbdmap.
	- NEVER included in precompiled.h, File_Resource.h, RenderCommon.h, or
	  RenderWorld_local.h.

===============================================================================
*/

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

#include "../idlib/containers/BinaryContainerFormat.h"

class idBinContainerWriter;
class idFile;
class idFile_Memory;
class idMaterial;
class idRenderModel;

extern idCVar r_areaTangents;
extern idCVar r_areaTangentsLog;
extern idCVar proc_writeBinary;
extern idCVar proc_binaryVerify;

inline constexpr double PROC_AREA_CHUNK_SNAP = 8192.0;
inline constexpr int    PROC_MAX_AREA_CHUNKS = 65536;

// Returns N for a model named exactly "_area<N>" (N >= 0, no sign, no leading zero, <= 9 digits), else -1.
int R_AreaNumForModelName( const char* name );

/*
===============================================================================
	UBC1 'BPRC' v2 Container & Section Constants
===============================================================================
*/

inline constexpr char     BPRC_UBC_ASSET_TYPE[5]   = "BPRC";
inline constexpr uint16_t BPRC_UBC_FORMAT_VERSION  = 2u;
inline constexpr uint16_t BPRC_UBC_SECTION_VERSION = 1u;

inline constexpr char BPRC_SEC_HEAD[5] = "HEAD";
inline constexpr char BPRC_SEC_NODE[5] = "NODE";
inline constexpr char BPRC_SEC_PORT[5] = "PORT";
inline constexpr char BPRC_SEC_STRT[5] = "STRT";
inline constexpr char BPRC_SEC_MATS[5] = "MATS";
inline constexpr char BPRC_SEC_MODL[5] = "MODL";
inline constexpr char BPRC_SEC_SURF[5] = "SURF";
inline constexpr char BPRC_SEC_VERT[5] = "VERT";
inline constexpr char BPRC_SEC_INDX[5] = "INDX";
inline constexpr char BPRC_SEC_AUXV[5] = "AUXV";
inline constexpr char BPRC_SEC_MOCG[5] = "MOCG";
inline constexpr char BPRC_SEC_EMIS[5] = "EMIS";
inline constexpr char BPRC_SEC_DECL[5] = "DECL";

// WP-SL5: brush sharelocks section ('SHRL') carries UBC_SEC_FLAG_REQUIRED so pre-WP-SL5
// builds reject 'SHRL' containers cleanly via ValidateRequiredSections().
// 'SHAD' remains pre-reserved and excluded from ValidateRequiredSections' allowlist.
inline constexpr char BPRC_SEC_SHRL[5] = "SHRL";
inline constexpr char BPRC_SEC_DSTR[5] = "DSTR";
inline constexpr char BPRC_SEC_SHAD[5] = "SHAD";

inline constexpr int BPRC_KNOWN_SECTION_COUNT = 15;

// ubcHeader_t::assetFlags (identical between direct maps/*.proc and derived generated/*.bproc)
inline constexpr uint32_t BPRC_ASSET_FLAG_AREA_TANGENTS = ( 1u << 0 );
inline constexpr uint32_t BPRC_ASSET_FLAG_SIL_REMAP     = ( 1u << 1 );
inline constexpr uint32_t BPRC_ASSET_FLAG_HAS_MOC       = ( 1u << 2 );
inline constexpr uint32_t BPRC_ASSET_FLAG_HAS_EMIS      = ( 1u << 3 );
inline constexpr uint32_t BPRC_ASSET_FLAG_HAS_DECAL     = ( 1u << 4 );
inline constexpr uint32_t BPRC_ASSET_FLAG_HAS_SHARELOCK = ( 1u << 5 );
inline constexpr uint32_t BPRC_ASSET_FLAG_HAS_DESTRUCT  = ( 1u << 6 );
inline constexpr uint32_t BPRC_KNOWN_ASSET_FLAGS        = 0x0000007Fu;

// WP-SL5: sharelock placement flags and 'SHRL' wire constants
inline constexpr uint32_t BPRC_SHRL_VERSION                 = 1u;
inline constexpr uint32_t PROC_SHARE_PLACE_EMITTED_IN_WORLD = ( 1u << 0 );
inline constexpr uint32_t PROC_SHARE_PLACE_NO_AREA          = ( 1u << 1 );
inline constexpr uint32_t PROC_SHARE_PLACE_NOTHING_TO_DRAW  = ( 1u << 2 );
inline constexpr uint32_t BPRC_KNOWN_SHARE_PLACE_FLAGS      =
	PROC_SHARE_PLACE_EMITTED_IN_WORLD | PROC_SHARE_PLACE_NO_AREA | PROC_SHARE_PLACE_NOTHING_TO_DRAW;

// bprocDiskModel_t::flags
inline constexpr uint32_t BPRC_MODEL_FLAG_WORLD_AREA       = ( 1u << 0 );
inline constexpr uint32_t BPRC_MODEL_FLAG_IS_STATIC_WORLD  = ( 1u << 1 );
inline constexpr uint32_t BPRC_MODEL_FLAG_HAS_DRAW         = ( 1u << 2 );
inline constexpr uint32_t BPRC_MODEL_FLAG_HAS_INTERACT     = ( 1u << 3 );
inline constexpr uint32_t BPRC_MODEL_FLAG_HAS_SHADOW       = ( 1u << 4 );
inline constexpr uint32_t BPRC_MODEL_FLAG_HAS_OCCLUDER     = ( 1u << 5 );
inline constexpr uint32_t BPRC_MODEL_FLAG_HAS_SHADOW_PROXY = ( 1u << 6 );
inline constexpr uint32_t BPRC_KNOWN_MODEL_FLAGS           = 0x0000007Fu;

// bprocDiskSurface_t::flags
inline constexpr uint32_t BPRC_SURF_FLAG_GENERATE_NORMALS    = ( 1u << 0 );
inline constexpr uint32_t BPRC_SURF_FLAG_TANGENTS_CALCULATED = ( 1u << 1 );
inline constexpr uint32_t BPRC_SURF_FLAG_PERFECT_HULL        = ( 1u << 2 );
inline constexpr uint32_t BPRC_SURF_FLAG_IS_AUTO_CHUNKED     = ( 1u << 3 );
inline constexpr uint32_t BPRC_SURF_FLAG_HAS_GEOMETRY        = ( 1u << 4 );
inline constexpr uint32_t BPRC_KNOWN_SURF_FLAGS              = 0x0000001Fu;

inline constexpr int      BPRC_MAX_NODE_TREE_DEPTH = 512;
inline constexpr uint32_t BPRC_MAX_AREA_NODES      = ( 1u << 22 );

/*
===============================================================================
	UBC1 'BPRC' v2 Little-Endian Wire Structs (Zero Padding Holes)
===============================================================================
*/

struct bprocHead_t
{
	uint32_t procSourceVersion;     //  0..3   3, 4, or 5
	uint32_t sizeofTriIndex;        //  4..7   sizeof(triIndex_t)
	double   areaChunkSnap;         //  8..15  8192.0
	uint64_t cookRecipeHash64;      // 16..23  FNV-64a over cvars + sizes + MATS flags
	uint32_t numModels;             // 24..27
	uint32_t numSurfaces;           // 28..31
	uint32_t numPortalAreas;        // 32..35
	uint32_t numInterAreaPortals;   // 36..39
	uint32_t numAreaNodes;          // 40..43
	uint32_t numEmissivePanels;     // 44..47
	uint32_t numDecalProjs;         // 48..51
	uint32_t numMaterials;          // 52..55
	uint32_t headFlags;             // 56..59  must be 0
	uint32_t reserved;              // 60..63  must be 0
};
static_assert( sizeof( bprocHead_t ) == 64 );
static_assert( std::is_trivially_copyable_v< bprocHead_t > );

struct bprocDiskNode_t
{
	float   plane[4];               //  0..15
	int32_t children[2];            // 16..23
};
static_assert( sizeof( bprocDiskNode_t ) == 24 );
static_assert( std::is_trivially_copyable_v< bprocDiskNode_t > );

struct bprocPortalHead_t
{
	uint32_t numPortalAreas;        //  0..3
	uint32_t numInterAreaPortals;   //  4..7
	uint32_t totalPoints;           //  8..11
	uint32_t reserved;              // 12..15  must be 0
};
static_assert( sizeof( bprocPortalHead_t ) == 16 );
static_assert( std::is_trivially_copyable_v< bprocPortalHead_t > );

struct bprocDiskPortal_t
{
	int32_t  area0;                 //  0..3
	int32_t  area1;                 //  4..7
	uint32_t firstPoint;            //  8..11
	uint32_t numPoints;             // 12..15
};
static_assert( sizeof( bprocDiskPortal_t ) == 16 );
static_assert( std::is_trivially_copyable_v< bprocDiskPortal_t > );

struct bprocStringRef_t
{
	uint32_t nameOffset;            //  0..3
	uint32_t nameLength;            //  4..7
};
static_assert( sizeof( bprocStringRef_t ) == 8 );
static_assert( std::is_trivially_copyable_v< bprocStringRef_t > );

struct bprocDiskModel_t
{
	uint32_t nameOffset;            //  0..3
	uint32_t nameLength;            //  4..7
	uint32_t firstSurf;             //  8..11
	uint32_t numSurfs;              // 12..15
	int32_t  areaNum;               // 16..19  -1 if not world area
	uint32_t flags;                 // 20..23  BPRC_MODEL_FLAG_*
	float    chunkOrigin[3];        // 24..35
	float    absBounds[6];          // 36..59  mins[0..2], maxs[0..2]
	float    localBounds[6];        // 60..83  mins[0..2], maxs[0..2]
	uint32_t reserved;              // 84..87  must be 0
};
static_assert( sizeof( bprocDiskModel_t ) == 88 );
static_assert( std::is_trivially_copyable_v< bprocDiskModel_t > );

struct bprocDiskSurface_t
{
	int32_t  surfId;                //   0..3
	int32_t  materialIdx;           //   4..7  -1 = NULL material, else [0, numMaterials)
	uint32_t firstVert;             //   8..11
	uint32_t numVerts;              //  12..15
	uint32_t firstIndex;            //  16..19
	uint32_t numIndexes;            //  20..23
	uint32_t firstSilIndex;         //  24..27
	uint32_t numSilIndexes;         //  28..31
	uint32_t firstMirrored;         //  32..35
	uint32_t numMirrored;           //  36..39
	uint32_t firstDupVertPair;      //  40..43
	uint32_t numDupVertPairs;       //  44..47
	uint32_t firstDomTri;           //  48..51
	uint32_t numDomTris;            //  52..55
	uint32_t firstMocVert;          //  56..59
	uint32_t numMocVerts;           //  60..63
	uint32_t firstMocIndex;         //  64..67
	uint32_t numMocIndexes;         //  68..71
	float    bounds[6];             //  72..95 mins[0..2], maxs[0..2]
	uint32_t flags;                 //  96..99 BPRC_SURF_FLAG_*
	uint32_t reserved[3];           // 100..111 must be 0
};
static_assert( sizeof( bprocDiskSurface_t ) == 112 );
static_assert( std::is_trivially_copyable_v< bprocDiskSurface_t > );

struct bprocIndxHead_t
{
	uint32_t totalIndexes;          //  0..3
	uint32_t totalSilIndexes;       //  4..7
	uint32_t silByteOffset;         //  8..11  16-B aligned offset from start of INDX section
	uint32_t reserved;              // 12..15  must be 0
};
static_assert( sizeof( bprocIndxHead_t ) == 16 );
static_assert( std::is_trivially_copyable_v< bprocIndxHead_t > );

struct bprocAuxvHead_t
{
	uint32_t totalDomTris;          //  0..3
	uint32_t totalMirrored;         //  4..7
	uint32_t totalDupPairs;         //  8..11
	uint32_t reserved;              // 12..15  must be 0
};
static_assert( sizeof( bprocAuxvHead_t ) == 16 );
static_assert( std::is_trivially_copyable_v< bprocAuxvHead_t > );

struct bprocMocHead_t
{
	uint32_t totalMocVerts;         //  0..3
	uint32_t totalMocIndexes;       //  4..7
	uint32_t mocIdxByteOffset;      //  8..11  16-B aligned offset from start of MOCG section
	uint32_t reserved;              // 12..15  must be 0
};
static_assert( sizeof( bprocMocHead_t ) == 16 );
static_assert( std::is_trivially_copyable_v< bprocMocHead_t > );

struct bprocEmisHead_t
{
	uint32_t numPanels;             //  0..3
	uint32_t totalSurfs;            //  4..7
	uint32_t reserved[2];           //  8..15  must be 0
};
static_assert( sizeof( bprocEmisHead_t ) == 16 );
static_assert( std::is_trivially_copyable_v< bprocEmisHead_t > );

struct bprocDiskEmissivePanel_t
{
	uint32_t nameOffset;            //  0..3
	uint32_t nameLength;            //  4..7
	uint32_t geometryCRC;           //  8..11
	uint32_t firstSurf;             // 12..15
	uint32_t numSurfs;              // 16..19
	uint32_t reserved;              // 20..23  must be 0
};
static_assert( sizeof( bprocDiskEmissivePanel_t ) == 24 );
static_assert( std::is_trivially_copyable_v< bprocDiskEmissivePanel_t > );

struct bprocAreaSurfPair_t
{
	int32_t areaNum;                //  0..3
	int32_t surfNum;                //  4..7
};
static_assert( sizeof( bprocAreaSurfPair_t ) == 8 );
static_assert( std::is_trivially_copyable_v< bprocAreaSurfPair_t > );

struct bprocDeclHead_t
{
	uint32_t numProjs;              //  0..3
	uint32_t totalSurfs;            //  4..7
	uint32_t totalFallbackSurfs;    //  8..11
	uint32_t reserved;              // 12..15  must be 0
};
static_assert( sizeof( bprocDeclHead_t ) == 16 );
static_assert( std::is_trivially_copyable_v< bprocDeclHead_t > );

struct bprocDiskDecalProj_t
{
	uint32_t nameOffset;            //   0..3
	uint32_t nameLength;            //   4..7
	uint32_t matNameOffset;         //   8..11
	uint32_t matNameLength;         //  12..15
	float    sPlane[4];             //  16..31
	float    tPlane[4];             //  32..47
	float    farFadePlane[4];       //  48..63
	float    projNormal[3];         //  64..75
	float    invFadeDepth;          //  76..79
	float    heightSharpness;       //  80..83
	float    opacity;               //  84..87
	int32_t  decalMode;             //  88..91
	uint32_t firstSurf;             //  92..95
	uint32_t numSurfs;              //  96..99
	uint32_t firstFallback;         // 100..103
	uint32_t numFallback;           // 104..107
	uint32_t reserved;              // 108..111 must be 0
};
static_assert( sizeof( bprocDiskDecalProj_t ) == 112 );
static_assert( std::is_trivially_copyable_v< bprocDiskDecalProj_t > );

// WP-SL5: 'SHRL' section wire structs (zero padding holes, 8-byte aligned before doubles)
// Layout: bprocShrlHead_t, bprocStringRef_t[numChunks], bprocDiskSharePlace_t[numPlaces], bprocDiskShareAreaBounds_t[numAreaBounds]
struct bprocShrlHead_t
{
	uint32_t version;               //  0..3   must be BPRC_SHRL_VERSION (1)
	uint32_t numChunks;             //  4..7
	uint32_t numPlaces;             //  8..11
	uint32_t numAreaBounds;         // 12..15
};
static_assert( sizeof( bprocShrlHead_t ) == 16 );
static_assert( std::is_trivially_copyable_v< bprocShrlHead_t > );

struct bprocDiskSharePlace_t
{
	int32_t  chunkIndex;            //   0..3
	uint32_t flags;                 //   4..7  PROC_SHARE_PLACE_*
	int32_t  areaNum;               //   8..11 >= 0 for single-area shared copy, -1 otherwise
	uint32_t pad;                   //  12..15 must be 0
	double   origin[3];             //  16..39 exact IEEE-754 float64
	double   rotation[9];           //  40..111 row-major 3x3 exact IEEE-754 float64
};
static_assert( sizeof( bprocDiskSharePlace_t ) == 112 );
static_assert( std::is_trivially_copyable_v< bprocDiskSharePlace_t > );

struct bprocDiskShareAreaBounds_t
{
	int32_t  areaNum;               //  0..3
	float    mins[3];               //  4..15
	float    maxs[3];               // 16..27
};
static_assert( sizeof( bprocDiskShareAreaBounds_t ) == 28 );
static_assert( std::is_trivially_copyable_v< bprocDiskShareAreaBounds_t > );

// Wire-compatibility checks for zero-copy bulk arrays
static_assert( sizeof( idDrawVert ) == 32 );
static_assert( sizeof( idVec4 ) == 16 );
static_assert( sizeof( unsigned int ) == 4 );
static_assert( sizeof( dominantTri_t ) == 16 && offsetof( dominantTri_t, normalizationScale ) == 4 );

/*
===============================================================================
	Shared Pure-CPU Cook Input / Output Structures
===============================================================================
*/

struct procRawSurfaceInput_t
{
	idStr                   materialName;
	int                     vertexFormat = PROC_VERTEX_FORMAT_BASIC;
	int                     numVerts = 0;
	int                     numIndexes = 0;
	std::vector<float>      verts;      // numVerts * (8 or 12)
	std::vector<triIndex_t> indexes;    // numIndexes
};

struct procRawModelInput_t
{
	idStr                               name;
	bool                                isWorldArea = false;
	int                                 areaNum = -1;
	std::vector<procRawSurfaceInput_t>  surfaces;
};

struct procPortalInput_t
{
	int32_t             area0 = 0;
	int32_t             area1 = 0;
	std::vector<idVec3> points;
};

struct procEmissivePanelInput_t
{
	idStr                name;
	uint32_t             geometryCRC = 0u;
	std::vector<idVec2i> surfaces;
};

struct procDecalProjInput_t
{
	idStr                name;
	idStr                materialName;
	idVec4               sPlane = vec4_zero;
	idVec4               tPlane = vec4_zero;
	idVec4               farFadePlane = vec4_zero;
	idVec3               projNormal = vec3_origin;
	float                invFadeDepth = 0.0f;
	float                heightSharpness = 0.1f;
	float                opacity = 1.0f;
	int32_t              decalMode = 0;
	std::vector<idVec2i> surfaces;
	std::vector<idVec2i> fallbackSurfaces;
};

struct procShareChunk_t
{
	idStr modelName;
};

struct procSharePlace_t
{
	int32_t  chunkIndex;
	uint32_t flags;
	int32_t  areaNum;		// >= 0 for single-area shared copy, -1 otherwise
	double   origin[3];
	double   rotation[9];	// row-major 3x3 matching idMapSharePlace
};

struct procShareAreaBounds_t
{
	int32_t  areaNum;
	idBounds bounds;		// exact visible-hull union of world + copy drawn faces in this area (C-22)
};

struct procCookInput_t
{
	uint32_t                              procSourceVersion = 5u;
	uint32_t                              mapFileGeometryCRC = 0u;
	uint32_t                              numPortalAreas = 0u;
	std::vector<procRawModelInput_t>      models;
	std::vector<procPortalInput_t>        portals;
	std::vector<bprocDiskNode_t>          nodes;
	std::vector<procEmissivePanelInput_t> emissivePanels;
	std::vector<procDecalProjInput_t>     decalProjs;
	std::vector<procShareChunk_t>         shareChunks;
	std::vector<procSharePlace_t>         sharePlaces;
	std::vector<procShareAreaBounds_t>    shareAreaBounds;
	std::vector<uint8_t>                  dstrBytes;
};

struct procCookedModel_t
{
	idRenderModel* model = NULL;
	bool           isWorldArea = false;
	int32_t        areaNum = -1;
	idVec3         chunkOrigin = vec3_origin;
	idBounds       absBounds;

	procCookedModel_t()
	{
		absBounds.Clear();
	}
};

struct procCookedWorld_t
{
	uint32_t                              procSourceVersion = 5u;
	uint32_t                              mapFileGeometryCRC = 0u;
	uint32_t                              numPortalAreas = 0u;
	std::vector<procCookedModel_t>        models;
	std::vector<procPortalInput_t>        portals;
	std::vector<bprocDiskNode_t>          nodes;
	std::vector<procEmissivePanelInput_t> emissivePanels;
	std::vector<procDecalProjInput_t>     decalProjs;
	std::vector<procShareChunk_t>         shareChunks;
	std::vector<procSharePlace_t>         sharePlaces;
	std::vector<procShareAreaBounds_t>    shareAreaBounds;
	std::vector<uint8_t>                  dstrBytes;
	bool                                  ownsModels = true;

	procCookedWorld_t() = default;
	~procCookedWorld_t()
	{
		Clear();
	}

	procCookedWorld_t( const procCookedWorld_t& ) = delete;
	procCookedWorld_t& operator=( const procCookedWorld_t& ) = delete;

	void Clear();
};

/*
===============================================================================
	Canonical Float Parity, Hashing, Node Validation, Cooking, Serialization,
	and O(1) 'NODE' Seek APIs
===============================================================================
*/

// Matches output.cpp WriteFloat + File.cpp %1.10f + idToken::NumberValue() bit-for-bit.
float Proc_CanonicalizeWriteFloat( float v );

// Matches output.cpp %.9g + idToken::NumberValue() bit-for-bit.
float Proc_CanonicalizeG9Float( float v );

// Bit-identical to idRenderWorldLocal::GetMapCompileId() and AcousticStructureId().
uint64_t Proc_ComputeStructureCompileId( uint32_t numPortalAreas,
										 const bprocDiskPortal_t* portals,
										 uint32_t numPortals,
										 const bprocDiskNode_t* nodes,
										 uint32_t numNodes );

// Computes BPRC container contentHash64. When hasShrl is false and dstrBytes is empty, returns
// baseCompileId unchanged (byte-identical to pre-WP-SL5 BPRC v2); otherwise folds 'SHRL' / 'DSTR' deterministically.
uint64_t Proc_ComputeBprocContentHash64( uint64_t baseCompileId,
										 bool hasShrl,
										 const bprocShrlHead_t* shrlHead,
										 const char* const* chunkNames,
										 const bprocDiskSharePlace_t* places,
										 const bprocDiskShareAreaBounds_t* areaBounds,
										 const uint8_t* dstrBytes = nullptr,
										 size_t dstrSize = 0 );

// Validates and decodes a BPRC 'SHRL' section payload against STRT and effective portal area count.
bool Proc_ValidateAndReadShrlSection( const byte* shrlPtr,
									  uint64_t shrlSize,
									  const byte* strtPtr,
									  uint64_t strtSize,
									  uint32_t effectiveAreas,
									  bprocShrlHead_t& outHead,
									  std::vector<procShareChunk_t>& outChunks,
									  std::vector<procSharePlace_t>& outPlaces,
									  std::vector<procShareAreaBounds_t>& outAreaBounds,
									  idStr* outError = NULL );

// Deterministic FNV-64a over r_useSilRemap, r_areaTangents, sizeof(triIndex_t), sizeof(idDrawVert),
// and each material name (incl. NUL) + 8-bit cook-affecting material flags mask in 'MATS' order.
uint32_t Proc_MaterialCookFlagsMask( const idMaterial* mat );
uint64_t Proc_ComputeCookRecipeHash64( const char* const* materialNames,
									   uint32_t numMaterials,
									   bool useSilRemap,
									   bool areaTangents );

// Exact 15-entry WP-SL5/SJ4-A known-section allowlist (includes 'SHRL' and 'DSTR', excludes 'SHAD').
const char* const* Proc_GetKnownSectionFourCCs( int& outCount );

// Validates node planes finiteness, child index bounds (and area bounds when numPortalAreas >= 0),
// and acyclic tree depth <= 512 using an iterative O(N) DFS.
bool Proc_ValidateDiskNodes( const bprocDiskNode_t* nodes,
							 uint32_t numNodes,
							 int numPortalAreas = -1,
							 idStr* outError = NULL );

// Shared pure-CPU model/world cooker replicating RenderWorld_load.cpp:348-573 identically.
bool Proc_CookModel( const procRawModelInput_t& input,
					 procCookedModel_t& outModel,
					 idStr* outError = NULL );

bool Proc_CookWorld( const procCookInput_t& input,
					 procCookedWorld_t& outWorld,
					 idStr* outError = NULL );

// UBC1 'BPRC' v2 serialization & pre-commit validation APIs.
bool WriteUbcProcToWriter( idBinContainerWriter& writer,
						   const procCookedWorld_t& world,
						   int64_t sourceTimestamp,
						   uint64_t sourceLength,
						   uint64_t* outContentHash64 = NULL,
						   idStr* outError = NULL );

bool WriteUbcProcToMemory( idFile_Memory* targetMemFile,
						   const procCookedWorld_t& world,
						   bool fromSourceCache,
						   int64_t sourceTimestamp,
						   uint64_t sourceLength,
						   idStr* outError = NULL );

bool WriteUbcProcAtomic( const char* relPath,
						 const char* basePath,
						 const procCookedWorld_t& world,
						 bool fromSourceCache,
						 int64_t sourceTimestamp,
						 uint64_t sourceLength,
						 bool durableSync,
						 bool verifyBeforeCommit,
						 idStr* outError = NULL );

bool ValidateUbcProcMemoryBuffer( const void* data,
								  size_t size,
								  const procCookedWorld_t* expectedWorld = NULL,
								  idStr* outError = NULL );

// Deletes any stale loose generated/<map>.bproc from both fs_basepath and fs_savepath by exact OS path.
void Proc_RemoveStaleBprocBothPaths( const char* generatedRelPath );

// O(1) 'NODE' seek: reads ONLY 64 B header + directory + 'NODE' payload, verifies CRCs & tree invariants.
bool ReadUbcProcNodesOnly( idFile* file,
						   idList<bprocDiskNode_t>& outNodes,
						   idStr* outError = NULL );

// O(1) 'NODE' seek by proc relative path (probes maps/<map>.proc via OpenFileReadFromLayer,
// and if ASCII or absent, also checks fresh generated/maps/<map>.bproc via BC_EvaluateCacheFreshness).
bool ReadUbcProcNodesFromPath( const char* procRelPath,
							   ID_TIME_T minFileTime,
							   bool checkMinFileTime,
							   idList<bprocDiskNode_t>& outNodes,
							   bool& outWasUbc,
							   bool& outTooOld );

#endif /* !__PROC_COOKER_H__ */
