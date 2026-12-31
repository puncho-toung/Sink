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
#include "../framework/Prefetch.h"

/*
===============================================================================

	WP-AD7: Binary .baas helpers, normalization, content hashing & text IO

===============================================================================
*/

compile_time_assert( sizeof( idPlane ) == 16 );
compile_time_assert( sizeof( aasVertex_t ) == 12 );
compile_time_assert( sizeof( aasEdge_t ) == 8 );
compile_time_assert( sizeof( aasIndex_t ) == 4 );
compile_time_assert( sizeof( aasNode_t ) == 12 );
compile_time_assert( sizeof( aasCluster_t ) == 16 );
compile_time_assert( sizeof( uint32 ) == 4 );

struct baasDiskFace_t
{
	int32	planeNum;
	uint16	flags;
	uint16	pad0;
	int32	numEdges;
	int32	firstEdge;
	int32	areas[2];
};
compile_time_assert( sizeof( baasDiskFace_t ) == 24 );

struct baasDiskArea_t
{
	int32	numFaces;
	int32	firstFace;
	float	boundsMins[3];
	float	boundsMaxs[3];
	float	center[3];
	uint16	flags;
	uint16	contents;
	int32	cluster;
	int32	clusterAreaNum;
};
compile_time_assert( sizeof( baasDiskArea_t ) == 56 );

struct baasDiskPortal_t
{
	int32	areaNum;
	int32	clusters[2];
	int32	clusterAreaNum[2];
};
compile_time_assert( sizeof( baasDiskPortal_t ) == 20 );

static const uint32 BAAS_REQUIRED_SECTION_COUNT = 16u;
static const uint32 BAAS_MAX_SECTIONS = 64u;
static const uint64 BAAS_MAX_SETT_BYTES = 65536ull;
static const uint32 BAAS_MAX_EXT_LEN = 1024u;
static const int    BAAS_IO_CHUNK_BYTES = 65536;


static void AppendBytes( idList<byte, TAG_AAS>& buf, const void* data, int len )
{
	if( len <= 0 || data == NULL )
	{
		return;
	}
	const int offset = buf.Num();
	buf.SetNum( offset + len );
	memcpy( buf.Ptr() + offset, data, ( size_t )len );
}

static void AppendU8( idList<byte, TAG_AAS>& buf, uint8 v )
{
	buf.Append( ( byte )v );
}

static void AppendU32( idList<byte, TAG_AAS>& buf, uint32 v )
{
	const byte b[4] =
	{
		( byte )( v & 0xFFu ),
		( byte )( ( v >> 8 ) & 0xFFu ),
		( byte )( ( v >> 16 ) & 0xFFu ),
		( byte )( ( v >> 24 ) & 0xFFu )
	};
	AppendBytes( buf, b, sizeof( b ) );
}

static void AppendI32( idList<byte, TAG_AAS>& buf, int32 v )
{
	AppendU32( buf, ( uint32 )v );
}

static void AppendFloat( idList<byte, TAG_AAS>& buf, float v )
{
	uint32 bits = 0;
	memcpy( &bits, &v, sizeof( bits ) );
	AppendU32( buf, bits );
}

static bool ReadU8( const byte*& p, const byte* end, uint8& out )
{
	if( p >= end )
	{
		return false;
	}
	out = ( uint8 )( *p++ );
	return true;
}

static bool ReadU32( const byte*& p, const byte* end, uint32& out )
{
	if( ( size_t )( end - p ) < 4 )
	{
		return false;
	}
	out = ( uint32 )p[0]
		  | ( ( uint32 )p[1] << 8 )
		  | ( ( uint32 )p[2] << 16 )
		  | ( ( uint32 )p[3] << 24 );
	p += 4;
	return true;
}

static bool ReadI32( const byte*& p, const byte* end, int32& out )
{
	uint32 u = 0;
	if( !ReadU32( p, end, u ) )
	{
		return false;
	}
	out = ( int32 )u;
	return true;
}

static bool ReadFloat( const byte*& p, const byte* end, float& out )
{
	uint32 bits = 0;
	if( !ReadU32( p, end, bits ) )
	{
		return false;
	}
	memcpy( &out, &bits, sizeof( out ) );
	return true;
}

static bool ReadStrLen32( const byte*& p, const byte* end, uint32 maxLen, idStr& out )
{
	uint32 len = 0;
	if( !ReadU32( p, end, len ) )
	{
		return false;
	}
	if( len > maxLen || ( uint64 )( end - p ) < ( uint64 )len )
	{
		return false;
	}
	if( len > 0 && memchr( p, '\0', ( size_t )len ) != NULL )
	{
		return false;
	}
	out.Empty();
	if( len > 0 )
	{
		out.Append( ( const char* )p, ( int )len );
		p += len;
	}
	return true;
}

static void PackDiskFace( const aasFace_t& src, baasDiskFace_t& dst )
{
	dst.planeNum = ( int32 )src.planeNum;
	dst.flags = ( uint16 )src.flags;
	dst.pad0 = 0;
	dst.numEdges = ( int32 )src.numEdges;
	dst.firstEdge = ( int32 )src.firstEdge;
	dst.areas[0] = ( int32 )src.areas[0];
	dst.areas[1] = ( int32 )src.areas[1];
}

static void UnpackDiskFace( const baasDiskFace_t& src, aasFace_t& dst )
{
	memset( &dst, 0, sizeof( dst ) );
	dst.planeNum = ( int )src.planeNum;
	dst.flags = ( unsigned short )src.flags;
	dst.numEdges = ( int )src.numEdges;
	dst.firstEdge = ( int )src.firstEdge;
	dst.areas[0] = ( int )src.areas[0];
	dst.areas[1] = ( int )src.areas[1];
}

static void PackDiskArea( const aasArea_t& src, baasDiskArea_t& dst )
{
	dst.numFaces = ( int32 )src.numFaces;
	dst.firstFace = ( int32 )src.firstFace;
	dst.boundsMins[0] = src.bounds[0].x;
	dst.boundsMins[1] = src.bounds[0].y;
	dst.boundsMins[2] = src.bounds[0].z;
	dst.boundsMaxs[0] = src.bounds[1].x;
	dst.boundsMaxs[1] = src.bounds[1].y;
	dst.boundsMaxs[2] = src.bounds[1].z;
	dst.center[0] = src.center.x;
	dst.center[1] = src.center.y;
	dst.center[2] = src.center.z;
	dst.flags = ( uint16 )src.flags;
	dst.contents = ( uint16 )src.contents;
	dst.cluster = ( int32 )src.cluster;
	dst.clusterAreaNum = ( int32 )src.clusterAreaNum;
}

static void UnpackDiskArea( const baasDiskArea_t& src, aasArea_t& dst )
{
	memset( static_cast<void*>( &dst ), 0, sizeof( dst ) );
	dst.numFaces = ( int )src.numFaces;
	dst.firstFace = ( int )src.firstFace;
	dst.bounds[0].Set( src.boundsMins[0], src.boundsMins[1], src.boundsMins[2] );
	dst.bounds[1].Set( src.boundsMaxs[0], src.boundsMaxs[1], src.boundsMaxs[2] );
	dst.center.Set( src.center[0], src.center[1], src.center[2] );
	dst.flags = ( unsigned short )src.flags;
	dst.contents = ( unsigned short )src.contents;
	dst.cluster = ( int )src.cluster;
	dst.clusterAreaNum = ( int )src.clusterAreaNum;
}

static void PackDiskPortal( const aasPortal_t& src, baasDiskPortal_t& dst )
{
	dst.areaNum = ( int32 )src.areaNum;
	dst.clusters[0] = ( int32 )src.clusters[0];
	dst.clusters[1] = ( int32 )src.clusters[1];
	dst.clusterAreaNum[0] = ( int32 )src.clusterAreaNum[0];
	dst.clusterAreaNum[1] = ( int32 )src.clusterAreaNum[1];
}

static void UnpackDiskPortal( const baasDiskPortal_t& src, aasPortal_t& dst )
{
	memset( &dst, 0, sizeof( dst ) );
	dst.areaNum = ( int )src.areaNum;
	dst.clusters[0] = ( int )src.clusters[0];
	dst.clusters[1] = ( int )src.clusters[1];
	dst.clusterAreaNum[0] = ( int )src.clusterAreaNum[0];
	dst.clusterAreaNum[1] = ( int )src.clusterAreaNum[1];
	dst.maxAreaTravelTime = 0;
}

static bool WriteAllBytes( idFile* file, const void* data, uint64 sizeBytes )
{
	const byte* p = ( const byte* )data;
	uint64 remaining = sizeBytes;
	while( remaining > 0 )
	{
		const int chunk = ( remaining > ( uint64 )INT_MAX ) ? INT_MAX : ( int )remaining;
		if( file->Write( p, chunk ) != chunk )
		{
			return false;
		}
		p += chunk;
		remaining -= ( uint64 )chunk;
	}
	return true;
}

static bool ReadAllBytes( idFile* file, void* data, uint64 sizeBytes )
{
	byte* p = ( byte* )data;
	uint64 remaining = sizeBytes;
	while( remaining > 0 )
	{
		const int chunk = ( remaining > ( uint64 )INT_MAX ) ? INT_MAX : ( int )remaining;
		if( file->Read( p, chunk ) != chunk )
		{
			return false;
		}
		p += chunk;
		remaining -= ( uint64 )chunk;
	}
	return true;
}

static uint32 ComputeSectionPad( uint64 size )
{
	return ( uint32 )( ( 16ull - ( size & 15ull ) ) & 15ull );
}

static bool WriteZeroPad( idFile* file, uint32 padBytes )
{
	if( padBytes == 0 )
	{
		return true;
	}
	static const byte zeros[16] = {};
	return file->Write( zeros, ( int )padBytes ) == ( int )padBytes;
}


static bool ComputeSafeTreeDepth( const idList<aasNode_t, TAG_AAS>& nodes, int numAreas, int& outMaxDepth )
{
	outMaxDepth = 0;
	const int numNodes = nodes.Num();
	for( int i = 0; i < numNodes; i++ )
	{
		for( int c = 0; c < 2; c++ )
		{
			const int child = nodes[i].children[c];
			if( child == 0 )
			{
				continue;
			}
			if( child > 0 )
			{
				if( child >= numNodes )
				{
					return false;
				}
			}
			else
			{
				if( child == INT_MIN || -child >= numAreas )
				{
					return false;
				}
			}
		}
	}

	if( numNodes <= 1 )
	{
		outMaxDepth = 0;
		return true;
	}

	struct dfsFrame_t
	{
		int nodeNum;
		byte nextChild;
	};
	idList<byte, TAG_AAS> state;
	idList<int, TAG_AAS> subDepth;
	state.SetNum( numNodes );
	subDepth.SetNum( numNodes );
	memset( state.Ptr(), 0, ( size_t )numNodes );
	memset( subDepth.Ptr(), 0, ( size_t )numNodes * sizeof( int ) );

	idList<dfsFrame_t, TAG_AAS> stack;
	stack.Resize( Min( numNodes, MAX_AAS_TREE_DEPTH + 4 ) );
	state[1] = 1;
	dfsFrame_t rootFrame = { 1, 0 };
	stack.Append( rootFrame );

	while( stack.Num() > 0 )
	{
		dfsFrame_t& top = stack[stack.Num() - 1];
		const int n = top.nodeNum;
		if( top.nextChild < 2 )
		{
			const int c = nodes[n].children[top.nextChild++];
			if( c > 0 )
			{
				if( state[c] != 0 )
				{
					return false; // cycle or shared subtree (DAG) detected
				}
				if( stack.Num() >= MAX_AAS_TREE_DEPTH )
				{
					outMaxDepth = stack.Num() + 1;
					return false;
				}
				state[c] = 1;
				dfsFrame_t childFrame = { c, 0 };
				stack.Append( childFrame );
			}
		}
		else
		{
			const int c0 = nodes[n].children[0];
			const int c1 = nodes[n].children[1];
			const int d0 = ( c0 > 0 ) ? subDepth[c0] : 0;
			const int d1 = ( c1 > 0 ) ? subDepth[c1] : 0;
			const int depth = 1 + Max( d0, d1 );
			if( depth > MAX_AAS_TREE_DEPTH )
			{
				outMaxDepth = depth;
				return false;
			}
			subDepth[n] = depth;
			state[n] = 2;
			stack.RemoveIndexFast( stack.Num() - 1 );
		}
	}

	outMaxDepth = subDepth[1];
	return outMaxDepth <= MAX_AAS_TREE_DEPTH;
}

static void SerializeSettingsBinary( const idAASSettings& settings, idList<byte, TAG_AAS>& out )
{
	out.SetNum( 0 );
	const int32 numBoxes = Min( Max( settings.numBoundingBoxes, 0 ), MAX_AAS_BOUNDING_BOXES );
	AppendI32( out, numBoxes );
	for( int32 i = 0; i < numBoxes; i++ )
	{
		for( int b = 0; b < 2; b++ )
		{
			AppendFloat( out, settings.boundingBoxes[i][b].x );
			AppendFloat( out, settings.boundingBoxes[i][b].y );
			AppendFloat( out, settings.boundingBoxes[i][b].z );
		}
	}
	AppendU8( out, settings.usePatches ? 1u : 0u );
	AppendU8( out, settings.writeBrushMap ? 1u : 0u );
	AppendU8( out, settings.playerFlood ? 1u : 0u );
	AppendU8( out, 0u ); // noOptimize is always false on reload
	AppendU8( out, settings.allowSwimReachabilities ? 1u : 0u );
	AppendU8( out, settings.allowFlyReachabilities ? 1u : 0u );

	const int32 extLen = settings.fileExtension.Length();
	AppendI32( out, extLen );
	AppendBytes( out, settings.fileExtension.c_str(), extLen );

	AppendFloat( out, settings.gravity.x );
	AppendFloat( out, settings.gravity.y );
	AppendFloat( out, settings.gravity.z );
	AppendFloat( out, settings.maxStepHeight );
	AppendFloat( out, settings.maxBarrierHeight );
	AppendFloat( out, settings.maxWaterJumpHeight );
	AppendFloat( out, settings.maxFallHeight );
	AppendFloat( out, settings.minFloorCos );
	AppendI32( out, ( int32 )settings.tt_barrierJump );
	AppendI32( out, ( int32 )settings.tt_startCrouching );
	AppendI32( out, ( int32 )settings.tt_waterJump );
	AppendI32( out, ( int32 )settings.tt_startWalkOffLedge );
}

static bool DeserializeSettingsBinary( const byte* data, int size, idAASSettings& settings )
{
	const byte* p = data;
	const byte* end = data + size;

	int32 numBoxes = 0;
	if( !ReadI32( p, end, numBoxes ) || numBoxes < 0 || numBoxes > MAX_AAS_BOUNDING_BOXES )
	{
		return false;
	}
	settings.numBoundingBoxes = ( int )numBoxes;
	for( int32 i = 0; i < numBoxes; i++ )
	{
		for( int b = 0; b < 2; b++ )
		{
			if( !ReadFloat( p, end, settings.boundingBoxes[i][b].x ) ||
					!ReadFloat( p, end, settings.boundingBoxes[i][b].y ) ||
					!ReadFloat( p, end, settings.boundingBoxes[i][b].z ) )
			{
				return false;
			}
		}
	}
	for( int i = ( int )numBoxes; i < MAX_AAS_BOUNDING_BOXES; i++ )
	{
		settings.boundingBoxes[i].Zero();
	}

	uint8 bUsePatches = 0, bWriteBrushMap = 0, bPlayerFlood = 0, bNoOpt = 0, bSwim = 0, bFly = 0;
	if( !ReadU8( p, end, bUsePatches ) ||
			!ReadU8( p, end, bWriteBrushMap ) ||
			!ReadU8( p, end, bPlayerFlood ) ||
			!ReadU8( p, end, bNoOpt ) ||
			!ReadU8( p, end, bSwim ) ||
			!ReadU8( p, end, bFly ) )
	{
		return false;
	}
	if( bUsePatches > 1u || bWriteBrushMap > 1u || bPlayerFlood > 1u || bNoOpt > 1u || bSwim > 1u || bFly > 1u )
	{
		return false;
	}
	settings.usePatches = ( bUsePatches != 0 );
	settings.writeBrushMap = ( bWriteBrushMap != 0 );
	settings.playerFlood = ( bPlayerFlood != 0 );
	settings.noOptimize = false;
	settings.allowSwimReachabilities = ( bSwim != 0 );
	settings.allowFlyReachabilities = ( bFly != 0 );

	if( !ReadStrLen32( p, end, BAAS_MAX_EXT_LEN, settings.fileExtension ) )
	{
		return false;
	}
	if( !ReadFloat( p, end, settings.gravity.x ) ||
			!ReadFloat( p, end, settings.gravity.y ) ||
			!ReadFloat( p, end, settings.gravity.z ) ||
			!ReadFloat( p, end, settings.maxStepHeight ) ||
			!ReadFloat( p, end, settings.maxBarrierHeight ) ||
			!ReadFloat( p, end, settings.maxWaterJumpHeight ) ||
			!ReadFloat( p, end, settings.maxFallHeight ) ||
			!ReadFloat( p, end, settings.minFloorCos ) ||
			!ReadI32( p, end, settings.tt_barrierJump ) ||
			!ReadI32( p, end, settings.tt_startCrouching ) ||
			!ReadI32( p, end, settings.tt_waterJump ) ||
			!ReadI32( p, end, settings.tt_startWalkOffLedge ) )
	{
		return false;
	}
	if( p != end )
	{
		return false;
	}
	settings.gravityDir = settings.gravity;
	settings.gravityValue = settings.gravityDir.Normalize();
	settings.invGravityDir = -settings.gravityDir;
	return true;
}

static void SerializeSpecialBinary( const aasReachSpecial_t* specs, int count, idList<byte, TAG_AAS>& out )
{
	out.SetNum( 0 );
	AppendU32( out, ( uint32 )count );
	for( int i = 0; i < count; i++ )
	{
		AppendU32( out, specs[i].reachId );
		const uint32 kvCount = ( uint32 )specs[i].dict.GetNumKeyVals();
		AppendU32( out, kvCount );
		for( uint32 k = 0; k < kvCount; k++ )
		{
			const idKeyValue* kv = specs[i].dict.GetKeyVal( ( int )k );
			const uint32 kLen = ( uint32 )kv->GetKey().Length();
			const uint32 vLen = ( uint32 )kv->GetValue().Length();
			AppendU32( out, kLen );
			AppendBytes( out, kv->GetKey().c_str(), ( int )kLen );
			AppendU32( out, vLen );
			AppendBytes( out, kv->GetValue().c_str(), ( int )vLen );
		}
	}
}

static bool DeserializeSpecialBinary( const byte* data, int size, uint32 expectedCount, uint32 numReach, idList<aasReachSpecial_t, TAG_AAS>& outSpecs )
{
	const byte* p = data;
	const byte* end = data + size;

	uint32 count = 0;
	if( !ReadU32( p, end, count ) || count != expectedCount )
	{
		return false;
	}
	if( ( uint64 )count * 8ull > ( uint64 )( end - p ) )
	{
		return false;
	}
	outSpecs.Clear();
	outSpecs.Resize( ( int )count );

	idStr key, val;
	for( uint32 i = 0; i < count; i++ )
	{
		uint32 reachId = 0;
		uint32 kvCount = 0;
		if( !ReadU32( p, end, reachId ) || !ReadU32( p, end, kvCount ) )
		{
			return false;
		}
		if( reachId >= numReach )
		{
			return false;
		}
		if( i > 0 && outSpecs[( int )i - 1].reachId >= reachId )
		{
			return false;
		}
		if( kvCount > 4096u || ( uint64 )kvCount * 8ull > ( uint64 )( end - p ) )
		{
			return false;
		}
		aasReachSpecial_t& sp = outSpecs.Alloc();
		sp.reachId = reachId;
		for( uint32 k = 0; k < kvCount; k++ )
		{
			if( !ReadStrLen32( p, end, 65536u, key ) || !ReadStrLen32( p, end, 65536u, val ) )
			{
				return false;
			}
			sp.dict.Set( key.c_str(), val.c_str() );
		}
	}
	return ( p == end );
}

static int FindSectionIndex( const baasSectionDirEntry_t* dir, uint32 numSections, const char fourCC[4] )
{
	for( uint32 i = 0; i < numSections; i++ )
	{
		if( memcmp( dir[i].fourCC, fourCC, 4 ) == 0 )
		{
			return ( int )i;
		}
	}
	return -1;
}


/*
================
idAASFileLocal::WriteBinary
================
*/
bool idAASFileLocal::WriteBinary( const idStr& baasFileName, unsigned int mapFileCRC ) const
{
	int treeDepth = 0;
	if( !ComputeSafeTreeDepth( nodes, areas.Num(), treeDepth ) )
	{
		common->Warning( "WriteBinary '%s': node tree invalid or depth %d exceeds %d", baasFileName.c_str(), treeDepth, MAX_AAS_TREE_DEPTH );
		return false;
	}
	for( int i = 0; i < planeList.Num(); i++ )
	{
		if( !AASFile_IsValidBinaryFloat( planeList[i][0] ) || !AASFile_IsValidBinaryFloat( planeList[i][1] ) ||
				!AASFile_IsValidBinaryFloat( planeList[i][2] ) || !AASFile_IsValidBinaryFloat( planeList[i][3] ) )
		{
			common->Warning( "WriteBinary '%s': plane %d has non-finite or extreme float", baasFileName.c_str(), i );
			return false;
		}
	}
	for( int i = 0; i < vertices.Num(); i++ )
	{
		if( !AASFile_IsValidBinaryFloat( vertices[i].x ) || !AASFile_IsValidBinaryFloat( vertices[i].y ) || !AASFile_IsValidBinaryFloat( vertices[i].z ) )
		{
			common->Warning( "WriteBinary '%s': vertex %d has non-finite or extreme float", baasFileName.c_str(), i );
			return false;
		}
	}
	const int checkBoxes = Min( Max( settings.numBoundingBoxes, 0 ), MAX_AAS_BOUNDING_BOXES );
	for( int i = 0; i < checkBoxes; i++ )
	{
		for( int b = 0; b < 2; b++ )
		{
			const idVec3& v = settings.boundingBoxes[i][b];
			if( !AASFile_IsValidBinaryFloat( v.x ) || !AASFile_IsValidBinaryFloat( v.y ) || !AASFile_IsValidBinaryFloat( v.z ) )
			{
				common->Warning( "WriteBinary '%s': settings bbox %d has non-finite or extreme float", baasFileName.c_str(), i );
				return false;
			}
		}
	}
	if( !AASFile_IsValidBinaryFloat( settings.gravity.x ) || !AASFile_IsValidBinaryFloat( settings.gravity.y ) || !AASFile_IsValidBinaryFloat( settings.gravity.z ) ||
			!AASFile_IsValidBinaryFloat( settings.maxStepHeight ) || !AASFile_IsValidBinaryFloat( settings.maxBarrierHeight ) ||
			!AASFile_IsValidBinaryFloat( settings.maxWaterJumpHeight ) || !AASFile_IsValidBinaryFloat( settings.maxFallHeight ) ||
			!AASFile_IsValidBinaryFloat( settings.minFloorCos ) )
	{
		common->Warning( "WriteBinary '%s': settings float parameter is non-finite or extreme", baasFileName.c_str() );
		return false;
	}

	// Support legacy-only in-memory files gracefully via local temporary CSR tables
	idList<uint32, TAG_AAS> tmpOffset;
	idList<aasReachHot_t, TAG_AAS> tmpHot;
	idList<aasReachCold_t, TAG_AAS> tmpCold;
	idList<aasReachSpecial_t, TAG_AAS> tmpSpec;

	const uint32* roffPtr = areaReachOffset.Ptr();
	int roffCount = areaReachOffset.Num();
	const aasReachHot_t* rhotPtr = reachHot.Ptr();
	const aasReachCold_t* rcldPtr = reachCold.Ptr();
	const aasReachSpecial_t* specPtr = specialReaches.Ptr();
	int numReach = reachHot.Num();
	int numSpec = specialReaches.Num();

	if( !HasFlatReach() )
	{
		const int numAreas = areas.Num();
		uint64 total = 0;
		for( int a = 0; a < numAreas; a++ )
		{
			for( const idReachability* reach = areas[a].legacyReach; reach != NULL; reach = reach->next )
			{
				total++;
			}
		}
		if( total > ( uint64 )INT_MAX )
		{
			common->Warning( "WriteBinary '%s': reachability count exceeds INT_MAX", baasFileName.c_str() );
			return false;
		}
		tmpOffset.SetNum( numAreas + 1 );
		tmpHot.SetNum( ( int )total );
		tmpCold.SetNum( ( int )total );
		uint32 cursor = 0;
		for( int a = 0; a < numAreas; a++ )
		{
			tmpOffset[a] = cursor;
			uint32 ord = 0;
			for( const idReachability* reach = areas[a].legacyReach; reach != NULL; reach = reach->next, ord++ )
			{
				if( reach->toAreaNum < 0 || reach->toAreaNum >= numAreas )
				{
					common->Warning( "WriteBinary '%s': reachability target %d out of range [0, %d)",
									 baasFileName.c_str(), reach->toAreaNum, numAreas );
					return false;
				}
				aasReachHot_t& hot = tmpHot[( int )cursor];
				hot.travelType = reach->travelType;
				hot.toAreaNum = reach->toAreaNum;
				hot.fromAreaNum = a;
				hot.travelTime = reach->travelTime;
				hot.number = ( uint16 )( ( ord > 0xFFFFu ) ? 0xFFFFu : ord );

				aasReachCold_t& cold = tmpCold[( int )cursor];
				cold.start = reach->start;
				cold.end = reach->end;
				cold.edgeNum = reach->edgeNum;

				if( reach->travelType == TFL_SPECIAL )
				{
					aasReachSpecial_t& sp = tmpSpec.Alloc();
					sp.reachId = cursor;
					sp.dict = static_cast<const idReachability_Special*>( reach )->dict;
				}
				cursor++;
			}
		}
		tmpOffset[numAreas] = cursor;
		roffPtr = tmpOffset.Ptr();
		roffCount = tmpOffset.Num();
		rhotPtr = tmpHot.Ptr();
		rcldPtr = tmpCold.Ptr();
		specPtr = tmpSpec.Ptr();
		numReach = tmpHot.Num();
		numSpec = tmpSpec.Num();
	}

	idList<byte, TAG_AAS> settBuf;
	SerializeSettingsBinary( settings, settBuf );

	idList<byte, TAG_AAS> specBuf;
	SerializeSpecialBinary( specPtr, numSpec, specBuf );

	// Compute packed section CRCs before opening / streaming header
	idList<byte, TAG_AAS> chunkBuf;
	chunkBuf.SetNum( BAAS_IO_CHUNK_BYTES );

	unsigned int faceCRC = 0;
	CRC32_InitChecksum( faceCRC );
	for( int base = 0; base < faces.Num(); )
	{
		const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskFace_t );
		const int rows = Min( faces.Num() - base, maxRows );
		baasDiskFace_t* dst = ( baasDiskFace_t* )chunkBuf.Ptr();
		for( int i = 0; i < rows; i++ )
		{
			PackDiskFace( faces[base + i], dst[i] );
		}
		CRC32_UpdateChecksum( faceCRC, dst, rows * ( int )sizeof( baasDiskFace_t ) );
		base += rows;
	}
	CRC32_FinishChecksum( faceCRC );

	unsigned int areaCRC = 0;
	CRC32_InitChecksum( areaCRC );
	for( int base = 0; base < areas.Num(); )
	{
		const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskArea_t );
		const int rows = Min( areas.Num() - base, maxRows );
		baasDiskArea_t* dst = ( baasDiskArea_t* )chunkBuf.Ptr();
		for( int i = 0; i < rows; i++ )
		{
			PackDiskArea( areas[base + i], dst[i] );
		}
		CRC32_UpdateChecksum( areaCRC, dst, rows * ( int )sizeof( baasDiskArea_t ) );
		base += rows;
	}
	CRC32_FinishChecksum( areaCRC );

	unsigned int portCRC = 0;
	CRC32_InitChecksum( portCRC );
	for( int base = 0; base < portals.Num(); )
	{
		const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskPortal_t );
		const int rows = Min( portals.Num() - base, maxRows );
		baasDiskPortal_t* dst = ( baasDiskPortal_t* )chunkBuf.Ptr();
		for( int i = 0; i < rows; i++ )
		{
			PackDiskPortal( portals[base + i], dst[i] );
		}
		CRC32_UpdateChecksum( portCRC, dst, rows * ( int )sizeof( baasDiskPortal_t ) );
		base += rows;
	}
	CRC32_FinishChecksum( portCRC );

	static const char sectionNames[BAAS_REQUIRED_SECTION_COUNT][4] =
	{
		{ 'S', 'E', 'T', 'T' },
		{ 'P', 'L', 'A', 'N' },
		{ 'V', 'E', 'R', 'T' },
		{ 'E', 'D', 'G', 'E' },
		{ 'E', 'I', 'D', 'X' },
		{ 'F', 'A', 'C', 'E' },
		{ 'F', 'I', 'D', 'X' },
		{ 'A', 'R', 'E', 'A' },
		{ 'N', 'O', 'D', 'E' },
		{ 'P', 'O', 'R', 'T' },
		{ 'P', 'I', 'D', 'X' },
		{ 'C', 'L', 'U', 'S' },
		{ 'R', 'O', 'F', 'F' },
		{ 'R', 'H', 'O', 'T' },
		{ 'R', 'C', 'L', 'D' },
		{ 'S', 'P', 'E', 'C' }
	};

	for( int r = 0; r < numReach; r++ )
	{
		const idVec3& st = rcldPtr[r].start;
		const idVec3& en = rcldPtr[r].end;
		if( !AASFile_IsValidBinaryFloat( st.x ) || !AASFile_IsValidBinaryFloat( st.y ) || !AASFile_IsValidBinaryFloat( st.z ) ||
				!AASFile_IsValidBinaryFloat( en.x ) || !AASFile_IsValidBinaryFloat( en.y ) || !AASFile_IsValidBinaryFloat( en.z ) )
		{
			common->Warning( "WriteBinary '%s': reach %d endpoint has non-finite or extreme float", baasFileName.c_str(), r );
			return false;
		}
	}

	const bool hasPropSection = ( propRecords.Num() > 0 );
	baasPropSectionHeader_t hdrProp;
	memset( &hdrProp, 0, sizeof( hdrProp ) );
	uint64 propRecordsBytes = 0;
	uint64 propHullBytes = 0;
	uint64 propOffsetBytes = 0;
	uint64 propIdsBytes = 0;
	uint64 propSectionSize = 0;
	unsigned int propCRC = 0;

	if( hasPropSection )
	{
		if( propRecords.Num() > INT_MAX / 2 ||
				areaPropOffset.Num() != areas.Num() + 1 ||
				areaPropOffset[0] != 0u ||
				areaPropOffset[areas.Num()] != ( uint32 )areaPropIds.Num() )
		{
			common->Warning( "WriteBinary '%s': invalid PROP CSR table sizes", baasFileName.c_str() );
			return false;
		}
		for( int v = 0; v < propHullVerts.Num(); v++ )
		{
			if( !AASFile_IsValidBinaryFloat( propHullVerts[v].x ) || !AASFile_IsValidBinaryFloat( propHullVerts[v].y ) )
			{
				common->Warning( "WriteBinary '%s': PROP hull vertex %d has invalid float", baasFileName.c_str(), v );
				return false;
			}
		}
		for( int p = 0; p < propRecords.Num(); p++ )
		{
			const baasPropRecord_t& rec = propRecords[p];
			if( rec.reserved != 0u ||
					rec.mapEntityIndex < 1 || rec.mapEntityIndex >= INT_MAX ||
					( rec.flags & ~( BAAS_PROP_FLAG_SOLID | BAAS_PROP_FLAG_FORCE_OBSTACLE ) ) != 0u ||
					!AASFile_IsValidBinaryFloat( rec.boundsMin.x ) || !AASFile_IsValidBinaryFloat( rec.boundsMin.y ) ||
					!AASFile_IsValidBinaryFloat( rec.boundsMax.x ) || !AASFile_IsValidBinaryFloat( rec.boundsMax.y ) ||
					!AASFile_IsValidBinaryFloat( rec.minZ ) || !AASFile_IsValidBinaryFloat( rec.maxZ ) ||
					rec.boundsMin.x > rec.boundsMax.x || rec.boundsMin.y > rec.boundsMax.y || rec.minZ > rec.maxZ ||
					rec.numHullVerts < 3 || rec.numHullVerts > BAAS_PROP_MAX_HULL_VERTS ||
					( uint64 )rec.firstHullVert + ( uint64 )rec.numHullVerts > ( uint64 )propHullVerts.Num() ||
					!AAS_IsStrictlyConvexCCWHull2D( &propHullVerts[( int )rec.firstHullVert], ( int )rec.numHullVerts ) )
			{
				common->Warning( "WriteBinary '%s': PROP record %d failed validation", baasFileName.c_str(), p );
				return false;
			}
		}
		for( int a = 0; a < areas.Num(); a++ )
		{
			if( areaPropOffset[a] > areaPropOffset[a + 1] )
			{
				common->Warning( "WriteBinary '%s': PROP areaPropOffset not monotonic at area %d", baasFileName.c_str(), a );
				return false;
			}
		}
		for( int k = 0; k < areaPropIds.Num(); k++ )
		{
			if( areaPropIds[k] >= ( uint32 )propRecords.Num() )
			{
				common->Warning( "WriteBinary '%s': PROP areaPropIds[%d] out of range", baasFileName.c_str(), k );
				return false;
			}
		}

		hdrProp.version = BAAS_PROP_VERSION;
		hdrProp.numProps = ( uint32 )propRecords.Num();
		hdrProp.numHullVerts = ( uint32 )propHullVerts.Num();
		hdrProp.numAreaPropIds = ( uint32 )areaPropIds.Num();

		propRecordsBytes = ( uint64 )propRecords.Num() * ( uint64 )sizeof( baasPropRecord_t );
		propHullBytes = ( uint64 )propHullVerts.Num() * ( uint64 )sizeof( idVec2 );
		propOffsetBytes = ( uint64 )areaPropOffset.Num() * ( uint64 )sizeof( uint32 );
		propIdsBytes = ( uint64 )areaPropIds.Num() * ( uint64 )sizeof( uint32 );
		propSectionSize = ( uint64 )sizeof( baasPropSectionHeader_t ) + propRecordsBytes + propHullBytes + propOffsetBytes + propIdsBytes;
		if( propSectionSize > ( uint64 )INT_MAX )
		{
			common->Warning( "WriteBinary '%s': PROP section exceeds 2 GiB limit", baasFileName.c_str() );
			return false;
		}

		CRC32_InitChecksum( propCRC );
		CRC32_UpdateChecksum( propCRC, &hdrProp, ( int )sizeof( hdrProp ) );
		if( propRecordsBytes > 0 )
		{
			CRC32_UpdateChecksum( propCRC, propRecords.Ptr(), ( int )propRecordsBytes );
		}
		if( propHullBytes > 0 )
		{
			CRC32_UpdateChecksum( propCRC, propHullVerts.Ptr(), ( int )propHullBytes );
		}
		if( propOffsetBytes > 0 )
		{
			CRC32_UpdateChecksum( propCRC, areaPropOffset.Ptr(), ( int )propOffsetBytes );
		}
		if( propIdsBytes > 0 )
		{
			CRC32_UpdateChecksum( propCRC, areaPropIds.Ptr(), ( int )propIdsBytes );
		}
		CRC32_FinishChecksum( propCRC );
	}

	const uint32 numSections = hasPropSection ? ( BAAS_REQUIRED_SECTION_COUNT + 1u ) : BAAS_REQUIRED_SECTION_COUNT;
	const uint64 sectionSizes[BAAS_REQUIRED_SECTION_COUNT + 1] =
	{
		( uint64 )settBuf.Num(),
		( uint64 )planeList.Num() * sizeof( idPlane ),
		( uint64 )vertices.Num() * sizeof( aasVertex_t ),
		( uint64 )edges.Num() * sizeof( aasEdge_t ),
		( uint64 )edgeIndex.Num() * sizeof( aasIndex_t ),
		( uint64 )faces.Num() * sizeof( baasDiskFace_t ),
		( uint64 )faceIndex.Num() * sizeof( aasIndex_t ),
		( uint64 )areas.Num() * sizeof( baasDiskArea_t ),
		( uint64 )nodes.Num() * sizeof( aasNode_t ),
		( uint64 )portals.Num() * sizeof( baasDiskPortal_t ),
		( uint64 )portalIndex.Num() * sizeof( aasIndex_t ),
		( uint64 )clusters.Num() * sizeof( aasCluster_t ),
		( uint64 )roffCount * sizeof( uint32 ),
		( uint64 )numReach * sizeof( aasReachHot_t ),
		( uint64 )numReach * sizeof( aasReachCold_t ),
		( uint64 )specBuf.Num(),
		propSectionSize
	};

	static const char propFourCC[4] = { 'P', 'R', 'O', 'P' };
	baasSectionDirEntry_t dirEntries[BAAS_REQUIRED_SECTION_COUNT + 1];
	uint64 curOffset = sizeof( baasHeader_t );
	for( uint32 s = 0; s < numSections; s++ )
	{
		const uint64 sz = sectionSizes[s];
		const uint64 pad = ( uint64 )ComputeSectionPad( sz );
		if( sz > ( uint64 )INT_MAX || curOffset > ( uint64 )INT_MAX - sz - pad )
		{
			common->Warning( "WriteBinary '%s': file size exceeds 2 GiB limit", baasFileName.c_str() );
			return false;
		}
		memset( &dirEntries[s], 0, sizeof( dirEntries[s] ) );
		memcpy( dirEntries[s].fourCC, ( s < BAAS_REQUIRED_SECTION_COUNT ) ? sectionNames[s] : propFourCC, 4 );
		dirEntries[s].flags = 0;
		dirEntries[s].offset = curOffset;
		dirEntries[s].size = sz;
		dirEntries[s].reserved = 0;
		curOffset += sz + pad;
	}

	const uint64 dirBytes = ( uint64 )numSections * ( uint64 )sizeof( baasSectionDirEntry_t );
	if( curOffset > ( uint64 )INT_MAX - dirBytes )
	{
		common->Warning( "WriteBinary '%s': file size exceeds 2 GiB limit", baasFileName.c_str() );
		return false;
	}

	const uint32 sectionCRCs[BAAS_REQUIRED_SECTION_COUNT + 1] =
	{
		CRC32_BlockChecksum( settBuf.Ptr(), settBuf.Num() ),
		CRC32_BlockChecksum( planeList.Ptr(), ( int )sectionSizes[1] ),
		CRC32_BlockChecksum( vertices.Ptr(), ( int )sectionSizes[2] ),
		CRC32_BlockChecksum( edges.Ptr(), ( int )sectionSizes[3] ),
		CRC32_BlockChecksum( edgeIndex.Ptr(), ( int )sectionSizes[4] ),
		faceCRC,
		CRC32_BlockChecksum( faceIndex.Ptr(), ( int )sectionSizes[6] ),
		areaCRC,
		CRC32_BlockChecksum( nodes.Ptr(), ( int )sectionSizes[8] ),
		portCRC,
		CRC32_BlockChecksum( portalIndex.Ptr(), ( int )sectionSizes[10] ),
		CRC32_BlockChecksum( clusters.Ptr(), ( int )sectionSizes[11] ),
		CRC32_BlockChecksum( roffPtr, ( int )sectionSizes[12] ),
		CRC32_BlockChecksum( rhotPtr, ( int )sectionSizes[13] ),
		CRC32_BlockChecksum( rcldPtr, ( int )sectionSizes[14] ),
		CRC32_BlockChecksum( specBuf.Ptr(), specBuf.Num() ),
		( uint32 )propCRC
	};
	for( uint32 s = 0; s < numSections; s++ )
	{
		dirEntries[s].crc32 = sectionCRCs[s];
	}
	const uint64 sectionDirOffset = curOffset;
	const uint32 sectionsCRC = CRC32_BlockChecksum( dirEntries, ( int )dirBytes );

	const uint64 computedHash64 = ( reachesNormalized && crc == mapFileCRC && contentHash64 != 0 )
								  ? contentHash64
								  : AASFile_ComputeContentHash64(
									  mapFileCRC, settings, planeList, vertices, edges, edgeIndex,
									  faces, faceIndex, areas, nodes, portals, portalIndex, clusters,
									  HasFlatReach(), areaReachOffset, reachHot, reachCold, this );

	baasHeader_t hdr;
	memset( &hdr, 0, sizeof( hdr ) );
	memcpy( hdr.magic, BAAS_MAGIC, sizeof( hdr.magic ) );
	hdr.formatVersion = BAAS_FORMAT_VERSION;
	hdr.flags = BAAS_FLAG_CENTERS_BOUNDS | BAAS_FLAG_HAS_SECTIONS |
				( aas_runtimeFixes.GetBool() ? BAAS_FLAG_RUNTIME_FIXES_F5 : 0u );
	hdr.geometryCRC = ( uint32 )mapFileCRC;
	hdr.contentHash64 = computedHash64;
	hdr.buildNumber = ( uint32 )BUILD_NUMBER;
	hdr.settingsHash32 = settings.ComputeHash32();
	hdr.numPlanes = ( uint32 )planeList.Num();
	hdr.numVertices = ( uint32 )vertices.Num();
	hdr.numEdges = ( uint32 )edges.Num();
	hdr.numEdgeIndex = ( uint32 )edgeIndex.Num();
	hdr.numFaces = ( uint32 )faces.Num();
	hdr.numFaceIndex = ( uint32 )faceIndex.Num();
	hdr.numAreas = ( uint32 )areas.Num();
	hdr.numNodes = ( uint32 )nodes.Num();
	hdr.numPortals = ( uint32 )portals.Num();
	hdr.numPortalIndex = ( uint32 )portalIndex.Num();
	hdr.numClusters = ( uint32 )clusters.Num();
	hdr.numReach = ( uint32 )numReach;
	hdr.numSpecialReach = ( uint32 )numSpec;
	hdr.numSections = numSections;
	hdr.sectionDirOffset = sectionDirOffset;
	hdr.maxTreeDepth = ( uint32 )treeDepth;
	hdr.sectionsCRC32 = sectionsCRC;
	hdr.propBakeCRC = propBakeCRC;
	hdr.headerCRC32 = CRC32_BlockChecksum( &hdr, ( int )offsetof( baasHeader_t, headerCRC32 ) );

	common->Printf( "writing %s\n", baasFileName.c_str() );

	idFile* rawFile = fileSystem->OpenFileWrite( baasFileName, "fs_basepath" );
	if( rawFile == NULL )
	{
		common->Warning( "Error opening %s", baasFileName.c_str() );
		return false;
	}

	idFile_WriteBuffer bufferedFile;
	bufferedFile.Init( rawFile );

	if( !WriteAllBytes( &bufferedFile, &hdr, sizeof( hdr ) ) )
	{
		common->Warning( "Error writing %s header", baasFileName.c_str() );
		return false;
	}

	const void* rawPtrs[BAAS_REQUIRED_SECTION_COUNT] =
	{
		settBuf.Ptr(),
		planeList.Ptr(),
		vertices.Ptr(),
		edges.Ptr(),
		edgeIndex.Ptr(),
		NULL, // FACE packed
		faceIndex.Ptr(),
		NULL, // AREA packed
		nodes.Ptr(),
		NULL, // PORT packed
		portalIndex.Ptr(),
		clusters.Ptr(),
		roffPtr,
		rhotPtr,
		rcldPtr,
		specBuf.Ptr()
	};

	bool ok = true;
	for( uint32 s = 0; ok && s < BAAS_REQUIRED_SECTION_COUNT; s++ )
	{
		if( s == 5 )
		{
			for( int base = 0; base < faces.Num(); )
			{
				const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskFace_t );
				const int rows = Min( faces.Num() - base, maxRows );
				baasDiskFace_t* dst = ( baasDiskFace_t* )chunkBuf.Ptr();
				for( int i = 0; i < rows; i++ )
				{
					PackDiskFace( faces[base + i], dst[i] );
				}
				if( !WriteAllBytes( &bufferedFile, dst, ( uint64 )rows * sizeof( baasDiskFace_t ) ) )
				{
					ok = false;
					break;
				}
				base += rows;
			}
		}
		else if( s == 7 )
		{
			for( int base = 0; base < areas.Num(); )
			{
				const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskArea_t );
				const int rows = Min( areas.Num() - base, maxRows );
				baasDiskArea_t* dst = ( baasDiskArea_t* )chunkBuf.Ptr();
				for( int i = 0; i < rows; i++ )
				{
					PackDiskArea( areas[base + i], dst[i] );
				}
				if( !WriteAllBytes( &bufferedFile, dst, ( uint64 )rows * sizeof( baasDiskArea_t ) ) )
				{
					ok = false;
					break;
				}
				base += rows;
			}
		}
		else if( s == 9 )
		{
			for( int base = 0; base < portals.Num(); )
			{
				const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskPortal_t );
				const int rows = Min( portals.Num() - base, maxRows );
				baasDiskPortal_t* dst = ( baasDiskPortal_t* )chunkBuf.Ptr();
				for( int i = 0; i < rows; i++ )
				{
					PackDiskPortal( portals[base + i], dst[i] );
				}
				if( !WriteAllBytes( &bufferedFile, dst, ( uint64 )rows * sizeof( baasDiskPortal_t ) ) )
				{
					ok = false;
					break;
				}
				base += rows;
			}
		}
		else
		{
			ok = WriteAllBytes( &bufferedFile, rawPtrs[s], sectionSizes[s] );
		}

		if( ok )
		{
			ok = WriteZeroPad( &bufferedFile, ComputeSectionPad( sectionSizes[s] ) );
		}
	}

	if( ok && hasPropSection )
	{
		ok = WriteAllBytes( &bufferedFile, &hdrProp, sizeof( hdrProp ) );
		if( ok && propRecordsBytes > 0 )
		{
			ok = WriteAllBytes( &bufferedFile, propRecords.Ptr(), propRecordsBytes );
		}
		if( ok && propHullBytes > 0 )
		{
			ok = WriteAllBytes( &bufferedFile, propHullVerts.Ptr(), propHullBytes );
		}
		if( ok && propOffsetBytes > 0 )
		{
			ok = WriteAllBytes( &bufferedFile, areaPropOffset.Ptr(), propOffsetBytes );
		}
		if( ok && propIdsBytes > 0 )
		{
			ok = WriteAllBytes( &bufferedFile, areaPropIds.Ptr(), propIdsBytes );
		}
		if( ok )
		{
			ok = WriteZeroPad( &bufferedFile, ComputeSectionPad( propSectionSize ) );
		}
	}

	if( ok )
	{
		ok = WriteAllBytes( &bufferedFile, dirEntries, dirBytes );
	}

	if( !ok || !bufferedFile.Close() )
	{
		common->Warning( "Error writing %s", baasFileName.c_str() );
		return false;
	}

	common->Printf( "done.\n" );
	return true;
}

/*
================
idAASFileLocal::LoadBinary
================
*/
bool idAASFileLocal::LoadBinary( const idStr& baasFileName, unsigned int mapFileCRC )
{
	const bool census = unlikely( aasLoadCensus.GetBool() );
	const uint64 loadStartUs = census ? Sys_Microseconds() : 0;

	idFile* fp = fileSystem->OpenFileRead( baasFileName );
	if( fp == NULL )
	{
		return false;
	}

	struct fileCloser_t
	{
		idFile* f;
		~fileCloser_t()
		{
			if( f != NULL )
			{
				fileSystem->CloseFile( f );
			}
		}
	} closer = { fp };

	const int fileLenInt = fp->Length();
	if( fileLenInt < ( int )sizeof( baasHeader_t ) )
	{
		common->Warning( "LoadBinary '%s': truncated header (%d bytes)", baasFileName.c_str(), fileLenInt );
		return false;
	}
	const uint64 fileLen = ( uint64 )fileLenInt;

	baasHeader_t hdr;
	if( fp->Read( &hdr, sizeof( hdr ) ) != ( int )sizeof( hdr ) )
	{
		common->Warning( "LoadBinary '%s': failed to read header", baasFileName.c_str() );
		return false;
	}

	static constexpr uint32 knownFlags = BAAS_FLAG_CENTERS_BOUNDS | BAAS_FLAG_RUNTIME_FIXES_F5 | BAAS_FLAG_HAS_SECTIONS;
	if( memcmp( hdr.magic, BAAS_MAGIC, sizeof( hdr.magic ) ) != 0 ||
			hdr.formatVersion != BAAS_FORMAT_VERSION ||
			( hdr.flags & BAAS_FLAG_HAS_SECTIONS ) == 0 ||
			( hdr.flags & ~knownFlags ) != 0 ||
			hdr.reserved[0] != 0 || hdr.reserved[1] != 0 || hdr.reserved[2] != 0 || hdr.reserved[3] != 0 )
	{
		common->Warning( "LoadBinary '%s': invalid header magic/version/flags", baasFileName.c_str() );
		return false;
	}

	const uint32 expectedHeaderCRC = CRC32_BlockChecksum( &hdr, ( int )offsetof( baasHeader_t, headerCRC32 ) );
	if( hdr.headerCRC32 != expectedHeaderCRC )
	{
		common->Warning( "LoadBinary '%s': header CRC mismatch (0x%08x != 0x%08x)",
						 baasFileName.c_str(), hdr.headerCRC32, expectedHeaderCRC );
		return false;
	}

	if( hdr.maxTreeDepth > MAX_AAS_TREE_DEPTH )
	{
		common->Warning( "LoadBinary '%s': maxTreeDepth %u exceeds %d",
						 baasFileName.c_str(), hdr.maxTreeDepth, MAX_AAS_TREE_DEPTH );
		return false;
	}

	if( hdr.numSections < BAAS_REQUIRED_SECTION_COUNT || hdr.numSections > BAAS_MAX_SECTIONS )
	{
		common->Warning( "LoadBinary '%s': invalid section count %u", baasFileName.c_str(), hdr.numSections );
		return false;
	}

	if( hdr.sectionDirOffset < sizeof( baasHeader_t ) ||
			( hdr.sectionDirOffset & 15ull ) != 0ull ||
			hdr.sectionDirOffset > ( uint64 )INT_MAX )
	{
		common->Warning( "LoadBinary '%s': invalid sectionDirOffset %llu",
						 baasFileName.c_str(), ( unsigned long long )hdr.sectionDirOffset );
		return false;
	}

	const uint64 dirBytes = ( uint64 )hdr.numSections * ( uint64 )sizeof( baasSectionDirEntry_t );
	if( hdr.sectionDirOffset > fileLen || dirBytes > fileLen - hdr.sectionDirOffset )
	{
		common->Warning( "LoadBinary '%s': section directory out of file bounds", baasFileName.c_str() );
		return false;
	}

	if( hdr.numPlanes > ( uint32 )INT_MAX ||
			hdr.numVertices > ( uint32 )INT_MAX ||
			hdr.numEdges > ( uint32 )INT_MAX ||
			hdr.numEdgeIndex > ( uint32 )INT_MAX ||
			hdr.numFaces > ( uint32 )INT_MAX ||
			hdr.numFaceIndex > ( uint32 )INT_MAX ||
			hdr.numAreas > ( uint32 )INT_MAX ||
			hdr.numNodes > ( uint32 )INT_MAX ||
			hdr.numPortals > ( uint32 )INT_MAX ||
			hdr.numPortalIndex > ( uint32 )INT_MAX ||
			hdr.numClusters > ( uint32 )INT_MAX ||
			hdr.numReach > ( uint32 )INT_MAX ||
			hdr.numSpecialReach > ( uint32 )INT_MAX ||
			hdr.numAreas >= ( uint32 )INT_MAX )
	{
		common->Warning( "LoadBinary '%s': header element count exceeds INT_MAX", baasFileName.c_str() );
		return false;
	}

	if( mapFileCRC != 0 && hdr.geometryCRC != ( uint32 )mapFileCRC )
	{
		common->Warning( "AAS binary '%s' is out of date", baasFileName.c_str() );
		return false;
	}

	baasSectionDirEntry_t dirEntries[BAAS_MAX_SECTIONS];
	if( fp->Seek( ( long )hdr.sectionDirOffset, FS_SEEK_SET ) != 0 ||
			!ReadAllBytes( fp, dirEntries, dirBytes ) )
	{
		common->Warning( "LoadBinary '%s': failed to read section directory", baasFileName.c_str() );
		return false;
	}

	const uint32 actualSectionsCRC = CRC32_BlockChecksum( dirEntries, ( int )dirBytes );
	if( actualSectionsCRC != hdr.sectionsCRC32 )
	{
		common->Warning( "LoadBinary '%s': section directory CRC mismatch (0x%08x != 0x%08x)",
						 baasFileName.c_str(), actualSectionsCRC, hdr.sectionsCRC32 );
		return false;
	}

	for( uint32 i = 0; i < hdr.numSections; i++ )
	{
		const baasSectionDirEntry_t& e = dirEntries[i];
		if( e.flags != 0 ||
				e.reserved != 0 ||
				e.offset < sizeof( baasHeader_t ) ||
				( e.offset & 15ull ) != 0ull ||
				e.size > hdr.sectionDirOffset ||
				e.offset > hdr.sectionDirOffset - e.size ||
				e.size > ( uint64 )INT_MAX )
		{
			common->Warning( "LoadBinary '%s': invalid section[%u] bounds", baasFileName.c_str(), i );
			return false;
		}
		for( uint32 j = i + 1; j < hdr.numSections; j++ )
		{
			if( memcmp( e.fourCC, dirEntries[j].fourCC, 4 ) == 0 )
			{
				common->Warning( "LoadBinary '%s': duplicate section fourCC", baasFileName.c_str() );
				return false;
			}
		}
	}

	uint32 readOrder[BAAS_MAX_SECTIONS];
	for( uint32 i = 0; i < hdr.numSections; i++ )
	{
		readOrder[i] = i;
	}
	for( uint32 i = 1; i < hdr.numSections; i++ )
	{
		const uint32 key = readOrder[i];
		uint32 j = i;
		while( j > 0 && dirEntries[readOrder[j - 1]].offset > dirEntries[key].offset )
		{
			readOrder[j] = readOrder[j - 1];
			j--;
		}
		readOrder[j] = key;
	}
	for( uint32 k = 1; k < hdr.numSections; k++ )
	{
		const baasSectionDirEntry_t& prev = dirEntries[readOrder[k - 1]];
		const baasSectionDirEntry_t& curr = dirEntries[readOrder[k]];
		if( prev.offset + prev.size > curr.offset )
		{
			common->Warning( "LoadBinary '%s': overlapping section spans", baasFileName.c_str() );
			return false;
		}
	}

	static const char reqNames[BAAS_REQUIRED_SECTION_COUNT][4] =
	{
		{ 'S', 'E', 'T', 'T' },
		{ 'P', 'L', 'A', 'N' },
		{ 'V', 'E', 'R', 'T' },
		{ 'E', 'D', 'G', 'E' },
		{ 'E', 'I', 'D', 'X' },
		{ 'F', 'A', 'C', 'E' },
		{ 'F', 'I', 'D', 'X' },
		{ 'A', 'R', 'E', 'A' },
		{ 'N', 'O', 'D', 'E' },
		{ 'P', 'O', 'R', 'T' },
		{ 'P', 'I', 'D', 'X' },
		{ 'C', 'L', 'U', 'S' },
		{ 'R', 'O', 'F', 'F' },
		{ 'R', 'H', 'O', 'T' },
		{ 'R', 'C', 'L', 'D' },
		{ 'S', 'P', 'E', 'C' }
	};
	const uint64 expectedFixedSizes[BAAS_REQUIRED_SECTION_COUNT] =
	{
		0ull, // SETT checked via range
		( uint64 )hdr.numPlanes * sizeof( idPlane ),
		( uint64 )hdr.numVertices * sizeof( aasVertex_t ),
		( uint64 )hdr.numEdges * sizeof( aasEdge_t ),
		( uint64 )hdr.numEdgeIndex * sizeof( aasIndex_t ),
		( uint64 )hdr.numFaces * sizeof( baasDiskFace_t ),
		( uint64 )hdr.numFaceIndex * sizeof( aasIndex_t ),
		( uint64 )hdr.numAreas * sizeof( baasDiskArea_t ),
		( uint64 )hdr.numNodes * sizeof( aasNode_t ),
		( uint64 )hdr.numPortals * sizeof( baasDiskPortal_t ),
		( uint64 )hdr.numPortalIndex * sizeof( aasIndex_t ),
		( uint64 )hdr.numClusters * sizeof( aasCluster_t ),
		( ( uint64 )hdr.numAreas + 1ull ) * sizeof( uint32 ),
		( uint64 )hdr.numReach * sizeof( aasReachHot_t ),
		( uint64 )hdr.numReach * sizeof( aasReachCold_t ),
		0ull // SPEC checked >= 4
	};

	int secRole[BAAS_MAX_SECTIONS];
	for( uint32 i = 0; i < hdr.numSections; i++ )
	{
		secRole[i] = -1;
	}
	for( uint32 r = 0; r < BAAS_REQUIRED_SECTION_COUNT; r++ )
	{
		const int idx = FindSectionIndex( dirEntries, hdr.numSections, reqNames[r] );
		if( idx < 0 )
		{
			common->Warning( "LoadBinary '%s': missing required section %.4s", baasFileName.c_str(), reqNames[r] );
			return false;
		}
		const uint64 sz = dirEntries[idx].size;
		if( r == 0 )
		{
			if( sz < 56ull || sz > BAAS_MAX_SETT_BYTES )
			{
				common->Warning( "LoadBinary '%s': invalid SETT size %llu", baasFileName.c_str(), ( unsigned long long )sz );
				return false;
			}
		}
		else if( r == 15 )
		{
			if( sz < 4ull )
			{
				common->Warning( "LoadBinary '%s': invalid SPEC size %llu", baasFileName.c_str(), ( unsigned long long )sz );
				return false;
			}
		}
		else if( sz != expectedFixedSizes[r] )
		{
			common->Warning( "LoadBinary '%s': section %.4s size mismatch (%llu != %llu)",
							 baasFileName.c_str(), reqNames[r], ( unsigned long long )sz, ( unsigned long long )expectedFixedSizes[r] );
			return false;
		}
		secRole[idx] = ( int )r;
	}

	static const char propFourCC[4] = { 'P', 'R', 'O', 'P' };
	const int propSecIdx = FindSectionIndex( dirEntries, hdr.numSections, propFourCC );
	if( propSecIdx >= 0 )
	{
		if( dirEntries[propSecIdx].size < sizeof( baasPropSectionHeader_t ) )
		{
			common->Warning( "LoadBinary '%s': PROP section too small (%llu bytes)",
							 baasFileName.c_str(), ( unsigned long long )dirEntries[propSecIdx].size );
			return false;
		}
		secRole[propSecIdx] = 16;
	}

	idStr canonical = baasFileName;
	canonical.IStripTrailingOnce( ".tmp" );
	canonical.IStripTrailingOnce( ".baas" );
	name = canonical;
	crc = hdr.geometryCRC;
	fileTime = fp->Timestamp();

	common->Printf( "[Load AAS]\n" );
	common->Printf( "loading %s\n", baasFileName.c_str() );

	Clear();
	if( census )
	{
		g_aasLoadCensus = {};
	}

	idList<byte, TAG_AAS> scratch;
	scratch.SetNum( BAAS_IO_CHUNK_BYTES );

	auto failClean = [&]() -> bool
	{
		Clear();
		name.Empty();
		settings = idAASSettings();
		crc = 0;
		fileTime = 0;
		loadedPath.Empty();
		loadedBinary = false;
		return false;
	};

	uint64 curFilePos = hdr.sectionDirOffset + dirBytes;
	for( uint32 k = 0; k < hdr.numSections; k++ )
	{
		const uint32 secIdx = readOrder[k];
		const baasSectionDirEntry_t& entry = dirEntries[secIdx];
		if( entry.offset > curFilePos && entry.offset - curFilePos <= ( uint64 )scratch.Num() )
		{
			if( !ReadAllBytes( fp, scratch.Ptr(), entry.offset - curFilePos ) )
			{
				common->Warning( "LoadBinary '%s': read failed skipping gap to %.4s", baasFileName.c_str(), entry.fourCC );
				return failClean();
			}
		}
		else if( curFilePos != entry.offset )
		{
			if( fp->Seek( ( long )entry.offset, FS_SEEK_SET ) != 0 )
			{
				common->Warning( "LoadBinary '%s': seek failed to section %.4s", baasFileName.c_str(), entry.fourCC );
				return failClean();
			}
		}

		const int role = secRole[secIdx];
		const uint64 sz = entry.size;
		uint32 actualCRC = 0;

		if( role == 0 ) // SETT
		{
			idList<byte, TAG_AAS> buf;
			buf.SetNum( ( int )sz );
			if( !ReadAllBytes( fp, buf.Ptr(), sz ) )
			{
				common->Warning( "LoadBinary '%s': read failed on SETT", baasFileName.c_str() );
				return failClean();
			}
			actualCRC = CRC32_BlockChecksum( buf.Ptr(), ( int )sz );
			if( actualCRC != entry.crc32 ||
					!DeserializeSettingsBinary( buf.Ptr(), buf.Num(), settings ) ||
					settings.ComputeHash32() != hdr.settingsHash32 )
			{
				common->Warning( "LoadBinary '%s': invalid SETT payload or hash mismatch", baasFileName.c_str() );
				return failClean();
			}
		}
		else if( role == 5 ) // FACE
		{
			faces.SetNum( ( int )hdr.numFaces );
			unsigned int crcAcc = 0;
			CRC32_InitChecksum( crcAcc );
			for( int base = 0; base < faces.Num(); )
			{
				const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskFace_t );
				const int rows = Min( faces.Num() - base, maxRows );
				const uint64 chunkBytes = ( uint64 )rows * sizeof( baasDiskFace_t );
				if( !ReadAllBytes( fp, scratch.Ptr(), chunkBytes ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, scratch.Ptr(), ( int )chunkBytes );
				const baasDiskFace_t* src = ( const baasDiskFace_t* )scratch.Ptr();
				for( int i = 0; i < rows; i++ )
				{
					if( src[i].pad0 != 0 )
					{
						common->Warning( "LoadBinary '%s': nonzero FACE pad0 at face %d", baasFileName.c_str(), base + i );
						return failClean();
					}
					UnpackDiskFace( src[i], faces[base + i] );
				}
				base += rows;
			}
			CRC32_FinishChecksum( crcAcc );
			actualCRC = crcAcc;
			if( actualCRC != entry.crc32 )
			{
				common->Warning( "LoadBinary '%s': FACE CRC mismatch", baasFileName.c_str() );
				return failClean();
			}
		}
		else if( role == 7 ) // AREA
		{
			areas.SetNum( ( int )hdr.numAreas );
			for( int i = 0; i < areas.Num(); i++ )
			{
				areas[i].legacyReach = NULL;
				areas[i].legacyRevReach = NULL;
			}
			unsigned int crcAcc = 0;
			CRC32_InitChecksum( crcAcc );
			for( int base = 0; base < areas.Num(); )
			{
				const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskArea_t );
				const int rows = Min( areas.Num() - base, maxRows );
				const uint64 chunkBytes = ( uint64 )rows * sizeof( baasDiskArea_t );
				if( !ReadAllBytes( fp, scratch.Ptr(), chunkBytes ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, scratch.Ptr(), ( int )chunkBytes );
				const baasDiskArea_t* src = ( const baasDiskArea_t* )scratch.Ptr();
				for( int i = 0; i < rows; i++ )
				{
					UnpackDiskArea( src[i], areas[base + i] );
					areas[base + i].travelFlags = AreaContentsTravelFlags( base + i );
				}
				base += rows;
			}
			CRC32_FinishChecksum( crcAcc );
			actualCRC = crcAcc;
			if( actualCRC != entry.crc32 )
			{
				common->Warning( "LoadBinary '%s': AREA CRC mismatch", baasFileName.c_str() );
				return failClean();
			}
		}
		else if( role == 9 ) // PORT
		{
			portals.SetNum( ( int )hdr.numPortals );
			unsigned int crcAcc = 0;
			CRC32_InitChecksum( crcAcc );
			for( int base = 0; base < portals.Num(); )
			{
				const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskPortal_t );
				const int rows = Min( portals.Num() - base, maxRows );
				const uint64 chunkBytes = ( uint64 )rows * sizeof( baasDiskPortal_t );
				if( !ReadAllBytes( fp, scratch.Ptr(), chunkBytes ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, scratch.Ptr(), ( int )chunkBytes );
				const baasDiskPortal_t* src = ( const baasDiskPortal_t* )scratch.Ptr();
				for( int i = 0; i < rows; i++ )
				{
					UnpackDiskPortal( src[i], portals[base + i] );
				}
				base += rows;
			}
			CRC32_FinishChecksum( crcAcc );
			actualCRC = crcAcc;
			if( actualCRC != entry.crc32 )
			{
				common->Warning( "LoadBinary '%s': PORT CRC mismatch", baasFileName.c_str() );
				return failClean();
			}
		}
		else if( role == 15 ) // SPEC
		{
			idList<byte, TAG_AAS> buf;
			buf.SetNum( ( int )sz );
			if( !ReadAllBytes( fp, buf.Ptr(), sz ) )
			{
				common->Warning( "LoadBinary '%s': read failed on SPEC", baasFileName.c_str() );
				return failClean();
			}
			actualCRC = CRC32_BlockChecksum( buf.Ptr(), ( int )sz );
			if( actualCRC != entry.crc32 ||
					!DeserializeSpecialBinary( buf.Ptr(), buf.Num(), hdr.numSpecialReach, hdr.numReach, specialReaches ) )
			{
				common->Warning( "LoadBinary '%s': invalid SPEC payload", baasFileName.c_str() );
				return failClean();
			}
		}
		else if( role == 16 ) // PROP (WP-AD8)
		{
			baasPropSectionHeader_t hdrProp;
			if( !ReadAllBytes( fp, &hdrProp, sizeof( hdrProp ) ) )
			{
				common->Warning( "LoadBinary '%s': read failed on PROP header", baasFileName.c_str() );
				return failClean();
			}
			if( hdrProp.version != BAAS_PROP_VERSION ||
					hdrProp.numProps > ( uint32 )( INT_MAX / 2 ) ||
					hdrProp.numHullVerts > ( uint32 )( INT_MAX / ( int )sizeof( idVec2 ) ) ||
					hdrProp.numAreaPropIds > ( uint32 )( INT_MAX / ( int )sizeof( uint32 ) ) )
			{
				common->Warning( "LoadBinary '%s': invalid PROP header (version=%u props=%u verts=%u ids=%u)",
								 baasFileName.c_str(), hdrProp.version, hdrProp.numProps, hdrProp.numHullVerts, hdrProp.numAreaPropIds );
				return failClean();
			}
			const uint64 propRecordsBytes = ( uint64 )hdrProp.numProps * ( uint64 )sizeof( baasPropRecord_t );
			const uint64 propHullBytes = ( uint64 )hdrProp.numHullVerts * ( uint64 )sizeof( idVec2 );
			const uint64 propOffsetBytes = ( ( uint64 )hdr.numAreas + 1ull ) * ( uint64 )sizeof( uint32 );
			const uint64 propIdsBytes = ( uint64 )hdrProp.numAreaPropIds * ( uint64 )sizeof( uint32 );
			const uint64 expectedPropBytes = ( uint64 )sizeof( baasPropSectionHeader_t ) + propRecordsBytes + propHullBytes + propOffsetBytes + propIdsBytes;
			if( expectedPropBytes != sz )
			{
				common->Warning( "LoadBinary '%s': PROP section size mismatch (%llu != %llu)",
								 baasFileName.c_str(), ( unsigned long long )sz, ( unsigned long long )expectedPropBytes );
				return failClean();
			}

			propRecords.SetNum( ( int )hdrProp.numProps );
			propHullVerts.SetNum( ( int )hdrProp.numHullVerts );
			areaPropOffset.SetNum( ( int )hdr.numAreas + 1 );
			areaPropIds.SetNum( ( int )hdrProp.numAreaPropIds );

			unsigned int crcAcc = 0;
			CRC32_InitChecksum( crcAcc );
			CRC32_UpdateChecksum( crcAcc, &hdrProp, ( int )sizeof( hdrProp ) );
			if( propRecordsBytes > 0 )
			{
				if( !ReadAllBytes( fp, propRecords.Ptr(), propRecordsBytes ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, propRecords.Ptr(), ( int )propRecordsBytes );
			}
			if( propHullBytes > 0 )
			{
				if( !ReadAllBytes( fp, propHullVerts.Ptr(), propHullBytes ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, propHullVerts.Ptr(), ( int )propHullBytes );
			}
			if( propOffsetBytes > 0 )
			{
				if( !ReadAllBytes( fp, areaPropOffset.Ptr(), propOffsetBytes ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, areaPropOffset.Ptr(), ( int )propOffsetBytes );
			}
			if( propIdsBytes > 0 )
			{
				if( !ReadAllBytes( fp, areaPropIds.Ptr(), propIdsBytes ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, areaPropIds.Ptr(), ( int )propIdsBytes );
			}
			CRC32_FinishChecksum( crcAcc );
			if( crcAcc != entry.crc32 )
			{
				common->Warning( "LoadBinary '%s': PROP CRC mismatch", baasFileName.c_str() );
				return failClean();
			}

			for( uint32 v = 0; v < hdrProp.numHullVerts; v++ )
			{
				if( !AASFile_IsValidBinaryFloat( propHullVerts[( int )v].x ) || !AASFile_IsValidBinaryFloat( propHullVerts[( int )v].y ) )
				{
					common->Warning( "LoadBinary '%s': PROP hull vertex %u has non-finite float", baasFileName.c_str(), v );
					return failClean();
				}
			}
			for( uint32 p = 0; p < hdrProp.numProps; p++ )
			{
				const baasPropRecord_t& rec = propRecords[( int )p];
				if( rec.reserved != 0u ||
						rec.mapEntityIndex < 1 || rec.mapEntityIndex >= INT_MAX ||
						( rec.flags & ~( BAAS_PROP_FLAG_SOLID | BAAS_PROP_FLAG_FORCE_OBSTACLE ) ) != 0u ||
						!AASFile_IsValidBinaryFloat( rec.boundsMin.x ) || !AASFile_IsValidBinaryFloat( rec.boundsMin.y ) ||
						!AASFile_IsValidBinaryFloat( rec.boundsMax.x ) || !AASFile_IsValidBinaryFloat( rec.boundsMax.y ) ||
						!AASFile_IsValidBinaryFloat( rec.minZ ) || !AASFile_IsValidBinaryFloat( rec.maxZ ) ||
						rec.boundsMin.x > rec.boundsMax.x || rec.boundsMin.y > rec.boundsMax.y || rec.minZ > rec.maxZ ||
						rec.numHullVerts < 3 || rec.numHullVerts > BAAS_PROP_MAX_HULL_VERTS ||
						( uint64 )rec.firstHullVert + ( uint64 )rec.numHullVerts > ( uint64 )hdrProp.numHullVerts ||
						!AAS_IsStrictlyConvexCCWHull2D( &propHullVerts[( int )rec.firstHullVert], ( int )rec.numHullVerts ) )
				{
					common->Warning( "LoadBinary '%s': PROP record %u invalid", baasFileName.c_str(), p );
					return failClean();
				}
			}
			if( areaPropOffset[0] != 0u || areaPropOffset[( int )hdr.numAreas] != hdrProp.numAreaPropIds )
			{
				common->Warning( "LoadBinary '%s': PROP areaPropOffset sentinel mismatch", baasFileName.c_str() );
				return failClean();
			}
			for( uint32 a = 0; a < hdr.numAreas; a++ )
			{
				if( areaPropOffset[( int )a] > areaPropOffset[( int )a + 1] )
				{
					common->Warning( "LoadBinary '%s': PROP areaPropOffset not monotonic at area %u", baasFileName.c_str(), a );
					return failClean();
				}
			}
			for( uint32 k = 0; k < hdrProp.numAreaPropIds; k++ )
			{
				if( areaPropIds[( int )k] >= hdrProp.numProps )
				{
					common->Warning( "LoadBinary '%s': PROP areaPropIds[%u] = %u out of range", baasFileName.c_str(), k, areaPropIds[( int )k] );
					return failClean();
				}
			}
			if( hdrProp.numProps == 0 )
			{
				areaPropOffset.Clear();
			}
		}
		else if( role >= 0 )
		{
			void* dst = NULL;
			switch( role )
			{
				case 1:
					planeList.SetNum( ( int )hdr.numPlanes );
					dst = planeList.Ptr();
					break;
				case 2:
					vertices.SetNum( ( int )hdr.numVertices );
					dst = vertices.Ptr();
					break;
				case 3:
					edges.SetNum( ( int )hdr.numEdges );
					dst = edges.Ptr();
					break;
				case 4:
					edgeIndex.SetNum( ( int )hdr.numEdgeIndex );
					dst = edgeIndex.Ptr();
					break;
				case 6:
					faceIndex.SetNum( ( int )hdr.numFaceIndex );
					dst = faceIndex.Ptr();
					break;
				case 8:
					nodes.SetNum( ( int )hdr.numNodes );
					dst = nodes.Ptr();
					break;
				case 10:
					portalIndex.SetNum( ( int )hdr.numPortalIndex );
					dst = portalIndex.Ptr();
					break;
				case 11:
					clusters.SetNum( ( int )hdr.numClusters );
					dst = clusters.Ptr();
					break;
				case 12:
					areaReachOffset.SetNum( ( int )hdr.numAreas + 1 );
					dst = areaReachOffset.Ptr();
					break;
				case 13:
					reachHot.SetNum( ( int )hdr.numReach );
					dst = reachHot.Ptr();
					break;
				case 14:
					reachCold.SetNum( ( int )hdr.numReach );
					dst = reachCold.Ptr();
					break;
			}
			if( sz > 0 && !ReadAllBytes( fp, dst, sz ) )
			{
				common->Warning( "LoadBinary '%s': read failed on %.4s", baasFileName.c_str(), entry.fourCC );
				return failClean();
			}
			actualCRC = CRC32_BlockChecksum( dst, ( int )sz );
			if( actualCRC != entry.crc32 )
			{
				common->Warning( "LoadBinary '%s': %.4s CRC mismatch", baasFileName.c_str(), entry.fourCC );
				return failClean();
			}
		}
		else
		{
			// Unknown trailing section (e.g. future extension): verify CRC32
			unsigned int crcAcc = 0;
			CRC32_InitChecksum( crcAcc );
			uint64 rem = sz;
			while( rem > 0 )
			{
				const int chunk = ( rem > ( uint64 )BAAS_IO_CHUNK_BYTES ) ? BAAS_IO_CHUNK_BYTES : ( int )rem;
				if( !ReadAllBytes( fp, scratch.Ptr(), ( uint64 )chunk ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, scratch.Ptr(), chunk );
				rem -= ( uint64 )chunk;
			}
			CRC32_FinishChecksum( crcAcc );
			if( crcAcc != entry.crc32 )
			{
				common->Warning( "LoadBinary '%s': extension section %.4s CRC mismatch", baasFileName.c_str(), entry.fourCC );
				return failClean();
			}
		}

		curFilePos = entry.offset + sz;
	}

	// Full structural index bounds validation
	if( ( areas.Num() > 1 && nodes.Num() < 2 ) ||
			( ( faces.Num() > 1 || nodes.Num() > 1 ) && planeList.Num() < 2 ) )
	{
		common->Warning( "LoadBinary '%s': missing BSP tree nodes or planes", baasFileName.c_str() );
		return failClean();
	}
	if( areas.Num() > 1 && clusters.Num() == 0 )
	{
		common->Warning( "LoadBinary '%s': missing cluster table", baasFileName.c_str() );
		return failClean();
	}

	if( vertices.Num() == 0 && ( edgeIndex.Num() > 0 || reachHot.Num() > 0 ) )
	{
		common->Warning( "LoadBinary '%s': non-empty edgeIndex/reach with 0 vertices", baasFileName.c_str() );
		return failClean();
	}
	if( edges.Num() == 0 && ( edgeIndex.Num() > 0 || reachHot.Num() > 0 ) )
	{
		common->Warning( "LoadBinary '%s': non-empty edgeIndex/reach with 0 edges", baasFileName.c_str() );
		return failClean();
	}

	for( int e = 0; e < edges.Num(); e++ )
	{
		if( e == 0 && vertices.Num() == 0 && edges[0].vertexNum[0] == 0 && edges[0].vertexNum[1] == 0 )
		{
			continue;
		}
		if( edges[e].vertexNum[0] < 0 || edges[e].vertexNum[0] >= vertices.Num() ||
				edges[e].vertexNum[1] < 0 || edges[e].vertexNum[1] >= vertices.Num() )
		{
			common->Warning( "LoadBinary '%s': edge %d vertex index out of range", baasFileName.c_str(), e );
			return failClean();
		}
	}

	for( int i = 0; i < edgeIndex.Num(); i++ )
	{
		if( edgeIndex[i] <= -edges.Num() || edgeIndex[i] >= edges.Num() )
		{
			common->Warning( "LoadBinary '%s': edgeIndex[%d] = %d out of range", baasFileName.c_str(), i, edgeIndex[i] );
			return failClean();
		}
	}

	for( int f = 0; f < faces.Num(); f++ )
	{
		const aasFace_t& face = faces[f];
		if( f == 0 )
		{
			if( planeList.Num() > 0 && ( face.planeNum < 0 || face.planeNum >= planeList.Num() ) )
			{
				common->Warning( "LoadBinary '%s': dummy face planeNum out of range", baasFileName.c_str() );
				return failClean();
			}
		}
		else
		{
			if( face.planeNum < 0 || face.planeNum >= planeList.Num() || ( face.planeNum ^ 1 ) >= planeList.Num() )
			{
				common->Warning( "LoadBinary '%s': face %d planeNum %d out of range", baasFileName.c_str(), f, face.planeNum );
				return failClean();
			}
		}
		if( face.firstEdge < 0 || face.numEdges < 0 ||
				( uint64 )face.firstEdge + ( uint64 )face.numEdges > ( uint64 )edgeIndex.Num() )
		{
			common->Warning( "LoadBinary '%s': face %d edge slice out of range", baasFileName.c_str(), f );
			return failClean();
		}
		if( areas.Num() == 0 )
		{
			if( face.areas[0] != 0 || face.areas[1] != 0 )
			{
				return failClean();
			}
		}
		else if( face.areas[0] < 0 || face.areas[0] >= areas.Num() ||
				 face.areas[1] < 0 || face.areas[1] >= areas.Num() )
		{
			common->Warning( "LoadBinary '%s': face %d area index out of range", baasFileName.c_str(), f );
			return failClean();
		}
	}

	for( int i = 0; i < faceIndex.Num(); i++ )
	{
		if( faceIndex[i] <= -faces.Num() || faceIndex[i] >= faces.Num() )
		{
			common->Warning( "LoadBinary '%s': faceIndex[%d] = %d out of range", baasFileName.c_str(), i, faceIndex[i] );
			return failClean();
		}
	}

	uint64 sumClusterReachable = 0;
	for( int c = 0; c < clusters.Num(); c++ )
	{
		const aasCluster_t& cl = clusters[c];
		if( cl.numAreas < 0 || cl.numReachableAreas < 0 || cl.numReachableAreas > cl.numAreas ||
				cl.numAreas > areas.Num() || cl.numReachableAreas > areas.Num() ||
				cl.firstPortal < 0 || cl.numPortals < 0 ||
				( uint64 )cl.firstPortal + ( uint64 )cl.numPortals > ( uint64 )portalIndex.Num() )
		{
			common->Warning( "LoadBinary '%s': cluster %d bounds invalid", baasFileName.c_str(), c );
			return failClean();
		}
		if( c == 0 && ( cl.numReachableAreas != 0 || cl.numPortals != 0 ) )
		{
			common->Warning( "LoadBinary '%s': dummy cluster 0 must have zero reachable areas and portals", baasFileName.c_str() );
			return failClean();
		}
		sumClusterReachable += ( uint64 )cl.numReachableAreas;
	}
	if( sumClusterReachable > ( uint64 )areas.Num() + 2ull * ( uint64 )portals.Num() ||
			sumClusterReachable > ( uint64 )INT_MAX ||
			( uint64 )clusters.Num() * ( uint64 )sizeof( void* ) + sumClusterReachable * ( uint64 )sizeof( void* ) > ( uint64 )INT_MAX )
	{
		common->Warning( "LoadBinary '%s': cluster reachable area total %llu overflows cache index",
						 baasFileName.c_str(), ( unsigned long long )sumClusterReachable );
		return failClean();
	}

	for( int i = 0; i < portalIndex.Num(); i++ )
	{
		if( portalIndex[i] < 0 || portalIndex[i] >= portals.Num() )
		{
			common->Warning( "LoadBinary '%s': portalIndex[%d] out of range", baasFileName.c_str(), i );
			return failClean();
		}
	}

	for( int p = 0; p < portals.Num(); p++ )
	{
		const aasPortal_t& pt = portals[p];
		if( ( areas.Num() == 0 && pt.areaNum != 0 ) ||
				( areas.Num() > 0 && ( pt.areaNum < 0 || pt.areaNum >= areas.Num() ) ) ||
				( clusters.Num() == 0 && ( pt.clusters[0] != 0 || pt.clusters[1] != 0 ) ) ||
				( clusters.Num() > 0 && ( pt.clusters[0] < 0 || pt.clusters[0] >= clusters.Num() ||
										 pt.clusters[1] < 0 || pt.clusters[1] >= clusters.Num() ) ) )
		{
			common->Warning( "LoadBinary '%s': portal %d index out of range", baasFileName.c_str(), p );
			return failClean();
		}
		if( p > 0 && ( pt.areaNum <= 0 || areas[pt.areaNum].cluster != -p ||
					   ( clusters.Num() > 0 && ( pt.clusters[0] == 0 || pt.clusters[1] == 0 ) ) ) )
		{
			common->Warning( "LoadBinary '%s': portal %d backlink or cluster invalid", baasFileName.c_str(), p );
			return failClean();
		}
		for( int s = 0; s < 2; s++ )
		{
			const int clIdx = pt.clusters[s];
			if( clIdx == 0 )
			{
				if( pt.clusterAreaNum[s] != 0 )
				{
					common->Warning( "LoadBinary '%s': portal %d clusterAreaNum[%d] nonzero for cluster 0", baasFileName.c_str(), p, s );
					return failClean();
				}
			}
			else if( pt.clusterAreaNum[s] < 0 || pt.clusterAreaNum[s] >= clusters[clIdx].numReachableAreas )
			{
				common->Warning( "LoadBinary '%s': portal %d clusterAreaNum[%d] out of range", baasFileName.c_str(), p, s );
				return failClean();
			}
		}
	}

	for( int a = 0; a < areas.Num(); a++ )
	{
		const aasArea_t& area = areas[a];
		if( area.firstFace < 0 || area.numFaces < 0 ||
				( uint64 )area.firstFace + ( uint64 )area.numFaces > ( uint64 )faceIndex.Num() )
		{
			common->Warning( "LoadBinary '%s': area %d face slice out of range", baasFileName.c_str(), a );
			return failClean();
		}
		if( area.cluster >= clusters.Num() ||
				( area.cluster == INT_MIN ) ||
				( area.cluster < 0 && -area.cluster >= portals.Num() ) ||
				( a > 0 && area.cluster == 0 && portals.Num() == 0 ) )
		{
			common->Warning( "LoadBinary '%s': area %d cluster %d out of range", baasFileName.c_str(), a, area.cluster );
			return failClean();
		}
		if( a > 0 && area.cluster > 0 )
		{
			const int clusterLim = ( ( area.flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) != 0 )
									   ? clusters[area.cluster].numReachableAreas
									   : clusters[area.cluster].numAreas;
			if( area.clusterAreaNum < 0 || area.clusterAreaNum >= clusterLim )
			{
				common->Warning( "LoadBinary '%s': area %d clusterAreaNum %d out of range", baasFileName.c_str(), a, area.clusterAreaNum );
				return failClean();
			}
		}
	}

	for( int n = 1; n < nodes.Num(); n++ )
	{
		if( nodes[n].planeNum < 0 || nodes[n].planeNum >= planeList.Num() || ( nodes[n].planeNum ^ 1 ) >= planeList.Num() )
		{
			common->Warning( "LoadBinary '%s': node %d planeNum %d out of range", baasFileName.c_str(), n, nodes[n].planeNum );
			return failClean();
		}
	}

	int verifiedDepth = 0;
	if( !ComputeSafeTreeDepth( nodes, areas.Num(), verifiedDepth ) )
	{
		common->Warning( "LoadBinary '%s': node tree invalid or depth %d exceeds %d", baasFileName.c_str(), verifiedDepth, MAX_AAS_TREE_DEPTH );
		return failClean();
	}

	if( areaReachOffset.Num() != areas.Num() + 1 ||
			areaReachOffset[0] != 0u ||
			areaReachOffset[areas.Num()] != ( uint32 )reachHot.Num() )
	{
		common->Warning( "LoadBinary '%s': areaReachOffset bounds invalid", baasFileName.c_str() );
		return failClean();
	}

	int specialSeen = 0;
	for( int a = 0; a < areas.Num(); a++ )
	{
		const uint32 begin = areaReachOffset[a];
		const uint32 end = areaReachOffset[a + 1];
		if( begin > end || end > ( uint32 )reachHot.Num() || ( end - begin ) > 0xFFFFu )
		{
			common->Warning( "LoadBinary '%s': area %d reach offset range invalid", baasFileName.c_str(), a );
			return failClean();
		}
		for( uint32 r = begin; r < end; r++ )
		{
			const aasReachHot_t& hot = reachHot[( int )r];
			const aasReachCold_t& cold = reachCold[( int )r];
			if( hot.fromAreaNum != a ||
					hot.toAreaNum < 0 || hot.toAreaNum >= areas.Num() ||
					hot.number != ( uint16 )( r - begin ) ||
					( edges.Num() == 0 && cold.edgeNum != 0 ) ||
					( edges.Num() > 0 && ( cold.edgeNum <= -edges.Num() || cold.edgeNum >= edges.Num() ) ) )
			{
				common->Warning( "LoadBinary '%s': reach %u index/field out of range", baasFileName.c_str(), r );
				return failClean();
			}
			if( hot.travelType == TFL_SPECIAL )
			{
				if( specialSeen >= specialReaches.Num() || specialReaches[specialSeen].reachId != r )
				{
					common->Warning( "LoadBinary '%s': missing/misordered special dict for reach %u", baasFileName.c_str(), r );
					return failClean();
				}
				specialSeen++;
			}
		}
	}
	if( specialSeen != specialReaches.Num() )
	{
		common->Warning( "LoadBinary '%s': unused special dict entries (%d != %d)",
						 baasFileName.c_str(), specialSeen, specialReaches.Num() );
		return failClean();
	}

	BuildReverseReachCSR();
	flatReachBuilt = true;
	reachesNormalized = true;

	const bool useFlat = aas_flatReach.GetBool();
	const bool verifyFlat = useFlat && AAS_FlatReachVerifyEnabled();
	if( !useFlat || verifyFlat )
	{
		for( int a = 0; a < areas.Num(); a++ )
		{
			const uint32 begin = areaReachOffset[a];
			const uint32 end = areaReachOffset[a + 1];
			const uint32 num = end - begin;
			for( uint32 k = num; k > 0; k-- )
			{
				const uint32 r = begin + k - 1;
				const aasReachHot_t& hot = reachHot[( int )r];
				const aasReachCold_t& cold = reachCold[( int )r];
				idReachability* newReach = NULL;
				if( ( hot.travelType & TFL_SPECIAL ) != 0 )
				{
					idReachability_Special* sp = new( TAG_AAS ) idReachability_Special();
					if( hot.travelType == TFL_SPECIAL )
					{
						const idDict* d = GetReachSpecialDict( r );
						if( d != NULL )
						{
							sp->dict = *d;
						}
					}
					newReach = sp;
				}
				else
				{
					newReach = new( TAG_AAS ) idReachability();
				}
				newReach->travelType = hot.travelType;
				newReach->toAreaNum = hot.toAreaNum;
				newReach->fromAreaNum = a;
				newReach->start = cold.start;
				newReach->end = cold.end;
				newReach->edgeNum = cold.edgeNum;
				newReach->travelTime = hot.travelTime;
				newReach->number = hot.number;
				newReach->disableCount = 0;
				newReach->areaTravelTimes = NULL;
				newReach->rev_next = NULL;
				newReach->next = areas[a].legacyReach;
				areas[a].legacyReach = newReach;
			}
		}
		const uint64 savedLinkUs = g_aasLoadCensus.linkRevReachUs;
		LinkReversedReachability();
		if( useFlat )
		{
			g_aasLoadCensus.linkRevReachUs = savedLinkUs;
		}
		legacyReachBuilt = true;
#if !defined( ID_RETAIL )
		if( verifyFlat )
		{
			VerifyFlatReachAgainstLegacy();
		}
#endif
		if( !useFlat )
		{
			ClearFlatReachabilities();
		}
	}

	const bool hasPrebaked = ( hdr.flags & BAAS_FLAG_CENTERS_BOUNDS ) != 0;
	const bool fileF5 = ( hdr.flags & BAAS_FLAG_RUNTIME_FIXES_F5 ) != 0;
	const bool recomputeAreas = ( !hasPrebaked || fileF5 != aas_runtimeFixes.GetBool() );
	if( recomputeAreas )
	{
		FinishAreas();
	}

	crc = hdr.geometryCRC;
	loadedPath = baasFileName;
	loadedBinary = true;
	bakedRuntimeFixes = recomputeAreas ? aas_runtimeFixes.GetBool() : fileF5;
	contentHash64 = hdr.contentHash64;
	sectionsCRC32 = hdr.sectionsCRC32;
	propBakeCRC = hdr.propBakeCRC;

	const uint64 computed = ComputeContentHash64();
	if( computed != hdr.contentHash64 )
	{
		common->Warning( "LoadBinary '%s': contentHash64 mismatch (header=0x%016llx computed=0x%016llx)",
						 baasFileName.c_str(), ( unsigned long long )hdr.contentHash64, ( unsigned long long )computed );
		return failClean();
	}

	common->UpdateLevelLoadPacifier();
	common->Printf( "done.\n" );

	if( census )
	{
		g_aasLoadCensus.numReach = ( uint64 )hdr.numReach;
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
		common->Printf( "aasLoadCensus [load-baas]: %s parseTotalUs=%llu linkRevReachUs=%llu finishAreasUs=%llu numAreas=%llu numReach=%llu reachHeapBytesEst=%llu (%.2f MB)\n",
						baasFileName.c_str(),
						( unsigned long long )g_aasLoadCensus.parseTotalUs,
						( unsigned long long )g_aasLoadCensus.linkRevReachUs,
						( unsigned long long )g_aasLoadCensus.finishAreasUs,
						( unsigned long long )g_aasLoadCensus.numAreas,
						( unsigned long long )g_aasLoadCensus.numReach,
						( unsigned long long )g_aasLoadCensus.reachHeapBytesEst,
						( double )g_aasLoadCensus.reachHeapBytesEst / ( 1024.0 * 1024.0 ) );
	}

	return true;
}


/*
================
idAASFile::ReadBinaryHeader
================
*/
bool idAASFile::ReadBinaryHeader( const char* baasPath, baasHeader_t& outHeader )
{
	if( baasPath == NULL || baasPath[0] == '\0' )
	{
		return false;
	}
	const int layer = fileSystem->GetFileLayer( baasPath );
	if( layer < 0 )
	{
		return false;
	}
	baasHeader_t hdr;
	const int bytesRead = fileSystem->ReadFilePrefix( baasPath, &hdr, ( int )sizeof( hdr ), layer );
	if( bytesRead != ( int )sizeof( hdr ) )
	{
		return false;
	}
	static constexpr uint32 knownFlags = BAAS_FLAG_CENTERS_BOUNDS | BAAS_FLAG_RUNTIME_FIXES_F5 | BAAS_FLAG_HAS_SECTIONS;
	if( memcmp( hdr.magic, BAAS_MAGIC, sizeof( hdr.magic ) ) != 0 ||
			hdr.formatVersion != BAAS_FORMAT_VERSION ||
			( hdr.flags & BAAS_FLAG_HAS_SECTIONS ) == 0 ||
			( hdr.flags & ~knownFlags ) != 0 ||
			hdr.reserved[0] != 0 || hdr.reserved[1] != 0 || hdr.reserved[2] != 0 || hdr.reserved[3] != 0 )
	{
		return false;
	}
	const uint32 expectedCRC = CRC32_BlockChecksum( &hdr, ( int )offsetof( baasHeader_t, headerCRC32 ) );
	if( hdr.headerCRC32 != expectedCRC )
	{
		return false;
	}
	outHeader = hdr;
	return true;
}

/*
================
idAASFile::ShouldPreferBinary
================
*/
bool idAASFile::ShouldPreferBinary( const char* aasCanonicalPath, unsigned int expectedGeometryCRC, bool warnIfShadowed, baasHeader_t* outHeader, ID_TIME_T* outBinaryTime )
{
	if( outBinaryTime != NULL )
	{
		*outBinaryTime = FILE_NOT_FOUND_TIMESTAMP;
	}
	if( !aas_loadBinary.GetBool() || aasCanonicalPath == NULL || aasCanonicalPath[0] == '\0' )
	{
		return false;
	}

	idStr canonical = aasCanonicalPath;
	canonical.IStripTrailingOnce( ".baas" );
	const idStr baasPath = canonical + ".baas";

	resolvedFile_t binLoc;
	if( !fileSystem->LocateFile( baasPath.c_str(), binLoc, FSFLAG_SEARCH_DIRS ) )
	{
		return false;
	}
	if( outBinaryTime != NULL )
	{
		*outBinaryTime = binLoc.timestamp;
	}

	resolvedFile_t txtLoc;
	if( fileSystem->LocateFile( canonical.c_str(), txtLoc, FSFLAG_SEARCH_DIRS ) )
	{
		const bool multiLayer = ( fileSystem->GetNumLayers() > 1 );
		const int binLayer = multiLayer ? fileSystem->GetFileLayer( baasPath.c_str() ) : 0;
		const int txtLayer = multiLayer ? fileSystem->GetFileLayer( canonical.c_str() ) : 0;
		if( multiLayer && binLayer >= 0 && txtLayer > binLayer )
		{
			if( warnIfShadowed )
			{
				common->Warning( "AAS '%s' is in higher layer (%d > %d) than '%s'; loading ASCII .aas",
								 canonical.c_str(), txtLayer, binLayer, baasPath.c_str() );
			}
			return false;
		}
		if( ( !multiLayer || ( binLayer >= 0 && txtLayer == binLayer ) ) &&
				binLoc.timestamp > 0 && txtLoc.timestamp > 0 && txtLoc.timestamp > binLoc.timestamp )
		{
			if( warnIfShadowed )
			{
				common->Warning( "AAS '%s' is newer than '%s'; loading ASCII .aas",
								 canonical.c_str(), baasPath.c_str() );
			}
			return false;
		}
	}

	baasHeader_t hdr;
	if( !ReadBinaryHeader( baasPath.c_str(), hdr ) )
	{
		return false;
	}
	if( expectedGeometryCRC != 0 && hdr.geometryCRC != expectedGeometryCRC )
	{
		return false;
	}
	if( outHeader != NULL )
	{
		*outHeader = hdr;
	}
	return true;
}

