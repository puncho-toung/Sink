#include "Verifier.h"

#include "DefGraph.h"
#include "cgltf.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

namespace gltfconv
{

namespace
{

JointMat ColMajor16ToJointMat( const float m[16] )
{
	JointMat jm;
	jm.m[0] = m[0]; jm.m[1] = m[4]; jm.m[2]  = m[8];  jm.m[3]  = m[12];
	jm.m[4] = m[1]; jm.m[5] = m[5]; jm.m[6]  = m[9];  jm.m[7]  = m[13];
	jm.m[8] = m[2]; jm.m[9] = m[6]; jm.m[10] = m[10]; jm.m[11] = m[14];
	return jm;
}

JointMat BuildDoomFromGltfMatrix()
{
	// G * (x_g, y_g, z_g) = (x_g, -z_g, y_g)
	JointMat g;
	g.m[0] = 1; g.m[1] = 0;  g.m[2]  = 0; g.m[3]  = 0;
	g.m[4] = 0; g.m[5] = 0;  g.m[6]  = -1; g.m[7] = 0;
	g.m[8] = 0; g.m[9] = 1;  g.m[10] = 0; g.m[11] = 0;
	return g;
}

const cgltf_accessor* FindAttr( const cgltf_primitive* prim, cgltf_attribute_type t )
{
	for( cgltf_size i = 0; i < prim->attributes_count; ++i )
	{
		if( prim->attributes[i].type == t && prim->attributes[i].index == 0 )
		{
			return prim->attributes[i].data;
		}
	}
	return nullptr;
}

int FindNodeIndex( const cgltf_data* data, const cgltf_node* node )
{
	if( !data || !node || !data->nodes || node < data->nodes || node >= data->nodes + data->nodes_count ) return -1;
	return static_cast<int>( node - data->nodes );
}

void SampleVec3( const cgltf_animation_sampler* samp, float time, float out[3] )
{
	out[0] = out[1] = out[2] = 0.0f;
	if( !samp || !samp->input || !samp->output || samp->input->count == 0 ) return;
	const cgltf_size count = samp->input->count;
	const cgltf_size stride = ( samp->interpolation == cgltf_interpolation_type_cubic_spline ) ? 3 : 1;
	const cgltf_size vOff = ( stride == 3 ) ? 1 : 0;
	if( count == 1 )
	{
		cgltf_accessor_read_float( samp->output, vOff, out, 3 );
		return;
	}
	std::vector<float> times( count );
	cgltf_accessor_unpack_floats( samp->input, times.data(), count );
	if( time <= times[0] ) { cgltf_accessor_read_float( samp->output, vOff, out, 3 ); return; }
	if( time >= times[count - 1] ) { cgltf_accessor_read_float( samp->output, ( count - 1 ) * stride + vOff, out, 3 ); return; }
	cgltf_size idx = 0;
	for( cgltf_size i = 0; i + 1 < count; ++i )
	{
		if( time <= times[i + 1] ) { idx = i; break; }
	}
	float t0 = times[idx], t1 = times[idx + 1];
	float alpha = ( t1 > t0 ) ? std::max( 0.0f, std::min( 1.0f, ( time - t0 ) / ( t1 - t0 ) ) ) : 0.0f;
	float v0[3] = {}, v1[3] = {};
	cgltf_accessor_read_float( samp->output, idx * stride + vOff, v0, 3 );
	if( samp->interpolation == cgltf_interpolation_type_step )
	{
		std::memcpy( out, v0, 12 );
		return;
	}
	cgltf_accessor_read_float( samp->output, ( idx + 1 ) * stride + vOff, v1, 3 );
	for( int k = 0; k < 3; ++k ) out[k] = v0[k] + ( v1[k] - v0[k] ) * alpha;
}

void SampleQuat( const cgltf_animation_sampler* samp, float time, float out[4] )
{
	out[0] = out[1] = out[2] = 0.0f; out[3] = 1.0f;
	if( !samp || !samp->input || !samp->output || samp->input->count == 0 ) return;
	const cgltf_size count = samp->input->count;
	const cgltf_size stride = ( samp->interpolation == cgltf_interpolation_type_cubic_spline ) ? 3 : 1;
	const cgltf_size vOff = ( stride == 3 ) ? 1 : 0;
	auto norm4 = []( float q[4] )
	{
		float l = std::sqrt( q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3] );
		if( l > 1e-8f ) { float inv = 1.0f / l; for( int k = 0; k < 4; ++k ) q[k] *= inv; }
		else { q[0] = q[1] = q[2] = 0.0f; q[3] = 1.0f; }
	};
	if( count == 1 )
	{
		cgltf_accessor_read_float( samp->output, vOff, out, 4 );
		norm4( out );
		return;
	}
	std::vector<float> times( count );
	cgltf_accessor_unpack_floats( samp->input, times.data(), count );
	if( time <= times[0] ) { cgltf_accessor_read_float( samp->output, vOff, out, 4 ); norm4( out ); return; }
	if( time >= times[count - 1] ) { cgltf_accessor_read_float( samp->output, ( count - 1 ) * stride + vOff, out, 4 ); norm4( out ); return; }
	cgltf_size idx = 0;
	for( cgltf_size i = 0; i + 1 < count; ++i )
	{
		if( time <= times[i + 1] ) { idx = i; break; }
	}
	float t0 = times[idx], t1 = times[idx + 1];
	float alpha = ( t1 > t0 ) ? std::max( 0.0f, std::min( 1.0f, ( time - t0 ) / ( t1 - t0 ) ) ) : 0.0f;
	float q0[4] = {}, q1[4] = {};
	cgltf_accessor_read_float( samp->output, idx * stride + vOff, q0, 4 );
	if( samp->interpolation == cgltf_interpolation_type_step )
	{
		std::memcpy( out, q0, 16 );
		norm4( out );
		return;
	}
	cgltf_accessor_read_float( samp->output, ( idx + 1 ) * stride + vOff, q1, 4 );
	norm4( q0 );
	norm4( q1 );
	float d = q0[0]*q1[0] + q0[1]*q1[1] + q0[2]*q1[2] + q0[3]*q1[3];
	if( d < 0.0f ) { for( int k = 0; k < 4; ++k ) q1[k] = -q1[k]; d = -d; }
	if( d > 0.9995f )
	{
		for( int k = 0; k < 4; ++k ) out[k] = q0[k] + ( q1[k] - q0[k] ) * alpha;
		norm4( out );
		return;
	}
	float th0 = std::acos( std::min( 1.0f, d ) );
	float s0 = std::sin( th0 );
	float w0 = std::sin( ( 1.0f - alpha ) * th0 ) / s0;
	float w1 = std::sin( alpha * th0 ) / s0;
	for( int k = 0; k < 4; ++k ) out[k] = q0[k] * w0 + q1[k] * w1;
	norm4( out );
}

// Lightweight recursive JSON parser tailored for gltf_conversion_manifest.json
struct JsonParser
{
	const std::string& src;
	size_t pos = 0;
	bool depthExceeded = false;

	void SkipWs()
	{
		while( pos < src.size() && std::isspace( static_cast<unsigned char>( src[pos] ) ) ) ++pos;
	}
	bool Consume( char ch )
	{
		SkipWs();
		if( pos < src.size() && src[pos] == ch ) { ++pos; return true; }
		return false;
	}
	bool ParseString( std::string& out )
	{
		out.clear();
		if( !Consume( '"' ) ) return false;
		while( pos < src.size() )
		{
			char c = src[pos++];
			if( c == '"' ) return true;
			if( c == '\\' && pos < src.size() )
			{
				char esc = src[pos++];
				switch( esc )
				{
					case '"': out.push_back( '"' ); break;
					case '\\': out.push_back( '\\' ); break;
					case '/': out.push_back( '/' ); break;
					case 'b': out.push_back( '\b' ); break;
					case 'f': out.push_back( '\f' ); break;
					case 'n': out.push_back( '\n' ); break;
					case 'r': out.push_back( '\r' ); break;
					case 't': out.push_back( '\t' ); break;
					case 'u':
					{
						if( pos + 4 <= src.size() )
						{
							unsigned int cp = 0;
							bool okHex = true;
							for( int h = 0; h < 4; ++h )
							{
								char hx = src[pos + h];
								cp <<= 4;
								if( hx >= '0' && hx <= '9' ) cp |= static_cast<unsigned int>( hx - '0' );
								else if( hx >= 'a' && hx <= 'f' ) cp |= static_cast<unsigned int>( hx - 'a' + 10 );
								else if( hx >= 'A' && hx <= 'F' ) cp |= static_cast<unsigned int>( hx - 'A' + 10 );
								else { okHex = false; break; }
							}
							if( okHex )
							{
								pos += 4;
								out.push_back( static_cast<char>( cp < 0x80u ? cp : '?' ) );
							}
						}
						break;
					}
					default: out.push_back( esc ); break;
				}
				continue;
			}
			out.push_back( c );
		}
		return false;
	}
	bool ParseInt( int& out )
	{
		SkipWs();
		if( pos >= src.size() ) return false;
		const char* start = src.c_str() + pos;
		char* endPtr = nullptr;
		long v = std::strtol( start, &endPtr, 10 );
		if( endPtr == start ) return false;
		if( *endPtr == '.' || *endPtr == 'e' || *endPtr == 'E' ) return false;
		pos = static_cast<size_t>( endPtr - src.c_str() );
		out = static_cast<int>( v );
		return true;
	}
	bool ParseFloat( float& out )
	{
		SkipWs();
		if( pos >= src.size() ) return false;
		const char* start = src.c_str() + pos;
		char* endPtr = nullptr;
		float v = std::strtof( start, &endPtr );
		if( endPtr == start || !std::isfinite( v ) ) return false;
		pos = static_cast<size_t>( endPtr - src.c_str() );
		out = v;
		return true;
	}
	bool ParseBool( bool& out )
	{
		SkipWs();
		if( pos + 4 <= src.size() && src.compare( pos, 4, "true" ) == 0 )
		{
			pos += 4;
			out = true;
			return true;
		}
		if( pos + 5 <= src.size() && src.compare( pos, 5, "false" ) == 0 )
		{
			pos += 5;
			out = false;
			return true;
		}
		return false;
	}
	void SkipValue( int depth = 0 )
	{
		if( depth > 64 )
		{
			depthExceeded = true;
			pos = src.size();
			return;
		}
		SkipWs();
		if( pos >= src.size() ) return;
		char c = src[pos];
		if( c == '"' ) { std::string s; ParseString( s ); }
		else if( c == '{' )
		{
			++pos;
			if( Consume( '}' ) ) return;
			while( pos < src.size() )
			{
				std::string k;
				if( !ParseString( k ) ) { pos = src.size(); return; }
				Consume( ':' );
				SkipValue( depth + 1 );
				if( depthExceeded ) return;
				if( Consume( ',' ) ) continue;
				Consume( '}' );
				break;
			}
		}
		else if( c == '[' )
		{
			++pos;
			if( Consume( ']' ) ) return;
			while( pos < src.size() )
			{
				SkipValue( depth + 1 );
				if( depthExceeded ) return;
				if( Consume( ',' ) ) continue;
				Consume( ']' );
				break;
			}
		}
		else
		{
			while( pos < src.size() && src[pos] != ',' && src[pos] != '}' && src[pos] != ']' && !std::isspace( static_cast<unsigned char>( src[pos] ) ) )
			{
				++pos;
			}
		}
	}
};

struct CgltfGuard
{
	cgltf_data* data = nullptr;
	~CgltfGuard() { if( data ) cgltf_free( data ); }
};

std::string ExtractExtrasJson( const cgltf_data* data, const cgltf_extras& extras )
{
	if( !data || extras.end_offset <= extras.start_offset ) return "";
	cgltf_size exSz = 0;
	if( cgltf_copy_extras_json( data, &extras, nullptr, &exSz ) != cgltf_result_success || exSz <= 1 ) return "";
	std::string exStr( exSz, '\0' );
	if( cgltf_copy_extras_json( data, &extras, &exStr[0], &exSz ) != cgltf_result_success ) return "";
	while( !exStr.empty() && exStr.back() == '\0' ) exStr.pop_back();
	return exStr;
}

struct RbdoomCameraExtras
{
	bool found = false;
	bool hasFps = false;
	bool hasFrames = false;
	bool hasCuts = false;
	bool hasFov = false;
	int fps = 0;
	int frames = 0;
	std::vector<int> cuts;
	std::vector<float> fov;
};

bool ParseRbdoomCameraExtras( const std::string& exStr, RbdoomCameraExtras& out )
{
	out = RbdoomCameraExtras{};
	JsonParser jp{ exStr, 0, false };
	if( !jp.Consume( '{' ) ) return false;
	if( jp.Consume( '}' ) ) return true;
	while( jp.pos < exStr.size() )
	{
		std::string k;
		if( !jp.ParseString( k ) || !jp.Consume( ':' ) ) return false;
		if( k == "rbdoom_camera" )
		{
			if( !jp.Consume( '{' ) ) return false;
			out.found = true;
			if( !jp.Consume( '}' ) )
			{
				while( jp.pos < exStr.size() )
				{
					std::string ck;
					if( !jp.ParseString( ck ) || !jp.Consume( ':' ) ) return false;
					if( ck == "fps" )
					{
						if( !jp.ParseInt( out.fps ) ) return false;
						out.hasFps = true;
					}
					else if( ck == "frames" )
					{
						if( !jp.ParseInt( out.frames ) ) return false;
						out.hasFrames = true;
					}
					else if( ck == "cuts" )
					{
						if( !jp.Consume( '[' ) ) return false;
						out.hasCuts = true;
						if( !jp.Consume( ']' ) )
						{
							while( jp.pos < exStr.size() )
							{
								int cVal = 0;
								if( !jp.ParseInt( cVal ) ) return false;
								out.cuts.push_back( cVal );
								if( jp.Consume( ',' ) ) continue;
								if( !jp.Consume( ']' ) ) return false;
								break;
							}
						}
					}
					else if( ck == "fov" )
					{
						if( !jp.Consume( '[' ) ) return false;
						out.hasFov = true;
						if( !jp.Consume( ']' ) )
						{
							while( jp.pos < exStr.size() )
							{
								float fVal = 0.0f;
								if( !jp.ParseFloat( fVal ) ) return false;
								out.fov.push_back( fVal );
								if( jp.Consume( ',' ) ) continue;
								if( !jp.Consume( ']' ) ) return false;
								break;
							}
						}
					}
					else
					{
						jp.SkipValue();
						if( jp.depthExceeded ) return false;
					}
					if( jp.Consume( ',' ) ) continue;
					if( !jp.Consume( '}' ) ) return false;
					break;
				}
			}
		}
		else
		{
			jp.SkipValue();
			if( jp.depthExceeded ) return false;
		}
		if( jp.Consume( ',' ) ) continue;
		if( !jp.Consume( '}' ) ) return false;
		break;
	}
	return !jp.depthExceeded;
}

struct ManifestStaticEntry { std::string source; std::string glb; };
struct ManifestClipEntry { std::string source; std::string clip; };
struct ManifestSkinnedEntry { std::string source; std::string glb; std::vector<ManifestClipEntry> clips; };
struct ManifestLibEntry { std::string glb; std::vector<ManifestClipEntry> clips; };
struct ManifestCameraEntry { std::string source; std::string glb; bool isBinary = false; };

struct ParsedManifest
{
	std::vector<ManifestStaticEntry> statics;
	std::vector<ManifestSkinnedEntry> skinned;
	std::vector<ManifestLibEntry> libs;
	std::vector<ManifestCameraEntry> cameras;
};

bool ParseManifestJson( const std::string& json, ParsedManifest& out )
{
	JsonParser p{ json, 0, false };
	if( !p.Consume( '{' ) ) return false;
	if( p.Consume( '}' ) ) return true;
	while( p.pos < json.size() )
	{
		std::string key;
		if( !p.ParseString( key ) ) return false;
		if( !p.Consume( ':' ) ) return false;
		if( key == "staticModels" && p.Consume( '[' ) )
		{
			if( !p.Consume( ']' ) )
			{
				while( p.pos < json.size() )
				{
					ManifestStaticEntry e;
					if( p.Consume( '{' ) && !p.Consume( '}' ) )
					{
						while( p.pos < json.size() )
						{
							std::string fk;
							if( !p.ParseString( fk ) || !p.Consume( ':' ) ) return false;
							if( fk == "source" ) { if( !p.ParseString( e.source ) ) return false; }
							else if( fk == "glb" ) { if( !p.ParseString( e.glb ) ) return false; }
							else { p.SkipValue(); if( p.depthExceeded ) return false; }
							if( p.Consume( ',' ) ) continue;
							if( !p.Consume( '}' ) ) return false;
							break;
						}
					}
					if( !e.glb.empty() ) out.statics.push_back( std::move( e ) );
					if( p.Consume( ',' ) ) continue;
					if( !p.Consume( ']' ) ) return false;
					break;
				}
			}
		}
		else if( ( key == "skinnedModels" || key == "animLibs" ) && p.Consume( '[' ) )
		{
			const bool isSkinned = ( key == "skinnedModels" );
			if( !p.Consume( ']' ) )
			{
				while( p.pos < json.size() )
				{
					ManifestSkinnedEntry sk;
					if( p.Consume( '{' ) && !p.Consume( '}' ) )
					{
						while( p.pos < json.size() )
						{
							std::string fk;
							if( !p.ParseString( fk ) || !p.Consume( ':' ) ) return false;
							if( fk == "source" ) { if( !p.ParseString( sk.source ) ) return false; }
							else if( fk == "glb" ) { if( !p.ParseString( sk.glb ) ) return false; }
							else if( fk == "clips" && p.Consume( '[' ) )
							{
								if( !p.Consume( ']' ) )
								{
									while( p.pos < json.size() )
									{
										ManifestClipEntry ce;
										if( p.Consume( '{' ) && !p.Consume( '}' ) )
										{
											while( p.pos < json.size() )
											{
												std::string ck;
												if( !p.ParseString( ck ) || !p.Consume( ':' ) ) return false;
												if( ck == "source" ) { if( !p.ParseString( ce.source ) ) return false; }
												else if( ck == "clip" ) { if( !p.ParseString( ce.clip ) ) return false; }
												else { p.SkipValue(); if( p.depthExceeded ) return false; }
												if( p.Consume( ',' ) ) continue;
												if( !p.Consume( '}' ) ) return false;
												break;
											}
										}
										if( !ce.source.empty() ) sk.clips.push_back( std::move( ce ) );
										if( p.Consume( ',' ) ) continue;
										if( !p.Consume( ']' ) ) return false;
										break;
									}
								}
							}
							else { p.SkipValue(); if( p.depthExceeded ) return false; }
							if( p.Consume( ',' ) ) continue;
							if( !p.Consume( '}' ) ) return false;
							break;
						}
					}
					if( isSkinned )
					{
						if( !sk.glb.empty() ) out.skinned.push_back( std::move( sk ) );
					}
					else
					{
						if( !sk.glb.empty() ) out.libs.push_back( { sk.glb, std::move( sk.clips ) } );
					}
					if( p.Consume( ',' ) ) continue;
					p.Consume( ']' );
					break;
				}
			}
		}
		else if( key == "cameraModels" && p.Consume( '[' ) )
		{
			if( !p.Consume( ']' ) )
			{
				while( p.pos < json.size() )
				{
					ManifestCameraEntry e;
					if( p.Consume( '{' ) && !p.Consume( '}' ) )
					{
						while( p.pos < json.size() )
						{
							std::string fk;
							if( !p.ParseString( fk ) || !p.Consume( ':' ) ) return false;
							if( fk == "source" ) { if( !p.ParseString( e.source ) ) return false; }
							else if( fk == "glb" ) { if( !p.ParseString( e.glb ) ) return false; }
							else if( fk == "isBinary" ) { if( !p.ParseBool( e.isBinary ) ) return false; }
							else { p.SkipValue(); if( p.depthExceeded ) return false; }
							if( p.Consume( ',' ) ) continue;
							if( !p.Consume( '}' ) ) return false;
							break;
						}
					}
					if( !e.glb.empty() ) out.cameras.push_back( std::move( e ) );
					if( p.Consume( ',' ) ) continue;
					if( !p.Consume( ']' ) ) return false;
					break;
				}
			}
		}
		else
		{
			p.SkipValue();
			if( p.depthExceeded ) return false;
		}
		if( p.Consume( ',' ) ) continue;
		p.Consume( '}' );
		break;
	}
	return !p.depthExceeded;
}

std::string LoadGlbCgltf( const std::string& path, cgltf_data** outData )
{
	cgltf_options opts = {};
	cgltf_result res = cgltf_parse_file( &opts, path.c_str(), outData );
	if( res != cgltf_result_success ) return "cgltf_parse_file failed (" + std::to_string( res ) + ")";
	res = cgltf_load_buffers( &opts, *outData, path.c_str() );
	if( res != cgltf_result_success ) { cgltf_free( *outData ); *outData = nullptr; return "cgltf_load_buffers failed"; }
	return "";
}

} // namespace

bool VerifyGlbSchema( const std::string& glbPath, std::string& outErr )
{
	cgltf_data* data = nullptr;
	outErr = LoadGlbCgltf( glbPath, &data );
	if( !data ) return false;
	cgltf_result vres = cgltf_validate( data );
	cgltf_free( data );
	if( vres != cgltf_result_success )
	{
		outErr = "cgltf_validate failed with error " + std::to_string( static_cast<int>( vres ) );
		return false;
	}
	return true;
}

bool VerifyModelRoundTrip( const ModelData& expected, const std::string& glbPath, float boundsTol, std::string& outErr )
{
	cgltf_data* data = nullptr;
	outErr = LoadGlbCgltf( glbPath, &data );
	if( !data ) return false;

	const JointMat gMat = BuildDoomFromGltfMatrix();

	size_t expectedTris = 0;
	size_t expectedNonDegen = 0;
	std::vector<const Surface*> expectedSurfs;
	std::unordered_set<std::string> expMats;
	for( const Surface& s : expected.surfaces )
	{
		if( s.verts.empty() || s.indices.size() < 3 ) continue;
		expectedSurfs.push_back( &s );
		const size_t nTri = s.indices.size() / 3;
		expectedTris += nTri;
		for( size_t t = 0; t < nTri; ++t )
		{
			uint32_t i0 = s.indices[t * 3 + 0];
			uint32_t i1 = s.indices[t * 3 + 1];
			uint32_t i2 = s.indices[t * 3 + 2];
			if( i0 < s.verts.size() && i1 < s.verts.size() && i2 < s.verts.size() )
			{
				Vec3 c = Cross3( s.verts[i1].xyz - s.verts[i0].xyz, s.verts[i2].xyz - s.verts[i0].xyz );
				if( Len3( c ) > 1e-10f ) ++expectedNonDegen;
			}
		}
		expMats.insert( ToLowerAscii( SanitizeGltfName( s.material.empty() ? "_default" : s.material ) ) );
	}

	std::unordered_set<std::string> gotMats;
	for( cgltf_size i = 0; i < data->materials_count; ++i )
	{
		std::string nm = data->materials[i].name ? data->materials[i].name : "_default";
		gotMats.insert( ToLowerAscii( nm ) );
	}
	for( const std::string& em : expMats )
	{
		if( gotMats.find( em ) == gotMats.end() && !( em == "_default" && gotMats.empty() ) )
		{
			cgltf_free( data );
			outErr = "Missing material in GLB: " + em;
			return false;
		}
	}

	size_t gotTris = 0;
	size_t gotNonDegen = 0;
	size_t primCursor = 0;
	Bounds gotBounds;
	gotBounds.Clear();

	for( cgltf_size ni = 0; ni < data->nodes_count; ++ni )
	{
		const cgltf_node* node = &data->nodes[ni];
		if( !node->mesh ) continue;
		cgltf_float wm16[16];
		cgltf_node_transform_world( node, wm16 );
		JointMat nodeWorld = node->skin ? JointMat{} : ColMajor16ToJointMat( wm16 );
		JointMat fullXform = JointMatMul( gMat, nodeWorld );

		for( cgltf_size pi = 0; pi < node->mesh->primitives_count; ++pi )
		{
			const cgltf_primitive* prim = &node->mesh->primitives[pi];
			const cgltf_accessor* posAcc = FindAttr( prim, cgltf_attribute_type_position );
			if( !posAcc ) continue;
			const cgltf_accessor* nrmAcc = FindAttr( prim, cgltf_attribute_type_normal );
			const cgltf_accessor* uvAcc = FindAttr( prim, cgltf_attribute_type_texcoord );
			const cgltf_accessor* tanAcc = FindAttr( prim, cgltf_attribute_type_tangent );
			size_t pc = prim->indices ? prim->indices->count : posAcc->count;
			if( pc % 3 != 0 )
			{
				cgltf_free( data );
				outErr = "Primitive index/vertex count is not a multiple of 3";
				return false;
			}
			const size_t primTris = pc / 3;
			gotTris += primTris;

			for( cgltf_size v = 0; v < posAcc->count; ++v )
			{
				float gp[3] = {};
				cgltf_accessor_read_float( posAcc, v, gp, 3 );
				if( !std::isfinite( gp[0] ) || !std::isfinite( gp[1] ) || !std::isfinite( gp[2] ) )
				{
					cgltf_free( data );
					outErr = "Non-finite position vertex in GLB";
					return false;
				}
				gotBounds.AddPoint( TransformPointJointMat( fullXform, { gp[0], gp[1], gp[2] } ) );

				if( nrmAcc && v < nrmAcc->count )
				{
					float gn[3] = {};
					cgltf_accessor_read_float( nrmAcc, v, gn, 3 );
					if( !std::isfinite( gn[0] ) || !std::isfinite( gn[1] ) || !std::isfinite( gn[2] ) )
					{
						cgltf_free( data );
						outErr = "Non-finite normal vertex in GLB";
						return false;
					}
				}
				if( uvAcc && v < uvAcc->count )
				{
					float guv[2] = {};
					cgltf_accessor_read_float( uvAcc, v, guv, 2 );
					if( !std::isfinite( guv[0] ) || !std::isfinite( guv[1] ) )
					{
						cgltf_free( data );
						outErr = "Non-finite texcoord vertex in GLB";
						return false;
					}
				}
				if( tanAcc && v < tanAcc->count )
				{
					float gt[4] = {};
					cgltf_accessor_read_float( tanAcc, v, gt, 4 );
					if( !std::isfinite( gt[0] ) || !std::isfinite( gt[1] ) || !std::isfinite( gt[2] ) || !std::isfinite( gt[3] ) )
					{
						cgltf_free( data );
						outErr = "Non-finite tangent vertex in GLB";
						return false;
					}
				}
			}

			// Per-primitive material, attribute & triangle vertex round-trip checks (R3-01, R3-16)
			if( primCursor < expectedSurfs.size() )
			{
				const Surface* expSurf = expectedSurfs[primCursor];
				std::string expMat = ToLowerAscii( SanitizeGltfName( expSurf->material.empty() ? "_default" : expSurf->material ) );
				std::string gotMat = ( prim->material && prim->material->name ) ? ToLowerAscii( prim->material->name ) : "_default";
				if( expMat != gotMat )
				{
					cgltf_free( data );
					outErr = "Primitive " + std::to_string( primCursor ) + " material mismatch: expected '" + expMat + "', got '" + gotMat + "'";
					return false;
				}
				bool expAllNormals = true;
				for( const Vertex& ev : expSurf->verts )
				{
					if( !ev.hasNormal ) { expAllNormals = false; break; }
				}
				if( expAllNormals && !nrmAcc )
				{
					cgltf_free( data );
					outErr = "Primitive " + std::to_string( primCursor ) + " missing expected NORMAL attribute";
					return false;
				}
				if( !expAllNormals && nrmAcc )
				{
					cgltf_free( data );
					outErr = "Primitive " + std::to_string( primCursor ) + " emitted unexpected NORMAL attribute";
					return false;
				}
				if( primTris != expSurf->indices.size() / 3 )
				{
					cgltf_free( data );
					outErr = "Primitive " + std::to_string( primCursor ) + " triangle count mismatch";
					return false;
				}
				for( size_t t = 0; t < primTris; ++t )
				{
					const cgltf_size gi[3] = {
						prim->indices ? cgltf_accessor_read_index( prim->indices, t * 3 + 2 ) : ( t * 3 + 2 ),
						prim->indices ? cgltf_accessor_read_index( prim->indices, t * 3 + 1 ) : ( t * 3 + 1 ),
						prim->indices ? cgltf_accessor_read_index( prim->indices, t * 3 + 0 ) : ( t * 3 + 0 )
					};
					Vec3 gotP[3];
					for( int k = 0; k < 3; ++k )
					{
						float fp[3] = {};
						cgltf_accessor_read_float( posAcc, gi[k], fp, 3 );
						gotP[k] = TransformPointJointMat( fullXform, { fp[0], fp[1], fp[2] } );
						uint32_t ei = expSurf->indices[t * 3 + static_cast<size_t>( k )];
						if( ei < expSurf->verts.size() )
						{
							const Vertex& ev = expSurf->verts[ei];
							if( Len3( gotP[k] - ev.xyz ) > 1e-2f )
							{
								cgltf_free( data );
								outErr = "Vertex position mismatch at prim " + std::to_string( primCursor ) + " tri " + std::to_string( t );
								return false;
							}
							if( uvAcc && gi[k] < uvAcc->count )
							{
								float fuv[2] = {};
								cgltf_accessor_read_float( uvAcc, gi[k], fuv, 2 );
								if( std::fabs( fuv[0] - ev.uv.x ) > 1e-3f || std::fabs( fuv[1] - ev.uv.y ) > 1e-3f )
								{
									cgltf_free( data );
									outErr = "Vertex UV mismatch at prim " + std::to_string( primCursor ) + " tri " + std::to_string( t );
									return false;
								}
							}
							if( nrmAcc && ev.hasNormal && gi[k] < nrmAcc->count )
							{
								float fn[3] = {};
								cgltf_accessor_read_float( nrmAcc, gi[k], fn, 3 );
								Vec3 gn = TransformNormalJointMat( fullXform, { fn[0], fn[1], fn[2] } );
								Vec3 en = Normalize3( ev.normal );
								if( Dot3( gn, en ) < 0.99f )
								{
									cgltf_free( data );
									outErr = "Vertex normal mismatch at prim " + std::to_string( primCursor ) + " tri " + std::to_string( t );
									return false;
								}
							}
						}
					}
					if( Len3( Cross3( gotP[1] - gotP[0], gotP[2] - gotP[0] ) ) > 1e-10f )
					{
						++gotNonDegen;
					}
				}
			}
			else
			{
				for( size_t t = 0; t < primTris; ++t )
				{
					Vec3 gp[3];
					for( int k = 0; k < 3; ++k )
					{
						const cgltf_size idx = prim->indices ? cgltf_accessor_read_index( prim->indices, t * 3 + static_cast<size_t>( k ) ) : ( t * 3 + static_cast<size_t>( k ) );
						float fp[3] = {};
						cgltf_accessor_read_float( posAcc, idx, fp, 3 );
						gp[k] = { fp[0], fp[1], fp[2] };
					}
					if( Len3( Cross3( gp[1] - gp[0], gp[2] - gp[0] ) ) > 1e-10f )
					{
						++gotNonDegen;
					}
				}
			}
			++primCursor;

			if( node->skin )
			{
				const cgltf_accessor* wAcc = FindAttr( prim, cgltf_attribute_type_weights );
				const cgltf_accessor* jAcc = FindAttr( prim, cgltf_attribute_type_joints );
				if( !wAcc || !jAcc )
				{
					cgltf_free( data );
					outErr = "Skinned primitive missing JOINTS_0 or WEIGHTS_0";
					return false;
				}
				for( cgltf_size v = 0; v < wAcc->count; ++v )
				{
					float w[4] = {};
					cgltf_accessor_read_float( wAcc, v, w, 4 );
					if( w[0] < -1e-5f || w[1] < -1e-5f || w[2] < -1e-5f || w[3] < -1e-5f )
					{
						cgltf_free( data );
						outErr = "Negative skin weight encountered";
						return false;
					}
					float sum = w[0] + w[1] + w[2] + w[3];
					if( std::fabs( sum - 1.0f ) > 0.02f )
					{
						cgltf_free( data );
						outErr = "Skin weight sum off 1.0 (" + std::to_string( sum ) + ")";
						return false;
					}
					if( v < jAcc->count )
					{
						cgltf_uint ji[4] = {};
						cgltf_accessor_read_uint( jAcc, v, ji, 4 );
						for( int k = 0; k < 4; ++k )
						{
							if( ji[k] >= node->skin->joints_count )
							{
								cgltf_free( data );
								outErr = "Out-of-range JOINTS_0 index in GLB";
								return false;
							}
						}
					}
				}
			}
		}
	}

	if( gotTris != expectedTris )
	{
		cgltf_free( data );
		outErr = "Triangle count mismatch: expected " + std::to_string( expectedTris ) + ", got " + std::to_string( gotTris );
		return false;
	}

	if( expectedNonDegen > 0 && ( gotNonDegen == 0 || gotNonDegen * 2 < expectedNonDegen ) )
	{
		cgltf_free( data );
		outErr = "Degenerate triangles detected: nonDegenerate=" + std::to_string( gotNonDegen ) +
			"/" + std::to_string( expectedNonDegen );
		return false;
	}

	const Vec3 diag = expected.bounds.max - expected.bounds.min;
	const float tol = std::max( boundsTol, 1e-3f * Len3( diag ) );
	auto diffMax = []( const Vec3& a, const Vec3& b ) {
		return std::max( { std::fabs( a.x - b.x ), std::fabs( a.y - b.y ), std::fabs( a.z - b.z ) } );
	};
	if( diffMax( expected.bounds.min, gotBounds.min ) > tol || diffMax( expected.bounds.max, gotBounds.max ) > tol )
	{
		cgltf_free( data );
		outErr = "Bounds mismatch exceeding tol " + std::to_string( tol );
		return false;
	}

	if( !expected.joints.empty() )
	{
		if( data->skins_count == 0 || data->skins[0].joints_count != expected.joints.size() )
		{
			cgltf_free( data );
			outErr = "Skin joint count mismatch";
			return false;
		}
		const cgltf_skin* skin = &data->skins[0];
		std::unordered_map<const cgltf_node*, int> skinJointIdxByNode;
		for( size_t j = 0; j < expected.joints.size(); ++j )
		{
			skinJointIdxByNode[skin->joints[j]] = static_cast<int>( j );
		}
		for( size_t j = 0; j < expected.joints.size(); ++j )
		{
			const cgltf_node* jn = skin->joints[j];
			std::string gname = jn->name ? jn->name : "";
			if( ToLowerAscii( gname ) != ToLowerAscii( expected.joints[j].name ) )
			{
				cgltf_free( data );
				outErr = "Joint name mismatch at " + std::to_string( j );
				return false;
			}
			int gotParent = -1;
			if( jn->parent != nullptr )
			{
				auto pit = skinJointIdxByNode.find( jn->parent );
				if( pit != skinJointIdxByNode.end() ) gotParent = pit->second;
			}
			if( gotParent != expected.joints[j].parent )
			{
				cgltf_free( data );
				outErr = "Joint parent mismatch at " + std::to_string( j );
				return false;
			}
			cgltf_float wm16[16];
			cgltf_node_transform_world( jn, wm16 );
			JointMat wDoom = JointMatMul( gMat, ColMajor16ToJointMat( wm16 ) );
			for( int m = 0; m < 12; ++m )
			{
				if( std::fabs( wDoom.m[m] - expected.joints[j].bindWorld.m[m] ) > 2e-2f )
				{
					cgltf_free( data );
					outErr = "Joint bindWorld mismatch at joint " + std::to_string( j );
					return false;
				}
			}
			// Verify W_gltf * IBM_gltf == I
			if( skin->inverse_bind_matrices )
			{
				cgltf_float ibm16[16];
				cgltf_accessor_read_float( skin->inverse_bind_matrices, j, ibm16, 16 );
				// Note ibm_doom_rot = ibm_gltf_rot * G^-1, translation = ibm_gltf_t
				JointMat ibmG = ColMajor16ToJointMat( ibm16 );
				JointMat ibmDoom;
				// R_ibm_doom = R_ibm_gltf * G^-1; since G col0=(1,0,0), col1=(0,0,1), col2=(0,-1,0), G^-1 row/col:
				// G^-1 = [1,0,0; 0,0,1; 0,-1,0]:
				// row r of (M * G^-1): col0=M[r,0], col1=-M[r,2], col2=M[r,1]
				ibmDoom.m[0] = ibmG.m[0]; ibmDoom.m[1] = -ibmG.m[2]; ibmDoom.m[2]  = ibmG.m[1]; ibmDoom.m[3]  = ibmG.m[3];
				ibmDoom.m[4] = ibmG.m[4]; ibmDoom.m[5] = -ibmG.m[6]; ibmDoom.m[6]  = ibmG.m[5]; ibmDoom.m[7]  = ibmG.m[7];
				ibmDoom.m[8] = ibmG.m[8]; ibmDoom.m[9] = -ibmG.m[10]; ibmDoom.m[10] = ibmG.m[9]; ibmDoom.m[11] = ibmG.m[11];

				JointMat prod = JointMatMul( wDoom, ibmDoom );
				float maxErr = 0.0f;
				for( int r = 0; r < 3; ++r )
				{
					for( int c = 0; c < 4; ++c )
					{
						float target = ( r == c ) ? 1.0f : 0.0f;
						maxErr = std::max( maxErr, std::fabs( prod.m[r * 4 + c] - target ) );
					}
				}
				if( maxErr > 0.02f )
				{
					cgltf_free( data );
					outErr = "Bind matrix * IBM != I (err=" + std::to_string( maxErr ) + ") at joint " + std::to_string( j );
					return false;
				}
			}
		}
	}

	cgltf_free( data );
	return true;
}

bool VerifyAnimClipsRoundTrip( const std::vector<AnimClip>& expectedClips, const std::vector<Joint>& skeleton,
	const std::string& glbPath, bool checkAllFrames, std::string& outErr )
{
	if( expectedClips.empty() ) return true;
	cgltf_data* data = nullptr;
	outErr = LoadGlbCgltf( glbPath, &data );
	if( !data ) return false;

	const JointMat gMat = BuildDoomFromGltfMatrix();

	// Parse asset.extras rbdoom_clips metadata if present (R3-16)
	struct ExtrasClipInfo { int fps = 0; int frames = 0; };
	std::unordered_map<std::string, ExtrasClipInfo> extrasClips;
	if( data->asset.extras.end_offset > data->asset.extras.start_offset )
	{
		cgltf_size exSz = 0;
		if( cgltf_copy_extras_json( data, &data->asset.extras, nullptr, &exSz ) == cgltf_result_success && exSz > 1 )
		{
			std::string exStr( exSz, '\0' );
			if( cgltf_copy_extras_json( data, &data->asset.extras, &exStr[0], &exSz ) == cgltf_result_success )
			{
				JsonParser jp{ exStr, 0 };
				if( jp.Consume( '{' ) )
				{
					while( true )
					{
						if( jp.Consume( '}' ) ) break;
						std::string k;
						if( !jp.ParseString( k ) || !jp.Consume( ':' ) ) break;
						if( k == "rbdoom_clips" && jp.Consume( '{' ) )
						{
							while( true )
							{
								if( jp.Consume( '}' ) ) break;
								std::string cname;
								if( !jp.ParseString( cname ) || !jp.Consume( ':' ) ) break;
								ExtrasClipInfo info;
								if( jp.Consume( '{' ) )
								{
									while( true )
									{
										if( jp.Consume( '}' ) ) break;
										std::string ck;
										if( !jp.ParseString( ck ) || !jp.Consume( ':' ) ) break;
										jp.SkipWs();
										size_t numEnd = jp.pos;
										while( numEnd < exStr.size() && ( std::isdigit( static_cast<unsigned char>( exStr[numEnd] ) ) || exStr[numEnd] == '.' || exStr[numEnd] == '-' ) ) ++numEnd;
										if( ck == "fps" ) info.fps = std::atoi( exStr.substr( jp.pos, numEnd - jp.pos ).c_str() );
										else if( ck == "frames" ) info.frames = std::atoi( exStr.substr( jp.pos, numEnd - jp.pos ).c_str() );
										if( numEnd > jp.pos ) jp.pos = numEnd;
										else jp.SkipValue();
										jp.Consume( ',' );
									}
								}
								else
								{
									jp.SkipValue();
								}
								extrasClips[ToLowerAscii( cname )] = info;
								jp.Consume( ',' );
							}
						}
						else
						{
							jp.SkipValue();
						}
						jp.Consume( ',' );
					}
				}
			}
		}
	}

	std::unordered_map<std::string, int> nodeByName;
	for( cgltf_size n = 0; n < data->nodes_count; ++n )
	{
		if( data->nodes[n].name ) nodeByName[ToLowerAscii( data->nodes[n].name )] = static_cast<int>( n );
	}

	std::vector<int> nodeForSkel( skeleton.size(), -1 );
	for( size_t j = 0; j < skeleton.size(); ++j )
	{
		auto it = nodeByName.find( ToLowerAscii( skeleton[j].name ) );
		if( it != nodeByName.end() ) nodeForSkel[j] = it->second;
	}

	for( const AnimClip& clip : expectedClips )
	{
		if( clip.numFrames <= 0 ) continue;
		const cgltf_animation* foundAnim = nullptr;
		int bestOverlap = -1;
		for( cgltf_size a = 0; a < data->animations_count; ++a )
		{
			const cgltf_animation* ca = &data->animations[a];
			std::string cname = ca->name ? ca->name : "";
			if( ToLowerAscii( cname ) == ToLowerAscii( clip.name ) )
			{
				int overlap = 0;
				for( cgltf_size c = 0; c < ca->channels_count; ++c )
				{
					int nIdx = FindNodeIndex( data, ca->channels[c].target_node );
					for( int sn : nodeForSkel ) { if( sn == nIdx ) { ++overlap; break; } }
				}
				if( overlap > bestOverlap ) { bestOverlap = overlap; foundAnim = ca; }
			}
		}
		if( !foundAnim )
		{
			cgltf_free( data );
			outErr = "Animation clip missing in GLB: " + clip.name;
			return false;
		}

		if( !extrasClips.empty() )
		{
			auto exIt = extrasClips.find( ToLowerAscii( clip.name ) );
			if( exIt == extrasClips.end() )
			{
				cgltf_free( data );
				outErr = "Animation clip missing from asset.extras.rbdoom_clips: " + clip.name;
				return false;
			}
			const int expFps = std::max( 1, clip.frameRate );
			if( exIt->second.fps != expFps || exIt->second.frames != clip.numFrames )
			{
				cgltf_free( data );
				outErr = "Extras fps/frames mismatch for clip '" + clip.name + "' (got fps=" +
					std::to_string( exIt->second.fps ) + " frames=" + std::to_string( exIt->second.frames ) + ")";
				return false;
			}
		}

		const int nf = clip.numFrames;
		std::vector<int> framesToTest;
		if( checkAllFrames || nf <= 10000 )
		{
			for( int f = 0; f < nf; ++f ) framesToTest.push_back( f );
		}
		else
		{
			const int step = std::max( 1, nf / 1000 );
			for( int f = 0; f < nf; f += step ) framesToTest.push_back( f );
			if( framesToTest.back() != nf - 1 ) framesToTest.push_back( nf - 1 );
		}

		const size_t totalNodes = data->nodes_count;
		struct TRS { float t[3]; float r[4]; float s[3]; };
		std::vector<TRS> rest( totalNodes ), cur( totalNodes );
		for( size_t n = 0; n < totalNodes; ++n )
		{
			const cgltf_node& cn = data->nodes[n];
			if( cn.has_translation ) std::memcpy( rest[n].t, cn.translation, 12 );
			else rest[n].t[0] = rest[n].t[1] = rest[n].t[2] = 0.0f;
			if( cn.has_rotation ) std::memcpy( rest[n].r, cn.rotation, 16 );
			else { rest[n].r[0] = rest[n].r[1] = rest[n].r[2] = 0.0f; rest[n].r[3] = 1.0f; }
			if( cn.has_scale ) std::memcpy( rest[n].s, cn.scale, 12 );
			else rest[n].s[0] = rest[n].s[1] = rest[n].s[2] = 1.0f;
		}

		const size_t cJoints = clip.jointNames.empty() ? skeleton.size() : clip.jointNames.size();
		std::vector<int> clipIdxForSkel( skeleton.size(), -1 );
		for( size_t sj = 0; sj < skeleton.size(); ++sj )
		{
			for( size_t cj = 0; cj < clip.jointNames.size(); ++cj )
			{
				if( ToLowerAscii( skeleton[sj].name ) == ToLowerAscii( clip.jointNames[cj] ) )
				{
					clipIdxForSkel[sj] = static_cast<int>( cj );
					break;
				}
			}
			if( clipIdxForSkel[sj] < 0 && sj < cJoints && cJoints == skeleton.size() )
			{
				clipIdxForSkel[sj] = static_cast<int>( sj );
			}
		}
		const int fps = std::max( 1, clip.frameRate );

		auto sampleFramePose = [&]( int f, std::vector<JointPose>& outPoses )
		{
			cur = rest;
			float tSample = ( nf > 1 ) ? ( static_cast<float>( f ) / static_cast<float>( fps ) ) : 0.0f;
			for( cgltf_size c = 0; c < foundAnim->channels_count; ++c )
			{
				const cgltf_animation_channel& ch = foundAnim->channels[c];
				int nIdx = FindNodeIndex( data, ch.target_node );
				if( nIdx < 0 || !ch.sampler ) continue;
				if( ch.target_path == cgltf_animation_path_type_translation ) SampleVec3( ch.sampler, tSample, cur[static_cast<size_t>( nIdx )].t );
				else if( ch.target_path == cgltf_animation_path_type_rotation ) SampleQuat( ch.sampler, tSample, cur[static_cast<size_t>( nIdx )].r );
				else if( ch.target_path == cgltf_animation_path_type_scale ) SampleVec3( ch.sampler, tSample, cur[static_cast<size_t>( nIdx )].s );
			}
			outPoses.resize( skeleton.size() );
			for( size_t j = 0; j < skeleton.size(); ++j )
			{
				int nIdx = nodeForSkel[j];
				if( nIdx < 0 ) continue;
				const TRS& trs = cur[static_cast<size_t>( nIdx )];
				if( skeleton[j].parent < 0 )
				{
					JointMat gm = DoomQuatPosToJointMat( GltfQuatToDoomQuat( trs.r ), { trs.t[0], trs.t[1], trs.t[2] } );
					JointMat dm = JointMatMul( gMat, gm );
					outPoses[j] = JointMatToDoomPose( dm );
				}
				else
				{
					outPoses[j].t = { trs.t[0], trs.t[1], trs.t[2] };
					outPoses[j].q = GltfQuatToDoomQuat( trs.r );
				}
			}
		};

		for( int f : framesToTest )
		{
			std::vector<JointPose> sampled;
			sampleFramePose( f, sampled );
			for( size_t j = 0; j < skeleton.size(); ++j )
			{
				const int cj = clipIdxForSkel[j];
				if( cj < 0 || static_cast<size_t>( f ) * cJoints + static_cast<size_t>( cj ) >= clip.framePoses.size() ) continue;
				const JointPose& expP = clip.framePoses[static_cast<size_t>( f ) * cJoints + static_cast<size_t>( cj )];
				const JointPose& gotP = sampled[j];
				float tErr = Len3( expP.t - gotP.t );
				float qDot = std::fabs( expP.q.x*gotP.q.x + expP.q.y*gotP.q.y + expP.q.z*gotP.q.z + expP.q.w*gotP.q.w );
				if( tErr > 1e-2f || qDot < 0.9998f )
				{
					cgltf_free( data );
					outErr = "Pose mismatch in clip '" + clip.name + "' frame " + std::to_string( f ) +
						" joint '" + skeleton[j].name + "' (tErr=" + std::to_string( tErr ) + ", qDot=" + std::to_string( qDot ) + ")";
					return false;
				}
			}
		}

		if( nf > 1 && !skeleton.empty() )
		{
			std::vector<JointPose> f0, fLast;
			sampleFramePose( 0, f0 );
			sampleFramePose( nf - 1, fLast );
			Vec3 gotDelta = fLast[0].t - f0[0].t;
			if( Len3( gotDelta - clip.totalDelta ) > 0.05f )
			{
				cgltf_free( data );
				outErr = "Root totalDelta mismatch in clip '" + clip.name + "' (err=" + std::to_string( Len3( gotDelta - clip.totalDelta ) ) + ")";
				return false;
			}
		}
	}

	cgltf_free( data );
	return true;
}

bool VerifyCameraRoundTrip( const CameraAnimData& expected, const std::string& glbPath, std::string& outErr )
{
	if( expected.frames.empty() )
	{
		outErr = "Expected camera has zero frames";
		return false;
	}
	if( expected.frameRate <= 0 )
	{
		outErr = "Expected camera has invalid frameRate: " + std::to_string( expected.frameRate );
		return false;
	}

	CgltfGuard guard;
	outErr = LoadGlbCgltf( glbPath, &guard.data );
	if( !guard.data ) return false;

	cgltf_result vres = cgltf_validate( guard.data );
	if( vres != cgltf_result_success )
	{
		outErr = "cgltf_validate failed with error " + std::to_string( static_cast<int>( vres ) );
		return false;
	}

	const cgltf_data* data = guard.data;
	if( data->cameras_count < 1 )
	{
		outErr = "Camera GLB has no cameras";
		return false;
	}
	if( data->nodes_count < 1 || data->nodes[0].camera == nullptr )
	{
		outErr = "Camera GLB nodes[0] missing attached camera";
		return false;
	}
	if( data->animations_count < 1 )
	{
		outErr = "Camera GLB has no animations";
		return false;
	}

	const size_t nf = expected.frames.size();
	std::string exJson = ExtractExtrasJson( data, data->asset.extras );
	if( exJson.empty() )
	{
		outErr = "Camera GLB missing asset.extras JSON";
		return false;
	}
	RbdoomCameraExtras camEx;
	if( !ParseRbdoomCameraExtras( exJson, camEx ) || !camEx.found )
	{
		outErr = "Camera GLB missing or invalid asset.extras.rbdoom_camera";
		return false;
	}
	if( !camEx.hasFps || camEx.fps != expected.frameRate )
	{
		outErr = "Camera extras fps mismatch: expected " + std::to_string( expected.frameRate ) +
			", got " + std::to_string( camEx.fps );
		return false;
	}
	if( !camEx.hasFrames || camEx.frames != static_cast<int>( nf ) )
	{
		outErr = "Camera extras frames mismatch: expected " + std::to_string( nf ) +
			", got " + std::to_string( camEx.frames );
		return false;
	}
	if( !camEx.hasCuts || camEx.cuts != expected.cuts )
	{
		outErr = "Camera extras cuts mismatch (expected " + std::to_string( expected.cuts.size() ) +
			" cuts, got " + std::to_string( camEx.cuts.size() ) + ")";
		return false;
	}
	if( !camEx.hasFov || camEx.fov.size() != nf )
	{
		outErr = "Camera extras fov count mismatch: expected " + std::to_string( nf ) +
			", got " + std::to_string( camEx.fov.size() );
		return false;
	}

	const cgltf_animation& anim = data->animations[0];
	const cgltf_animation_sampler* tSampler = nullptr;
	const cgltf_animation_sampler* rSampler = nullptr;
	for( cgltf_size c = 0; c < anim.channels_count; ++c )
	{
		const cgltf_animation_channel& ch = anim.channels[c];
		if( ch.target_node != &data->nodes[0] || !ch.sampler ) continue;
		if( ch.target_path == cgltf_animation_path_type_translation ) tSampler = ch.sampler;
		else if( ch.target_path == cgltf_animation_path_type_rotation ) rSampler = ch.sampler;
	}
	if( !tSampler || !tSampler->input || !tSampler->output )
	{
		outErr = "Camera GLB animations[0] missing translation channel on nodes[0]";
		return false;
	}
	if( !rSampler || !rSampler->input || !rSampler->output )
	{
		outErr = "Camera GLB animations[0] missing rotation channel on nodes[0]";
		return false;
	}
	if( tSampler->interpolation == cgltf_interpolation_type_cubic_spline ||
		rSampler->interpolation == cgltf_interpolation_type_cubic_spline )
	{
		outErr = "Unexpected cubic_spline interpolation on camera animation";
		return false;
	}
	if( tSampler->input->type != cgltf_type_scalar || rSampler->input->type != cgltf_type_scalar ||
		tSampler->output->type != cgltf_type_vec3 || rSampler->output->type != cgltf_type_vec4 )
	{
		outErr = "Unexpected accessor types on camera animation samplers";
		return false;
	}
	if( tSampler->input->count != nf || tSampler->output->count != nf ||
		rSampler->input->count != nf || rSampler->output->count != nf )
	{
		outErr = "Camera keyframe count mismatch: expected " + std::to_string( nf ) +
			", got tIn=" + std::to_string( tSampler->input->count ) +
			" tOut=" + std::to_string( tSampler->output->count ) +
			" rIn=" + std::to_string( rSampler->input->count ) +
			" rOut=" + std::to_string( rSampler->output->count );
		return false;
	}

	std::vector<float> tTimes( nf ), rTimes( nf );
	std::vector<float> tVals( nf * 3 ), rVals( nf * 4 );
	if( cgltf_accessor_unpack_floats( tSampler->input, tTimes.data(), nf ) != nf ||
		cgltf_accessor_unpack_floats( rSampler->input, rTimes.data(), nf ) != nf ||
		cgltf_accessor_unpack_floats( tSampler->output, tVals.data(), nf * 3 ) != nf * 3 ||
		cgltf_accessor_unpack_floats( rSampler->output, rVals.data(), nf * 4 ) != nf * 4 )
	{
		outErr = "Failed to unpack camera animation accessor floats";
		return false;
	}

	const float fpsF = static_cast<float>( expected.frameRate );
	for( size_t f = 0; f < nf; ++f )
	{
		const float expTime = static_cast<float>( f ) / fpsF;
		if( !std::isfinite( tTimes[f] ) || std::fabs( tTimes[f] - expTime ) > 1e-4f ||
			!std::isfinite( rTimes[f] ) || std::fabs( rTimes[f] - expTime ) > 1e-4f )
		{
			outErr = "Camera timestamp mismatch at frame " + std::to_string( f ) +
				" (expected " + std::to_string( expTime ) + ", got t=" + std::to_string( tTimes[f] ) +
				" r=" + std::to_string( rTimes[f] ) + ")";
			return false;
		}

		const float gx = tVals[f * 3 + 0];
		const float gy = tVals[f * 3 + 1];
		const float gz = tVals[f * 3 + 2];
		if( !std::isfinite( gx ) || !std::isfinite( gy ) || !std::isfinite( gz ) )
		{
			outErr = "Non-finite camera translation at frame " + std::to_string( f );
			return false;
		}
		const Vec3 gotT = GltfToDoomVec3( { gx, gy, gz } );
		const Vec3& expT = expected.frames[f].t;
		const float maxPosErr = std::max( {
			std::fabs( gotT.x - expT.x ),
			std::fabs( gotT.y - expT.y ),
			std::fabs( gotT.z - expT.z )
		} );
		if( maxPosErr > 1e-2f )
		{
			outErr = "Camera translation mismatch at frame " + std::to_string( f ) +
				" (maxCompErr=" + std::to_string( maxPosErr ) + ")";
			return false;
		}

		const float* rg = &rVals[f * 4];
		const float rqLen = std::sqrt( rg[0] * rg[0] + rg[1] * rg[1] + rg[2] * rg[2] + rg[3] * rg[3] );
		if( !std::isfinite( rqLen ) || std::fabs( rqLen - 1.0f ) > 1e-2f )
		{
			outErr = "Non-unit camera rotation quaternion at frame " + std::to_string( f );
			return false;
		}
		const Quat gotQ = GltfCamQuatToDoomQuat( rg );
		const Quat& expQ = expected.frames[f].q;
		const double gLen = std::sqrt(
			static_cast<double>( gotQ.x ) * gotQ.x +
			static_cast<double>( gotQ.y ) * gotQ.y +
			static_cast<double>( gotQ.z ) * gotQ.z +
			static_cast<double>( gotQ.w ) * gotQ.w );
		const double eLen = std::sqrt(
			static_cast<double>( expQ.x ) * expQ.x +
			static_cast<double>( expQ.y ) * expQ.y +
			static_cast<double>( expQ.z ) * expQ.z +
			static_cast<double>( expQ.w ) * expQ.w );
		const double qDot = ( gLen > 1e-12 && eLen > 1e-12 )
			? std::fabs( (
				static_cast<double>( expQ.x ) * gotQ.x +
				static_cast<double>( expQ.y ) * gotQ.y +
				static_cast<double>( expQ.z ) * gotQ.z +
				static_cast<double>( expQ.w ) * gotQ.w ) / ( gLen * eLen ) )
			: 0.0;
		if( !std::isfinite( qDot ) || qDot < 0.999999 )
		{
			outErr = "Camera rotation mismatch at frame " + std::to_string( f ) +
				" (|dot|=" + std::to_string( qDot ) + ")";
			return false;
		}

		const float gotFov = camEx.fov[f];
		const float expFov = expected.frames[f].fov;
		if( !std::isfinite( gotFov ) || std::fabs( expFov - gotFov ) > 1e-3f )
		{
			outErr = "Camera FOV mismatch at frame " + std::to_string( f ) +
				" (expected " + std::to_string( expFov ) + ", got " + std::to_string( gotFov ) + ")";
			return false;
		}
	}

	return true;
}

bool VerifyManifestAndDefs( const std::string& manifestPath, const std::string& baseDir, const std::string& outDir,
	VerifySummary& outSummary, std::string& outErr )
{
	outSummary = VerifySummary{};

	std::vector<uint8_t> jsonBytes;
	if( !ConvVfs::ReadDiskFile( manifestPath, jsonBytes ) )
	{
		outErr = "Cannot read manifest: " + manifestPath;
		return false;
	}
	ParsedManifest man;
	if( !ParseManifestJson( std::string( reinterpret_cast<const char*>( jsonBytes.data() ), jsonBytes.size() ), man ) )
	{
		outErr = "Failed to parse manifest JSON: " + manifestPath;
		return false;
	}

	ConvVfs vfs;
	if( !vfs.MountDir( baseDir, outErr ) ) return false;

	const fs::path outRoot( outDir );

	// Cache loaded skeleton models by hash for animlib verification
	std::unordered_map<std::string, std::vector<Joint>> skelByGlb;

	for( const auto& sm : man.statics )
	{
		outSummary.filesChecked++;
		const std::string glbDisk = ( outRoot / sm.glb ).string();
		std::string verr;
		std::vector<uint8_t> srcBytes;
		ModelData expected;
		std::string ext = FileExtensionLower( sm.source );
		bool isBin = ( ext == ".blwo" || ext == ".base" || ext == ".bma" || ext == ".bobj" );
		if( !VerifyGlbSchema( glbDisk, verr ) || !vfs.ReadFile( sm.source, srcBytes ) ||
			!LoadModelFromVfsOrDisk( srcBytes, sm.source, isBin, 24, 1.0f, expected, verr ) ||
			!VerifyModelRoundTrip( expected, glbDisk, 1e-2f, verr ) )
		{
			outSummary.filesFailed++;
			outSummary.errors.push_back( sm.glb + ": " + verr );
			continue;
		}
		outSummary.filesPassed++;
	}

	for( const auto& sk : man.skinned )
	{
		outSummary.filesChecked++;
		const std::string glbDisk = ( outRoot / sk.glb ).string();
		std::string verr;
		std::vector<uint8_t> srcBytes;
		ModelData expected;
		bool isBin = EndsWithNoCase( sk.source, ".bmd5mesh" );
		if( !VerifyGlbSchema( glbDisk, verr ) || !vfs.ReadFile( sk.source, srcBytes ) ||
			!LoadModelFromVfsOrDisk( srcBytes, sk.source, isBin, 24, 1.0f, expected, verr ) ||
			!VerifyModelRoundTrip( expected, glbDisk, 1e-2f, verr ) )
		{
			outSummary.filesFailed++;
			outSummary.errors.push_back( sk.glb + ": " + verr );
			continue;
		}
		std::string sh = FormatSkelHash16( ComputeSkeletonSignature( expected.joints ) );
		skelByGlb["models/animlibs/skel_" + sh + ".glb"] = expected.joints;

		std::vector<AnimClip> clips;
		for( const auto& ce : sk.clips )
		{
			outSummary.clipsChecked++;
			std::vector<uint8_t> ab;
			AnimClip clip;
			if( !vfs.ReadFile( ce.source, ab ) || !LoadAnimFromBytes( ab, ce.source, ce.clip, clip, verr ) )
			{
				outSummary.clipsFailed++;
				outSummary.errors.push_back( sk.glb + "#" + ce.clip + ": " + verr );
				continue;
			}
			clips.push_back( std::move( clip ) );
		}
		if( !clips.empty() && !VerifyAnimClipsRoundTrip( clips, expected.joints, glbDisk, false, verr ) )
		{
			outSummary.filesFailed++;
			outSummary.clipsFailed++;
			outSummary.errors.push_back( sk.glb + " anim verify: " + verr );
			continue;
		}
		outSummary.filesPassed++;
	}

	for( const auto& lib : man.libs )
	{
		outSummary.filesChecked++;
		const std::string glbDisk = ( outRoot / lib.glb ).string();
		std::string verr;
		if( !VerifyGlbSchema( glbDisk, verr ) )
		{
			outSummary.filesFailed++;
			outSummary.errors.push_back( lib.glb + ": " + verr );
			continue;
		}
		auto skIt = skelByGlb.find( lib.glb );
		if( skIt == skelByGlb.end() )
		{
			outSummary.filesFailed++;
			outSummary.errors.push_back( lib.glb + ": skeleton reference not found" );
			continue;
		}
		std::vector<AnimClip> clips;
		for( const auto& ce : lib.clips )
		{
			outSummary.clipsChecked++;
			std::vector<uint8_t> ab;
			AnimClip clip;
			if( !vfs.ReadFile( ce.source, ab ) || !LoadAnimFromBytes( ab, ce.source, ce.clip, clip, verr ) )
			{
				outSummary.clipsFailed++;
				outSummary.errors.push_back( lib.glb + "#" + ce.clip + ": " + verr );
				continue;
			}
			clips.push_back( std::move( clip ) );
		}
		if( !clips.empty() && !VerifyAnimClipsRoundTrip( clips, skIt->second, glbDisk, false, verr ) )
		{
			outSummary.filesFailed++;
			outSummary.clipsFailed++;
			outSummary.errors.push_back( lib.glb + " anim verify: " + verr );
			continue;
		}
		outSummary.filesPassed++;
	}

	for( const auto& camEntry : man.cameras )
	{
		outSummary.filesChecked++;
		outSummary.camerasChecked++;
		const std::string glbDisk = ( outRoot / camEntry.glb ).string();
		std::string verr;
		std::vector<uint8_t> srcBytes;
		CameraAnimData expectedCam;
		if( !vfs.ReadFile( camEntry.source, srcBytes ) )
		{
			outSummary.filesFailed++;
			outSummary.camerasFailed++;
			outSummary.errors.push_back( camEntry.glb + ": failed reading source camera from VFS: " + camEntry.source );
			continue;
		}
		if( !LoadCameraFromBytes( srcBytes, camEntry.source, camEntry.isBinary, expectedCam, verr ) ||
			!VerifyCameraRoundTrip( expectedCam, glbDisk, verr ) )
		{
			outSummary.filesFailed++;
			outSummary.camerasFailed++;
			outSummary.errors.push_back( camEntry.glb + ": " + verr );
			continue;
		}
		outSummary.filesPassed++;
	}

	// Stage 3b: Verify all shadowed .def references resolve to existing GLBs & clips
	struct GlbVerifyInfo
	{
		bool exists = false;
		size_t camerasCount = 0;
		size_t animsCount = 0;
		std::unordered_set<std::string> clipNames;
	};
	std::unordered_map<std::string, GlbVerifyInfo> glbInfoCache;
	auto getGlbInfo = [&]( const std::string& glbRel ) -> const GlbVerifyInfo&
	{
		auto it = glbInfoCache.find( glbRel );
		if( it != glbInfoCache.end() )
		{
			return it->second;
		}
		GlbVerifyInfo info;
		std::vector<uint8_t> bytes;
		const fs::path p = outRoot / glbRel;
		std::error_code fsec;
		bool loadedBytes = false;
		if( fs::exists( p, fsec ) && !fsec )
		{
			loadedBytes = ConvVfs::ReadDiskFile( p.string(), bytes );
		}
		else if( vfs.Exists( glbRel ) )
		{
			loadedBytes = vfs.ReadFile( glbRel, bytes );
		}
		if( loadedBytes && !bytes.empty() )
		{
			cgltf_options opts = {};
			cgltf_data* d = nullptr;
			if( cgltf_parse( &opts, bytes.data(), bytes.size(), &d ) == cgltf_result_success && d )
			{
				info.exists = true;
				info.camerasCount = static_cast<size_t>( d->cameras_count );
				info.animsCount = static_cast<size_t>( d->animations_count );
				for( cgltf_size a = 0; a < d->animations_count; ++a )
				{
					if( d->animations[a].name )
					{
						info.clipNames.insert( ToLowerAscii( d->animations[a].name ) );
					}
				}
				cgltf_free( d );
			}
		}
		return glbInfoCache.emplace( glbRel, std::move( info ) ).first->second;
	};

	auto clipExistsInInfo = []( const GlbVerifyInfo& info, const std::string& clipName ) -> bool
	{
		if( !info.exists ) return false;
		if( clipName.empty() ) return true;
		if( info.clipNames.find( ToLowerAscii( clipName ) ) != info.clipNames.end() )
		{
			return true;
		}
		bool allDigits = true;
		for( unsigned char c : clipName )
		{
			if( !std::isdigit( c ) )
			{
				allDigits = false;
				break;
			}
		}
		if( allDigits )
		{
			errno = 0;
			char* end = nullptr;
			const unsigned long long idx = std::strtoull( clipName.c_str(), &end, 10 );
			if( errno != ERANGE && end != clipName.c_str() && *end == '\0' && idx < info.animsCount )
			{
				return true;
			}
		}
		return false;
	};

	const fs::path defDir = outRoot / "def";
	std::error_code ec;
	if( fs::exists( defDir, ec ) )
	{
		for( fs::recursive_directory_iterator it( defDir, ec ); !ec && it != fs::recursive_directory_iterator(); ++it )
		{
			if( !it->is_regular_file( ec ) || !EndsWithNoCase( it->path().string(), ".def" ) ) continue;
			outSummary.defsChecked++;
			std::vector<uint8_t> db;
			if( !ConvVfs::ReadDiskFile( it->path().string(), db ) ) continue;
			std::string text( reinterpret_cast<const char*>( db.data() ), db.size() );
			const std::vector<DefTok> toks = TokenizeDef( text );

			auto isPunct = []( const DefTok& t, const char* s ) -> bool
			{
				return !t.quoted && t.val == s;
			};
			auto isKeyword = []( const DefTok& t, const char* lowerKw ) -> bool
			{
				return !t.quoted && ToLowerAscii( t.val ) == lowerKw;
			};
			auto skipBraces = [&]( size_t openIdx ) -> size_t
			{
				int depth = 1;
				size_t idx = openIdx + 1;
				while( idx < toks.size() && depth > 0 )
				{
					if( !toks[idx].quoted )
					{
						if( toks[idx].val == "{" ) ++depth;
						else if( toks[idx].val == "}" ) --depth;
					}
					++idx;
				}
				return idx;
			};
			const std::string defFileName = it->path().filename().string();
			auto checkGeneralGlbRef = [&]( const std::string& rawVal )
			{
				const std::string valTrim = TrimAscii( rawVal );
				const std::string valLower = ToLowerAscii( valTrim );
				const size_t hashPos = valLower.find( ".glb#" );
				if( hashPos != std::string::npos )
				{
					const std::string glbRel = CanonicalPath( valTrim.substr( 0, hashPos + 4 ) );
					const std::string clip = TrimAscii( valTrim.substr( hashPos + 5 ) );
					if( glbRel.empty() || !clipExistsInInfo( getGlbInfo( glbRel ), clip ) )
					{
						outSummary.defRefsMissing++;
						outSummary.errors.push_back( defFileName + ": missing ref " + rawVal );
					}
				}
				else if( EndsWithNoCase( valTrim, ".glb" ) && valTrim.find_first_of( "/\\" ) != std::string::npos )
				{
					const std::string glbRel = CanonicalPath( valTrim );
					if( glbRel.empty() || !getGlbInfo( glbRel ).exists )
					{
						outSummary.defRefsMissing++;
						outSummary.errors.push_back( defFileName + ": missing mesh " + rawVal );
					}
				}
			};
			auto checkCameraGlbRef = [&]( const std::string& rawVal ) -> bool
			{
				const std::string valTrim = TrimAscii( rawVal );
				const std::string valLower = ToLowerAscii( valTrim );
				const size_t hashPos = valLower.find( ".glb#" );
				if( hashPos != std::string::npos )
				{
					const std::string glbRel = CanonicalPath( valTrim.substr( 0, hashPos + 4 ) );
					const std::string clip = TrimAscii( valTrim.substr( hashPos + 5 ) );
					const GlbVerifyInfo& info = getGlbInfo( glbRel );
					if( glbRel.empty() || !info.exists || info.camerasCount == 0 || !clipExistsInInfo( info, clip ) )
					{
						outSummary.defRefsMissing++;
						outSummary.errors.push_back( defFileName + ": missing or invalid camera " + rawVal );
					}
					return true;
				}
				if( EndsWithNoCase( valTrim, ".glb" ) )
				{
					const std::string glbRel = CanonicalPath( valTrim );
					const GlbVerifyInfo& info = getGlbInfo( glbRel );
					if( glbRel.empty() || !info.exists || info.camerasCount == 0 )
					{
						outSummary.defRefsMissing++;
						outSummary.errors.push_back( defFileName + ": missing or invalid camera " + rawVal );
					}
					return true;
				}
				return false;
			};

			size_t ti = 0;
			while( ti < toks.size() )
			{
				if( isPunct( toks[ti], "{" ) )
				{
					const size_t bodyEnd = skipBraces( ti );
					const size_t bodyClose = ( bodyEnd > ti + 1 && isPunct( toks[bodyEnd - 1], "}" ) ) ? ( bodyEnd - 1 ) : bodyEnd;
					for( size_t b = ti + 1; b < bodyClose; ++b )
					{
						if( toks[b].quoted ) checkGeneralGlbRef( toks[b].val );
					}
					ti = bodyEnd;
					continue;
				}

				const bool isEntityDef = isKeyword( toks[ti], "entitydef" );
				// Consume <declType> and <declName> so entityDefs named model/sound/skin/material/export are never misclassified
				size_t cur = ti + 1;
				if( cur < toks.size() && !isPunct( toks[cur], "{" ) )
				{
					++cur;
				}
				while( cur < toks.size() && !isPunct( toks[cur], "{" ) &&
					!isKeyword( toks[cur], "model" ) &&
					!isKeyword( toks[cur], "entitydef" ) )
				{
					++cur;
				}
				if( cur >= toks.size() ) break;
				if( !isPunct( toks[cur], "{" ) )
				{
					ti = cur;
					continue;
				}

				const size_t bodyEnd = skipBraces( cur );
				const size_t bodyClose = ( bodyEnd > cur + 1 && isPunct( toks[bodyEnd - 1], "}" ) ) ? ( bodyEnd - 1 ) : bodyEnd;
				if( isEntityDef )
				{
					size_t b = cur + 1;
					while( b < bodyClose )
					{
						if( isPunct( toks[b], "{" ) )
						{
							const size_t subEnd = skipBraces( b );
							const size_t subClose = ( subEnd > b + 1 && isPunct( toks[subEnd - 1], "}" ) ) ? ( subEnd - 1 ) : subEnd;
							for( size_t s = b + 1; s < subClose; ++s )
							{
								if( toks[s].quoted ) checkGeneralGlbRef( toks[s].val );
							}
							b = subEnd;
							continue;
						}
						if( b + 1 < bodyClose && toks[b].quoted &&
							!isPunct( toks[b + 1], "{" ) && !isPunct( toks[b + 1], "}" ) )
						{
							const std::string keyLower = ToLowerAscii( TrimAscii( toks[b].val ) );
							const bool isCamKey = ( keyLower == "anim" ||
								keyLower.compare( 0, 5, "anim " ) == 0 ||
								keyLower.compare( 0, 5, "anim." ) == 0 );
							if( isCamKey )
							{
								if( !checkCameraGlbRef( toks[b + 1].val ) && toks[b + 1].quoted )
								{
									checkGeneralGlbRef( toks[b + 1].val );
								}
							}
							else if( toks[b + 1].quoted )
							{
								checkGeneralGlbRef( toks[b + 1].val );
							}
							b += 2;
							continue;
						}
						if( toks[b].quoted )
						{
							checkGeneralGlbRef( toks[b].val );
						}
						++b;
					}
				}
				else
				{
					for( size_t b = cur + 1; b < bodyClose; ++b )
					{
						if( toks[b].quoted )
						{
							checkGeneralGlbRef( toks[b].val );
						}
					}
				}
				ti = bodyEnd;
			}
		}
	}

	// Stage 3c: Verify all shadowed binary .preload manifests in outRoot
	{
		std::error_code pec;
		if( fs::exists( outRoot, pec ) && !pec )
		{
			for( fs::recursive_directory_iterator it( outRoot, fs::directory_options::skip_permission_denied, pec );
				 !pec && it != fs::recursive_directory_iterator(); )
			{
				std::error_code entryEc;
				if( it->is_regular_file( entryEc ) && !entryEc && EndsWithNoCase( it->path().string(), ".preload" ) )
				{
					outSummary.preloadsChecked++;
					const std::string relPreload = fs::relative( it->path(), outRoot, entryEc ).generic_string();
					const std::string label = ( !entryEc && !relPreload.empty() ) ? relPreload : it->path().filename().string();

					std::vector<uint8_t> bytes;
					if( !ConvVfs::ReadDiskFile( it->path().string(), bytes ) || bytes.size() < 8 )
					{
						outSummary.preloadErrors++;
						outSummary.errors.push_back( label + ": unreadable or truncated .preload file" );
					}
					else
					{
						size_t pos = 0;
						auto readBEI32 = [&]( int32_t& out ) -> bool
						{
							if( pos + 4 > bytes.size() ) return false;
							const uint32_t u = ( static_cast<uint32_t>( bytes[pos] ) << 24 ) |
								( static_cast<uint32_t>( bytes[pos + 1] ) << 16 ) |
								( static_cast<uint32_t>( bytes[pos + 2] ) << 8 ) |
								static_cast<uint32_t>( bytes[pos + 3] );
							pos += 4;
							std::memcpy( &out, &u, sizeof( out ) );
							return true;
						};
						auto readDoomStr = [&]( std::string& out ) -> bool
						{
							if( pos + 4 > bytes.size() ) return false;
							const uint32_t u = static_cast<uint32_t>( bytes[pos] ) |
								( static_cast<uint32_t>( bytes[pos + 1] ) << 8 ) |
								( static_cast<uint32_t>( bytes[pos + 2] ) << 16 ) |
								( static_cast<uint32_t>( bytes[pos + 3] ) << 24 );
							pos += 4;
							int32_t len = 0;
							std::memcpy( &len, &u, sizeof( len ) );
							if( len < 0 || pos + static_cast<size_t>( len ) > bytes.size() ) return false;
							out.assign( reinterpret_cast<const char*>( bytes.data() + pos ), static_cast<size_t>( len ) );
							pos += static_cast<size_t>( len );
							return true;
						};

						int32_t numEntries = 0;
						std::string manifestName;
						bool parseOk = readBEI32( numEntries ) &&
							numEntries >= 0 &&
							numEntries <= 1000000 &&
							readDoomStr( manifestName ) &&
							static_cast<size_t>( numEntries ) <= ( bytes.size() - pos ) / 24u;

						for( int32_t ei = 0; parseOk && ei < numEntries; ++ei )
						{
							int32_t resType = 0;
							std::string entryName;
							if( !readBEI32( resType ) || !readDoomStr( entryName ) || pos + 16 > bytes.size() )
							{
								parseOk = false;
								break;
							}
							pos += 16;

							if( resType == 1 && EndsWithNoCase( entryName, ".glb" ) )
							{
								const std::string canon = CanonicalPath( entryName );
								std::error_code fsec;
								if( canon.empty() || ( !fs::exists( outRoot / canon, fsec ) && !vfs.Exists( canon ) ) )
								{
									outSummary.preloadErrors++;
									outSummary.errors.push_back( label + ": missing preloaded model " + entryName );
								}
							}
						}

						if( !parseOk || pos != bytes.size() )
						{
							outSummary.preloadErrors++;
							outSummary.errors.push_back( label + ": invalid or truncated .preload structure (pos=" +
								std::to_string( pos ) + ", size=" + std::to_string( bytes.size() ) + ")" );
						}
					}
				}
				std::error_code stepEc;
				it.increment( stepEc );
				if( stepEc ) break;
			}
		}
	}

	return outSummary.filesFailed == 0 && outSummary.clipsFailed == 0 && outSummary.camerasFailed == 0 &&
		outSummary.defRefsMissing == 0 && outSummary.preloadErrors == 0;
}

bool InspectGltfFile( const std::string& gltfPath, std::string& outErr )
{
	CgltfGuard guard;
	outErr = LoadGlbCgltf( gltfPath, &guard.data );
	if( !guard.data ) return false;
	cgltf_data* data = guard.data;

	cgltf_result vres = cgltf_validate( data );
	std::cout << "File: " << gltfPath << "\n";
	std::cout << "  cgltf_validate: " << ( vres == cgltf_result_success ? "PASS" : "FAIL" )
		<< " (code=" << static_cast<int>( vres ) << ")\n";
	std::cout << "  meshes=" << data->meshes_count << " materials=" << data->materials_count
		<< " nodes=" << data->nodes_count << " skins=" << data->skins_count
		<< " cameras=" << data->cameras_count
		<< " animations=" << data->animations_count << "\n";

	for( cgltf_size m = 0; m < data->materials_count; ++m )
	{
		std::cout << "  material[" << m << "]: " << ( data->materials[m].name ? data->materials[m].name : "<unnamed>" ) << "\n";
	}
	if( data->skins_count > 0 )
	{
		std::cout << "  skin[0] joints=" << data->skins[0].joints_count << "\n";
	}
	for( cgltf_size c = 0; c < data->cameras_count; ++c )
	{
		const cgltf_camera& cam = data->cameras[c];
		std::cout << "  camera[" << c << "]: " << ( cam.name ? cam.name : "<unnamed>" );
		if( cam.type == cgltf_camera_type_perspective )
		{
			const auto& p = cam.data.perspective;
			std::cout << " perspective yfov=" << p.yfov;
			if( p.has_aspect_ratio ) std::cout << " aspect=" << p.aspect_ratio;
			std::cout << " znear=" << p.znear;
			if( p.has_zfar ) std::cout << " zfar=" << p.zfar;
		}
		else if( cam.type == cgltf_camera_type_orthographic )
		{
			const auto& o = cam.data.orthographic;
			std::cout << " orthographic xmag=" << o.xmag << " ymag=" << o.ymag
				<< " znear=" << o.znear << " zfar=" << o.zfar;
		}
		std::cout << "\n";
	}
	std::string exJson = ExtractExtrasJson( data, data->asset.extras );
	if( !exJson.empty() )
	{
		RbdoomCameraExtras camEx;
		if( ParseRbdoomCameraExtras( exJson, camEx ) && camEx.found )
		{
			std::cout << "  rbdoom_camera: fps=" << camEx.fps
				<< " frames=" << camEx.frames
				<< " cuts=" << camEx.cuts.size()
				<< " fovSamples=" << camEx.fov.size();
			if( !camEx.fov.empty() )
			{
				auto mm = std::minmax_element( camEx.fov.begin(), camEx.fov.end() );
				std::cout << " fovRange=[" << *mm.first << "," << *mm.second << "]";
			}
			std::cout << "\n";
		}
	}
	for( cgltf_size a = 0; a < data->animations_count; ++a )
	{
		const cgltf_animation* ca = &data->animations[a];
		float maxT = 0.0f;
		for( cgltf_size c = 0; c < ca->channels_count; ++c )
		{
			const cgltf_accessor* in = ca->channels[c].sampler ? ca->channels[c].sampler->input : nullptr;
			if( in && in->count > 0 )
			{
				float t = 0.0f;
				cgltf_accessor_read_float( in, in->count - 1, &t, 1 );
				maxT = std::max( maxT, t );
			}
		}
		std::cout << "  anim[" << a << "]: " << ( ca->name ? ca->name : "<unnamed>" )
			<< " channels=" << ca->channels_count << " duration=" << maxT << "s\n";
	}

	return vres == cgltf_result_success;
}

} // namespace gltfconv
