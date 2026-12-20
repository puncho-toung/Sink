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

#include "../tools/imgui/afeditor/AfEditor.h"
#if defined( USE_SOUND_MIXER )
#include "../tools/imgui/soundeditor/SoundEditor.h"	// puncho - DLE2b (R-DLE-2): the in-game sound editor session
#endif
#include "StreamTrace.h"	//puncho - stream-trace (P1-A1c)

/*
==================
Cmd_ListCollisionModels_f
==================
*/
void Cmd_ListCollisionModels_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	collisionModelManager->ListModels();
}

/*
==================
Cmd_CollisionModelInfo_f
==================
*/
void Cmd_CollisionModelInfo_f( const idCmdArgs& args )
{
	const char* value;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: collisionModelInfo <modelNum>\n"
						  "use 'all' instead of the model number for accumulated info\n" );
		return;
	}

	value = args.Argv( 1 );
	if( !idStr::Icmp( value, "all" ) )
	{
		collisionModelManager->ModelInfo( -1 );
	}
	else
	{
		collisionModelManager->ModelInfo( atoi( value ) );
	}
}

/*
==================
Cmd_ReloadAnims_f
==================
*/
void Cmd_ReloadAnims_f( const idCmdArgs& args )
{
	// don't allow reloading anims when cheats are disabled,
	// but if we're not in the game, it's ok
	if( gameLocal.GetLocalPlayer() && !gameLocal.CheatsOk( false ) )
	{
		return;
	}

	animationLib.ReloadAnims();
}

/*
==================
Cmd_ListAnims_f
==================
*/
void Cmd_ListAnims_f( const idCmdArgs& args )
{
	idEntity* 		ent;
	int				num;
	size_t			size;
	size_t			alloced;
	idAnimator* 	animator;
	const char* 	classname;
	const idDict* 	dict;
	int				i;

	if( args.Argc() > 1 )
	{
		idAnimator animator;

		classname = args.Argv( 1 );

		dict = gameLocal.FindEntityDefDict( classname, false );
		if( !dict )
		{
			gameLocal.Printf( "Entitydef '%s' not found\n", classname );
			return;
		}
		animator.SetModel( dict->GetString( "model" ) );

		gameLocal.Printf( "----------------\n" );
		num = animator.NumAnims();
		for( i = 0; i < num; i++ )
		{
			gameLocal.Printf( "%s\n", animator.AnimFullName( i ) );
		}
		gameLocal.Printf( "%d anims\n", num );
	}
	else
	{
		animationLib.ListAnims();

		size = 0;
		num = 0;
		for( ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
		{
			animator = ent->GetAnimator();
			if( animator )
			{
				alloced = animator->Allocated();
				size += alloced;
				num++;
			}
		}

		gameLocal.Printf( "%d memory used in %d entity animators\n", size, num );
	}
}

/*
==================
Cmd_AASStats_f
==================
*/
void Cmd_AASStats_f( const idCmdArgs& args )
{
	int aasNum;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	aasNum = aas_test.GetInteger();
	idAAS* aas = gameLocal.GetAAS( aasNum );
	if( !aas )
	{
		gameLocal.Printf( "No aas #%d loaded\n", aasNum );
	}
	else
	{
		aas->Stats();
	}
}

//puncho start - R2 widening: a route written out hop by hop (plans/single-map/R2-aas-widening.md, package R2.1)
/*
==================
Cmd_AASRoute_f

  aasRoute <from area> <to area> [travel flags]

  Asks the AAS file that aas_test selects for a route one area at a time, as a monster does: the first ask
  from the area's centre, every later one from the point where the route entered the area. Prints every hop:
  the area left, the position of the reachability taken among those leaving that area
  (idReachability::number, the routing cache's selector), the area entered and the travel time the ask gave.
  The travel flags are a number; the default is walking, TFL_WALK | TFL_AIR. An area without floor faces,
  open air for one, has its "centre" near the world origin (AreaReachableGoal); asked from there at every
  hop the stock routing can send the route round two areas for ever.
==================
*/
void Cmd_AASRoute_f( const idCmdArgs& args )
{
	const int maxHops = 4096;
	const int numRecent = 32;
	int aasNum, areaNum, goalAreaNum, travelFlags, travelTime, firstTime, hops, maxNumber, i;
	uint32 recent[numRecent];	// the reachabilities taken last: taking one of them again is a loop
	uint32 reachId = AAS_REACH_NONE;
	aasReachInfo_t reachInfo;
	idVec3 prevReachEnd = vec3_origin;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() < 3 )
	{
		gameLocal.Printf( "usage: aasRoute <from area> <to area> [travel flags]\n" );
		return;
	}

	aasNum = aas_test.GetInteger();
	idAAS* aas = gameLocal.GetAAS( aasNum );
	if( !aas )
	{
		gameLocal.Printf( "No aas #%d loaded\n", aasNum );
		return;
	}

	areaNum = atoi( args.Argv( 1 ) );
	goalAreaNum = atoi( args.Argv( 2 ) );
	travelFlags = ( args.Argc() > 3 ) ? atoi( args.Argv( 3 ) ) : ( TFL_WALK | TFL_AIR );

	// the first ask is from no point at all: RouteToGoalAreaId checks both numbers against the file, and only
	// after it has answered is an area's centre read
	travelTime = 0;
	reachId = AAS_REACH_NONE;
	if( areaNum == goalAreaNum || !aas->RouteToGoalAreaId( areaNum, vec3_origin, goalAreaNum, travelFlags, travelTime, reachId ) || reachId == AAS_REACH_NONE )
	{
		gameLocal.Printf( "aasRoute: no route from area %d to area %d with travel flags %d\n", areaNum, goalAreaNum, travelFlags );
		return;
	}

	firstTime = 0;
	maxNumber = 0;
	for( i = 0; i < numRecent; i++ )
	{
		recent[i] = AAS_REACH_NONE;
	}
	for( hops = 0; hops < maxHops && areaNum != goalAreaNum; hops++ )
	{
		// hop 0 from the area's centre; every later hop from where the route entered the area (prevReachEnd is
		// the end of the reachability taken on the hop before)
		const idVec3 askFrom = ( hops == 0 ) ? aas->AreaCenter( areaNum ) : prevReachEnd;
		if( !aas->RouteToGoalAreaId( areaNum, askFrom, goalAreaNum, travelFlags, travelTime, reachId ) || reachId == AAS_REACH_NONE || !aas->GetReachabilityInfo( reachId, reachInfo ) )
		{
			gameLocal.Printf( "aasRoute: no route from area %d after %d hops\n", areaNum, hops );
			return;
		}
		if( hops == 0 )
		{
			firstTime = travelTime;
		}
		if( ( int )reachInfo.number > maxNumber )
		{
			maxNumber = ( int )reachInfo.number;
		}
		gameLocal.Printf( "aasRoute: hop %d: area %d, reachability %d of the area, travel type %d, to area %d, time %d\n", hops, areaNum, ( int )reachInfo.number, reachInfo.travelType, reachInfo.toAreaNum, travelTime );

		// every ask after the first is made from the end of the reachability taken before it, so what follows a
		// reachability is always the same: a route that takes one a second time goes round for ever (seen with the
		// stock routing on a 40,316-area map) and is not followed to maxHops. Coming back into an area by another
		// reachability is no loop
		for( i = 0; i < numRecent; i++ )
		{
			if( recent[i] == reachId )
			{
				break;
			}
		}
		if( i < numRecent )
		{
			gameLocal.Printf( "aasRoute: a loop: the reachability from area %d to area %d is taken a second time, stopped after %d hops\n", areaNum, reachInfo.toAreaNum, hops + 1 );
			return;
		}
		recent[hops % numRecent] = reachId;
		prevReachEnd = reachInfo.end;
		areaNum = reachInfo.toAreaNum;
	}

	if( areaNum == goalAreaNum )
	{
		gameLocal.Printf( "aasRoute: arrived at area %d after %d hops, time %d at the first ask, highest reachability position %d\n", goalAreaNum, hops, firstTime, maxNumber );
	}
	else
	{
		gameLocal.Printf( "aasRoute: not arrived after %d hops, at area %d\n", hops, areaNum );
	}
}
//puncho end - R2 widening

//puncho start - Phase 2C 2C-8 WP8.1: aasPick (plans/map-graph/phase2c/stages/2C-8/00-PLAN.md, SC8.1)
/*
==================
AASPickSteps

  the steps of idAASFileLocal::PointReachableAreaNum (aas/AASFile_sample.cpp) as written there, through idAAS's calls, naming
  the step that answered: DIRECT (the point's own area), UP (the trace up out of solid; it reads area 0's flags, as the stock
  line does, so it never answers on a compiled file), DOWN (the trace down), BOX<i> (the i-th of the twelve growing boxes) or
  NONE. aasPick checks that its answer is the real call's
==================
*/
static int AASPickSteps( const idAAS* aas, const idVec3& origin, const idBounds& searchBounds, const int areaFlags, const char*& branch, int& boxNum )
{
	const int excludeTravelFlags = TFL_INVALID;	// idAASLocal::PointReachableAreaNum's
	int areaList[32], areaNum;
	idVec3 start, end, pointList[32];
	aasTrace_t trace;

	start = origin;
	trace.areas = areaList;
	trace.points = pointList;
	trace.maxAreas = sizeof( areaList ) / sizeof( int );
	trace.getOutOfSolid = true;
	boxNum = 0;

	areaNum = aas->PointAreaNum( start );
	if( areaNum )
	{
		if( ( aas->AreaFlags( areaNum ) & areaFlags ) && ( ( aas->AreaTravelFlags( areaNum ) & excludeTravelFlags ) == 0 ) )
		{
			branch = "DIRECT";
			return areaNum;
		}
	}
	else
	{
		end = start;
		end[2] += 32.0f;
		aas->Trace( trace, start, end );
		if( trace.numAreas >= 1 )
		{
			if( ( aas->AreaFlags( 0 ) & areaFlags ) && ( ( aas->AreaTravelFlags( 0 ) & excludeTravelFlags ) == 0 ) )
			{
				branch = "UP";
				return areaList[0];
			}
			start = pointList[0];
			start[2] += 1.0f;
		}
	}

	end = start;
	end[2] -= 32.0f;
	aas->Trace( trace, start, end );
	if( trace.lastAreaNum )
	{
		if( ( aas->AreaFlags( trace.lastAreaNum ) & areaFlags ) && ( ( aas->AreaTravelFlags( trace.lastAreaNum ) & excludeTravelFlags ) == 0 ) )
		{
			branch = "DOWN";
			return trace.lastAreaNum;
		}
	}

	for( int i = 1; i <= 12; i++ )
	{
		const float frac = i * ( 1.0f / 12.0f );
		idBounds bounds;
		bounds[0] = origin + searchBounds[0] * frac;
		bounds[1] = origin + searchBounds[1] * frac;
		areaNum = aas->BoundsReachableAreaNum( bounds, areaFlags );
		if( areaNum && ( aas->AreaFlags( areaNum ) & areaFlags ) && ( ( aas->AreaTravelFlags( areaNum ) & excludeTravelFlags ) == 0 ) )
		{
			branch = "BOX";
			boxNum = i;
			return areaNum;
		}
	}
	branch = "NONE";
	return 0;
}

/*
==================
Cmd_AASPick_f

  aasPick <AAS name or number> <in.csv> <out.csv>

  For each row id,x,y,z,bminx,bminy,bminz,bmaxx,bmaxy,bmaxz,flags of in.csv (a header line starting with "id" is skipped):
  the AAS's own PointReachableAreaNum( point, bounds, flags ) and PushPointIntoAreaNum of the point into the answer, written
  as id,area,branch,qx,qy,qz (floats %.9g) to out.csv in the save path. The branch comes from AASPickSteps; a row where it
  does not give the real call's area ends the command with that row's id. The offline replica of the 2C-8 kit
  (kit/aasfloors, `aasfloors pick --points`) must give the same rows (gate G8.1). A cheat; nothing runs per tic
==================
*/
void Cmd_AASPick_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk() )
	{
		return;
	}
	if( args.Argc() != 4 )
	{
		gameLocal.Printf( "usage: aasPick <AAS name or number> <in.csv> <out.csv>\n" );
		return;
	}
	const char* which = args.Argv( 1 );
	idAAS* aas = ( which[0] >= '0' && which[0] <= '9' ) ? gameLocal.GetAAS( atoi( which ) ) : gameLocal.GetAAS( which );
	if( !aas )
	{
		gameLocal.Printf( "aasPick: no AAS %s loaded\n", which );
		return;
	}
	void* buffer = NULL;
	const int length = fileSystem->ReadFile( args.Argv( 2 ), &buffer );
	if( length < 0 || !buffer )
	{
		gameLocal.Printf( "aasPick: cannot read %s\n", args.Argv( 2 ) );
		return;
	}
	idFile* out = fileSystem->OpenFileWrite( args.Argv( 3 ) );
	if( !out )
	{
		fileSystem->FreeFile( buffer );
		gameLocal.Printf( "aasPick: cannot write %s\n", args.Argv( 3 ) );
		return;
	}
	out->Printf( "id,area,branch,qx,qy,qz\n" );
	const char* text = static_cast<const char*>( buffer );
	int rows = 0, mismatch = 0;
	idStr line, mismatchId;
	for( int at = 0; at < length && !mismatch; )
	{
		int end = at;
		while( end < length && text[end] != '\n' )
		{
			end++;
		}
		line.Clear();
		line.Append( text + at, end - at );
		at = end + 1;
		line.StripTrailing( '\r' );
		if( line.IsEmpty() || line.Icmpn( "id", 2 ) == 0 )
		{
			continue;
		}
		// id, then ten numbers: the point, the bounds, the flags
		const int comma = line.Find( ',' );
		if( comma <= 0 )
		{
			continue;
		}
		const idStr id = line.Left( comma );
		float v[9];
		int flags = 0;
		const char* p = line.c_str() + comma + 1;
		char* stop = NULL;
		bool ok = true;
		for( int k = 0; k < 9 && ok; k++ )
		{
			v[k] = strtof( p, &stop );
			ok = ( stop != p && *stop == ',' );
			p = stop + 1;
		}
		if( ok )
		{
			flags = strtol( p, &stop, 10 );
			ok = ( stop != p );
		}
		if( !ok )
		{
			gameLocal.Printf( "aasPick: row %s does not have eleven fields\n", id.c_str() );
			continue;
		}
		const idVec3 origin( v[0], v[1], v[2] );
		const idBounds bounds( idVec3( v[3], v[4], v[5] ), idVec3( v[6], v[7], v[8] ) );
		const char* branch = "NONE";
		int boxNum = 0;
		const int stepsArea = AASPickSteps( aas, origin, bounds, flags, branch, boxNum );
		const int area = aas->PointReachableAreaNum( origin, bounds, flags );
		if( area != stepsArea )
		{
			mismatch = 1;
			mismatchId = id;
			break;
		}
		idVec3 q = origin;
		if( area )
		{
			aas->PushPointIntoAreaNum( area, q );
		}
		if( boxNum )
		{
			out->Printf( "%s,%d,BOX%d,%.9g,%.9g,%.9g\n", id.c_str(), area, boxNum, q.x, q.y, q.z );
		}
		else
		{
			out->Printf( "%s,%d,%s,%.9g,%.9g,%.9g\n", id.c_str(), area, branch, q.x, q.y, q.z );
		}
		rows++;
	}
	fileSystem->CloseFile( out );
	fileSystem->FreeFile( buffer );
	if( mismatch )
	{
		gameLocal.Printf( "aasPick: ERROR the stock steps and PointReachableAreaNum differ at row %s; stopped after %d rows\n", mismatchId.c_str(), rows );
		return;
	}
	gameLocal.Printf( "aasPick: %d rows written to %s\n", rows, args.Argv( 3 ) );
}
//puncho end - Phase 2C 2C-8 WP8.1

/*
==================
Cmd_TestDamage_f
==================
*/
void Cmd_TestDamage_f( const idCmdArgs& args )
{
	idPlayer* player;
	const char* damageDefName;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() < 2 || args.Argc() > 3 )
	{
		gameLocal.Printf( "usage: testDamage <damageDefName> [angle]\n" );
		return;
	}

	damageDefName = args.Argv( 1 );

	idVec3	dir;
	if( args.Argc() == 3 )
	{
		float angle = atof( args.Argv( 2 ) );

		idMath::SinCos( DEG2RAD( angle ), dir[1], dir[0] );
		dir[2] = 0;
	}
	else
	{
		dir.Zero();
	}

	// give the player full health before and after
	// running the damage
	player->health = player->inventory.maxHealth;
	player->Damage( NULL, NULL, dir, damageDefName, 1.0f, INVALID_JOINT );
	player->health = player->inventory.maxHealth;
}

/*
==================
Cmd_TestBoneFx_f
==================
*/
void Cmd_TestBoneFx_f( const idCmdArgs& args )
{
	idPlayer* player;
	const char* bone, *fx;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() < 3 || args.Argc() > 4 )
	{
		gameLocal.Printf( "usage: testBoneFx <fxName> <boneName>\n" );
		return;
	}

	fx = args.Argv( 1 );
	bone = args.Argv( 2 );

	player->StartFxOnBone( fx, bone );
}

/*
==================
Cmd_TestDamage_f
==================
*/
void Cmd_TestDeath_f( const idCmdArgs& args )
{
	idPlayer* player;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	idVec3 dir;
	idMath::SinCos( DEG2RAD( 45.0f ), dir[1], dir[0] );
	dir[2] = 0;

	g_testDeath.SetBool( 1 );
	player->Damage( NULL, NULL, dir, "damage_triggerhurt_1000", 1.0f, INVALID_JOINT );
	if( args.Argc() >= 2 )
	{
		player->SpawnGibs( dir, "damage_triggerhurt_1000" );
	}

}

/*
==================
Cmd_WeaponSplat_f
==================
*/
void Cmd_WeaponSplat_f( const idCmdArgs& args )
{
	idPlayer* player;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	player->weapon.GetEntity()->BloodSplat( 2.0f );
}

/*
==================
Cmd_SaveSelected_f
==================
*/
void Cmd_SaveSelected_f( const idCmdArgs& args )
{
	int i;
	idPlayer* player = NULL;
	idEntity* s = NULL;
	idMapEntity* mapEnt;
	idMapFile* mapFile = gameLocal.GetLevelMap();
	idDict dict;
	idStr mapName;
	idStr name;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	s = player->dragEntity.GetSelected();
	if( !s )
	{
		gameLocal.Printf( "no entity selected, set g_dragShowSelection 1 to show the current selection\n" );
		return;
	}

	if( args.Argc() > 1 )
	{
		mapName = args.Argv( 1 );
		mapName = "maps/" + mapName;
	}
	else
	{
		mapName = mapFile->GetName();
	}

	// find map file entity
	mapEnt = mapFile->FindEntity( s->name );
	// create new map file entity if there isn't one for this articulated figure
	if( !mapEnt )
	{
		mapEnt = new( TAG_SYSTEM ) idMapEntity();
		mapFile->AddEntity( mapEnt );
		for( i = 0; i < 9999; i++ )
		{
			name = va( "%s_%d", s->GetEntityDefName(), i );
			if( !gameLocal.FindEntity( name ) )
			{
				break;
			}
		}
		s->name = name;
		mapEnt->epairs.Set( "classname", s->GetEntityDefName() );
		mapEnt->epairs.Set( "name", s->name );
	}

	if( s->IsType( idMoveable::Type ) )
	{
		// save the moveable state
		mapEnt->epairs.Set( "origin", s->GetPhysics()->GetOrigin().ToString( 8 ) );
		mapEnt->epairs.Set( "rotation", s->GetPhysics()->GetAxis().ToString( 8 ) );
	}
	else if( s->IsType( idAFEntity_Generic::Type ) || s->IsType( idAFEntity_WithAttachedHead::Type ) )
	{
		// save the articulated figure state
		dict.Clear();
		static_cast<idAFEntity_Base*>( s )->SaveState( dict );
		mapEnt->epairs.Copy( dict );
	}

	// write out the map file
	mapFile->WriteLevelEdits( mapName );	//puncho - MP-A5 (K41a): a patch into the write target, or the map whole
}

/*
==================
Cmd_DeleteSelected_f
==================
*/
void Cmd_DeleteSelected_f( const idCmdArgs& args )
{
	idPlayer* player;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( player )
	{
		player->dragEntity.DeleteSelected();
	}
}

/*
==================
Cmd_SaveMoveables_f
==================
*/
void Cmd_SaveMoveables_f( const idCmdArgs& args )
{
	int e, i;
	idMoveable* m = NULL;
	idMapEntity* mapEnt = NULL;
	idMapFile* mapFile = gameLocal.GetLevelMap();
	idStr mapName;
	idStr name;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	for( e = 0; e < MAX_GENTITIES; e++ )
	{
		m = static_cast<idMoveable*>( gameLocal.entities[ e ] );

		if( !m || !m->IsType( idMoveable::Type ) )
		{
			continue;
		}

		if( m->IsBound() )
		{
			continue;
		}

		if( !m->IsAtRest() )
		{
			break;
		}
	}

	if( e < MAX_GENTITIES )
	{
		gameLocal.Warning( "map not saved because the moveable entity %s is not at rest", gameLocal.entities[ e ]->name.c_str() );
		return;
	}

	if( args.Argc() > 1 )
	{
		mapName = args.Argv( 1 );
		mapName = "maps/" + mapName;
	}
	else
	{
		mapName = mapFile->GetName();
	}

	for( e = 0; e < MAX_GENTITIES; e++ )
	{
		m = static_cast<idMoveable*>( gameLocal.entities[ e ] );

		if( !m || !m->IsType( idMoveable::Type ) )
		{
			continue;
		}

		if( m->IsBound() )
		{
			continue;
		}

		// find map file entity
		mapEnt = mapFile->FindEntity( m->name );
		// create new map file entity if there isn't one for this articulated figure
		if( !mapEnt )
		{
			mapEnt = new( TAG_SYSTEM ) idMapEntity();
			mapFile->AddEntity( mapEnt );
			for( i = 0; i < 9999; i++ )
			{
				name = va( "%s_%d", m->GetEntityDefName(), i );
				if( !gameLocal.FindEntity( name ) )
				{
					break;
				}
			}
			m->name = name;
			mapEnt->epairs.Set( "classname", m->GetEntityDefName() );
			mapEnt->epairs.Set( "name", m->name );
		}
		// save the moveable state
		mapEnt->epairs.Set( "origin", m->GetPhysics()->GetOrigin().ToString( 8 ) );
		mapEnt->epairs.Set( "rotation", m->GetPhysics()->GetAxis().ToString( 8 ) );
	}

	// write out the map file
	mapFile->WriteLevelEdits( mapName );	//puncho - MP-A5 (K41a): a patch into the write target, or the map whole
}

/*
==================
Cmd_SaveRagdolls_f
==================
*/
void Cmd_SaveRagdolls_f( const idCmdArgs& args )
{
	int e, i;
	idAFEntity_Base* af = NULL;
	idMapEntity* mapEnt = NULL;
	idMapFile* mapFile = gameLocal.GetLevelMap();
	idDict dict;
	idStr mapName;
	idStr name;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() > 1 )
	{
		mapName = args.Argv( 1 );
		mapName = "maps/" + mapName;
	}
	else
	{
		mapName = mapFile->GetName();
	}

	for( e = 0; e < MAX_GENTITIES; e++ )
	{
		af = static_cast<idAFEntity_Base*>( gameLocal.entities[ e ] );

		if( !af )
		{
			continue;
		}

		if( !af->IsType( idAFEntity_WithAttachedHead::Type ) && !af->IsType( idAFEntity_Generic::Type ) )
		{
			continue;
		}

		if( af->IsBound() )
		{
			continue;
		}

		if( !af->IsAtRest() )
		{
			gameLocal.Warning( "the articulated figure for entity %s is not at rest", gameLocal.entities[ e ]->name.c_str() );
		}

		dict.Clear();
		af->SaveState( dict );

		// find map file entity
		mapEnt = mapFile->FindEntity( af->name );
		// create new map file entity if there isn't one for this articulated figure
		if( !mapEnt )
		{
			mapEnt = new( TAG_SYSTEM ) idMapEntity();
			mapFile->AddEntity( mapEnt );
			for( i = 0; i < 9999; i++ )
			{
				name = va( "%s_%d", af->GetEntityDefName(), i );
				if( !gameLocal.FindEntity( name ) )
				{
					break;
				}
			}
			af->name = name;
			mapEnt->epairs.Set( "classname", af->GetEntityDefName() );
			mapEnt->epairs.Set( "name", af->name );
		}
		// save the articulated figure state
		mapEnt->epairs.Copy( dict );
	}

	// write out the map file
	mapFile->WriteLevelEdits( mapName );	//puncho - MP-A5 (K41a): a patch into the write target, or the map whole
}

/*
==================
Cmd_BindRagdoll_f
==================
*/
void Cmd_BindRagdoll_f( const idCmdArgs& args )
{
	idPlayer* player;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( player )
	{
		player->dragEntity.BindSelected();
	}
}

/*
==================
Cmd_UnbindRagdoll_f
==================
*/
void Cmd_UnbindRagdoll_f( const idCmdArgs& args )
{
	idPlayer* player;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( player )
	{
		player->dragEntity.UnbindSelected();
	}
}

/*
==================
Cmd_GameError_f
==================
*/
void Cmd_GameError_f( const idCmdArgs& args )
{
	gameLocal.Error( "game error" );
}

/*
==================
Cmd_SaveLights_f
==================
*/
void Cmd_SaveLights_f( const idCmdArgs& args )
{
	int e, i;
	idLight* light = NULL;
	idMapEntity* mapEnt = NULL;
	idMapFile* mapFile = gameLocal.GetLevelMap();
	idDict dict;
	idStr mapName;
	idStr name;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() > 1 )
	{
		mapName = args.Argv( 1 );
		mapName = "maps/" + mapName;
	}
	else
	{
		mapName = mapFile->GetName();
	}

	for( e = 0; e < MAX_GENTITIES; e++ )
	{
		light = static_cast<idLight*>( gameLocal.entities[ e ] );

		if( !light || !light->IsType( idLight::Type ) )
		{
			continue;
		}

		dict.Clear();
		light->SaveState( &dict );

		// find map file entity
		mapEnt = mapFile->FindEntity( light->name );
		// create new map file entity if there isn't one for this light
		if( !mapEnt )
		{
			mapEnt = new( TAG_SYSTEM ) idMapEntity();
			mapFile->AddEntity( mapEnt );
			for( i = 0; i < 9999; i++ )
			{
				name = va( "%s_%d", light->GetEntityDefName(), i );
				if( !gameLocal.FindEntity( name ) )
				{
					break;
				}
			}
			light->name = name;
			mapEnt->epairs.Set( "classname", light->GetEntityDefName() );
			mapEnt->epairs.Set( "name", light->name );
		}
		// save the light state
		mapEnt->epairs.Copy( dict );
	}

	// write out the map file
	mapFile->WriteLevelEdits( mapName );	//puncho - MP-A5 (K41a): a patch into the write target, or the map whole
}


// RB begin
/*
==================
Cmd_SaveEnvprobes_f
==================
*/
void Cmd_SaveEnvprobes_f( const idCmdArgs& args )
{
	int e;
	EnvironmentProbe* envProbe = NULL;
	idMapEntity* mapEnt = NULL;
	idMapFile* mapFile = gameLocal.GetLevelMap();
	idDict dict;
	idStr mapName;
	idMapFile mapExportFile;
	const char* name = NULL;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() > 1 )
	{
		mapName = args.Argv( 1 );
		mapName = "maps/" + mapName;
	}
	else
	{
		mapName = mapFile->GetName();
	}

	//puncho start - MP-A5 (K41a): with layers the probes go into the level map, and WriteLevelEdits writes the edits as
	// the write target's patch, which keeps that patch's other edits and leaves out the probes a lower layer holds. A
	// probe whose name a map entity has updates it; an unnamed map probe at its origin stays as it is, since no patch can
	// address it; any other probe, one the game placed itself, is added. One layer writes every probe into a new patch file.
	if( fileSystem->GetNumLayers() > 1 )
	{
		for( e = 0; e < MAX_GENTITIES; e++ )
		{
			envProbe = static_cast<EnvironmentProbe*>( gameLocal.entities[ e ] );
			if( !envProbe || !envProbe->IsType( EnvironmentProbe::Type ) )
			{
				continue;
			}
			dict.Clear();
			envProbe->SaveState( &dict );

			mapEnt = mapFile->FindEntity( envProbe->name );
			if( mapEnt == NULL )
			{
				const idVec3 origin = dict.GetVector( "origin" );
				int i;
				for( i = 1; i < mapFile->GetNumEntities(); i++ )
				{
					const idDict& epairs = mapFile->GetEntity( i )->epairs;
					if( epairs.GetString( "name" )[0] == '\0' && idStr::Icmp( epairs.GetString( "classname" ), envProbe->GetEntityDefName() ) == 0 && epairs.GetVector( "origin" ).Compare( origin, 0.1f ) )
					{
						break;
					}
				}
				if( i < mapFile->GetNumEntities() )
				{
					continue;
				}
				mapEnt = new( TAG_SYSTEM ) idMapEntity();
				mapFile->AddEntity( mapEnt );
				mapEnt->epairs.Set( "classname", envProbe->GetEntityDefName() );
			}
			mapEnt->epairs.Copy( dict );
		}
		mapFile->WriteLevelEdits( mapName );
		return;
	}
	//puncho end

	mapName += "_extra_ents.map";

	for( e = 0; e < MAX_GENTITIES; e++ )
	{
		envProbe = static_cast<EnvironmentProbe*>( gameLocal.entities[ e ] );

		if( !envProbe || !envProbe->IsType( EnvironmentProbe::Type ) )
		{
			continue;
		}

		dict.Clear();
		envProbe->SaveState( &dict );

		mapEnt = new( TAG_SYSTEM ) idMapEntity();
		mapExportFile.AddEntity( mapEnt );

		envProbe->name = name;
		mapEnt->epairs.Set( "classname", envProbe->GetEntityDefName() );
		mapEnt->epairs.Set( "name", envProbe->name );

		// save the env probes state
		mapEnt->epairs.Copy( dict );
	}

	// write out the map file
	mapExportFile.Write( mapName, ".map" );
}
// RB end

/*
==================
Cmd_SaveParticles_f
==================
*/
void Cmd_SaveParticles_f( const idCmdArgs& args )
{
	int e;
	idEntity* ent;
	idMapEntity* mapEnt;
	idMapFile* mapFile = gameLocal.GetLevelMap();
	idDict dict;
	idStr mapName, strModel;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() > 1 )
	{
		mapName = args.Argv( 1 );
		mapName = "maps/" + mapName;
	}
	else
	{
		mapName = mapFile->GetName();
	}

	for( e = 0; e < MAX_GENTITIES; e++ )
	{

		ent = static_cast<idStaticEntity*>( gameLocal.entities[ e ] );

		if( !ent )
		{
			continue;
		}

		strModel = ent->spawnArgs.GetString( "model" );
		if( strModel.Length() && strModel.Find( ".prt" ) > 0 )
		{
			dict.Clear();
			dict.Set( "model", ent->spawnArgs.GetString( "model" ) );
			dict.SetVector( "origin", ent->GetPhysics()->GetOrigin() );

			// find map file entity
			mapEnt = mapFile->FindEntity( ent->name );
			// create new map file entity if there isn't one for this entity
			if( !mapEnt )
			{
				continue;
			}
			// save the particle state
			mapEnt->epairs.Copy( dict );
		}
	}

	// write out the map file
	mapFile->WriteLevelEdits( mapName );	//puncho - MP-A5 (K41a): a patch into the write target, or the map whole
}


/*
==================
Cmd_DisasmScript_f
==================
*/
void Cmd_DisasmScript_f( const idCmdArgs& args )
{
	gameLocal.program.Disassemble();
}

#if defined( USE_SOUND_MIXER )
/*
==================
DleDiagnosticSaveRefused

DLE r5 (AXDLEBR3-3): the edited-world guard of the diagnostic save commands, before a file is opened or truncated, a
save is traced or anything is loaded back: once Save Map published a speaker in this map load the world's state is not
the map's (DR-611), and a round trip's load would also clear that refusal. The shared serializer refuses alike
(idGameLocal::SaveGame); this says so before anything is touched
==================
*/
static bool DleDiagnosticSaveRefused( const char* command )
{
	//puncho - DLE r6 (AXDLEBR4-8): an unsaved draft is not in the map file yet, so a diagnostic save would snapshot it
	// and a round trip's load would make the placed speaker persistent and lose the draft: refuse it alike
	if( ImGuiTools::SoundEditor::Instance().IsDirty() )
	{
		gameLocal.Printf( "%s: refused: the sound editor has unsaved edits: save or discard them first\n", command );
		return true;
	}
	if( !ImGuiTools::SoundEditor::Instance().MapEdited() )
	{
		return false;
	}
	gameLocal.Printf( "%s: refused: the map was edited: reload it before saving the game\n", command );
	return true;
}
#endif

/*
==================
Cmd_TestSave_f
==================
*/
void Cmd_TestSave_f( const idCmdArgs& args )
{
	idFile* f;

#if defined( USE_SOUND_MIXER )
	if( DleDiagnosticSaveRefused( "testSave" ) )	//puncho - DLE r5 (AXDLEBR3-3): before test.sav is opened and truncated
	{
		return;
	}
#endif
	f = fileSystem->OpenFileWrite( "test.sav" );
	//puncho start - P2b.1.10k: Close writes the string table unconditionally, so it takes a memory file as SaveTraced's
	// do (it is not kept); a refusal is printed, never silent
	if( f == NULL )
	{
		return;
	}
	idFile_Memory strings( "test.sav_strings" );
	int storeBytes, objectBytes;
	if( !gameLocal.SaveGame( f, &strings, storeBytes, objectBytes ) )
	{
		gameLocal.Printf( "testSave: refused\n" );
	}
	//puncho end
	fileSystem->CloseFile( f );
}

//puncho start - stream-trace (P1-A1c, K3-K5): the stream-trace checker's commands (StreamTrace.h)
/*
==================
idStreamTraceArm

Arms the next save or load and disarms it however the call ends: a load that fails calls gameLocal.Error, whose
idException unwinds past the caller, and an armed pointer left behind would trace the next real save into a dead
stack object.
==================
*/
class idStreamTraceArm
{
public:
	idStreamTraceArm( idStreamTrace* trace )
	{
		idStreamTrace::armed = trace;
	}
	~idStreamTraceArm()
	{
		idStreamTrace::armed = NULL;
	}
};

/*
==================
SaveTraced

Saves the game into memory through the compressing pipeline a real save uses (idCommonLocal::SaveGame), traced.
==================
*/
static void SaveTraced( idStreamTrace& trace, idFile_Memory& saveFile, idFile_Memory& stringsFile )
{
	idFile_SaveGamePipelined* pipeline = new( TAG_SAVEGAMES ) idFile_SaveGamePipelined();
	pipeline->OpenForWriting( &saveFile );
	{
		idStreamTraceArm arm( &trace );
		int storeBytes, objectBytes;	//puncho - P2b.1.10k: the checker keeps a size-refused save's stream too: every byte is written (R7.7: a console refusal writes none, so CanTraceSave keeps the test commands from running then)
		gameLocal.SaveGame( pipeline, &stringsFile, storeBytes, objectBytes );
	}
	pipeline->Finish();
	delete pipeline;
	trace.Finish();
}

/*
==================
CanTraceSave
==================
*/
static bool CanTraceSave( const char* command )
{
	if( common->IsMultiplayer() || gameLocal.GameState() != GAMESTATE_ACTIVE || gameLocal.GetLocalPlayer() == NULL )
	{
		gameLocal.Printf( "%s: needs a single-player map running\n", command );
		return false;
	}
	//puncho start - R7.7 (E-HALO-21): idGameLocal::SaveGame refuses while the console's script command has compiled code
	// into this map, and these commands would go on with an empty stream (testSaveRoundTrip's load of it never ends)
	if( gameLocal.program.ConsoleCompiled() )
	{
		gameLocal.Printf( "%s: refused, the console's script command compiled code into this map (load a map or a save first)\n", command );
		return false;
	}
	//puncho end
	return true;
}

/*
==================
LoadTraced

The load idCommonLocal::ExecuteMapChange makes, on the render and sound worlds already up: a
load through the session would run frames first, and no frame may run before the next save.
==================
*/
static bool LoadTraced( idStreamTrace& trace, idFile_Memory& saveFile, idFile_Memory& stringsFile, const char* mapName, idRenderWorld* renderWorld, idSoundWorld* soundWorld )
{
	saveFile.MakeReadOnly();
	stringsFile.MakeReadOnly();
	bool loaded;
	{
		idStreamTraceArm arm( &trace );
#if defined( USE_SOUND_MIXER )
		//puncho - DL3 r2 (AXDL3-2): the wire idGameLocal::SaveGame wrote
		loaded = gameLocal.InitFromSaveGame( mapName, renderWorld, soundWorld, &saveFile, &stringsFile, CurrentSaveWire() );
#else
		loaded = gameLocal.InitFromSaveGame( mapName, renderWorld, soundWorld, &saveFile, &stringsFile, BUILD_NUMBER );
#endif
	}
	trace.Finish();
	return loaded;
}

/*
==================
Cmd_TestSaveRoundTrip_f

K3: save to memory, load that and save again, each save taken right after InitFromSaveGame returns, then load the
second save and take a third. The first trip holds each scope's read trace against its write trace. The second and
third saves are compared byte for byte apart from the ints written by idSaveGame::WriteRenderHandle (P1-m10b): a
restore's one-time fix-ups (UpdateVisuals and Present on every entity, a GUI's StateChanged, idClipModel's
touchCount) have run before both of them, so they must agree. The game goes on from the reloaded state.
==================
*/
void Cmd_TestSaveRoundTrip_f( const idCmdArgs& args )
{
	if( !CanTraceSave( "testSaveRoundTrip" ) )
	{
		return;
	}
#if defined( USE_SOUND_MIXER )
	if( DleDiagnosticSaveRefused( "testSaveRoundTrip" ) )	//puncho - DLE r5 (AXDLEBR3-3): nothing saved, nothing loaded
	{
		return;
	}
#endif

	idStreamTrace firstSave, firstLoad, secondSave, secondLoad, thirdSave;
	secondSave.SetCapture( true );
	thirdSave.SetCapture( true );
	idFile_Memory firstFile( "testSaveRoundTrip_1" ), firstStrings( "testSaveRoundTrip_1_strings" );
	idFile_Memory secondFile( "testSaveRoundTrip_2" ), secondStrings( "testSaveRoundTrip_2_strings" );
	idFile_Memory thirdFile( "testSaveRoundTrip_3" ), thirdStrings( "testSaveRoundTrip_3_strings" );

	// the sound world saves its clock and the load shifts every channel by how far it moved, so it holds still
	idRenderWorld* renderWorld = gameRenderWorld;
	idSoundWorld* soundWorld = gameSoundWorld;
	const bool soundWasPaused = soundWorld->IsPaused();
	soundWorld->Pause();

	idStr mapName = gameLocal.GetMapName();
	mapName += ".map";

	// a load that spawns what the save already holds leaves the count higher
	const int entitiesBefore = gameLocal.spawnedEntities.Num();
	int entitiesFirstLoad = -1;
	int entitiesSecondLoad = -1;

	//puncho start - R4: the frame the game thread drew before this command still waits for the back end (idCommonLocal::Frame
	// swaps the command buffers after the console's commands and draws them then), and the loads below free what it
	// points at: with 32,000 entities the back end read freed memory in RenderInteractions in 3 runs of 11. Draw it
	// now, while the world it was made from is whole. UpdateScreen draws, swaps and renders, as the screenshot command
	// does, and leaves an empty list for Frame
	common->UpdateScreen( false, false );
	//puncho end
	SaveTraced( firstSave, firstFile, firstStrings );
#if defined( USE_SOUND_MIXER )
	//puncho - DLE r5 (AXDLEBR3-3): the serializer's refusal of an edited world reaches the round trip before any load:
	// nothing is loaded (a load would replace the world and clear the refusal), the sound world as it was
	if( DleDiagnosticSaveRefused( "testSaveRoundTrip" ) )
	{
		if( !soundWasPaused )
		{
			soundWorld->UnPause();
		}
		return;
	}
#endif
	bool loaded = LoadTraced( firstLoad, firstFile, firstStrings, mapName, renderWorld, soundWorld );
	if( loaded )
	{
		entitiesFirstLoad = gameLocal.spawnedEntities.Num();
		SaveTraced( secondSave, secondFile, secondStrings );
		loaded = LoadTraced( secondLoad, secondFile, secondStrings, mapName, renderWorld, soundWorld );
	}
	if( loaded )
	{
		entitiesSecondLoad = gameLocal.spawnedEntities.Num();
		SaveTraced( thirdSave, thirdFile, thirdStrings );
	}

	if( !soundWasPaused )
	{
		soundWorld->UnPause();
	}
	if( !loaded )
	{
		// P1-m13: a refused load has torn the world down, and the next frame would spawn the player into it.
		// idCommonLocal::ExecuteMapChange quits to the title after a refused load; the drop does the same here
		gameLocal.Error( "testSaveRoundTrip: the load refused the save (the script changed?)" );
		return;
	}

	gameLocal.Printf( "testSaveRoundTrip: %s, %d scopes, %d entries, %d bytes uncompressed (%d, %d and %d compressed)\n",
					  mapName.c_str(), firstSave.NumScopes(), firstSave.NumEntries(), firstSave.NumBytes(), firstFile.Length(), secondFile.Length(), thirdFile.Length() );

	gameLocal.Printf( "testSaveRoundTrip: the first trip, each scope's read trace against its write trace:\n" );
	int traceFailures = firstSave.CheckCoverage() + firstLoad.CheckCoverage() + secondSave.CheckCoverage() + secondLoad.CheckCoverage() + thirdSave.CheckCoverage();
	traceFailures += idStreamTrace::CompareShapes( firstSave, firstLoad );

	gameLocal.Printf( "testSaveRoundTrip: the third save against the second, byte for byte:\n" );
	const int byteFailures = idStreamTrace::CompareBytes( secondSave, thirdSave, secondStrings, thirdStrings );

	gameLocal.Printf( "testSaveRoundTrip: %s: %d trace mismatches, %d byte differences outside the allowlist; entities %d before, %d and %d after the loads\n",
					  ( traceFailures == 0 && byteFailures == 0 ) ? "PASS" : "FAIL", traceFailures, byteFailures, entitiesBefore, entitiesFirstLoad, entitiesSecondLoad );
}

/*
==================
Cmd_TestSaveTraceWrite_f

K5: each class's write trace of the current state, into a file a later build compares against.
==================
*/
void Cmd_TestSaveTraceWrite_f( const idCmdArgs& args )
{
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: testSaveTraceWrite <file under fs_savepath>\n" );
		return;
	}
	if( !CanTraceSave( "testSaveTraceWrite" ) )
	{
		return;
	}
#if defined( USE_SOUND_MIXER )
	if( DleDiagnosticSaveRefused( "testSaveTraceWrite" ) )	//puncho - DLE r5 (AXDLEBR3-3): before its trace file is written
	{
		return;
	}
#endif

	idStreamTrace trace;
	idFile_Memory saveFile( "testSaveTrace" ), stringsFile( "testSaveTrace_strings" );
	SaveTraced( trace, saveFile, stringsFile );
	gameLocal.Printf( "testSaveTraceWrite: %s\n", trace.WriteFile( args.Argv( 1 ) ) ? "done" : "FAIL: can't write the file" );
}

/*
==================
Cmd_TestSaveTraceCompare_f

K5: the current state's write trace against one an earlier build wrote; an order or type change shows per class and
position. Both should come from the same map at the same moment, or state differences show as well.
==================
*/
void Cmd_TestSaveTraceCompare_f( const idCmdArgs& args )
{
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: testSaveTraceCompare <file written by testSaveTraceWrite> (under fs_savepath, or an absolute path in quotes)\n" );
		return;
	}
	if( !CanTraceSave( "testSaveTraceCompare" ) )
	{
		return;
	}
#if defined( USE_SOUND_MIXER )
	if( DleDiagnosticSaveRefused( "testSaveTraceCompare" ) )	//puncho - DLE r5 (AXDLEBR3-3): no save of it is traced
	{
		return;
	}
#endif

	idStreamTrace before;
	if( !before.ReadFile( args.Argv( 1 ) ) )
	{
		gameLocal.Printf( "testSaveTraceCompare: FAIL: no trace to compare against\n" );
		return;
	}
	idStreamTrace now;
	idFile_Memory saveFile( "testSaveTrace" ), stringsFile( "testSaveTrace_strings" );
	SaveTraced( now, saveFile, stringsFile );
	const int classesDiffer = idStreamTrace::CompareClasses( before, now );
	gameLocal.Printf( "testSaveTraceCompare: %s: %d classes differ\n", ( classesDiffer == 0 ) ? "PASS" : "FAIL", classesDiffer );
}

/*
==================
Cmd_TestSnapTraceCompare_f

K4: a host's net_snapTrace file against a client's. This peer's own trace stops first, since it may be one of them.
==================
*/
void Cmd_TestSnapTraceCompare_f( const idCmdArgs& args )
{
	if( args.Argc() < 3 )
	{
		gameLocal.Printf( "usage: testSnapTraceCompare <host trace> <client trace> (under fs_savepath, or absolute paths in quotes)\n" );
		return;
	}
	cvarSystem->SetCVarString( "net_snapTrace", "" );
	snapshotTrace.Close();
	const int failures = idSnapshotTrace::Compare( args.Argv( 1 ), args.Argv( 2 ) );
	gameLocal.Printf( "testSnapTraceCompare: %s: %d client reads failed\n", ( failures == 0 ) ? "PASS" : "FAIL", failures );
}
//puncho end

/*
==================
Cmd_RecordViewNotes_f
==================
*/
void Cmd_RecordViewNotes_f( const idCmdArgs& args )
{
	idPlayer* player;
	idVec3 origin;
	idMat3 axis;

	if( args.Argc() <= 3 )
	{
		return;
	}

	player = gameLocal.GetLocalPlayer();
	if( !player )
	{
		return;
	}

	player->GetViewPos( origin, axis );

	// Argv(1) = filename for map (viewnotes/mapname/person)
	// Argv(2) = note number (person0001)
	// Argv(3) = comments

	idStr str = args.Argv( 1 );
	str.SetFileExtension( ".txt" );

	idFile* file = fileSystem->OpenFileAppend( str );

	if( file )
	{
		file->WriteFloatString( "\"view\"\t( %s )\t( %s )\r\n", origin.ToString(), axis.ToString() );
		file->WriteFloatString( "\"comments\"\t\"%s: %s\"\r\n\r\n", args.Argv( 2 ), args.Argv( 3 ) );
		fileSystem->CloseFile( file );
	}

	idStr viewComments = args.Argv( 1 );
	viewComments.StripLeading( "viewnotes/" );
	viewComments += " -- Loc: ";
	viewComments += origin.ToString();
	viewComments += "\n";
	viewComments += args.Argv( 3 );

	// TODO_SPARTY: removed old hud need to find a way of doing this with the new hud
	//player->hud->SetStateString( "viewcomments", viewComments );
	//player->hud->HandleNamedEvent( "showViewComments" );
}

/*
==================
Cmd_CloseViewNotes_f
==================
*/
void Cmd_CloseViewNotes_f( const idCmdArgs& args )
{
	idPlayer* player = gameLocal.GetLocalPlayer();

	if( !player )
	{
		return;
	}

	// TODO_SPARTY: removed old hud need to find a way of doing this with the new hud
	//player->hud->SetStateString( "viewcomments", "" );
	//player->hud->HandleNamedEvent( "hideViewComments" );
}

/*
==================
Cmd_ShowViewNotes_f
==================
*/
void Cmd_ShowViewNotes_f( const idCmdArgs& args )
{
	static idLexer parser( LEXFL_ALLOWPATHNAMES | LEXFL_NOSTRINGESCAPECHARS | LEXFL_NOSTRINGCONCAT | LEXFL_NOFATALERRORS );
	idToken	token;
	idPlayer* player;
	idVec3 origin;
	idMat3 axis;

	player = gameLocal.GetLocalPlayer();

	if( !player )
	{
		return;
	}

	if( !parser.IsLoaded() )
	{
		idStr str = "viewnotes/";
		str += gameLocal.GetMapName();
		str.StripFileExtension();
		str += "/";
		if( args.Argc() > 1 )
		{
			str += args.Argv( 1 );
		}
		else
		{
			str += "comments";
		}
		str.SetFileExtension( ".txt" );
		if( !parser.LoadFile( str ) )
		{
			gameLocal.Printf( "No view notes for %s\n", gameLocal.GetMapName() );
			return;
		}
	}

	if( parser.ExpectTokenString( "view" ) && parser.Parse1DMatrix( 3, origin.ToFloatPtr() ) &&
			parser.Parse1DMatrix( 9, axis.ToFloatPtr() ) && parser.ExpectTokenString( "comments" ) && parser.ReadToken( &token ) )
	{

		// TODO_SPARTY: removed old hud need to find a way of doing this with the new hud
		//player->hud->SetStateString( "viewcomments", token );
		//player->hud->HandleNamedEvent( "showViewComments" );
		player->Teleport( origin, axis.ToAngles(), NULL );
	}
	else
	{
		parser.FreeSource();
		// TODO_SPARTY: removed old hud need to find a way of doing this with the new hud
		//player->hud->HandleNamedEvent( "hideViewComments" );
		return;
	}
}

/*
=================
FindEntityGUIs

helper function for Cmd_NextGUI_f.  Checks the passed entity to determine if it
has any valid gui surfaces.
=================
*/
bool FindEntityGUIs( idEntity* ent, const modelSurface_t** surfaces,  int maxSurfs, int& guiSurfaces )
{
	renderEntity_t*			renderEnt;
	idRenderModel*			renderModel;
	const modelSurface_t*	surf;
	const idMaterial*		shader;
	int						i;

	assert( surfaces != NULL );
	assert( ent != NULL );

	if( maxSurfs <= 0 )
	{
		guiSurfaces = 0;
		return false;
	}

	memset( surfaces, 0x00, sizeof( modelSurface_t* ) * maxSurfs );
	guiSurfaces = 0;

	renderEnt  = ent->GetRenderEntity();
	renderModel = renderEnt->hModel;
	if( renderModel == NULL )
	{
		return false;
	}

	for( i = 0; i < renderModel->NumSurfaces(); i++ )
	{
		surf = renderModel->Surface( i );
		if( surf == NULL )
		{
			continue;
		}
		shader = surf->shader;
		if( shader == NULL )
		{
			continue;
		}
		if( shader->GetEntityGui() > 0 )
		{
			if( guiSurfaces < maxSurfs )
			{
				surfaces[ guiSurfaces++ ] = surf;
			}
			else
			{
				break;
			}
		}
	}

	return ( guiSurfaces != 0 );
}

/*
=================
Cmd_NextGUI_f
=================
*/
void Cmd_NextGUI_f( const idCmdArgs& args )
{
	idVec3					origin;
	idAngles				angles;
	idPlayer*				player;
	idEntity*				ent;
	int						guiSurfaces;
	bool					newEnt;
	renderEntity_t*			renderEnt;
	int						surfIndex;
	srfTriangles_t*			geom;
	idVec3					normal;
	idVec3					center;
	const modelSurface_t*	surfaces[ MAX_RENDERENTITY_GUI ];

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() != 1 )
	{
		gameLocal.Printf( "usage: nextgui\n" );
		return;
	}

	// start at the last entity
	ent = gameLocal.lastGUIEnt.GetEntity();

	// see if we have any gui surfaces left to go to on the current entity.
	guiSurfaces = 0;
	newEnt = false;
	if( ent == NULL )
	{
		newEnt = true;
	}
	else if( FindEntityGUIs( ent, surfaces, MAX_RENDERENTITY_GUI, guiSurfaces ) == true )
	{
		if( gameLocal.lastGUI >= guiSurfaces )
		{
			newEnt = true;
		}
	}
	else
	{
		// no actual gui surfaces on this ent, so skip it
		newEnt = true;
	}

	if( newEnt == true )
	{
		// go ahead and skip to the next entity with a gui...
		if( ent == NULL )
		{
			ent = gameLocal.spawnedEntities.Next();
		}
		else
		{
			ent = ent->spawnNode.Next();
		}

		for( ; ent != NULL; ent = ent->spawnNode.Next() )
		{
			if( ent->spawnArgs.GetString( "gui", NULL ) != NULL )
			{
				break;
			}

			if( ent->spawnArgs.GetString( "gui2", NULL ) != NULL )
			{
				break;
			}

			if( ent->spawnArgs.GetString( "gui3", NULL ) != NULL )
			{
				break;
			}

			// try the next entity
			gameLocal.lastGUIEnt = ent;
		}

		gameLocal.lastGUIEnt = ent;
		gameLocal.lastGUI = 0;

		if( !ent )
		{
			gameLocal.Printf( "No more gui entities. Starting over...\n" );
			return;
		}
	}

	if( FindEntityGUIs( ent, surfaces, MAX_RENDERENTITY_GUI, guiSurfaces ) == false )
	{
		gameLocal.Printf( "Entity \"%s\" has gui properties but no gui surfaces.\n", ent->name.c_str() );
	}

	if( guiSurfaces == 0 )
	{
		gameLocal.Printf( "Entity \"%s\" has gui properties but no gui surfaces!\n", ent->name.c_str() );
		return;
	}

	gameLocal.Printf( "Teleporting to gui entity \"%s\", gui #%d.\n" , ent->name.c_str(), gameLocal.lastGUI );

	renderEnt = ent->GetRenderEntity();
	surfIndex = gameLocal.lastGUI++;
	geom = surfaces[ surfIndex ]->geometry;
	if( geom == NULL )
	{
		gameLocal.Printf( "Entity \"%s\" has gui surface %d without geometry!\n", ent->name.c_str(), surfIndex );
		return;
	}

	const idVec3& v0 = geom->verts[geom->indexes[0]].xyz;
	const idVec3& v1 = geom->verts[geom->indexes[1]].xyz;
	const idVec3& v2 = geom->verts[geom->indexes[2]].xyz;

	const idPlane plane( v0, v1, v2 );

	normal = plane.Normal() * renderEnt->axis;
	center = geom->bounds.GetCenter() * renderEnt->axis + renderEnt->origin;

	origin = center + ( normal * 32.0f );
	origin.z -= player->EyeHeight();
	normal *= -1.0f;
	angles = normal.ToAngles();

	//	make sure the player is in noclip
	player->noclip = true;
	player->Teleport( origin, angles, NULL );
}

void Cmd_SetActorState_f( const idCmdArgs& args )
{

	if( args.Argc() != 3 )
	{
		common->Printf( "usage: setActorState <entity name> <state>\n" );
		return;
	}

	idEntity* ent;
	ent = gameLocal.FindEntity( args.Argv( 1 ) );
	if( !ent )
	{
		gameLocal.Printf( "entity not found\n" );
		return;
	}


	if( !ent->IsType( idActor::Type ) )
	{
		gameLocal.Printf( "entity not an actor\n" );
		return;
	}

	idActor* actor = ( idActor* )ent;
	actor->PostEventMS( &AI_SetState, 0, args.Argv( 2 ) );
}

#if 0
// not used
static void ArgCompletion_DefFile( const idCmdArgs& args, void( *callback )( const char* s ) )
{
	cmdSystem->ArgCompletion_FolderExtension( args, callback, "def/", true, ".def", NULL );
}
#endif

/*
===============
Cmd_TestId_f
outputs a string from the string table for the specified id
===============
*/
void Cmd_TestId_f( const idCmdArgs& args )
{
	idStr	id;
	int		i;
	if( args.Argc() == 1 )
	{
		common->Printf( "usage: testid <string id>\n" );
		return;
	}

	for( i = 1; i < args.Argc(); i++ )
	{
		id += args.Argv( i );
	}
	if( idStr::Cmpn( id, STRTABLE_ID, STRTABLE_ID_LENGTH ) != 0 )
	{
		id = STRTABLE_ID + id;
	}
	gameLocal.mpGame.AddChatLine( idLocalization::GetString( id ), "<nothing>", "<nothing>", "<nothing>" );
}


#if defined( USE_SOUND_MIXER )
// puncho - DLE2b (R-DLE-2): declared here so the light and AF editors' opening branches can hand over to
// puncho - DLE2b (R-DLE-2): the sound editor (2c); the definition follows Cmd_ShowAfEditor_f
void Cmd_EditSounds_f( const idCmdArgs& args );
#endif

// RB begin
void Cmd_EditLights_f( const idCmdArgs& args )
{
	// TRACK J ( J-d editor, C14 ): the editor flies the player, and on closing puts noclip back as it found it. It used to
	// toggle noclip both ways, which turned it OFF for a designer already flying when the editor opened
	static bool noclipBeforeEditor = false;
	idPlayer* player = gameLocal.GetLocalPlayer();
	const bool opening = !ImGuiTools::LightEditorIsOpen();

	// EA-4: the editor's own state decides the direction, not g_editEntityMode, which editAFs or a
	// hand-set value can change while the light editor is open (the toggle must always close it)
	if( !ImGuiTools::LightEditorIsOpen() )
	{
#if defined( USE_SOUND_MIXER )
		// puncho - DLE2c (R-DLE-2): hand over from the sound editor first; if its close was cancelled the
		// puncho - DLE2c (R-DLE-2): session stays open and the light editor must not take the input
		// puncho - DLE r2 (AXDLEB-16): the close remembers it was for the light editor, and opens it once resolved
		if( ImGuiTools::SoundEditor::Instance().IsSessionOpen()
				&& SoundEditorCloseFor( ImGuiTools::DLE_REQUEST_LIGHT ) == ImGuiTools::SOUND_CANCELLED )
		{
			return;
		}
#endif
		if( player != NULL )
		{
			noclipBeforeEditor = player->noclip;
		}
		g_editEntityMode.SetInteger( 1 );

		// turn off com_smp multithreading so we can load and check light textures on main thread
		com_editors |= EDITOR_LIGHT;

		// no light selected, mouse kept by the game; le_startEasy 1 opens the easy overlay, else a pick opens the panel
		ImGuiTools::LightEditorOpen();
	}
	else
	{
		// S4 / D30 / D48: revert and deselect, then close; leaving never writes the .map. The latch
		// reset must come before Close, which may run when ImGui is already gone
		// TRACK J ( J-d editor, V3 ): EDITOR_LIGHT is cleared BEFORE the Close. LightEditor::Close reads it to tell this
		// close, the mapper's ( the list of what was applied on this map is kept for the next editLights ), from a map
		// shutdown's ( idGameLocal::MapShutdown closes with the flag still set: the list goes with the map )
		ImGuiTools::LightEditorDeselect();
		ImGuiHook::ResetInputLatches();
		com_editors &= ~EDITOR_LIGHT;
		ImGuiTools::LightEditorClose();

		g_editEntityMode.SetInteger( 0 );

		// turn off light debug drawing in the render backend
		r_singleLight.SetInteger( -1 );
		r_showLights.SetInteger( 0 );
	}

	// put player into fly mode; out of it again only if the editor put the player in
	if( player != NULL && player->noclip != ( opening ? true : noclipBeforeEditor ) )
	{
		Cmd_Noclip_f( args );
	}
}

/*
==================
Cmd_LightEditorSelect_f

TRACK J ( J-d editor ): le_select NAME picks the light NAME in the open light editor, as aiming at it and clicking does, so a
script or the capture rig ( which cannot click ) can open the panel on a light
==================
*/
void Cmd_LightEditorSelect_f( const idCmdArgs& args )
{
	if( args.Argc() != 2 )
	{
		common->Printf( "usage: le_select <light name>   ( the light editor must be open: editLights )\n" );
		return;
	}
	if( !ImGuiTools::LightEditorIsOpen() )
	{
		common->Printf( "le_select: the light editor is not open ( editLights )\n" );
		return;
	}
	idEntity* ent = gameLocal.FindEntity( args.Argv( 1 ) );
	if( ent == NULL || !ent->IsType( idLight::Type ) )
	{
		common->Printf( "le_select: no light named '%s'\n", args.Argv( 1 ) );
		return;
	}
	// TRACK J ( J-d editor, V1 ): the panel, whatever mode the editor is in: in easy mode the pick went to AUTO, which at once
	// aimed a spot or a sun where the player looked. And the light editor itself, not ShowEditingDialog, which asks
	// g_editEntityMode and opens the sound editor's dialog when editAFs or a hand-set value changed it
	cmdSystem->BufferCommandText( CMD_EXEC_NOW, "le_panel\n" );
	gameEdit->ClearEntitySelection();
	gameEdit->AddSelectedEntity( ent );
	common->InitTool( EDITOR_LIGHT, &ent->spawnArgs, ent );
}

// RB end

// SP begin
void Cmd_ShowAfEditor_f( const idCmdArgs& args )
{
	if( g_editEntityMode.GetInteger() != 3 )
	{
#if defined( USE_SOUND_MIXER )
		// puncho - DLE2c (R-DLE-2): hand over from the sound editor first; if its close was cancelled the
		// puncho - DLE2c (R-DLE-2): session stays open and the AF editor must not take the input
		// puncho - DLE r2 (AXDLEB-16): the close remembers it was for the AF editor, and opens it once resolved
		if( ImGuiTools::SoundEditor::Instance().IsSessionOpen()
				&& SoundEditorCloseFor( ImGuiTools::DLE_REQUEST_AF ) == ImGuiTools::SOUND_CANCELLED )
		{
			return;
		}
#endif
		g_editEntityMode.SetInteger( 3 );
		com_editors |= EDITOR_AF;
		ImGuiTools::AfEditor::Instance().Init();
		ImGuiTools::AfEditor::Instance().ShowIt( true );
	}
	else
	{
		g_editEntityMode.SetInteger( 0 );
		com_editors &= ~EDITOR_AF;
		ImGuiTools::AfEditor::Instance().ShowIt( false );
		ImGuiTools::SetReleaseToolMouse( false );
	}
}
// SP end

#if defined( USE_SOUND_MIXER )
// puncho - DLE2d (R-DLE-2): the one sound-editor close (AXDLES4-2); the editSounds toggle and the panel's
// window X run it with false, the 2e/2f/2g forced exits from Game_local with true; DLE r2 (AXDLEB-16): 'request'
// is what an ordinary close is for, kept by a dirty session until its prompt resolves
static ImGuiTools::ESoundCloseResult SoundEditorCloseWith( bool forced, int request )
{
	idPlayer*	player;

	// puncho - DLE2e (R-DLE-2): a close with no session open changes nothing; a stray or repeated call must
	// not restore the reset noclip latch or clear mode 2 and the sound bit
	if( !ImGuiTools::SoundEditor::Instance().IsSessionOpen() )
	{
		return ImGuiTools::SOUND_CLOSED;
	}

	// puncho - DLE2d (R-DLE-2): latch the noclip before a clean close resets the latches
	const bool	prevNoclip = ImGuiTools::SoundEditor::Instance().PrevNoclip();

	const ImGuiTools::ESoundCloseResult	result =
		ImGuiTools::SoundEditor::Instance().SetSessionOpen( false, forced, request );
	if( result == ImGuiTools::SOUND_CANCELLED )
	{
		gameLocal.Printf( "sound editor: an unsaved draft keeps the editor open\n" );
		return result;
	}

	// puncho - DLE r2 (AXDLEB-17): release only what the session owns: mode 2 (another tool may have taken the shared
	// mode), the sound bit, and the noclip it found, restored directly (the cheat-gated noclip command refuses a
	// dead player); the session's own close restored the cursor and cleared the held input
	if( g_editEntityMode.GetInteger() == 2 )
	{
		g_editEntityMode.SetInteger( 0 );
	}
	com_editors &= ~EDITOR_SOUND;
	player = gameLocal.GetLocalPlayer();
	if( player )
	{
		player->noclip = prevNoclip;
	}
	return result;
}

ImGuiTools::ESoundCloseResult SoundEditorCloseSession( bool forced )
{
	return SoundEditorCloseWith( forced, ImGuiTools::DLE_REQUEST_CLOSE );
}

// puncho - DLE r2 (AXDLEB-16): the light and AF editors' hand-over close
ImGuiTools::ESoundCloseResult SoundEditorCloseFor( int request )
{
	return SoundEditorCloseWith( false, request );
}

// puncho - DLE r2 (AXDLEB-16): the resolved request, run by the editor's tic once every scope is clean: the session
// closes, then the tool asked for opens through its own command, so nothing posted can open it after a teardown
void SoundEditorCompleteRequest( int request )
{
	if( SoundEditorCloseWith( false, request ) == ImGuiTools::SOUND_CANCELLED )
	{
		return;
	}
	idCmdArgs	args;
	if( request == ImGuiTools::DLE_REQUEST_LIGHT )
	{
		Cmd_EditLights_f( args );
	}
	else if( request == ImGuiTools::DLE_REQUEST_AF )
	{
		Cmd_ShowAfEditor_f( args );
	}
}

// puncho - DLE2b (R-DLE-2): the editSounds command (R-DLE-2); the session's own state decides the
// puncho - DLE2b (R-DLE-2): direction, like the light editor's toggle, and the light and AF editors hand
// puncho - DLE2b (R-DLE-2): over to and from it (2c)
void Cmd_EditSounds_f( const idCmdArgs& args )
{
	idPlayer*		player;

	if( ImGuiTools::SoundEditor::Instance().IsSessionOpen() )
	{
		// puncho - DLE2d (R-DLE-2): the one close path; a cancelled close keeps the session and its input
		SoundEditorCloseSession( false );
		return;
	}

	// puncho - DLE2b (R-DLE-2): opening; it needs the local player of a loaded single-player map
	// puncho - DLE r2 (AXDLEB-17): an active single-player game, never multiplayer (where a local player exists too)
	if( common->IsMultiplayer() || gameLocal.GameState() != GAMESTATE_ACTIVE )
	{
		gameLocal.Printf( "editSounds: needs an active single-player game\n" );
		return;
	}
	player = gameLocal.GetLocalPlayer();
	if( !player || player->health <= 0 )
	{
		gameLocal.Printf( "editSounds: needs a living local player in a loaded single-player map\n" );
		return;
	}

	// puncho - DLE2b (R-DLE-2): recreate the selection helper if a local restart freed it; Game_local.cpp
	// puncho - DLE2b (R-DLE-2): allocates it with the same idiom, before mode 2 or the session take input
	if( !gameLocal.editEntities )
	{
		gameLocal.editEntities = new( TAG_GAME ) idEditEntities;
	}

	// puncho - DLE2b (R-DLE-2): hand over from the other editors; each close leaves mode 0 and its bit clear
	// puncho - DLE r2 (AXDLEB-17): the AF editor by its actual owner state (its panel or its bit), not the shared mode
	// the light editor's close has just reset
	if( ImGuiTools::LightEditorIsOpen() )
	{
		Cmd_EditLights_f( args );
	}
	if( ImGuiTools::AfEditor::Instance().IsShown() || ( com_editors & EDITOR_AF ) )
	{
		if( g_editEntityMode.GetInteger() == 3 )
		{
			g_editEntityMode.SetInteger( 0 );
		}
		com_editors &= ~EDITOR_AF;
		ImGuiTools::AfEditor::Instance().ShowIt( false );
		ImGuiTools::SetReleaseToolMouse( false );
	}

	g_editEntityMode.SetInteger( 2 );
	com_editors |= EDITOR_SOUND;
	ImGuiTools::SoundEditor::Instance().SetSessionOpen( true, false, ImGuiTools::DLE_REQUEST_NONE );

	// puncho - DLE r2 (AXDLEB-17): the noclip found, restored directly on close; the session's fly mode is set
	// directly too (the cursor is latched by the open itself)
	ImGuiTools::SoundEditor::Instance().RecordInputLatches( player->noclip );
	player->noclip = true;
}
#endif
