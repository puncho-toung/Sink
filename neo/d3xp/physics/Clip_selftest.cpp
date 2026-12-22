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
//puncho end
#endif
