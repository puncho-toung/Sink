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

#include "AASBuild_local.h"
#include "../dmap/CompilerPhase.h"
#include "../../../aas/AASFile_vis.h"

/*
===============================================================================

	Phase 2C K5.4 (plans/map-graph/phase2c/stages/2C-7/aasvis/00-SPEC.md): the AAS visualizer's overlay.

	After an AAS compile writes a type's file, and also when it refuses the type, rbdmap writes
	maps/<map>.<type>.aasvis beside it: the core's analysis of that file (planner A's AasVis.h: components under
	the walking monsters' flags and under every non-fly reach, the problem list, the summary) with what only the
	compiler has: the bounds of the areas without floor before Optimize dropped their geometry, the seeds, and on a
	refusal the areas over the cap. The editor's AAS panel and the offline tool read it; the game does not need it.
	One line of the log says what it found ( "aas summary" ). With aas_visFile 0 nothing here runs, and every
	output and line of the log is the one without K5; an overlay of an earlier compile goes in either case, where
	the router's files of the old AAS file go ( RemoveRouterFiles ).

===============================================================================
*/

idCVar aas_visFile( "aas_visFile", "1", CVAR_TOOL | CVAR_BOOL, "after each AAS type it compiles, and also for a type it refuses, the compiler writes maps/<map>.<type>.aasvis, the AAS visualizer's overlay (components, problems, air boxes; sinkbroom's AAS panel and the aasvis tool read it) and prints one 'aas summary' line; 0 = neither (an overlay of an earlier compile is deleted either way)" );

extern idCVar aas_airSplitTrigger;	// AASBuild_air.cpp

/*
================
AASVis_RemoveOverlay
================
*/
void AASVis_RemoveOverlay( const idStr& aasName )
{
	fileSystem->RemoveFile( aasName + ".aasvis" );
}

/*
================
AASVis_DeepestArea

  an area under a node at the given depth of the area tree ( MaxTreeDepth's count: the root node is 1 ), the place a
  refused tree depth is shown at; 0 = none
================
*/
static int AASVis_DeepestArea( const idAASFile* file, int depth )
{
	idList<int> stack;		// node, depth pairs
	stack.Append( 1 );
	stack.Append( 1 );
	while( stack.Num() >= 2 && file->GetNumNodes() > 1 )
	{
		const int nodeDepth = stack[stack.Num() - 1];
		const int nodeNum = stack[stack.Num() - 2];
		stack.SetNum( stack.Num() - 2 );
		const aasNode_t& node = file->GetNode( nodeNum );
		for( int i = 0; i < 2; i++ )
		{
			if( node.children[i] > 0 )
			{
				stack.Append( node.children[i] );
				stack.Append( nodeDepth + 1 );
			}
			else if( node.children[i] < 0 && nodeDepth >= depth )
			{
				return -node.children[i];
			}
		}
	}
	return 0;
}

/*
================
idAASBuild::WriteVisOverlay

  aasName: maps/<map>.<type>. reach: the reachability pass of this compile ( the walk-off reachabilities a curtain
  took away; on a refusal the cap it used ). refused: reach refused the file, nothing was written. The overlay is written whole to its name, its "end" line last, so
  a reader that finds no end line knows it is still being written. treeDepth: the area tree's depth after Optimize ( 0 =
  not known ); over MAX_AAS_TREE_DEPTH the type was refused for it ( AAS-merge A ), and the overlay says so ( core issue 8 )
================
*/
void idAASBuild::WriteVisOverlay( const idStr& aasName, const idMapFile* mapFile, const idAASReach& reach, bool refused, int treeDepth )
{
	if( !aas_visFile.GetBool() )
	{
		return;
	}
	const int startTime = Sys_Milliseconds();
	const idStr overlayName = aasName + ".aasvis";

	aasVisFill_t how;
	AASVis_InitFill( how );
	how.mapFile = mapFile;
	how.refused = refused;
	how.boxes = true;			// StoreFile's bounds: Optimize drops the edges of the faces that are not floor, not the bounds
	how.fileFloats = !how.refused;	// what the game and the tool read back from the written text
	how.reachCap = refused ? reach.GetReachCap() : MAX_REACH_PER_AREA;
	how.airTrigger = aas_airSplitTrigger.GetInteger();

	aasvis::Data data;
	com_editors |= EDITOR_AAS;	// the seeds' entity defs, read as CheckForEntities reads them
	AASVis_FillData( file, AASVis_MapName( aasName ), aasSettings->fileExtension, mapFile->GetGeometryCRC(), how, data );
	com_editors &= ~EDITOR_AAS;
	data.treeDepth = treeDepth;
	data.treeDepthArea = ( treeDepth > MAX_AAS_TREE_DEPTH ) ? AASVis_DeepestArea( file, treeDepth ) : 0;
	if( !refused )
	{
		// the size of the .aas written beside the overlay ( core issue 5, the map line's aasBytes ): a reader proves with
		// it that the overlay belongs to the file it has; a refusal wrote no file, so it stays -1 ( unknown )
		const int aasLength = fileSystem->GetFileLength( aasName );
		data.aasBytes = ( aasLength >= 0 ) ? aasLength : -1;
	}
	const int fillTime = Sys_Milliseconds();
	const idList<idAASReach::aasDroppedReach_t>& dropped = reach.GetDroppedReaches();
	for( int i = 0; i < dropped.Num(); i++ )
	{
		aasvis::Dropped out;
		out.from = dropped[i].from;
		out.to = dropped[i].to;
		out.start = { dropped[i].start.x, dropped[i].start.y, dropped[i].start.z };
		out.end = { dropped[i].end.x, dropped[i].end.y, dropped[i].end.z };
		data.dropped.push_back( out );
	}

	aasvis::Options options;	// the walking monsters' flags; islands from 8 floor areas or 4,096 square units
	aasvis::Result result;
	std::string text, err;
	if( !aasvis::AnalyzeAndWrite( data, options, result, text, &err ) )
	{
		common->Warning( "aas %s: no overlay written: %s", aasSettings->fileExtension.c_str(), err.c_str() );
		return;
	}
	const int analyzeTime = Sys_Milliseconds();

	idFile* f = fileSystem->OpenFileWrite( overlayName, "fs_basepath" );
	if( f == NULL )
	{
		common->Warning( "aas %s: cannot write %s", aasSettings->fileExtension.c_str(), overlayName.c_str() );
		return;
	}
	const int wrote = f->Write( text.c_str(), ( int )text.size() );
	fileSystem->CloseFile( f );
	if( wrote != ( int )text.size() )
	{
		AASVis_RemoveOverlay( aasName );
		common->Warning( "aas %s: %s not written whole, deleted", aasSettings->fileExtension.c_str(), overlayName.c_str() );
		return;
	}

	// one line, as K2's portal summary
	const aasvis::Summary& sum = result.summary;
	idStr line;
	const std::string reason = how.refused ? aasvis::RefusalReason( sum, data.settings ) : std::string();
	line.Format( "aas summary %s: %s%s areas %lld floor %lld reaches %lld maxOut %lld (area %lld) comps %lld mainAreas %lld islands %lld traps %lld entryOnly %lld problems %lld (errors %lld warnings %lld infos %lld) dropped %lld overlay %d B",
				 aasSettings->fileExtension.c_str(), how.refused ? "refused" : "written", reason.empty() ? "" : va( " (%s)", reason.c_str() ), ( long long )sum.areas, ( long long )sum.floorAreas,
				 ( long long )sum.reaches, ( long long )sum.maxOut, ( long long )sum.maxOutArea, ( long long )sum.comps, ( long long )sum.mainAreas,
				 ( long long )sum.islands, ( long long )sum.traps, ( long long )sum.entryOnly, ( long long )sum.problems, ( long long )sum.errors,
				 ( long long )sum.warnings, ( long long )sum.infos, ( long long )sum.dropped, ( int )text.size() );
	if( dmap_phaseTimes.GetBool() )
	{
		// only where the log carries times anyway: the whole, then the fill, the core ( analysis and text ) and the write
		const int now = Sys_Milliseconds();
		line += va( ", %d ms (fill %d, core %d, write %d)", now - startTime, fillTime - startTime, analyzeTime - fillTime, now - analyzeTime );
	}
	common->Printf( "%s\n", line.c_str() );
}
