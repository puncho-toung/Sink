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

//puncho - R2 router: new file
#include "precompiled.h"
#pragma hdrstop

#include "AASFile.h"
#include "AASFile_router.h"

extern idCVar aas_runtimeFixes;

/*
============
AreaTime

  The time of a straight move inside an area: the arithmetic of idAASLocal::AreaTravelTime
  (d3xp/ai/AAS_routing.cpp), in the same order, without the clamp to 16 bits. Keep the two in step.
  tf: the area's travel flags. Returns false when the time is no number the router can keep.
============
*/
static bool AreaTime( const int tf, const idVec3& start, const idVec3& end, unsigned int& time )
{
	float dist;

	dist = ( end - start ).Length();

	if( tf & TFL_CROUCH )
	{
		dist *= 100.0f / 100.0f;
	}
	else if( tf & TFL_WATER )
	{
		dist *= 100.0f / 150.0f;
	}
	else
	{
		dist *= 100.0f / 300.0f;
	}
	if( IEEE_FLT_IS_NAN( dist ) || IEEE_FLT_IS_INF( dist ) || dist >= 2147483000.0f )
	{
		return false;
	}
	if( dist < 1.0f )
	{
		time = 1;
		return true;
	}
	time = ( unsigned int )idMath::Ftoi( dist );
	return true;
}

/*
============
idAASRouterMap::idAASRouterMap
============
*/
idAASRouterMap::idAASRouterMap()
{
	numAreas = 0;
	travelFlags = 0;
	aasContentHash64 = 0;
	settingsHash32 = 0;
	runtimeFixes = 0;
	profileMask = 0;
}

/*
============
idAASRouterMap::Clear
============
*/
void idAASRouterMap::Clear()
{
	numAreas = 0;
	travelFlags = 0;
	aasContentHash64 = 0;
	settingsHash32 = 0;
	runtimeFixes = 0;
	profileMask = 0;
	edges.Clear();
	out.Clear();
	in.Clear();
	rev.Clear();
	enabled.Clear();
	mutableArea.Clear();
	origin.Clear();
	reachId.Clear();
}

/*
============
BuildRouterMapInternal
============
*/
static bool BuildRouterMapInternal( idAASRouterMap& dst, const idAASFile* file, int mask, bool useFlat, idStr& error )
{
	int a;
	int e;
	idList<int> pos;

	dst.Clear();

	dst.numAreas = file->GetNumAreas();
	dst.travelFlags = mask;

	dst.enabled.SetNum( dst.numAreas );
	dst.mutableArea.SetNum( dst.numAreas );
	for( a = 0; a < dst.numAreas; a++ )
	{
		dst.enabled[a] = 0;
		dst.mutableArea[a] = 0;
	}
	for( a = 1; a < dst.numAreas; a++ )
	{
		const aasArea_t& area = file->GetArea( a );
		const int areaFlag = ( area.contents & AREACONTENTS_WATER ) ? TFL_WATER : TFL_AIR;

		dst.enabled[a] = ( ( area.flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) != 0 && ( areaFlag & ~mask ) == 0 ) ? 1 : 0;
		dst.mutableArea[a] = ( ( area.contents & ( AREACONTENTS_CLUSTERPORTAL | AREACONTENTS_OBSTACLE ) ) != 0 ) ? 1 : 0;
	}

	idList<const idReachability*> edgePtrs;

	// the eligible reachabilities are counted first and the two lists made in one piece: a list that grows
	// by Append is copied whole every 16 entries, which costs with the square of a large map's reachabilities
	if( useFlat )
	{
		const aasReachHot_t* hotPtr = file->GetReachHotPtr();
		int numEdges = 0;
		for( a = 1; a < dst.numAreas; a++ )
		{
			if( dst.enabled[a] )
			{
				const uint32 begin = file->GetAreaReachBegin( a );
				const uint32 end = file->GetAreaReachEnd( a );
				for( uint32 r = begin; r < end; r++ )
				{
					const aasReachHot_t& hot = hotPtr[r];
					if( hot.toAreaNum > 0 && hot.toAreaNum < dst.numAreas && dst.enabled[hot.toAreaNum] && ( hot.travelType & ~TFL_INVALID & ~mask ) == 0 )
					{
						numEdges++;
					}
				}
			}
		}
		dst.edges.SetNum( numEdges );
		dst.reachId.SetNum( numEdges );

		dst.out.SetNum( dst.numAreas + 1 );
		e = 0;
		for( a = 0; a < dst.numAreas; a++ )
		{
			dst.out[a] = e;
			if( dst.enabled[a] )
			{
				int ordinal = 0;
				const uint32 begin = file->GetAreaReachBegin( a );
				const uint32 end = file->GetAreaReachEnd( a );
				for( uint32 r = begin; r < end; r++, ordinal++ )
				{
					const aasReachHot_t& hot = hotPtr[r];
					if( hot.fromAreaNum != a )
					{
						error = "a reachability in the list of another area";
						dst.Clear();
						return false;
					}
					if( hot.toAreaNum > 0 && hot.toAreaNum < dst.numAreas && dst.enabled[hot.toAreaNum] && ( hot.travelType & ~TFL_INVALID & ~mask ) == 0 )
					{
						dst.edges[e].from = a;
						dst.edges[e].to = hot.toAreaNum;
						dst.edges[e].time = 0;
						dst.edges[e].ordinal = ordinal;
						dst.reachId[e] = r;
						e++;
					}
				}
			}
		}
		dst.out[dst.numAreas] = e;
	}
	else
	{
		int numEdges = 0;
		for( a = 1; a < dst.numAreas; a++ )
		{
			if( dst.enabled[a] )
			{
				for( const idReachability* r = file->GetArea( a ).legacyReach; r != NULL; r = r->next )
				{
					if( r->toAreaNum > 0 && r->toAreaNum < dst.numAreas && dst.enabled[r->toAreaNum] && ( r->travelType & ~TFL_INVALID & ~mask ) == 0 )
					{
						numEdges++;
					}
				}
			}
		}
		dst.edges.SetNum( numEdges );
		dst.reachId.SetNum( numEdges );
		edgePtrs.SetNum( numEdges );

		dst.out.SetNum( dst.numAreas + 1 );
		e = 0;
		uint32 rid = 0;
		for( a = 0; a < dst.numAreas; a++ )
		{
			dst.out[a] = e;
			if( dst.enabled[a] )
			{
				int ordinal = 0;
				for( const idReachability* r = file->GetArea( a ).legacyReach; r != NULL; r = r->next, ordinal++, rid++ )
				{
					if( r->fromAreaNum != a )
					{
						error = "a reachability in the list of another area";
						dst.Clear();
						return false;
					}
					if( r->toAreaNum > 0 && r->toAreaNum < dst.numAreas && dst.enabled[r->toAreaNum] && ( r->travelType & ~TFL_INVALID & ~mask ) == 0 )
					{
						dst.edges[e].from = a;
						dst.edges[e].to = r->toAreaNum;
						dst.edges[e].time = 0;
						dst.edges[e].ordinal = ordinal;
						dst.reachId[e] = rid;
						edgePtrs[e] = r;
						e++;
					}
				}
			}
			else
			{
				for( const idReachability* r = file->GetArea( a ).legacyReach; r != NULL; r = r->next )
				{
					rid++;
				}
			}
		}
		dst.out[dst.numAreas] = e;
	}

	dst.in.SetNum( dst.numAreas + 1 );
	for( a = 0; a <= dst.numAreas; a++ )
	{
		dst.in[a] = 0;
	}
	for( e = 0; e < dst.edges.Num(); e++ )
	{
		dst.in[ dst.edges[e].to + 1 ]++;
	}
	for( a = 1; a <= dst.numAreas; a++ )
	{
		dst.in[a] += dst.in[a - 1];
	}
	dst.rev.SetNum( dst.edges.Num() );
	pos.SetNum( dst.numAreas + 1 );
	for( a = 0; a <= dst.numAreas; a++ )
	{
		pos[a] = dst.in[a];
	}
	for( e = 0; e < dst.edges.Num(); e++ )
	{
		const int to = dst.edges[e].to;

		dst.rev[ pos[to] ] = e;
		pos[to]++;
	}

	if( useFlat )
	{
		const aasReachHot_t* hotPtr = file->GetReachHotPtr();
		const aasReachCold_t* coldPtr = file->GetReachColdPtr();

		for( e = 0; e < dst.edges.Num(); e++ )
		{
			const int u = dst.edges[e].from;
			const uint32 rid = dst.reachId[e];
			const aasReachHot_t& hot = hotPtr[rid];
			const aasReachCold_t& cold = coldPtr[rid];
			const aasArea_t& area = file->GetArea( u );
			const int tf = area.travelFlags;
			unsigned int m = 0;

			for( int k = dst.in[u]; k < dst.in[u + 1]; k++ )
			{
				const int j = dst.rev[k];
				unsigned int t;

				if( !AreaTime( tf, coldPtr[dst.reachId[j]].end, cold.start, t ) )
				{
					error = "an area travel time out of range";
					dst.Clear();
					return false;
				}
				if( t > m )
				{
					m = t;
				}
			}
			if( m < 1 )
			{
				m = 1;
			}
			const unsigned int ledge = ( ( area.flags & AREA_LEDGE ) != 0 && ( mask & TFL_FLY ) == 0 ) ? LEDGE_TRAVELTIME_PANALTY : 0;
			const unsigned long long w = ( unsigned long long )hot.travelTime + m + ledge;
			if( w < 1 || w > 2147483647ULL )
			{
				error = "a reach time out of range";
				dst.Clear();
				return false;
			}
			dst.edges[e].time = ( unsigned int )w;
		}

		dst.origin.SetNum( dst.edges.Num() );
		for( e = 0; e < dst.edges.Num(); e++ )
		{
			const int u = dst.edges[e].from;
			const aasArea_t& area = file->GetArea( u );
			const aasReachCold_t& cold = coldPtr[dst.reachId[e]];
			unsigned int t;

			if( !AreaTime( area.travelFlags, area.center, cold.start, t ) )
			{
				error = "an area travel time out of range";
				dst.Clear();
				return false;
			}
			dst.origin[e] = t;
		}
	}
	else
	{
		for( e = 0; e < dst.edges.Num(); e++ )
		{
			const int u = dst.edges[e].from;
			const idReachability* r = edgePtrs[e];
			const aasArea_t& area = file->GetArea( u );
			const int tf = area.travelFlags;
			unsigned int m = 0;

			for( int k = dst.in[u]; k < dst.in[u + 1]; k++ )
			{
				const int j = dst.rev[k];
				unsigned int t;

				if( !AreaTime( tf, edgePtrs[j]->end, r->start, t ) )
				{
					error = "an area travel time out of range";
					dst.Clear();
					return false;
				}
				if( t > m )
				{
					m = t;
				}
			}
			if( m < 1 )
			{
				m = 1;
			}
			const unsigned int ledge = ( ( area.flags & AREA_LEDGE ) != 0 && ( mask & TFL_FLY ) == 0 ) ? LEDGE_TRAVELTIME_PANALTY : 0;
			const unsigned long long w = ( unsigned long long )r->travelTime + m + ledge;
			if( w < 1 || w > 2147483647ULL )
			{
				error = "a reach time out of range";
				dst.Clear();
				return false;
			}
			dst.edges[e].time = ( unsigned int )w;
		}

		dst.origin.SetNum( dst.edges.Num() );
		for( e = 0; e < dst.edges.Num(); e++ )
		{
			const int u = dst.edges[e].from;
			const aasArea_t& area = file->GetArea( u );
			const idReachability* r = edgePtrs[e];
			unsigned int t;

			if( !AreaTime( area.travelFlags, area.center, r->start, t ) )
			{
				error = "an area travel time out of range";
				dst.Clear();
				return false;
			}
			dst.origin[e] = t;
		}
	}

	return true;
}

/*
============
idAASRouterMap::Build
============
*/
bool idAASRouterMap::Build( idAASFile* file, int mask, idStr& error )
{
	const bool census = unlikely( aasLoadCensus.GetBool() );
	const uint64 startUs = census ? Sys_Microseconds() : 0;
	const bool useFlat = file->HasFlatReach();

	if( !BuildRouterMapInternal( *this, file, mask, useFlat, error ) )
	{
		return false;
	}

	aasContentHash64 = file->GetContentHash64();
	settingsHash32 = file->GetSettings().ComputeHash32();
	runtimeFixes = aas_runtimeFixes.GetBool() ? 1u : 0u;
	profileMask = ( uint32 )mask;

	if( census )
	{
		const uint64 endUs = Sys_Microseconds();
		g_aasLoadCensus.routerMapBuildUs = ( endUs > startUs ) ? ( endUs - startUs ) : 0;
		common->Printf( "aasLoadCensus [routerMap]: %s mask=0x%x routerMapBuildUs=%llu numAreas=%d numEdges=%d\n",
						file->GetName(), mask,
						( unsigned long long )g_aasLoadCensus.routerMapBuildUs,
						numAreas, edges.Num() );
	}

#if !defined( ID_RETAIL )
	if( useFlat && AAS_FlatReachVerifyEnabled() && file->HasLegacyReach() )
	{
		idAASRouterMap legacyMap;
		idStr legacyError;
		if( !BuildRouterMapInternal( legacyMap, file, mask, false, legacyError ) )
		{
			common->Error( "idAASRouterMap::Build: flat succeeded but legacy failed (%s) for %s mask=0x%x",
						   legacyError.c_str(), file->GetName(), mask );
		}
		auto listsEqual = []( const auto& aList, const auto& bList ) -> bool
		{
			if( aList.Num() != bList.Num() )
			{
				return false;
			}
			if( aList.Num() == 0 )
			{
				return true;
			}
			return memcmp( aList.Ptr(), bList.Ptr(), ( size_t )aList.Num() * sizeof( aList[0] ) ) == 0;
		};
		if( numAreas != legacyMap.numAreas || travelFlags != legacyMap.travelFlags ||
				!listsEqual( edges, legacyMap.edges ) ||
				!listsEqual( out, legacyMap.out ) ||
				!listsEqual( in, legacyMap.in ) ||
				!listsEqual( rev, legacyMap.rev ) ||
				!listsEqual( enabled, legacyMap.enabled ) ||
				!listsEqual( mutableArea, legacyMap.mutableArea ) ||
				!listsEqual( origin, legacyMap.origin ) ||
				!listsEqual( reachId, legacyMap.reachId ) )
		{
			common->Error( "idAASRouterMap::Build: flat/legacy router map mismatch for %s mask=0x%x", file->GetName(), mask );
		}
	}
#endif

	return true;
}

/*
============
idAASRouterMap::Write

  The file for the bake tool, every number little-endian:
	"RTG2"
	uint32 aasContentHash64 lo, uint32 aasContentHash64 hi, uint32 settingsHash32, uint32 runtimeFixes, uint32 profileMask
	int numAreas, int numEdges
	numEdges times: int from, int to, unsigned int time, int ordinal
	numAreas + 1 ints: out;  numAreas + 1 ints: in;  numEdges ints: rev
	numAreas times: byte enabled, byte mutableArea, byte 255
	numEdges unsigned ints: origin
	int 0
  The 255 and the last 0 say that the kinds of the doors and the doors' groups are for the bake tool to
  work out. The file is put together in memory and written with one call (a write per number would be a
  system call each); false when not every byte was written.
============
*/
bool idAASRouterMap::Write( idFile* f ) const
{
	int a;
	int e;
	if( f == NULL || numAreas < 0 || enabled.Num() < numAreas || mutableArea.Num() < numAreas )
	{
		return false;
	}
	const size_t expected = ( size_t )4 + ( size_t )20 + ( size_t )4 * 2
		+ ( size_t )16 * ( size_t )edges.Num()
		+ ( size_t )4 * ( ( size_t )out.Num() + ( size_t )in.Num() + ( size_t )rev.Num() )
		+ ( size_t )3 * ( size_t )numAreas
		+ ( size_t )4 * ( size_t )origin.Num()
		+ ( size_t )4;
	if( expected >= ( size_t )INT_MAX )
	{
		return false;
	}

	idFile_Memory mem( "routermap" );
	mem.PreAllocate( ( int )( expected + 1 ) );		// in one piece: the memory file grows by copying itself
	mem.Write( "RTG2", 4 );
	mem.WriteUnsignedInt( ( uint32 )( aasContentHash64 & 0xFFFFFFFFull ) );
	mem.WriteUnsignedInt( ( uint32 )( aasContentHash64 >> 32 ) );
	mem.WriteUnsignedInt( settingsHash32 );
	mem.WriteUnsignedInt( runtimeFixes );
	mem.WriteUnsignedInt( profileMask );
	mem.WriteInt( numAreas );
	mem.WriteInt( edges.Num() );
	for( e = 0; e < edges.Num(); e++ )
	{
		mem.WriteInt( edges[e].from );
		mem.WriteInt( edges[e].to );
		mem.WriteUnsignedInt( edges[e].time );
		mem.WriteInt( edges[e].ordinal );
	}
	for( a = 0; a < out.Num(); a++ )
	{
		mem.WriteInt( out[a] );
	}
	for( a = 0; a < in.Num(); a++ )
	{
		mem.WriteInt( in[a] );
	}
	for( e = 0; e < rev.Num(); e++ )
	{
		mem.WriteInt( rev[e] );
	}
	for( a = 0; a < numAreas; a++ )
	{
		mem.WriteUnsignedChar( enabled[a] );
		mem.WriteUnsignedChar( mutableArea[a] );
		mem.WriteUnsignedChar( 255 );
	}
	for( e = 0; e < origin.Num(); e++ )
	{
		mem.WriteUnsignedInt( origin[e] );
	}
	mem.WriteInt( 0 );

	return mem.Length() == ( int )expected && f->Write( mem.GetDataPtr(), mem.Length() ) == mem.Length();
}

