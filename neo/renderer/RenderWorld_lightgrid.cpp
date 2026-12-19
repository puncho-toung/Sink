/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2025 Robert Beckebans
Copyright (C) 2022 Stephen Pridham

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

#include "RenderCommon.h"
#include "CmdlineProgressbar.h"
#include "../idlib/hashing/CRC32.h"
#include "../framework/Common_local.h" // commonLocal.WaitGameThread();

#include <sys/DeviceManager.h>
extern DeviceManager* deviceManager;
extern idCVar dmap_phaseTimes; //puncho - concurrency package 5: the load timer of the .blightgrid build
// ---- TRACK J ( WP-J33 ) ----
#include "RenderWorld_lightgrid_rays.h"
// ---- END TRACK J ----
#include "RenderWorld_lightsets.h"	// TRACK J ( WP-J29 )


#define LGRID_FILE_EXT			"lightgrid"
#define LGRID_BINARYFILE_EXT	"blightgrid"
#define LGRID_FILEID			"LGRID"
const byte LGRID_VERSION = 3;



static const byte BLGRID_VERSION = 5;
static const unsigned int BLGRID_MAGIC = ( 'P' << 24 ) | ( 'R' << 16 ) | ( 'O' << 8 ) | BLGRID_VERSION;
// ---- TRACK J ( WP-J29 ): a .lightgrid with light sets is version 6 ( its lightSets block ), and so is the cache made of it, so
// that an engine without light sets reads neither; without sets both stay version 5, as before ----
static const byte LGRID_VERSION_SETS = 6;
static const unsigned int BLGRID_MAGIC_SETS = ( 'P' << 24 ) | ( 'R' << 16 ) | ( 'O' << 8 ) | LGRID_VERSION_SETS;
// J29 review ( Opus 1 ): version 7 lists each set's lights ( identity and origin ); 6 still loads, but its sets hold no light and
// the load warns to re-bake ( Carbon's review of the fixes 2: its key matching is gone )
// Carbon's review of the fixes 8: whether the last WriteLightGridsToFile wrote its file in full ( a bake with light sets renames its
// files into place only then ), and whether the last R_WriteEXR did ( Image_files.cpp )
static bool lightGridWriteOk = false;
extern bool r_writeEXROk;
extern bool r_writeEXRReport;		// Neon's read of the fixes 1: an encode error reported in r_writeEXROk, not raised
static const byte LGRID_VERSION_SETS_MEMBERS = 7;
static const unsigned int BLGRID_MAGIC_SETS_MEMBERS = ( 'P' << 24 ) | ( 'R' << 16 ) | ( 'O' << 8 ) | LGRID_VERSION_SETS_MEMBERS;
// ---- END TRACK J ----


idCVar r_bakeStaleGuard( "r_bakeStaleGuard", "1", CVAR_RENDERER | CVAR_BOOL, "reject baked caches for a different map layout" );
static idCVar r_lightGridBudgetMB( "r_lightGridBudgetMB", "512", CVAR_RENDERER | CVAR_INTEGER, "warn when light grid atlas bytes exceed this map budget; 0 disables" );
static idCVar r_lightGridAtlasEdgeRule( "r_lightGridAtlasEdgeRule", "1", CVAR_RENDERER | CVAR_BOOL, "coarsen light grids to fit the texture atlas edge limit" );
// ---- TRACK J ( WP-J7 ) ----
idCVar r_lightGridDirGain( "r_lightGridDirGain", "1.5", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "bake-time one-sided L1 directional darkening on the last bounce (1 = off, >= 1)", 1.0f, 4.0f );
// ---- END TRACK J ----
// ---- TRACK J ( WP-J28 ) ----
idCVar r_lightGridBounces( "r_lightGridBounces", "3", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "default number of bounces for bakeLightGrids (overridden by bounce<N>)", 1, 8 );
// ---- END TRACK J ----
// ---- TRACK J ( WP-J28 ) ----
// set when LoadLightGridImages reloads an atlas: the back end drops the binding sets that still hold the old textures
static bool lightGridImagesReloaded = false;

bool R_TakeLightGridReloadFlag()
{
	const bool f = lightGridImagesReloaded;
	lightGridImagesReloaded = false;
	return f;
}
// ---- END TRACK J ----
// ---- TRACK J ( WP-J29, review 15 ): a light set's live atlas given back raises it too ( RenderWorld_lightsets.cpp ) ----
void R_RaiseLightGridReloadFlag()
{
	lightGridImagesReloaded = true;
}
// ---- END TRACK J ----
static const int MAX_LIGHTGRID_ATLAS_EDGE = 16384;

static const int MAX_LIGHTGRID_ATLAS_SIZE	= 2048;
static const int MAX_AREA_LIGHTGRID_POINTS	= ( MAX_LIGHTGRID_ATLAS_SIZE / LIGHTGRID_IRRADIANCE_SIZE ) * ( MAX_LIGHTGRID_ATLAS_SIZE / LIGHTGRID_IRRADIANCE_SIZE );

//puncho - light-grid hints (P2 review): one atlas edge test for the bake's refusal, the stored-grid loaders and the
// image load; the atlas lays x * z probes along its width and y down its height
static bool LightGridAtlasTooLarge( const int gridBounds[3], int probeSize )
{
	return ( int64 )gridBounds[0] * gridBounds[2] * probeSize > MAX_LIGHTGRID_ATLAS_EDGE || ( int64 )gridBounds[1] * probeSize > MAX_LIGHTGRID_ATLAS_EDGE;
}

static idVec3 defaultLightGridSize = idVec3( 64, 64, 128 );

static unsigned int LightGridMapCRC( int numAreas, const portalArea_t* areas )
{
	unsigned int crc;
	CRC32_InitChecksum( crc );
	CRC32_UpdateChecksum( crc, &numAreas, sizeof( numAreas ) );
	for( int a = 0; a < numAreas; a++ )
	{
		for( int side = 0; side < 2; side++ )
		{
			for( int axis = 0; axis < 3; axis++ )
			{
				const float coordinate = areas[a].globalBounds[side][axis];
				CRC32_UpdateChecksum( crc, &coordinate, sizeof( coordinate ) );
			}
		}
	}
	CRC32_FinishChecksum( crc );
	return crc;
}


LightGrid::LightGrid()
{
	lightGridSize = defaultLightGridSize;
	area = -1;

	irradianceImage = NULL;
	liveIrradianceImage = NULL;		// TRACK J ( WP-J29 )
	imageSingleProbeSize = LIGHTGRID_IRRADIANCE_SIZE;
	imageBorderSize = LIGHTGRID_IRRADIANCE_BORDER_SIZE;
}

void LightGrid::SetupLightGrid( const idBounds& bounds, const char* mapName, const idRenderWorld* world, const idVec3& gridSize, int _area, int numAreas, int maxProbes, bool printToConsole )
{
	//idLib::Printf( "----- SetupLightGrid -----\n" );

	lightGridSize = gridSize;
	lightGridPoints.Clear();

	area = _area;

	imageSingleProbeSize = LIGHTGRID_IRRADIANCE_SIZE;
	imageBorderSize = LIGHTGRID_IRRADIANCE_BORDER_SIZE;

	idVec3 maxs;
	int j = 0;

	int maxGridPoints = MAX_AREA_LIGHTGRID_POINTS;
	if( maxProbes >= 100 )// && maxProbes < MAX_AREA_LIGHTGRID_POINTS )
	{
		maxGridPoints = maxProbes;
	}

	int numGridPoints = maxGridPoints + 1;
	bool atlasTooWide = false;
	bool coarsenedForAtlas = false;
	while( numGridPoints > maxGridPoints || atlasTooWide )
	{
		for( int i = 0; i < 3; i++ )
		{
			lightGridOrigin[i] = lightGridSize[i] * ceil( bounds[0][i] / lightGridSize[i] );
			maxs[i] = lightGridSize[i] * floor( bounds[1][i] / lightGridSize[i] );
			lightGridBounds[i] = ( maxs[i] - lightGridOrigin[i] ) / lightGridSize[i] + 1;
		}

		//puncho - light-grid hints (P2 review): saturate, as a small cell over an open area overflows the int product
		// when r_lightGridAtlasEdgeRule is off; INT_MAX keeps the loop coarsening
		const int64 gridPoints = ( int64 )lightGridBounds[0] * lightGridBounds[1] * lightGridBounds[2];
		numGridPoints = gridPoints > INT_MAX ? INT_MAX : ( int )gridPoints;

		atlasTooWide = r_lightGridAtlasEdgeRule.GetBool() &&
			( ( int64 )lightGridBounds[0] * lightGridBounds[2] * LIGHTGRID_IRRADIANCE_SIZE > MAX_LIGHTGRID_ATLAS_EDGE ||
			  ( int64 )lightGridBounds[1] * LIGHTGRID_IRRADIANCE_SIZE > MAX_LIGHTGRID_ATLAS_EDGE );
		coarsenedForAtlas |= atlasTooWide;

		if( numGridPoints > maxGridPoints || atlasTooWide )
		{
			lightGridSize[ j++ % 3 ] += 16.0f;
		}
	}

	if( coarsenedForAtlas && printToConsole )
	{
		idLib::Printf( "light grid area %i coarsened for atlas edge %i\n", area, MAX_LIGHTGRID_ATLAS_EDGE );
	}

	if( numGridPoints > 0 )
	{
		lightGridPoints.SetNum( numGridPoints );

		if( printToConsole )
		{
			idLib::Printf( "\narea %i of %i (%i x %i x %i) = %i grid points \n", area, numAreas, lightGridBounds[0], lightGridBounds[1], lightGridBounds[2], numGridPoints );
			idLib::Printf( "area %i grid size (%i %i %i)\n", area, ( int )lightGridSize[0], ( int )lightGridSize[1], ( int )lightGridSize[2] );
			idLib::Printf( "area %i grid bounds (%i %i %i)\n", area, ( int )lightGridBounds[0], ( int )lightGridBounds[1], ( int )lightGridBounds[2] );
			//idLib::Printf( "area %i %9u x %" PRIuSIZE " = lightGridSize = (%.2fMB)\n", area, numGridPoints, sizeof( lightGridPoint_t ), ( float )( lightGridPoints.MemoryUsed() ) / ( 1024.0f * 1024.0f ) );
		}

		// ---- TRACK J ( WP-J7 ) ----
		CalculateLightGridPointPositions( world, area, printToConsole );
		// ---- END TRACK J ----
	}
}

void LightGrid::GetBaseGridCoord( const idVec3& origin, int gridCoord[3] )
{
	int             pos[3];

	idVec3 lightOrigin = origin - lightGridOrigin;
	for( int i = 0; i < 3; i++ )
	{
		float           v;

		v = lightOrigin[i] * ( 1.0f / lightGridSize[i] );
		pos[i] = floor( v );

		if( pos[i] < 0 )
		{
			pos[i] = 0;
		}
		else if( pos[i] >= lightGridBounds[i] - 1 )
		{
			pos[i] = lightGridBounds[i] - 1;
		}

		gridCoord[i] = pos[i];
	}
}

int	LightGrid::GridCoordToProbeIndex( int gridCoord[3] )
{
	int             gridStep[3];

	gridStep[0] = 1;
	gridStep[1] = lightGridBounds[0];
	gridStep[2] = lightGridBounds[0] * lightGridBounds[1];

	int gridPointIndex = gridCoord[0] * gridStep[0] + gridCoord[1] * gridStep[1] + gridCoord[2] * gridStep[2];

	return gridPointIndex;
}

void LightGrid::ProbeIndexToGridCoord( const int probeIndex, int gridCoord[3] )
{
#if 1
	// slow brute force method only for debugging
	int             gridStep[3];

	gridStep[0] = 1;
	gridStep[1] = lightGridBounds[0];
	gridStep[2] = lightGridBounds[0] * lightGridBounds[1];

	gridCoord[0] = 0;
	gridCoord[1] = 0;
	gridCoord[2] = 0;

	int p = 0;
	for( int i = 0; i < lightGridBounds[0]; i += 1 )
	{
		for( int j = 0; j < lightGridBounds[1]; j += 1 )
		{
			for( int k = 0; k < lightGridBounds[2]; k += 1 )
			{
				if( probeIndex == p )
				{
					gridCoord[0] = i;
					gridCoord[1] = j;
					gridCoord[2] = k;

					return;
				}

				p++;
			}
		}
	}
#else

	gridPoints

	GetBaseGridCoord()
#endif
}

idVec3 LightGrid::GetGridCoordDebugColor( int gridCoord[3] )
{
	idVec3 color( colorGold.x, colorGold.y, colorGold.z );

#if 0
	color.x = float( gridCoord[0] & 1 );
	color.y = float( gridCoord[1] & 1 );
	color.z = float( gridCoord[2] & 1 );

	//color *= ( 1.0f / Max( color.x + color.y + color.z, 0.01f ) );
	//color = color * 0.6f + idVec3( 0.2f );

#else
	int             gridStep[3];

	gridStep[0] = 1;
	gridStep[1] = lightGridBounds[0];
	gridStep[2] = lightGridBounds[0] * lightGridBounds[1];

	int gridPointIndex = gridCoord[0] * gridStep[0] + gridCoord[1] * gridStep[1] + gridCoord[2] * gridStep[2];

	const int numColors = 7;
	static idVec4 colors[numColors] = { colorBlack, colorBlue, colorCyan, colorGreen, colorYellow, colorRed, colorWhite };

	color.x = colors[ gridPointIndex % numColors ].x;
	color.y = colors[ gridPointIndex % numColors ].y;
	color.z = colors[ gridPointIndex % numColors ].z;
#endif

	return color;
}

idVec3 LightGrid::GetProbeIndexDebugColor( const int probeIndex )
{
	idVec3 color( colorGold.x, colorGold.y, colorGold.z );

	int gridCoord[3];
	ProbeIndexToGridCoord( probeIndex, gridCoord );

	return GetGridCoordDebugColor( gridCoord );
}

int LightGrid::CountValidGridPoints() const
{
	int validCount = 0;

	for( int i = 0; i < lightGridPoints.Num(); i += 1 )
	{
		if( lightGridPoints[i].valid > 0 )
		{
			validCount++;
		}
	}

	return validCount;
}

// ---- TRACK J ( WP-J28 ) ----
// the rest of a bake switch after its name must be a number; anything else is refused with a warning
static bool R_BakeSwitchNumber( const idStr& rest, const char* name )
{
	int dots = 0;
	bool hasDigit = false;
	for( int k = 0; k < rest.Length(); k++ )
	{
		if( idStr::CharIsNumeric( rest[k] ) )
		{
			hasDigit = true;
		}
		else if( rest[k] == '.' && dots == 0 )
		{
			dots++;
		}
		else
		{
			hasDigit = false;
			break;
		}
	}
	if( hasDigit )
	{
		return true;
	}
	idLib::Warning( "bakeLightGrids: '%s%s' is not %s<number>; the switch is ignored", name, rest.c_str(), name );
	return false;
}
// ---- END TRACK J ----

// ---- TRACK J ( WP-J7 ) ----
static bool R_FindValidLightGridOrigin( const idRenderWorld* world, const idVec3& baseOrigin, int wantArea, idVec3& outOrigin )
{
	const int baseArea = world->PointInArea( baseOrigin );
	if( ( wantArea >= 0 ) ? ( baseArea == wantArea ) : ( baseArea != -1 ) )
	{
		outOrigin = baseOrigin;
		return true;
	}

	// RB: do what q3map1 did - try to nudge the origin around to find a valid point
	for( int step = 9; step <= 18; step += 9 )
	{
		for( int c = 0; c < 8; c++ )
		{
			idVec3 origin = baseOrigin;
			origin[0] += ( c & 1 ) ? step : -step;
			origin[1] += ( c & 2 ) ? step : -step;
			origin[2] += ( c & 4 ) ? step : -step;

			const int testArea = world->PointInArea( origin );
			if( ( wantArea >= 0 ) ? ( testArea == wantArea ) : ( testArea != -1 ) )
			{
				outOrigin = origin;
				return true;
			}
		}
	}

	outOrigin = baseOrigin;
	return false;
}

void LightGrid::CalculateLightGridPointPositions( const idRenderWorld* world, int area, bool printToConsole )
{
	const int gridStep[3] =
	{
		1,
		lightGridBounds[0],
		lightGridBounds[0] * lightGridBounds[1]
	};
	const int numPoints = lightGridPoints.Num();
	idTempArray<byte> ownValid( numPoints );
	ownValid.Zero();

	int ownCount = 0;
	int fallbackCount = 0;
	int droppedCount = 0;
	int movedCount = 0;

	// Pass 1: own-area placement (and count own points whose capture origin moved vs the old any-area rule).
	for( int i = 0; i < lightGridBounds[0]; i++ )
	{
		for( int j = 0; j < lightGridBounds[1]; j++ )
		{
			for( int k = 0; k < lightGridBounds[2]; k++ )
			{
				const int idx = i * gridStep[0] + j * gridStep[1] + k * gridStep[2];
				lightGridPoint_t* gridPoint = &lightGridPoints[idx];
				const idVec3 baseOrigin = lightGridOrigin + idVec3( i * lightGridSize[0], j * lightGridSize[1], k * lightGridSize[2] );

				idVec3 ownOrigin;
				if( R_FindValidLightGridOrigin( world, baseOrigin, area, ownOrigin ) )
				{
					ownValid[idx] = 1;
					gridPoint->valid = true;
					gridPoint->origin = ownOrigin;
					ownCount++;

					// the any-area search only feeds the console report's moved count, so it runs only with that report
					if( printToConsole )
					{
						idVec3 oldOrigin;
						if( R_FindValidLightGridOrigin( world, baseOrigin, -1, oldOrigin ) && ownOrigin != oldOrigin )
						{
							movedCount++;
						}
					}
				}
				else
				{
					ownValid[idx] = 0;
					gridPoint->valid = false;
					gridPoint->origin = baseOrigin;
				}
			}
		}
	}

	// Pass 2: order-independent 26-neighbour fallback (reads only immutable Pass-1 ownValid[]).
	for( int i = 0; i < lightGridBounds[0]; i++ )
	{
		for( int j = 0; j < lightGridBounds[1]; j++ )
		{
			for( int k = 0; k < lightGridBounds[2]; k++ )
			{
				const int idx = i * gridStep[0] + j * gridStep[1] + k * gridStep[2];
				if( ownValid[idx] )
				{
					continue;
				}

				bool hasOwnNeighbour = false;
				for( int di = -1; di <= 1 && !hasOwnNeighbour; di++ )
				{
					const int ni = i + di;
					if( ni < 0 || ni >= lightGridBounds[0] )
					{
						continue;
					}
					for( int dj = -1; dj <= 1 && !hasOwnNeighbour; dj++ )
					{
						const int nj = j + dj;
						if( nj < 0 || nj >= lightGridBounds[1] )
						{
							continue;
						}
						for( int dk = -1; dk <= 1; dk++ )
						{
							if( di == 0 && dj == 0 && dk == 0 )
							{
								continue;
							}
							const int nk = k + dk;
							if( nk < 0 || nk >= lightGridBounds[2] )
							{
								continue;
							}
							if( ownValid[ni * gridStep[0] + nj * gridStep[1] + nk * gridStep[2]] )
							{
								hasOwnNeighbour = true;
								break;
							}
						}
					}
				}

				lightGridPoint_t* gridPoint = &lightGridPoints[idx];
				if( !hasOwnNeighbour )
				{
					idVec3 fbOrigin;
					if( R_FindValidLightGridOrigin( world, gridPoint->origin, -1, fbOrigin ) )
					{
						gridPoint->valid = true;
						gridPoint->origin = fbOrigin;
						fallbackCount++;
						continue;
					}
				}

				droppedCount++;
			}
		}
	}

	// Pass 3: the readers interpolate a cell's eight corners, so a cell part of which lies in this area but whose corners
	// all failed ( a part of the area thinner than the nudges reach, beside another area, where every outside corner has an
	// own-area neighbour ) would read no probe and go black. Its dropped corners take today's any-area rule. The test
	// reads a copy of the validity after pass 2, so the order of the cells does not matter; a corner shared by two such
	// cells gets the same origin from either.
	int restoredCells = 0;
	{
		idTempArray<byte> validAfter2( numPoints );
		for( int p = 0; p < numPoints; p++ )
		{
			validAfter2[p] = lightGridPoints[p].valid ? 1 : 0;
		}

		// the cells as the readers take them ( forward.ps.hlsl, ambient_lightgrid_IBL.ps.hlsl ): on each axis cell c reads
		// corners c and c + 1; the half cell before the first plane ( c = -1, the shader clamps v to 0 ) reads corner 0 alone,
		// and the half cell past the last plane ( c = bounds - 1 ) the last plane alone. A cell is tested at its centre and
		// at the eight centres of its octants, so a thin part of the area that misses the centre is still found
		for( int i = -1; i < lightGridBounds[0]; i++ )
		{
			for( int j = -1; j < lightGridBounds[1]; j++ )
			{
				for( int k = -1; k < lightGridBounds[2]; k++ )
				{
					const int cell[3] = { i, j, k };
					int lo[3], hi[3];
					for( int a = 0; a < 3; a++ )
					{
						lo[a] = Max( 0, cell[a] );
						hi[a] = Min( lightGridBounds[a] - 1, cell[a] + 1 );
					}

					bool anyValid = false;
					for( int c = 0; c < 8 && !anyValid; c++ )
					{
						const int ci = ( c & 1 ) ? hi[0] : lo[0];
						const int cj = ( c & 2 ) ? hi[1] : lo[1];
						const int ck = ( c & 4 ) ? hi[2] : lo[2];
						anyValid = validAfter2[ci * gridStep[0] + cj * gridStep[1] + ck * gridStep[2]] != 0;
					}
					if( anyValid )
					{
						continue;
					}

					const idVec3 cellMin = lightGridOrigin + idVec3( i * lightGridSize[0], j * lightGridSize[1], k * lightGridSize[2] );
					bool inArea = false;
					for( int s = 0; s < 9 && !inArea; s++ )
					{
						// s 0 is the centre, 1..8 the centres of the octants
						idVec3 f( 0.5f, 0.5f, 0.5f );
						if( s > 0 )
						{
							f.Set( ( ( s - 1 ) & 1 ) ? 0.75f : 0.25f, ( ( s - 1 ) & 2 ) ? 0.75f : 0.25f, ( ( s - 1 ) & 4 ) ? 0.75f : 0.25f );
						}
						const idVec3 p = cellMin + idVec3( f.x * lightGridSize[0], f.y * lightGridSize[1], f.z * lightGridSize[2] );
						inArea = ( world->PointInArea( p ) == area );
					}
					if( !inArea )
					{
						continue;
					}

					bool revived = false;
					for( int c = 0; c < 8; c++ )
					{
						const int ci = ( c & 1 ) ? hi[0] : lo[0];
						const int cj = ( c & 2 ) ? hi[1] : lo[1];
						const int ck = ( c & 4 ) ? hi[2] : lo[2];
						lightGridPoint_t* gridPoint = &lightGridPoints[ci * gridStep[0] + cj * gridStep[1] + ck * gridStep[2]];
						if( gridPoint->valid )
						{
							continue;	// restored by a cell before this one, or a corner repeated where a bound is 1
						}
						const idVec3 baseOrigin = lightGridOrigin + idVec3( ci * lightGridSize[0], cj * lightGridSize[1], ck * lightGridSize[2] );
						idVec3 fbOrigin;
						if( R_FindValidLightGridOrigin( world, baseOrigin, -1, fbOrigin ) )
						{
							gridPoint->valid = true;
							gridPoint->origin = fbOrigin;
							fallbackCount++;
							droppedCount--;
							revived = true;
						}
					}
					if( revived )
					{
						restoredCells++;	// cells whose corners are all in solid stay dark, as they were before WP-J7
					}
				}
			}
		}
	}

	if( printToConsole )
	{
		const int validCount = ownCount + fallbackCount;
		idLib::Printf( "area %i: %i of %i grid points valid (own %i, fallback %i, dropped %i, moved %i, cells restored %i)\n",
					   area, validCount, numPoints, ownCount, fallbackCount, droppedCount, movedCount, restoredCells );
	}
}
// ---- END TRACK J ----

void idRenderWorldLocal::SetupLightGrid()
{
	idLib::Printf( "----- SetupLightGrid -----\n" );
	R_LightSetsFree( this );		// TRACK J ( WP-J29 ): the file read below brings the map's sets, if it has any

	idStrStatic< MAX_OSPATH > baseName = mapName;
	baseName.StripFileExtension();

	idStr filename;
	filename.Format( "%s.lightgrid", baseName.c_str() );
	bool loaded = LoadLightGridFile( filename );
	if( loaded )
	{
		LoadLightGridImages();
		R_LightSetsLoadTerms( this );		// TRACK J ( WP-J29 )
	}
	else
	{
		int totalGridPoints = 0;

		for( int i = 0; i < numPortalAreas; i++ )
		{
			portalArea_t* area = &portalAreas[i];

			area->lightGrid.SetupLightGrid( area->globalBounds, mapName, this, defaultLightGridSize, i, numPortalAreas, -1, true );

			totalGridPoints += area->lightGrid.CountValidGridPoints();
		}

		idLib::Printf( "----------------------------------\n" );
		idLib::Printf( "Total valid light grid points %i\n", totalGridPoints );
	}
	int64 totalAtlasBytes = 0;
	int totalPoints = 0;
	for( int i = 0; i < numPortalAreas; i++ )
	{
		const LightGrid& grid = portalAreas[i].lightGrid;
		totalPoints += grid.lightGridPoints.Num();
		totalAtlasBytes += ( int64 )grid.lightGridBounds[0] * grid.lightGridBounds[1] * grid.lightGridBounds[2] * grid.imageSingleProbeSize * grid.imageSingleProbeSize;
	}
	idLib::Printf( "light grid: %i areas, %i points, %" PRIuSIZE " KB\n", numPortalAreas, totalPoints, ( size_t )( totalAtlasBytes >> 10 ) );
	if( r_lightGridBudgetMB.GetInteger() > 0 && totalAtlasBytes > ( int64 )r_lightGridBudgetMB.GetInteger() * 1024 * 1024 )
	{
		common->Warning( "light grid map atlas budget exceeds %i MB", r_lightGridBudgetMB.GetInteger() );
	}
}

void idRenderWorldLocal::LoadLightGridImages( bool forceReload )
{
	idScopedLoadSpan gridSpan( SPAN_LIGHTGRID_IMAGES );
	idLib::Printf( "----- LoadLightGridImages -----\n" );

	idStrStatic< MAX_OSPATH > baseName = mapName;
	baseName.StripFileExtension();

	idStr filename;

	nvrhi::CommandListHandle commandList = deviceManager->GetDevice()->createCommandList();
	commandList->open();

	// try to load existing lightgrid image data
	for( int i = 0; i < numPortalAreas; i++ )
	{
		portalArea_t* area = &portalAreas[i];

		//puncho - light-grid hints (P2 review): no texture this wide can be created; the area renders without its
		// grid until rebaked ( the loaders warned )
		if( LightGridAtlasTooLarge( area->lightGrid.lightGridBounds, area->lightGrid.imageSingleProbeSize ) )
		{
			area->lightGrid.irradianceImage = NULL;
			continue;
		}

		// ---- TRACK J ( WP-J28 ) ----
		// whether ImageFromFile made the image this call ( see the reload below )
		bool fromFile = false;
		// ---- END TRACK J ----
		if( !area->lightGrid.irradianceImage )
		{
			filename.Format( "env/%s/area%i_lightgrid_amb", baseName.c_str(), i );
			area->lightGrid.irradianceImage = globalImages->ImageFromFile( filename, TF_LINEAR, TR_CLAMP, TD_HDR_LIGHTPROBE, CF_2D );
			// ---- TRACK J ( WP-J28 ) ----
			fromFile = true;
			// ---- END TRACK J ----
		}
		else
		{
			area->lightGrid.irradianceImage->Reload( true, commandList );
			// ---- TRACK J ( WP-J28 ) ----
			lightGridImagesReloaded = true;
			// ---- END TRACK J ----
		}
		// ---- TRACK J ( WP-J28 ) ----
		// the bake has just written this area's file: ImageFromFile may have returned an older atlas of the same name
		// still loaded ( which would never be read again ), so reload it from the file too, and the deferred upload
		// below takes it
		if( forceReload && area->lightGrid.irradianceImage != NULL && fromFile )
		{
			area->lightGrid.irradianceImage->Reload( true, commandList );
			lightGridImagesReloaded = true;
		}
		// ---- END TRACK J ----
	}

	globalImages->LoadDeferredImages( commandList );

	commandList->close();
	deviceManager->GetDevice()->executeCommandList( commandList );
}

/*
===============================================================================

Reading / Writing of light grids files

===============================================================================
*/

void idRenderWorldLocal::WriteLightGridsToFile( const char* filename )
{
	idFile* fp;
	idStr name;

	name = filename;
	name.SetFileExtension( LGRID_FILE_EXT );

	common->Printf( "writing %s\n", name.c_str() );
	fp = fileSystem->OpenFileWrite( name, "fs_basepath" );
	lightGridWriteOk = fp != NULL;		// TRACK J ( WP-J29 )
	if( !fp )
	{
		common->Warning( "idCollisionModelManagerLocal::WriteCollisionModelsToFile: Error opening file %s\n", name.c_str() );
		return;
	}

	// write file id and version
	fp->WriteFloatString( "%s \"%i\"\n\n", LGRID_FILEID, R_LightSetsWorldHasSets( this ) ? LGRID_VERSION_SETS_MEMBERS : BLGRID_VERSION );	// TRACK J ( WP-J29 )

	// Bind the layout to the area order and bounds used by SetupLightGrid.
	fp->WriteFloatString( "mapcrc 0x%08x\n\n", LightGridMapCRC( numPortalAreas, portalAreas ) );

	for( int i = 0; i < numPortalAreas; i++ )
	{
		portalArea_t* area = &portalAreas[i];

		WriteLightGrid( fp, area->lightGrid );
	}
	R_LightSetsWriteBlock( fp, this );		// TRACK J ( WP-J29 ): none without sets
	lightGridWriteOk = fp->FlushChecked();		// TRACK J ( WP-J29, Carbon's review of the fixes 8 ): drained, no write error

	fileSystem->CloseFile( fp );

	// ---- TRACK J ( WP-J29, review 4 ): the binary cache of the file before goes with it ( its time stamp is the only check
	// the load makes, a second's resolution ) ----
	idStrStatic< MAX_OSPATH > generatedFileName = name.c_str();
	generatedFileName.Insert( "generated/", 0 );
	generatedFileName.SetFileExtension( LGRID_BINARYFILE_EXT );
	fileSystem->RemoveFile( generatedFileName.c_str() );
	// ---- END TRACK J ----
}

void idRenderWorldLocal::WriteLightGrid( idFile* fp, const LightGrid& lightGrid )
{
	fp->WriteFloatString( "lightGridPoints { /* area = */ %i /* numLightGridPoints = */ %i /* imageSingleProbeSize = */ %i /* imageBorderSize = */ %i \n", lightGrid.area, lightGrid.lightGridPoints.Num(), lightGrid.imageSingleProbeSize, lightGrid.imageBorderSize );

	fp->WriteFloatString( "/* gridMins */ " );
	fp->WriteFloatString( "\t ( %f %f %f )\n", lightGrid.lightGridOrigin[0], lightGrid.lightGridOrigin[1], lightGrid.lightGridOrigin[2] );

	fp->WriteFloatString( "/* gridSize */ " );
	fp->WriteFloatString( "\t ( %f %f %f )\n", lightGrid.lightGridSize[0], lightGrid.lightGridSize[1], lightGrid.lightGridSize[2] );

	fp->WriteFloatString( "/* gridBounds */ " );
	fp->WriteFloatString( "%i %i %i\n\n", lightGrid.lightGridBounds[0], lightGrid.lightGridBounds[1], lightGrid.lightGridBounds[2] );

	for( int i = 0 ; i < lightGrid.lightGridPoints.Num() ; i++ )
	{
		const lightGridPoint_t* gridPoint = &lightGrid.lightGridPoints[i];

		//fp->WriteFloatString( "/* lgp %i */ %d ( %f %f %f )", i, ( int )gridPoint->valid, gridPoint->origin[0], gridPoint->origin[1], gridPoint->origin[2] );
		fp->WriteFloatString( " %d ( %f %f %f )", ( int )gridPoint->valid, gridPoint->origin[0], gridPoint->origin[1], gridPoint->origin[2] );

#if STORE_LIGHTGRID_SHDATA
		// spherical harmonic
		fp->WriteFloatString( "( " );

		for( int j = 0; j < shSize( 3 ); j++ )
		{
			fp->WriteFloatString( "%f %f %f ", gridPoint->shRadiance[j][0], gridPoint->shRadiance[j][1], gridPoint->shRadiance[j][2] );
		}

		fp->WriteFloatString( ")\n" );
#endif
	}

	fp->WriteFloatString( "}\n\n" );
}


bool idRenderWorldLocal::LoadLightGridFile( const char* name )
{
	idScopedLoadSpan gridSpan( SPAN_LIGHTGRID_FILE );
	idToken token;
	idLexer* src;
	const unsigned int mapCRC = LightGridMapCRC( numPortalAreas, portalAreas );
	auto clearLoadedLightGrids = [&]()
	{
		R_LightSetsFree( this );
		for( int a = 0; a < numPortalAreas; a++ )
		{
			portalAreas[a].lightGrid.lightGridPoints.Clear();
		}
	};

	// load it
	idStrStatic< MAX_OSPATH > fileName = name;

	// check for generated file
	idStrStatic< MAX_OSPATH > generatedFileName = fileName;
	generatedFileName.Insert( "generated/", 0 );
	generatedFileName.SetFileExtension( LGRID_BINARYFILE_EXT );

	// if we are reloading the same map, check the timestamp
	// and try to skip all the work
	ID_TIME_T sourceTimeStamp = fileSystem->GetTimestamp( fileName );

	// see if we have a generated version of this
	bool loaded = false;

#if 1
	idFileLocal file( fileSystem->OpenFileReadMemory( generatedFileName ) );
	if( file != NULL )
	{
		int numEntries = 0;
		int magic = 0;
		ID_TIME_T storedTimeStamp;
		file->ReadBig( magic );
		file->ReadBig( storedTimeStamp );
		file->ReadBig( numEntries );
		unsigned int storedCRC = 0;
		if( magic == BLGRID_MAGIC )
		{
			file->ReadBig( storedCRC );
		}
		const int oldMagic = ( 'P' << 24 ) | ( 'R' << 16 ) | ( 'O' << 8 ) | 4;
		if( magic == BLGRID_MAGIC_SETS || magic == BLGRID_MAGIC_SETS_MEMBERS )		// TRACK J ( WP-J29 ): read as a version-5 cache, with its lightSets entry
		{
			file->ReadBig( storedCRC );
		}
		const bool stale = ( magic == BLGRID_MAGIC || magic == BLGRID_MAGIC_SETS || magic == BLGRID_MAGIC_SETS_MEMBERS ) && r_bakeStaleGuard.GetBool() && storedCRC != mapCRC;
		if( stale )
		{
			common->Warning( "%s is out of date for this map; rebake", generatedFileName.c_str() );
		}
		if( !stale && ( magic == BLGRID_MAGIC || magic == BLGRID_MAGIC_SETS || magic == BLGRID_MAGIC_SETS_MEMBERS || magic == oldMagic ) && ( sourceTimeStamp == storedTimeStamp || sourceTimeStamp == 0 ) && ( numEntries > 0 ) )
		{
			loaded = true;
			if( magic == oldMagic )
			{
				common->Warning( "%s has no map CRC", generatedFileName.c_str() );
			}

			for( int i = 0; i < numEntries; i++ )
			{
				idStrStatic< MAX_OSPATH > type;
				file->ReadString( type );
				type.ToLower();

				if( type == "lightgridpoints" )
				{
					if( !ReadBinaryLightGridPoints( file ) )
					{
						clearLoadedLightGrids();
						loaded = false;
						break;
					}
				}
				else if( type == "lightsets" && ( magic == BLGRID_MAGIC_SETS || magic == BLGRID_MAGIC_SETS_MEMBERS ) )		// TRACK J ( WP-J29 )
				{
					R_LightSetsReadBinary( file, this, magic == BLGRID_MAGIC_SETS_MEMBERS );
				}
				else
				{
					idLib::Error( "Binary proc file failed, unexpected type %s\n", type.c_str() );
				}
			}
		}
	}
#endif

	if( !loaded )
	{
		//puncho - concurrency package 5: as TC0's bproc timer; a cache hit never reads the cvar or the clock
		const bool loadPhaseTimes = dmap_phaseTimes.GetBool();
		const int loadPhaseStart = loadPhaseTimes ? Sys_Milliseconds() : 0;

		fileName.SetFileExtension( LGRID_FILE_EXT );
		src = new( TAG_RENDER ) idLexer( fileName, LEXFL_NOSTRINGCONCAT | LEXFL_NODOLLARPRECOMPILE );
		if( !src->IsLoaded() )
		{
			delete src;
			return false;
		}

		bool parseOk = false;
		{
			int numEntries = 0;
			idFileLocal outputFile( fileSystem->OpenFileWrite( generatedFileName, "fs_basepath" ) );
			if( outputFile != NULL )
			{
				int magic = BLGRID_MAGIC;
				outputFile->WriteBig( magic );
				outputFile->WriteBig( sourceTimeStamp );
				outputFile->WriteBig( numEntries );
				outputFile->WriteBig( mapCRC );
			}

			do
			{
				if( !src->ExpectTokenString( LGRID_FILEID ) )
				{
					common->Warning( "%s is not an CM file.", fileName.c_str() );
					break;
				}

				int lightGridVersion = 0;
				if( !src->ReadToken( &token ) )
				{
					src->Error( "couldn't read expected integer" );
					break;
				}
				if( token.type == TT_PUNCTUATION && token == "-" )
				{
					src->ExpectTokenType( TT_NUMBER, TT_INTEGER, &token );
					lightGridVersion = -( ( signed int ) token.GetIntValue() );
				}
				else if( token.type != TT_NUMBER && token.subtype != TT_STRING && token.subtype != TT_NAME )
				{
					src->Error( "expected integer value or string, found '%s'", token.c_str() );
				}

				if( token.type == TT_NUMBER )
				{
					lightGridVersion = token.GetIntValue();
				}
				else if( token.type == TT_STRING || token.subtype == TT_NAME )
				{
					lightGridVersion = atoi( token );
				}

				if( lightGridVersion != LGRID_VERSION && lightGridVersion != 4 && lightGridVersion != 5 && lightGridVersion != LGRID_VERSION_SETS && lightGridVersion != LGRID_VERSION_SETS_MEMBERS )	// TRACK J ( WP-J29 ): 6, 7
				{
					common->Warning( "%s has version %i instead of %i", fileName.c_str(), lightGridVersion, LGRID_VERSION );
					break;
				}

				if( lightGridVersion == 5 || lightGridVersion == LGRID_VERSION_SETS || lightGridVersion == LGRID_VERSION_SETS_MEMBERS )	// TRACK J ( WP-J29 ): 6 and 7 too
				{
					if( !src->ExpectTokenString( "mapcrc" ) || !src->ExpectTokenType( TT_NUMBER, TT_INTEGER, &token ) )
					{
						break;
					}
					if( r_bakeStaleGuard.GetBool() && token.GetUnsignedLongValue() != mapCRC )
					{
						common->Warning( "%s is out of date for this map; rebake", fileName.c_str() );
						break;
					}
				}
				else
				{
					common->Warning( "%s has no map CRC", fileName.c_str() );
				}

				// parse the file
				parseOk = true;
				while( 1 )
				{
					if( !src->ReadToken( &token ) )
					{
						break;
					}

					if( token == "lightGridPoints" )
					{
						if( !ParseLightGridPoints( src, outputFile ) )
						{
							parseOk = false;
							break;
						}

						numEntries++;
						continue;
					}
					// ---- TRACK J ( WP-J29 ): a version-6 or 7 file's light sets ( 7 lists each set's lights: J29 review, Opus 1 ) ----
					if( token == "lightSets" && ( lightGridVersion == LGRID_VERSION_SETS || lightGridVersion == LGRID_VERSION_SETS_MEMBERS ) )
					{
						R_LightSetsParseBlock( src, outputFile, this, lightGridVersion == LGRID_VERSION_SETS_MEMBERS );
						numEntries++;
						continue;
					}
					// ---- END TRACK J ----

					src->Error( "idRenderWorldLocal::LoadLightGridFile: bad token \"%s\"", token.c_str() );
				}

				if( parseOk && outputFile != NULL )
				{
					outputFile->Seek( 0, FS_SEEK_SET );

					int magic = R_LightSetsWorldHasSets( this ) ? BLGRID_MAGIC_SETS_MEMBERS : BLGRID_MAGIC;		// TRACK J ( WP-J29 ): the cache holds the members either way
					outputFile->WriteBig( magic );
					outputFile->WriteBig( sourceTimeStamp );
					outputFile->WriteBig( numEntries );
					outputFile->WriteBig( mapCRC );
				}
			}
			while( false );
		}

		delete src;

		if( !parseOk )
		{
			clearLoadedLightGrids();
			fileSystem->RemoveFile( generatedFileName.c_str() );
			return false;
		}

		if( loadPhaseTimes )
		{
			common->Printf( "load phase blightgrid %i\n", Sys_Milliseconds() - loadPhaseStart );
		}
	}

	return true;
}

bool idRenderWorldLocal::ParseLightGridPoints( idLexer* src, idFile* fileOut )
{
	src->ExpectTokenString( "{" );

	int areaIndex = src->ParseInt();
	if( areaIndex < 0 || areaIndex >= NumAreas() )
	{
		common->Warning( "ParseLightGridPoints: stale lightgrid area index %i (map has %i areas); skipping lightgrid, rebake", areaIndex, NumAreas() );
		return false;
	}

	int numLightGridPoints = src->ParseInt();
	if( numLightGridPoints < 0 )
	{
		src->Error( "ParseLightGridPoints: bad numLightGridPoints" );
		return false;
	}

	int imageProbeSize = src->ParseInt();
	if( imageProbeSize < 8 )
	{
		src->Error( "ParseLightGridPoints: bad single image probe size %i", imageProbeSize );
		return false;
	}

	int imageBorderSize = src->ParseInt();
	if( imageBorderSize < 0 )
	{
		src->Error( "ParseLightGridPoints: bad probe border size %i", imageBorderSize );
		return false;
	}

	// ---- TRACK J ( WP-J6 ) ----
	if( imageProbeSize != LIGHTGRID_IRRADIANCE_SIZE || imageBorderSize != LIGHTGRID_IRRADIANCE_BORDER_SIZE )
	{
		common->Warning( "light grid area %i: tile %i border %i is not the layout this engine bakes and reads ( %i, %i ); its probes will be read wrong",
						 areaIndex, imageProbeSize, imageBorderSize, LIGHTGRID_IRRADIANCE_SIZE, LIGHTGRID_IRRADIANCE_BORDER_SIZE );
	}
	// ---- END TRACK J ----

	if( fileOut != NULL )
	{
		// write out the type so the binary reader knows what to instantiate
		fileOut->WriteString( "lightGridPoints" );
	}

	portalArea_t* area = &portalAreas[areaIndex];
	area->lightGrid.area = areaIndex;

	area->lightGrid.imageSingleProbeSize = imageProbeSize;
	area->lightGrid.imageBorderSize = imageBorderSize;

	// gridMins
	src->Parse1DMatrix( 3, area->lightGrid.lightGridOrigin.ToFloatPtr() );
	src->Parse1DMatrix( 3, area->lightGrid.lightGridSize.ToFloatPtr() );
	for( int i = 0; i < 3; i++ )
	{
		area->lightGrid.lightGridBounds[i] = src->ParseInt();
	}

	if( LightGridAtlasTooLarge( area->lightGrid.lightGridBounds, imageProbeSize ) )
	{
		common->Warning( "light grid area %i stored atlas exceeds edge %i; its image is skipped, rebake", areaIndex, MAX_LIGHTGRID_ATLAS_EDGE );
	}

	area->lightGrid.lightGridPoints.SetNum( numLightGridPoints );

	//common->DPrintf( "\narea %i (%i x %i x %i) = %i grid points \n", areaIndex, area->lightGrid.lightGridBounds[0], area->lightGrid.lightGridBounds[1], area->lightGrid.lightGridBounds[2], numLightGridPoints );
	//common->DPrintf( "area %i grid size (%i %i %i)\n", areaIndex, ( int )area->lightGrid.lightGridSize[0], ( int )area->lightGrid.lightGridSize[1], ( int )area->lightGrid.lightGridSize[2] );
	//common->DPrintf( "area %i grid bounds (%i %i %i)\n", areaIndex, ( int )area->lightGrid.lightGridBounds[0], ( int )area->lightGrid.lightGridBounds[1], ( int )area->lightGrid.lightGridBounds[2] );
	//idLib::Printf( "area %i %9u x %" PRIuSIZE " = lightGridSize = (%.2fMB)\n", areaIndex, numLightGridPoints, sizeof( lightGridPoint_t ), ( float )( area->lightGrid.lightGridPoints.MemoryUsed() ) / ( 1024.0f * 1024.0f ) );
	//common->DPrintf( "area %i probe size (%i %i)\n", areaIndex, imageProbeSize, imageBorderSize );

	if( fileOut != NULL )
	{
		fileOut->WriteBig( areaIndex );
		fileOut->WriteBig( numLightGridPoints );
		fileOut->WriteBig( imageProbeSize );
		fileOut->WriteBig( imageBorderSize );
		fileOut->WriteBig( area->lightGrid.lightGridOrigin );
		fileOut->WriteBig( area->lightGrid.lightGridSize );
		fileOut->WriteBigArray( area->lightGrid.lightGridBounds, 3 );
	}

	for( int i = 0; i < numLightGridPoints; i++ )
	{
		lightGridPoint_t* gridPoint = &area->lightGrid.lightGridPoints[i];

		gridPoint->valid = src->ParseInt();

		src->Parse1DMatrix( 3, gridPoint->origin.ToFloatPtr() );
#if STORE_LIGHTGRID_SHDATA
		src->Parse1DMatrix( shSize( 4 ) * 3, gridPoint->shRadiance[0].ToFloatPtr() );
#endif

		if( fileOut != NULL )
		{
			fileOut->WriteBig( gridPoint->valid );
			fileOut->WriteBig( gridPoint->origin );

#if STORE_LIGHTGRID_SHDATA
			fileOut->WriteBigArray( gridPoint->shRadiance[0].ToFloatPtr(), shSize( 4 ) * 3 );
#endif
		}
	}

	src->ExpectTokenString( "}" );
	return true;
}

bool idRenderWorldLocal::ReadBinaryLightGridPoints( idFile* file )
{
	int areaIndex;
	file->ReadBig( areaIndex );

	if( areaIndex < 0 || areaIndex >= NumAreas() )
	{
		common->Warning( "ReadBinaryLightGridPoints: stale lightgrid area index %i (map has %i areas); skipping cache, rebake", areaIndex, NumAreas() );
		return false;
	}

	int numLightGridPoints = 0;
	file->ReadBig( numLightGridPoints );
	if( numLightGridPoints < 0 )
	{
		idLib::Error( "ReadBinaryLightGridPoints: bad numLightGridPoints" );
		return false;
	}

	int imageProbeSize = 0;
	file->ReadBig( imageProbeSize );
	// ---- TRACK J ( WP-J6 ) ----
	// the same floor the text parser gives: a tile this small has no room for its border ( see R_LightGridTileParms )
	if( imageProbeSize < 8 )
	{
		idLib::Error( "ReadBinaryLightGridPoints: bad single image probe size %i", imageProbeSize );
		return false;
	}
	// ---- END TRACK J ----

	int imageBorderSize = 0;
	file->ReadBig( imageBorderSize );
	if( imageBorderSize < 0 )
	{
		idLib::Error( "ReadBinaryLightGridPoints: bad imageBorderSize %i", imageBorderSize );
		return false;
	}

	// ---- TRACK J ( WP-J6 ) ----
	if( imageProbeSize != LIGHTGRID_IRRADIANCE_SIZE || imageBorderSize != LIGHTGRID_IRRADIANCE_BORDER_SIZE )
	{
		common->Warning( "light grid area %i: tile %i border %i is not the layout this engine bakes and reads ( %i, %i ); its probes will be read wrong",
						 areaIndex, imageProbeSize, imageBorderSize, LIGHTGRID_IRRADIANCE_SIZE, LIGHTGRID_IRRADIANCE_BORDER_SIZE );
	}
	// ---- END TRACK J ----

	portalArea_t* area = &portalAreas[areaIndex];
	area->lightGrid.area = areaIndex;

	area->lightGrid.imageSingleProbeSize = imageProbeSize;
	area->lightGrid.imageBorderSize = imageBorderSize;

	// gridMins
	file->ReadBig( area->lightGrid.lightGridOrigin );
	file->ReadBig( area->lightGrid.lightGridSize );
	file->ReadBigArray( area->lightGrid.lightGridBounds, 3 );
	if( LightGridAtlasTooLarge( area->lightGrid.lightGridBounds, imageProbeSize ) )
	{
		common->Warning( "light grid area %i stored atlas exceeds edge %i; its image is skipped, rebake", areaIndex, MAX_LIGHTGRID_ATLAS_EDGE );
	}


	area->lightGrid.lightGridPoints.SetNum( numLightGridPoints );

	//common->DPrintf( "\narea %i (%i x %i x %i) = %i grid points \n", areaIndex, area->lightGrid.lightGridBounds[0], area->lightGrid.lightGridBounds[1], area->lightGrid.lightGridBounds[2], numLightGridPoints );
	//common->DPrintf( "area %i grid size (%i %i %i)\n", areaIndex, ( int )area->lightGrid.lightGridSize[0], ( int )area->lightGrid.lightGridSize[1], ( int )area->lightGrid.lightGridSize[2] );
	//common->DPrintf( "area %i grid bounds (%i %i %i)\n", areaIndex, ( int )area->lightGrid.lightGridBounds[0], ( int )area->lightGrid.lightGridBounds[1], ( int )area->lightGrid.lightGridBounds[2] );
	//idLib::Printf( "area %i %9u x %" PRIuSIZE " = lightGridSize = (%.2fMB)\n", areaIndex, numLightGridPoints, sizeof( lightGridPoint_t ), ( float )( area->lightGrid.lightGridPoints.MemoryUsed() ) / ( 1024.0f * 1024.0f ) );
	//common->DPrintf( "area %i probe size (%i %i)\n", areaIndex, imageProbeSize, imageBorderSize );

	for( int i = 0; i < numLightGridPoints; i++ )
	{
		lightGridPoint_t* gridPoint = &area->lightGrid.lightGridPoints[i];

		file->ReadBig( gridPoint->valid );
		file->ReadBig( gridPoint->origin );

		//file->ReadBigArray( gridPoint->shRadiance[0].ToFloatPtr(), shSize( 3 ) * 3 );
	}
	return true;
}

/*
===============================================================================

Baking light grids files

===============================================================================
*/

static const char* envDirection[6] = { "_px", "_nx", "_py", "_ny", "_pz", "_nz" };

/// http://www.mpia-hd.mpg.de/~mathar/public/mathar20051002.pdf
/// http://www.rorydriscoll.com/2012/01/15/cubemap-texel-solid-angle/
static inline float AreaElement( float _x, float _y )
{
	return atan2f( _x * _y, sqrtf( _x * _x + _y * _y + 1.0f ) );
}

/// u and v should be center adressing and in [-1.0 + invSize.. 1.0 - invSize] range.
static inline float CubemapTexelSolidAngle( float u, float v, float _invFaceSize )
{
	// Specify texel area.
	const float x0 = u - _invFaceSize;
	const float x1 = u + _invFaceSize;
	const float y0 = v - _invFaceSize;
	const float y1 = v + _invFaceSize;

	// Compute solid angle of texel area.
	const float solidAngle = AreaElement( x1, y1 )
							 - AreaElement( x0, y1 )
							 - AreaElement( x1, y0 )
							 + AreaElement( x0, y0 )
							 ;

	return solidAngle;
}

static inline idVec3 MapXYSToDirection( uint64 x, uint64 y, uint64 s, uint64 width, uint64 height )
{
	float u = ( ( x + 0.5f ) / float( width ) ) * 2.0f - 1.0f;
	float v = ( ( y + 0.5f ) / float( height ) ) * 2.0f - 1.0f;
	v *= -1.0f;

	idVec3 dir( 0, 0, 0 );

	// +x, -x, +y, -y, +z, -z
	switch( s )
	{
		case 0:
			dir = idVec3( 1.0f, v, -u );
			break;
		case 1:
			dir = idVec3( -1.0f, v, u );
			break;
		case 2:
			dir = idVec3( u, 1.0f, -v );
			break;
		case 3:
			dir = idVec3( u, -1.0f, v );
			break;
		case 4:
			dir = idVec3( u, v, 1.0f );
			break;
		case 5:
			dir = idVec3( -u, v, -1.0f );
			break;
	}

	dir.Normalize();

	return dir;
}

/*
==================
R_BuildLightGridShTable

//puncho - concurrency TB1c: the shared table of CalculateLightGridPointJob, built once a bake on its thread. The
same loops, the same functions and the same expressions as the job's own loop, in its order, stopping where the job
reads radiance; R_CubeMapTexelHDR16F is the texel choice of R_SampleCubeMapHDR16F, and u and v are its texel
coordinates as the sampler returns them. Invalid samples ( a NaN basis value ) are left out, as the job skips them.
The caller allocates the table ( LIGHTGRID_SH_TABLE_SAMPLES entries ) and records it in the bake context first ( RB3-01 );
this fills it and returns how many entries it used.
==================
*/
static const int LIGHTGRID_SH_TABLE_SAMPLES = 6 * ENVPROBE_CAPTURE_SIZE * ENVPROBE_CAPTURE_SIZE;

// ---- TRACK J ( WP-J33 ) ----
// the face sizes a light-grid table can be built for: a cosine bin is a block of faceSize / 32 texels a side, and the
// tables hold at most LIGHTGRID_SH_TABLE_SAMPLES entries
static bool R_LightGridFaceSizeValid( const int faceSize )
{
	return faceSize == 32 || faceSize == 64 || faceSize == 128 || faceSize == ENVPROBE_CAPTURE_SIZE;
}

// the offset from a texel's index to the point CubemapTexelSolidAngle takes as its centre. At ENVPROBE_CAPTURE_SIZE the
// capture bake's corner rule stays ( 0, today's bytes; its skew is 0.8 % on a corner bin ); a smaller ray face takes the
// true centre ( 0.5 ), where the corner rule would skew a 64-texel face's corner bin by 3.1 %
static float R_LightGridTexelCentre( const int faceSize )
{
	return ( faceSize == ENVPROBE_CAPTURE_SIZE ) ? 0.0f : 0.5f;
}
// ---- END TRACK J ----

static int R_BuildLightGridShTable( lightGridShSample_t* table, const int faceSize )	// TRACK J ( WP-J33 ): faceSize
{
	// ---- TRACK J ( WP-J33 ) ----
	if( !R_LightGridFaceSizeValid( faceSize ) )
	{
		assert( 0 );
		return 0;
	}
	const float centre = R_LightGridTexelCentre( faceSize );
	const float invDstSize = 1.0f / float( faceSize );
	const idVec2i sourceImageSize( faceSize, faceSize );
	// ---- END TRACK J ----

	int numSamples = 0;

	for( int side = 0; side < 6; side++ )
	{
		for( int x = 0; x < sourceImageSize.x; x++ )
		{
			for( int y = 0; y < sourceImageSize.y; y++ )
			{
				// convert UV coord to 3D direction
				idVec3 dir = MapXYSToDirection( x, y, side, sourceImageSize.x, sourceImageSize.y );

				int axis, texelX, texelY;
				R_CubeMapTexelHDR16F( dir, faceSize, axis, texelX, texelY );	// TRACK J ( WP-J33 )

				// R_SampleCubeMapHDR16F: u = x; v = y;
				float u, v;
				u = texelX + centre;	// TRACK J ( WP-J33 ): + 0 at ENVPROBE_CAPTURE_SIZE
				v = texelY + centre;

				// convert from [0 .. size-1] to [-1.0 + invSize .. 1.0 - invSize]
				const float uu = 2.0f * ( u * invDstSize ) - 1.0f;
				const float vv = 2.0f * ( v * invDstSize ) - 1.0f;

				float texelArea = CubemapTexelSolidAngle( uu, vv, invDstSize );

				const SphericalHarmonicsT<float, 4>& sh = shEvaluate<4>( dir );

				bool shValid = true;
				for( int i = 0; i < shSize( 4 ); i++ )
				{
					if( IsNAN( sh[i] ) )
					{
						shValid = false;
						break;
					}
				}

				if( shValid )
				{
					lightGridShSample_t& sample = table[numSamples++];
					sample.sh = sh;
					sample.texelArea = texelArea;
					sample.face = axis;
					sample.texel = ( texelY * faceSize + texelX ) * 3;	// TRACK J ( WP-J33 )
				}
			}
		}
	}

	return numSamples;
}

// ---- TRACK J ( WP-J7 ) ----
/*
==================
R_BuildLightGridCosineTable

The shared table of R_LightGridTileByCosineSum, built once a bake on its thread: the same enumeration of sides, x and
y as R_BuildLightGridShTable, the same MapXYSToDirection, R_CubeMapTexelHDR16F and CubemapTexelSolidAngle calls, but
no SH basis - a cosine weighted tile only needs each texel's direction, its face, its texel and its solid angle.
Every block of block x block texels of a face shares one bin, and a bin's direction is the area weighted mean of its
texels'. No sample is dropped for a NaN basis ( there is none ); only one whose direction or area is not finite is.
The caller allocates the table ( LIGHTGRID_SH_TABLE_SAMPLES entries ) and records it in the bake context first
( RB3-01 ); this fills it and returns how many entries it used.
==================
*/
static int R_BuildLightGridCosineTable( lightGridCosineTable_t* table, const int faceSize )	// TRACK J ( WP-J33 ): faceSize
{
	// ---- TRACK J ( WP-J33 ) ----
	if( !R_LightGridFaceSizeValid( faceSize ) )
	{
		assert( 0 );
		table->numSamples = 0;
		return 0;
	}
	const float centre = R_LightGridTexelCentre( faceSize );
	const float invDstSize = 1.0f / float( faceSize );
	const int block = faceSize / LIGHTGRID_COSINE_FACE_SIZE;
	// ---- END TRACK J ----
	idTempArray<idVec3> binDirSum( LIGHTGRID_COSINE_BINS );
	binDirSum.Zero();

	int numSamples = 0;
	for( int side = 0; side < 6; side++ )
	{
		for( int x = 0; x < faceSize; x++ )	// TRACK J ( WP-J33 ): faceSize, here and below
		{
			const int bx = x / block;
			for( int y = 0; y < faceSize; y++ )
			{
				const int by = y / block;
				const int bin = ( side * LIGHTGRID_COSINE_FACE_SIZE + by ) * LIGHTGRID_COSINE_FACE_SIZE + bx;
				const idVec3 dir = MapXYSToDirection( x, y, side, faceSize, faceSize );

				int axis, texelX, texelY;
				R_CubeMapTexelHDR16F( dir, faceSize, axis, texelX, texelY );

				// R_SampleCubeMapHDR16F: u = x; v = y;
				const float uu = 2.0f * ( ( float( texelX ) + centre ) * invDstSize ) - 1.0f;
				const float vv = 2.0f * ( ( float( texelY ) + centre ) * invDstSize ) - 1.0f;
				const float texelArea = CubemapTexelSolidAngle( uu, vv, invDstSize );

				if( IsNAN( dir ) || IsNAN( texelArea ) )
				{
					continue;
				}

				binDirSum[bin] += dir * texelArea;

				lightGridCosineSample_t& s = table->samples[numSamples++];
				s.texelArea = texelArea;
				s.face = axis;
				s.texel = ( texelY * faceSize + texelX ) * 3;
				s.bin = bin;
			}
		}
	}

	for( int b = 0; b < LIGHTGRID_COSINE_BINS; b++ )
	{
		table->binDirs[b] = binDirSum[b];
		if( table->binDirs[b].LengthSqr() > 0.0f )
		{
			table->binDirs[b].Normalize();
		}
		else
		{
			// there should be none: every bin holds a whole block of texels
			table->binDirs[b] = idVec3( 0.0f, 0.0f, 1.0f );
		}
	}

	assert( numSamples <= LIGHTGRID_SH_TABLE_SAMPLES );
	table->numSamples = numSamples;

	return numSamples;
}

/*
==================
R_LightGridTileByCosineSum

The tile the default bake writes: the irradiance integral straight off the six captured faces, cosine weighted, with
no L4 projection in between. Each bin holds the flux of its block of capture texels and one direction, so a texel of
the tile costs one dot product per bin instead of the 25 basis values and 25 coefficient multiplies of the harmonic
tile; a bin whose direction faces away is skipped, its cosine weight is 0. D5 ( r_lightGridDirGain, the last bounce
only ) darkens the side of a direction the light does not come from: the sum's own L1 dipole, evaluated per texel
and added where it is negative, before the clamp at 0. Every channel ends at or above LIGHTGRID_VALID_FLOOR, so no
texel of the atlas is a bare zero ( the reader's validity rule ).
==================
*/
static void R_LightGridTileByCosineSum( calcLightGridPointParms_t* parms, halfFloat_t* buffers[6] )
{
	idTempArray<idVec3> binFlux( LIGHTGRID_COSINE_BINS );
	idTempArray<idVec3> localBinDirs( parms->cosineTable == NULL ? LIGHTGRID_COSINE_BINS : 1 );
	binFlux.Zero();

	const idVec3* binDirs = NULL;
	// TRACK J ( WP-J33 ): a later ray bounce's faces are a change to bounce 0's ( the shortcut ): a negative change ( a
	// stage whose slope is negative ) is kept, as the capture's clamp acts on the sum ( Neon, part D review 2 )
	const float lowest = ( parms->bounce0 != NULL && parms->bounce0Mode == LIGHTGRID_BOUNCE0_ADD ) ? -idMath::INFINITUM : 0.0f;
	if( parms->cosineTable != NULL )
	{
		const float* halfToFloat = parms->halfToFloat;
		const lightGridCosineSample_t* samples = parms->cosineTable->samples;
		const int numSamples = parms->cosineTable->numSamples;
		for( int i = 0; i < numSamples; i++ )
		{
			const lightGridCosineSample_t& sample = samples[i];
			const halfFloat_t* texel = &buffers[sample.face][sample.texel];

			idVec3 radiance;
			if( halfToFloat != NULL )
			{
				radiance[0] = Max( lowest, halfToFloat[texel[0]] );
				radiance[1] = Max( lowest, halfToFloat[texel[1]] );
				radiance[2] = Max( lowest, halfToFloat[texel[2]] );
			}
			else
			{
				radiance[0] = Max( lowest, F16toF32( texel[0] ) );
				radiance[1] = Max( lowest, F16toF32( texel[1] ) );
				radiance[2] = Max( lowest, F16toF32( texel[2] ) );
			}
			binFlux[sample.bin] += radiance * sample.texelArea;
		}
		binDirs = parms->cosineTable->binDirs;
	}
	else	// bakeLightGrids -exactSh: the same sum, with no table under it
	{
		// TRACK J ( WP-J33 ): the corner rule below is the capture's; the ray bake must refuse -exactSh with a smaller face
		assert( parms->faceSize == ENVPROBE_CAPTURE_SIZE );
		const int faceSize = ENVPROBE_CAPTURE_SIZE;
		const float invDstSize = 1.0f / float( faceSize );
		const int block = faceSize / LIGHTGRID_COSINE_FACE_SIZE;
		localBinDirs.Zero();
		for( int side = 0; side < 6; side++ )
		{
			for( int x = 0; x < faceSize; x++ )
			{
				const int bx = x / block;
				for( int y = 0; y < faceSize; y++ )
				{
					const int by = y / block;
					const int bin = ( side * LIGHTGRID_COSINE_FACE_SIZE + by ) * LIGHTGRID_COSINE_FACE_SIZE + bx;
					const idVec3 dir = MapXYSToDirection( x, y, side, faceSize, faceSize );

					float u, v;
					idVec3 radiance;
					R_SampleCubeMapHDR16F( dir, faceSize, buffers, &radiance[0], u, v );

					radiance[0] = Max( lowest, radiance[0] );	// TRACK J ( WP-J33 ): lowest 0 but in a later ray bounce
					radiance[1] = Max( lowest, radiance[1] );
					radiance[2] = Max( lowest, radiance[2] );

					// convert from [0 .. size-1] to [-1.0 + invSize .. 1.0 - invSize]
					const float uu = 2.0f * ( u * invDstSize ) - 1.0f;
					const float vv = 2.0f * ( v * invDstSize ) - 1.0f;
					const float texelArea = CubemapTexelSolidAngle( uu, vv, invDstSize );

					binFlux[bin] += radiance * texelArea;
					localBinDirs[bin] += dir * texelArea;
				}
			}
		}
		for( int b = 0; b < LIGHTGRID_COSINE_BINS; b++ )
		{
			if( localBinDirs[b].LengthSqr() > 0.0f )
			{
				localBinDirs[b].Normalize();
			}
			else
			{
				localBinDirs[b] = idVec3( 0.0f, 0.0f, 1.0f );
			}
		}
		binDirs = localBinDirs.Ptr();
	}

	// D5: the sum's own L1 dipole per channel; E1( dir )_c = ( dipole[c] * dir ) / ( 2 * PI )
	const float dirGain = parms->dirGain;
	const bool applyDirGain = ( dirGain > 1.0f );
	// ---- TRACK J ( WP-J33 ) ----
	// the bounce-0 store ( ray bake only ): bounce 0 keeps this sum's tile and dipoles before D5 and the floor; a later
	// bounce adds them to its own, which equals a full re-trace because both parts are linear in the face radiance and
	// clamped at 0 per texel before the binning ( lanes/j/J33/NOTES.md B.3 item 3 )
	float* const bounce0 = ( parms->bounce0Mode != LIGHTGRID_BOUNCE0_NONE ) ? parms->bounce0 : NULL;
	const bool storeBounce0 = ( bounce0 != NULL && parms->bounce0Mode == LIGHTGRID_BOUNCE0_STORE );
	const bool addBounce0 = ( bounce0 != NULL && parms->bounce0Mode == LIGHTGRID_BOUNCE0_ADD );
	assert( bounce0 == NULL || storeBounce0 || addBounce0 );
	// only D5 reads the dipoles: bounce 0 stores them for the last bounce, which adds them to its own
	const bool needDipoles = applyDirGain || storeBounce0;
	// ---- END TRACK J ----
	idVec3 dipole[3] = { vec3_zero, vec3_zero, vec3_zero };
	if( needDipoles )	// TRACK J ( WP-J33 ): applyDirGain alone before
	{
		for( int b = 0; b < LIGHTGRID_COSINE_BINS; b++ )
		{
			const idVec3& f = binFlux[b];
			const idVec3& w = binDirs[b];
			dipole[0] += w * f.x;
			dipole[1] += w * f.y;
			dipole[2] += w * f.z;
		}
	}
	// ---- TRACK J ( WP-J33 ) ----
	if( storeBounce0 || ( addBounce0 && applyDirGain ) )
	{
		float* storedDipole = bounce0 + LIGHTGRID_BOUNCE0_TILE_FLOATS;
		for( int c = 0; c < 3; c++ )
		{
			if( storeBounce0 )
			{
				storedDipole[c * 3 + 0] = dipole[c].x;
				storedDipole[c * 3 + 1] = dipole[c].y;
				storedDipole[c * 3 + 2] = dipole[c].z;
			}
			else
			{
				dipole[c].x += storedDipole[c * 3 + 0];
				dipole[c].y += storedDipole[c * 3 + 1];
				dipole[c].z += storedDipole[c * 3 + 2];
			}
		}
	}
	// ---- END TRACK J ----

	const float invPi = 1.0f / idMath::PI;
	const float invTwoPi = 1.0f / ( 2.0f * idMath::PI );

	for( int x = 0; x < parms->outWidth; x++ )
	{
		for( int y = 0; y < parms->outHeight; y++ )
		{
			idVec2 octCoord = NormalizedOctCoord( x, y, parms->outWidth );

			// convert UV coord to 3D direction
			idVec3 dir;

			dir.FromOctahedral( octCoord );

			idVec3 irrad( 0.0f, 0.0f, 0.0f );
			for( int b = 0; b < LIGHTGRID_COSINE_BINS; b++ )
			{
				const float ndotl = dir * binDirs[b];
				if( ndotl > 0.0f )
				{
					irrad += binFlux[b] * ndotl;
				}
			}
			irrad *= invPi;

			// ---- TRACK J ( WP-J33 ) ----
			if( bounce0 != NULL )
			{
				const int t = ( y * parms->outWidth + x ) * 3;
				assert( t + 2 < LIGHTGRID_BOUNCE0_TILE_FLOATS );
				if( storeBounce0 )
				{
					bounce0[t + 0] = irrad.x;
					bounce0[t + 1] = irrad.y;
					bounce0[t + 2] = irrad.z;
				}
				else if( addBounce0 )
				{
					irrad.x += bounce0[t + 0];
					irrad.y += bounce0[t + 1];
					irrad.z += bounce0[t + 2];
				}
			}
			// ---- END TRACK J ----

			if( applyDirGain )
			{
				for( int c = 0; c < 3; c++ )
				{
					const float e1 = ( dipole[c] * dir ) * invTwoPi;
					if( e1 < 0.0f )
					{
						irrad[c] += ( dirGain - 1.0f ) * e1;
					}
				}
			}

			idVec3 outColor;
			outColor[0] = Max( LIGHTGRID_VALID_FLOOR, irrad.x );
			outColor[1] = Max( LIGHTGRID_VALID_FLOOR, irrad.y );
			outColor[2] = Max( LIGHTGRID_VALID_FLOOR, irrad.z );

			//outColor = dir * 0.5 + idVec3( 0.5f, 0.5f, 0.5f );

			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 0] = F32toF16( outColor[0] );
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 1] = F32toF16( outColor[1] );
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 2] = F32toF16( outColor[2] );
		}
	}
}
// ---- END TRACK J ----

void CalculateLightGridPointJob( calcLightGridPointParms_t* parms )
{
	halfFloat_t*		buffers[6];

	int	start = Sys_Milliseconds();

	for( int i = 0; i < 6; i++ )
	{
		buffers[ i ] = ( halfFloat_t* ) parms->radiance[ i ];
	}

	// ---- TRACK J ( WP-J7 ) ----
	// the owner's choice: by default the tile is the direct cosine sum of the six faces, and today's harmonic tile
	// is only there behind -harmonics. This early return is that else: it leaves the body below exactly where it
	// was, so both tiles stay easy to bake and compare
	if( !parms->useHarmonics )
	{
		R_LightGridTileByCosineSum( parms, buffers );

		parms->time = Sys_Milliseconds() - start;
		return;
	}
	// ---- END TRACK J ----

	// TRACK J ( WP-J33 ): only -exactSh's loop below reads these, and it is the capture's ( corner rule ): the ray bake must
	// refuse -exactSh with a smaller face; with the table, the table was built for parms->faceSize
	assert( parms->shTable != NULL || parms->faceSize == ENVPROBE_CAPTURE_SIZE );
	const int faceSize = ENVPROBE_CAPTURE_SIZE;
	const float invDstSize = 1.0f / float( faceSize );
	const idVec2i sourceImageSize( faceSize, faceSize );

	// build L4 Spherical Harmonics from source image
	SphericalHarmonicsT<idVec3, 4> shRadiance;

	for( int i = 0; i < shSize( 4 ); i++ )
	{
		shRadiance[i].Zero();
	}

	// build SH by iterating over all cubemap pixels

	//puncho start - concurrency TB1c: the bake's table holds, for each valid ( side, x, y ) of the loop below and in
	// its order, what that loop computes before it reads radiance; left per sample are the radiance read, through
	// the half table (TB1a), and today's accumulation
	if( parms->shTable != NULL )
	{
		const float* halfToFloat = parms->halfToFloat;

		for( int i = 0; i < parms->shTableNum; i++ )
		{
			const lightGridShSample_t& sample = parms->shTable[i];
			const halfFloat_t* texel = &buffers[ sample.face ][ sample.texel ];

			idVec3 radiance;
			if( halfToFloat != NULL )
			{
				radiance[0] = halfToFloat[ texel[0] ];
				radiance[1] = halfToFloat[ texel[1] ];
				radiance[2] = halfToFloat[ texel[2] ];
			}
			else
			{
				radiance[0] = F16toF32( texel[0] );
				radiance[1] = F16toF32( texel[1] );
				radiance[2] = F16toF32( texel[2] );
			}

			shAddWeighted( shRadiance, sample.sh, radiance * sample.texelArea );
		}
	}
	else	// bakeLightGrids -exactSh: today's loop, the one the table is built from
	//puncho end
	for( int side = 0; side < 6; side++ )
	{
		for( int x = 0; x < sourceImageSize.x; x++ )
		{
			for( int y = 0; y < sourceImageSize.y; y++ )
			{
				// convert UV coord to 3D direction
				idVec3 dir = MapXYSToDirection( x, y, side, sourceImageSize.x, sourceImageSize.y );

				float u, v;
				idVec3 radiance;
				R_SampleCubeMapHDR16F( dir, faceSize, buffers, &radiance[0], u, v );	// TRACK J ( WP-J33 ): faceSize

				//radiance = dir * 0.5 + idVec3( 0.5f, 0.5f, 0.5f );

				// convert from [0 .. size-1] to [-1.0 + invSize .. 1.0 - invSize]
				const float uu = 2.0f * ( u * invDstSize ) - 1.0f;
				const float vv = 2.0f * ( v * invDstSize ) - 1.0f;

				float texelArea = CubemapTexelSolidAngle( uu, vv, invDstSize );

				const SphericalHarmonicsT<float, 4>& sh = shEvaluate<4>( dir );

				bool shValid = true;
				for( int i = 0; i < shSize( 4 ); i++ )
				{
					if( IsNAN( sh[i] ) )
					{
						shValid = false;
						break;
					}
				}

				if( shValid )
				{
					shAddWeighted( shRadiance, sh, radiance * texelArea );
				}
			}
		}
	}

	// ---- TRACK J ( WP-J33 ) ----
	// the bounce-0 store with -harmonics: the 25 RGB coefficients, linear in the face radiance as the tile's sum is
	compile_time_assert( 25 * 3 <= LIGHTGRID_BOUNCE0_FLOATS );	// shSize( 4 ) = 25 RGB coefficients
	if( parms->bounce0 != NULL && parms->bounce0Mode != LIGHTGRID_BOUNCE0_NONE )
	{
		assert( parms->bounce0Mode == LIGHTGRID_BOUNCE0_STORE || parms->bounce0Mode == LIGHTGRID_BOUNCE0_ADD );
		for( int i = 0; i < shSize( 4 ); i++ )
		{
			float* stored = parms->bounce0 + i * 3;
			if( parms->bounce0Mode == LIGHTGRID_BOUNCE0_STORE )
			{
				stored[0] = shRadiance[i].x;
				stored[1] = shRadiance[i].y;
				stored[2] = shRadiance[i].z;
			}
			else
			{
				shRadiance[i].x += stored[0];
				shRadiance[i].y += stored[1];
				shRadiance[i].z += stored[2];
			}
		}
	}
	// ---- END TRACK J ----

#if STORE_LIGHTGRID_SHDATA
	for( int i = 0; i < shSize( 4 ); i++ )
	{
		parms->shRadiance[i] = shRadiance[i];
	}
#endif

	// reset image to black
	for( int x = 0; x < parms->outWidth; x++ )
	{
		for( int y = 0; y < parms->outHeight; y++ )
		{
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 0] = F32toF16( 0 );
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 1] = F32toF16( 0 );
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 2] = F32toF16( 0 );
		}
	}

	// ---- TRACK J ( WP-J7 ) ----
	// D5 ( r_lightGridDirGain, the last bounce only ): shRadiance with only its L1 band left, which is what the
	// one-sided darkening evaluates; every other coefficient is zero, zeroed the way shRadiance was above
	const float dirGain = parms->dirGain;
	const bool applyDirGain = ( dirGain > 1.0f );
	SphericalHarmonicsT<idVec3, 4> shL1Radiance;
	for( int i = 0; i < shSize( 4 ); i++ )
	{
		shL1Radiance[i].Zero();
	}
	shL1Radiance[1] = shRadiance[1];
	shL1Radiance[2] = shRadiance[2];
	shL1Radiance[3] = shRadiance[3];
	// ---- END TRACK J ----

	for( int x = 0; x < parms->outWidth; x++ )
	{
		for( int y = 0; y < parms->outHeight; y++ )
		{
			idVec2 octCoord = NormalizedOctCoord( x, y, parms->outWidth );

			// convert UV coord to 3D direction
			idVec3 dir;

			dir.FromOctahedral( octCoord );

			idVec3 outColor( 0, 0, 0 );

			// generate ambient colors by evaluating the L4 Spherical Harmonics
			SphericalHarmonicsT<float, 4> shDirection = shEvaluate<4>( dir );

			idVec3 sampleIrradianceSh = shEvaluateDiffuse<idVec3, 4>( shRadiance, dir ) / idMath::PI;

			// ---- TRACK J ( WP-J7 ) ----
			// D5: the same evaluation with only the L1 band kept, added where it is dark, before the clamp at 0
			if( applyDirGain )
			{
				const idVec3 e1 = shEvaluateDiffuse<idVec3, 4>( shL1Radiance, dir ) / idMath::PI;

				if( e1.x < 0.0f )
				{
					sampleIrradianceSh.x += ( dirGain - 1.0f ) * e1.x;
				}
				if( e1.y < 0.0f )
				{
					sampleIrradianceSh.y += ( dirGain - 1.0f ) * e1.y;
				}
				if( e1.z < 0.0f )
				{
					sampleIrradianceSh.z += ( dirGain - 1.0f ) * e1.z;
				}
			}
			// ---- END TRACK J ----

			// ---- TRACK J ( WP-J7 ) ----
			// the valid floor: no texel of the tile is a bare zero ( the reader's validity rule )
			outColor[0] = Max( LIGHTGRID_VALID_FLOOR, sampleIrradianceSh.x );
			outColor[1] = Max( LIGHTGRID_VALID_FLOOR, sampleIrradianceSh.y );
			outColor[2] = Max( LIGHTGRID_VALID_FLOOR, sampleIrradianceSh.z );
			// ---- END TRACK J ----

			//outColor = dir * 0.5 + idVec3( 0.5f, 0.5f, 0.5f );

			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 0] = F32toF16( outColor[0] );
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 1] = F32toF16( outColor[1] );
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 2] = F32toF16( outColor[2] );
		}
	}

	int	end = Sys_Milliseconds();

	parms->time = end - start;
}

REGISTER_PARALLEL_JOB( CalculateLightGridPointJob, "CalculateLightGridPointJob" );



/*
==================
R_PrepareLightGridJob, R_LightGridStreamSubmit, R_LightGridStreamRetire

//puncho - concurrency TB2: streaming. The capture fills a batch of LIGHTGRID_STREAM_BATCH probes, submits it on one
of two job lists and goes on capturing into the other while its jobs run; before a list takes a new batch, the bake
waits for it and frees that batch's six faces, so at most two batches of faces live at once. Everything else a job
made ( its outBuffer, the parms ) stays in tr.lightGridJobs until today's assembly after the area, which is unchanged,
so the atlas is filled in today's order from the same buffers. The faces are owned and freed by the bake's thread.
==================
*/
static const int LIGHTGRID_STREAM_BATCH = 32;		// probes a batch; 32 * 2,359,296 bytes of faces

struct lightGridStream_t
{
	idParallelJobList*		lists[2];
	int						first[2];		// the batch each list runs: [first, last) of tr.lightGridJobs; first -1: none
	int						last[2];
	int						current;		// the list the next batch is submitted on
	int						batchFirst;		// the first probe of tr.lightGridJobs not yet submitted
};

static void R_PrepareLightGridJob( calcLightGridPointParms_t* jobParms, const bakeContext_t* bake )
{
	jobParms->outWidth = LIGHTGRID_IRRADIANCE_SIZE;
	jobParms->outHeight = LIGHTGRID_IRRADIANCE_SIZE;
	jobParms->outBuffer = ( halfFloat_t* )R_StaticAlloc( idMath::Ceil( LIGHTGRID_IRRADIANCE_SIZE * LIGHTGRID_IRRADIANCE_SIZE * 3 * sizeof( halfFloat_t ) * 1.5f ), TAG_IMAGE );

	//puncho - concurrency TB1: the bake's tables, NULL where a switch asks for today's code
	jobParms->halfToFloat = bake->halfToFloat;
	jobParms->shTable = bake->shTable;
	jobParms->shTableNum = bake->shTableNum;
	// ---- TRACK J ( WP-J7 ) ----
	jobParms->cosineTable = bake->cosineTable;
	jobParms->dirGain = bake->activeDirGain;
	jobParms->useHarmonics = bake->useHarmonics;
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J33 ): the store pointer and mode are the ray bake's to set; a capture job keeps them NULL / NONE ----
	jobParms->faceSize = ( bake->lightGridFaceSize > 0 ) ? bake->lightGridFaceSize : ENVPROBE_CAPTURE_SIZE;
	// ---- END TRACK J ----
}

// waits for the batch on this list and frees its faces; the jobs read nothing else the bake's thread frees
static void R_LightGridStreamRetire( lightGridStream_t& stream, int list )
{
	if( stream.first[list] < 0 )
	{
		return;
	}

	stream.lists[list]->Wait();

	for( int j = stream.first[list]; j < stream.last[list]; j++ )
	{
		calcLightGridPointParms_t* job = tr.lightGridJobs[ j ];
		for( int i = 0; i < 6; i++ )
		{
			if( job->radiance[i] )
			{
				Mem_Free( job->radiance[i] );
				job->radiance[i] = NULL;
			}
		}
	}

	stream.first[list] = -1;
}

// submits the probes captured since the last batch, then retires the other list's batch before the capture refills it
static void R_LightGridStreamSubmit( lightGridStream_t& stream, const bakeContext_t* bake, int numThreads )
{
	const int last = tr.lightGridJobs.Num();
	if( last == stream.batchFirst )
	{
		return;
	}

	idParallelJobList* jobList = stream.lists[stream.current];
	for( int j = stream.batchFirst; j < last; j++ )
	{
		R_PrepareLightGridJob( tr.lightGridJobs[ j ], bake );
		jobList->AddJob( ( jobRun_t )CalculateLightGridPointJob, tr.lightGridJobs[ j ] );
	}
	jobList->Submit( NULL, numThreads );

	stream.first[stream.current] = stream.batchFirst;
	stream.last[stream.current] = last;
	stream.batchFirst = last;

	stream.current ^= 1;
	R_LightGridStreamRetire( stream, stream.current );
}

/*
==================
R_FreeLightGridJobs

//puncho - concurrency RA2-01: R_BakeEnd's release of every light-grid job a bake left in tr.lightGridJobs, after the
job lists are quiet: its faces, its outBuffer, its parms. The parms are zeroed when made, so a probe an error stopped
part way frees only what it has; entries the assembly already deleted are NULL. Empty after a bake that ended normally.
==================
*/
void R_FreeLightGridJobs()
{
	for( int j = 0; j < tr.lightGridJobs.Num(); j++ )
	{
		calcLightGridPointParms_t* job = tr.lightGridJobs[ j ];
		if( job == NULL )
		{
			continue;
		}

		for( int i = 0; i < 6; i++ )
		{
			if( job->radiance[i] )
			{
				Mem_Free( job->radiance[i] );
			}
		}

		if( job->outBuffer )
		{
			Mem_Free( job->outBuffer );
		}

		delete job;
	}

	tr.lightGridJobs.Clear();
}

// ---- TRACK J ( WP-J33 ) ----
/*
==================
R_LightScaleForView

RB-4: LIGHTGRID_BAKE_LIGHT_SCALE in a light-grid capture view ( bakeLightGrids' RDF_IRRADIANCE views ) and in the
subviews it draws ( a portal or a remote camera's screen seen by a probe: their renderView has no RDF_IRRADIANCE, so
the chain of superViews is walked ), r_lightScale in every other. The bake runs the frontend and the backend on one
thread, RenderCommandBuffers before the next view, so the backend may read tr.bake here, as the capture's ambient pass
already does.
Integration of WP-J34 with WP-J33 ( 2026-12-03 ): a probe capture with bounce ( RDF_PROBECAPTURE, both drawings of a
face, R_ProbeCaptureView ) and the subviews it draws light at LIGHTGRID_BAKE_LIGHT_SCALE too: both kinds of capture at 3
whatever the player's r_lightScale ( PB-3 fixes the probe's ambient at 1.5 = 3 x 0.5 ). A probe bake with noBounce draws
as before WP-J34, at r_lightScale
==================
*/
float R_LightScaleForView( const viewDef_t* viewDef )
{
	if( tr.bake != NULL && tr.bake->lightGridCapture )
	{
		for( const viewDef_t* v = viewDef; v != NULL; v = v->superView )
		{
			if( ( v->renderView.rdflags & RDF_IRRADIANCE ) != 0 )
			{
				return LIGHTGRID_BAKE_LIGHT_SCALE;
			}
		}
	}
	// ---- TRACK J ( WP-J34 with WP-J33 ): a probe capture with bounce, and its subviews ----
	for( const viewDef_t* v = viewDef; v != NULL; v = v->superView )
	{
		if( R_ProbeCaptureView( v ) )
		{
			return LIGHTGRID_BAKE_LIGHT_SCALE;
		}
	}
	// ---- END TRACK J ----
	return r_lightScale.GetFloat();
}

/*
==================
R_BakeMoment

TRACK J ( bake prep, the owner's ruling 11 of 2026-12-03: "Bake moment: frozen moment as today, pinned" ): the moment a bake
captures, for its `bake settings:` line ( R_BakePrintSettings ), so that two bakes can be proved to share it: the view's two
game times, a CRC of every light def ( its slot, placement, shape, flags and modes, lamp, softness, sun, fog and emitter
fields, parms, whether it has a sound emitter, shader name and the shader's registers evaluated at the view's time, with
sound-driven expressions at the bake's level, as the bake draws them ), the count of lights whose shader reads `sound` and
of those with no sound emitter ( they bake dark, as they are in play: review finding 3 ), and a CRC of every entity def ( its
slot, model by name, origin, axis, parms, flags, view and light IDs, time group, its custom, reference and skin decls by
name, whether it has a sound emitter, and its joints unless a deferred callback makes them: those are made from the frozen
time when a view first needs them, so a bake would change them under the hash; Neon's review C1 ), as
lanes/j/capture-repeat's diagnosis took them, and a CRC of the world: the view's global shader parms and every area
portal's blocking bits ( a shut door ). Read on the main thread with the game stopped and its thread idle ( a console
command ). -0 is hashed as 0. Not covered ( review finding 4 ): decals and overlays, in-world GUI state and the game's data;
the re-bake script compares the binary and the shader blobs ( its pinned `build:` line )
==================
*/
static void R_BakeMomentFloats( unsigned int& crc, const float* f, const int count )
{
	for( int i = 0; i < count; i++ )
	{
		const float v = ( f[i] == 0.0f ) ? 0.0f : f[i];
		CRC32_UpdateChecksum( crc, &v, sizeof( v ) );
	}
}

static void R_BakeMomentName( unsigned int& crc, const char* name )
{
	const char* s = ( name != NULL ) ? name : "";
	CRC32_UpdateChecksum( crc, s, strlen( s ) + 1 );
}

// the bake's sound level while the moment is hashed, put back on every way out ( Neon's review A2: an error in a shader's
// registers unwinds through here before R_BakeBegin, whose R_BakeEnd would otherwise never put it back ); the count of
// `sound` expressions ( Material.cpp ) is off again on every way out too
extern float materialBakeSoundLevel;
extern int materialBakeSoundOps;
struct bakeMomentSoundScope_t
{
	float before;
	bakeMomentSoundScope_t()
	{
		extern float R_BakeSoundLevel();
		before = materialBakeSoundLevel;
		materialBakeSoundLevel = R_BakeSoundLevel();
	}
	~bakeMomentSoundScope_t()
	{
		materialBakeSoundLevel = before;
		materialBakeSoundOps = -1;
	}
};

// the emitter block's floats, size to effectPhase, are hashed as one run ( review finding 4 )
static_assert( offsetof( emitterData_t, effectPhase ) - offsetof( emitterData_t, size ) == 13 * sizeof( float ), "emitterData_t's floats are not one run" );

idStr R_BakeMoment( const renderView_t& view )
{
	bakeMomentSoundScope_t soundScope;

	unsigned int lightCrc, entityCrc, worldCrc;
	CRC32_InitChecksum( lightCrc );
	CRC32_InitChecksum( entityCrc );
	CRC32_InitChecksum( worldCrc );
	int numLights = 0, numEntities = 0;
	int numSoundLights = 0, numSoundLightsNoEmitter = 0;		// review finding 3: lights whose shader reads `sound`
	const idRenderWorldLocal* world = tr.primaryWorld;
	idList<float, TAG_RENDER> regs;
	R_BakeMomentFloats( worldCrc, view.shaderParms, MAX_GLOBAL_SHADER_PARMS );
	for( int i = 0; world != NULL && i < world->numInterAreaPortals; i++ )
	{
		CRC32_UpdateChecksum( worldCrc, &world->doublePortals[i].blockingBits, sizeof( int ) );
	}
	for( int i = 0; world != NULL && i < world->emissivePanels.Num(); i++ )
	{
		const emissivePanel_t& ep = world->emissivePanels[i];
		CRC32_UpdateChecksum( worldCrc, &ep.geometryCRC, sizeof( ep.geometryCRC ) );
		R_BakeMomentFloats( worldCrc, ep.color.ToFloatPtr(), 3 );
		const float epDials[2] = { ep.scale, ep.bake };
		R_BakeMomentFloats( worldCrc, epDials, 2 );
	}
	for( int i = 0; world != NULL && i < world->lightDefs.Num(); i++ )
	{
		const idRenderLightLocal* ldef = world->lightDefs[i];
		if( ldef == NULL )
		{
			continue;
		}
		numLights++;
		const renderLight_t& p = ldef->parms;
		CRC32_UpdateChecksum( lightCrc, &i, sizeof( i ) );
		R_BakeMomentFloats( lightCrc, p.origin.ToFloatPtr(), 3 );
		R_BakeMomentFloats( lightCrc, p.axis.ToFloatPtr(), 9 );
		R_BakeMomentFloats( lightCrc, p.lightRadius.ToFloatPtr(), 3 );
		R_BakeMomentFloats( lightCrc, p.lightCenter.ToFloatPtr(), 3 );
		R_BakeMomentFloats( lightCrc, p.target.ToFloatPtr(), 3 );
		R_BakeMomentFloats( lightCrc, p.right.ToFloatPtr(), 3 );
		R_BakeMomentFloats( lightCrc, p.up.ToFloatPtr(), 3 );
		R_BakeMomentFloats( lightCrc, p.start.ToFloatPtr(), 3 );
		R_BakeMomentFloats( lightCrc, p.end.ToFloatPtr(), 3 );
		R_BakeMomentFloats( lightCrc, p.shaderParms, MAX_ENTITY_SHADER_PARMS );
		const int flags[9] = { p.pointLight ? 1 : 0, p.parallel ? 1 : 0, p.noShadows ? 1 : 0, p.forceShadows ? 1 : 0, p.noSpecular ? 1 : 0,
							   p.primarySun ? 1 : 0, p.allowLightInViewID, p.suppressLightInViewID, p.lightId
							 };
		CRC32_UpdateChecksum( lightCrc, flags, sizeof( flags ) );
		// review finding 4: the modes, the lamp, softness, sun, fog and emitter fields a capture's shading and shadows read,
		// the culling distances, and whether a sound emitter drives the light ( finding 3 )
		const int lightModes[4] = { p.forwardMode, p.volumetricMode, p.noGlow ? 1 : 0, ( p.referenceSound != NULL ) ? 1 : 0 };
		CRC32_UpdateChecksum( lightCrc, lightModes, sizeof( lightModes ) );
		const float lightFields[8] = { p.fogAlbedo, p.fogEmissionBias, p.fogEdge, p.lampRadius, p.shadowSoftness, p.sunAngle, p.maxVisDist, p.minVisPixels };
		R_BakeMomentFloats( lightCrc, lightFields, 8 );
		const int emitterInts[4] = { p.emitter.shape, p.emitter.falloff, p.emitter.pattern, p.emitter.effect };
		CRC32_UpdateChecksum( lightCrc, emitterInts, sizeof( emitterInts ) );
		R_BakeMomentFloats( lightCrc, &p.emitter.size, 14 );
		const int emitterBools[2] = { p.emitter.enabled ? 1 : 0, p.emitter.energyClamp ? 1 : 0 };
		CRC32_UpdateChecksum( lightCrc, emitterBools, sizeof( emitterBools ) );
		// TRACK J ( WP-J26 ): emit_texture, hashed only where it is not 0, so every moment pinned before the key keeps its value
		if( p.emitter.textureMode != EMT_OWN )
		{
			const int textureMode = p.emitter.textureMode;
			CRC32_UpdateChecksum( lightCrc, &textureMode, sizeof( textureMode ) );
		}
		const int bounceInts[2] = { p.bounceSet, p.bounceId };		// TRACK J ( WP-J29, review Opus 12 ): a light's set and identity
		CRC32_UpdateChecksum( lightCrc, bounceInts, sizeof( bounceInts ) );
		const idMaterial* shader = ldef->lightShader;
		if( shader != NULL )
		{
			R_BakeMomentName( lightCrc, shader->GetName() );
			regs.SetNum( Max( ( int )EXP_REG_NUM_PREDEFINED, shader->GetNumRegisters() ) );	// Neon's review C3: the predefined registers are always written
			materialBakeSoundOps = 0;		// review finding 3: count this shader's `sound` expressions
			shader->EvaluateRegisters( regs.Ptr(), p.shaderParms, view.shaderParms, view.time[0] * 0.001f, p.referenceSound );
			if( materialBakeSoundOps > 0 )
			{
				numSoundLights++;
				if( p.referenceSound == NULL )
				{
					numSoundLightsNoEmitter++;		// dark in play for good or until its sound starts: dark in the bake too
				}
			}
			materialBakeSoundOps = -1;
			R_BakeMomentFloats( lightCrc, regs.Ptr(), shader->GetNumRegisters() );
		}
	}
	for( int i = 0; world != NULL && i < world->entityDefs.Num(); i++ )
	{
		const idRenderEntityLocal* edef = world->entityDefs[i];
		if( edef == NULL )
		{
			continue;
		}
		numEntities++;
		const renderEntity_t& p = edef->parms;
		CRC32_UpdateChecksum( entityCrc, &i, sizeof( i ) );
		R_BakeMomentFloats( entityCrc, p.origin.ToFloatPtr(), 3 );
		R_BakeMomentFloats( entityCrc, p.axis.ToFloatPtr(), 9 );
		R_BakeMomentFloats( entityCrc, p.shaderParms, MAX_ENTITY_SHADER_PARMS );
		R_BakeMomentName( entityCrc, ( p.customShader != NULL ) ? p.customShader->GetName() : "" );
		R_BakeMomentName( entityCrc, ( p.referenceShader != NULL ) ? p.referenceShader->GetName() : "" );
		R_BakeMomentName( entityCrc, ( p.customSkin != NULL ) ? p.customSkin->GetName() : "" );
		// review finding 4: the model by name ( a model swapped in place: broken, burnt, picked up ), the flags, view and light
		// IDs a capture tests, the time group, whether a sound emitter drives it, and the depth hack, culling and LOD numbers
		R_BakeMomentName( entityCrc, ( p.hModel != NULL ) ? p.hModel->Name() : "" );
		const int entityFlags[14] = { p.noShadow ? 1 : 0, p.noSelfShadow ? 1 : 0, p.noDynamicInteractions ? 1 : 0, p.weaponDepthHack ? 1 : 0,
									  p.noOverlays ? 1 : 0, p.noGlow ? 1 : 0, p.suppressSurfaceInViewID, p.allowSurfaceInViewID,
									  p.suppressShadowInViewID, p.suppressShadowInLightID, p.timeGroup, p.numJoints,
									  ( p.referenceSound != NULL ) ? 1 : 0, ( p.callback != NULL ) ? 1 : 0
									};
		CRC32_UpdateChecksum( entityCrc, entityFlags, sizeof( entityFlags ) );
		const float entityFields[4] = { p.modelDepthHack, p.maxVisDist, p.minVisPixels, p.lodScale };
		R_BakeMomentFloats( entityCrc, entityFields, 4 );
		if( p.callback == NULL && p.joints != NULL && p.numJoints > 0 )
		{
			R_BakeMomentFloats( entityCrc, p.joints[0].ToFloatPtr(), p.numJoints * ( int )( sizeof( idJointMat ) / sizeof( float ) ) );
		}
	}
	CRC32_FinishChecksum( lightCrc );
	CRC32_FinishChecksum( entityCrc );
	CRC32_FinishChecksum( worldCrc );

	return va( "time %d %d lights %d crc %08x soundLights %d noEmitter %d entities %d crc %08x world crc %08x", view.time[0], view.time[1], numLights, lightCrc,
			   numSoundLights, numSoundLightsNoEmitter, numEntities, entityCrc, worldCrc );
}

/*
==================
R_LightGridRayTexelCheck, R_LightGridRayArea, R_LightGridRayProbes, R_LightGridRayInfo, R_LightGridRayCompare

The ray source in the bake ( bakeLightGrids rays; RenderWorld_lightgrid_rays.cpp traces ). A ray face texel's
direction is MapXYSToDirection's at the texel's centre; R_LightGridRayTexelCheck counts the texels whose direction
the job's cube lookup ( R_CubeMapTexelHDR16F ) would place anywhere else ( 0, or the faces would not line up ).
==================
*/
static int R_LightGridRayTexelCheck( const int faceSize )
{
	int bad = 0;
	for( int side = 0; side < 6; side++ )
	{
		for( int y = 0; y < faceSize; y++ )
		{
			for( int x = 0; x < faceSize; x++ )
			{
				int axis, tx, ty;
				R_CubeMapTexelHDR16F( MapXYSToDirection( x, y, side, faceSize, faceSize ), faceSize, axis, tx, ty );
				if( axis != side || tx != x || ty != y )
				{
					bad++;
				}
			}
		}
	}
	return bad;
}

// part D, bite 10: the back-face census ( design 2.11 ): per probe the share of its rays ( rayFace32 raySub1, no culling ) that
// hit a back face. A probe over a quarter sits inside a prop or a wall that the area BSP does not see ( detail geometry )
struct rayCensus_t
{
	int		probes;
	int		over;			// over a quarter of the rays on back faces
	int		marked;			// marked invalid by rayValid
	int		bins[5];		// 0, up to 5 %, up to 25 %, up to 50 %, more
	double	ms;				// the census's wall time
	int		storeNext;		// the bounce-0 store's next free probe ( bite 9 )
};

static const float RAYBAKE_BACK_FACE_SHARE = 0.25f;

static void R_LightGridRayCensusAdd( rayCensus_t& c, int back )
{
	const float share = back / ( float )RAYBAKE_CENSUS_RAYS;
	c.probes++;
	c.bins[( back == 0 ) ? 0 : ( share <= 0.05f ) ? 1 : ( share <= 0.25f ) ? 2 : ( share <= 0.5f ) ? 3 : 4]++;
	if( share > RAYBAKE_BACK_FACE_SHARE )
	{
		c.over++;
	}
}

static void R_LightGridRayCensusPrint( const char* label, const rayCensus_t& c, bool rayValid )
{
	common->Printf( "rays: census %s: %i probes; rays on back faces ( rayFace32 raySub1, no culling ): none %i, up to 5 %% %i, up to 25 %% %i, up to 50 %% %i, more %i; over a quarter %i%s; %.1f s\n",
					label, c.probes, c.bins[0], c.bins[1], c.bins[2], c.bins[3], c.bins[4], c.over, rayValid ? va( ", marked invalid %i ( rayValid )", c.marked ) : " ( none marked: rayValid not given )", c.ms * 0.001 );
}

// part F: a test-only switch ( never archived, 0 = off ): the abort's proof in a later bounce
idCVar r_bakeRayTestFail( "r_bakeRayTestFail", "0", CVAR_RENDERER | CVAR_INTEGER, "test only ( WP-J33 ): a ray bake's trace fails on this bounce ( 1 = the first ) at its second batch, to prove the abort releases everything; 0 = off" );

// part D: what a bounce of an area needs besides the trace's parameters
struct rayAreaBounce_t
{
	int						bounce;
	float*					store;			// the bounce-0 store, NULL: none ( one bounce, or rayNoShortcut )
	int*					areaFirst;		// the area's first probe in the store ( set on bounce 0 )
	int*					areaCount;		// its probes ( set on bounce 0, checked later )
	int*					storeNext;
	int						storeCapacity;	// probes the store holds ( Neon D8 )
	bool					rayValid;
	idList<int, TAG_RENDER>*	invalid;	// the area's points rayValid marked ( indexes into lightGridPoints )
	rayCensus_t*			census;
	int						areaNum;
	int*					testBatches;	// part F: the bounce's batches so far, for r_bakeRayTestFail ( Neon F3: no statics )
	const byte*				probeMask;		// TRACK J ( WP-J29 ): a light set's pass: only the points marked here ( by grid index ), no census; NULL: every valid point
	int*					progressLastMs;	// shared 10 Hz screen-update throttle timestamp across Start() and ray batches
};

// an area's probes by rays, in the capture's order and through its stream: jobs made, faces traced in batches of
// LIGHTGRID_STREAM_BATCH, each full batch submitted as the capture submits it. Part D: on bounce 0 the census first ( and
// rayValid's marks ); each job's place in the bounce-0 store, stored on bounce 0 and added on the later bounces
static void R_LightGridRayArea( portalArea_t* area, const int gridStep[3], lightGridStream_t& stream, bakeContext_t* bake, bool streamJobs,
								int numThreads, const rayBakeTraceParms_t& parms, CommandlineProgressBar& progressBar, rayBakeTimes_t& times, uint64& stageTime,
								const rayAreaBounce_t& ab )
{
	idVec3 origins[LIGHTGRID_STREAM_BATCH];
	calcLightGridPointParms_t* pending[LIGHTGRID_STREAM_BATCH];
	int numPending = 0;

	// the census on bounce 0: every valid probe of the area, before its jobs are made ( not in a light set's pass, WP-J29:
	// the base pass took it and its marks hold )
	if( ab.bounce == 0 && ab.probeMask == NULL )
	{
		const uint64 censusStart = Sys_Microseconds();
		idList<idVec3, TAG_RENDER> probeOrigins;
		idList<int, TAG_RENDER> probeIndexes;
		for( int i = 0; i < area->lightGrid.lightGridBounds[0]; i++ )
		{
			for( int j = 0; j < area->lightGrid.lightGridBounds[1]; j++ )
			{
				for( int k = 0; k < area->lightGrid.lightGridBounds[2]; k++ )
				{
					const int index = i * gridStep[0] + j * gridStep[1] + k * gridStep[2];
					if( area->lightGrid.lightGridPoints[index].valid )
					{
						probeOrigins.Append( area->lightGrid.lightGridPoints[index].origin );
						probeIndexes.Append( index );
					}
				}
			}
		}
		idList<int, TAG_RENDER> back, hits;
		back.SetNum( probeOrigins.Num() );
		hits.SetNum( probeOrigins.Num() );
		if( probeOrigins.Num() > 0 && !R_RayBakeCensus( probeOrigins.Ptr(), probeOrigins.Num(), back.Ptr(), hits.Ptr(), NULL, NULL ) )
		{
			common->Error( "bakeLightGrids rays: the census failed" );
		}
		int over = 0;
		for( int p = 0; p < probeOrigins.Num(); p++ )
		{
			R_LightGridRayCensusAdd( *ab.census, back[p] );
			if( back[p] / ( float )RAYBAKE_CENSUS_RAYS <= RAYBAKE_BACK_FACE_SHARE )
			{
				continue;
			}
			if( over++ < 16 )
			{
				const idVec3& o = probeOrigins[p];
				common->Printf( "rays: census area %i: probe %i at ( %.1f %.1f %.1f ): %.1f %% of its rays on back faces, %.1f %% hit%s\n", ab.areaNum, probeIndexes[p], o.x, o.y, o.z,
								100.0f * back[p] / RAYBAKE_CENSUS_RAYS, 100.0f * hits[p] / RAYBAKE_CENSUS_RAYS, ab.rayValid ? ": marked invalid" : "" );
			}
			if( ab.rayValid )
			{
				area->lightGrid.lightGridPoints[probeIndexes[p]].valid = 0;
				ab.invalid->Append( probeIndexes[p] );
				ab.census->marked++;
			}
		}
		if( over > 16 )
		{
			common->Printf( "rays: census area %i: %i more probes over a quarter\n", ab.areaNum, over - 16 );
		}
		ab.census->ms += ( Sys_Microseconds() - censusStart ) * 0.001;
		stageTime = R_BakeStage( bake, BAKE_STAGE_BACKEND, stageTime );
		if( ab.rayValid && over > 0 )
		{
			progressBar.IncrementBatch( over, false );
			stageTime = R_BakeStage( bake, BAKE_STAGE_PROGRESS, stageTime );
		}
	}
	int order = 0;		// the probe's place in the area, the same ( i, j, k ) order every bounce

	auto flush = [&]()
	{
		{
			halfFloat_t* faces[LIGHTGRID_STREAM_BATCH * 6];
			memset( faces, 0, sizeof( faces ) );
			bool ok = R_RayBakeTrace( origins, numPending, parms, faces, &bake->nonFinitePixels, &times );
			// part F: the abort's test hook ( r_bakeRayTestFail N ): bounce N's second batch fails after its trace, as a real failure
			// would, with the bounce's objects made and the bounce-0 store full
			if( ok && ab.testBatches != NULL && r_bakeRayTestFail.GetInteger() == ab.bounce + 1 )
			{
				if( ++( *ab.testBatches ) == 2 )
				{
					common->Printf( "rays: r_bakeRayTestFail %i: bounce %i's batch %i fails here ( a test )\n", r_bakeRayTestFail.GetInteger(), ab.bounce + 1, *ab.testBatches );
					ok = false;
				}
			}
			// every face made goes to its job at once, so R_FreeLightGridJobs frees it whatever follows
			for( int p = 0; p < numPending; p++ )
			{
				for( int side = 0; side < 6; side++ )
				{
					pending[p]->radiance[side] = ( byte* )faces[p * 6 + side];
				}
			}
			stageTime = R_BakeStage( bake, BAKE_STAGE_BACKEND, stageTime );
			if( !ok )
			{
				common->Error( "bakeLightGrids rays: the trace failed" );
			}
			// review stage 1 ( Carbon C9 ): batch the bar's console stars into one Printf per GPU batch (avoiding per-star
			// Win32 SendMessage / logfile Flush stalls) and swap the screen at most once per 500 ms using a post-swap timestamp
			progressBar.IncrementBatch( numPending, false );
			const int rayProgressNowMs = Sys_Milliseconds();
			if( ab.progressLastMs != NULL && ( rayProgressNowMs - *ab.progressLastMs ) >= 500 )
			{
				common->UpdateScreen( false );
				tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );
				*ab.progressLastMs = Sys_Milliseconds();
			}
			numPending = 0;
			stageTime = R_BakeStage( bake, BAKE_STAGE_PROGRESS, stageTime );

			if( streamJobs && tr.lightGridJobs.Num() - stream.batchFirst >= LIGHTGRID_STREAM_BATCH )
			{
				R_LightGridStreamSubmit( stream, bake, numThreads );
				stageTime = R_BakeStage( bake, BAKE_STAGE_JOB_WAIT, stageTime );
			}
		}
	};

	for( int i = 0; i < area->lightGrid.lightGridBounds[0]; i++ )
	{
		for( int j = 0; j < area->lightGrid.lightGridBounds[1]; j++ )
		{
			for( int k = 0; k < area->lightGrid.lightGridBounds[2]; k++ )
			{
				lightGridPoint_t* gridPoint = &area->lightGrid.lightGridPoints[ i * gridStep[0] + j * gridStep[1] + k * gridStep[2] ];
				if( !gridPoint->valid )
				{
					continue;
				}
				// TRACK J ( WP-J29 ): a light set's pass traces the points in the set's reach alone
				if( ab.probeMask != NULL && !ab.probeMask[ i * gridStep[0] + j * gridStep[1] + k * gridStep[2] ] )
				{
					continue;
				}

				// zeroed and listed before its faces exist, as the capture's ( RA2-01 )
				calcLightGridPointParms_t* jobParms = new calcLightGridPointParms_t;
				memset( jobParms, 0, sizeof( *jobParms ) );
				tr.lightGridJobs.Append( jobParms );
				jobParms->gridCoord[0] = i;
				jobParms->gridCoord[1] = j;
				jobParms->gridCoord[2] = k;
				// part D: the job's place in the bounce-0 store ( R_PrepareLightGridJob leaves it as set here )
				if( ab.store != NULL )
				{
					if( ab.bounce == 0 && order == 0 )
					{
						*ab.areaFirst = *ab.storeNext;
					}
					// the place is checked before any job can read it ( Neon D8 )
					if( *ab.areaFirst < 0 || *ab.areaFirst + order >= ab.storeCapacity || ( ab.bounce > 0 && order >= *ab.areaCount ) )
					{
						common->Error( "bakeLightGrids rays: area %i's probe %i has no place in the bounce-0 store", ab.areaNum, order );
					}
					const int64 slot = ( int64 )*ab.areaFirst + order;
					jobParms->bounce0 = ab.store + slot * LIGHTGRID_BOUNCE0_FLOATS;
					jobParms->bounce0Mode = ( ab.bounce == 0 ) ? LIGHTGRID_BOUNCE0_STORE : LIGHTGRID_BOUNCE0_ADD;
				}
				order++;
				origins[numPending] = gridPoint->origin;
				pending[numPending++] = jobParms;
				if( numPending == LIGHTGRID_STREAM_BATCH )
				{
					flush();
				}
			}
		}
	}
	if( numPending > 0 )
	{
		flush();
	}

	// part D: the store's places hold only if every bounce makes the same probes in the same order
	if( ab.store != NULL )
	{
		if( ab.bounce == 0 )
		{
			*ab.areaCount = order;
			*ab.storeNext += order;
		}
		else if( order != *ab.areaCount )
		{
			common->Error( "bakeLightGrids rays: area %i has %i probes on bounce %i and %i on bounce 1", ab.areaNum, order, ab.bounce + 1, *ab.areaCount );
		}
	}
}

// every valid probe of the world's areas as the last SetupLightGrid placed them, in the bake's order
static void R_LightGridRayProbes( idList<idVec3, TAG_RENDER>& origins )
{
	for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
	{
		const LightGrid& grid = tr.primaryWorld->portalAreas[a].lightGrid;
		if( grid.lightGridPoints.Num() == 0 )
		{
			continue;
		}
		const int step1 = grid.lightGridBounds[0];
		const int step2 = grid.lightGridBounds[0] * grid.lightGridBounds[1];
		for( int i = 0; i < grid.lightGridBounds[0]; i++ )
		{
			for( int j = 0; j < grid.lightGridBounds[1]; j++ )
			{
				for( int k = 0; k < grid.lightGridBounds[2]; k++ )
				{
					const lightGridPoint_t& pt = grid.lightGridPoints[i + j * step1 + k * step2];
					if( pt.valid )
					{
						origins.Append( pt.origin );
					}
				}
			}
		}
	}
}

static void R_LightGridRayFreeFaces( halfFloat_t** faces, int num )
{
	for( int i = 0; i < num; i++ )
	{
		if( faces[i] != NULL )
		{
			Mem_Free( faces[i] );
			faces[i] = NULL;
		}
	}
}

// rayInfo: the trial of design 2.11 at the bake's face size and sub-rays ( 1,000 probes spread over the map ), a later
// bounce's shape ( raySub1, no shadow rays ), the front faces' share with culling off ( Doom's winding against the
// instances' ), and the map's time from them. Writes nothing
static void R_LightGridRayInfo( const int faceSize, const int sub, const int bounces )
{
	idList<idVec3, TAG_RENDER> all;
	R_LightGridRayProbes( all );
	if( all.Num() == 0 )
	{
		common->Printf( "rays: rayInfo: no valid probe\n" );
		return;
	}
	const int count = Min( 1000, all.Num() );
	idList<idVec3, TAG_RENDER> trial;
	trial.SetNum( count );
	for( int p = 0; p < count; p++ )
	{
		trial[p] = all[( int )( ( ( int64 )p * all.Num() ) / count )];
	}

	const int chunk = LIGHTGRID_STREAM_BATCH;
	halfFloat_t* faces[LIGHTGRID_STREAM_BATCH * 6];
	int nonFinite = 0;
	rayBakeTraceParms_t parms;
	memset( &parms, 0, sizeof( parms ) );	// TRACK J ( WP-J33 ) part D: the new fields 0
	parms.cullBackFaces = true;
	parms.nearPlane = 0.0f;

	// the winding: no culling, every hit's facing counted ( 100 probes at face 32 )
	{
		rayBakeTimes_t t;
		memset( &t, 0, sizeof( t ) );
		parms.faceSize = 32;
		parms.sub = 1;
		parms.shade = RAYBAKE_SHADE_DISTANCE;
		parms.cullBackFaces = false;
		for( int first = 0; first < Min( 100, count ); first += chunk )
		{
			const int n = Min( chunk, Min( 100, count ) - first );
			memset( faces, 0, sizeof( faces ) );
			const bool ok = R_RayBakeTrace( trial.Ptr() + first, n, parms, faces, &nonFinite, &t );
			R_LightGridRayFreeFaces( faces, n * 6 );
			if( !ok )
			{
				return;
			}
		}
		R_RayBakePrintTimes( "rayInfo facing ( no culling )", t, 32, 1 );
		parms.cullBackFaces = true;
	}

	// part D, bite 10: the back-face census of every probe of the map ( gate 9's list )
	{
		rayCensus_t c;
		memset( &c, 0, sizeof( c ) );
		idList<int, TAG_RENDER> back, hits, left;
		back.SetNum( all.Num() );
		hits.SetNum( all.Num() );
		left.SetNum( all.Num() );
		const uint64 censusStart = Sys_Microseconds();
		if( !R_RayBakeCensus( all.Ptr(), all.Num(), back.Ptr(), hits.Ptr(), left.Ptr(), NULL ) )
		{
			return;
		}
		c.ms = ( Sys_Microseconds() - censusStart ) * 0.001;
		// the translucent surfaces the scene leaves out ( RB-2: decals, glass ): the share of each probe's rays that cross one
		// up to a unit beyond their hit ( a decal lies on its wall ), the most a probe's tile can move by them for a filter
		// that darkens fully; the probes by that share
		int leftBins[5] = { 0, 0, 0, 0, 0 };
		double leftSum = 0.0;
		int leftWorst = 0;
		for( int p = 0; p < all.Num(); p++ )
		{
			const float share = left[p] / ( float )RAYBAKE_CENSUS_RAYS;
			leftBins[( left[p] == 0 ) ? 0 : ( share <= 0.01f ) ? 1 : ( share <= 0.05f ) ? 2 : ( share <= 0.10f ) ? 3 : 4]++;
			leftSum += share;
			if( left[p] > left[leftWorst] )
			{
				leftWorst = p;
			}
		}
		common->Printf( "rays: census rayInfo: rays through left-out translucent surfaces ( decals, glass ): none %i probes, up to 1 %% %i, up to 5 %% %i, up to 10 %% %i, more %i; mean %.2f %%; most %.1f %% at ( %.1f %.1f %.1f )\n",
						leftBins[0], leftBins[1], leftBins[2], leftBins[3], leftBins[4], 100.0 * leftSum / Max( 1, all.Num() ),
						100.0f * left[leftWorst] / RAYBAKE_CENSUS_RAYS, all[leftWorst].x, all[leftWorst].y, all[leftWorst].z );
		for( int p = 0; p < all.Num(); p++ )
		{
			R_LightGridRayCensusAdd( c, back[p] );
			if( back[p] / ( float )RAYBAKE_CENSUS_RAYS > RAYBAKE_BACK_FACE_SHARE && c.over <= 16 )
			{
				common->Printf( "rays: census probe at ( %.1f %.1f %.1f ): %.1f %% of its rays on back faces, %.1f %% hit\n", all[p].x, all[p].y, all[p].z,
								100.0f * back[p] / RAYBAKE_CENSUS_RAYS, 100.0f * hits[p] / RAYBAKE_CENSUS_RAYS );
			}
		}
		R_LightGridRayCensusPrint( "rayInfo", c, false );
	}

	// part C: the real shade's trial first, then bite 6's stand-in on the same probes ( the cost the two shades differ by ),
	// then a later bounce's shape
	rayBakeTimes_t t0, t1, tStandin;
	memset( &t0, 0, sizeof( t0 ) );
	memset( &t1, 0, sizeof( t1 ) );
	memset( &tStandin, 0, sizeof( tStandin ) );
	for( int pass = 0; pass < 3; pass++ )
	{
		parms.faceSize = faceSize;
		parms.sub = ( pass < 2 ) ? sub : 1;
		parms.shade = ( pass == 0 ) ? RAYBAKE_SHADE_FULL : ( pass == 1 ) ? RAYBAKE_SHADE_STANDIN : RAYBAKE_SHADE_NOSHADOW;
		rayBakeTimes_t& t = ( pass == 0 ) ? t0 : ( pass == 1 ) ? tStandin : t1;
		for( int first = 0; first < count; first += chunk )
		{
			const int n = Min( chunk, count - first );
			memset( faces, 0, sizeof( faces ) );
			const bool ok = R_RayBakeTrace( trial.Ptr() + first, n, parms, faces, &nonFinite, &t );
			R_LightGridRayFreeFaces( faces, n * 6 );
			if( !ok )
			{
				return;
			}
		}
		R_RayBakePrintTimes( pass == 0 ? "rayInfo trial, bounce 0 ( the shade programs, shadow rays )" : ( pass == 1 ) ? "rayInfo trial, bounce 0 with bite 6's stand-in shade" :
							 "rayInfo trial, a later bounce ( raySub1, the stand-in without shadow rays, no grid read )", t, faceSize, parms.sub );
	}

	const double ms0 = t0.wallMs / Max( 1, t0.probes );
	const double ms1 = t1.wallMs / Max( 1, t1.probes );
	common->Printf( "rays: rayInfo: %i probes in the map: bounce 0 %.3f ms a probe ( wall ) = %.2f min; a later bounce %.3f ms a probe = %.2f min; %i bounces %.2f min ( GPU and read-back only: the projection jobs and the writes come on top ); non-finite texels %i\n",
					all.Num(), ms0, ms0 * all.Num() / 60000.0, ms1, ms1 * all.Num() / 60000.0, bounces,
					( ms0 + ( bounces - 1 ) * ms1 ) * all.Num() / 60000.0, nonFinite );
}

/*
rayCompare<n>: the first n valid probes of each area are captured at 256 with their depth and traced at rayFace256 raySub1
from the capture's near plane, twice: geometry ( bite 6: each texel's distance by the capture's depth, LinearizeProbeDepth
as the probe bake reads it, against the ray's ) and colour ( part C: the shade programs against the capture's picture ).
The colour lines are gate 2's ( plan row WP-J33, gates 2a and 2b ): per face the mean of each channel by both sources
( within 1 % of the capture's or 0.0005 ), the same outside a band of 2 texels round every edge either picture has
( a texel whose luminance differs from a neighbour's by more than a third of the larger: a shadow's border, or a texture's;
gate 2b's form ), and per probe the tile by both sources' faces through the bake's own job ( CalculateLightGridPointJob at
the bake's tables ): each texel within 2 % of the capture tile's mean or 0.0005. A face or tile that fails writes both
pictures as EXR under fs_savepath ( raycompare/<map>/ ). Writes nothing else: no atlas, no .lightgrid.
*/
float LinearizeProbeDepth( float hwDepth, float zNear, int face, int pixel, int size );

static float R_RayCompareLuma( const halfFloat_t* f, int p )
{
	return 0.2126f * F16toF32( f[p * 3 + 0] ) + 0.7152f * F16toF32( f[p * 3 + 1] ) + 0.0722f * F16toF32( f[p * 3 + 2] );
}

// texels within 2 of an edge of either picture ( see above )
static void R_RayCompareBand( const halfFloat_t* a, const halfFloat_t* b, int size, byte* band )
{
	idTempArray<byte> edge( size * size );
	memset( edge.Ptr(), 0, size * size );
	for( int pic = 0; pic < 2; pic++ )
	{
		const halfFloat_t* f = pic ? b : a;
		for( int y = 0; y < size; y++ )
		{
			for( int x = 0; x < size; x++ )
			{
				const float l = R_RayCompareLuma( f, y * size + x );
				const int nx[2] = { x + 1, x };
				const int ny[2] = { y, y + 1 };
				for( int k = 0; k < 2; k++ )
				{
					if( nx[k] >= size || ny[k] >= size )
					{
						continue;
					}
					const float m = R_RayCompareLuma( f, ny[k] * size + nx[k] );
					const float hi = Max( l, m );
					if( hi > 1e-4f && idMath::Fabs( l - m ) > hi * ( 1.0f / 3.0f ) )
					{
						edge[y * size + x] = 1;
						edge[ny[k] * size + nx[k]] = 1;
					}
				}
			}
		}
	}
	memset( band, 0, size * size );
	for( int y = 0; y < size; y++ )
	{
		for( int x = 0; x < size; x++ )
		{
			if( !edge[y * size + x] )
			{
				continue;
			}
			for( int dy = -2; dy <= 2; dy++ )
			{
				for( int dx = -2; dx <= 2; dx++ )
				{
					const int xx = x + dx;
					const int yy = y + dy;
					if( xx >= 0 && yy >= 0 && xx < size && yy < size )
					{
						band[yy * size + xx] = 1;
					}
				}
			}
		}
	}
}

static bool R_RayCompareWithin( double a, double c, double rel, double absFloor )
{
	return idMath::Fabs( ( float )( a - c ) ) <= Max( rel * idMath::Fabs( ( float )c ), absFloor );
}

struct rayCompareTotals_t
{
	int		faces;
	int		facesPass;
	int		facesBandPass;
	int		tiles;
	int		tilesPass;
	double	worstFace;			// the largest face-mean difference as a share of the allowed one
	double	worstBand;
	double	worstTile;
};

// part F: targets ( rayCompareAt<area>_<point>, repeatable ): only those probes, by their area and index in its grid; perArea
// is then not read
static void R_LightGridRayCompare( const int perArea, const viewDef_t& primary, bakeContext_t* bake, const idList<idVec2i, TAG_RENDER>& targets )
{
	const int size = ENVPROBE_CAPTURE_SIZE;
	const float zNear = ( primary.renderView.cramZNear ) ? ( r_znear.GetFloat() * 0.25f ) : r_znear.GetFloat();
	const float farDist = 65024.0f * 0.99f;	// LinearizeProbeDepth's PROBE_DEPTH_FAR: no geometry

	commonLocal.WaitGameThread();
	r_useScissor.SetBool( false );
	extern idCVar r_useParallelAddModels;
	extern idCVar r_useParallelAddShadows;
	extern idCVar r_useParallelAddLights;
	r_useParallelAddModels.SetBool( false );
	r_useParallelAddShadows.SetBool( false );
	r_useParallelAddLights.SetBool( false );
	tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

	rayBakeTraceParms_t parms;
	memset( &parms, 0, sizeof( parms ) );	// TRACK J ( WP-J33 ) part D: the new fields 0
	parms.faceSize = size;
	parms.sub = 1;
	parms.cullBackFaces = true;
	parms.nearPlane = zNear;

	idStr mapName = tr.primaryWorld->mapName;
	mapName.StripPath();
	mapName.StripFileExtension();

	int64 totBoth = 0, totIn05 = 0, totIn2 = 0, totCaptureOnly = 0, totRayOnly = 0, totNone = 0, totTexels = 0;
	rayCompareTotals_t tot;
	memset( &tot, 0, sizeof( tot ) );
	int probes = 0;
	idList<byte, TAG_RENDER> targetsDone;		// part F: which rayCompareAt targets were compared
	targetsDone.SetNum( targets.Num() );
	for( int t = 0; t < targets.Num(); t++ )
	{
		targetsDone[t] = 0;
	}
	float* dist = ( float* )Mem_Alloc( size * size * sizeof( float ), TAG_RENDER );
	byte* band = ( byte* )Mem_Alloc( size * size, TAG_RENDER );

	for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
	{
		const LightGrid& grid = tr.primaryWorld->portalAreas[a].lightGrid;
		if( grid.lightGridPoints.Num() == 0 )
		{
			continue;
		}
		const int step1 = grid.lightGridBounds[0];
		const int step2 = grid.lightGridBounds[0] * grid.lightGridBounds[1];
		int taken = 0;
		const int areaMax = ( targets.Num() > 0 ) ? grid.lightGridPoints.Num() : perArea;
		for( int i = 0; i < grid.lightGridBounds[0] && taken < areaMax; i++ )
		{
			for( int j = 0; j < grid.lightGridBounds[1] && taken < areaMax; j++ )
			{
				for( int k = 0; k < grid.lightGridBounds[2] && taken < areaMax; k++ )
				{
					const lightGridPoint_t& pt = grid.lightGridPoints[i + j * step1 + k * step2];
					if( !pt.valid )
					{
						continue;
					}
					if( targets.Num() > 0 )
					{
						const int target = targets.FindIndex( idVec2i( a, i + j * step1 + k * step2 ) );
						if( target < 0 )
						{
							continue;
						}
						targetsDone[target] = 1;
						common->Printf( "rays: rayCompare: area %i point %i is the probe at ( %.1f %.1f %.1f )\n", a, i + j * step1 + k * step2, pt.origin.x, pt.origin.y, pt.origin.z );
					}
					taken++;
					probes++;

					halfFloat_t* faces[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
					halfFloat_t* colors[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
					halfFloat_t* captures[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
					rayBakeTimes_t t;
					memset( &t, 0, sizeof( t ) );
					parms.shade = RAYBAKE_SHADE_DISTANCE;
					bool ok = R_RayBakeTrace( &pt.origin, 1, parms, faces, &bake->nonFinitePixels, &t );
					parms.shade = RAYBAKE_SHADE_FULL;
					ok = ok && R_RayBakeTrace( &pt.origin, 1, parms, colors, &bake->nonFinitePixels, &t );

					tr.takingEnvprobe = true;
					for( int side = 0; side < 6 && ok; side++ )
					{
						renderView_t ref = primary.renderView;
						ref.rdflags = RDF_IRRADIANCE | RDF_NOAMBIENT;
						ref.fov_x = ref.fov_y = 90;
						ref.vieworg = pt.origin;
						ref.viewaxis = tr.cubeAxis[ side ];
						tr.primaryWorld->RenderScene( &ref );
						const emptyCommand_t* cmd = tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );
						tr.RenderCommandBuffers( cmd );
						tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

						byte* color = NULL;
						byte* depth = NULL;
						const bool depthOK = R_ReadProbeColorAndDepthRGB16FInBake( deviceManager->GetDevice(), &backEnd.GetCommonPasses(),
											 globalImages->envprobeHDRImage->GetTextureHandle(), globalImages->envprobeDepthImage->GetTextureHandle(),
											 &color, &depth, size, size, bake );
						captures[side] = ( halfFloat_t* )color;
						if( !depthOK || depth == NULL || color == NULL )
						{
							common->Printf( "rays: rayCompare: area %i probe ( %.1f %.1f %.1f ) side %i: the capture did not read back\n", a, pt.origin.x, pt.origin.y, pt.origin.z, side );
							if( depth != NULL )
							{
								R_StaticFree( depth );
							}
							continue;
						}
						const halfFloat_t* dsrc = ( const halfFloat_t* )depth;
						for( int p = 0; p < size * size; p++ )
						{
							dist[p] = LinearizeProbeDepth( F16toF32( dsrc[p * 3 + 0] ), zNear, side, p, size );
						}
						R_StaticFree( depth );

						// geometry ( bite 6 )
						int both = 0, in05 = 0, in2 = 0, captureOnly = 0, rayOnly = 0, none = 0;
						double sumRel = 0.0;
						const halfFloat_t* rf = faces[side];
						for( int p = 0; p < size * size; p++ )
						{
							const bool rayHit = F16toF32( rf[p * 3 + 2] ) > 0.5f;
							const float rayDist = F16toF32( rf[p * 3 + 0] ) * 16.0f;		// raybake.inc.hlsl RB_DISTANCE_SCALE
							const bool capHit = dist[p] < farDist;
							if( rayHit && capHit )
							{
								both++;
								const float rel = idMath::Fabs( rayDist - dist[p] ) / Max( dist[p], 1e-3f );
								sumRel += rel;
								in05 += ( rel <= 0.005f ) ? 1 : 0;
								in2 += ( rel <= 0.02f ) ? 1 : 0;
							}
							else if( capHit )
							{
								captureOnly++;
							}
							else if( rayHit )
							{
								rayOnly++;
							}
							else
							{
								none++;
							}
						}
						totBoth += both;
						totIn05 += in05;
						totIn2 += in2;
						totCaptureOnly += captureOnly;
						totRayOnly += rayOnly;
						totNone += none;
						totTexels += size * size;

						// colour ( part C ): the face means, all texels and outside the edges' band
						const halfFloat_t* cf = captures[side];
						const halfFloat_t* yf = colors[side];
						R_RayCompareBand( cf, yf, size, band );
						double capSum[3] = { 0, 0, 0 }, raySum[3] = { 0, 0, 0 }, capBand[3] = { 0, 0, 0 }, rayBand[3] = { 0, 0, 0 };
						int outside = 0;
						for( int p = 0; p < size * size; p++ )
						{
							for( int c = 0; c < 3; c++ )
							{
								const double cv = F16toF32( cf[p * 3 + c] );
								const double rv = F16toF32( yf[p * 3 + c] );
								capSum[c] += cv;
								raySum[c] += rv;
								if( !band[p] )
								{
									capBand[c] += cv;
									rayBand[c] += rv;
								}
							}
							outside += band[p] ? 0 : 1;
						}
						bool facePass = true;
						bool bandPass = ( outside > 0 );		// review stage 1 ( Q6-F4 ): a face whose every texel lies in the band compared nothing, so it does not pass
						double faceRatio = 0.0, bandRatio = 0.0;
						for( int c = 0; c < 3; c++ )
						{
							const double cm = capSum[c] / ( size * size );
							const double rm = raySum[c] / ( size * size );
							facePass = facePass && R_RayCompareWithin( rm, cm, 0.01, 0.0005 );
							faceRatio = Max( faceRatio, idMath::Fabs( ( float )( rm - cm ) ) / Max( 0.01 * idMath::Fabs( ( float )cm ), 0.0005 ) );
							if( outside > 0 )
							{
								const double cb = capBand[c] / outside;
								const double rbm = rayBand[c] / outside;
								bandPass = bandPass && R_RayCompareWithin( rbm, cb, 0.01, 0.0005 );
								bandRatio = Max( bandRatio, idMath::Fabs( ( float )( rbm - cb ) ) / Max( 0.01 * idMath::Fabs( ( float )cb ), 0.0005 ) );
							}
						}
						tot.faces++;
						tot.facesPass += facePass ? 1 : 0;
						tot.facesBandPass += bandPass ? 1 : 0;
						tot.worstFace = Max( tot.worstFace, faceRatio );
						tot.worstBand = Max( tot.worstBand, bandRatio );
						common->Printf( "rays: rayCompare: area %i probe ( %.1f %.1f %.1f ) side %i: depth both %i ( 0.5 %% %.2f %%, 2 %% %.2f %% ), capture only %i, rays only %i; "
										"colour mean capture ( %.5f %.5f %.5f ) rays ( %.5f %.5f %.5f ) %s ( %.2f of the bound ); outside the band ( %i texels ) %s ( %.2f )\n",
										a, pt.origin.x, pt.origin.y, pt.origin.z, side, both, both ? 100.0 * in05 / both : 0.0, both ? 100.0 * in2 / both : 0.0, captureOnly, rayOnly,
										capSum[0] / ( size * size ), capSum[1] / ( size * size ), capSum[2] / ( size * size ),
										raySum[0] / ( size * size ), raySum[1] / ( size * size ), raySum[2] / ( size * size ),
										facePass ? "PASS" : "FAIL", faceRatio, outside, bandPass ? "PASS" : "FAIL", bandRatio );
						if( !facePass || !bandPass )
						{
							R_WriteEXR( va( "raycompare/%s/a%i_x%i_y%i_z%i_s%i_capture.exr", mapName.c_str(), a, ( int )pt.origin.x, ( int )pt.origin.y, ( int )pt.origin.z, side ), cf, 3, size, size );
							R_WriteEXR( va( "raycompare/%s/a%i_x%i_y%i_z%i_s%i_rays.exr", mapName.c_str(), a, ( int )pt.origin.x, ( int )pt.origin.y, ( int )pt.origin.z, side ), yf, 3, size, size );
						}
					}
					tr.takingEnvprobe = false;

					// the tile by both sources' faces, through the bake's job at its tables
					bool haveAll = ok;
					for( int side = 0; side < 6; side++ )
					{
						haveAll = haveAll && captures[side] != NULL && colors[side] != NULL;
					}
					if( haveAll )
					{
						calcLightGridPointParms_t jobs[2];
						for( int src = 0; src < 2; src++ )
						{
							memset( &jobs[src], 0, sizeof( jobs[src] ) );
							R_PrepareLightGridJob( &jobs[src], bake );
							for( int side = 0; side < 6; side++ )
							{
								jobs[src].radiance[side] = ( byte* )( src ? colors[side] : captures[side] );
							}
							CalculateLightGridPointJob( &jobs[src] );
						}
						const int tw = jobs[0].outWidth;
						const int th = jobs[0].outHeight;
						double capMean[3] = { 0, 0, 0 };
						for( int p = 0; p < tw * th; p++ )
						{
							for( int c = 0; c < 3; c++ )
							{
								capMean[c] += F16toF32( jobs[0].outBuffer[p * 3 + c] ) / ( tw * th );
							}
						}
						int bad = 0;
						double worst = 0.0;
						for( int p = 0; p < tw * th; p++ )
						{
							for( int c = 0; c < 3; c++ )
							{
								const double cv = F16toF32( jobs[0].outBuffer[p * 3 + c] );
								const double rv = F16toF32( jobs[1].outBuffer[p * 3 + c] );
								const double bound = Max( 0.02 * idMath::Fabs( ( float )capMean[c] ), 0.0005 );
								worst = Max( worst, idMath::Fabs( ( float )( rv - cv ) ) / bound );
								bad += ( idMath::Fabs( ( float )( rv - cv ) ) <= bound ) ? 0 : 1;
							}
						}
						tot.tiles++;
						tot.tilesPass += ( bad == 0 ) ? 1 : 0;
						tot.worstTile = Max( tot.worstTile, worst );
						common->Printf( "rays: rayCompare: area %i probe ( %.1f %.1f %.1f ) tile: capture mean ( %.5f %.5f %.5f ), texels off by more than 2 %% of it or 0.0005: %i of %i ( worst %.2f of the bound ) %s\n",
										a, pt.origin.x, pt.origin.y, pt.origin.z, capMean[0], capMean[1], capMean[2], bad, tw * th * 3, worst, bad == 0 ? "PASS" : "FAIL" );
						for( int src = 0; src < 2; src++ )
						{
							R_StaticFree( jobs[src].outBuffer );
						}
					}

					for( int side = 0; side < 6; side++ )
					{
						if( captures[side] != NULL )
						{
							Mem_Free( captures[side] );
						}
					}
					R_LightGridRayFreeFaces( faces, 6 );
					R_LightGridRayFreeFaces( colors, 6 );
					if( !ok )
					{
						Mem_Free( dist );
						Mem_Free( band );
						R_BakeRestoreCaptureSwitches( bake );
						common->Printf( "rays: rayCompare: the trace failed\n" );
						return;
					}
				}
			}
		}
	}
	Mem_Free( dist );
	Mem_Free( band );
	R_BakeRestoreCaptureSwitches( bake );
	for( int t = 0; t < targets.Num(); t++ )
	{
		if( !targetsDone[t] )
		{
			common->Printf( "rays: rayCompare: area %i point %i not compared: no such area, point or valid probe\n", targets[t].x, targets[t].y );	// Neon F5
		}
	}

	common->Printf( "rays: rayCompare: %i probes, %lld texels: both hit %lld ( within 0.5 %% of the capture's distance %.3f %%, within 2 %% %.3f %% ), capture only %lld ( %.3f %% ), rays only %lld ( %.3f %% ), neither %lld\n",
					probes, ( long long )totTexels, ( long long )totBoth, totBoth ? 100.0 * totIn05 / totBoth : 0.0, totBoth ? 100.0 * totIn2 / totBoth : 0.0,
					( long long )totCaptureOnly, totTexels ? 100.0 * totCaptureOnly / totTexels : 0.0, ( long long )totRayOnly, totTexels ? 100.0 * totRayOnly / totTexels : 0.0, ( long long )totNone );
	common->Printf( "rays: rayCompare colour: faces %i, within the bound %i ( worst %.2f of it ), outside the edges' band %i ( worst %.2f ); tiles %i, within %i ( worst %.2f )\n",
					tot.faces, tot.facesPass, tot.worstFace, tot.facesBandPass, tot.worstBand, tot.tiles, tot.tilesPass, tot.worstTile );
}
// ---- END TRACK J ----

CONSOLE_COMMAND_SHIP( bakeLightGrids, "Bake irradiance/vis light grid data", NULL )
{
	idStr			baseName;
	idStr			filename;
	renderView_t	ref;
	int				captureSize;

	int limit = MAX_AREA_LIGHTGRID_POINTS;
	// ---- TRACK J ( WP-J28 ) ----
	int bounces = idMath::ClampInt( 1, 8, r_lightGridBounces.GetInteger() );
	float bounceGain = 1.0f;
	// ---- END TRACK J ----
	idVec3 gridSize = defaultLightGridSize;
	// ---- TRACK J ( WP-J7 ) ----
	float dirGain = Max( 1.0f, r_lightGridDirGain.GetFloat() );
	// ---- END TRACK J ----
	// ---- WP-R2 ( Wave 1B ) ----
	float lightSetWindow = 1.0f;		// lightSetWindow[num]: the L2 band window of the light sets' fitted tiles ( 1.0: the fit as is )
	// ---- END WP-R2 ----

	bool useThreads = true;
	int numThreads = JOBLIST_PARALLELISM_MAX_CORES;

	//puncho - concurrency TB1: each switch runs today's code in place of one of the bake's tables
	bool exactHalf = false;
	bool exactSh = false;
	// ---- TRACK J ( WP-J7 ) ----
	bool useHarmonics = false;		// -harmonics: today's L4 harmonic tile instead of the direct cosine sum
	// ---- END TRACK J ----
	bool noPreviewBlit = false;		// TB3a, opt-in: do not show each capture on the screen
	bool fastReadback = false;		// TB3a, opt-in: read a probe's six faces with one wait
	bool exactStream = false;		// TB2: capture the whole area, then run its jobs, as today
	// ---- TRACK J ( WP-J33 ) ----
	bool useRays = false;			// rays: the faces by ray queries ( RenderWorld_lightgrid_rays.cpp ); capture: today's source
	bool explicitMode = false;		// true when rays or capture was passed explicitly
	int rayFace = 64;				// rayFace<s>: the ray faces' size ( 32, 64, 128, 256 )
	int raySub = 0;					// raySub<k>: sub-rays a texel side for bounce 0; 0 = 256 rays a face side ( part G, the director's ruling on gate 5: 4 at the default rayFace64; was 2 )
	bool rayInfo = false;			// rayInfo: the scene's counts and sizes and the timed trial; no bake
	int rayCompare = 0;				// rayCompare<n>: the first n probes of each area by both sources; no bake
	bool rayBounceBC6H = false;		// part D: a later bounce reads the BC6H atlases, as a capture does ( gate 3a )
	bool rayNoShortcut = false;		// part D: a later bounce traces and shades in full, the bounce term added ( gate 3b's reference )
	bool rayValid = false;			// part D: a probe whose rays hit back faces more than a quarter of the time is marked invalid
	int rayBatch = 0;				// part D: rayBatch<n>, at most n probes a GPU batch ( gate 6 )
	idList<int, TAG_RENDER> rayLights;	// part D: rayLight<n>, the light filter ( the world's light def n; repeatable ): those lights alone
	bool rayNoFilter = false;		// part E: the filter surfaces ( stain decals ) left out, as part D's scene
	bool rayNoSky = false;			// part F: the sky stages ( sky box, wobble sky ) left out, as part E's scene
	bool noLightSets = false;		// TRACK J ( WP-J29 ): every light in the one base bake, as before ( a ray bake bakes the light sets apart by default )
	idList<idVec2i, TAG_RENDER> rayCompareAt;	// part F: rayCompareAt<area>_<point> ( repeatable ): rayCompare of those probes only
	bool raySeeClosedPortals = false;	// part G: the rays see past closed areaportals ( before part G ); default: black as the capture
	bool raySeeWorldBackFaces = false;	// review stage 2: the rays pass a world surface's back face ( before ); default: black as the capture
	bool rayWorldBackAll = false;		// review stage 2: a world back face is black in the probe's own area too ( the first form )
	bool rayNearZero = false;		// part G: the rays start at the probe ( before part G ); default: at the capture's near plane
	bool rayCpuProject = false;		// diagnostic A/B switch: force legacy CPU cosine-sum face readback & jobs
	// ---- END TRACK J ----

	bool helpRequested = false;
	idStr option;

	for( int i = 1; i < args.Argc(); i++ )
	{
		option = args.Argv( i );
		option.StripLeading( '-' );

		if( option.IcmpPrefix( "limit" ) == 0 )
		{
			// ---- TRACK J ( WP-J28 ) ----
			// IcmpPrefix ignores case and StripLeading does not: cut the prefix by length; a switch whose rest is not a
			// number ( `limits3` ) is refused with a warning instead of reading 0
			option = option.Right( option.Length() - 5 );
			if( R_BakeSwitchNumber( option, "limit" ) )
			// ---- END TRACK J ----
			{
				limit = atoi( option );
				limit = Max( 1000, limit );
			}
		}
		// ---- TRACK J ( WP-J28 ) ----
		else if( option.IcmpPrefix( "bounceGain" ) == 0 )
		{
			option = option.Right( option.Length() - 10 );		// the prefix ignores case; StripLeading did not
			if( R_BakeSwitchNumber( option, "bounceGain" ) )
			{
				bounceGain = Max( 0.0f, ( float )atof( option ) );
			}
		}
		// ---- END TRACK J ----
		else if( option.IcmpPrefix( "bounce" ) == 0 )
		{
			// ---- TRACK J ( WP-J28 ) ----
			option = option.Right( option.Length() - 6 );		// the prefix ignores case; StripLeading did not
			if( R_BakeSwitchNumber( option, "bounce" ) )		// `bounces3` would read 0 and bake one bounce
			{
				bounces = idMath::ClampInt( 1, 8, atoi( option ) );
			}
			// ---- END TRACK J ----
		}
		// ---- TRACK J ( WP-J7 ) ----
		else if( option.IcmpPrefix( "dirGain" ) == 0 )
		{
			option = option.Right( option.Length() - 7 );		// the prefix ignores case; StripLeading did not
			if( R_BakeSwitchNumber( option, "dirGain" ) )
			{
				dirGain = Max( 1.0f, ( float )atof( option ) );
			}
		}
		// ---- END TRACK J ----
		// ---- WP-R2 ( Wave 1B ) ----
		else if( option.IcmpPrefix( "lightSetWindow" ) == 0 )
		{
			option = option.Right( option.Length() - 14 );		// the prefix ignores case; StripLeading did not
			if( R_BakeSwitchNumber( option, "lightSetWindow" ) )
			{
				lightSetWindow = idMath::ClampFloat( 0.0f, 1.0f, ( float )atof( option ) );
			}
		}
		// ---- END WP-R2 ----
		else if( option.IcmpPrefix( "grid" ) == 0 )
		{
			if( ( i + 5 ) < args.Argc() )
			{
				// skip res
				i++;

				// skip (
				i++;

				gridSize[0] = atoi( args.Argv( i++ ) );
				gridSize[1] = atoi( args.Argv( i++ ) );
				gridSize[2] = atoi( args.Argv( i++ ) );

				// ---- TRACK J ( WP-J28 ) ----
				// i now points at ')'; the for-loop's i++ advances to the next switch.
				continue;
				// ---- END TRACK J ----
			}
		}
		else if( option.IcmpPrefix( "mt" ) == 0 )
		{
			// ---- TRACK J ( WP-J28 ) ----
			// IcmpPrefix ignores case and StripLeading does not: cut the prefix by length
			option = option.Right( option.Length() - 2 );
			// ---- END TRACK J ----
			int threads = atoi( option );
			if( threads > 0 )
			{
				int maxCores = parallelJobManager->GetLogicalCpuCores();
				numThreads = idMath::ClampInt( 1, maxCores, threads );
			}
		}
		else if( option.Icmp( "exactHalf" ) == 0 )
		{
			exactHalf = true;
		}
		else if( option.Icmp( "exactSh" ) == 0 )
		{
			exactSh = true;
		}
		// ---- TRACK J ( WP-J7 ) ----
		else if( option.Icmp( "harmonics" ) == 0 )
		{
			useHarmonics = true;
		}
		// ---- END TRACK J ----
		else if( option.Icmp( "noPreviewBlit" ) == 0 )
		{
			noPreviewBlit = true;
		}
		else if( option.Icmp( "fastReadback" ) == 0 )
		{
			fastReadback = true;
		}
		else if( option.Icmp( "exactStream" ) == 0 )
		{
			exactStream = true;
		}
		// ---- TRACK J ( WP-J33 ) ----
		else if( option.Icmp( "rays" ) == 0 )
		{
			useRays = true;
			explicitMode = true;
		}
		else if( option.Icmp( "capture" ) == 0 )
		{
			useRays = false;
			explicitMode = true;
		}
		else if( option.Icmp( "rayInfo" ) == 0 )
		{
			rayInfo = true;
		}
		else if( option.IcmpPrefix( "rayFace" ) == 0 )
		{
			option = option.Right( option.Length() - 7 );
			if( R_BakeSwitchNumber( option, "rayFace" ) )
			{
				rayFace = atoi( option );
			}
		}
		else if( option.IcmpPrefix( "raySub" ) == 0 )
		{
			option = option.Right( option.Length() - 6 );
			if( R_BakeSwitchNumber( option, "raySub" ) )
			{
				raySub = idMath::ClampInt( 1, 8, atoi( option ) );
			}
		}
		else if( option.IcmpPrefix( "rayCompareAt" ) == 0 )
		{
			// part F: rayCompareAt<area>_<point>, the probe of that index in that area's grid ( gate 4's tables name them so )
			option = option.Right( option.Length() - 12 );
			const int sep = option.Find( '_' );
			idStr areaPart = ( sep > 0 ) ? option.Left( sep ) : idStr( "" );
			idStr pointPart = ( sep > 0 ) ? option.Right( option.Length() - sep - 1 ) : idStr( "" );
			if( sep > 0 && R_BakeSwitchNumber( areaPart, "rayCompareAt" ) && R_BakeSwitchNumber( pointPart, "rayCompareAt" ) )
			{
				rayCompareAt.Append( idVec2i( atoi( areaPart ), atoi( pointPart ) ) );
				rayCompare = Max( rayCompare, 1 );
			}
			else
			{
				idLib::Warning( "bakeLightGrids: rayCompareAt takes <area>_<point>, e.g. rayCompareAt1_2316" );
				helpRequested = true;		// Neon F5: a mistyped compare does not fall through into a bake
			}
		}
		else if( option.IcmpPrefix( "rayCompare" ) == 0 )
		{
			option = option.Right( option.Length() - 10 );
			if( R_BakeSwitchNumber( option, "rayCompare" ) )
			{
				rayCompare = Max( 1, atoi( option ) );
			}
		}
		else if( option.Icmp( "rayBounceBC6H" ) == 0 )
		{
			rayBounceBC6H = true;
		}
		else if( option.Icmp( "rayNoShortcut" ) == 0 )
		{
			rayNoShortcut = true;
		}
		else if( option.Icmp( "rayNoFilter" ) == 0 )
		{
			rayNoFilter = true;		// part E
		}
		else if( option.Icmp( "rayNoSky" ) == 0 )
		{
			rayNoSky = true;		// part F
		}
		else if( option.Icmp( "noLightSets" ) == 0 )
		{
			noLightSets = true;		// TRACK J ( WP-J29 )
		}
		else if( option.Icmp( "raySeeClosedPortals" ) == 0 )
		{
			raySeeClosedPortals = true;		// part G
		}
		else if( option.Icmp( "raySeeWorldBackFaces" ) == 0 )
		{
			raySeeWorldBackFaces = true;	// review stage 2
		}
		else if( option.Icmp( "rayWorldBackAll" ) == 0 )
		{
			rayWorldBackAll = true;		// review stage 2: the first form
		}
		else if( option.Icmp( "rayNearZero" ) == 0 )
		{
			rayNearZero = true;		// part G
		}
		else if( option.Icmp( "rayValid" ) == 0 )
		{
			rayValid = true;
		}
		else if( option.Icmp( "rayCpuProject" ) == 0 )
		{
			rayCpuProject = true;
		}
		else if( option.IcmpPrefix( "rayBatch" ) == 0 )
		{
			option = option.Right( option.Length() - 8 );
			if( R_BakeSwitchNumber( option, "rayBatch" ) )
			{
				rayBatch = Max( 1, atoi( option ) );
			}
		}
		else if( option.IcmpPrefix( "rayLight" ) == 0 )
		{
			option = option.Right( option.Length() - 8 );
			if( R_BakeSwitchNumber( option, "rayLight" ) )
			{
				rayLights.AddUnique( Max( 0, atoi( option ) ) );
			}
		}
		// ---- END TRACK J ----
		else if( option.Icmp( "h" ) == 0 || option.Icmp( "help" ) == 0 )
		{
			helpRequested = true;
			break;
		}
	}

	// ---- TRACK J ( WP-J33 ) part G: 256 rays a face side unless raySub was given ( Neon G2: rayFace256 alone stays within a batch ) ----
	if( raySub <= 0 )
	{
		raySub = Max( 1, 256 / Max( 1, rayFace ) );
	}
	// ---- END TRACK J ----

	if( helpRequested )
	{
		idLib::Printf( "USAGE: bakeLightGrids [<switches>...]\n\n" );
		idLib::Printf( "<Switches>\n" );
		idLib::Printf( " limit[num] : max probes per BSP area (default %i)\n", MAX_AREA_LIGHTGRID_POINTS );
		// ---- TRACK J ( WP-J28 ) ----
		idLib::Printf( " bounce[num] : number of bounces (default r_lightGridBounces = %i)\n", r_lightGridBounces.GetInteger() );
		idLib::Printf( " bounceGain[num] : diffuse bounce return multiplier for bounces 2+ (default 1.0)\n" );
		// ---- END TRACK J ----
		// ---- TRACK J ( WP-J7 ) ----
		idLib::Printf( " dirGain[num] : one-sided L1 directional darkening on last bounce (default r_lightGridDirGain = %.2f, >= 1)\n", r_lightGridDirGain.GetFloat() );
		// ---- END TRACK J ----
		idLib::Printf( " grid( xdim ydim zdim ) : light grid size steps into each direction (default 64 64 128)\n" );
		idLib::Printf( " mt[num] : number of threads used for baking (default max logical cores)\n" );
		idLib::Printf( " exactHalf : convert half floats with F16toF32 instead of the bake's table\n" );
		idLib::Printf( " exactSh : project each probe with today's per-sample loop instead of the bake's SH table\n" );
		idLib::Printf( "           ( today's whole loop, so its radiance is converted with F16toF32 whatever exactHalf says )\n" );
		// ---- TRACK J ( WP-J7 ) ----
		idLib::Printf( " harmonics : make each tile from the probe's L4 harmonics, as bakes before WP-J7 did ( default: the direct cosine sum of the six faces )\n" );
		// ---- END TRACK J ----
		idLib::Printf( " noPreviewBlit : do not show each captured face on the screen ( refused on Vulkan )\n" );
		idLib::Printf( " fastReadback : read a probe's six captured faces with one wait instead of one wait a face\n" );
		idLib::Printf( " exactStream : capture a whole area before running its jobs instead of batches of %i probes\n", LIGHTGRID_STREAM_BATCH );
		// ---- TRACK J ( WP-J33 ) ----
		idLib::Printf( " rays : fill the probes' faces by ray queries ( default when Vulkan ray queries are available; enabled via r_rayTracing / r_bakeRayTracing ): every light kind, fog and blend lights, the materials' lit and unlit stages; later bounces by the shortcut ( bounce 0's tile kept, the bounce term traced alone )\n" );
		idLib::Printf( " rayBounceBC6H : a later bounce reads the BC6H atlases a capture reads ( default: the bake's own atlases at full precision )\n" );
		idLib::Printf( " rayNoShortcut : a later bounce is traced and shaded in full ( shadow rays again ), not by the shortcut\n" );
		idLib::Printf( " rayNoFilter : the filter surfaces ( stain decals: unlit stages that only multiply what lies below ) are not drawn\n" );
		idLib::Printf( " rayNoSky : the sky stages ( sky box, wobble sky ) are not drawn ( the sky surfaces stay black, as before part F )\n" );
		idLib::Printf( " raySeeClosedPortals : the rays see past closed areaportals ( shut doors ); by default a closed portal is black, as a capture draws nothing behind it\n" );
		idLib::Printf( " raySeeWorldBackFaces : the rays pass the back face of a world surface ( the map's brushes and patches ) to what lies beyond; by default it is black, as a capture culls it and draws nothing its portal flood did not reach; only a back face of another area than the probe's own\n" );
		idLib::Printf( " rayWorldBackAll : a world back face is black in the probe's own area too\n" );
		idLib::Printf( " rayNearZero : a bake's rays start at the probe; by default they start where the capture's near plane is ( r_znear along the face's axis; rayCompare and rayInfo keep their own start )\n" );
		idLib::Printf( " rayValid : a probe whose rays hit back faces more than a quarter of the time ( inside a prop or a wall ) is marked invalid; the census is printed either way\n" );
		idLib::Printf( " rayCpuProject : force legacy CPU cosine-sum face readback and worker jobs instead of GPU cosine-sum tile projection\n" );
		idLib::Printf( " rayBatch[num] : at most num probes a GPU batch ( default: as many as fit, up to 128 )\n" );
		idLib::Printf( " rayLight[num] : the light filter: only the world's light def num ( repeatable ), the lights alone ( no unlit stage, additive surface or fog colour adds ); blend and fog lights always\n" );
		idLib::Printf( " capture : the faces by six engine renders a probe ( explicit opt-in when Vulkan ray queries are available; fallback otherwise )\n" );
		idLib::Printf( " noLightSets : with rays, every light in the base bake as before; by default the light sets ( lights that change: bounce_set, d3xp/Light.cpp ) are left out of it and baked apart, each alone at its reference strength, into area<N>_sets.bin ( WP-J29 )\n" );
		// ---- WP-R2 ( Wave 1B ) ----
		idLib::Printf( " lightSetWindow[num] : L2 band windowing factor 0 .. 1 for baked light sets ( default 1.0, recommended 0.8 )\n" );
		// ---- END WP-R2 ----
		idLib::Printf( " rayFace[32|64|128|256] : the ray faces' size ( default 64 )\n" );
		idLib::Printf( " raySub[num] : sub-rays a texel side for the first bounce ( default: 256 rays a face side, so 4 at the default rayFace64, 1 at rayFace256: what gate 5 needs )\n" );
		idLib::Printf( " rayInfo : the ray scene's counts, sizes and build time and a timed trial of 1,000 probes; bakes nothing\n" );
		idLib::Printf( " rayCompare[num] : the first num probes of each area by both sources at 256: distances, face colours and tiles compared ( EXRs of failures under fs_savepath raycompare/ ); bakes nothing\n" );
		idLib::Printf( " rayCompareAt[area]_[point] : rayCompare of that probe only ( its index in the area's grid, as gate 4's tables name it ); repeatable\n" );
		// ---- END TRACK J ----
		return;
	}

	if( !tr.primaryWorld )
	{
		idLib::Printf( "No primary world loaded.\n" );
		return;
	}

	if( !tr.primaryView )
	{
		idLib::Printf( "No primary view.\n" );
		return;
	}

	//puncho start - concurrency TB0/TB1: no return below this; R_BakeEnd at the end restores every switch the bake
	// changes and frees the tables. stageTime is the end of the last timed stage ( R_BakeStage )
	//puncho - concurrency RA2-03: a capture that is not shown can present a Vulkan swapchain image that never reached the
	// present layout, so the switch is refused there
	if( noPreviewBlit && deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		common->Printf( "noPreviewBlit is refused on Vulkan; the preview blits run\n" );
		noPreviewBlit = false;
	}

	// ---- TRACK J ( WP-J33 ) ----
	if( !explicitMode && !rayInfo && rayCompare <= 0 && R_RayBakeAvailable( false ) )
	{
		useRays = true;
		common->Printf( "bakeLightGrids: defaulting to Vulkan ray queries (pass 'capture' for raster cubemaps)\n" );
	}
	// rayInfo and rayCompare trace too; each refusal comes before the bake starts, so nothing needs undoing
	const bool traces = useRays || rayInfo || rayCompare > 0;
	if( traces )
	{
		if( !R_LightGridFaceSizeValid( rayFace ) )
		{
			common->Printf( "bakeLightGrids: rayFace%i refused: 32, 64, 128 or 256\n", rayFace );
			return;
		}
		if( exactSh && rayFace != ENVPROBE_CAPTURE_SIZE )
		{
			common->Printf( "bakeLightGrids: exactSh with rays needs rayFace256 ( its loop is the capture's size )\n" );
			return;
		}
		if( !R_RayBakeAvailable( true ) )
		{
			return;
		}
		const int badTexels = R_LightGridRayTexelCheck( rayFace );
		common->Printf( "rays: rayFace%i raySub%i; ray directions the job's cube lookup places elsewhere: %i of %i\n", rayFace, raySub, badTexels, 6 * rayFace * rayFace );
		if( useRays && !rayInfo && rayCompare == 0 )
		{
			common->Printf( "rays: %i bounces%s%s%s; %sreflection-cube stages and translucent surfaces other than additive and filter ones are not drawn ( RB-2 )\n", bounces,
							bounces > 1 ? ( rayNoShortcut ? ", later ones traced and shaded in full ( rayNoShortcut )" : ", later ones by the shortcut" ) : "",
							bounces > 1 ? ( rayBounceBC6H ? ", reading the BC6H atlases ( rayBounceBC6H )" : ", reading the bake's own atlases" ) : "",
							rayValid ? "; rayValid" : "", rayNoSky ? "sky stages ( rayNoSky ), " : "" );
		}
	}
	// ---- END TRACK J ----

	// ---- TRACK J ( WP-J34 review r2, stage 2, 1 ): the bake's inputs on record ( RenderWorld_envprobes.cpp ); after
	// WP-J33's refusals of a switch, as the probe bake prints it after its own switch refusals ----
	// the integration with WP-J33 ( 2026-12-03 ): the switches a ray bake rests on, as parsed ( raySub as in force: 256 rays
	// a face side when it was not given ); r_bakeRayTracing is in the line's cvars
	// ---- TRACK J ( WP-J29 ): the light sets of a ray bake ( RenderWorld_lightsets.cpp ) ----
	lightSetBake_t setBake;
	if( useRays && !rayInfo && rayCompare == 0 )
	{
		R_LightSetsCollect( tr.primaryWorld, tr.primaryView->renderView, setBake, !noLightSets && rayLights.Num() == 0 && !rayBounceBC6H && !useHarmonics && !exactSh );
	}
	// ---- END TRACK J ----
	idStr bakeSwitches;
	bakeSwitches.Format( "source %s bounces %i rayFace %i raySub %i raysPerFaceSide %i rayInfo %i rayCompare %i rayCompareAt %i rayBounceBC6H %i rayNoShortcut %i rayValid %i rayBatch %i rayNoFilter %i rayNoSky %i raySeeClosedPortals %i raySeeWorldBackFaces %i rayWorldBackAll %i rayNearZero %i rayLights",
						 useRays ? "rays" : "capture", bounces, rayFace, raySub, rayFace * raySub, rayInfo ? 1 : 0, rayCompare, rayCompareAt.Num(),
						 rayBounceBC6H ? 1 : 0, rayNoShortcut ? 1 : 0, rayValid ? 1 : 0, rayBatch, rayNoFilter ? 1 : 0, rayNoSky ? 1 : 0,
						 raySeeClosedPortals ? 1 : 0, raySeeWorldBackFaces ? 1 : 0, rayWorldBackAll ? 1 : 0, rayNearZero ? 1 : 0 );
	if( rayLights.Num() == 0 )
	{
		bakeSwitches += " all";
	}
	for( int i = 0; i < rayLights.Num(); i++ )
	{
		bakeSwitches += va( " %i", rayLights[i] );
	}
	bakeSwitches += va( " lightSets %i", setBake.sets.Num() );		// TRACK J ( WP-J29 )
	bakeSwitches += va( " lightSetWindow %.3f", lightSetWindow );	// WP-R2 ( Wave 1B )
	bakeSwitches += va( " rayCpuProject %i", rayCpuProject ? 1 : 0 );
	extern void R_BakePrintSettings( const char* bakeName, const renderView_t& view, const char* switches );
	R_BakePrintSettings( "bakeLightGrids", tr.primaryView->renderView, bakeSwitches.c_str() );
	// ---- END TRACK J ----
	bakeContext_t* bake = R_BakeBegin( exactHalf );
	// ---- TRACK J ( WP-J28 ) ----
	bake->bounceGain = bounceGain;
	bake->lightGridCapture = true;
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J7 ) ----
	// the owner's choice: -harmonics keeps today's SH tile; the default makes the tile straight from the faces
	bake->useHarmonics = useHarmonics;
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J33 ): the capture's faces; the ray bake sets its rayFace here ----
	bake->lightGridFaceSize = ( useRays && rayCompare == 0 ) ? rayFace : ENVPROBE_CAPTURE_SIZE;	// rayCompare's faces are the capture's 256 ( Neon, part C review 9 )
	// ---- END TRACK J ----
	if( useHarmonics && !exactSh )
	{
		//puncho - concurrency RB3-01: recorded in the context before it is filled; a failed allocation is the engine's
		// recoverable error, after which R_BakeEndAfterError gives back what the bake already holds
		bake->shTable = ( lightGridShSample_t* )Mem_Alloc( LIGHTGRID_SH_TABLE_SAMPLES * sizeof( lightGridShSample_t ), TAG_RENDER );
		if( bake->shTable == NULL )
		{
			common->Error( "bakeLightGrids: out of memory for the SH table" );
		}
		bake->shTableNum = R_BuildLightGridShTable( bake->shTable, bake->lightGridFaceSize );	// TRACK J ( WP-J33 ): faceSize
	}
	// ---- TRACK J ( WP-J7 ) ----
	if( !useHarmonics && !exactSh )
	{
		//puncho - concurrency RB3-01: recorded in the context before it is filled; a failed allocation is the engine's
		// recoverable error, after which R_BakeEndAfterError gives back what the bake already holds
		bake->cosineTable = ( lightGridCosineTable_t* )Mem_Alloc( sizeof( lightGridCosineTable_t ), TAG_RENDER );
		if( bake->cosineTable == NULL )
		{
			common->Error( "bakeLightGrids: out of memory for the cosine table" );
		}
		memset( bake->cosineTable, 0, sizeof( lightGridCosineTable_t ) );
		bake->cosineTable->samples = ( lightGridCosineSample_t* )Mem_Alloc( LIGHTGRID_SH_TABLE_SAMPLES * sizeof( lightGridCosineSample_t ), TAG_RENDER );
		if( bake->cosineTable->samples == NULL )
		{
			common->Error( "bakeLightGrids: out of memory for the cosine sample table" );
		}
		bake->cosineTable->numSamples = R_BuildLightGridCosineTable( bake->cosineTable, bake->lightGridFaceSize );	// TRACK J ( WP-J33 ): faceSize
	}
	// ---- END TRACK J ----
	uint64 stageTime = bake->startMicroSec;

	// TB3a: a probe's six faces read back with one wait; the copy path is R_ReadPixelsRGB16F's RGBA16F one, so any
	// other capture format keeps today's readback
	const bool sixFaceReadback = fastReadback &&globalImages->envprobeHDRImage->GetTextureHandle()->getDesc().format == nvrhi::Format::RGBA16_FLOAT;

	// TB2: batches on two alternating lists while the capture continues; needs the job lists ( useThreads )
	const bool streamJobs = !exactStream && useThreads;
	//puncho end

	int sysWidth = renderSystem->GetWidth();
	int sysHeight = renderSystem->GetHeight();

	baseName = tr.primaryWorld->mapName;
	baseName.StripFileExtension();

	captureSize = ENVPROBE_CAPTURE_SIZE;

	idLib::Printf( "Using limit = %i\n", limit );
	idLib::Printf( "Using bounces = %i\n", bounces );
	// ---- TRACK J ( WP-J28 ) ----
	idLib::Printf( "Using bounceGain = %.3f\n", bounceGain );
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J7 ) ----
	if( useHarmonics )
	{
		idLib::Printf( "Using tiles = harmonics\n" );
	}
	else
	{
		idLib::Printf( "Using tiles = direct cosine sum\n" );
	}
	idLib::Printf( "Using dirGain = %.3f\n", dirGain );
	{
		// part E: the world the bake sees ( a retail map's lights move and flicker with game time: two bakes compare only
		// in the same world ): the game time and a hash of every light def's origin, axis, colour parms and shader
		uint32 hash = 2166136261u;
		int numLights = 0;
		for( int i = 0; i < tr.primaryWorld->lightDefs.Num(); i++ )
		{
			const idRenderLightLocal* ldef = tr.primaryWorld->lightDefs[i];
			if( ldef == NULL || ldef->parms.allowLightInViewID != 0 )		// the bake's rule ( R_RayBakeGather )
			{
				continue;
			}
			numLights++;
			// Neon's review: every float of the light's placement and shape and all its parms, the slot, the shader by name
			float words[3 + 9 + 3 + 3 + 3 * 5 + MAX_ENTITY_SHADER_PARMS + 1];
			int w = 0;
			for( int k = 0; k < 3; k++ )
			{
				words[w++] = ldef->parms.origin[k];
				words[w++] = ldef->parms.axis[k].x;
				words[w++] = ldef->parms.axis[k].y;
				words[w++] = ldef->parms.axis[k].z;
				words[w++] = ldef->parms.lightRadius[k];
				words[w++] = ldef->parms.lightCenter[k];
				words[w++] = ldef->parms.target[k];
				words[w++] = ldef->parms.right[k];
				words[w++] = ldef->parms.up[k];
				words[w++] = ldef->parms.start[k];
				words[w++] = ldef->parms.end[k];
			}
			for( int k = 0; k < MAX_ENTITY_SHADER_PARMS; k++ )
			{
				words[w++] = ldef->parms.shaderParms[k];
			}
			words[w++] = ( float )( i + ( ldef->parms.pointLight ? 1 << 20 : 0 ) + ( ldef->parms.parallel ? 1 << 21 : 0 ) + ( ldef->parms.noShadows ? 1 << 22 : 0 ) );
			for( int k = 0; k < w; k++ )
			{
				const float v = ( words[k] == 0.0f ) ? 0.0f : words[k];		// -0 as 0
				const byte* bytes = ( const byte* )&v;
				for( int b = 0; b < 4; b++ )
				{
					hash = ( hash ^ bytes[b] ) * 16777619u;
				}
			}
			const idMaterial* lightShader = ldef->lightShader;
			for( const char* c = ( lightShader != NULL ) ? lightShader->GetName() : ""; ; c++ )
			{
				hash = ( hash ^ ( byte )*c ) * 16777619u;		// the name with its end: an address differs from run to run
				if( *c == '\0' )
				{
					break;
				}
			}
			// TRACK J ( WP-J26 ): an emitter at emit_texture 1 draws its material through the curve, at 2 as a texture light; hashed only
			// where it is not 0, so every hash printed before the key keeps its value ( the emitter block itself is not in this hash )
			if( ldef->parms.emitter.enabled && ldef->parms.emitter.textureMode != EMT_OWN )
			{
				hash = ( hash ^ ( byte )( 0x40 + ldef->parms.emitter.textureMode ) ) * 16777619u;
			}
		}
		idLib::Printf( "bake world: game time %i ms ( group 1: %i ), %i light defs, lights hash %08x\n", tr.primaryView->renderView.time[0], tr.primaryView->renderView.time[1], numLights, hash );
	}
	// ---- END TRACK J ----
	idLib::Printf( "Preferred lightGridSize (%i %i %i)\n", ( int )gridSize[0], ( int )gridSize[1], ( int )gridSize[2] );

	const viewDef_t primary = *tr.primaryView;

	// Offline authoring data only; runtime consumes the existing light-grid cell size.
	idList<idVec3, TAG_RENDER> areaGridSizes;
	idList<int, TAG_RENDER> areaGridLimits;
	idList<int, TAG_RENDER> areaHintEntities;
	areaGridSizes.SetNum( tr.primaryWorld->NumAreas() );
	areaGridLimits.SetNum( tr.primaryWorld->NumAreas() );
	areaHintEntities.SetNum( tr.primaryWorld->NumAreas() );
	for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
	{
		areaGridSizes[a] = gridSize;
		areaGridLimits[a] = limit;
		areaHintEntities[a] = -1;
	}
	idMapFile hintMap;
	idStr hintName = baseName;
	hintName.SetFileExtension( "map" );
	if( hintMap.Parse( hintName ) )
	{
		for( int e = 0; e < hintMap.GetNumEntities(); e++ )
		{
			const idDict& args = hintMap.GetEntity( e )->epairs;
			if( idStr::Cmp( args.GetString( "classname" ), "info_lightgrid_hint" ) != 0 )
			{
				continue;
			}
			const int area = tr.primaryWorld->PointInArea( args.GetVector( "origin" ) );
			const idVec3 size = args.GetVector( "gridSize", "0 0 0" );
			if( area < 0 || size.x <= 0.0f || size.y <= 0.0f || size.z <= 0.0f )
			{
				common->Warning( "light-grid hint entity %d has invalid area/gridSize", e );
				continue;
			}
			if( areaHintEntities[area] >= 0 )
			{
				common->Warning( "light-grid hint entity %d ignored: area %d already uses entity %d", e, area, areaHintEntities[area] );
				continue;
			}
			//puncho start - light-grid hints (P2 review): a cell under 16 units drives the grid counts of an open area
			// toward overflow, and a limit below 100 was silently the default and had no ceiling; clamp both to what
			// SetupLightGrid and the atlas can take, and say so. No limit key keeps the bake's own limit
			const idVec3 cellSize( Max( 16.0f, size.x ), Max( 16.0f, size.y ), Max( 16.0f, size.z ) );
			const idKeyValue* limitKey = args.FindKey( "limit" );
			const int hintLimit = limitKey != NULL ? atoi( limitKey->GetValue() ) : limit;
			const int cellLimit = limitKey != NULL ? idMath::ClampInt( 100, MAX_AREA_LIGHTGRID_POINTS, hintLimit ) : limit;
			if( cellSize != size || cellLimit != hintLimit )
			{
				common->Warning( "light-grid hint entity %d clamped to gridSize >= 16 and limit %d to %d", e, 100, MAX_AREA_LIGHTGRID_POINTS );
			}
			areaHintEntities[area] = e;
			areaGridSizes[area] = cellSize;
			areaGridLimits[area] = cellLimit;
			common->Printf( "light-grid hint entity %d area %d grid %.0f %.0f %.0f limit %d\n", e, area, cellSize.x, cellSize.y, cellSize.z, areaGridLimits[area] );
			//puncho end
		}
	}

	int totalProcessedAreas = 0;
	int totalProcessedProbes = 0;
	int	totalStart = Sys_Milliseconds();
	const bool useRayGpuTiles = useRays && !rayInfo && rayCompare == 0 && !useHarmonics && !exactSh && !rayCpuProject;

	// Carbon Minor 5: run SetupLightGrid once per area (not bounces times); print once when useRayGpuTiles skips per-bounce SetupLightGrid
	for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
	{
		portalArea_t* area = &tr.primaryWorld->portalAreas[a];

		area->lightGrid.SetupLightGrid( area->globalBounds, tr.primaryWorld->mapName, tr.primaryWorld, areaGridSizes[a], a, tr.primaryWorld->NumAreas(), areaGridLimits[a], useRayGpuTiles );

		//puncho - light-grid hints (P2 review): with r_lightGridAtlasEdgeRule on SetupLightGrid has already coarsened
		// the grid to fit, so only the rule's off position reaches this; drop the points so the file stores no
		// unbaked probes for the area, and the loaders skip its oversized bounds
		if( LightGridAtlasTooLarge( area->lightGrid.lightGridBounds, LIGHTGRID_IRRADIANCE_SIZE ) )
		{
			idLib::Warning( "light grid area %i refused: atlas exceeds %i (lg_refused 1)", a, MAX_LIGHTGRID_ATLAS_EDGE );
			area->lightGrid.lightGridPoints.Clear();
			continue;
		}

		int numGridPoints = area->lightGrid.CountValidGridPoints();
		if( numGridPoints == 0 )
		{
			continue;
		}

		totalProcessedAreas++;
		totalProcessedProbes += numGridPoints;
	}

	stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );	//puncho - concurrency TB0

	// ---- TRACK J ( WP-J33 ): the ray scene; rayInfo and rayCompare end here, having written nothing ----
	rayBakeTraceParms_t rayParms;
	memset( &rayParms, 0, sizeof( rayParms ) );
	rayBakeTimes_t rayTimes;
	memset( &rayTimes, 0, sizeof( rayTimes ) );
	// part D: the bounce-0 store's place of each area's first probe, and the probes rayValid marked invalid ( reapplied after
	// every SetupLightGrid of a later bounce, which validates the points again )
	idList<int, TAG_RENDER> areaStoreFirst;
	idList<int, TAG_RENDER> areaStoreCount;
	idList<idList<int, TAG_RENDER>, TAG_RENDER> rayInvalid;
	rayCensus_t census;
	memset( &census, 0, sizeof( census ) );
	float* bounce0Store = NULL;
	if( traces )
	{
		rayBakeLightFilter_t filter;
		filter.lightDefs = &rayLights;
		filter.lightsOnly = true;
		filter.reference = false;		// TRACK J ( WP-J29 )
		filter.quiet = false;
		// TRACK J ( WP-J29 ): with light sets the base pass leaves the sets' lights out, and only them ( unlit stages, sky and
		// additive surfaces as without a filter )
		if( setBake.sets.Num() > 0 )
		{
			filter.lightDefs = &setBake.baseLights;
			filter.lightsOnly = false;
			filter.quiet = true;
		}
		const bool preloadAllLightImages = ( setBake.sets.Num() > 0 );
		if( !R_RayBakeBuildScene( tr.primaryWorld, primary.renderView, rayInfo || rayCompare > 0, ( rayLights.Num() > 0 || setBake.sets.Num() > 0 ) ? &filter : NULL, !rayNoFilter, !rayNoSky, !raySeeClosedPortals, raySeeWorldBackFaces ? 0 : rayWorldBackAll ? 2 : 1, preloadAllLightImages ) )
		{
			R_BakeEnd( true );		// releases whatever the scene made
			return;
		}
		stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );
		if( rayInfo || rayCompare > 0 )
		{
			if( rayInfo )
			{
				R_LightGridRayInfo( rayFace, raySub, bounces );
			}
			if( rayCompare > 0 )
			{
				R_LightGridRayCompare( rayCompare, primary, bake, rayCompareAt );
			}
			// the measuring modes set every area's grid up as a bake would: the map's own grid back from its file
			tr.primaryWorld->SetupLightGrid();
			R_BakeEnd( true );
			return;
		}
		rayParms.faceSize = rayFace;
		rayParms.sub = raySub;
		rayParms.shade = RAYBAKE_SHADE_FULL;
		rayParms.cullBackFaces = true;
		// part G: from the capture's near plane ( r_znear, a quarter of it for a cramZNear view, as rayCompare ) along the face's
		// axis, so a ray starts r_znear / cos from the probe ( RB_RayTMin ); rayNearZero: at the probe
		rayParms.nearPlane = rayNearZero ? 0.0f : ( ( primary.renderView.cramZNear ) ? ( r_znear.GetFloat() * 0.25f ) : r_znear.GetFloat() );
		rayParms.batchProbes = rayBatch;
		rayParms.bounceGain = bounceGain;

		// part D: one block for the bake, probes x LIGHTGRID_BOUNCE0_FLOATS, indexed by an area's first probe plus the probe's
		// place in the area's ( i, j, k ) order; freed by R_RayBakeRelease ( R_BakeEnd )
		areaStoreFirst.SetNum( tr.primaryWorld->NumAreas() );
		areaStoreCount.SetNum( tr.primaryWorld->NumAreas() );
		rayInvalid.SetNum( tr.primaryWorld->NumAreas() );
		for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
		{
			areaStoreFirst[a] = -1;
			areaStoreCount[a] = 0;
		}
		if( useRayGpuTiles )
		{
			// Carbon Minor 5: global back-face census once across all areas before GPU bounce-0 allocation
			const uint64 censusStart = Sys_Microseconds();
			idList<idVec3, TAG_RENDER> censusOrigins;
			idList<int, TAG_RENDER> censusAreas;
			idList<int, TAG_RENDER> censusIndexes;
			censusOrigins.Resize( Max( 1, totalProcessedProbes ) );
			censusAreas.Resize( Max( 1, totalProcessedProbes ) );
			censusIndexes.Resize( Max( 1, totalProcessedProbes ) );
			for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
			{
				const LightGrid& lg = tr.primaryWorld->portalAreas[a].lightGrid;
				if( lg.lightGridPoints.Num() == 0 )
				{
					continue;
				}
				const int gs0 = 1;
				const int gs1 = lg.lightGridBounds[0];
				const int gs2 = lg.lightGridBounds[0] * lg.lightGridBounds[1];
				for( int i = 0; i < lg.lightGridBounds[0]; i++ )
				{
					for( int j = 0; j < lg.lightGridBounds[1]; j++ )
					{
						for( int k = 0; k < lg.lightGridBounds[2]; k++ )
						{
							const int index = i * gs0 + j * gs1 + k * gs2;
							if( lg.lightGridPoints[index].valid )
							{
								censusOrigins.Append( lg.lightGridPoints[index].origin );
								censusAreas.Append( a );
								censusIndexes.Append( index );
							}
						}
					}
				}
			}
			if( censusOrigins.Num() > 0 )
			{
				idList<int, TAG_RENDER> back, hits;
				back.SetNum( censusOrigins.Num() );
				hits.SetNum( censusOrigins.Num() );
				if( !R_RayBakeCensus( censusOrigins.Ptr(), censusOrigins.Num(), back.Ptr(), hits.Ptr(), NULL, NULL ) )
				{
					common->Error( "bakeLightGrids rays: the census failed" );
				}
				int curArea = -1;
				int overInArea = 0;
				for( int p = 0; p < censusOrigins.Num(); p++ )
				{
					const int a = censusAreas[p];
					if( a != curArea )
					{
						if( overInArea > 16 )
						{
							common->Printf( "rays: census area %i: %i more probes over a quarter\n", curArea, overInArea - 16 );
						}
						curArea = a;
						overInArea = 0;
					}
					R_LightGridRayCensusAdd( census, back[p] );
					if( back[p] / ( float )RAYBAKE_CENSUS_RAYS <= RAYBAKE_BACK_FACE_SHARE )
					{
						continue;
					}
					if( overInArea++ < 16 )
					{
						const idVec3& o = censusOrigins[p];
						common->Printf( "rays: census area %i: probe %i at ( %.1f %.1f %.1f ): %.1f %% of its rays on back faces, %.1f %% hit%s\n", a, censusIndexes[p], o.x, o.y, o.z,
										100.0f * back[p] / RAYBAKE_CENSUS_RAYS, 100.0f * hits[p] / RAYBAKE_CENSUS_RAYS, rayValid ? ": marked invalid" : "" );
					}
					if( rayValid )
					{
						tr.primaryWorld->portalAreas[a].lightGrid.lightGridPoints[censusIndexes[p]].valid = 0;
						rayInvalid[a].Append( censusIndexes[p] );
						census.marked++;
					}
				}
				if( overInArea > 16 )
				{
					common->Printf( "rays: census area %i: %i more probes over a quarter\n", curArea, overInArea - 16 );
				}
				if( rayValid && census.marked > 0 )
				{
					totalProcessedAreas = 0;
					totalProcessedProbes = 0;
					for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
					{
						const int validCount = tr.primaryWorld->portalAreas[a].lightGrid.CountValidGridPoints();
						if( validCount > 0 )
						{
							totalProcessedAreas++;
							totalProcessedProbes += validCount;
						}
					}
				}
			}
			census.ms += ( Sys_Microseconds() - censusStart ) * 0.001;
			stageTime = R_BakeStage( bake, BAKE_STAGE_BACKEND, stageTime );

			idVec3 tileDirs[LIGHTGRID_IRRADIANCE_SIZE * LIGHTGRID_IRRADIANCE_SIZE];
			for( int y = 0; y < LIGHTGRID_IRRADIANCE_SIZE; y++ )
			{
				for( int x = 0; x < LIGHTGRID_IRRADIANCE_SIZE; x++ )
				{
					const idVec2 octCoord = NormalizedOctCoord( x, y, LIGHTGRID_IRRADIANCE_SIZE );
					tileDirs[y * LIGHTGRID_IRRADIANCE_SIZE + x].FromOctahedral( octCoord );
				}
			}
			if( !R_RayBakeSetupCosineProject( bake->cosineTable, rayFace, tileDirs ) )
			{
				R_BakeEnd( true );
				return;
			}
			if( bounces > 1 && !rayNoShortcut && totalProcessedProbes > 0 )
			{
				if( !R_RayBakeAllocGpuBounce0( totalProcessedProbes ) )
				{
					R_BakeEnd( true );
					return;
				}
				common->Printf( "rays: GPU bounce-0 store: %i probes x %i floats = %.1f MB\n", totalProcessedProbes, LIGHTGRID_BOUNCE0_FLOATS,
								totalProcessedProbes * ( double )LIGHTGRID_BOUNCE0_FLOATS * sizeof( float ) / ( 1024.0 * 1024.0 ) );
			}
			stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );
		}
		else if( bounces > 1 && !rayNoShortcut && totalProcessedProbes > 0 )
		{
			bounce0Store = R_RayBakeBounce0Store( ( int64 )totalProcessedProbes * LIGHTGRID_BOUNCE0_FLOATS );
			if( bounce0Store == NULL )
			{
				common->Printf( "bakeLightGrids rays: no memory for the bounce-0 store ( %i probes )\n", totalProcessedProbes );
				R_BakeEnd( true );
				return;
			}
			common->Printf( "rays: the bounce-0 store: %i probes x %i floats = %.1f MB\n", totalProcessedProbes, LIGHTGRID_BOUNCE0_FLOATS,
							totalProcessedProbes * ( double )LIGHTGRID_BOUNCE0_FLOATS * sizeof( float ) / ( 1024.0 * 1024.0 ) );
		}
	}
	// ---- END TRACK J ----

	// turn vsync off for faster capturing of the probes
	r_swapInterval.SetInteger( 0 );	//puncho - concurrency RA2-04: R_BakeBegin saved it, R_BakeEnd restores it

	// turn off clear in between views so we keep the progress bar visible
	r_clear.SetInteger( 0 );	//puncho - concurrency RA2-04: R_BakeBegin saved it, R_BakeEnd restores it

	idLib::Printf( "----------------------------------\n" );
	idLib::Printf( "Processing %i light probes in %i areas for %i bounces\n", totalProcessedProbes, totalProcessedAreas, bounces );
	//common->Printf( "ETA %5.1f minutes\n\n", ( totalEnd - totalStart ) / ( 1000.0f * 60 ) );

	// ---- TRACK J ( WP-J28 ) ----
	idList<idList<halfFloat_t>, TAG_RENDER> prevBounceAtlases;
	idList<idList<halfFloat_t>, TAG_RENDER> baseFloorAtlases;
	if( bounces > 1 )
	{
		prevBounceAtlases.SetNum( tr.primaryWorld->NumAreas() );
	}
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J29 ): the bounces of one pass: the base ( setPass NULL, as before ) or one light set's ----
	int storeCapacity = totalProcessedProbes;
	// review Opus 3: the base pass's last atlases by area, held while sets are baked ( written with the sets files )
	idList<idList<halfFloat_t, TAG_RENDER>, TAG_RENDER> heldAtlases;
	idStrList heldNames;
	idList<idVec2i, TAG_RENDER> heldSizes;
	heldAtlases.SetNum( tr.primaryWorld->NumAreas() );
	heldNames.SetNum( tr.primaryWorld->NumAreas() );
	heldSizes.SetNum( tr.primaryWorld->NumAreas() );
	int rayProgressLastMs = Sys_Milliseconds();
	if( useRayGpuTiles )
	{
		// Carbon Minor 8: pause game thread & flush swapchain once before ray baking; keep tr.takingEnvprobe = false
		commonLocal.WaitGameThread();
		r_useScissor.SetBool( false );
		extern idCVar r_useParallelAddModels;
		extern idCVar r_useParallelAddShadows;
		extern idCVar r_useParallelAddLights;
		r_useParallelAddModels.SetBool( false );
		r_useParallelAddShadows.SetBool( false );
		r_useParallelAddLights.SetBool( false );
		tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );
		stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );
	}
	auto runBounces = [&]( lightSetPass_t* setPass )
	{
	if( setPass != NULL )
	{
		for( int a = 0; a < prevBounceAtlases.Num(); a++ )
		{
			prevBounceAtlases[a].Clear();
		}
	}
	// ---- END TRACK J ----
	for( int bounce = 0; bounce < bounces; bounce++ )
	{
		// ---- TRACK J ( WP-J7 ) ----
		// D5 is the last bounce's only: an earlier bounce has not seen the room yet
		bake->activeDirGain = ( bounce == bounces - 1 ) ? dirGain : 1.0f;
		// ---- END TRACK J ----
		// TRACK J ( WP-J29 ): a light set's tile is kept before D5 ( D5 is not linear: sets would not add up, J33 gate 10 )
		if( setPass != NULL )
		{
			bake->activeDirGain = 1.0f;
		}
		int rayTestBatches = 0;		// TRACK J ( WP-J33 ) part F: r_bakeRayTestFail's count of this bounce's batches
		// ---- TRACK J ( WP-J33 ): a later bounce by rays reads the bounce before's atlases; bounce 0 at raySub, later ones at 1 ----
		if( useRays )
		{
			if( bounce > 0 )
			{
				if( !R_RayBakeBounceSetup( tr.primaryWorld, prevBounceAtlases, rayBounceBC6H, setPass != NULL ) )
				{
					common->Error( "bakeLightGrids rays: the bounce could not be set up" );
				}
				rayParms.sub = 1;
				rayParms.shade = rayNoShortcut ? RAYBAKE_SHADE_FULL : RAYBAKE_SHADE_BOUNCE;
				rayParms.addBounce = rayNoShortcut;
			}
			else
			{
				rayParms.sub = raySub;
				rayParms.shade = RAYBAKE_SHADE_FULL;
				rayParms.addBounce = false;
			}
		}
		// ---- END TRACK J ----

		// Pillar 2 + Pillar 3 fast path: cross-area GPU cosine-sum tile projection & chunked trace
		if( useRayGpuTiles )
		{
			struct gpuProbeRef_t
			{
				int area;
				int gridIndex;
				int coordX;
				int coordY;
				int coordZ;
			};
			idList<idVec3, TAG_RENDER> passOrigins;
			idList<gpuProbeRef_t, TAG_RENDER> passRefs;
			idList<int, TAG_RENDER> areaFirstRef;
			idList<int, TAG_RENDER> areaCountRef;
			const int numAreas = tr.primaryWorld->NumAreas();
			areaFirstRef.SetNum( numAreas );
			areaCountRef.SetNum( numAreas );
			int activeAreas = 0;
			for( int a = 0; a < numAreas; a++ )
			{
				areaFirstRef[a] = passRefs.Num();
				areaCountRef[a] = 0;
				if( setPass != NULL && ( a >= setPass->counts.Num() || setPass->counts[a] == 0 ) )
				{
					continue;
				}
				const LightGrid& lg = tr.primaryWorld->portalAreas[a].lightGrid;
				if( lg.lightGridPoints.Num() == 0 )
				{
					continue;
				}
				const byte* mask = ( setPass != NULL ) ? setPass->masks[a].Ptr() : NULL;
				const int gs0 = 1;
				const int gs1 = lg.lightGridBounds[0];
				const int gs2 = lg.lightGridBounds[0] * lg.lightGridBounds[1];
				for( int i = 0; i < lg.lightGridBounds[0]; i++ )
				{
					for( int j = 0; j < lg.lightGridBounds[1]; j++ )
					{
						for( int k = 0; k < lg.lightGridBounds[2]; k++ )
						{
							const int idx = i * gs0 + j * gs1 + k * gs2;
							if( !lg.lightGridPoints[idx].valid )
							{
								continue;
							}
							if( mask != NULL && !mask[idx] )
							{
								continue;
							}
							passOrigins.Append( lg.lightGridPoints[idx].origin );
							gpuProbeRef_t refEntry;
							refEntry.area = a;
							refEntry.gridIndex = idx;
							refEntry.coordX = i;
							refEntry.coordY = j;
							refEntry.coordZ = k;
							passRefs.Append( refEntry );
							areaCountRef[a]++;
						}
					}
				}
				if( areaCountRef[a] > 0 )
				{
					activeAreas++;
				}
			}
			stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );

			if( passOrigins.Num() > 0 )
			{
				const int tileHalfs = LIGHTGRID_IRRADIANCE_SIZE * LIGHTGRID_IRRADIANCE_SIZE * 3;
				idList<halfFloat_t, TAG_RENDER> passTiles;
				passTiles.SetNum( passOrigins.Num() * tileHalfs );

				const int bounce0Mode = ( bounces > 1 && !rayNoShortcut )
											? ( ( bounce == 0 ) ? LIGHTGRID_BOUNCE0_STORE : LIGHTGRID_BOUNCE0_ADD )
											: LIGHTGRID_BOUNCE0_NONE;

				CommandlineProgressBar progressBar( passOrigins.Num(), sysWidth, sysHeight );
				if( setPass == NULL )
				{
					idLib::Printf( "Shooting %i grid probes across %i areas (bounce %i of %i)...\n", passOrigins.Num(), activeAreas, bounce + 1, bounces );
					progressBar.Start( false );
				}
				struct gpuProgressCtx_t
				{
					CommandlineProgressBar*	bar;
					int*					lastMs;
					bool					quiet;
				};
				gpuProgressCtx_t progressCtx;
				progressCtx.bar = ( setPass == NULL ) ? &progressBar : NULL;
				progressCtx.lastMs = &rayProgressLastMs;
				progressCtx.quiet = ( setPass != NULL );
				auto progressCb = []( int doneDelta, void* user )
				{
					gpuProgressCtx_t* ctx = ( gpuProgressCtx_t* )user;
					if( !ctx->quiet && ctx->bar != NULL )
					{
						ctx->bar->IncrementBatch( doneDelta, false );
					}
					const int nowMs = Sys_Milliseconds();
					if( ctx->lastMs != NULL && ( nowMs - *ctx->lastMs ) >= 1000 )
					{
						common->UpdateScreen( false );
						tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );
						*ctx->lastMs = Sys_Milliseconds();
					}
				};

				const int bounceStartMs = Sys_Milliseconds();
				const bool ok = R_RayBakeTraceTiles( passOrigins.Ptr(), passOrigins.Num(), rayParms, bounce0Mode, 0, bake->activeDirGain,
													 passTiles.Ptr(), &bake->nonFinitePixels, &rayTimes, &rayTestBatches, bounce + 1, progressCb, &progressCtx );
				stageTime = R_BakeStage( bake, BAKE_STAGE_BACKEND, stageTime );
				if( !ok )
				{
					common->Error( "bakeLightGrids rays: the trace failed" );
				}
				if( setPass == NULL )
				{
					common->Printf( "traced and projected bounce %i (%i probes across %i areas) in %5.2f seconds\n", bounce + 1, passOrigins.Num(), activeAreas, ( Sys_Milliseconds() - bounceStartMs ) * 0.001f );
				}

				if( setPass != NULL )
				{
					if( bounce == bounces - 1 )
					{
						// Pillar 3: feed flat GPU tiles directly into R_LightSetsTakeTile (no irradianceAtlas alloc/scatter)
						for( int p = 0; p < passRefs.Num(); p++ )
						{
							R_LightSetsTakeTile( setPass, passRefs[p].area, passRefs[p].gridIndex, passTiles.Ptr() + ( size_t )p * tileHalfs, lightSetWindow );
						}
						for( int a = 0; a < prevBounceAtlases.Num(); a++ )
						{
							prevBounceAtlases[a].Clear();
						}
					}
					else
					{
						// Carbon Minor 7: scatter active set tiles in-place over prebuilt baseFloorAtlases[a]
						for( int a = 0; a < numAreas; a++ )
						{
							const int cnt = areaCountRef[a];
							if( cnt == 0 )
							{
								continue;
							}
							const LightGrid& lg = tr.primaryWorld->portalAreas[a].lightGrid;
							const int atlasWidth = lg.lightGridBounds[0] * lg.lightGridBounds[2] * LIGHTGRID_IRRADIANCE_SIZE;
							const int gs0 = 1;
							const int gs1 = lg.lightGridBounds[0];
							if( bounce == 0 )
							{
								prevBounceAtlases[a] = baseFloorAtlases[a];
							}
							halfFloat_t* dstAtlas = prevBounceAtlases[a].Ptr();
							const int firstRef = areaFirstRef[a];
							for( int idx = 0; idx < cnt; idx++ )
							{
								const gpuProbeRef_t& r = passRefs[firstRef + idx];
								const halfFloat_t* srcTile = passTiles.Ptr() + ( size_t )( firstRef + idx ) * tileHalfs;
								const int tileX = ( r.coordX * gs0 + r.coordZ * gs1 ) * LIGHTGRID_IRRADIANCE_SIZE;
								const int tileY = r.coordY * LIGHTGRID_IRRADIANCE_SIZE;
								for( int y = 0; y < LIGHTGRID_IRRADIANCE_SIZE; y++ )
								{
									memcpy( dstAtlas + ( ( tileY + y ) * atlasWidth + tileX ) * 3,
											srcTile + ( y * LIGHTGRID_IRRADIANCE_SIZE ) * 3,
											LIGHTGRID_IRRADIANCE_SIZE * 3 * sizeof( halfFloat_t ) );
								}
							}
						}
					}
					stageTime = R_BakeStage( bake, BAKE_STAGE_WRITE, stageTime );
				}
				else
				{
					// Base pass: assemble per-area atlases, report mean abs change, store prevBounceAtlases or write/hold EXR
					for( int a = 0; a < numAreas; a++ )
					{
						const int cnt = areaCountRef[a];
						if( cnt == 0 )
						{
							continue;
						}
						portalArea_t* area = &tr.primaryWorld->portalAreas[a];
						const LightGrid& lg = area->lightGrid;
						const int gs0 = 1;
						const int gs1 = lg.lightGridBounds[0];
						const int gs2 = lg.lightGridBounds[0] * lg.lightGridBounds[1];
						const int atlasWidth = lg.lightGridBounds[0] * lg.lightGridBounds[2] * LIGHTGRID_IRRADIANCE_SIZE;
						const int atlasHeight = lg.lightGridBounds[1] * LIGHTGRID_IRRADIANCE_SIZE;
						const int totalHalfs = atlasWidth * atlasHeight * 3;

						idTempArray<halfFloat_t> irradianceAtlas( totalHalfs );
						memset( irradianceAtlas.Ptr(), 0, ( size_t )totalHalfs * sizeof( halfFloat_t ) );

						const int firstRef = areaFirstRef[a];
						for( int idx = 0; idx < cnt; idx++ )
						{
							const gpuProbeRef_t& r = passRefs[firstRef + idx];
							const halfFloat_t* srcTile = passTiles.Ptr() + ( size_t )( firstRef + idx ) * tileHalfs;
							const int tileX = ( r.coordX * gs0 + r.coordZ * gs1 ) * LIGHTGRID_IRRADIANCE_SIZE;
							const int tileY = r.coordY * LIGHTGRID_IRRADIANCE_SIZE;
							for( int y = 0; y < LIGHTGRID_IRRADIANCE_SIZE; y++ )
							{
								memcpy( irradianceAtlas.Ptr() + ( ( tileY + y ) * atlasWidth + tileX ) * 3,
										srcTile + ( y * LIGHTGRID_IRRADIANCE_SIZE ) * 3,
										LIGHTGRID_IRRADIANCE_SIZE * 3 * sizeof( halfFloat_t ) );
							}
						}

						if( bounces > 1 )
						{
							if( bounce > 0 && prevBounceAtlases[a].Num() == totalHalfs )
							{
								const halfFloat_t* prev = prevBounceAtlases[a].Ptr();
								const float* halfToFloat = bake->halfToFloat;
								const int border = lg.imageBorderSize;
								const int innerEnd = LIGHTGRID_IRRADIANCE_SIZE - border;
								double sumAbsDiff = 0.0;
								int64 channelCount = 0;

								for( int i = 0; i < lg.lightGridBounds[0]; i++ )
								{
									for( int j = 0; j < lg.lightGridBounds[1]; j++ )
									{
										for( int k = 0; k < lg.lightGridBounds[2]; k++ )
										{
											const lightGridPoint_t& pt = lg.lightGridPoints[i * gs0 + j * gs1 + k * gs2];
											if( !pt.valid )
											{
												continue;
											}
											const int tileX = ( i * gs0 + k * gs1 ) * LIGHTGRID_IRRADIANCE_SIZE;
											const int tileY = j * LIGHTGRID_IRRADIANCE_SIZE;
											for( int x = border; x < innerEnd; x++ )
											{
												for( int y = border; y < innerEnd; y++ )
												{
													const int base = ( ( tileY + y ) * atlasWidth + ( tileX + x ) ) * 3;
													for( int c = 0; c < 3; c++ )
													{
														const float curV = ( halfToFloat != NULL ) ? halfToFloat[irradianceAtlas[base + c]] : F16toF32( irradianceAtlas[base + c] );
														const float prvV = ( halfToFloat != NULL ) ? halfToFloat[prev[base + c]] : F16toF32( prev[base + c] );
														sumAbsDiff += idMath::Fabs( curV - prvV );
														channelCount++;
													}
												}
											}
										}
									}
								}
								common->Printf( "bounce %i area %i: mean abs change %.6f (%lld interior channels)%s\n",
												bounce + 1, a, ( channelCount > 0 ) ? ( sumAbsDiff / ( double )channelCount ) : 0.0, ( long long )channelCount,
												( bounce == bounces - 1 && dirGain > 1.0f ) ? va( " ( includes D5 at dirGain %.2f )", dirGain ) : "" );
							}

							if( bounce + 1 < bounces )
							{
								prevBounceAtlases[a].SetNum( totalHalfs );
								memcpy( prevBounceAtlases[a].Ptr(), irradianceAtlas.Ptr(), ( size_t )totalHalfs * sizeof( halfFloat_t ) );
							}
							else
							{
								prevBounceAtlases[a].Clear();
							}
						}

						filename.Format( "env/%s/area%i_lightgrid_amb.exr", baseName.c_str(), a );
						R_BakeImageName( filename );
						const bool rayIntermediate = ( !rayBounceBC6H && bounce + 1 < bounces );
						if( !rayIntermediate && setBake.sets.Num() > 0 )
						{
							heldAtlases[a].SetNum( totalHalfs );
							memcpy( heldAtlases[a].Ptr(), irradianceAtlas.Ptr(), ( size_t )totalHalfs * sizeof( halfFloat_t ) );
							heldNames[a] = filename;
							heldSizes[a].Set( atlasWidth, atlasHeight );
						}
						else if( !rayIntermediate )
						{
							R_WriteEXR( filename.c_str(), irradianceAtlas.Ptr(), 3, atlasWidth, atlasHeight, "fs_basepath" );
						}

						if( !rayIntermediate && setBake.sets.Num() == 0 && lg.irradianceImage != NULL )
						{
							idStr cacheName = lg.irradianceImage->GetName();
							idImage::GetGeneratedName( cacheName, TD_HDR_LIGHTPROBE, CF_2D );
							idStr cacheFile;
							idBinaryImage::GetGeneratedFileName( cacheFile, cacheName.c_str() );
							fileSystem->RemoveFile( cacheFile.c_str() );
						}
					}
					stageTime = R_BakeStage( bake, BAKE_STAGE_WRITE, stageTime );

					if( !( !rayBounceBC6H && bounce + 1 < bounces ) && setBake.sets.Num() == 0 )
					{
						tr.primaryWorld->LoadLightGridImages( true );
					}
					stageTime = R_BakeStage( bake, BAKE_STAGE_RELOAD, stageTime );
				}
			}
			continue;
		}
		for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
		{
			portalArea_t* area = &tr.primaryWorld->portalAreas[a];

			// ---- TRACK J ( WP-J29, review Opus 4 ): a light set's pass skips an area out of its reach first, and sets up no grid:
			// its masks index the points the base pass's last sweep left, which every sweep gives again ( 489 sweeps of the
			// whole map on mc_underground's sets, each printing four lines an area ) ----
			if( setPass != NULL && ( a >= setPass->counts.Num() || setPass->counts[a] == 0 ) )
			{
				continue;
			}
			if( setPass == NULL )
			{
			// ---- END TRACK J ----
			area->lightGrid.SetupLightGrid( area->globalBounds, tr.primaryWorld->mapName, tr.primaryWorld, areaGridSizes[a], a, tr.primaryWorld->NumAreas(), areaGridLimits[a], true );
			// ---- TRACK J ( WP-J33 ): rayValid's marks hold every bounce ( SetupLightGrid validates the points again ) ----
			if( useRays )
			{
				for( int m = 0; m < rayInvalid[a].Num(); m++ )
				{
					if( rayInvalid[a][m] < area->lightGrid.lightGridPoints.Num() )
					{
						area->lightGrid.lightGridPoints[rayInvalid[a][m]].valid = 0;
					}
				}
			}
			// ---- END TRACK J ----
			}	// TRACK J ( WP-J29 ): no setup in a set's pass

			stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );	//puncho - concurrency TB0

			//puncho - light-grid hints (P2 review): with r_lightGridAtlasEdgeRule on SetupLightGrid has already coarsened
			// the grid to fit, so only the rule's off position reaches this; drop the points so the file stores no
			// unbaked probes for the area, and the loaders skip its oversized bounds
			if( LightGridAtlasTooLarge( area->lightGrid.lightGridBounds, LIGHTGRID_IRRADIANCE_SIZE ) )
			{
				idLib::Warning( "light grid area %i refused: atlas exceeds %i (lg_refused 1)", a, MAX_LIGHTGRID_ATLAS_EDGE );
				area->lightGrid.lightGridPoints.Clear();
				continue;
			}

			int numGridPoints = area->lightGrid.CountValidGridPoints();
			if( numGridPoints == 0 )
			{
				continue;
			}
			// ---- TRACK J ( WP-J29 ): a light set's pass: the area's points in the set's reach, none: the area is skipped ----
			if( setPass != NULL )
			{
				numGridPoints = ( a < setPass->counts.Num() ) ? setPass->counts[a] : 0;
				if( numGridPoints == 0 )
				{
					continue;
				}
			}
			// ---- END TRACK J ----

			idLib::Printf( "Shooting %i grid probes in area %i...\n", numGridPoints, a );

			CommandlineProgressBar progressBar( numGridPoints, sysWidth, sysHeight );
			if( useRays )
			{
				const int progressNowMs = Sys_Milliseconds();
				const bool progressUpdate = ( progressNowMs - rayProgressLastMs ) >= 500;
				progressBar.Start( progressUpdate );
				if( progressUpdate )
				{
					rayProgressLastMs = Sys_Milliseconds();
				}
			}
			else
			{
				progressBar.Start( true );
			}

			stageTime = R_BakeStage( bake, BAKE_STAGE_PROGRESS, stageTime );	//puncho - concurrency TB0

			int	start = Sys_Milliseconds();

			int gridStep[3];

			gridStep[0] = 1;
			gridStep[1] = area->lightGrid.lightGridBounds[0];
			gridStep[2] = area->lightGrid.lightGridBounds[0] * area->lightGrid.lightGridBounds[1];

			int gridCoord[3];

			//--------------------------------------------
			// CAPTURE SCENE LIGHTING TO CUBEMAPS
			//--------------------------------------------

			// make sure the game / draw thread has completed
			commonLocal.WaitGameThread();

			// disable scissor, so we don't need to adjust all those rects
			r_useScissor.SetBool( false );

			// RB: this really sucks but prevents a crash I couldn't track down
			extern idCVar r_useParallelAddModels;
			extern idCVar r_useParallelAddShadows;
			extern idCVar r_useParallelAddLights;

			r_useParallelAddModels.SetBool( false );
			r_useParallelAddShadows.SetBool( false );
			r_useParallelAddLights.SetBool( false );

			stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );	//puncho - concurrency TB0

			// discard anything currently on the list (this triggers SwapBuffers)
			tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

			stageTime = R_BakeStage( bake, BAKE_STAGE_CLOSEOUT, stageTime );	//puncho - concurrency TB0

			tr.takingEnvprobe = true;

			//puncho - concurrency TB2: both lists idle; tr.lightGridJobs is empty at an area's start
			lightGridStream_t lgStream;
			lgStream.lists[0] = tr.envprobeJobList;
			lgStream.lists[1] = tr.envprobeJobList2;
			lgStream.first[0] = lgStream.first[1] = -1;
			lgStream.last[0] = lgStream.last[1] = 0;
			lgStream.current = 0;
			lgStream.batchFirst = tr.lightGridJobs.Num();

			// ---- TRACK J ( WP-J33 ): the same jobs in the same order, their faces by rays ----
			if( useRays )
			{
				rayAreaBounce_t ab;
				ab.bounce = bounce;
				ab.store = bounce0Store;
				ab.areaFirst = &areaStoreFirst[a];
				ab.areaCount = &areaStoreCount[a];
				ab.storeNext = &census.storeNext;
				ab.storeCapacity = storeCapacity;		// TRACK J ( WP-J29 ): the pass's probes
				ab.rayValid = rayValid;
				ab.invalid = &rayInvalid[a];
				ab.census = &census;
				ab.areaNum = a;
				ab.testBatches = &rayTestBatches;
				ab.probeMask = ( setPass != NULL ) ? setPass->masks[a].Ptr() : NULL;		// TRACK J ( WP-J29 )
				ab.progressLastMs = &rayProgressLastMs;
				R_LightGridRayArea( area, gridStep, lgStream, bake, streamJobs, numThreads, rayParms, progressBar, rayTimes, stageTime, ab );
			}
			else
			// ---- END TRACK J ----
			for( int i = 0; i < area->lightGrid.lightGridBounds[0]; i += 1 )
			{
				for( int j = 0; j < area->lightGrid.lightGridBounds[1]; j += 1 )
				{
					for( int k = 0; k < area->lightGrid.lightGridBounds[2]; k += 1 )
					{
						gridCoord[0] = i;
						gridCoord[1] = j;
						gridCoord[2] = k;

						lightGridPoint_t* gridPoint = &area->lightGrid.lightGridPoints[ gridCoord[0] * gridStep[0] + gridCoord[1] * gridStep[1] + gridCoord[2] * gridStep[2] ];
						if( !gridPoint->valid )
						{
							//progressBar.Increment();
							continue;
						}

						calcLightGridPointParms_t* jobParms = new calcLightGridPointParms_t;
						//puncho - concurrency RA2-01: zeroed and listed before its faces are read back, so that
						// R_FreeLightGridJobs finds whatever an error leaves in it ( the parms are plain data )
						memset( jobParms, 0, sizeof( *jobParms ) );
						tr.lightGridJobs.Append( jobParms );
						jobParms->gridCoord[0] = i;
						jobParms->gridCoord[1] = j;
						jobParms->gridCoord[2] = k;

						for( int side = 0; side < 6; side++ )
						{
							ref = primary.renderView;

							ref.rdflags = RDF_IRRADIANCE;
							if( bounce == 0 )
							{
								ref.rdflags |= RDF_NOAMBIENT;
							}

							//puncho - concurrency TB3a: the capture is not shown; the backend skips its preview blits
							if( noPreviewBlit )
							{
								ref.rdflags |= RDF_BAKE_NODISPLAY;
							}

							ref.fov_x = ref.fov_y = 90;

							ref.vieworg = gridPoint->origin;
							ref.viewaxis = tr.cubeAxis[ side ];

							// discard anything currently on the list
							//tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

							// build commands to render the scene
							tr.primaryWorld->RenderScene( &ref );

							stageTime = R_BakeStage( bake, BAKE_STAGE_FRONTEND, stageTime );	//puncho - concurrency TB0

							// finish off these commands
							const emptyCommand_t* cmd = tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

							stageTime = R_BakeStage( bake, BAKE_STAGE_CLOSEOUT, stageTime );	//puncho - concurrency TB0

							// issue the commands to the GPU
							tr.RenderCommandBuffers( cmd );

							stageTime = R_BakeStage( bake, BAKE_STAGE_BACKEND, stageTime );	//puncho - concurrency TB0

							// discard anything currently on the list (this triggers SwapBuffers)
							tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

							stageTime = R_BakeStage( bake, BAKE_STAGE_CLOSEOUT, stageTime );	//puncho - concurrency TB0

							// make sure that all frames have finished rendering
							//deviceManager->GetDevice()->waitForIdle();

							byte* floatRGB16F = NULL;
#if 0
							// this probe fails in game/admin.map
							if( a == 5 && tr.lightGridJobs.Num() == 17 && side == 4 )
							{
								idLib::Printf( "debugging shitty capture\n" );
							}
#endif
							//puncho start - concurrency TB3a: the face is copied now and read with the probe's other five
							// after the last, into the same buffers in the same order ( R_MapCaptureFacesRGB16F )
							if( sixFaceReadback )
							{
								R_CopyCaptureFaceRGB16F( deviceManager->GetDevice(), globalImages->envprobeHDRImage->GetTextureHandle(), nvrhi::ResourceStates::RenderTarget, side );
							}
							else	// the default: today's readback, one wait a face ( timed by the bake: RA2-06 )
							//puncho end
							//bool validCapture =
							R_ReadPixelsRGB16FInBake( deviceManager->GetDevice(), &backEnd.GetCommonPasses(), globalImages->envprobeHDRImage->GetTextureHandle() , nvrhi::ResourceStates::RenderTarget, &floatRGB16F, captureSize, captureSize, bake );

							stageTime = Sys_Microseconds();	//puncho - concurrency TB0: the readback timed its own wait and convert

							// release all in-flight references to the render targets
							//deviceManager->GetDevice()->runGarbageCollection();
#if 0
							if( !validCapture )
							{
								idStr testName;
								testName.Format( "env/test/area%i_envprobe_%i_side_%i.exr", a, tr.lightGridJobs.Num(), side );
								R_WriteEXR( testName, floatRGB16F, 3, captureSize, captureSize, "fs_basepath" );
							}
#endif

							jobParms->radiance[ side ] = floatRGB16F;
						}

						//puncho start - concurrency TB3a: the six faces' maps and conversions, timed inside as readback
						if( sixFaceReadback )
						{
							R_MapCaptureFacesRGB16F( deviceManager->GetDevice(), jobParms->radiance, captureSize, captureSize );
							stageTime = Sys_Microseconds();
						}
						//puncho end

						//puncho start - concurrency TB2: a full batch goes to its list, and the other list's batch is
						// waited for and its faces freed before the capture goes on
						if( streamJobs && tr.lightGridJobs.Num() - lgStream.batchFirst >= LIGHTGRID_STREAM_BATCH )
						{
							R_LightGridStreamSubmit( lgStream, bake, numThreads );
							stageTime = R_BakeStage( bake, BAKE_STAGE_JOB_WAIT, stageTime );
						}
						//puncho end

						tr.takingEnvprobe = false;
						progressBar.Increment( true );
						tr.takingEnvprobe = true;

						stageTime = R_BakeStage( bake, BAKE_STAGE_PROGRESS, stageTime );	//puncho - concurrency TB0
					}
				}
			}

			int	end = Sys_Milliseconds();

			tr.takingEnvprobe = false;

			//puncho - concurrency D15: back to what they were before the bake, not to true
			R_BakeRestoreCaptureSwitches( bake );

			common->Printf( "captured light grid radiance for area %i in %5.1f seconds\n\n", a, ( end - start ) * 0.001f );

			//--------------------------------------------
			// GENERATE IRRADIANCE
			//--------------------------------------------

			if( !useThreads )
			{
				progressBar.Reset( tr.lightGridJobs.Num() );
				progressBar.Start();
			}

			start = Sys_Milliseconds();

			//puncho start - concurrency TB2: the last, partial batch, then both lists retired, the older batch first;
			// after this every job of the area has run and every face is freed, and the loops below only assemble
			if( streamJobs )
			{
				R_LightGridStreamSubmit( lgStream, bake, numThreads );
				R_LightGridStreamRetire( lgStream, lgStream.current ^ 1 );
				R_LightGridStreamRetire( lgStream, lgStream.current );
			}
			//puncho end

			for( int j = streamJobs ? tr.lightGridJobs.Num() : 0; j < tr.lightGridJobs.Num(); j++ )	//puncho - TB2: streamed jobs are prepared
			{
				calcLightGridPointParms_t* jobParms = tr.lightGridJobs[ j ];

				R_PrepareLightGridJob( jobParms, bake );	//puncho - concurrency TB1/TB2

				if( !useThreads )
				{
					CalculateLightGridPointJob( jobParms );
					progressBar.Increment( true );
				}
			}

			stageTime = R_BakeStage( bake, BAKE_STAGE_JOB_WAIT, stageTime );	//puncho - concurrency TB0

			if( useThreads && !streamJobs )	//puncho - concurrency TB2: bakeLightGrids -exactStream, today's path
			{
				idLib::Printf( "Processing probes on all available cores... Please wait.\n" );
				common->UpdateScreen( false );
				common->UpdateScreen( false );

				stageTime = R_BakeStage( bake, BAKE_STAGE_PROGRESS, stageTime );	//puncho - concurrency TB0

				//puncho start - concurrency D18: the list reserves ENVPROBE_JOBLIST_MAX_JOBS jobs, so an area with more
				// probes goes in chunks of at most that many, each submitted and waited for; the jobs are independent
				// and keep their order, so the output is the same
				for( int first = 0; first < tr.lightGridJobs.Num(); first += ENVPROBE_JOBLIST_MAX_JOBS )
				{
					const int last = Min( first + ENVPROBE_JOBLIST_MAX_JOBS, tr.lightGridJobs.Num() );
					for( int j = first; j < last; j++ )
					{
						tr.envprobeJobList->AddJob( ( jobRun_t )CalculateLightGridPointJob, tr.lightGridJobs[ j ] );
					}

					//tr.envprobeJobList->Submit();
					tr.envprobeJobList->Submit( NULL, numThreads );
					tr.envprobeJobList->Wait();
				}
				//puncho end
			}

			stageTime = R_BakeStage( bake, BAKE_STAGE_JOB_WAIT, stageTime );	//puncho - concurrency TB0

			int atlasWidth = area->lightGrid.lightGridBounds[0] * area->lightGrid.lightGridBounds[2] * LIGHTGRID_IRRADIANCE_SIZE;
			int atlasHeight = area->lightGrid.lightGridBounds[1] * LIGHTGRID_IRRADIANCE_SIZE;

			idTempArray<halfFloat_t> irradianceAtlas( atlasWidth * atlasHeight * 3 );

			// fill everything with solid black
			for( int i = 0; i < ( atlasWidth * atlasHeight ); i++ )
			{
				irradianceAtlas[i * 3 + 0] = F32toF16( 0.0f );
				irradianceAtlas[i * 3 + 1] = F32toF16( 0.0f );
				irradianceAtlas[i * 3 + 2] = F32toF16( 0.0f );
			}
			// ---- TRACK J ( WP-J29 ): in a light set's pass a valid probe outside the reach holds the valid floor, not black: the
			// next bounce's grid read ( lightgrid_bounce.cs ) takes a black corner for a wall and gives its share to the lit
			// corners, which would carry the set's light outward ( Neon's design read 1 ) ----
			if( setPass != NULL )
			{
				const halfFloat_t floorHalf = F32toF16( LIGHTGRID_VALID_FLOOR );
				for( int p = 0; p < area->lightGrid.lightGridPoints.Num(); p++ )
				{
					if( !area->lightGrid.lightGridPoints[p].valid || setPass->masks[a][p] )
					{
						continue;
					}
					const int pi = p % gridStep[1];
					const int pj = ( p / gridStep[1] ) % area->lightGrid.lightGridBounds[1];
					const int pk = p / gridStep[2];
					for( int y = 0; y < LIGHTGRID_IRRADIANCE_SIZE; y++ )
					{
						for( int x = 0; x < LIGHTGRID_IRRADIANCE_SIZE; x++ )
						{
							const int xx = x + ( pi * gridStep[0] + pk * gridStep[1] ) * LIGHTGRID_IRRADIANCE_SIZE;
							const int yy = y + pj * LIGHTGRID_IRRADIANCE_SIZE;
							for( int c = 0; c < 3; c++ )
							{
								irradianceAtlas[( yy * atlasWidth + xx ) * 3 + c] = floorHalf;
							}
						}
					}
				}
			}
			// ---- END TRACK J ----

			for( int j = 0; j < tr.lightGridJobs.Num(); j++ )
			{
				calcLightGridPointParms_t* job = tr.lightGridJobs[ j ];

				// TRACK J ( WP-J29 ): a light set's last bounce: the probe's tile ( before D5 ) as order-2 harmonics, 9 a channel
				if( setPass != NULL && bounce == bounces - 1 )
				{
					R_LightSetsTakeTile( setPass, a, job->gridCoord[0] * gridStep[0] + job->gridCoord[1] * gridStep[1] + job->gridCoord[2] * gridStep[2], job->outBuffer, lightSetWindow );
				}

				for( int x = 0; x < LIGHTGRID_IRRADIANCE_SIZE; x++ )
				{
					for( int y = 0; y < LIGHTGRID_IRRADIANCE_SIZE; y++ )
					{
						int xx = x + ( job->gridCoord[0] * gridStep[0] + job->gridCoord[2] * gridStep[1] ) * LIGHTGRID_IRRADIANCE_SIZE;
						int yy = y + job->gridCoord[1] * LIGHTGRID_IRRADIANCE_SIZE;

						irradianceAtlas[( yy * atlasWidth + xx ) * 3 + 0] = job->outBuffer[( y * LIGHTGRID_IRRADIANCE_SIZE + x ) * 3 + 0];
						irradianceAtlas[( yy * atlasWidth + xx ) * 3 + 1] = job->outBuffer[( y * LIGHTGRID_IRRADIANCE_SIZE + x ) * 3 + 1];
						irradianceAtlas[( yy * atlasWidth + xx ) * 3 + 2] = job->outBuffer[( y * LIGHTGRID_IRRADIANCE_SIZE + x ) * 3 + 2];
					}
				}

				// backup SH L4 data
#if STORE_LIGHTGRID_SHDATA
				lightGridPoint_t* gridPoint = &area->lightGrid.lightGridPoints[ job->gridCoord[0] * gridStep[0] + job->gridCoord[1] * gridStep[1] + job->gridCoord[2] * gridStep[2] ];
				for( int i = 0; i < shSize( 4 ); i++ )
				{
					gridPoint->shRadiance[i] = job->shRadiance[i];
				}
#endif

				for( int i = 0; i < 6; i++ )
				{
					if( job->radiance[i] )
					{
						Mem_Free( job->radiance[i] );
					}
				}

				Mem_Free( job->outBuffer );

				delete job;
				tr.lightGridJobs[ j ] = NULL;	//puncho - concurrency RA2-01: R_FreeLightGridJobs skips it if an error follows
			}

			// ---- TRACK J ( WP-J28 ) ----
			if( bounces > 1 )
			{
				const int totalHalfs = atlasWidth * atlasHeight * 3;
				if( bounce > 0 && prevBounceAtlases[a].Num() == totalHalfs )
				{
					const halfFloat_t* prev = prevBounceAtlases[a].Ptr();
					const float* halfToFloat = bake->halfToFloat;
					const int border = area->lightGrid.imageBorderSize;
					const int innerEnd = LIGHTGRID_IRRADIANCE_SIZE - border;
					double sumAbsDiff = 0.0;
					int64 channelCount = 0;

					for( int i = 0; i < area->lightGrid.lightGridBounds[0]; i++ )
					{
						for( int j = 0; j < area->lightGrid.lightGridBounds[1]; j++ )
						{
							for( int k = 0; k < area->lightGrid.lightGridBounds[2]; k++ )
							{
								const lightGridPoint_t& pt = area->lightGrid.lightGridPoints[i * gridStep[0] + j * gridStep[1] + k * gridStep[2]];
								if( !pt.valid )
								{
									continue;
								}
								const int tileX = ( i * gridStep[0] + k * gridStep[1] ) * LIGHTGRID_IRRADIANCE_SIZE;
								const int tileY = j * LIGHTGRID_IRRADIANCE_SIZE;
								for( int x = border; x < innerEnd; x++ )
								{
									for( int y = border; y < innerEnd; y++ )
									{
										const int base = ( ( tileY + y ) * atlasWidth + ( tileX + x ) ) * 3;
										for( int c = 0; c < 3; c++ )
										{
											const float curV = ( halfToFloat != NULL ) ? halfToFloat[irradianceAtlas[base + c]] : F16toF32( irradianceAtlas[base + c] );
											const float prvV = ( halfToFloat != NULL ) ? halfToFloat[prev[base + c]] : F16toF32( prev[base + c] );
											sumAbsDiff += idMath::Fabs( curV - prvV );
											channelCount++;
										}
									}
								}
							}
						}
					}

					common->Printf( "bounce %i area %i: mean abs change %.6f (%lld interior channels)%s\n",
									bounce + 1, a, ( channelCount > 0 ) ? ( sumAbsDiff / ( double )channelCount ) : 0.0, ( long long )channelCount,
									( bounce == bounces - 1 && dirGain > 1.0f ) ? va( " ( includes D5 at dirGain %.2f )", dirGain ) : "" );
				}

				if( bounce + 1 < bounces )
				{
					prevBounceAtlases[a].SetNum( totalHalfs );
					memcpy( prevBounceAtlases[a].Ptr(), irradianceAtlas.Ptr(), totalHalfs * sizeof( halfFloat_t ) );
				}
				else
				{
					prevBounceAtlases[a].Clear();
				}
			}
			// ---- END TRACK J ----
			filename.Format( "env/%s/area%i_lightgrid_amb.exr", baseName.c_str(), a );
			R_BakeImageName( filename );

			// TRACK J ( WP-J33, review stage 1, Neon N7 ): a ray bake's later bounce reads the bounce before from memory
			// ( prevBounceAtlases ), not from the file or the loaded atlas, so its intermediate bounces write no file and
			// reload nothing ( rayBounceBC6H reads the loaded atlas: it keeps both ); the last bounce writes as before
			const bool rayIntermediate = ( useRays && !rayBounceBC6H && bounce + 1 < bounces ) || setPass != NULL;	// TRACK J ( WP-J29 ): a set's pass writes no atlas
			// ---- TRACK J ( WP-J29, review Opus 3 ): with light sets the base's last atlases are held and written after the last
			// set pass, with the sets files and the .lightgrid: a stop in a set pass leaves the bake before whole ----
			if( !rayIntermediate && setBake.sets.Num() > 0 )
			{
				heldAtlases[a].SetNum( atlasWidth * atlasHeight * 3 );
				memcpy( heldAtlases[a].Ptr(), irradianceAtlas.Ptr(), heldAtlases[a].Num() * sizeof( halfFloat_t ) );
				heldNames[a] = filename;
				heldSizes[a].Set( atlasWidth, atlasHeight );
			}
			else if( !rayIntermediate )		// ---- END TRACK J ----
			{
				R_WriteEXR( filename.c_str(), irradianceAtlas.Ptr(), 3, atlasWidth, atlasHeight, "fs_basepath" );
			}

			// ---- TRACK J ( WP-J28 ) ----
			// the image cache takes a cached atlas whose recorded source time equals the new file's to the second, so the
			// next bounce of a small map ( a bounce in a second or two ) reloaded the atlas the bounce before had read and
			// bounce 3 repeated bounce 2. The cached copy goes, so the reload below reads this bounce's file
			if( !rayIntermediate && setBake.sets.Num() == 0 && area->lightGrid.irradianceImage != NULL )	// TRACK J ( WP-J29 ): held ones at the write
			{
				idStr cacheName = area->lightGrid.irradianceImage->GetName();
				idImage::GetGeneratedName( cacheName, TD_HDR_LIGHTPROBE, CF_2D );
				idStr cacheFile;
				idBinaryImage::GetGeneratedFileName( cacheFile, cacheName.c_str() );
				fileSystem->RemoveFile( cacheFile.c_str() );
			}
			// ---- END TRACK J ----

			tr.lightGridJobs.Clear();

			stageTime = R_BakeStage( bake, BAKE_STAGE_WRITE, stageTime );	//puncho - concurrency TB0

			end = Sys_Milliseconds();

			common->Printf( "computed light grid irradiance for area %i in %5.1f seconds\n\n", a, ( end - start ) * 0.001f );
		}

		// ---- TRACK J ( WP-J28 ) ----
		// the atlases were just written: reload every one of them, not only the ones that are not loaded yet
		// ( WP-J33 review stage 1, Neon N7: not after a ray bake's intermediate bounce, which wrote none )
		if( !( useRays && !rayBounceBC6H && bounce + 1 < bounces ) && setPass == NULL && setBake.sets.Num() == 0 )	// TRACK J ( WP-J29 ): nor reloads any; with sets after them ( Opus 3 )
		{
			tr.primaryWorld->LoadLightGridImages( true );
		}
		// ---- END TRACK J ----

		stageTime = R_BakeStage( bake, BAKE_STAGE_RELOAD, stageTime );	//puncho - concurrency TB0
	}
	};	// TRACK J ( WP-J29 ): runBounces
	runBounces( NULL );

	// ---- TRACK J ( WP-J29 ): each light set alone, by rays, at its reference strength, within its reach ----
	if( setBake.sets.Num() > 0 )
	{
		// Carbon Minor 7: prebuild per-area base floor atlases once (0 on invalid, floorHalf on valid)
		if( useRayGpuTiles && bounces > 1 )
		{
			const int numAreas = tr.primaryWorld->NumAreas();
			baseFloorAtlases.SetNum( numAreas );
			const halfFloat_t floorHalf = F32toF16( LIGHTGRID_VALID_FLOOR );
			for( int a = 0; a < numAreas; a++ )
			{
				const LightGrid& lg = tr.primaryWorld->portalAreas[a].lightGrid;
				if( lg.lightGridPoints.Num() == 0 )
				{
					continue;
				}
				const int atlasWidth = lg.lightGridBounds[0] * lg.lightGridBounds[2] * LIGHTGRID_IRRADIANCE_SIZE;
				const int atlasHeight = lg.lightGridBounds[1] * LIGHTGRID_IRRADIANCE_SIZE;
				const int gs0 = 1;
				const int gs1 = lg.lightGridBounds[0];
				const int gs2 = lg.lightGridBounds[0] * lg.lightGridBounds[1];
				baseFloorAtlases[a].SetNum( atlasWidth * atlasHeight * 3 );
				memset( baseFloorAtlases[a].Ptr(), 0, ( size_t )baseFloorAtlases[a].Num() * sizeof( halfFloat_t ) );
				halfFloat_t* dst = baseFloorAtlases[a].Ptr();
				for( int p = 0; p < lg.lightGridPoints.Num(); p++ )
				{
					if( !lg.lightGridPoints[p].valid )
					{
						continue;
					}
					const int pi = p % gs1;
					const int pj = ( p / gs1 ) % lg.lightGridBounds[1];
					const int pk = p / gs2;
					const int tileX = ( pi * gs0 + pk * gs1 ) * LIGHTGRID_IRRADIANCE_SIZE;
					const int tileY = pj * LIGHTGRID_IRRADIANCE_SIZE;
					for( int y = 0; y < LIGHTGRID_IRRADIANCE_SIZE; y++ )
					{
						halfFloat_t* row = dst + ( ( tileY + y ) * atlasWidth + tileX ) * 3;
						for( int k = 0; k < LIGHTGRID_IRRADIANCE_SIZE * 3; k++ )
						{
							row[k] = floorHalf;
						}
					}
				}
			}
			stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );
		}

		const int setStart = Sys_Milliseconds();
		int filterReused = 0;
		int filterRebuilt = 0;
		for( int s = 0; s < setBake.sets.Num(); s++ )
		{
			lightSetPass_t pass;
			if( !R_LightSetsPassBegin( tr.primaryWorld, setBake, s, pass ) )
			{
				continue;		// no probe in its reach
			}
			rayBakeLightFilter_t setFilter;
			setFilter.lightDefs = &setBake.sets[s].lights;
			setFilter.lightsOnly = true;
			setFilter.reference = true;
			setFilter.quiet = true;
			// Pillar 1: fast light-filter update reusing BLAS/TLAS/materials/texture table; fallback passes preloadAllLightImages=true
			if( R_RayBakeSetLightFilter( tr.primaryWorld, primary.renderView, &setFilter ) )
			{
				filterReused++;
			}
			else
			{
				filterRebuilt++;
				if( !R_RayBakeBuildScene( tr.primaryWorld, primary.renderView, false, &setFilter, !rayNoFilter, !rayNoSky, !raySeeClosedPortals, raySeeWorldBackFaces ? 0 : rayWorldBackAll ? 2 : 1, true ) )
				{
					common->Error( "bakeLightGrids rays: light set %i's scene could not be built", s );
				}
				if( useRayGpuTiles )
				{
					idVec3 tileDirs[LIGHTGRID_IRRADIANCE_SIZE * LIGHTGRID_IRRADIANCE_SIZE];
					for( int y = 0; y < LIGHTGRID_IRRADIANCE_SIZE; y++ )
					{
						for( int x = 0; x < LIGHTGRID_IRRADIANCE_SIZE; x++ )
						{
							tileDirs[y * LIGHTGRID_IRRADIANCE_SIZE + x].FromOctahedral( NormalizedOctCoord( x, y, LIGHTGRID_IRRADIANCE_SIZE ) );
						}
					}
					if( !R_RayBakeSetupCosineProject( bake->cosineTable, rayFace, tileDirs ) )
					{
						common->Error( "bakeLightGrids rays: cosine projection setup failed after scene rebuild on light set %i", s );
					}
				}
			}
			stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );
			for( int a = 0; a < areaStoreFirst.Num(); a++ )
			{
				areaStoreFirst[a] = -1;
				areaStoreCount[a] = 0;
			}
			census.storeNext = 0;
			storeCapacity = pass.numProbes;
			bounce0Store = NULL;
			if( bounces > 1 && !rayNoShortcut )
			{
				if( useRayGpuTiles )
				{
					if( !R_RayBakeAllocGpuBounce0( pass.numProbes ) )
					{
						common->Error( "bakeLightGrids rays: no GPU memory for light set %i's bounce-0 store ( %i probes )", s, pass.numProbes );
					}
				}
				else
				{
					bounce0Store = R_RayBakeBounce0Store( ( int64 )pass.numProbes * LIGHTGRID_BOUNCE0_FLOATS );
					if( bounce0Store == NULL )
					{
						common->Error( "bakeLightGrids rays: no memory for light set %i's bounce-0 store ( %i probes )", s, pass.numProbes );
					}
				}
			}
			if( !useRayGpuTiles )
			{
				const idRenderLightLocal* first = tr.primaryWorld->lightDefs[setBake.sets[s].lights[0]];
				common->Printf( "light set %i of %i ( key %08x, %i lights, the first #%i %s at ( %.0f %.0f %.0f ) ): %i probes in %i areas\n", s + 1, setBake.sets.Num(), ( unsigned int )setBake.sets[s].key,
								setBake.sets[s].lights.Num(), setBake.sets[s].lights[0], first->lightShader->GetName(), first->parms.origin.x, first->parms.origin.y, first->parms.origin.z, pass.numProbes, pass.numAreas );
			}
			else if( ( s % 10 ) == 0 || s + 1 == setBake.sets.Num() )
			{
				common->Printf( "light sets: baking %i / %i (%.1fs elapsed)...\n", s + 1, setBake.sets.Num(), ( Sys_Milliseconds() - setStart ) * 0.001f );
			}
			runBounces( &pass );
			R_LightSetsPassEnd( setBake, s, pass );

			if( useRayGpuTiles )
			{
				const int nowMs = Sys_Milliseconds();
				if( ( nowMs - rayProgressLastMs ) >= 1000 )
				{
					common->UpdateScreen( false );
					tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );
					rayProgressLastMs = Sys_Milliseconds();
				}
			}
		}
		baseFloorAtlases.Clear();
		R_RayBakeBounce0Store( 0 );
		bounce0Store = NULL;		// review Qwen A4: the store just freed
		common->Printf( "light sets: %i sets baked in %5.1f seconds (scene reused %i, rebuilt %i)\n", setBake.sets.Num(), ( Sys_Milliseconds() - setStart ) * 0.001f, filterReused, filterRebuilt );
		// review Opus 3: the files together after the last set pass. Carbon's review of the fixes 8, Neon's read of them 1: each
		// under a temporary name first, every write checked ( an atlas's encode error reported, not raised ), then renamed into
		// place, the .lightgrid last and only when every other file was; the world takes the new sets only then ( the sets before
		// are kept aside: the files and the .lightgrid's block are written from the new ones )
		lightSetsWorld_t* setsBefore = R_LightSetsDetach( tr.primaryWorld );
		R_LightSetsInstall( tr.primaryWorld, setBake );
		idStrList staged;		// final names, each written as "<name>.tmp"; the .lightgrid as gridStaged
		bool written = R_LightSetsWriteStaged( tr.primaryWorld, baseName.c_str(), staged );
		r_writeEXRReport = true;
		for( int a = 0; a < heldAtlases.Num() && written; a++ )
		{
			if( heldAtlases[a].Num() == 0 )
			{
				continue;
			}
			staged.Append( heldNames[a] );
			R_WriteEXR( va( "%s.tmp", heldNames[a].c_str() ), heldAtlases[a].Ptr(), 3, heldSizes[a].x, heldSizes[a].y, "fs_basepath" );
			written = r_writeEXROk;
			heldAtlases[a].Clear();
		}
		r_writeEXRReport = false;
		const idStr gridStaged = va( "%s_lightsetstmp", baseName.c_str() );		// WriteLightGridsToFile sets the extension
		const idStr gridStagedFile = va( "%s.%s", gridStaged.c_str(), LGRID_FILE_EXT );
		if( written )
		{
			tr.primaryWorld->WriteLightGridsToFile( gridStaged.c_str() );
			written = lightGridWriteOk;
		}
		int renamed = 0;		// staged's files renamed into place, in order; none after the first that fails
		while( written && renamed < staged.Num() && fileSystem->RenameFile( va( "%s.tmp", staged[renamed].c_str() ), staged[renamed].c_str(), "fs_basepath" ) )
		{
			renamed++;
		}
		const bool gridRenamed = written && renamed == staged.Num() && fileSystem->RenameFile( gridStagedFile.c_str(), va( "%s.%s", baseName.c_str(), LGRID_FILE_EXT ), "fs_basepath" );
		if( !gridRenamed )
		{
			for( int i = renamed; i < staged.Num(); i++ )
			{
				fileSystem->RemoveFile( va( "%s.tmp", staged[i].c_str() ) );
			}
			fileSystem->RemoveFile( gridStagedFile.c_str() );
		}
		// caches a new file makes stale: the atlases' image caches ( WP-J28's reason, above ) and the .lightgrid's binary cache,
		// removed whatever renamed; the sets files of areas without sets now only with the new .lightgrid
		for( int a = 0; a < heldNames.Num(); a++ )
		{
			const idImage* image = tr.primaryWorld->portalAreas[a].lightGrid.irradianceImage;
			if( heldNames[a].Length() > 0 && image != NULL )
			{
				idStr cacheName = image->GetName();
				idImage::GetGeneratedName( cacheName, TD_HDR_LIGHTPROBE, CF_2D );
				idStr cacheFile;
				idBinaryImage::GetGeneratedFileName( cacheFile, cacheName.c_str() );
				fileSystem->RemoveFile( cacheFile.c_str() );
			}
		}
		idStrStatic< MAX_OSPATH > gridCache = baseName.c_str();
		gridCache.Insert( "generated/", 0 );
		gridCache.SetFileExtension( LGRID_BINARYFILE_EXT );
		fileSystem->RemoveFile( gridCache.c_str() );
		if( !gridRenamed )
		{
			R_LightSetsCommit( tr.primaryWorld, setsBefore, false );
			if( !written )
			{
				common->Error( "bakeLightGrids: a file of the bake with light sets could not be written in full; the files before are kept, and none of this bake's is ( load the map again )" );
			}
			common->Error( "bakeLightGrids: %i of this bake's %i files were renamed into place before one could not be ( the warning above names it ); the .lightgrid is the one before: bake again", renamed, staged.Num() + 1 );
		}
		R_LightSetsCommit( tr.primaryWorld, setsBefore, true );
		R_LightSetsRemoveStale( tr.primaryWorld, baseName.c_str() );
		tr.primaryWorld->LoadLightGridImages( true );
	}
	else
	{
		// none: the world's sets go, and their files
		R_LightSetsInstall( tr.primaryWorld, setBake );
		R_LightSetsRemoveStale( tr.primaryWorld, baseName.c_str() );
	}
	if( useRayGpuTiles )
	{
		R_BakeRestoreCaptureSwitches( bake );
	}
	// ---- END TRACK J ----

	int totalEnd = Sys_Milliseconds();

	// everything went ok so let's save the configurations to disc
	// so we can load the texture atlases with the correct subdivisions next time
	if( setBake.sets.Num() == 0 )		// TRACK J ( WP-J29 ): with sets, written and renamed into place above ( Carbon's review of the fixes 8 )
	{
		filename.Format( "%s.lightgrid", baseName.c_str() );
		tr.primaryWorld->WriteLightGridsToFile( filename );
	}

	stageTime = R_BakeStage( bake, BAKE_STAGE_WRITE, stageTime );	//puncho - concurrency TB0

	idLib::Printf( "----------------------------------\n" );
	idLib::Printf( "Processed %i light probes in %i areas\n", totalProcessedProbes, totalProcessedAreas );
	common->Printf( "Baked light grid irradiance in %5.1f minutes\n\n", ( totalEnd - totalStart ) / ( 1000.0f * 60 ) );
	// ---- TRACK J ( WP-J33 ) ----
	if( useRays )
	{
		R_RayBakePrintTimes( "bake", rayTimes, rayFace, raySub );
		R_LightGridRayCensusPrint( "bake", census, rayValid );
	}
	// ---- END TRACK J ----

	//puncho - concurrency TB0/RA2-04: restores every setting the bake changed ( vsync and clear among them ), prints
	// "bake phase" lines, frees the tables
	R_BakeEnd( true );
}

