/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 BFG Edition Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop


#include "../Game_local.h"
#include "Clip_local.h"
#include "../../renderer/TraceSkinCache.h"

#include <atomic>
#include <thread>
#include <vector>

#if !defined( ID_RETAIL )	//puncho - dev guard (P2 review): clipSelfTest rewrites the live touchCount; test scaffolding
void idClip::SelfTest( int count, int seed )
{
	if( clipSectors == NULL )
	{
		gameLocal.Printf( "clipSelfTest: load a map first\n" );
		return;
	}
	count = idMath::ClampInt( 1, 100000, count );
	unsigned int digests[2];
	// Command-only heap storage: never consume the game scratch arena or allocate in a query.
	const int maxGather = GetMaxGatherClipModels();
	idList<idClipModel*, TAG_PHYSICS_CLIP> touched;
	touched.SetNum( maxGather );
	for( int pass = 0; pass < 2; pass++ )
	{
		if( pass == 1 )
		{
			touchCount = 0xFFFFFFFFU - count / 2;
		}
		idRandom random( seed );
		CRC32_InitChecksum( digests[pass] );
		for( int i = 0; i < count; i++ )
		{
			idVec3 center;
			for( int j = 0; j < 3; j++ )
			{
				center[j] = worldBounds[0][j] + random.RandomFloat() * ( worldBounds[1][j] - worldBounds[0][j] );
			}
			idBounds bounds( center );
			bounds.ExpandSelf( 1.0f + random.RandomFloat() * 1024.0f );
			int n = ClipModelsTouchingBounds( bounds, -1, touched.Ptr(), maxGather );
			CRC32_UpdateChecksum( digests[pass], &n, sizeof( n ) );
			for( int j = 0; j < n; j++ )
			{
				int entityNum = touched[j]->GetEntity() ? touched[j]->GetEntity()->entityNumber : ENTITYNUM_NONE;
				CRC32_UpdateChecksum( digests[pass], &entityNum, sizeof( entityNum ) );
			}
		}
		CRC32_FinishChecksum( digests[pass] );
	}
	gameLocal.Printf( "clipSelfTest: gathers %d digest 0x%08x wrap %s\n", count, digests[0], digests[0] == digests[1] ? "equal" : "DIFFERENT" );
}

//puncho start - WP-U0
/*
===============================================================

	clipTraceTest and clipSectorTest

	They print digests of what idClip returns, to compare one build with another: the same map, count and seed have to
	give the same digest. So nothing a player or a running game can change is in them:

	- The tests run in a scene of their own. The sector tree is set aside and an empty one of the same depth put in its
	  place, which only the probes are linked into, in a fixed order. No entity is a candidate, moving or not, and no
	  entity's clip model is unlinked or stamped.
	- touchCount starts over and is put back at the end, so the stamps of the real clip models stay behind it. The
	  counters of idClip are put back too.
	- The random numbers are the test's own, seeded for each case, so the first n cases are the same for every count.
	- A result is digested field by field: materials by name, no padding, and the contact only when something was hit. On a
	  miss the collision manager leaves the contact of an earlier trace in it.
	- The default and the temporary clip model are not used, and the trace models go into the cache that is not saved.

	What a test does read is the map: the collision models of its brushes, and its first opaque render surface.

	The probes name the world as their entity, so none has to be spawned. EndTest deletes them before the command returns,
	and a saved game only ever holds clip models that an entity saves.

	Everything a test needs is made before BeginTest sets the tree aside: a full render world, for one, raises an Error,
	which unloads the map, and that has to find the real tree in its place.

===============================================================
*/
typedef struct clipTestScene_s
{
	idList<idClipModel*, TAG_PHYSICS_CLIP>	probes;			// BeginTest links them; the id is the index + 1
	idList<int>				renderHandles;		// of the render model probes
	// idClip's own, while the test's are in their place
	clipSector_t* 			liveSectors;
	int						liveNumSectors;
	unsigned int			liveTouchCount;
	uint32					liveNextTouchSlot;
	idList<uint32, TAG_PHYSICS_CLIP> liveFreeTouchSlots;
	clipStats_t				liveMapStats;
	clipStats_t				liveStats;			// the num* counters
	uint64					liveVerifyChecks;	// CQ2: keep clipCensus untouched by tests
	uint64					liveVerifyDiffs;
	uint64					liveCullPassed;		// WP-CQ1: keep clipCensus cull counts untouched by tests
	uint64					liveCullActiveCulled;
	uint64					liveCullDryCulled;
	uint64					liveCullViolation;
} clipTestScene_t;

static void ClipTest_AddProbe( clipTestScene_t& scene, idClipModel* probe, const idVec3& origin, const idMat3& axis )
{
	probe->SetEntity( gameLocal.entities[ENTITYNUM_WORLD] );
	probe->SetId( scene.probes.Num() + 1 );
	probe->SetPosition( origin, axis );
	scene.probes.Append( probe );
}

/*
================
idClip::BeginTest

Links the probes of the scene into a tree of their own.
================
*/
void idClip::BeginTest( clipTestScene_t& scene )
{
	scene.liveSectors = clipSectors;
	scene.liveNumSectors = numClipSectors;
	scene.liveTouchCount = touchCount;
	scene.liveNextTouchSlot = nextTouchSlot;
	scene.liveFreeTouchSlots = freeTouchSlots;
	scene.liveMapStats = mapStats;
	GetStatistics( scene.liveStats );
	Clip_GetSectorVerifyCounts( scene.liveVerifyChecks, scene.liveVerifyDiffs );
	Clip_GetCullCounts( scene.liveCullPassed, scene.liveCullActiveCulled, scene.liveCullDryCulled, scene.liveCullViolation );

	idVec3 maxSector = vec3_origin;
	clipSectors = new( TAG_PHYSICS_CLIP ) clipSector_t[scene.liveNumSectors];
	memset( clipSectors, 0, scene.liveNumSectors * sizeof( clipSector_t ) );
	numClipSectors = 0;
	CreateClipSectors_r( 0, worldBounds, maxSector );
	touchCount = 0;
	nextTouchSlot = 0;
	freeTouchSlots.Clear();
	for( int i = 0; i < scene.probes.Num(); i++ )
	{
		scene.probes[i]->Link( *this );
	}

	// the test is one open query with the profile off, so nothing it does is timed or counted for clipCensus
	queryDepth++;
	profileLevel = 0;
}

/*
================
idClip::EndTest
================
*/
void idClip::EndTest( clipTestScene_t& scene )
{
	scene.probes.DeleteContents( true );		// unlinks them
	clipLinkAllocator.FreeEmptyBlocks();		// the large ones had a link in every sector
	Clip_FreeSectorPacks( clipSectors, numClipSectors );
	delete[] clipSectors;

	clipSectors = scene.liveSectors;
	numClipSectors = scene.liveNumSectors;
	touchCount = scene.liveTouchCount;
	nextTouchSlot = scene.liveNextTouchSlot;
	freeTouchSlots = scene.liveFreeTouchSlots;
	queryDepth--;

	mapStats = scene.liveMapStats;
	numTranslations = scene.liveStats.numTranslations;
	numRotations = scene.liveStats.numRotations;
	numMotions = scene.liveStats.numMotions;
	numRenderModelTraces = scene.liveStats.numRenderModelTraces;
	numContents = scene.liveStats.numContents;
	numContacts = scene.liveStats.numContacts;
	numGathers = scene.liveStats.numGathers;
	numGatherCandidates = scene.liveStats.numGatherCandidates;
	numTrmQueries = scene.liveStats.numTrmQueries;
	Clip_SetSectorVerifyCounts( scene.liveVerifyChecks, scene.liveVerifyDiffs );
	Clip_SetCullCounts( scene.liveCullPassed, scene.liveCullActiveCulled, scene.liveCullDryCulled, scene.liveCullViolation );

	for( int i = 0; i < scene.renderHandles.Num(); i++ )
	{
		gameRenderWorld->FreeEntityDef( scene.renderHandles[i] );
	}
}

// Every call below draws its random numbers in a fixed order: never two draws in one expression, which the compiler may
// evaluate either way round.
static float ClipTest_Range( idRandom2& random, const float low, const float high )
{
	return low + random.RandomFloat() * ( high - low );
}

// idRandom2::RandomInt( max ) does not reach the upper half of every range
static int ClipTest_Pick( idRandom2& random, const int num )
{
	return Min( num - 1, ( int )( random.RandomFloat() * num ) );
}

static float ClipTest_Sign( idRandom2& random )
{
	return random.RandomFloat() < 0.5f ? -1.0f : 1.0f;
}

static idVec3 ClipTest_Vec( idRandom2& random, const float scale )
{
	idVec3 v;
	for( int i = 0; i < 3; i++ )
	{
		v[i] = random.CRandomFloat() * scale;
	}
	return v;
}

static idVec3 ClipTest_Point( idRandom2& random, const idBounds& bounds )
{
	idVec3 v;
	for( int i = 0; i < 3; i++ )
	{
		v[i] = ClipTest_Range( random, bounds[0][i], bounds[1][i] );
	}
	return v;
}

// a unit vector, one in four along an axis
static idVec3 ClipTest_Dir( idRandom2& random )
{
	idVec3 dir;
	const int axial = ClipTest_Pick( random, 12 );
	if( axial >= 3 )
	{
		dir = ClipTest_Vec( random, 1.0f );
		if( dir.Normalize() > 0.0f )
		{
			return dir;
		}
	}
	dir.Zero();
	dir[axial % 3] = ClipTest_Sign( random );
	return dir;
}

// one in four unrotated, one in four at 45 degrees about an axis, the rest at any angle
static idMat3 ClipTest_Axis( idRandom2& random )
{
	const int kind = ClipTest_Pick( random, 4 );
	if( kind == 0 )
	{
		return mat3_identity;
	}
	if( kind == 1 )
	{
		idVec3 about = vec3_origin;
		about[ClipTest_Pick( random, 3 )] = 1.0f;
		return idRotation( vec3_origin, about, 45.0f ).ToMat3();
	}
	idAngles angles;
	angles.pitch = ClipTest_Range( random, 0.0f, 360.0f );
	angles.yaw = ClipTest_Range( random, 0.0f, 360.0f );
	angles.roll = ClipTest_Range( random, 0.0f, 360.0f );
	return angles.ToMat3();
}

// The trace model cache takes two boxes or cylinders for the same one when their bounds are equal, so these sizes are ones
// no entity has. They do not come from the seed: the cache never shrinks, and this way it grows once.
static const int CLIP_TEST_SHAPES = 9;

static void ClipTest_Shape( const int shape, idTraceModel& trm )
{
	switch( shape )
	{
		case 0:
			trm.SetupBox( idBounds( idVec3( -15.375f, -15.375f, -15.375f ), idVec3( 15.375f, 15.375f, 15.375f ) ) );
			break;
		case 1:		// the size of an actor, with the origin at the feet
			trm.SetupBox( idBounds( idVec3( -15.875f, -15.875f, 0.0f ), idVec3( 15.875f, 15.875f, 73.625f ) ) );
			break;
		case 2:
			trm.SetupBox( idBounds( idVec3( -1.125f, -1.125f, -1.125f ), idVec3( 1.125f, 1.125f, 1.125f ) ) );
			break;
		case 3:		// a slab, with the origin off its center
			trm.SetupBox( idBounds( idVec3( -8.375f, -40.25f, -0.625f ), idVec3( 63.125f, 12.5f, 0.375f ) ) );
			break;
		case 4:
			trm.SetupCylinder( idBounds( idVec3( -13.625f, -13.625f, -20.125f ), idVec3( 13.625f, 13.625f, 20.125f ) ), 8 );
			break;
		case 5:
			trm.SetupDodecahedron( idBounds( idVec3( -12.875f, -12.875f, -12.875f ), idVec3( 12.875f, 12.875f, 12.875f ) ) );
			break;
		case 6:
			trm.SetupOctahedron( idBounds( idVec3( -10.375f, -14.125f, -18.625f ), idVec3( 10.375f, 14.125f, 18.625f ) ) );
			break;
		case 7:
			trm.SetupCone( idBounds( idVec3( -11.625f, -11.625f, -9.125f ), idVec3( 11.625f, 11.625f, 27.375f ) ), 7 );
			break;
		default:
			trm.SetupBone( 30.625f, 8.375f );
			break;
	}
}

static const int NUM_CLIP_TEST_CONTENTS = 5;
static const int clipTestContents[NUM_CLIP_TEST_CONTENTS] = { CONTENTS_SOLID, CONTENTS_BODY, CONTENTS_SOLID | CONTENTS_BODY, CONTENTS_MOVEABLECLIP, CONTENTS_TRIGGER };
static const int NUM_CLIP_TEST_MASKS = 6;
static const int clipTestMasks[NUM_CLIP_TEST_MASKS] = { MASK_ALL, MASK_ALL, MASK_SOLID, MASK_PLAYERSOLID, MASK_SHOT_BOUNDINGBOX, MASK_SHOT_RENDERMODEL };

static void ClipTest_ContactCRC( unsigned int& crc, const contactInfo_t& contact )
{
	const int type = contact.type;
	CRC32_UpdateChecksum( crc, &type, sizeof( type ) );
	CRC32_UpdateChecksum( crc, &contact.point, sizeof( contact.point ) );
	CRC32_UpdateChecksum( crc, &contact.normal, sizeof( contact.normal ) );
	CRC32_UpdateChecksum( crc, &contact.dist, sizeof( contact.dist ) );
	CRC32_UpdateChecksum( crc, &contact.contents, sizeof( contact.contents ) );
	CRC32_UpdateChecksum( crc, &contact.modelFeature, sizeof( contact.modelFeature ) );
	CRC32_UpdateChecksum( crc, &contact.trmFeature, sizeof( contact.trmFeature ) );
	CRC32_UpdateChecksum( crc, &contact.entityNum, sizeof( contact.entityNum ) );
	CRC32_UpdateChecksum( crc, &contact.id, sizeof( contact.id ) );
	const char* material = contact.material != NULL ? contact.material->GetName() : "";
	CRC32_UpdateChecksum( crc, material, idStr::Length( material ) );
}

// TraceRenderModel puts the joint in the id, which is 0 for a model without joints as it is for the world. What it leaves
// in the features tells them apart; a world contact with the same is vertex 0 of a mover on polygon 0 of that material
static bool ClipTest_OnProbe( const contactInfo_t& contact, const idMaterial* renderMaterial )
{
	return contact.id > 0 || ( renderMaterial != NULL && contact.material == renderMaterial && contact.type == CONTACT_TRMVERTEX
							   && contact.modelFeature == 0 && contact.trmFeature == 0 );
}

/*
================
ClipTest_Beside

An origin at which the mover touches one side of the probe's box: the support of its trace model along the side's normal
lies in the plane of that side.
================
*/
static idVec3 ClipTest_Beside( idRandom2& random, const idClipModel* probe, const int side, const float sign, const idTraceModel* trm, const idMat3& trmAxis )
{
	const idBounds& bounds = probe->GetBounds();
	const idMat3& axis = probe->GetAxis();
	const idVec3 normal = axis[side] * sign;

	float support = 0.0f;
	if( trm != NULL )
	{
		support = -idMath::INFINITUM;
		for( int i = 0; i < trm->numVerts; i++ )
		{
			support = Max( support, -( ( trm->verts[i] * trmAxis ) * normal ) );
		}
	}

	idVec3 local = ClipTest_Point( random, bounds );
	local[side] = sign > 0.0f ? bounds[1][side] : bounds[0][side];
	return probe->GetOrigin() + local * axis + normal * support;
}

/*
================
idClip::TraceTest

clipTraceTest: every kind of query with everything the culls of WP-CQ1 can get wrong. It runs twice in one call, the second
time over a wrap of touchCount, and says so when the two differ.
================
*/
void idClip::TraceTest( int count, int seed )
{
	enum
	{
		TEST_POINT,
		TEST_BOX,			// any shape, unrotated
		TEST_ROTATED,
		TEST_FAR,			// around the probes past 131072
		TEST_GRAZE,			// along, up to and past the side of a probe, a hair off it
		TEST_LONG,			// points across the map and beyond; shapes as far as a trace model may go
		TEST_ROTATION,
		TEST_MOTION,
		TEST_CONTACTS,
		TEST_CONTENTS,
		TEST_NUM
	};
	static const char* testNames[TEST_NUM] = { "point", "box", "rotated box", "past 131072", "grazing", "long", "Rotation", "Motion", "Contacts", "Contents" };
	// distances that decide a hit: touching, and the two epsilons movement is clipped by
	static const int NUM_GAPS = 7;
	static const float gaps[NUM_GAPS] = { 0.0f, 0.0001f, 0.01f, CM_CLIP_EPSILON - 0.01f, CM_CLIP_EPSILON + 0.01f, CM_BOX_EPSILON - 0.01f, CM_BOX_EPSILON + 0.01f };
	static const int MAX_TEST_CONTACTS = 16;

	if( clipSectors == NULL || gameLocal.entities[ENTITYNUM_WORLD] == NULL )
	{
		gameLocal.Printf( "clipTraceTest: load a map first\n" );
		return;
	}
	count = idMath::ClampInt( 1, 1000000, count );

	clipTestScene_t scene;
	idRandom2 random( seed );

	// Half of the probes are near the origin, where a gap of 0.0001 is more than the last bit of a coordinate. The others
	// are anywhere in the map, and beside it, where no brush stops a trace first.
	const int NUM_SHAPE_PROBES = 48;
	for( int i = 0; i < NUM_SHAPE_PROBES; i++ )
	{
		idTraceModel trm;
		ClipTest_Shape( i % CLIP_TEST_SHAPES, trm );
		idClipModel* probe = new( TAG_PHYSICS_CLIP ) idClipModel( trm, false );
		probe->SetContents( clipTestContents[i % NUM_CLIP_TEST_CONTENTS] );
		idVec3 origin = ClipTest_Vec( random, 256.0f );
		if( ( i & 3 ) == 1 )
		{
			origin = ClipTest_Point( random, worldBounds );
		}
		else if( ( i & 3 ) == 3 )
		{
			origin.x = worldBounds[1].x + ClipTest_Range( random, 256.0f, 1024.0f );
		}
		ClipTest_AddProbe( scene, probe, origin, ClipTest_Axis( random ) );
	}

	// Brush models of the map. They are the first models after the world; the model files that follow have a path for a
	// name, and which of those are loaded depends on what has been spawned.
	const int MAX_INLINE_PROBES = 8;
	int numInline = 0;
	for( int h = 1; h < collisionModelManager->GetNumModels() && numInline < MAX_INLINE_PROBES; h++ )
	{
		const idStr name( collisionModelManager->GetModelName( h ) );
		if( name.Length() == 0 || name.Find( '/' ) >= 0 )
		{
			break;
		}
		const idVec3 origin = ClipTest_Vec( random, 256.0f );
		ClipTest_AddProbe( scene, new( TAG_PHYSICS_CLIP ) idClipModel( name.c_str() ), origin, ClipTest_Axis( random ) );
		numInline++;
	}

	// The renderer's default box as a render model. Its own material is translucent, which ModelTrace skips, so it wears one
	// from the map.
	const idMaterial* opaque = NULL;
	const idRenderModel* area = renderModelManager->CheckModel( "_area0" );
	for( int i = 0; area != NULL && opaque == NULL && i < area->NumSurfaces(); i++ )
	{
		const idMaterial* material = area->Surface( i )->shader;
		if( material != NULL && material->IsDrawn() && material->Coverage() == MC_OPAQUE )
		{
			opaque = material;
		}
	}
	const int NUM_RENDER_PROBES = 4;
	for( int i = 0; opaque != NULL && i < NUM_RENDER_PROBES; i++ )
	{
		renderEntity_t renderEntity;
		memset( &renderEntity, 0, sizeof( renderEntity ) );
		renderEntity.hModel = renderModelManager->DefaultModel();
		renderEntity.entityNum = ENTITYNUM_NONE;
		renderEntity.customShader = opaque;
		renderEntity.bounds = renderEntity.hModel->Bounds();
		renderEntity.noShadow = true;
		renderEntity.origin = ClipTest_Vec( random, 256.0f );
		renderEntity.axis = ClipTest_Axis( random );
		const int handle = gameRenderWorld->AddEntityDef( &renderEntity );
		scene.renderHandles.Append( handle );
		ClipTest_AddProbe( scene, new( TAG_PHYSICS_CLIP ) idClipModel( handle ), renderEntity.origin, renderEntity.axis );
	}

	const int numNear = scene.probes.Num();
	const int numFar = 4;
	static const float farOrigins[numFar][3] = { { 131200.0f, 64.0f, 32.0f }, { -200000.0f, 150000.0f, -3000.0f }, { 300.0f, 100.0f, 262144.0f }, { 1000000.0f, -1000000.0f, 0.0f } };
	for( int i = 0; i < numFar; i++ )
	{
		idTraceModel trm;
		ClipTest_Shape( i, trm );
		ClipTest_AddProbe( scene, new( TAG_PHYSICS_CLIP ) idClipModel( trm, false ), idVec3( farOrigins[i][0], farOrigins[i][1], farOrigins[i][2] ), ClipTest_Axis( random ) );
	}

	idList<idClipModel*, TAG_PHYSICS_CLIP> movers;
	for( int i = 0; i < CLIP_TEST_SHAPES; i++ )
	{
		idTraceModel trm;
		ClipTest_Shape( i, trm );
		movers.Append( new( TAG_PHYSICS_CLIP ) idClipModel( trm, false ) );
	}
	BeginTest( scene );

	const int savedClipCull = g_clipCull.GetInteger();
	const bool savedClipCullVerify = g_clipCullVerify.GetBool();

	unsigned int inputCRC;
	unsigned int crcs[3][TEST_NUM];
	int cases[TEST_NUM], hits[TEST_NUM], probeHits[TEST_NUM];
	memset( cases, 0, sizeof( cases ) );
	memset( hits, 0, sizeof( hits ) );
	memset( probeHits, 0, sizeof( probeHits ) );
	CRC32_InitChecksum( inputCRC );

	uint64 mainPassed = 0, mainActiveCulled = 0, mainDryCulled = 0, mainViolations = 0;

	// of the last case, which is printed
	trace_t trace;
	idVec3 start = vec3_origin;
	idVec3 end = vec3_origin;
	int result = 0;
	memset( &trace, 0, sizeof( trace ) );

	// Pass 0: g_clipCull 0 baseline
	// Pass 1: g_clipCull 1 + g_clipCullVerify 1 (bit-identical digest + 0 violations)
	// Pass 2: g_clipCull 1 fast path over touchCount wraparound
	for( int pass = 0; pass < 3; pass++ )
	{
		if( pass == 0 )
		{
			g_clipCull.SetInteger( 0 );
			g_clipCullVerify.SetBool( false );
			touchCount = 0;
		}
		else if( pass == 1 )
		{
			g_clipCull.SetInteger( 1 );
			g_clipCullVerify.SetBool( true );
			Clip_SetCullCounts( 0, 0, 0, 0 );
			touchCount = 0;
		}
		else
		{
			g_clipCull.SetInteger( 1 );
			g_clipCullVerify.SetBool( false );
			touchCount = 0xFFFFFFFFU - count / 4;
		}
		for( int i = 0; i < TEST_NUM; i++ )
		{
			CRC32_InitChecksum( crcs[pass][i] );
		}

		for( int i = 0; i < count; i++ )
		{
			random.SetSeed( ( unsigned int )seed * 7919U + ( unsigned int )i * 65537U );
			const int test = i % TEST_NUM;

			// the probe to aim at
			int probeNum;
			if( test == TEST_FAR )
			{
				probeNum = numNear + ClipTest_Pick( random, numFar );
			}
			else
			{
				probeNum = ClipTest_Pick( random, test < TEST_ROTATION ? numNear : scene.probes.Num() );
			}
			const idClipModel* probe = scene.probes[probeNum];

			// what moves: NULL is a point
			const idClipModel* mdl = NULL;
			idMat3 axis = mat3_identity;
			const bool point = random.RandomFloat() < 0.25f;
			if( test == TEST_BOX || test == TEST_ROTATED || ( test != TEST_POINT && !point ) )
			{
				mdl = movers[ClipTest_Pick( random, movers.Num() )];
				if( test != TEST_BOX )
				{
					// flush with the probe one time in four
					const bool flush = random.RandomFloat() < 0.25f;
					axis = flush ? probe->GetAxis() : ClipTest_Axis( random );
				}
			}
			const int contentMask = clipTestMasks[ClipTest_Pick( random, NUM_CLIP_TEST_MASKS )];

			// the side of the probe for the tests that work along one
			const int side = ClipTest_Pick( random, 3 );
			const float sign = ClipTest_Sign( random );
			const idVec3 normal = probe->GetAxis()[side] * sign;
			const idVec3& slide = probe->GetAxis()[( side + 1 ) % 3];
			const float gapSign = ClipTest_Sign( random );
			const float gap = gaps[ClipTest_Pick( random, NUM_GAPS )] * gapSign;
			const idVec3 beside = ClipTest_Beside( random, probe, side, sign, mdl != NULL ? mdl->GetTraceModel() : NULL, axis );

			// a line through the probe for the others
			const idVec3 aim = ClipTest_Point( random, probe->GetAbsBounds() );
			const idVec3 dir = ClipTest_Dir( random );
			const float before = ClipTest_Range( random, 32.0f, 512.0f );
			const float after = ClipTest_Range( random, 0.0f, 256.0f );
			start = aim - dir * before;
			end = aim + dir * after;
			idRotation rotation( start, dir, 0.0f );

			switch( test )
			{
				case TEST_GRAZE:
				{
					// from clear of the probe on one side to clear of it on the other, within CM_MAX_TRACE_DIST for a large brush model
					const float width = probe->GetBounds()[1][( side + 1 ) % 3] - probe->GetBounds()[0][( side + 1 ) % 3];
					const float reach = Min( width + 96.0f, CM_MAX_TRACE_DIST * 0.48f );
					end = beside + normal * gap;
					start = end - slide * reach;
					const int kind = ClipTest_Pick( random, 3 );
					if( kind == 0 )
					{
						end += slide * reach;				// along it
					}
					else if( kind == 1 )
					{
						start = end + normal * 32.0f;		// straight at it
					}
					else
					{
						start += normal * 4.0f;				// down to it at a small angle
					}
					break;
				}
				case TEST_LONG:
				{
					// idClip refuses a trace model that goes CM_MAX_TRACE_DIST
					const float length = mdl != NULL ? CM_MAX_TRACE_DIST - 64.0f : ClipTest_Range( random, 8192.0f, 262144.0f );
					const float share = random.RandomFloat();
					start = aim - dir * ( length * share );
					end = start + dir * length;
					break;
				}
				case TEST_ROTATION:
				{
					start = beside + normal * ClipTest_Range( random, 1.0f, 33.0f );
					end = start;
					const idVec3 pivot = start + ClipTest_Vec( random, 64.0f );
					const float angle = ClipTest_Range( random, 5.0f, 300.0f ) * sign;
					rotation.Set( pivot, dir, angle );
					break;
				}
				case TEST_MOTION:
				{
					start = beside + normal * ClipTest_Range( random, 1.0f, 33.0f );
					end = start - normal * ClipTest_Range( random, 0.0f, 64.0f );
					end += ClipTest_Vec( random, 16.0f );
					const float angle = ClipTest_Range( random, 5.0f, 120.0f ) * sign;
					rotation.Set( start, dir, angle );
					break;
				}
				case TEST_CONTACTS:
				case TEST_CONTENTS:
				{
					start = beside + normal * gap;
					end = start;
					break;
				}
			}

			if( pass == 0 )
			{
				const float angle = rotation.GetAngle();
				cases[test]++;
				CRC32_UpdateChecksum( inputCRC, &start, sizeof( start ) );
				CRC32_UpdateChecksum( inputCRC, &end, sizeof( end ) );
				CRC32_UpdateChecksum( inputCRC, &axis, sizeof( axis ) );
				CRC32_UpdateChecksum( inputCRC, &rotation.GetOrigin(), sizeof( idVec3 ) );
				CRC32_UpdateChecksum( inputCRC, &rotation.GetVec(), sizeof( idVec3 ) );
				CRC32_UpdateChecksum( inputCRC, &angle, sizeof( angle ) );
				CRC32_UpdateChecksum( inputCRC, &contentMask, sizeof( contentMask ) );
			}

			// result says whether the contact of the trace is valid: Motion returns a fraction of 1 and a contact when only the
			// translation hits
			unsigned int& crc = crcs[pass][test];
			contactInfo_t contacts[MAX_TEST_CONTACTS];
			bool onProbe = false;
			memset( &trace, 0, sizeof( trace ) );
			switch( test )
			{
				case TEST_ROTATION:
					result = Rotation( trace, start, rotation, mdl, axis, contentMask, NULL );
					break;
				case TEST_MOTION:
					result = Motion( trace, start, end, rotation, mdl, axis, contentMask, NULL );
					break;
				case TEST_CONTACTS:
				{
					idVec6 into;
					into.Zero();
					into.SubVec3( 0 ) = -normal;
					result = Contacts( contacts, MAX_TEST_CONTACTS, start, into, CONTACT_EPSILON, mdl, axis, contentMask, NULL );
					for( int j = 0; j < result; j++ )
					{
						ClipTest_ContactCRC( crc, contacts[j] );
						onProbe |= contacts[j].id > 0;
					}
					break;
				}
				case TEST_CONTENTS:
					result = Contents( start, mdl, axis, contentMask, NULL );
					break;
				default:
				{
					const bool entitiesOnly = random.RandomFloat() < 0.5f;
					if( entitiesOnly )
					{
						TranslationEntities( trace, start, end, mdl, axis, contentMask, NULL );
						result = trace.fraction < 1.0f;
						onProbe = result != 0;
					}
					else
					{
						result = Translation( trace, start, end, mdl, axis, contentMask, NULL );
					}
					break;
				}
			}

			CRC32_UpdateChecksum( crc, &result, sizeof( result ) );
			if( test != TEST_CONTACTS && test != TEST_CONTENTS )
			{
				CRC32_UpdateChecksum( crc, &trace.fraction, sizeof( trace.fraction ) );
				CRC32_UpdateChecksum( crc, &trace.endpos, sizeof( trace.endpos ) );
				CRC32_UpdateChecksum( crc, &trace.endAxis, sizeof( trace.endAxis ) );
				if( result )
				{
					ClipTest_ContactCRC( crc, trace.c );
					onProbe |= ClipTest_OnProbe( trace.c, opaque );
				}
			}
			if( pass == 0 && result )
			{
				hits[test]++;
				probeHits[test] += onProbe ? 1 : 0;
			}
		}

		for( int i = 0; i < TEST_NUM; i++ )
		{
			CRC32_FinishChecksum( crcs[pass][i] );
		}
		if( pass == 1 )
		{
			Clip_GetCullCounts( mainPassed, mainActiveCulled, mainDryCulled, mainViolations );
		}
	}
	CRC32_FinishChecksum( inputCRC );

	// WP-CQ1 regression check 1: stack-local TraceBounds across 16 distinct bounds sizes must NEVER grow
	// traceModelCache (saved or unsaved), and must match bit-for-bit across g_clipCull 0, dry-verify, and g_clipCull 1.
	const int savedCacheBefore = idClipModel::GetTraceModelCacheCount();
	const int unsavedCacheBefore = Clip_GetUnsavedTraceModelCacheCount();
	unsigned int tbCRC[3];
	uint64 tbDryPassed = 0, tbDryActive = 0, tbDryCulled = 0, tbDryViolations = 0;
	uint64 tbActPassed = 0, tbActActive = 0, tbActDry = 0, tbActViolations = 0;
	for( int tbPass = 0; tbPass < 3; tbPass++ )
	{
		if( tbPass == 0 )
		{
			g_clipCull.SetInteger( 0 );
			g_clipCullVerify.SetBool( false );
		}
		else if( tbPass == 1 )
		{
			g_clipCull.SetInteger( 0 );
			g_clipCullVerify.SetBool( true );
			Clip_SetCullCounts( 0, 0, 0, 0 );
		}
		else
		{
			g_clipCull.SetInteger( 1 );
			g_clipCullVerify.SetBool( true );
			Clip_SetCullCounts( 0, 0, 0, 0 );
		}

		CRC32_InitChecksum( tbCRC[tbPass] );
		idRandom2 tbRand( ( unsigned int )seed ^ 0x13579BDFU );
		for( int k = 0; k < 16; k++ )
		{
			const idClipModel* targetProbe = scene.probes[k % numNear];
			const idVec3 aim = ClipTest_Point( tbRand, targetProbe->GetAbsBounds() );
			const idVec3 dir = ClipTest_Dir( tbRand );
			const idVec3 tbStart = aim - dir * 192.0f;
			const idVec3 tbEnd = aim + dir * 192.0f;
			const idBounds tbBounds(
				idVec3( -3.1875f - k * 1.125f, -4.3125f - k * 0.875f, -2.5625f - ( k & 3 ) * 1.25f ),
				idVec3( 5.6875f + k * 0.9375f, 6.1875f + k * 1.3125f, 9.8125f + k * 2.125f ) );
			const int tbMask = clipTestMasks[k % NUM_CLIP_TEST_MASKS];

			trace_t tbTrace;
			memset( &tbTrace, 0, sizeof( tbTrace ) );
			const int tbHit = TraceBounds( tbTrace, tbStart, tbEnd, tbBounds, tbMask, NULL ) ? 1 : 0;
			CRC32_UpdateChecksum( tbCRC[tbPass], &tbHit, sizeof( tbHit ) );
			CRC32_UpdateChecksum( tbCRC[tbPass], &tbTrace.fraction, sizeof( tbTrace.fraction ) );
			CRC32_UpdateChecksum( tbCRC[tbPass], &tbTrace.endpos, sizeof( tbTrace.endpos ) );
			CRC32_UpdateChecksum( tbCRC[tbPass], &tbTrace.endAxis, sizeof( tbTrace.endAxis ) );
			if( tbHit )
			{
				ClipTest_ContactCRC( tbCRC[tbPass], tbTrace.c );
			}
		}
		CRC32_FinishChecksum( tbCRC[tbPass] );
		if( tbPass == 1 )
		{
			Clip_GetCullCounts( tbDryPassed, tbDryActive, tbDryCulled, tbDryViolations );
		}
		else if( tbPass == 2 )
		{
			Clip_GetCullCounts( tbActPassed, tbActActive, tbActDry, tbActViolations );
		}
	}
	const int savedCacheAfter = idClipModel::GetTraceModelCacheCount();
	const int unsavedCacheAfter = Clip_GetUnsavedTraceModelCacheCount();
	const bool traceBoundsNoLeak = ( savedCacheAfter == savedCacheBefore ) && ( unsavedCacheAfter == unsavedCacheBefore );
	const bool traceBoundsParity = ( tbCRC[0] == tbCRC[1] ) && ( tbCRC[0] == tbCRC[2] );
	const uint64 traceBoundsViolations = tbDryViolations + tbActViolations;

	movers.DeleteContents( true );
	const int numProbes = scene.probes.Num();
	const int numRender = scene.renderHandles.Num();
	EndTest( scene );

	// WP-CQ1 regression check 2: scaled (non-orthonormal axis) candidates must bypass slab culling safely.
	// Includes a 0.5x scaled probe whose CM Transpose() collides at 2.0x (larger than world absBounds):
	// the diagonal ray (-24, 5, 0) -> (16, 25, 0) misses absBounds [-6, 6]^3 but hits CM at fraction 0.0875.
	unsigned int scaledCRC[2];
	uint64 scaledPassed = 0, scaledActiveCulled = 0, scaledDryCulled = 0, scaledViolations = 0;
	bool scaledTrapHit = false;
	{
		clipTestScene_t scaledScene;
		idTraceModel scaledBox10;
		scaledBox10.SetupBox( idBounds( idVec3( -10.0f, -10.0f, -10.0f ), idVec3( 10.0f, 10.0f, 10.0f ) ) );
		idTraceModel scaledBox12;
		scaledBox12.SetupBox( idBounds( idVec3( -12.0f, -12.0f, -12.0f ), idVec3( 12.0f, 12.0f, 12.0f ) ) );

		const idMat3 rot45 = idRotation( vec3_origin, idVec3( 0.0f, 0.0f, 1.0f ), 45.0f ).ToMat3();
		const idMat3 scaleHalf = mat3_identity * 0.5f;
		const idMat3 scaleDoubleRot = rot45 * 2.0f;
		idMat3 scaleNonUniform = rot45;
		scaleNonUniform[0] *= 0.5f;
		scaleNonUniform[1] *= 1.5f;
		scaleNonUniform[2] *= 0.75f;

		const idVec3 scaledOrigins[3] =
		{
			idVec3( 0.0f, 0.0f, 0.0f ),
			idVec3( 256.0f, 0.0f, 0.0f ),
			idVec3( 512.0f, 0.0f, 0.0f )
		};
		const idMat3 scaledAxes[3] = { scaleHalf, scaleDoubleRot, scaleNonUniform };

		for( int p = 0; p < 3; p++ )
		{
			idClipModel* sp = new( TAG_PHYSICS_CLIP ) idClipModel( ( p == 2 ) ? scaledBox12 : scaledBox10, false );
			sp->SetContents( CONTENTS_SOLID );
			ClipTest_AddProbe( scaledScene, sp, scaledOrigins[p], scaledAxes[p] );
		}

		idTraceModel scaledMoverTrm;
		scaledMoverTrm.SetupBox( idBounds( idVec3( -4.0f, -4.0f, -4.0f ), idVec3( 4.0f, 4.0f, 4.0f ) ) );
		idClipModel scaledMover( scaledMoverTrm, false );

		BeginTest( scaledScene );

		for( int sPass = 0; sPass < 2; sPass++ )
		{
			if( sPass == 0 )
			{
				g_clipCull.SetInteger( 0 );
				g_clipCullVerify.SetBool( false );
			}
			else
			{
				g_clipCull.SetInteger( 1 );
				g_clipCullVerify.SetBool( true );
				Clip_SetCullCounts( 0, 0, 0, 0 );
			}

			CRC32_InitChecksum( scaledCRC[sPass] );

			// Exact 0.5x Transpose() trap ray (skips world via TranslationEntities so map brushes never block it)
			trace_t trapTrace;
			memset( &trapTrace, 0, sizeof( trapTrace ) );
			TranslationEntities( trapTrace, idVec3( -24.0f, 5.0f, 0.0f ), idVec3( 16.0f, 25.0f, 0.0f ), NULL, mat3_identity, CONTENTS_SOLID, NULL );
			const int trapHit = ( trapTrace.fraction < 1.0f ) ? 1 : 0;
			if( sPass == 1 )
			{
				scaledTrapHit = ( trapHit != 0 );
			}
			CRC32_UpdateChecksum( scaledCRC[sPass], &trapHit, sizeof( trapHit ) );
			CRC32_UpdateChecksum( scaledCRC[sPass], &trapTrace.fraction, sizeof( trapTrace.fraction ) );
			CRC32_UpdateChecksum( scaledCRC[sPass], &trapTrace.endpos, sizeof( trapTrace.endpos ) );
			if( trapHit )
			{
				ClipTest_ContactCRC( scaledCRC[sPass], trapTrace.c );
			}

			idRandom2 sRand( ( unsigned int )seed ^ 0x2468ACE0U );
			for( int p = 0; p < 3; p++ )
			{
				for( int k = 0; k < 24; k++ )
				{
					const idVec3 offset = ClipTest_Vec( sRand, 14.0f );
					const idVec3 dir = ClipTest_Dir( sRand );
					const idVec3 sStart = scaledOrigins[p] + offset - dir * 64.0f;
					const idVec3 sEnd = scaledOrigins[p] + offset + dir * 64.0f;
					const idClipModel* sMdl = ( ( k & 1 ) != 0 ) ? &scaledMover : NULL;
					const idMat3 sAxis = ( ( k & 2 ) != 0 ) ? rot45 : mat3_identity;

					trace_t sTrace;
					memset( &sTrace, 0, sizeof( sTrace ) );
					int sHit = 0;
					if( ( k & 3 ) == 3 )
					{
						sHit = TraceBounds( sTrace, sStart, sEnd, scaledMoverTrm.bounds, CONTENTS_SOLID, NULL ) ? 1 : 0;
					}
					else
					{
						TranslationEntities( sTrace, sStart, sEnd, sMdl, sAxis, CONTENTS_SOLID, NULL );
						sHit = ( sTrace.fraction < 1.0f ) ? 1 : 0;
					}
					CRC32_UpdateChecksum( scaledCRC[sPass], &sHit, sizeof( sHit ) );
					CRC32_UpdateChecksum( scaledCRC[sPass], &sTrace.fraction, sizeof( sTrace.fraction ) );
					CRC32_UpdateChecksum( scaledCRC[sPass], &sTrace.endpos, sizeof( sTrace.endpos ) );
					CRC32_UpdateChecksum( scaledCRC[sPass], &sTrace.endAxis, sizeof( sTrace.endAxis ) );
					if( sHit )
					{
						ClipTest_ContactCRC( scaledCRC[sPass], sTrace.c );
					}
				}
			}
			CRC32_FinishChecksum( scaledCRC[sPass] );
			if( sPass == 1 )
			{
				Clip_GetCullCounts( scaledPassed, scaledActiveCulled, scaledDryCulled, scaledViolations );
			}
		}

		EndTest( scaledScene );
	}

	// WP-CQ1 regression check 3 (Fable M1): rotated candidate inside Motion (rotation-inflated gather).
	// Moving 32-unit cube from (-25, -80, 17.2) to (0, 0, 16.2) rotating 15 deg about Z vs a small 45-deg rotated
	// brush whose top face lies in z = 0 around (21, 0). Stage 1 world-AABB previously false-culled this hit.
	// Note: idClip::Motion returns true on hit while setting results.fraction = Max(translational, rotational).
	unsigned int motionTrapCRC[2];
	uint64 motionTrapPassed = 0, motionTrapActiveCulled = 0, motionTrapDryCulled = 0, motionTrapViolations = 0;
	bool motionTrapHit = false;
	{
		clipTestScene_t motionScene;
		const idVec3 emptyOff( 0.0f, 0.0f, 50000.0f );
		idTraceModel brushTrm;
		brushTrm.SetupBox( idBounds( idVec3( -2.0f, -2.0f, -2.0f ), idVec3( 2.0f, 2.0f, 0.0f ) ) );
		const idMat3 rot45 = idRotation( vec3_origin, idVec3( 0.0f, 0.0f, 1.0f ), 45.0f ).ToMat3();
		idClipModel* brushProbe = new( TAG_PHYSICS_CLIP ) idClipModel( brushTrm, false );
		brushProbe->SetContents( CONTENTS_SOLID );
		ClipTest_AddProbe( motionScene, brushProbe, idVec3( 21.0f, 0.0f, 0.0f ) + emptyOff, rot45 );

		idTraceModel cubeTrm;
		cubeTrm.SetupBox( idBounds( idVec3( -16.0f, -16.0f, -16.0f ), idVec3( 16.0f, 16.0f, 16.0f ) ) );
		idClipModel cubeMover( cubeTrm, false );
		const idVec3 motionStart = idVec3( -25.0f, -80.0f, 17.2f ) + emptyOff;
		const idVec3 motionEnd = idVec3( 0.0f, 0.0f, 16.2f ) + emptyOff;
		const idRotation rot15( motionStart, idVec3( 0.0f, 0.0f, 1.0f ), 15.0f );

		BeginTest( motionScene );
		for( int mPass = 0; mPass < 2; mPass++ )
		{
			if( mPass == 0 )
			{
				g_clipCull.SetInteger( 0 );
				g_clipCullVerify.SetBool( false );
			}
			else
			{
				g_clipCull.SetInteger( 1 );
				g_clipCullVerify.SetBool( true );
				Clip_SetCullCounts( 0, 0, 0, 0 );
			}

			CRC32_InitChecksum( motionTrapCRC[mPass] );
			trace_t mTrace;
			memset( &mTrace, 0, sizeof( mTrace ) );
			const int mHit = Motion( mTrace, motionStart, motionEnd, rot15, &cubeMover, mat3_identity, CONTENTS_SOLID, NULL ) ? 1 : 0;
			if( mPass == 1 )
			{
				motionTrapHit = ( mHit != 0 ) && ( mTrace.c.id == 1 );
			}
			CRC32_UpdateChecksum( motionTrapCRC[mPass], &mHit, sizeof( mHit ) );
			CRC32_UpdateChecksum( motionTrapCRC[mPass], &mTrace.fraction, sizeof( mTrace.fraction ) );
			CRC32_UpdateChecksum( motionTrapCRC[mPass], &mTrace.endpos, sizeof( mTrace.endpos ) );
			CRC32_UpdateChecksum( motionTrapCRC[mPass], &mTrace.endAxis, sizeof( mTrace.endAxis ) );
			if( mHit )
			{
				ClipTest_ContactCRC( motionTrapCRC[mPass], mTrace.c );
			}
			CRC32_FinishChecksum( motionTrapCRC[mPass] );
			if( mPass == 1 )
			{
				Clip_GetCullCounts( motionTrapPassed, motionTrapActiveCulled, motionTrapDryCulled, motionTrapViolations );
			}
		}
		EndTest( motionScene );
	}

	// WP-CQ1 regression check 4 (Carbon MAJOR-2): offset local bounds [10000..10020] under near-unit scaled axes
	// (0.9996x, 0.99996x, and 30-deg rotated * 0.99996x) must never suffer Stage 1 forward-vs-Transpose false culls.
	unsigned int offsetScaleCRC[2];
	uint64 offsetScalePassed = 0, offsetScaleActiveCulled = 0, offsetScaleDryCulled = 0, offsetScaleViolations = 0;
	bool offsetTrapHit = false;
	{
		clipTestScene_t offsetScene;
		idTraceModel offsetBox;
		offsetBox.SetupBox( idBounds( idVec3( 10000.0f, -10.0f, -10.0f ), idVec3( 10020.0f, 10.0f, 10.0f ) ) );
		const idMat3 rot30 = idRotation( vec3_origin, idVec3( 0.0f, 0.0f, 1.0f ), 30.0f ).ToMat3();
		const idMat3 offsetAxes[3] =
		{
			mat3_identity * 0.9996f,
			mat3_identity * 0.99996f,
			rot30 * 0.99996f
		};
		for( int p = 0; p < 3; p++ )
		{
			idClipModel* op = new( TAG_PHYSICS_CLIP ) idClipModel( offsetBox, false );
			op->SetContents( CONTENTS_SOLID );
			ClipTest_AddProbe( offsetScene, op, vec3_origin, offsetAxes[p] );
		}

		BeginTest( offsetScene );
		for( int oPass = 0; oPass < 2; oPass++ )
		{
			if( oPass == 0 )
			{
				g_clipCull.SetInteger( 0 );
				g_clipCullVerify.SetBool( false );
			}
			else
			{
				g_clipCull.SetInteger( 1 );
				g_clipCullVerify.SetBool( true );
				Clip_SetCullCounts( 0, 0, 0, 0 );
			}

			CRC32_InitChecksum( offsetScaleCRC[oPass] );
			const idVec3 rayStart( 10016.0f, -20.0f, 0.0f );
			const idVec3 rayEnd( 10026.0f, 20.0f, 0.0f );
			const idVec3 rays[2][2] =
			{
				{ rayStart, rayEnd },
				{ rayStart * rot30, rayEnd * rot30 }
			};
			int hitsFound = 0;
			for( int r = 0; r < 2; r++ )
			{
				trace_t oTrace;
				memset( &oTrace, 0, sizeof( oTrace ) );
				TranslationEntities( oTrace, rays[r][0], rays[r][1], NULL, mat3_identity, CONTENTS_SOLID, NULL );
				const int oHit = ( oTrace.fraction < 1.0f ) ? 1 : 0;
				hitsFound += oHit;
				CRC32_UpdateChecksum( offsetScaleCRC[oPass], &oHit, sizeof( oHit ) );
				CRC32_UpdateChecksum( offsetScaleCRC[oPass], &oTrace.fraction, sizeof( oTrace.fraction ) );
				CRC32_UpdateChecksum( offsetScaleCRC[oPass], &oTrace.endpos, sizeof( oTrace.endpos ) );
				if( oHit )
				{
					ClipTest_ContactCRC( offsetScaleCRC[oPass], oTrace.c );
				}
			}
			if( oPass == 1 )
			{
				offsetTrapHit = ( hitsFound == 2 );
			}
			CRC32_FinishChecksum( offsetScaleCRC[oPass] );
			if( oPass == 1 )
			{
				Clip_GetCullCounts( offsetScalePassed, offsetScaleActiveCulled, offsetScaleDryCulled, offsetScaleViolations );
			}
		}
		EndTest( offsetScene );
	}

	// Regression check #5: Option 1 per-scale collision models use orthonormal axes so WP-CQ1 Stage 1 & Stage 2
	// actively cull misses with zero violations while hits match exact scaled geometry.
	unsigned int opt1ScaleCRC[2] = { 0, 0 };
	uint64 opt1ScalePassed = 0, opt1ScaleActiveCulled = 0, opt1ScaleDryCulled = 0, opt1ScaleViolations = 0;
	bool opt1ScaleHitsOk = false;
	{
		clipTestScene_t opt1Scene;
		const idMat3 rot45 = idAngles( 0.0f, 45.0f, 0.0f ).ToMat3();
		idTraceModel halfBox, wideBox;
		halfBox.SetupBox( idBounds( idVec3( -8.0f, -8.0f, -8.0f ), idVec3( 8.0f, 8.0f, 8.0f ) ) );
		wideBox.SetupBox( idBounds( idVec3( -32.0f, -16.0f, -16.0f ), idVec3( 32.0f, 16.0f, 16.0f ) ) );

		idClipModel* pUnrot = new( TAG_PHYSICS_CLIP ) idClipModel( halfBox, false );
		pUnrot->SetContents( CONTENTS_SOLID );
		ClipTest_AddProbe( opt1Scene, pUnrot, idVec3( 0.0f, 0.0f, 0.0f ), mat3_identity );

		idClipModel* pRot = new( TAG_PHYSICS_CLIP ) idClipModel( wideBox, false );
		pRot->SetContents( CONTENTS_SOLID );
		ClipTest_AddProbe( opt1Scene, pRot, idVec3( 128.0f, 0.0f, 0.0f ), rot45 );

		// If test_gltf2_models Suzanne scaled CM is ALREADY loaded, include it (never load new CMs on retail maps)
		bool hasScaledSuzanne = false;
		const int nCm = collisionModelManager->GetNumModels();
		for( int h = 1; h < nCm; h++ )
		{
			const char* nm = collisionModelManager->GetModelName( h );
			if( nm != NULL && idStr::Icmp( nm, "models/mapobjects/lofi/suzanne/suzanne.glb?scale=2,1,1" ) == 0 )
			{
				hasScaledSuzanne = true;
				break;
			}
		}
		idClipModel* pSuz = NULL;
		if( hasScaledSuzanne )
		{
			pSuz = new( TAG_PHYSICS_CLIP ) idClipModel( "models/mapobjects/lofi/suzanne/suzanne.glb?scale=2,1,1" );
			pSuz->SetContents( CONTENTS_SOLID );
			ClipTest_AddProbe( opt1Scene, pSuz, idVec3( 256.0f, 0.0f, 0.0f ), rot45 );
		}

		BeginTest( opt1Scene );
		for( int sPass = 0; sPass < 2; sPass++ )
		{
			if( sPass == 0 )
			{
				g_clipCull.SetInteger( 0 );
				g_clipCullVerify.SetBool( false );
			}
			else
			{
				g_clipCull.SetInteger( 1 );
				g_clipCullVerify.SetBool( true );
				Clip_SetCullCounts( 0, 0, 0, 0 );
			}

			CRC32_InitChecksum( opt1ScaleCRC[sPass] );
			// 2 direct hits + 2 corner misses:
			//   rays[2] AABB [-20,-6]x[6,20] overlaps pUnrot absBounds [-9,9]^2 while diagonal y-x=26 misses Stage 1 padded [-10,10]^2 -> exercises Stage 1
			//   rays[3] overlaps 45-deg rotated pRot absBounds corner while missing its local OBB -> exercises Stage 2
			const idVec3 rays[4][2] =
			{
				{ idVec3( -32.0f, 0.0f, 0.0f ), idVec3( 32.0f, 0.0f, 0.0f ) },
				{ idVec3( 128.0f, 64.0f, 0.0f ), idVec3( 128.0f, -64.0f, 0.0f ) },
				{ idVec3( -20.0f, 6.0f, 0.0f ), idVec3( -6.0f, 20.0f, 0.0f ) },
				{ idVec3( 128.0f - 30.0f, 30.0f, 0.0f ), idVec3( 128.0f - 20.0f, 30.0f, 0.0f ) }
			};
			int hitsFound = 0;
			bool unitNormals = true;
			for( int r = 0; r < 4; r++ )
			{
				trace_t tr;
				memset( &tr, 0, sizeof( tr ) );
				TranslationEntities( tr, rays[r][0], rays[r][1], NULL, mat3_identity, CONTENTS_SOLID, NULL );
				const int didHit = ( tr.fraction < 1.0f ) ? 1 : 0;
				hitsFound += didHit;
				if( didHit && idMath::Fabs( tr.c.normal.Length() - 1.0f ) > 1e-4f )
				{
					unitNormals = false;
				}
				CRC32_UpdateChecksum( opt1ScaleCRC[sPass], &didHit, sizeof( didHit ) );
				CRC32_UpdateChecksum( opt1ScaleCRC[sPass], &tr.fraction, sizeof( tr.fraction ) );
				CRC32_UpdateChecksum( opt1ScaleCRC[sPass], &tr.endpos, sizeof( tr.endpos ) );
				if( didHit )
				{
					ClipTest_ContactCRC( opt1ScaleCRC[sPass], tr.c );
				}
			}
			if( hasScaledSuzanne && pSuz != NULL )
			{
				// Direct hit + corner-miss inside pSuz's 45-deg rotated absBounds (exercises Stage 2 on a live ?scale= CM)
				const idBounds suzAbs = pSuz->GetAbsBounds();
				const idVec3 suzCenter = suzAbs.GetCenter();
				const idVec3 suzCornerA( suzAbs[0].x + 1.0f, suzAbs[1].y - 4.0f, suzCenter.z );
				const idVec3 suzCornerB( suzAbs[0].x + 4.0f, suzAbs[1].y - 1.0f, suzCenter.z );
				const idVec3 suzRays[2][2] =
				{
					{ idVec3( suzCenter.x, suzCenter.y + 128.0f, suzCenter.z ), idVec3( suzCenter.x, suzCenter.y - 128.0f, suzCenter.z ) },
					{ suzCornerA, suzCornerB }
				};
				for( int sr = 0; sr < 2; sr++ )
				{
					trace_t tr;
					memset( &tr, 0, sizeof( tr ) );
					TranslationEntities( tr, suzRays[sr][0], suzRays[sr][1], NULL, mat3_identity, CONTENTS_SOLID, NULL );
					const int didHit = ( tr.fraction < 1.0f ) ? 1 : 0;
					hitsFound += didHit;
					if( sr == 0 && ( !didHit || idMath::Fabs( tr.c.normal.Length() - 1.0f ) > 1e-4f ) )
					{
						unitNormals = false;
					}
					CRC32_UpdateChecksum( opt1ScaleCRC[sPass], &didHit, sizeof( didHit ) );
					CRC32_UpdateChecksum( opt1ScaleCRC[sPass], &tr.fraction, sizeof( tr.fraction ) );
					CRC32_UpdateChecksum( opt1ScaleCRC[sPass], &tr.endpos, sizeof( tr.endpos ) );
					if( didHit )
					{
						ClipTest_ContactCRC( opt1ScaleCRC[sPass], tr.c );
					}
				}
			}
			CRC32_FinishChecksum( opt1ScaleCRC[sPass] );
			if( sPass == 1 )
			{
				const int expectedHits = hasScaledSuzanne ? 3 : 2;
				Clip_GetCullCounts( opt1ScalePassed, opt1ScaleActiveCulled, opt1ScaleDryCulled, opt1ScaleViolations );
				const uint64 minExpectedCulls = hasScaledSuzanne ? 3ULL : 2ULL;
				opt1ScaleHitsOk = ( hitsFound == expectedHits ) && unitNormals && ( opt1ScaleActiveCulled >= minExpectedCulls );
			}
		}
		EndTest( opt1Scene );
	}

	g_clipCull.SetInteger( savedClipCull );
	g_clipCullVerify.SetBool( savedClipCullVerify );

	const bool cullMatches = memcmp( crcs[0], crcs[1], sizeof( crcs[0] ) ) == 0;
	const bool wrapMatches = memcmp( crcs[0], crcs[2], sizeof( crcs[0] ) ) == 0;
	const bool mainBucketsOk = ( mainDryCulled == 0 );
	const bool traceBoundsBucketsOk = ( tbDryActive == 0 ) && ( tbActDry == 0 ) && ( tbDryPassed == tbActPassed ) && ( tbDryCulled == tbActActive );
	const bool scaledParity = ( scaledCRC[0] == scaledCRC[1] );
	const bool scaledGuardOk = ( scaledPassed > 0 ) && ( scaledActiveCulled == 0 ) && ( scaledDryCulled == 0 );
	const bool motionTrapParity = ( motionTrapCRC[0] == motionTrapCRC[1] );
	const bool offsetScaleParity = ( offsetScaleCRC[0] == offsetScaleCRC[1] );
	const bool opt1ScaleParity = ( opt1ScaleCRC[0] == opt1ScaleCRC[1] );
	const bool opt1ScaleCullOk = ( opt1ScaleActiveCulled >= 2 ) && ( opt1ScaleDryCulled == 0 ) && ( opt1ScaleViolations == 0 ) && opt1ScaleHitsOk;
	const bool allPassed = cullMatches && wrapMatches && mainBucketsOk && ( mainViolations == 0 ) &&
						   traceBoundsNoLeak && traceBoundsParity && traceBoundsBucketsOk && ( traceBoundsViolations == 0 ) &&
						   scaledParity && scaledGuardOk && ( scaledViolations == 0 ) && scaledTrapHit &&
						   motionTrapParity && motionTrapHit && ( motionTrapViolations == 0 ) &&
						   offsetScaleParity && offsetTrapHit && ( offsetScaleViolations == 0 ) &&
						   opt1ScaleParity && opt1ScaleCullOk;

	gameLocal.Printf( "clipTraceTest: %s, count %d, seed %d: %d probes ( %d brush models, %d render models, %d past 131072 ), input 0x%08x\n",
					  gameLocal.GetMapName(), count, seed, numProbes, numInline, numRender, numFar, inputCRC );
	for( int i = 0; i < TEST_NUM; i++ )
	{
		const bool rowCullOk = ( crcs[0][i] == crcs[1][i] );
		const bool rowWrapOk = ( crcs[0][i] == crcs[2][i] );
		gameLocal.Printf( "  %-12s %7d cases %7d hit %7d on a probe  digest 0x%08x%s%s\n", testNames[i], cases[i], hits[i], probeHits[i], crcs[0][i],
						  rowCullOk ? "" : "  g_clipCull 1 DIFFERS",
						  rowWrapOk ? "" : "  wrap run DIFFERS" );
	}
	gameLocal.Printf( "  last case: %s from ( %.9g %.9g %.9g ) to ( %.9g %.9g %.9g ): result %d fraction %.9g end ( %.9g %.9g %.9g )\n", testNames[( count - 1 ) % TEST_NUM],
					  start.x, start.y, start.z, end.x, end.y, end.z, result, trace.fraction, trace.endpos.x, trace.endpos.y, trace.endpos.z );
	gameLocal.Printf( "clipTraceTest: digest 0x%08x, g_clipCull parity %s ( passed %llu, culled %llu, violations %llu ), wrap %s\n",
					  CRC32_BlockChecksum( crcs[0], sizeof( crcs[0] ) ), cullMatches ? "equal" : "DIFFERENT",
					  ( unsigned long long )mainPassed, ( unsigned long long )mainActiveCulled, ( unsigned long long )mainViolations,
					  wrapMatches ? "equal" : "DIFFERENT" );
	gameLocal.Printf( "clipTraceTest: TraceBounds cache check: saved %d->%d, unsaved %d->%d, parity %s ( dryCulled %llu, activeCulled %llu, violations %llu ): %s\n",
					  savedCacheBefore, savedCacheAfter, unsavedCacheBefore, unsavedCacheAfter,
					  traceBoundsParity ? "equal" : "DIFFERENT", ( unsigned long long )tbDryCulled, ( unsigned long long )tbActActive,
					  ( unsigned long long )traceBoundsViolations,
					  ( traceBoundsNoLeak && traceBoundsParity && traceBoundsBucketsOk && traceBoundsViolations == 0 ) ? "PASS" : "FAIL" );
	gameLocal.Printf( "clipTraceTest: scaled non-orthonormal probe check: trapHit %d, parity %s ( passed %llu, culled %llu, violations %llu ): %s\n",
					  scaledTrapHit ? 1 : 0, scaledParity ? "equal" : "DIFFERENT",
					  ( unsigned long long )scaledPassed, ( unsigned long long )scaledActiveCulled, ( unsigned long long )scaledViolations,
					  ( scaledParity && scaledGuardOk && scaledViolations == 0 && scaledTrapHit ) ? "PASS" : "FAIL" );
	gameLocal.Printf( "clipTraceTest: Motion rotated-candidate trap (M1): hit %d, parity %s ( passed %llu, culled %llu, violations %llu ): %s\n",
					  motionTrapHit ? 1 : 0, motionTrapParity ? "equal" : "DIFFERENT",
					  ( unsigned long long )motionTrapPassed, ( unsigned long long )motionTrapActiveCulled, ( unsigned long long )motionTrapViolations,
					  ( motionTrapParity && motionTrapHit && motionTrapViolations == 0 ) ? "PASS" : "FAIL" );
	gameLocal.Printf( "clipTraceTest: offset near-unit scale trap (MAJOR-2): hit %d, parity %s ( passed %llu, culled %llu, violations %llu ): %s\n",
					  offsetTrapHit ? 1 : 0, offsetScaleParity ? "equal" : "DIFFERENT",
					  ( unsigned long long )offsetScalePassed, ( unsigned long long )offsetScaleActiveCulled, ( unsigned long long )offsetScaleViolations,
					  ( offsetScaleParity && offsetTrapHit && offsetScaleViolations == 0 ) ? "PASS" : "FAIL" );
	gameLocal.Printf( "clipTraceTest: Option 1 scaled orthonormal probe check: hitsOk %d, parity %s ( passed %llu, culled %llu, violations %llu ): %s\n",
					  opt1ScaleHitsOk ? 1 : 0, opt1ScaleParity ? "equal" : "DIFFERENT",
					  ( unsigned long long )opt1ScalePassed, ( unsigned long long )opt1ScaleActiveCulled, ( unsigned long long )opt1ScaleViolations,
					  ( opt1ScaleParity && opt1ScaleCullOk ) ? "PASS" : "FAIL" );
	gameLocal.Printf( "clipTraceTest: OVERALL %s\n", allPassed ? "PASS" : "FAIL" );

	if( !allPassed )
	{
		gameLocal.Warning( "clipTraceTest: WP-CQ1 verification FAILED (cullMatches=%d wrapMatches=%d mainBuckets=%d mainViol=%llu tbNoLeak=%d tbParity=%d tbBuckets=%d tbViol=%llu scaledParity=%d scaledGuard=%d scaledViol=%llu trapHit=%d motionParity=%d motionHit=%d motionViol=%llu offsetParity=%d offsetHit=%d offsetViol=%llu)",
						   cullMatches ? 1 : 0, wrapMatches ? 1 : 0, mainBucketsOk ? 1 : 0, ( unsigned long long )mainViolations,
						   traceBoundsNoLeak ? 1 : 0, traceBoundsParity ? 1 : 0, traceBoundsBucketsOk ? 1 : 0, ( unsigned long long )traceBoundsViolations,
						   scaledParity ? 1 : 0, scaledGuardOk ? 1 : 0, ( unsigned long long )scaledViolations, scaledTrapHit ? 1 : 0,
						   motionTrapParity ? 1 : 0, motionTrapHit ? 1 : 0, ( unsigned long long )motionTrapViolations,
						   offsetScaleParity ? 1 : 0, offsetTrapHit ? 1 : 0, ( unsigned long long )offsetScaleViolations );
	}
	assert( allPassed );
}

/*
================
idClip::SectorTest

clipSectorTest: what ClipModelsTouchingBounds hands back for probes and bounds of every size, on the planes between sectors,
outside the map and past 131072. The set digest does not depend on the order of the list, the order digest does; both
depend on the depth of the tree (g_clipSectorAuto), which the planes are taken from. Each list is also held against a plain
scan of the probes.
================
*/
void idClip::SectorTest( int count, int seed )
{
	// half sizes; few of the large ones, which are linked into every sector they reach
	static const int NUM_SMALL_SIZES = 5;
	static const float smallSizes[NUM_SMALL_SIZES] = { 1.375f, 7.625f, 16.875f, 33.125f, 65.625f };
	static const float largeSizes[4] = { 513.375f, 2049.625f, 513.375f, 131073.5f };

	if( clipSectors == NULL || gameLocal.entities[ENTITYNUM_WORLD] == NULL )
	{
		gameLocal.Printf( "clipSectorTest: load a map first\n" );
		return;
	}
	count = idMath::ClampInt( 1, 100000, count );

	clipTestScene_t scene;
	idRandom2 random( seed );

	const int NUM_PROBES = 512;
	const int NUM_LARGE = 8;
	for( int i = 0; i < NUM_PROBES; i++ )
	{
		const float size = i < NUM_LARGE ? largeSizes[i & 3] : smallSizes[i % NUM_SMALL_SIZES];
		idTraceModel trm;
		trm.SetupBox( size * 2.0f );
		idClipModel* probe = new( TAG_PHYSICS_CLIP ) idClipModel( trm, false );
		probe->SetContents( clipTestContents[ClipTest_Pick( random, NUM_CLIP_TEST_CONTENTS )] );

		idVec3 origin = ClipTest_Point( random, worldBounds );
		idMat3 axis = mat3_identity;
		const int place = i & 7;
		if( place == 0 )
		{
			// a side of the linked bounds exactly in the plane between two sectors: the real tree's, which the test's repeats
			const clipSector_t& sector = clipSectors[ClipTest_Pick( random, numClipSectors )];
			if( sector.axis != -1 )
			{
				origin[sector.axis] = sector.dist + ClipTest_Sign( random ) * ( size + CM_BOX_EPSILON );
			}
		}
		else if( place == 1 )
		{
			// outside the map
			const int out = ClipTest_Pick( random, 3 );
			const float off = ClipTest_Range( random, 64.0f, 4096.0f );
			const float sign = ClipTest_Sign( random );
			origin[out] = sign > 0.0f ? worldBounds[1][out] + off : worldBounds[0][out] - off;
		}
		else if( place == 2 && ( i & 8 ) )
		{
			// past 131072, at either end
			const int out = ClipTest_Pick( random, 3 );
			const float sign = ClipTest_Sign( random );
			origin[out] = sign * ClipTest_Range( random, 131072.0f, 400000.0f );
		}
		else if( place > 3 )
		{
			axis = ClipTest_Axis( random );
		}
		ClipTest_AddProbe( scene, probe, origin, axis );
		if( ( i & 15 ) == 15 )
		{
			probe->Disable();		// linked, and never handed back
		}
	}
	BeginTest( scene );

	idList<idClipModel*, TAG_PHYSICS_CLIP> touched;
	touched.SetNum( NUM_PROBES );
	int lastCase[NUM_PROBES];		// the case that handed the probe back last
	int missed = 0;
	int wrong = 0;
	int64 handedBack = 0;
	unsigned int orderCRC[2], setCRC[2];

	for( int pass = 0; pass < 2; pass++ )
	{
		touchCount = pass == 0 ? 0 : 0xFFFFFFFFU - count / 2;
		CRC32_InitChecksum( orderCRC[pass] );
		CRC32_InitChecksum( setCRC[pass] );
		for( int i = 0; i < NUM_PROBES; i++ )
		{
			lastCase[i] = -1;
		}

		for( int i = 0; i < count; i++ )
		{
			random.SetSeed( ( unsigned int )seed * 7919U + ( unsigned int )i * 65537U );

			const idClipModel* probe = scene.probes[ClipTest_Pick( random, NUM_PROBES )];
			const bool atProbe = random.RandomFloat() < 0.5f;
			idVec3 center = atProbe ? probe->GetAbsBounds().GetCenter() : ClipTest_Point( random, worldBounds );
			center += ClipTest_Vec( random, 64.0f );
			float extent = ClipTest_Range( random, 1.0f, 256.0f );
			const int kind = ClipTest_Pick( random, 32 );
			if( kind < 4 )
			{
				extent = 0.0f;
			}
			else if( kind < 6 )
			{
				extent = 4096.0f;
			}
			idBounds bounds( center );
			bounds.ExpandSelf( extent );
			if( kind == 6 )
			{
				bounds = worldBounds;
				bounds.ExpandSelf( 8192.0f );
			}
			else if( kind >= 24 )
			{
				// a side, with the epsilon the gather adds, exactly in the plane between two sectors
				const clipSector_t& sector = clipSectors[ClipTest_Pick( random, numClipSectors )];
				if( sector.axis != -1 && kind < 28 )
				{
					bounds[0][sector.axis] = sector.dist + CM_BOX_EPSILON;
					bounds[1][sector.axis] = bounds[0][sector.axis] + extent * 2.0f;
				}
				else if( sector.axis != -1 )
				{
					bounds[1][sector.axis] = sector.dist - CM_BOX_EPSILON;
					bounds[0][sector.axis] = bounds[1][sector.axis] - extent * 2.0f;
				}
			}
			const int contentMask = clipTestMasks[ClipTest_Pick( random, NUM_CLIP_TEST_MASKS )];

			const int num = ClipModelsTouchingBounds( bounds, contentMask, touched.Ptr(), NUM_PROBES );
			CRC32_UpdateChecksum( orderCRC[pass], &num, sizeof( num ) );
			CRC32_UpdateChecksum( setCRC[pass], &num, sizeof( num ) );
			for( int j = 0; j < num; j++ )
			{
				const int id = touched[j]->GetId();
				CRC32_UpdateChecksum( orderCRC[pass], &id, sizeof( id ) );
				if( lastCase[id - 1] == i )
				{
					wrong++;		// in the list twice
				}
				lastCase[id - 1] = i;
			}
			handedBack += num;

			// the same test on every probe, in the order of their ids
			idBounds expanded;
			expanded[0] = bounds[0] - vec3_boxEpsilon;
			expanded[1] = bounds[1] + vec3_boxEpsilon;
			for( int j = 0; j < NUM_PROBES; j++ )
			{
				const idClipModel* check = scene.probes[j];
				const bool expected = check->IsEnabled() && ( check->GetContents() & contentMask ) != 0 && check->GetAbsBounds().IntersectsBounds( expanded );
				const bool got = lastCase[j] == i;
				missed += expected && !got ? 1 : 0;
				wrong += got && !expected ? 1 : 0;
				if( got )
				{
					CRC32_UpdateChecksum( setCRC[pass], &j, sizeof( j ) );
				}
			}
		}
		CRC32_FinishChecksum( orderCRC[pass] );
		CRC32_FinishChecksum( setCRC[pass] );
	}

	// CQ2: dynamic mutation parity pass (after the baseline digests above so their CRCs stay untouched).
	// Exercises unlinks, relinks (growth + compaction + drain), Enable/Disable, SetContents, SetOwner,
	// Translate, and touchCount wraparound; checks exact pointer order and CENSUS counts against legacy walk.
	int packChecks = 0;
	int packDiffs = 0;
	{
		idList<idClipModel*, TAG_PHYSICS_CLIP> legacyList;
		idList<idClipModel*, TAG_PHYSICS_CLIP> packedList;
		legacyList.SetNum( NUM_PROBES );
		packedList.SetNum( NUM_PROBES );
		idRandom2 mutRandom( ( unsigned int )seed ^ 0x5A5A5A5AU );
		const int MUT_STEPS = 256;
		const idVec3 clusterCenter = worldBounds.GetCenter();

		for( int step = 0; step < MUT_STEPS; step++ )
		{
			if( ( step & 31 ) == 0 )
			{
				for( int i = NUM_LARGE; i < 64 && i < NUM_PROBES; i++ )
				{
					const idVec3 pos = clusterCenter + ClipTest_Vec( mutRandom, 32.0f );
					const idMat3 axis = ClipTest_Axis( mutRandom );
					scene.probes[i]->Link( *this, gameLocal.entities[ENTITYNUM_WORLD], scene.probes[i]->GetId(), pos, axis );
				}
			}
			else
			{
				for( int i = NUM_LARGE; i < 64 && i < NUM_PROBES; i++ )
				{
					if( scene.probes[i]->IsLinked() )
					{
						scene.probes[i]->Link( *this );
					}
				}
			}

			if( step == MUT_STEPS / 2 )
			{
				touchCount = 0xFFFFFFFFU - 4;
			}

			for( int m = 0; m < 8; m++ )
			{
				const int idx = NUM_LARGE + ClipTest_Pick( mutRandom, NUM_PROBES - NUM_LARGE );
				idClipModel* const p = scene.probes[idx];
				const int op = ClipTest_Pick( mutRandom, 9 );
				switch( op )
				{
					case 0:
						p->Unlink();
						break;
					case 1:
					case 2:
					{
						const idVec3 pos = ( idx < 64 ) ? ( clusterCenter + ClipTest_Vec( mutRandom, 48.0f ) ) : ClipTest_Point( mutRandom, worldBounds );
						const idMat3 axis = ClipTest_Axis( mutRandom );
						p->Link( *this, gameLocal.entities[ENTITYNUM_WORLD], p->GetId(), pos, axis );
						break;
					}
					case 3:
						p->Disable();
						break;
					case 4:
						p->Enable();
						break;
					case 5:
						p->SetContents( clipTestContents[ClipTest_Pick( mutRandom, NUM_CLIP_TEST_CONTENTS )] );
						break;
					case 6:
						p->SetContents( 0 );
						break;
					case 7:
						p->Translate( ClipTest_Vec( mutRandom, 16.0f ) );
						p->Link( *this );
						break;
					default:
						p->SetOwner( ( m & 1 ) ? gameLocal.entities[ENTITYNUM_WORLD] : NULL );
						break;
				}
			}

			if( ( step & 31 ) == 31 )
			{
				for( int i = NUM_LARGE; i < 64 && i < NUM_PROBES; i++ )
				{
					scene.probes[i]->Unlink();
				}
			}

			const idVec3 qCenter = ( step & 1 ) ? ( clusterCenter + ClipTest_Vec( mutRandom, 64.0f ) ) : ClipTest_Point( mutRandom, worldBounds );
			idBounds qBounds( qCenter );
			qBounds.ExpandSelf( ClipTest_Range( mutRandom, 8.0f, 512.0f ) );
			const int qMask = clipTestMasks[ClipTest_Pick( mutRandom, NUM_CLIP_TEST_MASKS )];

			listParms_t legParms;
			legParms.bounds[0] = qBounds[0] - vec3_boxEpsilon;
			legParms.bounds[1] = qBounds[1] + vec3_boxEpsilon;
			legParms.contentMask = qMask;
			legParms.list = legacyList.Ptr();
			legParms.count = 0;
			legParms.maxCount = NUM_PROBES;
			legParms.nodes = legParms.sectors = legParms.links = legParms.repeats = 0;

			listParms_t packParms = legParms;
			packParms.list = packedList.Ptr();

			AdvanceTouchCount();
			ClipModelsTouchingBounds_r< true >( clipSectors, legParms );
			AdvanceTouchCount();
			ClipModelsTouchingBoundsPacked_r< true >( clipSectors, packParms );

			packChecks++;
			bool match = ( legParms.count == packParms.count ) &&
						 ( legParms.nodes == packParms.nodes ) &&
						 ( legParms.sectors == packParms.sectors ) &&
						 ( legParms.links == packParms.links ) &&
						 ( legParms.repeats == packParms.repeats );
			if( match )
			{
				for( int j = 0; j < legParms.count; j++ )
				{
					if( legacyList[j] != packedList[j] )
					{
						match = false;
						break;
					}
				}
			}
			if( !match )
			{
				packDiffs++;
			}
		}
	}

	const int numSectors = numClipSectors;
	EndTest( scene );

	const bool repeats = orderCRC[0] == orderCRC[1] && setCRC[0] == setCRC[1];
	gameLocal.Printf( "clipSectorTest: %s, count %d, seed %d: %d probes in %d sectors and nodes ( depth %d ), %.2f handed back a gather\n",
					  gameLocal.GetMapName(), count, seed, NUM_PROBES, numSectors, sectorDepth, ( double )handedBack / ( 2.0 * count ) );
	gameLocal.Printf( "clipSectorTest: set digest 0x%08x, order digest 0x%08x, second run %s; against a plain scan %d missed, %d wrong: %s\n",
					  setCRC[0], orderCRC[0], repeats ? "equal" : "DIFFERENT", missed, wrong, repeats && missed == 0 && wrong == 0 ? "PASS" : "FAIL" );
	gameLocal.Printf( "clipSectorTest: pack parity %d gathers (links, unlinks, enable/disable, contents, wrap): %d diffs: %s\n",
					  packChecks, packDiffs, packDiffs == 0 ? "PASS" : "FAIL" );
}

/*
===============================================================================

	WP-CQ4: 8-Thread Parallel Collision Stress & Bit-Exact Determinism Harness

===============================================================================
*/

static bool ClipParallel_ContactBitsEqual( const contactInfo_t& a, const contactInfo_t& b )
{
	return memcmp( &a.type, &b.type, sizeof( a.type ) ) == 0 &&
		   memcmp( &a.point, &b.point, sizeof( a.point ) ) == 0 &&
		   memcmp( &a.normal, &b.normal, sizeof( a.normal ) ) == 0 &&
		   memcmp( &a.dist, &b.dist, sizeof( a.dist ) ) == 0 &&
		   memcmp( &a.contents, &b.contents, sizeof( a.contents ) ) == 0 &&
		   memcmp( &a.material, &b.material, sizeof( a.material ) ) == 0 &&
		   memcmp( &a.modelFeature, &b.modelFeature, sizeof( a.modelFeature ) ) == 0 &&
		   memcmp( &a.trmFeature, &b.trmFeature, sizeof( a.trmFeature ) ) == 0 &&
		   memcmp( &a.entityNum, &b.entityNum, sizeof( a.entityNum ) ) == 0 &&
		   memcmp( &a.id, &b.id, sizeof( a.id ) ) == 0;
}

static bool ClipParallel_TraceBitsEqual( const trace_t& a, const trace_t& b, bool hitValid )
{
	if( memcmp( &a.fraction, &b.fraction, sizeof( a.fraction ) ) != 0 ||
		memcmp( &a.endpos, &b.endpos, sizeof( a.endpos ) ) != 0 ||
		memcmp( &a.endAxis, &b.endAxis, sizeof( a.endAxis ) ) != 0 )
	{
		return false;
	}
	if( hitValid )
	{
		return ClipParallel_ContactBitsEqual( a.c, b.c );
	}
	return true;
}

// WP-CQ4 (O1-3): Sync worker thread SSE FTZ/DAZ control bits to match main-thread baseline.
struct clipParallelMxcsrScope_t
{
#if defined( USE_INTRINSICS_SSE )
	unsigned int savedMxcsr;
	explicit clipParallelMxcsrScope_t( unsigned int targetMxcsr )
	{
		savedMxcsr = _mm_getcsr();
		_mm_setcsr( ( targetMxcsr & ~0x3Fu ) | ( savedMxcsr & 0x3Fu ) );
	}
	~clipParallelMxcsrScope_t()
	{
		_mm_setcsr( savedMxcsr );
	}
#else
	explicit clipParallelMxcsrScope_t( unsigned int ) {}
#endif
};

/*
================
idClip::ParallelTest

clipParallelTest [count] [seed] [threads]:
  1) Mixed-Query Multi-Thread Bit-Exact Parity (Gate CQ4-B):
     Translation (point + box trm + rotated trm), TraceBounds (stack-local TRM),
     Rotation, Motion, Contents, Contacts, and GetModelContactFeature across world BSP,
     brush models, StaticPropTable rows, temporary multi-clipModel ragdoll/shard probes
     (with touchSlot free-list recycling & dynamic maxTouchSlot + 1 buffer sizing), and
     linked render models.
  2) Hazard 7 Single Animated Actor Simultaneous Multi-Thread Stress (Contract 5.3):
     - Subtest A (Prepared): 8 threads x 256 simultaneous rays against one animated actor,
       verifying bit-identical trace_t (incl. limb/headshot joint c.id), zero touch->id
       mutation (Hazard 3), and zero deferredRenderTrace.
     - Subtest B (Unprepared Worker-Defer): forces callback state unprepared on main thread,
       launches 8 simultaneous workers, asserts all workers cleanly set deferredRenderTrace
       with zero mutation/race, then verifies serial fallback produces bit-identical hit.
================
*/
void idClip::ParallelTest( int count, int seed, int numThreads )
{
	if( clipSectors == NULL || gameLocal.entities[ENTITYNUM_WORLD] == NULL || gameRenderWorld == NULL )
	{
		gameLocal.Printf( "clipParallelTest: load a map first\n" );
		return;
	}

	count = idMath::ClampInt( 1, 100000, count );
	numThreads = idMath::ClampInt( 1, 32, numThreads );

	enum parallelQueryKind_t
	{
		PQ_TRANSLATION_POINT = 0,
		PQ_TRANSLATION_BOX,
		PQ_TRANSLATION_ROTATED,
		PQ_TRACE_BOUNDS,
		PQ_ROTATION,
		PQ_MOTION,
		PQ_CONTENTS,
		PQ_CONTACTS,
		PQ_NUM
	};
	static const char* kindNames[PQ_NUM] =
	{
		"Translation(point)",
		"Translation(box)",
		"Translation(rot)",
		"TraceBounds",
		"Rotation",
		"Motion",
		"Contents",
		"Contacts"
	};

	static const int PARALLEL_MAX_CONTACTS = 16;
	static const int PARALLEL_MAX_FEATURE_PTS = 8;
	static const int TEMP_PROBE_COUNT = 64;
	static const int TEMP_PROBE_ID_BASE = 100000;

	bool part1Pass = false;
	bool touchSlotRecycleOk = true;
	bool traceBoundsNoLeak = false;
	bool ctxAlignOk = true;
	int serialHits = 0;
	int serialFeatureChecks = 0;
	int mixedMismatches = 0;
	int mixedDeferred = 0;
	int firstFailIdx = -1;
	idStr firstFailDetail;
	size_t numStaticPropAnchors = 0;
	size_t numBrushAnchors = 0;
	size_t numRenderAnchors = 0;
	size_t numRagdollAnchors = 0;
	size_t numFractureAnchors = 0;
	int contentsTrmQueries = 0;
	int totalKindCounts[PQ_NUM] = {};
	int kindThreadCoverage[PQ_NUM] = {};
#if defined( USE_INTRINSICS_SSE )
	const unsigned int callerMxcsr = _mm_getcsr();
#else
	const unsigned int callerMxcsr = 0u;
#endif

	// -------------------------------------------------------------------------
	// Part 1: Mixed-Query Multi-Thread Bit-Exact Parity (Gate CQ4-B)
	// -------------------------------------------------------------------------
	{
		struct parallelTempGuard_t
		{
			idList<idClipModel*, TAG_PHYSICS_CLIP> probes;
			idList<idClipModel*, TAG_PHYSICS_CLIP> movers;
			~parallelTempGuard_t()
			{
				probes.DeleteContents( true );
				movers.DeleteContents( true );
			}
		} tempObjs;

		idRandom2 random( ( unsigned int )seed );

		idVec3 clusterCenter = worldBounds.GetCenter();
		const idPlayer* localPlayer = gameLocal.GetLocalPlayer();
		if( localPlayer != NULL )
		{
			clusterCenter = localPlayer->GetPhysics()->GetOrigin() + idVec3( 0.0f, 0.0f, 36.0f );
		}

		for( int k = 0; k < TEMP_PROBE_COUNT; k++ )
		{
			idTraceModel trm;
			ClipTest_Shape( k % CLIP_TEST_SHAPES, trm );
			idClipModel* probe = new( TAG_PHYSICS_CLIP ) idClipModel( trm, false );
			probe->SetContents( clipTestContents[k % NUM_CLIP_TEST_CONTENTS] );
			probe->SetEntity( gameLocal.entities[ENTITYNUM_WORLD] );
			probe->SetId( TEMP_PROBE_ID_BASE + k );
			const idVec3 pos = clusterCenter + ClipTest_Vec( random, 256.0f );
			const idMat3 axis = ( ( k & 1 ) != 0 ) ? ClipTest_Axis( random ) : mat3_identity;
			probe->SetPosition( pos, axis );
			tempObjs.probes.Append( probe );
			probe->Link( *this );
		}

		// Verify unique dense touchSlot assignment + O(1) free-list recycling without slot leak
		{
			const uint32 maxSlotNow = GetMaxTouchSlot();
			idList<byte, TAG_PHYSICS_CLIP> usedSlots;
			usedSlots.SetNum( ( int )maxSlotNow + 1 );
			memset( usedSlots.Ptr(), 0, ( size_t )( maxSlotNow + 1 ) );
			for( int k = 0; k < TEMP_PROBE_COUNT; k++ )
			{
				const uint32 slot = tempObjs.probes[k]->GetTouchSlot();
				if( slot == idClipModel::INVALID_TOUCH_SLOT || slot > maxSlotNow || usedSlots[slot] != 0 )
				{
					touchSlotRecycleOk = false;
					break;
				}
				usedSlots[slot] = 1;
			}

			const uint32 nextSlotBeforeRecycle = nextTouchSlot;
			for( int k = 1; k < TEMP_PROBE_COUNT; k += 2 )
			{
				tempObjs.probes[k]->Unlink();
				if( tempObjs.probes[k]->GetTouchSlot() != idClipModel::INVALID_TOUCH_SLOT )
				{
					touchSlotRecycleOk = false;
				}
			}
			for( int k = 1; k < TEMP_PROBE_COUNT; k += 2 )
			{
				tempObjs.probes[k]->Link( *this );
				if( tempObjs.probes[k]->GetTouchSlot() == idClipModel::INVALID_TOUCH_SLOT )
				{
					touchSlotRecycleOk = false;
				}
			}
			if( nextTouchSlot != nextSlotBeforeRecycle )
			{
				touchSlotRecycleOk = false;
			}
			// G-6: same-world re-link preserves existing touchSlot without free-list churn
			const uint32 slotBeforeRelink = tempObjs.probes[0]->GetTouchSlot();
			tempObjs.probes[0]->Link( *this );
			if( tempObjs.probes[0]->GetTouchSlot() != slotBeforeRelink || nextTouchSlot != nextSlotBeforeRecycle )
			{
				touchSlotRecycleOk = false;
			}
		}

		for( int i = 0; i < CLIP_TEST_SHAPES; i++ )
		{
			idTraceModel trm;
			ClipTest_Shape( i, trm );
			tempObjs.movers.Append( new( TAG_PHYSICS_CLIP ) idClipModel( trm, false ) );
		}

		std::vector<idBounds> staticPropAnchors;
		std::vector<idBounds> brushAnchors;
		std::vector<idBounds> renderAnchors;
		std::vector<idBounds> specialAnchors;
		std::vector<idBounds> tempAnchors;

		const int numStaticProps = gameLocal.staticProps.Num();
		for( int r = 0; r < numStaticProps && staticPropAnchors.size() < 32u; r++ )
		{
			const idClipModel* propCM = gameLocal.staticProps.GetClipModel( r );
			if( propCM != NULL && propCM->IsLinked() && propCM->IsEnabled() )
			{
				staticPropAnchors.push_back( propCM->GetAbsBounds() );
			}
		}

		for( int k = 0; k < TEMP_PROBE_COUNT; k++ )
		{
			tempAnchors.push_back( tempObjs.probes[k]->GetAbsBounds() );
		}

		{
			const uint32 slotCap = GetMaxTouchSlot() + 1;
			idList<byte, TAG_PHYSICS_CLIP> seen;
			seen.SetNum( ( int )slotCap );
			memset( seen.Ptr(), 0, ( size_t )slotCap );

			for( int s = 0; s < numClipSectors; s++ )
			{
				if( clipSectors[s].axis != -1 )
				{
					continue;
				}
				for( clipLink_t* link = clipSectors[s].clipLinks; link != NULL; link = link->nextInSector )
				{
					const idClipModel* cm = link->clipModel;
					if( cm == NULL || !cm->IsEnabled() )
					{
						continue;
					}
					const uint32 slot = cm->GetTouchSlot();
					if( slot < slotCap )
					{
						if( seen[slot] != 0 )
						{
							continue;
						}
						seen[slot] = 1;
					}
					const idEntity* ent = cm->GetEntity();
					if( ent != NULL && ( ent->IsType( idAFEntity_Generic::Type ) || ent->IsType( idAFEntity_Base::Type ) ) )
					{
						numRagdollAnchors++;
						if( specialAnchors.size() < 32u )
						{
							specialAnchors.push_back( cm->GetAbsBounds() );
						}
					}
					else if( ent != NULL && ent->IsType( idBrittleFracture::Type ) )
					{
						numFractureAnchors++;
						if( specialAnchors.size() < 32u )
						{
							specialAnchors.push_back( cm->GetAbsBounds() );
						}
					}
					if( cm->IsRenderModel() )
					{
						if( renderAnchors.size() < 16u )
						{
							renderAnchors.push_back( cm->GetAbsBounds() );
						}
					}
					else if( !cm->IsTraceModel() && ent != gameLocal.entities[ENTITYNUM_WORLD] )
					{
						if( brushAnchors.size() < 32u )
						{
							brushAnchors.push_back( cm->GetAbsBounds() );
						}
					}
				}
			}
		}

		numStaticPropAnchors = staticPropAnchors.size();
		numBrushAnchors = brushAnchors.size();
		numRenderAnchors = renderAnchors.size();

		// Prepare all linked render models serially ONCE before baseline & parallel runs
		PrepareRenderModelsForParallelQueries();

		struct parallelQuery_t
		{
			parallelQueryKind_t	kind;
			idVec3				start;
			idVec3				end;
			idBounds			tbBounds;
			idRotation			rotation;
			idVec6				contactDir;
			idMat3				trmAxis;
			int					moverIdx;
			int					contentMask;
			const idEntity*		passEntity;
		};

		struct parallelResult_t
		{
			int				ret;
			trace_t			trace;
			contactInfo_t	contacts[PARALLEL_MAX_CONTACTS];
			bool			deferred;
			bool			hasFeature;
			int				featureNumPts;
			idVec3			featurePts[PARALLEL_MAX_FEATURE_PTS];
		};

		std::vector<parallelQuery_t> queries( ( size_t )count );
		for( int i = 0; i < count; i++ )
		{
			idRandom2 qRand( ( unsigned int )seed * 7919U + ( unsigned int )i * 65537U );
			parallelQuery_t& q = queries[( size_t )i];
			q.kind = ( parallelQueryKind_t )ClipTest_Pick( qRand, PQ_NUM );
			q.moverIdx = -1;
			q.trmAxis = mat3_identity;
			q.tbBounds.Zero();
			q.contactDir.Zero();
			q.passEntity = ( localPlayer != NULL && ClipTest_Pick( qRand, 8 ) == 7 ) ? static_cast<const idEntity*>( localPlayer ) : NULL;
			q.contentMask = clipTestMasks[ClipTest_Pick( qRand, NUM_CLIP_TEST_MASKS )];

			idVec3 aim;
			const int poolPick = ClipTest_Pick( qRand, specialAnchors.empty() ? 5 : 6 );
			if( poolPick == 0 && !tempAnchors.empty() )
			{
				aim = ClipTest_Point( qRand, tempAnchors[( size_t )ClipTest_Pick( qRand, ( int )tempAnchors.size() )] );
			}
			else if( poolPick == 1 && !staticPropAnchors.empty() )
			{
				aim = ClipTest_Point( qRand, staticPropAnchors[( size_t )ClipTest_Pick( qRand, ( int )staticPropAnchors.size() )] );
			}
			else if( poolPick == 2 && !brushAnchors.empty() )
			{
				aim = ClipTest_Point( qRand, brushAnchors[( size_t )ClipTest_Pick( qRand, ( int )brushAnchors.size() )] );
			}
			else if( poolPick == 3 && !renderAnchors.empty() )
			{
				aim = ClipTest_Point( qRand, renderAnchors[( size_t )ClipTest_Pick( qRand, ( int )renderAnchors.size() )] );
				q.contentMask = MASK_SHOT_RENDERMODEL;
			}
			else if( poolPick == 5 && !specialAnchors.empty() )
			{
				aim = ClipTest_Point( qRand, specialAnchors[( size_t )ClipTest_Pick( qRand, ( int )specialAnchors.size() )] );
			}
			else
			{
				aim = ClipTest_Point( qRand, worldBounds );
			}

			const idVec3 dir = ClipTest_Dir( qRand );
			const float before = ClipTest_Range( qRand, 24.0f, 384.0f );
			const float after = ClipTest_Range( qRand, 24.0f, 384.0f );
			q.start = aim - dir * before;
			q.end = aim + dir * after;
			q.rotation.Set( q.start, dir, 0.0f );

			switch( q.kind )
			{
				case PQ_TRANSLATION_POINT:
					break;
				case PQ_TRANSLATION_BOX:
					q.moverIdx = ClipTest_Pick( qRand, tempObjs.movers.Num() );
					break;
				case PQ_TRANSLATION_ROTATED:
					q.moverIdx = ClipTest_Pick( qRand, tempObjs.movers.Num() );
					q.trmAxis = ClipTest_Axis( qRand );
					break;
				case PQ_TRACE_BOUNDS:
				{
					const float hx = 2.125f + ( float )ClipTest_Pick( qRand, 16 ) * 1.375f;
					const float hy = 2.625f + ( float )ClipTest_Pick( qRand, 16 ) * 1.125f;
					const float hz = 3.25f + ( float )ClipTest_Pick( qRand, 7 ) * 2.5f;
					q.tbBounds = idBounds( idVec3( -hx, -hy, -hz ), idVec3( hx, hy, hz ) );
					break;
				}
				case PQ_ROTATION:
				{
					q.moverIdx = ClipTest_Pick( qRand, tempObjs.movers.Num() );
					q.trmAxis = ClipTest_Axis( qRand );
					q.start = aim + ClipTest_Vec( qRand, 16.0f );
					q.end = q.start;
					const idVec3 pivot = q.start + ClipTest_Vec( qRand, 48.0f );
					const float angle = ClipTest_Range( qRand, 5.0f, 180.0f ) * ClipTest_Sign( qRand );
					q.rotation.Set( pivot, dir, angle );
					break;
				}
				case PQ_MOTION:
				{
					q.moverIdx = ClipTest_Pick( qRand, tempObjs.movers.Num() );
					q.trmAxis = ClipTest_Axis( qRand );
					q.start = aim - dir * ClipTest_Range( qRand, 8.0f, 64.0f );
					q.end = aim + dir * ClipTest_Range( qRand, 8.0f, 64.0f );
					const idVec3 rotAxis = ClipTest_Dir( qRand );
					const float angle = ClipTest_Range( qRand, 5.0f, 90.0f ) * ClipTest_Sign( qRand );
					q.rotation.Set( q.start, rotAxis, angle );
					break;
				}
				case PQ_CONTENTS:
				{
					if( ClipTest_Pick( qRand, 2 ) != 0 )
					{
						q.moverIdx = ClipTest_Pick( qRand, tempObjs.movers.Num() );
						q.trmAxis = ClipTest_Axis( qRand );
						contentsTrmQueries++;
					}
					q.start = aim + ClipTest_Vec( qRand, 8.0f );
					q.end = q.start;
					break;
				}
				case PQ_CONTACTS:
				{
					q.moverIdx = ClipTest_Pick( qRand, tempObjs.movers.Num() );
					q.trmAxis = ClipTest_Axis( qRand );
					q.start = aim + ClipTest_Vec( qRand, 12.0f );
					q.end = q.start;
					q.contactDir.SubVec3( 0 ) = dir;
					break;
				}
				default:
					break;
			}
		}

		auto resolveFeatureClipModel = [&]( const contactInfo_t& c ) -> const idClipModel*
		{
			if( c.entityNum == ENTITYNUM_WORLD )
			{
				if( c.id >= TEMP_PROBE_ID_BASE && c.id < TEMP_PROBE_ID_BASE + TEMP_PROBE_COUNT )
				{
					return tempObjs.probes[c.id - TEMP_PROBE_ID_BASE];
				}
				return NULL;
			}
			if( c.entityNum >= 0 && c.entityNum < MAX_GENTITIES )
			{
				const idEntity* ent = gameLocal.entities[c.entityNum];
				if( ent != NULL )
				{
					if( c.id < 0 && ent->IsType( idActor::Type ) )
					{
						return static_cast<const idActor*>( ent )->GetCombatModel();
					}
					if( ent->GetPhysics() != NULL )
					{
						const int numCM = ent->GetPhysics()->GetNumClipModels();
						for( int m = 0; m < numCM; m++ )
						{
							const idClipModel* cm = ent->GetPhysics()->GetClipModel( m );
							if( cm != NULL && cm->GetId() == c.id )
							{
								return cm;
							}
						}
					}
				}
			}
			return NULL;
		};

		const int savedCacheBefore = idClipModel::GetTraceModelCacheCount();
		const int unsavedCacheBefore = Clip_GetUnsavedTraceModelCacheCount();

		std::vector<parallelResult_t> serialRes( ( size_t )count );
		std::vector<parallelResult_t> parallelRes( ( size_t )count );
		memset( serialRes.data(), 0, serialRes.size() * sizeof( parallelResult_t ) );
		memset( parallelRes.data(), 0, parallelRes.size() * sizeof( parallelResult_t ) );

		// Serial ground-truth pass
		for( int i = 0; i < count; i++ )
		{
			const parallelQuery_t& q = queries[( size_t )i];
			parallelResult_t& r = serialRes[( size_t )i];
			const idClipModel* mdl = ( q.moverIdx >= 0 ) ? tempObjs.movers[q.moverIdx] : NULL;

			switch( q.kind )
			{
				case PQ_TRANSLATION_POINT:
				case PQ_TRANSLATION_BOX:
				case PQ_TRANSLATION_ROTATED:
					r.ret = Translation( r.trace, q.start, q.end, mdl, q.trmAxis, q.contentMask, q.passEntity ) ? 1 : 0;
					break;
				case PQ_TRACE_BOUNDS:
					r.ret = TraceBounds( r.trace, q.start, q.end, q.tbBounds, q.contentMask, q.passEntity ) ? 1 : 0;
					break;
				case PQ_ROTATION:
					r.ret = Rotation( r.trace, q.start, q.rotation, mdl, q.trmAxis, q.contentMask, q.passEntity ) ? 1 : 0;
					break;
				case PQ_MOTION:
					r.ret = Motion( r.trace, q.start, q.end, q.rotation, mdl, q.trmAxis, q.contentMask, q.passEntity ) ? 1 : 0;
					break;
				case PQ_CONTENTS:
					r.ret = Contents( q.start, mdl, q.trmAxis, q.contentMask, q.passEntity );
					break;
				case PQ_CONTACTS:
					r.ret = Contacts( r.contacts, PARALLEL_MAX_CONTACTS, q.start, q.contactDir, CONTACT_EPSILON, mdl, q.trmAxis, q.contentMask, q.passEntity );
					break;
				default:
					break;
			}

			if( r.ret != 0 )
			{
				serialHits++;
				if( q.kind == PQ_TRANSLATION_POINT || q.kind == PQ_TRANSLATION_BOX )
				{
					const idClipModel* hitCM = resolveFeatureClipModel( r.trace.c );
					idFixedWinding winding;
					if( GetModelContactFeature( r.trace.c, hitCM, winding, NULL ) )
					{
						r.hasFeature = true;
						r.featureNumPts = Min( winding.GetNumPoints(), PARALLEL_MAX_FEATURE_PTS );
						for( int p = 0; p < r.featureNumPts; p++ )
						{
							r.featurePts[p] = winding[p].ToVec3();
						}
						serialFeatureChecks++;
					}
				}
			}
		}

		// Parallel multi-thread pass
		std::vector<clipQueryContext_t*> workerCtxs( ( size_t )numThreads, NULL );
		for( int t = 0; t < numThreads; t++ )
		{
			workerCtxs[( size_t )t] = AllocQueryContext();
			if( workerCtxs[( size_t )t] == NULL || ( ( ( uintptr_t )workerCtxs[( size_t )t] ) & 127u ) != 0u )
			{
				ctxAlignOk = false;
			}
			else if( ( t & 1 ) != 0 )
			{
				// Force per-context touchCount wraparound live across concurrent threads
				workerCtxs[( size_t )t]->touchCount = 0xFFFFFFFFu - ( uint32 )Max( 1, count / ( numThreads * 2 ) );
			}
		}

		std::vector<int> workerKindCounts( ( size_t )numThreads * PQ_NUM, 0 );
		std::atomic<int> readyCount( 0 );
		std::atomic<bool> goFlag( false );
		std::vector<std::thread> threads;
		threads.reserve( ( size_t )numThreads );

		for( int t = 0; t < numThreads; t++ )
		{
			threads.emplace_back( [&, t]()
			{
				clipParallelMxcsrScope_t mxcsrScope( callerMxcsr );
				clipQueryContext_t* ctx = workerCtxs[( size_t )t];
				readyCount.fetch_add( 1, std::memory_order_release );
				while( !goFlag.load( std::memory_order_acquire ) )
				{
					std::this_thread::yield();
				}
				if( ctx == NULL )
				{
					return;
				}

				// O1-1: hashed worker assignment so all threads execute all 8 query kinds concurrently
				for( int i = 0; i < count; i++ )
				{
					if( ( int )( ( ( ( uint32 )i * 2654435761u ) >> 16 ) % ( uint32 )numThreads ) != t )
					{
						continue;
					}
					const parallelQuery_t& q = queries[( size_t )i];
					parallelResult_t& r = parallelRes[( size_t )i];
					workerKindCounts[( size_t )t * PQ_NUM + ( size_t )q.kind]++;
					const idClipModel* mdl = ( q.moverIdx >= 0 ) ? tempObjs.movers[q.moverIdx] : NULL;

					switch( q.kind )
					{
						case PQ_TRANSLATION_POINT:
						case PQ_TRANSLATION_BOX:
						case PQ_TRANSLATION_ROTATED:
							r.ret = TranslationWithContext( *ctx, r.trace, q.start, q.end, mdl, q.trmAxis, q.contentMask, q.passEntity ) ? 1 : 0;
							break;
						case PQ_TRACE_BOUNDS:
							r.ret = TraceBoundsWithContext( *ctx, r.trace, q.start, q.end, q.tbBounds, q.contentMask, q.passEntity ) ? 1 : 0;
							break;
						case PQ_ROTATION:
							r.ret = RotationWithContext( *ctx, r.trace, q.start, q.rotation, mdl, q.trmAxis, q.contentMask, q.passEntity ) ? 1 : 0;
							break;
						case PQ_MOTION:
							r.ret = MotionWithContext( *ctx, r.trace, q.start, q.end, q.rotation, mdl, q.trmAxis, q.contentMask, q.passEntity ) ? 1 : 0;
							break;
						case PQ_CONTENTS:
							r.ret = ContentsWithContext( *ctx, q.start, mdl, q.trmAxis, q.contentMask, q.passEntity );
							break;
						case PQ_CONTACTS:
							r.ret = ContactsWithContext( *ctx, r.contacts, PARALLEL_MAX_CONTACTS, q.start, q.contactDir, CONTACT_EPSILON, mdl, q.trmAxis, q.contentMask, q.passEntity );
							break;
						default:
							break;
					}
					r.deferred = ctx->deferredRenderTrace;

					if( r.ret != 0 && ( q.kind == PQ_TRANSLATION_POINT || q.kind == PQ_TRANSLATION_BOX ) )
					{
						const idClipModel* hitCM = resolveFeatureClipModel( r.trace.c );
						idFixedWinding winding;
						if( GetModelContactFeature( r.trace.c, hitCM, winding, ctx->cmCtx ) )
						{
							r.hasFeature = true;
							r.featureNumPts = Min( winding.GetNumPoints(), PARALLEL_MAX_FEATURE_PTS );
							for( int p = 0; p < r.featureNumPts; p++ )
							{
								r.featurePts[p] = winding[p].ToVec3();
							}
						}
					}
				}
			} );
		}

		while( readyCount.load( std::memory_order_acquire ) < numThreads )
		{
			std::this_thread::yield();
		}
		goFlag.store( true, std::memory_order_release );

		for( int t = 0; t < numThreads; t++ )
		{
			threads[( size_t )t].join();
		}

		for( int k = 0; k < PQ_NUM; k++ )
		{
			int kindSum = 0;
			int kindThreads = 0;
			for( int t = 0; t < numThreads; t++ )
			{
				const int c = workerKindCounts[( size_t )t * PQ_NUM + ( size_t )k];
				kindSum += c;
				if( c > 0 )
				{
					kindThreads++;
				}
			}
			totalKindCounts[k] = kindSum;
			kindThreadCoverage[k] = kindThreads;
		}

		uint64 totalWorkerGathers = 0;
		for( int t = 0; t < numThreads; t++ )
		{
			if( workerCtxs[( size_t )t] != NULL )
			{
				totalWorkerGathers += workerCtxs[( size_t )t]->gathers;
				FreeQueryContext( workerCtxs[( size_t )t] );
				workerCtxs[( size_t )t] = NULL;
			}
		}

		const int savedCacheAfter = idClipModel::GetTraceModelCacheCount();
		const int unsavedCacheAfter = Clip_GetUnsavedTraceModelCacheCount();
		traceBoundsNoLeak = ( savedCacheAfter == savedCacheBefore ) && ( unsavedCacheAfter == unsavedCacheBefore );

		for( int i = 0; i < count; i++ )
		{
			const parallelQuery_t& q = queries[( size_t )i];
			const parallelResult_t& sr = serialRes[( size_t )i];
			const parallelResult_t& pr = parallelRes[( size_t )i];

			if( pr.deferred )
			{
				mixedDeferred++;
			}

			bool match = ( sr.ret == pr.ret );
			if( match )
			{
				if( q.kind == PQ_CONTACTS )
				{
					for( int j = 0; j < sr.ret; j++ )
					{
						if( !ClipParallel_ContactBitsEqual( sr.contacts[j], pr.contacts[j] ) )
						{
							match = false;
							break;
						}
					}
				}
				else if( q.kind != PQ_CONTENTS )
				{
					match = ClipParallel_TraceBitsEqual( sr.trace, pr.trace, sr.ret != 0 );
				}
			}

			if( match && ( q.kind == PQ_TRANSLATION_POINT || q.kind == PQ_TRANSLATION_BOX ) )
			{
				if( sr.hasFeature != pr.hasFeature || sr.featureNumPts != pr.featureNumPts ||
					( sr.featureNumPts > 0 && memcmp( sr.featurePts, pr.featurePts, ( size_t )sr.featureNumPts * sizeof( idVec3 ) ) != 0 ) )
				{
					match = false;
				}
			}

			if( !match )
			{
				mixedMismatches++;
				if( firstFailIdx == -1 )
				{
					firstFailIdx = i;
					firstFailDetail = va( "q#%d %s serial(ret=%d frac=%.6f ent=%d id=%d) vs parallel(ret=%d frac=%.6f ent=%d id=%d def=%d)",
										  i, kindNames[q.kind],
										  sr.ret, sr.trace.fraction, sr.trace.c.entityNum, sr.trace.c.id,
										  pr.ret, pr.trace.fraction, pr.trace.c.entityNum, pr.trace.c.id,
										  pr.deferred ? 1 : 0 );
				}
			}
		}

		part1Pass = ( mixedMismatches == 0 ) && ( mixedDeferred == 0 ) && touchSlotRecycleOk && traceBoundsNoLeak && ctxAlignOk && ( totalWorkerGathers > 0 );
	}

	// -------------------------------------------------------------------------
	// Part 2: Hazard 7 Single Animated Actor Simultaneous Multi-Thread Stress
	// -------------------------------------------------------------------------
	idActor* targetActor = NULL;
	idClipModel* targetCombat = NULL;
	qhandle_t targetRenderHandle = -1;
	idRenderWorldLocal* rwLocal = static_cast<idRenderWorldLocal*>( gameRenderWorld );
	idRenderEntityLocal* targetDef = NULL;
	bool hasAnimatedActor = false;

	for( int pass = 0; pass < 2; pass++ )
	{
		for( int e = 0; e < MAX_GENTITIES; e++ )
		{
			idEntity* ent = gameLocal.entities[e];
			if( ent == NULL || ent->IsHidden() )
			{
				continue;
			}
			if( pass == 0 && !ent->IsType( idAI::Type ) )
			{
				continue;
			}
			if( pass == 1 && !ent->IsType( idActor::Type ) )
			{
				continue;
			}
			idActor* actor = static_cast<idActor*>( ent );
			idClipModel* combat = actor->GetCombatModel();
			if( combat == NULL || !combat->IsLinked() || !combat->IsEnabled() || !combat->IsRenderModel() )
			{
				continue;
			}
			const qhandle_t rh = combat->renderModelHandle;
			if( rh < 0 || rh >= rwLocal->entityDefs.Num() )
			{
				continue;
			}
			idRenderEntityLocal* def = rwLocal->entityDefs[rh];
			if( def == NULL || def->parms.hModel == NULL || def->parms.hModel->IsDynamicModel() == DM_STATIC )
			{
				continue;
			}
			if( def->parms.callback == NULL || def->parms.poseSortKey == 0 || def->parms.joints == NULL || def->parms.numJoints <= 0 )
			{
				continue;
			}
			hasAnimatedActor = true;
			if( targetActor == NULL )
			{
				targetActor = actor;
				targetCombat = combat;
				targetRenderHandle = rh;
				targetDef = def;
			}
			break;
		}
		if( targetActor != NULL )
		{
			break;
		}
	}

	bool part2Executed = false;
	bool subtestAPass = true;
	bool subtestBPass = true;
	bool subtestBHasBehindHit = false;
	int actorSerialHits = 0;
	int actorJointHits = 0;
	int subtestAMismatches = 0;
	int subtestADeferred = 0;
	bool subtestAIdPreserved = true;
	int subtestBWorkersDeferred = 0;
	int subtestBWorkerHits = 0;
	bool subtestBZeroMutation = true;
	bool subtestBFallbackParity = true;

	if( targetActor != NULL && targetCombat != NULL && targetDef != NULL )
	{
		part2Executed = true;
		static const int ACTOR_RAY_COUNT = 256;

		// Subtest A (Prepared): 8 workers firing 256 concurrent rays each at the exact same actor
		PrepareRenderModelsForParallelQueries();
		gameRenderWorld->PrepareModelTrace( targetRenderHandle );
		const int origCombatId = targetCombat->GetId();
		const idBounds actorBounds = targetCombat->GetAbsBounds();
		const idVec3 actorCenter = actorBounds.GetCenter();
		const float actorRadius = Max( 32.0f, actorBounds.GetRadius() );
		const idEntity* worldPass = gameLocal.entities[ENTITYNUM_WORLD];

		struct actorRay_t
		{
			idVec3 start;
			idVec3 end;
		};
		std::vector<actorRay_t> actorRays( ACTOR_RAY_COUNT );
		idRandom2 aRand( ( unsigned int )seed ^ 0xA7C0BEEFU );
		for( int r = 0; r < ACTOR_RAY_COUNT; r++ )
		{
			const idVec3 rawPt = ClipTest_Point( aRand, actorBounds );
			const idVec3 aim = actorCenter + ( rawPt - actorCenter ) * 0.85f;
			const idVec3 dir = ClipTest_Dir( aRand );
			actorRays[( size_t )r].start = aim - dir * ( actorRadius + 24.0f );
			actorRays[( size_t )r].end = aim + dir * ( actorRadius + 24.0f );
		}

		std::vector<trace_t> serialActorTraces( ACTOR_RAY_COUNT );
		std::vector<int> serialActorHits( ACTOR_RAY_COUNT, 0 );
		memset( serialActorTraces.data(), 0, serialActorTraces.size() * sizeof( trace_t ) );

		int firstActorHitRay = -1;
		for( int r = 0; r < ACTOR_RAY_COUNT; r++ )
		{
			serialActorHits[( size_t )r] = Translation( serialActorTraces[( size_t )r],
														actorRays[( size_t )r].start, actorRays[( size_t )r].end,
														NULL, mat3_identity, MASK_SHOT_RENDERMODEL, worldPass ) ? 1 : 0;
			if( serialActorHits[( size_t )r] != 0 && serialActorTraces[( size_t )r].c.entityNum == targetActor->entityNumber )
			{
				actorSerialHits++;
				if( CLIPMODEL_ID_TO_JOINT_HANDLE( serialActorTraces[( size_t )r].c.id ) != INVALID_JOINT )
				{
					actorJointHits++;
				}
				if( firstActorHitRay == -1 )
				{
					firstActorHitRay = r;
				}
			}
		}
		if( targetCombat->GetId() != origCombatId )
		{
			subtestAIdPreserved = false;
		}

		// Cold-cache contention: invalidate actor's traceSkinCache entries right before launching workers
		R_TraceSkinCache_InvalidateEntity( targetDef );

		std::vector<clipQueryContext_t*> actorCtxs( ( size_t )numThreads, NULL );
		for( int t = 0; t < numThreads; t++ )
		{
			actorCtxs[( size_t )t] = AllocQueryContext();
		}

		std::vector<int> workerMismatches( ( size_t )numThreads, 0 );
		std::vector<int> workerDeferred( ( size_t )numThreads, 0 );
		std::atomic<int> aReady( 0 );
		std::atomic<bool> aGo( false );
		std::vector<std::thread> aThreads;
		aThreads.reserve( ( size_t )numThreads );

		for( int t = 0; t < numThreads; t++ )
		{
			aThreads.emplace_back( [&, t]()
			{
				clipParallelMxcsrScope_t mxcsrScope( callerMxcsr );
				clipQueryContext_t* ctx = actorCtxs[( size_t )t];
				aReady.fetch_add( 1, std::memory_order_release );
				while( !aGo.load( std::memory_order_acquire ) )
				{
					std::this_thread::yield();
				}
				if( ctx == NULL )
				{
					workerMismatches[( size_t )t] = ACTOR_RAY_COUNT;
					return;
				}
				for( int r = 0; r < ACTOR_RAY_COUNT; r++ )
				{
					trace_t tr;
					memset( &tr, 0, sizeof( tr ) );
					const int hit = TranslationWithContext( *ctx, tr, actorRays[( size_t )r].start, actorRays[( size_t )r].end,
															NULL, mat3_identity, MASK_SHOT_RENDERMODEL, worldPass ) ? 1 : 0;
					if( ctx->deferredRenderTrace )
					{
						workerDeferred[( size_t )t]++;
					}
					if( hit != serialActorHits[( size_t )r] ||
						!ClipParallel_TraceBitsEqual( tr, serialActorTraces[( size_t )r], hit != 0 ) )
					{
						workerMismatches[( size_t )t]++;
					}
				}
			} );
		}

		while( aReady.load( std::memory_order_acquire ) < numThreads )
		{
			std::this_thread::yield();
		}
		aGo.store( true, std::memory_order_release );

		for( int t = 0; t < numThreads; t++ )
		{
			aThreads[( size_t )t].join();
			subtestAMismatches += workerMismatches[( size_t )t];
			subtestADeferred += workerDeferred[( size_t )t];
			FreeQueryContext( actorCtxs[( size_t )t] );
			actorCtxs[( size_t )t] = NULL;
		}
		if( targetCombat->GetId() != origCombatId )
		{
			subtestAIdPreserved = false;
		}

		subtestAPass = ( subtestAMismatches == 0 ) && ( subtestADeferred == 0 ) && subtestAIdPreserved && ( actorSerialHits > 0 );

		// Subtest B (Unprepared Worker-Defer + G-1 Behind-Actor Wall Suppression):
		// Aim a ray through targetActor extended past the actor into world geometry behind it
		// (passEntity = NULL), force unprepared callback state on main thread, launch numThreads
		// workers, and assert deferredRenderTrace == true, deferredRenderTraces >= 1, hit == 0,
		// and tr.fraction == 1.0f (proving behind-actor world hits never mask an unprepared actor).
		const int hitRayIdx = ( firstActorHitRay >= 0 ) ? firstActorHitRay : 0;
		idVec3 subtestBStart = actorRays[( size_t )hitRayIdx].start;
		idVec3 subtestBEnd = actorRays[( size_t )hitRayIdx].end;
		const idEntity* subtestBPassEntity = NULL;
		trace_t serialSubtestBTrace;
		memset( &serialSubtestBTrace, 0, sizeof( serialSubtestBTrace ) );
		int serialSubtestBHit = 0;

		for( int r = 0; r < ACTOR_RAY_COUNT; r++ )
		{
			const idVec3 rStart = actorRays[( size_t )r].start;
			idVec3 rDir = actorRays[( size_t )r].end - rStart;
			const float rLen = rDir.Normalize();
			if( rLen <= 1e-4f )
			{
				continue;
			}
			const idVec3 rExtEnd = rStart + rDir * 4096.0f;
			trace_t trWithWorld;
			memset( &trWithWorld, 0, sizeof( trWithWorld ) );
			if( !Translation( trWithWorld, rStart, rExtEnd, NULL, mat3_identity, MASK_SHOT_RENDERMODEL, NULL ) )
			{
				continue;
			}
			if( trWithWorld.c.entityNum != targetActor->entityNumber )
			{
				continue;
			}
			// Check whether world/solid geometry exists behind targetActor along the same ray
			trace_t trBehind;
			memset( &trBehind, 0, sizeof( trBehind ) );
			const bool behindHit = Translation( trBehind, rStart, rExtEnd, NULL, mat3_identity, MASK_SHOT_RENDERMODEL, targetActor );
			if( behindHit && trBehind.fraction > trWithWorld.fraction && trBehind.fraction < 1.0f )
			{
				subtestBStart = rStart;
				subtestBEnd = rExtEnd;
				serialSubtestBTrace = trWithWorld;
				serialSubtestBHit = 1;
				subtestBHasBehindHit = true;
				break;
			}
			if( serialSubtestBHit == 0 )
			{
				subtestBStart = rStart;
				subtestBEnd = rExtEnd;
				serialSubtestBTrace = trWithWorld;
				serialSubtestBHit = 1;
			}
		}
		if( serialSubtestBHit == 0 )
		{
			subtestBPassEntity = worldPass;
			serialSubtestBTrace = serialActorTraces[( size_t )hitRayIdx];
			serialSubtestBHit = serialActorHits[( size_t )hitRayIdx];
		}

		const int savedCbFrame = targetDef->callbackFrameCount;
		const int savedCbView = targetDef->callbackViewCount;
		const int savedCbTime = targetDef->callbackGameTime;
		const int savedPrepFrame = targetDef->prepareTraceFrameCount;
		const int savedPrepTime = targetDef->prepareTraceGameTime;
		const int savedDynFrame = targetDef->dynamicModelFrameCount;
		const int savedDynTime = targetDef->dynamicModelGameTime;
		const uint64 savedCbPose = targetDef->lastCallbackPoseVersion;

		targetDef->callbackFrameCount = -1;
		targetDef->callbackViewCount = -1;
		targetDef->callbackGameTime = -1;
		targetDef->prepareTraceFrameCount = -1;
		targetDef->prepareTraceGameTime = -1;
		targetDef->dynamicModelFrameCount = -1;
		targetDef->dynamicModelGameTime = -1;
		targetDef->lastCallbackPoseVersion = 0;

		for( int t = 0; t < numThreads; t++ )
		{
			actorCtxs[( size_t )t] = AllocQueryContext();
		}

		std::vector<int> bDeferred( ( size_t )numThreads, 0 );
		std::vector<int> bHits( ( size_t )numThreads, 0 );
		std::atomic<int> bReady( 0 );
		std::atomic<bool> bGo( false );
		std::vector<std::thread> bThreads;
		bThreads.reserve( ( size_t )numThreads );

		for( int t = 0; t < numThreads; t++ )
		{
			bThreads.emplace_back( [&, t]()
			{
				clipParallelMxcsrScope_t mxcsrScope( callerMxcsr );
				clipQueryContext_t* ctx = actorCtxs[( size_t )t];
				bReady.fetch_add( 1, std::memory_order_release );
				while( !bGo.load( std::memory_order_acquire ) )
				{
					std::this_thread::yield();
				}
				if( ctx == NULL )
				{
					return;
				}
				trace_t tr;
				memset( &tr, 0, sizeof( tr ) );
				const int hit = TranslationWithContext( *ctx, tr, subtestBStart, subtestBEnd,
														NULL, mat3_identity, MASK_SHOT_RENDERMODEL, subtestBPassEntity ) ? 1 : 0;
				if( ctx->deferredRenderTrace && ctx->deferredRenderTraces >= 1u && hit == 0 && tr.fraction == 1.0f )
				{
					bDeferred[( size_t )t] = 1;
				}
				if( hit != 0 || tr.fraction != 1.0f )
				{
					bHits[( size_t )t] = 1;
				}
			} );
		}

		while( bReady.load( std::memory_order_acquire ) < numThreads )
		{
			std::this_thread::yield();
		}
		bGo.store( true, std::memory_order_release );

		for( int t = 0; t < numThreads; t++ )
		{
			bThreads[( size_t )t].join();
			subtestBWorkersDeferred += bDeferred[( size_t )t];
			subtestBWorkerHits += bHits[( size_t )t];
			FreeQueryContext( actorCtxs[( size_t )t] );
			actorCtxs[( size_t )t] = NULL;
		}

		if( targetDef->callbackFrameCount != -1 ||
			targetDef->callbackViewCount != -1 ||
			targetDef->callbackGameTime != -1 ||
			targetDef->prepareTraceFrameCount != -1 ||
			targetDef->prepareTraceGameTime != -1 ||
			targetDef->dynamicModelFrameCount != -1 ||
			targetDef->dynamicModelGameTime != -1 ||
			targetDef->lastCallbackPoseVersion != 0 ||
			targetCombat->GetId() != origCombatId )
		{
			subtestBZeroMutation = false;
		}

		// Serial fallback on main thread after worker defer
		trace_t fallbackTrace;
		memset( &fallbackTrace, 0, sizeof( fallbackTrace ) );
		const int fallbackHit = Translation( fallbackTrace, subtestBStart, subtestBEnd,
											 NULL, mat3_identity, MASK_SHOT_RENDERMODEL, subtestBPassEntity ) ? 1 : 0;
		if( fallbackHit != serialSubtestBHit ||
			!ClipParallel_TraceBitsEqual( fallbackTrace, serialSubtestBTrace, fallbackHit != 0 ) ||
			targetCombat->GetId() != origCombatId )
		{
			subtestBFallbackParity = false;
		}

		// Cleanly restore saved callback tracking fields on main thread
		targetDef->callbackFrameCount = savedCbFrame;
		targetDef->callbackViewCount = savedCbView;
		targetDef->callbackGameTime = savedCbTime;
		targetDef->prepareTraceFrameCount = savedPrepFrame;
		targetDef->prepareTraceGameTime = savedPrepTime;
		targetDef->dynamicModelFrameCount = savedDynFrame;
		targetDef->dynamicModelGameTime = savedDynTime;
		targetDef->lastCallbackPoseVersion = savedCbPose;

		subtestBPass = ( subtestBWorkersDeferred == numThreads ) &&
					   ( subtestBWorkerHits == 0 ) &&
					   subtestBZeroMutation &&
					   subtestBFallbackParity;
	}

	const bool part2Required = ( targetActor != NULL ) || hasAnimatedActor;
	const bool overallPass = part1Pass && ( !part2Required || ( part2Executed && subtestAPass && subtestBPass ) );

	gameLocal.Printf( "clipParallelTest: map=%s count=%d seed=%d threads=%d (anchors: staticProps=%zu brush=%zu render=%zu ragdoll=%zu fracture=%zu tempProbes=%d)\n",
					  gameLocal.GetMapName(), count, seed, numThreads,
					  numStaticPropAnchors, numBrushAnchors, numRenderAnchors, numRagdollAnchors, numFractureAnchors, TEMP_PROBE_COUNT );
	if( numBrushAnchors == 0 && numStaticPropAnchors == 0 )
	{
		gameLocal.Printf( "  WARNING: [PARTIAL-COVERAGE: brush=0 staticProps=0] map '%s' has no brush or staticProp anchors\n", gameLocal.GetMapName() );
	}
	gameLocal.Printf( "  Part 1 (Mixed Parity): hits=%d features=%d mismatches=%d deferred=%d touchSlotRecycle=%s tbNoLeak=%s align128=%s: %s\n",
					  serialHits, serialFeatureChecks, mixedMismatches, mixedDeferred,
					  touchSlotRecycleOk ? "PASS" : "FAIL",
					  traceBoundsNoLeak ? "PASS" : "FAIL",
					  ctxAlignOk ? "PASS" : "FAIL",
					  part1Pass ? "PASS" : "FAIL" );
	{
		idStr kindLine = "  Part 1 Kind Coverage:";
		for( int k = 0; k < PQ_NUM; k++ )
		{
			kindLine += va( " %s=%d(%d/%dt)", kindNames[k], totalKindCounts[k], kindThreadCoverage[k], numThreads );
		}
		kindLine += va( " [ContentsTrm=%d/%d]\n", contentsTrmQueries, totalKindCounts[PQ_CONTENTS] );
		gameLocal.Printf( "%s", kindLine.c_str() );
	}
	if( firstFailIdx != -1 )
	{
		gameLocal.Printf( "    first mismatch: %s\n", firstFailDetail.c_str() );
	}
	if( part2Executed )
	{
		gameLocal.Printf( "  Part 2A (Actor Prepared '%s' #%d, %dx256 rays): hits=%d jointHits=%d mismatches=%d deferred=%d idPreserved=%s: %s\n",
						  targetActor->GetName(), targetActor->entityNumber, numThreads,
						  actorSerialHits, actorJointHits, subtestAMismatches, subtestADeferred,
						  subtestAIdPreserved ? "PASS" : "FAIL",
						  subtestAPass ? "PASS" : "FAIL" );
		gameLocal.Printf( "  Part 2B (Actor Unprepared Defer, behindWall=%s): workersDeferred=%d/%d workerHits=%d zeroMutation=%s serialFallback=%s: %s\n",
						  subtestBHasBehindHit ? "yes" : "no",
						  subtestBWorkersDeferred, numThreads, subtestBWorkerHits,
						  subtestBZeroMutation ? "PASS" : "FAIL",
						  subtestBFallbackParity ? "PASS" : "FAIL",
						  subtestBPass ? "PASS" : "FAIL" );
	}
	else
	{
		gameLocal.Printf( "  Part 2 (Hazard 7 Animated Actor): SKIPPED (no active animated skeletal actor on map '%s')\n", gameLocal.GetMapName() );
	}
	gameLocal.Printf( "clipParallelTest: OVERALL %s\n", overallPass ? "PASS" : "FAIL" );

	if( !overallPass )
	{
		gameLocal.Warning( "clipParallelTest: FAILED (part1=%d subA=%d subB=%d mixedMismatches=%d firstFail='%s')",
						   part1Pass ? 1 : 0, subtestAPass ? 1 : 0, subtestBPass ? 1 : 0,
						   mixedMismatches, firstFailDetail.c_str() );
	}
}
//puncho end
#endif
