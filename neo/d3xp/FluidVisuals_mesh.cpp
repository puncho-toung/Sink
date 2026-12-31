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

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "Game_local.h"
#include "FluidVisuals_local.h"

namespace
{
struct tileFineScratch_t
{
	float			subZ[kFluidSubDim + 3][kFluidSubDim + 3];
	uint8_t			subValid[kFluidSubDim + 3][kFluidSubDim + 3];
	idVec3			subNorm[kFluidSubDim + 1][kFluidSubDim + 1];
	int				sharedSubVert[kFluidSubDim + 1][kFluidSubDim + 1];
};

tileFineScratch_t				g_fineScratch;

float EvalHullMeniscusHeight(
	const idList<const sjFluidDisplacer_t*>& tileDisplacers,
	float wx,
	float wy,
	float hBase )
{
	if( tileDisplacers.Num() == 0 )
	{
		return 0.0f;
	}

	float totalH = 0.0f;
	for( int di = 0; di < tileDisplacers.Num(); ++di )
	{
		const sjFluidDisplacer_t& disp = *tileDisplacers[di];
		if( disp.worldBounds[0].z >= hBase + 1.5f || disp.worldBounds[1].z <= hBase - 16.0f )
		{
			continue;
		}
		if( wx < disp.worldBounds[0].x - 24.0f || wx > disp.worldBounds[1].x + 24.0f ||
			wy < disp.worldBounds[0].y - 24.0f || wy > disp.worldBounds[1].y + 24.0f )
		{
			continue;
		}

		const float surfacePierce = FV_FluidSmoothStep( hBase - 16.0f, hBase - 1.0f, disp.worldBounds[1].z );
		const float bottomContact = FV_FluidSmoothStep( -1.5f, 0.5f, hBase - disp.worldBounds[0].z );
		const float verticalWeight = surfacePierce * bottomContact;
		if( verticalWeight <= 1.0e-4f )
		{
			continue;
		}

		idVec2 outWorld( 1.0f, 0.0f );
		const float dObb = FV_EvalDisplacerHullSdf( disp, wx, wy, hBase, outWorld );
		if( dObb < -6.0f || dObb >= 22.0f )
		{
			continue;
		}

		// Resting meniscus collar (-6.0f <= dObb <= 18.0f):
		// Climbs smoothly up the object hull, dips into a subtle capillary trough, and decays to 0 by 18u.
		if( dObb < 18.0f )
		{
			const float subDepth = idMath::ClampFloat( 0.0f, 24.0f, hBase - disp.worldBounds[0].z );
			const float restAmp = idMath::ClampFloat( 0.55f, 2.25f, 0.16f * subDepth ) * verticalWeight;
			if( dObb >= 0.0f )
			{
				const float tailFade = 1.0f - FV_FluidSmoothStep( 14.0f, 18.0f, dObb );
				totalH += restAmp * expf( -dObb / 5.5f ) * cosf( Min( dObb, 16.0f ) * ( idMath::PI / 13.0f ) ) * tailFade;
			}
			else
			{
				totalH += restAmp * FV_FluidSmoothStep( -6.0f, 0.0f, dObb );
			}
		}

		// Dynamic bow-wave / wake trough and radial plunge crest when moving
		if( !disp.atRest )
		{
			const float dynEnv = ( dObb >= 0.0f )
				? ( expf( -dObb / 7.5f ) * ( 1.0f - FV_FluidSmoothStep( 16.0f, 22.0f, dObb ) ) )
				: FV_FluidSmoothStep( -6.0f, 0.0f, dObb );

			const idVec2 velXY( disp.linearVelocity.x, disp.linearVelocity.y );
			const float speedXY = velXY.Length();
			if( speedXY > 6.0f )
			{
				const idVec2 velDir = velXY * ( 1.0f / speedXY );
				const float align = outWorld * velDir;
				const float bowAmp = idMath::ClampFloat( 0.0f, 2.6f, ( speedXY - 6.0f ) * 0.022f ) * verticalWeight;
				const float bowWave = cosf( Min( Max( dObb, 0.0f ), 18.0f ) * ( idMath::PI / 14.0f ) );
				totalH += bowAmp * align * dynEnv * bowWave;
			}

			if( disp.linearVelocity.z < -10.0f )
			{
				const float plungeSpeed = -disp.linearVelocity.z - 10.0f;
				const float plungeAmp = idMath::ClampFloat( 0.0f, 2.8f, plungeSpeed * 0.020f ) * verticalWeight;
				const float plungeRing = cosf( Min( Max( dObb, 0.0f ), 16.0f ) * ( idMath::PI / 11.0f ) );
				totalH += plungeAmp * dynEnv * plungeRing;
			}
		}
	}

	return idMath::ClampFloat( -4.5f, 5.0f, totalH );
}

const sjFluidVisualCell_t* FindLavaCellInGrid(
	const sjFluidVisualCell_t* const grid[20][20][SJ_FLUID_MAX_SPANS_PER_COL],
	const uint8_t gridCount[20][20],
	int localX,
	int localY,
	float refLavaTopZ,
	float refFloorZ,
	float refCeilingZ )
{
	const int gx = localX + 2;
	const int gy = localY + 2;
	if( gx < 0 || gx >= 20 || gy < 0 || gy >= 20 )
	{
		return NULL;
	}
	const float effRefCeil = ( refCeilingZ > refFloorZ ) ? refCeilingZ : 1.0e30f;
	const uint8_t cnt = gridCount[gx][gy];
	const sjFluidVisualCell_t* best = NULL;
	float bestDz = 1.0e30f;
	for( uint8_t s = 0; s < cnt; ++s )
	{
		const sjFluidVisualCell_t* c = grid[gx][gy][s];
		const float cBotZ = FV_GetCellLavaBottomZ( *c );
		const float effCCeil = ( c->ceilingZ > cBotZ ) ? c->ceilingZ : 1.0e30f;
		if( Min( effRefCeil, effCCeil ) <= Max( refFloorZ, cBotZ ) + 0.5f )
		{
			continue;
		}
		const float dz = idMath::Fabs( FV_GetCellLavaTopZ( *c ) - refLavaTopZ );
		if( dz < bestDz )
		{
			bestDz = dz;
			best = c;
		}
	}
	return best;
}

const sjFluidVisualCell_t* FindCellInGrid(
	const sjFluidVisualCell_t* const grid[20][20][SJ_FLUID_MAX_SPANS_PER_COL],
	const uint8_t gridCount[20][20],
	int localX,
	int localY,
	float refSurfaceZ,
	float refFloorZ,
	float refCeilingZ )
{
	const int gx = localX + 2;
	const int gy = localY + 2;
	if( gx < 0 || gx >= 20 || gy < 0 || gy >= 20 )
	{
		return NULL;
	}
	const float effRefCeil = ( refCeilingZ > refFloorZ ) ? refCeilingZ : 1.0e30f;
	const uint8_t cnt = gridCount[gx][gy];
	const sjFluidVisualCell_t* best = NULL;
	float bestDz = 1.0e30f;
	for( uint8_t s = 0; s < cnt; ++s )
	{
		const sjFluidVisualCell_t* c = grid[gx][gy][s];
		const float effCCeil = ( c->ceilingZ > c->floorZ ) ? c->ceilingZ : 1.0e30f;
		if( Min( effRefCeil, effCCeil ) <= Max( refFloorZ, c->floorZ ) + 0.5f )
		{
			continue;
		}
		const float dz = idMath::Fabs( FV_GetCellSurfaceZ( *c ) - refSurfaceZ );
		if( dz < bestDz )
		{
			bestDz = dz;
			best = c;
		}
	}
	return best;
}

void SetFluidVertTopBasis( idDrawVert& dv, const idVec3& normal )
{
	idVec3 n = normal;
	if( n.Normalize() <= 1.0e-6f )
	{
		n.Set( 0.0f, 0.0f, 1.0f );
	}
	dv.SetNormal( n );

	// Keep tangent smoothly world-aligned with +X on top surfaces (n.z > 0.1) so steep waves
	// never trigger an abrupt 90-degree tangent flip. Since u increases along +X and v along +Y,
	// n.Cross(tang) points smoothly along +Y.
	idVec3 tang( 1.0f, 0.0f, 0.0f );
	tang -= n * n.x;
	if( tang.Normalize() <= 1.0e-4f )
	{
		tang.Set( 0.0f, 1.0f, 0.0f );
		tang -= n * n.y;
		if( tang.Normalize() <= 1.0e-6f )
		{
			tang.Set( 0.0f, 1.0f, 0.0f );
		}
	}
	dv.SetTangent( tang );
	const idVec3 bitang = n.Cross( tang );
	dv.SetBiTangent( bitang );
}

} // namespace

void FV_BuildTileRenderModel(
	const idList<sjFluidVisualTile_t>& allTiles,
	const idHashIndex& exportedTileHash,
	const sjFluidVisualTile_t& tile,
	tileVisualEntry_t& entry,
	const idList<sjFluidDisplacer_t>& allDisplacers,
	const idVec3& lodViewOrigin,
	uint64_t tileDisplacerHash,
	uint32_t lodEpoch,
	int timeMs )
{
	(void)timeMs;
	if( entry.model == NULL )
	{
		entry.model = renderModelManager->AllocModel();
	}
	entry.model->InitEmpty( va( "_sj_fluid_tile_%d_%d", tile.tileX, tile.tileY ) );

	// Populate 20x20 neighbor lookup grid (2-cell halo: lx in [-2..17] -> gx = lx + 2 in [0..19])
	// from this tile and its 8 neighbors so cross-tile corner heights and smooth central-difference
	// normals match bit-for-bit across 256u tile boundaries.
	const sjFluidVisualCell_t* grid[20][20][SJ_FLUID_MAX_SPANS_PER_COL] = {};
	uint8_t gridCount[20][20] = {};
	const sjFluidVisualCell_t* lavaGrid[20][20][SJ_FLUID_MAX_SPANS_PER_COL] = {};
	uint8_t lavaGridCount[20][20] = {};
	bool tileHasAnyLava = false;
	for( int dy = -1; dy <= 1; ++dy )
	{
		for( int dx = -1; dx <= 1; ++dx )
		{
			const sjFluidVisualTile_t* srcTile = NULL;
			if( dx == 0 && dy == 0 )
			{
				srcTile = &tile;
			}
			else
			{
				const int nIdx = FV_FindExportedTileIndex( allTiles, exportedTileHash, tile.tileX + dx, tile.tileY + dy );
				if( nIdx >= 0 )
				{
					srcTile = &allTiles[nIdx];
				}
			}
			if( srcTile == NULL )
			{
				continue;
			}
			const int offX = dx * SJ_FLUID_TILE_DIM + 2;
			const int offY = dy * SJ_FLUID_TILE_DIM + 2;
			for( int ci = 0; ci < srcTile->cells.Num(); ++ci )
			{
				const sjFluidVisualCell_t& c = srcTile->cells[ci];
				const int gx = c.localX + offX;
				const int gy = c.localY + offY;
				if( gx < 0 || gx >= 20 || gy < 0 || gy >= 20 )
				{
					continue;
				}
				if( FV_CellHasLavaBody( c ) )
				{
					if( dx == 0 && dy == 0 )
					{
						tileHasAnyLava = true;
					}
					uint8_t& lcnt = lavaGridCount[gx][gy];
					if( lcnt < SJ_FLUID_MAX_SPANS_PER_COL )
					{
						lavaGrid[gx][gy][lcnt++] = &c;
					}
				}
				if( c.topElement == SJ_ELEM_NONE || c.liquidDepth <= 0.05f )
				{
					continue;
				}
				uint8_t& cnt = gridCount[gx][gy];
				if( cnt < SJ_FLUID_MAX_SPANS_PER_COL )
				{
					grid[gx][gy][cnt++] = &c;
				}
			}
		}
	}

	const float tileOriginX = float( tile.tileX ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
	const float tileOriginY = float( tile.tileY ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
	// World-continuous tile UV origins centered around (0, 0) so adjacent 256u tiles share exact UVs
	// across a 262,144u span even with non-integer .mtr scale/rotate stages, while keeping small UV
	// magnitudes near world origin for full IEEE-754 float16 precision in idDrawVert::st.
	const int wrappedTileX = static_cast<int>( static_cast<uint32_t>( tile.tileX + 512 ) & 1023u ) - 512;
	const int wrappedTileY = static_cast<int>( static_cast<uint32_t>( tile.tileY + 512 ) & 1023u ) - 512;
	const float tileBaseU = float( wrappedTileX ) * 2.0f;
	const float tileBaseV = float( wrappedTileY ) * 2.0f;

	// Precompute shared 19x19 corner heights (vx, vy in [-1..17]) and 17x17 smooth central-difference
	// corner normals (vx, vy in [0..16]) when every cell in the 20x20 halo has <= 1 span.
	bool hasMultiSpan = false;
	for( int gy = 0; gy < 20 && !hasMultiSpan; ++gy )
	{
		for( int gx = 0; gx < 20; ++gx )
		{
			if( gridCount[gx][gy] > 1 )
			{
				hasMultiSpan = true;
				break;
			}
		}
	}

	float cornerGridZ[19][19] = {};
	uint8_t cornerGridValid[19][19] = {};
	idVec3 cornerGridNormal[17][17];
	if( !hasMultiSpan )
	{
		for( int vy = -1; vy <= 17; ++vy )
		{
			const int cvy = vy + 1;
			for( int vx = -1; vx <= 17; ++vx )
			{
				const int cvx = vx + 1;
				const sjFluidVisualCell_t* nbrs[4];
				const sjFluidVisualCell_t* slotCell[2][2] = {};
				int numNbrs = 0;
				float maxFloor = -1.0e30f;
				float maxShoreFloor = -1.0e30f;
				float minEffCeil = 1.0e30f;
				float maxOpenSurfZ = -1.0e30f;
				for( int oy = 0; oy <= 1; ++oy )
				{
					for( int ox = 0; ox <= 1; ++ox )
					{
						const int gx = vx - ox + 2;
						const int gy = vy - oy + 2;
						if( gridCount[gx][gy] == 1 )
						{
							const sjFluidVisualCell_t* nc = grid[gx][gy][0];
							nbrs[numNbrs++] = nc;
							slotCell[oy][ox] = nc;
							maxFloor = Max( maxFloor, nc->floorZ );
							const float cellShoreFloor = ( nc->hasLavaLayer && nc->topElement != SJ_ELEM_LAVA ) ? FV_GetCellLavaTopZ( *nc ) : nc->floorZ;
							maxShoreFloor = Max( maxShoreFloor, cellShoreFloor );
							const float effCeil = ( nc->ceilingZ > nc->floorZ ) ? nc->ceilingZ : 1.0e30f;
							minEffCeil = Min( minEffCeil, effCeil );
							if( !FV_IsCellCeilingPinned( *nc ) )
							{
								maxOpenSurfZ = Max( maxOpenSurfZ, FV_GetCellSurfaceZ( *nc ) );
							}
						}
					}
				}
				if( numNbrs == 0 || minEffCeil <= maxFloor + 0.5f )
				{
					continue;
				}
				float minZ = 1.0e30f;
				float maxZ = -1.0e30f;
				float sum = 0.0f;
				int cnt = 0;
				for( int ni = 0; ni < numNbrs; ++ni )
				{
					const sjFluidVisualCell_t* nc = nbrs[ni];
					if( FV_IsCellCeilingPinned( *nc ) && maxOpenSurfZ > nc->ceilingZ + 0.25f )
					{
						continue;
					}
					const float nSurfZ = FV_GetCellSurfaceZ( *nc );
					sum += nSurfZ;
					minZ = Min( minZ, nSurfZ );
					maxZ = Max( maxZ, nSurfZ );
					++cnt;
				}
				if( cnt > 0 && ( maxZ - minZ ) <= 16.0f )
				{
					float meanZ = sum / float( cnt );
					// Feather shallow open-floor puddle/flood shorelines smoothly down to floorZ (hell1 wet contact,
					// zero 16u blocky stair-step skirts) while keeping solid-wall basin perimeters 100% level.
					if( numNbrs < 4 && ( meanZ - maxShoreFloor ) <= 10.0f )
					{
						bool hasOpenDryShore = false;
						for( int oy = 0; oy <= 1 && !hasOpenDryShore; ++oy )
						{
							for( int ox = 0; ox <= 1; ++ox )
							{
								const sjFluidVisualCell_t* nc = slotCell[oy][ox];
								if( nc == NULL )
								{
									continue;
								}
								if( ox == 1 && slotCell[oy][0] == NULL && ( nc->solidWallMask & ( 1u << 0 ) ) == 0u )
								{
									hasOpenDryShore = true;
									break;
								}
								if( ox == 0 && slotCell[oy][1] == NULL && ( nc->solidWallMask & ( 1u << 1 ) ) == 0u )
								{
									hasOpenDryShore = true;
									break;
								}
								if( oy == 1 && slotCell[0][ox] == NULL && ( nc->solidWallMask & ( 1u << 2 ) ) == 0u )
								{
									hasOpenDryShore = true;
									break;
								}
								if( oy == 0 && slotCell[1][ox] == NULL && ( nc->solidWallMask & ( 1u << 3 ) ) == 0u )
								{
									hasOpenDryShore = true;
									break;
								}
							}
						}
						if( hasOpenDryShore )
						{
							meanZ = Min( meanZ, maxShoreFloor + 0.04f );
						}
					}
					cornerGridZ[cvy][cvx] = meanZ;
					cornerGridValid[cvy][cvx] = 1u;
				}
			}
		}

		for( int vy = 0; vy <= 16; ++vy )
		{
			const int cvy = vy + 1;
			for( int vx = 0; vx <= 16; ++vx )
			{
				const int cvx = vx + 1;
				const bool vC = ( cornerGridValid[cvy][cvx] != 0u );
				const bool vL = ( cornerGridValid[cvy][cvx - 1] != 0u );
				const bool vR = ( cornerGridValid[cvy][cvx + 1] != 0u );
				const bool vD = ( cornerGridValid[cvy - 1][cvx] != 0u );
				const bool vU = ( cornerGridValid[cvy + 1][cvx] != 0u );

				float dzdx = 0.0f;
				if( vL && vR && idMath::Fabs( cornerGridZ[cvy][cvx + 1] - cornerGridZ[cvy][cvx - 1] ) <= 32.0f )
				{
					dzdx = ( cornerGridZ[cvy][cvx + 1] - cornerGridZ[cvy][cvx - 1] ) / ( 2.0f * SJ_FLUID_CELL_SIZE );
				}
				else if( vR && vC && idMath::Fabs( cornerGridZ[cvy][cvx + 1] - cornerGridZ[cvy][cvx] ) <= 16.0f )
				{
					dzdx = ( cornerGridZ[cvy][cvx + 1] - cornerGridZ[cvy][cvx] ) / SJ_FLUID_CELL_SIZE;
				}
				else if( vC && vL && idMath::Fabs( cornerGridZ[cvy][cvx] - cornerGridZ[cvy][cvx - 1] ) <= 16.0f )
				{
					dzdx = ( cornerGridZ[cvy][cvx] - cornerGridZ[cvy][cvx - 1] ) / SJ_FLUID_CELL_SIZE;
				}

				float dzdy = 0.0f;
				if( vD && vU && idMath::Fabs( cornerGridZ[cvy + 1][cvx] - cornerGridZ[cvy - 1][cvx] ) <= 32.0f )
				{
					dzdy = ( cornerGridZ[cvy + 1][cvx] - cornerGridZ[cvy - 1][cvx] ) / ( 2.0f * SJ_FLUID_CELL_SIZE );
				}
				else if( vU && vC && idMath::Fabs( cornerGridZ[cvy + 1][cvx] - cornerGridZ[cvy][cvx] ) <= 16.0f )
				{
					dzdy = ( cornerGridZ[cvy + 1][cvx] - cornerGridZ[cvy][cvx] ) / SJ_FLUID_CELL_SIZE;
				}
				else if( vC && vD && idMath::Fabs( cornerGridZ[cvy][cvx] - cornerGridZ[cvy - 1][cvx] ) <= 16.0f )
				{
					dzdy = ( cornerGridZ[cvy][cvx] - cornerGridZ[cvy - 1][cvx] ) / SJ_FLUID_CELL_SIZE;
				}

				idVec3 n( -dzdx, -dzdy, 1.0f );
				n.Normalize();
				cornerGridNormal[vy][vx] = n;
			}
		}
	}

	auto sampleFallbackCornerZ = [&]( const sjFluidVisualCell_t& refCell, int vx, int vy, bool& outValid ) -> float
	{
		const float refSurfZ = FV_GetCellSurfaceZ( refCell );
		const sjFluidVisualCell_t* nbrs[4];
		int numNbrs = 0;
		float maxOpenSurfZ = -1.0e30f;
		for( int oy = 0; oy <= 1; ++oy )
		{
			for( int ox = 0; ox <= 1; ++ox )
			{
				const sjFluidVisualCell_t* nc = FindCellInGrid( grid, gridCount, vx - ox, vy - oy, refSurfZ, refCell.floorZ, refCell.ceilingZ );
				if( nc != NULL )
				{
					const float nSurfZ = FV_GetCellSurfaceZ( *nc );
					if( idMath::Fabs( nSurfZ - refSurfZ ) <= 16.0f )
					{
						nbrs[numNbrs++] = nc;
						if( !FV_IsCellCeilingPinned( *nc ) )
						{
							maxOpenSurfZ = Max( maxOpenSurfZ, nSurfZ );
						}
					}
				}
			}
		}

		float sum = 0.0f;
		int count = 0;
		for( int ni = 0; ni < numNbrs; ++ni )
		{
			const sjFluidVisualCell_t* nc = nbrs[ni];
			if( FV_IsCellCeilingPinned( *nc ) && maxOpenSurfZ > nc->ceilingZ + 0.25f )
			{
				continue;
			}
			sum += FV_GetCellSurfaceZ( *nc );
			++count;
		}

		if( count > 0 )
		{
			outValid = true;
			float z = sum / float( count );
			if( refCell.ceilingZ > refCell.floorZ )
			{
				z = Min( z, FV_GetCellCeilingCapZ( refCell ) );
			}
			return z;
		}
		outValid = false;
		return refSurfZ;
	};

	auto evalCellCornerZ = [&]( const sjFluidVisualCell_t& c, int vx, int vy ) -> float
	{
		if( !hasMultiSpan && cornerGridValid[vy + 1][vx + 1] != 0u )
		{
			const float gz = cornerGridZ[vy + 1][vx + 1];
			if( c.ceilingZ > c.floorZ )
			{
				return Min( gz, FV_GetCellCeilingCapZ( c ) );
			}
			return gz;
		}
		bool validC = false;
		return sampleFallbackCornerZ( c, vx, vy, validC );
	};

	auto sampleFallbackCornerNormal = [&]( const sjFluidVisualCell_t& refCell, int vx, int vy ) -> idVec3
	{
		bool vC = false, vL = false, vR = false, vD = false, vU = false;
		const float zC = sampleFallbackCornerZ( refCell, vx, vy, vC );
		const float zL = sampleFallbackCornerZ( refCell, vx - 1, vy, vL );
		const float zR = sampleFallbackCornerZ( refCell, vx + 1, vy, vR );
		const float zD = sampleFallbackCornerZ( refCell, vx, vy - 1, vD );
		const float zU = sampleFallbackCornerZ( refCell, vx, vy + 1, vU );

		float dzdx = 0.0f;
		if( vL && vR && idMath::Fabs( zR - zL ) <= 32.0f )
		{
			dzdx = ( zR - zL ) / ( 2.0f * SJ_FLUID_CELL_SIZE );
		}
		else if( vR && vC && idMath::Fabs( zR - zC ) <= 16.0f )
		{
			dzdx = ( zR - zC ) / SJ_FLUID_CELL_SIZE;
		}
		else if( vC && vL && idMath::Fabs( zC - zL ) <= 16.0f )
		{
			dzdx = ( zC - zL ) / SJ_FLUID_CELL_SIZE;
		}

		float dzdy = 0.0f;
		if( vD && vU && idMath::Fabs( zU - zD ) <= 32.0f )
		{
			dzdy = ( zU - zD ) / ( 2.0f * SJ_FLUID_CELL_SIZE );
		}
		else if( vU && vC && idMath::Fabs( zU - zC ) <= 16.0f )
		{
			dzdy = ( zU - zC ) / SJ_FLUID_CELL_SIZE;
		}
		else if( vC && vD && idMath::Fabs( zC - zD ) <= 16.0f )
		{
			dzdy = ( zC - zD ) / SJ_FLUID_CELL_SIZE;
		}

		idVec3 n( -dzdx, -dzdy, 1.0f );
		n.Normalize();
		return n;
	};

	idList<idDrawVert> verts;
	idList<triIndex_t> indexes;
	int surfId = 0;
	bool tileHasLava = false;

	static const int kCornerDx[4] = { 0, 1, 1, 0 };
	static const int kCornerDy[4] = { 0, 0, 1, 1 };

	struct edgeDesc_t
	{
		int		dx;
		int		dy;
		int		c0;
		int		c1;
		idVec3	normal;
		uint8_t	solidBit;
	};
	static const edgeDesc_t kEdges[4] =
	{
		{  0, -1, 0, 1, idVec3(  0.0f, -1.0f, 0.0f ), static_cast<uint8_t>( 1u << 3 ) },
		{  1,  0, 1, 2, idVec3(  1.0f,  0.0f, 0.0f ), static_cast<uint8_t>( 1u << 0 ) },
		{  0,  1, 2, 3, idVec3(  0.0f,  1.0f, 0.0f ), static_cast<uint8_t>( 1u << 2 ) },
		{ -1,  0, 3, 0, idVec3( -1.0f,  0.0f, 0.0f ), static_cast<uint8_t>( 1u << 1 ) }
	};
	static const int kEdgeStepDx[4] = { 1, 0, -1, 0 };
	static const int kEdgeStepDy[4] = { 0, 1, 0, -1 };

	const float tileDistSq = FV_TileClosestDistSqXY( tile.tileX, tile.tileY, lodViewOrigin );
	const bool useFineSubdiv = !hasMultiSpan && ( tileDistSq <= Square( kFluidFineSubdivDistU ) );

	// Pre-filter displacers whose XY bounds expanded by 24u overlap this tile's [-8..264] fine evaluation region.
	idList<const sjFluidDisplacer_t*> tileDisplacers;
	if( useFineSubdiv && allDisplacers.Num() > 0 )
	{
		const float minX = tileOriginX - 8.0f;
		const float maxX = tileOriginX + 264.0f;
		const float minY = tileOriginY - 8.0f;
		const float maxY = tileOriginY + 264.0f;
		for( int di = 0; di < allDisplacers.Num(); ++di )
		{
			const sjFluidDisplacer_t& d = allDisplacers[di];
			if( d.worldBounds[1].x + 24.0f >= minX && d.worldBounds[0].x - 24.0f <= maxX &&
				d.worldBounds[1].y + 24.0f >= minY && d.worldBounds[0].y - 24.0f <= maxY )
			{
				tileDisplacers.Append( &d );
			}
		}
	}

	auto sampleWave2x2 = [&]( int sx, int sy ) -> float
	{
		if( entry.wave == NULL )
		{
			return 0.0f;
		}
		const tileWaveState_t& w = *entry.wave;
		const int wy0 = sy + 1;
		const int wy1 = sy + 2;
		const int wx0 = sx + 1;
		const int wx1 = sx + 2;
		float sum = 0.0f;
		int cnt = 0;
		if( w.openMask[wy0][wx0] != 0u ) { sum += w.curr[wy0][wx0]; ++cnt; }
		if( w.openMask[wy0][wx1] != 0u ) { sum += w.curr[wy0][wx1]; ++cnt; }
		if( w.openMask[wy1][wx0] != 0u ) { sum += w.curr[wy1][wx0]; ++cnt; }
		if( w.openMask[wy1][wx1] != 0u ) { sum += w.curr[wy1][wx1]; ++cnt; }
		return ( cnt > 0 ) ? ( sum / float( cnt ) ) : 0.0f;
	};

	// Precompute 4u height field subZ[67][67] (sx, sy in [-1..65]) and smooth central-difference
	// 3D vertex normals subNorm[65][65] (sx, sy in [0..64]) for fine single-span near tiles.
	if( useFineSubdiv )
	{
		for( int sy = -1; sy <= kFluidSubDim + 1; ++sy )
		{
			const int cy = ( sy >= 0 ) ? ( sy >> 2 ) : -1;
			const float fy = float( sy - cy * kFluidSubDiv ) * 0.25f;
			const int cvy = cy + 1;
			const float wy = tileOriginY + float( sy ) * kFluidSubPitchU;
			const int oyMin = ( ( sy & 3 ) == 0 ) ? -1 : 0;

			for( int sx = -1; sx <= kFluidSubDim + 1; ++sx )
			{
				const int cx = ( sx >= 0 ) ? ( sx >> 2 ) : -1;
				const float fx = float( sx - cx * kFluidSubDiv ) * 0.25f;
				const int cvx = cx + 1;
				const float wx = tileOriginX + float( sx ) * kFluidSubPitchU;
				const int oxMin = ( ( sx & 3 ) == 0 ) ? -1 : 0;

				float hBase = 0.0f;
				bool validBase = false;
				if( fx == 0.0f && fy == 0.0f )
				{
					if( cornerGridValid[cvy][cvx] != 0u )
					{
						hBase = cornerGridZ[cvy][cvx];
						validBase = true;
					}
				}
				else
				{
					const float w00 = ( 1.0f - fx ) * ( 1.0f - fy );
					const float w10 = fx * ( 1.0f - fy );
					const float w01 = ( 1.0f - fx ) * fy;
					const float w11 = fx * fy;
					float zSum = 0.0f;
					float wSum = 0.0f;
					if( w00 > 0.0f && cornerGridValid[cvy][cvx] != 0u )
					{
						zSum += w00 * cornerGridZ[cvy][cvx];
						wSum += w00;
					}
					if( w10 > 0.0f && cornerGridValid[cvy][cvx + 1] != 0u )
					{
						zSum += w10 * cornerGridZ[cvy][cvx + 1];
						wSum += w10;
					}
					if( w01 > 0.0f && cornerGridValid[cvy + 1][cvx] != 0u )
					{
						zSum += w01 * cornerGridZ[cvy + 1][cvx];
						wSum += w01;
					}
					if( w11 > 0.0f && cornerGridValid[cvy + 1][cvx + 1] != 0u )
					{
						zSum += w11 * cornerGridZ[cvy + 1][cvx + 1];
						wSum += w11;
					}
					if( wSum > 1.0e-5f )
					{
						hBase = ( wSum > 0.9999f ) ? zSum : ( zSum / wSum );
						validBase = true;
					}
				}

				// Symmetric local floor/ceiling clearance across all wet cells touching (sx, sy).
				// Dry exterior sub-vertices (hasTouchCell == false) stay subValid = 0 so perimeter
				// vertex normals use one-sided wet interior differences instead of flat wall extrapolation.
				float localFloorZ = -1.0e30f;
				float localCeilCapZ = 1.0e30f;
				bool hasTouchCell = false;
				bool anyCeilingPinned = false;
				for( int oy = oyMin; oy <= 0; ++oy )
				{
					const int gy = cy + oy + 2;
					if( gy < 0 || gy >= 20 )
					{
						continue;
					}
					for( int ox = oxMin; ox <= 0; ++ox )
					{
						const int gx = cx + ox + 2;
						if( gx < 0 || gx >= 20 || gridCount[gx][gy] != 1 )
						{
							continue;
						}
						const sjFluidVisualCell_t* nc = grid[gx][gy][0];
						hasTouchCell = true;
						localFloorZ = Max( localFloorZ, nc->floorZ );
						localCeilCapZ = Min( localCeilCapZ, FV_GetCellCeilingCapZ( *nc ) );
						if( FV_IsCellCeilingPinned( *nc ) )
						{
							anyCeilingPinned = true;
						}
					}
				}

				if( !validBase || !hasTouchCell )
				{
					g_fineScratch.subZ[sy + 1][sx + 1] = 0.0f;
					g_fineScratch.subValid[sy + 1][sx + 1] = 0u;
					continue;
				}

				const float dxView = wx - lodViewOrigin.x;
				const float dyView = wy - lodViewOrigin.y;
				const float distToViewXY = idMath::Sqrt( dxView * dxView + dyView * dyView );
				float detailFade = 1.0f - FV_FluidSmoothStep( 832.0f, kFluidFineSubdivDistU, distToViewXY );
				if( hasTouchCell )
				{
					if( anyCeilingPinned )
					{
						detailFade = 0.0f;
					}
					else
					{
						const float floorClear = hBase - localFloorZ;
						if( floorClear < 1.5f )
						{
							detailFade *= FV_FluidSmoothStep( 0.05f, 1.5f, floorClear );
						}
						if( localCeilCapZ < 1.0e20f )
						{
							const float ceilClear = localCeilCapZ - hBase;
							if( ceilClear < 2.0f )
							{
								detailFade *= FV_FluidSmoothStep( 0.05f, 2.0f, ceilClear );
							}
						}
					}
				}

				float zFinal = hBase;
				if( detailFade > 1.0e-4f )
				{
					const float hWave = sampleWave2x2( sx, sy );
					const float hHull = EvalHullMeniscusHeight( tileDisplacers, wx, wy, hBase );
					float disp = ( hWave + hHull ) * detailFade;
					if( hasTouchCell )
					{
						const float minDisp = Min( 0.0f, localFloorZ - hBase );
						const float maxDisp = ( localCeilCapZ < 1.0e20f ) ? Max( 0.0f, localCeilCapZ - hBase ) : 1.0e20f;
						disp = idMath::ClampFloat( minDisp, maxDisp, disp );
					}
					zFinal = hBase + disp;
				}

				g_fineScratch.subZ[sy + 1][sx + 1] = zFinal;
				g_fineScratch.subValid[sy + 1][sx + 1] = 1u;
			}
		}

		for( int sy = 0; sy <= kFluidSubDim; ++sy )
		{
			for( int sx = 0; sx <= kFluidSubDim; ++sx )
			{
				const bool vC = ( g_fineScratch.subValid[sy + 1][sx + 1] != 0u );
				const bool vL = ( g_fineScratch.subValid[sy + 1][sx] != 0u );
				const bool vR = ( g_fineScratch.subValid[sy + 1][sx + 2] != 0u );
				const bool vD = ( g_fineScratch.subValid[sy][sx + 1] != 0u );
				const bool vU = ( g_fineScratch.subValid[sy + 2][sx + 1] != 0u );

				float dzdx = 0.0f;
				if( vL && vR && idMath::Fabs( g_fineScratch.subZ[sy + 1][sx + 2] - g_fineScratch.subZ[sy + 1][sx] ) <= 16.0f )
				{
					dzdx = ( g_fineScratch.subZ[sy + 1][sx + 2] - g_fineScratch.subZ[sy + 1][sx] ) * ( 1.0f / ( 2.0f * kFluidSubPitchU ) );
				}
				else if( vR && vC && idMath::Fabs( g_fineScratch.subZ[sy + 1][sx + 2] - g_fineScratch.subZ[sy + 1][sx + 1] ) <= 8.0f )
				{
					dzdx = ( g_fineScratch.subZ[sy + 1][sx + 2] - g_fineScratch.subZ[sy + 1][sx + 1] ) * ( 1.0f / kFluidSubPitchU );
				}
				else if( vC && vL && idMath::Fabs( g_fineScratch.subZ[sy + 1][sx + 1] - g_fineScratch.subZ[sy + 1][sx] ) <= 8.0f )
				{
					dzdx = ( g_fineScratch.subZ[sy + 1][sx + 1] - g_fineScratch.subZ[sy + 1][sx] ) * ( 1.0f / kFluidSubPitchU );
				}

				float dzdy = 0.0f;
				if( vD && vU && idMath::Fabs( g_fineScratch.subZ[sy + 2][sx + 1] - g_fineScratch.subZ[sy][sx + 1] ) <= 16.0f )
				{
					dzdy = ( g_fineScratch.subZ[sy + 2][sx + 1] - g_fineScratch.subZ[sy][sx + 1] ) * ( 1.0f / ( 2.0f * kFluidSubPitchU ) );
				}
				else if( vU && vC && idMath::Fabs( g_fineScratch.subZ[sy + 2][sx + 1] - g_fineScratch.subZ[sy + 1][sx + 1] ) <= 8.0f )
				{
					dzdy = ( g_fineScratch.subZ[sy + 2][sx + 1] - g_fineScratch.subZ[sy + 1][sx + 1] ) * ( 1.0f / kFluidSubPitchU );
				}
				else if( vC && vD && idMath::Fabs( g_fineScratch.subZ[sy + 1][sx + 1] - g_fineScratch.subZ[sy][sx + 1] ) <= 8.0f )
				{
					dzdy = ( g_fineScratch.subZ[sy + 1][sx + 1] - g_fineScratch.subZ[sy][sx + 1] ) * ( 1.0f / kFluidSubPitchU );
				}

				idVec3 n( -dzdx, -dzdy, 1.0f );
				n.Normalize();
				g_fineScratch.subNorm[sy][sx] = n;
			}
		}
	}

	for( int elemInt = 0; elemInt < SJ_NUM_LIQUID_ELEMS; ++elemInt )
	{
		const sjFluidElement_t elem = static_cast<sjFluidElement_t>( elemInt );
		const idMaterial* mat = g_fvFluidMaterials[elemInt];
		if( mat == NULL )
		{
			continue;
		}

		verts.SetNum( 0 );
		indexes.SetNum( 0 );

		// Weld shared top-surface vertices continuously across the full tile with world-scale [0..2] UVs
		// (1.0 UV = 128u; fract(2.0) == 0.0 matches adjacent tiles seamlessly with s_MaterialWrap).
		int sharedTopVert[SJ_FLUID_TILE_DIM + 1][SJ_FLUID_TILE_DIM + 1];
		memset( sharedTopVert, 0xFF, sizeof( sharedTopVert ) );
		if( useFineSubdiv )
		{
			memset( g_fineScratch.sharedSubVert, 0xFF, sizeof( g_fineScratch.sharedSubVert ) );
		}

		auto flushSurface = [&]()
		{
			if( verts.Num() > 0 && indexes.Num() > 0 )
			{
				srfTriangles_t* tris = entry.model->AllocSurfaceTriangles( verts.Num(), indexes.Num() );
				memcpy( tris->verts, verts.Ptr(), size_t( verts.Num() ) * sizeof( idDrawVert ) );
				tris->numVerts = verts.Num();
				memcpy( tris->indexes, indexes.Ptr(), size_t( indexes.Num() ) * sizeof( triIndex_t ) );
				tris->numIndexes = indexes.Num();
				tris->tangentsCalculated = true;
				SIMDProcessor->MinMax( tris->bounds[0], tris->bounds[1], tris->verts, tris->numVerts );
				R_AllocStaticTriSurfSilIndexes( tris, tris->numIndexes );
				memcpy( tris->silIndexes, tris->indexes, size_t( tris->numIndexes ) * sizeof( triIndex_t ) );

				modelSurface_t surf = {};
				surf.id = surfId++;
				surf.shader = mat;
				surf.geometry = tris;
				entry.model->AddSurface( surf );
			}
			verts.SetNum( 0 );
			indexes.SetNum( 0 );
			memset( sharedTopVert, 0xFF, sizeof( sharedTopVert ) );
			if( useFineSubdiv )
			{
				memset( g_fineScratch.sharedSubVert, 0xFF, sizeof( g_fineScratch.sharedSubVert ) );
			}
		};

		auto emitSkirtSegment = [&](
			const idVec3& pA,
			const idVec3& pB,
			float botZA,
			float botZB,
			float uA,
			float uB,
			const idVec3& edgeNormal )
		{
			idVec3 skirtTang( pB.x - pA.x, pB.y - pA.y, 0.0f );
			skirtTang -= edgeNormal * ( edgeNormal * skirtTang );
			if( skirtTang.Normalize() <= 1.0e-5f )
			{
				skirtTang.Set( 1.0f, 0.0f, 0.0f );
			}
			if( uB < uA )
			{
				skirtTang = -skirtTang;
			}
			const idVec3 skirtBitang( 0.0f, 0.0f, -1.0f );

			const float maxDrop = Max( pA.z - botZA, pB.z - botZB );
			const int numStrips = idMath::ClampInt( 1, 256, idMath::Ftoi( idMath::Ceil( maxDrop / kFluidMacroTileU ) ) );
			for( int strip = 0; strip < numStrips; ++strip )
			{
				const float drop0 = float( strip ) * kFluidMacroTileU;
				const float drop1 = float( strip + 1 ) * kFluidMacroTileU;
				const float zTopA = Max( botZA, pA.z - drop0 );
				const float zBotA = Max( botZA, pA.z - drop1 );
				const float zTopB = Max( botZB, pB.z - drop0 );
				const float zBotB = Max( botZB, pB.z - drop1 );
				const bool hasTri0 = ( zTopA > zBotA + 1.0e-4f );
				const bool hasTri1 = ( zTopB > zBotB + 1.0e-4f );
				if( !hasTri0 && !hasTri1 )
				{
					continue;
				}
				if( verts.Num() + 64 > 65535 )
				{
					flushSurface();
				}
				const float vTopA = -zTopA / kFluidMacroTileU;
				const float vBotA = -zBotA / kFluidMacroTileU;
				const float vTopB = -zTopB / kFluidMacroTileU;
				const float vBotB = -zBotB / kFluidMacroTileU;

				const int sb = verts.Num();
				const idVec3 sPts[4] =
				{
					idVec3( pA.x, pA.y, zTopA ),
					idVec3( pA.x, pA.y, zBotA ),
					idVec3( pB.x, pB.y, zBotB ),
					idVec3( pB.x, pB.y, zTopB )
				};
				const idVec2 sUvs[4] =
				{
					idVec2( uA, vTopA ),
					idVec2( uA, vBotA ),
					idVec2( uB, vBotB ),
					idVec2( uB, vTopB )
				};
				for( int k = 0; k < 4; ++k )
				{
					idDrawVert& dv = verts.Alloc();
					dv.Clear();
					dv.xyz = sPts[k];
					dv.SetTexCoord( sUvs[k] );
					dv.SetNormal( edgeNormal );
					dv.SetTangent( skirtTang );
					dv.SetBiTangent( skirtBitang );
					dv.color[0] = 255;
					dv.color[1] = 255;
					dv.color[2] = 255;
					dv.color[3] = 255;
				}
				if( hasTri0 )
				{
					indexes.Append( static_cast<triIndex_t>( sb + 0 ) );
					indexes.Append( static_cast<triIndex_t>( sb + 2 ) );
					indexes.Append( static_cast<triIndex_t>( sb + 1 ) );
				}
				if( hasTri1 )
				{
					indexes.Append( static_cast<triIndex_t>( sb + 0 ) );
					indexes.Append( static_cast<triIndex_t>( sb + 3 ) );
					indexes.Append( static_cast<triIndex_t>( sb + 2 ) );
				}
			}
		};

		if( elem == SJ_ELEM_LAVA )
		{
			static_assert( SJ_ELEM_LAVA == SJ_NUM_LIQUID_ELEMS - 1, "SJ_ELEM_LAVA must run last so g_fineScratch can be reused safely" );
			if( !tileHasAnyLava )
			{
				continue;
			}

			bool lavaHasMultiSpan = false;
			for( int gy = 0; gy < 20 && !lavaHasMultiSpan; ++gy )
			{
				for( int gx = 0; gx < 20; ++gx )
				{
					if( lavaGridCount[gx][gy] > 1 )
					{
						lavaHasMultiSpan = true;
						break;
					}
				}
			}

			float lavaCornerZ[19][19] = {};
			uint8_t lavaCornerValid[19][19] = {};
			idVec3 lavaCornerNormal[17][17];
			if( !lavaHasMultiSpan )
			{
				for( int vy = -1; vy <= 17; ++vy )
				{
					const int cvy = vy + 1;
					for( int vx = -1; vx <= 17; ++vx )
					{
						const int cvx = vx + 1;
						const sjFluidVisualCell_t* nbrs[4];
						int numNbrs = 0;
						float maxFloor = -1.0e30f;
						float minEffCeil = 1.0e30f;
						float maxOpenLavaTopZ = -1.0e30f;
						bool anySubmerged = false;
						for( int oy = 0; oy <= 1; ++oy )
						{
							for( int ox = 0; ox <= 1; ++ox )
							{
								const int gx = vx - ox + 2;
								const int gy = vy - oy + 2;
								if( lavaGridCount[gx][gy] == 1 )
								{
									const sjFluidVisualCell_t* nc = lavaGrid[gx][gy][0];
									nbrs[numNbrs++] = nc;
									const float nBotZ = FV_GetCellLavaBottomZ( *nc );
									maxFloor = Max( maxFloor, nBotZ );
									const float effCeil = ( nc->ceilingZ > nBotZ ) ? nc->ceilingZ : 1.0e30f;
									minEffCeil = Min( minEffCeil, effCeil );
									if( nc->topElement != SJ_ELEM_LAVA )
									{
										anySubmerged = true;
									}
									if( !FV_IsCellLavaCeilingPinned( *nc ) )
									{
										maxOpenLavaTopZ = Max( maxOpenLavaTopZ, FV_GetCellLavaTopZ( *nc ) );
									}
								}
							}
						}
						if( numNbrs == 0 || minEffCeil <= maxFloor + 0.5f )
						{
							continue;
						}
						float minZ = 1.0e30f;
						float maxZ = -1.0e30f;
						float sum = 0.0f;
						int cnt = 0;
						for( int ni = 0; ni < numNbrs; ++ni )
						{
							const sjFluidVisualCell_t* nc = nbrs[ni];
							if( FV_IsCellLavaCeilingPinned( *nc ) && maxOpenLavaTopZ > nc->ceilingZ + 0.25f )
							{
								continue;
							}
							const float nTopZ = FV_GetCellLavaTopZ( *nc );
							sum += nTopZ;
							minZ = Min( minZ, nTopZ );
							maxZ = Max( maxZ, nTopZ );
							++cnt;
						}
						if( cnt > 0 && ( maxZ - minZ ) <= 16.0f )
						{
							float meanZ = sum / float( cnt );
							// No 0.04u shoreline flattening on molten lava: viscous magma keeps thick vertical walls.
							if( anySubmerged && !hasMultiSpan && cornerGridValid[cvy][cvx] != 0u && cornerGridZ[cvy][cvx] > maxFloor + 0.15f )
							{
								meanZ = Max( maxFloor, Min( meanZ, cornerGridZ[cvy][cvx] - 0.10f ) );
							}
							lavaCornerZ[cvy][cvx] = meanZ;
							lavaCornerValid[cvy][cvx] = 1u;
						}
					}
				}

				for( int vy = 0; vy <= 16; ++vy )
				{
					const int cvy = vy + 1;
					for( int vx = 0; vx <= 16; ++vx )
					{
						const int cvx = vx + 1;
						const bool vC = ( lavaCornerValid[cvy][cvx] != 0u );
						const bool vL = ( lavaCornerValid[cvy][cvx - 1] != 0u );
						const bool vR = ( lavaCornerValid[cvy][cvx + 1] != 0u );
						const bool vD = ( lavaCornerValid[cvy - 1][cvx] != 0u );
						const bool vU = ( lavaCornerValid[cvy + 1][cvx] != 0u );

						float dzdx = 0.0f;
						if( vL && vR && idMath::Fabs( lavaCornerZ[cvy][cvx + 1] - lavaCornerZ[cvy][cvx - 1] ) <= 32.0f )
						{
							dzdx = ( lavaCornerZ[cvy][cvx + 1] - lavaCornerZ[cvy][cvx - 1] ) / ( 2.0f * SJ_FLUID_CELL_SIZE );
						}
						else if( vR && vC && idMath::Fabs( lavaCornerZ[cvy][cvx + 1] - lavaCornerZ[cvy][cvx] ) <= 16.0f )
						{
							dzdx = ( lavaCornerZ[cvy][cvx + 1] - lavaCornerZ[cvy][cvx] ) / SJ_FLUID_CELL_SIZE;
						}
						else if( vC && vL && idMath::Fabs( lavaCornerZ[cvy][cvx] - lavaCornerZ[cvy][cvx - 1] ) <= 16.0f )
						{
							dzdx = ( lavaCornerZ[cvy][cvx] - lavaCornerZ[cvy][cvx - 1] ) / SJ_FLUID_CELL_SIZE;
						}

						float dzdy = 0.0f;
						if( vD && vU && idMath::Fabs( lavaCornerZ[cvy + 1][cvx] - lavaCornerZ[cvy - 1][cvx] ) <= 32.0f )
						{
							dzdy = ( lavaCornerZ[cvy + 1][cvx] - lavaCornerZ[cvy - 1][cvx] ) / ( 2.0f * SJ_FLUID_CELL_SIZE );
						}
						else if( vU && vC && idMath::Fabs( lavaCornerZ[cvy + 1][cvx] - lavaCornerZ[cvy][cvx] ) <= 16.0f )
						{
							dzdy = ( lavaCornerZ[cvy + 1][cvx] - lavaCornerZ[cvy][cvx] ) / SJ_FLUID_CELL_SIZE;
						}
						else if( vC && vD && idMath::Fabs( lavaCornerZ[cvy][cvx] - lavaCornerZ[cvy - 1][cvx] ) <= 16.0f )
						{
							dzdy = ( lavaCornerZ[cvy][cvx] - lavaCornerZ[cvy - 1][cvx] ) / SJ_FLUID_CELL_SIZE;
						}

						idVec3 n( -dzdx, -dzdy, 1.0f );
						n.Normalize();
						lavaCornerNormal[vy][vx] = n;
					}
				}
			}

			auto sampleLavaFallbackCornerZ = [&]( const sjFluidVisualCell_t& refCell, int vx, int vy, bool& outValid ) -> float
			{
				const float refTopZ = FV_GetCellLavaTopZ( refCell );
				const float refBotZ = FV_GetCellLavaBottomZ( refCell );
				const sjFluidVisualCell_t* nbrs[4];
				int numNbrs = 0;
				float maxOpenTopZ = -1.0e30f;
				for( int oy = 0; oy <= 1; ++oy )
				{
					for( int ox = 0; ox <= 1; ++ox )
					{
						const sjFluidVisualCell_t* nc = FindLavaCellInGrid( lavaGrid, lavaGridCount, vx - ox, vy - oy, refTopZ, refBotZ, refCell.ceilingZ );
						if( nc != NULL )
						{
							const float nTopZ = FV_GetCellLavaTopZ( *nc );
							if( idMath::Fabs( nTopZ - refTopZ ) <= 16.0f )
							{
								nbrs[numNbrs++] = nc;
								if( !FV_IsCellLavaCeilingPinned( *nc ) )
								{
									maxOpenTopZ = Max( maxOpenTopZ, nTopZ );
								}
							}
						}
					}
				}

				float sum = 0.0f;
				int count = 0;
				for( int ni = 0; ni < numNbrs; ++ni )
				{
					const sjFluidVisualCell_t* nc = nbrs[ni];
					if( FV_IsCellLavaCeilingPinned( *nc ) && maxOpenTopZ > nc->ceilingZ + 0.25f )
					{
						continue;
					}
					sum += FV_GetCellLavaTopZ( *nc );
					++count;
				}

				if( count > 0 )
				{
					outValid = true;
					float z = sum / float( count );
					if( refCell.ceilingZ > refBotZ )
					{
						z = Min( z, FV_GetCellCeilingCapZ( refCell ) );
					}
					if( refCell.topElement != SJ_ELEM_LAVA )
					{
						const float surfZ = FV_GetCellSurfaceZ( refCell );
						if( surfZ > refBotZ + 0.20f )
						{
							z = Max( refBotZ, Min( z, surfZ - 0.10f ) );
						}
					}
					return z;
				}
				outValid = false;
				return refTopZ;
			};

			auto evalLavaCellCornerZ = [&]( const sjFluidVisualCell_t& c, int vx, int vy ) -> float
			{
				const float botZ = FV_GetCellLavaBottomZ( c );
				if( !lavaHasMultiSpan && lavaCornerValid[vy + 1][vx + 1] != 0u )
				{
					float gz = lavaCornerZ[vy + 1][vx + 1];
					if( c.ceilingZ > botZ )
					{
						gz = Min( gz, FV_GetCellCeilingCapZ( c ) );
					}
					return gz;
				}
				bool validC = false;
				return sampleLavaFallbackCornerZ( c, vx, vy, validC );
			};

			auto sampleLavaFallbackCornerNormal = [&]( const sjFluidVisualCell_t& refCell, int vx, int vy ) -> idVec3
			{
				bool vC = false, vL = false, vR = false, vD = false, vU = false;
				const float zC = sampleLavaFallbackCornerZ( refCell, vx, vy, vC );
				const float zL = sampleLavaFallbackCornerZ( refCell, vx - 1, vy, vL );
				const float zR = sampleLavaFallbackCornerZ( refCell, vx + 1, vy, vR );
				const float zD = sampleLavaFallbackCornerZ( refCell, vx, vy - 1, vD );
				const float zU = sampleLavaFallbackCornerZ( refCell, vx, vy + 1, vU );

				float dzdx = 0.0f;
				if( vL && vR && idMath::Fabs( zR - zL ) <= 32.0f )
				{
					dzdx = ( zR - zL ) / ( 2.0f * SJ_FLUID_CELL_SIZE );
				}
				else if( vR && vC && idMath::Fabs( zR - zC ) <= 16.0f )
				{
					dzdx = ( zR - zC ) / SJ_FLUID_CELL_SIZE;
				}
				else if( vC && vL && idMath::Fabs( zC - zL ) <= 16.0f )
				{
					dzdx = ( zC - zL ) / SJ_FLUID_CELL_SIZE;
				}

				float dzdy = 0.0f;
				if( vD && vU && idMath::Fabs( zU - zD ) <= 32.0f )
				{
					dzdy = ( zU - zD ) / ( 2.0f * SJ_FLUID_CELL_SIZE );
				}
				else if( vU && vC && idMath::Fabs( zU - zC ) <= 16.0f )
				{
					dzdy = ( zU - zC ) / SJ_FLUID_CELL_SIZE;
				}
				else if( vC && vD && idMath::Fabs( zC - zD ) <= 16.0f )
				{
					dzdy = ( zC - zD ) / SJ_FLUID_CELL_SIZE;
				}

				idVec3 n( -dzdx, -dzdy, 1.0f );
				n.Normalize();
				return n;
			};

			const bool useFineLava = useFineSubdiv && !lavaHasMultiSpan;
			if( useFineLava )
			{
				for( int sy = -1; sy <= kFluidSubDim + 1; ++sy )
				{
					const int cy = ( sy >= 0 ) ? ( sy >> 2 ) : -1;
					const float fy = float( sy - cy * kFluidSubDiv ) * 0.25f;
					const int cvy = cy + 1;
					const float wy = tileOriginY + float( sy ) * kFluidSubPitchU;
					const int oyMin = ( ( sy & 3 ) == 0 ) ? -1 : 0;

					for( int sx = -1; sx <= kFluidSubDim + 1; ++sx )
					{
						// Capture overlying top-fluid fine height before overwriting g_fineScratch in-place.
						const float topFluidSubZ = g_fineScratch.subZ[sy + 1][sx + 1];
						const bool hasTopFluidSub = ( g_fineScratch.subValid[sy + 1][sx + 1] != 0u );

						const int cx = ( sx >= 0 ) ? ( sx >> 2 ) : -1;
						const float fx = float( sx - cx * kFluidSubDiv ) * 0.25f;
						const int cvx = cx + 1;
						const float wx = tileOriginX + float( sx ) * kFluidSubPitchU;
						const int oxMin = ( ( sx & 3 ) == 0 ) ? -1 : 0;

						float hBase = 0.0f;
						bool validBase = false;
						if( fx == 0.0f && fy == 0.0f )
						{
							if( lavaCornerValid[cvy][cvx] != 0u )
							{
								hBase = lavaCornerZ[cvy][cvx];
								validBase = true;
							}
						}
						else
						{
							const float w00 = ( 1.0f - fx ) * ( 1.0f - fy );
							const float w10 = fx * ( 1.0f - fy );
							const float w01 = ( 1.0f - fx ) * fy;
							const float w11 = fx * fy;
							float zSum = 0.0f;
							float wSum = 0.0f;
							if( w00 > 0.0f && lavaCornerValid[cvy][cvx] != 0u )
							{
								zSum += w00 * lavaCornerZ[cvy][cvx];
								wSum += w00;
							}
							if( w10 > 0.0f && lavaCornerValid[cvy][cvx + 1] != 0u )
							{
								zSum += w10 * lavaCornerZ[cvy][cvx + 1];
								wSum += w10;
							}
							if( w01 > 0.0f && lavaCornerValid[cvy + 1][cvx] != 0u )
							{
								zSum += w01 * lavaCornerZ[cvy + 1][cvx];
								wSum += w01;
							}
							if( w11 > 0.0f && lavaCornerValid[cvy + 1][cvx + 1] != 0u )
							{
								zSum += w11 * lavaCornerZ[cvy + 1][cvx + 1];
								wSum += w11;
							}
							if( wSum > 1.0e-5f )
							{
								hBase = ( wSum > 0.9999f ) ? zSum : ( zSum / wSum );
								validBase = true;
							}
						}

						float localFloorZ = -1.0e30f;
						float localCeilCapZ = 1.0e30f;
						bool hasTouchCell = false;
						bool anyCeilingPinned = false;
						bool anySubmerged = false;
						for( int oy = oyMin; oy <= 0; ++oy )
						{
							const int gy = cy + oy + 2;
							if( gy < 0 || gy >= 20 )
							{
								continue;
							}
							for( int ox = oxMin; ox <= 0; ++ox )
							{
								const int gx = cx + ox + 2;
								if( gx < 0 || gx >= 20 || lavaGridCount[gx][gy] != 1 )
								{
									continue;
								}
								const sjFluidVisualCell_t* nc = lavaGrid[gx][gy][0];
								hasTouchCell = true;
								const float nBotZ = FV_GetCellLavaBottomZ( *nc );
								localFloorZ = Max( localFloorZ, nBotZ );
								if( nc->ceilingZ > nBotZ )
								{
									localCeilCapZ = Min( localCeilCapZ, FV_GetCellCeilingCapZ( *nc ) );
								}
								if( FV_IsCellLavaCeilingPinned( *nc ) )
								{
									anyCeilingPinned = true;
								}
								if( nc->topElement != SJ_ELEM_LAVA )
								{
									anySubmerged = true;
								}
							}
						}

						if( !validBase || !hasTouchCell )
						{
							g_fineScratch.subZ[sy + 1][sx + 1] = 0.0f;
							g_fineScratch.subValid[sy + 1][sx + 1] = 0u;
							continue;
						}

						const float dxView = wx - lodViewOrigin.x;
						const float dyView = wy - lodViewOrigin.y;
						const float distToViewXY = idMath::Sqrt( dxView * dxView + dyView * dyView );
						float detailFade = 1.0f - FV_FluidSmoothStep( 832.0f, kFluidFineSubdivDistU, distToViewXY );
						if( anyCeilingPinned )
						{
							detailFade = 0.0f;
						}
						else
						{
							const float floorClear = hBase - localFloorZ;
							if( floorClear < 1.5f )
							{
								detailFade *= FV_FluidSmoothStep( 0.05f, 1.5f, floorClear );
							}
							if( localCeilCapZ < 1.0e20f )
							{
								const float ceilClear = localCeilCapZ - hBase;
								if( ceilClear < 2.0f )
								{
									detailFade *= FV_FluidSmoothStep( 0.05f, 2.0f, ceilClear );
								}
							}
						}

						float zFinal = hBase;
						if( detailFade > 1.0e-4f )
						{
							const float hWave = sampleWave2x2( sx, sy );
							const float hHull = EvalHullMeniscusHeight( tileDisplacers, wx, wy, hBase );
							const float lavaDispScale = anySubmerged ? 0.20f : 0.45f;
							float disp = ( hWave + hHull ) * lavaDispScale * detailFade;
							const float minDisp = Min( 0.0f, localFloorZ - hBase );
							const float maxDisp = ( localCeilCapZ < 1.0e20f ) ? Max( 0.0f, localCeilCapZ - hBase ) : 1.0e20f;
							disp = idMath::ClampFloat( minDisp, maxDisp, disp );
							zFinal = hBase + disp;
						}

						if( anySubmerged && hasTopFluidSub && topFluidSubZ > localFloorZ + 0.15f )
						{
							zFinal = Max( localFloorZ, Min( zFinal, topFluidSubZ - 0.12f ) );
						}

						g_fineScratch.subZ[sy + 1][sx + 1] = zFinal;
						g_fineScratch.subValid[sy + 1][sx + 1] = 1u;
					}
				}

				for( int sy = 0; sy <= kFluidSubDim; ++sy )
				{
					for( int sx = 0; sx <= kFluidSubDim; ++sx )
					{
						const bool vC = ( g_fineScratch.subValid[sy + 1][sx + 1] != 0u );
						const bool vL = ( g_fineScratch.subValid[sy + 1][sx] != 0u );
						const bool vR = ( g_fineScratch.subValid[sy + 1][sx + 2] != 0u );
						const bool vD = ( g_fineScratch.subValid[sy][sx + 1] != 0u );
						const bool vU = ( g_fineScratch.subValid[sy + 2][sx + 1] != 0u );

						float dzdx = 0.0f;
						if( vL && vR && idMath::Fabs( g_fineScratch.subZ[sy + 1][sx + 2] - g_fineScratch.subZ[sy + 1][sx] ) <= 16.0f )
						{
							dzdx = ( g_fineScratch.subZ[sy + 1][sx + 2] - g_fineScratch.subZ[sy + 1][sx] ) * ( 1.0f / ( 2.0f * kFluidSubPitchU ) );
						}
						else if( vR && vC && idMath::Fabs( g_fineScratch.subZ[sy + 1][sx + 2] - g_fineScratch.subZ[sy + 1][sx + 1] ) <= 8.0f )
						{
							dzdx = ( g_fineScratch.subZ[sy + 1][sx + 2] - g_fineScratch.subZ[sy + 1][sx + 1] ) * ( 1.0f / kFluidSubPitchU );
						}
						else if( vC && vL && idMath::Fabs( g_fineScratch.subZ[sy + 1][sx + 1] - g_fineScratch.subZ[sy + 1][sx] ) <= 8.0f )
						{
							dzdx = ( g_fineScratch.subZ[sy + 1][sx + 1] - g_fineScratch.subZ[sy + 1][sx] ) * ( 1.0f / kFluidSubPitchU );
						}

						float dzdy = 0.0f;
						if( vD && vU && idMath::Fabs( g_fineScratch.subZ[sy + 2][sx + 1] - g_fineScratch.subZ[sy][sx + 1] ) <= 16.0f )
						{
							dzdy = ( g_fineScratch.subZ[sy + 2][sx + 1] - g_fineScratch.subZ[sy][sx + 1] ) * ( 1.0f / ( 2.0f * kFluidSubPitchU ) );
						}
						else if( vU && vC && idMath::Fabs( g_fineScratch.subZ[sy + 2][sx + 1] - g_fineScratch.subZ[sy + 1][sx + 1] ) <= 8.0f )
						{
							dzdy = ( g_fineScratch.subZ[sy + 2][sx + 1] - g_fineScratch.subZ[sy + 1][sx + 1] ) * ( 1.0f / kFluidSubPitchU );
						}
						else if( vC && vD && idMath::Fabs( g_fineScratch.subZ[sy + 1][sx + 1] - g_fineScratch.subZ[sy][sx + 1] ) <= 8.0f )
						{
							dzdy = ( g_fineScratch.subZ[sy + 1][sx + 1] - g_fineScratch.subZ[sy][sx + 1] ) * ( 1.0f / kFluidSubPitchU );
						}

						idVec3 n( -dzdx, -dzdy, 1.0f );
						n.Normalize();
						g_fineScratch.subNorm[sy][sx] = n;
					}
				}
			}

			for( int ci = 0; ci < tile.cells.Num(); ++ci )
			{
				const sjFluidVisualCell_t& cell = tile.cells[ci];
				if( !FV_CellHasLavaBody( cell ) )
				{
					continue;
				}

				const int lx = cell.localX;
				const int ly = cell.localY;
				if( lx < 0 || lx >= SJ_FLUID_TILE_DIM || ly < 0 || ly >= SJ_FLUID_TILE_DIM )
				{
					continue;
				}
				tileHasLava = true;

				const float cellLavaTopZ = FV_GetCellLavaTopZ( cell );
				const float lavaBotZ = FV_GetCellLavaBottomZ( cell );
				const float cellCapZ = ( cell.ceilingZ > lavaBotZ ) ? FV_GetCellCeilingCapZ( cell ) : 1.0e30f;

				const float x0 = tileOriginX + float( lx ) * SJ_FLUID_CELL_SIZE;
				const float x1 = x0 + SJ_FLUID_CELL_SIZE;
				const float y0 = tileOriginY + float( ly ) * SJ_FLUID_CELL_SIZE;
				const float y1 = y0 + SJ_FLUID_CELL_SIZE;

				const sjFluidVisualCell_t* lavaEdgeNbr[4];
				bool lavaEdgeSolidInset[4];
				for( int e = 0; e < 4; ++e )
				{
					lavaEdgeNbr[e] = FindLavaCellInGrid( lavaGrid, lavaGridCount, lx + kEdges[e].dx, ly + kEdges[e].dy, cellLavaTopZ, lavaBotZ, cell.ceilingZ );
					lavaEdgeSolidInset[e] = ( lavaEdgeNbr[e] == NULL && ( cell.solidWallMask & kEdges[e].solidBit ) != 0u );
				}

				const float bx0 = x0 + ( lavaEdgeSolidInset[3] ? 0.0625f : 0.0f );
				const float bx1 = x1 - ( lavaEdgeSolidInset[1] ? 0.0625f : 0.0f );
				const float by0 = y0 + ( lavaEdgeSolidInset[0] ? 0.0625f : 0.0f );
				const float by1 = y1 - ( lavaEdgeSolidInset[2] ? 0.0625f : 0.0f );

				auto insetLavaWallEndpoints = [&]( idVec3& pA, idVec3& pB, int e )
				{
					const idVec3 insetOff = kEdges[e].normal * -0.0625f;
					pA.x = idMath::ClampFloat( bx0, bx1, pA.x + insetOff.x );
					pA.y = idMath::ClampFloat( by0, by1, pA.y + insetOff.y );
					pB.x = idMath::ClampFloat( bx0, bx1, pB.x + insetOff.x );
					pB.y = idMath::ClampFloat( by0, by1, pB.y + insetOff.y );
				};

				auto emitLavaWallSegment = [&]( const idVec3& pA, const idVec3& pB, float botZA, float botZB, int e )
				{
					const float uA = ( kEdges[e].dy != 0 )
						? ( tileBaseU + ( pA.x - tileOriginX ) / kFluidMacroTileU )
						: ( tileBaseV + ( pA.y - tileOriginY ) / kFluidMacroTileU );
					const float uB = ( kEdges[e].dy != 0 )
						? ( tileBaseU + ( pB.x - tileOriginX ) / kFluidMacroTileU )
						: ( tileBaseV + ( pB.y - tileOriginY ) / kFluidMacroTileU );
					emitSkirtSegment( pA, pB, botZA, botZB, uA, uB, kEdges[e].normal );
				};

				auto emitLavaBottomCap = [&]()
				{
					if( cellLavaTopZ - lavaBotZ <= 0.10f || bx1 <= bx0 + 1.0e-3f || by1 <= by0 + 1.0e-3f )
					{
						return;
					}
					if( verts.Num() + 16 > 65535 )
					{
						flushSurface();
					}
					const float zCap = lavaBotZ + 0.0625f;
					const float u0 = tileBaseU + ( bx0 - tileOriginX ) / kFluidMacroTileU;
					const float u1 = tileBaseU + ( bx1 - tileOriginX ) / kFluidMacroTileU;
					const float v0 = tileBaseV + ( by0 - tileOriginY ) / kFluidMacroTileU;
					const float v1 = tileBaseV + ( by1 - tileOriginY ) / kFluidMacroTileU;
					const int bv = verts.Num();
					const idVec3 bPts[4] =
					{
						idVec3( bx0, by0, zCap ),
						idVec3( bx1, by0, zCap ),
						idVec3( bx1, by1, zCap ),
						idVec3( bx0, by1, zCap )
					};
					const idVec2 bUvs[4] =
					{
						idVec2( u0, v0 ),
						idVec2( u1, v0 ),
						idVec2( u1, v1 ),
						idVec2( u0, v1 )
					};
					const idVec3 botNorm( 0.0f, 0.0f, -1.0f );
					const idVec3 botTang( 1.0f, 0.0f, 0.0f );
					const idVec3 botBitang( 0.0f, -1.0f, 0.0f );
					for( int k = 0; k < 4; ++k )
					{
						idDrawVert& dv = verts.Alloc();
						dv.Clear();
						dv.xyz = bPts[k];
						dv.SetTexCoord( bUvs[k] );
						dv.SetNormal( botNorm );
						dv.SetTangent( botTang );
						dv.SetBiTangent( botBitang );
						dv.color[0] = 255;
						dv.color[1] = 255;
						dv.color[2] = 255;
						dv.color[3] = 255;
					}
					// Outward downward CW winding: (c - a) x (b - a) == (0, 0, -1).
					indexes.Append( static_cast<triIndex_t>( bv + 0 ) );
					indexes.Append( static_cast<triIndex_t>( bv + 1 ) );
					indexes.Append( static_cast<triIndex_t>( bv + 2 ) );
					indexes.Append( static_cast<triIndex_t>( bv + 0 ) );
					indexes.Append( static_cast<triIndex_t>( bv + 2 ) );
					indexes.Append( static_cast<triIndex_t>( bv + 3 ) );
				};

				if( useFineLava )
				{
					if( verts.Num() + 256 > 65535 )
					{
						flushSurface();
					}

					bool cornerShared[4];
					for( int k = 0; k < 4; ++k )
					{
						const int vx = lx + kCornerDx[k];
						const int vy = ly + kCornerDy[k];
						const bool validGridCorner = ( lavaCornerValid[vy + 1][vx + 1] != 0u );
						const bool clampedByCeiling = validGridCorner && ( cell.ceilingZ > lavaBotZ && lavaCornerZ[vy + 1][vx + 1] > cellCapZ );
						cornerShared[k] = validGridCorner && !clampedByCeiling;
					}
					const bool allCornersShared = cornerShared[0] && cornerShared[1] && cornerShared[2] && cornerShared[3];

					const int baseSx = lx * kFluidSubDiv;
					const int baseSy = ly * kFluidSubDiv;
					int cellVert[5][5];
					float cellSubZ[5][5];

					auto getOrAllocSharedSubVert = [&]( int sx, int sy ) -> int
					{
						int& cachedIdx = g_fineScratch.sharedSubVert[sy][sx];
						if( cachedIdx >= 0 )
						{
							return cachedIdx;
						}
						const int newIdx = verts.Num();
						idDrawVert& dv = verts.Alloc();
						dv.Clear();
						dv.xyz.Set(
							tileOriginX + float( sx ) * kFluidSubPitchU,
							tileOriginY + float( sy ) * kFluidSubPitchU,
							g_fineScratch.subZ[sy + 1][sx + 1] );
						dv.SetTexCoord( tileBaseU + float( sx ) * kFluidSubUvStep, tileBaseV + float( sy ) * kFluidSubUvStep );
						SetFluidVertTopBasis( dv, g_fineScratch.subNorm[sy][sx] );
						dv.color[0] = 255;
						dv.color[1] = 255;
						dv.color[2] = 255;
						dv.color[3] = 255;
						cachedIdx = newIdx;
						return newIdx;
					};

					if( allCornersShared )
					{
						for( int oy = 0; oy <= kFluidSubDiv; ++oy )
						{
							const int sy = baseSy + oy;
							for( int ox = 0; ox <= kFluidSubDiv; ++ox )
							{
								const int sx = baseSx + ox;
								cellSubZ[oy][ox] = g_fineScratch.subZ[sy + 1][sx + 1];
								cellVert[oy][ox] = getOrAllocSharedSubVert( sx, sy );
							}
						}
					}
					else
					{
						float cz[4];
						for( int k = 0; k < 4; ++k )
						{
							cz[k] = evalLavaCellCornerZ( cell, lx + kCornerDx[k], ly + kCornerDy[k] );
						}
						const bool cellPinned = FV_IsCellLavaCeilingPinned( cell );
						const bool isSubmerged = ( cell.topElement != SJ_ELEM_LAVA );
						const float lavaDispScale = isSubmerged ? 0.20f : 0.45f;
						const float overSurfZ = FV_GetCellSurfaceZ( cell );
						uint8_t isSharedSub[5][5] = {};

						for( int oy = 0; oy <= kFluidSubDiv; ++oy )
						{
							const int sy = baseSy + oy;
							const float fy = float( oy ) * 0.25f;
							const float wy = tileOriginY + float( sy ) * kFluidSubPitchU;
							for( int ox = 0; ox <= kFluidSubDiv; ++ox )
							{
								const int sx = baseSx + ox;
								const float fx = float( ox ) * 0.25f;
								const float wx = tileOriginX + float( sx ) * kFluidSubPitchU;

								const bool onSharedEdge =
									( ox == 0 && cornerShared[0] && cornerShared[3] ) ||
									( ox == kFluidSubDiv && cornerShared[1] && cornerShared[2] ) ||
									( oy == 0 && cornerShared[0] && cornerShared[1] ) ||
									( oy == kFluidSubDiv && cornerShared[3] && cornerShared[2] ) ||
									( ox == 0 && oy == 0 && cornerShared[0] ) ||
									( ox == kFluidSubDiv && oy == 0 && cornerShared[1] ) ||
									( ox == kFluidSubDiv && oy == kFluidSubDiv && cornerShared[2] ) ||
									( ox == 0 && oy == kFluidSubDiv && cornerShared[3] );

								if( onSharedEdge && g_fineScratch.subValid[sy + 1][sx + 1] != 0u )
								{
									isSharedSub[oy][ox] = 1u;
									cellSubZ[oy][ox] = g_fineScratch.subZ[sy + 1][sx + 1];
									continue;
								}

								const float zBot = cz[0] + ( cz[1] - cz[0] ) * fx;
								const float zTop = cz[3] + ( cz[2] - cz[3] ) * fx;
								const float hBase = zBot + ( zTop - zBot ) * fy;

								float zFinal = hBase;
								if( !cellPinned )
								{
									const float dxView = wx - lodViewOrigin.x;
									const float dyView = wy - lodViewOrigin.y;
									const float distToViewXY = idMath::Sqrt( dxView * dxView + dyView * dyView );
									float detailFade = 1.0f - FV_FluidSmoothStep( 832.0f, kFluidFineSubdivDistU, distToViewXY );
									const float floorClear = hBase - lavaBotZ;
									if( floorClear < 1.5f )
									{
										detailFade *= FV_FluidSmoothStep( 0.05f, 1.5f, floorClear );
									}
									if( cellCapZ < 1.0e20f )
									{
										const float ceilClear = cellCapZ - hBase;
										if( ceilClear < 2.0f )
										{
											detailFade *= FV_FluidSmoothStep( 0.05f, 2.0f, ceilClear );
										}
									}
									if( detailFade > 1.0e-4f )
									{
										const float hWave = sampleWave2x2( sx, sy );
										const float hHull = EvalHullMeniscusHeight( tileDisplacers, wx, wy, hBase );
										float disp = ( hWave + hHull ) * lavaDispScale * detailFade;
										const float minDisp = Min( 0.0f, lavaBotZ - hBase );
										const float maxDisp = ( cellCapZ < 1.0e20f ) ? Max( 0.0f, cellCapZ - hBase ) : 1.0e20f;
										disp = idMath::ClampFloat( minDisp, maxDisp, disp );
										zFinal = hBase + disp;
									}
								}
								if( isSubmerged && overSurfZ > lavaBotZ + 0.15f )
								{
									zFinal = Max( lavaBotZ, Min( zFinal, overSurfZ - 0.12f ) );
								}
								cellSubZ[oy][ox] = zFinal;
							}
						}

						for( int oy = 0; oy <= kFluidSubDiv; ++oy )
						{
							const int sy = baseSy + oy;
							for( int ox = 0; ox <= kFluidSubDiv; ++ox )
							{
								const int sx = baseSx + ox;
								if( isSharedSub[oy][ox] != 0u )
								{
									cellVert[oy][ox] = getOrAllocSharedSubVert( sx, sy );
									continue;
								}
								float dzdx = 0.0f;
								if( ox > 0 && ox < kFluidSubDiv )
								{
									dzdx = ( cellSubZ[oy][ox + 1] - cellSubZ[oy][ox - 1] ) * ( 1.0f / ( 2.0f * kFluidSubPitchU ) );
								}
								else if( ox == 0 )
								{
									dzdx = ( cellSubZ[oy][1] - cellSubZ[oy][0] ) * ( 1.0f / kFluidSubPitchU );
								}
								else
								{
									dzdx = ( cellSubZ[oy][kFluidSubDiv] - cellSubZ[oy][kFluidSubDiv - 1] ) * ( 1.0f / kFluidSubPitchU );
								}
								float dzdy = 0.0f;
								if( oy > 0 && oy < kFluidSubDiv )
								{
									dzdy = ( cellSubZ[oy + 1][ox] - cellSubZ[oy - 1][ox] ) * ( 1.0f / ( 2.0f * kFluidSubPitchU ) );
								}
								else if( oy == 0 )
								{
									dzdy = ( cellSubZ[1][ox] - cellSubZ[0][ox] ) * ( 1.0f / kFluidSubPitchU );
								}
								else
								{
									dzdy = ( cellSubZ[kFluidSubDiv][ox] - cellSubZ[kFluidSubDiv - 1][ox] ) * ( 1.0f / kFluidSubPitchU );
								}
								idVec3 n( -dzdx, -dzdy, 1.0f );
								n.Normalize();

								const int newIdx = verts.Num();
								idDrawVert& dv = verts.Alloc();
								dv.Clear();
								dv.xyz.Set(
									tileOriginX + float( sx ) * kFluidSubPitchU,
									tileOriginY + float( sy ) * kFluidSubPitchU,
									cellSubZ[oy][ox] );
								dv.SetTexCoord( tileBaseU + float( sx ) * kFluidSubUvStep, tileBaseV + float( sy ) * kFluidSubUvStep );
								SetFluidVertTopBasis( dv, n );
								dv.color[0] = 255;
								dv.color[1] = 255;
								dv.color[2] = 255;
								dv.color[3] = 255;
								cellVert[oy][ox] = newIdx;
							}
						}
					}

					// CW front-face winding so (c - a) x (b - a) == +N across all 4x4 sub-quads.
					for( int qy = 0; qy < kFluidSubDiv; ++qy )
					{
						for( int qx = 0; qx < kFluidSubDiv; ++qx )
						{
							const triIndex_t v00 = static_cast<triIndex_t>( cellVert[qy][qx] );
							const triIndex_t v10 = static_cast<triIndex_t>( cellVert[qy][qx + 1] );
							const triIndex_t v11 = static_cast<triIndex_t>( cellVert[qy + 1][qx + 1] );
							const triIndex_t v01 = static_cast<triIndex_t>( cellVert[qy + 1][qx] );
							indexes.Append( v00 );
							indexes.Append( v11 );
							indexes.Append( v10 );
							indexes.Append( v00 );
							indexes.Append( v01 );
							indexes.Append( v11 );
						}
					}

					// Full 3D perimeter vertical molten lava walls (INCLUDING behind glass/solid walls, inset -0.0625u)
					// plus stepped crucible floor risers and waterfall/cascade drops.
					for( int e = 0; e < 4; ++e )
					{
						const sjFluidVisualCell_t* nLavaCell = lavaEdgeNbr[e];
						const int c0 = kEdges[e].c0;
						const int c1 = kEdges[e].c1;
						const int vx0 = lx + kCornerDx[c0];
						const int vy0 = ly + kCornerDy[c0];
						const int vx1 = lx + kCornerDx[c1];
						const int vy1 = ly + kCornerDy[c1];

						const int oxStart = kCornerDx[c0] * kFluidSubDiv;
						const int oyStart = kCornerDy[c0] * kFluidSubDiv;
						const int stepDx = kEdgeStepDx[e];
						const int stepDy = kEdgeStepDy[e];

						if( nLavaCell == NULL )
						{
							for( int step = 0; step < kFluidSubDiv; ++step )
							{
								const int oxA = oxStart + step * stepDx;
								const int oyA = oyStart + step * stepDy;
								const int oxB = oxA + stepDx;
								const int oyB = oyA + stepDy;
								const int sxA = baseSx + oxA;
								const int syA = baseSy + oyA;
								const int sxB = baseSx + oxB;
								const int syB = baseSy + oyB;

								idVec3 wA( tileOriginX + float( sxA ) * kFluidSubPitchU, tileOriginY + float( syA ) * kFluidSubPitchU, cellSubZ[oyA][oxA] );
								idVec3 wB( tileOriginX + float( sxB ) * kFluidSubPitchU, tileOriginY + float( syB ) * kFluidSubPitchU, cellSubZ[oyB][oxB] );
								const float botZA = Min( wA.z, lavaBotZ );
								const float botZB = Min( wB.z, lavaBotZ );
								if( Max( wA.z - botZA, wB.z - botZB ) <= 0.05f )
								{
									continue;
								}
								if( lavaEdgeSolidInset[e] )
								{
									insetLavaWallEndpoints( wA, wB, e );
								}
								emitLavaWallSegment( wA, wB, botZA, botZB, e );
							}
						}
						else
						{
							const float nLavaBotZ = FV_GetCellLavaBottomZ( *nLavaCell );
							const float nCapZ = ( nLavaCell->ceilingZ > nLavaBotZ ) ? FV_GetCellCeilingCapZ( *nLavaCell ) : 1.0e30f;
							const bool ep0Valid = ( lavaCornerValid[vy0 + 1][vx0 + 1] != 0u );
							const bool ep1Valid = ( lavaCornerValid[vy1 + 1][vx1 + 1] != 0u );
							const bool nClamped0 = ep0Valid && ( nLavaCell->ceilingZ > nLavaBotZ && lavaCornerZ[vy0 + 1][vx0 + 1] > nCapZ );
							const bool nClamped1 = ep1Valid && ( nLavaCell->ceilingZ > nLavaBotZ && lavaCornerZ[vy1 + 1][vx1 + 1] > nCapZ );
							const bool skipUpperSkirt = ( cornerShared[c0] && cornerShared[c1] && !nClamped0 && !nClamped1 );
							const bool needFloorStepWall = ( lavaBotZ < nLavaBotZ - 0.25f );

							if( !skipUpperSkirt )
							{
								const float nEdgeZ0 = evalLavaCellCornerZ( *nLavaCell, vx0, vy0 );
								const float nEdgeZ1 = evalLavaCellCornerZ( *nLavaCell, vx1, vy1 );
								for( int step = 0; step < kFluidSubDiv; ++step )
								{
									const int oxA = oxStart + step * stepDx;
									const int oyA = oyStart + step * stepDy;
									const int oxB = oxA + stepDx;
									const int oyB = oyA + stepDy;
									const int sxA = baseSx + oxA;
									const int syA = baseSy + oyA;
									const int sxB = baseSx + oxB;
									const int syB = baseSy + oyB;

									const idVec3 pA( tileOriginX + float( sxA ) * kFluidSubPitchU, tileOriginY + float( syA ) * kFluidSubPitchU, cellSubZ[oyA][oxA] );
									const idVec3 pB( tileOriginX + float( sxB ) * kFluidSubPitchU, tileOriginY + float( syB ) * kFluidSubPitchU, cellSubZ[oyB][oxB] );
									const float tA = float( step ) * 0.25f;
									const float tB = float( step + 1 ) * 0.25f;
									const float nZA = nEdgeZ0 + ( nEdgeZ1 - nEdgeZ0 ) * tA;
									const float nZB = nEdgeZ0 + ( nEdgeZ1 - nEdgeZ0 ) * tB;
									const float botZA = Min( pA.z, Max( lavaBotZ, nZA ) );
									const float botZB = Min( pB.z, Max( lavaBotZ, nZB ) );
									if( Max( pA.z - botZA, pB.z - botZB ) > 1.0e-3f )
									{
										emitLavaWallSegment( pA, pB, botZA, botZB, e );
									}
								}
							}

							if( needFloorStepWall )
							{
								float minEdgeZ = 1.0e30f;
								for( int step = 0; step <= kFluidSubDiv; ++step )
								{
									minEdgeZ = Min( minEdgeZ, cellSubZ[oyStart + step * stepDy][oxStart + step * stepDx] );
								}
								if( minEdgeZ >= nLavaBotZ )
								{
									idVec3 wA(
										tileOriginX + float( baseSx + oxStart ) * kFluidSubPitchU,
										tileOriginY + float( baseSy + oyStart ) * kFluidSubPitchU,
										nLavaBotZ );
									idVec3 wB(
										tileOriginX + float( baseSx + oxStart + kFluidSubDiv * stepDx ) * kFluidSubPitchU,
										tileOriginY + float( baseSy + oyStart + kFluidSubDiv * stepDy ) * kFluidSubPitchU,
										nLavaBotZ );
									insetLavaWallEndpoints( wA, wB, e );
									emitLavaWallSegment( wA, wB, lavaBotZ, lavaBotZ, e );
								}
								else
								{
									for( int step = 0; step < kFluidSubDiv; ++step )
									{
										const int oxA = oxStart + step * stepDx;
										const int oyA = oyStart + step * stepDy;
										const int oxB = oxA + stepDx;
										const int oyB = oyA + stepDy;
										const int sxA = baseSx + oxA;
										const int syA = baseSy + oyA;
										const int sxB = baseSx + oxB;
										const int syB = baseSy + oyB;

										const float topZA = Min( cellSubZ[oyA][oxA], nLavaBotZ );
										const float topZB = Min( cellSubZ[oyB][oxB], nLavaBotZ );
										const float botZA = Min( topZA, lavaBotZ );
										const float botZB = Min( topZB, lavaBotZ );
										if( Max( topZA - botZA, topZB - botZB ) <= 0.05f )
										{
											continue;
										}
										idVec3 wA( tileOriginX + float( sxA ) * kFluidSubPitchU, tileOriginY + float( syA ) * kFluidSubPitchU, topZA );
										idVec3 wB( tileOriginX + float( sxB ) * kFluidSubPitchU, tileOriginY + float( syB ) * kFluidSubPitchU, topZB );
										insetLavaWallEndpoints( wA, wB, e );
										emitLavaWallSegment( wA, wB, botZA, botZB, e );
									}
								}
							}
						}
					}

					emitLavaBottomCap();
					continue;
				}

				if( verts.Num() + 64 > 65535 )
				{
					flushSurface();
				}

				idVec3 corners[4];
				int cornerVertIdx[4];

				for( int k = 0; k < 4; ++k )
				{
					const int vx = lx + kCornerDx[k];
					const int vy = ly + kCornerDy[k];
					const float cx = ( kCornerDx[k] == 0 ) ? x0 : x1;
					const float cy = ( kCornerDy[k] == 0 ) ? y0 : y1;
					const float u = tileBaseU + float( vx ) * kFluidCellUvStep;
					const float v = tileBaseV + float( vy ) * kFluidCellUvStep;

					const bool validGridCorner = ( !lavaHasMultiSpan && lavaCornerValid[vy + 1][vx + 1] != 0u );
					const bool clampedByCeiling = validGridCorner && ( cell.ceilingZ > lavaBotZ && lavaCornerZ[vy + 1][vx + 1] > cellCapZ );

					if( validGridCorner && !clampedByCeiling )
					{
						const float z = lavaCornerZ[vy + 1][vx + 1];
						corners[k].Set( cx, cy, z );
						int& cachedIdx = sharedTopVert[vy][vx];
						if( cachedIdx >= 0 )
						{
							cornerVertIdx[k] = cachedIdx;
						}
						else
						{
							const int newIdx = verts.Num();
							idDrawVert& dv = verts.Alloc();
							dv.Clear();
							dv.xyz = corners[k];
							dv.SetTexCoord( u, v );
							SetFluidVertTopBasis( dv, lavaCornerNormal[vy][vx] );
							dv.color[0] = 255;
							dv.color[1] = 255;
							dv.color[2] = 255;
							dv.color[3] = 255;
							cachedIdx = newIdx;
							cornerVertIdx[k] = newIdx;
						}
					}
					else
					{
						const float z = evalLavaCellCornerZ( cell, vx, vy );
						const idVec3 cornerNormal = validGridCorner ? lavaCornerNormal[vy][vx] : sampleLavaFallbackCornerNormal( cell, vx, vy );
						corners[k].Set( cx, cy, z );
						const int newIdx = verts.Num();
						idDrawVert& dv = verts.Alloc();
						dv.Clear();
						dv.xyz = corners[k];
						dv.SetTexCoord( u, v );
						SetFluidVertTopBasis( dv, cornerNormal );
						dv.color[0] = 255;
						dv.color[1] = 255;
						dv.color[2] = 255;
						dv.color[3] = 255;
						cornerVertIdx[k] = newIdx;
					}
				}

				// CW front-face winding so (c - a) x (b - a) == +Z (outward top normal).
				indexes.Append( static_cast<triIndex_t>( cornerVertIdx[0] ) );
				indexes.Append( static_cast<triIndex_t>( cornerVertIdx[2] ) );
				indexes.Append( static_cast<triIndex_t>( cornerVertIdx[1] ) );
				indexes.Append( static_cast<triIndex_t>( cornerVertIdx[0] ) );
				indexes.Append( static_cast<triIndex_t>( cornerVertIdx[3] ) );
				indexes.Append( static_cast<triIndex_t>( cornerVertIdx[2] ) );

				// Coarse 16u perimeter vertical molten lava walls (including behind glass/solid walls) & floor-step risers.
				for( int e = 0; e < 4; ++e )
				{
					const sjFluidVisualCell_t* nLavaCell = lavaEdgeNbr[e];
					const int c0 = kEdges[e].c0;
					const int c1 = kEdges[e].c1;
					const idVec3& pA = corners[c0];
					const idVec3& pB = corners[c1];

					if( nLavaCell == NULL )
					{
						idVec3 wA = pA;
						idVec3 wB = pB;
						const float botZA = Min( wA.z, lavaBotZ );
						const float botZB = Min( wB.z, lavaBotZ );
						if( Max( wA.z - botZA, wB.z - botZB ) > 0.05f )
						{
							if( lavaEdgeSolidInset[e] )
							{
								insetLavaWallEndpoints( wA, wB, e );
							}
							emitLavaWallSegment( wA, wB, botZA, botZB, e );
						}
					}
					else
					{
						const int vxA = lx + kCornerDx[c0];
						const int vyA = ly + kCornerDy[c0];
						const int vxB = lx + kCornerDx[c1];
						const int vyB = ly + kCornerDy[c1];
						const float nZA = evalLavaCellCornerZ( *nLavaCell, vxA, vyA );
						const float nZB = evalLavaCellCornerZ( *nLavaCell, vxB, vyB );
						const float botZA = Min( pA.z, Max( lavaBotZ, nZA ) );
						const float botZB = Min( pB.z, Max( lavaBotZ, nZB ) );
						if( Max( pA.z - botZA, pB.z - botZB ) > 1.0e-3f )
						{
							emitLavaWallSegment( pA, pB, botZA, botZB, e );
						}

						const float nLavaBotZ = FV_GetCellLavaBottomZ( *nLavaCell );
						if( lavaBotZ < nLavaBotZ - 0.25f )
						{
							idVec3 wA = pA;
							idVec3 wB = pB;
							wA.z = Min( wA.z, nLavaBotZ );
							wB.z = Min( wB.z, nLavaBotZ );
							const float stepBotZA = Min( wA.z, lavaBotZ );
							const float stepBotZB = Min( wB.z, lavaBotZ );
							if( Max( wA.z - stepBotZA, wB.z - stepBotZB ) > 0.05f )
							{
								insetLavaWallEndpoints( wA, wB, e );
								emitLavaWallSegment( wA, wB, stepBotZA, stepBotZB, e );
							}
						}
					}
				}

				emitLavaBottomCap();
			}

			flushSurface();
			continue;
		}

		for( int ci = 0; ci < tile.cells.Num(); ++ci )
		{
			const sjFluidVisualCell_t& cell = tile.cells[ci];
			if( cell.topElement != elem || cell.liquidDepth <= 0.05f )
			{
				continue;
			}

			const int lx = cell.localX;
			const int ly = cell.localY;
			if( lx < 0 || lx >= SJ_FLUID_TILE_DIM || ly < 0 || ly >= SJ_FLUID_TILE_DIM )
			{
				continue;
			}
			if( elem == SJ_ELEM_LAVA )
			{
				tileHasLava = true;
			}

			const float cellSurfZ = FV_GetCellSurfaceZ( cell );
			const float cellCapZ = FV_GetCellCeilingCapZ( cell );

			if( useFineSubdiv )
			{
				if( verts.Num() + 256 > 65535 )
				{
					flushSurface();
				}

				bool cornerShared[4];
				for( int k = 0; k < 4; ++k )
				{
					const int vx = lx + kCornerDx[k];
					const int vy = ly + kCornerDy[k];
					const bool validGridCorner = ( cornerGridValid[vy + 1][vx + 1] != 0u );
					const bool clampedByCeiling = validGridCorner && ( cell.ceilingZ > cell.floorZ && cornerGridZ[vy + 1][vx + 1] > cellCapZ );
					cornerShared[k] = validGridCorner && !clampedByCeiling;
				}
				const bool allCornersShared = cornerShared[0] && cornerShared[1] && cornerShared[2] && cornerShared[3];

				const int baseSx = lx * kFluidSubDiv;
				const int baseSy = ly * kFluidSubDiv;
				int cellVert[5][5];
				float cellSubZ[5][5];

				auto getOrAllocSharedSubVert = [&]( int sx, int sy ) -> int
				{
					int& cachedIdx = g_fineScratch.sharedSubVert[sy][sx];
					if( cachedIdx >= 0 )
					{
						return cachedIdx;
					}
					const int newIdx = verts.Num();
					idDrawVert& dv = verts.Alloc();
					dv.Clear();
					dv.xyz.Set(
						tileOriginX + float( sx ) * kFluidSubPitchU,
						tileOriginY + float( sy ) * kFluidSubPitchU,
						g_fineScratch.subZ[sy + 1][sx + 1] );
					dv.SetTexCoord( tileBaseU + float( sx ) * kFluidSubUvStep, tileBaseV + float( sy ) * kFluidSubUvStep );
					SetFluidVertTopBasis( dv, g_fineScratch.subNorm[sy][sx] );
					dv.color[0] = 255;
					dv.color[1] = 255;
					dv.color[2] = 255;
					dv.color[3] = 255;
					cachedIdx = newIdx;
					return newIdx;
				};

				if( allCornersShared )
				{
					for( int oy = 0; oy <= kFluidSubDiv; ++oy )
					{
						const int sy = baseSy + oy;
						for( int ox = 0; ox <= kFluidSubDiv; ++ox )
						{
							const int sx = baseSx + ox;
							cellSubZ[oy][ox] = g_fineScratch.subZ[sy + 1][sx + 1];
							cellVert[oy][ox] = getOrAllocSharedSubVert( sx, sy );
						}
					}
				}
				else
				{
					float cz[4];
					for( int k = 0; k < 4; ++k )
					{
						cz[k] = evalCellCornerZ( cell, lx + kCornerDx[k], ly + kCornerDy[k] );
					}
					const bool cellPinned = FV_IsCellCeilingPinned( cell );
					uint8_t isSharedSub[5][5] = {};

					for( int oy = 0; oy <= kFluidSubDiv; ++oy )
					{
						const int sy = baseSy + oy;
						const float fy = float( oy ) * 0.25f;
						const float wy = tileOriginY + float( sy ) * kFluidSubPitchU;
						for( int ox = 0; ox <= kFluidSubDiv; ++ox )
						{
							const int sx = baseSx + ox;
							const float fx = float( ox ) * 0.25f;
							const float wx = tileOriginX + float( sx ) * kFluidSubPitchU;

							const bool onSharedEdge =
								( ox == 0 && cornerShared[0] && cornerShared[3] ) ||
								( ox == kFluidSubDiv && cornerShared[1] && cornerShared[2] ) ||
								( oy == 0 && cornerShared[0] && cornerShared[1] ) ||
								( oy == kFluidSubDiv && cornerShared[3] && cornerShared[2] ) ||
								( ox == 0 && oy == 0 && cornerShared[0] ) ||
								( ox == kFluidSubDiv && oy == 0 && cornerShared[1] ) ||
								( ox == kFluidSubDiv && oy == kFluidSubDiv && cornerShared[2] ) ||
								( ox == 0 && oy == kFluidSubDiv && cornerShared[3] );

							if( onSharedEdge && g_fineScratch.subValid[sy + 1][sx + 1] != 0u )
							{
								isSharedSub[oy][ox] = 1u;
								cellSubZ[oy][ox] = g_fineScratch.subZ[sy + 1][sx + 1];
								continue;
							}

							const float zBot = cz[0] + ( cz[1] - cz[0] ) * fx;
							const float zTop = cz[3] + ( cz[2] - cz[3] ) * fx;
							const float hBase = zBot + ( zTop - zBot ) * fy;

							float zFinal = hBase;
							if( !cellPinned )
							{
								const float dxView = wx - lodViewOrigin.x;
								const float dyView = wy - lodViewOrigin.y;
								const float distToViewXY = idMath::Sqrt( dxView * dxView + dyView * dyView );
								float detailFade = 1.0f - FV_FluidSmoothStep( 832.0f, kFluidFineSubdivDistU, distToViewXY );
								const float floorClear = hBase - cell.floorZ;
								if( floorClear < 1.5f )
								{
									detailFade *= FV_FluidSmoothStep( 0.05f, 1.5f, floorClear );
								}
								if( cellCapZ < 1.0e20f )
								{
									const float ceilClear = cellCapZ - hBase;
									if( ceilClear < 2.0f )
									{
										detailFade *= FV_FluidSmoothStep( 0.05f, 2.0f, ceilClear );
									}
								}
								if( detailFade > 1.0e-4f )
								{
									const float hWave = sampleWave2x2( sx, sy );
									const float hHull = EvalHullMeniscusHeight( tileDisplacers, wx, wy, hBase );
									float disp = ( hWave + hHull ) * detailFade;
									const float minDisp = Min( 0.0f, cell.floorZ - hBase );
									const float maxDisp = ( cellCapZ < 1.0e20f ) ? Max( 0.0f, cellCapZ - hBase ) : 1.0e20f;
									disp = idMath::ClampFloat( minDisp, maxDisp, disp );
									zFinal = hBase + disp;
								}
							}
							cellSubZ[oy][ox] = zFinal;
						}
					}

					for( int oy = 0; oy <= kFluidSubDiv; ++oy )
					{
						const int sy = baseSy + oy;
						for( int ox = 0; ox <= kFluidSubDiv; ++ox )
						{
							const int sx = baseSx + ox;
							if( isSharedSub[oy][ox] != 0u )
							{
								cellVert[oy][ox] = getOrAllocSharedSubVert( sx, sy );
								continue;
							}
							float dzdx = 0.0f;
							if( ox > 0 && ox < kFluidSubDiv )
							{
								dzdx = ( cellSubZ[oy][ox + 1] - cellSubZ[oy][ox - 1] ) * ( 1.0f / ( 2.0f * kFluidSubPitchU ) );
							}
							else if( ox == 0 )
							{
								dzdx = ( cellSubZ[oy][1] - cellSubZ[oy][0] ) * ( 1.0f / kFluidSubPitchU );
							}
							else
							{
								dzdx = ( cellSubZ[oy][kFluidSubDiv] - cellSubZ[oy][kFluidSubDiv - 1] ) * ( 1.0f / kFluidSubPitchU );
							}
							float dzdy = 0.0f;
							if( oy > 0 && oy < kFluidSubDiv )
							{
								dzdy = ( cellSubZ[oy + 1][ox] - cellSubZ[oy - 1][ox] ) * ( 1.0f / ( 2.0f * kFluidSubPitchU ) );
							}
							else if( oy == 0 )
							{
								dzdy = ( cellSubZ[1][ox] - cellSubZ[0][ox] ) * ( 1.0f / kFluidSubPitchU );
							}
							else
							{
								dzdy = ( cellSubZ[kFluidSubDiv][ox] - cellSubZ[kFluidSubDiv - 1][ox] ) * ( 1.0f / kFluidSubPitchU );
							}
							idVec3 n( -dzdx, -dzdy, 1.0f );
							n.Normalize();

							const int newIdx = verts.Num();
							idDrawVert& dv = verts.Alloc();
							dv.Clear();
							dv.xyz.Set(
								tileOriginX + float( sx ) * kFluidSubPitchU,
								tileOriginY + float( sy ) * kFluidSubPitchU,
								cellSubZ[oy][ox] );
							dv.SetTexCoord( tileBaseU + float( sx ) * kFluidSubUvStep, tileBaseV + float( sy ) * kFluidSubUvStep );
							SetFluidVertTopBasis( dv, n );
							dv.color[0] = 255;
							dv.color[1] = 255;
							dv.color[2] = 255;
							dv.color[3] = 255;
							cellVert[oy][ox] = newIdx;
						}
					}
				}

				// CW front-face winding so (c - a) x (b - a) == +N across all 4x4 sub-quads.
				for( int qy = 0; qy < kFluidSubDiv; ++qy )
				{
					for( int qx = 0; qx < kFluidSubDiv; ++qx )
					{
						const triIndex_t v00 = static_cast<triIndex_t>( cellVert[qy][qx] );
						const triIndex_t v10 = static_cast<triIndex_t>( cellVert[qy][qx + 1] );
						const triIndex_t v11 = static_cast<triIndex_t>( cellVert[qy + 1][qx + 1] );
						const triIndex_t v01 = static_cast<triIndex_t>( cellVert[qy + 1][qx] );
						indexes.Append( v00 );
						indexes.Append( v11 );
						indexes.Append( v10 );
						indexes.Append( v00 );
						indexes.Append( v01 );
						indexes.Append( v11 );
					}
				}

				// 4-sub-edge vertical skirts ONLY on open ledges (never against solid walls) or waterfall/ceiling drops.
				for( int e = 0; e < 4; ++e )
				{
					const sjFluidVisualCell_t* nCell = FindCellInGrid( grid, gridCount, lx + kEdges[e].dx, ly + kEdges[e].dy, cellSurfZ, cell.floorZ, cell.ceilingZ );
					if( nCell == NULL && ( cell.solidWallMask & kEdges[e].solidBit ) != 0u )
					{
						continue;
					}

					const int c0 = kEdges[e].c0;
					const int c1 = kEdges[e].c1;
					const int vx0 = lx + kCornerDx[c0];
					const int vy0 = ly + kCornerDy[c0];
					const int vx1 = lx + kCornerDx[c1];
					const int vy1 = ly + kCornerDy[c1];

					float nEdgeZ0 = cell.floorZ;
					float nEdgeZ1 = cell.floorZ;
					if( nCell != NULL )
					{
						const float nCapZ = FV_GetCellCeilingCapZ( *nCell );
						const bool ep0Valid = ( cornerGridValid[vy0 + 1][vx0 + 1] != 0u );
						const bool ep1Valid = ( cornerGridValid[vy1 + 1][vx1 + 1] != 0u );
						const bool nClamped0 = ep0Valid && ( nCell->ceilingZ > nCell->floorZ && cornerGridZ[vy0 + 1][vx0 + 1] > nCapZ );
						const bool nClamped1 = ep1Valid && ( nCell->ceilingZ > nCell->floorZ && cornerGridZ[vy1 + 1][vx1 + 1] > nCapZ );
						if( cornerShared[c0] && cornerShared[c1] && !nClamped0 && !nClamped1 )
						{
							continue;
						}
						nEdgeZ0 = evalCellCornerZ( *nCell, vx0, vy0 );
						nEdgeZ1 = evalCellCornerZ( *nCell, vx1, vy1 );
					}

					const int oxStart = kCornerDx[c0] * kFluidSubDiv;
					const int oyStart = kCornerDy[c0] * kFluidSubDiv;
					const int stepDx = kEdgeStepDx[e];
					const int stepDy = kEdgeStepDy[e];

					for( int step = 0; step < kFluidSubDiv; ++step )
					{
						const int oxA = oxStart + step * stepDx;
						const int oyA = oyStart + step * stepDy;
						const int oxB = oxA + stepDx;
						const int oyB = oyA + stepDy;
						const int sxA = baseSx + oxA;
						const int syA = baseSy + oyA;
						const int sxB = baseSx + oxB;
						const int syB = baseSy + oyB;

						const idVec3 pA( tileOriginX + float( sxA ) * kFluidSubPitchU, tileOriginY + float( syA ) * kFluidSubPitchU, cellSubZ[oyA][oxA] );
						const idVec3 pB( tileOriginX + float( sxB ) * kFluidSubPitchU, tileOriginY + float( syB ) * kFluidSubPitchU, cellSubZ[oyB][oxB] );

						float botZA = cell.floorZ;
						float botZB = cell.floorZ;
						bool needSkirt = false;
						if( nCell == NULL )
						{
							botZA = Min( pA.z, cell.floorZ );
							botZB = Min( pB.z, cell.floorZ );
							needSkirt = Max( pA.z - botZA, pB.z - botZB ) > 0.25f;
						}
						else
						{
							const float tA = float( step ) * 0.25f;
							const float tB = float( step + 1 ) * 0.25f;
							const float nZA = nEdgeZ0 + ( nEdgeZ1 - nEdgeZ0 ) * tA;
							const float nZB = nEdgeZ0 + ( nEdgeZ1 - nEdgeZ0 ) * tB;
							botZA = Min( pA.z, Max( cell.floorZ, nZA ) );
							botZB = Min( pB.z, Max( cell.floorZ, nZB ) );
							needSkirt = Max( pA.z - botZA, pB.z - botZB ) > 1.0e-3f;
						}
						if( !needSkirt )
						{
							continue;
						}

						const float uA = ( kEdges[e].dy != 0 ) ? ( tileBaseU + float( sxA ) * kFluidSubUvStep ) : ( tileBaseV + float( syA ) * kFluidSubUvStep );
						const float uB = ( kEdges[e].dy != 0 ) ? ( tileBaseU + float( sxB ) * kFluidSubUvStep ) : ( tileBaseV + float( syB ) * kFluidSubUvStep );
						emitSkirtSegment( pA, pB, botZA, botZB, uA, uB, kEdges[e].normal );
					}
				}
				continue;
			}

			if( verts.Num() + 64 > 65535 )
			{
				flushSurface();
			}

			const float x0 = tileOriginX + float( lx ) * SJ_FLUID_CELL_SIZE;
			const float x1 = x0 + SJ_FLUID_CELL_SIZE;
			const float y0 = tileOriginY + float( ly ) * SJ_FLUID_CELL_SIZE;
			const float y1 = y0 + SJ_FLUID_CELL_SIZE;

			idVec3 corners[4];
			int cornerVertIdx[4];

			for( int k = 0; k < 4; ++k )
			{
				const int vx = lx + kCornerDx[k];
				const int vy = ly + kCornerDy[k];
				const float cx = ( kCornerDx[k] == 0 ) ? x0 : x1;
				const float cy = ( kCornerDy[k] == 0 ) ? y0 : y1;
				const float u = tileBaseU + float( vx ) * kFluidCellUvStep;
				const float v = tileBaseV + float( vy ) * kFluidCellUvStep;

				const bool validGridCorner = ( !hasMultiSpan && cornerGridValid[vy + 1][vx + 1] != 0u );
				const bool clampedByCeiling = validGridCorner && ( cell.ceilingZ > cell.floorZ && cornerGridZ[vy + 1][vx + 1] > cellCapZ );

				if( validGridCorner && !clampedByCeiling )
				{
					const float z = cornerGridZ[vy + 1][vx + 1];
					corners[k].Set( cx, cy, z );
					int& cachedIdx = sharedTopVert[vy][vx];
					if( cachedIdx >= 0 )
					{
						cornerVertIdx[k] = cachedIdx;
					}
					else
					{
						const int newIdx = verts.Num();
						idDrawVert& dv = verts.Alloc();
						dv.Clear();
						dv.xyz = corners[k];
						dv.SetTexCoord( u, v );
						SetFluidVertTopBasis( dv, cornerGridNormal[vy][vx] );
						dv.color[0] = 255;
						dv.color[1] = 255;
						dv.color[2] = 255;
						dv.color[3] = 255;
						cachedIdx = newIdx;
						cornerVertIdx[k] = newIdx;
					}
				}
				else
				{
					const float z = evalCellCornerZ( cell, vx, vy );
					const idVec3 cornerNormal = validGridCorner ? cornerGridNormal[vy][vx] : sampleFallbackCornerNormal( cell, vx, vy );
					corners[k].Set( cx, cy, z );
					const int newIdx = verts.Num();
					idDrawVert& dv = verts.Alloc();
					dv.Clear();
					dv.xyz = corners[k];
					dv.SetTexCoord( u, v );
					SetFluidVertTopBasis( dv, cornerNormal );
					dv.color[0] = 255;
					dv.color[1] = 255;
					dv.color[2] = 255;
					dv.color[3] = 255;
					cornerVertIdx[k] = newIdx;
				}
			}

			// CW front-face winding so (c - a) x (b - a) == +Z (outward top normal).
			indexes.Append( static_cast<triIndex_t>( cornerVertIdx[0] ) );
			indexes.Append( static_cast<triIndex_t>( cornerVertIdx[2] ) );
			indexes.Append( static_cast<triIndex_t>( cornerVertIdx[1] ) );
			indexes.Append( static_cast<triIndex_t>( cornerVertIdx[0] ) );
			indexes.Append( static_cast<triIndex_t>( cornerVertIdx[3] ) );
			indexes.Append( static_cast<triIndex_t>( cornerVertIdx[2] ) );

			// Watertight vertical skirt quads ONLY at open ledges (never against solid walls) or neighbor-corner Z drops.
			for( int e = 0; e < 4; ++e )
			{
				const sjFluidVisualCell_t* nCell = FindCellInGrid( grid, gridCount, lx + kEdges[e].dx, ly + kEdges[e].dy, cellSurfZ, cell.floorZ, cell.ceilingZ );
				const int c0 = kEdges[e].c0;
				const int c1 = kEdges[e].c1;
				const idVec3& pA = corners[c0];
				const idVec3& pB = corners[c1];
				float botZA = cell.floorZ;
				float botZB = cell.floorZ;
				bool needSkirt = false;

				if( nCell == NULL )
				{
					if( ( cell.solidWallMask & kEdges[e].solidBit ) != 0u )
					{
						continue;
					}
					botZA = Min( pA.z, cell.floorZ );
					botZB = Min( pB.z, cell.floorZ );
					needSkirt = Max( pA.z - botZA, pB.z - botZB ) > 0.25f;
				}
				else
				{
					const int vxA = lx + kCornerDx[c0];
					const int vyA = ly + kCornerDy[c0];
					const int vxB = lx + kCornerDx[c1];
					const int vyB = ly + kCornerDy[c1];
					const float nZA = evalCellCornerZ( *nCell, vxA, vyA );
					const float nZB = evalCellCornerZ( *nCell, vxB, vyB );
					botZA = Min( pA.z, Max( cell.floorZ, nZA ) );
					botZB = Min( pB.z, Max( cell.floorZ, nZB ) );
					needSkirt = Max( pA.z - botZA, pB.z - botZB ) > 1.0e-3f;
				}
				if( !needSkirt )
				{
					continue;
				}

				const float uA = ( kEdges[e].dy != 0 ) ? ( tileBaseU + float( lx + kCornerDx[c0] ) * kFluidCellUvStep ) : ( tileBaseV + float( ly + kCornerDy[c0] ) * kFluidCellUvStep );
				const float uB = ( kEdges[e].dy != 0 ) ? ( tileBaseU + float( lx + kCornerDx[c1] ) * kFluidCellUvStep ) : ( tileBaseV + float( ly + kCornerDy[c1] ) * kFluidCellUvStep );
				emitSkirtSegment( pA, pB, botZA, botZB, uA, uB, kEdges[e].normal );
			}
		}

		flushSurface();
	}

	entry.model->FinishSurfaces( false );

	if( surfId == 0 )
	{
		if( entry.defHandle >= 0 )
		{
			gameRenderWorld->FreeEntityDef( entry.defHandle );
			entry.defHandle = -1;
		}
		if( entry.model != NULL )
		{
			renderModelManager->FreeModel( entry.model );
			entry.model = NULL;
		}
		entry.hasBuiltOnce = true;
		entry.hasLava = false;
		entry.builtStamp = tile.visualStamp;
		entry.builtFineSubdiv = useFineSubdiv;
		entry.builtDisplacerHash = useFineSubdiv ? tileDisplacerHash : 0ull;
		entry.builtLodEpoch = lodEpoch;
		entry.waveDirty = false;
		return;
	}

	memset( &entry.re, 0, sizeof( entry.re ) );
	entry.re.hModel = entry.model;
	entry.re.origin.Zero();
	entry.re.axis.Identity();
	entry.re.bounds = entry.model->Bounds();
	entry.re.entityFlags = RE_FLAG_NO_STATIC_SHADOW_CACHE;
	entry.re.noShadow = true;
	entry.re.shaderParms[SHADERPARM_RED] = 1.0f;
	entry.re.shaderParms[SHADERPARM_GREEN] = 1.0f;
	entry.re.shaderParms[SHADERPARM_BLUE] = 1.0f;
	entry.re.shaderParms[SHADERPARM_ALPHA] = 1.0f;

	if( entry.defHandle < 0 )
	{
		entry.re.forceUpdate = 0;
		entry.defHandle = gameRenderWorld->AddEntityDef( &entry.re );
	}
	else
	{
		entry.re.forceUpdate = 1;
		gameRenderWorld->UpdateEntityDef( entry.defHandle, &entry.re );
		entry.re.forceUpdate = 0;
	}
	entry.hasBuiltOnce = true;
	entry.hasLava = tileHasLava;
	entry.builtStamp = tile.visualStamp;
	entry.builtFineSubdiv = useFineSubdiv;
	entry.builtDisplacerHash = useFineSubdiv ? tileDisplacerHash : 0ull;
	entry.builtLodEpoch = lodEpoch;
	entry.waveDirty = false;
}
