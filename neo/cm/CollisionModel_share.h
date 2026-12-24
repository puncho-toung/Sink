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

#ifndef __COLLISIONMODEL_SHARE_H__
#define __COLLISIONMODEL_SHARE_H__

/*
===============================================================================

	WP-SL4 — Brush Sharelocks Collision Predictive Codec ('CMSH')
	- Self-contained Form (b) predictive codec embedded as UBC_SEC_FLAG_REQUIRED
	  section 'CMSH' in UBC1 'CMBF' v2 collision containers.
	- Zero .map dependency at load (chunk brush side geometry stored in 'CMSH').
	- Deterministic 64-bit canonical model digest verified at compile time
	  (cm_shareVerify 1) AND unconditionally at load time (B-30 / Gate SL4-F).
	- Preserves single-slab BC-MEM-1 ownership and OQ-B4 ascending polygon IDs.

===============================================================================
*/

#include <cstddef>
#include <cstdint>
#include <functional>
#include <type_traits>
#include <vector>

#include "CollisionModel_local.h"

struct cmUbcModelDesc_t;
class idMapFile;

extern idCVar cm_shareWrite;
extern idCVar cm_shareVerify;

static constexpr char     CMSH_MAGIC[4]               = { 'C', 'M', 'S', 'H' };
static constexpr uint32_t CMSH_VERSION                = 1u;

static constexpr uint32_t CMSH_FLAG_TEXT_CANON_FLOATS = ( 1u << 0 );
static constexpr uint32_t CMSH_FLAG_LOCAL_WINDINGS    = ( 1u << 1 );
static constexpr uint32_t CMSH_FLAG_DOUBLE_WINDINGS   = ( 1u << 2 );
static constexpr uint32_t CMSH_FLAG_MAP_POINTS_DOUBLE = ( 1u << 3 );
static constexpr uint32_t CMSH_KNOWN_FLAGS            = 0x0000000Fu;

static constexpr uint32_t CMSH_SIDE_VALVE220          = ( 1u << 0 );
static constexpr uint32_t CMSH_SIDE_SOLID             = ( 1u << 1 );
static constexpr uint32_t CMSH_KNOWN_SIDE_FLAGS       = 0x00000003u;

static constexpr uint8_t  CMSH_BRUSH_PREDICTED        = ( 1u << 0 );
static constexpr uint8_t  CMSH_BRUSH_HAS_PRIM_NUM     = ( 1u << 1 );
static constexpr uint8_t  CMSH_BRUSH_HAS_MATERIAL     = ( 1u << 2 );
static constexpr uint8_t  CMSH_KNOWN_BRUSH_FLAGS      = 0x07u;

static constexpr uint8_t  CMSH_EDGE_USERS_MASK        = 0x03u; // 0, 1, 2; 3 => explicit uint16 follows
static constexpr uint8_t  CMSH_EDGE_INTERNAL_BIT      = ( 1u << 2 );
static constexpr uint8_t  CMSH_EDGE_INTERNAL_EXT      = ( 1u << 3 ); // explicit uint16 internal follows
static constexpr uint8_t  CMSH_EDGE_VERTS_PREDICTED   = ( 1u << 4 );
static constexpr uint8_t  CMSH_EDGE_PRED_REVERSED     = ( 1u << 5 );
static constexpr uint8_t  CMSH_KNOWN_EDGE_FLAGS       = 0x3Fu;

static constexpr uint8_t  CMSH_POLY_BOUNDS_FROM_EDGES = ( 1u << 0 );
static constexpr uint8_t  CMSH_POLY_CONTENTS_OVERRIDE = ( 1u << 1 );
static constexpr uint8_t  CMSH_KNOWN_POLY_FLAGS       = 0x03u;

/*
===============================================================================
	Fixed 80-byte little-endian 'CMSH' section header (zero padding holes)
===============================================================================
*/
struct cmshHeader_t
{
	char		magic[4];					//   0..3   "CMSH"
	uint32_t	version;					//   4..7   CMSH_VERSION (1)
	uint32_t	flags;						//   8..11  CMSH_FLAG_*
	uint32_t	mapCRC;						//  12..15
	uint64_t	fullModelDigest64;			//  16..23  CM_ComputeModelDigest64(M_U)
	uint32_t	totalVertices;				//  24..27
	uint32_t	totalEdges;					//  28..31
	uint32_t	totalPolygons;				//  32..35
	uint32_t	totalBrushes;				//  36..39
	uint32_t	numBaseVertices;			//  40..43
	uint32_t	numBaseEdges;				//  44..47
	uint32_t	numBasePolygons;			//  48..51
	uint32_t	numBaseBrushes;				//  52..55
	uint32_t	numChunks;					//  56..59
	uint32_t	numRecords;					//  60..63
	uint32_t	expectedNumSharpEdges;		//  64..67
	uint32_t	expectedNumInternalEdges;	//  68..71
	uint32_t	numEdgeNormalOverrides;		//  72..75
	uint32_t	reserved;					//  76..79  must be 0
};
static_assert( sizeof( cmshHeader_t ) == 80, "cmshHeader_t must be 80 bytes" );
static_assert( std::is_trivially_copyable_v< cmshHeader_t >, "cmshHeader_t must be trivially copyable" );

/*
===============================================================================
	Share Chunk / Record Definitions (used for encoding and self-tests)
===============================================================================
*/
struct cmShareChunkSide_t
{
	double		pts[3][3] = {};
	idStr		materialName;
	int32_t		materialIdx = -1;
	uint32_t	sideFlags = 0u;
};

struct cmShareChunkBrush_t
{
	int32_t							contents = 0;
	std::vector<cmShareChunkSide_t>	sides;
};

struct cmShareChunkDef_t
{
	std::vector<cmShareChunkBrush_t> brushes;
};

struct cmShareRecordDef_t
{
	uint32_t	chunkIndex = 0u;
	double		origin[3] = { 0.0, 0.0, 0.0 };
	double		rotation[9] = { 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0 };
};

struct cmShareEncodeInput_t
{
	std::vector<cmShareChunkDef_t>	chunks;
	std::vector<cmShareRecordDef_t>	records;
	bool							textCanonFloats = false;
	bool							localWindings = true;
	bool							doubleWindings = true;
	bool							mapPointsDouble = true;
};

struct cmShareStats_t
{
	bool		valid = false;
	bool		wasEncode = false;
	uint32_t	numChunks = 0u;
	uint32_t	numRecords = 0u;
	uint32_t	totalVertices = 0u;
	uint32_t	baseVertices = 0u;
	uint32_t	totalEdges = 0u;
	uint32_t	baseEdges = 0u;
	uint32_t	totalPolygons = 0u;
	uint32_t	basePolygons = 0u;
	uint32_t	totalBrushes = 0u;
	uint32_t	baseBrushes = 0u;
	uint32_t	brushPredHits = 0u;
	uint32_t	brushLiterals = 0u;
	uint32_t	vertPredHits = 0u;
	uint32_t	edgePredHits = 0u;
	uint32_t	edgeLiterals = 0u;
	uint32_t	polyPredHits = 0u;
	uint32_t	polyBoundsHits = 0u;
	uint32_t	edgeNormalOverrides = 0u;
	uint64_t	cmshSectionBytes = 0ULL;
	uint64_t	digest64 = 0ULL;
};

struct cmShareEncodedModel_t
{
	std::vector<uint32_t>	baseVertIndices;
	std::vector<uint32_t>	baseEdgeIndices;
	std::vector<uint32_t>	basePolyIndices;
	std::vector<uint32_t>	baseBrushIndices;
	std::vector<byte>		cmshPayload;
	cmShareStats_t			stats;
};

/*
===============================================================================
	Validated Pass-1 Decode Plan (consumed by Pass-2 single-slab stamping)
===============================================================================
*/
struct cmShareParsedBrushRec_t
{
	uint8_t				flags = 0u;
	uint32_t			chunkBrushIdx = 0u;
	uint32_t			finalBrushSlot = 0u;
	int32_t				primitiveNum = 0;
	int32_t				materialIdx = -1;
	int32_t				contents = 0;
	float				bounds[6] = {};
	uint32_t			numPlanes = 0u;
	std::vector<float>	planes;
};

struct cmShareParsedVertRec_t
{
	uint32_t			predPointId = 0u;
	uint32_t			finalVertSlot = 0u;
};

struct cmShareParsedEdgeRec_t
{
	uint8_t				flags = 0u;
	uint16_t			numUsers = 0u;
	uint16_t			internal = 0u;
	uint32_t			finalEdgeSlot = 0u;
	uint32_t			predEdgeId = 0u;
	int32_t				v0 = 0;
	int32_t				v1 = 0;
};

struct cmShareParsedPolyRec_t
{
	uint8_t				flags = 0u;
	uint32_t			predSideId = 0u;
	uint32_t			finalPolySlot = 0u;
	int32_t				contents = 0;
	uint16_t			numEdges = 0u;
	int32_t				edges[ CM_MAX_POLYGON_EDGES ] = {};
	float				bounds[6] = {};
};

struct cmShareParsedRecord_t
{
	uint32_t								chunkIndex = 0u;
	double									origin[3] = {};
	double									rotation[9] = {};
	std::vector<cmShareParsedBrushRec_t>	brushes;
	std::vector<cmShareParsedVertRec_t>		verts;
	std::vector<cmShareParsedEdgeRec_t>		edges;
	std::vector<cmShareParsedPolyRec_t>		polys;
};

struct cmShareNormalOverride_t
{
	uint32_t	edgeIdx = 0u;
	float		normal[3] = {};
};

struct cmShareDecodedPlan_t
{
	cmshHeader_t							header;
	std::vector<cmShareChunkDef_t>			chunks;
	std::vector<uint32_t>					baseVertSlots;
	std::vector<uint32_t>					baseEdgeSlots;
	std::vector<uint32_t>					basePolySlots;
	std::vector<uint32_t>					baseBrushSlots;
	std::vector<cmShareParsedRecord_t>		records;
	std::vector<cmShareNormalOverride_t>	normalOverrides;
	std::vector<uint16_t>					polyEdgeCounts;
	std::vector<uint32_t>					brushPlaneCounts;
	size_t									totalPolyBytes = 0u;
	size_t									totalBrushBytes = 0u;

	cmShareDecodedPlan_t()
	{
		memset( &header, 0, sizeof( header ) );
	}
};

/*
===============================================================================
	Canonical Digest, Map Extraction, Encode, Parse/Validate, Stamp/Verify APIs
===============================================================================
*/

uint64_t CM_ComputeModelDigest64( const cm_model_t* model );

bool CM_BuildShareEncodeInputFromMap( const idMapFile* mapFile,
									  bool textCanonFloats,
									  cmShareEncodeInput_t& outInput,
									  idStr* outError = NULL );

bool CM_ShareEncodeModel0( const cm_model_t* model,
						   const std::vector<const cm_polygon_t*>& modelPolys,
						   const std::vector<const cm_brush_t*>& modelBrushes,
						   uint32_t mapCRC,
						   const cmShareEncodeInput_t& input,
						   const std::function<bool( const idMaterial*, int32_t& )>& addMaterialFn,
						   cmShareEncodedModel_t& outEncoded,
						   idStr* outError = NULL );

bool CM_ShareParseAndValidate( const byte* cmshPtr,
							   uint64_t cmshSize,
							   const cmUbcModelDesc_t& desc0,
							   const byte* polySecPtr,
							   const byte* brshSecPtr,
							   uint32_t numMaterials,
							   uint32_t expectedMapCRC,
							   cmShareDecodedPlan_t& outPlan,
							   idStr* outError = NULL );

bool CM_ShareStampAndVerifyModel0( const cmShareDecodedPlan_t& plan,
								   cm_model_t* model,
								   cm_brush_t** brushTable,
								   const idMaterial* const* matTable,
								   const cmUbcModelDesc_t& desc0,
								   const byte* vertSecPtr,
								   const byte* edgeSecPtr,
								   const byte* polySecPtr,
								   const byte* pedgSecPtr,
								   const byte* brshSecPtr,
								   const byte* bplnSecPtr,
								   uint64_t cmshSize,
								   idStr* outError = NULL );

void					CM_ShareRecordStats( const cmShareStats_t& stats );
const cmShareStats_t&	CM_ShareGetLastStats();

#endif /* !__COLLISIONMODEL_SHARE_H__ */
