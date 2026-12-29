#pragma once

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace gltfconv
{

struct Vec2
{
	float x = 0.0f;
	float y = 0.0f;
};

struct Vec3
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;

	Vec3 operator+( const Vec3& o ) const { return { x + o.x, y + o.y, z + o.z }; }
	Vec3 operator-( const Vec3& o ) const { return { x - o.x, y - o.y, z - o.z }; }
	Vec3 operator*( float s ) const { return { x * s, y * s, z * s }; }
};

struct Vec4
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
	float w = 0.0f;
};

struct Quat
{
	// Doom convention: idQuat(dx, dy, dz, dw).ToMat3() == glTF (-dx, -dy, -dz, dw)
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
	float w = 1.0f;
};

struct JointMat
{
	// 3x4 row-major matrix matching Doom idJointMat
	float m[12] = {
		1, 0, 0, 0,
		0, 1, 0, 0,
		0, 0, 1, 0
	};
};

struct Bounds
{
	Vec3 min = { std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max() };
	Vec3 max = { -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max() };

	void Clear()
	{
		const float big = 1e30f;
		min = { big, big, big };
		max = { -big, -big, -big };
	}

	void AddPoint( const Vec3& p )
	{
		min.x = std::min( min.x, p.x );
		min.y = std::min( min.y, p.y );
		min.z = std::min( min.z, p.z );
		max.x = std::max( max.x, p.x );
		max.y = std::max( max.y, p.y );
		max.z = std::max( max.z, p.z );
	}

	bool IsValid() const
	{
		return min.x <= max.x && min.y <= max.y && min.z <= max.z;
	}
};

struct Vertex
{
	Vec3 xyz;
	Vec3 normal = { 0.0f, 0.0f, 1.0f };
	Vec2 uv = { 0.0f, 0.0f };
	Vec4 tangent = { 1.0f, 0.0f, 0.0f, 1.0f };
	uint8_t color[4] = { 255, 255, 255, 255 };
	uint16_t joints[4] = { 0, 0, 0, 0 };
	float weights[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	bool hasNormal = false;
	bool hasTangent = false;
	bool hasColor = false;
};

struct Surface
{
	std::string material = "_default";
	std::vector<Vertex> verts;
	std::vector<uint32_t> indices; // Doom CW triangle indices
};

struct Joint
{
	std::string name;
	int parent = -1;
	Vec3 bindLocalT = { 0.0f, 0.0f, 0.0f };
	Quat bindLocalQ = { 0.0f, 0.0f, 0.0f, 1.0f }; // Doom idQuat convention
	JointMat bindWorld;
	JointMat invertedBind;
};

struct JointPose
{
	Vec3 t = { 0.0f, 0.0f, 0.0f };
	Quat q = { 0.0f, 0.0f, 0.0f, 1.0f }; // Doom idQuat convention
};

struct AnimClip
{
	std::string name;
	std::string sourcePath;
	int frameRate = 24;
	int numFrames = 0;
	std::vector<std::string> jointNames;
	std::vector<int> jointParents;
	std::vector<JointPose> framePoses; // [numFrames * numJoints] local Doom pose
	Vec3 totalDelta = { 0.0f, 0.0f, 0.0f };
};

struct ModelData
{
	std::string sourcePath;
	std::vector<Surface> surfaces;
	std::vector<Joint> joints;
	std::vector<AnimClip> clips;
	Bounds bounds;

	void RecomputeBounds()
	{
		bounds.Clear();
		for( const Surface& s : surfaces )
		{
			for( const Vertex& v : s.verts )
			{
				bounds.AddPoint( v.xyz );
			}
		}
		if( !bounds.IsValid() )
		{
			bounds.min = { 0.0f, 0.0f, 0.0f };
			bounds.max = { 0.0f, 0.0f, 0.0f };
		}
	}
};

struct CameraFrame
{
	Vec3 t = { 0.0f, 0.0f, 0.0f };
	Quat q = { 0.0f, 0.0f, 0.0f, 1.0f }; // Doom idQuat convention (positive W canonical)
	float fov = 90.0f;
};

struct CameraAnimData
{
	std::string sourcePath;
	std::string name;
	int frameRate = 24;
	std::vector<int> cuts;
	std::vector<CameraFrame> frames;
};

// ============================================================================
// Math & Coordinate Helpers
// ============================================================================

inline float Dot3( const Vec3& a, const Vec3& b )
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 Cross3( const Vec3& a, const Vec3& b )
{
	return {
		a.y * b.z - a.z * b.y,
		a.z * b.x - a.x * b.z,
		a.x * b.y - a.y * b.x
	};
}

inline float Len3( const Vec3& v )
{
	return std::sqrt( Dot3( v, v ) );
}

inline Vec3 Normalize3( const Vec3& v, const Vec3& fallback = { 0.0f, 0.0f, 1.0f } )
{
	float l = Len3( v );
	if( l > 1e-8f && std::isfinite( l ) )
	{
		float inv = 1.0f / l;
		return { v.x * inv, v.y * inv, v.z * inv };
	}
	return fallback;
}

inline Quat NormalizeQuat( Quat q )
{
	float l = std::sqrt( q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w );
	if( l > 1e-8f && std::isfinite( l ) )
	{
		float inv = 1.0f / l;
		q.x *= inv;
		q.y *= inv;
		q.z *= inv;
		q.w *= inv;
	}
	else
	{
		q = { 0.0f, 0.0f, 0.0f, 1.0f };
	}
	return q;
}

inline Quat CanonicalizePositiveW( Quat q )
{
	q = NormalizeQuat( q );
	if( q.w < 0.0f )
	{
		q.x = -q.x;
		q.y = -q.y;
		q.z = -q.z;
		q.w = -q.w;
	}
	return q;
}

inline float CalcDoomQuatW( float x, float y, float z )
{
	return std::sqrt( std::fabs( 1.0f - ( x * x + y * y + z * z ) ) );
}

// blenderToDoomTransform G: v_doom = G * v_gltf = (x_g, -z_g, y_g), det = +1
// Inverse G^-1: v_gltf = G^-1 * v_doom = (x_d, z_d, -y_d)
inline Vec3 DoomToGltfVec3( const Vec3& d )
{
	return { d.x, d.z, -d.y };
}

inline Vec3 GltfToDoomVec3( const Vec3& g )
{
	return { g.x, -g.z, g.y };
}

inline JointMat DoomQuatPosToJointMat( const Quat& q, const Vec3& t )
{
	// Matches Doom idQuat::ToMat3 + idJointMat row-major layout
	const float x2 = q.x + q.x, y2 = q.y + q.y, z2 = q.z + q.z;
	const float xx = q.x * x2, xy = q.x * y2, xz = q.x * z2;
	const float yy = q.y * y2, yz = q.y * z2, zz = q.z * z2;
	const float wx = q.w * x2, wy = q.w * y2, wz = q.w * z2;

	JointMat jm;
	// Note idMat3 is transposed relative to idJointMat: idJointMat col k = idQuat::ToMat3().row[k]^T
	//Wait: idQuat::ToMat3() row 0 = (1-(yy+zz), xy-wz, xz+wy), stored transposed into idJointMat:
	// From Model_gltf / JointTransform.h:151-159:
	// jm.mat[0*4+0] = m[0][0] = 1-(yy+zz); jm.mat[0*4+1] = m[1][0] = xy+wz;     jm.mat[0*4+2] = m[2][0] = xz-wy;
	// jm.mat[1*4+0] = m[0][1] = xy-wz;     jm.mat[1*4+1] = m[1][1] = 1-(xx+zz); jm.mat[1*4+2] = m[2][1] = yz+wx;
	// jm.mat[2*4+0] = m[0][2] = xz+wy;     jm.mat[2*4+1] = m[1][2] = yz-wx;     jm.mat[2*4+2] = m[2][2] = 1-(xx+yy);
	jm.m[0]  = 1.0f - ( yy + zz ); jm.m[1]  = xy + wz;            jm.m[2]  = xz - wy;            jm.m[3]  = t.x;
	jm.m[4]  = xy - wz;            jm.m[5]  = 1.0f - ( xx + zz ); jm.m[6]  = yz + wx;            jm.m[7]  = t.y;
	jm.m[8]  = xz + wy;            jm.m[9]  = yz - wx;            jm.m[10] = 1.0f - ( xx + yy ); jm.m[11] = t.z;
	return jm;
}

inline JointPose JointMatToDoomPose( const JointMat& jm )
{
	// Matches JointTransform.cpp:37-90
	static const int next[3] = { 1, 2, 0 };
	const float* mat = jm.m;
	Quat q;
	float trace = mat[0] + mat[5] + mat[10];
	if( trace > 0.0f )
	{
		float t = trace + 1.0f;
		float s = 0.5f / std::sqrt( t );
		q.w = s * t;
		q.x = ( mat[6] - mat[9] ) * s;
		q.y = ( mat[8] - mat[2] ) * s;
		q.z = ( mat[1] - mat[4] ) * s;
	}
	else
	{
		int i = 0;
		if( mat[5] > mat[0] ) i = 1;
		if( mat[10] > mat[i * 4 + i] ) i = 2;
		int j = next[i];
		int k = next[j];
		float t = ( mat[i * 4 + i] - ( mat[j * 4 + j] + mat[k * 4 + k] ) ) + 1.0f;
		float s = 0.5f / std::sqrt( t );
		float* qp[4] = { &q.x, &q.y, &q.z, &q.w };
		*qp[i] = s * t;
		*qp[3] = ( mat[j * 4 + k] - mat[k * 4 + j] ) * s;
		*qp[j] = ( mat[i * 4 + j] + mat[j * 4 + i] ) * s;
		*qp[k] = ( mat[i * 4 + k] + mat[k * 4 + i] ) * s;
	}
	JointPose out;
	out.q = CanonicalizePositiveW( q );
	out.t = { mat[3], mat[7], mat[11] };
	return out;
}

inline JointMat JointMatMul( const JointMat& parent, const JointMat& local )
{
	// In Doom, world = parent * local (matching idJointMat child *= parent, where JointTransform.cpp does a * this!)
	// Wait: JointTransform.cpp:232 operator*=(a) computes result = a * (*this)!
	// Here JointMatMul(parent, local) computes parent * local cleanly as standard 3x4 affine product:
	JointMat out;
	const float* a = parent.m;
	const float* b = local.m;
	out.m[0]  = a[0] * b[0] + a[1] * b[4] + a[2]  * b[8];
	out.m[1]  = a[0] * b[1] + a[1] * b[5] + a[2]  * b[9];
	out.m[2]  = a[0] * b[2] + a[1] * b[6] + a[2]  * b[10];
	out.m[3]  = a[0] * b[3] + a[1] * b[7] + a[2]  * b[11] + a[3];

	out.m[4]  = a[4] * b[0] + a[5] * b[4] + a[6]  * b[8];
	out.m[5]  = a[4] * b[1] + a[5] * b[5] + a[6]  * b[9];
	out.m[6]  = a[4] * b[2] + a[5] * b[6] + a[6]  * b[10];
	out.m[7]  = a[4] * b[3] + a[5] * b[7] + a[6]  * b[11] + a[7];

	out.m[8]  = a[8] * b[0] + a[9] * b[4] + a[10] * b[8];
	out.m[9]  = a[8] * b[1] + a[9] * b[5] + a[10] * b[9];
	out.m[10] = a[8] * b[2] + a[9] * b[6] + a[10] * b[10];
	out.m[11] = a[8] * b[3] + a[9] * b[7] + a[10] * b[11] + a[11];
	return out;
}

inline JointMat JointMatInvRigid( const JointMat& jm )
{
	// Orthonormal transpose inverse (safe for rigid joint matrices)
	JointMat inv;
	const float* a = jm.m;
	inv.m[0] = a[0]; inv.m[1] = a[4]; inv.m[2]  = a[8];
	inv.m[4] = a[1]; inv.m[5] = a[5]; inv.m[6]  = a[9];
	inv.m[8] = a[2]; inv.m[9] = a[6]; inv.m[10] = a[10];
	inv.m[3]  = -( inv.m[0] * a[3] + inv.m[1] * a[7] + inv.m[2]  * a[11] );
	inv.m[7]  = -( inv.m[4] * a[3] + inv.m[5] * a[7] + inv.m[6]  * a[11] );
	inv.m[11] = -( inv.m[8] * a[3] + inv.m[9] * a[7] + inv.m[10] * a[11] );
	return inv;
}

inline JointMat OrthonormalizeJointMat( const JointMat& in )
{
	Vec3 c0 = { in.m[0], in.m[4], in.m[8] };
	Vec3 c1 = { in.m[1], in.m[5], in.m[9] };
	Vec3 e0 = Normalize3( c0, { 1.0f, 0.0f, 0.0f } );
	Vec3 ortho1 = c1 - e0 * Dot3( e0, c1 );
	Vec3 e1 = Normalize3( ortho1, { 0.0f, 1.0f, 0.0f } );
	if( Len3( ortho1 ) <= 1e-6f )
	{
		Vec3 axis = ( std::fabs( e0.x ) < 0.9f ) ? Vec3{ 1.0f, 0.0f, 0.0f } : Vec3{ 0.0f, 1.0f, 0.0f };
		e1 = Normalize3( axis - e0 * Dot3( e0, axis ), { 0.0f, 1.0f, 0.0f } );
	}
	Vec3 e2 = Normalize3( Cross3( e0, e1 ), { 0.0f, 0.0f, 1.0f } );
	JointMat out;
	out.m[0] = e0.x; out.m[1] = e1.x; out.m[2]  = e2.x; out.m[3]  = in.m[3];
	out.m[4] = e0.y; out.m[5] = e1.y; out.m[6]  = e2.y; out.m[7]  = in.m[7];
	out.m[8] = e0.z; out.m[9] = e1.z; out.m[10] = e2.z; out.m[11] = in.m[11];
	return out;
}

inline Vec3 TransformPointJointMat( const JointMat& jm, const Vec3& p )
{
	return {
		jm.m[0] * p.x + jm.m[1] * p.y + jm.m[2]  * p.z + jm.m[3],
		jm.m[4] * p.x + jm.m[5] * p.y + jm.m[6]  * p.z + jm.m[7],
		jm.m[8] * p.x + jm.m[9] * p.y + jm.m[10] * p.z + jm.m[11]
	};
}

inline Vec3 TransformNormalJointMat( const JointMat& jm, const Vec3& n )
{
	const Vec3 r0 = { jm.m[0], jm.m[1], jm.m[2] };
	const Vec3 r1 = { jm.m[4], jm.m[5], jm.m[6] };
	const Vec3 r2 = { jm.m[8], jm.m[9], jm.m[10] };
	const Vec3 c0 = Cross3( r1, r2 );
	const Vec3 c1 = Cross3( r2, r0 );
	const Vec3 c2 = Cross3( r0, r1 );
	const float det = Dot3( r0, c0 );
	const float sign = ( det < 0.0f ) ? -1.0f : 1.0f;
	const Vec3 tn = {
		Dot3( c0, n ) * sign,
		Dot3( c1, n ) * sign,
		Dot3( c2, n ) * sign
	};
	return Normalize3( tn, { 0.0f, 0.0f, 1.0f } );
}

inline void DoomQuatToGltfQuat( const Quat& dq, float outG[4] )
{
	Quat q = NormalizeQuat( dq );
	outG[0] = -q.x;
	outG[1] = -q.y;
	outG[2] = -q.z;
	outG[3] =  q.w;
}

inline Quat GltfQuatToDoomQuat( const float g[4] )
{
	return CanonicalizePositiveW( { -g[0], -g[1], -g[2], g[3] } );
}

inline void DoomCamQuatToGltfQuat( const Quat& dq, float outG[4] )
{
	const JointMat rDoom = DoomQuatPosToJointMat( NormalizeQuat( dq ), { 0.0f, 0.0f, 0.0f } );
	const Vec3 fd = { rDoom.m[0], rDoom.m[4], rDoom.m[8] };
	const Vec3 ld = { rDoom.m[1], rDoom.m[5], rDoom.m[9] };
	const Vec3 ud = { rDoom.m[2], rDoom.m[6], rDoom.m[10] };

	const Vec3 c0 = DoomToGltfVec3( { -ld.x, -ld.y, -ld.z } );
	const Vec3 c1 = DoomToGltfVec3( ud );
	const Vec3 c2 = DoomToGltfVec3( { -fd.x, -fd.y, -fd.z } );

	JointMat rGltf;
	rGltf.m[0] = c0.x; rGltf.m[1] = c1.x; rGltf.m[2]  = c2.x; rGltf.m[3]  = 0.0f;
	rGltf.m[4] = c0.y; rGltf.m[5] = c1.y; rGltf.m[6]  = c2.y; rGltf.m[7]  = 0.0f;
	rGltf.m[8] = c0.z; rGltf.m[9] = c1.z; rGltf.m[10] = c2.z; rGltf.m[11] = 0.0f;

	const Quat dqTmp = JointMatToDoomPose( OrthonormalizeJointMat( rGltf ) ).q;
	DoomQuatToGltfQuat( dqTmp, outG );
	const float len = std::sqrt( outG[0] * outG[0] + outG[1] * outG[1] + outG[2] * outG[2] + outG[3] * outG[3] );
	if( len > 1e-8f && std::isfinite( len ) )
	{
		const float inv = 1.0f / len;
		outG[0] *= inv;
		outG[1] *= inv;
		outG[2] *= inv;
		outG[3] *= inv;
	}
	else
	{
		outG[0] = 0.0f;
		outG[1] = 0.0f;
		outG[2] = 0.0f;
		outG[3] = 1.0f;
	}
}

inline Quat GltfCamQuatToDoomQuat( const float g[4] )
{
	const Quat dqTmp = GltfQuatToDoomQuat( g );
	const JointMat rGltf = DoomQuatPosToJointMat( dqTmp, { 0.0f, 0.0f, 0.0f } );
	const Vec3 c0 = { rGltf.m[0], rGltf.m[4], rGltf.m[8] };
	const Vec3 c1 = { rGltf.m[1], rGltf.m[5], rGltf.m[9] };
	const Vec3 c2 = { rGltf.m[2], rGltf.m[6], rGltf.m[10] };

	const Vec3 fd = GltfToDoomVec3( { -c2.x, -c2.y, -c2.z } );
	const Vec3 ld = GltfToDoomVec3( { -c0.x, -c0.y, -c0.z } );
	const Vec3 ud = GltfToDoomVec3( c1 );

	JointMat rDoom;
	rDoom.m[0] = fd.x; rDoom.m[1] = ld.x; rDoom.m[2]  = ud.x; rDoom.m[3]  = 0.0f;
	rDoom.m[4] = fd.y; rDoom.m[5] = ld.y; rDoom.m[6]  = ud.y; rDoom.m[7]  = 0.0f;
	rDoom.m[8] = fd.z; rDoom.m[9] = ld.z; rDoom.m[10] = ud.z; rDoom.m[11] = 0.0f;

	return JointMatToDoomPose( OrthonormalizeJointMat( rDoom ) ).q;
}

inline float F16toF32( uint16_t x )
{
	const int e = ( x & 32767 ) >> 10;
	const int m = x & 1023;
	const int s = ( x & 32768 ) ? -1 : 1;
	if( 0 < e && e < 31 )
	{
		return s * std::pow( 2.0f, static_cast<float>( e - 15 ) ) * ( 1.0f + static_cast<float>( m ) / 1024.0f );
	}
	if( m == 0 )
	{
		return s * 0.0f;
	}
	return s * std::pow( 2.0f, -14.0f ) * ( static_cast<float>( m ) / 1024.0f );
}

inline float VertexByteToFloat( uint8_t b )
{
	return ( static_cast<float>( b ) * ( 2.0f / 255.0f ) ) - 1.0f;
}

inline uint64_t Fnv1a64( const void* data, size_t len, uint64_t seed = 14695981039346656037ULL )
{
	const uint8_t* p = static_cast<const uint8_t*>( data );
	uint64_t h = seed;
	for( size_t i = 0; i < len; ++i )
	{
		h ^= p[i];
		h *= 1099511628211ULL;
	}
	return h;
}

inline std::string CanonicalPath( const std::string& raw )
{
	std::vector<std::string> parts;
	size_t i = 0;
	const size_t n = raw.size();
	while( i < n )
	{
		while( i < n && ( raw[i] == '/' || raw[i] == '\\' ) )
		{
			++i;
		}
		if( i >= n )
		{
			break;
		}
		size_t j = i;
		std::string seg;
		while( j < n && raw[j] != '/' && raw[j] != '\\' )
		{
			const unsigned char c = static_cast<unsigned char>( raw[j] );
			seg.push_back( static_cast<char>( std::tolower( c ) ) );
			++j;
		}
		i = j;
		if( seg.empty() || seg == "." )
		{
			continue;
		}
		if( seg == ".." )
		{
			if( parts.empty() )
			{
				// Reject path traversal outside virtual root
				return "";
			}
			parts.pop_back();
			continue;
		}
		parts.push_back( std::move( seg ) );
	}
	std::string out;
	for( size_t k = 0; k < parts.size(); ++k )
	{
		if( k > 0 )
		{
			out.push_back( '/' );
		}
		out += parts[k];
	}
	return out;
}

inline std::string EscapeJsonString( const std::string& s )
{
	std::string out;
	out.reserve( s.size() + 4 );
	for( unsigned char c : s )
	{
		switch( c )
		{
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\b': out += "\\b"; break;
			case '\f': out += "\\f"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if( c < 0x20 )
				{
					char buf[8];
					std::snprintf( buf, sizeof( buf ), "\\u%04x", static_cast<unsigned int>( c ) );
					out += buf;
				}
				else
				{
					out.push_back( static_cast<char>( c ) );
				}
				break;
		}
	}
	return out;
}

inline std::string SanitizeGltfName( const std::string& s )
{
	std::string out;
	out.reserve( s.size() );
	for( unsigned char c : s )
	{
		if( c == '\\' )
		{
			out.push_back( '/' );
		}
		else if( c == '"' || c < 0x20 )
		{
			out.push_back( '_' );
		}
		else
		{
			out.push_back( static_cast<char>( c ) );
		}
	}
	return out;
}

inline std::string TrimAscii( const std::string& s )
{
	size_t start = 0;
	while( start < s.size() && ( s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n' ) )
	{
		++start;
	}
	size_t end = s.size();
	while( end > start && ( s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n' ) )
	{
		--end;
	}
	return s.substr( start, end - start );
}

inline std::string ToLowerAscii( std::string s )
{
	for( char& c : s )
	{
		c = static_cast<char>( std::tolower( static_cast<unsigned char>( c ) ) );
	}
	return s;
}

inline std::string FileExtensionLower( const std::string& p )
{
	size_t slash = p.find_last_of( "/\\" );
	size_t dot = p.find_last_of( '.' );
	if( dot == std::string::npos || ( slash != std::string::npos && dot < slash ) )
	{
		return "";
	}
	return ToLowerAscii( p.substr( dot ) ); // includes leading '.'
}

inline std::string StripExtension( const std::string& p )
{
	size_t slash = p.find_last_of( "/\\" );
	size_t dot = p.find_last_of( '.' );
	if( dot == std::string::npos || ( slash != std::string::npos && dot < slash ) )
	{
		return p;
	}
	return p.substr( 0, dot );
}

inline std::string BaseStem( const std::string& p )
{
	const std::string noExt = StripExtension( p );
	const size_t slash = noExt.find_last_of( "/\\" );
	return ( slash == std::string::npos ) ? noExt : noExt.substr( slash + 1 );
}

inline bool EndsWithNoCase( const std::string& s, const std::string& suffix )
{
	if( s.size() < suffix.size() )
	{
		return false;
	}
	const size_t off = s.size() - suffix.size();
	for( size_t i = 0; i < suffix.size(); ++i )
	{
		if( std::tolower( static_cast<unsigned char>( s[off + i] ) ) !=
			std::tolower( static_cast<unsigned char>( suffix[i] ) ) )
		{
			return false;
		}
	}
	return true;
}

} // namespace gltfconv
