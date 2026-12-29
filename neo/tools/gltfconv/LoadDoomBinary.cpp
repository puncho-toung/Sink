#include "LoadDoomBinary.h"

#include "idlib/containers/BinaryContainerFormat.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace gltfconv
{

namespace
{

class BinReader
{
public:
	BinReader( const uint8_t* data, size_t size ) : m_data( data ), m_size( size ), m_pos( 0 ), m_ok( true ) {}

	bool Ok() const { return m_ok; }
	size_t Remaining() const { return ( m_pos <= m_size ) ? ( m_size - m_pos ) : 0; }

	bool Skip( size_t n )
	{
		if( n > Remaining() )
		{
			m_ok = false;
			return false;
		}
		m_pos += n;
		return true;
	}

	uint8_t ReadU8()
	{
		if( Remaining() < 1 )
		{
			m_ok = false;
			return 0;
		}
		return m_data[m_pos++];
	}

	bool ReadBool()
	{
		return ReadU8() != 0;
	}

	bool ReadBytes( void* dst, size_t n )
	{
		if( n > Remaining() )
		{
			m_ok = false;
			return false;
		}
		if( n > 0 )
		{
			std::memcpy( dst, m_data + m_pos, n );
			m_pos += n;
		}
		return true;
	}

	uint16_t ReadBEU16()
	{
		uint8_t b[2] = {};
		if( !ReadBytes( b, 2 ) ) return 0;
		return ( static_cast<uint16_t>( b[0] ) << 8 ) | static_cast<uint16_t>( b[1] );
	}

	uint32_t ReadBEU32()
	{
		uint8_t b[4] = {};
		if( !ReadBytes( b, 4 ) ) return 0;
		return ( static_cast<uint32_t>( b[0] ) << 24 ) |
			( static_cast<uint32_t>( b[1] ) << 16 ) |
			( static_cast<uint32_t>( b[2] ) << 8 ) |
			static_cast<uint32_t>( b[3] );
	}

	int32_t ReadBEI32()
	{
		uint32_t u = ReadBEU32();
		int32_t s = 0;
		std::memcpy( &s, &u, sizeof( s ) );
		return s;
	}

	int64_t ReadBEI64()
	{
		uint8_t b[8] = {};
		if( !ReadBytes( b, 8 ) ) return 0;
		uint64_t u = 0;
		for( int i = 0; i < 8; ++i )
		{
			u = ( u << 8 ) | b[i];
		}
		int64_t s = 0;
		std::memcpy( &s, &u, sizeof( s ) );
		return s;
	}

	uint32_t ReadLEU32()
	{
		uint8_t b[4] = {};
		if( !ReadBytes( b, 4 ) ) return 0;
		return static_cast<uint32_t>( b[0] ) |
			( static_cast<uint32_t>( b[1] ) << 8 ) |
			( static_cast<uint32_t>( b[2] ) << 16 ) |
			( static_cast<uint32_t>( b[3] ) << 24 );
	}

	int32_t ReadLEI32()
	{
		uint32_t u = ReadLEU32();
		int32_t s = 0;
		std::memcpy( &s, &u, sizeof( s ) );
		return s;
	}

	float ReadF32BE()
	{
		uint32_t u = ReadBEU32();
		float f = 0.0f;
		std::memcpy( &f, &u, sizeof( f ) );
		return f;
	}

	float ReadF32LE()
	{
		uint32_t u = ReadLEU32();
		float f = 0.0f;
		std::memcpy( &f, &u, sizeof( f ) );
		return f;
	}

	Vec3 ReadVec3LE()
	{
		float x = ReadF32LE();
		float y = ReadF32LE();
		float z = ReadF32LE();
		return { x, y, z };
	}

	Vec3 ReadVec3BE()
	{
		float x = ReadF32BE();
		float y = ReadF32BE();
		float z = ReadF32BE();
		return { x, y, z };
	}

	std::string ReadDoomString()
	{
		int32_t len = ReadLEI32();
		if( len < 0 || static_cast<size_t>( len ) > Remaining() )
		{
			m_ok = false;
			return "";
		}
		std::string s( static_cast<size_t>( len ), '\0' );
		if( len > 0 )
		{
			ReadBytes( &s[0], static_cast<size_t>( len ) );
		}
		return s;
	}

private:
	const uint8_t* m_data;
	size_t m_size;
	size_t m_pos;
	bool m_ok;
};

constexpr uint32_t MakeMagic( char a, char b, char c, uint8_t ver )
{
	return ( static_cast<uint32_t>( static_cast<uint8_t>( a ) ) << 24 ) |
		( static_cast<uint32_t>( static_cast<uint8_t>( b ) ) << 16 ) |
		( static_cast<uint32_t>( static_cast<uint8_t>( c ) ) << 8 ) |
		static_cast<uint32_t>( ver );
}

bool ParseBrmPrefix( BinReader& r, bool keepSurfaces, ModelData* outModel, std::string& outErr )
{
	const uint32_t magic = r.ReadBEU32();
	if( !r.Ok() )
	{
		outErr = "Truncated BRM header";
		return false;
	}
	const uint32_t prefix = magic & 0xFFFFFF00u;
	const uint8_t ver = static_cast<uint8_t>( magic & 0xFFu );
	if( prefix != ( MakeMagic( 'B', 'R', 'M', 0 ) & 0xFFFFFF00u ) ||
		( ver != 108 && ver != 110 && ver != 111 && ver != 112 ) )
	{
		outErr = "Unexpected BRM magic version";
		return false;
	}
	const bool isBfg108 = ( ver == 108 );

	( void )r.ReadBEI64(); // timeStamp (ID_TIME_T)
	const int32_t numSurfaces = r.ReadBEI32();
	if( !r.Ok() || numSurfaces < 0 || numSurfaces > 65535 )
	{
		outErr = "Invalid BRM numSurfaces";
		return false;
	}

	for( int32_t i = 0; i < numSurfaces && r.Ok(); ++i )
	{
		( void )r.ReadBEI32(); // surface.id
		std::string matName = r.ReadDoomString();
		const bool isGeometry = r.ReadBool();
		if( !isGeometry )
		{
			continue;
		}

		( void )r.ReadVec3LE(); // tri.bounds[0]
		( void )r.ReadVec3LE(); // tri.bounds[1]
		if( isBfg108 )
		{
			( void )r.ReadBEI32(); // ambientViewCount
		}
		( void )r.ReadBool(); // generateNormals
		const bool tangentsCalculated = r.ReadBool();
		( void )r.ReadBool(); // perfectHull
		( void )r.ReadBool(); // referencedIndexes
		if( ver >= 112 )
		{
			( void )r.ReadBool(); // isAutoChunked
		}

		const int32_t numVerts = r.ReadBEI32();
		const int32_t numVertsInFile = r.ReadBEI32();
		if( !r.Ok() || numVerts < 0 || numVertsInFile < 0 )
		{
			outErr = "Invalid BRM vertex counts";
			return false;
		}

		Surface surf;
		surf.material = matName.empty() ? "_default" : matName;

		if( numVertsInFile > 0 )
		{
			if( static_cast<uint64_t>( numVerts ) * 32ull > r.Remaining() )
			{
				outErr = "Truncated BRM vertex stream";
				return false;
			}
			if( keepSurfaces && outModel != nullptr )
			{
				surf.verts.resize( static_cast<size_t>( numVerts ) );
			}
			for( int32_t v = 0; v < numVerts && r.Ok(); ++v )
			{
				Vec3 xyz = r.ReadVec3LE();
				uint16_t st0 = r.ReadBEU16();
				uint16_t st1 = r.ReadBEU16();
				uint8_t nrm[4] = {}, tan[4] = {}, col[4] = {}, col2[4] = {};
				r.ReadBytes( nrm, 4 );
				r.ReadBytes( tan, 4 );
				r.ReadBytes( col, 4 );
				r.ReadBytes( col2, 4 );

				if( keepSurfaces && outModel != nullptr )
				{
					Vertex& dst = surf.verts[static_cast<size_t>( v )];
					dst.xyz = xyz;
					dst.uv = { F16toF32( st0 ), F16toF32( st1 ) };
					Vec3 n = { VertexByteToFloat( nrm[0] ), VertexByteToFloat( nrm[1] ), VertexByteToFloat( nrm[2] ) };
					if( Len3( n ) > 1e-4f )
					{
						dst.normal = Normalize3( n );
						dst.hasNormal = true;
					}
					if( tangentsCalculated )
					{
						Vec3 t = { VertexByteToFloat( tan[0] ), VertexByteToFloat( tan[1] ), VertexByteToFloat( tan[2] ) };
						if( Len3( t ) > 1e-4f )
						{
							Vec3 tn = Normalize3( t );
							float sign = ( tan[3] < 128 ) ? -1.0f : 1.0f;
							dst.tangent = { tn.x, tn.y, tn.z, sign };
							dst.hasTangent = true;
						}
					}
					std::memcpy( dst.color, col, 4 );
					dst.hasColor = !( col[0] == 255 && col[1] == 255 && col[2] == 255 && col[3] == 255 );
				}
			}
		}

		if( isBfg108 )
		{
			const int32_t shadowVerts = r.ReadBEI32();
			if( shadowVerts < 0 || !r.Skip( static_cast<size_t>( shadowVerts ) * 16 ) )
			{
				outErr = "Invalid BRM shadowVertCount";
				return false;
			}
		}

		const int32_t numIndexes = r.ReadBEI32();
		if( numIndexes < 0 || static_cast<uint64_t>( numIndexes ) * 2ull > r.Remaining() )
		{
			outErr = "Invalid BRM numIndexes";
			return false;
		}
		if( numIndexes > 0 )
		{
			if( keepSurfaces && outModel != nullptr )
			{
				surf.indices.resize( static_cast<size_t>( numIndexes ) );
				for( int32_t k = 0; k < numIndexes && r.Ok(); ++k )
				{
					surf.indices[static_cast<size_t>( k )] = r.ReadBEU16();
				}
			}
			else
			{
				r.Skip( static_cast<size_t>( numIndexes ) * 2 );
			}
		}

		const int32_t numSilInFile = r.ReadBEI32();
		if( numSilInFile > 0 )
		{
			r.Skip( static_cast<size_t>( numIndexes ) * 2 );
		}

		const int32_t numMirrored = r.ReadBEI32();
		if( numMirrored > 0 )
		{
			r.Skip( static_cast<size_t>( numMirrored ) * 4 );
		}

		const int32_t numDup = r.ReadBEI32();
		if( numDup > 0 )
		{
			r.Skip( static_cast<size_t>( numDup ) * 8 );
		}

		if( isBfg108 )
		{
			const int32_t numSilEdges = r.ReadBEI32();
			if( numSilEdges > 0 )
			{
				r.Skip( static_cast<size_t>( numSilEdges ) * 8 ); // 4x triIndex_t (uint16)
			}
		}

		const bool hasDominant = r.ReadBool();
		if( hasDominant )
		{
			r.Skip( static_cast<size_t>( numVerts ) * 16 ); // v2(2) + v3(2) + float[3](12)
		}

		if( isBfg108 )
		{
			r.Skip( 12 ); // 3 int32 stubs
		}
		else
		{
			const int32_t numMocVerts = r.ReadBEI32();
			if( numMocVerts > 0 ) r.Skip( static_cast<size_t>( numMocVerts ) * 16 );
			const int32_t numMocIndexes = r.ReadBEI32();
			if( numMocIndexes > 0 ) r.Skip( static_cast<size_t>( numMocIndexes ) * 4 );
		}

		if( keepSurfaces && outModel != nullptr && !surf.verts.empty() && !surf.indices.empty() )
		{
			outModel->surfaces.push_back( std::move( surf ) );
		}
	}

	// Model tail
	Vec3 b0 = r.ReadVec3LE();
	Vec3 b1 = r.ReadVec3LE();
	( void )r.ReadBEI32(); // overlaysAdded
	( void )r.ReadBEI32(); // lastModifiedFrame
	( void )r.ReadBEI32(); // lastArchivedFrame
	( void )r.ReadDoomString(); // name
	r.Skip( 9 ); // 9 booleans
	if( !r.Ok() )
	{
		outErr = "Truncated BRM tail";
		return false;
	}
	if( outModel != nullptr )
	{
		outModel->bounds.min = b0;
		outModel->bounds.max = b1;
	}
	return true;
}

// ============================================================================
// Pure C++17 UBC1 Container Reader & Wire Schemas (zero idlib linkage)
// ============================================================================

inline uint64_t UbcRequiredAlign( uint16_t containerFlags, uint16_t secFlags ) noexcept
{
	if( ( secFlags & UBC_SEC_FLAG_ALIGN_4K ) != 0u )
	{
		return 4096ULL;
	}
	if( ( secFlags & UBC_SEC_FLAG_ALIGN_64 ) != 0u || ( containerFlags & UBC_FLAG_ALIGN_64 ) != 0u )
	{
		return 64ULL;
	}
	return 16ULL;
}

struct UbcContainerView
{
	ubcHeader_t       header{};
	ubcSectionEntry_t sections[UBC_MAX_SECTIONS]{};
	const uint8_t*    base = nullptr;
	size_t            size = 0;

	bool Open( const std::vector<uint8_t>& bytes, const char expectedAssetType[4],
			   uint16_t minVer, uint16_t maxVer, std::string& outErr )
	{
		base = bytes.data();
		size = bytes.size();
		if( size < sizeof( ubcHeader_t ) )
		{
			outErr = "Truncated UBC1 header";
			return false;
		}
		std::memcpy( &header, base, sizeof( header ) );
		if( std::memcmp( header.magic, UBC_MAGIC, 4 ) != 0 )
		{
			outErr = "Invalid UBC1 magic";
			return false;
		}
		if( !UbcIsPrintableFourCC( header.assetType ) ||
			std::memcmp( header.assetType, expectedAssetType, 4 ) != 0 )
		{
			outErr = "Unexpected UBC1 assetType";
			return false;
		}
		if( header.formatVersion < 1u || header.formatVersion < minVer || header.formatVersion > maxVer )
		{
			outErr = "Unsupported UBC1 formatVersion";
			return false;
		}
		if( ( header.containerFlags & ~UBC_KNOWN_CONTAINER_FLAGS ) != 0u || header.reserved != 0u )
		{
			outErr = "Invalid UBC1 containerFlags or reserved field";
			return false;
		}
		if( header.numSections > UBC_MAX_SECTIONS )
		{
			outErr = "UBC1 numSections exceeds UBC_MAX_SECTIONS";
			return false;
		}
		if( header.totalFileBytes != static_cast<uint64_t>( size ) )
		{
			outErr = "UBC1 totalFileBytes mismatch";
			return false;
		}
		if( header.headerCRC32 != UbcCRC32( &header, offsetof( ubcHeader_t, headerCRC32 ) ) )
		{
			outErr = "UBC1 headerCRC32 mismatch";
			return false;
		}
		const uint64_t dirBytes = static_cast<uint64_t>( header.numSections ) * sizeof( ubcSectionEntry_t );
		const uint64_t dirEnd = sizeof( ubcHeader_t ) + dirBytes;
		if( dirEnd > header.totalFileBytes )
		{
			outErr = "Truncated UBC1 section directory";
			return false;
		}
		if( dirBytes > 0u )
		{
			std::memcpy( sections, base + sizeof( ubcHeader_t ), static_cast<size_t>( dirBytes ) );
		}
		const uint32_t expectDirCRC = ( dirBytes > 0u )
			? UbcCRC32( sections, static_cast<size_t>( dirBytes ) )
			: UbcCRC32( nullptr, 0 );
		if( header.sectionsCRC32 != expectDirCRC )
		{
			outErr = "UBC1 sectionsCRC32 mismatch";
			return false;
		}

		for( uint16_t i = 0; i < header.numSections; ++i )
		{
			const ubcSectionEntry_t& s = sections[i];
			if( !UbcIsPrintableFourCC( s.fourCC ) || ( s.flags & ~UBC_SEC_KNOWN_FLAGS ) != 0u )
			{
				outErr = "Invalid UBC1 section entry fourCC or flags";
				return false;
			}
			for( uint16_t j = 0; j < i; ++j )
			{
				if( std::memcmp( sections[j].fourCC, s.fourCC, 4 ) == 0 )
				{
					outErr = "Duplicate UBC1 section fourCC";
					return false;
				}
			}
			const uint64_t reqAlign = UbcRequiredAlign( header.containerFlags, s.flags );
			if( ( s.offset % reqAlign ) != 0ULL || s.offset < dirEnd ||
				s.size > header.totalFileBytes || s.offset > header.totalFileBytes - s.size )
			{
				outErr = "UBC1 section alignment or bounds error";
				return false;
			}
			if( i > 0u && sections[i - 1u].offset + sections[i - 1u].size > s.offset )
			{
				outErr = "Overlapping UBC1 sections";
				return false;
			}
			if( ( s.flags & UBC_SEC_FLAG_HAS_CRC32 ) != 0u )
			{
				const uint32_t actualCRC = UbcCRC32( base + static_cast<size_t>( s.offset ), static_cast<size_t>( s.size ) );
				if( actualCRC != s.crc32 )
				{
					outErr = "UBC1 section CRC32 mismatch";
					return false;
				}
			}
		}
		return true;
	}

	bool ValidateRequiredSections( const char* const* known, size_t numKnown, std::string& outErr ) const
	{
		for( uint16_t i = 0; i < header.numSections; ++i )
		{
			const ubcSectionEntry_t& s = sections[i];
			if( ( s.flags & UBC_SEC_FLAG_REQUIRED ) == 0u )
			{
				continue;
			}
			bool recognized = false;
			for( size_t k = 0; k < numKnown; ++k )
			{
				if( std::memcmp( s.fourCC, known[k], 4 ) == 0 )
				{
					recognized = true;
					break;
				}
			}
			if( !recognized )
			{
				outErr = std::string( "Unrecognized REQUIRED UBC1 section '" ) + std::string( s.fourCC, 4 ) + "'";
				return false;
			}
		}
		return true;
	}

	const ubcSectionEntry_t* FindSection( const char fourCC[4] ) const noexcept
	{
		for( uint16_t i = 0; i < header.numSections; ++i )
		{
			if( std::memcmp( sections[i].fourCC, fourCC, 4 ) == 0 )
			{
				return &sections[i];
			}
		}
		return nullptr;
	}

	const uint8_t* SectionData( const ubcSectionEntry_t& sec ) const noexcept
	{
		return base + static_cast<size_t>( sec.offset );
	}

	bool ReadStringAt( const ubcSectionEntry_t& strsSec, uint32_t offset, std::string& out ) const
	{
		if( strsSec.size == 0ULL || static_cast<uint64_t>( offset ) >= strsSec.size )
		{
			return false;
		}
		const uint8_t* p = SectionData( strsSec ) + offset;
		const size_t avail = static_cast<size_t>( strsSec.size - offset );
		const void* nul = std::memchr( p, '\0', avail );
		if( nul == nullptr )
		{
			return false;
		}
		const size_t len = static_cast<size_t>( static_cast<const uint8_t*>( nul ) - p );
		out.assign( reinterpret_cast<const char*>( p ), len );
		return true;
	}
};

struct ubcDrawVert_t
{
	float    xyz[3];
	uint16_t st[2];
	uint8_t  normal[4];
	uint8_t  tangent[4];
	uint8_t  color[4];
	uint8_t  color2[4];
};
static_assert( sizeof( ubcDrawVert_t ) == 32 );
static_assert( std::is_trivially_copyable_v< ubcDrawVert_t > );

struct ubcJointQuat_t
{
	float q[4];
	float t[3];
	float w;
};
static_assert( sizeof( ubcJointQuat_t ) == 32 );
static_assert( std::is_trivially_copyable_v< ubcJointQuat_t > );

struct ubcJointMat_t
{
	float mat[12];
};
static_assert( sizeof( ubcJointMat_t ) == 48 );
static_assert( std::is_trivially_copyable_v< ubcJointMat_t > );

struct ubcJointDesc_t
{
	uint32_t nameStrOff;
	int32_t  parentIndex;
};
static_assert( sizeof( ubcJointDesc_t ) == 8 );
static_assert( std::is_trivially_copyable_v< ubcJointDesc_t > );

static constexpr uint32_t kUbcSurfFlagHasGeometry        = ( 1u << 0 );
static constexpr uint32_t kUbcSurfFlagTangentsCalculated = ( 1u << 2 );
static constexpr uint32_t kUbcSurfFlagHasVerts           = ( 1u << 5 );

struct ubcModelSurfaceDesc_t
{
	int32_t  id;
	uint32_t shaderStrOff;
	uint32_t triFlags;
	uint32_t reserved;
	float    bounds[6];
	uint32_t numVerts;
	uint32_t firstVert;
	uint32_t numIndexes;
	uint32_t firstIndex;
	uint32_t firstSilIndex;
	uint32_t numMirroredVerts;
	uint32_t firstMirroredVert;
	uint32_t numDupVerts;
	uint32_t firstDupVert;
	uint32_t firstDomTri;
	uint32_t numMocVerts;
	uint32_t firstMocVert;
	uint32_t numMocIndexes;
	uint32_t firstMocIndex;
};
static_assert( sizeof( ubcModelSurfaceDesc_t ) == 96 );
static_assert( std::is_trivially_copyable_v< ubcModelSurfaceDesc_t > );

struct ubcBrmsMeta_t
{
	float    bounds[6];
	uint32_t numSurfaces;
	uint32_t modelFlags;
	int32_t  overlaysAdded;
	int32_t  lastModifiedFrame;
	int32_t  lastArchivedFrame;
	uint32_t nameStrOff;
};
static_assert( sizeof( ubcBrmsMeta_t ) == 48 );
static_assert( std::is_trivially_copyable_v< ubcBrmsMeta_t > );

struct ubcBmd5Meta_t
{
	float    bounds[6];
	uint32_t numJoints;
	uint32_t numMeshes;
	uint32_t modelFlags;
	uint32_t nameStrOff;
	uint32_t reserved[2];
};
static_assert( sizeof( ubcBmd5Meta_t ) == 48 );
static_assert( std::is_trivially_copyable_v< ubcBmd5Meta_t > );

struct ubcMd5MeshDesc_t
{
	uint32_t shaderStrOff;
	int32_t  surfaceNum;
	uint32_t numVerts;
	uint32_t numTris;
	uint32_t numMeshJoints;
	uint32_t firstMeshJoint;
	float    maxJointVertDist;
	uint32_t numSourceVerts;
	uint32_t numOutputVerts;
	uint32_t numIndexes;
	uint32_t numMirroredVerts;
	uint32_t numDupVerts;
	uint32_t firstVert;
	uint32_t firstIndex;
	uint32_t firstSilIndex;
	uint32_t firstMirroredVert;
	uint32_t firstDupVert;
	uint32_t meshFlags;
};
static_assert( sizeof( ubcMd5MeshDesc_t ) == 72 );
static_assert( std::is_trivially_copyable_v< ubcMd5MeshDesc_t > );

struct ubcBglbMeta_t
{
	float    bounds[6];
	uint32_t numSurfaces;
	uint32_t numJoints;
	uint32_t modelFlags;
	int32_t  modelState;
	int32_t  rootID;
	float    maxJointVertDist;
	int64_t  declSourceTimeStamp;
	int64_t  effectiveSourceTimeStamp;
	uint32_t nameStrOff;
	uint32_t declModelDefNameStrOff;
	uint32_t commandLineStrOff;
	uint32_t gltfFileNameStrOff;
	uint32_t rootNameStrOff;
	uint32_t resolvedGltfSourceStrOff;
	uint32_t gltfFlags;
	uint32_t reserved;
};
static_assert( sizeof( ubcBglbMeta_t ) == 96 );
static_assert( std::is_trivially_copyable_v< ubcBglbMeta_t > );

// Pinned shared 'BANM' v102 wire contract (exact match with Builder 2 / Anim.cpp)
struct ubcAnimMeta_t
{
	int32_t  numFrames;
	int32_t  frameRate;
	int32_t  animLength;
	int32_t  numJoints;
	int32_t  numAnimatedComponents;
	int32_t  jointFramePad;
	float    totaldelta[3];
	uint32_t animFlags;
	int64_t  declSourceTimeStamp;
};
static_assert( sizeof( ubcAnimMeta_t ) == 48 );
static_assert( std::is_trivially_copyable_v< ubcAnimMeta_t > );

struct ubcAnimJointHot_t
{
	uint8_t  animBits;
	uint8_t  pad;
	uint16_t firstComponent;
};
static_assert( sizeof( ubcAnimJointHot_t ) == 4 );
static_assert( std::is_trivially_copyable_v< ubcAnimJointHot_t > );

struct ubcAnimJointHie_t
{
	uint32_t nameStrOff;
	int16_t  parentNum;
	uint16_t pad;
};
static_assert( sizeof( ubcAnimJointHie_t ) == 8 );
static_assert( std::is_trivially_copyable_v< ubcAnimJointHie_t > );

void DecodeUbcDrawVert( const ubcDrawVert_t& src, bool tangentsCalculated, bool isSkinned, int numJoints, Vertex& dst )
{
	dst.xyz = { src.xyz[0], src.xyz[1], src.xyz[2] };
	dst.uv = { F16toF32( src.st[0] ), F16toF32( src.st[1] ) };

	Vec3 n = { VertexByteToFloat( src.normal[0] ), VertexByteToFloat( src.normal[1] ), VertexByteToFloat( src.normal[2] ) };
	if( Len3( n ) > 1e-4f )
	{
		dst.normal = Normalize3( n );
		dst.hasNormal = true;
	}
	if( tangentsCalculated || isSkinned )
	{
		Vec3 t = { VertexByteToFloat( src.tangent[0] ), VertexByteToFloat( src.tangent[1] ), VertexByteToFloat( src.tangent[2] ) };
		if( Len3( t ) > 1e-4f )
		{
			Vec3 tn = Normalize3( t );
			float sign = ( src.tangent[3] < 128 ) ? -1.0f : 1.0f;
			dst.tangent = { tn.x, tn.y, tn.z, sign };
			dst.hasTangent = true;
		}
	}

	if( isSkinned && numJoints > 0 )
	{
		const int sum = src.color2[0] + src.color2[1] + src.color2[2] + src.color2[3];
		if( sum > 0 )
		{
			const float inv = 1.0f / static_cast<float>( sum );
			for( int k = 0; k < 4; ++k )
			{
				dst.joints[k] = std::min<uint16_t>( src.color[k], static_cast<uint16_t>( numJoints - 1 ) );
				dst.weights[k] = static_cast<float>( src.color2[k] ) * inv;
			}
		}
		else
		{
			dst.joints[0] = 0;
			dst.weights[0] = 1.0f;
		}
		std::fill( dst.color, dst.color + 4, static_cast<uint8_t>( 255 ) );
		dst.hasColor = false;
	}
	else
	{
		std::memcpy( dst.color, src.color, 4 );
		dst.hasColor = !( src.color[0] == 255 && src.color[1] == 255 && src.color[2] == 255 && src.color[3] == 255 );
	}
}

bool LoadUbcSkeleton( const UbcContainerView& c, uint32_t expectedNumJoints, bool recomputeRigidInvBind, ModelData& outModel, std::string& outErr )
{
	if( expectedNumJoints == 0u )
	{
		return true;
	}
	if( expectedNumJoints > 256u )
	{
		outErr = "UBC1 joint count exceeds 256";
		return false;
	}
	const ubcSectionEntry_t* strsSec = c.FindSection( "STRS" );
	const ubcSectionEntry_t* jntsSec = c.FindSection( "JNTS" );
	const ubcSectionEntry_t* dposSec = c.FindSection( "DPOS" );
	const ubcSectionEntry_t* iposSec = c.FindSection( "IPOS" );
	if( !strsSec || !jntsSec || !dposSec || !iposSec )
	{
		outErr = "Missing UBC1 STRS/JNTS/DPOS/IPOS section";
		return false;
	}
	if( jntsSec->size != static_cast<uint64_t>( expectedNumJoints ) * sizeof( ubcJointDesc_t ) ||
		dposSec->size != static_cast<uint64_t>( expectedNumJoints ) * sizeof( ubcJointQuat_t ) ||
		iposSec->size < static_cast<uint64_t>( expectedNumJoints ) * sizeof( ubcJointMat_t ) ||
		( iposSec->size % sizeof( ubcJointMat_t ) ) != 0ULL )
	{
		outErr = "UBC1 JNTS/DPOS/IPOS section size mismatch";
		return false;
	}

	const uint8_t* jntsData = c.SectionData( *jntsSec );
	const uint8_t* dposData = c.SectionData( *dposSec );
	const uint8_t* iposData = c.SectionData( *iposSec );

	outModel.joints.resize( expectedNumJoints );
	for( uint32_t i = 0; i < expectedNumJoints; ++i )
	{
		ubcJointDesc_t jd{};
		std::memcpy( &jd, jntsData + static_cast<size_t>( i ) * sizeof( jd ), sizeof( jd ) );
		if( ( i == 0u ) ? ( jd.parentIndex != -1 ) : ( jd.parentIndex < -1 || jd.parentIndex >= static_cast<int32_t>( i ) ) )
		{
			outErr = "UBC1 joint parent out of DAG order";
			return false;
		}
		std::string jname;
		if( !c.ReadStringAt( *strsSec, jd.nameStrOff, jname ) )
		{
			outErr = "UBC1 joint name string offset invalid";
			return false;
		}

		ubcJointQuat_t dq{};
		std::memcpy( &dq, dposData + static_cast<size_t>( i ) * sizeof( dq ), sizeof( dq ) );
		ubcJointMat_t im{};
		std::memcpy( &im, iposData + static_cast<size_t>( i ) * sizeof( im ), sizeof( im ) );

		Joint& j = outModel.joints[i];
		j.name = std::move( jname );
		j.parent = jd.parentIndex;
		j.bindLocalQ = CanonicalizePositiveW( { dq.q[0], dq.q[1], dq.q[2], dq.q[3] } );
		j.bindLocalT = { dq.t[0], dq.t[1], dq.t[2] };
		std::memcpy( j.invertedBind.m, im.mat, sizeof( j.invertedBind.m ) );

		const JointMat local = DoomQuatPosToJointMat( j.bindLocalQ, j.bindLocalT );
		j.bindWorld = ( j.parent >= 0 && j.parent < static_cast<int>( i ) )
			? JointMatMul( outModel.joints[static_cast<size_t>( j.parent )].bindWorld, local )
			: local;
		if( recomputeRigidInvBind )
		{
			j.invertedBind = JointMatInvRigid( j.bindWorld );
		}
	}
	return true;
}

bool LoadUbcSurfacesModel( const UbcContainerView& c, uint32_t expectedNumSurfaces, bool isSkinned, int numJoints, ModelData& outModel, std::string& outErr )
{
	const ubcSectionEntry_t* strsSec = c.FindSection( "STRS" );
	const ubcSectionEntry_t* surfSec = c.FindSection( "SURF" );
	const ubcSectionEntry_t* vertSec = c.FindSection( "VERT" );
	const ubcSectionEntry_t* indxSec = c.FindSection( "INDX" );
	if( !strsSec || !surfSec || !vertSec || !indxSec )
	{
		outErr = "Missing UBC1 STRS/SURF/VERT/INDX section";
		return false;
	}
	if( surfSec->size != static_cast<uint64_t>( expectedNumSurfaces ) * sizeof( ubcModelSurfaceDesc_t ) ||
		( vertSec->size % sizeof( ubcDrawVert_t ) ) != 0ULL ||
		( indxSec->size % sizeof( uint16_t ) ) != 0ULL )
	{
		outErr = "UBC1 SURF/VERT/INDX section size mismatch";
		return false;
	}

	const uint64_t totalVerts = vertSec->size / sizeof( ubcDrawVert_t );
	const uint64_t totalIndexes = indxSec->size / sizeof( uint16_t );
	const uint8_t* surfData = c.SectionData( *surfSec );
	const uint8_t* vertData = c.SectionData( *vertSec );
	const uint8_t* indxData = c.SectionData( *indxSec );

	for( uint32_t i = 0; i < expectedNumSurfaces; ++i )
	{
		ubcModelSurfaceDesc_t d{};
		std::memcpy( &d, surfData + static_cast<size_t>( i ) * sizeof( d ), sizeof( d ) );
		if( ( d.triFlags & kUbcSurfFlagHasGeometry ) == 0u ||
			( d.triFlags & kUbcSurfFlagHasVerts ) == 0u ||
			d.numVerts == 0u || d.numIndexes == 0u )
		{
			continue;
		}
		if( ( d.numIndexes % 3u ) != 0u ||
			d.firstVert > totalVerts || d.numVerts > totalVerts - d.firstVert ||
			d.firstIndex > totalIndexes || d.numIndexes > totalIndexes - d.firstIndex )
		{
			outErr = "UBC1 SURF vertex or index slice out of bounds";
			return false;
		}

		std::string matName;
		if( !c.ReadStringAt( *strsSec, d.shaderStrOff, matName ) )
		{
			outErr = "UBC1 SURF shaderStrOff out of bounds";
			return false;
		}

		Surface surf;
		surf.material = matName.empty() ? "_default" : matName;
		surf.verts.resize( d.numVerts );
		surf.indices.resize( d.numIndexes );

		const bool hasTangents = ( d.triFlags & kUbcSurfFlagTangentsCalculated ) != 0u;
		for( uint32_t v = 0; v < d.numVerts; ++v )
		{
			ubcDrawVert_t dv{};
			std::memcpy( &dv, vertData + static_cast<size_t>( d.firstVert + v ) * sizeof( dv ), sizeof( dv ) );
			DecodeUbcDrawVert( dv, hasTangents, isSkinned, numJoints, surf.verts[v] );
		}
		for( uint32_t k = 0; k < d.numIndexes; ++k )
		{
			uint16_t idx = 0;
			std::memcpy( &idx, indxData + static_cast<size_t>( d.firstIndex + k ) * sizeof( idx ), sizeof( idx ) );
			if( idx >= d.numVerts )
			{
				outErr = "UBC1 SURF triangle index out of bounds";
				return false;
			}
			surf.indices[k] = idx;
		}

		outModel.surfaces.push_back( std::move( surf ) );
	}
	return true;
}

bool LoadUbcBrmsOrBglb( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr )
{
	if( bytes.size() < sizeof( ubcHeader_t ) )
	{
		outErr = "Truncated UBC1 model: " + sourcePath;
		return false;
	}
	const bool isBrms = ( std::memcmp( bytes.data() + 4, "BRMS", 4 ) == 0 );
	const bool isBglb = ( std::memcmp( bytes.data() + 4, "BGLB", 4 ) == 0 );
	if( !isBrms && !isBglb )
	{
		outErr = "Unsupported UBC1 static/glTF assetType in " + sourcePath;
		return false;
	}

	UbcContainerView c;
	if( isBrms )
	{
		if( !c.Open( bytes, "BRMS", 113u, 113u, outErr ) )
		{
			return false;
		}
		static const char* const kKnown[] = { "META", "STRS", "SURF", "VERT", "INDX", "SILX", "MIRV", "DUPV", "DTRI", "MOCV", "MOCI" };
		if( !c.ValidateRequiredSections( kKnown, sizeof( kKnown ) / sizeof( kKnown[0] ), outErr ) )
		{
			return false;
		}
		const ubcSectionEntry_t* metaSec = c.FindSection( "META" );
		if( !metaSec || metaSec->size != sizeof( ubcBrmsMeta_t ) )
		{
			outErr = "Missing or invalid BRMS META section";
			return false;
		}
		ubcBrmsMeta_t meta{};
		std::memcpy( &meta, c.SectionData( *metaSec ), sizeof( meta ) );
		if( !LoadUbcSurfacesModel( c, meta.numSurfaces, false, 0, outModel, outErr ) )
		{
			return false;
		}
	}
	else
	{
		if( !c.Open( bytes, "BGLB", 111u, 111u, outErr ) )
		{
			return false;
		}
		static const char* const kKnown[] = { "META", "STRS", "SURF", "VERT", "INDX", "SILX", "MIRV", "DUPV", "DTRI", "MOCV", "MOCI", "JNTS", "DPOS", "IPOS", "SBND" };
		if( !c.ValidateRequiredSections( kKnown, sizeof( kKnown ) / sizeof( kKnown[0] ), outErr ) )
		{
			return false;
		}
		const ubcSectionEntry_t* metaSec = c.FindSection( "META" );
		if( !metaSec || metaSec->size != sizeof( ubcBglbMeta_t ) )
		{
			outErr = "Missing or invalid BGLB META section";
			return false;
		}
		ubcBglbMeta_t meta{};
		std::memcpy( &meta, c.SectionData( *metaSec ), sizeof( meta ) );
		if( meta.numJoints > 0u )
		{
			if( !LoadUbcSkeleton( c, meta.numJoints, false, outModel, outErr ) )
			{
				return false;
			}
		}
		if( !LoadUbcSurfacesModel( c, meta.numSurfaces, meta.numJoints > 0u, static_cast<int>( meta.numJoints ), outModel, outErr ) )
		{
			return false;
		}
	}

	if( outModel.surfaces.empty() )
	{
		outErr = "UBC1 model has zero geometry surfaces: " + sourcePath;
		return false;
	}
	outModel.RecomputeBounds();
	return true;
}

bool LoadUbcBmd5( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr )
{
	UbcContainerView c;
	if( !c.Open( bytes, "BMD5", 108u, 108u, outErr ) )
	{
		return false;
	}
	static const char* const kKnown[] = { "META", "STRS", "JNTS", "DPOS", "IPOS", "MESH", "MJNT", "VERT", "INDX", "SILX", "MIRV", "DUPV", "SBND" };
	if( !c.ValidateRequiredSections( kKnown, sizeof( kKnown ) / sizeof( kKnown[0] ), outErr ) )
	{
		return false;
	}

	const ubcSectionEntry_t* metaSec = c.FindSection( "META" );
	const ubcSectionEntry_t* strsSec = c.FindSection( "STRS" );
	const ubcSectionEntry_t* meshSec = c.FindSection( "MESH" );
	const ubcSectionEntry_t* vertSec = c.FindSection( "VERT" );
	const ubcSectionEntry_t* indxSec = c.FindSection( "INDX" );
	if( !metaSec || metaSec->size != sizeof( ubcBmd5Meta_t ) || !strsSec || !meshSec || !vertSec || !indxSec )
	{
		outErr = "Missing or invalid BMD5 required sections";
		return false;
	}

	ubcBmd5Meta_t meta{};
	std::memcpy( &meta, c.SectionData( *metaSec ), sizeof( meta ) );
	if( meta.numJoints == 0u || meta.numJoints > 256u || meta.numMeshes == 0u )
	{
		outErr = "Invalid BMD5 joint or mesh count";
		return false;
	}
	if( !LoadUbcSkeleton( c, meta.numJoints, true, outModel, outErr ) )
	{
		return false;
	}

	if( meshSec->size != static_cast<uint64_t>( meta.numMeshes ) * sizeof( ubcMd5MeshDesc_t ) ||
		( vertSec->size % sizeof( ubcDrawVert_t ) ) != 0ULL ||
		( indxSec->size % sizeof( uint16_t ) ) != 0ULL )
	{
		outErr = "BMD5 MESH/VERT/INDX section size mismatch";
		return false;
	}

	const uint64_t totalVerts = vertSec->size / sizeof( ubcDrawVert_t );
	const uint64_t totalIndexes = indxSec->size / sizeof( uint16_t );
	const uint8_t* meshData = c.SectionData( *meshSec );
	const uint8_t* vertData = c.SectionData( *vertSec );
	const uint8_t* indxData = c.SectionData( *indxSec );

	for( uint32_t m = 0; m < meta.numMeshes; ++m )
	{
		ubcMd5MeshDesc_t d{};
		std::memcpy( &d, meshData + static_cast<size_t>( m ) * sizeof( d ), sizeof( d ) );
		if( d.numOutputVerts == 0u || d.numIndexes == 0u )
		{
			continue;
		}
		if( ( d.numIndexes % 3u ) != 0u ||
			d.firstVert > totalVerts || d.numOutputVerts > totalVerts - d.firstVert ||
			d.firstIndex > totalIndexes || d.numIndexes > totalIndexes - d.firstIndex )
		{
			outErr = "BMD5 mesh vertex or index slice out of bounds";
			return false;
		}

		std::string matName;
		if( !c.ReadStringAt( *strsSec, d.shaderStrOff, matName ) )
		{
			outErr = "BMD5 mesh shaderStrOff invalid";
			return false;
		}

		Surface surf;
		surf.material = matName.empty() ? "_default" : matName;
		surf.verts.resize( d.numOutputVerts );
		surf.indices.resize( d.numIndexes );

		for( uint32_t v = 0; v < d.numOutputVerts; ++v )
		{
			ubcDrawVert_t dv{};
			std::memcpy( &dv, vertData + static_cast<size_t>( d.firstVert + v ) * sizeof( dv ), sizeof( dv ) );
			DecodeUbcDrawVert( dv, true, true, static_cast<int>( meta.numJoints ), surf.verts[v] );
		}
		for( uint32_t k = 0; k < d.numIndexes; ++k )
		{
			uint16_t idx = 0;
			std::memcpy( &idx, indxData + static_cast<size_t>( d.firstIndex + k ) * sizeof( idx ), sizeof( idx ) );
			if( idx >= d.numOutputVerts )
			{
				outErr = "BMD5 triangle index out of bounds";
				return false;
			}
			surf.indices[k] = idx;
		}

		outModel.surfaces.push_back( std::move( surf ) );
	}

	outModel.RecomputeBounds();
	if( outModel.surfaces.empty() )
	{
		outErr = "BMD5 model has zero geometry meshes: " + sourcePath;
		return false;
	}
	return true;
}

bool LoadUbcBanm( const std::vector<uint8_t>& bytes, const std::string& sourcePath, const std::string& clipName, AnimClip& outClip, std::string& outErr )
{
	UbcContainerView c;
	if( !c.Open( bytes, "BANM", 102u, 102u, outErr ) )
	{
		return false;
	}
	static const char* const kKnown[] = { "META", "STRS", "JHOT", "JHIE", "BNDS", "BASE", "COMP" };
	if( !c.ValidateRequiredSections( kKnown, sizeof( kKnown ) / sizeof( kKnown[0] ), outErr ) )
	{
		return false;
	}

	const ubcSectionEntry_t* metaSec = c.FindSection( "META" );
	const ubcSectionEntry_t* strsSec = c.FindSection( "STRS" );
	const ubcSectionEntry_t* jhotSec = c.FindSection( "JHOT" );
	const ubcSectionEntry_t* jhieSec = c.FindSection( "JHIE" );
	const ubcSectionEntry_t* bndsSec = c.FindSection( "BNDS" );
	const ubcSectionEntry_t* baseSec = c.FindSection( "BASE" );
	const ubcSectionEntry_t* compSec = c.FindSection( "COMP" );
	if( !metaSec || metaSec->size != sizeof( ubcAnimMeta_t ) ||
		!strsSec || !jhotSec || !jhieSec || !bndsSec || !baseSec || !compSec )
	{
		outErr = "Missing or invalid BANM required sections in " + sourcePath;
		return false;
	}

	ubcAnimMeta_t meta{};
	std::memcpy( &meta, c.SectionData( *metaSec ), sizeof( meta ) );
	if( meta.numFrames <= 0 || meta.numJoints <= 0 || meta.numJoints > 256 ||
		meta.numAnimatedComponents < 0 || meta.jointFramePad < 1 ||
		static_cast<uint64_t>( meta.numFrames ) * static_cast<uint64_t>( meta.numJoints ) > 64ull * 1024ull * 1024ull )
	{
		outErr = "Invalid BANM META counts in " + sourcePath;
		return false;
	}

	const uint64_t numJ = static_cast<uint64_t>( meta.numJoints );
	const uint64_t numF = static_cast<uint64_t>( meta.numFrames );
	const uint64_t numC = static_cast<uint64_t>( meta.numAnimatedComponents );
	const uint64_t padC = static_cast<uint64_t>( meta.jointFramePad );
	if( numC > 0ULL && numF > ( UINT64_MAX - padC ) / numC )
	{
		outErr = "BANM component count overflow in " + sourcePath;
		return false;
	}
	const uint64_t expectedCompFloats = numF * numC + padC;
	if( expectedCompFloats > ( UINT64_MAX / sizeof( float ) ) )
	{
		outErr = "BANM component byte size overflow in " + sourcePath;
		return false;
	}

	if( jhotSec->size != numJ * sizeof( ubcAnimJointHot_t ) ||
		jhieSec->size != numJ * sizeof( ubcAnimJointHie_t ) ||
		bndsSec->size != numF * 24ULL ||
		baseSec->size != numJ * sizeof( ubcJointQuat_t ) ||
		compSec->size != expectedCompFloats * sizeof( float ) )
	{
		outErr = "BANM section size mismatch in " + sourcePath;
		return false;
	}

	outClip.name = clipName;
	outClip.sourcePath = sourcePath;
	outClip.numFrames = meta.numFrames;
	outClip.frameRate = ( meta.frameRate > 0 ) ? meta.frameRate : 24;
	outClip.totalDelta = { meta.totaldelta[0], meta.totaldelta[1], meta.totaldelta[2] };

	const uint8_t* jhotData = c.SectionData( *jhotSec );
	const uint8_t* jhieData = c.SectionData( *jhieSec );
	const uint8_t* baseData = c.SectionData( *baseSec );
	const uint8_t* compData = c.SectionData( *compSec );

	std::vector<ubcAnimJointHot_t> jhot( static_cast<size_t>( numJ ) );
	outClip.jointNames.resize( static_cast<size_t>( numJ ) );
	outClip.jointParents.resize( static_cast<size_t>( numJ ) );
	std::vector<JointPose> baseFrame( static_cast<size_t>( numJ ) );

	for( uint64_t j = 0; j < numJ; ++j )
	{
		std::memcpy( &jhot[static_cast<size_t>( j )], jhotData + static_cast<size_t>( j ) * sizeof( ubcAnimJointHot_t ), sizeof( ubcAnimJointHot_t ) );

		ubcAnimJointHie_t hie{};
		std::memcpy( &hie, jhieData + static_cast<size_t>( j ) * sizeof( hie ), sizeof( hie ) );
		if( !c.ReadStringAt( *strsSec, hie.nameStrOff, outClip.jointNames[static_cast<size_t>( j )] ) )
		{
			outErr = "BANM joint name string offset invalid";
			return false;
		}
		if( ( j == 0 && hie.parentNum != -1 ) ||
			( j > 0 && ( hie.parentNum < -1 || static_cast<uint64_t>( hie.parentNum ) >= j ) ) )
		{
			outErr = "BANM joint parentNum invalid or violates DAG order";
			return false;
		}
		outClip.jointParents[static_cast<size_t>( j )] = static_cast<int>( hie.parentNum );

		ubcJointQuat_t bq{};
		std::memcpy( &bq, baseData + static_cast<size_t>( j ) * sizeof( bq ), sizeof( bq ) );
		baseFrame[static_cast<size_t>( j )].q = CanonicalizePositiveW( { bq.q[0], bq.q[1], bq.q[2], bq.q[3] } );
		baseFrame[static_cast<size_t>( j )].t = { bq.t[0], bq.t[1], bq.t[2] };

		const uint8_t bits = jhot[static_cast<size_t>( j )].animBits;
		if( ( bits & ~0x3Fu ) != 0u )
		{
			outErr = "BANM joint animBits has invalid high bits";
			return false;
		}
		if( bits != 0u )
		{
			uint32_t needed = 0u;
			for( int b = 0; b < 6; ++b )
			{
				if( ( bits & ( 1u << b ) ) != 0u )
				{
					++needed;
				}
			}
			if( static_cast<uint64_t>( jhot[static_cast<size_t>( j )].firstComponent ) + needed > numC )
			{
				outErr = "BANM joint firstComponent exceeds numAnimatedComponents";
				return false;
			}
		}
	}

	std::vector<float> compFrames( static_cast<size_t>( expectedCompFloats ) );
	std::memcpy( compFrames.data(), compData, static_cast<size_t>( compSec->size ) );

	outClip.framePoses.resize( static_cast<size_t>( numF * numJ ) );
	for( int32_t f = 0; f < meta.numFrames; ++f )
	{
		const size_t frameBaseComp = static_cast<size_t>( f ) * static_cast<size_t>( meta.numAnimatedComponents );
		for( int32_t j = 0; j < meta.numJoints; ++j )
		{
			JointPose p = baseFrame[static_cast<size_t>( j )];
			const uint8_t bits = jhot[static_cast<size_t>( j )].animBits;
			if( bits != 0u )
			{
				size_t idx = frameBaseComp + static_cast<size_t>( jhot[static_cast<size_t>( j )].firstComponent );
				auto readComp = [&]( float& target )
				{
					if( idx < compFrames.size() )
					{
						target = compFrames[idx++];
					}
				};
				if( bits & 1u )  readComp( p.t.x );
				if( bits & 2u )  readComp( p.t.y );
				if( bits & 4u )  readComp( p.t.z );
				if( bits & 8u )  readComp( p.q.x );
				if( bits & 16u ) readComp( p.q.y );
				if( bits & 32u ) readComp( p.q.z );
				p.q.w = CalcDoomQuatW( p.q.x, p.q.y, p.q.z );
				p.q = CanonicalizePositiveW( p.q );
			}
			outClip.framePoses[static_cast<size_t>( f ) * static_cast<size_t>( meta.numJoints ) + static_cast<size_t>( j )] = p;
		}
	}

	return true;
}

} // namespace

bool LoadBrmStaticModel( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr )
{
	outModel = ModelData{};
	outModel.sourcePath = sourcePath;
	if( bytes.size() >= 4 && std::memcmp( bytes.data(), UBC_MAGIC, 4 ) == 0 )
	{
		return LoadUbcBrmsOrBglb( bytes, sourcePath, outModel, outErr );
	}

	auto endsWithCI = []( const std::string& s, const char* suf ) -> bool
	{
		const size_t n = std::strlen( suf );
		if( s.size() < n )
		{
			return false;
		}
		for( size_t i = 0; i < n; ++i )
		{
			if( std::tolower( static_cast<unsigned char>( s[s.size() - n + i] ) ) !=
				std::tolower( static_cast<unsigned char>( suf[i] ) ) )
			{
				return false;
			}
		}
		return true;
	};
	if( endsWithCI( sourcePath, ".bglb" ) || endsWithCI( sourcePath, ".bgltf" ) )
	{
		outErr = "legacy non-UBC1 glTF cache is unsupported (convert UBC1 'BGLB' v111 or the source .glb/.gltf instead): " + sourcePath;
		return false;
	}

	BinReader r( bytes.data(), bytes.size() );
	if( !ParseBrmPrefix( r, true, &outModel, outErr ) )
	{
		return false;
	}
	if( r.Remaining() >= 4 )
	{
		const uint32_t tailMagic = r.ReadBEU32();
		if( ( tailMagic & 0xFFFFFF00u ) == MakeMagic( 'M', 'L', 'G', 0 ) )
		{
			outModel = ModelData{};
			outErr = "legacy skinned glTF cache ('MLG*' chunk) is unsupported (convert UBC1 'BGLB' v111 or the source .glb/.gltf instead): " + sourcePath;
			return false;
		}
	}
	if( outModel.surfaces.empty() )
	{
		outErr = "BRM static model has zero geometry surfaces: " + sourcePath;
		return false;
	}
	outModel.RecomputeBounds();
	return true;
}

bool LoadBmd5MeshBinary( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr )
{
	outModel = ModelData{};
	outModel.sourcePath = sourcePath;
	if( bytes.size() >= 4 && std::memcmp( bytes.data(), UBC_MAGIC, 4 ) == 0 )
	{
		return LoadUbcBmd5( bytes, sourcePath, outModel, outErr );
	}

	BinReader r( bytes.data(), bytes.size() );
	if( !ParseBrmPrefix( r, false, &outModel, outErr ) )
	{
		return false;
	}

	const uint32_t md5Magic = r.ReadBEU32();
	if( !r.Ok() || ( md5Magic != MakeMagic( '5', 'D', 'M', 106 ) && md5Magic != MakeMagic( '5', 'D', 'M', 107 ) ) )
	{
		outErr = "Invalid MD5B magic in " + sourcePath;
		return false;
	}

	const int32_t numJoints = r.ReadBEI32();
	if( !r.Ok() || numJoints <= 0 || numJoints > 256 )
	{
		outErr = "Invalid MD5B joint count";
		return false;
	}
	outModel.joints.resize( static_cast<size_t>( numJoints ) );
	for( int32_t i = 0; i < numJoints && r.Ok(); ++i )
	{
		outModel.joints[static_cast<size_t>( i )].name = r.ReadDoomString();
		outModel.joints[static_cast<size_t>( i )].parent = r.ReadBEI32();
	}

	const int32_t numDefPose = r.ReadBEI32();
	if( !r.Ok() || numDefPose != numJoints )
	{
		outErr = "MD5B defaultPose count mismatch";
		return false;
	}
	for( int32_t i = 0; i < numDefPose && r.Ok(); ++i )
	{
		Quat q;
		q.x = r.ReadF32BE();
		q.y = r.ReadF32BE();
		q.z = r.ReadF32BE();
		q.w = r.ReadF32BE();
		Vec3 t = r.ReadVec3LE();
		outModel.joints[static_cast<size_t>( i )].bindLocalQ = CanonicalizePositiveW( q );
		outModel.joints[static_cast<size_t>( i )].bindLocalT = t;
	}

	const int32_t numInvPose = r.ReadBEI32();
	if( !r.Ok() || numInvPose < numJoints )
	{
		outErr = "MD5B invertedDefaultPose count invalid";
		return false;
	}
	for( int32_t i = 0; i < numInvPose && r.Ok(); ++i )
	{
		JointMat inv;
		for( int k = 0; k < 12; ++k )
		{
			inv.m[k] = r.ReadF32BE();
		}
		if( i < numJoints )
		{
			outModel.joints[static_cast<size_t>( i )].invertedBind = inv;
			outModel.joints[static_cast<size_t>( i )].bindWorld = JointMatInvRigid( inv );
		}
	}

	// Compute consistent rigid bindWorld and invertedBind from normalized defaultPose chain
	for( int32_t i = 0; i < numJoints; ++i )
	{
		Joint& j = outModel.joints[static_cast<size_t>( i )];
		JointMat local = DoomQuatPosToJointMat( j.bindLocalQ, j.bindLocalT );
		j.bindWorld = ( j.parent >= 0 && j.parent < i ) ? JointMatMul( outModel.joints[static_cast<size_t>( j.parent )].bindWorld, local ) : local;
		j.invertedBind = JointMatInvRigid( j.bindWorld );
	}

	const int32_t numMeshes = r.ReadBEI32();
	if( !r.Ok() || numMeshes <= 0 )
	{
		outErr = "MD5B has zero meshes";
		return false;
	}

	for( int32_t m = 0; m < numMeshes && r.Ok(); ++m )
	{
		std::string matName = r.ReadDoomString();
		( void )r.ReadBEI32(); // numVerts
		( void )r.ReadBEI32(); // numTris
		const int32_t numMeshJoints = r.ReadBEI32();
		if( numMeshJoints > 0 ) r.Skip( static_cast<size_t>( numMeshJoints ) );
		( void )r.ReadF32BE(); // maxJointVertDist

		( void )r.ReadBEI32(); // numSourceVerts
		const int32_t numOutputVerts = r.ReadBEI32();
		const int32_t numIndexes = r.ReadBEI32();
		const int32_t numMirrored = r.ReadBEI32();
		const int32_t numDup = r.ReadBEI32();
		const int32_t numSilEdges = r.ReadBEI32();
		if( !r.Ok() || numOutputVerts < 0 || numIndexes < 0 ||
			static_cast<uint64_t>( numOutputVerts ) * 32ull + static_cast<uint64_t>( numIndexes ) * 2ull > r.Remaining() )
		{
			outErr = "Invalid MD5B deformInfo counts";
			return false;
		}

		Surface surf;
		surf.material = matName.empty() ? "_default" : matName;
		surf.verts.resize( static_cast<size_t>( numOutputVerts ) );
		surf.indices.resize( static_cast<size_t>( numIndexes ) );

		// deformInfo->verts written via WriteBigArray(idDrawVert): xyz is 3 BE f32, st is 2 BE u16, normal/tangent/color/color2 are raw bytes!
		for( int32_t v = 0; v < numOutputVerts && r.Ok(); ++v )
		{
			Vertex& dst = surf.verts[static_cast<size_t>( v )];
			dst.xyz = r.ReadVec3BE();
			uint16_t st0 = r.ReadBEU16();
			uint16_t st1 = r.ReadBEU16();
			uint8_t nrm[4] = {}, tan[4] = {}, col[4] = {}, col2[4] = {};
			r.ReadBytes( nrm, 4 );
			r.ReadBytes( tan, 4 );
			r.ReadBytes( col, 4 );
			r.ReadBytes( col2, 4 );

			dst.uv = { F16toF32( st0 ), F16toF32( st1 ) };
			Vec3 n = { VertexByteToFloat( nrm[0] ), VertexByteToFloat( nrm[1] ), VertexByteToFloat( nrm[2] ) };
			if( Len3( n ) > 1e-4f )
			{
				dst.normal = Normalize3( n );
				dst.hasNormal = true;
			}
			Vec3 t = { VertexByteToFloat( tan[0] ), VertexByteToFloat( tan[1] ), VertexByteToFloat( tan[2] ) };
			if( Len3( t ) > 1e-4f )
			{
				Vec3 tn = Normalize3( t );
				dst.tangent = { tn.x, tn.y, tn.z, ( tan[3] < 128 ) ? -1.0f : 1.0f };
				dst.hasTangent = true;
			}

			int sum = col2[0] + col2[1] + col2[2] + col2[3];
			if( sum > 0 )
			{
				float inv = 1.0f / static_cast<float>( sum );
				for( int k = 0; k < 4; ++k )
				{
					dst.joints[k] = std::min<uint16_t>( col[k], static_cast<uint16_t>( numJoints - 1 ) );
					dst.weights[k] = static_cast<float>( col2[k] ) * inv;
				}
			}
			else
			{
				dst.joints[0] = 0;
				dst.weights[0] = 1.0f;
			}
			std::fill( dst.color, dst.color + 4, 255 );
		}

		for( int32_t k = 0; k < numIndexes && r.Ok(); ++k )
		{
			surf.indices[static_cast<size_t>( k )] = r.ReadBEU16();
		}
		if( numIndexes > 0 )
		{
			r.Skip( static_cast<size_t>( numIndexes ) * 2 ); // silIndexes
		}
		if( numMirrored > 0 )
		{
			r.Skip( static_cast<size_t>( numMirrored ) * 4 );
		}
		if( numDup > 0 )
		{
			r.Skip( static_cast<size_t>( numDup ) * 8 );
		}
		if( numSilEdges > 0 )
		{
			r.Skip( static_cast<size_t>( numSilEdges ) * 8 );
		}
		( void )r.ReadBEI32(); // surfaceNum

		if( !surf.verts.empty() && !surf.indices.empty() )
		{
			outModel.surfaces.push_back( std::move( surf ) );
		}
	}

	if( !r.Ok() )
	{
		outErr = "Truncated MD5B stream: " + sourcePath;
		return false;
	}
	outModel.RecomputeBounds();
	return !outModel.surfaces.empty();
}

bool LoadBmd5AnimBinary( const std::vector<uint8_t>& bytes, const std::string& sourcePath, const std::string& clipName, AnimClip& outClip, std::string& outErr )
{
	outClip = AnimClip{};
	outClip.name = clipName;
	outClip.sourcePath = sourcePath;

	if( bytes.size() >= 4 && std::memcmp( bytes.data(), UBC_MAGIC, 4 ) == 0 )
	{
		return LoadUbcBanm( bytes, sourcePath, clipName, outClip, outErr );
	}

	BinReader r( bytes.data(), bytes.size() );
	const uint32_t magic = r.ReadBEU32();
	if( !r.Ok() || magic != MakeMagic( 'B', 'M', 'D', 101 ) )
	{
		outErr = "Invalid B_ANIM_MD5 magic in " + sourcePath;
		return false;
	}

	( void )r.ReadBEI64(); // sourceTimeStamp
	const int32_t numFrames = r.ReadBEI32();
	const int32_t frameRate = r.ReadBEI32();
	( void )r.ReadBEI32(); // animLength
	const int32_t numJoints = r.ReadBEI32();
	const int32_t numComp = r.ReadBEI32();
	if( !r.Ok() || numFrames <= 0 || numJoints <= 0 || numComp < 0 )
	{
		outErr = "Invalid bmd5anim header counts";
		return false;
	}

	outClip.numFrames = numFrames;
	outClip.frameRate = ( frameRate > 0 ) ? frameRate : 24;

	const int32_t numBounds = r.ReadBEI32();
	if( numBounds > 0 )
	{
		r.Skip( static_cast<size_t>( numBounds ) * 24 ); // 2 * ReadBig(idVec3) BE floats
	}

	struct JointAnimInfo
	{
		std::string name;
		int parent = -1;
		int animBits = 0;
		int firstComponent = 0;
	};
	const int32_t numJointInfo = r.ReadBEI32();
	if( !r.Ok() || numJointInfo != numJoints )
	{
		outErr = "bmd5anim jointInfo count mismatch";
		return false;
	}
	std::vector<JointAnimInfo> jinfo( static_cast<size_t>( numJoints ) );
	outClip.jointNames.resize( static_cast<size_t>( numJoints ) );
	outClip.jointParents.resize( static_cast<size_t>( numJoints ) );
	for( int32_t j = 0; j < numJoints && r.Ok(); ++j )
	{
		jinfo[static_cast<size_t>( j )].name = r.ReadDoomString();
		jinfo[static_cast<size_t>( j )].parent = r.ReadBEI32();
		jinfo[static_cast<size_t>( j )].animBits = r.ReadBEI32();
		jinfo[static_cast<size_t>( j )].firstComponent = r.ReadBEI32();
		outClip.jointNames[static_cast<size_t>( j )] = jinfo[static_cast<size_t>( j )].name;
		outClip.jointParents[static_cast<size_t>( j )] = jinfo[static_cast<size_t>( j )].parent;
	}

	const int32_t numBase = r.ReadBEI32();
	if( !r.Ok() || numBase != numJoints )
	{
		outErr = "bmd5anim baseFrame count mismatch";
		return false;
	}
	std::vector<JointPose> baseFrame( static_cast<size_t>( numJoints ) );
	for( int32_t j = 0; j < numJoints && r.Ok(); ++j )
	{
		Quat q;
		q.x = r.ReadF32BE();
		q.y = r.ReadF32BE();
		q.z = r.ReadF32BE();
		q.w = r.ReadF32BE();
		Vec3 t = r.ReadVec3LE();
		baseFrame[static_cast<size_t>( j )].q = CanonicalizePositiveW( q );
		baseFrame[static_cast<size_t>( j )].t = t;
	}

	const int32_t compCount = r.ReadBEI32();
	if( !r.Ok() || compCount < 0 ||
		( static_cast<uint64_t>( compCount ) + 1ull ) * 4ull > r.Remaining() ||
		static_cast<uint64_t>( numFrames ) * static_cast<uint64_t>( numJoints ) > 64ull * 1024ull * 1024ull )
	{
		outErr = "Invalid bmd5anim component count or frame pose allocation";
		return false;
	}
	// Anim.cpp writes (compCount + JOINT_FRAME_PAD(=1)) LE floats!
	std::vector<float> compFrames( static_cast<size_t>( compCount ) + 1, 0.0f );
	for( int32_t c = 0; c < compCount + 1 && r.Ok(); ++c )
	{
		compFrames[static_cast<size_t>( c )] = r.ReadF32LE();
	}
	outClip.totalDelta = r.ReadVec3LE();
	if( !r.Ok() )
	{
		outErr = "Truncated bmd5anim stream: " + sourcePath;
		return false;
	}

	outClip.framePoses.resize( static_cast<size_t>( numFrames ) * static_cast<size_t>( numJoints ) );
	for( int32_t f = 0; f < numFrames; ++f )
	{
		const size_t frameBaseComp = static_cast<size_t>( f ) * static_cast<size_t>( numComp );
		for( int32_t j = 0; j < numJoints; ++j )
		{
			JointPose p = baseFrame[static_cast<size_t>( j )];
			const int bits = jinfo[static_cast<size_t>( j )].animBits;
			if( bits != 0 )
			{
				size_t idx = frameBaseComp + static_cast<size_t>( jinfo[static_cast<size_t>( j )].firstComponent );
				auto readComp = [&]( float& target )
				{
					if( idx < compFrames.size() )
					{
						target = compFrames[idx++];
					}
				};
				if( bits & 1 )  readComp( p.t.x );
				if( bits & 2 )  readComp( p.t.y );
				if( bits & 4 )  readComp( p.t.z );
				if( bits & 8 )  readComp( p.q.x );
				if( bits & 16 ) readComp( p.q.y );
				if( bits & 32 ) readComp( p.q.z );
				p.q.w = CalcDoomQuatW( p.q.x, p.q.y, p.q.z );
				p.q = CanonicalizePositiveW( p.q );
			}
			outClip.framePoses[static_cast<size_t>( f ) * static_cast<size_t>( numJoints ) + static_cast<size_t>( j )] = p;
		}
	}

	return true;
}

bool LoadBcanimBinary( const std::vector<uint8_t>& bytes, const std::string& sourcePath, CameraAnimData& outCam, std::string& outErr )
{
	outCam = CameraAnimData{};

	static constexpr uint32_t kBcanimMagicV100 = MakeMagic( 'A', 'C', 'B', 100 );
	static constexpr uint32_t kBcanimMagicV101 = MakeMagic( 'A', 'C', 'B', 101 );
	static_assert( kBcanimMagicV100 == 0x41434264u, "BCANIM v100 magic mismatch" );
	static_assert( kBcanimMagicV101 == 0x41434265u, "BCANIM v101 magic mismatch" );
	static constexpr int32_t kBcanimMaxFrameRate = 1000;
	static constexpr int32_t kBcanimMaxFrames = 1000000;
	static constexpr uint64_t kBcanimFrameBytes = 28ull; // fov(4 BE) + q.xyz(12 BE) + t.xyz(12 LE)

	auto fail = [&]( const std::string& msg ) -> bool
	{
		outCam = CameraAnimData{};
		outErr = msg;
		return false;
	};

	BinReader r( bytes.data(), bytes.size() );
	const uint32_t magic = r.ReadBEU32();
	if( !r.Ok() )
	{
		return fail( "Truncated bcanim header: " + sourcePath );
	}

	int32_t frameRate = 0;
	int32_t numFrames = 0;
	int32_t numCuts = 0;

	if( magic == kBcanimMagicV101 )
	{
		// v101: [0..3] magic BE, [4..11] sourceTimeStamp BE, [12..19] sourceLength BE,
		//       frameRate LE, numFrames LE, numCuts LE, cuts[numCuts] LE, frames[numFrames]
		if( !r.Skip( 16 ) )
		{
			return fail( "Truncated bcanim v101 metadata: " + sourcePath );
		}
		frameRate = r.ReadLEI32();
		numFrames = r.ReadLEI32();
		numCuts = r.ReadLEI32();
		if( !r.Ok() ||
			frameRate <= 0 || frameRate > kBcanimMaxFrameRate ||
			numFrames <= 0 || numFrames > kBcanimMaxFrames ||
			numCuts < 0 || numCuts > numFrames )
		{
			return fail( "Invalid bcanim v101 header counts: " + sourcePath );
		}

		const uint64_t neededBytes = static_cast<uint64_t>( numCuts ) * 4ull +
			static_cast<uint64_t>( numFrames ) * kBcanimFrameBytes;
		if( neededBytes > static_cast<uint64_t>( r.Remaining() ) )
		{
			return fail( "Truncated bcanim v101 payload: " + sourcePath );
		}

		outCam.cuts.resize( static_cast<size_t>( numCuts ) );
		for( int32_t i = 0; i < numCuts; ++i )
		{
			const int32_t cut = r.ReadLEI32();
			if( !r.Ok() || cut < 1 || cut >= numFrames )
			{
				return fail( "Invalid bcanim v101 cut index: " + sourcePath );
			}
			if( i > 0 && cut <= outCam.cuts[static_cast<size_t>( i - 1 )] )
			{
				return fail( "Non-ascending bcanim v101 cut index: " + sourcePath );
			}
			outCam.cuts[static_cast<size_t>( i )] = cut;
		}
	}
	else if( magic == kBcanimMagicV100 )
	{
		// v100: [0..3] magic BE, frameRate LE, numCuts LE, cuts[numCuts] LE, numFrames LE, frames[numFrames]
		frameRate = r.ReadLEI32();
		numCuts = r.ReadLEI32();
		if( !r.Ok() ||
			frameRate <= 0 || frameRate > kBcanimMaxFrameRate ||
			numCuts < 0 || numCuts > kBcanimMaxFrames )
		{
			return fail( "Invalid bcanim v100 header counts: " + sourcePath );
		}

		const uint64_t cutsAndCountBytes = static_cast<uint64_t>( numCuts ) * 4ull + 4ull;
		if( cutsAndCountBytes > static_cast<uint64_t>( r.Remaining() ) )
		{
			return fail( "Truncated bcanim v100 cuts table: " + sourcePath );
		}

		outCam.cuts.resize( static_cast<size_t>( numCuts ) );
		for( int32_t i = 0; i < numCuts; ++i )
		{
			const int32_t cut = r.ReadLEI32();
			if( !r.Ok() || cut < 1 )
			{
				return fail( "Invalid bcanim v100 cut index: " + sourcePath );
			}
			if( i > 0 && cut <= outCam.cuts[static_cast<size_t>( i - 1 )] )
			{
				return fail( "Non-ascending bcanim v100 cut index: " + sourcePath );
			}
			outCam.cuts[static_cast<size_t>( i )] = cut;
		}

		numFrames = r.ReadLEI32();
		if( !r.Ok() || numFrames <= 0 || numFrames > kBcanimMaxFrames || numCuts > numFrames )
		{
			return fail( "Invalid bcanim v100 numFrames: " + sourcePath );
		}

		for( int32_t i = 0; i < numCuts; ++i )
		{
			if( outCam.cuts[static_cast<size_t>( i )] < 1 || outCam.cuts[static_cast<size_t>( i )] >= numFrames )
			{
				return fail( "Invalid bcanim v100 cut index out of range: " + sourcePath );
			}
		}

		const uint64_t framesBytes = static_cast<uint64_t>( numFrames ) * kBcanimFrameBytes;
		if( framesBytes > static_cast<uint64_t>( r.Remaining() ) )
		{
			return fail( "Truncated bcanim v100 frame payload: " + sourcePath );
		}
	}
	else
	{
		return fail( "Invalid bcanim magic in " + sourcePath );
	}

	outCam.sourcePath = sourcePath;
	outCam.name = BaseStem( sourcePath );
	outCam.frameRate = frameRate;
	outCam.frames.resize( static_cast<size_t>( numFrames ) );

	for( int32_t i = 0; i < numFrames; ++i )
	{
		const float fov = r.ReadF32BE();
		const float qx = r.ReadF32BE();
		const float qy = r.ReadF32BE();
		const float qz = r.ReadF32BE();
		const Vec3 t = r.ReadVec3LE();
		if( !r.Ok() )
		{
			return fail( "Truncated bcanim frame stream: " + sourcePath );
		}
		if( !std::isfinite( fov ) ||
			!std::isfinite( qx ) || !std::isfinite( qy ) || !std::isfinite( qz ) ||
			!std::isfinite( t.x ) || !std::isfinite( t.y ) || !std::isfinite( t.z ) )
		{
			return fail( "Non-finite float in bcanim frame " + std::to_string( i ) + ": " + sourcePath );
		}
		if( fov < 1.0f || fov > 179.0f )
		{
			return fail( "Out-of-range bcanim FOV " + std::to_string( fov ) + " at frame " + std::to_string( i ) + ": " + sourcePath );
		}

		CameraFrame& dst = outCam.frames[static_cast<size_t>( i )];
		dst.t = t;
		dst.q = CanonicalizePositiveW( { qx, qy, qz, CalcDoomQuatW( qx, qy, qz ) } );
		dst.fov = fov;
	}

	return true;
}

} // namespace gltfconv
