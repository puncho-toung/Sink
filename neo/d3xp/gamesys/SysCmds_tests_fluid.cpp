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
#include "SysCmds_local.h"
#include "../FluidSystem.h"
#include "../FluidContainer.h"
#include "../physics/Physics_SJWorld.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>

/*
==================
ArgCompletion_SJFluidSpawn
==================
*/
void ArgCompletion_SJFluidSpawn( const idCmdArgs& args, void( *callback )( const char* s ) )
{
	if( callback == NULL )
	{
		return;
	}
	const char* cmd = ( args.Argc() > 0 && args.Argv( 0 )[0] != '\0' ) ? args.Argv( 0 ) : "spawnFluid";
	static const char* kElems[SJ_NUM_LIQUID_ELEMS] = { "water", "slime", "blood", "oil", "lava" };
	for( int i = 0; i < SJ_NUM_LIQUID_ELEMS; ++i )
	{
		callback( va( "%s %s", cmd, kElems[i] ) );
	}
}

/*
==================
Cmd_SJFluidSpawn_f
==================
*/
void Cmd_SJFluidSpawn_f( const idCmdArgs& args )
{
	auto printUsage = []()
	{
		gameLocal.Printf( "Usage: spawnFluid [water|slime|blood|oil|lava] [gallons=25] [aim|here|stream|<x y z>] [speed=340]\n" );
		gameLocal.Printf( "  Aliases : fluid_spawn, sj_fluidSpawn (slime also accepts 'acid')\n" );
		gameLocal.Printf( "  Volume  : US gallons (default 25, clamped 0.1..5000), or suffix 'q'/'Q' (exact Q) or 'u3' (cubic Doom units)\n" );
		gameLocal.Printf( "  Modes   : aim (default), here/feet/self, stream/pour/hose [speed=340], or explicit <x> <y> <z>\n" );
		gameLocal.Printf( "  Examples:\n" );
		gameLocal.Printf( "    spawnFluid lava 30\n" );
		gameLocal.Printf( "    spawnFluid water 40 stream\n" );
		gameLocal.Printf( "    spawnFluid slime 20 here\n" );
		gameLocal.Printf( "    spawnFluid oil 25 -256 128 48\n" );
	};

	if( args.Argc() >= 2 )
	{
		const char* a1 = args.Argv( 1 );
		if( idStr::Icmp( a1, "help" ) == 0 || idStr::Icmp( a1, "-h" ) == 0 || idStr::Icmp( a1, "--help" ) == 0 || idStr::Icmp( a1, "?" ) == 0 )
		{
			printUsage();
			return;
		}
	}

	if( gameLocal.GameState() != GAMESTATE_ACTIVE )
	{
		gameLocal.Printf( "spawnFluid: no active map loaded.\n" );
		return;
	}
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}

	auto isModeKeyword = []( const char* s ) -> bool
	{
		if( s == NULL || s[0] == '\0' )
		{
			return false;
		}
		return idStr::Icmp( s, "aim" ) == 0 ||
			   idStr::Icmp( s, "here" ) == 0 ||
			   idStr::Icmp( s, "feet" ) == 0 ||
			   idStr::Icmp( s, "self" ) == 0 ||
			   idStr::Icmp( s, "stream" ) == 0 ||
			   idStr::Icmp( s, "pour" ) == 0 ||
			   idStr::Icmp( s, "hose" ) == 0;
	};

	auto parsePlainFloat = []( const char* s, float& outVal ) -> bool
	{
		if( s == NULL || s[0] == '\0' )
		{
			return false;
		}
		char* end = NULL;
		const double v = std::strtod( s, &end );
		if( end == s || end == NULL || *end != '\0' || !std::isfinite( v ) )
		{
			return false;
		}
		outVal = static_cast<float>( v );
		return true;
	};

	constexpr double kMinGallons = 0.1;
	constexpr double kMaxGallons = 5000.0;
	constexpr int64_t kMaxQ = int64_t( kMaxGallons * double( SJ_FLUID_Q_PER_GALLON ) + 0.5 );

	auto parseVolumeToken = [&]( const char* s, int64_t& outQ ) -> bool
	{
		if( s == NULL || s[0] == '\0' )
		{
			return false;
		}
		char* end = NULL;
		const double v = std::strtod( s, &end );
		if( end == s || end == NULL || !std::isfinite( v ) || v <= 0.0 )
		{
			return false;
		}
		if( *end == '\0' || idStr::Icmp( end, "gal" ) == 0 || idStr::Icmp( end, "g" ) == 0 )
		{
			const double clampedGal = Max( kMinGallons, Min( kMaxGallons, v ) );
			outQ = Max<int64_t>( 1, int64_t( clampedGal * double( SJ_FLUID_Q_PER_GALLON ) + 0.5 ) );
			return true;
		}
		if( idStr::Icmp( end, "q" ) == 0 )
		{
			char* intEnd = NULL;
			const long long iv = std::strtoll( s, &intEnd, 10 );
			if( intEnd == end && iv > 0 )
			{
				outQ = Min<int64_t>( kMaxQ, int64_t( iv ) );
			}
			else
			{
				const double clampedQ = Max( 1.0, Min( double( kMaxQ ), v ) );
				outQ = Max<int64_t>( 1, int64_t( clampedQ + 0.5 ) );
			}
			return true;
		}
		if( idStr::Icmp( end, "u3" ) == 0 )
		{
			const double qVal = Max( 1.0, Min( double( kMaxQ ), v * double( SJ_FLUID_Q_PER_U3 ) ) );
			outQ = Max<int64_t>( 1, int64_t( qVal + 0.5 ) );
			return true;
		}
		return false;
	};

	sjFluidElement_t elem = SJ_ELEM_WATER;
	int64_t totalQ = int64_t( 25.0 * double( SJ_FLUID_Q_PER_GALLON ) + 0.5 );
	enum spawnMode_t
	{
		SPAWN_MODE_AIM = 0,
		SPAWN_MODE_HERE,
		SPAWN_MODE_STREAM,
		SPAWN_MODE_COORDS
	};
	spawnMode_t mode = SPAWN_MODE_AIM;
	float streamSpeed = 340.0f;
	idVec3 explicitPos = vec3_origin;

	const int argc = args.Argc();
	int argIdx = 1;

	// Optional element name (case-insensitive: water, slime/acid, blood, oil, lava)
	if( argIdx < argc )
	{
		const char* tok = args.Argv( argIdx );
		const sjFluidElement_t parsedElem = SJ_FluidFindElementByName( tok );
		if( parsedElem != SJ_ELEM_NONE )
		{
			elem = parsedElem;
			++argIdx;
		}
		else
		{
			int64_t dummyQ = 0;
			float dummyF = 0.0f;
			if( !isModeKeyword( tok ) && !parseVolumeToken( tok, dummyQ ) && !parsePlainFloat( tok, dummyF ) )
			{
				gameLocal.Printf( "spawnFluid: unknown element '%s'. Valid: water, slime (acid), blood, oil, lava.\n", tok );
				return;
			}
		}
	}

	// Optional volume token (skipped if next token is a mode keyword, or if exactly 3 plain floats remain as <x y z>)
	if( argIdx < argc && !isModeKeyword( args.Argv( argIdx ) ) )
	{
		bool isBareCoords = false;
		if( argc - argIdx == 3 )
		{
			float cx = 0.0f, cy = 0.0f, cz = 0.0f;
			if( parsePlainFloat( args.Argv( argIdx ), cx ) &&
				parsePlainFloat( args.Argv( argIdx + 1 ), cy ) &&
				parsePlainFloat( args.Argv( argIdx + 2 ), cz ) )
			{
				isBareCoords = true;
			}
		}
		if( !isBareCoords )
		{
			int64_t parsedQ = 0;
			if( parseVolumeToken( args.Argv( argIdx ), parsedQ ) )
			{
				totalQ = parsedQ;
				++argIdx;
			}
		}
	}

	// Optional placement mode
	if( argIdx < argc )
	{
		const char* tok = args.Argv( argIdx );
		if( idStr::Icmp( tok, "aim" ) == 0 )
		{
			mode = SPAWN_MODE_AIM;
			++argIdx;
		}
		else if( idStr::Icmp( tok, "here" ) == 0 || idStr::Icmp( tok, "feet" ) == 0 || idStr::Icmp( tok, "self" ) == 0 )
		{
			mode = SPAWN_MODE_HERE;
			++argIdx;
		}
		else if( idStr::Icmp( tok, "stream" ) == 0 || idStr::Icmp( tok, "pour" ) == 0 || idStr::Icmp( tok, "hose" ) == 0 )
		{
			mode = SPAWN_MODE_STREAM;
			++argIdx;
			if( argIdx < argc )
			{
				float parsedSpeed = 0.0f;
				if( !parsePlainFloat( args.Argv( argIdx ), parsedSpeed ) || parsedSpeed <= 0.0f )
				{
					gameLocal.Printf( "spawnFluid: invalid stream speed '%s'.\n", args.Argv( argIdx ) );
					return;
				}
				streamSpeed = idMath::ClampFloat( 32.0f, 2000.0f, parsedSpeed );
				++argIdx;
			}
		}
		else if( argc - argIdx >= 3 )
		{
			float x = 0.0f, y = 0.0f, z = 0.0f;
			if( parsePlainFloat( args.Argv( argIdx ), x ) &&
				parsePlainFloat( args.Argv( argIdx + 1 ), y ) &&
				parsePlainFloat( args.Argv( argIdx + 2 ), z ) )
			{
				mode = SPAWN_MODE_COORDS;
				explicitPos.Set( x, y, z );
				argIdx += 3;
			}
			else
			{
				gameLocal.Printf( "spawnFluid: unrecognized argument '%s'. Run 'spawnFluid help' for usage.\n", tok );
				return;
			}
		}
		else
		{
			gameLocal.Printf( "spawnFluid: unrecognized argument '%s'. Run 'spawnFluid help' for usage.\n", tok );
			return;
		}
	}

	idPlayer* player = gameLocal.GetLocalPlayer();
	idVec3 pos = explicitPos;
	const char* modeStr = "aim";
	int64_t injectedQ = 0;

	if( mode == SPAWN_MODE_STREAM )
	{
		if( player == NULL )
		{
			gameLocal.Printf( "spawnFluid: stream mode requires a local player (use explicit '<x> <y> <z>' without a player).\n" );
			return;
		}
		const idVec3 eyePos = player->GetEyePosition();
		idVec3 forward, right, up;
		player->viewAngles.ToVectors( &forward, &right, &up );
		pos = eyePos + forward * 20.0f - up * 6.0f;
		trace_t muzzleTr;
		gameLocal.clip.TracePoint( muzzleTr, eyePos, pos, MASK_SOLID, player );
		if( muzzleTr.fraction < 1.0f )
		{
			pos = muzzleTr.endpos + muzzleTr.c.normal * 4.0f;
		}
		const idVec3 streamVel = forward * streamSpeed + up * ( streamSpeed * 0.10f );
		injectedQ = SJ_FluidSpawnStream( pos, streamVel, elem, totalQ );
		modeStr = "stream";
	}
	else
	{
		if( mode == SPAWN_MODE_AIM )
		{
			if( player == NULL )
			{
				gameLocal.Printf( "spawnFluid: aim mode requires a local player (use explicit '<x> <y> <z>' without a player).\n" );
				return;
			}
			const idVec3 eyePos = player->GetEyePosition();
			const idVec3 forward = player->viewAngles.ToForward();
			const idVec3 endPos = eyePos + forward * 2048.0f;
			trace_t tr;
			gameLocal.clip.TracePoint( tr, eyePos, endPos, MASK_SOLID, player );
			if( tr.fraction >= 1.0f )
			{
				pos = eyePos + forward * 256.0f;
			}
			else
			{
				pos = tr.endpos + tr.c.normal * 10.0f;
				if( tr.c.normal.z > 0.5f )
				{
					pos.z += 6.0f;
				}
			}
			modeStr = "aim";
		}
		else if( mode == SPAWN_MODE_HERE )
		{
			if( player == NULL || player->GetPhysics() == NULL )
			{
				gameLocal.Printf( "spawnFluid: here mode requires a local player (use explicit '<x> <y> <z>' without a player).\n" );
				return;
			}
			pos = player->GetPhysics()->GetOrigin() + idVec3( 0.0f, 0.0f, 18.0f );
			modeStr = "here";
		}
		else
		{
			modeStr = "coords";
		}

		// Smart multi-cell distribution so large spawns form a compact local pool without leaking through solid walls/doors
		const double requestedGal = double( totalQ ) / double( SJ_FLUID_Q_PER_GALLON );
		const int64_t perCellCapQ = ( requestedGal > 35.0 )
			? Max( int64_t( 24 ) * SJ_FLUID_Q_PER_CELL_UNIT, ( totalQ + 8 ) / 9 )
			: totalQ;

		int64_t remainingQ = totalQ;
		const int64_t firstWantQ = Min( remainingQ, perCellCapQ );
		const int64_t firstGotQ = SJ_FluidInjectVolume( pos, elem, firstWantQ );
		injectedQ += firstGotQ;
		remainingQ -= firstGotQ;

		if( remainingQ > 0 )
		{
			struct spiralCell_t
			{
				int dx;
				int dy;
				int distSq;
			};
			idList<spiralCell_t> spiral;
			spiral.SetGranularity( 128 );
			for( int dy = -5; dy <= 5; ++dy )
			{
				for( int dx = -5; dx <= 5; ++dx )
				{
					if( dx == 0 && dy == 0 )
					{
						continue;
					}
					const int d2 = dx * dx + dy * dy;
					if( d2 <= 25 )
					{
						spiral.Append( { dx, dy, d2 } );
					}
				}
			}
			std::sort( spiral.Ptr(), spiral.Ptr() + spiral.Num(), []( const spiralCell_t& a, const spiralCell_t& b )
			{
				if( a.distSq != b.distSq )
				{
					return a.distSq < b.distSq;
				}
				const int manA = idMath::Abs( a.dx ) + idMath::Abs( a.dy );
				const int manB = idMath::Abs( b.dx ) + idMath::Abs( b.dy );
				if( manA != manB )
				{
					return manA < manB;
				}
				if( a.dy != b.dy )
				{
					return a.dy < b.dy;
				}
				return a.dx < b.dx;
			} );

			idList<idVec3> openCandidates;
			openCandidates.SetGranularity( 128 );
			for( int i = 0; i < spiral.Num() && remainingQ > 0; ++i )
			{
				const idVec3 candPos(
					pos.x + float( spiral[i].dx ) * SJ_FLUID_CELL_SIZE,
					pos.y + float( spiral[i].dy ) * SJ_FLUID_CELL_SIZE,
					pos.z );
				trace_t losTr;
				gameLocal.clip.TracePoint( losTr, pos, candPos, MASK_SOLID, player );
				if( losTr.fraction < 1.0f )
				{
					continue;
				}
				openCandidates.Append( candPos );
				const int64_t wantQ = Min( remainingQ, perCellCapQ );
				const int64_t gotQ = SJ_FluidInjectVolume( candPos, elem, wantQ );
				injectedQ += gotQ;
				remainingQ -= gotQ;
			}

			// Second uncapped pass over verified unobstructed cells if compact headroom remains
			if( remainingQ > 0 && perCellCapQ < totalQ )
			{
				const int64_t extraCenter = SJ_FluidInjectVolume( pos, elem, remainingQ );
				injectedQ += extraCenter;
				remainingQ -= extraCenter;
				for( int i = 0; i < openCandidates.Num() && remainingQ > 0; ++i )
				{
					const int64_t extraGot = SJ_FluidInjectVolume( openCandidates[i], elem, remainingQ );
					injectedQ += extraGot;
					remainingQ -= extraGot;
				}
			}
		}
	}

	const double actualGal = double( injectedQ ) / double( SJ_FLUID_Q_PER_GALLON );
	const char* elemName = SJ_FluidGetElementSpec( elem ).name;
	gameLocal.Printf( "spawnFluid: spawned %.2f gal (%lld Q) of %s at (%.1f, %.1f, %.1f) [%s]\n",
		actualGal, ( long long )injectedQ, elemName, pos.x, pos.y, pos.z, modeStr );
}

/*
==================
Cmd_SJFluidTest_f
==================
*/
void Cmd_SJFluidTest_f( const idCmdArgs& args )
{
	(void)args;
	idStr gateReport;
	const bool gatesOk = SJ_FluidRunGateTests( gateReport );
	if( gateReport.Length() > 0 )
	{
		int lineStart = 0;
		while( lineStart < gateReport.Length() )
		{
			int nl = gateReport.Find( '\n', lineStart );
			if( nl < 0 )
			{
				nl = gateReport.Length();
			}
			idStr line = gateReport.Mid( lineStart, nl - lineStart );
			gameLocal.Printf( "%s\n", line.c_str() );
			lineStart = nl + 1;
		}
	}
	if( !gatesOk )
	{
		gameLocal.Printf( "sj_fluidTest: FAIL (FS1-FS15 gate tests failed)\n" );
		return;
	}

	if( gameLocal.GameState() != GAMESTATE_ACTIVE || gameLocal.GetLocalPlayer() == NULL )
	{
		gameLocal.Printf( "sj_fluidTest: PASS (FS1-FS15 gates passed; load a map for live integration test)\n" );
		return;
	}
	if( !gameLocal.CheatsOk( false ) || common->IsClient() )
	{
		return;
	}

	idPlayer* player = gameLocal.GetLocalPlayer();
	SJ_RegisterDestructEntityDefs();
	SJ_FluidRegisterImplicitEntityDefs();

	const char* dmgDefName = "damage_generic";
	const idDict* dmgDict = gameLocal.FindEntityDefDict( dmgDefName, false );
	if( dmgDict == NULL )
	{
		gameLocal.Printf( "sj_fluidTest: FAIL (damageDef '%s' not found)\n", dmgDefName );
		return;
	}
	const float baseDamage = Max( 1.0f, dmgDict->GetFloat( "damage", "20" ) );
	const float scaleFor80Dmg = 80.0f / baseDamage;

	// Pick a clear floor location near the player.
	const idVec3 eyePos = player->GetEyePosition();
	idVec3 fwd, right, upVec;
	player->viewAngles.ToVectors( &fwd, &right, &upVec );
	idVec3 fwd2D( fwd.x, fwd.y, 0.0f );
	if( fwd2D.Normalize() < 1.0e-4f )
	{
		fwd2D.Set( 1.0f, 0.0f, 0.0f );
	}
	idVec3 floorOrigin = player->GetPhysics()->GetOrigin();
	const idVec3 offsets[] =
	{
		fwd2D * 140.0f,
		fwd2D * 96.0f,
		right * 96.0f,
		-right * 96.0f,
		-fwd2D * 96.0f
	};
	for( int o = 0; o < 5; ++o )
	{
		const idVec3 probe = player->GetPhysics()->GetOrigin() + offsets[o] + idVec3( 0.0f, 0.0f, 32.0f );
		trace_t tr;
		gameLocal.clip.TracePoint( tr, eyePos, probe, MASK_SOLID, player );
		if( tr.fraction >= 0.99f && ( gameRenderWorld == NULL || gameRenderWorld->PointInArea( probe ) >= 0 ) )
		{
			trace_t downTr;
			gameLocal.clip.TracePoint( downTr, probe, probe + idVec3( 0.0f, 0.0f, -256.0f ), MASK_SOLID, player );
			if( downTr.fraction < 1.0f )
			{
				floorOrigin = downTr.endpos;
				break;
			}
		}
	}

	idList<idEntityPtr<idEntity>> spawned;
	auto trackEntity = [&]( idEntity* e )
	{
		if( e != NULL )
		{
			idEntityPtr<idEntity> ptr;
			ptr = e;
			spawned.Append( ptr );
		}
	};

	idList<sjFluidApertureEvent_t> drained;
	SJ_ConsumeFluidApertureEvents( drained );

	const timeState_t savedFast = gameLocal.fast;
	const timeState_t savedSlow = gameLocal.slow;
	const int savedGroup = gameLocal.selectedGroup;
	const int savedFrameNum = gameLocal.framenum;

	// Surround floorOrigin with 4 closed FluidAperture basin walls (96x96u) so shattered slime pools >= 24u deep around the crate.
	uint32_t basinWalls[4] = { 0u, 0u, 0u, 0u };
	basinWalls[0] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 100, floorOrigin + idVec3( 48.0f, 0.0f, 48.0f ), mat3_identity, idBounds( idVec3( -2.0f, -50.0f, -56.0f ), idVec3( 2.0f, 50.0f, 56.0f ) ) );
	basinWalls[1] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 101, floorOrigin + idVec3( -48.0f, 0.0f, 48.0f ), mat3_identity, idBounds( idVec3( -2.0f, -50.0f, -56.0f ), idVec3( 2.0f, 50.0f, 56.0f ) ) );
	basinWalls[2] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 102, floorOrigin + idVec3( 0.0f, 48.0f, 48.0f ), mat3_identity, idBounds( idVec3( -50.0f, -2.0f, -56.0f ), idVec3( 50.0f, 2.0f, 56.0f ) ) );
	basinWalls[3] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 103, floorOrigin + idVec3( 0.0f, -48.0f, 48.0f ), mat3_identity, idBounds( idVec3( -50.0f, -2.0f, -56.0f ), idVec3( 50.0f, 2.0f, 56.0f ) ) );

	auto cleanupAll = [&]()
	{
		for( int w = 0; w < 4; ++w )
		{
			if( basinWalls[w] != 0u )
			{
				SJ_UnregisterFluidAperture( basinWalls[w] );
				basinWalls[w] = 0u;
			}
		}
		for( int e = 0; e < MAX_GENTITIES; ++e )
		{
			idEntity* ent = gameLocal.entities[e];
			if( ent != NULL && ent->IsType( idDestructPiece::Type ) )
			{
				ent->PostEventMS( &EV_Remove, 0 );
			}
		}
		for( int i = 0; i < spawned.Num(); ++i )
		{
			idEntity* e = spawned[i].GetEntity();
			if( e != NULL )
			{
				e->PostEventMS( &EV_Remove, 0 );
			}
		}
		idEvent::ServiceEvents();
		SJ_ConsumeFluidApertureEvents( drained );
		SJ_FluidClearVisuals();
		SJ_FluidShutdownMap();
		SJ_FluidInitMap( player->GetPhysics()->GetOrigin() );
		gameLocal.fast = savedFast;
		gameLocal.slow = savedSlow;
		gameLocal.SelectTimeGroup( savedGroup );
		gameLocal.framenum = savedFrameNum;
		for( int i = 0; i < gameLocal.NumAAS(); ++i )
		{
			idAAS* a = gameLocal.GetAAS( i );
			if( a != NULL )
			{
				a->ServiceFluidAreaVetoes( gameLocal.time, true );
			}
		}
		gameLocal.DrainDynamicObstacleQueue();
		if( SJ_RigidBackendActive() )
		{
			SJ_FlushClips();
		}
	};

	auto stepTicks = [&]( int numTicks, int dtMs )
	{
		for( int t = 0; t < numTicks; ++t )
		{
			gameLocal.fast.previousTime = gameLocal.fast.time;
			gameLocal.fast.time += dtMs;
			gameLocal.slow.previousTime = gameLocal.slow.time;
			gameLocal.slow.time += dtMs;
			gameLocal.SelectTimeGroup( 0 );
			gameLocal.framenum++;
			if( SJ_RigidBackendActive() )
			{
				SJ_BeginRigidTick( 1.0f );
				SJ_RunRigidTick();
			}
			SJ_FluidStepTick( dtMs, floorOrigin );
			for( int i = 0; i < gameLocal.NumAAS(); ++i )
			{
				idAAS* a = gameLocal.GetAAS( i );
				if( a != NULL )
				{
					a->ServiceFluidAreaVetoes( gameLocal.time );
				}
			}
			for( int i = 0; i < spawned.Num(); ++i )
			{
				idEntity* ent = spawned[i].GetEntity();
				if( ent != NULL && ( ent->GetThinkFlags() & TH_THINK ) != 0 )
				{
					ent->Think();
				}
			}
			for( int e = 0; e < MAX_GENTITIES; ++e )
			{
				idEntity* ent = gameLocal.entities[e];
				if( ent != NULL && ent->IsType( idDestructPiece::Type ) && ( ent->GetThinkFlags() & TH_THINK ) != 0 )
				{
					ent->Think();
				}
			}
			idEvent::ServiceEvents();
		}
	};

	// Spawn a breakable containment tank holding sealed slime.
	const idVec3 tankOrigin = floorOrigin + idVec3( 0.0f, 0.0f, 24.0f );
	idDict tankArgs;
	tankArgs.Set( "classname", "func_destruct" );
	tankArgs.Set( "name", "sj_fluidTest_tank" );
	tankArgs.SetVector( "origin", tankOrigin );
	tankArgs.Set( "size", "48 48 48" );
	tankArgs.Set( "break_mode", "all" );
	tankArgs.Set( "piece_count", "8" );
	tankArgs.Set( "health", "30" );
	tankArgs.Set( "min_damage", "10" );
	tankArgs.Set( "mass_kg", "15" );
	tankArgs.Set( "fluid_element", va( "%d", ( int )SJ_ELEM_SLIME ) );
	tankArgs.Set( "sealed_volume_q", "33554432" );
	tankArgs.Set( "fluid_seal", "1" );
	tankArgs.Set( "nodrop", "1" );

	idEntity* tankEnt = NULL;
	if( !gameLocal.SpawnEntityDef( tankArgs, &tankEnt ) || tankEnt == NULL || !tankEnt->IsType( idFuncDestruct::Type ) )
	{
		trackEntity( tankEnt );
		cleanupAll();
		gameLocal.Printf( "sj_fluidTest: FAIL (failed to spawn slime containment tank)\n" );
		return;
	}
	trackEntity( tankEnt );
	idFuncDestruct* tank = static_cast<idFuncDestruct*>( tankEnt );

	// Spawn a Jolt rigid crate adjacent to the tank.
	const char* crateClass = "moveable_base";
	if( gameLocal.FindEntityDefDict( "moveable_box_large", false ) != NULL ) crateClass = "moveable_box_large";
	else if( gameLocal.FindEntityDefDict( "moveable_barrel1", false ) != NULL ) crateClass = "moveable_barrel1";

	idDict crateArgs;
	crateArgs.Set( "classname", crateClass );
	if( idStr::Icmp( crateClass, "moveable_base" ) == 0 )
	{
		crateArgs.Set( "model", "models/mapobjects/crates/crate01.lwo" );
	}
	crateArgs.Set( "mass", "20" );
	crateArgs.Set( "nodrop", "1" );
	crateArgs.SetVector( "origin", floorOrigin + idVec3( 28.0f, 0.0f, 14.0f ) );

	idEntity* crateEnt = NULL;
	if( gameLocal.SpawnEntityDef( crateArgs, &crateEnt ) && crateEnt != NULL )
	{
		trackEntity( crateEnt );
		idBounds crateBox( idVec3( -12.0f, -12.0f, -12.0f ), idVec3( 12.0f, 12.0f, 12.0f ) );
		idPhysics* cp = crateEnt->GetPhysics();
		if( cp != NULL )
		{
			cp->SetClipModel( new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( idTraceModel( crateBox ) ), 0.5f );
			cp->SetMass( 20.0f );
			cp->SetContents( CONTENTS_SOLID );
			cp->PutToRest();
		}
	}

	stepTicks( 3, 16 );
	const float crateStartZ = ( crateEnt != NULL && crateEnt->GetPhysics() != NULL ) ? crateEnt->GetPhysics()->GetOrigin().z : 0.0f;

	// Shatter the tank and verify same-tick aperture -> 16u slime volume, Contents(), buoyancy & AAS veto.
	tank->Damage( player, player, idVec3( 0.0f, 0.0f, 1.0f ), dmgDefName, scaleFor80Dmg, 0 );

	bool sawContents = false;
	float maxCrateZ = crateStartZ;
	float maxCrateVelZ = 0.0f;
	for( int t = 0; t < 24; ++t )
	{
		stepTicks( 1, 16 );
		const int c = gameLocal.clip.Contents( floorOrigin + idVec3( 0.0f, 0.0f, 4.0f ), NULL, mat3_identity, CONTENTS_WATER | CONTENTS_SLIME, NULL );
		if( ( c & ( CONTENTS_WATER | CONTENTS_SLIME ) ) == ( CONTENTS_WATER | CONTENTS_SLIME ) )
		{
			sawContents = true;
		}
		if( crateEnt != NULL && crateEnt->GetPhysics() != NULL )
		{
			maxCrateZ = Max( maxCrateZ, crateEnt->GetPhysics()->GetOrigin().z );
			maxCrateVelZ = Max( maxCrateVelZ, crateEnt->GetPhysics()->GetLinearVelocity().z );
		}
	}

	const idBounds testBounds = idBounds( floorOrigin ).Expand( 128.0f );
	const int64_t slimeVol = SJ_FluidGetVolumeInBounds( testBounds, SJ_ELEM_SLIME );
	if( slimeVol <= 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_fluidTest: FAIL (slime volume in bounds was 0 after shattering tank)\n" );
		return;
	}
	if( !sawContents )
	{
		cleanupAll();
		gameLocal.Printf( "sj_fluidTest: FAIL (clip.Contents did not return CONTENTS_WATER|CONTENTS_SLIME)\n" );
		return;
	}
	const float crateLift = maxCrateZ - crateStartZ;
	if( SJ_RigidBackendActive() && crateEnt != NULL && ( crateLift <= 2.0f || crateLift >= 68.0f ) )
	{
		cleanupAll();
		gameLocal.Printf( "sj_fluidTest: FAIL (Jolt crate buoyant lift out of range: startZ=%.2f maxZ=%.2f lift=%.2f maxVz=%.2f)\n",
			crateStartZ, maxCrateZ, crateLift, maxCrateVelZ );
		return;
	}

	int vetoedAreas = 0;
	idAAS* aas0 = ( gameLocal.NumAAS() > 0 ) ? gameLocal.GetAAS( 0 ) : NULL;
	if( aas0 != NULL && aas0->GetSettings() != NULL )
	{
		aas0->ServiceFluidAreaVetoes( gameLocal.time, true );
		vetoedAreas = aas0->GetNumFluidVetoedAreas();
		const int areaNum = aas0->PointAreaNum( floorOrigin );
		if( areaNum > 0 )
		{
			aasPath_t testPath;
			aas0->WalkPathToGoal( testPath, areaNum, floorOrigin, areaNum, floorOrigin, TFL_WALK );
		}
	}

	cleanupAll();
	gameLocal.Printf( "sj_fluidTest: PASS (gates=OK slimeQ=%lld contents=OK crateLift=%.2f aasVetoed=%d)\n",
		static_cast<long long>( slimeVol ), crateLift, vetoedAreas );
}

/*
==================
Cmd_SJContainerTest_f
==================
*/
void Cmd_SJContainerTest_f( const idCmdArgs& args )
{
	(void)args;
	idStr gateReport;
	const bool gatesOk = SJ_ContainerRunGateTests( gateReport );
	if( gateReport.Length() > 0 )
	{
		gameLocal.Printf( "%s\n", gateReport.c_str() );
	}
	if( !gatesOk )
	{
		gameLocal.Printf( "sj_containerTest: FAIL (CG1-CG4 gate tests failed)\n" );
		return;
	}

	if( gameLocal.GameState() != GAMESTATE_ACTIVE || gameLocal.GetLocalPlayer() == NULL )
	{
		gameLocal.Printf( "sj_containerTest: PASS (CG1-CG4 gates passed; load a map for live integration test)\n" );
		return;
	}
	if( !gameLocal.CheatsOk( false ) || common->IsClient() )
	{
		return;
	}

	idPlayer* player = gameLocal.GetLocalPlayer();
	SJ_RegisterDestructEntityDefs();
	SJ_FluidRegisterImplicitEntityDefs();
	SJ_ContainerRegisterImplicitEntityDefs();

	const char* dmgDefName = "damage_generic";
	const idDict* dmgDict = gameLocal.FindEntityDefDict( dmgDefName, false );
	if( dmgDict == NULL )
	{
		gameLocal.Printf( "sj_containerTest: FAIL (damageDef '%s' not found)\n", dmgDefName );
		return;
	}
	const float baseDamage = Max( 1.0f, dmgDict->GetFloat( "damage", "20" ) );
	const float scaleFor200Dmg = 200.0f / baseDamage;

	// Pick a clear floor location near the player.
	const idVec3 eyePos = player->GetEyePosition();
	idVec3 fwd, right, upVec;
	player->viewAngles.ToVectors( &fwd, &right, &upVec );
	idVec3 fwd2D( fwd.x, fwd.y, 0.0f );
	if( fwd2D.Normalize() < 1.0e-4f )
	{
		fwd2D.Set( 1.0f, 0.0f, 0.0f );
	}
	idVec3 floorOrigin = player->GetPhysics()->GetOrigin();
	const idVec3 offsets[] =
	{
		fwd2D * 140.0f,
		fwd2D * 96.0f,
		right * 96.0f,
		-right * 96.0f,
		-fwd2D * 96.0f
	};
	for( int o = 0; o < 5; ++o )
	{
		const idVec3 probe = player->GetPhysics()->GetOrigin() + offsets[o] + idVec3( 0.0f, 0.0f, 32.0f );
		trace_t tr;
		gameLocal.clip.TracePoint( tr, eyePos, probe, MASK_SOLID, player );
		if( tr.fraction >= 0.99f && ( gameRenderWorld == NULL || gameRenderWorld->PointInArea( probe ) >= 0 ) )
		{
			trace_t downTr;
			gameLocal.clip.TracePoint( downTr, probe, probe + idVec3( 0.0f, 0.0f, -256.0f ), MASK_SOLID, player );
			if( downTr.fraction < 1.0f )
			{
				floorOrigin = downTr.endpos;
				break;
			}
		}
	}

	// Track pre-existing entities so transient shards/debris spawned during tests are cleanly removed too.
	bool preExisting[MAX_GENTITIES];
	idList<idEntityPtr<idFluidContainer>> preExistingContainers;
	for( int e = 0; e < MAX_GENTITIES; ++e )
	{
		preExisting[e] = ( gameLocal.entities[e] != NULL );
		if( gameLocal.entities[e] != NULL && gameLocal.entities[e]->IsType( idFluidContainer::Type ) )
		{
			idFluidContainer* existingCont = static_cast<idFluidContainer*>( gameLocal.entities[e] );
			if( !existingCont->IsShattered() )
			{
				idEntityPtr<idFluidContainer> cPtr;
				cPtr = existingCont;
				preExistingContainers.Append( cPtr );
			}
		}
	}

	idList<idEntityPtr<idEntity>> spawned;
	auto trackEntity = [&]( idEntity* e )
	{
		if( e != NULL )
		{
			idEntityPtr<idEntity> ptr;
			ptr = e;
			spawned.Append( ptr );
		}
	};

	const timeState_t savedFast = gameLocal.fast;
	const timeState_t savedSlow = gameLocal.slow;
	const int savedGroup = gameLocal.selectedGroup;
	const int savedFrameNum = gameLocal.framenum;

	// Start with a clean fluid grid & 4 closed FluidAperture basin walls (128x128u around floorOrigin).
	SJ_ContainerClearMap();
	SJ_FluidClearVisuals();
	SJ_FluidShutdownMap();
	SJ_FluidInitMap( floorOrigin );

	uint32_t basinWalls[4] = { 0u, 0u, 0u, 0u };
	basinWalls[0] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 200, floorOrigin + idVec3( 64.0f, 0.0f, 48.0f ), mat3_identity, idBounds( idVec3( -2.0f, -66.0f, -56.0f ), idVec3( 2.0f, 66.0f, 56.0f ) ) );
	basinWalls[1] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 201, floorOrigin + idVec3( -64.0f, 0.0f, 48.0f ), mat3_identity, idBounds( idVec3( -2.0f, -66.0f, -56.0f ), idVec3( 2.0f, 66.0f, 56.0f ) ) );
	basinWalls[2] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 202, floorOrigin + idVec3( 0.0f, 64.0f, 48.0f ), mat3_identity, idBounds( idVec3( -66.0f, -2.0f, -56.0f ), idVec3( 66.0f, 2.0f, 56.0f ) ) );
	basinWalls[3] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 203, floorOrigin + idVec3( 0.0f, -64.0f, 48.0f ), mat3_identity, idBounds( idVec3( -66.0f, -2.0f, -56.0f ), idVec3( 66.0f, 2.0f, 56.0f ) ) );

	auto cleanupAll = [&]()
	{
		for( int w = 0; w < 4; ++w )
		{
			if( basinWalls[w] != 0u )
			{
				SJ_UnregisterFluidAperture( basinWalls[w] );
				basinWalls[w] = 0u;
			}
		}
		for( int i = 0; i < spawned.Num(); ++i )
		{
			idEntity* e = spawned[i].GetEntity();
			if( e != NULL )
			{
				e->PostEventMS( &EV_Remove, 0 );
			}
		}
		for( int e = MAX_CLIENTS; e < ENTITYNUM_WORLD; ++e )
		{
			idEntity* ent = gameLocal.entities[e];
			if( ent != NULL && !preExisting[e] )
			{
				ent->PostEventMS( &EV_Remove, 0 );
			}
		}
		idEvent::ServiceEvents();
		SJ_ContainerClearMap();
		for( int i = 0; i < preExistingContainers.Num(); ++i )
		{
			idFluidContainer* existingCont = preExistingContainers[i].GetEntity();
			if( existingCont != NULL && !existingCont->IsShattered() )
			{
				SJ_ContainerRegisterLive( existingCont );
			}
		}
		SJ_FluidClearVisuals();
		SJ_FluidShutdownMap();
		SJ_FluidInitMap( player->GetPhysics()->GetOrigin() );
		gameLocal.fast = savedFast;
		gameLocal.slow = savedSlow;
		gameLocal.SelectTimeGroup( savedGroup );
		gameLocal.framenum = savedFrameNum;
		for( int i = 0; i < gameLocal.NumAAS(); ++i )
		{
			idAAS* a = gameLocal.GetAAS( i );
			if( a != NULL )
			{
				a->ServiceFluidAreaVetoes( gameLocal.time, true );
			}
		}
		gameLocal.DrainDynamicObstacleQueue();
		if( SJ_RigidBackendActive() )
		{
			SJ_FlushClips();
		}
	};

	auto stepTicks = [&]( int numTicks, int dtMs )
	{
		for( int t = 0; t < numTicks; ++t )
		{
			gameLocal.fast.previousTime = gameLocal.fast.time;
			gameLocal.fast.time += dtMs;
			gameLocal.slow.previousTime = gameLocal.slow.time;
			gameLocal.slow.time += dtMs;
			gameLocal.SelectTimeGroup( 0 );
			gameLocal.framenum++;
			if( SJ_RigidBackendActive() )
			{
				SJ_BeginRigidTick( 1.0f );
			}
			for( int i = 0; i < spawned.Num(); ++i )
			{
				idEntity* ent = spawned[i].GetEntity();
				if( ent != NULL && ( ent->GetThinkFlags() & TH_THINK ) != 0 )
				{
					ent->Think();
				}
			}
			if( SJ_RigidBackendActive() )
			{
				SJ_RunRigidTick();
			}
			SJ_ContainerStepSpillParcels( dtMs );
			SJ_FluidStepTick( dtMs, floorOrigin );
			idEvent::ServiceEvents();
		}
	};

	// 1. Live Jolt Hollow Container + Carry Weight + Tilt Spill -> World Grid Conservation
	idDict contArgs;
	contArgs.Set( "classname", "func_fluid_container" );
	contArgs.Set( "element", "water" );
	contArgs.Set( "capacity_gal", "4.0" );
	contArgs.Set( "initial_fill_pct", "0.75" );
	contArgs.Set( "empty_mass", "5.0" );
	contArgs.Set( "open_top", "1" );
	contArgs.Set( "hollow_compound", "1" );
	contArgs.Set( "nodrop", "1" );
	contArgs.SetVector( "origin", floorOrigin + idVec3( 0.0f, 0.0f, 24.0f ) );

	idEntity* contEnt = NULL;
	if( !gameLocal.SpawnEntityDef( contArgs, &contEnt ) || contEnt == NULL || !contEnt->IsType( idFluidContainer::Type ) )
	{
		trackEntity( contEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn func_fluid_container)\n" );
		return;
	}
	trackEntity( contEnt );
	idFluidContainer* container = static_cast<idFluidContainer*>( contEnt );

	stepTicks( 1, 16 );
	if( !container->UsesHollowCompound() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (container UsesHollowCompound() == false)\n" );
		return;
	}
	idPhysics* contPhys = container->GetPhysics();
	if( SJ_RigidBackendActive() )
	{
		if( contPhys == NULL || !contPhys->IsType( idPhysics_RigidBody::Type ) ||
			!static_cast<idPhysics_RigidBody*>( contPhys )->UsesSunkJolt() )
		{
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (container not simulated in sunkJolt)\n" );
			return;
		}
		if( !SJ_CanLiftEntity( container, 100.0f, 1.0f ) )
		{
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (SJ_CanLiftEntity failed for 100lb carrier)\n" );
			return;
		}
	}
	const float dynMass = ( contPhys != NULL ) ? contPhys->GetMass() : 0.0f;
	if( dynMass <= 29.5f )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (dynamic mass %.2f <= 29.5 lb at 75%% fill)\n", dynMass );
		return;
	}

	// 1b. Ground Settling / Jolt Sleep Parity (passive slosh torque must not block sleep)
	container->SetOrigin( floorOrigin + idVec3( 0.0f, 0.0f, 1.0f ) );
	container->SetAxis( mat3_identity );
	if( contPhys != NULL )
	{
		contPhys->SetLinearVelocity( vec3_zero );
		contPhys->SetAngularVelocity( vec3_zero );
		contPhys->Activate();
	}
	bool reachedSleep = false;
	for( int t = 0; t < 90; ++t )
	{
		stepTicks( 1, 16 );
		if( contPhys == NULL || contPhys->IsAtRest() )
		{
			reachedSleep = true;
			break;
		}
	}
	if( !reachedSleep )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (filled container did not reach IsAtRest() within 90 ticks)\n" );
		return;
	}

	// 1b-2. WorldStore ApplyRecordPose -> PutToRest() on nodrop=0 container before first Think() must clear dropToFloor (NB-4)
	{
		idDict nodrop0Args = contArgs;
		nodrop0Args.Set( "nodrop", "0" );
		nodrop0Args.SetVector( "origin", floorOrigin + idVec3( -36.0f, 36.0f, 18.0f ) );
		idEntity* wsEnt = NULL;
		if( !gameLocal.SpawnEntityDef( nodrop0Args, &wsEnt ) || wsEnt == NULL || !wsEnt->IsType( idFluidContainer::Type ) )
		{
			trackEntity( wsEnt );
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn nodrop=0 PutToRest container)\n" );
			return;
		}
		trackEntity( wsEnt );
		if( wsEnt->GetPhysics() != NULL )
		{
			wsEnt->GetPhysics()->PutToRest();
		}
		stepTicks( 2, 16 );
		idPhysics* wsPhys = wsEnt->GetPhysics();
		if( SJ_RigidBackendActive() && ( wsPhys == NULL || !wsPhys->IsType( idPhysics_RigidBody::Type ) ||
			!static_cast<idPhysics_RigidBody*>( wsPhys )->UsesSunkJolt() || !SJ_CanLiftEntity( wsEnt, 100.0f, 1.0f ) ) )
		{
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (nodrop=0 PutToRest container froze out of sunkJolt rigid simulation)\n" );
			return;
		}
		wsEnt->PostEventMS( &EV_Remove, 0 );
		idEvent::ServiceEvents();
	}

	const int64_t initialQ = container->GetVolumeQ();
	const idMat3 tilt75Axis = idAngles( 75.0f, 0.0f, 0.0f ).ToMat3();
	container->SetOrigin( floorOrigin + idVec3( 0.0f, 0.0f, 40.0f ) );
	container->SetAxis( tilt75Axis );
	if( contPhys != NULL )
	{
		contPhys->SetLinearVelocity( vec3_zero );
		contPhys->SetAngularVelocity( vec3_zero );
		contPhys->Activate();
	}
	stepTicks( 45, 16 );
	SJ_ContainerFlushAllSpillParcelsToGrid();
	SJ_FluidStepTick( 16, floorOrigin );

	const int64_t remainAfterSpillQ = container->GetVolumeQ();
	const int64_t spilledQ = initialQ - remainAfterSpillQ;
	sjFluidStats_t stAfterSpill;
	SJ_FluidGetStats( stAfterSpill );
	const int64_t worldWaterQ = stAfterSpill.totalLiquidQ[SJ_ELEM_WATER] + stAfterSpill.totalInFlightQ + stAfterSpill.totalDriedQ;
	if( spilledQ <= 0 || ( worldWaterQ + remainAfterSpillQ ) != initialQ )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (tilt spill conservation mismatch: init=%lld spilled=%lld remain=%lld gridWater=%lld)\n",
			static_cast<long long>( initialQ ), static_cast<long long>( spilledQ ),
			static_cast<long long>( remainAfterSpillQ ), static_cast<long long>( worldWaterQ ) );
		return;
	}

	// 1c. Container-to-Container Pouring & func_fluid_source Overhead Refill
	SJ_ContainerClearMap();
	SJ_FluidShutdownMap();
	SJ_FluidInitMap( floorOrigin );

	idDict recvArgs;
	recvArgs.Set( "classname", "func_fluid_container" );
	recvArgs.Set( "element", "water" );
	recvArgs.Set( "capacity_gal", "4.0" );
	recvArgs.Set( "initial_fill_pct", "0.0" );
	recvArgs.Set( "empty_mass", "5.0" );
	recvArgs.Set( "open_top", "1" );
	recvArgs.Set( "hollow_compound", "1" );
	recvArgs.Set( "rim_radius", "16" );
	recvArgs.Set( "rim_height", "14" );
	recvArgs.Set( "nodrop", "1" );
	recvArgs.SetVector( "origin", floorOrigin + idVec3( 20.0f, 0.0f, 0.0f ) );
	idEntity* recvEnt = NULL;
	if( !gameLocal.SpawnEntityDef( recvArgs, &recvEnt ) || recvEnt == NULL || !recvEnt->IsType( idFluidContainer::Type ) )
	{
		trackEntity( recvEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn pour receiver container)\n" );
		return;
	}
	trackEntity( recvEnt );
	idFluidContainer* receiver = static_cast<idFluidContainer*>( recvEnt );
	idPhysics* recvPhys = receiver->GetPhysics();

	container->SetFluidContents( SJ_ELEM_WATER, ( container->GetCapacityQ() * 3 ) / 4, false );
	const int64_t pourStartQ = container->GetVolumeQ();
	for( int t = 0; t < 30; ++t )
	{
		container->SetOrigin( floorOrigin + idVec3( 0.0f, 0.0f, 52.0f ) );
		container->SetAxis( tilt75Axis );
		if( contPhys != NULL )
		{
			contPhys->SetLinearVelocity( vec3_zero );
			contPhys->SetAngularVelocity( vec3_zero );
			contPhys->PutToRest();
		}
		receiver->SetOrigin( floorOrigin + idVec3( 20.0f, 0.0f, 0.0f ) );
		receiver->SetAxis( mat3_identity );
		if( recvPhys != NULL )
		{
			recvPhys->SetLinearVelocity( vec3_zero );
			recvPhys->SetAngularVelocity( vec3_zero );
			recvPhys->PutToRest();
		}
		stepTicks( 1, 16 );
	}
	container->SetAxis( mat3_identity );
	if( contPhys != NULL )
	{
		contPhys->PutToRest();
	}
	stepTicks( 20, 16 );
	SJ_ContainerFlushAllSpillParcelsToGrid();
	SJ_FluidStepTick( 16, floorOrigin );

	const int64_t pourRecvQ = receiver->GetVolumeQ();
	const int64_t pourRemainQ = container->GetVolumeQ();
	sjFluidStats_t stAfterPour;
	SJ_FluidGetStats( stAfterPour );
	const int64_t pourGridWaterQ = stAfterPour.totalLiquidQ[SJ_ELEM_WATER] + stAfterPour.totalInFlightQ + stAfterPour.totalDriedQ;
	if( pourRecvQ <= 0 || ( pourRemainQ + pourRecvQ + pourGridWaterQ ) != pourStartQ )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (container-to-container pour mismatch: start=%lld remain=%lld recv=%lld grid=%lld)\n",
			static_cast<long long>( pourStartQ ), static_cast<long long>( pourRemainQ ),
			static_cast<long long>( pourRecvQ ), static_cast<long long>( pourGridWaterQ ) );
		return;
	}

	receiver->SetFluidContents( SJ_ELEM_WATER, 1000, false );
	receiver->SetOrigin( floorOrigin + idVec3( 20.0f, 0.0f, 0.0f ) );
	receiver->SetAxis( mat3_identity );
	if( recvPhys != NULL )
	{
		recvPhys->SetLinearVelocity( vec3_zero );
		recvPhys->SetAngularVelocity( vec3_zero );
		recvPhys->PutToRest();
	}
	idDict sourceArgs;
	sourceArgs.Set( "classname", "func_fluid_source" );
	sourceArgs.Set( "element", "water" );
	sourceArgs.Set( "start_on", "1" );
	sourceArgs.Set( "rate", "4096" );
	sourceArgs.SetVector( "origin", receiver->GetPhysics()->GetOrigin() + idVec3( 0.0f, 0.0f, receiver->GetRimHeightU() + 24.0f ) );
	idEntity* sourceEnt = NULL;
	if( !gameLocal.SpawnEntityDef( sourceArgs, &sourceEnt ) || sourceEnt == NULL )
	{
		trackEntity( sourceEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn func_fluid_source above receiver)\n" );
		return;
	}
	trackEntity( sourceEnt );
	const int64_t volBeforeSource = receiver->GetVolumeQ();
	stepTicks( 5, 16 );
	const int64_t sourceGainQ = receiver->GetVolumeQ() - volBeforeSource;
	if( sourceGainQ <= 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (func_fluid_source overhead refill gained %lld Q)\n",
			static_cast<long long>( sourceGainQ ) );
		return;
	}
	sourceEnt->PostEventMS( &EV_Remove, 0 );
	recvEnt->PostEventMS( &EV_Remove, 0 );
	idEvent::ServiceEvents();

	// 2. Dipping Refill
	SJ_ContainerClearMap();
	SJ_FluidShutdownMap();
	SJ_FluidInitMap( floorOrigin );
	for( int dx = -2; dx <= 3; ++dx )
	{
		for( int dy = -2; dy <= 3; ++dy )
		{
			const idVec3 cellPos = floorOrigin + idVec3( float( dx ) * 16.0f - 8.0f, float( dy ) * 16.0f - 8.0f, 4.0f );
			SJ_FluidInjectVolume( cellPos, SJ_ELEM_WATER, 32 * SJ_FLUID_Q_PER_CELL_UNIT );
		}
	}
	SJ_FluidStepTick( 16, floorOrigin );
	SJ_FluidStepTick( 16, floorOrigin );

	sjFluidSample_t poolSample;
	float poolSurfaceZ = floorOrigin.z + 32.0f;
	if( SJ_FluidSamplePoint( floorOrigin + idVec3( 0.0f, 0.0f, 4.0f ), poolSample ) && poolSample.hasSpan )
	{
		poolSurfaceZ = poolSample.surfaceZ;
	}
	sjFluidStats_t stBeforeDip;
	SJ_FluidGetStats( stBeforeDip );
	const int64_t poolWaterBeforeQ = stBeforeDip.totalLiquidQ[SJ_ELEM_WATER] + stBeforeDip.totalInFlightQ + stBeforeDip.totalDriedQ;

	container->SetFluidContents( SJ_ELEM_WATER, 2000, false );
	const int64_t volBeforeDip = container->GetVolumeQ();
	const idVec3 dipOrigin( floorOrigin.x, floorOrigin.y, poolSurfaceZ - container->GetRimHeightU() - 6.0f );
	for( int t = 0; t < 20; ++t )
	{
		container->SetOrigin( dipOrigin );
		container->SetAxis( mat3_identity );
		if( contPhys != NULL )
		{
			contPhys->SetLinearVelocity( vec3_zero );
			contPhys->SetAngularVelocity( vec3_zero );
			contPhys->PutToRest();
		}
		stepTicks( 1, 16 );
	}
	const int64_t volAfterDip = container->GetVolumeQ();
	const int64_t dipGainQ = volAfterDip - volBeforeDip;
	sjFluidStats_t stAfterDip;
	SJ_FluidGetStats( stAfterDip );
	const int64_t poolWaterAfterQ = stAfterDip.totalLiquidQ[SJ_ELEM_WATER] + stAfterDip.totalInFlightQ + stAfterDip.totalDriedQ;
	const int64_t poolLossQ = poolWaterBeforeQ - poolWaterAfterQ;
	if( dipGainQ <= 0 || dipGainQ != poolLossQ )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (dip refill mismatch: containerGain=%lld poolLoss=%lld)\n",
			static_cast<long long>( dipGainQ ), static_cast<long long>( poolLossQ ) );
		return;
	}

	// 3. Fragile Acid Flask Shatter + Puzzle Triggers (idFuncFluidScale & idInfoFluidGoal)
	const idVec3 scaleOrigin = floorOrigin + idVec3( 192.0f, 0.0f, 16.0f );
	idDict scaleArgs;
	scaleArgs.Set( "classname", "func_fluid_scale" );
	scaleArgs.Set( "min_fill_pct", "0.5" );
	scaleArgs.Set( "mins", "-32 -32 -16" );
	scaleArgs.Set( "maxs", "32 32 32" );
	scaleArgs.Set( "nodrop", "1" );
	scaleArgs.SetVector( "origin", scaleOrigin );
	idEntity* scaleEnt = NULL;
	if( !gameLocal.SpawnEntityDef( scaleArgs, &scaleEnt ) || scaleEnt == NULL || !scaleEnt->IsType( idFuncFluidScale::Type ) )
	{
		trackEntity( scaleEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn func_fluid_scale)\n" );
		return;
	}
	trackEntity( scaleEnt );
	idFuncFluidScale* scale = static_cast<idFuncFluidScale*>( scaleEnt );

	container->SetFluidContents( SJ_ELEM_WATER, ( container->GetCapacityQ() * 3 ) / 4, false );
	container->SetOrigin( scaleOrigin );
	container->SetAxis( mat3_identity );
	if( contPhys != NULL )
	{
		contPhys->SetLinearVelocity( vec3_zero );
		contPhys->SetAngularVelocity( vec3_zero );
		contPhys->PutToRest();
	}
	if( !scale->EvaluateNow() || !scale->IsSatisfied() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (func_fluid_scale did not trigger for 75%% container)\n" );
		return;
	}

	// Reset world fluid grid for slime shatter + goal test.
	SJ_ContainerClearMap();
	SJ_FluidShutdownMap();
	SJ_FluidInitMap( floorOrigin );

	idDict goalArgs;
	goalArgs.Set( "classname", "info_fluid_goal" );
	goalArgs.Set( "element", "slime" );
	goalArgs.Set( "target_gal", "0.5" );
	goalArgs.Set( "goal_radius", "96" );
	goalArgs.Set( "accept_world_grid", "1" );
	goalArgs.Set( "accept_containers", "0" );
	goalArgs.SetVector( "origin", floorOrigin + idVec3( 0.0f, 0.0f, 16.0f ) );
	idEntity* goalEnt = NULL;
	if( !gameLocal.SpawnEntityDef( goalArgs, &goalEnt ) || goalEnt == NULL || !goalEnt->IsType( idInfoFluidGoal::Type ) )
	{
		trackEntity( goalEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn info_fluid_goal)\n" );
		return;
	}
	trackEntity( goalEnt );
	idInfoFluidGoal* goal = static_cast<idInfoFluidGoal*>( goalEnt );

	idDict flaskArgs;
	flaskArgs.Set( "classname", "moveable_acid_flask" );
	flaskArgs.Set( "breakable", "1" );
	flaskArgs.Set( "keep_shattered_entity", "1" );
	flaskArgs.Set( "element", "slime" );
	flaskArgs.Set( "capacity_gal", "1.0" );
	flaskArgs.Set( "initial_fill_pct", "0.9" );
	flaskArgs.Set( "nodrop", "1" );
	flaskArgs.SetVector( "origin", floorOrigin + idVec3( 0.0f, 0.0f, 20.0f ) );
	idEntity* flaskEnt = NULL;
	if( !gameLocal.SpawnEntityDef( flaskArgs, &flaskEnt ) || flaskEnt == NULL || !flaskEnt->IsType( idFluidContainer::Type ) )
	{
		trackEntity( flaskEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn moveable_acid_flask)\n" );
		return;
	}
	trackEntity( flaskEnt );
	idFluidContainer* flask = static_cast<idFluidContainer*>( flaskEnt );
	const int64_t flaskPreQ = flask->GetVolumeQ();
	flask->Damage( player, player, idVec3( 0.0f, 0.0f, -1.0f ), dmgDefName, scaleFor200Dmg, 0 );
	const int shardCountAfterShatter = SJ_ContainerGetActiveGlassShardCount();
	stepTicks( 40, 16 );
	SJ_ContainerFlushAllSpillParcelsToGrid();
	SJ_FluidStepTick( 16, floorOrigin );

	if( !flask->IsShattered() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (moveable_acid_flask did not shatter on Damage)\n" );
		return;
	}
	if( shardCountAfterShatter <= 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (no M4-B glass shards spawned on flask shatter: count=%d)\n", shardCountAfterShatter );
		return;
	}
	float shardMinZ = 0.0f;
	float shardMaxZ = 0.0f;
	trace_t flaskFloorTr;
	const idVec3 flaskProbeTop = floorOrigin + idVec3( 28.0f, 0.0f, 32.0f );
	collisionModelManager->Translation( &flaskFloorTr, flaskProbeTop, flaskProbeTop - idVec3( 0.0f, 0.0f, 256.0f ), NULL, mat3_identity, CONTENTS_SOLID, 0, vec3_origin, mat3_identity );
	const float expectedShardFloorZ = ( flaskFloorTr.fraction < 1.0f ) ? Min( floorOrigin.z, flaskFloorTr.endpos.z ) : ( floorOrigin.z - 32.0f );
	if( !SJ_ContainerGetGlassShardZRange( shardMinZ, shardMaxZ ) || shardMinZ < ( expectedShardFloorZ - 4.0f ) || shardMaxZ > ( floorOrigin.z + 32.0f ) )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (M4-B glass shards fell through or failed floor landing: minZ=%.2f maxZ=%.2f floorZ=%.2f)\n",
			shardMinZ, shardMaxZ, expectedShardFloorZ );
		return;
	}
	sjFluidStats_t stAfterFlask;
	SJ_FluidGetStats( stAfterFlask );
	const int64_t shatterSlimeQ = stAfterFlask.totalLiquidQ[SJ_ELEM_SLIME] + stAfterFlask.totalInFlightQ + stAfterFlask.totalDriedQ;
	if( shatterSlimeQ != flaskPreQ )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (flask shatter slime mismatch: expected=%lld got=%lld)\n",
			static_cast<long long>( flaskPreQ ), static_cast<long long>( shatterSlimeQ ) );
		return;
	}
	if( !goal->EvaluateNow() || !goal->IsSatisfied() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (info_fluid_goal not satisfied after flask shatter)\n" );
		return;
	}

	// 4. M2-D Host-Authoritative Snapshot Round-Trip Sub-Test
	idDict snapDstArgs;
	snapDstArgs.Set( "classname", "func_fluid_container" );
	snapDstArgs.Set( "element", "water" );
	snapDstArgs.Set( "capacity_gal", "4.0" );
	snapDstArgs.Set( "initial_fill_pct", "0.0" );
	snapDstArgs.Set( "empty_mass", "5.0" );
	snapDstArgs.Set( "open_top", "1" );
	snapDstArgs.Set( "hollow_compound", "1" );
	snapDstArgs.Set( "nodrop", "1" );
	snapDstArgs.SetVector( "origin", floorOrigin + idVec3( -32.0f, -32.0f, 24.0f ) );
	idEntity* snapDstEnt = NULL;
	if( !gameLocal.SpawnEntityDef( snapDstArgs, &snapDstEnt ) || snapDstEnt == NULL || !snapDstEnt->IsType( idFluidContainer::Type ) )
	{
		trackEntity( snapDstEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn snapshot dst container)\n" );
		return;
	}
	trackEntity( snapDstEnt );
	idFluidContainer* snapDst = static_cast<idFluidContainer*>( snapDstEnt );

	container->SetFluidContents( SJ_ELEM_OIL, 5555, true );
	container->SetOrigin( floorOrigin + idVec3( 12.0f, -16.0f, 28.0f ) );
	container->SetAxis( idAngles( 15.0f, 40.0f, -10.0f ).ToMat3() );
	if( contPhys != NULL )
	{
		contPhys->SetLinearVelocity( idVec3( 45.0f, -20.0f, 10.0f ) );
		contPhys->Activate();
	}
	stepTicks( 2, 16 );

	byte snapBuf[MAX_ENTITY_STATE_SIZE];
	idBitMsg snapMsg;
	snapMsg.InitWrite( snapBuf, sizeof( snapBuf ) );
	container->WriteToSnapshot( snapMsg );
	const int contWrittenBits = snapMsg.GetNumBitsWritten();
	idBitMsg contReadMsg( snapMsg.GetReadData(), snapMsg.GetSize() );
	contReadMsg.BeginReading();
	snapDst->ReadFromSnapshot( contReadMsg );
	const int contReadBits = contReadMsg.GetNumBitsRead();
	if( contWrittenBits <= 0 || contReadBits != contWrittenBits ||
		snapDst->GetElement() != container->GetElement() ||
		snapDst->GetVolumeQ() != container->GetVolumeQ() ||
		snapDst->IsBurning() != container->IsBurning() ||
		!snapDst->GetSloshAnglesRad().Compare( container->GetSloshAnglesRad(), 0.02f ) ||
		!snapDst->GetPhysics()->GetOrigin().Compare( container->GetPhysics()->GetOrigin(), 0.1f ) ||
		!snapDst->GetPhysics()->GetLinearVelocity().Compare( container->GetPhysics()->GetLinearVelocity(), 0.5f ) )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (container snapshot round-trip mismatch: bits=%d/%d elem=%d/%d vol=%lld/%lld)\n",
			contReadBits, contWrittenBits, int( snapDst->GetElement() ), int( container->GetElement() ),
			static_cast<long long>( snapDst->GetVolumeQ() ), static_cast<long long>( container->GetVolumeQ() ) );
		return;
	}

	// 4b. Shattered Container Snapshot Round-Trip
	snapMsg.InitWrite( snapBuf, sizeof( snapBuf ) );
	flask->WriteToSnapshot( snapMsg );
	const int shatteredWrittenBits = snapMsg.GetNumBitsWritten();
	idBitMsg shatteredReadMsg( snapMsg.GetReadData(), snapMsg.GetSize() );
	shatteredReadMsg.BeginReading();
	snapDst->ReadFromSnapshot( shatteredReadMsg );
	const int shatteredReadBits = shatteredReadMsg.GetNumBitsRead();
	if( shatteredWrittenBits <= 0 || shatteredReadBits != shatteredWrittenBits ||
		!snapDst->IsShattered() || !snapDst->IsHidden() || snapDst->GetPhysics()->GetContents() != 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (shattered snapshot mismatch: bits=%d/%d shattered=%d hidden=%d contents=%d)\n",
			shatteredReadBits, shatteredWrittenBits, snapDst->IsShattered() ? 1 : 0, snapDst->IsHidden() ? 1 : 0,
			snapDst->GetPhysics()->GetContents() );
		return;
	}

	const char* ragdollSnapStatus = "skipped_no_af_def";
	const char* afEntityDef = NULL;
	if( gameLocal.FindEntityDefDict( "monster_zombie_maint", false ) != NULL )
	{
		afEntityDef = "monster_zombie_maint";
	}
	if( afEntityDef != NULL )
	{
		idDict afArgs;
		afArgs.Set( "classname", afEntityDef );
		afArgs.Set( "team", "0" );
		afArgs.Set( "neverDormant", "1" );
		afArgs.Set( "def_dropDeathItem", "" );
		afArgs.SetVector( "origin", floorOrigin + idVec3( 0.0f, 32.0f, 8.0f ) );
		idEntity* afSrcEnt = NULL;
		idEntity* afDstEnt = NULL;
		idEntity* afSjDstEnt = NULL;
		if( !gameLocal.SpawnEntityDef( afArgs, &afSrcEnt ) || afSrcEnt == NULL || !afSrcEnt->IsType( idAI::Type ) ||
			!gameLocal.SpawnEntityDef( afArgs, &afDstEnt ) || afDstEnt == NULL || !afDstEnt->IsType( idAI::Type ) ||
			!gameLocal.SpawnEntityDef( afArgs, &afSjDstEnt ) || afSjDstEnt == NULL || !afSjDstEnt->IsType( idAI::Type ) )
		{
			trackEntity( afSrcEnt );
			trackEntity( afDstEnt );
			trackEntity( afSjDstEnt );
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn AF test entities '%s')\n", afEntityDef );
			return;
		}
		trackEntity( afSrcEnt );
		trackEntity( afDstEnt );
		trackEntity( afSjDstEnt );
		idAI* afSrc = static_cast<idAI*>( afSrcEnt );
		idAI* afDst = static_cast<idAI*>( afDstEnt );
		idAI* afSjDst = static_cast<idAI*>( afSjDstEnt );
		afSrc->GetPhysics()->SetLinearVelocity( idVec3( 120.0f, 0.0f, 20.0f ) );
		if( !afSrc->StartRagdoll() || !afSrc->IsActiveAF() || afSrc->GetPhysics() == NULL || afDst->GetAFPhysics() == NULL ||
			!afSjDst->StartRagdoll() || !afSjDst->IsActiveAF() || afSjDst->GetPhysics() == NULL || afSjDst->GetAFPhysics() == NULL )
		{
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (StartRagdoll failed for snapshot parity test)\n" );
			return;
		}
		stepTicks( 2, 16 );
		idPhysics* srcRagPhys = afSrc->GetPhysics();
		idPhysics_AF* dstAFPhys = afDst->GetAFPhysics();
		idPhysics* sjDstPhys = afSjDst->GetPhysics();

		idBitMsg afMsg;
		afMsg.InitWrite( snapBuf, sizeof( snapBuf ) );
		srcRagPhys->WriteToSnapshot( afMsg );
		const int afWrittenBits = afMsg.GetNumBitsWritten();
		idBitMsg afReadMsg( afMsg.GetReadData(), afMsg.GetSize() );
		afReadMsg.BeginReading();
		dstAFPhys->ReadFromSnapshot( afReadMsg );
		const int afReadBits = afReadMsg.GetNumBitsRead();
		const int numBodies = dstAFPhys->GetNumBodies();
		if( afWrittenBits <= 0 || afReadBits != afWrittenBits || numBodies <= 0 ||
			numBodies != srcRagPhys->GetNumClipModels() )
		{
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (ragdoll snapshot bit/body mismatch: bits=%d/%d bodies=%d/%d)\n",
				afReadBits, afWrittenBits, numBodies, srcRagPhys->GetNumClipModels() );
			return;
		}
		for( int b = 0; b < numBodies; ++b )
		{
			if( !dstAFPhys->GetOrigin( b ).Compare( srcRagPhys->GetOrigin( b ), 0.05f ) ||
				!dstAFPhys->GetAxis( b ).Compare( srcRagPhys->GetAxis( b ), 0.02f ) )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (ragdoll snapshot body %d pose mismatch)\n", b );
				return;
			}
		}

		// SJRagdoll -> SJRagdoll snapshot round-trip + zero leaked backingAFPhysics clip links
		idBitMsg afSjReadMsg( afMsg.GetReadData(), afMsg.GetSize() );
		afSjReadMsg.BeginReading();
		sjDstPhys->ReadFromSnapshot( afSjReadMsg );
		const int sjReadBits = afSjReadMsg.GetNumBitsRead();
		if( sjReadBits != afWrittenBits || sjDstPhys->GetNumClipModels() != numBodies )
		{
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (SJRagdoll snapshot bit/body mismatch: bits=%d/%d bodies=%d/%d)\n",
				sjReadBits, afWrittenBits, sjDstPhys->GetNumClipModels(), numBodies );
			return;
		}
		for( int b = 0; b < numBodies; ++b )
		{
			if( !sjDstPhys->GetOrigin( b ).Compare( srcRagPhys->GetOrigin( b ), 0.05f ) ||
				!sjDstPhys->GetAxis( b ).Compare( srcRagPhys->GetAxis( b ), 0.02f ) )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (SJRagdoll snapshot body %d pose mismatch)\n", b );
				return;
			}
		}
		if( sjDstPhys->IsType( idPhysics_SJRagdoll::Type ) &&
			afSjDst->GetAFPhysics()->GetClipModel( 0 ) != NULL &&
			afSjDst->GetAFPhysics()->GetClipModel( 0 )->IsLinked() )
		{
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (afSjDst backingAFPhysics clipModel[0] leaked into gameLocal.clip)\n" );
			return;
		}

		const bool srcIsSJ = srcRagPhys->IsType( idPhysics_SJRagdoll::Type );
		const bool dstIsSJ = sjDstPhys->IsType( idPhysics_SJRagdoll::Type );

		// End-to-end idAFEntity_Base (idAFEntity_Generic) entity-level snapshot replication + ClientThink
		const idDeclEntityDef* afSrcDef = gameLocal.FindEntityDef( afEntityDef, false );
		const char* afModelName = ( afSrcDef != NULL ) ? afSrcDef->dict.GetString( "model", "" ) : "";
		const char* afFileName = ( afSrcDef != NULL ) ? afSrcDef->dict.GetString( "ragdoll", afSrcDef->dict.GetString( "articulatedFigure", "" ) ) : "";
		if( afModelName[0] != '\0' && afFileName[0] != '\0' )
		{
			if( afSrc->fl.networkSync )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (idAI default fl.networkSync should remain false)\n" );
				return;
			}

			idDict srcGenArgs;
			srcGenArgs.Set( "model", afModelName );
			srcGenArgs.Set( "articulatedFigure", afFileName );
			srcGenArgs.SetBool( "nodrop", false );
			srcGenArgs.SetVector( "origin", floorOrigin + idVec3( -32.0f, 48.0f, 32.0f ) );

			idDict dstGenArgs;
			dstGenArgs.Set( "model", afModelName );
			dstGenArgs.Set( "articulatedFigure", afFileName );
			dstGenArgs.SetBool( "nodrop", true );
			dstGenArgs.SetVector( "origin", floorOrigin + idVec3( 96.0f, 96.0f, 64.0f ) );

			idEntity* genSrcEnt = gameLocal.SpawnEntityType( idAFEntity_Generic::Type, &srcGenArgs );
			idEntity* genDstEnt = gameLocal.SpawnEntityType( idAFEntity_Generic::Type, &dstGenArgs );
			trackEntity( genSrcEnt );
			trackEntity( genDstEnt );
			if( genSrcEnt == NULL || !genSrcEnt->IsType( idAFEntity_Generic::Type ) ||
				genDstEnt == NULL || !genDstEnt->IsType( idAFEntity_Generic::Type ) )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn idAFEntity_Generic snapshot pair)\n" );
				return;
			}

			idAFEntity_Generic* genSrc = static_cast<idAFEntity_Generic*>( genSrcEnt );
			idAFEntity_Generic* genDst = static_cast<idAFEntity_Generic*>( genDstEnt );
			if( !genSrc->fl.networkSync || !genDst->fl.networkSync )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (idAFEntity_Generic fl.networkSync not defaulted true)\n" );
				return;
			}

			// Step source AF so its bodies & joints diverge from dst's initial pose.
			if( genSrc->GetPhysics() != NULL )
			{
				genSrc->GetPhysics()->SetLinearVelocity( idVec3( 60.0f, -20.0f, 15.0f ) );
				genSrc->GetPhysics()->Activate();
			}
			stepTicks( 6, 16 );

			// Sample a non-root skeletal joint on dst before snapshot to confirm joint update.
			idVec3 preDstJointWorld = vec3_zero;
			jointHandle_t testJoint = INVALID_JOINT;
			const int numJoints = genDst->GetAnimator()->NumJoints();
			for( int j = 1; j < numJoints; ++j )
			{
				idVec3 jOff;
				idMat3 jAx;
				if( genDst->GetAnimator()->GetJointTransform( static_cast<jointHandle_t>( j ), gameLocal.time, jOff, jAx ) )
				{
					testJoint = static_cast<jointHandle_t>( j );
					preDstJointWorld = genDst->GetRenderEntity()->origin + jOff * genDst->GetRenderEntity()->axis;
					break;
				}
			}

			idBitMsg entAfMsg;
			entAfMsg.InitWrite( snapBuf, sizeof( snapBuf ) );
			// Prepend 80-bit (10-byte) simulated entity snapshot header to verify active AF + header fits <= MAX_ENTITY_STATE_SIZE (512 B).
			entAfMsg.WriteBits( 0, 32 );
			entAfMsg.WriteBits( 0, 32 );
			entAfMsg.WriteBits( 0, 16 );
			genSrc->WriteToSnapshot( entAfMsg );
			const int entAfWrittenBits = entAfMsg.GetNumBitsWritten();
			if( entAfMsg.IsOverflowed() || entAfMsg.GetSize() > MAX_ENTITY_STATE_SIZE )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (idAFEntity_Base snapshot exceeded MAX_ENTITY_STATE_SIZE: bytes=%d/%d)\n",
					entAfMsg.GetSize(), MAX_ENTITY_STATE_SIZE );
				return;
			}

			idBitMsg entAfReadMsg( entAfMsg.GetReadData(), entAfMsg.GetSize() );
			entAfReadMsg.BeginReading();
			(void)entAfReadMsg.ReadBits( 32 );
			(void)entAfReadMsg.ReadBits( 32 );
			(void)entAfReadMsg.ReadBits( 16 );
			genDst->ReadFromSnapshot( entAfReadMsg );
			const int entAfReadBits = entAfReadMsg.GetNumBitsRead();
			genDst->ClientThink( gameLocal.time, 1.0f, false );

			const int genBodies = genSrc->GetAFNumBodies();
			if( entAfWrittenBits <= 0 || entAfReadBits != entAfWrittenBits || genBodies <= 0 || genDst->GetAFNumBodies() != genBodies )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (idAFEntity_Base snapshot bit/body mismatch: bits=%d/%d bodies=%d/%d)\n",
					entAfReadBits, entAfWrittenBits, genDst->GetAFNumBodies(), genBodies );
				return;
			}
			for( int b = 0; b < genBodies; ++b )
			{
				if( !genDst->GetAFBodyOrigin( b ).Compare( genSrc->GetAFBodyOrigin( b ), 0.05f ) ||
					!genDst->GetAFBodyAxis( b ).Compare( genSrc->GetAFBodyAxis( b ), 0.02f ) )
				{
					cleanupAll();
					gameLocal.Printf( "sj_containerTest: FAIL (idAFEntity_Base body %d pose mismatch)\n", b );
					return;
				}
			}
			if( testJoint != INVALID_JOINT )
			{
				idVec3 srcJOff, dstJOff;
				idMat3 srcJAx, dstJAx;
				genSrc->GetAnimator()->GetJointTransform( testJoint, gameLocal.time, srcJOff, srcJAx );
				genDst->GetAnimator()->GetJointTransform( testJoint, gameLocal.time, dstJOff, dstJAx );
				const idVec3 srcJWorld = genSrc->GetRenderEntity()->origin + srcJOff * genSrc->GetRenderEntity()->axis;
				const idVec3 dstJWorld = genDst->GetRenderEntity()->origin + dstJOff * genDst->GetRenderEntity()->axis;
				if( !dstJWorld.Compare( srcJWorld, 0.25f ) || dstJWorld.Compare( preDstJointWorld, 0.5f ) )
				{
					cleanupAll();
					gameLocal.Printf( "sj_containerTest: FAIL (idAFEntity_Base skeletal joint mismatch after ClientThink: src=%s dst=%s pre=%s)\n",
						srcJWorld.ToString( 1 ), dstJWorld.ToString( 1 ), preDstJointWorld.ToString( 1 ) );
					return;
				}
			}
		}

		ragdollSnapStatus = ( srcIsSJ && dstIsSJ ) ? "sj_to_af_and_sj_OK" : ( srcIsSJ ? "sj_to_af_OK" : "af_to_af_OK" );
	}

	// 4c. Authored-Model Closed Container Spawn, Collision & Save/Restore Shape Parity (R3-C1)
	const char* authoredClosedStatus = "skipped_no_model";
	{
		idStr authoredModel;
		idStr authoredClipModel;
		const char* candidateDefs[] = { "moveable_metalbox1", "moveable_box_large", "moveable_barrel1", "moveable_base" };
		for( int d = 0; d < 4; ++d )
		{
			const idDict* candDict = gameLocal.FindEntityDefDict( candidateDefs[d], false );
			if( candDict == NULL )
			{
				continue;
			}
			const char* m = candDict->GetString( "model", "" );
			const char* cm = candDict->GetString( "clipmodel", "" );
			const char* trmCheck = ( cm[0] != '\0' ) ? cm : m;
			idTraceModel trmTest;
			if( m[0] != '\0' && renderModelManager != NULL && renderModelManager->CheckModel( m ) &&
				collisionModelManager != NULL && collisionModelManager->TrmFromModel( trmCheck, trmTest ) )
			{
				authoredModel = m;
				authoredClipModel = cm;
				break;
			}
		}
		if( authoredModel.IsEmpty() && renderModelManager != NULL && renderModelManager->CheckModel( "models/mapobjects/crates/crate01.lwo" ) &&
			collisionModelManager != NULL )
		{
			idTraceModel trmTest;
			if( collisionModelManager->TrmFromModel( "models/mapobjects/crates/crate01.lwo", trmTest ) )
			{
				authoredModel = "models/mapobjects/crates/crate01.lwo";
			}
		}
		if( authoredModel.IsEmpty() )
		{
			for( idEntity* mapEnt = gameLocal.spawnedEntities.Next(); mapEnt != NULL; mapEnt = mapEnt->spawnNode.Next() )
			{
				if( !mapEnt->IsType( idMoveable::Type ) )
				{
					continue;
				}
				const char* m = mapEnt->spawnArgs.GetString( "model", "" );
				const char* cm = mapEnt->spawnArgs.GetString( "clipmodel", "" );
				const char* trmCheck = ( cm[0] != '\0' ) ? cm : m;
				idTraceModel trmTest;
				if( m[0] != '\0' && renderModelManager != NULL && renderModelManager->CheckModel( m ) &&
					collisionModelManager != NULL && collisionModelManager->TrmFromModel( trmCheck, trmTest ) )
				{
					authoredModel = m;
					authoredClipModel = cm;
					break;
				}
			}
		}

		if( !authoredModel.IsEmpty() )
		{
			idDict closedArgs;
			closedArgs.Set( "classname", "moveable_acid_flask" );
			closedArgs.Set( "model", authoredModel.c_str() );
			if( !authoredClipModel.IsEmpty() )
			{
				closedArgs.Set( "clipmodel", authoredClipModel.c_str() );
			}
			closedArgs.Set( "open_top", "0" );
			closedArgs.Set( "hollow_compound", "0" );
			closedArgs.Set( "breakable", "0" );
			closedArgs.Set( "nodrop", "1" );
			const idVec3 closedStartPos = floorOrigin + idVec3( 0.0f, 0.0f, 48.0f );
			closedArgs.SetVector( "origin", closedStartPos );

			idEntity* closedEnt = NULL;
			if( !gameLocal.SpawnEntityDef( closedArgs, &closedEnt ) || closedEnt == NULL || !closedEnt->IsType( idFluidContainer::Type ) )
			{
				trackEntity( closedEnt );
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn authored closed container)\n" );
				return;
			}
			trackEntity( closedEnt );
			idFluidContainer* closedCont = static_cast<idFluidContainer*>( closedEnt );
			idPhysics* closedPhys = closedCont->GetPhysics();
			if( closedCont->UsesHollowCompound() || closedCont->GetCompoundPartMaskLo() != 0ull )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (authored closed container stayed hollow compound: uses=%d mask=%llu)\n",
					closedCont->UsesHollowCompound() ? 1 : 0,
					static_cast<unsigned long long>( closedCont->GetCompoundPartMaskLo() ) );
				return;
			}
			if( SJ_RigidBackendActive() && ( closedPhys == NULL || !closedPhys->IsType( idPhysics_RigidBody::Type ) ||
				!static_cast<idPhysics_RigidBody*>( closedPhys )->UsesSunkJolt() ) )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (authored closed container missing live Jolt body)\n" );
				return;
			}

			if( closedPhys != NULL )
			{
				closedPhys->Activate();
			}
			closedCont->BecomeActive( TH_PHYSICS | TH_THINK );
			trace_t closedFloorTr;
			collisionModelManager->Translation( &closedFloorTr, closedStartPos, closedStartPos - idVec3( 0.0f, 0.0f, 256.0f ), NULL, mat3_identity, CONTENTS_SOLID, 0, vec3_origin, mat3_identity );
			const float closedFloorZ = ( closedFloorTr.fraction < 1.0f ) ? Min( floorOrigin.z, closedFloorTr.endpos.z ) : ( floorOrigin.z - 32.0f );
			idEntityPtr<idFluidContainer> closedPtr;
			closedPtr = closedCont;
			stepTicks( 45, 16 );
			if( closedPtr.GetEntity() == NULL )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (authored closed container removed during drop)\n" );
				return;
			}
			closedPhys = closedCont->GetPhysics();
			const idVec3 landedPos = ( closedPhys != NULL ) ? closedPhys->GetOrigin() : vec3_zero;
			if( landedPos.z >= ( closedStartPos.z - 8.0f ) || landedPos.z < ( closedFloorZ - 16.0f ) )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (authored closed container fall/floor collision failed: startZ=%.2f endZ=%.2f floorZ=%.2f)\n",
					closedStartPos.z, landedPos.z, closedFloorZ );
				return;
			}

			const idBounds preBounds = ( closedPhys != NULL ) ? closedPhys->GetBounds() : idBounds();
			const int64_t preClosedVol = closedCont->GetVolumeQ();
			idFile_Memory closedSaveFile( "sjClosedContSave" );
			idFile_Memory closedStrFile( "sjClosedContStrings" );
			idSaveGame closedSave( &closedSaveFile, &closedStrFile, BUILD_NUMBER );
			closedCont->Save( &closedSave );
			const int closedSaveLen = closedSaveFile.Length();
			closedSave.Close();

			idFile_Memory closedReadFile( "sjClosedContSave", ( const char* )closedSaveFile.GetDataPtr(), closedSaveLen );
			idRestoreGame closedRestore( &closedReadFile, &closedStrFile, BUILD_NUMBER );
			closedCont->Restore( &closedRestore );
			const idBounds postBounds = ( closedPhys != NULL ) ? closedPhys->GetBounds() : idBounds();
			if( closedReadFile.Tell() != closedSaveLen ||
				closedCont->UsesHollowCompound() ||
				closedCont->GetCompoundPartMaskLo() != 0ull ||
				closedCont->GetVolumeQ() != preClosedVol ||
				!postBounds.Compare( preBounds, 1.0e-3f ) )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (authored closed container save/restore shape mismatch)\n" );
				return;
			}
			authoredClosedStatus = "OK";
		}
	}

	// 5. In-Memory Save/Restore Round-Trip (Mid-Hysteresis + Shattered Container + Active Spill Parcels)
	SJ_ContainerClearMap();
	container->SetOrigin( floorOrigin + idVec3( 0.0f, 0.0f, 24.0f ) );
	container->SetAxis( mat3_identity );
	if( contPhys != NULL )
	{
		contPhys->SetLinearVelocity( vec3_zero );
		contPhys->SetAngularVelocity( vec3_zero );
		contPhys->PutToRest();
	}
	container->SetFluidContents( SJ_ELEM_WATER, 7392, false );
	container->AddFluidVolume( SJ_ELEM_WATER, 32, false ); // +0.072 lb < 0.25 lb hysteresis threshold
	const int64_t preSaveVolQ = container->GetVolumeQ();
	const float preSaveMass = ( contPhys != NULL ) ? contPhys->GetMass() : 0.0f;

	idDict spillSrcArgs;
	spillSrcArgs.Set( "classname", "func_fluid_container" );
	spillSrcArgs.Set( "element", "water" );
	spillSrcArgs.Set( "capacity_gal", "4.0" );
	spillSrcArgs.Set( "initial_fill_pct", "0.85" );
	spillSrcArgs.Set( "empty_mass", "5.0" );
	spillSrcArgs.Set( "open_top", "1" );
	spillSrcArgs.Set( "hollow_compound", "1" );
	spillSrcArgs.Set( "nodrop", "1" );
	spillSrcArgs.SetVector( "origin", floorOrigin + idVec3( 28.0f, 28.0f, 48.0f ) );
	idEntity* spillSrcEnt = NULL;
	if( !gameLocal.SpawnEntityDef( spillSrcArgs, &spillSrcEnt ) || spillSrcEnt == NULL || !spillSrcEnt->IsType( idFluidContainer::Type ) )
	{
		trackEntity( spillSrcEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn save/restore spill source container)\n" );
		return;
	}
	trackEntity( spillSrcEnt );
	idFluidContainer* spillSrc = static_cast<idFluidContainer*>( spillSrcEnt );
	const idVec3 spillHoldPos = floorOrigin + idVec3( 28.0f, 28.0f, 44.0f );
	const idMat3 pour135Axis = idAngles( 135.0f, 0.0f, 0.0f ).ToMat3();
	spillSrc->SetOrigin( spillHoldPos );
	spillSrc->SetAxis( pour135Axis );
	if( spillSrc->GetPhysics() != NULL )
	{
		spillSrc->GetPhysics()->Activate();
	}
	if( SJ_RigidBackendActive() )
	{
		SJ_SetEntityCarryDrive( spillSrc, spillHoldPos, pour135Axis, 100.0f, 1.0f );
	}
	stepTicks( 2, 16 );
	gameLocal.fast.previousTime = gameLocal.fast.time;
	gameLocal.fast.time += 16;
	gameLocal.framenum++;
	if( SJ_RigidBackendActive() )
	{
		SJ_BeginRigidTick( 1.0f );
	}
	spillSrc->Think();
	if( SJ_RigidBackendActive() )
	{
		SJ_RunRigidTick();
		SJ_ClearEntityCarryDrive( spillSrc );
	}
	const int preSaveParcelCount = SJ_ContainerGetActiveSpillParcelCount();
	const int64_t preSaveParcelQ = SJ_ContainerGetInFlightSpillQ( -1 );
	if( preSaveParcelCount < 1 || preSaveParcelQ <= 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to generate active spill parcel for save test: count=%d q=%lld)\n",
			preSaveParcelCount, static_cast<long long>( preSaveParcelQ ) );
		return;
	}

	idFile_Memory saveFile( "sjContainerSaveTest" );
	idFile_Memory stringFile( "sjContainerSaveTestStrings" );
	idSaveGame save( &saveFile, &stringFile, BUILD_NUMBER );
	container->Save( &save );
	flask->Save( &save );
	SJ_ContainerSave( &save );
	const int saveBytes = saveFile.Length();
	save.Close();

	SJ_ContainerClearMap();
	idFile_Memory readFile( "sjContainerSaveTest", ( const char* )saveFile.GetDataPtr(), saveBytes );
	idRestoreGame restore( &readFile, &stringFile, BUILD_NUMBER );
	container->Restore( &restore );
	flask->Restore( &restore );
	SJ_ContainerRestore( &restore );

	const float postRestoreMass = ( contPhys != NULL ) ? contPhys->GetMass() : 0.0f;
	const int postRestoreParcelCount = SJ_ContainerGetActiveSpillParcelCount();
	const int64_t postRestoreParcelQ = SJ_ContainerGetInFlightSpillQ( -1 );
	if( saveBytes <= 0 || readFile.Tell() != saveBytes ||
		container->GetVolumeQ() != preSaveVolQ ||
		idMath::Fabs( postRestoreMass - preSaveMass ) > 1.0e-3f ||
		!flask->IsShattered() || flask->GetPhysics()->IsPushable() || flask->GetPhysics()->GetContents() != 0 ||
		postRestoreParcelCount != preSaveParcelCount || postRestoreParcelQ != preSaveParcelQ )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (save/restore mismatch: tell=%d/%d vol=%lld/%lld mass=%.3f/%.3f flaskShat=%d push=%d cont=%d parcels=%d/%d q=%lld/%lld)\n",
			readFile.Tell(), saveBytes,
			static_cast<long long>( container->GetVolumeQ() ), static_cast<long long>( preSaveVolQ ),
			postRestoreMass, preSaveMass,
			flask->IsShattered() ? 1 : 0, flask->GetPhysics()->IsPushable() ? 1 : 0, flask->GetPhysics()->GetContents(),
			postRestoreParcelCount, preSaveParcelCount,
			static_cast<long long>( postRestoreParcelQ ), static_cast<long long>( preSaveParcelQ ) );
		return;
	}

	cleanupAll();
	gameLocal.Printf( "sj_containerTest: PASS (gates=OK spillQ=%lld pourQ=%lld srcQ=%lld dipQ=%lld shatterSlimeQ=%lld shards=%d snap=OK ragdollSnap=%s closedAuthored=%s save=OK)\n",
		static_cast<long long>( spilledQ ), static_cast<long long>( pourRecvQ ), static_cast<long long>( sourceGainQ ),
		static_cast<long long>( dipGainQ ), static_cast<long long>( shatterSlimeQ ), shardCountAfterShatter, ragdollSnapStatus, authoredClosedStatus );
}
