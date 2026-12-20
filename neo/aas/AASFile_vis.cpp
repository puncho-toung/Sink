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

#include "AASFile.h"
#include "AASFile_local.h"
#include "AASFile_vis.h"

/*
===============================================================================

	Phase 2C K5: the AAS visualizer's input from an AAS file in memory ( AASFile_vis.h )

===============================================================================
*/

/*
================
AASVis_InitFill
================
*/
void AASVis_InitFill( aasVisFill_t& how )
{
	how.mapFile = NULL;
	how.refused = false;
	how.boxes = false;
	how.fileFloats = false;
	how.liveFlags = false;
	how.listFly = false;
	how.reachCap = MAX_REACH_PER_AREA;
	how.airTrigger = 1024;
	how.cacheKB = 2731;
	how.cuts = NULL;	//puncho - Phase 2C H3
}

/*
================
AASVis_MapName
================
*/
idStr AASVis_MapName( const char* fileName )
{
	idStr name = fileName;
	name.BackSlashesToSlashes();
	if( name.Icmpn( "maps/", 5 ) == 0 )
	{
		name = name.Right( name.Length() - 5 );
	}
	name.StripFileExtension();
	return name;
}

static aasvis::Vec3 AASVis_Vec( const idVec3& v, bool fileFloats )
{
	aasvis::Vec3 out;
	// the compiler's values as the written text gives them back to the game and the tool ( the core's rule )
	out.x = fileFloats ? aasvis::AasFileFloat( v.x ) : v.x;
	out.y = fileFloats ? aasvis::AasFileFloat( v.y ) : v.y;
	out.z = fileFloats ? aasvis::AasFileFloat( v.z ) : v.z;
	return out;
}

/*
================
AASVis_FillSeeds

  The places the main set and the monster checks start from: every info_player_* entity (kind 0), every entity of a
  class that uses this AAS type (kind 1, use_aas as idAASSettings::ValidEntity reads it, without its error), every
  aas_seed and aas_seed_<type> and, with playerFlood, func_teleporter (kind 2). The core finds the floor under each.
  An entity without an origin key is no seed ( the offline tool's reader skips it too ).
================
*/
static void AASVis_FillSeeds( const idMapFile* mapFile, const idAASSettings& settings, aasvis::Data& data )
{
	if( mapFile == NULL )
	{
		return;
	}
	idStr classname, useAAS;
	for( int i = 0; i < mapFile->GetNumEntities(); i++ )
	{
		const idMapEntity* ent = mapFile->GetEntity( i );
		if( !ent->epairs.GetString( "classname", "", classname ) || ent->epairs.FindKey( "origin" ) == NULL )
		{
			continue;
		}
		int kind = aasvis::SeedKindOf( classname.c_str() );
		if( classname.Icmpn( "aas_seed", 8 ) == 0 )
		{
			kind = aasvis::SEED_OTHER;	// aas_seed and aas_seed_<type>: a flood seed, never a monster ( the tool's rule )
		}
		else if( kind != aasvis::SEED_PLAYER )
		{
			const idDeclEntityDef* decl = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, classname, false ) );
			if( decl != NULL && decl->dict.GetString( "use_aas", NULL, useAAS ) && settings.fileExtension.Icmp( useAAS ) == 0 )
			{
				kind = aasvis::SEED_MONSTER;
			}
			else if( settings.playerFlood && classname.Icmp( "func_teleporter" ) == 0 )
			{
				kind = aasvis::SEED_OTHER;
			}
			else
			{
				continue;
			}
		}
		aasvis::Seed seed;
		seed.kind = ( uint8_t )kind;
		seed.cls = classname.c_str();
		seed.pos = AASVis_Vec( ent->epairs.GetVector( "origin" ), false );
		data.seeds.push_back( seed );
	}
}

/*
================
AASVis_FillData
================
*/
void AASVis_FillData( idAASFile* file, const char* mapName, const char* type, unsigned int crc, const aasVisFill_t& how, aasvis::Data& data )
{
	data = aasvis::Data();
	data.map = mapName;
	data.type = type;
	data.crc = crc;
	data.refused = how.refused;

	const idAASSettings& settings = file->GetSettings();
	for( int k = 0; k < 3; k++ )
	{
		data.settings.boxMin[k] = settings.boundingBoxes[0][0][k];
		data.settings.boxMax[k] = settings.boundingBoxes[0][1][k];
	}
	data.settings.step = settings.maxStepHeight;
	data.settings.barrier = settings.maxBarrierHeight;
	data.settings.fall = settings.maxFallHeight;
	data.settings.reachCap = how.reachCap;
	data.settings.airTrigger = how.airTrigger;
	data.settings.cacheKB = how.cacheKB;

	const int numVertices = file->GetNumVertices();
	data.vertices.resize( numVertices );
	for( int i = 0; i < numVertices; i++ )
	{
		data.vertices[i] = AASVis_Vec( file->GetVertex( i ), how.fileFloats );
	}

	const int numAreas = file->GetNumAreas();
	data.areas.resize( numAreas );
	std::vector<aasvis::Vec3> starts;
	std::vector<uint32_t> loop, loopSizes;
	//puncho start - Phase 2C H3: the compiler's cut sources go along every floor vertex entry ( Data::floorCuts )
	const aasVisCuts_t* cuts = ( how.cuts != NULL && how.cuts->areaSlot.size() == ( size_t )numAreas ) ? how.cuts : NULL;
	int64_t unknownCut = -1;		// the index of an "unknown" record, made when an edge has no source
	std::vector<std::array<uint32_t, 3>> faceEdges;	// a face's edges: both vertex numbers ( smaller first ) and the edge's place
	if( cuts != NULL )
	{
		data.prims = cuts->prims;
		data.cuts = cuts->cuts;
	}
	//puncho end
	for( int i = 0; i < numAreas; i++ )
	{
		const aasArea_t& area = file->GetArea( i );
		aasvis::AreaIn& in = data.areas[i];
		in.flags = area.flags;
		in.contents = area.contents;
		in.cluster = area.cluster;
		in.travelFlags = how.liveFlags ? ( uint32_t )area.travelFlags : 0;

		// the floor and ladder polygons, as the offline tool's reader takes them ( planner A's kit/AasVisRead.h ToData ):
		// a FACE_FLOOR face only seen from above, the vertices chained by shared ends ( the edge signs are not reliable
		// after Optimize ), compiler slivers set aside, one polygon a loop
		bool hasFloor = false;		// a FACE_FLOOR polygon ( a ladder's is upright: no floor )
		for( int j = 0; i > 0 && j < area.numFaces; j++ )
		{
			const int faceIndex = file->GetFaceIndex( area.firstFace + j );
			const aasFace_t& face = file->GetFace( abs( faceIndex ) );
			const bool isFloor = ( face.flags & FACE_FLOOR ) != 0;
			const bool isLadder = ( face.flags & FACE_LADDER ) != 0;
			if( ( !isFloor && !isLadder ) || face.numEdges < 3 )
			{
				continue;
			}
			if( isFloor && !isLadder && !( file->GetPlane( face.planeNum ^ ( faceIndex < 0 ? 1 : 0 ) ).Normal().z > 0.0f ) )
			{
				continue;	// a floor seen from below
			}
			hasFloor |= isFloor;
			auto edgeEnds = [file, &face]( uint32_t k, uint32_t& v0, uint32_t& v1 )
			{
				const aasEdge_t& edge = file->GetEdge( abs( file->GetEdgeIndex( face.firstEdge + ( int )k ) ) );
				v0 = ( uint32_t )edge.vertexNum[0];
				v1 = ( uint32_t )edge.vertexNum[1];
			};
			if( !aasvis::ChainFace( ( uint32_t )face.numEdges, edgeEnds, loop, &loopSizes ) )
			{
				continue;	// a face whose edges close no loop ( 3 of 282,036 on the om64k hull )
			}
			//puncho start - Phase 2C H3: each polygon edge's source, found by the face edge with its two vertices
			const uint32_t slot = cuts ? ( uint32_t )( cuts->areaSlot[i] + j ) : UINT32_MAX;
			const bool faceCuts = cuts && slot < cuts->slotFirst.size() && cuts->slotFirst[slot] != UINT32_MAX &&
								  ( size_t )cuts->slotFirst[slot] + ( size_t )face.numEdges <= cuts->edgeCut.size();
			if( cuts )
			{
				faceEdges.clear();
				for( uint32_t k = 0; faceCuts && k < ( uint32_t )face.numEdges; k++ )
				{
					uint32_t v0, v1;
					edgeEnds( k, v0, v1 );
					faceEdges.push_back( { Min( v0, v1 ), Max( v0, v1 ), k } );
				}
				std::sort( faceEdges.begin(), faceEdges.end() );
			}
			//puncho end
			// one polygon a loop: a face of loops touching at a vertex ( a figure 8 ) gives several
			size_t at = 0;
			for( const uint32_t size : loopSizes )
			{
				aasvis::Floor floor;
				floor.area = i;
				floor.first = ( uint32_t )data.floorVerts.size();
				floor.count = size;
				data.floorVerts.insert( data.floorVerts.end(), loop.begin() + ( ptrdiff_t )at, loop.begin() + ( ptrdiff_t )( at + size ) );
				data.floors.push_back( floor );
				//puncho start - Phase 2C H3
				for( uint32_t t = 0; cuts && t < size; t++ )
				{
					const uint32_t a = loop[at + t], b = loop[at + ( t + 1 ) % size];
					const std::array<uint32_t, 3> key = { Min( a, b ), Max( a, b ), 0 };
					const auto it = std::lower_bound( faceEdges.begin(), faceEdges.end(), key );
					if( it != faceEdges.end() && ( *it )[0] == key[0] && ( *it )[1] == key[1] )
					{
						data.floorCuts.push_back( cuts->edgeCut[cuts->slotFirst[slot] + ( *it )[2]] );
						continue;
					}
					if( unknownCut < 0 )
					{
						unknownCut = ( int64_t )data.cuts.size();
						data.cuts.push_back( aasvis::Cut() );	// kind unknown
					}
					data.floorCuts.push_back( ( uint32_t )unknownCut );
				}
				//puncho end
				at += size;
			}
		}

		// the reachabilities leaving the area: fly ones counted, every other one listed ( listFly: every one listed, the
		// core counts the listed fly ones as fly itself )
		starts.clear();
		if( file->HasFlatReach() )
		{
			const uint32 begin = file->GetAreaReachBegin( i );
			const uint32 end = file->GetAreaReachEnd( i );
			for( uint32 r = begin; r < end; r++ )
			{
				const aasReachHot_t& hot = file->GetReachHot( r );
				const aasReachCold_t& cold = file->GetReachCold( r );
				starts.push_back( AASVis_Vec( cold.start, how.fileFloats ) );
				if( ( hot.travelType & TFL_FLY ) && !how.listFly )
				{
					in.flyOut++;
					data.areas[ hot.toAreaNum ].flyIn++;
					continue;
				}
				aasvis::Reach out;
				out.from = i;
				out.to = hot.toAreaNum;
				out.type = ( uint32_t )hot.travelType;
				out.start = AASVis_Vec( cold.start, how.fileFloats );
				out.end = AASVis_Vec( cold.end, how.fileFloats );
				data.reaches.push_back( out );
			}
		}
		else
		{
			for( const idReachability* reach = area.legacyReach; reach != NULL; reach = reach->next )
			{
				starts.push_back( AASVis_Vec( reach->start, how.fileFloats ) );
				if( ( reach->travelType & TFL_FLY ) && !how.listFly )
				{
					in.flyOut++;
					data.areas[ reach->toAreaNum ].flyIn++;
					continue;
				}
				aasvis::Reach out;
				out.from = i;
				out.to = reach->toAreaNum;
				out.type = ( uint32_t )reach->travelType;
				out.start = AASVis_Vec( reach->start, how.fileFloats );
				out.end = AASVis_Vec( reach->end, how.fileFloats );
				data.reaches.push_back( out );
			}
		}
		if( !hasFloor && !starts.empty() )
		{
			in.pos = aasvis::CanonicalMean( starts );
			in.hasPos = true;
		}

		// the compiler's bounds of an area without floor ( StoreFile's, which Optimize leaves as they are )
		if( how.boxes && !hasFloor && i > 0 && !area.bounds.IsCleared() )
		{
			aasvis::Box box;
			box.area = i;
			for( int k = 0; k < 3; k++ )
			{
				box.mins[k] = area.bounds[0][k];
				box.maxs[k] = area.bounds[1][k];
			}
			data.boxes.push_back( box );
		}
	}

	// face-adjacent areas
	for( int i = 1; i < file->GetNumFaces(); i++ )
	{
		const aasFace_t& face = file->GetFace( i );
		if( face.areas[0] > 0 && face.areas[1] > 0 )
		{
			data.adjacency.push_back( std::make_pair( ( int32_t )face.areas[0], ( int32_t )face.areas[1] ) );
		}
	}

	// the air split's groups ( F7's shared nodes )
	const int numNodes = file->GetNumNodes();
	if( numNodes > 1 )
	{
		data.split = aasvis::SplitGroups( ( size_t )numNodes, ( size_t )numAreas, [file]( size_t node, int k ) -> int
		{
			return file->GetNode( ( int )node ).children[k];
		} );
	}

	for( int i = 0; i < file->GetNumClusters(); i++ )
	{
		const aasCluster_t& cluster = file->GetCluster( i );
		aasvis::ClusterIn in;
		in.numAreas = cluster.numAreas;
		in.numReachableAreas = cluster.numReachableAreas;
		in.numPortals = cluster.numPortals;
		data.clusters.push_back( in );
	}

	AASVis_FillSeeds( how.mapFile, settings, data );
}
