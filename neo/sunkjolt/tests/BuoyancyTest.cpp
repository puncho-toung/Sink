#include "../SJ_Collider.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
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

sjTraceInput_t Cube24()
{
	return MakeBoxTrace( 12.0f, 12.0f, 12.0f );
}

sjRigidInput_t MakeCubeRigid( float massLb )
{
	sjRigidInput_t r{};
	r.mass = massLb;
	// I = (1/6) * m * s^2 for 24u cube -> m * 96
	const float inertia = massLb * 96.0f;
	r.inertia[0][0] = inertia;
	r.inertia[1][1] = inertia;
	r.inertia[2][2] = inertia;
	r.gravity[2] = -1066.0f;
	r.mask = 3;
	return r;
}

sjColliderEdit_t PlaceCube( sjShapeRef_t shape, unsigned slot, const sjRigidInput_t* r, float z )
{
	sjColliderEdit_t e{};
	e.shape = shape;
	e.slot = slot;
	e.serial = 3 * SJ_CLIP_SLOTS + slot;
	e.spawn = 100 + slot;
	e.contents = 1;
	e.material = 19;
	e.clipId = -3;
	e.axis[0][0] = e.axis[1][1] = e.axis[2][2] = 1.0f;
	e.origin[2] = z;
	e.motion = SJ_RIGID;
	e.rigid = r;
	return e;
}

struct fluidState_t
{
	float surfaceZ = 64.0f;
	float floorZ = 0.0f;
	float relDensity = 1.0f;
	float velocity[3]{ 0.0f, 0.0f, 0.0f };
	float linearDrag = 0.8f;
	float angularDrag = 0.4f;
	bool hasFluid = true;
};

bool TestFluidQuery( const float*, const float*, sjFluidProbe_t& outProbe, void* user )
{
	const auto* fs = static_cast<const fluidState_t*>( user );
	outProbe.surfaceZ = fs->surfaceZ;
	outProbe.floorZ = fs->floorZ;
	outProbe.relDensity = fs->relDensity;
	outProbe.velocity[0] = fs->velocity[0];
	outProbe.velocity[1] = fs->velocity[1];
	outProbe.velocity[2] = fs->velocity[2];
	outProbe.linearDrag = fs->linearDrag;
	outProbe.angularDrag = fs->angularDrag;
	outProbe.hasFluid = fs->hasFluid;
	return fs->hasFluid;
}

bool LoadFloorMap( sjShapeRef_t& cube )
{
	const sjMapVertex_t v[] = { { -512, -512, 0 }, { 512, -512, 0 }, { 512, 512, 0 }, { -512, 512, 0 } };
	const unsigned indices[] = { 0, 1, 2, 3 };
	const sjMapPolygon_t polygons[] = { { 0, 4, 1, 2, 11, { 0, 0, 1 } } };
	const char* error = nullptr;
	unsigned failed = 0;
	const sjMapInput_t in{ v, indices, polygons, 4, 4, 1 };
	REQUIRE( SJ_LoadMap( in, 2, error, failed ) );
	sjMapStats_t stats{};
	REQUIRE( SJ_MapStats( stats ) );
	REQUIRE( SJ_TraceCollider( stats.generation, Cube24(), cube, error ) && SJ_CanSimulate( cube ) );
	return true;
}

bool TestFloatAndSleepAndWake()
{
	sjShapeRef_t cube{};
	REQUIRE( LoadFloorMap( cube ) );
	const unsigned map = cube.map;

	fluidState_t fluid{};
	fluid.surfaceZ = 64.0f;
	fluid.relDensity = 1.0f;
	SJ_SetFluidQueryCallback( map, TestFluidQuery, &fluid );

	// 1. Wood crate (24x24x24u, ~250 lb, rho ~ 0.5) dropped into still water (surfaceZ = 64u)
	// floats near surfaceZ and sleeps within < 2.0 s.
	auto wood = MakeCubeRigid( 250.0f );
	auto edit = PlaceCube( cube, 1, &wood, 96.0f );
	const char* error = nullptr;
	sjRigidFrame_t frame{};
	REQUIRE( SJ_UpdateColliders( map, &edit, 1, 60.0f, error ) );

	bool slept = false;
	float settledZ = 0.0f;
	const int maxTicks = 120; // 2.0 s @ 60 Hz
	for ( int i = 0; i < maxTicks; ++i )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		if ( frame.numPoses > 0 && frame.poses[0].sleeping )
		{
			slept = true;
			settledZ = frame.poses[0].origin[2];
			break;
		}
	}
	REQUIRE( slept );
	REQUIRE( std::abs( settledZ - 64.0f ) < 4.0f );

	// Stepping 60 more ticks keeps awake == 0 (Trap Fix 1 & 3).
	for ( int i = 0; i < 60; ++i )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		sjColliderStats_t stats{};
		REQUIRE( SJ_ColliderStats( stats ) && stats.awake == 0 );
	}

	// 2. Raising surfaceZ from 64u to 80u wakes the sleeping crate and re-settles it near 80u.
	fluid.surfaceZ = 80.0f;
	REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
	{
		sjColliderStats_t stats{};
		REQUIRE( SJ_ColliderStats( stats ) && stats.awake == 1 );
	}

	bool reslept = false;
	float newSettledZ = 0.0f;
	for ( int i = 0; i < 180; ++i )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		if ( frame.numPoses > 0 && frame.poses[0].sleeping )
		{
			reslept = true;
			newSettledZ = frame.poses[0].origin[2];
			break;
		}
	}
	REQUIRE( reslept );
	REQUIRE( std::abs( newSettledZ - 80.0f ) < 4.0f );

	// Draining water wakes the sleeping floating crate so it falls to the floor.
	fluid.hasFluid = false;
	REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
	{
		sjColliderStats_t stats{};
		REQUIRE( SJ_ColliderStats( stats ) && stats.awake == 1 );
	}
	for ( int i = 0; i < 180; ++i )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		if ( frame.numPoses > 0 && frame.poses[0].sleeping )
		{
			break;
		}
	}
	REQUIRE( frame.numPoses == 0 || std::abs( frame.poses[0].origin[2] - 12.0f ) < 1.0f );
	SJ_SetFluidQueryCallback( map, nullptr, nullptr );

	REQUIRE( SJ_FreeMap() );
	return true;
}

bool TestSinkAndDenseLava()
{
	sjShapeRef_t cube{};
	REQUIRE( LoadFloorMap( cube ) );
	const unsigned map = cube.map;

	fluidState_t fluid{};
	fluid.surfaceZ = 64.0f;
	fluid.relDensity = 1.0f;
	SJ_SetFluidQueryCallback( map, TestFluidQuery, &fluid );

	// 3a. Heavy steel block (24x24x24u, 3500 lb, rho > 7) sinks to floor (z ~ 12u).
	auto steel = MakeCubeRigid( 3500.0f );
	auto steelEdit = PlaceCube( cube, 2, &steel, 52.0f );
	const char* error = nullptr;
	sjRigidFrame_t frame{};
	REQUIRE( SJ_UpdateColliders( map, &steelEdit, 1, 60.0f, error ) );

	for ( int i = 0; i < 180; ++i )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		if ( frame.numPoses > 0 && frame.poses[0].sleeping )
		{
			break;
		}
	}
	bool asleep = false;
	REQUIRE( SJ_QueryRigidAsleep( steelEdit.serial, asleep ) );
	REQUIRE( frame.numPoses == 0 || std::abs( frame.poses[0].origin[2] - 12.0f ) < 1.0f );
	if ( frame.numPoses > 0 )
	{
		REQUIRE( std::abs( frame.poses[0].origin[2] - 12.0f ) < 1.0f );
	}
	REQUIRE( SJ_FreeMap() );

	// 3b. In dense lava (relDensity = 2.6), a stone block (rho ~ 1.8 -> 900 lb) floats!
	REQUIRE( LoadFloorMap( cube ) );
	const unsigned map2 = cube.map;
	fluid.surfaceZ = 64.0f;
	fluid.relDensity = 2.6f;
	SJ_SetFluidQueryCallback( map2, TestFluidQuery, &fluid );

	auto stone = MakeCubeRigid( 900.0f ); // 900 / 499.42 = 1.80 relDensity < 2.6
	auto stoneEdit = PlaceCube( cube, 3, &stone, 52.0f );
	REQUIRE( SJ_UpdateColliders( map2, &stoneEdit, 1, 60.0f, error ) );

	float stoneZ = 0.0f;
	for ( int i = 0; i < 180; ++i )
	{
		REQUIRE( SJ_StepColliders( map2, nullptr, 0, 60.0f, frame, error ) );
		if ( frame.numPoses > 0 )
		{
			stoneZ = frame.poses[0].origin[2];
			if ( frame.poses[0].sleeping )
			{
				break;
			}
		}
	}
	REQUIRE( stoneZ > 56.0f ); // Floating near 64u, definitely not sunk to z = 12u!
	REQUIRE( SJ_FreeMap() );
	return true;
}

bool TestCurrentPushFromRest()
{
	sjShapeRef_t cube{};
	REQUIRE( LoadFloorMap( cube ) );
	const unsigned map = cube.map;

	// 4. Resting crate (v = 0) in a 120 u/s +X water current accelerates smoothly to > 80 u/s
	// without NaN or overshoot > 121 u/s (Trap Fix 2).
	fluidState_t fluid{};
	fluid.surfaceZ = 64.0f;
	fluid.relDensity = 1.0f;
	fluid.velocity[0] = 120.0f;
	SJ_SetFluidQueryCallback( map, TestFluidQuery, &fluid );

	auto wood = MakeCubeRigid( 250.0f );
	auto edit = PlaceCube( cube, 4, &wood, 64.0f );
	const char* error = nullptr;
	sjRigidFrame_t frame{};
	REQUIRE( SJ_UpdateColliders( map, &edit, 1, 60.0f, error ) );

	float maxVx = 0.0f;
	float finalVx = 0.0f;
	for ( int i = 0; i < 90; ++i ) // 1.5 s
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		REQUIRE( frame.numPoses == 1 );
		const float vx = frame.poses[0].linear[0];
		const float vy = frame.poses[0].linear[1];
		const float vz = frame.poses[0].linear[2];
		REQUIRE( std::isfinite( vx ) && std::isfinite( vy ) && std::isfinite( vz ) );
		REQUIRE( vx >= -0.01f && vx <= 121.0f );
		maxVx = std::max( maxVx, vx );
		finalVx = vx;
	}
	REQUIRE( finalVx > 80.0f );
	REQUIRE( maxVx <= 121.0f );
	REQUIRE( SJ_FreeMap() );
	return true;
}

bool TestLightPropAddedMassStability()
{
	sjShapeRef_t cube{};
	REQUIRE( LoadFloorMap( cube ) );
	const unsigned map = cube.map;

	// 5. Light 20 lb 24x24x24u crate released from the bottom (z = 14u) of a 64u deep
	// 1.10-density slime pool (27.5:1 buoyancy ratio!). Added-mass stabilization prevents
	// rocket-launch overshoot (maxZ < 82u) and settles to sleep cleanly near surfaceZ.
	fluidState_t fluid{};
	fluid.surfaceZ = 64.0f;
	fluid.relDensity = 1.10f;
	SJ_SetFluidQueryCallback( map, TestFluidQuery, &fluid );

	auto light = MakeCubeRigid( 20.0f );
	auto edit = PlaceCube( cube, 5, &light, 14.0f );
	const char* error = nullptr;
	sjRigidFrame_t frame{};
	REQUIRE( SJ_UpdateColliders( map, &edit, 1, 60.0f, error ) );

	float maxZ = 14.0f;
	float settledZ = 0.0f;
	bool reachedSurface = false;
	bool slept = false;
	for ( int i = 0; i < 300; ++i )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		if ( frame.numPoses > 0 )
		{
			const float z = frame.poses[0].origin[2];
			REQUIRE( std::isfinite( z ) );
			maxZ = std::max( maxZ, z );
			if ( i < 90 && z > 50.0f )
			{
				reachedSurface = true;
			}
			if ( frame.poses[0].sleeping )
			{
				slept = true;
				settledZ = z;
				break;
			}
		}
	}
	REQUIRE( reachedSurface );
	REQUIRE( maxZ < 82.0f );
	REQUIRE( slept );
	REQUIRE( settledZ > 50.0f && settledZ < 82.0f );

	// Verify SJ_SeedFluidSleepState keeps sleeping floaters asleep without spurious wakeups.
	SJ_SeedFluidSleepState( map );
	for ( int i = 0; i < 30; ++i )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		sjColliderStats_t stats{};
		REQUIRE( SJ_ColliderStats( stats ) && stats.awake == 0 );
	}

	REQUIRE( SJ_FreeMap() );
	return true;
}

bool TestBuoyancySaveRestoreParityAndMultiFloaterSleep()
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
	auto saveBlob = []( unsigned map, std::vector<std::uint8_t>& out ) -> bool
	{
		std::size_t sz = 0;
		if ( !SJ_SaveStateBlob( map, nullptr, 0, sz ) || sz == 0 ) return false;
		out.resize( sz );
		std::size_t written = 0;
		return SJ_SaveStateBlob( map, out.data(), out.size(), written ) && written == sz;
	};

	// 1. Mid-settle (~0.45 s) and asleep (> 1.3 s) Save/Restore bit-exact trajectory parity.
	for ( int saveTick : { 27, 85 } )
	{
		sjShapeRef_t cube{};
		REQUIRE( LoadFloorMap( cube ) );
		const unsigned map = cube.map;
		fluidState_t fluid{};
		fluid.surfaceZ = 64.0f;
		fluid.relDensity = 1.0f;
		SJ_SetFluidQueryCallback( map, TestFluidQuery, &fluid );

		auto wood = MakeCubeRigid( 250.0f );
		auto edit = PlaceCube( cube, 1, &wood, 82.0f );
		sjRigidFrame_t frame{};
		REQUIRE( SJ_UpdateColliders( map, &edit, 1, 60.0f, error ) );

		std::vector<std::uint8_t> blob;
		for ( int t = 0; t < saveTick; ++t )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		}
		REQUIRE( saveBlob( map, blob ) );

		std::vector<sjRigidPose_t> refPoses;
		for ( int t = 0; t < 45; ++t )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
			if ( frame.numPoses > 0 ) refPoses.push_back( frame.poses[0] );
		}

		// Mutate state and restore saved v5 blob.
		fluid.surfaceZ = 96.0f;
		for ( int t = 0; t < 15; ++t )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
		}
		fluid.surfaceZ = 64.0f;
		REQUIRE( SJ_RestoreStateBlob( map, blob.data(), blob.size(), error ) && !error );

		std::vector<sjRigidPose_t> restPoses;
		for ( int t = 0; t < 45; ++t )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
			if ( frame.numPoses > 0 ) restPoses.push_back( frame.poses[0] );
		}
		REQUIRE( restPoses.size() == refPoses.size() );
		for ( std::size_t k = 0; k < refPoses.size(); ++k )
		{
			REQUIRE( samePose( refPoses[k], restPoses[k] ) );
		}

		if ( saveTick >= 85 )
		{
			bool asleep = false;
			sjColliderStats_t stats{};
			REQUIRE( SJ_QueryRigidAsleep( edit.serial, asleep ) && asleep );
			REQUIRE( SJ_ColliderStats( stats ) && stats.awake == 0 );
		}
		else
		{
			REQUIRE( !refPoses.empty() );
		}
		REQUIRE( SJ_FreeMap() );
	}

	// 2. 2-body and 3-body contacting floaters settle cleanly to sleep without churn.
	for ( int count : { 2, 3 } )
	{
		sjShapeRef_t cube{};
		REQUIRE( LoadFloorMap( cube ) );
		const unsigned map = cube.map;
		fluidState_t fluid{};
		fluid.surfaceZ = 64.0f;
		fluid.relDensity = 1.0f;
		SJ_SetFluidQueryCallback( map, TestFluidQuery, &fluid );

		sjRigidInput_t inputs[3] = { MakeCubeRigid( 250.0f ), MakeCubeRigid( 250.0f ), MakeCubeRigid( 250.0f ) };
		sjColliderEdit_t edits[3]{};
		for ( int i = 0; i < count; ++i )
		{
			edits[i] = PlaceCube( cube, unsigned( 1 + i ), &inputs[i], 70.0f );
			edits[i].origin[0] = float( i ) * 24.0f; // directly contacting side-by-side
		}
		REQUIRE( SJ_UpdateColliders( map, edits, unsigned( count ), 60.0f, error ) );

		sjRigidFrame_t frame{};
		bool allSlept = false;
		for ( int t = 0; t < 240; ++t )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
			sjColliderStats_t stats{};
			REQUIRE( SJ_ColliderStats( stats ) );
			if ( stats.awake == 0 )
			{
				allSlept = true;
				break;
			}
		}
		REQUIRE( allSlept );
		for ( int t = 0; t < 60; ++t )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
			sjColliderStats_t stats{};
			REQUIRE( SJ_ColliderStats( stats ) && stats.awake == 0 );
		}
		REQUIRE( SJ_FreeMap() );
	}

	// 3. Thin-draft (0.05u) does not enter a 0.65s wake loop, and heavy sinker ignores 0.25u ripples.
	{
		sjShapeRef_t cube{};
		REQUIRE( LoadFloorMap( cube ) );
		const unsigned map = cube.map;
		fluidState_t fluid{};
		fluid.surfaceZ = 0.05f;
		fluid.relDensity = 1.0f;
		SJ_SetFluidQueryCallback( map, TestFluidQuery, &fluid );

		auto crate = MakeCubeRigid( 250.0f );
		auto edit = PlaceCube( cube, 1, &crate, 12.01f );
		REQUIRE( SJ_UpdateColliders( map, &edit, 1, 60.0f, error ) );

		sjRigidFrame_t frame{};
		bool slept = false;
		for ( int t = 0; t < 180; ++t )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
			sjColliderStats_t stats{};
			REQUIRE( SJ_ColliderStats( stats ) );
			if ( stats.awake == 0 )
			{
				slept = true;
				break;
			}
		}
		REQUIRE( slept );
		for ( int t = 0; t < 90; ++t )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
			sjColliderStats_t stats{};
			REQUIRE( SJ_ColliderStats( stats ) && stats.awake == 0 );
		}
		REQUIRE( SJ_FreeMap() );

		// Heavy sinker resting on floor ignores a 0.4u surface ripple.
		REQUIRE( LoadFloorMap( cube ) );
		const unsigned map2 = cube.map;
		SJ_SetFluidQueryCallback( map2, TestFluidQuery, &fluid );
		auto sinker = MakeCubeRigid( 3500.0f );
		auto sinkerEdit = PlaceCube( cube, 2, &sinker, 12.01f );
		fluid.surfaceZ = 20.0f;
		REQUIRE( SJ_UpdateColliders( map2, &sinkerEdit, 1, 60.0f, error ) );
		for ( int t = 0; t < 180; ++t )
		{
			REQUIRE( SJ_StepColliders( map2, nullptr, 0, 60.0f, frame, error ) );
			sjColliderStats_t stats{};
			REQUIRE( SJ_ColliderStats( stats ) );
			if ( stats.awake == 0 ) break;
		}
		fluid.surfaceZ = 20.4f;
		REQUIRE( SJ_StepColliders( map2, nullptr, 0, 60.0f, frame, error ) );
		{
			sjColliderStats_t stats{};
			REQUIRE( SJ_ColliderStats( stats ) && stats.awake == 0 );
		}
		REQUIRE( SJ_FreeMap() );
	}

	return true;
}

bool TestHollowVesselRightingAndExternalLoad()
{
	const char* error = nullptr;

	// 1. Hollow 5-part open-top vessel (24x24x16 u, 1.5 u metal walls, 140 lb):
	//    Walls alone displace ~102 lb (< 140 lb), while outer hull displaces ~333 lb.
	//    Upright floats cleanly on cavity air; inverted loses cavity air and sinks to the floor.
	{
		sjShapeRef_t cube{};
		REQUIRE( LoadFloorMap( cube ) );
		const unsigned map = cube.map;

		sjShapeRef_t bottomShape{}, wallYShape{}, wallXShape{};
		REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 12.0f, 12.0f, 0.75f ), bottomShape, error ) );
		REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 12.0f, 0.75f, 7.25f ), wallYShape, error ) );
		REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 0.75f, 10.5f, 7.25f ), wallXShape, error ) );

		auto makePart = []( sjShapeRef_t shape, unsigned partId, float ox, float oy, float oz )
		{
			sjCompoundPart_t p{};
			p.shape = shape;
			p.partId = partId;
			p.origin[0] = ox;
			p.origin[1] = oy;
			p.origin[2] = oz;
			p.axis[0][0] = p.axis[1][1] = p.axis[2][2] = 1.0f;
			p.contents = 1u;
			p.material = 19;
			return p;
		};
		sjCompoundPart_t parts[5] = {
			makePart( bottomShape, 0,  0.0f,   0.0f, 0.75f ),
			makePart( wallYShape,  1,  0.0f, -11.25f, 8.75f ),
			makePart( wallYShape,  2,  0.0f,  11.25f, 8.75f ),
			makePart( wallXShape,  3, -11.25f, 0.0f, 8.75f ),
			makePart( wallXShape,  4,  11.25f, 0.0f, 8.75f )
		};
		sjShapeRef_t vesselShape{};
		REQUIRE( SJ_CompoundCollider( map, parts, 5, vesselShape, error ) && SJ_CanSimulate( vesselShape ) );

		fluidState_t fluid{};
		fluid.surfaceZ = 64.0f;
		fluid.relDensity = 1.0f;
		SJ_SetFluidQueryCallback( map, TestFluidQuery, &fluid );

		auto makeVesselRigid = []()
		{
			sjRigidInput_t r{};
			r.mass = 140.0f;
			r.center[2] = 6.0f;
			r.inertia[0][0] = 140.0f * ( 24.0f * 24.0f + 16.0f * 16.0f ) / 12.0f;
			r.inertia[1][1] = 140.0f * ( 24.0f * 24.0f + 16.0f * 16.0f ) / 12.0f;
			r.inertia[2][2] = 140.0f * ( 24.0f * 24.0f + 24.0f * 24.0f ) / 12.0f;
			r.gravity[2] = -1066.0f;
			r.mask = 3u;
			r.hasBuoyancyHull = true;
			r.buoyancyOpenTop = true;
			r.buoyancyRimLocalZ = 16.0f;
			r.buoyancyInternalLiquidU3 = 0.0f;
			r.buoyancyHullMin[0] = -12.0f; r.buoyancyHullMin[1] = -12.0f; r.buoyancyHullMin[2] = 0.0f;
			r.buoyancyHullMax[0] =  12.0f; r.buoyancyHullMax[1] =  12.0f; r.buoyancyHullMax[2] = 16.0f;
			return r;
		};

		auto rUpright = makeVesselRigid();
		auto rInverted = makeVesselRigid();
		sjColliderEdit_t edits[2] = {
			PlaceCube( vesselShape, 1, &rUpright, 60.0f ),
			PlaceCube( vesselShape, 2, &rInverted, 64.0f )
		};
		edits[0].origin[0] = -64.0f;
		edits[1].origin[0] =  64.0f;
		// Invert vessel 2 upside down (180 deg around X) so rim faces down -> alphaAir == 0.
		edits[1].axis[1][1] = -1.0f;
		edits[1].axis[2][2] = -1.0f;
		REQUIRE( SJ_UpdateColliders( map, edits, 2, 60.0f, error ) );

		sjRigidFrame_t frame{};
		float uprightZ = 0.0f, invertedZ = 1000.0f;
		for ( int t = 0; t < 240; ++t )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
			for ( unsigned i = 0; i < frame.numPoses; ++i )
			{
				if ( frame.poses[i].serial == edits[0].serial ) uprightZ = frame.poses[i].origin[2];
				if ( frame.poses[i].serial == edits[1].serial ) invertedZ = frame.poses[i].origin[2];
			}
		}
		// Upright equilibrium draft ~6.73 u -> originZ ~57.3 u; inverted sinks to floor (originZ ~16 u).
		REQUIRE( uprightZ > 52.0f && uprightZ < 62.5f );
		REQUIRE( invertedZ < 22.0f );

		SJ_SetFluidQueryCallback( map, nullptr, nullptr );
		REQUIRE( SJ_FreeMap() );
	}

	// 2. External standing-weight load on a floating crate (NM-8):
	//    Must wake, sink under load, and never prematurely sleep/reset force while weighted.
	{
		sjShapeRef_t cube{};
		REQUIRE( LoadFloorMap( cube ) );
		const unsigned map = cube.map;
		fluidState_t fluid{};
		fluid.surfaceZ = 64.0f;
		fluid.relDensity = 1.0f;
		SJ_SetFluidQueryCallback( map, TestFluidQuery, &fluid );

		auto wood = MakeCubeRigid( 250.0f );
		auto edit = PlaceCube( cube, 1, &wood, 70.0f );
		REQUIRE( SJ_UpdateColliders( map, &edit, 1, 60.0f, error ) );

		sjRigidFrame_t frame{};
		float unloadedZ = 0.0f;
		for ( int t = 0; t < 150; ++t )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
			if ( frame.numPoses > 0 ) unloadedZ = frame.poses[0].origin[2];
			bool asleep = false;
			if ( SJ_QueryRigidAsleep( edit.serial, asleep ) && asleep ) break;
		}
		REQUIRE( std::abs( unloadedZ - 64.0f ) < 4.0f );

		float loadedZ = unloadedZ;
		for ( int t = 0; t < 90; ++t )
		{
			sjActorWeight_t w{};
			w.rigidSerial = edit.serial;
			w.point[0] = 0.0f;
			w.point[1] = 0.0f;
			w.point[2] = loadedZ + 12.0f;
			w.force[2] = -250.0f * 1066.0f;
			w.wakeSupport = true;
			REQUIRE( SJ_QueueActorWeight( map, w ) );
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
			REQUIRE( frame.numPoses == 1 && !frame.poses[0].sleeping );
			loadedZ = frame.poses[0].origin[2];
		}
		bool asleepAfterLoad = true;
		REQUIRE( SJ_QueryRigidAsleep( edit.serial, asleepAfterLoad ) && !asleepAfterLoad );
		REQUIRE( loadedZ < unloadedZ - 6.0f );

		SJ_SetFluidQueryCallback( map, nullptr, nullptr );
		REQUIRE( SJ_FreeMap() );
	}

	// 3. Tilted wooden plank righting (NM-6) + edge-on vs broadside anisotropic drag (NM-9).
	{
		sjShapeRef_t cube{};
		REQUIRE( LoadFloorMap( cube ) );
		const unsigned map = cube.map;
		sjShapeRef_t plankShape{};
		REQUIRE( SJ_TraceCollider( map, MakeBoxTrace( 24.0f, 8.0f, 2.0f ), plankShape, error ) && SJ_CanSimulate( plankShape ) );

		fluidState_t fluid{};
		fluid.surfaceZ = 64.0f;
		fluid.relDensity = 1.0f;
		SJ_SetFluidQueryCallback( map, TestFluidQuery, &fluid );

		// Part A: 48x16x4 u plank (55 lb, ~half submerged) tilted 45 deg around Y rights itself flat.
		sjRigidInput_t rPlank{};
		rPlank.mass = 55.0f;
		rPlank.inertia[0][0] = 55.0f * ( 16.0f * 16.0f + 4.0f * 4.0f ) / 12.0f;
		rPlank.inertia[1][1] = 55.0f * ( 48.0f * 48.0f + 4.0f * 4.0f ) / 12.0f;
		rPlank.inertia[2][2] = 55.0f * ( 48.0f * 48.0f + 16.0f * 16.0f ) / 12.0f;
		rPlank.gravity[2] = -1066.0f;
		rPlank.mask = 3u;

		auto plankEdit = PlaceCube( plankShape, 1, &rPlank, 64.0f );
		const float c45 = std::cos( 0.78539816f );
		const float s45 = std::sin( 0.78539816f );
		plankEdit.axis[0][0] =  c45; plankEdit.axis[0][2] = -s45;
		plankEdit.axis[2][0] =  s45; plankEdit.axis[2][2] =  c45;
		REQUIRE( SJ_UpdateColliders( map, &plankEdit, 1, 60.0f, error ) );

		sjRigidFrame_t frame{};
		float finalUpZ = 0.0f;
		for ( int t = 0; t < 180; ++t )
		{
			REQUIRE( SJ_StepColliders( map, nullptr, 0, 60.0f, frame, error ) );
			if ( frame.numPoses > 0 ) finalUpZ = std::abs( frame.poses[0].axis[2][2] );
		}
		REQUIRE( finalUpZ > 0.96f );
		SJ_SetFluidQueryCallback( map, nullptr, nullptr );
		REQUIRE( SJ_FreeMap() );

		// Part B: Fully submerged neutrally buoyant planks moving edge-on vs broadside in +X.
		REQUIRE( LoadFloorMap( cube ) );
		const unsigned map2 = cube.map;
		REQUIRE( SJ_TraceCollider( map2, MakeBoxTrace( 24.0f, 8.0f, 2.0f ), plankShape, error ) );
		fluid.surfaceZ = 160.0f;
		SJ_SetFluidQueryCallback( map2, TestFluidQuery, &fluid );

		sjRigidInput_t rEdge = rPlank;
		rEdge.mass = 111.0f;
		rEdge.inertia[0][0] = 111.0f * ( 16.0f * 16.0f + 4.0f * 4.0f ) / 12.0f;
		rEdge.inertia[1][1] = 111.0f * ( 48.0f * 48.0f + 4.0f * 4.0f ) / 12.0f;
		rEdge.inertia[2][2] = 111.0f * ( 48.0f * 48.0f + 16.0f * 16.0f ) / 12.0f;
		rEdge.linear[0] = 150.0f;
		sjRigidInput_t rBroad = rEdge;

		sjColliderEdit_t drags[2] = {
			PlaceCube( plankShape, 1, &rEdge, 64.0f ),
			PlaceCube( plankShape, 2, &rBroad, 64.0f )
		};
		drags[0].origin[1] = -64.0f;
		drags[1].origin[1] =  64.0f;
		// Rotate plank 2 by 90 deg around Y so its wide 48x16 face meets the +X flow broadside.
		drags[1].axis[0][0] =  0.0f; drags[1].axis[0][2] = -1.0f;
		drags[1].axis[2][0] =  1.0f; drags[1].axis[2][2] =  0.0f;
		REQUIRE( SJ_UpdateColliders( map2, drags, 2, 60.0f, error ) );

		float edgeX = 0.0f, broadX = 0.0f;
		for ( int t = 0; t < 30; ++t )
		{
			REQUIRE( SJ_StepColliders( map2, nullptr, 0, 60.0f, frame, error ) );
			for ( unsigned i = 0; i < frame.numPoses; ++i )
			{
				if ( frame.poses[i].serial == drags[0].serial ) edgeX = frame.poses[i].origin[0];
				if ( frame.poses[i].serial == drags[1].serial ) broadX = frame.poses[i].origin[0];
			}
		}
		REQUIRE( edgeX > broadX * 1.5f );

		SJ_SetFluidQueryCallback( map2, nullptr, nullptr );
		REQUIRE( SJ_FreeMap() );
	}

	return true;
}
}

int main()
{
	if ( !TestFloatAndSleepAndWake() ) return 1;
	if ( !TestSinkAndDenseLava() ) return 1;
	if ( !TestCurrentPushFromRest() ) return 1;
	if ( !TestLightPropAddedMassStability() ) return 1;
	if ( !TestBuoyancySaveRestoreParityAndMultiFloaterSleep() ) return 1;
	if ( !TestHollowVesselRightingAndExternalLoad() ) return 1;
	std::printf( "sj_buoyancy_tests: all passed\n" );
	return 0;
}
