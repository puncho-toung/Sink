#include "ConvVfs.h"

#include "idlib/containers/SmfFormat.h"
#include "lz4.h"
#include "zlib.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace gltfconv
{

namespace
{

inline uint16_t ReadLE16( const uint8_t* p )
{
	return static_cast<uint16_t>( p[0] ) | ( static_cast<uint16_t>( p[1] ) << 8 );
}

inline uint32_t ReadLE32( const uint8_t* p )
{
	return static_cast<uint32_t>( p[0] ) |
		( static_cast<uint32_t>( p[1] ) << 8 ) |
		( static_cast<uint32_t>( p[2] ) << 16 ) |
		( static_cast<uint32_t>( p[3] ) << 24 );
}

inline int32_t ReadLEI32( const uint8_t* p )
{
	uint32_t u = ReadLE32( p );
	int32_t s = 0;
	std::memcpy( &s, &u, sizeof( s ) );
	return s;
}

inline uint32_t ReadBE32( const uint8_t* p )
{
	return ( static_cast<uint32_t>( p[0] ) << 24 ) |
		( static_cast<uint32_t>( p[1] ) << 16 ) |
		( static_cast<uint32_t>( p[2] ) << 8 ) |
		static_cast<uint32_t>( p[3] );
}

inline int32_t ReadBEI32( const uint8_t* p )
{
	uint32_t u = ReadBE32( p );
	int32_t s = 0;
	std::memcpy( &s, &u, sizeof( s ) );
	return s;
}

static constexpr size_t kMaxInflateBytes = 512u * 1024u * 1024u;
static constexpr uint16_t kCompResources = 0u;
static constexpr uint16_t kCompSmfNone   = 0x5300u;
static constexpr uint16_t kCompSmfLz4    = 0x5301u;

void MountSmfFile( std::unordered_map<std::string, VfsEntry>& entries, const std::string& smfPath )
{
	std::ifstream f( fs::u8path( smfPath ), std::ios::binary | std::ios::ate );
	if( !f )
	{
		return;
	}
	const std::streamoff fsz = f.tellg();
	if( fsz < static_cast<std::streamoff>( sizeof( smfHeader_t ) ) )
	{
		return;
	}
	const uint64_t fileSize = static_cast<uint64_t>( fsz );
	f.seekg( 0, std::ios::beg );

	smfHeader_t hdr{};
	if( !f.read( reinterpret_cast<char*>( &hdr ), sizeof( hdr ) ) )
	{
		return;
	}
	if( !SmfValidateHeader( hdr, fileSize ) )
	{
		return;
	}
	if( hdr.entryCount == 0u )
	{
		return;
	}

	smfIndexLayout_t layout{};
	if( !SmfComputeIndexLayout( hdr.entryCount, hdr.stringPoolBytes, layout ) || layout.indexBytes == 0ULL )
	{
		return;
	}

	std::vector<uint8_t> slab( static_cast<size_t>( layout.indexBytes ) );
	f.seekg( static_cast<std::streamoff>( hdr.indexOffset ), std::ios::beg );
	if( !f.read( reinterpret_cast<char*>( slab.data() ), static_cast<std::streamsize>( slab.size() ) ) )
	{
		return;
	}
	if( !SmfValidateIndex( hdr, slab.data(), slab.size() ) )
	{
		return;
	}

	const smfEntry_t* smfEntries = reinterpret_cast<const smfEntry_t*>( slab.data() );
	const char* stringPool       = reinterpret_cast<const char*>( slab.data() + layout.stringPoolRelOffset );

	for( uint32_t i = 0u; i < hdr.entryCount; ++i )
	{
		const smfEntry_t& se = smfEntries[i];
		if( se.compression != SMF_COMP_NONE && se.compression != SMF_COMP_LZ4_CHUNKED )
		{
			continue;
		}
		if( se.uncompressedSize > kMaxInflateBytes )
		{
			continue;
		}
		std::string rawName( stringPool + se.nameOffset, se.nameLen );
		std::string cname = CanonicalPath( rawName );
		if( cname.empty() )
		{
			continue;
		}
		VfsEntry e;
		e.type              = VfsEntry::SourceType::Resources;
		e.canonicalName     = cname;
		e.containerPath     = smfPath;
		e.offset            = se.dataOffset;
		e.compressedSize    = se.storedSize;
		e.uncompressedSize  = se.uncompressedSize;
		e.compressionMethod = ( se.compression == SMF_COMP_NONE ) ? kCompSmfNone : kCompSmfLz4;
		entries[cname]      = std::move( e );
	}
}

fs::path PathFromUtf8( const std::string& p )
{
	return fs::u8path( p );
}

std::string Utf8FromPath( const fs::path& p )
{
	return p.u8string();
}

bool InflateRawDeflate( const uint8_t* src, size_t srcLen, std::vector<uint8_t>& dst, size_t expectedLen )
{
	if( expectedLen > kMaxInflateBytes || srcLen > 0xFFFFFFFFu )
	{
		return false;
	}
	dst.assign( expectedLen, 0 );
	z_stream zs;
	std::memset( &zs, 0, sizeof( zs ) );
	if( inflateInit2( &zs, -MAX_WBITS ) != Z_OK )
	{
		return false;
	}
	zs.next_in = const_cast<Bytef*>( src );
	zs.avail_in = static_cast<uInt>( srcLen );
	zs.next_out = dst.data();
	zs.avail_out = static_cast<uInt>( dst.size() );

	int rc = Z_OK;
	while( rc != Z_STREAM_END )
	{
		if( zs.avail_out == 0 )
		{
			size_t oldSz = dst.size();
			if( oldSz >= kMaxInflateBytes )
			{
				inflateEnd( &zs );
				return false;
			}
			size_t grow = std::min( kMaxInflateBytes, oldSz + std::max<size_t>( 4096, oldSz / 2 ) );
			dst.resize( grow );
			zs.next_out = dst.data() + zs.total_out;
			zs.avail_out = static_cast<uInt>( dst.size() - zs.total_out );
		}
		rc = inflate( &zs, Z_NO_FLUSH );
		if( rc != Z_OK && rc != Z_STREAM_END )
		{
			inflateEnd( &zs );
			return false;
		}
	}
	dst.resize( zs.total_out );
	inflateEnd( &zs );
	return true;
}

} // namespace

bool ConvVfs::ReadDiskFile( const std::string& diskPath, std::vector<uint8_t>& outBytes )
{
	std::ifstream f( PathFromUtf8( diskPath ), std::ios::binary | std::ios::ate );
	if( !f )
	{
		return false;
	}
	std::streamsize sz = f.tellg();
	if( sz < 0 )
	{
		return false;
	}
	outBytes.resize( static_cast<size_t>( sz ) );
	f.seekg( 0, std::ios::beg );
	if( sz > 0 && !f.read( reinterpret_cast<char*>( outBytes.data() ), sz ) )
	{
		return false;
	}
	return true;
}

bool ConvVfs::WriteDiskFile( const std::string& diskPath, const void* data, size_t size )
{
	std::error_code ec;
	fs::path p = PathFromUtf8( diskPath );
	if( p.has_parent_path() )
	{
		fs::create_directories( p.parent_path(), ec );
	}
	std::ofstream f( p, std::ios::binary | std::ios::trunc );
	if( !f )
	{
		return false;
	}
	if( size > 0 && !f.write( static_cast<const char*>( data ), static_cast<std::streamsize>( size ) ) )
	{
		return false;
	}
	return f.good();
}

void ConvVfs::MountResourcesFile( const std::string& resPath )
{
	std::ifstream f( PathFromUtf8( resPath ), std::ios::binary | std::ios::ate );
	if( !f )
	{
		return;
	}
	const std::streamoff fsz = f.tellg();
	if( fsz < 12 )
	{
		return;
	}
	const uint64_t fileSize = static_cast<uint64_t>( fsz );
	f.seekg( 0, std::ios::beg );

	uint8_t hdr[12] = {};
	if( !f.read( reinterpret_cast<char*>( hdr ), 12 ) )
	{
		return;
	}
	const uint32_t magic = ReadBE32( hdr + 0 );
	if( magic != 0xD000000Du )
	{
		return;
	}
	const uint32_t tableOffset = ReadBE32( hdr + 4 );
	const uint32_t tableLength = ReadBE32( hdr + 8 );
	if( tableLength < 4 || tableLength > 128u * 1024u * 1024u ||
		static_cast<uint64_t>( tableOffset ) + static_cast<uint64_t>( tableLength ) > fileSize )
	{
		return;
	}

	std::vector<uint8_t> table( tableLength );
	f.seekg( tableOffset, std::ios::beg );
	if( !f.read( reinterpret_cast<char*>( table.data() ), tableLength ) )
	{
		return;
	}

	size_t cur = 0;
	const int32_t numEntries = ReadBEI32( table.data() + cur );
	cur += 4;
	if( numEntries <= 0 )
	{
		return;
	}

	for( int32_t i = 0; i < numEntries; ++i )
	{
		if( cur + 4 > table.size() )
		{
			break;
		}
		const int32_t nameLen = ReadLEI32( table.data() + cur );
		cur += 4;
		if( nameLen < 0 || cur + static_cast<size_t>( nameLen ) + 8 > table.size() )
		{
			break;
		}
		std::string rawName( reinterpret_cast<const char*>( table.data() + cur ), static_cast<size_t>( nameLen ) );
		cur += static_cast<size_t>( nameLen );
		const int32_t entryOff = ReadBEI32( table.data() + cur );
		const int32_t entryLen = ReadBEI32( table.data() + cur + 4 );
		cur += 8;

		std::string cname = CanonicalPath( rawName );
		if( cname.empty() || entryOff < 0 || entryLen < 0 )
		{
			continue;
		}
		const uint64_t uOff = static_cast<uint64_t>( entryOff );
		const uint64_t uLen = static_cast<uint64_t>( entryLen );
		if( uOff > fileSize || uLen > fileSize - uOff || uLen > kMaxInflateBytes )
		{
			continue;
		}
		VfsEntry e;
		e.type = VfsEntry::SourceType::Resources;
		e.canonicalName = cname;
		e.containerPath = resPath;
		e.offset = uOff;
		e.compressedSize = uLen;
		e.uncompressedSize = uLen;
		m_entries[cname] = std::move( e );
	}
}

void ConvVfs::MountPk4File( const std::string& pk4Path )
{
	std::ifstream f( PathFromUtf8( pk4Path ), std::ios::binary | std::ios::ate );
	if( !f )
	{
		return;
	}
	const std::streamoff fileSize = f.tellg();
	if( fileSize < 22 )
	{
		return;
	}

	const size_t scanLen = static_cast<size_t>( std::min<std::streamoff>( fileSize, 65536 + 22 ) );
	std::vector<uint8_t> tail( scanLen );
	f.seekg( fileSize - static_cast<std::streamoff>( scanLen ), std::ios::beg );
	if( !f.read( reinterpret_cast<char*>( tail.data() ), static_cast<std::streamsize>( scanLen ) ) )
	{
		return;
	}

	size_t eocdOff = std::string::npos;
	for( size_t i = scanLen - 22 + 1; i > 0; --i )
	{
		size_t idx = i - 1;
		if( tail[idx] == 0x50 && tail[idx + 1] == 0x4B && tail[idx + 2] == 0x05 && tail[idx + 3] == 0x06 )
		{
			eocdOff = idx;
			break;
		}
	}
	if( eocdOff == std::string::npos )
	{
		return;
	}

	const uint16_t cdCount = ReadLE16( tail.data() + eocdOff + 10 );
	const uint32_t cdSize = ReadLE32( tail.data() + eocdOff + 12 );
	const uint32_t cdOffset = ReadLE32( tail.data() + eocdOff + 16 );
	if( static_cast<uint64_t>( cdOffset ) + cdSize > static_cast<uint64_t>( fileSize ) )
	{
		return;
	}

	std::vector<uint8_t> cd( cdSize );
	f.seekg( cdOffset, std::ios::beg );
	if( cdSize > 0 && !f.read( reinterpret_cast<char*>( cd.data() ), cdSize ) )
	{
		return;
	}

	size_t cur = 0;
	for( uint16_t i = 0; i < cdCount && cur + 46 <= cd.size(); ++i )
	{
		if( ReadLE32( cd.data() + cur ) != 0x02014B50u )
		{
			break;
		}
		const uint16_t method = ReadLE16( cd.data() + cur + 10 );
		const uint32_t compSize = ReadLE32( cd.data() + cur + 20 );
		const uint32_t uncompSize = ReadLE32( cd.data() + cur + 24 );
		const uint16_t nameLen = ReadLE16( cd.data() + cur + 28 );
		const uint16_t extraLen = ReadLE16( cd.data() + cur + 30 );
		const uint16_t commentLen = ReadLE16( cd.data() + cur + 32 );
		const uint32_t lfhOffset = ReadLE32( cd.data() + cur + 42 );
		cur += 46;
		if( cur + nameLen + extraLen + commentLen > cd.size() )
		{
			break;
		}
		std::string rawName( reinterpret_cast<const char*>( cd.data() + cur ), nameLen );
		cur += static_cast<size_t>( nameLen ) + extraLen + commentLen;

		if( rawName.empty() || rawName.back() == '/' )
		{
			continue;
		}
		if( method != 0 && method != 8 )
		{
			continue;
		}

		std::string cname = CanonicalPath( rawName );
		if( cname.empty() )
		{
			continue;
		}
		VfsEntry e;
		e.type = VfsEntry::SourceType::Pk4;
		e.canonicalName = cname;
		e.containerPath = pk4Path;
		e.offset = lfhOffset;
		e.compressedSize = compSize;
		e.uncompressedSize = uncompSize;
		e.compressionMethod = method;
		m_entries[cname] = std::move( e );
	}
}

void ConvVfs::MountLooseTree( const std::string& baseDir )
{
	std::error_code iterEc;
	fs::path root = PathFromUtf8( baseDir );
	for( fs::recursive_directory_iterator it( root, fs::directory_options::skip_permission_denied, iterEc );
		 it != fs::recursive_directory_iterator(); )
	{
		std::error_code entryEc;
		if( it->is_regular_file( entryEc ) && !entryEc )
		{
			std::string rel = fs::relative( it->path(), root, entryEc ).generic_u8string();
			if( !entryEc && !rel.empty() )
			{
				std::string ext = FileExtensionLower( rel );
				if( ext != ".pk4" && ext != ".smf" && ext != ".resources" && ext != ".crc" )
				{
					std::string cname = CanonicalPath( rel );
					if( !cname.empty() )
					{
						uintmax_t fsz = it->file_size( entryEc );
						if( !entryEc )
						{
							VfsEntry e;
							e.type = VfsEntry::SourceType::Loose;
							e.canonicalName = cname;
							e.containerPath = Utf8FromPath( it->path() );
							e.uncompressedSize = static_cast<uint64_t>( fsz );
							m_entries[cname] = std::move( e );
						}
					}
				}
			}
		}
		std::error_code stepEc;
		it.increment( stepEc );
		if( stepEc )
		{
			break;
		}
	}
}

bool ConvVfs::MountDir( const std::string& baseDir, std::string& outErr )
{
	std::error_code ec;
	const fs::path basePath = PathFromUtf8( baseDir );
	if( !fs::exists( basePath, ec ) || !fs::is_directory( basePath, ec ) )
	{
		outErr = "Base directory not found: " + baseDir;
		return false;
	}

	// 1. Collect all *.resources recursively (maps/*.resources first, then _ordered.resources, then _common.resources)
	std::vector<std::string> mapResources;
	std::vector<std::string> coreResources;
	std::error_code iterEc;
	for( fs::recursive_directory_iterator it( basePath, fs::directory_options::skip_permission_denied, iterEc );
		 it != fs::recursive_directory_iterator(); )
	{
		std::error_code entryEc;
		if( it->is_regular_file( entryEc ) && !entryEc )
		{
			std::string p = Utf8FromPath( it->path() );
			if( EndsWithNoCase( p, ".resources" ) )
			{
				std::string fname = ToLowerAscii( Utf8FromPath( it->path().filename() ) );
				if( fname == "_common.resources" || fname == "_ordered.resources" )
				{
					coreResources.push_back( p );
				}
				else
				{
					mapResources.push_back( p );
				}
			}
		}
		std::error_code stepEc;
		it.increment( stepEc );
		if( stepEc )
		{
			break;
		}
	}
	std::sort( mapResources.begin(), mapResources.end() );
	for( const std::string& r : mapResources )
	{
		MountResourcesFile( r );
	}
	// Mount _ordered then _common so _common wins over map resources
	for( const std::string& r : coreResources )
	{
		if( EndsWithNoCase( r, "_ordered.resources" ) )
		{
			MountResourcesFile( r );
		}
	}
	for( const std::string& r : coreResources )
	{
		if( EndsWithNoCase( r, "_common.resources" ) )
		{
			MountResourcesFile( r );
		}
	}

	// 2. Collect root-level *.pk4 (ascending order so higher alphabetical name overwrites lower, matching Doom 3 reverse-lex priority)
	std::vector<std::string> pk4s;
	std::error_code dirEc;
	for( fs::directory_iterator it( basePath, fs::directory_options::skip_permission_denied, dirEc );
		 it != fs::directory_iterator(); )
	{
		std::error_code entryEc;
		if( it->is_regular_file( entryEc ) && !entryEc )
		{
			std::string p = Utf8FromPath( it->path() );
			if( EndsWithNoCase( p, ".pk4" ) )
			{
				pk4s.push_back( p );
			}
		}
		std::error_code stepEc;
		it.increment( stepEc );
		if( stepEc )
		{
			break;
		}
	}
	std::sort( pk4s.begin(), pk4s.end() );
	for( const std::string& pk : pk4s )
	{
		MountPk4File( pk );
	}

	// 3. Collect <dir>/*.smf and <dir>/maps/*.smf (Stage-2 precedence: loose > .smf > .pk4 > .resources)
	auto collectDirSmfs = []( const fs::path& dir, std::vector<std::string>& outList )
	{
		std::error_code dirEc;
		if( !fs::exists( dir, dirEc ) || !fs::is_directory( dir, dirEc ) )
		{
			return;
		}
		for( fs::directory_iterator it( dir, fs::directory_options::skip_permission_denied, dirEc );
			 it != fs::directory_iterator(); )
		{
			std::error_code entryEc;
			if( it->is_regular_file( entryEc ) && !entryEc )
			{
				std::string p = Utf8FromPath( it->path() );
				if( EndsWithNoCase( p, ".smf" ) )
				{
					outList.push_back( p );
				}
			}
			std::error_code stepEc;
			it.increment( stepEc );
			if( stepEc )
			{
				break;
			}
		}
		std::sort( outList.begin(), outList.end() );
	};

	std::vector<std::string> rootSmfs;
	std::vector<std::string> mapSmfs;
	collectDirSmfs( basePath, rootSmfs );
	collectDirSmfs( basePath / "maps", mapSmfs );
	for( const std::string& s : rootSmfs )
	{
		MountSmfFile( m_entries, s );
	}
	for( const std::string& s : mapSmfs )
	{
		MountSmfFile( m_entries, s );
	}

	// 4. Loose files on disk have highest priority
	MountLooseTree( baseDir );
	return true;
}

bool ConvVfs::Exists( const std::string& vpath ) const
{
	return m_entries.find( CanonicalPath( vpath ) ) != m_entries.end();
}

bool ConvVfs::ReadFile( const std::string& vpath, std::vector<uint8_t>& outBytes, std::string* outOrigin ) const
{
	auto it = m_entries.find( CanonicalPath( vpath ) );
	if( it == m_entries.end() )
	{
		return false;
	}
	const VfsEntry& e = it->second;
	if( outOrigin != nullptr )
	{
		*outOrigin = e.containerPath;
	}

	if( e.type == VfsEntry::SourceType::Loose )
	{
		return ReadDiskFile( e.containerPath, outBytes );
	}

	if( e.type == VfsEntry::SourceType::Resources )
	{
		std::ifstream f( PathFromUtf8( e.containerPath ), std::ios::binary | std::ios::ate );
		if( !f )
		{
			return false;
		}
		const std::streamoff fsz = f.tellg();
		if( fsz < 0 || e.uncompressedSize > kMaxInflateBytes )
		{
			return false;
		}
		const uint64_t fileSize = static_cast<uint64_t>( fsz );

		if( e.compressionMethod == kCompSmfLz4 )
		{
			if( e.uncompressedSize == 0ULL || e.uncompressedSize > SMF_MAX_COMPRESSED_ENTRY_BYTES ||
				e.compressedSize < 17ULL || e.offset > fileSize || e.compressedSize > fileSize - e.offset )
			{
				return false;
			}
			std::vector<uint8_t> comp( static_cast<size_t>( e.compressedSize ) );
			f.seekg( static_cast<std::streamoff>( e.offset ), std::ios::beg );
			if( !f.read( reinterpret_cast<char*>( comp.data() ), static_cast<std::streamsize>( comp.size() ) ) )
			{
				return false;
			}
			const uint32_t chunkSize = ReadLE32( comp.data() + 0u );
			const uint32_t numChunks = ReadLE32( comp.data() + 4u );
			const uint64_t tableBytes = 8ULL + ( static_cast<uint64_t>( numChunks ) + 1ULL ) * 4ULL;
			if( tableBytes > comp.size() )
			{
				return false;
			}
			std::vector<uint32_t> offsets( static_cast<size_t>( numChunks ) + 1u );
			for( uint32_t k = 0u; k <= numChunks; ++k )
			{
				offsets[k] = ReadLE32( comp.data() + 8u + static_cast<size_t>( k ) * 4u );
			}
			if( !SmfValidateLz4ChunkTable( e.uncompressedSize, e.compressedSize, chunkSize, numChunks, offsets.data() ) )
			{
				return false;
			}
			outBytes.resize( static_cast<size_t>( e.uncompressedSize ) );
			for( uint32_t k = 0u; k < numChunks; ++k )
			{
				const uint32_t rawChunkLen = ( k + 1u < numChunks )
					? SMF_LZ4_CHUNK_BYTES
					: static_cast<uint32_t>( e.uncompressedSize - static_cast<uint64_t>( k ) * static_cast<uint64_t>( SMF_LZ4_CHUNK_BYTES ) );
				const uint32_t curOff   = offsets[k];
				const uint32_t chunkLen = offsets[k + 1u] - curOff;
				uint8_t* dstChunk       = outBytes.data() + static_cast<size_t>( k ) * static_cast<size_t>( SMF_LZ4_CHUNK_BYTES );
				if( chunkLen == rawChunkLen )
				{
					std::memcpy( dstChunk, comp.data() + curOff, rawChunkLen );
				}
				else
				{
					const int dec = LZ4_decompress_safe(
						reinterpret_cast<const char*>( comp.data() + curOff ),
						reinterpret_cast<char*>( dstChunk ),
						static_cast<int>( chunkLen ),
						static_cast<int>( rawChunkLen ) );
					if( dec != static_cast<int>( rawChunkLen ) )
					{
						return false;
					}
				}
			}
			return true;
		}

		// Legacy .resources or SMF_COMP_NONE (STORE)
		if( e.compressionMethod != kCompResources && e.compressionMethod != kCompSmfNone )
		{
			return false;
		}
		if( e.uncompressedSize == 0ULL )
		{
			outBytes.clear();
			return true;
		}
		if( e.offset > fileSize || e.uncompressedSize > fileSize - e.offset )
		{
			return false;
		}
		outBytes.resize( static_cast<size_t>( e.uncompressedSize ) );
		f.seekg( static_cast<std::streamoff>( e.offset ), std::ios::beg );
		if( !f.read( reinterpret_cast<char*>( outBytes.data() ), static_cast<std::streamsize>( e.uncompressedSize ) ) )
		{
			return false;
		}
		return true;
	}

	// Pk4 ZIP entry
	std::ifstream f( PathFromUtf8( e.containerPath ), std::ios::binary | std::ios::ate );
	if( !f )
	{
		return false;
	}
	const std::streamoff fsz = f.tellg();
	if( fsz < 30 )
	{
		return false;
	}
	const uint64_t fileSize = static_cast<uint64_t>( fsz );
	if( e.offset > fileSize - 30 )
	{
		return false;
	}
	uint8_t lfh[30] = {};
	f.seekg( static_cast<std::streamoff>( e.offset ), std::ios::beg );
	if( !f.read( reinterpret_cast<char*>( lfh ), 30 ) || ReadLE32( lfh ) != 0x04034B50u )
	{
		return false;
	}
	const uint16_t nameLen = ReadLE16( lfh + 26 );
	const uint16_t extraLen = ReadLE16( lfh + 28 );
	const uint64_t dataOffset = e.offset + 30ull + nameLen + extraLen;
	if( dataOffset > fileSize || e.compressedSize > fileSize - dataOffset || e.uncompressedSize > kMaxInflateBytes )
	{
		return false;
	}

	std::vector<uint8_t> comp( static_cast<size_t>( e.compressedSize ) );
	f.seekg( static_cast<std::streamoff>( dataOffset ), std::ios::beg );
	if( e.compressedSize > 0 &&
		!f.read( reinterpret_cast<char*>( comp.data() ), static_cast<std::streamsize>( e.compressedSize ) ) )
	{
		return false;
	}

	if( e.compressionMethod == 0 )
	{
		outBytes = std::move( comp );
		return true;
	}
	if( e.compressionMethod == 8 )
	{
		return InflateRawDeflate( comp.data(), comp.size(), outBytes, static_cast<size_t>( e.uncompressedSize ) );
	}
	return false;
}

std::vector<std::string> ConvVfs::ListFiles( const std::string& prefix, const std::string& ext ) const
{
	const std::string cPrefix = CanonicalPath( prefix );
	if( !prefix.empty() && cPrefix.empty() )
	{
		return {};
	}
	std::string cExt = ToLowerAscii( ext );
	if( !cExt.empty() && cExt.front() != '.' )
	{
		cExt = "." + cExt;
	}
	std::vector<std::string> out;
	for( const auto& kv : m_entries )
	{
		if( !cPrefix.empty() && kv.first.compare( 0, cPrefix.size(), cPrefix ) != 0 )
		{
			continue;
		}
		if( !cExt.empty() && !EndsWithNoCase( kv.first, cExt ) )
		{
			continue;
		}
		out.push_back( kv.first );
	}
	std::sort( out.begin(), out.end() );
	return out;
}

std::vector<std::string> ConvVfs::ListAllFiles() const
{
	std::vector<std::string> out;
	out.reserve( m_entries.size() );
	for( const auto& kv : m_entries )
	{
		out.push_back( kv.first );
	}
	std::sort( out.begin(), out.end() );
	return out;
}

bool ConvVfs::ResolveModel( const std::string& requestedPath, std::string& outResolvedVfsPath, bool& outIsBinary ) const
{
	std::string canon = CanonicalPath( requestedPath );
	if( Exists( canon ) )
	{
		outResolvedVfsPath = canon;
		std::string ext = FileExtensionLower( canon );
		outIsBinary = ( ext == ".bmd5mesh" || ext == ".blwo" || ext == ".base" || ext == ".bma" || ext == ".bobj" ||
			ext == ".bflt" || ext == ".bglb" || ext == ".bgltf" );
		return true;
	}

	// Check BFG precompiled generated/rendermodels/<stem>.b<ext>
	std::string ext = FileExtensionLower( canon );
	if( !ext.empty() && ext.size() >= 2 )
	{
		std::string binCandidate = "generated/rendermodels/" + StripExtension( canon ) + ".b" + ext.substr( 1 );
		if( Exists( binCandidate ) )
		{
			outResolvedVfsPath = binCandidate;
			outIsBinary = true;
			return true;
		}
	}

	return false;
}

bool ConvVfs::ResolveAnim( const std::string& requestedPath, std::string& outResolvedVfsPath, bool& outIsBinary ) const
{
	std::string canon = CanonicalPath( requestedPath );
	if( Exists( canon ) )
	{
		outResolvedVfsPath = canon;
		outIsBinary = EndsWithNoCase( canon, ".bmd5anim" );
		return true;
	}

	std::string binCandidate = "generated/anim/" + StripExtension( canon ) + ".bmd5anim";
	if( Exists( binCandidate ) )
	{
		outResolvedVfsPath = binCandidate;
		outIsBinary = true;
		return true;
	}

	return false;
}

bool ConvVfs::ResolveCamera( const std::string& requestedPath, std::string& outResolvedVfsPath, bool& outIsBinary,
	const std::string& unambiguousAnimKey ) const
{
	const std::string trimmedReq = TrimAscii( requestedPath );
	std::string canon = CanonicalPath( trimmedReq );
	if( canon.empty() )
	{
		return false;
	}

	std::string ext = FileExtensionLower( canon );
	if( Exists( canon ) )
	{
		outResolvedVfsPath = canon;
		outIsBinary = ( ext == ".bcanim" );
		return true;
	}

	std::string stem = StripExtension( canon );
	if( !stem.empty() && ( ext.empty() || ext == ".camera" || ext == ".md5cameras" ) )
	{
		std::string md5Candidate = stem + ".md5camera";
		if( Exists( md5Candidate ) )
		{
			outResolvedVfsPath = md5Candidate;
			outIsBinary = false;
			return true;
		}
	}

	if( !stem.empty() )
	{
		std::string fullBin = "generated/cameraanim/" + stem + ".bcanim";
		if( Exists( fullBin ) )
		{
			outResolvedVfsPath = fullBin;
			outIsBinary = true;
			return true;
		}
	}

	const std::string trimmedKey = TrimAscii( unambiguousAnimKey );
	if( !trimmedKey.empty() )
	{
		std::string keyCanon = CanonicalPath( trimmedKey );
		if( !keyCanon.empty() )
		{
			std::string keyBin = "generated/cameraanim/" + keyCanon + ".bcanim";
			if( Exists( keyBin ) )
			{
				outResolvedVfsPath = keyBin;
				outIsBinary = true;
				return true;
			}
		}
	}

	return false;
}

} // namespace gltfconv
