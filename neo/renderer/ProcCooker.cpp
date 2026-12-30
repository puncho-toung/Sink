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

#include "ProcCooker.h"
#include "DestructCooker.h"
#include "Model_local.h"
#include "../framework/BinaryContainer.h"
#include "../framework/Prefetch.h"
#include "../idlib/hashing/FNV64.h"
#include "../sound/snd_acousticfile.h"

#include <climits>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

// Moved from RenderWorld_load.cpp so both RBDoom3BFG and rbdmap share them.
idCVar r_areaTangents( "r_areaTangents", "1", CVAR_RENDERER | CVAR_BOOL,
					   "derive a world area's tangents across its surfaces, so a seam's two copies of a vertex agree; 0 = per surface" );
idCVar r_areaTangentsLog( "r_areaTangentsLog", "0", CVAR_RENDERER | CVAR_BOOL,
						  "print, per world area at load, the vertex copies another surface holds at the same place and how many differ in tangent" );
idCVar proc_writeBinary( "proc_writeBinary", "0", CVAR_RENDERER | CVAR_BOOL,
						 "write maps/<map>.proc directly in UBC1 BPRC v2 format (0 = text .proc + generated .bproc cache)" );
idCVar proc_binaryVerify( "proc_binaryVerify", "0", CVAR_RENDERER | CVAR_BOOL,
						  "verify newly written BPRC v2 buffers in memory before atomic commit" );

namespace
{

// Exact 15-entry WP-SL5/SJ4-A known-section allowlist (includes 'SHRL' and 'DSTR', excludes 'SHAD').
static const char* const kBprcKnownFourCCs[ BPRC_KNOWN_SECTION_COUNT ] =
{
	BPRC_SEC_HEAD,
	BPRC_SEC_NODE,
	BPRC_SEC_PORT,
	BPRC_SEC_STRT,
	BPRC_SEC_MATS,
	BPRC_SEC_MODL,
	BPRC_SEC_SURF,
	BPRC_SEC_VERT,
	BPRC_SEC_INDX,
	BPRC_SEC_AUXV,
	BPRC_SEC_MOCG,
	BPRC_SEC_EMIS,
	BPRC_SEC_DECL,
	BPRC_SEC_SHRL,
	BPRC_SEC_DSTR
};

void SetErrFmt( idStr* outError, const char* fmt, ... )
{
	if( outError == NULL )
	{
		return;
	}
	char buf[ 512 ];
	va_list args;
	va_start( args, fmt );
	idStr::vsnPrintf( buf, sizeof( buf ), fmt, args );
	va_end( args );
	buf[ sizeof( buf ) - 1 ] = '\0';
	*outError = buf;
}

bool ValidateStrtRef( const byte* strt, uint64_t strtSize, uint32_t offset, uint32_t length, bool allowEmpty ) noexcept
{
	if( !allowEmpty && length == 0 )
	{
		return false;
	}
	if( strt == NULL || ( uint64_t )offset >= strtSize )
	{
		return false;
	}
	if( ( uint64_t )length >= strtSize - ( uint64_t )offset )
	{
		return false;
	}
	const byte* s = strt + offset;
	if( s[ length ] != 0u )
	{
		return false;
	}
	if( length > 0u && std::memchr( s, '\0', ( size_t )length ) != NULL )
	{
		return false;
	}
	return true;
}

bool AllFinite( const float* v, int count ) noexcept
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

bool AllFiniteDouble( const double* v, int count ) noexcept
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

uint64_t FNV64_UpdateDouble( uint64_t h, double v ) noexcept
{
	if( v == 0.0 )
	{
		v = 0.0;
	}
	uint64_t bits = 0ULL;
	std::memcpy( &bits, &v, sizeof( bits ) );
	return FNV64_UpdateU64( h, bits );
}

// Exact idLexer::ParseFloat() + idToken::NumberValue() (Token.cpp:71-130) accumulation loop.
float ParseCanonicalTokenFloat( const char* s ) noexcept
{
	if( s == NULL || s[ 0 ] == '\0' )
	{
		return 0.0f;
	}

	const char* p = s;
	bool neg = false;
	if( *p == '-' )
	{
		neg = true;
		++p;
	}
	else if( *p == '+' )
	{
		++p;
	}

	bool hasFloatSyntax = false;
	for( const char* q = p; *q != '\0'; ++q )
	{
		if( *q == '.' || *q == 'e' || *q == 'E' )
		{
			hasFloatSyntax = true;
			break;
		}
	}

	if( hasFloatSyntax )
	{
		double floatvalue = 0.0;
		while( *p && *p != '.' && *p != 'e' && *p != 'E' )
		{
			floatvalue = floatvalue * 10.0 + ( double )( *p - '0' );
			++p;
		}
		if( *p == '.' )
		{
			++p;
			double m = 0.1;
			for( ; *p && *p != 'e' && *p != 'E'; ++p )
			{
				floatvalue = floatvalue + ( double )( *p - '0' ) * m;
				m *= 0.1;
			}
		}
		if( *p == 'e' || *p == 'E' )
		{
			++p;
			bool div = false;
			if( *p == '-' )
			{
				div = true;
				++p;
			}
			else if( *p == '+' )
			{
				div = false;
				++p;
			}
			int powVal = 0;
			for( ; *p; ++p )
			{
				powVal = powVal * 10 + ( int )( *p - '0' );
			}
			double m = 1.0;
			for( int i = 0; i < powVal; ++i )
			{
				m *= 10.0;
			}
			if( div )
			{
				floatvalue /= m;
			}
			else
			{
				floatvalue *= m;
			}
		}
		const float res = ( float )floatvalue;
		return neg ? -res : res;
	}

	uint32_t intvalue = 0;
	while( *p )
	{
		intvalue = intvalue * 10u + ( uint32_t )( *p - '0' );
		++p;
	}
	const float res = ( float )( double )intvalue;
	return neg ? -res : res;
}

bool WriteMemoryBufferAtomic( const char* relPath, const char* basePath, const void* data, size_t size, bool durableSync, idStr* outError )
{
	idAtomicFileStage stage;
	if( !stage.BeginRelative( relPath, basePath, durableSync ) )
	{
		SetErrFmt( outError, "idAtomicFileStage::BeginRelative failed for '%s'", relPath ? relPath : "" );
		return false;
	}
	idFile* stagedFp = stage.DetachFile();
	if( stagedFp == NULL )
	{
		stage.Abort();
		SetErrFmt( outError, "idAtomicFileStage::DetachFile returned NULL for '%s'", relPath ? relPath : "" );
		return false;
	}

	idFile_WriteBuffer bufferedFile;
	bufferedFile.Init( stagedFp );

	if( size > 0u )
	{
		const byte* p = ( const byte* )data;
		size_t remaining = size;
		while( remaining > 0u )
		{
			const size_t chunk = ( remaining > ( size_t )( 16 * 1024 * 1024 ) ) ? ( size_t )( 16 * 1024 * 1024 ) : remaining;
			if( bufferedFile.Write( p, ( int )chunk ) != ( int )chunk )
			{
				bufferedFile.Abort();
				stage.Abort();
				SetErrFmt( outError, "short write staging '%s'", relPath ? relPath : "" );
				return false;
			}
			p += chunk;
			remaining -= chunk;
		}
	}

	const bool doSync = stage.IsDurableSync() && AtomicFileStage_IsToolMode() && bc_atomicSync.GetBool();
	const bool flushed = doSync ? bufferedFile.SyncChecked() : bufferedFile.FlushChecked();
	if( !flushed )
	{
		bufferedFile.Abort();
		stage.Abort();
		SetErrFmt( outError, "FlushChecked/SyncChecked failed for '%s'", relPath ? relPath : "" );
		return false;
	}
	if( !bufferedFile.Close() )
	{
		stage.Abort();
		SetErrFmt( outError, "bufferedFile.Close failed for '%s'", relPath ? relPath : "" );
		return false;
	}
	if( !stage.CommitClosed() )
	{
		SetErrFmt( outError, "idAtomicFileStage::CommitClosed failed for '%s'", relPath ? relPath : "" );
		return false;
	}
	return true;
}

struct bprocPackedData_t
{
	bprocHead_t                           head;
	uint32_t                              assetFlags = 0u;
	uint64_t                              contentHash64 = 0ULL;
	uint16_t                              sectionCount = 0u;

	std::vector<bprocDiskNode_t>          nodes;
	bprocPortalHead_t                     portHead;
	std::vector<bprocDiskPortal_t>        portals;
	std::vector<float>                    portalPoints;
	std::vector<char>                     strt;
	std::vector<bprocStringRef_t>         mats;
	std::vector<const char*>              matNamePtrs;
	std::vector<bprocDiskModel_t>         models;
	std::vector<bprocDiskSurface_t>       surfs;
	std::vector<idDrawVert>               verts;
	bprocIndxHead_t                       indxHead;
	std::vector<triIndex_t>               indexes;
	std::vector<triIndex_t>               silIndexes;
	bprocAuxvHead_t                       auxvHead;
	std::vector<dominantTri_t>            domTris;
	std::vector<int32_t>                  mirroredVerts;
	std::vector<int32_t>                  dupVerts;
	bprocMocHead_t                        mocHead;
	std::vector<idVec4>                   mocVerts;
	std::vector<uint32_t>                 mocIndexes;
	bprocEmisHead_t                       emisHead;
	std::vector<bprocDiskEmissivePanel_t> emisPanels;
	std::vector<bprocAreaSurfPair_t>      emisSurfs;
	bprocDeclHead_t                       declHead;
	std::vector<bprocDiskDecalProj_t>     declProjs;
	std::vector<bprocAreaSurfPair_t>      declSurfs;
	std::vector<bprocAreaSurfPair_t>      declFallbackSurfs;
	bprocShrlHead_t                       shrlHead;
	std::vector<bprocStringRef_t>         shrlChunkRefs;
	std::vector<const char*>              shrlChunkNamePtrs;
	std::vector<bprocDiskSharePlace_t>    shrlPlaces;
	std::vector<bprocDiskShareAreaBounds_t> shrlAreaBounds;
	std::vector<uint8_t>                  dstrBytes;
	uint32_t                              dstrNumObjects = 0u;

	bool hasAuxv = false;
	bool hasMocg = false;
	bool hasEmis = false;
	bool hasDecl = false;
	bool hasShrl = false;
	bool hasDstr = false;
};

bool BuildPackedBprocData( const procCookedWorld_t& world, bprocPackedData_t& out, idStr* outError )
{
	std::memset( &out.head, 0, sizeof( out.head ) );
	std::memset( &out.portHead, 0, sizeof( out.portHead ) );
	std::memset( &out.indxHead, 0, sizeof( out.indxHead ) );
	std::memset( &out.auxvHead, 0, sizeof( out.auxvHead ) );
	std::memset( &out.mocHead, 0, sizeof( out.mocHead ) );
	std::memset( &out.emisHead, 0, sizeof( out.emisHead ) );
	std::memset( &out.declHead, 0, sizeof( out.declHead ) );
	std::memset( &out.shrlHead, 0, sizeof( out.shrlHead ) );

	if( world.procSourceVersion != 3u && world.procSourceVersion != 4u && world.procSourceVersion != 5u )
	{
		SetErrFmt( outError, "invalid procSourceVersion %u", ( unsigned int )world.procSourceVersion );
		return false;
	}
	if( world.numPortalAreas > ( uint32_t )PROC_MAX_AREA_CHUNKS )
	{
		SetErrFmt( outError, "numPortalAreas %u exceeds PROC_MAX_AREA_CHUNKS", ( unsigned int )world.numPortalAreas );
		return false;
	}
	if( world.nodes.size() > ( size_t )BPRC_MAX_AREA_NODES )
	{
		SetErrFmt( outError, "numAreaNodes %llu exceeds limit", ( unsigned long long )world.nodes.size() );
		return false;
	}
	if( world.numPortalAreas == 0u && ( !world.portals.empty() || !world.nodes.empty() ) )
	{
		SetErrFmt( outError, "numPortalAreas == 0 with non-empty portals or nodes" );
		return false;
	}
	if( world.numPortalAreas > 0u && world.nodes.empty() )
	{
		SetErrFmt( outError, "numPortalAreas > 0 with 0 areaNodes" );
		return false;
	}

	std::unordered_map<std::string, bprocStringRef_t> strtMap;
	std::unordered_map<std::string, int32_t>          matMap;

	auto addString = [&]( const char* rawStr, bprocStringRef_t& outRef ) -> bool
	{
		const char* s = ( rawStr != NULL ) ? rawStr : "";
		const size_t len = std::strlen( s );
		if( len > ( size_t )( UINT32_MAX - 1u ) )
		{
			SetErrFmt( outError, "string length exceeds UINT32_MAX" );
			return false;
		}
		std::string key( s, len );
		auto it = strtMap.find( key );
		if( it != strtMap.end() )
		{
			outRef = it->second;
			return true;
		}
		if( out.strt.size() > ( size_t )UINT32_MAX - len - 1u )
		{
			SetErrFmt( outError, "STRT section exceeds UINT32_MAX bytes" );
			return false;
		}
		bprocStringRef_t ref;
		ref.nameOffset = ( uint32_t )out.strt.size();
		ref.nameLength = ( uint32_t )len;
		out.strt.insert( out.strt.end(), s, s + len );
		out.strt.push_back( '\0' );
		strtMap.emplace( std::move( key ), ref );
		outRef = ref;
		return true;
	};

	auto addMaterial = [&]( const idMaterial* mat, int32_t& outIdx ) -> bool
	{
		if( mat == NULL )
		{
			SetErrFmt( outError, "surface has NULL material" );
			return false;
		}
		const char* matName = mat->GetName();
		if( matName == NULL || matName[ 0 ] == '\0' )
		{
			SetErrFmt( outError, "surface has empty material name" );
			return false;
		}
		std::string key( matName );
		auto it = matMap.find( key );
		if( it != matMap.end() )
		{
			outIdx = it->second;
			return true;
		}
		if( out.mats.size() >= ( size_t )INT32_MAX )
		{
			SetErrFmt( outError, "material count exceeds INT32_MAX" );
			return false;
		}
		bprocStringRef_t ref;
		if( !addString( matName, ref ) )
		{
			return false;
		}
		const int32_t idx = ( int32_t )out.mats.size();
		out.mats.push_back( ref );
		matMap.emplace( std::move( key ), idx );
		outIdx = idx;
		return true;
	};

	// Nodes
	out.nodes = world.nodes;
	if( !out.nodes.empty() && !Proc_ValidateDiskNodes( out.nodes.data(), ( uint32_t )out.nodes.size(), ( int )world.numPortalAreas, outError ) )
	{
		return false;
	}

	// Portals
	out.portals.reserve( world.portals.size() );
	for( size_t i = 0; i < world.portals.size(); ++i )
	{
		const procPortalInput_t& p = world.portals[ i ];
		if( p.points.size() < 3u || p.points.size() > ( size_t )UINT32_MAX )
		{
			SetErrFmt( outError, "portal[%llu] invalid point count %llu", ( unsigned long long )i, ( unsigned long long )p.points.size() );
			return false;
		}
		if( p.area0 < 0 || ( uint32_t )p.area0 >= world.numPortalAreas ||
			p.area1 < 0 || ( uint32_t )p.area1 >= world.numPortalAreas )
		{
			SetErrFmt( outError, "portal[%llu] areas (%d,%d) OOB for numPortalAreas=%u",
					   ( unsigned long long )i, p.area0, p.area1, ( unsigned int )world.numPortalAreas );
			return false;
		}
		const uint64_t curPts = ( uint64_t )( out.portalPoints.size() / 3u );
		if( curPts > ( uint64_t )UINT32_MAX - ( uint64_t )p.points.size() )
		{
			SetErrFmt( outError, "total portal points exceed UINT32_MAX" );
			return false;
		}
		bprocDiskPortal_t dp;
		dp.area0      = p.area0;
		dp.area1      = p.area1;
		dp.firstPoint = ( uint32_t )curPts;
		dp.numPoints  = ( uint32_t )p.points.size();
		out.portals.push_back( dp );

		for( size_t j = 0; j < p.points.size(); ++j )
		{
			const idVec3& pt = p.points[ j ];
			if( !std::isfinite( pt.x ) || !std::isfinite( pt.y ) || !std::isfinite( pt.z ) )
			{
				SetErrFmt( outError, "portal[%llu] point[%llu] non-finite", ( unsigned long long )i, ( unsigned long long )j );
				return false;
			}
			out.portalPoints.push_back( pt.x );
			out.portalPoints.push_back( pt.y );
			out.portalPoints.push_back( pt.z );
		}
	}
	out.portHead.numPortalAreas      = world.numPortalAreas;
	out.portHead.numInterAreaPortals = ( uint32_t )out.portals.size();
	out.portHead.totalPoints         = ( uint32_t )( out.portalPoints.size() / 3u );
	out.portHead.reserved            = 0u;

	// Models & Surfaces
	out.models.reserve( world.models.size() );
	for( size_t mi = 0; mi < world.models.size(); ++mi )
	{
		const procCookedModel_t& cm = world.models[ mi ];
		if( cm.model == NULL )
		{
			SetErrFmt( outError, "model[%llu] is NULL", ( unsigned long long )mi );
			return false;
		}
		const char* modelName = cm.model->Name();
		if( modelName == NULL || modelName[ 0 ] == '\0' )
		{
			SetErrFmt( outError, "model[%llu] has empty name", ( unsigned long long )mi );
			return false;
		}
		if( cm.isWorldArea )
		{
			if( cm.areaNum < 0 || cm.areaNum >= PROC_MAX_AREA_CHUNKS || R_AreaNumForModelName( modelName ) != cm.areaNum )
			{
				SetErrFmt( outError, "model[%llu] '%s' invalid world areaNum %d",
						   ( unsigned long long )mi, modelName, ( int )cm.areaNum );
				return false;
			}
		}

		bprocStringRef_t nameRef;
		if( !addString( modelName, nameRef ) )
		{
			return false;
		}

		bprocDiskModel_t dm;
		std::memset( &dm, 0, sizeof( dm ) );
		dm.nameOffset = nameRef.nameOffset;
		dm.nameLength = nameRef.nameLength;
		dm.firstSurf  = ( uint32_t )out.surfs.size();

		const int numSurfs = cm.model->NumSurfaces();
		if( numSurfs < 0 || ( uint64_t )numSurfs > ( uint64_t )UINT32_MAX - out.surfs.size() )
		{
			SetErrFmt( outError, "model[%llu] invalid numSurfaces %d", ( unsigned long long )mi, numSurfs );
			return false;
		}
		dm.numSurfs = ( uint32_t )numSurfs;
		dm.areaNum  = cm.isWorldArea ? cm.areaNum : -1;

		uint32_t mFlags = 0u;
		if( cm.isWorldArea )                           { mFlags |= BPRC_MODEL_FLAG_WORLD_AREA; }
		if( cm.model->IsStaticWorldModel() )           { mFlags |= BPRC_MODEL_FLAG_IS_STATIC_WORLD; }
		if( cm.model->ModelHasDrawingSurfaces() )      { mFlags |= BPRC_MODEL_FLAG_HAS_DRAW; }
		if( cm.model->ModelHasInteractingSurfaces() )  { mFlags |= BPRC_MODEL_FLAG_HAS_INTERACT; }
		if( cm.model->ModelHasShadowCastingSurfaces() ){ mFlags |= BPRC_MODEL_FLAG_HAS_SHADOW; }
		if( cm.model->ModelHasOccluderSurfaces() )     { mFlags |= BPRC_MODEL_FLAG_HAS_OCCLUDER; }
		if( cm.model->ModelHasShadowProxySurfaces() )  { mFlags |= BPRC_MODEL_FLAG_HAS_SHADOW_PROXY; }
		dm.flags = mFlags;

		if( cm.isWorldArea )
		{
			dm.chunkOrigin[ 0 ] = cm.chunkOrigin.x;
			dm.chunkOrigin[ 1 ] = cm.chunkOrigin.y;
			dm.chunkOrigin[ 2 ] = cm.chunkOrigin.z;
			dm.absBounds[ 0 ]   = cm.absBounds[ 0 ][ 0 ];
			dm.absBounds[ 1 ]   = cm.absBounds[ 0 ][ 1 ];
			dm.absBounds[ 2 ]   = cm.absBounds[ 0 ][ 2 ];
			dm.absBounds[ 3 ]   = cm.absBounds[ 1 ][ 0 ];
			dm.absBounds[ 4 ]   = cm.absBounds[ 1 ][ 1 ];
			dm.absBounds[ 5 ]   = cm.absBounds[ 1 ][ 2 ];
		}
		else
		{
			idBounds cleared;
			cleared.Clear();
			dm.chunkOrigin[ 0 ] = 0.0f;
			dm.chunkOrigin[ 1 ] = 0.0f;
			dm.chunkOrigin[ 2 ] = 0.0f;
			dm.absBounds[ 0 ]   = cleared[ 0 ][ 0 ];
			dm.absBounds[ 1 ]   = cleared[ 0 ][ 1 ];
			dm.absBounds[ 2 ]   = cleared[ 0 ][ 2 ];
			dm.absBounds[ 3 ]   = cleared[ 1 ][ 0 ];
			dm.absBounds[ 4 ]   = cleared[ 1 ][ 1 ];
			dm.absBounds[ 5 ]   = cleared[ 1 ][ 2 ];
		}

		const idBounds lb = cm.model->Bounds( NULL );
		dm.localBounds[ 0 ] = lb[ 0 ][ 0 ];
		dm.localBounds[ 1 ] = lb[ 0 ][ 1 ];
		dm.localBounds[ 2 ] = lb[ 0 ][ 2 ];
		dm.localBounds[ 3 ] = lb[ 1 ][ 0 ];
		dm.localBounds[ 4 ] = lb[ 1 ][ 1 ];
		dm.localBounds[ 5 ] = lb[ 1 ][ 2 ];
		dm.reserved         = 0u;

		for( int si = 0; si < numSurfs; ++si )
		{
			const modelSurface_t* surf = cm.model->Surface( si );
			if( surf == NULL )
			{
				SetErrFmt( outError, "model[%llu] surface[%d] is NULL", ( unsigned long long )mi, si );
				return false;
			}

			bprocDiskSurface_t ds;
			std::memset( &ds, 0, sizeof( ds ) );
			ds.surfId = surf->id;
			if( !addMaterial( surf->shader, ds.materialIdx ) )
			{
				return false;
			}

			ds.firstVert        = ( uint32_t )out.verts.size();
			ds.firstIndex       = ( uint32_t )out.indexes.size();
			ds.firstSilIndex    = ( uint32_t )out.silIndexes.size();
			ds.firstMirrored    = ( uint32_t )out.mirroredVerts.size();
			ds.firstDupVertPair = ( uint32_t )( out.dupVerts.size() / 2u );
			ds.firstDomTri      = ( uint32_t )out.domTris.size();
			ds.firstMocVert     = ( uint32_t )out.mocVerts.size();
			ds.firstMocIndex    = ( uint32_t )out.mocIndexes.size();

			const srfTriangles_t* tri = surf->geometry;
			if( tri == NULL )
			{
				SetErrFmt( outError, "model[%llu] surface[%d] has NULL geometry", ( unsigned long long )mi, si );
				return false;
			}
			{
				constexpr uint64_t kTriIdxAlignElems = ( sizeof( triIndex_t ) < 16u ) ? ( 16u / sizeof( triIndex_t ) ) : 1u;
				constexpr uint64_t kMocIdxAlignElems = 4u;

				if( tri->numVerts < 0 || tri->numIndexes < 0 || ( tri->numIndexes % 3 ) != 0 ||
					tri->numMirroredVerts < 0 || tri->numDupVerts < 0 )
				{
					SetErrFmt( outError, "model[%llu] surface[%d] invalid geometry counts", ( unsigned long long )mi, si );
					return false;
				}
				if( tri->numVerts > 0 && tri->verts == NULL )
				{
					SetErrFmt( outError, "model[%llu] surface[%d] numVerts=%d with NULL verts", ( unsigned long long )mi, si, tri->numVerts );
					return false;
				}
				if( tri->numIndexes > 0 && tri->indexes == NULL )
				{
					SetErrFmt( outError, "model[%llu] surface[%d] numIndexes=%d with NULL indexes", ( unsigned long long )mi, si, tri->numIndexes );
					return false;
				}

				uint32_t sFlags = BPRC_SURF_FLAG_HAS_GEOMETRY;
				if( tri->generateNormals )    { sFlags |= BPRC_SURF_FLAG_GENERATE_NORMALS; }
				if( tri->tangentsCalculated ) { sFlags |= BPRC_SURF_FLAG_TANGENTS_CALCULATED; }
				if( tri->perfectHull )        { sFlags |= BPRC_SURF_FLAG_PERFECT_HULL; }
				if( tri->isAutoChunked )      { sFlags |= BPRC_SURF_FLAG_IS_AUTO_CHUNKED; }
				ds.flags = sFlags;

				ds.bounds[ 0 ] = tri->bounds[ 0 ][ 0 ];
				ds.bounds[ 1 ] = tri->bounds[ 0 ][ 1 ];
				ds.bounds[ 2 ] = tri->bounds[ 0 ][ 2 ];
				ds.bounds[ 3 ] = tri->bounds[ 1 ][ 0 ];
				ds.bounds[ 4 ] = tri->bounds[ 1 ][ 1 ];
				ds.bounds[ 5 ] = tri->bounds[ 1 ][ 2 ];

				if( ( uint64_t )tri->numVerts > ( uint64_t )UINT32_MAX - out.verts.size() )
				{
					SetErrFmt( outError, "total verts exceed UINT32_MAX" );
					return false;
				}
				ds.numVerts = ( uint32_t )tri->numVerts;
				if( tri->numVerts > 0 )
				{
					out.verts.insert( out.verts.end(), tri->verts, tri->verts + tri->numVerts );
				}

				const uint64_t paddedIdxCount = ( tri->numIndexes > 0 )
					? ( ( ( uint64_t )tri->numIndexes + kTriIdxAlignElems - 1u ) & ~( kTriIdxAlignElems - 1u ) )
					: 0u;
				if( paddedIdxCount > ( uint64_t )UINT32_MAX - out.indexes.size() )
				{
					SetErrFmt( outError, "total indexes exceed UINT32_MAX" );
					return false;
				}
				ds.numIndexes = ( uint32_t )tri->numIndexes;
				if( tri->numIndexes > 0 )
				{
					for( int k = 0; k < tri->numIndexes; ++k )
					{
						if( ( int )tri->indexes[ k ] >= tri->numVerts )
						{
							SetErrFmt( outError, "model[%llu] surface[%d] index[%d]=%u OOB (numVerts=%d)",
									   ( unsigned long long )mi, si, k, ( unsigned int )tri->indexes[ k ], tri->numVerts );
							return false;
						}
					}
					out.indexes.insert( out.indexes.end(), tri->indexes, tri->indexes + tri->numIndexes );
					for( uint64_t pad = ( uint64_t )tri->numIndexes; pad < paddedIdxCount; ++pad )
					{
						out.indexes.push_back( 0u );
					}
				}

				if( tri->silIndexes != NULL && tri->numIndexes > 0 )
				{
					if( paddedIdxCount > ( uint64_t )UINT32_MAX - out.silIndexes.size() )
					{
						SetErrFmt( outError, "total silIndexes exceed UINT32_MAX" );
						return false;
					}
					for( int k = 0; k < tri->numIndexes; ++k )
					{
						if( ( int )tri->silIndexes[ k ] >= tri->numVerts )
						{
							SetErrFmt( outError, "model[%llu] surface[%d] silIndex[%d]=%u OOB",
									   ( unsigned long long )mi, si, k, ( unsigned int )tri->silIndexes[ k ] );
							return false;
						}
					}
					ds.numSilIndexes = ( uint32_t )tri->numIndexes;
					out.silIndexes.insert( out.silIndexes.end(), tri->silIndexes, tri->silIndexes + tri->numIndexes );
					for( uint64_t pad = ( uint64_t )tri->numIndexes; pad < paddedIdxCount; ++pad )
					{
						out.silIndexes.push_back( 0u );
					}
				}

				if( tri->mirroredVerts != NULL && tri->numMirroredVerts > 0 )
				{
					if( tri->numMirroredVerts > tri->numVerts ||
						( uint64_t )tri->numMirroredVerts > ( uint64_t )UINT32_MAX - out.mirroredVerts.size() )
					{
						SetErrFmt( outError, "model[%llu] surface[%d] invalid mirroredVerts count", ( unsigned long long )mi, si );
						return false;
					}
					for( int k = 0; k < tri->numMirroredVerts; ++k )
					{
						if( tri->mirroredVerts[ k ] < 0 || tri->mirroredVerts[ k ] >= tri->numVerts )
						{
							SetErrFmt( outError, "model[%llu] surface[%d] mirroredVerts[%d]=%d OOB",
									   ( unsigned long long )mi, si, k, tri->mirroredVerts[ k ] );
							return false;
						}
						out.mirroredVerts.push_back( ( int32_t )tri->mirroredVerts[ k ] );
					}
					ds.numMirrored = ( uint32_t )tri->numMirroredVerts;
				}

				if( tri->dupVerts != NULL && tri->numDupVerts > 0 )
				{
					if( ( uint64_t )tri->numDupVerts > ( uint64_t )UINT32_MAX - ( out.dupVerts.size() / 2u ) )
					{
						SetErrFmt( outError, "total dupVertPairs exceed UINT32_MAX" );
						return false;
					}
					for( int k = 0; k < tri->numDupVerts * 2; ++k )
					{
						if( tri->dupVerts[ k ] < 0 || tri->dupVerts[ k ] >= tri->numVerts )
						{
							SetErrFmt( outError, "model[%llu] surface[%d] dupVerts[%d]=%d OOB",
									   ( unsigned long long )mi, si, k, tri->dupVerts[ k ] );
							return false;
						}
						out.dupVerts.push_back( ( int32_t )tri->dupVerts[ k ] );
					}
					ds.numDupVertPairs = ( uint32_t )tri->numDupVerts;
				}

				if( tri->dominantTris != NULL && tri->numVerts > 0 )
				{
					if( ( uint64_t )tri->numVerts > ( uint64_t )UINT32_MAX - out.domTris.size() )
					{
						SetErrFmt( outError, "total dominantTris exceed UINT32_MAX" );
						return false;
					}
					for( int k = 0; k < tri->numVerts; ++k )
					{
						if( ( int )tri->dominantTris[ k ].v2 >= tri->numVerts ||
							( int )tri->dominantTris[ k ].v3 >= tri->numVerts )
						{
							SetErrFmt( outError, "model[%llu] surface[%d] dominantTris[%d] vertex index OOB",
									   ( unsigned long long )mi, si, k );
							return false;
						}
					}
					ds.numDomTris = ( uint32_t )tri->numVerts;
					out.domTris.insert( out.domTris.end(), tri->dominantTris, tri->dominantTris + tri->numVerts );
				}

				if( tri->mocVerts != NULL && tri->mocIndexes != NULL && tri->numVerts > 0 && tri->numIndexes > 0 )
				{
					const uint64_t paddedMocIdxCount = ( ( uint64_t )tri->numIndexes + kMocIdxAlignElems - 1u ) & ~( kMocIdxAlignElems - 1u );
					if( ( uint64_t )tri->numVerts > ( uint64_t )UINT32_MAX - out.mocVerts.size() ||
						paddedMocIdxCount > ( uint64_t )UINT32_MAX - out.mocIndexes.size() )
					{
						SetErrFmt( outError, "total MOC data exceeds UINT32_MAX" );
						return false;
					}
					for( int k = 0; k < tri->numIndexes; ++k )
					{
						if( tri->mocIndexes[ k ] >= ( unsigned int )tri->numVerts )
						{
							SetErrFmt( outError, "model[%llu] surface[%d] mocIndex[%d]=%u OOB",
									   ( unsigned long long )mi, si, k, tri->mocIndexes[ k ] );
							return false;
						}
					}
					ds.numMocVerts   = ( uint32_t )tri->numVerts;
					ds.numMocIndexes = ( uint32_t )tri->numIndexes;
					out.mocVerts.insert( out.mocVerts.end(), tri->mocVerts, tri->mocVerts + tri->numVerts );
					out.mocIndexes.insert( out.mocIndexes.end(), tri->mocIndexes, tri->mocIndexes + tri->numIndexes );
					for( uint64_t pad = ( uint64_t )tri->numIndexes; pad < paddedMocIdxCount; ++pad )
					{
						out.mocIndexes.push_back( 0u );
					}
				}
			}

			out.surfs.push_back( ds );
		}

		out.models.push_back( dm );
	}

	// Emissive Panels
	if( !world.emissivePanels.empty() )
	{
		out.emisPanels.reserve( world.emissivePanels.size() );
		for( size_t i = 0; i < world.emissivePanels.size(); ++i )
		{
			const procEmissivePanelInput_t& ep = world.emissivePanels[ i ];
			bprocStringRef_t nameRef;
			if( !addString( ep.name.c_str(), nameRef ) )
			{
				return false;
			}
			if( ( uint64_t )ep.surfaces.size() > ( uint64_t )UINT32_MAX - out.emisSurfs.size() )
			{
				SetErrFmt( outError, "total emissive panel surfaces exceed UINT32_MAX" );
				return false;
			}
			bprocDiskEmissivePanel_t dep;
			dep.nameOffset  = nameRef.nameOffset;
			dep.nameLength  = nameRef.nameLength;
			dep.geometryCRC = ep.geometryCRC;
			dep.firstSurf   = ( uint32_t )out.emisSurfs.size();
			dep.numSurfs    = ( uint32_t )ep.surfaces.size();
			dep.reserved    = 0u;
			out.emisPanels.push_back( dep );

			for( size_t s = 0; s < ep.surfaces.size(); ++s )
			{
				bprocAreaSurfPair_t pair;
				pair.areaNum = ep.surfaces[ s ].x;
				pair.surfNum = ep.surfaces[ s ].y;
				out.emisSurfs.push_back( pair );
			}
		}
		out.emisHead.numPanels  = ( uint32_t )out.emisPanels.size();
		out.emisHead.totalSurfs = ( uint32_t )out.emisSurfs.size();
		out.hasEmis = true;
	}

	// Decal Projections
	if( !world.decalProjs.empty() )
	{
		out.declProjs.reserve( world.decalProjs.size() );
		for( size_t i = 0; i < world.decalProjs.size(); ++i )
		{
			const procDecalProjInput_t& dp = world.decalProjs[ i ];
			if( dp.materialName.IsEmpty() )
			{
				SetErrFmt( outError, "decalProj[%llu] has empty materialName", ( unsigned long long )i );
				return false;
			}
			bprocStringRef_t nameRef;
			bprocStringRef_t matRef;
			if( !addString( dp.name.c_str(), nameRef ) || !addString( dp.materialName.c_str(), matRef ) )
			{
				return false;
			}
			if( ( uint64_t )dp.surfaces.size() > ( uint64_t )UINT32_MAX - out.declSurfs.size() ||
				( uint64_t )dp.fallbackSurfaces.size() > ( uint64_t )UINT32_MAX - out.declFallbackSurfs.size() )
			{
				SetErrFmt( outError, "total decalProj surfaces exceed UINT32_MAX" );
				return false;
			}

			bprocDiskDecalProj_t ddp;
			std::memset( &ddp, 0, sizeof( ddp ) );
			ddp.nameOffset      = nameRef.nameOffset;
			ddp.nameLength      = nameRef.nameLength;
			ddp.matNameOffset   = matRef.nameOffset;
			ddp.matNameLength   = matRef.nameLength;
			ddp.sPlane[ 0 ]     = dp.sPlane.x;
			ddp.sPlane[ 1 ]     = dp.sPlane.y;
			ddp.sPlane[ 2 ]     = dp.sPlane.z;
			ddp.sPlane[ 3 ]     = dp.sPlane.w;
			ddp.tPlane[ 0 ]     = dp.tPlane.x;
			ddp.tPlane[ 1 ]     = dp.tPlane.y;
			ddp.tPlane[ 2 ]     = dp.tPlane.z;
			ddp.tPlane[ 3 ]     = dp.tPlane.w;
			ddp.farFadePlane[ 0 ] = dp.farFadePlane.x;
			ddp.farFadePlane[ 1 ] = dp.farFadePlane.y;
			ddp.farFadePlane[ 2 ] = dp.farFadePlane.z;
			ddp.farFadePlane[ 3 ] = dp.farFadePlane.w;
			ddp.projNormal[ 0 ] = dp.projNormal.x;
			ddp.projNormal[ 1 ] = dp.projNormal.y;
			ddp.projNormal[ 2 ] = dp.projNormal.z;
			ddp.invFadeDepth    = dp.invFadeDepth;
			ddp.heightSharpness = dp.heightSharpness;
			ddp.opacity         = dp.opacity;
			ddp.decalMode       = dp.decalMode;
			ddp.firstSurf       = ( uint32_t )out.declSurfs.size();
			ddp.numSurfs        = ( uint32_t )dp.surfaces.size();
			ddp.firstFallback   = ( uint32_t )out.declFallbackSurfs.size();
			ddp.numFallback     = ( uint32_t )dp.fallbackSurfaces.size();
			ddp.reserved        = 0u;
			out.declProjs.push_back( ddp );

			for( size_t s = 0; s < dp.surfaces.size(); ++s )
			{
				bprocAreaSurfPair_t pair;
				pair.areaNum = dp.surfaces[ s ].x;
				pair.surfNum = dp.surfaces[ s ].y;
				out.declSurfs.push_back( pair );
			}
			for( size_t s = 0; s < dp.fallbackSurfaces.size(); ++s )
			{
				bprocAreaSurfPair_t pair;
				pair.areaNum = dp.fallbackSurfaces[ s ].x;
				pair.surfNum = dp.fallbackSurfaces[ s ].y;
				out.declFallbackSurfs.push_back( pair );
			}
		}
		out.declHead.numProjs           = ( uint32_t )out.declProjs.size();
		out.declHead.totalSurfs         = ( uint32_t )out.declSurfs.size();
		out.declHead.totalFallbackSurfs = ( uint32_t )out.declFallbackSurfs.size();
		out.hasDecl = true;
	}

	// WP-SL5: Brush Sharelocks ('SHRL') — omitted completely when world.sharePlaces is empty
	if( !world.sharePlaces.empty() )
	{
		const uint32_t effectiveAreas = ( world.numPortalAreas > 0u ) ? world.numPortalAreas : 1u;
		if( world.shareChunks.empty() || world.shareChunks.size() > ( 1u << 16 ) )
		{
			SetErrFmt( outError, "SHRL invalid shareChunks count %llu", ( unsigned long long )world.shareChunks.size() );
			return false;
		}
		if( world.sharePlaces.size() > ( 1u << 22 ) )
		{
			SetErrFmt( outError, "SHRL sharePlaces count %llu exceeds limit", ( unsigned long long )world.sharePlaces.size() );
			return false;
		}
		if( world.shareAreaBounds.size() > ( size_t )effectiveAreas )
		{
			SetErrFmt( outError, "SHRL shareAreaBounds count %llu exceeds effectiveAreas %u",
					   ( unsigned long long )world.shareAreaBounds.size(), ( unsigned int )effectiveAreas );
			return false;
		}

		out.shrlChunkRefs.reserve( world.shareChunks.size() );
		for( size_t i = 0; i < world.shareChunks.size(); ++i )
		{
			const idStr& modelName = world.shareChunks[ i ].modelName;
			if( modelName.IsEmpty() )
			{
				SetErrFmt( outError, "SHRL shareChunks[%llu] has empty modelName", ( unsigned long long )i );
				return false;
			}
			bprocStringRef_t nameRef;
			if( !addString( modelName.c_str(), nameRef ) )
			{
				return false;
			}
			out.shrlChunkRefs.push_back( nameRef );
		}

		out.shrlPlaces.reserve( world.sharePlaces.size() );
		for( size_t i = 0; i < world.sharePlaces.size(); ++i )
		{
			const procSharePlace_t& sp = world.sharePlaces[ i ];
			if( sp.chunkIndex < 0 || ( size_t )sp.chunkIndex >= world.shareChunks.size() )
			{
				SetErrFmt( outError, "SHRL sharePlaces[%llu] chunkIndex %d OOB (%llu)",
						   ( unsigned long long )i, ( int )sp.chunkIndex, ( unsigned long long )world.shareChunks.size() );
				return false;
			}
			if( ( sp.flags & ~BPRC_KNOWN_SHARE_PLACE_FLAGS ) != 0u )
			{
				SetErrFmt( outError, "SHRL sharePlaces[%llu] unknown flags 0x%08x",
						   ( unsigned long long )i, ( unsigned int )sp.flags );
				return false;
			}
			if( sp.areaNum < -1 || ( sp.areaNum >= 0 && ( uint32_t )sp.areaNum >= effectiveAreas ) )
			{
				SetErrFmt( outError, "SHRL sharePlaces[%llu] areaNum %d OOB (effectiveAreas=%u)",
						   ( unsigned long long )i, ( int )sp.areaNum, ( unsigned int )effectiveAreas );
				return false;
			}
			if( !AllFiniteDouble( sp.origin, 3 ) || !AllFiniteDouble( sp.rotation, 9 ) )
			{
				SetErrFmt( outError, "SHRL sharePlaces[%llu] non-finite origin/rotation", ( unsigned long long )i );
				return false;
			}
			bprocDiskSharePlace_t dsp;
			std::memset( &dsp, 0, sizeof( dsp ) );
			dsp.chunkIndex = sp.chunkIndex;
			dsp.flags      = sp.flags;
			dsp.areaNum    = sp.areaNum;
			dsp.pad        = 0u;
			for( int k = 0; k < 3; ++k )
			{
				dsp.origin[ k ] = sp.origin[ k ];
			}
			for( int k = 0; k < 9; ++k )
			{
				dsp.rotation[ k ] = sp.rotation[ k ];
			}
			out.shrlPlaces.push_back( dsp );
		}

		out.shrlAreaBounds.reserve( world.shareAreaBounds.size() );
		for( size_t i = 0; i < world.shareAreaBounds.size(); ++i )
		{
			const procShareAreaBounds_t& sab = world.shareAreaBounds[ i ];
			if( sab.areaNum < 0 || ( uint32_t )sab.areaNum >= effectiveAreas )
			{
				SetErrFmt( outError, "SHRL shareAreaBounds[%llu] areaNum %d OOB (effectiveAreas=%u)",
						   ( unsigned long long )i, ( int )sab.areaNum, ( unsigned int )effectiveAreas );
				return false;
			}
			if( !AllFinite( sab.bounds[ 0 ].ToFloatPtr(), 3 ) || !AllFinite( sab.bounds[ 1 ].ToFloatPtr(), 3 ) ||
				sab.bounds[ 0 ][ 0 ] > sab.bounds[ 1 ][ 0 ] ||
				sab.bounds[ 0 ][ 1 ] > sab.bounds[ 1 ][ 1 ] ||
				sab.bounds[ 0 ][ 2 ] > sab.bounds[ 1 ][ 2 ] )
			{
				SetErrFmt( outError, "SHRL shareAreaBounds[%llu] invalid/non-finite bounds", ( unsigned long long )i );
				return false;
			}
			bprocDiskShareAreaBounds_t dab;
			dab.areaNum  = sab.areaNum;
			dab.mins[ 0 ] = sab.bounds[ 0 ][ 0 ];
			dab.mins[ 1 ] = sab.bounds[ 0 ][ 1 ];
			dab.mins[ 2 ] = sab.bounds[ 0 ][ 2 ];
			dab.maxs[ 0 ] = sab.bounds[ 1 ][ 0 ];
			dab.maxs[ 1 ] = sab.bounds[ 1 ][ 1 ];
			dab.maxs[ 2 ] = sab.bounds[ 1 ][ 2 ];
			out.shrlAreaBounds.push_back( dab );
		}

		out.shrlHead.version       = BPRC_SHRL_VERSION;
		out.shrlHead.numChunks     = ( uint32_t )out.shrlChunkRefs.size();
		out.shrlHead.numPlaces     = ( uint32_t )out.shrlPlaces.size();
		out.shrlHead.numAreaBounds = ( uint32_t )out.shrlAreaBounds.size();
		out.hasShrl = true;
	}

	// SJ4-A: Breakable Containment ('DSTR') — omitted completely when world.dstrBytes is empty
	if( !world.dstrBytes.empty() )
	{
		idList<destructObject_t> tmpDstrObjs;
		idStr dstrErr;
		if( !Destruct_DeserializeDstrSection( world.dstrBytes.data(), world.dstrBytes.size(), tmpDstrObjs, dstrErr ) )
		{
			SetErrFmt( outError, "DSTR payload invalid: %s", dstrErr.c_str() );
			return false;
		}
		out.dstrBytes      = world.dstrBytes;
		out.dstrNumObjects = ( uint32_t )tmpDstrObjs.Num();
		out.hasDstr        = true;
	}

	// INDX header
	const uint64_t idxRawEnd = ( uint64_t )sizeof( bprocIndxHead_t ) + ( uint64_t )out.indexes.size() * ( uint64_t )sizeof( triIndex_t );
	const uint64_t silOff64 = UbcAlignUp( idxRawEnd, 16ULL );
	if( silOff64 == UINT64_MAX || silOff64 > ( uint64_t )UINT32_MAX )
	{
		SetErrFmt( outError, "INDX silByteOffset overflow" );
		return false;
	}
	out.indxHead.totalIndexes    = ( uint32_t )out.indexes.size();
	out.indxHead.totalSilIndexes = ( uint32_t )out.silIndexes.size();
	out.indxHead.silByteOffset   = ( uint32_t )silOff64;
	out.indxHead.reserved        = 0u;

	// AUXV header
	out.auxvHead.totalDomTris  = ( uint32_t )out.domTris.size();
	out.auxvHead.totalMirrored = ( uint32_t )out.mirroredVerts.size();
	out.auxvHead.totalDupPairs = ( uint32_t )( out.dupVerts.size() / 2u );
	out.auxvHead.reserved      = 0u;
	out.hasAuxv = ( out.auxvHead.totalDomTris > 0u || out.auxvHead.totalMirrored > 0u || out.auxvHead.totalDupPairs > 0u );

	// MOCG header
	const uint64_t mocIdxOff64 = ( uint64_t )sizeof( bprocMocHead_t ) + ( uint64_t )out.mocVerts.size() * ( uint64_t )sizeof( idVec4 );
	if( mocIdxOff64 > ( uint64_t )UINT32_MAX )
	{
		SetErrFmt( outError, "MOCG mocIdxByteOffset overflow" );
		return false;
	}
	out.mocHead.totalMocVerts    = ( uint32_t )out.mocVerts.size();
	out.mocHead.totalMocIndexes  = ( uint32_t )out.mocIndexes.size();
	out.mocHead.mocIdxByteOffset = ( uint32_t )mocIdxOff64;
	out.mocHead.reserved         = 0u;
	out.hasMocg = ( out.mocHead.totalMocVerts > 0u || out.mocHead.totalMocIndexes > 0u );

	// Material name pointers for Cook Recipe Hash (in exact 'MATS' order)
	out.matNamePtrs.resize( out.mats.size() );
	for( size_t i = 0; i < out.mats.size(); ++i )
	{
		out.matNamePtrs[ i ] = out.strt.data() + out.mats[ i ].nameOffset;
	}

	const bool useSilRemap  = r_useSilRemap.GetBool();
	const bool areaTangents = r_areaTangents.GetBool();

	// HEAD
	out.head.procSourceVersion   = world.procSourceVersion;
	out.head.sizeofTriIndex      = ( uint32_t )sizeof( triIndex_t );
	out.head.areaChunkSnap       = PROC_AREA_CHUNK_SNAP;
	out.head.cookRecipeHash64    = Proc_ComputeCookRecipeHash64( out.matNamePtrs.empty() ? NULL : out.matNamePtrs.data(),
																 ( uint32_t )out.matNamePtrs.size(),
																 useSilRemap, areaTangents );
	out.head.numModels           = ( uint32_t )out.models.size();
	out.head.numSurfaces         = ( uint32_t )out.surfs.size();
	out.head.numPortalAreas      = world.numPortalAreas;
	out.head.numInterAreaPortals = ( uint32_t )out.portals.size();
	out.head.numAreaNodes        = ( uint32_t )out.nodes.size();
	out.head.numEmissivePanels   = ( uint32_t )out.emisPanels.size();
	out.head.numDecalProjs       = ( uint32_t )out.declProjs.size();
	out.head.numMaterials        = ( uint32_t )out.mats.size();
	out.head.headFlags           = 0u;
	out.head.reserved            = 0u;

	// Container assetFlags & contentHash64
	out.assetFlags = 0u;
	if( areaTangents ) { out.assetFlags |= BPRC_ASSET_FLAG_AREA_TANGENTS; }
	if( useSilRemap )  { out.assetFlags |= BPRC_ASSET_FLAG_SIL_REMAP; }
	if( out.hasMocg )  { out.assetFlags |= BPRC_ASSET_FLAG_HAS_MOC; }
	if( out.hasEmis )  { out.assetFlags |= BPRC_ASSET_FLAG_HAS_EMIS; }
	if( out.hasDecl )  { out.assetFlags |= BPRC_ASSET_FLAG_HAS_DECAL; }
	if( out.hasShrl )  { out.assetFlags |= BPRC_ASSET_FLAG_HAS_SHARELOCK; }
	if( out.hasDstr )  { out.assetFlags |= BPRC_ASSET_FLAG_HAS_DESTRUCT; }

	const uint64_t baseCompileId = Proc_ComputeStructureCompileId( out.head.numPortalAreas,
																   out.portals.empty() ? NULL : out.portals.data(),
																   out.head.numInterAreaPortals,
																   out.nodes.empty() ? NULL : out.nodes.data(),
																   out.head.numAreaNodes );
	if( out.hasShrl )
	{
		out.shrlChunkNamePtrs.resize( out.shrlChunkRefs.size() );
		for( size_t i = 0; i < out.shrlChunkRefs.size(); ++i )
		{
			out.shrlChunkNamePtrs[ i ] = out.strt.data() + out.shrlChunkRefs[ i ].nameOffset;
		}
	}
	out.contentHash64 = Proc_ComputeBprocContentHash64( baseCompileId, out.hasShrl,
														out.hasShrl ? &out.shrlHead : NULL,
														( out.hasShrl && !out.shrlChunkNamePtrs.empty() ) ? out.shrlChunkNamePtrs.data() : NULL,
														( out.hasShrl && !out.shrlPlaces.empty() ) ? out.shrlPlaces.data() : NULL,
														( out.hasShrl && !out.shrlAreaBounds.empty() ) ? out.shrlAreaBounds.data() : NULL,
														out.hasDstr ? out.dstrBytes.data() : NULL,
														out.hasDstr ? out.dstrBytes.size() : 0u );

	out.sectionCount = ( uint16_t )( 9u + ( out.hasAuxv ? 1u : 0u ) + ( out.hasMocg ? 1u : 0u ) +
									 ( out.hasEmis ? 1u : 0u ) + ( out.hasDecl ? 1u : 0u ) +
									 ( out.hasShrl ? 1u : 0u ) + ( out.hasDstr ? 1u : 0u ) );
	return true;
}

bool EmitPackedBprocSections( idBinContainerWriter& writer,
							  const bprocPackedData_t& packed,
							  uint32_t sourceCRC,
							  int64_t sourceTimestamp,
							  uint64_t sourceLength,
							  idStr* outError )
{
	writer.SetMetadata( sourceCRC, packed.contentHash64, sourceTimestamp, sourceLength, packed.assetFlags );

	const uint16_t kMetaFlags = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
	const uint16_t kMeta64    = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED | UBC_SEC_FLAG_ALIGN_64;
	const uint16_t kBulk64    = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED | UBC_SEC_FLAG_BULK_MEDIA | UBC_SEC_FLAG_ALIGN_64;

	// 1. HEAD
	if( !writer.WriteSection( BPRC_SEC_HEAD, &packed.head, sizeof( packed.head ), BPRC_UBC_SECTION_VERSION, kMetaFlags, 0u ) )
	{
		SetErrFmt( outError, "WriteSection HEAD failed: %s", writer.GetLastError() );
		return false;
	}

	// 2. NODE
	if( !writer.WriteSection( BPRC_SEC_NODE,
							  packed.nodes.empty() ? NULL : packed.nodes.data(),
							  ( uint64_t )packed.nodes.size() * ( uint64_t )sizeof( bprocDiskNode_t ),
							  BPRC_UBC_SECTION_VERSION, kMeta64, packed.head.numAreaNodes ) )
	{
		SetErrFmt( outError, "WriteSection NODE failed: %s", writer.GetLastError() );
		return false;
	}

	// 3. PORT
	if( !writer.BeginSection( BPRC_SEC_PORT, BPRC_UBC_SECTION_VERSION, kMeta64, 0u ) ||
		!writer.WriteSectionBytes( &packed.portHead, sizeof( packed.portHead ) ) ||
		( !packed.portals.empty() && !writer.WriteSectionBytes( packed.portals.data(), ( uint64_t )packed.portals.size() * sizeof( bprocDiskPortal_t ) ) ) ||
		( !packed.portalPoints.empty() && !writer.WriteSectionBytes( packed.portalPoints.data(), ( uint64_t )packed.portalPoints.size() * sizeof( float ) ) ) ||
		!writer.EndSection() )
	{
		SetErrFmt( outError, "WriteSection PORT failed: %s", writer.GetLastError() );
		return false;
	}

	// 4. STRT
	if( !writer.WriteSection( BPRC_SEC_STRT,
							  packed.strt.empty() ? NULL : packed.strt.data(),
							  ( uint64_t )packed.strt.size(),
							  BPRC_UBC_SECTION_VERSION, kMetaFlags, 0u ) )
	{
		SetErrFmt( outError, "WriteSection STRT failed: %s", writer.GetLastError() );
		return false;
	}

	// 5. MATS
	if( !writer.WriteSection( BPRC_SEC_MATS,
							  packed.mats.empty() ? NULL : packed.mats.data(),
							  ( uint64_t )packed.mats.size() * sizeof( bprocStringRef_t ),
							  BPRC_UBC_SECTION_VERSION, kMetaFlags, packed.head.numMaterials ) )
	{
		SetErrFmt( outError, "WriteSection MATS failed: %s", writer.GetLastError() );
		return false;
	}

	// 6. MODL
	if( !writer.WriteSection( BPRC_SEC_MODL,
							  packed.models.empty() ? NULL : packed.models.data(),
							  ( uint64_t )packed.models.size() * sizeof( bprocDiskModel_t ),
							  BPRC_UBC_SECTION_VERSION, kMetaFlags, packed.head.numModels ) )
	{
		SetErrFmt( outError, "WriteSection MODL failed: %s", writer.GetLastError() );
		return false;
	}

	// 7. SURF
	if( !writer.WriteSection( BPRC_SEC_SURF,
							  packed.surfs.empty() ? NULL : packed.surfs.data(),
							  ( uint64_t )packed.surfs.size() * sizeof( bprocDiskSurface_t ),
							  BPRC_UBC_SECTION_VERSION, kMetaFlags, packed.head.numSurfaces ) )
	{
		SetErrFmt( outError, "WriteSection SURF failed: %s", writer.GetLastError() );
		return false;
	}

	// 8. VERT
	if( !writer.WriteSection( BPRC_SEC_VERT,
							  packed.verts.empty() ? NULL : packed.verts.data(),
							  ( uint64_t )packed.verts.size() * sizeof( idDrawVert ),
							  BPRC_UBC_SECTION_VERSION, kBulk64, ( uint32_t )packed.verts.size() ) )
	{
		SetErrFmt( outError, "WriteSection VERT failed: %s", writer.GetLastError() );
		return false;
	}

	// 9. INDX
	{
		const uint64_t idxBytes = ( uint64_t )packed.indexes.size() * sizeof( triIndex_t );
		const uint64_t padBytes = ( uint64_t )packed.indxHead.silByteOffset - ( ( uint64_t )sizeof( bprocIndxHead_t ) + idxBytes );
		static const byte kZeroPad16[ 16 ] = {};
		if( !writer.BeginSection( BPRC_SEC_INDX, BPRC_UBC_SECTION_VERSION, kBulk64, 0u ) ||
			!writer.WriteSectionBytes( &packed.indxHead, sizeof( packed.indxHead ) ) ||
			( !packed.indexes.empty() && !writer.WriteSectionBytes( packed.indexes.data(), idxBytes ) ) ||
			( padBytes > 0u && !writer.WriteSectionBytes( kZeroPad16, padBytes ) ) ||
			( !packed.silIndexes.empty() && !writer.WriteSectionBytes( packed.silIndexes.data(), ( uint64_t )packed.silIndexes.size() * sizeof( triIndex_t ) ) ) ||
			!writer.EndSection() )
		{
			SetErrFmt( outError, "WriteSection INDX failed: %s", writer.GetLastError() );
			return false;
		}
	}

	// 10. AUXV (optional)
	if( packed.hasAuxv )
	{
		if( !writer.BeginSection( BPRC_SEC_AUXV, BPRC_UBC_SECTION_VERSION, kBulk64, 0u ) ||
			!writer.WriteSectionBytes( &packed.auxvHead, sizeof( packed.auxvHead ) ) ||
			( !packed.domTris.empty() && !writer.WriteSectionBytes( packed.domTris.data(), ( uint64_t )packed.domTris.size() * sizeof( dominantTri_t ) ) ) ||
			( !packed.mirroredVerts.empty() && !writer.WriteSectionBytes( packed.mirroredVerts.data(), ( uint64_t )packed.mirroredVerts.size() * sizeof( int32_t ) ) ) ||
			( !packed.dupVerts.empty() && !writer.WriteSectionBytes( packed.dupVerts.data(), ( uint64_t )packed.dupVerts.size() * sizeof( int32_t ) ) ) ||
			!writer.EndSection() )
		{
			SetErrFmt( outError, "WriteSection AUXV failed: %s", writer.GetLastError() );
			return false;
		}
	}

	// 11. MOCG (optional)
	if( packed.hasMocg )
	{
		if( !writer.BeginSection( BPRC_SEC_MOCG, BPRC_UBC_SECTION_VERSION, kBulk64, 0u ) ||
			!writer.WriteSectionBytes( &packed.mocHead, sizeof( packed.mocHead ) ) ||
			( !packed.mocVerts.empty() && !writer.WriteSectionBytes( packed.mocVerts.data(), ( uint64_t )packed.mocVerts.size() * sizeof( idVec4 ) ) ) ||
			( !packed.mocIndexes.empty() && !writer.WriteSectionBytes( packed.mocIndexes.data(), ( uint64_t )packed.mocIndexes.size() * sizeof( uint32_t ) ) ) ||
			!writer.EndSection() )
		{
			SetErrFmt( outError, "WriteSection MOCG failed: %s", writer.GetLastError() );
			return false;
		}
	}

	// 12. EMIS (optional)
	if( packed.hasEmis )
	{
		if( !writer.BeginSection( BPRC_SEC_EMIS, BPRC_UBC_SECTION_VERSION, kMetaFlags, 0u ) ||
			!writer.WriteSectionBytes( &packed.emisHead, sizeof( packed.emisHead ) ) ||
			( !packed.emisPanels.empty() && !writer.WriteSectionBytes( packed.emisPanels.data(), ( uint64_t )packed.emisPanels.size() * sizeof( bprocDiskEmissivePanel_t ) ) ) ||
			( !packed.emisSurfs.empty() && !writer.WriteSectionBytes( packed.emisSurfs.data(), ( uint64_t )packed.emisSurfs.size() * sizeof( bprocAreaSurfPair_t ) ) ) ||
			!writer.EndSection() )
		{
			SetErrFmt( outError, "WriteSection EMIS failed: %s", writer.GetLastError() );
			return false;
		}
	}

	// 13. DECL (optional)
	if( packed.hasDecl )
	{
		if( !writer.BeginSection( BPRC_SEC_DECL, BPRC_UBC_SECTION_VERSION, kMetaFlags, 0u ) ||
			!writer.WriteSectionBytes( &packed.declHead, sizeof( packed.declHead ) ) ||
			( !packed.declProjs.empty() && !writer.WriteSectionBytes( packed.declProjs.data(), ( uint64_t )packed.declProjs.size() * sizeof( bprocDiskDecalProj_t ) ) ) ||
			( !packed.declSurfs.empty() && !writer.WriteSectionBytes( packed.declSurfs.data(), ( uint64_t )packed.declSurfs.size() * sizeof( bprocAreaSurfPair_t ) ) ) ||
			( !packed.declFallbackSurfs.empty() && !writer.WriteSectionBytes( packed.declFallbackSurfs.data(), ( uint64_t )packed.declFallbackSurfs.size() * sizeof( bprocAreaSurfPair_t ) ) ) ||
			!writer.EndSection() )
		{
			SetErrFmt( outError, "WriteSection DECL failed: %s", writer.GetLastError() );
			return false;
		}
	}

	// 14. SHRL (optional, REQUIRED when present for WP-SL5)
	if( packed.hasShrl )
	{
		if( !writer.BeginSection( BPRC_SEC_SHRL, BPRC_UBC_SECTION_VERSION, kMeta64, packed.shrlHead.numPlaces ) ||
			!writer.WriteSectionBytes( &packed.shrlHead, sizeof( packed.shrlHead ) ) ||
			( !packed.shrlChunkRefs.empty() && !writer.WriteSectionBytes( packed.shrlChunkRefs.data(), ( uint64_t )packed.shrlChunkRefs.size() * sizeof( bprocStringRef_t ) ) ) ||
			( !packed.shrlPlaces.empty() && !writer.WriteSectionBytes( packed.shrlPlaces.data(), ( uint64_t )packed.shrlPlaces.size() * sizeof( bprocDiskSharePlace_t ) ) ) ||
			( !packed.shrlAreaBounds.empty() && !writer.WriteSectionBytes( packed.shrlAreaBounds.data(), ( uint64_t )packed.shrlAreaBounds.size() * sizeof( bprocDiskShareAreaBounds_t ) ) ) ||
			!writer.EndSection() )
		{
			SetErrFmt( outError, "WriteSection SHRL failed: %s", writer.GetLastError() );
			return false;
		}
	}

	// 15. DSTR (optional, REQUIRED when present for SJ4-A)
	if( packed.hasDstr )
	{
		if( !writer.WriteSection( BPRC_SEC_DSTR,
								  packed.dstrBytes.data(),
								  ( uint64_t )packed.dstrBytes.size(),
								  BPRC_UBC_SECTION_VERSION, kMetaFlags, packed.dstrNumObjects ) )
		{
			SetErrFmt( outError, "WriteSection DSTR failed: %s", writer.GetLastError() );
			return false;
		}
	}

	return true;
}

} // namespace

/*
===============================================================================
	R_AreaNumForModelName
===============================================================================
*/
int R_AreaNumForModelName( const char* name )
{
	if( name == NULL || idStr::Cmpn( name, "_area", 5 ) != 0 )
	{
		return -1;
	}

	// only what va( "_area%i", N ) prints for N >= 0: digits, no sign, no leading zero,
	// and at most nine of them so the number fits an int
	const char* digits = name + 5;
	const int numDigits = idStr::Length( digits );
	if( numDigits < 1 || numDigits > 9 || ( digits[ 0 ] == '0' && numDigits > 1 ) )
	{
		return -1;
	}

	int areaNum = 0;
	for( int i = 0; i < numDigits; i++ )
	{
		if( digits[ i ] < '0' || digits[ i ] > '9' )
		{
			return -1;
		}
		areaNum = areaNum * 10 + ( digits[ i ] - '0' );
	}
	return areaNum;
}

/*
===============================================================================
	procCookedWorld_t::Clear
===============================================================================
*/
void procCookedWorld_t::Clear()
{
	if( ownsModels )
	{
		for( size_t i = 0; i < models.size(); ++i )
		{
			delete models[ i ].model;
			models[ i ].model = NULL;
		}
	}
	models.clear();
	portals.clear();
	nodes.clear();
	emissivePanels.clear();
	decalProjs.clear();
	shareChunks.clear();
	sharePlaces.clear();
	shareAreaBounds.clear();
	dstrBytes.clear();
}

/*
===============================================================================
	Canonical Float Parity Helpers (Gate BC-FLOAT)
===============================================================================
*/
float Proc_CanonicalizeWriteFloat( float v )
{
	if( !std::isfinite( v ) )
	{
		return v;
	}
	const float r = idMath::Rint( v );
	if( idMath::Fabs( v - r ) < 0.001 && std::fabs( ( double )r ) < 2147483000.0 )
	{
		return ( float )( int )r;
	}
	char buf[ 64 ];
	const int n = idStr::snPrintf( buf, sizeof( buf ), "%1.10f", ( double )v );
	if( n <= 0 || n >= ( int )sizeof( buf ) )
	{
		return v;
	}
	int len = n;
	while( len > 0 && buf[ len - 1 ] == '0' )
	{
		buf[ --len ] = '\0';
	}
	while( len > 0 && buf[ len - 1 ] == '.' )
	{
		buf[ --len ] = '\0';
	}
	return ParseCanonicalTokenFloat( buf );
}

float Proc_CanonicalizeG9Float( float v )
{
	if( !std::isfinite( v ) )
	{
		return v;
	}
	char buf[ 64 ];
	const int n = idStr::snPrintf( buf, sizeof( buf ), "%.9g", ( double )v );
	if( n <= 0 || n >= ( int )sizeof( buf ) )
	{
		return v;
	}
	return ParseCanonicalTokenFloat( buf );
}

/*
===============================================================================
	Structure Compile ID & Cook Recipe Hash
===============================================================================
*/
uint64_t Proc_ComputeStructureCompileId( uint32_t numPortalAreas,
										 const bprocDiskPortal_t* portals,
										 uint32_t numPortals,
										 const bprocDiskNode_t* nodes,
										 uint32_t numNodes )
{
	if( nodes == NULL || numNodes == 0u )
	{
		return 0ULL;
	}
	sndStructureHash_t state;
	SndStructureBegin( state, ( int )numPortalAreas, ( int )numPortals );
	for( uint32_t i = 0; i < numPortals; ++i )
	{
		SndStructurePortal( state, ( int )portals[ i ].numPoints, ( int )portals[ i ].area0, ( int )portals[ i ].area1 );
	}
	for( uint32_t i = 0; i < numNodes; ++i )
	{
		SndStructureNode( state, ( int )nodes[ i ].children[ 0 ], ( int )nodes[ i ].children[ 1 ] );
	}
	return ( uint64_t )SndStructureEnd( state );
}

uint64_t Proc_ComputeBprocContentHash64( uint64_t baseCompileId,
										 bool hasShrl,
										 const bprocShrlHead_t* shrlHead,
										 const char* const* chunkNames,
										 const bprocDiskSharePlace_t* places,
										 const bprocDiskShareAreaBounds_t* areaBounds,
										 const uint8_t* dstrBytes,
										 size_t dstrSize )
{
	const bool hasDstr = ( dstrBytes != nullptr && dstrSize > 0u );
	if( ( !hasShrl || shrlHead == NULL ) && !hasDstr )
	{
		return baseCompileId;
	}
	uint64_t h = FNV64_Init();
	h = FNV64_UpdateU64( h, baseCompileId );
	if( hasShrl && shrlHead != NULL )
	{
		h = FNV64_Update( h, BPRC_SEC_SHRL, 4 );
		h = FNV64_UpdateU32( h, shrlHead->version );
		h = FNV64_UpdateU32( h, shrlHead->numChunks );
		h = FNV64_UpdateU32( h, shrlHead->numPlaces );
		h = FNV64_UpdateU32( h, shrlHead->numAreaBounds );
		for( uint32_t i = 0; i < shrlHead->numChunks; ++i )
		{
			const char* s = ( chunkNames != NULL && chunkNames[ i ] != NULL ) ? chunkNames[ i ] : "";
			h = FNV64_Update( h, s, std::strlen( s ) + 1u );
		}
		for( uint32_t i = 0; i < shrlHead->numPlaces; ++i )
		{
			const bprocDiskSharePlace_t& p = places[ i ];
			h = FNV64_UpdateI32( h, p.chunkIndex );
			h = FNV64_UpdateU32( h, p.flags );
			h = FNV64_UpdateI32( h, p.areaNum );
			h = FNV64_UpdateU32( h, p.pad );
			for( int k = 0; k < 3; ++k )
			{
				h = FNV64_UpdateDouble( h, p.origin[ k ] );
			}
			for( int k = 0; k < 9; ++k )
			{
				h = FNV64_UpdateDouble( h, p.rotation[ k ] );
			}
		}
		for( uint32_t i = 0; i < shrlHead->numAreaBounds; ++i )
		{
			const bprocDiskShareAreaBounds_t& ab = areaBounds[ i ];
			h = FNV64_UpdateI32( h, ab.areaNum );
			for( int k = 0; k < 3; ++k )
			{
				h = FNV64_UpdateFloat( h, ab.mins[ k ] );
			}
			for( int k = 0; k < 3; ++k )
			{
				h = FNV64_UpdateFloat( h, ab.maxs[ k ] );
			}
		}
	}
	if( hasDstr )
	{
		h = FNV64_Update( h, BPRC_SEC_DSTR, 4 );
		h = FNV64_UpdateU64( h, ( uint64_t )dstrSize );
		h = FNV64_Update( h, dstrBytes, dstrSize );
	}
	return h;
}

bool Proc_ValidateAndReadShrlSection( const byte* shrlPtr,
									  uint64_t shrlSize,
									  const byte* strtPtr,
									  uint64_t strtSize,
									  uint32_t effectiveAreas,
									  bprocShrlHead_t& outHead,
									  std::vector<procShareChunk_t>& outChunks,
									  std::vector<procSharePlace_t>& outPlaces,
									  std::vector<procShareAreaBounds_t>& outAreaBounds,
									  idStr* outError )
{
	std::memset( &outHead, 0, sizeof( outHead ) );
	outChunks.clear();
	outPlaces.clear();
	outAreaBounds.clear();

	if( shrlPtr == NULL || shrlSize < sizeof( bprocShrlHead_t ) )
	{
		SetErrFmt( outError, "truncated SHRL header" );
		return false;
	}
	std::memcpy( &outHead, shrlPtr, sizeof( outHead ) );
	if( outHead.version != BPRC_SHRL_VERSION )
	{
		SetErrFmt( outError, "unsupported SHRL version %u", ( unsigned int )outHead.version );
		return false;
	}
	if( outHead.numPlaces == 0u || outHead.numPlaces > ( 1u << 22 ) ||
		outHead.numChunks == 0u || outHead.numChunks > ( 1u << 16 ) ||
		outHead.numAreaBounds > effectiveAreas )
	{
		SetErrFmt( outError, "invalid SHRL counts (chunks=%u places=%u areaBounds=%u effectiveAreas=%u)",
				   ( unsigned int )outHead.numChunks, ( unsigned int )outHead.numPlaces,
				   ( unsigned int )outHead.numAreaBounds, ( unsigned int )effectiveAreas );
		return false;
	}

	const uint64_t chunksOff = sizeof( bprocShrlHead_t );
	const uint64_t placesOff = chunksOff + ( uint64_t )outHead.numChunks * sizeof( bprocStringRef_t );
	const uint64_t boundsOff = placesOff + ( uint64_t )outHead.numPlaces * sizeof( bprocDiskSharePlace_t );
	const uint64_t expectSz  = boundsOff + ( uint64_t )outHead.numAreaBounds * sizeof( bprocDiskShareAreaBounds_t );
	if( shrlSize != expectSz )
	{
		SetErrFmt( outError, "SHRL size %llu != expected %llu",
				   ( unsigned long long )shrlSize, ( unsigned long long )expectSz );
		return false;
	}

	outChunks.resize( outHead.numChunks );
	for( uint32_t i = 0; i < outHead.numChunks; ++i )
	{
		bprocStringRef_t ref;
		std::memcpy( &ref, shrlPtr + chunksOff + ( uint64_t )i * sizeof( bprocStringRef_t ), sizeof( ref ) );
		if( !ValidateStrtRef( strtPtr, strtSize, ref.nameOffset, ref.nameLength, false ) )
		{
			outChunks.clear();
			SetErrFmt( outError, "SHRL chunk[%u] invalid STRT ref", ( unsigned int )i );
			return false;
		}
		outChunks[ i ].modelName = reinterpret_cast<const char*>( strtPtr + ref.nameOffset );
	}

	static constexpr double kMaxShareOriginCoord = ( double )MAX_WORLD_COORD * 4.0;
	outPlaces.resize( outHead.numPlaces );
	for( uint32_t i = 0; i < outHead.numPlaces; ++i )
	{
		bprocDiskSharePlace_t dsp;
		std::memcpy( &dsp, shrlPtr + placesOff + ( uint64_t )i * sizeof( bprocDiskSharePlace_t ), sizeof( dsp ) );
		if( dsp.pad != 0u ||
			( dsp.flags & ~BPRC_KNOWN_SHARE_PLACE_FLAGS ) != 0u ||
			dsp.chunkIndex < 0 || ( uint32_t )dsp.chunkIndex >= outHead.numChunks ||
			dsp.areaNum < -1 || ( dsp.areaNum >= 0 && ( uint32_t )dsp.areaNum >= effectiveAreas ) ||
			!AllFiniteDouble( dsp.origin, 3 ) || !AllFiniteDouble( dsp.rotation, 9 ) ||
			std::fabs( dsp.origin[ 0 ] ) > kMaxShareOriginCoord ||
			std::fabs( dsp.origin[ 1 ] ) > kMaxShareOriginCoord ||
			std::fabs( dsp.origin[ 2 ] ) > kMaxShareOriginCoord ||
			!MapShare_CheckRigid( dsp.rotation ) )
		{
			outChunks.clear();
			outPlaces.clear();
			SetErrFmt( outError, "SHRL place[%u] invalid fields", ( unsigned int )i );
			return false;
		}
		procSharePlace_t& dst = outPlaces[ i ];
		dst.chunkIndex = dsp.chunkIndex;
		dst.flags      = dsp.flags;
		dst.areaNum    = dsp.areaNum;
		for( int k = 0; k < 3; ++k )
		{
			dst.origin[ k ] = dsp.origin[ k ];
		}
		for( int k = 0; k < 9; ++k )
		{
			dst.rotation[ k ] = dsp.rotation[ k ];
		}
	}

	outAreaBounds.resize( outHead.numAreaBounds );
	for( uint32_t i = 0; i < outHead.numAreaBounds; ++i )
	{
		bprocDiskShareAreaBounds_t dab;
		std::memcpy( &dab, shrlPtr + boundsOff + ( uint64_t )i * sizeof( bprocDiskShareAreaBounds_t ), sizeof( dab ) );
		if( dab.areaNum < 0 || ( uint32_t )dab.areaNum >= effectiveAreas ||
			!AllFinite( dab.mins, 3 ) || !AllFinite( dab.maxs, 3 ) ||
			dab.mins[ 0 ] > dab.maxs[ 0 ] || dab.mins[ 1 ] > dab.maxs[ 1 ] || dab.mins[ 2 ] > dab.maxs[ 2 ] )
		{
			outChunks.clear();
			outPlaces.clear();
			outAreaBounds.clear();
			SetErrFmt( outError, "SHRL areaBounds[%u] invalid fields", ( unsigned int )i );
			return false;
		}
		procShareAreaBounds_t& dst = outAreaBounds[ i ];
		dst.areaNum = dab.areaNum;
		dst.bounds[ 0 ].Set( dab.mins[ 0 ], dab.mins[ 1 ], dab.mins[ 2 ] );
		dst.bounds[ 1 ].Set( dab.maxs[ 0 ], dab.maxs[ 1 ], dab.maxs[ 2 ] );
	}

	return true;
}

uint32_t Proc_MaterialCookFlagsMask( const idMaterial* mat )
{
	if( mat == NULL )
	{
		return 0u;
	}
	uint32_t mask = 0u;
	if( mat->ShouldCreateBackSides() ) { mask |= ( 1u << 0 ); }
	if( mat->UseMikkTSpace() )         { mask |= ( 1u << 1 ); }
	if( mat->UseUnsmoothedTangents() ) { mask |= ( 1u << 2 ); }
	if( mat->IsOccluder() )            { mask |= ( 1u << 3 ); }
	if( mat->Deform() != DFRM_NONE )   { mask |= ( 1u << 4 ); }
	mask |= ( ( static_cast<uint32_t>( mat->Coverage() ) & 0x7u ) << 5 );
	return mask;
}

uint64_t Proc_ComputeCookRecipeHash64( const char* const* materialNames,
									   uint32_t numMaterials,
									   bool useSilRemap,
									   bool areaTangents )
{
	uint64_t h = FNV64_Init();
	h = FNV64_UpdateU8( h, useSilRemap ? 1u : 0u );
	h = FNV64_UpdateU8( h, areaTangents ? 1u : 0u );
	h = FNV64_UpdateU8( h, ( uint8_t )sizeof( triIndex_t ) );
	h = FNV64_UpdateU8( h, ( uint8_t )sizeof( idDrawVert ) );

	for( uint32_t i = 0; i < numMaterials; ++i )
	{
		const char* matName = ( materialNames != NULL && materialNames[ i ] != NULL ) ? materialNames[ i ] : "";
		const size_t len = std::strlen( matName );
		h = FNV64_Update( h, matName, len + 1u );
		const idMaterial* mat = ( len > 0u && declManager != NULL ) ? declManager->FindMaterial( matName ) : NULL;
		h = FNV64_UpdateU32( h, Proc_MaterialCookFlagsMask( mat ) );
	}
	return h;
}

const char* const* Proc_GetKnownSectionFourCCs( int& outCount )
{
	outCount = BPRC_KNOWN_SECTION_COUNT;
	return kBprcKnownFourCCs;
}

/*
===============================================================================
	Proc_ValidateDiskNodes
	Iterative O(N) 3-color DFS validating plane finiteness, child bounds,
	acyclicity, and max depth <= BPRC_MAX_NODE_TREE_DEPTH (512).
===============================================================================
*/
bool Proc_ValidateDiskNodes( const bprocDiskNode_t* nodes,
							 uint32_t numNodes,
							 int numPortalAreas,
							 idStr* outError )
{
	if( numNodes == 0u )
	{
		return true;
	}
	if( nodes == NULL )
	{
		SetErrFmt( outError, "NODE pointer is NULL for numNodes=%u", ( unsigned int )numNodes );
		return false;
	}
	if( numNodes > BPRC_MAX_AREA_NODES )
	{
		SetErrFmt( outError, "numNodes %u exceeds maximum %u", ( unsigned int )numNodes, ( unsigned int )BPRC_MAX_AREA_NODES );
		return false;
	}

	std::vector<uint32_t> parentCount( numNodes, 0u );

	for( uint32_t i = 0; i < numNodes; ++i )
	{
		const bprocDiskNode_t& n = nodes[ i ];
		if( !AllFinite( n.plane, 4 ) )
		{
			SetErrFmt( outError, "node[%u] has non-finite plane", ( unsigned int )i );
			return false;
		}
		for( int c = 0; c < 2; ++c )
		{
			const int32_t ch = n.children[ c ];
			if( ch == INT32_MIN )
			{
				SetErrFmt( outError, "node[%u].children[%d] == INT32_MIN", ( unsigned int )i, c );
				return false;
			}
			if( ch > 0 )
			{
				if( ( uint32_t )ch >= numNodes || ( uint32_t )ch == i )
				{
					SetErrFmt( outError, "node[%u].children[%d]=%d out of range [1..%u)",
							   ( unsigned int )i, c, ( int )ch, ( unsigned int )numNodes );
					return false;
				}
				if( ++parentCount[ ( uint32_t )ch ] > 1u )
				{
					SetErrFmt( outError, "shared child node (DAG/diamond) detected at node %u -> %d",
							   ( unsigned int )i, ( int )ch );
					return false;
				}
			}
			else if( ch < 0 && numPortalAreas >= 0 )
			{
				const int area = -1 - ( int )ch;
				if( area < 0 || area >= numPortalAreas )
				{
					SetErrFmt( outError, "node[%u].children[%d]=%d references area %d >= numPortalAreas %d",
							   ( unsigned int )i, c, ( int )ch, area, numPortalAreas );
					return false;
				}
			}
		}
	}

	struct dfsFrame_t
	{
		uint32_t nodeIdx;
		int32_t  depth;
		uint8_t  nextChild;
	};

	std::vector<uint8_t>    color( numNodes, 0u );         // 0=unvisited, 1=visiting, 2=done
	std::vector<dfsFrame_t> stack;
	stack.reserve( 64 );

	for( uint32_t root = 0; root < numNodes; ++root )
	{
		if( parentCount[ root ] != 0u || color[ root ] != 0u )
		{
			continue;
		}
		color[ root ] = 1u;
		stack.push_back( dfsFrame_t{ root, 0, 0u } );

		while( !stack.empty() )
		{
			dfsFrame_t& top = stack.back();
			if( top.nextChild < 2u )
			{
				const int32_t ch = nodes[ top.nodeIdx ].children[ top.nextChild++ ];
				if( ch > 0 )
				{
					const uint32_t childIdx = ( uint32_t )ch;
					if( color[ childIdx ] != 0u )
					{
						SetErrFmt( outError, "cycle or shared node detected in NODE tree (%u -> %u)",
								   ( unsigned int )top.nodeIdx, ( unsigned int )childIdx );
						return false;
					}
					const int32_t nextDepth = top.depth + 1;
					if( nextDepth > BPRC_MAX_NODE_TREE_DEPTH )
					{
						SetErrFmt( outError, "NODE tree depth exceeds %d", BPRC_MAX_NODE_TREE_DEPTH );
						return false;
					}
					color[ childIdx ] = 1u;
					stack.push_back( dfsFrame_t{ childIdx, nextDepth, 0u } );
				}
			}
			else
			{
				color[ top.nodeIdx ] = 2u;
				stack.pop_back();
			}
		}
	}

	for( uint32_t i = 0; i < numNodes; ++i )
	{
		if( color[ i ] == 0u )
		{
			SetErrFmt( outError, "disconnected cycle detected in NODE tree at node %u", ( unsigned int )i );
			return false;
		}
	}

	return true;
}

/*
===============================================================================
	Shared Pure-CPU Model Cooker (Proc_CookModel / Proc_CookWorld)
===============================================================================
*/
bool Proc_CookModel( const procRawModelInput_t& input,
					 procCookedModel_t& outModel,
					 idStr* outError )
{
	outModel = procCookedModel_t{};
	if( input.name.IsEmpty() )
	{
		SetErrFmt( outError, "Proc_CookModel: empty model name" );
		return false;
	}

	idRenderModelStatic* model = new( TAG_MODEL ) idRenderModelStatic();
	model->InitEmpty( input.name.c_str() );

	const dword opaqueWhite = PackColor( colorWhite );
	const int numSurfaces = ( int )input.surfaces.size();

	for( int i = 0; i < numSurfaces; ++i )
	{
		const procRawSurfaceInput_t& rs = input.surfaces[ ( size_t )i ];
		if( rs.vertexFormat != PROC_VERTEX_FORMAT_BASIC && rs.vertexFormat != PROC_VERTEX_FORMAT_COLOR )
		{
			delete model;
			SetErrFmt( outError, "Proc_CookModel: model '%s' surface %d bad vertexFormat %d",
					   input.name.c_str(), i, rs.vertexFormat );
			return false;
		}
		if( rs.numVerts < 0 || rs.numIndexes < 0 || ( rs.numIndexes % 3 ) != 0 )
		{
			delete model;
			SetErrFmt( outError, "Proc_CookModel: model '%s' surface %d invalid counts (verts=%d indexes=%d)",
					   input.name.c_str(), i, rs.numVerts, rs.numIndexes );
			return false;
		}
		const int floatsPerVert = ( rs.vertexFormat == PROC_VERTEX_FORMAT_COLOR ) ? PROC_VERTEX_FLOATS_COLOR : PROC_VERTEX_FLOATS_BASIC;
		if( rs.verts.size() != ( size_t )rs.numVerts * ( size_t )floatsPerVert ||
			rs.indexes.size() != ( size_t )rs.numIndexes )
		{
			delete model;
			SetErrFmt( outError, "Proc_CookModel: model '%s' surface %d array size mismatch",
					   input.name.c_str(), i );
			return false;
		}
		if( !rs.verts.empty() && !AllFinite( rs.verts.data(), ( int )rs.verts.size() ) )
		{
			delete model;
			SetErrFmt( outError, "Proc_CookModel: model '%s' surface %d contains non-finite vertex attribute",
					   input.name.c_str(), i );
			return false;
		}
		for( int j = 0; j < rs.numIndexes; ++j )
		{
			if( ( int )rs.indexes[ ( size_t )j ] >= rs.numVerts )
			{
				delete model;
				SetErrFmt( outError, "Proc_CookModel: model '%s' surface %d index[%d]=%u OOB (%d verts)",
						   input.name.c_str(), i, j, ( unsigned int )rs.indexes[ ( size_t )j ], rs.numVerts );
				return false;
			}
		}

		modelSurface_t surf;
		surf.id = i;
		surf.shader = declManager->FindMaterial( rs.materialName.c_str() );
		if( surf.shader != NULL )
		{
			const_cast<idMaterial*>( surf.shader )->AddReference();
		}

		srfTriangles_t* tri = R_AllocStaticTriSurf();
		surf.geometry = tri;
		tri->numVerts = rs.numVerts;
		tri->numIndexes = rs.numIndexes;

		// Work on a local copy of raw floats so CSR UV centering never mutates input
		idTempArray<float> verts( Max( rs.numVerts * floatsPerVert, 1 ) );
		if( rs.numVerts > 0 )
		{
			std::memcpy( verts.Ptr(), rs.verts.data(), ( size_t )rs.numVerts * ( size_t )floatsPerVert * sizeof( float ) );
		}

		// CSR island UV centering (identical to RenderWorld_load.cpp:348-470)
		if( tri->numVerts > 0 && tri->numIndexes >= 3 )
		{
			const triIndex_t* indexes = rs.indexes.data();
			idTempArray<int> vertIslands( tri->numVerts );
			idTempArray<bool> trisVisited( tri->numIndexes );
			vertIslands.Zero();
			trisVisited.Zero();
			int numIslands = 0;

			idTempArray<int> vertTriCount( tri->numVerts );
			idTempArray<int> vertTriOffset( tri->numVerts + 1 );
			idTempArray<int> vertTriCursor( tri->numVerts );
			idTempArray<int> adjTris( tri->numIndexes );
			vertTriCount.Zero();
			for( int t = 0; t < tri->numIndexes; t += 3 )
			{
				vertTriCount[ indexes[ t + 0 ] ]++;
				vertTriCount[ indexes[ t + 1 ] ]++;
				vertTriCount[ indexes[ t + 2 ] ]++;
			}
			vertTriOffset[ 0 ] = 0;
			for( int v = 0; v < tri->numVerts; v++ )
			{
				vertTriOffset[ v + 1 ] = vertTriOffset[ v ] + vertTriCount[ v ];
			}
			for( int v = 0; v < tri->numVerts; v++ )
			{
				vertTriCursor[ v ] = vertTriOffset[ v ];
			}
			for( int t = 0; t < tri->numIndexes; t += 3 )
			{
				adjTris[ vertTriCursor[ indexes[ t + 0 ] ]++ ] = t;
				adjTris[ vertTriCursor[ indexes[ t + 1 ] ]++ ] = t;
				adjTris[ vertTriCursor[ indexes[ t + 2 ] ]++ ] = t;
			}

			idTempArray<int> queue( Max( tri->numIndexes / 3, 1 ) );
			for( int j = 0; j < tri->numIndexes; j += 3 )
			{
				if( trisVisited[ j ] )
				{
					continue;
				}
				const int islandNum = ++numIslands;
				vertIslands[ indexes[ j + 0 ] ] = islandNum;
				vertIslands[ indexes[ j + 1 ] ] = islandNum;
				vertIslands[ indexes[ j + 2 ] ] = islandNum;
				trisVisited[ j ] = true;

				int queueHead = 0;
				int queueTail = 0;
				queue[ queueTail++ ] = j;
				while( queueHead < queueTail )
				{
					const int t = queue[ queueHead++ ];
					for( int c = 0; c < 3; c++ )
					{
						const int v = indexes[ t + c ];
						for( int a = vertTriOffset[ v ]; a < vertTriOffset[ v + 1 ]; a++ )
						{
							const int k = adjTris[ a ];
							if( trisVisited[ k ] )
							{
								continue;
							}
							vertIslands[ indexes[ k + 0 ] ] = islandNum;
							vertIslands[ indexes[ k + 1 ] ] = islandNum;
							vertIslands[ indexes[ k + 2 ] ] = islandNum;
							trisVisited[ k ] = true;
							queue[ queueTail++ ] = k;
						}
					}
				}
			}

			if( numIslands > 0 )
			{
				struct islandUvBounds_t
				{
					float minS, maxS;
					float minT, maxT;
				};
				idTempArray<islandUvBounds_t> islandBounds( numIslands + 1 );
				for( int j = 1; j <= numIslands; j++ )
				{
					islandBounds[ j ].minS = idMath::INFINITUM;
					islandBounds[ j ].minT = idMath::INFINITUM;
					islandBounds[ j ].maxS = -idMath::INFINITUM;
					islandBounds[ j ].maxT = -idMath::INFINITUM;
				}
				for( int k = 0; k < tri->numVerts; k++ )
				{
					const int island = vertIslands[ k ];
					if( island >= 1 && island <= numIslands )
					{
						islandUvBounds_t& b = islandBounds[ island ];
						const float s = verts[ k * floatsPerVert + 3 ];
						const float t = verts[ k * floatsPerVert + 4 ];
						b.minS = Min( b.minS, s );
						b.maxS = Max( b.maxS, s );
						b.minT = Min( b.minT, t );
						b.maxT = Max( b.maxT, t );
					}
				}
				for( int j = 1; j <= numIslands; j++ )
				{
					islandBounds[ j ].minS = ( float )idMath::Ftoi( ( islandBounds[ j ].minS + islandBounds[ j ].maxS ) * 0.5f );
					islandBounds[ j ].minT = ( float )idMath::Ftoi( ( islandBounds[ j ].minT + islandBounds[ j ].maxT ) * 0.5f );
				}
				for( int k = 0; k < tri->numVerts; k++ )
				{
					const int island = vertIslands[ k ];
					if( island >= 1 && island <= numIslands )
					{
						verts[ k * floatsPerVert + 3 ] -= islandBounds[ island ].minS;
						verts[ k * floatsPerVert + 4 ] -= islandBounds[ island ].minT;
					}
				}
			}
		}

		if( tri->numVerts > 0 )
		{
			R_AllocStaticTriSurfVerts( tri, tri->numVerts );
			for( int j = 0; j < tri->numVerts; j++ )
			{
				tri->verts[ j ].Clear();
				tri->verts[ j ].xyz[ 0 ] = verts[ j * floatsPerVert + 0 ];
				tri->verts[ j ].xyz[ 1 ] = verts[ j * floatsPerVert + 1 ];
				tri->verts[ j ].xyz[ 2 ] = verts[ j * floatsPerVert + 2 ];
				tri->verts[ j ].SetTexCoord( verts[ j * floatsPerVert + 3 ], verts[ j * floatsPerVert + 4 ] );
				tri->verts[ j ].SetNormal( verts[ j * floatsPerVert + 5 ], verts[ j * floatsPerVert + 6 ], verts[ j * floatsPerVert + 7 ] );
				if( rs.vertexFormat == PROC_VERTEX_FORMAT_COLOR )
				{
					tri->verts[ j ].SetColor( PackColorRound( idVec4( verts[ j * floatsPerVert + 8 ],
																	  verts[ j * floatsPerVert + 9 ],
																	  verts[ j * floatsPerVert + 10 ],
																	  verts[ j * floatsPerVert + 11 ] ) ) );
				}
				else
				{
					tri->verts[ j ].SetColor( opaqueWhite );
				}
			}
		}

		if( tri->numIndexes > 0 )
		{
			R_AllocStaticTriSurfIndexes( tri, tri->numIndexes );
			std::memcpy( tri->indexes, rs.indexes.data(), ( size_t )tri->numIndexes * sizeof( triIndex_t ) );
		}

		model->AddSurface( surf );
	}

	// Entity-0-only SetAreaChunk relocation before FinishSurfaces
	idVec3 chunkOrigin = vec3_origin;
	idBounds absBounds;
	absBounds.Clear();
	int effectiveAreaNum = -1;
	if( input.isWorldArea && input.areaNum >= 0 )
	{
		if( input.areaNum >= PROC_MAX_AREA_CHUNKS )
		{
			common->Warning( "%s is not treated as a world area: its area number is past PROC_MAX_AREA_CHUNKS", model->Name() );
		}
		else
		{
			effectiveAreaNum = input.areaNum;
		}
	}

	if( effectiveAreaNum >= 0 )
	{
		const int numAreaSurfaces = model->NumSurfaces();
		idTempArray<modelSurface_t> areaSurfaces( Max( numAreaSurfaces, 1 ) );
		for( int i = 0; i < numAreaSurfaces; i++ )
		{
			areaSurfaces[ i ] = *model->Surface( i );
			R_BoundTriSurf( areaSurfaces[ i ].geometry );
		}
		R_BoundModelSurfaces( areaSurfaces.Ptr(), numAreaSurfaces, absBounds );

		if( !absBounds.IsCleared() )
		{
			for( int i = 0; i < 3; i++ )
			{
				const double center = ( ( double )absBounds[ 0 ][ i ] + ( double )absBounds[ 1 ][ i ] ) * 0.5;
				chunkOrigin[ i ] = ( float )( PROC_AREA_CHUNK_SNAP * std::floor( center / PROC_AREA_CHUNK_SNAP + 0.5 ) );
			}
		}

		for( int i = 0; i < numAreaSurfaces; i++ )
		{
			srfTriangles_t* tri = areaSurfaces[ i ].geometry;
			for( int j = 0; j < tri->numVerts; j++ )
			{
				tri->verts[ j ].xyz -= chunkOrigin;
			}
		}
	}

	model->SetStaticWorldModel( effectiveAreaNum >= 0 );
	model->FinishSurfaces( false );

	if( effectiveAreaNum >= 0 && r_areaTangents.GetBool() )
	{
		R_DeriveAreaTangents( model );
	}
	if( effectiveAreaNum >= 0 && r_areaTangentsLog.GetBool() )
	{
		int copies = 0;
		int differ = 0;
		R_CountAreaTangentSeams( model, &copies, &differ );
		common->Printf( "area tangents: %s: %i surfaces, %i vertex copies another surface holds at the same position, normal and material, %i of them with other tangent bytes ( r_areaTangents %i )\n",
						model->Name(), model->NumSurfaces(), copies, differ, r_areaTangents.GetInteger() );
	}

	outModel.model       = model;
	outModel.isWorldArea = ( effectiveAreaNum >= 0 );
	outModel.areaNum     = effectiveAreaNum;
	outModel.chunkOrigin = chunkOrigin;
	outModel.absBounds   = absBounds;
	return true;
}

bool Proc_CookWorld( const procCookInput_t& input,
					 procCookedWorld_t& outWorld,
					 idStr* outError )
{
	outWorld.Clear();
	outWorld.ownsModels         = true;
	outWorld.procSourceVersion  = input.procSourceVersion;
	outWorld.mapFileGeometryCRC = input.mapFileGeometryCRC;
	outWorld.numPortalAreas     = input.numPortalAreas;
	outWorld.portals            = input.portals;
	outWorld.nodes              = input.nodes;
	outWorld.emissivePanels     = input.emissivePanels;
	outWorld.decalProjs         = input.decalProjs;
	outWorld.shareChunks        = input.shareChunks;
	outWorld.sharePlaces        = input.sharePlaces;
	outWorld.shareAreaBounds    = input.shareAreaBounds;
	outWorld.dstrBytes          = input.dstrBytes;

	if( !outWorld.sharePlaces.empty() )
	{
		const uint32_t effectiveAreas = ( outWorld.numPortalAreas > 0u ) ? outWorld.numPortalAreas : 1u;
		if( outWorld.shareChunks.empty() )
		{
			outWorld.Clear();
			SetErrFmt( outError, "Proc_CookWorld: sharePlaces non-empty with 0 shareChunks" );
			return false;
		}
		for( size_t i = 0; i < outWorld.shareChunks.size(); ++i )
		{
			if( outWorld.shareChunks[ i ].modelName.IsEmpty() )
			{
				outWorld.Clear();
				SetErrFmt( outError, "Proc_CookWorld: shareChunks[%llu] has empty modelName", ( unsigned long long )i );
				return false;
			}
		}
		for( size_t i = 0; i < outWorld.sharePlaces.size(); ++i )
		{
			const procSharePlace_t& sp = outWorld.sharePlaces[ i ];
			if( sp.chunkIndex < 0 || ( size_t )sp.chunkIndex >= outWorld.shareChunks.size() ||
				( sp.flags & ~BPRC_KNOWN_SHARE_PLACE_FLAGS ) != 0u ||
				sp.areaNum < -1 || ( sp.areaNum >= 0 && ( uint32_t )sp.areaNum >= effectiveAreas ) ||
				!AllFiniteDouble( sp.origin, 3 ) || !AllFiniteDouble( sp.rotation, 9 ) )
			{
				outWorld.Clear();
				SetErrFmt( outError, "Proc_CookWorld: invalid sharePlaces[%llu]", ( unsigned long long )i );
				return false;
			}
		}
		for( size_t i = 0; i < outWorld.shareAreaBounds.size(); ++i )
		{
			const procShareAreaBounds_t& sab = outWorld.shareAreaBounds[ i ];
			if( sab.areaNum < 0 || ( uint32_t )sab.areaNum >= effectiveAreas ||
				!AllFinite( sab.bounds[ 0 ].ToFloatPtr(), 3 ) || !AllFinite( sab.bounds[ 1 ].ToFloatPtr(), 3 ) ||
				sab.bounds[ 0 ][ 0 ] > sab.bounds[ 1 ][ 0 ] ||
				sab.bounds[ 0 ][ 1 ] > sab.bounds[ 1 ][ 1 ] ||
				sab.bounds[ 0 ][ 2 ] > sab.bounds[ 1 ][ 2 ] )
			{
				outWorld.Clear();
				SetErrFmt( outError, "Proc_CookWorld: invalid shareAreaBounds[%llu]", ( unsigned long long )i );
				return false;
			}
		}
	}

	outWorld.models.reserve( input.models.size() );
	for( size_t i = 0; i < input.models.size(); ++i )
	{
		procCookedModel_t cooked;
		if( !Proc_CookModel( input.models[ i ], cooked, outError ) )
		{
			outWorld.Clear();
			return false;
		}
		outWorld.models.push_back( cooked );
	}
	return true;
}

/*
===============================================================================
	UBC1 'BPRC' v2 Serialization & Pre-Commit Verification
===============================================================================
*/
bool WriteUbcProcToWriter( idBinContainerWriter& writer,
						   const procCookedWorld_t& world,
						   int64_t sourceTimestamp,
						   uint64_t sourceLength,
						   uint64_t* outContentHash64,
						   idStr* outError )
{
	if( outError != NULL )
	{
		outError->Clear();
	}
	if( outContentHash64 != NULL )
	{
		*outContentHash64 = 0ULL;
	}
	if( !writer.IsOpen() )
	{
		SetErrFmt( outError, "idBinContainerWriter is not open" );
		return false;
	}

	bprocPackedData_t packed;
	if( !BuildPackedBprocData( world, packed, outError ) )
	{
		return false;
	}
	if( !EmitPackedBprocSections( writer, packed, world.mapFileGeometryCRC, sourceTimestamp, sourceLength, outError ) )
	{
		return false;
	}
	if( outContentHash64 != NULL )
	{
		*outContentHash64 = packed.contentHash64;
	}
	return true;
}

bool WriteUbcProcToMemory( idFile_Memory* targetMemFile,
						   const procCookedWorld_t& world,
						   bool fromSourceCache,
						   int64_t sourceTimestamp,
						   uint64_t sourceLength,
						   idStr* outError )
{
	if( outError != NULL )
	{
		outError->Clear();
	}
	if( targetMemFile == NULL )
	{
		SetErrFmt( outError, "null targetMemFile" );
		return false;
	}

	bprocPackedData_t packed;
	if( !BuildPackedBprocData( world, packed, outError ) )
	{
		return false;
	}

	uint16_t containerFlags = UBC_FLAG_SECTION_CRCS | UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH;
	if( fromSourceCache )
	{
		containerFlags |= UBC_FLAG_FROM_SOURCE_CACHE;
	}

	const size_t estBytes =
		sizeof( ubcHeader_t ) +
		( size_t )packed.sectionCount * sizeof( ubcSectionEntry_t ) +
		packed.nodes.size() * sizeof( bprocDiskNode_t ) +
		packed.portals.size() * sizeof( bprocDiskPortal_t ) +
		packed.portalPoints.size() * sizeof( float ) +
		packed.strt.size() +
		packed.mats.size() * sizeof( bprocStringRef_t ) +
		packed.models.size() * sizeof( bprocDiskModel_t ) +
		packed.surfs.size() * sizeof( bprocDiskSurface_t ) +
		packed.verts.size() * sizeof( idDrawVert ) +
		( packed.indexes.size() + packed.silIndexes.size() ) * sizeof( triIndex_t ) +
		packed.domTris.size() * sizeof( dominantTri_t ) +
		( packed.mirroredVerts.size() + packed.dupVerts.size() ) * sizeof( int32_t ) +
		packed.mocVerts.size() * sizeof( idVec4 ) +
		packed.mocIndexes.size() * sizeof( uint32_t ) +
		packed.emisPanels.size() * sizeof( bprocDiskEmissivePanel_t ) +
		packed.emisSurfs.size() * sizeof( bprocAreaSurfPair_t ) +
		packed.declProjs.size() * sizeof( bprocDiskDecalProj_t ) +
		( packed.declSurfs.size() + packed.declFallbackSurfs.size() ) * sizeof( bprocAreaSurfPair_t ) +
		( packed.hasShrl ? ( sizeof( bprocShrlHead_t ) +
							 packed.shrlChunkRefs.size() * sizeof( bprocStringRef_t ) +
							 packed.shrlPlaces.size() * sizeof( bprocDiskSharePlace_t ) +
							 packed.shrlAreaBounds.size() * sizeof( bprocDiskShareAreaBounds_t ) ) : 0u ) +
		packed.dstrBytes.size() +
		4096u;

	idBinContainerWriter writer;
	if( !writer.BeginMemory( targetMemFile, BPRC_UBC_ASSET_TYPE, BPRC_UBC_FORMAT_VERSION,
							 packed.sectionCount, containerFlags, estBytes ) )
	{
		SetErrFmt( outError, "BeginMemory failed: %s", writer.GetLastError() );
		return false;
	}
	if( !EmitPackedBprocSections( writer, packed, world.mapFileGeometryCRC, sourceTimestamp, sourceLength, outError ) )
	{
		writer.Abort();
		return false;
	}
	if( !writer.Commit() )
	{
		SetErrFmt( outError, "Commit failed: %s", writer.GetLastError() );
		return false;
	}
	return true;
}

bool WriteUbcProcAtomic( const char* relPath,
						 const char* basePath,
						 const procCookedWorld_t& world,
						 bool fromSourceCache,
						 int64_t sourceTimestamp,
						 uint64_t sourceLength,
						 bool durableSync,
						 bool verifyBeforeCommit,
						 idStr* outError )
{
	if( outError != NULL )
	{
		outError->Clear();
	}
	if( relPath == NULL || relPath[ 0 ] == '\0' )
	{
		SetErrFmt( outError, "empty relPath" );
		return false;
	}

	if( verifyBeforeCommit )
	{
		idFile_Memory mem( relPath );
		if( !WriteUbcProcToMemory( &mem, world, fromSourceCache, sourceTimestamp, sourceLength, outError ) )
		{
			return false;
		}
		const int64 memLen = mem.Length64();
		if( memLen <= 0 || memLen > ( int64 )INT_MAX )
		{
			SetErrFmt( outError, "invalid serialized BPRC buffer size %lld", ( long long )memLen );
			return false;
		}
		if( !ValidateUbcProcMemoryBuffer( mem.GetDataPtr(), ( size_t )memLen, &world, outError ) )
		{
			return false;
		}
		return WriteMemoryBufferAtomic( relPath, basePath, mem.GetDataPtr(), ( size_t )memLen, durableSync, outError );
	}

	bprocPackedData_t packed;
	if( !BuildPackedBprocData( world, packed, outError ) )
	{
		return false;
	}

	uint16_t containerFlags = UBC_FLAG_SECTION_CRCS | UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH;
	if( fromSourceCache )
	{
		containerFlags |= UBC_FLAG_FROM_SOURCE_CACHE;
	}

	idBinContainerWriter writer;
	if( !writer.BeginRelative( relPath, basePath, BPRC_UBC_ASSET_TYPE, BPRC_UBC_FORMAT_VERSION,
							   packed.sectionCount, containerFlags, durableSync ) )
	{
		SetErrFmt( outError, "BeginRelative('%s') failed: %s", relPath, writer.GetLastError() );
		return false;
	}
	if( !EmitPackedBprocSections( writer, packed, world.mapFileGeometryCRC, sourceTimestamp, sourceLength, outError ) )
	{
		writer.Abort();
		return false;
	}
	if( !writer.Commit() )
	{
		SetErrFmt( outError, "Commit('%s') failed: %s", relPath, writer.GetLastError() );
		return false;
	}
	return true;
}

bool ValidateUbcProcMemoryBuffer( const void* data,
								  size_t size,
								  const procCookedWorld_t* expectedWorld,
								  idStr* outError )
{
	if( outError != NULL )
	{
		outError->Clear();
	}
	if( data == NULL || size < sizeof( ubcHeader_t ) )
	{
		SetErrFmt( outError, "ValidateUbcProcMemoryBuffer: truncated buffer" );
		return false;
	}

	idBinOwnedSlab slab;
	if( !slab.Allocate( size, TAG_TEMP ) )
	{
		SetErrFmt( outError, "ValidateUbcProcMemoryBuffer: OOM" );
		return false;
	}
	std::memcpy( slab.MutableData(), data, size );

	idBinContainerReader reader;
	// Full CRC + strict 0x00 padding verification (mode 2)
	if( !reader.OpenFromSlab( std::move( slab ), BPRC_UBC_ASSET_TYPE,
							  BPRC_UBC_FORMAT_VERSION, BPRC_UBC_FORMAT_VERSION, 2 ) )
	{
		SetErrFmt( outError, "ValidateUbcProcMemoryBuffer: %s", reader.GetLastError() );
		return false;
	}
	if( !reader.ValidateRequiredSections( kBprcKnownFourCCs, BPRC_KNOWN_SECTION_COUNT ) )
	{
		SetErrFmt( outError, "ValidateUbcProcMemoryBuffer: %s", reader.GetLastError() );
		return false;
	}

	const ubcHeader_t& hdr = reader.GetHeader();
	if( ( hdr.assetFlags & ~BPRC_KNOWN_ASSET_FLAGS ) != 0u )
	{
		SetErrFmt( outError, "unknown assetFlags 0x%08x", ( unsigned int )hdr.assetFlags );
		return false;
	}

	// HEAD
	idBinSpanReader headSpan;
	bprocHead_t head;
	if( !reader.GetSectionSpan( BPRC_SEC_HEAD, headSpan ) ||
		headSpan.Size() != sizeof( bprocHead_t ) ||
		!headSpan.ReadPOD( head ) )
	{
		SetErrFmt( outError, "missing or malformed HEAD section" );
		return false;
	}
	if( ( head.procSourceVersion != 3u && head.procSourceVersion != 4u && head.procSourceVersion != 5u ) ||
		head.sizeofTriIndex != ( uint32_t )sizeof( triIndex_t ) ||
		!std::isfinite( head.areaChunkSnap ) || head.areaChunkSnap <= 0.0 ||
		head.headFlags != 0u || head.reserved != 0u )
	{
		SetErrFmt( outError, "invalid HEAD fields" );
		return false;
	}

	// NODE
	const int nodeSecIdx = reader.FindSection( BPRC_SEC_NODE );
	if( nodeSecIdx < 0 )
	{
		SetErrFmt( outError, "missing NODE section" );
		return false;
	}
	uint64_t nodeSize = 0;
	const byte* nodePtr = reader.GetSectionPtr( nodeSecIdx, &nodeSize );
	if( reader.GetSection( nodeSecIdx ).elemCount != head.numAreaNodes ||
		nodeSize != ( uint64_t )head.numAreaNodes * sizeof( bprocDiskNode_t ) )
	{
		SetErrFmt( outError, "NODE size/count mismatch" );
		return false;
	}
	const bprocDiskNode_t* diskNodes = ( head.numAreaNodes > 0u ) ? reinterpret_cast<const bprocDiskNode_t*>( nodePtr ) : NULL;
	if( !Proc_ValidateDiskNodes( diskNodes, head.numAreaNodes, ( int )head.numPortalAreas, outError ) )
	{
		return false;
	}

	// PORT
	const int portSecIdx = reader.FindSection( BPRC_SEC_PORT );
	if( portSecIdx < 0 )
	{
		SetErrFmt( outError, "missing PORT section" );
		return false;
	}
	uint64_t portSize = 0;
	const byte* portPtr = reader.GetSectionPtr( portSecIdx, &portSize );
	if( portSize < sizeof( bprocPortalHead_t ) )
	{
		SetErrFmt( outError, "truncated PORT header" );
		return false;
	}
	bprocPortalHead_t portHead;
	std::memcpy( &portHead, portPtr, sizeof( portHead ) );
	if( portHead.reserved != 0u ||
		portHead.numPortalAreas != head.numPortalAreas ||
		portHead.numInterAreaPortals != head.numInterAreaPortals )
	{
		SetErrFmt( outError, "PORT header mismatch" );
		return false;
	}
	const uint64_t expectPortBytes = ( uint64_t )sizeof( bprocPortalHead_t ) +
									 ( uint64_t )portHead.numInterAreaPortals * sizeof( bprocDiskPortal_t ) +
									 ( uint64_t )portHead.totalPoints * 3ULL * sizeof( float );
	if( portSize != expectPortBytes )
	{
		SetErrFmt( outError, "PORT size mismatch" );
		return false;
	}
	const bprocDiskPortal_t* diskPortals = ( portHead.numInterAreaPortals > 0u )
		? reinterpret_cast<const bprocDiskPortal_t*>( portPtr + sizeof( bprocPortalHead_t ) )
		: NULL;

	// STRT & MATS + cookRecipeHash64 (read before contentHash64 so SHRL chunk names can be validated & hashed)
	const int strtSecIdx = reader.FindSection( BPRC_SEC_STRT );
	const int matsSecIdx = reader.FindSection( BPRC_SEC_MATS );
	if( strtSecIdx < 0 || matsSecIdx < 0 )
	{
		SetErrFmt( outError, "missing STRT or MATS section" );
		return false;
	}
	uint64_t strtSize = 0;
	const byte* strtPtr = reader.GetSectionPtr( strtSecIdx, &strtSize );
	uint64_t matsSize = 0;
	const byte* matsPtr = reader.GetSectionPtr( matsSecIdx, &matsSize );
	if( matsSize != ( uint64_t )head.numMaterials * sizeof( bprocStringRef_t ) )
	{
		SetErrFmt( outError, "MATS size mismatch" );
		return false;
	}
	std::vector<const char*> matNames( head.numMaterials, NULL );
	for( uint32_t i = 0; i < head.numMaterials; ++i )
	{
		bprocStringRef_t ref;
		std::memcpy( &ref, matsPtr + ( size_t )i * sizeof( ref ), sizeof( ref ) );
		if( !ValidateStrtRef( strtPtr, strtSize, ref.nameOffset, ref.nameLength, false ) )
		{
			SetErrFmt( outError, "MATS[%u] invalid STRT ref", ( unsigned int )i );
			return false;
		}
		matNames[ i ] = reinterpret_cast<const char*>( strtPtr + ref.nameOffset );
	}
	const uint64_t liveRecipe = Proc_ComputeCookRecipeHash64( matNames.empty() ? NULL : matNames.data(),
															  head.numMaterials,
															  r_useSilRemap.GetBool(), r_areaTangents.GetBool() );
	if( head.cookRecipeHash64 != liveRecipe )
	{
		SetErrFmt( outError, "cookRecipeHash64 mismatch in pre-commit verify" );
		return false;
	}

	// SHRL (optional, REQUIRED when present for WP-SL5)
	const int shrlSecIdx = reader.FindSection( BPRC_SEC_SHRL );
	const bool flagShrl  = ( hdr.assetFlags & BPRC_ASSET_FLAG_HAS_SHARELOCK ) != 0u;
	if( ( shrlSecIdx >= 0 ) != flagShrl )
	{
		SetErrFmt( outError, "SHRL section presence (%d) disagrees with BPRC_ASSET_FLAG_HAS_SHARELOCK (%d)",
				   ( shrlSecIdx >= 0 ) ? 1 : 0, flagShrl ? 1 : 0 );
		return false;
	}

	// DSTR (optional, REQUIRED when present for SJ4-A)
	const int dstrSecIdx = reader.FindSection( BPRC_SEC_DSTR );
	const bool flagDstr  = ( hdr.assetFlags & BPRC_ASSET_FLAG_HAS_DESTRUCT ) != 0u;
	if( ( dstrSecIdx >= 0 ) != flagDstr )
	{
		SetErrFmt( outError, "DSTR section presence (%d) disagrees with BPRC_ASSET_FLAG_HAS_DESTRUCT (%d)",
				   ( dstrSecIdx >= 0 ) ? 1 : 0, flagDstr ? 1 : 0 );
		return false;
	}

	const uint64_t baseCompileId = Proc_ComputeStructureCompileId( head.numPortalAreas, diskPortals,
																   head.numInterAreaPortals, diskNodes, head.numAreaNodes );
	bprocShrlHead_t shrlHead;
	std::memset( &shrlHead, 0, sizeof( shrlHead ) );
	std::vector<procShareChunk_t> shrlChunks;
	std::vector<procSharePlace_t> shrlPlaces;
	std::vector<procShareAreaBounds_t> shrlAreaBounds;
	std::vector<const char*> chunkNamePtrs;
	const bprocDiskSharePlace_t* diskShrlPlaces = NULL;
	const bprocDiskShareAreaBounds_t* diskShrlBounds = NULL;
	if( shrlSecIdx >= 0 )
	{
		uint64_t shrlSize = 0;
		const byte* shrlPtr = reader.GetSectionPtr( shrlSecIdx, &shrlSize );
		const uint32_t effectiveAreas = ( head.numPortalAreas > 0u ) ? head.numPortalAreas : 1u;
		if( !Proc_ValidateAndReadShrlSection( shrlPtr, shrlSize, strtPtr, strtSize, effectiveAreas,
											  shrlHead, shrlChunks, shrlPlaces, shrlAreaBounds, outError ) )
		{
			return false;
		}
		if( reader.GetSection( shrlSecIdx ).elemCount != shrlHead.numPlaces )
		{
			SetErrFmt( outError, "SHRL elemCount %u != numPlaces %u",
					   ( unsigned int )reader.GetSection( shrlSecIdx ).elemCount, ( unsigned int )shrlHead.numPlaces );
			return false;
		}
		chunkNamePtrs.resize( shrlChunks.size(), NULL );
		for( size_t i = 0; i < shrlChunks.size(); ++i )
		{
			chunkNamePtrs[ i ] = shrlChunks[ i ].modelName.c_str();
		}
		const uint64_t placesOff = sizeof( bprocShrlHead_t ) + ( uint64_t )shrlHead.numChunks * sizeof( bprocStringRef_t );
		const uint64_t boundsOff = placesOff + ( uint64_t )shrlHead.numPlaces * sizeof( bprocDiskSharePlace_t );
		diskShrlPlaces = reinterpret_cast<const bprocDiskSharePlace_t*>( shrlPtr + placesOff );
		diskShrlBounds = ( shrlHead.numAreaBounds > 0u )
			? reinterpret_cast<const bprocDiskShareAreaBounds_t*>( shrlPtr + boundsOff )
			: NULL;
	}

	uint64_t dstrSize = 0;
	const byte* dstrPtr = NULL;
	if( dstrSecIdx >= 0 )
	{
		dstrPtr = reader.GetSectionPtr( dstrSecIdx, &dstrSize );
		idList<destructObject_t> dstrObjs;
		idStr dstrErr;
		if( !Destruct_DeserializeDstrSection( dstrPtr, ( size_t )dstrSize, dstrObjs, dstrErr ) )
		{
			SetErrFmt( outError, "DSTR validation failed: %s", dstrErr.c_str() );
			return false;
		}
		if( reader.GetSection( dstrSecIdx ).elemCount != ( uint32_t )dstrObjs.Num() )
		{
			SetErrFmt( outError, "DSTR elemCount %u != numObjects %d",
					   ( unsigned int )reader.GetSection( dstrSecIdx ).elemCount, dstrObjs.Num() );
			return false;
		}
	}

	const uint64_t expectedContentHash = Proc_ComputeBprocContentHash64( baseCompileId, shrlSecIdx >= 0,
																		 ( shrlSecIdx >= 0 ) ? &shrlHead : NULL,
																		 chunkNamePtrs.empty() ? NULL : chunkNamePtrs.data(),
																		 diskShrlPlaces, diskShrlBounds,
																		 dstrPtr, ( size_t )dstrSize );

	// contentHash64 check
	if( ( hdr.containerFlags & UBC_FLAG_HAS_CONTENT_HASH ) == 0u || hdr.contentHash64 != expectedContentHash )
	{
		SetErrFmt( outError, "contentHash64 mismatch (stored=0x%016llx computed=0x%016llx)",
				   ( unsigned long long )hdr.contentHash64, ( unsigned long long )expectedContentHash );
		return false;
	}

	// Verify O(1) 'NODE' seek returns identical nodes
	if( size <= ( size_t )INT_MAX )
	{
		idFile_Memory memCheck( "bproc_verify_nodes", reinterpret_cast<const char*>( data ), ( int )size );
		idList<bprocDiskNode_t> seekNodes;
		if( !ReadUbcProcNodesOnly( &memCheck, seekNodes, outError ) )
		{
			return false;
		}
		if( ( uint32_t )seekNodes.Num() != head.numAreaNodes ||
			( head.numAreaNodes > 0u && std::memcmp( seekNodes.Ptr(), diskNodes, ( size_t )nodeSize ) != 0 ) )
		{
			SetErrFmt( outError, "ReadUbcProcNodesOnly mismatch against NODE section" );
			return false;
		}
	}

	// If expectedWorld supplied, verify bit-exact parity of packed sections
	if( expectedWorld != NULL )
	{
		bprocPackedData_t expectedPacked;
		if( !BuildPackedBprocData( *expectedWorld, expectedPacked, outError ) )
		{
			return false;
		}
		if( std::memcmp( &head, &expectedPacked.head, sizeof( bprocHead_t ) ) != 0 )
		{
			SetErrFmt( outError, "HEAD mismatch against expectedWorld" );
			return false;
		}
		auto checkSecExact = [&]( const char fourCC[ 4 ], const void* expPtr, uint64_t expBytes ) -> bool
		{
			const int idx = reader.FindSection( fourCC );
			if( idx < 0 )
			{
				SetErrFmt( outError, "missing section '%.4s' in expectedWorld compare", fourCC );
				return false;
			}
			uint64_t secBytes = 0;
			const byte* secPtr = reader.GetSectionPtr( idx, &secBytes );
			if( secBytes != expBytes || ( expBytes > 0u && std::memcmp( secPtr, expPtr, ( size_t )expBytes ) != 0 ) )
			{
				SetErrFmt( outError, "section '%.4s' byte mismatch against expectedWorld", fourCC );
				return false;
			}
			return true;
		};
		if( !checkSecExact( BPRC_SEC_NODE, expectedPacked.nodes.empty() ? NULL : expectedPacked.nodes.data(), ( uint64_t )expectedPacked.nodes.size() * sizeof( bprocDiskNode_t ) ) ||
			!checkSecExact( BPRC_SEC_STRT, expectedPacked.strt.empty() ? NULL : expectedPacked.strt.data(), ( uint64_t )expectedPacked.strt.size() ) ||
			!checkSecExact( BPRC_SEC_MATS, expectedPacked.mats.empty() ? NULL : expectedPacked.mats.data(), ( uint64_t )expectedPacked.mats.size() * sizeof( bprocStringRef_t ) ) ||
			!checkSecExact( BPRC_SEC_MODL, expectedPacked.models.empty() ? NULL : expectedPacked.models.data(), ( uint64_t )expectedPacked.models.size() * sizeof( bprocDiskModel_t ) ) ||
			!checkSecExact( BPRC_SEC_SURF, expectedPacked.surfs.empty() ? NULL : expectedPacked.surfs.data(), ( uint64_t )expectedPacked.surfs.size() * sizeof( bprocDiskSurface_t ) ) ||
			!checkSecExact( BPRC_SEC_VERT, expectedPacked.verts.empty() ? NULL : expectedPacked.verts.data(), ( uint64_t )expectedPacked.verts.size() * sizeof( idDrawVert ) ) )
		{
			return false;
		}
		if( ( reader.FindSection( BPRC_SEC_AUXV ) >= 0 ) != expectedPacked.hasAuxv ||
			( reader.FindSection( BPRC_SEC_MOCG ) >= 0 ) != expectedPacked.hasMocg ||
			( reader.FindSection( BPRC_SEC_EMIS ) >= 0 ) != expectedPacked.hasEmis ||
			( reader.FindSection( BPRC_SEC_DECL ) >= 0 ) != expectedPacked.hasDecl ||
			( reader.FindSection( BPRC_SEC_SHRL ) >= 0 ) != expectedPacked.hasShrl ||
			( reader.FindSection( BPRC_SEC_DSTR ) >= 0 ) != expectedPacked.hasDstr )
		{
			SetErrFmt( outError, "optional section presence mismatch against expectedWorld" );
			return false;
		}
		if( expectedPacked.hasDstr &&
			!checkSecExact( BPRC_SEC_DSTR, expectedPacked.dstrBytes.data(), ( uint64_t )expectedPacked.dstrBytes.size() ) )
		{
			return false;
		}
		if( expectedPacked.hasShrl )
		{
			const int shrlIdx = reader.FindSection( BPRC_SEC_SHRL );
			uint64_t shrlBytes = 0;
			const byte* shrlData = reader.GetSectionPtr( shrlIdx, &shrlBytes );
			const uint64_t cOff = sizeof( bprocShrlHead_t );
			const uint64_t pOff = cOff + ( uint64_t )expectedPacked.shrlChunkRefs.size() * sizeof( bprocStringRef_t );
			const uint64_t bOff = pOff + ( uint64_t )expectedPacked.shrlPlaces.size() * sizeof( bprocDiskSharePlace_t );
			const uint64_t expShrlBytes = bOff + ( uint64_t )expectedPacked.shrlAreaBounds.size() * sizeof( bprocDiskShareAreaBounds_t );
			if( shrlBytes != expShrlBytes ||
				std::memcmp( shrlData, &expectedPacked.shrlHead, sizeof( bprocShrlHead_t ) ) != 0 ||
				( !expectedPacked.shrlChunkRefs.empty() && std::memcmp( shrlData + cOff, expectedPacked.shrlChunkRefs.data(), expectedPacked.shrlChunkRefs.size() * sizeof( bprocStringRef_t ) ) != 0 ) ||
				( !expectedPacked.shrlPlaces.empty() && std::memcmp( shrlData + pOff, expectedPacked.shrlPlaces.data(), expectedPacked.shrlPlaces.size() * sizeof( bprocDiskSharePlace_t ) ) != 0 ) ||
				( !expectedPacked.shrlAreaBounds.empty() && std::memcmp( shrlData + bOff, expectedPacked.shrlAreaBounds.data(), expectedPacked.shrlAreaBounds.size() * sizeof( bprocDiskShareAreaBounds_t ) ) != 0 ) )
			{
				SetErrFmt( outError, "SHRL section byte mismatch against expectedWorld" );
				return false;
			}
		}
		// Verify INDX section bytes
		{
			const int indxIdx = reader.FindSection( BPRC_SEC_INDX );
			if( indxIdx < 0 )
			{
				SetErrFmt( outError, "missing INDX section" );
				return false;
			}
			uint64_t indxSize = 0;
			const byte* indxPtr = reader.GetSectionPtr( indxIdx, &indxSize );
			const uint64_t expIndxSize = ( uint64_t )expectedPacked.indxHead.silByteOffset +
										 ( uint64_t )expectedPacked.silIndexes.size() * sizeof( triIndex_t );
			if( indxSize != expIndxSize ||
				std::memcmp( indxPtr, &expectedPacked.indxHead, sizeof( bprocIndxHead_t ) ) != 0 ||
				( !expectedPacked.indexes.empty() && std::memcmp( indxPtr + sizeof( bprocIndxHead_t ), expectedPacked.indexes.data(), expectedPacked.indexes.size() * sizeof( triIndex_t ) ) != 0 ) ||
				( !expectedPacked.silIndexes.empty() && std::memcmp( indxPtr + expectedPacked.indxHead.silByteOffset, expectedPacked.silIndexes.data(), expectedPacked.silIndexes.size() * sizeof( triIndex_t ) ) != 0 ) )
			{
				SetErrFmt( outError, "INDX section byte mismatch against expectedWorld" );
				return false;
			}
		}
		if( expectedPacked.hasMocg )
		{
			const int mocIdx = reader.FindSection( BPRC_SEC_MOCG );
			uint64_t mocSize = 0;
			const byte* mocPtr = reader.GetSectionPtr( mocIdx, &mocSize );
			const uint64_t expMocSize = ( uint64_t )expectedPacked.mocHead.mocIdxByteOffset +
										( uint64_t )expectedPacked.mocIndexes.size() * sizeof( uint32_t );
			if( mocSize != expMocSize ||
				std::memcmp( mocPtr, &expectedPacked.mocHead, sizeof( bprocMocHead_t ) ) != 0 ||
				( !expectedPacked.mocVerts.empty() && std::memcmp( mocPtr + sizeof( bprocMocHead_t ), expectedPacked.mocVerts.data(), expectedPacked.mocVerts.size() * sizeof( idVec4 ) ) != 0 ) ||
				( !expectedPacked.mocIndexes.empty() && std::memcmp( mocPtr + expectedPacked.mocHead.mocIdxByteOffset, expectedPacked.mocIndexes.data(), expectedPacked.mocIndexes.size() * sizeof( uint32_t ) ) != 0 ) )
			{
				SetErrFmt( outError, "MOCG section byte mismatch against expectedWorld" );
				return false;
			}
		}
	}

	return true;
}

/*
===============================================================================
	Proc_RemoveStaleBprocBothPaths
===============================================================================
*/
void Proc_RemoveStaleBprocBothPaths( const char* generatedRelPath )
{
	if( fileSystem == NULL || generatedRelPath == NULL || generatedRelPath[ 0 ] == '\0' )
	{
		return;
	}
	idStr baseOS;
	const char* os1 = fileSystem->RelativePathToOSPath( generatedRelPath, "fs_basepath" );
	if( os1 != NULL && os1[ 0 ] != '\0' )
	{
		baseOS = os1;
		FS_RemoveExplicitOSFile( baseOS.c_str() );
	}
	const char* os2 = fileSystem->RelativePathToOSPath( generatedRelPath, "fs_savepath" );
	if( os2 != NULL && os2[ 0 ] != '\0' && ( baseOS.IsEmpty() || idStr::IcmpPath( baseOS.c_str(), os2 ) != 0 ) )
	{
		FS_RemoveExplicitOSFile( os2 );
	}
}

/*
===============================================================================
	O(1) 'NODE' Seek: ReadUbcProcNodesOnly & ReadUbcProcNodesFromPath
===============================================================================
*/
bool ReadUbcProcNodesOnly( idFile* file,
						   idList<bprocDiskNode_t>& outNodes,
						   idStr* outError )
{
	outNodes.Clear();
	if( outError != NULL )
	{
		outError->Clear();
	}
	if( file == NULL )
	{
		SetErrFmt( outError, "null idFile" );
		return false;
	}

	const int64 fileLen64 = file->Length64();
	if( fileLen64 < ( int64 )sizeof( ubcHeader_t ) )
	{
		SetErrFmt( outError, "file too small for UBC1 header (%lld bytes)", ( long long )fileLen64 );
		return false;
	}

	if( file->Seek64( 0, FS_SEEK_SET ) != 0 )
	{
		SetErrFmt( outError, "failed to seek to offset 0" );
		return false;
	}

	ubcHeader_t hdr;
	if( file->Read( &hdr, ( int )sizeof( hdr ) ) != ( int )sizeof( hdr ) )
	{
		SetErrFmt( outError, "failed to read 64 B UBC1 header" );
		return false;
	}
	if( std::memcmp( hdr.magic, UBC_MAGIC, 4 ) != 0 )
	{
		SetErrFmt( outError, "not a UBC1 file" );
		return false;
	}
	if( hdr.numSections > UBC_MAX_SECTIONS )
	{
		SetErrFmt( outError, "numSections %u exceeds UBC_MAX_SECTIONS", ( unsigned int )hdr.numSections );
		return false;
	}

	const uint64_t dirBytes = ( uint64_t )hdr.numSections * ( uint64_t )sizeof( ubcSectionEntry_t );
	if( ( uint64_t )sizeof( ubcHeader_t ) + dirBytes > ( uint64_t )fileLen64 )
	{
		SetErrFmt( outError, "truncated section directory" );
		return false;
	}

	ubcSectionEntry_t dir[ UBC_MAX_SECTIONS ];
	if( dirBytes > 0u )
	{
		if( file->Read( dir, ( int )dirBytes ) != ( int )dirBytes )
		{
			SetErrFmt( outError, "failed to read section directory" );
			return false;
		}
	}

	if( !idBinContainerReader::ValidateHeaderAndDirectory( hdr,
														   ( hdr.numSections > 0u ) ? dir : NULL,
														   ( uint64_t )fileLen64,
														   BPRC_UBC_ASSET_TYPE,
														   BPRC_UBC_FORMAT_VERSION,
														   BPRC_UBC_FORMAT_VERSION,
														   outError ) )
	{
		return false;
	}

	// Reject unknown REQUIRED sections (beyond kBprcKnownFourCCs)
	for( uint16_t i = 0; i < hdr.numSections; ++i )
	{
		if( ( dir[ i ].flags & UBC_SEC_FLAG_REQUIRED ) == 0u )
		{
			continue;
		}
		bool known = false;
		for( int k = 0; k < BPRC_KNOWN_SECTION_COUNT; ++k )
		{
			if( std::memcmp( dir[ i ].fourCC, kBprcKnownFourCCs[ k ], 4 ) == 0 )
			{
				known = true;
				break;
			}
		}
		if( !known )
		{
			SetErrFmt( outError, "unrecognized REQUIRED section '%.4s'", dir[ i ].fourCC );
			return false;
		}
	}

	// Locate 'NODE' section
	int nodeIdx = -1;
	for( uint16_t i = 0; i < hdr.numSections; ++i )
	{
		if( std::memcmp( dir[ i ].fourCC, BPRC_SEC_NODE, 4 ) == 0 )
		{
			nodeIdx = ( int )i;
			break;
		}
	}
	if( nodeIdx < 0 )
	{
		SetErrFmt( outError, "missing NODE section" );
		return false;
	}

	const ubcSectionEntry_t& nodeSec = dir[ nodeIdx ];
	if( ( nodeSec.size % sizeof( bprocDiskNode_t ) ) != 0u ||
		nodeSec.elemCount > BPRC_MAX_AREA_NODES ||
		nodeSec.size != ( uint64_t )nodeSec.elemCount * ( uint64_t )sizeof( bprocDiskNode_t ) )
	{
		SetErrFmt( outError, "invalid NODE section size %llu / elemCount %u",
				   ( unsigned long long )nodeSec.size, ( unsigned int )nodeSec.elemCount );
		return false;
	}

	if( nodeSec.size > 0u )
	{
		if( file->Seek64( ( int64 )nodeSec.offset, FS_SEEK_SET ) != 0 )
		{
			SetErrFmt( outError, "failed to seek to NODE section offset %llu", ( unsigned long long )nodeSec.offset );
			return false;
		}
		outNodes.SetNum( ( int )nodeSec.elemCount );
		byte* dst = reinterpret_cast<byte*>( outNodes.Ptr() );
		uint64_t rem = nodeSec.size;
		while( rem > 0u )
		{
			const int chunk = ( rem > ( uint64_t )0x40000000u ) ? ( int )0x40000000u : ( int )rem;
			const int got = file->Read( dst, chunk );
			if( got != chunk )
			{
				outNodes.Clear();
				SetErrFmt( outError, "short read in NODE section" );
				return false;
			}
			dst += got;
			rem -= ( uint64_t )got;
		}
		if( ( nodeSec.flags & UBC_SEC_FLAG_HAS_CRC32 ) != 0u )
		{
			const uint32_t actualCRC = UbcCRC32( outNodes.Ptr(), ( size_t )nodeSec.size );
			if( actualCRC != nodeSec.crc32 )
			{
				outNodes.Clear();
				SetErrFmt( outError, "NODE CRC32 mismatch (stored=0x%08x computed=0x%08x)",
						   ( unsigned int )nodeSec.crc32, ( unsigned int )actualCRC );
				return false;
			}
		}
	}
	else if( ( nodeSec.flags & UBC_SEC_FLAG_HAS_CRC32 ) != 0u )
	{
		const uint32_t emptyCRC = UbcCRC32( NULL, 0 );
		if( emptyCRC != nodeSec.crc32 )
		{
			SetErrFmt( outError, "empty NODE CRC32 mismatch" );
			return false;
		}
	}

	if( !Proc_ValidateDiskNodes( outNodes.Num() > 0 ? outNodes.Ptr() : NULL,
								 ( uint32_t )outNodes.Num(), -1, outError ) )
	{
		outNodes.Clear();
		return false;
	}

	return true;
}

bool ReadUbcProcNodesFromPath( const char* procRelPath,
							   ID_TIME_T minFileTime,
							   bool checkMinFileTime,
							   idList<bprocDiskNode_t>& outNodes,
							   bool& outWasUbc,
							   bool& outTooOld )
{
	outNodes.Clear();
	outWasUbc = false;
	outTooOld = false;

	if( fileSystem == NULL || procRelPath == NULL || procRelPath[ 0 ] == '\0' )
	{
		return false;
	}

	// 1. Probe primary maps/<map>.proc via ReadFilePrefix (zero full-file LZ4 decode on text .proc, never steals Prefetch_Take)
	const int procLayer = fileSystem->GetFileLayer( procRelPath );
	if( procLayer >= 0 )
	{
		byte magic[ 4 ] = {};
		const bool procIsUbc = ( fileSystem->ReadFilePrefix( procRelPath, magic, 4, procLayer ) == 4 &&
								 std::memcmp( magic, UBC_MAGIC, 4 ) == 0 );
		if( procIsUbc )
		{
			idFileLocal procFile( fileSystem->OpenFileReadFromLayer( procRelPath, procLayer ) );
			if( procFile != NULL )
			{
				outWasUbc = true;
				if( checkMinFileTime && procFile->Timestamp() < minFileTime )
				{
					outTooOld = true;
					return false;
				}
				idStr err;
				if( ReadUbcProcNodesOnly( procFile, outNodes, &err ) )
				{
					return true;
				}
				common->Warning( "ReadUbcProcNodesFromPath(%s): %s", procRelPath, err.c_str() );
				return false;
			}
		}
		else if( checkMinFileTime )
		{
			ID_TIME_T procTime = FILE_NOT_FOUND_TIMESTAMP;
			fileSystem->ReadFile( procRelPath, NULL, &procTime );
			if( procTime != FILE_NOT_FOUND_TIMESTAMP && procTime < minFileTime )
			{
				outTooOld = true;
				return false;
			}
		}
	}

	// 2. Primary .proc is ASCII (or absent in sourceless prod): check fresh generated/<map>.bproc
	idStrStatic< MAX_OSPATH > genPath = procRelPath;
	genPath.Insert( "generated/", 0 );
	genPath.SetFileExtension( "bproc" );

	const int cacheLayer = fileSystem->GetFileLayer( genPath );
	if( cacheLayer < 0 )
	{
		return false;
	}

	resolvedFile_t cacheLoc;
	std::memset( &cacheLoc, 0, sizeof( cacheLoc ) );
	const bool located = fileSystem->LocateFile( genPath, cacheLoc, FSFLAG_SEARCH_DIRS );
	const bool cachedFromPack = located && ( cacheLoc.kind != 0 );

	idFileLocal cacheFile( fileSystem->OpenFileReadFromLayer( genPath, cacheLayer ) );
	if( cacheFile == NULL )
	{
		return false;
	}

	ubcHeader_t hdr;
	std::memset( &hdr, 0, sizeof( hdr ) );
	if( cacheFile->Read( &hdr, ( int )sizeof( hdr ) ) != ( int )sizeof( hdr ) ||
		std::memcmp( hdr.magic, UBC_MAGIC, 4 ) != 0 ||
		std::memcmp( hdr.assetType, BPRC_UBC_ASSET_TYPE, 4 ) != 0 ||
		hdr.formatVersion != BPRC_UBC_FORMAT_VERSION )
	{
		return false;
	}

	// Pass NULL for cachedLooseOSPath so read-only BSP consumers never unlink an open file on Win32
	bcCacheFreshness_t fresh;
	BC_EvaluateCacheFreshness( genPath, procRelPath, &hdr, cachedFromPack, cacheLayer, NULL, fresh );
	if( !fresh.useCached )
	{
		return false;
	}

	if( checkMinFileTime )
	{
		const ID_TIME_T effectiveTime = fresh.hasSource
			? fresh.sourceTimestamp
			: ( ( hdr.sourceTimestamp > 0 ) ? ( ID_TIME_T )hdr.sourceTimestamp : cacheFile->Timestamp() );
		if( effectiveTime < minFileTime )
		{
			outTooOld = true;
			return false;
		}
	}

	idStr err;
	if( ReadUbcProcNodesOnly( cacheFile, outNodes, &err ) )
	{
		outWasUbc = true;
		return true;
	}

	return false;
}
