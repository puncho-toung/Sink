/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2024-2026 Robert Beckebans

Pure C++17 cross-platform 64-bit OS I/O, atomic file staging, filesystem
traversal, deterministic UTC time math, MD4, and SHA-256 for smfpack.

===========================================================================
*/

#if !defined( _WIN32 ) && !defined( _FILE_OFFSET_BITS )
	#define _FILE_OFFSET_BITS 64
#endif

#include "SmfPackIO.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined( _WIN32 )
	#ifndef WIN32_LEAN_AND_MEAN
		#define WIN32_LEAN_AND_MEAN
	#endif
	#ifndef NOMINMAX
		#define NOMINMAX
	#endif
	#include <windows.h>
	#include <io.h>
	#include <malloc.h>
#else
	#include <dirent.h>
	#include <fcntl.h>
	#include <sys/stat.h>
	#include <sys/types.h>
	#include <unistd.h>
#endif

namespace smfpack
{

namespace
{

std::atomic<uint64_t> gTmpSeq{ 1 };

#if defined( _WIN32 )

std::string WinLastErrorString( DWORD code );

std::wstring Utf8ToWideStrict( const std::string& utf8, bool& ok )
{
	ok = true;
	if( utf8.empty() )
	{
		return std::wstring();
	}
	const int needed = MultiByteToWideChar( CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>( utf8.size() ), nullptr, 0 );
	if( needed <= 0 )
	{
		ok = false;
		return std::wstring();
	}
	std::wstring out( static_cast<size_t>( needed ), L'\0' );
	if( MultiByteToWideChar( CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>( utf8.size() ), &out[0], needed ) <= 0 )
	{
		ok = false;
		return std::wstring();
	}
	return out;
}

std::wstring Utf8ToExplicitWidePath( const std::string& utf8, std::string& err )
{
	if( utf8.empty() )
	{
		err = "empty path";
		return std::wstring();
	}
	bool utfOk = false;
	std::wstring raw = Utf8ToWideStrict( utf8, utfOk );
	if( !utfOk )
	{
		err = "invalid UTF-8 path: '" + utf8 + "'";
		return std::wstring();
	}
	for( wchar_t& ch : raw )
	{
		if( ch == L'/' )
		{
			ch = L'\\';
		}
	}
	// Already an extended-length or device path
	if( raw.size() >= 4 && raw[0] == L'\\' && raw[1] == L'\\' && ( raw[2] == L'?' || raw[2] == L'.' ) && raw[3] == L'\\' )
	{
		return raw;
	}
	const DWORD req = GetFullPathNameW( raw.c_str(), 0, nullptr, nullptr );
	if( req == 0 )
	{
		err = "GetFullPathNameW failed on '" + utf8 + "': " + WinLastErrorString( GetLastError() );
		return std::wstring();
	}
	std::wstring full( static_cast<size_t>( req ), L'\0' );
	const DWORD got = GetFullPathNameW( raw.c_str(), req, &full[0], nullptr );
	if( got == 0 || got >= req )
	{
		err = "GetFullPathNameW failed on '" + utf8 + "': " + WinLastErrorString( GetLastError() );
		return std::wstring();
	}
	full.resize( static_cast<size_t>( got ) );
	if( full.size() >= 2 && full[0] == L'\\' && full[1] == L'\\' )
	{
		return L"\\\\?\\UNC\\" + full.substr( 2 );
	}
	return L"\\\\?\\" + full;
}

struct WinTlsEvent
{
	HANDLE h = nullptr;
	WinTlsEvent() noexcept
	{
		h = CreateEventW( nullptr, TRUE, FALSE, nullptr );
	}
	~WinTlsEvent() noexcept
	{
		if( h != nullptr )
		{
			CloseHandle( h );
			h = nullptr;
		}
	}
};

HANDLE GetThreadReadEvent() noexcept
{
	thread_local WinTlsEvent tlsEv;
	return tlsEv.h;
}

int64_t FileTimeToUnixUtc( const FILETIME& ft ) noexcept
{
	const uint64_t ticks = ( static_cast<uint64_t>( ft.dwHighDateTime ) << 32 ) |
	                       static_cast<uint64_t>( ft.dwLowDateTime );
	constexpr uint64_t kUnixEpochTicks = 116444736000000000ULL;
	if( ticks <= kUnixEpochTicks )
	{
		return 0;
	}
	return static_cast<int64_t>( ( ticks - kUnixEpochTicks ) / 10000000ULL );
}

FILETIME UnixUtcToFileTime( int64_t unixSec ) noexcept
{
	constexpr uint64_t kUnixEpochTicks = 116444736000000000ULL;
	const uint64_t sec   = ( unixSec > 0 ) ? static_cast<uint64_t>( unixSec ) : 0ULL;
	const uint64_t ticks = kUnixEpochTicks + sec * 10000000ULL;
	FILETIME ft{};
	ft.dwLowDateTime  = static_cast<DWORD>( ticks & 0xFFFFFFFFULL );
	ft.dwHighDateTime = static_cast<DWORD>( ticks >> 32 );
	return ft;
}

std::string WinLastErrorString( DWORD code )
{
	char buf[64];
	std::snprintf( buf, sizeof( buf ), "Win32 error %lu", static_cast<unsigned long>( code ) );
	return std::string( buf );
}

uint64_t CurrentPid() noexcept
{
	return static_cast<uint64_t>( GetCurrentProcessId() );
}

#else

uint64_t CurrentPid() noexcept
{
	return static_cast<uint64_t>( getpid() );
}

#endif

int64_t DaysFromCivil( int64_t y, unsigned m, unsigned d ) noexcept
{
	y -= ( m <= 2u ) ? 1 : 0;
	const int64_t era = ( y >= 0 ? y : y - 399 ) / 400;
	const unsigned yoe = static_cast<unsigned>( y - era * 400 );
	const unsigned mp  = ( m > 2u ) ? ( m - 3u ) : ( m + 9u );
	const unsigned doy = ( 153u * mp + 2u ) / 5u + d - 1u;
	const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
	return era * 146097 + static_cast<int64_t>( doe ) - 719468;
}

} // namespace

#if defined( _WIN32 )
std::string WideToUtf8( const std::wstring& wide )
{
	if( wide.empty() )
	{
		return std::string();
	}
	const int needed = WideCharToMultiByte( CP_UTF8, 0, wide.data(), static_cast<int>( wide.size() ), nullptr, 0, nullptr, nullptr );
	if( needed <= 0 )
	{
		return std::string();
	}
	std::string out( static_cast<size_t>( needed ), '\0' );
	WideCharToMultiByte( CP_UTF8, 0, wide.data(), static_cast<int>( wide.size() ), &out[0], needed, nullptr, nullptr );
	return out;
}
#endif

/*
===============================================================================
	AlignedBuffer
===============================================================================
*/

AlignedBuffer::~AlignedBuffer()
{
	Reset();
}

AlignedBuffer::AlignedBuffer( AlignedBuffer&& other ) noexcept
	: ptr_( other.ptr_ )
	, size_( other.size_ )
{
	other.ptr_  = nullptr;
	other.size_ = 0;
}

AlignedBuffer& AlignedBuffer::operator=( AlignedBuffer&& other ) noexcept
{
	if( this != &other )
	{
		Reset();
		ptr_        = other.ptr_;
		size_       = other.size_;
		other.ptr_  = nullptr;
		other.size_ = 0;
	}
	return *this;
}

bool AlignedBuffer::Allocate( size_t bytes, size_t alignment )
{
	Reset();
	if( bytes == 0 )
	{
		return true;
	}
	if( alignment < sizeof( void* ) )
	{
		alignment = sizeof( void* );
	}
	void* p = nullptr;
#if defined( _WIN32 )
	p = _aligned_malloc( bytes, alignment );
	if( p == nullptr )
	{
		return false;
	}
#else
	if( posix_memalign( &p, alignment, bytes ) != 0 || p == nullptr )
	{
		return false;
	}
#endif
	ptr_  = static_cast<uint8_t*>( p );
	size_ = bytes;
	return true;
}

void AlignedBuffer::Reset() noexcept
{
	if( ptr_ != nullptr )
	{
#if defined( _WIN32 )
		_aligned_free( ptr_ );
#else
		std::free( ptr_ );
#endif
		ptr_  = nullptr;
		size_ = 0;
	}
}

/*
===============================================================================
	OSFileReader
===============================================================================
*/

OSFileReader::~OSFileReader()
{
	Close();
}

OSFileReader::OSFileReader( OSFileReader&& other ) noexcept
	: path_( std::move( other.path_ ) )
	, length_( other.length_ )
	, mtimeUtc_( other.mtimeUtc_ )
#if defined( _WIN32 )
	, handle_( other.handle_ )
#else
	, fd_( other.fd_ )
#endif
{
	other.length_   = 0;
	other.mtimeUtc_ = 0;
#if defined( _WIN32 )
	other.handle_ = nullptr;
#else
	other.fd_ = -1;
#endif
}

OSFileReader& OSFileReader::operator=( OSFileReader&& other ) noexcept
{
	if( this != &other )
	{
		Close();
		path_           = std::move( other.path_ );
		length_         = other.length_;
		mtimeUtc_       = other.mtimeUtc_;
		other.length_   = 0;
		other.mtimeUtc_ = 0;
#if defined( _WIN32 )
		handle_       = other.handle_;
		other.handle_ = nullptr;
#else
		fd_       = other.fd_;
		other.fd_ = -1;
#endif
	}
	return *this;
}

bool OSFileReader::Open( const std::string& path, std::string& err )
{
	Close();
	path_ = path;

#if defined( _WIN32 )
	const std::wstring wPath = Utf8ToExplicitWidePath( path, err );
	if( wPath.empty() )
	{
		return false;
	}
	HANDLE h = CreateFileW(
		wPath.c_str(),
		GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr,
		OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED,
		nullptr );
	if( h == INVALID_HANDLE_VALUE )
	{
		err = "cannot open '" + path + "': " + WinLastErrorString( GetLastError() );
		return false;
	}
	BY_HANDLE_FILE_INFORMATION info{};
	if( !GetFileInformationByHandle( h, &info ) )
	{
		const DWORD code = GetLastError();
		CloseHandle( h );
		err = "cannot stat '" + path + "': " + WinLastErrorString( code );
		return false;
	}
	if( ( info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) != 0 )
	{
		CloseHandle( h );
		err = "'" + path + "' is a directory";
		return false;
	}
	handle_   = h;
	length_   = ( static_cast<uint64_t>( info.nFileSizeHigh ) << 32 ) | static_cast<uint64_t>( info.nFileSizeLow );
	mtimeUtc_ = FileTimeToUnixUtc( info.ftLastWriteTime );
	return true;
#else
	static_assert( sizeof( off_t ) >= 8, "POSIX off_t must be 64-bit" );
	const int fd = ::open( path.c_str(), O_RDONLY | O_CLOEXEC );
	if( fd < 0 )
	{
		err = "cannot open '" + path + "': " + std::strerror( errno );
		return false;
	}
	struct stat st{};
	if( ::fstat( fd, &st ) != 0 )
	{
		const int e = errno;
		::close( fd );
		err = "cannot stat '" + path + "': " + std::strerror( e );
		return false;
	}
	if( S_ISDIR( st.st_mode ) )
	{
		::close( fd );
		err = "'" + path + "' is a directory";
		return false;
	}
	fd_       = fd;
	length_   = ( st.st_size > 0 ) ? static_cast<uint64_t>( st.st_size ) : 0ULL;
	mtimeUtc_ = ( st.st_mtime > 0 ) ? static_cast<int64_t>( st.st_mtime ) : 0;
	return true;
#endif
}

void OSFileReader::Close() noexcept
{
#if defined( _WIN32 )
	if( handle_ != nullptr )
	{
		CloseHandle( static_cast<HANDLE>( handle_ ) );
		handle_ = nullptr;
	}
#else
	if( fd_ >= 0 )
	{
		::close( fd_ );
		fd_ = -1;
	}
#endif
	length_   = 0;
	mtimeUtc_ = 0;
}

bool OSFileReader::IsOpen() const noexcept
{
#if defined( _WIN32 )
	return handle_ != nullptr;
#else
	return fd_ >= 0;
#endif
}

bool OSFileReader::ReadAt( uint64_t offset, void* dst, size_t len, std::string& err ) const
{
	if( len == 0 )
	{
		return true;
	}
	if( !IsOpen() )
	{
		err = "file not open";
		return false;
	}
	if( offset > length_ || static_cast<uint64_t>( len ) > length_ - offset )
	{
		err = "read past EOF on '" + path_ + "'";
		return false;
	}

	uint8_t* out = static_cast<uint8_t*>( dst );
	size_t remaining = len;
	uint64_t pos = offset;

#if defined( _WIN32 )
	HANDLE ev = GetThreadReadEvent();
	if( ev == nullptr )
	{
		err = "CreateEventW failed: " + WinLastErrorString( GetLastError() );
		return false;
	}
	HANDLE h = static_cast<HANDLE>( handle_ );
	while( remaining > 0 )
	{
		const DWORD chunk = static_cast<DWORD>( std::min<size_t>( remaining, 1u << 28 ) );
		OVERLAPPED ov{};
		ov.Offset     = static_cast<DWORD>( pos & 0xFFFFFFFFULL );
		ov.OffsetHigh = static_cast<DWORD>( pos >> 32 );
		ov.hEvent     = ev;
		ResetEvent( ev );

		DWORD got = 0;
		BOOL ok = ReadFile( h, out, chunk, &got, &ov );
		if( !ok )
		{
			const DWORD code = GetLastError();
			if( code == ERROR_IO_PENDING )
			{
				if( !GetOverlappedResult( h, &ov, &got, TRUE ) )
				{
					const DWORD ovErr = GetLastError();
					CancelIoEx( h, &ov );
					DWORD dummy = 0;
					GetOverlappedResult( h, &ov, &dummy, TRUE );
					err = "ReadFile failed on '" + path_ + "': " + WinLastErrorString( ovErr );
					return false;
				}
			}
			else
			{
				err = "ReadFile failed on '" + path_ + "': " + WinLastErrorString( code );
				return false;
			}
		}
		if( got == 0 )
		{
			err = "unexpected EOF on '" + path_ + "'";
			return false;
		}
		out += got;
		pos += got;
		remaining -= got;
	}
	return true;
#else
	while( remaining > 0 )
	{
		const size_t chunk = std::min<size_t>( remaining, 1u << 28 );
		const ssize_t got = ::pread( fd_, out, chunk, static_cast<off_t>( pos ) );
		if( got < 0 )
		{
			if( errno == EINTR )
			{
				continue;
			}
			err = "pread failed on '" + path_ + "': " + std::strerror( errno );
			return false;
		}
		if( got == 0 )
		{
			err = "unexpected EOF on '" + path_ + "'";
			return false;
		}
		out += static_cast<size_t>( got );
		pos += static_cast<uint64_t>( got );
		remaining -= static_cast<size_t>( got );
	}
	return true;
#endif
}

/*
===============================================================================
	AtomicFileWriter
===============================================================================
*/

AtomicFileWriter::~AtomicFileWriter()
{
	if( !committed_ )
	{
		Abort();
	}
}

bool AtomicFileWriter::Open( const std::string& finalPath, std::string& err )
{
	Abort();
	if( !CreateParentDirs( finalPath, err ) )
	{
		return false;
	}

	const uint64_t seq = gTmpSeq.fetch_add( 1, std::memory_order_relaxed );
	finalPath_ = finalPath;
	tmpPath_   = finalPath + ".tmp." + std::to_string( CurrentPid() ) + "." + std::to_string( seq );
	curPos_    = 0;
	maxPos_    = 0;
	committed_ = false;

#if defined( _WIN32 )
	const std::wstring wTmp = Utf8ToExplicitWidePath( tmpPath_, err );
	if( wTmp.empty() )
	{
		tmpPath_.clear();
		return false;
	}
	FILE* f = _wfopen( wTmp.c_str(), L"wb" );
#else
	FILE* f = std::fopen( tmpPath_.c_str(), "wb" );
#endif
	if( f == nullptr )
	{
		err = "cannot create temporary file '" + tmpPath_ + "': " + std::strerror( errno );
		tmpPath_.clear();
		return false;
	}
	ioBuf_.resize( 256u * 1024u );
	std::setvbuf( f, ioBuf_.data(), _IOFBF, ioBuf_.size() );
	fp_ = f;
	return true;
}

bool AtomicFileWriter::Write( const void* data, size_t len, std::string& err )
{
	if( len == 0 )
	{
		return true;
	}
	FILE* f = static_cast<FILE*>( fp_ );
	if( f == nullptr )
	{
		err = "writer not open";
		return false;
	}
	if( std::fwrite( data, 1, len, f ) != len )
	{
		err = "write failed on '" + tmpPath_ + "': " + std::strerror( errno );
		return false;
	}
	curPos_ += static_cast<uint64_t>( len );
	if( curPos_ > maxPos_ )
	{
		maxPos_ = curPos_;
	}
	return true;
}

bool AtomicFileWriter::WriteZeros( uint64_t count, std::string& err )
{
	static const uint8_t kZeros[65536] = {};
	while( count > 0 )
	{
		const size_t chunk = static_cast<size_t>( std::min<uint64_t>( count, sizeof( kZeros ) ) );
		if( !Write( kZeros, chunk, err ) )
		{
			return false;
		}
		count -= static_cast<uint64_t>( chunk );
	}
	return true;
}

bool AtomicFileWriter::Seek( uint64_t offset, std::string& err )
{
	FILE* f = static_cast<FILE*>( fp_ );
	if( f == nullptr )
	{
		err = "writer not open";
		return false;
	}
#if defined( _WIN32 )
	if( _fseeki64( f, static_cast<int64_t>( offset ), SEEK_SET ) != 0 )
#else
	if( fseeko( f, static_cast<off_t>( offset ), SEEK_SET ) != 0 )
#endif
	{
		err = "seek failed on '" + tmpPath_ + "': " + std::strerror( errno );
		return false;
	}
	curPos_ = offset;
	return true;
}

bool AtomicFileWriter::Commit( std::string& err )
{
	FILE* f = static_cast<FILE*>( fp_ );
	if( f == nullptr )
	{
		err = "writer not open";
		return false;
	}

	if( std::fflush( f ) != 0 )
	{
		err = "fflush failed on '" + tmpPath_ + "': " + std::strerror( errno );
		Abort();
		return false;
	}

#if defined( _WIN32 )
	const int fd = _fileno( f );
	HANDLE h = reinterpret_cast<HANDLE>( _get_osfhandle( fd ) );
	if( h == INVALID_HANDLE_VALUE || !FlushFileBuffers( h ) )
	{
		err = "FlushFileBuffers failed on '" + tmpPath_ + "': " + WinLastErrorString( GetLastError() );
		Abort();
		return false;
	}
#else
	const int fd = fileno( f );
	if( fd < 0 || ::fsync( fd ) != 0 )
	{
		err = "fsync failed on '" + tmpPath_ + "': " + std::strerror( errno );
		Abort();
		return false;
	}
#endif

	if( std::fclose( f ) != 0 )
	{
		fp_ = nullptr;
		err = "fclose failed on '" + tmpPath_ + "': " + std::strerror( errno );
		RemoveFile( tmpPath_ );
		tmpPath_.clear();
		return false;
	}
	fp_ = nullptr;

#if defined( _WIN32 )
	const std::wstring wTmp   = Utf8ToExplicitWidePath( tmpPath_, err );
	const std::wstring wFinal = wTmp.empty() ? std::wstring() : Utf8ToExplicitWidePath( finalPath_, err );
	if( wTmp.empty() || wFinal.empty() )
	{
		RemoveFile( tmpPath_ );
		tmpPath_.clear();
		return false;
	}
	bool moved = false;
	DWORD lastErr = 0;
	for( int attempt = 0; attempt < 4; ++attempt )
	{
		if( MoveFileExW( wTmp.c_str(), wFinal.c_str(), MOVEFILE_REPLACE_EXISTING ) )
		{
			moved = true;
			break;
		}
		lastErr = GetLastError();
		if( lastErr != ERROR_SHARING_VIOLATION && lastErr != ERROR_ACCESS_DENIED )
		{
			break;
		}
		// Windows 10 RS1+ NTFS POSIX-semantics atomic rename: allows replacing a live-mounted
		// .smf pack while open read handles (FILE_SHARE_DELETE) continue reading the old inode.
		if( attempt == 0 )
		{
			HANDLE hTmp = CreateFileW(
				wTmp.c_str(),
				DELETE | SYNCHRONIZE,
				FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
				nullptr,
				OPEN_EXISTING,
				FILE_ATTRIBUTE_NORMAL,
				nullptr );
			if( hTmp != INVALID_HANDLE_VALUE )
			{
				struct SmfFileRenameInfoEx
				{
					DWORD  Flags;
					HANDLE RootDirectory;
					DWORD  FileNameLength;
					WCHAR  FileName[1];
				};
				constexpr DWORD kReplaceIfExists = 0x00000001u;
				constexpr DWORD kPosixSemantics  = 0x00000002u;
				constexpr int   kFileRenameInfoExClass = 22;
				const size_t nameBytes = wFinal.size() * sizeof( WCHAR );
				const size_t bufBytes  = std::max<size_t>(
					sizeof( SmfFileRenameInfoEx ),
					offsetof( SmfFileRenameInfoEx, FileName ) + nameBytes + sizeof( WCHAR ) );
				std::vector<uint8_t> renameBuf( bufBytes, 0u );
				auto* info = reinterpret_cast<SmfFileRenameInfoEx*>( renameBuf.data() );
				info->Flags          = kReplaceIfExists | kPosixSemantics;
				info->RootDirectory  = nullptr;
				info->FileNameLength = static_cast<DWORD>( nameBytes );
				std::memcpy( info->FileName, wFinal.data(), nameBytes );
				const BOOL posixOk = SetFileInformationByHandle(
					hTmp,
					static_cast<FILE_INFO_BY_HANDLE_CLASS>( kFileRenameInfoExClass ),
					info,
					static_cast<DWORD>( bufBytes ) );
				CloseHandle( hTmp );
				if( posixOk )
				{
					moved = true;
					break;
				}
			}
		}
		Sleep( 15 );
	}
	if( !moved )
	{
		err = "MoveFileExW '" + tmpPath_ + "' -> '" + finalPath_ + "' failed: " + WinLastErrorString( lastErr );
		RemoveFile( tmpPath_ );
		tmpPath_.clear();
		return false;
	}
#else
	if( ::rename( tmpPath_.c_str(), finalPath_.c_str() ) != 0 )
	{
		err = "rename '" + tmpPath_ + "' -> '" + finalPath_ + "' failed: " + std::strerror( errno );
		RemoveFile( tmpPath_ );
		tmpPath_.clear();
		return false;
	}
	// Best-effort parent directory fsync for crash-safe rename durability on POSIX
	{
		std::string dir = ParentDir( finalPath_ );
		if( dir.empty() )
		{
			dir = ".";
		}
		const int dfd = ::open( dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC );
		if( dfd >= 0 )
		{
			( void )::fsync( dfd );
			::close( dfd );
		}
	}
#endif

	tmpPath_.clear();
	committed_ = true;
	return true;
}

void AtomicFileWriter::Abort() noexcept
{
	if( fp_ != nullptr )
	{
		std::fclose( static_cast<FILE*>( fp_ ) );
		fp_ = nullptr;
	}
	if( !tmpPath_.empty() )
	{
		RemoveFile( tmpPath_ );
		tmpPath_.clear();
	}
}

/*
===============================================================================
	Path & Filesystem Helpers
===============================================================================
*/

std::string JoinPath( const std::string& a, const std::string& b )
{
	if( a.empty() )
	{
		return b;
	}
	if( b.empty() )
	{
		return a;
	}
	const char last = a.back();
	if( last == '/' || last == '\\' )
	{
		return a + b;
	}
	return a + "/" + b;
}

std::string ParentDir( const std::string& path )
{
	const size_t pos = path.find_last_of( "/\\" );
	if( pos == std::string::npos )
	{
		return std::string();
	}
	if( pos == 0 )
	{
		return "/";
	}
	return path.substr( 0, pos );
}

std::string BaseName( const std::string& path )
{
	size_t end = path.size();
	while( end > 0 && ( path[end - 1] == '/' || path[end - 1] == '\\' ) )
	{
		--end;
	}
	if( end == 0 )
	{
		return std::string();
	}
	const size_t pos = path.find_last_of( "/\\", end - 1 );
	if( pos == std::string::npos )
	{
		return path.substr( 0, end );
	}
	return path.substr( pos + 1, end - ( pos + 1 ) );
}

std::string LowerAscii( const std::string& s )
{
	std::string out = s;
	for( char& c : out )
	{
		if( c >= 'A' && c <= 'Z' )
		{
			c = static_cast<char>( c + ( 'a' - 'A' ) );
		}
	}
	return out;
}

std::string FileExtensionLower( const std::string& path )
{
	const size_t slash = path.find_last_of( "/\\" );
	const size_t dot   = path.find_last_of( '.' );
	if( dot == std::string::npos || ( slash != std::string::npos && dot < slash ) )
	{
		return std::string();
	}
	return LowerAscii( path.substr( dot ) );
}

bool EndsWithCI( const std::string& str, const std::string& suffix )
{
	if( suffix.size() > str.size() )
	{
		return false;
	}
	const size_t off = str.size() - suffix.size();
	for( size_t i = 0; i < suffix.size(); ++i )
	{
		char a = str[off + i];
		char b = suffix[i];
		if( a >= 'A' && a <= 'Z' ) a = static_cast<char>( a + ( 'a' - 'A' ) );
		if( b >= 'A' && b <= 'Z' ) b = static_cast<char>( b + ( 'a' - 'A' ) );
		if( a != b )
		{
			return false;
		}
	}
	return true;
}

bool StartsWithCI( const std::string& str, const std::string& prefix )
{
	if( prefix.size() > str.size() )
	{
		return false;
	}
	for( size_t i = 0; i < prefix.size(); ++i )
	{
		char a = str[i];
		char b = prefix[i];
		if( a >= 'A' && a <= 'Z' ) a = static_cast<char>( a + ( 'a' - 'A' ) );
		if( b >= 'A' && b <= 'Z' ) b = static_cast<char>( b + ( 'a' - 'A' ) );
		if( a != b )
		{
			return false;
		}
	}
	return true;
}

bool StatPath( const std::string& path, FileStat& out )
{
	out = FileStat{};
#if defined( _WIN32 )
	std::string dummyErr;
	const std::wstring wPath = Utf8ToExplicitWidePath( path, dummyErr );
	if( wPath.empty() )
	{
		return false;
	}
	WIN32_FILE_ATTRIBUTE_DATA fad{};
	if( !GetFileAttributesExW( wPath.c_str(), GetFileExInfoStandard, &fad ) )
	{
		return false;
	}
	if( ( fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ) != 0 )
	{
		HANDLE h = CreateFileW(
			wPath.c_str(),
			0,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			nullptr,
			OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS,
			nullptr );
		if( h != INVALID_HANDLE_VALUE )
		{
			BY_HANDLE_FILE_INFORMATION info{};
			const BOOL ok = GetFileInformationByHandle( h, &info );
			CloseHandle( h );
			if( ok )
			{
				out.exists    = true;
				out.isDir     = ( info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) != 0;
				out.isRegular = !out.isDir;
				out.size      = ( static_cast<uint64_t>( info.nFileSizeHigh ) << 32 ) | static_cast<uint64_t>( info.nFileSizeLow );
				out.mtimeUtc  = FileTimeToUnixUtc( info.ftLastWriteTime );
				return true;
			}
		}
	}
	out.exists    = true;
	out.isDir     = ( fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) != 0;
	out.isRegular = !out.isDir;
	out.size      = ( static_cast<uint64_t>( fad.nFileSizeHigh ) << 32 ) | static_cast<uint64_t>( fad.nFileSizeLow );
	out.mtimeUtc  = FileTimeToUnixUtc( fad.ftLastWriteTime );
	return true;
#else
	struct stat st{};
	if( ::stat( path.c_str(), &st ) != 0 )
	{
		return false;
	}
	out.exists    = true;
	out.isDir     = S_ISDIR( st.st_mode );
	out.isRegular = S_ISREG( st.st_mode );
	out.size      = ( st.st_size > 0 ) ? static_cast<uint64_t>( st.st_size ) : 0ULL;
	out.mtimeUtc  = ( st.st_mtime > 0 ) ? static_cast<int64_t>( st.st_mtime ) : 0;
	return true;
#endif
}

bool SetFileMtimeUtc( const std::string& path, int64_t mtimeUtc, std::string& err )
{
	if( mtimeUtc <= 0 )
	{
		return true;
	}
#if defined( _WIN32 )
	const std::wstring wPath = Utf8ToExplicitWidePath( path, err );
	if( wPath.empty() )
	{
		return false;
	}
	HANDLE h = CreateFileW(
		wPath.c_str(),
		FILE_WRITE_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr,
		OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL,
		nullptr );
	if( h == INVALID_HANDLE_VALUE )
	{
		err = "cannot open '" + path + "' to set mtime: " + WinLastErrorString( GetLastError() );
		return false;
	}
	const FILETIME ft = UnixUtcToFileTime( mtimeUtc );
	const BOOL ok = SetFileTime( h, nullptr, &ft, &ft );
	const DWORD code = ok ? 0 : GetLastError();
	CloseHandle( h );
	if( !ok )
	{
		err = "SetFileTime failed on '" + path + "': " + WinLastErrorString( code );
		return false;
	}
	return true;
#else
	struct timespec ts[2];
	ts[0].tv_sec  = static_cast<time_t>( mtimeUtc );
	ts[0].tv_nsec = 0;
	ts[1].tv_sec  = static_cast<time_t>( mtimeUtc );
	ts[1].tv_nsec = 0;
	if( ::utimensat( AT_FDCWD, path.c_str(), ts, 0 ) != 0 )
	{
		err = "utimensat failed on '" + path + "': " + std::strerror( errno );
		return false;
	}
	return true;
#endif
}

bool AreSameDirectory( const std::string& a, const std::string& b )
{
#if defined( _WIN32 )
	std::string e1, e2;
	const std::wstring wa = Utf8ToExplicitWidePath( a, e1 );
	const std::wstring wb = Utf8ToExplicitWidePath( b, e2 );
	if( wa.empty() || wb.empty() )
	{
		return false;
	}
	auto trimSlash = []( std::wstring s )
	{
		while( s.size() > 1 && s.back() == L'\\' ) s.pop_back();
		return s;
	};
	return _wcsicmp( trimSlash( wa ).c_str(), trimSlash( wb ).c_str() ) == 0;
#else
	struct stat sa{}, sb{};
	if( ::stat( a.c_str(), &sa ) == 0 && ::stat( b.c_str(), &sb ) == 0 )
	{
		return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
	}
	return false;
#endif
}

bool CreateDirsRecursive( const std::string& dirPath, std::string& err )
{
	if( dirPath.empty() )
	{
		return true;
	}
	FileStat st{};
	if( StatPath( dirPath, st ) )
	{
		if( st.isDir )
		{
			return true;
		}
		err = "'" + dirPath + "' exists and is not a directory";
		return false;
	}

	const std::string parent = ParentDir( dirPath );
	if( !parent.empty() && parent != dirPath )
	{
#if defined( _WIN32 )
		if( !( parent.size() >= 2 && parent.size() <= 3 && parent[1] == ':' ) )
#endif
		{
			if( !CreateDirsRecursive( parent, err ) )
			{
				return false;
			}
		}
	}

#if defined( _WIN32 )
	const std::wstring wDir = Utf8ToExplicitWidePath( dirPath, err );
	if( wDir.empty() )
	{
		return false;
	}
	if( !CreateDirectoryW( wDir.c_str(), nullptr ) )
	{
		const DWORD code = GetLastError();
		if( code != ERROR_ALREADY_EXISTS )
		{
			err = "CreateDirectoryW failed on '" + dirPath + "': " + WinLastErrorString( code );
			return false;
		}
	}
	return true;
#else
	if( ::mkdir( dirPath.c_str(), 0755 ) != 0 && errno != EEXIST )
	{
		err = "mkdir failed on '" + dirPath + "': " + std::strerror( errno );
		return false;
	}
	return true;
#endif
}

bool CreateParentDirs( const std::string& filePath, std::string& err )
{
	const std::string parent = ParentDir( filePath );
	if( parent.empty() )
	{
		return true;
	}
	return CreateDirsRecursive( parent, err );
}

bool RemoveFile( const std::string& path )
{
#if defined( _WIN32 )
	std::string dummyErr;
	const std::wstring wPath = Utf8ToExplicitWidePath( path, dummyErr );
	return !wPath.empty() && DeleteFileW( wPath.c_str() ) != 0;
#else
	return ::unlink( path.c_str() ) == 0;
#endif
}

bool RemoveDirRecursive( const std::string& dirPath )
{
	FileStat st{};
	if( !StatPath( dirPath, st ) )
	{
		return true;
	}
	if( !st.isDir )
	{
		return RemoveFile( dirPath );
	}
#if defined( _WIN32 )
	std::string dummyErr;
	const std::wstring wDir = Utf8ToExplicitWidePath( dirPath, dummyErr );
	if( wDir.empty() )
	{
		return false;
	}
	const std::wstring pattern = ( wDir.back() == L'\\' ) ? ( wDir + L"*" ) : ( wDir + L"\\*" );
	WIN32_FIND_DATAW fd{};
	HANDLE h = FindFirstFileW( pattern.c_str(), &fd );
	if( h != INVALID_HANDLE_VALUE )
	{
		do
		{
			const std::string name = WideToUtf8( fd.cFileName );
			if( name == "." || name == ".." )
			{
				continue;
			}
			const std::string child = JoinPath( dirPath, name );
			if( ( fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) != 0 )
			{
				RemoveDirRecursive( child );
			}
			else
			{
				RemoveFile( child );
			}
		}
		while( FindNextFileW( h, &fd ) );
		FindClose( h );
	}
	return RemoveDirectoryW( wDir.c_str() ) != 0;
#else
	DIR* d = ::opendir( dirPath.c_str() );
	if( d != nullptr )
	{
		while( struct dirent* ent = ::readdir( d ) )
		{
			if( std::strcmp( ent->d_name, "." ) == 0 || std::strcmp( ent->d_name, ".." ) == 0 )
			{
				continue;
			}
			const std::string child = JoinPath( dirPath, ent->d_name );
			struct stat cst{};
			if( ::lstat( child.c_str(), &cst ) == 0 && S_ISDIR( cst.st_mode ) )
			{
				RemoveDirRecursive( child );
			}
			else
			{
				::unlink( child.c_str() );
			}
		}
		::closedir( d );
	}
	return ::rmdir( dirPath.c_str() ) == 0;
#endif
}

std::string MakeUniqueTempDir( const std::string& prefix, std::string& err )
{
	std::string base;
#if defined( _WIN32 )
	wchar_t buf[MAX_PATH + 1] = {};
	const DWORD n = GetTempPathW( MAX_PATH, buf );
	base = ( n > 0 ) ? WideToUtf8( std::wstring( buf, static_cast<size_t>( n ) ) ) : ".";
#else
	const char* envTmp = std::getenv( "TMPDIR" );
	base = ( envTmp != nullptr && envTmp[0] != '\0' ) ? std::string( envTmp ) : "/tmp";
#endif
	const uint64_t seq = gTmpSeq.fetch_add( 1, std::memory_order_relaxed );
	const std::string dir = JoinPath( base, prefix + "_" + std::to_string( CurrentPid() ) + "_" + std::to_string( seq ) );
	if( !CreateDirsRecursive( dir, err ) )
	{
		return std::string();
	}
	return dir;
}

namespace
{

bool WalkDirRecursive( const std::string& osDir, const std::string& relPrefix, std::vector<DiscoveredFile>& outFiles, std::string& err )
{
	std::vector<std::string> names;
#if defined( _WIN32 )
	const std::wstring wDir = Utf8ToExplicitWidePath( osDir, err );
	if( wDir.empty() )
	{
		return false;
	}
	const std::wstring pattern = ( wDir.back() == L'\\' ) ? ( wDir + L"*" ) : ( wDir + L"\\*" );
	WIN32_FIND_DATAW fd{};
	HANDLE h = FindFirstFileW( pattern.c_str(), &fd );
	if( h == INVALID_HANDLE_VALUE )
	{
		const DWORD code = GetLastError();
		if( code == ERROR_FILE_NOT_FOUND )
		{
			return true;
		}
		err = "cannot list directory '" + osDir + "': " + WinLastErrorString( code );
		return false;
	}
	do
	{
		const std::string name = WideToUtf8( fd.cFileName );
		if( name != "." && name != ".." )
		{
			names.push_back( name );
		}
	}
	while( FindNextFileW( h, &fd ) );
	FindClose( h );
#else
	DIR* d = ::opendir( osDir.c_str() );
	if( d == nullptr )
	{
		err = "cannot open directory '" + osDir + "': " + std::strerror( errno );
		return false;
	}
	while( struct dirent* ent = ::readdir( d ) )
	{
		if( std::strcmp( ent->d_name, "." ) != 0 && std::strcmp( ent->d_name, ".." ) != 0 )
		{
			names.emplace_back( ent->d_name );
		}
	}
	::closedir( d );
#endif

	std::sort( names.begin(), names.end() );

	for( const std::string& name : names )
	{
		const std::string childOS  = JoinPath( osDir, name );
		const std::string childRel = relPrefix.empty() ? name : ( relPrefix + "/" + name );
		FileStat st{};
		if( !StatPath( childOS, st ) )
		{
			continue;
		}
		if( st.isDir )
		{
			if( !WalkDirRecursive( childOS, childRel, outFiles, err ) )
			{
				return false;
			}
		}
		else if( st.isRegular )
		{
			DiscoveredFile df;
			df.relPath  = childRel;
			df.osPath   = childOS;
			df.size     = st.size;
			df.mtimeUtc = st.mtimeUtc;
			outFiles.push_back( std::move( df ) );
		}
	}

	return true;
}

} // namespace

bool ListDirRecursive( const std::string& rootDir, std::vector<DiscoveredFile>& outFiles, std::string& err )
{
	return WalkDirRecursive( rootDir, std::string(), outFiles, err );
}

bool ListDirShallowBySuffix( const std::string& dirPath, const std::string& suffixCI, std::vector<std::string>& outNames )
{
	outNames.clear();
#if defined( _WIN32 )
	std::string dummyErr;
	const std::wstring wDir = Utf8ToExplicitWidePath( dirPath, dummyErr );
	if( wDir.empty() )
	{
		return false;
	}
	const std::wstring pattern = ( wDir.back() == L'\\' ) ? ( wDir + L"*" ) : ( wDir + L"\\*" );
	WIN32_FIND_DATAW fd{};
	HANDLE h = FindFirstFileW( pattern.c_str(), &fd );
	if( h == INVALID_HANDLE_VALUE )
	{
		return false;
	}
	do
	{
		if( ( fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) != 0 )
		{
			continue;
		}
		const std::string name = WideToUtf8( fd.cFileName );
		if( EndsWithCI( name, suffixCI ) )
		{
			outNames.push_back( name );
		}
	}
	while( FindNextFileW( h, &fd ) );
	FindClose( h );
#else
	DIR* d = ::opendir( dirPath.c_str() );
	if( d == nullptr )
	{
		return false;
	}
	while( struct dirent* ent = ::readdir( d ) )
	{
		const std::string name( ent->d_name );
		if( name == "." || name == ".." || !EndsWithCI( name, suffixCI ) )
		{
			continue;
		}
		FileStat st{};
		if( StatPath( JoinPath( dirPath, name ), st ) && st.isRegular )
		{
			outNames.push_back( name );
		}
	}
	::closedir( d );
#endif

	std::sort( outNames.begin(), outNames.end(), []( const std::string& a, const std::string& b )
	{
		return LowerAscii( a ) < LowerAscii( b );
	} );
	return true;
}

bool ReadWholeFile( const std::string& osPath, std::vector<uint8_t>& out, std::string& err )
{
	OSFileReader reader;
	if( !reader.Open( osPath, err ) )
	{
		return false;
	}
	const uint64_t len = reader.Length();
	if( len > static_cast<uint64_t>( SIZE_MAX ) )
	{
		err = "file too large to load into memory: " + osPath;
		return false;
	}
	out.resize( static_cast<size_t>( len ) );
	if( len > 0 && !reader.ReadAt( 0, out.data(), static_cast<size_t>( len ), err ) )
	{
		return false;
	}
	return true;
}

bool WriteWholeFileAtomic( const std::string& osPath, const void* data, size_t len, std::string& err )
{
	AtomicFileWriter writer;
	if( !writer.Open( osPath, err ) )
	{
		return false;
	}
	if( len > 0 && !writer.Write( data, len, err ) )
	{
		return false;
	}
	return writer.Commit( err );
}

/*
===============================================================================
	Deterministic UTC Arithmetic DOS Date/Time (NEVER mktime!)
===============================================================================
*/

int64_t DosDateTimeToUtc( uint16_t dosDate, uint16_t dosTime ) noexcept
{
	if( dosDate == 0u && dosTime == 0u )
	{
		return 0;
	}
	const unsigned day   = static_cast<unsigned>( dosDate & 0x1Fu );
	const unsigned month = static_cast<unsigned>( ( dosDate >> 5 ) & 0x0Fu );
	const int64_t  year  = 1980 + static_cast<int64_t>( ( dosDate >> 9 ) & 0x7Fu );
	const unsigned sec   = static_cast<unsigned>( ( dosTime & 0x1Fu ) * 2u );
	const unsigned min   = static_cast<unsigned>( ( dosTime >> 5 ) & 0x3Fu );
	const unsigned hour  = static_cast<unsigned>( ( dosTime >> 11 ) & 0x1Fu );

	if( month < 1u || month > 12u || day < 1u || day > 31u || hour > 23u || min > 59u || sec > 59u )
	{
		return 0;
	}
	const int64_t days = DaysFromCivil( year, month, day );
	const int64_t secs = days * 86400 + static_cast<int64_t>( hour ) * 3600 + static_cast<int64_t>( min ) * 60 + static_cast<int64_t>( sec );
	return ( secs > 0 ) ? secs : 0;
}

/*
===============================================================================
	Pure C++17 MD4 Block Checksum (Exact Parity With neo/idlib/hashing/MD4.cpp)
===============================================================================
*/

namespace
{

inline uint32_t Md4RotL( uint32_t x, unsigned n ) noexcept
{
	return ( x << n ) | ( x >> ( 32u - n ) );
}

inline uint32_t Md4F( uint32_t x, uint32_t y, uint32_t z ) noexcept { return ( x & y ) | ( ~x & z ); }
inline uint32_t Md4G( uint32_t x, uint32_t y, uint32_t z ) noexcept { return ( x & y ) | ( x & z ) | ( y & z ); }
inline uint32_t Md4H( uint32_t x, uint32_t y, uint32_t z ) noexcept { return x ^ y ^ z; }

void Md4Transform( uint32_t state[4], const uint8_t block[64] ) noexcept
{
	uint32_t x[16];
	for( int i = 0; i < 16; ++i )
	{
		x[i] = ReadLE32( block + i * 4 );
	}
	uint32_t a = state[0], b = state[1], c = state[2], d = state[3];

	auto FF = []( uint32_t& aa, uint32_t bb, uint32_t cc, uint32_t dd, uint32_t xx, unsigned s ) noexcept
	{
		aa = Md4RotL( aa + Md4F( bb, cc, dd ) + xx, s );
	};
	auto GG = []( uint32_t& aa, uint32_t bb, uint32_t cc, uint32_t dd, uint32_t xx, unsigned s ) noexcept
	{
		aa = Md4RotL( aa + Md4G( bb, cc, dd ) + xx + 0x5A827999u, s );
	};
	auto HH = []( uint32_t& aa, uint32_t bb, uint32_t cc, uint32_t dd, uint32_t xx, unsigned s ) noexcept
	{
		aa = Md4RotL( aa + Md4H( bb, cc, dd ) + xx + 0x6ED9EBA1u, s );
	};

	FF( a, b, c, d, x[ 0],  3 ); FF( d, a, b, c, x[ 1],  7 ); FF( c, d, a, b, x[ 2], 11 ); FF( b, c, d, a, x[ 3], 19 );
	FF( a, b, c, d, x[ 4],  3 ); FF( d, a, b, c, x[ 5],  7 ); FF( c, d, a, b, x[ 6], 11 ); FF( b, c, d, a, x[ 7], 19 );
	FF( a, b, c, d, x[ 8],  3 ); FF( d, a, b, c, x[ 9],  7 ); FF( c, d, a, b, x[10], 11 ); FF( b, c, d, a, x[11], 19 );
	FF( a, b, c, d, x[12],  3 ); FF( d, a, b, c, x[13],  7 ); FF( c, d, a, b, x[14], 11 ); FF( b, c, d, a, x[15], 19 );

	GG( a, b, c, d, x[ 0],  3 ); GG( d, a, b, c, x[ 4],  5 ); GG( c, d, a, b, x[ 8],  9 ); GG( b, c, d, a, x[12], 13 );
	GG( a, b, c, d, x[ 1],  3 ); GG( d, a, b, c, x[ 5],  5 ); GG( c, d, a, b, x[ 9],  9 ); GG( b, c, d, a, x[13], 13 );
	GG( a, b, c, d, x[ 2],  3 ); GG( d, a, b, c, x[ 6],  5 ); GG( c, d, a, b, x[10],  9 ); GG( b, c, d, a, x[14], 13 );
	GG( a, b, c, d, x[ 3],  3 ); GG( d, a, b, c, x[ 7],  5 ); GG( c, d, a, b, x[11],  9 ); GG( b, c, d, a, x[15], 13 );

	HH( a, b, c, d, x[ 0],  3 ); HH( d, a, b, c, x[ 8],  9 ); HH( c, d, a, b, x[ 4], 11 ); HH( b, c, d, a, x[12], 15 );
	HH( a, b, c, d, x[ 2],  3 ); HH( d, a, b, c, x[10],  9 ); HH( c, d, a, b, x[ 6], 11 ); HH( b, c, d, a, x[14], 15 );
	HH( a, b, c, d, x[ 1],  3 ); HH( d, a, b, c, x[ 9],  9 ); HH( c, d, a, b, x[ 5], 11 ); HH( b, c, d, a, x[13], 15 );
	HH( a, b, c, d, x[ 3],  3 ); HH( d, a, b, c, x[11],  9 ); HH( c, d, a, b, x[ 7], 11 ); HH( b, c, d, a, x[15], 15 );

	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
}

} // namespace

uint32_t Md4BlockChecksum( const void* data, size_t length ) noexcept
{
	uint32_t state[4] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u };
	const uint8_t* p  = static_cast<const uint8_t*>( data );
	const uint64_t totalBits = static_cast<uint64_t>( length ) << 3;

	uint8_t buf[64] = {};
	size_t  idx     = 0;

	if( p != nullptr && length > 0 )
	{
		size_t pos = 0;
		while( pos + 64 <= length )
		{
			Md4Transform( state, p + pos );
			pos += 64;
		}
		idx = length - pos;
		if( idx > 0 )
		{
			std::memcpy( buf, p + pos, idx );
		}
	}

	buf[idx++] = 0x80u;
	if( idx > 56 )
	{
		std::memset( buf + idx, 0, 64 - idx );
		Md4Transform( state, buf );
		idx = 0;
	}
	std::memset( buf + idx, 0, 56 - idx );
	WriteLE64( buf + 56, totalBits );
	Md4Transform( state, buf );

	return state[0] ^ state[1] ^ state[2] ^ state[3];
}

/*
===============================================================================
	Pure C++17 SHA-256
===============================================================================
*/

namespace
{

constexpr uint32_t kSha256K[64] = {
	0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
	0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
	0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
	0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
	0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
	0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
	0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
	0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

inline uint32_t RotR( uint32_t x, unsigned n ) noexcept
{
	return ( x >> n ) | ( x << ( 32u - n ) );
}

} // namespace

Sha256::Sha256() noexcept
	: state_{
		0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
		0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u }
	, bitCount_( 0 )
	, buf_{}
	, bufLen_( 0 )
{
}

void Sha256::Transform( const uint8_t block[64] ) noexcept
{
	uint32_t w[64];
	for( int i = 0; i < 16; ++i )
	{
		w[i] = ReadBE32( block + i * 4 );
	}
	for( int i = 16; i < 64; ++i )
	{
		const uint32_t s0 = RotR( w[i - 15], 7 ) ^ RotR( w[i - 15], 18 ) ^ ( w[i - 15] >> 3 );
		const uint32_t s1 = RotR( w[i - 2], 17 ) ^ RotR( w[i - 2], 19 ) ^ ( w[i - 2] >> 10 );
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}

	uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
	uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];

	for( int i = 0; i < 64; ++i )
	{
		const uint32_t S1    = RotR( e, 6 ) ^ RotR( e, 11 ) ^ RotR( e, 25 );
		const uint32_t ch    = ( e & f ) ^ ( ( ~e ) & g );
		const uint32_t temp1 = h + S1 + ch + kSha256K[i] + w[i];
		const uint32_t S0    = RotR( a, 2 ) ^ RotR( a, 13 ) ^ RotR( a, 22 );
		const uint32_t maj   = ( a & b ) ^ ( a & c ) ^ ( b & c );
		const uint32_t temp2 = S0 + maj;

		h = g;
		g = f;
		f = e;
		e = d + temp1;
		d = c;
		c = b;
		b = a;
		a = temp1 + temp2;
	}

	state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
	state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
}

void Sha256::Update( const void* data, size_t len ) noexcept
{
	if( data == nullptr || len == 0 )
	{
		return;
	}
	const uint8_t* p = static_cast<const uint8_t*>( data );
	bitCount_ += static_cast<uint64_t>( len ) * 8ULL;

	if( bufLen_ > 0 )
	{
		const size_t take = std::min<size_t>( 64 - bufLen_, len );
		std::memcpy( buf_ + bufLen_, p, take );
		bufLen_ += take;
		p += take;
		len -= take;
		if( bufLen_ == 64 )
		{
			Transform( buf_ );
			bufLen_ = 0;
		}
	}
	while( len >= 64 )
	{
		Transform( p );
		p += 64;
		len -= 64;
	}
	if( len > 0 )
	{
		std::memcpy( buf_, p, len );
		bufLen_ = len;
	}
}

Sha256Digest Sha256::Finish() noexcept
{
	buf_[bufLen_++] = 0x80u;
	if( bufLen_ > 56 )
	{
		std::memset( buf_ + bufLen_, 0, 64 - bufLen_ );
		Transform( buf_ );
		bufLen_ = 0;
	}
	std::memset( buf_ + bufLen_, 0, 56 - bufLen_ );
	WriteBE64( buf_ + 56, bitCount_ );
	Transform( buf_ );
	bufLen_ = 0;

	Sha256Digest out{};
	for( int i = 0; i < 8; ++i )
	{
		WriteBE32( out.bytes + i * 4, state_[i] );
	}
	return out;
}

Sha256Digest Sha256Bytes( const void* data, size_t len ) noexcept
{
	Sha256 ctx;
	ctx.Update( data, len );
	return ctx.Finish();
}

bool Sha256File( const std::string& osPath, Sha256Digest& out, std::string& err )
{
	OSFileReader reader;
	if( !reader.Open( osPath, err ) )
	{
		return false;
	}
	Sha256 ctx;
	std::vector<uint8_t> buf( 65536 );
	uint64_t pos = 0;
	const uint64_t len = reader.Length();
	while( pos < len )
	{
		const size_t chunk = static_cast<size_t>( std::min<uint64_t>( len - pos, buf.size() ) );
		if( !reader.ReadAt( pos, buf.data(), chunk, err ) )
		{
			return false;
		}
		ctx.Update( buf.data(), chunk );
		pos += chunk;
	}
	out = ctx.Finish();
	return true;
}

std::string Sha256ToHex( const Sha256Digest& d )
{
	static constexpr char kHex[] = "0123456789abcdef";
	std::string out( 64, '0' );
	for( int i = 0; i < 32; ++i )
	{
		out[static_cast<size_t>( i * 2 )]     = kHex[( d.bytes[i] >> 4 ) & 0x0Fu];
		out[static_cast<size_t>( i * 2 + 1 )] = kHex[d.bytes[i] & 0x0Fu];
	}
	return out;
}

} // namespace smfpack
