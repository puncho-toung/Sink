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

//puncho start - Phase 2C H3: the compiler's numbers are the core's ( Brush.h, AasVis.h )
static_assert( ( int )AASCUT_UNKNOWN == ( int )aasvis::CUT_UNKNOWN && ( int )AASCUT_SIDE == ( int )aasvis::CUT_SIDE && ( int )AASCUT_BEVEL == ( int )aasvis::CUT_BEVEL &&
			   ( int )AASCUT_PATCH == ( int )aasvis::CUT_PATCH && ( int )AASCUT_TERRAIN == ( int )aasvis::CUT_TERRAIN && ( int )AASCUT_GRID == ( int )aasvis::CUT_GRID &&
			   ( int )AASCUT_MIDSPLIT == ( int )aasvis::CUT_MIDSPLIT && ( int )AASCUT_GRAVITY == ( int )aasvis::CUT_GRAVITY && ( int )AASCUT_LEDGE == ( int )aasvis::CUT_LEDGE &&
			   ( int )AASCUT_AIR == ( int )aasvis::CUT_AIR && ( int )AASCUT_BOUNDS == ( int )aasvis::CUT_BOUNDS && ( int )AASCUT_NUM_KINDS == ( int )aasvis::CUT_COUNT, "cut kinds" );
static_assert( ( int )AASCUTPRIM_BRUSH == ( int )aasvis::PRIM_BRUSH && ( int )AASCUTPRIM_PATCH == ( int )aasvis::PRIM_PATCH && ( int )AASCUTPRIM_TERRAIN == ( int )aasvis::PRIM_TERRAIN &&
			   ( int )AASCUT_FLAG_SHARED == ( int )aasvis::CUT_FLAG_SHARED && ( int )AASCUT_FLAG_OPEN == ( int )aasvis::CUT_FLAG_OPEN, "cut primitive types and flags" );
//puncho end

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
bool idAASBuild::WriteVisOverlay( const idStr& aasName, const idMapFile* mapFile, const idAASReach& reach, bool refused, int treeDepth, const char* stageTmpPath, const char* sizeSourcePath )
{
	if( !aas_visFile.GetBool() )
	{
		return true;
	}
	const int startTime = Sys_Milliseconds();
	const idStr overlayName = aasName + ".aasvis";
	const char* targetWritePath = ( stageTmpPath != NULL && stageTmpPath[0] != '\0' ) ? stageTmpPath : overlayName.c_str();
	const char* aasLenPath = ( sizeSourcePath != NULL && sizeSourcePath[0] != '\0' ) ? sizeSourcePath : aasName.c_str();

	aasVisFill_t how;
	AASVis_InitFill( how );
	how.mapFile = mapFile;
	how.refused = refused;
	how.boxes = true;			// StoreFile's bounds: Optimize drops the edges of the faces that are not floor, not the bounds
	how.fileFloats = !how.refused;	// what the game and the tool read back from the written text
	how.reachCap = refused ? reach.GetReachCap() : MAX_REACH_PER_AREA;
	how.airTrigger = aas_airSplitTrigger.GetInteger();
	how.cuts = visCuts;	//puncho - Phase 2C H3: the floor edges' sources ( CaptureCutSources )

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
		const int aasLength = fileSystem->GetFileLength( aasLenPath );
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
		return false;
	}
	const int analyzeTime = Sys_Milliseconds();

	idFile* f = fileSystem->OpenFileWrite( targetWritePath, "fs_basepath" );
	if( f == NULL )
	{
		common->Warning( "aas %s: cannot write %s", aasSettings->fileExtension.c_str(), targetWritePath );
		return false;
	}
	const int wrote = f->Write( text.c_str(), ( int )text.size() );
	fileSystem->CloseFile( f );
	if( wrote != ( int )text.size() )
	{
		fileSystem->RemoveFile( targetWritePath );
		common->Warning( "aas %s: %s not written whole, deleted", aasSettings->fileExtension.c_str(), targetWritePath );
		return false;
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
	return true;
}

//puncho start - Phase 2C H3
/*
================
idAASBuild::CutCentroid

  a primitive's vertex centroid as the core defines it ( aasvis::PointCentroid: each corner once ), so an editor's
  exact vertices give the same
================
*/
idVec3 idAASBuild::CutCentroid( const idList<idVec3>& points )
{
	float c[3];
	aasvis::PointCentroid( points.Num() > 0 ? points[0].ToFloatPtr() : nullptr, ( size_t )points.Num(), c );
	return idVec3( c[0], c[1], c[2] );
}

/*
================
idAASBuild::CaptureCutSources

  After StoreFile, while every face still has its edges ( Optimize keeps only the floor and ladder faces' ): the source
  of each edge of each floor and ladder face is the source of the area's other face along that edge ( the faces that
  share the edge; else, a vertex melted into one face and not the other, the faces whose plane holds both ends and whose
  polygon comes within 1 u of the edge's middle; of those a wall or a face to another area before another floor, the
  nearest, then a wall before a face to another area ), resolved at the edge's middle when that face's split had sides
  of several primitives on its plane, when its side took in others' ( a merge ), or when it is a bevel of a brush
  joined from several. A gravity cut names the floor it ends: the floor face's own source there. Kept by face slot ( the
  area's face list, which Optimize keeps in order ) for the overlay's fill, with the records the edges use; the
  table of every source is freed here. One line of the log says what was found.
================
*/
void idAASBuild::CaptureCutSources()
{
	if( !aasCutSources )
	{
		return;
	}
	const int startTime = Sys_Milliseconds();
	delete visCuts;
	visCuts = new aasVisCuts_t;
	aasVisCuts_t& vc = *visCuts;
	idAASCutSources& table = *aasCutSources;
	const int numAreas = file->areas.Num();
	vc.areaSlot.assign( numAreas, 0 );
	vc.slotFirst.assign( file->faceIndex.Num(), UINT32_MAX );

	std::unordered_map<uint64_t, uint32_t> cutOf;	// ( source + 1 ) * 4 + flags -> into vc.cuts
	std::vector<int32_t> primOf( table.prims.Num(), -1 );
	auto compact = [&]( int source, int flags ) -> uint32_t
	{
		const uint64_t key = ( uint64_t )( source + 1 ) * 4 + ( uint64_t )flags;
		const auto it = cutOf.find( key );
		if( it != cutOf.end() )
		{
			return it->second;
		}
		aasvis::Cut c;
		c.flags = ( uint8_t )( flags & aasvis::CUT_FLAG_MASK );
		if( source >= 0 )
		{
			const aasCutSource_t& s = table.sources[source];
			c.kind = ( uint8_t )s.kind;
			c.flags = ( uint8_t )( ( s.flags | flags ) & aasvis::CUT_FLAG_MASK );
			c.side = s.side;
			for( int k = 0; k < 3; k++ )
			{
				c.normal[k] = s.plane.Normal()[k];
			}
			c.dist = s.plane.Dist();
			if( s.prim >= 0 )
			{
				if( primOf[s.prim] < 0 )
				{
					const aasCutPrim_t& p = table.prims[s.prim];
					aasvis::Prim out;
					out.type = ( uint8_t )p.type;
					out.entity = p.entity;
					out.brush = p.brush;
					out.sides = p.sides;
					for( int k = 0; k < 3; k++ )
					{
						out.mins[k] = p.bounds[0][k];
						out.maxs[k] = p.bounds[1][k];
						out.centroid[k] = p.centroid[k];
					}
					primOf[s.prim] = ( int32_t )vc.prims.size();
					vc.prims.push_back( out );
				}
				c.prim = primOf[s.prim];
			}
		}
		const uint32_t index = ( uint32_t )vc.cuts.size();
		vc.cuts.push_back( c );
		cutOf[key] = index;
		return index;
	};

	int byEdge = 0, byPlane = 0, byPlaneFar = 0, none = 0;
	idWinding polygon;	// a face of any size ( idFixedWinding holds 64 points )
	std::vector<std::pair<int, int>> areaEdges;	// ( edge, face slot in the area )
	for( int i = 0; i < numAreas; i++ )
	{
		const aasArea_t& area = file->areas[i];
		vc.areaSlot[i] = area.firstFace;
		if( i == 0 )
		{
			continue;
		}
		areaEdges.clear();
		for( int j = 0; j < area.numFaces; j++ )
		{
			const aasFace_t& face = file->faces[abs( file->faceIndex[area.firstFace + j] )];
			for( int k = 0; k < face.numEdges; k++ )
			{
				areaEdges.push_back( std::make_pair( abs( file->edgeIndex[face.firstEdge + k] ), j ) );
			}
		}
		std::sort( areaEdges.begin(), areaEdges.end() );
		for( int j = 0; j < area.numFaces; j++ )
		{
			const aasFace_t& face = file->faces[abs( file->faceIndex[area.firstFace + j] )];
			if( !( face.flags & ( FACE_FLOOR | FACE_LADDER ) ) || face.numEdges < 3 )
			{
				continue;
			}
			vc.slotFirst[area.firstFace + j] = ( uint32_t )vc.edgeCut.size();
			for( int k = 0; k < face.numEdges; k++ )
			{
				const int edgeNum = abs( file->edgeIndex[face.firstEdge + k] );
				const aasEdge_t& edge = file->edges[edgeNum];
				const idVec3& v0 = file->vertices[edge.vertexNum[0]];
				const idVec3& v1 = file->vertices[edge.vertexNum[1]];
				// the area's other face with this edge ( see above ): the faces that share it ( at 0 ), else the faces whose
				// plane holds both ends and whose polygon touches the edge's middle; the best by rank
				const idVec3 middle = 0.5f * ( v0 + v1 );
				int other = -1, otherRank = 0;
				float otherDist = 0.0f;
				auto consider = [&]( int slot, float dist )
				{
					const aasFace_t& f2 = file->faces[abs( file->faceIndex[area.firstFace + slot] )];
					// 0 a wall, 1 a face to another area, 2 another floor
					const int rank = ( f2.flags & ( FACE_FLOOR | FACE_LADDER ) ) ? 2 : ( ( f2.areas[0] > 0 && f2.areas[1] > 0 ) ? 1 : 0 );
					bool better;
					if( other < 0 )
					{
						better = true;
					}
					else if( ( rank == 2 ) != ( otherRank == 2 ) )
					{
						better = rank != 2;	// a wall or a face to another area before another floor
					}
					else
					{
						// the nearest; as near ( 0.01 u ), a wall before a face to another area
						better = dist < otherDist - 0.01f || ( dist < otherDist + 0.01f && rank < otherRank );
					}
					if( better )
					{
						other = slot;
						otherRank = rank;
						otherDist = dist;
					}
				};
				auto it = std::lower_bound( areaEdges.begin(), areaEdges.end(), std::make_pair( edgeNum, INT_MIN ) );
				for( ; it != areaEdges.end() && it->first == edgeNum; ++it )
				{
					if( it->second != j )
					{
						consider( it->second, 0.0f );
					}
				}
				if( other >= 0 )
				{
					byEdge++;
				}
				else
				{
					// a vertex melted into one face and not the other
					for( int j2 = 0; j2 < area.numFaces; j2++ )
					{
						const aasFace_t& f2 = file->faces[abs( file->faceIndex[area.firstFace + j2] )];
						const idPlane& plane = file->planeList[f2.planeNum];
						if( j2 == j || idMath::Fabs( plane.Distance( v0 ) ) > 0.25f || idMath::Fabs( plane.Distance( v1 ) ) > 0.25f )
						{
							continue;
						}
						// the middle's distance to the face's polygon ( inside it: to its plane )
						polygon.SetNumPoints( 0 );	// keeps its memory ( idWinding::Clear frees it but keeps its size )
						for( int k2 = 0; k2 < f2.numEdges; k2++ )
						{
							const int e2 = file->edgeIndex[f2.firstEdge + k2];
							polygon.AddPoint( file->vertices[file->edges[abs( e2 )].vertexNum[INT32_SIGNBITSET( e2 )]] );
						}
						const float dist = polygon.GetNumPoints() >= 3 ? idAASCutSources::WindingDistance( polygon, plane, middle ) : 1e30f;
						if( dist <= 1.0f )
						{
							consider( j2, dist );
						}
						else
						{
							byPlaneFar++;
						}
					}
					if( other >= 0 )
					{
						byPlane++;
					}
					else
					{
						none++;
					}
				}
				int source = -1, flags = 0;
				if( other >= 0 )
				{
					const int faceNum = file->faceIndex[area.firstFace + other];
					const aasFace_t& f2 = file->faces[abs( faceNum )];
					const int value = ( abs( faceNum ) < faceCutSource.Num() ) ? faceCutSource[abs( faceNum )] : -1;
					const idVec3 towardArea = ( faceNum > 0 ? 1.0f : -1.0f ) * file->planeList[f2.planeNum].Normal();
					source = table.Resolve( value, 0.5f * ( v0 + v1 ), towardArea, f2.areas[0] > 0 && f2.areas[1] > 0, flags );
					source = table.ResolveMerged( source, 0.5f * ( v0 + v1 ), aasSettings->boundingBoxes[0] );
					source = table.ResolveBevel( source, 0.5f * ( v0 + v1 ), aasSettings->boundingBoxes[0] );
					// a gravity cut ends this floor here: it names the floor's own side ( the floor face's source at the edge )
					if( source >= 0 && table.sources[source].kind == AASCUT_GRAVITY )
					{
						const int floorNum = file->faceIndex[area.firstFace + j];
						const int floorValue = ( abs( floorNum ) < faceCutSource.Num() ) ? faceCutSource[abs( floorNum )] : -1;
						const idVec3 up = ( floorNum > 0 ? 1.0f : -1.0f ) * file->planeList[face.planeNum].Normal();
						source = table.Gravity( table.Pick( floorValue, 0.5f * ( v0 + v1 ), up, aasSettings->boundingBoxes[0] ) );
					}
				}
				vc.edgeCut.push_back( compact( source, flags ) );
			}
		}
	}

	// the log's line: the floor edges by kind, how they found their face, and the shared planes
	int kinds[AASCUT_NUM_KINDS] = { 0 };
	for( const uint32_t ci : vc.edgeCut )
	{
		kinds[vc.cuts[ci].kind]++;
	}
	idStr line;
	line.Format( "aas cuts %s: %d floor edges (", aasSettings->fileExtension.c_str(), ( int )vc.edgeCut.size() );
	for( int k = 0; k < AASCUT_NUM_KINDS; k++ )
	{
		line += va( "%s%s %d", k ? ", " : "", aasvis::CutKindName( k ), kinds[k] );
	}
	size_t windingBytes = 0;
	for( int i = 0; i < table.candidates.Num(); i++ )
	{
		windingBytes += table.candidates[i].winding->GetNumPoints() * sizeof( idVec5 ) + sizeof( idWinding );
	}
	for( int i = 0; i < table.mergeParts.Num(); i++ )
	{
		windingBytes += table.mergeParts[i].winding->GetNumPoints() * sizeof( idVec5 ) + sizeof( idWinding );
	}
	const size_t tableBytes = table.xforms.Allocated() + table.prims.Allocated() + table.sources.Allocated() + table.groups.Allocated() +
							  table.candidates.Allocated() + table.mergeParts.Allocated() + table.mergeFirst.Allocated() + table.gravityOf.Allocated() +
							  table.bevels.Allocated() + table.bevelMembers.Allocated() + table.bevelRecords.Allocated() + table.bevelOf.Allocated() +
							  windingBytes + faceCutSource.Allocated();
	line += va( "), face by edge %d, by plane %d (faces on the plane not touching %d), none %d; brush splits %d, on shared planes %d; grid cuts on sides %d; resolved %d, another side %d; merged sides %d, resolved %d, another part %d; bevels of joined brushes %d, resolved %d, another member %d; ledges named by their floor %d; table %d sources, %d KB",
				byEdge, byPlane, byPlaneFar, none, table.numBrushSplits, table.numSharedSplits, table.numGridGroups, table.numResolved, table.numResolvedOther,
				table.numMerged, table.numResolvedMerged, table.numResolvedMergedOther, table.numBevelGroups, table.numResolvedBevel,
				table.numResolvedBevelOther, table.numLedgeFloor, table.sources.Num(), ( int )( tableBytes / 1024 ) );
	if( dmap_phaseTimes.GetBool() )
	{
		line += va( ", %d ms", Sys_Milliseconds() - startTime );
	}
	common->Printf( "%s\n", line.c_str() );

	delete aasCutSources;
	aasCutSources = NULL;
	faceCutSource.Clear();
}

/*
================
idAASBuild::FreeCutSources
================
*/
void idAASBuild::FreeCutSources()
{
	delete aasCutSources;
	aasCutSources = NULL;
	faceCutSource.Clear();
	delete visCuts;
	visCuts = NULL;
}
//puncho end
