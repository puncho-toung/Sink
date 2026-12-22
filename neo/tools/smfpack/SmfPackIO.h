/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2024-2026 Robert Beckebans

Pure C++17 cross-platform 64-bit OS I/O, atomic file staging, filesystem
traversal, deterministic UTC time math, MD4, and SHA-256 for smfpack.

===========================================================================
*/

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace smfpack
{

// Unaligned endian-explicit integer helpers (zero strict-aliasing UB)
inline uint16_t ReadLE16( const uint8_t* p ) noexcept
{
	return static_cast<uint16_t>( p[0] ) |
	       ( static_cast<uint16_t>( p[1] ) << 8 );
}

inline uint32_t ReadLE32( const uint8_t* p ) noexcept
{
	return static_cast<uint32_t>( p[0] ) |
	       ( static_cast<uint32_t>( p[1] ) << 8 ) |
	       ( static_cast<uint32_t>( p[2] ) << 16 ) |
	       ( static_cast<uint32_t>( p[3] ) << 24 );
}

inline uint64_t ReadLE64( const uint8_t* p ) noexcept
{
	return static_cast<uint64_t>( ReadLE32( p ) ) |
	       ( static_cast<uint64_t>( ReadLE32( p + 4 ) ) << 32 );
}

inline uint32_t ReadBE32( const uint8_t* p ) noexcept
{
	return ( static_cast<uint32_t>( p[0] ) << 24 ) |
	       ( static_cast<uint32_t>( p[1] ) << 16 ) |
	       ( static_cast<uint32_t>( p[2] ) << 8 ) |
	       static_cast<uint32_t>( p[3] );
}

inline uint64_t ReadBE64( const uint8_t* p ) noexcept
{
	return ( static_cast<uint64_t>( ReadBE32( p ) ) << 32 ) |
	       static_cast<uint64_t>( ReadBE32( p + 4 ) );
}

inline void WriteLE16( uint8_t* p, uint16_t v ) noexcept
{
	p[0] = static_cast<uint8_t>( v & 0xFFu );
	p[1] = static_cast<uint8_t>( ( v >> 8 ) & 0xFFu );
}

inline void WriteLE32( uint8_t* p, uint32_t v ) noexcept
{
	p[0] = static_cast<uint8_t>( v & 0xFFu );
	p[1] = static_cast<uint8_t>( ( v >> 8 ) & 0xFFu );
	p[2] = static_cast<uint8_t>( ( v >> 16 ) & 0xFFu );
	p[3] = static_cast<uint8_t>( ( v >> 24 ) & 0xFFu );
}

inline void WriteLE64( uint8_t* p, uint64_t v ) noexcept
{
	WriteLE32( p, static_cast<uint32_t>( v & 0xFFFFFFFFULL ) );
	WriteLE32( p + 4, static_cast<uint32_t>( v >> 32 ) );
}

inline void WriteBE32( uint8_t* p, uint32_t v ) noexcept
{
	p[0] = static_cast<uint8_t>( ( v >> 24 ) & 0xFFu );
	p[1] = static_cast<uint8_t>( ( v >> 16 ) & 0xFFu );
	p[2] = static_cast<uint8_t>( ( v >> 8 ) & 0xFFu );
	p[3] = static_cast<uint8_t>( v & 0xFFu );
}

inline void WriteBE64( uint8_t* p, uint64_t v ) noexcept
{
	WriteBE32( p, static_cast<uint32_t>( v >> 32 ) );
	WriteBE32( p + 4, static_cast<uint32_t>( v & 0xFFFFFFFFULL ) );
}

// 64-byte aligned owned buffer (for SMF index slabs and verified reads)
class AlignedBuffer
{
public:
	AlignedBuffer() noexcept = default;
	~AlignedBuffer();

	AlignedBuffer( const AlignedBuffer& ) = delete;
	AlignedBuffer& operator=( const AlignedBuffer& ) = delete;

	AlignedBuffer( AlignedBuffer&& other ) noexcept;
	AlignedBuffer& operator=( AlignedBuffer&& other ) noexcept;

	bool Allocate( size_t bytes, size_t alignment = 64 );
	void Reset() noexcept;

	uint8_t*       Data() noexcept { return ptr_; }
	const uint8_t* Data() const noexcept { return ptr_; }
	size_t         Size() const noexcept { return size_; }
	bool           Empty() const noexcept { return size_ == 0; }

private:
	uint8_t* ptr_  = nullptr;
	size_t   size_ = 0;
};

struct FileStat
{
	bool     exists    = false;
	bool     isDir     = false;
	bool     isRegular = false;
	uint64_t size      = 0;
	int64_t  mtimeUtc  = 0;
};

// Stateless 64-bit random-access read-only OS file (thread-safe ReadAt)
class OSFileReader
{
public:
	OSFileReader() noexcept = default;
	~OSFileReader();

	OSFileReader( const OSFileReader& ) = delete;
	OSFileReader& operator=( const OSFileReader& ) = delete;

	OSFileReader( OSFileReader&& other ) noexcept;
	OSFileReader& operator=( OSFileReader&& other ) noexcept;

	bool     Open( const std::string& path, std::string& err );
	void     Close() noexcept;
	bool     IsOpen() const noexcept;
	uint64_t Length() const noexcept { return length_; }
	int64_t  MtimeUtc() const noexcept { return mtimeUtc_; }
	const std::string& Path() const noexcept { return path_; }

	bool ReadAt( uint64_t offset, void* dst, size_t len, std::string& err ) const;

private:
	std::string path_;
	uint64_t    length_   = 0;
	int64_t     mtimeUtc_ = 0;
#if defined( _WIN32 )
	void*       handle_   = nullptr;
#else
	int         fd_       = -1;
#endif
};

// Atomic file writer: writes to <out>.tmp.<pid>.<seq>, fsyncs, and atomically renames.
class AtomicFileWriter
{
public:
	AtomicFileWriter() noexcept = default;
	~AtomicFileWriter();

	AtomicFileWriter( const AtomicFileWriter& ) = delete;
	AtomicFileWriter& operator=( const AtomicFileWriter& ) = delete;

	bool     Open( const std::string& finalPath, std::string& err );
	bool     Write( const void* data, size_t len, std::string& err );
	bool     WriteZeros( uint64_t count, std::string& err );
	bool     Seek( uint64_t offset, std::string& err );
	uint64_t Tell() const noexcept { return curPos_; }
	uint64_t MaxSize() const noexcept { return maxPos_; }
	bool     Commit( std::string& err );
	void     Abort() noexcept;

private:
	std::string finalPath_;
	std::string tmpPath_;
	void*       fp_        = nullptr; // FILE*
	uint64_t    curPos_    = 0;
	uint64_t    maxPos_    = 0;
	bool        committed_ = false;
	std::vector<char> ioBuf_;
};

struct DiscoveredFile
{
	std::string relPath;  // slash-separated relative path (raw case preserved until normalized)
	std::string osPath;
	uint64_t    size     = 0;
	int64_t     mtimeUtc = 0;
};

// Path & filesystem utilities
std::string JoinPath( const std::string& a, const std::string& b );
std::string ParentDir( const std::string& path );
std::string BaseName( const std::string& path );
std::string LowerAscii( const std::string& s );
std::string FileExtensionLower( const std::string& path );
bool        EndsWithCI( const std::string& str, const std::string& suffix );
bool        StartsWithCI( const std::string& str, const std::string& prefix );

bool StatPath( const std::string& path, FileStat& out );
bool SetFileMtimeUtc( const std::string& path, int64_t mtimeUtc, std::string& err );
bool AreSameDirectory( const std::string& a, const std::string& b );
bool CreateDirsRecursive( const std::string& dirPath, std::string& err );
bool CreateParentDirs( const std::string& filePath, std::string& err );
bool RemoveFile( const std::string& path );
bool RemoveDirRecursive( const std::string& dirPath );
std::string MakeUniqueTempDir( const std::string& prefix, std::string& err );
#if defined( _WIN32 )
std::string WideToUtf8( const std::wstring& wide );
#endif

bool ListDirRecursive( const std::string& rootDir, std::vector<DiscoveredFile>& outFiles, std::string& err );
bool ListDirShallowBySuffix( const std::string& dirPath, const std::string& suffixCI, std::vector<std::string>& outNames );

bool ReadWholeFile( const std::string& osPath, std::vector<uint8_t>& out, std::string& err );
bool WriteWholeFileAtomic( const std::string& osPath, const void* data, size_t len, std::string& err );

// Deterministic timezone-free UTC arithmetic from DOS date/time (Howard Hinnant formula; NEVER mktime!)
int64_t DosDateTimeToUtc( uint16_t dosDate, uint16_t dosTime ) noexcept;

// Pure C++17 MD4 block checksum matching neo/idlib/hashing/MD4.cpp (for Doom 3 2004 pak000.pk4 detection)
uint32_t Md4BlockChecksum( const void* data, size_t length ) noexcept;

// Pure C++17 SHA-256 (for --verify and selftest bit-exact determinism checks)
struct Sha256Digest
{
	uint8_t bytes[32];
	bool operator==( const Sha256Digest& o ) const noexcept { return std::memcmp( bytes, o.bytes, 32 ) == 0; }
	bool operator!=( const Sha256Digest& o ) const noexcept { return !( *this == o ); }
};

class Sha256
{
public:
	Sha256() noexcept;
	void Update( const void* data, size_t len ) noexcept;
	Sha256Digest Finish() noexcept;

private:
	void Transform( const uint8_t block[64] ) noexcept;
	uint32_t state_[8];
	uint64_t bitCount_;
	uint8_t  buf_[64];
	size_t   bufLen_;
};

Sha256Digest Sha256Bytes( const void* data, size_t len ) noexcept;
bool         Sha256File( const std::string& osPath, Sha256Digest& out, std::string& err );
std::string  Sha256ToHex( const Sha256Digest& d );

} // namespace smfpack
