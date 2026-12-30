#include "../SJ_Collider.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace
{
#define REQUIRE( x ) do { if ( !( x ) ) { std::fprintf( stderr, "%s:%d failed %s\n", __FILE__, __LINE__, #x ); return false; } } while ( false )

sjTraceInput_t MakeBoxTrace( float hx, float hy, float hz )
{
	return { 1, 8, 12, 6, true,
		{ { -hx, -hy, -hz }, { hx, -hy, -hz }, { hx, hy, -hz }, { -hx, hy, -hz },
		  { -hx, -hy,  hz }, { hx, -hy,  hz }, { hx, hy,  hz }, { -hx, hy,  hz } },
		{ {}, { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 }, { 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 },
		  { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } },
		{ { { 0, 0, -1 }, 4, { -4, -3, -2, -1 } }, { { 0, 0, 1 }, 4, { 5, 6, 7, 8 } },
		  { { 0, -1, 0 }, 4, { 1, 10, -5, -9 } }, { { 1, 0, 0 }, 4, { 2, 11, -6, -10 } },
		  { { 0, 1, 0 }, 4, { 3, 12, -7, -11 } }, { { -1, 0, 0 }, 4, { 4, 9, -8, -12 } } } };
}

sjTraceInput_t MakeFlatQuadTrace()
{
	return { 7, 4, 4, 2, false,
		{ { -8, -8, 0 }, { 8, -8, 0 }, { 8, 8, 0 }, { -8, 8, 0 } },
		{ {}, { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 } },
		{ { { 0, 0, 1 }, 4, { 1, 2, 3, 4 } }, { { 0, 0, -1 }, 4, { -4, -3, -2, -1 } } } };
}

void IdentityAxis( float axis[3][3] )
{
	std::memset( axis, 0, 9 * sizeof( float ) );
	axis[0][0] = axis[1][1] = axis[2][2] = 1.0f;
}

sjCompoundPart_t MakePart( sjShapeRef_t shape, unsigned partId, float ox, float oy, float oz, unsigned contents = 0, int material = -1 )
{
	sjCompoundPart_t p{};
	p.shape = shape;
	p.origin[0] = ox;
	p.origin[1] = oy;
	p.origin[2] = oz;
	IdentityAxis( p.axis );
	p.partId = partId;
	p.contents = contents;
	p.material = material;
	return p;
}

sjColliderEdit_t MakeEdit( sjShapeRef_t shape, unsigned slot, unsigned spawn, int clipId, sjMotion_t motion,
	const sjRigidInput_t* rigid, float ox, float oy, float oz, unsigned contents = 1u, int material = 19 )
{
	sjColliderEdit_t e{};
	e.serial = 3ULL * SJ_CLIP_SLOTS + slot;
	e.slot = slot;
	e.spawn = spawn;
	e.contents = contents;
	e.material = unsigned( material );
	e.clipId = clipId;
	e.motion = motion;
	e.shape = shape;
	e.origin[0] = ox;
	e.origin[1] = oy;
	e.origin[2] = oz;
	IdentityAxis( e.axis );
	e.rigid = rigid;
	return e;
}

sjRigidInput_t MakeRigid( float mass, float hx, float hy, float hz )
{
	sjRigidInput_t r{};
	r.mass = mass;
	r.inertia[0][0] = mass * ( hy * hy + hz * hz ) / 3.0f;
	r.inertia[1][1] = mass * ( hx * hx + hz * hz ) / 3.0f;
	r.inertia[2][2] = mass * ( hx * hx + hy * hy ) / 3.0f;
	r.gravity[2] = -1066.0f;
	r.mask = 0xFFFFFFFFu;
	return r;
}

bool LoadFloorMap( int threads, unsigned& map )
{
	const sjMapVertex_t v[] = { { -512, -512, 0 }, { 512, -512, 0 }, { 512, 512, 0 }, { -512, 512, 0 } };
	const unsigned indices[] = { 0, 1, 2, 3 };
	const sjMapPolygon_t floor{ 0, 4, 1, 1, 10, { 0, 0, 1 } };
	const char* error = nullptr;
	unsigned failed = ~0u;
	REQUIRE( SJ_LoadMap( { v, indices, &floor, 4, 4, 1 }, threads, error, failed ) && !error );
	sjMapStats_t stats{};
	REQUIRE( SJ_MapStats( stats ) && stats.generation != 0 );
	map = stats.generation;
	return true;
}

// 1. Validation & multi-part static wall raycast attribution.
bool TestValidationAndRaycast( int threads )
{
	unsigned map = 0;
	REQUIRE( LoadFloorMap( threads, map ) );
	const char* error = nullptr;

	sjShapeRef_t paneShape{}, flatShape{}, meshShape{};
	REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 16.0f, 4.0f, 16.0f ), paneShape, error ) );
	REQUIRE( SJ_TraceCollider( map, MakeFlatQuadTrace(), flatShape, error ) );
	const sjMapVertex_t mv[] = { { -8, -8, 0 }, { 8, -8, 0 }, { 8, 8, 0 }, { -8, 8, 0 } };
	const unsigned mi[] = { 0, 1, 2, 3 };
	const sjMapPolygon_t mp{ 0, 4, 1, 1, 10, { 0, 0, 1 } };
	REQUIRE( SJ_ModelCollider( map, { mv, mi, &mp, 4, 4, 1 }, meshShape, error ) );

	// Validation rejections.
	sjShapeRef_t badOut{};
	sjCompoundPart_t validPart = MakePart( paneShape, 0, 0.0f, 0.0f, 0.0f );
	REQUIRE( !SJ_CompoundCollider( map, nullptr, 1, badOut, error ) && error );
	REQUIRE( !SJ_CompoundCollider( map, &validPart, 0, badOut, error ) && error );
	REQUIRE( !SJ_CompoundCollider( 0, &validPart, 1, badOut, error ) && error );
	REQUIRE( !SJ_CompoundCollider( map + 1, &validPart, 1, badOut, error ) && error );

	std::vector<sjCompoundPart_t> tooMany( 129, validPart );
	for ( unsigned i = 0; i < 128; ++i ) tooMany[i].partId = i;
	tooMany[128].partId = 0;
	REQUIRE( !SJ_CompoundCollider( map, tooMany.data(), 129, badOut, error ) && error );

	sjCompoundPart_t nonSolid = MakePart( flatShape, 0, 0, 0, 0 );
	REQUIRE( !SJ_CompoundCollider( map, &nonSolid, 1, badOut, error ) && error );
	sjCompoundPart_t meshPart = MakePart( meshShape, 0, 0, 0, 0 );
	REQUIRE( !SJ_CompoundCollider( map, &meshPart, 1, badOut, error ) && error );
	sjCompoundPart_t zeroIdx = MakePart( { map, 0 }, 0, 0, 0, 0 );
	REQUIRE( !SJ_CompoundCollider( map, &zeroIdx, 1, badOut, error ) && error );
	sjCompoundPart_t staleMap = MakePart( { map + 1, paneShape.index }, 0, 0, 0, 0 );
	REQUIRE( !SJ_CompoundCollider( map, &staleMap, 1, badOut, error ) && error );
	sjCompoundPart_t badId = MakePart( paneShape, 128, 0, 0, 0 );
	REQUIRE( !SJ_CompoundCollider( map, &badId, 1, badOut, error ) && error );

	sjCompoundPart_t dupIds[2] = { MakePart( paneShape, 5, 0, 0, 0 ), MakePart( paneShape, 5, 40, 0, 0 ) };
	REQUIRE( !SJ_CompoundCollider( map, dupIds, 2, badOut, error ) && error );

	sjCompoundPart_t nanOrig = validPart;
	nanOrig.origin[0] = std::numeric_limits<float>::quiet_NaN();
	REQUIRE( !SJ_CompoundCollider( map, &nanOrig, 1, badOut, error ) && error );

	sjCompoundPart_t leftHanded = validPart;
	leftHanded.axis[2][2] = -1.0f;
	REQUIRE( !SJ_CompoundCollider( map, &leftHanded, 1, badOut, error ) && error );

	sjCompoundPart_t scaledAxis = validPart;
	scaledAxis.axis[0][0] = 2.0f;
	REQUIRE( !SJ_CompoundCollider( map, &scaledAxis, 1, badOut, error ) && error );

	// Valid 3-pane vertical wall + 1 high-ID pane (>= 64) for maskHi coverage.
	sjCompoundPart_t wallParts[4] = {
		MakePart( paneShape, 0, 0.0f, 0.0f, 16.0f, 0x01u, 101 ),
		MakePart( paneShape, 1, 0.0f, 0.0f, 48.0f, 0x02u, 102 ),
		MakePart( paneShape, 2, 0.0f, 0.0f, 80.0f, 0u, -1 ), // inherits edit.contents & edit.material
		MakePart( paneShape, 70, 64.0f, 0.0f, 16.0f, 0x04u, 104 )
	};
	sjShapeRef_t wallShape{};
	REQUIRE( SJ_CompoundCollider( map, wallParts, 4, wallShape, error ) && !error && wallShape.index != 0 );
	REQUIRE( SJ_CanSimulate( wallShape ) );

	// Compound asset deduplication check (including -0.0f normalization and field sensitivity).
	{
		sjColliderStats_t preStats{};
		REQUIRE( SJ_ColliderStats( preStats ) );

		sjShapeRef_t wallDup{};
		REQUIRE( SJ_CompoundCollider( map, wallParts, 4, wallDup, error ) && !error );
		REQUIRE( wallDup.map == wallShape.map && wallDup.index == wallShape.index );

		sjCompoundPart_t negZeroParts[4] = { wallParts[0], wallParts[1], wallParts[2], wallParts[3] };
		negZeroParts[0].origin[0] = -0.0f;
		negZeroParts[0].axis[0][1] = -0.0f;
		sjShapeRef_t wallNegZero{};
		REQUIRE( SJ_CompoundCollider( map, negZeroParts, 4, wallNegZero, error ) && !error );
		REQUIRE( wallNegZero.map == wallShape.map && wallNegZero.index == wallShape.index );

		sjColliderStats_t postStats{};
		REQUIRE( SJ_ColliderStats( postStats ) );
		REQUIRE( postStats.shapes == preStats.shapes && postStats.reused == preStats.reused + 2u );

		sjCompoundPart_t diffMatParts[4] = { wallParts[0], wallParts[1], wallParts[2], wallParts[3] };
		diffMatParts[0].material = 109;
		sjShapeRef_t wallDiff{};
		REQUIRE( SJ_CompoundCollider( map, diffMatParts, 4, wallDiff, error ) && !error );
		REQUIRE( wallDiff.index != wallShape.index );
	}

	auto wallEdit = MakeEdit( wallShape, 0, 500, -11, SJ_FIXED, nullptr, 100.0f, 0.0f, 0.0f, 0x08u, 77 );
	REQUIRE( SJ_UpdateColliders( map, &wallEdit, 1, 60.0f, error ) && !error );

	auto shoot = []( const float s[3], const float e[3], unsigned mask, sjColliderHit_t& hit ) -> bool
	{
		sjColliderQuery_t q{ mask, 0, 0, 0, 0 };
		return SJ_ColliderRay( s, e, q, hit );
	};

	sjColliderHit_t hit{};
	// Pane 0: z = 16, contents = 0x01, material = 101
	{
		const float s[3] = { 100.0f, -40.0f, 16.0f }, e[3] = { 100.0f, 40.0f, 16.0f };
		REQUIRE( shoot( s, e, 0x01u, hit ) );
		REQUIRE( hit.partId == 0 && hit.hit.contents == 0x01u && hit.hit.materialID == 101u );
		REQUIRE( hit.hit.normal[1] < -0.99f && std::abs( hit.hit.point[1] + 4.0f ) < 0.05f );
		REQUIRE( !shoot( s, e, 0x02u, hit ) );
	}
	// Pane 1: z = 48, contents = 0x02, material = 102
	{
		const float s[3] = { 100.0f, -40.0f, 48.0f }, e[3] = { 100.0f, 40.0f, 48.0f };
		REQUIRE( shoot( s, e, 0x02u, hit ) );
		REQUIRE( hit.partId == 1 && hit.hit.contents == 0x02u && hit.hit.materialID == 102u );
	}
	// Pane 2: z = 80, inherits edit.contents (0x08) & edit.material (77)
	{
		const float s[3] = { 100.0f, -40.0f, 80.0f }, e[3] = { 100.0f, 40.0f, 80.0f };
		REQUIRE( shoot( s, e, 0x08u, hit ) );
		REQUIRE( hit.partId == 2 && hit.hit.contents == 0x08u && hit.hit.materialID == 77u );
		REQUIRE( hit.clipId == -11 && hit.spawn == 500 );
	}
	// Pane 70 (maskHi): x = 164, z = 16
	{
		const float s[3] = { 164.0f, -40.0f, 16.0f }, e[3] = { 164.0f, 40.0f, 16.0f };
		REQUIRE( shoot( s, e, 0x04u, hit ) );
		REQUIRE( hit.partId == 70 && hit.hit.contents == 0x04u && hit.hit.materialID == 104u );
	}
	// Vertical ray through all 3 stacked panes filtered to mask = 0x01 passes through pane 2 & 1 to hit pane 0!
	{
		const float s[3] = { 100.0f, 0.0f, 120.0f }, e[3] = { 100.0f, 0.0f, -10.0f };
		REQUIRE( shoot( s, e, 0x01u, hit ) );
		REQUIRE( hit.partId == 0 && std::abs( hit.hit.point[2] - 32.0f ) < 0.1f && hit.hit.normal[2] > 0.99f );
		REQUIRE( shoot( s, e, 0x02u, hit ) );
		REQUIRE( hit.partId == 1 && std::abs( hit.hit.point[2] - 64.0f ) < 0.1f );
		REQUIRE( shoot( s, e, 0x08u, hit ) );
		REQUIRE( hit.partId == 2 && std::abs( hit.hit.point[2] - 96.0f ) < 0.1f );
	}

	REQUIRE( SJ_FreeMap() );
	return true;
}

// 2 & 3. Removing panes via maskLo/maskHi wakes sleeping crate; removing all panes withdraws body & re-enables cleanly.
bool TestMaskMutationWakeAndZeroPartWithdraw( int threads )
{
	unsigned map = 0;
	REQUIRE( LoadFloorMap( threads, map ) );
	const char* error = nullptr;

	sjShapeRef_t plankTrace{}, crateTrace{};
	REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 16.0f, 16.0f, 4.0f ), plankTrace, error ) );
	REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 6.0f, 6.0f, 6.0f ), crateTrace, error ) );

	sjCompoundPart_t bridgeParts[3] = {
		MakePart( plankTrace, 0, -32.0f, 0.0f, 0.0f, 1u, 11 ),
		MakePart( plankTrace, 1,   0.0f, 0.0f, 0.0f, 1u, 12 ),
		MakePart( plankTrace, 75, 32.0f, 0.0f, 0.0f, 1u, 13 )
	};
	sjShapeRef_t bridgeShape{};
	REQUIRE( SJ_CompoundCollider( map, bridgeParts, 3, bridgeShape, error ) );

	auto bridgeEdit = MakeEdit( bridgeShape, 1, 601, -1, SJ_FIXED, nullptr, 0.0f, 0.0f, 40.0f, 1u, 10 );
	auto crateInput = MakeRigid( 40.0f, 6.0f, 6.0f, 6.0f );
	auto crateEdit = MakeEdit( crateTrace, 2, 602, -2, SJ_RIGID, &crateInput, 0.0f, 0.0f, 50.05f, 1u, 20 );
	sjColliderEdit_t initEdits[2] = { bridgeEdit, crateEdit };
	REQUIRE( SJ_UpdateColliders( map, initEdits, 2, 60.0f, error ) && !error );

	// Step until crate settles to sleep on center pane (partId = 1).
	sjRigidFrame_t frame{};
	bool slept = false;
	for ( int i = 0; i < 240; ++i )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		if ( frame.numPoses == 1 && frame.poses[0].sleeping )
		{
			slept = true;
			break;
		}
	}
	REQUIRE( slept );
	const float restZ = frame.poses[0].origin[2];
	REQUIRE( restZ > 49.0f && restZ < 51.0f );

	// Remove middle pane (partId = 1) ONLY. Crate must NOT be edited; neighbor wake must wake it immediately!
	bridgeEdit.compoundMaskLo &= ~( std::uint64_t( 1 ) << 1 );
	REQUIRE( SJ_StepColliders( map, &bridgeEdit, 1, 60.0f, frame, error ) );
	REQUIRE( frame.numPoses == 1 && !frame.poses[0].sleeping );
	REQUIRE( frame.poses[0].linear[2] < -1.0f );

	// Ray through middle pane passes straight through; neighbor panes 0 and 75 still hit with exact partId.
	sjColliderHit_t hit{};
	sjColliderQuery_t q{ 1u, 0, 0, 0, bridgeEdit.serial };
	{
		const float s[3] = { 0.0f, 0.0f, 80.0f }, e[3] = { 0.0f, 0.0f, 0.0f };
		REQUIRE( !SJ_ColliderRay( s, e, q, hit ) );
	}
	{
		const float s[3] = { -32.0f, 0.0f, 80.0f }, e[3] = { -32.0f, 0.0f, 0.0f };
		REQUIRE( SJ_ColliderRay( s, e, q, hit ) && hit.partId == 0 && hit.hit.materialID == 11u );
	}
	{
		const float s[3] = { 32.0f, 0.0f, 80.0f }, e[3] = { 32.0f, 0.0f, 0.0f };
		REQUIRE( SJ_ColliderRay( s, e, q, hit ) && hit.partId == 75 && hit.hit.materialID == 13u );
	}

	// Step a few ticks to confirm crate falls below the bridge.
	for ( int i = 0; i < 15; ++i ) REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
	REQUIRE( frame.numPoses == 1 && frame.poses[0].origin[2] < 40.0f );

	// Remove ALL remaining panes (0 and 75): no underflow/crash, body withdrawn cleanly!
	bridgeEdit.compoundMaskLo = 0;
	bridgeEdit.compoundMaskHi = 0;
	REQUIRE( SJ_StepColliders( map, &bridgeEdit, 1, 60.0f, frame, error ) );
	sjColliderStats_t stats{};
	REQUIRE( SJ_ColliderStats( stats ) && stats.fixed == 0 && stats.rigids == 1 );
	{
		const float s[3] = { -32.0f, 0.0f, 80.0f }, e[3] = { -32.0f, 0.0f, 0.0f };
		REQUIRE( !SJ_ColliderRay( s, e, q, hit ) );
	}
	{
		const float s[3] = { 32.0f, 0.0f, 80.0f }, e[3] = { 32.0f, 0.0f, 0.0f };
		REQUIRE( !SJ_ColliderRay( s, e, q, hit ) );
	}

	// Re-enable pane 75 via compoundMaskHi: body cleanly recreated!
	bridgeEdit.compoundMaskHi = std::uint64_t( 1 ) << ( 75u - 64u );
	REQUIRE( SJ_StepColliders( map, &bridgeEdit, 1, 60.0f, frame, error ) );
	REQUIRE( SJ_ColliderStats( stats ) && stats.fixed == 1 );
	{
		const float s[3] = { 32.0f, 0.0f, 80.0f }, e[3] = { 32.0f, 0.0f, 0.0f };
		REQUIRE( SJ_ColliderRay( s, e, q, hit ) && hit.partId == 75 );
	}
	{
		const float s[3] = { -32.0f, 0.0f, 80.0f }, e[3] = { -32.0f, 0.0f, 0.0f };
		REQUIRE( !SJ_ColliderRay( s, e, q, hit ) );
	}

	REQUIRE( SJ_FreeMap() );
	return true;
}

// 4. Dynamic SJ_RIGID compound detaching a part mid-flight + contact selfPartId/otherPartId attribution.
bool TestDynamicCompoundRigid( int threads )
{
	unsigned map = 0;
	REQUIRE( LoadFloorMap( threads, map ) );
	const char* error = nullptr;

	sjShapeRef_t armTrace{};
	REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 6.0f, 6.0f, 6.0f ), armTrace, error ) );

	// 3-part L-shaped / U-shaped compound: bottom (0), right wing (1), upper arm (2).
	sjCompoundPart_t parts[3] = {
		MakePart( armTrace, 0,  0.0f, 0.0f,  0.0f, 1u, 201 ),
		MakePart( armTrace, 1, 20.0f, 0.0f,  0.0f, 1u, 202 ),
		MakePart( armTrace, 2,  0.0f, 0.0f, 20.0f, 1u, 203 )
	};
	sjShapeRef_t compShape{};
	REQUIRE( SJ_CompoundCollider( map, parts, 3, compShape, error ) );

	// Static compound pad on the floor to test selfPartId AND otherPartId simultaneously.
	sjCompoundPart_t padParts[2] = {
		MakePart( armTrace, 10, -20.0f, 0.0f, 0.0f, 1u, 301 ),
		MakePart( armTrace, 11,  20.0f, 0.0f, 0.0f, 1u, 302 )
	};
	sjShapeRef_t padShape{};
	REQUIRE( SJ_CompoundCollider( map, padParts, 2, padShape, error ) );
	auto padEdit = MakeEdit( padShape, 0, 700, -42, SJ_FIXED, nullptr, 0.0f, 0.0f, 6.0f, 1u, 300 );

	auto r = MakeRigid( 90.0f, 12.0f, 6.0f, 12.0f );
	r.center[0] = 20.0f / 3.0f;
	r.center[2] = 20.0f / 3.0f;
	REQUIRE( SJ_CanSimulate( compShape, &r ) );

	auto dynEdit = MakeEdit( compShape, 1, 701, -9, SJ_RIGID, &r, 0.0f, 0.0f, 32.0f, 1u, 200 );
	sjColliderEdit_t init[2] = { padEdit, dynEdit };
	REQUIRE( SJ_UpdateColliders( map, init, 2, 60.0f, error ) );

	sjRigidFrame_t frame{};
	bool sawContact = false;
	for ( int i = 0; i < 60 && !sawContact; ++i )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		for ( unsigned j = 0; j < frame.numContacts; ++j )
		{
			const auto& c = frame.contacts[j];
			if ( c.serial == dynEdit.serial && c.otherSerial == padEdit.serial )
			{
				REQUIRE( c.otherClipId == -42 );
				REQUIRE( c.selfPartId == 1 );
				REQUIRE( c.otherPartId == 11 );
				REQUIRE( c.hit.materialID == 302u );
				sawContact = true;
				break;
			}
		}
	}
	REQUIRE( sawContact );

	// Lift up and detach partId 2 in-place (unchanged mass/center/inertia -> SetShape path), then with updated mass/center.
	r.resetPose = true;
	r.resetVelocity = true;
	r.linear[2] = 0.0f;
	dynEdit.origin[2] = 80.0f;
	dynEdit.compoundMaskLo &= ~( std::uint64_t( 1 ) << 2 );
	REQUIRE( SJ_StepColliders( map, &dynEdit, 1, 60.0f, frame, error ) );
	r.resetPose = false;
	r.resetVelocity = false;
	REQUIRE( frame.numPoses == 1 );

	// Ray at z = 80 + 20 (where part 2 used to be) must miss; ray at z = 80 (part 0) must hit partId 0!
	sjColliderHit_t hit{};
	sjColliderQuery_t q{ 1u, 0, 0, 0, dynEdit.serial };
	{
		const float s[3] = { 0.0f, -30.0f, 100.0f }, e[3] = { 0.0f, 30.0f, 100.0f };
		REQUIRE( !SJ_ColliderRay( s, e, q, hit ) );
	}
	{
		const float s[3] = { 0.0f, -30.0f, frame.poses[0].origin[2] }, e[3] = { 0.0f, 30.0f, frame.poses[0].origin[2] };
		REQUIRE( SJ_ColliderRay( s, e, q, hit ) && hit.partId == 0 && hit.hit.materialID == 201u );
	}

	// Now also test updated mass/center/inertia when detaching part 1 (leaving only part 0).
	r.mass = 30.0f;
	r.center[0] = 0.0f;
	r.center[2] = 0.0f;
	r.inertia[0][0] = 30.0f * 72.0f / 3.0f;
	r.inertia[1][1] = r.inertia[0][0];
	r.inertia[2][2] = r.inertia[0][0];
	dynEdit.compoundMaskLo &= ~( std::uint64_t( 1 ) << 1 );
	REQUIRE( SJ_StepColliders( map, &dynEdit, 1, 60.0f, frame, error ) );
	REQUIRE( frame.numPoses == 1 );
	{
		const float s[3] = { 20.0f, -30.0f, frame.poses[0].origin[2] }, e[3] = { 20.0f, 30.0f, frame.poses[0].origin[2] };
		REQUIRE( !SJ_ColliderRay( s, e, q, hit ) );
	}

	// Detach final part 0 (compoundMaskLo = 0) on dynamic rigid -> withdraws cleanly without crashing!
	dynEdit.compoundMaskLo = 0;
	REQUIRE( SJ_StepColliders( map, &dynEdit, 1, 60.0f, frame, error ) );
	sjColliderStats_t stats{};
	REQUIRE( SJ_ColliderStats( stats ) && stats.rigids == 0 && stats.fixed == 1 );
	REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );

	// Re-enable part 0 -> recreates rigid cleanly.
	dynEdit.compoundMaskLo = 1u;
	REQUIRE( SJ_StepColliders( map, &dynEdit, 1, 60.0f, frame, error ) );
	REQUIRE( SJ_ColliderStats( stats ) && stats.rigids == 1 && frame.numPoses == 1 );

	REQUIRE( SJ_FreeMap() );
	return true;
}

// 5. Save/Restore state blob mid-collapse parity & 1-vs-4 thread determinism.
bool TestSaveRestoreMidCollapse()
{
	const char* error = nullptr;
	auto samePose = []( const sjRigidPose_t& a, const sjRigidPose_t& b ) -> bool
	{
		return std::memcmp( a.origin, b.origin, sizeof( a.origin ) ) == 0 &&
			   std::memcmp( a.axis, b.axis, sizeof( a.axis ) ) == 0 &&
			   std::memcmp( a.linear, b.linear, sizeof( a.linear ) ) == 0 &&
			   std::memcmp( a.angular, b.angular, sizeof( a.angular ) ) == 0 &&
			   a.sleeping == b.sleeping;
	};

	auto runBaseline = [&]( int threads, std::vector<std::uint8_t>& outBlob, sjRigidPose_t& outCratePose, sjRigidPose_t& outCompPose ) -> bool
	{
		unsigned map = 0;
		REQUIRE( LoadFloorMap( threads, map ) );
		sjShapeRef_t paneTrace{}, crateTrace{};
		REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 16.0f, 16.0f, 4.0f ), paneTrace, error ) );
		REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 6.0f, 6.0f, 6.0f ), crateTrace, error ) );

		sjCompoundPart_t parts[3] = {
			MakePart( paneTrace, 0, -32.0f, 0.0f, 0.0f, 1u, 11 ),
			MakePart( paneTrace, 1,   0.0f, 0.0f, 0.0f, 1u, 12 ),
			MakePart( paneTrace, 2,  32.0f, 0.0f, 0.0f, 1u, 13 )
		};
		sjShapeRef_t compShape{};
		REQUIRE( SJ_CompoundCollider( map, parts, 3, compShape, error ) );

		auto wallEdit = MakeEdit( compShape, 0, 800, -1, SJ_FIXED, nullptr, 0.0f, 0.0f, 40.0f );
		auto rCrate = MakeRigid( 40.0f, 6.0f, 6.0f, 6.0f );
		auto crateEdit = MakeEdit( crateTrace, 1, 801, -2, SJ_RIGID, &rCrate, 0.0f, 0.0f, 60.0f );
		auto rDynComp = MakeRigid( 60.0f, 24.0f, 16.0f, 4.0f );
		auto dynCompEdit = MakeEdit( compShape, 2, 802, -3, SJ_RIGID, &rDynComp, 120.0f, 0.0f, 60.0f );

		sjColliderEdit_t init[3] = { wallEdit, crateEdit, dynCompEdit };
		REQUIRE( SJ_UpdateColliders( map, init, 3, 60.0f, error ) );

		sjRigidFrame_t frame{};
		for ( int i = 0; i < 10; ++i ) REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );

		// Break part 0 on both static wall and dynamic compound rigid (with updated mass, center, inertia at T1).
		wallEdit.compoundMaskLo = 0b110u;
		dynCompEdit.compoundMaskLo = 0b110u;
		rDynComp = MakeRigid( 40.0f, 20.0f, 16.0f, 4.0f );
		rDynComp.center[0] = 16.0f;
		sjColliderEdit_t brk1[2] = { wallEdit, dynCompEdit };
		REQUIRE( SJ_StepColliders( map, brk1, 2, 60.0f, frame, error ) );
		for ( int i = 0; i < 5; ++i ) REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );

		// Save mid-collapse state blob.
		std::size_t blobSize = 0;
		REQUIRE( SJ_SaveStateBlob( map, nullptr, 0, blobSize ) && blobSize > 24 );
		outBlob.resize( blobSize );
		std::size_t written = 0;
		REQUIRE( SJ_SaveStateBlob( map, outBlob.data(), outBlob.size(), written ) && written == blobSize );

		// Continue stepping to collect ground-truth poses.
		for ( int i = 0; i < 25; ++i ) REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		REQUIRE( frame.numPoses == 2 );
		outCratePose = frame.poses[0];
		outCompPose = frame.poses[1];
		REQUIRE( SJ_FreeMap() );
		return true;
	};

	std::vector<std::uint8_t> blob1T, blob4T;
	sjRigidPose_t refCrate1T{}, refComp1T{}, refCrate4T{}, refComp4T{};
	REQUIRE( runBaseline( 1, blob1T, refCrate1T, refComp1T ) );
	REQUIRE( runBaseline( 4, blob4T, refCrate4T, refComp4T ) );
	REQUIRE( samePose( refCrate1T, refCrate4T ) );
	REQUIRE( samePose( refComp1T, refComp4T ) );

	// Now test restoring blob1T onto a world where parts and (mass, center, inertia) were mutated:
	// first to a partially broken live rigid (M2 = 0b100, m2, c2, I2), then to a 0-part withdrawn compound.
	for ( int threads : { 1, 4 } )
	{
		for ( int mode = 0; mode < 2; ++mode )
		{
			unsigned map = 0;
			REQUIRE( LoadFloorMap( threads, map ) );
			sjShapeRef_t paneTrace{}, crateTrace{};
			REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 16.0f, 16.0f, 4.0f ), paneTrace, error ) );
			REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 6.0f, 6.0f, 6.0f ), crateTrace, error ) );

			sjCompoundPart_t parts[3] = {
				MakePart( paneTrace, 0, -32.0f, 0.0f, 0.0f, 1u, 11 ),
				MakePart( paneTrace, 1,   0.0f, 0.0f, 0.0f, 1u, 12 ),
				MakePart( paneTrace, 2,  32.0f, 0.0f, 0.0f, 1u, 13 )
			};
			sjShapeRef_t compShape{};
			REQUIRE( SJ_CompoundCollider( map, parts, 3, compShape, error ) );

			auto wallEdit = MakeEdit( compShape, 0, 800, -1, SJ_FIXED, nullptr, 0.0f, 0.0f, 40.0f );
			auto rCrate = MakeRigid( 40.0f, 6.0f, 6.0f, 6.0f );
			auto crateEdit = MakeEdit( crateTrace, 1, 801, -2, SJ_RIGID, &rCrate, 0.0f, 0.0f, 60.0f );
			auto rDynComp = MakeRigid( 60.0f, 24.0f, 16.0f, 4.0f );
			auto dynCompEdit = MakeEdit( compShape, 2, 802, -3, SJ_RIGID, &rDynComp, 120.0f, 0.0f, 60.0f );

			sjColliderEdit_t init[3] = { wallEdit, crateEdit, dynCompEdit };
			REQUIRE( SJ_UpdateColliders( map, init, 3, 60.0f, error ) );

			sjRigidFrame_t frame{};
			for ( int i = 0; i < 5; ++i ) REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );

			if ( mode == 0 )
			{
				// Mutate to live M2 = 0b100u with different mass, center, and inertia (m2, c2, I2).
				wallEdit.compoundMaskLo = 0b100u;
				dynCompEdit.compoundMaskLo = 0b100u;
				rDynComp = MakeRigid( 20.0f, 16.0f, 16.0f, 4.0f );
				rDynComp.center[0] = 32.0f;
			}
			else
			{
				// Collapse remaining parts on BOTH static wall (to 0!) and dynamic compound (to 0!) with mutated mass props!
				wallEdit.compoundMaskLo = 0u;
				dynCompEdit.compoundMaskLo = 0u;
				rDynComp = MakeRigid( 15.0f, 10.0f, 10.0f, 4.0f );
				rDynComp.center[0] = -12.0f;
				rDynComp.center[1] = 4.0f;
			}
			sjColliderEdit_t mutateEdits[2] = { wallEdit, dynCompEdit };
			REQUIRE( SJ_StepColliders( map, mutateEdits, 2, 60.0f, frame, error ) );
			for ( int i = 0; i < 5; ++i ) REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );

			// Restore mid-collapse blob (where part 0 was broken and parts 1, 2 were intact with T1's mass/center/inertia).
			REQUIRE( SJ_RestoreStateBlob( map, blob1T.data(), blob1T.size(), error ) && !error );

			// Verify exact 1-part-broken raycasts on static wall.
			sjColliderHit_t hit{};
			sjColliderQuery_t q{ 1u, 0, 0, 0, wallEdit.serial };
			{
				const float s[3] = { -32.0f, 0.0f, 80.0f }, e[3] = { -32.0f, 0.0f, 0.0f };
				REQUIRE( !SJ_ColliderRay( s, e, q, hit ) );
			}
			{
				const float s[3] = { 0.0f, 0.0f, 80.0f }, e[3] = { 0.0f, 0.0f, 0.0f };
				REQUIRE( SJ_ColliderRay( s, e, q, hit ) && hit.partId == 1 );
			}
			{
				const float s[3] = { 32.0f, 0.0f, 80.0f }, e[3] = { 32.0f, 0.0f, 0.0f };
				REQUIRE( SJ_ColliderRay( s, e, q, hit ) && hit.partId == 2 );
			}

			// Step 25 ticks and verify bit-for-bit deterministic parity with T1 baseline (including mass/COM/inertia response)!
			for ( int i = 0; i < 25; ++i ) REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
			REQUIRE( frame.numPoses == 2 );
			REQUIRE( samePose( refCrate1T, frame.poses[0] ) );
			REQUIRE( samePose( refComp1T, frame.poses[1] ) );
			REQUIRE( SJ_FreeMap() );
		}
	}

	// Also test saving a 0-part compound state, re-enabling parts, then restoring back to 0-part state.
	{
		unsigned map = 0;
		REQUIRE( LoadFloorMap( 1, map ) );
		sjShapeRef_t paneTrace{};
		REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 16.0f, 16.0f, 4.0f ), paneTrace, error ) );
		sjCompoundPart_t part = MakePart( paneTrace, 0, 0.0f, 0.0f, 0.0f, 1u, 11 );
		sjShapeRef_t compShape{};
		REQUIRE( SJ_CompoundCollider( map, &part, 1, compShape, error ) );

		auto wallEdit = MakeEdit( compShape, 0, 810, -1, SJ_FIXED, nullptr, 0.0f, 0.0f, 40.0f );
		wallEdit.compoundMaskLo = 0u;
		REQUIRE( SJ_UpdateColliders( map, &wallEdit, 1, 60.0f, error ) );

		std::size_t blobSize = 0;
		REQUIRE( SJ_SaveStateBlob( map, nullptr, 0, blobSize ) && blobSize > 24 );
		std::vector<std::uint8_t> emptyBlob( blobSize );
		std::size_t written = 0;
		REQUIRE( SJ_SaveStateBlob( map, emptyBlob.data(), emptyBlob.size(), written ) && written == blobSize );

		wallEdit.compoundMaskLo = 1u;
		REQUIRE( SJ_UpdateColliders( map, &wallEdit, 1, 60.0f, error ) );
		sjColliderHit_t hit{};
		const float s[3] = { 0.0f, 0.0f, 80.0f }, e[3] = { 0.0f, 0.0f, 0.0f };
		REQUIRE( SJ_ColliderRay( s, e, { 1u, 0, 0, 0, wallEdit.serial }, hit ) && hit.partId == 0 );

		REQUIRE( SJ_RestoreStateBlob( map, emptyBlob.data(), emptyBlob.size(), error ) && !error );
		REQUIRE( !SJ_ColliderRay( s, e, { 1u, 0, 0, 0, wallEdit.serial }, hit ) );
		sjColliderStats_t stats{};
		REQUIRE( SJ_ColliderStats( stats ) && stats.fixed == 0 );
		REQUIRE( SJ_FreeMap() );
	}

	// Reconcile / in-place mass & COM update after restore preserves serial and updates live body cleanly.
	{
		unsigned map = 0;
		REQUIRE( LoadFloorMap( 1, map ) );
		sjShapeRef_t paneTrace{};
		REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 16.0f, 16.0f, 4.0f ), paneTrace, error ) );
		sjCompoundPart_t parts[2] = {
			MakePart( paneTrace, 0, -16.0f, 0.0f, 0.0f, 1u, 11 ),
			MakePart( paneTrace, 1,  16.0f, 0.0f, 0.0f, 1u, 12 )
		};
		sjShapeRef_t compShape{};
		REQUIRE( SJ_CompoundCollider( map, parts, 2, compShape, error ) );

		auto rDyn = MakeRigid( 40.0f, 20.0f, 16.0f, 4.0f );
		rDyn.angular[2] = 2.0f;
		auto dynEdit = MakeEdit( compShape, 1, 820, -2, SJ_RIGID, &rDyn, 0.0f, 0.0f, 60.0f );
		REQUIRE( SJ_UpdateColliders( map, &dynEdit, 1, 60.0f, error ) );

		sjRigidFrame_t frame{};
		for ( int i = 0; i < 4; ++i ) REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		std::size_t blobSize = 0;
		REQUIRE( SJ_SaveStateBlob( map, nullptr, 0, blobSize ) );
		std::vector<std::uint8_t> blob( blobSize );
		std::size_t written = 0;
		REQUIRE( SJ_SaveStateBlob( map, blob.data(), blob.size(), written ) && written == blobSize );

		REQUIRE( SJ_RestoreStateBlob( map, blob.data(), blob.size(), error ) && !error );

		// Reconcile entity-side mask & COM/mass in-place without changing serial or destroying body.
		sjColliderStats_t beforeStats{};
		REQUIRE( SJ_ColliderStats( beforeStats ) );
		dynEdit.compoundMaskLo = 0b01u;
		rDyn = MakeRigid( 20.0f, 16.0f, 16.0f, 4.0f );
		rDyn.center[0] = -16.0f;
		REQUIRE( SJ_UpdateColliders( map, &dynEdit, 1, 60.0f, error ) && !error );
		sjColliderStats_t afterStats{};
		REQUIRE( SJ_ColliderStats( afterStats ) );
		REQUIRE( afterStats.created == beforeStats.created && afterStats.destroyed == beforeStats.destroyed );
		sjColliderHit_t hit{};
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		REQUIRE( frame.numPoses == 1 && frame.poses[0].serial == dynEdit.serial );
		const float sx[3] = { frame.poses[0].origin[0] + 16.0f, frame.poses[0].origin[1], 100.0f };
		const float ex[3] = { frame.poses[0].origin[0] + 16.0f, frame.poses[0].origin[1], 0.0f };
		REQUIRE( !SJ_ColliderRay( sx, ex, { 1u, 0, 0, 0, dynEdit.serial }, hit ) );
		REQUIRE( SJ_FreeMap() );
	}

	return true;
}

// 5. NB-6 Hidden compound zero-contents gate:
//    A hidden SJ_RIGID compound (e.contents == 0) must reject both SJ_ColliderRay and
//    dynamic contacts even when individual parts specify nonzero part.contents.
bool TestHiddenCompoundZeroContentsGate( int threads )
{
	unsigned map = 0;
	REQUIRE( LoadFloorMap( threads, map ) );
	const char* error = nullptr;

	sjShapeRef_t paneTrace{}, crateTrace{};
	REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 16.0f, 16.0f, 4.0f ), paneTrace, error ) );
	REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 8.0f, 8.0f, 8.0f ), crateTrace, error ) );

	sjCompoundPart_t parts[2] = {
		MakePart( paneTrace, 0, -16.0f, 0.0f, 0.0f, 1u, 11 ),
		MakePart( paneTrace, 1,  16.0f, 0.0f, 0.0f, 1u, 12 )
	};
	sjShapeRef_t compShape{};
	REQUIRE( SJ_CompoundCollider( map, parts, 2, compShape, error ) );

	auto rHidden = MakeRigid( 40.0f, 20.0f, 16.0f, 4.0f );
	rHidden.sleeping = true;
	auto hiddenEdit = MakeEdit( compShape, 1, 901, -1, SJ_RIGID, &rHidden, 0.0f, 0.0f, 4.0f, 0u, 19 );

	auto rCrate = MakeRigid( 20.0f, 8.0f, 8.0f, 8.0f );
	rCrate.mask = 1u;
	auto crateEdit = MakeEdit( crateTrace, 2, 902, -2, SJ_RIGID, &rCrate, -16.0f, 0.0f, 32.0f, 1u, 19 );

	sjColliderEdit_t edits[2] = { hiddenEdit, crateEdit };
	REQUIRE( SJ_UpdateColliders( map, edits, 2, 60.0f, error ) && !error );

	// Raycast against hidden compound rigid must miss despite nonzero part.contents.
	sjColliderHit_t hit{};
	const float rayStart[3] = { -16.0f, 0.0f, 80.0f };
	const float rayEnd[3] = { -16.0f, 0.0f, 0.0f };
	REQUIRE( !SJ_ColliderRay( rayStart, rayEnd, { 1u, 0, 0, 0, hiddenEdit.serial }, hit ) );

	// Falling crate must pass straight through the hidden compound rigid and land on the floor (z ~ 8 u, not 16 u).
	sjRigidFrame_t frame{};
	float crateZ = 32.0f;
	for ( int i = 0; i < 60; ++i )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		for ( unsigned p = 0; p < frame.numPoses; ++p )
		{
			if ( frame.poses[p].serial == crateEdit.serial )
			{
				crateZ = frame.poses[p].origin[2];
			}
		}
	}
	REQUIRE( crateZ < 10.0f );

	// Restoring contents = 1u re-enables compound raycast attribution.
	hiddenEdit.contents = 1u;
	REQUIRE( SJ_UpdateColliders( map, &hiddenEdit, 1, 60.0f, error ) && !error );
	REQUIRE( SJ_ColliderRay( rayStart, rayEnd, { 1u, 0, 0, 0, hiddenEdit.serial }, hit ) );
	REQUIRE( hit.partId == 0 && hit.hit.contents == 1u );

	REQUIRE( SJ_FreeMap() );
	return true;
}
}

int main()
{
	for ( int threads : { 1, 4 } )
	{
		if ( !TestValidationAndRaycast( threads ) ) return 1;
		if ( !TestMaskMutationWakeAndZeroPartWithdraw( threads ) ) return 1;
		if ( !TestDynamicCompoundRigid( threads ) ) return 1;
		if ( !TestHiddenCompoundZeroContentsGate( threads ) ) return 1;
	}
	if ( !TestSaveRestoreMidCollapse() ) return 1;
	std::printf( "CompoundTest passed\n" );
	return 0;
}
