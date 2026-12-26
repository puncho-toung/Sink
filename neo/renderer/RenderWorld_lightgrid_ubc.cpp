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

#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include "RenderWorld_lightgrid_local.h"
#include "RenderWorld_lightgrid_ubc.h"
#include "../framework/BinaryContainer.h"
#include "../framework/Prefetch.h"
#include "../idlib/hashing/CRC32.h"

#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <vector>

idCVar r_lightGridWriteBinary( "r_lightGridWriteBinary", "1", CVAR_RENDERER | CVAR_BOOL, "write maps/<map>.lightgrid in UBC1 BLGR v2 format (0 = legacy ASCII LGRID)" );

extern idCVar r_bakeStaleGuard;

namespace
{

constexpr uint64_t kFnv64Offset = 14695981039346656037ULL;
constexpr uint64_t kFnv64Prime  = 1099511628211ULL;

uint64_t Fnv64aBytes( uint64_t h, const void* ptr, size_t len ) noexcept
{
	const uint8_t* p = static_cast<const uint8_t*>( ptr );
	for( size_t i = 0; i < len; ++i )
	{
		h ^= static_cast<uint64_t>( p[ i ] );
		h *= kFnv64Prime;
	}
	return h;
}

bool AllFiniteF32( const float* v, int count ) noexcept
{
	for( int i = 0; i < count; ++i )
	{
		if( !std::isfinite( v[ i ] ) )
		{
			return false;
		}
	}
	return true;
}

bool Vec3BitEqual( const idVec3& a, const idVec3& b ) noexcept
{
	const float fa[3] = { a.x, a.y, a.z };
	const float fb[3] = { b.x, b.y, b.z };
	return std::memcmp( fa, fb, sizeof( fa ) ) == 0;
}

bool IsExplicitOSPath( const char* path ) noexcept
{
	if( path == NULL || path[ 0 ] == '\0' )
	{
		return false;
	}
	if( path[ 0 ] == '/' || path[ 0 ] == '\\' )
	{
		return true;
	}
	if( ( ( path[ 0 ] >= 'A' && path[ 0 ] <= 'Z' ) || ( path[ 0 ] >= 'a' && path[ 0 ] <= 'z' ) ) &&
		path[ 1 ] == ':' && ( path[ 2 ] == '\\' || path[ 2 ] == '/' ) )
	{
		return true;
	}
	return false;
}

uint32_t ComputeMetaTableCRC( const idList<lightSetMetaDesc_t>& sets ) noexcept
{
	if( sets.Num() <= 0 )
	{
		return 0u;
	}
	unsigned int crc = 0;
	CRC32_InitChecksum( crc );
	const int num = sets.Num();
	CRC32_UpdateChecksum( crc, &num, sizeof( num ) );
	for( int s = 0; s < sets.Num(); ++s )
	{
		CRC32_UpdateChecksum( crc, &sets[ s ].key, sizeof( sets[ s ].key ) );
		CRC32_UpdateChecksum( crc, &sets[ s ].numLights, sizeof( sets[ s ].numLights ) );
	}
	CRC32_FinishChecksum( crc );
	return static_cast<uint32_t>( crc );
}

void ClearWorldLightGrids( idRenderWorldLocal* world )
{
	if( world == NULL )
	{
		return;
	}
	R_LightSetsFree( world );
	world->lightGridEmissiveProxiesBaked = false;
	world->loadedLightGridHasMapCRC = false;
	world->loadedLightGridMapCRC = 0;
	world->loadedLightGridSourceVersion = 0;
	for( int a = 0; a < world->numPortalAreas; ++a )
	{
		world->portalAreas[ a ].lightGrid.lightGridPoints.Clear();
		world->portalAreas[ a ].lightGrid.lightGridBounds[ 0 ] = 0;
		world->portalAreas[ a ].lightGrid.lightGridBounds[ 1 ] = 0;
		world->portalAreas[ a ].lightGrid.lightGridBounds[ 2 ] = 0;
		world->portalAreas[ a ].lightGrid.area = -1;
	}
}

void ClearWorldLightSetTerms( idRenderWorldLocal* world )
{
	if( world == NULL || world->lightSets == NULL )
	{
		return;
	}
	idList<idList<lightSetTerm_t, TAG_RENDER>, TAG_RENDER> emptyTerms;
	emptyTerms.SetNum( world->NumAreas() );
	R_LightSetsInstallAreaTerms( world, emptyTerms );
}

void DeleteStaleLooseBlgrCaches( const char* primaryLightGridRelPath )
{
	if( fileSystem == NULL || primaryLightGridRelPath == NULL || primaryLightGridRelPath[ 0 ] == '\0' )
	{
		return;
	}
	idStrStatic< MAX_OSPATH > genRel = primaryLightGridRelPath;
	genRel.BackSlashesToSlashes();
	genRel.Insert( "generated/", 0 );
	genRel.SetFileExtension( LGRID_BINARYFILE_EXT );

	const char* rawBase = fileSystem->RelativePathToOSPath( genRel.c_str(), "fs_basepath" );
	idStr baseOs = ( rawBase != NULL ) ? rawBase : "";
	if( !baseOs.IsEmpty() )
	{
		FS_RemoveExplicitOSFile( baseOs.c_str() );
	}
	const char* rawSave = fileSystem->RelativePathToOSPath( genRel.c_str(), "fs_savepath" );
	idStr saveOs = ( rawSave != NULL ) ? rawSave : "";
	if( !saveOs.IsEmpty() && idStr::Icmp( baseOs.c_str(), saveOs.c_str() ) != 0 )
	{
		FS_RemoveExplicitOSFile( saveOs.c_str() );
	}
}

bool WriteMemoryBufferAtomically( const char* path, bool isExplicitOS, const char* basePath,
								  const idFile_Memory& mem, bool durableSync, idStr* outError )
{
	idAtomicFileStage stage;
	const bool begun = isExplicitOS
		? stage.BeginExplicitOS( path, NULL, durableSync )
		: stage.BeginRelative( path, basePath, durableSync );
	if( !begun )
	{
		if( outError != NULL )
		{
			outError->Format( "failed to stage atomic write for '%s'", path );
		}
		return false;
	}

	idFile* fp = stage.GetFile();
	const int64 totalBytes = mem.Length64();
	const byte* srcData = reinterpret_cast<const byte*>( mem.GetDataPtr() );
	int64 written = 0;
	while( written < totalBytes )
	{
		const int64 rem = totalBytes - written;
		const int chunk = ( rem > ( int64 )0x40000000 ) ? ( int )0x40000000 : ( int )rem;
		const int got = fp->Write( srcData + written, chunk );
		if( got != chunk )
		{
			stage.Abort();
			if( outError != NULL )
			{
				outError->Format( "short write while staging '%s'", path );
			}
			return false;
		}
		written += got;
	}

	if( !stage.Commit() )
	{
		if( outError != NULL )
		{
			outError->Format( "atomic commit failed for '%s'", path );
		}
		return false;
	}
	return true;
}

class idSort_LocalLightSetTerm : public idSort_Quick< lightSetTerm_t, idSort_LocalLightSetTerm >
{
public:
	int Compare( const lightSetTerm_t& a, const lightSetTerm_t& b ) const
	{
		if( a.probe != b.probe )
		{
			return a.probe - b.probe;
		}
		return a.set - b.set;
	}
};

// RAII temporary idRenderWorldLocal with portal areas allocated via R_ClearedStaticAlloc
// + placement-new LightGrid + SetupAreaRefs so ~idRenderWorldLocal() / FreeWorld() cleans up cleanly.
struct scopedTempLightGridWorld_t
{
	idRenderWorldLocal world;

	bool InitAreas( int numAreas )
	{
		world.FreeWorld();
		if( numAreas <= 0 )
		{
			return false;
		}
		world.numPortalAreas = numAreas;
		world.portalAreas = ( portalArea_t* )R_ClearedStaticAlloc( ( size_t )numAreas * sizeof( portalArea_t ) );
		world.areaScreenRect = ( idScreenRect* )R_ClearedStaticAlloc( ( size_t )numAreas * sizeof( idScreenRect ) );
		if( world.portalAreas == NULL || world.areaScreenRect == NULL )
		{
			world.FreeWorld();
			return false;
		}
		for( int a = 0; a < numAreas; ++a )
		{
			new ( &world.portalAreas[ a ].lightGrid ) LightGrid();
		}
		world.SetupAreaRefs();
		return true;
	}

	bool CloneLayoutFrom( const idRenderWorldLocal* src, bool cloneLightGrids, bool cloneLightSetMeta )
	{
		if( src == NULL || src->numPortalAreas <= 0 )
		{
			return false;
		}
		if( !InitAreas( src->numPortalAreas ) )
		{
			return false;
		}
		world.mapName = src->mapName;
		for( int a = 0; a < src->numPortalAreas; ++a )
		{
			world.portalAreas[ a ].globalBounds = src->portalAreas[ a ].globalBounds;
			if( cloneLightGrids )
			{
				const LightGrid& sg = src->portalAreas[ a ].lightGrid;
				LightGrid& dg = world.portalAreas[ a ].lightGrid;
				dg.area = sg.area;
				dg.imageSingleProbeSize = sg.imageSingleProbeSize;
				dg.imageBorderSize = sg.imageBorderSize;
				dg.lightGridOrigin = sg.lightGridOrigin;
				dg.lightGridSize = sg.lightGridSize;
				dg.lightGridBounds[ 0 ] = sg.lightGridBounds[ 0 ];
				dg.lightGridBounds[ 1 ] = sg.lightGridBounds[ 1 ];
				dg.lightGridBounds[ 2 ] = sg.lightGridBounds[ 2 ];
				dg.lightGridPoints = sg.lightGridPoints;
			}
		}
		if( cloneLightSetMeta && R_LightSetsWorldHasSets( src ) )
		{
			idList<lightSetMetaDesc_t> meta;
			bool withMembers = false;
			if( !R_LightSetsExportMeta( src, meta, withMembers ) )
			{
				return false;
			}
			if( !R_LightSetsImportMeta( &world, meta ) )
			{
				return false;
			}
		}
		return true;
	}
};

struct blgrPayloadBuild_t
{
	blgrHead_t                         head{};
	std::vector<blgrDiskArea_t>        areas;
	std::vector<blgrDiskPoint_t>       points;
	bool                               hasLset = false;
	blgrLsetHead_t                     lsetHead{};
	std::vector<blgrDiskLightSet_t>    lsets;
	std::vector<int32_t>               lsetAreas;
	std::vector<blgrDiskLightMember_t> lsetMembers;
	uint32_t                           sourceCRC = 0u;
	uint64_t                           contentHash64 = 0u;
};

bool BuildBlgrPayload( const idRenderWorldLocal* world,
					   uint32_t sourceVersion,
					   bool hasMapCRC,
					   uint32_t mapCRC,
					   bool emissiveProxiesBaked,
					   blgrPayloadBuild_t& out,
					   idStr* outError )
{
	auto fail = [&]( const char* msg ) -> bool
	{
		if( outError != NULL )
		{
			*outError = msg;
		}
		return false;
	};

	if( world == NULL || world->numPortalAreas < 0 )
	{
		return fail( "null or invalid render world" );
	}
	if( sourceVersion != 3u && sourceVersion != 4u && sourceVersion != 5u &&
		sourceVersion != 6u && sourceVersion != 7u )
	{
		return fail( "unsupported BLGR sourceVersion" );
	}

	out = blgrPayloadBuild_t{};
	out.areas.reserve( ( size_t )world->numPortalAreas );

	uint64_t totalPts64 = 0;
	for( int a = 0; a < world->numPortalAreas; ++a )
	{
		const LightGrid& lg = world->portalAreas[ a ].lightGrid;
		if( lg.area < 0 )
		{
			continue;
		}
		if( lg.area >= world->numPortalAreas )
		{
			return fail( "area lightGrid.area out of range" );
		}
		if( lg.imageSingleProbeSize < 8 || lg.imageSingleProbeSize > MAX_LIGHTGRID_ATLAS_EDGE ||
			lg.imageBorderSize < 0 || lg.imageBorderSize * 2 >= lg.imageSingleProbeSize )
		{
			return fail( "invalid probeSize or borderSize" );
		}
		if( !AllFiniteF32( lg.lightGridOrigin.ToFloatPtr(), 3 ) ||
			!AllFiniteF32( lg.lightGridSize.ToFloatPtr(), 3 ) ||
			lg.lightGridSize.x <= 0.0f || lg.lightGridSize.y <= 0.0f || lg.lightGridSize.z <= 0.0f )
		{
			return fail( "invalid or non-finite lightGridOrigin or lightGridSize" );
		}
		const uint32_t numPts = ( uint32_t )lg.lightGridPoints.Num();
		if( lg.lightGridBounds[ 0 ] < 0 || lg.lightGridBounds[ 1 ] < 0 || lg.lightGridBounds[ 2 ] < 0 )
		{
			return fail( "negative lightGridBounds" );
		}
		if( numPts == 0u )
		{
			if( ( lg.lightGridBounds[ 0 ] > 0 && lg.lightGridBounds[ 1 ] > 0 && lg.lightGridBounds[ 2 ] > 0 ) ||
				lg.lightGridBounds[ 0 ] > MAX_LIGHTGRID_ATLAS_EDGE ||
				lg.lightGridBounds[ 1 ] > MAX_LIGHTGRID_ATLAS_EDGE ||
				lg.lightGridBounds[ 2 ] > MAX_LIGHTGRID_ATLAS_EDGE )
			{
				return fail( "invalid zero-point lightGridBounds" );
			}
		}
		else
		{
			const uint64_t g0 = ( uint64_t )lg.lightGridBounds[ 0 ];
			const uint64_t g1 = ( uint64_t )lg.lightGridBounds[ 1 ];
			const uint64_t g2 = ( uint64_t )lg.lightGridBounds[ 2 ];
			const uint64_t np = ( uint64_t )numPts;
			if( g0 == 0u || g1 == 0u || g2 == 0u ||
				g0 > np || g1 > np || g2 > np ||
				g0 * g1 > np || ( g0 * g1 ) * g2 != np )
			{
				return fail( "lightGridBounds product != numPoints" );
			}
		}
		if( totalPts64 + ( uint64_t )numPts > ( uint64_t )UINT32_MAX )
		{
			return fail( "totalGridPoints overflow" );
		}

		blgrDiskArea_t da{};
		da.areaIndex    = lg.area;
		da.firstPoint   = ( uint32_t )totalPts64;
		da.numPoints    = numPts;
		da.probeSize    = lg.imageSingleProbeSize;
		da.borderSize   = lg.imageBorderSize;
		da.gridOrigin[0] = lg.lightGridOrigin.x;
		da.gridOrigin[1] = lg.lightGridOrigin.y;
		da.gridOrigin[2] = lg.lightGridOrigin.z;
		da.gridSize[0]   = lg.lightGridSize.x;
		da.gridSize[1]   = lg.lightGridSize.y;
		da.gridSize[2]   = lg.lightGridSize.z;
		da.gridBounds[0] = lg.lightGridBounds[0];
		da.gridBounds[1] = lg.lightGridBounds[1];
		da.gridBounds[2] = lg.lightGridBounds[2];
		out.areas.push_back( da );

		totalPts64 += ( uint64_t )numPts;
	}

	out.points.reserve( ( size_t )totalPts64 );
	for( size_t i = 0; i < out.areas.size(); ++i )
	{
		const LightGrid& lg = world->portalAreas[ out.areas[ i ].areaIndex ].lightGrid;
		for( int p = 0; p < lg.lightGridPoints.Num(); ++p )
		{
			const lightGridPoint_t& sp = lg.lightGridPoints[ p ];
			if( !AllFiniteF32( sp.origin.ToFloatPtr(), 3 ) )
			{
				return fail( "non-finite lightGridPoint origin" );
			}
			blgrDiskPoint_t dp{};
			dp.origin[0] = sp.origin.x;
			dp.origin[1] = sp.origin.y;
			dp.origin[2] = sp.origin.z;
			dp.valid     = ( sp.valid != 0 ) ? 1u : 0u;
			dp.pad[0]    = 0u;
			dp.pad[1]    = 0u;
			dp.pad[2]    = 0u;
			out.points.push_back( dp );
		}
	}

	uint32_t assetFlags = 0u;
	if( hasMapCRC )
	{
		assetFlags |= BLGR_ASSET_FLAG_HAS_MAP_CRC;
	}
#if STORE_LIGHTGRID_SHDATA
	assetFlags |= BLGR_ASSET_FLAG_HAS_SH_DATA;
#endif
	if( emissiveProxiesBaked )
	{
		assetFlags |= BLGR_ASSET_FLAG_EMISSIVE_PROXIES;
	}

	uint32_t numLightSets = 0u;
	uint32_t tableCRC = 0u;

	if( R_LightSetsWorldHasSets( world ) )
	{
		idList<lightSetMetaDesc_t> metaSets;
		bool withMembers = false;
		if( !R_LightSetsExportMeta( world, metaSets, withMembers ) || metaSets.Num() <= 0 )
		{
			return fail( "failed to export lightSets metadata" );
		}
		if( metaSets.Num() > MAX_RENDER_LIGHT_DEFS )
		{
			return fail( "lightSets count exceeds MAX_RENDER_LIGHT_DEFS" );
		}

		out.hasLset = true;
		numLightSets = ( uint32_t )metaSets.Num();
		tableCRC = ComputeMetaTableCRC( metaSets );
		assetFlags |= BLGR_ASSET_FLAG_HAS_LIGHTSETS;
		if( withMembers )
		{
			assetFlags |= BLGR_ASSET_FLAG_HAS_LSET_MEMBERS;
		}

		out.lsets.reserve( ( size_t )metaSets.Num() );
		uint64_t totalAreas64 = 0;
		uint64_t totalMembers64 = 0;
		for( int s = 0; s < metaSets.Num(); ++s )
		{
			const lightSetMetaDesc_t& ms = metaSets[ s ];
			if( !AllFiniteF32( ms.ref.ToFloatPtr(), 3 ) )
			{
				return fail( "non-finite lightSet reference color" );
			}
			if( ms.areas.Num() < 0 || ms.areas.Num() > world->numPortalAreas )
			{
				return fail( "lightSet area count out of range" );
			}
			const int numMembers = withMembers ? ms.members.Num() : 0;
			if( numMembers < 0 || numMembers > MAX_RENDER_LIGHT_DEFS )
			{
				return fail( "lightSet member count out of range" );
			}
			if( totalAreas64 + ( uint64_t )ms.areas.Num() > ( uint64_t )UINT32_MAX ||
				totalMembers64 + ( uint64_t )numMembers > ( uint64_t )UINT32_MAX )
			{
				return fail( "lightSet table size overflow" );
			}

			blgrDiskLightSet_t ds{};
			ds.key         = ms.key;
			ds.numLights   = ms.numLights;
			ds.numProbes   = ms.numProbes;
			ds.ref[0]      = ms.ref.x;
			ds.ref[1]      = ms.ref.y;
			ds.ref[2]      = ms.ref.z;
			ds.firstArea   = ( uint32_t )totalAreas64;
			ds.numAreas    = ( uint32_t )ms.areas.Num();
			ds.firstMember = ( uint32_t )totalMembers64;
			ds.numMembers  = ( uint32_t )numMembers;
			out.lsets.push_back( ds );

			for( int i = 0; i < ms.areas.Num(); ++i )
			{
				if( ms.areas[ i ] < 0 || ms.areas[ i ] >= world->numPortalAreas )
				{
					return fail( "lightSet area index out of range" );
				}
				out.lsetAreas.push_back( ms.areas[ i ] );
			}
			for( int m = 0; m < numMembers; ++m )
			{
				if( !AllFiniteF32( ms.members[ m ].origin.ToFloatPtr(), 3 ) )
				{
					return fail( "non-finite lightSet member origin" );
				}
				blgrDiskLightMember_t dm{};
				dm.id        = ms.members[ m ].id;
				dm.origin[0] = ms.members[ m ].origin.x;
				dm.origin[1] = ms.members[ m ].origin.y;
				dm.origin[2] = ms.members[ m ].origin.z;
				out.lsetMembers.push_back( dm );
			}

			totalAreas64 += ( uint64_t )ms.areas.Num();
			totalMembers64 += ( uint64_t )numMembers;
		}

		out.lsetHead.numSets       = numLightSets;
		out.lsetHead.totalSetAreas = ( uint32_t )out.lsetAreas.size();
		out.lsetHead.totalMembers  = ( uint32_t )out.lsetMembers.size();
		out.lsetHead.flags         = withMembers ? BLGR_LSET_FLAG_WITH_MEMBERS : 0u;
	}

	out.head.sourceVersion     = sourceVersion;
	out.head.numPortalAreas    = ( uint32_t )world->numPortalAreas;
	out.head.numGridAreas      = ( uint32_t )out.areas.size();
	out.head.totalGridPoints   = ( uint32_t )out.points.size();
	out.head.numLightSets      = numLightSets;
	out.head.lightSetsTableCRC = tableCRC;
	out.head.flags             = assetFlags;
	out.head.reserved          = 0u;

	out.sourceCRC = hasMapCRC ? mapCRC : 0u;
	out.contentHash64 = Blgr_ComputeContentHash64( out.head.numPortalAreas,
												   out.head.numGridAreas,
												   out.head.totalGridPoints,
												   out.head.numLightSets,
												   out.head.lightSetsTableCRC );
	return true;
}

bool EmitBlgrSections( idBinContainerWriter& writer,
					   const blgrPayloadBuild_t& p,
					   int64_t sourceTimestamp,
					   uint64_t sourceLength,
					   idStr* outError )
{
	writer.SetMetadata( p.sourceCRC, p.contentHash64, sourceTimestamp, sourceLength, p.head.flags );

	const uint16_t kMeta   = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
	const uint16_t kBulk64 = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED | UBC_SEC_FLAG_BULK_MEDIA | UBC_SEC_FLAG_ALIGN_64;

	bool ok = true;
	ok = ok && writer.WriteSection( BLGR_SEC_HEAD, &p.head, sizeof( p.head ), BLGR_UBC_SECTION_VERSION, kMeta, 0 );
	ok = ok && writer.WriteSection( BLGR_SEC_AREA,
									p.areas.empty() ? NULL : p.areas.data(),
									( uint64_t )p.areas.size() * sizeof( blgrDiskArea_t ),
									BLGR_UBC_SECTION_VERSION, kMeta, ( uint32_t )p.areas.size() );
	ok = ok && writer.WriteSection( BLGR_SEC_GPTS,
									p.points.empty() ? NULL : p.points.data(),
									( uint64_t )p.points.size() * sizeof( blgrDiskPoint_t ),
									BLGR_UBC_SECTION_VERSION, kBulk64, ( uint32_t )p.points.size() );
	if( ok && p.hasLset )
	{
		ok = ok && writer.BeginSection( BLGR_SEC_LSET, BLGR_UBC_SECTION_VERSION, kMeta, 0 );
		ok = ok && writer.WriteSectionBytes( &p.lsetHead, sizeof( p.lsetHead ) );
		if( !p.lsets.empty() )
		{
			ok = ok && writer.WriteSectionBytes( p.lsets.data(), ( uint64_t )p.lsets.size() * sizeof( blgrDiskLightSet_t ) );
		}
		if( !p.lsetAreas.empty() )
		{
			ok = ok && writer.WriteSectionBytes( p.lsetAreas.data(), ( uint64_t )p.lsetAreas.size() * sizeof( int32_t ) );
		}
		if( !p.lsetMembers.empty() )
		{
			ok = ok && writer.WriteSectionBytes( p.lsetMembers.data(), ( uint64_t )p.lsetMembers.size() * sizeof( blgrDiskLightMember_t ) );
		}
		ok = ok && writer.EndSection();
	}

	if( !ok )
	{
		if( outError != NULL )
		{
			*outError = writer.GetLastError();
		}
		writer.Abort();
		return false;
	}
	if( !writer.Commit() )
	{
		if( outError != NULL )
		{
			*outError = writer.GetLastError();
		}
		return false;
	}
	return true;
}

struct lsetPayloadBuild_t
{
	lsetHead_t                       head{};
	std::vector<lsetDiskAreaIndex_t> adix;
	std::vector<lsetDiskTerm_t>      terms;
	uint64_t                         contentHash64 = 0u;
};

bool BuildLsetPayload( const idRenderWorldLocal* world, lsetPayloadBuild_t& out, idStr* outError )
{
	auto fail = [&]( const char* msg ) -> bool
	{
		if( outError != NULL )
		{
			*outError = msg;
		}
		return false;
	};

	if( world == NULL || !R_LightSetsWorldHasSets( world ) )
	{
		return fail( "world has no light sets" );
	}

	idList<lightSetMetaDesc_t> metaSets;
	bool withMembers = false;
	if( !R_LightSetsExportMeta( world, metaSets, withMembers ) || metaSets.Num() <= 0 )
	{
		return fail( "failed to export light sets metadata" );
	}
	const uint32_t numSets = ( uint32_t )metaSets.Num();
	const uint32_t tableCRC = R_LightSetsGetTableCRC( world );

	idList<idList<lightSetTerm_t, TAG_RENDER>, TAG_RENDER> areaTerms;
	if( !R_LightSetsExportAreaTerms( world, areaTerms ) || areaTerms.Num() != world->NumAreas() )
	{
		return fail( "failed to export light sets area terms" );
	}

	out = lsetPayloadBuild_t{};
	const uint32_t numAreas = ( uint32_t )world->NumAreas();
	out.adix.resize( numAreas );

	uint64_t totalTerms64 = 0;
	uint32_t numActiveAreas = 0;

	for( uint32_t a = 0; a < numAreas; ++a )
	{
		const LightGrid& lg = world->portalAreas[ a ].lightGrid;
		const int numPoints = lg.lightGridPoints.Num();
		const int numAreaTerms = areaTerms[ ( int )a ].Num();

		if( numAreaTerms > 0 )
		{
			const int* gb = lg.lightGridBounds;
			if( gb[ 0 ] <= 0 || gb[ 1 ] <= 0 || gb[ 2 ] <= 0 ||
				( int64 )gb[ 0 ] * ( int64 )gb[ 1 ] * ( int64 )gb[ 2 ] != ( int64 )numPoints )
			{
				return fail( "active light sets area has invalid lightGridBounds" );
			}
			if( ( int64 )numAreaTerms > ( int64 )numPoints * ( int64 )numSets )
			{
				return fail( "active light sets area term count exceeds gridPoints * numSets" );
			}
			if( totalTerms64 + ( uint64_t )numAreaTerms > ( uint64_t )UINT32_MAX )
			{
				return fail( "totalTerms overflow" );
			}
			numActiveAreas++;
		}

		lsetDiskAreaIndex_t& ai = out.adix[ a ];
		ai.firstTerm     = ( uint32_t )totalTerms64;
		ai.numTerms      = ( uint32_t )numAreaTerms;
		ai.numGridPoints = ( uint32_t )( ( numPoints > 0 ) ? numPoints : 0 );
		ai.reserved      = 0u;

		totalTerms64 += ( uint64_t )numAreaTerms;
	}

	out.terms.reserve( ( size_t )totalTerms64 );
	for( uint32_t a = 0; a < numAreas; ++a )
	{
		if( areaTerms[ ( int )a ].Num() == 0 )
		{
			continue;
		}
		idList<lightSetTerm_t, TAG_RENDER> sorted = areaTerms[ ( int )a ];
		sorted.SortWithTemplate( idSort_LocalLightSetTerm() );

		const int numPoints = world->portalAreas[ a ].lightGrid.lightGridPoints.Num();
		for( int t = 0; t < sorted.Num(); ++t )
		{
			const lightSetTerm_t& st = sorted[ t ];
			if( st.probe < 0 || st.probe >= numPoints || st.set < 0 || ( uint32_t )st.set >= numSets )
			{
				return fail( "lightSet term probe or set out of bounds" );
			}
			lsetDiskTerm_t dt{};
			dt.probe = st.probe;
			dt.set   = st.set;
			dt.pad0  = 0u;
			for( int k = 0; k < LIGHTSETS_TERMS * 3; ++k )
			{
				if( !std::isfinite( st.sh[ k ] ) )
				{
					return fail( "non-finite lightSet SH coefficient" );
				}
				const halfFloat_t h = F32toF16( st.sh[ k ] );
				if( ( h & 0x7C00u ) == 0x7C00u )
				{
					return fail( "non-finite half-float lightSet SH coefficient" );
				}
				dt.sh[ k ] = static_cast<uint16_t>( h );
			}
			out.terms.push_back( dt );
		}
	}

	out.head.numAreas       = numAreas;
	out.head.numSets        = numSets;
	out.head.tableCRC       = tableCRC;
	out.head.totalTerms     = ( uint32_t )out.terms.size();
	out.head.numActiveAreas = numActiveAreas;
	out.head.reserved[ 0 ]  = 0u;
	out.head.reserved[ 1 ]  = 0u;
	out.head.reserved[ 2 ]  = 0u;

	out.contentHash64 = Lset_ComputeContentHash64( out.head.numAreas,
												   out.head.numSets,
												   out.head.totalTerms,
												   out.head.tableCRC );
	return true;
}

bool EmitLsetSections( idBinContainerWriter& writer, const lsetPayloadBuild_t& p, idStr* outError )
{
	writer.SetMetadata( p.head.tableCRC, p.contentHash64, 0, 0, 0u );

	const uint16_t kMeta   = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
	const uint16_t kBulk64 = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED | UBC_SEC_FLAG_BULK_MEDIA | UBC_SEC_FLAG_ALIGN_64;

	bool ok = true;
	ok = ok && writer.WriteSection( LSET_SEC_HEAD, &p.head, sizeof( p.head ), LSET_UBC_SECTION_VERSION, kMeta, 0 );
	ok = ok && writer.WriteSection( LSET_SEC_ADIX,
									p.adix.empty() ? NULL : p.adix.data(),
									( uint64_t )p.adix.size() * sizeof( lsetDiskAreaIndex_t ),
									LSET_UBC_SECTION_VERSION, kMeta, ( uint32_t )p.adix.size() );
	ok = ok && writer.WriteSection( LSET_SEC_TERM,
									p.terms.empty() ? NULL : p.terms.data(),
									( uint64_t )p.terms.size() * sizeof( lsetDiskTerm_t ),
									LSET_UBC_SECTION_VERSION, kBulk64, ( uint32_t )p.terms.size() );
	if( !ok )
	{
		if( outError != NULL )
		{
			*outError = writer.GetLastError();
		}
		writer.Abort();
		return false;
	}
	if( !writer.Commit() )
	{
		if( outError != NULL )
		{
			*outError = writer.GetLastError();
		}
		return false;
	}
	return true;
}

// Recomputes all section CRCs, sectionsCRC32, and headerCRC32 in a raw UBC1 buffer (for fuzz tests).
bool RecomputeUbcCRCs( std::vector<byte>& buf )
{
	if( buf.size() < sizeof( ubcHeader_t ) )
	{
		return false;
	}
	ubcHeader_t hdr;
	std::memcpy( &hdr, buf.data(), sizeof( hdr ) );
	const size_t dirBytes = ( size_t )hdr.numSections * sizeof( ubcSectionEntry_t );
	if( hdr.numSections > UBC_MAX_SECTIONS || sizeof( ubcHeader_t ) + dirBytes > buf.size() )
	{
		return false;
	}
	for( uint16_t i = 0; i < hdr.numSections; ++i )
	{
		const size_t entryOff = sizeof( ubcHeader_t ) + ( size_t )i * sizeof( ubcSectionEntry_t );
		ubcSectionEntry_t sec;
		std::memcpy( &sec, buf.data() + entryOff, sizeof( sec ) );
		if( ( sec.flags & UBC_SEC_FLAG_HAS_CRC32 ) != 0u &&
			sec.size <= buf.size() && sec.offset <= buf.size() - sec.size )
		{
			sec.crc32 = UbcCRC32( buf.data() + ( size_t )sec.offset, ( size_t )sec.size );
			std::memcpy( buf.data() + entryOff, &sec, sizeof( sec ) );
		}
	}
	hdr.totalFileBytes = ( uint64_t )buf.size();
	hdr.sectionsCRC32  = ( dirBytes > 0u ) ? UbcCRC32( buf.data() + sizeof( ubcHeader_t ), dirBytes ) : UbcCRC32( NULL, 0 );
	hdr.headerCRC32    = UbcCRC32( &hdr, offsetof( ubcHeader_t, headerCRC32 ) );
	std::memcpy( buf.data(), &hdr, sizeof( hdr ) );
	return true;
}

bool FindRawUbcSection( const std::vector<byte>& buf, const char fourCC[4], ubcSectionEntry_t& outSec, size_t* outEntryOff = NULL )
{
	if( buf.size() < sizeof( ubcHeader_t ) )
	{
		return false;
	}
	ubcHeader_t hdr;
	std::memcpy( &hdr, buf.data(), sizeof( hdr ) );
	const size_t dirBytes = ( size_t )hdr.numSections * sizeof( ubcSectionEntry_t );
	if( hdr.numSections > UBC_MAX_SECTIONS || sizeof( ubcHeader_t ) + dirBytes > buf.size() )
	{
		return false;
	}
	for( uint16_t i = 0; i < hdr.numSections; ++i )
	{
		const size_t entryOff = sizeof( ubcHeader_t ) + ( size_t )i * sizeof( ubcSectionEntry_t );
		ubcSectionEntry_t sec;
		std::memcpy( &sec, buf.data() + entryOff, sizeof( sec ) );
		if( std::memcmp( sec.fourCC, fourCC, 4 ) == 0 )
		{
			outSec = sec;
			if( outEntryOff != NULL )
			{
				*outEntryOff = entryOff;
			}
			return true;
		}
	}
	return false;
}

bool CompareWorldLightGrids( const idRenderWorldLocal* a, const idRenderWorldLocal* b, idStr& outDiff )
{
	if( a == NULL || b == NULL )
	{
		outDiff = "null world";
		return false;
	}
	if( a->numPortalAreas != b->numPortalAreas )
	{
		outDiff.Format( "numPortalAreas mismatch (%d vs %d)", a->numPortalAreas, b->numPortalAreas );
		return false;
	}
	if( a->lightGridEmissiveProxiesBaked != b->lightGridEmissiveProxiesBaked )
	{
		outDiff.Format( "lightGridEmissiveProxiesBaked mismatch (%d vs %d)",
						a->lightGridEmissiveProxiesBaked ? 1 : 0, b->lightGridEmissiveProxiesBaked ? 1 : 0 );
		return false;
	}
	for( int areaIdx = 0; areaIdx < a->numPortalAreas; ++areaIdx )
	{
		const LightGrid& ga = a->portalAreas[ areaIdx ].lightGrid;
		const LightGrid& gb = b->portalAreas[ areaIdx ].lightGrid;
		if( ga.area < 0 )
		{
			if( gb.area >= 0 || gb.lightGridPoints.Num() != 0 )
			{
				outDiff.Format( "area %d: expected empty grid, got area=%d pts=%d", areaIdx, gb.area, gb.lightGridPoints.Num() );
				return false;
			}
			continue;
		}
		if( ga.area != gb.area ||
			ga.imageSingleProbeSize != gb.imageSingleProbeSize ||
			ga.imageBorderSize != gb.imageBorderSize ||
			!Vec3BitEqual( ga.lightGridOrigin, gb.lightGridOrigin ) ||
			!Vec3BitEqual( ga.lightGridSize, gb.lightGridSize ) ||
			ga.lightGridBounds[0] != gb.lightGridBounds[0] ||
			ga.lightGridBounds[1] != gb.lightGridBounds[1] ||
			ga.lightGridBounds[2] != gb.lightGridBounds[2] ||
			ga.lightGridPoints.Num() != gb.lightGridPoints.Num() )
		{
			outDiff.Format( "area %d metadata mismatch", areaIdx );
			return false;
		}
		for( int p = 0; p < ga.lightGridPoints.Num(); ++p )
		{
			const lightGridPoint_t& pa = ga.lightGridPoints[ p ];
			const lightGridPoint_t& pb = gb.lightGridPoints[ p ];
			if( ( pa.valid != 0 ) != ( pb.valid != 0 ) || !Vec3BitEqual( pa.origin, pb.origin ) )
			{
				outDiff.Format( "area %d point %d mismatch", areaIdx, p );
				return false;
			}
		}
	}

	const bool hasA = R_LightSetsWorldHasSets( a );
	const bool hasB = R_LightSetsWorldHasSets( b );
	if( hasA != hasB )
	{
		outDiff.Format( "lightSets presence mismatch (%d vs %d)", hasA ? 1 : 0, hasB ? 1 : 0 );
		return false;
	}
	if( hasA )
	{
		const uint32_t crcA = R_LightSetsGetTableCRC( a );
		const uint32_t crcB = R_LightSetsGetTableCRC( b );
		if( crcA != crcB )
		{
			outDiff.Format( "lightSets tableCRC mismatch (0x%08x vs 0x%08x)", crcA, crcB );
			return false;
		}
		idList<lightSetMetaDesc_t> setsA, setsB;
		bool wmA = false, wmB = false;
		if( !R_LightSetsExportMeta( a, setsA, wmA ) || !R_LightSetsExportMeta( b, setsB, wmB ) )
		{
			outDiff = "failed to export lightSets metadata for comparison";
			return false;
		}
		if( wmA != wmB || setsA.Num() != setsB.Num() )
		{
			outDiff.Format( "lightSets count/withMembers mismatch (%d/%d vs %d/%d)",
							setsA.Num(), wmA ? 1 : 0, setsB.Num(), wmB ? 1 : 0 );
			return false;
		}
		for( int s = 0; s < setsA.Num(); ++s )
		{
			const lightSetMetaDesc_t& sa = setsA[ s ];
			const lightSetMetaDesc_t& sb = setsB[ s ];
			if( sa.key != sb.key || sa.numLights != sb.numLights || sa.numProbes != sb.numProbes ||
				!Vec3BitEqual( sa.ref, sb.ref ) ||
				sa.areas.Num() != sb.areas.Num() || sa.members.Num() != sb.members.Num() )
			{
				outDiff.Format( "lightSet %d header mismatch", s );
				return false;
			}
			for( int i = 0; i < sa.areas.Num(); ++i )
			{
				if( sa.areas[ i ] != sb.areas[ i ] )
				{
					outDiff.Format( "lightSet %d area[%d] mismatch", s, i );
					return false;
				}
			}
			for( int m = 0; m < sa.members.Num(); ++m )
			{
				if( sa.members[ m ].id != sb.members[ m ].id ||
					!Vec3BitEqual( sa.members[ m ].origin, sb.members[ m ].origin ) )
				{
					outDiff.Format( "lightSet %d member[%d] mismatch", s, m );
					return false;
				}
			}
		}
	}
	return true;
}

bool CompareLightSetTermsAndGpu( const idRenderWorldLocal* a, const idRenderWorldLocal* b, idStr& outDiff )
{
	if( a == NULL || b == NULL )
	{
		outDiff = "null world";
		return false;
	}
	if( R_LightSetsGetTableCRC( a ) != R_LightSetsGetTableCRC( b ) )
	{
		outDiff.Format( "tableCRC mismatch (0x%08x vs 0x%08x)",
						R_LightSetsGetTableCRC( a ), R_LightSetsGetTableCRC( b ) );
		return false;
	}

	idList<idList<lightSetTerm_t, TAG_RENDER>, TAG_RENDER> termsA, termsB;
	if( !R_LightSetsExportAreaTerms( a, termsA ) || !R_LightSetsExportAreaTerms( b, termsB ) )
	{
		outDiff = "failed to export area terms";
		return false;
	}
	if( termsA.Num() != termsB.Num() )
	{
		outDiff.Format( "area count mismatch (%d vs %d)", termsA.Num(), termsB.Num() );
		return false;
	}
	for( int areaIdx = 0; areaIdx < termsA.Num(); ++areaIdx )
	{
		if( termsA[ areaIdx ].Num() != termsB[ areaIdx ].Num() )
		{
			outDiff.Format( "area %d term count mismatch (%d vs %d)",
							areaIdx, termsA[ areaIdx ].Num(), termsB[ areaIdx ].Num() );
			return false;
		}
		for( int t = 0; t < termsA[ areaIdx ].Num(); ++t )
		{
			const lightSetTerm_t& ta = termsA[ areaIdx ][ t ];
			const lightSetTerm_t& tb = termsB[ areaIdx ][ t ];
			if( ta.probe != tb.probe || ta.set != tb.set ||
				std::memcmp( ta.sh, tb.sh, sizeof( ta.sh ) ) != 0 )
			{
				outDiff.Format( "area %d term %d mismatch (probe %d/%d set %d/%d)",
								areaIdx, t, ta.probe, tb.probe, ta.set, tb.set );
				return false;
			}
		}
	}

	uint32_t areasCrcA = 0, tilesCrcA = 0, termsCrcA = 0;
	uint32_t areasCrcB = 0, tilesCrcB = 0, termsCrcB = 0;
	if( !R_LightSetsExportGpuChecksums( a, areasCrcA, tilesCrcA, termsCrcA ) ||
		!R_LightSetsExportGpuChecksums( b, areasCrcB, tilesCrcB, termsCrcB ) )
	{
		outDiff = "failed to export GPU checksums";
		return false;
	}
	if( areasCrcA != areasCrcB || tilesCrcA != tilesCrcB || termsCrcA != termsCrcB )
	{
		outDiff.Format( "GPU checksum mismatch (areas 0x%08x/0x%08x tiles 0x%08x/0x%08x terms 0x%08x/0x%08x)",
						areasCrcA, areasCrcB, tilesCrcA, tilesCrcB, termsCrcA, termsCrcB );
		return false;
	}
	return true;
}

bool BuildSyntheticBlgrWorldAndBuffer( scopedTempLightGridWorld_t& outWorld,
									   std::vector<byte>& outBuf,
									   bool addExtraRequiredSection = false )
{
	outBuf.clear();
	if( !outWorld.InitAreas( 2 ) )
	{
		return false;
	}
	outWorld.world.mapName = "maps/_synth_blgr.proc";
	for( int a = 0; a < 2; ++a )
	{
		outWorld.world.portalAreas[ a ].globalBounds = idBounds( idVec3( a * 128.0f, 0.0f, 0.0f ),
																 idVec3( ( a + 1 ) * 128.0f, 128.0f, 128.0f ) );
		LightGrid& lg = outWorld.world.portalAreas[ a ].lightGrid;
		lg.area = a;
		lg.imageSingleProbeSize = LIGHTGRID_IRRADIANCE_SIZE;
		lg.imageBorderSize = LIGHTGRID_IRRADIANCE_BORDER_SIZE;
		lg.lightGridOrigin.Set( a * 128.0f, 0.0f, 0.0f );
		lg.lightGridSize.Set( 64.0f, 64.0f, 64.0f );
		lg.lightGridBounds[ 0 ] = 2;
		lg.lightGridBounds[ 1 ] = 1;
		lg.lightGridBounds[ 2 ] = 1;
		lg.lightGridPoints.SetNum( 2 );
		for( int p = 0; p < 2; ++p )
		{
			lg.lightGridPoints[ p ].valid = ( p == 0 ) ? 1 : 0;
			lg.lightGridPoints[ p ].origin.Set( a * 128.0f + p * 64.0f, 32.0f, 32.0f );
		}
	}

	idList<lightSetMetaDesc_t> metaSets;
	lightSetMetaDesc_t& s0 = metaSets.Alloc();
	s0.key = 101;
	s0.numLights = 1;
	s0.numProbes = 2;
	s0.ref.Set( 1.0f, 0.8f, 0.6f );
	s0.areas.Append( 0 );
	s0.areas.Append( 1 );
	lightSetMember_t& m0 = s0.members.Alloc();
	m0.id = 777;
	m0.origin.Set( 32.0f, 32.0f, 64.0f );
	if( !R_LightSetsImportMeta( &outWorld.world, metaSets ) )
	{
		return false;
	}

	outWorld.world.lightGridEmissiveProxiesBaked = true;
	const uint32_t mapCRC = R_LightGridMapCRC( outWorld.world.numPortalAreas, outWorld.world.portalAreas );
	if( !addExtraRequiredSection )
	{
		idFile_Memory mem( "synth.blgr" );
		if( !WriteUbcLightGridToMemory( &outWorld.world, &mem, 7u, true, mapCRC,
										outWorld.world.lightGridEmissiveProxiesBaked, false, 0, 0 ) )
		{
			return false;
		}
		outBuf.resize( ( size_t )mem.Length64() );
		std::memcpy( outBuf.data(), mem.GetDataPtr(), outBuf.size() );
		return true;
	}

	blgrPayloadBuild_t payload;
	if( !BuildBlgrPayload( &outWorld.world, 7u, true, mapCRC,
						   outWorld.world.lightGridEmissiveProxiesBaked, payload, NULL ) )
	{
		return false;
	}
	idFile_Memory mem( "synth_req.blgr" );
	idBinContainerWriter w;
	const uint16_t flags = UBC_FLAG_SECTION_CRCS | UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH;
	if( !w.BeginMemory( &mem, BLGR_UBC_ASSET_TYPE, BLGR_UBC_FORMAT_VERSION, 5u, flags ) )
	{
		return false;
	}
	w.SetMetadata( payload.sourceCRC, payload.contentHash64, 0, 0, payload.head.flags );
	const uint16_t kMeta   = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
	const uint16_t kBulk64 = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED | UBC_SEC_FLAG_BULK_MEDIA | UBC_SEC_FLAG_ALIGN_64;
	const uint32_t dummy = 0u;
	bool ok = true;
	ok = ok && w.WriteSection( BLGR_SEC_HEAD, &payload.head, sizeof( payload.head ), 1, kMeta, 0 );
	ok = ok && w.WriteSection( BLGR_SEC_AREA, payload.areas.data(), ( uint64_t )payload.areas.size() * sizeof( blgrDiskArea_t ), 1, kMeta, ( uint32_t )payload.areas.size() );
	ok = ok && w.WriteSection( BLGR_SEC_GPTS, payload.points.data(), ( uint64_t )payload.points.size() * sizeof( blgrDiskPoint_t ), 1, kBulk64, ( uint32_t )payload.points.size() );
	ok = ok && w.BeginSection( BLGR_SEC_LSET, 1, kMeta, 0 ) &&
			   w.WriteSectionBytes( &payload.lsetHead, sizeof( payload.lsetHead ) ) &&
			   w.WriteSectionBytes( payload.lsets.data(), ( uint64_t )payload.lsets.size() * sizeof( blgrDiskLightSet_t ) ) &&
			   w.WriteSectionBytes( payload.lsetAreas.data(), ( uint64_t )payload.lsetAreas.size() * sizeof( int32_t ) ) &&
			   w.WriteSectionBytes( payload.lsetMembers.data(), ( uint64_t )payload.lsetMembers.size() * sizeof( blgrDiskLightMember_t ) ) &&
			   w.EndSection();
	ok = ok && w.WriteSection( "XXXX", &dummy, sizeof( dummy ), 1, kMeta, 0 );
	ok = ok && w.Commit();
	if( !ok || mem.Length64() <= 0 )
	{
		return false;
	}
	outBuf.resize( ( size_t )mem.Length64() );
	std::memcpy( outBuf.data(), mem.GetDataPtr(), outBuf.size() );
	return true;
}

bool BuildSyntheticLsetWorldAndBuffer( scopedTempLightGridWorld_t& outWorld,
									   std::vector<byte>& outBuf,
									   bool addExtraRequiredSection = false )
{
	outBuf.clear();
	if( !outWorld.InitAreas( 2 ) )
	{
		return false;
	}
	outWorld.world.mapName = "maps/_synth_lset.proc";
	for( int a = 0; a < 2; ++a )
	{
		outWorld.world.portalAreas[ a ].globalBounds = idBounds( idVec3( a * 128.0f, 0.0f, 0.0f ),
																 idVec3( ( a + 1 ) * 128.0f, 128.0f, 128.0f ) );
		LightGrid& lg = outWorld.world.portalAreas[ a ].lightGrid;
		lg.area = a;
		lg.imageSingleProbeSize = LIGHTGRID_IRRADIANCE_SIZE;
		lg.imageBorderSize = LIGHTGRID_IRRADIANCE_BORDER_SIZE;
		lg.lightGridOrigin.Set( a * 128.0f, 0.0f, 0.0f );
		lg.lightGridSize.Set( 64.0f, 64.0f, 64.0f );
		lg.lightGridBounds[ 0 ] = 2;
		lg.lightGridBounds[ 1 ] = 2;
		lg.lightGridBounds[ 2 ] = 1;
		lg.lightGridPoints.SetNum( 4 );
		for( int p = 0; p < 4; ++p )
		{
			lg.lightGridPoints[ p ].valid = 1;
			lg.lightGridPoints[ p ].origin.Set( a * 128.0f + ( p % 2 ) * 64.0f, ( p / 2 ) * 64.0f, 32.0f );
		}
	}

	idList<lightSetMetaDesc_t> metaSets;
	for( int s = 0; s < 2; ++s )
	{
		lightSetMetaDesc_t& ms = metaSets.Alloc();
		ms.key = 200 + s;
		ms.numLights = 1;
		ms.numProbes = 2;
		ms.ref.Set( 1.0f, 0.5f + 0.25f * s, 0.25f );
		ms.areas.Append( 0 );
		ms.areas.Append( 1 );
		lightSetMember_t& m = ms.members.Alloc();
		m.id = 900 + s;
		m.origin.Set( 32.0f + s * 16.0f, 32.0f, 64.0f );
	}
	if( !R_LightSetsImportMeta( &outWorld.world, metaSets ) )
	{
		return false;
	}

	idList<idList<lightSetTerm_t, TAG_RENDER>, TAG_RENDER> areaTerms;
	areaTerms.SetNum( 2 );
	{
		lightSetTerm_t t0{};
		t0.probe = 0;
		t0.set   = 0;
		for( int k = 0; k < LIGHTSETS_TERMS * 3; ++k )
		{
			t0.sh[ k ] = F16toF32( F32toF16( 0.05f * ( float )( k + 1 ) ) );
		}
		areaTerms[ 0 ].Append( t0 );

		lightSetTerm_t t1{};
		t1.probe = 2;
		t1.set   = 1;
		for( int k = 0; k < LIGHTSETS_TERMS * 3; ++k )
		{
			t1.sh[ k ] = F16toF32( F32toF16( -0.02f * ( float )( k + 1 ) ) );
		}
		areaTerms[ 0 ].Append( t1 );

		lightSetTerm_t t2{};
		t2.probe = 1;
		t2.set   = 1;
		for( int k = 0; k < LIGHTSETS_TERMS * 3; ++k )
		{
			t2.sh[ k ] = F16toF32( F32toF16( 0.125f * ( float )( ( k % 5 ) + 1 ) ) );
		}
		areaTerms[ 1 ].Append( t2 );
	}
	if( !R_LightSetsInstallAreaTerms( &outWorld.world, areaTerms ) )
	{
		return false;
	}

	if( !addExtraRequiredSection )
	{
		idFile_Memory mem( "synth.lset" );
		if( !WriteUbcLightSetsToMemory( &outWorld.world, &mem ) )
		{
			return false;
		}
		outBuf.resize( ( size_t )mem.Length64() );
		std::memcpy( outBuf.data(), mem.GetDataPtr(), outBuf.size() );
		return true;
	}

	lsetPayloadBuild_t payload;
	if( !BuildLsetPayload( &outWorld.world, payload, NULL ) )
	{
		return false;
	}
	idFile_Memory mem( "synth_req.lset" );
	idBinContainerWriter w;
	const uint16_t flags = UBC_FLAG_SECTION_CRCS | UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH;
	if( !w.BeginMemory( &mem, LSET_UBC_ASSET_TYPE, LSET_UBC_FORMAT_VERSION, 4u, flags ) )
	{
		return false;
	}
	w.SetMetadata( payload.head.tableCRC, payload.contentHash64, 0, 0, 0u );
	const uint16_t kMeta   = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
	const uint16_t kBulk64 = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED | UBC_SEC_FLAG_BULK_MEDIA | UBC_SEC_FLAG_ALIGN_64;
	const uint32_t dummy = 0u;
	bool ok = true;
	ok = ok && w.WriteSection( LSET_SEC_HEAD, &payload.head, sizeof( payload.head ), 1, kMeta, 0 );
	ok = ok && w.WriteSection( LSET_SEC_ADIX, payload.adix.data(), ( uint64_t )payload.adix.size() * sizeof( lsetDiskAreaIndex_t ), 1, kMeta, ( uint32_t )payload.adix.size() );
	ok = ok && w.WriteSection( LSET_SEC_TERM, payload.terms.data(), ( uint64_t )payload.terms.size() * sizeof( lsetDiskTerm_t ), 1, kBulk64, ( uint32_t )payload.terms.size() );
	ok = ok && w.WriteSection( "XXXX", &dummy, sizeof( dummy ), 1, kMeta, 0 );
	ok = ok && w.Commit();
	if( !ok || mem.Length64() <= 0 )
	{
		return false;
	}
	outBuf.resize( ( size_t )mem.Length64() );
	std::memcpy( outBuf.data(), mem.GetDataPtr(), outBuf.size() );
	return true;
}

} // namespace

/*
===============================================================================
	Deterministic Content Hash Helpers
===============================================================================
*/

uint64_t Blgr_ComputeContentHash64( uint32_t numPortalAreas,
									uint32_t numGridAreas,
									uint32_t totalGridPoints,
									uint32_t numLightSets,
									uint32_t lightSetsTableCRC ) noexcept
{
	const uint32_t fields[5] =
	{
		numPortalAreas,
		numGridAreas,
		totalGridPoints,
		numLightSets,
		lightSetsTableCRC
	};
	return Fnv64aBytes( kFnv64Offset, fields, sizeof( fields ) );
}

uint64_t Lset_ComputeContentHash64( uint32_t numAreas,
									uint32_t numSets,
									uint32_t totalTerms,
									uint32_t tableCRC ) noexcept
{
	const uint32_t fields[4] =
	{
		numAreas,
		numSets,
		totalTerms,
		tableCRC
	};
	return Fnv64aBytes( kFnv64Offset, fields, sizeof( fields ) );
}

/*
===============================================================================
	UBC1 'BLGR' v2 Writers & Reader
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
								idStr* outError )
{
	if( targetMemFile == NULL )
	{
		if( outError != NULL )
		{
			*outError = "null targetMemFile";
		}
		return false;
	}

	blgrPayloadBuild_t payload;
	if( !BuildBlgrPayload( world, sourceVersion, hasMapCRC, mapCRC, emissiveProxiesBaked, payload, outError ) )
	{
		return false;
	}

	uint16_t containerFlags = UBC_FLAG_SECTION_CRCS | UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH;
	if( fromSourceCache )
	{
		containerFlags |= UBC_FLAG_FROM_SOURCE_CACHE;
	}
	const uint16_t numSections = payload.hasLset ? 4u : 3u;
	const size_t estBytes = 512u
		+ payload.areas.size() * sizeof( blgrDiskArea_t )
		+ payload.points.size() * sizeof( blgrDiskPoint_t )
		+ ( payload.hasLset ? ( sizeof( blgrLsetHead_t )
			+ payload.lsets.size() * sizeof( blgrDiskLightSet_t )
			+ payload.lsetAreas.size() * sizeof( int32_t )
			+ payload.lsetMembers.size() * sizeof( blgrDiskLightMember_t ) ) : 0u );

	idBinContainerWriter writer;
	if( !writer.BeginMemory( targetMemFile, BLGR_UBC_ASSET_TYPE, BLGR_UBC_FORMAT_VERSION,
							 numSections, containerFlags, estBytes ) )
	{
		if( outError != NULL )
		{
			*outError = writer.GetLastError();
		}
		return false;
	}

	const int64_t effTs  = fromSourceCache ? sourceTimestamp : 0;
	const uint64_t effLen = fromSourceCache ? sourceLength : 0u;
	return EmitBlgrSections( writer, payload, effTs, effLen, outError );
}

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
							  idStr* outError )
{
	blgrPayloadBuild_t payload;
	if( !BuildBlgrPayload( world, sourceVersion, hasMapCRC, mapCRC, emissiveProxiesBaked, payload, outError ) )
	{
		return false;
	}

	uint16_t containerFlags = UBC_FLAG_SECTION_CRCS | UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH;
	if( fromSourceCache )
	{
		containerFlags |= UBC_FLAG_FROM_SOURCE_CACHE;
	}
	const uint16_t numSections = payload.hasLset ? 4u : 3u;

	idBinContainerWriter writer;
	if( !writer.BeginRelative( relPath, basePath, BLGR_UBC_ASSET_TYPE, BLGR_UBC_FORMAT_VERSION,
							   numSections, containerFlags, durableSync ) )
	{
		if( outError != NULL )
		{
			*outError = writer.GetLastError();
		}
		return false;
	}

	const int64_t effTs  = fromSourceCache ? sourceTimestamp : 0;
	const uint64_t effLen = fromSourceCache ? sourceLength : 0u;
	return EmitBlgrSections( writer, payload, effTs, effLen, outError );
}

bool LoadUbcLightGridFromFile( idRenderWorldLocal* world,
							   idFile* file,
							   const char* debugPath )
{
	const char* label = ( debugPath != NULL && debugPath[ 0 ] != '\0' ) ? debugPath : "<memory>";
	auto fail = [&]( const char* fmt, ... ) -> bool
	{
		char msg[ 512 ];
		va_list va;
		va_start( va, fmt );
		idStr::vsnPrintf( msg, sizeof( msg ), fmt, va );
		va_end( va );
		msg[ sizeof( msg ) - 1 ] = '\0';
		common->Warning( "%s", msg );
		ClearWorldLightGrids( world );
		return false;
	};

	if( world == NULL || file == NULL )
	{
		return fail( "LoadUbcLightGridFromFile(%s): null world or file", label );
	}

	idBinContainerReader reader;
	if( !reader.OpenFromFile( file, BLGR_UBC_ASSET_TYPE, BLGR_UBC_FORMAT_VERSION, BLGR_UBC_FORMAT_VERSION ) )
	{
		return fail( "LoadUbcLightGridFromFile(%s): %s", label, reader.GetLastError() );
	}

	static const char* const kKnownSections[] = { BLGR_SEC_HEAD, BLGR_SEC_AREA, BLGR_SEC_GPTS, BLGR_SEC_LSET };
	if( !reader.ValidateRequiredSections( kKnownSections, ( int )( sizeof( kKnownSections ) / sizeof( kKnownSections[ 0 ] ) ) ) )
	{
		return fail( "LoadUbcLightGridFromFile(%s): %s", label, reader.GetLastError() );
	}

	const ubcHeader_t& hdr = reader.GetHeader();
	if( ( hdr.assetFlags & ~BLGR_KNOWN_ASSET_FLAGS ) != 0u )
	{
		return fail( "LoadUbcLightGridFromFile(%s): unknown assetFlags 0x%08x", label, ( unsigned int )hdr.assetFlags );
	}

	// 1. Validate HEAD
	idBinSpanReader headSpan;
	blgrHead_t head{};
	if( !reader.GetSectionSpan( BLGR_SEC_HEAD, headSpan ) ||
		headSpan.Size() != sizeof( blgrHead_t ) ||
		!headSpan.ReadPOD( head ) )
	{
		return fail( "LoadUbcLightGridFromFile(%s): missing or invalid HEAD section", label );
	}
	if( head.reserved != 0u )
	{
		return fail( "LoadUbcLightGridFromFile(%s): non-zero HEAD reserved (%u)", label, ( unsigned int )head.reserved );
	}
	if( head.flags != hdr.assetFlags )
	{
		return fail( "LoadUbcLightGridFromFile(%s): HEAD flags 0x%08x != header assetFlags 0x%08x",
					 label, ( unsigned int )head.flags, ( unsigned int )hdr.assetFlags );
	}
	if( ( head.flags & BLGR_ASSET_FLAG_HAS_SH_DATA ) != 0u )
	{
		return fail( "LoadUbcLightGridFromFile(%s): unsupported BLGR_ASSET_FLAG_HAS_SH_DATA", label );
	}
	if( head.sourceVersion != 3u && head.sourceVersion != 4u && head.sourceVersion != 5u &&
		head.sourceVersion != 6u && head.sourceVersion != 7u )
	{
		return fail( "LoadUbcLightGridFromFile(%s): unsupported sourceVersion %u", label, ( unsigned int )head.sourceVersion );
	}

	// Map CRC stale guard check (before numPortalAreas check so stale map emits the canonical warning)
	const unsigned int expectedMapCRC = R_LightGridMapCRC( world->numPortalAreas, world->portalAreas );
	if( ( head.flags & BLGR_ASSET_FLAG_HAS_MAP_CRC ) != 0u )
	{
		if( r_bakeStaleGuard.GetBool() && hdr.sourceCRC != expectedMapCRC )
		{
			return fail( "%s is out of date for this map; rebake", label );
		}
	}
	else
	{
		if( hdr.sourceCRC != 0u )
		{
			return fail( "LoadUbcLightGridFromFile(%s): non-zero sourceCRC without HAS_MAP_CRC", label );
		}
		common->Warning( "%s has no map CRC", label );
	}

	if( ( hdr.containerFlags & UBC_FLAG_HAS_CONTENT_HASH ) != 0u )
	{
		const uint64_t expectedHash = Blgr_ComputeContentHash64( head.numPortalAreas, head.numGridAreas,
																 head.totalGridPoints, head.numLightSets,
																 head.lightSetsTableCRC );
		if( hdr.contentHash64 != expectedHash )
		{
			return fail( "LoadUbcLightGridFromFile(%s): contentHash64 mismatch", label );
		}
	}

	const int numWorldAreas = world->NumAreas();
	if( head.numGridAreas > ( uint32_t )numWorldAreas || head.numGridAreas > head.numPortalAreas )
	{
		return fail( "LoadUbcLightGridFromFile(%s): numGridAreas %u exceeds world areas %d / numPortalAreas %u",
					 label, ( unsigned int )head.numGridAreas, numWorldAreas, ( unsigned int )head.numPortalAreas );
	}
	if( head.totalGridPoints > ( uint32_t )INT_MAX )
	{
		return fail( "LoadUbcLightGridFromFile(%s): totalGridPoints exceeds INT_MAX", label );
	}

	// Validate HEAD lightSets consistency
	const int lsetSecIdx = reader.FindSection( BLGR_SEC_LSET );
	if( head.numLightSets == 0u )
	{
		if( ( head.flags & ( BLGR_ASSET_FLAG_HAS_LIGHTSETS | BLGR_ASSET_FLAG_HAS_LSET_MEMBERS ) ) != 0u ||
			head.lightSetsTableCRC != 0u || lsetSecIdx >= 0 )
		{
			return fail( "LoadUbcLightGridFromFile(%s): inconsistent lightSets flags/section with numLightSets == 0", label );
		}
	}
	else
	{
		if( ( head.flags & BLGR_ASSET_FLAG_HAS_LIGHTSETS ) == 0u ||
			head.numLightSets > ( uint32_t )MAX_RENDER_LIGHT_DEFS ||
			lsetSecIdx < 0 )
		{
			return fail( "LoadUbcLightGridFromFile(%s): missing LSET section or invalid numLightSets %u",
						 label, ( unsigned int )head.numLightSets );
		}
	}

	// 2. Validate AREA section
	const int areaSecIdx = reader.FindSection( BLGR_SEC_AREA );
	if( areaSecIdx < 0 )
	{
		return fail( "LoadUbcLightGridFromFile(%s): missing AREA section", label );
	}
	uint64_t areaSecBytes = 0;
	const byte* areaSecPtr = reader.GetSectionPtr( areaSecIdx, &areaSecBytes );
	if( reader.GetSection( areaSecIdx ).elemCount != head.numGridAreas ||
		areaSecBytes != ( uint64_t )head.numGridAreas * sizeof( blgrDiskArea_t ) )
	{
		return fail( "LoadUbcLightGridFromFile(%s): AREA section size/elemCount mismatch", label );
	}

	std::vector<blgrDiskArea_t> diskAreas( head.numGridAreas );
	if( head.numGridAreas > 0u )
	{
		std::memcpy( diskAreas.data(), areaSecPtr, ( size_t )areaSecBytes );
	}

	std::vector<uint8_t> seenArea( ( size_t )numWorldAreas, 0u );
	uint64_t expectedFirstPoint = 0;
	for( uint32_t i = 0; i < head.numGridAreas; ++i )
	{
		const blgrDiskArea_t& da = diskAreas[ i ];
		if( da.areaIndex < 0 || da.areaIndex >= numWorldAreas )
		{
			return fail( "LoadUbcLightGridFromFile(%s): areaIndex %d out of range [0, %d)",
						 label, ( int )da.areaIndex, numWorldAreas );
		}
		if( seenArea[ ( size_t )da.areaIndex ] != 0u )
		{
			return fail( "LoadUbcLightGridFromFile(%s): duplicate areaIndex %d", label, ( int )da.areaIndex );
		}
		seenArea[ ( size_t )da.areaIndex ] = 1u;

		if( ( uint64_t )da.firstPoint != expectedFirstPoint ||
			( uint64_t )da.numPoints > ( uint64_t )head.totalGridPoints - expectedFirstPoint ||
			da.numPoints > ( uint32_t )INT_MAX )
		{
			return fail( "LoadUbcLightGridFromFile(%s): non-contiguous or OOB GPTS slice for area %d",
						 label, ( int )da.areaIndex );
		}
		expectedFirstPoint += ( uint64_t )da.numPoints;

		if( da.probeSize < 8 || da.probeSize > MAX_LIGHTGRID_ATLAS_EDGE )
		{
			return fail( "LoadUbcLightGridFromFile(%s): bad probeSize %d for area %d",
						 label, ( int )da.probeSize, ( int )da.areaIndex );
		}
		if( da.borderSize < 0 || da.borderSize * 2 >= da.probeSize )
		{
			return fail( "LoadUbcLightGridFromFile(%s): bad borderSize %d for area %d (probeSize %d)",
						 label, ( int )da.borderSize, ( int )da.areaIndex, ( int )da.probeSize );
		}
		if( !AllFiniteF32( da.gridOrigin, 3 ) || !AllFiniteF32( da.gridSize, 3 ) ||
			da.gridSize[ 0 ] <= 0.0f || da.gridSize[ 1 ] <= 0.0f || da.gridSize[ 2 ] <= 0.0f )
		{
			return fail( "LoadUbcLightGridFromFile(%s): invalid or non-finite gridOrigin/gridSize for area %d",
						 label, ( int )da.areaIndex );
		}
		if( da.gridBounds[ 0 ] < 0 || da.gridBounds[ 1 ] < 0 || da.gridBounds[ 2 ] < 0 )
		{
			return fail( "LoadUbcLightGridFromFile(%s): negative gridBounds for area %d",
						 label, ( int )da.areaIndex );
		}
		if( da.numPoints == 0u )
		{
			if( ( da.gridBounds[ 0 ] > 0 && da.gridBounds[ 1 ] > 0 && da.gridBounds[ 2 ] > 0 ) ||
				da.gridBounds[ 0 ] > MAX_LIGHTGRID_ATLAS_EDGE ||
				da.gridBounds[ 1 ] > MAX_LIGHTGRID_ATLAS_EDGE ||
				da.gridBounds[ 2 ] > MAX_LIGHTGRID_ATLAS_EDGE )
			{
				return fail( "LoadUbcLightGridFromFile(%s): invalid zero-point gridBounds for area %d",
							 label, ( int )da.areaIndex );
			}
		}
		else
		{
			const uint64_t g0 = ( uint64_t )da.gridBounds[ 0 ];
			const uint64_t g1 = ( uint64_t )da.gridBounds[ 1 ];
			const uint64_t g2 = ( uint64_t )da.gridBounds[ 2 ];
			const uint64_t np = ( uint64_t )da.numPoints;
			if( g0 == 0u || g1 == 0u || g2 == 0u ||
				g0 > np || g1 > np || g2 > np ||
				g0 * g1 > np || ( g0 * g1 ) * g2 != np )
			{
				return fail( "LoadUbcLightGridFromFile(%s): gridBounds product != numPoints (%u) for area %d",
							 label, ( unsigned int )da.numPoints, ( int )da.areaIndex );
			}
		}
	}
	if( expectedFirstPoint != ( uint64_t )head.totalGridPoints )
	{
		return fail( "LoadUbcLightGridFromFile(%s): AREA point sum %llu != totalGridPoints %u",
					 label, ( unsigned long long )expectedFirstPoint, ( unsigned int )head.totalGridPoints );
	}

	// 3. Validate GPTS section
	const int gptsSecIdx = reader.FindSection( BLGR_SEC_GPTS );
	if( gptsSecIdx < 0 )
	{
		return fail( "LoadUbcLightGridFromFile(%s): missing GPTS section", label );
	}
	uint64_t gptsSecBytes = 0;
	const byte* gptsSecPtr = reader.GetSectionPtr( gptsSecIdx, &gptsSecBytes );
	if( reader.GetSection( gptsSecIdx ).elemCount != head.totalGridPoints ||
		gptsSecBytes != ( uint64_t )head.totalGridPoints * sizeof( blgrDiskPoint_t ) )
	{
		return fail( "LoadUbcLightGridFromFile(%s): GPTS section size/elemCount mismatch", label );
	}

	const blgrDiskPoint_t* diskPoints = ( head.totalGridPoints > 0u )
		? reinterpret_cast<const blgrDiskPoint_t*>( gptsSecPtr )
		: NULL;
	for( uint32_t p = 0; p < head.totalGridPoints; ++p )
	{
		blgrDiskPoint_t pt;
		std::memcpy( &pt, diskPoints + p, sizeof( pt ) );
		if( !AllFiniteF32( pt.origin, 3 ) )
		{
			return fail( "LoadUbcLightGridFromFile(%s): non-finite GPTS origin at point %u",
						 label, ( unsigned int )p );
		}
		if( pt.pad[ 0 ] != 0u || pt.pad[ 1 ] != 0u || pt.pad[ 2 ] != 0u )
		{
			return fail( "LoadUbcLightGridFromFile(%s): non-zero GPTS pad at point %u",
						 label, ( unsigned int )p );
		}
		if( pt.valid > 1u )
		{
			return fail( "LoadUbcLightGridFromFile(%s): invalid GPTS valid=%u at point %u",
						 label, ( unsigned int )pt.valid, ( unsigned int )p );
		}
	}

	// 4. Validate LSET section (optional metadata table)
	idList<lightSetMetaDesc_t> loadedSets;
	if( head.numLightSets > 0u )
	{
		idBinSpanReader lsetSpan;
		if( !reader.GetSectionSpanByIndex( lsetSecIdx, lsetSpan ) ||
			lsetSpan.Size() < sizeof( blgrLsetHead_t ) )
		{
			return fail( "LoadUbcLightGridFromFile(%s): invalid LSET section", label );
		}

		blgrLsetHead_t lsetHead{};
		if( !lsetSpan.ReadPOD( lsetHead ) )
		{
			return fail( "LoadUbcLightGridFromFile(%s): truncated LSET header", label );
		}
		if( ( lsetHead.flags & ~BLGR_LSET_FLAG_WITH_MEMBERS ) != 0u )
		{
			return fail( "LoadUbcLightGridFromFile(%s): unknown LSET flags 0x%08x",
						 label, ( unsigned int )lsetHead.flags );
		}
		const bool withMembers = ( ( lsetHead.flags & BLGR_LSET_FLAG_WITH_MEMBERS ) != 0u );
		if( withMembers != ( ( head.flags & BLGR_ASSET_FLAG_HAS_LSET_MEMBERS ) != 0u ) )
		{
			return fail( "LoadUbcLightGridFromFile(%s): LSET withMembers flag mismatch with HEAD", label );
		}
		if( lsetHead.numSets != head.numLightSets || lsetHead.numSets == 0u ||
			lsetHead.numSets > ( uint32_t )MAX_RENDER_LIGHT_DEFS )
		{
			return fail( "LoadUbcLightGridFromFile(%s): LSET numSets mismatch (%u vs %u)",
						 label, ( unsigned int )lsetHead.numSets, ( unsigned int )head.numLightSets );
		}
		if( !withMembers && lsetHead.totalMembers != 0u )
		{
			return fail( "LoadUbcLightGridFromFile(%s): LSET totalMembers > 0 without withMembers flag", label );
		}

		const uint64_t setsBytes    = ( uint64_t )lsetHead.numSets * sizeof( blgrDiskLightSet_t );
		const uint64_t areasBytes   = ( uint64_t )lsetHead.totalSetAreas * sizeof( int32_t );
		const uint64_t membersBytes = ( uint64_t )lsetHead.totalMembers * sizeof( blgrDiskLightMember_t );
		const uint64_t expectedBytes = ( uint64_t )sizeof( blgrLsetHead_t ) + setsBytes + areasBytes + membersBytes;
		if( ( uint64_t )lsetSpan.Size() != expectedBytes )
		{
			return fail( "LoadUbcLightGridFromFile(%s): LSET byte length mismatch (%llu != %llu)",
						 label, ( unsigned long long )lsetSpan.Size(), ( unsigned long long )expectedBytes );
		}

		std::vector<blgrDiskLightSet_t> diskSets( lsetHead.numSets );
		if( !lsetSpan.Bytes( diskSets.data(), ( size_t )setsBytes ) )
		{
			return fail( "LoadUbcLightGridFromFile(%s): truncated LSET set table", label );
		}
		std::vector<int32_t> diskSetAreas( lsetHead.totalSetAreas );
		if( areasBytes > 0u && !lsetSpan.Bytes( diskSetAreas.data(), ( size_t )areasBytes ) )
		{
			return fail( "LoadUbcLightGridFromFile(%s): truncated LSET areas array", label );
		}
		std::vector<blgrDiskLightMember_t> diskMembers( lsetHead.totalMembers );
		if( membersBytes > 0u && !lsetSpan.Bytes( diskMembers.data(), ( size_t )membersBytes ) )
		{
			return fail( "LoadUbcLightGridFromFile(%s): truncated LSET members array", label );
		}

		loadedSets.SetNum( ( int )lsetHead.numSets );
		uint64_t expectedFirstArea = 0;
		uint64_t expectedFirstMember = 0;
		for( uint32_t s = 0; s < lsetHead.numSets; ++s )
		{
			const blgrDiskLightSet_t& ds = diskSets[ s ];
			if( !AllFiniteF32( ds.ref, 3 ) )
			{
				return fail( "LoadUbcLightGridFromFile(%s): non-finite ref color in lightSet %u", label, ( unsigned int )s );
			}
			if( ds.numAreas > ( uint32_t )numWorldAreas ||
				( uint64_t )ds.firstArea != expectedFirstArea ||
				( uint64_t )ds.numAreas > ( uint64_t )lsetHead.totalSetAreas - expectedFirstArea )
			{
				return fail( "LoadUbcLightGridFromFile(%s): invalid setAreas slice in lightSet %u", label, ( unsigned int )s );
			}
			expectedFirstArea += ( uint64_t )ds.numAreas;

			if( ds.numMembers > ( uint32_t )MAX_RENDER_LIGHT_DEFS ||
				( !withMembers && ds.numMembers != 0u ) ||
				( uint64_t )ds.firstMember != expectedFirstMember ||
				( uint64_t )ds.numMembers > ( uint64_t )lsetHead.totalMembers - expectedFirstMember )
			{
				return fail( "LoadUbcLightGridFromFile(%s): invalid members slice in lightSet %u", label, ( unsigned int )s );
			}
			expectedFirstMember += ( uint64_t )ds.numMembers;

			lightSetMetaDesc_t& ms = loadedSets[ ( int )s ];
			ms.key       = ds.key;
			ms.numLights = ds.numLights;
			ms.numProbes = ds.numProbes;
			ms.ref.Set( ds.ref[ 0 ], ds.ref[ 1 ], ds.ref[ 2 ] );

			ms.areas.SetNum( ( int )ds.numAreas );
			for( uint32_t i = 0; i < ds.numAreas; ++i )
			{
				const int32_t areaVal = diskSetAreas[ ( size_t )ds.firstArea + ( size_t )i ];
				if( areaVal < 0 || areaVal >= numWorldAreas )
				{
					return fail( "LoadUbcLightGridFromFile(%s): OOB setArea %d in lightSet %u",
								 label, ( int )areaVal, ( unsigned int )s );
				}
				ms.areas[ ( int )i ] = areaVal;
			}

			ms.members.SetNum( ( int )ds.numMembers );
			for( uint32_t m = 0; m < ds.numMembers; ++m )
			{
				const blgrDiskLightMember_t& dm = diskMembers[ ( size_t )ds.firstMember + ( size_t )m ];
				if( !AllFiniteF32( dm.origin, 3 ) )
				{
					return fail( "LoadUbcLightGridFromFile(%s): non-finite member %u origin in lightSet %u",
								 label, ( unsigned int )m, ( unsigned int )s );
				}
				ms.members[ ( int )m ].id = dm.id;
				ms.members[ ( int )m ].origin.Set( dm.origin[ 0 ], dm.origin[ 1 ], dm.origin[ 2 ] );
			}
		}

		if( expectedFirstArea != ( uint64_t )lsetHead.totalSetAreas ||
			expectedFirstMember != ( uint64_t )lsetHead.totalMembers )
		{
			return fail( "LoadUbcLightGridFromFile(%s): trailing unreferenced LSET areas/members", label );
		}

		const uint32_t computedTableCRC = ComputeMetaTableCRC( loadedSets );
		if( computedTableCRC != head.lightSetsTableCRC )
		{
			return fail( "LoadUbcLightGridFromFile(%s): lightSetsTableCRC mismatch (stored=0x%08x computed=0x%08x)",
						 label, ( unsigned int )head.lightSetsTableCRC, ( unsigned int )computedTableCRC );
		}
	}

	// 5. All validation passed: commit cleanly into world
	ClearWorldLightGrids( world );

	for( uint32_t i = 0; i < head.numGridAreas; ++i )
	{
		const blgrDiskArea_t& da = diskAreas[ i ];
		if( da.probeSize != LIGHTGRID_IRRADIANCE_SIZE || da.borderSize != LIGHTGRID_IRRADIANCE_BORDER_SIZE )
		{
			common->Warning( "light grid area %i: tile %i border %i is not the layout this engine bakes and reads ( %i, %i ); its probes will be read wrong",
							 ( int )da.areaIndex, ( int )da.probeSize, ( int )da.borderSize,
							 LIGHTGRID_IRRADIANCE_SIZE, LIGHTGRID_IRRADIANCE_BORDER_SIZE );
		}
		if( LightGridAtlasTooLarge( da.gridBounds, da.probeSize ) )
		{
			common->Warning( "light grid area %i stored atlas exceeds edge %i; its image is skipped, rebake",
							 ( int )da.areaIndex, MAX_LIGHTGRID_ATLAS_EDGE );
		}

		LightGrid& lg = world->portalAreas[ da.areaIndex ].lightGrid;
		lg.area                 = da.areaIndex;
		lg.imageSingleProbeSize = da.probeSize;
		lg.imageBorderSize      = da.borderSize;
		lg.lightGridOrigin.Set( da.gridOrigin[ 0 ], da.gridOrigin[ 1 ], da.gridOrigin[ 2 ] );
		lg.lightGridSize.Set( da.gridSize[ 0 ], da.gridSize[ 1 ], da.gridSize[ 2 ] );
		lg.lightGridBounds[ 0 ] = da.gridBounds[ 0 ];
		lg.lightGridBounds[ 1 ] = da.gridBounds[ 1 ];
		lg.lightGridBounds[ 2 ] = da.gridBounds[ 2 ];

		lg.lightGridPoints.SetNum( ( int )da.numPoints );
		for( uint32_t p = 0; p < da.numPoints; ++p )
		{
			blgrDiskPoint_t pt;
			std::memcpy( &pt, diskPoints + da.firstPoint + p, sizeof( pt ) );
			lightGridPoint_t& dst = lg.lightGridPoints[ ( int )p ];
			dst.valid = ( pt.valid != 0u ) ? 1 : 0;
			dst.origin.Set( pt.origin[ 0 ], pt.origin[ 1 ], pt.origin[ 2 ] );
		}
	}

	if( head.numLightSets > 0u )
	{
		if( !R_LightSetsImportMeta( world, loadedSets ) )
		{
			return fail( "LoadUbcLightGridFromFile(%s): failed to install validated lightSets metadata", label );
		}
	}

	world->loadedLightGridHasMapCRC = ( head.flags & BLGR_ASSET_FLAG_HAS_MAP_CRC ) != 0u;
	world->loadedLightGridMapCRC = world->loadedLightGridHasMapCRC ? hdr.sourceCRC : 0u;
	world->loadedLightGridSourceVersion = head.sourceVersion;
	world->lightGridEmissiveProxiesBaked = ( head.flags & BLGR_ASSET_FLAG_EMISSIVE_PROXIES ) != 0u;
	return true;
}

/*
===============================================================================
	UBC1 'LSET' v3 Writers & Reader
===============================================================================
*/

bool WriteUbcLightSetsToMemory( const idRenderWorldLocal* world,
								idFile_Memory* targetMemFile,
								idStr* outError )
{
	if( targetMemFile == NULL )
	{
		if( outError != NULL )
		{
			*outError = "null targetMemFile";
		}
		return false;
	}

	lsetPayloadBuild_t payload;
	if( !BuildLsetPayload( world, payload, outError ) )
	{
		return false;
	}

	const uint16_t containerFlags = UBC_FLAG_SECTION_CRCS | UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH;
	const size_t estBytes = 512u
		+ payload.adix.size() * sizeof( lsetDiskAreaIndex_t )
		+ payload.terms.size() * sizeof( lsetDiskTerm_t );

	idBinContainerWriter writer;
	if( !writer.BeginMemory( targetMemFile, LSET_UBC_ASSET_TYPE, LSET_UBC_FORMAT_VERSION,
							 3u, containerFlags, estBytes ) )
	{
		if( outError != NULL )
		{
			*outError = writer.GetLastError();
		}
		return false;
	}

	return EmitLsetSections( writer, payload, outError );
}

bool WriteUbcLightSetsAtomic( const char* relPath,
							  const char* basePath,
							  const idRenderWorldLocal* world,
							  bool durableSync,
							  idStr* outError )
{
	lsetPayloadBuild_t payload;
	if( !BuildLsetPayload( world, payload, outError ) )
	{
		return false;
	}

	const uint16_t containerFlags = UBC_FLAG_SECTION_CRCS | UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH;
	idBinContainerWriter writer;
	if( !writer.BeginRelative( relPath, basePath, LSET_UBC_ASSET_TYPE, LSET_UBC_FORMAT_VERSION,
							   3u, containerFlags, durableSync ) )
	{
		if( outError != NULL )
		{
			*outError = writer.GetLastError();
		}
		return false;
	}

	return EmitLsetSections( writer, payload, outError );
}

bool LoadUbcLightSetsFromFile( idRenderWorldLocal* world,
							   idFile* file,
							   const char* debugPath,
							   int* outTotalTerms )
{
	if( outTotalTerms != NULL )
	{
		*outTotalTerms = 0;
	}
	const char* label = ( debugPath != NULL && debugPath[ 0 ] != '\0' ) ? debugPath : "<memory>";
	auto fail = [&]( const char* fmt, ... ) -> bool
	{
		char msg[ 512 ];
		va_list va;
		va_start( va, fmt );
		idStr::vsnPrintf( msg, sizeof( msg ), fmt, va );
		va_end( va );
		msg[ sizeof( msg ) - 1 ] = '\0';
		common->Warning( "%s", msg );
		ClearWorldLightSetTerms( world );
		return false;
	};

	if( world == NULL || file == NULL || !R_LightSetsWorldHasSets( world ) )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): null world/file or world has no light sets", label );
	}

	idList<lightSetMetaDesc_t> metaSets;
	bool withMembers = false;
	if( !R_LightSetsExportMeta( world, metaSets, withMembers ) || metaSets.Num() <= 0 )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): failed to query world light sets metadata", label );
	}
	const uint32_t expectedNumSets = ( uint32_t )metaSets.Num();
	const uint32_t expectedTableCRC = R_LightSetsGetTableCRC( world );
	const uint32_t expectedNumAreas = ( uint32_t )world->NumAreas();

	idBinContainerReader reader;
	if( !reader.OpenFromFile( file, LSET_UBC_ASSET_TYPE, LSET_UBC_FORMAT_VERSION, LSET_UBC_FORMAT_VERSION ) )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): %s", label, reader.GetLastError() );
	}

	static const char* const kKnownSections[] = { LSET_SEC_HEAD, LSET_SEC_ADIX, LSET_SEC_TERM };
	if( !reader.ValidateRequiredSections( kKnownSections, ( int )( sizeof( kKnownSections ) / sizeof( kKnownSections[ 0 ] ) ) ) )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): %s", label, reader.GetLastError() );
	}

	const ubcHeader_t& hdr = reader.GetHeader();
	if( hdr.assetFlags != 0u )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): unknown assetFlags 0x%08x", label, ( unsigned int )hdr.assetFlags );
	}

	// 1. Validate HEAD
	idBinSpanReader headSpan;
	lsetHead_t head{};
	if( !reader.GetSectionSpan( LSET_SEC_HEAD, headSpan ) ||
		headSpan.Size() != sizeof( lsetHead_t ) ||
		!headSpan.ReadPOD( head ) )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): missing or invalid HEAD section", label );
	}
	if( head.reserved[ 0 ] != 0u || head.reserved[ 1 ] != 0u || head.reserved[ 2 ] != 0u )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): non-zero HEAD reserved fields", label );
	}
	if( head.tableCRC != expectedTableCRC || hdr.sourceCRC != expectedTableCRC )
	{
		return fail( "%s was written for other light sets than the map's lightgrid holds (tableCRC mismatch); its sets are left out", label );
	}
	if( head.numAreas != expectedNumAreas )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): numAreas mismatch (%u != %u)",
					 label, ( unsigned int )head.numAreas, ( unsigned int )expectedNumAreas );
	}
	if( head.numSets != expectedNumSets )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): numSets mismatch (%u != %u)",
					 label, ( unsigned int )head.numSets, ( unsigned int )expectedNumSets );
	}
	if( head.totalTerms > ( uint32_t )INT_MAX )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): totalTerms exceeds INT_MAX", label );
	}
	if( ( hdr.containerFlags & UBC_FLAG_HAS_CONTENT_HASH ) != 0u )
	{
		const uint64_t expectedHash = Lset_ComputeContentHash64( head.numAreas, head.numSets,
																 head.totalTerms, head.tableCRC );
		if( hdr.contentHash64 != expectedHash )
		{
			return fail( "LoadUbcLightSetsFromFile(%s): contentHash64 mismatch", label );
		}
	}

	// 2. Validate ADIX
	const int adixSecIdx = reader.FindSection( LSET_SEC_ADIX );
	if( adixSecIdx < 0 )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): missing ADIX section", label );
	}
	uint64_t adixBytes = 0;
	const byte* adixPtr = reader.GetSectionPtr( adixSecIdx, &adixBytes );
	if( reader.GetSection( adixSecIdx ).elemCount != head.numAreas ||
		adixBytes != ( uint64_t )head.numAreas * sizeof( lsetDiskAreaIndex_t ) )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): ADIX section size/elemCount mismatch", label );
	}

	std::vector<lsetDiskAreaIndex_t> adix( head.numAreas );
	if( head.numAreas > 0u )
	{
		std::memcpy( adix.data(), adixPtr, ( size_t )adixBytes );
	}

	// 3. Validate TERM section metadata
	const int termSecIdx = reader.FindSection( LSET_SEC_TERM );
	if( termSecIdx < 0 )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): missing TERM section", label );
	}
	uint64_t termBytes = 0;
	const byte* termPtr = reader.GetSectionPtr( termSecIdx, &termBytes );
	if( reader.GetSection( termSecIdx ).elemCount != head.totalTerms ||
		termBytes != ( uint64_t )head.totalTerms * sizeof( lsetDiskTerm_t ) )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): TERM section size/elemCount mismatch", label );
	}
	const lsetDiskTerm_t* diskTerms = ( head.totalTerms > 0u )
		? reinterpret_cast<const lsetDiskTerm_t*>( termPtr )
		: NULL;

	// 4. Validate all ADIX slices and TERM payloads before mutating world
	idList<idList<lightSetTerm_t, TAG_RENDER>, TAG_RENDER> loadedAreaTerms;
	loadedAreaTerms.SetNum( ( int )head.numAreas );

	uint64_t expectedFirstTerm = 0;
	uint32_t activeAreas = 0;
	for( uint32_t a = 0; a < head.numAreas; ++a )
	{
		const lsetDiskAreaIndex_t& ai = adix[ a ];
		if( ai.reserved != 0u )
		{
			return fail( "LoadUbcLightSetsFromFile(%s): non-zero ADIX reserved for area %u", label, ( unsigned int )a );
		}
		if( ( uint64_t )ai.firstTerm != expectedFirstTerm ||
			( uint64_t )ai.numTerms > ( uint64_t )head.totalTerms - expectedFirstTerm )
		{
			return fail( "LoadUbcLightSetsFromFile(%s): non-contiguous or OOB ADIX slice for area %u", label, ( unsigned int )a );
		}
		expectedFirstTerm += ( uint64_t )ai.numTerms;

		if( ai.numTerms == 0u )
		{
			continue;
		}
		activeAreas++;

		const LightGrid& lg = world->portalAreas[ a ].lightGrid;
		const int numPoints = lg.lightGridPoints.Num();
		const int* gb = lg.lightGridBounds;
		if( gb[ 0 ] <= 0 || gb[ 1 ] <= 0 || gb[ 2 ] <= 0 ||
			( int64 )gb[ 0 ] * ( int64 )gb[ 1 ] * ( int64 )gb[ 2 ] != ( int64 )numPoints )
		{
			return fail( "LoadUbcLightSetsFromFile(%s): area %u lightGridBounds inconsistent with numPoints %d",
						 label, ( unsigned int )a, numPoints );
		}
		if( ai.numGridPoints != ( uint32_t )numPoints )
		{
			return fail( "LoadUbcLightSetsFromFile(%s): area %u numGridPoints mismatch (%u != %d)",
						 label, ( unsigned int )a, ( unsigned int )ai.numGridPoints, numPoints );
		}
		if( ( int64 )ai.numTerms > ( int64 )numPoints * ( int64 )head.numSets )
		{
			return fail( "LoadUbcLightSetsFromFile(%s): area %u numTerms %u exceeds %lld",
						 label, ( unsigned int )a, ( unsigned int )ai.numTerms,
						 ( long long )( ( int64 )numPoints * ( int64 )head.numSets ) );
		}

		idList<lightSetTerm_t, TAG_RENDER>& dstTerms = loadedAreaTerms[ ( int )a ];
		dstTerms.SetNum( ( int )ai.numTerms );
		for( uint32_t t = 0; t < ai.numTerms; ++t )
		{
			lsetDiskTerm_t dt;
			std::memcpy( &dt, diskTerms + ai.firstTerm + t, sizeof( dt ) );
			if( dt.pad0 != 0u )
			{
				return fail( "LoadUbcLightSetsFromFile(%s): non-zero TERM pad0 at area %u term %u",
							 label, ( unsigned int )a, ( unsigned int )t );
			}
			if( dt.probe < 0 || dt.probe >= numPoints || dt.set < 0 || ( uint32_t )dt.set >= head.numSets )
			{
				return fail( "LoadUbcLightSetsFromFile(%s): OOB probe/set (%d/%d) at area %u term %u",
							 label, ( int )dt.probe, ( int )dt.set, ( unsigned int )a, ( unsigned int )t );
			}
			lightSetTerm_t& dst = dstTerms[ ( int )t ];
			dst.probe = dt.probe;
			dst.set   = dt.set;
			for( int k = 0; k < LIGHTSETS_TERMS * 3; ++k )
			{
				if( ( dt.sh[ k ] & 0x7C00u ) == 0x7C00u )
				{
					return fail( "LoadUbcLightSetsFromFile(%s): non-finite half-float SH coeff (0x%04x) at area %u term %u",
								 label, ( unsigned int )dt.sh[ k ], ( unsigned int )a, ( unsigned int )t );
				}
				dst.sh[ k ] = F16toF32( static_cast<halfFloat_t>( dt.sh[ k ] ) );
			}
		}
	}

	if( expectedFirstTerm != ( uint64_t )head.totalTerms )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): ADIX term sum %llu != totalTerms %u",
					 label, ( unsigned long long )expectedFirstTerm, ( unsigned int )head.totalTerms );
	}
	if( activeAreas != head.numActiveAreas )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): activeAreas mismatch (%u != %u)",
					 label, ( unsigned int )activeAreas, ( unsigned int )head.numActiveAreas );
	}

	if( !R_LightSetsInstallAreaTerms( world, loadedAreaTerms ) )
	{
		return fail( "LoadUbcLightSetsFromFile(%s): failed installing validated terms", label );
	}

	if( outTotalTerms != NULL )
	{
		*outTotalTerms = ( int )head.totalTerms;
	}
	return true;
}

/*
===============================================================================
	Console Command: lightGridVerify
===============================================================================
*/

void R_LightGridVerify_f( const idCmdArgs& args )
{
	( void )args;

	const idRenderWorldLocal* world = tr.primaryWorld;
	if( world == NULL || world->numPortalAreas <= 0 )
	{
		common->Printf( "lightGridVerify: FAIL (no active primaryWorld)\n" );
		return;
	}

	int failures = 0;
	auto report = [&]( const char* label, bool ok, const char* detail = NULL )
	{
		if( !ok )
		{
			failures++;
		}
		if( detail != NULL && detail[ 0 ] != '\0' )
		{
			common->Printf( "  [%s] %s (%s)\n", ok ? "PASS" : "FAIL", label, detail );
		}
		else
		{
			common->Printf( "  [%s] %s\n", ok ? "PASS" : "FAIL", label );
		}
	};

	common->Printf( "=== lightGridVerify (%s) ===\n", world->mapName.c_str() );

	// 1. In-memory BLGR v2 round-trip on primaryWorld
	{
		const bool hasSets = R_LightSetsWorldHasSets( world );
		idList<lightSetMetaDesc_t> origSets;
		bool origWithMembers = false;
		if( hasSets )
		{
			R_LightSetsExportMeta( world, origSets, origWithMembers );
		}
		const uint32_t sourceVersion = hasSets ? ( origWithMembers ? 7u : 6u ) : 5u;
		const uint32_t mapCRC = R_LightGridMapCRC( world->numPortalAreas, world->portalAreas );

		idFile_Memory mem( "lightgrid_verify.blgr" );
		idStr err;
		bool ok = WriteUbcLightGridToMemory( world, &mem, sourceVersion, true, mapCRC,
											 world->lightGridEmissiveProxiesBaked, false, 0, 0, &err );

		if( ok )
		{
			// Strict verifyMode = 2 (header + dir + all section CRCs including GPTS + zero padding)
			idFile_Memory memStrict( "lightgrid_verify_strict.blgr",
									 reinterpret_cast<const char*>( mem.GetDataPtr() ),
									 ( int )mem.Length64() );
			memStrict.MakeReadOnly();
			idBinContainerReader strictReader;
			if( !strictReader.OpenFromFile( &memStrict, BLGR_UBC_ASSET_TYPE,
											BLGR_UBC_FORMAT_VERSION, BLGR_UBC_FORMAT_VERSION, 2 ) )
			{
				ok = false;
				err = strictReader.GetLastError();
			}
			else if( strictReader.GetHeader().sourceCRC != mapCRC )
			{
				ok = false;
				err.Format( "header sourceCRC 0x%08x != expected mapCRC 0x%08x",
							( unsigned int )strictReader.GetHeader().sourceCRC, ( unsigned int )mapCRC );
			}
		}

		scopedTempLightGridWorld_t rtWorld;
		if( ok )
		{
			if( !rtWorld.CloneLayoutFrom( world, false, false ) )
			{
				ok = false;
				err = "failed allocating temporary render world";
			}
		}
		if( ok )
		{
			idFile_Memory memLoad( "lightgrid_verify_load.blgr",
								   reinterpret_cast<const char*>( mem.GetDataPtr() ),
								   ( int )mem.Length64() );
			memLoad.MakeReadOnly();
			if( !LoadUbcLightGridFromFile( &rtWorld.world, &memLoad, "lightgrid_verify.blgr" ) )
			{
				ok = false;
				err = "LoadUbcLightGridFromFile returned false";
			}
		}
		if( ok )
		{
			ok = CompareWorldLightGrids( world, &rtWorld.world, err );
		}

		int totalPts = 0;
		for( int a = 0; a < world->numPortalAreas; ++a )
		{
			totalPts += world->portalAreas[ a ].lightGrid.lightGridPoints.Num();
		}
		const idStr detail = ok
			? idStr( va( "%lld B, %d areas, %d pts, %d sets, crc=0x%08x",
						 ( long long )mem.Length64(), world->numPortalAreas, totalPts,
						 hasSets ? origSets.Num() : 0, ( unsigned int )mapCRC ) )
			: err;
		report( "1. In-memory BLGR v2 round-trip parity & strict CRC/zero-pad", ok, detail.c_str() );
	}

	// 2. Malformed-buffer fuzz suite (>= 10 cases, zero crashes)
	{
		scopedTempLightGridWorld_t synthTemplate;
		std::vector<byte> synthValidBuf;
		const bool synthBuilt = BuildSyntheticBlgrWorldAndBuffer( synthTemplate, synthValidBuf, false );

		auto tryLoadBuf = [&]( const std::vector<byte>& buf ) -> bool
		{
			scopedTempLightGridWorld_t tmp;
			if( !tmp.CloneLayoutFrom( &synthTemplate.world, false, false ) )
			{
				return true; // treat alloc error as test failure
			}
			idFile_Memory mf( "blgr_fuzz", reinterpret_cast<const char*>( buf.data() ), ( int )buf.size() );
			mf.MakeReadOnly();
			return LoadUbcLightGridFromFile( &tmp.world, &mf, "blgr_fuzz" );
		};

		bool synthLoads = false;
		if( synthBuilt )
		{
			scopedTempLightGridWorld_t checkWorld;
			idStr synthDiff;
			if( checkWorld.CloneLayoutFrom( &synthTemplate.world, false, false ) )
			{
				idFile_Memory mf( "blgr_synth_check", reinterpret_cast<const char*>( synthValidBuf.data() ), ( int )synthValidBuf.size() );
				mf.MakeReadOnly();
				synthLoads = LoadUbcLightGridFromFile( &checkWorld.world, &mf, "blgr_synth_check" ) &&
							 CompareWorldLightGrids( &synthTemplate.world, &checkWorld.world, synthDiff );
			}
		}
		int fuzzTotal = 0;
		int fuzzPassed = 0;
		idStr firstFail;

		auto runFuzz = [&]( const char* name, const std::vector<byte>& mutated )
		{
			fuzzTotal++;
			if( !tryLoadBuf( mutated ) )
			{
				fuzzPassed++;
			}
			else if( firstFail.IsEmpty() )
			{
				firstFail.Format( "case '%s' unexpectedly accepted", name );
			}
		};

		if( synthLoads )
		{
			// F01: Truncated header
			{
				std::vector<byte> b( synthValidBuf.begin(), synthValidBuf.begin() + 32 );
				runFuzz( "truncated_header", b );
			}
			// F02: Bad magic
			{
				std::vector<byte> b = synthValidBuf;
				b[ 0 ] = 'X';
				runFuzz( "bad_magic", b );
			}
			// F03: Wrong formatVersion
			{
				std::vector<byte> b = synthValidBuf;
				ubcHeader_t h;
				std::memcpy( &h, b.data(), sizeof( h ) );
				h.formatVersion = 1u;
				std::memcpy( b.data(), &h, sizeof( h ) );
				RecomputeUbcCRCs( b );
				runFuzz( "wrong_version", b );
			}
			// F04: Wrong sourceCRC with r_bakeStaleGuard = 1
			{
				const bool prevGuard = r_bakeStaleGuard.GetBool();
				r_bakeStaleGuard.SetBool( true );
				std::vector<byte> b = synthValidBuf;
				ubcHeader_t h;
				std::memcpy( &h, b.data(), sizeof( h ) );
				h.sourceCRC ^= 0x12345678u;
				std::memcpy( b.data(), &h, sizeof( h ) );
				RecomputeUbcCRCs( b );
				runFuzz( "wrong_sourceCRC_staleGuard", b );
				r_bakeStaleGuard.SetBool( prevGuard );
			}
			// F05: Unknown REQUIRED section
			{
				scopedTempLightGridWorld_t tmpW;
				std::vector<byte> b;
				if( BuildSyntheticBlgrWorldAndBuffer( tmpW, b, true ) )
				{
					runFuzz( "unknown_required_section", b );
				}
			}
			// F06: OOB areaIndex
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, BLGR_SEC_AREA, sec ) )
				{
					blgrDiskArea_t a;
					std::memcpy( &a, b.data() + ( size_t )sec.offset, sizeof( a ) );
					a.areaIndex = 99;
					std::memcpy( b.data() + ( size_t )sec.offset, &a, sizeof( a ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "oob_areaIndex", b );
			}
			// F07: Duplicate areaIndex
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, BLGR_SEC_AREA, sec ) )
				{
					blgrDiskArea_t a1;
					std::memcpy( &a1, b.data() + ( size_t )sec.offset + sizeof( blgrDiskArea_t ), sizeof( a1 ) );
					a1.areaIndex = 0;
					std::memcpy( b.data() + ( size_t )sec.offset + sizeof( blgrDiskArea_t ), &a1, sizeof( a1 ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "duplicate_areaIndex", b );
			}
			// F08: probeSize < 8
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, BLGR_SEC_AREA, sec ) )
				{
					blgrDiskArea_t a;
					std::memcpy( &a, b.data() + ( size_t )sec.offset, sizeof( a ) );
					a.probeSize = 4;
					std::memcpy( b.data() + ( size_t )sec.offset, &a, sizeof( a ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "probeSize_lt_8", b );
			}
			// F09: borderSize < 0
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, BLGR_SEC_AREA, sec ) )
				{
					blgrDiskArea_t a;
					std::memcpy( &a, b.data() + ( size_t )sec.offset, sizeof( a ) );
					a.borderSize = -1;
					std::memcpy( b.data() + ( size_t )sec.offset, &a, sizeof( a ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "borderSize_lt_0", b );
			}
			// F10: Non-zero pad in GPTS
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, BLGR_SEC_GPTS, sec ) )
				{
					blgrDiskPoint_t pt;
					std::memcpy( &pt, b.data() + ( size_t )sec.offset, sizeof( pt ) );
					pt.pad[ 1 ] = 0x5Au;
					std::memcpy( b.data() + ( size_t )sec.offset, &pt, sizeof( pt ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "nonzero_gpts_pad", b );
			}
			// F11: Non-zero HEAD reserved
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, BLGR_SEC_HEAD, sec ) )
				{
					blgrHead_t h;
					std::memcpy( &h, b.data() + ( size_t )sec.offset, sizeof( h ) );
					h.reserved = 1u;
					std::memcpy( b.data() + ( size_t )sec.offset, &h, sizeof( h ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "nonzero_head_reserved", b );
			}
			// F12: OOB setAreas in LSET
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, BLGR_SEC_LSET, sec ) )
				{
					const size_t areaOff = ( size_t )sec.offset + sizeof( blgrLsetHead_t ) + sizeof( blgrDiskLightSet_t );
					int32_t badArea = 99;
					std::memcpy( b.data() + areaOff, &badArea, sizeof( badArea ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "oob_lset_area", b );
			}
			// F13: OOB / non-contiguous LSET slice
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, BLGR_SEC_LSET, sec ) )
				{
					blgrDiskLightSet_t ds;
					const size_t dsOff = ( size_t )sec.offset + sizeof( blgrLsetHead_t );
					std::memcpy( &ds, b.data() + dsOff, sizeof( ds ) );
					ds.firstArea = 1u;
					std::memcpy( b.data() + dsOff, &ds, sizeof( ds ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "bad_lset_slice", b );
			}
			// F14: Non-finite GPTS origin (NaN)
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, BLGR_SEC_GPTS, sec ) )
				{
					blgrDiskPoint_t pt;
					std::memcpy( &pt, b.data() + ( size_t )sec.offset, sizeof( pt ) );
					const uint32_t nanBits = 0x7FC00000u;
					std::memcpy( &pt.origin[ 0 ], &nanBits, sizeof( nanBits ) );
					std::memcpy( b.data() + ( size_t )sec.offset, &pt, sizeof( pt ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "nan_gpts_origin", b );
			}
			// F15: lightSetsTableCRC mismatch
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, BLGR_SEC_HEAD, sec ) )
				{
					blgrHead_t h;
					std::memcpy( &h, b.data() + ( size_t )sec.offset, sizeof( h ) );
					h.lightSetsTableCRC ^= 0x1u;
					std::memcpy( b.data() + ( size_t )sec.offset, &h, sizeof( h ) );
					ubcHeader_t ch;
					std::memcpy( &ch, b.data(), sizeof( ch ) );
					ch.contentHash64 = Blgr_ComputeContentHash64( h.numPortalAreas, h.numGridAreas, h.totalGridPoints, h.numLightSets, h.lightSetsTableCRC );
					std::memcpy( b.data(), &ch, sizeof( ch ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "bad_lightSetsTableCRC", b );
			}
			// F16: gridSize <= 0
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, BLGR_SEC_AREA, sec ) )
				{
					blgrDiskArea_t a;
					std::memcpy( &a, b.data() + ( size_t )sec.offset, sizeof( a ) );
					a.gridSize[ 1 ] = 0.0f;
					std::memcpy( b.data() + ( size_t )sec.offset, &a, sizeof( a ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "zero_gridSize", b );
			}
			// F17: borderSize * 2 >= probeSize
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, BLGR_SEC_AREA, sec ) )
				{
					blgrDiskArea_t a;
					std::memcpy( &a, b.data() + ( size_t )sec.offset, sizeof( a ) );
					a.borderSize = a.probeSize / 2;
					std::memcpy( b.data() + ( size_t )sec.offset, &a, sizeof( a ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "borderSize_ge_half_probeSize", b );
			}
			// F18: gridBounds product != numPoints
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, BLGR_SEC_AREA, sec ) )
				{
					blgrDiskArea_t a;
					std::memcpy( &a, b.data() + ( size_t )sec.offset, sizeof( a ) );
					a.gridBounds[ 0 ] = 4;
					std::memcpy( b.data() + ( size_t )sec.offset, &a, sizeof( a ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "gridBounds_product_mismatch", b );
			}
			// F19: probeSize > MAX_LIGHTGRID_ATLAS_EDGE
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, BLGR_SEC_AREA, sec ) )
				{
					blgrDiskArea_t a;
					std::memcpy( &a, b.data() + ( size_t )sec.offset, sizeof( a ) );
					a.probeSize = MAX_LIGHTGRID_ATLAS_EDGE + 1;
					std::memcpy( b.data() + ( size_t )sec.offset, &a, sizeof( a ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "probeSize_gt_max_edge", b );
			}
			// F20: Unknown assetFlags bit (1u << 5)
			{
				std::vector<byte> b = synthValidBuf;
				ubcHeader_t ch;
				std::memcpy( &ch, b.data(), sizeof( ch ) );
				ch.assetFlags |= ( 1u << 5 );
				std::memcpy( b.data(), &ch, sizeof( ch ) );
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, BLGR_SEC_HEAD, sec ) )
				{
					blgrHead_t h;
					std::memcpy( &h, b.data() + ( size_t )sec.offset, sizeof( h ) );
					h.flags |= ( 1u << 5 );
					std::memcpy( b.data() + ( size_t )sec.offset, &h, sizeof( h ) );
				}
				RecomputeUbcCRCs( b );
				runFuzz( "unknown_assetFlags_bit5", b );
			}
		}

		const bool fuzzOk = synthLoads && ( fuzzPassed == fuzzTotal ) && ( fuzzTotal >= 10 );
		idStr detail;
		if( !fuzzOk )
		{
			detail.Format( "synthLoads=%d passed=%d/%d %s", synthLoads ? 1 : 0, fuzzPassed, fuzzTotal, firstFail.c_str() );
		}
		report( va( "2. Malformed-buffer fuzz suite (%d/%d rejected cleanly)", fuzzPassed, fuzzTotal ),
				fuzzOk, fuzzOk ? NULL : detail.c_str() );
	}

	if( failures == 0 )
	{
		common->Printf( "lightGridVerify: PASS\n" );
	}
	else
	{
		common->Printf( "lightGridVerify: FAIL (%d failures)\n", failures );
	}
}

/*
===============================================================================
	Console Command: lightGridTranscode [outPath]
===============================================================================
*/

void R_LightGridTranscode_f( const idCmdArgs& args )
{
	const idRenderWorldLocal* world = tr.primaryWorld;
	if( world == NULL || world->numPortalAreas <= 0 )
	{
		common->Warning( "lightGridTranscode: no active primaryWorld" );
		return;
	}

	idStrStatic< MAX_OSPATH > baseName = world->mapName;
	baseName.StripFileExtension();
	idStrStatic< MAX_OSPATH > srcRelPath = baseName;
	srcRelPath.SetFileExtension( LGRID_FILE_EXT );

	const bool hasExplicitOut = ( args.Argc() >= 2 && args.Argv( 1 )[ 0 ] != '\0' );
	idStr targetPath;
	if( hasExplicitOut )
	{
		targetPath = args.Argv( 1 );
	}
	else
	{
		targetPath = srcRelPath.c_str();
		targetPath.Insert( "generated/", 0 );
		targetPath.SetFileExtension( LGRID_BINARYFILE_EXT );
	}

	idStr targetExt;
	targetPath.ExtractFileExtension( targetExt );
	const bool isDerivedCache = !hasExplicitOut || ( targetExt.Icmp( LGRID_BINARYFILE_EXT ) == 0 );

	ID_TIME_T srcTs = 0;
	uint64_t srcLen = 0;
	if( isDerivedCache && fileSystem != NULL )
	{
		resolvedFile_t srcLoc;
		std::memset( &srcLoc, 0, sizeof( srcLoc ) );
		if( fileSystem->LocateFile( srcRelPath.c_str(), srcLoc, FSFLAG_SEARCH_DIRS ) )
		{
			srcTs  = srcLoc.timestamp;
			srcLen = ( uint64_t )srcLoc.length;
		}
	}

	const bool hasSets = R_LightSetsWorldHasSets( world );
	idList<lightSetMetaDesc_t> origSets;
	bool origWithMembers = false;
	if( hasSets )
	{
		R_LightSetsExportMeta( world, origSets, origWithMembers );
	}
	const bool hasLoadedMeta = ( world->loadedLightGridSourceVersion != 0u );
	const uint32_t sourceVersion = hasLoadedMeta
		? world->loadedLightGridSourceVersion
		: ( hasSets ? ( origWithMembers ? 7u : 6u ) : 5u );
	const bool hasMapCRC = hasLoadedMeta ? world->loadedLightGridHasMapCRC : true;
	const uint32_t mapCRC = hasLoadedMeta
		? ( hasMapCRC ? world->loadedLightGridMapCRC : 0u )
		: R_LightGridMapCRC( world->numPortalAreas, world->portalAreas );

	idFile_Memory mem( targetPath.c_str() );
	idStr err;
	if( !WriteUbcLightGridToMemory( world, &mem, sourceVersion, hasMapCRC, mapCRC,
									world->lightGridEmissiveProxiesBaked,
									isDerivedCache, ( int64_t )srcTs, srcLen, &err ) )
	{
		common->Warning( "lightGridTranscode: build failed (%s)", err.c_str() );
		return;
	}

	// Verify the built container in memory BEFORE committing to disk!
	{
		idFile_Memory memStrict( targetPath.c_str(),
								 reinterpret_cast<const char*>( mem.GetDataPtr() ),
								 ( int )mem.Length64() );
		memStrict.MakeReadOnly();
		idBinContainerReader strictReader;
		if( !strictReader.OpenFromFile( &memStrict, BLGR_UBC_ASSET_TYPE,
										BLGR_UBC_FORMAT_VERSION, BLGR_UBC_FORMAT_VERSION, 2 ) )
		{
			common->Warning( "lightGridTranscode: strict verification failed (%s); aborting write", strictReader.GetLastError() );
			return;
		}

		scopedTempLightGridWorld_t verifyWorld;
		if( !verifyWorld.CloneLayoutFrom( world, false, false ) )
		{
			common->Warning( "lightGridTranscode: failed allocating verification world; aborting write" );
			return;
		}
		idFile_Memory memLoad( targetPath.c_str(),
							   reinterpret_cast<const char*>( mem.GetDataPtr() ),
							   ( int )mem.Length64() );
		memLoad.MakeReadOnly();
		if( !LoadUbcLightGridFromFile( &verifyWorld.world, &memLoad, targetPath.c_str() ) )
		{
			common->Warning( "lightGridTranscode: round-trip load verification failed; aborting write" );
			return;
		}
		if( !CompareWorldLightGrids( world, &verifyWorld.world, err ) )
		{
			common->Warning( "lightGridTranscode: round-trip parity mismatch (%s); aborting write", err.c_str() );
			return;
		}
	}

	const bool explicitOS = hasExplicitOut && IsExplicitOSPath( targetPath.c_str() );
	const bool durableSync = AtomicFileStage_IsToolMode();
	if( !WriteMemoryBufferAtomically( targetPath.c_str(), explicitOS, "fs_basepath", mem, durableSync, &err ) )
	{
		common->Warning( "lightGridTranscode: %s", err.c_str() );
		return;
	}

	// If transcoded directly onto a primary VFS .lightgrid, delete stale loose generated/*.blightgrid by OS path.
	if( hasExplicitOut && !explicitOS && !isDerivedCache && targetExt.Icmp( LGRID_FILE_EXT ) == 0 )
	{
		DeleteStaleLooseBlgrCaches( targetPath.c_str() );
	}

	int totalPts = 0;
	for( int a = 0; a < world->numPortalAreas; ++a )
	{
		totalPts += world->portalAreas[ a ].lightGrid.lightGridPoints.Num();
	}
	common->Printf( "lightGridTranscode: wrote %s (%lld bytes, %d areas, %d points, %d light sets, verified)\n",
					targetPath.c_str(), ( long long )mem.Length64(), world->numPortalAreas,
					totalPts, hasSets ? origSets.Num() : 0 );
}

/*
===============================================================================
	Console Command: lightSetsPack [outPath]
===============================================================================
*/

void R_LightSetsPack_f( const idCmdArgs& args )
{
	const idRenderWorldLocal* world = tr.primaryWorld;
	if( world == NULL || !R_LightSetsWorldHasSets( world ) )
	{
		common->Printf( "lightSetsPack: no light sets loaded on primaryWorld\n" );
		return;
	}

	idStrStatic< MAX_OSPATH > baseName = world->mapName;
	baseName.StripFileExtension();

	idStr defaultPath;
	R_LightSetsContainerFileName( defaultPath, baseName.c_str() );

	const bool hasExplicitOut = ( args.Argc() >= 2 && args.Argv( 1 )[ 0 ] != '\0' );
	const idStr targetPath = hasExplicitOut ? idStr( args.Argv( 1 ) ) : defaultPath;

	idFile_Memory mem( targetPath.c_str() );
	idStr err;
	if( !WriteUbcLightSetsToMemory( world, &mem, &err ) )
	{
		common->Warning( "lightSetsPack: build failed (%s)", err.c_str() );
		return;
	}

	// Verify round-trip in memory BEFORE committing to disk!
	int verifiedTerms = 0;
	{
		idFile_Memory memStrict( targetPath.c_str(),
								 reinterpret_cast<const char*>( mem.GetDataPtr() ),
								 ( int )mem.Length64() );
		memStrict.MakeReadOnly();
		idBinContainerReader strictReader;
		if( !strictReader.OpenFromFile( &memStrict, LSET_UBC_ASSET_TYPE,
										LSET_UBC_FORMAT_VERSION, LSET_UBC_FORMAT_VERSION, 2 ) )
		{
			common->Warning( "lightSetsPack: strict verification failed (%s); aborting write", strictReader.GetLastError() );
			return;
		}

		scopedTempLightGridWorld_t verifyWorld;
		if( !verifyWorld.CloneLayoutFrom( world, true, true ) )
		{
			common->Warning( "lightSetsPack: failed allocating verification world; aborting write" );
			return;
		}
		idFile_Memory memLoad( targetPath.c_str(),
							   reinterpret_cast<const char*>( mem.GetDataPtr() ),
							   ( int )mem.Length64() );
		memLoad.MakeReadOnly();
		if( !LoadUbcLightSetsFromFile( &verifyWorld.world, &memLoad, targetPath.c_str(), &verifiedTerms ) )
		{
			common->Warning( "lightSetsPack: round-trip load verification failed; aborting write" );
			return;
		}
		if( !CompareLightSetTermsAndGpu( world, &verifyWorld.world, err ) )
		{
			common->Warning( "lightSetsPack: round-trip parity mismatch (%s); aborting write", err.c_str() );
			return;
		}
	}

	const bool explicitOS = hasExplicitOut && IsExplicitOSPath( targetPath.c_str() );
	const bool durableSync = AtomicFileStage_IsToolMode();
	if( !WriteMemoryBufferAtomically( targetPath.c_str(), explicitOS, "fs_basepath", mem, durableSync, &err ) )
	{
		common->Warning( "lightSetsPack: %s", err.c_str() );
		return;
	}

	idList<lightSetMetaDesc_t> metaSets;
	bool wm = false;
	R_LightSetsExportMeta( world, metaSets, wm );
	common->Printf( "lightSetsPack: wrote %s (%lld bytes, %d sets, %d probe terms, verified)\n",
					targetPath.c_str(), ( long long )mem.Length64(), metaSets.Num(), verifiedTerms );
}

/*
===============================================================================
	Console Command: lightSetsVerify [lsetPath]
===============================================================================
*/

void R_LightSetsVerify_f( const idCmdArgs& args )
{
	const idRenderWorldLocal* world = tr.primaryWorld;
	if( world == NULL )
	{
		common->Printf( "lightSetsVerify: FAIL (no active primaryWorld)\n" );
		return;
	}

	int failures = 0;
	auto report = [&]( const char* label, bool ok, const char* detail = NULL )
	{
		if( !ok )
		{
			failures++;
		}
		if( detail != NULL && detail[ 0 ] != '\0' )
		{
			common->Printf( "  [%s] %s (%s)\n", ok ? "PASS" : "FAIL", label, detail );
		}
		else
		{
			common->Printf( "  [%s] %s\n", ok ? "PASS" : "FAIL", label );
		}
	};

	common->Printf( "=== lightSetsVerify (%s) ===\n", world->mapName.c_str() );

	const bool hasExplicitPath = ( args.Argc() >= 2 && args.Argv( 1 )[ 0 ] != '\0' );
	const char* lsetPath = hasExplicitPath ? args.Argv( 1 ) : NULL;

	if( !R_LightSetsWorldHasSets( world ) )
	{
		common->Printf( "  [SKIP] map '%s' has 0 light sets; running synthetic LSET v3 parity + fuzz suite\n", world->mapName.c_str() );
	}
	else
	{
		// 1. Load LSET v3 (from lsetPath or in-memory round-trip) and compare against loaded world terms + GPU buffers
		scopedTempLightGridWorld_t lsetWorld;
		idStr err;
		int lsetTerms = 0;
		bool lsetOk = lsetWorld.CloneLayoutFrom( world, true, true );
		if( !lsetOk )
		{
			err = "failed cloning world layout";
		}
		else if( hasExplicitPath )
		{
			idFile* rawFile = IsExplicitOSPath( lsetPath )
				? fileSystem->OpenExplicitFileRead( lsetPath )
				: fileSystem->OpenFileReadMemory( lsetPath );
			if( rawFile == NULL && !IsExplicitOSPath( lsetPath ) )
			{
				rawFile = fileSystem->OpenExplicitFileRead( lsetPath );
			}
			idFileLocal inFile( rawFile );
			if( inFile == NULL )
			{
				lsetOk = false;
				err.Format( "cannot open '%s'", lsetPath );
			}
			else
			{
				// Strict verifyMode = 2 check first
				idBinContainerReader strictReader;
				if( !strictReader.OpenFromFile( inFile, LSET_UBC_ASSET_TYPE,
												LSET_UBC_FORMAT_VERSION, LSET_UBC_FORMAT_VERSION, 2 ) )
				{
					lsetOk = false;
					err = strictReader.GetLastError();
				}
				else
				{
					idFile_Memory memCopy( lsetPath,
										   reinterpret_cast<const char*>( strictReader.GetSlab().Data() ),
										   ( int )strictReader.GetSlab().Size() );
					memCopy.MakeReadOnly();
					if( !LoadUbcLightSetsFromFile( &lsetWorld.world, &memCopy, lsetPath, &lsetTerms ) )
					{
						lsetOk = false;
						err = "LoadUbcLightSetsFromFile returned false";
					}
				}
			}
		}
		else
		{
			idFile_Memory mem( "lightsets_roundtrip.bin" );
			if( !WriteUbcLightSetsToMemory( world, &mem, &err ) )
			{
				lsetOk = false;
			}
			else
			{
				idFile_Memory memStrict( "lightsets_roundtrip.bin",
										 reinterpret_cast<const char*>( mem.GetDataPtr() ),
										 ( int )mem.Length64() );
				memStrict.MakeReadOnly();
				idBinContainerReader strictReader;
				if( !strictReader.OpenFromFile( &memStrict, LSET_UBC_ASSET_TYPE,
												LSET_UBC_FORMAT_VERSION, LSET_UBC_FORMAT_VERSION, 2 ) )
				{
					lsetOk = false;
					err = strictReader.GetLastError();
				}
				else
				{
					idFile_Memory memLoad( "lightsets_roundtrip.bin",
										   reinterpret_cast<const char*>( mem.GetDataPtr() ),
										   ( int )mem.Length64() );
					memLoad.MakeReadOnly();
					if( !LoadUbcLightSetsFromFile( &lsetWorld.world, &memLoad, "lightsets_roundtrip.bin", &lsetTerms ) )
					{
						lsetOk = false;
						err = "LoadUbcLightSetsFromFile returned false";
					}
				}
			}
		}

		if( lsetOk )
		{
			lsetOk = CompareLightSetTermsAndGpu( world, &lsetWorld.world, err );
		}

		uint32_t areasCrc = 0, tilesCrc = 0, termsCrc = 0;
		R_LightSetsExportGpuChecksums( &lsetWorld.world, areasCrc, tilesCrc, termsCrc );
		const idStr detail = lsetOk
			? idStr( va( "source=%s, terms=%d, tableCRC=0x%08x, gpuAreas=0x%08x, gpuTiles=0x%08x, gpuTerms=0x%08x",
						 hasExplicitPath ? lsetPath : "<in-memory>", lsetTerms,
						 R_LightSetsGetTableCRC( world ), areasCrc, tilesCrc, termsCrc ) )
			: err;
		report( "1. LSET v3 bit-exact term & GPU buffer parity vs loaded world", lsetOk, detail.c_str() );

		// 2. Compare LSET v3 against legacy env/<baseName>/area<N>_sets.bin files if present on disk
		idList<idList<lightSetTerm_t, TAG_RENDER>, TAG_RENDER> legacyAreaTerms;
		int legacyFiles = 0;
		int legacyTerms = 0;
		R_LightSetsLoadLegacyAreaTerms( world, legacyAreaTerms, legacyFiles, legacyTerms );
		if( legacyFiles > 0 )
		{
			scopedTempLightGridWorld_t legacyWorld;
			idStr legErr;
			bool legOk = lsetOk &&
						 legacyWorld.CloneLayoutFrom( world, true, true ) &&
						 R_LightSetsInstallAreaTerms( &legacyWorld.world, legacyAreaTerms ) &&
						 CompareLightSetTermsAndGpu( &legacyWorld.world, &lsetWorld.world, legErr );
			const idStr legDetail = legOk
				? idStr( va( "%d legacy area*_sets.bin files, %d terms matched bit-for-bit", legacyFiles, legacyTerms ) )
				: ( lsetOk ? legErr : idStr( "skipped due to step 1 failure" ) );
			report( "2. LSET v3 bit-exact parity vs legacy area<N>_sets.bin", legOk, legDetail.c_str() );
		}
		else
		{
			common->Printf( "  [INFO] No legacy area<N>_sets.bin files on disk; legacy cross-check skipped\n" );
		}
	}

	// 3. Malformed-buffer fuzz suite (>= 10 cases, zero crashes)
	{
		scopedTempLightGridWorld_t synthTemplate;
		std::vector<byte> synthValidBuf;
		const bool synthBuilt = BuildSyntheticLsetWorldAndBuffer( synthTemplate, synthValidBuf, false );

		auto tryLoadBuf = [&]( const std::vector<byte>& buf ) -> bool
		{
			scopedTempLightGridWorld_t tmp;
			if( !tmp.CloneLayoutFrom( &synthTemplate.world, true, true ) )
			{
				return true;
			}
			idFile_Memory mf( "lset_fuzz", reinterpret_cast<const char*>( buf.data() ), ( int )buf.size() );
			mf.MakeReadOnly();
			return LoadUbcLightSetsFromFile( &tmp.world, &mf, "lset_fuzz" );
		};

		const bool synthLoads = synthBuilt && tryLoadBuf( synthValidBuf );
		int fuzzTotal = 0;
		int fuzzPassed = 0;
		idStr firstFail;

		auto runFuzz = [&]( const char* name, const std::vector<byte>& mutated )
		{
			fuzzTotal++;
			if( !tryLoadBuf( mutated ) )
			{
				fuzzPassed++;
			}
			else if( firstFail.IsEmpty() )
			{
				firstFail.Format( "case '%s' unexpectedly accepted", name );
			}
		};

		if( synthLoads )
		{
			// F01: Truncated header
			{
				std::vector<byte> b( synthValidBuf.begin(), synthValidBuf.begin() + 32 );
				runFuzz( "truncated_header", b );
			}
			// F02: Bad magic
			{
				std::vector<byte> b = synthValidBuf;
				b[ 0 ] = 'X';
				runFuzz( "bad_magic", b );
			}
			// F03: Wrong formatVersion
			{
				std::vector<byte> b = synthValidBuf;
				ubcHeader_t h;
				std::memcpy( &h, b.data(), sizeof( h ) );
				h.formatVersion = 2u;
				std::memcpy( b.data(), &h, sizeof( h ) );
				RecomputeUbcCRCs( b );
				runFuzz( "wrong_version", b );
			}
			// F04: Wrong tableCRC
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, LSET_SEC_HEAD, sec ) )
				{
					lsetHead_t lh;
					std::memcpy( &lh, b.data() + ( size_t )sec.offset, sizeof( lh ) );
					lh.tableCRC ^= 0x1u;
					std::memcpy( b.data() + ( size_t )sec.offset, &lh, sizeof( lh ) );
					ubcHeader_t ch;
					std::memcpy( &ch, b.data(), sizeof( ch ) );
					ch.sourceCRC = lh.tableCRC;
					ch.contentHash64 = Lset_ComputeContentHash64( lh.numAreas, lh.numSets, lh.totalTerms, lh.tableCRC );
					std::memcpy( b.data(), &ch, sizeof( ch ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "wrong_tableCRC", b );
			}
			// F05: Unknown REQUIRED section
			{
				scopedTempLightGridWorld_t tmpW;
				std::vector<byte> b;
				if( BuildSyntheticLsetWorldAndBuffer( tmpW, b, true ) )
				{
					runFuzz( "unknown_required_section", b );
				}
			}
			// F06: Wrong numAreas
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, LSET_SEC_HEAD, sec ) )
				{
					lsetHead_t lh;
					std::memcpy( &lh, b.data() + ( size_t )sec.offset, sizeof( lh ) );
					lh.numAreas = 1u;
					std::memcpy( b.data() + ( size_t )sec.offset, &lh, sizeof( lh ) );
					ubcHeader_t ch;
					std::memcpy( &ch, b.data(), sizeof( ch ) );
					ch.contentHash64 = Lset_ComputeContentHash64( lh.numAreas, lh.numSets, lh.totalTerms, lh.tableCRC );
					std::memcpy( b.data(), &ch, sizeof( ch ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "wrong_numAreas", b );
			}
			// F07: Wrong numSets
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, LSET_SEC_HEAD, sec ) )
				{
					lsetHead_t lh;
					std::memcpy( &lh, b.data() + ( size_t )sec.offset, sizeof( lh ) );
					lh.numSets = 99u;
					std::memcpy( b.data() + ( size_t )sec.offset, &lh, sizeof( lh ) );
					ubcHeader_t ch;
					std::memcpy( &ch, b.data(), sizeof( ch ) );
					ch.contentHash64 = Lset_ComputeContentHash64( lh.numAreas, lh.numSets, lh.totalTerms, lh.tableCRC );
					std::memcpy( b.data(), &ch, sizeof( ch ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "wrong_numSets", b );
			}
			// F08: Non-contiguous ADIX
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, LSET_SEC_ADIX, sec ) )
				{
					lsetDiskAreaIndex_t ai;
					std::memcpy( &ai, b.data() + ( size_t )sec.offset, sizeof( ai ) );
					ai.firstTerm = 1u;
					std::memcpy( b.data() + ( size_t )sec.offset, &ai, sizeof( ai ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "non_contiguous_adix", b );
			}
			// F09: OOB probe
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, LSET_SEC_TERM, sec ) )
				{
					lsetDiskTerm_t dt;
					std::memcpy( &dt, b.data() + ( size_t )sec.offset, sizeof( dt ) );
					dt.probe = 999;
					std::memcpy( b.data() + ( size_t )sec.offset, &dt, sizeof( dt ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "oob_probe", b );
			}
			// F10: OOB set
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, LSET_SEC_TERM, sec ) )
				{
					lsetDiskTerm_t dt;
					std::memcpy( &dt, b.data() + ( size_t )sec.offset, sizeof( dt ) );
					dt.set = 99;
					std::memcpy( b.data() + ( size_t )sec.offset, &dt, sizeof( dt ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "oob_set", b );
			}
			// F11: Inf half-float 0x7C00
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, LSET_SEC_TERM, sec ) )
				{
					lsetDiskTerm_t dt;
					std::memcpy( &dt, b.data() + ( size_t )sec.offset, sizeof( dt ) );
					dt.sh[ 0 ] = 0x7C00u;
					std::memcpy( b.data() + ( size_t )sec.offset, &dt, sizeof( dt ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "inf_half_float", b );
			}
			// F12: NaN half-float 0x7E00
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, LSET_SEC_TERM, sec ) )
				{
					lsetDiskTerm_t dt;
					std::memcpy( &dt, b.data() + ( size_t )sec.offset, sizeof( dt ) );
					dt.sh[ 7 ] = 0x7E00u;
					std::memcpy( b.data() + ( size_t )sec.offset, &dt, sizeof( dt ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "nan_half_float", b );
			}
			// F13: Non-zero pad0 in TERM
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, LSET_SEC_TERM, sec ) )
				{
					lsetDiskTerm_t dt;
					std::memcpy( &dt, b.data() + ( size_t )sec.offset, sizeof( dt ) );
					dt.pad0 = 1u;
					std::memcpy( b.data() + ( size_t )sec.offset, &dt, sizeof( dt ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "nonzero_term_pad0", b );
			}
			// F14: Non-zero HEAD reserved
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, LSET_SEC_HEAD, sec ) )
				{
					lsetHead_t lh;
					std::memcpy( &lh, b.data() + ( size_t )sec.offset, sizeof( lh ) );
					lh.reserved[ 0 ] = 1u;
					std::memcpy( b.data() + ( size_t )sec.offset, &lh, sizeof( lh ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "nonzero_head_reserved", b );
			}
			// F15: Non-zero ADIX reserved
			{
				std::vector<byte> b = synthValidBuf;
				ubcSectionEntry_t sec;
				if( FindRawUbcSection( b, LSET_SEC_ADIX, sec ) )
				{
					lsetDiskAreaIndex_t ai;
					std::memcpy( &ai, b.data() + ( size_t )sec.offset, sizeof( ai ) );
					ai.reserved = 1u;
					std::memcpy( b.data() + ( size_t )sec.offset, &ai, sizeof( ai ) );
					RecomputeUbcCRCs( b );
				}
				runFuzz( "nonzero_adix_reserved", b );
			}
		}

		const bool fuzzOk = synthLoads && ( fuzzPassed == fuzzTotal ) && ( fuzzTotal >= 10 );
		idStr detail;
		if( !fuzzOk )
		{
			detail.Format( "synthLoads=%d passed=%d/%d %s", synthLoads ? 1 : 0, fuzzPassed, fuzzTotal, firstFail.c_str() );
		}
		report( va( "3. Malformed-buffer fuzz suite (%d/%d rejected cleanly)", fuzzPassed, fuzzTotal ),
				fuzzOk, fuzzOk ? NULL : detail.c_str() );
	}

	if( failures == 0 )
	{
		common->Printf( "lightSetsVerify: PASS\n" );
	}
	else
	{
		common->Printf( "lightSetsVerify: FAIL (%d failures)\n", failures );
	}
}
