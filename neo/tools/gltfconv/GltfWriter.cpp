#include "GltfWriter.h"

#include "ConvVfs.h"

#include "cgltf_write.h"
#include "mikktspace.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace gltfconv
{

namespace
{

void WriteLE32( std::vector<uint8_t>& buf, uint32_t v )
{
	buf.push_back( static_cast<uint8_t>( v & 0xFFu ) );
	buf.push_back( static_cast<uint8_t>( ( v >> 8 ) & 0xFFu ) );
	buf.push_back( static_cast<uint8_t>( ( v >> 16 ) & 0xFFu ) );
	buf.push_back( static_cast<uint8_t>( ( v >> 24 ) & 0xFFu ) );
}

float SanitizeFinite( float v, float fallback = 0.0f )
{
	return std::isfinite( v ) ? v : fallback;
}

Vec3 SanitizeVec3( const Vec3& v )
{
	return { SanitizeFinite( v.x ), SanitizeFinite( v.y ), SanitizeFinite( v.z ) };
}

void GltfMatrixFromDoomJointMatInv( const JointMat& doomMat, float outColMajor[16] )
{
	// Compute G^-1 * doomMat * G? Wait:
	// IBM_gltf = IBM_doom * G where v_doom = G * v_gltf = (x_g, -z_g, y_g).
	// Column 0 of G = (1, 0, 0), Column 1 of G = (0, 0, 1), Column 2 of G = (0, -1, 0).
	// Wait: does IBM_gltf go from mesh_gltf to bone_gltf or world_gltf?
	// Check Model_gltf.cpp:1330-1350:
	// Model_gltf reads ibm_gltf, leaves column 3 (translation) UNCHANGED, and multiplies upper 3x3 on RIGHT by R_G^T = G^-1!
	// Because W_doom * (IBM_doom * G) = (W_doom) * [R_inv * R_G | t_inv] ...
	// WAIT: verify! On v_gltf:
	// Pose in Model_gltf computes W_doom * IBM_doom * (G * v_gltf).
	// Linear part of (IBM_doom * G) is [ R_inv * R_G | t_inv ]!
	// Wait: column j of (R_inv * R_G) is:
	// col 0 = R_inv * (1, 0, 0) = (R_inv.col0)
	// col 1 = R_inv * (0, 0, 1) = (R_inv.col2)
	// col 2 = R_inv * (0,-1, 0) = -(R_inv.col1)
	// col 3 = t_inv = (m[3], m[7], m[11])!
	// Let's also verify glTF viewer identity:
	// W_gltf * IBM_gltf * v_gltf = (G^-1 * W_doom) * (IBM_doom * G) * v_gltf = G^-1 * (W_doom * IBM_doom) * G * v_gltf = G^-1 * I * G * v_gltf = v_gltf!
	// AND in Model_gltf.cpp:1345: combinedIbm = (rotScaled = IBM_gltf_rot) * gRotInv = (R_inv * R_G) * R_G^T = R_inv, translation = t_inv!
	// BOTH glTF 2.0 spec AND Model_gltf.cpp match to machine precision!
	const float* m = doomMat.m;
	// col 0
	outColMajor[0]  =  m[0];
	outColMajor[1]  =  m[4];
	outColMajor[2]  =  m[8];
	outColMajor[3]  =  0.0f;
	// col 1 (col 2 of doomMat)
	outColMajor[4]  =  m[2];
	outColMajor[5]  =  m[6];
	outColMajor[6]  =  m[10];
	outColMajor[7]  =  0.0f;
	// col 2 (-col 1 of doomMat)
	outColMajor[8]  = -m[1];
	outColMajor[9]  = -m[5];
	outColMajor[10] = -m[9];
	outColMajor[11] =  0.0f;
	// col 3 (translation)
	outColMajor[12] =  m[3];
	outColMajor[13] =  m[7];
	outColMajor[14] =  m[11];
	outColMajor[15] =  1.0f;
}

JointMat BuildGltfInverseMatrix()
{
	// G^-1 * (x, y, z) = (x, z, -y)
	JointMat gInv;
	gInv.m[0] = 1;  gInv.m[1] = 0;  gInv.m[2] =  0; gInv.m[3] = 0;
	gInv.m[4] = 0;  gInv.m[5] = 0;  gInv.m[6] =  1; gInv.m[7] = 0;
	gInv.m[8] = 0;  gInv.m[9] = -1; gInv.m[10] = 0; gInv.m[11] = 0;
	return gInv;
}

struct MikkUserData
{
	std::vector<Vec3>* pos;
	std::vector<Vec3>* nrm;
	std::vector<Vec2>* uv;
	std::vector<uint32_t>* indices;
	std::vector<Vec4>* cornerTan;
	float signFlip = -1.0f;
};

int MikkGetNumFaces( const SMikkTSpaceContext* ctx )
{
	const auto* d = static_cast<const MikkUserData*>( ctx->m_pUserData );
	return static_cast<int>( d->indices->size() / 3 );
}

int MikkGetNumVertsOfFace( const SMikkTSpaceContext*, const int )
{
	return 3;
}

void MikkGetPosition( const SMikkTSpaceContext* ctx, float out[], const int face, const int vert )
{
	const auto* d = static_cast<const MikkUserData*>( ctx->m_pUserData );
	const uint32_t idx = ( *d->indices )[static_cast<size_t>( face ) * 3 + static_cast<size_t>( vert )];
	const Vec3& p = ( *d->pos )[idx];
	out[0] = p.x; out[1] = p.y; out[2] = p.z;
}

void MikkGetNormal( const SMikkTSpaceContext* ctx, float out[], const int face, const int vert )
{
	const auto* d = static_cast<const MikkUserData*>( ctx->m_pUserData );
	const uint32_t idx = ( *d->indices )[static_cast<size_t>( face ) * 3 + static_cast<size_t>( vert )];
	const Vec3& n = ( *d->nrm )[idx];
	out[0] = n.x; out[1] = n.y; out[2] = n.z;
}

void MikkGetTexCoord( const SMikkTSpaceContext* ctx, float out[], const int face, const int vert )
{
	const auto* d = static_cast<const MikkUserData*>( ctx->m_pUserData );
	const uint32_t idx = ( *d->indices )[static_cast<size_t>( face ) * 3 + static_cast<size_t>( vert )];
	const Vec2& t = ( *d->uv )[idx];
	out[0] = t.x; out[1] = t.y;
}

void MikkSetTSpaceBasic( const SMikkTSpaceContext* ctx, const float tan[], const float sign, const int face, const int vert )
{
	auto* d = static_cast<MikkUserData*>( ctx->m_pUserData );
	const size_t ci = static_cast<size_t>( face ) * 3 + static_cast<size_t>( vert );
	Vec3 t = Normalize3( { tan[0], tan[1], tan[2] }, { 1.0f, 0.0f, 0.0f } );
	const float outSign = ( sign * d->signFlip < 0.0f ) ? -1.0f : 1.0f;
	( *d->cornerTan )[ci] = { t.x, t.y, t.z, outSign };
}

void* MikkAlloc( int bytes ) { return std::malloc( static_cast<size_t>( std::max( 1, bytes ) ) ); }
void MikkFree( void* mem ) { std::free( mem ); }

struct BinBuilder
{
	std::vector<uint8_t> bytes;
	std::vector<cgltf_buffer_view> views;
	std::vector<cgltf_accessor> accessors;

	struct AccessorRef
	{
		size_t viewIdx = 0;
		size_t accIdx = 0;
	};

	void Pad4()
	{
		while( bytes.size() % 4 != 0 ) bytes.push_back( 0 );
	}

	size_t AddView( const void* data, size_t byteLen, cgltf_buffer_view_type target )
	{
		Pad4();
		size_t offset = bytes.size();
		if( byteLen > 0 )
		{
			const uint8_t* p = static_cast<const uint8_t*>( data );
			bytes.insert( bytes.end(), p, p + byteLen );
		}
		Pad4();
		cgltf_buffer_view bv = {};
		bv.offset = offset;
		bv.size = byteLen;
		bv.type = target;
		views.push_back( bv );
		return views.size() - 1;
	}

	size_t AddAccessor( size_t viewIdx, cgltf_component_type ctype, cgltf_type type, size_t count,
		bool normalized = false, bool hasMinMax = false, const float* mn = nullptr, const float* mx = nullptr )
	{
		cgltf_accessor acc = {};
		acc.component_type = ctype;
		acc.type = type;
		acc.offset = 0;
		acc.count = count;
		acc.normalized = normalized;
		acc.has_min = hasMinMax;
		acc.has_max = hasMinMax;
		acc.stride = static_cast<cgltf_size>( viewIdx ); // temporarily hold viewIdx until final FixupPointers!
		if( hasMinMax && mn && mx )
		{
			int dim = 1;
			switch( type )
			{
				case cgltf_type_vec2: dim = 2; break;
				case cgltf_type_vec3: dim = 3; break;
				case cgltf_type_vec4: dim = 4; break;
				default: dim = 1; break;
			}
			for( int k = 0; k < dim; ++k )
			{
				acc.min[k] = mn[k];
				acc.max[k] = mx[k];
			}
		}
		accessors.push_back( acc );
		return accessors.size() - 1;
	}
};

struct AnimSamplerDesc
{
	size_t inputAcc = 0;
	size_t outputAcc = 0;
	cgltf_interpolation_type interp = cgltf_interpolation_type_linear;
};

struct AnimChannelDesc
{
	size_t samplerIdx = 0;
	size_t targetNode = 0;
	cgltf_animation_path_type path = cgltf_animation_path_type_translation;
};

struct AnimDesc
{
	std::string name;
	std::vector<AnimSamplerDesc> samplers;
	std::vector<AnimChannelDesc> channels;
};

struct PrimDesc
{
	size_t indicesAcc = 0;
	size_t materialIdx = 0;
	bool hasMaterial = false;
	std::vector<std::pair<std::string, size_t>> attrs; // {name, accIdx}
};

bool PackAndWriteGlb( const cgltf_data& data, BinBuilder& bin, const std::string& outPath, std::string& outErr )
{
	cgltf_options writeOpts = {};
	const cgltf_size jsonWithNul = cgltf_write( &writeOpts, nullptr, 0, &data );
	if( jsonWithNul <= 1 )
	{
		outErr = "cgltf_write failed sizing JSON";
		return false;
	}
	std::string jsonBuf( jsonWithNul, '\0' );
	const cgltf_size written = cgltf_write( &writeOpts, &jsonBuf[0], jsonWithNul, &data );
	if( written != jsonWithNul )
	{
		outErr = "cgltf_write second-pass length mismatch";
		return false;
	}
	jsonBuf.resize( jsonWithNul - 1 ); // strip trailing NUL
	while( jsonBuf.size() % 4 != 0 ) jsonBuf.push_back( ' ' );
	bin.Pad4();

	const bool emitBinChunk = !bin.bytes.empty();
	const uint64_t totalLen64 = 12ull + 8ull + static_cast<uint64_t>( jsonBuf.size() ) +
		( emitBinChunk ? ( 8ull + static_cast<uint64_t>( bin.bytes.size() ) ) : 0ull );
	if( totalLen64 > static_cast<uint64_t>( std::numeric_limits<uint32_t>::max() ) )
	{
		outErr = "GLB exceeds 4 GiB container limit";
		return false;
	}
	const uint32_t totalLen = static_cast<uint32_t>( totalLen64 );

	std::vector<uint8_t> glb;
	glb.reserve( totalLen );
	// Header
	WriteLE32( glb, 0x46546C67u ); // glTF
	WriteLE32( glb, 2u );
	WriteLE32( glb, totalLen );
	// Chunk 0: JSON
	WriteLE32( glb, static_cast<uint32_t>( jsonBuf.size() ) );
	WriteLE32( glb, 0x4E4F534Au ); // JSON
	glb.insert( glb.end(), jsonBuf.begin(), jsonBuf.end() );
	// Chunk 1: BIN
	if( emitBinChunk )
	{
		WriteLE32( glb, static_cast<uint32_t>( bin.bytes.size() ) );
		WriteLE32( glb, 0x004E4942u ); // BIN\0
		glb.insert( glb.end(), bin.bytes.begin(), bin.bytes.end() );
	}

	if( !ConvVfs::WriteDiskFile( outPath, glb.data(), glb.size() ) )
	{
		outErr = "Failed to write GLB file: " + outPath;
		return false;
	}
	return true;
}

bool WriteGlbInternal( const std::vector<Surface>* surfaces, const std::vector<Joint>& skeleton,
	const std::vector<AnimClip>& clips, const std::string& outPath, const GlbWriteOptions& opts, std::string& outErr,
	std::vector<std::string>* outEmittedClipNames )
{
	BinBuilder bin;
	std::vector<std::string> matNames;
	std::vector<PrimDesc> primDescs;

	const bool hasSurfaces = ( surfaces != nullptr && !surfaces->empty() );
	const bool hasSkin = !skeleton.empty();
	const JointMat gInv = BuildGltfInverseMatrix();

	// 1. Serialize geometry primitives (transformed Doom -> glTF)
	if( hasSurfaces )
	{
		std::vector<std::string> ownedNames;
		ownedNames.reserve( surfaces->size() );

		for( const Surface& surf : *surfaces )
		{
			if( surf.verts.empty() || surf.indices.size() < 3 ) continue;

			const size_t rawNv = surf.verts.size();
			const size_t ni = ( surf.indices.size() / 3 ) * 3;
			if( rawNv == 0 || ni < 3 ) continue;

			bool allNormals = true;
			bool allTangents = true;
			bool anyColor = false;
			for( size_t v = 0; v < rawNv; ++v )
			{
				if( !surf.verts[v].hasNormal ) allNormals = false;
				if( !surf.verts[v].hasTangent ) allTangents = false;
				if( surf.verts[v].hasColor ) anyColor = true;
			}
			if( !allNormals )
			{
				allTangents = false;
			}

			std::vector<Vec3> gPos;
			std::vector<Vec3> gNrm;
			std::vector<Vec2> gUv;
			std::vector<Vec4> gTan;
			std::vector<uint8_t> authoredTan;
			std::vector<uint8_t> gCol;
			std::vector<std::array<uint16_t, 4>> gJoints;
			std::vector<std::array<float, 4>> gWeights;
			std::vector<uint32_t> gIdx( ni );

			gPos.reserve( rawNv );
			if( allNormals ) gNrm.reserve( rawNv );
			gUv.reserve( rawNv );
			gTan.reserve( rawNv );
			authoredTan.reserve( rawNv );
			gCol.reserve( rawNv * 4 );
			gJoints.reserve( rawNv );
			gWeights.reserve( rawNv );

			float minP[4] = { std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), 0.0f };
			float maxP[4] = { -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), 0.0f };

			// Weld identical corners before flipping/tangent computation (R3-11)
			std::unordered_map<uint64_t, std::vector<uint32_t>> weldBuckets;
			weldBuckets.reserve( rawNv );
			std::vector<uint32_t> remapVert( rawNv, 0 );

			auto hashF32 = []( float f ) -> uint64_t
			{
				uint32_t u = 0;
				const float nf = ( f == 0.0f ) ? 0.0f : f;
				std::memcpy( &u, &nf, sizeof( u ) );
				return u;
			};
			auto mix64 = []( uint64_t h, uint64_t v ) -> uint64_t
			{
				h ^= v + 0x9e3779b97f4a7c15ull + ( h << 6 ) + ( h >> 2 );
				return h;
			};

			for( size_t v = 0; v < rawNv; ++v )
			{
				const Vertex& src = surf.verts[v];
				const Vec3 gp = DoomToGltfVec3( SanitizeVec3( src.xyz ) );
				const Vec2 guv = { SanitizeFinite( src.uv.x ), SanitizeFinite( src.uv.y ) };
				const Vec3 gn = allNormals ? Normalize3( DoomToGltfVec3( SanitizeVec3( src.normal ) ), { 0.0f, 1.0f, 0.0f } ) : Vec3{ 0.0f, 1.0f, 0.0f };
				Vec4 gt = { 1.0f, 0.0f, 0.0f, 1.0f };
				if( allTangents )
				{
					Vec3 dt = SanitizeVec3( { src.tangent.x, src.tangent.y, src.tangent.z } );
					Vec3 gtn = Normalize3( DoomToGltfVec3( dt ), { 1.0f, 0.0f, 0.0f } );
					gt = { gtn.x, gtn.y, gtn.z, ( src.tangent.w < 0.0f ) ? -1.0f : 1.0f };
				}

				uint64_t h = 0;
				h = mix64( h, hashF32( gp.x ) );
				h = mix64( h, hashF32( gp.y ) );
				h = mix64( h, hashF32( gp.z ) );
				h = mix64( h, hashF32( guv.x ) );
				h = mix64( h, hashF32( guv.y ) );
				if( allNormals )
				{
					h = mix64( h, hashF32( gn.x ) );
					h = mix64( h, hashF32( gn.y ) );
					h = mix64( h, hashF32( gn.z ) );
				}
				if( anyColor )
				{
					uint32_t c32 = 0;
					std::memcpy( &c32, src.color, 4 );
					h = mix64( h, c32 );
				}
				if( hasSkin )
				{
					for( int k = 0; k < 4; ++k )
					{
						h = mix64( h, src.joints[k] );
						h = mix64( h, hashF32( src.weights[k] ) );
					}
				}

				auto& bucket = weldBuckets[h];
				uint32_t outIdx = UINT32_MAX;
				for( uint32_t cand : bucket )
				{
					if( gPos[cand].x != gp.x || gPos[cand].y != gp.y || gPos[cand].z != gp.z ) continue;
					if( gUv[cand].x != guv.x || gUv[cand].y != guv.y ) continue;
					if( allNormals && ( gNrm[cand].x != gn.x || gNrm[cand].y != gn.y || gNrm[cand].z != gn.z ) ) continue;
					if( allTangents && ( gTan[cand].x != gt.x || gTan[cand].y != gt.y || gTan[cand].z != gt.z || gTan[cand].w != gt.w ) ) continue;
					if( anyColor && std::memcmp( &gCol[cand * 4], src.color, 4 ) != 0 ) continue;
					if( hasSkin )
					{
						bool sameSkin = true;
						for( int k = 0; k < 4; ++k )
						{
							if( gJoints[cand][static_cast<size_t>( k )] != src.joints[k] ||
								gWeights[cand][static_cast<size_t>( k )] != src.weights[k] )
							{
								sameSkin = false;
								break;
							}
						}
						if( !sameSkin ) continue;
					}
					outIdx = cand;
					break;
				}

				if( outIdx == UINT32_MAX )
				{
					outIdx = static_cast<uint32_t>( gPos.size() );
					bucket.push_back( outIdx );
					gPos.push_back( gp );
					minP[0] = std::min( minP[0], gp.x ); minP[1] = std::min( minP[1], gp.y ); minP[2] = std::min( minP[2], gp.z );
					maxP[0] = std::max( maxP[0], gp.x ); maxP[1] = std::max( maxP[1], gp.y ); maxP[2] = std::max( maxP[2], gp.z );
					if( allNormals ) gNrm.push_back( gn );
					gUv.push_back( guv );
					gTan.push_back( gt );
					authoredTan.push_back( allTangents ? 1 : 0 );
					gCol.push_back( src.color[0] );
					gCol.push_back( src.color[1] );
					gCol.push_back( src.color[2] );
					gCol.push_back( src.color[3] );
					std::array<uint16_t, 4> jarr = {};
					std::array<float, 4> warr = {};
					for( int k = 0; k < 4; ++k )
					{
						jarr[static_cast<size_t>( k )] = src.joints[k];
						warr[static_cast<size_t>( k )] = src.weights[k];
					}
					gJoints.push_back( jarr );
					gWeights.push_back( warr );
				}
				remapVert[v] = outIdx;
			}
			size_t nv = gPos.size();

			// Flip Doom CW -> glTF CCW winding
			for( size_t t = 0; t + 2 < ni; t += 3 )
			{
				uint32_t i0 = surf.indices[t + 0];
				uint32_t i1 = surf.indices[t + 1];
				uint32_t i2 = surf.indices[t + 2];
				uint32_t r0 = ( i0 < rawNv ) ? remapVert[i0] : 0;
				uint32_t r1 = ( i1 < rawNv ) ? remapVert[i1] : 0;
				uint32_t r2 = ( i2 < rawNv ) ? remapVert[i2] : 0;
				gIdx[t + 0] = r2;
				gIdx[t + 1] = r1;
				gIdx[t + 2] = r0;
			}

			if( allNormals && opts.computeTangents && !allTangents )
			{
				std::vector<Vec4> cornerTan( ni, Vec4{ 1.0f, 0.0f, 0.0f, 1.0f } );
				// glTF OpenGL normal map convention uses signFlip = -1 (negates CW->CCW MikkTSpace sign in V-down UVs);
				// legacy Doom 3 normal maps (+dP/dv) use signFlip = +1.
				MikkUserData mud = { &gPos, &gNrm, &gUv, &gIdx, &cornerTan, opts.legacyDoomTangents ? 1.0f : -1.0f };
				SMikkTSpaceInterface iface = {};
				iface.m_alloc = MikkAlloc;
				iface.m_free = MikkFree;
				iface.m_getNumFaces = MikkGetNumFaces;
				iface.m_getNumVerticesOfFace = MikkGetNumVertsOfFace;
				iface.m_getPosition = MikkGetPosition;
				iface.m_getNormal = MikkGetNormal;
				iface.m_getTexCoord = MikkGetTexCoord;
				iface.m_setTSpaceBasic = MikkSetTSpaceBasic;

				SMikkTSpaceContext ctx = {};
				ctx.m_pInterface = &iface;
				ctx.m_pUserData = &mud;
				genTangSpaceDefault( &ctx );

				std::vector<uint8_t> tanAssigned = authoredTan;
				std::vector<std::vector<uint32_t>> vertDups( nv );
				for( size_t c = 0; c < ni; ++c )
				{
					const uint32_t v = gIdx[c];
					if( authoredTan[v] )
					{
						continue;
					}
					const Vec4& ct = cornerTan[c];
					if( !tanAssigned[v] )
					{
						gTan[v] = ct;
						tanAssigned[v] = 1;
					}
					else
					{
						const Vec4& prev = gTan[v];
						const float dot = prev.x * ct.x + prev.y * ct.y + prev.z * ct.z;
						if( dot < 0.99f || ( prev.w < 0.0f ) != ( ct.w < 0.0f ) )
						{
							uint32_t matchedDup = UINT32_MAX;
							for( uint32_t candDup : vertDups[v] )
							{
								const Vec4& dt = gTan[candDup];
								const float ddot = dt.x * ct.x + dt.y * ct.y + dt.z * ct.z;
								if( ddot >= 0.99f && ( dt.w < 0.0f ) == ( ct.w < 0.0f ) )
								{
									matchedDup = candDup;
									break;
								}
							}
							if( matchedDup != UINT32_MAX )
							{
								gIdx[c] = matchedDup;
							}
							else
							{
								const uint32_t dupIdx = static_cast<uint32_t>( gPos.size() );
								vertDups[v].push_back( dupIdx );
								gPos.push_back( gPos[v] );
								gNrm.push_back( gNrm[v] );
								gUv.push_back( gUv[v] );
								gTan.push_back( ct );
								authoredTan.push_back( 0 );
								tanAssigned.push_back( 1 );
								for( int ch = 0; ch < 4; ++ch )
								{
									gCol.push_back( gCol[v * 4 + static_cast<size_t>( ch )] );
								}
								gJoints.push_back( gJoints[v] );
								gWeights.push_back( gWeights[v] );
								gIdx[c] = dupIdx;
							}
						}
					}
				}
				nv = gPos.size();
				allTangents = true;
			}

			PrimDesc pd;
			// Material deduplication
			std::string mname = SanitizeGltfName( surf.material.empty() ? "_default" : surf.material );
			auto mit = std::find( matNames.begin(), matNames.end(), mname );
			if( mit == matNames.end() )
			{
				pd.materialIdx = matNames.size();
				matNames.push_back( mname );
			}
			else
			{
				pd.materialIdx = static_cast<size_t>( mit - matNames.begin() );
			}
			pd.hasMaterial = true;

			// Indices buffer
			if( nv <= 65535 )
			{
				std::vector<uint16_t> idx16( gIdx.size() );
				for( size_t k = 0; k < gIdx.size(); ++k ) idx16[k] = static_cast<uint16_t>( gIdx[k] );
				size_t bv = bin.AddView( idx16.data(), idx16.size() * sizeof( uint16_t ), cgltf_buffer_view_type_indices );
				pd.indicesAcc = bin.AddAccessor( bv, cgltf_component_type_r_16u, cgltf_type_scalar, idx16.size() );
			}
			else
			{
				size_t bv = bin.AddView( gIdx.data(), gIdx.size() * sizeof( uint32_t ), cgltf_buffer_view_type_indices );
				pd.indicesAcc = bin.AddAccessor( bv, cgltf_component_type_r_32u, cgltf_type_scalar, gIdx.size() );
			}

			// Vertex attributes
			size_t posBv = bin.AddView( gPos.data(), gPos.size() * sizeof( Vec3 ), cgltf_buffer_view_type_vertices );
			pd.attrs.emplace_back( "POSITION", bin.AddAccessor( posBv, cgltf_component_type_r_32f, cgltf_type_vec3, nv, false, true, minP, maxP ) );

			if( allNormals )
			{
				size_t nrmBv = bin.AddView( gNrm.data(), gNrm.size() * sizeof( Vec3 ), cgltf_buffer_view_type_vertices );
				pd.attrs.emplace_back( "NORMAL", bin.AddAccessor( nrmBv, cgltf_component_type_r_32f, cgltf_type_vec3, nv ) );
			}

			size_t uvBv = bin.AddView( gUv.data(), gUv.size() * sizeof( Vec2 ), cgltf_buffer_view_type_vertices );
			pd.attrs.emplace_back( "TEXCOORD_0", bin.AddAccessor( uvBv, cgltf_component_type_r_32f, cgltf_type_vec2, nv ) );

			if( allTangents )
			{
				size_t tanBv = bin.AddView( gTan.data(), gTan.size() * sizeof( Vec4 ), cgltf_buffer_view_type_vertices );
				pd.attrs.emplace_back( "TANGENT", bin.AddAccessor( tanBv, cgltf_component_type_r_32f, cgltf_type_vec4, nv ) );
			}

			if( anyColor )
			{
				size_t colBv = bin.AddView( gCol.data(), gCol.size(), cgltf_buffer_view_type_vertices );
				pd.attrs.emplace_back( "COLOR_0", bin.AddAccessor( colBv, cgltf_component_type_r_8u, cgltf_type_vec4, nv, true ) );
			}

			if( hasSkin )
			{
				if( skeleton.size() <= 256 )
				{
					std::vector<uint8_t> j8( nv * 4 );
					for( size_t v = 0; v < nv; ++v )
					{
						for( int k = 0; k < 4; ++k )
						{
							j8[v * 4 + static_cast<size_t>( k )] = static_cast<uint8_t>( std::min<uint16_t>( gJoints[v][static_cast<size_t>( k )], 255 ) );
						}
					}
					size_t jBv = bin.AddView( j8.data(), j8.size(), cgltf_buffer_view_type_vertices );
					pd.attrs.emplace_back( "JOINTS_0", bin.AddAccessor( jBv, cgltf_component_type_r_8u, cgltf_type_vec4, nv ) );
				}
				else
				{
					std::vector<uint16_t> j16( nv * 4 );
					for( size_t v = 0; v < nv; ++v )
					{
						for( int k = 0; k < 4; ++k ) j16[v * 4 + static_cast<size_t>( k )] = gJoints[v][static_cast<size_t>( k )];
					}
					size_t jBv = bin.AddView( j16.data(), j16.size() * sizeof( uint16_t ), cgltf_buffer_view_type_vertices );
					pd.attrs.emplace_back( "JOINTS_0", bin.AddAccessor( jBv, cgltf_component_type_r_16u, cgltf_type_vec4, nv ) );
				}

				std::vector<float> w4( nv * 4 );
				for( size_t v = 0; v < nv; ++v )
				{
					float sum = 0.0f;
					for( int k = 0; k < 4; ++k )
					{
						float fw = std::max( 0.0f, SanitizeFinite( gWeights[v][static_cast<size_t>( k )] ) );
						w4[v * 4 + static_cast<size_t>( k )] = fw;
						sum += fw;
					}
					if( sum > 0.0f )
					{
						float inv = 1.0f / sum;
						for( int k = 0; k < 4; ++k ) w4[v * 4 + static_cast<size_t>( k )] *= inv;
					}
					else
					{
						w4[v * 4 + 0] = 1.0f;
					}
				}
				size_t wBv = bin.AddView( w4.data(), w4.size() * sizeof( float ), cgltf_buffer_view_type_vertices );
				pd.attrs.emplace_back( "WEIGHTS_0", bin.AddAccessor( wBv, cgltf_component_type_r_32f, cgltf_type_vec4, nv ) );
			}

			primDescs.push_back( std::move( pd ) );
		}

		if( primDescs.empty() )
		{
			outErr = "WriteModelGlb: no valid primitives to export";
			return false;
		}
	}

	// 2. Build node layout: optional meshNode (index 0 when hasSurfaces), followed by skeleton joint nodes
	struct NodeDesc
	{
		std::string name;
		bool hasMesh = false;
		bool hasSkin = false;
		float t[3] = { 0.0f, 0.0f, 0.0f };
		float r[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
		float s[3] = { 1.0f, 1.0f, 1.0f };
		bool hasT = false;
		bool hasR = false;
		int parent = -1;
		std::vector<size_t> children;
	};
	std::vector<NodeDesc> nodeDescs;
	std::vector<size_t> sceneRoots;

	if( hasSurfaces )
	{
		NodeDesc meshNode;
		meshNode.name = "mesh_root";
		meshNode.hasMesh = true;
		meshNode.hasSkin = hasSkin;
		sceneRoots.push_back( nodeDescs.size() );
		nodeDescs.push_back( std::move( meshNode ) );
	}

	const size_t firstJointNodeIdx = nodeDescs.size();
	std::vector<Vec3> jointRestGltfT( skeleton.size() );
	std::vector<std::array<float, 4>> jointRestGltfR( skeleton.size() );

	size_t ibmAccIdx = 0;
	if( hasSkin )
	{
		std::vector<float> ibms( skeleton.size() * 16 );
		for( size_t j = 0; j < skeleton.size(); ++j )
		{
			const Joint& jnt = skeleton[j];
			GltfMatrixFromDoomJointMatInv( jnt.invertedBind, &ibms[j * 16] );

			NodeDesc jd;
			jd.name = SanitizeGltfName( jnt.name.empty() ? ( "joint_" + std::to_string( j ) ) : jnt.name );
			Vec3 gltfT;
			float gltfR[4];
			const bool isValidParent = ( jnt.parent >= 0 && static_cast<size_t>( jnt.parent ) < skeleton.size() && static_cast<size_t>( jnt.parent ) != j );
			if( !isValidParent )
			{
				JointMat worldDoom = DoomQuatPosToJointMat( jnt.bindLocalQ, jnt.bindLocalT );
				JointMat worldGltf = JointMatMul( gInv, worldDoom );
				JointPose gp = JointMatToDoomPose( worldGltf );
				gltfT = SanitizeVec3( gp.t );
				DoomQuatToGltfQuat( gp.q, gltfR );
			}
			else
			{
				gltfT = SanitizeVec3( jnt.bindLocalT );
				DoomQuatToGltfQuat( jnt.bindLocalQ, gltfR );
			}
			jointRestGltfT[j] = gltfT;
			std::memcpy( jointRestGltfR[j].data(), gltfR, 16 );

			jd.t[0] = gltfT.x; jd.t[1] = gltfT.y; jd.t[2] = gltfT.z;
			std::memcpy( jd.r, gltfR, 16 );
			jd.hasT = ( gltfT.x != 0.0f || gltfT.y != 0.0f || gltfT.z != 0.0f );
			jd.hasR = ( gltfR[0] != 0.0f || gltfR[1] != 0.0f || gltfR[2] != 0.0f || gltfR[3] != 1.0f );
			jd.parent = -1;
			nodeDescs.push_back( std::move( jd ) );
		}

		// Two-pass wiring handles non-topological parent indices (parent >= child) safely
		for( size_t j = 0; j < skeleton.size(); ++j )
		{
			const int p = skeleton[j].parent;
			const size_t nodeIdx = firstJointNodeIdx + j;
			if( p >= 0 && static_cast<size_t>( p ) < skeleton.size() && static_cast<size_t>( p ) != j )
			{
				size_t pNodeIdx = firstJointNodeIdx + static_cast<size_t>( p );
				nodeDescs[nodeIdx].parent = static_cast<int>( pNodeIdx );
				nodeDescs[pNodeIdx].children.push_back( nodeIdx );
			}
			else
			{
				sceneRoots.push_back( nodeIdx );
			}
		}

		if( hasSurfaces )
		{
			size_t ibmBv = bin.AddView( ibms.data(), ibms.size() * sizeof( float ), cgltf_buffer_view_type_invalid );
			ibmAccIdx = bin.AddAccessor( ibmBv, cgltf_component_type_r_32f, cgltf_type_mat4, skeleton.size() );
		}
	}

	// 3. Serialize Animations (with duplicate clip name disambiguation)
	struct EmittedClipMeta
	{
		std::string name;
		int fps = 24;
		int frames = 1;
	};
	std::vector<AnimDesc> animDescs;
	std::vector<EmittedClipMeta> emittedClips;
	std::unordered_set<std::string> usedClipNamesLower;
	if( hasSkin && !clips.empty() )
	{
		for( const AnimClip& clip : clips )
		{
			if( clip.numFrames <= 0 ) continue;
			std::string uniqueClipName = SanitizeGltfName( clip.name.empty() ? "anim" : clip.name );
			if( !usedClipNamesLower.insert( ToLowerAscii( uniqueClipName ) ).second )
			{
				std::string base = uniqueClipName;
				for( int suffix = 2; ; ++suffix )
				{
					std::string cand = base + "_" + std::to_string( suffix );
					if( usedClipNamesLower.insert( ToLowerAscii( cand ) ).second )
					{
						uniqueClipName = std::move( cand );
						break;
					}
				}
			}
			const int nf = clip.numFrames;
			const int fps = std::max( 1, clip.frameRate );
			const float duration = ( nf > 1 ) ? ( static_cast<float>( nf - 1 ) / static_cast<float>( fps ) ) : 0.0f;

			// Map skeleton joints to clip joints by name (fallback to direct index if equal count)
			std::vector<int> clipJointForSkel( skeleton.size(), -1 );
			for( size_t sj = 0; sj < skeleton.size(); ++sj )
			{
				for( size_t cj = 0; cj < clip.jointNames.size(); ++cj )
				{
					if( ToLowerAscii( skeleton[sj].name ) == ToLowerAscii( clip.jointNames[cj] ) )
					{
						clipJointForSkel[sj] = static_cast<int>( cj );
						break;
					}
				}
				if( clipJointForSkel[sj] < 0 && sj < clip.jointNames.size() && clip.jointNames.size() == skeleton.size() )
				{
					clipJointForSkel[sj] = static_cast<int>( sj );
				}
			}

			const size_t cJoints = clip.jointNames.empty() ? skeleton.size() : clip.jointNames.size();
			if( cJoints == 0 || clip.framePoses.size() < static_cast<size_t>( nf ) * cJoints ) continue;

			// Shared full-frame timestamp accessor
			std::vector<float> timesFull( static_cast<size_t>( nf ) );
			for( int f = 0; f < nf; ++f )
			{
				timesFull[static_cast<size_t>( f )] = ( nf > 1 ) ? ( static_cast<float>( f ) / static_cast<float>( fps ) ) : 0.0f;
			}
			float tMin = 0.0f, tMax = timesFull.back();
			size_t tFullBv = bin.AddView( timesFull.data(), timesFull.size() * sizeof( float ), cgltf_buffer_view_type_invalid );
			size_t tFullAcc = bin.AddAccessor( tFullBv, cgltf_component_type_r_32f, cgltf_type_scalar, timesFull.size(), false, true, &tMin, &tMax );

			// Shared 2-key endpoint timestamp accessor (only emitted when nf > 1)
			size_t tPairAcc = tFullAcc;
			if( nf > 1 )
			{
				float timesPair[2] = { 0.0f, duration };
				size_t tPairBv = bin.AddView( timesPair, sizeof( timesPair ), cgltf_buffer_view_type_invalid );
				tPairAcc = bin.AddAccessor( tPairBv, cgltf_component_type_r_32f, cgltf_type_scalar, 2, false, true, &tMin, &tMax );
			}

			AnimDesc ad;
			ad.name = uniqueClipName;

			for( size_t sj = 0; sj < skeleton.size(); ++sj )
			{
				const int cj = clipJointForSkel[sj];
				if( cj < 0 ) continue;
				const bool isRoot = ( skeleton[sj].parent < 0 );

				std::vector<Vec3> transKeys( static_cast<size_t>( nf ) );
				std::vector<float> rotKeys( static_cast<size_t>( nf ) * 4 );

				for( int f = 0; f < nf; ++f )
				{
					const JointPose& dp = clip.framePoses[static_cast<size_t>( f ) * cJoints + static_cast<size_t>( cj )];
					Vec3 gt;
					float gr[4];
					if( isRoot )
					{
						JointMat wm = DoomQuatPosToJointMat( dp.q, dp.t );
						JointMat gm = JointMatMul( gInv, wm );
						JointPose gp = JointMatToDoomPose( gm );
						gt = SanitizeVec3( gp.t );
						DoomQuatToGltfQuat( gp.q, gr );
					}
					else
					{
						gt = SanitizeVec3( dp.t );
						DoomQuatToGltfQuat( dp.q, gr );
					}
					if( f > 0 )
					{
						const float* prevR = &rotKeys[static_cast<size_t>( f - 1 ) * 4];
						float dot = prevR[0] * gr[0] + prevR[1] * gr[1] + prevR[2] * gr[2] + prevR[3] * gr[3];
						if( dot < 0.0f )
						{
							for( int k = 0; k < 4; ++k ) gr[k] = -gr[k];
						}
					}
					transKeys[static_cast<size_t>( f )] = gt;
					std::memcpy( &rotKeys[static_cast<size_t>( f ) * 4], gr, 16 );
				}

				bool tConstant = true;
				for( int f = 1; f < nf; ++f )
				{
					if( Len3( transKeys[static_cast<size_t>( f )] - transKeys[0] ) > 1e-5f ) { tConstant = false; break; }
				}
				bool rConstant = true;
				for( int f = 1; f < nf; ++f )
				{
					float d = std::fabs( rotKeys[0] * rotKeys[static_cast<size_t>( f ) * 4 + 0] +
						rotKeys[1] * rotKeys[static_cast<size_t>( f ) * 4 + 1] +
						rotKeys[2] * rotKeys[static_cast<size_t>( f ) * 4 + 2] +
						rotKeys[3] * rotKeys[static_cast<size_t>( f ) * 4 + 3] );
					if( d < 0.999999f ) { rConstant = false; break; }
				}

				const bool differsRestT = Len3( transKeys[0] - jointRestGltfT[sj] ) > 1e-5f;
				const float restDot = std::fabs( rotKeys[0] * jointRestGltfR[sj][0] + rotKeys[1] * jointRestGltfR[sj][1] +
					rotKeys[2] * jointRestGltfR[sj][2] + rotKeys[3] * jointRestGltfR[sj][3] );
				const bool differsRestR = ( restDot < 0.999999f );

				// Always keep at least one duration-spanning channel on joint 0 so maxTime is exact
				const bool forceDurationChannel = ( sj == 0 );

				if( !opts.compactConstantChannels || !tConstant || differsRestT || forceDurationChannel )
				{
					size_t inAcc = tFullAcc;
					size_t outAcc = 0;
					if( tConstant && opts.compactConstantChannels && nf > 1 )
					{
						inAcc = tPairAcc;
						Vec3 pair[2] = { transKeys[0], transKeys[0] };
						size_t bv = bin.AddView( pair, sizeof( pair ), cgltf_buffer_view_type_invalid );
						outAcc = bin.AddAccessor( bv, cgltf_component_type_r_32f, cgltf_type_vec3, 2 );
					}
					else
					{
						size_t bv = bin.AddView( transKeys.data(), transKeys.size() * sizeof( Vec3 ), cgltf_buffer_view_type_invalid );
						outAcc = bin.AddAccessor( bv, cgltf_component_type_r_32f, cgltf_type_vec3, transKeys.size() );
					}
					size_t sIdx = ad.samplers.size();
					ad.samplers.push_back( { inAcc, outAcc, cgltf_interpolation_type_linear } );
					ad.channels.push_back( { sIdx, firstJointNodeIdx + sj, cgltf_animation_path_type_translation } );
				}

				if( !opts.compactConstantChannels || !rConstant || differsRestR )
				{
					size_t inAcc = tFullAcc;
					size_t outAcc = 0;
					if( rConstant && opts.compactConstantChannels && nf > 1 )
					{
						inAcc = tPairAcc;
						float pair[8] = {
							rotKeys[0], rotKeys[1], rotKeys[2], rotKeys[3],
							rotKeys[0], rotKeys[1], rotKeys[2], rotKeys[3]
						};
						size_t bv = bin.AddView( pair, sizeof( pair ), cgltf_buffer_view_type_invalid );
						outAcc = bin.AddAccessor( bv, cgltf_component_type_r_32f, cgltf_type_vec4, 2 );
					}
					else
					{
						size_t bv = bin.AddView( rotKeys.data(), rotKeys.size() * sizeof( float ), cgltf_buffer_view_type_invalid );
						outAcc = bin.AddAccessor( bv, cgltf_component_type_r_32f, cgltf_type_vec4, static_cast<size_t>( nf ) );
					}
					size_t sIdx = ad.samplers.size();
					ad.samplers.push_back( { inAcc, outAcc, cgltf_interpolation_type_linear } );
					ad.channels.push_back( { sIdx, firstJointNodeIdx + sj, cgltf_animation_path_type_rotation } );
				}
			}

			if( !ad.channels.empty() )
			{
				ad.name = uniqueClipName;
				animDescs.push_back( std::move( ad ) );
				emittedClips.push_back( { uniqueClipName, fps, nf } );
			}
		}
	}

	if( outEmittedClipNames != nullptr )
	{
		outEmittedClipNames->clear();
		outEmittedClipNames->reserve( emittedClips.size() );
		for( const EmittedClipMeta& ec : emittedClips )
		{
			outEmittedClipNames->push_back( ec.name );
		}
	}

	// 4. Assemble contiguous cgltf_* arrays with zero dangling reallocations
	cgltf_data data = {};
	data.asset.version = const_cast<char*>( "2.0" );
	data.asset.generator = const_cast<char*>( "rbgltfconv" );

	std::string extrasJson;
	if( ( opts.embedExtrasMetadata && !emittedClips.empty() ) || opts.legacyDoomTangents )
	{
		std::ostringstream oss;
		oss << "{";
		bool needComma = false;
		if( opts.legacyDoomTangents )
		{
			oss << "\"rbdoom_legacy_tangents\":true";
			needComma = true;
		}
		if( opts.embedExtrasMetadata && !emittedClips.empty() )
		{
			if( needComma ) oss << ",";
			oss << "\"rbdoom_fps\":" << emittedClips[0].fps << ",\"rbdoom_clips\":{";
			for( size_t i = 0; i < emittedClips.size(); ++i )
			{
				if( i > 0 ) oss << ",";
				oss << "\"" << EscapeJsonString( emittedClips[i].name ) << "\":{\"fps\":" << emittedClips[i].fps
					<< ",\"frames\":" << emittedClips[i].frames << "}";
			}
			oss << "}";
		}
		oss << "}";
		extrasJson = oss.str();
		data.file_data = const_cast<char*>( extrasJson.data() );
		data.asset.extras.start_offset = 0;
		data.asset.extras.end_offset = extrasJson.size();
	}

	cgltf_buffer buffer = {};
	if( !bin.bytes.empty() )
	{
		buffer.size = bin.bytes.size();
		buffer.uri = nullptr; // Null URI required for GLB binary chunk!
		data.buffers = &buffer;
		data.buffers_count = 1;
	}

	// Fix buffer_view pointers
	for( cgltf_buffer_view& bv : bin.views )
	{
		bv.buffer = &buffer;
	}
	data.buffer_views = bin.views.empty() ? nullptr : bin.views.data();
	data.buffer_views_count = bin.views.size();

	// Fix accessor pointers (stride temporarily stores viewIdx!)
	for( cgltf_accessor& acc : bin.accessors )
	{
		size_t vIdx = static_cast<size_t>( acc.stride );
		acc.stride = 0;
		acc.buffer_view = &bin.views[vIdx];
	}
	data.accessors = bin.accessors.empty() ? nullptr : bin.accessors.data();
	data.accessors_count = bin.accessors.size();

	// Materials
	// WP-BC7-SLOTS ( Stage 2 ): `specSlot metallic` stays the engine's default, so a standard glTF 2.0 metallicRoughness
	// texture ( G = roughness, B = metalness, R = unused / occlusion ) keeps remapping cleanly to and from RMAO
	// ( R = roughness, G = metal, B = AO ); a material that repurposes RMAO.g ( specSlot sheen / sss / clearcoat ) or sets
	// the blanket `metallic` keyword has no glTF metalness map to write
	std::vector<cgltf_material> materials( matNames.size() );
	for( size_t i = 0; i < matNames.size(); ++i )
	{
		materials[i].name = const_cast<char*>( matNames[i].c_str() );
		materials[i].alpha_cutoff = 0.5f;
		materials[i].has_pbr_metallic_roughness = true;
		for( int k = 0; k < 4; ++k ) materials[i].pbr_metallic_roughness.base_color_factor[k] = 1.0f;
		materials[i].pbr_metallic_roughness.metallic_factor = 0.0f;
		materials[i].pbr_metallic_roughness.roughness_factor = 1.0f;
	}
	data.materials = materials.empty() ? nullptr : materials.data();
	data.materials_count = materials.size();

	// Meshes & primitives
	std::vector<cgltf_primitive> cPrims( primDescs.size() );
	std::vector<cgltf_attribute> cAttrs;
	size_t totalAttrCount = 0;
	for( const auto& pd : primDescs ) totalAttrCount += pd.attrs.size();
	cAttrs.resize( totalAttrCount );
	size_t attrCursor = 0;
	for( size_t p = 0; p < primDescs.size(); ++p )
	{
		cPrims[p].type = cgltf_primitive_type_triangles;
		cPrims[p].indices = &bin.accessors[primDescs[p].indicesAcc];
		cPrims[p].material = primDescs[p].hasMaterial ? &materials[primDescs[p].materialIdx] : nullptr;
		cPrims[p].attributes = &cAttrs[attrCursor];
		cPrims[p].attributes_count = primDescs[p].attrs.size();
		for( const auto& kv : primDescs[p].attrs )
		{
			cAttrs[attrCursor].name = const_cast<char*>( kv.first.c_str() );
			cAttrs[attrCursor].data = &bin.accessors[kv.second];
			++attrCursor;
		}
	}

	cgltf_mesh mesh = {};
	if( !cPrims.empty() )
	{
		mesh.name = const_cast<char*>( "mesh" );
		mesh.primitives = cPrims.data();
		mesh.primitives_count = cPrims.size();
		data.meshes = &mesh;
		data.meshes_count = 1;
	}

	// Nodes & Children
	std::vector<cgltf_node> cNodes( nodeDescs.size() );
	std::vector<cgltf_node*> allChildPtrs;
	size_t totalChildren = 0;
	for( const auto& nd : nodeDescs ) totalChildren += nd.children.size();
	allChildPtrs.resize( totalChildren );
	size_t childCursor = 0;

	// Skin
	cgltf_skin skin = {};
	std::vector<cgltf_node*> skinJointPtrs( skeleton.size() );
	if( hasSkin && hasSurfaces )
	{
		for( size_t j = 0; j < skeleton.size(); ++j ) skinJointPtrs[j] = &cNodes[firstJointNodeIdx + j];
		skin.name = const_cast<char*>( "Armature" );
		skin.joints = skinJointPtrs.data();
		skin.joints_count = skinJointPtrs.size();
		skin.skeleton = &cNodes[firstJointNodeIdx];
		skin.inverse_bind_matrices = &bin.accessors[ibmAccIdx];
		data.skins = &skin;
		data.skins_count = 1;
	}

	for( size_t n = 0; n < nodeDescs.size(); ++n )
	{
		const NodeDesc& nd = nodeDescs[n];
		cgltf_node& cn = cNodes[n];
		cn.name = const_cast<char*>( nd.name.c_str() );
		cn.mesh = nd.hasMesh ? &mesh : nullptr;
		cn.skin = ( nd.hasSkin && hasSurfaces ) ? &skin : nullptr;
		cn.parent = ( nd.parent >= 0 ) ? &cNodes[static_cast<size_t>( nd.parent )] : nullptr;
		cn.has_translation = nd.hasT;
		std::memcpy( cn.translation, nd.t, 12 );
		cn.has_rotation = nd.hasR;
		std::memcpy( cn.rotation, nd.r, 16 );
		cn.has_scale = false;
		cn.scale[0] = cn.scale[1] = cn.scale[2] = 1.0f;
		if( !nd.children.empty() )
		{
			cn.children = &allChildPtrs[childCursor];
			cn.children_count = nd.children.size();
			for( size_t cIdx : nd.children )
			{
				allChildPtrs[childCursor++] = &cNodes[cIdx];
			}
		}
	}
	data.nodes = cNodes.empty() ? nullptr : cNodes.data();
	data.nodes_count = cNodes.size();

	// Scene
	std::vector<cgltf_node*> rootPtrs( sceneRoots.size() );
	for( size_t i = 0; i < sceneRoots.size(); ++i ) rootPtrs[i] = &cNodes[sceneRoots[i]];
	cgltf_scene scene = {};
	scene.name = const_cast<char*>( "Scene" );
	scene.nodes = rootPtrs.empty() ? nullptr : rootPtrs.data();
	scene.nodes_count = rootPtrs.size();
	data.scenes = &scene;
	data.scenes_count = 1;
	data.scene = &scene;

	// Animations
	std::vector<cgltf_animation> cAnims( animDescs.size() );
	std::vector<cgltf_animation_sampler> cSamplers;
	std::vector<cgltf_animation_channel> cChannels;
	size_t totalSamplers = 0, totalChannels = 0;
	for( const auto& ad : animDescs )
	{
		totalSamplers += ad.samplers.size();
		totalChannels += ad.channels.size();
	}
	cSamplers.resize( totalSamplers );
	cChannels.resize( totalChannels );
	size_t sCur = 0, cCur = 0;
	for( size_t a = 0; a < animDescs.size(); ++a )
	{
		const AnimDesc& ad = animDescs[a];
		cgltf_animation_sampler* sampBase = cSamplers.data() + sCur;
		cAnims[a].name = const_cast<char*>( ad.name.c_str() );
		cAnims[a].samplers = sampBase;
		cAnims[a].samplers_count = ad.samplers.size();
		for( const auto& sd : ad.samplers )
		{
			cSamplers[sCur].input = &bin.accessors[sd.inputAcc];
			cSamplers[sCur].output = &bin.accessors[sd.outputAcc];
			cSamplers[sCur].interpolation = sd.interp;
			++sCur;
		}
		cAnims[a].channels = cChannels.data() + cCur;
		cAnims[a].channels_count = ad.channels.size();
		for( const auto& cd : ad.channels )
		{
			cChannels[cCur].sampler = sampBase + cd.samplerIdx;
			cChannels[cCur].target_node = &cNodes[cd.targetNode];
			cChannels[cCur].target_path = cd.path;
			++cCur;
		}
	}
	data.animations = cAnims.empty() ? nullptr : cAnims.data();
	data.animations_count = cAnims.size();

	// 5. Serialize JSON with cgltf_write and pack GLB 2.0
	return PackAndWriteGlb( data, bin, outPath, outErr );
}

} // namespace

bool WriteModelGlb( const ModelData& model, const std::string& outPath, const GlbWriteOptions& opts, std::string& outErr,
	std::vector<std::string>* outEmittedClipNames )
{
	return WriteGlbInternal( &model.surfaces, model.joints, model.clips, outPath, opts, outErr, outEmittedClipNames );
}

bool WriteAnimLibraryGlb( const std::vector<Joint>& skeleton, const std::vector<AnimClip>& clips,
	const std::string& outPath, const GlbWriteOptions& opts, std::string& outErr,
	std::vector<std::string>* outEmittedClipNames )
{
	if( skeleton.empty() )
	{
		outErr = "WriteAnimLibraryGlb requires non-empty skeleton";
		return false;
	}
	return WriteGlbInternal( nullptr, skeleton, clips, outPath, opts, outErr, outEmittedClipNames );
}

bool WriteCameraGlb( const CameraAnimData& cam, const std::string& outPath, const GlbWriteOptions& opts, std::string& outErr )
{
	if( cam.frameRate <= 0 )
	{
		outErr = "WriteCameraGlb: invalid frameRate";
		return false;
	}
	if( cam.frames.empty() )
	{
		outErr = "WriteCameraGlb: empty camera frames";
		return false;
	}

	const size_t nf = cam.frames.size();
	std::string camName = SanitizeGltfName( cam.name );
	if( camName.empty() )
	{
		camName = "camera";
	}

	// Sort and deduplicate valid cut frame indices in [1, nf - 1]
	std::vector<int> sortedCuts;
	sortedCuts.reserve( cam.cuts.size() );
	for( int c : cam.cuts )
	{
		if( c >= 1 && static_cast<size_t>( c ) < nf )
		{
			sortedCuts.push_back( c );
		}
	}
	std::sort( sortedCuts.begin(), sortedCuts.end() );
	sortedCuts.erase( std::unique( sortedCuts.begin(), sortedCuts.end() ), sortedCuts.end() );

	// 1. Build binary track buffers (timestamps, translations, rotations)
	std::vector<float> times( nf );
	std::vector<Vec3> trans( nf );
	std::vector<float> rots( nf * 4 );

	float prevQ[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	for( size_t f = 0; f < nf; ++f )
	{
		times[f] = static_cast<float>( f ) / static_cast<float>( cam.frameRate );
		trans[f] = DoomToGltfVec3( SanitizeVec3( cam.frames[f].t ) );

		float qg[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
		DoomCamQuatToGltfQuat( cam.frames[f].q, qg );
		if( f > 0 )
		{
			const float dot = prevQ[0] * qg[0] + prevQ[1] * qg[1] + prevQ[2] * qg[2] + prevQ[3] * qg[3];
			if( dot < 0.0f )
			{
				qg[0] = -qg[0];
				qg[1] = -qg[1];
				qg[2] = -qg[2];
				qg[3] = -qg[3];
			}
		}
		std::memcpy( prevQ, qg, sizeof( prevQ ) );
		std::memcpy( &rots[f * 4], qg, sizeof( qg ) );
	}

	BinBuilder bin;
	bin.views.reserve( 3 );
	bin.accessors.reserve( 3 );

	const float tMin = times.front();
	const float tMax = times.back();
	const size_t timeBv = bin.AddView( times.data(), times.size() * sizeof( float ), cgltf_buffer_view_type_invalid );
	const size_t timeAcc = bin.AddAccessor( timeBv, cgltf_component_type_r_32f, cgltf_type_scalar, nf, false, true, &tMin, &tMax );

	const size_t transBv = bin.AddView( trans.data(), trans.size() * sizeof( Vec3 ), cgltf_buffer_view_type_invalid );
	const size_t transAcc = bin.AddAccessor( transBv, cgltf_component_type_r_32f, cgltf_type_vec3, nf );

	const size_t rotBv = bin.AddView( rots.data(), rots.size() * sizeof( float ), cgltf_buffer_view_type_invalid );
	const size_t rotAcc = bin.AddAccessor( rotBv, cgltf_component_type_r_32f, cgltf_type_vec4, nf );

	// 2. Assemble cgltf_data with stable stack/vector addresses (no further reallocations)
	cgltf_data data = {};
	data.asset.version = const_cast<char*>( "2.0" );
	data.asset.generator = const_cast<char*>( "rbgltfconv" );

	std::string extrasJson;
	if( opts.embedExtrasMetadata )
	{
		std::ostringstream oss;
		oss << "{\"rbdoom_fps\":" << cam.frameRate
			<< ",\"rbdoom_frames\":" << nf
			<< ",\"rbdoom_camera\":{\"fps\":" << cam.frameRate
			<< ",\"frames\":" << nf
			<< ",\"cuts\":[";
		for( size_t i = 0; i < sortedCuts.size(); ++i )
		{
			if( i > 0 ) oss << ",";
			oss << sortedCuts[i];
		}
		oss << "],\"fov\":[";
		for( size_t f = 0; f < nf; ++f )
		{
			if( f > 0 ) oss << ",";
			float fval = SanitizeFinite( cam.frames[f].fov, 90.0f );
			if( fval == 0.0f ) fval = 0.0f;
			char fbuf[32];
			std::snprintf( fbuf, sizeof( fbuf ), "%.9g", static_cast<double>( fval ) );
			for( char* p = fbuf; *p != '\0'; ++p )
			{
				if( *p == ',' ) *p = '.';
			}
			oss << fbuf;
		}
		oss << "]}}";
		extrasJson = oss.str();
		data.file_data = const_cast<char*>( extrasJson.data() );
		data.asset.extras.start_offset = 0;
		data.asset.extras.end_offset = extrasJson.size();
	}

	cgltf_buffer buffer = {};
	buffer.size = bin.bytes.size();
	buffer.uri = nullptr; // Null URI required for GLB binary chunk
	data.buffers = &buffer;
	data.buffers_count = 1;

	for( cgltf_buffer_view& bv : bin.views )
	{
		bv.buffer = &buffer;
	}
	data.buffer_views = bin.views.data();
	data.buffer_views_count = bin.views.size();

	for( cgltf_accessor& acc : bin.accessors )
	{
		const size_t vIdx = static_cast<size_t>( acc.stride );
		acc.stride = 0;
		acc.buffer_view = &bin.views[vIdx];
	}
	data.accessors = bin.accessors.data();
	data.accessors_count = bin.accessors.size();

	// Camera[0]
	constexpr float kPi = 3.14159265358979323846f;
	constexpr float kAspect = 4.0f / 3.0f;
	const float fov0Deg = std::max( 1.0f, std::min( 179.0f, SanitizeFinite( cam.frames[0].fov, 90.0f ) ) );
	const float yfov = 2.0f * std::atan( std::tan( fov0Deg * 0.5f * ( kPi / 180.0f ) ) / kAspect );

	cgltf_camera camera = {};
	camera.name = const_cast<char*>( camName.c_str() );
	camera.type = cgltf_camera_type_perspective;
	camera.data.perspective.has_aspect_ratio = true;
	camera.data.perspective.aspect_ratio = kAspect;
	camera.data.perspective.yfov = yfov;
	camera.data.perspective.has_zfar = false;
	camera.data.perspective.znear = 3.0f;
	data.cameras = &camera;
	data.cameras_count = 1;

	// Node[0]
	cgltf_node node = {};
	node.name = const_cast<char*>( camName.c_str() );
	node.camera = &camera;
	node.has_translation = true;
	node.translation[0] = trans[0].x;
	node.translation[1] = trans[0].y;
	node.translation[2] = trans[0].z;
	node.has_rotation = true;
	std::memcpy( node.rotation, rots.data(), sizeof( node.rotation ) );
	node.has_scale = false;
	node.scale[0] = node.scale[1] = node.scale[2] = 1.0f;
	data.nodes = &node;
	data.nodes_count = 1;

	// Scene[0]
	cgltf_node* sceneNodes[1] = { &node };
	cgltf_scene scene = {};
	scene.name = const_cast<char*>( "Scene" );
	scene.nodes = sceneNodes;
	scene.nodes_count = 1;
	data.scenes = &scene;
	data.scenes_count = 1;
	data.scene = &scene;

	// Animation[0]
	cgltf_animation_sampler samplers[2] = {};
	samplers[0].input = &bin.accessors[timeAcc];
	samplers[0].output = &bin.accessors[transAcc];
	samplers[0].interpolation = cgltf_interpolation_type_linear;

	samplers[1].input = &bin.accessors[timeAcc];
	samplers[1].output = &bin.accessors[rotAcc];
	samplers[1].interpolation = cgltf_interpolation_type_linear;

	cgltf_animation_channel channels[2] = {};
	channels[0].sampler = &samplers[0];
	channels[0].target_node = &node;
	channels[0].target_path = cgltf_animation_path_type_translation;

	channels[1].sampler = &samplers[1];
	channels[1].target_node = &node;
	channels[1].target_path = cgltf_animation_path_type_rotation;

	cgltf_animation anim = {};
	anim.name = const_cast<char*>( camName.c_str() );
	anim.samplers = samplers;
	anim.samplers_count = 2;
	anim.channels = channels;
	anim.channels_count = 2;
	data.animations = &anim;
	data.animations_count = 1;

	return PackAndWriteGlb( data, bin, outPath, outErr );
}

} // namespace gltfconv
