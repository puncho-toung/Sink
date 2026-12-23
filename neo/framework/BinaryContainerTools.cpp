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

#include "BinaryContainerTools.h"
#include "BinaryContainer.h"
#include "PositionedIO.h"
#include "Prefetch.h"
#include "../aas/AASFile.h"
#include "../sound/snd_acousticfile.h"
#include "../d3xp/anim/Anim.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <limits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{

constexpr uint32_t TOOL_BAAS_MAX_SECTIONS = 64u;
constexpr uint32_t TOOL_HEX_DUMP_MAX_BYTES = 256u;

struct bcToolOut_t
{
	bool cliMode;

	void Printf( const char* fmt, ... ) const
	{
		va_list ap;
		va_start( ap, fmt );
		if( cliMode )
		{
			vfprintf( stdout, fmt, ap );
		}
		else if( common != NULL )
		{
			char buf[ 4096 ];
			std::vsnprintf( buf, sizeof( buf ), fmt, ap );
			buf[ sizeof( buf ) - 1 ] = '\0';
			common->Printf( "%s", buf );
		}
		va_end( ap );
	}

	void Errorf( const char* fmt, ... ) const
	{
		va_list ap;
		va_start( ap, fmt );
		if( cliMode )
		{
			vfprintf( stderr, fmt, ap );
		}
		else if( common != NULL )
		{
			char buf[ 4096 ];
			std::vsnprintf( buf, sizeof( buf ), fmt, ap );
			buf[ sizeof( buf ) - 1 ] = '\0';
			common->Warning( "%s", buf );
		}
		va_end( ap );
	}
};

// Unified read-only byte source supporting --os (direct idPositionedFile, zero VFS)
// and VFS mode (idFile via fileSystem->OpenFileRead).
class bcToolByteSource_t
{
public:
	bcToolByteSource_t()
		: osMode( false )
		, vfsFile( NULL )
		, fileSize( 0 )
		, fileMtime( 0 )
	{
	}

	~bcToolByteSource_t()
	{
		Close();
	}

	bcToolByteSource_t( const bcToolByteSource_t& ) = delete;
	bcToolByteSource_t& operator=( const bcToolByteSource_t& ) = delete;

	bool Open( const char* inPath, bool useOSMode, std::string& outErr )
	{
		Close();
		if( inPath == NULL || inPath[ 0 ] == '\0' )
		{
			outErr = "empty file path";
			return false;
		}
		path = inPath;
		osMode = useOSMode;

		if( osMode )
		{
			int osErr = 0;
			if( !posFile.Open( inPath, &osErr ) )
			{
				outErr = std::string( "cannot open OS file '" ) + inPath + "' (osError=" + std::to_string( osErr ) + ")";
				return false;
			}
			uint64 sz = 0;
			ID_TIME_T mt = 0;
			if( !posFile.GetFileSizeAndTime( sz, mt ) )
			{
				posFile.Close();
				outErr = "failed to stat open OS file";
				return false;
			}
			fileSize = ( uint64_t )sz;
			fileMtime = mt;
			return true;
		}

		if( fileSystem == NULL || !fileSystem->IsInitialized() )
		{
			outErr = "VFS is not initialized (pass --os for direct OS file access)";
			return false;
		}
		vfsFile = fileSystem->OpenFileRead( inPath );
		if( vfsFile == NULL )
		{
			outErr = std::string( "cannot open VFS file '" ) + inPath + "'";
			return false;
		}
		const int64 len64 = vfsFile->Length64();
		if( len64 < 0 )
		{
			Close();
			outErr = "failed to query VFS file length";
			return false;
		}
		fileSize = ( uint64_t )len64;
		fileMtime = vfsFile->Timestamp();
		return true;
	}

	void Close()
	{
		if( osMode )
		{
			posFile.Close();
		}
		if( vfsFile != NULL && fileSystem != NULL )
		{
			fileSystem->CloseFile( vfsFile );
		}
		vfsFile = NULL;
		fileSize = 0;
		fileMtime = 0;
	}

	uint64_t Size() const { return fileSize; }
	ID_TIME_T Mtime() const { return fileMtime; }
	bool IsOSMode() const { return osMode; }
	const idPositionedFile& PositionedFile() const { return posFile; }

	bool ReadExact( uint64_t offset, void* dst, size_t len ) const
	{
		if( len == 0 )
		{
			return true;
		}
		if( dst == NULL || offset > fileSize || ( uint64_t )len > fileSize - offset )
		{
			return false;
		}
		if( osMode )
		{
			return posFile.ReadAt( ( uint64 )offset, dst, len, false ) == ( int64 )len;
		}
		if( vfsFile == NULL )
		{
			return false;
		}
		if( vfsFile->Tell64() != ( int64 )offset )
		{
			if( vfsFile->Seek64( ( int64 )offset, FS_SEEK_SET ) != 0 )
			{
				return false;
			}
		}
		byte* out = ( byte* )dst;
		size_t rem = len;
		while( rem > 0 )
		{
			const int chunk = ( rem > ( size_t )0x40000000u ) ? ( int )0x40000000u : ( int )rem;
			const int got = vfsFile->Read( out, chunk );
			if( got <= 0 )
			{
				return false;
			}
			out += got;
			rem -= ( size_t )got;
		}
		return true;
	}

private:
	std::string			path;
	bool				osMode;
	idPositionedFile	posFile;
	idFile*				vfsFile;
	uint64_t			fileSize;
	ID_TIME_T			fileMtime;
};

enum bcToolFormat_t
{
	BC_FMT_UNKNOWN = 0,
	BC_FMT_UBC1,
	BC_FMT_BAAS,
	BC_FMT_SNDM,
	BC_FMT_SNDB
};

struct bcToolSection_t
{
	std::string	name;
	uint32_t	id = 0;
	uint16_t	version = 0;
	uint32_t	flags = 0;
	uint64_t	offset = 0;
	uint64_t	size = 0;
	uint32_t	crc32 = 0;
	bool		hasCRC32 = false;
	uint32_t	elemCount = 0;
};

struct bcToolInfo_t
{
	bcToolFormat_t	format = BC_FMT_UNKNOWN;
	std::string		formatName;
	std::string		assetType;
	uint32_t		formatVersion = 0;
	uint32_t		flags = 0;
	uint32_t		sourceCRC = 0;
	uint64_t		contentHash64 = 0;
	int64_t			sourceTimestamp = 0;
	uint64_t		sourceLength = 0;
	uint32_t		assetFlags = 0;
	uint64_t		fileBytes = 0;
	uint64_t		dirOffset = 0;
	uint64_t		dirBytes = 0;

	ubcHeader_t		ubcHdr{};
	baasHeader_t	baasHdr{};
	sndFileHeader_t	sndHdr{};

	std::vector<bcToolSection_t> sections;
};

const char* UbcAssetTypeDescription( const std::string& assetType )
{
	if( assetType == "BGLB" ) return "glTF Render Model Cache";
	if( assetType == "BMD5" ) return "MD5 Skinned Mesh Cache";
	if( assetType == "BANM" ) return "MD5/glTF Animation Clip Cache";
	if( assetType == "BRMS" ) return "Static Render Model Cache";
	if( assetType == "CMBF" ) return "Collision Map File";
	if( assetType == "CMBM" ) return "Collision Model Cache";
	if( assetType == "BPRC" ) return "Compiled World Proc";
	if( assetType == "BLGR" ) return "LightGrid Irradiance Volume";
	if( assetType == "LSET" ) return "Baked GI LightSets";
	if( assetType == "BAAS" ) return "Binary Area Awareness System";
	if( assetType == "SNDM" ) return "Acoustic Scene Mesh";
	if( assetType == "SNDB" ) return "Acoustic Baked Data";
	if( assetType == "NLWP" ) return "AAS Navigation Link Waypoints";
	if( assetType == "NLDR" ) return "AAS Navigation Link Directory";
	if( assetType == "BMAP" ) return "Binary Map Entity Cache";
	return NULL;
}

const char* SndSectionName( uint32_t id )
{
	switch( id )
	{
		case MSH_SETTINGS:			return "MSH_SETTINGS";
		case MSH_MATERIALS:			return "MSH_MATERIALS";
		case MSH_VERTS:				return "MSH_VERTS";
		case MSH_TRIS:				return "MSH_TRIS";
		case MSH_TRIMAT:			return "MSH_TRIMAT";
		case MSH_AREAS:				return "MSH_AREAS";
		case MSH_CELLS:				return "MSH_CELLS";
		case MSH_PROBES:			return "MSH_PROBES";
		case MSH_PORTALS:			return "MSH_PORTALS";
		case MSH_DOORS:				return "MSH_DOORS";
		case MSH_ENTITIES:			return "MSH_ENTITIES";
		case MSH_STRINGS:			return "MSH_STRINGS";
		case MSH_STATICS:			return "MSH_STATICS";
		case BAK_AREAS:				return "BAK_AREAS";
		case BAK_CELLS:				return "BAK_CELLS";
		case BAK_PROBES:			return "BAK_PROBES";
		case BAK_ZONES:				return "BAK_ZONES";
		case BAK_DOORS:				return "BAK_DOORS";
		case BAK_STRINGS:			return "BAK_STRINGS";
		case BAK_ZONE_ENERGY:		return "BAK_ZONE_ENERGY";
		case BAK_ZONE_IR:			return "BAK_ZONE_IR";
		case BAK_PROBE_ROOMS:		return "BAK_PROBE_ROOMS";
		case BAK_ROOMS:				return "BAK_ROOMS";
		case BAK_ROOM_OPENINGS:		return "BAK_ROOM_OPENINGS";
		case BAK_PROBE_ECHOES:		return "BAK_PROBE_ECHOES";
		case BAK_STATICS:			return "BAK_STATICS";
		case BAK_ROOM_OPENINGS_ALL:	return "BAK_ROOM_OPENINGS_ALL";
		case BAK_BAKE_KEYS:			return "BAK_BAKE_KEYS";
		case BAK_ZONE_FOA:			return "BAK_ZONE_FOA";
		case BAK_DEVCHECK:			return "BAK_DEVCHECK";
		case BAK_SA_BATCH:			return "BAK_SA_BATCH";
		default:					return NULL;
	}
}

std::string MakeFourCCString( const char cc[ 4 ] )
{
	std::string s( 4, '?' );
	for( int i = 0; i < 4; ++i )
	{
		const unsigned char c = ( unsigned char )cc[ i ];
		s[ ( size_t )i ] = ( c >= 0x20u && c <= 0x7Eu ) ? ( char )c : '.';
	}
	return s;
}

std::string EscapeJsonString( const std::string& in )
{
	std::string out;
	out.reserve( in.size() + 8 );
	for( size_t i = 0; i < in.size(); ++i )
	{
		const unsigned char c = ( unsigned char )in[ i ];
		switch( c )
		{
			case '"':  out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\b': out += "\\b"; break;
			case '\f': out += "\\f"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if( c < 0x20u )
				{
					char esc[ 8 ];
					std::snprintf( esc, sizeof( esc ), "\\u%04x", ( unsigned int )c );
					out += esc;
				}
				else
				{
					out.push_back( ( char )c );
				}
				break;
		}
	}
	return out;
}

bool StreamCheckZeroRange( const bcToolByteSource_t& src, uint64_t startOff, uint64_t endOff, std::vector<byte>& buf, std::string& outErr )
{
	if( endOff <= startOff )
	{
		return true;
	}
	uint64_t pos = startOff;
	while( pos < endOff )
	{
		const size_t chunk = ( size_t )Min<uint64_t>( endOff - pos, ( uint64_t )buf.size() );
		if( !src.ReadExact( pos, buf.data(), chunk ) )
		{
			char msg[ 160 ];
			std::snprintf( msg, sizeof( msg ), "I/O error checking zero pad at offset %llu", ( unsigned long long )pos );
			outErr = msg;
			return false;
		}
		for( size_t i = 0; i < chunk; ++i )
		{
			if( buf[ i ] != 0 )
			{
				char msg[ 160 ];
				std::snprintf( msg, sizeof( msg ), "non-zero pad byte 0x%02x at offset %llu",
								 ( unsigned int )buf[ i ], ( unsigned long long )( pos + i ) );
				outErr = msg;
				return false;
			}
		}
		pos += chunk;
	}
	return true;
}

bool StreamComputeCRC32( const bcToolByteSource_t& src, uint64_t offset, uint64_t size, std::vector<byte>& buf, uint32_t& outCRC, std::string& outErr )
{
	uint32_t crc = UbcCRC32_Init();
	uint64_t pos = offset;
	const uint64_t end = offset + size;
	while( pos < end )
	{
		const size_t chunk = ( size_t )Min<uint64_t>( end - pos, ( uint64_t )buf.size() );
		if( !src.ReadExact( pos, buf.data(), chunk ) )
		{
			char msg[ 160 ];
			std::snprintf( msg, sizeof( msg ), "I/O error reading payload at offset %llu", ( unsigned long long )pos );
			outErr = msg;
			return false;
		}
		crc = UbcCRC32_Update( crc, buf.data(), chunk );
		pos += chunk;
	}
	outCRC = UbcCRC32_Finish( crc );
	return true;
}

// Parses header + directory for UBC1, BAAS v1, SNDM, or SNDB without loading bulk payloads.
bool ParseContainerMetadata( const bcToolByteSource_t& src, bcToolInfo_t& info, std::string& outErr )
{
	info = bcToolInfo_t{};
	info.fileBytes = src.Size();

	if( src.Size() < 4 )
	{
		outErr = "file smaller than 4 bytes (cannot read magic)";
		return false;
	}

	char magic[ 4 ] = {};
	if( !src.ReadExact( 0, magic, 4 ) )
	{
		outErr = "failed to read 4-byte magic";
		return false;
	}

	uint32_t magicLE = 0;
	memcpy( &magicLE, magic, 4 );

	// -------------------------------------------------------------------------
	// Adapter 1: UBC1 ("UBC1")
	// -------------------------------------------------------------------------
	if( memcmp( magic, UBC_MAGIC, 4 ) == 0 )
	{
		if( src.Size() < sizeof( ubcHeader_t ) )
		{
			outErr = "truncated UBC1 header (< 64 bytes)";
			return false;
		}
		ubcHeader_t hdr;
		if( !src.ReadExact( 0, &hdr, sizeof( hdr ) ) )
		{
			outErr = "failed to read UBC1 header";
			return false;
		}
		if( hdr.numSections > UBC_MAX_SECTIONS )
		{
			char msg[ 160 ];
			std::snprintf( msg, sizeof( msg ), "UBC1 numSections %u exceeds max %u",
							 ( unsigned int )hdr.numSections, ( unsigned int )UBC_MAX_SECTIONS );
			outErr = msg;
			return false;
		}
		const uint64_t dirBytes = ( uint64_t )hdr.numSections * ( uint64_t )sizeof( ubcSectionEntry_t );
		if( sizeof( ubcHeader_t ) + dirBytes > src.Size() )
		{
			outErr = "truncated UBC1 section directory";
			return false;
		}
		ubcSectionEntry_t dir[ UBC_MAX_SECTIONS ];
		if( dirBytes > 0 && !src.ReadExact( sizeof( ubcHeader_t ), dir, ( size_t )dirBytes ) )
		{
			outErr = "failed to read UBC1 section directory";
			return false;
		}
		idStr errStr;
		if( !idBinContainerReader::ValidateHeaderAndDirectory( hdr,
															   ( hdr.numSections > 0 ) ? dir : NULL,
															   src.Size(),
															   NULL,
															   1,
															   0xFFFFu,
															   &errStr ) )
		{
			outErr = errStr.c_str();
			return false;
		}

		info.format = BC_FMT_UBC1;
		info.formatName = "UBC1";
		info.assetType = MakeFourCCString( hdr.assetType );
		info.formatVersion = hdr.formatVersion;
		info.flags = hdr.containerFlags;
		info.sourceCRC = hdr.sourceCRC;
		info.contentHash64 = hdr.contentHash64;
		info.sourceTimestamp = hdr.sourceTimestamp;
		info.sourceLength = hdr.sourceLength;
		info.assetFlags = hdr.assetFlags;
		info.dirOffset = sizeof( ubcHeader_t );
		info.dirBytes = dirBytes;
		info.ubcHdr = hdr;

		info.sections.reserve( hdr.numSections );
		for( uint16_t i = 0; i < hdr.numSections; ++i )
		{
			bcToolSection_t s;
			s.name = MakeFourCCString( dir[ i ].fourCC );
			s.id = i;
			s.version = dir[ i ].sectionVersion;
			s.flags = dir[ i ].flags;
			s.offset = dir[ i ].offset;
			s.size = dir[ i ].size;
			s.crc32 = dir[ i ].crc32;
			s.hasCRC32 = ( ( dir[ i ].flags & UBC_SEC_FLAG_HAS_CRC32 ) != 0 );
			s.elemCount = dir[ i ].elemCount;
			info.sections.push_back( s );
		}
		return true;
	}

	// -------------------------------------------------------------------------
	// Adapter 2: .baas v1 ("BAAS")
	// -------------------------------------------------------------------------
	if( memcmp( magic, BAAS_MAGIC, 4 ) == 0 )
	{
		if( src.Size() < sizeof( baasHeader_t ) )
		{
			outErr = "truncated BAAS header (< 128 bytes)";
			return false;
		}
		baasHeader_t hdr;
		if( !src.ReadExact( 0, &hdr, sizeof( hdr ) ) )
		{
			outErr = "failed to read BAAS header";
			return false;
		}
		static constexpr uint32_t kKnownBaasFlags = BAAS_FLAG_CENTERS_BOUNDS | BAAS_FLAG_RUNTIME_FIXES_F5 | BAAS_FLAG_HAS_SECTIONS;
		if( hdr.formatVersion != BAAS_FORMAT_VERSION )
		{
			char msg[ 128 ];
			std::snprintf( msg, sizeof( msg ), "unsupported BAAS formatVersion %u", ( unsigned int )hdr.formatVersion );
			outErr = msg;
			return false;
		}
		if( ( hdr.flags & BAAS_FLAG_HAS_SECTIONS ) == 0 || ( hdr.flags & ~kKnownBaasFlags ) != 0 )
		{
			char msg[ 128 ];
			std::snprintf( msg, sizeof( msg ), "invalid BAAS flags 0x%08x", ( unsigned int )hdr.flags );
			outErr = msg;
			return false;
		}
		if( hdr.reserved[ 0 ] != 0 || hdr.reserved[ 1 ] != 0 || hdr.reserved[ 2 ] != 0 || hdr.reserved[ 3 ] != 0 )
		{
			outErr = "non-zero BAAS reserved header fields";
			return false;
		}
		const uint32_t expectedHdrCRC = UbcCRC32( &hdr, offsetof( baasHeader_t, headerCRC32 ) );
		if( hdr.headerCRC32 != expectedHdrCRC )
		{
			char msg[ 160 ];
			std::snprintf( msg, sizeof( msg ), "BAAS headerCRC32 mismatch (stored=0x%08x computed=0x%08x)",
							 ( unsigned int )hdr.headerCRC32, ( unsigned int )expectedHdrCRC );
			outErr = msg;
			return false;
		}
		if( hdr.maxTreeDepth > MAX_AAS_TREE_DEPTH )
		{
			outErr = "BAAS maxTreeDepth exceeds MAX_AAS_TREE_DEPTH";
			return false;
		}
		if( hdr.numSections == 0 || hdr.numSections > TOOL_BAAS_MAX_SECTIONS )
		{
			char msg[ 128 ];
			std::snprintf( msg, sizeof( msg ), "invalid BAAS numSections %u", ( unsigned int )hdr.numSections );
			outErr = msg;
			return false;
		}
		const uint64_t dirBytes = ( uint64_t )hdr.numSections * ( uint64_t )sizeof( baasSectionDirEntry_t );
		if( hdr.sectionDirOffset < sizeof( baasHeader_t ) ||
			( hdr.sectionDirOffset & 15ULL ) != 0ULL ||
			hdr.sectionDirOffset > src.Size() ||
			dirBytes > src.Size() - hdr.sectionDirOffset )
		{
			outErr = "BAAS section directory offset/size out of bounds";
			return false;
		}
		std::vector<baasSectionDirEntry_t> dir( hdr.numSections );
		if( !src.ReadExact( hdr.sectionDirOffset, dir.data(), ( size_t )dirBytes ) )
		{
			outErr = "failed to read BAAS section directory";
			return false;
		}
		const uint32_t expectedDirCRC = UbcCRC32( dir.data(), ( size_t )dirBytes );
		if( hdr.sectionsCRC32 != expectedDirCRC )
		{
			char msg[ 160 ];
			std::snprintf( msg, sizeof( msg ), "BAAS sectionsCRC32 mismatch (stored=0x%08x computed=0x%08x)",
							 ( unsigned int )hdr.sectionsCRC32, ( unsigned int )expectedDirCRC );
			outErr = msg;
			return false;
		}
		for( uint32_t i = 0; i < hdr.numSections; ++i )
		{
			const baasSectionDirEntry_t& e = dir[ i ];
			if( !UbcIsPrintableFourCC( e.fourCC ) || e.flags != 0 || e.reserved != 0 ||
				e.offset < sizeof( baasHeader_t ) || ( e.offset & 15ULL ) != 0ULL ||
				e.size > hdr.sectionDirOffset || e.offset > hdr.sectionDirOffset - e.size )
			{
				char msg[ 160 ];
				std::snprintf( msg, sizeof( msg ), "invalid BAAS section[%u] bounds/flags", ( unsigned int )i );
				outErr = msg;
				return false;
			}
			for( uint32_t j = 0; j < i; ++j )
			{
				if( memcmp( dir[ j ].fourCC, e.fourCC, 4 ) == 0 )
				{
					outErr = "duplicate BAAS section fourCC";
					return false;
				}
			}
		}

		info.format = BC_FMT_BAAS;
		info.formatName = "BAAS";
		info.assetType = "BAAS";
		info.formatVersion = hdr.formatVersion;
		info.flags = hdr.flags;
		info.sourceCRC = hdr.geometryCRC;
		info.contentHash64 = hdr.contentHash64;
		info.assetFlags = hdr.propBakeCRC;
		info.dirOffset = hdr.sectionDirOffset;
		info.dirBytes = dirBytes;
		info.baasHdr = hdr;

		info.sections.reserve( hdr.numSections );
		for( uint32_t i = 0; i < hdr.numSections; ++i )
		{
			bcToolSection_t s;
			s.name = MakeFourCCString( dir[ i ].fourCC );
			s.id = i;
			s.version = 1;
			s.flags = dir[ i ].flags;
			s.offset = dir[ i ].offset;
			s.size = dir[ i ].size;
			s.crc32 = dir[ i ].crc32;
			s.hasCRC32 = true;
			s.elemCount = 0;
			info.sections.push_back( s );
		}
		return true;
	}

	// -------------------------------------------------------------------------
	// Adapter 3: .sndmesh ("SNDM") & .sndbake ("SNDB")
	// -------------------------------------------------------------------------
	if( magicLE == SND_MAGIC_MESH || magicLE == SND_MAGIC_BAKE )
	{
		if( src.Size() < SND_HEADER_SIZE )
		{
			outErr = "truncated acoustic file header (< 112 bytes)";
			return false;
		}
		sndFileHeader_t hdr;
		if( !src.ReadExact( 0, &hdr, sizeof( hdr ) ) )
		{
			outErr = "failed to read acoustic header";
			return false;
		}
		if( hdr.version != SND_FORMAT_VERSION )
		{
			char msg[ 128 ];
			std::snprintf( msg, sizeof( msg ), "unsupported acoustic version %u", ( unsigned int )hdr.version );
			outErr = msg;
			return false;
		}
		if( hdr.numSections == 0 || hdr.numSections > SND_MAX_SECTIONS )
		{
			char msg[ 128 ];
			std::snprintf( msg, sizeof( msg ), "invalid acoustic numSections %u", ( unsigned int )hdr.numSections );
			outErr = msg;
			return false;
		}
		if( src.Size() != ( uint64_t )SND_HEADER_SIZE + ( uint64_t )hdr.payloadSize )
		{
			char msg[ 160 ];
			std::snprintf( msg, sizeof( msg ), "acoustic file size mismatch (actual=%llu expected=%llu)",
							 ( unsigned long long )src.Size(),
							 ( unsigned long long )( ( uint64_t )SND_HEADER_SIZE + ( uint64_t )hdr.payloadSize ) );
			outErr = msg;
			return false;
		}
		const uint64_t dirBytes = ( uint64_t )hdr.numSections * ( uint64_t )SND_SECTION_SIZE;
		const uint64_t dirEnd = ( uint64_t )SND_HEADER_SIZE + dirBytes;
		if( dirEnd > src.Size() )
		{
			outErr = "acoustic section directory exceeds file size";
			return false;
		}
		std::vector<sndSection_t> dir( hdr.numSections );
		if( !src.ReadExact( SND_HEADER_SIZE, dir.data(), ( size_t )dirBytes ) )
		{
			outErr = "failed to read acoustic section directory";
			return false;
		}
		uint64_t prevEnd = dirEnd;
		for( uint32_t i = 0; i < hdr.numSections; ++i )
		{
			const sndSection_t& e = dir[ i ];
			if( i > 0 && e.id <= dir[ i - 1 ].id )
			{
				outErr = "acoustic section ids are not strictly ascending";
				return false;
			}
			if( ( e.offset & 15u ) != 0u || ( uint64_t )e.offset < prevEnd ||
				( uint64_t )e.size > src.Size() || ( uint64_t )e.offset > src.Size() - ( uint64_t )e.size )
			{
				char msg[ 160 ];
				std::snprintf( msg, sizeof( msg ), "invalid acoustic section[%u] id=0x%x bounds",
								 ( unsigned int )i, ( unsigned int )e.id );
				outErr = msg;
				return false;
			}
			prevEnd = ( uint64_t )e.offset + ( uint64_t )e.size;
		}

		const bool isMesh = ( magicLE == SND_MAGIC_MESH );
		info.format = isMesh ? BC_FMT_SNDM : BC_FMT_SNDB;
		info.formatName = isMesh ? "SNDM" : "SNDB";
		info.assetType = info.formatName;
		info.formatVersion = hdr.version;
		info.flags = hdr.numBands;
		info.sourceCRC = hdr.mapGeometryCRC;
		info.contentHash64 = hdr.compileId;
		info.assetFlags = hdr.bakerRevision;
		info.dirOffset = SND_HEADER_SIZE;
		info.dirBytes = dirBytes;
		info.sndHdr = hdr;

		info.sections.reserve( hdr.numSections );
		for( uint32_t i = 0; i < hdr.numSections; ++i )
		{
			bcToolSection_t s;
			const char* knownName = SndSectionName( dir[ i ].id );
			if( knownName != NULL )
			{
				s.name = knownName;
			}
			else
			{
				char hexName[ 32 ];
				std::snprintf( hexName, sizeof( hexName ), "0x%04x", ( unsigned int )dir[ i ].id );
				s.name = hexName;
			}
			s.id = dir[ i ].id;
			s.version = 1;
			s.flags = 0;
			s.offset = dir[ i ].offset;
			s.size = dir[ i ].size;
			s.crc32 = 0;
			s.hasCRC32 = false;
			s.elemCount = dir[ i ].count;
			info.sections.push_back( s );
		}
		return true;
	}

	outErr = "unsupported binary container magic (expected UBC1, BAAS, SNDM, or SNDB)";
	return false;
}

int FindToolSection( const bcToolInfo_t& info, const char* query )
{
	if( query == NULL || query[ 0 ] == '\0' )
	{
		return -1;
	}
	for( size_t i = 0; i < info.sections.size(); ++i )
	{
		if( idStr::Icmp( info.sections[ i ].name.c_str(), query ) == 0 )
		{
			return ( int )i;
		}
		char hexId[ 32 ];
		std::snprintf( hexId, sizeof( hexId ), "0x%x", ( unsigned int )info.sections[ i ].id );
		if( idStr::Icmp( hexId, query ) == 0 )
		{
			return ( int )i;
		}
	}
	return -1;
}

bool VerifyContainerStreaming( const bcToolByteSource_t& src, const bcToolInfo_t& info, bool strictZeroPad, std::string& outErr )
{
	if( info.format == BC_FMT_UBC1 )
	{
		if( src.IsOSMode() )
		{
			idStr errStr;
			if( !idBinContainerReader::VerifyPositionedFile( src.PositionedFile(), strictZeroPad, NULL, NULL, &errStr ) )
			{
				outErr = errStr.c_str();
				return false;
			}
			return true;
		}

		// VFS O(64 KiB) streaming verification
		std::vector<byte> ioBuf( UBC_IO_CHUNK_BYTES );
		uint64_t cursor = info.dirOffset + info.dirBytes;
		for( size_t i = 0; i < info.sections.size(); ++i )
		{
			const bcToolSection_t& sec = info.sections[ i ];
			if( strictZeroPad && sec.offset > cursor )
			{
				if( !StreamCheckZeroRange( src, cursor, sec.offset, ioBuf, outErr ) )
				{
					return false;
				}
			}
			if( sec.hasCRC32 )
			{
				uint32_t computed = 0;
				if( !StreamComputeCRC32( src, sec.offset, sec.size, ioBuf, computed, outErr ) )
				{
					return false;
				}
				if( computed != sec.crc32 )
				{
					char msg[ 192 ];
					std::snprintf( msg, sizeof( msg ), "section[%u] '%s' CRC32 mismatch (stored=0x%08x computed=0x%08x)",
									 ( unsigned int )i, sec.name.c_str(),
									 ( unsigned int )sec.crc32, ( unsigned int )computed );
					outErr = msg;
					return false;
				}
			}
			cursor = sec.offset + sec.size;
		}
		if( strictZeroPad && info.fileBytes > cursor )
		{
			if( !StreamCheckZeroRange( src, cursor, info.fileBytes, ioBuf, outErr ) )
			{
				return false;
			}
		}
		return true;
	}

	if( info.format == BC_FMT_BAAS )
	{
		std::vector<byte> ioBuf( UBC_IO_CHUNK_BYTES );
		// Verify section CRCs and optionally check non-overlapping gaps are 0x00
		std::vector<size_t> byOffset( info.sections.size() );
		for( size_t i = 0; i < info.sections.size(); ++i )
		{
			byOffset[ i ] = i;
		}
		std::sort( byOffset.begin(), byOffset.end(), [&]( size_t a, size_t b )
		{
			return info.sections[ a ].offset < info.sections[ b ].offset;
		} );

		uint64_t cursor = sizeof( baasHeader_t );
		for( size_t k = 0; k < byOffset.size(); ++k )
		{
			const bcToolSection_t& sec = info.sections[ byOffset[ k ] ];
			if( sec.offset < cursor )
			{
				outErr = "BAAS sections overlap";
				return false;
			}
			if( strictZeroPad && sec.offset > cursor )
			{
				if( !StreamCheckZeroRange( src, cursor, sec.offset, ioBuf, outErr ) )
				{
					return false;
				}
			}
			uint32_t computed = 0;
			if( !StreamComputeCRC32( src, sec.offset, sec.size, ioBuf, computed, outErr ) )
			{
				return false;
			}
			if( computed != sec.crc32 )
			{
				char msg[ 192 ];
				std::snprintf( msg, sizeof( msg ), "BAAS section '%s' CRC32 mismatch (stored=0x%08x computed=0x%08x)",
								 sec.name.c_str(), ( unsigned int )sec.crc32, ( unsigned int )computed );
				outErr = msg;
				return false;
			}
			cursor = sec.offset + sec.size;
		}
		if( strictZeroPad )
		{
			if( info.dirOffset > cursor && !StreamCheckZeroRange( src, cursor, info.dirOffset, ioBuf, outErr ) )
			{
				return false;
			}
			const uint64_t dirEnd = info.dirOffset + info.dirBytes;
			if( info.fileBytes > dirEnd && !StreamCheckZeroRange( src, dirEnd, info.fileBytes, ioBuf, outErr ) )
			{
				return false;
			}
		}
		return true;
	}

	if( info.format == BC_FMT_SNDM || info.format == BC_FMT_SNDB )
	{
		if( ( info.fileBytes & 15ULL ) != 0ULL )
		{
			outErr = "acoustic file length is not 16-byte aligned";
			return false;
		}

		// Stream entire file in O(64 KiB) chunks with payloadCRC bytes zeroed out (matching SndFile_PayloadCRC)
		std::vector<byte> ioBuf( UBC_IO_CHUNK_BYTES );
		const uint64_t crcOff = ( uint64_t )offsetof( sndFileHeader_t, payloadCRC );
		uint32_t crc = UbcCRC32_Init();
		uint64_t pos = 0;
		while( pos < info.fileBytes )
		{
			const size_t chunk = ( size_t )Min<uint64_t>( info.fileBytes - pos, ( uint64_t )ioBuf.size() );
			if( !src.ReadExact( pos, ioBuf.data(), chunk ) )
			{
				outErr = "I/O error streaming acoustic file payloadCRC";
				return false;
			}
			if( pos < crcOff + 4ULL && pos + chunk > crcOff )
			{
				const uint64_t zStart = Max<uint64_t>( pos, crcOff );
				const uint64_t zEnd = Min<uint64_t>( pos + chunk, crcOff + 4ULL );
				memset( ioBuf.data() + ( size_t )( zStart - pos ), 0, ( size_t )( zEnd - zStart ) );
			}
			crc = UbcCRC32_Update( crc, ioBuf.data(), chunk );
			pos += chunk;
		}
		const uint32_t computed = UbcCRC32_Finish( crc );
		if( computed != info.sndHdr.payloadCRC )
		{
			char msg[ 160 ];
			std::snprintf( msg, sizeof( msg ), "acoustic payloadCRC mismatch (stored=0x%08x computed=0x%08x)",
							 ( unsigned int )info.sndHdr.payloadCRC, ( unsigned int )computed );
			outErr = msg;
			return false;
		}

		if( strictZeroPad )
		{
			uint64_t cursor = info.dirOffset + info.dirBytes;
			for( size_t i = 0; i < info.sections.size(); ++i )
			{
				const bcToolSection_t& sec = info.sections[ i ];
				if( sec.offset > cursor && !StreamCheckZeroRange( src, cursor, sec.offset, ioBuf, outErr ) )
				{
					return false;
				}
				cursor = sec.offset + sec.size;
			}
			if( info.fileBytes > cursor && !StreamCheckZeroRange( src, cursor, info.fileBytes, ioBuf, outErr ) )
			{
				return false;
			}
		}
		return true;
	}

	outErr = "unknown container format";
	return false;
}

idStr DeriveDefaultSourcePath( const char* assetPath )
{
	idStr p = assetPath;
	p.BackSlashesToSlashes();
	if( p.Icmpn( "generated/", 10 ) == 0 )
	{
		p = p.Mid( 10, p.Length() - 10 );
	}
	idStr ext;
	p.ExtractFileExtension( ext );
	const bool isModelExt = ( ext.Icmp( "bobj" ) == 0 || ext.Icmp( "blwo" ) == 0 ||
							  ext.Icmp( "base" ) == 0 || ext.Icmp( "bma" ) == 0 ||
							  ext.Icmp( "bflt" ) == 0 || ext.Icmp( "bmd5mesh" ) == 0 ||
							  ext.Icmp( "bglb" ) == 0 || ext.Icmp( "bgltf" ) == 0 );
	if( isModelExt )
	{
		if( p.Icmpn( "rendermodels/", 13 ) == 0 )
		{
			p = p.Mid( 13, p.Length() - 13 );
		}
		else if( p.Icmpn( "models/models/", 14 ) == 0 )
		{
			p = p.Mid( 7, p.Length() - 7 );
		}
	}
	else if( ext.Icmp( "bmd5anim" ) == 0 )
	{
		if( p.Icmpn( "anim/", 5 ) == 0 )
		{
			p = p.Mid( 5, p.Length() - 5 );
		}
	}
	else if( ext.Icmp( "bcmodel" ) == 0 )
	{
		if( p.Icmpn( "collision/", 10 ) == 0 )
		{
			p = p.Mid( 10, p.Length() - 10 );
		}
	}

	if( ext.Icmp( "bcm" ) == 0 )
	{
		p.SetFileExtension( "cm" );
	}
	else if( ext.Icmp( "bproc" ) == 0 )
	{
		p.SetFileExtension( "proc" );
	}
	else if( ext.Icmp( "blightgrid" ) == 0 )
	{
		p.SetFileExtension( "lightgrid" );
	}
	else if( ext.Icmp( "bmd5mesh" ) == 0 )
	{
		p.SetFileExtension( "md5mesh" );
	}
	else if( ext.Icmp( "bmd5anim" ) == 0 )
	{
		p.SetFileExtension( "md5anim" );
	}
	else if( ext.Icmp( "bglb" ) == 0 )
	{
		p.SetFileExtension( "glb" );
	}
	else if( ext.Icmp( "bgltf" ) == 0 )
	{
		p.SetFileExtension( "gltf" );
	}
	else if( ext.Icmp( "blwo" ) == 0 )
	{
		p.SetFileExtension( "lwo" );
	}
	else if( ext.Icmp( "base" ) == 0 )
	{
		p.SetFileExtension( "ase" );
	}
	else if( ext.Icmp( "bma" ) == 0 )
	{
		p.SetFileExtension( "ma" );
	}
	else if( ext.Icmp( "bobj" ) == 0 )
	{
		p.SetFileExtension( "obj" );
	}
	else if( ext.Icmp( "bflt" ) == 0 )
	{
		p.SetFileExtension( "flt" );
	}
	else if( ext.Icmp( "baas" ) == 0 )
	{
		p.StripFileExtension();
	}
	return p;
}

const bcToolSection_t* FindToolSectionPtr( const bcToolInfo_t& info, const char* name )
{
	for( size_t i = 0; i < info.sections.size(); ++i )
	{
		if( info.sections[ i ].name == name )
		{
			return &info.sections[ i ];
		}
	}
	return NULL;
}

uint32_t ReadToolU32LE( const byte* p )
{
	uint32_t v = 0;
	std::memcpy( &v, p, sizeof( v ) );
	return v;
}

bool ReadToolStringAt( const bcToolByteSource_t& src, const bcToolSection_t& strsSec, uint32_t strOff, idStr& outStr )
{
	outStr.Clear();
	if( ( uint64_t )strOff >= strsSec.size )
	{
		return false;
	}
	const size_t maxRead = ( size_t )Min<uint64_t>( strsSec.size - ( uint64_t )strOff, 4096ULL );
	if( maxRead == 0 )
	{
		return false;
	}
	char buf[ 4096 ];
	if( !src.ReadExact( strsSec.offset + ( uint64_t )strOff, buf, maxRead ) )
	{
		return false;
	}
	if( std::memchr( buf, '\0', maxRead ) == NULL )
	{
		return false;
	}
	outStr = buf;
	return !outStr.IsEmpty();
}

void StripToolSourceIdentifiers( idStr& path )
{
	path.BackSlashesToSlashes();
	const int slashPos = path.Last( '/' );
	int cutPos = path.Length();
	const int hashPos = path.Find( '#' );
	if( hashPos > 0 && hashPos > slashPos && hashPos < cutPos )
	{
		cutPos = hashPos;
	}
	const int atPos = path.Find( '@' );
	if( atPos > 0 && atPos > slashPos && atPos < cutPos )
	{
		cutPos = atPos;
	}
	if( cutPos < path.Length() )
	{
		path = path.Left( cutPos );
	}
}

bool ResolveCheckSourcePath( const bcToolByteSource_t& src,
							 const bcToolInfo_t& info,
							 const char* targetPath,
							 resolvedFile_t& outLoc,
							 idStr& outResolvedPath )
{
	const idStr defaultSrc = DeriveDefaultSourcePath( targetPath );
	outResolvedPath = defaultSrc;
	if( fileSystem == NULL )
	{
		return false;
	}

	auto tryLocate = [&]( const idStr& rawCandidate ) -> bool
	{
		idStr cand = rawCandidate;
		StripToolSourceIdentifiers( cand );
		if( cand.IsEmpty() )
		{
			return false;
		}
		std::memset( &outLoc, 0, sizeof( outLoc ) );
		if( fileSystem->LocateFile( cand.c_str(), outLoc, FSFLAG_SEARCH_DIRS ) )
		{
			outResolvedPath = cand;
			return true;
		}
		return false;
	};

	// 1. Prefer exact embedded source/model path from UBC1 'META' + 'STRS' for 'BGLB', 'BRMS', 'BMD5'.
	if( info.format == BC_FMT_UBC1 )
	{
		const bcToolSection_t* metaSec = FindToolSectionPtr( info, "META" );
		const bcToolSection_t* strsSec = FindToolSectionPtr( info, "STRS" );
		if( metaSec != NULL && strsSec != NULL )
		{
			if( info.assetType == "BGLB" && metaSec->size == 96ULL )
			{
				byte metaBuf[ 96 ];
				if( src.ReadExact( metaSec->offset, metaBuf, sizeof( metaBuf ) ) )
				{
					// ubcBglbMeta_t offsets: nameStrOff=64, gltfFileNameStrOff=76, resolvedGltfSourceStrOff=84
					const uint32_t offs[ 3 ] =
					{
						ReadToolU32LE( metaBuf + 84 ),
						ReadToolU32LE( metaBuf + 76 ),
						ReadToolU32LE( metaBuf + 64 )
					};
					for( int i = 0; i < 3; ++i )
					{
						idStr s;
						if( offs[ i ] != 0u && ReadToolStringAt( src, *strsSec, offs[ i ], s ) && tryLocate( s ) )
						{
							return true;
						}
					}
				}
			}
			else if( info.assetType == "BRMS" && metaSec->size == 48ULL )
			{
				byte metaBuf[ 48 ];
				if( src.ReadExact( metaSec->offset, metaBuf, sizeof( metaBuf ) ) )
				{
					// ubcBrmsMeta_t offset: nameStrOff=44
					const uint32_t nameOff = ReadToolU32LE( metaBuf + 44 );
					idStr s;
					if( nameOff != 0u && ReadToolStringAt( src, *strsSec, nameOff, s ) && tryLocate( s ) )
					{
						return true;
					}
				}
			}
			else if( info.assetType == "BMD5" && metaSec->size == 48ULL )
			{
				byte metaBuf[ 48 ];
				if( src.ReadExact( metaSec->offset, metaBuf, sizeof( metaBuf ) ) )
				{
					// ubcBmd5Meta_t offset: nameStrOff=36
					const uint32_t nameOff = ReadToolU32LE( metaBuf + 36 );
					idStr s;
					if( nameOff != 0u && ReadToolStringAt( src, *strsSec, nameOff, s ) && tryLocate( s ) )
					{
						return true;
					}
				}
			}
		}
	}

	// 2. Direct default path derivation
	if( tryLocate( defaultSrc ) )
	{
		return true;
	}

	// 3. Suffix-peeling for .g2.bmd5anim and suffixed .bglb/.bgltf caches (.nm_*, .id_*, .leg_*, .<16hex>)
	idStr p = targetPath;
	p.BackSlashesToSlashes();
	if( p.Icmpn( "generated/", 10 ) == 0 )
	{
		p = p.Mid( 10, p.Length() - 10 );
	}
	idStr ext;
	p.ExtractFileExtension( ext );

	idStr peelStem;
	bool peelGltf = false;
	if( ext.Icmp( "bmd5anim" ) == 0 )
	{
		if( p.Icmpn( "anim/", 5 ) == 0 )
		{
			p = p.Mid( 5, p.Length() - 5 );
		}
		peelStem = p;
		peelStem.StripFileExtension();
		if( peelStem.Length() > 3 && idStr::Icmp( peelStem.c_str() + peelStem.Length() - 3, ".g2" ) == 0 )
		{
			peelStem = peelStem.Left( peelStem.Length() - 3 );
		}
		peelGltf = true;
	}
	else if( ext.Icmp( "bglb" ) == 0 || ext.Icmp( "bgltf" ) == 0 )
	{
		if( p.Icmpn( "rendermodels/", 13 ) == 0 )
		{
			p = p.Mid( 13, p.Length() - 13 );
		}
		else if( p.Icmpn( "models/models/", 14 ) == 0 )
		{
			p = p.Mid( 7, p.Length() - 7 );
		}
		peelStem = p;
		peelStem.StripFileExtension();
		peelGltf = true;
	}

	if( peelGltf && !peelStem.IsEmpty() )
	{
		const int slashPos = peelStem.Last( '/' );
		idStr cur = peelStem;
		while( !cur.IsEmpty() )
		{
			if( tryLocate( cur + ".glb" ) || tryLocate( cur + ".gltf" ) )
			{
				return true;
			}
			const int dotPos = cur.Last( '.' );
			if( dotPos <= 0 || ( slashPos >= 0 && dotPos <= slashPos + 1 ) )
			{
				break;
			}
			cur = cur.Left( dotPos );
		}
	}

	outResolvedPath = defaultSrc;
	return false;
}

int CmdInspect( const std::vector<std::string>& args, const bcToolOut_t& out )
{
	std::string targetPath;
	bool showSections = false;
	bool bySize = false;
	bool asJson = false;
	bool osMode = false;
	std::string hexFourCC;

	for( size_t i = 0; i < args.size(); ++i )
	{
		const std::string& a = args[ i ];
		if( idStr::Icmp( a.c_str(), "--sections" ) == 0 )
		{
			showSections = true;
		}
		else if( idStr::Icmp( a.c_str(), "--by-size" ) == 0 )
		{
			bySize = true;
			showSections = true;
		}
		else if( idStr::Icmp( a.c_str(), "--json" ) == 0 )
		{
			asJson = true;
		}
		else if( idStr::Icmp( a.c_str(), "--os" ) == 0 )
		{
			osMode = true;
		}
		else if( idStr::Icmp( a.c_str(), "--hex" ) == 0 )
		{
			if( i + 1 >= args.size() )
			{
				out.Errorf( "usage: inspect <path> [--sections] [--by-size] [--hex <fourCC>] [--json] [--os]\n" );
				return 2;
			}
			hexFourCC = args[ ++i ];
		}
		else if( !a.empty() && a[ 0 ] == '-' )
		{
			out.Errorf( "inspect: unknown option '%s'\n", a.c_str() );
			return 2;
		}
		else if( targetPath.empty() )
		{
			targetPath = a;
		}
		else
		{
			out.Errorf( "inspect: unexpected argument '%s'\n", a.c_str() );
			return 2;
		}
	}

	if( targetPath.empty() )
	{
		out.Errorf( "usage: inspect <path> [--sections] [--by-size] [--hex <fourCC>] [--json] [--os]\n" );
		return 2;
	}

	bcToolByteSource_t src;
	std::string err;
	if( !src.Open( targetPath.c_str(), osMode, err ) )
	{
		out.Errorf( "inspect: %s\n", err.c_str() );
		return 2;
	}

	bcToolInfo_t info;
	if( !ParseContainerMetadata( src, info, err ) )
	{
		out.Errorf( "inspect '%s': %s\n", targetPath.c_str(), err.c_str() );
		return 2;
	}

	std::vector<size_t> order( info.sections.size() );
	for( size_t i = 0; i < order.size(); ++i )
	{
		order[ i ] = i;
	}
	if( bySize )
	{
		std::stable_sort( order.begin(), order.end(), [&]( size_t a, size_t b )
		{
			return info.sections[ a ].size > info.sections[ b ].size;
		} );
	}

	const char* assetDesc = UbcAssetTypeDescription( info.assetType );

	if( asJson )
	{
		out.Printf( "{\n" );
		out.Printf( "  \"path\": \"%s\",\n", EscapeJsonString( targetPath ).c_str() );
		out.Printf( "  \"format\": \"%s\",\n", info.formatName.c_str() );
		out.Printf( "  \"assetType\": \"%s\",\n", EscapeJsonString( info.assetType ).c_str() );
		if( assetDesc != NULL )
		{
			out.Printf( "  \"assetDescription\": \"%s\",\n", EscapeJsonString( assetDesc ).c_str() );
		}
		out.Printf( "  \"formatVersion\": %u,\n", ( unsigned int )info.formatVersion );
		out.Printf( "  \"flags\": %u,\n", ( unsigned int )info.flags );
		out.Printf( "  \"sourceCRC\": \"0x%08x\",\n", ( unsigned int )info.sourceCRC );
		out.Printf( "  \"contentHash64\": \"0x%016llx\",\n", ( unsigned long long )info.contentHash64 );
		out.Printf( "  \"sourceTimestamp\": %lld,\n", ( long long )info.sourceTimestamp );
		out.Printf( "  \"sourceLength\": %llu,\n", ( unsigned long long )info.sourceLength );
		out.Printf( "  \"assetFlags\": %u,\n", ( unsigned int )info.assetFlags );
		out.Printf( "  \"fileBytes\": %llu,\n", ( unsigned long long )info.fileBytes );
		out.Printf( "  \"numSections\": %u,\n", ( unsigned int )info.sections.size() );
		out.Printf( "  \"sections\": [\n" );
		for( size_t k = 0; k < order.size(); ++k )
		{
			const bcToolSection_t& s = info.sections[ order[ k ] ];
			out.Printf( "    {\"name\": \"%s\", \"version\": %u, \"flags\": %u, \"offset\": %llu, \"size\": %llu, \"crc32\": \"0x%08x\", \"elemCount\": %u}%s\n",
						EscapeJsonString( s.name ).c_str(),
						( unsigned int )s.version,
						( unsigned int )s.flags,
						( unsigned long long )s.offset,
						( unsigned long long )s.size,
						( unsigned int )s.crc32,
						( unsigned int )s.elemCount,
						( k + 1 < order.size() ) ? "," : "" );
		}
		out.Printf( "  ]\n" );
		out.Printf( "}\n" );
	}
	else
	{
		out.Printf( "File:          %s\n", targetPath.c_str() );
		if( assetDesc != NULL )
		{
			out.Printf( "Format:        %s (assetType=%s [%s], version=%u)\n",
						info.formatName.c_str(), info.assetType.c_str(), assetDesc, ( unsigned int )info.formatVersion );
		}
		else
		{
			out.Printf( "Format:        %s (assetType=%s, version=%u)\n",
						info.formatName.c_str(), info.assetType.c_str(), ( unsigned int )info.formatVersion );
		}
		out.Printf( "FileBytes:     %llu\n", ( unsigned long long )info.fileBytes );
		out.Printf( "Flags:         0x%08x (assetFlags=0x%08x)\n",
					( unsigned int )info.flags, ( unsigned int )info.assetFlags );
		out.Printf( "SourceCRC:     0x%08x\n", ( unsigned int )info.sourceCRC );
		out.Printf( "ContentHash64: 0x%016llx\n", ( unsigned long long )info.contentHash64 );
		if( info.format == BC_FMT_UBC1 )
		{
			out.Printf( "SourceMeta:    timestamp=%lld length=%llu\n",
						( long long )info.sourceTimestamp, ( unsigned long long )info.sourceLength );
			if( info.assetType == "BANM" && info.formatVersion == BANM_UBC_FORMAT_VERSION )
			{
				const int metaIdx = FindToolSection( info, "META" );
				if( metaIdx >= 0 && info.sections[ ( size_t )metaIdx ].size == sizeof( ubcAnimMeta_t ) )
				{
					ubcAnimMeta_t meta{};
					if( src.ReadExact( info.sections[ ( size_t )metaIdx ].offset, &meta, sizeof( meta ) ) )
					{
						out.Printf( "BANM Meta:     frames=%d rate=%d length=%dms joints=%d animComps=%d pad=%d declTs=%lld delta=(%.3f, %.3f, %.3f)\n",
									( int )meta.numFrames, ( int )meta.frameRate, ( int )meta.animLength,
									( int )meta.numJoints, ( int )meta.numAnimatedComponents, ( int )meta.jointFramePad,
									( long long )meta.declSourceTimeStamp,
									( double )meta.totaldelta[0], ( double )meta.totaldelta[1], ( double )meta.totaldelta[2] );
					}
				}
			}
		}
		else if( info.format == BC_FMT_BAAS )
		{
			out.Printf( "BAAS Stats:    areas=%u nodes=%u reach=%u maxDepth=%u propBakeCRC=0x%08x\n",
						( unsigned int )info.baasHdr.numAreas,
						( unsigned int )info.baasHdr.numNodes,
						( unsigned int )info.baasHdr.numReach,
						( unsigned int )info.baasHdr.maxTreeDepth,
						( unsigned int )info.baasHdr.propBakeCRC );
		}
		else if( info.format == BC_FMT_SNDM || info.format == BC_FMT_SNDB )
		{
			out.Printf( "Acoustic:      bakerRev=0x%08x toolVer=0x%08x payloadCRC=0x%08x inputHash=0x%016llx\n",
						( unsigned int )info.sndHdr.bakerRevision,
						( unsigned int )info.sndHdr.toolVersion,
						( unsigned int )info.sndHdr.payloadCRC,
						( unsigned long long )info.sndHdr.inputHash );
		}
		out.Printf( "Sections:      %u\n", ( unsigned int )info.sections.size() );

		if( showSections )
		{
			out.Printf( "  %-22s %-5s %-8s %12s %12s %-10s %10s\n",
						"NAME", "VER", "FLAGS", "OFFSET", "SIZE", "CRC32", "ELEMS" );
			for( size_t k = 0; k < order.size(); ++k )
			{
				const bcToolSection_t& s = info.sections[ order[ k ] ];
				char crcStr[ 16 ];
				if( s.hasCRC32 )
				{
					std::snprintf( crcStr, sizeof( crcStr ), "0x%08x", ( unsigned int )s.crc32 );
				}
				else
				{
					idStr::Copynz( crcStr, "-", sizeof( crcStr ) );
				}
				out.Printf( "  %-22s %-5u 0x%06x %12llu %12llu %-10s %10u\n",
							s.name.c_str(),
							( unsigned int )s.version,
							( unsigned int )s.flags,
							( unsigned long long )s.offset,
							( unsigned long long )s.size,
							crcStr,
							( unsigned int )s.elemCount );
			}
		}
	}

	if( !hexFourCC.empty() )
	{
		const int idx = FindToolSection( info, hexFourCC.c_str() );
		if( idx < 0 )
		{
			out.Errorf( "inspect: section '%s' not found in '%s'\n", hexFourCC.c_str(), targetPath.c_str() );
			return 2;
		}
		const bcToolSection_t& s = info.sections[ ( size_t )idx ];
		const size_t dumpLen = ( size_t )Min<uint64_t>( s.size, ( uint64_t )TOOL_HEX_DUMP_MAX_BYTES );
		std::vector<byte> buf( dumpLen );
		if( dumpLen > 0 && !src.ReadExact( s.offset, buf.data(), dumpLen ) )
		{
			out.Errorf( "inspect: failed to read section '%s' bytes\n", s.name.c_str() );
			return 2;
		}
		out.Printf( "Hex dump of section '%s' (%llu bytes, showing %u):\n",
					s.name.c_str(), ( unsigned long long )s.size, ( unsigned int )dumpLen );
		for( size_t off = 0; off < dumpLen; off += 16 )
		{
			char line[ 128 ];
			int pos = std::snprintf( line, sizeof( line ), "  %06x: ", ( unsigned int )off );
			for( size_t j = 0; j < 16; ++j )
			{
				if( off + j < dumpLen )
				{
					pos += std::snprintf( line + pos, ( int )sizeof( line ) - pos, "%02x ", ( unsigned int )buf[ off + j ] );
				}
				else
				{
					pos += std::snprintf( line + pos, ( int )sizeof( line ) - pos, "   " );
				}
			}
			pos += std::snprintf( line + pos, ( int )sizeof( line ) - pos, " |" );
			for( size_t j = 0; j < 16 && off + j < dumpLen; ++j )
			{
				const unsigned char c = buf[ off + j ];
				if( pos < ( int )sizeof( line ) - 2 )
				{
					line[ pos++ ] = ( c >= 0x20u && c <= 0x7Eu ) ? ( char )c : '.';
				}
			}
			if( pos < ( int )sizeof( line ) - 2 )
			{
				line[ pos++ ] = '|';
			}
			line[ pos ] = '\0';
			out.Printf( "%s\n", line );
		}
		if( s.size > dumpLen )
		{
			out.Printf( "  ... (%llu more bytes)\n", ( unsigned long long )( s.size - dumpLen ) );
		}
	}

	return 0;
}

int CmdVerify( const std::vector<std::string>& args, const bcToolOut_t& out )
{
	std::string targetPath;
	std::string explicitSourcePath;
	bool strictZeroPad = false;
	bool checkSource = false;
	bool osMode = false;

	for( size_t i = 0; i < args.size(); ++i )
	{
		const std::string& a = args[ i ];
		if( idStr::Icmp( a.c_str(), "--strict" ) == 0 )
		{
			strictZeroPad = true;
		}
		else if( idStr::Icmp( a.c_str(), "--check-source" ) == 0 )
		{
			checkSource = true;
		}
		else if( idStr::Icmp( a.c_str(), "--source" ) == 0 )
		{
			if( i + 1 >= args.size() )
			{
				out.Errorf( "usage: verify <path> [--strict] [--check-source] [--source <path>] [--os]\n" );
				return 2;
			}
			explicitSourcePath = args[ ++i ];
			checkSource = true;
		}
		else if( idStr::Icmp( a.c_str(), "--os" ) == 0 )
		{
			osMode = true;
		}
		else if( !a.empty() && a[ 0 ] == '-' )
		{
			out.Errorf( "verify: unknown option '%s'\n", a.c_str() );
			return 2;
		}
		else if( targetPath.empty() )
		{
			targetPath = a;
		}
		else
		{
			out.Errorf( "verify: unexpected argument '%s'\n", a.c_str() );
			return 2;
		}
	}

	if( targetPath.empty() )
	{
		out.Errorf( "usage: verify <path> [--strict] [--check-source] [--source <path>] [--os]\n" );
		return 2;
	}

	if( checkSource && osMode && explicitSourcePath.empty() )
	{
		out.Errorf( "verify: --check-source with --os requires --source <osPath> (or omit --os for VFS)\n" );
		return 2;
	}

	bcToolByteSource_t src;
	std::string err;
	if( !src.Open( targetPath.c_str(), osMode, err ) )
	{
		out.Errorf( "verify: %s\n", err.c_str() );
		return 2;
	}

	bcToolInfo_t info;
	if( !ParseContainerMetadata( src, info, err ) )
	{
		out.Errorf( "FAIL: %s: %s\n", targetPath.c_str(), err.c_str() );
		return 1;
	}

	if( !VerifyContainerStreaming( src, info, strictZeroPad, err ) )
	{
		out.Errorf( "FAIL: %s: %s\n", targetPath.c_str(), err.c_str() );
		return 1;
	}

	if( checkSource && info.format == BC_FMT_UBC1 && ( info.ubcHdr.containerFlags & UBC_FLAG_FROM_SOURCE_CACHE ) != 0 )
	{
		if( osMode )
		{
			fsStat64_t st;
			if( !FS_Stat64( explicitSourcePath.c_str(), st ) )
			{
				out.Errorf( "FAIL: %s: source OS file '%s' not found\n", targetPath.c_str(), explicitSourcePath.c_str() );
				return 1;
			}
			if( info.ubcHdr.sourceTimestamp != ( int64_t )st.mtime || info.ubcHdr.sourceLength != ( uint64_t )st.size )
			{
				out.Errorf( "FAIL: %s: stale relative to '%s' (cached time=%lld len=%llu vs source time=%lld len=%llu)\n",
							targetPath.c_str(), explicitSourcePath.c_str(),
							( long long )info.ubcHdr.sourceTimestamp, ( unsigned long long )info.ubcHdr.sourceLength,
							( long long )st.mtime, ( unsigned long long )st.size );
				return 1;
			}
		}
		else
		{
			resolvedFile_t loc;
			memset( &loc, 0, sizeof( loc ) );
			idStr srcRel;
			bool foundSource = false;
			if( !explicitSourcePath.empty() )
			{
				srcRel = explicitSourcePath.c_str();
				foundSource = ( fileSystem != NULL && fileSystem->LocateFile( srcRel.c_str(), loc, FSFLAG_SEARCH_DIRS ) );
			}
			else
			{
				foundSource = ResolveCheckSourcePath( src, info, targetPath.c_str(), loc, srcRel );
			}
			if( !foundSource )
			{
				out.Errorf( "FAIL: %s: source VFS file '%s' not found\n", targetPath.c_str(), srcRel.c_str() );
				return 1;
			}
			if( info.ubcHdr.sourceTimestamp != ( int64_t )loc.timestamp || info.ubcHdr.sourceLength != ( uint64_t )loc.length )
			{
				out.Errorf( "FAIL: %s: stale relative to '%s' (cached time=%lld len=%llu vs source time=%lld len=%llu)\n",
							targetPath.c_str(), srcRel.c_str(),
							( long long )info.ubcHdr.sourceTimestamp, ( unsigned long long )info.ubcHdr.sourceLength,
							( long long )loc.timestamp, ( unsigned long long )loc.length );
				return 1;
			}
		}
	}

	out.Printf( "OK: %s (%s/%s v%u, %u sections, %llu bytes%s)\n",
				targetPath.c_str(),
				info.formatName.c_str(),
				info.assetType.c_str(),
				( unsigned int )info.formatVersion,
				( unsigned int )info.sections.size(),
				( unsigned long long )info.fileBytes,
				strictZeroPad ? ", strict-zero-pad" : "" );
	return 0;
}

int CompareSectionBytes( const bcToolByteSource_t& lhsSrc, const bcToolSection_t& lhsSec,
						 const bcToolByteSource_t& rhsSrc, const bcToolSection_t& rhsSec,
						 const bcToolOut_t& out )
{
	if( lhsSec.size != rhsSec.size )
	{
		out.Printf( "DIFF: section '%s' size differs (%llu vs %llu)\n",
					lhsSec.name.c_str(), ( unsigned long long )lhsSec.size, ( unsigned long long )rhsSec.size );
		return 1;
	}
	if( lhsSec.elemCount != rhsSec.elemCount )
	{
		out.Printf( "DIFF: section '%s' elemCount differs (%u vs %u)\n",
					lhsSec.name.c_str(), ( unsigned int )lhsSec.elemCount, ( unsigned int )rhsSec.elemCount );
		return 1;
	}

	std::vector<byte> bufA( UBC_IO_CHUNK_BYTES );
	std::vector<byte> bufB( UBC_IO_CHUNK_BYTES );
	uint64_t rel = 0;
	while( rel < lhsSec.size )
	{
		const size_t chunk = ( size_t )Min<uint64_t>( lhsSec.size - rel, ( uint64_t )UBC_IO_CHUNK_BYTES );
		if( !lhsSrc.ReadExact( lhsSec.offset + rel, bufA.data(), chunk ) ||
			!rhsSrc.ReadExact( rhsSec.offset + rel, bufB.data(), chunk ) )
		{
			out.Errorf( "diff: I/O error reading section '%s' at offset %llu\n",
						lhsSec.name.c_str(), ( unsigned long long )rel );
			return 2;
		}
		if( memcmp( bufA.data(), bufB.data(), chunk ) != 0 )
		{
			for( size_t i = 0; i < chunk; ++i )
			{
				if( bufA[ i ] != bufB[ i ] )
				{
					const uint64_t diffOff = rel + i;
					if( lhsSec.elemCount > 0 && ( lhsSec.size % lhsSec.elemCount ) == 0 )
					{
						const uint64_t stride = lhsSec.size / lhsSec.elemCount;
						const uint64_t elemIdx = diffOff / stride;
						const uint64_t elemByte = diffOff % stride;
						out.Printf( "DIFF: section '%s' first diff at byte %llu (elem %llu/%u, +%llu of %llu-B stride): lhs=0x%02x rhs=0x%02x\n",
									lhsSec.name.c_str(),
									( unsigned long long )diffOff,
									( unsigned long long )elemIdx,
									( unsigned int )lhsSec.elemCount,
									( unsigned long long )elemByte,
									( unsigned long long )stride,
									( unsigned int )bufA[ i ],
									( unsigned int )bufB[ i ] );
					}
					else
					{
						out.Printf( "DIFF: section '%s' first diff at byte %llu: lhs=0x%02x rhs=0x%02x\n",
									lhsSec.name.c_str(),
									( unsigned long long )diffOff,
									( unsigned int )bufA[ i ],
									( unsigned int )bufB[ i ] );
					}
					return 1;
				}
			}
		}
		rel += chunk;
	}
	return 0;
}

int CmdDiff( const std::vector<std::string>& args, const bcToolOut_t& out )
{
	std::string lhsPath;
	std::string rhsPath;
	std::string onlySection;
	bool ignoreMeta = false;
	bool osMode = false;

	for( size_t i = 0; i < args.size(); ++i )
	{
		const std::string& a = args[ i ];
		if( idStr::Icmp( a.c_str(), "--ignore-meta" ) == 0 )
		{
			ignoreMeta = true;
		}
		else if( idStr::Icmp( a.c_str(), "--os" ) == 0 )
		{
			osMode = true;
		}
		else if( idStr::Icmp( a.c_str(), "--section" ) == 0 )
		{
			if( i + 1 >= args.size() )
			{
				out.Errorf( "usage: diff <lhs> <rhs> [--ignore-meta] [--section <fourCC>] [--os]\n" );
				return 2;
			}
			onlySection = args[ ++i ];
		}
		else if( !a.empty() && a[ 0 ] == '-' )
		{
			out.Errorf( "diff: unknown option '%s'\n", a.c_str() );
			return 2;
		}
		else if( lhsPath.empty() )
		{
			lhsPath = a;
		}
		else if( rhsPath.empty() )
		{
			rhsPath = a;
		}
		else
		{
			out.Errorf( "diff: unexpected argument '%s'\n", a.c_str() );
			return 2;
		}
	}

	if( lhsPath.empty() || rhsPath.empty() )
	{
		out.Errorf( "usage: diff <lhs> <rhs> [--ignore-meta] [--section <fourCC>] [--os]\n" );
		return 2;
	}

	bcToolByteSource_t lhsSrc, rhsSrc;
	std::string err;
	if( !lhsSrc.Open( lhsPath.c_str(), osMode, err ) )
	{
		out.Errorf( "diff lhs: %s\n", err.c_str() );
		return 2;
	}
	if( !rhsSrc.Open( rhsPath.c_str(), osMode, err ) )
	{
		out.Errorf( "diff rhs: %s\n", err.c_str() );
		return 2;
	}

	bcToolInfo_t lhsInfo, rhsInfo;
	if( !ParseContainerMetadata( lhsSrc, lhsInfo, err ) )
	{
		out.Errorf( "diff lhs '%s': %s\n", lhsPath.c_str(), err.c_str() );
		return 2;
	}
	if( !ParseContainerMetadata( rhsSrc, rhsInfo, err ) )
	{
		out.Errorf( "diff rhs '%s': %s\n", rhsPath.c_str(), err.c_str() );
		return 2;
	}

	if( !onlySection.empty() )
	{
		const int lIdx = FindToolSection( lhsInfo, onlySection.c_str() );
		const int rIdx = FindToolSection( rhsInfo, onlySection.c_str() );
		if( lIdx < 0 && rIdx < 0 )
		{
			out.Errorf( "diff: section '%s' not present in either file\n", onlySection.c_str() );
			return 2;
		}
		if( lIdx < 0 || rIdx < 0 )
		{
			out.Printf( "DIFF: section '%s' present only in %s\n",
						onlySection.c_str(), ( lIdx >= 0 ) ? "lhs" : "rhs" );
			return 1;
		}
		const int rc = CompareSectionBytes( lhsSrc, lhsInfo.sections[ ( size_t )lIdx ],
											rhsSrc, rhsInfo.sections[ ( size_t )rIdx ], out );
		if( rc == 0 )
		{
			out.Printf( "EQUAL: section '%s' (%llu bytes)\n",
						lhsInfo.sections[ ( size_t )lIdx ].name.c_str(),
						( unsigned long long )lhsInfo.sections[ ( size_t )lIdx ].size );
		}
		return rc;
	}

	if( lhsInfo.format != rhsInfo.format || lhsInfo.assetType != rhsInfo.assetType )
	{
		out.Printf( "DIFF: format/assetType differs (%s/%s vs %s/%s)\n",
					lhsInfo.formatName.c_str(), lhsInfo.assetType.c_str(),
					rhsInfo.formatName.c_str(), rhsInfo.assetType.c_str() );
		return 1;
	}
	if( lhsInfo.formatVersion != rhsInfo.formatVersion )
	{
		out.Printf( "DIFF: formatVersion differs (%u vs %u)\n",
					( unsigned int )lhsInfo.formatVersion, ( unsigned int )rhsInfo.formatVersion );
		return 1;
	}

	if( !ignoreMeta )
	{
		if( lhsInfo.flags != rhsInfo.flags )
		{
			out.Printf( "DIFF: header flags differ (0x%08x vs 0x%08x)\n",
						( unsigned int )lhsInfo.flags, ( unsigned int )rhsInfo.flags );
			return 1;
		}
		if( lhsInfo.sourceCRC != rhsInfo.sourceCRC )
		{
			out.Printf( "DIFF: sourceCRC differs (0x%08x vs 0x%08x)\n",
						( unsigned int )lhsInfo.sourceCRC, ( unsigned int )rhsInfo.sourceCRC );
			return 1;
		}
		if( lhsInfo.contentHash64 != rhsInfo.contentHash64 )
		{
			out.Printf( "DIFF: contentHash64 differs (0x%016llx vs 0x%016llx)\n",
						( unsigned long long )lhsInfo.contentHash64, ( unsigned long long )rhsInfo.contentHash64 );
			return 1;
		}
		if( lhsInfo.sourceTimestamp != rhsInfo.sourceTimestamp )
		{
			out.Printf( "DIFF: sourceTimestamp differs (%lld vs %lld)\n",
						( long long )lhsInfo.sourceTimestamp, ( long long )rhsInfo.sourceTimestamp );
			return 1;
		}
		if( lhsInfo.sourceLength != rhsInfo.sourceLength )
		{
			out.Printf( "DIFF: sourceLength differs (%llu vs %llu)\n",
						( unsigned long long )lhsInfo.sourceLength, ( unsigned long long )rhsInfo.sourceLength );
			return 1;
		}
		if( lhsInfo.assetFlags != rhsInfo.assetFlags )
		{
			out.Printf( "DIFF: assetFlags differ (0x%08x vs 0x%08x)\n",
						( unsigned int )lhsInfo.assetFlags, ( unsigned int )rhsInfo.assetFlags );
			return 1;
		}
	}

	if( lhsInfo.sections.size() != rhsInfo.sections.size() )
	{
		out.Printf( "DIFF: section count differs (%u vs %u)\n",
					( unsigned int )lhsInfo.sections.size(), ( unsigned int )rhsInfo.sections.size() );
		return 1;
	}

	for( size_t i = 0; i < lhsInfo.sections.size(); ++i )
	{
		const bcToolSection_t& l = lhsInfo.sections[ i ];
		const bcToolSection_t& r = rhsInfo.sections[ i ];
		if( l.name != r.name )
		{
			out.Printf( "DIFF: section[%u] name differs ('%s' vs '%s')\n",
						( unsigned int )i, l.name.c_str(), r.name.c_str() );
			return 1;
		}
		if( l.version != r.version )
		{
			out.Printf( "DIFF: section '%s' version differs (%u vs %u)\n",
						l.name.c_str(), ( unsigned int )l.version, ( unsigned int )r.version );
			return 1;
		}
		if( !ignoreMeta && l.flags != r.flags )
		{
			out.Printf( "DIFF: section '%s' flags differ (0x%08x vs 0x%08x)\n",
						l.name.c_str(), ( unsigned int )l.flags, ( unsigned int )r.flags );
			return 1;
		}
		const int rc = CompareSectionBytes( lhsSrc, l, rhsSrc, r, out );
		if( rc != 0 )
		{
			return rc;
		}
	}

	out.Printf( "EQUAL: %s == %s (%s/%s, %u sections)\n",
				lhsPath.c_str(), rhsPath.c_str(),
				lhsInfo.formatName.c_str(), lhsInfo.assetType.c_str(),
				( unsigned int )lhsInfo.sections.size() );
	return 0;
}

int DispatchSubcommand( const std::string& subcmd, const std::vector<std::string>& subArgs, bool cliMode )
{
	bcToolOut_t out{ cliMode };
	if( idStr::Icmp( subcmd.c_str(), "inspect" ) == 0 )
	{
		return CmdInspect( subArgs, out );
	}
	if( idStr::Icmp( subcmd.c_str(), "verify" ) == 0 )
	{
		return CmdVerify( subArgs, out );
	}
	if( idStr::Icmp( subcmd.c_str(), "diff" ) == 0 )
	{
		return CmdDiff( subArgs, out );
	}
	out.Errorf( "unknown binary container command '%s' (expected inspect, verify, or diff)\n", subcmd.c_str() );
	return 2;
}

} // namespace

/*
================
BC_IsToolSubcommand
================
*/
bool BC_IsToolSubcommand( const char* arg )
{
	if( arg == NULL || arg[ 0 ] == '\0' )
	{
		return false;
	}
	return ( idStr::Icmp( arg, "inspect" ) == 0 ||
			 idStr::Icmp( arg, "verify" ) == 0 ||
			 idStr::Icmp( arg, "diff" ) == 0 );
}

/*
================
BC_RunToolCLI
================
*/
int BC_RunToolCLI( int argc, char** argv )
{
	std::string subcmd;
	std::vector<std::string> subArgs;

	for( int i = 1; i < argc; ++i )
	{
		if( argv[ i ] == NULL )
		{
			continue;
		}
		if( idStr::Icmp( argv[ i ], "+set" ) == 0 )
		{
			if( i + 2 < argc )
			{
				i += 2;
				continue;
			}
			break;
		}
		if( idStr::Icmp( argv[ i ], "-t" ) == 0 || idStr::Icmp( argv[ i ], "-nogui" ) == 0 )
		{
			continue;
		}
		if( subcmd.empty() && idStr::Icmp( argv[ i ], "--os" ) == 0 )
		{
			subArgs.emplace_back( argv[ i ] );
			continue;
		}
		if( subcmd.empty() )
		{
			subcmd = argv[ i ];
		}
		else
		{
			subArgs.emplace_back( argv[ i ] );
		}
	}

	if( subcmd.empty() )
	{
		fprintf( stderr, "usage: rbdmap <inspect|verify|diff> [options]\n" );
		return 2;
	}

	return DispatchSubcommand( subcmd, subArgs, true );
}

/*
===============================================================================
	Engine Console Commands (assetInspect, assetVerify, assetDiff)
===============================================================================
*/

CONSOLE_COMMAND( assetInspect, "Inspect binary container (UBC1/BAAS/SNDM/SNDB): assetInspect <path> [--sections] [--by-size] [--hex <fourCC>] [--json] [--os]", NULL )
{
	std::vector<std::string> subArgs;
	for( int i = 1; i < args.Argc(); ++i )
	{
		subArgs.emplace_back( args.Argv( i ) );
	}
	DispatchSubcommand( "inspect", subArgs, false );
}

CONSOLE_COMMAND( assetVerify, "Verify binary container CRC32/padding: assetVerify <path> [--strict] [--check-source] [--source <path>] [--os]", NULL )
{
	std::vector<std::string> subArgs;
	for( int i = 1; i < args.Argc(); ++i )
	{
		subArgs.emplace_back( args.Argv( i ) );
	}
	DispatchSubcommand( "verify", subArgs, false );
}

CONSOLE_COMMAND( assetDiff, "Diff two binary containers: assetDiff <lhs> <rhs> [--ignore-meta] [--section <fourCC>] [--os]", NULL )
{
	std::vector<std::string> subArgs;
	for( int i = 1; i < args.Argc(); ++i )
	{
		subArgs.emplace_back( args.Argv( i ) );
	}
	DispatchSubcommand( "diff", subArgs, false );
}

/*
===============================================================================
	WP-BC3-Anims Self-Test: UBC1 'BANM' v102 Round-Trip, Fuzz & Gate BC-MEM-1
===============================================================================
*/

namespace
{

void RecomputeUbcAnimCRCs( std::vector<byte>& buf )
{
	if( buf.size() < sizeof( ubcHeader_t ) )
	{
		return;
	}
	ubcHeader_t hdr{};
	memcpy( &hdr, buf.data(), sizeof( hdr ) );
	hdr.totalFileBytes = ( uint64_t )buf.size();

	const size_t dirBytes = ( size_t )hdr.numSections * sizeof( ubcSectionEntry_t );
	if( hdr.numSections > 0 && sizeof( ubcHeader_t ) + dirBytes <= buf.size() )
	{
		ubcSectionEntry_t* dir = reinterpret_cast<ubcSectionEntry_t*>( buf.data() + sizeof( ubcHeader_t ) );
		for( uint16_t i = 0; i < hdr.numSections; ++i )
		{
			if( ( dir[ i ].flags & UBC_SEC_FLAG_HAS_CRC32 ) != 0 &&
				dir[ i ].size <= buf.size() &&
				dir[ i ].offset <= buf.size() - dir[ i ].size )
			{
				dir[ i ].crc32 = UbcCRC32( buf.data() + dir[ i ].offset, ( size_t )dir[ i ].size );
			}
		}
		hdr.sectionsCRC32 = UbcCRC32( dir, dirBytes );
	}
	else
	{
		hdr.sectionsCRC32 = UbcCRC32( NULL, 0 );
	}

	hdr.headerCRC32 = UbcCRC32( &hdr, offsetof( ubcHeader_t, headerCRC32 ) );
	memcpy( buf.data(), &hdr, sizeof( hdr ) );
}

int FindRawUbcSection( const std::vector<byte>& buf, const char fourCC[4], ubcSectionEntry_t& outSec )
{
	if( buf.size() < sizeof( ubcHeader_t ) )
	{
		return -1;
	}
	ubcHeader_t hdr{};
	memcpy( &hdr, buf.data(), sizeof( hdr ) );
	const size_t dirBytes = ( size_t )hdr.numSections * sizeof( ubcSectionEntry_t );
	if( sizeof( ubcHeader_t ) + dirBytes > buf.size() )
	{
		return -1;
	}
	const ubcSectionEntry_t* dir = reinterpret_cast<const ubcSectionEntry_t*>( buf.data() + sizeof( ubcHeader_t ) );
	for( uint16_t i = 0; i < hdr.numSections; ++i )
	{
		if( memcmp( dir[ i ].fourCC, fourCC, 4 ) == 0 )
		{
			outSec = dir[ i ];
			return ( int )i;
		}
	}
	return -1;
}

bool TryLoadBanmBuffer( const std::vector<byte>& buf,
						ID_TIME_T expectedDeclTs = 0,
						bool checkDeclTs = false )
{
	byte* aligned = ( byte* )Mem_AllocAligned( buf.size(), 64, TAG_IDFILE );
	if( aligned == NULL )
	{
		return false;
	}
	if( !buf.empty() )
	{
		memcpy( aligned, buf.data(), buf.size() );
	}
	idFile_Memory mem( "banm_fuzz", ( const char* )aligned, ( int )buf.size() );
	mem.TakeDataOwnership( 64 );
	idMD5Anim anim;
	return anim.LoadBinaryUBC( &mem, expectedDeclTs, checkDeclTs, 0, false );
}

} // namespace

CONSOLE_COMMAND( bcAnimSelfTest, "Run WP-BC3-Anims UBC1 'BANM' v102 round-trip, fuzz, and Gate BC-MEM-1 zero-copy tests", NULL )
{
	( void )args;

	int failures = 0;
	auto report = [&]( const char* name, bool ok, const char* detail = NULL )
	{
		if( ok )
		{
			common->Printf( "  [PASS] %s\n", name );
		}
		else
		{
			++failures;
			common->Printf( "  [FAIL] %s%s%s\n", name, ( detail != NULL ? ": " : "" ), ( detail != NULL ? detail : "" ) );
		}
	};

	common->Printf( "=== bcAnimSelfTest (WP-BC3-Anims / UBC1 'BANM' v102 / Gate BC-MEM-1) ===\n" );

	// Synthetic 4-joint, 5-frame clip with animated root + hips + head and static spine
	static constexpr int kNumFrames = 5;
	static constexpr int kFrameRate = 24;
	static constexpr int kAnimLength = ( ( kNumFrames - 1 ) * 1000 + kFrameRate - 1 ) / kFrameRate;
	static constexpr int kNumJoints = 4;
	static constexpr int kNumComps  = 8;
	static constexpr int kFramePad  = 1;
	static constexpr ID_TIME_T kSrcTs  = 1700000123LL;
	static constexpr uint64_t  kSrcLen = 4096ULL;
	static constexpr ID_TIME_T kDeclTs = 1712345678LL;

	const char* jointNames[ kNumJoints ]  = { "origin", "hips", "spine", "head" };
	const int   jointParents[ kNumJoints ] = { -1, 0, 1, 2 };
	const int   jointBits[ kNumJoints ]    = { ANIM_TX | ANIM_TY | ANIM_TZ, ANIM_QX | ANIM_QY | ANIM_QZ, 0, ANIM_TY | ANIM_QZ };
	const int   jointFirst[ kNumJoints ]   = { 0, 3, 0, 6 };

	idBounds bounds[ kNumFrames ];
	for( int f = 0; f < kNumFrames; ++f )
	{
		bounds[ f ][ 0 ].Set( -10.0f - ( float )f, -12.0f, 0.0f );
		bounds[ f ][ 1 ].Set( 10.0f + ( float )f, 12.0f, 72.0f );
	}

	idJointQuat baseFrame[ kNumJoints ];
	for( int j = 0; j < kNumJoints; ++j )
	{
		baseFrame[ j ].q.Set( 0.0f, 0.0f, 0.0f, 1.0f );
		baseFrame[ j ].t.Set( ( float )j * 2.0f, ( float )j * -1.0f, ( float )j * 16.0f );
		baseFrame[ j ].w = 1234.5f; // deliberately dirty: writer MUST zero w = 0.0f on disk!
	}
	baseFrame[ 0 ].t.Zero();

	float compFrames[ kNumFrames * kNumComps + kFramePad ];
	for( int f = 0; f < kNumFrames; ++f )
	{
		float* dst = compFrames + f * kNumComps;
		dst[ 0 ] = ( float )f * 1.0f;          // origin.tx
		dst[ 1 ] = ( float )f * -0.5f;         // origin.ty
		dst[ 2 ] = ( float )f * 0.125f;        // origin.tz
		dst[ 3 ] = 0.05f * ( float )f;         // hips.qx
		dst[ 4 ] = 0.02f * ( float )f;         // hips.qy
		dst[ 5 ] = -0.03f * ( float )f;        // hips.qz
		dst[ 6 ] = 2.5f + 0.25f * ( float )f;  // head.ty
		dst[ 7 ] = 0.1f * ( float )f;          // head.qz
	}
	compFrames[ kNumFrames * kNumComps ] = 999.0f; // deliberately dirty: writer MUST zero pad float = 0.0f!

	ubcAnimWriteInput_t in{};
	in.numFrames             = kNumFrames;
	in.frameRate             = kFrameRate;
	in.animLength            = kAnimLength;
	in.numJoints             = kNumJoints;
	in.numAnimatedComponents = kNumComps;
	in.jointFramePad         = kFramePad;
	in.totaldelta            = idVec3( 4.0f, -2.0f, 0.5f );
	in.animFlags             = 0;
	in.bounds                = bounds;
	in.jointNames            = jointNames;
	in.jointParents          = jointParents;
	in.jointAnimBits         = jointBits;
	in.jointFirstComp        = jointFirst;
	in.baseFrame             = baseFrame;
	in.componentFrames       = compFrames;
	in.sourceTimeStamp       = kSrcTs;
	in.sourceLength          = kSrcLen;
	in.declSourceTimeStamp   = kDeclTs;

	std::vector<byte> validBanmBytes;

	// 1. Write UBC1 'BANM' v102 + strict wire validation (CRCs, 0x00 pads, zeroed w & comp pad)
	{
		idFile_Memory mem( "banm_rt_write" );
		idStr err;
		bool ok = idMD5Anim::WriteBinaryUBCToMemory( &mem, in, &err );
		if( ok )
		{
			validBanmBytes.assign( ( const byte* )mem.GetDataPtr(), ( const byte* )mem.GetDataPtr() + mem.Length64() );

			idBinOwnedSlab verifySlab;
			ok = verifySlab.Allocate( validBanmBytes.size(), TAG_TEMP );
			if( ok )
			{
				memcpy( verifySlab.MutableData(), validBanmBytes.data(), validBanmBytes.size() );
				idBinContainerReader r;
				ok = r.OpenFromSlab( std::move( verifySlab ), BANM_UBC_ASSET_TYPE, BANM_UBC_FORMAT_VERSION, BANM_UBC_FORMAT_VERSION, 2 );
				if( ok )
				{
					const ubcHeader_t& h = r.GetHeader();
					const uint16_t expectedFlags = UBC_FLAG_FROM_SOURCE_CACHE | UBC_FLAG_ALIGN_64 | UBC_FLAG_SECTION_CRCS;
					if( h.containerFlags != expectedFlags ||
						h.sourceTimestamp != ( int64_t )kSrcTs ||
						h.sourceLength != kSrcLen ||
						h.numSections != 7 )
					{
						ok = false;
						err = "unexpected UBC1 header flags/metadata/section count";
					}
					const int baseIdx = r.FindSection( "BASE" );
					const int compIdx = r.FindSection( "COMP" );
					if( ok && ( baseIdx < 0 || compIdx < 0 ||
								( r.GetSection( compIdx ).flags & UBC_SEC_FLAG_BULK_MEDIA ) == 0 ||
								( r.GetSection( compIdx ).offset & 63ULL ) != 0ULL ) )
					{
						ok = false;
						err = "COMP flags or 64-B alignment mismatch";
					}
					if( ok )
					{
						idBinSpanReader baseSpan, compSpan;
						ok = r.GetSectionSpanByIndex( baseIdx, baseSpan ) && r.GetSectionSpanByIndex( compIdx, compSpan );
						const idJointQuat* diskBase = ok ? baseSpan.ReadArrayView<idJointQuat>( kNumJoints, 16 ) : nullptr;
						const float* diskComp = ok ? compSpan.ReadArrayView<float>( kNumFrames * kNumComps + kFramePad, 64 ) : nullptr;
						if( diskBase == nullptr || diskComp == nullptr )
						{
							ok = false;
							err = "ReadArrayView failed on BASE/COMP";
						}
						else
						{
							for( int j = 0; j < kNumJoints; ++j )
							{
								if( diskBase[ j ].w != 0.0f )
								{
									ok = false;
									err = "BASE joint w was not zeroed on disk";
									break;
								}
							}
							if( ok && diskComp[ kNumFrames * kNumComps ] != 0.0f )
							{
								ok = false;
								err = "COMP trailing pad float was not zeroed on disk";
							}
						}
					}
				}
				else
				{
					err = r.GetLastError();
				}
			}
		}
		report( "1. UBC1 'BANM' v102 write & strict wire validation", ok, err.IsEmpty() ? NULL : err.c_str() );
	}

	// 2. Single-slab zero-copy adoption directly from WriteBinaryUBCToMemory's idFile_Memory
	//    (Gate BC-MEM-1: TAG_IDFILE delta == 0, TAG_MD5_ANIM delta == 0) + decode & re-write parity
	{
		bool ok = true;
		idStr detail;

		idFile_Memory mem( "banm_zerocopy" );
		if( !idMD5Anim::WriteBinaryUBCToMemory( &mem, in, &detail ) )
		{
			ok = false;
			if( detail.IsEmpty() )
			{
				detail = "WriteBinaryUBCToMemory failed";
			}
		}
		else
		{
			const unsigned int idfileBefore = Mem_GetTagAllocationCount( TAG_IDFILE );
			const unsigned int animBefore   = Mem_GetTagAllocationCount( TAG_MD5_ANIM );
			const unsigned int totalBefore  = Mem_GetAllocationCount();

			idMD5Anim anim;
			const bool loaded = anim.LoadBinaryUBC( &mem, kDeclTs, true, kSrcTs, true, &detail );

			const unsigned int idfileDelta = Mem_GetTagAllocationCount( TAG_IDFILE ) - idfileBefore;
			const unsigned int animDelta   = Mem_GetTagAllocationCount( TAG_MD5_ANIM ) - animBefore;
			const unsigned int totalDelta  = Mem_GetAllocationCount() - totalBefore;

			if( !loaded || !anim.HasSlab() || !anim.SlabWasAdoptedZeroCopy() )
			{
				ok = false;
				if( detail.IsEmpty() )
				{
					detail = "LoadBinaryUBC did not adopt single slab zero-copy";
				}
			}
			else if( idfileDelta != 0 || animDelta != 0 || totalDelta != 0 )
			{
				ok = false;
				detail.Format( "Gate BC-MEM-1 alloc delta non-zero (TAG_IDFILE=%u TAG_MD5_ANIM=%u total=%u)",
							   idfileDelta, animDelta, totalDelta );
			}
			else if( anim.NumFrames() != kNumFrames || anim.NumJoints() != kNumJoints ||
					 anim.Length() != kAnimLength || anim.TotalMovementDelta() != in.totaldelta )
			{
				ok = false;
				detail = "scalar metadata mismatch after load";
			}

			// Verify single-frame & interpolated-frame decode + origin/bounds
			if( ok )
			{
				const int indexes[ kNumJoints ] = { 0, 1, 2, 3 };
				idJointQuat pose[ kNumJoints ];
				anim.GetSingleFrame( 2, pose, indexes, kNumJoints );
				if( std::fabs( pose[ 0 ].t.x - 2.0f ) > 1e-5f ||
					std::fabs( pose[ 0 ].t.y - ( -1.0f ) ) > 1e-5f ||
					std::fabs( pose[ 0 ].t.z - 0.25f ) > 1e-5f ||
					std::fabs( pose[ 2 ].t.z - 32.0f ) > 1e-5f ||
					std::fabs( pose[ 3 ].t.y - 3.0f ) > 1e-5f ||
					std::fabs( pose[ 3 ].q.z - 0.2f ) > 1e-5f )
				{
					ok = false;
					detail = "GetSingleFrame decoded values mismatch";
				}

				if( ok )
				{
					frameBlend_t blend{};
					blend.cycleCount = 2;
					blend.frame1     = 1;
					blend.frame2     = 3;
					blend.frontlerp  = 0.5f;
					blend.backlerp   = 0.5f;
					anim.GetInterpolatedFrame( blend, pose, indexes, kNumJoints );
					// Expected origin.t = lerp(frame1=(1,-0.5,0.125), frame3=(3,-1.5,0.375), 0.5) + 2*(4,-2,0.5) = (10,-5,1.25)
					if( std::fabs( pose[ 0 ].t.x - 10.0f ) > 1e-4f ||
						std::fabs( pose[ 0 ].t.y - ( -5.0f ) ) > 1e-4f ||
						std::fabs( pose[ 0 ].t.z - 1.25f ) > 1e-4f )
					{
						ok = false;
						detail = "GetInterpolatedFrame values mismatch";
					}
				}

				if( ok )
				{
					idVec3 originOut;
					anim.GetOrigin( originOut, 0, 0 );
					idBounds bndsOut;
					anim.GetBounds( bndsOut, 0, 0 );
					idBounds expectedBnds = bounds[ 0 ];
					expectedBnds.AddBounds( bounds[ 1 ] );
					if( originOut != vec3_origin || bndsOut != expectedBnds )
					{
						ok = false;
						detail = "GetOrigin/GetBounds mismatch";
					}
				}

				// Slab-backed re-serialization must be bit-for-bit identical
				if( ok )
				{
					idFile_Memory rtMem( "banm_rt_second" );
					if( !anim.WriteBinaryUBC( &rtMem, kSrcTs, kSrcLen, kDeclTs ) ||
						( size_t )rtMem.Length64() != validBanmBytes.size() ||
						memcmp( rtMem.GetDataPtr(), validBanmBytes.data(), validBanmBytes.size() ) != 0 )
					{
						ok = false;
						detail = "re-serialized BANM bytes differ from original";
					}
				}
			}
		}

		report( "2. Gate BC-MEM-1 zero-copy single-slab adopt, decode & bit-exact round-trip", ok, detail.IsEmpty() ? NULL : detail.c_str() );
	}

	// 3. Write-time uint16_t / int16_t overflow protection (never silently truncate!)
	{
		bool ok = true;
		idFile_Memory dummy( "banm_overflow" );
		ubcAnimWriteInput_t badJoints = in;
		badJoints.numJoints = 32768;
		if( idMD5Anim::WriteBinaryUBCToMemory( &dummy, badJoints ) )
		{
			ok = false;
		}
		ubcAnimWriteInput_t badComps = in;
		badComps.numAnimatedComponents = 65536;
		if( idMD5Anim::WriteBinaryUBCToMemory( &dummy, badComps ) )
		{
			ok = false;
		}
		report( "3. Write-time overflow guards (numJoints > 32767, numAnimatedComponents > 65535)", ok );
	}

	// 4. Malformed 'BANM' v102 fuzz suite (valid CRCs, invalid section payloads)
	{
		bool ok = !validBanmBytes.empty();
		idStr detail;

		auto expectReject = [&]( const char* caseName, const std::vector<byte>& mutated, ID_TIME_T declTs = 0, bool checkDecl = false )
		{
			if( TryLoadBanmBuffer( mutated, declTs, checkDecl ) )
			{
				ok = false;
				if( detail.IsEmpty() )
				{
					detail = caseName;
				}
			}
		};

		if( ok )
		{
			// Fuzz 4a: Bad 'META' size (44 B instead of 48 B)
			{
				std::vector<byte> m = validBanmBytes;
				ubcSectionEntry_t sec{};
				const int idx = FindRawUbcSection( m, "META", sec );
				if( idx >= 0 )
				{
					ubcSectionEntry_t* dir = reinterpret_cast<ubcSectionEntry_t*>( m.data() + sizeof( ubcHeader_t ) );
					dir[ idx ].size = 44;
					RecomputeUbcAnimCRCs( m );
					expectReject( "fuzz_bad_meta_size", m );
				}
			}

			// Fuzz 4b: OOB firstComponent (firstComponent + popcount(animBits) > numAnimatedComponents)
			{
				std::vector<byte> m = validBanmBytes;
				ubcSectionEntry_t sec{};
				if( FindRawUbcSection( m, "JHOT", sec ) >= 0 )
				{
					ubcAnimJointHot_t* hot = reinterpret_cast<ubcAnimJointHot_t*>( m.data() + sec.offset );
					hot[ 3 ].firstComponent = 7; // popcount(ANIM_TY|ANIM_QZ) == 2 -> 7 + 2 = 9 > 8!
					RecomputeUbcAnimCRCs( m );
					expectReject( "fuzz_oob_firstComponent", m );
				}
			}

			// Fuzz 4c: Truncated 'COMP' section (missing trailing jointFramePad float)
			{
				std::vector<byte> m = validBanmBytes;
				ubcSectionEntry_t sec{};
				const int idx = FindRawUbcSection( m, "COMP", sec );
				if( idx >= 0 && sec.size >= 4 )
				{
					ubcSectionEntry_t* dir = reinterpret_cast<ubcSectionEntry_t*>( m.data() + sizeof( ubcHeader_t ) );
					dir[ idx ].size -= 4;
					RecomputeUbcAnimCRCs( m );
					expectReject( "fuzz_truncated_comp", m );
				}
			}

			// Fuzz 4d: Non-NUL-terminated 'STRS' (trailing byte != '\0')
			{
				std::vector<byte> m = validBanmBytes;
				ubcSectionEntry_t sec{};
				if( FindRawUbcSection( m, "STRS", sec ) >= 0 && sec.size >= 1 )
				{
					m[ ( size_t )( sec.offset + sec.size - 1 ) ] = 'X';
					RecomputeUbcAnimCRCs( m );
					expectReject( "fuzz_non_nul_strs_tail", m );
				}
			}

			// Fuzz 4e: Leading 'STRS'[0] != '\0'
			{
				std::vector<byte> m = validBanmBytes;
				ubcSectionEntry_t sec{};
				if( FindRawUbcSection( m, "STRS", sec ) >= 0 && sec.size >= 1 )
				{
					m[ ( size_t )sec.offset ] = 'A';
					RecomputeUbcAnimCRCs( m );
					expectReject( "fuzz_non_nul_strs_head", m );
				}
			}

			// Fuzz 4f: OOB nameStrOff in 'JHIE'
			{
				std::vector<byte> m = validBanmBytes;
				ubcSectionEntry_t jhieSec{}, strsSec{};
				if( FindRawUbcSection( m, "JHIE", jhieSec ) >= 0 && FindRawUbcSection( m, "STRS", strsSec ) >= 0 )
				{
					ubcAnimJointHie_t* hie = reinterpret_cast<ubcAnimJointHie_t*>( m.data() + jhieSec.offset );
					hie[ 1 ].nameStrOff = ( uint32_t )strsSec.size;
					RecomputeUbcAnimCRCs( m );
					expectReject( "fuzz_oob_nameStrOff", m );
				}
			}

			// Fuzz 4g: Invalid animBits (> 63)
			{
				std::vector<byte> m = validBanmBytes;
				ubcSectionEntry_t sec{};
				if( FindRawUbcSection( m, "JHOT", sec ) >= 0 )
				{
					ubcAnimJointHot_t* hot = reinterpret_cast<ubcAnimJointHot_t*>( m.data() + sec.offset );
					hot[ 0 ].animBits = 0x40;
					RecomputeUbcAnimCRCs( m );
					expectReject( "fuzz_invalid_animBits", m );
				}
			}

			// Fuzz 4h: Out-of-order parentNum (self-parent cycle)
			{
				std::vector<byte> m = validBanmBytes;
				ubcSectionEntry_t sec{};
				if( FindRawUbcSection( m, "JHIE", sec ) >= 0 )
				{
					ubcAnimJointHie_t* hie = reinterpret_cast<ubcAnimJointHie_t*>( m.data() + sec.offset );
					hie[ 1 ].parentNum = 1;
					RecomputeUbcAnimCRCs( m );
					expectReject( "fuzz_bad_parentNum", m );
				}
			}

			// Fuzz 4i: declSourceTimeStamp mismatch
			expectReject( "fuzz_declSourceTimeStamp_mismatch", validBanmBytes, kDeclTs + 1LL, true );

			// Fuzz 4j: jointFramePad == 0 in 'META'
			{
				std::vector<byte> m = validBanmBytes;
				ubcSectionEntry_t sec{};
				if( FindRawUbcSection( m, "META", sec ) >= 0 )
				{
					ubcAnimMeta_t* meta = reinterpret_cast<ubcAnimMeta_t*>( m.data() + sec.offset );
					meta->jointFramePad = 0;
					RecomputeUbcAnimCRCs( m );
					expectReject( "fuzz_zero_jointFramePad", m );
				}
			}

			// Fuzz 4k: Non-finite totaldelta in 'META'
			{
				std::vector<byte> m = validBanmBytes;
				ubcSectionEntry_t sec{};
				if( FindRawUbcSection( m, "META", sec ) >= 0 )
				{
					ubcAnimMeta_t* meta = reinterpret_cast<ubcAnimMeta_t*>( m.data() + sec.offset );
					meta->totaldelta[ 0 ] = std::numeric_limits<float>::quiet_NaN();
					RecomputeUbcAnimCRCs( m );
					expectReject( "fuzz_nan_totaldelta", m );
				}
			}
		}

		report( "4. Malformed 'BANM' v102 fuzz suite (11 cases)", ok, detail.IsEmpty() ? NULL : detail.c_str() );
	}

	if( failures == 0 )
	{
		common->Printf( "bcAnimSelfTest: PASS\n" );
	}
	else
	{
		common->Printf( "bcAnimSelfTest: FAIL (%d failures)\n", failures );
	}
}
