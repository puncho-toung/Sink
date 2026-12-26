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
#include "../idlib/hashing/CRC32.h"
#include "../framework/BinaryContainer.h"
#include "../framework/Prefetch.h"

#include <climits>
#include <cmath>
#include <cstring>

#include <sys/DeviceManager.h>
#include "RenderWorld_lightsets.h"	// TRACK J ( WP-J29 )
#include "RenderWorld_lightgrid_local.h"
#include "RenderWorld_lightgrid_ubc.h"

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
bool r_lightGridWriteOk = false;
static const byte LGRID_VERSION_SETS_MEMBERS = 7;
static const unsigned int BLGRID_MAGIC_SETS_MEMBERS = ( 'P' << 24 ) | ( 'R' << 16 ) | ( 'O' << 8 ) | LGRID_VERSION_SETS_MEMBERS;
// ---- END TRACK J ----


idCVar r_bakeStaleGuard( "r_bakeStaleGuard", "1", CVAR_RENDERER | CVAR_BOOL, "reject baked caches for a different map layout" );
static idCVar r_lightGridBudgetMB( "r_lightGridBudgetMB", "512", CVAR_RENDERER | CVAR_INTEGER, "warn when light grid atlas bytes exceed this map budget; 0 disables" );
idCVar r_lightGridAtlasEdgeRule( "r_lightGridAtlasEdgeRule", "1", CVAR_RENDERER | CVAR_BOOL, "coarsen light grids to fit the texture atlas edge limit" );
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

idVec3 r_defaultLightGridSize = idVec3( 64, 64, 128 );

unsigned int R_LightGridMapCRC( int numAreas, const portalArea_t* areas )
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
	lightGridOrigin.Zero();
	lightGridSize = r_defaultLightGridSize;
	lightGridBounds[0] = 0;
	lightGridBounds[1] = 0;
	lightGridBounds[2] = 0;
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
	lightGridHasBakedFile = false;
	lightGridEmissiveProxiesBaked = false;

	idStrStatic< MAX_OSPATH > baseName = mapName;
	baseName.StripFileExtension();

	idStr filename;
	filename.Format( "%s.lightgrid", baseName.c_str() );
	bool loaded = LoadLightGridFile( filename );
	lightGridHasBakedFile = loaded;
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

			area->lightGrid.SetupLightGrid( area->globalBounds, mapName, this, r_defaultLightGridSize, i, numPortalAreas, -1, true );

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
	idStr name;

	name = filename;
	name.SetFileExtension( LGRID_FILE_EXT );

	common->Printf( "writing %s\n", name.c_str() );

	const bool durableSync = AtomicFileStage_IsToolMode();
	const bool bakedWithEmissiveProxies = AreEmissiveProxiesActive();
	bool ok = false;

	if( r_lightGridWriteBinary.GetBool() )
	{
		uint32_t sourceVersion = BLGRID_VERSION;
		if( R_LightSetsWorldHasSets( this ) )
		{
			idList<lightSetMetaDesc_t> metaSets;
			bool withMembers = false;
			R_LightSetsExportMeta( this, metaSets, withMembers );
			sourceVersion = withMembers ? ( uint32_t )LGRID_VERSION_SETS_MEMBERS : ( uint32_t )LGRID_VERSION_SETS;
		}
		idStr writeErr;
		ok = WriteUbcLightGridAtomic( name.c_str(), "fs_basepath", this,
									  sourceVersion,
									  /*hasMapCRC=*/true,
									  R_LightGridMapCRC( numPortalAreas, portalAreas ),
									  bakedWithEmissiveProxies,
									  /*fromSourceCache=*/false,
									  0, 0,
									  durableSync,
									  &writeErr );
		if( !ok )
		{
			common->Warning( "idRenderWorldLocal::WriteLightGridsToFile: Error writing %s (%s)", name.c_str(), writeErr.c_str() );
		}
	}
	else
	{
		idAtomicFileStage stage;
		if( !stage.BeginRelative( name.c_str(), "fs_basepath", durableSync ) )
		{
			common->Warning( "idRenderWorldLocal::WriteLightGridsToFile: Error opening file %s", name.c_str() );
		}
		else
		{
			idFile* fp = stage.GetFile();

			// write file id and version
			fp->WriteFloatString( "%s \"%i\"\n\n", LGRID_FILEID, R_LightSetsWorldHasSets( this ) ? LGRID_VERSION_SETS_MEMBERS : BLGRID_VERSION );	// TRACK J ( WP-J29 )

			// Bind the layout to the area order and bounds used by SetupLightGrid.
			fp->WriteFloatString( "mapcrc 0x%08x\n\n", R_LightGridMapCRC( numPortalAreas, portalAreas ) );

			// WP-EMISSIVE-LIGHTS (SFX-D13, F1 P0-1): optional convention marker when baked with active emissive proxy lights.
			if( bakedWithEmissiveProxies )
			{
				fp->WriteFloatString( "emissiveProxyLights 1\n\n" );
			}

			for( int i = 0; i < numPortalAreas; i++ )
			{
				portalArea_t* area = &portalAreas[i];

				WriteLightGrid( fp, area->lightGrid );
			}
			R_LightSetsWriteBlock( fp, this );		// TRACK J ( WP-J29 ): none without sets

			ok = stage.Commit();
			if( !ok )
			{
				common->Warning( "idRenderWorldLocal::WriteLightGridsToFile: Error committing file %s", name.c_str() );
			}
		}
	}

	r_lightGridWriteOk = ok;		// TRACK J ( WP-J29 )

	// Delete stale loose generated/<map>.blightgrid by exact OS path (both fs_basepath and fs_savepath, never RemoveFile)
	if( ok )
	{
		lightGridHasBakedFile = true;
		lightGridEmissiveProxiesBaked = bakedWithEmissiveProxies;
		loadedLightGridHasMapCRC = true;
		loadedLightGridMapCRC = R_LightGridMapCRC( numPortalAreas, portalAreas );
		if( R_LightSetsWorldHasSets( this ) )
		{
			idList<lightSetMetaDesc_t> metaSets;
			bool withMembers = false;
			R_LightSetsExportMeta( this, metaSets, withMembers );
			loadedLightGridSourceVersion = withMembers ? ( uint32_t )LGRID_VERSION_SETS_MEMBERS : ( uint32_t )LGRID_VERSION_SETS;
		}
		else
		{
			loadedLightGridSourceVersion = BLGRID_VERSION;
		}

		idStrStatic< MAX_OSPATH > generatedFileName = name.c_str();
		generatedFileName.Insert( "generated/", 0 );
		generatedFileName.SetFileExtension( LGRID_BINARYFILE_EXT );

		const char* rawBase = fileSystem->RelativePathToOSPath( generatedFileName.c_str(), "fs_basepath" );
		const idStr baseOs = ( rawBase != NULL ) ? rawBase : "";
		if( !baseOs.IsEmpty() )
		{
			FS_RemoveExplicitOSFile( baseOs.c_str() );
		}
		const char* rawSave = fileSystem->RelativePathToOSPath( generatedFileName.c_str(), "fs_savepath" );
		const idStr saveOs = ( rawSave != NULL ) ? rawSave : "";
		if( !saveOs.IsEmpty() && idStr::Icmp( baseOs.c_str(), saveOs.c_str() ) != 0 )
		{
			FS_RemoveExplicitOSFile( saveOs.c_str() );
		}
	}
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
	const unsigned int mapCRC = R_LightGridMapCRC( numPortalAreas, portalAreas );
	auto clearLoadedLightGrids = [&]()
	{
		R_LightSetsFree( this );
		lightGridEmissiveProxiesBaked = false;
		loadedLightGridHasMapCRC = false;
		loadedLightGridMapCRC = 0;
		loadedLightGridSourceVersion = 0;
		for( int a = 0; a < numPortalAreas; a++ )
		{
			portalAreas[a].lightGrid.lightGridPoints.Clear();
			portalAreas[a].lightGrid.lightGridBounds[0] = 0;
			portalAreas[a].lightGrid.lightGridBounds[1] = 0;
			portalAreas[a].lightGrid.lightGridBounds[2] = 0;
			portalAreas[a].lightGrid.area = -1;
		}
	};
	lightGridEmissiveProxiesBaked = false;

	idStrStatic< MAX_OSPATH > fileName = name;
	fileName.SetFileExtension( LGRID_FILE_EXT );

	idStrStatic< MAX_OSPATH > generatedFileName = fileName;
	generatedFileName.Insert( "generated/", 0 );
	generatedFileName.SetFileExtension( LGRID_BINARYFILE_EXT );

	bool loaded = false;

	// Step 1: try generated/maps/<map>.blightgrid (scoped so handle closes before any Step 2 cache write)
	{
		idFileLocal file( fileSystem->OpenFileReadMemory( generatedFileName ) );
		if( file != NULL )
		{
			resolvedFile_t cacheLoc;
			memset( &cacheLoc, 0, sizeof( cacheLoc ) );
			const bool located = fileSystem->LocateFile( generatedFileName, cacheLoc, FSFLAG_SEARCH_DIRS );
			const bool cachedFromPack = located && ( cacheLoc.kind != 0 );
			const int cacheLayer = fileSystem->GetFileLayer( generatedFileName );
			const char* cachedLooseOSPath = ( located && cacheLoc.kind == 0 && cacheLoc.osPath[ 0 ] != '\0' ) ? cacheLoc.osPath : NULL;

			int64 memLen = 0;
			const byte* memPtr = file->GetMemoryBuffer( &memLen );
			bool startsWithUbc = false;
			bool hasUbcHdr = false;
			ubcHeader_t hdr;
			memset( &hdr, 0, sizeof( hdr ) );

			if( memPtr != NULL )
			{
				if( memLen >= 4 && memcmp( memPtr, UBC_MAGIC, 4 ) == 0 )
				{
					startsWithUbc = true;
					if( memLen >= ( int64 )sizeof( ubcHeader_t ) )
					{
						memcpy( &hdr, memPtr, sizeof( hdr ) );
						hasUbcHdr = true;
					}
				}
			}
			else
			{
				byte sniff[ 4 ] = {};
				if( file->Read( sniff, 4 ) == 4 && memcmp( sniff, UBC_MAGIC, 4 ) == 0 )
				{
					startsWithUbc = true;
					file->Seek64( 0, FS_SEEK_SET );
					if( file->Read( &hdr, ( int )sizeof( hdr ) ) == ( int )sizeof( hdr ) )
					{
						hasUbcHdr = true;
					}
				}
				file->Seek64( 0, FS_SEEK_SET );
			}

			if( startsWithUbc )
			{
				// Case 1A: UBC1 'BLGR' v2 cache
				bcCacheFreshness_t fresh;
				BC_EvaluateCacheFreshness( generatedFileName, fileName, hasUbcHdr ? &hdr : NULL,
										   cachedFromPack, cacheLayer, cachedLooseOSPath, fresh );
				const bool canUnlinkWriteLayerLoose = !cachedFromPack && cachedLooseOSPath != NULL &&
													  cacheLayer == fileSystem->GetWriteLayer();
				if( hasUbcHdr && ( fresh.useCached || fresh.useLegacyOrPackedFallback ) )
				{
					if( LoadUbcLightGridFromFile( this, file, generatedFileName.c_str() ) )
					{
						loaded = true;
					}
					else
					{
						clearLoadedLightGrids();
						if( canUnlinkWriteLayerLoose && fresh.hasSource && !fresh.useLegacyOrPackedFallback )
						{
							FS_RemoveExplicitOSFile( cachedLooseOSPath );
						}
					}
				}
				else if( !fresh.deletedStaleLoose && canUnlinkWriteLayerLoose && fresh.hasSource )
				{
					FS_RemoveExplicitOSFile( cachedLooseOSPath );
				}
			}
			else
			{
				// Case 1B: Frozen read-only legacy 'PRO\x04'..'PRO\x07' loader (zero idLib::Error!)
				bcCacheFreshness_t fresh;
				BC_EvaluateCacheFreshness( generatedFileName, fileName, NULL,
										   cachedFromPack, cacheLayer, cachedLooseOSPath, fresh );
				const bool canUnlinkWriteLayerLoose = !cachedFromPack && cachedLooseOSPath != NULL &&
													  cacheLayer == fileSystem->GetWriteLayer();
				const bool tryLegacyDevKeep = ( !fresh.useLegacyOrPackedFallback && !cachedFromPack &&
												fresh.hasSource && fresh.sourceLayer <= cacheLayer &&
												!bc_upgradeCaches.GetBool() );
				if( fresh.useLegacyOrPackedFallback || tryLegacyDevKeep )
				{
					int numEntries = 0;
					unsigned int magic = 0;
					ID_TIME_T storedTimeStamp = 0;
					bool hdrReadOk = ( file->ReadBig( magic ) == sizeof( magic ) &&
									   file->ReadBig( storedTimeStamp ) == sizeof( storedTimeStamp ) &&
									   file->ReadBig( numEntries ) == sizeof( numEntries ) );
					unsigned int storedCRC = 0;
					const unsigned int oldMagic = ( 'P' << 24 ) | ( 'R' << 16 ) | ( 'O' << 8 ) | 4u;
					const bool hasCRC = ( magic == BLGRID_MAGIC || magic == BLGRID_MAGIC_SETS || magic == BLGRID_MAGIC_SETS_MEMBERS );
					if( hdrReadOk && hasCRC )
					{
						hdrReadOk = ( file->ReadBig( storedCRC ) == sizeof( storedCRC ) );
					}
					const bool knownMagic = hasCRC || ( magic == oldMagic );
					const bool tsStale = ( !fresh.useLegacyOrPackedFallback && r_bakeStaleGuard.GetBool() &&
										   !fileSystem->InProductionMode() &&
										   fresh.sourceTimestamp != FILE_NOT_FOUND_TIMESTAMP && fresh.sourceTimestamp != 0 &&
										   storedTimeStamp != fresh.sourceTimestamp );
					const bool stale = hdrReadOk && ( tsStale || ( hasCRC && r_bakeStaleGuard.GetBool() && storedCRC != mapCRC ) );
					if( stale )
					{
						common->Warning( "%s is out of date for this map; rebake", generatedFileName.c_str() );
					}
					const int maxEntries = Max( numPortalAreas * 2 + 16, 1024 );
					if( hdrReadOk && !stale && knownMagic && numEntries > 0 && numEntries <= maxEntries )
					{
						loaded = true;
						if( magic == oldMagic )
						{
							common->Warning( "%s has no map CRC", generatedFileName.c_str() );
						}

						for( int i = 0; i < numEntries; i++ )
						{
							idStrStatic< MAX_OSPATH > type;
							if( file->ReadString( type ) <= 0 )
							{
								common->Warning( "Binary lightgrid cache %s truncated at entry %i", generatedFileName.c_str(), i );
								clearLoadedLightGrids();
								loaded = false;
								break;
							}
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
								if( !R_LightSetsReadBinary( file, this, magic == BLGRID_MAGIC_SETS_MEMBERS ) )
								{
									clearLoadedLightGrids();
									loaded = false;
									break;
								}
							}
							else if( type == "emissiveproxylights" )		// WP-EMISSIVE-LIGHTS (SFX-D13, F1 P0-1)
							{
								int val = 0;
								if( file->ReadBig( val ) != sizeof( val ) )
								{
									common->Warning( "Binary lightgrid cache %s truncated emissiveproxylights at entry %i", generatedFileName.c_str(), i );
									clearLoadedLightGrids();
									loaded = false;
									break;
								}
								lightGridEmissiveProxiesBaked = ( val != 0 );
							}
							else
							{
								common->Warning( "Binary lightgrid cache %s failed: unexpected type '%s'", generatedFileName.c_str(), type.c_str() );
								clearLoadedLightGrids();
								loaded = false;
								break;
							}
						}
						if( loaded )
						{
							loadedLightGridHasMapCRC = hasCRC;
							loadedLightGridMapCRC = hasCRC ? storedCRC : 0u;
							loadedLightGridSourceVersion = ( uint32_t )( magic & 0xFFu );
						}
					}
					if( !loaded && tryLegacyDevKeep && canUnlinkWriteLayerLoose )
					{
						FS_RemoveExplicitOSFile( cachedLooseOSPath );
					}
				}
				else if( canUnlinkWriteLayerLoose && fresh.hasSource )
				{
					// Dev mode with primary .lightgrid present: fall through to re-parse and write UBC1 'BLGR' v2 cache
					FS_RemoveExplicitOSFile( cachedLooseOSPath );
				}
			}
		}
	}

	// Step 2: load from primary maps/<map>.lightgrid (direct UBC1 'BLGR' v2 OR legacy ASCII LGRID 3..7)
	if( !loaded )
	{
		//puncho - concurrency package 5: as TC0's bproc timer; a cache hit never reads the cvar or the clock
		const bool loadPhaseTimes = dmap_phaseTimes.GetBool();
		const int loadPhaseStart = loadPhaseTimes ? Sys_Milliseconds() : 0;

		idFileLocal srcFile( fileSystem->OpenFileReadMemory( fileName ) );
		if( srcFile == NULL )
		{
			return false;
		}

		int64 srcLen = 0;
		const byte* srcBuf = srcFile->GetMemoryBuffer( &srcLen );
		bool srcIsUbc = false;
		if( srcBuf != NULL )
		{
			srcIsUbc = ( srcLen >= 4 && memcmp( srcBuf, UBC_MAGIC, 4 ) == 0 );
		}
		else
		{
			byte sniff[ 4 ] = {};
			srcIsUbc = ( srcFile->Read( sniff, 4 ) == 4 && memcmp( sniff, UBC_MAGIC, 4 ) == 0 );
			srcFile->Seek64( 0, FS_SEEK_SET );
		}

		if( srcIsUbc )
		{
			// Case 2A: Primary UBC1 'BLGR' v2 maps/<map>.lightgrid (no duplicate generated/*.blightgrid write!)
			if( !LoadUbcLightGridFromFile( this, srcFile, fileName.c_str() ) )
			{
				clearLoadedLightGrids();
				return false;
			}
			if( loadPhaseTimes )
			{
				common->Printf( "load phase blightgrid %i\n", Sys_Milliseconds() - loadPhaseStart );
			}
			return true;
		}

		// Case 2B: Legacy ASCII LGRID 3..7
		const int64 lexLen = ( srcBuf != NULL ) ? srcLen : srcFile->Length64();
		if( lexLen <= 0 || lexLen > ( int64 )INT_MAX )
		{
			common->Warning( "LoadLightGridFile: %s invalid size %lld", fileName.c_str(), ( long long )lexLen );
			return false;
		}

		struct scopedTempText_t
		{
			char* ptr = NULL;
			~scopedTempText_t()
			{
				if( ptr != NULL )
				{
					Mem_Free( ptr );
					ptr = NULL;
				}
			}
		} lexStorage;

		lexStorage.ptr = ( char* )Mem_Alloc( ( size_t )lexLen + 1u, TAG_TEMP );
		if( lexStorage.ptr == NULL )
		{
			return false;
		}
		if( srcBuf != NULL )
		{
			memcpy( lexStorage.ptr, srcBuf, ( size_t )lexLen );
		}
		else if( srcFile->Read( lexStorage.ptr, ( int )lexLen ) != ( int )lexLen )
		{
			return false;
		}
		lexStorage.ptr[ lexLen ] = '\0';

		idLexer* src = new( TAG_RENDER ) idLexer( lexStorage.ptr, ( int )lexLen, fileName.c_str(), LEXFL_NOSTRINGCONCAT | LEXFL_NODOLLARPRECOMPILE );
		if( !src->IsLoaded() )
		{
			delete src;
			return false;
		}

		bool parseOk = false;
		int lightGridVersion = 0;
		bool hasMapCRC = false;
		unsigned int fileMapCRC = 0;
		idToken token;

		do
		{
			if( !src->ExpectTokenString( LGRID_FILEID ) )
			{
				common->Warning( "%s is not a lightgrid file.", fileName.c_str() );
				break;
			}

			if( !src->ReadToken( &token ) )
			{
				common->Warning( "%s: couldn't read expected integer", fileName.c_str() );
				break;
			}
			if( token.type == TT_PUNCTUATION && token == "-" )
			{
				if( !src->ExpectTokenType( TT_NUMBER, TT_INTEGER, &token ) )
				{
					break;
				}
				lightGridVersion = -( ( signed int )token.GetIntValue() );
			}
			else if( token.type == TT_NUMBER )
			{
				lightGridVersion = token.GetIntValue();
			}
			else if( token.type == TT_STRING || token.subtype == TT_NAME )
			{
				lightGridVersion = atoi( token );
			}
			else
			{
				common->Warning( "%s: expected integer value or string, found '%s'", fileName.c_str(), token.c_str() );
				break;
			}

			if( lightGridVersion != LGRID_VERSION && lightGridVersion != 4 && lightGridVersion != 5 &&
				lightGridVersion != LGRID_VERSION_SETS && lightGridVersion != LGRID_VERSION_SETS_MEMBERS )	// TRACK J ( WP-J29 ): 6, 7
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
				hasMapCRC = true;
				fileMapCRC = ( unsigned int )token.GetUnsignedLongValue();
				if( r_bakeStaleGuard.GetBool() && fileMapCRC != mapCRC )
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
					if( !ParseLightGridPoints( src, NULL ) )
					{
						parseOk = false;
						break;
					}
					continue;
				}
				// ---- TRACK J ( WP-J29 ): a version-6 or 7 file's light sets ( 7 lists each set's lights: J29 review, Opus 1 ) ----
				if( token == "lightSets" && ( lightGridVersion == LGRID_VERSION_SETS || lightGridVersion == LGRID_VERSION_SETS_MEMBERS ) )
				{
					R_LightSetsParseBlock( src, NULL, this, lightGridVersion == LGRID_VERSION_SETS_MEMBERS );
					continue;
				}
				// ---- END TRACK J ----

				// ---- WP-EMISSIVE-LIGHTS (SFX-D13, F1 P0-1): optional convention flag for proxy-baked lightgrids ----
				if( token == "emissiveProxyLights" )
				{
					if( !src->ReadToken( &token ) )
					{
						common->Warning( "idRenderWorldLocal::LoadLightGridFile(%s): truncated emissiveProxyLights", fileName.c_str() );
						parseOk = false;
						break;
					}
					lightGridEmissiveProxiesBaked = ( atoi( token.c_str() ) != 0 );
					continue;
				}
				// ---- END WP-EMISSIVE-LIGHTS ----

				common->Warning( "idRenderWorldLocal::LoadLightGridFile(%s): bad token \"%s\"", fileName.c_str(), token.c_str() );
				parseOk = false;
				break;
			}
		}
		while( false );

		delete src;

		if( !parseOk )
		{
			clearLoadedLightGrids();
			return false;
		}

		loadedLightGridHasMapCRC = hasMapCRC;
		loadedLightGridMapCRC = hasMapCRC ? fileMapCRC : 0u;
		loadedLightGridSourceVersion = ( uint32_t )lightGridVersion;

		// Atomically write UBC1 'BLGR' v2 derived cache to generated/maps/<map>.blightgrid unless suppressed
		bcCacheFreshness_t writeFresh;
		BC_EvaluateCacheFreshness( generatedFileName, fileName, NULL, false, -1, NULL, writeFresh );
		if( !writeFresh.suppressLooseWrite && !fileSystem->InProductionMode() )
		{
			const ID_TIME_T srcTs = writeFresh.hasSource ? writeFresh.sourceTimestamp : srcFile->Timestamp();
			const uint64_t srcFileLen = writeFresh.hasSource ? writeFresh.sourceLength : ( uint64_t )lexLen;
			idStr writeErr;
			if( !WriteUbcLightGridAtomic( generatedFileName.c_str(), "fs_basepath", this,
										  ( uint32_t )lightGridVersion,
										  hasMapCRC,
										  hasMapCRC ? fileMapCRC : 0u,
										  lightGridEmissiveProxiesBaked,
										  /*fromSourceCache=*/true,
										  ( int64_t )srcTs,
										  srcFileLen,
										  /*durableSync=*/false,
										  &writeErr ) )
			{
				common->Warning( "idRenderWorldLocal::LoadLightGridFile: failed writing %s (%s)",
								 generatedFileName.c_str(), writeErr.c_str() );
			}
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
	int areaIndex = -1;
	if( file->ReadBig( areaIndex ) != sizeof( areaIndex ) )
	{
		common->Warning( "ReadBinaryLightGridPoints: truncated areaIndex" );
		return false;
	}

	if( areaIndex < 0 || areaIndex >= NumAreas() )
	{
		common->Warning( "ReadBinaryLightGridPoints: stale lightgrid area index %i (map has %i areas); skipping cache, rebake", areaIndex, NumAreas() );
		return false;
	}

	int numLightGridPoints = 0;
	if( file->ReadBig( numLightGridPoints ) != sizeof( numLightGridPoints ) || numLightGridPoints < 0 )
	{
		common->Warning( "ReadBinaryLightGridPoints: bad numLightGridPoints %i", numLightGridPoints );
		return false;
	}

	int imageProbeSize = 0;
	if( file->ReadBig( imageProbeSize ) != sizeof( imageProbeSize ) || imageProbeSize < 8 || imageProbeSize > MAX_LIGHTGRID_ATLAS_EDGE )
	{
		common->Warning( "ReadBinaryLightGridPoints: bad single image probe size %i", imageProbeSize );
		return false;
	}

	int imageBorderSize = 0;
	if( file->ReadBig( imageBorderSize ) != sizeof( imageBorderSize ) || imageBorderSize < 0 || imageBorderSize * 2 >= imageProbeSize )
	{
		common->Warning( "ReadBinaryLightGridPoints: bad imageBorderSize %i (probeSize %i)", imageBorderSize, imageProbeSize );
		return false;
	}

	// Bound allocation against remaining file size (36 header bytes + 13 bytes per point)
	const int64 remBytes = file->Length64() - file->Tell64();
	const int64 needBytes = ( int64 )( sizeof( idVec3 ) * 2 + sizeof( int ) * 3 ) +
							( int64 )numLightGridPoints * ( int64 )( sizeof( byte ) + sizeof( idVec3 ) );
	if( remBytes < 0 || needBytes > remBytes )
	{
		common->Warning( "ReadBinaryLightGridPoints: truncated point stream for area %i (need %lld, have %lld)",
						 areaIndex, ( long long )needBytes, ( long long )remBytes );
		return false;
	}

	// ---- TRACK J ( WP-J6 ) ----
	if( imageProbeSize != LIGHTGRID_IRRADIANCE_SIZE || imageBorderSize != LIGHTGRID_IRRADIANCE_BORDER_SIZE )
	{
		common->Warning( "light grid area %i: tile %i border %i is not the layout this engine bakes and reads ( %i, %i ); its probes will be read wrong",
						 areaIndex, imageProbeSize, imageBorderSize, LIGHTGRID_IRRADIANCE_SIZE, LIGHTGRID_IRRADIANCE_BORDER_SIZE );
	}
	// ---- END TRACK J ----

	idVec3 gridOrigin;
	idVec3 gridSize;
	int gridBounds[3] = { 0, 0, 0 };
	if( file->ReadBig( gridOrigin ) != sizeof( gridOrigin ) ||
		file->ReadBig( gridSize ) != sizeof( gridSize ) ||
		file->ReadBigArray( gridBounds, 3 ) != sizeof( gridBounds ) )
	{
		common->Warning( "ReadBinaryLightGridPoints: truncated bounds for area %i", areaIndex );
		return false;
	}
	if( !std::isfinite( gridOrigin.x ) || !std::isfinite( gridOrigin.y ) || !std::isfinite( gridOrigin.z ) ||
		!std::isfinite( gridSize.x ) || !std::isfinite( gridSize.y ) || !std::isfinite( gridSize.z ) ||
		gridSize.x <= 0.0f || gridSize.y <= 0.0f || gridSize.z <= 0.0f )
	{
		common->Warning( "ReadBinaryLightGridPoints: invalid origin/size for area %i", areaIndex );
		return false;
	}
	if( gridBounds[0] < 0 || gridBounds[1] < 0 || gridBounds[2] < 0 )
	{
		common->Warning( "ReadBinaryLightGridPoints: negative gridBounds for area %i", areaIndex );
		return false;
	}
	if( numLightGridPoints == 0 )
	{
		if( ( gridBounds[0] > 0 && gridBounds[1] > 0 && gridBounds[2] > 0 ) ||
			gridBounds[0] > MAX_LIGHTGRID_ATLAS_EDGE || gridBounds[1] > MAX_LIGHTGRID_ATLAS_EDGE || gridBounds[2] > MAX_LIGHTGRID_ATLAS_EDGE )
		{
			common->Warning( "ReadBinaryLightGridPoints: invalid zero-point gridBounds for area %i", areaIndex );
			return false;
		}
	}
	else
	{
		const uint64_t g0 = ( uint64_t )gridBounds[0];
		const uint64_t g1 = ( uint64_t )gridBounds[1];
		const uint64_t g2 = ( uint64_t )gridBounds[2];
		const uint64_t np = ( uint64_t )numLightGridPoints;
		if( g0 == 0u || g1 == 0u || g2 == 0u ||
			g0 > np || g1 > np || g2 > np ||
			g0 * g1 > np || ( g0 * g1 ) * g2 != np )
		{
			common->Warning( "ReadBinaryLightGridPoints: gridBounds (%i,%i,%i) product != numPoints %i for area %i",
							 gridBounds[0], gridBounds[1], gridBounds[2], numLightGridPoints, areaIndex );
			return false;
		}
	}

	portalArea_t* area = &portalAreas[areaIndex];
	area->lightGrid.area = areaIndex;
	area->lightGrid.imageSingleProbeSize = imageProbeSize;
	area->lightGrid.imageBorderSize = imageBorderSize;
	area->lightGrid.lightGridOrigin = gridOrigin;
	area->lightGrid.lightGridSize = gridSize;
	area->lightGrid.lightGridBounds[0] = gridBounds[0];
	area->lightGrid.lightGridBounds[1] = gridBounds[1];
	area->lightGrid.lightGridBounds[2] = gridBounds[2];

	if( LightGridAtlasTooLarge( area->lightGrid.lightGridBounds, imageProbeSize ) )
	{
		common->Warning( "light grid area %i stored atlas exceeds edge %i; its image is skipped, rebake", areaIndex, MAX_LIGHTGRID_ATLAS_EDGE );
	}

	area->lightGrid.lightGridPoints.SetNum( numLightGridPoints );

	for( int i = 0; i < numLightGridPoints; i++ )
	{
		lightGridPoint_t* gridPoint = &area->lightGrid.lightGridPoints[i];

		if( file->ReadBig( gridPoint->valid ) != sizeof( gridPoint->valid ) ||
			file->ReadBig( gridPoint->origin ) != sizeof( gridPoint->origin ) )
		{
			common->Warning( "ReadBinaryLightGridPoints: truncated point %i for area %i", i, areaIndex );
			area->lightGrid.lightGridPoints.Clear();
			return false;
		}
		if( !std::isfinite( gridPoint->origin.x ) || !std::isfinite( gridPoint->origin.y ) || !std::isfinite( gridPoint->origin.z ) )
		{
			common->Warning( "ReadBinaryLightGridPoints: non-finite point %i origin for area %i", i, areaIndex );
			area->lightGrid.lightGridPoints.Clear();
			return false;
		}
	}
	return true;
}

/*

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
	// WP-EMISSIVE-LIGHTS (F1 P1-6): hash active emissive proxy lights into worldCrc only when enabled,
	// and skip them in lightDefs below so pinned stock retail light moments remain bit-identical.
	if( world != NULL && world->AreEmissiveProxiesActive() && world->emissiveProxyLights.Num() > 0 )
	{
		const int numProxies = world->emissiveProxyLights.Num();
		CRC32_UpdateChecksum( worldCrc, &numProxies, sizeof( numProxies ) );
		for( int i = 0; i < numProxies; i++ )
		{
			const emissiveProxyLight_t& pl = world->emissiveProxyLights[i];
			const int pInts[2] = { pl.areaNum, pl.emissivePanelId };
			CRC32_UpdateChecksum( worldCrc, pInts, sizeof( pInts ) );
			R_BakeMomentFloats( worldCrc, pl.bulbOrigin.ToFloatPtr(), 3 );
			R_BakeMomentFloats( worldCrc, pl.normal.ToFloatPtr(), 3 );
			const float pFloats[3] = { pl.area, pl.diskRadius, pl.range };
			R_BakeMomentFloats( worldCrc, pFloats, 3 );
			R_BakeMomentFloats( worldCrc, pl.baseLinearRGB.ToFloatPtr(), 3 );
			R_BakeMomentName( worldCrc, ( pl.shader != NULL ) ? pl.shader->GetName() : "" );
		}
	}
	int proxiesBelow = 0;
	for( int i = 0; world != NULL && i < world->lightDefs.Num(); i++ )
	{
		if( world->IsLightHandleEmissiveProxy( i ) )
		{
			proxiesBelow++;
			continue;
		}
		const idRenderLightLocal* ldef = world->lightDefs[i];
		if( ldef == NULL )
		{
			continue;
		}
		numLights++;
		const renderLight_t& p = ldef->parms;
		const int retailSlot = i - proxiesBelow;
		CRC32_UpdateChecksum( lightCrc, &retailSlot, sizeof( retailSlot ) );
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
