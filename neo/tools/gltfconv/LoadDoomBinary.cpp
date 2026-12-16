#include "LoadDoomBinary.h"

#include <cstring>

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
		( ver != 108 && ver != 110 && ver != 111 && ver != 112 && ver != 113 ) )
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
	r.Skip( ver >= 113 ? 13 : 9 ); // 9 booleans, then since 113 a hash of the materials' flags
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

} // namespace

bool LoadBrmStaticModel( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr )
{
	outModel = ModelData{};
	outModel.sourcePath = sourcePath;
	BinReader r( bytes.data(), bytes.size() );
	if( !ParseBrmPrefix( r, true, &outModel, outErr ) )
	{
		return false;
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

	BinReader r( bytes.data(), bytes.size() );
	if( !ParseBrmPrefix( r, false, &outModel, outErr ) )
	{
		return false;
	}

	const uint32_t md5Magic = r.ReadBEU32();
	if( !r.Ok() || md5Magic != MakeMagic( '5', 'D', 'M', 106 ) )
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

} // namespace gltfconv
