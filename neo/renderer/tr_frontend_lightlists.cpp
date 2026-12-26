/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014 Robert Beckebans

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

#include "RenderCommon.h"
#include "RenderWorld_local.h"
// ---- TRACK V: the froxel fog's frontend hooks ----
#include "VolumetricFog.h"
// ---- END TRACK V ----

/*
==========================================================================================

THE LIGHT-LIST CORE

Pure functions over the flat tables of LightLists.h. Nothing from here down to the banner
THE ENGINE SIDE reads a cvar, a global or the clock, or names a type of the renderer: the
same text compiles in an offline test behind a shim of idLib, which checks it against brute
force.

==========================================================================================
*/

/*
==========================================================================================

	Arena

==========================================================================================
*/

/*
====================
R_LightListAlloc

A bump inside the view's one block. Lifetime: the frame ( the block is R_FrameAlloc'd ).
Running out is a sizing bug in R_LightListArenaBytes, never data: fatal.
====================
*/
void* R_LightListAlloc( lightListArena_t& arena, int bytes )
{
	const int at = ( arena.used + 15 ) & ~15;
	if( bytes < 0 || at + bytes > arena.size )
	{
		LL_FATAL( "R_LightListAlloc: arena too small" );
		return NULL;
	}
	arena.used = at + bytes;
	return arena.base + at;
}

/*
====================
R_LightListArenaBytes

Everything R_LightListSetup and R_LightListNumber carve, rounded per allocation. The tile bits and
the pool are separate blocks: they upload as buffers of their own.
====================
*/
int R_LightListArenaBytes( const lightListParms_t& parms, int numLights )
{
	int bytes = 0;
	bytes += 16 + Max( numLights, 1 ) * ( int )sizeof( int );					// recordOfLight
	bytes += 16 + LL_MAX_RECORDS * ( int )sizeof( int );						// lightOfRecord
	bytes += 2 * ( 16 + LL_MAX_RECORDS * ( int )sizeof( uint16 ) );				// features, importanceRank
	bytes += 16 + LL_MAX_RECORDS * ( int )sizeof( lightListRect_t );			// rect
	bytes += 16 + parms.numBins * LL_BIN_STRIDE * ( int )sizeof( uint32 );		// bins
	bytes += 16 + Max( numLights, 1 ) * ( int )sizeof( uint32 );				// R_LightListNumber's importance order
	return bytes;
}

/*
==========================================================================================

	First hook: the grid, the numbering, the bins, the tile rectangles

==========================================================================================
*/

/*
====================
R_LightListSetup
====================
*/
void R_LightListSetup( const lightListParms_t& parms, int numLights, lightListTables_t& t, lightListArena_t& arena )
{
	memset( &t, 0, sizeof( t ) );
	t.parms = parms;
	t.tilesX = ( parms.width + parms.tileSize - 1 ) / parms.tileSize;
	t.tilesY = ( parms.height + parms.tileSize - 1 ) / parms.tileSize;
	if( parms.tileSize < 1 || t.tilesX > LL_MAX_TILES || t.tilesY > LL_MAX_TILES || parms.numBins < 1 || parms.numBins > LL_MAX_BINS
			|| parms.poolCap > LL_MAX_POOL || parms.poolCap < LL_POOL_FIRST )
	{
		LL_FATAL( "R_LightListSetup: parms out of range" );
	}
	t.binScale = ( float )parms.numBins / parms.binFar;
	t.numLights = numLights;

	t.recordOfLight = ( int* )R_LightListAlloc( arena, Max( numLights, 1 ) * ( int )sizeof( int ) );
	t.lightOfRecord = ( int* )R_LightListAlloc( arena, LL_MAX_RECORDS * ( int )sizeof( int ) );
	t.features = ( uint16* )R_LightListAlloc( arena, LL_MAX_RECORDS * ( int )sizeof( uint16 ) );
	t.importanceRank = ( uint16* )R_LightListAlloc( arena, LL_MAX_RECORDS * ( int )sizeof( uint16 ) );
	t.rect = ( lightListRect_t* )R_LightListAlloc( arena, LL_MAX_RECORDS * ( int )sizeof( lightListRect_t ) );
	t.bins = ( uint32* )R_LightListAlloc( arena, parms.numBins * LL_BIN_STRIDE * ( int )sizeof( uint32 ) );
}

/*
====================
R_LightListNumber

Who gets a record, and which index. Importance ( scissor area, larger first; ties by input
order ) decides who survives LL_MAX_RECORDS; the survivors are then ordered by class ( narrow
clustered, wide clustered, fog-only ) and, inside each class, by the integer key
( far bin << 11 | rank ). Record 0 is the primary sun's whether or not one exists. Then the bins
( one range per class ) and every record's tile rectangle, which is the light's own scissor in
tiles: nothing is projected again. Pure: lights in, t out.
====================
*/
class idSort_LightListImportance : public idSort_Quick< uint32, idSort_LightListImportance >
{
public:
	const lightListLight_t* lights;
	int Compare( const uint32& a, const uint32& b ) const
	{
		if( lights[a].importance != lights[b].importance )
		{
			return ( lights[a].importance > lights[b].importance ) ? -1 : 1;
		}
		return ( int )a - ( int )b;			// a total order: idSort_Quick is not stable
	}
};

static void R_LightListRadixSort( uint32* keys, uint32* scratch, int num )	// 26-bit unique keys ( class 2, bin 13, rank 11 ), LSD, three 9-bit digits
{
	uint32* src = keys;
	uint32* dst = scratch;
	for( int shift = 0; shift < 27; shift += 9 )
	{
		int count[513];
		memset( count, 0, sizeof( count ) );
		for( int i = 0; i < num; i++ )
		{
			count[ ( ( src[i] >> shift ) & 511 ) + 1 ]++;
		}
		for( int d = 0; d < 512; d++ )
		{
			count[d + 1] += count[d];
		}
		for( int i = 0; i < num; i++ )
		{
			dst[ count[ ( src[i] >> shift ) & 511 ]++ ] = src[i];
		}
		uint32* swap = src;
		src = dst;
		dst = swap;
	}
	if( src != keys )
	{
		memcpy( keys, src, num * sizeof( uint32 ) );
	}
}

void R_LightListNumber( const lightListLight_t* lights, int numLights, lightListTables_t& t, lightListArena_t& arena )
{
	const int numBins = t.parms.numBins;

	uint32* order = ( uint32* )R_LightListAlloc( arena, Max( numLights, 1 ) * ( int )sizeof( uint32 ) );
	for( int i = 0; i < numLights; i++ )
	{
		order[i] = ( uint32 )i;
	}
	idSort_LightListImportance byImportance;
	byImportance.lights = lights;
	byImportance.Sort( order, ( unsigned int )numLights );

	// 1. the sun takes record 0; the others survive in importance order, LL_MAX_RECORDS - 1 of them
	int sun = -1;
	int survivor[LL_MAX_RECORDS];					// survivor rank -> input light
	uint32 keys[LL_MAX_RECORDS];
	uint32 scratch[LL_MAX_RECORDS];
	int numKept = 0;
	t.numCapped = 0;
	for( int rank = 0; rank < numLights; rank++ )
	{
		const int i = ( int )order[rank];
		const lightListLight_t& L = lights[i];
		if( L.primarySun && sun < 0 )
		{
			sun = i;
			continue;
		}
		if( L.zMax <= 0.0f || L.x0 > L.x1 || L.y0 > L.y1 )
		{
			continue;								// wholly behind the eye, or no pixel: lights nothing on screen
		}
		if( numKept == LL_MAX_RECORDS - 1 )
		{
			t.numCapped++;							// keeps the legacy path; counted, never silent
			continue;
		}
		const float extent = L.zMax - Max( L.zMin, 0.0f );
		const uint32 cls = !L.clustered ? 2u : ( ( extent >= t.parms.wideDepth ) ? 1u : 0u );
		const uint32 farBin = ( uint32 )R_LightListBinIndex( t, L.zMax );
		survivor[numKept] = i;
		keys[numKept] = ( cls << 24 ) | ( farBin << LL_RANK_BITS ) | ( uint32 )numKept;
		numKept++;
	}

	// 2. class, then far bin, then survivor rank: one unique integer each, the same order everywhere
	R_LightListRadixSort( keys, scratch, numKept );

	for( int i = 0; i < numLights; i++ )
	{
		t.recordOfLight[i] = -1;
	}
	t.numRecords = 1 + numKept;
	t.firstWide = 1;
	t.firstFogOnly = 1;
	t.lightOfRecord[0] = sun;
	t.features[0] = ( sun >= 0 ) ? lights[sun].features : 0;
	t.importanceRank[0] = 0;
	t.sunListed = ( sun >= 0 && lights[sun].clustered ) ? 1 : 0;
	t.rect[0].x0 = 1;								// the sun is never binned: no tile bit, no bin
	t.rect[0].x1 = 0;
	t.rect[0].y0 = 1;
	t.rect[0].y1 = 0;
	if( sun >= 0 )
	{
		t.recordOfLight[sun] = 0;
	}
	const int maxTileX = t.tilesX - 1;
	const int maxTileY = t.tilesY - 1;
	for( int r = 1; r < t.numRecords; r++ )
	{
		const uint32 key = keys[r - 1];
		const int rank = ( int )( key & ( ( 1u << LL_RANK_BITS ) - 1 ) );
		const int i = survivor[rank];
		const lightListLight_t& L = lights[i];
		t.lightOfRecord[r] = i;
		t.recordOfLight[i] = r;
		t.features[r] = L.features;
		t.importanceRank[r] = ( uint16 )rank;
		t.rect[r].x0 = ( int16 )idMath::ClampInt( 0, maxTileX, L.x0 / t.parms.tileSize );
		t.rect[r].x1 = ( int16 )idMath::ClampInt( 0, maxTileX, L.x1 / t.parms.tileSize );
		t.rect[r].y0 = ( int16 )idMath::ClampInt( 0, maxTileY, L.y0 / t.parms.tileSize );
		t.rect[r].y1 = ( int16 )idMath::ClampInt( 0, maxTileY, L.y1 / t.parms.tileSize );
		const uint32 cls = key >> 24;
		if( cls == 0 )
		{
			t.firstWide = r + 1;
		}
		if( cls <= 1 )
		{
			t.firstFogOnly = r + 1;
		}
	}
	t.firstWide = Max( t.firstWide, 1 );
	t.firstFogOnly = Max( t.firstFogOnly, t.firstWide );
	t.wordsPerTile = ( t.numRecords + 31 ) / 32;
	t.wordsPerSurf = ( t.firstFogOnly + 31 ) / 32;

	// 3. bins: walking records in index order, the first to reach a bin is its lo and the last its hi, per class
	for( int b = 0; b < numBins * LL_BIN_STRIDE; b++ )
	{
		t.bins[b] = ( ( b % LL_BIN_STRIDE ) == 3 ) ? 0u : LL_RANGE_EMPTY;
	}
	for( int r = 1; r < t.numRecords; r++ )
	{
		const lightListLight_t& L = lights[ t.lightOfRecord[r] ];
		const int cls = ( r < t.firstWide ) ? 0 : ( ( r < t.firstFogOnly ) ? 1 : 2 );
		const int b1 = R_LightListBinIndex( t, L.zMax );
		for( int b = R_LightListBinIndex( t, L.zMin ); b <= b1; b++ )
		{
			uint32& bin = t.bins[ b * LL_BIN_STRIDE + cls ];
			bin = Min( bin & 0xFFFFu, ( uint32 )r ) | ( ( uint32 )r << 16 );
		}
	}
}

/*
====================
R_LightListTileRows

One job per band of tile rows ( D79, the R_AddLights pattern ). A job writes only its own rows,
so any split of the rows gives the same bits.
====================
*/
void R_LightListTileRows( const lightListTables_t& t, int row0, int row1, uint32* tileBits )
{
	for( int r = 1; r < t.numRecords; r++ )
	{
		const lightListRect_t& rc = t.rect[r];
		const int y0 = Max( ( int )rc.y0, row0 );
		const int y1 = Min( ( int )rc.y1, row1 - 1 );
		if( rc.x0 > rc.x1 || y0 > y1 )
		{
			continue;
		}
		const uint32 bit = 1u << ( r & 31 );
		const int wordIndex = r >> 5;
		for( int y = y0; y <= y1; y++ )
		{
			uint32* row = tileBits + ( y * t.tilesX ) * t.wordsPerTile + wordIndex;
			for( int x = rc.x0; x <= rc.x1; x++ )
			{
				row[ x * t.wordsPerTile ] |= bit;
			}
		}
	}
}

static ID_INLINE int R_LightListBitCount( uint32 v )
{
	v = v - ( ( v >> 1 ) & 0x55555555u );
	v = ( v & 0x33333333u ) + ( ( v >> 2 ) & 0x33333333u );
	return ( int )( ( ( ( v + ( v >> 4 ) ) & 0x0F0F0F0Fu ) * 0x01010101u ) >> 24 );
}

static ID_INLINE int R_LightListLowBit( uint32 v )		// index of the lowest set bit; v != 0
{
	return R_LightListBitCount( ( v & ( 0u - v ) ) - 1u );
}

/*
====================
R_LightListCandidates
====================
*/
int R_LightListCandidates( const lightListTables_t& t, const uint32* tileBits, const uint32* mask, int px, int py, float viewZ,
						   int* out, int maxOut )
{
	const uint32* bin = t.bins + R_LightListBinIndex( t, viewZ ) * LL_BIN_STRIDE;
	const uint32* words = tileBits + ( ( py / t.parms.tileSize ) * t.tilesX + px / t.parms.tileSize ) * t.wordsPerTile;
	int num = 0;
	if( mask != NULL && ( mask[0] & 1u ) != 0 )
	{
		if( out != NULL && num < maxOut )
		{
			out[num] = 0;							// the sun: never binned, listed through bit 0
		}
		num++;
	}
	for( int range = 0; range < 2; range++ )		// narrow, then wide: ascending record order throughout
	{
		const int lo = ( int )( bin[range] & 0xFFFFu );
		const int hi = ( int )( bin[range] >> 16 );
		for( int w = lo >> 5; w <= ( hi >> 5 ) && lo <= hi; w++ )
		{
			uint32 m = words[w] & R_LightListWordMask( w, lo, hi );
			if( mask != NULL )
			{
				m &= mask[w];
			}
			while( m != 0 )
			{
				if( out != NULL && num < maxOut )
				{
					out[num] = w * 32 + R_LightListLowBit( m );
				}
				num++;
				m &= m - 1;
			}
		}
	}
	return num;
}

/*
==========================================================================================

	The model jobs: the run, and the path

==========================================================================================
*/

/*
====================
R_LightListFinishRun

The job appended the surface's record indices in the order its contacted lights came. This writes
the surface's mask ( wordsPerSurf words: bit r set when the job listed r ) and rewrites the run from
the mask, so the run is an ascending set whatever the job appended: both loops then shade in the
same order, and a pair listed twice is shaded once. Returns the run's length.
====================
*/
int R_LightListFinishRun( const lightListTables_t& t, uint16* run, int count, uint32* mask )
{
	for( int w = 0; w < t.wordsPerSurf; w++ )
	{
		mask[w] = 0;
	}
	for( int i = 0; i < count; i++ )
	{
		const int r = run[i];
		if( r >= t.firstFogOnly || ( r == 0 && !t.sunListed ) )
		{
			LL_FATAL( "R_LightListFinishRun: the job listed a record that may not be listed" );
			continue;
		}
		mask[ r >> 5 ] |= 1u << ( r & 31 );
	}
	int num = 0;
	for( int w = 0; w < t.wordsPerSurf; w++ )
	{
		for( uint32 m = mask[w]; m != 0; m &= m - 1 )
		{
			run[num++] = ( uint16 )( w * 32 + R_LightListLowBit( m ) );
		}
	}
	return num;
}

/*
====================
R_LightListChoosePath

A hand first ( the forced path, then the material's tag ), then 07's rule, n <= F + C, on the tables
the surface is shaded with: C is what the Z-bin loop would evaluate per pixel UNDER THE SURFACE'S OWN
MASK, estimated at up to 64 samples weighted by the pixels each stands for. n <= F needs no sample:
the estimate cannot be negative. The sun is paid on both paths and is left out of both sides.
Pure: tables, shape, run and mask in; the path out, and how it was decided for the log.
====================
*/
int R_LightListChoosePath( const lightListTables_t& t, const uint32* tileBits, const lightListShape_t& shape,
						   const uint16* run, int count, const uint32* mask, int tag, int* how )
{
	const lightListParms_t& p = t.parms;
	if( p.forcePath >= 0 )
	{
		*how = LLH_FORCED;							// for A/B and for timing F; skips the sampling
		return ( p.forcePath == LLP_ZBIN ) ? LLP_ZBIN : LLP_LIST;
	}
	int unknown = 0;
	switch( tag )
	{
		case LLT_LIST:
			*how = LLH_TAG;
			return LLP_LIST;
		case LLT_ZBIN:
			*how = LLH_TAG;
			return LLP_ZBIN;
		default:
			unknown = LLH_UNKNOWN_TAG;				// counted by the pack; the material's parse warned at load
			break;
		case LLT_AUTO:
			break;
	}

	const int n = count - ( ( count > 0 && run[0] == 0 ) ? 1 : 0 );
	if( ( float )n <= p.fetchCost )
	{
		*how = LLH_SHORT | unknown;
		return LLP_LIST;
	}

	const float invSpanX = ( float )p.width / ( p.tanRight - p.tanLeft );
	const float invSpanY = ( float )p.height / ( p.tanTop - p.tanBottom );

	// the samples: cell centres of a 4 x 4 grid ( plane ) or 4 x 4 x 4 ( box ), each weighted by its projected area
	idVec3 normal( 0.0f, 0.0f, 0.0f );
	if( shape.numEdges == 2 )
	{
		normal = shape.edges[0].Cross( shape.edges[1] );
		normal.Normalize();
	}

	// Wave 3 ( F10 ): corner-bounds fast-out for off-screen / behind-near / single-tile-and-bin shapes
	if( shape.numEdges == 2 || shape.numEdges == 3 )
	{
		const int numCorners = 1 << shape.numEdges;
		float zMin = shape.origin.z;
		float zMax = shape.origin.z;
		float minX = 1e30f;
		float maxX = -1e30f;
		float minY = 1e30f;
		float maxY = -1e30f;
		bool allFinite = true;
		for( int c = 0; c < numCorners; c++ )
		{
			idVec3 corner = shape.origin;
			if( ( c & 1 ) != 0 )
			{
				corner += shape.edges[0];
			}
			if( ( c & 2 ) != 0 )
			{
				corner += shape.edges[1];
			}
			if( ( c & 4 ) != 0 )
			{
				corner += shape.edges[2];
			}
			if( !( corner.x == corner.x && corner.y == corner.y && corner.z == corner.z ) )
			{
				allFinite = false;
				break;
			}
			if( corner.z < zMin )
			{
				zMin = corner.z;
			}
			if( corner.z > zMax )
			{
				zMax = corner.z;
			}
			if( corner.z > p.zNear )
			{
				const float invZ = 1.0f / corner.z;
				const float cx = ( corner.x * invZ - p.tanLeft ) * invSpanX;
				const float cy = ( p.tanTop - corner.y * invZ ) * invSpanY;
				if( cx < minX )
				{
					minX = cx;
				}
				if( cx > maxX )
				{
					maxX = cx;
				}
				if( cy < minY )
				{
					minY = cy;
				}
				if( cy > maxY )
				{
					maxY = cy;
				}
			}
		}
		if( allFinite && zMax <= p.zNear )
		{
			*how = LLH_UNSAMPLED | unknown;
			return ( n <= p.unsampledMax ) ? LLP_LIST : LLP_ZBIN;
		}
		if( allFinite && zMin > p.zNear )
		{
			if( maxX < -1e-4f || minX >= ( float )p.width + 1e-4f || maxY < -1e-4f || minY >= ( float )p.height + 1e-4f )
			{
				*how = LLH_UNSAMPLED | unknown;
				return ( n <= p.unsampledMax ) ? LLP_LIST : LLP_ZBIN;
			}
			if( minX >= 0.0f && maxX < ( float )p.width && minY >= 0.0f && maxY < ( float )p.height )
			{
				const int tx0 = Min( t.tilesX - 1, ( int )minX / p.tileSize );
				const int tx1 = Min( t.tilesX - 1, ( int )maxX / p.tileSize );
				const int ty0 = Min( t.tilesY - 1, ( int )minY / p.tileSize );
				const int ty1 = Min( t.tilesY - 1, ( int )maxY / p.tileSize );
				const int b0 = R_LightListBinIndex( t, zMin );
				const int b1 = R_LightListBinIndex( t, zMax );
				if( tx0 == tx1 && ty0 == ty1 && b0 == b1 )
				{
					if( shape.numEdges == 2 && !( idMath::Fabs( normal * ( shape.origin + ( shape.edges[0] + shape.edges[1] ) * 0.5f ) ) > 0.0f ) )
					{
						*how = LLH_UNSAMPLED | unknown;
						return ( n <= p.unsampledMax ) ? LLP_LIST : LLP_ZBIN;
					}
					const uint32* bin = t.bins + b0 * LL_BIN_STRIDE;
					const uint32* words = tileBits + ( ty0 * t.tilesX + tx0 ) * t.wordsPerTile;
					int candidates = 0;
					for( int range = 0; range < 2; range++ )
					{
						const int lo = ( int )( bin[range] & 0xFFFFu );
						const int hi = ( int )( bin[range] >> 16 );
						if( lo > hi )
						{
							continue;
						}
						for( int w = lo >> 5; w <= ( hi >> 5 ); w++ )
						{
							const uint32 sm = mask[w];
							if( sm != 0u )
							{
								candidates += R_LightListBitCount( words[w] & R_LightListWordMask( w, lo, hi ) & sm );
							}
						}
					}
					*how = LLH_SAMPLED | unknown;
					return ( ( float )n <= p.fetchCost + ( float )candidates ) ? LLP_LIST : LLP_ZBIN;
				}
			}
		}
	}

	float sum = 0.0f;
	float weights = 0.0f;
	const idVec3 step0 = shape.edges[0] * 0.25f;
	const idVec3 step1 = shape.edges[1] * 0.25f;
	const idVec3 step2 = ( shape.numEdges == 3 ) ? ( shape.edges[2] * 0.25f ) : idVec3( 0.0f, 0.0f, 0.0f );
	idVec3 qBase = shape.origin + ( step0 + step1 ) * 0.5f;
	if( shape.numEdges == 3 )
	{
		qBase += step2 * 0.5f;
	}
	const int layers = ( shape.numEdges == 3 ) ? 4 : 1;
	for( int k = 0; k < layers; k++ )
	{
		const idVec3 qLayer = qBase + step2 * ( float )k;
		for( int j = 0; j < 4; j++ )
		{
			idVec3 q = qLayer + step1 * ( float )j;
			for( int i = 0; i < 4; i++, q += step0 )
			{
				if( q.z <= p.zNear )
				{
					continue;
				}
				const float invZ = 1.0f / q.z;
				const float x = ( q.x * invZ - p.tanLeft ) * invSpanX;
				const float y = ( p.tanTop - q.y * invZ ) * invSpanY;
				if( !( x >= 0.0f && x < ( float )p.width && y >= 0.0f && y < ( float )p.height ) )
				{
					continue;
				}
				const float invZ3 = invZ * invZ * invZ;
				const float weight = ( ( shape.numEdges == 3 ) ? q.Length() : idMath::Fabs( normal * q ) ) * invZ3;
				const uint32* bin = t.bins + R_LightListBinIndex( t, q.z ) * LL_BIN_STRIDE;
				const uint32* words = tileBits + ( ( ( int )y / p.tileSize ) * t.tilesX + ( int )x / p.tileSize ) * t.wordsPerTile;
				int candidates = 0;
				for( int range = 0; range < 2; range++ )
				{
					const int lo = ( int )( bin[range] & 0xFFFFu );
					const int hi = ( int )( bin[range] >> 16 );
					if( lo > hi )
					{
						continue;
					}
					for( int w = lo >> 5; w <= ( hi >> 5 ); w++ )
					{
						const uint32 sm = mask[w];
						if( sm != 0u )
						{
							candidates += R_LightListBitCount( words[w] & R_LightListWordMask( w, lo, hi ) & sm );
						}
					}
				}
				sum += weight * ( float )candidates;
				weights += weight;
			}
		}
	}
	if( !( weights > 0.0f ) )
	{
		*how = LLH_UNSAMPLED | unknown;
		return ( n <= p.unsampledMax ) ? LLP_LIST : LLP_ZBIN;
	}
	*how = LLH_SAMPLED | unknown;
	return ( ( float )n <= p.fetchCost + sum / weights ) ? LLP_LIST : LLP_ZBIN;
}

/*
==========================================================================================

	Second hook: the pool

==========================================================================================
*/

/*
====================
R_LightListPack

Serial, in draw order. Pool word 0 holds 0 ( the sun's record index, which the list loop reads on the
Z-bin path ) and words [ 1, 33 ) are the shared all-ones mask. A list-path run is copied after them,
one word per record index; a Z-bin surface gets its mask, wordsPerSurf words.
The pool full: a run that does not fit becomes its mask ( at most 32 words ); a mask that does not
fit points at the all-ones mask, where the surface keeps every light it lists and may gain others
( loud: counted, the glue warns, the path view paints it magenta ) - never a dropped light. Every
record a run holds is counted as listed whichever path the surface takes ( its shadows must survive
R_OptimizeViewLightsList, D9 ). A run that is not an ascending set of listable records is a job bug: fatal.
====================
*/
void R_LightListPack( const lightListTables_t& t, lightListSurface_t** surfs, int numSurfs, uint32* pool,
					  int* listedOfRecord, lightListStats_t& stats )
{
	pool[LL_POOL_SUN] = 0;
	for( int w = 0; w < LL_MAX_WORDS; w++ )
	{
		pool[LL_POOL_ALL_ONES + w] = 0xFFFFFFFFu;
	}
	if( !t.sunListed )
	{
		pool[LL_POOL_ALL_ONES] &= ~1u;				// no sun to list: the unmasked surface must not evaluate record 0
	}
	struct dedupEntry_t
	{
		uint32	hash;
		uint32	first;
		int16	len;
		byte	path;
		byte	valid;
	};
	static const int DEDUP_BUCKETS = 2048;
	static const int DEDUP_PROBE = 4;
	dedupEntry_t dedupTable[DEDUP_BUCKETS];
	if( t.parms.dedupPool )
	{
		memset( dedupTable, 0, sizeof( dedupTable ) );
	}
	int used = LL_POOL_FIRST;
	for( int s = 0; s < numSurfs; s++ )
	{
		lightListSurface_t& surf = *surfs[s];
		uint32 features = 0;
		for( int i = 0; i < surf.count; i++ )
		{
			const int r = surf.run[i];
			if( r >= t.firstFogOnly || ( r == 0 && !t.sunListed ) || ( i > 0 && surf.run[i - 1] >= r ) )
			{
				LL_FATAL( "R_LightListPack: a run is not an ascending set of listable records" );
				surf.count = ( int16 )i;				// the test build goes on: what was checked is kept
				break;
			}
			listedOfRecord[r]++;
			features |= t.features[r];
		}
		stats.listedPairs += surf.count;
		stats.how[ surf.how & 0x7F ]++;
		stats.unknownTags += ( surf.how & LLH_UNKNOWN_TAG ) ? 1 : 0;
		surf.featureMask = features;
		surf.first = LL_POOL_ALL_ONES;

		if( surf.path == LLP_LIST )
		{
			if( t.parms.dedupPool && surf.count == 0 )
			{
				surf.first = LL_POOL_SUN;
				stats.listSurfs++;
				continue;
			}
			if( t.parms.dedupPool && surf.count > 0 )
			{
				uint32 h = 2166136261u;
				h = ( h ^ ( uint32 )LLP_LIST ) * 16777619u;
				h = ( h ^ ( uint32 )surf.count ) * 16777619u;
				for( int i = 0; i < surf.count; i++ )
				{
					h = ( h ^ ( uint32 )surf.run[i] ) * 16777619u;
				}
				const int baseSlot = ( int )( h & ( DEDUP_BUCKETS - 1 ) );
				bool matched = false;
				for( int p = 0; p < DEDUP_PROBE; p++ )
				{
					const dedupEntry_t& e = dedupTable[( baseSlot + p ) & ( DEDUP_BUCKETS - 1 )];
					if( !e.valid )
					{
						break;
					}
					if( e.hash == h && e.path == LLP_LIST && e.len == surf.count )
					{
						bool eq = true;
						for( int i = 0; i < surf.count; i++ )
						{
							if( pool[e.first + i] != ( uint32 )surf.run[i] )
							{
								eq = false;
								break;
							}
						}
						if( eq )
						{
							surf.first = e.first;
							matched = true;
							break;
						}
					}
				}
				if( matched )
				{
					stats.listSurfs++;
					continue;
				}
				if( used + surf.count <= t.parms.poolCap )
				{
					surf.first = ( uint32 )used;
					for( int i = 0; i < surf.count; i++ )
					{
						pool[used++] = surf.run[i];
					}
					int insertSlot = baseSlot;
					for( int p = 0; p < DEDUP_PROBE; p++ )
					{
						const int slot = ( baseSlot + p ) & ( DEDUP_BUCKETS - 1 );
						if( !dedupTable[slot].valid )
						{
							insertSlot = slot;
							break;
						}
					}
					dedupTable[insertSlot] = { h, surf.first, surf.count, LLP_LIST, 1 };
					stats.listSurfs++;
					continue;
				}
			}
			else if( used + surf.count <= t.parms.poolCap )
			{
				surf.first = ( uint32 )used;
				for( int i = 0; i < surf.count; i++ )
				{
					pool[used++] = surf.run[i];
				}
				stats.listSurfs++;
				continue;
			}
			stats.poolOverflow++;					// the run does not fit: its mask may
			surf.path = LLP_ZBIN;
		}
		if( t.parms.dedupPool )
		{
			uint32 tmpMask[LL_MAX_WORDS];
			for( int w = 0; w < t.wordsPerSurf; w++ )
			{
				tmpMask[w] = 0;
			}
			for( int i = 0; i < surf.count; i++ )
			{
				tmpMask[ surf.run[i] >> 5 ] |= 1u << ( surf.run[i] & 31 );
			}
			uint32 h = 2166136261u;
			h = ( h ^ ( uint32 )LLP_ZBIN ) * 16777619u;
			h = ( h ^ ( uint32 )t.wordsPerSurf ) * 16777619u;
			for( int w = 0; w < t.wordsPerSurf; w++ )
			{
				h = ( h ^ tmpMask[w] ) * 16777619u;
			}
			const int baseSlot = ( int )( h & ( DEDUP_BUCKETS - 1 ) );
			bool matched = false;
			for( int p = 0; p < DEDUP_PROBE; p++ )
			{
				const dedupEntry_t& e = dedupTable[( baseSlot + p ) & ( DEDUP_BUCKETS - 1 )];
				if( !e.valid )
				{
					break;
				}
				if( e.hash == h && e.path == LLP_ZBIN && e.len == ( int16 )t.wordsPerSurf &&
						memcmp( &pool[e.first], tmpMask, ( size_t )t.wordsPerSurf * sizeof( uint32 ) ) == 0 )
				{
					surf.path = LLP_ZBIN;
					surf.first = e.first;
					matched = true;
					break;
				}
			}
			if( matched )
			{
				stats.zbinSurfs++;
				continue;
			}
			if( used + t.wordsPerSurf <= t.parms.poolCap )
			{
				surf.path = LLP_ZBIN;
				surf.first = ( uint32 )used;
				memcpy( &pool[used], tmpMask, ( size_t )t.wordsPerSurf * sizeof( uint32 ) );
				used += t.wordsPerSurf;
				int insertSlot = baseSlot;
				for( int p = 0; p < DEDUP_PROBE; p++ )
				{
					const int slot = ( baseSlot + p ) & ( DEDUP_BUCKETS - 1 );
					if( !dedupTable[slot].valid )
					{
						insertSlot = slot;
						break;
					}
				}
				dedupTable[insertSlot] = { h, surf.first, ( int16 )t.wordsPerSurf, LLP_ZBIN, 1 };
				stats.zbinSurfs++;
				continue;
			}
		}
		else if( used + t.wordsPerSurf <= t.parms.poolCap )
		{
			surf.path = LLP_ZBIN;
			surf.first = ( uint32 )used;
			for( int w = 0; w < t.wordsPerSurf; w++ )
			{
				pool[used + w] = 0;
			}
			for( int i = 0; i < surf.count; i++ )
			{
				pool[ used + ( surf.run[i] >> 5 ) ] |= 1u << ( surf.run[i] & 31 );
			}
			used += t.wordsPerSurf;
			stats.zbinSurfs++;
			continue;
		}
		surf.path = LLP_ZBIN_ALL;					// nothing fits: every clustered record of the pixel's tile and bin
		surf.first = LL_POOL_ALL_ONES;
		surf.featureMask = LLF_ALL;
		stats.zbinAllSurfs++;
	}
	stats.records = t.numRecords;
	stats.narrow = t.firstWide - 1;
	stats.wide = t.firstFogOnly - t.firstWide;
	stats.fogOnly = t.numRecords - t.firstFogOnly;
	stats.capped = t.numCapped;
	stats.poolUsed = used;
}

static ID_INLINE uint32 R_LightListFnv( uint32 h, uint32 v )
{
	for( int i = 0; i < 4; i++ )
	{
		h = ( h ^ ( ( v >> ( i * 8 ) ) & 0xFFu ) ) * 16777619u;
	}
	return h;
}

/*
====================
R_LightListHash

The view's one number: if two machines, two runs or two builds print the same hash for the same
logged input, they built the same tables. pool and surfs may be NULL ( the tables alone ).
====================
*/
uint32 R_LightListHash( const lightListTables_t& t, const uint32* tileBits, const uint32* pool, int poolUsed,
						lightListSurface_t* const* surfs, int numSurfs )
{
	uint32 h = 2166136261u;
	h = R_LightListFnv( h, ( uint32 )t.numRecords );
	h = R_LightListFnv( h, ( uint32 )t.firstWide );
	h = R_LightListFnv( h, ( uint32 )t.firstFogOnly );
	h = R_LightListFnv( h, ( uint32 )t.sunListed );
	for( int r = 0; r < t.numRecords; r++ )
	{
		h = R_LightListFnv( h, ( uint32 )t.lightOfRecord[r] );
	}
	for( int b = 0; b < t.parms.numBins * LL_BIN_STRIDE; b++ )
	{
		h = R_LightListFnv( h, t.bins[b] );
	}
	const int numWords = t.tilesX * t.tilesY * t.wordsPerTile;
	for( int w = 0; w < numWords; w++ )
	{
		h = R_LightListFnv( h, tileBits[w] );
	}
	for( int s = 0; s < numSurfs; s++ )
	{
		h = R_LightListFnv( h, ( uint32 )surfs[s]->path | ( ( uint32 )surfs[s]->count << 2 ) );
		h = R_LightListFnv( h, surfs[s]->first );
	}
	for( int i = 0; pool != NULL && i < poolUsed; i++ )
	{
		h = R_LightListFnv( h, pool[i] );
	}
	return h;
}

/*
==========================================================================================

THE ENGINE SIDE

viewLight_t into the core's flat input, cvars into its parms, and its tables back into
viewLight_t::recordNumber, the C1 records, the log line and the commands. Two hooks, both on
the frontend's serial path: R_NumberRecordLights after R_AddLights ( the lights are final and
no model job has run ) and R_BuildLightLists after R_AddModels. Since F5 the lists are on by
default ( r_useForwardLists 1, r_forwardLightKinds 7, r_forwardMaterials 1 ): a pair this side
lists is drawn by the forward pass and leaves the legacy pass's chains.

==========================================================================================
*/

idCVar r_useForwardLists( "r_useForwardLists", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "build the light records, Z-bins and tile bits of the hybrid forward pass in the main view ( needs r_useShadowAtlas ); 0 = every pair on the legacy pass" );
idCVar r_forwardLightKinds( "r_forwardLightKinds", "7", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "light kinds that may be listed: 1 = emitters, 2 = default-texture lights, 4 = the primary sun ( with the default textures; an emitter sun stays legacy )" );
idCVar r_zbinTileSize( "r_zbinTileSize", "16", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "pixels per Z-bin tile side", 8, 64 );
idCVar r_zbinCount( "r_zbinCount", "8192", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "Z-bins per view", 1, LL_MAX_BINS );
idCVar r_zbinFar( "r_zbinFar", "16384", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "view distance the Z-bins cover; beyond it, the last bin" );
idCVar r_zbinWideDepth( "r_zbinWideDepth", "2048", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "clustered lights whose view-depth extent is at least this take the wide range of the Z-bins" );
idCVar r_surfLightForcePath( "r_surfLightForcePath", "-1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "-1 = material tags, then the rule; 0 = every surface loops its run; 1 = every surface loops its Z-bins", -1, 1 );
idCVar r_surfLightFetchCost( "r_surfLightFetchCost", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the Z-bin lookup, in light iterations ( F of the rule )" );
idCVar r_surfLightUnsampledMax( "r_surfLightUnsampledMax", "8", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "longest run a surface with no sample on screen loops" );
idCVar r_showLightLists( "r_showLightLists", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "1 = lights looped per pixel ( a heatmap over the view, drawn before the temporal filter, which smears it in motion ), 2 = path per surface ( green list, blue Z-bins, magenta pool overflow ), 3 = run length", 0, 3 );
idCVar r_lightListLog( "r_lightListLog", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "print one line per listing view: records by class, surfaces by path and by reason, pool, overflow, hash; and a second: the lit pairs left on the legacy pass, by reason" );
idCVar r_lightListStrict( "r_lightListStrict", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "a full table of the light lists ( record cap, pool ) or an unknown forward tag is a FatalError instead of a warning ( developer machines )" );
idCVar r_lightListCapture( "r_lightListCapture", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "copy the next listing view's builder input for lightListBench and lightListDump, then clear" );
idCVar r_forwardMaterials( "r_forwardMaterials", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "1 = every material the forward pass can draw ( one bump, one diffuse and at most one specular stage, no texture matrix, no vertex colour ) lists its lights, with or without the forward keyword" );
idCVar r_forwardExpandMaterials( "r_forwardExpandMaterials", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "admit static single-interaction materials with dynamic ambient stages to forward light lists ( F11 Phase 1 )" );
idCVar r_showLightDiff( "r_showLightDiff", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "1 = twin mode: a listed pair also keeps its lit surface, so the legacy pass lights it and the forward pass adds no light ( the legacy image, with the lists built beside it ); 2 = the difference view: the lit passes are drawn twice, forward and legacy, the screen shows their difference times r_lightDiffScale and the HUD its mean and maximum; lit translucents are drawn after the fog apply and are in neither picture", 0, 2 );

static bool lightListSaidNoAtlas = false;		// the console says once that the lists need the shadow atlas
static int lightListWarned = 0;					// R_LightListLoud: the kinds of warning this map has had

const lightListSurface_t lightListTwinMark = { NULL, 0, 0, LLH_TWIN, 0, 0 };	// see LightLists.h

static void R_LightListCapture( const lightListView_t* llv );

// F5: why a lit pair of a listing view stays on the legacy pass, for r_lightListLog's census line ( R_LightListCensus ).
// A pair takes the first reason that holds: the light's side first ( R_LightListRecordFlags ), and there what the loop
// can never express ( a texture matrix, an ambient light, more than one stage, a custom cookie, a parallel light that
// is not the primary sun or is an emitter ) before the switches that keep a light out ( its forward key, the emitter
// debug view, r_forwardLightKinds ); then its record; then the material's and the surface's side, again what the
// loop cannot draw ( the slow path ) and the ruling ( the lit decal ) before the switch ( the keyword under
// r_forwardMaterials 0 ). The enum's order is the log's, not this one.
// Listed for the log by kind: the first five are the classes WP-F5 names; the others are the plan's rulings
// ( D42, D83, row 32 ), the author's switches, and what should not happen ( other )
enum lightListWhy_t
{
	LLW_MULTI_STAGE,		// the light shader has more than one stage: a record carries one colour
	LLW_COOKIE,				// a texture light whose projection or falloff is not its kind's default ( D39 )
	LLW_MATRIX,				// a light stage with a texture matrix ( D57 )
	LLW_AMBIENT,			// an ambient light
	LLW_SLOW_PATH,			// a material ineligible for forward listing ( fast-path images, or CanForwardList() when r_forwardExpandMaterials is on )
	LLW_DECAL,				// a lit decal: translucent below SS_FAR, lit before the fog apply ( D83 )
	LLW_PARALLEL,			// a parallel light that is not the primary sun, or an emitter sun ( D42, row 32 )
	LLW_KINDS,				// r_forwardLightKinds leaves the light's kind out
	LLW_KEY,				// the light's forward key says legacy
	LLW_DEBUG,				// an emitter while r_showEmitters is on
	LLW_NO_RECORD,			// a listable light past the record cap ( a light with no pixel has no lit pair )
	LLW_NOT_FORWARD,		// a fast-path material without the forward keyword while r_forwardMaterials is 0
	LLW_UNLINKED,			// a surface not linked to the view ( a deform's ): no view surface to list it on
	LLW_OTHER,				// none of the above
	LLW_NUM
};

/*
====================
R_LightListRecordFlags

The record rule ( D40, D57 ) and the listing rule as one function per light. Returns 0 when the light has no
record; RLF_CLUSTERED in the result says it may be listed. Computed once per view in the first hook; it travels
in the record's class and flags and is never tested again.
====================
*/
static uint32 R_LightListRecordFlags( const viewLight_t* vLight, bool emitterDebug, int* unknownModes, int* why )
{
	const idMaterial* shader = vLight->lightShader;
	if( shader == NULL || shader->IsBlendLight() )
	{
		return 0;
	}
	// TRACK J ( WP-J26 ): an emitter at emit_texture 1 takes only the colours of its material's stages; no image of it is sampled,
	// so a stage's texture matrix does not matter to it
	const bool colorEmitter = R_LightUsesEmitterPath( vLight ) && vLight->lightDef->parms.emitter.textureMode == EMT_COLOR;
	for( int i = 0; i < shader->GetNumStages() && !colorEmitter; i++ )
	{
		if( shader->GetStage( i )->texture.hasMatrix )
		{
			if( why != NULL )
			{
				*why = LLW_MATRIX;
			}
			return 0;															// D57: no record, legacy path, no fog
		}
	}
	if( shader->IsFogLight() )
	{
		return RLF_FOGLIGHT;													// inject only, binned ( D81 )
	}
	if( shader->IsAmbientLight() )
	{
		if( why != NULL )
		{
			*why = LLW_AMBIENT;
		}
		return RLF_AMBIENT;
	}

	uint32 flags = ( vLight->pointLight ? RLF_POINT : 0 ) | ( vLight->parallel ? RLF_PARALLEL : 0 ) | ( vLight->isPrimarySun ? RLF_SUN : 0 );
	// a record carries one colour, so only a light with one stage can be expressed by the loop
	// TRACK J ( WP-J26 ): at emit_texture 1 any number of stages: the interaction pass draws every stage that passes its condition
	// through the same curve with white images, which is the sum of their colours, and R_LightListFlattenRecord sums them
	const bool oneStage = shader->GetNumStages() == 1 || colorEmitter;
	const bool emitter = R_LightUsesEmitterPath( vLight );	//puncho - reconcile: emitter in place of the math light
	bool defaults = false;
	if( oneStage && !emitter )		// TRACK J ( WP-J26, Neon's review 3 ): an emitter is never a default-texture light, and at 1 may have any stage count
	{
		// D39: the default textures of the light's own kind, by image pointer, projection and falloff both. The two
		// default shaders share one projection image, so only the falloff tells them apart, and a projected light
		// with the point light's falloff is not a default light. The falloff is the one the light is drawn with
		// ( viewLight_t::falloffImage ): a light shader without a falloff image of its own, which is the usual
		// case, takes the default shader's
		// The forward layout binds ONE projection image, the default point light's ( and the two falloff images ). So
		// the projection must be that image too: a projected light stays a default light only while the two default
		// shaders share their projection image, which is this game's data, not the code
		const idMaterial* defaultShader = vLight->pointLight ? tr.defaultPointLight : tr.defaultProjectedLight;
		defaults = shader->GetStage( 0 )->texture.image == defaultShader->GetStage( 0 )->texture.image && vLight->falloffImage == defaultShader->LightFalloffImage()
				   && shader->GetStage( 0 )->texture.image == tr.defaultPointLight->GetStage( 0 )->texture.image;
	}
	//puncho - reconcile: every emitter has lights/defaultPointLight, so an omni passes the test above by construction; it is
	// never a default-texture light, so r_forwardLightKinds bit 1 alone decides for emitters and bit 2 for texture lights
	defaults = defaults && !emitter;
	flags |= ( emitter ? RLF_EMITTER : 0 ) | ( defaults ? RLF_DEFAULT_TEXTURES : 0 );

	// F4: bit 4 lists the primary sun ( D42, D73: the only parallel light ever listed, through record 0 ). The bit is
	// the sun's own: a sun with the default textures is not listed under bit 2. An emitter sun stays on the legacy
	// path ( the owner's row 32: it would shade through EMEvaluate with the sun's planes, which nothing has gated )
	const int kinds = r_forwardLightKinds.GetInteger() & 7;
	bool listable;
	if( vLight->parallel )
	{
		listable = oneStage && defaults && vLight->isPrimarySun && ( kinds & 4 ) != 0;
	}
	else
	{
		listable = oneStage && ( ( emitter && ( kinds & 1 ) != 0 ) || ( defaults && ( kinds & 2 ) != 0 ) );
	}
	switch( vLight->lightDef->parms.forwardMode )
	{
		case LIGHT_FORWARD_AUTO:
			break;
		case LIGHT_FORWARD_LIST:
			listable = oneStage && ( emitter || defaults );						// the hand forces it; the loop still has to express it
			break;
		case LIGHT_FORWARD_LEGACY:
			listable = false;
			break;
		default:
			( *unknownModes )++;												// counted and warned; read as LIGHT_FORWARD_AUTO
			break;
	}
	//puncho start - reconcile: emitter in place of the math light. With r_showEmitters on, an emitter's debug output is
	// not zero outside its box and the legacy pass shows it on the whole surface, which the forward loop does not; the
	// light stays on the legacy path, whatever its forward key says
	if( emitter && emitterDebug )
	{
		listable = false;
	}
	//puncho end
	if( vLight->parallel && ( !vLight->isPrimarySun || emitter ) )
	{
		listable = false;														// D42: only the primary sun, through record 0; row 32: never an emitter sun
	}
	if( why != NULL && !listable )
	{
		// F5: the census's reason ( lightListWhy_t's order ): what the loop cannot express, whatever the switches say,
		// then the switches. The forward key LIST still needs one stage and a kind the loop can express, so a light it
		// cannot list names the reason the loop cannot
		const bool legacyKey = vLight->lightDef->parms.forwardMode == LIGHT_FORWARD_LEGACY;
		*why = !oneStage ? LLW_MULTI_STAGE : ( !emitter && !defaults ) ? LLW_COOKIE : ( vLight->parallel && ( !vLight->isPrimarySun || emitter ) ) ? LLW_PARALLEL
			   : legacyKey ? LLW_KEY : ( emitter && emitterDebug ) ? LLW_DEBUG : LLW_KINDS;
	}
	return flags | ( listable ? RLF_CLUSTERED : 0 );
}

/*
====================
R_LightListFlattenRecord

One C1 record from one view light, in the frame relative to the view's renderOrigin, which is what viewLight_t's
positional fields already are. The colour is taken once, here ( D58 ): the first stage of the light shader that
passes its condition, times r_lightScale and the light's distance-cull fade, the product the interaction pass
forms per stage. A fog light's record is read the fog pass's way instead ( D81 ): the raw stage colour, and the
fog distance in w. shadowRow stays -1 until R_BuildLightLists gives the light its rows.
====================
*/
static void R_LightListFlattenRecord( const viewLight_t* vLight, uint32 flags, int importanceRank, float viewLightScale, recordLight_t& rec )
{
	memset( &rec, 0, sizeof( rec ) );
	const idRenderLightLocal* light = vLight->lightDef;

	// the binning sphere: centred on the shading origin, holding the light's bounds ( a length: the same in the
	// map's frame, where the light def has both, and in the relative frame ). A parallel light has none.
	float radiusSq = 0.0f;
	if( !vLight->parallel )
	{
		for( int a = 0; a < 3; a++ )
		{
			const float reach = Max( light->globalLightOrigin[a] - light->globalLightBounds[0][a], light->globalLightBounds[1][a] - light->globalLightOrigin[a] );
			radiusSq += reach * reach;
		}
	}
	rec.originInvRadiusSq.Set( vLight->globalLightOrigin.x, vLight->globalLightOrigin.y, vLight->globalLightOrigin.z, ( radiusSq > 0.0f ) ? ( 1.0f / radiusSq ) : 0.0f );

	const idMaterial* shader = vLight->lightShader;
	const float* regs = vLight->shaderRegisters;
	// the first stage that passes its condition; for a fog light the first stage whatever its condition, which is
	// the one the fog pass reads
	int stageNum = 0;
	while( ( flags & RLF_FOGLIGHT ) == 0 && stageNum < shader->GetNumStages() && regs[ shader->GetStage( stageNum )->conditionRegister ] == 0.0f )
	{
		stageNum++;
	}
	if( stageNum < shader->GetNumStages() )
	{
		const int* reg = shader->GetStage( stageNum )->color.registers;
		if( ( flags & RLF_FOGLIGHT ) != 0 )
		{
			const float distance = regs[ reg[3] ];
			rec.color.Set( regs[ reg[0] ], regs[ reg[1] ], regs[ reg[2] ], ( distance <= 1.0f ) ? 500.0f : distance );
		}
		else
		{
			const float lightScale = viewLightScale * vLight->cullFade;
			// TRACK J ( WP-J26 ): an emitter at emit_texture 1 is the sum of every stage that passes: the interaction pass draws each
			// through the same curve with white images. With one stage passing the sum is that stage's colour, bit for bit. Every passing
			// stage was snapped as the interaction pass draws it ( R_SnapColorEmitterStages, Carbon's review 1 ): no negative channel is added
			float red = regs[ reg[0] ];
			float green = regs[ reg[1] ];
			float blue = regs[ reg[2] ];
			if( ( flags & RLF_EMITTER ) != 0 && light->parms.emitter.textureMode == EMT_COLOR )
			{
				for( int s = stageNum + 1; s < shader->GetNumStages(); s++ )
				{
					const shaderStage_t* stage = shader->GetStage( s );
					if( regs[ stage->conditionRegister ] == 0.0f )
					{
						continue;
					}
					red += regs[ stage->color.registers[0] ];
					green += regs[ stage->color.registers[1] ];
					blue += regs[ stage->color.registers[2] ];
				}
			}
			// TRACK J ( WP-J10 ): w = the lamp ( 0 = a point, today ): its radius R, or on a parallel record sin of the sun's angular radius;
			// the forward loop's representative point takes s = R / d, or w itself on RLF_PARALLEL
			rec.color.Set( lightScale * red, lightScale * green, lightScale * blue, vLight->lampRadius );
		}
	}
	else
	{
		stageNum = 0;															// no live stage: a black record
	}
	// no cone term: the projection planes shape a projected light, so scale 0 and bias 1 on every record
	// TRACK J ( WP-J10 ): w = the shadow filter's step as a share of today's ( 1 = today ), read by the forward loop's taps;
	// xy = optional dynamic PCF sample count override and 1 / sqrt( samples ) when RL_DYNSHADOW_FAST_PCF is set
	float dynSamples = 0.0f;
	float dynInvSqrtSamples = 0.0f;
	const int baseSamples = idMath::ClampInt( 1, 64, r_shadowMapSamples.GetInteger() );
	int cappedSamples = baseSamples;
	if( ( light->parms.dynamicShadowFlags & RL_DYNSHADOW_FAST_PCF ) != 0 )
	{
		const int dynCap = r_dynamicShadowSamples.GetInteger();
		if( dynCap > 0 && dynCap < cappedSamples )
		{
			cappedSamples = dynCap;
		}
	}
	// WP-RR3 (T1.5): scale PCF tap count by picked resolution (preserving full taps on close-up softened lights)
	if( r_shadowLodTapScale.GetBool() && !vLight->parallel && vLight->shadowLOD >= 0 && vLight->shadowLOD < MAX_SHADOWMAP_RESOLUTIONS )
	{
		const int pickedRes = shadowMapResolutions[vLight->shadowLOD] << Min( ( int )vLight->shadowSoftHalvings, 4 );
		const int lodCap = ( pickedRes <= 128 ) ? 4 : ( ( pickedRes <= 256 ) ? 8 : cappedSamples );
		if( lodCap < cappedSamples )
		{
			cappedSamples = lodCap;
		}
	}
	if( cappedSamples < baseSamples )
	{
		dynSamples = ( float )cappedSamples;
		dynInvSqrtSamples = idMath::InvSqrt( dynSamples );
	}
	rec.spotDir.Set( dynSamples, dynInvSqrtSamples, 1.0f, vLight->ShadowStepScale() );
	rec.shadowRow = -1;
	const int spectrum = shader->Spectrum();
	rec.channelMask = ( spectrum > 0 ) ? ( 1u << Min( spectrum + 1, 31 ) ) : 1u;
	// "moved" is any update of the light def in this frame, a change of colour alone included: the def keeps no
	// stamp for a change of shape
	rec.flags = flags | ( light->parms.noSpecular ? RLF_NOSPECULAR : 0 ) | ( light->parms.noSpecularDiffuseOnly ? RLF_BOUNCE_NOSPEC : 0 ) | ( ( light->lastModifiedFrameNum == tr.frameCount ) ? RLF_MOVED_THIS_FRAME : 0 );
	// ---- TRACK V ( V2 ): the froxel fog's bits of the record ( renderer/VolumetricFog.h ) ----
	rec.flags |= R_VolumetricFogRecordFlags( vLight, flags );
	// ---- END TRACK V ----
	rec.uniqueId = light->uniqueId;
	for( int i = 0; i < 4; i++ )
	{
		rec.lightProject[i] = vLight->lightProject[i].ToVec4();
	}
	if( ( flags & RLF_EMITTER ) != 0 )
	{
		//puncho start - reconcile: emitter in place of the math light. The interaction pass's own lanes, packed once
		// per view by R_AddSingleLight with r_showEmitters and r_emitterEarlyOut in the mode lane, so the two passes
		// read the same values for every debug view; the memset above leaves them zero otherwise
		for( int i = 0; i < 3; i++ )
		{
			rec.emitter[i] = vLight->emitter->parms[i];
		}
		//puncho end
	}
	rec.ids.Set( ( float )importanceRank, ( float )stageNum, -1.0f, 0.0f );
	// ---- TRACK V ( V4 ): a fog light's albedo, fog plane and alpha ( renderer/VolumetricFog.h, D81 ) ----
	R_VolumetricFogLightRecord( vLight, flags, rec );
	// ---- END TRACK V ----
}

// ---- TRACK J ( WP-J33 ): the ray bake's record of a light ( R_BakeViewLight's view light, no view ) ----
/*
====================
R_LightListBakeRecord

The record R_LightListFlattenRecord makes, for the light-grid bake by rays: the light's kind flags as the record rule
gives them ( point, parallel, the sun, an emitter ), lightScale the bake's ( LIGHTGRID_BAKE_LIGHT_SCALE, RB-4 ), the
colour of the first stage that passes its condition. No listing rule: the bake lights with every light, so neither
r_forwardLightKinds nor a light's forward key decides; a fog light's record is the fog pass's, as in a view.
====================
*/
void R_LightListBakeRecord( const viewLight_t* vLight, float lightScale, recordLight_t& rec )
{
	uint32 flags = ( vLight->pointLight ? RLF_POINT : 0 ) | ( vLight->parallel ? RLF_PARALLEL : 0 ) | ( vLight->isPrimarySun ? RLF_SUN : 0 ) |
				   ( R_LightUsesEmitterPath( vLight ) ? RLF_EMITTER : 0 );
	if( vLight->lightShader->IsFogLight() )
	{
		flags = RLF_FOGLIGHT;
	}
	else if( vLight->lightShader->IsAmbientLight() )
	{
		flags |= RLF_AMBIENT;
	}
	R_LightListFlattenRecord( vLight, flags, 0, lightScale, rec );
}
// ---- END TRACK J ----

/*
====================
R_LightListHistory

For the volumetrics' history ( D56, D82 ), in the fog-eligible view only: ids.z of each record becomes the record
index its light had in the previous fog-eligible view ( -1 = none ), and vanishedPrev lists the records of that
view whose lights have no record now. Lights are matched by their def index and uniqueId. Views are told apart by
a serial, not by the frame, because one frame can hold two such views ( the two eyes of a stereo frame ). The
table lives across frames; it restarts with the world and wherever the engine drops its own previous-frame state.
====================
*/
struct lightListPrev_t
{
	int		uniqueId;			// of the light this def index last had a record for
	int		serial;				// of the fog-eligible view that wrote the slot
	int		record;				// the light's record index in that view
};

static idList<lightListPrev_t, TAG_RENDER>	lightListPrevOfDef;				// by idRenderLightLocal::index
static int									lightListPrevDefOfRecord[MAX_RECORD_LIGHTS];	// the previous fog-eligible view: record -> def index, -1 = the empty sun slot
static int									lightListPrevIdOfRecord[MAX_RECORD_LIGHTS];
static int									lightListPrevNumRecords;
static int									lightListPrevSerial;			// of that view; 0 = none
static int									lightListPrevFrame;				// its tr.frameCount; 0 = none
static int									lightListHistorySerial;			// counts the fog-eligible views
static const idRenderWorld*					lightListPrevWorld;

/*
====================
R_LightListFogEligible

The views whose records carry the history of the lights ( ids.z, vanishedPrev, prevFrame: D56, D82 ): the main view
without RDF_IRRADIANCE, RDF_NOAMBIENT and RDF_NOFOG, the views the froxel fog runs in ( its switch asks this too )
====================
*/
bool R_LightListFogEligible( const viewDef_t* viewDef )
{
	return viewDef->isMainView && ( viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_NOAMBIENT | RDF_NOFOG ) ) == 0;
}

static void R_LightListHistory( const viewDef_t* viewDef, lightListView_t* llv, recordLight_t* records )
{
	const lightListTables_t& t = llv->tables;
	// the serial restarts with the table, so it never wraps: every slot is zero again, which no view's serial is
	if( lightListPrevWorld != viewDef->renderWorld || viewDef->invalidateHistory || lightListHistorySerial == INT_MAX )
	{
		lightListPrevWorld = viewDef->renderWorld;
		lightListPrevOfDef.SetNum( 0 );
		lightListPrevNumRecords = 0;
		lightListPrevSerial = 0;
		lightListPrevFrame = 0;
		lightListHistorySerial = 0;
	}
	// one slot per light def of the world, sized once a view: a def's index never passes the world's list
	const int numDefs = viewDef->renderWorld->lightDefs.Num();
	const int oldNum = lightListPrevOfDef.Num();
	if( numDefs > oldNum )
	{
		lightListPrevOfDef.SetNum( numDefs );
		memset( &lightListPrevOfDef[oldNum], 0, ( numDefs - oldNum ) * sizeof( lightListPrev_t ) );
	}
	llv->prevFrame = lightListPrevFrame;
	const int serial = ++lightListHistorySerial;

	for( int r = 0; r < t.numRecords; r++ )
	{
		const int input = t.lightOfRecord[r];
		if( input < 0 )
		{
			continue;															// the empty sun slot
		}
		const idRenderLightLocal* light = llv->lightOfInput[input]->lightDef;
		assert( light->index >= 0 && light->index < lightListPrevOfDef.Num() );
		lightListPrev_t& prev = lightListPrevOfDef[light->index];
		if( lightListPrevSerial != 0 && prev.serial == lightListPrevSerial && prev.uniqueId == light->uniqueId )
		{
			records[r].ids.z = ( float )prev.record;
		}
		prev.uniqueId = light->uniqueId;
		prev.serial = serial;
		prev.record = r;
	}

	// a previous record vanished when its def index has no record now, or has one for another light
	llv->vanishedPrev = ( int* )R_FrameAlloc( Max( lightListPrevNumRecords, 1 ) * sizeof( int ), FRAME_ALLOC_UNKNOWN );
	llv->numVanishedPrev = 0;
	for( int r = 0; r < lightListPrevNumRecords; r++ )
	{
		const int def = lightListPrevDefOfRecord[r];
		if( def < 0 )
		{
			continue;
		}
		const lightListPrev_t& prev = lightListPrevOfDef[def];
		if( prev.serial != serial || prev.uniqueId != lightListPrevIdOfRecord[r] )
		{
			llv->vanishedPrev[ llv->numVanishedPrev++ ] = r;
		}
	}

	// this view is the previous one of the next
	lightListPrevNumRecords = t.numRecords;
	for( int r = 0; r < t.numRecords; r++ )
	{
		const int input = t.lightOfRecord[r];
		lightListPrevDefOfRecord[r] = ( input >= 0 ) ? llv->lightOfInput[input]->lightDef->index : -1;
		lightListPrevIdOfRecord[r] = ( input >= 0 ) ? llv->lightOfInput[input]->lightDef->uniqueId : 0;
	}
	lightListPrevSerial = serial;
	lightListPrevFrame = tr.frameCount;
}

struct lightListRowJob_t
{
	const lightListTables_t*	tables;
	int							row0;
	int							row1;
	uint32*						tileBits;
};

static void R_LightListRowJob( lightListRowJob_t* job )
{
	R_LightListTileRows( *job->tables, job->row0, job->row1, job->tileBits );
}
REGISTER_PARALLEL_JOB( R_LightListRowJob, "R_LightListRowJob" );

/*
====================
R_NumberRecordLights

The first hook: right after R_AddLights, before any model job. Everything the jobs and the backend need about the
lights is decided here, once: who has a record, its index ( the only numbering ), its class, the bins, the tile
bits and the records themselves. Lights are final now; the jobs read the tables and never write them. Nothing is
projected again: a record's tile rectangle is the light's scissor and its bin range the scissor's depth range,
both from R_AddSingleLight.
====================
*/
void R_NumberRecordLights()
{
	viewDef_t* viewDef = tr.viewDef;
	viewDef->lightListView = NULL;
	viewDef->recordLights = NULL;
	viewDef->numRecordLights = 0;
	viewDef->numShadowRows = 0;
	viewDef->causticRows = NULL;
	viewDef->numCausticRows = 0;
	viewDef->listsBuilt = false;
	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		vLight->recordNumber = -1;
		vLight->numListedSurfs = 0;
	}
	if( viewDef->invalidateHistory )
	{
		lightListWarned = 0;													// the first main view of a map: R_LightListLoud warns again
	}
	if( r_useForwardLists.GetBool() && r_useShadowAtlas.GetInteger() == 0 && !lightListSaidNoAtlas )
	{
		lightListSaidNoAtlas = true;
		common->Printf( "lightlists: r_useForwardLists needs r_useShadowAtlas: with the atlas off it reads as 0\n" );
	}
	// No view lists a pair unless the forward pass runs in it, and lists need the atlas; the sky view, mirrors and
	// GUI worlds build nothing ( D40, D79 ).
	const bool wantLists = r_useForwardLists.GetBool() && r_useShadowAtlas.GetInteger() != 0 && viewDef->isMainView
						   && ( viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_NOAMBIENT ) ) == 0;
	bool wantRecords = wantLists;
	// ---- TRACK V ( V2 ): the froxel fog's switch ( renderer/VolumetricFog.h ): how far its inject reads this view's
	// records, 0 = not at all. While it reads them, the records, the bins and the tile bits are built with the lists
	// off as well; they list nothing ( llv->lists stays the lists' own switch ) ----
	bool fogIdle = false;		// V6 ( bite V6h ): the reach is 0 because the view holds nothing the fog draws
	const float fogReach = R_VolumetricFogBeginView( viewDef, fogIdle );
	wantRecords = wantRecords || fogReach > 0.0f;
	// ---- END TRACK V ----
	if( !wantRecords )
	{
		// ---- TRACK V ( V6, bite V6h ): an idle fog view without records. Before V6h every fog view built records while
		// the fog was on, so R_LightListHistory moved the stamp each frame and the pass's history ended with the first
		// view it did not draw. This view moves no stamp: without this line the next fog view's prevFrame would still
		// name the last view the pass drew, and with a still camera the pass would read a history from before the gap ----
		if( fogIdle )
		{
			lightListPrevFrame = 0;
		}
		// ---- END TRACK V ----
		return;
	}

	int numLights = 0;
	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		numLights++;
	}

	lightListParms_t parms;
	memset( &parms, 0, sizeof( parms ) );
	parms.width = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
	parms.height = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;
	// the projection's side planes as view x / z: ndc x = P[0] * x / z - P[8] ( column-major, the eye looks down -z );
	// the unjittered matrix, so the rule's samples do not move with the TAA jitter
	const float* P = viewDef->unjitteredProjectionMatrix;
	parms.tanLeft = ( -1.0f + P[8] ) / P[0];
	parms.tanRight = ( 1.0f + P[8] ) / P[0];
	parms.tanBottom = ( -1.0f + P[9] ) / P[5];
	parms.tanTop = ( 1.0f + P[9] ) / P[5];
	parms.zNear = viewDef->renderView.cramZNear ? ( r_znear.GetFloat() * 0.25f ) : r_znear.GetFloat();	// as R_SetupProjectionMatrix
	// a tile is as large as r_zbinTileSize asks, and larger where the view would pass the builder's LL_MAX_TILES
	// tiles a side ( 8-pixel tiles in a view wider than 4,096 pixels )
	parms.tileSize = Max( r_zbinTileSize.GetInteger(), ( Max( parms.width, parms.height ) + LL_MAX_TILES - 1 ) / LL_MAX_TILES );
	// ---- TRACK J ( WP-J32 ): in a scaled view a tile keeps its size on the screen: chosen as above for the view's place in
	// the window, then times the factor ( 16 window pixels are 24 render pixels at 1.5 ), rounded up so the tile count is
	// never more than the window's; at r_zbinTileSize 8 or 16 the product is whole and the count is the window's
	// ( supersample-2026-11-27/00-PROPOSAL.md, 2.5 ). The tiles only cull: the picture is the same at any size ----
	if( R_ViewIsScaled( viewDef ) )
	{
		const int windowTile = Max( r_zbinTileSize.GetInteger(), ( Max( viewDef->windowRect.GetWidth(), viewDef->windowRect.GetHeight() ) + LL_MAX_TILES - 1 ) / LL_MAX_TILES );
		parms.tileSize = ( windowTile * R_ViewSupersampleQuarters( viewDef ) + 3 ) >> 2;
	}
	R_SupersampleNoteTiles( viewDef, parms.tileSize, ( parms.width + parms.tileSize - 1 ) / parms.tileSize, ( parms.height + parms.tileSize - 1 ) / parms.tileSize );
	// ---- END TRACK J ----
	parms.numBins = r_zbinCount.GetInteger();
	parms.binFar = Max( r_zbinFar.GetFloat(), 1.0f );
	parms.wideDepth = r_zbinWideDepth.GetFloat();
	parms.forcePath = r_surfLightForcePath.GetInteger();
	parms.fetchCost = r_surfLightFetchCost.GetFloat();
	parms.unsampledMax = r_surfLightUnsampledMax.GetInteger();
	parms.poolCap = LL_MAX_POOL;
	parms.dedupPool = r_staticModelBlocks.GetBool() || r_sortModelSurfaces.GetBool();

	lightListView_t* llv = ( lightListView_t* )R_ClearedFrameAlloc( sizeof( lightListView_t ), FRAME_ALLOC_UNKNOWN );
	llv->lights = ( lightListLight_t* )R_FrameAlloc( Max( numLights, 1 ) * sizeof( lightListLight_t ), FRAME_ALLOC_UNKNOWN );
	llv->lightOfInput = ( viewLight_t** )R_FrameAlloc( Max( numLights, 1 ) * sizeof( viewLight_t* ), FRAME_ALLOC_UNKNOWN );
	llv->flagsOfInput = ( uint32* )R_FrameAlloc( Max( numLights, 1 ) * sizeof( uint32 ), FRAME_ALLOC_UNKNOWN );
	llv->lists = wantLists;
	llv->showMode = r_showLightLists.GetInteger();
	llv->allMaterials = r_forwardMaterials.GetBool();							// read here, once: the model jobs read the view, not the cvars
	llv->expandMaterials = r_forwardExpandMaterials.GetBool();
	llv->twin = r_showLightDiff.GetInteger() != 0;
	llv->diff = r_showLightDiff.GetInteger() == 2;
	llv->log = r_lightListLog.GetBool();
	llv->lightScale = R_LightScaleForView( viewDef );							// the flatten below multiplies the colours by it ( TRACK J ( WP-J33 ): RB-4, 3 in a grid capture )
	llv->viewFrame = tr.frameCount;

	//puncho - reconcile: an emitter's debug views ( r_showEmitters ) are the legacy pass's, so none is listed while one is on; read once per view
	const bool emitterDebug = r_showEmitters.GetInteger() != 0;

	// viewLight_t -> the builder's flat input
	int n = 0;
	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		const uint32 flags = R_LightListRecordFlags( vLight, emitterDebug, &llv->unknownLightModes, NULL );
		const idScreenRect& sr = vLight->scissorRect;
		if( flags == 0 || sr.IsEmpty() )
		{
			continue;															// no record, or no pixel: lights nothing in this view
		}
		if( fogReach <= 0.0f && ( flags & RLF_CLUSTERED ) == 0 )
		{
			continue;															// F5 ( review F1-2 ): only the froxel fog reads a record the lists cannot use
		}
		lightListLight_t& L = llv->lights[n];
		// the bin range is linear view distance, zNear / zmax .. zNear / zmin ( reversed-Z: zmax is the nearest );
		// with r_useLightScissors 0 the scissor's depth range is the cleared one and the light takes every bin
#if ID_REVERSED_Z
		L.zMin = parms.zNear / Max( sr.zmax, 1e-7f );
		L.zMax = ( sr.zmin > 0.0f ) ? Min( parms.zNear / sr.zmin, 2.0f * parms.binFar ) : 2.0f * parms.binFar;
#else
		L.zMin = parms.zNear / Max( 1.0f - sr.zmin, 1e-7f );
		L.zMax = ( sr.zmax < 1.0f ) ? Min( parms.zNear / ( 1.0f - sr.zmax ), 2.0f * parms.binFar ) : 2.0f * parms.binFar;
#endif
		// the scissor is GL-style ( y up from the bottom ); tiles count rows from the top. One pixel of padding, so a
		// TAA jitter never moves a light's edge into a tile that lacks its bit
		L.x0 = ( int16 )idMath::ClampInt( 0, parms.width - 1, sr.x1 - 1 );
		L.x1 = ( int16 )idMath::ClampInt( 0, parms.width - 1, sr.x2 + 1 );
		L.y0 = ( int16 )idMath::ClampInt( 0, parms.height - 1, parms.height - 1 - sr.y2 - 1 );
		L.y1 = ( int16 )idMath::ClampInt( 0, parms.height - 1, parms.height - 1 - sr.y1 + 1 );
		L.importance = sr.GetArea();
		// shadowed: exactly the lights R_BuildLightLists gives shadow rows
		L.features = ( uint16 )( ( ( vLight->shadowLOD != -1 ) ? LLF_SHADOWED : 0 )
								 | ( ( flags & RLF_EMITTER ) ? LLF_EMITTER : 0 ) | ( ( flags & RLF_POINT ) ? LLF_POINT : LLF_PROJECTED )
								 | ( ( vLight->noSpecular & viewLight_t::VLSF_LIGHTFROXEL_ELIGIBLE ) != 0 ? LLF_LIGHTFROXEL : 0 ) );
		L.clustered = ( flags & RLF_CLUSTERED ) ? 1 : 0;
		L.primarySun = vLight->isPrimarySun ? 1 : 0;
		llv->lightOfInput[n] = vLight;
		llv->flagsOfInput[n] = flags;
		n++;
	}
	llv->numLights = n;

	// ---- WP-J16 ( Wave 4A ): deterministic caustic-light selection & per-view row packing ----
	if( wantLists && r_caustics.GetBool() && viewDef->renderWorld != NULL )
	{
		struct causticCand_t
		{
			int			inputIdx;
			int			uniqueId;
			bool		hasWaterPlane;
			idBounds	waterBounds;
			float		planeZ;
			float		amp;
		};
		const int maxCaustics = idMath::ClampInt( 1, MAX_CAUSTIC_ROWS, r_causticsLights.GetInteger() );
		causticCand_t cands[ MAX_CAUSTIC_ROWS ];
		int numCands = 0;
		auto insertCand = [&]( const causticCand_t& cand )
		{
			// Maintain the smallest maxCaustics entries by uniqueId ascending (stable on ties)
			if( numCands == maxCaustics && cand.uniqueId >= cands[ maxCaustics - 1 ].uniqueId )
			{
				return;
			}
			int pos = numCands;
			if( numCands < maxCaustics )
			{
				numCands++;
			}
			else
			{
				pos = maxCaustics - 1;
			}
			while( pos > 0 && cands[ pos - 1 ].uniqueId > cand.uniqueId )
			{
				cands[ pos ] = cands[ pos - 1 ];
				pos--;
			}
			cands[ pos ] = cand;
		};
		const idList<idRenderWorldLocal::causticSurface_t, TAG_RENDER>& waterSurfs = viewDef->renderWorld->causticSurfaces;
		for( int i = 0; i < n; i++ )
		{
			if( ( llv->flagsOfInput[i] & RLF_CLUSTERED ) == 0 )
			{
				continue;
			}
			viewLight_t* vLight = llv->lightOfInput[i];
			if( vLight == NULL || vLight->shadowLOD == -1 || vLight->lightDef == NULL || vLight->lightDef->parms.causticMode == 2 )
			{
				continue;
			}
			causticCand_t cand;
			cand.inputIdx = i;
			cand.uniqueId = vLight->lightDef->uniqueId;
			if( vLight->lightDef->parms.causticMode == 1 )
			{
				cand.hasWaterPlane = false;
				cand.waterBounds.Clear();
				cand.planeZ = 0.0f;
				cand.amp = ( vLight->lightDef->parms.causticAmp8 > 0 ) ? ( vLight->lightDef->parms.causticAmp8 / 64.0f ) : 1.0f;
				insertCand( cand );
			}
			else if( waterSurfs.Num() > 0 )
			{
				int bestIdx = -1;
				float bestArea = 0.0f;
				for( int w = 0; w < waterSurfs.Num(); w++ )
				{
					const idRenderWorldLocal::causticSurface_t& cs = waterSurfs[w];
					if( !cs.bounds.IntersectsBounds( vLight->lightDef->globalLightBounds ) )
					{
						continue;
					}
					const bool aboveWater = vLight->parallel ? ( vLight->globalLightOrigin.z > 0.0f ) : ( vLight->lightDef->globalLightOrigin.z > cs.planeZ + 1.0f );
					if( !aboveWater )
					{
						continue;
					}
					const float area = Max( cs.bounds[1].x - cs.bounds[0].x, 0.0f ) * Max( cs.bounds[1].y - cs.bounds[0].y, 0.0f );
					if( bestIdx < 0 || area > bestArea )
					{
						bestIdx = w;
						bestArea = area;
					}
				}
				if( bestIdx >= 0 )
				{
					const idRenderWorldLocal::causticSurface_t& cs = waterSurfs[bestIdx];
					cand.hasWaterPlane = true;
					cand.waterBounds = cs.bounds;
					cand.planeZ = cs.planeZ;
					cand.amp = cs.amp;
					insertCand( cand );
				}
			}
		}
		const int numCaustic = numCands;
		if( numCaustic > 0 )
		{
			shadowRow_t* crows = ( shadowRow_t* )R_ClearedFrameAlloc( numCaustic * sizeof( shadowRow_t ), FRAME_ALLOC_UNKNOWN );
			const double ox = viewDef->renderOrigin.x;
			const double oy = viewDef->renderOrigin.y;
			const double oz = viewDef->renderOrigin.z;
			const float timeSec = ( float )( viewDef->renderView.time[0] * 0.001 );
			const float freqScale = 0.045f;
			const float invFocusDepth = 1.0f / 160.0f;
			const float debugMode = ( float )r_causticsDebug.GetInteger();
			for( int c = 0; c < numCaustic; c++ )
			{
				const causticCand_t& cand = cands[c];
				llv->flagsOfInput[cand.inputIdx] |= RLF_CAUSTIC | ( ( uint32 )( c & 7 ) << RLF_CAUSTIC_SLOT_SHIFT );
				llv->lights[cand.inputIdx].features |= LLF_CAUSTIC;
				shadowRow_t& row = crows[c];
				if( cand.hasWaterPlane )
				{
					row.worldToShadow[0].Set(
						( float )( cand.waterBounds[0].x - ox ),
						( float )( cand.waterBounds[0].y - oy ),
						( float )( cand.waterBounds[1].x - ox ),
						( float )( cand.waterBounds[1].y - oy ) );
					row.worldToShadow[1].Set( ( float )( cand.planeZ - oz ), cand.amp, invFocusDepth, 1.0f );
					row.worldToShadow[3].Set( 0.0045f, 0.0018f, 0.0009f, debugMode );
				}
				else
				{
					row.worldToShadow[0].Set( -1e9f, -1e9f, 1e9f, 1e9f );
					row.worldToShadow[1].Set( 0.0f, cand.amp, invFocusDepth, 0.0f );
					row.worldToShadow[3].Set( 0.0f, 0.0f, 0.0f, debugMode );
				}
				row.worldToShadow[2].Set( 0.8660254f, 0.5f, freqScale, timeSec );
				row.atlasRect.Set( ( float )ox, ( float )oy, 0.0f, 0.0f );
			}
			viewDef->causticRows = crows;
			viewDef->numCausticRows = numCaustic;
		}
	}
	// ---- END WP-J16 ----

	lightListArena_t arena;
	arena.size = R_LightListArenaBytes( parms, n );
	arena.base = ( byte* )R_FrameAlloc( arena.size, FRAME_ALLOC_UNKNOWN );
	arena.used = 0;
	R_LightListSetup( parms, n, llv->tables, arena );
	R_LightListNumber( llv->lights, n, llv->tables, arena );
	for( int i = 0; i < n; i++ )
	{
		llv->lightOfInput[i]->recordNumber = llv->tables.recordOfLight[i];
	}

	// tile bits: one job per band of rows ( D79 ), each writes only its rows
	const lightListTables_t& t = llv->tables;
	llv->tileBits = ( uint32* )R_ClearedFrameAlloc( t.tilesX * t.tilesY * t.wordsPerTile * sizeof( uint32 ), FRAME_ALLOC_UNKNOWN );
	if( t.numRecords > 1 )														// record 0, the sun's, is never binned: a view with no other record sets no bit
	{
		const int bands = Min( t.tilesY, 16 );
		lightListRowJob_t* jobs = ( lightListRowJob_t* )R_FrameAlloc( bands * sizeof( lightListRowJob_t ), FRAME_ALLOC_UNKNOWN );
		for( int i = 0; i < bands; i++ )
		{
			jobs[i].tables = &llv->tables;
			jobs[i].row0 = t.tilesY * i / bands;
			jobs[i].row1 = t.tilesY * ( i + 1 ) / bands;
			jobs[i].tileBits = llv->tileBits;
			tr.frontEndJobList->AddJob( ( jobRun_t )R_LightListRowJob, &jobs[i] );
		}
		tr.frontEndJobList->Submit();
		tr.frontEndJobList->Wait();
	}

	// the C1 records, in record order; record 0 stays empty when the view has no primary sun
	recordLight_t* records = ( recordLight_t* )R_ClearedFrameAlloc( t.numRecords * sizeof( recordLight_t ), FRAME_ALLOC_UNKNOWN );
	llv->rowsOfRecord = ( byte* )R_ClearedFrameAlloc( t.numRecords, FRAME_ALLOC_UNKNOWN );
	for( int r = 0; r < t.numRecords; r++ )
	{
		records[r].shadowRow = -1;
		records[r].ids.z = -1.0f;
		const int input = t.lightOfRecord[r];
		if( input >= 0 )
		{
			R_LightListFlattenRecord( llv->lightOfInput[input], llv->flagsOfInput[input], t.importanceRank[r], llv->lightScale, records[r] );
		}
	}
	if( R_LightListFogEligible( viewDef ) )
	{
		R_LightListHistory( viewDef, llv, records );
	}
	// ---- TRACK V ( V2 ): the lights the froxel fog keeps lit ( R_ViewLightIsLit ): their fog is in sight ----
	if( fogReach > 0.0f )
	{
		R_VolumetricFogMarkLights( llv, records, fogReach );
	}
	// ---- END TRACK V ----
	viewDef->recordLights = records;
	viewDef->numRecordLights = t.numRecords;
	viewDef->lightListView = llv;
	R_LightListCapture( llv );
}

static ID_INLINE bool R_LightListMaterialEligible( const lightListView_t* llv, const idMaterial* shader )
{
	return llv->expandMaterials ? shader->CanForwardList() : ( shader->GetFastPathBumpImage() != NULL );
}

/*
====================
R_LightListTakePair

H3, in R_AddSingleModel's contacted-light loop, where the lit drawSurf_t of ( surface, light ) would be made, on a
model job. LL_PAIR_LISTED: the pair is listed on the base surface and the caller makes no lit surface ( it still
makes the shadow surface ). LL_PAIR_LEGACY: the caller's code runs as it always did. LL_PAIR_TWIN ( the difference
view ): listed, and the caller makes the lit surface too and marks it. baseDrawSurf is NULL when the surface was
not linked to the view ( a deform made other surfaces ). maxLights bounds the run: since F7 the surface's own
count of lights to visit ( review O2-11 ). The job reads the view's tables, final since the first hook, and writes only its own surface.

The forward pass draws a surface once, with one bump, one diffuse and one specular image and no texture matrix or
vertex colour: either fast-path materials ( idMaterial::SetFastPathImages; the property, not the cvar
r_skipInteractionFastPath ), or ( when r_forwardExpandMaterials is on, F11 Phase 1 ) any material passing
idMaterial::CanForwardList(). Every other material keeps the legacy pass, whatever its keyword says.
F4: a translucent surface too when its sort is SS_FAR or above: ForwardPass( translucent ) draws it after the fog
apply ( D50, D83 ). A lit decal ( translucent below SS_FAR ) keeps the legacy pass, which lights it before the apply,
under the blended decals that may lie over it ( the owner's decision of 2026-11-12, D83 as amended ).
F5: a test added here needs its reason in R_LightListCensus, which would count it as an unlinked surface.
====================
*/
int R_LightListTakePair( const viewDef_t* viewDef, const viewLight_t* vLight, const idMaterial* shader, drawSurf_t* baseDrawSurf, int maxLights )
{
	const lightListView_t* llv = viewDef->lightListView;
	if( llv == NULL || !llv->lists || baseDrawSurf == NULL )
	{
		return LL_PAIR_LEGACY;
	}
	const int record = vLight->recordNumber;
	if( record < 0 || record >= llv->tables.firstFogOnly || ( record == 0 && !llv->tables.sunListed ) )
	{
		return LL_PAIR_LEGACY;													// no record, a fog-only record, or a sun that is not listed
	}
	if( !( llv->allMaterials || shader->TestMaterialFlag( MF_FORWARD ) ) || !R_LightListMaterialEligible( llv, shader ) )
	{
		return LL_PAIR_LEGACY;													// the forward pass does not draw it
	}
	if( shader->Coverage() == MC_TRANSLUCENT && shader->GetSort() < SS_FAR )
	{
		return LL_PAIR_LEGACY;													// F4: a lit decal, lit before the fog apply
	}
	lightListSurface_t* s = baseDrawSurf->lightList;
	if( s == NULL )
	{
		// the surface's list and its run in one block ( frame memory comes in whole cache lines, cleared ). The run
		// can hold every light of the entity that can be listed: no more than touch it, no more than have a
		// listable record
		const int maxRun = Min( maxLights, llv->tables.firstFogOnly );
		s = ( lightListSurface_t* )R_FrameAlloc( sizeof( lightListSurface_t ) + maxRun * sizeof( uint16 ), FRAME_ALLOC_DRAW_SURFACE );
		s->run = ( uint16* )( s + 1 );
		s->count = 0;
		baseDrawSurf->lightList = s;
	}
	s->run[ s->count++ ] = ( uint16 )record;
	return llv->twin ? LL_PAIR_TWIN : LL_PAIR_LISTED;
}

/*
====================
R_LightListFinishSurface

H3, after the contacted-light loop of one surface, on the model job: the run becomes an ascending set, and the path
is chosen here, because the tables are final and the samples cost a few hundred nanoseconds that the serial pack
should not pay. The shape is the surface's bounds through the model-view matrix: a chunk ( one bounds axis under a
unit ) as its rectangle, anything else as a box. Nothing about the chunk grid is stored or read.
====================
*/
void R_LightListFinishSurface( const viewDef_t* viewDef, drawSurf_t* baseDrawSurf )
{
	if( baseDrawSurf->lightList == NULL )
	{
		return;
	}
	lightListSurface_t& s = *baseDrawSurf->lightList;
	const lightListView_t* llv = viewDef->lightListView;
	uint32 mask[LL_MAX_WORDS];
	s.count = ( int16 )R_LightListFinishRun( llv->tables, s.run, s.count, mask );

	const idBounds& b = baseDrawSurf->frontEndGeo->bounds;
	const float* m = baseDrawSurf->space->modelViewMatrix;
	const idVec3 size = b[1] - b[0];
	lightListShape_t shape;
	shape.origin.x = m[0] * b[0].x + m[4] * b[0].y + m[8] * b[0].z + m[12];
	shape.origin.y = m[1] * b[0].x + m[5] * b[0].y + m[9] * b[0].z + m[13];
	shape.origin.z = -( m[2] * b[0].x + m[6] * b[0].y + m[10] * b[0].z + m[14] );		// view space: +z forward
	shape.numEdges = 0;
	// F7 ( review CN2-6 ): only a surface thin on exactly one axis is a plane. One thin on two or three ( a sliver a cut
	// left, a point ) is sampled as its box: as a plane it got an edge of nearly no length, and the normal of the two
	// edges, which the samples are weighed by, came out of rounding or as NaN
	int thinAxes = 0;
	for( int a = 0; a < 3; a++ )
	{
		thinAxes += ( size[a] < 1.0f ) ? 1 : 0;
	}
	for( int a = 0; a < 3; a++ )
	{
		if( thinAxes == 1 && size[a] < 1.0f )
		{
			// the chunk's plane: the bounds say it, nothing was stored
			continue;
		}
		shape.edges[shape.numEdges].x = m[a * 4 + 0] * size[a];
		shape.edges[shape.numEdges].y = m[a * 4 + 1] * size[a];
		shape.edges[shape.numEdges].z = -m[a * 4 + 2] * size[a];
		shape.numEdges++;
	}

	int how = 0;
	s.path = ( byte )R_LightListChoosePath( llv->tables, llv->tileBits, shape, s.run, s.count, mask, baseDrawSurf->material->GetForwardTag(), &how );
	s.how = ( byte )how;
}

/*
====================
R_LightListLoud

A full table or an unknown tag: one console warning of each kind per map, not per frame, and the counters every
frame in the log line. The session keeps one render world for every map, so the kinds a map has had are cleared
where the engine drops its view history ( R_NumberRecordLights ). With r_lightListStrict it stops the author's
machine instead, in any view that has one of them.
====================
*/
static void R_LightListLoud( const lightListView_t* llv )
{
	const lightListStats_t& st = llv->stats;
	const int now = ( st.capped > 0 ? 1 : 0 ) | ( st.zbinAllSurfs > 0 ? 2 : 0 ) | ( ( st.unknownTags + llv->unknownLightModes ) > 0 ? 4 : 0 );
	const int fresh = r_lightListStrict.GetBool() ? now : ( now & ~lightListWarned );
	if( fresh == 0 )
	{
		return;
	}
	lightListWarned |= fresh;
	idStr msg;
	if( fresh & 1 )
	{
		msg += va( "%d lights past the %d records of a view keep the legacy path. ", st.capped, LL_MAX_RECORDS );
	}
	if( fresh & 2 )
	{
		msg += va( "the pool is full ( %d words ): %d surfaces are lit through unmasked Z-bins and may gain light ( magenta in r_showLightLists 2 ). ", LL_MAX_POOL, st.zbinAllSurfs );
	}
	if( fresh & 4 )
	{
		msg += va( "%d surfaces and %d lights carry a forward tag the engine does not know, read as 0. ", st.unknownTags, llv->unknownLightModes );
	}
	if( r_lightListStrict.GetBool() )
	{
		common->FatalError( "lightlists: %s", msg.c_str() );
	}
	common->Warning( "lightlists: %s", msg.c_str() );
}

/*
====================
R_LightListPrintRecords

"listLightRecords" arms it; the next view that builds records prints them, one line each, and disarms it.
====================
*/
static bool lightListPrintArmed = false;

static void R_LightListPrintRecords( const viewDef_t* viewDef, const lightListView_t* llv )
{
	lightListPrintArmed = false;
	const lightListTables_t& t = llv->tables;
	common->Printf( "lightlists: %d records ( narrow below %d, wide below %d, fog only from there ), %d shadow rows, %d vanished, previous view at frame %d\n",
					t.numRecords, t.firstWide, t.firstFogOnly, viewDef->numShadowRows, llv->numVanishedPrev, llv->prevFrame );
	for( int r = 0; r < t.numRecords; r++ )
	{
		const recordLight_t& rec = viewDef->recordLights[r];
		const lightListRect_t& rect = t.rect[r];
		common->Printf( "  %4d id %5d flags %03x rank %4d row %4d ( %d ) prev %4d tiles x %d-%d y %d-%d color %.3f %.3f %.3f %.1f origin %.1f %.1f %.1f\n",
						r, rec.uniqueId, rec.flags, ( int )rec.ids.x, rec.shadowRow, ( int )llv->rowsOfRecord[r], ( int )rec.ids.z,
						( int )rect.x0, ( int )rect.x1, ( int )rect.y0, ( int )rect.y1,
						rec.color.x, rec.color.y, rec.color.z, rec.color.w, rec.originInvRadiusSq.x, rec.originInvRadiusSq.y, rec.originInvRadiusSq.z );
	}
}

/*
====================
R_LightListCensus

F5, r_lightListLog's second line ( WP-F5's verify ): every lit pair of a listing view that the legacy pass draws, by
the first reason that kept it there ( lightListWhy_t ). Serial, after R_AddModels has linked the interaction chains
and before R_OptimizeViewLightsList: a lit drawSurf_t on a light's chains is a legacy pair, but for the difference
view's twins, which are counted apart. A fog or blend light's chains hold the surfaces it is drawn over, not lit
pairs: counted apart too. These are the pairs the frontend left legacy, whether or not the backend then draws them
( r_skipInteractions, r_skipTranslucent ). Whether a light is listable is read from the flags R_LightListRecordFlags
gave its input when it has a record; its reason, from that function again, which reads r_showEmitters ( here ),
r_forwardLightKinds and the default lights' images again: nothing writes them between the two hooks of one view
====================
*/
static void R_LightListCensus( const viewDef_t* viewDef, const lightListView_t* llv )
{
	const lightListTables_t& t = llv->tables;
	const bool emitterDebug = r_showEmitters.GetInteger() != 0;
	int count[LLW_NUM] = { 0 };
	int pairs = 0;
	int twins = 0;
	int fogBlend = 0;
	for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		const drawSurf_t* chains[3] = { vLight->localInteractions, vLight->globalInteractions, vLight->translucentInteractions };
		const idMaterial* lightShader = vLight->lightShader;
		if( lightShader == NULL || lightShader->IsFogLight() || lightShader->IsBlendLight() )
		{
			for( int c = 0; c < 3; c++ )
			{
				for( const drawSurf_t* walk = chains[c]; walk != NULL; walk = walk->nextOnLight )
				{
					fogBlend++;
				}
			}
			continue;
		}
		// the light's side: as decided, when it has a record
		const int record = vLight->recordNumber;
		int lightWhy = -1;
		if( record >= 0 && record < t.numRecords && t.lightOfRecord[record] >= 0 )
		{
			if( ( llv->flagsOfInput[ t.lightOfRecord[record] ] & RLF_CLUSTERED ) == 0 )
			{
				int dummyModes = 0;
				lightWhy = LLW_OTHER;
				R_LightListRecordFlags( vLight, emitterDebug, &dummyModes, &lightWhy );
			}
			else if( record >= t.firstFogOnly || ( record == 0 && !t.sunListed ) )
			{
				lightWhy = LLW_OTHER;											// a safety net: a clustered record lies below firstFogOnly, a clustered sun is listed
			}
		}
		else
		{
			int dummyModes = 0;
			lightWhy = LLW_OTHER;
			const uint32 flags = R_LightListRecordFlags( vLight, emitterDebug, &dummyModes, &lightWhy );
			if( flags & RLF_CLUSTERED )
			{
				lightWhy = LLW_NO_RECORD;
			}
		}
		for( int c = 0; c < 3; c++ )
		{
			for( const drawSurf_t* walk = chains[c]; walk != NULL; walk = walk->nextOnLight )
			{
				if( walk->lightList == &lightListTwinMark )
				{
					twins++;
					continue;
				}
				int why = lightWhy;
				if( why < 0 )
				{
					// the material's and the surface's side, R_LightListTakePair's tests: the slow path, the decal ( a
					// ruling ), then the keyword ( a switch ), as on the light's side
					const idMaterial* shader = walk->material;
					if( !R_LightListMaterialEligible( llv, shader ) )
					{
						why = LLW_SLOW_PATH;
					}
					else if( shader->Coverage() == MC_TRANSLUCENT && shader->GetSort() < SS_FAR )
					{
						why = LLW_DECAL;
					}
					else if( !( llv->allMaterials || shader->TestMaterialFlag( MF_FORWARD ) ) )
					{
						why = LLW_NOT_FORWARD;
					}
					else
					{
						why = LLW_UNLINKED;
					}
				}
				count[why]++;
				pairs++;
			}
		}
	}
	common->Printf( "lightlists: legacy pairs %d | multi-stage %d cookie %d matrix %d ambient %d slow-path %d | decal %d parallel %d kinds %d key %d "
					"debug %d noRecord %d notForward %d unlinked %d other %d | twins %d fogBlend %d\n",
					pairs, count[LLW_MULTI_STAGE], count[LLW_COOKIE], count[LLW_MATRIX], count[LLW_AMBIENT], count[LLW_SLOW_PATH], count[LLW_DECAL],
					count[LLW_PARALLEL], count[LLW_KINDS], count[LLW_KEY], count[LLW_DEBUG], count[LLW_NO_RECORD], count[LLW_NOT_FORWARD],
					count[LLW_UNLINKED], count[LLW_OTHER], twins, fogBlend );
}

/*
====================
R_BuildLightLists

The second hook: after R_AddModels, before R_OptimizeViewLightsList. Serial, in draw order: the shadow row bases,
the pool, the listed counts ( so a listed light keeps its shadows, D9 ), listsBuilt, the warnings, the log line and,
in a view with lists, the census of the pairs left legacy ( F5 ).
====================
*/
void R_BuildLightLists()
{
	viewDef_t* viewDef = tr.viewDef;
	lightListView_t* llv = viewDef->lightListView;
	if( llv == NULL )
	{
		return;
	}
	const lightListTables_t& t = llv->tables;

	// C2: a record's rows are consecutive, one per map the light can have: six faces, the cascades, or one. Every
	// light that can have a shadow map this frame gets its rows. Whether it has one is not known here: the shadow
	// cache's decide pass runs later in R_RenderView, gives a cached light a map although no caster is in this
	// view's chain, and may still take a light's maps away. The backend fills the rows after the atlas pass and
	// leaves those of a light without a map, or of a map without a place, unplaced
	int numRows = 0;
	for( int r = 0; r < t.numRecords; r++ )
	{
		const int input = t.lightOfRecord[r];
		if( input < 0 )
		{
			continue;
		}
		const viewLight_t* vLight = llv->lightOfInput[input];
		// ---- TRACK V ( V3 ): the froxel fog's shadow bits of the record ( renderer/VolumetricFog.h ) ----
		viewDef->recordLights[r].flags |= R_VolumetricFogShadowFlags( viewDef, r, t.numRecords, vLight );
		// ---- END TRACK V ----
		if( vLight->shadowLOD == -1 )
		{
			continue;															// the light casts no shadow
		}
		// parallel first: this engine's parallel lights are point lights too ( any light without a target is )
		const int rows = vLight->parallel ? idMath::ClampInt( 1, 6, r_shadowMapSplits.GetInteger() + 1 ) : ( vLight->pointLight ? 6 : 1 );
		viewDef->recordLights[r].shadowRow = numRows;
		llv->rowsOfRecord[r] = ( byte )rows;
		numRows += rows;
	}
	viewDef->numShadowRows = numRows;

	// the view surfaces the model jobs listed on, in draw order
	lightListSurface_t** surfs = ( lightListSurface_t** )R_FrameAlloc( Max( viewDef->numDrawSurfs, 1 ) * sizeof( lightListSurface_t* ), FRAME_ALLOC_UNKNOWN );
	int numSurfs = 0;
	int poolWords = LL_POOL_FIRST;
	for( int i = 0; i < viewDef->numDrawSurfs; i++ )
	{
		lightListSurface_t* s = viewDef->drawSurfs[i]->lightList;
		if( s != NULL && s->run != NULL )
		{
			surfs[numSurfs++] = s;
			poolWords += Max( ( int )s->count, t.wordsPerSurf );				// whichever of the run and the mask it ends up with
		}
	}
	// the pool is sized by what this view can use, not at its cap: R_FrameAlloc clears what it hands out
	llv->pool = ( uint32* )R_FrameAlloc( Min( poolWords, LL_MAX_POOL ) * sizeof( uint32 ), FRAME_ALLOC_UNKNOWN );
	// per record, the surfaces that list it
	int* listed = ( int* )R_ClearedFrameAlloc( LL_MAX_RECORDS * sizeof( int ), FRAME_ALLOC_UNKNOWN );
	memset( &llv->stats, 0, sizeof( llv->stats ) );
	R_LightListPack( t, surfs, numSurfs, llv->pool, listed, llv->stats );
	for( int i = 0; i < llv->numLights; i++ )
	{
		viewLight_t* vLight = llv->lightOfInput[i];
		if( vLight->recordNumber >= 0 && listed[ vLight->recordNumber ] > 0 )
		{
			vLight->numListedSurfs = listed[ vLight->recordNumber ];			// D9: R_ViewLightIsLit counts it, so the light keeps its shadow maps
			tr.pc.c_listedLights++;
		}
	}
	viewDef->listsBuilt = llv->lists;
	// the warnings speak of the lists ( the legacy path, forward tags ): a view without lists has nothing to warn of
	if( llv->lists )
	{
		R_LightListLoud( llv );
	}
	// ---- TRACK V ( V2 ): the record cap in the fog's words, for a view whose tables are the fog's alone ----
	R_VolumetricFogRecordCap( llv );
	// ---- END TRACK V ----
	if( r_lightListLog.GetBool() )
	{
		const lightListStats_t& st = llv->stats;
		llv->stats.hash = R_LightListHash( t, llv->tileBits, llv->pool, st.poolUsed, surfs, numSurfs );
		common->Printf( "lightlists: frame %d records %d ( narrow %d wide %d fog %d ) capped %d | surfaces list %d zbin %d zbinAll %d | by forced %d tag %d short %d "
						"sampled %d unsampled %d unknownTags %d | pairs %d pool %d overflow %d | rows %d vanished %d | hash %08x\n",
						tr.frameCount, st.records, st.narrow, st.wide, st.fogOnly, st.capped, st.listSurfs, st.zbinSurfs, st.zbinAllSurfs,
						st.how[LLH_FORCED], st.how[LLH_TAG], st.how[LLH_SHORT], st.how[LLH_SAMPLED], st.how[LLH_UNSAMPLED], st.unknownTags + llv->unknownLightModes,
						st.listedPairs, st.poolUsed, st.poolOverflow, numRows, llv->numVanishedPrev, st.hash );
		if( llv->lists )
		{
			R_LightListCensus( viewDef, llv );								// F5: the pairs left on the legacy pass
		}
	}
	if( lightListPrintArmed )
	{
		R_LightListPrintRecords( viewDef, llv );
	}
}

/*
====================
R_LightListDrawParms
R_LightListViewParms

The backend's lanes ( C18 ). Per draw, rpSurfLights: the first pool word, the run length, the path and the feature
mask; since F3 the draw pushes this lane as a push-constant range of its own ( RP_SURFLIGHTS_SLOT ), and no parm set
holds it. Per view: the tile size, the tiles per row, the words per tile and the bin count; the bins per unit, near,
far, and r_showLightLists in the spare lane.

The integers travel as FLOAT VALUES, which the shader converts back with uint( x ): every one of them is far below
2^24, so the conversion is exact. They cannot travel as bits read back with asuint, as C18 has it: the bits of a
small integer are a denormal float, the backend's thread runs with denormals read as zero ( found by running it ),
and idRenderProgManager::SetUniformValue stores a lane only when it compares unequal to what it holds, so a lane of
such bits was never stored.
====================
*/
void R_LightListDrawParms( const lightListSurface_t& s, float out[4] )
{
	out[0] = ( float )s.first;
	out[1] = ( float )s.count;
	out[2] = ( float )s.path;
	out[3] = ( float )s.featureMask;
}

void R_LightListViewParms( const lightListView_t* llv, float zbinParms[4], float zbinScale[4] )
{
	const lightListTables_t& t = llv->tables;
	zbinParms[0] = ( float )t.parms.tileSize;
	zbinParms[1] = ( float )t.tilesX;
	zbinParms[2] = ( float )t.wordsPerTile;
	zbinParms[3] = ( float )t.parms.numBins;
	zbinScale[0] = t.binScale;
	zbinScale[1] = t.parms.zNear;
	zbinScale[2] = t.parms.binFar;
	zbinScale[3] = ( float )llv->showMode;
}

/*
====================
R_LightListBench_f

"lightListBench [ n ]": rebuilds the captured view's tables n times ( default 100 ) and prints the time per stage
and the hash of the tables. The benchmark ships in the binary.
====================
*/
static idList<lightListLight_t, TAG_RENDER>	lightListCaptureLights;
static lightListParms_t						lightListCaptureParms;

static void R_LightListBench_f( const idCmdArgs& args )
{
	if( lightListCaptureLights.Num() == 0 )
	{
		common->Printf( "lightListBench: nothing captured; set r_lightListCapture 1 first\n" );
		return;
	}
	const int runs = ( args.Argc() > 1 ) ? Max( atoi( args.Argv( 1 ) ), 1 ) : 100;
	const int n = lightListCaptureLights.Num();
	idTempArray<byte> block( R_LightListArenaBytes( lightListCaptureParms, n ) );
	uint64 numberUs = 0, tilesUs = 0;
	uint32 hash = 0;
	for( int k = 0; k < runs; k++ )
	{
		lightListArena_t arena;
		arena.base = block.Ptr();
		arena.size = ( int )block.Size();
		arena.used = 0;
		lightListTables_t t;
		const uint64 t0 = Sys_Microseconds();
		R_LightListSetup( lightListCaptureParms, n, t, arena );
		R_LightListNumber( lightListCaptureLights.Ptr(), n, t, arena );
		const uint64 t1 = Sys_Microseconds();
		idTempArray<uint32> bits( t.tilesX * t.tilesY * t.wordsPerTile );
		bits.Zero();
		R_LightListTileRows( t, 0, t.tilesY, bits.Ptr() );
		const uint64 t2 = Sys_Microseconds();
		numberUs += t1 - t0;
		tilesUs += t2 - t1;
		hash = R_LightListHash( t, bits.Ptr(), NULL, 0, NULL, 0 );
	}
	common->Printf( "lightListBench: %d lights, %d runs: number + bins %.1f us, tile bits %.1f us ( serial ), tables hash %08x\n",
					n, runs, ( double )numberUs / runs, ( double )tilesUs / runs, hash );
}

/*
====================
R_LightListCapture

Called at the end of R_NumberRecordLights while r_lightListCapture is set: keeps the builder's input past the frame.
====================
*/
static void R_LightListCapture( const lightListView_t* llv )
{
	if( !r_lightListCapture.GetBool() || llv == NULL )
	{
		return;
	}
	lightListCaptureParms = llv->tables.parms;
	lightListCaptureLights.SetNum( llv->numLights );
	for( int i = 0; i < llv->numLights; i++ )
	{
		lightListCaptureLights[i] = llv->lights[i];
	}
	r_lightListCapture.SetBool( false );
	common->Printf( "lightlists: captured %d lights\n", llv->numLights );
}

/*
====================
R_LightListDump_f

"lightListDump <file>": the captured input as a versioned binary ( "LLD3", parms, count, lights ): the flat structs
as they are, so an offline harness replays the view with no serializer.
====================
*/
static void R_LightListDump_f( const idCmdArgs& args )
{
	if( args.Argc() < 2 || lightListCaptureLights.Num() == 0 )
	{
		common->Printf( "usage: lightListDump <file> ( after r_lightListCapture 1 )\n" );
		return;
	}
	idFile* f = fileSystem->OpenFileWrite( args.Argv( 1 ) );
	if( f == NULL )
	{
		common->Printf( "lightListDump: cannot write %s\n", args.Argv( 1 ) );
		return;
	}
	const int n = lightListCaptureLights.Num();
	f->Write( "LLD3", 4 );
	f->Write( &lightListCaptureParms, sizeof( lightListCaptureParms ) );
	f->Write( &n, sizeof( n ) );
	f->Write( lightListCaptureLights.Ptr(), n * sizeof( lightListLight_t ) );
	fileSystem->CloseFile( f );
}

static void R_ListLightRecords_f( const idCmdArgs& /* args */ )
{
	lightListPrintArmed = true;
}

/*
====================
R_ListLightTags_f

"listLightTags": every forward tag in use in the loaded level, materials and lights, so a designer sees what the
numbers mean before typing a new one. One line per tag user.
====================
*/
static void R_ListLightTags_f( const idCmdArgs& /* args */ )
{
	static const char* materialTags[LLT_NUM] = { "the rule decides", "always the list", "always the Z-bins" };
	int count = 0;
	for( int i = 0; i < declManager->GetNumDecls( DECL_MATERIAL ); i++ )
	{
		const idMaterial* m = static_cast<const idMaterial*>( declManager->DeclByIndex( DECL_MATERIAL, i, false ) );
		if( m == NULL || !m->TestMaterialFlag( MF_FORWARD ) || m->GetForwardTag() == LLT_AUTO )
		{
			continue;
		}
		const int tag = m->GetForwardTag();
		common->Printf( "material %-48s forward %d ( %s )\n", m->GetName(), tag, ( tag < LLT_NUM ) ? materialTags[tag] : "UNKNOWN, read as 0" );
		count++;
	}
	if( tr.primaryWorld != NULL )
	{
		for( int i = 0; i < tr.primaryWorld->lightDefs.Num(); i++ )
		{
			const idRenderLightLocal* def = tr.primaryWorld->lightDefs[i];
			if( def == NULL || def->parms.forwardMode == LIGHT_FORWARD_AUTO )
			{
				continue;
			}
			const int mode = def->parms.forwardMode;
			common->Printf( "light %5d %-40s forward %d ( %s )\n", i, def->parms.shader ? def->parms.shader->GetName() : "<no shader>", mode,
							mode == LIGHT_FORWARD_LIST ? "always listed" : ( mode == LIGHT_FORWARD_LEGACY ? "never listed" : "UNKNOWN, read as 0" ) );
			count++;
		}
	}
	common->Printf( "%d forward tags in use\n", count );
}

void R_LightListInitCommands()
{
	cmdSystem->AddCommand( "lightListBench", R_LightListBench_f, CMD_FL_RENDERER, "times the light-list builder on the captured view" );
	cmdSystem->AddCommand( "lightListDump", R_LightListDump_f, CMD_FL_RENDERER, "writes the captured light-list input to a file" );
	cmdSystem->AddCommand( "listLightRecords", R_ListLightRecords_f, CMD_FL_RENDERER, "prints the light records of the next main view that builds them" );
	cmdSystem->AddCommand( "listLightTags", R_ListLightTags_f, CMD_FL_RENDERER, "lists the forward tags of materials and lights in the loaded level" );
}
