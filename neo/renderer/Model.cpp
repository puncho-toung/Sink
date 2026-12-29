/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2016 Kot in Action Creative Artel
Copyright (C) 2012-2024 Robert Beckebans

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

#include "precompiled.h"
#pragma hdrstop


#include "RenderCommon.h"
#include "Model_local.h"

idCVar idRenderModelStatic::r_mergeModelSurfaces( "r_mergeModelSurfaces", "1", CVAR_BOOL | CVAR_RENDERER, "combine model surfaces with the same material" );
idCVar idRenderModelStatic::r_slopVertex( "r_slopVertex", "0.01", CVAR_RENDERER, "merge xyz coordinates this far apart" );
idCVar idRenderModelStatic::r_slopTexCoord( "r_slopTexCoord", "0.001", CVAR_RENDERER, "merge texture coordinates this far apart" );
idCVar idRenderModelStatic::r_slopNormal( "r_slopNormal", "0.02", CVAR_RENDERER, "merge normals that dot less than this" );

static const byte BRM_VERSION_BFG = 108;
static const byte BRM_VERSION_MOC_DATA = 110;
//puncho - F-PIXEL-ORBS: a cache written before the glTF fill carries garbage vertex colours; 111 rejects it so it rebuilds from source
static const byte BRM_VERSION_GLTF_FILL = 111;
// WP-G1: srfTriangles_t::isAutoChunked is serialized; older caches are rejected and rebuilt from source
static const byte BRM_VERSION_AUTO_CHUNK = 112;
static const byte BRM_VERSION = BRM_VERSION_AUTO_CHUNK;

static const unsigned int BRM_MAGIC_BFG = ( 'B' << 24 ) | ( 'R' << 16 ) | ( 'M' << 8 ) | BRM_VERSION_BFG;
static const unsigned int BRM_MAGIC_MOC_DATA = ( 'B' << 24 ) | ( 'R' << 16 ) | ( 'M' << 8 ) | BRM_VERSION_MOC_DATA;
static const unsigned int BRM_MAGIC_GLTF_FILL = ( 'B' << 24 ) | ( 'R' << 16 ) | ( 'M' << 8 ) | BRM_VERSION_GLTF_FILL;
static const unsigned int BRM_MAGIC = ( 'B' << 24 ) | ( 'R' << 16 ) | ( 'M' << 8 ) | BRM_VERSION;

/*
===============================================================================
	WP-BC3 Shared UBC1 Model Helpers ('BRMS' v113, 'BMD5' v108, 'BGLB' v111)
===============================================================================
*/

static ID_INLINE uint32_t UbcPadAlignElems( uint32_t count, uint32_t alignElems ) noexcept
{
	if( count == 0u || alignElems <= 1u )
	{
		return count;
	}
	return ( count + alignElems - 1u ) & ~( alignElems - 1u );
}

bool R_ValidateUbcStringOffset( const byte* strs, uint64_t strsSize, uint32_t offset, uint32_t maxLen ) noexcept
{
	if( strs == NULL || strsSize == 0ULL || ( uint64_t )offset >= strsSize )
	{
		return false;
	}
	const uint64_t avail = strsSize - ( uint64_t )offset;
	const uint64_t limit = ( avail < ( uint64_t )maxLen + 1ULL ) ? avail : ( ( uint64_t )maxLen + 1ULL );
	return memchr( strs + offset, '\0', ( size_t )limit ) != NULL;
}

bool R_AllFiniteFloats( const float* vals, int count ) noexcept
{
	for( int i = 0; i < count; ++i )
	{
		if( !std::isfinite( vals[i] ) )
		{
			return false;
		}
	}
	return true;
}

bool R_AllZeroUbcBytes( const byte* ptr, size_t len ) noexcept
{
	for( size_t i = 0; i < len; ++i )
	{
		if( ptr[i] != 0u )
		{
			return false;
		}
	}
	return true;
}

bool R_WriteUbcMemoryToFile( const idFile_Memory& memFile, idFile* outFile )
{
	if( outFile == NULL )
	{
		return false;
	}
	const int64 totalLen = memFile.Length64();
	if( totalLen < 0 )
	{
		return false;
	}
	if( totalLen == 0 )
	{
		return true;
	}
	const byte* ptr = reinterpret_cast<const byte*>( memFile.GetDataPtr() );
	if( ptr == NULL )
	{
		return false;
	}
	int64 rem = totalLen;
	while( rem > 0 )
	{
		const int chunk = ( rem > ( int64 )0x40000000 ) ? ( int )0x40000000 : ( int )rem;
		if( outFile->Write( ptr, chunk ) != chunk )
		{
			return false;
		}
		ptr += chunk;
		rem -= chunk;
	}
	return true;
}

bool R_CheckLegacyModelFallbackAllowed( const char* sourceName, const char* cacheFileName, ID_TIME_T sourceTimeStamp )
{
	if( fileSystem == NULL || fileSystem->InProductionMode() )
	{
		return true;
	}
	const int sourceLayer = ( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP && sourceName != NULL && sourceName[0] != '\0' )
		? fileSystem->GetFileLayer( sourceName )
		: -1;
	if( sourceLayer < 0 )
	{
		return true;
	}
	const int cacheLayer = ( cacheFileName != NULL && cacheFileName[0] != '\0' )
		? fileSystem->GetFileLayer( cacheFileName )
		: -1;
	const bool inPack = ( cacheLayer >= 0 ) && FS_LayerPackHoldsFile( cacheFileName, cacheLayer );
	const bool resourcePriority = ( cvarSystem != NULL && cvarSystem->GetCVarInteger( "fs_resourceLoadPriority" ) == 1 );
	return ( inPack && resourcePriority && sourceLayer <= cacheLayer );
}

bool R_PrepareModelSurfacesUBC( const idList<modelSurface_t, TAG_MODEL>& surfaces,
								ubcStringPoolBuilder_t& strs,
								idList<ubcModelSurfaceDesc_t, TAG_TEMP>& outDescs,
								ubcModelSurfacesPlan_t& outPlan )
{
	outPlan = ubcModelSurfacesPlan_t{};
	const int numSurfaces = surfaces.Num();
	outDescs.SetGranularity( 1 );
	outDescs.SetNum( numSurfaces );

	for( int i = 0; i < numSurfaces; ++i )
	{
		ubcModelSurfaceDesc_t& d = outDescs[i];
		memset( &d, 0, sizeof( d ) );
		const modelSurface_t& surf = surfaces[i];
		d.id = surf.id;
		const char* shaderName = ( surf.shader != NULL && surf.shader->GetName() != NULL ) ? surf.shader->GetName() : "";
		d.shaderStrOff = strs.Add( shaderName );

		if( surf.geometry == NULL )
		{
			continue;
		}

		const srfTriangles_t& tri = *surf.geometry;
		if( tri.numVerts < 0 || tri.numIndexes < 0 || ( tri.numIndexes % 3 ) != 0 ||
			tri.numMirroredVerts < 0 || tri.numDupVerts < 0 )
		{
			return false;
		}

		uint32_t flags = UBC_SURF_FLAG_HAS_GEOMETRY;
		if( tri.generateNormals )		{ flags |= UBC_SURF_FLAG_GENERATE_NORMALS; }
		if( tri.tangentsCalculated )	{ flags |= UBC_SURF_FLAG_TANGENTS_CALCULATED; }
		if( tri.perfectHull )			{ flags |= UBC_SURF_FLAG_PERFECT_HULL; }
		if( tri.isAutoChunked )			{ flags |= UBC_SURF_FLAG_IS_AUTO_CHUNKED; }

		d.bounds[0] = tri.bounds[0][0];
		d.bounds[1] = tri.bounds[0][1];
		d.bounds[2] = tri.bounds[0][2];
		d.bounds[3] = tri.bounds[1][0];
		d.bounds[4] = tri.bounds[1][1];
		d.bounds[5] = tri.bounds[1][2];

		d.numVerts = ( uint32_t )tri.numVerts;
		d.firstVert = outPlan.totalVerts;
		if( tri.numVerts > 0 && tri.verts != NULL )
		{
			if( d.numVerts > UINT32_MAX - outPlan.totalVerts ) { return false; }
			flags |= UBC_SURF_FLAG_HAS_VERTS;
			outPlan.totalVerts += d.numVerts;
		}

		d.numIndexes = ( uint32_t )tri.numIndexes;
		d.firstIndex = outPlan.totalIndexes;
		if( tri.numIndexes > 0 && tri.indexes != NULL )
		{
			const uint32_t paddedIdx = UbcPadAlignElems( d.numIndexes, UBC_MODEL_TRI_IDX_ALIGN_ELEMS );
			if( paddedIdx > UINT32_MAX - outPlan.totalIndexes ) { return false; }
			outPlan.totalIndexes += paddedIdx;
		}
		else if( tri.numIndexes > 0 )
		{
			return false;
		}

		d.firstSilIndex = outPlan.totalSilIndexes;
		if( tri.numIndexes > 0 && tri.silIndexes != NULL )
		{
			const uint32_t paddedSil = UbcPadAlignElems( d.numIndexes, UBC_MODEL_TRI_IDX_ALIGN_ELEMS );
			if( paddedSil > UINT32_MAX - outPlan.totalSilIndexes ) { return false; }
			flags |= UBC_SURF_FLAG_HAS_SIL_INDEXES;
			outPlan.totalSilIndexes += paddedSil;
		}

		d.numMirroredVerts = ( tri.numMirroredVerts > 0 && tri.mirroredVerts != NULL ) ? ( uint32_t )tri.numMirroredVerts : 0u;
		d.firstMirroredVert = outPlan.totalMirroredVerts;
		if( d.numMirroredVerts > UINT32_MAX - outPlan.totalMirroredVerts ) { return false; }
		outPlan.totalMirroredVerts += d.numMirroredVerts;

		d.numDupVerts = ( tri.numDupVerts > 0 && tri.dupVerts != NULL ) ? ( uint32_t )tri.numDupVerts : 0u;
		d.firstDupVert = outPlan.totalDupVerts;
		if( d.numDupVerts > ( UINT32_MAX / 2u ) - outPlan.totalDupVerts ) { return false; }
		outPlan.totalDupVerts += d.numDupVerts;

		d.firstDomTri = outPlan.totalDomTris;
		if( tri.dominantTris != NULL && tri.numVerts > 0 )
		{
			if( d.numVerts > UINT32_MAX - outPlan.totalDomTris ) { return false; }
			flags |= UBC_SURF_FLAG_HAS_DOMINANT_TRIS;
			outPlan.totalDomTris += d.numVerts;
		}

		d.firstMocVert = outPlan.totalMocVerts;
		d.firstMocIndex = outPlan.totalMocIndexes;
		if( tri.mocVerts != NULL && tri.mocIndexes != NULL && tri.numVerts > 0 && tri.numIndexes > 0 )
		{
			const uint32_t paddedMocIdx = UbcPadAlignElems( d.numIndexes, UBC_MODEL_MOC_IDX_ALIGN_ELEMS );
			if( d.numVerts > UINT32_MAX - outPlan.totalMocVerts ||
				paddedMocIdx > UINT32_MAX - outPlan.totalMocIndexes )
			{
				return false;
			}
			flags |= UBC_SURF_FLAG_HAS_MOC;
			d.numMocVerts = d.numVerts;
			d.numMocIndexes = d.numIndexes;
			outPlan.totalMocVerts += d.numMocVerts;
			outPlan.totalMocIndexes += paddedMocIdx;
		}

		d.triFlags = flags;
	}

	uint16_t secCount = 3u; // SURF, VERT, INDX
	if( outPlan.totalSilIndexes > 0u )		{ secCount++; }
	if( outPlan.totalMirroredVerts > 0u )	{ secCount++; }
	if( outPlan.totalDupVerts > 0u )		{ secCount++; }
	if( outPlan.totalDomTris > 0u )			{ secCount++; }
	if( outPlan.totalMocVerts > 0u )		{ secCount += 2u; } // MOCV + MOCI
	outPlan.numSections = secCount;

	outPlan.estimatedPayloadBytes =
		( size_t )numSurfaces * sizeof( ubcModelSurfaceDesc_t ) +
		( size_t )outPlan.totalVerts * sizeof( idDrawVert ) +
		( size_t )outPlan.totalIndexes * sizeof( triIndex_t ) +
		( size_t )outPlan.totalSilIndexes * sizeof( triIndex_t ) +
		( size_t )outPlan.totalMirroredVerts * sizeof( int32_t ) +
		( size_t )outPlan.totalDupVerts * 2u * sizeof( int32_t ) +
		( size_t )outPlan.totalDomTris * sizeof( dominantTri_t ) +
		( size_t )outPlan.totalMocVerts * sizeof( idVec4 ) +
		( size_t )outPlan.totalMocIndexes * sizeof( uint32_t ) +
		1024u;
	return true;
}

bool R_WriteModelSurfacesUBC( idBinContainerWriter& writer,
							  const idList<modelSurface_t, TAG_MODEL>& surfaces,
							  const idList<ubcModelSurfaceDesc_t, TAG_TEMP>& descs,
							  const ubcModelSurfacesPlan_t& plan )
{
	static const byte kZeroPad[ 16 ] = {};
	const uint16_t kMeta = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
	const uint16_t kBulk = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED | UBC_SEC_FLAG_BULK_MEDIA;
	const uint16_t kBulk64 = kBulk | UBC_SEC_FLAG_ALIGN_64;
	const uint16_t kOptBulk = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_BULK_MEDIA;

	const int numSurfaces = surfaces.Num();
	if( !writer.WriteSection( "SURF", ( numSurfaces > 0 ) ? descs.Ptr() : NULL,
							  ( uint64_t )numSurfaces * sizeof( ubcModelSurfaceDesc_t ),
							  1, kMeta, ( uint32_t )numSurfaces ) )
	{
		return false;
	}

	if( !writer.BeginSection( "VERT", 1, kBulk64, plan.totalVerts ) )
	{
		return false;
	}
	for( int i = 0; i < numSurfaces; ++i )
	{
		if( ( descs[i].triFlags & UBC_SURF_FLAG_HAS_VERTS ) != 0u && descs[i].numVerts > 0u )
		{
			if( !writer.WriteSectionBytes( surfaces[i].geometry->verts, ( uint64_t )descs[i].numVerts * sizeof( idDrawVert ) ) )
			{
				return false;
			}
		}
	}
	if( !writer.EndSection() )
	{
		return false;
	}

	if( !writer.BeginSection( "INDX", 1, kBulk, plan.totalIndexes ) )
	{
		return false;
	}
	for( int i = 0; i < numSurfaces; ++i )
	{
		if( descs[i].numIndexes > 0u )
		{
			if( !writer.WriteSectionBytes( surfaces[i].geometry->indexes, ( uint64_t )descs[i].numIndexes * sizeof( triIndex_t ) ) )
			{
				return false;
			}
			const uint32_t padded = UbcPadAlignElems( descs[i].numIndexes, UBC_MODEL_TRI_IDX_ALIGN_ELEMS );
			if( padded > descs[i].numIndexes )
			{
				if( !writer.WriteSectionBytes( kZeroPad, ( uint64_t )( padded - descs[i].numIndexes ) * sizeof( triIndex_t ) ) )
				{
					return false;
				}
			}
		}
	}
	if( !writer.EndSection() )
	{
		return false;
	}

	if( plan.totalSilIndexes > 0u )
	{
		if( !writer.BeginSection( "SILX", 1, kBulk, plan.totalSilIndexes ) )
		{
			return false;
		}
		for( int i = 0; i < numSurfaces; ++i )
		{
			if( ( descs[i].triFlags & UBC_SURF_FLAG_HAS_SIL_INDEXES ) != 0u && descs[i].numIndexes > 0u )
			{
				if( !writer.WriteSectionBytes( surfaces[i].geometry->silIndexes, ( uint64_t )descs[i].numIndexes * sizeof( triIndex_t ) ) )
				{
					return false;
				}
				const uint32_t padded = UbcPadAlignElems( descs[i].numIndexes, UBC_MODEL_TRI_IDX_ALIGN_ELEMS );
				if( padded > descs[i].numIndexes )
				{
					if( !writer.WriteSectionBytes( kZeroPad, ( uint64_t )( padded - descs[i].numIndexes ) * sizeof( triIndex_t ) ) )
					{
						return false;
					}
				}
			}
		}
		if( !writer.EndSection() )
		{
			return false;
		}
	}

	if( plan.totalMirroredVerts > 0u )
	{
		if( !writer.BeginSection( "MIRV", 1, kBulk, plan.totalMirroredVerts ) )
		{
			return false;
		}
		for( int i = 0; i < numSurfaces; ++i )
		{
			if( descs[i].numMirroredVerts > 0u )
			{
				static_assert( sizeof( int ) == sizeof( int32_t ) );
				if( !writer.WriteSectionBytes( surfaces[i].geometry->mirroredVerts, ( uint64_t )descs[i].numMirroredVerts * sizeof( int32_t ) ) )
				{
					return false;
				}
			}
		}
		if( !writer.EndSection() )
		{
			return false;
		}
	}

	if( plan.totalDupVerts > 0u )
	{
		if( !writer.BeginSection( "DUPV", 1, kBulk, plan.totalDupVerts * 2u ) )
		{
			return false;
		}
		for( int i = 0; i < numSurfaces; ++i )
		{
			if( descs[i].numDupVerts > 0u )
			{
				static_assert( sizeof( int ) == sizeof( int32_t ) );
				if( !writer.WriteSectionBytes( surfaces[i].geometry->dupVerts, ( uint64_t )descs[i].numDupVerts * 2ULL * sizeof( int32_t ) ) )
				{
					return false;
				}
			}
		}
		if( !writer.EndSection() )
		{
			return false;
		}
	}

	if( plan.totalDomTris > 0u )
	{
		if( !writer.BeginSection( "DTRI", 1, kBulk, plan.totalDomTris ) )
		{
			return false;
		}
		for( int i = 0; i < numSurfaces; ++i )
		{
			if( ( descs[i].triFlags & UBC_SURF_FLAG_HAS_DOMINANT_TRIS ) != 0u && descs[i].numVerts > 0u )
			{
				static_assert( sizeof( dominantTri_t ) == 16 );
				if( !writer.WriteSectionBytes( surfaces[i].geometry->dominantTris, ( uint64_t )descs[i].numVerts * sizeof( dominantTri_t ) ) )
				{
					return false;
				}
			}
		}
		if( !writer.EndSection() )
		{
			return false;
		}
	}

	if( plan.totalMocVerts > 0u )
	{
		if( !writer.BeginSection( "MOCV", 1, kOptBulk, plan.totalMocVerts ) )
		{
			return false;
		}
		for( int i = 0; i < numSurfaces; ++i )
		{
			if( ( descs[i].triFlags & UBC_SURF_FLAG_HAS_MOC ) != 0u && descs[i].numMocVerts > 0u )
			{
				if( !writer.WriteSectionBytes( surfaces[i].geometry->mocVerts, ( uint64_t )descs[i].numMocVerts * sizeof( idVec4 ) ) )
				{
					return false;
				}
			}
		}
		if( !writer.EndSection() )
		{
			return false;
		}

		if( !writer.BeginSection( "MOCI", 1, kOptBulk, plan.totalMocIndexes ) )
		{
			return false;
		}
		for( int i = 0; i < numSurfaces; ++i )
		{
			if( ( descs[i].triFlags & UBC_SURF_FLAG_HAS_MOC ) != 0u && descs[i].numMocIndexes > 0u )
			{
				static_assert( sizeof( unsigned int ) == sizeof( uint32_t ) );
				if( !writer.WriteSectionBytes( surfaces[i].geometry->mocIndexes, ( uint64_t )descs[i].numMocIndexes * sizeof( uint32_t ) ) )
				{
					return false;
				}
				const uint32_t padded = UbcPadAlignElems( descs[i].numMocIndexes, UBC_MODEL_MOC_IDX_ALIGN_ELEMS );
				if( padded > descs[i].numMocIndexes )
				{
					if( !writer.WriteSectionBytes( kZeroPad, ( uint64_t )( padded - descs[i].numMocIndexes ) * sizeof( uint32_t ) ) )
					{
						return false;
					}
				}
			}
		}
		if( !writer.EndSection() )
		{
			return false;
		}
	}

	return true;
}

bool R_ValidateModelSurfacesUBC( const idBinContainerReader& reader,
								 uint32_t expectedNumSurfaces,
								 ubcModelSurfacesView_t& outView,
								 idStr* outErr )
{
	outView = ubcModelSurfacesView_t{};
	auto fail = [&]( const char* msg ) -> bool
	{
		if( outErr != NULL )
		{
			*outErr = msg;
		}
		return false;
	};

	const uint32_t MAX_SURFACES = 1u << 16;
	const uint32_t MAX_VERTS = 1u << 24;
	const uint32_t MAX_INDEXES = 1u << 26;

	if( expectedNumSurfaces > MAX_SURFACES )
	{
		return fail( "surface count exceeds safety cap" );
	}

	const int strsIdx = reader.FindSection( "STRS" );
	const int surfIdx = reader.FindSection( "SURF" );
	const int vertIdx = reader.FindSection( "VERT" );
	const int indxIdx = reader.FindSection( "INDX" );
	if( strsIdx < 0 || surfIdx < 0 || vertIdx < 0 || indxIdx < 0 )
	{
		return fail( "missing required STRS/SURF/VERT/INDX section" );
	}

	uint64_t strsSize = 0, surfSize = 0, vertSize = 0, indxSize = 0;
	const byte* strsPtr = reader.GetSectionPtr( strsIdx, &strsSize );
	const byte* surfPtr = reader.GetSectionPtr( surfIdx, &surfSize );
	const byte* vertPtr = reader.GetSectionPtr( vertIdx, &vertSize );
	const byte* indxPtr = reader.GetSectionPtr( indxIdx, &indxSize );

	if( strsPtr == NULL || strsSize == 0ULL || strsPtr[0] != 0u )
	{
		return fail( "invalid STRS pool (must begin with NUL byte)" );
	}

	const ubcSectionEntry_t& surfSec = reader.GetSection( surfIdx );
	const ubcSectionEntry_t& vertSec = reader.GetSection( vertIdx );
	const ubcSectionEntry_t& indxSec = reader.GetSection( indxIdx );

	if( surfSec.elemCount != expectedNumSurfaces ||
		surfSize != ( uint64_t )expectedNumSurfaces * sizeof( ubcModelSurfaceDesc_t ) ||
		( expectedNumSurfaces > 0u && ( reinterpret_cast<uintptr_t>( surfPtr ) % alignof( ubcModelSurfaceDesc_t ) ) != 0u ) )
	{
		return fail( "SURF section size, elemCount, or alignment mismatch" );
	}
	if( vertSize != ( uint64_t )vertSec.elemCount * sizeof( idDrawVert ) ||
		( vertSec.elemCount > 0u && ( reinterpret_cast<uintptr_t>( vertPtr ) % 16u ) != 0u ) )
	{
		return fail( "VERT section size, elemCount, or alignment mismatch" );
	}
	if( indxSize != ( uint64_t )indxSec.elemCount * sizeof( triIndex_t ) ||
		( indxSec.elemCount > 0u && ( reinterpret_cast<uintptr_t>( indxPtr ) % 16u ) != 0u ) )
	{
		return fail( "INDX section size, elemCount, or alignment mismatch" );
	}

	outView.numSurfaces = expectedNumSurfaces;
	outView.strsOff = reader.GetSection( strsIdx ).offset;
	outView.strsSize = strsSize;
	outView.surfOff = surfSec.offset;
	outView.vertOff = vertSec.offset;
	outView.totalVerts = vertSec.elemCount;
	outView.indxOff = indxSec.offset;
	outView.totalIndexes = indxSec.elemCount;

	const triIndex_t* diskIndx = ( outView.totalIndexes > 0u ) ? reinterpret_cast<const triIndex_t*>( indxPtr ) : NULL;

	// Optional sections
	const triIndex_t* diskSilx = NULL;
	const int silxIdx = reader.FindSection( "SILX" );
	if( silxIdx >= 0 )
	{
		uint64_t silxSize = 0;
		const byte* silxPtr = reader.GetSectionPtr( silxIdx, &silxSize );
		const ubcSectionEntry_t& sec = reader.GetSection( silxIdx );
		if( silxSize != ( uint64_t )sec.elemCount * sizeof( triIndex_t ) ||
			( sec.elemCount > 0u && ( reinterpret_cast<uintptr_t>( silxPtr ) % 16u ) != 0u ) )
		{
			return fail( "SILX section size, elemCount, or alignment mismatch" );
		}
		outView.hasSilx = true;
		outView.silxOff = sec.offset;
		outView.totalSilIndexes = sec.elemCount;
		diskSilx = ( sec.elemCount > 0u ) ? reinterpret_cast<const triIndex_t*>( silxPtr ) : NULL;
	}

	const int32_t* diskMirv = NULL;
	const int mirvIdx = reader.FindSection( "MIRV" );
	if( mirvIdx >= 0 )
	{
		uint64_t mirvSize = 0;
		const byte* mirvPtr = reader.GetSectionPtr( mirvIdx, &mirvSize );
		const ubcSectionEntry_t& sec = reader.GetSection( mirvIdx );
		if( mirvSize != ( uint64_t )sec.elemCount * sizeof( int32_t ) ||
			( sec.elemCount > 0u && ( reinterpret_cast<uintptr_t>( mirvPtr ) % alignof( int32_t ) ) != 0u ) )
		{
			return fail( "MIRV section size, elemCount, or alignment mismatch" );
		}
		outView.hasMirv = true;
		outView.mirvOff = sec.offset;
		outView.totalMirroredVerts = sec.elemCount;
		diskMirv = ( sec.elemCount > 0u ) ? reinterpret_cast<const int32_t*>( mirvPtr ) : NULL;
	}

	const int32_t* diskDupv = NULL;
	const int dupvIdx = reader.FindSection( "DUPV" );
	if( dupvIdx >= 0 )
	{
		uint64_t dupvSize = 0;
		const byte* dupvPtr = reader.GetSectionPtr( dupvIdx, &dupvSize );
		const ubcSectionEntry_t& sec = reader.GetSection( dupvIdx );
		if( ( sec.elemCount % 2u ) != 0u ||
			dupvSize != ( uint64_t )sec.elemCount * sizeof( int32_t ) ||
			( sec.elemCount > 0u && ( reinterpret_cast<uintptr_t>( dupvPtr ) % alignof( int32_t ) ) != 0u ) )
		{
			return fail( "DUPV section size, elemCount, or alignment mismatch" );
		}
		outView.hasDupv = true;
		outView.dupvOff = sec.offset;
		outView.totalDupVerts = sec.elemCount / 2u;
		diskDupv = ( sec.elemCount > 0u ) ? reinterpret_cast<const int32_t*>( dupvPtr ) : NULL;
	}

	const dominantTri_t* diskDtri = NULL;
	const int dtriIdx = reader.FindSection( "DTRI" );
	if( dtriIdx >= 0 )
	{
		uint64_t dtriSize = 0;
		const byte* dtriPtr = reader.GetSectionPtr( dtriIdx, &dtriSize );
		const ubcSectionEntry_t& sec = reader.GetSection( dtriIdx );
		if( dtriSize != ( uint64_t )sec.elemCount * sizeof( dominantTri_t ) ||
			( sec.elemCount > 0u && ( reinterpret_cast<uintptr_t>( dtriPtr ) % alignof( dominantTri_t ) ) != 0u ) )
		{
			return fail( "DTRI section size, elemCount, or alignment mismatch" );
		}
		outView.hasDtri = true;
		outView.dtriOff = sec.offset;
		outView.totalDomTris = sec.elemCount;
		diskDtri = ( sec.elemCount > 0u ) ? reinterpret_cast<const dominantTri_t*>( dtriPtr ) : NULL;
	}

	const uint32_t* diskMoci = NULL;
	const int mocvIdx = reader.FindSection( "MOCV" );
	const int mociIdx = reader.FindSection( "MOCI" );
	if( ( mocvIdx >= 0 ) != ( mociIdx >= 0 ) )
	{
		return fail( "MOCV/MOCI section pair mismatch" );
	}
	if( mocvIdx >= 0 )
	{
		uint64_t mocvSize = 0, mociSize = 0;
		const byte* mocvPtr = reader.GetSectionPtr( mocvIdx, &mocvSize );
		const byte* mociPtr = reader.GetSectionPtr( mociIdx, &mociSize );
		const ubcSectionEntry_t& vSec = reader.GetSection( mocvIdx );
		const ubcSectionEntry_t& iSec = reader.GetSection( mociIdx );
		if( mocvSize != ( uint64_t )vSec.elemCount * sizeof( idVec4 ) ||
			mociSize != ( uint64_t )iSec.elemCount * sizeof( uint32_t ) ||
			( vSec.elemCount > 0u && ( reinterpret_cast<uintptr_t>( mocvPtr ) % 16u ) != 0u ) ||
			( iSec.elemCount > 0u && ( reinterpret_cast<uintptr_t>( mociPtr ) % 16u ) != 0u ) )
		{
			return fail( "MOCV/MOCI section size, elemCount, or alignment mismatch" );
		}
		outView.hasMocv = true;
		outView.mocvOff = vSec.offset;
		outView.totalMocVerts = vSec.elemCount;
		outView.hasMoci = true;
		outView.mociOff = iSec.offset;
		outView.totalMocIndexes = iSec.elemCount;
		diskMoci = ( iSec.elemCount > 0u ) ? reinterpret_cast<const uint32_t*>( mociPtr ) : NULL;
	}

	const ubcModelSurfaceDesc_t* descs = ( expectedNumSurfaces > 0u )
		? reinterpret_cast<const ubcModelSurfaceDesc_t*>( surfPtr )
		: NULL;

	uint32_t runVert = 0u, runIdx = 0u, runSil = 0u;
	uint32_t runMir = 0u, runDup = 0u, runDom = 0u;
	uint32_t runMocV = 0u, runMocI = 0u;

	for( uint32_t i = 0u; i < expectedNumSurfaces; ++i )
	{
		const ubcModelSurfaceDesc_t& d = descs[i];
		if( d.reserved != 0u || ( d.triFlags & ~UBC_SURF_KNOWN_FLAGS ) != 0u )
		{
			return fail( "SURF descriptor has non-zero reserved or unknown triFlags" );
		}
		if( !R_ValidateUbcStringOffset( strsPtr, strsSize, d.shaderStrOff, 1024u ) )
		{
			return fail( "SURF shader string offset out of range or unterminated" );
		}

		if( ( d.triFlags & UBC_SURF_FLAG_HAS_GEOMETRY ) == 0u )
		{
			if( d.triFlags != 0u || d.numVerts != 0u || d.numIndexes != 0u ||
				d.numMirroredVerts != 0u || d.numDupVerts != 0u ||
				d.numMocVerts != 0u || d.numMocIndexes != 0u )
			{
				return fail( "non-geometry SURF has non-zero counts or flags" );
			}
			continue;
		}

		if( !R_AllFiniteFloats( d.bounds, 6 ) )
		{
			return fail( "SURF bounds contain NaN/Inf" );
		}
		if( d.numVerts > MAX_VERTS || d.numIndexes > MAX_INDEXES || ( d.numIndexes % 3u ) != 0u )
		{
			return fail( "SURF vertex/index count out of range" );
		}

		const bool hasVerts = ( d.triFlags & UBC_SURF_FLAG_HAS_VERTS ) != 0u;
		const bool hasSil = ( d.triFlags & UBC_SURF_FLAG_HAS_SIL_INDEXES ) != 0u;
		const bool hasDom = ( d.triFlags & UBC_SURF_FLAG_HAS_DOMINANT_TRIS ) != 0u;
		const bool hasMoc = ( d.triFlags & UBC_SURF_FLAG_HAS_MOC ) != 0u;

		if( hasVerts )
		{
			if( d.firstVert != runVert || d.numVerts > outView.totalVerts - runVert )
			{
				return fail( "SURF VERT slice out of range or non-contiguous" );
			}
			runVert += d.numVerts;
		}
		else if( d.firstVert != runVert )
		{
			return fail( "SURF firstVert cursor mismatch" );
		}

		const uint32_t paddedIdx = UbcPadAlignElems( d.numIndexes, UBC_MODEL_TRI_IDX_ALIGN_ELEMS );
		if( ( d.firstIndex % UBC_MODEL_TRI_IDX_ALIGN_ELEMS ) != 0u ||
			d.firstIndex != runIdx || paddedIdx > outView.totalIndexes - runIdx )
		{
			return fail( "SURF INDX slice unaligned or out of range" );
		}
		for( uint32_t k = 0u; k < d.numIndexes; ++k )
		{
			if( ( uint32_t )diskIndx[ d.firstIndex + k ] >= d.numVerts )
			{
				return fail( "SURF index past numVerts" );
			}
		}
		for( uint32_t k = d.numIndexes; k < paddedIdx; ++k )
		{
			if( diskIndx[ d.firstIndex + k ] != 0u )
			{
				return fail( "SURF INDX non-zero alignment pad" );
			}
		}
		runIdx += paddedIdx;

		if( hasSil )
		{
			const uint32_t paddedSil = UbcPadAlignElems( d.numIndexes, UBC_MODEL_TRI_IDX_ALIGN_ELEMS );
			if( !outView.hasSilx || ( d.firstSilIndex % UBC_MODEL_TRI_IDX_ALIGN_ELEMS ) != 0u ||
				d.firstSilIndex != runSil || paddedSil > outView.totalSilIndexes - runSil )
			{
				return fail( "SURF SILX slice unaligned or out of range" );
			}
			for( uint32_t k = 0u; k < d.numIndexes; ++k )
			{
				if( ( uint32_t )diskSilx[ d.firstSilIndex + k ] >= d.numVerts )
				{
					return fail( "SURF silIndex past numVerts" );
				}
			}
			for( uint32_t k = d.numIndexes; k < paddedSil; ++k )
			{
				if( diskSilx[ d.firstSilIndex + k ] != 0u )
				{
					return fail( "SURF SILX non-zero alignment pad" );
				}
			}
			runSil += paddedSil;
		}
		else if( d.firstSilIndex != runSil )
		{
			return fail( "SURF firstSilIndex cursor mismatch" );
		}

		if( d.numMirroredVerts > 0u )
		{
			if( !outView.hasMirv || d.numMirroredVerts > d.numVerts ||
				d.firstMirroredVert != runMir || d.numMirroredVerts > outView.totalMirroredVerts - runMir )
			{
				return fail( "SURF MIRV slice out of range" );
			}
			for( uint32_t k = 0u; k < d.numMirroredVerts; ++k )
			{
				const int32_t mv = diskMirv[ d.firstMirroredVert + k ];
				if( mv < 0 || ( uint32_t )mv >= d.numVerts )
				{
					return fail( "SURF mirroredVert out of range" );
				}
			}
			runMir += d.numMirroredVerts;
		}
		else if( d.firstMirroredVert != runMir )
		{
			return fail( "SURF firstMirroredVert cursor mismatch" );
		}

		if( d.numDupVerts > 0u )
		{
			if( !outView.hasDupv || d.numDupVerts > d.numVerts ||
				d.firstDupVert != runDup || d.numDupVerts > outView.totalDupVerts - runDup )
			{
				return fail( "SURF DUPV slice out of range" );
			}
			for( uint32_t k = 0u; k < d.numDupVerts * 2u; ++k )
			{
				const int32_t dv = diskDupv[ ( size_t )d.firstDupVert * 2u + k ];
				if( dv < 0 || ( uint32_t )dv >= d.numVerts )
				{
					return fail( "SURF dupVert out of range" );
				}
			}
			runDup += d.numDupVerts;
		}
		else if( d.firstDupVert != runDup )
		{
			return fail( "SURF firstDupVert cursor mismatch" );
		}

		if( hasDom )
		{
			if( !outView.hasDtri || d.firstDomTri != runDom || d.numVerts > outView.totalDomTris - runDom )
			{
				return fail( "SURF DTRI slice out of range" );
			}
			for( uint32_t k = 0u; k < d.numVerts; ++k )
			{
				const dominantTri_t& dt = diskDtri[ d.firstDomTri + k ];
				if( ( uint32_t )dt.v2 >= d.numVerts || ( uint32_t )dt.v3 >= d.numVerts )
				{
					return fail( "SURF dominantTri index past numVerts" );
				}
			}
			runDom += d.numVerts;
		}
		else if( d.firstDomTri != runDom )
		{
			return fail( "SURF firstDomTri cursor mismatch" );
		}

		if( hasMoc )
		{
			const uint32_t paddedMocI = UbcPadAlignElems( d.numMocIndexes, UBC_MODEL_MOC_IDX_ALIGN_ELEMS );
			if( !outView.hasMocv || !outView.hasMoci ||
				d.numMocVerts == 0u || d.numMocVerts != d.numVerts ||
				d.numMocIndexes == 0u || d.numMocIndexes != d.numIndexes ||
				( d.firstMocIndex % UBC_MODEL_MOC_IDX_ALIGN_ELEMS ) != 0u ||
				d.firstMocVert != runMocV || d.numMocVerts > outView.totalMocVerts - runMocV ||
				d.firstMocIndex != runMocI || paddedMocI > outView.totalMocIndexes - runMocI )
			{
				return fail( "SURF MOCV/MOCI slice invalid or out of range" );
			}
			for( uint32_t k = 0u; k < d.numMocIndexes; ++k )
			{
				if( diskMoci[ d.firstMocIndex + k ] >= d.numMocVerts )
				{
					return fail( "SURF mocIndex past numMocVerts" );
				}
			}
			for( uint32_t k = d.numMocIndexes; k < paddedMocI; ++k )
			{
				if( diskMoci[ d.firstMocIndex + k ] != 0u )
				{
					return fail( "SURF MOCI non-zero alignment pad" );
				}
			}
			runMocV += d.numMocVerts;
			runMocI += paddedMocI;
		}
		else if( d.numMocVerts != 0u || d.numMocIndexes != 0u ||
				 d.firstMocVert != runMocV || d.firstMocIndex != runMocI )
		{
			return fail( "SURF non-MOC descriptor has MOC counts or misaligned cursor" );
		}
	}

	if( runVert != outView.totalVerts || runIdx != outView.totalIndexes ||
		runSil != outView.totalSilIndexes || runMir != outView.totalMirroredVerts ||
		runDup != outView.totalDupVerts || runDom != outView.totalDomTris ||
		runMocV != outView.totalMocVerts || runMocI != outView.totalMocIndexes )
	{
		return fail( "bulk surface section has unreferenced trailing elements" );
	}

	return true;
}

void R_BindModelSurfacesFromSlab( byte* slabBase,
								  const ubcModelSurfacesView_t& view,
								  idList<modelSurface_t, TAG_MODEL>& outSurfaces,
								  srfTriangles_t* triPool )
{
	outSurfaces.SetNum( ( int )view.numSurfaces );
	if( view.numSurfaces == 0u )
	{
		return;
	}

	const char* const strs = reinterpret_cast<const char*>( slabBase + view.strsOff );
	const ubcModelSurfaceDesc_t* const descs = reinterpret_cast<const ubcModelSurfaceDesc_t*>( slabBase + view.surfOff );
	idDrawVert*    const slabVerts = ( view.totalVerts > 0u )         ? reinterpret_cast<idDrawVert*>( slabBase + view.vertOff ) : NULL;
	triIndex_t*    const slabIndx  = ( view.totalIndexes > 0u )       ? reinterpret_cast<triIndex_t*>( slabBase + view.indxOff ) : NULL;
	triIndex_t*    const slabSilx  = ( view.totalSilIndexes > 0u )    ? reinterpret_cast<triIndex_t*>( slabBase + view.silxOff ) : NULL;
	int*           const slabMirv  = ( view.totalMirroredVerts > 0u ) ? reinterpret_cast<int*>( slabBase + view.mirvOff ) : NULL;
	int*           const slabDupv  = ( view.totalDupVerts > 0u )      ? reinterpret_cast<int*>( slabBase + view.dupvOff ) : NULL;
	dominantTri_t* const slabDtri  = ( view.totalDomTris > 0u )       ? reinterpret_cast<dominantTri_t*>( slabBase + view.dtriOff ) : NULL;
	idVec4*        const slabMocv  = ( view.totalMocVerts > 0u )      ? reinterpret_cast<idVec4*>( slabBase + view.mocvOff ) : NULL;
	unsigned int*  const slabMoci  = ( view.totalMocIndexes > 0u )    ? reinterpret_cast<unsigned int*>( slabBase + view.mociOff ) : NULL;

	for( uint32_t i = 0u; i < view.numSurfaces; ++i )
	{
		const ubcModelSurfaceDesc_t& d = descs[i];
		modelSurface_t& ms = outSurfaces[ ( int )i ];
		ms.id = d.id;
		const char* shaderName = strs + d.shaderStrOff;
		ms.shader = ( shaderName[0] != '\0' ) ? declManager->FindMaterial( shaderName ) : NULL;
		ms.geometry = NULL;

		if( ( d.triFlags & UBC_SURF_FLAG_HAS_GEOMETRY ) == 0u )
		{
			continue;
		}

		srfTriangles_t& tri = triPool[i];
		tri.bounds[0].Set( d.bounds[0], d.bounds[1], d.bounds[2] );
		tri.bounds[1].Set( d.bounds[3], d.bounds[4], d.bounds[5] );
		tri.generateNormals = ( d.triFlags & UBC_SURF_FLAG_GENERATE_NORMALS ) != 0u;
		tri.tangentsCalculated = ( d.triFlags & UBC_SURF_FLAG_TANGENTS_CALCULATED ) != 0u;
		tri.perfectHull = ( d.triFlags & UBC_SURF_FLAG_PERFECT_HULL ) != 0u;
		tri.isAutoChunked = ( d.triFlags & UBC_SURF_FLAG_IS_AUTO_CHUNKED ) != 0u;
		tri.referencedVerts = true;
		tri.referencedIndexes = true;
		tri.particleQuads = false;
		tri.pprPlanarityCache = 0;

		tri.numVerts = ( int )d.numVerts;
		tri.verts = ( ( d.triFlags & UBC_SURF_FLAG_HAS_VERTS ) != 0u && d.numVerts > 0u ) ? ( slabVerts + d.firstVert ) : NULL;

		tri.numIndexes = ( int )d.numIndexes;
		tri.indexes = ( d.numIndexes > 0u ) ? ( slabIndx + d.firstIndex ) : NULL;
		tri.silIndexes = ( ( d.triFlags & UBC_SURF_FLAG_HAS_SIL_INDEXES ) != 0u && d.numIndexes > 0u ) ? ( slabSilx + d.firstSilIndex ) : NULL;

		tri.numMirroredVerts = ( int )d.numMirroredVerts;
		tri.mirroredVerts = ( d.numMirroredVerts > 0u ) ? ( slabMirv + d.firstMirroredVert ) : NULL;

		tri.numDupVerts = ( int )d.numDupVerts;
		tri.dupVerts = ( d.numDupVerts > 0u ) ? ( slabDupv + ( size_t )d.firstDupVert * 2u ) : NULL;

		tri.dominantTris = ( ( d.triFlags & UBC_SURF_FLAG_HAS_DOMINANT_TRIS ) != 0u && d.numVerts > 0u ) ? ( slabDtri + d.firstDomTri ) : NULL;

		if( ( d.triFlags & UBC_SURF_FLAG_HAS_MOC ) != 0u && d.numMocVerts > 0u && d.numMocIndexes > 0u )
		{
			tri.mocVerts = slabMocv + d.firstMocVert;
			tri.mocIndexes = slabMoci + d.firstMocIndex;
		}
		else
		{
			tri.mocVerts = NULL;
			tri.mocIndexes = NULL;
		}

		tri.ambientSurface = NULL;
		tri.nextDeferredFree = NULL;
		tri.staticModelWithJoints = NULL;
		tri.indexCache = 0;
		tri.ambientCache = 0;
		tri.staticBlockVertex = 0;

		ms.geometry = &tri;
	}
}

bool R_WriteRiggedSkeletonUBC( idBinContainerWriter& writer,
							   const idMD5Joint* jointsPtr, int numJoints,
							   const idJointQuat* defaultPosePtr, int numDefaultPose,
							   const idJointMat* invPosePtr, int numInvPose,
							   const surfaceSkinBounds_t* skinBoundsPtr, int numSkinBounds,
							   const ubcJointDesc_t* jointDescs )
{
	( void )jointsPtr;
	if( numJoints <= 0 )
	{
		return true;
	}
	if( numJoints > 256 || defaultPosePtr == NULL || numDefaultPose != numJoints ||
		invPosePtr == NULL || numInvPose != SIMD_ROUND_JOINTS( numJoints ) || jointDescs == NULL )
	{
		return false;
	}

	const uint16_t kMeta = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
	const uint16_t kMeta64 = kMeta | UBC_SEC_FLAG_ALIGN_64;

	if( !writer.WriteSection( "JNTS", jointDescs, ( uint64_t )numJoints * sizeof( ubcJointDesc_t ), 1, kMeta, ( uint32_t )numJoints ) )
	{
		return false;
	}

	// Copy DPOS into a stack buffer ensuring deterministic w = 0.0f (zero undefined bytes)
	idJointQuat cleanDpos[ 256 ];
	for( int i = 0; i < numJoints; ++i )
	{
		cleanDpos[i] = defaultPosePtr[i];
		cleanDpos[i].w = 0.0f;
	}
	if( !writer.WriteSection( "DPOS", cleanDpos, ( uint64_t )numJoints * sizeof( idJointQuat ), 1, kMeta, ( uint32_t )numJoints ) )
	{
		return false;
	}

	// Copy IPOS into a stack buffer ensuring SIMD_INIT_LAST_JOINT parity
	const int roundJoints = SIMD_ROUND_JOINTS( numJoints );
	constexpr int kCleanIposCap = ( 256 + 1 ) & ~1;
	idJointMat cleanIpos[ kCleanIposCap ];
	memcpy( cleanIpos, invPosePtr, ( size_t )roundJoints * sizeof( idJointMat ) );
	SIMD_INIT_LAST_JOINT( cleanIpos, numJoints );
	if( !writer.WriteSection( "IPOS", cleanIpos, ( uint64_t )roundJoints * sizeof( idJointMat ), 1, kMeta64, ( uint32_t )roundJoints ) )
	{
		return false;
	}

	// SBND section
	idList<ubcSurfaceSkinBoundsDesc_t, TAG_TEMP> sbndDescs;
	idList<byte, TAG_TEMP> sbndJointBytes;
	sbndDescs.SetGranularity( 1 );
	sbndDescs.SetNum( Max( numSkinBounds, 0 ) );
	for( int i = 0; i < numSkinBounds; ++i )
	{
		ubcSurfaceSkinBoundsDesc_t& sd = sbndDescs[i];
		memset( &sd, 0, sizeof( sd ) );
		if( skinBoundsPtr != NULL )
		{
			const surfaceSkinBounds_t& src = skinBoundsPtr[i];
			sd.staticBounds[0] = src.staticBounds[0][0];
			sd.staticBounds[1] = src.staticBounds[0][1];
			sd.staticBounds[2] = src.staticBounds[0][2];
			sd.staticBounds[3] = src.staticBounds[1][0];
			sd.staticBounds[4] = src.staticBounds[1][1];
			sd.staticBounds[5] = src.staticBounds[1][2];
			sd.maxDist = src.maxDist;
			sd.firstJoint = ( uint32_t )sbndJointBytes.Num();
			const int nj = src.NumJoints();
			sd.numJoints = ( uint16_t )nj;
			sd.flags = src.untrusted ? UBC_SBND_FLAG_UNTRUSTED : 0u;
			if( nj > 0 && src.JointPtr() != NULL )
			{
				const int oldN = sbndJointBytes.Num();
				sbndJointBytes.SetNum( oldN + nj );
				memcpy( sbndJointBytes.Ptr() + oldN, src.JointPtr(), ( size_t )nj );
			}
		}
		else
		{
			sd.flags = UBC_SBND_FLAG_UNTRUSTED;
		}
	}

	ubcSkinBoundsHead_t sbndHead;
	sbndHead.version = UBC_SBND_VERSION;
	sbndHead.numSurfaces = ( uint32_t )Max( numSkinBounds, 0 );
	sbndHead.totalJointBytes = ( uint32_t )sbndJointBytes.Num();
	sbndHead.reserved = 0u;

	if( !writer.BeginSection( "SBND", 1, kMeta, sbndHead.numSurfaces ) ||
		!writer.WriteSectionBytes( &sbndHead, sizeof( sbndHead ) ) ||
		( sbndHead.numSurfaces > 0u && !writer.WriteSectionBytes( sbndDescs.Ptr(), ( uint64_t )sbndHead.numSurfaces * sizeof( ubcSurfaceSkinBoundsDesc_t ) ) ) ||
		( sbndHead.totalJointBytes > 0u && !writer.WriteSectionBytes( sbndJointBytes.Ptr(), ( uint64_t )sbndHead.totalJointBytes ) ) ||
		!writer.EndSection() )
	{
		return false;
	}

	return true;
}

bool R_ValidateRiggedSkeletonUBC( const idBinContainerReader& reader,
								  const byte* strsPtr, uint64_t strsSize,
								  uint32_t expectedNumJoints,
								  uint32_t expectedNumSurfaces,
								  ubcRiggedSkeletonView_t& outView,
								  idStr* outErr )
{
	outView = ubcRiggedSkeletonView_t{};
	auto fail = [&]( const char* msg ) -> bool
	{
		if( outErr != NULL )
		{
			*outErr = msg;
		}
		return false;
	};

	if( expectedNumJoints == 0u )
	{
		return true;
	}
	if( expectedNumJoints > 256u )
	{
		return fail( "joint count exceeds 256" );
	}

	const int jntsIdx = reader.FindSection( "JNTS" );
	const int dposIdx = reader.FindSection( "DPOS" );
	const int iposIdx = reader.FindSection( "IPOS" );
	const int sbndIdx = reader.FindSection( "SBND" );
	if( jntsIdx < 0 || dposIdx < 0 || iposIdx < 0 || sbndIdx < 0 )
	{
		return fail( "missing required JNTS/DPOS/IPOS/SBND section" );
	}

	uint64_t jntsSize = 0, dposSize = 0, iposSize = 0, sbndSize = 0;
	const byte* jntsPtr = reader.GetSectionPtr( jntsIdx, &jntsSize );
	const byte* dposPtr = reader.GetSectionPtr( dposIdx, &dposSize );
	const byte* iposPtr = reader.GetSectionPtr( iposIdx, &iposSize );
	const byte* sbndPtr = reader.GetSectionPtr( sbndIdx, &sbndSize );

	const ubcSectionEntry_t& jntsSec = reader.GetSection( jntsIdx );
	const ubcSectionEntry_t& dposSec = reader.GetSection( dposIdx );
	const ubcSectionEntry_t& iposSec = reader.GetSection( iposIdx );
	const ubcSectionEntry_t& sbndSec = reader.GetSection( sbndIdx );

	if( jntsSec.elemCount != expectedNumJoints ||
		jntsSize != ( uint64_t )expectedNumJoints * sizeof( ubcJointDesc_t ) ||
		( reinterpret_cast<uintptr_t>( jntsPtr ) % alignof( ubcJointDesc_t ) ) != 0u )
	{
		return fail( "JNTS section size, elemCount, or alignment mismatch" );
	}
	const ubcJointDesc_t* diskJnts = reinterpret_cast<const ubcJointDesc_t*>( jntsPtr );
	for( uint32_t i = 0u; i < expectedNumJoints; ++i )
	{
		if( !R_ValidateUbcStringOffset( strsPtr, strsSize, diskJnts[i].nameStrOff, 1024u ) )
		{
			return fail( "JNTS nameStrOff invalid" );
		}
		const int32_t p = diskJnts[i].parentIndex;
		// Allow multi-root skeletons (p == -1 for i > 0) while enforcing DAG parent < child order
		if( ( i == 0u ) ? ( p != -1 ) : ( p < -1 || p >= ( int32_t )i ) )
		{
			return fail( "JNTS parentIndex out of DAG order" );
		}
	}

	if( dposSec.elemCount != expectedNumJoints ||
		dposSize != ( uint64_t )expectedNumJoints * sizeof( idJointQuat ) ||
		( reinterpret_cast<uintptr_t>( dposPtr ) % 16u ) != 0u )
	{
		return fail( "DPOS section size, elemCount, or alignment mismatch" );
	}
	const idJointQuat* diskDpos = reinterpret_cast<const idJointQuat*>( dposPtr );
	for( uint32_t i = 0u; i < expectedNumJoints; ++i )
	{
		if( !R_AllFiniteFloats( diskDpos[i].ToFloatPtr(), 8 ) || diskDpos[i].w != 0.0f )
		{
			return fail( "DPOS contains non-finite value or non-zero w" );
		}
	}

	const uint32_t expectedInvJoints = ( uint32_t )SIMD_ROUND_JOINTS( ( int )expectedNumJoints );
	if( iposSec.elemCount != expectedInvJoints ||
		iposSize != ( uint64_t )expectedInvJoints * sizeof( idJointMat ) ||
		( reinterpret_cast<uintptr_t>( iposPtr ) % 16u ) != 0u )
	{
		return fail( "IPOS section size, elemCount, or alignment mismatch" );
	}
	const idJointMat* diskIpos = reinterpret_cast<const idJointMat*>( iposPtr );
	for( uint32_t i = 0u; i < expectedInvJoints; ++i )
	{
		if( !R_AllFiniteFloats( diskIpos[i].ToFloatPtr(), JOINTMAT_TYPESIZE ) )
		{
			return fail( "IPOS contains non-finite matrix element" );
		}
	}

	if( sbndSize < sizeof( ubcSkinBoundsHead_t ) ||
		( reinterpret_cast<uintptr_t>( sbndPtr ) % alignof( ubcSkinBoundsHead_t ) ) != 0u )
	{
		return fail( "SBND section truncated or misaligned" );
	}
	ubcSkinBoundsHead_t head;
	memcpy( &head, sbndPtr, sizeof( head ) );
	if( head.version != UBC_SBND_VERSION || head.reserved != 0u || head.numSurfaces != expectedNumSurfaces )
	{
		return fail( "SBND header version/reserved/numSurfaces mismatch" );
	}
	const uint64_t descsOff = sizeof( ubcSkinBoundsHead_t );
	const uint64_t jointsOff = descsOff + ( uint64_t )head.numSurfaces * sizeof( ubcSurfaceSkinBoundsDesc_t );
	const uint64_t expectedSbndSize = jointsOff + ( uint64_t )head.totalJointBytes;
	if( sbndSize != expectedSbndSize )
	{
		return fail( "SBND section byte size mismatch" );
	}
	const ubcSurfaceSkinBoundsDesc_t* sbndDescs = ( head.numSurfaces > 0u )
		? reinterpret_cast<const ubcSurfaceSkinBoundsDesc_t*>( sbndPtr + descsOff )
		: NULL;
	const byte* sbndJointBytes = ( head.totalJointBytes > 0u ) ? ( sbndPtr + jointsOff ) : NULL;

	uint32_t runJ = 0u;
	for( uint32_t i = 0u; i < head.numSurfaces; ++i )
	{
		const ubcSurfaceSkinBoundsDesc_t& sd = sbndDescs[i];
		if( sd.reserved != 0u || ( sd.flags & ~UBC_SBND_KNOWN_FLAGS ) != 0u ||
			!R_AllFiniteFloats( sd.staticBounds, 6 ) || !std::isfinite( sd.maxDist ) ||
			sd.numJoints > expectedNumJoints ||
			sd.firstJoint != runJ || ( uint32_t )sd.numJoints > head.totalJointBytes - runJ )
		{
			return fail( "SBND surface descriptor invalid" );
		}
		if( ( sd.flags & UBC_SBND_FLAG_UNTRUSTED ) == 0u && sd.maxDist < 0.0f )
		{
			return fail( "SBND trusted surface has negative maxDist" );
		}
		int prevJ = -1;
		for( uint16_t k = 0u; k < sd.numJoints; ++k )
		{
			const int jIdx = ( int )sbndJointBytes[ sd.firstJoint + k ];
			if( jIdx <= prevJ || jIdx >= ( int )expectedNumJoints )
			{
				return fail( "SBND joint index unsorted or out of range" );
			}
			prevJ = jIdx;
		}
		runJ += ( uint32_t )sd.numJoints;
	}
	if( runJ != head.totalJointBytes )
	{
		return fail( "SBND trailing joint bytes mismatch" );
	}

	outView.numJoints = expectedNumJoints;
	outView.numInvJoints = expectedInvJoints;
	outView.numSkinBoundsSurfaces = head.numSurfaces;
	outView.totalSbndJointBytes = head.totalJointBytes;
	outView.jntsOff = jntsSec.offset;
	outView.dposOff = dposSec.offset;
	outView.iposOff = iposSec.offset;
	outView.sbndOff = sbndSec.offset;
	return true;
}

void R_BindRiggedSkeletonFromSlab( byte* slabBase, uint64_t strsOff,
								   const ubcRiggedSkeletonView_t& view,
								   idMD5Joint* outJointsPool,
								   surfaceSkinBounds_t* outSkinBoundsPool,
								   idJointQuat*& outDefaultPosePtr,
								   idJointMat*& outInvPosePtr )
{
	outDefaultPosePtr = NULL;
	outInvPosePtr = NULL;
	if( view.numJoints == 0u )
	{
		return;
	}

	const char* const strs = reinterpret_cast<const char*>( slabBase + strsOff );
	const ubcJointDesc_t* const diskJnts = reinterpret_cast<const ubcJointDesc_t*>( slabBase + view.jntsOff );
	for( uint32_t i = 0u; i < view.numJoints; ++i )
	{
		new( &outJointsPool[i] ) idMD5Joint();
		outJointsPool[i].name = strs + diskJnts[i].nameStrOff;
		outJointsPool[i].parent = ( diskJnts[i].parentIndex >= 0 ) ? ( outJointsPool + diskJnts[i].parentIndex ) : NULL;
	}

	outDefaultPosePtr = reinterpret_cast<idJointQuat*>( slabBase + view.dposOff );
	outInvPosePtr = reinterpret_cast<idJointMat*>( slabBase + view.iposOff );
	SIMD_INIT_LAST_JOINT( outInvPosePtr, ( int )view.numJoints );

	const byte* const sbndPtr = slabBase + view.sbndOff;
	const uint64_t descsOff = sizeof( ubcSkinBoundsHead_t );
	const uint64_t jointsOff = descsOff + ( uint64_t )view.numSkinBoundsSurfaces * sizeof( ubcSurfaceSkinBoundsDesc_t );
	const ubcSurfaceSkinBoundsDesc_t* const sbndDescs = ( view.numSkinBoundsSurfaces > 0u )
		? reinterpret_cast<const ubcSurfaceSkinBoundsDesc_t*>( sbndPtr + descsOff )
		: NULL;
	const byte* const sbndJointBytes = ( view.totalSbndJointBytes > 0u ) ? ( sbndPtr + jointsOff ) : NULL;

	for( uint32_t i = 0u; i < view.numSkinBoundsSurfaces; ++i )
	{
		new( &outSkinBoundsPool[i] ) surfaceSkinBounds_t();
		const ubcSurfaceSkinBoundsDesc_t& sd = sbndDescs[i];
		outSkinBoundsPool[i].staticBounds[0].Set( sd.staticBounds[0], sd.staticBounds[1], sd.staticBounds[2] );
		outSkinBoundsPool[i].staticBounds[1].Set( sd.staticBounds[3], sd.staticBounds[4], sd.staticBounds[5] );
		outSkinBoundsPool[i].maxDist = sd.maxDist;
		outSkinBoundsPool[i].untrusted = ( sd.flags & UBC_SBND_FLAG_UNTRUSTED ) != 0u;
		if( sd.numJoints > 0u )
		{
			outSkinBoundsPool[i].SetSlabJoints( sbndJointBytes + sd.firstJoint, ( int )sd.numJoints );
		}
	}
}

/*
================
idRenderModelStatic::idRenderModelStatic
================
*/
idRenderModelStatic::idRenderModelStatic()
	: ssrRtModelId( 0 )
{
	memset( lodModels, 0, sizeof( lodModels ) );
	name = "<undefined>";
	bounds.Clear();
	lastModifiedFrame = 0;
	lastArchivedFrame = 0;
	overlaysAdded = 0;
	isStaticWorldModel = false;
	defaulted = false;
	purged = false;
	fastLoad = false;
	reloadable = true;
	levelLoadReferenced = false;
	hasDrawingSurfaces = true;
	hasInteractingSurfaces = true;
	hasShadowCastingSurfaces = true;
	hasOccluderSurfaces = false;
	hasShadowProxySurfaces = false;
	referencedSurfaces = false;
	binaryTriPool = NULL;
	binaryTriPoolCount = 0;
	binaryTriPoolBytes = 0;
	timeStamp = 0;
	declTimeStamp = 0;
	numInvertedJoints = 0;
	jointsInverted = NULL;
	jointsInvertedBuffer = 0;
	ssrRtGeomGen = 0;
	ssrRtCached = false;
}

static std::atomic<uint64> s_nextSsrRtModelId{ 1 };

uint64 idRenderModelStatic::EnsureSsrRtModelId() const
{
	uint64 id = ssrRtModelId.load( std::memory_order_acquire );
	if( id != 0 )
	{
		return id;
	}
	const uint64 fresh = s_nextSsrRtModelId.fetch_add( 1, std::memory_order_relaxed );
	uint64 expected = 0;
	if( ssrRtModelId.compare_exchange_strong( expected, fresh, std::memory_order_acq_rel, std::memory_order_acquire ) )
	{
		return fresh;
	}
	return expected;
}

bool idRenderModelStatic::GetPreSkinIdentity( uint32& outModelId, uint32& outGeomGen ) const
{
	outModelId = ( uint32 )EnsureSsrRtModelId();
	outGeomGen = ssrRtGeomGen;
	return ( outModelId != 0u );
}

/*
================
idRenderModelStatic::~idRenderModelStatic
================
*/
idRenderModelStatic::~idRenderModelStatic()
{
	PurgeModel();
}

/*
==============
idRenderModelStatic::Print
==============
*/
void idRenderModelStatic::Print() const
{
	common->Printf( "%s\n", name.c_str() );
	common->Printf( "Static model.\n" );
	common->Printf( "bounds: (%f %f %f) to (%f %f %f)\n",
					bounds[0][0], bounds[0][1], bounds[0][2],
					bounds[1][0], bounds[1][1], bounds[1][2] );

	common->Printf( "    verts  tris material\n" );
	for( int i = 0; i < NumSurfaces(); i++ )
	{
		const modelSurface_t*	surf = Surface( i );

		srfTriangles_t* tri = surf->geometry;
		const idMaterial* material = surf->shader;

		if( !tri )
		{
			common->Printf( "%2i: %s, NULL surface geometry\n", i, material->GetName() );
			continue;
		}

		common->Printf( "%2i: %5i %5i %s", i, tri->numVerts, tri->numIndexes / 3, material->GetName() );
		if( tri->generateNormals )
		{
			common->Printf( " (smoothed)\n" );
		}
		else
		{
			common->Printf( "\n" );
		}
	}
}

/*
==============
idRenderModelStatic::Memory
==============
*/
int idRenderModelStatic::Memory() const
{
	int	totalBytes = 0;

	totalBytes += sizeof( *this );
	totalBytes += name.DynamicMemoryUsed();
	totalBytes += declModelDefName.DynamicMemoryUsed();
	totalBytes += surfaces.MemoryUsed();

	if( binarySlab.Data() != NULL )
	{
		totalBytes += ( int )binarySlab.Size();
		totalBytes += ( int )binaryTriPoolBytes;

		const uintptr_t slabBegin = reinterpret_cast<uintptr_t>( binarySlab.Data() );
		const uintptr_t slabEnd = slabBegin + binarySlab.Size();
		for( int j = 0; j < NumSurfaces(); j++ )
		{
			const modelSurface_t* surf = Surface( j );
			if( !surf->geometry )
			{
				continue;
			}
			const srfTriangles_t* tri = surf->geometry;
			if( !IsBinaryPooledTri( tri ) )
			{
				totalBytes += R_TriSurfMemory( tri );
			}
			else
			{
				if( tri->mocVerts != NULL )
				{
					const uintptr_t mp = reinterpret_cast<uintptr_t>( tri->mocVerts );
					if( mp < slabBegin || mp >= slabEnd )
					{
						totalBytes += tri->numVerts * sizeof( tri->mocVerts[0] );
					}
				}
				if( tri->mocIndexes != NULL )
				{
					const uintptr_t mp = reinterpret_cast<uintptr_t>( tri->mocIndexes );
					if( mp < slabBegin || mp >= slabEnd )
					{
						totalBytes += tri->numIndexes * sizeof( tri->mocIndexes[0] );
					}
				}
			}
		}
		return totalBytes;
	}

	for( int j = 0; j < NumSurfaces(); j++ )
	{
		const modelSurface_t*	surf = Surface( j );
		if( !surf->geometry )
		{
			continue;
		}
		totalBytes += R_TriSurfMemory( surf->geometry );
	}

	return totalBytes;
}

/*
==============
idRenderModelStatic::List
==============
*/
void idRenderModelStatic::List() const
{
	int	totalTris = 0;
	int	totalVerts = 0;
	int	totalBytes = 0;

	totalBytes = Memory();

	char	closed = 'C';
	for( int j = 0; j < NumSurfaces(); j++ )
	{
		const modelSurface_t*	surf = Surface( j );
		if( !surf->geometry )
		{
			continue;
		}
		if( !surf->geometry->perfectHull )
		{
			closed = ' ';
		}
		totalTris += surf->geometry->numIndexes / 3;
		totalVerts += surf->geometry->numVerts;
	}
	common->Printf( "%c%4ik %3i %4i %4i '%s'", closed, totalBytes / 1024, NumSurfaces(), totalVerts, totalTris, Name() );

	if( IsDynamicModel() == DM_CACHED )
	{
		common->Printf( " (DM_CACHED)" );
	}
	if( IsDynamicModel() == DM_CONTINUOUS )
	{
		common->Printf( " (DM_CONTINUOUS)" );
	}
	if( defaulted )
	{
		common->Printf( " (DEFAULTED)" );
	}
	if( bounds[0][0] >= bounds[1][0] )
	{
		common->Printf( " (EMPTY BOUNDS)" );
	}
	if( bounds[1][0] - bounds[0][0] > 100000 )
	{
		common->Printf( " (HUGE BOUNDS)" );
	}

	common->Printf( "\n" );
}

/*
================
idRenderModelStatic::IsDefaultModel
================
*/
bool idRenderModelStatic::IsDefaultModel() const
{
	return defaulted;
}

/*
================
AddCubeFace
================
*/
static void AddCubeFace( srfTriangles_t* tri, idVec3 v1, idVec3 v2, idVec3 v3, idVec3 v4 )
{
	tri->verts[tri->numVerts + 0].Clear();
	tri->verts[tri->numVerts + 0].xyz = v1 * 8;
	tri->verts[tri->numVerts + 0].SetTexCoord( 0, 0 );

	tri->verts[tri->numVerts + 1].Clear();
	tri->verts[tri->numVerts + 1].xyz = v2 * 8;
	tri->verts[tri->numVerts + 1].SetTexCoord( 1, 0 );

	tri->verts[tri->numVerts + 2].Clear();
	tri->verts[tri->numVerts + 2].xyz = v3 * 8;
	tri->verts[tri->numVerts + 2].SetTexCoord( 1, 1 );

	tri->verts[tri->numVerts + 3].Clear();
	tri->verts[tri->numVerts + 3].xyz = v4 * 8;
	tri->verts[tri->numVerts + 3].SetTexCoord( 0, 1 );

	tri->indexes[tri->numIndexes + 0] = tri->numVerts + 0;
	tri->indexes[tri->numIndexes + 1] = tri->numVerts + 1;
	tri->indexes[tri->numIndexes + 2] = tri->numVerts + 2;
	tri->indexes[tri->numIndexes + 3] = tri->numVerts + 0;
	tri->indexes[tri->numIndexes + 4] = tri->numVerts + 2;
	tri->indexes[tri->numIndexes + 5] = tri->numVerts + 3;

	tri->numVerts += 4;
	tri->numIndexes += 6;
}

/*
================
idRenderModelStatic::MakeDefaultModel
================
*/
void idRenderModelStatic::MakeDefaultModel()
{

	defaulted = true;

	// throw out any surfaces we already have
	PurgeModel();

	// create one new surface
	modelSurface_t	surf;

	srfTriangles_t* tri = R_AllocStaticTriSurf();

#if defined( DMAP )
	surf.shader = declManager->FindMaterial( "_default", false );
#else
	surf.shader = tr.defaultMaterial;
#endif
	surf.geometry = tri;

	R_AllocStaticTriSurfVerts( tri, 24 );
	R_AllocStaticTriSurfIndexes( tri, 36 );

	AddCubeFace( tri, idVec3( -1, 1, 1 ), idVec3( 1, 1, 1 ), idVec3( 1, -1, 1 ), idVec3( -1, -1, 1 ) );
	AddCubeFace( tri, idVec3( -1, 1, -1 ), idVec3( -1, -1, -1 ), idVec3( 1, -1, -1 ), idVec3( 1, 1, -1 ) );

	AddCubeFace( tri, idVec3( 1, -1, 1 ), idVec3( 1, 1, 1 ), idVec3( 1, 1, -1 ), idVec3( 1, -1, -1 ) );
	AddCubeFace( tri, idVec3( -1, -1, 1 ), idVec3( -1, -1, -1 ), idVec3( -1, 1, -1 ), idVec3( -1, 1, 1 ) );

	AddCubeFace( tri, idVec3( -1, -1, 1 ), idVec3( 1, -1, 1 ), idVec3( 1, -1, -1 ), idVec3( -1, -1, -1 ) );
	AddCubeFace( tri, idVec3( -1, 1, 1 ), idVec3( -1, 1, -1 ), idVec3( 1, 1, -1 ), idVec3( 1, 1, 1 ) );

	tri->generateNormals = true;

	AddSurface( surf );
	FinishSurfaces( false );
}

/*
================
idRenderModelStatic::PartialInitFromFile
================
*/
void idRenderModelStatic::PartialInitFromFile( const char* fileName )
{
	fastLoad = true;
	InitFromFile( fileName, nullptr );
}

/*
================
idRenderModelStatic::InitFromFile
================
*/
void idRenderModelStatic::InitFromFile( const char* fileName, const idImportOptions* options )
{
	bool loaded;
	idStr extension;

	InitEmpty( fileName );

	ID_TIME_T sourceTimeStamp = FILE_NOT_FOUND_TIMESTAMP;

	name.ExtractFileExtension( extension );
	if( extension.Icmp( "glb" ) == 0 || extension.Icmp( "gltf" ) == 0 )
	{
		loaded = false;
		reloadable = true;
	}
	else if( extension.Icmp( "ase" ) == 0 )
	{
		loaded		= LoadASE( name, &sourceTimeStamp );
		reloadable	= true;
	}
	else if( extension.Icmp( "obj" ) == 0 )
	{
		loaded		= LoadOBJ( name, &sourceTimeStamp );
		reloadable	= true;
	}
	// RB end
	else if( extension.Icmp( "lwo" ) == 0 )
	{
		loaded		= LoadLWO( name, &sourceTimeStamp );
		reloadable	= true;
	}
	else if( extension.Icmp( "ma" ) == 0 )
	{
		loaded		= LoadMA( name, &sourceTimeStamp );
		reloadable	= true;
	}
	else
	{
		common->Warning( "idRenderModelStatic::InitFromFile: unknown type for model: \'%s\'", name.c_str() );
		loaded		= false;
	}

	if( !loaded )
	{
		common->Warning( "Couldn't load model: '%s'", name.c_str() );
		MakeDefaultModel();
		return;
	}

	// it is now available for use
	purged = false;
	timeStamp = sourceTimeStamp;

	// RB: this is 1.1.2016 10:00 AM
	// a useful tool for this is https://www.unixtime.de/
	const ID_TIME_T min2016 = 1451638800;

	bool useMikktspace = false;
	if( sourceTimeStamp > min2016 )
	{
		// HACK: assume this is a newer asset not by id Software and its normalmaps are baked using the mikktspace standard
		useMikktspace = true;
	}

	// create the bounds for culling and dynamic surface creation
	FinishSurfaces( useMikktspace );
}

/*
========================
idRenderModelStatic::AllocateBinaryTriPool
========================
*/
srfTriangles_t* idRenderModelStatic::AllocateBinaryTriPool( int numSurfaces, size_t extraBytes, size_t extraAlign, void** outExtraPtr )
{
	assert( binaryTriPool == NULL );
	if( outExtraPtr != NULL )
	{
		*outExtraPtr = NULL;
	}
	if( numSurfaces < 0 )
	{
		return NULL;
	}
	const size_t triBytes = ( size_t )numSurfaces * sizeof( srfTriangles_t );
	const size_t align = ( extraAlign > 1u ) ? extraAlign : 1u;
	size_t extraOff = triBytes;
	if( extraBytes > 0u )
	{
		if( triBytes > SIZE_MAX - ( align - 1u ) )
		{
			return NULL;
		}
		extraOff = ( triBytes + align - 1u ) & ~( align - 1u );
		if( extraBytes > SIZE_MAX - extraOff )
		{
			return NULL;
		}
	}
	const size_t totalBytes = ( extraBytes > 0u ) ? ( extraOff + extraBytes ) : triBytes;
	if( totalBytes == 0u )
	{
		return NULL;
	}
	byte* raw = ( byte* )Mem_ClearedAlloc( totalBytes, TAG_MODEL );
	if( raw == NULL )
	{
		return NULL;
	}
	binaryTriPool = reinterpret_cast<srfTriangles_t*>( raw );
	binaryTriPoolCount = numSurfaces;
	binaryTriPoolBytes = totalBytes;
	if( outExtraPtr != NULL && extraBytes > 0u )
	{
		*outExtraPtr = raw + extraOff;
	}
	return binaryTriPool;
}

/*
========================
idRenderModelStatic::LoadUbcBrmsModel
========================
*/
bool idRenderModelStatic::LoadUbcBrmsModel( idFile* file, const ID_TIME_T sourceTimeStamp )
{
	if( file == NULL )
	{
		return false;
	}

	idBinContainerReader reader;
	if( !reader.OpenFromFile( file, UBC_MODEL_ASSET_BRMS, UBC_BRMS_FORMAT_VERSION, UBC_BRMS_FORMAT_VERSION ) )
	{
		common->Warning( "binary model %s: UBC1 BRMS open failed (%s): the cache is not used", file->GetName(), reader.GetLastError() );
		return false;
	}

	static const char* const kKnownSections[] =
	{
		"META", "STRS", "SURF", "VERT", "INDX", "SILX", "MIRV", "DUPV", "DTRI", "MOCV", "MOCI"
	};
	if( !reader.ValidateRequiredSections( kKnownSections, ( int )( sizeof( kKnownSections ) / sizeof( kKnownSections[0] ) ) ) )
	{
		common->Warning( "binary model %s: %s: the cache is not used", file->GetName(), reader.GetLastError() );
		return false;
	}

	const ubcHeader_t& hdr = reader.GetHeader();

	idBinSpanReader metaSpan;
	ubcBrmsMeta_t meta;
	if( !reader.GetSectionSpan( "META", metaSpan ) ||
		metaSpan.Size() != sizeof( meta ) ||
		!metaSpan.ReadPOD( meta ) )
	{
		common->Warning( "binary model %s: missing or invalid META section: the cache is not used", file->GetName() );
		return false;
	}
	if( !R_AllFiniteFloats( meta.bounds, 6 ) || ( meta.modelFlags & ~UBC_MODEL_KNOWN_FLAGS ) != 0u )
	{
		common->Warning( "binary model %s: invalid META bounds/flags: the cache is not used", file->GetName() );
		return false;
	}

	ubcModelSurfacesView_t surfView;
	idStr surfErr;
	if( !R_ValidateModelSurfacesUBC( reader, meta.numSurfaces, surfView, &surfErr ) )
	{
		common->Warning( "binary model %s: %s: the cache is not used", file->GetName(), surfErr.c_str() );
		return false;
	}

	const byte* strsPtr = reader.GetSlab().Data() + surfView.strsOff;
	if( !R_ValidateUbcStringOffset( strsPtr, surfView.strsSize, meta.nameStrOff, 1024u ) )
	{
		common->Warning( "binary model %s: META nameStrOff invalid: the cache is not used", file->GetName() );
		return false;
	}

	const char* metaNameCheck = reinterpret_cast<const char*>( strsPtr + meta.nameStrOff );
	const char* srcCheckName = ( !name.IsEmpty() && name.Icmp( "<undefined>" ) != 0 ) ? name.c_str() : metaNameCheck;
	if( !fileSystem->InProductionMode() &&
		sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP && sourceTimeStamp != 0 &&
		hdr.sourceTimestamp != ( int64_t )sourceTimeStamp &&
		!R_CheckLegacyModelFallbackAllowed( srcCheckName, file->GetName(), sourceTimeStamp ) )
	{
		return false;
	}

	common->UpdateLevelLoadPacifier();

	// All structural checks passed; reset any prior model state and adopt the slab zero-copy!
	// PurgeModel() does not clear name, so no pre-purge idStr copy is needed.
	idRenderModelStatic::PurgeModel();

	if( !reader.DetachSlab( binarySlab ) )
	{
		return false;
	}

	srfTriangles_t* triPool = NULL;
	if( surfView.numSurfaces > 0u )
	{
		triPool = AllocateBinaryTriPool( ( int )surfView.numSurfaces );
		if( triPool == NULL )
		{
			binarySlab.Reset();
			return false;
		}
	}

	byte* const slabBase = binarySlab.MutableData();
	R_BindModelSurfacesFromSlab( slabBase, surfView, surfaces, triPool );

	bounds[0].Set( meta.bounds[0], meta.bounds[1], meta.bounds[2] );
	bounds[1].Set( meta.bounds[3], meta.bounds[4], meta.bounds[5] );
	timeStamp = ( ID_TIME_T )hdr.sourceTimestamp;
	overlaysAdded = meta.overlaysAdded;
	lastModifiedFrame = meta.lastModifiedFrame;
	lastArchivedFrame = meta.lastArchivedFrame;

	const char* metaName = reinterpret_cast<const char*>( slabBase + surfView.strsOff + meta.nameStrOff );
	if( metaName[0] != '\0' && name != metaName )
	{
		name = metaName;
	}

	isStaticWorldModel       = ( meta.modelFlags & UBC_MODEL_FLAG_STATIC_WORLD ) != 0u;
	defaulted                = ( meta.modelFlags & UBC_MODEL_FLAG_DEFAULTED ) != 0u;
	fastLoad                 = ( meta.modelFlags & UBC_MODEL_FLAG_FAST_LOAD ) != 0u;
	reloadable               = ( meta.modelFlags & UBC_MODEL_FLAG_RELOADABLE ) != 0u;
	levelLoadReferenced      = ( meta.modelFlags & UBC_MODEL_FLAG_LEVEL_REFERENCED ) != 0u;
	hasDrawingSurfaces       = ( meta.modelFlags & UBC_MODEL_FLAG_HAS_DRAW ) != 0u;
	hasInteractingSurfaces   = ( meta.modelFlags & UBC_MODEL_FLAG_HAS_INTERACT ) != 0u;
	hasShadowCastingSurfaces = ( meta.modelFlags & UBC_MODEL_FLAG_HAS_SHADOW ) != 0u;
	referencedSurfaces       = false;
	purged                   = false;

	hasOccluderSurfaces = false;
	hasShadowProxySurfaces = false;
	for( int i = 0; i < surfaces.Num(); i++ )
	{
		srfTriangles_t* tri = surfaces[i].geometry;
		if( tri == NULL )
		{
			continue;
		}
		const bool isOcc = ( surfaces[i].shader != NULL && surfaces[i].shader->IsOccluder() );
		if( isOcc )
		{
			hasOccluderSurfaces = true;
		}
		if( surfaces[i].shader != NULL && surfaces[i].shader->IsShadowProxy() )
		{
			hasShadowProxySurfaces = true;
		}
		if( isStaticWorldModel || isOcc )
		{
			if( tri->mocVerts == NULL || tri->mocIndexes == NULL )
			{
				R_CreateMaskedOcclusionCullingTris( tri );
			}
		}
		else
		{
			// Never Mem_Free slab-backed MOC pointers; simply detach the views
			tri->mocVerts = NULL;
			tri->mocIndexes = NULL;
		}
	}

	return true;
}

/*
========================
idRenderModelStatic::LoadBinaryModel
========================
*/
bool idRenderModelStatic::LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStampUnused )
{
	( void )declSourceTimeStampUnused;
	if( file == NULL )
	{
		return false;
	}

	const int64 startPos = file->Tell64();
	if( startPos == 0 )
	{
		int64 memLen = 0;
		const byte* memPtr = file->GetMemoryBuffer( &memLen );
		byte sniff[4] = {};
		bool haveSniff = false;
		bool isUbc = false;

		if( memPtr != NULL )
		{
			if( memLen >= 4 )
			{
				memcpy( sniff, memPtr, 4 );
				isUbc = ( memcmp( sniff, UBC_MAGIC, 4 ) == 0 );
			}
		}
		else
		{
			if( file->Read( sniff, 4 ) != 4 )
			{
				return false;
			}
			haveSniff = true;
			isUbc = ( memcmp( sniff, UBC_MAGIC, 4 ) == 0 );
		}

		if( isUbc )
		{
			if( haveSniff )
			{
				file->Seek64( 0, FS_SEEK_SET );
			}
			return LoadUbcBrmsModel( file, sourceTimeStamp );
		}

		const idStr srcCheckName = ( !name.IsEmpty() && name.Icmp( "<undefined>" ) != 0 ) ? name : idStr();
		if( !srcCheckName.IsEmpty() &&
			!R_CheckLegacyModelFallbackAllowed( srcCheckName.c_str(), file->GetName(), sourceTimeStamp ) )
		{
			return false;
		}
		if( !LoadLegacyBrmModel( file, sourceTimeStamp, true, haveSniff ? sniff : NULL ) )
		{
			return false;
		}
		if( srcCheckName.IsEmpty() &&
			!R_CheckLegacyModelFallbackAllowed( name.c_str(), file->GetName(), sourceTimeStamp ) )
		{
			PurgeModel();
			return false;
		}
		return true;
	}

	// Mid-stream call (e.g., legacy 'PRO\x01'..'PRO\x06' .bproc ReadBinaryModel): never seek to 0!
	return LoadLegacyBrmModel( file, sourceTimeStamp, true, NULL );
}

/*
========================
idRenderModelStatic::LoadLegacyBrmModel
========================
*/
bool idRenderModelStatic::LoadLegacyBrmModel( idFile* file, const ID_TIME_T sourceTimeStamp, bool allowLegacyVersion, const byte* preSniffedMagic4 )
{
	if( file == NULL || !allowLegacyVersion )
	{
		return false;
	}

	struct staticBinaryFields_t
	{
		idStr		name;
		idStr		declModelDefName;
		idBounds	bounds;
		ID_TIME_T	timeStamp;
		ID_TIME_T	declTimeStamp;
		int			overlaysAdded;
		int			lastModifiedFrame;
		int			lastArchivedFrame;
		bool		isStaticWorldModel;
		bool		defaulted;
		bool		purged;
		bool		fastLoad;
		bool		reloadable;
		bool		levelLoadReferenced;
		bool		hasDrawingSurfaces;
		bool		hasInteractingSurfaces;
		bool		hasShadowCastingSurfaces;
		bool		hasOccluderSurfaces;
		bool		hasShadowProxySurfaces;
	};
	const staticBinaryFields_t before =
	{
		name, declModelDefName, bounds, timeStamp, declTimeStamp,
		overlaysAdded, lastModifiedFrame, lastArchivedFrame,
		isStaticWorldModel, defaulted, purged, fastLoad, reloadable,
		levelLoadReferenced, hasDrawingSurfaces, hasInteractingSurfaces,
		hasShadowCastingSurfaces, hasOccluderSurfaces, hasShadowProxySurfaces
	};
	auto restoreBefore = [&]()
	{
		name = before.name;
		declModelDefName = before.declModelDefName;
		bounds = before.bounds;
		timeStamp = before.timeStamp;
		declTimeStamp = before.declTimeStamp;
		overlaysAdded = before.overlaysAdded;
		lastModifiedFrame = before.lastModifiedFrame;
		lastArchivedFrame = before.lastArchivedFrame;
		isStaticWorldModel = before.isStaticWorldModel;
		defaulted = before.defaulted;
		purged = before.purged;
		fastLoad = before.fastLoad;
		reloadable = before.reloadable;
		levelLoadReferenced = before.levelLoadReferenced;
		hasDrawingSurfaces = before.hasDrawingSurfaces;
		hasInteractingSurfaces = before.hasInteractingSurfaces;
		hasShadowCastingSurfaces = before.hasShadowCastingSurfaces;
		hasOccluderSurfaces = before.hasOccluderSurfaces;
		hasShadowProxySurfaces = before.hasShadowProxySurfaces;
	};

	unsigned int magic = 0;
	if( preSniffedMagic4 != NULL )
	{
		magic = ( ( unsigned int )preSniffedMagic4[0] << 24 ) |
				( ( unsigned int )preSniffedMagic4[1] << 16 ) |
				( ( unsigned int )preSniffedMagic4[2] << 8 ) |
				( unsigned int )preSniffedMagic4[3];
	}
	else
	{
		if( file->ReadBig( magic ) != sizeof( magic ) )
		{
			return false;
		}
	}
	const bool isBfg108 = ( magic == BRM_MAGIC_BFG );
	const bool isLegacyModern = ( magic == BRM_MAGIC_MOC_DATA || magic == BRM_MAGIC_GLTF_FILL || magic == BRM_MAGIC );
	if( !isBfg108 && !isLegacyModern )
	{
		return false;
	}
	const bool hasAutoChunkBool = ( magic == BRM_MAGIC );

	if( CacheFile_BytesLeft( file ) < ( int64 )sizeof( timeStamp ) )
	{
		common->Warning( "binary model %s: cut short in its header: the cache is not used", file->GetName() );
		return false;
	}
	file->ReadBig( timeStamp );

	// RB: source might be from .resources, so we ignore the time stamp and assume a release build
	if( !fileSystem->InProductionMode() && ( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP ) && ( sourceTimeStamp != 0 ) && ( sourceTimeStamp != timeStamp ) )
	{
		restoreBefore();
		return false;
	}
	// RB end

	common->UpdateLevelLoadPacifier();

	// P2-1: validate every count and index against remaining bytes and hard limits before allocating or reading
	const int MAX_SURFACES = 1 << 16;
	const int MAX_VERTS = 1 << 24;
	const int MAX_INDEXES = 1 << 26;
	const int MAX_NAME = 1024;
	auto readBool = [&]( bool& out ) -> bool
	{
		byte b = 0;
		if( CacheFile_BytesLeft( file ) < 1 || file->Read( &b, 1 ) != 1 || b > 1 )
		{
			return false;
		}
		out = ( b != 0 );
		return true;
	};
	auto readSurfaces = [&]() -> const char*
	{
		int numSurfaces = 0;
		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its surfaces";
		}
		file->ReadBig( numSurfaces );
		if( !CacheFile_Fits( file, numSurfaces, 9, MAX_SURFACES ) )
		{
			return "a surface count out of range";
		}
		surfaces.SetNum( numSurfaces );
		for( int i = 0; i < surfaces.Num(); i++ )
		{
			surfaces[i].geometry = NULL;
			surfaces[i].shader = NULL;
		}
		for( int i = 0; i < surfaces.Num(); i++ )
		{
			if( CacheFile_BytesLeft( file ) < 4 )
			{
				return "cut short in a surface";
			}
			file->ReadBig( surfaces[i].id );
			idStr materialName;
			if( !CacheFile_ReadString( file, materialName, MAX_NAME ) )
			{
				return "a material name out of range";
			}
			surfaces[i].shader = materialName.IsEmpty() ? NULL : declManager->FindMaterial( materialName );

			bool isGeometry = false;
			if( !readBool( isGeometry ) )
			{
				return "a surface's geometry flag is not 0 or 1";
			}
			if( !isGeometry )
			{
				continue;
			}

			surfaces[i].geometry = R_AllocStaticTriSurf();
			srfTriangles_t& tri = *surfaces[i].geometry;

			const int64 headerBytes = 24 + ( isBfg108 ? ( 4 + 4 ) : ( hasAutoChunkBool ? 5 : 4 ) ) + 8;
			if( CacheFile_BytesLeft( file ) < headerBytes )
			{
				return "cut short in a surface's header";
			}
			file->ReadVec3( tri.bounds[0] );
			file->ReadVec3( tri.bounds[1] );

			if( isBfg108 )
			{
				int ambientViewCount = 0;
				file->ReadBig( ambientViewCount );
			}
			if( !readBool( tri.generateNormals ) || !readBool( tri.tangentsCalculated ) || !readBool( tri.perfectHull ) || !readBool( tri.referencedIndexes ) )
			{
				return "a surface flag is not 0 or 1";
			}
			// WP-G1: isAutoChunked was added in BRM_VERSION_AUTO_CHUNK (112); older caches have none
			tri.isAutoChunked = false;
			if( hasAutoChunkBool && !readBool( tri.isAutoChunked ) )
			{
				return "a surface flag is not 0 or 1";
			}

			int numInFile = 0;
			file->ReadBig( tri.numVerts );
			file->ReadBig( numInFile );
			if( tri.numVerts < 0 || tri.numVerts > MAX_VERTS || ( numInFile != 0 && numInFile != tri.numVerts ) )
			{
				return "a vertex count out of range";
			}
			tri.verts = NULL;
			if( numInFile > 0 )
			{
				if( !CacheFile_Fits( file, tri.numVerts, 32, MAX_VERTS ) )
				{
					return "more vertices than bytes";
				}
				R_AllocStaticTriSurfVerts( &tri, tri.numVerts );
				assert( tri.verts != NULL );
				for( int j = 0; j < tri.numVerts; j++ )
				{
					file->ReadVec3( tri.verts[j].xyz );
					file->ReadBigArray( tri.verts[j].st, 2 );
					file->ReadBigArray( tri.verts[j].normal, 4 );
					file->ReadBigArray( tri.verts[j].tangent, 4 );
					file->ReadBigArray( tri.verts[j].color, sizeof( tri.verts[j].color ) / sizeof( tri.verts[j].color[0] ) );
					file->ReadBigArray( tri.verts[j].color2, sizeof( tri.verts[j].color2 ) / sizeof( tri.verts[j].color2[0] ) );
				}
			}

			const int vertBound = ( tri.verts != NULL ) ? tri.numVerts : 0;
			bool isBfgShadowOnly = false;
			if( magic == BRM_MAGIC_BFG )
			{
				// jmarshall - keep compatibility.
				int numShadowVerts = 0;
				if( CacheFile_BytesLeft( file ) < 4 )
				{
					return "cut short in a surface";
				}
				file->ReadBig( numShadowVerts );
				if( !CacheFile_Fits( file, numShadowVerts, 16, MAX_VERTS ) )
				{
					return "a shadow vertex count out of range";
				}
				for( int j = 0; j < numShadowVerts; j++ )
				{
					idVec4 stub;
					file->ReadVec4( stub );
				}
				isBfgShadowOnly = ( tri.verts == NULL && numShadowVerts > 0 );
				// jmarshall end
			}

			auto readIndexes = [&]( triIndex_t* list, int count, int below ) -> bool
			{
				file->ReadBigArray( list, count );
				for( int j = 0; j < count; j++ )
				{
					if( ( int )list[j] >= below )
					{
						return false;
					}
				}
				return true;
			};

			if( CacheFile_BytesLeft( file ) < 4 )
			{
				return "cut short in a surface";
			}
			file->ReadBig( tri.numIndexes );
			tri.indexes = NULL;
			tri.silIndexes = NULL;
			if( !CacheFile_Fits( file, tri.numIndexes, sizeof( triIndex_t ), MAX_INDEXES ) || ( tri.numIndexes % 3 ) != 0 )
			{
				return "an index count out of range";
			}
			const int fileNumIndexes = tri.numIndexes;
			if( isBfgShadowOnly )
			{
				// Stock Doom 3 BFG _prelight_* shadow-only surfaces discard their shadow vertices above
				// (and some retail BFG mp maps contain an off-by-one cap index == numShadowVerts); skip
				// the dead shadow-volume index payload without allocating GPU buffers or leaving
				// tri.numVerts > 0 with tri.verts == NULL.
				for( int j = 0; j < fileNumIndexes; j++ )
				{
					triIndex_t stub;
					file->ReadBig( stub );
				}
				tri.numIndexes = 0;
				tri.numVerts = 0;
			}
			else if( tri.numIndexes > 0 )
			{
				R_AllocStaticTriSurfIndexes( &tri, tri.numIndexes );
				if( !readIndexes( tri.indexes, tri.numIndexes, vertBound ) )
				{
					return "an index past the vertices";
				}
			}
			if( CacheFile_BytesLeft( file ) < 4 )
			{
				return "cut short in a surface";
			}
			file->ReadBig( numInFile );
			if( numInFile != 0 && numInFile != fileNumIndexes )
			{
				return "a silhouette index count out of range";
			}
			if( numInFile > 0 )
			{
				if( isBfgShadowOnly )
				{
					return "a silhouette index past the vertices";
				}
				if( !CacheFile_Fits( file, tri.numIndexes, sizeof( triIndex_t ), MAX_INDEXES ) )
				{
					return "more silhouette indexes than bytes";
				}
				R_AllocStaticTriSurfSilIndexes( &tri, tri.numIndexes );
				if( !readIndexes( tri.silIndexes, tri.numIndexes, vertBound ) )
				{
					return "a silhouette index past the vertices";
				}
			}

			if( CacheFile_BytesLeft( file ) < 4 )
			{
				return "cut short in a surface";
			}
			file->ReadBig( tri.numMirroredVerts );
			tri.mirroredVerts = NULL;
			if( !CacheFile_Fits( file, tri.numMirroredVerts, sizeof( int ), tri.numVerts ) )
			{
				return "a mirrored vertex count out of range";
			}
			if( tri.numMirroredVerts > 0 )
			{
				R_AllocStaticTriSurfMirroredVerts( &tri, tri.numMirroredVerts );
				file->ReadBigArray( tri.mirroredVerts, tri.numMirroredVerts );
				for( int j = 0; j < tri.numMirroredVerts; j++ )
				{
					if( tri.mirroredVerts[j] < 0 || tri.mirroredVerts[j] >= tri.numVerts )
					{
						return "a mirrored vertex out of range";
					}
				}
			}

			if( CacheFile_BytesLeft( file ) < 4 )
			{
				return "cut short in a surface";
			}
			file->ReadBig( tri.numDupVerts );
			tri.dupVerts = NULL;
			if( !CacheFile_Fits( file, tri.numDupVerts, 2 * sizeof( int ), tri.numVerts ) )
			{
				return "a duplicated vertex count out of range";
			}
			if( tri.numDupVerts > 0 )
			{
				R_AllocStaticTriSurfDupVerts( &tri, tri.numDupVerts );
				file->ReadBigArray( tri.dupVerts, tri.numDupVerts * 2 );
				for( int j = 0; j < tri.numDupVerts * 2; j++ )
				{
					if( tri.dupVerts[j] < 0 || tri.dupVerts[j] >= tri.numVerts )
					{
						return "a duplicated vertex out of range";
					}
				}
			}

			if( magic == BRM_MAGIC_BFG )
			{
				// jmarshall - keep compatibility.
				int numSilEdges = 0;
				if( CacheFile_BytesLeft( file ) < 4 )
				{
					return "cut short in a surface";
				}
				file->ReadBig( numSilEdges );
				if( !CacheFile_Fits( file, numSilEdges, 4 * sizeof( triIndex_t ), MAX_INDEXES ) )
				{
					return "a silhouette edge count out of range";
				}
				for( int j = 0; j < numSilEdges; j++ )
				{
					triIndex_t stub;
					file->ReadBig( stub );
					file->ReadBig( stub );
					file->ReadBig( stub );
					file->ReadBig( stub );
				}
				// jmarshall end
			}

			bool hasDominantTris = false;
			if( !readBool( hasDominantTris ) )
			{
				return "a surface flag is not 0 or 1";
			}
			tri.dominantTris = NULL;
			if( hasDominantTris )
			{
				if( !CacheFile_Fits( file, tri.numVerts, 2 * sizeof( triIndex_t ) + 3 * sizeof( float ), MAX_VERTS ) )
				{
					return "more dominant triangles than bytes";
				}
				R_AllocStaticTriSurfDominantTris( &tri, tri.numVerts );
				assert( tri.dominantTris != NULL );
				for( int j = 0; j < tri.numVerts; j++ )
				{
					file->ReadBig( tri.dominantTris[j].v2 );
					file->ReadBig( tri.dominantTris[j].v3 );
					file->ReadFloat( tri.dominantTris[j].normalizationScale[0] );
					file->ReadFloat( tri.dominantTris[j].normalizationScale[1] );
					file->ReadFloat( tri.dominantTris[j].normalizationScale[2] );
					if( ( int )tri.dominantTris[j].v2 >= tri.numVerts || ( int )tri.dominantTris[j].v3 >= tri.numVerts )
					{
						return "a dominant triangle past the vertices";
					}
				}
			}

			if( magic == BRM_MAGIC_BFG )
			{
				// jmarshall - keep compatibility.
				if( CacheFile_BytesLeft( file ) < 12 )
				{
					return "cut short in a surface";
				}
				int stub;
				file->ReadBig( stub );
				file->ReadBig( stub );
				file->ReadBig( stub );
				// jmarshall end
			}

			// RB: read MOC data (present in legacy BRM v110..v112)
			tri.mocVerts = NULL;
			tri.mocIndexes = NULL;
			if( isLegacyModern )
			{
				int numMocVerts = 0;
				if( CacheFile_BytesLeft( file ) < 4 )
				{
					return "cut short in a surface";
				}
				file->ReadBig( numMocVerts );
				if( !CacheFile_Fits( file, numMocVerts, sizeof( idVec4 ), MAX_VERTS ) )
				{
					return "an occluder vertex count out of range";
				}
				if( numMocVerts > 0 )
				{
					R_AllocStaticTriSurfMocVerts( &tri, numMocVerts );
					for( int j = 0; j < numMocVerts; j++ )
					{
						file->ReadVec4( tri.mocVerts[j] );
					}
				}

				int numMocIndexes = 0;
				if( CacheFile_BytesLeft( file ) < 4 )
				{
					return "cut short in a surface";
				}
				file->ReadBig( numMocIndexes );
				if( !CacheFile_Fits( file, numMocIndexes, sizeof( tri.mocIndexes[0] ), MAX_INDEXES ) )
				{
					return "an occluder index count out of range";
				}
				if( numMocIndexes > 0 )
				{
					R_AllocStaticTriSurfMocIndexes( &tri, numMocIndexes );
					file->ReadBigArray( tri.mocIndexes, numMocIndexes );
					for( int j = 0; j < numMocIndexes; j++ )
					{
						if( tri.mocIndexes[j] >= ( unsigned int )numMocVerts )
						{
							return "an occluder index past its vertices";
						}
					}
				}
			}
			// RB end

			tri.ambientSurface = NULL;
			tri.nextDeferredFree = NULL;
			tri.indexCache = 0;
			tri.ambientCache = 0;
		}

		if( CacheFile_BytesLeft( file ) < 24 + 12 )
		{
			return "cut short after its surfaces";
		}
		file->ReadVec3( bounds[0] );
		file->ReadVec3( bounds[1] );

		file->ReadBig( overlaysAdded );
		file->ReadBig( lastModifiedFrame );
		file->ReadBig( lastArchivedFrame );
		if( !CacheFile_ReadString( file, name, MAX_NAME ) )
		{
			return "a model name out of range";
		}
		if( !readBool( isStaticWorldModel ) || !readBool( defaulted ) || !readBool( purged ) || !readBool( fastLoad ) || !readBool( reloadable )
				|| !readBool( levelLoadReferenced ) || !readBool( hasDrawingSurfaces ) || !readBool( hasInteractingSurfaces ) || !readBool( hasShadowCastingSurfaces ) )
		{
			return "a model flag is not 0 or 1";
		}
		purged = false;
		return NULL;
	};

	const char* refusal = readSurfaces();
	if( refusal != NULL )
	{
		common->Warning( "binary model %s: %s: the cache is not used", file->GetName(), refusal );
		restoreBefore();
		idRenderModelStatic::PurgeModel();
		return false;
	}

	hasOccluderSurfaces = false;
	hasShadowProxySurfaces = false;
	for( int i = 0; i < surfaces.Num(); i++ )
	{
		srfTriangles_t* tri = surfaces[i].geometry;
		if( tri == NULL )
		{
			continue;
		}
		const bool isOcc = ( surfaces[i].shader != NULL && surfaces[i].shader->IsOccluder() );
		if( isOcc )
		{
			hasOccluderSurfaces = true;
		}
		if( surfaces[i].shader != NULL && surfaces[i].shader->IsShadowProxy() )
		{
			hasShadowProxySurfaces = true;
		}
		if( isStaticWorldModel || isOcc )
		{
			R_CreateMaskedOcclusionCullingTris( tri );
		}
		else
		{
			if( tri->mocVerts != NULL )
			{
				Mem_Free( tri->mocVerts );
				tri->mocVerts = NULL;
			}
			if( tri->mocIndexes != NULL )
			{
				Mem_Free( tri->mocIndexes );
				tri->mocIndexes = NULL;
			}
		}
	}

	return true;
}

/*
========================
idRenderModelStatic::WriteBinaryModelWithLength
========================
*/
bool idRenderModelStatic::WriteBinaryModelWithLength( idFile* file, ID_TIME_T sourceTimeStamp, uint64 sourceLength ) const
{
	if( file == NULL )
	{
		common->Printf( "Failed to WriteBinaryModel\n" );
		return false;
	}

	ubcStringPoolBuilder_t strs;
	idList<ubcModelSurfaceDesc_t, TAG_TEMP> surfDescs;
	ubcModelSurfacesPlan_t surfPlan;
	if( !R_PrepareModelSurfacesUBC( surfaces, strs, surfDescs, surfPlan ) )
	{
		common->Warning( "idRenderModelStatic::WriteBinaryModelWithLength(%s): invalid surface geometry", name.c_str() );
		return false;
	}

	ubcBrmsMeta_t meta;
	memset( &meta, 0, sizeof( meta ) );
	meta.bounds[0] = bounds[0][0];
	meta.bounds[1] = bounds[0][1];
	meta.bounds[2] = bounds[0][2];
	meta.bounds[3] = bounds[1][0];
	meta.bounds[4] = bounds[1][1];
	meta.bounds[5] = bounds[1][2];
	meta.numSurfaces = ( uint32_t )surfaces.Num();

	uint32_t mFlags = 0u;
	if( isStaticWorldModel )       { mFlags |= UBC_MODEL_FLAG_STATIC_WORLD; }
	if( defaulted )                { mFlags |= UBC_MODEL_FLAG_DEFAULTED; }
	if( fastLoad )                 { mFlags |= UBC_MODEL_FLAG_FAST_LOAD; }
	if( reloadable )               { mFlags |= UBC_MODEL_FLAG_RELOADABLE; }
	if( levelLoadReferenced )      { mFlags |= UBC_MODEL_FLAG_LEVEL_REFERENCED; }
	if( hasDrawingSurfaces )       { mFlags |= UBC_MODEL_FLAG_HAS_DRAW; }
	if( hasInteractingSurfaces )   { mFlags |= UBC_MODEL_FLAG_HAS_INTERACT; }
	if( hasShadowCastingSurfaces ) { mFlags |= UBC_MODEL_FLAG_HAS_SHADOW; }
	if( hasOccluderSurfaces )      { mFlags |= UBC_MODEL_FLAG_HAS_OCCLUDER; }
	if( hasShadowProxySurfaces )   { mFlags |= UBC_MODEL_FLAG_HAS_SHADOW_PROXY; }
	meta.modelFlags = mFlags;
	meta.overlaysAdded = overlaysAdded;
	meta.lastModifiedFrame = lastModifiedFrame;
	meta.lastArchivedFrame = lastArchivedFrame;
	meta.nameStrOff = strs.Add( name.c_str() );

	const uint16_t totalSections = ( uint16_t )( 2u + surfPlan.numSections ); // META + STRS + surface sections
	const size_t reserveBytes = sizeof( ubcHeader_t ) + ( size_t )totalSections * sizeof( ubcSectionEntry_t ) +
								sizeof( meta ) + ( size_t )strs.Size() + surfPlan.estimatedPayloadBytes;

	idFile_Memory mem( "brms_ubc" );
	idBinContainerWriter writer;
	if( !writer.BeginMemory( &mem, UBC_MODEL_ASSET_BRMS, UBC_BRMS_FORMAT_VERSION, totalSections,
							 UBC_FLAG_FROM_SOURCE_CACHE | UBC_FLAG_ALIGN_64 | UBC_FLAG_SECTION_CRCS,
							 reserveBytes ) )
	{
		return false;
	}
	writer.SetMetadata( 0u, 0ULL, ( int64_t )sourceTimeStamp, ( uint64_t )sourceLength, 0u );

	const uint16_t kMeta = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
	const bool ok =
		writer.WriteSection( "META", &meta, sizeof( meta ), 1, kMeta, 0 ) &&
		writer.WriteSection( "STRS", strs.Data(), strs.Size(), 1, kMeta, 0 ) &&
		R_WriteModelSurfacesUBC( writer, surfaces, surfDescs, surfPlan ) &&
		writer.Commit();
	if( !ok )
	{
		common->Warning( "idRenderModelStatic::WriteBinaryModelWithLength(%s): %s", name.c_str(), writer.GetLastError() );
		return false;
	}

	return R_WriteUbcMemoryToFile( mem, file );
}

/*
========================
idRenderModelStatic::WriteBinaryModel
========================
*/
void idRenderModelStatic::WriteBinaryModel( idFile* file, ID_TIME_T* _timeStamp ) const
{
	const ID_TIME_T ts = ( _timeStamp != NULL ) ? *_timeStamp : timeStamp;
	WriteBinaryModelWithLength( file, ts, 0ULL );
}

// RB begin
void idRenderModelStatic::ExportOBJ( idFile* objFile, idFile* mtlFile, ID_TIME_T* _timeStamp )
{
	if( objFile == NULL || mtlFile == NULL )
	{
		common->Printf( "Failed to ExportOBJ\n" );
		return;
	}

	objFile->Printf( "# generated by %s\n\n", ENGINE_VERSION );

	int numVerts = 0;
	idList< const idMaterial* > materials;

	for( int i = 0; i < surfaces.Num(); i++ )
	{
		// shadow models use numVerts but have no verts
		if( ( surfaces[i].geometry != NULL ) && ( surfaces[i].geometry->numVerts > 0 ) && ( surfaces[i].geometry->numIndexes > 0 ) && ( surfaces[i].geometry->verts != NULL ) )
		{
			objFile->Printf( "o Geometry.%i\n", surfaces[i].id );

			srfTriangles_t& tri = *surfaces[i].geometry;

			if( tri.numVerts > 0 && tri.verts != NULL )
			{
				for( int j = 0; j < tri.numVerts; j++ )
				{
					objFile->Printf( "v %1.6f %1.6f %1.6f\n", tri.verts[j].xyz.x, tri.verts[j].xyz.y, tri.verts[j].xyz.z );
				}

				for( int j = 0; j < tri.numVerts; j++ )
				{
					const idVec2 vST =  tri.verts[j].GetTexCoord();

					objFile->Printf( "vt %1.6f %1.6f\n", vST.x, 1.0f - vST.y );
				}

				for( int j = 0; j < tri.numVerts; j++ )
				{
					const idVec3 n = tri.verts[j].GetNormalRaw();

					objFile->Printf( "vn %1.6f %1.6f %1.6f\n", n.x, n.y, n.z );
				}
			}

			if( surfaces[i].shader != NULL && surfaces[i].shader->GetName() != NULL )
			{
				objFile->Printf( "usemtl %s\n", surfaces[i].shader->GetName() );

				materials.AddUnique( surfaces[i].shader );
			}

			objFile->Printf( "s 1\n" );

			for( int j = 0; j < tri.numIndexes; j += 3 )
			{
				objFile->Printf( "f %i/%i/%i %i/%i/%i %i/%i/%i\n",
								 tri.indexes[j + 2] + 1 + numVerts,
								 tri.indexes[j + 2] + 1 + numVerts,
								 tri.indexes[j + 2] + 1 + numVerts,

								 tri.indexes[j + 1] + 1 + numVerts,
								 tri.indexes[j + 1] + 1 + numVerts,
								 tri.indexes[j + 1] + 1 + numVerts,

								 tri.indexes[j + 0] + 1 + numVerts,
								 tri.indexes[j + 0] + 1 + numVerts,
								 tri.indexes[j + 0] + 1 + numVerts );
			}

			objFile->Printf( "\n" );

			numVerts += tri.numVerts;
		}
	}

	for( int i = 0; i < materials.Num(); i++ )
	{
		const idMaterial* material = materials[i];

		mtlFile->Printf( "newmtl %s\n", material->GetName() );

		if( material->GetFastPathDiffuseImage() )
		{
			idStr path = material->GetFastPathDiffuseImage()->GetName();
			path.SlashesToBackSlashes();
			path.DefaultFileExtension( ".tga" );

			mtlFile->Printf( "\tmap_Kd //..\\..\\..\\%s\n", path.c_str() );
		}
		else if( material->GetEditorImage() )
		{
			idStr path = material->GetEditorImage()->GetName();
			path.SlashesToBackSlashes();
			path.DefaultFileExtension( ".tga" );

			mtlFile->Printf( "\tmap_Kd //..\\..\\..\\%s\n", path.c_str() );
		}


		mtlFile->Printf( "\n" );
	}
}
// RB end

/*
================
idRenderModelStatic::LoadModel
================
*/
void idRenderModelStatic::LoadModel()
{
	PurgeModel();
	InitFromFile( name, nullptr );
}

/*
================
idRenderModelStatic::InitEmpty
================
*/
void idRenderModelStatic::InitEmpty( const char* fileName )
{
	// model names of the form _area* are static parts of the
	// world, and have already been considered for optimized shadows
	// other model names are inline entity models, and need to be
	// shadowed normally
	if( !idStr::Cmpn( fileName, "_area", 5 ) )
	{
		isStaticWorldModel = true;
	}
	else
	{
		isStaticWorldModel = false;
	}

	name = fileName;
	reloadable = false;	// if it didn't come from a file, we can't reload it
	PurgeModel();
	referencedSurfaces = false;
	purged = false;
	bounds.Zero();
}

/*
================
idRenderModelStatic::AddSurface
================
*/
void idRenderModelStatic::AddSurface( modelSurface_t surface )
{
	surfaces.Append( surface );
	if( surface.geometry )
	{
		bounds += surface.geometry->bounds;
	}
	if( surface.shader != NULL && surface.shader->IsOccluder() )
	{
		hasOccluderSurfaces = true;
	}
	if( surface.shader != NULL && surface.shader->IsShadowProxy() )
	{
		hasShadowProxySurfaces = true;
	}
}

/*
================
idRenderModelStatic::Name
================
*/
const char* idRenderModelStatic::Name() const
{
	return name;
}

/*
================
idRenderModelStatic::Timestamp
================
*/
ID_TIME_T idRenderModelStatic::Timestamp() const
{
	return timeStamp;
}

// RB begin
ID_TIME_T idRenderModelStatic::DeclTimestamp() const
{
	return declTimeStamp;
}

const char* idRenderModelStatic::GetModelDefName() const
{
	return declModelDefName;
}
// RB end

/*
================
idRenderModelStatic::NumSurfaces
================
*/
int idRenderModelStatic::NumSurfaces() const
{
	return surfaces.Num();
}

/*
================
idRenderModelStatic::NumBaseSurfaces
================
*/
int idRenderModelStatic::NumBaseSurfaces() const
{
	return surfaces.Num() - overlaysAdded;
}

/*
================
idRenderModelStatic::Surface
================
*/
const modelSurface_t* idRenderModelStatic::Surface( int surfaceNum ) const
{
	return &surfaces[surfaceNum];
}

/*
================
idRenderModelStatic::AllocSurfaceTriangles
================
*/
srfTriangles_t* idRenderModelStatic::AllocSurfaceTriangles( int numVerts, int numIndexes ) const
{
	srfTriangles_t* tri = R_AllocStaticTriSurf();
	R_AllocStaticTriSurfVerts( tri, numVerts );
	R_AllocStaticTriSurfIndexes( tri, numIndexes );
	return tri;
}

/*
================
idRenderModelStatic::FreeSurfaceTriangles
================
*/
void idRenderModelStatic::FreeSurfaceTriangles( srfTriangles_t* tris ) const
{
	if( referencedSurfaces || IsBinaryPooledTri( tris ) )
	{
		if( tris != NULL )
		{
			R_FreeStaticTriSurfVertexCaches( tris );
		}
		return;
	}
	R_FreeStaticTriSurf( tris );
}

/*
================
idRenderModelStatic::IsStaticWorldModel
================
*/
int idRenderModelStatic::NumLods() const
{
	int count = 0;
	while( count < 3 && lodModels[count] != NULL )
	{
		count++;
	}
	return count;
}

idRenderModel* idRenderModelStatic::Lod( int level )
{
	return level > 0 && level <= NumLods() ? lodModels[level - 1] : this;
}

void idRenderModelStatic::SetLod( int level, idRenderModel* model )
{
	assert( level >= 1 && level <= 3 );
	if( lodModels[level - 1] != model )
	{
		lodModels[level - 1] = model;
		if( reloadable && !name.IsEmpty() )
		{
			r_modelReloadGen.Increment();
		}
	}
}

bool idRenderModelStatic::IsStaticWorldModel() const
{
	return isStaticWorldModel;
}

/*
================
idRenderModelStatic::IsDynamicModel
================
*/
dynamicModel_t idRenderModelStatic::IsDynamicModel() const
{
	// dynamic subclasses will override this
	return DM_STATIC;
}

/*
================
idRenderModelStatic::IsReloadable
================
*/
bool idRenderModelStatic::IsReloadable() const
{
	return reloadable;
}

/*
================
idRenderModelStatic::Bounds
================
*/
idBounds idRenderModelStatic::Bounds( const struct renderEntity_s* mdef ) const
{
	return bounds;
}

/*
================
idRenderModelStatic::DepthHack
================
*/
float idRenderModelStatic::DepthHack() const
{
	return 0.0f;
}

/*
================
idRenderModelStatic::InstantiateDynamicModel
================
*/
idRenderModel* idRenderModelStatic::InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel )
{
	if( cachedModel )
	{
		delete cachedModel;
		cachedModel = NULL;
	}
	common->Error( "InstantiateDynamicModel called on static model '%s'", name.c_str() );
	return NULL;
}

/*
================
idRenderModelStatic::NumJoints
================
*/
int idRenderModelStatic::NumJoints() const
{
	return 0;
}

/*
================
idRenderModelStatic::GetJoints
================
*/
const idMD5Joint* idRenderModelStatic::GetJoints() const
{
	return NULL;
}

/*
================
idRenderModelStatic::GetJointHandle
================
*/
jointHandle_t idRenderModelStatic::GetJointHandle( const char* name ) const
{
	return INVALID_JOINT;
}

/*
================
idRenderModelStatic::GetJointName
================
*/
const char* idRenderModelStatic::GetJointName( jointHandle_t handle ) const
{
	return "";
}

/*
================
idRenderModelStatic::GetDefaultPose
================
*/
const idJointQuat* idRenderModelStatic::GetDefaultPose() const
{
	return NULL;
}

/*
================
idRenderModelStatic::NearestJoint
================
*/
int idRenderModelStatic::NearestJoint( int surfaceNum, int a, int b, int c ) const
{
	return INVALID_JOINT;
}


//=====================================================================


/*
================
SortStaticModelSurfaces

WP-G2 ( Track G-Core ): the canonical FinishSurfaces order for a static prop
model. MC_OPAQUE surfaces group by material name (ASLR-invariant across .brm
cache runs, so auto-chunk groups stay contiguous for RB_JoinTouching);
MC_PERFORATED and MC_TRANSLUCENT surfaces keep the exact authoring order (the
name key is empty for them and surf.id restores the original sequence).
================
*/
static int SortStaticModelSurfaces( const void* a, const void* b )
{
	const modelSurface_t*	s1 = ( const modelSurface_t* )a;
	const modelSurface_t*	s2 = ( const modelSurface_t* )b;

	if( s1->shader->Coverage() != s2->shader->Coverage() )
	{
		return ( s1->shader->Coverage() < s2->shader->Coverage() ) ? -1 : 1;
	}
	if( s1->shader->Coverage() == MC_OPAQUE )
	{
		const int cmp = idStr::Cmp( s1->shader->GetName(), s2->shader->GetName() );
		if( cmp != 0 )
		{
			return ( cmp < 0 ) ? -1 : 1;
		}
	}
	if( s1->id != s2->id )
	{
		return ( s1->id < s2->id ) ? -1 : 1;
	}
	return 0;
}

/*
================
idRenderModelStatic::FinishSurfaces

The mergeShadows option allows surfaces with different textures to share
silhouette edges for shadow calculation, instead of leaving shared edges
hanging.

If any of the original shaders have the noSelfShadow flag set, the surfaces
can't be merged, because they will need to be drawn in different order.

If there is only one surface, a separate merged surface won't be generated.

A model with multiple surfaces can't later have a skinned shader change the
state of the noSelfShadow flag.

-----------------

Creates mirrored copies of two sided surfaces with normal maps, which would
otherwise light funny.

Extends the bounds of deformed surfaces so they don't cull incorrectly at screen edges.

================
*/
void idRenderModelStatic::FinishSurfaces( bool useMikktspace )
{
	int			i;
	int			totalVerts, totalIndexes;

	hasDrawingSurfaces = false;
	hasInteractingSurfaces = false;
	hasShadowCastingSurfaces = false;
	hasOccluderSurfaces = false;
	hasShadowProxySurfaces = false;
	purged = false;

	// make sure we don't have a huge bounds even if we don't finish everything
	bounds.Zero();


	if( surfaces.Num() == 0 )
	{
		return;
	}

	// renderBump doesn't care about most of this
	if( fastLoad )
	{
		bounds.Zero();
		for( i = 0; i < surfaces.Num(); i++ )
		{
			const modelSurface_t*	surf = &surfaces[i];

			R_BoundTriSurf( surf->geometry );
			bounds.AddBounds( surf->geometry->bounds );
		}

		return;
	}

	// cleanup all the final surfaces, but don't create sil edges
	totalVerts = 0;
	totalIndexes = 0;

	// decide if we are going to merge all the surfaces into one shadower
	int	numOriginalSurfaces = surfaces.Num();

	// make sure there aren't any NULL shaders or geometry
	for( i = 0; i < numOriginalSurfaces; i++ )
	{
		const modelSurface_t*	surf = &surfaces[i];

		if( surf->geometry == NULL || surf->shader == NULL )
		{
			MakeDefaultModel();
			common->Error( "Model %s, surface %i had NULL geometry", name.c_str(), i );
		}
		if( surf->shader == NULL )
		{
			MakeDefaultModel();
			common->Error( "Model %s, surface %i had NULL shader", name.c_str(), i );
		}
	}

	// duplicate and reverse triangles for two sided bump mapped surfaces
	// note that this won't catch surfaces that have their shaders dynamically
	// changed, and won't work with animated models.
	// It is better to create completely separate surfaces, rather than
	// add vertexes and indexes to the existing surface, because the
	// tangent generation wouldn't like the acute shared edges
	for( i = 0; i < numOriginalSurfaces; i++ )
	{
		const modelSurface_t*	surf = &surfaces[i];

		if( surf->shader->ShouldCreateBackSides() && !( surf->geometry->tangentsCalculated && surf->geometry->silIndexes != NULL ) )
		{
			srfTriangles_t* newTri;

			newTri = R_CopyStaticTriSurf( surf->geometry );
			R_ReverseTriangles( newTri );

			modelSurface_t	newSurf;

			// WP-G1: the copy has tangentsCalculated = false and no silIndexes, so the cleanup loop
			// below derives the back side's tangents cleanly; an auto-chunked source was already
			// mirror-split, so the copy cannot exceed the 65,535-vert limit either
			newSurf.id = this->NumSurfaces();
			newSurf.shader = surf->shader;
			newSurf.geometry = newTri;

			AddSurface( newSurf );
		}
	}

	// clean the surfaces
	for( i = 0; i < surfaces.Num(); i++ )
	{
		const modelSurface_t*	surf = &surfaces[i];

		bool mikktspace = useMikktspace || surf->shader->UseMikkTSpace();

		// WP-G1: a surface finalized by 32-bit staging already has valid normals, tangents, and silIndexes;
		// re-running R_CleanupTriangles would clear/overwrite smoothed tangents or recompute across chunk seams
		const bool preCleaned = surf->geometry->tangentsCalculated && surf->geometry->silIndexes != NULL;
		if( !preCleaned )
		{
			const bool skipMirrored = R_DeformSkipsMirroredVertSplit( surf->shader );
			R_CleanupTriangles( surf->geometry, surf->geometry->generateNormals, true, surf->shader->UseUnsmoothedTangents(), mikktspace, skipMirrored );
		}
		if( isStaticWorldModel || surf->shader->IsOccluder() )
		{
			R_CreateMaskedOcclusionCullingTris( surf->geometry );
		}
		if( surf->shader->SurfaceCastsShadow() )
		{
			totalVerts += surf->geometry->numVerts;
			totalIndexes += surf->geometry->numIndexes;
		}
	}

	// add up the total surface area for development information
	for( i = 0; i < surfaces.Num(); i++ )
	{
		const modelSurface_t*	surf = &surfaces[i];
		srfTriangles_t*	tri = surf->geometry;

		for( int j = 0; j < tri->numIndexes; j += 3 )
		{
			float	area = idWinding::TriangleArea( tri->verts[tri->indexes[j]].xyz,
													tri->verts[tri->indexes[j + 1]].xyz,  tri->verts[tri->indexes[j + 2]].xyz );
			const_cast<idMaterial*>( surf->shader )->AddToSurfaceArea( area );
		}
	}

	// set flags for whole-model rejection
	for( i = 0; i < surfaces.Num(); i++ )
	{
		const modelSurface_t*	surf = &surfaces[i];
		if( surf->shader->IsDrawn() )
		{
			hasDrawingSurfaces = true;
		}
		if( surf->shader->SurfaceCastsShadow() )
		{
			hasShadowCastingSurfaces = true;
		}
		if( surf->shader->ReceivesLighting() )
		{
			hasInteractingSurfaces = true;
		}
		if( surf->shader->IsOccluder() )
		{
			hasOccluderSurfaces = true;
		}
		if( surf->shader->IsShadowProxy() )
		{
			hasShadowProxySurfaces = true;
		}
		if( strstr( surf->shader->GetName(), "trigger" ) )
		{
			static int breakHere;
			breakHere++;
		}
	}

	// WP-G2: canonical surface order for static prop models (never world areas, never animated
	// DM_CACHED models — those rely on surfaces[i].id == i in UpdateSurface)
	if( !isStaticWorldModel && IsDynamicModel() == DM_STATIC && surfaces.Num() > 1 )
	{
		qsort( surfaces.Ptr(), surfaces.Num(), sizeof( modelSurface_t ), SortStaticModelSurfaces );
	}

	// calculate the bounds
	R_BoundModelSurfaces( surfaces.Ptr(), surfaces.Num(), bounds );
}

/*
================
R_BoundModelSurfaces

The model bounds FinishSurfaces derives: the union of the surfaces' triangle bounds,
which R_BoundTriSurf must already have set, after widening in place the bounds of
every surface whose material deforms.

idRenderWorldLocal::ParseModel runs it on the absolute vertices of a world area model
before it moves them to the area's chunk origin, so the area's global bounds come from
this one copy and stay what they were before the move.
================
*/
void R_BoundModelSurfaces( const modelSurface_t* surfaces, int numSurfaces, idBounds& bounds )
{
	if( numSurfaces == 0 )
	{
		bounds.Zero();
	}
	else
	{
		bounds.Clear();
		for( int i = 0; i < numSurfaces; i++ )
		{
			const modelSurface_t*	surf = &surfaces[i];

			// if the surface has a deformation, increase the bounds
			// the amount here is somewhat arbitrary, designed to handle
			// autosprites and flares, but could be done better with exact
			// deformation information.
			// Note that this doesn't handle deformations that are skinned in
			// at run time...
			if( surf->shader->Deform() != DFRM_NONE )
			{
				srfTriangles_t*	tri = surf->geometry;
				idVec3	mid = ( tri->bounds[1] + tri->bounds[0] ) * 0.5f;
				float	radius = ( tri->bounds[0] - mid ).Length();
				radius += 20.0f;

				tri->bounds[0][0] = mid[0] - radius;
				tri->bounds[0][1] = mid[1] - radius;
				tri->bounds[0][2] = mid[2] - radius;

				tri->bounds[1][0] = mid[0] + radius;
				tri->bounds[1][1] = mid[1] + radius;
				tri->bounds[1][2] = mid[2] + radius;
			}

			// add to the model bounds
			bounds.AddBounds( surf->geometry->bounds );

		}
	}
}

//=============================================================================

// WP-AD2: atomically incremented when a named reloadable model is purged/reloaded/re-LODed so render worlds re-sync cached hModel flags in cullHot
idSysInterlockedInteger r_modelReloadGen;

/*
================
idRenderModelStatic::PurgeModel
================
*/
void idRenderModelStatic::PurgeModel()
{
#if !defined( DMAP )
	if( ssrRtCached )
	{
		backEnd.SsrRtInvalidateModel( ssrRtModelId.load( std::memory_order_relaxed ), ssrRtGeomGen );
		ssrRtCached = false;
	}
	ssrRtGeomGen++;
#endif
	// Only named reloadable file-backed models invalidate cullHot; dynamic snapshots (including unnamed liquid/MD3 snapshots
	// freed inside parallel R_AddSingleModel jobs) have reloadable == false or empty name.
	if( reloadable && !name.IsEmpty() )
	{
		r_modelReloadGen.Increment();
	}
	const uintptr_t slabBegin = reinterpret_cast<uintptr_t>( binarySlab.Data() );
	const uintptr_t slabEnd = slabBegin + binarySlab.Size();
	for( int i = 0; i < surfaces.Num(); i++ )
	{
		modelSurface_t* surf = &surfaces[i];

		if( surf->geometry )
		{
			if( referencedSurfaces )
			{
				R_FreeStaticTriSurfVertexCaches( surf->geometry );
			}
			else if( IsBinaryPooledTri( surf->geometry ) )
			{
				/* cleaned in binaryTriPool loop below */
			}
			else
			{
				R_FreeStaticTriSurf( surf->geometry );
			}
		}
	}
	surfaces.Clear();
	if( binaryTriPool != NULL )
	{
		for( int i = 0; i < binaryTriPoolCount; i++ )
		{
			srfTriangles_t& tri = binaryTriPool[i];
			R_FreeStaticTriSurfVertexCaches( &tri );
			if( tri.mocVerts != NULL )
			{
				const uintptr_t mp = reinterpret_cast<uintptr_t>( tri.mocVerts );
				if( mp < slabBegin || mp >= slabEnd )
				{
					Mem_Free( tri.mocVerts );
				}
				tri.mocVerts = NULL;
			}
			if( tri.mocIndexes != NULL )
			{
				const uintptr_t mp = reinterpret_cast<uintptr_t>( tri.mocIndexes );
				if( mp < slabBegin || mp >= slabEnd )
				{
					Mem_Free( tri.mocIndexes );
				}
				tri.mocIndexes = NULL;
			}
		}
		Mem_Free( binaryTriPool );
		binaryTriPool = NULL;
		binaryTriPoolCount = 0;
		binaryTriPoolBytes = 0;
	}
	binarySlab.Reset();
	referencedSurfaces = false;
	hasOccluderSurfaces = false;
	hasShadowProxySurfaces = false;

	if( jointsInverted != NULL )
	{
		Mem_Free( jointsInverted );
		jointsInverted = NULL;
	}

	purged = true;
}

/*
==============
idRenderModelStatic::FreeVertexCache

We are about to restart the vertex cache, so dump everything
==============
*/
void idRenderModelStatic::FreeVertexCache()
{
	for( int j = 0; j < surfaces.Num(); j++ )
	{
		srfTriangles_t* tri = surfaces[j].geometry;
		if( tri == NULL )
		{
			continue;
		}
		R_FreeStaticTriSurfVertexCaches( tri );
	}
}

/*
================
idRenderModelStatic::IsLoaded
================
*/
bool idRenderModelStatic::IsLoaded()
{
	return !purged;
}

/*
================
idRenderModelStatic::SetLevelLoadReferenced
================
*/
void idRenderModelStatic::SetLevelLoadReferenced( bool referenced )
{
	levelLoadReferenced = referenced;
}

/*
================
idRenderModelStatic::IsLevelLoadReferenced
================
*/
bool idRenderModelStatic::IsLevelLoadReferenced()
{
	return levelLoadReferenced;
}

/*
=================
idRenderModelStatic::TouchData
=================
*/
void idRenderModelStatic::TouchData()
{
	for( int i = 0; i < surfaces.Num(); i++ )
	{
		const modelSurface_t*	surf = &surfaces[i];

		// re-find the material to make sure it gets added to the
		// level keep list
		declManager->FindMaterial( surf->shader->GetName() );
	}
}

/*
=================
idRenderModelStatic::CreateBuffers
=================
*/
void idRenderModelStatic::CreateBuffers( nvrhi::ICommandList* commandList )
{
}

/*
=================
idRenderModelStatic::DeleteSurfaceWithId
=================
*/
bool idRenderModelStatic::DeleteSurfaceWithId( int id )
{
	int i;

	for( i = 0; i < surfaces.Num(); i++ )
	{
		if( surfaces[i].id == id )
		{
			if( surfaces[i].geometry )
			{
				if( referencedSurfaces || IsBinaryPooledTri( surfaces[i].geometry ) )
				{
					R_FreeStaticTriSurfVertexCaches( surfaces[i].geometry );
				}
				else
				{
					R_FreeStaticTriSurf( surfaces[i].geometry );
				}
			}
			surfaces.RemoveIndex( i );
			return true;
		}
	}
	return false;
}

/*
=================
idRenderModelStatic::DeleteSurfacesWithNegativeId
=================
*/
void idRenderModelStatic::DeleteSurfacesWithNegativeId()
{
	for( int i = 0; i < surfaces.Num(); i++ )
	{
		if( surfaces[i].id < 0 )
		{
			if( surfaces[i].geometry )
			{
				if( referencedSurfaces || IsBinaryPooledTri( surfaces[i].geometry ) )
				{
					R_FreeStaticTriSurfVertexCaches( surfaces[i].geometry );
				}
				else
				{
					R_FreeStaticTriSurf( surfaces[i].geometry );
				}
			}
			surfaces.RemoveIndex( i );
			i--;
		}
	}
}

/*
=================
idRenderModelStatic::FindSurfaceWithId
=================
*/
bool idRenderModelStatic::FindSurfaceWithId( int id, int& surfaceNum ) const
{
	for( int i = 0; i < surfaces.Num(); i++ )
	{
		if( surfaces[i].id == id )
		{
			surfaceNum = i;
			return true;
		}
	}
	return false;
}
