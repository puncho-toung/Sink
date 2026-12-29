#include "DefGraph.h"

#include "GltfWriter.h"
#include "LoadDoomBinary.h"
#include "LoadDoomLegacy.h"
#include "LoadObjFbx.h"
#include "Verifier.h"
#include "cgltf.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_set>

namespace fs = std::filesystem;

namespace gltfconv
{

namespace
{

bool IsDefPunct( const DefTok& t, const char* s )
{
	return !t.quoted && t.val == s;
}

bool IsDefKeyword( const DefTok& t, const char* lowerKw )
{
	return !t.quoted && ToLowerAscii( t.val ) == lowerKw;
}

size_t SkipBraces( const std::vector<DefTok>& toks, size_t openBraceIdx )
{
	int depth = 1;
	size_t idx = openBraceIdx + 1;
	while( idx < toks.size() && depth > 0 )
	{
		if( !toks[idx].quoted )
		{
			if( toks[idx].val == "{" ) ++depth;
			else if( toks[idx].val == "}" ) --depth;
		}
		++idx;
	}
	return idx; // points one past closing '}'
}

void SkipOptionalBrackets( const std::vector<DefTok>& toks, size_t& idx )
{
	if( idx < toks.size() && IsDefPunct( toks[idx], "[" ) )
	{
		int depth = 1;
		++idx;
		while( idx < toks.size() && depth > 0 )
		{
			if( !toks[idx].quoted )
			{
				if( toks[idx].val == "[" ) ++depth;
				else if( toks[idx].val == "]" ) --depth;
			}
			++idx;
		}
	}
}

bool IsExistingVfsCameraOnlyGlb( const ConvVfs& vfs, const std::string& glbVpath )
{
	std::vector<uint8_t> bytes;
	if( !vfs.ReadFile( glbVpath, bytes ) || bytes.empty() )
	{
		return false;
	}
	cgltf_options opts = {};
	cgltf_data* data = nullptr;
	if( cgltf_parse( &opts, bytes.data(), bytes.size(), &data ) != cgltf_result_success || !data )
	{
		return false;
	}
	const bool isCamOnly = ( data->cameras_count > 0 && data->meshes_count == 0 );
	cgltf_free( data );
	return isCamOnly;
}

bool IsLegacyMeshExt( const std::string& path )
{
	std::string ext = FileExtensionLower( path );
	return ext == ".md5mesh" || ext == ".bmd5mesh";
}

bool IsLegacyAnimExt( const std::string& path )
{
	if( EndsWithNoCase( path, ".g2.bmd5anim" ) )
	{
		return false;
	}
	std::string ext = FileExtensionLower( path );
	return ext == ".md5anim" || ext == ".bmd5anim";
}

bool IsConvertibleStaticExt( const std::string& path )
{
	std::string ext = FileExtensionLower( path );
	return ext == ".lwo" || ext == ".blwo" ||
		ext == ".ase" || ext == ".base" ||
		ext == ".ma" || ext == ".bma" ||
		ext == ".obj" || ext == ".bobj" ||
		ext == ".bflt" ||
		ext == ".md3" || ext == ".fbx";
}

// Normalizes e.g. "generated/rendermodels/models/foo/bar.blwo" -> "models/foo/bar"
// or "models/foo/bar.md5mesh" -> "models/foo/bar"
std::string CanonicalAssetKey( const std::string& vpath )
{
	std::string c = CanonicalPath( vpath );
	if( c.compare( 0, 23, "generated/rendermodels/" ) == 0 )
	{
		c = c.substr( 23 );
	}
	else if( c.compare( 0, 15, "generated/anim/" ) == 0 )
	{
		c = c.substr( 15 );
	}
	return StripExtension( c );
}

std::string FilenameStem( const std::string& path )
{
	std::string c = StripExtension( CanonicalPath( path ) );
	size_t sl = c.find_last_of( '/' );
	return ( sl == std::string::npos ) ? c : c.substr( sl + 1 );
}

std::string UniqueClipNameInSet( const std::string& animPath, std::unordered_set<std::string>& usedNames )
{
	std::string base = FilenameStem( animPath );
	if( base.empty() ) base = "anim";
	// Prefix digit-only clip names so foo.glb#<name> is never misparsed as a numeric clip index (R3-23)
	if( std::all_of( base.begin(), base.end(), []( unsigned char c ) { return std::isdigit( c ) != 0; } ) )
	{
		base = "clip_" + base;
	}
	if( usedNames.insert( ToLowerAscii( base ) ).second )
	{
		return base;
	}
	// Try parentDir_stem
	std::string c = StripExtension( CanonicalPath( animPath ) );
	size_t sl = c.find_last_of( '/' );
	if( sl != std::string::npos && sl > 0 )
	{
		size_t sl2 = c.find_last_of( '/', sl - 1 );
		std::string par = ( sl2 == std::string::npos ) ? c.substr( 0, sl ) : c.substr( sl2 + 1, sl - sl2 - 1 );
		std::string cand = par + "_" + base;
		if( usedNames.insert( ToLowerAscii( cand ) ).second )
		{
			return cand;
		}
		base = cand;
	}
	for( int k = 2; ; ++k )
	{
		std::string cand = base + "_" + std::to_string( k );
		if( usedNames.insert( ToLowerAscii( cand ) ).second )
		{
			return cand;
		}
	}
}

void ParseDefFileDecls( DefFileRecord& rec )
{
	auto toks = TokenizeDef( rec.originalText );
	size_t i = 0;
	while( i < toks.size() )
	{
		if( IsDefKeyword( toks[i], "model" ) && i + 1 < toks.size() )
		{
			DefModelDecl md;
			md.defFile = rec.vpath;
			md.name = toks[i + 1].val;
			size_t cur = i + 2;
			if( cur + 1 < toks.size() && IsDefPunct( toks[cur], ":" ) )
			{
				md.inheritName = toks[cur + 1].val;
				cur += 2;
			}
			while( cur < toks.size() && !IsDefPunct( toks[cur], "{" ) ) ++cur;
			if( cur >= toks.size() ) break;

			size_t bodyEnd = SkipBraces( toks, cur );
			size_t b = cur + 1;
			while( b + 1 < bodyEnd )
			{
				if( IsDefPunct( toks[b], "{" ) )
				{
					b = SkipBraces( toks, b );
					continue;
				}
				if( IsDefKeyword( toks[b], "inherit" ) && b + 1 < bodyEnd - 1 )
				{
					md.inheritName = toks[b + 1].val;
					b += 2;
				}
				else if( IsDefKeyword( toks[b], "mesh" ) && b + 1 < bodyEnd - 1 )
				{
					++b;
					SkipOptionalBrackets( toks, b );
					if( b < bodyEnd - 1 )
					{
						md.hasOwnMesh = true;
						md.ownMeshRaw = toks[b].val;
						md.ownMeshSpan = { toks[b].rawStart, toks[b].rawEnd - toks[b].rawStart, toks[b].val };
						++b;
					}
				}
				else if( IsDefKeyword( toks[b], "remove" ) && b + 1 < bodyEnd - 1 )
				{
					md.removes.push_back( toks[b + 1].val );
					b += 2;
				}
				else if( IsDefKeyword( toks[b], "anim" ) && b + 2 < bodyEnd - 1 )
				{
					std::string alias = toks[b + 1].val;
					b += 2;
					while( b < bodyEnd - 1 )
					{
						SkipOptionalBrackets( toks, b );
						if( b >= bodyEnd - 1 || IsDefPunct( toks[b], "{" ) || IsDefPunct( toks[b], "}" ) ) break;
						DefAnimRef ar;
						ar.alias = alias;
						ar.span = { toks[b].rawStart, toks[b].rawEnd - toks[b].rawStart, toks[b].val };
						md.anims.push_back( std::move( ar ) );
						++b;
						if( b < bodyEnd - 1 && IsDefPunct( toks[b], "," ) )
						{
							++b;
							continue;
						}
						break;
					}
					if( b < bodyEnd - 1 && IsDefPunct( toks[b], "{" ) )
					{
						b = SkipBraces( toks, b );
					}
				}
				else if( IsDefKeyword( toks[b], "options" ) || IsDefKeyword( toks[b], "addoptions" ) )
				{
					const int startLine = toks[b].line;
					++b;
					while( b < bodyEnd - 1 && toks[b].line == startLine )
					{
						++b;
					}
				}
				else if( IsDefKeyword( toks[b], "channel" ) )
				{
					++b;
					while( b < bodyEnd - 1 && !IsDefPunct( toks[b], ")" ) && !IsDefPunct( toks[b], "}" ) && !IsDefPunct( toks[b], "{" ) ) ++b;
					if( b < bodyEnd - 1 && IsDefPunct( toks[b], ")" ) ) ++b;
				}
				else
				{
					++b;
				}
			}
			rec.modelDecls.push_back( std::move( md ) );
			i = bodyEnd;
			continue;
		}

		if( IsDefKeyword( toks[i], "entitydef" ) && i + 1 < toks.size() )
		{
			size_t cur = i + 2;
			while( cur < toks.size() && !IsDefPunct( toks[cur], "{" ) &&
				!IsDefKeyword( toks[cur], "model" ) &&
				!IsDefKeyword( toks[cur], "entitydef" ) ) ++cur;
			if( cur < toks.size() && IsDefPunct( toks[cur], "{" ) )
			{
				size_t bodyEnd = SkipBraces( toks, cur );
				size_t b = cur + 1;
				while( b + 1 < bodyEnd )
				{
					if( IsDefPunct( toks[b], "{" ) )
					{
						b = SkipBraces( toks, b );
						continue;
					}
					if( b + 1 < bodyEnd - 1 && toks[b].quoted )
					{
						const std::string keyTrim = TrimAscii( toks[b].val );
						const std::string keyLower = ToLowerAscii( keyTrim );
						const std::string valTrim = TrimAscii( toks[b + 1].val );

						bool isCamKey = false;
						std::string animKey;
						if( keyLower == "anim" )
						{
							isCamKey = true;
						}
						else if( keyLower.compare( 0, 5, "anim " ) == 0 || keyLower.compare( 0, 5, "anim." ) == 0 )
						{
							isCamKey = true;
							animKey = TrimAscii( keyTrim.substr( 5 ) );
						}

						if( toks[b + 1].quoted )
						{
							if( ( keyLower == "model_gib" || keyLower == "model" ) && IsLegacyMeshExt( valTrim ) )
							{
								rec.entityMeshRefs.push_back( {
									toks[b + 1].rawStart,
									toks[b + 1].rawEnd - toks[b + 1].rawStart,
									valTrim
								} );
							}
							else if( isCamKey )
							{
								const std::string valExt = FileExtensionLower( valTrim );
								const bool explicitLegacy = IsLegacyCameraExt( valExt );
								const bool extlessCam = ( !animKey.empty() && valExt.empty() && valTrim.find_first_of( "/\\" ) != std::string::npos );
								if( explicitLegacy || extlessCam )
								{
									DefCameraRef cr;
									cr.span = {
										toks[b + 1].rawStart,
										toks[b + 1].rawEnd - toks[b + 1].rawStart,
										valTrim
									};
									cr.animKey = animKey;
									cr.explicitLegacyExt = explicitLegacy;
									rec.entityCameraRefs.push_back( std::move( cr ) );
								}
							}
							b += 2;
							continue;
						}
						else if( !IsDefPunct( toks[b + 1], "{" ) && !IsDefPunct( toks[b + 1], "}" ) )
						{
							if( isCamKey )
							{
								const std::string valExt = FileExtensionLower( valTrim );
								const bool explicitLegacy = IsLegacyCameraExt( valExt );
								const bool extlessCam = ( !animKey.empty() && valExt.empty() && valTrim.find_first_of( "/\\" ) != std::string::npos );
								if( explicitLegacy || extlessCam )
								{
									DefCameraRef cr;
									cr.span = {
										toks[b + 1].rawStart,
										toks[b + 1].rawEnd - toks[b + 1].rawStart,
										valTrim
									};
									cr.animKey = animKey;
									cr.explicitLegacyExt = explicitLegacy;
									rec.entityCameraRefs.push_back( std::move( cr ) );
								}
							}
							b += 2;
							continue;
						}
					}
					++b;
				}
				i = bodyEnd;
				continue;
			}
			i = cur;
			continue;
		}

		// Non-model decl (export, skin, etc.): skip its braced body intact without crossing into a following model or entityDef decl
		size_t cur = i + 1;
		if( cur < toks.size() && !IsDefPunct( toks[cur], "{" ) )
		{
			++cur; // consume decl name token
		}
		while( cur < toks.size() && !IsDefPunct( toks[cur], "{" ) &&
			!IsDefKeyword( toks[cur], "model" ) &&
			!IsDefKeyword( toks[cur], "entitydef" ) ) ++cur;
		if( cur < toks.size() && IsDefPunct( toks[cur], "{" ) )
		{
			i = SkipBraces( toks, cur );
		}
		else
		{
			i = cur;
		}
	}
}

} // namespace

std::vector<DefTok> TokenizeDef( const std::string& text )
{
	std::vector<DefTok> toks;
	size_t i = 0;
	const size_t n = text.size();
	int line = 1;

	auto skipWsAndComments = [&]( size_t& pos, int& ln )
	{
		while( pos < n )
		{
			unsigned char c = static_cast<unsigned char>( text[pos] );
			if( std::isspace( c ) )
			{
				if( text[pos] == '\n' ) ++ln;
				++pos;
				continue;
			}
			if( text[pos] == '/' && pos + 1 < n )
			{
				if( text[pos + 1] == '/' )
				{
					pos += 2;
					while( pos < n && text[pos] != '\n' ) ++pos;
					continue;
				}
				if( text[pos + 1] == '*' )
				{
					pos += 2;
					while( pos + 1 < n && !( text[pos] == '*' && text[pos + 1] == '/' ) )
					{
						if( text[pos] == '\n' ) ++ln;
						++pos;
					}
					pos = std::min( n, pos + 2 );
					continue;
				}
			}
			break;
		}
	};

	while( i < n )
	{
		skipWsAndComments( i, line );
		if( i >= n ) break;

		if( text[i] == '"' )
		{
			DefTok t;
			t.rawStart = i;
			t.quoted = true;
			t.line = line;
			++i;
			while( i < n && text[i] != '"' )
			{
				if( text[i] == '\n' ) ++line;
				t.val.push_back( text[i++] );
			}
			if( i < n && text[i] == '"' ) ++i;
			t.rawEnd = i;

			// Fold LEXFL_ALLOWBACKSLASHSTRINGCONCAT ("a" \ "b") into a single token
			while( true )
			{
				size_t peek = i;
				int peekLine = line;
				skipWsAndComments( peek, peekLine );
				if( peek >= n || text[peek] != '\\' )
				{
					break;
				}
				++peek;
				skipWsAndComments( peek, peekLine );
				if( peek >= n || text[peek] != '"' )
				{
					break;
				}
				++peek;
				i = peek;
				line = peekLine;
				while( i < n && text[i] != '"' )
				{
					if( text[i] == '\n' ) ++line;
					t.val.push_back( text[i++] );
				}
				if( i < n && text[i] == '"' ) ++i;
				t.rawEnd = i;
			}

			toks.push_back( std::move( t ) );
			continue;
		}
		if( text[i] == '{' || text[i] == '}' || text[i] == '(' || text[i] == ')' ||
			text[i] == '[' || text[i] == ']' || text[i] == ',' || text[i] == ':' )
		{
			DefTok t;
			t.rawStart = i;
			t.rawEnd = i + 1;
			t.val.assign( 1, text[i] );
			t.line = line;
			++i;
			toks.push_back( std::move( t ) );
			continue;
		}

		DefTok t;
		t.rawStart = i;
		t.line = line;
		while( i < n )
		{
			char ch = text[i];
			if( std::isspace( static_cast<unsigned char>( ch ) ) ||
				ch == '{' || ch == '}' || ch == '(' || ch == ')' ||
				ch == '[' || ch == ']' || ch == ',' || ch == ':' || ch == '"' )
			{
				break;
			}
			if( ch == '/' && i + 1 < n && ( text[i + 1] == '/' || text[i + 1] == '*' ) ) break;
			t.val.push_back( ch );
			++i;
		}
		t.rawEnd = i;
		toks.push_back( std::move( t ) );
	}
	return toks;
}

uint64_t ComputeSkeletonSignature( const std::vector<Joint>& joints )
{
	std::vector<std::string> names( joints.size() );
	std::vector<int> parents( joints.size() );
	for( size_t i = 0; i < joints.size(); ++i )
	{
		names[i] = joints[i].name;
		parents[i] = joints[i].parent;
	}
	return ComputeSkeletonSignature( names, parents );
}

uint64_t ComputeSkeletonSignature( const std::vector<std::string>& jointNames, const std::vector<int>& jointParents )
{
	uint64_t h = 14695981039346656037ULL;
	const uint32_t count = static_cast<uint32_t>( jointNames.size() );
	const uint8_t cbytes[4] = {
		static_cast<uint8_t>( count & 0xFFu ),
		static_cast<uint8_t>( ( count >> 8 ) & 0xFFu ),
		static_cast<uint8_t>( ( count >> 16 ) & 0xFFu ),
		static_cast<uint8_t>( ( count >> 24 ) & 0xFFu )
	};
	h = Fnv1a64( cbytes, 4, h );
	for( size_t i = 0; i < jointNames.size(); ++i )
	{
		std::string lower = ToLowerAscii( jointNames[i] );
		h = Fnv1a64( lower.data(), lower.size(), h );
		const uint8_t sep = 0x1Fu;
		h = Fnv1a64( &sep, 1, h );
		const uint32_t p = ( i < jointParents.size() ) ? static_cast<uint32_t>( static_cast<int32_t>( jointParents[i] ) ) : 0xFFFFFFFFu;
		const uint8_t pbytes[4] = {
			static_cast<uint8_t>( p & 0xFFu ),
			static_cast<uint8_t>( ( p >> 8 ) & 0xFFu ),
			static_cast<uint8_t>( ( p >> 16 ) & 0xFFu ),
			static_cast<uint8_t>( ( p >> 24 ) & 0xFFu )
		};
		h = Fnv1a64( pbytes, 4, h );
	}
	return h;
}

std::string FormatSkelHash16( uint64_t h )
{
	char buf[32];
	std::snprintf( buf, sizeof( buf ), "%016llx", static_cast<unsigned long long>( h ) );
	return std::string( buf );
}

bool LoadModelFromVfsOrDisk( const std::vector<uint8_t>& bytes, const std::string& path, bool isBinary,
	int fbxFps, float scaleOverride, ModelData& outModel, std::string& outErr )
{
	const std::string ext = FileExtensionLower( path );
	if( isBinary || ext == ".bmd5mesh" || ext == ".blwo" || ext == ".base" || ext == ".bma" || ext == ".bobj" ||
		ext == ".bflt" || ext == ".bglb" || ext == ".bgltf" )
	{
		if( ext == ".bmd5mesh" ) return LoadBmd5MeshBinary( bytes, path, outModel, outErr );
		return LoadBrmStaticModel( bytes, path, outModel, outErr );
	}
	if( ext == ".md5mesh" ) return LoadMd5MeshText( bytes, path, outModel, outErr );
	if( ext == ".lwo" ) return LoadLwoBinary( bytes, path, outModel, outErr );
	if( ext == ".ase" ) return LoadAseText( bytes, path, outModel, outErr );
	if( ext == ".ma" ) return LoadMaText( bytes, path, outModel, outErr );
	if( ext == ".md3" ) return LoadMd3Binary( bytes, path, outModel, outErr );
	if( ext == ".obj" ) return LoadObjModel( bytes, path, outModel, outErr );
	if( ext == ".fbx" ) return LoadFbxModel( bytes, path, fbxFps, scaleOverride, outModel, outErr );
	outErr = "Unsupported model extension: " + path;
	return false;
}

bool LoadAnimFromBytes( const std::vector<uint8_t>& bytes, const std::string& path, const std::string& clipName,
	AnimClip& outClip, std::string& outErr )
{
	const std::string ext = FileExtensionLower( path );
	if( ext == ".bmd5anim" ) return LoadBmd5AnimBinary( bytes, path, clipName, outClip, outErr );
	if( ext == ".md5anim" ) return LoadMd5AnimText( bytes, path, clipName, outClip, outErr );
	outErr = "Unsupported anim extension: " + path;
	return false;
}

bool IsLegacyCameraExt( const std::string& ext )
{
	const std::string lower = ToLowerAscii( ext );
	return lower == ".md5camera" || lower == ".camera" || lower == ".md5cameras";
}

bool LoadCameraFromBytes( const std::vector<uint8_t>& bytes, const std::string& path, bool isBinary,
	CameraAnimData& outCam, std::string& outErr )
{
	const std::string ext = FileExtensionLower( path );
	if( isBinary || ext == ".bcanim" )
	{
		return LoadBcanimBinary( bytes, path, outCam, outErr );
	}
	return LoadMd5CameraText( bytes, path, outCam, outErr );
}

bool RunBatchConversion( const ConvVfs& vfs, const std::string& outDir, int numThreads, bool runVerify,
	BatchReport& outReport, std::string& outErr, bool md5Only )
{
	outReport = BatchReport{};
	const int threads = std::max( 1, numThreads );
	const fs::path outRoot( outDir );
	std::error_code ec;
	fs::create_directories( outRoot, ec );
	if( ec )
	{
		outErr = "Failed to create output directory: " + outDir;
		return false;
	}

	// 1. Scan VFS for all convertible assets and .def files
	const std::vector<std::string> allFiles = vfs.ListAllFiles();

	std::unordered_map<std::string, std::string> rawMd5MeshMap;  // modelKey -> preferred vfsPath
	std::unordered_map<std::string, std::string> rawMd5AnimMap;  // animKey -> preferred vfsPath
	std::vector<DefFileRecord> defRecords;

	auto preferRawOverGenerated = []( const std::string& existing, const std::string& cand ) -> bool
	{
		if( existing.empty() ) return true;
		const bool exGen = ( existing.compare( 0, 10, "generated/" ) == 0 );
		const bool caGen = ( cand.compare( 0, 10, "generated/" ) == 0 );
		if( exGen != caGen ) return exGen; // prefer non-generated raw file!
		return false;
	};

	auto baseExtToken = []( const std::string& vp ) -> std::string
	{
		std::string ext = FileExtensionLower( vp );
		if( !ext.empty() && ext[0] == '.' ) ext.erase( ext.begin() );
		if( vp.compare( 0, 10, "generated/" ) == 0 && ext.size() > 1 && ext[0] == 'b' )
		{
			ext.erase( ext.begin() );
		}
		return ext;
	};

	struct StaticKeyEntry
	{
		std::string key;
		std::string baseExt;
		std::string vfsPath;
	};
	std::unordered_map<std::string, std::unordered_map<std::string, StaticKeyEntry>> staticByKeyExt;

	for( const std::string& vp : allFiles )
	{
		if( EndsWithNoCase( vp, ".def" ) && vp.compare( 0, 4, "def/" ) == 0 )
		{
			std::vector<uint8_t> bytes;
			if( vfs.ReadFile( vp, bytes ) )
			{
				DefFileRecord rec;
				rec.vpath = vp;
				rec.originalText.assign( reinterpret_cast<const char*>( bytes.data() ), bytes.size() );
				ParseDefFileDecls( rec );
				defRecords.push_back( std::move( rec ) );
			}
			continue;
		}
		if( IsLegacyMeshExt( vp ) )
		{
			std::string key = CanonicalAssetKey( vp );
			if( !key.empty() && preferRawOverGenerated( rawMd5MeshMap[key], vp ) )
			{
				rawMd5MeshMap[key] = vp;
			}
		}
		else if( IsLegacyAnimExt( vp ) )
		{
			std::string key = CanonicalAssetKey( vp );
			if( !key.empty() && preferRawOverGenerated( rawMd5AnimMap[key], vp ) )
			{
				rawMd5AnimMap[key] = vp;
			}
		}
		else if( IsConvertibleStaticExt( vp ) )
		{
			std::string key = CanonicalAssetKey( vp );
			if( key.empty() ) continue;
			std::string bext = baseExtToken( vp );
			StaticKeyEntry& entry = staticByKeyExt[key][bext];
			if( preferRawOverGenerated( entry.vfsPath, vp ) )
			{
				entry.key = key;
				entry.baseExt = bext;
				entry.vfsPath = vp;
			}
		}
	}

	std::vector<StaticModelPlan> staticPlans;
	if( !md5Only )
	{
		for( const auto& kv : staticByKeyExt )
		{
			const bool collidesWithSkel = ( rawMd5MeshMap.find( kv.first ) != rawMd5MeshMap.end() );
			const bool multiExt = ( kv.second.size() > 1 ) || collidesWithSkel;
			for( const auto& ekv : kv.second )
			{
				StaticModelPlan sp;
				sp.vfsPath = ekv.second.vfsPath;
				if( multiExt )
				{
					sp.modelKey = kv.first + "." + ekv.first;
					sp.glbVpath = sp.modelKey + ".glb";
				}
				else
				{
					sp.modelKey = kv.first;
					sp.glbVpath = kv.first + ".glb";
				}
				staticPlans.push_back( std::move( sp ) );
			}
		}
		std::sort( staticPlans.begin(), staticPlans.end(), []( const auto& a, const auto& b ) { return a.modelKey < b.modelKey; } );
	}

	// 2. Build modelDef lookup & resolve inherit chains -> effective mesh for every modelDef
	std::unordered_map<std::string, std::pair<size_t, size_t>> defByName; // lower name -> {fileIdx, declIdx}
	for( size_t fi = 0; fi < defRecords.size(); ++fi )
	{
		for( size_t di = 0; di < defRecords[fi].modelDecls.size(); ++di )
		{
			defByName[ToLowerAscii( defRecords[fi].modelDecls[di].name )] = { fi, di };
		}
	}

	auto resolveMeshKeyForDecl = [&]( size_t fi, size_t di ) -> std::string
	{
		size_t curF = fi, curD = di;
		for( int hop = 0; hop < 32; ++hop )
		{
			const DefModelDecl& md = defRecords[curF].modelDecls[curD];
			if( md.hasOwnMesh )
			{
				return CanonicalPath( md.ownMeshRaw );
			}
			if( md.inheritName.empty() ) break;
			auto it = defByName.find( ToLowerAscii( md.inheritName ) );
			if( it == defByName.end() ) break;
			curF = it->second.first;
			curD = it->second.second;
		}
		return "";
	};

	// Map canonical animKey -> set of canonical meshKeys referencing it via modelDefs
	std::unordered_map<std::string, std::unordered_set<std::string>> animToMeshes;
	std::unordered_map<std::string, std::vector<std::string>> meshToAnimKeys;

	for( size_t fi = 0; fi < defRecords.size(); ++fi )
	{
		for( size_t di = 0; di < defRecords[fi].modelDecls.size(); ++di )
		{
			DefModelDecl& md = defRecords[fi].modelDecls[di];
			std::string effMesh = resolveMeshKeyForDecl( fi, di );
			if( effMesh.empty() || !IsLegacyMeshExt( effMesh ) ) continue;
			std::string mKey = CanonicalAssetKey( effMesh );
			if( mKey.empty() ) continue;
			md.resolvedMeshSource = effMesh;
			md.targetMeshGlb = mKey + ".glb";

			// Note: ensure even meshes referenced by defs that live only in .resources get registered!
			if( rawMd5MeshMap.find( mKey ) == rawMd5MeshMap.end() )
			{
				std::string resolved;
				bool isBin = false;
				if( vfs.ResolveModel( effMesh, resolved, isBin ) ) rawMd5MeshMap[mKey] = resolved;
			}

			for( DefAnimRef& ar : md.anims )
			{
				std::string aRaw = CanonicalPath( ar.span.text );
				if( aRaw.empty() || !IsLegacyAnimExt( aRaw ) ) continue;
				std::string aKey = CanonicalAssetKey( aRaw );
				if( aKey.empty() ) continue;
				ar.resolvedSourceAnim = aRaw;
				if( rawMd5AnimMap.find( aKey ) == rawMd5AnimMap.end() )
				{
					std::string resolved;
					bool isBin = false;
					if( vfs.ResolveAnim( aRaw, resolved, isBin ) ) rawMd5AnimMap[aKey] = resolved;
				}
				animToMeshes[aKey].insert( mKey );
				meshToAnimKeys[mKey].push_back( aKey );
			}
		}
	}

	// 3. Load all skeletal MD5 meshes upfront (fast: only ~260 meshes total) to determine skeleton signatures
	struct LoadedSkelMesh
	{
		std::string meshKey;
		std::string vfsPath;
		std::string glbVpath;
		ModelData model;
		uint64_t skelHash = 0;
	};
	std::vector<LoadedSkelMesh> skelMeshes;
	std::unordered_map<std::string, size_t> skelMeshIdxByKey;
	std::unordered_map<uint64_t, size_t> repMeshForSkelHash;

	{
		std::vector<std::string> meshKeys;
		meshKeys.reserve( rawMd5MeshMap.size() );
		for( const auto& kv : rawMd5MeshMap ) meshKeys.push_back( kv.first );
		std::sort( meshKeys.begin(), meshKeys.end() );

		skelMeshes.resize( meshKeys.size() );
		std::vector<std::string> meshLoadErr( meshKeys.size() );
		std::vector<uint8_t> meshOk( meshKeys.size(), 0 );

		std::atomic<size_t> nextIdx{ 0 };
		auto worker = [&]()
		{
			while( true )
			{
				size_t idx = nextIdx.fetch_add( 1 );
				if( idx >= meshKeys.size() ) break;
				const std::string& mk = meshKeys[idx];
				const std::string& vp = rawMd5MeshMap[mk];
				std::vector<uint8_t> bytes;
				if( !vfs.ReadFile( vp, bytes ) )
				{
					meshLoadErr[idx] = "Missing mesh file in VFS: " + vp;
					continue;
				}
				ModelData m;
				std::string err;
				bool isBin = EndsWithNoCase( vp, ".bmd5mesh" );
				if( !LoadModelFromVfsOrDisk( bytes, vp, isBin, 24, 1.0f, m, err ) )
				{
					meshLoadErr[idx] = "Failed to load skeletal mesh " + vp + ": " + err;
					continue;
				}
				skelMeshes[idx].meshKey = mk;
				skelMeshes[idx].vfsPath = vp;
				skelMeshes[idx].glbVpath = mk + ".glb";
				skelMeshes[idx].skelHash = ComputeSkeletonSignature( m.joints );
				skelMeshes[idx].model = std::move( m );
				meshOk[idx] = 1;
			}
		};
		std::vector<std::thread> pool;
		for( int t = 0; t < threads; ++t ) pool.emplace_back( worker );
		for( auto& th : pool ) th.join();

		for( size_t i = 0; i < meshKeys.size(); ++i )
		{
			if( meshOk[i] )
			{
				skelMeshIdxByKey[skelMeshes[i].meshKey] = i;
				if( repMeshForSkelHash.find( skelMeshes[i].skelHash ) == repMeshForSkelHash.end() )
				{
					repMeshForSkelHash[skelMeshes[i].skelHash] = i;
				}
			}
			else
			{
				outReport.skinnedFailed++;
				outReport.errors.push_back( meshLoadErr[i] );
			}
		}
	}

	// 4. Partition animations into Unique (embedded in mesh .glb) vs Shared (models/animlibs/skel_<hash16>.glb)
	struct AnimPlacement
	{
		std::string animKey;
		std::string targetGlb;
		std::string clipName;
		uint64_t skelHash = 0;
		bool isShared = false;
	};
	std::unordered_map<std::string, AnimPlacement> animPlacement;
	std::unordered_map<std::string, std::unordered_set<std::string>> usedClipsPerMesh;
	std::unordered_map<uint64_t, std::unordered_set<std::string>> usedClipsPerLib;
	std::unordered_map<uint64_t, AnimLibGroup> animLibs;

	std::vector<std::string> allAnimKeys;
	allAnimKeys.reserve( rawMd5AnimMap.size() );
	for( const auto& kv : rawMd5AnimMap ) allAnimKeys.push_back( kv.first );
	std::sort( allAnimKeys.begin(), allAnimKeys.end() );

	// First assign all def-referenced anims
	for( const std::string& aKey : allAnimKeys )
	{
		auto refsIt = animToMeshes.find( aKey );
		if( refsIt != animToMeshes.end() && refsIt->second.size() == 1 )
		{
			const std::string& mk = *refsIt->second.begin();
			auto mit = skelMeshIdxByKey.find( mk );
			if( mit != skelMeshIdxByKey.end() )
			{
				AnimPlacement ap;
				ap.animKey = aKey;
				ap.targetGlb = skelMeshes[mit->second].glbVpath;
				ap.clipName = UniqueClipNameInSet( aKey, usedClipsPerMesh[mk] );
				ap.skelHash = skelMeshes[mit->second].skelHash;
				ap.isShared = false;
				animPlacement[aKey] = std::move( ap );
				continue;
			}
		}

		// Shared (>=2 meshes) or Orphan (0 meshes): deterministically resolve skeleton from sorted referencing meshes or anim header
		uint64_t sHash = 0;
		bool foundSkel = false;
		if( refsIt != animToMeshes.end() && !refsIt->second.empty() )
		{
			std::vector<std::string> sortedRefs( refsIt->second.begin(), refsIt->second.end() );
			std::sort( sortedRefs.begin(), sortedRefs.end() );

			// Prefer exact skeleton match with anim joints if multiple candidate skeletons exist
			uint64_t animHash = 0;
			bool hasAnimHash = false;
			if( sortedRefs.size() > 1 )
			{
				std::vector<uint8_t> bytes;
				AnimClip probe;
				std::string perr;
				if( vfs.ReadFile( rawMd5AnimMap[aKey], bytes ) && LoadAnimFromBytes( bytes, rawMd5AnimMap[aKey], FilenameStem( aKey ), probe, perr ) )
				{
					animHash = ComputeSkeletonSignature( probe.jointNames, probe.jointParents );
					hasAnimHash = true;
				}
			}

			for( const std::string& mk : sortedRefs )
			{
				auto mit = skelMeshIdxByKey.find( mk );
				if( mit == skelMeshIdxByKey.end() ) continue;
				if( !foundSkel )
				{
					sHash = skelMeshes[mit->second].skelHash;
					foundSkel = true;
				}
				if( hasAnimHash && skelMeshes[mit->second].skelHash == animHash )
				{
					sHash = animHash;
					foundSkel = true;
					break;
				}
			}
		}
		if( !foundSkel )
		{
			// Orphan anim in VFS: probe anim header/joints to find matching loaded skeleton!
			std::vector<uint8_t> bytes;
			AnimClip probe;
			std::string perr;
			if( vfs.ReadFile( rawMd5AnimMap[aKey], bytes ) && LoadAnimFromBytes( bytes, rawMd5AnimMap[aKey], FilenameStem( aKey ), probe, perr ) )
			{
				sHash = ComputeSkeletonSignature( probe.jointNames, probe.jointParents );
				if( repMeshForSkelHash.find( sHash ) != repMeshForSkelHash.end() )
				{
					foundSkel = true;
				}
			}
		}
		if( !foundSkel )
		{
			outReport.orphanUnmatchedAnims++;
			continue;
		}

		AnimLibGroup& lib = animLibs[sHash];
		if( lib.glbVpath.empty() )
		{
			lib.skelHash = sHash;
			lib.glbVpath = "models/animlibs/skel_" + FormatSkelHash16( sHash ) + ".glb";
			lib.skeleton = skelMeshes[repMeshForSkelHash[sHash]].model.joints;
		}
		std::string cname = UniqueClipNameInSet( aKey, usedClipsPerLib[sHash] );
		lib.animSources.push_back( aKey );
		lib.clipNames.push_back( cname );

		AnimPlacement ap;
		ap.animKey = aKey;
		ap.targetGlb = lib.glbVpath;
		ap.clipName = cname;
		ap.skelHash = sHash;
		ap.isShared = true;
		animPlacement[aKey] = std::move( ap );
	}

	// Build meshPlans referencing embedded anims
	std::vector<size_t> validSkelIndices;
	std::unordered_map<std::string, std::vector<std::string>> embeddedByMesh;
	for( const auto& kv : animPlacement )
	{
		if( !kv.second.isShared )
		{
			auto refsIt = animToMeshes.find( kv.first );
			if( refsIt != animToMeshes.end() && !refsIt->second.empty() )
			{
				embeddedByMesh[*refsIt->second.begin()].push_back( kv.first );
			}
		}
	}
	for( size_t i = 0; i < skelMeshes.size(); ++i )
	{
		if( !skelMeshes[i].model.surfaces.empty() )
		{
			validSkelIndices.push_back( i );
		}
	}

	// 5. Convert & write Static Models (parallel)
	GlbWriteOptions writeOpts;
	writeOpts.legacyDoomTangents = true;
	std::vector<uint8_t> staticOk( staticPlans.size(), 0 );
	{
		std::atomic<size_t> nextIdx{ 0 };
		std::mutex repMtx;
		auto worker = [&]()
		{
			while( true )
			{
				size_t idx = nextIdx.fetch_add( 1 );
				if( idx >= staticPlans.size() ) break;
				const StaticModelPlan& sp = staticPlans[idx];
				std::vector<uint8_t> bytes;
				if( !vfs.ReadFile( sp.vfsPath, bytes ) )
				{
					std::lock_guard<std::mutex> lk( repMtx );
					outReport.staticFailed++;
					outReport.errors.push_back( "Static read failed: " + sp.vfsPath );
					continue;
				}
				ModelData m;
				std::string err;
				const std::string ext = FileExtensionLower( sp.vfsPath );
				const bool isBin = ( ext == ".blwo" || ext == ".base" || ext == ".bma" || ext == ".bobj" ||
					ext == ".bflt" || ext == ".bglb" || ext == ".bgltf" );
				if( !LoadModelFromVfsOrDisk( bytes, sp.vfsPath, isBin, 24, 1.0f, m, err ) )
				{
					std::lock_guard<std::mutex> lk( repMtx );
					if( bytes.empty() || err.find( "zero triangles" ) != std::string::npos || err.find( "zero geometry" ) != std::string::npos )
					{
						outReport.staticSkippedEmpty++;
					}
					else
					{
						outReport.staticFailed++;
						outReport.errors.push_back( "Static load failed (" + sp.vfsPath + "): " + err );
					}
					continue;
				}
				GlbWriteOptions localWriteOpts = writeOpts;
				if( ext == ".fbx" ) localWriteOpts.legacyDoomTangents = false;
				const std::string outGlb = ( outRoot / sp.glbVpath ).string();
				if( !WriteModelGlb( m, outGlb, localWriteOpts, err ) )
				{
					std::lock_guard<std::mutex> lk( repMtx );
					outReport.staticFailed++;
					outReport.errors.push_back( "Static GLB write failed (" + sp.glbVpath + "): " + err );
					continue;
				}
				if( runVerify )
				{
					std::string verr;
					if( !VerifyGlbSchema( outGlb, verr ) || !VerifyModelRoundTrip( m, outGlb, 1e-2f, verr ) )
					{
						std::lock_guard<std::mutex> lk( repMtx );
						outReport.staticFailed++;
						outReport.errors.push_back( "Static verify failed (" + sp.glbVpath + "): " + verr );
						continue;
					}
				}
				staticOk[idx] = 1;
				std::lock_guard<std::mutex> lk( repMtx );
				outReport.staticConverted++;
			}
		};
		std::vector<std::thread> pool;
		for( int t = 0; t < threads; ++t ) pool.emplace_back( worker );
		for( auto& th : pool ) th.join();
	}

	std::unordered_set<std::string> succeededMeshKeys;
	std::unordered_set<std::string> succeededAnimKeys;

	// 6. Attach unique anims & export Skinned Models (parallel)
	std::vector<MeshGroupPlan> meshPlans( validSkelIndices.size() );
	{
		std::atomic<size_t> nextIdx{ 0 };
		std::mutex repMtx;
		auto worker = [&]()
		{
			while( true )
			{
				size_t idx = nextIdx.fetch_add( 1 );
				if( idx >= validSkelIndices.size() ) break;
				LoadedSkelMesh& sm = skelMeshes[validSkelIndices[idx]];
				MeshGroupPlan mp;
				mp.meshKey = sm.meshKey;
				mp.meshVfsPath = sm.vfsPath;
				mp.glbVpath = sm.glbVpath;
				mp.skelHash = sm.skelHash;

				auto embIt = embeddedByMesh.find( sm.meshKey );
				if( embIt != embeddedByMesh.end() )
				{
					std::sort( embIt->second.begin(), embIt->second.end() );
					for( const std::string& aKey : embIt->second )
					{
						const AnimPlacement& ap = animPlacement.at( aKey );
						std::vector<uint8_t> abytes;
						AnimClip clip;
						std::string err;
						if( !vfs.ReadFile( rawMd5AnimMap[aKey], abytes ) ||
							!LoadAnimFromBytes( abytes, rawMd5AnimMap[aKey], ap.clipName, clip, err ) )
						{
							std::lock_guard<std::mutex> lk( repMtx );
							outReport.animFailed++;
							outReport.errors.push_back( "Anim load failed (" + aKey + "): " + err );
							continue;
						}
						sm.model.clips.push_back( std::move( clip ) );
						mp.embeddedAnimSources.push_back( aKey );
						mp.embeddedClipNames.push_back( ap.clipName );
					}
				}

				const std::string outGlb = ( outRoot / sm.glbVpath ).string();
				std::string err;
				std::vector<std::string> emittedNames;
				if( !WriteModelGlb( sm.model, outGlb, writeOpts, err, &emittedNames ) )
				{
					std::lock_guard<std::mutex> lk( repMtx );
					outReport.skinnedFailed++;
					outReport.errors.push_back( "Skinned GLB write failed (" + sm.glbVpath + "): " + err );
					continue;
				}
				std::unordered_set<std::string> emittedSet;
				for( const std::string& en : emittedNames ) emittedSet.insert( ToLowerAscii( en ) );
				for( size_t ci = mp.embeddedClipNames.size(); ci > 0; --ci )
				{
					size_t cIdx = ci - 1;
					std::string san = ToLowerAscii( SanitizeGltfName( mp.embeddedClipNames[cIdx] ) );
					if( emittedSet.find( san ) == emittedSet.end() )
					{
						std::lock_guard<std::mutex> lk( repMtx );
						outReport.animFailed++;
						outReport.errors.push_back( "Embedded anim skipped by writer (" + mp.embeddedAnimSources[cIdx] + ")" );
						mp.embeddedClipNames.erase( mp.embeddedClipNames.begin() + static_cast<ptrdiff_t>( cIdx ) );
						mp.embeddedAnimSources.erase( mp.embeddedAnimSources.begin() + static_cast<ptrdiff_t>( cIdx ) );
					}
				}
				if( runVerify )
				{
					std::string verr;
					if( !VerifyGlbSchema( outGlb, verr ) ||
						!VerifyModelRoundTrip( sm.model, outGlb, 1e-2f, verr ) ||
						!VerifyAnimClipsRoundTrip( sm.model.clips, sm.model.joints, outGlb, false, verr ) )
					{
						std::lock_guard<std::mutex> lk( repMtx );
						outReport.skinnedFailed++;
						outReport.errors.push_back( "Skinned verify failed (" + sm.glbVpath + "): " + verr );
						continue;
					}
				}
				meshPlans[idx] = std::move( mp );
				std::lock_guard<std::mutex> lk( repMtx );
				succeededMeshKeys.insert( sm.meshKey );
				for( const std::string& ea : meshPlans[idx].embeddedAnimSources )
				{
					succeededAnimKeys.insert( ea );
				}
				outReport.skinnedConverted++;
				outReport.embeddedClips += meshPlans[idx].embeddedClipNames.size();
			}
		};
		std::vector<std::thread> pool;
		for( int t = 0; t < threads; ++t ) pool.emplace_back( worker );
		for( auto& th : pool ) th.join();
	}

	// 7. Export Shared Skeleton Animation Libraries (parallel)
	std::vector<AnimLibGroup> libList;
	libList.reserve( animLibs.size() );
	for( const auto& kv : animLibs ) libList.push_back( kv.second );
	std::sort( libList.begin(), libList.end(), []( const auto& a, const auto& b ) { return a.skelHash < b.skelHash; } );
	std::vector<uint8_t> animLibOk( libList.size(), 0 );
	{
		std::atomic<size_t> nextIdx{ 0 };
		std::mutex repMtx;
		auto worker = [&]()
		{
			while( true )
			{
				size_t idx = nextIdx.fetch_add( 1 );
				if( idx >= libList.size() ) break;
				AnimLibGroup& lib = libList[idx];
				std::vector<AnimClip> clips;
				std::vector<std::string> okSources;
				std::vector<std::string> okClipNames;
				clips.reserve( lib.animSources.size() );
				for( size_t i = 0; i < lib.animSources.size(); ++i )
				{
					const std::string& aKey = lib.animSources[i];
					const std::string& cName = lib.clipNames[i];
					std::vector<uint8_t> abytes;
					AnimClip clip;
					std::string err;
					if( !vfs.ReadFile( rawMd5AnimMap[aKey], abytes ) ||
						!LoadAnimFromBytes( abytes, rawMd5AnimMap[aKey], cName, clip, err ) )
					{
						std::lock_guard<std::mutex> lk( repMtx );
						outReport.animFailed++;
						outReport.errors.push_back( "Shared anim load failed (" + aKey + "): " + err );
						continue;
					}
					clips.push_back( std::move( clip ) );
					okSources.push_back( aKey );
					okClipNames.push_back( cName );
				}
				if( clips.empty() ) continue;
				const std::string outGlb = ( outRoot / lib.glbVpath ).string();
				std::string err;
				std::vector<std::string> emittedNames;
				if( !WriteAnimLibraryGlb( lib.skeleton, clips, outGlb, writeOpts, err, &emittedNames ) )
				{
					std::lock_guard<std::mutex> lk( repMtx );
					outReport.animFailed += clips.size();
					outReport.errors.push_back( "AnimLib GLB write failed (" + lib.glbVpath + "): " + err );
					continue;
				}
				std::unordered_set<std::string> emittedSet;
				for( const std::string& en : emittedNames ) emittedSet.insert( ToLowerAscii( en ) );
				for( size_t ci = okClipNames.size(); ci > 0; --ci )
				{
					size_t cIdx = ci - 1;
					std::string san = ToLowerAscii( SanitizeGltfName( okClipNames[cIdx] ) );
					if( emittedSet.find( san ) == emittedSet.end() )
					{
						std::lock_guard<std::mutex> lk( repMtx );
						outReport.animFailed++;
						outReport.errors.push_back( "Shared anim skipped by writer (" + okSources[cIdx] + ")" );
						okClipNames.erase( okClipNames.begin() + static_cast<ptrdiff_t>( cIdx ) );
						okSources.erase( okSources.begin() + static_cast<ptrdiff_t>( cIdx ) );
					}
				}
				if( okSources.empty() )
				{
					continue;
				}
				if( runVerify )
				{
					std::string verr;
					if( !VerifyGlbSchema( outGlb, verr ) ||
						!VerifyAnimClipsRoundTrip( clips, lib.skeleton, outGlb, false, verr ) )
					{
						std::lock_guard<std::mutex> lk( repMtx );
						outReport.animFailed += okSources.size();
						outReport.errors.push_back( "AnimLib verify failed (" + lib.glbVpath + "): " + verr );
						continue;
					}
				}
				std::lock_guard<std::mutex> lk( repMtx );
				lib.animSources = std::move( okSources );
				lib.clipNames = std::move( okClipNames );
				animLibOk[idx] = 1;
				for( const std::string& sa : lib.animSources )
				{
					succeededAnimKeys.insert( sa );
				}
				outReport.animLibsWritten++;
				outReport.sharedClips += lib.animSources.size();
			}
		};
		std::vector<std::thread> pool;
		for( int t = 0; t < threads; ++t ) pool.emplace_back( worker );
		for( auto& th : pool ) th.join();
	}

	// 7b. Collect & Convert Camera Animations (parallel; runs in both full batch and --md5-only)
	std::unordered_map<std::string, CameraModelPlan> cameraMap;
	for( const std::string& vp : vfs.ListFiles( "", ".md5camera" ) )
	{
		std::string camKey = StripExtension( CanonicalPath( vp ) );
		if( camKey.empty() ) continue;
		if( cameraMap.find( camKey ) == cameraMap.end() )
		{
			CameraModelPlan cp;
			cp.camKey = camKey;
			cp.vfsPath = vp;
			cp.glbVpath = camKey + ".glb";
			cp.isBinary = false;
			cameraMap[camKey] = std::move( cp );
		}
	}
	// Pre-pass entityCameraRefs to detect ambiguous animKeys (mapping to >= 2 distinct camKeys)
	std::unordered_map<std::string, std::string> animKeyToCamKey;
	for( const DefFileRecord& rec : defRecords )
	{
		for( const DefCameraRef& ref : rec.entityCameraRefs )
		{
			if( ref.animKey.empty() ) continue;
			std::string camKey = StripExtension( CanonicalPath( TrimAscii( ref.span.text ) ) );
			if( camKey.empty() ) continue;
			const std::string lowerKey = ToLowerAscii( ref.animKey );
			auto it = animKeyToCamKey.find( lowerKey );
			if( it == animKeyToCamKey.end() )
			{
				animKeyToCamKey.emplace( lowerKey, camKey );
			}
			else if( !it->second.empty() && it->second != camKey )
			{
				it->second.clear(); // ambiguous: maps to >= 2 distinct camKeys
			}
		}
	}

	std::unordered_set<std::string> unresolvedCamKeys;
	for( const DefFileRecord& rec : defRecords )
	{
		for( const DefCameraRef& ref : rec.entityCameraRefs )
		{
			std::string camKey = StripExtension( CanonicalPath( TrimAscii( ref.span.text ) ) );
			if( camKey.empty() || cameraMap.find( camKey ) != cameraMap.end() ) continue;

			std::string unambiguousKey;
			if( !ref.animKey.empty() )
			{
				auto akIt = animKeyToCamKey.find( ToLowerAscii( ref.animKey ) );
				if( akIt != animKeyToCamKey.end() && !akIt->second.empty() )
				{
					unambiguousKey = ref.animKey;
				}
			}

			std::string resolvedVfs;
			bool isBin = false;
			if( vfs.ResolveCamera( ref.span.text, resolvedVfs, isBin, unambiguousKey ) )
			{
				CameraModelPlan cp;
				cp.camKey = camKey;
				cp.vfsPath = resolvedVfs;
				cp.glbVpath = camKey + ".glb";
				cp.isBinary = isBin;
				cameraMap[camKey] = std::move( cp );
				unresolvedCamKeys.erase( camKey );
			}
			else
			{
				unresolvedCamKeys.insert( camKey );
			}
		}
	}
	outReport.camerasUnresolved = unresolvedCamKeys.size();

	std::unordered_set<std::string> usedModelGlbs;
	for( const StaticModelPlan& sp : staticPlans )
	{
		usedModelGlbs.insert( sp.glbVpath );
	}
	for( const auto& kv : staticByKeyExt )
	{
		usedModelGlbs.insert( kv.first + ".glb" );
		for( const auto& ekv : kv.second )
		{
			usedModelGlbs.insert( kv.first + "." + ekv.first + ".glb" );
		}
	}
	for( const auto& kv : rawMd5MeshMap )
	{
		usedModelGlbs.insert( kv.first + ".glb" );
	}
	for( const AnimLibGroup& lib : libList )
	{
		if( !lib.glbVpath.empty() ) usedModelGlbs.insert( lib.glbVpath );
	}

	std::vector<CameraModelPlan> allCameras;
	allCameras.reserve( cameraMap.size() );
	for( auto& kv : cameraMap )
	{
		allCameras.push_back( std::move( kv.second ) );
	}
	std::sort( allCameras.begin(), allCameras.end(), []( const CameraModelPlan& a, const CameraModelPlan& b ) {
		return a.glbVpath < b.glbVpath;
	} );

	std::vector<CameraModelPlan> cameraPlans;
	cameraPlans.reserve( allCameras.size() );
	for( CameraModelPlan& cp : allCameras )
	{
		if( usedModelGlbs.find( cp.glbVpath ) != usedModelGlbs.end() ||
			( vfs.Exists( cp.glbVpath ) && !IsExistingVfsCameraOnlyGlb( vfs, cp.glbVpath ) ) )
		{
			outReport.camerasFailed++;
			outReport.errors.push_back( "Camera output stem collides with model GLB: " + cp.glbVpath + " (source: " + cp.vfsPath + ")" );
			continue;
		}
		cameraPlans.push_back( std::move( cp ) );
	}

	std::vector<uint8_t> cameraOk( cameraPlans.size(), 0 );
	std::unordered_map<std::string, std::string> convertedCameraMap;
	{
		std::atomic<size_t> nextIdx{ 0 };
		std::mutex repMtx;
		auto worker = [&]()
		{
			while( true )
			{
				size_t idx = nextIdx.fetch_add( 1 );
				if( idx >= cameraPlans.size() ) break;
				const CameraModelPlan& cp = cameraPlans[idx];
				std::vector<uint8_t> bytes;
				if( !vfs.ReadFile( cp.vfsPath, bytes ) )
				{
					std::lock_guard<std::mutex> lk( repMtx );
					outReport.camerasFailed++;
					outReport.errors.push_back( "Camera read failed: " + cp.vfsPath );
					continue;
				}
				CameraAnimData cam;
				std::string err;
				if( !LoadCameraFromBytes( bytes, cp.vfsPath, cp.isBinary, cam, err ) )
				{
					std::lock_guard<std::mutex> lk( repMtx );
					outReport.camerasFailed++;
					outReport.errors.push_back( "Camera load failed (" + cp.vfsPath + "): " + err );
					continue;
				}
				const std::string outGlb = ( outRoot / cp.glbVpath ).string();
				if( !WriteCameraGlb( cam, outGlb, writeOpts, err ) )
				{
					std::lock_guard<std::mutex> lk( repMtx );
					outReport.camerasFailed++;
					outReport.errors.push_back( "Camera GLB write failed (" + cp.glbVpath + "): " + err );
					continue;
				}
				if( runVerify )
				{
					std::string verr;
					if( !VerifyCameraRoundTrip( cam, outGlb, verr ) )
					{
						std::lock_guard<std::mutex> lk( repMtx );
						outReport.camerasFailed++;
						outReport.errors.push_back( "Camera verify failed (" + cp.glbVpath + "): " + verr );
						continue;
					}
				}
				cameraOk[idx] = 1;
				std::lock_guard<std::mutex> lk( repMtx );
				convertedCameraMap[cp.camKey] = cp.glbVpath;
				outReport.camerasConverted++;
			}
		};
		std::vector<std::thread> pool;
		for( int t = 0; t < threads; ++t ) pool.emplace_back( worker );
		for( auto& th : pool ) th.join();
	}

	// 8. Rewrite shadowed .def files preserving entityDef / export / comments / frame cmds verbatim
	struct TextPatch
	{
		size_t start;
		size_t length;
		std::string replacement;
	};
	for( DefFileRecord& rec : defRecords )
	{
		std::vector<TextPatch> patches;
		for( DefModelDecl& md : rec.modelDecls )
		{
			if( md.hasOwnMesh && IsLegacyMeshExt( md.ownMeshRaw ) )
			{
				std::string mk = CanonicalAssetKey( md.ownMeshRaw );
				if( succeededMeshKeys.find( mk ) != succeededMeshKeys.end() )
				{
					patches.push_back( { md.ownMeshSpan.start, md.ownMeshSpan.length, "\"" + mk + ".glb\"" } );
				}
			}
			for( DefAnimRef& ar : md.anims )
			{
				if( ar.resolvedSourceAnim.empty() ) continue;
				std::string ak = CanonicalAssetKey( ar.resolvedSourceAnim );
				if( succeededAnimKeys.find( ak ) == succeededAnimKeys.end() ) continue;
				auto apIt = animPlacement.find( ak );
				if( apIt != animPlacement.end() )
				{
					ar.targetGlb = apIt->second.targetGlb;
					ar.clipName = apIt->second.clipName;
					std::string repl = "\"" + ar.targetGlb + "#" + ar.clipName + "\"";
					patches.push_back( { ar.span.start, ar.span.length, repl } );
				}
			}
		}

		for( const DefTokenSpan& em : rec.entityMeshRefs )
		{
			std::string mk = CanonicalAssetKey( em.text );
			if( succeededMeshKeys.find( mk ) != succeededMeshKeys.end() )
			{
				patches.push_back( { em.start, em.length, "\"" + mk + ".glb\"" } );
			}
		}

		for( const DefCameraRef& ecRef : rec.entityCameraRefs )
		{
			const DefTokenSpan& ecSpan = ecRef.span;
			std::string camKey = StripExtension( CanonicalPath( TrimAscii( ecSpan.text ) ) );
			auto camIt = convertedCameraMap.find( camKey );
			if( camIt != convertedCameraMap.end() )
			{
				const bool wasQuoted = ( ecSpan.length >= 2 &&
					ecSpan.start + ecSpan.length <= rec.originalText.size() &&
					rec.originalText[ecSpan.start] == '"' &&
					rec.originalText[ecSpan.start + ecSpan.length - 1] == '"' );
				std::string repl = wasQuoted ? ( "\"" + camIt->second + "\"" ) : camIt->second;
				patches.push_back( { ecSpan.start, ecSpan.length, std::move( repl ) } );
			}
		}

		if( patches.empty() ) continue;
		std::sort( patches.begin(), patches.end(), []( const TextPatch& a, const TextPatch& b ) {
			return a.start > b.start; // apply back-to-front so byte offsets never shift!
		} );
		bool overlapErr = false;
		for( size_t pi = 1; pi < patches.size(); ++pi )
		{
			if( patches[pi].start + patches[pi].length > patches[pi - 1].start )
			{
				overlapErr = true;
				break;
			}
		}
		if( overlapErr )
		{
			outReport.camerasFailed++;
			outReport.errors.push_back( "Overlapping text patch spans detected in def: " + rec.vpath );
			continue;
		}
		std::string patched = rec.originalText;
		for( const TextPatch& tp : patches )
		{
			if( tp.start + tp.length <= patched.size() )
			{
				patched.replace( tp.start, tp.length, tp.replacement );
			}
		}
		if( !ConvVfs::WriteDiskFile( ( outRoot / rec.vpath ).string(), patched.data(), patched.size() ) )
		{
			outReport.staticFailed++;
			outReport.errors.push_back( "Failed writing shadowed def: " + rec.vpath );
		}
		else
		{
			outReport.defsWritten++;
		}
	}

	// 8b. Rewrite shadowed binary .preload manifests (PRELOAD_MODEL .md5mesh -> .glb, drop converted PRELOAD_ANIM .md5anim)
	for( const std::string& vp : allFiles )
	{
		if( !EndsWithNoCase( vp, ".preload" ) ) continue;
		std::vector<uint8_t> bytes;
		if( !vfs.ReadFile( vp, bytes ) || bytes.size() < 8 ) continue;

		size_t pos = 0;
		auto readBEI32 = [&]( int32_t& out ) -> bool
		{
			if( pos + 4 > bytes.size() ) return false;
			uint32_t u = ( static_cast<uint32_t>( bytes[pos] ) << 24 ) |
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
			uint32_t u = static_cast<uint32_t>( bytes[pos] ) |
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
		if( !readBEI32( numEntries ) || numEntries < 0 || numEntries > 1000000 || !readDoomStr( manifestName ) )
		{
			continue;
		}
		if( static_cast<size_t>( numEntries ) > ( bytes.size() - pos ) / 24u )
		{
			continue;
		}

		struct PreloadEntryBin
		{
			int32_t resType = 0;
			std::string name;
			uint8_t imgData[16] = {};
		};
		std::vector<PreloadEntryBin> kept;
		kept.reserve( static_cast<size_t>( numEntries ) );
		bool parseOk = true;
		bool modified = false;
		for( int32_t ei = 0; ei < numEntries; ++ei )
		{
			PreloadEntryBin e;
			if( !readBEI32( e.resType ) || !readDoomStr( e.name ) || pos + 16 > bytes.size() )
			{
				parseOk = false;
				break;
			}
			std::memcpy( e.imgData, bytes.data() + pos, 16 );
			pos += 16;

			if( e.resType == 1 && IsLegacyMeshExt( e.name ) ) // PRELOAD_MODEL
			{
				std::string mk = CanonicalAssetKey( e.name );
				if( succeededMeshKeys.find( mk ) != succeededMeshKeys.end() )
				{
					e.name = mk + ".glb";
					modified = true;
				}
			}
			else if( e.resType == 3 && IsLegacyAnimExt( e.name ) ) // PRELOAD_ANIM
			{
				std::string ak = CanonicalAssetKey( e.name );
				if( succeededAnimKeys.find( ak ) != succeededAnimKeys.end() )
				{
					modified = true;
					continue; // idAnimManager::Preload skips glTF anims (keyed by skeletonModel)
				}
			}
			kept.push_back( std::move( e ) );
		}
		if( !parseOk || pos != bytes.size() || !modified ) continue;

		std::vector<uint8_t> outBuf;
		outBuf.reserve( bytes.size() );
		auto writeBEI32 = [&]( int32_t v )
		{
			uint32_t u = 0;
			std::memcpy( &u, &v, sizeof( u ) );
			outBuf.push_back( static_cast<uint8_t>( ( u >> 24 ) & 0xFFu ) );
			outBuf.push_back( static_cast<uint8_t>( ( u >> 16 ) & 0xFFu ) );
			outBuf.push_back( static_cast<uint8_t>( ( u >> 8 ) & 0xFFu ) );
			outBuf.push_back( static_cast<uint8_t>( u & 0xFFu ) );
		};
		auto writeDoomStr = [&]( const std::string& s )
		{
			uint32_t len = static_cast<uint32_t>( s.size() );
			outBuf.push_back( static_cast<uint8_t>( len & 0xFFu ) );
			outBuf.push_back( static_cast<uint8_t>( ( len >> 8 ) & 0xFFu ) );
			outBuf.push_back( static_cast<uint8_t>( ( len >> 16 ) & 0xFFu ) );
			outBuf.push_back( static_cast<uint8_t>( ( len >> 24 ) & 0xFFu ) );
			outBuf.insert( outBuf.end(), s.begin(), s.end() );
		};

		writeBEI32( static_cast<int32_t>( kept.size() ) );
		writeDoomStr( manifestName );
		for( const PreloadEntryBin& e : kept )
		{
			writeBEI32( e.resType );
			writeDoomStr( e.name );
			outBuf.insert( outBuf.end(), e.imgData, e.imgData + 16 );
		}

		if( !ConvVfs::WriteDiskFile( ( outRoot / vp ).string(), outBuf.data(), outBuf.size() ) )
		{
			outReport.staticFailed++;
			outReport.errors.push_back( "Failed writing shadowed preload: " + vp );
		}
		else
		{
			outReport.preloadsWritten++;
		}
	}

	// 9. Write conversion manifest JSON
	{
		std::ostringstream oss;
		oss << "{\n";
		oss << "  \"stats\": {\n"
			<< "    \"staticConverted\": " << outReport.staticConverted << ",\n"
			<< "    \"staticSkippedEmpty\": " << outReport.staticSkippedEmpty << ",\n"
			<< "    \"staticFailed\": " << outReport.staticFailed << ",\n"
			<< "    \"skinnedConverted\": " << outReport.skinnedConverted << ",\n"
			<< "    \"skinnedFailed\": " << outReport.skinnedFailed << ",\n"
			<< "    \"embeddedClips\": " << outReport.embeddedClips << ",\n"
			<< "    \"animLibsWritten\": " << outReport.animLibsWritten << ",\n"
			<< "    \"sharedClips\": " << outReport.sharedClips << ",\n"
			<< "    \"animFailed\": " << outReport.animFailed << ",\n"
			<< "    \"orphanUnmatchedAnims\": " << outReport.orphanUnmatchedAnims << ",\n"
			<< "    \"camerasConverted\": " << outReport.camerasConverted << ",\n"
			<< "    \"camerasFailed\": " << outReport.camerasFailed << ",\n"
			<< "    \"camerasUnresolved\": " << outReport.camerasUnresolved << ",\n"
			<< "    \"defsWritten\": " << outReport.defsWritten << ",\n"
			<< "    \"preloadsWritten\": " << outReport.preloadsWritten << "\n"
			<< "  },\n";

		oss << "  \"staticModels\": [\n";
		bool firstStatic = true;
		for( size_t i = 0; i < staticPlans.size(); ++i )
		{
			if( !staticOk[i] ) continue;
			if( !firstStatic ) oss << ",\n";
			firstStatic = false;
			oss << "    {\"source\":\"" << EscapeJsonString( staticPlans[i].vfsPath ) << "\",\"glb\":\"" << EscapeJsonString( staticPlans[i].glbVpath ) << "\"}";
		}
		oss << "\n  ],\n";

		oss << "  \"skinnedModels\": [\n";
		bool firstSkinned = true;
		for( size_t i = 0; i < meshPlans.size(); ++i )
		{
			const auto& mp = meshPlans[i];
			if( mp.glbVpath.empty() ) continue;
			if( !firstSkinned ) oss << ",\n";
			firstSkinned = false;
			oss << "    {\"source\":\"" << EscapeJsonString( mp.meshVfsPath ) << "\",\"glb\":\"" << EscapeJsonString( mp.glbVpath )
				<< "\",\"skelHash\":\"" << FormatSkelHash16( mp.skelHash ) << "\",\"clips\":[";
			for( size_t c = 0; c < mp.embeddedAnimSources.size(); ++c )
			{
				oss << "{\"source\":\"" << EscapeJsonString( rawMd5AnimMap[mp.embeddedAnimSources[c]] )
					<< "\",\"clip\":\"" << EscapeJsonString( mp.embeddedClipNames[c] ) << "\"}";
				if( c + 1 < mp.embeddedAnimSources.size() ) oss << ",";
			}
			oss << "]}";
		}
		oss << "\n  ],\n";

		oss << "  \"animLibs\": [\n";
		bool firstLib = true;
		for( size_t i = 0; i < libList.size(); ++i )
		{
			if( !animLibOk[i] ) continue;
			const auto& lib = libList[i];
			if( !firstLib ) oss << ",\n";
			firstLib = false;
			oss << "    {\"glb\":\"" << EscapeJsonString( lib.glbVpath ) << "\",\"skelHash\":\"" << FormatSkelHash16( lib.skelHash ) << "\",\"clips\":[";
			for( size_t c = 0; c < lib.animSources.size(); ++c )
			{
				oss << "{\"source\":\"" << EscapeJsonString( rawMd5AnimMap[lib.animSources[c]] )
					<< "\",\"clip\":\"" << EscapeJsonString( lib.clipNames[c] ) << "\"}";
				if( c + 1 < lib.animSources.size() ) oss << ",";
			}
			oss << "]}";
		}
		oss << "\n  ],\n";

		oss << "  \"cameraModels\": [\n";
		bool firstCamera = true;
		for( size_t i = 0; i < cameraPlans.size(); ++i )
		{
			if( !cameraOk[i] ) continue;
			if( !firstCamera ) oss << ",\n";
			firstCamera = false;
			oss << "    {\"source\":\"" << EscapeJsonString( cameraPlans[i].vfsPath )
				<< "\",\"glb\":\"" << EscapeJsonString( cameraPlans[i].glbVpath )
				<< "\",\"isBinary\":" << ( cameraPlans[i].isBinary ? "true" : "false" ) << "}";
		}
		oss << "\n  ]\n";
		oss << "}\n";

		outReport.manifestPath = ( outRoot / "gltf_conversion_manifest.json" ).string();
		const std::string jsonStr = oss.str();
		if( !ConvVfs::WriteDiskFile( outReport.manifestPath, jsonStr.data(), jsonStr.size() ) )
		{
			outErr = "Failed to write manifest JSON: " + outReport.manifestPath;
			return false;
		}
	}

	return true;
}

} // namespace gltfconv
