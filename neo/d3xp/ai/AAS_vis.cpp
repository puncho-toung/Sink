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

#if !defined( ID_RETAIL )

#include "AAS_local.h"
#include "../Game_local.h"
#include "AAS_vis.h"

#include <algorithm>

/*
===============================================================================

	Phase 2C K5.3: the AAS visualizer in the game ( AAS_vis.h )

	Cost: off, one cvar test a frame in idAASLocal::Test. On, the core's analysis once ( and again on a refresh, a
	change of the flags or of the doors with aasVis_live 1 ); a reselection of the areas near the player when he has
	moved an eighth of the radius, a cvar changed or a second went by in live mode: a grid query, a sort by distance,
	then floor outlines ( each floor edge once ), boxes and reach arrows nearest first up to aasVis_maxLines and labels
	up to aasVis_maxLabels; every frame the kept lines are sent again. Nothing is allocated a frame.

===============================================================================
*/

static idCVar aasVis_mode( "aasVis_mode", "0", CVAR_GAME | CVAR_CHEAT | CVAR_INTEGER, "the AAS visualizer draws the AAS aas_test names: 0 off, 1 cluster, 2 layer, 3 flags, 4 out-degree, 5 reach from the main set or from aasVis anchor's area (green both ways, blue trap, yellow entry only, red island), 6 the type aasVis_other compared, 7 problems only, 8 tactical-ngram; aasVis alone lists its commands", 0, 8 );
static idCVar aasVis_reach( "aasVis_reach", "1", CVAR_GAME | CVAR_CHEAT | CVAR_INTEGER, "reaches as arrows: 0 none, 1 the one-way and non-walk ones, 2 every one within half the radius (fly ones too)", 0, 2 );
static idCVar aasVis_flags( "aasVis_flags", "walk", CVAR_GAME | CVAR_CHEAT, "the travel flags of the classes and problems: walk (walk + air, the stock walking monsters), fly (walk + air + fly), all (every reach but fly), or a number; aasVis monster sets a monster's" );
static idCVar aasVis_live( "aasVis_live", "0", CVAR_GAME | CVAR_CHEAT | CVAR_BOOL, "1 = the doors and obstacles of now (looked at each second); 0 = the file as compiled, as the offline tools see it" );
static idCVar aasVis_radius( "aasVis_radius", "2048", CVAR_GAME | CVAR_CHEAT | CVAR_FLOAT, "the areas within this distance across are drawn; 0 = the whole map (the line budget still holds)", 0, 1000000 );
static idCVar aasVis_band( "aasVis_band", "", CVAR_GAME | CVAR_CHEAT, "only the areas from <below> under the player to <above> over him, \"256 512\" for example; empty = no band" );
static idCVar aasVis_cluster( "aasVis_cluster", "0", CVAR_GAME | CVAR_CHEAT | CVAR_INTEGER, "only this cluster (negative: that cluster portal); 0 = all" );
static idCVar aasVis_area( "aasVis_area", "0", CVAR_GAME | CVAR_CHEAT | CVAR_INTEGER, "only this area and the areas its reaches touch (aasVis area sets it); 0 = all" );
static idCVar aasVis_other( "aasVis_other", "", CVAR_GAME | CVAR_CHEAT, "mode 6: the AAS type compared with aas_test's, aas96 for example; empty = the next type loaded" );
static idCVar aasVis_maxLines( "aasVis_maxLines", "8192", CVAR_GAME | CVAR_CHEAT | CVAR_INTEGER, "the most debug lines the view sends a frame, nearest first (the renderer holds 16384 for every debug draw)", 64, 16384 );
static idCVar aasVis_maxLabels( "aasVis_maxLabels", "64", CVAR_GAME | CVAR_CHEAT | CVAR_INTEGER, "the most area labels, nearest first (the renderer holds 512 texts)", 0, 256 );
static idCVar aasVis_routeMaxKB( "aasVis_routeMaxKB", "262144", CVAR_GAME | CVAR_CHEAT | CVAR_INTEGER, "aasVis route go asks the router only when the larger routing cache of the two clusters, areas squared x 4 B, is under this many KB; 'aasVis route go force' asks anyway" );
static idCVar aasVis_brightness( "aasVis_brightness", "1", CVAR_GAME | CVAR_CHEAT | CVAR_FLOAT, "the view's line colours are scaled by this ( debug lines are drawn into the HDR image before the tone map: lower it where bright lines bloom; not above 1: a debug line's colour is a byte, and the renderer clamps a stage's colour, the fills', at 1 )", 0.01f, 1.0f );
static idCVar aasVis_status( "aasVis_status", "1", CVAR_GAME | CVAR_CHEAT | CVAR_BOOL, "1 = the status lines at the top left of the view" );
static idCVar aasVis_depthTest( "aasVis_depthTest", "1", CVAR_GAME | CVAR_CHEAT | CVAR_BOOL, "1 = the view's lines are hidden behind walls and floors; 0 = drawn over everything" );

extern idCVar aasVis_fills;					// AAS_vis_model.cpp
extern idCVar aasVis_fillRadius;
extern idCVar aasVis_fillAlpha;
extern idCVar aasVis_fillMaxVerts;

static idAASLocal* aasVisShown = NULL;		// the one AAS whose view exists
static int aasVisShownFrame = -1;			// the game frame its VisFrame last ran in ( AASVis_FrameEnd )
static idStr aasVisMaskSource;				// who the flags came from ( a monster's name ), kept over a change of aas_test

static const int AASVIS_CELL = 512;
static const int AASVIS_BIG_CELLS = 64;
static const int AASVIS_MAX_MARKERS = 256;
static const float AASVIS_LIFT = 1.0f;

enum
{
	VC_GREEN, VC_YELLOW, VC_ORANGE, VC_RED, VC_BLUE, VC_CYAN, VC_MAGENTA, VC_WHITE, VC_GREY, VC_BROWN, VC_PURPLE,
	VC_PINK, VC_LIME, VC_TEAL, VC_GOLD, VC_DODGER, VC_CORAL, VC_STEEL, VC_NUM, VC_NONE = 255
};
static const idVec4* const aasVisPalette[VC_NUM] =
{
	&colorGreen, &colorYellow, &colorOrange, &colorRed, &colorBlue, &colorCyan, &colorMagenta, &colorWhite, &colorMdGrey,
	&colorBrown, &colorPurple, &colorPink, &colorLime, &colorTeal, &colorGold, &colorDodgerBlue, &colorCoral,
	&colorLightSteelBlue
};
// clusters and the like: twelve colours, no red ( problems ) or white ( portals )
static const int aasVisHash[12] = { VC_GREEN, VC_YELLOW, VC_ORANGE, VC_BLUE, VC_CYAN, VC_MAGENTA, VC_BROWN, VC_PURPLE, VC_PINK, VC_LIME, VC_TEAL, VC_GOLD };

static const char* const aasVisModeNames[9] = { "off", "cluster", "layer", "flags", "out-degree", "reach", "type", "problems", "tactical-ngram" };
static const char* const aasVisClassNames[5] = { "none", "island", "entry only", "trap", "main" };	// class + 1

/*
================
AASVis_PaletteColor
================
*/
const idVec4& AASVis_PaletteColor( int color )
{
	return *aasVisPalette[ ( color >= 0 && color < VC_NUM ) ? color : VC_GREY ];
}

/*
================
AASVis_ReachColor
================
*/
static int AASVis_ReachColor( int travelType )
{
	if( travelType & TFL_INVALID )
	{
		return VC_RED;
	}
	if( travelType & TFL_FLY )
	{
		return VC_STEEL;
	}
	if( travelType & TFL_WALKOFFLEDGE )
	{
		return VC_ORANGE;
	}
	if( travelType & TFL_BARRIERJUMP )
	{
		return VC_YELLOW;
	}
	if( travelType & TFL_JUMP )
	{
		return VC_MAGENTA;
	}
	if( travelType & TFL_LADDER )
	{
		return VC_BROWN;
	}
	if( travelType & ( TFL_SWIM | TFL_WATERJUMP ) )
	{
		return VC_BLUE;
	}
	if( travelType & TFL_TELEPORT )
	{
		return VC_PURPLE;
	}
	if( travelType & ( TFL_ELEVATOR | TFL_SPECIAL | TFL_CROUCH ) )
	{
		return VC_GOLD;
	}
	return VC_WHITE;
}

/*
================
AASVis_Allowed

  single player; in multiplayer the host with net_allowCheats 1 ( its cvars are cheats: they cannot be set without )
================
*/
static bool AASVis_Allowed()
{
	if( !common->IsMultiplayer() )
	{
		return true;
	}
	return !common->IsClient() && cvarSystem->GetCVarBool( "net_allowCheats" );
}

/*
================
AASVis_ShownAAS
================
*/
static idAASLocal* AASVis_ShownAAS()
{
	return static_cast<idAASLocal*>( gameLocal.GetAAS( aas_test.GetInteger() ) );	// idAAS::Alloc makes only idAASLocal
}

/*
===============================================================================

	idAASLocal's side

===============================================================================
*/

/*
================
idAASLocal::VisFree
================
*/
void idAASLocal::VisFree()
{
	delete vis;
	vis = NULL;
	if( aasVisShown == this )
	{
		aasVisShown = NULL;
	}
}

/*
================
idAASLocal::VisFrame

  from Test, every game frame while aas_test names this AAS
================
*/
void idAASLocal::VisFrame( const idVec3& origin )
{
	if( aasVis_mode.GetInteger() == 0 || !AASVis_Allowed() )
	{
		if( vis != NULL )
		{
			VisFree();
		}
		return;
	}
	if( vis == NULL )
	{
		if( aasVisShown != NULL && aasVisShown != this )
		{
			aasVisShown->VisFree();		// one view at a time: the AAS aas_test named before lets go of its own
		}
		vis = new( TAG_AAS ) idAASVis( this );
		aasVisShown = this;
		vis->Analyze();
	}
	aasVisShownFrame = gameLocal.framenum;
	vis->Frame( origin );
}

/*
================
AASVis_FrameEnd

  from idGameLocal::RunDebugInfo after the aas_test AAS ran its Test: a view whose AAS was not drawn this frame
  ( aas_test names no loaded AAS now, so no VisFrame runs to see aasVis_mode 0 ) lets go of its memory and its fill
  entity. Off: one pointer test.
================
*/
void AASVis_FrameEnd()
{
	if( aasVisShown != NULL && aasVisShownFrame != gameLocal.framenum )
	{
		aasVisShown->VisFree();
	}
}

/*
================
idAASLocal::VisCommand
================
*/
void idAASLocal::VisCommand( const idCmdArgs& args )
{
	if( file == NULL )
	{
		gameLocal.Printf( "aasVis: no AAS #%d loaded (aas_test)\n", aas_test.GetInteger() );
		return;
	}
	if( vis == NULL && idStr::Icmp( args.Argv( 1 ), "view" ) == 0 )
	{
		idAASVis::View( args );	// a pose: no analysis needed
		return;
	}
	// the commands that leave marks ( route, anchor, area, the problem cursor ) need the view kept: with aasVis_mode 0
	// the next frame would free it, so they turn it on ( mode 5, reach )
	static const char* const keeps[] = { "route", "anchor", "area", "goto", "next", "prev" };
	for( int i = 0; i < 6; i++ )
	{
		if( idStr::Icmp( args.Argv( 1 ), keeps[i] ) == 0 && aasVis_mode.GetInteger() == 0 )
		{
			aasVis_mode.SetInteger( 5 );
			gameLocal.Printf( "aasVis: aasVis_mode 5, so that the view keeps its marks\n" );
			break;
		}
	}
	if( vis == NULL )
	{
		if( aasVisShown != NULL && aasVisShown != this )
		{
			aasVisShown->VisFree();
		}
		vis = new( TAG_AAS ) idAASVis( this );
		aasVisShown = this;
		if( !vis->Analyze() )
		{
			return;
		}
	}
	vis->Command( args );
}

/*
================
AASVis_Command_f
================
*/
void AASVis_Command_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( !AASVis_Allowed() )
	{
		gameLocal.Printf( "aasVis: only in single player and on the host of a multiplayer game\n" );
		return;
	}
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "aasVis: the AAS visualizer of the AAS aas_test names (aasVis_mode 1..8 draws it)\n"
						  "  aasVis route a | b | go [force]   mark two points, then the route between them once (no route: the gap)\n"
						  "  aasVis area here | <n> | off      only this area and its reaches (aasVis_area), its numbers printed\n"
						  "  aasVis types                      one summary line a loaded AAS type\n"
						  "  aasVis problems [n]               the first n problems (20)\n"
						  "  aasVis goto <i> | gap | a | b     noclip and god, looking down 45 degrees from as far as the problem is wide (128 to 4096 u)\n"
						  "  aasVis next | prev                the next or previous problem\n"
						  "  aasVis dump areas | problems [file]   the CSV to the save path\n"
						  "  aasVis pts <i> | route            a point file for the editor (Load Point File) to the save path\n"
						  "  aasVis monster look | <name> | off    the travel flags of that monster (aasVis_flags)\n"
						  "  aasVis anchor here | start        mode 5 from here, or from the main set (the problems stay the main set's)\n"
						  "  aasVis type <name | index>        sets aas_test\n"
						  "  aasVis view <x> <y> <z> <yaw> <pitch>   the eye there, noclip and god\n"
						  "  aasVis stats                      the view's times, counts and bytes\n"
						  "  aasVis refresh                    analyzes the file again\n" );
		return;
	}
	// at the menu ( after a map ended ) or on a dedicated server: no map frame would draw a view or let go of it
	if( gameLocal.GetLocalPlayer() == NULL )
	{
		gameLocal.Printf( "aasVis: no map running with a local player\n" );
		return;
	}
	if( idStr::Icmp( args.Argv( 1 ), "type" ) == 0 )
	{
		if( args.Argc() < 3 )
		{
			gameLocal.Printf( "usage: aasVis type <name | index>\n" );
			return;
		}
		for( int i = 0; i < gameLocal.NumAAS(); i++ )
		{
			if( idStr::Icmp( gameLocal.GetAASName( i ), args.Argv( 2 ) ) == 0 || ( idStr::IsNumeric( args.Argv( 2 ) ) && atoi( args.Argv( 2 ) ) == i ) )
			{
				aas_test.SetInteger( i );
				gameLocal.Printf( "aasVis: aas_test %d (%s)\n", i, gameLocal.GetAASName( i ) );
				return;
			}
		}
		gameLocal.Printf( "aasVis: no AAS type %s loaded\n", args.Argv( 2 ) );
		return;
	}
	idAASLocal* aas = AASVis_ShownAAS();
	if( aas == NULL )
	{
		gameLocal.Printf( "aasVis: no AAS #%d loaded (aas_test)\n", aas_test.GetInteger() );
		return;
	}
	aas->VisCommand( args );
}

/*
===============================================================================

	idAASVis

===============================================================================
*/

/*
================
idAASVis::idAASVis
================
*/
idAASVis::idAASVis( idAASLocal* aas_ )
{
	aas = aas_;
	file = aas->file;
	typeName = file->GetSettings().fileExtension;
	ready = false;
	mask = aasvis::AV_MASK_WALKER;
	anchorArea = 0;
	liveHash = 0;
	analyzeMs = 0;
	lastNgramRefreshTime = 0;
	lastNgramRev = 0;
	haveBoxes = false;
	gridMin.Zero();
	gridCell = AASVIS_CELL;
	gridSize[0] = gridSize[1] = 0;
	stamp = 0;
	selectOrigin.Zero();
	selectTime = 0;
	selectValid = false;
	reachedRadius = 0.0f;
	selectedAreas = 0;
	reselectMs = 0;
	reselectMaxMs = 0;
	reselectCount = 0;
	problemCursor = -1;
	routeSet[0] = routeSet[1] = false;
	routeArea[0] = routeArea[1] = 0;
	haveGap = false;
	memset( &fillEntity, 0, sizeof( fillEntity ) );
	fillHandle = -1;
	fillAreas = 0;
	fillVerts = 0;
	fillMs = 0;
	fillCutAreas = 0;
	fillKeptDist = 0.0f;
	fillValid = false;
	fillOrigin.Zero();
}

/*
================
idAASVis::~idAASVis
================
*/
idAASVis::~idAASVis()
{
	FreeFill();
}

/*
================
idAASVis::Bytes
================
*/
size_t idAASVis::Bytes() const
{
	size_t bytes = sizeof( *this );
	bytes += data.vertices.capacity() * sizeof( data.vertices[0] ) + data.floorVerts.capacity() * sizeof( uint32_t );
	bytes += data.areas.capacity() * sizeof( data.areas[0] ) + data.floors.capacity() * sizeof( data.floors[0] );
	bytes += data.boxes.capacity() * sizeof( data.boxes[0] ) + data.reaches.capacity() * sizeof( data.reaches[0] );
	bytes += data.adjacency.capacity() * sizeof( data.adjacency[0] ) + data.split.capacity() * sizeof( int32_t );
	bytes += result.areas.capacity() * sizeof( result.areas[0] ) + result.problems.capacity() * sizeof( result.problems[0] );
	bytes += comps.comp.capacity() * sizeof( int32_t ) + cls.capacity() + otherClass.capacity();
	bytes += areaBounds.Allocated() + cellFirst.Allocated() + cellAreas.Allocated() + bigAreas.Allocated();
	bytes += areaStamp.Allocated() + edgeStamp.Allocated() + edgeLine.Allocated() + areaColor.Allocated() + areaPriority.Allocated();
	bytes += problemMark.Allocated() + candidates.Allocated() + lines.Allocated() + labels.Allocated() + routeLine.Allocated();
	bytes += data.seeds.capacity() * sizeof( data.seeds[0] ) + data.clusters.capacity() * sizeof( data.clusters[0] ) + data.dropped.capacity() * sizeof( data.dropped[0] );
	bytes += ( result.mainComps.capacity() + result.mainCompsAll.capacity() + mainComps.capacity() + comps.minArea.capacity() ) * sizeof( int32_t );
	bytes += ( comps.floorAreas.capacity() + comps.nodeAreas.capacity() ) * sizeof( uint32_t );
	bytes += areaInFill.Allocated() + ( size_t )fillVerts * ( sizeof( idDrawVert ) + 3 * sizeof( triIndex_t ) );	// the fills' model, about
	// the seeds' class names, and the core's Prepared ( freed after the analysis: 0 then )
	for( const aasvis::Seed& seed : data.seeds )
	{
		bytes += seed.cls.capacity();
	}
	const aasvis::Prepared& p = prepared;
	bytes += ( p.outFirst.capacity() + p.inFirst.capacity() + p.outTo.capacity() + p.inFrom.capacity() + p.outType.capacity() + p.inType.capacity() ) * sizeof( uint32_t );
	bytes += ( p.areaTF.capacity() + p.out.capacity() + p.in.capacity() + p.fly.capacity() + p.areaPolyFirst.capacity() + p.areaPolyCount.capacity() ) * sizeof( uint32_t );
	bytes += p.node.capacity() + p.floorArea.capacity() + p.polys.capacity() * sizeof( p.polys[0] ) + p.floorU2.capacity() * sizeof( double );
	bytes += p.center.capacity() * sizeof( p.center[0] ) + ( p.zmin.capacity() + p.zmax.capacity() ) * sizeof( float ) + p.layer.capacity() * sizeof( uint16_t );
	bytes += ( p.seedArea.capacity() + p.cellFirst.capacity() + p.cellPolys.capacity() ) * sizeof( uint32_t );
	bytes += ngramClusterScores.capacity() * sizeof( uint32 ) + ngramCellPreds.capacity() * sizeof( aiNgramPrediction_t );
	return bytes;
}

/*
================
idAASVis::MaskFromCvar
================
*/
unsigned int idAASVis::MaskFromCvar( idStr& source ) const
{
	const char* value = aasVis_flags.GetString();
	if( idStr::Icmp( value, "fly" ) == 0 )
	{
		source = "fly";
		return aasvis::AV_MASK_WALKER | TFL_FLY;
	}
	if( idStr::Icmp( value, "all" ) == 0 )
	{
		source = "all";
		return aasvis::AV_MASK_ALL;
	}
	if( idStr::IsNumeric( value ) && atoi( value ) > 0 )
	{
		source = aasVisMaskSource.Length() ? aasVisMaskSource.c_str() : value;
		return ( unsigned int )atoi( value );
	}
	source = "walk";
	return aasvis::AV_MASK_WALKER;
}

/*
================
idAASVis::LiveHash

  the areas the doors and obstacles have taken out now ( TFL_INVALID ), as one number
================
*/
int idAASVis::LiveHash() const
{
	unsigned int hash = 0;
	for( int i = 1; i < file->GetNumAreas(); i++ )
	{
		if( file->GetArea( i ).travelFlags & TFL_INVALID )
		{
			hash = hash * 16777619u ^ ( unsigned int )i;
		}
	}
	return ( int )hash;
}

/*
================
idAASVis::AreaPoint

  the area's floor centre, or the core's point of an area without floor, or the file's centre
================
*/
idVec3 idAASVis::AreaPoint( int areaNum ) const
{
	if( areaNum > 0 && areaNum < ( int )result.areas.size() && result.areas[areaNum].floor > 0.0 )
	{
		const aasvis::Vec3& c = result.areas[areaNum].c;
		return idVec3( c.x, c.y, c.z );
	}
	if( areaNum > 0 && areaNum < ( int )data.areas.size() && data.areas[areaNum].hasPos )
	{
		const aasvis::Vec3& p = data.areas[areaNum].pos;
		return idVec3( p.x, p.y, p.z );
	}
	return file->GetArea( areaNum ).center;
}

/*
================
AASVis_ReadOverlayBoxes

  From the compiler's overlay of this file ( maps/<map>.<type>.aasvis, the same CRC, area and reach counts, the .aas
  file's size when the overlay names one, state written ): its air split trigger and the boxes of the areas without
  floor, which the optimized file no longer has.
  Only the head, the settings and summary lines and the boxes section are read.
================
*/
static bool AASVis_ReadOverlayBoxes( const char* name, unsigned int crc, int numAreas, int numReaches, int aasLength, unsigned int& airTrigger, idList<idBounds>& bounds )
{
	char* text = NULL;
	const int length = fileSystem->ReadFile( name, ( void** )&text );
	if( length <= 0 || text == NULL )
	{
		if( text != NULL )
		{
			fileSystem->FreeFile( text );	// an empty file ( rbdmap has just made it ) still has its buffer
		}
		return false;
	}
	// a file still being written, or cut short, lacks its "end" line ( the core's whole-file check ): not taken
	if( !aasvis::OverlayLooksComplete( text, ( size_t )length ) )
	{
		fileSystem->FreeFile( text );
		return false;
	}
	bool ok = false;
	const char* end = text + length;
	const char* head = strchr( text, '\n' );
	//puncho - Phase 2C H3: "aasvis 2" ( core issue 11 ) holds the same lines up to its problems, then the cut sources
	if( head != NULL && head - text == 8 && ( idStr::Cmpn( text, "aasvis 1", 8 ) == 0 || idStr::Cmpn( text, "aasvis 2", 8 ) == 0 ) )
	{
		unsigned int fileCRC = 0;
		const char* crcAt = strstr( head, " crc " );
		const char* stateAt = strstr( head, " state written" );
		const char* headEnd = strchr( head + 1, '\n' );
		if( crcAt != NULL && stateAt != NULL && headEnd != NULL && crcAt < headEnd && stateAt < headEnd )
		{
			fileCRC = ( unsigned int )strtoul( crcAt + 5, NULL, 10 );
		}
		// the same compile: the CRC ( of the map's geometry ), and the summary's area and reach counts, since a compile
		// of the same map with other settings or without its .proc has the same CRC
		const char* summary = ( headEnd != NULL ) ? strstr( headEnd, "\nsummary areas " ) : NULL;
		const char* reaches = ( summary != NULL ) ? strstr( summary, " reaches " ) : NULL;
		bool same = summary != NULL && reaches != NULL && atoi( summary + 15 ) == numAreas - 1 && atoi( reaches + 9 ) == numReaches;
		// core issue 5: the .aas file's size the overlay was written beside, when it says one
		const char* bytesAt = ( headEnd != NULL ) ? strstr( head, " aasBytes " ) : NULL;
		if( bytesAt != NULL && bytesAt < headEnd && atoll( bytesAt + 10 ) != ( long long )aasLength )
		{
			same = false;
		}
		if( headEnd != NULL && fileCRC == crc && fileCRC != 0 && same )
		{
			const char* trigger = strstr( headEnd, " trigger " );
			const char* settingsEnd = strchr( headEnd + 1, '\n' );
			if( trigger != NULL && settingsEnd != NULL && trigger < settingsEnd )
			{
				airTrigger = ( unsigned int )strtoul( trigger + 9, NULL, 10 );
			}
			const char* boxes = strstr( headEnd, "\nboxes " );
			if( boxes != NULL )
			{
				char* p = NULL;
				// an overlay lists an area once: no more boxes than areas; a field that is no number ends the section
				const long count = Min( strtol( boxes + 7, &p, 10 ), ( long )bounds.Num() );
				ok = true;
				for( long i = 0; i < count && p < end; i++ )
				{
					char* field = p;
					const long area = strtol( field, &p, 10 );
					bool parsed = ( p != field );
					float v[6];
					for( int k = 0; k < 6 && parsed; k++ )
					{
						field = p;
						v[k] = ( float )strtod( field, &p );
						parsed = ( p != field );
					}
					if( !parsed )
					{
						break;
					}
					if( area > 0 && area < bounds.Num() )
					{
						bounds[area][0].Set( v[0], v[1], v[2] );
						bounds[area][1].Set( v[3], v[4], v[5] );
					}
				}
			}
		}
	}
	fileSystem->FreeFile( text );
	return ok;
}

/*
================
idAASVis::BuildBoxes
================
*/
void idAASVis::BuildBoxes()
{
	// areaBounds holds the overlay's boxes ( Analyze read them ); a floor area takes the bounds of its floor and ladder
	// faces, an area without floor keeps its box or none
	const int numAreas = file->GetNumAreas();
	for( int i = 0; i < numAreas; i++ )
	{
		if( i == 0 || result.areas[i].floor > 0.0 )
		{
			areaBounds[i] = file->GetArea( i ).bounds;
		}
	}
}

/*
================
idAASVis::BuildGrid
================
*/
void idAASVis::BuildGrid()
{
	const int numAreas = file->GetNumAreas();
	idBounds all;
	all.Clear();
	for( int i = 1; i < numAreas; i++ )
	{
		if( !areaBounds[i].IsCleared() )
		{
			all += areaBounds[i];
		}
		else
		{
			all.AddPoint( AreaPoint( i ) );
		}
	}
	if( all.IsCleared() )
	{
		all.Zero();
	}
	gridMin.Set( all[0].x, all[0].y );
	gridCell = AASVIS_CELL;
	gridSize[0] = Max( 1, ( int )( ( all[1].x - all[0].x ) / gridCell ) + 1 );
	gridSize[1] = Max( 1, ( int )( ( all[1].y - all[0].y ) / gridCell ) + 1 );
	const int numCells = gridSize[0] * gridSize[1];

	// a counting sort: the cells' counts, their starts, then the areas placed at a cursor a cell
	cellFirst.SetNum( numCells + 1 );
	memset( cellFirst.Ptr(), 0, ( numCells + 1 ) * sizeof( int ) );
	bigAreas.SetNum( 0 );
	idList<int> cursor;
	for( int pass = 0; pass < 2; pass++ )
	{
		if( pass == 1 )
		{
			for( int c = 0; c < numCells; c++ )
			{
				cellFirst[c + 1] += cellFirst[c];
			}
			cellAreas.SetNum( cellFirst[numCells] );
			cursor.SetNum( numCells );
			memcpy( cursor.Ptr(), cellFirst.Ptr(), numCells * sizeof( int ) );
		}
		for( int i = 1; i < numAreas; i++ )
		{
			idBounds b = areaBounds[i];
			if( b.IsCleared() )
			{
				b[0] = b[1] = AreaPoint( i );
			}
			const int x0 = idMath::ClampInt( 0, gridSize[0] - 1, ( int )( ( b[0].x - gridMin.x ) / gridCell ) );
			const int x1 = idMath::ClampInt( 0, gridSize[0] - 1, ( int )( ( b[1].x - gridMin.x ) / gridCell ) );
			const int y0 = idMath::ClampInt( 0, gridSize[1] - 1, ( int )( ( b[0].y - gridMin.y ) / gridCell ) );
			const int y1 = idMath::ClampInt( 0, gridSize[1] - 1, ( int )( ( b[1].y - gridMin.y ) / gridCell ) );
			if( ( x1 - x0 + 1 ) * ( y1 - y0 + 1 ) > AASVIS_BIG_CELLS )
			{
				if( pass == 0 )
				{
					bigAreas.Append( i );
				}
				continue;
			}
			for( int y = y0; y <= y1; y++ )
			{
				for( int x = x0; x <= x1; x++ )
				{
					const int c = y * gridSize[0] + x;
					if( pass == 0 )
					{
						cellFirst[c + 1]++;
					}
					else
					{
						cellAreas[ cursor[c]++ ] = i;
					}
				}
			}
		}
	}
}

/*
================
idAASVis::Classify

  components, the main set and the classes under the travel flags
================
*/
void idAASVis::Classify()
{
	comps = aasvis::StrongComponents( prepared, mask );
	mainComps.clear();
	if( anchorArea > 0 && anchorArea < ( int )comps.comp.size() && comps.comp[anchorArea] >= 0 )
	{
		mainComps.push_back( comps.comp[anchorArea] );
	}
	else
	{
		mainComps = aasvis::MainComponents( data, prepared, comps );
	}
	cls = aasvis::Classify( prepared, mask, comps, mainComps );
}

/*
================
idAASVis::Analyze
================
*/
bool idAASVis::Analyze()
{
	const int startTime = Sys_Milliseconds();
	ready = false;
	selectValid = false;

	aasVisFill_t how;
	AASVis_InitFill( how );
	how.mapFile = gameLocal.GetLoadedMap();
	how.liveFlags = aasVis_live.GetBool();
	how.cacheKB = ( unsigned int )cvarSystem->GetCVarInteger( "aas_routingCacheKB" );
	mask = MaskFromCvar( maskSource );
	how.listFly = ( mask & TFL_FLY ) != 0;	// a flyer's mask: its fly reaches are edges of the graph
	// the compiler's overlay of this file, when it is there: its air split trigger and the boxes of the areas without
	// floor ( BuildBoxes ), read once
	{
		areaBounds.SetNum( file->GetNumAreas() );
		for( int i = 0; i < areaBounds.Num(); i++ )
		{
			areaBounds[i].Clear();
		}
		unsigned int trigger = how.airTrigger;
		int numReaches = 0;
		if( file->HasFlatReach() )
		{
			numReaches = file->GetNumReachabilities();
		}
		else
		{
			for( int i = 0; i < file->GetNumAreas(); i++ )
			{
				for( const idReachability* reach = file->GetArea( i ).legacyReach; reach != NULL; reach = reach->next )
				{
					numReaches++;
				}
			}
		}
		haveBoxes = AASVis_ReadOverlayBoxes( idStr( file->GetName() ) + ".aasvis", file->GetCRC(), file->GetNumAreas(), numReaches,
											 fileSystem->GetFileLength( file->GetName() ), trigger, areaBounds );
		if( haveBoxes )
		{
			how.airTrigger = trigger;
		}
	}
	AASVis_FillData( file, AASVis_MapName( gameLocal.GetMapName() ), typeName, file->GetCRC(), how, data );

	aasvis::Normalize( data );
	std::string err;
	if( !aasvis::Prepare( data, prepared, &err ) )
	{
		gameLocal.Printf( "aasVis %s: cannot analyze the file: %s\n", typeName.c_str(), err.c_str() );
		return false;
	}
	aasvis::Options options;
	options.mask = mask;
	aasvis::Analyze( data, prepared, options, result );
	aasvis::SetSeedAreas( data, prepared );
	Classify();
	// what no later step reads goes ( the cost rule: +100 MB while on ): the core's graph and the reach, adjacency and
	// split lists it was made from; an anchor change analyzes again
	prepared = aasvis::Prepared();
	std::vector<aasvis::Reach>().swap( data.reaches );
	std::vector<std::pair<int32_t, int32_t>>().swap( data.adjacency );
	std::vector<int32_t>().swap( data.split );

	const int numAreas = file->GetNumAreas();
	areaStamp.AssureSize( numAreas, 0 );
	edgeStamp.AssureSize( file->GetNumEdges(), 0 );
	edgeLine.AssureSize( file->GetNumEdges(), 0 );
	areaColor.AssureSize( numAreas, VC_NONE );
	areaPriority.AssureSize( numAreas, 0 );
	problemMark.AssureSize( numAreas, 0 );
	areaInFill.AssureSize( numAreas, 0 );
	lines.AssureSize( aasVis_maxLines.GetInteger() );
	lines.SetNum( 0 );
	labels.AssureSize( aasVis_maxLabels.GetInteger() );
	labels.SetNum( 0 );
	// stamp keeps counting: the stamp lists keep their values over a new analysis ( AssureSize ), and a count begun
	// again at 0 met them ( areas and edges skipped, another area's line recoloured, a stale fill mark )

	BuildBoxes();
	BuildGrid();
	ColorAreas();
	liveHash = LiveHash();
	aasVis_flags.ClearModified();
	aasVis_live.ClearModified();
	aasVis_mode.ClearModified();
	aasVis_other.ClearModified();
	analyzeMs = Sys_Milliseconds() - startTime;
	ready = true;

	// the main set is the core's ( the player starts, else the largest: the problems, mode 7 and the dumps ); an anchor
	// changes mode 5 only, and the line says so
	int mainAreas = 0, floorAreas = 0, anchorAreas = 0;
	for( int i = 1; i < numAreas; i++ )
	{
		if( result.areas[i].floor > 0.0 )
		{
			floorAreas++;
			if( result.areas[i].cls == aasvis::CLS_MAIN )
			{
				mainAreas++;
			}
			if( i < ( int )cls.size() && cls[i] == aasvis::CLS_MAIN )
			{
				anchorAreas++;
			}
		}
	}
	gameLocal.Printf( "aasVis %s: %d areas (%d with floor), %d components, main set %d floor areas%s, %d problems%s; flags %s (%u)%s; %d ms\n",
					  typeName.c_str(), numAreas - 1, floorAreas, comps.count, mainAreas,
					  ( anchorArea > 0 ) ? va( " (mode 5 from anchor area %d: %d floor areas both ways)", anchorArea, anchorAreas ) : "",
					  ( int )result.problems.size(), ( result.summary.dropped > 0 ) ? va( " (dropped %lld past the cap)", ( long long )result.summary.dropped ) : "",
					  maskSource.c_str(), mask, haveBoxes ? ", the compiler's air boxes" : "", analyzeMs );
	return true;
}

/*
================
idAASVis::CompareOther

  mode 6: can the other type stand where this type's floor is, and is that in its main set
================
*/
void idAASVis::CompareOther()
{
	otherClass.assign( file->GetNumAreas(), 0 );
	idAASLocal* other = NULL;
	const char* want = aasVis_other.GetString();
	for( int i = 0; i < gameLocal.NumAAS() && other == NULL; i++ )
	{
		idAASLocal* candidate = static_cast<idAASLocal*>( gameLocal.GetAAS( i ) );
		if( candidate == NULL || candidate == aas || candidate->file == NULL )
		{
			continue;
		}
		if( want[0] == '\0' || idStr::Icmp( gameLocal.GetAASName( i ), want ) == 0 )
		{
			other = candidate;
			otherName = gameLocal.GetAASName( i );
		}
	}
	if( other == NULL )
	{
		otherName = "(none loaded)";
		return;
	}
	aasVisFill_t how;
	AASVis_InitFill( how );
	how.mapFile = gameLocal.GetLoadedMap();
	how.listFly = ( mask & TFL_FLY ) != 0;
	aasvis::Data otherData;
	AASVis_FillData( other->file, AASVis_MapName( gameLocal.GetMapName() ), other->file->GetSettings().fileExtension, other->file->GetCRC(), how, otherData );
	aasvis::Normalize( otherData );
	aasvis::Prepared otherPrepared;
	std::string err;
	if( !aasvis::Prepare( otherData, otherPrepared, &err ) )
	{
		gameLocal.Printf( "aasVis: cannot analyze %s: %s\n", otherName.c_str(), err.c_str() );
		return;
	}
	const aasvis::Components otherComps = aasvis::StrongComponents( otherPrepared, mask );
	const std::vector<int8_t> otherCls = aasvis::Classify( otherPrepared, mask, otherComps, aasvis::MainComponents( otherData, otherPrepared, otherComps ) );
	// the search box idAI::PointReachableAreaNum uses for a monster of that type ( its box, 32 u up )
	idBounds otherSearch;
	idVec3 size = other->file->GetSettings().boundingBoxes[0][1];
	otherSearch[0] = -size;
	size.z = 32.0f;
	otherSearch[1] = size;
	for( int i = 1; i < file->GetNumAreas(); i++ )
	{
		if( result.areas[i].floor <= 0.0 )
		{
			continue;
		}
		const int otherArea = other->PointReachableAreaNum( AreaPoint( i ) + idVec3( 0.0f, 0.0f, 1.0f ), otherSearch, AREA_REACHABLE_WALK );
		if( otherArea <= 0 || !( other->file->GetArea( otherArea ).flags & AREA_REACHABLE_WALK ) )
		{
			otherClass[i] = 0;
		}
		else
		{
			otherClass[i] = ( otherArea < ( int )otherCls.size() && otherCls[otherArea] == 3 ) ? 2 : 1;
		}
	}
}

/*
================
AASVis_ComponentKind

  a problem about a whole component: every area of it is marked in mode 7
================
*/
static bool AASVis_ComponentKind( const aasvis::Problem& problem )
{
	return problem.kind == aasvis::K_ISLAND || problem.kind == aasvis::K_TRAP || problem.kind == aasvis::K_ENTRYONLY ||
		   problem.kind == aasvis::K_MONSTERISLAND;
}

/*
================
idAASVis::ColorAreas
================
*/
void idAASVis::ColorAreas()
{
	const int mode = aasVis_mode.GetInteger();
	const int numAreas = file->GetNumAreas();
	const int numClusters = file->GetNumClusters();
	if( mode == 6 )
	{
		CompareOther();
	}

	int ngramTargetEnt = -1;
	uint32 lastCellId = 0u;
	uint32 lastCellScore = 0u;
	const idAAS* const trackedNgramAas = gameLocal.tacticalNgram.GetTrackedAAS();
	const bool ngramAasMismatch = ( trackedNgramAas != NULL && trackedNgramAas != static_cast<const idAAS*>( aas ) );
	if( mode == 8 && !ngramAasMismatch )
	{
		ngramTargetEnt = gameLocal.tacticalNgram.GetPrimaryTargetEntityNum();
		if( ngramTargetEnt < 0 )
		{
			const idPlayer* lp = gameLocal.GetLocalPlayer();
			if( lp != NULL )
			{
				ngramTargetEnt = lp->entityNumber;
			}
		}
		if( numClusters > 2 )
		{
			ngramClusterScores.assign( ( size_t )numClusters, 0u );
			for( int c = 1; c < numClusters; c++ )
			{
				ngramClusterScores[c] = gameLocal.tacticalNgram.ScoreSearchCluster( ngramTargetEnt, ( uint32 )c );
			}
		}
		else
		{
			ngramCellPreds.resize( idAITacticalNgram::MAX_ENTRIES );
			const int nCellPreds = ( ngramTargetEnt >= 0 )
				? gameLocal.tacticalNgram.PredictNextClusters( ngramTargetEnt, ngramCellPreds.data(), idAITacticalNgram::MAX_ENTRIES )
				: 0;
			ngramCellPreds.resize( ( size_t )nCellPreds );
			if( nCellPreds > 1 )
			{
				std::sort( ngramCellPreds.begin(), ngramCellPreds.end(), []( const aiNgramPrediction_t& a, const aiNgramPrediction_t& b )
				{
					return a.regionId < b.regionId;
				} );
			}
		}
	}

	// mode 7 and the markers: the problems' areas, a component problem's whole component
	memset( problemMark.Ptr(), 0, problemMark.Allocated() );
	{
		std::vector<int8_t> compMark( ( size_t )Max( 0, comps.count ), 0 );
		for( const aasvis::Problem& problem : result.problems )
		{
			const int level = 1 + ( int )problem.level;
			if( problem.area > 0 && problem.area < numAreas )
			{
				problemMark[problem.area] = ( byte )Max( ( int )problemMark[problem.area], level );
				const int c = comps.comp[problem.area];
				if( AASVis_ComponentKind( problem ) && c >= 0 )
				{
					compMark[c] = ( int8_t )Max( ( int )compMark[c], level );
				}
			}
		}
		for( int i = 1; i < numAreas; i++ )
		{
			const int c = comps.comp[i];
			if( c >= 0 && compMark[c] > problemMark[i] )
			{
				problemMark[i] = ( byte )compMark[c];
			}
		}
	}

	for( int i = 0; i < numAreas; i++ )
	{
		int color = VC_NONE, priority = 0;
		const aasArea_t& area = file->GetArea( i );
		const bool hasFloor = ( i > 0 && result.areas[i].floor > 0.0 );
		const aasvis::AreaOut& out = result.areas[i];
		if( i == 0 )
		{
			areaColor[i] = VC_NONE;
			areaPriority[i] = 0;
			continue;
		}
		switch( mode )
		{
			case 1:
				if( area.cluster < 0 )
				{
					color = VC_WHITE;
					priority = 2;
				}
				else if( area.cluster == 0 )
				{
					color = VC_GREY;
				}
				else
				{
					color = aasVisHash[ area.cluster % 12 ];
					priority = 1;
				}
				break;
			case 2:
				if( hasFloor )
				{
					static const int layerColors[4] = { VC_GREEN, VC_YELLOW, VC_ORANGE, VC_RED };
					color = layerColors[ idMath::ClampInt( 0, 3, out.layer ) ];
					priority = 1 + idMath::ClampInt( 0, 3, out.layer );
				}
				break;
			case 3:
				if( area.travelFlags & TFL_INVALID )
				{
					color = VC_RED;
					priority = 7;
				}
				else if( area.contents & AREACONTENTS_OBSTACLE )
				{
					color = VC_MAGENTA;
					priority = 6;
				}
				else if( ( area.contents & AREACONTENTS_WATER ) || ( area.flags & AREA_LIQUID ) )
				{
					color = VC_BLUE;
					priority = 5;
				}
				else if( area.flags & AREA_LADDER )
				{
					color = VC_BROWN;
					priority = 4;
				}
				else if( area.flags & AREA_CROUCH )
				{
					color = VC_PURPLE;
					priority = 3;
				}
				else if( area.flags & AREA_LEDGE )
				{
					color = VC_ORANGE;
					priority = 2;
				}
				else if( hasFloor )
				{
					color = VC_GREEN;
					priority = 1;
				}
				else
				{
					color = VC_GREY;
				}
				break;
			case 4:
				if( out.out < 128 )
				{
					color = VC_GREEN;
				}
				else if( out.out < 512 )
				{
					color = VC_YELLOW;
					priority = 1;
				}
				else if( out.out < 1024 )
				{
					color = VC_ORANGE;
					priority = 2;
				}
				else if( out.out < ( uint32_t )( ( uint64_t )( data.settings.reachCap ? data.settings.reachCap : aasvis::REACH_CAP_DEFAULT ) * 9u / 10u ) )
				{
					color = VC_RED;
					priority = 3;
				}
				else
				{
					color = VC_MAGENTA;		// nearCap: 90 % of the cap, the core's rule ( its nearCapAt )
					priority = 4;
				}
				break;
			case 5:
				if( hasFloor && i < ( int )cls.size() && cls[i] >= 0 )
				{
					static const int classColors[4] = { VC_RED, VC_YELLOW, VC_DODGER, VC_GREEN };	// the editor's legend too
					static const int classPriority[4] = { 4, 2, 3, 1 };
					color = classColors[ cls[i] ];
					priority = classPriority[ cls[i] ];
				}
				break;
			case 6:
				if( hasFloor && i < ( int )otherClass.size() )
				{
					static const int otherColors[3] = { VC_RED, VC_YELLOW, VC_GREEN };
					color = otherColors[ otherClass[i] ];
					priority = 2 - otherClass[i];
				}
				break;
			case 7:
				if( problemMark[i] > 0 )
				{
					static const int levelColors[3] = { VC_GREY, VC_ORANGE, VC_RED };
					color = levelColors[ idMath::ClampInt( 0, 2, problemMark[i] - 1 ) ];
					priority = problemMark[i];
				}
				break;
			case 8:
			{
				if( ngramAasMismatch )
				{
					break;
				}
				uint32 scoreQ16 = 0u;
				if( numClusters > 2 )
				{
					if( area.cluster > 0 && area.cluster < numClusters )
					{
						scoreQ16 = ngramClusterScores[ area.cluster ];
					}
					else if( area.cluster < 0 )
					{
						const int portalIdx = -area.cluster;
						if( portalIdx > 0 && portalIdx < file->GetNumPortals() )
						{
							const aasPortal_t& portal = file->GetPortal( portalIdx );
							const uint32 s0 = ( portal.clusters[0] > 0 && portal.clusters[0] < numClusters ) ? ngramClusterScores[ portal.clusters[0] ] : 0u;
							const uint32 s1 = ( portal.clusters[1] > 0 && portal.clusters[1] < numClusters ) ? ngramClusterScores[ portal.clusters[1] ] : 0u;
							scoreQ16 = Max( s0, s1 );
						}
					}
				}
				else
				{
					const uint32 cellId = idAITacticalNgram::VirtualCellId( area.center );
					if( cellId == lastCellId )
					{
						scoreQ16 = lastCellScore;
					}
					else
					{
						scoreQ16 = 0u;
						auto it = std::lower_bound( ngramCellPreds.begin(), ngramCellPreds.end(), cellId, []( const aiNgramPrediction_t& p, uint32 id )
						{
							return p.regionId < id;
						} );
						if( it != ngramCellPreds.end() && it->regionId == cellId )
						{
							scoreQ16 = it->probQ16;
						}
						lastCellId = cellId;
						lastCellScore = scoreQ16;
					}
				}

				if( scoreQ16 == 0u )
				{
					color = VC_GREY;
					priority = 0;
				}
				else if( scoreQ16 < 3277u )
				{
					color = VC_BLUE;
					priority = 1;
				}
				else if( scoreQ16 < 13107u )
				{
					color = VC_CYAN;
					priority = 2;
				}
				else if( scoreQ16 < 26214u )
				{
					color = VC_YELLOW;
					priority = 3;
				}
				else if( scoreQ16 < 45875u )
				{
					color = VC_ORANGE;
					priority = 4;
				}
				else
				{
					color = VC_RED;
					priority = 5;
				}
				break;
			}
		}
		// the boxes of the areas without floor only where they say something: out-degree and problems ( elsewhere the
		// room-high boxes hide the floors; mode 8 skips non-floor boxes so the tactical heatmap stays crisp )
		if( !hasFloor && ( mode != 4 && mode != 7 ) )
		{
			color = VC_NONE;
		}
		areaColor[i] = ( byte )color;
		areaPriority[i] = ( byte )priority;
	}
	if( mode == 8 )
	{
		lastNgramRefreshTime = gameLocal.time;
		lastNgramRev = gameLocal.tacticalNgram.GetUpdateRev();
	}
	selectValid = false;
	fillValid = false;
}

/*
================
idAASVis::Wanted
================
*/
bool idAASVis::Wanted( int areaNum ) const
{
	if( areaNum <= 0 || areaColor[areaNum] == VC_NONE )
	{
		return false;
	}
	const int cluster = aasVis_cluster.GetInteger();
	if( cluster != 0 && file->GetArea( areaNum ).cluster != cluster )
	{
		return false;
	}
	return true;
}

/*
================
idAASVis::AddLine
================
*/
bool idAASVis::AddLine( const idVec3& start, const idVec3& end, int color, int priority )
{
	if( lines.Num() >= aasVis_maxLines.GetInteger() )
	{
		return false;	// the budget is full
	}
	aasVisLine_t& line = lines.Alloc();
	line.start = start;
	line.end = end;
	line.color = color;
	line.priority = priority;
	return true;
}

/*
================
idAASVis::AddArrow
================
*/
void idAASVis::AddArrow( const idVec3& start, const idVec3& end, int color )
{
	idVec3 dir = end - start;
	float length = dir.Normalize();
	idVec3 tip = end;
	if( length < 16.0f )
	{
		if( length < 0.01f )
		{
			dir.Set( 0.0f, 0.0f, 1.0f );
		}
		length = 16.0f;
		tip = start + dir * length;
	}
	AddLine( start, tip, color, 0 );
	idVec3 side = dir.Cross( idVec3( 0.0f, 0.0f, 1.0f ) );
	if( side.Normalize() < 0.01f )
	{
		side.Set( 1.0f, 0.0f, 0.0f );
	}
	const float head = Min( 8.0f, length * 0.3f );
	AddLine( tip, tip - dir * head + side * ( head * 0.5f ), color, 0 );
	AddLine( tip, tip - dir * head - side * ( head * 0.5f ), color, 0 );
}

/*
================
idAASVis::EmitArea

  the area's floor and ladder outlines, each edge once ( a shared edge takes the colour of the side with the
  higher priority ); an area without floor: its box, or a cross at its point
================
*/
void idAASVis::EmitArea( int areaNum, int color, int priority )
{
	if( color < 0 || color >= VC_NUM )
	{
		color = VC_GREY;
	}
	const aasArea_t& area = file->GetArea( areaNum );
	const idVec3 lift( 0.0f, 0.0f, AASVIS_LIFT );
	bool drawn = false;
	for( int j = 0; j < area.numFaces; j++ )
	{
		const aasFace_t& face = file->GetFace( abs( file->GetFaceIndex( area.firstFace + j ) ) );
		if( !( face.flags & ( FACE_FLOOR | FACE_LADDER ) ) )
		{
			continue;
		}
		for( int k = 0; k < face.numEdges; k++ )
		{
			const int edgeNum = abs( file->GetEdgeIndex( face.firstEdge + k ) );
			drawn = true;
			if( edgeStamp[edgeNum] == stamp )
			{
				aasVisLine_t& line = lines[ edgeLine[edgeNum] ];
				if( priority > line.priority )
				{
					line.color = color;
					line.priority = priority;
				}
				continue;
			}
			const aasEdge_t& edge = file->GetEdge( edgeNum );
			if( !AddLine( file->GetVertex( edge.vertexNum[0] ) + lift, file->GetVertex( edge.vertexNum[1] ) + lift, color, priority ) )
			{
				return;	// the line budget is full ( aasVis_maxLines )
			}
			edgeStamp[edgeNum] = stamp;
			edgeLine[edgeNum] = lines.Num() - 1;
		}
	}
	if( drawn )
	{
		return;
	}
	const idBounds& b = areaBounds[areaNum];
	if( !b.IsCleared() )
	{
		idVec3 v[8];
		b.ToPoints( v );
		for( int k = 0; k < 4; k++ )
		{
			AddLine( v[k], v[( k + 1 ) & 3], color, priority );
			AddLine( v[4 + k], v[4 + ( ( k + 1 ) & 3 )], color, priority );
			AddLine( v[k], v[4 + k], color, priority );
		}
		return;
	}
	const idVec3 p = AreaPoint( areaNum );
	AddLine( p - idVec3( 8, 0, 0 ), p + idVec3( 8, 0, 0 ), color, priority );
	AddLine( p - idVec3( 0, 8, 0 ), p + idVec3( 0, 8, 0 ), color, priority );
	AddLine( p - idVec3( 0, 0, 8 ), p + idVec3( 0, 0, 8 ), color, priority );
}

/*
================
idAASVis::EmitReaches

  level 1: the walk reaches with no walk reach back, and every reach of another type but fly; level 2: all, a
  two-way walk pair as one plain line, fly reaches too
================
*/
void idAASVis::EmitReaches( int areaNum, int level )
{
	const int maxLines = aasVis_maxLines.GetInteger();
	if( file->HasFlatReach() )
	{
		const aasReachHot_t* const reachHot = file->GetReachHotPtr();
		const aasReachCold_t* const reachCold = file->GetReachColdPtr();
		const uint32 rBegin = file->GetAreaReachBegin( areaNum );
		const uint32 rEnd = file->GetAreaReachEnd( areaNum );
		for( uint32 rid = rBegin; rid < rEnd && lines.Num() + 3 <= maxLines; rid++ )
		{
			const int type = aas->EffectiveReachTravelType( rid, reachHot[rid].travelType );
			const int toAreaNum = reachHot[rid].toAreaNum;
			if( ( type & TFL_FLY ) && level < 2 )
			{
				continue;
			}
			if( type == TFL_WALK )
			{
				bool back = false;
				const uint32 oBegin = file->GetAreaReachBegin( toAreaNum );
				const uint32 oEnd = file->GetAreaReachEnd( toAreaNum );
				for( uint32 oid = oBegin; oid < oEnd; oid++ )
				{
					if( reachHot[oid].toAreaNum == areaNum && aas->EffectiveReachTravelType( oid, reachHot[oid].travelType ) == TFL_WALK )
					{
						back = true;
						break;
					}
				}
				if( back )
				{
					if( level < 2 || toAreaNum < areaNum )
					{
						continue;
					}
					AddLine( AreaPoint( areaNum ), AreaPoint( toAreaNum ), VC_WHITE, 0 );
					continue;
				}
			}
			AddArrow( reachCold[rid].start + idVec3( 0, 0, 2 ), reachCold[rid].end + idVec3( 0, 0, 2 ), AASVis_ReachColor( type ) );
		}
		return;
	}
	for( const idReachability* reach = file->GetArea( areaNum ).legacyReach; reach != NULL && lines.Num() + 3 <= maxLines; reach = reach->next )
	{
		const int type = reach->travelType;
		if( ( type & TFL_FLY ) && level < 2 )
		{
			continue;
		}
		if( type == TFL_WALK )
		{
			bool back = false;
			for( const idReachability* other = file->GetArea( reach->toAreaNum ).legacyReach; other != NULL; other = other->next )
			{
				if( other->toAreaNum == areaNum && other->travelType == TFL_WALK )
				{
					back = true;
					break;
				}
			}
			if( back )
			{
				if( level < 2 || reach->toAreaNum < areaNum )
				{
					continue;
				}
				AddLine( AreaPoint( areaNum ), AreaPoint( reach->toAreaNum ), VC_WHITE, 0 );
				continue;
			}
		}
		AddArrow( reach->start + idVec3( 0, 0, 2 ), reach->end + idVec3( 0, 0, 2 ), AASVis_ReachColor( type ) );
	}
}

/*
================
idAASVis::MakeLabel
================
*/
void idAASVis::MakeLabel( int areaNum, aasVisLabel_t& label ) const
{
	const aasArea_t& area = file->GetArea( areaNum );
	const aasvis::AreaOut& out = result.areas[areaNum];
	label.origin = AreaPoint( areaNum ) + idVec3( 0.0f, 0.0f, 12.0f );
	switch( aasVis_mode.GetInteger() )
	{
		case 1:
			idStr::snPrintf( label.text, sizeof( label.text ), "%d c%d", areaNum, area.cluster );
			break;
		case 2:
			idStr::snPrintf( label.text, sizeof( label.text ), "%d L%d", areaNum, ( int )out.layer );
			break;
		case 3:
			idStr::snPrintf( label.text, sizeof( label.text ), "%d f%d%s", areaNum, area.flags, ( area.travelFlags & TFL_INVALID ) ? " off" : "" );
			break;
		case 4:
			idStr::snPrintf( label.text, sizeof( label.text ), "%d o%d i%d%s", areaNum, ( int )out.out, ( int )out.in, out.split > 0 ? va( " s%d", ( int )out.split ) : "" );
			break;
		case 5:
			idStr::snPrintf( label.text, sizeof( label.text ), "%d %s k%d", areaNum, aasVisClassNames[ ( areaNum < ( int )cls.size() ? cls[areaNum] : -1 ) + 1 ], ( int )comps.comp[areaNum] );
			break;
		case 6:
		{
			static const char* const otherNames[3] = { "no stand", "stands", "main" };
			idStr::snPrintf( label.text, sizeof( label.text ), "%d %s", areaNum, otherNames[ areaNum < ( int )otherClass.size() ? otherClass[areaNum] : 0 ] );
			break;
		}
		case 7:
		{
			const char* kind = "";
			for( const aasvis::Problem& problem : result.problems )
			{
				if( problem.area == areaNum )
				{
					kind = aasvis::KindName( problem.kind );
					break;
				}
			}
			idStr::snPrintf( label.text, sizeof( label.text ), "%d %s", areaNum, kind );
			break;
		}
		case 8:
		{
			const idAAS* const tracked = gameLocal.tacticalNgram.GetTrackedAAS();
			if( tracked != NULL && tracked != static_cast<const idAAS*>( aas ) )
			{
				label.text[0] = '\0';
				break;
			}
			int targetEntNum = gameLocal.tacticalNgram.GetPrimaryTargetEntityNum();
			if( targetEntNum < 0 )
			{
				const idPlayer* lp = gameLocal.GetLocalPlayer();
				if( lp != NULL )
				{
					targetEntNum = lp->entityNumber;
				}
			}
			const int numClusters = file->GetNumClusters();
			uint32 regionId = 0u;
			uint32 scoreQ16 = 0u;
			if( numClusters > 2 )
			{
				if( area.cluster > 0 && area.cluster < numClusters )
				{
					regionId = ( uint32 )area.cluster;
					scoreQ16 = gameLocal.tacticalNgram.ScoreSearchCluster( targetEntNum, regionId );
				}
				else if( area.cluster < 0 )
				{
					const int portalIdx = -area.cluster;
					if( portalIdx > 0 && portalIdx < file->GetNumPortals() )
					{
						const aasPortal_t& portal = file->GetPortal( portalIdx );
						const int c0 = portal.clusters[0];
						const int c1 = portal.clusters[1];
						const uint32 s0 = ( c0 > 0 && c0 < numClusters ) ? gameLocal.tacticalNgram.ScoreSearchCluster( targetEntNum, ( uint32 )c0 ) : 0u;
						const uint32 s1 = ( c1 > 0 && c1 < numClusters ) ? gameLocal.tacticalNgram.ScoreSearchCluster( targetEntNum, ( uint32 )c1 ) : 0u;
						if( s1 > s0 )
						{
							scoreQ16 = s1;
							regionId = ( c1 > 0 && c1 < numClusters ) ? ( uint32 )c1 : 0u;
						}
						else
						{
							scoreQ16 = s0;
							regionId = ( c0 > 0 && c0 < numClusters ) ? ( uint32 )c0 : ( ( c1 > 0 && c1 < numClusters ) ? ( uint32 )c1 : 0u );
						}
					}
				}
			}
			else
			{
				regionId = idAITacticalNgram::VirtualCellId( area.center );
				scoreQ16 = gameLocal.tacticalNgram.ScoreSearchCluster( targetEntNum, regionId );
			}
			const int pct = ( int )( ( ( uint64 )scoreQ16 * 100u + 32768u ) >> 16 );
			aiNgramLoopInfo_t loopInfo;
			const bool hasLoop = ( targetEntNum >= 0 ) && gameLocal.tacticalNgram.DetectLoop( targetEntNum, loopInfo );
			idStr::snPrintf( label.text, sizeof( label.text ), "%d r%u %d%%%s", areaNum, regionId, pct, hasLoop ? " L" : "" );
			break;
		}
		default:
			label.text[0] = '\0';
			break;
	}
}

/*
================
idAASVis::Reselect
================
*/
void idAASVis::Reselect( const idVec3& origin )
{
	const int startTime = Sys_Milliseconds();
	stamp++;
	candidates.SetNum( 0 );
	lines.SetNum( 0 );
	labels.SetNum( 0 );
	// each list sized for its most before it is filled: idList grows 16 elements at a time, and a whole-map reselection
	// at 330k areas spent 2-5 s copying ( a raised aasVis_maxLines grew the lines the same way )
	auto reserve = []( auto& list, int most )
	{
		if( list.NumAllocated() < most )
		{
			list.Resize( most );
		}
	};
	reserve( lines, aasVis_maxLines.GetInteger() );
	reserve( labels, aasVis_maxLabels.GetInteger() );
	selectOrigin = origin;
	selectTime = gameLocal.time;
	selectValid = true;
	selectedAreas = 0;

	const float radius = aasVis_radius.GetFloat();
	const bool whole = ( radius <= 0.0f );
	float below = 0.0f, above = 0.0f;
	const bool band = ( sscanf( aasVis_band.GetString(), "%f %f", &below, &above ) == 2 );
	const int onlyArea = aasVis_area.GetInteger();
	const int numAreas = file->GetNumAreas();

	// aasVis_area: the area and the areas its reaches touch, either way
	if( onlyArea > 0 && onlyArea < numAreas )
	{
		const aasArea_t& area = file->GetArea( onlyArea );
		reserve( candidates, 1 + ( int )result.areas[onlyArea].out + ( int )result.areas[onlyArea].in );	// every reach, either way
		areaStamp[onlyArea] = stamp;
		candidates.Append( aasVisCandidate_t{ 0.0f, onlyArea } );	// drawn grey when the mode gives it no colour ( EmitArea )
		if( file->HasFlatReach() )
		{
			const aasReachHot_t* const reachHot = file->GetReachHotPtr();
			const aasRevReachHot_t* const revHot = file->GetRevReachHotPtr();
			const uint32 rBegin = file->GetAreaReachBegin( onlyArea );
			const uint32 rEnd = file->GetAreaReachEnd( onlyArea );
			for( uint32 rid = rBegin; rid < rEnd; rid++ )
			{
				const int next = reachHot[rid].toAreaNum;
				if( areaStamp[next] != stamp && areaColor[next] != VC_NONE )
				{
					areaStamp[next] = stamp;
					candidates.Append( aasVisCandidate_t{ ( AreaPoint( next ) - origin ).LengthFast(), next } );
				}
			}
			const uint32 revBegin = file->GetAreaRevReachBegin( onlyArea );
			const uint32 revEnd = file->GetAreaRevReachEnd( onlyArea );
			for( uint32 rIdx = revBegin; rIdx < revEnd; rIdx++ )
			{
				const int next = revHot[rIdx].fromAreaNum;
				if( areaStamp[next] != stamp && areaColor[next] != VC_NONE )
				{
					areaStamp[next] = stamp;
					candidates.Append( aasVisCandidate_t{ ( AreaPoint( next ) - origin ).LengthFast(), next } );
				}
			}
		}
		else
		{
			for( int side = 0; side < 2; side++ )
			{
				for( const idReachability* reach = side ? area.legacyRevReach : area.legacyReach; reach != NULL; reach = side ? reach->rev_next : reach->next )
				{
					const int next = side ? reach->fromAreaNum : reach->toAreaNum;
					if( areaStamp[next] != stamp && areaColor[next] != VC_NONE )
					{
						areaStamp[next] = stamp;
						candidates.Append( aasVisCandidate_t{ ( AreaPoint( next ) - origin ).LengthFast(), next } );
					}
				}
			}
		}
	}
	else
	{
		auto consider = [&]( int areaNum )
		{
			if( areaStamp[areaNum] == stamp )
			{
				return;
			}
			areaStamp[areaNum] = stamp;
			if( !Wanted( areaNum ) )
			{
				return;
			}
			idBounds b = areaBounds[areaNum];
			if( b.IsCleared() )
			{
				b[0] = b[1] = AreaPoint( areaNum );
			}
			if( band && ( b[1].z < origin.z - below || b[0].z > origin.z + above ) )
			{
				return;
			}
			idVec3 d;
			for( int k = 0; k < 3; k++ )
			{
				d[k] = ( origin[k] < b[0][k] ) ? b[0][k] - origin[k] : ( ( origin[k] > b[1][k] ) ? origin[k] - b[1][k] : 0.0f );
			}
			if( !whole && d.x * d.x + d.y * d.y > radius * radius )
			{
				return;
			}
			candidates.Append( aasVisCandidate_t{ d.LengthFast(), areaNum } );
		};
		if( whole )
		{
			reserve( candidates, numAreas );
			for( int i = 1; i < numAreas; i++ )
			{
				consider( i );
			}
		}
		else
		{
			const int x0 = idMath::ClampInt( 0, gridSize[0] - 1, ( int )( ( origin.x - radius - gridMin.x ) / gridCell ) );
			const int x1 = idMath::ClampInt( 0, gridSize[0] - 1, ( int )( ( origin.x + radius - gridMin.x ) / gridCell ) );
			const int y0 = idMath::ClampInt( 0, gridSize[1] - 1, ( int )( ( origin.y - radius - gridMin.y ) / gridCell ) );
			const int y1 = idMath::ClampInt( 0, gridSize[1] - 1, ( int )( ( origin.y + radius - gridMin.y ) / gridCell ) );
			int most = bigAreas.Num();
			for( int y = y0; y <= y1; y++ )
			{
				most += cellFirst[y * gridSize[0] + x1 + 1] - cellFirst[y * gridSize[0] + x0];	// a row's cells are consecutive
			}
			reserve( candidates, most );
			for( int y = y0; y <= y1; y++ )
			{
				for( int x = x0; x <= x1; x++ )
				{
					const int c = y * gridSize[0] + x;
					for( int k = cellFirst[c]; k < cellFirst[c + 1]; k++ )
					{
						consider( cellAreas[k] );
					}
				}
			}
			for( int k = 0; k < bigAreas.Num(); k++ )
			{
				consider( bigAreas[k] );
			}
		}
	}
	std::sort( candidates.Ptr(), candidates.Ptr() + candidates.Num(), []( const aasVisCandidate_t& a, const aasVisCandidate_t& b )
	{
		return ( a.dist != b.dist ) ? ( a.dist < b.dist ) : ( a.areaNum < b.areaNum );
	} );

	// the problem markers first: they are what the view is for
	const int maxLines = aasVis_maxLines.GetInteger();
	int markers = 0;
	for( const aasvis::Problem& problem : result.problems )
	{
		if( markers >= AASVIS_MAX_MARKERS )
		{
			break;
		}
		const idVec3 p( problem.pos.x, problem.pos.y, problem.pos.z );
		if( !whole && ( p.ToVec2() - origin.ToVec2() ).LengthSqr() > radius * radius )
		{
			continue;
		}
		static const int levelColors[3] = { VC_GREY, VC_ORANGE, VC_RED };
		AddLine( p, p + idVec3( 0.0f, 0.0f, 96.0f ), levelColors[ idMath::ClampInt( 0, 2, ( int )problem.level ) ], 0 );
		markers++;
	}

	// the areas nearest first
	const int reachLevel = aasVis_reach.GetInteger();
	const float reachRadius = whole ? idMath::INFINITUM : ( reachLevel == 2 ? radius * 0.5f : radius );
	stamp++;	// the edges' own stamp
	reachedRadius = whole ? 0.0f : radius;
	for( int i = 0; i < candidates.Num(); i++ )
	{
		if( lines.Num() + 12 > maxLines )
		{
			reachedRadius = candidates[i].dist;
			break;
		}
		const int areaNum = candidates[i].areaNum;
		EmitArea( areaNum, areaColor[areaNum], areaPriority[areaNum] );
		if( reachLevel > 0 && ( candidates[i].dist <= reachRadius || onlyArea > 0 ) )
		{
			EmitReaches( areaNum, ( onlyArea > 0 ) ? 2 : reachLevel );
		}
		selectedAreas++;
	}

	// labels on the nearest areas
	const int maxLabels = Min( aasVis_maxLabels.GetInteger(), candidates.Num() );
	for( int i = 0; i < maxLabels; i++ )
	{
		MakeLabel( candidates[i].areaNum, labels.Alloc() );
	}
	reselectMs = Sys_Milliseconds() - startTime;
	reselectMaxMs = Max( reselectMaxMs, reselectMs );
	reselectCount++;
}

/*
================
idAASVis::DrawStatus
================
*/
void idAASVis::DrawStatus( const idVec3& eye, const idMat3& axis ) const
{
	const int mode = aasVis_mode.GetInteger();
	const int modeIdx = idMath::ClampInt( 0, 8, mode );
	idStr line1, line2;
	line1.Format( "aasVis %s  mode %d %s  flags %s  areas %d  radius %.0f%s", typeName.c_str(), mode, aasVisModeNames[modeIdx], maskSource.c_str(),
				  selectedAreas, aasVis_radius.GetFloat(), ( reachedRadius > 0.0f && reachedRadius < aasVis_radius.GetFloat() ) ? va( " -> %.0f (lines)", reachedRadius ) : "" );
	if( mode == 6 )
	{
		line1 += va( "  vs %s", otherName.c_str() );
	}
	if( mode == 5 && anchorArea > 0 )
	{
		line1 += va( "  from anchor %d", anchorArea );
	}
	if( mode == 8 )
	{
		const idAAS* const tracked = gameLocal.tacticalNgram.GetTrackedAAS();
		if( tracked != NULL && tracked != static_cast<const idAAS*>( aas ) )
		{
			line1 += "  (regions belong to another AAS)";
		}
		else
		{
			const int targetEntNum = gameLocal.tacticalNgram.GetPrimaryTargetEntityNum();
			aiNgramLoopInfo_t loopInfo;
			if( targetEntNum >= 0 && gameLocal.tacticalNgram.DetectLoop( targetEntNum, loopInfo ) )
			{
				line1 += va( "  target %d loop %d (%dx)", targetEntNum, loopInfo.cycleLen, loopInfo.repeats );
			}
			else if( targetEntNum >= 0 )
			{
				line1 += va( "  target %d", targetEntNum );
			}
			else
			{
				line1 += "  no target";
			}
		}
		if( !ai_tacticalNgram.GetBool() )
		{
			line1 += " (ai_tacticalNgram 0)";
		}
	}
	line2.Format( "problems %d  lines %d  reselect %d ms%s", ( int )result.problems.size(), lines.Num(), reselectMs, aasVis_live.GetBool() ? "  live" : "" );
	if( result.summary.dropped > 0 )
	{
		line2 += va( "  (dropped %lld past the cap)", ( long long )result.summary.dropped );
	}
	if( fillHandle != -1 )
	{
		line2 += va( "  fills %d areas %d verts %d ms", fillAreas, fillVerts, fillMs );
		if( fillCutAreas > 0 )
		{
			line2 += va( " (cut: %d farther areas past aasVis_fillMaxVerts)", fillCutAreas );
		}
	}
	if( problemCursor >= 0 && problemCursor < ( int )result.problems.size() )
	{
		const aasvis::Problem& problem = result.problems[problemCursor];
		line2 += va( "  #%d %s area %d", problemCursor, aasvis::KindName( problem.kind ), problem.area );
	}
	// top left of the view, left-justified ( axis[1] points left )
	const idVec3 at = eye + axis[0] * 48.0f + axis[1] * 27.0f + axis[2] * 15.0f;
	gameRenderWorld->DrawText( line1.c_str(), at, 0.025f, colorWhite, axis, 0 );
	gameRenderWorld->DrawText( line2.c_str(), at - axis[2] * 1.4f, 0.025f, colorWhite, axis, 0 );
}

/*
================
idAASVis::Frame
================
*/
void idAASVis::Frame( const idVec3& origin )
{
	if( !ready )
	{
		return;
	}
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( player == NULL )
	{
		return;
	}

	// what changed
	if( aasVis_flags.IsModified() || aasVis_live.IsModified() )
	{
		Analyze();
		if( !ready )
		{
			return;
		}
	}
	else if( aasVis_live.GetBool() && gameLocal.time - selectTime >= 1000 )
	{
		const int hash = LiveHash();
		if( hash != liveHash )
		{
			Analyze();
			if( !ready )
			{
				return;
			}
		}
		selectValid = false;
	}
	if( aasVis_mode.IsModified() || ( aasVis_mode.GetInteger() == 6 && aasVis_other.IsModified() ) )
	{
		aasVis_mode.ClearModified();
		aasVis_other.ClearModified();
		ColorAreas();
	}
	else if( aasVis_mode.GetInteger() == 8 )
	{
		const uint32 rev = gameLocal.tacticalNgram.GetUpdateRev();
		if( rev != lastNgramRev || gameLocal.time - lastNgramRefreshTime >= 1500 || gameLocal.time < lastNgramRefreshTime )
		{
			ColorAreas();
			selectValid = false;
			lastNgramRefreshTime = gameLocal.time;
			lastNgramRev = rev;
		}
	}
	if( aasVis_radius.IsModified() || aasVis_band.IsModified() || aasVis_cluster.IsModified() || aasVis_area.IsModified() ||
			aasVis_reach.IsModified() || aasVis_maxLines.IsModified() || aasVis_maxLabels.IsModified() ||
			aasVis_fills.IsModified() || aasVis_fillRadius.IsModified() || aasVis_fillAlpha.IsModified() || aasVis_fillMaxVerts.IsModified() )
	{
		aasVis_fills.ClearModified();
		aasVis_fillRadius.ClearModified();
		aasVis_fillAlpha.ClearModified();
		aasVis_fillMaxVerts.ClearModified();
		fillValid = false;
		aasVis_radius.ClearModified();
		aasVis_band.ClearModified();
		aasVis_cluster.ClearModified();
		aasVis_area.ClearModified();
		aasVis_reach.ClearModified();
		aasVis_maxLines.ClearModified();
		aasVis_maxLabels.ClearModified();
		selectValid = false;
	}
	const float moveLimit = Max( 64.0f, aasVis_radius.GetFloat() * 0.125f );
	if( !selectValid || ( origin - selectOrigin ).LengthSqr() > moveLimit * moveLimit )
	{
		Reselect( origin );
		UpdateFill( origin );
	}

	// the kept lines, every frame, in the palette scaled for the tone map
	const bool depthTest = aasVis_depthTest.GetBool();
	const float brightness = aasVis_brightness.GetFloat();
	idVec4 palette[VC_NUM];
	for( int i = 0; i < VC_NUM; i++ )
	{
		palette[i].Set( aasVisPalette[i]->x * brightness, aasVisPalette[i]->y * brightness, aasVisPalette[i]->z * brightness, 1.0f );
	}
	for( int i = 0; i < lines.Num(); i++ )
	{
		const aasVisLine_t& line = lines[i];
		gameRenderWorld->DebugLine( palette[ line.color ], line.start, line.end, 0, depthTest );
	}
	for( int i = 1; i < routeLine.Num(); i++ )
	{
		gameRenderWorld->DebugLine( haveGap ? palette[VC_RED] : palette[VC_MAGENTA], routeLine[i - 1] + idVec3( 0, 0, 4 ), routeLine[i] + idVec3( 0, 0, 4 ), 0, false );
	}
	const idMat3& axis = player->viewAxis;
	for( int i = 0; i < labels.Num(); i++ )
	{
		gameRenderWorld->DrawText( labels[i].text, labels[i].origin, 0.12f, colorWhite, axis, 1, 0, depthTest );
	}
	if( aasVis_status.GetBool() )
	{
		// the view's axis: a player's viewAxis is his body's, yaw only, and looking down it put the lines above the view
		DrawStatus( player->GetEyePosition(), player->viewAngles.ToMat3() );
	}
}

/*
================
idAASVis::Command
================
*/
void idAASVis::Command( const idCmdArgs& args )
{
	if( !ready )
	{
		gameLocal.Printf( "aasVis: the file could not be analyzed\n" );
		return;
	}
	const char* cmd = args.Argv( 1 );
	if( idStr::Icmp( cmd, "route" ) == 0 )
	{
		CmdRoute( args );
	}
	else if( idStr::Icmp( cmd, "area" ) == 0 )
	{
		CmdArea( args );
	}
	else if( idStr::Icmp( cmd, "types" ) == 0 )
	{
		CmdTypes( args );
	}
	else if( idStr::Icmp( cmd, "problems" ) == 0 )
	{
		CmdProblems( args );
	}
	else if( idStr::Icmp( cmd, "goto" ) == 0 || idStr::Icmp( cmd, "next" ) == 0 || idStr::Icmp( cmd, "prev" ) == 0 )
	{
		const int num = ( int )result.problems.size();
		if( idStr::Icmp( cmd, "goto" ) == 0 && args.Argc() > 2 && !idStr::IsNumeric( args.Argv( 2 ) ) )
		{
			const char* what = args.Argv( 2 );
			if( idStr::Icmp( what, "gap" ) == 0 && haveGap )
			{
				CmdGoto( gapPos[0], "the gap" );
			}
			else if( ( idStr::Icmp( what, "a" ) == 0 || idStr::Icmp( what, "b" ) == 0 ) && routeSet[ what[0] == 'b' || what[0] == 'B' ] )
			{
				CmdGoto( routePos[ what[0] == 'b' || what[0] == 'B' ], what );
			}
			else
			{
				gameLocal.Printf( "aasVis goto: no %s marked\n", what );
			}
			return;
		}
		if( num == 0 )
		{
			gameLocal.Printf( "aasVis: no problems\n" );
			return;
		}
		if( idStr::Icmp( cmd, "goto" ) == 0 )
		{
			problemCursor = ( args.Argc() > 2 ) ? atoi( args.Argv( 2 ) ) : Max( 0, problemCursor );
		}
		else
		{
			problemCursor = ( idStr::Icmp( cmd, "next" ) == 0 ) ? problemCursor + 1 : problemCursor - 1;
		}
		problemCursor = ( ( problemCursor % num ) + num ) % num;
		const aasvis::Problem& problem = result.problems[problemCursor];
		gameLocal.Printf( "aasVis #%d: %s level %d score %.9g area %d at ( %.9g %.9g %.9g ) count %d floor %.9g other %d value %.9g\n", problemCursor,
						  aasvis::KindName( problem.kind ), ( int )problem.level, problem.score, problem.area, problem.pos.x, problem.pos.y, problem.pos.z,
						  ( int )problem.count, problem.floor, ( int )problem.other, problem.value );
		// back as far as a component's problem is wide, so a large island is seen whole ( the core's rule, the editor's too )
		CmdGoto( idVec3( problem.pos.x, problem.pos.y, problem.pos.z ), aasvis::KindName( problem.kind ), ( float )aasvis::ShowDistance( problem.kind, problem.floor ) );
	}
	else if( idStr::Icmp( cmd, "dump" ) == 0 )
	{
		CmdDump( args );
	}
	else if( idStr::Icmp( cmd, "pts" ) == 0 )
	{
		CmdPts( args );
	}
	else if( idStr::Icmp( cmd, "monster" ) == 0 )
	{
		CmdMonster( args );
	}
	else if( idStr::Icmp( cmd, "anchor" ) == 0 )
	{
		CmdAnchor( args );
	}
	else if( idStr::Icmp( cmd, "refresh" ) == 0 )
	{
		Analyze();
	}
	else if( idStr::Icmp( cmd, "stats" ) == 0 )
	{
		gameLocal.Printf( "aasVis stats %s: analyze %d ms, reselect last %d ms max %d ms count %d, areas drawn %d, lines %d, labels %d, fills %d areas %d verts %d ms (cut %d areas), view bytes %lld\n",
						  typeName.c_str(), analyzeMs, reselectMs, reselectMaxMs, reselectCount, selectedAreas, lines.Num(), labels.Num(), fillAreas, fillVerts, fillMs, fillCutAreas, ( long long )Bytes() );
		gameLocal.Printf( "aasVis stats %s: problems %d (dropped %lld past the cap of %d), mode 5 from %s\n", typeName.c_str(), ( int )result.problems.size(),
						  ( long long )result.summary.dropped, ( int )aasvis::Options().maxProblems, ( anchorArea > 0 ) ? va( "anchor area %d (aasVis anchor; the problems stay the main set's)", anchorArea ) : "the main set" );
		if( fillEntity.hModel != NULL )
		{
			const idBounds b = fillEntity.hModel->Bounds();
			const idMaterial* m = ( fillEntity.hModel->NumSurfaces() > 0 ) ? fillEntity.hModel->Surface( 0 )->shader : NULL;
			gameLocal.Printf( "aasVis stats fills: handle %d, %d surfaces, bounds ( %.0f %.0f %.0f ) ( %.0f %.0f %.0f ), material %s stages %d coverage %d drawn %d sort %.1f\n",
							  fillHandle, fillEntity.hModel->NumSurfaces(), b[0].x, b[0].y, b[0].z, b[1].x, b[1].y, b[1].z, m ? m->GetName() : "-",
							  m ? m->GetNumStages() : 0, m ? ( int )m->Coverage() : -1, m ? ( int )m->IsDrawn() : 0, m ? m->GetSort() : 0.0f );
		}
	}
	else if( idStr::Icmp( cmd, "view" ) == 0 )
	{
		View( args );
		selectValid = false;
	}
	else
	{
		gameLocal.Printf( "aasVis: unknown command %s (aasVis alone lists them)\n", cmd );
	}
}

/*
================
idAASVis::View

  an exact pose for pictures: the eye at x y z, yaw and pitch, noclip and god
================
*/
void idAASVis::View( const idCmdArgs& args )
{
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( player == NULL || args.Argc() < 7 )
	{
		gameLocal.Printf( "usage: aasVis view <x> <y> <z> <yaw> <pitch>\n" );
		return;
	}
	player->godmode = true;
	player->noclip = true;
	idVec3 origin( atof( args.Argv( 2 ) ), atof( args.Argv( 3 ) ), atof( args.Argv( 4 ) ) );
	origin.z -= pm_normalviewheight.GetFloat() - 0.25f;
	player->Teleport( origin, idAngles( atof( args.Argv( 6 ) ), atof( args.Argv( 5 ) ), 0.0f ), NULL );
}

/*
================
idAASVis::CmdGoto

  noclip and god, the eye distance u above the point and distance u back along the view's yaw, looking down at 45
  degrees; a wall or a ceiling on the way there brings the eye nearer, looking at the point
================
*/
void idAASVis::CmdGoto( const idVec3& point, const char* what, float distance )
{
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( player == NULL )
	{
		return;
	}
	player->godmode = true;
	player->noclip = true;
	// the eye where the 45 degree pose wants it, or short of the first wall or ceiling on the way there ( indoors )
	const idVec3 forward = idAngles( 0.0f, player->viewAngles.yaw, 0.0f ).ToForward();
	const idVec3 start = point + idVec3( 0.0f, 0.0f, 8.0f );
	const idVec3 want = point - forward * distance + idVec3( 0.0f, 0.0f, distance );
	trace_t trace;
	gameLocal.clip.TracePoint( trace, start, want, MASK_SOLID, player );
	idVec3 eye = start + ( want - start ) * ( trace.fraction * 0.85f );
	idAngles angles( 45.0f, player->viewAngles.yaw, 0.0f );
	const idVec3 look = point - eye;
	if( look.LengthSqr() > 16.0f * 16.0f )
	{
		angles = look.ToAngles();
		angles.roll = 0.0f;
	}
	idVec3 origin = eye;
	origin.z -= pm_normalviewheight.GetFloat() - 0.25f;
	player->Teleport( origin, angles, NULL );
	selectValid = false;
	gameLocal.Printf( "aasVis: at %s ( %.0f %.0f %.0f ) from %.0f u, noclip and god on\n", what, point.x, point.y, point.z, ( eye - point ).Length() );
}

/*
================
AASVis_Usable

  the router's rule ( AAS_routing.cpp, UpdateAreaRoutingCache ): the reach's type and the start area's travel flags
  within the mask
================
*/
static bool AASVis_Usable( const idAASFile* file, int travelType, int fromAreaNum, unsigned int mask )
{
	return ( ( unsigned int )travelType & ~mask ) == 0 && ( ( unsigned int )file->GetArea( fromAreaNum ).travelFlags & ~mask ) == 0;
}

/*
================
idAASVis::CmdRoute
================
*/
void idAASVis::CmdRoute( const idCmdArgs& args )
{
	idPlayer* player = gameLocal.GetLocalPlayer();
	const char* what = args.Argv( 2 );
	if( player == NULL )
	{
		return;
	}
	if( idStr::Icmp( what, "a" ) == 0 || idStr::Icmp( what, "b" ) == 0 )
	{
		const int k = ( what[0] == 'b' || what[0] == 'B' );
		routePos[k] = player->GetPhysics()->GetOrigin();
		routeArea[k] = aas->PointReachableAreaNum( routePos[k], aas->DefaultSearchBounds(), ( mask & TFL_FLY ) ? ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) : AREA_REACHABLE_WALK );
		routeSet[k] = true;
		gameLocal.Printf( "aasVis route %s: area %d at ( %.0f %.0f %.0f )\n", k ? "b" : "a", routeArea[k], routePos[k].x, routePos[k].y, routePos[k].z );
		return;
	}
	if( idStr::Icmp( what, "go" ) != 0 )
	{
		gameLocal.Printf( "usage: aasVis route a | b | go [force]\n" );
		return;
	}
	if( !routeSet[0] || !routeSet[1] || routeArea[0] <= 0 || routeArea[1] <= 0 )
	{
		gameLocal.Printf( "aasVis route: mark a and b first, each on an area (route a, route b)\n" );
		return;
	}
	const bool force = ( args.Argc() > 3 && idStr::Icmp( args.Argv( 3 ), "force" ) == 0 );
	routeLine.SetNum( 0 );
	haveGap = false;

	// the routing cache the ask can fill: the larger cluster of the two, areas squared x 4 B
	long long cacheKB = 0;
	for( int k = 0; k < 2; k++ )
	{
		const int cluster = file->GetArea( routeArea[k] ).cluster;
		if( cluster > 0 && cluster < file->GetNumClusters() )
		{
			const long long n = file->GetCluster( cluster ).numReachableAreas;
			cacheKB = Max( cacheKB, ( n * n * 4 ) >> 10 );
		}
	}
	gameLocal.Printf( "aasVis route: areas %d -> %d, flags %u, the larger cluster's routing cache %lld KB\n", routeArea[0], routeArea[1], mask, cacheKB );
	const bool askRouter = ( cacheKB <= aasVis_routeMaxKB.GetInteger() || force );
	if( !askRouter )
	{
		gameLocal.Printf( "aasVis route: over aasVis_routeMaxKB %d KB: the router is not asked ('aasVis route go force' asks it); the floods answer\n", aasVis_routeMaxKB.GetInteger() );
	}

	int areaNum = routeArea[0];
	idVec3 org = routePos[0];
	int total = 0, hops = 0;
	routeLine.Append( org );
	idList<byte> seen;
	seen.AssureSize( file->GetNumAreas(), 0 );
	while( askRouter && areaNum != routeArea[1] && hops < 100000 )
	{
		int travelTime = 0;
		uint32 reachId = AAS_REACH_NONE;
		aasReachInfo_t reachInfo;
		if( !aas->RouteToGoalAreaId( areaNum, org, routeArea[1], mask, travelTime, reachId ) || reachId == AAS_REACH_NONE || !aas->GetReachabilityInfo( reachId, reachInfo ) || seen[areaNum] )
		{
			break;
		}
		seen[areaNum] = 1;
		if( hops == 0 )
		{
			total = travelTime;
		}
		routeLine.Append( reachInfo.start );
		routeLine.Append( reachInfo.end );
		areaNum = reachInfo.toAreaNum;
		org = reachInfo.end;
		hops++;
	}
	if( areaNum == routeArea[1] )
	{
		routeLine.Append( routePos[1] );
		routeText = va( "route %d hops, time %d", hops, total );
		gameLocal.Printf( "aasVis route: arrived after %d hops, time %d (as aasRoute %d %d %u)\n", hops, total, routeArea[0], routeArea[1], mask );
		return;
	}

	// no route: a's forward flood and b's backward flood, and the nearest pair between them ( the gap to author )
	const int numAreas = file->GetNumAreas();
	idList<byte> mark;
	mark.AssureSize( numAreas, 0 );
	idList<int> queue;
	queue.Resize( numAreas );	// an area joins a side's queue once: sized first, not grown 16 at a time
	for( int side = 0; side < 2; side++ )
	{
		const byte bit = ( byte )( 1 << side );
		queue.SetNum( 0 );
		queue.Append( routeArea[side] );
		mark[routeArea[side]] |= bit;
		for( int q = 0; q < queue.Num(); q++ )
		{
			const int curArea = queue[q];
			if( file->HasFlatReach() )
			{
				if( side == 0 )
				{
					const aasReachHot_t* const reachHot = file->GetReachHotPtr();
					const uint32 rBegin = file->GetAreaReachBegin( curArea );
					const uint32 rEnd = file->GetAreaReachEnd( curArea );
					for( uint32 rid = rBegin; rid < rEnd; rid++ )
					{
						const aasReachHot_t& hot = reachHot[rid];
						const int next = hot.toAreaNum;
						const int effType = aas->EffectiveReachTravelType( rid, hot.travelType );
						if( !( mark[next] & bit ) && AASVis_Usable( file, effType, hot.fromAreaNum, mask ) )
						{
							mark[next] |= bit;
							queue.Append( next );
						}
					}
				}
				else
				{
					const aasRevReachHot_t* const revHot = file->GetRevReachHotPtr();
					const uint32 revBegin = file->GetAreaRevReachBegin( curArea );
					const uint32 revEnd = file->GetAreaRevReachEnd( curArea );
					for( uint32 rIdx = revBegin; rIdx < revEnd; rIdx++ )
					{
						const aasRevReachHot_t& rev = revHot[rIdx];
						const int next = rev.fromAreaNum;
						const int effType = aas->EffectiveReachTravelType( rev.reachId, rev.travelType );
						if( !( mark[next] & bit ) && AASVis_Usable( file, effType, rev.fromAreaNum, mask ) )
						{
							mark[next] |= bit;
							queue.Append( next );
						}
					}
				}
			}
			else
			{
				const aasArea_t& area = file->GetArea( curArea );
				for( const idReachability* reach = side ? area.legacyRevReach : area.legacyReach; reach != NULL; reach = side ? reach->rev_next : reach->next )
				{
					const int next = side ? reach->fromAreaNum : reach->toAreaNum;
					if( !( mark[next] & bit ) && AASVis_Usable( file, reach->travelType, reach->fromAreaNum, mask ) )
					{
						mark[next] |= bit;
						queue.Append( next );
					}
				}
			}
		}
	}
	if( mark[routeArea[1]] & 1 )
	{
		// the router was not asked ( or found no way, which the floods contradict ): a route exists under the flags
		int fromA = 0;
		for( int i = 1; i < numAreas; i++ )
		{
			fromA += ( mark[i] & 1 ) ? 1 : 0;
		}
		routeLine.SetNum( 0 );
		gameLocal.Printf( "aasVis route: the floods meet: a reaches b under flags %u (a reaches %d areas)%s\n", mask, fromA, askRouter ? "; the router found no route: a fault" : "; the router was not asked" );
		return;
	}
	// b's side on the grid's cells; each of a's floor areas looks out to 4 cells round its own
	float best = idMath::INFINITUM;
	int bestPair[2] = { 0, 0 };
	for( int i = 1; i < numAreas; i++ )
	{
		if( !( mark[i] & 1 ) || result.areas[i].floor <= 0.0 )
		{
			continue;
		}
		const idVec3 p = AreaPoint( i );
		const int cx = idMath::ClampInt( 0, gridSize[0] - 1, ( int )( ( p.x - gridMin.x ) / gridCell ) );
		const int cy = idMath::ClampInt( 0, gridSize[1] - 1, ( int )( ( p.y - gridMin.y ) / gridCell ) );
		for( int y = Max( 0, cy - 4 ); y <= Min( gridSize[1] - 1, cy + 4 ); y++ )
		{
			for( int x = Max( 0, cx - 4 ); x <= Min( gridSize[0] - 1, cx + 4 ); x++ )
			{
				const int c = y * gridSize[0] + x;
				for( int k = cellFirst[c]; k < cellFirst[c + 1]; k++ )
				{
					const int j = cellAreas[k];
					if( ( mark[j] & 2 ) && !( mark[j] & 1 ) && result.areas[j].floor > 0.0 )
					{
						const float d = ( AreaPoint( j ) - p ).LengthSqr();
						if( d < best )
						{
							best = d;
							bestPair[0] = i;
							bestPair[1] = j;
						}
					}
				}
			}
		}
	}
	int fromA = 0, toB = 0;
	for( int i = 1; i < numAreas; i++ )
	{
		fromA += ( mark[i] & 1 ) ? 1 : 0;
		toB += ( mark[i] & 2 ) ? 1 : 0;
	}
	if( bestPair[0] == 0 )
	{
		gameLocal.Printf( "aasVis route: no route; a reaches %d areas, %d reach b; no pair of them within 4 cells (%d u)\n", fromA, toB, 4 * gridCell );
		return;
	}
	haveGap = true;
	gapPos[0] = AreaPoint( bestPair[0] );
	gapPos[1] = AreaPoint( bestPair[1] );
	routeLine.SetNum( 0 );
	routeLine.Append( gapPos[0] );
	routeLine.Append( gapPos[1] );
	gameLocal.Printf( "aasVis route: no route; a reaches %d areas, %d reach b; the nearest pair: area %d ( %.0f %.0f %.0f ) to area %d ( %.0f %.0f %.0f ), %.0f u apart (aasVis goto gap)\n",
					  fromA, toB, bestPair[0], gapPos[0].x, gapPos[0].y, gapPos[0].z, bestPair[1], gapPos[1].x, gapPos[1].y, gapPos[1].z, idMath::Sqrt( best ) );
}

/*
================
idAASVis::CmdArea
================
*/
void idAASVis::CmdArea( const idCmdArgs& args )
{
	idPlayer* player = gameLocal.GetLocalPlayer();
	const char* what = args.Argv( 2 );
	int areaNum = 0;
	if( idStr::Icmp( what, "off" ) == 0 || idStr::Icmp( what, "0" ) == 0 )
	{
		aasVis_area.SetInteger( 0 );
		return;
	}
	if( idStr::Icmp( what, "here" ) == 0 || what[0] == '\0' )
	{
		if( player == NULL )
		{
			return;
		}
		// what the eye looks at, else where the player stands; a walk area first, an air area only under a fly mask ( an
		// air area holds any point above a floor ). The view's axis: a player's viewAxis is his body's, yaw only, and the
		// trace along it ran level past what he looked at
		trace_t trace;
		const idVec3 eye = player->GetEyePosition();
		gameLocal.clip.TracePoint( trace, eye, eye + player->viewAngles.ToForward() * 8192.0f, MASK_SOLID, player );
		const idVec3 points[2] = { trace.endpos + idVec3( 0, 0, 1 ), player->GetPhysics()->GetOrigin() };
		const int flags[2] = { AREA_REACHABLE_WALK, ( ( mask & TFL_FLY ) != 0 ) ? ( int )AREA_REACHABLE_FLY : 0 };
		for( int p = ( trace.fraction < 1.0f ) ? 0 : 1; p < 2 && areaNum <= 0; p++ )
		{
			for( int f = 0; f < 2 && areaNum <= 0; f++ )
			{
				if( flags[f] != 0 )
				{
					areaNum = aas->PointReachableAreaNum( points[p], aas->DefaultSearchBounds(), flags[f] );
					if( areaNum > 0 )
					{
						gameLocal.Printf( "aasVis area: %s area at ( %.0f %.0f %.0f ), %s\n", ( f == 0 ) ? "the walk" : "the fly", points[p].x, points[p].y, points[p].z,
										  ( p == 0 ) ? "where the eye looks" : "where the player stands" );
					}
				}
			}
		}
	}
	else
	{
		areaNum = atoi( what );
	}
	if( areaNum <= 0 || areaNum >= file->GetNumAreas() )
	{
		gameLocal.Printf( "aasVis area: no area %s\n", what );
		return;
	}
	aasVis_area.SetInteger( areaNum );
	const aasArea_t& area = file->GetArea( areaNum );
	const aasvis::AreaOut& out = result.areas[areaNum];
	int types[3] = { 0, 0, 0 };	// walk, fly, other
	if( file->HasFlatReach() )
	{
		const aasReachHot_t* const reachHot = file->GetReachHotPtr();
		const uint32 rBegin = file->GetAreaReachBegin( areaNum );
		const uint32 rEnd = file->GetAreaReachEnd( areaNum );
		for( uint32 rid = rBegin; rid < rEnd; rid++ )
		{
			const int effType = aas->EffectiveReachTravelType( rid, reachHot[rid].travelType );
			types[ ( effType == TFL_WALK ) ? 0 : ( ( effType & TFL_FLY ) ? 1 : 2 ) ]++;
		}
	}
	else
	{
		for( const idReachability* reach = area.legacyReach; reach != NULL; reach = reach->next )
		{
			types[ ( reach->travelType == TFL_WALK ) ? 0 : ( ( reach->travelType & TFL_FLY ) ? 1 : 2 ) ]++;
		}
	}
	const idVec3 p = AreaPoint( areaNum );
	gameLocal.Printf( "aasVis area %d: flags %d contents %d cluster %d travel flags %d%s\n", areaNum, area.flags, area.contents, area.cluster, area.travelFlags,
					  ( area.travelFlags & TFL_INVALID ) ? " (taken out now)" : "" );
	gameLocal.Printf( "  out %d (walk %d, fly %d, other %d) in %d; comp %d compAll %d; class %s (all reaches: %s%s); layer %d split %d\n", ( int )out.out, types[0], types[1], types[2], ( int )out.in,
					  comps.comp[areaNum], ( int )out.compAll, aasVisClassNames[ out.cls + 1 ], aasVisClassNames[ out.clsAll + 1 ],
					  ( anchorArea > 0 ) ? va( "; from anchor %d: %s", anchorArea, aasVisClassNames[ cls[areaNum] + 1 ] ) : "", ( int )out.layer, ( int )out.split );
	gameLocal.Printf( "  floor %.0f u^2 at ( %.0f %.0f %.0f ), z %.0f .. %.0f\n", out.floor, p.x, p.y, p.z, out.zmin, out.zmax );
	for( int i = 0; i < ( int )result.problems.size(); i++ )
	{
		const aasvis::Problem& problem = result.problems[i];
		if( problem.area == areaNum )
		{
			gameLocal.Printf( "  problem #%d: %s level %d\n", i, aasvis::KindName( problem.kind ), ( int )problem.level );
		}
	}
}

/*
================
idAASVis::CmdTypes

  one line a loaded type, as K2's portal summary
================
*/
void idAASVis::CmdTypes( const idCmdArgs& args )
{
	for( int i = 0; i < gameLocal.NumAAS(); i++ )
	{
		idAASLocal* other = static_cast<idAASLocal*>( gameLocal.GetAAS( i ) );
		if( other == NULL || other->file == NULL )
		{
			continue;
		}
		const int startTime = Sys_Milliseconds();
		aasvis::Data otherData;
		aasvis::Result otherResult;
		const aasvis::Data* d = &data;
		const aasvis::Result* r = &result;
		if( other != aas )
		{
			aasVisFill_t how;
			AASVis_InitFill( how );
			how.mapFile = gameLocal.GetLoadedMap();
			how.cacheKB = ( unsigned int )cvarSystem->GetCVarInteger( "aas_routingCacheKB" );
			how.listFly = ( mask & TFL_FLY ) != 0;
			AASVis_FillData( other->file, AASVis_MapName( gameLocal.GetMapName() ), other->file->GetSettings().fileExtension, other->file->GetCRC(), how, otherData );
			aasvis::Options options;
			options.mask = mask;	// every line under the view's flags, as the shown type's
			std::string err;
			if( !aasvis::Analyze( otherData, options, otherResult, &err ) )
			{
				gameLocal.Printf( "aasVis type %s: %s\n", gameLocal.GetAASName( i ), err.c_str() );
				continue;
			}
			d = &otherData;
			r = &otherResult;
		}
		const aasvis::Summary& s = r->summary;
		gameLocal.Printf( "aasVis type %s: areas %lld floor %lld reaches %lld maxOut %lld (area %lld) clusters %lld comps %lld main %lld islands %lld traps %lld entryOnly %lld seams %lld highSteps %lld nearCap %lld airLeaves %lld problems %lld (errors %lld warnings %lld infos %lld) dropped %lld%s\n",
						  gameLocal.GetAASName( i ), ( long long )s.areas, ( long long )s.floorAreas, ( long long )s.reaches, ( long long )s.maxOut, ( long long )s.maxOutArea,
						  ( long long )s.clusters, ( long long )s.comps, ( long long )s.mainAreas, ( long long )s.islands, ( long long )s.traps, ( long long )s.entryOnly,
						  ( long long )s.seamGaps, ( long long )s.highSteps, ( long long )s.nearCap, ( long long )s.airLeaves, ( long long )s.problems,
						  ( long long )s.errors, ( long long )s.warnings, ( long long )s.infos, ( long long )s.dropped, ( other == aas ) ? "" : va( "; %d ms", Sys_Milliseconds() - startTime ) );
		( void )d;
	}
}

/*
================
idAASVis::CmdProblems
================
*/
void idAASVis::CmdProblems( const idCmdArgs& args )
{
	const int num = ( int )result.problems.size();
	const int show = Min( num, ( args.Argc() > 2 ) ? atoi( args.Argv( 2 ) ) : 20 );
	gameLocal.Printf( "aasVis %s: %d problems under flags %s (%u), dropped %lld past the cap; the main set's%s\n", typeName.c_str(), num, maskSource.c_str(), mask,
					  ( long long )result.summary.dropped, ( anchorArea > 0 ) ? va( " (the anchor, area %d, changes mode 5 only)", anchorArea ) : "" );
	for( int i = 0; i < show; i++ )
	{
		const aasvis::Problem& problem = result.problems[i];
		gameLocal.Printf( "  #%d %s level %d score %.9g area %d at ( %.0f %.0f %.0f ) count %d floor %.0f other %d value %.9g\n", i, aasvis::KindName( problem.kind ),
						  ( int )problem.level, problem.score, problem.area, problem.pos.x, problem.pos.y, problem.pos.z, ( int )problem.count, problem.floor, ( int )problem.other, problem.value );
	}
}

/*
================
AASVis_WriteText
================
*/
static bool AASVis_WriteText( const idStr& name, const std::string& text )
{
	// inside the save path only: a name ( from the console, or from the map's name ) with a parent step, a drive or a
	// leading slash is refused, since the file system joins it to the save path as it is
	if( name.IsEmpty() || name.Find( ".." ) >= 0 || name.Find( ':' ) >= 0 || name[0] == '/' || name[0] == '\\' )
	{
		gameLocal.Printf( "aasVis: not written: '%s' is not a name inside the save path (no '..', drive or leading slash)\n", name.c_str() );
		return false;
	}
	idFile* f = fileSystem->OpenFileWrite( name, "fs_savepath" );
	if( f == NULL )
	{
		gameLocal.Printf( "aasVis: cannot write %s\n", name.c_str() );
		return false;
	}
	const int wrote = f->Write( text.c_str(), ( int )text.size() );
	fileSystem->CloseFile( f );
	if( wrote != ( int )text.size() )
	{
		gameLocal.Printf( "aasVis: %s not written whole\n", name.c_str() );
		return false;
	}
	gameLocal.Printf( "aasVis: wrote %s (%d B)\n", fileSystem->RelativePathToOSPath( name, "fs_savepath" ), ( int )text.size() );
	return true;
}

/*
================
idAASVis::CmdDump

  the core's CSV columns, the same as the offline tool's dump
================
*/
void idAASVis::CmdDump( const idCmdArgs& args )
{
	const char* what = args.Argv( 2 );
	const bool areas = ( idStr::Icmp( what, "areas" ) == 0 );
	if( !areas && idStr::Icmp( what, "problems" ) != 0 )
	{
		gameLocal.Printf( "usage: aasVis dump areas | problems [file]\n" );
		return;
	}
	idStr name = ( args.Argc() > 3 ) ? args.Argv( 3 ) : va( "aasvis/%s.%s.%s.csv", data.map.c_str(), typeName.c_str(), what );
	name.BackSlashesToSlashes();
	std::string text;
	auto sink = [&text]( const char* s, size_t n )
	{
		text.append( s, n );
	};
	if( areas )
	{
		aasvis::WriteAreasCsv( data, result, sink );
		if( anchorArea > 0 )
		{
			// anchored: one column more, anchorCls, the class from the anchor ( mode 5 ); cls stays the main set's, and
			// without an anchor the file is the offline tool's
			std::string withAnchor;
			withAnchor.reserve( text.size() + text.size() / 8 );
			size_t at = 0;
			for( size_t row = 0; at < text.size(); row++ )
			{
				const size_t nl = text.find( '\n', at );
				const size_t end = ( nl == std::string::npos ) ? text.size() : nl;
				withAnchor.append( text, at, end - at );
				withAnchor += ( row == 0 ) ? std::string( ",anchorCls" ) : "," + std::to_string( ( row < cls.size() ) ? ( int )cls[row] : -1 );
				withAnchor += '\n';
				at = end + 1;
			}
			text.swap( withAnchor );
		}
	}
	else
	{
		aasvis::WriteProblemsCsv( result, sink );
	}
	AASVis_WriteText( name, text );
}

/*
================
idAASVis::CmdPts

  a point file for the editor's Load Point File: a problem's area outline and a post up from its point, or the
  route ( or the gap ) as a line
================
*/
void idAASVis::CmdPts( const idCmdArgs& args )
{
	const char* what = args.Argv( 2 );
	idStr text;
	idStr name;
	if( idStr::Icmp( what, "route" ) == 0 )
	{
		if( routeLine.Num() < 2 )
		{
			gameLocal.Printf( "aasVis pts: no route (aasVis route go)\n" );
			return;
		}
		for( int i = 0; i < routeLine.Num(); i++ )
		{
			text += va( "%.9g %.9g %.9g\n", routeLine[i].x, routeLine[i].y, routeLine[i].z );
		}
		name = va( "maps/%s_aasvis_route.pts", data.map.c_str() );
	}
	else
	{
		if( what[0] != '\0' && !idStr::IsNumeric( what ) )
		{
			gameLocal.Printf( "usage: aasVis pts <problem number> | route\n" );
			return;
		}
		const int i = ( what[0] != '\0' ) ? atoi( what ) : problemCursor;
		if( i < 0 || i >= ( int )result.problems.size() )
		{
			gameLocal.Printf( "aasVis pts: no problem #%s\n", what );
			return;
		}
		const aasvis::Problem& problem = result.problems[i];
		const idVec3 p( problem.pos.x, problem.pos.y, problem.pos.z );
		text += va( "%.9g %.9g %.9g\n", p.x, p.y, p.z + 256.0f );
		text += va( "%.9g %.9g %.9g\n", p.x, p.y, p.z );
		// the area's floor ( and ladder ) polygons as the core chained them ( data.floors ), each closed: the file's edge
		// signs are not reliable after Optimize ( stock fault E-K5-1 ), so walking them bent most outlines
		for( const aasvis::Floor& floor : data.floors )
		{
			if( floor.area != problem.area || floor.count == 0 )
			{
				continue;
			}
			for( uint32_t k = 0; k <= floor.count; k++ )
			{
				const aasvis::Vec3& v = data.vertices[ data.floorVerts[ floor.first + ( k % floor.count ) ] ];
				text += va( "%.9g %.9g %.9g\n", v.x, v.y, v.z );
			}
		}
		name = va( "maps/%s_aasvis%d.pts", data.map.c_str(), i );
	}
	AASVis_WriteText( name, std::string( text.c_str() ) );
}

/*
================
idAASVis::CmdMonster

  the travel flags of a monster: the one the eye looks at, or by name; off = the walking monsters' again
================
*/
void idAASVis::CmdMonster( const idCmdArgs& args )
{
	const char* what = args.Argv( 2 );
	if( idStr::Icmp( what, "off" ) == 0 )
	{
		aasVisMaskSource.Clear();
		aasVis_flags.SetString( "walk" );
		return;
	}
	idEntity* ent = NULL;
	if( idStr::Icmp( what, "look" ) == 0 || what[0] == '\0' )
	{
		idPlayer* player = gameLocal.GetLocalPlayer();
		if( player == NULL )
		{
			return;
		}
		trace_t trace;
		const idVec3 eye = player->GetEyePosition();
		gameLocal.clip.TracePoint( trace, eye, eye + player->viewAngles.ToForward() * 8192.0f, MASK_SHOT_BOUNDINGBOX, player );	// the view's, as area here
		if( trace.fraction < 1.0f && trace.c.entityNum >= 0 && trace.c.entityNum < MAX_GENTITIES )
		{
			ent = gameLocal.entities[ trace.c.entityNum ];
		}
	}
	else
	{
		ent = gameLocal.FindEntity( what );
	}
	if( ent == NULL || !ent->IsType( idAI::Type ) )
	{
		gameLocal.Printf( "aasVis monster: no monster %s\n", ( what[0] == '\0' || idStr::Icmp( what, "look" ) == 0 ) ? "under the crosshair" : what );
		return;
	}
	const idAI* ai = static_cast<const idAI*>( ent );
	const int flags = ai->GetTravelFlags();
	const char* useAAS = ent->spawnArgs.GetString( "use_aas", "" );
	aasVisMaskSource = ent->GetName();
	aasVis_flags.SetString( va( "%d", flags ) );
	gameLocal.Printf( "aasVis monster: %s, travel flags %d, uses %s%s\n", ent->GetName(), flags, useAAS[0] ? useAAS : "(no use_aas)",
					  ( useAAS[0] && typeName.Icmp( useAAS ) != 0 ) ? va( "; the view shows %s (aasVis type %s)", typeName.c_str(), useAAS ) : "" );
}

/*
================
idAASVis::CmdAnchor
================
*/
void idAASVis::CmdAnchor( const idCmdArgs& args )
{
	if( idStr::Icmp( args.Argv( 2 ), "here" ) == 0 )
	{
		idPlayer* player = gameLocal.GetLocalPlayer();
		if( player == NULL )
		{
			return;
		}
		anchorArea = aas->PointReachableAreaNum( player->GetPhysics()->GetOrigin(), aas->DefaultSearchBounds(), AREA_REACHABLE_WALK );
		if( anchorArea <= 0 )
		{
			anchorArea = 0;
			gameLocal.Printf( "aasVis anchor: not on a walkable area here; mode 5 from the main set\n" );
		}
		else
		{
			gameLocal.Printf( "aasVis anchor: mode 5 shows reach from area %d; the problems, mode 7 and the dumps' cls stay the main set's (a dump of the areas gets an anchorCls column)\n", anchorArea );
		}
	}
	else
	{
		anchorArea = 0;
		gameLocal.Printf( "aasVis anchor: mode 5 from the main set (the player starts, else the largest component)\n" );
	}
	Analyze();	// the classes from the new anchor ( the core's graph is not kept after an analysis )
}

#endif /* !ID_RETAIL */
