/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2024-2026 Robert Beckebans

Deterministic SMF1 archive writer with load-time-only 64 KiB chunked LZ4-HC
compression, multi-threaded batch encoding, --release cache timestamp validation,
and 10-pack repack topology classification.

===========================================================================
*/

#include "SmfWriter.h"
#include "SmfPackIO.h"

#include "lz4.h"
#include "lz4hc.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <exception>
#include <new>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace smfpack
{

namespace
{

constexpr int64_t kMikkTSpaceBoundaryEpoch = 1451638800; // Model.cpp:374 (2016-01-01 10:00 UTC)

constexpr uint32_t kBimageMagicBFG = ( 'B' << 0 ) | ( 'I' << 8 ) | ( 'M' << 16 ) | ( 10u << 24 );
constexpr uint32_t kBimageMagicBC6 = ( 'B' << 0 ) | ( 'I' << 8 ) | ( 'M' << 16 ) | ( 11u << 24 );
constexpr uint32_t kBimageMagicBC7 = ( 'B' << 0 ) | ( 'I' << 8 ) | ( 'M' << 16 ) | ( 12u << 24 );
constexpr uint32_t kBswfMagic16    = ( 'B' << 24 ) | ( 'S' << 16 ) | ( 'W' << 8 ) | 16u;
constexpr uint32_t kBcmMagic100    = 0x424F0064u;
constexpr uint32_t kBcanimMagic100 = 0x41434264u;
constexpr uint32_t kBcanimMagic101 = 0x41434265u;

std::string StripExtension( const std::string& p )
{
	const size_t slash = p.find_last_of( '/' );
	const size_t dot   = p.find_last_of( '.' );
	if( dot == std::string::npos || ( slash != std::string::npos && dot < slash ) )
	{
		return p;
	}
	return p.substr( 0, dot );
}

// Validates embedded sourceTimestamp == expectedEpoch (and optional non-zero sourceLength) on a co-packed cache binary.
bool ValidateEmbeddedCacheTimestamp(
	const std::string& canonPath,
	const uint8_t* data,
	size_t len,
	int64_t expectedEpoch,
	const std::vector<uint64_t>& matchedSourceSizes,
	std::string& err )
{
	auto matchesSourceLength = [&]( uint64_t embeddedLen ) -> bool
	{
		if( embeddedLen == 0ULL || matchedSourceSizes.empty() )
		{
			return true;
		}
		for( uint64_t sz : matchedSourceSizes )
		{
			if( sz == embeddedLen )
			{
				return true;
			}
		}
		return false;
	};

	// 1. UBC1 container (offset 24 LE sourceTimestamp, offset 40 LE sourceLength; ONLY when UBC_FLAG_FROM_SOURCE_CACHE is set)
	if( len >= sizeof( UBC_MAGIC ) && std::memcmp( data, UBC_MAGIC, sizeof( UBC_MAGIC ) ) == 0 )
	{
		if( len < sizeof( ubcHeader_t ) )
		{
			err = "truncated UBC1 cache '" + canonPath + "'";
			return false;
		}
		ubcHeader_t uh{};
		std::memcpy( &uh, data, sizeof( uh ) );
		if( ( uh.containerFlags & UBC_FLAG_FROM_SOURCE_CACHE ) == 0u )
		{
			return true; // Direct-compile UBC1: never fail on sourceTimestamp
		}
		if( uh.sourceTimestamp != expectedEpoch )
		{
			err = "--release timestamp mismatch in UBC1 cache '" + canonPath +
			      "': embedded=" + std::to_string( uh.sourceTimestamp ) +
			      ", expected=" + std::to_string( expectedEpoch );
			return false;
		}
		if( !matchesSourceLength( uh.sourceLength ) )
		{
			err = "--release sourceLength mismatch in UBC1 cache '" + canonPath +
			      "': embedded=" + std::to_string( uh.sourceLength );
			return false;
		}
		return true;
	}

	const std::string ext = FileExtensionLower( canonPath );

	// 2. .bimage (offset 0..7 BE sourceFileTime, offset 8..11 BE headerMagic)
	if( ext == ".bimage" )
	{
		if( len < 12 )
		{
			err = "truncated .bimage cache '" + canonPath + "'";
			return false;
		}
		const uint32_t magic = ReadBE32( data + 8 );
		if( magic == kBimageMagicBFG || magic == kBimageMagicBC6 || magic == kBimageMagicBC7 )
		{
			const int64_t embedded = static_cast<int64_t>( ReadBE64( data ) );
			if( embedded != expectedEpoch )
			{
				err = "--release timestamp mismatch in .bimage cache '" + canonPath +
				      "': embedded=" + std::to_string( embedded ) +
				      ", expected=" + std::to_string( expectedEpoch );
				return false;
			}
		}
		return true;
	}

	// 3. .bswf (offset 0..3 BE magic, offset 4..11 BE timestamp)
	if( ext == ".bswf" )
	{
		if( len < 12 )
		{
			err = "truncated .bswf cache '" + canonPath + "'";
			return false;
		}
		const uint32_t magic = ReadBE32( data );
		if( magic == kBswfMagic16 )
		{
			const int64_t embedded = static_cast<int64_t>( ReadBE64( data + 4 ) );
			if( embedded != expectedEpoch )
			{
				err = "--release timestamp mismatch in .bswf cache '" + canonPath +
				      "': embedded=" + std::to_string( embedded ) +
				      ", expected=" + std::to_string( expectedEpoch );
				return false;
			}
		}
		return true;
	}

	// 4. .bcanim (v101 0x41434265 BE @ 4..11 sourceTimeStamp, @ 12..19 sourceLength; reject v100 0x41434264 when co-packed with source)
	if( ext == ".bcanim" )
	{
		if( len < 4 )
		{
			err = "truncated .bcanim cache '" + canonPath + "'";
			return false;
		}
		const uint32_t magic = ReadBE32( data );
		if( magic == kBcanimMagic100 )
		{
			err = "--release rejects legacy .bcanim v100 (0x41434264) when raw source is co-packed: '" + canonPath + "'";
			return false;
		}
		if( magic == kBcanimMagic101 )
		{
			if( len < 20 )
			{
				err = "truncated .bcanim v101 header in '" + canonPath + "'";
				return false;
			}
			const int64_t embedded = static_cast<int64_t>( ReadBE64( data + 4 ) );
			if( embedded != expectedEpoch )
			{
				err = "--release timestamp mismatch in .bcanim v101 cache '" + canonPath +
				      "': embedded=" + std::to_string( embedded ) +
				      ", expected=" + std::to_string( expectedEpoch );
				return false;
			}
			const uint64_t embeddedLen = ReadBE64( data + 12 );
			if( !matchesSourceLength( embeddedLen ) )
			{
				err = "--release sourceLength mismatch in .bcanim v101 cache '" + canonPath +
				      "': embedded=" + std::to_string( embeddedLen );
				return false;
			}
			return true;
		}
		err = "--release rejects unknown .bcanim magic (expected v101 0x41434265) in '" + canonPath + "'";
		return false;
	}

	// 5. Legacy .bproc ('PRO\x01'..'PRO\x06', optional flags in v6, numEntries BE, mapName LE-len string, mapTimeStamp BE)
	if( ext == ".bproc" )
	{
		if( len < 16 )
		{
			err = "truncated .bproc cache '" + canonPath + "'";
			return false;
		}
		const uint32_t magic = ReadBE32( data );
		if( ( magic & 0xFFFFFF00u ) == 0x50524F00u )
		{
			const uint8_t ver = static_cast<uint8_t>( magic & 0xFFu );
			size_t pos = 4;
			if( ver == 6u )
			{
				pos += 4; // bprocFlags BE
			}
			pos += 4; // numEntries BE
			if( pos + 4 > len )
			{
				err = "truncated .bproc mapName length in '" + canonPath + "'";
				return false;
			}
			const int32_t nameLen = static_cast<int32_t>( ReadLE32( data + pos ) );
			pos += 4;
			if( nameLen < 0 || nameLen > 4096 || pos + static_cast<size_t>( nameLen ) + 8 > len )
			{
				err = "corrupt .bproc mapName/timestamp header in '" + canonPath + "'";
				return false;
			}
			pos += static_cast<size_t>( nameLen );
			const int64_t embedded = static_cast<int64_t>( ReadBE64( data + pos ) );
			if( embedded != expectedEpoch )
			{
				err = "--release timestamp mismatch in .bproc cache '" + canonPath +
				      "': embedded=" + std::to_string( embedded ) +
				      ", expected=" + std::to_string( expectedEpoch );
				return false;
			}
		}
		return true;
	}

	// 6. Legacy BRM / BMDe / BCM (offset 4..11 BE timestamp)
	if( len >= 12 )
	{
		const uint32_t magic = ReadBE32( data );
		const bool isBrm  = ( ( magic & 0xFFFFFF00u ) == 0x42524D00u ); // 'B','R','M',ver
		const bool isBmde = ( ( magic & 0xFFFFFF00u ) == 0x424D4400u ); // 'B','M','D',ver
		const bool isBcm  = ( magic == kBcmMagic100 );                  // 0x424F0064
		if( isBrm || isBmde || isBcm )
		{
			const int64_t embedded = static_cast<int64_t>( ReadBE64( data + 4 ) );
			if( embedded != expectedEpoch )
			{
				err = "--release timestamp mismatch in legacy binary cache '" + canonPath +
				      "': embedded=" + std::to_string( embedded ) +
				      ", expected=" + std::to_string( expectedEpoch );
				return false;
			}
		}
	}

	return true;
}

bool ValidateDirectoryPrefixClashes( const std::vector<std::string>& sortedPaths, std::string& err )
{
	std::unordered_set<std::string> pathSet;
	pathSet.reserve( sortedPaths.size() * 2 + 1 );
	for( const std::string& p : sortedPaths )
	{
		pathSet.insert( p );
	}
	for( const std::string& p : sortedPaths )
	{
		for( size_t pos = 1; pos < p.size(); ++pos )
		{
			if( p[pos] == '/' && p[pos - 1] != '/' )
			{
				const std::string prefix = p.substr( 0, pos );
				if( pathSet.find( prefix ) != pathSet.end() )
				{
					err = "directory-prefix path clash between '" + prefix + "' and '" + p + "'";
					return false;
				}
			}
		}
	}
	return true;
}

} // namespace

bool IsVideoExtension( const std::string& canonPath )
{
	const std::string ext = FileExtensionLower( canonPath );
	return ext == ".bik" || ext == ".roq" || ext == ".mp4" || ext == ".webm";
}

bool IsForcedStoreExtension( const std::string& canonPath )
{
	const std::string ext = FileExtensionLower( canonPath );
	return ext == ".bimage" || ext == ".idwav" || ext == ".ogg" || ext == ".wav" ||
	       ext == ".wad" || ext == ".baas" || ext == ".bik" || ext == ".roq" ||
	       ext == ".mp4" || ext == ".webm" || ext == ".png" || ext == ".jpg" ||
	       ext == ".jpeg" || ext == ".webp" || ext == ".exr" || ext == ".hdr";
}

// WP-SMF §1.3 load-time-only compression allowlist: unknown binary blobs default safely to STORE.
bool IsLoadTimeCompressiblePath( const std::string& canonPath )
{
	if( IsForcedStoreExtension( canonPath ) )
	{
		return false;
	}
	const std::string ext = FileExtensionLower( canonPath );
	if( ext == ".map" || ext == ".proc" || ext == ".bproc" ||
		ext == ".cm" || ext == ".bcm" || ext == ".bcmodel" ||
		ext == ".nlw5" || ext == ".lightgrid" || ext == ".blightgrid" || ext == ".shprobes" ||
		ext == ".sndmesh" || ext == ".sndbake" || ext == ".sndmanifest" || ext == ".bpvs" || ext == ".bmap" ||
		ext == ".bmd5mesh" || ext == ".bmd5anim" || ext == ".md5mesh" || ext == ".md5anim" ||
		ext == ".md5camera" || ext == ".bcanim" ||
		ext == ".blwo" || ext == ".lwo" || ext == ".base" || ext == ".ase" ||
		ext == ".bma" || ext == ".ma" || ext == ".bobj" || ext == ".obj" ||
		ext == ".bglb" || ext == ".bgltf" || ext == ".glb" || ext == ".gltf" ||
		ext == ".mtr" || ext == ".def" || ext == ".script" || ext == ".skin" ||
		ext == ".sndshd" || ext == ".fx" || ext == ".prt" || ext == ".bprt" ||
		ext == ".af" || ext == ".pda" || ext == ".decl" ||
		ext == ".gui" || ext == ".bgui" || ext == ".swf" || ext == ".bswf" ||
		ext == ".lang" || ext == ".cfg" || ext == ".preload" || ext == ".manifest" ||
		ext == ".txt" || ext == ".json" || ext == ".xml" || ext == ".csv" ||
		ext == ".acoustics" || ext == ".mapgraph" ||
		ext == ".vfp" || ext == ".glsl" || ext == ".hlsl" || ext == ".inc" || ext == ".fnt" )
	{
		return true;
	}
	if( StartsWithCI( ext, ".aas" ) ) // text .aas48/.aas96/.aas_guardian (never .baas)
	{
		return true;
	}
	if( ext == ".bin" && ( StartsWithCI( canonPath, "renderprogs2/" ) || StartsWithCI( canonPath, "env/" ) ) )
	{
		return true;
	}
	if( ext == ".dat" && StartsWithCI( canonPath, "newfonts/" ) )
	{
		return true;
	}
	return false;
}

bool IsCacheableRawSourcePath( const std::string& canonPath )
{
	const std::string ext = FileExtensionLower( canonPath );
	if( ext == ".png" || ext == ".tga" || ext == ".jpg" || ext == ".jpeg" ||
		ext == ".dds" || ext == ".mtr" || ext == ".json" ||
		ext == ".glb" || ext == ".gltf" || ext == ".map" ||
		ext == ".proc" || ext == ".cm" || ext == ".swf" ||
		ext == ".lwo" || ext == ".ase" || ext == ".obj" || ext == ".ma" ||
		ext == ".lightgrid" )
	{
		return true;
	}
	if( ext == ".exr" && !StartsWithCI( canonPath, "env/maps/" ) )
	{
		return true;
	}
	if( StartsWithCI( ext, ".md5" ) ) // .md5mesh, .md5anim, .md5camera
	{
		return true;
	}
	return false;
}

bool IsModelSourcePath( const std::string& canonPath )
{
	const std::string ext = FileExtensionLower( canonPath );
	return ext == ".lwo" || ext == ".ase" || ext == ".obj" || ext == ".ma" ||
	       ext == ".md5mesh" || ext == ".glb" || ext == ".gltf";
}

bool IsPagedUbc1Payload( const uint8_t* data, size_t len ) noexcept
{
	if( data == nullptr || len < sizeof( ubcHeader_t ) )
	{
		return false;
	}
	if( std::memcmp( data, UBC_MAGIC, sizeof( UBC_MAGIC ) ) != 0 )
	{
		return false;
	}
	ubcHeader_t hdr{};
	std::memcpy( &hdr, data, sizeof( hdr ) );
	if( ( hdr.containerFlags & UBC_FLAG_PAGED_SECTIONS ) != 0u )
	{
		return true;
	}
	if( hdr.numSections > 0u && hdr.numSections <= UBC_MAX_SECTIONS )
	{
		const size_t dirBytes = static_cast<size_t>( hdr.numSections ) * sizeof( ubcSectionEntry_t );
		if( sizeof( ubcHeader_t ) + dirBytes <= len )
		{
			for( uint16_t s = 0; s < hdr.numSections; ++s )
			{
				ubcSectionEntry_t sec{};
				std::memcpy( &sec, data + sizeof( ubcHeader_t ) + static_cast<size_t>( s ) * sizeof( sec ), sizeof( sec ) );
				if( ( sec.flags & UBC_SEC_FLAG_ALIGN_4K ) != 0u )
				{
					return true;
				}
			}
		}
	}
	return false;
}

std::vector<std::string> CandidateRawSourcesForCache( const std::string& canonCachePath )
{
	std::vector<std::string> out;
	if( !StartsWithCI( canonCachePath, "generated/" ) )
	{
		return out;
	}

	auto emitGltfPrefixCandidates = [&]( const std::string& stem )
	{
		const size_t slashPos = stem.find_last_of( '/' );
		std::string cur = stem;
		while( true )
		{
			out.push_back( cur + ".glb" );
			out.push_back( cur + ".gltf" );
			const size_t dotPos = cur.find_last_of( '.' );
			if( dotPos == std::string::npos || ( slashPos != std::string::npos && dotPos <= slashPos + 1 ) || dotPos == 0 )
			{
				break;
			}
			cur.resize( dotPos );
		}
	};

	const std::string ext = FileExtensionLower( canonCachePath );

	if( ext == ".bimage" && StartsWithCI( canonCachePath, "generated/images/" ) )
	{
		std::string stem = StripExtension( canonCachePath.substr( 17 ) );
		const size_t hashPos = stem.find( '#' );
		if( hashPos != std::string::npos )
		{
			stem.resize( hashPos );
		}
		if( !stem.empty() )
		{
			static const char* const kImgExts[] = { ".tga", ".png", ".jpg", ".jpeg", ".dds", ".exr" };
			for( const char* e : kImgExts )
			{
				out.push_back( stem + e );
			}
			out.push_back( stem );
			// Cubemap face suffixes (Image_files.cpp:1268)
			static const char* const kCubeFaces[] = {
				"_px", "_nx", "_py", "_ny", "_pz", "_nz",
				"_forward", "_back", "_left", "_right", "_up", "_down"
			};
			for( const char* face : kCubeFaces )
			{
				for( const char* e : kImgExts )
				{
					out.push_back( stem + face + e );
				}
			}
		}
		return out;
	}

	if( ext == ".bswf" && StartsWithCI( canonCachePath, "generated/swf/" ) )
	{
		const std::string stem = StripExtension( canonCachePath.substr( 14 ) );
		out.push_back( "swf/" + stem + ".swf" );
		out.push_back( stem + ".swf" );
		out.push_back( "swf/" + stem + ".json" );
		out.push_back( stem + ".json" );
		return out;
	}

	if( ext == ".bproc" && StartsWithCI( canonCachePath, "generated/maps/" ) )
	{
		const std::string stem = StripExtension( canonCachePath.substr( 10 ) ); // keeps "maps/..."
		out.push_back( stem + ".proc" );
		return out;
	}

	if( ext == ".bcm" && StartsWithCI( canonCachePath, "generated/maps/" ) )
	{
		const std::string stem = StripExtension( canonCachePath.substr( 10 ) ); // keeps "maps/..."
		out.push_back( stem + ".cm" );
		return out;
	}

	if( ext == ".bcmodel" && StartsWithCI( canonCachePath, "generated/collision/" ) )
	{
		const std::string stem = StripExtension( canonCachePath.substr( 20 ) );
		out.push_back( stem + ".lwo" );
		out.push_back( stem + ".ase" );
		out.push_back( stem + ".ma" );
		out.push_back( stem + ".obj" );
		out.push_back( stem + ".md5mesh" );
		emitGltfPrefixCandidates( stem );
		return out;
	}

	if( ext == ".bcanim" && StartsWithCI( canonCachePath, "generated/cameraanim/" ) )
	{
		const std::string stem = StripExtension( canonCachePath.substr( 21 ) );
		out.push_back( stem + ".md5camera" );
		emitGltfPrefixCandidates( stem );
		out.push_back( stem );
		return out;
	}

	if( ext == ".bmd5anim" && StartsWithCI( canonCachePath, "generated/anim/" ) )
	{
		std::string stem = StripExtension( canonCachePath.substr( 15 ) );
		out.push_back( stem + ".md5anim" );
		if( EndsWithCI( stem, ".g2" ) && stem.size() > 3 )
		{
			emitGltfPrefixCandidates( stem.substr( 0, stem.size() - 3 ) );
		}
		else
		{
			emitGltfPrefixCandidates( stem );
		}
		return out;
	}

	if( StartsWithCI( canonCachePath, "generated/rendermodels/" ) || StartsWithCI( canonCachePath, "generated/models/" ) )
	{
		const size_t prefixLen = StartsWithCI( canonCachePath, "generated/rendermodels/" ) ? 23 : 17;
		const std::string stem = StripExtension( canonCachePath.substr( prefixLen ) );
		if( ext == ".blwo" )          out.push_back( stem + ".lwo" );
		else if( ext == ".base" )     out.push_back( stem + ".ase" );
		else if( ext == ".bma" )      out.push_back( stem + ".ma" );
		else if( ext == ".bobj" )     out.push_back( stem + ".obj" );
		else if( ext == ".bflt" )     out.push_back( stem + ".flt" );
		else if( ext == ".bmd5mesh" ) out.push_back( stem + ".md5mesh" );
		else if( ext == ".bglb" || ext == ".bgltf" )
		{
			emitGltfPrefixCandidates( stem );
		}
		return out;
	}

	if( ext == ".blightgrid" )
	{
		const std::string stem = StripExtension( canonCachePath.substr( 10 ) );
		out.push_back( stem + ".lightgrid" );
		return out;
	}

	return out;
}

std::string ClassifyBasePackName( const std::string& canonPath )
{
	const std::string ext = FileExtensionLower( canonPath );

	// 1. Doom Classic WADs -> 70_classic.smf
	if( ext == ".wad" || StartsWithCI( canonPath, "wads/" ) )
	{
		return "70_classic.smf";
	}

	// 2. Video -> 60_video.smf
	if( IsVideoExtension( canonPath ) )
	{
		return "60_video.smf";
	}

	// 3. Audio -> 30_audio.smf (sound/*.sndshd goes to 00_boot.smf)
	if( ext == ".idwav" || ext == ".wav" || ext == ".ogg" || StartsWithCI( canonPath, "classicmusic/" ) )
	{
		return "30_audio.smf";
	}

	// 4. Maps -> 50_maps_base.smf / 51_maps_d3xp.smf / 52_maps_d3le.smf
	const bool isMapExt =
		ext == ".map" || ext == ".proc" || ext == ".bproc" ||
		ext == ".cm" || ext == ".bcm" || ext == ".baas" ||
		StartsWithCI( ext, ".aas" ) || ext == ".nlw5" ||
		ext == ".sndmesh" || ext == ".sndbake" || ext == ".sndmanifest" || ext == ".bpvs" || ext == ".bmap";
	if( isMapExt && ( StartsWithCI( canonPath, "maps/" ) || StartsWithCI( canonPath, "generated/maps/" ) ) )
	{
		const std::string base = BaseName( canonPath );
		if( StartsWithCI( base, "le_" ) || canonPath.find( "/d3le/" ) != std::string::npos )
		{
			return "52_maps_d3le.smf";
		}
		if( StartsWithCI( base, "erebus" ) || StartsWithCI( base, "phobos" ) ||
			StartsWithCI( base, "deltax" ) || base == "hell.map" ||
			StartsWithCI( base, "hell." ) || StartsWithCI( base, "d3xp" ) ||
			canonPath.find( "/d3xp/" ) != std::string::npos )
		{
			return "51_maps_d3xp.smf";
		}
		return "50_maps_base.smf";
	}

	// 5. GI light data -> 25_gi_lightdata.smf
	if( StartsWithCI( canonPath, "generated/images/env/" ) ||
		StartsWithCI( canonPath, "env/" ) ||
		ext == ".lightgrid" || ext == ".blightgrid" || ext == ".shprobes" )
	{
		return "25_gi_lightdata.smf";
	}

	// 6. Boot-priority font textures & UI assets -> 00_boot.smf
	if( StartsWithCI( canonPath, "newfonts/" ) ||
		StartsWithCI( canonPath, "generated/images/newfonts/" ) ||
		StartsWithCI( canonPath, "generated/swf/" ) ||
		StartsWithCI( canonPath, "generated/guis/" ) ||
		StartsWithCI( canonPath, "generated/particles/" ) )
	{
		return "00_boot.smf";
	}

	// 7. Textures -> 20_textures.smf
	if( ext == ".bimage" || ext == ".tga" || ext == ".png" ||
		ext == ".jpg" || ext == ".jpeg" || ext == ".webp" ||
		ext == ".dds" || ext == ".exr" || ext == ".hdr" )
	{
		return "20_textures.smf";
	}

	// 8. Models, anims & collision models -> 40_models.smf
	if( ext == ".bmd5mesh" || ext == ".bmd5anim" || ext == ".md5mesh" || ext == ".md5anim" ||
		ext == ".blwo" || ext == ".lwo" || ext == ".base" || ext == ".ase" ||
		ext == ".bma" || ext == ".ma" || ext == ".bobj" || ext == ".obj" ||
		ext == ".bglb" || ext == ".bgltf" || ext == ".glb" || ext == ".gltf" ||
		ext == ".bcmodel" || ext == ".md5camera" || ext == ".bcanim" ||
		StartsWithCI( canonPath, "generated/rendermodels/" ) ||
		StartsWithCI( canonPath, "generated/anim/" ) ||
		StartsWithCI( canonPath, "generated/collision/" ) ||
		StartsWithCI( canonPath, "generated/cameraanim/" ) )
	{
		return "40_models.smf";
	}

	// 9. Everything else (decls, scripts, shaders, configs, lang, guis, preloads, manifests) -> 00_boot.smf
	return "00_boot.smf";
}

bool EncodeLz4ChunkedPayload(
	const uint8_t* rawData,
	size_t rawLen,
	std::vector<uint8_t>& outEncoded )
{
	if( rawData == nullptr || rawLen < 256 || static_cast<uint64_t>( rawLen ) > SMF_MAX_COMPRESSED_ENTRY_BYTES )
	{
		return false;
	}

	const uint32_t numChunks = static_cast<uint32_t>( ( static_cast<uint64_t>( rawLen ) + ( SMF_LZ4_CHUNK_BYTES - 1ULL ) ) / SMF_LZ4_CHUNK_BYTES );
	const size_t tableBytes  = 8u + ( static_cast<size_t>( numChunks ) + 1u ) * 4u;

	std::vector<uint32_t> chunkOffsets( static_cast<size_t>( numChunks ) + 1u );
	chunkOffsets[0] = static_cast<uint32_t>( tableBytes );

	std::vector<uint8_t> encoded;
	encoded.reserve( tableBytes + rawLen );
	encoded.resize( tableBytes, 0u );

	alignas( 64 ) uint8_t compBuf[SMF_LZ4_CHUNK_BYTES];

	for( uint32_t k = 0; k < numChunks; ++k )
	{
		const size_t chunkOff = static_cast<size_t>( k ) * SMF_LZ4_CHUNK_BYTES;
		const uint32_t rawChunkLen = ( k + 1u < numChunks )
			? SMF_LZ4_CHUNK_BYTES
			: static_cast<uint32_t>( rawLen - chunkOff );
		const uint8_t* chunkSrc = rawData + chunkOff;

		// Strict '<' rule: write LZ4-HC bytes ONLY IF 0 < compLen < rawChunkLen; else write raw verbatim!
		int compLen = 0;
		if( rawChunkLen > 1u )
		{
			compLen = LZ4_compress_HC(
				reinterpret_cast<const char*>( chunkSrc ),
				reinterpret_cast<char*>( compBuf ),
				static_cast<int>( rawChunkLen ),
				static_cast<int>( rawChunkLen - 1u ),
				9 );
		}

		if( compLen > 0 && static_cast<uint32_t>( compLen ) < rawChunkLen )
		{
			encoded.insert( encoded.end(), compBuf, compBuf + static_cast<size_t>( compLen ) );
		}
		else
		{
			encoded.insert( encoded.end(), chunkSrc, chunkSrc + static_cast<size_t>( rawChunkLen ) );
		}

		if( encoded.size() > 0xFFFFFFFFULL )
		{
			return false;
		}
		chunkOffsets[k + 1u] = static_cast<uint32_t>( encoded.size() );
	}

	const uint64_t storedSize = static_cast<uint64_t>( encoded.size() );
	const uint64_t uncompSize = static_cast<uint64_t>( rawLen );

	// Keep SMF_COMP_LZ4_CHUNKED ONLY IF <= 85% of raw size AND >= 64 B saved!
	if( storedSize < 17ULL ||
		storedSize > ( uncompSize * 85ULL ) / 100ULL ||
		uncompSize - storedSize < 64ULL )
	{
		return false;
	}

	WriteLE32( encoded.data(), SMF_LZ4_CHUNK_BYTES );
	WriteLE32( encoded.data() + 4, numChunks );
	for( uint32_t i = 0; i <= numChunks; ++i )
	{
		WriteLE32( encoded.data() + 8u + static_cast<size_t>( i ) * 4u, chunkOffsets[i] );
	}

	outEncoded = std::move( encoded );
	return true;
}

int WriteSmfPack(
	const std::string& outPath,
	const IngestResult& input,
	const PackOptions& opts,
	PackStats* outStats,
	std::string& err )
{
	if( opts.timestampMode == TimestampMode::FixedEpoch && opts.fixedEpoch <= 0 )
	{
		err = "--timestamp <epoch> must be a positive UTC integer";
		return 2;
	}

	// Collect all canonical paths sorted strictly ascending by unsigned-byte SmfComparePath
	std::vector<const SourceEntry*> sorted;
	sorted.reserve( input.entries.size() );
	for( const auto& kv : input.entries )
	{
		sorted.push_back( &kv.second );
	}
	if( sorted.size() > SMF_MAX_ENTRIES )
	{
		err = "entry count exceeds SMF_MAX_ENTRIES (" + std::to_string( SMF_MAX_ENTRIES ) + ")";
		return 2;
	}

	std::sort( sorted.begin(), sorted.end(), []( const SourceEntry* a, const SourceEntry* b )
	{
		return SmfComparePath(
			a->canonPath.data(), static_cast<uint16_t>( a->canonPath.size() ),
			b->canonPath.data(), static_cast<uint16_t>( b->canonPath.size() ) ) < 0;
	} );

	// Validate path normalization, video policy, --timestamp 0 policy, MikkTSpace warning, and dir-prefix clashes
	std::vector<std::string> sortedNames;
	sortedNames.reserve( sorted.size() );
	std::unordered_map<std::string, uint64_t> allPathSizes;
	allPathSizes.reserve( sorted.size() * 2 + 1 );

	char normBuf[SMF_MAX_PATH_LEN + 1u];
	for( const SourceEntry* se : sorted )
	{
		uint16_t normLen = 0;
		if( !SmfNormalizePath( se->canonPath.data(), se->canonPath.size(), normBuf, sizeof( normBuf ), &normLen ) ||
			normLen != se->canonPath.size() ||
			std::memcmp( normBuf, se->canonPath.data(), normLen ) != 0 )
		{
			err = "non-canonical or invalid entry path: '" + se->canonPath + "'";
			return 2;
		}
		if( !opts.includeVideo && IsVideoExtension( se->canonPath ) )
		{
			err = "refusing to pack video file '" + se->canonPath + "' without --include-video";
			return 2;
		}
		if( opts.timestampMode == TimestampMode::Zero && !opts.allowZeroSourceTimestamp && IsCacheableRawSourcePath( se->canonPath ) )
		{
			err = "--timestamp 0 rejected because cacheable raw source '" + se->canonPath +
			      "' is present (use --timestamp <epoch> or --allow-zero-source-timestamp)";
			return 2;
		}
		if( opts.timestampMode == TimestampMode::FixedEpoch && IsModelSourcePath( se->canonPath ) && se->timestamp > 0 )
		{
			const bool wasPost2016 = ( se->timestamp > kMikkTSpaceBoundaryEpoch );
			const bool nowPost2016 = ( opts.fixedEpoch > kMikkTSpaceBoundaryEpoch );
			if( wasPost2016 != nowPost2016 )
			{
				std::fprintf( stderr,
					"smfpack warning: --timestamp %lld crosses MikkTSpace boundary (%lld) for model source '%s' (original mtime %lld)\n",
					static_cast<long long>( opts.fixedEpoch ),
					static_cast<long long>( kMikkTSpaceBoundaryEpoch ),
					se->canonPath.c_str(),
					static_cast<long long>( se->timestamp ) );
			}
		}
		sortedNames.push_back( se->canonPath );
		allPathSizes.emplace( se->canonPath, se->uncompressedSize );
	}

	if( !ValidateDirectoryPrefixClashes( sortedNames, err ) )
	{
		return 2;
	}

	// Build map canonPath -> sortedIndex for --ordered layout
	const uint32_t entryCount = static_cast<uint32_t>( sorted.size() );
	std::vector<uint32_t> payloadOrder;
	payloadOrder.reserve( entryCount );

	if( opts.orderedLayout && entryCount > 0u )
	{
		std::map<std::string, uint32_t> pathToIdx;
		for( uint32_t i = 0; i < entryCount; ++i )
		{
			pathToIdx.emplace( sorted[i]->canonPath, i );
		}
		std::vector<uint8_t> placed( entryCount, 0u );
		for( const std::string& p : input.inputOrder )
		{
			auto it = pathToIdx.find( p );
			if( it != pathToIdx.end() && placed[it->second] == 0u )
			{
				placed[it->second] = 1u;
				payloadOrder.push_back( it->second );
			}
		}
		for( uint32_t i = 0; i < entryCount; ++i )
		{
			if( placed[i] == 0u )
			{
				payloadOrder.push_back( i );
			}
		}
	}
	else
	{
		for( uint32_t i = 0; i < entryCount; ++i )
		{
			payloadOrder.push_back( i );
		}
	}

	// Pre-compute stringPool and index layout (known before writing payloads!)
	std::vector<char> stringPool;
	std::vector<uint32_t> nameOffsets( entryCount, 0u );
	uint64_t totalStrBytes = 0;
	for( uint32_t i = 0; i < entryCount; ++i )
	{
		totalStrBytes += sorted[i]->canonPath.size() + 1u;
	}
	if( totalStrBytes > SMF_MAX_INDEX_BYTES )
	{
		err = "stringPool exceeds SMF_MAX_INDEX_BYTES";
		return 2;
	}
	stringPool.reserve( static_cast<size_t>( totalStrBytes ) );
	for( uint32_t i = 0; i < entryCount; ++i )
	{
		nameOffsets[i] = static_cast<uint32_t>( stringPool.size() );
		const std::string& p = sorted[i]->canonPath;
		stringPool.insert( stringPool.end(), p.begin(), p.end() );
		stringPool.push_back( '\0' );
	}

	const uint32_t stringPoolBytes = static_cast<uint32_t>( stringPool.size() );
	smfIndexLayout_t layout{};
	if( !SmfComputeIndexLayout( entryCount, stringPoolBytes, layout ) )
	{
		err = "failed to compute SMF index layout";
		return 2;
	}

	const uint64_t dataStartOffset = layout.minDataStartOffset;

	// Open atomic output writer and reserve [0 .. dataStartOffset) with 0x00 bytes
	AtomicFileWriter writer;
	if( !writer.Open( outPath, err ) )
	{
		return 2;
	}
	if( !writer.WriteZeros( dataStartOffset, err ) )
	{
		return 2;
	}

	std::vector<smfEntry_t> entries( entryCount );
	if( !entries.empty() )
	{
		std::memset( entries.data(), 0, entries.size() * sizeof( smfEntry_t ) );
	}

	PackStats stats{};
	stats.entryCount = entryCount;
	stats.indexBytes = layout.indexBytes;

	bool anyNonZeroTimestamp = false;

	// Per-entry encoded work item (processed in parallel batches, written in deterministic payloadOrder!)
	struct EncodedWorkItem
	{
		uint32_t             sortedIdx       = 0;
		uint64_t             uncompressedLen = 0;
		uint32_t             uncompressedCRC = 0;
		uint32_t             storedCRC       = 0;
		int64_t              timestamp       = 0;
		uint8_t              compression     = SMF_COMP_NONE;
		uint8_t              flags           = 0;
		std::vector<uint8_t> payload;
		bool                 ok              = true;
		std::string          error;
	};

	const unsigned numThreads = std::max<unsigned>( 1u, std::min<unsigned>( opts.threads, 32u ) );
	constexpr uint64_t kStreamStoreThreshold = 64ULL * 1024ULL * 1024ULL;

	auto resolveTimestamp = [&]( const SourceEntry& se ) -> int64_t
	{
		if( opts.timestampMode == TimestampMode::FixedEpoch )
		{
			return opts.fixedEpoch;
		}
		if( opts.timestampMode == TimestampMode::Preserve )
		{
			return ( se.timestamp > 0 ) ? se.timestamp : 0;
		}
		return 0;
	};

	auto shouldStreamDirectStore = [&]( const SourceEntry& se ) -> bool
	{
		if( se.uncompressedSize < kStreamStoreThreshold )
		{
			return false;
		}
		const bool mustStore =
			opts.forceNoCompression ||
			se.uncompressedSize > SMF_MAX_COMPRESSED_ENTRY_BYTES ||
			!IsLoadTimeCompressiblePath( se.canonPath );
		return mustStore;
	};

	auto encodeOne = [&]( uint32_t sortedIdx, EncodedWorkItem& out )
	{
		out.sortedIdx = sortedIdx;
		const SourceEntry& se = *sorted[sortedIdx];
		try
		{
			std::vector<uint8_t> raw;
			if( !ReadSourceEntryBytes( se, raw, out.error ) )
			{
				out.ok = false;
				return;
			}

			out.timestamp = resolveTimestamp( se );

			// Under --release --timestamp <epoch>, verify embedded sourceTimestamp (and optional sourceLength)
			// strictly on caches whose raw source path is ALSO present in this pack.
			if( opts.releaseMode && opts.timestampMode == TimestampMode::FixedEpoch )
			{
				const std::vector<std::string> candidates = CandidateRawSourcesForCache( se.canonPath );
				std::vector<uint64_t> matchedSizes;
				for( const std::string& cand : candidates )
				{
					auto it = allPathSizes.find( cand );
					if( it != allPathSizes.end() )
					{
						matchedSizes.push_back( it->second );
					}
				}
				if( !matchedSizes.empty() )
				{
					if( !ValidateEmbeddedCacheTimestamp( se.canonPath, raw.data(), raw.size(), opts.fixedEpoch, matchedSizes, out.error ) )
					{
						out.ok = false;
						return;
					}
				}
			}

			out.uncompressedLen = static_cast<uint64_t>( raw.size() );
			if( raw.empty() )
			{
				out.uncompressedCRC = 0u;
				out.storedCRC       = 0u;
				out.compression     = SMF_COMP_NONE;
				out.flags           = 0u;
				out.payload.clear();
				return;
			}

			out.uncompressedCRC = UbcCRC32( raw.data(), raw.size() );

			const bool isUbc1      = ( raw.size() >= 4 && std::memcmp( raw.data(), UBC_MAGIC, sizeof( UBC_MAGIC ) ) == 0 );
			const bool isPagedUbc1 = isUbc1 && IsPagedUbc1Payload( raw.data(), raw.size() );
			if( isUbc1 )
			{
				out.flags |= SMF_ENTRY_UBC1;
			}

			// WP-SMF §1.3 allowlist: only compress approved load-time classes (non-paged, >= 256 B, <= 0x7E000000)
			const bool forcedStore =
				opts.forceNoCompression ||
				raw.size() < 256 ||
				out.uncompressedLen > SMF_MAX_COMPRESSED_ENTRY_BYTES ||
				!IsLoadTimeCompressiblePath( se.canonPath ) ||
				isPagedUbc1;

			std::vector<uint8_t> encoded;
			if( !forcedStore && EncodeLz4ChunkedPayload( raw.data(), raw.size(), encoded ) )
			{
				out.compression = SMF_COMP_LZ4_CHUNKED;
				out.storedCRC   = UbcCRC32( encoded.data(), encoded.size() );
				out.payload     = std::move( encoded );
			}
			else
			{
				out.compression = SMF_COMP_NONE;
				out.storedCRC   = out.uncompressedCRC;
				out.payload     = std::move( raw );
			}

			const std::string ext = FileExtensionLower( se.canonPath );
			const bool needs4k =
				( out.compression == SMF_COMP_NONE && out.uncompressedLen >= 262144ULL ) ||
				ext == ".bik" || ext == ".roq" || ext == ".baas" ||
				isPagedUbc1;
			if( needs4k )
			{
				out.flags |= SMF_ENTRY_ALIGN_4K;
			}
		}
		catch( const std::bad_alloc& )
		{
			out.ok    = false;
			out.error = "out of memory encoding '" + se.canonPath + "'";
		}
		catch( const std::exception& ex )
		{
			out.ok    = false;
			out.error = std::string( "exception encoding '" ) + se.canonPath + "': " + ex.what();
		}
	};

	// Stream payloads in bounded batches so peak RAM stays modest even for multi-GiB repacks
	constexpr uint64_t kBatchBudgetBytes = 64ULL * 1024ULL * 1024ULL;
	constexpr size_t   kBatchMaxItems    = 256u;

	size_t cursor = 0;
	while( cursor < payloadOrder.size() )
	{
		// Stream large (>= 64 MiB) forced-STORE entries directly in O(64 KiB) RAM (supports up to 16 GiB STORE)
		if( shouldStreamDirectStore( *sorted[payloadOrder[cursor]] ) )
		{
			const uint32_t idx = payloadOrder[cursor];
			const SourceEntry& se = *sorted[idx];
			smfEntry_t& e = entries[idx];

			const int64_t ts = resolveTimestamp( se );
			if( ts > 0 )
			{
				anyNonZeroTimestamp = true;
			}

			// >= 64 MiB STORE entries always satisfy >= 256 KiB -> 4 KiB aligned
			const uint64_t curPos  = writer.Tell();
			const uint64_t aligned = UbcAlignUp( curPos, SMF_PAGE_ALIGN );
			if( aligned > curPos && !writer.WriteZeros( aligned - curPos, err ) )
			{
				writer.Abort();
				return 2;
			}

			uint32_t crc       = UbcCRC32_Init();
			uint64_t totalRead = 0;
			uint8_t  headBuf[4096];
			size_t   headGot   = 0;

			const bool streamOk = StreamSourceEntry( se, [&]( const uint8_t* data, size_t len, std::string& serr ) -> bool
			{
				if( headGot < sizeof( headBuf ) )
				{
					const size_t take = std::min( len, sizeof( headBuf ) - headGot );
					std::memcpy( headBuf + headGot, data, take );
					headGot += take;
				}
				crc = UbcCRC32_Update( crc, data, len );
				totalRead += static_cast<uint64_t>( len );
				return writer.Write( data, len, serr );
			}, err );
			if( !streamOk || totalRead != se.uncompressedSize )
			{
				if( err.empty() )
				{
					err = "streamed byte count mismatch for '" + se.canonPath + "'";
				}
				writer.Abort();
				return 2;
			}

			if( opts.releaseMode && opts.timestampMode == TimestampMode::FixedEpoch )
			{
				const std::vector<std::string> candidates = CandidateRawSourcesForCache( se.canonPath );
				std::vector<uint64_t> matchedSizes;
				for( const std::string& cand : candidates )
				{
					auto it = allPathSizes.find( cand );
					if( it != allPathSizes.end() )
					{
						matchedSizes.push_back( it->second );
					}
				}
				if( !matchedSizes.empty() && !ValidateEmbeddedCacheTimestamp( se.canonPath, headBuf, headGot, opts.fixedEpoch, matchedSizes, err ) )
				{
					writer.Abort();
					return 2;
				}
			}

			const uint32_t finalCrc = UbcCRC32_Finish( crc );
			uint8_t flags = SMF_ENTRY_ALIGN_4K;
			if( headGot >= 4 && std::memcmp( headBuf, UBC_MAGIC, sizeof( UBC_MAGIC ) ) == 0 )
			{
				flags |= SMF_ENTRY_UBC1;
			}

			e.dataOffset        = aligned;
			e.uncompressedSize  = totalRead;
			e.storedSize        = totalRead;
			e.timestamp         = ts;
			e.nameOffset        = nameOffsets[idx];
			e.uncompressedCRC32 = finalCrc;
			e.storedCRC32       = finalCrc;
			e.nameLen           = static_cast<uint16_t>( se.canonPath.size() );
			e.compression       = SMF_COMP_NONE;
			e.flags             = flags;

			stats.totalUncompressed  += e.uncompressedSize;
			stats.totalStoredPayload += e.storedSize;
			stats.storeEntries++;
			stats.align4kEntries++;
			if( ( flags & SMF_ENTRY_UBC1 ) != 0u )
			{
				stats.ubc1Entries++;
			}

			++cursor;
			continue;
		}

		size_t batchEnd = cursor;
		uint64_t batchBytes = 0;
		while( batchEnd < payloadOrder.size() && ( batchEnd - cursor ) < kBatchMaxItems )
		{
			if( batchEnd > cursor && shouldStreamDirectStore( *sorted[payloadOrder[batchEnd]] ) )
			{
				break;
			}
			const uint64_t sz = sorted[payloadOrder[batchEnd]]->uncompressedSize;
			if( batchEnd > cursor && batchBytes + sz > kBatchBudgetBytes )
			{
				break;
			}
			batchBytes += sz;
			++batchEnd;
		}

		const size_t batchCount = batchEnd - cursor;
		std::vector<EncodedWorkItem> batch( batchCount );

		if( numThreads <= 1u || batchCount <= 1u )
		{
			for( size_t i = 0; i < batchCount; ++i )
			{
				encodeOne( payloadOrder[cursor + i], batch[i] );
			}
		}
		else
		{
			std::atomic<size_t> nextIdx{ 0 };
			const unsigned workerCount = static_cast<unsigned>( std::min<size_t>( numThreads, batchCount ) );
			std::vector<std::thread> workers;
			workers.reserve( workerCount );
			for( unsigned t = 0; t < workerCount; ++t )
			{
				workers.emplace_back( [&]()
				{
					while( true )
					{
						const size_t idx = nextIdx.fetch_add( 1, std::memory_order_relaxed );
						if( idx >= batchCount )
						{
							break;
						}
						encodeOne( payloadOrder[cursor + idx], batch[idx] );
					}
				} );
			}
			for( std::thread& w : workers )
			{
				w.join();
			}
		}

		// Write batch sequentially in deterministic payloadOrder
		for( size_t i = 0; i < batchCount; ++i )
		{
			EncodedWorkItem& item = batch[i];
			if( !item.ok )
			{
				err = item.error;
				writer.Abort();
				return 2;
			}

			const uint32_t idx = item.sortedIdx;
			smfEntry_t& e = entries[idx];
			e.uncompressedSize  = item.uncompressedLen;
			e.storedSize        = static_cast<uint64_t>( item.payload.size() );
			e.timestamp         = item.timestamp;
			e.nameOffset        = nameOffsets[idx];
			e.uncompressedCRC32 = item.uncompressedCRC;
			e.storedCRC32       = item.storedCRC;
			e.nameLen           = static_cast<uint16_t>( sorted[idx]->canonPath.size() );
			e.compression       = item.compression;
			e.flags             = item.flags;

			if( item.timestamp > 0 )
			{
				anyNonZeroTimestamp = true;
			}

			if( e.storedSize > 0ULL )
			{
				const uint64_t align   = ( ( e.flags & SMF_ENTRY_ALIGN_4K ) != 0u ) ? SMF_PAGE_ALIGN : SMF_DEFAULT_ALIGN;
				const uint64_t curPos  = writer.Tell();
				const uint64_t aligned = UbcAlignUp( curPos, align );
				if( aligned > curPos && !writer.WriteZeros( aligned - curPos, err ) )
				{
					writer.Abort();
					return 2;
				}
				e.dataOffset = aligned;
				if( !writer.Write( item.payload.data(), item.payload.size(), err ) )
				{
					writer.Abort();
					return 2;
				}
			}
			else
			{
				e.dataOffset = 0ULL;
			}

			stats.totalUncompressed  += e.uncompressedSize;
			stats.totalStoredPayload += e.storedSize;
			if( e.compression == SMF_COMP_LZ4_CHUNKED )
			{
				stats.lz4Entries++;
			}
			else
			{
				stats.storeEntries++;
			}
			if( ( e.flags & SMF_ENTRY_ALIGN_4K ) != 0u )
			{
				stats.align4kEntries++;
			}
			if( ( e.flags & SMF_ENTRY_UBC1 ) != 0u )
			{
				stats.ubc1Entries++;
			}
		}

		cursor = batchEnd;
	}

	// Pad EOF to 64-byte boundary (always >= dataStartOffset == 4096 even when entryCount == 0!)
	const uint64_t endPos         = writer.Tell();
	const uint64_t totalFileBytes = UbcAlignUp( std::max<uint64_t>( endPos, dataStartOffset ), SMF_DEFAULT_ALIGN );
	if( totalFileBytes > endPos && !writer.WriteZeros( totalFileBytes - endPos, err ) )
	{
		writer.Abort();
		return 2;
	}
	stats.totalFileBytes = totalFileBytes;

	// Build contiguous index slab & contentCRC32
	std::vector<uint8_t> indexSlab( static_cast<size_t>( layout.indexBytes ), 0u );
	uint32_t contentCrc = UbcCRC32_Init();
	uint32_t indexCrc   = 0u;

	if( entryCount > 0u )
	{
		// 1. entries[]
		std::memcpy( indexSlab.data(), entries.data(), static_cast<size_t>( layout.entriesBytes ) );

		// 2. hashSlots[] (canonical ascending insertion order, linear probing)
		std::vector<smfHashSlot_t> slots( layout.hashSlotCount );
		for( uint32_t s = 0; s < layout.hashSlotCount; ++s )
		{
			slots[s].hashTag    = 0u;
			slots[s].entryIndex = SMF_EMPTY_SLOT;
		}
		const uint32_t mask = layout.hashSlotCount - 1u;
		for( uint32_t i = 0; i < entryCount; ++i )
		{
			const std::string& p = sorted[i]->canonPath;
			const uint64_t h     = SmfHashPath64( p.data(), p.size() );
			const uint32_t tag   = static_cast<uint32_t>( h >> 32 );
			uint32_t slot        = static_cast<uint32_t>( h ) & mask;
			while( slots[slot].entryIndex != SMF_EMPTY_SLOT )
			{
				slot = ( slot + 1u ) & mask;
			}
			slots[slot].hashTag    = tag;
			slots[slot].entryIndex = i;

			contentCrc = UbcCRC32_Update( contentCrc, &entries[i].nameLen, sizeof( entries[i].nameLen ) );
			contentCrc = UbcCRC32_Update( contentCrc, p.data(), p.size() );
			contentCrc = UbcCRC32_Update( contentCrc, &entries[i].uncompressedSize, sizeof( entries[i].uncompressedSize ) );
			contentCrc = UbcCRC32_Update( contentCrc, &entries[i].uncompressedCRC32, sizeof( entries[i].uncompressedCRC32 ) );
		}
		std::memcpy( indexSlab.data() + layout.hashRelOffset, slots.data(), static_cast<size_t>( layout.hashBytes ) );

		// 3. stringPool[]
		std::memcpy( indexSlab.data() + layout.stringPoolRelOffset, stringPool.data(), stringPool.size() );

		indexCrc = UbcCRC32( indexSlab.data(), indexSlab.size() );
	}
	const uint32_t finalContentCrc = UbcCRC32_Finish( contentCrc );

	// Finalize 64-byte header
	smfHeader_t hdr{};
	std::memcpy( hdr.magic, SMF_MAGIC, sizeof( SMF_MAGIC ) );
	hdr.formatVersion = SMF_FORMAT_VERSION;
	hdr.packFlags     = static_cast<uint16_t>(
		SMF_FLAG_INDEX_FRONT |
		( opts.orderedLayout ? SMF_FLAG_ORDERED_LAYOUT : 0u ) |
		( anyNonZeroTimestamp ? SMF_FLAG_HAS_TIMESTAMPS : 0u ) |
		( opts.extraPackFlags & ( SMF_FLAG_EDITION_D3_2004 | SMF_FLAG_RESOURCE_BUILD | SMF_FLAG_EDITION_D3_2019 ) ) );
	hdr.entryCount      = entryCount;
	hdr.hashSlotCount   = layout.hashSlotCount;
	hdr.totalFileBytes  = totalFileBytes;
	hdr.indexOffset     = sizeof( smfHeader_t );
	hdr.indexBytes      = layout.indexBytes;
	hdr.dataStartOffset = dataStartOffset;
	hdr.stringPoolBytes = stringPoolBytes;
	hdr.contentCRC32    = finalContentCrc;
	hdr.indexCRC32      = indexCrc;
	hdr.headerCRC32     = UbcCRC32( &hdr, offsetof( smfHeader_t, headerCRC32 ) );

	// Seek ONCE to offset 0 and write finalized header + index slab
	if( !writer.Seek( 0, err ) )
	{
		writer.Abort();
		return 2;
	}
	if( !writer.Write( &hdr, sizeof( hdr ), err ) )
	{
		writer.Abort();
		return 2;
	}
	if( !indexSlab.empty() && !writer.Write( indexSlab.data(), indexSlab.size(), err ) )
	{
		writer.Abort();
		return 2;
	}
	if( !writer.Commit( err ) )
	{
		return 2;
	}

	if( outStats != nullptr )
	{
		*outStats = stats;
	}
	return 0;
}

} // namespace smfpack
