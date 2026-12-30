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
#include "FluidVisuals.h"
#include "FluidReactions.h"
#include "../renderer/MediaLayers.h"
#include <algorithm>

namespace
{
constexpr int	kMaxFluidMediaHandles	= 32;
constexpr int	kMaxFluidGasMediaHandles = kMaxFluidMediaHandles - 1;
constexpr int	kMaxFluidFxHandles		= 24;
constexpr int	kMaxFluidFireLights		= 12;
constexpr int	kMaxEntityCoats			= 256;
constexpr int	kMaxSplatHistory		= 32;

struct tileVisualEntry_t
{
	int				tileX			= 0;
	int				tileY			= 0;
	idRenderModel*	model			= NULL;
	renderEntity_t	re				= {};
	qhandle_t		defHandle		= -1;
	uint32_t		builtStamp		= 0u;
	bool			seen			= false;
	bool			hasBuiltOnce	= false;
	bool			hasLava			= false;
};

struct entityCoatEntry_t
{
	int				entityNumber	= -1;
	int				spawnId			= -1;
	qhandle_t		defHandle		= -1;
	float			wetness			= 0.0f;
	float			bloodSoak		= 0.0f;
	float			charAmount		= 0.0f;
	int				lastUpdateMs	= 0;
	uint8_t			sentWetQ		= 0;
	uint8_t			sentBloodQ		= 0;
	uint8_t			sentCharQ		= 0;
	qhandle_t		sentDefHandle	= -1;
	bool			hasSentPbr		= false;
};

struct splatThrottleEntry_t
{
	idVec3			pos			= vec3_origin;
	bool			isScorch	= false;
	int				timeMs		= 0;
};

const idMaterial*				g_fluidMaterials[SJ_NUM_LIQUID_ELEMS] = {};
bool							g_fluidMaterialsInit = false;

idList<tileVisualEntry_t>		g_tileEntries;
idHashIndex						g_tileEntryHash;
uint32_t						g_lastVisualChangeStamp = 0u;
bool							g_hasDeferredTileRebuilds = false;
idRenderModel*					g_streamModel = NULL;
renderEntity_t					g_streamRenderEntity = {};
qhandle_t						g_streamDefHandle = -1;

qhandle_t						g_mediaHandles[kMaxFluidMediaHandles];
qhandle_t						g_underwaterMediaHandle = -1;
bool							g_mediaHandlesInit = false;
int								g_activeMediaCount = 0;

qhandle_t						g_fxHandles[kMaxFluidFxHandles];
bool							g_fxHandlesInit = false;
int								g_activeFxCount = 0;

qhandle_t						g_fireLightHandles[kMaxFluidFireLights];
bool							g_fireLightHandlesInit = false;
int								g_activeFireLightCount = 0;

idList<entityCoatEntry_t>		g_entityCoats;
int16_t							g_entityCoatSlot[MAX_GENTITIES];
bool							g_entityCoatSlotInit = false;
splatThrottleEntry_t			g_splatHistory[kMaxSplatHistory];
int								g_splatHistoryCursor = 0;
int								g_splatFrameTimeMs = -1;
int								g_splatFrameCount = 0;

void EnsureHandlePoolsInit()
{
	if( !g_mediaHandlesInit )
	{
		for( int i = 0; i < kMaxFluidMediaHandles; ++i )
		{
			g_mediaHandles[i] = -1;
		}
		g_mediaHandlesInit = true;
	}
	if( !g_fxHandlesInit )
	{
		for( int i = 0; i < kMaxFluidFxHandles; ++i )
		{
			g_fxHandles[i] = -1;
		}
		g_fxHandlesInit = true;
	}
	if( !g_fireLightHandlesInit )
	{
		for( int i = 0; i < kMaxFluidFireLights; ++i )
		{
			g_fireLightHandles[i] = -1;
		}
		g_fireLightHandlesInit = true;
	}
	if( !g_entityCoatSlotInit )
	{
		for( int i = 0; i < MAX_GENTITIES; ++i )
		{
			g_entityCoatSlot[i] = -1;
		}
		g_entityCoatSlotInit = true;
	}
}

ID_INLINE uint8_t QuantizeCoatByte( float v )
{
	return static_cast<uint8_t>( idMath::ClampInt( 0, 255, idMath::Ftoi( v * 255.0f + 0.5f ) ) );
}

void RemoveEntityCoatAt( int idx )
{
	const int entNum = g_entityCoats[idx].entityNumber;
	if( entNum >= 0 && entNum < MAX_GENTITIES && g_entityCoatSlot[entNum] == idx )
	{
		g_entityCoatSlot[entNum] = -1;
	}
	const int lastIdx = g_entityCoats.Num() - 1;
	g_entityCoats.RemoveIndexFast( idx );
	if( idx < g_entityCoats.Num() && idx != lastIdx )
	{
		const int movedEntNum = g_entityCoats[idx].entityNumber;
		if( movedEntNum >= 0 && movedEntNum < MAX_GENTITIES )
		{
			g_entityCoatSlot[movedEntNum] = static_cast<int16_t>( idx );
		}
	}
}

void SyncEntityCoatPbrIfChanged( entityCoatEntry_t& entry, qhandle_t defHandle )
{
	const uint8_t qWet = QuantizeCoatByte( entry.wetness );
	const uint8_t qBlood = QuantizeCoatByte( entry.bloodSoak );
	const uint8_t qChar = QuantizeCoatByte( entry.charAmount );
	if( !entry.hasSentPbr || entry.sentDefHandle != defHandle ||
		entry.sentWetQ != qWet || entry.sentBloodQ != qBlood || entry.sentCharQ != qChar )
	{
		const renderEntityPbrStatus_t status = { entry.wetness, entry.bloodSoak, entry.charAmount, 0.0f };
		gameRenderWorld->SetEntityPbrStatus( defHandle, status );
		entry.sentWetQ = qWet;
		entry.sentBloodQ = qBlood;
		entry.sentCharQ = qChar;
		entry.sentDefHandle = defHandle;
		entry.hasSentPbr = true;
	}
}

const idMaterial* EnsureImplicitFluidMaterial( const char* name, const char* matText )
{
	if( declManager == NULL || name == NULL || matText == NULL )
	{
		return NULL;
	}

	const idMaterial* existing = declManager->FindMaterial( name, false );
	if( existing == NULL )
	{
		const idDecl* decl = declManager->FindDeclWithoutParsing( DECL_MATERIAL, name, true );
		if( decl == NULL )
		{
			const int count = declManager->GetNumDecls( DECL_MATERIAL );
			if( count > 0 )
			{
				decl = declManager->DeclByIndex( DECL_MATERIAL, count - 1, false );
			}
		}
		if( decl != NULL && idStr::Icmp( decl->GetName(), name ) == 0 )
		{
			const_cast<idDecl*>( decl )->SetText( matText );
		}
		existing = declManager->FindMaterial( name, true );
	}

	if( existing != NULL && existing->IsImplicit() && existing->GetState() == DS_DEFAULTED )
	{
		idDecl* mutableDecl = const_cast<idDecl*>( static_cast<const idDecl*>( existing ) );
		mutableDecl->SetText( matText );
		mutableDecl->Invalidate();
		mutableDecl->EnsureNotPurged();
		existing = declManager->FindMaterial( name, true );
	}
	return existing;
}

void EnsureFluidMaterials()
{
	if( g_fluidMaterialsInit )
	{
		bool allValid = true;
		for( int i = 0; i < SJ_NUM_LIQUID_ELEMS; ++i )
		{
			if( g_fluidMaterials[i] == NULL || g_fluidMaterials[i]->GetState() == DS_DEFAULTED )
			{
				allValid = false;
				break;
			}
		}
		if( allValid )
		{
			return;
		}
	}

	static const char* const waterMatText =
		"material _sj_fluid_water\n"
		"{\n"
		"\ttranslucent\n"
		"\tnonsolid\n"
		"\tnoShadows\n"
		"\ttwoSided\n"
		"\twater\n"
		"\tliquid\n"
		"\t{\n"
		"\t\tprogram refract\n"
		"\t\tvertexParm 0 1.333, 0.015, 0.0, 1.0\n"
		"\t\tvertexParm 1 0.008, 0.002, 0.001, 0.0\n"
		"\t\tvertexParm 2 12.0, 32.0, 1.0, 0.0\n"
		"\t}\n"
		"}\n";

	static const char* const slimeMatText =
		"material _sj_fluid_slime\n"
		"{\n"
		"\ttranslucent\n"
		"\tnonsolid\n"
		"\tnoShadows\n"
		"\ttwoSided\n"
		"\twater\n"
		"\tliquid\n"
		"\t{\n"
		"\t\tprogram refract\n"
		"\t\tvertexParm 0 1.36, 0.020, 0.0, 1.0\n"
		"\t\tvertexParm 1 0.028, 0.004, 0.026, 0.0\n"
		"\t\tvertexParm 2 8.0, 24.0, 0.8, 0.0\n"
		"\t}\n"
		"}\n";

	static const char* const bloodMatText =
		"material _sj_fluid_blood\n"
		"{\n"
		"\ttranslucent\n"
		"\tnonsolid\n"
		"\tnoShadows\n"
		"\ttwoSided\n"
		"\twater\n"
		"\tliquid\n"
		"\t{\n"
		"\t\tprogram refract\n"
		"\t\tvertexParm 0 1.35, 0.018, 0.0, 1.0\n"
		"\t\tvertexParm 1 0.005, 0.045, 0.045, 0.0\n"
		"\t\tvertexParm 2 10.0, 28.0, 0.9, 0.0\n"
		"\t}\n"
		"}\n";

	static const char* const oilMatText =
		"material _sj_fluid_oil\n"
		"{\n"
		"\ttranslucent\n"
		"\tnonsolid\n"
		"\tnoShadows\n"
		"\ttwoSided\n"
		"\twater\n"
		"\tliquid\n"
		"\t{\n"
		"\t\tprogram refract\n"
		"\t\tvertexParm 0 1.46, 0.014, 0.0, 1.0\n"
		"\t\tvertexParm 1 0.038, 0.040, 0.044, 0.0\n"
		"\t\tvertexParm 2 14.0, 36.0, 1.1, 0.0\n"
		"\t}\n"
		"}\n";

	static const char* const lavaMatText =
		"material _sj_fluid_lava\n"
		"{\n"
		"\tnonsolid\n"
		"\tnoShadows\n"
		"\ttwoSided\n"
		"\t{\n"
		"\t\tblend blend\n"
		"\t\tmap _white\n"
		"\t\tred 0.14\n"
		"\t\tgreen 0.04\n"
		"\t\tblue 0.02\n"
		"\t\talpha 1.0\n"
		"\t}\n"
		"\t{\n"
		"\t\tblend add\n"
		"\t\tmap _white\n"
		"\t\tvertexColor\n"
		"\t\tred 1.85 * parm0\n"
		"\t\tgreen 0.52 * parm1\n"
		"\t\tblue 0.08 * parm2\n"
		"\t}\n"
		"}\n";

	g_fluidMaterials[SJ_ELEM_WATER]	= EnsureImplicitFluidMaterial( "_sj_fluid_water", waterMatText );
	g_fluidMaterials[SJ_ELEM_SLIME]	= EnsureImplicitFluidMaterial( "_sj_fluid_slime", slimeMatText );
	g_fluidMaterials[SJ_ELEM_BLOOD]	= EnsureImplicitFluidMaterial( "_sj_fluid_blood", bloodMatText );
	g_fluidMaterials[SJ_ELEM_OIL]	= EnsureImplicitFluidMaterial( "_sj_fluid_oil", oilMatText );
	g_fluidMaterials[SJ_ELEM_LAVA]	= EnsureImplicitFluidMaterial( "_sj_fluid_lava", lavaMatText );
	g_fluidMaterialsInit = true;
}

void FreeTileEntry( tileVisualEntry_t& entry )
{
	if( entry.defHandle >= 0 && gameRenderWorld != NULL )
	{
		gameRenderWorld->FreeEntityDef( entry.defHandle );
	}
	entry.defHandle = -1;
	if( entry.model != NULL && renderModelManager != NULL )
	{
		renderModelManager->FreeModel( entry.model );
	}
	entry.model = NULL;
	entry.builtStamp = 0u;
	entry.hasBuiltOnce = false;
	entry.hasLava = false;
}

ID_INLINE int TileHashKey( int tx, int ty )
{
	const uint32_t h = ( static_cast<uint32_t>( tx ) * 73856093u ) ^ ( static_cast<uint32_t>( ty ) * 19349663u );
	return static_cast<int>( h & 0x7FFFFFFFu );
}

int FindExportedTileIndex( const idList<sjFluidVisualTile_t>& tiles, const idHashIndex& tileHash, int tx, int ty )
{
	const int key = TileHashKey( tx, ty );
	for( int idx = tileHash.First( key ); idx >= 0; idx = tileHash.Next( idx ) )
	{
		if( tiles[idx].tileX == tx && tiles[idx].tileY == ty )
		{
			return idx;
		}
	}
	return -1;
}

const sjFluidVisualCell_t* FindCellInGrid(
	const sjFluidVisualCell_t* const grid[18][18][SJ_FLUID_MAX_SPANS_PER_COL],
	const uint8_t gridCount[18][18],
	int localX,
	int localY,
	float refSurfaceZ )
{
	const int gx = localX + 1;
	const int gy = localY + 1;
	if( gx < 0 || gx >= 18 || gy < 0 || gy >= 18 )
	{
		return NULL;
	}
	const uint8_t cnt = gridCount[gx][gy];
	const sjFluidVisualCell_t* best = NULL;
	float bestDz = 1.0e30f;
	for( uint8_t s = 0; s < cnt; ++s )
	{
		const sjFluidVisualCell_t* c = grid[gx][gy][s];
		const float dz = idMath::Fabs( c->currSurfaceZ - refSurfaceZ );
		if( dz < bestDz )
		{
			bestDz = dz;
			best = c;
		}
	}
	return best;
}

void SetFluidVertTangentAndNormal( idDrawVert& dv, const idVec3& normal )
{
	idVec3 n = normal;
	if( n.Normalize() <= 1.0e-6f )
	{
		n.Set( 0.0f, 0.0f, 1.0f );
	}
	dv.SetNormal( n );

	idVec3 tang( 1.0f, 0.0f, 0.0f );
	if( idMath::Fabs( n.x ) > 0.9f )
	{
		tang.Set( 0.0f, 1.0f, 0.0f );
	}
	tang -= n * ( n * tang );
	if( tang.Normalize() <= 1.0e-6f )
	{
		tang.Set( 0.0f, 1.0f, 0.0f );
	}
	dv.SetTangent( tang );
	const idVec3 bitang = n.Cross( tang );
	dv.SetBiTangent( bitang );
}

void BuildTileRenderModel(
	const idList<sjFluidVisualTile_t>& allTiles,
	const idHashIndex& exportedTileHash,
	const sjFluidVisualTile_t& tile,
	tileVisualEntry_t& entry,
	int timeMs )
{
	if( entry.model == NULL )
	{
		entry.model = renderModelManager->AllocModel();
	}
	entry.model->InitEmpty( va( "_sj_fluid_tile_%d_%d", tile.tileX, tile.tileY ) );

	// Populate 18x18 neighbor lookup grid (lx + 1 in [0..17], ly + 1 in [0..17])
	// from this tile and its 8 neighbors so corner/skirt queries are O(1).
	const sjFluidVisualCell_t* grid[18][18][SJ_FLUID_MAX_SPANS_PER_COL] = {};
	uint8_t gridCount[18][18] = {};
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
				const int nIdx = FindExportedTileIndex( allTiles, exportedTileHash, tile.tileX + dx, tile.tileY + dy );
				if( nIdx >= 0 )
				{
					srcTile = &allTiles[nIdx];
				}
			}
			if( srcTile == NULL )
			{
				continue;
			}
			const int offX = dx * SJ_FLUID_TILE_DIM + 1;
			const int offY = dy * SJ_FLUID_TILE_DIM + 1;
			for( int ci = 0; ci < srcTile->cells.Num(); ++ci )
			{
				const sjFluidVisualCell_t& c = srcTile->cells[ci];
				if( c.topElement == SJ_ELEM_NONE || c.liquidDepth <= 0.05f )
				{
					continue;
				}
				const int gx = c.localX + offX;
				const int gy = c.localY + offY;
				if( gx >= 0 && gx < 18 && gy >= 0 && gy < 18 )
				{
					uint8_t& cnt = gridCount[gx][gy];
					if( cnt < SJ_FLUID_MAX_SPANS_PER_COL )
					{
						grid[gx][gy][cnt++] = &c;
					}
				}
			}
		}
	}

	const float tileOriginX = float( tile.tileX ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
	const float tileOriginY = float( tile.tileY ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
	const float uvScale = 1.0f / 64.0f;

	// NP-5: Precompute shared 17x17 corner height grid when every cell in the 18x18 window has <= 1 span.
	bool hasMultiSpan = false;
	for( int gy = 0; gy < 18 && !hasMultiSpan; ++gy )
	{
		for( int gx = 0; gx < 18; ++gx )
		{
			if( gridCount[gx][gy] > 1 )
			{
				hasMultiSpan = true;
				break;
			}
		}
	}
	float cornerGridZ[17][17];
	uint8_t cornerGridValid[17][17] = {};
	if( !hasMultiSpan )
	{
		for( int vy = 0; vy <= 16; ++vy )
		{
			for( int vx = 0; vx <= 16; ++vx )
			{
				float minZ = 1.0e30f;
				float maxZ = -1.0e30f;
				float sum = 0.0f;
				int cnt = 0;
				for( int oy = 0; oy <= 1; ++oy )
				{
					for( int ox = 0; ox <= 1; ++ox )
					{
						const int gx = vx - ox + 1;
						const int gy = vy - oy + 1;
						if( gridCount[gx][gy] == 1 )
						{
							const sjFluidVisualCell_t* nc = grid[gx][gy][0];
							const float nSurfZ = ( nc->ceilingZ > nc->floorZ ) ? Min( nc->currSurfaceZ, nc->ceilingZ ) : nc->currSurfaceZ;
							sum += nSurfZ;
							minZ = Min( minZ, nSurfZ );
							maxZ = Max( maxZ, nSurfZ );
							++cnt;
						}
					}
				}
				if( cnt > 0 && ( maxZ - minZ ) <= 16.0f )
				{
					cornerGridZ[vy][vx] = sum / float( cnt );
					cornerGridValid[vy][vx] = 1u;
				}
			}
		}
	}

	idList<idDrawVert> verts;
	idList<triIndex_t> indexes;
	int surfId = 0;
	bool tileHasLava = false;

	for( int elemInt = 0; elemInt < SJ_NUM_LIQUID_ELEMS; ++elemInt )
	{
		const sjFluidElement_t elem = static_cast<sjFluidElement_t>( elemInt );
		const idMaterial* mat = g_fluidMaterials[elemInt];
		if( mat == NULL )
		{
			continue;
		}

		verts.Clear();
		indexes.Clear();

		for( int ci = 0; ci < tile.cells.Num(); ++ci )
		{
			const sjFluidVisualCell_t& cell = tile.cells[ci];
			if( cell.topElement != elem || cell.liquidDepth <= 0.05f )
			{
				continue;
			}

			const int lx = cell.localX;
			const int ly = cell.localY;
			const float x0 = tileOriginX + float( lx ) * SJ_FLUID_CELL_SIZE;
			const float x1 = x0 + SJ_FLUID_CELL_SIZE;
			const float y0 = tileOriginY + float( ly ) * SJ_FLUID_CELL_SIZE;
			const float y1 = y0 + SJ_FLUID_CELL_SIZE;

			const float cellSurfZ = ( cell.ceilingZ > cell.floorZ ) ? Min( cell.currSurfaceZ, cell.ceilingZ ) : cell.currSurfaceZ;
			auto sampleCornerZ = [&]( int dx0, int dy0 ) -> float
			{
				const int vx = lx + dx0;
				const int vy = ly + dy0;
				if( !hasMultiSpan && cornerGridValid[vy][vx] != 0u )
				{
					float z = cornerGridZ[vy][vx];
					if( cell.ceilingZ > cell.floorZ )
					{
						z = Min( z, cell.ceilingZ );
					}
					return z;
				}
				float sum = 0.0f;
				int count = 0;
				for( int oy = 0; oy <= 1; ++oy )
				{
					for( int ox = 0; ox <= 1; ++ox )
					{
						const sjFluidVisualCell_t* nc = FindCellInGrid( grid, gridCount, vx - ox, vy - oy, cellSurfZ );
						if( nc != NULL )
						{
							const float nSurfZ = ( nc->ceilingZ > nc->floorZ ) ? Min( nc->currSurfaceZ, nc->ceilingZ ) : nc->currSurfaceZ;
							if( idMath::Fabs( nSurfZ - cellSurfZ ) <= 16.0f )
							{
								sum += nSurfZ;
								++count;
							}
						}
					}
				}
				float z = ( count > 0 ) ? ( sum / float( count ) ) : cellSurfZ;
				if( cell.ceilingZ > cell.floorZ )
				{
					z = Min( z, cell.ceilingZ );
				}
				return z;
			};

			const float z00 = sampleCornerZ( 0, 0 );
			const float z10 = sampleCornerZ( 1, 0 );
			const float z11 = sampleCornerZ( 1, 1 );
			const float z01 = sampleCornerZ( 0, 1 );

			const float dzdx = ( ( z10 - z00 ) + ( z11 - z01 ) ) * ( 0.5f / SJ_FLUID_CELL_SIZE );
			const float dzdy = ( ( z01 - z00 ) + ( z11 - z10 ) ) * ( 0.5f / SJ_FLUID_CELL_SIZE );
			idVec3 topNormal( -dzdx, -dzdy, 1.0f );
			topNormal.Normalize();

			byte vColor[4] = { 255, 255, 255, 255 };
			if( elem == SJ_ELEM_LAVA )
			{
				tileHasLava = true;
				const float pulse = 0.55f + 0.45f * idMath::Sin( x0 * 0.06f + y0 * 0.05f );
				const float glow = idMath::ClampFloat( 0.25f, 1.0f, pulse * idMath::ClampFloat( 0.4f, 1.0f, cell.liquidDepth / 12.0f ) );
				vColor[0] = static_cast<byte>( idMath::Ftoi( glow * 255.0f ) );
				vColor[1] = static_cast<byte>( idMath::Ftoi( glow * 210.0f ) );
				vColor[2] = static_cast<byte>( idMath::Ftoi( glow * 140.0f ) );
				vColor[3] = 255;
			}

			const int baseVert = verts.Num();
			const idVec3 corners[4] =
			{
				idVec3( x0, y0, z00 ),
				idVec3( x1, y0, z10 ),
				idVec3( x1, y1, z11 ),
				idVec3( x0, y1, z01 )
			};
			for( int k = 0; k < 4; ++k )
			{
				idDrawVert& dv = verts.Alloc();
				dv.Clear();
				dv.xyz = corners[k];
				dv.SetTexCoord( corners[k].x * uvScale, corners[k].y * uvScale );
				SetFluidVertTangentAndNormal( dv, topNormal );
				dv.color[0] = vColor[0];
				dv.color[1] = vColor[1];
				dv.color[2] = vColor[2];
				dv.color[3] = vColor[3];
			}
			indexes.Append( static_cast<triIndex_t>( baseVert + 0 ) );
			indexes.Append( static_cast<triIndex_t>( baseVert + 1 ) );
			indexes.Append( static_cast<triIndex_t>( baseVert + 2 ) );
			indexes.Append( static_cast<triIndex_t>( baseVert + 0 ) );
			indexes.Append( static_cast<triIndex_t>( baseVert + 2 ) );
			indexes.Append( static_cast<triIndex_t>( baseVert + 3 ) );

			// Watertight vertical skirt quads at dry edges, element boundaries, or downward steps.
			struct edgeDesc_t
			{
				int		dx;
				int		dy;
				int		c0;
				int		c1;
				idVec3	normal;
			};
			static const edgeDesc_t kEdges[4] =
			{
				{  0, -1, 0, 1, idVec3(  0.0f, -1.0f, 0.0f ) },
				{  1,  0, 1, 2, idVec3(  1.0f,  0.0f, 0.0f ) },
				{  0,  1, 2, 3, idVec3(  0.0f,  1.0f, 0.0f ) },
				{ -1,  0, 3, 0, idVec3( -1.0f,  0.0f, 0.0f ) }
			};

			for( int e = 0; e < 4; ++e )
			{
				const sjFluidVisualCell_t* nCell = FindCellInGrid( grid, gridCount, lx + kEdges[e].dx, ly + kEdges[e].dy, cell.currSurfaceZ );
				float dropFloor = cell.floorZ;
				bool needSkirt = false;
				if( nCell == NULL )
				{
					needSkirt = ( cell.currSurfaceZ - cell.floorZ ) > 0.25f;
				}
				else if( nCell->topElement != elem )
				{
					if( nCell->currSurfaceZ < cell.currSurfaceZ + 0.25f )
					{
						dropFloor = Max( cell.floorZ, Min( cell.currSurfaceZ - 0.5f, nCell->currSurfaceZ ) );
						needSkirt = ( cell.currSurfaceZ - dropFloor ) > 0.1f;
					}
				}
				else if( nCell->currSurfaceZ < cell.currSurfaceZ - 0.5f )
				{
					dropFloor = Max( cell.floorZ, nCell->currSurfaceZ );
					needSkirt = ( cell.currSurfaceZ - dropFloor ) > 0.25f;
				}
				if( !needSkirt )
				{
					continue;
				}

				const idVec3& pA = corners[kEdges[e].c0];
				const idVec3& pB = corners[kEdges[e].c1];
				const float botZ = Max( cell.floorZ, Min( dropFloor, Min( pA.z, pB.z ) - 0.1f ) );

				const int sb = verts.Num();
				const idVec3 sPts[4] =
				{
					pA,
					idVec3( pA.x, pA.y, botZ ),
					idVec3( pB.x, pB.y, botZ ),
					pB
				};
				for( int k = 0; k < 4; ++k )
				{
					idDrawVert& dv = verts.Alloc();
					dv.Clear();
					dv.xyz = sPts[k];
					dv.SetTexCoord( ( sPts[k].x + sPts[k].y ) * uvScale, sPts[k].z * uvScale );
					SetFluidVertTangentAndNormal( dv, kEdges[e].normal );
					dv.color[0] = vColor[0];
					dv.color[1] = vColor[1];
					dv.color[2] = vColor[2];
					dv.color[3] = vColor[3];
				}
				indexes.Append( static_cast<triIndex_t>( sb + 0 ) );
				indexes.Append( static_cast<triIndex_t>( sb + 1 ) );
				indexes.Append( static_cast<triIndex_t>( sb + 2 ) );
				indexes.Append( static_cast<triIndex_t>( sb + 0 ) );
				indexes.Append( static_cast<triIndex_t>( sb + 2 ) );
				indexes.Append( static_cast<triIndex_t>( sb + 3 ) );
			}
		}

		if( verts.Num() > 0 && indexes.Num() > 0 )
		{
			srfTriangles_t* tris = entry.model->AllocSurfaceTriangles( verts.Num(), indexes.Num() );
			memcpy( tris->verts, verts.Ptr(), size_t( verts.Num() ) * sizeof( idDrawVert ) );
			tris->numVerts = verts.Num();
			memcpy( tris->indexes, indexes.Ptr(), size_t( indexes.Num() ) * sizeof( triIndex_t ) );
			tris->numIndexes = indexes.Num();
			tris->tangentsCalculated = true;
			SIMDProcessor->MinMax( tris->bounds[0], tris->bounds[1], tris->verts, tris->numVerts );

			modelSurface_t surf = {};
			surf.id = surfId++;
			surf.shader = mat;
			surf.geometry = tris;
			entry.model->AddSurface( surf );
		}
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
		return;
	}

	const float lavaGlow = tileHasLava ? ( 0.78f + 0.22f * idMath::Sin( float( timeMs ) * 0.0014f + float( tile.tileX * 5 + tile.tileY * 3 ) ) ) : 1.0f;

	memset( &entry.re, 0, sizeof( entry.re ) );
	entry.re.hModel = entry.model;
	entry.re.origin.Zero();
	entry.re.axis.Identity();
	entry.re.bounds = entry.model->Bounds();
	entry.re.entityFlags = RE_FLAG_NO_STATIC_SHADOW_CACHE;
	entry.re.noShadow = true;
	entry.re.shaderParms[SHADERPARM_RED] = lavaGlow;
	entry.re.shaderParms[SHADERPARM_GREEN] = lavaGlow;
	entry.re.shaderParms[SHADERPARM_BLUE] = lavaGlow;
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
}

void UpdateStreamVisuals( const idList<sjFluidVisualStream_t>& streams )
{
	if( gameRenderWorld == NULL || renderModelManager == NULL )
	{
		return;
	}
	if( streams.Num() == 0 )
	{
		if( g_streamDefHandle >= 0 )
		{
			gameRenderWorld->FreeEntityDef( g_streamDefHandle );
			g_streamDefHandle = -1;
		}
		if( g_streamModel != NULL )
		{
			renderModelManager->FreeModel( g_streamModel );
			g_streamModel = NULL;
		}
		return;
	}

	if( g_streamModel == NULL )
	{
		g_streamModel = renderModelManager->AllocModel();
	}
	g_streamModel->InitEmpty( "_sj_fluid_streams" );

	idList<idDrawVert> verts;
	idList<triIndex_t> indexes;
	int surfId = 0;

	for( int elemInt = 0; elemInt < SJ_NUM_LIQUID_ELEMS; ++elemInt )
	{
		const sjFluidElement_t elem = static_cast<sjFluidElement_t>( elemInt );
		const idMaterial* mat = g_fluidMaterials[elemInt];
		if( mat == NULL )
		{
			continue;
		}

		verts.Clear();
		indexes.Clear();

		for( int i = 0; i < streams.Num(); ++i )
		{
			const sjFluidVisualStream_t& st = streams[i];
			if( st.element != elem )
			{
				continue;
			}
			idVec3 seg = st.currentPos - st.startPos;
			float len = seg.Normalize();
			if( len < 2.0f )
			{
				seg = st.velocity;
				if( seg.Normalize() <= 1.0e-4f )
				{
					seg.Set( 0.0f, 0.0f, -1.0f );
				}
				len = 16.0f;
			}
			const idVec3 p0 = st.startPos;
			const idVec3 p1 = st.startPos + seg * len;

			idVec3 side1 = seg.Cross( idVec3( 1.0f, 0.0f, 0.0f ) );
			if( side1.Normalize() <= 1.0e-4f )
			{
				side1 = seg.Cross( idVec3( 0.0f, 1.0f, 0.0f ) );
				side1.Normalize();
			}
			idVec3 side2 = seg.Cross( side1 );
			side2.Normalize();

			const float volU3 = Max( 1.0f, float( st.volumeQ ) / float( SJ_FLUID_Q_PER_U3 ) );
			const float halfW = idMath::ClampFloat( 2.0f, 10.0f, 0.35f * idMath::Pow( volU3, 1.0f / 3.0f ) );

			const idVec3 axes[2] = { side1, side2 };
			const idVec3 norms[2] = { side2, side1 };
			for( int planeIdx = 0; planeIdx < 2; ++planeIdx )
			{
				const idVec3 off = axes[planeIdx] * halfW;
				const int bv = verts.Num();
				const idVec3 pts[4] =
				{
					p0 - off,
					p0 + off,
					p1 + off,
					p1 - off
				};
				const idVec2 uvs[4] =
				{
					idVec2( 0.0f, 0.0f ),
					idVec2( 1.0f, 0.0f ),
					idVec2( 1.0f, len / 32.0f ),
					idVec2( 0.0f, len / 32.0f )
				};
				for( int k = 0; k < 4; ++k )
				{
					idDrawVert& dv = verts.Alloc();
					dv.Clear();
					dv.xyz = pts[k];
					dv.SetTexCoord( uvs[k] );
					SetFluidVertTangentAndNormal( dv, norms[planeIdx] );
					dv.color[0] = dv.color[1] = dv.color[2] = dv.color[3] = 255;
				}
				indexes.Append( static_cast<triIndex_t>( bv + 0 ) );
				indexes.Append( static_cast<triIndex_t>( bv + 1 ) );
				indexes.Append( static_cast<triIndex_t>( bv + 2 ) );
				indexes.Append( static_cast<triIndex_t>( bv + 0 ) );
				indexes.Append( static_cast<triIndex_t>( bv + 2 ) );
				indexes.Append( static_cast<triIndex_t>( bv + 3 ) );
			}
		}

		if( verts.Num() > 0 && indexes.Num() > 0 )
		{
			srfTriangles_t* tris = g_streamModel->AllocSurfaceTriangles( verts.Num(), indexes.Num() );
			memcpy( tris->verts, verts.Ptr(), size_t( verts.Num() ) * sizeof( idDrawVert ) );
			tris->numVerts = verts.Num();
			memcpy( tris->indexes, indexes.Ptr(), size_t( indexes.Num() ) * sizeof( triIndex_t ) );
			tris->numIndexes = indexes.Num();
			tris->tangentsCalculated = true;
			SIMDProcessor->MinMax( tris->bounds[0], tris->bounds[1], tris->verts, tris->numVerts );

			modelSurface_t surf = {};
			surf.id = surfId++;
			surf.shader = mat;
			surf.geometry = tris;
			g_streamModel->AddSurface( surf );
		}
	}

	g_streamModel->FinishSurfaces( false );
	if( surfId == 0 )
	{
		if( g_streamDefHandle >= 0 )
		{
			gameRenderWorld->FreeEntityDef( g_streamDefHandle );
			g_streamDefHandle = -1;
		}
		return;
	}

	memset( &g_streamRenderEntity, 0, sizeof( g_streamRenderEntity ) );
	g_streamRenderEntity.hModel = g_streamModel;
	g_streamRenderEntity.origin.Zero();
	g_streamRenderEntity.axis.Identity();
	g_streamRenderEntity.bounds = g_streamModel->Bounds();
	g_streamRenderEntity.entityFlags = RE_FLAG_NO_STATIC_SHADOW_CACHE;
	g_streamRenderEntity.noShadow = true;
	g_streamRenderEntity.shaderParms[SHADERPARM_RED] = 1.0f;
	g_streamRenderEntity.shaderParms[SHADERPARM_GREEN] = 1.0f;
	g_streamRenderEntity.shaderParms[SHADERPARM_BLUE] = 1.0f;
	g_streamRenderEntity.shaderParms[SHADERPARM_ALPHA] = 1.0f;

	if( g_streamDefHandle < 0 )
	{
		g_streamRenderEntity.forceUpdate = 0;
		g_streamDefHandle = gameRenderWorld->AddEntityDef( &g_streamRenderEntity );
	}
	else
	{
		g_streamRenderEntity.forceUpdate = 1;
		gameRenderWorld->UpdateEntityDef( g_streamDefHandle, &g_streamRenderEntity );
		g_streamRenderEntity.forceUpdate = 0;
	}
}

void PushMediaVolume( int& writeIdx, const renderMedia_t& media )
{
	if( writeIdx >= kMaxFluidGasMediaHandles || gameRenderWorld == NULL )
	{
		return;
	}
	if( g_mediaHandles[writeIdx] < 0 )
	{
		g_mediaHandles[writeIdx] = gameRenderWorld->AddMediaDef( &media );
	}
	else
	{
		gameRenderWorld->UpdateMediaDef( g_mediaHandles[writeIdx], &media );
	}
	if( g_mediaHandles[writeIdx] >= 0 )
	{
		++writeIdx;
	}
}

void UpdateUnderwaterMediaVolume( const idVec3& viewOrigin )
{
	if( gameRenderWorld == NULL )
	{
		return;
	}
	sjFluidElement_t underElem = SJ_ELEM_NONE;
	const bool underwater = SJ_FluidIsCameraUnderwater( viewOrigin, &underElem );
	if( !underwater )
	{
		if( g_underwaterMediaHandle >= 0 )
		{
			gameRenderWorld->FreeMediaDef( g_underwaterMediaHandle );
			g_underwaterMediaHandle = -1;
		}
		return;
	}

	const sjFluidElementSpec_t& eSpec = SJ_FluidGetElementSpec( underElem );
	const bool useElemTable = ( cvarSystem != NULL ) && cvarSystem->GetCVarBool( "r_mediaElements" );

	renderMedia_t m;
	memset( &m, 0, sizeof( m ) );
	m.origin = viewOrigin;
	m.axis.Identity();
	m.shape = MEDIA_SHAPE_BOX;
	m.extents.Set( 512.0f, 512.0f, 512.0f );
	m.distance = Max( 8.0f, eSpec.opticalDistance );
	m.albedo = idMath::ClampFloat( 0.0f, 1.0f, ( eSpec.albedo.x + eSpec.albedo.y + eSpec.albedo.z ) * ( 1.0f / 3.0f ) );
	m.numLayers = 1;
	m.layers[0].bottom = 0.0f;
	m.layers[0].top = 1.0f;
	m.layers[0].density = 1.0f;
	m.layers[0].anchor = 1.0f;
	m.layers[0].tail = 16.0f;
	m.layers[0].softness = 12.0f;
	m.layers[0].element = ( useElemTable && eSpec.renderMediaSlot >= 0 && eSpec.renderMediaSlot < MAX_MEDIA_ELEMENTS ) ? eSpec.renderMediaSlot : -1;
	m.placement = MEDIA_PLACEMENT_NONE;

	if( g_underwaterMediaHandle < 0 )
	{
		g_underwaterMediaHandle = gameRenderWorld->AddMediaDef( &m );
	}
	else
	{
		gameRenderWorld->UpdateMediaDef( g_underwaterMediaHandle, &m );
	}
}

void UpdateMediaVolumes( const idList<sjFluidVisualTile_t>& tiles, const idVec3& viewOrigin, bool hasGasCells )
{
	if( gameRenderWorld == NULL )
	{
		return;
	}
	EnsureHandlePoolsInit();

	if( !hasGasCells )
	{
		for( int i = 0; i < g_activeMediaCount; ++i )
		{
			if( g_mediaHandles[i] >= 0 )
			{
				gameRenderWorld->FreeMediaDef( g_mediaHandles[i] );
				g_mediaHandles[i] = -1;
			}
		}
		g_activeMediaCount = 0;
		UpdateUnderwaterMediaVolume( viewOrigin );
		return;
	}

	struct gasMediaCandidate_t
	{
		float		distSq;
		idBounds	bounds;
		int			gasIndex;
	};
	idList<gasMediaCandidate_t> candidates;

	for( int t = 0; t < tiles.Num(); ++t )
	{
		const sjFluidVisualTile_t& tile = tiles[t];
		const float tileOriginX = float( tile.tileX ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
		const float tileOriginY = float( tile.tileY ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;

		for( int g = 0; g < SJ_NUM_GAS_ELEMS; ++g )
		{
			idBounds gasBounds;
			gasBounds.Clear();
			float maxThick = 0.0f;

			for( int c = 0; c < tile.cells.Num(); ++c )
			{
				const sjFluidVisualCell_t& cell = tile.cells[c];
				const float thick = ( g == SJ_GAS_SMOKE ) ? cell.smokeThicknessU :
									( g == SJ_GAS_STEAM ) ? cell.steamThicknessU : cell.toxicThicknessU;
				if( thick <= 2.0f )
				{
					continue;
				}
				maxThick = Max( maxThick, thick );
				const float x0 = tileOriginX + float( cell.localX ) * SJ_FLUID_CELL_SIZE;
				const float y0 = tileOriginY + float( cell.localY ) * SJ_FLUID_CELL_SIZE;
				const float topZ = ( cell.ceilingZ > cell.floorZ ) ? cell.ceilingZ : ( cell.currSurfaceZ + thick );
				const float botZ = topZ - thick;
				gasBounds.AddPoint( idVec3( x0, y0, botZ ) );
				gasBounds.AddPoint( idVec3( x0 + SJ_FLUID_CELL_SIZE, y0 + SJ_FLUID_CELL_SIZE, topZ ) );
			}

			if( gasBounds.IsCleared() || maxThick <= 2.0f )
			{
				continue;
			}

			gasMediaCandidate_t cand;
			cand.bounds = gasBounds;
			cand.gasIndex = g;
			cand.distSq = ( gasBounds.GetCenter() - viewOrigin ).LengthSqr();
			candidates.Append( cand );
		}
	}

	if( candidates.Num() > 1 )
	{
		std::sort( candidates.Ptr(), candidates.Ptr() + candidates.Num(),
			[]( const gasMediaCandidate_t& a, const gasMediaCandidate_t& b ) { return a.distSq < b.distSq; } );
	}

	const bool useElemTable = ( cvarSystem != NULL ) && cvarSystem->GetCVarBool( "r_mediaElements" );
	int usedMedia = 0;
	for( int i = 0; i < candidates.Num() && usedMedia < kMaxFluidGasMediaHandles; ++i )
	{
		const gasMediaCandidate_t& cand = candidates[i];
		const sjFluidGasSpec_t& gSpec = SJ_FluidGetGasSpec( static_cast<sjFluidGas_t>( cand.gasIndex ) );
		renderMedia_t m;
		memset( &m, 0, sizeof( m ) );
		m.origin = cand.bounds.GetCenter();
		m.axis.Identity();
		m.shape = MEDIA_SHAPE_BOX;
		const idVec3 half = 0.5f * ( cand.bounds[1] - cand.bounds[0] );
		m.extents.Set( Max( 8.0f, half.x ), Max( 8.0f, half.y ), Max( 4.0f, half.z ) );
		m.distance = Max( 8.0f, gSpec.opticalDistance );
		m.albedo = idMath::ClampFloat( 0.0f, 1.0f, ( gSpec.albedo.x + gSpec.albedo.y + gSpec.albedo.z ) * ( 1.0f / 3.0f ) );
		m.numLayers = 1;
		m.layers[0].bottom = 0.0f;
		m.layers[0].top = 1.0f;
		m.layers[0].density = 1.0f;
		m.layers[0].anchor = 1.0f;
		m.layers[0].tail = 16.0f;
		m.layers[0].softness = 12.0f;
		m.layers[0].element = ( useElemTable && gSpec.renderMediaSlot >= 0 && gSpec.renderMediaSlot < MAX_MEDIA_ELEMENTS ) ? gSpec.renderMediaSlot : -1;
		m.placement = MEDIA_PLACEMENT_NONE;

		PushMediaVolume( usedMedia, m );
	}

	for( int i = usedMedia; i < g_activeMediaCount; ++i )
	{
		if( g_mediaHandles[i] >= 0 )
		{
			gameRenderWorld->FreeMediaDef( g_mediaHandles[i] );
			g_mediaHandles[i] = -1;
		}
	}
	g_activeMediaCount = usedMedia;

	UpdateUnderwaterMediaVolume( viewOrigin );
}

void UpdateFireAndHeatHaze( const idList<sjFluidVisualTile_t>& tiles, const idVec3& viewOrigin, int timeMs, bool hasFireOrSteamCells )
{
	if( gameRenderWorld == NULL )
	{
		return;
	}
	EnsureHandlePoolsInit();

	if( !hasFireOrSteamCells )
	{
		for( int i = 0; i < g_activeFxCount; ++i )
		{
			if( g_fxHandles[i] >= 0 )
			{
				gameRenderWorld->FreeFxVolumeDef( g_fxHandles[i] );
				g_fxHandles[i] = -1;
			}
		}
		g_activeFxCount = 0;
		for( int i = 0; i < g_activeFireLightCount; ++i )
		{
			if( g_fireLightHandles[i] >= 0 )
			{
				gameRenderWorld->FreeLightDef( g_fireLightHandles[i] );
				g_fireLightHandles[i] = -1;
			}
		}
		g_activeFireLightCount = 0;
		return;
	}

	struct fxCandidate_t
	{
		float		distSq;
		idBounds	bounds;
		bool		isSteam;
	};
	struct lightCandidate_t
	{
		float		distSq;
		idBounds	bounds;
		int			tileX;
		int			tileY;
	};

	idList<fxCandidate_t> fxCandidates;
	idList<lightCandidate_t> lightCandidates;

	for( int t = 0; t < tiles.Num(); ++t )
	{
		const sjFluidVisualTile_t& tile = tiles[t];
		const float tileOriginX = float( tile.tileX ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
		const float tileOriginY = float( tile.tileY ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;

		idBounds fireBounds;
		fireBounds.Clear();
		idBounds steamBounds;
		steamBounds.Clear();

		for( int c = 0; c < tile.cells.Num(); ++c )
		{
			const sjFluidVisualCell_t& cell = tile.cells[c];
			const float x0 = tileOriginX + float( cell.localX ) * SJ_FLUID_CELL_SIZE;
			const float y0 = tileOriginY + float( cell.localY ) * SJ_FLUID_CELL_SIZE;
			if( cell.burning )
			{
				fireBounds.AddPoint( idVec3( x0, y0, cell.currSurfaceZ ) );
				fireBounds.AddPoint( idVec3( x0 + SJ_FLUID_CELL_SIZE, y0 + SJ_FLUID_CELL_SIZE, cell.currSurfaceZ + 48.0f ) );
			}
			if( cell.scaldingSteam )
			{
				steamBounds.AddPoint( idVec3( x0, y0, cell.currSurfaceZ ) );
				steamBounds.AddPoint( idVec3( x0 + SJ_FLUID_CELL_SIZE, y0 + SJ_FLUID_CELL_SIZE, cell.currSurfaceZ + 48.0f ) );
			}
		}

		if( !fireBounds.IsCleared() )
		{
			const float dSq = ( fireBounds.GetCenter() - viewOrigin ).LengthSqr();
			fxCandidates.Append( { dSq, fireBounds, false } );
			lightCandidates.Append( { dSq, fireBounds, tile.tileX, tile.tileY } );
		}
		if( !steamBounds.IsCleared() )
		{
			const float dSq = ( steamBounds.GetCenter() - viewOrigin ).LengthSqr();
			fxCandidates.Append( { dSq, steamBounds, true } );
		}
	}

	if( fxCandidates.Num() > 1 )
	{
		std::sort( fxCandidates.Ptr(), fxCandidates.Ptr() + fxCandidates.Num(),
			[]( const fxCandidate_t& a, const fxCandidate_t& b ) { return a.distSq < b.distSq; } );
	}
	if( lightCandidates.Num() > 1 )
	{
		std::sort( lightCandidates.Ptr(), lightCandidates.Ptr() + lightCandidates.Num(),
			[]( const lightCandidate_t& a, const lightCandidate_t& b ) { return a.distSq < b.distSq; } );
	}

	int usedFx = 0;
	for( int i = 0; i < fxCandidates.Num() && usedFx < kMaxFluidFxHandles; ++i )
	{
		const fxCandidate_t& cand = fxCandidates[i];
		const idVec3 center = cand.bounds.GetCenter();
		const idVec3 half = 0.5f * ( cand.bounds[1] - cand.bounds[0] );

		renderFxVolume_t fx;
		R_InitDefaultRenderFxVolume( fx );
		fx.origin = center;
		fx.axis.Identity();
		fx.radius.Set( Max( 16.0f, half.x ), Max( 16.0f, half.y ), Max( 24.0f, half.z ) );
		fx.hasLiveOverride = true;
		fx.liveOverride.top.type = FX_LAYER_HEATHAZE;
		if( cand.isSteam )
		{
			fx.liveOverride.top.distortStrength = 0.018f;
			fx.liveOverride.top.distortFreq = 1.1f;
			fx.liveOverride.top.scroll.Set( 0.0f, 0.30f );
			fx.liveOverride.opacity = 0.65f;
			idStr::Copynz( fx.debugName, "sj_fluid_steam_haze", sizeof( fx.debugName ) );
		}
		else
		{
			fx.liveOverride.top.distortStrength = 0.03f;
			fx.liveOverride.top.distortFreq = 1.5f;
			fx.liveOverride.top.scroll.Set( 0.0f, 0.45f );
			fx.liveOverride.opacity = 0.85f;
			idStr::Copynz( fx.debugName, "sj_fluid_fire_haze", sizeof( fx.debugName ) );
		}

		if( g_fxHandles[usedFx] < 0 )
		{
			g_fxHandles[usedFx] = gameRenderWorld->AddFxVolumeDef( &fx );
		}
		else
		{
			gameRenderWorld->UpdateFxVolumeDef( g_fxHandles[usedFx], &fx );
		}
		if( g_fxHandles[usedFx] >= 0 )
		{
			++usedFx;
		}
	}

	int usedLights = 0;
	const idMaterial* defaultPointLight = ( declManager != NULL ) ? declManager->FindMaterial( "lights/defaultPointLight", false ) : NULL;
	for( int i = 0; i < lightCandidates.Num() && usedLights < kMaxFluidFireLights; ++i )
	{
		const lightCandidate_t& cand = lightCandidates[i];
		const idVec3 center = cand.bounds.GetCenter();
		const idVec3 half = 0.5f * ( cand.bounds[1] - cand.bounds[0] );

		renderLight_t rl;
		memset( &rl, 0, sizeof( rl ) );
		rl.axis.Identity();
		rl.origin.Set( center.x, center.y, cand.bounds[0].z + 20.0f );
		rl.pointLight = true;
		const float rad = idMath::ClampFloat( 96.0f, 320.0f, Max( half.x, half.y ) * 2.0f + 96.0f );
		rl.lightRadius.Set( rad, rad, rad );
		rl.dynamicShadowFlags = RL_DYNSHADOW_TRANSIENT | RL_DYNSHADOW_LOD256 | RL_DYNSHADOW_FAST_PCF;
		const float phase = float( cand.tileX * 13 + cand.tileY * 7 );
		const float flicker = 0.85f + 0.15f * idMath::Sin( float( timeMs ) * 0.015f + phase );
		rl.shaderParms[SHADERPARM_RED] = 1.45f * flicker;
		rl.shaderParms[SHADERPARM_GREEN] = 0.58f * flicker;
		rl.shaderParms[SHADERPARM_BLUE] = 0.16f * flicker;
		rl.shaderParms[SHADERPARM_ALPHA] = 1.0f;
		rl.shader = defaultPointLight;

		if( g_fireLightHandles[usedLights] < 0 )
		{
			g_fireLightHandles[usedLights] = gameRenderWorld->AddLightDef( &rl );
		}
		else
		{
			gameRenderWorld->UpdateLightDef( g_fireLightHandles[usedLights], &rl );
		}
		if( g_fireLightHandles[usedLights] >= 0 )
		{
			++usedLights;
		}
	}

	for( int i = usedFx; i < g_activeFxCount; ++i )
	{
		if( g_fxHandles[i] >= 0 )
		{
			gameRenderWorld->FreeFxVolumeDef( g_fxHandles[i] );
			g_fxHandles[i] = -1;
		}
	}
	g_activeFxCount = usedFx;

	for( int i = usedLights; i < g_activeFireLightCount; ++i )
	{
		if( g_fireLightHandles[i] >= 0 )
		{
			gameRenderWorld->FreeLightDef( g_fireLightHandles[i] );
			g_fireLightHandles[i] = -1;
		}
	}
	g_activeFireLightCount = usedLights;
}

void UpdateLavaTileShaderParms( int timeMs )
{
	if( gameRenderWorld == NULL )
	{
		return;
	}
	const float tSec = float( timeMs ) * 0.0014f;
	for( int i = 0; i < g_tileEntries.Num(); ++i )
	{
		tileVisualEntry_t& entry = g_tileEntries[i];
		if( !entry.hasLava || entry.defHandle < 0 )
		{
			continue;
		}
		const float lavaGlow = 0.78f + 0.22f * idMath::Sin( tSec + float( entry.tileX * 5 + entry.tileY * 3 ) );
		entry.re.shaderParms[SHADERPARM_RED] = lavaGlow;
		entry.re.shaderParms[SHADERPARM_GREEN] = lavaGlow;
		entry.re.shaderParms[SHADERPARM_BLUE] = lavaGlow;
		entry.re.forceUpdate = 0;
		gameRenderWorld->UpdateEntityDef( entry.defHandle, &entry.re );
	}
}

void SafeClearEntityCoatPbrStatus( const entityCoatEntry_t& entry )
{
	if( gameRenderWorld == NULL || entry.defHandle < 0 )
	{
		return;
	}
	if( entry.entityNumber < 0 || entry.entityNumber >= MAX_GENTITIES )
	{
		return;
	}
	idEntity* ent = gameLocal.entities[entry.entityNumber];
	if( ent == NULL || gameLocal.spawnIds[entry.entityNumber] != entry.spawnId )
	{
		return;
	}
	if( ent->GetModelDefHandle() != entry.defHandle )
	{
		return;
	}
	const renderEntity_t* re = gameRenderWorld->GetRenderEntity( entry.defHandle );
	if( re != NULL && re->entityNum == entry.entityNumber )
	{
		gameRenderWorld->ClearEntityPbrStatus( entry.defHandle );
	}
}

void UpdateEntityCoats( int timeMs )
{
	if( g_entityCoats.Num() == 0 || gameRenderWorld == NULL )
	{
		return;
	}

	for( int i = g_entityCoats.Num() - 1; i >= 0; --i )
	{
		entityCoatEntry_t& entry = g_entityCoats[i];
		idEntity* ent = ( entry.entityNumber >= 0 && entry.entityNumber < MAX_GENTITIES ) ? gameLocal.entities[entry.entityNumber] : NULL;
		const bool validEnt = ( ent != NULL && gameLocal.spawnIds[entry.entityNumber] == entry.spawnId );
		const qhandle_t curHandle = validEnt ? ent->GetModelDefHandle() : -1;

		if( !validEnt || curHandle < 0 )
		{
			SafeClearEntityCoatPbrStatus( entry );
			RemoveEntityCoatAt( i );
			continue;
		}

		entry.defHandle = curHandle;
		const float dtSec = Max( 0.0f, float( timeMs - entry.lastUpdateMs ) * 0.001f );
		if( dtSec > 0.0f )
		{
			const float decayStep = dtSec / SJ_FLUID_WET_DECAY_SEC;
			entry.wetness = Max( 0.0f, entry.wetness - decayStep );
			entry.bloodSoak = Max( 0.0f, entry.bloodSoak - decayStep );
			entry.charAmount = Max( 0.0f, entry.charAmount - decayStep );
			entry.lastUpdateMs = timeMs;
		}

		if( entry.wetness < 0.01f && entry.bloodSoak < 0.01f && entry.charAmount < 0.01f )
		{
			gameRenderWorld->ClearEntityPbrStatus( curHandle );
			RemoveEntityCoatAt( i );
		}
		else
		{
			SyncEntityCoatPbrIfChanged( entry, curHandle );
		}
	}
}
} // namespace

// ---------------------------------------------------------------------------
// Public FluidVisuals Interface (declared in FluidSystem.h)
// ---------------------------------------------------------------------------

void SJ_FluidUpdateVisuals( const idVec3& viewOrigin, int timeMs )
{
	if( gameRenderWorld == NULL || renderModelManager == NULL )
	{
		return;
	}

	EnsureFluidMaterials();

	const uint32_t curStamp = SJ_FluidGetVisualChangeStamp();
	if( curStamp == g_lastVisualChangeStamp && g_lastVisualChangeStamp != 0u && !g_hasDeferredTileRebuilds )
	{
		UpdateUnderwaterMediaVolume( viewOrigin );
		UpdateEntityCoats( timeMs );
		return;
	}

	idList<sjFluidVisualTile_t> tiles;
	idList<sjFluidVisualStream_t> streams;
	SJ_FluidExportVisualState( tiles, streams );

	if( tiles.Num() == 0 && streams.Num() == 0 && g_entityCoats.Num() == 0 )
	{
		if( g_tileEntries.Num() > 0 || g_streamDefHandle >= 0 || g_activeMediaCount > 0 || g_underwaterMediaHandle >= 0 || g_activeFxCount > 0 || g_activeFireLightCount > 0 )
		{
			SJ_FluidClearVisuals();
		}
		g_lastVisualChangeStamp = curStamp;
		g_hasDeferredTileRebuilds = false;
		return;
	}

	idHashIndex exportedTileHash;
	for( int t = 0; t < tiles.Num(); ++t )
	{
		exportedTileHash.Add( TileHashKey( tiles[t].tileX, tiles[t].tileY ), t );
	}

	for( int i = 0; i < g_tileEntries.Num(); ++i )
	{
		g_tileEntries[i].seen = false;
	}

	struct dirtyTileJob_t
	{
		int		tileIdx;
		int		entryIdx;
		float	distSq;
	};
	idList<dirtyTileJob_t> dirtyJobs;

	for( int t = 0; t < tiles.Num(); ++t )
	{
		const sjFluidVisualTile_t& tile = tiles[t];
		const int key = TileHashKey( tile.tileX, tile.tileY );
		int foundIdx = -1;
		for( int idx = g_tileEntryHash.First( key ); idx >= 0; idx = g_tileEntryHash.Next( idx ) )
		{
			if( g_tileEntries[idx].tileX == tile.tileX && g_tileEntries[idx].tileY == tile.tileY )
			{
				foundIdx = idx;
				break;
			}
		}

		if( foundIdx < 0 )
		{
			tileVisualEntry_t fresh;
			fresh.tileX = tile.tileX;
			fresh.tileY = tile.tileY;
			fresh.seen = true;
			foundIdx = g_tileEntries.Append( fresh );
			g_tileEntryHash.Add( key, foundIdx );
		}

		tileVisualEntry_t& entry = g_tileEntries[foundIdx];
		entry.seen = true;

		if( !entry.hasBuiltOnce || entry.builtStamp != tile.visualStamp )
		{
			const float tileCx = ( float( tile.tileX ) + 0.5f ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
			const float tileCy = ( float( tile.tileY ) + 0.5f ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
			const float dx = tileCx - viewOrigin.x;
			const float dy = tileCy - viewOrigin.y;
			dirtyJobs.Append( { t, foundIdx, dx * dx + dy * dy } );
		}
	}

	if( dirtyJobs.Num() > 1 )
	{
		std::sort( dirtyJobs.Ptr(), dirtyJobs.Ptr() + dirtyJobs.Num(),
			[]( const dirtyTileJob_t& a, const dirtyTileJob_t& b ) { return a.distSq < b.distSq; } );
	}
	constexpr float kUrgentTileDistSq = 512.0f * 512.0f;
	constexpr int kMaxDistantTileRebuildsPerFrame = 16;
	int distantRebuilt = 0;
	int deferredRebuilds = 0;
	for( int j = 0; j < dirtyJobs.Num(); ++j )
	{
		const dirtyTileJob_t& job = dirtyJobs[j];
		if( job.distSq > kUrgentTileDistSq && distantRebuilt >= kMaxDistantTileRebuildsPerFrame )
		{
			deferredRebuilds++;
			continue;
		}
		if( job.distSq > kUrgentTileDistSq )
		{
			distantRebuilt++;
		}
		BuildTileRenderModel( tiles, exportedTileHash, tiles[job.tileIdx], g_tileEntries[job.entryIdx], timeMs );
	}

	bool anyRemoved = false;
	for( int i = g_tileEntries.Num() - 1; i >= 0; --i )
	{
		if( !g_tileEntries[i].seen )
		{
			FreeTileEntry( g_tileEntries[i] );
			g_tileEntries.RemoveIndexFast( i );
			anyRemoved = true;
		}
	}
	if( anyRemoved )
	{
		g_tileEntryHash.Clear();
		for( int i = 0; i < g_tileEntries.Num(); ++i )
		{
			g_tileEntryHash.Add( TileHashKey( g_tileEntries[i].tileX, g_tileEntries[i].tileY ), i );
		}
	}

	sjFluidStats_t fluidStats;
	SJ_FluidGetStats( fluidStats );
	const bool hasGasCells = ( fluidStats.gasCells > 0 );
	const bool hasFireOrSteamCells = ( fluidStats.burningCells > 0 || fluidStats.gasCells > 0 );

	UpdateStreamVisuals( streams );
	UpdateMediaVolumes( tiles, viewOrigin, hasGasCells );
	UpdateFireAndHeatHaze( tiles, viewOrigin, timeMs, hasFireOrSteamCells );
	UpdateLavaTileShaderParms( timeMs );
	UpdateEntityCoats( timeMs );
	g_hasDeferredTileRebuilds = ( deferredRebuilds > 0 );
	if( !g_hasDeferredTileRebuilds )
	{
		g_lastVisualChangeStamp = curStamp;
	}
}

void SJ_FluidClearVisuals()
{
	EnsureHandlePoolsInit();

	for( int i = 0; i < g_tileEntries.Num(); ++i )
	{
		FreeTileEntry( g_tileEntries[i] );
	}
	g_tileEntries.Clear();
	g_tileEntryHash.Free();
	g_lastVisualChangeStamp = 0u;
	g_hasDeferredTileRebuilds = false;
	g_fluidMaterialsInit = false;
	memset( g_fluidMaterials, 0, sizeof( g_fluidMaterials ) );

	if( g_streamDefHandle >= 0 && gameRenderWorld != NULL )
	{
		gameRenderWorld->FreeEntityDef( g_streamDefHandle );
	}
	g_streamDefHandle = -1;
	if( g_streamModel != NULL && renderModelManager != NULL )
	{
		renderModelManager->FreeModel( g_streamModel );
	}
	g_streamModel = NULL;

	for( int i = 0; i < kMaxFluidMediaHandles; ++i )
	{
		if( g_mediaHandles[i] >= 0 && gameRenderWorld != NULL )
		{
			gameRenderWorld->FreeMediaDef( g_mediaHandles[i] );
		}
		g_mediaHandles[i] = -1;
	}
	if( g_underwaterMediaHandle >= 0 && gameRenderWorld != NULL )
	{
		gameRenderWorld->FreeMediaDef( g_underwaterMediaHandle );
	}
	g_underwaterMediaHandle = -1;
	for( int i = 0; i < kMaxFluidFxHandles; ++i )
	{
		if( g_fxHandles[i] >= 0 && gameRenderWorld != NULL )
		{
			gameRenderWorld->FreeFxVolumeDef( g_fxHandles[i] );
		}
		g_fxHandles[i] = -1;
	}
	for( int i = 0; i < kMaxFluidFireLights; ++i )
	{
		if( g_fireLightHandles[i] >= 0 && gameRenderWorld != NULL )
		{
			gameRenderWorld->FreeLightDef( g_fireLightHandles[i] );
		}
		g_fireLightHandles[i] = -1;
	}
	for( int i = 0; i < g_entityCoats.Num(); ++i )
	{
		SafeClearEntityCoatPbrStatus( g_entityCoats[i] );
	}

	g_activeMediaCount = 0;
	g_activeFxCount = 0;
	g_activeFireLightCount = 0;
	g_entityCoats.Clear();
	for( int i = 0; i < MAX_GENTITIES; ++i )
	{
		g_entityCoatSlot[i] = -1;
	}
	g_entityCoatSlotInit = true;
	SJ_FluidResetDeclsCache();
	memset( g_splatHistory, 0, sizeof( g_splatHistory ) );
	g_splatHistoryCursor = 0;
	g_splatFrameTimeMs = -1;
	g_splatFrameCount = 0;
}

void SJ_FluidApplyEntityCoat( idEntity* ent, const sjFluidSample_t& sample, int timeMs )
{
	if( ent == NULL || gameRenderWorld == NULL )
	{
		return;
	}
	const qhandle_t defHandle = ent->GetModelDefHandle();
	if( defHandle < 0 )
	{
		return;
	}

	const bool inLiquid = sample.hasSpan && sample.submersionDepth > 0.0f;
	const bool inSteam = sample.steamDensity > 0.05f;
	float targetWet = inSteam ? idMath::ClampFloat( 0.0f, 0.65f, sample.steamDensity ) : 0.0f;
	float targetBlood = 0.0f;
	float targetChar = 0.0f;

	const sjFluidElement_t elem = ( sample.elementAtPoint != SJ_ELEM_NONE ) ? sample.elementAtPoint : sample.topElement;
	if( inLiquid )
	{
		if( elem == SJ_ELEM_BLOOD )
		{
			targetBlood = Max( targetBlood, idMath::ClampFloat( 0.4f, 1.0f, sample.submersionDepth / 16.0f ) );
		}
		else if( elem == SJ_ELEM_LAVA )
		{
			targetChar = 1.0f;
		}
		else
		{
			targetWet = Max( targetWet, idMath::ClampFloat( 0.35f, 1.0f, sample.submersionDepth / 12.0f ) );
		}
	}
	if( sample.isBurning )
	{
		targetChar = Max( targetChar, 0.85f );
	}

	// NB-18: Early-return on dry/zero-target samples BEFORE touching existing coat's lastUpdateMs so coats decay properly.
	if( targetWet < 0.01f && targetBlood < 0.01f && targetChar < 0.01f )
	{
		return;
	}

	if( ent->entityNumber < 0 || ent->entityNumber >= MAX_GENTITIES )
	{
		return;
	}
	EnsureHandlePoolsInit();

	int existingIdx = g_entityCoatSlot[ent->entityNumber];
	if( existingIdx >= 0 && ( existingIdx >= g_entityCoats.Num() || g_entityCoats[existingIdx].entityNumber != ent->entityNumber ) )
	{
		g_entityCoatSlot[ent->entityNumber] = -1;
		existingIdx = -1;
	}

	if( existingIdx < 0 )
	{
		if( g_entityCoats.Num() >= kMaxEntityCoats )
		{
			int oldestIdx = 0;
			for( int i = 1; i < g_entityCoats.Num(); ++i )
			{
				if( g_entityCoats[i].lastUpdateMs < g_entityCoats[oldestIdx].lastUpdateMs )
				{
					oldestIdx = i;
				}
			}
			SafeClearEntityCoatPbrStatus( g_entityCoats[oldestIdx] );
			RemoveEntityCoatAt( oldestIdx );
		}

		entityCoatEntry_t fresh;
		fresh.entityNumber = ent->entityNumber;
		fresh.spawnId = gameLocal.spawnIds[ent->entityNumber];
		fresh.defHandle = defHandle;
		fresh.wetness = targetWet;
		fresh.bloodSoak = targetBlood;
		fresh.charAmount = targetChar;
		fresh.lastUpdateMs = timeMs;
		existingIdx = g_entityCoats.Append( fresh );
		g_entityCoatSlot[ent->entityNumber] = static_cast<int16_t>( existingIdx );
	}
	else
	{
		entityCoatEntry_t& entry = g_entityCoats[existingIdx];
		if( entry.spawnId != gameLocal.spawnIds[ent->entityNumber] )
		{
			entry.wetness = 0.0f;
			entry.bloodSoak = 0.0f;
			entry.charAmount = 0.0f;
			entry.hasSentPbr = false;
			entry.spawnId = gameLocal.spawnIds[ent->entityNumber];
		}
		entry.defHandle = defHandle;
		entry.wetness = Max( entry.wetness, targetWet );
		entry.bloodSoak = Max( entry.bloodSoak, targetBlood );
		entry.charAmount = Max( entry.charAmount, targetChar );
		entry.lastUpdateMs = timeMs;
	}

	SyncEntityCoatPbrIfChanged( g_entityCoats[existingIdx], defHandle );
}

void SJ_FluidNotifyWorldScorchOrWet( const idVec3& pos, const idVec3& normal, float radius, bool isScorch, float strength )
{
	if( gameRenderWorld == NULL )
	{
		return;
	}

	const int nowMs = gameLocal.time;
	if( g_splatFrameTimeMs != nowMs )
	{
		g_splatFrameTimeMs = nowMs;
		g_splatFrameCount = 0;
	}
	if( g_splatFrameCount >= 8 )
	{
		return;
	}

	for( int i = 0; i < kMaxSplatHistory; ++i )
	{
		const splatThrottleEntry_t& hist = g_splatHistory[i];
		if( hist.timeMs > 0 && hist.isScorch == isScorch && ( nowMs - hist.timeMs ) < 250 )
		{
			if( ( hist.pos - pos ).LengthSqr() < ( 8.0f * 8.0f ) )
			{
				return;
			}
		}
	}

	idVec3 dir = normal;
	if( dir.Normalize() <= 1.0e-5f )
	{
		dir.Set( 0.0f, 0.0f, 1.0f );
	}

	const byte splatType = isScorch ? 3 : 5;
	const float clampedRadius = Max( 4.0f, radius );
	const float clampedStrength = idMath::ClampFloat( 0.05f, 1.0f, strength );
	if( gameRenderWorld->ProjectWorldSplat( pos, dir, clampedRadius, splatType, clampedStrength ) )
	{
		g_splatHistory[g_splatHistoryCursor] = { pos, isScorch, nowMs };
		g_splatHistoryCursor = ( g_splatHistoryCursor + 1 ) % kMaxSplatHistory;
		++g_splatFrameCount;
	}
}

bool SJ_FluidIsCameraUnderwater( const idVec3& viewOrigin, sjFluidElement_t* outElem )
{
	sjFluidSample_t sample;
	if( !SJ_FluidSamplePoint( viewOrigin, sample ) || !sample.hasSpan || sample.submersionDepth <= 0.0f )
	{
		if( outElem != NULL )
		{
			*outElem = SJ_ELEM_NONE;
		}
		return false;
	}
	const sjFluidElement_t elem = ( sample.elementAtPoint != SJ_ELEM_NONE ) ? sample.elementAtPoint : sample.topElement;
	if( outElem != NULL )
	{
		*outElem = elem;
	}
	return ( elem != SJ_ELEM_NONE );
}
