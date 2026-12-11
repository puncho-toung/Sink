#include "LoadDoomLegacy.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace gltfconv
{

namespace
{

// Simple Doom3/ASCII lexer handling // line comments, /* */ block comments, and "quoted strings".
class TextScanner
{
public:
	TextScanner( const uint8_t* data, size_t size )
		: m_data( reinterpret_cast<const char*>( data ) ), m_size( size ), m_pos( 0 )
	{
	}

	bool NextToken( std::string& out )
	{
		out.clear();
		SkipWhitespaceAndComments();
		if( m_pos >= m_size )
		{
			return false;
		}
		if( m_data[m_pos] == '"' )
		{
			++m_pos;
			while( m_pos < m_size && m_data[m_pos] != '"' )
			{
				if( m_data[m_pos] == '\\' && m_pos + 1 < m_size && m_data[m_pos + 1] == '"' )
				{
					out.push_back( '"' );
					m_pos += 2;
					continue;
				}
				out.push_back( m_data[m_pos++] );
			}
			if( m_pos < m_size && m_data[m_pos] == '"' )
			{
				++m_pos;
			}
			return true;
		}
		const char c = m_data[m_pos];
		if( c == '{' || c == '}' || c == '(' || c == ')' || c == '[' || c == ']' || c == ',' || c == ':' )
		{
			out.push_back( c );
			++m_pos;
			return true;
		}
		while( m_pos < m_size )
		{
			char ch = m_data[m_pos];
			if( std::isspace( static_cast<unsigned char>( ch ) ) ||
				ch == '{' || ch == '}' || ch == '(' || ch == ')' || ch == '[' || ch == ']' || ch == ',' || ch == '"' )
			{
				break;
			}
			if( ch == '/' && m_pos + 1 < m_size && ( m_data[m_pos + 1] == '/' || m_data[m_pos + 1] == '*' ) )
			{
				break;
			}
			out.push_back( ch );
			++m_pos;
		}
		return !out.empty();
	}

	bool Expect( const char* lit, std::string& err )
	{
		std::string tok;
		if( !NextToken( tok ) || tok != lit )
		{
			err = std::string( "Expected '" ) + lit + "', got '" + tok + "'";
			return false;
		}
		return true;
	}

	bool NextInt( int& out )
	{
		std::string tok;
		if( !NextToken( tok ) ) return false;
		char* end = nullptr;
		long v = std::strtol( tok.c_str(), &end, 10 );
		if( end == tok.c_str() ) return false;
		out = static_cast<int>( v );
		return true;
	}

	bool NextFloat( float& out )
	{
		std::string tok;
		if( !NextToken( tok ) ) return false;
		char* end = nullptr;
		float v = std::strtof( tok.c_str(), &end );
		if( end == tok.c_str() ) return false;
		out = v;
		return true;
	}

	bool SkipBracedBlock()
	{
		int depth = 1;
		std::string tok;
		while( depth > 0 && NextToken( tok ) )
		{
			if( tok == "{" ) ++depth;
			else if( tok == "}" ) --depth;
		}
		return depth == 0;
	}

private:
	void SkipWhitespaceAndComments()
	{
		while( m_pos < m_size )
		{
			unsigned char ch = static_cast<unsigned char>( m_data[m_pos] );
			if( std::isspace( ch ) )
			{
				++m_pos;
				continue;
			}
			if( m_data[m_pos] == '/' && m_pos + 1 < m_size )
			{
				if( m_data[m_pos + 1] == '/' )
				{
					m_pos += 2;
					while( m_pos < m_size && m_data[m_pos] != '\n' ) ++m_pos;
					continue;
				}
				if( m_data[m_pos + 1] == '*' )
				{
					m_pos += 2;
					while( m_pos + 1 < m_size && !( m_data[m_pos] == '*' && m_data[m_pos + 1] == '/' ) ) ++m_pos;
					m_pos = std::min( m_size, m_pos + 2 );
					continue;
				}
			}
			break;
		}
	}

	const char* m_data;
	size_t m_size;
	size_t m_pos;
};

void ComputeSmoothNormalsDoomCW( Surface& surf )
{
	if( surf.verts.empty() || surf.indices.empty() ) return;
	std::vector<Vec3> accum( surf.verts.size(), { 0.0f, 0.0f, 0.0f } );
	for( size_t i = 0; i + 2 < surf.indices.size(); i += 3 )
	{
		uint32_t i0 = surf.indices[i + 0];
		uint32_t i1 = surf.indices[i + 1];
		uint32_t i2 = surf.indices[i + 2];
		if( i0 >= surf.verts.size() || i1 >= surf.verts.size() || i2 >= surf.verts.size() ) continue;
		const Vec3& p0 = surf.verts[i0].xyz;
		const Vec3& p1 = surf.verts[i1].xyz;
		const Vec3& p2 = surf.verts[i2].xyz;
		// Doom triangles are CW, so (p2 - p0) x (p1 - p0) points outward.
		Vec3 n = Cross3( p2 - p0, p1 - p0 );
		accum[i0] = accum[i0] + n;
		accum[i1] = accum[i1] + n;
		accum[i2] = accum[i2] + n;
	}
	for( size_t v = 0; v < surf.verts.size(); ++v )
	{
		if( !surf.verts[v].hasNormal )
		{
			surf.verts[v].normal = Normalize3( accum[v], { 0.0f, 0.0f, 1.0f } );
			surf.verts[v].hasNormal = true;
		}
	}
}

uint16_t ReadBE16( const uint8_t* p )
{
	return ( static_cast<uint16_t>( p[0] ) << 8 ) | static_cast<uint16_t>( p[1] );
}

uint32_t ReadBE32( const uint8_t* p )
{
	return ( static_cast<uint32_t>( p[0] ) << 24 ) |
		( static_cast<uint32_t>( p[1] ) << 16 ) |
		( static_cast<uint32_t>( p[2] ) << 8 ) |
		static_cast<uint32_t>( p[3] );
}

float ReadBEF32( const uint8_t* p )
{
	uint32_t u = ReadBE32( p );
	float f = 0.0f;
	std::memcpy( &f, &u, sizeof( f ) );
	return f;
}

uint32_t ReadLE32( const uint8_t* p )
{
	return static_cast<uint32_t>( p[0] ) |
		( static_cast<uint32_t>( p[1] ) << 8 ) |
		( static_cast<uint32_t>( p[2] ) << 16 ) |
		( static_cast<uint32_t>( p[3] ) << 24 );
}

int32_t ReadLEI32( const uint8_t* p )
{
	uint32_t u = ReadLE32( p );
	int32_t s = 0;
	std::memcpy( &s, &u, sizeof( s ) );
	return s;
}

int16_t ReadLEI16( const uint8_t* p )
{
	uint16_t u = static_cast<uint16_t>( p[0] ) | ( static_cast<uint16_t>( p[1] ) << 8 );
	int16_t s = 0;
	std::memcpy( &s, &u, sizeof( s ) );
	return s;
}

float ReadLEF32( const uint8_t* p )
{
	uint32_t u = ReadLE32( p );
	float f = 0.0f;
	std::memcpy( &f, &u, sizeof( f ) );
	return f;
}

uint32_t ReadLwoVX( const uint8_t* p, size_t avail, size_t& consumed )
{
	if( avail >= 4 && p[0] == 0xFF )
	{
		consumed = 4;
		return ( static_cast<uint32_t>( p[1] ) << 16 ) |
			( static_cast<uint32_t>( p[2] ) << 8 ) |
			static_cast<uint32_t>( p[3] );
	}
	if( avail >= 2 && p[0] != 0xFF )
	{
		consumed = 2;
		return ReadBE16( p );
	}
	consumed = 0;
	return 0;
}

} // namespace

// ============================================================================
// MD5Mesh (Version 10)
// ============================================================================

bool LoadMd5MeshText( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr )
{
	outModel = ModelData{};
	outModel.sourcePath = sourcePath;

	TextScanner sc( bytes.data(), bytes.size() );
	std::string tok;
	int version = 0;
	int numJoints = 0;
	int numMeshes = 0;

	while( sc.NextToken( tok ) )
	{
		if( tok == "MD5Version" )
		{
			if( !sc.NextInt( version ) || version != 10 )
			{
				outErr = "Unsupported MD5Mesh version";
				return false;
			}
		}
		else if( tok == "commandline" )
		{
			sc.NextToken( tok );
		}
		else if( tok == "numJoints" )
		{
			sc.NextInt( numJoints );
		}
		else if( tok == "numMeshes" )
		{
			sc.NextInt( numMeshes );
		}
		else if( tok == "joints" )
		{
			if( !sc.Expect( "{", outErr ) ) return false;
			outModel.joints.resize( static_cast<size_t>( std::max( 0, numJoints ) ) );
			for( int j = 0; j < numJoints; ++j )
			{
				Joint& jnt = outModel.joints[static_cast<size_t>( j )];
				if( !sc.NextToken( jnt.name ) || !sc.NextInt( jnt.parent ) )
				{
					outErr = "Truncated MD5 joint";
					return false;
				}
				Vec3 pos;
				Vec3 qv;
				if( !sc.Expect( "(", outErr ) || !sc.NextFloat( pos.x ) || !sc.NextFloat( pos.y ) || !sc.NextFloat( pos.z ) || !sc.Expect( ")", outErr ) ||
					!sc.Expect( "(", outErr ) || !sc.NextFloat( qv.x ) || !sc.NextFloat( qv.y ) || !sc.NextFloat( qv.z ) || !sc.Expect( ")", outErr ) )
				{
					return false;
				}
				Quat wq = { qv.x, qv.y, qv.z, CalcDoomQuatW( qv.x, qv.y, qv.z ) };
				jnt.bindWorld = DoomQuatPosToJointMat( wq, pos );
				jnt.invertedBind = JointMatInvRigid( jnt.bindWorld );
			}
			if( !sc.Expect( "}", outErr ) ) return false;

			for( int j = 0; j < numJoints; ++j )
			{
				Joint& jnt = outModel.joints[static_cast<size_t>( j )];
				JointMat local = ( jnt.parent >= 0 && jnt.parent < numJoints )
					? JointMatMul( outModel.joints[static_cast<size_t>( jnt.parent )].invertedBind, jnt.bindWorld )
					: jnt.bindWorld;
				JointPose lp = JointMatToDoomPose( local );
				jnt.bindLocalQ = lp.q;
				jnt.bindLocalT = lp.t;
			}
		}
		else if( tok == "mesh" )
		{
			if( !sc.Expect( "{", outErr ) ) return false;
			Surface surf;
			struct VertRef { Vec2 uv; int startWeight = 0; int weightCount = 0; };
			struct WeightEntry { int joint = 0; float bias = 0.0f; Vec3 offset; };
			std::vector<VertRef> vrefs;
			std::vector<WeightEntry> weights;

			while( sc.NextToken( tok ) && tok != "}" )
			{
				if( tok == "shader" )
				{
					sc.NextToken( surf.material );
					if( surf.material.empty() ) surf.material = "_default";
				}
				else if( tok == "numverts" )
				{
					int n = 0;
					if( !sc.NextInt( n ) || n < 0 || static_cast<size_t>( n ) > bytes.size() / 4 + 16 )
					{
						outErr = "Invalid MD5Mesh numverts";
						return false;
					}
					vrefs.resize( static_cast<size_t>( n ) );
					for( int i = 0; i < n; ++i )
					{
						int idx = -1;
						if( !sc.Expect( "vert", outErr ) || !sc.NextInt( idx ) ||
							idx < 0 || static_cast<size_t>( idx ) >= vrefs.size() )
						{
							outErr = "Invalid MD5Mesh vert index";
							return false;
						}
						VertRef& vr = vrefs[static_cast<size_t>( idx )];
						if( !sc.Expect( "(", outErr ) || !sc.NextFloat( vr.uv.x ) || !sc.NextFloat( vr.uv.y ) || !sc.Expect( ")", outErr ) ||
							!sc.NextInt( vr.startWeight ) || !sc.NextInt( vr.weightCount ) ||
							vr.startWeight < 0 || vr.weightCount < 0 )
						{
							outErr = "Invalid MD5Mesh vert data";
							return false;
						}
					}
				}
				else if( tok == "numtris" )
				{
					int n = 0;
					if( !sc.NextInt( n ) || n < 0 || static_cast<size_t>( n ) > bytes.size() / 4 + 16 )
					{
						outErr = "Invalid MD5Mesh numtris";
						return false;
					}
					surf.indices.resize( static_cast<size_t>( n ) * 3 );
					for( int i = 0; i < n; ++i )
					{
						int tidx = -1, a = 0, b = 0, c = 0;
						if( !sc.Expect( "tri", outErr ) || !sc.NextInt( tidx ) ||
							tidx < 0 || static_cast<int64_t>( tidx ) >= n ||
							!sc.NextInt( a ) || !sc.NextInt( b ) || !sc.NextInt( c ) )
						{
							outErr = "Invalid MD5Mesh tri index";
							return false;
						}
						surf.indices[static_cast<size_t>( tidx ) * 3 + 0] = static_cast<uint32_t>( std::max( 0, a ) );
						surf.indices[static_cast<size_t>( tidx ) * 3 + 1] = static_cast<uint32_t>( std::max( 0, b ) );
						surf.indices[static_cast<size_t>( tidx ) * 3 + 2] = static_cast<uint32_t>( std::max( 0, c ) );
					}
				}
				else if( tok == "numweights" )
				{
					int n = 0;
					if( !sc.NextInt( n ) || n < 0 || static_cast<size_t>( n ) > bytes.size() / 4 + 16 )
					{
						outErr = "Invalid MD5Mesh numweights";
						return false;
					}
					weights.resize( static_cast<size_t>( n ) );
					for( int i = 0; i < n; ++i )
					{
						int widx = -1;
						if( !sc.Expect( "weight", outErr ) || !sc.NextInt( widx ) ||
							widx < 0 || static_cast<size_t>( widx ) >= weights.size() )
						{
							outErr = "Invalid MD5Mesh weight index";
							return false;
						}
						WeightEntry& we = weights[static_cast<size_t>( widx )];
						if( !sc.NextInt( we.joint ) ||
							!sc.NextFloat( we.bias ) ||
							!sc.Expect( "(", outErr ) ||
							!sc.NextFloat( we.offset.x ) ||
							!sc.NextFloat( we.offset.y ) ||
							!sc.NextFloat( we.offset.z ) ||
							!sc.Expect( ")", outErr ) )
						{
							return false;
						}
					}
				}
			}

			surf.verts.resize( vrefs.size() );
			for( size_t v = 0; v < vrefs.size(); ++v )
			{
				const VertRef& vr = vrefs[v];
				Vertex& dst = surf.verts[v];
				dst.uv = vr.uv;

				Vec3 finalPos = { 0.0f, 0.0f, 0.0f };
				std::vector<std::pair<int, float>> vw;
				if( vr.startWeight >= 0 && vr.weightCount > 0 &&
					static_cast<size_t>( vr.startWeight ) < weights.size() )
				{
					const size_t maxAvail = weights.size() - static_cast<size_t>( vr.startWeight );
					const size_t count = std::min( static_cast<size_t>( vr.weightCount ), maxAvail );
					vw.reserve( count );
					for( size_t w = 0; w < count; ++w )
					{
						const size_t wi = static_cast<size_t>( vr.startWeight ) + w;
						const WeightEntry& we = weights[wi];
						if( we.joint < 0 || we.joint >= static_cast<int>( outModel.joints.size() ) ) continue;
						Vec3 wp = TransformPointJointMat( outModel.joints[static_cast<size_t>( we.joint )].bindWorld, we.offset );
						finalPos = finalPos + wp * we.bias;

						bool merged = false;
						for( auto& cur : vw )
						{
							if( cur.first == we.joint )
							{
								cur.second += we.bias;
								merged = true;
								break;
							}
						}
						if( !merged ) vw.emplace_back( we.joint, we.bias );
					}
				}
				dst.xyz = finalPos;

				std::stable_sort( vw.begin(), vw.end(), []( const auto& a, const auto& b ) {
					return a.second > b.second;
				} );
				int used = std::min<int>( static_cast<int>( vw.size() ), 4 );
				float sum = 0.0f;
				for( int k = 0; k < used; ++k ) sum += vw[static_cast<size_t>( k )].second;
				if( sum > 0.0f )
				{
					float inv = 1.0f / sum;
					for( int k = 0; k < used; ++k )
					{
						dst.joints[k] = static_cast<uint16_t>( vw[static_cast<size_t>( k )].first );
						dst.weights[k] = vw[static_cast<size_t>( k )].second * inv;
					}
				}
				else
				{
					dst.joints[0] = 0;
					dst.weights[0] = 1.0f;
				}
			}

			ComputeSmoothNormalsDoomCW( surf );
			if( !surf.verts.empty() && !surf.indices.empty() )
			{
				outModel.surfaces.push_back( std::move( surf ) );
			}
		}
	}

	if( outModel.surfaces.empty() )
	{
		outErr = "No meshes parsed from MD5Mesh: " + sourcePath;
		return false;
	}
	outModel.RecomputeBounds();
	return true;
}

// ============================================================================
// MD5Anim (Version 10)
// ============================================================================

bool LoadMd5AnimText( const std::vector<uint8_t>& bytes, const std::string& sourcePath, const std::string& clipName, AnimClip& outClip, std::string& outErr )
{
	outClip = AnimClip{};
	outClip.name = clipName;
	outClip.sourcePath = sourcePath;

	TextScanner sc( bytes.data(), bytes.size() );
	std::string tok;
	int version = 0, numFrames = 0, numJoints = 0, frameRate = 24, numComp = 0;

	struct JointHier { std::string name; int parent = -1; int bits = 0; int firstComp = 0; };
	std::vector<JointHier> hier;
	std::vector<JointPose> baseFrame;
	std::vector<float> compData;

	while( sc.NextToken( tok ) )
	{
		if( tok == "MD5Version" )
		{
			if( !sc.NextInt( version ) || version != 10 )
			{
				outErr = "Unsupported MD5Anim version";
				return false;
			}
		}
		else if( tok == "commandline" )
		{
			sc.NextToken( tok );
		}
		else if( tok == "numFrames" ) sc.NextInt( numFrames );
		else if( tok == "numJoints" ) sc.NextInt( numJoints );
		else if( tok == "frameRate" ) sc.NextInt( frameRate );
		else if( tok == "numAnimatedComponents" ) sc.NextInt( numComp );
		else if( tok == "hierarchy" )
		{
			if( !sc.Expect( "{", outErr ) ) return false;
			hier.resize( static_cast<size_t>( std::max( 0, numJoints ) ) );
			for( int j = 0; j < numJoints; ++j )
			{
				if( !sc.NextToken( hier[static_cast<size_t>( j )].name ) ||
					!sc.NextInt( hier[static_cast<size_t>( j )].parent ) ||
					!sc.NextInt( hier[static_cast<size_t>( j )].bits ) ||
					!sc.NextInt( hier[static_cast<size_t>( j )].firstComp ) )
				{
					outErr = "Truncated MD5Anim hierarchy";
					return false;
				}
			}
			if( !sc.Expect( "}", outErr ) ) return false;
		}
		else if( tok == "bounds" )
		{
			if( !sc.Expect( "{", outErr ) || !sc.SkipBracedBlock() ) return false;
		}
		else if( tok == "baseframe" )
		{
			if( !sc.Expect( "{", outErr ) ) return false;
			baseFrame.resize( static_cast<size_t>( std::max( 0, numJoints ) ) );
			for( int j = 0; j < numJoints; ++j )
			{
				Vec3 t, qv;
				if( !sc.Expect( "(", outErr ) || !sc.NextFloat( t.x ) || !sc.NextFloat( t.y ) || !sc.NextFloat( t.z ) || !sc.Expect( ")", outErr ) ||
					!sc.Expect( "(", outErr ) || !sc.NextFloat( qv.x ) || !sc.NextFloat( qv.y ) || !sc.NextFloat( qv.z ) || !sc.Expect( ")", outErr ) )
				{
					return false;
				}
				baseFrame[static_cast<size_t>( j )].t = t;
				baseFrame[static_cast<size_t>( j )].q = CanonicalizePositiveW( { qv.x, qv.y, qv.z, CalcDoomQuatW( qv.x, qv.y, qv.z ) } );
			}
			if( !sc.Expect( "}", outErr ) ) return false;
		}
		else if( tok == "frame" )
		{
			int frameIdx = 0;
			if( !sc.NextInt( frameIdx ) || !sc.Expect( "{", outErr ) ) return false;
			if( numFrames <= 0 || numComp < 0 ||
				static_cast<uint64_t>( numFrames ) * static_cast<uint64_t>( numComp ) > std::max<uint64_t>( 65536ull, bytes.size() ) )
			{
				outErr = "Invalid MD5Anim frame/component dimensions";
				return false;
			}
			if( compData.empty() )
			{
				compData.assign( static_cast<size_t>( numFrames ) * static_cast<size_t>( numComp ), 0.0f );
			}
			for( int c = 0; c < numComp; ++c )
			{
				float val = 0.0f;
				if( !sc.NextFloat( val ) )
				{
					outErr = "Truncated MD5Anim frame data";
					return false;
				}
				if( frameIdx >= 0 && frameIdx < numFrames )
				{
					compData[static_cast<size_t>( frameIdx ) * static_cast<size_t>( numComp ) + static_cast<size_t>( c )] = val;
				}
			}
			if( !sc.Expect( "}", outErr ) ) return false;
		}
	}

	if( numFrames <= 0 || numJoints <= 0 || hier.size() != static_cast<size_t>( numJoints ) || baseFrame.size() != static_cast<size_t>( numJoints ) )
	{
		outErr = "Invalid MD5Anim structure: " + sourcePath;
		return false;
	}

	// Match Anim.cpp:448-488 totaldelta subtraction
	outClip.totalDelta = { 0.0f, 0.0f, 0.0f };
	if( numComp > 0 && compData.size() == static_cast<size_t>( numFrames ) * static_cast<size_t>( numComp ) )
	{
		const int b0 = hier[0].bits;
		const size_t rootTransBits = static_cast<size_t>( ( ( b0 & 1 ) ? 1 : 0 ) + ( ( b0 & 2 ) ? 1 : 0 ) + ( ( b0 & 4 ) ? 1 : 0 ) );
		if( hier[0].firstComp < 0 || static_cast<size_t>( hier[0].firstComp ) + rootTransBits > static_cast<size_t>( numComp ) )
		{
			outErr = "Invalid MD5Anim root component offset: " + sourcePath;
			return false;
		}
		size_t rc = static_cast<size_t>( hier[0].firstComp );
		if( b0 & 1 )
		{
			for( int f = 0; f < numFrames; ++f ) compData[static_cast<size_t>( f ) * static_cast<size_t>( numComp ) + rc] -= baseFrame[0].t.x;
			outClip.totalDelta.x = compData[static_cast<size_t>( numFrames - 1 ) * static_cast<size_t>( numComp ) + rc];
			++rc;
		}
		if( b0 & 2 )
		{
			for( int f = 0; f < numFrames; ++f ) compData[static_cast<size_t>( f ) * static_cast<size_t>( numComp ) + rc] -= baseFrame[0].t.y;
			outClip.totalDelta.y = compData[static_cast<size_t>( numFrames - 1 ) * static_cast<size_t>( numComp ) + rc];
			++rc;
		}
		if( b0 & 4 )
		{
			for( int f = 0; f < numFrames; ++f ) compData[static_cast<size_t>( f ) * static_cast<size_t>( numComp ) + rc] -= baseFrame[0].t.z;
			outClip.totalDelta.z = compData[static_cast<size_t>( numFrames - 1 ) * static_cast<size_t>( numComp ) + rc];
		}
	}
	baseFrame[0].t = { 0.0f, 0.0f, 0.0f };

	outClip.numFrames = numFrames;
	outClip.frameRate = ( frameRate > 0 ) ? frameRate : 24;
	outClip.jointNames.resize( static_cast<size_t>( numJoints ) );
	outClip.jointParents.resize( static_cast<size_t>( numJoints ) );
	for( int j = 0; j < numJoints; ++j )
	{
		outClip.jointNames[static_cast<size_t>( j )] = hier[static_cast<size_t>( j )].name;
		outClip.jointParents[static_cast<size_t>( j )] = hier[static_cast<size_t>( j )].parent;
	}

	outClip.framePoses.resize( static_cast<size_t>( numFrames ) * static_cast<size_t>( numJoints ) );
	for( int f = 0; f < numFrames; ++f )
	{
		const size_t baseOff = static_cast<size_t>( f ) * static_cast<size_t>( numComp );
		for( int j = 0; j < numJoints; ++j )
		{
			JointPose p = baseFrame[static_cast<size_t>( j )];
			const int bits = hier[static_cast<size_t>( j )].bits;
			if( bits != 0 && !compData.empty() )
			{
				size_t idx = baseOff + static_cast<size_t>( hier[static_cast<size_t>( j )].firstComp );
				auto rd = [&]( float& v ) { if( idx < compData.size() ) v = compData[idx++]; };
				if( bits & 1 ) rd( p.t.x );
				if( bits & 2 ) rd( p.t.y );
				if( bits & 4 ) rd( p.t.z );
				if( bits & 8 ) rd( p.q.x );
				if( bits & 16 ) rd( p.q.y );
				if( bits & 32 ) rd( p.q.z );
				p.q.w = CalcDoomQuatW( p.q.x, p.q.y, p.q.z );
				p.q = CanonicalizePositiveW( p.q );
			}
			outClip.framePoses[static_cast<size_t>( f ) * static_cast<size_t>( numJoints ) + static_cast<size_t>( j )] = p;
		}
	}
	return true;
}

// ============================================================================
// LWO (LWO2 & LWOB IFF)
// ============================================================================

bool LoadLwoBinary( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr )
{
	outModel = ModelData{};
	outModel.sourcePath = sourcePath;

	if( bytes.size() < 12 || std::memcmp( bytes.data(), "FORM", 4 ) != 0 )
	{
		outErr = "Not an IFF FORM LWO file";
		return false;
	}
	const bool isLwo2 = ( std::memcmp( bytes.data() + 8, "LWO2", 4 ) == 0 );
	const bool isLwob = ( std::memcmp( bytes.data() + 8, "LWOB", 4 ) == 0 );
	if( !isLwo2 && !isLwob )
	{
		outErr = "Unsupported LWO form type";
		return false;
	}

	std::vector<Vec3> points;
	std::vector<Vec2> vmapUv;
	std::vector<uint8_t> vmapHasUv;
	std::vector<std::array<uint8_t, 4>> vmapColor;
	std::vector<uint8_t> vmapHasColor;

	struct PolyRec { std::vector<uint32_t> verts; uint32_t surfIdx = 0; };
	std::vector<PolyRec> polys;
	std::vector<std::string> tags;
	// Discontinuous per-(poly, point) UV/color overrides from VMAD
	std::unordered_map<uint64_t, Vec2> vmadUv;
	std::unordered_map<uint64_t, std::array<uint8_t, 4>> vmadColor;

	auto readString0 = [&]( size_t& pos, size_t end ) -> std::string
	{
		std::string s;
		while( pos < end && bytes[pos] != 0 )
		{
			s.push_back( static_cast<char>( bytes[pos++] ) );
		}
		if( pos < end && bytes[pos] == 0 ) ++pos;
		if( ( s.size() + 1 ) & 1 )
		{
			if( pos < end ) ++pos;
		}
		return s;
	};

	// First pass: collect PNTS, TAGS/SRFS, POLS, PTAG
	size_t off = 12;
	bool parsedFirstLayer = false;
	while( off + 8 <= bytes.size() )
	{
		const char* id = reinterpret_cast<const char*>( bytes.data() + off );
		const uint32_t ckSize = ReadBE32( bytes.data() + off + 4 );
		const size_t body = off + 8;
		const size_t end = std::min( bytes.size(), body + static_cast<size_t>( ckSize ) );

		if( std::memcmp( id, "LAYR", 4 ) == 0 )
		{
			if( !points.empty() )
			{
				// Doom Model.cpp:2253 uses only the first layer
				break;
			}
			parsedFirstLayer = true;
		}
		else if( std::memcmp( id, "PNTS", 4 ) == 0 && ( !parsedFirstLayer || points.empty() ) )
		{
			for( size_t p = body; p + 12 <= end; p += 12 )
			{
				float x = ReadBEF32( bytes.data() + p + 0 );
				float y = ReadBEF32( bytes.data() + p + 4 );
				float z = ReadBEF32( bytes.data() + p + 8 );
				// Model.cpp:2266-2268: Doom uses (x, z, y) for LightWave coordinates
				points.push_back( { x, z, y } );
			}
			vmapUv.assign( points.size(), { 0.0f, 0.0f } );
			vmapHasUv.assign( points.size(), 0 );
			vmapColor.assign( points.size(), { 255, 255, 255, 255 } );
			vmapHasColor.assign( points.size(), 0 );
		}
		else if( ( std::memcmp( id, "TAGS", 4 ) == 0 && isLwo2 ) || ( std::memcmp( id, "SRFS", 4 ) == 0 && isLwob ) )
		{
			size_t p = body;
			while( p < end )
			{
				tags.push_back( readString0( p, end ) );
			}
		}
		else if( std::memcmp( id, "POLS", 4 ) == 0 )
		{
			if( isLwo2 && body + 4 <= end && std::memcmp( bytes.data() + body, "FACE", 4 ) == 0 )
			{
				size_t p = body + 4;
				while( p + 2 <= end )
				{
					uint16_t rawCount = ReadBE16( bytes.data() + p );
					p += 2;
					uint16_t nv = rawCount & 1023;
					PolyRec rec;
					rec.verts.reserve( nv );
					for( uint16_t k = 0; k < nv && p < end; ++k )
					{
						size_t c = 0;
						uint32_t v = ReadLwoVX( bytes.data() + p, end - p, c );
						if( c == 0 ) break;
						p += c;
						rec.verts.push_back( v );
					}
					if( rec.verts.size() >= 3 )
					{
						polys.push_back( std::move( rec ) );
					}
				}
			}
			else if( isLwob )
			{
				size_t p = body;
				while( p + 2 <= end )
				{
					uint16_t nv = ReadBE16( bytes.data() + p );
					p += 2;
					PolyRec rec;
					rec.verts.reserve( nv );
					for( uint16_t k = 0; k < nv && p + 2 <= end; ++k )
					{
						rec.verts.push_back( ReadBE16( bytes.data() + p ) );
						p += 2;
					}
					if( p + 2 <= end )
					{
						int16_t sidx = static_cast<int16_t>( ReadBE16( bytes.data() + p ) );
						p += 2;
						if( sidx < 0 )
						{
							// Detail polygon count follows (2 bytes; skip past it per Model_lwo.cpp:2711)
							if( p + 2 <= end )
							{
								p += 2;
							}
							rec.surfIdx = static_cast<uint32_t>( std::max( 0, -sidx - 1 ) );
						}
						else
						{
							rec.surfIdx = static_cast<uint32_t>( std::max( 0, sidx - 1 ) );
						}
					}
					if( rec.verts.size() >= 3 )
					{
						polys.push_back( std::move( rec ) );
					}
				}
			}
		}
		else if( std::memcmp( id, "PTAG", 4 ) == 0 && isLwo2 && body + 4 <= end &&
			std::memcmp( bytes.data() + body, "SURF", 4 ) == 0 )
		{
			size_t p = body + 4;
			while( p + 4 <= end )
			{
				size_t c = 0;
				uint32_t polyIdx = ReadLwoVX( bytes.data() + p, end - p, c );
				if( c == 0 || p + c >= end ) break;
				p += c;
				size_t c2 = 0;
				uint32_t sidx = ReadLwoVX( bytes.data() + p, end - p, c2 );
				if( c2 == 0 || p + c2 > end ) break;
				p += c2;
				if( polyIdx < polys.size() )
				{
					polys[polyIdx].surfIdx = sidx;
				}
			}
		}
		else if( std::memcmp( id, "VMAP", 4 ) == 0 && isLwo2 && body + 6 <= end )
		{
			const bool isTxuv = ( std::memcmp( bytes.data() + body, "TXUV", 4 ) == 0 );
			const bool isRgba = ( std::memcmp( bytes.data() + body, "RGBA", 4 ) == 0 );
			const uint16_t dim = ReadBE16( bytes.data() + body + 4 );
			size_t p = body + 6;
			( void )readString0( p, end );
			if( isTxuv && dim >= 2 )
			{
				while( p + dim * 4 <= end )
				{
					size_t c = 0;
					uint32_t v = ReadLwoVX( bytes.data() + p, end - p, c );
					if( c == 0 || p + c + dim * 4 > end ) break;
					p += c;
					float u = ReadBEF32( bytes.data() + p );
					float vt = ReadBEF32( bytes.data() + p + 4 );
					p += static_cast<size_t>( dim ) * 4;
					if( v < vmapUv.size() && !vmapHasUv[v] )
					{
						vmapUv[v] = { u, 1.0f - vt };
						vmapHasUv[v] = 1;
					}
				}
			}
			else if( isRgba && dim >= 3 )
			{
				while( p + dim * 4 <= end )
				{
					size_t c = 0;
					uint32_t v = ReadLwoVX( bytes.data() + p, end - p, c );
					if( c == 0 || p + c + dim * 4 > end ) break;
					p += c;
					std::array<uint8_t, 4> col = { 255, 255, 255, 255 };
					for( uint16_t k = 0; k < std::min<uint16_t>( dim, 4 ); ++k )
					{
						float f = ReadBEF32( bytes.data() + p + k * 4 );
						col[k] = static_cast<uint8_t>( std::max( 0.0f, std::min( 255.0f, f * 255.0f ) ) );
					}
					p += static_cast<size_t>( dim ) * 4;
					if( v < vmapColor.size() && !vmapHasColor[v] )
					{
						vmapColor[v] = col;
						vmapHasColor[v] = 1;
					}
				}
			}
		}
		else if( std::memcmp( id, "VMAD", 4 ) == 0 && isLwo2 && body + 6 <= end )
		{
			const bool isTxuv = ( std::memcmp( bytes.data() + body, "TXUV", 4 ) == 0 );
			const bool isRgba = ( std::memcmp( bytes.data() + body, "RGBA", 4 ) == 0 );
			const uint16_t dim = ReadBE16( bytes.data() + body + 4 );
			size_t p = body + 6;
			( void )readString0( p, end );
			if( isTxuv && dim >= 2 )
			{
				while( p + 4 <= end )
				{
					size_t cv = 0, cp = 0;
					uint32_t v = ReadLwoVX( bytes.data() + p, end - p, cv );
					if( cv == 0 ) break;
					p += cv;
					uint32_t poly = ReadLwoVX( bytes.data() + p, end - p, cp );
					if( cp == 0 || p + cp + dim * 4 > end ) break;
					p += cp;
					float u = ReadBEF32( bytes.data() + p );
					float vt = ReadBEF32( bytes.data() + p + 4 );
					p += static_cast<size_t>( dim ) * 4;
					uint64_t key = ( static_cast<uint64_t>( poly ) << 32 ) | static_cast<uint64_t>( v );
					vmadUv[key] = { u, 1.0f - vt };
				}
			}
			else if( isRgba && dim >= 3 )
			{
				while( p + 4 <= end )
				{
					size_t cv = 0, cp = 0;
					uint32_t v = ReadLwoVX( bytes.data() + p, end - p, cv );
					if( cv == 0 ) break;
					p += cv;
					uint32_t poly = ReadLwoVX( bytes.data() + p, end - p, cp );
					if( cp == 0 || p + cp + dim * 4 > end ) break;
					p += cp;
					std::array<uint8_t, 4> col = { 255, 255, 255, 255 };
					for( uint16_t k = 0; k < std::min<uint16_t>( dim, 4 ); ++k )
					{
						float f = ReadBEF32( bytes.data() + p + k * 4 );
						col[k] = static_cast<uint8_t>( std::max( 0.0f, std::min( 255.0f, f * 255.0f ) ) );
					}
					p += static_cast<size_t>( dim ) * 4;
					uint64_t key = ( static_cast<uint64_t>( poly ) << 32 ) | static_cast<uint64_t>( v );
					vmadColor[key] = col;
				}
			}
		}

		off = body + static_cast<size_t>( ckSize ) + ( ckSize & 1u );
	}

	if( points.empty() || polys.empty() )
	{
		outErr = "LWO contains no geometry: " + sourcePath;
		return false;
	}

	const size_t numSurfs = std::max<size_t>( 1, tags.size() );
	std::vector<Surface> surfs( numSurfs );
	for( size_t s = 0; s < numSurfs; ++s )
	{
		surfs[s].material = ( s < tags.size() && !tags[s].empty() ) ? tags[s] : "_default";
	}

	for( size_t pi = 0; pi < polys.size(); ++pi )
	{
		const PolyRec& rec = polys[pi];
		const size_t sidx = ( rec.surfIdx < surfs.size() ) ? rec.surfIdx : 0;
		Surface& surf = surfs[sidx];
		for( size_t t = 1; t + 1 < rec.verts.size(); ++t )
		{
			const uint32_t tri[3] = { rec.verts[0], rec.verts[t], rec.verts[t + 1] };
			for( int k = 0; k < 3; ++k )
			{
				uint32_t vi = tri[k];
				if( vi >= points.size() ) vi = 0;
				Vertex dv;
				dv.xyz = points[vi];
				uint64_t key = ( static_cast<uint64_t>( pi ) << 32 ) | static_cast<uint64_t>( vi );
				auto itUv = vmadUv.find( key );
				dv.uv = ( itUv != vmadUv.end() ) ? itUv->second : vmapUv[vi];
				auto itCol = vmadColor.find( key );
				if( itCol != vmadColor.end() )
				{
					std::memcpy( dv.color, itCol->second.data(), 4 );
					dv.hasColor = true;
				}
				else if( vmapHasColor[vi] )
				{
					std::memcpy( dv.color, vmapColor[vi].data(), 4 );
					dv.hasColor = true;
				}
				surf.indices.push_back( static_cast<uint32_t>( surf.verts.size() ) );
				surf.verts.push_back( dv );
			}
		}
	}

	for( Surface& s : surfs )
	{
		if( !s.verts.empty() && !s.indices.empty() )
		{
			ComputeSmoothNormalsDoomCW( s );
			outModel.surfaces.push_back( std::move( s ) );
		}
	}
	if( outModel.surfaces.empty() )
	{
		outErr = "LWO produced zero surfaces: " + sourcePath;
		return false;
	}
	outModel.RecomputeBounds();
	return true;
}

// ============================================================================
// ASE (3ds Max ASCII)
// ============================================================================

bool LoadAseText( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr )
{
	outModel = ModelData{};
	outModel.sourcePath = sourcePath;

	TextScanner sc( bytes.data(), bytes.size() );
	std::vector<std::string> materials;
	std::string tok;

	while( sc.NextToken( tok ) )
	{
		if( tok == "*MATERIAL_LIST" )
		{
			if( !sc.Expect( "{", outErr ) ) return false;
			while( sc.NextToken( tok ) && tok != "}" )
			{
				if( tok == "*MATERIAL" )
				{
					int idx = -1;
					if( !sc.NextInt( idx ) ) return false;
					if( !sc.Expect( "{", outErr ) ) return false;
					const bool validMat = ( idx >= 0 && idx < 65536 );
					if( validMat && idx >= static_cast<int>( materials.size() ) )
					{
						materials.resize( static_cast<size_t>( idx + 1 ), "_default" );
					}
					int depth = 1;
					while( depth > 0 && sc.NextToken( tok ) )
					{
						if( tok == "{" ) ++depth;
						else if( tok == "}" ) --depth;
						else if( tok == "*BITMAP" && depth >= 1 )
						{
							std::string bmp;
							sc.NextToken( bmp );
							std::string clean = CanonicalPath( bmp );
							size_t basePos = clean.find( "base/" );
							if( basePos != std::string::npos ) clean = clean.substr( basePos + 5 );
							clean = StripExtension( clean );
							if( validMat && !clean.empty() ) materials[static_cast<size_t>( idx )] = clean;
						}
					}
				}
			}
		}
		else if( tok == "*GEOMOBJECT" )
		{
			if( !sc.Expect( "{", outErr ) ) return false;
			int matRef = -1;
			std::vector<Vec3> verts;
			std::vector<Vec2> tverts;
			struct Face { int v[3] = { 0,0,0 }; int tv[3] = { 0,0,0 }; Vec3 vn[3]; bool hasN = false; };
			std::vector<Face> faces;
			bool hasTVFaces = false;

			int depth = 1;
			while( depth > 0 && sc.NextToken( tok ) )
			{
				if( tok == "{" ) { ++depth; }
				else if( tok == "}" ) { --depth; }
				else if( tok == "*MATERIAL_REF" ) { sc.NextInt( matRef ); }
				else if( tok == "*MESH_NUMVERTEX" ) { int n = 0; sc.NextInt( n ); verts.resize( static_cast<size_t>( std::min<int64_t>( std::max( 0, n ), static_cast<int64_t>( bytes.size() / 4 + 16 ) ) ) ); }
				else if( tok == "*MESH_NUMFACES" ) { int n = 0; sc.NextInt( n ); faces.resize( static_cast<size_t>( std::min<int64_t>( std::max( 0, n ), static_cast<int64_t>( bytes.size() / 4 + 16 ) ) ) ); }
				else if( tok == "*MESH_NUMTVERTEX" ) { int n = 0; sc.NextInt( n ); tverts.resize( static_cast<size_t>( std::min<int64_t>( std::max( 0, n ), static_cast<int64_t>( bytes.size() / 4 + 16 ) ) ) ); }
				else if( tok == "*MESH_NUMTVFACES" ) { int n = 0; sc.NextInt( n ); hasTVFaces = ( n > 0 ); }
				else if( tok == "*MESH_VERTEX" )
				{
					int i = 0; Vec3 p;
					if( sc.NextInt( i ) && sc.NextFloat( p.x ) && sc.NextFloat( p.y ) && sc.NextFloat( p.z ) &&
						i >= 0 && static_cast<size_t>( i ) < verts.size() )
					{
						verts[static_cast<size_t>( i )] = p;
					}
				}
				else if( tok == "*MESH_FACE" )
				{
					std::string faceIdxTok;
					if( !sc.NextToken( faceIdxTok ) ) break;
					int f = std::atoi( faceIdxTok.c_str() );
					int a = 0, b = 0, c = 0;
					for( int step = 0; step < 32 && sc.NextToken( tok ); ++step )
					{
						if( tok == "}" ) { --depth; break; }
						if( tok == "A" ) { sc.NextToken( tok ); sc.NextInt( a ); }
						else if( tok == "B" ) { sc.NextToken( tok ); sc.NextInt( b ); }
						else if( tok == "C" ) { sc.NextToken( tok ); sc.NextInt( c ); break; }
					}
					if( f >= 0 && static_cast<size_t>( f ) < faces.size() )
					{
						// Model_ase.cpp:388-396 converts 3ds Max CCW (a,b,c) -> Doom CW (a,c,b)
						faces[static_cast<size_t>( f )].v[0] = a;
						faces[static_cast<size_t>( f )].v[1] = c;
						faces[static_cast<size_t>( f )].v[2] = b;
					}
				}
				else if( tok == "*MESH_TVERT" )
				{
					int i = 0; float u = 0.0f, v = 0.0f, w = 0.0f;
					if( sc.NextInt( i ) && sc.NextFloat( u ) && sc.NextFloat( v ) && sc.NextFloat( w ) &&
						i >= 0 && static_cast<size_t>( i ) < tverts.size() )
					{
						tverts[static_cast<size_t>( i )] = { u, 1.0f - v };
					}
				}
				else if( tok == "*MESH_TFACE" )
				{
					int f = 0, a = 0, b = 0, c = 0;
					if( sc.NextInt( f ) && sc.NextInt( a ) && sc.NextInt( b ) && sc.NextInt( c ) &&
						f >= 0 && static_cast<size_t>( f ) < faces.size() )
					{
						// Match vertex winding flip (Model_ase.cpp:431-440): (a, c, b)
						faces[static_cast<size_t>( f )].tv[0] = a;
						faces[static_cast<size_t>( f )].tv[1] = c;
						faces[static_cast<size_t>( f )].tv[2] = b;
					}
				}
			}

			if( !verts.empty() && !faces.empty() )
			{
				Surface surf;
				surf.material = ( matRef >= 0 && static_cast<size_t>( matRef ) < materials.size() )
					? materials[static_cast<size_t>( matRef )] : "_default";
				for( const Face& f : faces )
				{
					for( int k = 0; k < 3; ++k )
					{
						Vertex dv;
						int vi = ( f.v[k] >= 0 && static_cast<size_t>( f.v[k] ) < verts.size() ) ? f.v[k] : 0;
						dv.xyz = verts[static_cast<size_t>( vi )];
						if( hasTVFaces && !tverts.empty() )
						{
							int ti = ( f.tv[k] >= 0 && static_cast<size_t>( f.tv[k] ) < tverts.size() ) ? f.tv[k] : 0;
							dv.uv = tverts[static_cast<size_t>( ti )];
						}
						surf.indices.push_back( static_cast<uint32_t>( surf.verts.size() ) );
						surf.verts.push_back( dv );
					}
				}
				ComputeSmoothNormalsDoomCW( surf );
				outModel.surfaces.push_back( std::move( surf ) );
			}
		}
	}

	if( outModel.surfaces.empty() )
	{
		outErr = "ASE produced zero surfaces: " + sourcePath;
		return false;
	}
	outModel.RecomputeBounds();
	return true;
}

// ============================================================================
// MA (Maya ASCII)
// ============================================================================

bool LoadMaText( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr )
{
	// Minimal Maya ASCII poly mesh extractor handling vt, uvst, ed, fc -> Maya Y-up (x, -z, y) & reversed faces
	outModel = ModelData{};
	outModel.sourcePath = sourcePath;

	std::string text( reinterpret_cast<const char*>( bytes.data() ), bytes.size() );
	std::vector<Vec3> verts;
	std::vector<Vec2> uvs;
	std::vector<std::pair<int, int>> edges;
	std::vector<std::vector<int>> faceEdgeLoops;

	// Scan commands ending with ';' while respecting // comments and "..." strings
	std::vector<std::string> cmds;
	std::string curCmd;
	bool inStr = false;
	bool inLineComment = false;
	for( size_t i = 0; i < text.size(); ++i )
	{
		const char ch = text[i];
		if( inLineComment )
		{
			if( ch == '\n' )
			{
				inLineComment = false;
				curCmd.push_back( ' ' );
			}
			continue;
		}
		if( inStr )
		{
			curCmd.push_back( ch );
			if( ch == '\\' && i + 1 < text.size() )
			{
				curCmd.push_back( text[++i] );
			}
			else if( ch == '"' )
			{
				inStr = false;
			}
			continue;
		}
		if( ch == '/' && i + 1 < text.size() && text[i + 1] == '/' )
		{
			inLineComment = true;
			++i;
			continue;
		}
		if( ch == '"' )
		{
			inStr = true;
			curCmd.push_back( ch );
			continue;
		}
		if( ch == ';' )
		{
			cmds.push_back( std::move( curCmd ) );
			curCmd.clear();
		}
		else
		{
			curCmd.push_back( ch );
		}
	}

	auto tokenizeCmd = []( const std::string& c )
	{
		std::vector<std::string> out;
		size_t i = 0;
		while( i < c.size() )
		{
			while( i < c.size() && std::isspace( static_cast<unsigned char>( c[i] ) ) ) ++i;
			if( i >= c.size() ) break;
			if( c[i] == '"' )
			{
				++i;
				std::string s;
				while( i < c.size() && c[i] != '"' )
				{
					if( c[i] == '\\' && i + 1 < c.size() )
					{
						s.push_back( c[i + 1] );
						i += 2;
					}
					else
					{
						s.push_back( c[i++] );
					}
				}
				if( i < c.size() ) ++i;
				out.push_back( std::move( s ) );
			}
			else
			{
				size_t j = i;
				while( j < c.size() && !std::isspace( static_cast<unsigned char>( c[j] ) ) ) ++j;
				out.push_back( c.substr( i, j - i ) );
				i = j;
			}
		}
		return out;
	};

	auto skipSetAttrFlags = []( const std::vector<std::string>& toks, size_t p ) -> size_t
	{
		while( p < toks.size() && toks[p][0] == '-' &&
			!std::isdigit( static_cast<unsigned char>( toks[p].size() > 1 ? toks[p][1] : 0 ) ) )
		{
			if( ( toks[p] == "-type" || toks[p] == "-s" || toks[p] == "-ch" ) && p + 1 < toks.size() )
			{
				p += 2;
			}
			else
			{
				++p;
			}
		}
		return p;
	};

	struct MaFace
	{
		std::vector<int> edgeLoop;
		std::vector<int> uvLoop;
	};
	std::vector<MaFace> faces;

	auto flushCurrentMesh = [&]( const std::string& matName )
	{
		if( verts.empty() || faces.empty() || edges.empty() )
		{
			verts.clear();
			uvs.clear();
			edges.clear();
			faces.clear();
			return;
		}
		Surface surf;
		surf.material = matName.empty() ? "_default" : matName;
		for( const MaFace& mf : faces )
		{
			std::vector<int> polyVerts;
			for( size_t k = 0; k < mf.edgeLoop.size(); ++k )
			{
				int eidx = mf.edgeLoop[k];
				bool rev = ( eidx < 0 );
				int absE = rev ? ( -eidx - 1 ) : eidx;
				if( absE >= 0 && static_cast<size_t>( absE ) < edges.size() )
				{
					polyVerts.push_back( rev ? edges[static_cast<size_t>( absE )].second : edges[static_cast<size_t>( absE )].first );
				}
			}
			for( size_t t = 1; t + 1 < polyVerts.size(); ++t )
			{
				// Swap [1] & [2] matching Model_ma.cpp:824 for Maya CCW -> Doom CW
				const size_t cornerIdx[3] = { 0, t + 1, t };
				for( int k = 0; k < 3; ++k )
				{
					Vertex dv;
					const size_t ci = cornerIdx[k];
					int vi = ( polyVerts[ci] >= 0 && static_cast<size_t>( polyVerts[ci] ) < verts.size() ) ? polyVerts[ci] : 0;
					dv.xyz = verts[static_cast<size_t>( vi )];
					if( ci < mf.uvLoop.size() )
					{
						int ui = mf.uvLoop[ci];
						if( ui >= 0 && static_cast<size_t>( ui ) < uvs.size() )
						{
							dv.uv = uvs[static_cast<size_t>( ui )];
						}
					}
					surf.indices.push_back( static_cast<uint32_t>( surf.verts.size() ) );
					surf.verts.push_back( dv );
				}
			}
		}
		ComputeSmoothNormalsDoomCW( surf );
		if( !surf.verts.empty() && !surf.indices.empty() )
		{
			outModel.surfaces.push_back( std::move( surf ) );
		}
		verts.clear();
		uvs.clear();
		edges.clear();
		faces.clear();
	};

	std::string lastMat = "_default";
	for( const std::string& cmd : cmds )
	{
		auto toks = tokenizeCmd( cmd );
		if( toks.empty() ) continue;
		if( toks[0] == "createNode" && toks.size() >= 2 && toks[1] == "mesh" )
		{
			flushCurrentMesh( lastMat );
		}
		else if( toks[0] == "setAttr" && toks.size() >= 3 )
		{
			const std::string& attr = toks[1];
			if( attr.find( ".vt[" ) == 0 )
			{
				size_t p = skipSetAttrFlags( toks, 2 );
				while( p + 2 < toks.size() )
				{
					float x = std::strtof( toks[p++].c_str(), nullptr );
					float y = std::strtof( toks[p++].c_str(), nullptr );
					float z = std::strtof( toks[p++].c_str(), nullptr );
					// Model_ma.cpp:258-260: Doom x=x, z=y, y=-z
					verts.push_back( { x, -z, y } );
				}
			}
			else if( attr.find( ".uvst[0].uvsp[" ) == 0 || attr.find( ".uvsp[" ) != std::string::npos )
			{
				size_t p = skipSetAttrFlags( toks, 2 );
				while( p + 1 < toks.size() )
				{
					float u = std::strtof( toks[p++].c_str(), nullptr );
					float v = std::strtof( toks[p++].c_str(), nullptr );
					uvs.push_back( { u, 1.0f - v } );
				}
			}
			else if( attr.find( ".ed[" ) == 0 )
			{
				size_t p = skipSetAttrFlags( toks, 2 );
				while( p + 2 < toks.size() )
				{
					int v0 = std::atoi( toks[p++].c_str() );
					int v1 = std::atoi( toks[p++].c_str() );
					++p; // smoothness flag
					edges.emplace_back( v0, v1 );
				}
			}
			else if( attr.find( ".fc[" ) == 0 )
			{
				size_t p = skipSetAttrFlags( toks, 2 );
				while( p < toks.size() )
				{
					if( toks[p] == "f" && p + 1 < toks.size() )
					{
						++p;
						int cnt = std::atoi( toks[p++].c_str() );
						MaFace mf;
						for( int k = 0; k < cnt && p < toks.size(); ++k )
						{
							mf.edgeLoop.push_back( std::atoi( toks[p++].c_str() ) );
						}
						if( mf.edgeLoop.size() >= 3 )
						{
							faces.push_back( std::move( mf ) );
						}
					}
					else if( ( toks[p] == "mu" || toks[p] == "mc" ) && p + 2 < toks.size() && !faces.empty() )
					{
						int uvSet = std::atoi( toks[p + 1].c_str() );
						int cnt = std::atoi( toks[p + 2].c_str() );
						p += 3;
						std::vector<int> uloop;
						for( int k = 0; k < cnt && p < toks.size(); ++k )
						{
							uloop.push_back( std::atoi( toks[p++].c_str() ) );
						}
						if( uvSet == 0 )
						{
							faces.back().uvLoop = std::move( uloop );
						}
					}
					else
					{
						++p;
					}
				}
			}
		}
	}
	( void )faceEdgeLoops;
	flushCurrentMesh( lastMat );

	if( outModel.surfaces.empty() )
	{
		outErr = "MA contains no parseable geometry: " + sourcePath;
		return false;
	}
	outModel.RecomputeBounds();
	return true;
}

// ============================================================================
// MD3 (Quake 3 binary, frame 0 static export)
// ============================================================================

bool LoadMd3Binary( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr )
{
	outModel = ModelData{};
	outModel.sourcePath = sourcePath;

	if( bytes.size() < 108 || std::memcmp( bytes.data(), "IDP3", 4 ) != 0 )
	{
		outErr = "Not an IDP3 MD3 file";
		return false;
	}
	const int32_t ver = ReadLEI32( bytes.data() + 4 );
	if( ver != 15 )
	{
		outErr = "Unsupported MD3 version";
		return false;
	}
	const int32_t numSurfaces = ReadLEI32( bytes.data() + 84 );
	const int32_t rawSurfOff = ReadLEI32( bytes.data() + 100 );
	if( numSurfaces <= 0 || rawSurfOff < 0 || static_cast<uint64_t>( rawSurfOff ) >= bytes.size() )
	{
		outErr = "Invalid MD3 surface directory: " + sourcePath;
		return false;
	}
	uint64_t surfOff = static_cast<uint64_t>( rawSurfOff );

	constexpr float kMd3Scale = 1.0f / 64.0f;
	for( int32_t s = 0; s < numSurfaces; ++s )
	{
		if( surfOff + 108ull > bytes.size() ) break;
		const uint8_t* sp = bytes.data() + surfOff;
		const int32_t numVerts = ReadLEI32( sp + 80 );
		const int32_t numTris = ReadLEI32( sp + 84 );
		const int32_t ofsTris = ReadLEI32( sp + 88 );
		const int32_t ofsShaders = ReadLEI32( sp + 92 );
		const int32_t ofsSt = ReadLEI32( sp + 96 );
		const int32_t ofsXyzNrm = ReadLEI32( sp + 100 );
		const int32_t ofsEnd = ReadLEI32( sp + 104 );
		if( numVerts < 0 || numTris < 0 ||
			static_cast<uint64_t>( numVerts ) > bytes.size() / 8ull + 16ull ||
			static_cast<uint64_t>( numTris ) > bytes.size() / 12ull + 16ull )
		{
			outErr = "Invalid MD3 surface vertex/triangle count: " + sourcePath;
			return false;
		}

		Surface surf;
		surf.material = "_default";
		if( ofsShaders >= 0 && surfOff + static_cast<uint64_t>( ofsShaders ) + 68ull <= bytes.size() )
		{
			const char* sname = reinterpret_cast<const char*>( sp + ofsShaders );
			std::string m( sname, strnlen( sname, 64 ) );
			if( !m.empty() ) surf.material = m;
		}

		surf.verts.resize( static_cast<size_t>( numVerts ) );
		for( int32_t v = 0; v < numVerts; ++v )
		{
			Vertex& dv = surf.verts[static_cast<size_t>( v )];
			const uint64_t uvOff = static_cast<uint64_t>( v ) * 8ull;
			if( ofsXyzNrm >= 0 && surfOff + static_cast<uint64_t>( ofsXyzNrm ) + uvOff + 8ull <= bytes.size() )
			{
				const uint8_t* vp = sp + ofsXyzNrm + uvOff;
				dv.xyz = {
					ReadLEI16( vp + 0 ) * kMd3Scale,
					ReadLEI16( vp + 2 ) * kMd3Scale,
					ReadLEI16( vp + 4 ) * kMd3Scale
				};
				// Quake 3 MD3 normal layout: low byte vp[6] = lng (polar from +Z), high byte vp[7] = lat (azimuth)
				float lng = static_cast<float>( vp[6] ) * ( 2.0f * 3.14159265359f / 255.0f );
				float lat = static_cast<float>( vp[7] ) * ( 2.0f * 3.14159265359f / 255.0f );
				dv.normal = Normalize3( {
					std::cos( lat ) * std::sin( lng ),
					std::sin( lat ) * std::sin( lng ),
					std::cos( lng )
				} );
				dv.hasNormal = true;
			}
			if( ofsSt >= 0 && surfOff + static_cast<uint64_t>( ofsSt ) + uvOff + 8ull <= bytes.size() )
			{
				const uint8_t* stp = sp + ofsSt + uvOff;
				dv.uv = { ReadLEF32( stp + 0 ), ReadLEF32( stp + 4 ) };
			}
		}

		surf.indices.resize( static_cast<size_t>( numTris ) * 3 );
		for( int32_t t = 0; t < numTris; ++t )
		{
			const uint64_t tOff = static_cast<uint64_t>( t ) * 12ull;
			if( ofsTris >= 0 && surfOff + static_cast<uint64_t>( ofsTris ) + tOff + 12ull <= bytes.size() )
			{
				const uint8_t* tp = sp + ofsTris + tOff;
				surf.indices[static_cast<size_t>( t ) * 3 + 0] = ReadLE32( tp + 0 );
				surf.indices[static_cast<size_t>( t ) * 3 + 1] = ReadLE32( tp + 4 );
				surf.indices[static_cast<size_t>( t ) * 3 + 2] = ReadLE32( tp + 8 );
			}
		}

		if( !surf.verts.empty() && !surf.indices.empty() )
		{
			outModel.surfaces.push_back( std::move( surf ) );
		}
		if( ofsEnd <= 0 || static_cast<uint64_t>( ofsEnd ) > bytes.size() - surfOff ) break;
		surfOff += static_cast<uint64_t>( ofsEnd );
	}

	if( outModel.surfaces.empty() )
	{
		outErr = "MD3 contains zero surfaces: " + sourcePath;
		return false;
	}
	outModel.RecomputeBounds();
	return true;
}

} // namespace gltfconv
