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

#ifndef __COLLISIONMODEL_UBC_H__
#define __COLLISIONMODEL_UBC_H__

/*
===============================================================================

	Unified Binary Container (UBC1) Collision Model Format (WP-BC1 / WP-CQ6)
	- Asset types: 'CMBF' v2 (multi-model map .bcm) and 'CMBM' v2 (single-model .bcmodel)
	- Single-slab loader allocates all N models into one 64-byte-aligned TAG_COLLISION slab.
	- NOT included in precompiled.h.

===============================================================================
*/

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "CollisionModel_local.h"

static constexpr uint16_t CM_UBC_FORMAT_VERSION           = 2u;
static constexpr uint32_t CM_UBC_MODEL_FLAG_CONVEX        = 1u << 0;
static constexpr uint32_t CM_UBC_MODEL_FLAG_SHARE_STAMPED = 1u << 1;
static constexpr uint32_t CM_UBC_KNOWN_MODEL_FLAGS        = CM_UBC_MODEL_FLAG_CONVEX | CM_UBC_MODEL_FLAG_SHARE_STAMPED;

static constexpr char     CM_UBC_ASSET_MAP[5]             = "CMBF";
static constexpr char     CM_UBC_ASSET_MODEL[5]           = "CMBM";
static constexpr char     CM_UBC_SEC_CMSH[5]              = "CMSH";
static constexpr uint32_t CM_UBC_LEGACY_BCM_MAGIC         = 0x424F0064u;

struct cmShareEncodeInput_t;

extern idCVar cm_writeBinary;
extern idCVar cm_binaryVerify;

/*
===============================================================================
	Shared single-slab reference-counted header (located at offset 0 of the
	64-byte-aligned Mem_AllocAligned slab owning 1..N cm_model_t instances).
===============================================================================
*/
struct cm_fileSlab_t
{
	std::atomic<uint32_t>	refCount;
	size_t					slabBytes;
};

/*
===============================================================================
	Little-endian wire structs (zero padding holes, trivially copyable).
	12-section unified container layout:
	  MODL, STRT, MATS, VERT, EDGE, POLY, PEDG, BRSH, BPLN, NODE, PREF, BREF
	  (plus PIDS reserved in known-section allowlist; optional MBVH accepted).
===============================================================================
*/

struct cmUbcModelDesc_t
{
	float		bounds[6];			//   0..23  mins[0..2], maxs[0..2]
	int32_t		contents;			//  24..27
	uint32_t	flags;				//  28..31  bit 0 = CM_UBC_MODEL_FLAG_CONVEX
	uint32_t	nameOffset;			//  32..35  byte offset in STRT
	uint32_t	nameLength;			//  36..39  UTF-8 byte length (NUL follows at nameOffset + nameLength)
	uint32_t	firstVertex;		//  40..43
	uint32_t	numVertices;		//  44..47
	uint32_t	firstEdge;			//  48..51
	uint32_t	numEdges;			//  52..55
	uint32_t	firstPolygon;		//  56..59
	uint32_t	numPolygons;		//  60..63
	uint32_t	firstPolyEdge;		//  64..67
	uint32_t	numPolyEdges;		//  68..71
	uint32_t	firstBrush;			//  72..75
	uint32_t	numBrushes;			//  76..79
	uint32_t	firstBrushPlane;	//  80..83
	uint32_t	numBrushPlanes;		//  84..87
	uint32_t	firstNode;			//  88..91
	uint32_t	numNodes;			//  92..95
	uint32_t	firstPolyRef;		//  96..99
	uint32_t	numPolyRefs;		// 100..103
	uint32_t	firstBrushRef;		// 104..107
	uint32_t	numBrushRefs;		// 108..111
	uint32_t	numInternalEdges;	// 112..115
	uint32_t	numSharpEdges;		// 116..119
	uint32_t	numRemovedPolys;	// 120..123
	uint32_t	numMergedPolys;		// 124..127
	uint32_t	reserved[4];		// 128..143 must be 0
};
static_assert( sizeof( cmUbcModelDesc_t ) == 144, "cmUbcModelDesc_t must be 144 bytes" );
static_assert( std::is_trivially_copyable_v< cmUbcModelDesc_t >, "cmUbcModelDesc_t must be trivially copyable" );

struct cmUbcStringRef_t
{
	uint32_t	nameOffset;			// 0..3
	uint32_t	nameLength;			// 4..7
};
static_assert( sizeof( cmUbcStringRef_t ) == 8, "cmUbcStringRef_t must be 8 bytes" );
static_assert( std::is_trivially_copyable_v< cmUbcStringRef_t >, "cmUbcStringRef_t must be trivially copyable" );

struct cmUbcVertex_t
{
	float		p[3];				// 0..11
};
static_assert( sizeof( cmUbcVertex_t ) == 12, "cmUbcVertex_t must be 12 bytes" );
static_assert( std::is_trivially_copyable_v< cmUbcVertex_t >, "cmUbcVertex_t must be trivially copyable" );

struct cmUbcEdge_t
{
	int32_t		vertexNum[2];		//  0..7
	float		normal[3];			//  8..19
	uint16_t	internal;			// 20..21
	uint16_t	numUsers;			// 22..23
};
static_assert( sizeof( cmUbcEdge_t ) == 24, "cmUbcEdge_t must be 24 bytes" );
static_assert( std::is_trivially_copyable_v< cmUbcEdge_t >, "cmUbcEdge_t must be trivially copyable" );

struct cmUbcPolygon_t
{
	int32_t		materialIndex;		//  0..3  -1 = NULL material, else [0, numMaterials)
	int32_t		contents;			//  4..7
	uint16_t	numEdges;			//  8..9
	uint16_t	pad;				// 10..11 must be 0
	float		bounds[6];			// 12..35 mins[0..2], maxs[0..2]
	float		plane[4];			// 36..51 idPlane (a, b, c, d)
};
static_assert( sizeof( cmUbcPolygon_t ) == 52, "cmUbcPolygon_t must be 52 bytes" );
static_assert( std::is_trivially_copyable_v< cmUbcPolygon_t >, "cmUbcPolygon_t must be trivially copyable" );

struct cmUbcBrush_t
{
	int32_t		materialIndex;		//  0..3  -1 = NULL material, else [0, numMaterials)
	int32_t		contents;			//  4..7
	int32_t		primitiveNum;		//  8..11
	uint32_t	numPlanes;			// 12..15
	float		bounds[6];			// 16..39 mins[0..2], maxs[0..2]
};
static_assert( sizeof( cmUbcBrush_t ) == 40, "cmUbcBrush_t must be 40 bytes" );
static_assert( std::is_trivially_copyable_v< cmUbcBrush_t >, "cmUbcBrush_t must be trivially copyable" );

struct cmUbcNode_t
{
	int32_t		planeType;			//  0..3  -1 = leaf, 0/1/2 = axial split
	float		planeDist;			//  4..7
	uint32_t	firstPolyRef;		//  8..11 model-relative offset into PREF
	uint32_t	numPolyRefs;		// 12..15
	uint32_t	firstBrushRef;		// 16..19 model-relative offset into BREF
	uint32_t	numBrushRefs;		// 20..23
};
static_assert( sizeof( cmUbcNode_t ) == 24, "cmUbcNode_t must be 24 bytes" );
static_assert( std::is_trivially_copyable_v< cmUbcNode_t >, "cmUbcNode_t must be trivially copyable" );

/*
===============================================================================
	UBC1 Collision Container APIs
===============================================================================
*/

bool WriteUbcCollisionModelsToWriter( idBinContainerWriter& writer,
									  const char assetType[4],
									  cm_model_t* const* modelArray,
									  int modelCount,
									  uint32_t mapFileCRC,
									  int64_t sourceTimestamp,
									  uint64_t sourceLength,
									  uint64_t* outContentHash64 = NULL,
									  idStr* outError = NULL,
									  const cmShareEncodeInput_t* shareInput = NULL );

bool WriteUbcCollisionFile( const char* relPath,
							const char* basePath,
							const char assetType[4],
							cm_model_t* const* modelArray,
							int modelCount,
							uint32_t mapFileCRC,
							bool fromSourceCache,
							int64_t sourceTimestamp,
							uint64_t sourceLength,
							bool durableSync,
							idStr* outError = NULL,
							const cmShareEncodeInput_t* shareInput = NULL );

bool WriteUbcCollisionToMemory( idFile_Memory* targetMemFile,
								const char assetType[4],
								cm_model_t* const* modelArray,
								int modelCount,
								uint32_t mapFileCRC,
								bool fromSourceCache,
								int64_t sourceTimestamp,
								uint64_t sourceLength,
								idStr* outError = NULL,
								const cmShareEncodeInput_t* shareInput = NULL );

bool LoadUbcCollisionFromReader( const idBinContainerReader& reader,
								 const char expectedAssetType[4],
								 unsigned int expectedMapCRC,
								 cm_model_t** outModels,
								 int maxOutModels,
								 int& outNumModels,
								 idStr* outError = NULL );

bool LoadUbcCollisionFromFile( idFile* file,
							   const char expectedAssetType[4],
							   unsigned int expectedMapCRC,
							   cm_model_t** outModels,
							   int maxOutModels,
							   int& outNumModels,
							   ubcHeader_t* outHeader = NULL,
							   idStr* outError = NULL );

bool CompareCollisionModels( const cm_model_t* a,
							 const cm_model_t* b,
							 float floatEps,
							 float* outMaxFloatDelta = NULL,
							 idStr* outDiff = NULL,
							 bool allowLiveMaterialContentsRefresh = false );

#endif /* !__COLLISIONMODEL_UBC_H__ */
