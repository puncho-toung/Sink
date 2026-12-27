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


#include "../../aas/AASFile_router.h"
#include "../../idlib/hashing/FNV64.h"
#include "AAS.h"
#include "AAS_router.h"

extern idCVar aas_runtimeFixes;

// The runtime is plain C++ with the standard library; four names of it are macros of the Windows headers.
// Its headers are included here and nowhere else (AAS_router.h says why).
#pragma push_macro( "min" )
#pragma push_macro( "max" )
#pragma push_macro( "near" )
#pragma push_macro( "far" )
#undef min
#undef max
#undef near
#undef far

#include <memory>
#include "../../libs/aasrouter/rt_gate.h"
#include "../../libs/aasrouter/rt_goaltable.h"
#include "../../libs/aasrouter/rt_mem.h"

#pragma pop_macro( "far" )
#pragma pop_macro( "near" )
#pragma pop_macro( "max" )
#pragma pop_macro( "min" )

// two macros of the runtime set the layout of its structs and the limits the files were baked with
static_assert( NL_PREFIX_CAP == 48, "the router files are baked with a patched-prefix limit of 48" );
static_assert( nl::MOUTH_LIMIT == 8 && nl::THROUGH_LIMIT == 40, "the router files are baked with these door limits" );

static idCVar aas_routerGoals( "aas_routerGoals", "32", CVAR_GAME | CVAR_INTEGER, "goal tables the baked router keeps per travel-flag set, 12 bytes per AAS area each; read when a map loads", 1, 4096 );
idCVar aas_routerDetourExpansions( "aas_routerDetourExpansions", "512", CVAR_GAME | CVAR_INTEGER, "WP-AD4: max A* expansions for idAASRouter LocalDetour around dynamic blocks (0 = immediate stock fallback)", 0, 8192 );

/*
===============================================================================

	idAASRouterProfile

	One set of router files beside an AAS file, for one travel-flag mask: the map, the files, and the
	runtime built from them. The runtime keeps references into the members above it, so the order of the
	members is the order they are made in and the reverse of the order they go in. Made with new in
	LoadProfile, never copied or moved, deleted in idAASRouter::Shutdown.

===============================================================================
*/
class idAASRouterProfile
{
public:
	idAASRouterProfile() : mask( 0 ), label( NULL ), active( false ), warned( false ), numWide( 0 ), numNecks( 0 ), numAsks( 0 ), numFound( 0 ),
		numDynBlockedAreas( 0 ), numDynBlockedEdges( 0 ), detourCurStamp( 0 ), numDetoursFound( 0 ), numDetoursNoRoute( 0 ), numDetoursUseStock( 0 )
	{
	}

	struct DetourHeapNode
	{
		nl::U f;
		nl::U g;
		nl::U area;
	};

	idStr							name;			// the AAS file's name, for what is printed
	int								mask;			// the travel flags the set serves
	const char* 					label;			// "walk" or "fly"
	bool							active;			// false: switched off, the stock routing serves the mask
	bool							warned;			// the switch-off was printed
	int								numWide;		// wide-door areas (the door layer's)
	int								numNecks;		// narrow necks (every other door of the door list)
	long long						numAsks;		// asks the set has answered (for aasStats)
	long long						numFound;		// ... of them with a route
	nl::Fixture4					map;			// the map; enabled says "an area of the mask", every door open; mutableArea says "a door of the set"
	std::vector<nl::U>				activeAreas;	// the areas the lists know (the mask's areas but the wide doors), ascending
	std::vector<nl::U>				index;			// per area: its place in activeAreas, NONE when it has none
	std::vector<nl::U>				origin;			// per edge: the time from the centre of its area to its start point
	std::vector<uint32>				edgeReachId;	// per edge: the file's reachability ID
	nl::Blob						listsBlob;		// the baked lists
	nl::Blob						layerBlob;		// the door layer, when the map has wide doors
	std::unique_ptr<nl::Runtime> 	rt;				// keeps references to listsBlob, map, activeAreas, index and origin
	std::unique_ptr<nl::Doors> 		doors;			// with a layer: keeps pointers into layerBlob and a reference to rt
	std::unique_ptr<nl::NeckDoors> 	neckDoors;		// with a layer: the gate in front of the doors
	std::unique_ptr<nl::NeckGate> 	gate;			// without a layer: the gate alone
	std::unique_ptr<nl::GoalTable> 	table;			// without a layer: the per-goal tables in front of the lists; keeps references to rt and gate
	// Without a layer: the necks that are shut; rt->closed points here. It goes before rt does, which is
	// safe because the runtime's destructor does not read through that pointer.
	std::vector<uint8_t>			closedArea;
	nl::GoalSide					goalSide;		// scratch of the asks across wide doors
	std::vector<nl::U>				doorChange;		// scratch of a door change: the doors of the set among the changed areas

	// WP-AD4 (Consult-10): Blocking-only dynamic overlay & dedicated A* detour scratch (never touches areaUpdate[])
	std::vector<uint8_t>			dynBlockedArea;
	std::vector<uint8_t>			dynBlockedEdge;
	int								numDynBlockedAreas;
	int								numDynBlockedEdges;
	std::vector<nl::U>				reachIdToEdge;
	std::vector<idVec3>				areaCenters;
	std::vector<uint32_t>			detourStamp;
	uint32_t						detourCurStamp;
	std::vector<nl::U>				detourG;
	std::vector<nl::U>				detourParentArea;
	std::vector<nl::U>				detourParentEdge;
	std::vector<DetourHeapNode>		detourHeap;
	long long						numDetoursFound;
	long long						numDetoursNoRoute;
	long long						numDetoursUseStock;
};

struct routerDetourCtx_t
{
	idAASRouterProfile*				profile;
	routerDetourHook_t				hook;
	void*							hookCtx;
};

struct routerDetourHeapGreater_t
{
	bool operator()( const idAASRouterProfile::DetourHeapNode& a, const idAASRouterProfile::DetourHeapNode& b ) const
	{
		return ( a.f > b.f ) || ( a.f == b.f && a.g > b.g );
	}
};

/*
============
LocalDetourCallback

WP-AD4 (Consult-10 Rule 3): Standalone bounded A* detour around dynamic blocks on dedicated scratch buffers.
Never touches idAASLocal::areaUpdate[]. Honors g.enabled, closedArea, gate->shut, dynBlockedArea, dynBlockedEdge,
and optional C2/ALT detourHook.
============
*/
static nl::GoalTable::AskResult LocalDetourCallback( void* rawCtx, nl::U startArea, nl::U goalArea, std::vector<nl::U>& outReaches )
{
	outReaches.clear();
	const routerDetourCtx_t* const dctx = static_cast<const routerDetourCtx_t*>( rawCtx );
	idAASRouterProfile* const p = dctx->profile;
	const int maxExpansions = aas_routerDetourExpansions.GetInteger();
	if( maxExpansions <= 0 )
	{
		p->numDetoursUseStock++;
		return nl::GoalTable::AskResult::UseStock;
	}

	const nl::FlatGraph& g = p->map.g;
	const nl::U N = g.n;
	if( startArea >= N || goalArea >= N || startArea == goalArea )
	{
		p->numDetoursNoRoute++;
		return nl::GoalTable::AskResult::NoRoute;
	}

	auto isAreaPassable = [&]( nl::U a ) -> bool
	{
		if( a >= N || !g.enabled[a] || p->dynBlockedArea[a] )
		{
			return false;
		}
		if( !p->closedArea.empty() && p->closedArea[a] )
		{
			return false;
		}
		if( p->gate )
		{
			const nl::U neck = p->gate->neckOf[a];
			if( neck != nl::NONE && p->gate->shut[neck] )
			{
				return false;
			}
		}
		return true;
	};

	if( !isAreaPassable( startArea ) || !isAreaPassable( goalArea ) )
	{
		p->numDetoursNoRoute++;
		return nl::GoalTable::AskResult::NoRoute;
	}

	auto computeH = [&]( nl::U v, nl::U& outH ) -> bool
	{
		if( v == goalArea )
		{
			outH = 0;
			return true;
		}
		const float dist = ( p->areaCenters[v] - p->areaCenters[goalArea] ).Length();
		nl::U h = ( nl::U )( dist * 0.25f );
		if( dctx->hook != NULL )
		{
			int hookH = 0;
			if( !dctx->hook( dctx->hookCtx, ( int )v, ( int )goalArea, p->mask, hookH ) )
			{
				return false;
			}
			if( hookH > 0 && ( nl::U )hookH > h )
			{
				h = ( nl::U )hookH;
			}
		}
		outH = h;
		return true;
	};

	nl::U startH = 0;
	if( !computeH( startArea, startH ) )
	{
		p->numDetoursNoRoute++;
		return nl::GoalTable::AskResult::NoRoute;
	}

	if( p->detourStamp.size() < ( size_t )N )
	{
		p->detourStamp.assign( ( size_t )N, 0u );
		p->detourCurStamp = 0u;
		p->detourG.resize( ( size_t )N );
		p->detourParentArea.resize( ( size_t )N );
		p->detourParentEdge.resize( ( size_t )N );
	}
	if( ++p->detourCurStamp == 0u )
	{
		std::fill( p->detourStamp.begin(), p->detourStamp.end(), ( uint32_t )0u );
		p->detourCurStamp = 1u;
	}
	const uint32_t stamp = p->detourCurStamp;

	p->detourHeap.clear();
	p->detourStamp[startArea] = stamp;
	p->detourG[startArea] = 0u;
	p->detourParentArea[startArea] = nl::NONE;
	p->detourParentEdge[startArea] = nl::NONE;
	p->detourHeap.push_back( { startH, 0u, startArea } );

	int expansions = 0;
	bool foundGoal = false;
	const routerDetourHeapGreater_t cmp;

	while( !p->detourHeap.empty() )
	{
		std::pop_heap( p->detourHeap.begin(), p->detourHeap.end(), cmp );
		const idAASRouterProfile::DetourHeapNode cur = p->detourHeap.back();
		p->detourHeap.pop_back();

		if( cur.g != p->detourG[cur.area] )
		{
			continue; // stale duplicate heap entry
		}
		if( cur.area == goalArea )
		{
			foundGoal = true;
			break;
		}
		if( expansions >= maxExpansions )
		{
			p->numDetoursUseStock++;
			return nl::GoalTable::AskResult::UseStock;
		}
		expansions++;

		const nl::U eBegin = g.out[cur.area];
		const nl::U eEnd = g.out[cur.area + 1];
		for( nl::U e = eBegin; e < eEnd; ++e )
		{
			if( p->dynBlockedEdge[e] )
			{
				continue;
			}
			const nl::Edge& edge = g.edges[e];
			const nl::U v = edge.to;
			if( !isAreaPassable( v ) )
			{
				continue;
			}
			const nl::W ng64 = ( nl::W )cur.g + ( nl::W )edge.w;
			const nl::U ng = ( ng64 >= ( nl::W )nl::BIG ) ? nl::BIG : ( nl::U )ng64;
			if( p->detourStamp[v] != stamp || ng < p->detourG[v] )
			{
				nl::U h = 0;
				if( !computeH( v, h ) )
				{
					continue;
				}
				p->detourStamp[v] = stamp;
				p->detourG[v] = ng;
				p->detourParentArea[v] = cur.area;
				p->detourParentEdge[v] = e;
				const nl::W nf64 = ( nl::W )ng + ( nl::W )h;
				const nl::U nf = ( nf64 >= ( nl::W )nl::NONE ) ? ( nl::NONE - 1u ) : ( nl::U )nf64;
				p->detourHeap.push_back( { nf, ng, v } );
				std::push_heap( p->detourHeap.begin(), p->detourHeap.end(), cmp );
			}
		}
	}

	if( !foundGoal )
	{
		p->numDetoursNoRoute++;
		return nl::GoalTable::AskResult::NoRoute;
	}

	nl::U u = goalArea;
	while( u != startArea )
	{
		const nl::U pe = p->detourParentEdge[u];
		const nl::U pa = p->detourParentArea[u];
		if( pe == nl::NONE || pa == nl::NONE || outReaches.size() >= ( size_t )N )
		{
			outReaches.clear();
			p->numDetoursNoRoute++;
			return nl::GoalTable::AskResult::NoRoute;
		}
		outReaches.push_back( pe );
		u = pa;
	}
	std::reverse( outReaches.begin(), outReaches.end() );
	p->numDetoursFound++;
	return nl::GoalTable::AskResult::Found;
}

/*
============
ReadBlobStatus

  a packed file through the file system; single ReadFile (no GetFileLength probe).
  outFound is true if the file existed in the VFS (even if empty or corrupt).
============
*/
static bool ReadBlobStatus( const char* name, nl::Blob& b, ID_TIME_T* time, bool& outFound )
{
	outFound = false;
	byte* data = NULL;
	const int len = fileSystem->ReadFile( name, ( void** )&data, time );
	if( len < 0 || data == NULL )
	{
		if( data != NULL )
		{
			fileSystem->FreeFile( data );
		}
		return false;
	}
	outFound = true;
	if( len == 0 )
	{
		fileSystem->FreeFile( data );
		return false;
	}
	b = nl::Blob();
	const bool ok = nl::BlobFromMemory( data, ( size_t )len, b );
	fileSystem->FreeFile( data );
	if( !ok )
	{
		b = nl::Blob();
	}
	return ok;
}

/*
============
ReadDoorList

  The areas that doors shut and open, as the files were baked with them: a text file of area numbers and
  nothing else. The AAS file marks every portal area as one that could be shut, far more than doors ever
  shut, and the lists are baked for the real doors only. Without the file the set has no door.
  A number that names no such area is a refusal.
============
*/
static void ReadDoorList( const char* name, const idAASRouterMap& map, std::vector<uint8_t>& isDoor )
{
	char* text = NULL;
	const int len = fileSystem->ReadFile( name, ( void** )&text, NULL );
	if( len <= 0 || text == NULL )
	{
		if( text != NULL )
		{
			fileSystem->FreeFile( text );
		}
		return;
	}
	bool bad = false;
	for( int i = 0; i < len && !bad; )
	{
		if( text[i] < '0' || text[i] > '9' )
		{
			i++;
			continue;
		}
		long long a = 0;
		while( i < len && text[i] >= '0' && text[i] <= '9' && a < 2147483647 )
		{
			a = a * 10 + ( text[i] - '0' );
			i++;
		}
		if( a >= map.numAreas || !map.mutableArea[( int )a] || !map.enabled[( int )a] )
		{
			bad = true;
		}
		else
		{
			isDoor[( size_t )a] = 1;
		}
	}
	fileSystem->FreeFile( text );
	if( bad )
	{
		throw std::runtime_error( "the door list names an area that the map does not mark as one that can be shut" );
	}
}

/*
============
ChangeProfileAreas

  Areas have been shut (enabled false) or opened, all the same way: ONE door change. The wide doors
  among them go to the door layer in one call, which works its tables out once; the narrow necks go to
  the gate, which is brought up to date once. An area that is no door of the set cannot be followed
  when it shuts (the lists would still route across it): a refusal, which switches the set off.
  Opening such an area changes nothing.
============
*/
static void ChangeProfileAreas( idAASRouterProfile* p, const int* areas, int numAreas, bool enabled, nl::Meter& m )
{
	p->doorChange.clear();
	const bool obstacleFix = AAS_ObstacleFixActive();
	bool dynChanged = false;
	for( int i = 0; i < numAreas; i++ )
	{
		const int areaNum = areas[i];
		if( areaNum <= 0 || areaNum >= ( int )p->map.g.n )
		{
			continue;
		}
		if( !p->map.g.mutableArea[areaNum] )
		{
			if( obstacleFix )
			{
				if( p->map.g.enabled[areaNum] )
				{
					const uint8_t newBlocked = enabled ? 0u : 1u;
					if( p->dynBlockedArea[areaNum] != newBlocked )
					{
						p->dynBlockedArea[areaNum] = newBlocked;
						p->numDynBlockedAreas += newBlocked ? 1 : -1;
						dynChanged = true;
					}
				}
			}
			else if( !enabled && p->map.g.enabled[areaNum] )
			{
				throw std::runtime_error( "an area was shut that is no door of the router files" );
			}
			continue;
		}
		p->doorChange.push_back( ( nl::U )areaNum );
	}
	bool tableCleared = false;
	if( !p->doorChange.empty() )
	{
		if( p->neckDoors )
		{
			p->neckDoors->Set( p->doorChange, enabled, m );
		}
		else
		{
			bool necks = false;
			for( const nl::U areaNum : p->doorChange )
			{
				const nl::U k = p->gate->neckOf[areaNum];
				if( k != nl::NONE )
				{
					p->gate->shut[k] = enabled ? 0 : 1;
					p->closedArea[areaNum] = enabled ? 0 : 1;
					necks = true;
				}
			}
			if( necks )
			{
				p->gate->Update( m );
				if( p->table )
				{
					p->table->Clear();		// any door change may change any answer
					tableCleared = true;
				}
			}
		}
	}
	if( dynChanged && !tableCleared && p->table )
	{
		p->table->Clear();		// Rules 1 & 2: any dynamic block/unblock voids goal table slots
	}
}

/*
============
LoadProfile

  Loads one set from the files beside the AAS file: builds the map, reads the door list, the lists and the
  optional door layer, tells wide doors from narrow necks, and brings the doors to the file's present state.
  NULL when the map has no lists file for the mask (nothing is said), or when anything fails, a refusal of
  the runtime included (said once).
============
*/
static idAASRouterProfile* LoadProfile( idAASFile* file, const char* aasFileName, int mask, const char* label )
{
	nl::Blob listsBlob;
	ID_TIME_T listsTime = FILE_NOT_FOUND_TIMESTAMP;
	bool listsFound = false;
	idStr listsName = va( "%s.%s.nlw5", aasFileName, label );
	bool listsOk = ReadBlobStatus( listsName.c_str(), listsBlob, &listsTime, listsFound );
	if( !listsFound )
	{
		listsName = va( "%s.%s.nlw4", aasFileName, label );
		listsOk = ReadBlobStatus( listsName.c_str(), listsBlob, &listsTime, listsFound );
		if( !listsFound )
		{
			return NULL;
		}
	}
	if( !listsOk )
	{
		common->Warning( "AAS router: %s (%s): cannot read the lists file %s", aasFileName, label, listsName.c_str() );
		return NULL;
	}
	idAASRouterProfile* p = new( TAG_AAS ) idAASRouterProfile();
	p->name = aasFileName;
	p->mask = mask;
	p->label = label;
	p->listsBlob = std::move( listsBlob );
	try
	{
		idAASRouterMap built;
		idStr error;
		if( !built.Build( file, mask, error ) )
		{
			throw std::runtime_error( error.c_str() );
		}
		nl::FlatGraph& g = p->map.g;
		const nl::U numAreas = ( nl::U )built.numAreas;
		g.n = numAreas;
		g.edges.resize( ( size_t )built.edges.Num() );
		for( int e = 0; e < built.edges.Num(); e++ )
		{
			g.edges[e].from = ( nl::U )built.edges[e].from;
			g.edges[e].to = ( nl::U )built.edges[e].to;
			g.edges[e].w = built.edges[e].time;
			g.edges[e].ordinal = ( nl::U )built.edges[e].ordinal;
		}
		g.out.assign( built.out.Ptr(), built.out.Ptr() + built.out.Num() );
		g.in.assign( built.in.Ptr(), built.in.Ptr() + built.in.Num() );
		g.rev.assign( built.rev.Ptr(), built.rev.Ptr() + built.rev.Num() );
		g.enabled.assign( built.enabled.Ptr(), built.enabled.Ptr() + built.enabled.Num() );
		p->origin.assign( built.origin.Ptr(), built.origin.Ptr() + built.origin.Num() );
		p->edgeReachId.assign( built.reachId.Ptr(), built.reachId.Ptr() + built.reachId.Num() );

		// WP-AD4 (Consult-10): Initialize blocking-only dynamic overlay tables and area centers
		p->dynBlockedArea.assign( ( size_t )numAreas, 0u );
		p->dynBlockedEdge.assign( g.edges.size(), 0u );
		p->numDynBlockedAreas = 0;
		p->numDynBlockedEdges = 0;
		size_t reachTableSize = ( size_t )file->GetNumReachabilities();
		for( size_t e = 0; e < p->edgeReachId.size(); e++ )
		{
			if( ( size_t )p->edgeReachId[e] + 1 > reachTableSize )
			{
				reachTableSize = ( size_t )p->edgeReachId[e] + 1;
			}
		}
		p->reachIdToEdge.assign( reachTableSize, nl::NONE );
		for( size_t e = 0; e < p->edgeReachId.size(); e++ )
		{
			p->reachIdToEdge[p->edgeReachId[e]] = ( nl::U )e;
		}
		p->areaCenters.resize( ( size_t )numAreas );
		for( nl::U a = 0; a < numAreas; a++ )
		{
			p->areaCenters[a] = file->GetArea( ( int )a ).center;
		}

		// the doors of the set: the list the files were baked with
		g.mutableArea.assign( ( size_t )numAreas, 0 );
		ReadDoorList( va( "%s.%s.rtd", aasFileName, label ), built, g.mutableArea );

		if( p->listsBlob.Has( "stamp" ) )
		{
			const std::vector<uint8_t>& stamp = p->listsBlob.Get( "stamp" );
			if( stamp.size() != 36 )
			{
				throw std::runtime_error( "router stamp section has wrong size" );
			}
			const nl::U stampVer = ( nl::U )nl::Rd( stamp.data(), 4 );
			const nl::W aasHash = nl::Rd( stamp.data() + 4, 8 );
			const nl::W rtdHash = nl::Rd( stamp.data() + 12, 8 );
			const nl::U setHash = ( nl::U )nl::Rd( stamp.data() + 20, 4 );
			const nl::U rtFixes = ( nl::U )nl::Rd( stamp.data() + 24, 4 );
			const nl::U profMask = ( nl::U )nl::Rd( stamp.data() + 28, 4 );
			const nl::U reserved = ( nl::U )nl::Rd( stamp.data() + 32, 4 );
			const nl::W curRtdHash = FNV64_HashMutableAreas( g.mutableArea.data(), numAreas );
			const nl::U curFixes = aas_runtimeFixes.GetBool() ? 1u : 0u;
			if( stampVer != 1u )
			{
				throw std::runtime_error( "unsupported router stamp version" );
			}
			if( reserved != 0u )
			{
				throw std::runtime_error( "nonzero router stamp reserved field" );
			}
			if( aasHash != file->GetContentHash64() )
			{
				throw std::runtime_error( "router lists contentHash64 does not match the AAS file; bake them again (rbdmap routerMap)" );
			}
			if( rtdHash != curRtdHash )
			{
				throw std::runtime_error( "router lists rtdContentHash64 does not match the .rtd door list; bake them again" );
			}
			if( setHash != file->GetSettings().ComputeHash32() )
			{
				throw std::runtime_error( "router lists settingsHash32 does not match the AAS file" );
			}
			if( rtFixes != curFixes )
			{
				throw std::runtime_error( "router lists were baked with a different aas_runtimeFixes setting" );
			}
			if( profMask != ( nl::U )mask )
			{
				throw std::runtime_error( "router lists profileMask does not match this profile" );
			}
		}
		else
		{
			// Legacy pre-AD7 .nlw4 without "stamp": keep timestamp comparison.
			const ID_TIME_T aasTime = file->GetFileTime();
			if( aasTime > 0 && listsTime > 0 && listsTime < aasTime )
			{
				throw std::runtime_error( "the lists are older than the AAS file; bake them again (rbdmap routerMap)" );
			}
		}

		const idStr layerName = va( "%s.%s.nld4", aasFileName, label );
		bool hasLayer = false;
		const bool layerOk = ReadBlobStatus( layerName.c_str(), p->layerBlob, NULL, hasLayer );
		if( hasLayer && !layerOk )
		{
			throw std::runtime_error( "cannot read the door layer" );
		}

		// wide doors (the door layer names them) and narrow necks (every other door)
		std::vector<nl::U> wide;
		s3c::DoorClassification kinds;
		kinds.loop.assign( ( size_t )numAreas, 0 );
		kinds.forced.assign( ( size_t )numAreas, 0 );
		if( hasLayer )
		{
			const std::vector<uint8_t>& doorAreas = p->layerBlob.Get( "door.area" );
			if( doorAreas.size() % 10 )
			{
				throw std::runtime_error( "the door layer is cut off" );
			}
			wide.resize( doorAreas.size() / 10 );
			for( size_t i = 0; i < wide.size(); i++ )
			{
				const nl::U area = ( nl::U )nl::Rd( &doorAreas[i * 10], 4 );
				if( area >= numAreas || !g.mutableArea[area] )
				{
					throw std::runtime_error( "the door layer names an area that the door list does not" );
				}
				wide[i] = area;
				kinds.loop[area] = 1;
			}
		}
		for( nl::U a = 0; a < numAreas; a++ )
		{
			kinds.loopCount += kinds.loop[a];
			if( g.mutableArea[a] && !kinds.loop[a] )
			{
				kinds.forced[a] = 1;
				kinds.forcedCount++;
			}
		}
		p->numWide = ( int )wide.size();
		p->numNecks = ( int )kinds.forcedCount;

		// the areas the lists know: the mask's areas but the wide doors
		p->index.assign( ( size_t )numAreas, nl::NONE );
		for( nl::U a = 0; a < numAreas; a++ )
		{
			if( g.enabled[a] && !kinds.loop[a] )
			{
				p->index[a] = ( nl::U )p->activeAreas.size();
				p->activeAreas.push_back( a );
			}
		}

		p->rt.reset( new( TAG_AAS ) nl::Runtime( p->listsBlob, p->map, p->activeAreas, p->index, p->origin ) );

		nl::Meter m;
		if( hasLayer )
		{
			p->doors.reset( new( TAG_AAS ) nl::Doors( p->layerBlob, p->listsBlob, *p->rt ) );
			p->neckDoors.reset( new( TAG_AAS ) nl::NeckDoors( *p->rt, *p->doors, p->map, kinds ) );
			p->goalSide = nl::GoalSide( p->doors->D );
			p->neckDoors->Set( wide, true, m );		// the layer starts with every wide door shut
		}
		else
		{
			p->gate.reset( new( TAG_AAS ) nl::NeckGate( p->map, kinds ) );
			p->closedArea.assign( ( size_t )numAreas, 0 );
			p->rt->closed = p->closedArea.data();
			p->table.reset( new( TAG_AAS ) nl::GoalTable( *p->rt, *p->gate, ( nl::U )aas_routerGoals.GetInteger() ) );
		}

		// the file's present state: every area that is shut now, as one door change (an area that is no
		// door of the set is a refusal)
		idList<int, TAG_AAS> shut;
		for( int a = 1; a < built.numAreas; a++ )
		{
			if( file->GetArea( a ).travelFlags & TFL_INVALID )
			{
				shut.Append( a );
			}
		}
		ChangeProfileAreas( p, shut.Ptr(), shut.Num(), false, m );

		p->active = true;
		common->Printf( "AAS router: %s (%s): %d areas, %d reaches, lists %d bytes, door layer %d bytes, %d wide door areas, %d narrow necks\n",
						aasFileName, label, ( int )numAreas, ( int )g.edges.size(), ( int )p->listsBlob.Bytes(), ( int )p->layerBlob.Bytes(), p->numWide, p->numNecks );
		if( p->table )
		{
			common->Printf( "AAS router: %s (%s): %d goal tables, %d KB\n", aasFileName, label, ( int )p->table->slots.size(), ( int )( p->table->Bytes() >> 10 ) );
		}
	}
	catch( const std::exception& e )
	{
		common->Warning( "AAS router: %s (%s): %s", aasFileName, label, e.what() );
		delete p;
		return NULL;
	}
	return p;
}

/*
============
SwitchOff

  a refusal: the set serves no more asks and follows no more doors; said once
============
*/
static void SwitchOff( idAASRouterProfile* p, const char* why )
{
	p->active = false;
	if( !p->warned )
	{
		p->warned = true;
		common->Warning( "AAS router: %s (%s) switched off: %s", p->name.c_str(), p->label, why );
	}
}

/*
============
idAASRouter::idAASRouter
============
*/
idAASRouter::idAASRouter()
{
	profiles[0] = NULL;
	profiles[1] = NULL;
	changedEnabled = false;
	keeping = 0;
	reachKeeping = 0;
	reachDirty[0] = false;
	reachDirty[1] = false;
	detourHook = NULL;
	detourHookCtx = NULL;
}

/*
============
idAASRouter::~idAASRouter
============
*/
idAASRouter::~idAASRouter()
{
	Shutdown();
}

/*
============
idAASRouter::Init
============
*/
int idAASRouter::Init( idAASFile* file, const char* aasFileName )
{
	Shutdown();
	profiles[0] = LoadProfile( file, aasFileName, TFL_WALK | TFL_AIR, "walk" );
	profiles[1] = LoadProfile( file, aasFileName, TFL_WALK | TFL_AIR | TFL_FLY, "fly" );
	return ( profiles[0] != NULL ? 1 : 0 ) + ( profiles[1] != NULL ? 1 : 0 );
}

/*
============
idAASRouter::Shutdown
============
*/
void idAASRouter::Shutdown()
{
	delete profiles[0];
	profiles[0] = NULL;
	delete profiles[1];
	profiles[1] = NULL;
	changed.Clear();
	keeping = 0;
	reachKeeping = 0;
	reachDirty[0] = false;
	reachDirty[1] = false;
}

/*
============
idAASRouter::Route

  One ask. The narrow necks (the gate) and the wide doors (the layer) say whether the pair is connected
  under the current doors; the lists give the route. A refusal switches the set off and the stock routing
  answers this ask and every later one.
============
*/
bool idAASRouter::Route( int areaNum, int goalAreaNum, int travelFlags, bool& found, int& travelTime, uint32& reachId )
{
	reachId = AAS_REACH_NONE;
	idAASRouterProfile* p = NULL;
	for( int i = 0; i < 2; i++ )
	{
		if( profiles[i] != NULL && profiles[i]->mask == travelFlags && profiles[i]->active )
		{
			p = profiles[i];
			break;
		}
	}
	if( p == NULL )
	{
		return false;
	}
	found = false;
	travelTime = 0;
	if( areaNum <= 0 || areaNum >= ( int )p->map.g.n || goalAreaNum <= 0 || goalAreaNum >= ( int )p->map.g.n || areaNum == goalAreaNum )
	{
		found = ( areaNum == goalAreaNum );
		p->numAsks++;
		p->numFound += found ? 1 : 0;
		return true;
	}
	try
	{
		nl::Meter m;
		bool ok = false;
		nl::U first = nl::NONE;
		nl::W time = 0;
		if( p->neckDoors )
		{
			// WP-AD4 (Consult-10 Rule 5): Door-layer set falls back to stock while dynamically blocked (never SwitchOff!)
			if( p->numDynBlockedAreas > 0 || p->numDynBlockedEdges > 0 )
			{
				return false;
			}
			const nl::DoorRoute a = p->neckDoors->Ask( ( nl::U )areaNum, ( nl::U )goalAreaNum, p->goalSide, m );
			ok = a.found;
			first = a.first;
			time = a.time;
		}
		else
		{
			// The game asks again at every area and every tic. Asked afresh each time the lists may loop: only the
			// route that one ask fixes is proven. The goal's table keeps, per area, the reach of a route that was
			// written out whole, so a walk that asks at every area follows written routes to the goal.
			const bool hasDyn = ( p->numDynBlockedAreas > 0 || p->numDynBlockedEdges > 0 );
			nl::GoalTable::DynOverlay ov;
			routerDetourCtx_t dctx = { p, detourHook, detourHookCtx };
			if( hasDyn )
			{
				ov.blockedArea = p->dynBlockedArea.data();
				ov.blockedEdge = p->dynBlockedEdge.data();
				ov.detour = LocalDetourCallback;
				ov.ctx = &dctx;
			}
			const nl::GoalTable::AskResult ar = p->table->Ask3( ( nl::U )areaNum, ( nl::U )goalAreaNum, first, time, m, hasDyn ? &ov : nullptr );
			if( ar == nl::GoalTable::AskResult::UseStock )
			{
				found = false;
				travelTime = 0;
				reachId = AAS_REACH_NONE;
				return false; // stock fallback, NEVER SwitchOff!
			}
			ok = ( ar == nl::GoalTable::AskResult::Found );
		}
		if( ok )
		{
			if( first == nl::NONE || first >= p->edgeReachId.size() )
			{
				throw std::runtime_error( "a route without its first reach" );
			}
			reachId = p->edgeReachId[first];
			travelTime = time > 2147483647 ? 2147483647 : ( int )time;
			found = true;
			p->numFound++;
		}
		p->numAsks++;
		return true;
	}
	catch( const std::exception& e )
	{
		SwitchOff( p, e.what() );
		found = false;
		travelTime = 0;
		reachId = AAS_REACH_NONE;
		return false;
	}
}

/*
============
idAASRouter::PrintStats

  per loaded set: whether it is on, and the asks it has answered since it was loaded
============
*/
void idAASRouter::PrintStats() const
{
	for( int i = 0; i < 2; i++ )
	{
		const idAASRouterProfile* p = profiles[i];
		if( p == NULL )
		{
			continue;
		}
		common->Printf( "AAS router: %s (%s): %s, %lld asks answered, %lld of them with a route\n",
						p->name.c_str(), p->label, p->active ? "on" : "switched off", p->numAsks, p->numFound );
		if( p->table )
		{
			common->Printf( "AAS router: %s (%s): goal tables: %lld new pairs, %lld goals replaced, %lld times voided\n",
							p->name.c_str(), p->label, ( long long )p->table->misses, ( long long )p->table->evictions, ( long long )p->table->clears );
		}
		if( p->numDynBlockedAreas > 0 || p->numDynBlockedEdges > 0 || p->numDetoursFound > 0 || p->numDetoursNoRoute > 0 || p->numDetoursUseStock > 0 )
		{
			common->Printf( "AAS router: %s (%s): dynBlocks areas=%d edges=%d, detours found=%lld noRoute=%lld useStock=%lld\n",
							p->name.c_str(), p->label, p->numDynBlockedAreas, p->numDynBlockedEdges,
							p->numDetoursFound, p->numDetoursNoRoute, p->numDetoursUseStock );
		}
	}
}

/*
============
idAASRouter::BeginAreaChanges
============
*/
void idAASRouter::BeginAreaChanges()
{
	keeping++;
}

/*
============
idAASRouter::SetAreaEnabled
============
*/
void idAASRouter::SetAreaEnabled( int areaNum, bool enabled )
{
	if( changed.Num() != 0 && changedEnabled != enabled )
	{
		MakeAreaChanges();		// one door change shuts or opens, not both
	}
	changedEnabled = enabled;
	changed.Append( areaNum );
	if( keeping == 0 )
	{
		MakeAreaChanges();
	}
}

/*
============
idAASRouter::EndAreaChanges
============
*/
void idAASRouter::EndAreaChanges()
{
	if( keeping > 0 )
	{
		keeping--;
	}
	if( keeping == 0 )
	{
		MakeAreaChanges();
	}
}

/*
============
idAASRouter::MakeAreaChanges

  the kept areas as one door change, in every set that is loaded and not switched off
============
*/
void idAASRouter::MakeAreaChanges()
{
	if( changed.Num() == 0 )
	{
		return;
	}
	for( int i = 0; i < 2; i++ )
	{
		idAASRouterProfile* p = profiles[i];
		if( p == NULL || !p->active )
		{
			continue;
		}
		try
		{
			nl::Meter m;
			ChangeProfileAreas( p, changed.Ptr(), changed.Num(), changedEnabled, m );
		}
		catch( const std::exception& e )
		{
			SwitchOff( p, e.what() );
		}
	}
	changed.SetNum( 0 );
}

/*
============
idAASRouter::BeginReachChanges
============
*/
void idAASRouter::BeginReachChanges()
{
	reachKeeping++;
}

/*
============
idAASRouter::SetReachBlocked
============
*/
void idAASRouter::SetReachBlocked( uint32 reachId, bool blocked )
{
	const uint8_t newBlocked = blocked ? 1u : 0u;
	for( int i = 0; i < 2; i++ )
	{
		idAASRouterProfile* p = profiles[i];
		if( p == NULL || !p->active )
		{
			continue;
		}
		if( ( size_t )reachId >= p->reachIdToEdge.size() )
		{
			continue;
		}
		const nl::U e = p->reachIdToEdge[( size_t )reachId];
		if( e == nl::NONE || ( size_t )e >= p->dynBlockedEdge.size() )
		{
			continue;
		}
		if( p->dynBlockedEdge[( size_t )e] != newBlocked )
		{
			p->dynBlockedEdge[( size_t )e] = newBlocked;
			p->numDynBlockedEdges += newBlocked ? 1 : -1;
			reachDirty[i] = true;
		}
	}
	if( reachKeeping == 0 )
	{
		CommitReachChanges();
	}
}

/*
============
idAASRouter::EndReachChanges
============
*/
void idAASRouter::EndReachChanges()
{
	if( reachKeeping > 0 )
	{
		reachKeeping--;
	}
	if( reachKeeping == 0 )
	{
		CommitReachChanges();
	}
}

/*
============
idAASRouter::CommitReachChanges
============
*/
void idAASRouter::CommitReachChanges()
{
	for( int i = 0; i < 2; i++ )
	{
		if( !reachDirty[i] )
		{
			continue;
		}
		reachDirty[i] = false;
		idAASRouterProfile* p = profiles[i];
		if( p != NULL && p->active && p->table )
		{
			p->table->Clear();
		}
	}
}

/*
============
idAASRouter::ClearAllDynamicReachBlocks
============
*/
void idAASRouter::ClearAllDynamicReachBlocks()
{
	for( int i = 0; i < 2; i++ )
	{
		idAASRouterProfile* p = profiles[i];
		reachDirty[i] = false;
		if( p == NULL )
		{
			continue;
		}
		if( p->numDynBlockedEdges > 0 )
		{
			std::fill( p->dynBlockedEdge.begin(), p->dynBlockedEdge.end(), ( uint8_t )0u );
			p->numDynBlockedEdges = 0;
			if( p->active && p->table )
			{
				p->table->Clear();
			}
		}
	}
	reachKeeping = 0;
}

/*
============
idAASRouter::SetDetourHook
============
*/
void idAASRouter::SetDetourHook( routerDetourHook_t fn, void* ctx )
{
	detourHook = fn;
	detourHookCtx = ctx;
}

/*
============
idAASRouter::IsProfileActive
============
*/
bool idAASRouter::IsProfileActive( int idx ) const
{
	if( idx < 0 || idx >= 2 )
	{
		return false;
	}
	return ( profiles[idx] != NULL && profiles[idx]->active );
}

/*
============
idAASRouter::GetDynamicBlockCounts
============
*/
void idAASRouter::GetDynamicBlockCounts( int idx, int& areas, int& edges ) const
{
	areas = 0;
	edges = 0;
	if( idx >= 0 && idx < 2 && profiles[idx] != NULL )
	{
		areas = profiles[idx]->numDynBlockedAreas;
		edges = profiles[idx]->numDynBlockedEdges;
	}
}

/*
============
idAASRouter::GetDetourStats
============
*/
void idAASRouter::GetDetourStats( int idx, long long& found, long long& noRoute, long long& useStock ) const
{
	found = 0;
	noRoute = 0;
	useStock = 0;
	if( idx >= 0 && idx < 2 && profiles[idx] != NULL )
	{
		found = profiles[idx]->numDetoursFound;
		noRoute = profiles[idx]->numDetoursNoRoute;
		useStock = profiles[idx]->numDetoursUseStock;
	}
}

/*
============
idAASRouter::GetTableClears
============
*/
long long idAASRouter::GetTableClears( int idx ) const
{
	if( idx >= 0 && idx < 2 && profiles[idx] != NULL && profiles[idx]->table )
	{
		return ( long long )profiles[idx]->table->clears;
	}
	return 0;
}

#if !defined( ID_RETAIL )
/*
============
AAS_RunRouterBinaryUnitTests

WP-AD7: Self-contained in-memory verification of nlw5 (oob==13, farb==13, ordBytes==2, patchStride==5,
iob==14 > 13 backward traversal), nlw4 backward compatibility, and .nld4 Deg > 255 refusal.
============
*/
bool AAS_RunRouterBinaryUnitTests( idStr& outReport )
{
	outReport.Clear();
	int passed = 0;
	int failed = 0;

	auto Fail = [&]( const char* msg )
	{
		failed++;
		outReport += va( "  [FAIL] %s\n", msg );
	};
	auto Pass = [&]( const char* msg )
	{
		passed++;
		outReport += va( "  [PASS] %s\n", msg );
	};

	auto SerializeAndParseBlob = []( const nl::Blob& src, nl::Blob& dst ) -> bool
	{
		std::vector<uint8_t> bytes;
		const char magic[8] = { 'N', 'L', 'W', '2', 'P', 'A', 'C', 'K' };
		bytes.insert( bytes.end(), magic, magic + 8 );
		nl::Put( bytes, src.sec.size(), 4 );
		for( size_t s = 0; s < src.sec.size(); s++ )
		{
			char name[24] = {};
			const size_t copyLen = std::min<size_t>( 23, src.sec[s].first.size() );
			memcpy( name, src.sec[s].first.data(), copyLen );
			bytes.insert( bytes.end(), name, name + 24 );
			nl::Put( bytes, src.sec[s].second.size(), 8 );
			bytes.insert( bytes.end(), src.sec[s].second.begin(), src.sec[s].second.end() );
		}
		dst = nl::Blob();
		return nl::BlobFromMemory( bytes.data(), bytes.size(), dst );
	};

	struct RawEdgeSpec
	{
		nl::U from;
		nl::U to;
		nl::U w;
	};

	auto BuildTestFixture = []( nl::U numAreas, const std::vector<uint8_t>& enabled, const std::vector<uint8_t>& mutableArea,
								const std::vector<RawEdgeSpec>& rawEdges, nl::Fixture4& f,
								std::vector<nl::U>& active, std::vector<nl::U>& index, std::vector<nl::U>& origin )
	{
		f = nl::Fixture4();
		f.g.n = numAreas;
		f.g.enabled = enabled;
		f.g.mutableArea = mutableArea;
		std::vector<nl::U> degOut( numAreas, 0 );
		for( const RawEdgeSpec& re : rawEdges )
		{
			degOut[re.from]++;
		}
		f.g.out.assign( numAreas + 1, 0 );
		for( nl::U a = 1; a <= numAreas; a++ )
		{
			f.g.out[a] = f.g.out[a - 1] + degOut[a - 1];
		}
		const nl::U numEdges = f.g.out[numAreas];
		f.g.edges.resize( numEdges );
		std::vector<nl::U> curOut = f.g.out;
		std::vector<nl::U> curOrd( numAreas, 0 );
		for( const RawEdgeSpec& re : rawEdges )
		{
			const nl::U idx = curOut[re.from]++;
			f.g.edges[idx] = { re.from, re.to, re.w, curOrd[re.from]++ };
		}
		f.g.in.assign( numAreas + 1, 0 );
		for( const nl::Edge& e : f.g.edges )
		{
			f.g.in[e.to + 1]++;
		}
		for( nl::U a = 1; a <= numAreas; a++ )
		{
			f.g.in[a] += f.g.in[a - 1];
		}
		f.g.rev.resize( numEdges );
		std::vector<nl::U> curIn = f.g.in;
		for( nl::U e = 0; e < numEdges; e++ )
		{
			f.g.rev[curIn[f.g.edges[e].to]++] = e;
		}
		origin.assign( numEdges, 1 );
		active.clear();
		index.assign( numAreas, nl::NONE );
		for( nl::U a = 0; a < numAreas; a++ )
		{
			if( f.g.enabled[a] && !f.g.mutableArea[a] )
			{
				index[a] = ( nl::U )active.size();
				active.push_back( a );
			}
		}
	};

	auto FindInOrd = []( const nl::Fixture4& f, nl::U area, nl::U edgeIdx ) -> nl::U
	{
		for( nl::U j = f.g.in[area]; j < f.g.in[area + 1]; j++ )
		{
			if( f.g.rev[j] == edgeIdx )
			{
				return j - f.g.in[area];
			}
		}
		return nl::NONE;
	};

	struct TestLevelSpec
	{
		nl::U cap = 128;
		nl::U K = 4;
		nl::U range = 1000;
		nl::U m = 0;
		std::vector<nl::U> wpArea;
		std::vector<nl::U> outW, outT, outOrd;
		std::vector<nl::U> inW, inT, inOrd, inFar;
		std::vector<nl::U> hopIndex, hopZ, hopKind, hopLong;
		std::vector<nl::U> longOff, longLen, longTime, pathOrds;
		std::vector<std::vector<std::tuple<nl::U, nl::U, nl::U>>> cols;	// per y: (x, h, hop)
	};
	struct TestPatchSpec
	{
		nl::U goal;
		nl::U area;
		nl::U ord;
	};

	auto BuildPackedListsBlob = [&]( nl::U version, nl::U n, nl::U maxPrefix, nl::U maxBack,
									 const TestLevelSpec& lv,
									 const std::vector<TestPatchSpec>& startP,
									 const std::vector<TestPatchSpec>& contP,
									 nl::Blob& outBlob ) -> bool
	{
		nl::Blob b;
		nl::U maxOrd = 0;
		for( nl::U o : lv.pathOrds )
		{
			maxOrd = std::max( maxOrd, o );
		}
		for( const TestPatchSpec& p : startP )
		{
			maxOrd = std::max( maxOrd, p.ord );
		}
		for( const TestPatchSpec& p : contP )
		{
			maxOrd = std::max( maxOrd, p.ord );
		}
		const nl::U ordBytes = ( version == 5 && maxOrd >= 255 ) ? 2 : 1;

		nl::W maxT = 1, maxOO = 0, maxIO = 0, maxFar = 0, maxH = 1, maxHop = 0;
		for( size_t r = 0; r < lv.outW.size(); r++ )
		{
			if( lv.outW[r] != nl::NONE )
			{
				maxT = std::max<nl::W>( maxT, lv.outT[r] );
			}
			if( lv.outOrd[r] != nl::NONE )
			{
				maxOO = std::max<nl::W>( maxOO, lv.outOrd[r] );
			}
		}
		for( size_t r = 0; r < lv.inW.size(); r++ )
		{
			if( lv.inW[r] != nl::NONE )
			{
				maxT = std::max<nl::W>( maxT, lv.inT[r] );
			}
			if( lv.inOrd[r] != nl::NONE )
			{
				maxIO = std::max<nl::W>( maxIO, lv.inOrd[r] );
			}
			if( lv.inFar[r] != nl::NONE )
			{
				maxFar = std::max<nl::W>( maxFar, lv.inFar[r] );
			}
		}
		for( nl::U y = 0; y < lv.m; y++ )
		{
			for( const auto& ent : lv.cols[y] )
			{
				maxH = std::max<nl::W>( maxH, std::get<1>( ent ) );
				maxHop = std::max<nl::W>( maxHop, std::get<2>( ent ) );
			}
		}

		const nl::U wb = nl::BitsFor( lv.m );
		const nl::U tb = nl::BitsFor( maxT );
		const nl::U oob = nl::BitsFor( maxOO + 1 );
		const nl::U iob = nl::BitsFor( maxIO + 1 );
		const nl::U farb = nl::BitsFor( maxFar + 1 );
		const nl::U hb = nl::BitsFor( maxH );
		const nl::U hopb = nl::BitsFor( maxHop );
		const nl::U db = 8;
		const nl::U lb = lv.longOff.empty() ? 0 : nl::BitsFor( lv.longOff.size() );
		const nl::W pad = ( nl::W( 1 ) << wb ) - 1;
		const nl::W ooNone = ( nl::W( 1 ) << oob ) - 1;
		const nl::W ioNone = ( nl::W( 1 ) << iob ) - 1;
		const nl::W farNone = ( nl::W( 1 ) << farb ) - 1;
		const nl::W lNone = lb ? ( ( nl::W( 1 ) << lb ) - 1 ) : 0;

		auto& meta = b.Add( "meta" );
		nl::Put( meta, version, 4 );
		nl::Put( meta, n, 4 );
		nl::Put( meta, 1, 4 );
		nl::Put( meta, maxPrefix, 4 );
		nl::Put( meta, maxBack, 4 );
		if( version == 5 )
		{
			nl::Put( meta, ordBytes, 4 );
		}
		for( nl::U v : { lv.cap, lv.K, lv.range, lv.m, wb, tb, oob, iob, farb, hb, hopb, db, lb } )
		{
			nl::Put( meta, v, 4 );
		}

		auto& wa = b.Add( nl::Sec( 0, "wpArea" ) );
		for( nl::U w = 0; w < lv.m; w++ )
		{
			nl::Put( wa, lv.wpArea[w], 3 );
		}
		const size_t recs = size_t( n ) * lv.K;
		{
			nl::BitPut op{ b.Add( nl::Sec( 0, "out" ) ) };
			for( size_t r = 0; r < recs; r++ )
			{
				if( lv.outW[r] == nl::NONE )
				{
					op.Put( pad, wb );
					op.Put( 0, tb );
					op.Put( ooNone, oob );
				}
				else
				{
					op.Put( lv.outW[r], wb );
					op.Put( lv.outT[r], tb );
					op.Put( lv.outOrd[r] == nl::NONE ? ooNone : nl::W( lv.outOrd[r] ), oob );
				}
			}
		}
		{
			nl::BitPut ip{ b.Add( nl::Sec( 0, "in" ) ) };
			for( size_t r = 0; r < recs; r++ )
			{
				if( lv.inW[r] == nl::NONE )
				{
					ip.Put( pad, wb );
					ip.Put( 0, tb );
					ip.Put( ioNone, iob );
					ip.Put( farNone, farb );
				}
				else
				{
					ip.Put( lv.inW[r], wb );
					ip.Put( lv.inT[r], tb );
					ip.Put( lv.inOrd[r] == nl::NONE ? ioNone : nl::W( lv.inOrd[r] ), iob );
					ip.Put( lv.inFar[r] == nl::NONE ? farNone : nl::W( lv.inFar[r] ), farb );
				}
			}
		}
		auto& hi = b.Add( nl::Sec( 0, "hopIndex" ) );
		for( nl::U x = 0; x <= lv.m; x++ )
		{
			nl::Put( hi, lv.hopIndex[x], 4 );
		}
		{
			nl::BitPut hp{ b.Add( nl::Sec( 0, "hops" ) ) };
			for( size_t k = 0; k < lv.hopZ.size(); k++ )
			{
				hp.Put( lv.hopZ[k], wb );
				hp.Put( lv.hopKind[k], 2 );
				if( lb )
				{
					hp.Put( lv.hopLong[k] == nl::NONE ? lNone : nl::W( lv.hopLong[k] ), lb );
				}
			}
		}
		auto& lg = b.Add( nl::Sec( 0, "long" ) );
		for( size_t k = 0; k < lv.longOff.size(); k++ )
		{
			nl::Put( lg, nl::W( lv.longOff[k] ) * ordBytes, 4 );
			nl::Put( lg, lv.longLen[k], 2 );
			nl::Put( lg, lv.longTime[k], 3 );
		}
		auto& pa = b.Add( nl::Sec( 0, "paths" ) );
		for( nl::U o : lv.pathOrds )
		{
			nl::Put( pa, o, ordBytes );
		}
		auto& ci = b.Add( nl::Sec( 0, "colIndex" ) );
		nl::BitPut tbl{ b.Add( nl::Sec( 0, "table" ) ) };
		nl::U slots = 0;
		for( nl::U y = 0; y < lv.m; y++ )
		{
			nl::Put( ci, slots, 4 );
			const auto& col = lv.cols[y];
			if( col.size() == 1 )
			{
				tbl.Put( std::get<0>( col[0] ), wb );
				tbl.Put( std::get<1>( col[0] ), hb );
				tbl.Put( std::get<2>( col[0] ), hopb );
				tbl.Put( 0, db );
				slots += 1;
			}
			else
			{
				nl::Need( col.empty(), "test helper supports 0 or 1 entries per column" );
			}
		}
		nl::Put( ci, slots, 4 );

		for( int which = 0; which < 2; which++ )
		{
			const auto& list = which ? contP : startP;
			auto& ix = b.Add( which ? "contIndex" : "startIndex" );
			auto& bd = b.Add( which ? "cont" : "start" );
			size_t p = 0;
			for( nl::U g = 0; g < n; g++ )
			{
				nl::Put( ix, p, 4 );
				while( p < list.size() && list[p].goal == g )
				{
					nl::Put( bd, list[p].area, 3 );
					nl::Put( bd, list[p].ord, ordBytes );
					p++;
				}
			}
			nl::Put( ix, p, 4 );
		}

		return SerializeAndParseBlob( b, outBlob );
	};

	auto VerifyWalkMatchesWrite = [&]( const nl::Runtime& rt, nl::U s, nl::U g, const std::vector<nl::U>& expectedReaches, nl::U splitAt ) -> bool
	{
		nl::Meter m;
		const nl::Route r = rt.Ask( s, g, m );
		if( !r.found )
		{
			return false;
		}
		std::vector<nl::U> writeOut( expectedReaches.size() + 4, nl::NONE );
		std::vector<nl::U> scratch( std::max<nl::U>( rt.maxBack, 1 ), 0 );
		nl::U at = s;
		const nl::U wc = rt.Write( r, g, nl::U( writeOut.size() ), writeOut.data(), scratch, at, m );
		if( wc != expectedReaches.size() || at != g )
		{
			return false;
		}
		for( size_t i = 0; i < expectedReaches.size(); i++ )
		{
			if( writeOut[i] != expectedReaches[i] )
			{
				return false;
			}
		}

		nl::Walk w = nl::Begin( rt, r, s, g, m );
		nl::WalkBuf wb;
		wb.reach.resize( std::max<nl::U>( rt.maxBack, 1 ), 0 );
		std::vector<nl::U> walkOut( expectedReaches.size() + 4, nl::NONE );
		const nl::U firstBatch = nl::Next( rt, w, wb, splitAt, walkOut.data(), m );
		if( firstBatch > expectedReaches.size() )
		{
			return false;
		}
		uint8_t saved[nl::WALK_BYTES];
		nl::Save( w, saved );
		nl::WalkBuf wb2;
		wb2.reach.resize( std::max<nl::U>( rt.maxBack, 1 ), 0 );
		nl::Walk w2 = nl::Load( rt, saved, wb2 );
		const nl::U secondBatch = nl::Next( rt, w2, wb2, nl::U( walkOut.size() ) - firstBatch, walkOut.data() + firstBatch, m );
		if( firstBatch + secondBatch != expectedReaches.size() || w2.phase != 4 )
		{
			return false;
		}
		for( size_t i = 0; i < expectedReaches.size(); i++ )
		{
			if( walkOut[i] != expectedReaches[i] )
			{
				return false;
			}
		}
		return true;
	};

	// 1. nlw5 synthetic graph: out-degree 4096 (oob == 13, farb == 13) + ordBytes == 2 + patchStride == 5
	try
	{
		nl::Fixture4 f;
		std::vector<nl::U> active, index, origin;
		std::vector<RawEdgeSpec> edges;
		for( int i = 0; i < 4095; i++ )
		{
			edges.push_back( { 1, 7, 500 } );
		}
		edges.push_back( { 1, 2, 2 } );	// ord 4095
		for( int i = 0; i < 4095; i++ )
		{
			edges.push_back( { 2, 7, 500 } );
		}
		edges.push_back( { 2, 3, 3 } );	// ord 4095
		edges.push_back( { 3, 4, 4 } );	// ord 0
		edges.push_back( { 4, 5, 5 } );	// ord 0
		edges.push_back( { 5, 6, 6 } );	// ord 0
		edges.push_back( { 6, 5, 6 } );	// ord 0
		edges.push_back( { 7, 6, 500 } );	// ord 0

		BuildTestFixture( 8, { 0, 1, 1, 1, 1, 1, 1, 1 }, { 0, 0, 0, 0, 0, 0, 0, 0 }, edges, f, active, index, origin );
		const nl::U n = ( nl::U )active.size();	// 7
		const nl::U e12 = f.g.out[1] + 4095;
		const nl::U e23 = f.g.out[2] + 4095;
		const nl::U e34 = f.g.out[3] + 0;
		const nl::U e45 = f.g.out[4] + 0;
		const nl::U e56 = f.g.out[5] + 0;

		TestLevelSpec lv;
		lv.K = 4;
		lv.m = 2;
		lv.wpArea = { 1, 3 };	// enabled 1 (area 2), enabled 3 (area 4)
		lv.outW.assign( size_t( n ) * lv.K, nl::NONE );
		lv.outT.assign( size_t( n ) * lv.K, 0 );
		lv.outOrd.assign( size_t( n ) * lv.K, nl::NONE );
		lv.inW.assign( size_t( n ) * lv.K, nl::NONE );
		lv.inT.assign( size_t( n ) * lv.K, 0 );
		lv.inOrd.assign( size_t( n ) * lv.K, nl::NONE );
		lv.inFar.assign( size_t( n ) * lv.K, nl::NONE );

		auto setOut = [&]( nl::U a, nl::U slot, nl::U wp, nl::U t, nl::U ord )
		{
			const size_t i = size_t( a ) * lv.K + slot;
			lv.outW[i] = wp;
			lv.outT[i] = t;
			lv.outOrd[i] = ord;
		};
		auto setIn = [&]( nl::U a, nl::U slot, nl::U wp, nl::U t, nl::U ord, nl::U farOrd )
		{
			const size_t i = size_t( a ) * lv.K + slot;
			lv.inW[i] = wp;
			lv.inT[i] = t;
			lv.inOrd[i] = ord;
			lv.inFar[i] = farOrd;
		};

		setOut( 0, 0, 0, 2, 4095 );
		setOut( 1, 0, 0, 0, nl::NONE );
		setOut( 2, 0, 1, 4, 0 );
		setOut( 3, 0, 1, 0, nl::NONE );

		setIn( 1, 0, 0, 0, nl::NONE, nl::NONE );
		setIn( 2, 0, 0, 3, FindInOrd( f, 3, e23 ), 4095 );
		setIn( 3, 0, 1, 0, nl::NONE, nl::NONE );
		setIn( 4, 0, 1, 5, FindInOrd( f, 5, e45 ), 0 );
		setIn( 5, 0, 1, 11, FindInOrd( f, 6, e56 ), 0 );

		lv.hopIndex = { 0, 1, 1 };
		lv.hopZ = { 1 };
		lv.hopKind = { 2 };
		lv.hopLong = { 0 };
		lv.longOff = { 0 };
		lv.longLen = { 2 };
		lv.longTime = { 7 };
		lv.pathOrds = { 4095, 0 };
		lv.cols.resize( 2 );
		lv.cols[1].push_back( std::make_tuple( 0u, 7u, 0u ) );

		std::vector<TestPatchSpec> startP = { { 5, 0, 4095 } };
		std::vector<TestPatchSpec> contP = { { 5, 1, 4095 } };

		nl::Blob blob;
		if( !BuildPackedListsBlob( 5, n, 4, 4, lv, startP, contP, blob ) )
		{
			Fail( "nlw5 oob=13: BlobFromMemory failed" );
		}
		else
		{
			nl::Runtime rt( blob, f, active, index, origin );
			if( rt.formatVersion != 5 || rt.ordBytes != 2 || rt.patchStride != 5 || rt.lv[0].oob != 13 || rt.lv[0].farb != 13 )
			{
				Fail( "nlw5 oob=13: unexpected metadata/widths" );
			}
			else if( !VerifyWalkMatchesWrite( rt, 0, 5, { e12, e23, e34, e45, e56 }, 1 ) )
			{
				Fail( "nlw5 oob=13: patch stride=5 Walk/Write mismatch" );
			}
			else if( !VerifyWalkMatchesWrite( rt, 1, 4, { e23, e34, e45 }, 1 ) )
			{
				Fail( "nlw5 oob=13: long-hop ordBytes=2 Walk/Write mismatch" );
			}
			else
			{
				Pass( "nlw5 outDeg=4096 (oob=13, farb=13, ordBytes=2, patchStride=5)" );
			}
		}
	}
	catch( const std::exception& e )
	{
		Fail( va( "nlw5 oob=13 threw: %s", e.what() ) );
	}

	// 2. nlw5 synthetic graph: in-degree 8201 (iob == 14 > 13) + backward piece traversal
	try
	{
		nl::Fixture4 f;
		std::vector<nl::U> active, index, origin;
		std::vector<RawEdgeSpec> edges;
		edges.push_back( { 1, 4, 2 } );
		for( int i = 0; i < 4100; i++ )
		{
			edges.push_back( { 2, 5, 999 } );
		}
		for( int i = 0; i < 4100; i++ )
		{
			edges.push_back( { 3, 5, 999 } );
		}
		edges.push_back( { 4, 5, 3 } );
		edges.push_back( { 5, 4, 999 } );

		BuildTestFixture( 6, { 0, 1, 1, 1, 1, 1 }, { 0, 0, 0, 0, 0, 0 }, edges, f, active, index, origin );
		const nl::U n = ( nl::U )active.size();	// 5
		const nl::U e14 = f.g.out[1] + 0;
		const nl::U e45 = f.g.out[4] + 0;
		const nl::U inOrd45 = FindInOrd( f, 5, e45 );	// 8200

		TestLevelSpec lv;
		lv.K = 4;
		lv.m = 2;
		lv.wpArea = { 0, 4 };	// enabled 0 (area 1), enabled 4 (area 5)
		lv.outW.assign( size_t( n ) * lv.K, nl::NONE );
		lv.outT.assign( size_t( n ) * lv.K, 0 );
		lv.outOrd.assign( size_t( n ) * lv.K, nl::NONE );
		lv.inW.assign( size_t( n ) * lv.K, nl::NONE );
		lv.inT.assign( size_t( n ) * lv.K, 0 );
		lv.inOrd.assign( size_t( n ) * lv.K, nl::NONE );
		lv.inFar.assign( size_t( n ) * lv.K, nl::NONE );

		lv.outW[0 * lv.K + 0] = 0;
		lv.outW[4 * lv.K + 0] = 1;

		lv.inW[0 * lv.K + 0] = 0;
		lv.inW[3 * lv.K + 0] = 0;
		lv.inT[3 * lv.K + 0] = 2;
		lv.inOrd[3 * lv.K + 0] = FindInOrd( f, 4, e14 );
		lv.inFar[3 * lv.K + 0] = 0;
		lv.inW[4 * lv.K + 0] = 0;
		lv.inT[4 * lv.K + 0] = 5;
		lv.inOrd[4 * lv.K + 0] = inOrd45;
		lv.inFar[4 * lv.K + 0] = 0;

		lv.hopIndex = { 0, 1, 1 };
		lv.hopZ = { 1 };
		lv.hopKind = { 1 };	// backward hop
		lv.hopLong = { nl::NONE };
		lv.cols.resize( 2 );
		lv.cols[1].push_back( std::make_tuple( 0u, 5u, 0u ) );

		nl::Blob blob;
		if( !BuildPackedListsBlob( 5, n, 4, 4, lv, {}, {}, blob ) )
		{
			Fail( "nlw5 iob=14: BlobFromMemory failed" );
		}
		else
		{
			nl::Runtime rt( blob, f, active, index, origin );
			if( rt.formatVersion != 5 || rt.lv[0].iob != 14 || inOrd45 != 8200 )
			{
				Fail( "nlw5 iob=14: unexpected iob/inOrd" );
			}
			else if( !VerifyWalkMatchesWrite( rt, 0, 4, { e14, e45 }, 1 ) )
			{
				Fail( "nlw5 iob=14: backward traversal Walk/Write mismatch" );
			}
			else
			{
				Pass( "nlw5 inDeg=8201 (iob=14 > 13, backward InOrd+InFar)" );
			}
		}
	}
	catch( const std::exception& e )
	{
		Fail( va( "nlw5 iob=14 threw: %s", e.what() ) );
	}

	// 3. nlw4 backward-compatible load + Ask / Write / Walk
	try
	{
		nl::Fixture4 f;
		std::vector<nl::U> active, index, origin;
		std::vector<RawEdgeSpec> edges = { { 1, 2, 2 }, { 2, 3, 3 }, { 3, 2, 3 } };
		BuildTestFixture( 4, { 0, 1, 1, 1 }, { 0, 0, 0, 0 }, edges, f, active, index, origin );
		const nl::U n = ( nl::U )active.size();	// 3
		const nl::U e12 = f.g.out[1];
		const nl::U e23 = f.g.out[2];

		TestLevelSpec lv;
		lv.K = 4;
		lv.m = 1;
		lv.wpArea = { 1 };
		lv.outW.assign( size_t( n ) * lv.K, nl::NONE );
		lv.outT.assign( size_t( n ) * lv.K, 0 );
		lv.outOrd.assign( size_t( n ) * lv.K, nl::NONE );
		lv.inW.assign( size_t( n ) * lv.K, nl::NONE );
		lv.inT.assign( size_t( n ) * lv.K, 0 );
		lv.inOrd.assign( size_t( n ) * lv.K, nl::NONE );
		lv.inFar.assign( size_t( n ) * lv.K, nl::NONE );

		lv.outW[0 * lv.K + 0] = 0;
		lv.outT[0 * lv.K + 0] = 2;
		lv.outOrd[0 * lv.K + 0] = 0;
		lv.outW[1 * lv.K + 0] = 0;

		lv.inW[1 * lv.K + 0] = 0;
		lv.inW[2 * lv.K + 0] = 0;
		lv.inT[2 * lv.K + 0] = 3;
		lv.inOrd[2 * lv.K + 0] = 0;
		lv.inFar[2 * lv.K + 0] = 0;

		lv.hopIndex = { 0, 0 };
		lv.cols.resize( 1 );

		nl::Blob blob;
		if( !BuildPackedListsBlob( 4, n, 4, 4, lv, {}, {}, blob ) )
		{
			Fail( "nlw4 compat: BlobFromMemory failed" );
		}
		else
		{
			nl::Runtime rt( blob, f, active, index, origin );
			if( rt.formatVersion != 4 || rt.ordBytes != 1 || rt.patchStride != 4 )
			{
				Fail( "nlw4 compat: unexpected formatVersion/ordBytes" );
			}
			else if( !VerifyWalkMatchesWrite( rt, 0, 2, { e12, e23 }, 1 ) )
			{
				Fail( "nlw4 compat: Walk/Write mismatch" );
			}
			else
			{
				Pass( "nlw4 backward-compatible load + Ask + Walk" );
			}
		}
	}
	catch( const std::exception& e )
	{
		Fail( va( "nlw4 compat threw: %s", e.what() ) );
	}

	// 4. .nld4 refusal test: Deg(da[p]) == 256 > 255 throws "door area record"
	try
	{
		nl::Fixture4 f;
		std::vector<nl::U> active, index, origin;
		std::vector<RawEdgeSpec> edges;
		edges.push_back( { 1, 2, 2 } );
		edges.push_back( { 1, 3, 20 } );
		for( int i = 0; i < 256; i++ )
		{
			edges.push_back( { 2, 3, 5 } );
		}
		edges.push_back( { 3, 1, 20 } );

		BuildTestFixture( 4, { 0, 1, 1, 1 }, { 0, 0, 1, 0 }, edges, f, active, index, origin );
		const nl::U n = ( nl::U )active.size();	// 2 (areas 1 and 3)

		TestLevelSpec lv;
		lv.K = 4;
		lv.m = 1;
		lv.wpArea = { 0 };
		lv.outW.assign( size_t( n ) * lv.K, nl::NONE );
		lv.outT.assign( size_t( n ) * lv.K, 0 );
		lv.outOrd.assign( size_t( n ) * lv.K, nl::NONE );
		lv.inW.assign( size_t( n ) * lv.K, nl::NONE );
		lv.inT.assign( size_t( n ) * lv.K, 0 );
		lv.inOrd.assign( size_t( n ) * lv.K, nl::NONE );
		lv.inFar.assign( size_t( n ) * lv.K, nl::NONE );
		lv.outW[0] = 0;
		lv.inW[0] = 0;
		lv.hopIndex = { 0, 0 };
		lv.cols.resize( 1 );

		nl::Blob lists;
		if( !BuildPackedListsBlob( 4, n, 4, 4, lv, {}, {}, lists ) )
		{
			Fail( ".nld4 refusal: failed to build lists blob" );
		}
		else
		{
			nl::Runtime rt( lists, f, active, index, origin );

			nl::Blob rawLayer;
			auto& dmeta = rawLayer.Add( "door.meta" );
			nl::Put( dmeta, 3, 4 );		// version 3
			nl::Put( dmeta, n, 4 );		// n
			nl::Put( dmeta, f.g.n, 4 );	// N
			nl::Put( dmeta, 1, 4 );		// D
			nl::Put( dmeta, 1, 4 );		// R
			nl::Put( dmeta, 1, 4 );		// rb
			nl::Put( dmeta, 1, 4 );		// gb
			nl::Put( dmeta, 1, 4 );		// pb
			nl::Put( dmeta, 684, 4 );	// legSlack
			nl::Put( dmeta, 0, 4 );		// originSpread
			nl::Put( dmeta, 1, 4 );		// G
			nl::Put( dmeta, 0, 4 );		// P
			nl::Put( dmeta, 1, 4 );		// T
			nl::Put( dmeta, lists.Bytes(), 8 );
			nl::Put( dmeta, nl::Fnv( lists ), 8 );
			nl::Put( dmeta, 0, 8 );		// hash placeholder (68..75)

			auto& da = rawLayer.Add( "door.area" );
			nl::Put( da, 2, 4 );		// da[0] = area 2 (Deg == 256)
			nl::Put( da, 1, 1 );		// tb
			nl::Put( da, 1, 1 );		// xb
			nl::Put( da, 0, 2 );		// grp
			nl::Put( da, 65535, 2 );	// pk = NONE

			rawLayer.Add( "door.regionOf" ).assign( nl::BitBytes( n, 2 ), 0 );
			rawLayer.Add( "door.block" ).assign( 6, 0xFF );
			rawLayer.Add( "door.besideIndex" ).assign( 8, 0 );
			rawLayer.Add( "door.beside" );
			rawLayer.Add( "door.fields" );
			rawLayer.Add( "door.table" ).assign( 5, 0 );
			rawLayer.Add( "door.pocket" );
			rawLayer.Add( "door.mouthIndex" ).assign( 4, 0 );
			rawLayer.Add( "door.mouths" );
			rawLayer.Add( "door.thruIndex" ).assign( 8, 0 );
			rawLayer.Add( "door.thru" );
			rawLayer.Add( "door.regionPocket" ).assign( 2, 0xFF );

			const nl::W layerHash = nl::LayerHash( rawLayer );
			for( nl::U k = 0; k < 8; k++ )
			{
				dmeta[68 + k] = uint8_t( layerHash >> ( 8 * k ) );
			}

			nl::Blob layer;
			if( !SerializeAndParseBlob( rawLayer, layer ) )
			{
				Fail( ".nld4 refusal: BlobFromMemory failed on layer" );
			}
			else
			{
				bool threw = false;
				idStr errText;
				try
				{
					nl::Doors doors( layer, lists, rt );
					( void )doors;
				}
				catch( const std::runtime_error& e )
				{
					threw = true;
					errText = e.what();
				}
				if( threw && errText.Find( "door area record" ) >= 0 )
				{
					Pass( ".nld4 Deg(da[p])==256 cleanly refused ('door area record')" );
				}
				else
				{
					Fail( va( ".nld4 refusal: expected 'door area record' throw, got threw=%d (%s)", threw ? 1 : 0, errText.c_str() ) );
				}
			}
		}
	}
	catch( const std::exception& e )
	{
		Fail( va( ".nld4 refusal test setup threw: %s", e.what() ) );
	}

	outReport += va( "AAS_RunRouterBinaryUnitTests: %d passed, %d failed\n", passed, failed );
	return ( failed == 0 );
}
#endif
