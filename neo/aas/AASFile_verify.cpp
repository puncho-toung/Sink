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
#include "../idlib/hashing/FNV64.h"

/*
================
RoundFloatLikeASCIIText

Rounds a float exactly like idFile::WriteFloatString ("%1.10f" + strip trailing '0'/'.')
followed by idLexer::ParseFloat / idToken::NumberValue, with zero heap allocations.
================
*/
static float RoundFloatLikeASCIIText( float v )
{
	if( IEEE_FLT_IS_INF_NAN( v ) )
	{
		return v;
	}
	char buf[128];
	const double dv = ( double )v;
	const int written = idStr::snPrintf( buf, sizeof( buf ), "%1.10f", dv );
	if( written < 0 || written >= ( int )sizeof( buf ) )
	{
		return v;
	}
	if( strchr( buf, '.' ) != NULL )
	{
		size_t len = strlen( buf );
		while( len > 0 && buf[len - 1] == '0' )
		{
			len--;
		}
		if( len > 0 && buf[len - 1] == '.' )
		{
			len--;
		}
		buf[len] = '\0';
	}
	const char* p = buf;
	bool neg = false;
	if( *p == '-' )
	{
		neg = true;
		p++;
	}
	else if( *p == '+' )
	{
		p++;
	}
	double floatvalue = 0.0;
	while( *p && *p != '.' && *p != 'e' && *p != 'E' )
	{
		floatvalue = floatvalue * 10.0 + ( double )( *p - '0' );
		p++;
	}
	if( *p == '.' )
	{
		p++;
		double m = 0.1;
		for( ; *p && *p != 'e' && *p != 'E'; p++ )
		{
			floatvalue = floatvalue + ( double )( *p - '0' ) * m;
			m *= 0.1;
		}
	}
	const float out = ( float )floatvalue;
	return neg ? -out : out;
}

static void RoundVec3LikeASCIIText( idVec3& v )
{
	v.x = RoundFloatLikeASCIIText( v.x );
	v.y = RoundFloatLikeASCIIText( v.y );
	v.z = RoundFloatLikeASCIIText( v.z );
}

static uint64 HashDict64( uint64 h, const idDict* dict )
{
	const uint32 kvCount = ( dict != NULL ) ? ( uint32 )dict->GetNumKeyVals() : 0u;
	h = FNV64_UpdateU32( h, kvCount );
	for( uint32 k = 0; k < kvCount; k++ )
	{
		const idKeyValue* kv = dict->GetKeyVal( ( int )k );
		const uint32 kLen = ( uint32 )kv->GetKey().Length();
		const uint32 vLen = ( uint32 )kv->GetValue().Length();
		const char* keyStr = kv->GetKey().c_str();
		h = FNV64_UpdateU32( h, kLen );
		for( uint32 j = 0; j < kLen; j++ )
		{
			unsigned char ch = ( unsigned char )keyStr[j];
			if( ch >= 'A' && ch <= 'Z' )
			{
				ch = ( unsigned char )( ch + ( 'a' - 'A' ) );
			}
			h = FNV64_Update( h, &ch, 1 );
		}
		h = FNV64_UpdateU32( h, vLen );
		h = FNV64_Update( h, kv->GetValue().c_str(), ( size_t )vLen );
	}
	return h;
}

static bool DictsEqual( const idDict* da, const idDict* db, idStr& outDiff, int areaNum, uint32 ord )
{
	const int nA = ( da != NULL ) ? da->GetNumKeyVals() : 0;
	const int nB = ( db != NULL ) ? db->GetNumKeyVals() : 0;
	if( nA != nB )
	{
		outDiff.Format( "area %d reach %u special dict count %d != %d", areaNum, ord, nA, nB );
		return false;
	}
	for( int k = 0; k < nA; k++ )
	{
		const idKeyValue* kva = da->GetKeyVal( k );
		const idKeyValue* kvb = db->GetKeyVal( k );
		if( idStr::Icmp( kva->GetKey().c_str(), kvb->GetKey().c_str() ) != 0 ||
				idStr::Cmp( kva->GetValue().c_str(), kvb->GetValue().c_str() ) != 0 )
		{
			outDiff.Format( "area %d reach %u special dict[%d] ('%s'='%s' vs '%s'='%s')",
							areaNum, ord, k,
							kva->GetKey().c_str(), kva->GetValue().c_str(),
							kvb->GetKey().c_str(), kvb->GetValue().c_str() );
			return false;
		}
	}
	return true;
}

static bool Vec3BitEqual( const idVec3& a, const idVec3& b )
{
	return memcmp( a.ToFloatPtr(), b.ToFloatPtr(), 3 * sizeof( float ) ) == 0;
}

static bool FloatBitEqual( float a, float b )
{
	return memcmp( &a, &b, sizeof( float ) ) == 0;
}

uint64 AASFile_ComputeContentHash64(
	unsigned int crc,
	const idAASSettings& settings,
	const idPlaneSet& planeList,
	const idList<aasVertex_t, TAG_AAS>& vertices,
	const idList<aasEdge_t, TAG_AAS>& edges,
	const idList<aasIndex_t, TAG_AAS>& edgeIndex,
	const idList<aasFace_t, TAG_AAS>& faces,
	const idList<aasIndex_t, TAG_AAS>& faceIndex,
	const idList<aasArea_t, TAG_AAS>& areas,
	const idList<aasNode_t, TAG_AAS>& nodes,
	const idList<aasPortal_t, TAG_AAS>& portals,
	const idList<aasIndex_t, TAG_AAS>& portalIndex,
	const idList<aasCluster_t, TAG_AAS>& clusters,
	bool hasFlatReach,
	const idList<uint32, TAG_AAS>& areaReachOffset,
	const idList<aasReachHot_t, TAG_AAS>& reachHot,
	const idList<aasReachCold_t, TAG_AAS>& reachCold,
	const idAASFileLocal* self )
{
	uint64_t h = FNV64_Init();

	h = FNV64_UpdateU32( h, ( uint32 )crc );
	h = FNV64_UpdateU32( h, settings.ComputeHash32() );

	const int32 numBoxes = Min( Max( settings.numBoundingBoxes, 0 ), MAX_AAS_BOUNDING_BOXES );
	h = FNV64_UpdateI32( h, numBoxes );
	for( int32 i = 0; i < numBoxes; i++ )
	{
		for( int b = 0; b < 2; b++ )
		{
			h = FNV64_UpdateFloat( h, settings.boundingBoxes[i][b].x );
			h = FNV64_UpdateFloat( h, settings.boundingBoxes[i][b].y );
			h = FNV64_UpdateFloat( h, settings.boundingBoxes[i][b].z );
		}
	}
	h = FNV64_UpdateU8( h, settings.usePatches ? 1u : 0u );
	h = FNV64_UpdateU8( h, settings.writeBrushMap ? 1u : 0u );
	h = FNV64_UpdateU8( h, settings.playerFlood ? 1u : 0u );
	h = FNV64_UpdateU8( h, settings.allowSwimReachabilities ? 1u : 0u );
	h = FNV64_UpdateU8( h, settings.allowFlyReachabilities ? 1u : 0u );

	const int32 extLen = settings.fileExtension.Length();
	h = FNV64_UpdateI32( h, extLen );
	h = FNV64_Update( h, settings.fileExtension.c_str(), ( size_t )extLen );

	h = FNV64_UpdateFloat( h, settings.gravity.x );
	h = FNV64_UpdateFloat( h, settings.gravity.y );
	h = FNV64_UpdateFloat( h, settings.gravity.z );
	h = FNV64_UpdateFloat( h, settings.maxStepHeight );
	h = FNV64_UpdateFloat( h, settings.maxBarrierHeight );
	h = FNV64_UpdateFloat( h, settings.maxWaterJumpHeight );
	h = FNV64_UpdateFloat( h, settings.maxFallHeight );
	h = FNV64_UpdateFloat( h, settings.minFloorCos );
	h = FNV64_UpdateI32( h, ( int32 )settings.tt_barrierJump );
	h = FNV64_UpdateI32( h, ( int32 )settings.tt_startCrouching );
	h = FNV64_UpdateI32( h, ( int32 )settings.tt_waterJump );
	h = FNV64_UpdateI32( h, ( int32 )settings.tt_startWalkOffLedge );

	h = FNV64_UpdateI32( h, planeList.Num() );
	for( int i = 0; i < planeList.Num(); i++ )
	{
		h = FNV64_UpdateFloat( h, planeList[i].Normal().x );
		h = FNV64_UpdateFloat( h, planeList[i].Normal().y );
		h = FNV64_UpdateFloat( h, planeList[i].Normal().z );
		h = FNV64_UpdateFloat( h, planeList[i].Dist() );
	}

	h = FNV64_UpdateI32( h, vertices.Num() );
	for( int i = 0; i < vertices.Num(); i++ )
	{
		h = FNV64_UpdateFloat( h, vertices[i].x );
		h = FNV64_UpdateFloat( h, vertices[i].y );
		h = FNV64_UpdateFloat( h, vertices[i].z );
	}

	h = FNV64_UpdateI32( h, edges.Num() );
	for( int i = 0; i < edges.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, edges[i].vertexNum[0] );
		h = FNV64_UpdateI32( h, edges[i].vertexNum[1] );
	}

	h = FNV64_UpdateI32( h, edgeIndex.Num() );
	for( int i = 0; i < edgeIndex.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, edgeIndex[i] );
	}

	h = FNV64_UpdateI32( h, faces.Num() );
	for( int i = 0; i < faces.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, faces[i].planeNum );
		h = FNV64_UpdateI32( h, ( int32 )faces[i].flags );
		h = FNV64_UpdateI32( h, faces[i].areas[0] );
		h = FNV64_UpdateI32( h, faces[i].areas[1] );
		h = FNV64_UpdateI32( h, faces[i].firstEdge );
		h = FNV64_UpdateI32( h, faces[i].numEdges );
	}

	h = FNV64_UpdateI32( h, faceIndex.Num() );
	for( int i = 0; i < faceIndex.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, faceIndex[i] );
	}

	h = FNV64_UpdateI32( h, areas.Num() );
	for( int a = 0; a < areas.Num(); a++ )
	{
		h = FNV64_UpdateI32( h, ( int32 )areas[a].flags );
		h = FNV64_UpdateI32( h, ( int32 )areas[a].contents );
		h = FNV64_UpdateI32( h, areas[a].firstFace );
		h = FNV64_UpdateI32( h, areas[a].numFaces );
		h = FNV64_UpdateI32( h, areas[a].cluster );
		h = FNV64_UpdateI32( h, areas[a].clusterAreaNum );

		if( hasFlatReach && areaReachOffset.Num() == areas.Num() + 1 )
		{
			const uint32 begin = areaReachOffset[a];
			const uint32 end = areaReachOffset[a + 1];
			const uint32 count = end - begin;
			h = FNV64_UpdateU32( h, count );
			for( uint32 r = begin; r < end; r++ )
			{
				const aasReachHot_t& hot = reachHot[( int )r];
				const aasReachCold_t& cold = reachCold[( int )r];
				h = FNV64_UpdateI32( h, hot.travelType );
				h = FNV64_UpdateI32( h, hot.toAreaNum );
				h = FNV64_UpdateI32( h, a );
				h = FNV64_UpdateU16( h, hot.travelTime );
				h = FNV64_UpdateU16( h, ( uint16 )( r - begin ) );
				h = FNV64_UpdateFloat( h, cold.start.x );
				h = FNV64_UpdateFloat( h, cold.start.y );
				h = FNV64_UpdateFloat( h, cold.start.z );
				h = FNV64_UpdateFloat( h, cold.end.x );
				h = FNV64_UpdateFloat( h, cold.end.y );
				h = FNV64_UpdateFloat( h, cold.end.z );
				h = FNV64_UpdateI32( h, cold.edgeNum );
				if( hot.travelType == TFL_SPECIAL )
				{
					h = HashDict64( h, self->GetReachSpecialDict( r ) );
				}
			}
		}
		else
		{
			uint32 count = 0;
			for( const idReachability* reach = areas[a].legacyReach; reach != NULL; reach = reach->next )
			{
				count++;
			}
			h = FNV64_UpdateU32( h, count );
			uint32 ord = 0;
			for( const idReachability* reach = areas[a].legacyReach; reach != NULL; reach = reach->next, ord++ )
			{
				h = FNV64_UpdateI32( h, reach->travelType );
				h = FNV64_UpdateI32( h, reach->toAreaNum );
				h = FNV64_UpdateI32( h, a );
				h = FNV64_UpdateU16( h, ( uint16 )reach->travelTime );
				h = FNV64_UpdateU16( h, ( uint16 )ord );
				h = FNV64_UpdateFloat( h, reach->start.x );
				h = FNV64_UpdateFloat( h, reach->start.y );
				h = FNV64_UpdateFloat( h, reach->start.z );
				h = FNV64_UpdateFloat( h, reach->end.x );
				h = FNV64_UpdateFloat( h, reach->end.y );
				h = FNV64_UpdateFloat( h, reach->end.z );
				h = FNV64_UpdateI32( h, reach->edgeNum );
				if( reach->travelType == TFL_SPECIAL )
				{
					h = HashDict64( h, &static_cast<const idReachability_Special*>( reach )->dict );
				}
			}
		}
	}

	h = FNV64_UpdateI32( h, nodes.Num() );
	for( int i = 0; i < nodes.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, nodes[i].planeNum );
		h = FNV64_UpdateI32( h, nodes[i].children[0] );
		h = FNV64_UpdateI32( h, nodes[i].children[1] );
	}

	h = FNV64_UpdateI32( h, portals.Num() );
	for( int i = 0; i < portals.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, portals[i].areaNum );
		h = FNV64_UpdateI32( h, portals[i].clusters[0] );
		h = FNV64_UpdateI32( h, portals[i].clusters[1] );
		h = FNV64_UpdateI32( h, portals[i].clusterAreaNum[0] );
		h = FNV64_UpdateI32( h, portals[i].clusterAreaNum[1] );
	}

	h = FNV64_UpdateI32( h, portalIndex.Num() );
	for( int i = 0; i < portalIndex.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, portalIndex[i] );
	}

	h = FNV64_UpdateI32( h, clusters.Num() );
	for( int i = 0; i < clusters.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, clusters[i].numAreas );
		h = FNV64_UpdateI32( h, clusters[i].numReachableAreas );
		h = FNV64_UpdateI32( h, clusters[i].firstPortal );
		h = FNV64_UpdateI32( h, clusters[i].numPortals );
	}

	return ( uint64 )h;
}

/*
================
idAASFileLocal::ComputeContentHash64
================
*/
uint64 idAASFileLocal::ComputeContentHash64() const
{
	return AASFile_ComputeContentHash64(
			   crc,
			   settings,
			   planeList,
			   vertices,
			   edges,
			   edgeIndex,
			   faces,
			   faceIndex,
			   areas,
			   nodes,
			   portals,
			   portalIndex,
			   clusters,
			   HasFlatReach(),
			   areaReachOffset,
			   reachHot,
			   reachCold,
			   this );
}

/*
================
idAASFileLocal::NormalizeToReloadedState
================
*/
void idAASFileLocal::NormalizeToReloadedState( const idStr& canonicalName, unsigned int mapFileCRC )
{
	name = canonicalName;
	crc = mapFileCRC;
	settings.noOptimize = false;

	const int numBoxes = Min( Max( settings.numBoundingBoxes, 0 ), MAX_AAS_BOUNDING_BOXES );
	settings.numBoundingBoxes = numBoxes;
	for( int k = 0; k < numBoxes; k++ )
	{
		RoundVec3LikeASCIIText( settings.boundingBoxes[k][0] );
		RoundVec3LikeASCIIText( settings.boundingBoxes[k][1] );
	}
	for( int k = numBoxes; k < MAX_AAS_BOUNDING_BOXES; k++ )
	{
		settings.boundingBoxes[k].Zero();
	}

	RoundVec3LikeASCIIText( settings.gravity );
	settings.gravityDir = settings.gravity;
	settings.gravityValue = settings.gravityDir.Normalize();
	settings.invGravityDir = -settings.gravityDir;

	settings.maxStepHeight = RoundFloatLikeASCIIText( settings.maxStepHeight );
	settings.maxBarrierHeight = RoundFloatLikeASCIIText( settings.maxBarrierHeight );
	settings.maxWaterJumpHeight = RoundFloatLikeASCIIText( settings.maxWaterJumpHeight );
	settings.maxFallHeight = RoundFloatLikeASCIIText( settings.maxFallHeight );
	settings.minFloorCos = RoundFloatLikeASCIIText( settings.minFloorCos );

	for( int i = 0; i < planeList.Num(); i++ )
	{
		idVec3 n = planeList[i].Normal();
		RoundVec3LikeASCIIText( n );
		const float dist = RoundFloatLikeASCIIText( planeList[i].Dist() );
		planeList[i].SetNormal( n );
		planeList[i].SetDist( dist );
	}

	for( int i = 0; i < vertices.Num(); i++ )
	{
		if( !AASFile_IsValidBinaryFloat( vertices[i].x ) || !AASFile_IsValidBinaryFloat( vertices[i].y ) || !AASFile_IsValidBinaryFloat( vertices[i].z ) )
		{
			common->Warning( "NormalizeToReloadedState '%s': vertex %d has non-finite or extreme value", canonicalName.c_str(), i );
		}
		RoundVec3LikeASCIIText( vertices[i] );
	}

	for( int i = 0; i < portals.Num(); i++ )
	{
		portals[i].maxAreaTravelTime = 0;
	}

	if( !reachesNormalized )
	{
		bool hasAnyLegacy = legacyReachBuilt;
		for( int a = 0; !hasAnyLegacy && a < areas.Num(); a++ )
		{
			if( areas[a].legacyReach != NULL )
			{
				hasAnyLegacy = true;
			}
		}

		if( hasAnyLegacy )
		{
			for( int a = 0; a < areas.Num(); a++ )
			{
				areas[a].travelFlags = AreaContentsTravelFlags( a );
				areas[a].legacyRevReach = NULL;

				idReachability* prev = NULL;
				idReachability* cur = areas[a].legacyReach;
				while( cur != NULL )
				{
					idReachability* next = cur->next;
					cur->next = prev;
					cur->rev_next = NULL;
					cur->fromAreaNum = a;
					RoundVec3LikeASCIIText( cur->start );
					RoundVec3LikeASCIIText( cur->end );
					prev = cur;
					cur = next;
				}
				areas[a].legacyReach = prev;
			}
			legacyReachBuilt = true;
			LinkReversedReachability();
			FlattenReachabilities();
		}
		else if( HasFlatReach() && areaReachOffset.Num() == areas.Num() + 1 )
		{
			for( int a = 0; a < areas.Num(); a++ )
			{
				areas[a].travelFlags = AreaContentsTravelFlags( a );
				areas[a].legacyRevReach = NULL;

				const uint32 begin = areaReachOffset[a];
				const uint32 end = areaReachOffset[a + 1];
				for( uint32 lo = begin, hi = ( end > begin ) ? ( end - 1 ) : begin; lo < hi; lo++, hi-- )
				{
					const aasReachHot_t tmpHot = reachHot[( int )lo];
					reachHot[( int )lo] = reachHot[( int )hi];
					reachHot[( int )hi] = tmpHot;

					const aasReachCold_t tmpCold = reachCold[( int )lo];
					reachCold[( int )lo] = reachCold[( int )hi];
					reachCold[( int )hi] = tmpCold;
				}
				for( uint32 r = begin; r < end; r++ )
				{
					reachHot[( int )r].fromAreaNum = a;
					reachHot[( int )r].number = ( uint16 )( ( ( r - begin ) > 0xFFFFu ) ? 0xFFFFu : ( r - begin ) );
					RoundVec3LikeASCIIText( reachCold[( int )r].start );
					RoundVec3LikeASCIIText( reachCold[( int )r].end );
				}

				if( end > begin && specialReaches.Num() > 0 )
				{
					int spLo = 0;
					int spHi = specialReaches.Num();
					while( spLo < spHi )
					{
						const int mid = spLo + ( ( spHi - spLo ) >> 1 );
						if( specialReaches[mid].reachId < begin )
						{
							spLo = mid + 1;
						}
						else
						{
							spHi = mid;
						}
					}
					int spEnd = spLo;
					while( spEnd < specialReaches.Num() && specialReaches[spEnd].reachId < end )
					{
						const uint32 oldId = specialReaches[spEnd].reachId;
						specialReaches[spEnd].reachId = begin + ( end - 1 - oldId );
						spEnd++;
					}
					for( int i = spLo, j = spEnd - 1; i < j; i++, j-- )
					{
						const uint32 tmpId = specialReaches[i].reachId;
						specialReaches[i].reachId = specialReaches[j].reachId;
						specialReaches[j].reachId = tmpId;

						idDict tmpDict;
						tmpDict.TransferKeyValues( specialReaches[i].dict );
						specialReaches[i].dict.TransferKeyValues( specialReaches[j].dict );
						specialReaches[j].dict.TransferKeyValues( tmpDict );
					}
				}
			}
			BuildReverseReachCSR();
			flatReachBuilt = true;
		}
		else
		{
			for( int a = 0; a < areas.Num(); a++ )
			{
				areas[a].travelFlags = AreaContentsTravelFlags( a );
				areas[a].legacyRevReach = NULL;
			}
			FlattenReachabilities();
		}

		reachesNormalized = true;
	}
	else
	{
		for( int a = 0; a < areas.Num(); a++ )
		{
			areas[a].travelFlags = AreaContentsTravelFlags( a );
		}
		if( HasFlatReach() )
		{
			for( int r = 0; r < reachCold.Num(); r++ )
			{
				RoundVec3LikeASCIIText( reachCold[r].start );
				RoundVec3LikeASCIIText( reachCold[r].end );
			}
		}
		for( int a = 0; a < areas.Num(); a++ )
		{
			for( idReachability* reach = areas[a].legacyReach; reach != NULL; reach = reach->next )
			{
				RoundVec3LikeASCIIText( reach->start );
				RoundVec3LikeASCIIText( reach->end );
			}
		}
	}

	FinishAreas();

	bakedRuntimeFixes = aas_runtimeFixes.GetBool();
	sectionsCRC32 = 0;
	contentHash64 = ComputeContentHash64();
}

/*
================
idAASFileLocal::CompareFiles
================
*/
bool idAASFileLocal::CompareFiles( const idAASFileLocal& a, const idAASFileLocal& b, idStr& outDiff, bool comparePropSection )
{
	if( a.crc != b.crc )
	{
		outDiff.Format( "crc 0x%08x != 0x%08x", a.crc, b.crc );
		return false;
	}
	const uint64 hashA = a.ComputeContentHash64();
	const uint64 hashB = b.ComputeContentHash64();
	if( hashA != hashB )
	{
		outDiff.Format( "contentHash64 0x%016llx != 0x%016llx", ( unsigned long long )hashA, ( unsigned long long )hashB );
		return false;
	}

	// Settings
	if( a.settings.numBoundingBoxes != b.settings.numBoundingBoxes )
	{
		outDiff.Format( "settings.numBoundingBoxes %d != %d", a.settings.numBoundingBoxes, b.settings.numBoundingBoxes );
		return false;
	}
	for( int i = 0; i < a.settings.numBoundingBoxes; i++ )
	{
		if( !Vec3BitEqual( a.settings.boundingBoxes[i][0], b.settings.boundingBoxes[i][0] ) ||
				!Vec3BitEqual( a.settings.boundingBoxes[i][1], b.settings.boundingBoxes[i][1] ) )
		{
			outDiff.Format( "settings.boundingBoxes[%d] mismatch", i );
			return false;
		}
	}
	if( a.settings.usePatches != b.settings.usePatches ||
			a.settings.writeBrushMap != b.settings.writeBrushMap ||
			a.settings.playerFlood != b.settings.playerFlood ||
			a.settings.allowSwimReachabilities != b.settings.allowSwimReachabilities ||
			a.settings.allowFlyReachabilities != b.settings.allowFlyReachabilities ||
			a.settings.fileExtension.Cmp( b.settings.fileExtension.c_str() ) != 0 ||
			!Vec3BitEqual( a.settings.gravity, b.settings.gravity ) ||
			!Vec3BitEqual( a.settings.gravityDir, b.settings.gravityDir ) ||
			!Vec3BitEqual( a.settings.invGravityDir, b.settings.invGravityDir ) ||
			!FloatBitEqual( a.settings.gravityValue, b.settings.gravityValue ) ||
			!FloatBitEqual( a.settings.maxStepHeight, b.settings.maxStepHeight ) ||
			!FloatBitEqual( a.settings.maxBarrierHeight, b.settings.maxBarrierHeight ) ||
			!FloatBitEqual( a.settings.maxWaterJumpHeight, b.settings.maxWaterJumpHeight ) ||
			!FloatBitEqual( a.settings.maxFallHeight, b.settings.maxFallHeight ) ||
			!FloatBitEqual( a.settings.minFloorCos, b.settings.minFloorCos ) ||
			a.settings.tt_barrierJump != b.settings.tt_barrierJump ||
			a.settings.tt_startCrouching != b.settings.tt_startCrouching ||
			a.settings.tt_waterJump != b.settings.tt_waterJump ||
			a.settings.tt_startWalkOffLedge != b.settings.tt_startWalkOffLedge )
	{
		outDiff = "settings mismatch";
		return false;
	}

	if( a.planeList.Num() != b.planeList.Num() )
	{
		outDiff.Format( "planeList count %d != %d", a.planeList.Num(), b.planeList.Num() );
		return false;
	}
	for( int i = 0; i < a.planeList.Num(); i++ )
	{
		if( memcmp( &a.planeList[i], &b.planeList[i], sizeof( idPlane ) ) != 0 )
		{
			outDiff.Format( "planeList[%d] mismatch", i );
			return false;
		}
	}

	if( a.vertices.Num() != b.vertices.Num() )
	{
		outDiff.Format( "vertices count %d != %d", a.vertices.Num(), b.vertices.Num() );
		return false;
	}
	for( int i = 0; i < a.vertices.Num(); i++ )
	{
		if( !Vec3BitEqual( a.vertices[i], b.vertices[i] ) )
		{
			outDiff.Format( "vertices[%d] mismatch", i );
			return false;
		}
	}

	if( a.edges.Num() != b.edges.Num() )
	{
		outDiff.Format( "edges count %d != %d", a.edges.Num(), b.edges.Num() );
		return false;
	}
	for( int i = 0; i < a.edges.Num(); i++ )
	{
		if( a.edges[i].vertexNum[0] != b.edges[i].vertexNum[0] || a.edges[i].vertexNum[1] != b.edges[i].vertexNum[1] )
		{
			outDiff.Format( "edges[%d] mismatch", i );
			return false;
		}
	}

	if( a.edgeIndex.Num() != b.edgeIndex.Num() )
	{
		outDiff.Format( "edgeIndex count %d != %d", a.edgeIndex.Num(), b.edgeIndex.Num() );
		return false;
	}
	for( int i = 0; i < a.edgeIndex.Num(); i++ )
	{
		if( a.edgeIndex[i] != b.edgeIndex[i] )
		{
			outDiff.Format( "edgeIndex[%d] %d != %d", i, a.edgeIndex[i], b.edgeIndex[i] );
			return false;
		}
	}

	if( a.faces.Num() != b.faces.Num() )
	{
		outDiff.Format( "faces count %d != %d", a.faces.Num(), b.faces.Num() );
		return false;
	}
	for( int i = 0; i < a.faces.Num(); i++ )
	{
		if( a.faces[i].planeNum != b.faces[i].planeNum ||
				a.faces[i].flags != b.faces[i].flags ||
				a.faces[i].numEdges != b.faces[i].numEdges ||
				a.faces[i].firstEdge != b.faces[i].firstEdge ||
				a.faces[i].areas[0] != b.faces[i].areas[0] ||
				a.faces[i].areas[1] != b.faces[i].areas[1] )
		{
			outDiff.Format( "faces[%d] mismatch", i );
			return false;
		}
	}

	if( a.faceIndex.Num() != b.faceIndex.Num() )
	{
		outDiff.Format( "faceIndex count %d != %d", a.faceIndex.Num(), b.faceIndex.Num() );
		return false;
	}
	for( int i = 0; i < a.faceIndex.Num(); i++ )
	{
		if( a.faceIndex[i] != b.faceIndex[i] )
		{
			outDiff.Format( "faceIndex[%d] %d != %d", i, a.faceIndex[i], b.faceIndex[i] );
			return false;
		}
	}

	if( a.areas.Num() != b.areas.Num() )
	{
		outDiff.Format( "areas count %d != %d", a.areas.Num(), b.areas.Num() );
		return false;
	}
	for( int i = 0; i < a.areas.Num(); i++ )
	{
		const aasArea_t& aa = a.areas[i];
		const aasArea_t& ab = b.areas[i];
		if( aa.numFaces != ab.numFaces ||
				aa.firstFace != ab.firstFace ||
				aa.flags != ab.flags ||
				aa.contents != ab.contents ||
				aa.cluster != ab.cluster ||
				aa.clusterAreaNum != ab.clusterAreaNum ||
				aa.travelFlags != ab.travelFlags ||
				!Vec3BitEqual( aa.bounds[0], ab.bounds[0] ) ||
				!Vec3BitEqual( aa.bounds[1], ab.bounds[1] ) ||
				!Vec3BitEqual( aa.center, ab.center ) )
		{
			outDiff.Format( "areas[%d] mismatch", i );
			return false;
		}
	}

	if( a.nodes.Num() != b.nodes.Num() )
	{
		outDiff.Format( "nodes count %d != %d", a.nodes.Num(), b.nodes.Num() );
		return false;
	}
	for( int i = 0; i < a.nodes.Num(); i++ )
	{
		if( a.nodes[i].planeNum != b.nodes[i].planeNum ||
				a.nodes[i].children[0] != b.nodes[i].children[0] ||
				a.nodes[i].children[1] != b.nodes[i].children[1] )
		{
			outDiff.Format( "nodes[%d] mismatch", i );
			return false;
		}
	}

	if( a.portals.Num() != b.portals.Num() )
	{
		outDiff.Format( "portals count %d != %d", a.portals.Num(), b.portals.Num() );
		return false;
	}
	for( int i = 0; i < a.portals.Num(); i++ )
	{
		if( a.portals[i].areaNum != b.portals[i].areaNum ||
				a.portals[i].clusters[0] != b.portals[i].clusters[0] ||
				a.portals[i].clusters[1] != b.portals[i].clusters[1] ||
				a.portals[i].clusterAreaNum[0] != b.portals[i].clusterAreaNum[0] ||
				a.portals[i].clusterAreaNum[1] != b.portals[i].clusterAreaNum[1] )
		{
			outDiff.Format( "portals[%d] mismatch", i );
			return false;
		}
	}

	if( a.portalIndex.Num() != b.portalIndex.Num() )
	{
		outDiff.Format( "portalIndex count %d != %d", a.portalIndex.Num(), b.portalIndex.Num() );
		return false;
	}
	for( int i = 0; i < a.portalIndex.Num(); i++ )
	{
		if( a.portalIndex[i] != b.portalIndex[i] )
		{
			outDiff.Format( "portalIndex[%d] %d != %d", i, a.portalIndex[i], b.portalIndex[i] );
			return false;
		}
	}

	if( a.clusters.Num() != b.clusters.Num() )
	{
		outDiff.Format( "clusters count %d != %d", a.clusters.Num(), b.clusters.Num() );
		return false;
	}
	for( int i = 0; i < a.clusters.Num(); i++ )
	{
		if( a.clusters[i].numAreas != b.clusters[i].numAreas ||
				a.clusters[i].numReachableAreas != b.clusters[i].numReachableAreas ||
				a.clusters[i].numPortals != b.clusters[i].numPortals ||
				a.clusters[i].firstPortal != b.clusters[i].firstPortal )
		{
			outDiff.Format( "clusters[%d] mismatch", i );
			return false;
		}
	}

	// Forward reachabilities across both flat and legacy representations
	for( int areaIdx = 0; areaIdx < a.areas.Num(); areaIdx++ )
	{
		uint32 countA = 0, countB = 0;
		const bool flatA = a.HasFlatReach();
		const bool flatB = b.HasFlatReach();
		if( flatA )
		{
			countA = a.areaReachOffset[areaIdx + 1] - a.areaReachOffset[areaIdx];
		}
		else
		{
			for( const idReachability* r = a.areas[areaIdx].legacyReach; r != NULL; r = r->next )
			{
				countA++;
			}
		}
		if( flatB )
		{
			countB = b.areaReachOffset[areaIdx + 1] - b.areaReachOffset[areaIdx];
		}
		else
		{
			for( const idReachability* r = b.areas[areaIdx].legacyReach; r != NULL; r = r->next )
			{
				countB++;
			}
		}
		if( countA != countB )
		{
			outDiff.Format( "area %d reach count %u != %u", areaIdx, countA, countB );
			return false;
		}

		const idReachability* legA = flatA ? NULL : a.areas[areaIdx].legacyReach;
		const idReachability* legB = flatB ? NULL : b.areas[areaIdx].legacyReach;
		for( uint32 ord = 0; ord < countA; ord++ )
		{
			int32 tA, toA, edgeA;
			uint16 ttA;
			idVec3 sA, eA;
			const idDict* dictA = NULL;
			if( flatA )
			{
				const uint32 rid = a.areaReachOffset[areaIdx] + ord;
				tA = a.reachHot[( int )rid].travelType;
				toA = a.reachHot[( int )rid].toAreaNum;
				ttA = a.reachHot[( int )rid].travelTime;
				sA = a.reachCold[( int )rid].start;
				eA = a.reachCold[( int )rid].end;
				edgeA = a.reachCold[( int )rid].edgeNum;
				if( tA == TFL_SPECIAL )
				{
					dictA = a.GetReachSpecialDict( rid );
				}
			}
			else
			{
				tA = legA->travelType;
				toA = legA->toAreaNum;
				ttA = legA->travelTime;
				sA = legA->start;
				eA = legA->end;
				edgeA = legA->edgeNum;
				if( tA == TFL_SPECIAL )
				{
					dictA = &static_cast<const idReachability_Special*>( legA )->dict;
				}
				legA = legA->next;
			}

			int32 tB, toB, edgeB;
			uint16 ttB;
			idVec3 sB, eB;
			const idDict* dictB = NULL;
			if( flatB )
			{
				const uint32 rid = b.areaReachOffset[areaIdx] + ord;
				tB = b.reachHot[( int )rid].travelType;
				toB = b.reachHot[( int )rid].toAreaNum;
				ttB = b.reachHot[( int )rid].travelTime;
				sB = b.reachCold[( int )rid].start;
				eB = b.reachCold[( int )rid].end;
				edgeB = b.reachCold[( int )rid].edgeNum;
				if( tB == TFL_SPECIAL )
				{
					dictB = b.GetReachSpecialDict( rid );
				}
			}
			else
			{
				tB = legB->travelType;
				toB = legB->toAreaNum;
				ttB = legB->travelTime;
				sB = legB->start;
				eB = legB->end;
				edgeB = legB->edgeNum;
				if( tB == TFL_SPECIAL )
				{
					dictB = &static_cast<const idReachability_Special*>( legB )->dict;
				}
				legB = legB->next;
			}

			if( tA != tB || toA != toB || ttA != ttB || edgeA != edgeB ||
					!Vec3BitEqual( sA, sB ) || !Vec3BitEqual( eA, eB ) )
			{
				outDiff.Format( "area %d reach %u field mismatch", areaIdx, ord );
				return false;
			}
			if( tA == TFL_SPECIAL && !DictsEqual( dictA, dictB, outDiff, areaIdx, ord ) )
			{
				return false;
			}
		}
	}

	if( a.HasFlatReach() && b.HasFlatReach() )
	{
		if( a.revReachOffset.Num() != b.revReachOffset.Num() || a.revReachHot.Num() != b.revReachHot.Num() )
		{
			outDiff = "reverse reachability CSR size mismatch";
			return false;
		}
		for( int i = 0; i < a.revReachOffset.Num(); i++ )
		{
			if( a.revReachOffset[i] != b.revReachOffset[i] )
			{
				outDiff.Format( "revReachOffset[%d] %u != %u", i, a.revReachOffset[i], b.revReachOffset[i] );
				return false;
			}
		}
		for( int i = 0; i < a.revReachHot.Num(); i++ )
		{
			const aasRevReachHot_t& ra = a.revReachHot[i];
			const aasRevReachHot_t& rb = b.revReachHot[i];
			if( ra.fromAreaNum != rb.fromAreaNum ||
					ra.travelType != rb.travelType ||
					ra.reachId != rb.reachId ||
					ra.travelTime != rb.travelTime ||
					ra.number != rb.number )
			{
				outDiff.Format( "revReachHot[%d] mismatch", i );
				return false;
			}
		}
	}

	if( comparePropSection )
	{
		if( a.propBakeCRC != b.propBakeCRC )
		{
			outDiff.Format( "propBakeCRC 0x%08x != 0x%08x", a.propBakeCRC, b.propBakeCRC );
			return false;
		}
		if( a.propRecords.Num() != b.propRecords.Num() )
		{
			outDiff.Format( "propRecords count %d != %d", a.propRecords.Num(), b.propRecords.Num() );
			return false;
		}
		for( int i = 0; i < a.propRecords.Num(); i++ )
		{
			const baasPropRecord_t& pa = a.propRecords[i];
			const baasPropRecord_t& pb = b.propRecords[i];
			if( pa.mapEntityIndex != pb.mapEntityIndex ||
					!FloatBitEqual( pa.boundsMin.x, pb.boundsMin.x ) ||
					!FloatBitEqual( pa.boundsMin.y, pb.boundsMin.y ) ||
					!FloatBitEqual( pa.boundsMax.x, pb.boundsMax.x ) ||
					!FloatBitEqual( pa.boundsMax.y, pb.boundsMax.y ) ||
					!FloatBitEqual( pa.minZ, pb.minZ ) ||
					!FloatBitEqual( pa.maxZ, pb.maxZ ) ||
					pa.firstHullVert != pb.firstHullVert ||
					pa.numHullVerts != pb.numHullVerts ||
					pa.flags != pb.flags ||
					pa.reserved != pb.reserved )
			{
				outDiff.Format( "propRecords[%d] mismatch", i );
				return false;
			}
		}
		if( a.propHullVerts.Num() != b.propHullVerts.Num() )
		{
			outDiff.Format( "propHullVerts count %d != %d", a.propHullVerts.Num(), b.propHullVerts.Num() );
			return false;
		}
		for( int i = 0; i < a.propHullVerts.Num(); i++ )
		{
			if( !FloatBitEqual( a.propHullVerts[i].x, b.propHullVerts[i].x ) ||
					!FloatBitEqual( a.propHullVerts[i].y, b.propHullVerts[i].y ) )
			{
				outDiff.Format( "propHullVerts[%d] mismatch", i );
				return false;
			}
		}
		if( a.areaPropOffset.Num() != b.areaPropOffset.Num() )
		{
			outDiff.Format( "areaPropOffset count %d != %d", a.areaPropOffset.Num(), b.areaPropOffset.Num() );
			return false;
		}
		for( int i = 0; i < a.areaPropOffset.Num(); i++ )
		{
			if( a.areaPropOffset[i] != b.areaPropOffset[i] )
			{
				outDiff.Format( "areaPropOffset[%d] %u != %u", i, a.areaPropOffset[i], b.areaPropOffset[i] );
				return false;
			}
		}
		if( a.areaPropIds.Num() != b.areaPropIds.Num() )
		{
			outDiff.Format( "areaPropIds count %d != %d", a.areaPropIds.Num(), b.areaPropIds.Num() );
			return false;
		}
		for( int i = 0; i < a.areaPropIds.Num(); i++ )
		{
			if( a.areaPropIds[i] != b.areaPropIds[i] )
			{
				outDiff.Format( "areaPropIds[%d] %u != %u", i, a.areaPropIds[i], b.areaPropIds[i] );
				return false;
			}
		}
	}

	outDiff.Clear();
	return true;
}

/*
================
idAASFile::VerifyBinaryFile
================
*/
bool idAASFile::VerifyBinaryFile( const char* aasPath, idStr& outReport )
{
	if( aasPath == NULL || aasPath[0] == '\0' )
	{
		outReport = "empty path";
		return false;
	}
	idStr canonical = aasPath;
	canonical.IStripTrailingOnce( ".baas" );
	const idStr baasPath = canonical + ".baas";

	baasHeader_t hdr;
	if( !ReadBinaryHeader( baasPath.c_str(), hdr ) )
	{
		outReport.Format( "ReadBinaryHeader failed for '%s'", baasPath.c_str() );
		return false;
	}

	idAASFileLocal binFile;
	if( !binFile.LoadBinary( baasPath, 0 ) )
	{
		outReport.Format( "LoadBinary failed for '%s'", baasPath.c_str() );
		return false;
	}

	idAASFileLocal textFile;
	if( !textFile.LoadText( canonical, 0 ) )
	{
		if( fileSystem->GetFileLength( canonical.c_str() ) >= 0 )
		{
			outReport.Format( "LoadText failed for '%s'", canonical.c_str() );
			return false;
		}
		if( hdr.geometryCRC != binFile.GetCRC() || hdr.contentHash64 != binFile.ComputeContentHash64() )
		{
			outReport.Format( "self-verify CRC/hash mismatch for binary-only '%s'", baasPath.c_str() );
			return false;
		}
		outReport.Format( "OK %s (binary self-verify; no ASCII .aas; crc=0x%08x contentHash64=0x%016llx areas=%d reach=%d)",
						  canonical.c_str(),
						  binFile.GetCRC(),
						  ( unsigned long long )binFile.GetContentHash64(),
						  binFile.GetNumAreas(),
						  binFile.GetNumReachabilities() );
		return true;
	}

	if( binFile.GetCRC() != textFile.GetCRC() )
	{
		outReport.Format( "CRC mismatch for '%s': bin=0x%08x text=0x%08x",
						  canonical.c_str(), binFile.GetCRC(), textFile.GetCRC() );
		return false;
	}

	if( hdr.contentHash64 != textFile.GetContentHash64() )
	{
		outReport.Format( "contentHash64 mismatch for '%s': hdr=0x%016llx text=0x%016llx",
						  canonical.c_str(),
						  ( unsigned long long )hdr.contentHash64,
						  ( unsigned long long )textFile.GetContentHash64() );
		return false;
	}

	idStr diff;
	if( !idAASFileLocal::CompareFiles( binFile, textFile, diff, false ) )
	{
		outReport.Format( "CompareFiles mismatch (%s vs %s): %s", baasPath.c_str(), canonical.c_str(), diff.c_str() );
		return false;
	}

	outReport.Format( "OK %s (crc=0x%08x contentHash64=0x%016llx areas=%d reach=%d)",
					  canonical.c_str(),
					  binFile.GetCRC(),
					  ( unsigned long long )binFile.GetContentHash64(),
					  binFile.GetNumAreas(),
					  binFile.GetNumReachabilities() );
	return true;
}
