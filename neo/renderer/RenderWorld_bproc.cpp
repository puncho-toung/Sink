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
#include "Model_local.h"
#include "ProcCooker.h"
#include "../framework/BinaryContainer.h"

#include <climits>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <vector>

struct bprocWorldOwned_t
{
	idBinOwnedSlab  slab;
	srfTriangles_t* triPool = NULL;
	int             triPoolCount = 0;
};

namespace
{

bool ValidateStrtRefBproc( const byte* strt, uint64_t strtSize, uint32_t offset, uint32_t length, bool allowEmpty ) noexcept
{
	if( !allowEmpty && length == 0u )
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

bool AllFiniteBproc( const float* v, int count ) noexcept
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

bool AllZeroBytesBproc( const byte* p, size_t len ) noexcept
{
	for( size_t i = 0; i < len; ++i )
	{
		if( p[ i ] != 0u )
		{
			return false;
		}
	}
	return true;
}

bool IsExplicitOSPathBproc( const char* path ) noexcept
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

// Recomputes all section CRCs, sectionsCRC32, and headerCRC32 in a raw UBC1 buffer (for fuzz tests).
bool RecomputeBprocCRCs( std::vector<byte>& buf )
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

bool FindRawBprocSection( const std::vector<byte>& buf, const char fourCC[ 4 ], ubcSectionEntry_t& outSec, size_t* outEntryOff = NULL )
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

// Recomputes contentHash64 from NODE + PORT inside a mutated raw buffer, then refreshes all CRCs.
bool RecomputeBprocCompileIdAndCRCs( std::vector<byte>& buf )
{
	ubcSectionEntry_t nodeSec, portSec;
	if( !FindRawBprocSection( buf, BPRC_SEC_NODE, nodeSec ) ||
		!FindRawBprocSection( buf, BPRC_SEC_PORT, portSec ) )
	{
		return false;
	}
	if( portSec.size < sizeof( bprocPortalHead_t ) ||
		portSec.offset + portSec.size > buf.size() ||
		nodeSec.offset + nodeSec.size > buf.size() )
	{
		return false;
	}
	bprocPortalHead_t portHead;
	std::memcpy( &portHead, buf.data() + ( size_t )portSec.offset, sizeof( portHead ) );
	const uint32_t numNodes = ( uint32_t )( nodeSec.size / sizeof( bprocDiskNode_t ) );
	const bprocDiskNode_t* nodes = ( numNodes > 0u )
		? reinterpret_cast<const bprocDiskNode_t*>( buf.data() + ( size_t )nodeSec.offset )
		: NULL;
	const bprocDiskPortal_t* portals = ( portHead.numInterAreaPortals > 0u )
		? reinterpret_cast<const bprocDiskPortal_t*>( buf.data() + ( size_t )portSec.offset + sizeof( bprocPortalHead_t ) )
		: NULL;

	ubcHeader_t hdr;
	std::memcpy( &hdr, buf.data(), sizeof( hdr ) );
	hdr.contentHash64 = Proc_ComputeStructureCompileId( portHead.numPortalAreas, portals,
														portHead.numInterAreaPortals, nodes, numNodes );
	std::memcpy( buf.data(), &hdr, sizeof( hdr ) );
	return RecomputeBprocCRCs( buf );
}

// Exact CONTENT_DIGEST_RENDER_WORLD computation matching neo/d3xp/Game_network.cpp:451-467.
uint32 ComputeRenderWorldDigest( idRenderWorldLocal* world )
{
	uint32 renderCRC = 0;
	CRC32_InitChecksum( renderCRC );
	int renderValue = LittleLong( world->NumAreas() );
	CRC32_UpdateChecksum( renderCRC, &renderValue, sizeof( renderValue ) );
	renderValue = LittleLong( world->NumPortals() );
	CRC32_UpdateChecksum( renderCRC, &renderValue, sizeof( renderValue ) );
	for( int area = 0; area < world->NumAreas(); area++ )
	{
		for( int portal = 0; portal < world->NumPortalsInArea( area ); portal++ )
		{
			const exitPortal_t p = world->GetPortal( area, portal );
			int pair[ 2 ] = { LittleLong( p.areas[ 0 ] ), LittleLong( p.areas[ 1 ] ) };
			CRC32_UpdateChecksum( renderCRC, pair, sizeof( pair ) );
		}
	}
	CRC32_FinishChecksum( renderCRC );
	return renderCRC;
}

// RAII wrapper for a temporary idRenderWorldLocal loaded with registerModels == false.
// Deletes localModels WITHOUT calling renderModelManager->RemoveModel() and clears localModels
// + frees bprocOwned BEFORE ~idRenderWorldLocal() runs FreeWorld().
struct scopedTempProcWorld_t
{
	idRenderWorldLocal world;

	void CleanupUnregistered()
	{
		for( int i = 0; i < world.localModels.Num(); i++ )
		{
			delete world.localModels[ i ];
		}
		world.localModels.Clear();
		world.FreeBprocOwned();
	}

	~scopedTempProcWorld_t()
	{
		CleanupUnregistered();
	}
};

// Builds a procCookedWorld_t non-owning view of an already-loaded idRenderWorldLocal.
void BuildWorldViewFromRenderWorld( const idRenderWorldLocal* world, procCookedWorld_t& out )
{
	out.Clear();
	out.ownsModels         = false;
	out.procSourceVersion  = 5u;
	out.mapFileGeometryCRC = 0u;
	out.numPortalAreas     = ( world->numAreaNodes > 0 ) ? ( uint32_t )world->numPortalAreas : 0u;

	// Track the last model index for each areaNum so even an impostor entity named "_area<N>"
	// earlier in localModels is never misclassified as BPRC_MODEL_FLAG_WORLD_AREA.
	std::vector<int> lastModelForArea( ( size_t )Max( world->areaChunks.Num(), 0 ), -1 );
	for( int i = 0; i < world->localModels.Num(); ++i )
	{
		const idRenderModel* m = world->localModels[ i ];
		if( m == NULL )
		{
			continue;
		}
		const int a = R_AreaNumForModelName( m->Name() );
		if( a >= 0 && a < ( int )lastModelForArea.size() && world->areaChunks[ a ].valid )
		{
			lastModelForArea[ ( size_t )a ] = i;
		}
	}

	out.models.reserve( ( size_t )world->localModels.Num() );
	for( int i = 0; i < world->localModels.Num(); ++i )
	{
		procCookedModel_t cm;
		cm.model = world->localModels[ i ];
		const int a = ( cm.model != NULL ) ? R_AreaNumForModelName( cm.model->Name() ) : -1;
		if( a >= 0 && a < ( int )lastModelForArea.size() && lastModelForArea[ ( size_t )a ] == i )
		{
			cm.isWorldArea = true;
			cm.areaNum     = a;
			cm.chunkOrigin = world->areaChunks[ a ].origin;
			cm.absBounds   = world->areaChunks[ a ].absBounds;
		}
		else
		{
			cm.isWorldArea = false;
			cm.areaNum     = -1;
			cm.chunkOrigin = vec3_origin;
			cm.absBounds.Clear();
		}
		out.models.push_back( cm );
	}

	if( out.numPortalAreas > 0u )
	{
		out.portals.reserve( ( size_t )world->numInterAreaPortals );
		for( int i = 0; i < world->numInterAreaPortals; ++i )
		{
			const doublePortal_t& dp = world->doublePortals[ i ];
			if( dp.portals[ 0 ] == NULL || dp.portals[ 1 ] == NULL || dp.portals[ 0 ]->w == NULL )
			{
				continue;
			}
			procPortalInput_t pi;
			// Mirrors RenderWorld_load.cpp:678-697 & GetMapCompileId():
			// portals[0] lives in a1 (leads into a2), portals[1] lives in a2 (leads into a1).
			pi.area0 = dp.portals[ 1 ]->intoArea;
			pi.area1 = dp.portals[ 0 ]->intoArea;
			const idWinding* w = dp.portals[ 0 ]->w;
			const int numPts = w->GetNumPoints();
			pi.points.reserve( ( size_t )numPts );
			for( int j = 0; j < numPts; ++j )
			{
				pi.points.push_back( ( *w )[ j ].ToVec3() );
			}
			out.portals.push_back( std::move( pi ) );
		}

		out.nodes.reserve( ( size_t )world->numAreaNodes );
		for( int i = 0; i < world->numAreaNodes; ++i )
		{
			bprocDiskNode_t dn;
			dn.plane[ 0 ]    = world->areaNodes[ i ].plane[ 0 ];
			dn.plane[ 1 ]    = world->areaNodes[ i ].plane[ 1 ];
			dn.plane[ 2 ]    = world->areaNodes[ i ].plane[ 2 ];
			dn.plane[ 3 ]    = world->areaNodes[ i ].plane[ 3 ];
			dn.children[ 0 ] = world->areaNodes[ i ].children[ 0 ];
			dn.children[ 1 ] = world->areaNodes[ i ].children[ 1 ];
			out.nodes.push_back( dn );
		}
	}

	out.emissivePanels.reserve( ( size_t )world->emissivePanels.Num() );
	for( int i = 0; i < world->emissivePanels.Num(); ++i )
	{
		const emissivePanel_t& ep = world->emissivePanels[ i ];
		procEmissivePanelInput_t dst;
		dst.name        = ep.name;
		dst.geometryCRC = ep.geometryCRC;
		dst.surfaces.reserve( ( size_t )ep.surfaces.Num() );
		for( int s = 0; s < ep.surfaces.Num(); ++s )
		{
			dst.surfaces.push_back( ep.surfaces[ s ] );
		}
		out.emissivePanels.push_back( std::move( dst ) );
	}

	out.decalProjs.reserve( ( size_t )world->decalProjs.Num() );
	for( int i = 0; i < world->decalProjs.Num(); ++i )
	{
		const decalProj_t& dp = world->decalProjs[ i ];
		procDecalProjInput_t dst;
		dst.name            = dp.name;
		dst.materialName    = dp.materialName;
		dst.sPlane          = dp.sPlane;
		dst.tPlane          = dp.tPlane;
		dst.farFadePlane    = dp.farFadePlane;
		dst.projNormal      = dp.projNormal;
		dst.invFadeDepth    = dp.invFadeDepth;
		dst.heightSharpness = dp.heightSharpness;
		dst.opacity         = dp.opacity;
		dst.decalMode       = dp.decalMode;
		dst.surfaces.reserve( ( size_t )dp.surfaces.Num() );
		for( int s = 0; s < dp.surfaces.Num(); ++s )
		{
			dst.surfaces.push_back( dp.surfaces[ s ] );
		}
		dst.fallbackSurfaces.reserve( ( size_t )dp.fallbackSurfaces.Num() );
		for( int s = 0; s < dp.fallbackSurfaces.Num(); ++s )
		{
			dst.fallbackSurfaces.push_back( dp.fallbackSurfaces[ s ] );
		}
		out.decalProjs.push_back( std::move( dst ) );
	}
}

bool TryLoadFuzzBuffer( const std::vector<byte>& buf, bool* outRecipeMismatch = NULL )
{
	scopedTempProcWorld_t tmp;
	idFile_Memory mem( "bproc_fuzz", reinterpret_cast<const char*>( buf.data() ), ( int )buf.size() );
	mem.MakeReadOnly();
	bool recipeMismatch = false;
	bool wasZeroCopy = false;
	const bool ok = tmp.world.LoadUbcProcFromFile( &mem, "bproc_fuzz", "maps/_fuzz", 0,
												   false, false, false, recipeMismatch, wasZeroCopy );
	if( outRecipeMismatch != NULL )
	{
		*outRecipeMismatch = recipeMismatch;
	}
	return ok;
}

// Builds a tiny synthetic valid BPRC v2 container (used to test fuzz cases like SHRL, EMIS, DECL,
// AUXV, MOCG, cyclic NODE, depth>512 NODE independently of whether the current live map has them).
bool BuildSyntheticBprocBuffer( std::vector<byte>& outBuf,
								bool includeEmis,
								bool includeDecl,
								bool includeExtraRequiredShrl,
								int nodeChainLen )
{
	outBuf.clear();

	bprocHead_t head;
	std::memset( &head, 0, sizeof( head ) );
	head.procSourceVersion   = 5u;
	head.sizeofTriIndex      = ( uint32_t )sizeof( triIndex_t );
	head.areaChunkSnap       = PROC_AREA_CHUNK_SNAP;
	head.numModels           = 2u;
	head.numSurfaces         = 2u;
	head.numPortalAreas      = 2u;
	head.numInterAreaPortals = 1u;
	head.numAreaNodes        = ( uint32_t )Max( nodeChainLen, 1 );
	head.numEmissivePanels   = includeEmis ? 1u : 0u;
	head.numDecalProjs       = includeDecl ? 1u : 0u;
	head.numMaterials        = 1u;

	std::vector<bprocDiskNode_t> nodes( head.numAreaNodes );
	for( uint32_t i = 0; i < head.numAreaNodes; ++i )
	{
		nodes[ i ].plane[ 0 ] = 1.0f;
		nodes[ i ].plane[ 1 ] = 0.0f;
		nodes[ i ].plane[ 2 ] = 0.0f;
		nodes[ i ].plane[ 3 ] = -( float )i;
		if( i + 1u < head.numAreaNodes )
		{
			nodes[ i ].children[ 0 ] = ( int32_t )( i + 1u );
			nodes[ i ].children[ 1 ] = -1;
		}
		else
		{
			nodes[ i ].children[ 0 ] = -1;
			nodes[ i ].children[ 1 ] = -2;
		}
	}

	bprocPortalHead_t portHead = { 2u, 1u, 3u, 0u };
	bprocDiskPortal_t portal   = { 0, 1, 0u, 3u };
	const float portPts[ 9 ]   = { 0.0f, 0.0f, 0.0f, 16.0f, 0.0f, 0.0f, 0.0f, 16.0f, 0.0f };

	// STRT: "_area0\0_area1\0_default\0panel0\0decal0\0"
	const char kStrt[] = "_area0\0_area1\0_default\0panel0\0decal0";
	const uint32_t kArea0Off = 0u,  kArea0Len = 6u;
	const uint32_t kArea1Off = 7u,  kArea1Len = 6u;
	const uint32_t kMatOff   = 14u, kMatLen   = 8u;
	const uint32_t kPanelOff = 23u, kPanelLen = 6u;
	const uint32_t kDecalOff = 30u, kDecalLen = 6u;

	const char* matNamePtr = "_default";
	head.cookRecipeHash64 = Proc_ComputeCookRecipeHash64( &matNamePtr, 1u, r_useSilRemap.GetBool(), r_areaTangents.GetBool() );

	bprocStringRef_t matRef = { kMatOff, kMatLen };

	bprocDiskModel_t models[ 2 ];
	std::memset( models, 0, sizeof( models ) );
	for( int mi = 0; mi < 2; ++mi )
	{
		models[ mi ].nameOffset       = ( mi == 0 ) ? kArea0Off : kArea1Off;
		models[ mi ].nameLength       = ( mi == 0 ) ? kArea0Len : kArea1Len;
		models[ mi ].firstSurf        = ( uint32_t )mi;
		models[ mi ].numSurfs         = 1u;
		models[ mi ].areaNum          = mi;
		models[ mi ].flags            = BPRC_MODEL_FLAG_WORLD_AREA | BPRC_MODEL_FLAG_IS_STATIC_WORLD | BPRC_MODEL_FLAG_HAS_DRAW;
		models[ mi ].absBounds[ 3 ]   = 16.0f;
		models[ mi ].absBounds[ 4 ]   = 16.0f;
		models[ mi ].absBounds[ 5 ]   = 16.0f;
		models[ mi ].localBounds[ 3 ] = 16.0f;
		models[ mi ].localBounds[ 4 ] = 16.0f;
		models[ mi ].localBounds[ 5 ] = 16.0f;
	}

	constexpr uint32_t kTriIdxAlignElems = ( sizeof( triIndex_t ) < 16u ) ? ( uint32_t )( 16u / sizeof( triIndex_t ) ) : 1u;
	constexpr uint32_t kMocIdxAlignElems = 4u;
	const uint32_t paddedIdxPerSurf    = ( 3u + kTriIdxAlignElems - 1u ) & ~( kTriIdxAlignElems - 1u );
	const uint32_t paddedMocIdxPerSurf = ( 3u + kMocIdxAlignElems - 1u ) & ~( kMocIdxAlignElems - 1u );

	bprocDiskSurface_t surfs[ 2 ];
	std::memset( surfs, 0, sizeof( surfs ) );
	for( int si = 0; si < 2; ++si )
	{
		surfs[ si ].surfId           = 0;
		surfs[ si ].materialIdx      = 0;
		surfs[ si ].firstVert        = ( uint32_t )( si * 3 );
		surfs[ si ].numVerts         = 3u;
		surfs[ si ].firstIndex       = ( uint32_t )si * paddedIdxPerSurf;
		surfs[ si ].numIndexes       = 3u;
		surfs[ si ].firstSilIndex    = ( uint32_t )si * paddedIdxPerSurf;
		surfs[ si ].numSilIndexes    = 3u;
		surfs[ si ].firstMirrored    = ( uint32_t )si;
		surfs[ si ].numMirrored      = 1u;
		surfs[ si ].firstDupVertPair = ( uint32_t )si;
		surfs[ si ].numDupVertPairs  = 1u;
		surfs[ si ].firstDomTri      = ( uint32_t )( si * 3 );
		surfs[ si ].numDomTris       = 3u;
		surfs[ si ].firstMocVert     = ( uint32_t )( si * 3 );
		surfs[ si ].numMocVerts      = 3u;
		surfs[ si ].firstMocIndex    = ( uint32_t )si * paddedMocIdxPerSurf;
		surfs[ si ].numMocIndexes    = 3u;
		surfs[ si ].bounds[ 3 ]      = 16.0f;
		surfs[ si ].bounds[ 4 ]      = 16.0f;
		surfs[ si ].bounds[ 5 ]      = 0.0f;
		surfs[ si ].flags            = BPRC_SURF_FLAG_HAS_GEOMETRY | BPRC_SURF_FLAG_TANGENTS_CALCULATED;
	}

	idDrawVert verts[ 6 ];
	for( int i = 0; i < 6; ++i )
	{
		verts[ i ].Clear();
	}
	for( int si = 0; si < 2; ++si )
	{
		verts[ si * 3 + 0 ].xyz.Set( 0.0f, 0.0f, 0.0f );
		verts[ si * 3 + 1 ].xyz.Set( 16.0f, 0.0f, 0.0f );
		verts[ si * 3 + 2 ].xyz.Set( 0.0f, 16.0f, 0.0f );
	}

	std::vector<triIndex_t> idxs( ( size_t )( 2u * paddedIdxPerSurf ), 0u );
	std::vector<triIndex_t> silIdxs( ( size_t )( 2u * paddedIdxPerSurf ), 0u );
	for( uint32_t si = 0; si < 2u; ++si )
	{
		const uint32_t base = si * paddedIdxPerSurf;
		idxs[ base + 0 ] = 0; idxs[ base + 1 ] = 1; idxs[ base + 2 ] = 2;
		silIdxs[ base + 0 ] = 0; silIdxs[ base + 1 ] = 1; silIdxs[ base + 2 ] = 2;
	}
	const uint64_t idxBytes = ( uint64_t )idxs.size() * sizeof( triIndex_t );
	const uint32_t silOff = ( uint32_t )UbcAlignUp( sizeof( bprocIndxHead_t ) + idxBytes, 16ULL );
	bprocIndxHead_t indxHead = { ( uint32_t )idxs.size(), ( uint32_t )silIdxs.size(), silOff, 0u };
	const byte zeroPad[ 16 ] = {};

	bprocAuxvHead_t auxvHead = { 6u, 2u, 2u, 0u };
	dominantTri_t domTris[ 6 ];
	std::memset( domTris, 0, sizeof( domTris ) );
	for( int si = 0; si < 2; ++si )
	{
		domTris[ si * 3 + 0 ].v2 = 1; domTris[ si * 3 + 0 ].v3 = 2;
		domTris[ si * 3 + 1 ].v2 = 2; domTris[ si * 3 + 1 ].v3 = 0;
		domTris[ si * 3 + 2 ].v2 = 0; domTris[ si * 3 + 2 ].v3 = 1;
	}
	const int32_t mirVerts[ 2 ] = { 0, 0 };
	const int32_t dupVerts[ 4 ] = { 0, 1, 0, 1 };

	std::vector<uint32_t> mocIdxs( ( size_t )( 2u * paddedMocIdxPerSurf ), 0u );
	for( uint32_t si = 0; si < 2u; ++si )
	{
		const uint32_t base = si * paddedMocIdxPerSurf;
		mocIdxs[ base + 0 ] = 0u; mocIdxs[ base + 1 ] = 1u; mocIdxs[ base + 2 ] = 2u;
	}
	bprocMocHead_t mocHead = { 6u, ( uint32_t )mocIdxs.size(), ( uint32_t )( sizeof( bprocMocHead_t ) + 6u * sizeof( idVec4 ) ), 0u };
	const idVec4 mocVerts[ 6 ] =
	{
		idVec4( 0.0f, 0.0f, 0.0f, 1.0f ), idVec4( 16.0f, 0.0f, 0.0f, 1.0f ), idVec4( 0.0f, 16.0f, 0.0f, 1.0f ),
		idVec4( 0.0f, 0.0f, 0.0f, 1.0f ), idVec4( 16.0f, 0.0f, 0.0f, 1.0f ), idVec4( 0.0f, 16.0f, 0.0f, 1.0f )
	};

	const uint64_t compileId = Proc_ComputeStructureCompileId( 2u, &portal, 1u, nodes.data(), head.numAreaNodes );
	uint32_t assetFlags = BPRC_ASSET_FLAG_HAS_MOC;
	if( r_areaTangents.GetBool() ) { assetFlags |= BPRC_ASSET_FLAG_AREA_TANGENTS; }
	if( r_useSilRemap.GetBool() )  { assetFlags |= BPRC_ASSET_FLAG_SIL_REMAP; }
	if( includeEmis )              { assetFlags |= BPRC_ASSET_FLAG_HAS_EMIS; }
	if( includeDecl )              { assetFlags |= BPRC_ASSET_FLAG_HAS_DECAL; }

	const uint16_t numSections = ( uint16_t )( 11u + ( includeEmis ? 1u : 0u ) + ( includeDecl ? 1u : 0u ) + ( includeExtraRequiredShrl ? 1u : 0u ) );
	const uint16_t kMeta   = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
	const uint16_t kMeta64 = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED | UBC_SEC_FLAG_ALIGN_64;
	const uint16_t kBulk64 = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED | UBC_SEC_FLAG_BULK_MEDIA | UBC_SEC_FLAG_ALIGN_64;

	idFile_Memory mem( "synth.bproc" );
	idBinContainerWriter w;
	if( !w.BeginMemory( &mem, BPRC_UBC_ASSET_TYPE, BPRC_UBC_FORMAT_VERSION, numSections,
						UBC_FLAG_SECTION_CRCS | UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH ) )
	{
		return false;
	}
	w.SetMetadata( 0u, compileId, 0, 0, assetFlags );

	bool ok = true;
	ok = ok && w.WriteSection( BPRC_SEC_HEAD, &head, sizeof( head ), 1, kMeta, 0 );
	ok = ok && w.WriteSection( BPRC_SEC_NODE, nodes.data(), ( uint64_t )nodes.size() * sizeof( bprocDiskNode_t ), 1, kMeta64, head.numAreaNodes );
	ok = ok && w.BeginSection( BPRC_SEC_PORT, 1, kMeta64, 0 ) &&
			   w.WriteSectionBytes( &portHead, sizeof( portHead ) ) &&
			   w.WriteSectionBytes( &portal, sizeof( portal ) ) &&
			   w.WriteSectionBytes( portPts, sizeof( portPts ) ) &&
			   w.EndSection();
	ok = ok && w.WriteSection( BPRC_SEC_STRT, kStrt, sizeof( kStrt ), 1, kMeta, 0 );
	ok = ok && w.WriteSection( BPRC_SEC_MATS, &matRef, sizeof( matRef ), 1, kMeta, 1 );
	ok = ok && w.WriteSection( BPRC_SEC_MODL, models, sizeof( models ), 1, kMeta, 2 );
	ok = ok && w.WriteSection( BPRC_SEC_SURF, surfs, sizeof( surfs ), 1, kMeta, 2 );
	ok = ok && w.WriteSection( BPRC_SEC_VERT, verts, sizeof( verts ), 1, kBulk64, 6 );
	ok = ok && w.BeginSection( BPRC_SEC_INDX, 1, kBulk64, 0 ) &&
			   w.WriteSectionBytes( &indxHead, sizeof( indxHead ) ) &&
			   w.WriteSectionBytes( idxs.data(), idxBytes ) &&
			   w.WriteSectionBytes( zeroPad, ( uint64_t )silOff - ( sizeof( bprocIndxHead_t ) + idxBytes ) ) &&
			   w.WriteSectionBytes( silIdxs.data(), ( uint64_t )silIdxs.size() * sizeof( triIndex_t ) ) &&
			   w.EndSection();
	ok = ok && w.BeginSection( BPRC_SEC_AUXV, 1, kBulk64, 0 ) &&
			   w.WriteSectionBytes( &auxvHead, sizeof( auxvHead ) ) &&
			   w.WriteSectionBytes( domTris, sizeof( domTris ) ) &&
			   w.WriteSectionBytes( mirVerts, sizeof( mirVerts ) ) &&
			   w.WriteSectionBytes( dupVerts, sizeof( dupVerts ) ) &&
			   w.EndSection();
	ok = ok && w.BeginSection( BPRC_SEC_MOCG, 1, kBulk64, 0 ) &&
			   w.WriteSectionBytes( &mocHead, sizeof( mocHead ) ) &&
			   w.WriteSectionBytes( mocVerts, sizeof( mocVerts ) ) &&
			   w.WriteSectionBytes( mocIdxs.data(), ( uint64_t )mocIdxs.size() * sizeof( uint32_t ) ) &&
			   w.EndSection();

	if( includeEmis )
	{
		bprocEmisHead_t eh = { 1u, 1u, { 0u, 0u } };
		bprocDiskEmissivePanel_t ep = { kPanelOff, kPanelLen, 12345u, 0u, 1u, 0u };
		bprocAreaSurfPair_t pair = { 0, 0 };
		ok = ok && w.BeginSection( BPRC_SEC_EMIS, 1, kMeta, 0 ) &&
				   w.WriteSectionBytes( &eh, sizeof( eh ) ) &&
				   w.WriteSectionBytes( &ep, sizeof( ep ) ) &&
				   w.WriteSectionBytes( &pair, sizeof( pair ) ) &&
				   w.EndSection();
	}
	if( includeDecl )
	{
		bprocDeclHead_t dh = { 1u, 1u, 1u, 0u };
		bprocDiskDecalProj_t dp;
		std::memset( &dp, 0, sizeof( dp ) );
		dp.nameOffset      = kDecalOff;
		dp.nameLength      = kDecalLen;
		dp.matNameOffset   = kMatOff;
		dp.matNameLength   = kMatLen;
		dp.projNormal[ 2 ] = 1.0f;
		dp.heightSharpness = 0.1f;
		dp.opacity         = 1.0f;
		dp.firstSurf       = 0u;
		dp.numSurfs        = 1u;
		dp.firstFallback   = 0u;
		dp.numFallback     = 1u;
		bprocAreaSurfPair_t pair = { 0, 0 };
		ok = ok && w.BeginSection( BPRC_SEC_DECL, 1, kMeta, 0 ) &&
				   w.WriteSectionBytes( &dh, sizeof( dh ) ) &&
				   w.WriteSectionBytes( &dp, sizeof( dp ) ) &&
				   w.WriteSectionBytes( &pair, sizeof( pair ) ) &&
				   w.WriteSectionBytes( &pair, sizeof( pair ) ) &&
				   w.EndSection();
	}
	if( includeExtraRequiredShrl )
	{
		const uint32_t dummyShrl = 0u;
		ok = ok && w.WriteSection( BPRC_SEC_SHRL, &dummyShrl, sizeof( dummyShrl ), 1, kMeta, 0 );
	}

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
	idRenderWorldLocal::FreeBprocOwned
===============================================================================
*/
void idRenderWorldLocal::FreeBprocOwned()
{
	if( bprocOwned == NULL )
	{
		return;
	}

	if( bprocOwned->triPool != NULL )
	{
		const uintptr_t slabBegin = reinterpret_cast<uintptr_t>( bprocOwned->slab.Data() );
		const uintptr_t slabEnd   = slabBegin + bprocOwned->slab.Size();
		for( int i = 0; i < bprocOwned->triPoolCount; ++i )
		{
			srfTriangles_t& tri = bprocOwned->triPool[ i ];
			R_FreeStaticTriSurfVertexCaches( &tri );
			// Defensively free any lazily-allocated MOC arrays outside the owned slab
			if( tri.mocVerts != NULL )
			{
				const uintptr_t p = reinterpret_cast<uintptr_t>( tri.mocVerts );
				if( p < slabBegin || p >= slabEnd )
				{
					Mem_Free( tri.mocVerts );
				}
				tri.mocVerts = NULL;
			}
			if( tri.mocIndexes != NULL )
			{
				const uintptr_t p = reinterpret_cast<uintptr_t>( tri.mocIndexes );
				if( p < slabBegin || p >= slabEnd )
				{
					Mem_Free( tri.mocIndexes );
				}
				tri.mocIndexes = NULL;
			}
		}
		Mem_Free( bprocOwned->triPool );
		bprocOwned->triPool = NULL;
		bprocOwned->triPoolCount = 0;
	}

	delete bprocOwned;
	bprocOwned = NULL;
}

/*
===============================================================================
	idRenderWorldLocal::LoadUbcProcFromFile
	Single-slab zero-copy UBC1 'BPRC' v2 loader with full structural validation.
	Never calls idLib::Error; returns false cleanly with zero leaks on failure.
===============================================================================
*/
bool idRenderWorldLocal::LoadUbcProcFromFile( idFile* file,
											  const char* debugPath,
											  const char* inMapName,
											  ID_TIME_T inMapTimeStamp,
											  bool isCache,
											  bool hasSource,
											  bool registerModels,
											  bool& outRecipeMismatch,
											  bool& outWasZeroCopy )
{
	outRecipeMismatch = false;
	outWasZeroCopy    = false;

	const char* label = ( debugPath != NULL ) ? debugPath : "<memory>";
	if( file == NULL )
	{
		return false;
	}

	idBinContainerReader reader;
	if( !reader.OpenFromFile( file, BPRC_UBC_ASSET_TYPE,
							  BPRC_UBC_FORMAT_VERSION, BPRC_UBC_FORMAT_VERSION ) )
	{
		common->Warning( "LoadUbcProcFromFile(%s): %s", label, reader.GetLastError() );
		return false;
	}
	outWasZeroCopy = reader.GetSlab().WasAdoptedZeroCopy();

	int numKnown = 0;
	const char* const* knownFourCCs = Proc_GetKnownSectionFourCCs( numKnown );
	if( !reader.ValidateRequiredSections( knownFourCCs, numKnown ) )
	{
		common->Warning( "LoadUbcProcFromFile(%s): %s", label, reader.GetLastError() );
		return false;
	}

	const ubcHeader_t& hdr = reader.GetHeader();
	if( ( hdr.assetFlags & ~BPRC_KNOWN_ASSET_FLAGS ) != 0u )
	{
		common->Warning( "LoadUbcProcFromFile(%s): unknown assetFlags 0x%08x", label, ( unsigned int )hdr.assetFlags );
		return false;
	}

	// 1. Validate HEAD
	idBinSpanReader headSpan;
	bprocHead_t head;
	if( !reader.GetSectionSpan( BPRC_SEC_HEAD, headSpan ) ||
		headSpan.Size() != sizeof( bprocHead_t ) ||
		!headSpan.ReadPOD( head ) )
	{
		common->Warning( "LoadUbcProcFromFile(%s): missing or invalid HEAD section", label );
		return false;
	}
	if( ( head.procSourceVersion != 3u && head.procSourceVersion != 4u && head.procSourceVersion != 5u ) ||
		head.sizeofTriIndex != ( uint32_t )sizeof( triIndex_t ) ||
		!std::isfinite( head.areaChunkSnap ) || head.areaChunkSnap <= 0.0 ||
		head.headFlags != 0u || head.reserved != 0u )
	{
		common->Warning( "LoadUbcProcFromFile(%s): invalid HEAD metadata", label );
		return false;
	}
	if( head.numModels > ( 1u << 20 ) ||
		head.numSurfaces > ( 1u << 22 ) ||
		head.numPortalAreas > ( uint32_t )PROC_MAX_AREA_CHUNKS ||
		head.numInterAreaPortals > ( 1u << 20 ) ||
		head.numAreaNodes > BPRC_MAX_AREA_NODES ||
		head.numEmissivePanels > ( 1u << 20 ) ||
		head.numDecalProjs > 65536u ||
		head.numMaterials > ( 1u << 20 ) )
	{
		common->Warning( "LoadUbcProcFromFile(%s): HEAD counts exceed safety caps", label );
		return false;
	}
	if( head.numPortalAreas == 0u )
	{
		if( head.numInterAreaPortals != 0u || head.numAreaNodes != 0u )
		{
			common->Warning( "LoadUbcProcFromFile(%s): numPortalAreas == 0 with portals/nodes", label );
			return false;
		}
	}
	else if( head.numAreaNodes == 0u )
	{
		common->Warning( "LoadUbcProcFromFile(%s): numPortalAreas > 0 with 0 areaNodes", label );
		return false;
	}

	// 2. Validate NODE
	const int nodeSecIdx = reader.FindSection( BPRC_SEC_NODE );
	if( nodeSecIdx < 0 )
	{
		common->Warning( "LoadUbcProcFromFile(%s): missing NODE section", label );
		return false;
	}
	uint64_t nodeSize = 0;
	const byte* nodePtr = reader.GetSectionPtr( nodeSecIdx, &nodeSize );
	if( reader.GetSection( nodeSecIdx ).elemCount != head.numAreaNodes ||
		nodeSize != ( uint64_t )head.numAreaNodes * sizeof( bprocDiskNode_t ) )
	{
		common->Warning( "LoadUbcProcFromFile(%s): NODE section size/elemCount mismatch", label );
		return false;
	}
	const bprocDiskNode_t* diskNodes = ( head.numAreaNodes > 0u )
		? reinterpret_cast<const bprocDiskNode_t*>( nodePtr )
		: NULL;
	{
		idStr nodeErr;
		if( !Proc_ValidateDiskNodes( diskNodes, head.numAreaNodes, ( int )head.numPortalAreas, &nodeErr ) )
		{
			common->Warning( "LoadUbcProcFromFile(%s): %s", label, nodeErr.c_str() );
			return false;
		}
	}

	// 3. Validate PORT
	const int portSecIdx = reader.FindSection( BPRC_SEC_PORT );
	if( portSecIdx < 0 )
	{
		common->Warning( "LoadUbcProcFromFile(%s): missing PORT section", label );
		return false;
	}
	uint64_t portSize = 0;
	const byte* portPtr = reader.GetSectionPtr( portSecIdx, &portSize );
	if( portSize < sizeof( bprocPortalHead_t ) )
	{
		common->Warning( "LoadUbcProcFromFile(%s): truncated PORT header", label );
		return false;
	}
	bprocPortalHead_t portHead;
	std::memcpy( &portHead, portPtr, sizeof( portHead ) );
	if( portHead.reserved != 0u ||
		portHead.numPortalAreas != head.numPortalAreas ||
		portHead.numInterAreaPortals != head.numInterAreaPortals ||
		portHead.totalPoints > ( 1u << 24 ) )
	{
		common->Warning( "LoadUbcProcFromFile(%s): invalid PORT header", label );
		return false;
	}
	const uint64_t portTableOff = sizeof( bprocPortalHead_t );
	const uint64_t portPtsOff   = portTableOff + ( uint64_t )portHead.numInterAreaPortals * sizeof( bprocDiskPortal_t );
	const uint64_t expectPortSz = portPtsOff + ( uint64_t )portHead.totalPoints * 3ULL * sizeof( float );
	if( portSize != expectPortSz )
	{
		common->Warning( "LoadUbcProcFromFile(%s): PORT size mismatch", label );
		return false;
	}
	const bprocDiskPortal_t* diskPortals = ( portHead.numInterAreaPortals > 0u )
		? reinterpret_cast<const bprocDiskPortal_t*>( portPtr + portTableOff )
		: NULL;
	const float* diskPortalPts = ( portHead.totalPoints > 0u )
		? reinterpret_cast<const float*>( portPtr + portPtsOff )
		: NULL;

	{
		uint32_t runPts = 0u;
		for( uint32_t i = 0; i < portHead.numInterAreaPortals; ++i )
		{
			const bprocDiskPortal_t& p = diskPortals[ i ];
			if( p.numPoints < 3u || p.numPoints > 65536u ||
				p.firstPoint != runPts || p.numPoints > portHead.totalPoints - runPts )
			{
				common->Warning( "LoadUbcProcFromFile(%s): PORT[%u] invalid or non-contiguous point slice", label, ( unsigned int )i );
				return false;
			}
			if( p.area0 < 0 || ( uint32_t )p.area0 >= head.numPortalAreas ||
				p.area1 < 0 || ( uint32_t )p.area1 >= head.numPortalAreas )
			{
				common->Warning( "LoadUbcProcFromFile(%s): PORT[%u] invalid area pair (%d,%d)",
								 label, ( unsigned int )i, ( int )p.area0, ( int )p.area1 );
				return false;
			}
			runPts += p.numPoints;
		}
		if( runPts != portHead.totalPoints )
		{
			common->Warning( "LoadUbcProcFromFile(%s): PORT totalPoints trailing mismatch", label );
			return false;
		}
		if( portHead.totalPoints > 0u && !AllFiniteBproc( diskPortalPts, ( int )( portHead.totalPoints * 3u ) ) )
		{
			common->Warning( "LoadUbcProcFromFile(%s): PORT contains non-finite vertex", label );
			return false;
		}
	}

	// Verify structure compile ID against container contentHash64
	const uint64_t expectedCompileId = Proc_ComputeStructureCompileId( head.numPortalAreas, diskPortals,
																	   head.numInterAreaPortals, diskNodes, head.numAreaNodes );
	if( ( hdr.containerFlags & UBC_FLAG_HAS_CONTENT_HASH ) == 0u || hdr.contentHash64 != expectedCompileId )
	{
		common->Warning( "LoadUbcProcFromFile(%s): contentHash64 mismatch (stored=0x%016llx expected=0x%016llx)",
						 label, ( unsigned long long )hdr.contentHash64, ( unsigned long long )expectedCompileId );
		return false;
	}

	// 4. Validate STRT & MATS + Cook Recipe Hash
	const int strtSecIdx = reader.FindSection( BPRC_SEC_STRT );
	const int matsSecIdx = reader.FindSection( BPRC_SEC_MATS );
	if( strtSecIdx < 0 || matsSecIdx < 0 )
	{
		common->Warning( "LoadUbcProcFromFile(%s): missing STRT or MATS section", label );
		return false;
	}
	uint64_t strtSize = 0;
	const byte* strtPtr = reader.GetSectionPtr( strtSecIdx, &strtSize );
	uint64_t matsSize = 0;
	const byte* matsPtr = reader.GetSectionPtr( matsSecIdx, &matsSize );
	if( reader.GetSection( matsSecIdx ).elemCount != head.numMaterials ||
		matsSize != ( uint64_t )head.numMaterials * sizeof( bprocStringRef_t ) )
	{
		common->Warning( "LoadUbcProcFromFile(%s): MATS section size/elemCount mismatch", label );
		return false;
	}
	const bprocStringRef_t* diskMats = ( head.numMaterials > 0u )
		? reinterpret_cast<const bprocStringRef_t*>( matsPtr )
		: NULL;

	std::vector<const char*> matNames( head.numMaterials, NULL );
	for( uint32_t i = 0; i < head.numMaterials; ++i )
	{
		if( !ValidateStrtRefBproc( strtPtr, strtSize, diskMats[ i ].nameOffset, diskMats[ i ].nameLength, false ) )
		{
			common->Warning( "LoadUbcProcFromFile(%s): MATS[%u] invalid STRT ref", label, ( unsigned int )i );
			return false;
		}
		matNames[ i ] = reinterpret_cast<const char*>( strtPtr + diskMats[ i ].nameOffset );
	}

	const uint64_t liveRecipeHash = Proc_ComputeCookRecipeHash64( matNames.empty() ? NULL : matNames.data(),
																  head.numMaterials,
																  r_useSilRemap.GetBool(),
																  r_areaTangents.GetBool() );
	if( head.cookRecipeHash64 != liveRecipeHash )
	{
		if( isCache && hasSource )
		{
			outRecipeMismatch = true;
			return false;
		}
		common->Warning( "LoadUbcProcFromFile(%s): cookRecipeHash64 mismatch (stored=0x%016llx live=0x%016llx); continuing with live material flags",
						 label, ( unsigned long long )head.cookRecipeHash64, ( unsigned long long )liveRecipeHash );
	}

	// 5. Locate & validate MODL, SURF, VERT, INDX, AUXV, MOCG, EMIS, DECL
	const int modlSecIdx = reader.FindSection( BPRC_SEC_MODL );
	const int surfSecIdx = reader.FindSection( BPRC_SEC_SURF );
	const int vertSecIdx = reader.FindSection( BPRC_SEC_VERT );
	const int indxSecIdx = reader.FindSection( BPRC_SEC_INDX );
	if( modlSecIdx < 0 || surfSecIdx < 0 || vertSecIdx < 0 || indxSecIdx < 0 )
	{
		common->Warning( "LoadUbcProcFromFile(%s): missing required MODL/SURF/VERT/INDX section", label );
		return false;
	}

	uint64_t modlSize = 0, surfSize = 0, vertSize = 0, indxSize = 0;
	const byte* modlPtr = reader.GetSectionPtr( modlSecIdx, &modlSize );
	const byte* surfPtr = reader.GetSectionPtr( surfSecIdx, &surfSize );
	const byte* vertPtr = reader.GetSectionPtr( vertSecIdx, &vertSize );
	const byte* indxPtr = reader.GetSectionPtr( indxSecIdx, &indxSize );

	if( reader.GetSection( modlSecIdx ).elemCount != head.numModels ||
		modlSize != ( uint64_t )head.numModels * sizeof( bprocDiskModel_t ) ||
		reader.GetSection( surfSecIdx ).elemCount != head.numSurfaces ||
		surfSize != ( uint64_t )head.numSurfaces * sizeof( bprocDiskSurface_t ) )
	{
		common->Warning( "LoadUbcProcFromFile(%s): MODL/SURF size/elemCount mismatch", label );
		return false;
	}

	const uint32_t totalVerts = reader.GetSection( vertSecIdx ).elemCount;
	if( vertSize != ( uint64_t )totalVerts * sizeof( idDrawVert ) )
	{
		common->Warning( "LoadUbcProcFromFile(%s): VERT size/elemCount mismatch", label );
		return false;
	}

	if( indxSize < sizeof( bprocIndxHead_t ) )
	{
		common->Warning( "LoadUbcProcFromFile(%s): truncated INDX header", label );
		return false;
	}
	bprocIndxHead_t indxHead;
	std::memcpy( &indxHead, indxPtr, sizeof( indxHead ) );
	const uint64_t idxRawEnd = ( uint64_t )sizeof( bprocIndxHead_t ) + ( uint64_t )indxHead.totalIndexes * sizeof( triIndex_t );
	const uint64_t minSilOff = UbcAlignUp( idxRawEnd, 16ULL );
	const uint64_t expectIndxSize = ( uint64_t )indxHead.silByteOffset + ( uint64_t )indxHead.totalSilIndexes * sizeof( triIndex_t );
	if( indxHead.reserved != 0u ||
		( indxHead.silByteOffset % 16u ) != 0u ||
		( uint64_t )indxHead.silByteOffset != minSilOff ||
		indxSize != expectIndxSize ||
		!AllZeroBytesBproc( indxPtr + ( size_t )idxRawEnd, ( size_t )( minSilOff - idxRawEnd ) ) )
	{
		common->Warning( "LoadUbcProcFromFile(%s): invalid INDX header/padding/size", label );
		return false;
	}
	const triIndex_t* diskIndexes    = ( indxHead.totalIndexes > 0u )
		? reinterpret_cast<const triIndex_t*>( indxPtr + sizeof( bprocIndxHead_t ) )
		: NULL;
	const triIndex_t* diskSilIndexes = ( indxHead.totalSilIndexes > 0u )
		? reinterpret_cast<const triIndex_t*>( indxPtr + indxHead.silByteOffset )
		: NULL;

	// AUXV (optional)
	const int auxvSecIdx = reader.FindSection( BPRC_SEC_AUXV );
	bprocAuxvHead_t auxvHead;
	std::memset( &auxvHead, 0, sizeof( auxvHead ) );
	const dominantTri_t* diskDomTris  = NULL;
	const int32_t*       diskMirrored = NULL;
	const int32_t*       diskDupVerts = NULL;
	uint64_t auxvDomOff = 0, auxvMirOff = 0, auxvDupOff = 0;
	if( auxvSecIdx >= 0 )
	{
		uint64_t auxvSize = 0;
		const byte* auxvPtr = reader.GetSectionPtr( auxvSecIdx, &auxvSize );
		if( auxvSize < sizeof( bprocAuxvHead_t ) )
		{
			common->Warning( "LoadUbcProcFromFile(%s): truncated AUXV header", label );
			return false;
		}
		std::memcpy( &auxvHead, auxvPtr, sizeof( auxvHead ) );
		auxvDomOff = sizeof( bprocAuxvHead_t );
		auxvMirOff = auxvDomOff + ( uint64_t )auxvHead.totalDomTris * sizeof( dominantTri_t );
		auxvDupOff = auxvMirOff + ( uint64_t )auxvHead.totalMirrored * sizeof( int32_t );
		const uint64_t expectAuxvSize = auxvDupOff + ( uint64_t )auxvHead.totalDupPairs * 2ULL * sizeof( int32_t );
		if( auxvHead.reserved != 0u || auxvSize != expectAuxvSize )
		{
			common->Warning( "LoadUbcProcFromFile(%s): invalid AUXV header/size", label );
			return false;
		}
		diskDomTris  = ( auxvHead.totalDomTris > 0u )  ? reinterpret_cast<const dominantTri_t*>( auxvPtr + auxvDomOff ) : NULL;
		diskMirrored = ( auxvHead.totalMirrored > 0u ) ? reinterpret_cast<const int32_t*>( auxvPtr + auxvMirOff ) : NULL;
		diskDupVerts = ( auxvHead.totalDupPairs > 0u ) ? reinterpret_cast<const int32_t*>( auxvPtr + auxvDupOff ) : NULL;
	}

	// MOCG (optional)
	const int mocgSecIdx = reader.FindSection( BPRC_SEC_MOCG );
	bprocMocHead_t mocHead;
	std::memset( &mocHead, 0, sizeof( mocHead ) );
	const uint32_t* diskMocIndexes = NULL;
	if( mocgSecIdx >= 0 )
	{
		uint64_t mocgSize = 0;
		const byte* mocgPtr = reader.GetSectionPtr( mocgSecIdx, &mocgSize );
		if( mocgSize < sizeof( bprocMocHead_t ) )
		{
			common->Warning( "LoadUbcProcFromFile(%s): truncated MOCG header", label );
			return false;
		}
		std::memcpy( &mocHead, mocgPtr, sizeof( mocHead ) );
		const uint64_t expectMocIdxOff = ( uint64_t )sizeof( bprocMocHead_t ) + ( uint64_t )mocHead.totalMocVerts * sizeof( idVec4 );
		const uint64_t expectMocSize   = expectMocIdxOff + ( uint64_t )mocHead.totalMocIndexes * sizeof( uint32_t );
		if( mocHead.reserved != 0u ||
			( uint64_t )mocHead.mocIdxByteOffset != expectMocIdxOff ||
			mocgSize != expectMocSize )
		{
			common->Warning( "LoadUbcProcFromFile(%s): invalid MOCG header/size", label );
			return false;
		}
		diskMocIndexes = ( mocHead.totalMocIndexes > 0u )
			? reinterpret_cast<const uint32_t*>( mocgPtr + mocHead.mocIdxByteOffset )
			: NULL;
	}

	// EMIS (optional)
	const int emisSecIdx = reader.FindSection( BPRC_SEC_EMIS );
	bprocEmisHead_t emisHead;
	std::memset( &emisHead, 0, sizeof( emisHead ) );
	const bprocDiskEmissivePanel_t* diskEmisPanels = NULL;
	const bprocAreaSurfPair_t*      diskEmisSurfs  = NULL;
	if( head.numEmissivePanels == 0u )
	{
		if( emisSecIdx >= 0 )
		{
			common->Warning( "LoadUbcProcFromFile(%s): unexpected EMIS section when numEmissivePanels == 0", label );
			return false;
		}
	}
	else
	{
		if( emisSecIdx < 0 )
		{
			common->Warning( "LoadUbcProcFromFile(%s): missing EMIS section", label );
			return false;
		}
		uint64_t emisSize = 0;
		const byte* emisPtr = reader.GetSectionPtr( emisSecIdx, &emisSize );
		if( emisSize < sizeof( bprocEmisHead_t ) )
		{
			common->Warning( "LoadUbcProcFromFile(%s): truncated EMIS header", label );
			return false;
		}
		std::memcpy( &emisHead, emisPtr, sizeof( emisHead ) );
		const uint64_t panelsOff = sizeof( bprocEmisHead_t );
		const uint64_t pairsOff  = panelsOff + ( uint64_t )emisHead.numPanels * sizeof( bprocDiskEmissivePanel_t );
		const uint64_t expectSz  = pairsOff + ( uint64_t )emisHead.totalSurfs * sizeof( bprocAreaSurfPair_t );
		if( emisHead.reserved[ 0 ] != 0u || emisHead.reserved[ 1 ] != 0u ||
			emisHead.numPanels != head.numEmissivePanels ||
			emisSize != expectSz )
		{
			common->Warning( "LoadUbcProcFromFile(%s): invalid EMIS header/size", label );
			return false;
		}
		diskEmisPanels = reinterpret_cast<const bprocDiskEmissivePanel_t*>( emisPtr + panelsOff );
		diskEmisSurfs  = ( emisHead.totalSurfs > 0u ) ? reinterpret_cast<const bprocAreaSurfPair_t*>( emisPtr + pairsOff ) : NULL;
		uint32_t runEmis = 0u;
		for( uint32_t i = 0; i < emisHead.numPanels; ++i )
		{
			const bprocDiskEmissivePanel_t& ep = diskEmisPanels[ i ];
			if( ep.reserved != 0u ||
				!ValidateStrtRefBproc( strtPtr, strtSize, ep.nameOffset, ep.nameLength, true ) ||
				ep.firstSurf != runEmis || ep.numSurfs > emisHead.totalSurfs - runEmis )
			{
				common->Warning( "LoadUbcProcFromFile(%s): invalid EMIS panel[%u]", label, ( unsigned int )i );
				return false;
			}
			runEmis += ep.numSurfs;
		}
		if( runEmis != emisHead.totalSurfs )
		{
			common->Warning( "LoadUbcProcFromFile(%s): EMIS totalSurfs trailing mismatch", label );
			return false;
		}
	}

	// DECL (optional)
	const int declSecIdx = reader.FindSection( BPRC_SEC_DECL );
	bprocDeclHead_t declHead;
	std::memset( &declHead, 0, sizeof( declHead ) );
	const bprocDiskDecalProj_t* diskDeclProjs     = NULL;
	const bprocAreaSurfPair_t*  diskDeclSurfs     = NULL;
	const bprocAreaSurfPair_t*  diskDeclFallbacks = NULL;
	if( head.numDecalProjs == 0u )
	{
		if( declSecIdx >= 0 )
		{
			common->Warning( "LoadUbcProcFromFile(%s): unexpected DECL section when numDecalProjs == 0", label );
			return false;
		}
	}
	else
	{
		if( declSecIdx < 0 )
		{
			common->Warning( "LoadUbcProcFromFile(%s): missing DECL section", label );
			return false;
		}
		uint64_t declSize = 0;
		const byte* declPtr = reader.GetSectionPtr( declSecIdx, &declSize );
		if( declSize < sizeof( bprocDeclHead_t ) )
		{
			common->Warning( "LoadUbcProcFromFile(%s): truncated DECL header", label );
			return false;
		}
		std::memcpy( &declHead, declPtr, sizeof( declHead ) );
		const uint64_t projsOff = sizeof( bprocDeclHead_t );
		const uint64_t surfsOff = projsOff + ( uint64_t )declHead.numProjs * sizeof( bprocDiskDecalProj_t );
		const uint64_t fallOff  = surfsOff + ( uint64_t )declHead.totalSurfs * sizeof( bprocAreaSurfPair_t );
		const uint64_t expectSz = fallOff + ( uint64_t )declHead.totalFallbackSurfs * sizeof( bprocAreaSurfPair_t );
		if( declHead.reserved != 0u ||
			declHead.numProjs != head.numDecalProjs ||
			declSize != expectSz )
		{
			common->Warning( "LoadUbcProcFromFile(%s): invalid DECL header/size", label );
			return false;
		}
		diskDeclProjs     = reinterpret_cast<const bprocDiskDecalProj_t*>( declPtr + projsOff );
		diskDeclSurfs     = ( declHead.totalSurfs > 0u ) ? reinterpret_cast<const bprocAreaSurfPair_t*>( declPtr + surfsOff ) : NULL;
		diskDeclFallbacks = ( declHead.totalFallbackSurfs > 0u ) ? reinterpret_cast<const bprocAreaSurfPair_t*>( declPtr + fallOff ) : NULL;
		uint32_t runSurf = 0u;
		uint32_t runFall = 0u;
		for( uint32_t i = 0; i < declHead.numProjs; ++i )
		{
			const bprocDiskDecalProj_t& dp = diskDeclProjs[ i ];
			if( dp.reserved != 0u ||
				!ValidateStrtRefBproc( strtPtr, strtSize, dp.nameOffset, dp.nameLength, true ) ||
				!ValidateStrtRefBproc( strtPtr, strtSize, dp.matNameOffset, dp.matNameLength, false ) ||
				!AllFiniteBproc( dp.sPlane, 4 ) ||
				!AllFiniteBproc( dp.tPlane, 4 ) ||
				!AllFiniteBproc( dp.farFadePlane, 4 ) ||
				!AllFiniteBproc( dp.projNormal, 3 ) ||
				!std::isfinite( dp.invFadeDepth ) ||
				!std::isfinite( dp.heightSharpness ) ||
				!std::isfinite( dp.opacity ) ||
				dp.firstSurf != runSurf || dp.numSurfs > declHead.totalSurfs - runSurf ||
				dp.firstFallback != runFall || dp.numFallback > declHead.totalFallbackSurfs - runFall )
			{
				common->Warning( "LoadUbcProcFromFile(%s): invalid DECL proj[%u]", label, ( unsigned int )i );
				return false;
			}
			runSurf += dp.numSurfs;
			runFall += dp.numFallback;
		}
		if( runSurf != declHead.totalSurfs || runFall != declHead.totalFallbackSurfs )
		{
			common->Warning( "LoadUbcProcFromFile(%s): DECL surface slice trailing mismatch", label );
			return false;
		}
	}

	// 6. Validate all MODL & SURF records and ALL bulk index arrays BEFORE mutating world state
	const bprocDiskModel_t* diskModels = ( head.numModels > 0u )
		? reinterpret_cast<const bprocDiskModel_t*>( modlPtr )
		: NULL;
	const bprocDiskSurface_t* diskSurfs = ( head.numSurfaces > 0u )
		? reinterpret_cast<const bprocDiskSurface_t*>( surfPtr )
		: NULL;

	{
		const uint32_t requiredAreas = ( head.numPortalAreas > 0u ) ? head.numPortalAreas : 1u;
		std::vector<uint8_t> seenWorldArea( requiredAreas, 0u );
		uint32_t runSurf = 0u;
		for( uint32_t i = 0; i < head.numModels; ++i )
		{
			const bprocDiskModel_t& m = diskModels[ i ];
			if( m.reserved != 0u ||
				( m.flags & ~BPRC_KNOWN_MODEL_FLAGS ) != 0u ||
				!ValidateStrtRefBproc( strtPtr, strtSize, m.nameOffset, m.nameLength, false ) ||
				m.firstSurf != runSurf || m.numSurfs > head.numSurfaces - runSurf ||
				!AllFiniteBproc( m.chunkOrigin, 3 ) ||
				!AllFiniteBproc( m.absBounds, 6 ) ||
				!AllFiniteBproc( m.localBounds, 6 ) )
			{
				common->Warning( "LoadUbcProcFromFile(%s): invalid MODL[%u]", label, ( unsigned int )i );
				return false;
			}
			const char* mName = reinterpret_cast<const char*>( strtPtr + m.nameOffset );
			if( ( m.flags & BPRC_MODEL_FLAG_WORLD_AREA ) != 0u )
			{
				if( ( m.flags & BPRC_MODEL_FLAG_IS_STATIC_WORLD ) == 0u ||
					m.areaNum < 0 || ( uint32_t )m.areaNum >= requiredAreas ||
					m.areaNum >= PROC_MAX_AREA_CHUNKS || R_AreaNumForModelName( mName ) != m.areaNum ||
					seenWorldArea[ ( size_t )m.areaNum ] != 0u )
				{
					common->Warning( "LoadUbcProcFromFile(%s): MODL[%u] '%s' invalid or duplicate WORLD_AREA areaNum %d",
									 label, ( unsigned int )i, mName, ( int )m.areaNum );
					return false;
				}
				seenWorldArea[ ( size_t )m.areaNum ] = 1u;
			}
			else
			{
				if( m.areaNum != -1 || ( m.flags & BPRC_MODEL_FLAG_IS_STATIC_WORLD ) != 0u )
				{
					common->Warning( "LoadUbcProcFromFile(%s): MODL[%u] non-world model has areaNum=%d or IS_STATIC_WORLD",
									 label, ( unsigned int )i, ( int )m.areaNum );
					return false;
				}
				const int areaFromName = R_AreaNumForModelName( mName );
				if( areaFromName >= 0 && ( uint32_t )areaFromName < requiredAreas && seenWorldArea[ ( size_t )areaFromName ] != 0u )
				{
					common->Warning( "LoadUbcProcFromFile(%s): MODL[%u] '%s' shadows WORLD_AREA %d",
									 label, ( unsigned int )i, mName, areaFromName );
					return false;
				}
			}
			runSurf += m.numSurfs;
		}
		if( runSurf != head.numSurfaces )
		{
			common->Warning( "LoadUbcProcFromFile(%s): MODL total surface count mismatch", label );
			return false;
		}
		for( uint32_t a = 0; a < requiredAreas; ++a )
		{
			if( seenWorldArea[ a ] == 0u )
			{
				common->Warning( "LoadUbcProcFromFile(%s): missing WORLD_AREA model '_area%u'", label, ( unsigned int )a );
				return false;
			}
		}
	}

	{
		constexpr uint32_t kTriIdxAlignElems = ( sizeof( triIndex_t ) < 16u ) ? ( uint32_t )( 16u / sizeof( triIndex_t ) ) : 1u;
		constexpr uint32_t kMocIdxAlignElems = 4u;

		uint32_t runVert = 0u, runIdx = 0u, runSil = 0u;
		uint32_t runMir  = 0u, runDup = 0u, runDom = 0u;
		uint32_t runMocV = 0u, runMocI = 0u;

		for( uint32_t i = 0; i < head.numSurfaces; ++i )
		{
			const bprocDiskSurface_t& s = diskSurfs[ i ];
			if( s.reserved[ 0 ] != 0u || s.reserved[ 1 ] != 0u || s.reserved[ 2 ] != 0u ||
				( s.flags & ~BPRC_KNOWN_SURF_FLAGS ) != 0u ||
				( s.flags & BPRC_SURF_FLAG_HAS_GEOMETRY ) == 0u ||
				s.materialIdx < 0 || s.materialIdx >= ( int32_t )head.numMaterials ||
				!AllFiniteBproc( s.bounds, 6 ) )
			{
				common->Warning( "LoadUbcProcFromFile(%s): invalid SURF[%u] header/material/geometry flag", label, ( unsigned int )i );
				return false;
			}

			const uint64_t paddedIdx64  = ( s.numIndexes > 0u )
				? ( ( ( uint64_t )s.numIndexes + ( uint64_t )kTriIdxAlignElems - 1ULL ) & ~( ( uint64_t )kTriIdxAlignElems - 1ULL ) )
				: 0ULL;
			const uint64_t paddedSil64  = ( s.numSilIndexes > 0u )
				? ( ( ( uint64_t )s.numSilIndexes + ( uint64_t )kTriIdxAlignElems - 1ULL ) & ~( ( uint64_t )kTriIdxAlignElems - 1ULL ) )
				: 0ULL;
			const uint64_t paddedMocI64 = ( s.numMocIndexes > 0u )
				? ( ( ( uint64_t )s.numMocIndexes + ( uint64_t )kMocIdxAlignElems - 1ULL ) & ~( ( uint64_t )kMocIdxAlignElems - 1ULL ) )
				: 0ULL;

			if( ( s.firstIndex % kTriIdxAlignElems ) != 0u ||
				( s.firstSilIndex % kTriIdxAlignElems ) != 0u ||
				( s.firstMocIndex % kMocIdxAlignElems ) != 0u ||
				s.firstVert != runVert || s.numVerts > totalVerts - runVert ||
				s.firstIndex != runIdx || paddedIdx64 > ( uint64_t )( indxHead.totalIndexes - runIdx ) ||
				s.firstSilIndex != runSil || paddedSil64 > ( uint64_t )( indxHead.totalSilIndexes - runSil ) ||
				s.firstMirrored != runMir || s.numMirrored > auxvHead.totalMirrored - runMir ||
				s.firstDupVertPair != runDup || s.numDupVertPairs > auxvHead.totalDupPairs - runDup ||
				s.firstDomTri != runDom || s.numDomTris > auxvHead.totalDomTris - runDom ||
				s.firstMocVert != runMocV || s.numMocVerts > mocHead.totalMocVerts - runMocV ||
				s.firstMocIndex != runMocI || paddedMocI64 > ( uint64_t )( mocHead.totalMocIndexes - runMocI ) )
			{
				common->Warning( "LoadUbcProcFromFile(%s): SURF[%u] unaligned, non-contiguous, or OOB bulk slice", label, ( unsigned int )i );
				return false;
			}

			if( ( s.numIndexes % 3u ) != 0u ||
				( s.numSilIndexes != 0u && s.numSilIndexes != s.numIndexes ) ||
				( s.numDomTris != 0u && s.numDomTris != s.numVerts ) ||
				s.numMirrored > s.numVerts ||
				( s.numMocVerts != 0u && s.numMocVerts != s.numVerts ) ||
				( s.numMocIndexes != 0u && s.numMocIndexes != s.numIndexes ) ||
				( ( s.numMocVerts > 0u ) != ( s.numMocIndexes > 0u ) ) )
			{
				common->Warning( "LoadUbcProcFromFile(%s): SURF[%u] inconsistent sub-array counts", label, ( unsigned int )i );
				return false;
			}

			for( uint32_t k = 0; k < s.numIndexes; ++k )
			{
				if( ( uint32_t )diskIndexes[ s.firstIndex + k ] >= s.numVerts )
				{
					common->Warning( "LoadUbcProcFromFile(%s): SURF[%u] index OOB", label, ( unsigned int )i );
					return false;
				}
			}
			for( uint32_t k = s.numIndexes; k < ( uint32_t )paddedIdx64; ++k )
			{
				if( diskIndexes[ s.firstIndex + k ] != 0u )
				{
					common->Warning( "LoadUbcProcFromFile(%s): SURF[%u] non-zero INDX alignment padding", label, ( unsigned int )i );
					return false;
				}
			}
			for( uint32_t k = 0; k < s.numSilIndexes; ++k )
			{
				if( ( uint32_t )diskSilIndexes[ s.firstSilIndex + k ] >= s.numVerts )
				{
					common->Warning( "LoadUbcProcFromFile(%s): SURF[%u] silIndex OOB", label, ( unsigned int )i );
					return false;
				}
			}
			for( uint32_t k = s.numSilIndexes; k < ( uint32_t )paddedSil64; ++k )
			{
				if( diskSilIndexes[ s.firstSilIndex + k ] != 0u )
				{
					common->Warning( "LoadUbcProcFromFile(%s): SURF[%u] non-zero silIndex alignment padding", label, ( unsigned int )i );
					return false;
				}
			}
			for( uint32_t k = 0; k < s.numMocIndexes; ++k )
			{
				if( diskMocIndexes[ s.firstMocIndex + k ] >= s.numMocVerts )
				{
					common->Warning( "LoadUbcProcFromFile(%s): SURF[%u] mocIndex OOB", label, ( unsigned int )i );
					return false;
				}
			}
			for( uint32_t k = s.numMocIndexes; k < ( uint32_t )paddedMocI64; ++k )
			{
				if( diskMocIndexes[ s.firstMocIndex + k ] != 0u )
				{
					common->Warning( "LoadUbcProcFromFile(%s): SURF[%u] non-zero MOCG alignment padding", label, ( unsigned int )i );
					return false;
				}
			}
			for( uint32_t k = 0; k < s.numDomTris; ++k )
			{
				const dominantTri_t& dt = diskDomTris[ s.firstDomTri + k ];
				if( ( uint32_t )dt.v2 >= s.numVerts || ( uint32_t )dt.v3 >= s.numVerts )
				{
					common->Warning( "LoadUbcProcFromFile(%s): SURF[%u] dominantTri index OOB", label, ( unsigned int )i );
					return false;
				}
			}
			for( uint32_t k = 0; k < s.numMirrored; ++k )
			{
				const int32_t mv = diskMirrored[ s.firstMirrored + k ];
				if( mv < 0 || ( uint32_t )mv >= s.numVerts )
				{
					common->Warning( "LoadUbcProcFromFile(%s): SURF[%u] mirroredVert OOB", label, ( unsigned int )i );
					return false;
				}
			}
			for( uint32_t k = 0; k < s.numDupVertPairs * 2u; ++k )
			{
				const int32_t dv = diskDupVerts[ ( size_t )s.firstDupVertPair * 2u + k ];
				if( dv < 0 || ( uint32_t )dv >= s.numVerts )
				{
					common->Warning( "LoadUbcProcFromFile(%s): SURF[%u] dupVert OOB", label, ( unsigned int )i );
					return false;
				}
			}

			runVert += s.numVerts;
			runIdx  += ( uint32_t )paddedIdx64;
			runSil  += ( uint32_t )paddedSil64;
			runMir  += s.numMirrored;
			runDup  += s.numDupVertPairs;
			runDom  += s.numDomTris;
			runMocV += s.numMocVerts;
			runMocI += ( uint32_t )paddedMocI64;
		}

		if( runVert != totalVerts || runIdx != indxHead.totalIndexes || runSil != indxHead.totalSilIndexes ||
			runMir != auxvHead.totalMirrored || runDup != auxvHead.totalDupPairs || runDom != auxvHead.totalDomTris ||
			runMocV != mocHead.totalMocVerts || runMocI != mocHead.totalMocIndexes )
		{
			common->Warning( "LoadUbcProcFromFile(%s): bulk section trailing element mismatch", label );
			return false;
		}
	}

	// Resolve all materials once up front
	std::vector<const idMaterial*> resolvedMats( head.numMaterials, NULL );
	for( uint32_t i = 0; i < head.numMaterials; ++i )
	{
		resolvedMats[ i ] = declManager->FindMaterial( matNames[ i ] );
		if( resolvedMats[ i ] == NULL )
		{
			common->Warning( "LoadUbcProcFromFile(%s): failed resolving material '%s'", label, matNames[ i ] );
			return false;
		}
	}

	// Capture section file offsets before DetachSlab invalidates reader
	const uint64_t vertSecOff = reader.GetSection( vertSecIdx ).offset;
	const uint64_t indxSecOff = reader.GetSection( indxSecIdx ).offset;
	const uint64_t auxvSecOff = ( auxvSecIdx >= 0 ) ? reader.GetSection( auxvSecIdx ).offset : 0ULL;
	const uint64_t mocgSecOff = ( mocgSecIdx >= 0 ) ? reader.GetSection( mocgSecIdx ).offset : 0ULL;

	// Detach owned slab into bprocOwned (zero-copy pointer transfer; slab address does NOT move!)
	bprocWorldOwned_t* owned = new bprocWorldOwned_t();
	if( !reader.DetachSlab( owned->slab ) )
	{
		delete owned;
		return false;
	}
	if( head.numSurfaces > 0u )
	{
		owned->triPool = ( srfTriangles_t* )Mem_ClearedAlloc( ( size_t )head.numSurfaces * sizeof( srfTriangles_t ), TAG_MODEL );
		if( owned->triPool == NULL )
		{
			delete owned;
			return false;
		}
		owned->triPoolCount = ( int )head.numSurfaces;
	}
	bprocOwned = owned;

	byte* const slabBase = owned->slab.MutableData();
	idDrawVert*    const slabVerts      = ( totalVerts > 0u )               ? reinterpret_cast<idDrawVert*>( slabBase + vertSecOff ) : NULL;
	triIndex_t*    const slabIndexes    = ( indxHead.totalIndexes > 0u )    ? reinterpret_cast<triIndex_t*>( slabBase + indxSecOff + sizeof( bprocIndxHead_t ) ) : NULL;
	triIndex_t*    const slabSilIndexes = ( indxHead.totalSilIndexes > 0u ) ? reinterpret_cast<triIndex_t*>( slabBase + indxSecOff + indxHead.silByteOffset ) : NULL;
	dominantTri_t* const slabDomTris    = ( auxvHead.totalDomTris > 0u )    ? reinterpret_cast<dominantTri_t*>( slabBase + auxvSecOff + auxvDomOff ) : NULL;
	int*           const slabMirrored   = ( auxvHead.totalMirrored > 0u )   ? reinterpret_cast<int*>( slabBase + auxvSecOff + auxvMirOff ) : NULL;
	int*           const slabDupVerts   = ( auxvHead.totalDupPairs > 0u )   ? reinterpret_cast<int*>( slabBase + auxvSecOff + auxvDupOff ) : NULL;
	idVec4*        const slabMocVerts   = ( mocHead.totalMocVerts > 0u )    ? reinterpret_cast<idVec4*>( slabBase + mocgSecOff + sizeof( bprocMocHead_t ) ) : NULL;
	unsigned int*  const slabMocIndexes = ( mocHead.totalMocIndexes > 0u )  ? reinterpret_cast<unsigned int*>( slabBase + mocgSecOff + mocHead.mocIdxByteOffset ) : NULL;

	// Build areaNodes
	numAreaNodes = ( int )head.numAreaNodes;
	if( numAreaNodes > 0 )
	{
		areaNodes = ( areaNode_t* )R_ClearedStaticAlloc( ( size_t )numAreaNodes * sizeof( areaNodes[ 0 ] ) );
		for( int i = 0; i < numAreaNodes; ++i )
		{
			areaNodes[ i ].plane[ 0 ]    = diskNodes[ i ].plane[ 0 ];
			areaNodes[ i ].plane[ 1 ]    = diskNodes[ i ].plane[ 1 ];
			areaNodes[ i ].plane[ 2 ]    = diskNodes[ i ].plane[ 2 ];
			areaNodes[ i ].plane[ 3 ]    = diskNodes[ i ].plane[ 3 ];
			areaNodes[ i ].children[ 0 ] = diskNodes[ i ].children[ 0 ];
			areaNodes[ i ].children[ 1 ] = diskNodes[ i ].children[ 1 ];
		}
	}

	// Build portalAreas & doublePortals in EXACT ascending i = 0 .. numInterAreaPortals - 1 order
	numPortalAreas      = ( int )head.numPortalAreas;
	numInterAreaPortals = ( int )head.numInterAreaPortals;
	if( numPortalAreas > 0 )
	{
		portalAreas    = ( portalArea_t* )R_ClearedStaticAlloc( ( size_t )numPortalAreas * sizeof( portalAreas[ 0 ] ) );
		areaScreenRect = ( idScreenRect* )R_ClearedStaticAlloc( ( size_t )numPortalAreas * sizeof( idScreenRect ) );
		SetupAreaRefs();
	}
	if( numInterAreaPortals > 0 )
	{
		doublePortals = ( doublePortal_t* )R_ClearedStaticAlloc( ( size_t )numInterAreaPortals * sizeof( doublePortals[ 0 ] ) );
		for( int i = 0; i < numInterAreaPortals; ++i )
		{
			const bprocDiskPortal_t& dp = diskPortals[ i ];
			const int numPts = ( int )dp.numPoints;
			const int a1     = ( int )dp.area0;
			const int a2     = ( int )dp.area1;

			idWinding* w = new( TAG_RENDER_WINDING ) idWinding( numPts );
			w->SetNumPoints( numPts );
			for( int j = 0; j < numPts; ++j )
			{
				const float* pt = diskPortalPts + ( ( size_t )dp.firstPoint + ( size_t )j ) * 3u;
				( *w )[ j ][ 0 ] = pt[ 0 ];
				( *w )[ j ][ 1 ] = pt[ 1 ];
				( *w )[ j ][ 2 ] = pt[ 2 ];
				( *w )[ j ][ 3 ] = 0.0f;
				( *w )[ j ][ 4 ] = 0.0f;
			}

			portal_t* p0 = ( portal_t* )R_ClearedStaticAlloc( sizeof( *p0 ) );
			p0->intoArea     = a2;
			p0->doublePortal = &doublePortals[ i ];
			p0->w            = w;
			p0->w->GetPlane( p0->plane );
			p0->next = portalAreas[ a1 ].portals;
			portalAreas[ a1 ].portals = p0;
			doublePortals[ i ].portals[ 0 ] = p0;

			portal_t* p1 = ( portal_t* )R_ClearedStaticAlloc( sizeof( *p1 ) );
			p1->intoArea     = a1;
			p1->doublePortal = &doublePortals[ i ];
			p1->w            = w->Reverse();
			p1->w->GetPlane( p1->plane );
			p1->next = portalAreas[ a2 ].portals;
			portalAreas[ a2 ].portals = p1;
			doublePortals[ i ].portals[ 1 ] = p1;
		}
	}

	// Build localModels & areaChunks (all surfaces point directly into bprocOwned->triPool & slab!)
	localModels.SetGranularity( Max( ( int )head.numModels, 16 ) );
	for( uint32_t mi = 0; mi < head.numModels; ++mi )
	{
		const bprocDiskModel_t& dm = diskModels[ mi ];
		const char* modelName = reinterpret_cast<const char*>( strtPtr + dm.nameOffset );

		idRenderModelStatic* model = new( TAG_MODEL ) idRenderModelStatic();
		model->InitEmpty( modelName );
		model->surfaces.SetNum( ( int )dm.numSurfs );

		bool hasDraw        = false;
		bool hasInteract    = false;
		bool hasShadow      = false;
		bool hasOccluder    = false;
		bool hasShadowProxy = false;

		for( uint32_t si = 0; si < dm.numSurfs; ++si )
		{
			const uint32_t globalSurfIdx = dm.firstSurf + si;
			const bprocDiskSurface_t& ds = diskSurfs[ globalSurfIdx ];
			modelSurface_t& ms = model->surfaces[ ( int )si ];
			ms.id     = ds.surfId;
			ms.shader = ( ds.materialIdx >= 0 ) ? resolvedMats[ ( size_t )ds.materialIdx ] : NULL;

			if( ms.shader != NULL )
			{
				if( registerModels )
				{
					const_cast<idMaterial*>( ms.shader )->AddReference();
				}
				if( ms.shader->IsDrawn() )            { hasDraw        = true; }
				if( ms.shader->ReceivesLighting() )   { hasInteract    = true; }
				if( ms.shader->SurfaceCastsShadow() ) { hasShadow      = true; }
				if( ms.shader->IsOccluder() )         { hasOccluder    = true; }
				if( ms.shader->IsShadowProxy() )      { hasShadowProxy = true; }
			}

			if( ( ds.flags & BPRC_SURF_FLAG_HAS_GEOMETRY ) != 0u )
			{
				srfTriangles_t* tri = &owned->triPool[ globalSurfIdx ];
				ms.geometry = tri;

				tri->bounds[ 0 ].Set( ds.bounds[ 0 ], ds.bounds[ 1 ], ds.bounds[ 2 ] );
				tri->bounds[ 1 ].Set( ds.bounds[ 3 ], ds.bounds[ 4 ], ds.bounds[ 5 ] );
				tri->generateNormals    = ( ds.flags & BPRC_SURF_FLAG_GENERATE_NORMALS ) != 0u;
				tri->tangentsCalculated = ( ds.flags & BPRC_SURF_FLAG_TANGENTS_CALCULATED ) != 0u;
				tri->perfectHull        = ( ds.flags & BPRC_SURF_FLAG_PERFECT_HULL ) != 0u;
				tri->isAutoChunked      = ( ds.flags & BPRC_SURF_FLAG_IS_AUTO_CHUNKED ) != 0u;
				tri->referencedVerts    = true;
				tri->referencedIndexes  = true;

				tri->numVerts         = ( int )ds.numVerts;
				tri->verts            = ( ds.numVerts > 0u )        ? ( slabVerts + ds.firstVert ) : NULL;
				tri->numIndexes       = ( int )ds.numIndexes;
				tri->indexes          = ( ds.numIndexes > 0u )      ? ( slabIndexes + ds.firstIndex ) : NULL;
				tri->silIndexes       = ( ds.numSilIndexes > 0u )   ? ( slabSilIndexes + ds.firstSilIndex ) : NULL;
				tri->numMirroredVerts = ( int )ds.numMirrored;
				tri->mirroredVerts    = ( ds.numMirrored > 0u )     ? ( slabMirrored + ds.firstMirrored ) : NULL;
				tri->numDupVerts      = ( int )ds.numDupVertPairs;
				tri->dupVerts         = ( ds.numDupVertPairs > 0u ) ? ( slabDupVerts + ( size_t )ds.firstDupVertPair * 2u ) : NULL;
				tri->dominantTris     = ( ds.numDomTris > 0u )      ? ( slabDomTris + ds.firstDomTri ) : NULL;
				tri->mocVerts         = ( ds.numMocVerts > 0u )     ? ( slabMocVerts + ds.firstMocVert ) : NULL;
				tri->mocIndexes       = ( ds.numMocIndexes > 0u )   ? ( slabMocIndexes + ds.firstMocIndex ) : NULL;
			}
			else
			{
				ms.geometry = NULL;
			}
		}

		idBounds localBounds;
		localBounds[ 0 ].Set( dm.localBounds[ 0 ], dm.localBounds[ 1 ], dm.localBounds[ 2 ] );
		localBounds[ 1 ].Set( dm.localBounds[ 3 ], dm.localBounds[ 4 ], dm.localBounds[ 5 ] );
		model->SetUbcProcModelData( localBounds, inMapTimeStamp,
									( dm.flags & BPRC_MODEL_FLAG_IS_STATIC_WORLD ) != 0u,
									hasDraw, hasInteract, hasShadow, hasOccluder, hasShadowProxy,
									/*inReferencedSurfaces=*/true );

		if( registerModels )
		{
			renderModelManager->AddModel( model );
		}
		localModels.Append( model );

		if( ( dm.flags & BPRC_MODEL_FLAG_WORLD_AREA ) != 0u && dm.areaNum >= 0 )
		{
			idVec3 chunkOrigin( dm.chunkOrigin[ 0 ], dm.chunkOrigin[ 1 ], dm.chunkOrigin[ 2 ] );
			idBounds absBounds;
			absBounds[ 0 ].Set( dm.absBounds[ 0 ], dm.absBounds[ 1 ], dm.absBounds[ 2 ] );
			absBounds[ 1 ].Set( dm.absBounds[ 3 ], dm.absBounds[ 4 ], dm.absBounds[ 5 ] );
			SetAreaChunk( dm.areaNum, chunkOrigin, absBounds );
		}
	}

	// Build emissivePanels
	emissivePanels.Clear();
	if( head.numEmissivePanels > 0u )
	{
		emissivePanels.SetNum( ( int )head.numEmissivePanels );
		for( uint32_t i = 0; i < head.numEmissivePanels; ++i )
		{
			const bprocDiskEmissivePanel_t& dep = diskEmisPanels[ i ];
			emissivePanel_t& ep = emissivePanels[ ( int )i ];
			ep.name        = reinterpret_cast<const char*>( strtPtr + dep.nameOffset );
			ep.geometryCRC = dep.geometryCRC;
			ep.color.Set( 1.0f, 1.0f, 1.0f );
			ep.scale       = 1.0f;
			ep.bake        = 1.0f;
			ep.matched     = false;
			ep.surfaces.SetNum( ( int )dep.numSurfs );
			for( uint32_t s = 0; s < dep.numSurfs; ++s )
			{
				const bprocAreaSurfPair_t& pair = diskEmisSurfs[ dep.firstSurf + s ];
				ep.surfaces[ ( int )s ].Set( pair.areaNum, pair.surfNum );
			}
		}
	}

	// Build decalProjs
	decalProjs.Clear();
	if( head.numDecalProjs > 0u )
	{
		decalProjs.SetNum( ( int )head.numDecalProjs );
		for( uint32_t i = 0; i < head.numDecalProjs; ++i )
		{
			const bprocDiskDecalProj_t& ddp = diskDeclProjs[ i ];
			decalProj_t& dp = decalProjs[ ( int )i ];
			dp.name            = reinterpret_cast<const char*>( strtPtr + ddp.nameOffset );
			dp.materialName    = reinterpret_cast<const char*>( strtPtr + ddp.matNameOffset );
			dp.sPlane.Set( ddp.sPlane[ 0 ], ddp.sPlane[ 1 ], ddp.sPlane[ 2 ], ddp.sPlane[ 3 ] );
			dp.tPlane.Set( ddp.tPlane[ 0 ], ddp.tPlane[ 1 ], ddp.tPlane[ 2 ], ddp.tPlane[ 3 ] );
			dp.farFadePlane.Set( ddp.farFadePlane[ 0 ], ddp.farFadePlane[ 1 ], ddp.farFadePlane[ 2 ], ddp.farFadePlane[ 3 ] );
			dp.projNormal.Set( ddp.projNormal[ 0 ], ddp.projNormal[ 1 ], ddp.projNormal[ 2 ] );
			dp.invFadeDepth    = ddp.invFadeDepth;
			dp.heightSharpness = idMath::ClampFloat( 0.01f, 0.45f, ddp.heightSharpness );
			dp.opacity         = idMath::ClampFloat( 0.0f, 1.0f, ddp.opacity );
			dp.decalMode       = ddp.decalMode;

			dp.surfaces.SetNum( ( int )ddp.numSurfs );
			for( uint32_t s = 0; s < ddp.numSurfs; ++s )
			{
				const bprocAreaSurfPair_t& pair = diskDeclSurfs[ ddp.firstSurf + s ];
				dp.surfaces[ ( int )s ].Set( pair.areaNum, pair.surfNum );
			}
			dp.fallbackSurfaces.SetNum( ( int )ddp.numFallback );
			for( uint32_t s = 0; s < ddp.numFallback; ++s )
			{
				const bprocAreaSurfPair_t& pair = diskDeclFallbacks[ ddp.firstFallback + s ];
				dp.fallbackSurfaces[ ( int )s ].Set( pair.areaNum, pair.surfNum );
			}
		}
	}

	mapName      = ( inMapName != NULL ) ? inMapName : "";
	mapTimeStamp = inMapTimeStamp;
	return true;
}

/*
===============================================================================
	R_ProcVerifyBinary_f (`procVerifyBinary`)
===============================================================================
*/
void R_ProcVerifyBinary_f( const idCmdArgs& args )
{
	( void )args;

	idRenderWorldLocal* primary = tr.primaryWorld;
	if( primary == NULL || primary->localModels.Num() == 0 )
	{
		common->Printf( "procVerifyBinary: FAIL (no map loaded in tr.primaryWorld)\n" );
		return;
	}

	common->Printf( "=== procVerifyBinary (WP-BC2 / UBC1 BPRC v%u) ===\n", ( unsigned int )BPRC_UBC_FORMAT_VERSION );

	int failures = 0;
	auto report = [&]( const char* label, bool ok, const char* detail = NULL )
	{
		if( ok )
		{
			common->Printf( "  [PASS] %s\n", label );
		}
		else
		{
			failures++;
			common->Printf( "  [FAIL] %s%s%s\n", label, ( detail != NULL && detail[ 0 ] != '\0' ) ? ": " : "", detail ? detail : "" );
		}
	};

	// 1. Serialize primaryWorld to UBC1 'BPRC' v2 in memory
	procCookedWorld_t worldView;
	BuildWorldViewFromRenderWorld( primary, worldView );

	int totalSurfaces = 0;
	for( int i = 0; i < primary->localModels.Num(); ++i )
	{
		totalSurfaces += primary->localModels[ i ]->NumSurfaces();
	}

	idFile_Memory serializedMem( "procVerifyBinary.bproc" );
	idStr serErr;
	const bool serOk = WriteUbcProcToMemory( &serializedMem, worldView, false, 0, 0, &serErr );
	report( "1. Serialize tr.primaryWorld to BPRC v2 in memory", serOk, serOk ? NULL : serErr.c_str() );
	if( !serOk || serializedMem.Length64() <= 0 || serializedMem.Length64() > ( int64 )INT_MAX )
	{
		common->Printf( "procVerifyBinary: FAIL (%d failures)\n", failures );
		return;
	}

	const size_t rawLen = ( size_t )serializedMem.Length64();
	std::vector<byte> baselineBuf( rawLen );
	std::memcpy( baselineBuf.data(), serializedMem.GetDataPtr(), rawLen );

	// 2. Zero-copy 64-B aligned reload into temporary idRenderWorldLocal (registerModels = false)
	scopedTempProcWorld_t tmp;
	bool recipeMismatch = false;
	bool wasZeroCopy = false;
	bool loadOk = false;
	unsigned int idFileAllocDelta = 0u;
	{
		byte* aligned = ( byte* )Mem_AllocAligned( rawLen, 64, TAG_IDFILE );
		if( aligned != NULL )
		{
			std::memcpy( aligned, baselineBuf.data(), rawLen );
			idFile_Memory verifyMem( "procVerifyBinary_reload.bproc" );
			verifyMem.SetData( reinterpret_cast<const char*>( aligned ), ( int )rawLen );
			verifyMem.TakeDataOwnership( 64 );

			const unsigned int beforeIdFile = Mem_GetTagAllocationCount( TAG_IDFILE );
			loadOk = tmp.world.LoadUbcProcFromFile( &verifyMem, "procVerifyBinary_reload.bproc",
													primary->mapName.c_str(), primary->mapTimeStamp,
													/*isCache=*/false, /*hasSource=*/false, /*registerModels=*/false,
													recipeMismatch, wasZeroCopy );
			const unsigned int afterIdFile = Mem_GetTagAllocationCount( TAG_IDFILE );
			idFileAllocDelta = afterIdFile - beforeIdFile;
		}
	}

	// Gate BC-MEM-1 check
	bool mem1Ok = loadOk && wasZeroCopy && ( idFileAllocDelta == 0u ) &&
				  ( tmp.world.bprocOwned != NULL ) &&
				  ( totalSurfaces == 0 || tmp.world.bprocOwned->triPool != NULL ) &&
				  ( tmp.world.bprocOwned->triPoolCount == totalSurfaces );
	idStr mem1Detail;
	if( !mem1Ok )
	{
		mem1Detail.Format( "loadOk=%d zeroCopy=%d idFileDelta=%u triPool=%p count=%d/%d",
						   loadOk ? 1 : 0, wasZeroCopy ? 1 : 0, idFileAllocDelta,
						   tmp.world.bprocOwned ? ( void* )tmp.world.bprocOwned->triPool : NULL,
						   tmp.world.bprocOwned ? tmp.world.bprocOwned->triPoolCount : -1,
						   totalSurfaces );
	}
	else
	{
		for( int m = 0; m < tmp.world.localModels.Num() && mem1Ok; ++m )
		{
			const idRenderModel* rm = tmp.world.localModels[ m ];
			for( int s = 0; s < rm->NumSurfaces(); ++s )
			{
				const srfTriangles_t* tri = rm->Surface( s )->geometry;
				if( tri != NULL && ( !tri->referencedVerts || !tri->referencedIndexes ) )
				{
					mem1Ok = false;
					mem1Detail.Format( "model[%d] surf[%d] missing referencedVerts/referencedIndexes", m, s );
					break;
				}
				if( tri != NULL )
				{
					if( ( tri->verts != NULL && ( reinterpret_cast<uintptr_t>( tri->verts ) & 15u ) != 0u ) ||
						( tri->indexes != NULL && ( reinterpret_cast<uintptr_t>( tri->indexes ) & 15u ) != 0u ) ||
						( tri->silIndexes != NULL && ( reinterpret_cast<uintptr_t>( tri->silIndexes ) & 15u ) != 0u ) ||
						( tri->mocIndexes != NULL && ( reinterpret_cast<uintptr_t>( tri->mocIndexes ) & 15u ) != 0u ) )
					{
						mem1Ok = false;
						mem1Detail.Format( "model[%d] surf[%d] bulk slice not 16-byte aligned", m, s );
						break;
					}
				}
			}
		}
	}
	report( "2. Gate BC-MEM-1 zero-copy reload & single triPool", mem1Ok, mem1Ok ? NULL : mem1Detail.c_str() );

	// 3. Bit-for-bit world comparison
	if( loadOk )
	{
		if( tmp.world.numPortalAreas == 0 )
		{
			tmp.world.ClearWorld();
		}
		bool cmpOk = true;
		idStr diff;

		auto failCmp = [&]( const char* fmt, ... )
		{
			if( !cmpOk )
			{
				return;
			}
			cmpOk = false;
			char buf[ 512 ];
			va_list va;
			va_start( va, fmt );
			idStr::vsnPrintf( buf, sizeof( buf ), fmt, va );
			va_end( va );
			buf[ sizeof( buf ) - 1 ] = '\0';
			diff = buf;
		};

		// Models & surfaces
		if( tmp.world.localModels.Num() != primary->localModels.Num() )
		{
			failCmp( "localModels count %d vs %d", tmp.world.localModels.Num(), primary->localModels.Num() );
		}
		for( int mi = 0; cmpOk && mi < primary->localModels.Num(); ++mi )
		{
			const idRenderModel* a = primary->localModels[ mi ];
			const idRenderModel* b = tmp.world.localModels[ mi ];
			if( idStr::Cmp( a->Name(), b->Name() ) != 0 )
			{
				failCmp( "model[%d] name '%s' vs '%s'", mi, a->Name(), b->Name() );
				break;
			}
			const idBounds ba = a->Bounds( NULL );
			const idBounds bb = b->Bounds( NULL );
			if( std::memcmp( &ba, &bb, sizeof( idBounds ) ) != 0 )
			{
				failCmp( "model[%d] '%s' bounds mismatch", mi, a->Name() );
				break;
			}
			if( a->IsStaticWorldModel() != b->IsStaticWorldModel() ||
				a->ModelHasDrawingSurfaces() != b->ModelHasDrawingSurfaces() ||
				a->ModelHasInteractingSurfaces() != b->ModelHasInteractingSurfaces() ||
				a->ModelHasShadowCastingSurfaces() != b->ModelHasShadowCastingSurfaces() ||
				a->ModelHasOccluderSurfaces() != b->ModelHasOccluderSurfaces() ||
				a->ModelHasShadowProxySurfaces() != b->ModelHasShadowProxySurfaces() )
			{
				failCmp( "model[%d] '%s' flags mismatch", mi, a->Name() );
				break;
			}
			if( a->NumSurfaces() != b->NumSurfaces() )
			{
				failCmp( "model[%d] '%s' numSurfaces %d vs %d", mi, a->Name(), a->NumSurfaces(), b->NumSurfaces() );
				break;
			}
			for( int si = 0; cmpOk && si < a->NumSurfaces(); ++si )
			{
				const modelSurface_t* sa = a->Surface( si );
				const modelSurface_t* sb = b->Surface( si );
				if( sa->id != sb->id )
				{
					failCmp( "model[%d] surf[%d] id %d vs %d", mi, si, sa->id, sb->id );
					break;
				}
				const char* mna = ( sa->shader != NULL ) ? sa->shader->GetName() : "";
				const char* mnb = ( sb->shader != NULL ) ? sb->shader->GetName() : "";
				if( idStr::Cmp( mna, mnb ) != 0 )
				{
					failCmp( "model[%d] surf[%d] shader '%s' vs '%s'", mi, si, mna, mnb );
					break;
				}
				const srfTriangles_t* ta = sa->geometry;
				const srfTriangles_t* tb = sb->geometry;
				if( ( ta == NULL ) != ( tb == NULL ) )
				{
					failCmp( "model[%d] surf[%d] geometry NULL mismatch", mi, si );
					break;
				}
				if( ta == NULL )
				{
					continue;
				}
				if( std::memcmp( &ta->bounds, &tb->bounds, sizeof( idBounds ) ) != 0 ||
					ta->generateNormals != tb->generateNormals ||
					ta->tangentsCalculated != tb->tangentsCalculated ||
					ta->perfectHull != tb->perfectHull ||
					ta->isAutoChunked != tb->isAutoChunked ||
					ta->numVerts != tb->numVerts ||
					ta->numIndexes != tb->numIndexes ||
					ta->numMirroredVerts != tb->numMirroredVerts ||
					ta->numDupVerts != tb->numDupVerts )
				{
					failCmp( "model[%d] surf[%d] geometry header mismatch", mi, si );
					break;
				}
				if( ta->numVerts > 0 && std::memcmp( ta->verts, tb->verts, ( size_t )ta->numVerts * sizeof( idDrawVert ) ) != 0 )
				{
					failCmp( "model[%d] surf[%d] verts[] mismatch", mi, si );
					break;
				}
				if( ta->numIndexes > 0 && std::memcmp( ta->indexes, tb->indexes, ( size_t )ta->numIndexes * sizeof( triIndex_t ) ) != 0 )
				{
					failCmp( "model[%d] surf[%d] indexes[] mismatch", mi, si );
					break;
				}
				if( ( ta->silIndexes != NULL && ta->numIndexes > 0 ) != ( tb->silIndexes != NULL && tb->numIndexes > 0 ) ||
					( ta->silIndexes != NULL && ta->numIndexes > 0 &&
					  std::memcmp( ta->silIndexes, tb->silIndexes, ( size_t )ta->numIndexes * sizeof( triIndex_t ) ) != 0 ) )
				{
					failCmp( "model[%d] surf[%d] silIndexes[] mismatch", mi, si );
					break;
				}
				const bool hasMocA = ( ta->mocVerts != NULL && ta->mocIndexes != NULL && ta->numVerts > 0 && ta->numIndexes > 0 );
				const bool hasMocB = ( tb->mocVerts != NULL && tb->mocIndexes != NULL && tb->numVerts > 0 && tb->numIndexes > 0 );
				if( hasMocA != hasMocB ||
					( hasMocA && ( std::memcmp( ta->mocVerts, tb->mocVerts, ( size_t )ta->numVerts * sizeof( idVec4 ) ) != 0 ||
								   std::memcmp( ta->mocIndexes, tb->mocIndexes, ( size_t )ta->numIndexes * sizeof( unsigned int ) ) != 0 ) ) )
				{
					failCmp( "model[%d] surf[%d] MOC verts/indexes mismatch", mi, si );
					break;
				}
				if( ta->numMirroredVerts > 0 &&
					std::memcmp( ta->mirroredVerts, tb->mirroredVerts, ( size_t )ta->numMirroredVerts * sizeof( int ) ) != 0 )
				{
					failCmp( "model[%d] surf[%d] mirroredVerts[] mismatch", mi, si );
					break;
				}
				if( ta->numDupVerts > 0 &&
					std::memcmp( ta->dupVerts, tb->dupVerts, ( size_t )ta->numDupVerts * 2u * sizeof( int ) ) != 0 )
				{
					failCmp( "model[%d] surf[%d] dupVerts[] mismatch", mi, si );
					break;
				}
				if( ( ta->dominantTris != NULL && ta->numVerts > 0 ) != ( tb->dominantTris != NULL && tb->numVerts > 0 ) ||
					( ta->dominantTris != NULL && ta->numVerts > 0 &&
					  std::memcmp( ta->dominantTris, tb->dominantTris, ( size_t )ta->numVerts * sizeof( dominantTri_t ) ) != 0 ) )
				{
					failCmp( "model[%d] surf[%d] dominantTris[] mismatch", mi, si );
					break;
				}
			}
		}

		// areaChunks & area->globalBounds
		if( cmpOk && tmp.world.areaChunks.Num() != primary->areaChunks.Num() )
		{
			failCmp( "areaChunks count %d vs %d", tmp.world.areaChunks.Num(), primary->areaChunks.Num() );
		}
		for( int a = 0; cmpOk && a < primary->areaChunks.Num(); ++a )
		{
			const areaChunk_t& ca = primary->areaChunks[ a ];
			const areaChunk_t& cb = tmp.world.areaChunks[ a ];
			if( ca.valid != cb.valid ||
				( ca.valid && ( std::memcmp( &ca.origin, &cb.origin, sizeof( idVec3 ) ) != 0 ||
								std::memcmp( &ca.absBounds, &cb.absBounds, sizeof( idBounds ) ) != 0 ) ) )
			{
				failCmp( "areaChunks[%d] mismatch", a );
				break;
			}
		}
		for( int a = 0; cmpOk && a < tmp.world.numPortalAreas; ++a )
		{
			if( a < tmp.world.areaChunks.Num() && tmp.world.areaChunks[ a ].valid )
			{
				idRenderMatrix areaModelMatrix;
				idRenderMatrix::CreateFromOriginAxis( vec3_origin, mat3_identity, areaModelMatrix );
				idRenderMatrix areaInverseBaseModelProject;
				idRenderMatrix::OffsetScaleForBounds( areaModelMatrix, tmp.world.areaChunks[ a ].absBounds, areaInverseBaseModelProject );
				idRenderMatrix::ProjectedBounds( tmp.world.portalAreas[ a ].globalBounds, areaInverseBaseModelProject, bounds_unitCube, false );
				if( std::memcmp( &tmp.world.portalAreas[ a ].globalBounds, &primary->portalAreas[ a ].globalBounds, sizeof( idBounds ) ) != 0 )
				{
					failCmp( "portalAreas[%d].globalBounds mismatch", a );
					break;
				}
			}
		}

		// areaNodes
		if( cmpOk && tmp.world.numAreaNodes != primary->numAreaNodes )
		{
			failCmp( "numAreaNodes %d vs %d", tmp.world.numAreaNodes, primary->numAreaNodes );
		}
		for( int i = 0; cmpOk && i < primary->numAreaNodes; ++i )
		{
			if( std::memcmp( &primary->areaNodes[ i ].plane, &tmp.world.areaNodes[ i ].plane, sizeof( idPlane ) ) != 0 ||
				primary->areaNodes[ i ].children[ 0 ] != tmp.world.areaNodes[ i ].children[ 0 ] ||
				primary->areaNodes[ i ].children[ 1 ] != tmp.world.areaNodes[ i ].children[ 1 ] )
			{
				failCmp( "areaNodes[%d] mismatch", i );
				break;
			}
		}

		// doublePortals & per-area portalAreas[a].portals linked-list order
		if( cmpOk && ( tmp.world.numPortalAreas != primary->numPortalAreas ||
					   tmp.world.numInterAreaPortals != primary->numInterAreaPortals ) )
		{
			failCmp( "portal counts (%d,%d) vs (%d,%d)",
					 tmp.world.numPortalAreas, tmp.world.numInterAreaPortals,
					 primary->numPortalAreas, primary->numInterAreaPortals );
		}
		for( int a = 0; cmpOk && a < primary->numPortalAreas; ++a )
		{
			const portal_t* pa = primary->portalAreas[ a ].portals;
			const portal_t* pb = tmp.world.portalAreas[ a ].portals;
			int pIdx = 0;
			while( pa != NULL && pb != NULL )
			{
				if( pa->intoArea != pb->intoArea ||
					std::memcmp( &pa->plane, &pb->plane, sizeof( idPlane ) ) != 0 ||
					pa->w->GetNumPoints() != pb->w->GetNumPoints() )
				{
					failCmp( "portalAreas[%d].portals[%d] mismatch", a, pIdx );
					break;
				}
				for( int j = 0; j < pa->w->GetNumPoints(); ++j )
				{
					if( std::memcmp( ( *pa->w )[ j ].ToFloatPtr(), ( *pb->w )[ j ].ToFloatPtr(), 3 * sizeof( float ) ) != 0 )
					{
						failCmp( "portalAreas[%d].portals[%d] winding point %d mismatch", a, pIdx, j );
						break;
					}
				}
				pa = pa->next;
				pb = pb->next;
				pIdx++;
			}
			if( cmpOk && ( pa != NULL || pb != NULL ) )
			{
				failCmp( "portalAreas[%d].portals list length mismatch", a );
			}
		}

		// emissivePanels
		if( cmpOk && tmp.world.emissivePanels.Num() != primary->emissivePanels.Num() )
		{
			failCmp( "emissivePanels count %d vs %d", tmp.world.emissivePanels.Num(), primary->emissivePanels.Num() );
		}
		for( int i = 0; cmpOk && i < primary->emissivePanels.Num(); ++i )
		{
			const emissivePanel_t& a = primary->emissivePanels[ i ];
			const emissivePanel_t& b = tmp.world.emissivePanels[ i ];
			if( a.name != b.name || a.geometryCRC != b.geometryCRC || a.surfaces.Num() != b.surfaces.Num() )
			{
				failCmp( "emissivePanels[%d] mismatch", i );
				break;
			}
			for( int s = 0; s < a.surfaces.Num(); ++s )
			{
				if( a.surfaces[ s ] != b.surfaces[ s ] )
				{
					failCmp( "emissivePanels[%d].surfaces[%d] mismatch", i, s );
					break;
				}
			}
		}

		// decalProjs
		if( cmpOk && tmp.world.decalProjs.Num() != primary->decalProjs.Num() )
		{
			failCmp( "decalProjs count %d vs %d", tmp.world.decalProjs.Num(), primary->decalProjs.Num() );
		}
		for( int i = 0; cmpOk && i < primary->decalProjs.Num(); ++i )
		{
			const decalProj_t& a = primary->decalProjs[ i ];
			const decalProj_t& b = tmp.world.decalProjs[ i ];
			if( a.name != b.name || a.materialName != b.materialName ||
				std::memcmp( &a.sPlane, &b.sPlane, sizeof( idVec4 ) ) != 0 ||
				std::memcmp( &a.tPlane, &b.tPlane, sizeof( idVec4 ) ) != 0 ||
				std::memcmp( &a.farFadePlane, &b.farFadePlane, sizeof( idVec4 ) ) != 0 ||
				std::memcmp( &a.projNormal, &b.projNormal, sizeof( idVec3 ) ) != 0 ||
				std::memcmp( &a.invFadeDepth, &b.invFadeDepth, sizeof( float ) ) != 0 ||
				std::memcmp( &a.heightSharpness, &b.heightSharpness, sizeof( float ) ) != 0 ||
				std::memcmp( &a.opacity, &b.opacity, sizeof( float ) ) != 0 ||
				a.decalMode != b.decalMode ||
				a.surfaces.Num() != b.surfaces.Num() ||
				a.fallbackSurfaces.Num() != b.fallbackSurfaces.Num() )
			{
				failCmp( "decalProjs[%d] mismatch", i );
				break;
			}
			for( int s = 0; s < a.surfaces.Num(); ++s )
			{
				if( a.surfaces[ s ] != b.surfaces[ s ] )
				{
					failCmp( "decalProjs[%d].surfaces[%d] mismatch", i, s );
					break;
				}
			}
			for( int s = 0; s < a.fallbackSurfaces.Num(); ++s )
			{
				if( a.fallbackSurfaces[ s ] != b.fallbackSurfaces[ s ] )
				{
					failCmp( "decalProjs[%d].fallbackSurfaces[%d] mismatch", i, s );
					break;
				}
			}
		}

		// GetMapCompileId() & CONTENT_DIGEST_RENDER_WORLD
		const uint64 idA = primary->GetMapCompileId();
		const uint64 idB = tmp.world.GetMapCompileId();
		if( cmpOk && idA != idB )
		{
			failCmp( "GetMapCompileId 0x%016llx vs 0x%016llx", ( unsigned long long )idA, ( unsigned long long )idB );
		}
		const uint32 digA = ComputeRenderWorldDigest( primary );
		const uint32 digB = ComputeRenderWorldDigest( &tmp.world );
		if( cmpOk && digA != digB )
		{
			failCmp( "CONTENT_DIGEST_RENDER_WORLD 0x%08x vs 0x%08x", ( unsigned int )digA, ( unsigned int )digB );
		}

		report( "3. Bit-for-bit round-trip (models, surfs, portals, nodes, panels, decals, compileId, digest, globalBounds)",
				cmpOk, cmpOk ? NULL : diff.c_str() );
	}

	// 4. O(1) 'NODE' seek parity
	{
		idFile_Memory memNodes( "procVerify_nodes", reinterpret_cast<const char*>( baselineBuf.data() ), ( int )baselineBuf.size() );
		memNodes.MakeReadOnly();
		idList<bprocDiskNode_t> seekNodes;
		idStr nodeErr;
		bool seekOk = ReadUbcProcNodesOnly( &memNodes, seekNodes, &nodeErr );
		if( seekOk && seekNodes.Num() != primary->numAreaNodes )
		{
			seekOk = false;
			nodeErr.Format( "node count %d vs %d", seekNodes.Num(), primary->numAreaNodes );
		}
		for( int i = 0; seekOk && i < primary->numAreaNodes; ++i )
		{
			if( std::memcmp( seekNodes[ i ].plane, primary->areaNodes[ i ].plane.ToFloatPtr(), 4 * sizeof( float ) ) != 0 ||
				seekNodes[ i ].children[ 0 ] != primary->areaNodes[ i ].children[ 0 ] ||
				seekNodes[ i ].children[ 1 ] != primary->areaNodes[ i ].children[ 1 ] )
			{
				seekOk = false;
				nodeErr.Format( "node[%d] mismatch", i );
				break;
			}
		}
		report( "4. O(1) 'NODE' seek (ReadUbcProcNodesOnly) bit-exact match", seekOk, seekOk ? NULL : nodeErr.c_str() );
	}

	// 5. Cook Recipe CRC invalidation check
	{
		const char* sampleMat = "_default";
		const bool curSil = r_useSilRemap.GetBool();
		const bool curTan = r_areaTangents.GetBool();
		const uint64_t hBase     = Proc_ComputeCookRecipeHash64( &sampleMat, 1u, curSil, curTan );
		const uint64_t hFlipSil  = Proc_ComputeCookRecipeHash64( &sampleMat, 1u, !curSil, curTan );
		const uint64_t hFlipTan  = Proc_ComputeCookRecipeHash64( &sampleMat, 1u, curSil, !curTan );
		bool recipeOk = ( hBase != hFlipSil ) && ( hBase != hFlipTan ) && ( hFlipSil != hFlipTan );

		// Also verify cache-path rejection (isCache=true, hasSource=true) vs sourceless warning fallback
		std::vector<byte> badRecipe = baselineBuf;
		ubcSectionEntry_t headSec;
		if( recipeOk && FindRawBprocSection( badRecipe, BPRC_SEC_HEAD, headSec ) )
		{
			bprocHead_t h;
			std::memcpy( &h, badRecipe.data() + ( size_t )headSec.offset, sizeof( h ) );
			h.cookRecipeHash64 ^= 0x1ULL;
			std::memcpy( badRecipe.data() + ( size_t )headSec.offset, &h, sizeof( h ) );
			RecomputeBprocCRCs( badRecipe );

			scopedTempProcWorld_t wCache;
			idFile_Memory m1( "recipe_cache", reinterpret_cast<const char*>( badRecipe.data() ), ( int )badRecipe.size() );
			m1.MakeReadOnly();
			bool mm = false, zc = false;
			const bool cacheLoaded = wCache.world.LoadUbcProcFromFile( &m1, "recipe_cache", "maps/_t", 0, true, true, false, mm, zc );
			if( cacheLoaded || !mm )
			{
				recipeOk = false;
			}

			scopedTempProcWorld_t wSourceless;
			idFile_Memory m2( "recipe_sourceless", reinterpret_cast<const char*>( badRecipe.data() ), ( int )badRecipe.size() );
			m2.MakeReadOnly();
			bool mm2 = false, zc2 = false;
			const bool sourcelessLoaded = wSourceless.world.LoadUbcProcFromFile( &m2, "recipe_sourceless", "maps/_t", 0, false, false, false, mm2, zc2 );
			if( !sourcelessLoaded || mm2 )
			{
				recipeOk = false;
			}
		}
		report( "5. Cook recipe hash sensitivity & cache-vs-sourceless invalidation", recipeOk );
	}

	// 6. Malformed-buffer fuzz suite (>= 18 cases; 24 distinct corruptions)
	{
		std::vector<byte> synthFull;
		const bool synthBuilt = BuildSyntheticBprocBuffer( synthFull, true, true, false, 3 );
		const bool synthValid = synthBuilt && TryLoadFuzzBuffer( synthFull );

		int fuzzPassed = 0;
		int fuzzTotal = 0;
		idStr firstFuzzFail;

		auto runFuzz = [&]( const char* caseName, const std::vector<byte>& badBuf )
		{
			fuzzTotal++;
			if( !TryLoadFuzzBuffer( badBuf ) )
			{
				fuzzPassed++;
			}
			else if( firstFuzzFail.IsEmpty() )
			{
				firstFuzzFail.Format( "case '%s' was unexpectedly accepted", caseName );
			}
		};

		if( synthValid )
		{
			// F01: Truncated header (32 bytes)
			{
				std::vector<byte> b( synthFull.begin(), synthFull.begin() + 32 );
				runFuzz( "truncated_header_32B", b );
			}
			// F02: Bad magic
			{
				std::vector<byte> b = synthFull;
				b[ 3 ] = '0';
				runFuzz( "bad_magic", b );
			}
			// F03: Wrong version (v1) with valid CRCs
			{
				std::vector<byte> b = synthFull;
				ubcHeader_t h;
				std::memcpy( &h, b.data(), sizeof( h ) );
				h.formatVersion = 1u;
				std::memcpy( b.data(), &h, sizeof( h ) );
				RecomputeBprocCRCs( b );
				runFuzz( "wrong_version_v1", b );
			}
			// F04: Bad section CRC (flip byte in HEAD without recomputing)
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_HEAD, sec ) )
				{
					b[ ( size_t )sec.offset ] ^= 0xFFu;
				}
				runFuzz( "bad_section_crc", b );
			}
			// F05: Non-zero ubcHeader_t::reserved
			{
				std::vector<byte> b = synthFull;
				ubcHeader_t h;
				std::memcpy( &h, b.data(), sizeof( h ) );
				h.reserved = 1u;
				std::memcpy( b.data(), &h, sizeof( h ) );
				RecomputeBprocCRCs( b );
				runFuzz( "nonzero_hdr_reserved", b );
			}
			// F06: Pre-reserved WP-SL5 'SHRL' with UBC_SEC_FLAG_REQUIRED (MUST reject!)
			{
				std::vector<byte> b;
				BuildSyntheticBprocBuffer( b, false, false, /*includeExtraRequiredShrl=*/true, 1 );
				runFuzz( "required_SHRL_WP_SL5", b );
				// Also verify ReadUbcProcNodesOnly rejects REQUIRED 'SHRL'!
				fuzzTotal++;
				idFile_Memory mf( "fuzz_shrl_nodes", reinterpret_cast<const char*>( b.data() ), ( int )b.size() );
				mf.MakeReadOnly();
				idList<bprocDiskNode_t> tmpNodes;
				if( !ReadUbcProcNodesOnly( &mf, tmpNodes ) )
				{
					fuzzPassed++;
				}
				else if( firstFuzzFail.IsEmpty() )
				{
					firstFuzzFail = "ReadUbcProcNodesOnly accepted REQUIRED SHRL";
				}
			}
			// F07: Non-zero bprocHead_t::reserved
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_HEAD, sec ) )
				{
					bprocHead_t h;
					std::memcpy( &h, b.data() + ( size_t )sec.offset, sizeof( h ) );
					h.reserved = 0xDEADBEEFu;
					std::memcpy( b.data() + ( size_t )sec.offset, &h, sizeof( h ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "nonzero_bprocHead_reserved", b );
			}
			// F08: Bad sizeofTriIndex (4 != sizeof(triIndex_t))
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_HEAD, sec ) )
				{
					bprocHead_t h;
					std::memcpy( &h, b.data() + ( size_t )sec.offset, sizeof( h ) );
					h.sizeofTriIndex = 4u;
					std::memcpy( b.data() + ( size_t )sec.offset, &h, sizeof( h ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "bad_sizeofTriIndex", b );
			}
			// F09: OOB STRT nameOffset
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_MODL, sec ) )
				{
					bprocDiskModel_t m;
					std::memcpy( &m, b.data() + ( size_t )sec.offset, sizeof( m ) );
					m.nameOffset = 99999u;
					std::memcpy( b.data() + ( size_t )sec.offset, &m, sizeof( m ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "oob_strt_ref", b );
			}
			// F10: Embedded NUL inside STRT string
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_STRT, sec ) )
				{
					b[ ( size_t )sec.offset + 2u ] = 0u;
					RecomputeBprocCRCs( b );
				}
				runFuzz( "embedded_nul_strt", b );
			}
			// F11: OOB MATS index in SURF
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_SURF, sec ) )
				{
					bprocDiskSurface_t s;
					std::memcpy( &s, b.data() + ( size_t )sec.offset, sizeof( s ) );
					s.materialIdx = 99;
					std::memcpy( b.data() + ( size_t )sec.offset, &s, sizeof( s ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "oob_mats_idx", b );
			}
			// F12: Non-contiguous MODL firstSurf
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_MODL, sec ) )
				{
					bprocDiskModel_t m;
					std::memcpy( &m, b.data() + ( size_t )sec.offset, sizeof( m ) );
					m.firstSurf = 1u;
					std::memcpy( b.data() + ( size_t )sec.offset, &m, sizeof( m ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "non_contiguous_modl", b );
			}
			// F13: Non-contiguous SURF firstVert
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_SURF, sec ) )
				{
					bprocDiskSurface_t s;
					std::memcpy( &s, b.data() + ( size_t )sec.offset, sizeof( s ) );
					s.firstVert = 1u;
					s.numVerts  = 2u;
					std::memcpy( b.data() + ( size_t )sec.offset, &s, sizeof( s ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "non_contiguous_surf", b );
			}
			// F14: OOB indexes[]
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_INDX, sec ) )
				{
					triIndex_t bad = 999u;
					std::memcpy( b.data() + ( size_t )sec.offset + sizeof( bprocIndxHead_t ), &bad, sizeof( bad ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "oob_indexes", b );
			}
			// F15: OOB silIndexes[]
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_INDX, sec ) )
				{
					bprocIndxHead_t ih;
					std::memcpy( &ih, b.data() + ( size_t )sec.offset, sizeof( ih ) );
					triIndex_t bad = 999u;
					std::memcpy( b.data() + ( size_t )sec.offset + ih.silByteOffset, &bad, sizeof( bad ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "oob_silIndexes", b );
			}
			// F16: OOB mocIndexes[]
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_MOCG, sec ) )
				{
					bprocMocHead_t mh;
					std::memcpy( &mh, b.data() + ( size_t )sec.offset, sizeof( mh ) );
					uint32_t bad = 999u;
					std::memcpy( b.data() + ( size_t )sec.offset + mh.mocIdxByteOffset, &bad, sizeof( bad ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "oob_mocIndexes", b );
			}
			// F17: OOB dominantTris[]
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_AUXV, sec ) )
				{
					dominantTri_t dt;
					std::memcpy( &dt, b.data() + ( size_t )sec.offset + sizeof( bprocAuxvHead_t ), sizeof( dt ) );
					dt.v2 = 999u;
					std::memcpy( b.data() + ( size_t )sec.offset + sizeof( bprocAuxvHead_t ), &dt, sizeof( dt ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "oob_dominantTris", b );
			}
			// F18: OOB mirroredVerts[]
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_AUXV, sec ) )
				{
					bprocAuxvHead_t ah;
					std::memcpy( &ah, b.data() + ( size_t )sec.offset, sizeof( ah ) );
					const size_t mirOff = ( size_t )sec.offset + sizeof( bprocAuxvHead_t ) + ( size_t )ah.totalDomTris * sizeof( dominantTri_t );
					int32_t bad = 999;
					std::memcpy( b.data() + mirOff, &bad, sizeof( bad ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "oob_mirroredVerts", b );
			}
			// F19: OOB dupVerts[]
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_AUXV, sec ) )
				{
					bprocAuxvHead_t ah;
					std::memcpy( &ah, b.data() + ( size_t )sec.offset, sizeof( ah ) );
					const size_t dupOff = ( size_t )sec.offset + sizeof( bprocAuxvHead_t ) +
										  ( size_t )ah.totalDomTris * sizeof( dominantTri_t ) +
										  ( size_t )ah.totalMirrored * sizeof( int32_t );
					int32_t bad = -5;
					std::memcpy( b.data() + dupOff, &bad, sizeof( bad ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "oob_dupVerts", b );
			}
			// F20: Cyclic NODE tree (1 -> 2 -> 1) — test BOTH LoadUbcProcFromFile & ReadUbcProcNodesOnly
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_NODE, sec ) )
				{
					bprocDiskNode_t n2;
					std::memcpy( &n2, b.data() + ( size_t )sec.offset + 2u * sizeof( bprocDiskNode_t ), sizeof( n2 ) );
					n2.children[ 0 ] = 1; // cycle: 0 -> 1 -> 2 -> 1
					std::memcpy( b.data() + ( size_t )sec.offset + 2u * sizeof( bprocDiskNode_t ), &n2, sizeof( n2 ) );
					RecomputeBprocCompileIdAndCRCs( b );
				}
				runFuzz( "cyclic_node_tree", b );
				fuzzTotal++;
				idFile_Memory mf( "fuzz_cyclic_nodes", reinterpret_cast<const char*>( b.data() ), ( int )b.size() );
				mf.MakeReadOnly();
				idList<bprocDiskNode_t> tmpNodes;
				if( !ReadUbcProcNodesOnly( &mf, tmpNodes ) )
				{
					fuzzPassed++;
				}
				else if( firstFuzzFail.IsEmpty() )
				{
					firstFuzzFail = "ReadUbcProcNodesOnly accepted cyclic NODE tree";
				}
			}
			// F21: NODE tree depth > 512 (chain of 514 nodes -> depth 513) — test BOTH LoadUbcProcFromFile & ReadUbcProcNodesOnly
			{
				std::vector<byte> b;
				BuildSyntheticBprocBuffer( b, false, false, false, 514 );
				runFuzz( "depth_gt_512_node_tree", b );
				fuzzTotal++;
				idFile_Memory mf( "fuzz_deep_nodes", reinterpret_cast<const char*>( b.data() ), ( int )b.size() );
				mf.MakeReadOnly();
				idList<bprocDiskNode_t> tmpNodes;
				if( !ReadUbcProcNodesOnly( &mf, tmpNodes ) )
				{
					fuzzPassed++;
				}
				else if( firstFuzzFail.IsEmpty() )
				{
					firstFuzzFail = "ReadUbcProcNodesOnly accepted depth > 512 NODE tree";
				}
			}
			// F22: OOB PORT area
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_PORT, sec ) )
				{
					bprocDiskPortal_t p;
					std::memcpy( &p, b.data() + ( size_t )sec.offset + sizeof( bprocPortalHead_t ), sizeof( p ) );
					p.area1 = 99;
					std::memcpy( b.data() + ( size_t )sec.offset + sizeof( bprocPortalHead_t ), &p, sizeof( p ) );
					RecomputeBprocCompileIdAndCRCs( b );
				}
				runFuzz( "oob_port_area", b );
			}
			// F23: OOB EMIS firstSurf
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_EMIS, sec ) )
				{
					bprocDiskEmissivePanel_t ep;
					std::memcpy( &ep, b.data() + ( size_t )sec.offset + sizeof( bprocEmisHead_t ), sizeof( ep ) );
					ep.numSurfs = 99u;
					std::memcpy( b.data() + ( size_t )sec.offset + sizeof( bprocEmisHead_t ), &ep, sizeof( ep ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "oob_emis_slice", b );
			}
			// F24: OOB DECL numFallback
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_DECL, sec ) )
				{
					bprocDiskDecalProj_t dp;
					std::memcpy( &dp, b.data() + ( size_t )sec.offset + sizeof( bprocDeclHead_t ), sizeof( dp ) );
					dp.numFallback = 99u;
					std::memcpy( b.data() + ( size_t )sec.offset + sizeof( bprocDeclHead_t ), &dp, sizeof( dp ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "oob_decl_slice", b );
			}
			// F25: Diamond-DAG NODE tree (node[0].children = {1, 1}) — test BOTH LoadUbcProcFromFile & ReadUbcProcNodesOnly
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_NODE, sec ) )
				{
					bprocDiskNode_t n0;
					std::memcpy( &n0, b.data() + ( size_t )sec.offset, sizeof( n0 ) );
					n0.children[ 0 ] = 1;
					n0.children[ 1 ] = 1;
					std::memcpy( b.data() + ( size_t )sec.offset, &n0, sizeof( n0 ) );
					RecomputeBprocCompileIdAndCRCs( b );
				}
				runFuzz( "diamond_dag_node_tree", b );
				fuzzTotal++;
				idFile_Memory mf( "fuzz_diamond_nodes", reinterpret_cast<const char*>( b.data() ), ( int )b.size() );
				mf.MakeReadOnly();
				idList<bprocDiskNode_t> tmpNodes;
				if( !ReadUbcProcNodesOnly( &mf, tmpNodes ) )
				{
					fuzzPassed++;
				}
				else if( firstFuzzFail.IsEmpty() )
				{
					firstFuzzFail = "ReadUbcProcNodesOnly accepted diamond-DAG NODE tree";
				}
			}
			// F26: Non-zero alignment padding in INDX
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_INDX, sec ) )
				{
					triIndex_t badPad = 1u;
					std::memcpy( b.data() + ( size_t )sec.offset + sizeof( bprocIndxHead_t ) + 3u * sizeof( triIndex_t ), &badPad, sizeof( badPad ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "nonzero_indx_align_pad", b );
			}
			// F27: materialIdx == -1 in SURF
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_SURF, sec ) )
				{
					bprocDiskSurface_t s;
					std::memcpy( &s, b.data() + ( size_t )sec.offset, sizeof( s ) );
					s.materialIdx = -1;
					std::memcpy( b.data() + ( size_t )sec.offset, &s, sizeof( s ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "null_material_idx", b );
			}
			// F28: Missing WORLD_AREA coverage (_area1 demoted to non-world)
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_MODL, sec ) )
				{
					bprocDiskModel_t m1;
					std::memcpy( &m1, b.data() + ( size_t )sec.offset + sizeof( bprocDiskModel_t ), sizeof( m1 ) );
					m1.areaNum = -1;
					m1.flags &= ~( BPRC_MODEL_FLAG_WORLD_AREA | BPRC_MODEL_FLAG_IS_STATIC_WORLD );
					std::memcpy( b.data() + ( size_t )sec.offset + sizeof( bprocDiskModel_t ), &m1, sizeof( m1 ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "missing_world_area_coverage", b );
			}
			// F29: WORLD_AREA without IS_STATIC_WORLD flag
			{
				std::vector<byte> b = synthFull;
				ubcSectionEntry_t sec;
				if( FindRawBprocSection( b, BPRC_SEC_MODL, sec ) )
				{
					bprocDiskModel_t m0;
					std::memcpy( &m0, b.data() + ( size_t )sec.offset, sizeof( m0 ) );
					m0.flags &= ~BPRC_MODEL_FLAG_IS_STATIC_WORLD;
					std::memcpy( b.data() + ( size_t )sec.offset, &m0, sizeof( m0 ) );
					RecomputeBprocCRCs( b );
				}
				runFuzz( "world_area_not_static_world", b );
			}
		}

		const bool fuzzOk = synthValid && ( fuzzPassed == fuzzTotal ) && ( fuzzTotal >= 18 );
		idStr fuzzDetail;
		if( !fuzzOk )
		{
			fuzzDetail.Format( "synthValid=%d passed=%d/%d %s", synthValid ? 1 : 0, fuzzPassed, fuzzTotal, firstFuzzFail.c_str() );
		}
		report( va( "6. Malformed-buffer fuzz suite (%d/%d rejected cleanly)", fuzzPassed, fuzzTotal ),
				fuzzOk, fuzzOk ? NULL : fuzzDetail.c_str() );
	}

	if( failures == 0 )
	{
		common->Printf( "procVerifyBinary: PASS\n" );
	}
	else
	{
		common->Printf( "procVerifyBinary: FAIL (%d failures)\n", failures );
	}
}

/*
===============================================================================
	R_ProcDumpText_f (`procDumpText <inPath> [outPath]`)
===============================================================================
*/
void R_ProcDumpText_f( const idCmdArgs& args )
{
	if( args.Argc() < 2 )
	{
		common->Printf( "usage: procDumpText <inPath> [outPath]\n" );
		return;
	}

	const char* inPath  = args.Argv( 1 );
	const char* outPath = ( args.Argc() >= 3 ) ? args.Argv( 2 ) : NULL;

	idFile* rawInFile = fileSystem->OpenFileReadMemory( inPath );
	if( rawInFile == NULL )
	{
		rawInFile = fileSystem->OpenExplicitFileRead( inPath );
	}
	idFileLocal inFile( rawInFile );
	if( inFile == NULL )
	{
		common->Warning( "procDumpText: cannot open '%s'", inPath );
		return;
	}

	idBinContainerReader reader;
	if( !reader.OpenFromFile( inFile, BPRC_UBC_ASSET_TYPE,
							  BPRC_UBC_FORMAT_VERSION, BPRC_UBC_FORMAT_VERSION ) )
	{
		common->Warning( "procDumpText: '%s' is not a valid UBC1 BPRC v%u file (%s)",
						 inPath, ( unsigned int )BPRC_UBC_FORMAT_VERSION, reader.GetLastError() );
		return;
	}

	idFile* rawOutFile = NULL;
	if( outPath != NULL && outPath[ 0 ] != '\0' )
	{
		rawOutFile = IsExplicitOSPathBproc( outPath )
			? fileSystem->OpenExplicitFileWrite( outPath )
			: fileSystem->OpenFileWrite( outPath, "fs_savepath" );
		if( rawOutFile == NULL )
		{
			common->Warning( "procDumpText: cannot open output '%s'", outPath );
			return;
		}
	}
	idFileLocal outFile( rawOutFile );

	auto emit = [&]( const char* fmt, ... )
	{
		char buf[ 2048 ];
		va_list va;
		va_start( va, fmt );
		idStr::vsnPrintf( buf, sizeof( buf ), fmt, va );
		va_end( va );
		buf[ sizeof( buf ) - 1 ] = '\0';
		if( outFile != NULL )
		{
			outFile->Write( buf, idStr::Length( buf ) );
		}
		else
		{
			common->Printf( "%s", buf );
		}
	};

	const ubcHeader_t& hdr = reader.GetHeader();
	emit( "UBC1 '%.4s' v%u (%s)\n", hdr.assetType, ( unsigned int )hdr.formatVersion, inPath );
	emit( "  containerFlags=0x%04x assetFlags=0x%08x sourceCRC=0x%08x contentHash64=0x%016llx\n",
		  ( unsigned int )hdr.containerFlags, ( unsigned int )hdr.assetFlags,
		  ( unsigned int )hdr.sourceCRC, ( unsigned long long )hdr.contentHash64 );
	emit( "  sourceTimestamp=%lld sourceLength=%llu totalFileBytes=%llu numSections=%u\n",
		  ( long long )hdr.sourceTimestamp, ( unsigned long long )hdr.sourceLength,
		  ( unsigned long long )hdr.totalFileBytes, ( unsigned int )hdr.numSections );

	for( int i = 0; i < reader.NumSections(); ++i )
	{
		const ubcSectionEntry_t& s = reader.GetSection( i );
		emit( "  sec[%2d] '%.4s' v%u flags=0x%04x off=%llu size=%llu crc=0x%08x elem=%u\n",
			  i, s.fourCC, ( unsigned int )s.sectionVersion, ( unsigned int )s.flags,
			  ( unsigned long long )s.offset, ( unsigned long long )s.size,
			  ( unsigned int )s.crc32, ( unsigned int )s.elemCount );
	}

	idBinSpanReader headSpan;
	bprocHead_t head;
	if( reader.GetSectionSpan( BPRC_SEC_HEAD, headSpan ) && headSpan.ReadPOD( head ) )
	{
		emit( "HEAD:\n" );
		emit( "  procSourceVersion=%u sizeofTriIndex=%u areaChunkSnap=%.1f cookRecipeHash64=0x%016llx\n",
			  ( unsigned int )head.procSourceVersion, ( unsigned int )head.sizeofTriIndex,
			  head.areaChunkSnap, ( unsigned long long )head.cookRecipeHash64 );
		emit( "  models=%u surfaces=%u portalAreas=%u portals=%u nodes=%u emis=%u decals=%u mats=%u\n",
			  ( unsigned int )head.numModels, ( unsigned int )head.numSurfaces,
			  ( unsigned int )head.numPortalAreas, ( unsigned int )head.numInterAreaPortals,
			  ( unsigned int )head.numAreaNodes, ( unsigned int )head.numEmissivePanels,
			  ( unsigned int )head.numDecalProjs, ( unsigned int )head.numMaterials );

		const int strtIdx = reader.FindSection( BPRC_SEC_STRT );
		const int matsIdx = reader.FindSection( BPRC_SEC_MATS );
		const int modlIdx = reader.FindSection( BPRC_SEC_MODL );
		const int surfIdx = reader.FindSection( BPRC_SEC_SURF );
		const int nodeIdx = reader.FindSection( BPRC_SEC_NODE );
		const int portIdx = reader.FindSection( BPRC_SEC_PORT );

		uint64_t strtSize = 0;
		const byte* strtPtr = ( strtIdx >= 0 ) ? reader.GetSectionPtr( strtIdx, &strtSize ) : NULL;

		auto strAt = [&]( uint32_t off, uint32_t len ) -> const char*
		{
			return ValidateStrtRefBproc( strtPtr, strtSize, off, len, true )
				? reinterpret_cast<const char*>( strtPtr + off )
				: "<invalid>";
		};

		if( matsIdx >= 0 )
		{
			uint64_t matsSz = 0;
			const byte* matsPtr = reader.GetSectionPtr( matsIdx, &matsSz );
			const bprocStringRef_t* mats = reinterpret_cast<const bprocStringRef_t*>( matsPtr );
			emit( "MATS (%u):\n", ( unsigned int )head.numMaterials );
			for( uint32_t i = 0; i < head.numMaterials && ( ( uint64_t )i + 1ULL ) * sizeof( bprocStringRef_t ) <= matsSz; ++i )
			{
				emit( "  [%u] \"%s\"\n", ( unsigned int )i, strAt( mats[ i ].nameOffset, mats[ i ].nameLength ) );
			}
		}

		if( modlIdx >= 0 && surfIdx >= 0 )
		{
			uint64_t modlSz = 0, surfSz = 0;
			const bprocDiskModel_t* mods   = reinterpret_cast<const bprocDiskModel_t*>( reader.GetSectionPtr( modlIdx, &modlSz ) );
			const bprocDiskSurface_t* surfs = reinterpret_cast<const bprocDiskSurface_t*>( reader.GetSectionPtr( surfIdx, &surfSz ) );
			emit( "MODL (%u):\n", ( unsigned int )head.numModels );
			for( uint32_t i = 0; i < head.numModels && ( ( uint64_t )i + 1ULL ) * sizeof( bprocDiskModel_t ) <= modlSz; ++i )
			{
				const bprocDiskModel_t& m = mods[ i ];
				emit( "  [%u] \"%s\" area=%d flags=0x%02x surfs=%u chunk=(%.1f %.1f %.1f)\n",
					  ( unsigned int )i, strAt( m.nameOffset, m.nameLength ), ( int )m.areaNum,
					  ( unsigned int )m.flags, ( unsigned int )m.numSurfs,
					  m.chunkOrigin[ 0 ], m.chunkOrigin[ 1 ], m.chunkOrigin[ 2 ] );
				for( uint32_t s = 0; s < m.numSurfs && ( ( uint64_t )m.firstSurf + ( uint64_t )s + 1ULL ) * sizeof( bprocDiskSurface_t ) <= surfSz; ++s )
				{
					const bprocDiskSurface_t& ds = surfs[ ( size_t )m.firstSurf + ( size_t )s ];
					emit( "    surf[%u] id=%d mat=%d verts=%u idx=%u sil=%u dom=%u mir=%u dup=%u mocV=%u mocI=%u flags=0x%02x\n",
						  ( unsigned int )s, ( int )ds.surfId, ( int )ds.materialIdx,
						  ( unsigned int )ds.numVerts, ( unsigned int )ds.numIndexes,
						  ( unsigned int )ds.numSilIndexes, ( unsigned int )ds.numDomTris,
						  ( unsigned int )ds.numMirrored, ( unsigned int )ds.numDupVertPairs,
						  ( unsigned int )ds.numMocVerts, ( unsigned int )ds.numMocIndexes,
						  ( unsigned int )ds.flags );
				}
			}
		}

		if( portIdx >= 0 )
		{
			uint64_t portSz = 0;
			const byte* portPtr = reader.GetSectionPtr( portIdx, &portSz );
			if( portSz >= sizeof( bprocPortalHead_t ) )
			{
				bprocPortalHead_t ph;
				std::memcpy( &ph, portPtr, sizeof( ph ) );
				emit( "PORT (areas=%u portals=%u points=%u):\n",
					  ( unsigned int )ph.numPortalAreas, ( unsigned int )ph.numInterAreaPortals, ( unsigned int )ph.totalPoints );
				const bprocDiskPortal_t* ps = reinterpret_cast<const bprocDiskPortal_t*>( portPtr + sizeof( bprocPortalHead_t ) );
				for( uint32_t i = 0; i < ph.numInterAreaPortals && sizeof( bprocPortalHead_t ) + ( ( uint64_t )i + 1ULL ) * sizeof( bprocDiskPortal_t ) <= portSz; ++i )
				{
					emit( "  [%u] areas=(%d,%d) pts=%u\n", ( unsigned int )i, ( int )ps[ i ].area0, ( int )ps[ i ].area1, ( unsigned int )ps[ i ].numPoints );
				}
			}
		}

		if( nodeIdx >= 0 )
		{
			uint64_t nodeSz = 0;
			const bprocDiskNode_t* ns = reinterpret_cast<const bprocDiskNode_t*>( reader.GetSectionPtr( nodeIdx, &nodeSz ) );
			emit( "NODE (%u):\n", ( unsigned int )head.numAreaNodes );
			for( uint32_t i = 0; i < head.numAreaNodes && ( ( uint64_t )i + 1ULL ) * sizeof( bprocDiskNode_t ) <= nodeSz; ++i )
			{
				emit( "  [%u] ( %.9g %.9g %.9g %.9g ) %d %d\n",
					  ( unsigned int )i, ns[ i ].plane[ 0 ], ns[ i ].plane[ 1 ], ns[ i ].plane[ 2 ], ns[ i ].plane[ 3 ],
					  ( int )ns[ i ].children[ 0 ], ( int )ns[ i ].children[ 1 ] );
			}
		}
	}

	if( outFile != NULL )
	{
		common->Printf( "procDumpText: wrote %s\n", outPath );
	}
}
