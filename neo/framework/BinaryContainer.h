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

#ifndef __BINARY_CONTAINER_H__
#define __BINARY_CONTAINER_H__

#include "../idlib/containers/BinaryContainerFormat.h"
#include "AtomicFileStage.h"
#include "PositionedIO.h"

extern idCVar bc_verifyCRC;
extern idCVar bc_atomicSync;
extern idCVar bc_upgradeCaches;

/*
===============================================================================

	idBinSpanReader
	Bounds-checked little-endian span reader wrapping ubcSpanReader_t with
	sticky error tracking and idlib typed helpers.

===============================================================================
*/
class idBinSpanReader
{
public:
	idBinSpanReader() noexcept : reader() {}

	idBinSpanReader( const void* ptr, size_t len ) noexcept
		: reader( ptr, len )
	{
	}

	explicit idBinSpanReader( const ubcSpanReader_t& inReader ) noexcept
		: reader( inReader )
	{
	}

	bool				Ok() const noexcept { return reader.Ok(); }
	size_t				Pos() const noexcept { return reader.Pos(); }
	size_t				Size() const noexcept { return reader.Size(); }
	size_t				Remaining() const noexcept { return reader.Remaining(); }

	bool				Seek( size_t offset ) noexcept { return reader.Seek( offset ); }
	bool				Skip( size_t count ) noexcept { return reader.Skip( count ); }
	bool				Bytes( void* dst, size_t count ) noexcept { return reader.Bytes( dst, count ); }
	const byte*			View( size_t count ) noexcept { return ( const byte* )reader.View( count ); }

	template< typename T >
	bool				ReadPOD( T& out ) noexcept { return reader.ReadPOD( out ); }

	bool				ReadU8( uint8_t& out ) noexcept { return reader.ReadU8( out ); }
	bool				ReadU16( uint16_t& out ) noexcept { return reader.ReadU16( out ); }
	bool				ReadU32( uint32_t& out ) noexcept { return reader.ReadU32( out ); }
	bool				ReadU64( uint64_t& out ) noexcept { return reader.ReadU64( out ); }
	bool				ReadI32( int32_t& out ) noexcept { return reader.ReadI32( out ); }
	bool				ReadI64( int64_t& out ) noexcept { return reader.ReadI64( out ); }
	bool				ReadF32( float& out ) noexcept { return reader.ReadF32( out ); }

	uint8_t				ReadU8() noexcept { return reader.ReadU8(); }
	uint16_t			ReadU16() noexcept { return reader.ReadU16(); }
	uint32_t			ReadU32() noexcept { return reader.ReadU32(); }
	uint64_t			ReadU64() noexcept { return reader.ReadU64(); }
	int32_t				ReadI32() noexcept { return reader.ReadI32(); }
	int64_t				ReadI64() noexcept { return reader.ReadI64(); }
	float				ReadF32() noexcept { return reader.ReadF32(); }

	bool				ReadIdStr( idStr& out, uint32_t maxLen = 65536u );
	bool				ReadVec2( idVec2& out ) noexcept;
	bool				ReadVec3( idVec3& out ) noexcept;
	bool				ReadVec4( idVec4& out ) noexcept;
	bool				ReadBounds( idBounds& out ) noexcept;
	bool				ReadMat3( idMat3& out ) noexcept;

	template< typename T >
	const T*			ReadArrayView( uint32_t count, size_t requiredAlign = alignof( T ) ) noexcept
	{
		static_assert( sizeof( T ) > 0, "Element type must be complete" );
		if( !reader.ok )
		{
			return nullptr;
		}
		const size_t effAlign = ( requiredAlign == 0 ) ? 1 : requiredAlign;
		if( count == 0 )
		{
			static constexpr size_t kSentinelAlign = ( alignof( T ) > 64 ) ? alignof( T ) : 64;
			alignas( kSentinelAlign ) static const unsigned char kEmptySentinel[ kSentinelAlign ] = {};
			if( ( reinterpret_cast<uintptr_t>( kEmptySentinel ) % effAlign ) != 0 )
			{
				reader.ok = false;
				return nullptr;
			}
			return reinterpret_cast<const T*>( kEmptySentinel );
		}
		if( ( size_t )count > reader.Remaining() / sizeof( T ) )
		{
			reader.ok = false;
			return nullptr;
		}
		const uint8_t* ptr = reader.data + reader.pos;
		if( ptr == nullptr || ( reinterpret_cast<uintptr_t>( ptr ) % effAlign ) != 0 )
		{
			reader.ok = false;
			return nullptr;
		}
		reader.pos += ( size_t )count * sizeof( T );
		return reinterpret_cast<const T*>( ptr );
	}

private:
	ubcSpanReader_t		reader;
};

/*
===============================================================================

	idBinOwnedSlab
	Owns a single 64-byte-aligned contiguous memory slab (adopted zero-copy
	from idFile::DetachBuffer or read in one sequential pass).

===============================================================================
*/
class idBinOwnedSlab
{
public:
	idBinOwnedSlab() noexcept;
	~idBinOwnedSlab();

	idBinOwnedSlab( const idBinOwnedSlab& ) = delete;
	idBinOwnedSlab& operator=( const idBinOwnedSlab& ) = delete;

	idBinOwnedSlab( idBinOwnedSlab&& other ) noexcept;
	idBinOwnedSlab& operator=( idBinOwnedSlab&& other ) noexcept;

	void			Reset() noexcept;
	bool			Allocate( size_t bytes, memTag_t tag = TAG_IDFILE );
	bool			AdoptRaw( byte* alignedPtr, size_t bytes, bool wasZeroCopy = true );
	bool			AdoptOrRead( idFile* file, size_t maxBytes = 0x7FFFFFFFu );

	const byte*		Data() const noexcept { return data; }
	byte*			MutableData() noexcept { return data; }
	size_t			Size() const noexcept { return size; }
	bool			WasAdoptedZeroCopy() const noexcept { return adoptedZeroCopy; }

private:
	byte*			data;
	size_t			size;
	bool			adoptedZeroCopy;
};

/*
===============================================================================

	idBinContainerReader
	Single-pass front-directory UBC1 container reader and validator.

===============================================================================
*/
class idBinContainerReader
{
public:
	idBinContainerReader();
	~idBinContainerReader() = default;

	idBinContainerReader( const idBinContainerReader& ) = delete;
	idBinContainerReader& operator=( const idBinContainerReader& ) = delete;

	void						Reset();

	bool						OpenFromSlab( idBinOwnedSlab&& inSlab,
											  const char* expectedAssetType = NULL,
											  uint16_t minVer = 1,
											  uint16_t maxVer = 0xFFFFu,
											  int verifyMode = -1 );

	bool						OpenFromFile( idFile* file,
											  const char* expectedAssetType = NULL,
											  uint16_t minVer = 1,
											  uint16_t maxVer = 0xFFFFu,
											  int verifyMode = -1 );

	static bool					ValidateHeaderAndDirectory( const ubcHeader_t& hdr,
															const ubcSectionEntry_t* dir,
															uint64_t actualFileBytes,
															const char* expectedAssetType,
															uint16_t minVer,
															uint16_t maxVer,
															idStr* outError = NULL );

	bool						ValidateRequiredSections( const char* const* knownFourCCs, int numKnown ) const;

	bool						IsValid() const { return valid; }
	const ubcHeader_t&			GetHeader() const { return header; }
	int							NumSections() const { return valid ? ( int )header.numSections : 0; }
	const ubcSectionEntry_t&	GetSection( int i ) const { return sections[ i ]; }
	int							FindSection( const char fourCC[ 4 ] ) const;
	bool						GetSectionSpan( const char fourCC[ 4 ], idBinSpanReader& out ) const;
	bool						GetSectionSpanByIndex( int idx, idBinSpanReader& out ) const;
	const byte*					GetSectionPtr( int idx, uint64_t* outSize = NULL ) const;
	const idBinOwnedSlab&		GetSlab() const { return slab; }
	bool						DetachSlab( idBinOwnedSlab& out );
	const char*					GetLastError() const { return lastError.c_str(); }

	// O(64 KiB) streaming validator directly over a positioned OS handle (never loads full file into RAM).
	static bool					VerifyPositionedFile( const idPositionedFile& pf,
													  bool strictZeroPad,
													  ubcHeader_t* outHdr = NULL,
													  idList<ubcSectionEntry_t>* outSections = NULL,
													  idStr* outError = NULL );

private:
	idBinOwnedSlab				slab;
	ubcHeader_t					header;
	ubcSectionEntry_t			sections[ UBC_MAX_SECTIONS ];
	bool						valid;
	mutable idStr				lastError;
};

/*
===============================================================================

	idBinContainerWriter
	1-pass streaming UBC1 writer with atomic staging and front-dir patch.

===============================================================================
*/
class idBinContainerWriter
{
public:
	idBinContainerWriter();
	~idBinContainerWriter();

	idBinContainerWriter( const idBinContainerWriter& ) = delete;
	idBinContainerWriter& operator=( const idBinContainerWriter& ) = delete;

	bool		BeginRelative( const char* relPath,
							   const char* basePath,
							   const char assetType[ 4 ],
							   uint16_t formatVersion,
							   uint16_t maxSections,
							   uint16_t containerFlags,
							   bool durableSync = false );

	bool		BeginExplicitOS( const char* finalOSPath,
								 const char* optionalRelPath,
								 const char assetType[ 4 ],
								 uint16_t formatVersion,
								 uint16_t maxSections,
								 uint16_t containerFlags,
								 bool durableSync = false );

	bool		BeginMemory( idFile_Memory* targetMemFile,
							 const char assetType[ 4 ],
							 uint16_t formatVersion,
							 uint16_t maxSections,
							 uint16_t containerFlags,
							 size_t reserveBytes = 0 );

	void		SetMetadata( uint32_t sourceCRC,
							 uint64_t contentHash64,
							 int64_t sourceTimestamp,
							 uint64_t sourceLength,
							 uint32_t assetFlags = 0 );

	bool		WriteSection( const char fourCC[ 4 ],
							  const void* data,
							  uint64_t size,
							  uint16_t sectionVersion = 1,
							  uint16_t flags = UBC_SEC_FLAG_HAS_CRC32,
							  uint32_t elemCount = 0 );

	bool		BeginSection( const char fourCC[ 4 ],
							  uint16_t sectionVersion = 1,
							  uint16_t flags = UBC_SEC_FLAG_HAS_CRC32,
							  uint32_t elemCount = 0 );

	bool		WriteSectionBytes( const void* data, uint64_t len );
	void		SetCurrentSectionElemCount( uint32_t elemCount );
	bool		EndSection();

	bool		Commit();
	void		Abort();

	bool		IsOpen() const { return active; }
	const char*	GetLastError() const { return lastError.c_str(); }

private:
	bool		InitHeaderAndReserve( const char assetType[ 4 ],
									  uint16_t formatVersion,
									  uint16_t maxSections,
									  uint16_t containerFlags );
	bool		WriteAll( const void* data, uint64_t len );
	bool		WriteZeroPad( uint64_t count );

	idAtomicFileStage	stage;
	idFile_WriteBuffer	writeBuffer;
	idFile*				activeFile;
	bool				isMemoryTarget;
	bool				writeBufferActive;
	bool				active;
	bool				failed;
	bool				inSection;

	ubcHeader_t			header;
	ubcSectionEntry_t	sections[ UBC_MAX_SECTIONS ];
	uint16_t			maxSections;
	uint16_t			numSections;
	uint64_t			currentPos;

	ubcSectionEntry_t	curSection;
	uint32_t			curSectionCRC;
	idStr				lastError;
};

/*
===============================================================================

	Unified Cross-Layer Cache Freshness Evaluation (WP-BC §0.4 & §3)

===============================================================================
*/
struct bcCacheFreshness_t
{
	bool		hasSource = false;
	bool		useCached = false;
	bool		useLegacyOrPackedFallback = false;
	bool		suppressLooseWrite = false;
	bool		deletedStaleLoose = false;
	int			sourceLayer = -1;
	ID_TIME_T	sourceTimestamp = 0;
	uint64_t	sourceLength = 0;
};

bool BC_EvaluateCacheFreshness( const char* generatedRelPath,
								const char* sourceRelPath,
								const ubcHeader_t* cachedHdr,
								bool cachedFromPack,
								int cacheLayer,
								const char* cachedLooseOSPath,
								bcCacheFreshness_t& out );

#endif /* !__BINARY_CONTAINER_H__ */
