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


#include "AAS_local.h"
#include "AAS_router.h"	//puncho - R2 router
#include "../../framework/Prefetch.h"

extern idCVar aas_runtimeFixes;
static idCVar aas_router( "aas_router", "1", CVAR_GAME | CVAR_BOOL, "1 = answer RouteToGoalArea from a map's baked router files when it has them; read when a map loads" );	//puncho - R2 router
#include "../Game_local.h"		//puncho - ai-harness: gameLocal.aiStats

/*
============
idAAS::Alloc
============
*/
idAAS* idAAS::Alloc()
{
	return new( TAG_AAS ) idAASLocal;
}

/*
============
idAAS::idAAS
============
*/
idAAS::~idAAS()
{
}

/*
============
idAASLocal::idAASLocal
============
*/
idAASLocal::idAASLocal()
{
	file = NULL;
	router = NULL;	//puncho - R2 router
#if !defined( ID_RETAIL )
	vis = NULL;		//puncho - Phase 2C K5.3
#endif
	zeroAreaTravelTimes = NULL;	//puncho - R2 widening
	maxInReach = 0;				//puncho - R2 widening
	//puncho start - R2 widening: every routing pointer starts NULL. A map load that ends in an error inside
	// SetupRouting (an AAS file the cap refuses) leaves file set and these never written, and the next
	// Shutdown freed and followed them
	areaCacheIndex = NULL;
	areaCacheIndexSize = 0;
	portalCacheIndex = NULL;
	portalCacheIndexSize = 0;
	areaUpdate = NULL;
	portalUpdate = NULL;
	goalAreaTravelTimes = NULL;
	areaTravelTimes = NULL;
	numAreaTravelTimes = 0;
	expectedAreaTravelTimes = 0;
	lazyAreaTravelTimes = false;
	areaTravelTimeSaturate = true;
	activeBlockedReaches = 0;
	portalRev = 1u;
	portalGraphRev = 1u;
	areaStateRev = 1u;
	routerRev = 1u;
	globalEpoch = 1u;
	latchedObstacleFix = false;
	latchedRuntimeFixes = true;
	areaStateBatchDepth = 0;
	batchCommitCount = 0;
	activeObstacleSlotCount = 0;
	localSlotGen = 0;
	portalCacheHits = 0;
	portalCacheRebuilds = 0;
	lastKeepResetRan = false;
	lastKeepClearedAreas = 0;
	lastKeepClearedObstacles = 0;
	lastObsLineTestsRun = 0;
	lastObsLineTestsSkipped = 0;
	rejectedBaasTime = FILE_NOT_FOUND_TIMESTAMP;
	rejectedBaasSectionsCRC = 0;
	rejectedBaasValid = false;
	propBakeStale = false;
	cacheListStart = NULL;
	cacheListEnd = NULL;
	//puncho end - R2 widening
	totalCacheMemory = 0;
	cacheEvictions = 0;
	travelSaturated = 0;
	routingCacheAutoBytes = 0;	//puncho - Phase 2C AAS router
	numRoutingFlagSets = 0;		//puncho - Phase 2C AAS router (E-AR-1)
	//puncho start - ai-avoidance (WP-A2)
	areaWalls = NULL;
	wallEdgeStamp = NULL;
	wallQueryStamp = 0;
	wallFlushCount = 0;
	wallAreasVisited = NULL;	//puncho - R2 scale guards
	wallAreaQueue = NULL;		//puncho - R2 scale guards
	memset( flowFields, 0, sizeof( flowFields ) );	// WP-A6: the cells come with the file (SetupFlowFields)
	flowCells = NULL;
	flowUseCount = 0;
	//puncho end
	connBuilt = false;
	for( int p = 0; p < AAS_CONN_NUM_PROFILES; p++ )
	{
		connDynamicValid[p] = false;
		dynClusterCompRev[p] = 0u;
		connAltNumLandmarks[p] = 0;
	}
	c2Queries = 0;
	c2Rejected = 0;
	c2VerifyConfirmed = 0;
	c2VerifyFalseNegatives = 0;
	c2Verifying = false;
}

/*
============
idAASLocal::~idAASLocal
============
*/
idAASLocal::~idAASLocal()
{
	Shutdown();
}

/*
============
idAASLocal::ValidateSettingsAgainstDefs

WP-AD4 (OD-1): Validate loaded AAS settings hash against base/def/aas.def on both fresh and Keeping loads.
============
*/
void idAASLocal::ValidateSettingsAgainstDefs()
{
	if( file == NULL )
	{
		return;
	}
	const idDict* typesDict = gameLocal.FindEntityDefDict( "aas_types", false );
	if( typesDict == NULL )
	{
		return;
	}
	const idStr& fileExt = file->GetSettings().fileExtension;
	for( int i = 0; i < typesDict->GetNumKeyVals(); i++ )
	{
		const char* defName = typesDict->GetKeyVal( i )->GetValue().c_str();
		const idDict* defDict = gameLocal.FindEntityDefDict( defName, false );
		if( defDict == NULL )
		{
			continue;
		}
		const char* defExt = defDict->GetString( "fileExtension", "" );
		if( defExt[0] != '\0' && fileExt.Icmp( defExt ) == 0 )
		{
			// Guard required keys so malformed defs don't hard-error inside FromDict when aas_strictSettings == 0
			if( defDict->FindKey( "mins" ) == NULL || defDict->FindKey( "maxs" ) == NULL )
			{
				if( aas_strictSettings.GetBool() )
				{
					const idStr mismatchName = file->GetName();
					Shutdown();
					common->Error( "AAS '%s': entityDef '%s' is missing required mins/maxs keys", mismatchName.c_str(), defName );
				}
				common->DWarning( "AAS '%s': entityDef '%s' is missing mins/maxs; skipping settings hash check", file->GetName(), defName );
				break;
			}
			idAASSettings defSettings;
			defSettings.FromDict( defName, defDict );
			const uint32 fileHash = file->GetSettings().ComputeHash32();
			const uint32 defHash = defSettings.ComputeHash32();
			if( fileHash != defHash )
			{
				if( aas_strictSettings.GetBool() )
				{
					const idStr mismatchName = file->GetName();
					const idStr mismatchExt = fileExt;
					Shutdown();
					common->Error( "AAS '%s' (%s): settings hash mismatch (file=0x%08x vs aas.def '%s'=0x%08x); recompile AAS or set aas_strictSettings 0",
								   mismatchName.c_str(), mismatchExt.c_str(), fileHash, defName, defHash );
				}
				else
				{
					common->DWarning( "AAS '%s' (%s): settings hash mismatch (file=0x%08x vs aas.def '%s'=0x%08x)",
									  file->GetName(), fileExt.c_str(), fileHash, defName, defHash );
				}
			}
			break;
		}
	}
}

/*
============
idAASLocal::Init
============
*/
bool idAASLocal::Init( const idStr& mapName, unsigned int mapFileCRC )
{
	propBakeStale = false;
	//puncho start - R2 router review: a held file is kept only while the file on disk has the time of the one
	// that was loaded (idAASFile::GetFileTime). The geometry CRC does not see a compile that changed entities,
	// seeds or AAS settings, and the router's lists beside the file are read anew at every map start: they
	// must meet the file they were baked from. The disk is asked for a held file only: an open before a fresh
	// load would take the file's bytes out of the prefetch store (com_prefetch), and the load would then read
	// the disk again.
	const bool obsFixActive = AAS_ObstacleFixActive();
	const bool runtimeFixesActive = aas_runtimeFixes.GetBool();
	const bool loadBinaryActive = aas_loadBinary.GetBool();
	bool keep = false;
	if( file && mapName.Icmp( file->GetName() ) == 0 && mapFileCRC == file->GetCRC() )
	{
		if( latchedObstacleFix != obsFixActive || latchedRuntimeFixes != runtimeFixesActive )
		{
			// Force clean non-keep reload when aas_obstacleFix or aas_runtimeFixes changed between maps
			keep = false;
		}
		else if( file->LoadedFromBinary() && !loadBinaryActive )
		{
			keep = false;
		}
		else
		{
			const char* probePath = ( file->GetLoadedPath()[0] != '\0' ) ? file->GetLoadedPath() : mapName.c_str();
			if( file->LoadedFromBinary() )
			{
				if( file->GetFileTime() > 0 )
				{
					resolvedFile_t loc;
					if( fileSystem->LocateFile( probePath, loc, FSFLAG_SEARCH_DIRS ) )
					{
						if( loc.timestamp > 0 )
						{
							keep = ( loc.timestamp == file->GetFileTime() );
						}
						else
						{
							baasHeader_t hdr;
							keep = idAASFile::ReadBinaryHeader( probePath, hdr ) &&
								   hdr.contentHash64 == file->GetContentHash64() &&
								   hdr.sectionsCRC32 == file->GetSectionsCRC32() &&
								   hdr.propBakeCRC == file->GetPropBakeCRC();
						}
					}
				}
				else
				{
					baasHeader_t hdr;
					keep = idAASFile::ReadBinaryHeader( probePath, hdr ) &&
						   hdr.contentHash64 == file->GetContentHash64() &&
						   hdr.sectionsCRC32 == file->GetSectionsCRC32() &&
						   hdr.propBakeCRC == file->GetPropBakeCRC();
				}
			}
			else if( file->GetFileTime() > 0 )
			{
				resolvedFile_t loc;
				if( fileSystem->LocateFile( probePath, loc, FSFLAG_SEARCH_DIRS ) && loc.timestamp > 0 )
				{
					keep = ( loc.timestamp == file->GetFileTime() );
				}
			}
		}
		if( keep && !file->LoadedFromBinary() && loadBinaryActive )
		{
			baasHeader_t hdr;
			ID_TIME_T baasTime = FILE_NOT_FOUND_TIMESTAMP;
			if( idAASFile::ShouldPreferBinary( mapName.c_str(), mapFileCRC, false, &hdr, &baasTime ) )
			{
				if( !( rejectedBaasValid && baasTime == rejectedBaasTime && hdr.sectionsCRC32 == rejectedBaasSectionsCRC ) )
				{
					keep = false;
				}
			}
		}
#if !defined( ID_RETAIL )
		if( keep && AAS_FlatReachVerifyEnabled() && file->HasFlatReach() && !file->HasLegacyReach() )
		{
			keep = false;
		}
#endif
	}
	//puncho end - R2 router review
	if( keep )
	{
		common->Printf( "Keeping %s\n", file->GetName() );
		ValidateSettingsAgainstDefs();
		latchedObstacleFix = obsFixActive;
		latchedRuntimeFixes = runtimeFixesActive;
#if !defined( ID_RETAIL )
		VisFree();	//puncho - Phase 2C K5.3: a new game on the kept file: the view floods again when it is next drawn
#endif
		if( obsFixActive )
		{
			// WP-AD4 (E-OMW-29): Reset obstacles, per-owner area sets, non-initial TFL_INVALID flags, caches, and revisions BEFORE SetupRouter()
			ResetForKeepReload();
		}
		else
		{
			lastKeepResetRan = false;
			lastKeepClearedAreas = 0;
			lastKeepClearedObstacles = 0;
			RemoveAllObstacles();
			FlushFlowFields();	//puncho - ai-avoidance (WP-A6, audit M5): the previous game's slots and cells go (its first asks filled them); the routing cache stays, as stock keeps it
			BumpRevisionsForLegacyKeep();
		}
		if( AAS_UnreachableRejectActive() )
		{
			if( !connBuilt )
			{
				SetupConnectivity();
			}
		}
		else if( connBuilt )
		{
			ShutdownConnectivity();
		}
		SetupRouter();	//puncho - R2 router: loaded again on a kept file; it follows the switch and starts from the file's present doors
	}
	else
	{
		Shutdown();

		file = AASFileManager->LoadAAS( mapName, mapFileCRC );
		if( !file )
		{
			rejectedBaasValid = false;
			common->DWarning( "Couldn't load AAS file: '%s'", mapName.c_str() );
			return false;
		}
		rejectedBaasValid = false;
		if( !file->LoadedFromBinary() && loadBinaryActive )
		{
			baasHeader_t hdr;
			ID_TIME_T baasTime = FILE_NOT_FOUND_TIMESTAMP;
			if( idAASFile::ShouldPreferBinary( mapName.c_str(), mapFileCRC, false, &hdr, &baasTime ) )
			{
				rejectedBaasTime = baasTime;
				rejectedBaasSectionsCRC = hdr.sectionsCRC32;
				rejectedBaasValid = true;
			}
		}

		ValidateSettingsAgainstDefs();
		latchedObstacleFix = obsFixActive;
		latchedRuntimeFixes = runtimeFixesActive;

		SetupRouting();
		SetupWallCache();	//puncho - ai-avoidance (WP-A2)
		SetupFlowFields();	//puncho - ai-avoidance (WP-A6, audit M4)
		SetupRouter();	//puncho - R2 router
	}
	return true;
}

//puncho start - R2 router
/*
============
idAASLocal::SetupRouter

  the map's baked router files, when it has them and aas_router is set
============
*/
void idAASLocal::SetupRouter()
{
	ShutdownRouter();
	if( !aas_router.GetBool() )
	{
		return;
	}
	router = new( TAG_AAS ) idAASRouter;
	if( router->Init( file, file->GetName() ) == 0 )
	{
		ShutdownRouter();	// the map has none
	}
	else
	{
		router->SetDetourHook( &idAASLocal::C2DetourHook_s, this );
	}
}

/*
============
idAASLocal::ShutdownRouter
============
*/
void idAASLocal::ShutdownRouter()
{
	delete router;
	router = NULL;
}
//puncho end - R2 router

/*
============
idAASLocal::Shutdown
============
*/
void idAASLocal::Shutdown()
{
	propBakeStale = false;
	idScopedLoadSpan freeSpan( SPAN_FREE_AAS );
	if( file )
	{
#if !defined( ID_RETAIL )
		VisFree();	//puncho - Phase 2C K5.3: it points into the file
#endif
		RemoveAllObstacles();
		ShutdownRouting();
		ShutdownWallCache();	//puncho - ai-avoidance (WP-A2)
		ShutdownFlowFields();	//puncho - ai-avoidance (WP-A6)
		ShutdownRouter();	//puncho - R2 router: it points into the file
		AASFileManager->FreeAAS( file );
		file = NULL;
	}
}

/*
============
idAASLocal::Stats
============
*/
void idAASLocal::Stats() const
{
	if( !file )
	{
		return;
	}
	common->Printf( "[%s]\n", file->GetName() );
	file->PrintInfo();
	RoutingStats();
	//puncho start - R2 router: what the baked router has answered
	if( router != NULL )
	{
		router->PrintStats();
	}
	//puncho end - R2 router
}

/*
============
idAASLocal::FileBytes
============
*/
int idAASLocal::FileBytes() const
{
	if( !file )
	{
		return 0;
	}
	return file->MemorySize();
}

/*
============
idAASLocal::RoutingBytes
============
*/
int64 idAASLocal::RoutingBytes() const
{
	if( !file )
	{
		return 0;
	}
	// Match CalculateAreaTravelTimes and SetupRoutingCache's allocations, not the evictable caches.
	int64 bytes = ( areaTravelTimes != NULL ) ? ( ( int64 )numAreaTravelTimes * ( int64 )sizeof( unsigned short ) ) : 0;
	bytes += ( int64 )areaTravelTimeBase.Allocated();
	bytes += ( int64 )areaTravelTimesFilled.Allocated();
	bytes += ( int64 )reachDisableCount.Allocated();
	bytes += ( int64 )disabledReachBits.Allocated();
	bytes += ( int64 )areaOwnerCount.Allocated();
	bytes += ( int64 )clusterRev.Allocated();
	bytes += ( int64 )file->GetNumClusters() * sizeof( idRoutingCache** );
	bytes += ( int64 )areaCacheIndexSize * sizeof( idRoutingCache* );
	bytes += ( int64 )portalCacheIndexSize * sizeof( idRoutingCache* );
	bytes += ( int64 )file->GetNumAreas() * sizeof( idRoutingUpdate );
	bytes += ( ( int64 )file->GetNumPortals() + 1 ) * sizeof( idRoutingUpdate );
	bytes += ( int64 )file->GetNumAreas() * sizeof( unsigned short );
	for( int p = 0; p < AAS_CONN_NUM_PROFILES; p++ )
	{
		bytes += ( int64 )connNodes[p].Allocated();
		bytes += ( int64 )connDirectOff[p].Allocated();
		bytes += ( int64 )connDirectAdj[p].Allocated();
		bytes += ( int64 )dynClusterComp[p].Allocated();
		bytes += ( int64 )connAltDist[p].Allocated();
	}
	bytes += ( int64 )connBfsQueue.Allocated();
	bytes += ( int64 )connClusterPortalOff.Allocated();
	bytes += ( int64 )connClusterPortalIds.Allocated();
	return bytes;
}

/*
============
idAASLocal::GetSettings
============
*/
const idAASSettings* idAASLocal::GetSettings() const
{
	if( !file )
	{
		return NULL;
	}
	return &file->GetSettings();
}

/*
============
idAASLocal::PointAreaNum
============
*/
int idAASLocal::PointAreaNum( const idVec3& origin ) const
{
	if( !file )
	{
		return 0;
	}
	return file->PointAreaNum( origin );
}

/*
============
idAASLocal::PointReachableAreaNum
============
*/
int idAASLocal::PointReachableAreaNum( const idVec3& origin, const idBounds& searchBounds, const int areaFlags ) const
{
	gameLocal.aiStats.areaLookups++;	//puncho - ai-harness: counts idAI's wrapper and AI_pathing's direct call alike (00-PLAN.md §2.1)

	if( !file )
	{
		return 0;
	}

	return file->PointReachableAreaNum( origin, searchBounds, areaFlags, TFL_INVALID );
}

/*
============
idAASLocal::BoundsReachableAreaNum
============
*/
int idAASLocal::BoundsReachableAreaNum( const idBounds& bounds, const int areaFlags ) const
{
	if( !file )
	{
		return 0;
	}

	return file->BoundsReachableAreaNum( bounds, areaFlags, TFL_INVALID );
}

/*
============
idAASLocal::PushPointIntoAreaNum
============
*/
void idAASLocal::PushPointIntoAreaNum( int areaNum, idVec3& origin ) const
{
	if( !file )
	{
		return;
	}
	file->PushPointIntoAreaNum( areaNum, origin );
}

/*
============
idAASLocal::AreaCenter
============
*/
idVec3 idAASLocal::AreaCenter( int areaNum ) const
{
	if( !file )
	{
		return vec3_origin;
	}
	return file->GetArea( areaNum ).center;
}

/*
============
idAASLocal::AreaFlags
============
*/
int idAASLocal::AreaFlags( int areaNum ) const
{
	if( !file )
	{
		return 0;
	}
	return file->GetArea( areaNum ).flags;
}

/*
============
idAASLocal::AreaTravelFlags
============
*/
int idAASLocal::AreaTravelFlags( int areaNum ) const
{
	if( !file )
	{
		return 0;
	}
	return file->GetArea( areaNum ).travelFlags;
}

/*
============
idAASLocal::Trace
============
*/
bool idAASLocal::Trace( aasTrace_t& trace, const idVec3& start, const idVec3& end ) const
{
	if( !file )
	{
		trace.fraction = 0.0f;
		trace.lastAreaNum = 0;
		trace.numAreas = 0;
		return true;
	}
	return file->Trace( trace, start, end );
}

/*
============
idAASLocal::GetPlane
============
*/
const idPlane& idAASLocal::GetPlane( int planeNum ) const
{
	if( !file )
	{
		static idPlane dummy;
		return dummy;
	}
	return file->GetPlane( planeNum );
}

/*
============
idAASLocal::GetEdgeVertexNumbers
============
*/
void idAASLocal::GetEdgeVertexNumbers( int edgeNum, int verts[2] ) const
{
	if( !file )
	{
		verts[0] = verts[1] = 0;
		return;
	}
	const int* v = file->GetEdge( abs( edgeNum ) ).vertexNum;
	verts[0] = v[INT32_SIGNBITSET( edgeNum )];
	verts[1] = v[INT32_SIGNBITNOTSET( edgeNum )];
}

/*
============
idAASLocal::GetEdge
============
*/
void idAASLocal::GetEdge( int edgeNum, idVec3& start, idVec3& end ) const
{
	if( !file )
	{
		start.Zero();
		end.Zero();
		return;
	}
	const int* v = file->GetEdge( abs( edgeNum ) ).vertexNum;
	start = file->GetVertex( v[INT32_SIGNBITSET( edgeNum )] );
	end = file->GetVertex( v[INT32_SIGNBITNOTSET( edgeNum )] );
}

/*
============
idAASLocal::GetNumClusters
============
*/
int idAASLocal::GetNumClusters() const
{
	if( !file )
	{
		return 0;
	}
	return file->GetNumClusters();
}

/*
============
idAASLocal::GetAreaCluster
============
*/
int idAASLocal::GetAreaCluster( int areaNum ) const
{
	if( !file || areaNum < 0 || areaNum >= file->GetNumAreas() )
	{
		return 0;
	}
	return file->GetArea( areaNum ).cluster;
}

/*
============
idAASLocal::GetNumPortals
============
*/
int idAASLocal::GetNumPortals() const
{
	if( !file )
	{
		return 0;
	}
	return file->GetNumPortals();
}

/*
============
idAASLocal::GetPortalAreaNum
============
*/
int idAASLocal::GetPortalAreaNum( int portalNum ) const
{
	if( !file || portalNum < 0 || portalNum >= file->GetNumPortals() )
	{
		return 0;
	}
	return file->GetPortal( portalNum ).areaNum;
}

/*
============
idAASLocal::GetPortalClusters
============
*/
void idAASLocal::GetPortalClusters( int portalNum, int& cluster0, int& cluster1 ) const
{
	if( !file || portalNum < 0 || portalNum >= file->GetNumPortals() )
	{
		cluster0 = 0;
		cluster1 = 0;
		return;
	}
	const aasPortal_t& portal = file->GetPortal( portalNum );
	cluster0 = portal.clusters[0];
	cluster1 = portal.clusters[1];
}

/*
============
idAASLocal::GetClusterNumPortals
============
*/
int idAASLocal::GetClusterNumPortals( int clusterNum ) const
{
	if( !file || clusterNum <= 0 || clusterNum >= file->GetNumClusters() )
	{
		return 0;
	}
	return file->GetCluster( clusterNum ).numPortals;
}

/*
============
idAASLocal::GetClusterPortalNum
============
*/
int idAASLocal::GetClusterPortalNum( int clusterNum, int portalIndex ) const
{
	if( !file || clusterNum <= 0 || clusterNum >= file->GetNumClusters() )
	{
		return 0;
	}
	const aasCluster_t& cluster = file->GetCluster( clusterNum );
	if( portalIndex < 0 || portalIndex >= cluster.numPortals )
	{
		return 0;
	}
	const int idx = cluster.firstPortal + portalIndex;
	if( idx < 0 || idx >= file->GetNumPortalIndexes() )
	{
		return 0;
	}
	return file->GetPortalIndex( idx );
}

/*
============
idAASLocal::HasPropObstacles
============
*/
bool idAASLocal::HasPropObstacles() const
{
	return ( !propBakeStale && file != NULL && file->GetNumPropRecords() > 0 && file->HasAreaPropCSR() );
}

/*
============
idAASLocal::SetPropBakeStale
============
*/
void idAASLocal::SetPropBakeStale( bool stale )
{
	propBakeStale = stale;
}

/*
============
idAASLocal::IsPropBakeValid
============
*/
bool idAASLocal::IsPropBakeValid() const
{
	return ( !propBakeStale && file != NULL && file->LoadedFromBinary() && file->GetPropBakeCRC() != 0u );
}

/*
============
idAASLocal::GetPropBakeCRC
============
*/
uint32 idAASLocal::GetPropBakeCRC() const
{
	return ( file != NULL ) ? file->GetPropBakeCRC() : 0u;
}

/*
============
idAASLocal::LoadedFromBinary
============
*/
bool idAASLocal::LoadedFromBinary() const
{
	return ( file != NULL ) ? file->LoadedFromBinary() : false;
}

/*
============
idAASLocal::GetNumPropRecords
============
*/
int idAASLocal::GetNumPropRecords() const
{
	return ( file != NULL ) ? file->GetNumPropRecords() : 0;
}

/*
============
idAASLocal::GetPropRecord
============
*/
const baasPropRecord_t& idAASLocal::GetPropRecord( int index ) const
{
	if( file == NULL || index < 0 || index >= file->GetNumPropRecords() )
	{
		static const baasPropRecord_t dummy = {};
		return dummy;
	}
	return file->GetPropRecord( index );
}

/*
============
idAASLocal::GetNumPropHullVerts
============
*/
int idAASLocal::GetNumPropHullVerts() const
{
	return ( file != NULL ) ? file->GetNumPropHullVerts() : 0;
}

/*
============
idAASLocal::GetPropHullVerts
============
*/
const idVec2* idAASLocal::GetPropHullVerts() const
{
	return ( file != NULL ) ? file->GetPropHullVertsPtr() : NULL;
}

/*
============
idAASLocal::GatherPropObstaclesInBounds
============
*/
int idAASLocal::GatherPropObstaclesInBounds( const idBounds& bounds, int* outPropIds, int maxProps ) const
{
	if( file == NULL || propBakeStale || outPropIds == NULL || maxProps <= 0 || !file->HasAreaPropCSR() || file->GetNumNodes() <= 1 )
	{
		return 0;
	}
	const int numAreas = file->GetNumAreas();
	const int numProps = file->GetNumPropRecords();
	const baasPropRecord_t* props = file->GetPropRecordsPtr();
	if( numAreas <= 1 || numProps <= 0 || props == NULL || file->GetNumPlanes() < 2 )
	{
		return 0;
	}

	// Dedicated stack traversal (zero heap allocations in the hot path unless >512 areas overlap).
	static const int STACK_AREA_CAP = 512;
	int stackAreas[STACK_AREA_CAP];
	int numCollectedAreas = 0;
	idList<int> overflowAreas;

	int bspStack[MAX_AAS_TREE_DEPTH + 16];
	int sp = 0;
	bspStack[sp++] = 1;
	while( sp > 0 )
	{
		int cur = bspStack[--sp];
		while( cur != 0 )
		{
			if( cur < 0 )
			{
				const int areaNum = -cur;
				if( areaNum > 0 && areaNum < numAreas )
				{
					if( overflowAreas.Num() == 0 && numCollectedAreas < STACK_AREA_CAP )
					{
						stackAreas[numCollectedAreas++] = areaNum;
					}
					else
					{
						if( overflowAreas.Num() == 0 )
						{
							overflowAreas.SetGranularity( 128 );
							overflowAreas.SetNum( numCollectedAreas );
							memcpy( overflowAreas.Ptr(), stackAreas, ( size_t )numCollectedAreas * sizeof( int ) );
						}
						overflowAreas.Append( areaNum );
					}
				}
				break;
			}
			if( cur >= file->GetNumNodes() )
			{
				break;
			}
			const aasNode_t& node = file->GetNode( cur );
			if( node.planeNum < 0 || node.planeNum >= file->GetNumPlanes() )
			{
				break;
			}
			const int res = bounds.PlaneSide( file->GetPlane( node.planeNum ) );
			if( res == PLANESIDE_BACK )
			{
				cur = node.children[1];
			}
			else if( res == PLANESIDE_FRONT )
			{
				cur = node.children[0];
			}
			else
			{
				const int backChild = node.children[1];
				if( backChild != 0 && sp < ( int )( sizeof( bspStack ) / sizeof( bspStack[0] ) ) )
				{
					bspStack[sp++] = backChild;
				}
				cur = node.children[0];
			}
		}
	}

	const bool useOverflow = ( overflowAreas.Num() > 0 );
	int* areasPtr = useOverflow ? overflowAreas.Ptr() : stackAreas;
	const int areaCount = useOverflow ? overflowAreas.Num() : numCollectedAreas;
	if( areaCount <= 0 )
	{
		return 0;
	}
	if( areaCount > 1 )
	{
		std::sort( areasPtr, areasPtr + areaCount );
	}

	const int cap = Min( maxProps, 512 );
	float bestDistSqr[512];
	int count = 0;
	int worstIdx = 0;
	float worstDistSqr = -1.0f;

	const idVec2 qCenter( 0.5f * ( bounds[0].x + bounds[1].x ), 0.5f * ( bounds[0].y + bounds[1].y ) );

	int prevArea = -1;
	for( int i = 0; i < areaCount; i++ )
	{
		const int a = areasPtr[i];
		if( a == prevArea || a <= 0 || a >= numAreas )
		{
			continue;
		}
		prevArea = a;

		const uint32 begin = file->GetAreaPropBegin( a );
		const uint32 end = file->GetAreaPropEnd( a );
		for( uint32 idx = begin; idx < end; idx++ )
		{
			const uint32 propIdU = file->GetAreaPropId( idx );
			if( propIdU >= ( uint32 )numProps )
			{
				continue;
			}
			const int propId = ( int )propIdU;
			const baasPropRecord_t& rec = props[propId];
			if( rec.boundsMax.x < bounds[0].x || rec.boundsMin.x > bounds[1].x ||
				rec.boundsMax.y < bounds[0].y || rec.boundsMin.y > bounds[1].y ||
				rec.maxZ < bounds[0].z || rec.minZ > bounds[1].z )
			{
				continue;
			}

			bool dup = false;
			for( int k = 0; k < count; k++ )
			{
				if( outPropIds[k] == propId )
				{
					dup = true;
					break;
				}
			}
			if( dup )
			{
				continue;
			}

			const float cx = idMath::ClampFloat( rec.boundsMin.x, rec.boundsMax.x, qCenter.x );
			const float cy = idMath::ClampFloat( rec.boundsMin.y, rec.boundsMax.y, qCenter.y );
			const float distSqr = Square( qCenter.x - cx ) + Square( qCenter.y - cy );

			if( count < cap )
			{
				outPropIds[count] = propId;
				bestDistSqr[count] = distSqr;
				if( count == 0 || distSqr > worstDistSqr )
				{
					worstDistSqr = distSqr;
					worstIdx = count;
				}
				count++;
			}
			else if( distSqr < worstDistSqr )
			{
				outPropIds[worstIdx] = propId;
				bestDistSqr[worstIdx] = distSqr;
				worstIdx = 0;
				worstDistSqr = bestDistSqr[0];
				for( int k = 1; k < count; k++ )
				{
					if( bestDistSqr[k] > worstDistSqr )
					{
						worstDistSqr = bestDistSqr[k];
						worstIdx = k;
					}
				}
			}
		}
	}
	return count;
}
