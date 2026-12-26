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

#ifndef __RENDERWORLD_LIGHTGRID_UBC_H__
#define __RENDERWORLD_LIGHTGRID_UBC_H__

/*
===============================================================================

	UBC1 'BLGR' v2 (Light Grid) and 'LSET' v3 (Light Sets) Wire Formats & Codecs
	- NEVER included in precompiled.h, File_Resource.h, RenderCommon.h, or
	  RenderWorld_local.h.
	- Zero idLib::Error crashes on malformed/corrupt binary inputs.

===============================================================================
*/

#include <cstdint>
#include <type_traits>

#include "../idlib/containers/BinaryContainerFormat.h"
#include "RenderWorld_lightsets.h"

class idCVar;
class idCmdArgs;
class idFile;
class idFile_Memory;
class idRenderWorldLocal;
class idStr;

extern idCVar r_lightGridWriteBinary;

/*
===============================================================================
	UBC1 'BLGR' v2 Wire Format Constants & Structs
===============================================================================
*/

inline constexpr char     BLGR_UBC_ASSET_TYPE[5]            = "BLGR";
inline constexpr uint16_t BLGR_UBC_FORMAT_VERSION           = 2u;
inline constexpr uint16_t BLGR_UBC_SECTION_VERSION          = 1u;

inline constexpr char     BLGR_SEC_HEAD[5]                  = "HEAD";
inline constexpr char     BLGR_SEC_AREA[5]                  = "AREA";
inline constexpr char     BLGR_SEC_GPTS[5]                  = "GPTS";
inline constexpr char     BLGR_SEC_LSET[5]                  = "LSET";

inline constexpr uint32_t BLGR_ASSET_FLAG_HAS_MAP_CRC       = ( 1u << 0 );
inline constexpr uint32_t BLGR_ASSET_FLAG_HAS_LIGHTSETS     = ( 1u << 1 );
inline constexpr uint32_t BLGR_ASSET_FLAG_HAS_LSET_MEMBERS  = ( 1u << 2 );
inline constexpr uint32_t BLGR_ASSET_FLAG_HAS_SH_DATA       = ( 1u << 3 );
inline constexpr uint32_t BLGR_ASSET_FLAG_EMISSIVE_PROXIES  = ( 1u << 4 );
inline constexpr uint32_t BLGR_KNOWN_ASSET_FLAGS            = 0x0000001Fu;

inline constexpr uint32_t BLGR_LSET_FLAG_WITH_MEMBERS       = ( 1u << 0 );

struct blgrHead_t
{
	uint32_t sourceVersion;      // 3, 4, 5, 6, or 7
	uint32_t numPortalAreas;
	uint32_t numGridAreas;
	uint32_t totalGridPoints;
	uint32_t numLightSets;
	uint32_t lightSetsTableCRC;
	uint32_t flags;              // BLGR_ASSET_FLAG_*
	uint32_t reserved;           // must be 0
};
static_assert( sizeof( blgrHead_t ) == 32 );
static_assert( std::is_trivially_copyable_v< blgrHead_t > );

struct blgrDiskArea_t
{
	int32_t  areaIndex;
	uint32_t firstPoint;
	uint32_t numPoints;
	int32_t  probeSize;
	int32_t  borderSize;
	float    gridOrigin[3];
	float    gridSize[3];
	int32_t  gridBounds[3];
};
static_assert( sizeof( blgrDiskArea_t ) == 56 );
static_assert( std::is_trivially_copyable_v< blgrDiskArea_t > );

struct blgrDiskPoint_t
{
	float    origin[3];
	uint8_t  valid;
	uint8_t  pad[3];             // must be 0
};
static_assert( sizeof( blgrDiskPoint_t ) == 16 );
static_assert( std::is_trivially_copyable_v< blgrDiskPoint_t > );

struct blgrLsetHead_t
{
	uint32_t numSets;
	uint32_t totalSetAreas;
	uint32_t totalMembers;
	uint32_t flags;              // bit 0 = withMembers
};
static_assert( sizeof( blgrLsetHead_t ) == 16 );
static_assert( std::is_trivially_copyable_v< blgrLsetHead_t > );

struct blgrDiskLightSet_t
{
	int32_t  key;
	int32_t  numLights;
	int32_t  numProbes;
	float    ref[3];
	uint32_t firstArea;
	uint32_t numAreas;
	uint32_t firstMember;
	uint32_t numMembers;
};
static_assert( sizeof( blgrDiskLightSet_t ) == 40 );
static_assert( std::is_trivially_copyable_v< blgrDiskLightSet_t > );

struct blgrDiskLightMember_t
{
	int32_t  id;
	float    origin[3];
};
static_assert( sizeof( blgrDiskLightMember_t ) == 16 );
static_assert( std::is_trivially_copyable_v< blgrDiskLightMember_t > );

/*
===============================================================================
	UBC1 'LSET' v3 Wire Format Constants & Structs
===============================================================================
*/

inline constexpr char     LSET_UBC_ASSET_TYPE[5]            = "LSET";
inline constexpr uint16_t LSET_UBC_FORMAT_VERSION           = 3u;
inline constexpr uint16_t LSET_UBC_SECTION_VERSION          = 1u;

inline constexpr char     LSET_SEC_HEAD[5]                  = "HEAD";
inline constexpr char     LSET_SEC_ADIX[5]                  = "ADIX";
inline constexpr char     LSET_SEC_TERM[5]                  = "TERM";

struct lsetHead_t
{
	uint32_t numAreas;
	uint32_t numSets;
	uint32_t tableCRC;
	uint32_t totalTerms;
	uint32_t numActiveAreas;
	uint32_t reserved[3];        // must be 0
};
static_assert( sizeof( lsetHead_t ) == 32 );
static_assert( std::is_trivially_copyable_v< lsetHead_t > );

struct lsetDiskAreaIndex_t
{
	uint32_t firstTerm;
	uint32_t numTerms;
	uint32_t numGridPoints;
	uint32_t reserved;           // must be 0
};
static_assert( sizeof( lsetDiskAreaIndex_t ) == 16 );
static_assert( std::is_trivially_copyable_v< lsetDiskAreaIndex_t > );

struct lsetDiskTerm_t
{
	int32_t  probe;
	int32_t  set;
	uint16_t sh[LIGHTSETS_TERMS * 3];
	uint16_t pad0;               // must be 0
};
static_assert( sizeof( lsetDiskTerm_t ) == 64 );
static_assert( std::is_trivially_copyable_v< lsetDiskTerm_t > );

/*
===============================================================================
	Deterministic Content Hash Helpers
===============================================================================
*/

uint64_t Blgr_ComputeContentHash64( uint32_t numPortalAreas,
									uint32_t numGridAreas,
									uint32_t totalGridPoints,
									uint32_t numLightSets,
									uint32_t lightSetsTableCRC ) noexcept;

uint64_t Lset_ComputeContentHash64( uint32_t numAreas,
									uint32_t numSets,
									uint32_t totalTerms,
									uint32_t tableCRC ) noexcept;

/*
===============================================================================
	UBC1 'BLGR' v2 & 'LSET' v3 Readers / Writers
===============================================================================
*/

bool WriteUbcLightGridToMemory( const idRenderWorldLocal* world,
								idFile_Memory* targetMemFile,
								uint32_t sourceVersion,
								bool hasMapCRC,
								uint32_t mapCRC,
								bool emissiveProxiesBaked,
								bool fromSourceCache,
								int64_t sourceTimestamp,
								uint64_t sourceLength,
								idStr* outError = NULL );

bool WriteUbcLightGridAtomic( const char* relPath,
							  const char* basePath,
							  const idRenderWorldLocal* world,
							  uint32_t sourceVersion,
							  bool hasMapCRC,
							  uint32_t mapCRC,
							  bool emissiveProxiesBaked,
							  bool fromSourceCache,
							  int64_t sourceTimestamp,
							  uint64_t sourceLength,
							  bool durableSync,
							  idStr* outError = NULL );

bool LoadUbcLightGridFromFile( idRenderWorldLocal* world,
							   idFile* file,
							   const char* debugPath );

bool WriteUbcLightSetsToMemory( const idRenderWorldLocal* world,
								idFile_Memory* targetMemFile,
								idStr* outError = NULL );

bool WriteUbcLightSetsAtomic( const char* relPath,
							  const char* basePath,
							  const idRenderWorldLocal* world,
							  bool durableSync,
							  idStr* outError = NULL );

bool LoadUbcLightSetsFromFile( idRenderWorldLocal* world,
							   idFile* file,
							   const char* debugPath,
							   int* outTotalTerms = NULL );

/*
===============================================================================
	Console Verification & Lossless Transcode/Pack Commands
===============================================================================
*/

void R_LightGridVerify_f( const idCmdArgs& args );
void R_LightGridTranscode_f( const idCmdArgs& args );
void R_LightSetsPack_f( const idCmdArgs& args );
void R_LightSetsVerify_f( const idCmdArgs& args );

#endif /* !__RENDERWORLD_LIGHTGRID_UBC_H__ */
