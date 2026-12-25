/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015 Daniel Gibson
Copyright (C) 2020-2023 Robert Beckebans

This file is part of the Doom 3 GPL Source Code ("Doom 3 Source Code").

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "LightEditor.h"

#include "../imgui/BFGimgui.h"

#include "renderer/Material.h"
#include "renderer/Image.h"

#include "../../renderer/Emitter.h"

#include "LightEditor_local.h"

#if !defined( ID_RETAIL )

namespace ImGuiTools
{

// ########### le_selfTest (D22, D38) #############

//puncho - dev guard (RV2-EA-06, RV2-ET-05): test scaffolding stays out of retail builds, as cm_selfTest's

static LightCommit SelfTestCommit( const char* name, bool isNew, bool writeName, const idVec3& onDiskOrigin, int indexHint )
{
	LightCommit commit;
	commit.entityName = name;
	commit.isNew = isNew;
	commit.writeName = writeName;
	commit.pending = true;
	commit.name = name;
	commit.classname = "light";
	commit.onDiskOrigin = onDiskOrigin;
	commit.indexHint = indexHint;
	return commit;
}

// prints where two texts part, so a FAIL can be read without a debugger
static void SelfTestShowMismatch( const idStr& got, const idStr& want )
{
	int i = 0;
	while( i < got.Length() && i < want.Length() && got[ i ] == want[ i ] )
	{
		i++;
	}
	common->Printf( "     first difference at byte %d: got \"%s\" want \"%s\"\n", i, got.Mid( i, 40 ).c_str(), want.Mid( i, 40 ).c_str() );
}

// WP-LE0b: the splice on a Valve 220 sample in memory
void SelfTestSplice( LightSelfTest& test )
{
	const char* header = "// Game: Doom 3 BFG\r\n// Format: Doom3 (Valve)\r\n";
	const char* world = "// entity 0\r\n{\r\n\"mapversion\" \"220\"\r\n\"classname\" \"worldspawn\"\r\n// brush 0\r\n{\r\n"
						"( -64 64 0 ) ( -64 -64 0 ) ( -64 -64 -16 ) tb_test/wall [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5 0 0 0\r\n"
						"( 64 -64 0 ) ( 64 64 0 ) ( 64 64 -16 ) tb_test/wall [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5 0 0 0\r\n}\r\n}\r\n";
	const char* group = "// entity 1\r\n{\r\n\"classname\" \"func_group\"\r\n\"_tb_type\" \"_tb_layer\"\r\n\"_tb_name\" \"lights\"\r\n\"_tb_id\" \"2\"\r\n"
						"// brush 0\r\n{\r\n( 0 0 0 ) ( 0 1 0 ) ( 1 0 0 ) tb_test/wall [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5 0 0 0\r\n}\r\n}\r\n";
	const char* named = "// entity 2\r\n{\r\n\"classname\" \"light\"\r\n\"name\" \"light_named\"\r\n\"origin\" \"10 20 30\"\r\n\"_color\" \"1 1 1\"\r\n"
						"\"light_radius\" \"300 300 300\"\r\n\"_tb_layer\" \"2\"\r\n}\r\n";
	const char* namedOut = "// entity 2\r\n{\r\n\"classname\" \"light\"\r\n\"name\" \"light_named\"\r\n\"origin\" \"10 20 30\"\r\n\"_color\" \"0.25 0.5 1\"\r\n"
						   "\"_tb_layer\" \"2\"\r\n\"light_center\" \"0 0 8\"\r\n}\r\n";
	const char* unnamed = "// entity 3\r\n{\r\n\"classname\" \"light\"\r\n\"origin\" \"-100 50 64\"\r\n\"_color\" \"0.5 0.5 0.5\"\r\n\"light_radius\" \"200 200 200\"\r\n}\r\n";
	const char* unnamedOut = "// entity 3\r\n{\r\n\"classname\" \"light\"\r\n\"origin\" \"-100 50 64\"\r\n\"_color\" \"0.1 0.2 0.3\"\r\n\"name\" \"light_7\"\r\n}\r\n";
	const char* commented = "// entity 4\r\n{\r\n\"classname\" \"light\"\r\n\"name\" \"light_commented\"\r\n// a comment inside the block\r\n"
							"// a \"quoted\" { comment\r\n\"origin\" \"256 0 128\"\r\n\"noshadows\" \"0\"\r\n\"_color\" \"1 0 0\"\r\n}\r\n";
	const char* commentedOut = "// entity 4\r\n{\r\n\"classname\" \"light\"\r\n\"name\" \"light_commented\"\r\n// a comment inside the block\r\n"
							   "// a \"quoted\" { comment\r\n\"origin\" \"256 0 128\"\r\n\"_color\" \"0 1 0\"\r\n\"nospecular\" \"1\"\r\n}\r\n";
	const char* memOnly = "// entity 5\r\n{\r\n\"classname\" \"light\"\r\n\"origin\" \"300 300 300\"\r\n\"light_radius\" \"100 100 100\"\r\n\"_color\" \"1 1 1\"\r\n}\r\n";
	const char* memOnlyOut = "// entity 5\r\n{\r\n\"classname\" \"light\"\r\n\"origin\" \"300 300 300\"\r\n\"_color\" \"0.5 0.5 1\"\r\n\"light_center\" \"0 0 16\"\r\n}\r\n";
	const char* moved = "// entity 6\r\n{\r\n\"classname\" \"light\"\r\n\"name\" \"light_moved\"\r\n\"origin\" \"512 512 0\"\r\n}\r\n";
	const char* brushLight = "// entity 7\r\n{\r\n\"classname\" \"light\"\r\n\"name\" \"light_brush\"\r\n\"origin\" \"0 0 0\"\r\n// brush 0\r\n{\r\n"
							 "( 0 0 0 ) ( 0 1 0 ) ( 1 0 0 ) tb_test/wall [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5 0 0 0\r\n}\r\n}\r\n";
	const char* tieA = "// entity 8\r\n{\r\n\"classname\" \"light\"\r\n\"origin\" \"700 0 0\"\r\n\"_color\" \"1 1 1\"\r\n}\r\n";
	const char* tieB = "// entity 9\r\n{\r\n\"classname\" \"light\"\r\n\"origin\" \"700 0 0\"\r\n\"_color\" \"1 1 1\"\r\n}\r\n";
	const char* tieBOut = "// entity 9\r\n{\r\n\"classname\" \"light\"\r\n\"origin\" \"700 0 0\"\r\n\"_color\" \"0 0 1\"\r\n}\r\n";
	const char* player = "// entity 10\r\n{\r\n\"classname\" \"info_player_start\"\r\n\"name\" \"info_player_start_0\"\r\n\"origin\" \"0 0 16\"\r\n}\r\n";
	const char* appended = "{\r\n\"classname\" \"light\"\r\n\"name\" \"light_new\"\r\n\"origin\" \"1 2 3\"\r\n\"_color\" \"1 1 0\"\r\n\"light_radius\" \"64 64 64\"\r\n}\r\n";

	idStr text;
	text += header;
	text += world;
	text += group;
	text += named;
	text += unnamed;
	text += commented;
	text += memOnly;
	text += moved;
	text += brushLight;
	text += tieA;
	text += tieB;
	text += player;

	idStr want;
	want += header;
	want += world;
	want += group;
	want += namedOut;
	want += unnamedOut;
	want += commentedOut;
	want += memOnlyOut;
	want += moved;
	want += brushLight;
	want += tieA;
	want += tieBOut;
	want += player;
	want += appended;

	// one changed key, one new key and one deleted key per light, plus keys that already match
	idList<LightCommit> commits;
	LightCommit& cNamed = commits.Alloc();
	cNamed = SelfTestCommit( "light_named", false, false, idVec3( 10, 20, 30 ), -1 );
	cNamed.dict.Set( "origin", "10 20 30" );
	cNamed.dict.Set( "_color", "0.25 0.5 1" );
	cNamed.dict.Set( "light_radius", "" );
	cNamed.dict.Set( "light_center", "0 0 8" );

	LightCommit& cUnnamed = commits.Alloc();
	cUnnamed = SelfTestCommit( "light_7", false, true, idVec3( -100, 50, 64 ), 3 );
	cUnnamed.dict.Set( "name", "light_7" );
	cUnnamed.dict.Set( "origin", "-100 50 64" );
	cUnnamed.dict.Set( "_color", "0.1 0.2 0.3" );
	cUnnamed.dict.Set( "light_radius", "" );

	LightCommit& cCommented = commits.Alloc();
	cCommented = SelfTestCommit( "light_commented", false, false, idVec3( 256, 0, 128 ), -1 );
	cCommented.dict.Set( "origin", "256 0 128" );
	cCommented.dict.Set( "_color", "0 1 0" );
	cCommented.dict.Set( "noshadows", "" );
	cCommented.dict.Set( "nospecular", "1" );

	LightCommit& cMemOnly = commits.Alloc();
	cMemOnly = SelfTestCommit( "light_mem", false, false, idVec3( 300, 300, 300 ), -1 );
	cMemOnly.dict.Set( "_color", "0.5 0.5 1" );
	cMemOnly.dict.Set( "light_radius", "" );
	cMemOnly.dict.Set( "light_center", "0 0 16" );

	LightCommit& cMoved = commits.Alloc();
	cMoved = SelfTestCommit( "light_moved", false, false, idVec3( 0, 0, 0 ), -1 );
	cMoved.dict.Set( "_color", "0 1 1" );

	LightCommit& cBrush = commits.Alloc();
	cBrush = SelfTestCommit( "light_brush", false, false, idVec3( 0, 0, 0 ), -1 );
	cBrush.dict.Set( "_color", "0 1 1" );

	LightCommit& cTie = commits.Alloc();
	cTie = SelfTestCommit( "light_tie", false, false, idVec3( 700, 0, 0 ), 9 );
	cTie.dict.Set( "_color", "0 0 1" );

	LightCommit& cNew = commits.Alloc();
	cNew = SelfTestCommit( "light_new", true, false, vec3_zero, -1 );
	cNew.dict.Set( "origin", "1 2 3" );
	cNew.dict.Set( "_color", "1 1 0" );
	cNew.dict.Set( "light_radius", "64 64 64" );
	cNew.dict.Set( "light_center", "" );

	idStr out;
	idList<LightSpliceResult> results;
	const int spliced = LightMapSplice( text, commits, out, results );

	const bool same = ( out.Length() == want.Length() && memcmp( out.c_str(), want.c_str(), out.Length() ) == 0 );
	test.Check( same, "splice: byte-identical outside the touched blocks; values replaced in place, \"\" lines removed, new keys before '}', comment and other lines kept in order" );
	if( !same )
	{
		SelfTestShowMismatch( out, want );
	}
	test.Check( spliced == 6, "splice: six of the eight committed lights written" );
	test.Check( results[ 0 ].spliced, "splice: named light located by name and origin" );
	test.Check( results[ 1 ].spliced && results[ 1 ].origin.Compare( idVec3( -100, 50, 64 ) ), "splice: unnamed light found by classname and origin, name written" );
	test.Check( results[ 2 ].spliced && out.Find( "\"origin\" \"256 0 128\"\r\n\"_color\" \"0 1 0\"" ) >= 0, "splice: comment lines kept (one with a quote and a brace), matching-value line untouched" );
	test.Check( results[ 3 ].spliced, "splice: a name in no block with an existing locator falls to the origin match" );
	test.Check( !results[ 4 ].spliced, "splice: named light whose origin moved in the file is skipped with a warning" );
	test.Check( !results[ 5 ].spliced, "splice: block with a nested '{' (brush entity) refused" );
	test.Check( results[ 6 ].spliced, "splice: two candidate blocks, the in-memory index breaks the tie" );
	test.Check( results[ 7 ].spliced && out.Find( appended ) == out.Length() - idStr::Length( appended ), "splice: new light appended as one block at the end" );

	// a second flush of the same commits after step 6 changes nothing
	for( int i = 0; i < commits.Num(); i++ )
	{
		if( results[ i ].spliced )
		{
			commits[ i ].isNew = false;
			commits[ i ].onDiskOrigin = results[ i ].origin;
		}
	}
	idStr again;
	idList<LightSpliceResult> resultsAgain;
	LightMapSplice( out, commits, again, resultsAgain );
	test.Check( again.Length() == out.Length() && memcmp( again.c_str(), out.c_str(), out.Length() ) == 0, "splice: second flush with no change is byte-identical" );

	// D49: Enter writes one light; every other pending light in the list stays as it is
	idStr filteredWant = text;
	filteredWant.Replace( named, namedOut );
	idStr filtered;
	idList<LightSpliceResult> filteredResults;
	const int filteredCount = LightMapSplice( text, commits, filtered, filteredResults, "light_named" );
	bool othersUntouched = true;
	for( int i = 1; i < filteredResults.Num(); i++ )
	{
		if( filteredResults[ i ].spliced )
		{
			othersUntouched = false;
		}
	}
	test.Check( filteredCount == 1 && filteredResults[ 0 ].spliced && othersUntouched && filtered.Cmp( filteredWant ) == 0,
				"splice: a filter on one of several pending lights changes exactly that block" );

	// LF files get LF lines
	idList<LightCommit> lfCommits;
	LightCommit& cLf = lfCommits.Alloc();
	cLf = SelfTestCommit( "a", false, false, vec3_zero, -1 );
	cLf.dict.Set( "k", "v" );
	idStr lfOut;
	LightMapSplice( "{\n\"classname\" \"light\"\n\"name\" \"a\"\n}\n", lfCommits, lfOut, results );
	test.Check( lfOut.Cmp( "{\n\"classname\" \"light\"\n\"name\" \"a\"\n\"k\" \"v\"\n}\n" ) == 0, "splice: inserted lines use the file's line ending" );

	test.Check( LightMapSplice( "{\r\n\"classname\" \"light\"\r\n", lfCommits, lfOut, results ) == -1, "splice: unbalanced text refused" );

	// MA-7 / ST-6: a key whose value is on the next line marks the block, which is refused
	const idStr brokenText = "{\n\"classname\" \"light\"\n\"name\" \"a\"\n\"k\"\n\"old\"\n}\n";
	test.Check( LightMapSplice( brokenText, lfCommits, lfOut, results ) == 0 && !results[ 0 ].spliced && lfOut.Cmp( brokenText ) == 0,
				"splice: a block with a key whose value is not on its line is refused" );

	// an empty file has nothing to locate: a new light is warned about, never made the whole file
	idList<LightCommit> newCommits;
	LightCommit& cNewOnly = newCommits.Alloc();
	cNewOnly = SelfTestCommit( "light_new", true, false, vec3_zero, -1 );
	cNewOnly.dict.Set( "origin", "1 2 3" );
	test.Check( LightMapSplice( "", newCommits, lfOut, results ) == 0 && !results[ 0 ].spliced && lfOut.IsEmpty(), "splice: an empty file gets nothing, the new light is warned about" );
}

static bool SelfTestFinite( const idVec3& v )
{
	for( int i = 0; i < 3; i++ )
	{
		if( v[ i ] != v[ i ] || idMath::Fabs( v[ i ] ) > 1e30f )
		{
			return false;
		}
	}
	return true;
}

bool SelfTestNear( float a, float b, float epsilon )
{
	return idMath::Fabs( a - b ) <= epsilon;
}

// finite and inside the world bounds
static bool SelfTestInWorld( const idVec3& v )
{
	const float limit = ( float )MAX_WORLD_COORD;
	return SelfTestFinite( v ) && idMath::Fabs( v.x ) < limit && idMath::Fabs( v.y ) < limit && idMath::Fabs( v.z ) < limit;
}

// world centre of a spot's bounds with the renderer's depth rules (absent start = ( 0, 0, 0 ),
// absent end = the target, zNear >= 8, zFar >= 16)
static idVec3 SelfTestSpotCenter( const LightInfo& light, float* zNearOut, float* zFarOut )
{
	const idVec3 n = light.lightTarget / light.lightTarget.Length();
	const idVec3 start = light.explicitStartEnd ? light.lightStart : vec3_zero;
	const idVec3 end = light.explicitStartEnd ? light.lightEnd : light.lightTarget;
	const float zNear = Max( start * n, 8.0f );
	const float zFar = Max( end * n, 16.0f );
	if( zNearOut )
	{
		*zNearOut = zNear;
	}
	if( zFarOut )
	{
		*zFarOut = zFar;
	}
	return light.origin + SpotBoundsCenter( light.angles.ToMat3(), light.lightTarget, light.lightRight, light.lightUp, zNear, zFar );
}

static bool SelfTestSamePose( const LightInfo& a, const LightInfo& b )
{
	LightPose pa;
	LightPose pb;
	pa.Capture( a );
	pb.Capture( b );
	return memcmp( &pa, &pb, sizeof( pa ) ) == 0;
}

// WP-LE2: AUTO and the Q, E, R modals on synthetic lights (the cvar defaults as sensitivities)
void SelfTestGeometry( LightSelfTest& test )
{
	const float scaleSens = 0.004f;
	const float wheelSens = 0.10f;
	const float rotSens = 0.25f;
	const float rotWheelSens = 5.0f;

	// ---- spot AUTO: Doom's default spot (left-handed), turned 30 degrees
	LightInfo spot;
	spot.DefaultProjected();
	spot.origin.Set( 100.0f, 200.0f, 50.0f );
	spot.angles.Set( 0.0f, 30.0f, 0.0f );
	const idMat3 spotAxis = spot.angles.ToMat3();

	LightAutoBase spotBase;
	AutoCaptureBase( spot, spotBase );

	LightInfo spotAuto = spot;
	const idVec3 spotAim = spot.origin + idVec3( 300.0f, 100.0f, -50.0f );
	const float spotL = ( spotAim - spot.origin ).Length();
	const bool spotMoved = AutoAimSpot( spotAuto, spotBase, spotAim );
	const idVec3 sn = spotAuto.lightTarget / spotAuto.lightTarget.Length();

	test.Check( spotMoved && SelfTestNear( spotAuto.lightTarget.Length(), spotL, 1e-2f ), "spot AUTO: |target| = L" );
	test.Check( ( spot.origin + spotAxis * spotAuto.lightTarget ).Compare( spotAim, 1e-2f ), "spot AUTO: the far plane centre is the aim point" );
	test.Check( SelfTestNear( spotAuto.lightRight.Length(), spotBase.farHalfWidth, 1e-3f ) && SelfTestNear( spotAuto.lightUp.Length(), spotBase.farHalfHeight, 1e-3f )
				&& SelfTestNear( spotBase.farHalfWidth, 128.0f, 1e-3f ), "spot AUTO: far half sizes W0 / H0 kept" );
	test.Check( idMath::Fabs( spotAuto.lightRight * sn ) < 1e-3f && idMath::Fabs( spotAuto.lightUp * sn ) < 1e-3f, "spot AUTO: r and u perpendicular to n" );
	const float spotSide = ( spotAuto.lightRight.Cross( spotAuto.lightUp ) * spotAuto.lightTarget > 0.0f ) ? 1.0f : -1.0f;
	test.Check( spotBase.handedness == -1.0f && spotSide == spotBase.handedness, "spot AUTO: handedness preserved" );

	// MA-2 (a): r x n is always left-handed, so a right-handed spot must have its up flipped back
	LightInfo spotRightHanded = spot;
	spotRightHanded.lightUp = -spot.lightUp;
	LightAutoBase spotRightHandedBase;
	AutoCaptureBase( spotRightHanded, spotRightHandedBase );
	AutoAimSpot( spotRightHanded, spotRightHandedBase, spotAim );
	const float rightHandedSide = ( spotRightHanded.lightRight.Cross( spotRightHanded.lightUp ) * spotRightHanded.lightTarget > 0.0f ) ? 1.0f : -1.0f;
	test.Check( spotRightHandedBase.handedness == 1.0f && rightHandedSide == 1.0f, "spot AUTO: a right-handed spot (up negated) keeps h0 = +1" );
	test.Check( spotAuto.origin == spot.origin && spotAuto.angles == spot.angles, "spot AUTO: apex and axis unchanged" );

	LightInfo spotUp = spot;
	LightAutoBase spotUpBase;
	AutoCaptureBase( spot, spotUpBase );
	AutoAimSpot( spotUp, spotUpBase, spot.origin + idVec3( 0.0f, 0.0f, 500.0f ) );
	LightInfo spotDown = spot;
	AutoAimSpot( spotDown, spotUpBase, spot.origin + idVec3( 0.0f, 0.0f, -500.0f ) );
	test.Check( SelfTestFinite( spotUp.lightRight ) && SelfTestFinite( spotUp.lightUp ) && SelfTestFinite( spotDown.lightRight ) && SelfTestFinite( spotDown.lightUp )
				&& SelfTestNear( spotUp.lightRight.Length(), 128.0f, 1e-2f ) && SelfTestNear( spotDown.lightRight.Length(), 128.0f, 1e-2f ),
				"spot AUTO: straight up and straight down give no NaN" );

	LightInfo spotExplicit = spot;
	spotExplicit.explicitStartEnd = true;
	spotExplicit.lightStart.Set( 0.0f, 0.0f, -32.0f );
	spotExplicit.lightEnd = spotExplicit.lightTarget;
	LightAutoBase spotExplicitBase;
	AutoCaptureBase( spotExplicit, spotExplicitBase );
	AutoAimSpot( spotExplicit, spotExplicitBase, spotAim );
	const idVec3 sen = spotExplicit.lightTarget / spotExplicit.lightTarget.Length();
	test.Check( spotExplicit.lightStart.Compare( sen * 32.0f, 1e-3f ) && spotExplicit.lightEnd == spotExplicit.lightTarget, "spot AUTO: explicit start = n * min( zNear0, L / 2 ), end = target" );

	// ---- point lights hold in AUTO (D46): the dispatch RunFrame uses writes nothing for them
	LightInfo point;
	point.DefaultPoint();
	point.origin.Set( -50.0f, 20.0f, 100.0f );
	LightAutoBase pointBase;
	AutoCaptureBase( point, pointBase );

	LightInfo pointHeld = point;
	const idVec3 pointAim = point.origin + idVec3( 200.0f, -300.0f, 120.0f );
	const idVec3 someView( 0.0f, 1.0f, 0.0f );
	const bool pointWritten = AutoAimLight( pointHeld, pointBase, pointAim, &someView );
	LightInfo spotDispatched = spot;
	LightAutoBase spotDispatchedBase;
	AutoCaptureBase( spot, spotDispatchedBase );
	const bool spotWritten = AutoAimLight( spotDispatched, spotDispatchedBase, spotAim, &someView );
	test.Check( !pointWritten && SelfTestSamePose( pointHeld, point ) && spotWritten && SelfTestSamePose( spotDispatched, spotAuto ),
				"AUTO: a point light holds (D46), a spot still re-aims" );

	// R expects a frame the user has aimed: A[2] on the aim, A[0] horizontal to the viewer's left,
	// right-handed; built here, since AUTO no longer aims point lights
	LightInfo pointAimed = point;
	idVec3 pn = pointAim - point.origin;
	pn.Normalize();
	idMat3 aimFrame;
	aimFrame[2] = pn;
	aimFrame[0] = LE_WorldUp.Cross( pn );
	aimFrame[0].Normalize();
	aimFrame[1] = aimFrame[2].Cross( aimFrame[0] );
	pointAimed.angles = aimFrame.ToAngles();
	const idMat3 pa = pointAimed.angles.ToMat3();

	// R4-3: at modal entry a sphere turns its frame to the aim, a shaped point light keeps its own
	LightInfo sphereEntry = point;
	LightAutoBase sphereBase;
	AutoCaptureBase( point, sphereBase );
	const bool sphereAligned = ModalAlignSphere( sphereEntry, sphereBase, pointAim );
	const idMat3 sa = sphereEntry.angles.ToMat3();
	test.Check( sphereAligned && sa[2].Compare( pn, 1e-3f ) && idMath::Fabs( sa[0].z ) < 1e-3f && sa[0].Cross( sa[1] ) * sa[2] > 0.999f,
				"modal entry: a point-light sphere gets axis[2] on the aim, A[0] horizontal, right-handed" );

	LightInfo hotdog = point;
	hotdog.lightRadius.Set( 300.0f, 300.0f, 600.0f );
	hotdog.equalRadius = false;
	hotdog.angles.Set( 10.0f, 40.0f, 0.0f );
	LightInfo hotdogEntry = hotdog;
	const bool hotdogAligned = ModalAlignSphere( hotdogEntry, sphereBase, pointAim );
	test.Check( !hotdogAligned && hotdogEntry.angles == hotdog.angles, "modal entry: a shaped point light (unequal radii) keeps its angles" );

	// ---- sun AUTO
	LightInfo sun;
	sun.DefaultSun();
	LightAutoBase sunBase;
	AutoCaptureBase( sun, sunBase );
	LightInfo sunAuto = sun;
	idVec3 view( 1.0f, 2.0f, -0.5f );
	view.Normalize();
	AutoAimSun( sunAuto, sunBase, view );
	test.Check( sunAuto.lightCenter.Compare( -view * sun.lightCenter.Length(), 1e-3f ) && sunAuto.hasCenter && sunAuto.lightRadius == sun.lightRadius,
				"sun AUTO: lightCenter = -view * |lc0| in world space, box unchanged" );

	// MA-2 (b): a sun without light_center still gets a direction
	LightInfo sunNoCenter = sun;
	sunNoCenter.lightCenter.Zero();
	sunNoCenter.hasCenter = false;
	LightAutoBase sunNoCenterBase;
	AutoCaptureBase( sunNoCenter, sunNoCenterBase );
	AutoAimSun( sunNoCenter, sunNoCenterBase, view );
	test.Check( sunNoCenter.lightCenter.Compare( -view, 1e-4f ) && sunNoCenter.hasCenter, "sun AUTO: a sun without light_center gets |lightCenter| = 1 along -view" );

	// ---- Q
	float zNearBefore, zFarBefore, zNearNeutral, zFarNeutral;
	const idVec3 centerBefore = SelfTestSpotCenter( spot, &zNearBefore, &zFarBefore );

	LightInfo spotNeutral = spot;
	ModalScale( spotNeutral, spot, 0.0f, scaleSens );
	const idVec3 centerNeutral = SelfTestSpotCenter( spotNeutral, &zNearNeutral, &zFarNeutral );
	test.Check( spotNeutral.explicitStartEnd && centerNeutral.Compare( centerBefore, 1e-3f ) && SelfTestNear( zNearNeutral, zNearBefore, 1e-3f ) && SelfTestNear( zFarNeutral, zFarBefore, 1e-3f ),
				"Q spot: implicit start/end made explicit render-neutrally" );

	LightInfo spotScaled = spot;
	const float s = idMath::Exp( 100.0f * scaleSens );
	ModalScale( spotScaled, spot, 100.0f, scaleSens );
	const idVec3 n0 = spot.lightTarget / spot.lightTarget.Length();
	test.Check( ( SelfTestSpotCenter( spotScaled, NULL, NULL ) - centerBefore ).Length() < 0.01f, "Q spot: world bounds centre invariant to 0.01" );

	// a frustum not aligned with its light's axes, on a pitched and rolled light: a local-space
	// bounds centre would drift here, the world one does not
	LightInfo spotTilted = spotAuto;
	spotTilted.angles.Set( 20.0f, 30.0f, 10.0f );
	const idVec3 tiltedBefore = SelfTestSpotCenter( spotTilted, NULL, NULL );
	LightInfo tiltedScaled = spotTilted;
	ModalScale( tiltedScaled, spotTilted, 150.0f, scaleSens );
	test.Check( ( SelfTestSpotCenter( tiltedScaled, NULL, NULL ) - tiltedBefore ).Length() < 0.01f, "Q spot: centre invariant for a skewed frustum on a pitched and rolled light" );
	test.Check( spotScaled.lightTarget.Compare( spot.lightTarget * s, 1e-3f ) && spotScaled.lightRight.Compare( spot.lightRight * s, 1e-3f ) && spotScaled.lightUp.Compare( spot.lightUp * s, 1e-3f )
				&& spotScaled.lightStart.Compare( n0 * 8.0f * s, 1e-3f ) && spotScaled.lightEnd.Compare( spot.lightTarget * s, 1e-3f ), "Q spot: the five vectors scaled by s" );

	LightInfo pointScaled = point;
	ModalScale( pointScaled, point, 100.0f, scaleSens );
	test.Check( pointScaled.lightRadius.Compare( point.lightRadius * s, 1e-3f ) && pointScaled.origin == point.origin, "Q point: radius r0 * s, origin fixed" );

	// MA-1: mouse left shrinks an implicit-start spot; the near plane stays pinned at the renderer's 8
	LightInfo spotShrunk = spot;
	const float sLeft = idMath::Exp( -100.0f * scaleSens );
	ModalScale( spotShrunk, spot, -100.0f, scaleSens );
	test.Check( spotShrunk.lightTarget.Compare( spot.lightTarget * sLeft, 1e-3f ) && spotShrunk.lightStart.Compare( n0 * 8.0f, 1e-3f )
				&& ( SelfTestSpotCenter( spotShrunk, NULL, NULL ) - centerBefore ).Length() < 0.01f, "Q spot: mouse left (s < 1) shrinks an implicit-start spot, near plane at 8, centre kept" );

	// an explicit start at depth 2 (the renderer reads 8) on the skewed, tilted spot: entering Q
	// renders the identical light, and scaling down keeps the world centre
	LightInfo spotShallow = spotTilted;
	const idVec3 nt = spotTilted.lightTarget / spotTilted.lightTarget.Length();
	spotShallow.explicitStartEnd = true;
	spotShallow.lightStart = nt * 2.0f;
	spotShallow.lightEnd = spotShallow.lightTarget;
	float zNearShallow, zFarShallow, zNearEntry, zFarEntry;
	const idVec3 shallowBefore = SelfTestSpotCenter( spotShallow, &zNearShallow, &zFarShallow );
	LightInfo shallowEntry = spotShallow;
	ModalScale( shallowEntry, spotShallow, 0.0f, scaleSens );
	const idVec3 shallowAtEntry = SelfTestSpotCenter( shallowEntry, &zNearEntry, &zFarEntry );
	test.Check( shallowEntry.origin.Compare( spotShallow.origin, 1e-4f ) && shallowEntry.lightTarget.Compare( spotShallow.lightTarget, 1e-4f )
				&& shallowEntry.lightRight.Compare( spotShallow.lightRight, 1e-4f ) && shallowEntry.lightUp.Compare( spotShallow.lightUp, 1e-4f )
				&& SelfTestNear( zNearEntry, zNearShallow, 1e-3f ) && SelfTestNear( zFarEntry, zFarShallow, 1e-3f ) && shallowAtEntry.Compare( shallowBefore, 1e-3f ),
				"Q spot: explicit start at depth 2, entering Q (s = 1) renders the identical light" );
	LightInfo shallowScaled = spotShallow;
	ModalScale( shallowScaled, spotShallow, -80.0f, scaleSens );
	test.Check( ( SelfTestSpotCenter( shallowScaled, NULL, NULL ) - shallowBefore ).Length() < 0.01f && shallowScaled.lightTarget.Length() < spotShallow.lightTarget.Length(),
				"Q spot: explicit start at depth 2, scaling down keeps the world centre" );

	// VF-1: a far plane the renderer already holds at 16 (end depth 10, start depth 9.5): entering
	// Q (s = 1) or E (no counts) renders the identical light
	LightInfo spotShort = spot;
	spotShort.explicitStartEnd = true;
	spotShort.lightStart = n0 * 9.5f;
	spotShort.lightEnd = n0 * 10.0f;
	float zNearShort, zFarShort, zNearQ, zFarQ;
	const idVec3 shortBefore = SelfTestSpotCenter( spotShort, &zNearShort, &zFarShort );
	LightInfo shortQ = spotShort;
	ModalScale( shortQ, spotShort, 0.0f, scaleSens );
	const idVec3 shortAfterQ = SelfTestSpotCenter( shortQ, &zNearQ, &zFarQ );
	LightInfo shortE = spotShort;
	ModalStretch( shortE, spotShort, 0.0f, 0.0f, 0.0f, scaleSens, wheelSens );
	test.Check( shortQ.origin.Compare( spotShort.origin, 1e-4f ) && shortQ.lightTarget.Compare( spotShort.lightTarget, 1e-4f ) && shortQ.lightEnd.Compare( spotShort.lightEnd, 1e-4f )
				&& shortQ.lightStart.Compare( spotShort.lightStart, 1e-4f ) && shortAfterQ.Compare( shortBefore, 1e-3f ) && SelfTestNear( zNearQ, zNearShort, 1e-3f )
				&& SelfTestNear( zFarQ, zFarShort, 1e-3f ) && SelfTestSamePose( shortE, spotShort ), "Q and E: an explicit spot with end depth 10 renders the identical light on entry" );

	// ---- E
	const float sx = idMath::Exp( 50.0f * scaleSens );
	const float sy = idMath::Exp( 30.0f * scaleSens );
	const float sz = idMath::Exp( 3.0f * wheelSens );

	LightInfo spotStretched = spot;
	ModalStretch( spotStretched, spot, 50.0f, -30.0f, 3.0f, scaleSens, wheelSens );
	test.Check( spotStretched.lightRight.Compare( spot.lightRight * sx, 1e-3f ) && spotStretched.lightUp.Compare( spot.lightUp * sy, 1e-3f )
				&& spotStretched.lightTarget.Compare( spot.lightTarget * sz, 1e-3f ) && spotStretched.origin == spot.origin, "E spot: per-axis factors, apex fixed" );

	LightInfo pointTurned = point;
	pointTurned.angles.Set( 10.0f, 40.0f, 0.0f );
	const idMat3 pointTurnedAxis = pointTurned.angles.ToMat3();
	LightInfo pointStretched = pointTurned;
	ModalStretch( pointStretched, pointTurned, 50.0f, -30.0f, 3.0f, scaleSens, wheelSens );
	const idVec3 nearFaceBefore = pointTurned.origin - pointTurnedAxis[2] * pointTurned.lightRadius.z;
	const idVec3 nearFaceAfter = pointStretched.origin - pointTurnedAxis[2] * pointStretched.lightRadius.z;
	test.Check( pointStretched.lightRadius.Compare( idVec3( 300.0f * sx, 300.0f * sy, 300.0f * sz ), 1e-2f ) && !pointStretched.equalRadius
				&& pointStretched.origin.Compare( pointTurned.origin + pointTurnedAxis[2] * ( 300.0f * ( sz - 1.0f ) ), 1e-2f ) && nearFaceAfter.Compare( nearFaceBefore, 1e-2f ),
				"E point: per-axis factors, origin moved r0.z * ( sz - 1 ) along the aim, -Z face fixed" );

	LightInfo sunStretched = sun;
	ModalStretch( sunStretched, sun, 0.0f, 0.0f, 3.0f, scaleSens, wheelSens );
	test.Check( sunStretched.origin.Compare( sun.origin + sun.angles.ToMat3()[2] * ( sun.lightRadius.z * ( sz - 1.0f ) ), 1e-2f ), "E sun: origin moved along the aim like a point light" );

	// MA-2 (c): an explicit spot (start = n * 32, end = target after AUTO)
	LightInfo explicitStretched = spotExplicit;
	ModalStretch( explicitStretched, spotExplicit, 0.0f, 0.0f, 3.0f, scaleSens, wheelSens );
	test.Check( explicitStretched.lightStart == spotExplicit.lightStart && explicitStretched.lightEnd.Compare( spotExplicit.lightEnd * sz, 1e-3f ), "E explicit spot: start kept, end = end0 * sz" );

	// MA-4: wheel far down stops the far plane one unit beyond the near one
	LightInfo explicitSquashed = spotExplicit;
	ModalStretch( explicitSquashed, spotExplicit, 0.0f, 0.0f, -50.0f, scaleSens, wheelSens );
	const idVec3 explicitN = spotExplicit.lightTarget / spotExplicit.lightTarget.Length();
	test.Check( SelfTestNear( explicitSquashed.lightEnd * explicitN, Max( spotExplicit.lightStart * explicitN, 8.0f ) + 1.0f, 1e-2f ), "E explicit spot: wheel down keeps end one unit beyond max( start, 8 )" );

	LightInfo explicitRotated = spotExplicit;
	ModalRotate( explicitRotated, spotExplicit, 60.0f, -40.0f, 1.0f, rotSens, rotWheelSens );
	idVec3 rotatedAim = explicitRotated.lightTarget;
	rotatedAim.Normalize();
	test.Check( explicitRotated.lightStart.Compare( rotatedAim * spotExplicit.lightStart.Length(), 1e-2f ) && explicitRotated.lightEnd.Compare( explicitRotated.lightTarget, 1e-2f )
				&& !explicitRotated.lightTarget.Compare( spotExplicit.lightTarget, 1.0f ), "R explicit spot: start and end turn with the target" );

	// EB-10: a runaway mouse saturates at the clamp, finite and inside the world
	LightInfo pointHuge = point;
	ModalScale( pointHuge, point, 1e6f, scaleSens );
	LightInfo spotHuge = spot;
	ModalScale( spotHuge, spot, 1e6f, scaleSens );
	LightInfo stretchHuge = pointTurned;
	ModalStretch( stretchHuge, pointTurned, 1e6f, -1e6f, 1e6f, scaleSens, wheelSens );
	test.Check( SelfTestInWorld( pointHuge.lightRadius ) && SelfTestInWorld( spotHuge.origin ) && SelfTestInWorld( spotHuge.lightTarget ) && SelfTestInWorld( spotHuge.lightRight )
				&& SelfTestInWorld( spotHuge.lightUp ) && SelfTestInWorld( spotHuge.lightStart ) && SelfTestInWorld( spotHuge.lightEnd )
				&& SelfTestInWorld( stretchHuge.lightRadius ) && SelfTestInWorld( stretchHuge.origin )
				&& pointHuge.lightRadius.Compare( point.lightRadius * 100.0f, 1e-2f ) && spotHuge.lightTarget.Compare( spot.lightTarget * 100.0f, 1e-2f )
				&& stretchHuge.lightRadius.Compare( pointTurned.lightRadius * 100.0f, 1e-2f ), "Q and E: a million counts give finite values inside the world, factor = the clamp (100)" );

	// ---- R, on the aimed point and the AUTO-aligned spot from above
	LightInfo pointRolled = pointAimed;
	ModalRotate( pointRolled, pointAimed, 90.0f / rotSens, 0.0f, 0.0f, rotSens, rotWheelSens );
	test.Check( pointRolled.angles.ToMat3()[0].Compare( pa[1], 1e-3f ), "R point: 90 degree mouse-right roll gives A[0]' = +A[1] (clockwise seen from behind)" );

	LightInfo spotRolled = spotAuto;
	ModalRotate( spotRolled, spotAuto, 90.0f / rotSens, 0.0f, 0.0f, rotSens, rotWheelSens );
	idVec3 rolledRight = spotRolled.lightRight;
	rolledRight.Normalize();
	idVec3 baseUp = spotAuto.lightUp;
	baseUp.Normalize();
	test.Check( rolledRight.Compare( -baseUp, 1e-3f ), "R spot: 90 degree mouse-right roll gives r' = -u" );

	LightInfo pointPitched = pointAimed;
	ModalRotate( pointPitched, pointAimed, 0.0f, -10.0f / rotSens, 0.0f, rotSens, rotWheelSens );
	const idVec3 spotUpLocal = spotAxis.Transpose() * LE_WorldUp;
	LightInfo spotPitched = spotAuto;
	ModalRotate( spotPitched, spotAuto, 0.0f, -10.0f / rotSens, 0.0f, rotSens, rotWheelSens );
	idVec3 pitchedAim = spotPitched.lightTarget;
	pitchedAim.Normalize();
	test.Check( pointPitched.angles.ToMat3()[2] * LE_WorldUp > pa[2] * LE_WorldUp && pitchedAim * spotUpLocal > sn * spotUpLocal, "R: 10 degree mouse-up pitch raises the aim (point and spot)" );

	LightInfo pointYawed = pointAimed;
	ModalRotate( pointYawed, pointAimed, 0.0f, 0.0f, 10.0f / rotWheelSens, rotSens, rotWheelSens );
	LightInfo spotYawed = spotAuto;
	ModalRotate( spotYawed, spotAuto, 0.0f, 0.0f, 10.0f / rotWheelSens, rotSens, rotWheelSens );
	idVec3 yawedAim = spotYawed.lightTarget;
	yawedAim.Normalize();
	idVec3 spotRight = spotAuto.lightRight;
	spotRight.Normalize();
	test.Check( pointYawed.angles.ToMat3()[2] * -pa[0] < pa[2] * -pa[0] && yawedAim * spotRight < sn * spotRight, "R: 10 degree wheel-up yaw turns the aim to the viewer's left (point and spot)" );

	// ---- D17: results depend only on modalBase and the counts (an earlier frame's counts leave no
	// trace); cancel is the assignment cur = modalBase, exact by construction
	LightInfo twice = spot;
	ModalScale( twice, spot, 40.0f, scaleSens );
	ModalScale( twice, spot, 100.0f, scaleSens );
	LightInfo pointTwice = pointAimed;
	ModalRotate( pointTwice, pointAimed, 30.0f, 20.0f, 0.0f, rotSens, rotWheelSens );
	ModalRotate( pointTwice, pointAimed, 120.0f, -60.0f, 1.0f, rotSens, rotWheelSens );
	LightInfo pointOnce = pointAimed;
	ModalRotate( pointOnce, pointAimed, 120.0f, -60.0f, 1.0f, rotSens, rotWheelSens );
	test.Check( SelfTestSamePose( twice, spotScaled ) && SelfTestSamePose( pointTwice, pointOnce ), "modals: Q and R, no per-frame integration" );

	LightInfo stretchTwice = pointTurned;
	ModalStretch( stretchTwice, pointTurned, 20.0f, 10.0f, 1.0f, scaleSens, wheelSens );
	ModalStretch( stretchTwice, pointTurned, 50.0f, -30.0f, 3.0f, scaleSens, wheelSens );
	LightInfo spotStretchTwice = spotExplicit;
	ModalStretch( spotStretchTwice, spotExplicit, -20.0f, 15.0f, -2.0f, scaleSens, wheelSens );
	ModalStretch( spotStretchTwice, spotExplicit, 0.0f, 0.0f, 3.0f, scaleSens, wheelSens );
	test.Check( SelfTestSamePose( stretchTwice, pointStretched ) && SelfTestSamePose( spotStretchTwice, explicitStretched ), "modals: E, no per-frame integration (point and explicit spot)" );
}

// hue, saturation and max( r, g, b ) of a colour, through the same pure ImGui converter
static void SelfTestHsv( const idVec3& color, float& h, float& s, float& intensity )
{
	intensity = Max3( color.x, color.y, color.z );
	float v;
	ImGui::ColorConvertRGBtoHSV( color.x / intensity, color.y / intensity, color.z / intensity, h, s, v );
}

// WP-LE3: the T modal
void SelfTestColor( LightSelfTest& test )
{
	const float hueSens = 0.0015f;
	const float intSens = 0.004f;
	const float maxIntensity = 8.0f;
	float h, s, intensity;

	LightInfo red;
	red.color.Set( 1.0f, 0.0f, 0.0f );

	LightInfo forward = red;
	ModalColor( forward, red, 1.25f / hueSens, 0.0f, hueSens, intSens, maxIntensity );
	SelfTestHsv( forward.color, h, s, intensity );
	test.Check( SelfTestNear( h, 0.25f, 1e-3f ) && SelfTestNear( s, 1.0f, 1e-3f ), "T: hue wraps forward through 1.0" );

	LightInfo backward = red;
	ModalColor( backward, red, -0.25f / hueSens, 0.0f, hueSens, intSens, maxIntensity );
	SelfTestHsv( backward.color, h, s, intensity );
	test.Check( SelfTestNear( h, 0.75f, 1e-3f ), "T: hue wraps backward through 0" );

	LightInfo bright = red;
	ModalColor( bright, red, 0.0f, -100000.0f, hueSens, intSens, maxIntensity );
	LightInfo dim = red;
	ModalColor( dim, red, 0.0f, 100000.0f, hueSens, intSens, maxIntensity );
	LightInfo up = red;
	ModalColor( up, red, 0.0f, -100.0f, hueSens, intSens, maxIntensity );
	test.Check( SelfTestNear( Max3( bright.color.x, bright.color.y, bright.color.z ), maxIntensity, 1e-3f ) && SelfTestNear( Max3( dim.color.x, dim.color.y, dim.color.z ), 0.01f, 1e-5f )
				&& SelfTestNear( up.color.x, idMath::Exp( 100.0f * intSens ), 1e-3f ), "T: mouse up brightens, intensity clamps to [ 0.01, le_maxIntensity ]" );

	LightInfo white;
	white.color.Set( 1.0f, 1.0f, 1.0f );
	LightInfo gold = white;
	ModalColor( gold, white, 0.0f, 0.0f, hueSens, intSens, maxIntensity );
	SelfTestHsv( gold.color, h, s, intensity );
	test.Check( SelfTestNear( h, 0.125f, 1e-3f ) && SelfTestNear( s, 0.25f, 1e-3f ) && SelfTestNear( intensity, 1.0f, 1e-4f ), "T: a white light starts as gold, hue 0.125 / saturation 0.25" );

	LightInfo goldWalked = white;
	ModalColor( goldWalked, white, 300.0f, 0.0f, hueSens, intSens, maxIntensity );
	SelfTestHsv( goldWalked.color, h, s, intensity );
	test.Check( SelfTestNear( h, 0.125f + 300.0f * hueSens, 1e-3f ) && SelfTestNear( s, 0.25f, 1e-3f ), "T: the white light keeps saturation 0.25 while the hue walks" );

	LightInfo colored;
	colored.color.Set( 2.0f, 1.0f, 0.5f );
	float h0, s0, i0;
	SelfTestHsv( colored.color, h0, s0, i0 );
	LightInfo coloredWalked = colored;
	ModalColor( coloredWalked, colored, 200.0f, 0.0f, hueSens, intSens, maxIntensity );
	SelfTestHsv( coloredWalked.color, h, s, intensity );
	test.Check( SelfTestNear( s, s0, 1e-3f ) && SelfTestNear( intensity, i0, 1e-3f ) && SelfTestNear( h, idMath::Frac( h0 + 200.0f * hueSens ), 1e-3f ),
				"T: a coloured light keeps its own saturation and intensity" );

	// MA-2 (d): the intensity is the largest channel, whichever it is
	LightInfo blue;
	blue.color.Set( 0.2f, 0.2f, 1.0f );
	LightInfo blueEntry = blue;
	ModalColor( blueEntry, blue, 0.0f, 0.0f, hueSens, intSens, maxIntensity );
	test.Check( SelfTestNear( Max3( blueEntry.color.x, blueEntry.color.y, blueEntry.color.z ), 1.0f, 1e-4f ) && blueEntry.color.Compare( blue.color, 1e-3f ),
				"T: a light whose largest channel is blue keeps max = 1 at entry" );

	// D17: an earlier frame's counts leave no trace
	LightInfo colorTwice = colored;
	ModalColor( colorTwice, colored, 80.0f, 20.0f, hueSens, intSens, maxIntensity );
	ModalColor( colorTwice, colored, 200.0f, 0.0f, hueSens, intSens, maxIntensity );
	test.Check( colorTwice.color == coloredWalked.color, "T: no per-frame integration" );

	// le_maxIntensity default 64.0 and HDR reach/clamp in both T modal and 3D gizmo
	const float defaultMaxIntensity = ( float )atof( le_maxIntensity.GetDefaultString() );
	const float hdrMaxIntensity = 64.0f;
	LightInfo hdrMid = red;
	ModalColor( hdrMid, red, 0.0f, -idMath::Log( 32.0f ) / intSens, hueSens, intSens, hdrMaxIntensity );
	LightInfo hdrClamp = red;
	ModalColor( hdrClamp, red, 0.0f, -100000.0f, hueSens, intSens, hdrMaxIntensity );
	LightInfo gizmoBase;
	gizmoBase.DefaultPoint();
	const idVec3 gizmoTint( 1.0f, 0.5f, 0.25f );
	idVec3 gizmoShown;
	LightInfo gizmoMid = gizmoBase;
	const float gizmoMidInt = LightGizmoApplyIntensity( gizmoMid, gizmoTint, 1.0f, idMath::Log( 32.0f ) / 0.008f, false, false, 0.1f, hdrMaxIntensity, gizmoShown );
	LightInfo gizmoHi = gizmoBase;
	const float gizmoHiInt = LightGizmoApplyIntensity( gizmoHi, gizmoTint, 1.0f, 5000.0f, false, false, 0.1f, hdrMaxIntensity, gizmoShown );
	test.Check( SelfTestNear( defaultMaxIntensity, 64.0f, 1e-4f )
				&& SelfTestNear( Max3( hdrMid.color.x, hdrMid.color.y, hdrMid.color.z ), 32.0f, 1e-2f )
				&& SelfTestNear( Max3( hdrClamp.color.x, hdrClamp.color.y, hdrClamp.color.z ), hdrMaxIntensity, 1e-3f )
				&& SelfTestNear( gizmoMidInt, 32.0f, 1e-2f )
				&& gizmoMid.color.Compare( gizmoTint * gizmoMidInt, 1e-3f )
				&& SelfTestNear( gizmoHiInt, hdrMaxIntensity, 1e-4f )
				&& gizmoHi.color.Compare( gizmoTint * hdrMaxIntensity, 1e-3f ),
				"T & Gizmo: le_maxIntensity defaults to 64.0; ModalColor and LightGizmoApplyIntensity smoothly reach 32.0 and clamp cleanly at 64.0" );
}

// a ToDict dict merged onto a light as idGameEdit::EntityChangeSpawnArgs merges it ("" deletes the key)
void SelfTestMerge( idDict& light, const idDict& d )
{
	for( int i = 0; i < d.GetNumKeyVals(); i++ )
	{
		const idKeyValue* kv = d.GetKeyVal( i );
		if( kv->GetValue().IsEmpty() )
		{
			light.Delete( kv->GetKey() );
		}
		else
		{
			light.Set( kv->GetKey(), kv->GetValue() );
		}
	}
}

bool SelfTestDeletes( const idDict& written, const char* key )
{
	return written.FindKey( key ) != NULL && written.GetString( key )[ 0 ] == '\0';
}

// parse, write, merge and parse again: the second parse gives the first; rotations compared as matrices
bool SelfTestRoundTrip( const idDict& spawnArgs, LightInfo& first, LightInfo& second, idDict& written )
{
	first.FromDict( &spawnArgs );
	written.Clear();
	first.ToDict( &written );
	idDict merged = spawnArgs;
	SelfTestMerge( merged, written );
	second.FromDict( &merged );

	return memcmp( &first.emitter, &second.emitter, sizeof( first.emitter ) ) == 0 && first.lightType == second.lightType
		   && first.autoRange == second.autoRange && first.lightRadius.Compare( second.lightRadius, 1e-2f )
		   && first.angles.ToMat3().Compare( second.angles.ToMat3(), 1e-4f );
}

// the emitter keys of each shape, a texture light and the Texture tab
void SelfTestEmitterKeys( LightSelfTest& test )
{
	LightInfo first;
	LightInfo second;
	idDict written;

	idDict omni;
	omni.Set( "classname", "light" );
	omni.Set( "emitter", "1" );
	omni.Set( "emit_shape", "omni" );
	omni.Set( "light_radius", "288 144 288" );
	omni.Set( "light_center", "0 0 16" );
	omni.Set( "emit_falloff", "exponential" );
	omni.Set( "emit_size", "64" );
	omni.Set( "emit_start", "8" );
	omni.Set( "emit_effect", "candle_a" );
	omni.Set( "emit_auto_range", "0" );
	omni.Set( "angles", "0 45 0" );
	const bool omniSame = SelfTestRoundTrip( omni, first, second, written );
	test.Check( omniSame && first.lightType == LIGHT_POINT && first.emitter.enabled && first.emitter.effect == 3 && !first.autoRange
				&& second.hasCenter && second.lightCenter.Compare( idVec3( 0.0f, 0.0f, 16.0f ), 1e-3f )
				&& SelfTestDeletes( written, "parallel" ) && SelfTestDeletes( written, "light_target" ),
				"emitter omni: parse, write, parse again; parallel and the frustum deleted" );

	idDict spot;
	spot.Set( "classname", "light" );
	spot.Set( "emitter", "1" );
	spot.Set( "emit_shape", "spot" );
	spot.Set( "light_radius", "400 100 50" );
	spot.Set( "emit_cone", "40 20" );
	spot.Set( "angles", "90 0 0" );
	spot.Set( "light_target", "0 0 -256" );
	spot.Set( "light_right", "-128 0 0" );
	spot.Set( "light_up", "0 -128 0" );
	const bool spotSame = SelfTestRoundTrip( spot, first, second, written );
	test.Check( spotSame && first.lightType == LIGHT_SPOT && first.lightRadius.Compare( idVec3( 400.0f, 400.0f, 400.0f ), 1e-3f )
				&& written.GetVector( "light_radius" ).Compare( idVec3( 400.0f, 400.0f, 400.0f ), 1e-3f ) && SelfTestNear( first.emitter.coneV, 20.0f, 1e-3f )
				&& SelfTestDeletes( written, "light_target" ) && SelfTestDeletes( written, "light_right" ) && SelfTestDeletes( written, "light_up" )
				&& SelfTestDeletes( written, "parallel" ) && SelfTestDeletes( written, "light_center" ),
				"emitter spot: stale frustum keys ignored and deleted, light_radius written R R R, the cone kept" );
	test.Check( first.angles.ToMat3()[ 0 ].Compare( idVec3( 0.0f, 0.0f, -1.0f ), 1e-4f ), "emitter spot: angles \"90 0 0\" points axis[0] straight down" );

	idDict sun;
	sun.Set( "classname", "light" );
	sun.Set( "emitter", "1" );
	sun.Set( "emit_shape", "sun" );
	sun.Set( "parallel", "1" );
	sun.Set( "light_radius", "2048 2048 1024" );
	sun.Set( "light_center", "4 4 32" );
	sun.Set( "emit_effect", "pulse" );
	const bool sunSame = SelfTestRoundTrip( sun, first, second, written );
	test.Check( sunSame && first.lightType == LIGHT_SUN && idStr::Cmp( written.GetString( "parallel" ), "1" ) == 0
				&& written.GetVector( "light_center" ).Compare( idVec3( 4.0f, 4.0f, 32.0f ), 1e-3f ) && first.emitter.effect == EME_PULSE,
				"emitter sun: parallel 1, its box and light_center written as a sun writes them today" );

	idDict texture;
	texture.Set( "classname", "light" );
	texture.Set( "light_radius", "300 300 300" );
	texture.Set( "texture", "lights/squarelight1" );
	LightInfo textureLight;
	textureLight.FromDict( &texture );
	idDict textureWritten;
	textureLight.ToDict( &textureWritten );
	test.Check( !textureLight.emitter.enabled && !HasEmitterBlockKey( textureWritten, "emit" ),		// WP-J21: emit_glow is no emitter key
				"texture light: no emitter key is written for a light that has none" );

	// the Texture tab on an emitter: emitter "0", every emit_* key left in place
	LightInfo switched;
	switched.FromDict( &omni );
	SwitchToTexture( switched );
	idDict switchedWritten;
	switched.ToDict( &switchedWritten );
	test.Check( idStr::Cmp( switchedWritten.GetString( "emitter" ), "0" ) == 0 && !HasEmitterBlockKey( switchedWritten, "emit_" ),		// WP-J21: as above
				"Texture tab: an emitter writes emitter 0 and leaves its emit_* keys on the light" );

	// RV-C-ET-14: a phase that rounds to zero is written "0", never "-0"
	emitterData_t tinyPhase;
	EM_ParseAllFromDict( &omni, &tinyPhase );
	tinyPhase.effectPhase = -0.00001f;
	tinyPhase.patternPhase = -0.00004f;
	idDict tinyDict;
	EM_WriteToDict( &tinyDict, tinyPhase, false );
	test.Check( idStr::Cmp( tinyDict.GetString( "emit_effect_phase" ), "0" ) == 0 && idStr::Cmp( tinyDict.GetString( "emit_pattern_phase" ), "0" ) == 0,
				"RV-C-ET-14: EM_WriteToDict writes a phase of -0.00001 \"0\", never \"-0\"" );
}

// a spot emitter at a known pose; auto range off, so the gestures alone are measured
static LightInfo SelfTestEmitterSpot()
{
	LightInfo spot;
	spot.DefaultProjected();
	SeedEmitter( spot.emitter, LIGHT_SPOT );
	spot.hasEmitterBlock = true;
	spot.autoRange = false;
	spot.origin.Set( 100.0f, 200.0f, 50.0f );
	spot.angles.Set( 0.0f, 30.0f, 0.0f );
	spot.emitter.start = 16.0f;
	SetEmitterRange( spot, 512.0f );
	return spot;
}

// AUTO, Q, E, R and auto range on emitters (the cvar defaults as sensitivities)
void SelfTestEmitterGestures( LightSelfTest& test )
{
	const float scaleSens = 0.004f;
	const float wheelSens = 0.10f;
	const float rotSens = 0.25f;
	const float rotWheelSens = 5.0f;

	// ---- AUTO (AutoCaptureBase leaves the identity frame in the base, as for an unbound light): the beam through the aim.
	// Auto range is off on this spot, so since choice 2 (G0 9) no aim changes its range: before it, a far
	// aim set the range to farDistance / 0.6 here, and this check expected that
	const LightInfo spot = SelfTestEmitterSpot();
	LightAutoBase base;
	AutoCaptureBase( spot, base );
	LightInfo aimed = spot;
	const idVec3 farAim = spot.origin + idVec3( 900.0f, 300.0f, -200.0f );
	const float farDistance = ( farAim - spot.origin ).Length();
	const bool farMoved = AutoAimEmitterSpot( aimed, base, farAim );
	test.Check( farMoved && aimed.angles.ToMat3()[ 0 ].Compare( ( farAim - spot.origin ) / farDistance, 1e-4f )
				&& SelfTestNear( EM_Range( aimed.lightRadius ), 512.0f, 1e-3f ),
				"emitter AUTO: axis[0] runs through the aim; auto range off, a far aim keeps the range" );

	AutoAimEmitterSpot( aimed, base, spot.origin + idVec3( 100.0f, 0.0f, -50.0f ) );
	test.Check( SelfTestNear( EM_Range( aimed.lightRadius ), 512.0f, 1e-3f ) && SelfTestNear( aimed.emitter.size, spot.emitter.size, 1e-4f )
				&& SelfTestNear( aimed.emitter.start, spot.emitter.start, 1e-4f ),
				"emitter AUTO: auto range off, a near aim keeps the range, the size and the start" );

	LightInfo down = spot;
	down.angles.Zero();
	LightAutoBase downBase;
	AutoCaptureBase( down, downBase );
	AutoAimEmitterSpot( down, downBase, down.origin + idVec3( 0.0f, 0.0f, -300.0f ) );
	const idMat3 downAxis = down.angles.ToMat3();
	test.Check( downAxis[ 0 ].Compare( idVec3( 0.0f, 0.0f, -1.0f ), 1e-4f ) && SelfTestFinite( downAxis[ 1 ] ) && SelfTestFinite( downAxis[ 2 ] )
				&& downAxis[ 0 ].Cross( downAxis[ 1 ] ) * downAxis[ 2 ] > 0.999f,
				"emitter AUTO: aimed straight down, the frame stays finite and right-handed" );

	// an entity turned 90 degrees and moved since its dict pose: aimed in the world, stored in the dict's space
	LightStoredFrame turned;
	turned.storedOrigin.Zero();
	turned.worldOrigin.Set( 1000.0f, 0.0f, 0.0f );
	turned.axis = idAngles( 0.0f, 90.0f, 0.0f ).ToMat3();
	LightInfo bound = spot;
	bound.origin.Set( 100.0f, 0.0f, 0.0f );
	LightAutoBase boundBase;
	AutoCaptureBase( bound, boundBase );
	boundBase.storedFrame = turned;		// what RunFrame takes once for the entry
	boundBase.haveStoredFrame = true;
	const idVec3 boundBulb = turned.ToWorldPoint( bound.origin );
	const idVec3 boundAim = boundBulb + idVec3( 0.0f, 400.0f, -300.0f );
	AutoAimEmitterSpot( bound, boundBase, boundAim );
	test.Check( boundBulb.Compare( idVec3( 1000.0f, 100.0f, 0.0f ), 1e-2f ) && ( bound.angles.ToMat3() * turned.axis )[ 0 ].Compare( idVec3( 0.0f, 0.8f, -0.6f ), 1e-4f ),
				"emitter AUTO: a moved entity's light is aimed in the world and stored in its dict's space" );

	// RV-G4-04: the frame is the entry's, so a second frame at the same aim stores the same rotation
	const idMat3 boundFirst = bound.angles.ToMat3();
	AutoAimEmitterSpot( bound, boundBase, boundAim );
	test.Check( bound.angles.ToMat3().Compare( boundFirst, 1e-4f ), "emitter AUTO: two frames at the same aim store the same rotation (no feedback)" );

	// RV-G4-04: a light without light_origin is aimed in its stored space whatever its physics pose;
	// a light_origin light gets E^T * P (here E is the identity, P the turned and moved pose)
	idDict plainArgs;
	plainArgs.Set( "origin", "100 0 0" );
	plainArgs.Set( "angles", "0 30 0" );
	LightStoredFrame plainFrame;
	LightStoredFrameFromDict( plainArgs, turned.worldOrigin, turned.axis, plainFrame );
	idDict fixtureArgs;
	fixtureArgs.Set( "origin", "0 0 0" );
	fixtureArgs.Set( "light_origin", "100 0 0" );
	LightStoredFrame fixtureFrame;
	LightStoredFrameFromDict( fixtureArgs, turned.worldOrigin, turned.axis, fixtureFrame );
	test.Check( plainFrame.axis.Compare( mat3_identity, 1e-6f ) && plainFrame.ToWorldPoint( idVec3( 100.0f, 0.0f, 0.0f ) ).Compare( idVec3( 100.0f, 0.0f, 0.0f ), 1e-4f )
				&& fixtureFrame.axis.Compare( turned.axis, 1e-6f ) && fixtureFrame.worldOrigin.Compare( turned.worldOrigin, 1e-4f ),
				"stored frame: identity without light_origin (bound or not); E-transpose * P with light_origin" );

	// ---- Q
	const float s = idMath::Exp( 250.0f * scaleSens );
	LightInfo scaled = spot;
	ModalScale( scaled, spot, 250.0f, scaleSens );
	test.Check( SelfTestNear( EM_Range( scaled.lightRadius ), 512.0f * s, 1e-1f ) && SelfTestNear( scaled.emitter.size, spot.emitter.size * s, 1e-2f )
				&& SelfTestNear( scaled.emitter.start, 16.0f * s, 1e-2f ) && SelfTestNear( scaled.emitter.coneH, spot.emitter.coneH, 1e-4f )
				&& scaled.origin == spot.origin && scaled.angles == spot.angles,
				"emitter Q: range, size and start times s; the cone, the bulb and the rotation stay" );

	// ---- E
	LightInfo widened = spot;
	ModalStretch( widened, spot, 250.0f, 0.0f, 0.0f, scaleSens, wheelSens );
	test.Check( SelfTestNear( widened.emitter.tanHalfH, spot.emitter.tanHalfH * idMath::Exp( 1.0f ), 1e-3f ) && SelfTestNear( widened.emitter.coneV, spot.emitter.coneV, 1e-3f )
				&& SelfTestNear( EM_Range( widened.lightRadius ), 512.0f, 1e-3f ),
				"emitter E: mouse x widens cone h only" );

	LightInfo longer = spot;
	ModalStretch( longer, spot, 0.0f, 0.0f, 5.0f, scaleSens, wheelSens );
	test.Check( SelfTestNear( EM_Range( longer.lightRadius ), 512.0f * idMath::Exp( 0.5f ), 1e-1f )
				&& SelfTestNear( longer.emitter.coneH, spot.emitter.coneH, 1e-3f ) && SelfTestNear( longer.emitter.coneV, spot.emitter.coneV, 1e-3f ),
				"emitter E: the wheel changes the range only" );

	// ---- R
	const idMat3 spotAxis = spot.angles.ToMat3();
	LightInfo rolled = spot;
	ModalRotate( rolled, spot, 360.0f, 0.0f, 0.0f, rotSens, rotWheelSens );
	const idMat3 rolledAxis = rolled.angles.ToMat3();
	test.Check( rolledAxis[ 0 ].Compare( spotAxis[ 0 ], 1e-4f ) && idMath::Fabs( rolledAxis[ 1 ] * spotAxis[ 1 ] ) < 1e-3f,
				"emitter R: mouse x rolls 90 degrees about the beam; axis[0] stays" );

	LightInfo pitched = spot;
	ModalRotate( pitched, spot, 0.0f, -40.0f, 0.0f, rotSens, rotWheelSens );
	test.Check( pitched.angles.ToMat3()[ 0 ].z > spotAxis[ 0 ].z, "emitter R: mouse up raises the beam" );

	// ---- auto range
	LightInfo omni;
	omni.DefaultPoint();
	SeedEmitter( omni.emitter, LIGHT_POINT );
	omni.autoRange = true;
	omni.color.Set( 1.0f, 1.0f, 1.0f );
	const float defaultAutoRange = EM_AutoRange( omni.emitter, 1.0f );
	EmitterReachChanged( omni );
	test.Check( omni.lightRadius.Compare( idVec3( defaultAutoRange, defaultAutoRange, defaultAutoRange ), 1e-2f ), "auto range: intensity 1, size 96, start 0 gives default auto range" );

	LightInfo shaped = omni;
	shaped.lightRadius.Set( 300.0f, 150.0f, 300.0f );
	shaped.equalRadius = false;
	EmitterReachChanged( shaped );
	test.Check( shaped.lightRadius.Compare( idVec3( defaultAutoRange, defaultAutoRange * 0.5f, defaultAutoRange ), 1e-2f ), "auto range: an omni with unequal radii is scaled as a whole" );

	LightInfo ranged = omni;
	SetEmitterRange( ranged, defaultAutoRange * 2.0f );
	EmitterRangeSet( ranged );
	test.Check( SelfTestNear( ranged.emitter.size, 192.0f, 1e-2f ), "auto range: doubling the range sets the size to 192" );

	LightInfo linear = omni;
	linear.emitter.falloff = EMF_LINEAR;
	linear.lightRadius.Set( 500.0f, 500.0f, 500.0f );
	EmitterReachChanged( linear );
	test.Check( linear.lightRadius.Compare( idVec3( 500.0f, 500.0f, 500.0f ), 1e-3f ), "auto range: a linear curve has no reach, the range stays" );

	LightInfo newSpot = omni;
	newSpot.DefaultProjected();
	test.Check( newSpot.emitter.enabled && newSpot.lightType == LIGHT_SPOT && newSpot.emitter.shape == EM_SPOT
				&& newSpot.angles.ToMat3()[ 0 ].Compare( idVec3( 0.0f, 0.0f, -1.0f ), 1e-4f ) && newSpot.lightRadius.Compare( idVec3( defaultAutoRange, defaultAutoRange, defaultAutoRange ), 1e-2f ),
				"new emitter spot from the type radio: pitch 90, range from auto range" );
}

// the kind switch both ways, compared as rotations, and Cancel after it
void SelfTestKindSwitch( LightSelfTest& test )
{
	LightInfo texture;
	texture.DefaultProjected();
	texture.angles.Set( 0.0f, 30.0f, 20.0f );
	const idVec3 beam = texture.angles.ToMat3() * ( texture.lightTarget / texture.lightTarget.Length() );

	const idDict noKeys;
	LightInfo asEmitter = texture;
	SwitchToEmitter( asEmitter, noKeys );
	const float expectedCone = RAD2DEG( 2.0f * idMath::ATan( 0.5f ) );
	test.Check( asEmitter.emitter.enabled && asEmitter.angles.ToMat3()[ 0 ].Compare( beam, 1e-4f ) && SelfTestNear( asEmitter.emitter.coneH, expectedCone, 1e-2f )
				&& SelfTestNear( asEmitter.emitter.coneV, expectedCone, 1e-2f ) && SelfTestNear( EM_Range( asEmitter.lightRadius ), 264.0f, 1e-2f )
				&& asEmitter.origin == texture.origin,
				"kind switch: texture spot to emitter keeps the beam; cone 2 atan( |right| / |target| ); range zNear + zFar" );

	LightInfo back = asEmitter;
	SwitchToTexture( back );
	// RV-C-ET-13: read back from the keys the panel writes, so the rotation is tested where it can be lost
	idDict backDict;
	back.ToDict( &backDict );
	backDict.DeleteEmptyKeys();		// ToDict's "" means delete, as on a light
	LightInfo backRead;
	backRead.FromDict( &backDict );
	const float backCone = RAD2DEG( 2.0f * idMath::ATan( backRead.lightRight.Length() / backRead.lightTarget.Length() ) );
	// 1e-3: the keys hold angles and vectors with two decimals
	test.Check( !backRead.emitter.enabled && backRead.lightType == LIGHT_SPOT && backRead.angles.ToMat3().Compare( asEmitter.angles.ToMat3(), 1e-3f )
				&& ( backRead.angles.ToMat3() * ( backRead.lightTarget / backRead.lightTarget.Length() ) ).Compare( beam, 1e-3f ) && SelfTestNear( backCone, asEmitter.emitter.coneH, 1e-2f ),
				"kind switch: emitter spot to texture keeps the rotation, the beam and the cone, as written and read back" );

	idDict keptKeys;
	asEmitter.ToDict( &keptKeys );
	LightInfo again = back;
	SwitchToEmitter( again, keptKeys );
	const idMat3 a = asEmitter.angles.ToMat3();
	const idMat3 b = again.angles.ToMat3();
	test.Check( b.Compare( a, 1e-4f ) && again.emitter.falloff == asEmitter.emitter.falloff,
				"kind switch: emitter to texture to emitter gives the same rotation and keeps the kept block" );
	test.Check( SelfTestNear( again.emitter.coneH, asEmitter.emitter.coneH, 1e-2f ) && SelfTestNear( again.emitter.coneV, asEmitter.emitter.coneV, 1e-2f )
				&& SelfTestNear( EM_Range( again.lightRadius ), EM_Range( asEmitter.lightRadius ), 1e-2f ),
				"kind switch: the round trip gives both cone angles and the range back unchanged" );

	// Cancel after the Emitter tab: the light ends with exactly the emit keys it had (none)
	idDict live;
	live.Set( "classname", "light" );
	live.Set( "light_radius", "300 300 300" );
	idDict originalEmit;
	CopyPrefixKeys( live, originalEmit, "emit" );
	LightInfo original;
	original.FromDict( &live );
	LightInfo edited = original;
	SwitchToEmitter( edited, live );
	idDict editedDict;
	edited.ToDict( &editedDict );
	SelfTestMerge( live, editedDict );
	const bool becameEmitter = ( idStr::Cmp( live.GetString( "emitter" ), "1" ) == 0 );
	idDict cancelDict;
	original.ToDict( &cancelDict );
	RestorePrefixKeys( originalEmit, live, cancelDict, "emit" );
	SelfTestMerge( live, cancelDict );
	test.Check( becameEmitter && live.MatchPrefix( "emit" ) == NULL, "Cancel: a texture light switched to Emitter is left with no emit key" );
}

// fix batch B (impl/B-FIXES.md): intensity, E on an omni, the bulb gizmo, the shape switch, drag speed,
// R's roll, the effect seeded from style and the start of a texture spot
void SelfTestFixBatchB( LightSelfTest& test )
{
	const float scaleSens = 0.004f;
	const float wheelSens = 0.10f;
	const idDict noKeys;

	// ---- F-E-04 intensity beside the colour
	LightInfo tinted;
	tinted.DefaultPoint();
	tinted.color.Set( 2.0f, 1.0f, 0.5f );
	// TRACK J ( J-d editor ): on the panel's kept pair ( PanelTintSync, PanelTintSet ); LE-TI-01 to 04 hold the rest
	bool pairValid = false;
	idVec3 pairShown( 1.0f, 1.0f, 1.0f );
	idVec3 hue( 1.0f, 1.0f, 1.0f );
	float tintedIntensity = 0.0f;
	PanelTintSync( tinted.color, pairValid, pairShown, hue, tintedIntensity );
	const bool splitOk = SelfTestNear( tintedIntensity, 2.0f, 1e-6f ) && hue.Compare( idVec3( 1.0f, 0.5f, 0.25f ), 1e-6f );
	PanelTintSet( tinted, hue, 0.0f, pairShown );
	float blackIntensity = 0.0f;
	PanelTintSync( tinted.color, pairValid, pairShown, hue, blackIntensity );
	const bool blackOk = tinted.color == vec3_zero && blackIntensity == 0.0f && hue.Compare( idVec3( 1.0f, 0.5f, 0.25f ), 1e-6f );
	PanelTintSet( tinted, hue, 3.0f, pairShown );
	test.Check( splitOk && blackOk && tinted.color.Compare( idVec3( 3.0f, 1.5f, 0.75f ), 1e-5f ),
				"intensity: the largest channel, the colour over it; intensity 0 keeps the colour shown; _color = colour * intensity" );

	LightInfo textureA;
	textureA.DefaultPoint();
	textureA.color.Set( 2.0f, 1.0f, 0.5f );
	LightInfo textureB;
	textureB.DefaultPoint();
	PanelSetColor( textureB, idVec3( 1.0f, 0.5f, 0.25f ), 2.0f );
	idDict keysA;
	idDict keysB;
	textureA.ToDict( &keysA );
	textureB.ToDict( &keysB );
	test.Check( idStr::Cmp( keysA.GetString( "_color" ), keysB.GetString( "_color" ) ) == 0 && keysA.GetVector( "light_radius" ) == keysB.GetVector( "light_radius" ),
				"intensity: a texture light set through colour and intensity writes the keys of the same colour" );

	LightInfo reach;
	reach.DefaultPoint();
	SeedEmitter( reach.emitter, LIGHT_POINT );
	reach.autoRange = true;
	reach.color.Set( 1.0f, 1.0f, 1.0f );
	EmitterReachChanged( reach );
	PanelSetColor( reach, idVec3( 1.0f, 1.0f, 1.0f ), 4.0f );
	test.Check( SelfTestNear( EM_Range( reach.lightRadius ), EM_AutoRange( reach.emitter, 4.0f ), 1e-2f ) && EM_Range( reach.lightRadius ) > 288.0f,
				"intensity: an edit on an auto-range emitter is a reach edit" );

	// ---- F-E-05 E on an emitter omni keeps the lamp
	LightInfo bulbOmni;
	bulbOmni.DefaultPoint();
	SeedEmitter( bulbOmni.emitter, LIGHT_POINT );
	bulbOmni.hasEmitterBlock = true;
	bulbOmni.autoRange = false;
	bulbOmni.origin.Set( 10.0f, 20.0f, 30.0f );
	bulbOmni.angles.Set( 30.0f, 45.0f, 0.0f );
	bulbOmni.hasCenter = true;
	bulbOmni.lightCenter.Set( 0.0f, 0.0f, 16.0f );
	bulbOmni.lightRadius.Set( 200.0f, 200.0f, 200.0f );
	const idVec3 bulb = bulbOmni.origin + bulbOmni.angles.ToMat3() * bulbOmni.lightCenter;
	LightInfo stretched = bulbOmni;
	ModalStretch( stretched, bulbOmni, 0.0f, 0.0f, 5.0f, scaleSens, wheelSens );
	test.Check( stretched.origin == bulbOmni.origin && SelfTestNear( stretched.lightRadius.z, 200.0f * idMath::Exp( 0.5f ), 1e-2f )
				&& SelfTestNear( stretched.lightRadius.x, 200.0f, 1e-3f ) && LightGizmoOrigin( stretched ).Compare( bulb, 1e-3f ),
				"emitter E: an omni's radii scale about the bulb; the origin stays" );

	LightInfo texturePoint;
	texturePoint.DefaultPoint();
	texturePoint.origin = bulbOmni.origin;
	texturePoint.angles = bulbOmni.angles;
	LightInfo textureStretched = texturePoint;
	ModalStretch( textureStretched, texturePoint, 0.0f, 0.0f, 5.0f, scaleSens, wheelSens );
	const float sz = idMath::Exp( 0.5f );
	test.Check( textureStretched.origin.Compare( texturePoint.origin + texturePoint.angles.ToMat3()[ 2 ] * ( 300.0f * sz - 300.0f ), 1e-2f ),
				"E: a texture point light keeps its near face, as before" );

	// ---- F-E-06 the gizmo of an emitter omni sits on the bulb and turns about it
	LightInfo turnedOmni = bulbOmni;
	turnedOmni.angles.Set( 0.0f, 90.0f, 60.0f );
	const idVec3 turnedOrigin = LightOriginFromGizmo( turnedOmni, bulb );
	turnedOmni.origin = turnedOrigin;
	test.Check( LightGizmoOrigin( bulbOmni ).Compare( bulb, 1e-4f ) && LightOriginFromGizmo( bulbOmni, bulb ).Compare( bulbOmni.origin, 1e-3f )
				&& LightGizmoOrigin( turnedOmni ).Compare( bulb, 1e-3f ) && LightGizmoOrigin( texturePoint ) == texturePoint.origin
				&& LightOriginFromGizmo( texturePoint, bulb ) == bulb,
				"bulb gizmo: an emitter omni's gizmo is at origin + axis * light_center and turns about it; other lights' at the origin" );

	// ---- F-E-07 the type radio on an emitter keeps the rotation, and the range with auto range off
	LightInfo shapeOmni = bulbOmni;
	shapeOmni.hasCenter = false;
	shapeOmni.lightCenter.Zero();
	shapeOmni.angles.Set( 10.0f, 45.0f, 5.0f );
	shapeOmni.lightRadius.Set( 400.0f, 200.0f, 300.0f );
	shapeOmni.equalRadius = false;
	LightInfo shapeSpot = shapeOmni;
	shapeSpot.DefaultProjected();
	test.Check( shapeSpot.emitter.shape == EM_SPOT && shapeSpot.angles.ToMat3().Compare( shapeOmni.angles.ToMat3(), 1e-5f )
				&& shapeSpot.lightRadius.Compare( idVec3( 400.0f, 400.0f, 400.0f ), 1e-3f ),
				"shape switch: omni to spot keeps the rotation; auto range off, the range is the largest radius" );

	LightInfo shapeBack = shapeSpot;
	shapeBack.DefaultPoint();
	test.Check( shapeBack.emitter.shape == EM_OMNI && shapeBack.angles.ToMat3().Compare( shapeOmni.angles.ToMat3(), 1e-5f )
				&& shapeBack.lightRadius.Compare( idVec3( 400.0f, 400.0f, 400.0f ), 1e-3f ),
				"shape switch: spot to omni keeps the rotation; auto range off, the radii are the range" );

	LightInfo shapeAuto = shapeOmni;
	shapeAuto.autoRange = true;
	shapeAuto.color.Set( 1.0f, 1.0f, 1.0f );
	const float shapeAutoRange = EM_AutoRange( shapeAuto.emitter, 1.0f );
	shapeAuto.DefaultProjected();
	test.Check( shapeAuto.angles.ToMat3().Compare( shapeOmni.angles.ToMat3(), 1e-5f ) && shapeAuto.lightRadius.Compare( idVec3( shapeAutoRange, shapeAutoRange, shapeAutoRange ), 1e-2f ),
				"shape switch: auto range on, the spot's range is the auto range; the rotation stays" );

	LightInfo shapeSun = shapeOmni;
	shapeSun.DefaultSun();
	LightInfo textureSpot;
	textureSpot.DefaultPoint();
	textureSpot.angles.Set( 10.0f, 45.0f, 5.0f );
	textureSpot.DefaultProjected();
	test.Check( shapeSun.emitter.shape == EM_SUN && shapeSun.angles.ToMat3().Compare( shapeOmni.angles.ToMat3(), 1e-5f )
				&& shapeSun.lightRadius.Compare( idVec3( 2048.0f, 2048.0f, 1024.0f ), 1e-3f ) && textureSpot.angles == ang_zero,
				"shape switch: to sun keeps the rotation and gets the sun box; a texture light resets as before" );

	// ---- F-E-08 drag speed
	test.Check( DragSpeedFor( 10.0f ) == 0.25f && SelfTestNear( DragSpeedFor( 1000.0f ), 10.0f, 1e-5f ) && SelfTestNear( DragSpeedFor( -2000.0f ), 20.0f, 1e-5f ),
				"drag speed: 1 % of the value per pixel, at least 0.25" );

	// ---- F-E-09 R's roll levelled at entry, the beam kept
	LightInfo tilted = SelfTestEmitterSpot();
	tilted.angles.Set( -30.0f, 40.0f, 25.0f );
	const idMat3 tiltedBefore = tilted.angles.ToMat3();
	LightStoredFrame identityFrame;
	identityFrame.Identity();
	const bool levelled = ModalLevelSpotRoll( tilted, identityFrame );
	const idMat3 tiltedAfter = tilted.angles.ToMat3();
	idVec3 levelLeft = LE_WorldUp.Cross( tiltedAfter[ 0 ] );
	levelLeft.Normalize();
	const bool levelledAgain = ModalLevelSpotRoll( tilted, identityFrame );
	test.Check( levelled && !levelledAgain && tiltedAfter[ 0 ].Compare( tiltedBefore[ 0 ], 1e-4f ) && tiltedAfter[ 1 ].Compare( levelLeft, 1e-4f )
				&& tiltedAfter[ 0 ].Cross( tiltedAfter[ 1 ] ) * tiltedAfter[ 2 ] > 0.999f,
				"emitter R entry: the roll is levelled (axis[1] = worldUp x axis[0]), the beam kept; a level roll is left alone" );

	LightInfo vertical = SelfTestEmitterSpot();
	vertical.angles.Set( 90.0f, 0.0f, 0.0f );
	const idAngles verticalAngles = vertical.angles;
	LightStoredFrame turnedFrame;
	turnedFrame.Identity();
	turnedFrame.axis = idAngles( 0.0f, 90.0f, 0.0f ).ToMat3();
	LightInfo turnedTilted = SelfTestEmitterSpot();
	turnedTilted.angles.Set( -30.0f, 40.0f, 25.0f );
	const idVec3 turnedBeam = ( turnedTilted.angles.ToMat3() * turnedFrame.axis )[ 0 ];
	ModalLevelSpotRoll( turnedTilted, turnedFrame );
	const idMat3 turnedWorld = turnedTilted.angles.ToMat3() * turnedFrame.axis;
	test.Check( !ModalLevelSpotRoll( vertical, identityFrame ) && vertical.angles == verticalAngles
				&& turnedWorld[ 0 ].Compare( turnedBeam, 1e-4f ) && idMath::Fabs( turnedWorld[ 1 ].z ) < 1e-4f,
				"emitter R entry: a vertical beam keeps its roll; a moved entity's roll is levelled in the world" );

	// ---- F-E-10 the first emitter block plays the light's style
	LightInfo styled;
	styled.DefaultPoint();
	styled.lightStyle = 3;
	SwitchToEmitter( styled, noKeys );
	idDict styledKeys;
	styled.ToDict( &styledKeys );
	LightInfo unstyled;
	unstyled.DefaultPoint();
	unstyled.lightStyle = 0;
	SwitchToEmitter( unstyled, noKeys );
	idDict partialKeys;
	partialKeys.Set( "emit_size", "64" );
	LightInfo partial;
	partial.DefaultPoint();
	partial.lightStyle = 10;
	SwitchToEmitter( partial, partialKeys );
	test.Check( styled.emitter.effect == 3 && idStr::Cmp( styledKeys.GetString( "emit_effect" ), "candle_a" ) == 0 && styledKeys.GetInt( "style", "-1" ) == 3
				&& unstyled.emitter.effect == EME_NONE && partial.emitter.effect == 10,
				"first emitter block: style 1..11 seeds emit_effect with its name, style 0 seeds none; style stays" );

	idDict effectKeys;
	effectKeys.Set( "emit_effect", "pulse" );
	LightInfo effected;
	effected.DefaultPoint();
	effected.lightStyle = 3;
	SwitchToEmitter( effected, effectKeys );
	test.Check( effected.emitter.effect == EME_PULSE, "first emitter block: a light that has emit_effect keeps it" );

	// ---- F-E-11 a texture spot's explicit light_start becomes the emitter's start
	LightInfo startSpot;
	startSpot.DefaultProjected();
	startSpot.explicitStartEnd = true;
	startSpot.lightStart.Set( 0.0f, 0.0f, -32.0f );
	startSpot.lightEnd = startSpot.lightTarget;
	SwitchToEmitter( startSpot, noKeys );
	LightInfo nearSpot;
	nearSpot.DefaultProjected();
	nearSpot.explicitStartEnd = true;
	nearSpot.lightStart.Set( 0.0f, 0.0f, -2.0f );
	nearSpot.lightEnd = nearSpot.lightTarget;
	SwitchToEmitter( nearSpot, noKeys );
	test.Check( SelfTestNear( startSpot.emitter.start, 32.0f, 1e-3f ) && SelfTestNear( EM_Range( startSpot.lightRadius ), 288.0f, 1e-2f )
				&& SelfTestNear( nearSpot.emitter.start, 8.0f, 1e-3f ),
				"kind switch: a texture spot with light_start starts at its near plane, max( start . n, 8 )" );

	LightInfo implicitSpot;
	implicitSpot.DefaultProjected();
	SwitchToEmitter( implicitSpot, noKeys );
	test.Check( implicitSpot.emitter.start == 0.0f, "kind switch: a texture spot without light_start starts at 0" );
}

// batch C (impl/C-CHOICES.md, engine part 1): the aim under auto range, a hand-set range, the panel's
// in-force test, the entry of a gesture and the shape switch's shadow switches
void SelfTestChoicesC( LightSelfTest& test )
{
	// ---- C-E-01 the aim sets the range both ways under auto range, through a re-captured base
	LightInfo autoSpot = SelfTestEmitterSpot();
	autoSpot.autoRange = true;
	const float spotReach1 = EM_ReachFactor( autoSpot.emitter.falloff, 1.0f );
	EmitterReachChanged( autoSpot );
	const bool autoSpotInStep = SelfTestNear( EM_Range( autoSpot.lightRadius ), 16.0f + 96.0f * spotReach1, 1e-2f );

	LightAutoBase autoBase;
	AutoCaptureBase( autoSpot, autoBase );
	const idVec3 farAim = autoSpot.origin + idVec3( 900.0f, 300.0f, -200.0f );
	const float farDistance = ( farAim - autoSpot.origin ).Length();
	AutoAimEmitterSpot( autoSpot, autoBase, farAim );
	const float farRange = EM_Range( autoSpot.lightRadius );
	const bool farOk = SelfTestNear( farRange, farDistance / 0.6f, 1e-1f ) && SelfTestNear( autoSpot.emitter.size, ( farRange - 16.0f ) / spotReach1, 1e-2f );

	// a checkpoint, Enter or a re-pick captures the base again
	AutoCaptureBase( autoSpot, autoBase );
	const idVec3 nearAim = autoSpot.origin + idVec3( 100.0f, 0.0f, -50.0f );
	const float nearDistance = ( nearAim - autoSpot.origin ).Length();
	AutoAimEmitterSpot( autoSpot, autoBase, nearAim );
	const float nearRange = EM_Range( autoSpot.lightRadius );
	test.Check( autoSpotInStep && farOk && SelfTestNear( nearRange, nearDistance / 0.6f, 1e-2f )
				&& SelfTestNear( autoSpot.emitter.size, ( nearRange - 16.0f ) / spotReach1, 1e-2f )
				&& EM_RangeInStep( autoSpot.emitter, 1.0f, nearRange ) && autoSpot.autoRange,
				"C-E-01: under auto range a far aim then a near aim, base captured between, ends at the near aim's range and size" );

	// ---- C-E-02 EM_RangeInStep: max( 1, 5 % ) about the auto range, false without a reach
	emitterData_t stepBlock;
	SeedEmitter( stepBlock, LIGHT_POINT );
	const float stepAutoRange = EM_AutoRange( stepBlock, 1.0f );
	emitterData_t tinyBlock = stepBlock;
	tinyBlock.size = 2.0f;
	emitterData_t linearBlock = stepBlock;
	linearBlock.falloff = EMF_LINEAR;
	test.Check( EM_RangeInStep( stepBlock, 1.0f, stepAutoRange ) && EM_RangeInStep( stepBlock, 1.0f, stepAutoRange * 1.045f ) && !EM_RangeInStep( stepBlock, 1.0f, stepAutoRange * 1.055f )
				&& EM_RangeInStep( tinyBlock, 1.0f, 25.0f ) && !EM_RangeInStep( tinyBlock, 1.0f, 25.5f ) && !EM_RangeInStep( linearBlock, 1.0f, stepAutoRange ),
				"C-E-02: EM_RangeInStep holds within max( 1, 5 % ) of the auto range, never for a curve without reach" );

	// a hand-set range wins: no emit_auto_range, range 500 where the auto range is 288
	idDict handSet;
	handSet.Set( "classname", "light" );
	handSet.Set( "emitter", "1" );
	handSet.Set( "emit_shape", "omni" );
	handSet.Set( "light_radius", "500 500 500" );
	handSet.Set( "_color", "1 1 1" );
	LightInfo handLight;
	handLight.FromDict( &handSet );
	const bool readOff = !handLight.autoRange;
	PanelSetColor( handLight, idVec3( 1.0f, 1.0f, 1.0f ), 2.0f );
	idDict handWritten;
	handLight.ToDict( &handWritten );
	test.Check( readOff && SelfTestNear( EM_Range( handLight.lightRadius ), 500.0f, 1e-3f ) && SelfTestNear( handLight.emitter.size, 96.0f, 1e-4f )
				&& idStr::Cmp( handWritten.GetString( "emit_auto_range" ), "0" ) == 0,
				"C-E-02: a range of 500 against an auto range of 288 reads with auto range off; an intensity edit keeps 500; emit_auto_range \"0\" is written" );

	idDict inStepKeys = handSet;
	inStepKeys.Set( "light_radius", va( "%.2f %.2f %.2f", stepAutoRange, stepAutoRange, stepAutoRange ) );
	LightInfo inStepLight;
	inStepLight.FromDict( &inStepKeys );
	test.Check( inStepLight.autoRange && EmitterAutoRangeInForce( inStepLight ), "C-E-02: the same light at its auto range reads in force" );

	// a dim lamp written under auto range reads back in force, at the editor's precision and at two decimals
	LightInfo dim;
	dim.DefaultPoint();
	SeedEmitter( dim.emitter, LIGHT_POINT );
	dim.hasEmitterBlock = true;
	dim.autoRange = true;
	PanelSetColor( dim, idVec3( 1.0f, 0.8f, 0.6f ), 0.234f );
	idDict dimKeys;
	dim.ToDict( &dimKeys );
	LightInfo dimRead;
	dimRead.FromDict( &dimKeys );
	idDict dimTwo = dimKeys;
	dimTwo.Set( "_color", "0.23 0.19 0.14" );
	LightInfo dimTwoRead;
	dimTwoRead.FromDict( &dimTwo );
	test.Check( dimRead.autoRange && dimTwoRead.autoRange && idStr::Cmp( dimKeys.GetString( "emit_auto_range" ), "1" ) == 0,
				"C-E-02: a dim lamp (intensity 0.234, size 96) written under auto range reads back in force, _color at 4 and at 2 decimals" );

	// a falloff edit that gives the curve a reach applies the flag as it stands (G0 5, corrected 01:00,
	// F-C-01): with the flag on the range becomes the auto range, in step or not; no in-step test here
	LightInfo linearIn;
	linearIn.DefaultPoint();
	SeedEmitter( linearIn.emitter, LIGHT_POINT );
	linearIn.hasEmitterBlock = true;
	linearIn.emitter.falloff = EMF_LINEAR;
	linearIn.autoRange = true;
	SetEmitterRange( linearIn, 288.0f );
	LightInfo linearOut = linearIn;
	SetEmitterRange( linearOut, 500.0f );
	EmitterSetFalloff( linearIn, EMF_INVSQUARE_CLAMPED );
	EmitterSetFalloff( linearOut, EMF_INVSQUARE_CLAMPED );
	test.Check( linearIn.autoRange && SelfTestNear( EM_Range( linearIn.lightRadius ), 288.0f, 1e-2f )
				&& linearOut.autoRange && SelfTestNear( EM_Range( linearOut.lightRadius ), 288.0f, 1e-2f ) && SelfTestNear( linearOut.emitter.size, 96.0f, 1e-4f ),
				"F-C-01: linear to inverse square with the flag on: the range becomes the auto range, in step before or not; auto range stays on" );

	// a range the mapper sets under linear turns the flag off; the curve's later reach keeps that range
	LightInfo linearHand = linearIn;
	EmitterSetFalloff( linearHand, EMF_LINEAR );
	const bool handStillOn = linearHand.autoRange;
	SetEmitterRange( linearHand, 500.0f );
	EmitterRangeEdited( linearHand, 288.0f );
	const bool handOff = !linearHand.autoRange;
	EmitterSetFalloff( linearHand, EMF_INVSQUARE_CLAMPED );
	idDict handKeys;
	linearHand.ToDict( &handKeys );
	test.Check( handStillOn && handOff && !linearHand.autoRange && SelfTestNear( EM_Range( linearHand.lightRadius ), 500.0f, 1e-3f )
				&& SelfTestNear( linearHand.emitter.size, 96.0f, 1e-4f ) && idStr::Cmp( handKeys.GetString( "emit_auto_range" ), "0" ) == 0,
				"F-C-01: a range set under linear turns auto range off; inverse square clamped then keeps 500 with auto range off" );

	// a round trip through every curve changes nothing
	LightInfo roundTrip;
	roundTrip.DefaultPoint();
	SeedEmitter( roundTrip.emitter, LIGHT_POINT );
	roundTrip.emitter.falloff = EMF_INVSQUARE_CLAMPED;
	roundTrip.hasEmitterBlock = true;
	roundTrip.autoRange = true;
	EmitterReachChanged( roundTrip );
	const float roundStart = EM_Range( roundTrip.lightRadius );
	EmitterSetFalloff( roundTrip, EMF_EXPONENTIAL );
	const bool expMoved = !SelfTestNear( EM_Range( roundTrip.lightRadius ), roundStart, 1.0f );
	EmitterSetFalloff( roundTrip, EMF_LINEAR );
	EmitterSetFalloff( roundTrip, EMF_SMOOTH );
	EmitterSetFalloff( roundTrip, EMF_INVSQUARE_CLAMPED );
	test.Check( SelfTestNear( roundStart, 288.0f, 1e-2f ) && expMoved && roundTrip.autoRange && SelfTestNear( EM_Range( roundTrip.lightRadius ), roundStart, 1e-2f )
				&& SelfTestNear( roundTrip.emitter.size, 96.0f, 1e-4f ),
				"F-C-01: inverse square clamped, exponential, linear, smooth, inverse square clamped ends at the starting range with auto range on" );

	// ticking Auto range sets the range to the auto range and keeps the size (the box's own path)
	LightInfo ticked = linearHand;
	ticked.autoRange = true;
	EmitterReachChanged( ticked );
	test.Check( SelfTestNear( EM_Range( ticked.lightRadius ), 288.0f, 1e-2f ) && SelfTestNear( ticked.emitter.size, 96.0f, 1e-4f ),
				"C-E-02: ticking Auto range sets the range to the auto range; the size is kept" );

	// the shape switch: a linear light keeps its range though its flag is on; from a sun, the flag decides
	LightInfo linearOmni;
	linearOmni.DefaultPoint();
	SeedEmitter( linearOmni.emitter, LIGHT_POINT );
	linearOmni.hasEmitterBlock = true;
	linearOmni.emitter.falloff = EMF_LINEAR;
	linearOmni.autoRange = true;
	SetEmitterRange( linearOmni, 800.0f );
	LightInfo linearSpot = linearOmni;
	linearSpot.DefaultProjected();
	LightInfo sunAuto = inStepLight;
	sunAuto.DefaultSun();
	LightInfo sunOff = sunAuto;
	sunOff.autoRange = false;
	sunAuto.DefaultPoint();
	sunOff.DefaultPoint();
	test.Check( SelfTestNear( EM_Range( linearSpot.lightRadius ), 800.0f, 1e-3f ) && SelfTestNear( EM_Range( sunAuto.lightRadius ), stepAutoRange, 1e-2f )
				&& SelfTestNear( EM_Range( sunOff.lightRadius ), 300.0f, 1e-3f ),
				"C-E-02: shape switch: a linear light keeps its range; from a sun, the auto range with the flag on, else 300" );

	// ---- C-E-03 the panel's "Range (auto)" label and its line follow EmitterAutoRangeInForce
	LightInfo sunLight = inStepLight;
	sunLight.DefaultSun();
	test.Check( EmitterAutoRangeInForce( inStepLight ) && !EmitterAutoRangeInForce( handLight ) && !EmitterAutoRangeInForce( linearOmni )
				&& !EmitterAutoRangeInForce( sunLight ),
				"C-E-03: in force for an omni at its auto range; not for a hand-set range, a linear curve or a sun" );

	// ---- C-E-05 a gesture's entry keeps the authored roll for Cancel; the gesture runs on the levelled one
	LightInfo tilted = SelfTestEmitterSpot();
	tilted.angles.Set( -30.0f, 40.0f, 25.0f );
	const idMat3 authored = tilted.angles.ToMat3();
	LightStoredFrame identityFrame;
	identityFrame.Identity();
	LightAutoBase entryBase;
	AutoCaptureBase( tilted, entryBase );
	LightInfo entry;
	const bool prepared = ModalPrepareEntry( tilted, entry, entryBase, false, vec3_zero, &identityFrame );
	const bool levelledNow = !tilted.angles.ToMat3().Compare( authored, 1e-3f );
	// RV-C-ET-13: the gesture runs from the levelled light and moves it; the entry Cancel restores (HandlePress
	// sets cur = modalEntry, which needs an editor and a light, so it is not run here) keeps the authored roll
	LightInfo gestured = tilted;
	ModalRotate( gestured, tilted, 40.0f, 0.0f, 0.0f, 0.25f, 5.0f );
	const idMat3 gesturedAxis = gestured.angles.ToMat3();
	test.Check( prepared && levelledNow && !gesturedAxis.Compare( tilted.angles.ToMat3(), 1e-3f ) && !gesturedAxis.Compare( authored, 1e-3f )
				&& entry.angles.ToMat3().Compare( authored, 1e-5f ),
				"C-E-05: R entry levels the roll for the gesture, which turns the levelled light; the entry Cancel restores keeps the authored roll" );

	// ---- C-E-06 a shape switch keeps an emitter's noshadows and nospecular; a texture light resets as before
	LightInfo quiet = inStepLight;
	quiet.castShadows = false;
	quiet.skipSpecular = true;
	quiet.DefaultProjected();
	LightInfo quietSun = quiet;
	quietSun.DefaultSun();
	LightInfo quietTexture;
	quietTexture.DefaultPoint();
	quietTexture.castShadows = false;
	quietTexture.skipSpecular = true;
	quietTexture.DefaultProjected();
	idDict quietKeys;
	quiet.ToDict( &quietKeys );
	test.Check( !quiet.castShadows && quiet.skipSpecular && !quietSun.castShadows && quietSun.skipSpecular
				&& quietTexture.castShadows && !quietTexture.skipSpecular
				&& idStr::Cmp( quietKeys.GetString( "noshadows" ), "1" ) == 0 && idStr::Cmp( quietKeys.GetString( "nospecular" ), "1" ) == 0,
				"C-E-06: an emitter's shape switch keeps noshadows and nospecular; a texture light's resets them as before" );
}

//puncho start - batch C, engine part 2 (impl/C-CHOICES.md, C-E-10 to C-E-12, F-E4-01)
// F-E4-01: within one aim the start clamps to the range and comes back
void SelfTestAimStart( LightSelfTest& test )
{
	// ---- F-E4-01: within one aim under auto range a near aim clamps the start and a far aim gives it back
	LightInfo aimSpot = SelfTestEmitterSpot();
	aimSpot.emitter.start = 100.0f;
	aimSpot.autoRange = true;
	EmitterReachChanged( aimSpot );
	LightAutoBase aimBase;
	AutoCaptureBase( aimSpot, aimBase );
	const idVec3 aimDir( 0.6f, 0.0f, -0.8f );
	AutoAimEmitterSpot( aimSpot, aimBase, aimSpot.origin + aimDir * 40.0f );
	const float nearStart = aimSpot.emitter.start;
	const float nearAimRange = EM_Range( aimSpot.lightRadius );
	AutoAimEmitterSpot( aimSpot, aimBase, aimSpot.origin + aimDir * 600.0f );
	test.Check( SelfTestNear( nearAimRange, 40.0f / 0.6f, 1e-2f ) && SelfTestNear( nearStart, nearAimRange - 1.0f, 1e-3f ) && aimSpot.emitter.start == 100.0f
				&& SelfTestNear( EM_Range( aimSpot.lightRadius ), 1000.0f, 1e-1f ) && SelfTestNear( aimSpot.emitter.size, ( 1000.0f - 100.0f ) / EM_ReachFactor( aimSpot.emitter.falloff, 1.0f ), 1e-1f ),
				"F-E4-01: under auto range a near aim clamps the start to range - 1; a far aim in the same entry gives the entry start back" );
}

// batch D (impl/D-REVIEW-FIXES.md), the editor's findings: the checkpoint undo across a kind switch, the
// bulb at a gesture's entry, the session's Equilateral
void SelfTestReviewFixesD( LightSelfTest& test )
{
	const idDict noKeys;

	// ---- RV-C-ET-01, a texture light: (1) LMB in AUTO takes a checkpoint, (2) F opens the panel, (3) the
	// Emitter tab writes the emitter to the light, (4) F back and RMB: the light is the texture light again
	idDict live;
	live.Set( "classname", "light" );
	live.Set( "name", "et01_texture" );
	live.Set( "origin", "0 0 0" );
	live.Set( "light_radius", "300 300 300" );
	live.Set( "texture", "lights/squarelight1" );
	LightInfo cur;
	cur.FromDict( &live );
	const LightInfo undo = cur;
	idDict checkpointEmit;
	CheckpointKeys( live, undo, checkpointEmit );
	SwitchToEmitter( cur, live );
	idDict tabDict;
	cur.ToDict( &tabDict );
	SelfTestMerge( live, tabDict );
	const bool tabMadeEmitter = ( idStr::Cmp( live.GetString( "emitter" ), "1" ) == 0 );
	// what the undo wrote before the fix: the snapshot's ToDict alone, which has no emitter key
	idDict unfixed = live;
	idDict snapshotDict;
	LightInfo snapshot = undo;
	snapshot.ToDict( &snapshotDict );
	SelfTestMerge( unfixed, snapshotDict );
	idDict undoDict;
	CheckpointUndoDict( undo, live, checkpointEmit, undoDict );
	SelfTestMerge( live, undoDict );
	LightInfo back;
	back.FromDict( &live );
	test.Check( tabMadeEmitter && idStr::Cmp( unfixed.GetString( "emitter" ), "1" ) == 0 && live.MatchPrefix( "emit" ) == NULL && !back.emitter.enabled
				&& idStr::Cmp( live.GetString( "texture" ), "lights/squarelight1" ) == 0,
				"RV-C-ET-01: a checkpoint, the Emitter tab on a texture light, RMB: the light is a texture light again with no emit key (the snapshot alone left emitter 1)" );

	// ---- RV-C-ET-02: a gesture's entry turns a held emitter omni about its bulb
	LightInfo bulbOmni;
	bulbOmni.DefaultPoint();
	SwitchToEmitter( bulbOmni, noKeys );
	bulbOmni.origin.Set( 100.0f, 0.0f, 0.0f );
	bulbOmni.hasCenter = true;
	bulbOmni.lightCenter.Set( 16.0f, 0.0f, 32.0f );
	const idVec3 bulbBefore = LightGizmoOrigin( bulbOmni );
	LightAutoBase bulbBase;
	AutoCaptureBase( bulbOmni, bulbBase );
	LightInfo bulbAligned = bulbOmni;
	const bool bulbTurned = ModalAlignSphere( bulbAligned, bulbBase, idVec3( 300.0f, 120.0f, 80.0f ) );
	LightInfo plainPoint;
	plainPoint.DefaultPoint();
	plainPoint.origin.Set( 100.0f, 0.0f, 0.0f );
	plainPoint.hasCenter = true;
	plainPoint.lightCenter.Set( 16.0f, 0.0f, 32.0f );
	const bool plainTurned = ModalAlignSphere( plainPoint, bulbBase, idVec3( 300.0f, 120.0f, 80.0f ) );
	test.Check( bulbOmni.emitter.enabled && bulbTurned && LightGizmoOrigin( bulbAligned ).Compare( bulbBefore, 1e-3f ) && !bulbAligned.origin.Compare( bulbOmni.origin, 1e-1f )
				&& plainTurned && plainPoint.origin.Compare( idVec3( 100.0f, 0.0f, 0.0f ), 1e-6f ),
				"RV-C-ET-02: entering a gesture turns an emitter omni with a bulb offset about its bulb; a texture point light keeps its origin" );

	// ---- RV-C-ET-08: Equilateral once unticked stays so for a re-read emitter omni; the keys do not change
	idDict equalKeys;
	bulbOmni.ToDict( &equalKeys );
	equalKeys.DeleteEmptyKeys();
	LightInfo reread;
	reread.FromDict( &equalKeys );
	const bool tickedOnRead = reread.equalRadius;
	EquilateralForSession( reread, false );
	const bool tickedWithoutUntick = reread.equalRadius;
	EquilateralForSession( reread, true );
	idDict untickedKeys;
	reread.ToDict( &untickedKeys );
	LightInfo textureRead;
	textureRead.DefaultPoint();
	EquilateralForSession( textureRead, true );
	test.Check( tickedOnRead && tickedWithoutUntick && !reread.equalRadius && idStr::Cmp( untickedKeys.GetString( "light_radius" ), equalKeys.GetString( "light_radius" ) ) == 0
				&& textureRead.equalRadius,
				"RV-C-ET-08: after an untick a re-read emitter omni with equal radii shows three radii and writes the same light_radius; a texture light is not touched" );
}

// batch E ( impl/E-EMITTER-COSTS.md ): EC-01, the keys an emitter reads at spawn, and EC-02, a spot's
// shadow projection from the culling apex's inverse frame. EC-03 draws nothing headless and is not here
void SelfTestEmitterCosts( LightSelfTest& test )
{
	// ---- EC-01, EM_ParseFromDict: a key the shape, pattern or effect does not use holds its default
	idDict coneKeys;
	coneKeys.Set( "emitter", "1" );
	coneKeys.Set( "emit_shape", "omni" );
	coneKeys.Set( "emit_cone", "30" );
	coneKeys.Set( "emit_penumbra", "0.9" );
	coneKeys.Set( "emit_square", "8" );
	emitterData_t omniCone;
	EM_ParseFromDict( &coneKeys, &omniCone );
	coneKeys.Set( "emit_shape", "spot" );
	emitterData_t spotCone;
	EM_ParseFromDict( &coneKeys, &spotCone );
	test.Check( omniCone.coneH == 60.0f && omniCone.coneV == 60.0f && omniCone.penumbra == 0.2f && omniCone.squareness == 2.0f
				&& spotCone.coneH == 30.0f && spotCone.coneV == 30.0f && spotCone.penumbra == 0.9f && spotCone.squareness == 8.0f,
				"EC-01: an omni reads no emit_cone, emit_penumbra, emit_square (defaults); the same keys on a spot are read" );

	// the default tangents are a constant: the bits the parse computes for emit_cone "60"
	idDict sixty;
	sixty.Set( "emitter", "1" );
	sixty.Set( "emit_shape", "spot" );
	sixty.Set( "emit_cone", "60" );
	emitterData_t spotSixty;
	EM_ParseFromDict( &sixty, &spotSixty );
	test.Check( memcmp( &omniCone.tanHalfH, &spotSixty.tanHalfH, sizeof( float ) ) == 0 && memcmp( &omniCone.tanHalfV, &spotSixty.tanHalfV, sizeof( float ) ) == 0,
				"EC-01: the default half-cone tangent constant has the bits the parse computes for emit_cone \"60\"" );

	idDict patternKeys;
	patternKeys.Set( "emitter", "1" );
	patternKeys.Set( "emit_pattern", "none" );
	patternKeys.Set( "emit_pattern_strength", "0.6" );
	patternKeys.Set( "emit_pattern_scale", "3" );
	patternKeys.Set( "emit_pattern_phase", "0.25" );
	patternKeys.Set( "emit_effect", "none" );
	patternKeys.Set( "emit_effect_speed", "4" );
	patternKeys.Set( "emit_effect_amount", "0.5" );
	patternKeys.Set( "emit_effect_phase", "0.75" );
	emitterData_t plain;
	EM_ParseFromDict( &patternKeys, &plain );
	patternKeys.Set( "emit_pattern", "ice" );
	patternKeys.Set( "emit_effect", "pulse" );
	emitterData_t patterned;
	EM_ParseFromDict( &patternKeys, &patterned );
	test.Check( plain.patternStrength == 0.0f && plain.patternScale == 1.0f && plain.patternPhase == 0.0f
				&& plain.effectSpeed == 1.0f && plain.effectAmount == 1.0f && plain.effectPhase == 0.0f
				&& patterned.pattern == EMP_ICE && patterned.patternStrength == 0.6f && patterned.patternScale == 3.0f && patterned.patternPhase == 0.25f
				&& patterned.effect == EME_PULSE && patterned.effectSpeed == 4.0f && patterned.effectAmount == 0.5f && patterned.effectPhase == 0.75f,
				"EC-01: pattern none and effect none read none of their three keys (defaults); ice and pulse read them" );

	idDict sunKeys;
	sunKeys.Set( "emitter", "1" );
	sunKeys.Set( "emit_shape", "sun" );
	sunKeys.Set( "emit_falloff", "linear" );
	sunKeys.Set( "emit_size", "40" );
	sunKeys.Set( "emit_start", "12" );
	emitterData_t sun;
	EM_ParseFromDict( &sunKeys, &sun );
	test.Check( sun.shape == EM_SUN && sun.falloff == EMF_INVSQUARE && sun.size == 96.0f && sun.start == 0.0f,
				"EC-01: a sun reads no emit_falloff, emit_size, emit_start (defaults)" );

	idDict parallelKeys;
	parallelKeys.Set( "emitter", "1" );
	parallelKeys.Set( "parallel", "1" );
	emitterData_t inferred;
	EM_ParseFromDict( &parallelKeys, &inferred );
	parallelKeys.Set( "emit_shape", "omni" );
	emitterData_t named;
	EM_ParseFromDict( &parallelKeys, &named );
	test.Check( inferred.shape == EM_SUN && named.shape == EM_OMNI,
				"EC-01: emit_shape absent with parallel \"1\" is a sun; emit_shape \"omni\" with parallel \"1\" is an omni" );

	// ---- EC-01, ParseSpawnArgsToRenderLight: an emitter reads none of the five vectors, nor texture or
	// light, light_radius once and light_center only on an omni or a sun
	idDict stale;
	stale.Set( "classname", "light" );
	stale.Set( "origin", "10 20 30" );
	stale.Set( "emitter", "1" );
	stale.Set( "emit_shape", "omni" );
	stale.Set( "light_radius", "200 100 50" );
	stale.Set( "light_center", "4 5 6" );
	stale.Set( "light_target", "0 0 -256" );
	stale.Set( "light_up", "0 128 0" );
	stale.Set( "light_right", "128 0 0" );
	stale.Set( "light_start", "0 0 -8" );
	stale.Set( "light_end", "0 0 -300" );
	stale.Set( "texture", "lights/squarelight1" );
	renderLight_t omniLight;
	gameEdit->ParseSpawnArgsToRenderLight( &stale, &omniLight );
	stale.Set( "emit_shape", "spot" );
	renderLight_t spotLight;
	gameEdit->ParseSpawnArgsToRenderLight( &stale, &spotLight );
	const bool vectorsZero = omniLight.target == vec3_zero && omniLight.up == vec3_zero && omniLight.right == vec3_zero
							 && omniLight.start == vec3_zero && omniLight.end == vec3_zero && spotLight.target == vec3_zero && spotLight.end == vec3_zero;
	test.Check( vectorsZero && omniLight.pointLight && !omniLight.parallel && omniLight.lightRadius == idVec3( 200.0f, 100.0f, 50.0f )
				&& omniLight.lightCenter == idVec3( 4.0f, 5.0f, 6.0f ) && !spotLight.pointLight && spotLight.lightRadius == idVec3( 200.0f, 200.0f, 200.0f )
				&& spotLight.lightCenter == vec3_zero && omniLight.shader == spotLight.shader && omniLight.shader != NULL
				&& omniLight.shader == declManager->FindMaterial( "lights/defaultPointLight", false ),
				"EC-01: an emitter with stale light_target, light_up, light_right spawns with the five vectors zero; a spot has ( R, R, R ) and no centre, an omni keeps light_center" );

	// G0 section 4: a sun spawns as a parallel point light, whether emit_shape names it or parallel "1"
	// stands for an absent shape ( DP-G1E-04: no other check asserted it )
	idDict spawnSunKeys;
	spawnSunKeys.Set( "classname", "light" );
	spawnSunKeys.Set( "emitter", "1" );
	spawnSunKeys.Set( "emit_shape", "sun" );
	spawnSunKeys.Set( "light_radius", "512 512 1024" );
	spawnSunKeys.Set( "light_center", "0 0 2000" );
	renderLight_t namedSun;
	gameEdit->ParseSpawnArgsToRenderLight( &spawnSunKeys, &namedSun );
	spawnSunKeys.Delete( "emit_shape" );
	spawnSunKeys.Set( "parallel", "1" );
	renderLight_t inferredSun;
	gameEdit->ParseSpawnArgsToRenderLight( &spawnSunKeys, &inferredSun );
	test.Check( namedSun.emitter.enabled && namedSun.emitter.shape == EM_SUN && namedSun.parallel && namedSun.pointLight
				&& inferredSun.emitter.enabled && inferredSun.emitter.shape == EM_SUN && inferredSun.parallel && inferredSun.pointLight
				&& namedSun.lightRadius == idVec3( 512.0f, 512.0f, 1024.0f ) && namedSun.lightCenter == idVec3( 0.0f, 0.0f, 2000.0f )
				&& inferredSun.lightRadius == namedSun.lightRadius && inferredSun.lightCenter == namedSun.lightCenter,
				"G0 section 4: an emitter sun ( emit_shape \"sun\", or no shape and parallel \"1\" ) spawns with parallel and pointLight both set, light_radius its box and light_center its direction" );

	idDict lightKey;
	lightKey.Set( "classname", "light" );
	lightKey.Set( "emitter", "1" );
	lightKey.Set( "light", "200" );
	renderLight_t lightKeyLight;
	gameEdit->ParseSpawnArgsToRenderLight( &lightKey, &lightKeyLight );
	lightKey.Delete( "emitter" );
	renderLight_t texturePoint;
	gameEdit->ParseSpawnArgsToRenderLight( &lightKey, &texturePoint );
	test.Check( lightKeyLight.lightRadius == idVec3( 300.0f, 300.0f, 300.0f ) && texturePoint.lightRadius == idVec3( 200.0f, 200.0f, 200.0f ) && !texturePoint.emitter.enabled,
				"EC-01: an emitter with no light_radius and light \"200\" gets 300 300 300; the same light as a texture light still reads light \"200\"" );

	// a texture spot still reads its frustum
	stale.Delete( "emitter" );
	renderLight_t textureSpot;
	gameEdit->ParseSpawnArgsToRenderLight( &stale, &textureSpot );
	test.Check( !textureSpot.emitter.enabled && !textureSpot.pointLight && textureSpot.target == idVec3( 0.0f, 0.0f, -256.0f ) && textureSpot.up == idVec3( 0.0f, 128.0f, 0.0f )
				&& textureSpot.right == idVec3( 128.0f, 0.0f, 0.0f ) && textureSpot.start == idVec3( 0.0f, 0.0f, -8.0f ) && textureSpot.end == idVec3( 0.0f, 0.0f, -300.0f ),
				"EC-01: a texture spot reads its five vectors as before" );

	// DP-EC-01: the editor writes every emit_* key back from the block it parsed ( G0 section 2, "Writers" ), so it
	// reads them all ( EM_ParseAllFromDict ): editing a light leaves a key its shape, pattern or effect does not
	// use exactly as it was, so switching back brings the authored value
	static const char* const keptOmniKeys[][ 2 ] =
	{
		{ "emit_cone", "30" }, { "emit_penumbra", "0.9" }, { "emit_square", "8" },
		{ "emit_pattern_strength", "0.6" }, { "emit_pattern_scale", "3" }, { "emit_pattern_phase", "0.25" },
		{ "emit_effect_speed", "4" }, { "emit_effect_amount", "0.5" }, { "emit_effect_phase", "0.75" },
	};
	static const char* const keptSunKeys[][ 2 ] =
	{
		{ "emit_falloff", "linear" }, { "emit_size", "40" }, { "emit_start", "12" },
	};
	const int numKeptOmni = sizeof( keptOmniKeys ) / sizeof( keptOmniKeys[ 0 ] );
	const int numKeptSun = sizeof( keptSunKeys ) / sizeof( keptSunKeys[ 0 ] );
	idDict keptOmni;
	keptOmni.Set( "classname", "light" );
	keptOmni.Set( "origin", "0 0 0" );
	keptOmni.Set( "emitter", "1" );
	keptOmni.Set( "emit_shape", "omni" );
	keptOmni.Set( "light_radius", "300 300 300" );
	keptOmni.Set( "emit_pattern", "none" );
	keptOmni.Set( "emit_effect", "none" );
	for( int i = 0; i < numKeptOmni; i++ )
	{
		keptOmni.Set( keptOmniKeys[ i ][ 0 ], keptOmniKeys[ i ][ 1 ] );
	}
	idDict keptSun;
	keptSun.Set( "classname", "light" );
	keptSun.Set( "origin", "0 0 0" );
	keptSun.Set( "emitter", "1" );
	keptSun.Set( "emit_shape", "sun" );
	keptSun.Set( "parallel", "1" );
	keptSun.Set( "light_radius", "2048 2048 1024" );
	keptSun.Set( "light_center", "4 4 32" );
	for( int i = 0; i < numKeptSun; i++ )
	{
		keptSun.Set( keptSunKeys[ i ][ 0 ], keptSunKeys[ i ][ 1 ] );
	}

	// the edit: a colour change, then the editor's write
	LightInfo keptOmniLight;
	keptOmniLight.FromDict( &keptOmni );
	keptOmniLight.color.Set( 0.5f, 0.25f, 1.0f );
	idDict keptOmniWritten;
	keptOmniLight.ToDict( &keptOmniWritten );
	LightInfo keptSunLight;
	keptSunLight.FromDict( &keptSun );
	keptSunLight.color.Set( 0.5f, 0.25f, 1.0f );
	idDict keptSunWritten;
	keptSunLight.ToDict( &keptSunWritten );

	bool keptAll = true;
	for( int i = 0; i < numKeptOmni; i++ )
	{
		const char* written = keptOmniWritten.GetString( keptOmniKeys[ i ][ 0 ], keptOmniKeys[ i ][ 1 ] );
		if( idStr::Cmp( written, keptOmniKeys[ i ][ 1 ] ) != 0 )
		{
			common->Printf( "le_selfTest DP-EC-01 omni: %s written \"%s\", was \"%s\"\n", keptOmniKeys[ i ][ 0 ], written, keptOmniKeys[ i ][ 1 ] );
			keptAll = false;
		}
	}
	for( int i = 0; i < numKeptSun; i++ )
	{
		const char* written = keptSunWritten.GetString( keptSunKeys[ i ][ 0 ], keptSunKeys[ i ][ 1 ] );
		if( idStr::Cmp( written, keptSunKeys[ i ][ 1 ] ) != 0 )
		{
			common->Printf( "le_selfTest DP-EC-01 sun: %s written \"%s\", was \"%s\"\n", keptSunKeys[ i ][ 0 ], written, keptSunKeys[ i ][ 1 ] );
			keptAll = false;
		}
	}
	test.Check( keptAll, "DP-EC-01: editing an omni leaves its cone keys and a none pattern's and a none effect's three keys as they were; editing a sun leaves its falloff, size and start" );

	// the two entries agree in every field the light uses ( G0 section 3, "Two entries" ): an omni, a spot with a
	// pattern and an effect, a sun; the dicts carry every key, so the full read has something to differ on
	idDict both;
	both.Set( "emitter", "1" );
	both.Set( "emit_falloff", "exponential" );
	both.Set( "emit_size", "40" );
	both.Set( "emit_start", "12" );
	both.Set( "emit_clamp", "0" );
	both.Set( "emit_cone", "50 30" );
	both.Set( "emit_penumbra", "0.4" );
	both.Set( "emit_square", "6" );
	both.Set( "emit_pattern_strength", "0.6" );
	both.Set( "emit_pattern_scale", "3" );
	both.Set( "emit_pattern_phase", "0.25" );
	both.Set( "emit_effect_speed", "4" );
	both.Set( "emit_effect_amount", "0.5" );
	both.Set( "emit_effect_phase", "0.75" );
	bool entriesAgree = true;
	for( int c = 0; c < 3; c++ )
	{
		both.Set( "emit_shape", ( c == 0 ) ? "omni" : ( c == 1 ) ? "spot" : "sun" );
		both.Set( "emit_pattern", ( c == 1 ) ? "caustic" : "none" );
		both.Set( "emit_effect", ( c == 1 ) ? "pulse" : "none" );
		emitterData_t game;
		emitterData_t all;
		EM_ParseFromDict( &both, &game );
		EM_ParseAllFromDict( &both, &all );
		bool same = game.enabled == all.enabled && game.shape == all.shape && game.pattern == all.pattern && game.effect == all.effect
					&& game.energyClamp == all.energyClamp;
		if( game.shape != EM_SUN )
		{
			same = same && game.falloff == all.falloff && game.size == all.size && game.start == all.start;
		}
		if( game.shape == EM_SPOT )
		{
			same = same && game.coneH == all.coneH && game.coneV == all.coneV && game.tanHalfH == all.tanHalfH && game.tanHalfV == all.tanHalfV
				   && game.penumbra == all.penumbra && game.squareness == all.squareness;
		}
		if( game.pattern != EMP_NONE )
		{
			same = same && game.patternStrength == all.patternStrength && game.patternScale == all.patternScale && game.patternPhase == all.patternPhase;
		}
		if( game.effect != EME_NONE )
		{
			same = same && game.effectSpeed == all.effectSpeed && game.effectAmount == all.effectAmount && game.effectPhase == all.effectPhase;
		}
		entriesAgree = entriesAgree && same && ( c != 1 || ( game.pattern == EMP_CAUSTIC && game.effect == EME_PULSE && game.coneH == 50.0f ) );
	}
	test.Check( entriesAgree, "DP-EC-01: EM_ParseFromDict and EM_ParseAllFromDict give the same block in every field an omni, a spot with a pattern and an effect, and a sun use" );

	// ---- EC-02: the shadow projection from the apex's inverse against one built with a general inverse of
	// the bulb's frame ( what the derive did before ), relative to the largest element
	struct ec02Spot_t
	{
		idVec3		origin;
		idAngles	angles;
		float		range;
	};
	const ec02Spot_t spots[] =
	{
		{ idVec3( 0.0f, 0.0f, 0.0f ), idAngles( 0.0f, 0.0f, 0.0f ), 256.0f },
		{ idVec3( 120.0f, -64.0f, 32.0f ), idAngles( 90.0f, 0.0f, 0.0f ), 512.0f },
		{ idVec3( 300.0f, 200.0f, -100.0f ), idAngles( 33.0f, 127.0f, -41.0f ), 300.0f },
		{ idVec3( 100000.0f, 0.0f, 0.0f ), idAngles( 0.0f, 0.0f, 0.0f ), 256.0f },
		{ idVec3( 100000.0f, -70000.0f, 2000.0f ), idAngles( 17.0f, 211.0f, 63.0f ), 1024.0f },
	};
	idDict ec02Keys;
	ec02Keys.Set( "emitter", "1" );
	ec02Keys.Set( "emit_shape", "spot" );
	ec02Keys.Set( "emit_cone", "50 30" );
	emitterData_t ec02Spot;
	EM_ParseFromDict( &ec02Keys, &ec02Spot );
	float worstRelative = 0.0f;
	const int numSpots = sizeof( spots ) / sizeof( spots[ 0 ] );
	for( int s = 0; s < numSpots; s++ )
	{
		const idMat3 axis = spots[ s ].angles.ToMat3();
		const float pullBack = Max( 8.0f, spots[ s ].range / 512.0f );

		idRenderMatrix apexMatrix;
		idRenderMatrix::CreateFromOriginAxis( spots[ s ].origin - axis[0] * pullBack, axis, apexMatrix );
		idRenderMatrix inverseApex;
		idRenderMatrix::Inverse( apexMatrix, inverseApex );
		idRenderMatrix got;
		R_EmitterSpotShadowProject( ec02Spot, spots[ s ].range, pullBack, inverseApex, got );

		idRenderMatrix bulbMatrix;
		idRenderMatrix::CreateFromOriginAxis( spots[ s ].origin, axis, bulbMatrix );
		idRenderMatrix inverseBulb;
		idRenderMatrix::Inverse( bulbMatrix, inverseBulb );
		idRenderMatrix want;
		R_EmitterSpotShadowProject( ec02Spot, spots[ s ].range, 0.0f, inverseBulb, want );

		float largest = 0.0f;
		float difference = 0.0f;
		for( int i = 0; i < 4; i++ )
		{
			for( int j = 0; j < 4; j++ )
			{
				largest = Max( largest, idMath::Fabs( want[ i ][ j ] ) );
				difference = Max( difference, idMath::Fabs( got[ i ][ j ] - want[ i ][ j ] ) );
			}
		}
		const float relative = ( largest > 0.0f ) ? difference / largest : difference;
		common->Printf( "le_selfTest EC-02 spot %d: origin %s, largest element %g, largest difference %g, relative %g\n", s,
						spots[ s ].origin.ToString( 0 ), largest, difference, relative );
		worstRelative = Max( worstRelative, relative );
	}
	common->Printf( "le_selfTest EC-02: largest shadow-projection difference relative to the largest element: %g\n", worstRelative );
	test.Check( worstRelative < 1e-5f, "EC-02: a spot's shadow projection from the apex's inverse matches a general inverse of the bulb's frame" );
}
//puncho end

// the opening mode follows le_startEasy; runs Open and Close on the tool, so only while it is closed
void SelfTestOpenMode( LightSelfTest& test )
{
	LightEditor& editor = LightEditor::Instance();
	if( editor.IsOpen() )
	{
		common->Printf( "SKIP Open: the editor is open, le_startEasy not checked\n" );
		return;
	}

	const bool startEasy = le_startEasy.GetBool();

	le_startEasy.SetBool( false );
	editor.Open();
	const bool opensHidden = editor.IsOpen() && !editor.EasyModeActive() && !editor.IsShown();
	editor.Close();

	le_startEasy.SetBool( true );
	editor.Open();
	const bool opensEasy = editor.EasyModeActive() && editor.IsShown();
	editor.Close();

	le_startEasy.SetBool( startEasy );
	test.Check( opensHidden && opensEasy && !editor.IsOpen(), "Open: le_startEasy 0 shows nothing until a pick, 1 opens easy mode" );
}


} //namespace ImGuiTools

#endif // !ID_RETAIL
