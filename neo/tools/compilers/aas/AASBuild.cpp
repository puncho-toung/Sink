/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2022 Harrie van Ginneken
Copyright (C) 2022 Robert Beckebans

This file is part of the Doom 3 GPL Source Code (?Doom 3 Source Code?).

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

#include "AASBuild_local.h"
#include "../../../renderer/ProcCooker.h"
#include "../ToolCancelGuard.h"
#include "../../../framework/AtomicFileStage.h"
#include "../compiler_public.h" //puncho - TC1
#include "../dmap/CompilerPhase.h" //puncho - TC0
#include "../../../aas/AASFile_router.h"	//puncho - R2 router

#include <atomic>
#include <signal.h>
#include <string>
#include <vector>

//puncho start - R2 router: an AAS compile also bakes the router's lists
#ifdef _WIN32
#include <wchar.h>
#else
#include <errno.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sys/wait.h>	// WEXITSTATUS, for the bake's result
#include <unistd.h>
extern char** environ;
#endif
static idCVar aas_routerBake( "aas_routerBake", "1", CVAR_TOOL | CVAR_BOOL, "after an AAS compile, bake the router's walk lists beside each AAS file it wrote (needs the program aasrouterbake in the base path); 0: a compile writes no router file, and the command routerMap writes the router maps only" );
static idCVar aas_routerFormatVersion( "aas_routerFormatVersion", "0", CVAR_TOOL | CVAR_INTEGER, "WP-AD7: router list format (0 = auto nlw4/nlw5, 4 = force nlw4, 5 = force nlw5)", 0, 5 );
static idCVar aas_routerBakeFly( "aas_routerBakeFly", "1", CVAR_TOOL | CVAR_BOOL, "WP-AD7: bake fly router lists when allowFlyReachabilities is enabled" );
static idCVar aas_routerFlyLevels( "aas_routerFlyLevels", "128:4:512,256:8:3072,1024:8:0:4096", CVAR_TOOL, "WP-AD7: level spec for fly router list bakes" );
static idCVar aas_routerFlyMaxAreas( "aas_routerFlyMaxAreas", "65536", CVAR_TOOL | CVAR_INTEGER, "WP-AD7: max enabled areas for automatic fly router bake (0 = unlimited)", 0, 2000000 );
static void RemoveRouterArtifactsOnly( const idStr& aasName );
static void RemoveRouterFiles( const idStr& aasName );
//puncho end - R2 router

// WP-BC0 / WP-AD8 (Gate AAS-D3): Thin forwarder to shared ToolCancelGuard
void AASBuild_RegisterCancelHandlers()
{
	ToolCancelGuard_RegisterHandlers();
}

struct aasScopedTmpPath_t
{
	idStr	relTmp;
	int		slot;
	bool	committed;

	aasScopedTmpPath_t() : slot( -1 ), committed( true )
	{
	}

	explicit aasScopedTmpPath_t( const idStr& inRelTmp ) : slot( -1 ), committed( true )
	{
		Reset( inRelTmp );
	}

	void Reset( const idStr& inRelTmp )
	{
		if( !committed && !relTmp.IsEmpty() )
		{
			fileSystem->RemoveFile( relTmp.c_str() );
		}
		ToolCancelGuard_UnregisterActiveTmpSlot( slot );
		slot = -1;
		relTmp = inRelTmp;
		committed = relTmp.IsEmpty();
		if( !relTmp.IsEmpty() )
		{
			const idStr osPath = fileSystem->RelativePathToOSPath( relTmp.c_str(), "fs_basepath" );
			slot = ToolCancelGuard_RegisterActiveTmpOSPath( osPath.c_str() );
		}
	}

	bool Commit( const char* finalRelPath )
	{
		if( relTmp.IsEmpty() || finalRelPath == NULL || finalRelPath[0] == '\0' )
		{
			return false;
		}
		if( !fileSystem->RenameFile( relTmp.c_str(), finalRelPath, "fs_basepath" ) )
		{
			return false;
		}
		committed = true;
		ToolCancelGuard_UnregisterActiveTmpSlot( slot );
		slot = -1;
		return true;
	}

	void ReleaseWithoutDelete()
	{
		committed = true;
		ToolCancelGuard_UnregisterActiveTmpSlot( slot );
		slot = -1;
	}

	~aasScopedTmpPath_t()
	{
		if( !committed && !relTmp.IsEmpty() )
		{
			fileSystem->RemoveFile( relTmp.c_str() );
		}
		ToolCancelGuard_UnregisterActiveTmpSlot( slot );
		slot = -1;
	}
};

static void RemoveRouterLists( const char* listsName );
static bool AASBuild_StageProfileForFile(
	const idStr& aasName,
	idAASFileLocal* file,
	int profile,
	bool bake,
	bool keepMaps,
	bool commitOutput,
	int requestedFmt,
	aasScopedTmpPath_t& outScopedListsTmp,
	aasScopedTmpPath_t& outScopedCertTmp,
	idStr& outFinalListsName,
	int& outBakedFmt,
	bool& outDidBake );

#define BFL_PATCH		0x1000

extern idCVar aas_visFile;	//puncho - Phase 2C H3: AASBuild_vis.cpp; the cut sources are recorded only for its overlay

//===============================================================
//
//	idAASBuild
//
//===============================================================

/*
============
idAASBuild::idAASBuild
============
*/
idAASBuild::idAASBuild()
{
	file = NULL;
	procNodes = NULL;
	numProcNodes = 0;
	numGravitationalSubdivisions = 0;
	numMergedLeafNodes = 0;
	numLedgeSubdivisions = 0;
	ledgeMap = NULL;
	forceSolidContents = false;	//puncho - Phase 2C H12
	//puncho start - Phase 2C H3
	brushMapFile = NULL;
	cutTerrain = false;
	visCuts = NULL;
	faceCutSource.SetGranularity( 65536 );	// grown a face at a time in StoreFile
	//puncho end
	cachedCRCGeom = 0;
	cachedBasePropCRC = 0u;
	hasCachedBasePropCRC = false;
}

/*
============
idAASBuild::~idAASBuild
============
*/
idAASBuild::~idAASBuild()
{
	Shutdown();
}

/*
================
idAASBuild::Shutdown
================
*/
void idAASBuild::Shutdown()
{
	aasSettings = NULL;
	if( file )
	{
		delete file;
		file = NULL;
	}
	DeleteProcBSP();
	numGravitationalSubdivisions = 0;
	numMergedLeafNodes = 0;
	numLedgeSubdivisions = 0;
	ledgeList.Clear();
	if( ledgeMap )
	{
		delete ledgeMap;
		ledgeMap = NULL;
	}
	pendingProps.Clear();
	FreeCutSources();	//puncho - Phase 2C H3
}

/*
================
idAASBuild::ParseProcNodes
================
*/
void idAASBuild::ParseProcNodes( idLexer* src )
{
	int i;

	src->ExpectTokenString( "{" );

	idAASBuild::numProcNodes = src->ParseInt();
	if( idAASBuild::numProcNodes < 0 )
	{
		src->Error( "idAASBuild::ParseProcNodes: bad numProcNodes" );
	}
	idAASBuild::procNodes = ( aasProcNode_t* )Mem_ClearedAlloc( idAASBuild::numProcNodes * sizeof( aasProcNode_t ), TAG_TOOLS );

	for( i = 0; i < idAASBuild::numProcNodes; i++ )
	{
		aasProcNode_t* node;

		node = &( idAASBuild::procNodes[i] );

		src->Parse1DMatrix( 4, node->plane.ToFloatPtr() );
		node->children[0] = src->ParseInt();
		node->children[1] = src->ParseInt();
	}

	src->ExpectTokenString( "}" );
}

/*
================
idAASBuild::LoadProcBSP
================
*/
bool idAASBuild::LoadProcBSP( const char* name, ID_TIME_T minFileTime )
{
	idStr fileName;
	idToken token;
	idLexer* src;

	// load it
	fileName = name;
	fileName.SetFileExtension( PROC_FILE_EXT );

	// WP-BC2: O(1) 'NODE' seek for UBC1 BPRC v2 .proc or fresh generated/*.bproc
	{
		idList<bprocDiskNode_t> ubcNodes;
		bool wasUbc = false;
		bool tooOld = false;
		if( ReadUbcProcNodesFromPath( fileName.c_str(), minFileTime, true, ubcNodes, wasUbc, tooOld ) )
		{
			idAASBuild::numProcNodes = ubcNodes.Num();
			if( idAASBuild::numProcNodes > 0 )
			{
				idAASBuild::procNodes = ( aasProcNode_t* )Mem_ClearedAlloc( ( size_t )idAASBuild::numProcNodes * sizeof( aasProcNode_t ), TAG_TOOLS );
				for( int i = 0; i < idAASBuild::numProcNodes; i++ )
				{
					idAASBuild::procNodes[ i ].plane[ 0 ]    = ubcNodes[ i ].plane[ 0 ];
					idAASBuild::procNodes[ i ].plane[ 1 ]    = ubcNodes[ i ].plane[ 1 ];
					idAASBuild::procNodes[ i ].plane[ 2 ]    = ubcNodes[ i ].plane[ 2 ];
					idAASBuild::procNodes[ i ].plane[ 3 ]    = ubcNodes[ i ].plane[ 3 ];
					idAASBuild::procNodes[ i ].children[ 0 ] = ubcNodes[ i ].children[ 0 ];
					idAASBuild::procNodes[ i ].children[ 1 ] = ubcNodes[ i ].children[ 1 ];
				}
			}
			return true;
		}
		if( tooOld || wasUbc )
		{
			return false;
		}
	}

	src = new idLexer( fileName, LEXFL_NOSTRINGCONCAT | LEXFL_NODOLLARPRECOMPILE );
	if( !src->IsLoaded() )
	{
		common->Warning( "idAASBuild::LoadProcBSP: couldn't load %s", fileName.c_str() );
		delete src;
		return false;
	}

	// if the file is too old
	if( src->GetFileTime() < minFileTime )
	{
		delete src;
		return false;
	}

	if( !src->ReadToken( &token ) || ProcFileVersion( token ) == 0 )
	{
		common->Warning( "idAASBuild::LoadProcBSP: bad id '%s' instead of '%s', '%s' or '%s'", token.c_str(), PROC_FILE_ID, PROC_FILE_ID_004, PROC_FILE_ID_003 );
		delete src;
		return false;
	}

	// parse the file
	while( 1 )
	{
		if( !src->ReadToken( &token ) )
		{
			break;
		}

		if( token == "model" )
		{
			src->SkipBracedSection();
			continue;
		}

		if( token == "shadowModel" )
		{
			src->SkipBracedSection();
			continue;
		}

		if( token == "interAreaPortals" )
		{
			src->SkipBracedSection();
			continue;
		}

		if( token == "nodes" )
		{
			idAASBuild::ParseProcNodes( src );
			break;
		}

		src->Error( "idAASBuild::LoadProcBSP: bad token \"%s\"", token.c_str() );
	}

	delete src;

	return true;
}

/*
============
idAASBuild::DeleteProcBSP
============
*/
void idAASBuild::DeleteProcBSP()
{
	if( procNodes )
	{
		Mem_Free( procNodes );
		procNodes = NULL;
	}
	numProcNodes = 0;
}

/*
============
idAASBuild::ChoppedAwayByProcBSP
============
*/
bool idAASBuild::ChoppedAwayByProcBSP( int nodeNum, idFixedWinding* w, const idVec3& normal, const idVec3& origin, const float radius )
{
	int res;
	idFixedWinding back;
	aasProcNode_t* node;
	float dist;

	do
	{
		node = idAASBuild::procNodes + nodeNum;
		dist = node->plane.Normal() * origin + node->plane[3];
		if( dist > radius )
		{
			res = SIDE_FRONT;
		}
		else if( dist < -radius )
		{
			res = SIDE_BACK;
		}
		else
		{
			res = w->Split( &back, node->plane, ON_EPSILON );
		}
		if( res == SIDE_FRONT )
		{
			nodeNum = node->children[0];
		}
		else if( res == SIDE_BACK )
		{
			nodeNum = node->children[1];
		}
		else if( res == SIDE_ON )
		{
			// continue with the side the winding faces
			if( node->plane.Normal() * normal > 0.0f )
			{
				nodeNum = node->children[0];
			}
			else
			{
				nodeNum = node->children[1];
			}
		}
		else
		{
			// if either node is not solid
			if( node->children[0] < 0 || node->children[1] < 0 )
			{
				return false;
			}
			// only recurse if the node is not solid
			if( node->children[1] > 0 )
			{
				if( !idAASBuild::ChoppedAwayByProcBSP( node->children[1], &back, normal, origin, radius ) )
				{
					return false;
				}
			}
			nodeNum = node->children[0];
		}
	}
	while( nodeNum > 0 );
	if( nodeNum < 0 )
	{
		return false;
	}
	return true;
}

/*
============
idAASBuild::ClipBrushSidesWithProcBSP
============
*/
void idAASBuild::ClipBrushSidesWithProcBSP( idBrushList& brushList )
{
	int i, clippedSides;
	idBrush* brush;
	idFixedWinding neww;
	idBounds bounds;
	float radius;
	idVec3 origin;

	// if the .proc file has no BSP tree
	if( idAASBuild::procNodes == NULL )
	{
		return;
	}

	clippedSides = 0;
	for( brush = brushList.Head(); brush; brush = brush->Next() )
	{
		for( i = 0; i < brush->GetNumSides(); i++ )
		{

			if( !brush->GetSide( i )->GetWinding() )
			{
				continue;
			}

			// make a local copy of the winding
			neww = *brush->GetSide( i )->GetWinding();
			neww.GetBounds( bounds );
			origin = ( bounds[1] - bounds[0] ) * 0.5f;
			radius = origin.Length() + ON_EPSILON;
			origin = bounds[0] + origin;

			if( ChoppedAwayByProcBSP( 0, &neww, brush->GetSide( i )->GetPlane().Normal(), origin, radius ) )
			{
				brush->GetSide( i )->SetFlag( SFL_USED_SPLITTER );
				clippedSides++;
			}
		}
	}

	common->Printf( "%6d brush sides clipped\n", clippedSides );
}

/*
============
idAASBuild::ContentsForAAS
============
*/
int idAASBuild::ContentsForAAS( int contents )
{
	int c;

	//puncho - Phase 2C H12: the primitives of a func_aas_solid that lists the type being built are AAS solid, whatever their materials
	if( forceSolidContents || ( contents & ( CONTENTS_SOLID | CONTENTS_AAS_SOLID | CONTENTS_MONSTERCLIP ) ) )
	{
		return AREACONTENTS_SOLID;
	}
	c = 0;
	if( contents & CONTENTS_WATER )
	{
		c |= AREACONTENTS_WATER;
	}
	if( contents & CONTENTS_AREAPORTAL )
	{
		c |= AREACONTENTS_CLUSTERPORTAL;
	}
	if( contents & CONTENTS_AAS_OBSTACLE )
	{
		c |= AREACONTENTS_OBSTACLE;
	}
	return c;
}

//puncho start - Phase 2C P2.4
static idCVar aas_mapPointsDouble( "aas_mapPointsDouble", "1", CVAR_TOOL | CVAR_BOOL, "1 = a Valve 220 side whose map points float does not hold takes its plane from the points as the map's text has them (the parser keeps them in double), rounded once, and its plane kept in double (aas_brushWindingsDouble) from them too; 0 = the planes from the points rounded to float, as in v0001.7l" );
//puncho end

// WP-SL6 (C-16): per-(chunk, primitive) chunk-local brush cut-source cache built once per chunk brush
struct aasShareChunkBrushCacheEntry_t
{
	bool			built;
	bool			valid;
	idVec3			parseOrigin;
	idBounds		fileBounds;
	idVec3			fileCentroid;
	idList<idPlane>	filePlanes;

	aasShareChunkBrushCacheEntry_t() : built( false ), valid( false ), parseOrigin( vec3_origin ), fileCentroid( vec3_origin )
	{
		fileBounds.Clear();
	}
};

static idList< idList< aasShareChunkBrushCacheEntry_t > > aasShareChunkCache;

struct aasScopedShareChunkCache_t
{
	aasScopedShareChunkCache_t()
	{
		aasShareChunkCache.Clear();
	}
	~aasScopedShareChunkCache_t()
	{
		aasShareChunkCache.Clear();
	}
};

/*
============
idAASBuild::AddBrushForMapBrush
============
*/
idBrushList idAASBuild::AddBrushesForMapBrush( const idMapBrush* mapBrush, const idVec3& origin, const idMat3& axis, int entityNum, int primitiveNum, idBrushList brushList )
{
	int contents, i;
	idMapBrushSide* mapSide;
	const idMaterial* mat;
	idList<idBrushSide*> sideList;
	idBrush* brush;
	idPlane plane;
	const idBrushFrame worldFrame;	//puncho - Phase 2C P2.2: centre 0, the AAS windings are made at world coordinates

	contents = 0;
	for( i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		mapSide = mapBrush->GetSide( i );
		mat = declManager->FindMaterial( mapSide->GetMaterial() );
		contents |= mat->GetContentFlags();
		plane = mapSide->GetPlane();
		plane.FixDegeneracies( DEGENERATE_DIST_EPSILON );
		//puncho start - Phase 2C P2.2: a non-axial Valve 220 side whose map points define its plane keeps the plane
		// made from those points in double (dmap's S5b rule, idBrushFrame::PlaneFromPoints): the stored float plane is off
		// by an ulp of its distance far from the origin. The points are less the entity origin the parser took off
		//puncho start - Phase 2C P2.4: the points as the map's text has them; a side whose points float does not hold
		// takes its plane from them as well, rounded once: the stored plane was made in float from the rounded points, so
		// rotated content far from the origin was not the content at the origin moved (66 maps, 11 rotated sets at 0, 28k
		// and 30k, full pipeline: aas48 area spread 4.27 % in v0001.7l, 4.33 % with the text's points for the plane kept
		// in double alone, 1.33 % with this; integer points keep their bytes, float holds them)
		idDPlane dplane;
		bool sourcePlane = false;
		if( mapSide->GetProjectionType() == idMapBrushSide::PROJECTION_VALVE220 )
		{
			double points[3][3];
			mapSide->GetPlanePoints( points, aas_mapPointsDouble.GetBool() );
			sourcePlane = worldFrame.PlaneFromPointsDouble( points, mapSide->GetOrigin(), plane, dplane );
		}
		if( sourcePlane && aas_mapPointsDouble.GetBool() && mapSide->HasPlanePointsDouble() )
		{
			plane = dplane.ToPlane();
			plane.FixDegeneracies( DEGENERATE_DIST_EPSILON );
		}
		//puncho end
		sideList.Append( new idBrushSide( plane, -1 ) );
		if( aas_brushWindingsDouble.GetBool() && sourcePlane )	//puncho - Phase 2C P2.4: the plane made above
		{
			sideList[sideList.Num() - 1]->SetDPlane( dplane );
		}
		//puncho end
	}

	contents = ContentsForAAS( contents );
	if( !contents )
	{
		for( i = 0; i < sideList.Num(); i++ )
		{
			delete sideList[i];
		}
		return brushList;
	}

	brush = new idBrush();
	brush->SetContents( contents );

	if( !brush->FromSides( sideList ) )
	{
		//puncho - Phase 2C H3 (F4): the editor's numbers (and the entity's name)
		common->Warning( "brush primitive %d on entity %d%s is degenerate", primitiveNum, entityNum, EditorEntityName( entityNum ).c_str() );
		delete brush;
		return brushList;
	}

	brush->SetEntityNum( entityNum );
	brush->SetPrimitiveNum( primitiveNum );
	//puncho start - Phase 2C H3: the cut sources of the brush's sides, side i the map's side i; the primitive and the
	// planes in the file's coordinates (the brush is still at them, less the origin the parser took off)
	if( aasCutSources )
	{
		bool handledShare = false;
		const int shareRecIdx = mapBrush->GetShareRecord();
		if( shareRecIdx >= 0 && brushMapFile != NULL && shareRecIdx < brushMapFile->GetNumSharePlaces() )
		{
			// WP-SL6 (C-16): bounds, centroid and side planes in the chunk's own coordinates (built once per chunk brush),
			// paired with the placement record's rigid transform (t, R).
			const idMapSharePlace& rec = brushMapFile->GetSharePlace( shareRecIdx );
			const int chunkIdx = rec.chunkIndex;
			const int srcIdx = mapBrush->GetShareSource();
			if( chunkIdx >= 0 && chunkIdx < brushMapFile->GetNumShareChunks() )
			{
				const idMapEntity* chunkEnt = brushMapFile->GetShareChunk( chunkIdx ).entity;
				if( chunkEnt != NULL && srcIdx >= 0 && srcIdx < chunkEnt->GetNumPrimitives() )
				{
					if( aasShareChunkCache.Num() < brushMapFile->GetNumShareChunks() )
					{
						aasShareChunkCache.SetNum( brushMapFile->GetNumShareChunks() );
					}
					idList< aasShareChunkBrushCacheEntry_t >& chunkCache = aasShareChunkCache[chunkIdx];
					if( chunkCache.Num() < chunkEnt->GetNumPrimitives() )
					{
						chunkCache.SetNum( chunkEnt->GetNumPrimitives() );
					}
					aasShareChunkBrushCacheEntry_t& entry = chunkCache[srcIdx];
					if( !entry.built )
					{
						entry.built = true;
						entry.valid = false;
						const idMapPrimitive* srcPrim = chunkEnt->GetPrimitive( srcIdx );
						if( srcPrim != NULL && srcPrim->GetType() == idMapPrimitive::TYPE_BRUSH )
						{
							const idMapBrush* srcBrush = static_cast<const idMapBrush*>( srcPrim );
							idList<idBrushSide*> chunkSideList;
							for( i = 0; i < srcBrush->GetNumSides(); i++ )
							{
								const idMapBrushSide* srcSide = srcBrush->GetSide( i );
								idPlane srcPlane = srcSide->GetPlane();
								srcPlane.FixDegeneracies( DEGENERATE_DIST_EPSILON );
								idDPlane srcDPlane;
								bool hasSrcPlane = false;
								if( srcSide->GetProjectionType() == idMapBrushSide::PROJECTION_VALVE220 )
								{
									double pts[3][3];
									srcSide->GetPlanePoints( pts, aas_mapPointsDouble.GetBool() );
									hasSrcPlane = worldFrame.PlaneFromPointsDouble( pts, srcSide->GetOrigin(), srcPlane, srcDPlane );
								}
								if( hasSrcPlane && aas_mapPointsDouble.GetBool() && srcSide->HasPlanePointsDouble() )
								{
									srcPlane = srcDPlane.ToPlane();
									srcPlane.FixDegeneracies( DEGENERATE_DIST_EPSILON );
								}
								chunkSideList.Append( new idBrushSide( srcPlane, -1 ) );
								if( aas_brushWindingsDouble.GetBool() && hasSrcPlane )
								{
									chunkSideList[chunkSideList.Num() - 1]->SetDPlane( srcDPlane );
								}
							}
							idBrush chunkBrush;
							chunkBrush.SetContents( contents );
							if( chunkBrush.FromSides( chunkSideList ) )
							{
								entry.parseOrigin = srcBrush->GetNumSides() > 0 ? srcBrush->GetSide( 0 )->GetOrigin() : vec3_origin;
								entry.fileBounds = idBounds( chunkBrush.GetBounds()[0] + entry.parseOrigin, chunkBrush.GetBounds()[1] + entry.parseOrigin );
								idList<idVec3> corners;
								for( i = 0; i < chunkBrush.GetNumSides(); i++ )
								{
									const idWinding* w = chunkBrush.GetSide( i )->GetWinding();
									for( int j = 0; w && j < w->GetNumPoints(); j++ )
									{
										corners.Append( ( *w )[j].ToVec3() + entry.parseOrigin );
									}
								}
								entry.fileCentroid = CutCentroid( corners );
								entry.filePlanes.SetNum( chunkBrush.GetNumSides() );
								for( i = 0; i < chunkBrush.GetNumSides(); i++ )
								{
									idPlane fp = chunkBrush.GetSide( i )->GetPlane();
									fp.TranslateSelf( entry.parseOrigin );
									entry.filePlanes[i] = fp;
								}
								entry.valid = true;
							}
						}
					}

					if( entry.valid && entry.filePlanes.Num() == brush->GetNumSides() )
					{
						const idVec3 recOrigin( ( float )rec.origin[0], ( float )rec.origin[1], ( float )rec.origin[2] );
						const idMat3 recMat3(
							( float )rec.rotation[0], ( float )rec.rotation[1], ( float )rec.rotation[2],
							( float )rec.rotation[3], ( float )rec.rotation[4], ( float )rec.rotation[5],
							( float )rec.rotation[6], ( float )rec.rotation[7], ( float )rec.rotation[8] );
						const int prim = aasCutSources->AddPrim( AASCUTPRIM_BRUSH, entityNum, primitiveNum, entry.filePlanes.Num(),
											 entry.fileBounds, entry.fileCentroid,
											 aasCutSources->AddXform( entry.parseOrigin, recOrigin, recMat3 ) );
						for( i = 0; i < brush->GetNumSides(); i++ )
						{
							brush->GetSide( i )->SetCutSource( aasCutSources->Add( AASCUT_SIDE, prim, i, entry.filePlanes[i] ) );
						}
					}
					// WP-SL6 (Fable m10): never fall back to recording world-space coordinates under the share
					// record's identity if chunk-space FromSides failed or plane counts diverged.
					handledShare = true;
				}
			}
		}

		if( !handledShare )
		{
			const idVec3 parseOrigin = mapBrush->GetNumSides() > 0 ? mapBrush->GetSide( 0 )->GetOrigin() : vec3_origin;
			const idBounds fileBounds( brush->GetBounds()[0] + parseOrigin, brush->GetBounds()[1] + parseOrigin );
			idList<idVec3> corners;	// the corners of its sides' polygons, for the centroid
			for( i = 0; i < brush->GetNumSides(); i++ )
			{
				const idWinding* w = brush->GetSide( i )->GetWinding();
				for( int j = 0; w && j < w->GetNumPoints(); j++ )
				{
					corners.Append( ( *w )[j].ToVec3() + parseOrigin );
				}
			}
			const int prim = aasCutSources->AddPrim( cutTerrain ? AASCUTPRIM_TERRAIN : AASCUTPRIM_BRUSH, entityNum, primitiveNum, mapBrush->GetNumSides(),
								 fileBounds, CutCentroid( corners ), aasCutSources->AddXform( parseOrigin, origin, axis ) );
			for( i = 0; i < brush->GetNumSides(); i++ )
			{
				idPlane filePlane = brush->GetSide( i )->GetPlane();
				filePlane.TranslateSelf( parseOrigin );
				brush->GetSide( i )->SetCutSource( aasCutSources->Add( cutTerrain ? AASCUT_TERRAIN : AASCUT_SIDE, prim, i, filePlane ) );
			}
		}
	}
	//puncho end
	brush->Transform( origin, axis );
	brushList.AddToTail( brush );

	return brushList;
}
/*
============
idAASBuild::AddBrushesForMapPolygonMesh
============
*/

idBrushList idAASBuild::AddBrushesForMapPolygonMesh( const MapPolygonMesh* mapMesh, const idVec3& origin, const idMat3& axis, int entityNum, int primitiveNum, idBrushList brushList )
{
	int contents = 0;
	int validBrushes = 0;
	int prim = -1;	//puncho - Phase 2C H3

	idFixedWinding w;
	idPlane plane;
	idVec3 d1, d2;
	idBrush* brush;
	const idMaterial* mat;

	//per map polygon
	for( int p = 0 ; p < mapMesh->GetNumPolygons(); p++ )
	{
		const MapPolygon& face = mapMesh->GetFace( p );

		mat = declManager->FindMaterial( face.GetMaterial() );
		contents = ContentsForAAS( mat->GetContentFlags() );

		if( !contents )
		{
			return brushList;
		}

		const idList<idDrawVert>& verts = mapMesh->GetDrawVerts();
		const idList<int>& indices = face.GetIndexes();

		//create brush from triangle

		//Front face
		d1 = verts[indices[1]].xyz - verts[indices[0]].xyz;
		d2 = verts[indices[2]].xyz - verts[indices[0]].xyz;
		plane.SetNormal( d1.Cross( d2 ) );
		if( plane.Normalize() != 0.0f )
		{
			plane.FitThroughPoint( verts[indices[2]].xyz );

			w.Clear();
			w += verts[indices[0]].xyz;
			w += verts[indices[1]].xyz;
			w += verts[indices[2]].xyz;

			brush = new idBrush();
			brush->SetContents( contents );
			if( brush->FromWinding( w, plane ) )
			{
				brush->SetEntityNum( entityNum );
				brush->SetPrimitiveNum( primitiveNum );
				brush->SetFlag( BFL_PATCH );
				//puncho start - Phase 2C H3: one primitive for the mesh, every piece's sides its sources
				if( aasCutSources && prim < 0 )
				{
					idBounds meshBounds;
					meshBounds.Clear();
					idList<idVec3> points;
					for( int v = 0; v < verts.Num(); v++ )
					{
						meshBounds.AddPoint( verts[v].xyz );
						points.Append( verts[v].xyz );
					}
					prim = aasCutSources->AddPrim( AASCUTPRIM_PATCH, entityNum, primitiveNum, 0, meshBounds, CutCentroid( points ), aasCutSources->AddXform( vec3_origin, origin, axis ) );
				}
				SetPieceCutSources( brush, prim );
				//puncho end
				brush->Transform( origin, axis );
				brushList.AddToTail( brush );
				validBrushes++;
			}
			else
			{
				delete brush;
			}
		}
	}

	if( !validBrushes )
	{
		//puncho - Phase 2C H3 (F4)
		common->Warning( "map polygon primitive %d on entity %d%s is completely degenerate", primitiveNum, entityNum, EditorEntityName( entityNum ).c_str() );
	}

	return brushList;
}

/*
============
idAASBuild::AddBrushesForPatch
============
*/
idBrushList idAASBuild::AddBrushesForMapPatch( const idMapPatch* mapPatch, const idVec3& origin, const idMat3& axis, int entityNum, int primitiveNum, idBrushList brushList )
{
	int i, j, contents, validBrushes;
	float dot;
	int v1, v2, v3, v4;
	idFixedWinding w;
	idPlane plane;
	idVec3 d1, d2;
	idBrush* brush;
	idSurface_Patch mesh;
	const idMaterial* mat;

	mat = declManager->FindMaterial( mapPatch->GetMaterial() );
	contents = ContentsForAAS( mat->GetContentFlags() );

	if( !contents )
	{
		return brushList;
	}

	mesh = idSurface_Patch( *mapPatch );

	//puncho start - Phase 2C H3: the patch as one primitive (bounds of its control points, which the parser leaves in the
	// file's coordinates); every piece's sides its sources
	int prim = -1;
	if( aasCutSources )
	{
		idBounds patchBounds;
		patchBounds.Clear();
		idList<idVec3> points;
		for( i = 0; i < mapPatch->GetNumVertices(); i++ )
		{
			patchBounds.AddPoint( ( *mapPatch )[i].xyz );
			points.Append( ( *mapPatch )[i].xyz );
		}
		prim = aasCutSources->AddPrim( AASCUTPRIM_PATCH, entityNum, primitiveNum, 0, patchBounds, CutCentroid( points ), aasCutSources->AddXform( vec3_origin, origin, axis ) );
	}
	//puncho end

	// if the patch has an explicit number of subdivisions use it to avoid cracks
	if( mapPatch->GetExplicitlySubdivided() )
	{
		mesh.SubdivideExplicit( mapPatch->GetHorzSubdivisions(), mapPatch->GetVertSubdivisions(), false, true );
	}
	else
	{
		mesh.Subdivide( DEFAULT_CURVE_MAX_ERROR_CD, DEFAULT_CURVE_MAX_ERROR_CD, DEFAULT_CURVE_MAX_LENGTH_CD, false );
	}

	validBrushes = 0;

	for( i = 0; i < mesh.GetWidth() - 1; i++ )
	{
		for( j = 0; j < mesh.GetHeight() - 1; j++ )
		{

			v1 = j * mesh.GetWidth() + i;
			v2 = v1 + 1;
			v3 = v1 + mesh.GetWidth() + 1;
			v4 = v1 + mesh.GetWidth();

			d1 = mesh[v2].xyz - mesh[v1].xyz;
			d2 = mesh[v3].xyz - mesh[v1].xyz;
			plane.SetNormal( d1.Cross( d2 ) );
			if( plane.Normalize() != 0.0f )
			{
				plane.FitThroughPoint( mesh[v1].xyz );
				dot = plane.Distance( mesh[v4].xyz );
				// if we can turn it into a quad
				if( idMath::Fabs( dot ) < 0.1f )
				{
					w.Clear();
					w += mesh[v1].xyz;
					w += mesh[v2].xyz;
					w += mesh[v3].xyz;
					w += mesh[v4].xyz;

					brush = new idBrush();
					brush->SetContents( contents );
					if( brush->FromWinding( w, plane ) )
					{
						brush->SetEntityNum( entityNum );
						brush->SetPrimitiveNum( primitiveNum );
						brush->SetFlag( BFL_PATCH );
						SetPieceCutSources( brush, prim );	//puncho - Phase 2C H3
						brush->Transform( origin, axis );
						brushList.AddToTail( brush );
						validBrushes++;
					}
					else
					{
						delete brush;
					}
					continue;
				}
				else
				{
					// create one of the triangles
					w.Clear();
					w += mesh[v1].xyz;
					w += mesh[v2].xyz;
					w += mesh[v3].xyz;

					brush = new idBrush();
					brush->SetContents( contents );
					if( brush->FromWinding( w, plane ) )
					{
						brush->SetEntityNum( entityNum );
						brush->SetPrimitiveNum( primitiveNum );
						brush->SetFlag( BFL_PATCH );
						SetPieceCutSources( brush, prim );	//puncho - Phase 2C H3
						brush->Transform( origin, axis );
						brushList.AddToTail( brush );
						validBrushes++;
					}
					else
					{
						delete brush;
					}
				}
			}
			// create the other triangle
			d1 = mesh[v3].xyz - mesh[v1].xyz;
			d2 = mesh[v4].xyz - mesh[v1].xyz;
			plane.SetNormal( d1.Cross( d2 ) );
			if( plane.Normalize() != 0.0f )
			{
				plane.FitThroughPoint( mesh[v1].xyz );

				w.Clear();
				w += mesh[v1].xyz;
				w += mesh[v3].xyz;
				w += mesh[v4].xyz;

				brush = new idBrush();
				brush->SetContents( contents );
				if( brush->FromWinding( w, plane ) )
				{
					brush->SetEntityNum( entityNum );
					brush->SetPrimitiveNum( primitiveNum );
					brush->SetFlag( BFL_PATCH );
					SetPieceCutSources( brush, prim );	//puncho - Phase 2C H3
					brush->Transform( origin, axis );
					brushList.AddToTail( brush );
					validBrushes++;
				}
				else
				{
					delete brush;
				}
			}
		}
	}

	if( !validBrushes )
	{
		//puncho - Phase 2C H3 (F4)
		common->Warning( "patch primitive %d on entity %d%s is completely degenerate", primitiveNum, entityNum, EditorEntityName( entityNum ).c_str() );
	}

	return brushList;
}

/*
============
idAASBuild::AddBrushesForMapEntity
============
*/
idBrushList idAASBuild::AddBrushesForMapEntity( const idMapEntity* mapEnt, int entityNum, idBrushList brushList )
{
	int i;
	idVec3 origin;
	idMat3 axis;

	if( mapEnt->GetNumPrimitives() < 1 )
	{
		return brushList;
	}

	mapEnt->epairs.GetVector( "origin", "0 0 0", origin );
	if( !mapEnt->epairs.GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", axis ) )
	{
		float angle = mapEnt->epairs.GetFloat( "angle" );
		if( angle != 0.0f )
		{
			axis = idAngles( 0.0f, angle, 0.0f ).ToMat3();
		}
		else
		{
			axis.Identity();
		}
	}
	//puncho - Phase 2C H12 fix1: a func_aas_solid's brushes stand where the editor shows them: nothing spawns the entity,
	// so no angle or rotation key turns them (its origin still places them, as for every brush entity)
	if( forceSolidContents )
	{
		axis.Identity();
	}

	for( i = 0; i < mapEnt->GetNumPrimitives(); i++ )
	{
		idMapPrimitive*	mapPrim;

		mapPrim = mapEnt->GetPrimitive( i );
		//puncho start - Phase 2C H3: the editor's numbers, not the loader's (F4, the cut sources): a func_group's
		// primitive the loader moved into worldspawn keeps its group's; a brush the terrain fold made names its func_terrain
		int fileEntity = mapPrim->GetFileEntity();
		int filePrimitive = mapPrim->GetFilePrimitive();
		const terrainProvenance_t* tp = ( entityNum == 0 && brushMapFile != NULL ) ? brushMapFile->GetTerrainProvenance( i ) : NULL;
		cutTerrain = tp != NULL;
		if( tp )
		{
			fileEntity = ( tp->tileEntity >= 0 && tp->tileEntity < brushMapFile->GetNumEntities() ) ? brushMapFile->GetEntity( tp->tileEntity )->GetFileNumber() : -1;
			filePrimitive = -1;
		}
		//puncho end
		if( mapPrim->GetType() == idMapPrimitive::TYPE_BRUSH )
		{
			brushList = AddBrushesForMapBrush( static_cast<idMapBrush*>( mapPrim ), origin, axis, fileEntity, filePrimitive, brushList );	//puncho - Phase 2C H3
			continue;
		}
		if( mapPrim->GetType() == idMapPrimitive::TYPE_PATCH )
		{
			if( aasSettings->usePatches )
			{
				brushList = AddBrushesForMapPatch( static_cast<idMapPatch*>( mapPrim ), origin, axis, fileEntity, filePrimitive, brushList );	//puncho - Phase 2C H3
			}
			continue;
		}
		//HVG: Map polygon mesh support
		if( mapPrim->GetType() == idMapPrimitive::TYPE_MESH )
		{
			brushList = AddBrushesForMapPolygonMesh( static_cast< MapPolygonMesh* >( mapPrim ), origin, axis, fileEntity, filePrimitive, brushList );	//puncho - Phase 2C H3
		}
	}
	cutTerrain = false;	//puncho - Phase 2C H3

	return brushList;
}

//puncho start - Phase 2C H3
/*
============
idAASBuild::SetPieceCutSources

  the sources of a patch's or a mesh's AAS piece: each side as it stands before the compile places the piece
============
*/
void idAASBuild::SetPieceCutSources( idBrush* brush, int prim )
{
	if( !aasCutSources || prim < 0 )
	{
		return;
	}
	for( int i = 0; i < brush->GetNumSides(); i++ )
	{
		brush->GetSide( i )->SetCutSource( aasCutSources->Add( AASCUT_PATCH, prim, -1, brush->GetSide( i )->GetPlane() ) );
	}
}

/*
============
idAASBuild::EditorEntityName

  " 'name'" for the map entity the editor numbers fileEntity when it has a name key, else nothing (F4)
============
*/
idStr idAASBuild::EditorEntityName( int fileEntity ) const
{
	if( brushMapFile == NULL || fileEntity < 0 )
	{
		return idStr();
	}
	for( int i = 0; i < brushMapFile->GetNumEntities(); i++ )
	{
		const idMapEntity* ent = brushMapFile->GetEntity( i );
		if( ent->GetFileNumber() == fileEntity )
		{
			const char* name = ent->epairs.GetString( "name" );
			return name[0] ? idStr( va( " '%s'", name ) ) : idStr();
		}
	}
	// WP-SL2 / WP-SL6 (A-28): resolve info_shareplace / func_sharechunk file numbers
	const int placeIdx = brushMapFile->FindSharePlaceByFileNumber( fileEntity );
	if( placeIdx >= 0 )
	{
		const idMapSharePlace& rec = brushMapFile->GetSharePlace( placeIdx );
		const char* cname = ( rec.chunkIndex >= 0 && rec.chunkIndex < brushMapFile->GetNumShareChunks() )
							? brushMapFile->GetShareChunk( rec.chunkIndex ).name.c_str()
							: "<unknown>";
		return idStr( va( " 'info_shareplace #%d (%s)'", placeIdx, cname ) );
	}
	const int chunkIdx = brushMapFile->FindShareChunkByFileNumber( fileEntity );
	if( chunkIdx >= 0 )
	{
		const idMapShareChunk& chunk = brushMapFile->GetShareChunk( chunkIdx );
		return idStr( va( " 'func_sharechunk %s'", chunk.name.c_str() ) );
	}
	return idStr();
}
//puncho end

//puncho start - Phase 2C H12: func_aas_solid (base/def/func.def), the per-type no-navigation brush entity
static const idDict* FindEntityDefDict( const char* name, bool makeDefault );

/*
============
AASSolidListsType

True when the func_aas_solid's aas_types key names the type being built: its fileExtension, the name a monster's
use_aas gives (base/def/aas.def), in any case. The names are separated by spaces, commas or '+'. A name that is no AAS
type, and an empty or missing list (the entity blocks nothing), are warned in every type's compile; a valid entity that
does not name the type prints nothing.
============
*/
static bool AASSolidListsType( const idMapEntity* mapEnt, int entityNum, const idStr& type )
{
	idStr list = mapEnt->epairs.GetString( "aas_types" );
	list.Replace( ",", " " );
	list.Replace( "+", " " );
	//puncho - Phase 2C H12 fix1: no comment or quoted string can form, so every word is a type or is warned
	list.Replace( "\"", " " );
	list.Replace( "'", " " );
	list.Replace( "/", " " );
	idLexer src( list, list.Length(), "aas_types", LEXFL_ONLYSTRINGS | LEXFL_NOERRORS );
	const idDict* types = FindEntityDefDict( "aas_types", false );
	idToken name;
	bool named = false;
	bool listed = false;
	while( src.ReadToken( &name ) )
	{
		named = true;
		listed = listed || ( name.Icmp( type ) == 0 );
		const idKeyValue* kv = ( types != NULL ) ? types->MatchPrefix( "type" ) : NULL;
		for( ; kv != NULL; kv = types->MatchPrefix( "type", kv ) )
		{
			const idDict* typeDict = FindEntityDefDict( kv->GetValue(), false );
			if( typeDict != NULL && name.Icmp( typeDict->GetString( "fileExtension" ) ) == 0 )
			{
				break;
			}
		}
		if( kv == NULL )
		{
			common->Warning( "func_aas_solid '%s' (entity %d): '%s' in aas_types is no AAS type (def/aas.def); it blocks nothing for it", mapEnt->epairs.GetString( "name" ), entityNum, name.c_str() );
		}
	}
	if( !named )
	{
		common->Warning( "func_aas_solid '%s' (entity %d) lists no AAS type in its aas_types key: it blocks nothing", mapEnt->epairs.GetString( "name" ), entityNum );
	}
	return listed;
}
//puncho end - Phase 2C H12

// WP-AD8: 2D CCW convex hull (Andrew's monotone chain) with containment-preserving reduction to <= 16 verts.
static float Cross2D( const idVec2& o, const idVec2& a, const idVec2& b )
{
	return ( a.x - o.x ) * ( b.y - o.y ) - ( a.y - o.y ) * ( b.x - o.x );
}

// Forward declarations for atomic router staging inside WriteAASOutputs.
struct aasStagedRouterSlot_t
{
	idStr				stem;
	idStr				finalListsName;
	idStr				otherListsName;
	aasScopedTmpPath_t	listsTmp;
	aasScopedTmpPath_t	certTmp;
	bool				wantProfile;
	bool				baked;
	bool				didBake;

	aasStagedRouterSlot_t() : wantProfile( false ), baked( false ), didBake( false ) {}
};

static bool AASBuild_StageProfileForFile(
	idAASFileLocal* file,
	const idStr& aasName,
	int profileIndex,
	bool bake,
	bool keepMaps,
	aasStagedRouterSlot_t& outSlot );

uint32 idAASBuild::CacheOrComputeBasePropCRC( const idMapFile* mapFile, const idHashIndex* refHash, const idList<aasMapStaticRef_t>* refs )
{
	if( mapFile == NULL )
	{
		return 0u;
	}
	const idStr mapName = mapFile->GetName();
	const unsigned int geomCRC = mapFile->GetGeometryCRC();
	if( hasCachedBasePropCRC && cachedCRCGeom == geomCRC && cachedCRCMapName.Icmp( mapName ) == 0 )
	{
		return cachedBasePropCRC;
	}
	cachedBasePropCRC = AAS_ComputeStaticPropBaseCRC( mapFile, collisionModelManager, -1, refHash, refs );
	cachedCRCMapName = mapName;
	cachedCRCGeom = geomCRC;
	hasCachedBasePropCRC = true;
	return cachedBasePropCRC;
}

static bool ComputeConvexHull2D( const idList<idVec2>& pts, int maxVerts, idVec2 outHull[BAAS_PROP_MAX_HULL_VERTS], int& outNumVerts )
{
	outNumVerts = 0;
	if( pts.Num() < 3 )
	{
		return false;
	}

	idList<idVec2> sorted;
	sorted.Resize( pts.Num() );
	for( int i = 0; i < pts.Num(); i++ )
	{
		if( !IEEE_FLT_IS_INF_NAN( pts[i].x ) && !IEEE_FLT_IS_INF_NAN( pts[i].y ) )
		{
			sorted.Append( pts[i] );
		}
	}
	if( sorted.Num() < 3 )
	{
		return false;
	}

	std::sort( sorted.Ptr(), sorted.Ptr() + sorted.Num(), []( const idVec2& a, const idVec2& b )
	{
		if( a.x != b.x )
		{
			return a.x < b.x;
		}
		return a.y < b.y;
	} );

	int uniqueCount = 1;
	for( int i = 1; i < sorted.Num(); i++ )
	{
		if( idMath::Fabs( sorted[i].x - sorted[uniqueCount - 1].x ) > 1e-4f ||
				idMath::Fabs( sorted[i].y - sorted[uniqueCount - 1].y ) > 1e-4f )
		{
			sorted[uniqueCount++] = sorted[i];
		}
	}
	sorted.SetNum( uniqueCount );
	if( sorted.Num() < 3 )
	{
		return false;
	}

	idList<idVec2> lower;
	lower.Resize( sorted.Num() );
	for( int i = 0; i < sorted.Num(); i++ )
	{
		while( lower.Num() >= 2 && Cross2D( lower[lower.Num() - 2], lower[lower.Num() - 1], sorted[i] ) <= 1e-4f )
		{
			lower.SetNum( lower.Num() - 1 );
		}
		lower.Append( sorted[i] );
	}

	idList<idVec2> upper;
	upper.Resize( sorted.Num() );
	for( int i = sorted.Num() - 1; i >= 0; i-- )
	{
		while( upper.Num() >= 2 && Cross2D( upper[upper.Num() - 2], upper[upper.Num() - 1], sorted[i] ) <= 1e-4f )
		{
			upper.SetNum( upper.Num() - 1 );
		}
		upper.Append( sorted[i] );
	}

	idList<idVec2> hull;
	hull.Resize( lower.Num() + upper.Num() );
	for( int i = 0; i < lower.Num() - 1; i++ )
	{
		hull.Append( lower[i] );
	}
	for( int i = 0; i < upper.Num() - 1; i++ )
	{
		hull.Append( upper[i] );
	}

	if( hull.Num() < 3 )
	{
		return false;
	}

	const int targetMaxVerts = idMath::ClampInt( 3, ( int )BAAS_PROP_MAX_HULL_VERTS, maxVerts );

	// Prune near-straight jitter corners (turn angle < ~1.7 deg) that cause Plane2DIntersection
	// overshoot spikes and needless vertex-count bloat on rotated boxy meshes.
	for( ;; )
	{
		const int n = hull.Num();
		if( n <= 3 )
		{
			break;
		}
		int worstIdx = -1;
		float worstSin2 = 0.0009f; // (0.03)^2
		for( int i = 0; i < n; i++ )
		{
			const idVec2& vPrev = hull[( i + n - 1 ) % n];
			const idVec2& vCur = hull[i];
			const idVec2& vNext = hull[( i + 1 ) % n];
			const idVec2 ab = vCur - vPrev;
			const idVec2 bc = vNext - vCur;
			const float len2AB = ab.LengthSqr();
			const float len2BC = bc.LengthSqr();
			if( len2AB <= 1e-6f || len2BC <= 1e-6f )
			{
				worstIdx = i;
				break;
			}
			const float dot = ab.x * bc.x + ab.y * bc.y;
			if( dot <= 0.0f )
			{
				continue;
			}
			const float cross = ab.x * bc.y - ab.y * bc.x;
			const float sin2 = ( cross * cross ) / ( len2AB * len2BC );
			if( sin2 < worstSin2 )
			{
				worstSin2 = sin2;
				worstIdx = i;
			}
		}
		if( worstIdx < 0 )
		{
			break;
		}
		hull.RemoveIndex( worstIdx );
	}

	float minX = hull[0].x, maxX = hull[0].x;
	float minY = hull[0].y, maxY = hull[0].y;
	float signedArea2 = 0.0f;
	for( int i = 0; i < hull.Num(); i++ )
	{
		const idVec2& a = hull[i];
		const idVec2& b = hull[( i + 1 ) % hull.Num()];
		if( a.x < minX ) { minX = a.x; }
		if( a.x > maxX ) { maxX = a.x; }
		if( a.y < minY ) { minY = a.y; }
		if( a.y > maxY ) { maxY = a.y; }
		signedArea2 += a.x * b.y - b.x * a.y;
	}
	if( signedArea2 <= 2e-3f )
	{
		return false;
	}
	const float maxSpan = Max( 1.0f, Max( maxX - minX, maxY - minY ) );

	// Containment-preserving reduction: greedily collapse the edge whose removal adds the
	// smallest exterior triangle while strictly containing the original convex hull.
	while( hull.Num() > targetMaxVerts )
	{
		const int n = hull.Num();
		int bestIdx = -1;
		float bestArea = idMath::INFINITUM;
		idVec2 bestPt( 0.0f, 0.0f );

		for( int i = 0; i < n; i++ )
		{
			const idVec2& vPrev = hull[( i + n - 1 ) % n];
			const idVec2& v0 = hull[i];
			const idVec2& v1 = hull[( i + 1 ) % n];
			const idVec2& vNext = hull[( i + 2 ) % n];

			idVec2 d0 = v0 - vPrev;
			idVec2 d1 = vNext - v1;
			if( d0.Normalize() <= 1e-4f || d1.Normalize() <= 1e-4f )
			{
				continue;
			}
			const float denom = d0.x * d1.y - d0.y * d1.x;
			if( denom <= 1e-3f )
			{
				continue;
			}
			const idVec2 delta = v1 - v0;
			const float t = ( delta.x * d1.y - delta.y * d1.x ) / denom;
			const float u = ( delta.x * d0.y - delta.y * d0.x ) / denom;
			if( t <= 0.0f || u >= 0.0f || t > maxSpan * 2.0f || -u > maxSpan * 2.0f )
			{
				continue;
			}
			const idVec2 pStar = v0 + d0 * t;
			const float addedArea = 0.5f * Cross2D( v0, pStar, v1 );
			if( addedArea >= 0.0f && addedArea < bestArea )
			{
				bestArea = addedArea;
				bestIdx = i;
				bestPt = pStar;
			}
		}

		if( bestIdx < 0 )
		{
			break;
		}
		hull[bestIdx] = bestPt;
		hull.RemoveIndex( ( bestIdx + 1 ) % n );
	}

	// Fallback if edge collapse could not reach <= targetMaxVerts cleanly: targetMaxVerts-direction circumscribed polygon.
	if( hull.Num() > targetMaxVerts )
	{
		idVec2 dirs[BAAS_PROP_MAX_HULL_VERTS];
		float dists[BAAS_PROP_MAX_HULL_VERTS];
		for( int k = 0; k < targetMaxVerts; k++ )
		{
			const float ang = ( 2.0f * idMath::PI * ( float )k ) / ( float )targetMaxVerts;
			dirs[k].Set( idMath::Cos( ang ), idMath::Sin( ang ) );
			float maxD = -idMath::INFINITUM;
			for( int i = 0; i < hull.Num(); i++ )
			{
				const float d = hull[i].x * dirs[k].x + hull[i].y * dirs[k].y;
				if( d > maxD )
				{
					maxD = d;
				}
			}
			dists[k] = maxD;
		}
		idList<idVec2> boundPoly;
		boundPoly.Resize( targetMaxVerts );
		for( int k = 0; k < targetMaxVerts; k++ )
		{
			const int kn = ( k + 1 ) % targetMaxVerts;
			const float det = dirs[k].x * dirs[kn].y - dirs[k].y * dirs[kn].x;
			if( idMath::Fabs( det ) > 1e-5f )
			{
				const idVec2 v(
					( dists[k] * dirs[kn].y - dirs[k].y * dists[kn] ) / det,
					( dirs[k].x * dists[kn] - dists[k] * dirs[kn].x ) / det );
				if( boundPoly.Num() == 0 ||
						idMath::Fabs( v.x - boundPoly[boundPoly.Num() - 1].x ) > 1e-3f ||
						idMath::Fabs( v.y - boundPoly[boundPoly.Num() - 1].y ) > 1e-3f )
				{
					boundPoly.Append( v );
				}
			}
		}
		if( boundPoly.Num() > 1 &&
				idMath::Fabs( boundPoly[0].x - boundPoly[boundPoly.Num() - 1].x ) <= 1e-3f &&
				idMath::Fabs( boundPoly[0].y - boundPoly[boundPoly.Num() - 1].y ) <= 1e-3f )
		{
			boundPoly.SetNum( boundPoly.Num() - 1 );
		}
		hull = boundPoly;
	}

	// Ensure final polygon has strict convexity, valid edge lengths (>= 0.14u), and non-collinear corners.
	for( ;; )
	{
		const int n = hull.Num();
		if( n < 3 || n > targetMaxVerts )
		{
			return false;
		}
		int dropIdx = -1;
		for( int i = 0; i < n; i++ )
		{
			const idVec2& a = hull[i];
			const idVec2& b = hull[( i + 1 ) % n];
			const idVec2& c = hull[( i + 2 ) % n];
			const idVec2 ab = b - a;
			const idVec2 bc = c - b;
			const float len2AB = ab.LengthSqr();
			const float len2BC = bc.LengthSqr();
			const float cross = ab.x * bc.y - ab.y * bc.x;
			if( len2AB < 0.025f )
			{
				dropIdx = ( i + 1 ) % n;
				break;
			}
			if( cross <= 0.0f || cross * cross < 0.0009f * len2AB * len2BC )
			{
				dropIdx = ( i + 1 ) % n;
				break;
			}
		}
		if( dropIdx < 0 )
		{
			break;
		}
		if( n <= 3 )
		{
			return false;
		}
		hull.RemoveIndex( dropIdx );
	}

	if( hull.Num() < 3 || hull.Num() > targetMaxVerts || !AAS_IsStrictlyConvexCCWHull2D( hull.Ptr(), hull.Num() ) )
	{
		return false;
	}

	outNumVerts = hull.Num();
	for( int i = 0; i < outNumVerts; i++ )
	{
		outHull[i] = hull[i];
	}
	return true;
}

// WP-AD8: Concave / passable archway walkthrough guard.
// Sweeps an AI corridor box along both local horizontal OBB axes across 3 interior lateral lanes.
static bool IsPropWalkthroughArch(
	idCollisionModelManager* cmMgr,
	cmHandle_t cmHandle,
	const idVec3& origin,
	const idMat3& axis,
	const idBounds& worldBounds,
	const idList<idVec2>& ptsXY,
	const idAASSettings* settings )
{
	if( cmMgr == NULL || settings == NULL || settings->numBoundingBoxes <= 0 || ptsXY.Num() < 3 )
	{
		return false;
	}

	const idBounds& bb = settings->boundingBoxes[0];
	const float stepH = Max( 0.0f, settings->maxStepHeight );
	const float propHeight = worldBounds[1].z - worldBounds[0].z;
	if( propHeight <= stepH + 4.0f )
	{
		return false;
	}

	const float rawH = bb[1].z - bb[0].z;
	const float corridorH = Max( 32.0f, rawH - stepH );
	const float halfX = Max( 1.0f, 0.5f * ( bb[1].x - bb[0].x ) );
	const float halfY = Max( 1.0f, 0.5f * ( bb[1].y - bb[0].y ) );

	idBounds corridorBounds( idVec3( -halfX, -halfY, 0.0f ), idVec3( halfX, halfY, corridorH ) );
	idTraceModel corridorTrm( corridorBounds );

	// Pick local horizontal OBB axes from axis rows with strongest XY projection.
	int bestRow = 0;
	float bestLenSqr = -1.0f;
	for( int r = 0; r < 3; r++ )
	{
		const float lenSqr = axis[r].x * axis[r].x + axis[r].y * axis[r].y;
		if( lenSqr > bestLenSqr )
		{
			bestLenSqr = lenSqr;
			bestRow = r;
		}
	}
	idVec3 horizAxis[2];
	if( bestLenSqr > 1e-6f )
	{
		const float invLen = idMath::InvSqrt( bestLenSqr );
		horizAxis[0].Set( axis[bestRow].x * invLen, axis[bestRow].y * invLen, 0.0f );
		horizAxis[1].Set( -horizAxis[0].y, horizAxis[0].x, 0.0f );
	}
	else
	{
		horizAxis[0].Set( 1.0f, 0.0f, 0.0f );
		horizAxis[1].Set( 0.0f, 1.0f, 0.0f );
	}

	const float baseZHeights[2] =
	{
		worldBounds[0].z + stepH,
		worldBounds[0].z + stepH + Min( 16.0f, Max( 0.0f, propHeight - ( stepH + corridorH ) ) )
	};
	const int numZHeights = ( propHeight > stepH + corridorH + 4.0f ) ? 2 : 1;

	for( int axisIdx = 0; axisIdx < 2; axisIdx++ )
	{
		const idVec3& sweepDir = horizAxis[axisIdx];
		const idVec3& latDir = horizAxis[1 - axisIdx];

		float minS = idMath::INFINITUM, maxS = -idMath::INFINITUM;
		float minL = idMath::INFINITUM, maxL = -idMath::INFINITUM;
		for( int i = 0; i < ptsXY.Num(); i++ )
		{
			const float s = ptsXY[i].x * sweepDir.x + ptsXY[i].y * sweepDir.y;
			const float l = ptsXY[i].x * latDir.x + ptsXY[i].y * latDir.y;
			if( s < minS ) { minS = s; }
			if( s > maxS ) { maxS = s; }
			if( l < minL ) { minL = l; }
			if( l > maxL ) { maxL = l; }
		}

		const float latHalfBox = halfX * idMath::Fabs( latDir.x ) + halfY * idMath::Fabs( latDir.y );
		const float sweepHalfBox = halfX * idMath::Fabs( sweepDir.x ) + halfY * idMath::Fabs( sweepDir.y );
		const float spanL = maxL - minL;
		if( spanL <= 2.0f * latHalfBox + 1.0f )
		{
			continue;
		}

		const float midL = 0.5f * ( minL + maxL );
		const float availHalf = 0.5f * spanL - latHalfBox;
		const float laneOffsets[5] = { 0.0f, -0.33f * availHalf, 0.33f * availHalf, -0.67f * availHalf, 0.67f * availHalf };

		const float startS = minS - sweepHalfBox - 4.0f;
		const float endS = maxS + sweepHalfBox + 4.0f;
		const float totalDist = endS - startS;
		const int numSegs = Max( 1, ( int )idMath::Ceil( totalDist / 3072.0f ) );

		for( int zi = 0; zi < numZHeights; zi++ )
		{
			const float baseZ = baseZHeights[zi];
			for( int lane = 0; lane < 5; lane++ )
			{
				const float latPos = midL + laneOffsets[lane];
				const idVec3 laneStart( sweepDir.x * startS + latDir.x * latPos, sweepDir.y * startS + latDir.y * latPos, baseZ );
				const idVec3 laneEnd( sweepDir.x * endS + latDir.x * latPos, sweepDir.y * endS + latDir.y * latPos, baseZ );

				bool clear = true;
				for( int seg = 0; seg < numSegs; seg++ )
				{
					const float f0 = ( float )seg / ( float )numSegs;
					const float f1 = ( float )( seg + 1 ) / ( float )numSegs;
					const idVec3 segStart = laneStart + ( laneEnd - laneStart ) * f0;
					const idVec3 segEnd = laneStart + ( laneEnd - laneStart ) * f1;
					trace_t tr;
					cmMgr->Translation( &tr, segStart, segEnd, &corridorTrm, mat3_identity, CONTENTS_SOLID, cmHandle, origin, axis );
					if( tr.fraction < 1.0f )
					{
						clear = false;
						break;
					}
				}
				if( clear )
				{
					return true;
				}
			}
		}
	}

	return false;
}

static idBrush* CreatePropPrismBrush(
	const idVec2* hullVerts,
	int numHullVerts,
	const idBounds& worldBounds,
	int entityIdx )
{
	float zMin = worldBounds[0].z;
	float zMax = worldBounds[1].z;
	if( zMax - zMin < 0.5f )
	{
		const float midZ = 0.5f * ( zMin + zMax );
		zMin = midZ - 0.25f;
		zMax = midZ + 0.25f;
	}

	if( hullVerts != NULL && numHullVerts >= 3 && numHullVerts <= ( int )BAAS_PROP_MAX_HULL_VERTS )
	{
		idList<idBrushSide*> sideList;
		sideList.Resize( numHullVerts + 2 );

		idPlane topPlane( idVec3( 0.0f, 0.0f, 1.0f ), zMax );
		topPlane.FixDegeneracies( DEGENERATE_DIST_EPSILON );
		sideList.Append( new idBrushSide( topPlane, -1 ) );

		idPlane botPlane( idVec3( 0.0f, 0.0f, -1.0f ), -zMin );
		botPlane.FixDegeneracies( DEGENERATE_DIST_EPSILON );
		sideList.Append( new idBrushSide( botPlane, -1 ) );

		for( int i = 0; i < numHullVerts; i++ )
		{
			const idVec2& v0 = hullVerts[i];
			const idVec2& v1 = hullVerts[( i + 1 ) % numHullVerts];
			idVec3 normal( v1.y - v0.y, -( v1.x - v0.x ), 0.0f );
			if( normal.Normalize() < 1e-4f )
			{
				continue;
			}
			idPlane sidePlane;
			sidePlane.SetNormal( normal );
			sidePlane.FitThroughPoint( idVec3( v0.x, v0.y, zMin ) );
			sidePlane.FixDegeneracies( DEGENERATE_DIST_EPSILON );
			sideList.Append( new idBrushSide( sidePlane, -1 ) );
		}

		if( sideList.Num() >= 5 )
		{
			idBrush* brush = new idBrush();
			brush->SetContents( AREACONTENTS_SOLID );
			if( brush->FromSides( sideList ) )
			{
				brush->SetEntityNum( entityIdx );
				brush->SetPrimitiveNum( -1 );
				return brush;
			}
			delete brush;
		}
		else
		{
			for( int i = 0; i < sideList.Num(); i++ )
			{
				delete sideList[i];
			}
		}
	}

	// Fallback to world AABB box brush if prism winding was degenerate.
	idBounds box = worldBounds;
	for( int a = 0; a < 3; a++ )
	{
		if( box[1][a] - box[0][a] < 0.5f )
		{
			const float mid = 0.5f * ( box[0][a] + box[1][a] );
			box[0][a] = mid - 0.25f;
			box[1][a] = mid + 0.25f;
		}
	}
	idBrush* boxBrush = new idBrush();
	boxBrush->SetContents( AREACONTENTS_SOLID );
	if( boxBrush->FromBounds( box ) )
	{
		boxBrush->SetEntityNum( entityIdx );
		boxBrush->SetPrimitiveNum( -1 );
		return boxBrush;
	}
	delete boxBrush;
	return NULL;
}

/*
============
idAASBuild::CollectModelProps

WP-AD8: Two-tier static model prop bake.
- Tier 1 (>= aas_propBakeMinRadius, aas_solid, or ai_obstacle_tier "aas"): carved into AAS BSP as convex prism brushes.
- Tier 2 (< aas_propBakeMinRadius): stored in pendingProps for .baas 'PROP' section emission.
Passable concave archways/frames are filtered from both tiers unless aas_solid or aas_obstacle is set.
============
*/
void idAASBuild::CollectModelProps( const idMapFile* mapFile, idBrushList* brushList, const idHashIndex* prebuiltRefHash, const idList<aasMapStaticRef_t>* prebuiltRefs )
{
	pendingProps.Clear();
	if( mapFile == NULL || mapFile->GetNumEntities() <= 1 || collisionModelManager == NULL || aasSettings == NULL )
	{
		return;
	}

	const bool mapHasRows = mapFile->GetEntity( 0 )->epairs.GetBool( "staticPropRows" );
	idHashIndex localRefHash;
	idList<aasMapStaticRef_t> localRefs;
	if( mapHasRows && ( prebuiltRefHash == NULL || prebuiltRefs == NULL ) )
	{
		AAS_BuildMapStaticRefs( mapFile, localRefHash, localRefs );
		prebuiltRefHash = &localRefHash;
		prebuiltRefs = &localRefs;
	}

	const float minBakeRadius = aas_propBakeMinRadius.GetFloat();
	const idDict* funcStaticDef = FindEntityDefDict( "func_static", false );
	const idDict* miscModelDef = FindEntityDefDict( "misc_model", false );

	int bakedPropBrushes = 0;
	int skippedArchProps = 0;
	idStr reason;
	idList<idVec2> ptsXY;

	for( int e = 1; e < mapFile->GetNumEntities(); e++ )
	{
		const idMapEntity* mapEnt = mapFile->GetEntity( e );
		const idDict& args = mapEnt->epairs;
		if( !AAS_IsMapEntityMeshProp( mapEnt, args ) )
		{
			continue;
		}

		const bool isAASSolid = args.GetBool( "aas_solid" );
		if( !isAASSolid && !mapHasRows )
		{
			continue;
		}

		const char* classname = args.GetString( "classname" );
		if( !isAASSolid )
		{
			const idDict* entityDefDict = ( idStr::Icmp( classname, "func_static" ) == 0 ) ? funcStaticDef : miscModelDef;
			if( !AAS_MapStaticPropRowEligible( mapFile, e, *prebuiltRefHash, *prebuiltRefs, entityDefDict, reason ) )
			{
				continue;
			}
		}

		idStr aasTypesStr = args.GetString( "aas_types" );
		aasTypesStr.StripTrailingWhitespace();
		while( aasTypesStr.Length() > 0 && ( unsigned char )aasTypesStr[0] <= ' ' )
		{
			aasTypesStr.StripLeading( aasTypesStr[0] );
		}
		if( !aasTypesStr.IsEmpty() )
		{
			if( !AASSolidListsType( mapEnt, mapEnt->GetFileNumber(), aasSettings->fileExtension ) )
			{
				continue;
			}
		}

		const char* modelName = args.GetString( "model" );
		if( modelName[0] == '\0' )
		{
			continue;
		}

		// WP-CQ6 §4.5 documented exception: staticPropRows / aas_solid loads prop collision models.
		cmHandle_t cmHandle = -1;
		if( !collisionModelManager->LoadModel( modelName, false, cmHandle ) )
		{
			continue;
		}

		int contents = 0;
		if( !collisionModelManager->GetModelContents( cmHandle, contents ) )
		{
			continue;
		}
		if( ( contents & CONTENTS_SOLID ) == 0 && !( isAASSolid && ( contents & ( CONTENTS_AAS_SOLID | CONTENTS_MONSTERCLIP ) ) != 0 ) )
		{
			continue;
		}

		const int numVerts = collisionModelManager->GetModelNumVertices( cmHandle );
		if( numVerts <= 0 )
		{
			continue;
		}

		idVec3 origin;
		idMat3 axis;
		idVec3 scaleVec;
		bool hasNonUnitScale = false;
		bool hasNonOrthonormalRot = false;
		AAS_ExtractMapEntityTransform( args, origin, axis, hasNonUnitScale, hasNonOrthonormalRot, scaleVec );

		idBounds worldBounds;
		worldBounds.Clear();
		ptsXY.SetNum( 0 );
		ptsXY.Resize( numVerts );
		for( int v = 0; v < numVerts; v++ )
		{
			idVec3 lv;
			if( !collisionModelManager->GetModelVertex( cmHandle, v, lv ) )
			{
				continue;
			}
			const idVec3 scaled( lv.x * scaleVec.x, lv.y * scaleVec.y, lv.z * scaleVec.z );
			const idVec3 wv = origin + scaled * axis;
			if( IEEE_FLT_IS_INF_NAN( wv.x ) || IEEE_FLT_IS_INF_NAN( wv.y ) || IEEE_FLT_IS_INF_NAN( wv.z ) )
			{
				continue;
			}
			worldBounds.AddPoint( wv );
			ptsXY.Append( idVec2( wv.x, wv.y ) );
		}
		if( ptsXY.Num() < 3 || worldBounds.IsCleared() )
		{
			continue;
		}

		const bool forceObstacle = args.GetBool( "aas_obstacle" );
		const char* obstacleTier = args.GetString( "ai_obstacle_tier" );

		// Concave / passable arch guard applies to both tiers unless explicitly forced solid/obstacle.
		if( !isAASSolid && !forceObstacle && !hasNonUnitScale && !hasNonOrthonormalRot )
		{
			if( IsPropWalkthroughArch( collisionModelManager, cmHandle, origin, axis, worldBounds, ptsXY, aasSettings ) )
			{
				skippedArchProps++;
				continue;
			}
		}

		const float dx = worldBounds[1].x - worldBounds[0].x;
		const float dy = worldBounds[1].y - worldBounds[0].y;
		const float propHeight = worldBounds[1].z - worldBounds[0].z;
		float radius = 0.5f * idMath::Sqrt( dx * dx + dy * dy );
		idBounds localBounds;
		if( idMath::Fabs( axis[2].z ) > 0.9f && !hasNonOrthonormalRot &&
				collisionModelManager->GetModelBounds( cmHandle, localBounds ) && !localBounds.IsCleared() )
		{
			const float ldx = ( localBounds[1].x - localBounds[0].x ) * scaleVec.x;
			const float ldy = ( localBounds[1].y - localBounds[0].y ) * scaleVec.y;
			radius = 0.5f * idMath::Sqrt( ldx * ldx + ldy * ldy );
		}

		if( !isAASSolid && idStr::Icmp( obstacleTier, "ignore" ) == 0 )
		{
			continue;
		}

		const bool isCrowdTier = ( idStr::Icmp( obstacleTier, "crowd" ) == 0 );
		const bool isAASTier = ( idStr::Icmp( obstacleTier, "aas" ) == 0 );
		const bool tier1Structural = isAASSolid || isAASTier || ( !isCrowdTier && radius >= minBakeRadius );

		idVec2 hullVerts[BAAS_PROP_MAX_HULL_VERTS];
		int numHullVerts = 0;
		const int hullCap = tier1Structural ? ( int )BAAS_PROP_MAX_HULL_VERTS : 11;
		const bool hullOk = ComputeConvexHull2D( ptsXY, hullCap, hullVerts, numHullVerts );

		if( tier1Structural )
		{
			if( brushList != NULL )
			{
				idBrush* propBrush = CreatePropPrismBrush( hullOk ? hullVerts : NULL, numHullVerts, worldBounds, e );
				if( propBrush != NULL )
				{
					brushList->AddToTail( propBrush );
					bakedPropBrushes++;
				}
			}
		}
		else
		{
			if( !forceObstacle && !isCrowdTier && ( propHeight <= aasSettings->maxStepHeight || Max( dx, dy ) > 512.0f ) )
			{
				continue;
			}
			aasBuildPendingProp_t& pending = pendingProps.Alloc();
			pending.mapEntityIndex = ( int32 )e;
			pending.minZ = worldBounds[0].z;
			pending.maxZ = worldBounds[1].z;
			pending.flags = ( uint16 )( BAAS_PROP_FLAG_SOLID | ( ( forceObstacle || isCrowdTier ) ? BAAS_PROP_FLAG_FORCE_OBSTACLE : 0u ) );

			if( hullOk )
			{
				pending.numHullVerts = numHullVerts;
				idVec2 bMin( worldBounds[0].x, worldBounds[0].y );
				idVec2 bMax( worldBounds[1].x, worldBounds[1].y );
				for( int h = 0; h < numHullVerts; h++ )
				{
					pending.hullVerts[h] = hullVerts[h];
					if( hullVerts[h].x < bMin.x ) { bMin.x = hullVerts[h].x; }
					if( hullVerts[h].y < bMin.y ) { bMin.y = hullVerts[h].y; }
					if( hullVerts[h].x > bMax.x ) { bMax.x = hullVerts[h].x; }
					if( hullVerts[h].y > bMax.y ) { bMax.y = hullVerts[h].y; }
				}
				pending.boundsMin = bMin;
				pending.boundsMax = bMax;
			}
			else
			{
				float x0 = worldBounds[0].x;
				float x1 = worldBounds[1].x;
				float y0 = worldBounds[0].y;
				float y1 = worldBounds[1].y;
				if( x1 - x0 < 0.5f )
				{
					const float mx = 0.5f * ( x0 + x1 );
					x0 = mx - 0.25f;
					x1 = mx + 0.25f;
				}
				if( y1 - y0 < 0.5f )
				{
					const float my = 0.5f * ( y0 + y1 );
					y0 = my - 0.25f;
					y1 = my + 0.25f;
				}
				pending.boundsMin.Set( x0, y0 );
				pending.boundsMax.Set( x1, y1 );
				pending.numHullVerts = 4;
				pending.hullVerts[0].Set( x0, y0 );
				pending.hullVerts[1].Set( x1, y0 );
				pending.hullVerts[2].Set( x1, y1 );
				pending.hullVerts[3].Set( x0, y1 );
			}
		}
	}

	if( brushList != NULL && ( bakedPropBrushes > 0 || pendingProps.Num() > 0 || skippedArchProps > 0 ) )
	{
		common->Printf( "%6d structural prop brushes, %d runtime PROP footprints (%d passable arches skipped) for %s\n",
						bakedPropBrushes, pendingProps.Num(), skippedArchProps, aasSettings->fileExtension.c_str() );
	}
}

/*
============
idAASBuild::PopulatePropSection

WP-AD8: Computes propBakeCRC and builds the area-indexed 'PROP' CSR on file.
============
*/
void idAASBuild::PopulatePropSection( const idMapFile* mapFile, const idHashIndex* refHash, const idList<aasMapStaticRef_t>* refs, bool isReachRebuild, bool prevLoadedBinary, uint32 prevPropBakeCRC )
{
	if( file == NULL || aasSettings == NULL )
	{
		return;
	}

	const uint32 basePropCRC = CacheOrComputeBasePropCRC( mapFile, refHash, refs );
	const uint32 computedCRC = AAS_FinalizeStaticPropBakeCRC( basePropCRC, aasSettings->fileExtension.c_str() );
	uint32 storedCRC = computedCRC;
	if( isReachRebuild )
	{
		if( !prevLoadedBinary )
		{
			storedCRC = 0u;
			if( computedCRC != 0u )
			{
				common->Warning( "aas %s: runReach skipped from text AAS; structural prop carves unverified (propBakeCRC kept 0; run runAAS)", aasSettings->fileExtension.c_str() );
			}
		}
		else if( prevPropBakeCRC != computedCRC )
		{
			storedCRC = prevPropBakeCRC;
			common->Warning( "aas %s: static-prop structural carves are stale (previous propBakeCRC=0x%08x preserved vs map=0x%08x; run runAAS)",
							 aasSettings->fileExtension.c_str(), prevPropBakeCRC, computedCRC );
		}
	}
	file->SetPropBakeCRC( storedCRC );

	const int numProps = pendingProps.Num();
	const int numAreas = file->GetNumAreas();
	if( numProps == 0 || numAreas <= 1 || aasSettings->numBoundingBoxes <= 0 )
	{
		idList<baasPropRecord_t, TAG_AAS> emptyRecords;
		idList<idVec2, TAG_AAS> emptyVerts;
		idList<uint32, TAG_AAS> emptyOffsets;
		idList<uint32, TAG_AAS> emptyIds;
		file->SetPropSectionData( emptyRecords, emptyVerts, emptyOffsets, emptyIds );
		return;
	}

	const idBounds& bb = aasSettings->boundingBoxes[0];

	idList<baasPropRecord_t, TAG_AAS> records;
	idList<idVec2, TAG_AAS> hullVerts;
	records.SetNum( numProps );

	idList<uint32, TAG_AAS> areaCount;
	areaCount.SetNum( numAreas );
	memset( areaCount.Ptr(), 0, ( size_t )numAreas * sizeof( uint32 ) );

	struct areaPropPair_t
	{
		int		areaNum;
		uint32	propId;
	};
	idList<areaPropPair_t, TAG_AAS> pairs;
	idList<int> areasTmp;

	for( int pIdx = 0; pIdx < numProps; pIdx++ )
	{
		const aasBuildPendingProp_t& src = pendingProps[pIdx];
		baasPropRecord_t& rec = records[pIdx];
		rec.mapEntityIndex = src.mapEntityIndex;
		rec.boundsMin = src.boundsMin;
		rec.boundsMax = src.boundsMax;
		rec.minZ = src.minZ;
		rec.maxZ = src.maxZ;
		rec.firstHullVert = ( uint32 )hullVerts.Num();
		rec.numHullVerts = ( uint16 )src.numHullVerts;
		rec.flags = src.flags;
		rec.reserved = 0u;

		for( int h = 0; h < src.numHullVerts; h++ )
		{
			hullVerts.Append( src.hullVerts[h] );
		}

		// Expand prop world AABB by Minkowski negation of AI bounding box (-bb[1], -bb[0]) + CM_BOX_EPSILON.
		idBounds expBounds;
		expBounds[0].Set( src.boundsMin.x - bb[1].x - CM_BOX_EPSILON, src.boundsMin.y - bb[1].y - CM_BOX_EPSILON, src.minZ - bb[1].z );
		expBounds[1].Set( src.boundsMax.x - bb[0].x + CM_BOX_EPSILON, src.boundsMax.y - bb[0].y + CM_BOX_EPSILON, src.maxZ - bb[0].z );

		areasTmp.SetNum( 0 );
		file->GetBoundsAreas_r( 1, expBounds, areasTmp );

		int validCount = 0;
		for( int k = 0; k < areasTmp.Num(); k++ )
		{
			const int a = areasTmp[k];
			if( a >= 1 && a < numAreas )
			{
				areasTmp[validCount++] = a;
			}
		}
		areasTmp.SetNum( validCount );
		if( areasTmp.Num() > 1 )
		{
			std::sort( areasTmp.Ptr(), areasTmp.Ptr() + areasTmp.Num() );
			int uniqueCount = 1;
			for( int k = 1; k < areasTmp.Num(); k++ )
			{
				if( areasTmp[k] != areasTmp[uniqueCount - 1] )
				{
					areasTmp[uniqueCount++] = areasTmp[k];
				}
			}
			areasTmp.SetNum( uniqueCount );
		}

		for( int k = 0; k < areasTmp.Num(); k++ )
		{
			const int a = areasTmp[k];
			areaCount[a]++;
			areaPropPair_t pair = { a, ( uint32 )pIdx };
			pairs.Append( pair );
		}
	}

	idList<uint32, TAG_AAS> areaPropOffset;
	areaPropOffset.SetNum( numAreas + 1 );
	uint32 running = 0u;
	for( int a = 0; a < numAreas; a++ )
	{
		areaPropOffset[a] = running;
		running += areaCount[a];
	}
	areaPropOffset[numAreas] = running;

	idList<uint32, TAG_AAS> areaPropIds;
	areaPropIds.SetNum( ( int )running );
	idList<uint32, TAG_AAS> cursor;
	cursor.SetNum( numAreas );
	for( int a = 0; a < numAreas; a++ )
	{
		cursor[a] = areaPropOffset[a];
	}
	for( int k = 0; k < pairs.Num(); k++ )
	{
		const int a = pairs[k].areaNum;
		const uint32 dst = cursor[a]++;
		areaPropIds[( int )dst] = pairs[k].propId;
	}

	file->SetPropSectionData( records, hullVerts, areaPropOffset, areaPropIds );
}

/*
============
idAASBuild::AddBrushesForMapFile
============
*/
idBrushList idAASBuild::AddBrushesForMapFile( const idMapFile* mapFile, idBrushList brushList, const idHashIndex* refHash, const idList<aasMapStaticRef_t>* refs )
{
	int i;
	int aasSolidBrushes = 0;	//puncho - Phase 2C H12

	common->Printf( "[Brush Load]\n" );

	aasScopedShareChunkCache_t shareCacheGuard;	// WP-SL6 (C-16): build each chunk brush once, free on exit
	brushMapFile = mapFile;	//puncho - Phase 2C H3
	brushList = AddBrushesForMapEntity( mapFile->GetEntity( 0 ), 0, brushList );

	for( i = 1; i < mapFile->GetNumEntities(); i++ )
	{
		const char* classname = mapFile->GetEntity( i )->epairs.GetString( "classname" );

		if( idStr::Icmp( classname, "func_aas_obstacle" ) == 0 || idStr::Icmp( classname, "func_emissive" ) == 0 )
		{
			brushList = AddBrushesForMapEntity( mapFile->GetEntity( i ), i, brushList );
		}
		//puncho start - Phase 2C H12: a func_aas_solid is read for the types its aas_types key lists and for no other, so a
		// type it does not list is compiled as without it (only the map's geometry CRC, in every type's file, holds its brushes)
		else if( idStr::Icmp( classname, "func_aas_solid" ) == 0 && AASSolidListsType( mapFile->GetEntity( i ), mapFile->GetEntity( i )->GetFileNumber(), aasSettings->fileExtension ) )	//puncho - Phase 2C H3 (F4): the editor's entity number
		{
			const int before = brushList.Num();
			forceSolidContents = true;
			brushList = AddBrushesForMapEntity( mapFile->GetEntity( i ), i, brushList );
			forceSolidContents = false;
			aasSolidBrushes += brushList.Num() - before;
		}
		//puncho end - Phase 2C H12
	}

	// WP-AD8: Two-tier static model prop bake (>= aas_propBakeMinRadius -> BSP brush, < radius -> PROP section).
	CollectModelProps( mapFile, &brushList, refHash, refs );

	common->Printf( "%6d brushes\n", brushList.Num() );
	brushMapFile = NULL;	//puncho - Phase 2C H3
	//puncho - Phase 2C H12: only in the compile of a type a func_aas_solid lists
	if( aasSolidBrushes > 0 )
	{
		common->Printf( "%6d func_aas_solid brushes for %s\n", aasSolidBrushes, aasSettings->fileExtension.c_str() );
	}

	return brushList;
}

/*
============
idAASBuild::CheckForEntities
============
*/
//puncho - P2b.3.8: explicit type selection enables generic flood seeds.
bool idAASBuild::CheckForEntities( const idMapFile* mapFile, idStrList& entityClassNames, bool useSeeds ) const
{
	int		i;
	idStr	classname;

	com_editors |= EDITOR_AAS;

	for( i = 0; i < mapFile->GetNumEntities(); i++ )
	{
		if( !mapFile->GetEntity( i )->epairs.GetString( "classname", "", classname ) )
		{
			continue;
		}

		if( ( useSeeds && classname.Icmp( "aas_seed" ) == 0 ) || aasSettings->ValidEntity( classname ) )
		{
			entityClassNames.AddUnique( classname );
		}
	}

	com_editors &= ~EDITOR_AAS;

	return ( entityClassNames.Num() != 0 );
}

/*
============
MergeAllowed
============
*/
bool MergeAllowed( idBrush* b1, idBrush* b2 )
{
	return ( b1->GetContents() == b2->GetContents() && !( ( b1->GetFlags() | b2->GetFlags() ) & BFL_PATCH ) );
}

/*
============
ExpandedChopAllowed
============
*/
bool ExpandedChopAllowed( idBrush* b1, idBrush* b2 )
{
	return ( b1->GetContents() == b2->GetContents() );
}

/*
============
ExpandedMergeAllowed
============
*/
bool ExpandedMergeAllowed( idBrush* b1, idBrush* b2 )
{
	return ( b1->GetContents() == b2->GetContents() );
}

/*
============
idAASBuild::ChangeMultipleBoundingBoxContents
============
*/
void idAASBuild::ChangeMultipleBoundingBoxContents_r( idBrushBSPNode* node, int mask )
{
	while( node )
	{
		if( !( node->GetContents() & mask ) )
		{
			node->SetContents( node->GetContents() & ~AREACONTENTS_SOLID );
		}
		ChangeMultipleBoundingBoxContents_r( node->GetChild( 0 ), mask );
		node = node->GetChild( 1 );
	}
}

/*
============
idAASBuild::Build
============
*/
//puncho - P2b.3.8: useSeeds; TC1: the result
aasBuildResult_t idAASBuild::Build( const idStr& fileName, const idAASSettings* settings, bool useSeeds )
{
	int i, bit, mask, startTime;
	idMapFile* mapFile;
	idBrushList brushList;
	idList<idBrushList*> expandedBrushes;
	idBrush* b;
	idBrushBSP bsp;
	idStr name;
	idAASReach reach;
	idAASCluster cluster;
	idStrList entityClassNames;

	startTime = Sys_Milliseconds();
	//puncho - TC0: stages accumulate across all selected AAS types.
	const bool phaseTimes = dmap_phaseTimes.GetBool();
	int phaseStart = phaseTimes ? Sys_Milliseconds() : 0;

	Shutdown();

	aasSettings = settings;
	//puncho - Phase 2C H3: the cut sources are recorded while the compiler writes the overlay ( FreeCutSources frees them )
	aasCutSources = aas_visFile.GetBool() ? new idAASCutSources() : NULL;

	name = fileName;
	name.SetFileExtension( "map" );

	mapFile = new idMapFile;
	//puncho start - Phase 2C 2C-2 (WP2.6, TC7): the AAS reads worldspawn's brushes, so it folds as dmap did
	terrainFoldSettings_t terrainSettings;
	terrainSettings.materialTest = CM_TerrainMaterialTest;
	terrainSettings.selfTest = false;
	terrainSettings.numWorkers = dmap_terrainWorkers.GetInteger();
	mapFile->SetFoldTerrain( true, &terrainSettings );
	//puncho end
	mapFile->SetExpandShare( true );	// WP-SL6: expand sharelocked placements into worldspawn brushes
	if( !mapFile->Parse( name ) )
	{
		delete mapFile;
		common->Error( "Couldn't load map file: '%s'", name.c_str() );
		return AAS_BUILD_SKIPPED;
	}
	if( mapFile->HasShareErrors() )
	{
		const idStrList& errs = mapFile->GetShareErrors();
		for( int e = 0; e < errs.Num(); e++ )
		{
			common->Warning( "AAS share error: %s", errs[e].c_str() );
		}
		delete mapFile;
		return AAS_BUILD_REFUSED;
	}
	Dmap_TerrainReport( mapFile, false );	//puncho - Phase 2C 2C-2 (WP2.6)

	//puncho - TC0
	if( phaseTimes )
	{
		const int now = Sys_Milliseconds();
		DmapPhaseAdd( DP_AAS_LOAD, now - phaseStart );
		phaseStart = now;
	}

	// check if this map has any entities that use this AAS file
	if( !CheckForEntities( mapFile, entityClassNames, useSeeds ) )
	{
//puncho start - P2b.3.8
		if( useSeeds )
		{
			common->Warning( "aas %s: no using entities or seeds; 0 areas", settings->fileExtension.c_str() );
			// The loader starts at node 1; an empty AAS file is not loadable.
			name.SetFileExtension( aasSettings->fileExtension );
			fileSystem->RemoveFile( name );
			RemoveRouterFiles( name );	//puncho - R2 router: what was made from the removed file goes with it
			common->Printf( "aas %s: areas 0\n", settings->fileExtension.c_str() );
		}
//puncho end - P2b.3.8
		delete mapFile;
		common->Printf( "no entities in map that use %s\n", settings->fileExtension.c_str() );
		return AAS_BUILD_UNUSED;	//puncho - R2 router: nothing was written (with seeds: the file was removed)
	}

	name.SetFileExtension( aasSettings->fileExtension );
	common->DmapPacifierFilename( name, "Compiling AAS" );
	name.SetFileExtension( "map" );

	// WP-AD8: Build map static prop refs once per compile when staticPropRows is enabled.
	idHashIndex buildRefHash;
	idList<aasMapStaticRef_t> buildRefs;
	const bool wantStaticRefs = ( mapFile->GetNumEntities() > 0 && mapFile->GetEntity( 0 )->epairs.GetBool( "staticPropRows" ) );
	if( wantStaticRefs )
	{
		AAS_BuildMapStaticRefs( mapFile, buildRefHash, buildRefs );
	}
	const idHashIndex* refHashPtr = wantStaticRefs ? &buildRefHash : NULL;
	const idList<aasMapStaticRef_t>* refsPtr = wantStaticRefs ? &buildRefs : NULL;

	// load map file brushes
	brushList = AddBrushesForMapFile( mapFile, brushList, refHashPtr, refsPtr );

	// if empty map
	if( brushList.Num() == 0 )
	{
		delete mapFile;
		common->Error( "%s is empty", name.c_str() );
		return AAS_BUILD_SKIPPED;
	}

	// merge as many brushes as possible before expansion
	brushList.Merge( MergeAllowed );

	// if there is a .proc file newer than the .map file
	if( LoadProcBSP( fileName, mapFile->GetFileTime() ) )
	{
		ClipBrushSidesWithProcBSP( brushList );
		DeleteProcBSP();
	}

	//puncho - TC0
	if( phaseTimes )
	{
		const int now = Sys_Milliseconds();
		DmapPhaseAdd( DP_AAS_BRUSHES, now - phaseStart );
		phaseStart = now;
	}

	// make copies of the brush list
	expandedBrushes.Append( &brushList );
	for( i = 1; i < aasSettings->numBoundingBoxes; i++ )
	{
		expandedBrushes.Append( brushList.Copy() );
	}

	// expand brushes for the axial bounding boxes
	mask = AREACONTENTS_SOLID;
	for( i = 0; i < expandedBrushes.Num(); i++ )
	{
		for( b = expandedBrushes[i]->Head(); b; b = b->Next() )
		{
			b->ExpandForAxialBox( aasSettings->boundingBoxes[i] );
			bit = 1 << ( i + AREACONTENTS_BBOX_BIT );
			mask |= bit;
			b->SetContents( b->GetContents() | bit );
		}
	}

	// move all brushes back into the original list
	for( i = 1; i < aasSettings->numBoundingBoxes; i++ )
	{
		brushList.AddToTail( *expandedBrushes[i] );
		delete expandedBrushes[i];
	}

	if( aasSettings->writeBrushMap )
	{
		bsp.WriteBrushMap( fileName, "_" + aasSettings->fileExtension, AREACONTENTS_SOLID );
	}

	//puncho - TC0
	if( phaseTimes )
	{
		const int now = Sys_Milliseconds();
		DmapPhaseAdd( DP_AAS_EXPAND, now - phaseStart );
		phaseStart = now;
	}

	// build BSP tree from brushes
	bsp.Build( brushList, AREACONTENTS_SOLID, ExpandedChopAllowed, ExpandedMergeAllowed );

	// only solid nodes with all bits set for all bounding boxes need to stay solid
	ChangeMultipleBoundingBoxContents_r( bsp.GetRootNode(), mask );

	// portalize the bsp tree
	bsp.Portalize();

	// remove subspaces not reachable by entities
	if( !bsp.RemoveOutside( mapFile, AREACONTENTS_SOLID, entityClassNames ) )
	{
		bsp.LeakFile( name );
		//puncho start - Phase 2C H12 fix1: as P5 fix F2's rule (below), the file of an earlier compile goes with what was
		// made from it (router lists, overlay): a func_aas_solid can enclose every entity of a type it lists by a key edit
		// alone, which leaves the geometry CRC, and so the old file's match, as it was
		idStr aasName = name;
		aasName.SetFileExtension( aasSettings->fileExtension );
		fileSystem->RemoveFile( aasName );
		RemoveRouterFiles( aasName );
		common->Warning( "aas %s: not compiled, no entity that uses it is inside the map, or it leaks (a func_aas_solid that lists %s may enclose them all); %s, its overlay and router lists removed", aasSettings->fileExtension.c_str(), aasSettings->fileExtension.c_str(), aasName.c_str() );
		//puncho end - Phase 2C H12 fix1
		delete mapFile;
		common->Printf( "%s has no outside", name.c_str() );
		return AAS_BUILD_SKIPPED;
	}

	//puncho - TC0
	if( phaseTimes )
	{
		const int now = Sys_Milliseconds();
		DmapPhaseAdd( DP_AAS_BSP, now - phaseStart );
		phaseStart = now;
	}

	// gravitational subdivision
	GravitationalSubdivision( bsp );

	// merge portals where possible
	bsp.MergePortals( AREACONTENTS_SOLID );

	// melt portal windings
	bsp.MeltPortals( AREACONTENTS_SOLID );

	if( aasSettings->writeBrushMap )
	{
		WriteLedgeMap( fileName, "_" + aasSettings->fileExtension + "_ledge" );
	}

	// ledge subdivisions
	LedgeSubdivision( bsp );

	// merge leaf nodes
	MergeLeafNodes( bsp );

	//puncho - Phase 2C 2C-6 WP6.4: cut the air leaf nodes with more distinct neighbours than a fly type may reach
	// (aas_airSplit; 0, or no such leaf node, leaves the tree as it is)
	AirSplit( bsp );

	// merge portals where possible
	bsp.MergePortals( AREACONTENTS_SOLID );

	// melt portal windings
	bsp.MeltPortals( AREACONTENTS_SOLID );

	//puncho - TC0
	if( phaseTimes )
	{
		const int now = Sys_Milliseconds();
		DmapPhaseAdd( DP_AAS_SUBDIVIDE, now - phaseStart );
		phaseStart = now;
	}

	// store the file from the bsp tree
	StoreFile( bsp );
	file->settings = *aasSettings;
	CaptureCutSources();	//puncho - Phase 2C H3: before Optimize drops the walls' edges

	//puncho - TC0
	if( phaseTimes )
	{
		const int now = Sys_Milliseconds();
		DmapPhaseAdd( DP_AAS_STORE, now - phaseStart );
		phaseStart = now;
	}

	// calculate reachability
	//puncho start - Phase 2C P5 fix F2: a type the game would refuse at load is not written, and the file of an
	// earlier compile goes with what was made from it (it may be the refused one, and it is not this map's any more)
	if( !reach.Build( mapFile, file ) )
	{
		name.SetFileExtension( aasSettings->fileExtension );
		fileSystem->RemoveFile( name );
		RemoveRouterFiles( name );
		common->Printf( "aas %s refused: %s not written\n", aasSettings->fileExtension.c_str(), name.c_str() );
		file->FlattenReachabilities();
		WriteVisOverlay( name, mapFile, reach, true );	//puncho - Phase 2C K5.4: the overlay still says where
		delete mapFile;
		return AAS_BUILD_REFUSED;
	}
	//puncho end - Phase 2C P5 fix F2

	//puncho - TC0
	if( phaseTimes )
	{
		const int now = Sys_Milliseconds();
		DmapPhaseAdd( DP_AAS_REACH, now - phaseStart );
		phaseStart = now;
	}

	// build clusters
	cluster.Build( file );

	//puncho - TC0
	if( phaseTimes )
	{
		const int now = Sys_Milliseconds();
		DmapPhaseAdd( DP_AAS_CLUSTER, now - phaseStart );
		phaseStart = now;
	}

	// optimize the file
	if( !aasSettings->noOptimize )
	{
		file->Optimize();
	}
	file->FlattenReachabilities();

	//puncho - TC0
	if( phaseTimes )
	{
		const int now = Sys_Milliseconds();
		DmapPhaseAdd( DP_AAS_OPTIMIZE, now - phaseStart );
		phaseStart = now;
	}

	//puncho start - Phase 2C AAS-merge A: a file whose node tree is deeper than MAX_AAS_TREE_DEPTH loads with a warning
	// (idAASFileLocal::Load), and the game's trace, a stack of that depth (idAASFileLocal::Trace), then stops the game
	// with an error; larger cells with bevel-last deepen the tree. As P5 fix F2, such a type is not written, and the file
	// of an earlier compile goes with what was made from it.
	const int treeDepth = file->GetNumNodes() > 1 ? file->MaxTreeDepth() : 0;
	common->Printf( "%6d max tree depth\n", treeDepth );
	if( treeDepth > MAX_AAS_TREE_DEPTH )
	{
		name.SetFileExtension( aasSettings->fileExtension );
		fileSystem->RemoveFile( name );
		RemoveRouterFiles( name );
		common->Printf( "aas %s refused: tree depth %d is over %d, %s not written\n", aasSettings->fileExtension.c_str(), treeDepth, MAX_AAS_TREE_DEPTH, name.c_str() );
		WriteVisOverlay( name, mapFile, reach, true, treeDepth );	//puncho - Phase 2C K5 fix2: a refused depth gets its overlay too, with the reason
		delete mapFile;
		return AAS_BUILD_REFUSED;
	}
	//puncho end

	// write the file
	name.SetFileExtension( aasSettings->fileExtension );
	//puncho - TC1: propagate checked completion.
	const bool written = WriteAASOutputs( name, mapFile->GetGeometryCRC(), mapFile, reach, treeDepth, refHashPtr, refsPtr, false, false, 0u );

	//puncho - TC0
	if( phaseTimes )
	{
		const int now = Sys_Milliseconds();
		DmapPhaseAdd( DP_AAS_WRITE, now - phaseStart );
	}

	FreeCutSources();	//puncho - Phase 2C H3

	// delete the map file
	delete mapFile;
	if( !written )
	{
		return AAS_BUILD_WRITE_FAILED; //puncho - TC1: distinguish output failure from a skipped type
	}

	common->Printf( "%6d seconds to create AAS\n", ( Sys_Milliseconds() - startTime ) / 1000 );
	common->DmapPacifierInfo( "%6d seconds to create AAS\n", ( Sys_Milliseconds() - startTime ) / 1000 );

	return AAS_BUILD_OK;
}

/*
============
idAASBuild::WriteAASOutputs

WP-AD7 / WP-AD8 (Gate AAS-D3): Shared output writer for both Build() and BuildReachability().
Stages ASCII .aas, binary .baas, .aasvis overlay, and baked router lists via PID-suffixed .tmp.<pid>
paths and commits them together so a failed or interrupted compile never corrupts prior valid files.
============
*/
bool idAASBuild::WriteAASOutputs( const idStr& aasName, unsigned int mapFileCRC, const idMapFile* mapFile, const idAASReach& reach, int treeDepth, const idHashIndex* refHash, const idList<aasMapStaticRef_t>* refs, bool isReachRebuild, bool prevLoadedBinary, uint32 prevPropBakeCRC )
{
	const bool writeText = aas_writeText.GetBool();
	const bool writeBinary = aas_writeBinary.GetBool();
	if( !writeText && !writeBinary )
	{
		common->Warning( "aas %s: both aas_writeText and aas_writeBinary are 0; no AAS output written", aasSettings->fileExtension.c_str() );
		return false;
	}

	const idStr aasTmp = ToolCancelGuard_MakeTempPath( aasName );
	const idStr baasName = aasName + ".baas";
	const idStr baasTmp = ToolCancelGuard_MakeTempPath( baasName );
	const idStr visName = aasName + ".aasvis";
	const idStr visTmp = ToolCancelGuard_MakeTempPath( visName );

	// Clean up any stale staged .tmp files from an interrupted earlier run.
	fileSystem->RemoveFile( ( aasName + ".tmp" ).c_str() );
	fileSystem->RemoveFile( aasTmp.c_str() );
	fileSystem->RemoveFile( ( baasName + ".tmp" ).c_str() );
	fileSystem->RemoveFile( baasTmp.c_str() );
	fileSystem->RemoveFile( ( visName + ".tmp" ).c_str() );
	fileSystem->RemoveFile( visTmp.c_str() );

	aasScopedTmpPath_t scopedAasTmp;
	aasScopedTmpPath_t scopedBaasTmp;
	aasScopedTmpPath_t scopedVisTmp;
	aasScopedTmpPath_t scopedRouterListsTmp[2];
	aasScopedTmpPath_t scopedRouterCertTmp[2];
	idStr routerFinalLists[2];
	bool routerDidBake[2] = { false, false };
	int routerBakedFmt[2] = { 0, 0 };

	if( writeText )
	{
		scopedAasTmp.Reset( aasTmp );
		if( !file->Write( aasTmp, mapFileCRC ) )
		{
			common->Warning( "aas %s: failed to write ASCII %s", aasSettings->fileExtension.c_str(), aasTmp.c_str() );
			return false;
		}
		file->name = aasName;
	}

	// Must run BEFORE NormalizeToReloadedState() so StoreFile() bounds and optional staged .aas size are intact.
	bool wroteVisOverlay = false;
	if( aas_visFile.GetBool() )
	{
		scopedVisTmp.Reset( visTmp );
		wroteVisOverlay = WriteVisOverlay( aasName, mapFile, reach, false, treeDepth, visTmp.c_str(), writeText ? aasTmp.c_str() : NULL );
		if( !wroteVisOverlay )
		{
			scopedVisTmp.Reset( idStr() );
		}
	}

	if( writeBinary || writeText )
	{
		file->NormalizeToReloadedState( aasName, mapFileCRC );
	}

	if( writeBinary )
	{
		PopulatePropSection( mapFile, refHash, refs, isReachRebuild, prevLoadedBinary, prevPropBakeCRC );

		scopedBaasTmp.Reset( baasTmp );
		if( !file->WriteBinary( baasTmp, mapFileCRC ) )
		{
			common->Warning( "aas %s: failed to write binary %s", aasSettings->fileExtension.c_str(), baasTmp.c_str() );
			return false;
		}

		if( aas_baasVerify.GetBool() )
		{
			idAASFileLocal verifyBin;
			if( !verifyBin.LoadBinary( baasTmp, mapFileCRC ) )
			{
				common->Warning( "aas_baasVerify: failed to reload %s", baasTmp.c_str() );
				return false;
			}
			idStr diff;
			if( !idAASFileLocal::CompareFiles( *file, verifyBin, diff, true ) )
			{
				common->Warning( "aas_baasVerify: binary mismatch for %s: %s", baasTmp.c_str(), diff.c_str() );
				return false;
			}
			if( writeText )
			{
				idAASFileLocal verifyTxt;
				if( !verifyTxt.LoadText( aasTmp, mapFileCRC ) )
				{
					common->Warning( "aas_baasVerify: failed to reload ASCII %s", aasTmp.c_str() );
					return false;
				}
				if( !idAASFileLocal::CompareFiles( *file, verifyTxt, diff, false ) )
				{
					common->Warning( "aas_baasVerify: ASCII vs normalized mismatch for %s: %s", baasTmp.c_str(), diff.c_str() );
					return false;
				}
			}
		}
	}

	bool routerOk = true;
	if( aas_routerBake.GetBool() )
	{
		const int requestedFmt = aas_routerFormatVersion.GetInteger();
		const bool flyAllowed = aas_routerBakeFly.GetBool() && file->GetSettings().allowFlyReachabilities;
		const int numMasks = flyAllowed ? 2 : 1;
		for( int p = 0; p < numMasks; p++ )
		{
			if( !AASBuild_StageProfileForFile( aasName, file, p, true, false, false, requestedFmt,
											   scopedRouterListsTmp[p], scopedRouterCertTmp[p],
											   routerFinalLists[p], routerBakedFmt[p], routerDidBake[p] ) )
			{
				routerOk = false;
			}
			scopedRouterCertTmp[p].Reset( idStr() );
		}
	}

	if( writeText && !scopedAasTmp.Commit( aasName.c_str() ) )
	{
		common->Warning( "aas %s: failed to commit ASCII %s", aasSettings->fileExtension.c_str(), aasName.c_str() );
		return false;
	}
	if( writeBinary && !scopedBaasTmp.Commit( baasName.c_str() ) )
	{
		common->Warning( "aas %s: failed to commit binary %s", aasSettings->fileExtension.c_str(), baasName.c_str() );
		return false;
	}
	if( wroteVisOverlay && !scopedVisTmp.Commit( visName.c_str() ) )
	{
		common->Warning( "aas %s: failed to commit overlay %s", aasSettings->fileExtension.c_str(), visName.c_str() );
	}

	// Only after the new AAS outputs commit cleanly, remove obsolete sibling formats and commit/purge router artifacts.
	if( !writeText )
	{
		fileSystem->RemoveFile( aasName.c_str() );
	}
	if( !writeBinary )
	{
		fileSystem->RemoveFile( baasName.c_str() );
	}

	if( aas_routerBake.GetBool() && routerOk )
	{
		static const char* labels[2] = { "walk", "fly" };
		for( int p = 0; p < 2; p++ )
		{
			const idStr stem = aasName + "." + labels[p];
			const idStr nld4 = stem + ".nld4";
			const idStr nld5 = stem + ".nld5";
			fileSystem->RemoveFile( nld4.c_str() );
			fileSystem->RemoveFile( nld5.c_str() );
			if( fileSystem->GetFileLength( nld4.c_str() ) >= 0 || fileSystem->GetFileLength( nld5.c_str() ) >= 0 )
			{
				common->Warning( "routerMap: cannot remove %s.nld4/.nld5: the game would find the door layer of another AAS file", stem.c_str() );
			}
			const idStr rtgPath = stem + ".rtg";
			if( fileSystem->GetFileLength( rtgPath.c_str() ) >= 0 )
			{
				fileSystem->RemoveFile( rtgPath.c_str() );
			}
			if( fileSystem->GetFileLength( ( stem + ".rtd" ).c_str() ) >= 0 )
			{
				common->Warning( "routerMap: %s.rtd was written for the AAS file as it was before this compile; check its area numbers", stem.c_str() );
			}

			if( routerDidBake[p] )
			{
				if( !scopedRouterListsTmp[p].Commit( routerFinalLists[p].c_str() ) )
				{
					common->Warning( "routerMap: failed to commit %s", routerFinalLists[p].c_str() );
					RemoveRouterLists( routerFinalLists[p].c_str() );
				}
				else
				{
					fileSystem->RemoveFile( va( "%s.certificate.txt", routerFinalLists[p].c_str() ) );
					const idStr otherLists = stem + ( ( routerBakedFmt[p] == 5 ) ? ".nlw4" : ".nlw5" );
					RemoveRouterLists( otherLists.c_str() );
					common->Printf( "routerMap: baked %s\n", routerFinalLists[p].c_str() );
				}
			}
			else
			{
				RemoveRouterLists( ( stem + ".nlw4" ).c_str() );
				RemoveRouterLists( ( stem + ".nlw5" ).c_str() );
			}
		}
	}
	else
	{
		for( int p = 0; p < 2; p++ )
		{
			scopedRouterCertTmp[p].Reset( idStr() );
			scopedRouterListsTmp[p].Reset( idStr() );
		}
		RemoveRouterArtifactsOnly( aasName );
	}

	return true;
}

/*
============
idAASBuild::BuildReachability
============
*/
aasBuildResult_t idAASBuild::BuildReachability( const idStr& fileName, const idAASSettings* settings )
{
	int startTime;
	idMapFile* mapFile;
	idStr name;
	idAASReach reach;
	idAASCluster cluster;

	startTime = Sys_Milliseconds();

	Shutdown();

	aasSettings = settings;

	name = fileName;
	name.SetFileExtension( "map" );

	mapFile = new idMapFile;
	// WP-SL6 (§2.7 item 4): keep BuildReachability's parse flags aligned with Build()
	terrainFoldSettings_t terrainSettings;
	terrainSettings.materialTest = CM_TerrainMaterialTest;
	terrainSettings.selfTest = false;
	terrainSettings.numWorkers = dmap_terrainWorkers.GetInteger();
	mapFile->SetFoldTerrain( true, &terrainSettings );
	mapFile->SetExpandShare( true );
	if( !mapFile->Parse( name ) )
	{
		delete mapFile;
		common->Error( "Couldn't load map file: '%s'", name.c_str() );
		return AAS_BUILD_SKIPPED;
	}
	if( mapFile->HasShareErrors() )
	{
		const idStrList& errs = mapFile->GetShareErrors();
		for( int e = 0; e < errs.Num(); e++ )
		{
			common->Warning( "AAS share error: %s", errs[e].c_str() );
		}
		delete mapFile;
		return AAS_BUILD_REFUSED;
	}

	file = new idAASFileLocal();

	name.SetFileExtension( aasSettings->fileExtension );
	if( !file->Load( name, 0 ) )
	{
		delete mapFile;
		common->Error( "Couldn't load AAS file: '%s'", name.c_str() );
		return AAS_BUILD_SKIPPED;
	}

	const bool prevLoadedBinary = file->LoadedFromBinary();
	const uint32 prevPropBakeCRC = file->GetPropBakeCRC();
	file->settings = *aasSettings;

	// calculate reachability
	//puncho start - Phase 2C P5 fix F2: as in Build; the file this command read stays as it was
	if( !reach.Build( mapFile, file ) )
	{
		common->Printf( "aas %s refused: %s left as it was\n", aasSettings->fileExtension.c_str(), name.c_str() );
		file->FlattenReachabilities();
		WriteVisOverlay( name, mapFile, reach, true );	//puncho - Phase 2C K5.4: marked refused; the file beside it is the old one
		delete mapFile;
		return AAS_BUILD_REFUSED;
	}
	//puncho end - Phase 2C P5 fix F2

	// build clusters
	cluster.Build( file );
	file->FlattenReachabilities();

	// WP-AD8: collect < aas_propBakeMinRadius static props so .baas 'PROP' and propBakeCRC remain populated.
	idHashIndex reachRefHash;
	idList<aasMapStaticRef_t> reachRefs;
	const bool wantStaticRefs = ( mapFile->GetNumEntities() > 0 && mapFile->GetEntity( 0 )->epairs.GetBool( "staticPropRows" ) );
	if( wantStaticRefs )
	{
		AAS_BuildMapStaticRefs( mapFile, reachRefHash, reachRefs );
	}
	const idHashIndex* refHashPtr = wantStaticRefs ? &reachRefHash : NULL;
	const idList<aasMapStaticRef_t>* refsPtr = wantStaticRefs ? &reachRefs : NULL;
	CollectModelProps( mapFile, NULL, refHashPtr, refsPtr );

	// write the file
	const bool written = WriteAASOutputs( name, mapFile->GetGeometryCRC(), mapFile, reach, 0, refHashPtr, refsPtr, true, prevLoadedBinary, prevPropBakeCRC );

	// delete the map file
	delete mapFile;
	if( !written )
	{
		return AAS_BUILD_WRITE_FAILED; //puncho - TC1: distinguish output failure from a skipped type
	}

	common->Printf( "%6d seconds to calculate reachability\n", ( Sys_Milliseconds() - startTime ) / 1000 );

	return AAS_BUILD_OK;
}

struct cmPerMapCleanup_t
{
	bool skipFree;

	cmPerMapCleanup_t()
	{
#if !defined( DMAP )
		skipFree = collisionModelManager->IsMapLoaded();
#else
		skipFree = false;
#endif
	}

	~cmPerMapCleanup_t()
	{
		if( !skipFree )
		{
			collisionModelManager->FreeMap();
		}
	}
};

/*
============
ParseOptions
============
*/
int ParseOptions( const idCmdArgs& args, idAASSettings& settings )
{
	int i;
	idStr str;

	for( i = 1; i < args.Argc(); i++ )
	{

		str = args.Argv( i );
		str.StripLeading( '-' );

//puncho start - P2b.3.8
		if( str.Icmp( "aasType" ) == 0 || str.Icmp( "aasTypes" ) == 0 )
		{
			i++;
			continue;
		}
//puncho end - P2b.3.8
		if( str.Icmp( "usePatches" ) == 0 )
		{
			settings.usePatches = true;
			common->Printf( "usePatches = true\n" );
		}
		else if( str.Icmp( "writeBrushMap" ) == 0 )
		{
			settings.writeBrushMap = true;
			common->Printf( "writeBrushMap = true\n" );
		}
		else if( str.Icmp( "playerFlood" ) == 0 )
		{
			settings.playerFlood = true;
			common->Printf( "playerFlood = true\n" );
		}
		else if( str.Icmp( "noOptimize" ) == 0 )
		{
			settings.noOptimize = true;
			common->Printf( "noOptimize = true\n" );
		}
	}
	return args.Argc() - 1;
}

// RB begin
static const idDict* FindEntityDefDict( const char* name, bool makeDefault )
{
#if defined( DMAP )
	const idDeclEntityDef* decl = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, name, makeDefault ) );
	return decl ? &decl->dict : NULL;
#else
	return gameEdit->FindEntityDefDict( name, makeDefault );
#endif
}
// RB end

/*
============
RunAAS_f
============
*/
bool RunAAS( const idCmdArgs& args ) //puncho - TC1: return before command Error
{
	idScopedAtomicToolMode toolModeScope;
	bool succeeded = true;
	int i;
	idAASBuild aas;
	idAASSettings settings;
	idStr mapName;

	if( args.Argc() <= 1 )
	{
		common->Printf( "runAAS [options] <mapfile>\n"
						"options:\n"
//puncho start - P2b.3.8
						"  -aasType <type>    = build only this AAS type and enable generic seeds.\n"
						"  -aasTypes <list>   = enable listed types (spaces or +) and generic seeds.\n"
//puncho end - P2b.3.8
						"  -usePatches        = use bezier patches for collision detection.\n"
						"  -writeBrushMap     = write a brush map with the AAS geometry.\n"
						"  -playerFlood       = use player spawn points as valid AAS positions.\n" );
		return true;
	}

	common->ClearWarnings( "compiling AAS" );

	common->SetRefreshOnPrint( true );

	// get the aas settings definitions
	const idDict* dict = FindEntityDefDict( "aas_types", false );
	if( !dict )
	{
		common->Error( "Unable to find entityDef for 'aas_types'" );
	}

//puncho start - P2b.3.8
	idStr selectedType;
	idStrList listedTypes;
	bool hasList = false;
	for( i = 1; i < args.Argc() - 1; i++ )
	{
		idStr option = args.Argv( i );
		option.StripLeading( '-' );
		if( option.Icmp( "aasType" ) && option.Icmp( "aasTypes" ) )
		{
			continue;
		}
		if( i + 1 >= args.Argc() - 1 )
		{
			common->Error( "runAAS: %s needs a type argument and a map", option.c_str() );
		}
		if( !option.Icmp( "aasType" ) )
		{
			i++;
			selectedType = args.Argv( i );
			if( selectedType.IsEmpty() )
			{
				common->Error( "runAAS: aasType needs a nonempty type" );
			}
		}
		else
		{
			hasList = true;
			i++;
			idStr list = args.Argv( i );
			list.Replace( "+", " " );
			idLexer src( list, list.Length(), "aasTypes", LEXFL_ONLYSTRINGS );
			idToken token;
			while( src.ReadToken( &token ) )
			{
				listedTypes.AddUnique( token );
			}
		}
	}
	// every named type must be an aas_types entry, and a -aasType must also be in the aasTypes list
	for( i = -1; i < listedTypes.Num(); i++ )
	{
		const idStr& type = ( i < 0 ) ? selectedType : listedTypes[i];
		if( type.IsEmpty() )
		{
			continue;
		}
		const idKeyValue* known = dict->MatchPrefix( "type" );
		while( known != NULL && known->GetValue() != type )
		{
			known = dict->MatchPrefix( "type", known );
		}
		if( known == NULL || ( i < 0 && hasList && listedTypes.Find( type ) == NULL ) )
		{
			common->Error( "runAAS: refused aas type %s", type.c_str() );
		}
	}
	const bool useSeeds = hasList || !selectedType.IsEmpty();
//puncho end - P2b.3.8
	cmPerMapCleanup_t cmCleanup;
	aas.ClearCachedPropCRC();
	const idKeyValue* kv = dict->MatchPrefix( "type" );
	while( kv != NULL )
	{
//puncho start - P2b.3.8
		if( ( hasList && !listedTypes.Find( kv->GetValue() ) ) ||
				( !selectedType.IsEmpty() && selectedType != kv->GetValue() ) )
		{
			common->Printf( "aas: type %s not listed, skipped\n", kv->GetValue().c_str() );
			kv = dict->MatchPrefix( "type", kv );
			continue;
		}
//puncho end - P2b.3.8
		const idDict* settingsDict = FindEntityDefDict( kv->GetValue(), false );
		if( !settingsDict )
		{
			common->Warning( "Unable to find '%s' in def/aas.def", kv->GetValue().c_str() );
		}
		else
		{
			settings.FromDict( kv->GetValue(), settingsDict );
			i = ParseOptions( args, settings );
			mapName = args.Argv( i );
			mapName.BackSlashesToSlashes();
			if( mapName.Icmpn( "maps/", 4 ) != 0 )
			{
				mapName = "maps/" + mapName;
			}
//puncho start - P2b.3.8, TC1
			//puncho start - R5 speed: this type's phase times; Build adds them to sums that only dmap printed
			int phaseBefore[DP_AAS_WRITE - DP_AAS_LOAD + 1];
			for( int phase = DP_AAS_LOAD; phase <= DP_AAS_WRITE; phase++ )
			{
				phaseBefore[phase - DP_AAS_LOAD] = DmapPhaseMilliseconds( ( compilerPhase_t )phase );
			}
			//puncho end - R5 speed
			const aasBuildResult_t result = aas.Build( mapName, &settings, useSeeds );
			//puncho start - R5 speed
			if( dmap_phaseTimes.GetBool() )
			{
				static const char* phaseNames[] = { "load", "brushes", "expand", "bsp", "subdivide", "store", "reach", "cluster", "optimize", "write" };
				static_assert( sizeof( phaseNames ) / sizeof( phaseNames[0] ) == DP_AAS_WRITE - DP_AAS_LOAD + 1, "one name a phase" );
				for( int phase = DP_AAS_LOAD; phase <= DP_AAS_WRITE; phase++ )
				{
					common->Printf( "aas phase %s %s %i\n", kv->GetValue().c_str(), phaseNames[phase - DP_AAS_LOAD], DmapPhaseMilliseconds( ( compilerPhase_t )phase ) - phaseBefore[phase - DP_AAS_LOAD] );
				}
			}
			//puncho end - R5 speed
			if( result == AAS_BUILD_WRITE_FAILED || result == AAS_BUILD_REFUSED || ( useSeeds && result != AAS_BUILD_OK && result != AAS_BUILD_UNUSED ) )	//puncho - R2 router: unused is no failure, as before	//puncho - Phase 2C P5 fix F2: refused is one
			{
				if( useSeeds || result == AAS_BUILD_REFUSED )
				{
					common->Printf( "aas %s failed: %s\n", kv->GetValue().c_str(), mapName.c_str() );
				}
				succeeded = false;
				break;
			}
			if( result == AAS_BUILD_OK )
			{
				aas.Shutdown();		// router lists were already baked and staged atomically inside WriteAASOutputs
			}
		}

		kv = dict->MatchPrefix( "type", kv );
		if( kv )
		{
			common->Printf( "=======================================================\n" );
		}
	}
	common->SetRefreshOnPrint( false );
	common->PrintWarnings();
	return succeeded;
}

//puncho - TC1: the builder and command temporaries are gone before Error can exit.
void RunAAS_f( const idCmdArgs& args )
{
	if( !RunAAS( args ) )
	{
		common->Error( "RunAAS failed" );
	}
}

/*
============
RunAASDir_f
============
*/
static bool RunAASDir( const idCmdArgs& args ) //puncho - TC1: return before command Error
{
	bool succeeded = true;
	int i;
	idAASBuild aas;
	idAASSettings settings;
	idFileList* mapFiles;

	if( args.Argc() <= 1 )
	{
		common->Printf( "runAASDir <folder>\n" );
		return true;
	}

	common->ClearWarnings( "compiling AAS" );

	common->SetRefreshOnPrint( true );

	// get the aas settings definitions
	const idDict* dict = FindEntityDefDict( "aas_types", false );
	if( !dict )
	{
		common->Error( "Unable to find entityDef for 'aas_types'" );
	}

	// scan for .map files
	mapFiles = fileSystem->ListFiles( idStr( "maps/" ) + args.Argv( 1 ), ".map" );

	// create AAS files for all the .map files
	for( i = 0; succeeded && i < mapFiles->GetNumFiles(); i++ )
	{
		if( i )
		{
			common->Printf( "=======================================================\n" );
		}

		cmPerMapCleanup_t cmCleanup;
		aas.ClearCachedPropCRC();
		const idStr dirMapName = idStr( "maps/" ) + args.Argv( 1 ) + "/" + mapFiles->GetFile( i );	//puncho - R2 router
		const idKeyValue* kv = dict->MatchPrefix( "type" );
		while( kv != NULL )
		{
			const idDict* settingsDict = FindEntityDefDict( kv->GetValue(), false );
			if( !settingsDict )
			{
				common->Warning( "Unable to find '%s' in def/aas.def", kv->GetValue().c_str() );
			}
			else
			{
				settings.FromDict( kv->GetValue(), settingsDict );
				const aasBuildResult_t result = aas.Build( dirMapName, &settings ); //puncho - TC1
				if( result == AAS_BUILD_WRITE_FAILED || result == AAS_BUILD_REFUSED )	//puncho - Phase 2C P5 fix F2
				{
					succeeded = false;
					break;
				}
				if( result == AAS_BUILD_OK )
				{
					aas.Shutdown();
				}
			}

			kv = dict->MatchPrefix( "type", kv );
			if( kv )
			{
				common->Printf( "=======================================================\n" );
			}
		}
	}

	fileSystem->FreeFileList( mapFiles );

	common->SetRefreshOnPrint( false );
	common->PrintWarnings();
	return succeeded;
}

//puncho - TC1: the builder and command temporaries are gone before Error can exit.
void RunAASDir_f( const idCmdArgs& args )
{
	if( !RunAASDir( args ) )
	{
		common->Error( "RunAASDir failed" );
	}
}

/*
============
RunReach_f
============
*/
static bool RunReach( const idCmdArgs& args ) //puncho - TC1: return before command Error
{
	bool succeeded = true;
	int i;
	idAASBuild aas;
	idAASSettings settings;
	idStr reachMapName;		//puncho - R2 router

	if( args.Argc() <= 1 )
	{
		common->Printf( "runReach [options] <mapfile>\n" );
		return true;
	}

	common->ClearWarnings( "calculating AAS reachability" );

	common->SetRefreshOnPrint( true );

	// get the aas settings definitions
	const idDict* dict = FindEntityDefDict( "aas_types", false );
	if( !dict )
	{
		common->Error( "Unable to find entityDef for 'aas_types'" );
	}

	cmPerMapCleanup_t cmCleanup;
	aas.ClearCachedPropCRC();
	const idKeyValue* kv = dict->MatchPrefix( "type" );
	while( kv != NULL )
	{
		const idDict* settingsDict = FindEntityDefDict( kv->GetValue(), false );
		if( !settingsDict )
		{
			common->Warning( "Unable to find '%s' in def/aas.def", kv->GetValue().c_str() );
		}
		else
		{
			settings.FromDict( kv->GetValue(), settingsDict );
			i = ParseOptions( args, settings );
			reachMapName = idStr( "maps/" ) + args.Argv( i );	//puncho - R2 router
			const aasBuildResult_t result = aas.BuildReachability( reachMapName, &settings ); //puncho - TC1
			if( result == AAS_BUILD_WRITE_FAILED || result == AAS_BUILD_REFUSED )	//puncho - Phase 2C P5 fix F2
			{
				succeeded = false;
				break;
			}
			if( result == AAS_BUILD_OK )
			{
				aas.Shutdown();
			}
		}

		kv = dict->MatchPrefix( "type", kv );
		if( kv )
		{
			common->Printf( "=======================================================\n" );
		}
	}

	common->SetRefreshOnPrint( false );
	common->PrintWarnings();
	return succeeded;
}

//puncho - TC1: the builder and command temporaries are gone before Error can exit.
void RunReach_f( const idCmdArgs& args )
{
	if( !RunReach( args ) )
	{
		common->Error( "RunReach failed" );
	}
}

//puncho start - R2 router
/*
============
RemoveRouterLists

  removes a lists file and the certificate the bake writes beside it, through the file system (every path the
  engine can write, in the base path and in the save path); says nothing when they are not there, and warns
  when the lists are still there afterwards
============
*/
static void RemoveRouterLists( const char* listsName )
{
	fileSystem->RemoveFile( listsName );
	fileSystem->RemoveFile( va( "%s.certificate.txt", listsName ) );
	if( fileSystem->GetFileLength( listsName ) >= 0 )
	{
		common->Warning( "routerMap: cannot remove %s (the game refuses lists that are older than their AAS file)", listsName );
	}
}

/*
============
RemoveRouterArtifactsOnly

  Removes only router maps, lists, certificates, and door layers for aasName (leaves .baas and .aasvis intact).
============
*/
static void RemoveRouterArtifactsOnly( const idStr& aasName )
{
	static const char* labels[2] = { "walk", "fly" };
	for( int p = 0; p < 2; p++ )
	{
		const idStr stem = aasName + "." + labels[p];
		RemoveRouterLists( ( stem + ".nlw4" ).c_str() );
		RemoveRouterLists( ( stem + ".nlw5" ).c_str() );
		const idStr nld4 = stem + ".nld4";
		const idStr nld5 = stem + ".nld5";
		fileSystem->RemoveFile( nld4.c_str() );
		fileSystem->RemoveFile( nld5.c_str() );
		if( fileSystem->GetFileLength( nld4.c_str() ) >= 0 || fileSystem->GetFileLength( nld5.c_str() ) >= 0 )
		{
			// the game refuses a door layer that was not baked with the lists beside it, so this costs the map
			// its router, not its routes
			common->Warning( "routerMap: cannot remove %s.nld4/.nld5: the game would find the door layer of another AAS file", stem.c_str() );
		}
		fileSystem->RemoveFile( ( stem + ".rtg" ).c_str() );
		if( fileSystem->GetFileLength( ( stem + ".rtd" ).c_str() ) >= 0 )
		{
			common->Warning( "routerMap: %s.rtd was written for the AAS file as it was before this compile; check its area numbers", stem.c_str() );
		}
	}
}

/*
============
RemoveRouterFiles

  An AAS file was removed or refused: everything that was made from the old one goes, including .baas,
  router maps/lists/door layers, and the .aasvis overlay.
============
*/
static void RemoveRouterFiles( const idStr& aasName )
{
	const idStr baasPath = aasName + ".baas";
	fileSystem->RemoveFile( baasPath.c_str() );
	if( fileSystem->GetFileLength( baasPath.c_str() ) >= 0 )
	{
		common->Warning( "routerMap: cannot remove %s: another copy is still visible in the filesystem", baasPath.c_str() );
	}
	RemoveRouterArtifactsOnly( aasName );
	AASVis_RemoveOverlay( aasName );	//puncho - Phase 2C K5.4: the AAS visualizer's overlay of the old file goes too (with aas_visFile 0 as well)
}

/*
============
BakeRouterLists

  WP-AD8 (Gate AAS-D3): Runs aasrouterbake directly without a shell using a dedicated POSIX process group
  or Windows Job Object (JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE). Stages output through <listsName>.tmp and
  atomically renames to <listsName> only on exit code 0, leaving prior valid lists intact on cancel/failure.
============
*/
static bool BakeRouterLists( const char* rtgName, const char* listsName, bool isFly, int formatVersion,
							 bool commitOutput = true, aasScopedTmpPath_t* outScopedListsTmp = NULL,
							 aasScopedTmpPath_t* outScopedCertTmp = NULL, bool* outDidBake = NULL )
{
	if( outDidBake != NULL )
	{
		*outDidBake = false;
	}
	if( formatVersion != 4 && formatVersion != 5 )
	{
		common->Warning( "routerMap: unsupported router format version %d (expected 4 or 5): %s not baked", formatVersion, listsName );
		return false;
	}
	const char* levels = isFly ? aas_routerFlyLevels.GetString() : "128:4:512,256:8:3072,1024:8:0:4096";
	const char* fmtStr = ( formatVersion == 5 ) ? "5" : "4";
#ifdef _WIN32
	static const char* toolName = "aasrouterbake.exe";
#else
	static const char* toolName = "aasrouterbake";
#endif
	idStr tool = cvarSystem->GetCVarString( "fs_basepath" );
	tool.AppendPath( toolName );
	FILE* test = fopen( tool.c_str(), "rb" );
	if( test == NULL )
	{
		common->Printf( "routerMap: no bake program %s: %s not baked\n", tool.c_str(), listsName );
		return true;
	}
	fclose( test );

	// A map with a door list (<aas file>.walk.rtd, written by hand; the game reads it beside the AAS file)
	// needs lists that were baked with that list, and a door layer for its wide doors. That bake is still done
	// by hand: the bake program and the game do not read a door list the same way.
	idStr doorsName = listsName;
	doorsName.StripFileExtension();
	doorsName += ".rtd";
	if( fileSystem->GetFileLength( doorsName ) >= 0 )
	{
		common->Warning( "routerMap: %s is there: the lists of a map with a door list are baked by hand (the command routerMap writes the router map for it), %s not baked", doorsName.c_str(), listsName );
		return true;
	}

	const idStr listsTmp = ToolCancelGuard_MakeTempPath( listsName );
	const idStr listsTmpCert = listsTmp + ".certificate.txt";
	fileSystem->RemoveFile( va( "%s.tmp", listsName ) );
	fileSystem->RemoveFile( va( "%s.tmp.certificate.txt", listsName ) );
	fileSystem->RemoveFile( listsTmp.c_str() );
	fileSystem->RemoveFile( listsTmpCert.c_str() );

	const idStr rtgOS = fileSystem->RelativePathToOSPath( rtgName, "fs_basepath" );
	const idStr outTmpOS = fileSystem->RelativePathToOSPath( listsTmp.c_str(), "fs_basepath" );
	fileSystem->CreateOSPath( outTmpOS.c_str() );

	aasScopedTmpPath_t localScopedListsTmp;
	aasScopedTmpPath_t localScopedCertTmp;
	aasScopedTmpPath_t* scopedListsPtr = ( outScopedListsTmp != NULL ) ? outScopedListsTmp : &localScopedListsTmp;
	aasScopedTmpPath_t* scopedCertPtr = ( outScopedCertTmp != NULL ) ? outScopedCertTmp : &localScopedCertTmp;
	scopedListsPtr->Reset( listsTmp );
	scopedCertPtr->Reset( listsTmpCert );

	common->Printf( "routerMap: baking %s\n", listsName );
	fflush( NULL );		// what this program has printed goes out before the bake prints

	int result = -1;
#ifdef _WIN32
	std::wstring wTool, wLevels, wFmtStr, wRtgOS, wOutTmpOS;
	if( !ToolCancelGuard_Utf8ToWide( tool.c_str(), wTool ) ||
			!ToolCancelGuard_Utf8ToWide( levels, wLevels ) ||
			!ToolCancelGuard_Utf8ToWide( fmtStr, wFmtStr ) ||
			!ToolCancelGuard_Utf8ToWide( rtgOS.c_str(), wRtgOS ) ||
			!ToolCancelGuard_Utf8ToWide( outTmpOS.c_str(), wOutTmpOS ) )
	{
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: UTF-16 path conversion failed: %s not baked", listsName );
		return false;
	}

	std::wstring cmdLine = ToolCancelGuard_QuoteWin32Arg( wTool );
	cmdLine += L" 2 ";
	cmdLine += ToolCancelGuard_QuoteWin32Arg( wLevels );
	cmdLine += L" FB 1 0 ";
	cmdLine += ToolCancelGuard_QuoteWin32Arg( wOutTmpOS );

	static const wchar_t* const strippedVars[] =
	{
		L"RT_MAP", L"OD_DOORS", L"RT_DOORS", L"RT_FLY", L"NL_FORMAT",
		L"OD_WAYPOINTS", L"OD_COVER", L"NL_PROOF", L"NL_FAULT"
	};
	const int numStripped = ( int )( sizeof( strippedVars ) / sizeof( strippedVars[0] ) );

	std::vector<std::wstring> envEntries;
	LPWCH parentEnv = GetEnvironmentStringsW();
	if( parentEnv != NULL )
	{
		for( const wchar_t* cur = parentEnv; *cur != L'\0'; cur += wcslen( cur ) + 1 )
		{
			const wchar_t* eq = wcschr( cur, L'=' );
			if( eq == NULL || eq == cur )
			{
				envEntries.push_back( cur );
				continue;
			}
			const std::wstring key( cur, ( size_t )( eq - cur ) );
			bool drop = false;
			for( int i = 0; i < numStripped; i++ )
			{
				if( _wcsicmp( key.c_str(), strippedVars[i] ) == 0 )
				{
					drop = true;
					break;
				}
			}
			if( !drop )
			{
				envEntries.push_back( cur );
			}
		}
		FreeEnvironmentStringsW( parentEnv );
	}
	envEntries.push_back( std::wstring( L"RT_MAP=" ) + wRtgOS );
	envEntries.push_back( L"OD_DOORS=bridge" );
	if( isFly )
	{
		envEntries.push_back( L"RT_FLY=1" );
	}
	envEntries.push_back( std::wstring( L"NL_FORMAT=" ) + wFmtStr );

	std::sort( envEntries.begin(), envEntries.end(), []( const std::wstring& a, const std::wstring& b )
	{
		return _wcsicmp( a.c_str(), b.c_str() ) < 0;
	} );
	std::vector<wchar_t> envBlock;
	for( size_t i = 0; i < envEntries.size(); i++ )
	{
		envBlock.insert( envBlock.end(), envEntries[i].begin(), envEntries[i].end() );
		envBlock.push_back( L'\0' );
	}
	envBlock.push_back( L'\0' );

	HANDLE hJob = CreateJobObjectW( NULL, NULL );
	if( hJob == NULL )
	{
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: CreateJobObjectW failed (%lu): %s not baked", ( unsigned long )GetLastError(), listsName );
		return false;
	}
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli;
	memset( &jeli, 0, sizeof( jeli ) );
	jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
	if( !SetInformationJobObject( hJob, JobObjectExtendedLimitInformation, &jeli, sizeof( jeli ) ) )
	{
		CloseHandle( hJob );
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: SetInformationJobObject failed (%lu): %s not baked", ( unsigned long )GetLastError(), listsName );
		return false;
	}

	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	memset( &si, 0, sizeof( si ) );
	memset( &pi, 0, sizeof( pi ) );
	si.cb = sizeof( si );

	std::vector<wchar_t> cmdMutable( cmdLine.begin(), cmdLine.end() );
	cmdMutable.push_back( L'\0' );

	BOOL created = CreateProcessW(
		wTool.c_str(),
		cmdMutable.data(),
		NULL,
		NULL,
		TRUE,
		CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT,
		envBlock.data(),
		NULL,
		&si,
		&pi );
	if( !created )
	{
		CloseHandle( hJob );
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: CreateProcessW failed (%lu): %s not baked", ( unsigned long )GetLastError(), listsName );
		return false;
	}

	if( !AssignProcessToJobObject( hJob, pi.hProcess ) )
	{
		TerminateProcess( pi.hProcess, 1 );
		CloseHandle( pi.hThread );
		CloseHandle( pi.hProcess );
		CloseHandle( hJob );
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: AssignProcessToJobObject failed (%lu): %s not baked", ( unsigned long )GetLastError(), listsName );
		return false;
	}

	HANDLE hProcWait = NULL;
	DuplicateHandle( GetCurrentProcess(), pi.hProcess, GetCurrentProcess(), &hProcWait, SYNCHRONIZE, FALSE, 0 );
	ToolCancelGuard_SetActiveBakeHandles( hJob, hProcWait );
	if( ResumeThread( pi.hThread ) == ( DWORD )-1 )
	{
		ToolCancelGuard_ClearActiveBakeHandles( true );
		CloseHandle( pi.hThread );
		CloseHandle( pi.hProcess );
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: ResumeThread failed (%lu): %s not baked", ( unsigned long )GetLastError(), listsName );
		return false;
	}

	WaitForSingleObject( pi.hProcess, INFINITE );
	DWORD exitCode = 1;
	if( !GetExitCodeProcess( pi.hProcess, &exitCode ) )
	{
		exitCode = 1;
	}

	ToolCancelGuard_ClearActiveBakeHandles();
	CloseHandle( pi.hThread );
	CloseHandle( pi.hProcess );
	result = ( int )exitCode;
#else
	// Build clean child environment in parent before fork() so the child calls only async-signal-safe syscalls.
	static const char* const strippedVars[] =
	{
		"RT_MAP", "OD_DOORS", "RT_DOORS", "RT_FLY", "NL_FORMAT",
		"OD_WAYPOINTS", "OD_COVER", "NL_PROOF", "NL_FAULT"
	};
	const int numStripped = ( int )( sizeof( strippedVars ) / sizeof( strippedVars[0] ) );

	std::vector<std::string> envStrings;
	if( environ != NULL )
	{
		for( char** ep = environ; *ep != NULL; ep++ )
		{
			const char* eq = strchr( *ep, '=' );
			bool drop = false;
			if( eq != NULL && eq > *ep )
			{
				const size_t keyLen = ( size_t )( eq - *ep );
				for( int i = 0; i < numStripped; i++ )
				{
					if( strlen( strippedVars[i] ) == keyLen && memcmp( *ep, strippedVars[i], keyLen ) == 0 )
					{
						drop = true;
						break;
					}
				}
			}
			if( !drop )
			{
				envStrings.push_back( *ep );
			}
		}
	}
	envStrings.push_back( std::string( "RT_MAP=" ) + rtgOS.c_str() );
	envStrings.push_back( "OD_DOORS=bridge" );
	if( isFly )
	{
		envStrings.push_back( "RT_FLY=1" );
	}
	envStrings.push_back( std::string( "NL_FORMAT=" ) + fmtStr );

	std::vector<char*> envp;
	envp.reserve( envStrings.size() + 1 );
	for( size_t i = 0; i < envStrings.size(); i++ )
	{
		envp.push_back( const_cast<char*>( envStrings[i].c_str() ) );
	}
	envp.push_back( NULL );

	char* const argv[] =
	{
		const_cast<char*>( tool.c_str() ),
		const_cast<char*>( "2" ),
		const_cast<char*>( levels ),
		const_cast<char*>( "FB" ),
		const_cast<char*>( "1" ),
		const_cast<char*>( "0" ),
		const_cast<char*>( outTmpOS.c_str() ),
		NULL
	};

	const pid_t parentPid = getpid();
	sigset_t blockMask, oldMask;
	sigemptyset( &blockMask );
	sigaddset( &blockMask, SIGINT );
	sigaddset( &blockMask, SIGTERM );
	sigprocmask( SIG_BLOCK, &blockMask, &oldMask );

	const pid_t pid = fork();
	if( pid < 0 )
	{
		sigprocmask( SIG_SETMASK, &oldMask, NULL );
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: fork failed (%s): %s not baked", strerror( errno ), listsName );
		return false;
	}
	if( pid == 0 )
	{
		setpgid( 0, 0 );
		signal( SIGINT, SIG_DFL );
		signal( SIGTERM, SIG_DFL );
#ifdef __linux__
		prctl( PR_SET_PDEATHSIG, SIGTERM );
		if( getppid() != parentPid )
		{
			_exit( 127 );
		}
#else
		( void )parentPid;
#endif
		sigprocmask( SIG_SETMASK, &oldMask, NULL );
		execve( tool.c_str(), argv, envp.data() );
		_exit( 127 );
	}

	setpgid( pid, pid );
	ToolCancelGuard_SetActiveBakePgid( ( int )pid );
	sigprocmask( SIG_SETMASK, &oldMask, NULL );

	int status = 0;
	pid_t wret;
	do
	{
		wret = waitpid( pid, &status, 0 );
	}
	while( wret == -1 && errno == EINTR );

	sigprocmask( SIG_BLOCK, &blockMask, &oldMask );
	ToolCancelGuard_SetActiveBakePgid( 0 );
	sigprocmask( SIG_SETMASK, &oldMask, NULL );

	if( wret == pid )
	{
		if( WIFEXITED( status ) )
		{
			result = WEXITSTATUS( status );
		}
		else if( WIFSIGNALED( status ) )
		{
			result = 128 + WTERMSIG( status );
		}
	}
#endif

	fileSystem->ClearLayerSets();

	if( result == 0 && fileSystem->GetFileLength( listsTmp.c_str() ) < 0 )
	{
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: the bake ended without an error and left no %s", listsName );
		return false;
	}
	if( result != 0 )
	{
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		if( result == -1 )
		{
			common->Warning( "routerMap: the bake program could not be started: %s not baked", listsName );
		}
		else
		{
			common->Warning( "routerMap: the bake of %s failed (%d)", listsName, result );
		}
		return false;
	}

	if( outDidBake != NULL )
	{
		*outDidBake = true;
	}
	if( !commitOutput )
	{
		return true;
	}

	if( !scopedListsPtr->Commit( listsName ) )
	{
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: failed to commit %s", listsName );
		return false;
	}

	const idStr finalCert = va( "%s.certificate.txt", listsName );
	if( fileSystem->GetFileLength( listsTmpCert.c_str() ) >= 0 )
	{
		scopedCertPtr->Commit( finalCert.c_str() );
	}
	else
	{
		scopedCertPtr->Reset( idStr() );
	}

	idStr otherLists = listsName;
	otherLists.StripFileExtension();
	otherLists += ( formatVersion == 5 ) ? ".nlw4" : ".nlw5";
	RemoveRouterLists( otherLists.c_str() );

	common->Printf( "routerMap: baked %s\n", listsName );
	return true;
}

static bool AASBuild_StageProfileForFile(
	const idStr& aasName,
	idAASFileLocal* file,
	int profile,
	bool bake,
	bool keepMaps,
	bool commitOutput,
	int requestedFmt,
	aasScopedTmpPath_t& outScopedListsTmp,
	aasScopedTmpPath_t& outScopedCertTmp,
	idStr& outFinalListsName,
	int& outBakedFmt,
	bool& outDidBake )
{
	static const int masks[2] = { TFL_WALK | TFL_AIR, TFL_WALK | TFL_AIR | TFL_FLY };
	static const char* labels[2] = { "walk", "fly" };

	outFinalListsName.Clear();
	outBakedFmt = 0;
	outDidBake = false;
	outScopedListsTmp.Reset( idStr() );
	outScopedCertTmp.Reset( idStr() );

	const bool flyAllowed = aas_routerBakeFly.GetBool() && file->GetSettings().allowFlyReachabilities;
	idAASRouterMap map;
	idStr error;
	if( !map.Build( file, masks[profile], error ) )
	{
		common->Warning( "routerMap: %s (%s): %s", aasName.c_str(), labels[profile], error.c_str() );
		return false;
	}

	const bool shouldBake = bake && ( profile == 0 || flyAllowed );
	bool skipFlyBake = false;
	if( shouldBake && profile == 1 )
	{
		int enabledCount = 0;
		for( int a = 1; a < map.numAreas; a++ )
		{
			if( map.enabled[a] )
			{
				enabledCount++;
			}
		}
		const int flyMax = aas_routerFlyMaxAreas.GetInteger();
		if( map.edges.Num() == 0 )
		{
			common->Printf( "routerMap: %s (fly): 0 edges, skipping fly router bake\n", aasName.c_str() );
			skipFlyBake = true;
		}
		else if( !keepMaps && flyMax > 0 && enabledCount > flyMax )
		{
			common->Printf( "routerMap: %s (fly): %d enabled areas exceeds aas_routerFlyMaxAreas (%d), skipping fly router bake\n", aasName.c_str(), enabledCount, flyMax );
			skipFlyBake = true;
		}
	}
	if( !keepMaps && ( !shouldBake || skipFlyBake ) )
	{
		return true;
	}

	int fmt = 4;
	if( requestedFmt == 4 || requestedFmt == 5 )
	{
		fmt = requestedFmt;
	}
	else if( requestedFmt != 0 )
	{
		common->Warning( "routerMap: unsupported aas_routerFormatVersion %d (expected 0, 4, or 5)", requestedFmt );
		return false;
	}
	else
	{
		int maxDeg = 0;
		for( int a = 0; a < map.numAreas; a++ )
		{
			const int outDeg = map.out[a + 1] - map.out[a];
			const int inDeg = map.in[a + 1] - map.in[a];
			if( outDeg > maxDeg )
			{
				maxDeg = outDeg;
			}
			if( inDeg > maxDeg )
			{
				maxDeg = inDeg;
			}
		}
		fmt = ( maxDeg >= 255 ) ? 5 : 4;
	}

	// WP-AD8 (Gate AAS-D3): Clean up stale staged .tmp files before writing router outputs.
	const idStr stem = aasName + "." + labels[profile];
	const idStr outName = stem + ".rtg";
	const idStr outTmp = ToolCancelGuard_MakeTempPath( outName );
	fileSystem->RemoveFile( ( outName + ".tmp" ).c_str() );
	fileSystem->RemoveFile( outTmp.c_str() );
	fileSystem->RemoveFile( ( stem + ".nlw4.tmp" ).c_str() );
	fileSystem->RemoveFile( ( stem + ".nlw5.tmp" ).c_str() );
	fileSystem->RemoveFile( ( stem + ".nlw4.tmp.certificate.txt" ).c_str() );
	fileSystem->RemoveFile( ( stem + ".nlw5.tmp.certificate.txt" ).c_str() );

	aasScopedTmpPath_t scopedRtgTmp( outTmp );
	idFile* f = fileSystem->OpenFileWrite( outTmp, "fs_basepath" );
	const bool wrote = ( f != NULL && map.Write( f ) );
	if( f )
	{
		fileSystem->CloseFile( f );
	}
	if( !wrote )
	{
		common->Warning( "routerMap: cannot write %s", outName.c_str() );
		return false;
	}

	idStr rtgBakePath = outTmp;
	if( keepMaps )
	{
		if( !scopedRtgTmp.Commit( outName.c_str() ) )
		{
			common->Warning( "routerMap: cannot write %s", outName.c_str() );
			return false;
		}
		rtgBakePath = outName;
	}
	common->Printf( "routerMap: wrote %s: %d areas, %d reaches\n", outName.c_str(), map.numAreas, map.edges.Num() );

	const idStr listsName = stem + ( fmt == 5 ? ".nlw5" : ".nlw4" );
	outFinalListsName = listsName;
	outBakedFmt = fmt;

	bool bakeOk = true;
	if( shouldBake && !skipFlyBake )
	{
		bakeOk = BakeRouterLists( rtgBakePath.c_str(), listsName.c_str(), profile == 1, fmt,
								  commitOutput, &outScopedListsTmp, &outScopedCertTmp, &outDidBake );
	}
	if( !keepMaps )
	{
		scopedRtgTmp.Reset( idStr() );
		if( commitOutput )
		{
			fileSystem->RemoveFile( outName.c_str() );
			fileSystem->RemoveFile( va( "%s.certificate.txt", listsName.c_str() ) );
			common->Printf( "routerMap: removed %s again: only the bake reads it\n", outName.c_str() );
		}
	}
	return bakeOk;
}

/*
============
WriteRouterFiles

  For every AAS file the map has (with onlyTypes: for the AAS types it names): with bake, the walk lists
  (and fly lists when aas_routerBakeFly and allowFlyReachabilities are enabled) the game reads
  (<aas file name>.<walk|fly>.nlw5 or .nlw4). The bake program takes its map from a file, the router
  map (<aas file name>.<walk|fly>.rtg), and writes a certificate beside the lists.
  With keepMaps (the command routerMap) both router maps (.walk.rtg and .fly.rtg) are written and stay, and
  so does the certificate.
  False when a map could not be built or written, a bake failed, or no AAS file was found.
============
*/
static bool WriteRouterFiles( const idStr& mapName, bool bake, bool keepMaps, const idStrList* onlyTypes )
{
	bool succeeded = true;
	int aasFiles = 0;

	const idDict* dict = FindEntityDefDict( "aas_types", false );
	if( !dict )
	{
		common->Warning( "routerMap: unable to find entityDef for 'aas_types'" );
		return false;
	}

	const int requestedFmt = aas_routerFormatVersion.GetInteger();
	const idKeyValue* kv = dict->MatchPrefix( "type" );
	while( kv != NULL )
	{
		if( onlyTypes != NULL && onlyTypes->Find( kv->GetValue() ) == NULL )
		{
			kv = dict->MatchPrefix( "type", kv );
			continue;
		}

		idStr name = mapName;
		name.SetFileExtension( kv->GetValue().c_str() );

		idAASFileLocal* file = new idAASFileLocal();
		if( !file->Load( name, 0 ) )
		{
			common->Printf( "routerMap: no AAS file %s\n", name.c_str() );
		}
		else
		{
			aasFiles++;
			const bool flyAllowed = aas_routerBakeFly.GetBool() && file->GetSettings().allowFlyReachabilities;
			const bool wantFlyMask = keepMaps || flyAllowed;
			const int numMasks = wantFlyMask ? 2 : 1;
			for( int p = 0; p < numMasks; p++ )
			{
				aasScopedTmpPath_t dummyListsTmp;
				aasScopedTmpPath_t dummyCertTmp;
				idStr dummyFinalLists;
				int dummyBakedFmt = 0;
				bool dummyDidBake = false;
				if( !AASBuild_StageProfileForFile( name, file, p, bake, keepMaps, true, requestedFmt,
												   dummyListsTmp, dummyCertTmp,
												   dummyFinalLists, dummyBakedFmt, dummyDidBake ) )
				{
					succeeded = false;
				}
			}
		}
		delete file;

		kv = dict->MatchPrefix( "type", kv );
	}

	if( aasFiles == 0 )
	{
		common->Warning( "routerMap: %s has no AAS file", mapName.c_str() );
		succeeded = false;
	}
	return succeeded;
}

/*
============
RunRouterMap

  rbdmap -nogui routerMap <mapfile>
  The router's files for a map whose AAS files exist already: for every AAS file both router maps, and,
  unless aas_routerBake is 0, the walk lists with their certificate (WriteRouterFiles with keepMaps). An
  AAS compile (runAAS, runAASDir, runReach, dmap) bakes the lists atomically via WriteAASOutputs.
============
*/
bool RunRouterMap( const idCmdArgs& args )
{
	idStr mapName;

	if( args.Argc() <= 1 )
	{
		common->Printf( "routerMap <mapfile>\n" );
		return true;
	}

	common->ClearWarnings( "writing router maps" );

	common->SetRefreshOnPrint( true );

	// the map's name as runAAS takes it
	mapName = args.Argv( 1 );
	mapName.BackSlashesToSlashes();
	if( mapName.Icmpn( "maps/", 4 ) != 0 )
	{
		mapName = "maps/" + mapName;
	}

	const bool succeeded = WriteRouterFiles( mapName, aas_routerBake.GetBool(), true, NULL );

	common->SetRefreshOnPrint( false );
	common->PrintWarnings();
	return succeeded;
}
//puncho end - R2 router
