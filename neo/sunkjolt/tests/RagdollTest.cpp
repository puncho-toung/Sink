#include "../SJ_Ragdoll.h"
#include "../SJ_Collider.h"
#include "../SJ_Map.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace
{
#define REQUIRE( x ) do { if ( !( x ) ) { std::fprintf( stderr, "%s:%d failed: %s\n", __FILE__, __LINE__, #x ); return false; } } while ( false )

constexpr float kMetersPerUnit = 0.0254f;

void SetIdentityAxis( float axis[3][3] )
{
	axis[0][0] = 1.0f; axis[0][1] = 0.0f; axis[0][2] = 0.0f;
	axis[1][0] = 0.0f; axis[1][1] = 1.0f; axis[1][2] = 0.0f;
	axis[2][0] = 0.0f; axis[2][1] = 0.0f; axis[2][2] = 1.0f;
}

// Rotates Doom local Z (capsule cylinder axis) onto world +Y or -Y (right-handed).
void SetHorizontalYCapsuleAxis( float axis[3][3], float signY )
{
	if ( signY >= 0.0f )
	{
		axis[0][0] = 1.0f; axis[0][1] = 0.0f; axis[0][2] = 0.0f;
		axis[1][0] = 0.0f; axis[1][1] = 0.0f; axis[1][2] = -1.0f;
		axis[2][0] = 0.0f; axis[2][1] = 1.0f; axis[2][2] = 0.0f;
	}
	else
	{
		axis[0][0] = 1.0f; axis[0][1] = 0.0f; axis[0][2] = 0.0f;
		axis[1][0] = 0.0f; axis[1][1] = 0.0f; axis[1][2] = 1.0f;
		axis[2][0] = 0.0f; axis[2][1] = -1.0f; axis[2][2] = 0.0f;
	}
}

void SetVec3( float dst[3], float x, float y, float z )
{
	dst[0] = x;
	dst[1] = y;
	dst[2] = z;
}

bool IsFiniteVec3( const float v[3] )
{
	return std::isfinite( v[0] ) && std::isfinite( v[1] ) && std::isfinite( v[2] );
}

bool IsValidPose( const sjRagdollPartPose_t& p, float maxCoord = 10000.0f )
{
	if ( !IsFiniteVec3( p.origin ) || !IsFiniteVec3( p.linear ) || !IsFiniteVec3( p.angular ) ) return false;
	if ( std::abs( p.origin[0] ) > maxCoord || std::abs( p.origin[1] ) > maxCoord || std::abs( p.origin[2] ) > maxCoord ) return false;
	for ( int i = 0; i < 3; ++i )
	{
		if ( !IsFiniteVec3( p.axis[i] ) ) return false;
	}
	return true;
}

void RotatePitchY( const float src[3], float angleRad, float dst[3] )
{
	const float c = std::cos( angleRad );
	const float s = std::sin( angleRad );
	dst[0] = c * src[0] + s * src[2];
	dst[1] = src[1];
	dst[2] = -s * src[0] + c * src[2];
}

// Builds a symmetric 10-part humanoid ragdoll in Doom units exercising Fixed, Hinge, and SwingTwist (Cone + Pyramid) joints.
sjRagdollDef_t BuildHumanoidDef( std::uint64_t hash = 0x534A3548554D414EULL )
{
	sjRagdollDef_t def{};
	def.defHash = hash;
	def.numParts = 10;
	def.numJoints = 9;
	def.selfCollision = true;
	def.friction = 0.65f;
	def.restitution = 0.05f;
	def.linearDamping = 0.05f;
	def.angularDamping = 0.08f;

	// 0: pelvis (root)
	{
		auto& p = def.parts[0];
		p.shapeType = SJ_RSHAPE_BOX;
		SetVec3( p.halfExtents, 4.5f, 6.0f, 4.0f );
		p.mass = 26.0f;
		SetVec3( p.bindOrigin, 0.0f, 0.0f, 36.0f );
		SetIdentityAxis( p.bindAxis );
		p.parentIdx = -1;
		p.linearCast = true;
	}
	// 1: abdomen
	{
		auto& p = def.parts[1];
		p.shapeType = SJ_RSHAPE_BOX;
		SetVec3( p.halfExtents, 4.5f, 5.5f, 4.0f );
		p.mass = 20.0f;
		SetVec3( p.bindOrigin, 0.0f, 0.0f, 44.5f );
		SetIdentityAxis( p.bindAxis );
		p.parentIdx = 0;
		p.linearCast = true;
	}
	// 2: chest
	{
		auto& p = def.parts[2];
		p.shapeType = SJ_RSHAPE_BOX;
		SetVec3( p.halfExtents, 5.5f, 7.0f, 5.5f );
		p.mass = 32.0f;
		SetVec3( p.bindOrigin, 0.0f, 0.0f, 54.5f );
		SetIdentityAxis( p.bindAxis );
		p.parentIdx = 1;
		p.linearCast = true;
	}
	// 3: head (capsule along local Z = world Z)
	{
		auto& p = def.parts[3];
		p.shapeType = SJ_RSHAPE_CAPSULE;
		p.halfHeight = 2.0f;
		p.radius = 3.5f;
		p.mass = 11.0f;
		SetVec3( p.bindOrigin, 0.0f, 0.0f, 66.5f );
		SetIdentityAxis( p.bindAxis );
		p.parentIdx = 2;
	}
	// 4: armL (capsule along local Z rotated onto world +Y)
	{
		auto& p = def.parts[4];
		p.shapeType = SJ_RSHAPE_CAPSULE;
		p.halfHeight = 7.5f;
		p.radius = 2.5f;
		p.mass = 11.0f;
		SetVec3( p.bindOrigin, 0.0f, 18.0f, 56.0f );
		SetHorizontalYCapsuleAxis( p.bindAxis, 1.0f );
		p.parentIdx = 2;
	}
	// 5: armR (capsule along local Z rotated onto world -Y)
	{
		auto& p = def.parts[5];
		p.shapeType = SJ_RSHAPE_CAPSULE;
		p.halfHeight = 7.5f;
		p.radius = 2.5f;
		p.mass = 11.0f;
		SetVec3( p.bindOrigin, 0.0f, -18.0f, 56.0f );
		SetHorizontalYCapsuleAxis( p.bindAxis, -1.0f );
		p.parentIdx = 2;
	}
	// 6: thighL
	{
		auto& p = def.parts[6];
		p.shapeType = SJ_RSHAPE_CAPSULE;
		p.halfHeight = 5.0f;
		p.radius = 2.8f;
		p.mass = 16.0f;
		SetVec3( p.bindOrigin, 0.0f, 4.2f, 23.5f );
		SetIdentityAxis( p.bindAxis );
		p.parentIdx = 0;
	}
	// 7: shinL
	{
		auto& p = def.parts[7];
		p.shapeType = SJ_RSHAPE_CAPSULE;
		p.halfHeight = 5.0f;
		p.radius = 2.3f;
		p.mass = 11.0f;
		SetVec3( p.bindOrigin, 0.0f, 4.2f, 7.5f );
		SetIdentityAxis( p.bindAxis );
		p.parentIdx = 6;
	}
	// 8: thighR
	{
		auto& p = def.parts[8];
		p.shapeType = SJ_RSHAPE_CAPSULE;
		p.halfHeight = 5.0f;
		p.radius = 2.8f;
		p.mass = 16.0f;
		SetVec3( p.bindOrigin, 0.0f, -4.2f, 23.5f );
		SetIdentityAxis( p.bindAxis );
		p.parentIdx = 0;
	}
	// 9: shinR
	{
		auto& p = def.parts[9];
		p.shapeType = SJ_RSHAPE_CAPSULE;
		p.halfHeight = 5.0f;
		p.radius = 2.3f;
		p.mass = 11.0f;
		SetVec3( p.bindOrigin, 0.0f, -4.2f, 7.5f );
		SetIdentityAxis( p.bindAxis );
		p.parentIdx = 8;
	}

	// Joint 0: pelvis -> abdomen (Fixed)
	{
		auto& j = def.joints[0];
		j.type = SJ_JOINT_FIXED;
		j.parentIdx = 0;
		j.childIdx = 1;
		SetVec3( j.anchor, 0.0f, 0.0f, 40.25f );
		SetVec3( j.twistAxis, 0.0f, 0.0f, 1.0f );
		SetVec3( j.planeAxis, 1.0f, 0.0f, 0.0f );
	}
	// Joint 1: abdomen -> chest (SwingTwist Cone)
	{
		auto& j = def.joints[1];
		j.type = SJ_JOINT_SWINGTWIST;
		j.parentIdx = 1;
		j.childIdx = 2;
		SetVec3( j.anchor, 0.0f, 0.0f, 48.75f );
		SetVec3( j.twistAxis, 0.0f, 0.0f, 1.0f );
		SetVec3( j.planeAxis, 1.0f, 0.0f, 0.0f );
		j.normalHalfConeRad = 0.45f;
		j.planeHalfConeRad = 0.45f;
		j.twistMinRad = -0.35f;
		j.twistMaxRad = 0.35f;
		j.viscousDamping = 6.0f;
		j.toneStiffness = 28.0f;
		j.pyramidSwing = false;
	}
	// Joint 2: chest -> head (SwingTwist Cone)
	{
		auto& j = def.joints[2];
		j.type = SJ_JOINT_SWINGTWIST;
		j.parentIdx = 2;
		j.childIdx = 3;
		SetVec3( j.anchor, 0.0f, 0.0f, 60.5f );
		SetVec3( j.twistAxis, 0.0f, 0.0f, 1.0f );
		SetVec3( j.planeAxis, 1.0f, 0.0f, 0.0f );
		j.normalHalfConeRad = 0.65f;
		j.planeHalfConeRad = 0.65f;
		j.twistMinRad = -0.7f;
		j.twistMaxRad = 0.7f;
		j.viscousDamping = 5.0f;
		j.toneStiffness = 24.0f;
	}
	// Joint 3: chest -> armL (SwingTwist Pyramid)
	{
		auto& j = def.joints[3];
		j.type = SJ_JOINT_SWINGTWIST;
		j.parentIdx = 2;
		j.childIdx = 4;
		SetVec3( j.anchor, 0.0f, 7.5f, 56.0f );
		SetVec3( j.twistAxis, 0.0f, 1.0f, 0.0f );
		SetVec3( j.planeAxis, 0.0f, 0.0f, 1.0f );
		j.normalHalfConeRad = 1.1f;
		j.planeHalfConeRad = 1.1f;
		j.twistMinRad = -0.8f;
		j.twistMaxRad = 0.8f;
		j.viscousDamping = 4.5f;
		j.toneStiffness = 20.0f;
		j.pyramidSwing = true;
	}
	// Joint 4: chest -> armR (SwingTwist Pyramid)
	{
		auto& j = def.joints[4];
		j.type = SJ_JOINT_SWINGTWIST;
		j.parentIdx = 2;
		j.childIdx = 5;
		SetVec3( j.anchor, 0.0f, -7.5f, 56.0f );
		SetVec3( j.twistAxis, 0.0f, -1.0f, 0.0f );
		SetVec3( j.planeAxis, 0.0f, 0.0f, 1.0f );
		j.normalHalfConeRad = 1.1f;
		j.planeHalfConeRad = 1.1f;
		j.twistMinRad = -0.8f;
		j.twistMaxRad = 0.8f;
		j.viscousDamping = 4.5f;
		j.toneStiffness = 20.0f;
		j.pyramidSwing = true;
	}
	// Joint 5: pelvis -> thighL (SwingTwist Cone)
	{
		auto& j = def.joints[5];
		j.type = SJ_JOINT_SWINGTWIST;
		j.parentIdx = 0;
		j.childIdx = 6;
		SetVec3( j.anchor, 0.0f, 4.2f, 31.65f );
		SetVec3( j.twistAxis, 0.0f, 0.0f, -1.0f );
		SetVec3( j.planeAxis, 1.0f, 0.0f, 0.0f );
		j.normalHalfConeRad = 0.9f;
		j.planeHalfConeRad = 0.7f;
		j.twistMinRad = -0.4f;
		j.twistMaxRad = 0.4f;
		j.viscousDamping = 5.5f;
		j.toneStiffness = 24.0f;
	}
	// Joint 6: thighL -> shinL (Hinge knee)
	{
		auto& j = def.joints[6];
		j.type = SJ_JOINT_HINGE;
		j.parentIdx = 6;
		j.childIdx = 7;
		SetVec3( j.anchor, 0.0f, 4.2f, 15.25f );
		SetVec3( j.twistAxis, 0.0f, 1.0f, 0.0f );
		SetVec3( j.planeAxis, 0.0f, 0.0f, -1.0f );
		j.twistMinRad = -1.9f;
		j.twistMaxRad = 0.05f;
		j.viscousDamping = 4.5f;
		j.toneStiffness = 20.0f;
	}
	// Joint 7: pelvis -> thighR (SwingTwist Cone)
	{
		auto& j = def.joints[7];
		j.type = SJ_JOINT_SWINGTWIST;
		j.parentIdx = 0;
		j.childIdx = 8;
		SetVec3( j.anchor, 0.0f, -4.2f, 31.65f );
		SetVec3( j.twistAxis, 0.0f, 0.0f, -1.0f );
		SetVec3( j.planeAxis, 1.0f, 0.0f, 0.0f );
		j.normalHalfConeRad = 0.9f;
		j.planeHalfConeRad = 0.7f;
		j.twistMinRad = -0.4f;
		j.twistMaxRad = 0.4f;
		j.viscousDamping = 5.5f;
		j.toneStiffness = 24.0f;
	}
	// Joint 8: thighR -> shinR (Hinge knee)
	{
		auto& j = def.joints[8];
		j.type = SJ_JOINT_HINGE;
		j.parentIdx = 8;
		j.childIdx = 9;
		SetVec3( j.anchor, 0.0f, -4.2f, 15.25f );
		SetVec3( j.twistAxis, 0.0f, 1.0f, 0.0f );
		SetVec3( j.planeAxis, 0.0f, 0.0f, -1.0f );
		j.twistMinRad = -1.9f;
		j.twistMaxRad = 0.05f;
		j.viscousDamping = 4.5f;
		j.toneStiffness = 20.0f;
	}

	return def;
}

void BuildInitialPoses( const sjRagdollDef_t& def, float offsetX, float offsetY, float offsetZ,
	float pitchRad, const float linVel[3], const float angVel[3], sjRagdollPartPose_t outPoses[SJ_RAGDOLL_MAX_PARTS] )
{
	const float pivot[3] = { def.parts[0].bindOrigin[0], def.parts[0].bindOrigin[1], def.parts[0].bindOrigin[2] };
	for ( unsigned i = 0; i < def.numParts; ++i )
	{
		const auto& p = def.parts[i];
		auto& dst = outPoses[i];
		const float rel[3] = { p.bindOrigin[0] - pivot[0], p.bindOrigin[1] - pivot[1], p.bindOrigin[2] - pivot[2] };
		float rotRel[3];
		RotatePitchY( rel, pitchRad, rotRel );
		dst.origin[0] = pivot[0] + rotRel[0] + offsetX;
		dst.origin[1] = pivot[1] + rotRel[1] + offsetY;
		dst.origin[2] = pivot[2] + rotRel[2] + offsetZ;
		for ( int c = 0; c < 3; ++c )
		{
			RotatePitchY( p.bindAxis[c], pitchRad, dst.axis[c] );
		}
		std::memcpy( dst.linear, linVel, sizeof( dst.linear ) );
		std::memcpy( dst.angular, angVel, sizeof( dst.angular ) );
	}
}

float MaxJointSeparation( const sjRagdollDef_t& def, const sjRagdollPartPose_t* poses )
{
	float maxSep = 0.0f;
	for ( unsigned k = 0; k < def.numJoints; ++k )
	{
		const auto& j = def.joints[k];
		const auto& pBind = def.parts[j.parentIdx];
		const auto& cBind = def.parts[j.childIdx];

		float localP[3], localC[3];
		const float diffP[3] = { j.anchor[0] - pBind.bindOrigin[0], j.anchor[1] - pBind.bindOrigin[1], j.anchor[2] - pBind.bindOrigin[2] };
		const float diffC[3] = { j.anchor[0] - cBind.bindOrigin[0], j.anchor[1] - cBind.bindOrigin[1], j.anchor[2] - cBind.bindOrigin[2] };
		for ( int c = 0; c < 3; ++c )
		{
			localP[c] = diffP[0] * pBind.bindAxis[c][0] + diffP[1] * pBind.bindAxis[c][1] + diffP[2] * pBind.bindAxis[c][2];
			localC[c] = diffC[0] * cBind.bindAxis[c][0] + diffC[1] * cBind.bindAxis[c][1] + diffC[2] * cBind.bindAxis[c][2];
		}

		const auto& pCur = poses[j.parentIdx];
		const auto& cCur = poses[j.childIdx];
		float worldP[3], worldC[3];
		for ( int r = 0; r < 3; ++r )
		{
			worldP[r] = pCur.origin[r] + pCur.axis[0][r] * localP[0] + pCur.axis[1][r] * localP[1] + pCur.axis[2][r] * localP[2];
			worldC[r] = cCur.origin[r] + cCur.axis[0][r] * localC[0] + cCur.axis[1][r] * localC[1] + cCur.axis[2][r] * localC[2];
		}
		const float dx = worldP[0] - worldC[0];
		const float dy = worldP[1] - worldC[1];
		const float dz = worldP[2] - worldC[2];
		const float sep = std::sqrt( dx * dx + dy * dy + dz * dz );
		if ( sep > maxSep ) maxSep = sep;
	}
	return maxSep;
}

bool LoadFloorMap( int threads, unsigned maxBodies, unsigned& outMap )
{
	const sjMapVertex_t verts[] = {
		{ { -1024.0f, -1024.0f, 0.0f } },
		{ {  1024.0f, -1024.0f, 0.0f } },
		{ {  1024.0f,  1024.0f, 0.0f } },
		{ { -1024.0f,  1024.0f, 0.0f } }
	};
	const unsigned indices[] = { 0, 1, 2, 3 };
	const sjMapPolygon_t polygons[] = { { 0, 4, 1, 1, 1, { 0.0f, 0.0f, 1.0f } } };
	const sjMapInput_t input{ verts, indices, polygons, 4, 4, 1 };
	const char* error = nullptr;
	unsigned failedPoly = 0;
	REQUIRE( SJ_LoadMapEx( input, threads, maxBodies, error, failedPoly ) );
	sjMapStats_t stats{};
	REQUIRE( SJ_MapStats( stats ) && stats.generation != 0 );
	outMap = stats.generation;
	return true;
}

sjTraceInput_t MakeBoxTrace()
{
	return { 1, 8, 12, 6, true,
		{ { -4, -4, 0 }, { 4, -4, 0 }, { 4, 4, 0 }, { -4, 4, 0 },
		  { -4, -4, 8 }, { 4, -4, 8 }, { 4, 4, 8 }, { -4, 4, 8 } },
		{ {}, { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 }, { 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 },
		  { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } },
		{ { { 0, 0, -1 }, 4, { -4, -3, -2, -1 } }, { { 0, 0, 1 }, 4, { 5, 6, 7, 8 } },
		  { { 0, -1, 0 }, 4, { 1, 10, -5, -9 } }, { { 1, 0, 0 }, 4, { 2, 11, -6, -10 } },
		  { { 0, 1, 0 }, 4, { 3, 12, -7, -11 } }, { { -1, 0, 0 }, 4, { 4, 9, -8, -12 } } } };
}

sjTraceInput_t MakeBoxTrace12()
{
	return { 1, 8, 12, 6, true,
		{ { -6, -6, 0 }, { 6, -6, 0 }, { 6, 6, 0 }, { -6, 6, 0 },
		  { -6, -6, 12 }, { 6, -6, 12 }, { 6, 6, 12 }, { -6, 6, 12 } },
		{ {}, { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 }, { 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 },
		  { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } },
		{ { { 0, 0, -1 }, 4, { -4, -3, -2, -1 } }, { { 0, 0, 1 }, 4, { 5, 6, 7, 8 } },
		  { { 0, -1, 0 }, 4, { 1, 10, -5, -9 } }, { { 1, 0, 0 }, 4, { 2, 11, -6, -10 } },
		  { { 0, 1, 0 }, 4, { 3, 12, -7, -11 } }, { { -1, 0, 0 }, 4, { 4, 9, -8, -12 } } } };
}

sjRigidInput_t MakeRigidBoxInput12( float massLb, bool startSleeping )
{
	sjRigidInput_t r{};
	r.mass = massLb;
	r.center[2] = 6.0f;
	const float inertia = massLb * ( 144.0f + 144.0f ) / 12.0f;
	r.inertia[0][0] = inertia;
	r.inertia[1][1] = inertia;
	r.inertia[2][2] = inertia;
	r.gravity[2] = -1066.0f;
	r.mask = 1;
	r.sleeping = startSleeping;
	return r;
}

sjRigidInput_t MakeRigidBoxInput( float massLb, bool startSleeping )
{
	sjRigidInput_t r{};
	r.mass = massLb;
	r.center[2] = 4.0f;
	const float inertia = massLb * ( 64.0f + 64.0f ) / 12.0f;
	r.inertia[0][0] = inertia;
	r.inertia[1][1] = inertia;
	r.inertia[2][2] = inertia;
	r.gravity[2] = -1066.0f;
	r.mask = 1;
	r.sleeping = startSleeping;
	return r;
}

sjColliderEdit_t MakeRigidEdit( sjShapeRef_t shape, unsigned slot, const sjRigidInput_t* rigid, float x, float y, float z )
{
	sjColliderEdit_t e{};
	e.shape = shape;
	e.slot = slot;
	e.serial = SJ_CLIP_SLOTS + slot;
	e.spawn = 100 + slot;
	e.contents = 1;
	e.material = 1;
	e.clipId = 0;
	SetIdentityAxis( e.axis );
	SetVec3( e.origin, x, y, z );
	e.motion = SJ_RIGID;
	e.rigid = rigid;
	return e;
}

// Test 1 & Test 2:
// 1. 10-part humanoid dropped from 1.5 m stays active >= 2.0 s, settles in [3.5 s, 5.5 s], joint sep <= 1.0 u, zero NaN.
// 2. Impulsing the sleeping ragdoll wakes it immediately and re-settles cleanly.
bool TestHumanoidSettleAndImpulse()
{
	unsigned map = 0;
	REQUIRE( LoadFloorMap( 2, 4096, map ) );

	const sjRagdollDef_t def = BuildHumanoidDef();
	unsigned defIdx = 0, defIdxCached = 999;
	const char* error = nullptr;
	REQUIRE( SJ_RegisterRagdollDef( map, def, defIdx, error ) && error == nullptr );
	REQUIRE( SJ_RegisterRagdollDef( map, def, defIdxCached, error ) && defIdxCached == defIdx );

	sjRagdollPartPose_t initPoses[SJ_RAGDOLL_MAX_PARTS]{};
	const float initLin[3] = { 35.0f, 10.0f, 0.0f };
	const float initAng[3] = { 0.4f, 1.1f, 0.2f };
	const float dropUnits = 1.5f / kMetersPerUnit; // 59.055 u (~1.5 m)
	BuildInitialPoses( def, 0.0f, 0.0f, dropUnits, 0.42f, initLin, initAng, initPoses );

	sjRagdollCreate_t create{};
	create.defIndex = defIdx;
	create.entityTag = 4242ULL;
	create.clipMask = 1u;
	create.contents = 1u;
	create.toneDurationSec = 0.30f;
	create.jointDampingScale = 1.0f;
	create.startSleeping = false;
	create.numParts = def.numParts;
	create.initialPoses = initPoses;

	unsigned handle = 0;
	REQUIRE( SJ_CreateRagdoll( map, create, handle, error ) && handle != 0 && error == nullptr );

	constexpr int kHz = 60;
	constexpr float kDt = 1.0f / float( kHz );
	float settleSec = -1.0f;
	bool sawLandingImpact = false;
	sjRigidFrame_t rigidFrame{};
	sjRagdollFrame_t ragFrame{};

	for ( int step = 1; step <= kHz * 7; ++step )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, float( kHz ), rigidFrame, error ) );
		REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) );
		REQUIRE( ragFrame.numRagdolls == 1 && ragFrame.totalCount == 1 && ragFrame.ragdolls != nullptr );
		const auto& pub = ragFrame.ragdolls[0];
		REQUIRE( pub.handle == handle && pub.entityTag == 4242ULL && pub.numParts == def.numParts && pub.parts != nullptr );
		for ( unsigned p = 0; p < pub.numParts; ++p )
		{
			REQUIRE( IsValidPose( pub.parts[p] ) );
		}
		if ( pub.impact.valid && pub.impact.hit.normal[2] > 0.8f && pub.impact.impulse > 0.0f && pub.impact.approach > 0.0f )
		{
			sawLandingImpact = true;
		}
		const float elapsed = float( step ) * kDt;
		if ( elapsed < 2.0f )
		{
			REQUIRE( !pub.sleeping );
			REQUIRE( SJ_GetActiveRagdollCount( map ) == 1u );
		}
		if ( pub.sleeping )
		{
			settleSec = elapsed;
			break;
		}
	}

	REQUIRE( sawLandingImpact );
	REQUIRE( settleSec >= 3.5f && settleSec <= 5.5f );
	REQUIRE( SJ_GetActiveRagdollCount( map ) == 0u );
	const float restSep = MaxJointSeparation( def, ragFrame.ragdolls[0].parts );
	REQUIRE( restSep <= 1.0f );

	// Verify sleeping cached-pose fast path emits sleeping=true, moved=false, impact.valid=false.
	REQUIRE( SJ_StepColliders( map, nullptr, 0, float( kHz ), rigidFrame, error ) );
	REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) );
	REQUIRE( ragFrame.numRagdolls == 1 && ragFrame.ragdolls[0].sleeping && !ragFrame.ragdolls[0].moved && !ragFrame.ragdolls[0].impact.valid );

	// Test 2: Impulse the sleeping ragdoll -> must wake immediately (CORR-19) and re-settle cleanly.
	const float preImpulseChestX = ragFrame.ragdolls[0].parts[2].origin[0];
	sjRagdollImpulse_t imp{};
	imp.hitPartIdx = 2;
	std::memcpy( imp.point, ragFrame.ragdolls[0].parts[2].origin, sizeof( imp.point ) );
	SetVec3( imp.dir, 1.0f, 0.0f, 0.25f );
	imp.mag = 30000.0f;
	imp.spread = 0.5f;
	imp.maxDeltaV = 600.0f;
	imp.maxDeltaW = 20.0f;
	REQUIRE( SJ_QueueRagdollImpulse( map, handle, imp ) );
	REQUIRE( SJ_GetActiveRagdollCount( map ) == 1u );

	REQUIRE( SJ_StepColliders( map, nullptr, 0, float( kHz ), rigidFrame, error ) );
	REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) );
	REQUIRE( ragFrame.numRagdolls == 1 && !ragFrame.ragdolls[0].sleeping );
	REQUIRE( SJ_GetActiveRagdollCount( map ) == 1u );
	REQUIRE( ragFrame.ragdolls[0].parts[2].linear[0] > 15.0f );

	float resettleSec = -1.0f;
	for ( int step = 2; step <= kHz * 8; ++step )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, float( kHz ), rigidFrame, error ) );
		REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) );
		REQUIRE( ragFrame.numRagdolls == 1 );
		for ( unsigned p = 0; p < ragFrame.ragdolls[0].numParts; ++p )
		{
			REQUIRE( IsValidPose( ragFrame.ragdolls[0].parts[p] ) );
		}
		if ( ragFrame.ragdolls[0].sleeping )
		{
			resettleSec = float( step ) * kDt;
			break;
		}
	}

	REQUIRE( resettleSec >= 3.0f && resettleSec <= 7.0f );
	REQUIRE( ragFrame.ragdolls[0].parts[2].origin[0] - preImpulseChestX > 5.0f );
	REQUIRE( MaxJointSeparation( def, ragFrame.ragdolls[0].parts ) <= 1.0f );

	// Verify impact disable, wake, put-to-rest, and destroy lifecycle.
	REQUIRE( SJ_SetRagdollImpactEnabled( map, handle, false ) );
	REQUIRE( !SJ_QueueRagdollImpulse( map, handle, imp ) );
	REQUIRE( SJ_WakeRagdoll( map, handle ) && SJ_GetActiveRagdollCount( map ) == 1u );
	REQUIRE( SJ_PutRagdollToRest( map, handle ) && SJ_GetActiveRagdollCount( map ) == 0u );
	SJ_DestroyRagdoll( map, handle );
	REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.totalCount == 0 && ragFrame.activeCount == 0 );
	REQUIRE( SJ_FreeMap() );
	return true;
}

// Test 3: Mixed ragdoll + rigid box (momentum transfer) & isolated rigid box 0.5 s Halo brake non-regression.
bool TestMixedRigidAndHaloNonRegression()
{
	unsigned map = 0;
	REQUIRE( LoadFloorMap( 2, 4096, map ) );

	const char* error = nullptr;
	sjShapeRef_t boxShape{};
	REQUIRE( SJ_TraceCollider( map, MakeBoxTrace(), boxShape, error ) && SJ_CanSimulate( boxShape ) );

	// Slot 1: target box resting on the floor where the ragdoll lands.
	// Slot 2: isolated rigid box dropped 8 u onto the same floor far away (must sleep in < 1.0 s via 0.5 s Halo brake).
	sjRigidInput_t targetRigid = MakeRigidBoxInput( 25.0f, true );
	sjRigidInput_t isolatedRigid = MakeRigidBoxInput( 40.0f, false );
	sjColliderEdit_t edits[2] = {
		MakeRigidEdit( boxShape, 1, &targetRigid, 6.0f, 0.0f, 0.0f ),
		MakeRigidEdit( boxShape, 2, &isolatedRigid, 400.0f, 0.0f, 8.0f )
	};

	const sjRagdollDef_t def = BuildHumanoidDef( 0x534A354D49584544ULL );
	unsigned defIdx = 0;
	REQUIRE( SJ_RegisterRagdollDef( map, def, defIdx, error ) );

	sjRagdollPartPose_t initPoses[SJ_RAGDOLL_MAX_PARTS]{};
	const float initLin[3] = { 45.0f, 0.0f, -40.0f };
	const float initAng[3] = { 0.2f, 0.8f, 0.0f };
	BuildInitialPoses( def, 2.0f, 0.0f, 12.0f, 0.35f, initLin, initAng, initPoses );

	sjRagdollCreate_t create{};
	create.defIndex = defIdx;
	create.entityTag = 777ULL;
	create.clipMask = 1u;
	create.contents = 1u;
	create.toneDurationSec = 0.25f;
	create.numParts = def.numParts;
	create.initialPoses = initPoses;

	unsigned handle = 0;
	REQUIRE( SJ_CreateRagdoll( map, create, handle, error ) && handle != 0 );

	constexpr int kHz = 60;
	constexpr float kDt = 1.0f / float( kHz );
	float isolatedSleepSec = -1.0f;
	float targetMaxSpeed = 0.0f;
	float targetMaxDisp = 0.0f;
	bool savedBlobOk = false;
	bool sawRigidRagdollContact = false;

	sjRigidFrame_t rigidFrame{};
	sjRagdollFrame_t ragFrame{};
	for ( int step = 1; step <= kHz * 6; ++step )
	{
		REQUIRE( SJ_StepColliders( map, step == 1 ? edits : nullptr, step == 1 ? 2u : 0u, float( kHz ), rigidFrame, error ) );
		REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
		for ( unsigned p = 0; p < ragFrame.ragdolls[0].numParts; ++p )
		{
			REQUIRE( IsValidPose( ragFrame.ragdolls[0].parts[p] ) );
		}

		for ( unsigned c = 0; c < rigidFrame.numContacts; ++c )
		{
			const auto& contact = rigidFrame.contacts[c];
			if ( contact.spawn == 101u && contact.otherSerial == 0ULL && contact.otherSpawn == 777u )
			{
				sawRigidRagdollContact = true;
			}
		}

		for ( unsigned i = 0; i < rigidFrame.numPoses; ++i )
		{
			const auto& pose = rigidFrame.poses[i];
			REQUIRE( IsFiniteVec3( pose.origin ) && IsFiniteVec3( pose.linear ) );
			if ( pose.slot == 1u )
			{
				const float dx = pose.origin[0] - 6.0f;
				const float dy = pose.origin[1];
				const float dz = pose.origin[2];
				const float disp = std::sqrt( dx * dx + dy * dy + dz * dz );
				const float spd = std::sqrt( pose.linear[0] * pose.linear[0] + pose.linear[1] * pose.linear[1] + pose.linear[2] * pose.linear[2] );
				if ( disp > targetMaxDisp ) targetMaxDisp = disp;
				if ( spd > targetMaxSpeed ) targetMaxSpeed = spd;
			}
			else if ( pose.slot == 2u && pose.sleeping && isolatedSleepSec < 0.0f )
			{
				isolatedSleepSec = float( step ) * kDt;
			}
		}

		if ( step == 30 )
		{
			std::size_t blobSize = 0;
			REQUIRE( SJ_SaveStateBlob( map, nullptr, 0, blobSize ) && blobSize > 24 );
			std::vector<std::uint8_t> blob( blobSize );
			std::size_t written = 0;
			REQUIRE( SJ_SaveStateBlob( map, blob.data(), blob.size(), written ) && written == blobSize );
			// SJ4-R: state blob version must be 5.
			REQUIRE( blob[4] == 5u && blob[5] == 0u && blob[6] == 0u && blob[7] == 0u );
			savedBlobOk = true;
		}
	}

	REQUIRE( savedBlobOk );
	REQUIRE( sawRigidRagdollContact );
	REQUIRE( isolatedSleepSec > 0.0f && isolatedSleepSec < 1.0f );
	REQUIRE( targetMaxDisp > 1.0f || targetMaxSpeed > 10.0f );

	SJ_DestroyRagdoll( map, handle );
	REQUIRE( SJ_FreeMap() );
	return true;
}

// Test 4: 25-ragdoll pile stress test -> zero NaN, bounded step time, clean destroy + FreeMap teardown.
bool Test25RagdollPileStress()
{
	unsigned map = 0;
	REQUIRE( LoadFloorMap( 4, 8192, map ) );

	const char* error = nullptr;
	sjShapeRef_t traceBox{};
	REQUIRE( SJ_TraceCollider( map, MakeBoxTrace(), traceBox, error ) );

	// Also exercise SJ_RSHAPE_TRACE registration on a single-part def.
	{
		sjRagdollDef_t traceDef{};
		traceDef.defHash = 0x534A355452414345ULL;
		traceDef.numParts = 1;
		traceDef.numJoints = 0;
		traceDef.parts[0].shapeType = SJ_RSHAPE_TRACE;
		traceDef.parts[0].traceShape = traceBox;
		traceDef.parts[0].mass = 20.0f;
		SetVec3( traceDef.parts[0].bindOrigin, 0.0f, 0.0f, 16.0f );
		SetIdentityAxis( traceDef.parts[0].bindAxis );
		traceDef.parts[0].parentIdx = -1;
		unsigned traceDefIdx = 0;
		REQUIRE( SJ_RegisterRagdollDef( map, traceDef, traceDefIdx, error ) );
	}

	const sjRagdollDef_t def = BuildHumanoidDef( 0x534A3550494C4532ULL );
	unsigned defIdx = 0;
	REQUIRE( SJ_RegisterRagdollDef( map, def, defIdx, error ) );

	constexpr unsigned kNumRagdolls = 25u;
	unsigned handles[kNumRagdolls]{};
	for ( unsigned i = 0; i < kNumRagdolls; ++i )
	{
		// 5 columns x 5 vertical layers: zero initial interpenetration, falls into a dense pile within ~0.9 s.
		const int col = int( i % 5u ) - 2;
		const int layer = int( i / 5u );
		const float ox = float( col ) * 22.0f;
		const float oy = ( layer % 2 == 0 ) ? 6.0f : -6.0f;
		const float oz = 8.0f + float( layer ) * 78.0f;
		const float pitch = 0.15f + 0.04f * float( i % 4u );
		const float initLin[3] = { -float( col ) * 12.0f, -oy * 2.0f, -20.0f };
		const float initAng[3] = { 0.25f, 0.4f, 0.1f };

		sjRagdollPartPose_t initPoses[SJ_RAGDOLL_MAX_PARTS]{};
		BuildInitialPoses( def, ox, oy, oz, pitch, initLin, initAng, initPoses );

		sjRagdollCreate_t create{};
		create.defIndex = defIdx;
		create.entityTag = 1000ULL + i;
		create.clipMask = 1u;
		create.contents = 1u;
		create.toneDurationSec = 0.25f;
		create.numParts = def.numParts;
		create.initialPoses = initPoses;

		REQUIRE( SJ_CreateRagdoll( map, create, handles[i], error ) && handles[i] != 0 );
	}

	// PERF-10: exercise PreflightEdits + Apply + rigid Publish with 1 distant sleeping SJ_RIGID + 1 moving SJ_PROXY per step.
	sjRigidInput_t distantRigid = MakeRigidBoxInput( 40.0f, true );
	const sjColliderEdit_t rigidEdit = MakeRigidEdit( traceBox, 1, &distantRigid, 500.0f, 500.0f, 0.0f );
	sjColliderEdit_t proxyEdit{};
	proxyEdit.shape = traceBox;
	proxyEdit.slot = 2;
	proxyEdit.serial = SJ_CLIP_SLOTS + 2;
	proxyEdit.spawn = 102;
	proxyEdit.contents = 1;
	proxyEdit.material = 1;
	proxyEdit.clipId = 0;
	SetIdentityAxis( proxyEdit.axis );
	SetVec3( proxyEdit.origin, 400.0f, 500.0f, 16.0f );
	proxyEdit.motion = SJ_PROXY;
	proxyEdit.continuous = false;

	constexpr int kHz = 60;
	constexpr int kSteps = 180; // 3.0 s
	sjRigidFrame_t rigidFrame{};
	sjRagdollFrame_t ragFrame{};

	double totalMs = 0.0;
	double maxMs = 0.0;
	for ( int step = 0; step < kSteps; ++step )
	{
		proxyEdit.origin[0] = 400.0f + float( step ) * 0.5f;
		const sjColliderEdit_t firstEdits[2] = { rigidEdit, proxyEdit };
		const sjColliderEdit_t* editsPtr = ( step == 0 ) ? firstEdits : &proxyEdit;
		const unsigned editCount = ( step == 0 ) ? 2u : 1u;

		const auto stepT0 = std::chrono::steady_clock::now();
		REQUIRE( SJ_StepColliders( map, editsPtr, editCount, float( kHz ), rigidFrame, error ) );
		REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) );
		const double stepMs = std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - stepT0 ).count();
		totalMs += stepMs;
		if ( stepMs > maxMs ) maxMs = stepMs;

		REQUIRE( rigidFrame.numPoses == 1u );
		REQUIRE( ragFrame.numRagdolls == kNumRagdolls && ragFrame.totalCount == kNumRagdolls );
		for ( unsigned r = 0; r < ragFrame.numRagdolls; ++r )
		{
			const auto& pub = ragFrame.ragdolls[r];
			REQUIRE( pub.numParts == def.numParts && pub.parts != nullptr );
			for ( unsigned p = 0; p < pub.numParts; ++p )
			{
				REQUIRE( IsValidPose( pub.parts[p] ) );
			}
		}
	}
	const double avgMs = totalMs / double( kSteps );
	std::printf( "Test25RagdollPileStress: avgMs=%.3f maxMs=%.3f\n", avgMs, maxMs );
	REQUIRE( avgMs < 100.0 );

	for ( unsigned i = 0; i < kNumRagdolls; ++i )
	{
		SJ_DestroyRagdoll( map, handles[i] );
	}
	REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 0 && ragFrame.totalCount == 0 && ragFrame.activeCount == 0 );
	REQUIRE( SJ_GetActiveRagdollCount( map ) == 0u );
	REQUIRE( SJ_FreeMap() );
	return true;
}

// Test 5 (CORR-3): Explicit check that SJ_RSHAPE_CAPSULE with identity bind axis has its long axis along local Z
// (local Z half-extent = halfHeight + radius >> local X/Y half-extent = radius, verified via floor contact height).
bool TestCapsuleLocalZAxis()
{
	unsigned map = 0;
	REQUIRE( LoadFloorMap( 2, 2048, map ) );
	const char* error = nullptr;

	sjRagdollDef_t def{};
	def.defHash = 0x534A35434150535AULL;
	def.numParts = 1;
	def.numJoints = 0;
	def.parts[0].shapeType = SJ_RSHAPE_CAPSULE;
	def.parts[0].halfHeight = 16.0f;
	def.parts[0].radius = 3.0f;
	def.parts[0].mass = 15.0f;
	SetVec3( def.parts[0].bindOrigin, 0.0f, 0.0f, 25.0f );
	SetIdentityAxis( def.parts[0].bindAxis );
	def.parts[0].parentIdx = -1;

	unsigned defIdx = 0;
	REQUIRE( SJ_RegisterRagdollDef( map, def, defIdx, error ) );

	auto measureExtent = [&]( float x, float zStart, const float axis[3][3], float& outExtent ) -> bool
	{
		sjRagdollPartPose_t initPose{};
		SetVec3( initPose.origin, x, 0.0f, zStart );
		std::memcpy( initPose.axis, axis, sizeof( initPose.axis ) );

		sjRagdollCreate_t create{};
		create.defIndex = defIdx;
		create.entityTag = 5001ULL;
		create.clipMask = 1u;
		create.contents = 1u;
		create.toneDurationSec = 0.0f;
		create.numParts = 1;
		create.initialPoses = &initPose;

		unsigned h = 0;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );

		sjRigidFrame_t rigidFrame{};
		sjRagdollFrame_t ragFrame{};
		bool hitFloor = false;
		outExtent = 0.0f;
		for ( int step = 0; step < 30; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
			REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
			const auto& pub = ragFrame.ragdolls[0];
			if ( pub.impact.valid && pub.impact.hit.normal[2] > 0.9f )
			{
				outExtent = pub.parts[0].origin[2] - pub.impact.hit.point[2];
				hitFloor = true;
				break;
			}
		}
		SJ_DestroyRagdoll( map, h );
		return hitFloor;
	};

	// Identity axis: local Z along world Z -> floor contact height ~= halfHeight + radius = 19.0 u.
	float identityAxis[3][3];
	SetIdentityAxis( identityAxis );
	float zExtent = 0.0f;
	REQUIRE( measureExtent( 0.0f, 25.0f, identityAxis, zExtent ) );
	REQUIRE( zExtent >= 18.0f && zExtent <= 19.8f );

	// Local Z rotated onto world +X (local Y onto world +Z) -> floor contact height ~= radius = 3.0 u.
	float localYUp[3][3] = {
		{ 0.0f, 1.0f, 0.0f },
		{ 0.0f, 0.0f, 1.0f },
		{ 1.0f, 0.0f, 0.0f }
	};
	float yExtent = 0.0f;
	REQUIRE( measureExtent( 100.0f, 9.0f, localYUp, yExtent ) );
	REQUIRE( yExtent >= 2.2f && yExtent <= 3.8f );

	// Local Z rotated onto world +Y (local X onto world +Z) -> floor contact height ~= radius = 3.0 u.
	float localXUp[3][3] = {
		{ 0.0f, 0.0f, 1.0f },
		{ 1.0f, 0.0f, 0.0f },
		{ 0.0f, 1.0f, 0.0f }
	};
	float xExtent = 0.0f;
	REQUIRE( measureExtent( 200.0f, 9.0f, localXUp, xExtent ) );
	REQUIRE( xExtent >= 2.2f && xExtent <= 3.8f );

	REQUIRE( zExtent > 4.0f * xExtent && zExtent > 4.0f * yExtent );
	REQUIRE( SJ_FreeMap() );
	return true;
}

// Test 6 (CORR-4 & CORR-5): Off-bind separate child axes (shaft[0]) swing-cone test & asymmetric pyramid plane vs normal test.
bool TestDualJointAxesAndAsymmetricPyramid()
{
	unsigned map = 0;
	REQUIRE( LoadFloorMap( 2, 2048, map ) );
	const char* error = nullptr;

	auto makeTwoPartSwingDef = []( std::uint64_t hash ) -> sjRagdollDef_t
	{
		sjRagdollDef_t def{};
		def.defHash = hash;
		def.numParts = 2;
		def.numJoints = 1;
		def.selfCollision = false;
		def.linearDamping = 0.02f;
		def.angularDamping = 0.02f;

		def.parts[0].shapeType = SJ_RSHAPE_BOX;
		SetVec3( def.parts[0].halfExtents, 6.0f, 6.0f, 6.0f );
		def.parts[0].mass = 10000.0f;
		SetVec3( def.parts[0].bindOrigin, 0.0f, 0.0f, 100.0f );
		SetIdentityAxis( def.parts[0].bindAxis );
		def.parts[0].parentIdx = -1;

		def.parts[1].shapeType = SJ_RSHAPE_BOX;
		SetVec3( def.parts[1].halfExtents, 3.0f, 3.0f, 8.0f );
		def.parts[1].mass = 10.0f;
		SetVec3( def.parts[1].bindOrigin, 0.0f, 0.0f, 82.0f );
		SetIdentityAxis( def.parts[1].bindAxis );
		def.parts[1].parentIdx = 0;

		auto& j = def.joints[0];
		j.type = SJ_JOINT_SWINGTWIST;
		j.parentIdx = 0;
		j.childIdx = 1;
		SetVec3( j.anchor, 0.0f, 0.0f, 92.0f );
		j.toneStiffness = 0.0f;
		j.viscousDamping = 1.0f;
		j.twistMinRad = -0.15f;
		j.twistMaxRad = 0.15f;
		return def;
	};

	// 6a: Degenerate separate child axes must be rejected.
	{
		sjRagdollDef_t badDef = makeTwoPartSwingDef( 0x534A354241444158ULL );
		badDef.joints[0].useSeparateChildAxes = true;
		SetVec3( badDef.joints[0].twistAxis, 1.0f, 0.0f, 0.0f );
		SetVec3( badDef.joints[0].planeAxis, 0.0f, 0.0f, 1.0f );
		SetVec3( badDef.joints[0].twistAxis2, 0.0f, 0.0f, 0.0f );
		SetVec3( badDef.joints[0].planeAxis2, 1.0f, 0.0f, 0.0f );
		unsigned badIdx = 0;
		REQUIRE( !SJ_RegisterRagdollDef( map, badDef, badIdx, error ) );

		// Collinear twistAxis2 / planeAxis2 must also be rejected.
		SetVec3( badDef.joints[0].twistAxis2, 0.0f, 0.0f, -1.0f );
		SetVec3( badDef.joints[0].planeAxis2, 0.0f, 0.0f, 1.0f );
		REQUIRE( !SJ_RegisterRagdollDef( map, badDef, badIdx, error ) );
	}

	// 6b (CORR-4): Parent cone along +X, child shaft[0] along -Z at bind pose (90 deg off cone center).
	// With useSeparateChildAxes=true, cone pulls child shaft into +X; with false, bind pose stays centered at -Z.
	{
		sjRagdollDef_t sepDef = makeTwoPartSwingDef( 0x534A355345504158ULL );
		auto& js = sepDef.joints[0];
		SetVec3( js.twistAxis, 1.0f, 0.0f, 0.0f );
		SetVec3( js.planeAxis, 0.0f, 0.0f, 1.0f );
		SetVec3( js.twistAxis2, 0.0f, 0.0f, -1.0f );
		SetVec3( js.planeAxis2, 1.0f, 0.0f, 0.0f );
		js.normalHalfConeRad = 0.25f;
		js.planeHalfConeRad = 0.25f;
		js.useSeparateChildAxes = true;

		sjRagdollDef_t sameDef = sepDef;
		sameDef.defHash = 0x534A3553414D4541ULL;
		sameDef.joints[0].useSeparateChildAxes = false;

		unsigned sepIdx = 0, sameIdx = 0;
		REQUIRE( SJ_RegisterRagdollDef( map, sepDef, sepIdx, error ) );
		REQUIRE( SJ_RegisterRagdollDef( map, sameDef, sameIdx, error ) );

		auto runAlignCheck = [&]( unsigned defIdx, float& outDot ) -> bool
		{
			sjRagdollCreate_t create{};
			create.defIndex = defIdx;
			create.entityTag = 6001ULL;
			create.clipMask = 1u;
			create.contents = 1u;
			create.toneDurationSec = 0.0f;
			unsigned h = 0;
			REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );
			REQUIRE( SJ_SetRagdollGravityFactor( map, h, 0.0f ) );

			sjRigidFrame_t rigidFrame{};
			sjRagdollFrame_t ragFrame{};
			for ( int step = 0; step < 50; ++step )
			{
				REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
			}
			REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
			const auto& p0 = ragFrame.ragdolls[0].parts[0];
			const auto& p1 = ragFrame.ragdolls[0].parts[1];
			// Parent cone axis is +X (axis[0]); child shaft is -Z (-axis[2]).
			outDot = p0.axis[0][0] * ( -p1.axis[2][0] )
				+ p0.axis[0][1] * ( -p1.axis[2][1] )
				+ p0.axis[0][2] * ( -p1.axis[2][2] );
			SJ_DestroyRagdoll( map, h );
			return true;
		};

		float sepDot = 0.0f, sameDot = 0.0f;
		REQUIRE( runAlignCheck( sepIdx, sepDot ) );
		REQUIRE( runAlignCheck( sameIdx, sameDot ) );
		REQUIRE( sepDot > 0.85f );
		REQUIRE( std::fabs( sameDot ) < 0.15f );
	}

	// 6c (CORR-5): Asymmetric pyramid: twist=(0,0,-1), plane=(1,0,0), normal=plane x twist=(0,1,0).
	// planeHalfConeRad = 1.0 (wide swing toward +X), normalHalfConeRad = 0.15 (tight swing toward +Y).
	{
		sjRagdollDef_t pyrDef = makeTwoPartSwingDef( 0x534A35505952414DULL );
		auto& jp = pyrDef.joints[0];
		SetVec3( jp.twistAxis, 0.0f, 0.0f, -1.0f );
		SetVec3( jp.planeAxis, 1.0f, 0.0f, 0.0f );
		jp.pyramidSwing = true;
		jp.planeHalfConeRad = 1.0f;
		jp.normalHalfConeRad = 0.15f;
		jp.viscousDamping = 0.25f;

		unsigned pyrIdx = 0;
		REQUIRE( SJ_RegisterRagdollDef( map, pyrDef, pyrIdx, error ) );

		auto testKick = [&]( const float lin[3], const float ang[3], bool towardPlane, float& outMaxAngle ) -> bool
		{
			sjRagdollCreate_t create{};
			create.defIndex = pyrIdx;
			create.entityTag = 6002ULL;
			create.clipMask = 1u;
			create.contents = 1u;
			create.toneDurationSec = 0.0f;
			unsigned h = 0;
			REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );
			REQUIRE( SJ_SetRagdollGravityFactor( map, h, 0.0f ) );
			REQUIRE( SJ_SetRagdollVelocity( map, h, 1, lin, ang, true, true ) );

			sjRigidFrame_t rigidFrame{};
			sjRagdollFrame_t ragFrame{};
			outMaxAngle = 0.0f;
			for ( int step = 0; step < 35; ++step )
			{
				REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
				REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
				const auto& p0 = ragFrame.ragdolls[0].parts[0];
				const auto& p1 = ragFrame.ragdolls[0].parts[1];
				const float sx = -p1.axis[2][0];
				const float sy = -p1.axis[2][1];
				const float sz = -p1.axis[2][2];
				const float dotTwist  = sx * ( -p0.axis[2][0] ) + sy * ( -p0.axis[2][1] ) + sz * ( -p0.axis[2][2] );
				const float dotPlane  = sx * p0.axis[0][0]      + sy * p0.axis[0][1]      + sz * p0.axis[0][2];
				const float dotNormal = sx * p0.axis[1][0]      + sy * p0.axis[1][1]      + sz * p0.axis[1][2];
				const float angle = towardPlane
					? std::fabs( std::atan2( dotPlane, dotTwist ) )
					: std::fabs( std::atan2( dotNormal, dotTwist ) );
				if ( angle > outMaxAngle ) outMaxAngle = angle;
			}
			SJ_DestroyRagdoll( map, h );
			return true;
		};

		const float kickPlaneLin[3] = { 80.0f, 0.0f, 0.0f };
		const float kickPlaneAng[3] = { 0.0f, -8.0f, 0.0f };
		float maxPlaneAngle = 0.0f;
		REQUIRE( testKick( kickPlaneLin, kickPlaneAng, true, maxPlaneAngle ) );

		const float kickNormalLin[3] = { 0.0f, 80.0f, 0.0f };
		const float kickNormalAng[3] = { 8.0f, 0.0f, 0.0f };
		float maxNormalAngle = 0.0f;
		REQUIRE( testKick( kickNormalLin, kickNormalAng, false, maxNormalAngle ) );

		REQUIRE( maxPlaneAngle > 0.65f && maxPlaneAngle < 1.25f );
		REQUIRE( maxNormalAngle < 0.30f );
	}

	REQUIRE( SJ_FreeMap() );
	return true;
}

// Test 7 (CORR-6 / MISSED-3): Removing the sole SJ_RIGID when no ragdoll exists must not zero gravity for subsequent ragdolls.
bool TestGravityAfterSoleRigidRemoval()
{
	unsigned map = 0;
	REQUIRE( LoadFloorMap( 2, 2048, map ) );
	const char* error = nullptr;

	sjShapeRef_t boxShape{};
	REQUIRE( SJ_TraceCollider( map, MakeBoxTrace(), boxShape, error ) );

	// 1. Create and remove the sole SJ_RIGID while zero ragdolls exist.
	sjRigidInput_t soleRigid = MakeRigidBoxInput( 20.0f, false );
	sjColliderEdit_t addEdit = MakeRigidEdit( boxShape, 1, &soleRigid, 0.0f, 0.0f, 12.0f );
	sjRigidFrame_t rigidFrame{};
	REQUIRE( SJ_StepColliders( map, &addEdit, 1, 60.0f, rigidFrame, error ) );

	sjColliderEdit_t removeEdit = addEdit;
	removeEdit.shape.index = 0;
	removeEdit.rigid = nullptr;
	REQUIRE( SJ_StepColliders( map, &removeEdit, 1, 60.0f, rigidFrame, error ) );

	// 2. Now create a ragdoll above the floor and verify it falls under gravity.
	sjRagdollDef_t boxDef{};
	boxDef.defHash = 0x534A354752415631ULL;
	boxDef.numParts = 1;
	boxDef.numJoints = 0;
	boxDef.parts[0].shapeType = SJ_RSHAPE_BOX;
	SetVec3( boxDef.parts[0].halfExtents, 4.0f, 4.0f, 4.0f );
	boxDef.parts[0].mass = 15.0f;
	SetVec3( boxDef.parts[0].bindOrigin, 0.0f, 0.0f, 60.0f );
	SetIdentityAxis( boxDef.parts[0].bindAxis );
	boxDef.parts[0].parentIdx = -1;

	unsigned defIdx = 0;
	REQUIRE( SJ_RegisterRagdollDef( map, boxDef, defIdx, error ) );

	sjRagdollCreate_t create{};
	create.defIndex = defIdx;
	create.entityTag = 7001ULL;
	create.clipMask = 1u;
	create.contents = 1u;
	create.toneDurationSec = 0.0f;

	unsigned h = 0;
	REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );

	sjRagdollFrame_t ragFrame{};
	for ( int step = 0; step < 60; ++step )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
	}
	REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
	REQUIRE( ragFrame.ragdolls[0].parts[0].origin[2] < 10.0f );
	SJ_DestroyRagdoll( map, h );

	// 3. Verify SJ_SetRagdollDefaultGravity updates world gravity when no rigids exist.
	const float zeroGravity[3] = { 0.0f, 0.0f, 0.0f };
	SJ_SetRagdollDefaultGravity( map, zeroGravity );
	REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );
	for ( int step = 0; step < 30; ++step )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
	}
	REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
	REQUIRE( ragFrame.ragdolls[0].parts[0].origin[2] > 59.5f );

	const float doomGravity[3] = { 0.0f, 0.0f, -1066.0f };
	SJ_SetRagdollDefaultGravity( map, doomGravity );
	REQUIRE( SJ_WakeRagdoll( map, h ) );
	for ( int step = 0; step < 60; ++step )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
	}
	REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
	REQUIRE( ragFrame.ragdolls[0].parts[0].origin[2] < 10.0f );

	SJ_DestroyRagdoll( map, h );
	REQUIRE( SJ_FreeMap() );
	return true;
}

// Test 8: CORR-7 (SetMasks), CORR-11 (SetHeld), CORR-13 (SettleTime), CORR-14 (Destroy wakes resting prop),
// CORR-16 (PutToRest zeroes motor stiffness), and NEW-1 (same-entity/owner wake exclusion).
bool TestMasksWakeNeighborsAndLifecycle()
{
	unsigned map = 0;
	REQUIRE( LoadFloorMap( 2, 2048, map ) );
	const char* error = nullptr;

	sjShapeRef_t boxShape{};
	REQUIRE( SJ_TraceCollider( map, MakeBoxTrace(), boxShape, error ) );

	sjRagdollDef_t padDef{};
	padDef.defHash = 0x534A355041443130ULL;
	padDef.numParts = 1;
	padDef.numJoints = 0;
	padDef.parts[0].shapeType = SJ_RSHAPE_BOX;
	SetVec3( padDef.parts[0].halfExtents, 10.0f, 10.0f, 4.0f );
	padDef.parts[0].mass = 40.0f;
	SetVec3( padDef.parts[0].bindOrigin, 0.0f, 0.0f, 4.0f );
	SetIdentityAxis( padDef.parts[0].bindAxis );
	padDef.parts[0].parentIdx = -1;

	unsigned padDefIdx = 0;
	REQUIRE( SJ_RegisterRagdollDef( map, padDef, padDefIdx, error ) );

	sjRigidFrame_t rigidFrame{};
	sjRagdollFrame_t ragFrame{};

	// 8a (CORR-7): SetMasks enables/disables collision with mask-2 rigid and prevents WakeByBody when clipMask == 0.
	{
		sjRagdollPartPose_t pose{};
		SetVec3( pose.origin, 0.0f, 0.0f, 4.0f );
		SetIdentityAxis( pose.axis );
		sjRagdollCreate_t create{};
		create.defIndex = padDefIdx;
		create.entityTag = 8001ULL;
		create.clipMask = 1u;
		create.contents = 1u;
		create.toneDurationSec = 0.0f;
		create.startSleeping = true;
		create.numParts = 1;
		create.initialPoses = &pose;

		unsigned h = 0;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );

		// Before SetMasks, a layer-2 rigid passes through the layer-1 ragdoll without waking it.
		sjRigidInput_t dropRigid = MakeRigidBoxInput( 15.0f, false );
		dropRigid.mask = 1u | 2u;
		sjColliderEdit_t dropEdit = MakeRigidEdit( boxShape, 1, &dropRigid, 0.0f, 0.0f, 14.0f );
		dropEdit.contents = 2u;
		REQUIRE( SJ_StepColliders( map, &dropEdit, 1, 60.0f, rigidFrame, error ) );
		float passThroughZ = 999.0f;
		for ( int step = 0; step < 30; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
			for ( unsigned i = 0; i < rigidFrame.numPoses; ++i )
			{
				if ( rigidFrame.poses[i].slot == 1u ) passThroughZ = rigidFrame.poses[i].origin[2];
			}
		}
		REQUIRE( passThroughZ < 1.0f );
		REQUIRE( SJ_GetActiveRagdollCount( map ) == 0u );

		// Remove first rigid, then update masks to include layer 2 so a new layer-2 rigid collides and wakes the ragdoll.
		sjColliderEdit_t remRigid = dropEdit;
		remRigid.shape.index = 0;
		remRigid.rigid = nullptr;
		REQUIRE( SJ_StepColliders( map, &remRigid, 1, 60.0f, rigidFrame, error ) );

		REQUIRE( SJ_SetRagdollMasks( map, h, 1u | 2u, 1u | 2u ) );
		dropEdit.serial = SJ_CLIP_SLOTS * 2 + 1;
		REQUIRE( SJ_StepColliders( map, &dropEdit, 1, 60.0f, rigidFrame, error ) );

		bool ragdollWokeByLayer2 = false;
		for ( int step = 0; step < 30; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
			if ( SJ_GetActiveRagdollCount( map ) > 0u )
			{
				ragdollWokeByLayer2 = true;
			}
		}
		REQUIRE( ragdollWokeByLayer2 );

		// Remove the rigid, put ragdoll to rest, zero masks -> overlapping proxy removal must NOT wake it.
		remRigid = dropEdit;
		remRigid.shape.index = 0;
		remRigid.rigid = nullptr;
		REQUIRE( SJ_StepColliders( map, &remRigid, 1, 60.0f, rigidFrame, error ) );
		REQUIRE( SJ_PutRagdollToRest( map, h ) );
		REQUIRE( SJ_SetRagdollMasks( map, h, 0u, 0u ) );

		sjColliderEdit_t proxy{};
		proxy.shape = boxShape;
		proxy.slot = 2;
		proxy.serial = SJ_CLIP_SLOTS + 2;
		proxy.spawn = 8100u;
		proxy.contents = 1u;
		proxy.material = 1u;
		SetIdentityAxis( proxy.axis );
		SetVec3( proxy.origin, 0.0f, 0.0f, 0.0f );
		proxy.motion = SJ_PROXY;
		REQUIRE( SJ_StepColliders( map, &proxy, 1, 60.0f, rigidFrame, error ) );
		proxy.shape.index = 0;
		REQUIRE( SJ_StepColliders( map, &proxy, 1, 60.0f, rigidFrame, error ) );
		REQUIRE( SJ_GetActiveRagdollCount( map ) == 0u );

		SJ_DestroyRagdoll( map, h );
	}

	// 8b (CORR-14): Destroying a ragdoll wakes a sleeping SJ_RIGID resting on top of it.
	{
		sjRigidInput_t restingProp = MakeRigidBoxInput( 15.0f, true );
		sjColliderEdit_t propEdit = MakeRigidEdit( boxShape, 3, &restingProp, 200.0f, 0.0f, 8.2f );
		REQUIRE( SJ_StepColliders( map, &propEdit, 1, 60.0f, rigidFrame, error ) );

		sjRagdollPartPose_t pose{};
		SetVec3( pose.origin, 200.0f, 0.0f, 4.0f );
		SetIdentityAxis( pose.axis );
		sjRagdollCreate_t create{};
		create.defIndex = padDefIdx;
		create.entityTag = 8002ULL;
		create.clipMask = 1u;
		create.contents = 1u;
		create.toneDurationSec = 0.0f;
		create.startSleeping = true;
		create.numParts = 1;
		create.initialPoses = &pose;

		unsigned h = 0;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );
		bool asleepBefore = false;
		REQUIRE( SJ_QueryRigidAsleep( propEdit.serial, asleepBefore ) && asleepBefore );

		SJ_DestroyRagdoll( map, h );

		float propZ = 999.0f;
		for ( int step = 0; step < 45; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
			for ( unsigned i = 0; i < rigidFrame.numPoses; ++i )
			{
				if ( rigidFrame.poses[i].slot == 3u ) propZ = rigidFrame.poses[i].origin[2];
			}
		}
		REQUIRE( propZ < 1.0f );

		sjColliderEdit_t remProp = propEdit;
		remProp.shape.index = 0;
		remProp.rigid = nullptr;
		REQUIRE( SJ_StepColliders( map, &remProp, 1, 60.0f, rigidFrame, error ) );
	}

	// 8c (CORR-16): PutToRest during the tone window must zero motor stiffness permanently.
	{
		sjRagdollDef_t hingeDef{};
		hingeDef.defHash = 0x534A35544F4E4531ULL;
		hingeDef.numParts = 2;
		hingeDef.numJoints = 1;
		hingeDef.selfCollision = false;
		hingeDef.linearDamping = 0.0f;
		hingeDef.angularDamping = 0.0f;

		hingeDef.parts[0].shapeType = SJ_RSHAPE_BOX;
		SetVec3( hingeDef.parts[0].halfExtents, 6.0f, 6.0f, 6.0f );
		hingeDef.parts[0].mass = 10000.0f;
		SetVec3( hingeDef.parts[0].bindOrigin, 0.0f, 0.0f, 100.0f );
		SetIdentityAxis( hingeDef.parts[0].bindAxis );
		hingeDef.parts[0].parentIdx = -1;

		hingeDef.parts[1].shapeType = SJ_RSHAPE_BOX;
		SetVec3( hingeDef.parts[1].halfExtents, 3.0f, 3.0f, 8.0f );
		hingeDef.parts[1].mass = 10.0f;
		SetVec3( hingeDef.parts[1].bindOrigin, 0.0f, 0.0f, 82.0f );
		SetIdentityAxis( hingeDef.parts[1].bindAxis );
		hingeDef.parts[1].parentIdx = 0;

		auto& j = hingeDef.joints[0];
		j.type = SJ_JOINT_HINGE;
		j.parentIdx = 0;
		j.childIdx = 1;
		SetVec3( j.anchor, 0.0f, 0.0f, 92.0f );
		SetVec3( j.twistAxis, 0.0f, 1.0f, 0.0f );
		SetVec3( j.planeAxis, 0.0f, 0.0f, -1.0f );
		j.twistMinRad = -2.5f;
		j.twistMaxRad = 2.5f;
		j.viscousDamping = 0.0f;
		j.toneStiffness = 500.0f;

		unsigned hingeDefIdx = 0;
		REQUIRE( SJ_RegisterRagdollDef( map, hingeDef, hingeDefIdx, error ) );

		auto runToneSwing = [&]( bool callPutToRest, float& outMaxAngle ) -> bool
		{
			sjRagdollCreate_t create{};
			create.defIndex = hingeDefIdx;
			create.entityTag = 8003ULL;
			create.clipMask = 1u;
			create.contents = 1u;
			create.toneDurationSec = 10.0f;
			create.startSleeping = false;
			unsigned h = 0;
			REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );
			REQUIRE( SJ_SetRagdollGravityFactor( map, h, 0.0f ) );
			if ( callPutToRest )
			{
				REQUIRE( SJ_PutRagdollToRest( map, h ) );
				REQUIRE( SJ_WakeRagdoll( map, h ) );
			}
			const float kickLin[3] = { 35.0f, 0.0f, 0.0f };
			const float kickAng[3] = { 0.0f, -3.5f, 0.0f };
			REQUIRE( SJ_SetRagdollVelocity( map, h, 1, kickLin, kickAng, true, true ) );

			outMaxAngle = 0.0f;
			for ( int step = 0; step < 40; ++step )
			{
				REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
				REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
				const auto& p0 = ragFrame.ragdolls[0].parts[0];
				const auto& p1 = ragFrame.ragdolls[0].parts[1];
				float dot = p0.axis[2][0] * p1.axis[2][0] + p0.axis[2][1] * p1.axis[2][1] + p0.axis[2][2] * p1.axis[2][2];
				if ( dot > 1.0f ) dot = 1.0f;
				if ( dot < -1.0f ) dot = -1.0f;
				const float angle = std::acos( dot );
				if ( angle > outMaxAngle ) outMaxAngle = angle;
			}
			SJ_DestroyRagdoll( map, h );
			return true;
		};

		float angleAfterRest = 0.0f, angleWithTone = 0.0f;
		REQUIRE( runToneSwing( true, angleAfterRest ) );
		REQUIRE( runToneSwing( false, angleWithTone ) );
		REQUIRE( angleAfterRest > 0.8f );
		REQUIRE( angleWithTone < 0.25f );
	}

	// 8d (CORR-11): SetHeld freezes an awake ragdoll in place and restores velocity on release.
	{
		sjRagdollPartPose_t pose{};
		SetVec3( pose.origin, 300.0f, 0.0f, 120.0f );
		SetIdentityAxis( pose.axis );
		sjRagdollCreate_t create{};
		create.defIndex = padDefIdx;
		create.entityTag = 8004ULL;
		create.clipMask = 1u;
		create.contents = 1u;
		create.toneDurationSec = 0.0f;
		create.numParts = 1;
		create.initialPoses = &pose;

		unsigned h = 0;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );

		for ( int step = 0; step < 15; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
		}
		REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
		const float heldZ = ragFrame.ragdolls[0].parts[0].origin[2];

		REQUIRE( SJ_SetRagdollHeld( map, h, true ) );
		for ( int step = 0; step < 20; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
		}
		REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
		REQUIRE( std::fabs( ragFrame.ragdolls[0].parts[0].origin[2] - heldZ ) < 0.01f );
		REQUIRE( !ragFrame.ragdolls[0].sleeping );

		REQUIRE( SJ_SetRagdollHeld( map, h, false ) );
		for ( int step = 0; step < 20; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
		}
		REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
		REQUIRE( ragFrame.ragdolls[0].parts[0].origin[2] < heldZ - 30.0f );
		SJ_DestroyRagdoll( map, h );
	}

	// 8e (NEW-1): Retiring a same-entity or owned proxy collider must NOT wake its owning ragdoll; an unrelated proxy DOES.
	{
		sjRagdollPartPose_t pose{};
		SetVec3( pose.origin, -100.0f, 0.0f, 4.0f );
		SetIdentityAxis( pose.axis );
		sjRagdollCreate_t create{};
		create.defIndex = padDefIdx;
		create.entityTag = 9001ULL;
		create.clipMask = 1u;
		create.contents = 1u;
		create.toneDurationSec = 0.0f;
		create.startSleeping = true;
		create.numParts = 1;
		create.initialPoses = &pose;

		unsigned h = 0;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );

		auto addAndRemoveProxy = [&]( unsigned slot, unsigned spawn, unsigned owner ) -> bool
		{
			sjColliderEdit_t p{};
			p.shape = boxShape;
			p.slot = slot;
			p.serial = SJ_CLIP_SLOTS + slot;
			p.spawn = spawn;
			p.owner = owner;
			p.contents = 1u;
			p.material = 1u;
			SetIdentityAxis( p.axis );
			SetVec3( p.origin, -100.0f, 0.0f, 0.0f );
			p.motion = SJ_PROXY;
			REQUIRE( SJ_StepColliders( map, &p, 1, 60.0f, rigidFrame, error ) );
			p.shape.index = 0;
			REQUIRE( SJ_StepColliders( map, &p, 1, 60.0f, rigidFrame, error ) );
			return true;
		};

		REQUIRE( addAndRemoveProxy( 10u, 9001u, 0u ) );
		REQUIRE( SJ_GetActiveRagdollCount( map ) == 0u );

		REQUIRE( addAndRemoveProxy( 11u, 9002u, 9001u ) );
		REQUIRE( SJ_GetActiveRagdollCount( map ) == 0u );

		// Owned rigid dropped onto ragdoll 9001 must pass through (ValidateContact rejects owner == entityTag).
		sjRigidInput_t ownedRigid = MakeRigidBoxInput( 15.0f, false );
		sjColliderEdit_t ownedEdit = MakeRigidEdit( boxShape, 13u, &ownedRigid, -100.0f, 0.0f, 14.0f );
		ownedEdit.spawn = 9004u;
		ownedEdit.owner = 9001u;
		REQUIRE( SJ_StepColliders( map, &ownedEdit, 1, 60.0f, rigidFrame, error ) );
		float ownedZ = 999.0f;
		for ( int step = 0; step < 30; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
			for ( unsigned i = 0; i < rigidFrame.numPoses; ++i )
			{
				if ( rigidFrame.poses[i].slot == 13u ) ownedZ = rigidFrame.poses[i].origin[2];
			}
		}
		REQUIRE( ownedZ < 1.0f );
		REQUIRE( SJ_GetActiveRagdollCount( map ) == 0u );
		ownedEdit.shape.index = 0;
		ownedEdit.rigid = nullptr;
		REQUIRE( SJ_StepColliders( map, &ownedEdit, 1, 60.0f, rigidFrame, error ) );

		REQUIRE( addAndRemoveProxy( 12u, 9003u, 0u ) );
		REQUIRE( SJ_GetActiveRagdollCount( map ) == 1u );

		SJ_DestroyRagdoll( map, h );
	}

	// 8f (CORR-13): SJ_SetRagdollSettleTime controls constrained-island settle duration.
	{
		SJ_SetRagdollSettleTime( map, 1.5f );
		sjRagdollPartPose_t pose{};
		SetVec3( pose.origin, -200.0f, 0.0f, 12.0f );
		SetIdentityAxis( pose.axis );
		sjRagdollCreate_t create{};
		create.defIndex = padDefIdx;
		create.entityTag = 8005ULL;
		create.clipMask = 1u;
		create.contents = 1u;
		create.toneDurationSec = 0.0f;
		create.numParts = 1;
		create.initialPoses = &pose;

		unsigned h = 0;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );

		float settleSec = -1.0f;
		for ( int step = 1; step <= 240; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
			REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
			if ( ragFrame.ragdolls[0].sleeping )
			{
				settleSec = float( step ) / 60.0f;
				break;
			}
		}
		REQUIRE( settleSec > 0.0f && settleSec <= 3.0f );
		SJ_DestroyRagdoll( map, h );
		SJ_SetRagdollSettleTime( map, 5.0f );
	}

	REQUIRE( SJ_FreeMap() );
	return true;
}

// Test 9: Carbon review remediation regressions (C1-MAJOR-1, C1-MAJOR-2, C1-MAJOR-3, C1-MINOR-1, C1-MINOR-2).
bool TestCarbonRemediationRegressions()
{
	unsigned map = 0;
	REQUIRE( LoadFloorMap( 2, 4096, map ) );
	const char* error = nullptr;

	sjShapeRef_t boxShape{};
	REQUIRE( SJ_TraceCollider( map, MakeBoxTrace(), boxShape, error ) );

	sjRagdollDef_t padDef{};
	padDef.defHash = 0x534A354341524250ULL;
	padDef.numParts = 1;
	padDef.numJoints = 0;
	padDef.parts[0].shapeType = SJ_RSHAPE_BOX;
	SetVec3( padDef.parts[0].halfExtents, 10.0f, 10.0f, 4.0f );
	padDef.parts[0].mass = 40.0f;
	SetVec3( padDef.parts[0].bindOrigin, 0.0f, 0.0f, 4.0f );
	SetIdentityAxis( padDef.parts[0].bindAxis );
	padDef.parts[0].parentIdx = -1;
	unsigned padDefIdx = 0;
	REQUIRE( SJ_RegisterRagdollDef( map, padDef, padDefIdx, error ) );

	sjRigidFrame_t rigidFrame{};
	sjRagdollFrame_t ragFrame{};

	// 9a (C1-MAJOR-1): Distal limb hit on a sleeping singleIsland humanoid reports active immediately
	// and SetVelocity(partIdx=-1) activates all parts cleanly without sleeping-velocity asserts.
	{
		const sjRagdollDef_t humDef = BuildHumanoidDef( 0x534A354341524231ULL );
		unsigned humDefIdx = 0;
		REQUIRE( SJ_RegisterRagdollDef( map, humDef, humDefIdx, error ) );

		sjRagdollPartPose_t initPoses[SJ_RAGDOLL_MAX_PARTS]{};
		const float zero3[3] = { 0.0f, 0.0f, 0.0f };
		BuildInitialPoses( humDef, 0.0f, 0.0f, 0.0f, 0.0f, zero3, zero3, initPoses );

		sjRagdollCreate_t create{};
		create.defIndex = humDefIdx;
		create.entityTag = 9100ULL;
		create.clipMask = 1u;
		create.contents = 1u;
		create.toneDurationSec = 0.0f;
		create.startSleeping = true;
		create.numParts = humDef.numParts;
		create.initialPoses = initPoses;
		unsigned h = 0;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );
		REQUIRE( SJ_SetRagdollGravityFactor( map, h, 0.0f ) );
		REQUIRE( SJ_GetActiveRagdollCount( map ) == 0u );

		// Drop a rigid box straight onto distal armL (part 4 at y=18, z=56), far from pelvis (0,0,36).
		sjRigidInput_t dropRigid = MakeRigidBoxInput( 25.0f, false );
		sjColliderEdit_t dropEdit = MakeRigidEdit( boxShape, 1u, &dropRigid, 0.0f, 18.0f, 62.0f );
		REQUIRE( SJ_StepColliders( map, &dropEdit, 1, 60.0f, rigidFrame, error ) );

		bool sawLimbHitActive = false;
		for ( int step = 0; step < 30; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
			REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
			const auto& pub = ragFrame.ragdolls[0];
			const float dzArm = std::fabs( pub.parts[4].origin[2] - initPoses[4].origin[2] );
			if ( dzArm > 0.02f || !pub.sleeping || SJ_GetActiveRagdollCount( map ) > 0u )
			{
				REQUIRE( SJ_GetActiveRagdollCount( map ) > 0u );
				REQUIRE( !pub.sleeping );
				sawLimbHitActive = true;
				break;
			}
		}
		REQUIRE( sawLimbHitActive );

		const float vLin[3] = { 15.0f, 0.0f, 0.0f };
		const float vAng[3] = { 0.0f, 0.5f, 0.0f };
		REQUIRE( SJ_SetRagdollVelocity( map, h, -1, vLin, vAng, true, true ) );
		for ( int step = 0; step < 5; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
			REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
			for ( unsigned p = 0; p < ragFrame.ragdolls[0].numParts; ++p )
			{
				REQUIRE( IsValidPose( ragFrame.ragdolls[0].parts[p] ) );
			}
		}

		sjColliderEdit_t remDrop = dropEdit;
		remDrop.shape.index = 0;
		remDrop.rigid = nullptr;
		REQUIRE( SJ_StepColliders( map, &remDrop, 1, 60.0f, rigidFrame, error ) );
		SJ_DestroyRagdoll( map, h );
	}

	// 9b (C1-MAJOR-2): Mutating another ragdoll between StepColliders and QueryRagdollFrame must preserve
	// moved + impact flags; repeated Wake() on an already-awake ragdoll must not prevent settling.
	{
		sjRagdollPartPose_t pose{};
		SetVec3( pose.origin, -100.0f, 0.0f, 14.0f );
		SetIdentityAxis( pose.axis );
		sjRagdollCreate_t create{};
		create.defIndex = padDefIdx;
		create.entityTag = 9101ULL;
		create.clipMask = 1u;
		create.contents = 1u;
		create.toneDurationSec = 0.0f;
		create.numParts = 1;
		create.initialPoses = &pose;
		unsigned h = 0;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );

		bool sawPreservedMovedAndImpact = false;
		for ( int step = 0; step < 30; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );

			// Trigger publishedDirty = true BEFORE SJ_QueryRagdollFrame via an unrelated ragdoll creation.
			sjRagdollPartPose_t dummyPose{};
			SetVec3( dummyPose.origin, 400.0f, 0.0f, 4.0f );
			SetIdentityAxis( dummyPose.axis );
			sjRagdollCreate_t dummyCreate = create;
			dummyCreate.entityTag = 9199ULL;
			dummyCreate.startSleeping = true;
			dummyCreate.initialPoses = &dummyPose;
			unsigned dummyH = 0;
			REQUIRE( SJ_CreateRagdoll( map, dummyCreate, dummyH, error ) && dummyH != 0 );

			REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) );
			for ( unsigned i = 0; i < ragFrame.numRagdolls; ++i )
			{
				if ( ragFrame.ragdolls[i].handle == h )
				{
					if ( ragFrame.ragdolls[i].impact.valid && ragFrame.ragdolls[i].moved )
					{
						sawPreservedMovedAndImpact = true;
					}
				}
			}
			SJ_DestroyRagdoll( map, dummyH );
			if ( sawPreservedMovedAndImpact ) break;
		}
		REQUIRE( sawPreservedMovedAndImpact );
		SJ_DestroyRagdoll( map, h );

		// Repeated Wake() on an already-awake ragdoll must be a no-op and allow normal settling.
		SJ_SetRagdollSettleTime( map, 1.5f );
		SetVec3( pose.origin, -140.0f, 0.0f, 10.0f );
		create.entityTag = 9102ULL;
		create.initialPoses = &pose;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );
		bool settledDespiteWakeSpam = false;
		for ( int step = 1; step <= 210; ++step )
		{
			REQUIRE( SJ_WakeRagdoll( map, h ) );
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
			REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
			if ( ragFrame.ragdolls[0].sleeping )
			{
				settledDespiteWakeSpam = true;
				break;
			}
		}
		REQUIRE( settledDespiteWakeSpam );
		SJ_DestroyRagdoll( map, h );
		SJ_SetRagdollSettleTime( map, 5.0f );
	}

	// 9c (C1-MAJOR-3): Held ragdoll PutToRest (no IsDynamic assert), Helltime hold/release timer preservation,
	// and held SetPose publishing moved + updated cachedPoses.
	{
		sjRagdollPartPose_t pose{};
		SetVec3( pose.origin, 100.0f, 0.0f, 20.0f );
		SetIdentityAxis( pose.axis );
		sjRagdollCreate_t create{};
		create.defIndex = padDefIdx;
		create.entityTag = 9103ULL;
		create.clipMask = 1u;
		create.contents = 1u;
		create.toneDurationSec = 0.0f;
		create.numParts = 1;
		create.initialPoses = &pose;
		unsigned h = 0;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );

		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
		REQUIRE( SJ_SetRagdollHeld( map, h, true ) );
		REQUIRE( SJ_PutRagdollToRest( map, h ) );
		REQUIRE( SJ_SetRagdollHeld( map, h, false ) );
		for ( int step = 0; step < 5; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
		}
		REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
		REQUIRE( ragFrame.ragdolls[0].sleeping );
		REQUIRE( std::fabs( ragFrame.ragdolls[0].parts[0].linear[2] ) < 0.01f );
		SJ_DestroyRagdoll( map, h );

		// Mixed-clock Helltime hold/release toggling must preserve mActiveTime so ragdoll still settles.
		SJ_SetRagdollSettleTime( map, 1.5f );
		SetVec3( pose.origin, 100.0f, 50.0f, 10.0f );
		create.entityTag = 9104ULL;
		create.initialPoses = &pose;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );
		bool settledAcrossHoldToggles = false;
		for ( int step = 1; step <= 240; ++step )
		{
			if ( ( step % 4 ) == 0 )
			{
				REQUIRE( SJ_SetRagdollHeld( map, h, true ) );
				REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
				REQUIRE( SJ_SetRagdollHeld( map, h, false ) );
			}
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
			REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
			if ( ragFrame.ragdolls[0].sleeping )
			{
				settledAcrossHoldToggles = true;
				break;
			}
		}
		REQUIRE( settledAcrossHoldToggles );
		SJ_DestroyRagdoll( map, h );
		SJ_SetRagdollSettleTime( map, 5.0f );

		// SetPose while held must refresh cachedPoses and report moved = true.
		SetVec3( pose.origin, 100.0f, 100.0f, 4.0f );
		create.entityTag = 9105ULL;
		create.startSleeping = true;
		create.initialPoses = &pose;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );
		REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
		REQUIRE( SJ_SetRagdollHeld( map, h, true ) );
		REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );

		SetVec3( pose.origin, 125.0f, 100.0f, 4.0f );
		REQUIRE( SJ_SetRagdollPose( map, h, &pose, 1, false ) );
		REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
		REQUIRE( ragFrame.ragdolls[0].moved );
		REQUIRE( std::fabs( ragFrame.ragdolls[0].parts[0].origin[0] - 125.0f ) < 0.05f );
		SJ_DestroyRagdoll( map, h );
	}

	// 9d (C1-MINOR-1 & C1-MINOR-2): Teleport & partial mask bit clear wake resting props; Hinge accepts separate child axes.
	{
		// Teleport wakes resting prop.
		sjRigidInput_t propIn = MakeRigidBoxInput( 15.0f, true );
		sjColliderEdit_t propEdit = MakeRigidEdit( boxShape, 4u, &propIn, 200.0f, 100.0f, 8.2f );
		REQUIRE( SJ_StepColliders( map, &propEdit, 1, 60.0f, rigidFrame, error ) );

		sjRagdollPartPose_t pose{};
		SetVec3( pose.origin, 200.0f, 100.0f, 4.0f );
		SetIdentityAxis( pose.axis );
		sjRagdollCreate_t create{};
		create.defIndex = padDefIdx;
		create.entityTag = 9106ULL;
		create.clipMask = 1u;
		create.contents = 1u;
		create.toneDurationSec = 0.0f;
		create.startSleeping = true;
		create.numParts = 1;
		create.initialPoses = &pose;
		unsigned h = 0;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );
		bool asleepBefore = false;
		REQUIRE( SJ_QueryRigidAsleep( propEdit.serial, asleepBefore ) && asleepBefore );

		SetVec3( pose.origin, 260.0f, 100.0f, 4.0f );
		REQUIRE( SJ_SetRagdollPose( map, h, &pose, 1, false ) );
		float propZ = 999.0f;
		for ( int step = 0; step < 45; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
			for ( unsigned i = 0; i < rigidFrame.numPoses; ++i )
			{
				if ( rigidFrame.poses[i].slot == 4u ) propZ = rigidFrame.poses[i].origin[2];
			}
		}
		REQUIRE( propZ < 1.0f );
		sjColliderEdit_t remProp = propEdit;
		remProp.shape.index = 0;
		remProp.rigid = nullptr;
		REQUIRE( SJ_StepColliders( map, &remProp, 1, 60.0f, rigidFrame, error ) );
		SJ_DestroyRagdoll( map, h );

		// Partial mask bit removal (1|2 -> 1) wakes resting layer-2 prop.
		sjRigidInput_t prop2In = MakeRigidBoxInput( 15.0f, true );
		prop2In.mask = 2u;
		sjColliderEdit_t prop2Edit = MakeRigidEdit( boxShape, 5u, &prop2In, 200.0f, 160.0f, 8.2f );
		prop2Edit.contents = 2u;
		REQUIRE( SJ_StepColliders( map, &prop2Edit, 1, 60.0f, rigidFrame, error ) );

		SetVec3( pose.origin, 200.0f, 160.0f, 4.0f );
		create.entityTag = 9107ULL;
		create.clipMask = 1u | 2u;
		create.contents = 1u | 2u;
		create.initialPoses = &pose;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );
		asleepBefore = false;
		REQUIRE( SJ_QueryRigidAsleep( prop2Edit.serial, asleepBefore ) && asleepBefore );

		REQUIRE( SJ_SetRagdollMasks( map, h, 1u, 1u ) );
		float prop2Z = 999.0f;
		for ( int step = 0; step < 45; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
			for ( unsigned i = 0; i < rigidFrame.numPoses; ++i )
			{
				if ( rigidFrame.poses[i].slot == 5u ) prop2Z = rigidFrame.poses[i].origin[2];
			}
		}
		REQUIRE( prop2Z < 1.0f );
		sjColliderEdit_t remProp2 = prop2Edit;
		remProp2.shape.index = 0;
		remProp2.rigid = nullptr;
		REQUIRE( SJ_StepColliders( map, &remProp2, 1, 60.0f, rigidFrame, error ) );
		SJ_DestroyRagdoll( map, h );

		// C1-MINOR-2: Hinge with useSeparateChildAxes = true registers and steps cleanly.
		sjRagdollDef_t hingeSepDef{};
		hingeSepDef.defHash = 0x534A3548494E4732ULL;
		hingeSepDef.numParts = 2;
		hingeSepDef.numJoints = 1;
		hingeSepDef.parts[0].shapeType = SJ_RSHAPE_BOX;
		SetVec3( hingeSepDef.parts[0].halfExtents, 4.0f, 4.0f, 4.0f );
		hingeSepDef.parts[0].mass = 20.0f;
		SetVec3( hingeSepDef.parts[0].bindOrigin, 0.0f, 0.0f, 30.0f );
		SetIdentityAxis( hingeSepDef.parts[0].bindAxis );
		hingeSepDef.parts[0].parentIdx = -1;
		hingeSepDef.parts[1].shapeType = SJ_RSHAPE_BOX;
		SetVec3( hingeSepDef.parts[1].halfExtents, 3.0f, 3.0f, 6.0f );
		hingeSepDef.parts[1].mass = 15.0f;
		SetVec3( hingeSepDef.parts[1].bindOrigin, 0.0f, 0.0f, 18.0f );
		SetIdentityAxis( hingeSepDef.parts[1].bindAxis );
		hingeSepDef.parts[1].parentIdx = 0;
		auto& jh = hingeSepDef.joints[0];
		jh.type = SJ_JOINT_HINGE;
		jh.parentIdx = 0;
		jh.childIdx = 1;
		SetVec3( jh.anchor, 0.0f, 0.0f, 25.0f );
		SetVec3( jh.twistAxis, 0.0f, 1.0f, 0.0f );
		SetVec3( jh.planeAxis, 1.0f, 0.0f, 0.0f );
		SetVec3( jh.twistAxis2, 0.0f, 1.0f, 0.0f );
		SetVec3( jh.planeAxis2, 0.0f, 0.0f, 1.0f );
		jh.useSeparateChildAxes = true;
		jh.twistMinRad = -0.2f;
		jh.twistMaxRad = 0.2f;
		jh.viscousDamping = 2.0f;
		unsigned hingeSepIdx = 0;
		REQUIRE( SJ_RegisterRagdollDef( map, hingeSepDef, hingeSepIdx, error ) );

		sjRagdollCreate_t hCreate{};
		hCreate.defIndex = hingeSepIdx;
		hCreate.entityTag = 9108ULL;
		hCreate.clipMask = 1u;
		hCreate.contents = 1u;
		hCreate.toneDurationSec = 0.0f;
		REQUIRE( SJ_CreateRagdoll( map, hCreate, h, error ) && h != 0 );
		for ( int step = 0; step < 20; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
			REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
			REQUIRE( IsValidPose( ragFrame.ragdolls[0].parts[0] ) && IsValidPose( ragFrame.ragdolls[0].parts[1] ) );
		}
		SJ_DestroyRagdoll( map, h );
	}

	// 9e (3A MINOR-4): Ragdoll dropping onto an SJ_CompoundCollider decodes per-part contents and populates impact metadata.
	{
		sjCompoundPart_t compParts[2]{};
		compParts[0].shape = boxShape;
		SetVec3( compParts[0].origin, 0.0f, 0.0f, 0.0f );
		SetIdentityAxis( compParts[0].axis );
		compParts[0].partId = 0u;
		compParts[0].contents = 4u;
		compParts[0].material = 77;

		compParts[1].shape = boxShape;
		SetVec3( compParts[1].origin, 0.0f, 0.0f, -20.0f );
		SetIdentityAxis( compParts[1].axis );
		compParts[1].partId = 1u;
		compParts[1].contents = 2u;
		compParts[1].material = 88;

		sjShapeRef_t compShape{};
		REQUIRE( SJ_CompoundCollider( map, compParts, 2u, compShape, error ) && error == nullptr );

		sjColliderEdit_t compEdit{};
		compEdit.serial = 1ULL * SJ_CLIP_SLOTS + 6u;
		compEdit.slot = 6u;
		compEdit.spawn = 9200u;
		compEdit.contents = 1u; // Part 0 overrides with contents = 4u, material = 77.
		compEdit.material = 19u;
		compEdit.clipId = 3;
		compEdit.motion = SJ_FIXED;
		compEdit.shape = compShape;
		SetVec3( compEdit.origin, -250.0f, 0.0f, 0.0f );
		SetIdentityAxis( compEdit.axis );
		REQUIRE( SJ_StepColliders( map, &compEdit, 1u, 60.0f, rigidFrame, error ) );

		sjRagdollPartPose_t pose{};
		SetVec3( pose.origin, -250.0f, 0.0f, 22.0f );
		SetIdentityAxis( pose.axis );
		sjRagdollCreate_t create{};
		create.defIndex = padDefIdx;
		create.entityTag = 9109ULL;
		create.clipMask = 4u;
		create.contents = 1u;
		create.toneDurationSec = 0.0f;
		create.numParts = 1;
		create.initialPoses = &pose;
		unsigned h = 0;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );

		bool sawCompoundImpact = false;
		unsigned impactContents = 0u;
		unsigned impactMaterial = 0u;
		unsigned impactPoly = 0u;
		float ragZ = 0.0f;
		for ( int step = 0; step < 45; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
			REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
			const auto& pub = ragFrame.ragdolls[0];
			ragZ = pub.parts[0].origin[2];
			if ( pub.impact.valid && pub.impact.otherSpawn == 9200u )
			{
				sawCompoundImpact = true;
				impactContents = pub.impact.hit.contents;
				impactMaterial = pub.impact.hit.materialID;
				impactPoly = pub.impact.hit.polygonID;
			}
		}
		REQUIRE( sawCompoundImpact );
		REQUIRE( impactContents == 4u );
		REQUIRE( impactMaterial == 77u );
		REQUIRE( impactPoly == 1u );
		REQUIRE( ragZ > 10.0f );

		sjColliderEdit_t remComp = compEdit;
		remComp.shape.index = 0;
		REQUIRE( SJ_StepColliders( map, &remComp, 1u, 60.0f, rigidFrame, error ) );
		SJ_DestroyRagdoll( map, h );
	}

	REQUIRE( SJ_FreeMap() );
	return true;
}

// Test 10 (SJ5 mandatory stress gate, 00-PLAN.md:334):
// 50 humanoid 10-part ragdolls (500 parts) crashing onto and settling across a 500-box rigid pile (1,001 total bodies)
// on 4 threads: zero errors/NaNs, steady-state joint stretch <= 1.0 u, clean sleep, median step time < 2.0 ms (--performance).
bool Test50RagdollsOn500BoxPileStress( bool performance )
{
	unsigned map = 0;
	REQUIRE( LoadFloorMap( 4, 8192, map ) );

	const char* error = nullptr;
	sjShapeRef_t boxShape{};
	REQUIRE( SJ_TraceCollider( map, MakeBoxTrace12(), boxShape, error ) && SJ_CanSimulate( boxShape ) );

	const sjRagdollDef_t def = BuildHumanoidDef( 0x534A353530524147ULL );
	unsigned defIdx = 0;
	REQUIRE( SJ_RegisterRagdollDef( map, def, defIdx, error ) && error == nullptr );

	// Build 10 genuinely contacting 3-layer staggered brick pyramids (25 + 16 + 9 = 50 boxes each, 500 total)
	// of 12x12x12 u dynamic boxes (25..40 lb) arranged across the floor with tight 12.02 u lateral spacing.
	constexpr unsigned kNumPiles = 10u;
	constexpr unsigned kBoxesPerPile = 50u;
	constexpr unsigned kNumBoxes = kNumPiles * kBoxesPerPile;
	float pileCenters[kNumPiles][2]{};
	for ( unsigned p = 0; p < kNumPiles; ++p )
	{
		const unsigned px = p % 5u;
		const unsigned py = p / 5u;
		pileCenters[p][0] = ( float( px ) - 2.0f ) * 190.0f;
		pileCenters[p][1] = ( float( py ) - 0.5f ) * 220.0f;
	}
	std::vector<sjRigidInput_t> boxInputs( kNumBoxes );
	std::vector<sjColliderEdit_t> boxEdits( kNumBoxes );
	for ( unsigned p = 0; p < kNumPiles; ++p )
	{
		unsigned bi = 0;
		const unsigned layerDim[3] = { 5u, 4u, 3u };
		for ( unsigned iz = 0; iz < 3u; ++iz )
		{
			const unsigned dim = layerDim[iz];
			const float halfDim = 0.5f * float( dim - 1u );
			for ( unsigned iy = 0; iy < dim; ++iy )
			{
				for ( unsigned ix = 0; ix < dim; ++ix )
				{
					const unsigned i = p * kBoxesPerPile + bi++;
					const float massLb = 25.0f + float( ( ix + iy + iz ) % 4u ) * 5.0f;
					boxInputs[i] = MakeRigidBoxInput12( massLb, false );
					const float x = pileCenters[p][0] + ( float( ix ) - halfDim ) * 12.02f;
					const float y = pileCenters[p][1] + ( float( iy ) - halfDim ) * 12.02f;
					const float z = 0.05f + float( iz ) * 12.02f;
					boxEdits[i] = MakeRigidEdit( boxShape, 1u + i, &boxInputs[i], x, y, z );
				}
			}
		}
	}

	constexpr int kHz = 60;
	sjRigidFrame_t rigidFrame{};
	sjRagdollFrame_t ragFrame{};
	std::vector<bool> boxSleeping( kNumBoxes, false );
	std::vector<float> preImpactBoxPos( kNumBoxes * 3u, 0.0f );
	for ( unsigned i = 0; i < kNumBoxes; ++i )
	{
		preImpactBoxPos[i * 3u + 0u] = boxEdits[i].origin[0];
		preImpactBoxPos[i * 3u + 1u] = boxEdits[i].origin[1];
		preImpactBoxPos[i * 3u + 2u] = boxEdits[i].origin[2];
	}

	// Let the 500-box pyramids settle before the ragdoll wave hits.
	constexpr int kPreSettleSteps = 75;
	for ( int step = 0; step < kPreSettleSteps; ++step )
	{
		const sjColliderEdit_t* editsPtr = ( step == 0 ) ? boxEdits.data() : nullptr;
		const unsigned editCount = ( step == 0 ) ? kNumBoxes : 0u;
		REQUIRE( SJ_StepColliders( map, editsPtr, editCount, float( kHz ), rigidFrame, error ) );
		for ( unsigned p = 0; p < rigidFrame.numPoses; ++p )
		{
			const auto& pose = rigidFrame.poses[p];
			REQUIRE( IsFiniteVec3( pose.origin ) && IsFiniteVec3( pose.linear ) && IsFiniteVec3( pose.angular ) );
			REQUIRE( std::abs( pose.origin[0] ) < 10000.0f && std::abs( pose.origin[1] ) < 10000.0f && std::abs( pose.origin[2] ) < 10000.0f );
			if ( pose.slot >= 1u && pose.slot <= kNumBoxes )
			{
				const unsigned idx = pose.slot - 1u;
				boxSleeping[idx] = pose.sleeping;
				preImpactBoxPos[idx * 3u + 0u] = pose.origin[0];
				preImpactBoxPos[idx * 3u + 1u] = pose.origin[1];
				preImpactBoxPos[idx * 3u + 2u] = pose.origin[2];
			}
		}
	}

	// Spawn 50 humanoid 10-part ragdolls (5 per pyramid arranged around the perimeter, launching inward).
	// Total Jolt bodies: 50 * 10 (ragdoll parts) + 500 (boxes) + 1 (static floor) = 1,001 bodies.
	constexpr unsigned kNumRagdolls = 50u;
	unsigned handles[kNumRagdolls]{};
	for ( unsigned i = 0; i < kNumRagdolls; ++i )
	{
		const unsigned pileIdx = i / 5u;
		const unsigned localIdx = i % 5u;
		const float angle = float( localIdx ) * ( 2.0f * 3.14159265f / 5.0f );
		const float ca = std::cos( angle );
		const float sa = std::sin( angle );
		const float radius = 56.0f;
		const float ox = pileCenters[pileIdx][0] + ca * radius;
		const float oy = pileCenters[pileIdx][1] + sa * radius;
		const float oz = -14.0f;
		const float pitch = 0.75f + 0.04f * float( localIdx );
		const float initLin[3] = { -ca * 260.0f, -sa * 260.0f, -10.0f };
		const float initAng[3] = { 0.15f * float( int( i % 3u ) - 1 ), 0.35f, 0.1f * float( int( ( i + 1u ) % 3u ) - 1 ) };

		sjRagdollPartPose_t initPoses[SJ_RAGDOLL_MAX_PARTS]{};
		BuildInitialPoses( def, ox, oy, oz, pitch, initLin, initAng, initPoses );

		sjRagdollCreate_t create{};
		create.defIndex = defIdx;
		create.entityTag = 5000ULL + i;
		create.clipMask = 1u;
		create.contents = 1u;
		create.toneDurationSec = 0.30f;
		create.numParts = def.numParts;
		create.initialPoses = initPoses;

		REQUIRE( SJ_CreateRagdoll( map, create, handles[i], error ) && handles[i] != 0 && error == nullptr );
	}
	SJ_SetRagdollSettleTime( map, 3.5f );

	constexpr int kSteps = 420; // 7.0 s at 60 Hz across impact + settle window
	std::vector<double> activeStepMs;
	activeStepMs.reserve( kSteps );
	std::vector<float> boxMaxDisp( kNumBoxes, 0.0f );
	float maxBoxPostImpactDisp = 0.0f;
	double peakPileupStepMs = 0.0;
	double settledTotalMs = 0.0;
	int settledSamples = 0;
	float maxSteadyStretchU = 0.0f;

	for ( int step = 0; step < kSteps; ++step )
	{
		const auto t0 = std::chrono::steady_clock::now();
		REQUIRE( SJ_StepColliders( map, nullptr, 0u, float( kHz ), rigidFrame, error ) );
		REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) );
		const double ms = std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count();

		for ( unsigned p = 0; p < rigidFrame.numPoses; ++p )
		{
			const auto& pose = rigidFrame.poses[p];
			REQUIRE( IsFiniteVec3( pose.origin ) && IsFiniteVec3( pose.linear ) && IsFiniteVec3( pose.angular ) );
			REQUIRE( std::abs( pose.origin[0] ) < 10000.0f && std::abs( pose.origin[1] ) < 10000.0f && std::abs( pose.origin[2] ) < 10000.0f );
			if ( pose.slot >= 1u && pose.slot <= kNumBoxes )
			{
				const unsigned idx = pose.slot - 1u;
				boxSleeping[idx] = pose.sleeping;
				const float dx = pose.origin[0] - preImpactBoxPos[idx * 3u + 0u];
				const float dy = pose.origin[1] - preImpactBoxPos[idx * 3u + 1u];
				const float dz = pose.origin[2] - preImpactBoxPos[idx * 3u + 2u];
				const float disp = std::sqrt( dx * dx + dy * dy + dz * dz );
				if ( disp > boxMaxDisp[idx] )
				{
					boxMaxDisp[idx] = disp;
				}
				if ( disp > maxBoxPostImpactDisp )
				{
					maxBoxPostImpactDisp = disp;
				}
			}
		}

		bool allBoxesAsleep = true;
		for ( unsigned i = 0; i < kNumBoxes; ++i )
		{
			if ( !boxSleeping[i] )
			{
				allBoxesAsleep = false;
				break;
			}
		}

		if ( ragFrame.activeCount >= 5u )
		{
			activeStepMs.push_back( ms );
		}
		if ( step < 180 && ms > peakPileupStepMs )
		{
			peakPileupStepMs = ms;
		}
		if ( ragFrame.activeCount == 0u && allBoxesAsleep )
		{
			settledTotalMs += ms;
			++settledSamples;
		}

		REQUIRE( ragFrame.numRagdolls == kNumRagdolls && ragFrame.totalCount == kNumRagdolls );
		for ( unsigned r = 0; r < ragFrame.numRagdolls; ++r )
		{
			const auto& pub = ragFrame.ragdolls[r];
			REQUIRE( pub.numParts == def.numParts && pub.parts != nullptr );
			for ( unsigned p = 0; p < pub.numParts; ++p )
			{
				REQUIRE( IsValidPose( pub.parts[p] ) );
			}
			if ( step >= kSteps - 60 )
			{
				const float stretch = MaxJointSeparation( def, pub.parts );
				if ( stretch > maxSteadyStretchU )
				{
					maxSteadyStretchU = stretch;
				}
			}
		}
	}

	unsigned sleepingRagdolls = 0u;
	for ( unsigned r = 0; r < ragFrame.numRagdolls; ++r )
	{
		if ( ragFrame.ragdolls[r].sleeping )
		{
			++sleepingRagdolls;
		}
	}
	unsigned sleepingBoxes = 0u;
	unsigned displacedBoxes = 0u;
	for ( unsigned i = 0; i < kNumBoxes; ++i )
	{
		if ( boxSleeping[i] )
		{
			++sleepingBoxes;
		}
		if ( boxMaxDisp[i] > 0.5f )
		{
			++displacedBoxes;
		}
	}

	REQUIRE( !activeStepMs.empty() && activeStepMs.size() >= 100u );
	std::sort( activeStepMs.begin(), activeStepMs.end() );
	const size_t nActive = activeStepMs.size();
	const double activeMedianMs = ( nActive % 2u == 1u )
		? activeStepMs[nActive / 2u]
		: 0.5 * ( activeStepMs[nActive / 2u - 1u] + activeStepMs[nActive / 2u] );
	const double p95ActiveMs = activeStepMs[std::min( nActive - 1u, size_t( double( nActive ) * 0.95 ) )];
	const double settledStepMs = settledSamples > 0 ? ( settledTotalMs / double( settledSamples ) ) : 0.0;

	std::printf( "Test50RagdollsOn500BoxPileStress: activeSteps=%zu activeMedianMs=%.3f p95ActiveMs=%.3f peakPileupStepMs=%.3f settledStepMs=%.3f displacedBoxes=%u/500 maxBoxDisp=%.3f maxSteadyStretchU=%.4f sleepingRagdolls=%u/50 sleepingBoxes=%u/500\n",
		nActive, activeMedianMs, p95ActiveMs, peakPileupStepMs, settledStepMs, displacedBoxes, maxBoxPostImpactDisp, maxSteadyStretchU, sleepingRagdolls, sleepingBoxes );
	std::fflush( stdout );

	REQUIRE( maxSteadyStretchU <= 1.0f );
	REQUIRE( sleepingRagdolls == kNumRagdolls );
	REQUIRE( sleepingBoxes == kNumBoxes );
	REQUIRE( SJ_GetActiveRagdollCount( map ) == 0u );
	REQUIRE( displacedBoxes >= 150u && maxBoxPostImpactDisp > 0.5f );
	if ( performance )
	{
		REQUIRE( activeMedianMs < 2.0 );
	}

	for ( unsigned i = 0; i < kNumRagdolls; ++i )
	{
		SJ_DestroyRagdoll( map, handles[i] );
	}
	REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 0 && ragFrame.totalCount == 0 && ragFrame.activeCount == 0 );
	REQUIRE( SJ_GetActiveRagdollCount( map ) == 0u );
	REQUIRE( SJ_FreeMap() );
	return true;
}

bool TestNeonBiomechanicsContinuityAndBuoyancy()
{
	unsigned map = 0;
	REQUIRE( LoadFloorMap( 4, 4096u, map ) );
	const char* error = nullptr;
	sjRigidFrame_t rigidFrame{};
	sjRagdollFrame_t ragFrame{};

	const sjRagdollDef_t def = BuildHumanoidDef( 0x534A354E454F4E31ULL );
	unsigned defIdx = 0;
	REQUIRE( SJ_RegisterRagdollDef( map, def, defIdx, error ) && !error );

	// 1. NM-19 GetDefPartMasses + FS3-15/NB-12 initialActiveTime continuity + NB-13 held ActiveCount + SetPartMass.
	{
		float defMasses[SJ_RAGDOLL_MAX_PARTS]{};
		unsigned outCount = 0;
		REQUIRE( SJ_GetRagdollDefPartMasses( map, defIdx, defMasses, SJ_RAGDOLL_MAX_PARTS, outCount ) );
		REQUIRE( outCount == def.numParts );
		for ( unsigned i = 0; i < outCount; ++i )
		{
			REQUIRE( std::isfinite( defMasses[i] ) && defMasses[i] > 0.5f && defMasses[i] < 200.0f );
		}

		sjRagdollPartPose_t poses[SJ_RAGDOLL_MAX_PARTS]{};
		const float zero[3] = { 0.0f, 0.0f, 0.0f };
		BuildInitialPoses( def, 0.0f, 0.0f, 16.0f, 0.0f, zero, zero, poses );

		sjRagdollCreate_t create{};
		create.defIndex = defIdx;
		create.entityTag = 9501ULL;
		create.clipMask = 1u;
		create.contents = 1u;
		create.toneDurationSec = 0.30f;
		create.initialActiveTime = 2.5f;
		create.startSleeping = false;
		create.numParts = def.numParts;
		create.initialPoses = poses;

		unsigned h = 0;
		REQUIRE( SJ_CreateRagdoll( map, create, h, error ) && h != 0 );
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
		REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
		REQUIRE( ragFrame.ragdolls[0].activeTime >= 2.5f );

		REQUIRE( SJ_SetRagdollPartMass( map, h, 2, 45.0f ) );
		REQUIRE( !SJ_SetRagdollPartMass( map, h, -1, 45.0f ) );
		REQUIRE( !SJ_SetRagdollPartMass( map, h, int( def.numParts ), 45.0f ) );
		REQUIRE( !SJ_SetRagdollPartMass( map, h, 2, 0.0f ) );
		REQUIRE( !SJ_SetRagdollPartMass( map, h, 2, -10.0f ) );

		// NB-13: ActiveCount counts held ragdolls using wasActiveBeforeHold.
		REQUIRE( SJ_GetActiveRagdollCount( map ) == 1u );
		REQUIRE( SJ_SetRagdollHeld( map, h, true ) );
		REQUIRE( SJ_GetActiveRagdollCount( map ) == 1u );
		REQUIRE( SJ_SetRagdollHeld( map, h, false ) );
		REQUIRE( SJ_GetActiveRagdollCount( map ) == 1u );

		SJ_DestroyRagdoll( map, h );
	}

	// 2. NM-18 Biological torque-bounded blast fold:
	//    A heavy chest blast saturates joint muscle-tone torque limits and folds limbs
	//    significantly more than a gentle nudge even while tone is active, with finite poses.
	{
		sjRagdollPartPose_t posesA[SJ_RAGDOLL_MAX_PARTS]{}, posesB[SJ_RAGDOLL_MAX_PARTS]{};
		const float zero[3] = { 0.0f, 0.0f, 0.0f };
		BuildInitialPoses( def, 0.0f, -96.0f, 64.0f, 0.0f, zero, zero, posesA );
		BuildInitialPoses( def, 0.0f,  96.0f, 64.0f, 0.0f, zero, zero, posesB );

		sjRagdollCreate_t createA{};
		createA.defIndex = defIdx;
		createA.entityTag = 9502ULL;
		createA.clipMask = 1u;
		createA.contents = 1u;
		createA.toneDurationSec = 1.0f;
		createA.numParts = def.numParts;
		createA.initialPoses = posesA;

		sjRagdollCreate_t createB = createA;
		createB.entityTag = 9503ULL;
		createB.initialPoses = posesB;

		unsigned hBlast = 0, hGentle = 0;
		REQUIRE( SJ_CreateRagdoll( map, createA, hBlast, error ) && hBlast != 0 );
		REQUIRE( SJ_CreateRagdoll( map, createB, hGentle, error ) && hGentle != 0 );
		REQUIRE( SJ_SetRagdollGravityFactor( map, hBlast, 0.0f ) );
		REQUIRE( SJ_SetRagdollGravityFactor( map, hGentle, 0.0f ) );

		sjRagdollImpulse_t blastImp{};
		blastImp.hitPartIdx = 2; // chest
		std::memcpy( blastImp.point, posesA[2].origin, sizeof( blastImp.point ) );
		SetVec3( blastImp.dir, 1.0f, 0.0f, 0.0f );
		blastImp.mag = 28000.0f;
		blastImp.spread = 0.25f;
		blastImp.maxDeltaV = 600.0f;
		blastImp.maxDeltaW = 20.0f;
		REQUIRE( SJ_QueueRagdollImpulse( map, hBlast, blastImp ) );

		sjRagdollImpulse_t gentleImp = blastImp;
		std::memcpy( gentleImp.point, posesB[2].origin, sizeof( gentleImp.point ) );
		gentleImp.mag = 500.0f;
		REQUIRE( SJ_QueueRagdollImpulse( map, hGentle, gentleImp ) );

		for ( int step = 0; step < 20; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
		}
		REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 2 );

		auto measureFold = [&]( const sjRagdollPublished_t& pub ) -> float
		{
			auto angleBetween = []( const float a[3], const float b[3] )
			{
				float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
				if ( d > 1.0f ) d = 1.0f;
				if ( d < -1.0f ) d = -1.0f;
				return std::acos( d );
			};
			return angleBetween( pub.parts[0].axis[2], pub.parts[2].axis[2] ) +
				   angleBetween( pub.parts[2].axis[2], pub.parts[3].axis[2] ) +
				   angleBetween( pub.parts[0].axis[2], pub.parts[6].axis[2] );
		};

		float foldBlast = 0.0f, foldGentle = 0.0f;
		for ( unsigned i = 0; i < ragFrame.numRagdolls; ++i )
		{
			const auto& pub = ragFrame.ragdolls[i];
			for ( unsigned p = 0; p < pub.numParts; ++p )
			{
				REQUIRE( IsValidPose( pub.parts[p] ) );
			}
			REQUIRE( MaxJointSeparation( def, pub.parts ) <= 2.0f );
			if ( pub.handle == hBlast ) foldBlast = measureFold( pub );
			if ( pub.handle == hGentle ) foldGentle = measureFold( pub );
		}
		REQUIRE( foldBlast > foldGentle + 0.25f );

		SJ_DestroyRagdoll( map, hBlast );
		SJ_DestroyRagdoll( map, hGentle );
	}

	// 3. FS3-14 + NM-19 Ragdoll buoyancy & river current drift.
	{
		struct riverFluid_t
		{
			float surfaceZ = 96.0f;
			float vx = 80.0f;
		} river{};
		auto riverQuery = []( const float*, const float*, sjFluidProbe_t& outProbe, void* user ) -> bool
		{
			const auto* r = static_cast<const riverFluid_t*>( user );
			outProbe.hasFluid = true;
			outProbe.surfaceZ = r->surfaceZ;
			outProbe.floorZ = 0.0f;
			outProbe.relDensity = 1.0f;
			outProbe.linearDrag = 0.8f;
			outProbe.angularDrag = 0.5f;
			outProbe.velocity[0] = r->vx;
			outProbe.velocity[1] = 0.0f;
			outProbe.velocity[2] = 0.0f;
			return true;
		};
		SJ_SetFluidQueryCallback( map, riverQuery, &river );

		sjRagdollPartPose_t poses[SJ_RAGDOLL_MAX_PARTS]{};
		const float zero[3] = { 0.0f, 0.0f, 0.0f };
		BuildInitialPoses( def, 0.0f, 0.0f, 48.0f, 0.0f, zero, zero, poses );

		sjRagdollCreate_t create{};
		create.defIndex = defIdx;
		create.entityTag = 9504ULL;
		create.clipMask = 1u;
		create.contents = 1u;
		create.toneDurationSec = 0.15f;
		create.numParts = def.numParts;
		create.initialPoses = poses;

		unsigned hRiver = 0;
		REQUIRE( SJ_CreateRagdoll( map, create, hRiver, error ) && hRiver != 0 );
		// Lighten torso slightly via SJ_SetRagdollPartMass so corpse is positively buoyant.
		REQUIRE( SJ_SetRagdollPartMass( map, hRiver, 0, 14.0f ) );
		REQUIRE( SJ_SetRagdollPartMass( map, hRiver, 1, 12.0f ) );
		REQUIRE( SJ_SetRagdollPartMass( map, hRiver, 2, 18.0f ) );

		for ( int step = 0; step < 180; ++step )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, rigidFrame, error ) );
		}
		REQUIRE( SJ_QueryRagdollFrame( map, ragFrame ) && ragFrame.numRagdolls == 1 );
		const auto& pub = ragFrame.ragdolls[0];
		for ( unsigned p = 0; p < pub.numParts; ++p )
		{
			REQUIRE( IsValidPose( pub.parts[p] ) );
		}
		REQUIRE( MaxJointSeparation( def, pub.parts ) <= 1.5f );
		const float avgTorsoZ = 0.5f * ( pub.parts[0].origin[2] + pub.parts[2].origin[2] );
		REQUIRE( avgTorsoZ > 60.0f && avgTorsoZ < 115.0f );
		REQUIRE( pub.parts[0].origin[0] > 40.0f );

		SJ_DestroyRagdoll( map, hRiver );
		SJ_SetFluidQueryCallback( map, nullptr, nullptr );
	}

	REQUIRE( SJ_FreeMap() );
	return true;
}
} // anonymous namespace

int main( int argc, char** argv )
{
	bool performance = false;
	for ( int i = 1; i < argc; ++i )
	{
		if ( std::strcmp( argv[i], "--performance" ) == 0 )
		{
			performance = true;
		}
	}
	if ( const char* env = std::getenv( "SJ_PERFORMANCE_GATES" ) )
	{
		if ( std::strcmp( env, "1" ) == 0 )
		{
			performance = true;
		}
	}
	if ( !TestHumanoidSettleAndImpulse() ) return 1;
	if ( !TestMixedRigidAndHaloNonRegression() ) return 2;
	if ( !Test25RagdollPileStress() ) return 3;
	if ( !TestCapsuleLocalZAxis() ) return 4;
	if ( !TestDualJointAxesAndAsymmetricPyramid() ) return 5;
	if ( !TestGravityAfterSoleRigidRemoval() ) return 6;
	if ( !TestMasksWakeNeighborsAndLifecycle() ) return 7;
	if ( !TestCarbonRemediationRegressions() ) return 8;
	if ( !Test50RagdollsOn500BoxPileStress( performance ) ) return 9;
	if ( !TestNeonBiomechanicsContinuityAndBuoyancy() ) return 10;
	return 0;
}
