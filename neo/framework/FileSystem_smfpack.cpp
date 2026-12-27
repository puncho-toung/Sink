/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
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

#include "FileSystem_smfpack.h"
#include "FileSystem_local.h"
#include "Common_local.h"

#include "SmfPackIO.h"
#include "SmfIngest.h"
#include "SmfWriter.h"
#include "SmfVerify.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#if !defined( _WIN32 )
	#include <unistd.h>
#endif

idCVar r_bakeAutoPackSmf( "r_bakeAutoPackSmf", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE,
	"automatically pack map bake outputs into canonical .smf binary packs and remove loose bake files" );

namespace
{

constexpr uint32_t kBimageMagicBFG = ( 'B' << 0 ) | ( 'I' << 8 ) | ( 'M' << 16 ) | ( 10u << 24 );
constexpr uint32_t kBimageMagicBC6 = ( 'B' << 0 ) | ( 'I' << 8 ) | ( 'M' << 16 ) | ( 11u << 24 );
constexpr uint32_t kBimageMagicBC7 = ( 'B' << 0 ) | ( 'I' << 8 ) | ( 'M' << 16 ) | ( 12u << 24 );

struct CollectedLooseFile
{
	std::string              canonPath;
	std::string              osPath;          // winning source OS path
	uint64_t                 size     = 0;
	int64_t                  mtimeUtc = 0;
	std::vector<std::string> allLooseOSPaths; // every copy across basepath/savepath to remove after success
};

bool IsTempOrContainerPath( const std::string& canonLower )
{
	if( smfpack::EndsWithCI( canonLower, ".tmp" ) || canonLower.find( ".tmp." ) != std::string::npos )
	{
		return true;
	}
	const std::string ext = smfpack::FileExtensionLower( canonLower );
	return ext == ".smf" || ext == ".pk4" || ext == ".resources";
}

bool NormalizeMapCanon( const char* rawMapName, std::string& outMapCanon )
{
	outMapCanon.clear();
	if( rawMapName == NULL || rawMapName[ 0 ] == '\0' )
	{
		return false;
	}

	std::string s( rawMapName );
	for( char& c : s )
	{
		if( c == '\\' )
		{
			c = '/';
		}
		else if( c >= 'A' && c <= 'Z' )
		{
			c = static_cast<char>( c + ( 'a' - 'A' ) );
		}
	}

	if( s.empty() || s[ 0 ] == '/' || s.find( ':' ) != std::string::npos )
	{
		return false;
	}

	if( smfpack::StartsWithCI( s, "maps/" ) )
	{
		s.erase( 0, 5 );
	}

	static const char* const kKnownMapExts[] =
	{
		".map", ".proc", ".bproc", ".cm", ".bcm", ".bpvs",
		".lightgrid", ".blightgrid", ".shprobes",
		".sndmesh", ".sndbake", ".sndmanifest",
		".json", ".gltf", ".glb"
	};
	for( const char* ext : kKnownMapExts )
	{
		const size_t extLen = std::strlen( ext );
		if( s.size() > extLen && smfpack::EndsWithCI( s, ext ) )
		{
			s.resize( s.size() - extLen );
			break;
		}
	}

	if( s.empty() )
	{
		return false;
	}

	const std::string probe = "maps/" + s;
	char normBuf[ SMF_MAX_PATH_LEN + 1u ];
	uint16_t normLen = 0u;
	if( !SmfNormalizePath( probe.data(), probe.size(), normBuf, sizeof( normBuf ), &normLen ) )
	{
		return false;
	}

	// Reject any weird double-slash or unexpected normalization drift
	if( normLen <= 5u || std::memcmp( normBuf, "maps/", 5 ) != 0 )
	{
		return false;
	}

	outMapCanon.assign( normBuf + 5u, normLen - 5u );
	return !outMapCanon.empty();
}

bool GetDirectLeaf( const std::string& canonLower, const std::string& dirPrefixWithSlash, std::string& outLeaf )
{
	if( canonLower.size() <= dirPrefixWithSlash.size() )
	{
		return false;
	}
	if( canonLower.compare( 0, dirPrefixWithSlash.size(), dirPrefixWithSlash ) != 0 )
	{
		return false;
	}
	const size_t nextSlash = canonLower.find( '/', dirPrefixWithSlash.size() );
	if( nextSlash != std::string::npos )
	{
		return false;
	}
	outLeaf = canonLower.substr( dirPrefixWithSlash.size() );
	return !outLeaf.empty();
}

// Single shared predicate used for BOTH collecting loose bake outputs AND pruning stale entries
// from existing .smf packs. Enforces strict '/' and '.' boundaries after mapCanon so mars_city1
// never matches mars_city2 or mars_city10, and keeps LIGHTGRID and ENVPROBES strictly disjoint.
bool IsMapBakeCanonicalPath( const std::string& canonLower, const std::string& mapCanon, uint32 bakeMask )
{
	if( IsTempOrContainerPath( canonLower ) )
	{
		return false;
	}

	const std::string mapsBase        = "maps/" + mapCanon;
	const std::string genMapsBase     = "generated/maps/" + mapCanon;
	const std::string envDirPrefix    = "env/maps/" + mapCanon + "/";
	const std::string genEnvDirPrefix = "generated/images/env/maps/" + mapCanon + "/";

	std::string leaf;

	if( ( bakeMask & SMF_BAKE_LIGHTGRID ) != 0u )
	{
		if( canonLower == mapsBase + ".lightgrid" || canonLower == genMapsBase + ".blightgrid" )
		{
			return true;
		}
		if( GetDirectLeaf( canonLower, envDirPrefix, leaf ) )
		{
			if( leaf.find( "envprobe" ) == std::string::npos )
			{
				if( leaf == "lightsets.bin" ||
					leaf.find( "lightgrid" ) != std::string::npos ||
					( smfpack::StartsWithCI( leaf, "area" ) && smfpack::EndsWithCI( leaf, "_sets.bin" ) ) )
				{
					return true;
				}
			}
		}
		if( GetDirectLeaf( canonLower, genEnvDirPrefix, leaf ) )
		{
			if( smfpack::EndsWithCI( leaf, ".bimage" ) &&
				leaf.find( "lightgrid" ) != std::string::npos &&
				leaf.find( "envprobe" ) == std::string::npos )
			{
				return true;
			}
		}
	}

	if( ( bakeMask & SMF_BAKE_ENVPROBES ) != 0u )
	{
		if( canonLower == mapsBase + ".shprobes" )
		{
			return true;
		}
		if( GetDirectLeaf( canonLower, envDirPrefix, leaf ) )
		{
			if( ( smfpack::StartsWithCI( leaf, "envprobe" ) || leaf.find( "_envprobe_" ) != std::string::npos ) &&
				leaf.find( "lightgrid" ) == std::string::npos &&
				leaf != "lightsets.bin" &&
				!smfpack::EndsWithCI( leaf, "_sets.bin" ) )
			{
				return true;
			}
		}
		if( GetDirectLeaf( canonLower, genEnvDirPrefix, leaf ) )
		{
			if( smfpack::EndsWithCI( leaf, ".bimage" ) &&
				( smfpack::StartsWithCI( leaf, "envprobe" ) || leaf.find( "_envprobe_" ) != std::string::npos ) &&
				leaf.find( "lightgrid" ) == std::string::npos )
			{
				return true;
			}
		}
	}

	if( ( bakeMask & SMF_BAKE_ACOUSTICS ) != 0u )
	{
		if( canonLower == mapsBase + ".sndbake" || canonLower == mapsBase + ".sndmanifest" )
		{
			return true;
		}
	}

	if( ( bakeMask & SMF_BAKE_MAP_GEOM ) != 0u )
	{
		if( canonLower == mapsBase + ".proc" ||
			canonLower == mapsBase + ".cm" ||
			canonLower == mapsBase + ".sndmesh" ||
			canonLower == mapsBase + ".baas" ||
			smfpack::StartsWithCI( canonLower, mapsBase + ".aas" ) )
		{
			return true;
		}
		if( canonLower == genMapsBase + ".bproc" ||
			canonLower == genMapsBase + ".bcm" ||
			canonLower == genMapsBase + ".bpvs" ||
			canonLower == genMapsBase + ".baas" ||
			smfpack::StartsWithCI( canonLower, genMapsBase + ".aas" ) )
		{
			return true;
		}
	}

	return false;
}

void ScanLooseSubtree(
	const std::string& rootGameDirOS,
	const std::string& relSubdir,
	const std::string& mapCanon,
	uint32 bakeMask,
	bool isSaveRoot,
	std::map<std::string, CollectedLooseFile>& outCollected )
{
	const std::string dirOS = smfpack::JoinPath( rootGameDirOS, relSubdir );
	smfpack::FileStat st{};
	if( !smfpack::StatPath( dirOS, st ) || !st.isDir )
	{
		return;
	}

	std::vector<smfpack::DiscoveredFile> files;
	std::string err;
	if( !smfpack::ListDirRecursive( dirOS, files, err ) )
	{
		return;
	}

	char normBuf[ SMF_MAX_PATH_LEN + 1u ];
	for( const smfpack::DiscoveredFile& df : files )
	{
		const std::string fullRel = relSubdir + "/" + df.relPath;
		uint16_t normLen = 0u;
		if( !SmfNormalizePath( fullRel.data(), fullRel.size(), normBuf, sizeof( normBuf ), &normLen ) )
		{
			continue;
		}
		std::string canonPath( normBuf, normLen );
		if( !IsMapBakeCanonicalPath( canonPath, mapCanon, bakeMask ) )
		{
			continue;
		}

		auto it = outCollected.find( canonPath );
		if( it == outCollected.end() )
		{
			CollectedLooseFile clf;
			clf.canonPath = canonPath;
			clf.osPath    = df.osPath;
			clf.size      = df.size;
			clf.mtimeUtc  = df.mtimeUtc;
			clf.allLooseOSPaths.push_back( df.osPath );
			outCollected.emplace( std::move( canonPath ), std::move( clf ) );
		}
		else
		{
			if( std::find( it->second.allLooseOSPaths.begin(), it->second.allLooseOSPaths.end(), df.osPath ) == it->second.allLooseOSPaths.end() )
			{
				it->second.allLooseOSPaths.push_back( df.osPath );
			}
			// Prefer the newer copy across fs_basepath and fs_savepath (ties favor fs_basepath where bakes write).
			if( !isSaveRoot || df.mtimeUtc > it->second.mtimeUtc )
			{
				it->second.osPath   = df.osPath;
				it->second.size     = df.size;
				it->second.mtimeUtc = df.mtimeUtc;
			}
		}
	}
}

void ScanLooseBakeFilesInRoot(
	const std::string& rootGameDirOS,
	const std::string& mapCanon,
	uint32 bakeMask,
	bool isSaveRoot,
	std::map<std::string, CollectedLooseFile>& outCollected )
{
	std::string mapParent;
	const size_t lastSlash = mapCanon.find_last_of( '/' );
	if( lastSlash != std::string::npos )
	{
		mapParent = mapCanon.substr( 0, lastSlash );
	}

	auto scanExactOrFallback = [&]( const std::string& exactRel, const std::string& fallbackRel )
	{
		smfpack::FileStat st{};
		if( smfpack::StatPath( smfpack::JoinPath( rootGameDirOS, exactRel ), st ) && st.isDir )
		{
			ScanLooseSubtree( rootGameDirOS, exactRel, mapCanon, bakeMask, isSaveRoot, outCollected );
		}
		else if( exactRel != fallbackRel )
		{
			ScanLooseSubtree( rootGameDirOS, fallbackRel, mapCanon, bakeMask, isSaveRoot, outCollected );
		}
	};

	const std::string mapsSubdir = mapParent.empty() ? "maps" : ( "maps/" + mapParent );
	scanExactOrFallback( mapsSubdir, "maps" );

	if( ( bakeMask & ( SMF_BAKE_LIGHTGRID | SMF_BAKE_MAP_GEOM ) ) != 0u )
	{
		const std::string genMapsSubdir = mapParent.empty() ? "generated/maps" : ( "generated/maps/" + mapParent );
		scanExactOrFallback( genMapsSubdir, "generated/maps" );
	}

	if( ( bakeMask & ( SMF_BAKE_LIGHTGRID | SMF_BAKE_ENVPROBES ) ) != 0u )
	{
		scanExactOrFallback( "env/maps/" + mapCanon, "env/maps" );
		scanExactOrFallback( "generated/images/env/maps/" + mapCanon, "generated/images/env/maps" );
	}
}

void ScanLooseBakeFiles(
	const std::string& baseGameDirOS,
	const std::string& saveGameDirOS,
	const std::string& mapCanon,
	uint32 bakeMask,
	std::map<std::string, CollectedLooseFile>& outCollected )
{
	outCollected.clear();
	ScanLooseBakeFilesInRoot( baseGameDirOS, mapCanon, bakeMask, false, outCollected );
	if( !saveGameDirOS.empty() && !smfpack::AreSameDirectory( baseGameDirOS, saveGameDirOS ) )
	{
		ScanLooseBakeFilesInRoot( saveGameDirOS, mapCanon, bakeMask, true, outCollected );
	}
}

bool IsLooseBimageFreshForExr(
	const std::string& baseGameDirOS,
	const std::string& saveGameDirOS,
	const std::string& bimageRel,
	int64_t exrMtimeUtc )
{
	auto checkOne = [&]( const std::string& rootOS ) -> bool
	{
		if( rootOS.empty() )
		{
			return false;
		}
		const std::string fullOS = smfpack::JoinPath( rootOS, bimageRel );
		smfpack::OSFileReader reader;
		std::string err;
		if( !reader.Open( fullOS, err ) || reader.Length() < 12ULL )
		{
			return false;
		}
		uint8_t hdr[ 12 ];
		if( !reader.ReadAt( 0, hdr, sizeof( hdr ), err ) )
		{
			return false;
		}
		const uint32_t magic = smfpack::ReadBE32( hdr + 8 );
		if( magic != kBimageMagicBFG && magic != kBimageMagicBC6 && magic != kBimageMagicBC7 )
		{
			return false;
		}
		if( exrMtimeUtc > 0 )
		{
			const int64_t embeddedSourceTime = static_cast<int64_t>( smfpack::ReadBE64( hdr ) );
			if( embeddedSourceTime != exrMtimeUtc )
			{
				return false;
			}
		}
		return true;
	};

	if( checkOne( baseGameDirOS ) )
	{
		return true;
	}
	if( !saveGameDirOS.empty() && !smfpack::AreSameDirectory( baseGameDirOS, saveGameDirOS ) )
	{
		return checkOne( saveGameDirOS );
	}
	return false;
}

void EnsureGiBimagesFresh(
	const std::string& baseGameDirOS,
	const std::string& saveGameDirOS,
	const std::string& mapCanon,
	uint32 bakeMask )
{
	const uint32 giMask = bakeMask & ( SMF_BAKE_LIGHTGRID | SMF_BAKE_ENVPROBES );
	if( giMask == 0u || globalImages == NULL )
	{
		return;
	}

	std::map<std::string, CollectedLooseFile> giLoose;
	ScanLooseBakeFiles( baseGameDirOS, saveGameDirOS, mapCanon, giMask, giLoose );

	struct ExrToBinarize
	{
		std::string     exrCanon;
		std::string     bimageRel;
		int64_t         exrMtimeUtc;
		textureFilter_t filter;
		cubeFiles_t     cubeFiles;
	};

	const std::string envPrefix = "env/maps/" + mapCanon + "/";
	std::vector<ExrToBinarize> staleExrs;

	for( const auto& kv : giLoose )
	{
		const std::string& canon = kv.first;
		if( !smfpack::EndsWithCI( canon, ".exr" ) )
		{
			continue;
		}
		std::string leaf;
		if( !GetDirectLeaf( canon, envPrefix, leaf ) )
		{
			continue;
		}

		textureFilter_t filter    = TF_LINEAR;
		cubeFiles_t     cubeFiles = CF_2D;

		if( leaf.find( "envprobe" ) != std::string::npos )
		{
			if( leaf.find( "_spec" ) != std::string::npos )
			{
				filter    = TF_DEFAULT;
				cubeFiles = CF_NATIVE_HDR;
			}
			else
			{
				filter    = TF_LINEAR;
				cubeFiles = CF_2D_PACKED_MIPCHAIN;
			}
		}
		else if( leaf.find( "lightgrid" ) != std::string::npos )
		{
			filter    = TF_LINEAR;
			cubeFiles = CF_2D;
		}
		else
		{
			continue;
		}

		// Compute exact generated .bimage path matching ImageManager::CacheGlobalIlluminationData_f
		const std::string stemNoExt = canon.substr( 0, canon.size() - 4 );
		idStr genName = stemNoExt.c_str();
		idImage::GetGeneratedName( genName, TD_HDR_LIGHTPROBE, cubeFiles );
		idStr bimageRelStr;
		idBinaryImage::GetGeneratedFileName( bimageRelStr, genName.c_str() );
		const std::string bimageRel = smfpack::LowerAscii( bimageRelStr.c_str() );

		if( !IsLooseBimageFreshForExr( baseGameDirOS, saveGameDirOS, bimageRel, kv.second.mtimeUtc ) )
		{
			staleExrs.push_back( ExrToBinarize{ canon, bimageRel, kv.second.mtimeUtc, filter, cubeFiles } );
		}
	}

	if( staleExrs.empty() )
	{
		return;
	}

	// Temporarily ensure com_productionMode == 0 and fs_resourceLoadPriority == 0 so
	// idImage::ActuallyLoadImage reads the loose .exr and writes the loose .bimage to fs_basepath.
	struct ScopedBinarizeCvars
	{
		int origProd;
		int origPrio;
		ScopedBinarizeCvars()
			: origProd( com_productionMode.GetInteger() )
			, origPrio( fs_resourceLoadPriority.GetInteger() )
		{
			if( origProd != 0 )
			{
				com_productionMode.SetInteger( 0 );
			}
			if( origPrio != 0 )
			{
				fs_resourceLoadPriority.SetInteger( 0 );
			}
		}
		~ScopedBinarizeCvars()
		{
			if( origProd != 0 )
			{
				com_productionMode.SetInteger( origProd );
			}
			if( origPrio != 0 )
			{
				fs_resourceLoadPriority.SetInteger( origPrio );
			}
		}
	} cvarGuard;

	for( const ExrToBinarize& item : staleExrs )
	{
		smfpack::RemoveFile( smfpack::JoinPath( baseGameDirOS, item.bimageRel ) );
		if( !saveGameDirOS.empty() && !smfpack::AreSameDirectory( baseGameDirOS, saveGameDirOS ) )
		{
			smfpack::RemoveFile( smfpack::JoinPath( saveGameDirOS, item.bimageRel ) );
		}
	}
	fileSystem->ClearLayerSets();

	bool needDeferredLoad = false;
	std::vector<idImage*> imagesToReload;
	imagesToReload.reserve( staleExrs.size() );

	for( const ExrToBinarize& item : staleExrs )
	{
		idImage* img = globalImages->ImageFromFile(
			item.exrCanon.c_str(),
			item.filter,
			TR_CLAMP,
			TD_HDR_LIGHTPROBE,
			item.cubeFiles );
		if( img == NULL )
		{
			continue;
		}

		// If the image was already loaded, ImageFromFile returned the existing object without re-binarizing.
		if( !IsLooseBimageFreshForExr( baseGameDirOS, saveGameDirOS, item.bimageRel, item.exrMtimeUtc ) )
		{
			img->Reload( true, NULL );
			needDeferredLoad = true;
			imagesToReload.push_back( img );
		}
	}

	if( needDeferredLoad )
	{
		if( renderSystem != NULL && renderSystem->IsInitialized() )
		{
			globalImages->LoadDeferredImages( NULL );
		}
		else
		{
			for( idImage* img : imagesToReload )
			{
				img->DeferredPurgeImage();
				img->ActuallyLoadImage( false, NULL );
			}
		}
	}

	fileSystem->ClearLayerSets();
}

// Fast structural verification + streaming CRC32 verification of every newly added entry.
// Avoids re-reading gigabytes of untouched entries during interactive map rebakes.
bool VerifyWrittenPackFast(
	const std::string& packOSPath,
	const std::vector<const CollectedLooseFile*>& newlyAdded,
	std::string& err )
{
	smfpack::SmfArchive arch;
	if( !arch.Open( packOSPath, /*strictIndexPad=*/true, err ) )
	{
		return false;
	}

	const smfHeader_t& hdr     = arch.Header();
	const smfEntry_t*  entries = arch.Entries();

	// Verify O(N log N) payload extent disjointness in memory (even under SMF_FLAG_ORDERED_LAYOUT)
	struct Extent
	{
		uint64_t start;
		uint64_t end;
	};
	std::vector<Extent> extents;
	extents.reserve( hdr.entryCount );
	for( uint32_t i = 0; i < hdr.entryCount; ++i )
	{
		if( entries[ i ].storedSize > 0ULL )
		{
			extents.push_back( Extent{ entries[ i ].dataOffset, entries[ i ].dataOffset + entries[ i ].storedSize } );
		}
	}
	std::sort( extents.begin(), extents.end(), []( const Extent& a, const Extent& b )
	{
		return ( a.start != b.start ) ? ( a.start < b.start ) : ( a.end < b.end );
	} );
	for( size_t k = 1; k < extents.size(); ++k )
	{
		if( extents[ k - 1 ].end > extents[ k ].start )
		{
			err = "overlapping payload extents detected in written pack";
			arch.Close();
			return false;
		}
	}

	// Verify every newly added entry is findable, matches uncompressedSize, and passes full decode + CRC32
	for( const CollectedLooseFile* lf : newlyAdded )
	{
		const int32_t idx = arch.FindEntry( lf->canonPath.data(), static_cast<uint16_t>( lf->canonPath.size() ) );
		if( idx < 0 )
		{
			err = "newly packed entry missing from TOC: '" + lf->canonPath + "'";
			arch.Close();
			return false;
		}
		const smfEntry_t& e = entries[ idx ];
		if( e.uncompressedSize != lf->size )
		{
			err = "size mismatch on newly packed entry '" + lf->canonPath + "'";
			arch.Close();
			return false;
		}

		smfpack::SourceEntry se;
		se.canonPath        = lf->canonPath;
		se.kind             = smfpack::SourceKind::SmfEntry;
		se.containerOSPath  = packOSPath;
		se.rawOffset        = e.dataOffset;
		se.compressedSize   = e.storedSize;
		se.uncompressedSize = e.uncompressedSize;
		se.expectedCrc32    = e.uncompressedCRC32;
		se.hasExpectedCrc32 = true;
		se.smfCompression   = e.compression;
		se.timestamp        = e.timestamp;

		uint64_t streamedBytes = 0;
		const bool ok = smfpack::StreamSourceEntry( se, [&]( const uint8_t*, size_t len, std::string& ) -> bool
		{
			streamedBytes += static_cast<uint64_t>( len );
			return true;
		}, err );
		if( !ok || streamedBytes != lf->size )
		{
			if( err.empty() )
			{
				err = "streamed verification mismatch on '" + lf->canonPath + "'";
			}
			arch.Close();
			return false;
		}
	}

	arch.Close();
	return true;
}

// Safely tries to remove a single directory ONLY if empty; never fatal and never recursive.
void TryRemoveEmptyDir( const std::string& dirOS )
{
	if( dirOS.empty() )
	{
		return;
	}
#if defined( _WIN32 )
	int wideErr = 0;
	wchar_t* wPath = FS_ExplicitWidePath( dirOS.c_str(), wideErr );
	if( wPath != NULL )
	{
		( void )RemoveDirectoryW( wPath );
		free( wPath );
	}
#else
	( void )::rmdir( dirOS.c_str() );
#endif
}

} // anonymous namespace

/*
========================
FS_PackMapBakeToSmf
========================
*/
bool FS_PackMapBakeToSmf( const char* mapName, uint32 bakeMask, bool forceWhenDisabled )
{
	if( !forceWhenDisabled && !r_bakeAutoPackSmf.GetBool() )
	{
		return true;
	}

	if( fileSystem == NULL || !fileSystem->IsInitialized() )
	{
		return false;
	}

	std::string mapCanon;
	if( !NormalizeMapCanon( mapName, mapCanon ) )
	{
		common->Warning( "packMapBake: invalid map name '%s'", ( mapName != NULL ) ? mapName : "" );
		return false;
	}

	// Determine target write gameDir (fs_game -> write layer -> BASE_GAMEDIR)
	std::string gameDir;
	const char* fsGameStr = cvarSystem->GetCVarString( "fs_game" );
	if( fsGameStr != NULL && fsGameStr[ 0 ] != '\0' )
	{
		gameDir = fsGameStr;
	}
	else if( fileSystem->GetNumLayers() > 0 && fileSystem->GetWriteLayer() >= 0 && fileSystem->GetWriteLayer() < fileSystem->GetNumLayers() )
	{
		const char* writeLayerName = fileSystem->GetLayerName( fileSystem->GetWriteLayer() );
		gameDir = ( writeLayerName != NULL && writeLayerName[ 0 ] != '\0' ) ? writeLayerName : BASE_GAMEDIR;
	}
	else
	{
		gameDir = BASE_GAMEDIR;
	}

	const char* basePathStr = fs_basepath.GetString();
	if( basePathStr == NULL || basePathStr[ 0 ] == '\0' )
	{
		common->Warning( "packMapBake: fs_basepath is empty" );
		return false;
	}
	const std::string baseGameDirOS = smfpack::JoinPath( basePathStr, gameDir );

	// Only pack when .smf packs are active in <fs_basepath>/<gameDir>/
	std::vector<std::string> rootSmfs;
	std::vector<std::string> mapSmfs;
	smfpack::ListDirShallowBySuffix( baseGameDirOS, ".smf", rootSmfs );
	smfpack::ListDirShallowBySuffix( smfpack::JoinPath( baseGameDirOS, "maps" ), ".smf", mapSmfs );
	if( rootSmfs.empty() && mapSmfs.empty() )
	{
		common->Printf( "packMapBake: no .smf packs active in %s; keeping loose bake files\n", gameDir.c_str() );
		return true;
	}

	std::string saveGameDirOS;
	const char* savePathStr = fs_savepath.GetString();
	if( savePathStr != NULL && savePathStr[ 0 ] != '\0' )
	{
		const std::string candidateSave = smfpack::JoinPath( savePathStr, gameDir );
		if( !smfpack::AreSameDirectory( baseGameDirOS, candidateSave ) )
		{
			saveGameDirOS = candidateSave;
		}
	}

	// Ensure any loose GI .exr files for this map have up-to-date loose .bimage counterparts before scanning.
	EnsureGiBimagesFresh( baseGameDirOS, saveGameDirOS, mapCanon, bakeMask );

	// Collect all matching loose bake outputs across fs_basepath and fs_savepath.
	std::map<std::string, CollectedLooseFile> collected;
	ScanLooseBakeFiles( baseGameDirOS, saveGameDirOS, mapCanon, bakeMask, collected );
	if( collected.empty() )
	{
		common->Printf( "packMapBake: no loose bake files found for %s\n", mapCanon.c_str() );
		return true;
	}

	// Determine which stale-pruning categories are actually represented in the collected loose set
	// (prevents manual `packMapBake` with SMF_BAKE_ALL from wiping packed envprobes when only lightgrid is loose).
	const std::string mapsBase    = "maps/" + mapCanon;
	const std::string genMapsBase = "generated/maps/" + mapCanon;
	bool hasLooseLightgrid = false;
	bool hasLooseEnvprobes = false;
	bool hasLooseProc      = false;
	bool hasLooseCm        = false;
	bool hasLooseAas       = false;

	std::map<std::string, std::vector<const CollectedLooseFile*>> packGroups;
	for( const auto& kv : collected )
	{
		const std::string& canon = kv.first;
		if( IsMapBakeCanonicalPath( canon, mapCanon, SMF_BAKE_LIGHTGRID ) )
		{
			hasLooseLightgrid = true;
		}
		if( IsMapBakeCanonicalPath( canon, mapCanon, SMF_BAKE_ENVPROBES ) )
		{
			hasLooseEnvprobes = true;
		}
		if( canon == mapsBase + ".proc" || canon == genMapsBase + ".bproc" )
		{
			hasLooseProc = true;
		}
		if( canon == mapsBase + ".cm" || canon == genMapsBase + ".bcm" )
		{
			hasLooseCm = true;
		}
		if( canon == mapsBase + ".baas" || smfpack::StartsWithCI( canon, mapsBase + ".aas" ) ||
			canon == genMapsBase + ".baas" || smfpack::StartsWithCI( canon, genMapsBase + ".aas" ) )
		{
			hasLooseAas = true;
		}

		const std::string packName = smfpack::ClassifyBasePackName( canon );
		packGroups[ packName ].push_back( &kv.second );
	}

	auto shouldPruneExisting = [&]( const std::string& canonLower ) -> bool
	{
		if( hasLooseLightgrid && IsMapBakeCanonicalPath( canonLower, mapCanon, SMF_BAKE_LIGHTGRID ) )
		{
			return true;
		}
		if( hasLooseEnvprobes && IsMapBakeCanonicalPath( canonLower, mapCanon, SMF_BAKE_ENVPROBES ) )
		{
			return true;
		}
		if( hasLooseProc && canonLower == genMapsBase + ".bproc" )
		{
			return true;
		}
		if( hasLooseCm && canonLower == genMapsBase + ".bcm" )
		{
			return true;
		}
		if( hasLooseAas && (
				canonLower == mapsBase + ".baas" ||
				smfpack::StartsWithCI( canonLower, mapsBase + ".aas" ) ||
				canonLower == genMapsBase + ".baas" ||
				smfpack::StartsWithCI( canonLower, genMapsBase + ".aas" ) ) )
		{
			return true;
		}
		return false;
	};

	const unsigned hwThreads = std::thread::hardware_concurrency();
	const unsigned packThreads = std::max<unsigned>( 1u, std::min<unsigned>( 16u, hwThreads > 0u ? hwThreads : 4u ) );

	bool allSucceeded = true;

	for( const auto& pg : packGroups )
	{
		const std::string& packName = pg.first;
		const std::vector<const CollectedLooseFile*>& packLooseFiles = pg.second;
		const std::string packOSPath = smfpack::JoinPath( baseGameDirOS, packName );
		const int packStartMs = Sys_Milliseconds();

		smfpack::IngestResult acc;
		uint16_t preservedPackFlags = 0u;
		bool preserveOrderedLayout  = false;
		std::string err;

		smfpack::FileStat packSt{};
		if( smfpack::StatPath( packOSPath, packSt ) && packSt.isRegular )
		{
			{
				smfpack::OSFileReader hdrReader;
				smfHeader_t oldHdr{};
				if( !hdrReader.Open( packOSPath, err ) ||
					hdrReader.Length() < sizeof( oldHdr ) ||
					!hdrReader.ReadAt( 0, &oldHdr, sizeof( oldHdr ), err ) )
				{
					common->Warning( "packMapBake: failed to read header of '%s': %s (keeping loose files)",
									 packOSPath.c_str(), err.c_str() );
					allSucceeded = false;
					continue;
				}
				preservedPackFlags    = oldHdr.packFlags;
				preserveOrderedLayout = ( ( oldHdr.packFlags & SMF_FLAG_ORDERED_LAYOUT ) != 0u );
			}

			if( !smfpack::IngestSmfFile( packOSPath, acc, err ) )
			{
				common->Warning( "packMapBake: failed to ingest existing '%s': %s (keeping loose files)",
								 packOSPath.c_str(), err.c_str() );
				allSucceeded = false;
				continue;
			}
		}

		std::set<std::string> newPathSet;
		for( const CollectedLooseFile* lf : packLooseFiles )
		{
			newPathSet.insert( lf->canonPath );
		}

		int prunedStale = 0;
		for( auto it = acc.entries.begin(); it != acc.entries.end(); )
		{
			if( shouldPruneExisting( it->first ) )
			{
				if( newPathSet.count( it->first ) == 0u )
				{
					++prunedStale;
				}
				it = acc.entries.erase( it );
			}
			else
			{
				++it;
			}
		}

		if( preserveOrderedLayout )
		{
			// Preserve existing payload-offset streaming order for SMF_FLAG_ORDERED_LAYOUT packs (e.g. 00_boot.smf).
			std::vector<const smfpack::SourceEntry*> surviving;
			surviving.reserve( acc.entries.size() );
			for( const auto& kv : acc.entries )
			{
				surviving.push_back( &kv.second );
			}
			std::sort( surviving.begin(), surviving.end(), []( const smfpack::SourceEntry* a, const smfpack::SourceEntry* b )
			{
				if( a->rawOffset != b->rawOffset )
				{
					return a->rawOffset < b->rawOffset;
				}
				return a->canonPath < b->canonPath;
			} );
			acc.inputOrder.clear();
			acc.inputOrder.reserve( surviving.size() + packLooseFiles.size() );
			for( const smfpack::SourceEntry* se : surviving )
			{
				acc.inputOrder.push_back( se->canonPath );
			}
		}

		for( const CollectedLooseFile* lf : packLooseFiles )
		{
			smfpack::SourceEntry se;
			se.canonPath        = lf->canonPath;
			se.kind             = smfpack::SourceKind::LooseFile;
			se.containerOSPath  = lf->osPath;
			se.uncompressedSize = lf->size;
			se.compressedSize   = lf->size;
			se.timestamp        = ( lf->mtimeUtc > 0 ) ? lf->mtimeUtc : 0;
			acc.entries[ lf->canonPath ] = std::move( se );
			if( preserveOrderedLayout )
			{
				acc.inputOrder.push_back( lf->canonPath );
			}
		}

		smfpack::PackOptions opts{};
		opts.timestampMode  = smfpack::TimestampMode::Preserve;
		opts.orderedLayout  = preserveOrderedLayout;
		opts.extraPackFlags = static_cast<uint16_t>( preservedPackFlags | acc.editionFlags );
		opts.threads        = packThreads;

		smfpack::PackStats stats{};
		if( smfpack::WriteSmfPack( packOSPath, acc, opts, &stats, err ) != 0 )
		{
			common->Warning( "packMapBake: failed to write '%s': %s (keeping loose files)",
							 packOSPath.c_str(), err.c_str() );
			allSucceeded = false;
			continue;
		}

		if( !VerifyWrittenPackFast( packOSPath, packLooseFiles, err ) )
		{
			common->Warning( "packMapBake: verification failed for '%s': %s (keeping loose files)",
							 packOSPath.c_str(), err.c_str() );
			allSucceeded = false;
			continue;
		}

		if( !fileSystem->ReloadSmfPack( packName.c_str(), gameDir.c_str() ) )
		{
			common->Warning( "packMapBake: ReloadSmfPack failed for '%s' in '%s' (keeping loose files)",
							 packName.c_str(), gameDir.c_str() );
			allSucceeded = false;
			continue;
		}

		// ONLY AFTER write + verify + reload ALL succeed: delete the packed loose files.
		int removedLoose = 0;
		for( const CollectedLooseFile* lf : packLooseFiles )
		{
			for( const std::string& looseOS : lf->allLooseOSPaths )
			{
				if( smfpack::RemoveFile( looseOS ) )
				{
					++removedLoose;
				}
			}
		}

		// Best-effort removal of now-empty map GI leaf directories (never recursive, never fatal).
		TryRemoveEmptyDir( smfpack::JoinPath( baseGameDirOS, "env/maps/" + mapCanon ) );
		TryRemoveEmptyDir( smfpack::JoinPath( baseGameDirOS, "generated/images/env/maps/" + mapCanon ) );
		if( !saveGameDirOS.empty() )
		{
			TryRemoveEmptyDir( smfpack::JoinPath( saveGameDirOS, "env/maps/" + mapCanon ) );
			TryRemoveEmptyDir( smfpack::JoinPath( saveGameDirOS, "generated/images/env/maps/" + mapCanon ) );
		}

		fileSystem->ClearLayerSets();

		const int elapsedMs = Sys_Milliseconds() - packStartMs;
		const double mib    = static_cast<double>( stats.totalFileBytes ) / ( 1024.0 * 1024.0 );
		common->Printf( "packMapBake: packed %d files (pruned %d stale) for %s into %s (%.1f MiB) in %d ms; removed %d loose files\n",
						static_cast<int>( packLooseFiles.size() ),
						prunedStale,
						mapCanon.c_str(),
						packName.c_str(),
						mib,
						elapsedMs,
						removedLoose );
	}

	return allSucceeded;
}

CONSOLE_COMMAND( packMapBake, "pack loose map bake outputs into canonical .smf binary packs: packMapBake [map]", idCmdSystem::ArgCompletion_MapNameNoJson )
{
	const char* mapName = NULL;
	if( args.Argc() >= 2 && args.Argv( 1 )[ 0 ] != '\0' )
	{
		mapName = args.Argv( 1 );
	}
	else if( tr.primaryWorld != NULL && !tr.primaryWorld->mapName.IsEmpty() )
	{
		mapName = tr.primaryWorld->mapName.c_str();
	}
	else if( commonLocal.GetCurrentMapName() != NULL && commonLocal.GetCurrentMapName()[ 0 ] != '\0' )
	{
		mapName = commonLocal.GetCurrentMapName();
	}

	if( mapName == NULL || mapName[ 0 ] == '\0' )
	{
		common->Printf( "usage: packMapBake [map] (no map currently loaded)\n" );
		return;
	}

	FS_PackMapBakeToSmf( mapName, SMF_BAKE_ALL, true );
}
