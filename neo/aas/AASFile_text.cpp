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


/*
===============================================================================

	idReachability

===============================================================================
*/

/*
================
Reachability_Write
================
*/
bool Reachability_Write( idFile* fp, idReachability* reach )
{
	fp->WriteFloatString( "\t\t%d %d (%f %f %f) (%f %f %f) %d %d",
						  ( int ) reach->travelType, ( int ) reach->toAreaNum, reach->start.x, reach->start.y, reach->start.z,
						  reach->end.x, reach->end.y, reach->end.z, reach->edgeNum, ( int ) reach->travelTime );
	return true;
}

/*
================
Reachability_WriteFlat
================
*/
static bool Reachability_WriteFlat( idFile* fp, const aasReachHot_t& hot, const aasReachCold_t& cold )
{
	fp->WriteFloatString( "\t\t%d %d (%f %f %f) (%f %f %f) %d %d",
						  ( int ) hot.travelType, ( int ) hot.toAreaNum, cold.start.x, cold.start.y, cold.start.z,
						  cold.end.x, cold.end.y, cold.end.z, ( int ) cold.edgeNum, ( int ) hot.travelTime );
	return true;
}

/*
================
Reachability_Read
================
*/
bool Reachability_Read( idLexer& src, idReachability* reach )
{
	reach->travelType = src.ParseInt();
	reach->toAreaNum = src.ParseInt();
	src.Parse1DMatrix( 3, reach->start.ToFloatPtr() );
	src.Parse1DMatrix( 3, reach->end.ToFloatPtr() );
	reach->edgeNum = src.ParseInt();
	reach->travelTime = src.ParseInt();
	return true;
}



/*
===============================================================================

	idReachability_Special

===============================================================================
*/

/*
================
Reachability_Special_Write
================
*/
bool Reachability_Special_Write( idFile* fp, idReachability_Special* reach )
{
	int i;
	const idKeyValue* keyValue;

	fp->WriteFloatString( "\n\t\t{\n" );
	for( i = 0; i < reach->dict.GetNumKeyVals(); i++ )
	{
		keyValue = reach->dict.GetKeyVal( i );
		fp->WriteFloatString( "\t\t\t\"%s\" \"%s\"\n", keyValue->GetKey().c_str(), keyValue->GetValue().c_str() );
	}
	fp->WriteFloatString( "\t\t}\n" );

	return true;
}

/*
================
Reachability_Special_Read
================
*/
bool Reachability_Special_Read( idLexer& src, idReachability_Special* reach )
{
	idToken key, value;

	src.ExpectTokenString( "{" );
	while( src.ReadToken( &key ) )
	{
		if( key == "}" )
		{
			return true;
		}
		src.ExpectTokenType( TT_STRING, 0, &value );
		reach->dict.Set( key, value );
	}
	return false;
}

/*
================
Reachability_Special_WriteDict
================
*/
static bool Reachability_Special_WriteDict( idFile* fp, const idDict* dict )
{
	fp->WriteFloatString( "\n\t\t{\n" );
	if( dict != NULL )
	{
		for( int i = 0; i < dict->GetNumKeyVals(); i++ )
		{
			const idKeyValue* keyValue = dict->GetKeyVal( i );
			fp->WriteFloatString( "\t\t\t\"%s\" \"%s\"\n", keyValue->GetKey().c_str(), keyValue->GetValue().c_str() );
		}
	}
	fp->WriteFloatString( "\t\t}\n" );

	return true;
}

/*
================
Reachability_Special_ReadDict
================
*/
static bool Reachability_Special_ReadDict( idLexer& src, idDict& dict )
{
	idToken key, value;

	src.ExpectTokenString( "{" );
	while( src.ReadToken( &key ) )
	{
		if( key == "}" )
		{
			return true;
		}
		src.ExpectTokenType( TT_STRING, 0, &value );
		dict.Set( key, value );
	}
	return false;
}


/*
================
idAASFileLocal::WriteTextInternal
================
*/
bool idAASFileLocal::WriteTextInternal( const idStr& outFileName, unsigned int outCRC, bool reverseReachOrder, const char* basePath ) const
{
	int i, num;
	idFile* aasFile;
	idReachability* reach;

	common->Printf( "writing %s\n", outFileName.c_str() );

	aasFile = fileSystem->OpenFileWrite( outFileName, basePath );
	if( !aasFile )
	{
		common->Warning( "Error opening %s", outFileName.c_str() ); //puncho - TC1: let the builder clean up
		return false;
	}

	//puncho - TC1: checked completion, including abort on unwind.
	idFile_WriteBuffer bufferedFile;
	bufferedFile.Init( aasFile );
	aasFile = &bufferedFile;

	aasFile->WriteFloatString( "%s \"%s\"\n\n", AAS_FILEID, AAS_FILEVERSION );
	aasFile->WriteFloatString( "%u\n\n", outCRC );

	// write out the settings
	aasFile->WriteFloatString( "settings\n" );
	settings.WriteToFile( aasFile );

	// write out planes
	aasFile->WriteFloatString( "planes %d {\n", planeList.Num() );
	for( i = 0; i < planeList.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %f %f %f %f )\n", i,
								   planeList[i].Normal().x, planeList[i].Normal().y, planeList[i].Normal().z, planeList[i].Dist() );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out vertices
	aasFile->WriteFloatString( "vertices %d {\n", vertices.Num() );
	for( i = 0; i < vertices.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %f %f %f )\n", i, vertices[i].x, vertices[i].y, vertices[i].z );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out edges
	aasFile->WriteFloatString( "edges %d {\n", edges.Num() );
	for( i = 0; i < edges.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d %d )\n", i, edges[i].vertexNum[0], edges[i].vertexNum[1] );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out edgeIndex
	aasFile->WriteFloatString( "edgeIndex %d {\n", edgeIndex.Num() );
	for( i = 0; i < edgeIndex.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d )\n", i, edgeIndex[i] );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out faces
	aasFile->WriteFloatString( "faces %d {\n", faces.Num() );
	for( i = 0; i < faces.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d %d %d %d %d %d )\n", i, faces[i].planeNum, faces[i].flags,
								   faces[i].areas[0], faces[i].areas[1], faces[i].firstEdge, faces[i].numEdges );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out faceIndex
	aasFile->WriteFloatString( "faceIndex %d {\n", faceIndex.Num() );
	for( i = 0; i < faceIndex.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d )\n", i, faceIndex[i] );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out areas
	idList<idReachability*, TAG_AAS> revTemp;
	aasFile->WriteFloatString( "areas %d {\n", areas.Num() );
	for( i = 0; i < areas.Num(); i++ )
	{
		if( HasFlatReach() )
		{
			const uint32 begin = areaReachOffset[i];
			const uint32 end = areaReachOffset[i + 1];
			num = ( int )( end - begin );
			aasFile->WriteFloatString( "\t%d ( %d %d %d %d %d %d ) %d {\n", i, areas[i].flags, areas[i].contents,
									   areas[i].firstFace, areas[i].numFaces, areas[i].cluster, areas[i].clusterAreaNum, num );
			if( reverseReachOrder )
			{
				for( uint32 k = ( uint32 )num; k > 0; k-- )
				{
					const uint32 r = begin + k - 1;
					Reachability_WriteFlat( aasFile, reachHot[( int )r], reachCold[( int )r] );
					if( reachHot[( int )r].travelType == TFL_SPECIAL )
					{
						Reachability_Special_WriteDict( aasFile, GetReachSpecialDict( r ) );
					}
					aasFile->WriteFloatString( "\n" );
				}
			}
			else
			{
				for( uint32 r = begin; r < end; r++ )
				{
					Reachability_WriteFlat( aasFile, reachHot[( int )r], reachCold[( int )r] );
					if( reachHot[( int )r].travelType == TFL_SPECIAL )
					{
						Reachability_Special_WriteDict( aasFile, GetReachSpecialDict( r ) );
					}
					aasFile->WriteFloatString( "\n" );
				}
			}
		}
		else if( reverseReachOrder )
		{
			revTemp.SetNum( 0 );
			for( reach = areas[i].legacyReach; reach; reach = reach->next )
			{
				revTemp.Append( reach );
			}
			num = revTemp.Num();
			aasFile->WriteFloatString( "\t%d ( %d %d %d %d %d %d ) %d {\n", i, areas[i].flags, areas[i].contents,
									   areas[i].firstFace, areas[i].numFaces, areas[i].cluster, areas[i].clusterAreaNum, num );
			for( int k = num - 1; k >= 0; k-- )
			{
				reach = revTemp[k];
				Reachability_Write( aasFile, reach );
				switch( reach->travelType )
				{
					case TFL_SPECIAL:
						Reachability_Special_Write( aasFile, static_cast<idReachability_Special*>( reach ) );
						break;
				}
				aasFile->WriteFloatString( "\n" );
			}
		}
		else
		{
			for( num = 0, reach = areas[i].legacyReach; reach; reach = reach->next )
			{
				num++;
			}
			aasFile->WriteFloatString( "\t%d ( %d %d %d %d %d %d ) %d {\n", i, areas[i].flags, areas[i].contents,
									   areas[i].firstFace, areas[i].numFaces, areas[i].cluster, areas[i].clusterAreaNum, num );
			for( reach = areas[i].legacyReach; reach; reach = reach->next )
			{
				Reachability_Write( aasFile, reach );
				switch( reach->travelType )
				{
					case TFL_SPECIAL:
						Reachability_Special_Write( aasFile, static_cast<idReachability_Special*>( reach ) );
						break;
				}
				aasFile->WriteFloatString( "\n" );
			}
		}
		aasFile->WriteFloatString( "\t}\n" );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out nodes
	aasFile->WriteFloatString( "nodes %d {\n", nodes.Num() );
	for( i = 0; i < nodes.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d %d %d )\n", i, nodes[i].planeNum, nodes[i].children[0], nodes[i].children[1] );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out portals
	aasFile->WriteFloatString( "portals %d {\n", portals.Num() );
	for( i = 0; i < portals.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d %d %d %d %d )\n", i, portals[i].areaNum, portals[i].clusters[0],
								   portals[i].clusters[1], portals[i].clusterAreaNum[0], portals[i].clusterAreaNum[1] );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out portalIndex
	aasFile->WriteFloatString( "portalIndex %d {\n", portalIndex.Num() );
	for( i = 0; i < portalIndex.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d )\n", i, portalIndex[i] );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out clusters
	aasFile->WriteFloatString( "clusters %d {\n", clusters.Num() );
	for( i = 0; i < clusters.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d %d %d %d )\n", i, clusters[i].numAreas, clusters[i].numReachableAreas,
								   clusters[i].firstPortal, clusters[i].numPortals );
	}
	aasFile->WriteFloatString( "}\n" );

	// close file
	//puncho - TC1
	if( !bufferedFile.Close() )
	{
		common->Warning( "Error writing %s", outFileName.c_str() );
		return false;
	}

	common->Printf( "done.\n" );

	return true;
}

/*
================
idAASFileLocal::DumpText
================
*/
bool idAASFileLocal::DumpText( const idStr& outFileName ) const
{
	return WriteTextInternal( outFileName, crc, reachesNormalized, "fs_savepath" );
}

/*
================
idAASFileLocal::Write
================
*/
bool idAASFileLocal::Write( const idStr& fileName, unsigned int mapFileCRC )
{
	common->Printf( "[Write AAS]\n" );

	name = fileName;
	crc = mapFileCRC;

	return WriteTextInternal( fileName, mapFileCRC, reachesNormalized );
}



/*
================
idAASFileLocal::ParseIndex
================
*/
bool idAASFileLocal::ParseIndex( idLexer& src, idList<aasIndex_t>& indexes )
{
	int numIndexes, i;
	aasIndex_t index;

	numIndexes = src.ParseInt();
	if( numIndexes < 0 )
	{
		return false;
	}
	indexes.Resize( numIndexes );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numIndexes; i++ )
	{
		src.ParseInt();
		src.ExpectTokenString( "(" );
		index = src.ParseInt();
		src.ExpectTokenString( ")" );
		indexes.Append( index );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}

/*
================
idAASFileLocal::ParsePlanes
================
*/
bool idAASFileLocal::ParsePlanes( idLexer& src )
{
	int numPlanes, i;
	idPlane plane;
	idVec4 vec;

	numPlanes = src.ParseInt();
	if( numPlanes < 0 )
	{
		return false;
	}
	planeList.Resize( numPlanes );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numPlanes; i++ )
	{
		src.ParseInt();
		if( !src.Parse1DMatrix( 4, vec.ToFloatPtr() ) )
		{
			return false;
		}
		plane.SetNormal( vec.ToVec3() );
		plane.SetDist( vec[3] );
		planeList.Append( plane );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}

/*
================
idAASFileLocal::ParseVertices
================
*/
bool idAASFileLocal::ParseVertices( idLexer& src )
{
	int numVertices, i;
	idVec3 vec;

	numVertices = src.ParseInt();
	if( numVertices < 0 )
	{
		return false;
	}
	vertices.Resize( numVertices );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numVertices; i++ )
	{
		src.ParseInt();
		if( !src.Parse1DMatrix( 3, vec.ToFloatPtr() ) )
		{
			return false;
		}
		vertices.Append( vec );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}

/*
================
idAASFileLocal::ParseEdges
================
*/
bool idAASFileLocal::ParseEdges( idLexer& src )
{
	int numEdges, i;
	aasEdge_t edge;

	numEdges = src.ParseInt();
	if( numEdges < 0 )
	{
		return false;
	}
	edges.Resize( numEdges );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numEdges; i++ )
	{
		memset( &edge, 0, sizeof( edge ) );
		src.ParseInt();
		src.ExpectTokenString( "(" );
		edge.vertexNum[0] = src.ParseInt();
		edge.vertexNum[1] = src.ParseInt();
		src.ExpectTokenString( ")" );
		edges.Append( edge );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}

/*
================
idAASFileLocal::ParseFaces
================
*/
bool idAASFileLocal::ParseFaces( idLexer& src )
{
	int numFaces, i;
	aasFace_t face;

	numFaces = src.ParseInt();
	if( numFaces < 0 )
	{
		return false;
	}
	faces.Resize( numFaces );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numFaces; i++ )
	{
		memset( &face, 0, sizeof( face ) );
		src.ParseInt();
		src.ExpectTokenString( "(" );
		face.planeNum = src.ParseInt();
		face.flags = src.ParseInt();
		face.areas[0] = src.ParseInt();
		face.areas[1] = src.ParseInt();
		face.firstEdge = src.ParseInt();
		face.numEdges = src.ParseInt();
		src.ExpectTokenString( ")" );
		faces.Append( face );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}

/*
================
idAASFileLocal::ParseReachabilities
================
*/
bool idAASFileLocal::ParseReachabilities( idLexer& src, int areaNum, bool useFlat, bool buildLegacy )
{
	int num, j;
	aasArea_t* area;
	idReachability reach, *newReach;
	idReachability_Special* special;
	const bool census = unlikely( aasLoadCensus.GetBool() );
	const uint64 startUs = census ? Sys_Microseconds() : 0;
	uint64 heapBytes = 0;

	area = &areas[areaNum];
	area->legacyReach = NULL;
	area->legacyRevReach = NULL;
	area->travelFlags = AreaContentsTravelFlags( areaNum );

	num = src.ParseInt();
	if( num < 0 || num > 0xFFFF )
	{
		src.Error( "idAASFileLocal::ParseReachabilities: area %d has %d reachabilities (max 65535)", areaNum, num );
		return false;
	}
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}

	if( useFlat )
	{
		const uint32 base = areaReachOffset[areaNum];
		if( ( uint64 )base + ( uint64 )num > ( uint64 )INT_MAX )
		{
			src.Error( "idAASFileLocal::ParseReachabilities: total reachability count exceeds INT_MAX at area %d", areaNum );
			return false;
		}
		const int needed = ( int )( base + ( uint32 )num );
		if( needed > reachHot.NumAllocated() )
		{
			int newCap = Max( 1024, reachHot.NumAllocated() );
			while( newCap < needed )
			{
				if( newCap > INT_MAX / 2 )
				{
					newCap = needed;
					break;
				}
				newCap *= 2;
			}
			reachHot.Resize( newCap );
			reachCold.Resize( newCap );
		}
		reachHot.SetNum( needed );
		reachCold.SetNum( needed );

		const int specialStart = specialReaches.Num();

		for( j = 0; j < num; j++ )
		{
			memset( static_cast<void*>( &reach ), 0, sizeof( reach ) );
			Reachability_Read( src, &reach );

			const uint32 ord = ( uint32 )( num - 1 - j );
			const uint32 reachId = base + ord;

			aasReachHot_t& hot = reachHot[( int )reachId];
			hot.travelType = reach.travelType;
			hot.toAreaNum = reach.toAreaNum;
			hot.fromAreaNum = areaNum;
			hot.travelTime = reach.travelTime;
			hot.number = ( uint16 )ord;

			aasReachCold_t& cold = reachCold[( int )reachId];
			cold.start = reach.start;
			cold.end = reach.end;
			cold.edgeNum = reach.edgeNum;

			int specialIdx = -1;
			if( reach.travelType == TFL_SPECIAL )
			{
				specialIdx = specialReaches.Num();
				aasReachSpecial_t& sp = specialReaches.Alloc();
				sp.reachId = reachId;
				Reachability_Special_ReadDict( src, sp.dict );
			}

			if( buildLegacy )
			{
				if( ( reach.travelType & TFL_SPECIAL ) != 0 )
				{
					newReach = special = new( TAG_AAS ) idReachability_Special();
					if( specialIdx >= 0 )
					{
						special->dict = specialReaches[specialIdx].dict;
					}
				}
				else
				{
					newReach = new( TAG_AAS ) idReachability();
				}
				newReach->CopyBase( reach );
				newReach->fromAreaNum = areaNum;
				newReach->next = area->legacyReach;
				area->legacyReach = newReach;
			}
		}

		// Reverse this area's specialReaches slice in place so specialReaches is globally strictly ascending by reachId
		const int specialEnd = specialReaches.Num();
		for( int lo = specialStart, hi = specialEnd - 1; lo < hi; lo++, hi-- )
		{
			const uint32 tmpId = specialReaches[lo].reachId;
			specialReaches[lo].reachId = specialReaches[hi].reachId;
			specialReaches[hi].reachId = tmpId;

			idDict tmpDict;
			tmpDict.TransferKeyValues( specialReaches[lo].dict );
			specialReaches[lo].dict.TransferKeyValues( specialReaches[hi].dict );
			specialReaches[hi].dict.TransferKeyValues( tmpDict );
		}

		areaReachOffset[areaNum + 1] = base + ( uint32 )num;
	}
	else
	{
		for( j = 0; j < num; j++ )
		{
			memset( static_cast<void*>( &reach ), 0, sizeof( reach ) );
			Reachability_Read( src, &reach );
			//puncho start - R2 router review: the kind of object follows the special bit, as the two deletes do
			// (the destructor and DeleteReachabilities). The dictionary is read where the writer writes one, for
			// the value TFL_SPECIAL alone, so the file format is as it was.
			if( ( reach.travelType & TFL_SPECIAL ) != 0 )
			{
				newReach = special = new( TAG_AAS ) idReachability_Special();
				if( reach.travelType == TFL_SPECIAL )
				{
					Reachability_Special_Read( src, special );
				}
				if( census )
				{
					heapBytes += ( uint64 )sizeof( idReachability_Special );
				}
			}
			else
			{
				newReach = new( TAG_AAS ) idReachability();
				if( census )
				{
					heapBytes += ( uint64 )sizeof( idReachability );
				}
			}
			//puncho end - R2 router review
			newReach->CopyBase( reach );
			newReach->fromAreaNum = areaNum;
			newReach->next = area->legacyReach;
			area->legacyReach = newReach;
		}
	}

	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}

	if( census )
	{
		const uint64 endUs = Sys_Microseconds();
		g_aasLoadCensus.parseReachUs += ( endUs > startUs ) ? ( endUs - startUs ) : 0;
		g_aasLoadCensus.numReach += ( uint64 )num;
		if( !useFlat )
		{
			g_aasLoadCensus.reachHeapBytesEst += heapBytes;
		}
	}
	return true;
}


/*
================
idAASFileLocal::ParseAreas
================
*/
bool idAASFileLocal::ParseAreas( idLexer& src )
{
	int numAreas, i;
	aasArea_t area;
	const bool useFlat = aas_flatReach.GetBool();
	const bool verify = useFlat && AAS_FlatReachVerifyEnabled();

	ClearFlatReachabilities();

	if( areas.Num() > 0 )
	{
		src.Error( "idAASFileLocal::ParseAreas: duplicate areas block" );
		return false;
	}

	numAreas = src.ParseInt();
	if( numAreas < 0 )
	{
		src.Error( "idAASFileLocal::ParseAreas: negative area count %d", numAreas );
		return false;
	}
	areas.Resize( numAreas );
	if( useFlat )
	{
		areaReachOffset.Resize( numAreas + 1 );
		areaReachOffset.SetNum( numAreas + 1 );
		areaReachOffset[0] = 0;
		const int initialReachCap = Max( 1024, ( numAreas > ( INT_MAX / 4 ) ) ? INT_MAX : ( numAreas * 4 ) );
		reachHot.Resize( initialReachCap );
		reachCold.Resize( initialReachCap );
	}
	if( !src.ExpectTokenString( "{" ) )
	{
		if( useFlat )
		{
			ClearFlatReachabilities();
		}
		return false;
	}
	for( i = 0; i < numAreas; i++ )
	{
		memset( static_cast<void*>( &area ), 0, sizeof( area ) );
		src.ParseInt();
		src.ExpectTokenString( "(" );
		area.flags = src.ParseInt();
		area.contents = src.ParseInt();
		area.firstFace = src.ParseInt();
		area.numFaces = src.ParseInt();
		area.cluster = src.ParseInt();
		area.clusterAreaNum = src.ParseInt();
		area.legacyReach = NULL;
		area.legacyRevReach = NULL;
		src.ExpectTokenString( ")" );
		areas.Append( area );
		if( !ParseReachabilities( src, i, useFlat, !useFlat || verify ) )
		{
			if( useFlat )
			{
				ClearFlatReachabilities();
			}
			return false;
		}
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		if( useFlat )
		{
			ClearFlatReachabilities();
		}
		return false;
	}

	//puncho start - R2 widening: a reachability's target is used as an index by LinkReversedReachability and
	// by the routing; a number outside the file's areas is refused here
	if( useFlat )
	{
		for( int r = 0; r < reachHot.Num(); r++ )
		{
			const aasReachHot_t& hot = reachHot[r];
			if( hot.toAreaNum < 0 || hot.toAreaNum >= areas.Num() )
			{
				src.Error( "idAASFileLocal::ParseAreas: area %d has a reachability to area %d, the file has %d areas", hot.fromAreaNum, hot.toAreaNum, areas.Num() );
				ClearFlatReachabilities();
				return false;
			}
		}
	}
	else
	{
		for( i = 0; i < areas.Num(); i++ )
		{
			for( const idReachability* reach = areas[i].legacyReach; reach; reach = reach->next )
			{
				if( reach->toAreaNum < 0 || reach->toAreaNum >= areas.Num() )
				{
					src.Error( "idAASFileLocal::ParseAreas: area %d has a reachability to area %d, the file has %d areas", i, reach->toAreaNum, areas.Num() );
					return false;
				}
			}
		}
	}
	//puncho end - R2 widening

	if( useFlat )
	{
		reachHot.Condense();
		reachCold.Condense();
		specialReaches.Condense();
		BuildReverseReachCSR();
		flatReachBuilt = true;
#if !defined( ID_RETAIL )
		if( verify )
		{
			const uint64 savedLinkUs = g_aasLoadCensus.linkRevReachUs;
			LinkReversedReachability();
			g_aasLoadCensus.linkRevReachUs = savedLinkUs;
			legacyReachBuilt = true;
			VerifyFlatReachAgainstLegacy();
		}
#endif
	}
	else
	{
		LinkReversedReachability();
		legacyReachBuilt = true;
	}

	return true;
}

/*
================
idAASFileLocal::ParseNodes
================
*/
bool idAASFileLocal::ParseNodes( idLexer& src )
{
	int numNodes, i;
	aasNode_t node;

	numNodes = src.ParseInt();
	if( numNodes < 0 )
	{
		return false;
	}
	nodes.Resize( numNodes );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numNodes; i++ )
	{
		memset( &node, 0, sizeof( node ) );
		src.ParseInt();
		src.ExpectTokenString( "(" );
		node.planeNum = src.ParseInt();
		node.children[0] = src.ParseInt();
		node.children[1] = src.ParseInt();
		src.ExpectTokenString( ")" );
		nodes.Append( node );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}

/*
================
idAASFileLocal::ParsePortals
================
*/
bool idAASFileLocal::ParsePortals( idLexer& src )
{
	int numPortals, i;
	aasPortal_t portal;

	numPortals = src.ParseInt();
	if( numPortals < 0 )
	{
		return false;
	}
	portals.Resize( numPortals );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numPortals; i++ )
	{
		memset( &portal, 0, sizeof( portal ) );
		src.ParseInt();
		src.ExpectTokenString( "(" );
		portal.areaNum = src.ParseInt();
		portal.clusters[0] = src.ParseInt();
		portal.clusters[1] = src.ParseInt();
		portal.clusterAreaNum[0] = src.ParseInt();
		portal.clusterAreaNum[1] = src.ParseInt();
		src.ExpectTokenString( ")" );
		portals.Append( portal );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}

/*
================
idAASFileLocal::ParseClusters
================
*/
bool idAASFileLocal::ParseClusters( idLexer& src )
{
	int numClusters, i;
	aasCluster_t cluster;

	numClusters = src.ParseInt();
	if( numClusters < 0 )
	{
		return false;
	}
	clusters.Resize( numClusters );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numClusters; i++ )
	{
		memset( &cluster, 0, sizeof( cluster ) );
		src.ParseInt();
		src.ExpectTokenString( "(" );
		cluster.numAreas = src.ParseInt();
		cluster.numReachableAreas = src.ParseInt();
		cluster.firstPortal = src.ParseInt();
		cluster.numPortals = src.ParseInt();
		src.ExpectTokenString( ")" );
		clusters.Append( cluster );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}


/*
================
idAASFileLocal::LoadText
================
*/
bool idAASFileLocal::LoadText( const idStr& fileName, unsigned int mapFileCRC )
{
	idLexer src( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGESCAPECHARS | LEXFL_NOSTRINGCONCAT | LEXFL_ALLOWPATHNAMES );
	idToken token;
	int depth;
	unsigned int c;
	const bool census = unlikely( aasLoadCensus.GetBool() );
	const uint64 loadStartUs = census ? Sys_Microseconds() : 0;

	idStr canonical = fileName;
	canonical.IStripTrailingOnce( ".baas" );
	name = canonical;
	crc = mapFileCRC;
	loadedPath.Empty();
	loadedBinary = false;

	common->Printf( "[Load AAS]\n" );
	common->Printf( "loading %s\n", name.c_str() );

	if( !src.LoadFile( name ) )
	{
		return false;
	}
	fileTime = src.GetFileTime();	//puncho - R2 router review: the time of the file that was read

	if( !src.ExpectTokenString( AAS_FILEID ) )
	{
		common->Warning( "Not an AAS file: '%s'", name.c_str() );
		return false;
	}

	if( !src.ReadToken( &token ) || token != AAS_FILEVERSION )
	{
		common->Warning( "AAS file '%s' has version %s instead of %s", name.c_str(), token.c_str(), AAS_FILEVERSION );
		return false;
	}

	if( !src.ExpectTokenType( TT_NUMBER, TT_INTEGER, &token ) )
	{
		common->Warning( "AAS file '%s' has no map file CRC", name.c_str() );
		return false;
	}

	c = token.GetUnsignedLongValue();
	if( mapFileCRC && c != mapFileCRC )
	{
		common->Warning( "AAS file '%s' is out of date", name.c_str() );
		return false;
	}
	crc = c;

	// clear the file in memory
	Clear();
	if( census )
	{
		g_aasLoadCensus = {};
	}

	// parse the file
	while( 1 )
	{
		if( !src.ReadToken( &token ) )
		{
			break;
		}

		if( token == "settings" )
		{
			if( !settings.FromParser( src ) )
			{
				return false;
			}
		}
		else if( token == "planes" )
		{
			if( !ParsePlanes( src ) )
			{
				return false;
			}
		}
		else if( token == "vertices" )
		{
			if( !ParseVertices( src ) )
			{
				return false;
			}
		}
		else if( token == "edges" )
		{
			if( !ParseEdges( src ) )
			{
				return false;
			}
		}
		else if( token == "edgeIndex" )
		{
			if( !ParseIndex( src, edgeIndex ) )
			{
				return false;
			}
		}
		else if( token == "faces" )
		{
			if( !ParseFaces( src ) )
			{
				return false;
			}
		}
		else if( token == "faceIndex" )
		{
			if( !ParseIndex( src, faceIndex ) )
			{
				return false;
			}
		}
		else if( token == "areas" )
		{
			if( !ParseAreas( src ) )
			{
				return false;
			}
		}
		else if( token == "nodes" )
		{
			if( !ParseNodes( src ) )
			{
				return false;
			}
		}
		else if( token == "portals" )
		{
			if( !ParsePortals( src ) )
			{
				return false;
			}
		}
		else if( token == "portalIndex" )
		{
			if( !ParseIndex( src, portalIndex ) )
			{
				return false;
			}
		}
		else if( token == "clusters" )
		{
			if( !ParseClusters( src ) )
			{
				return false;
			}
		}
		else
		{
			src.Error( "idAASFileLocal::Load: bad token \"%s\"", token.c_str() );
			return false;
		}
	}

	FinishAreas();

	depth = ( nodes.Num() > 1 ) ? MaxTreeDepth() : 0;
	if( depth > MAX_AAS_TREE_DEPTH )
	{
		src.Error( "idAASFileLocal::Load: tree depth = %d", depth );
	}

	loadedPath = canonical;
	loadedBinary = false;
	bakedRuntimeFixes = aas_runtimeFixes.GetBool();
	reachesNormalized = true;
	sectionsCRC32 = 0;
	propBakeCRC = 0;
	contentHash64 = ComputeContentHash64();

	common->UpdateLevelLoadPacifier();

	common->Printf( "done.\n" );

	if( census )
	{
		if( flatReachBuilt )
		{
			uint64 flatBytes = ( uint64 )areaReachOffset.Allocated()
							 + ( uint64 )reachHot.Allocated()
							 + ( uint64 )revReachOffset.Allocated()
							 + ( uint64 )revReachHot.Allocated()
							 + ( uint64 )reachCold.Allocated()
							 + ( uint64 )specialReaches.Allocated();
			for( int k = 0; k < specialReaches.Num(); k++ )
			{
				flatBytes += ( uint64 )specialReaches[k].dict.Allocated();
			}
			g_aasLoadCensus.reachHeapBytesEst = flatBytes;
		}
		const uint64 loadEndUs = Sys_Microseconds();
		g_aasLoadCensus.parseTotalUs = ( loadEndUs > loadStartUs ) ? ( loadEndUs - loadStartUs ) : 0;
		g_aasLoadCensus.numAreas = ( uint64 )areas.Num();
		common->Printf( "aasLoadCensus [load]: %s parseTotalUs=%llu parseReachUs=%llu linkRevReachUs=%llu finishAreasUs=%llu numAreas=%llu numReach=%llu reachHeapBytesEst=%llu (%.2f MB)\n",
						name.c_str(),
						( unsigned long long )g_aasLoadCensus.parseTotalUs,
						( unsigned long long )g_aasLoadCensus.parseReachUs,
						( unsigned long long )g_aasLoadCensus.linkRevReachUs,
						( unsigned long long )g_aasLoadCensus.finishAreasUs,
						( unsigned long long )g_aasLoadCensus.numAreas,
						( unsigned long long )g_aasLoadCensus.numReach,
						( unsigned long long )g_aasLoadCensus.reachHeapBytesEst,
						( double )g_aasLoadCensus.reachHeapBytesEst / ( 1024.0 * 1024.0 ) );
	}

	return true;
}
