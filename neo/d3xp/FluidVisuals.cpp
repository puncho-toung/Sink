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

#include <algorithm>
#include "Game_local.h"
#include "FluidVisuals_local.h"

const idMaterial*				g_fvFluidMaterials[SJ_NUM_LIQUID_ELEMS] = {};

namespace
{
struct prevDisplacerPose_t
{
	uint64_t		id			= 0ull;
	uint64_t		poseHash	= 0ull;
	idVec3			origin		= vec3_origin;
};

bool							g_fluidMaterialsInit = false;

idList<tileVisualEntry_t>		g_tileEntries;
idHashIndex						g_tileEntryHash;
uint32_t						g_lastVisualChangeStamp = 0u;
uint64_t						g_lastGlobalDisplacerHash = 0ull;
idVec3							g_lastFineLodViewOrigin( 1.0e30f, 1.0e30f, 1.0e30f );
uint32_t						g_fineLodEpoch = 1u;
bool							g_anyTileWaveActive = false;
bool							g_hasDeferredTileRebuilds = false;
int								g_waveSimClockMs = -1;
idList<prevDisplacerPose_t>		g_prevDisplacerPoses;
bool							g_prevDisplacerPosesInit = false;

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
			idDecl* mutableDecl = const_cast<idDecl*>( decl );
			mutableDecl->SetText( matText );
			mutableDecl->Invalidate();
			existing = static_cast<const idMaterial*>( declManager->FindType( DECL_MATERIAL, name, false ) );
		}
		if( existing == NULL )
		{
			existing = declManager->FindMaterial( name, true );
		}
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
			if( g_fvFluidMaterials[i] == NULL || ( g_fvFluidMaterials[i]->IsImplicit() && g_fvFluidMaterials[i]->GetState() == DS_DEFAULTED ) )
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
		"\tunlit\n"
		"\tnonsolid\n"
		"\tnoimpact\n"
		"\tnoShadows\n"
		"\tnoSelfShadow\n"
		"\ttwoSided\n"
		"\twater\n"
		"\tliquid\n"
		"\t{\n"
		"\t\tblend\tbumpmap\n"
		"\t\tmap\ttextures/_baked_bump/blood_stream1_h_local_55f8fdfb.png\n"
		"\t\tscale\t0.87 , 0.87\n"
		"\t\trotate\ttime * 0.0031 + 0.17\n"
		"\t\ttranslate\ttime * 0.006 , time * -0.009\n"
		"\t}\n"
		"\t{\n"
		"\t\tprogram\trefract\n"
		"\t\tvertexParm\t0\t1.333 , 0.015 , 0.0 , 0.55\n"
		"\t\tvertexParm\t1\t0.014 , 0.0055 , 0.0040 , 0.0\n"
		"\t\tvertexParm\t2\t1.0 , 42.0 , 0.85 , 0.0\n"
		"\t\tvertexParm\t3\ttime * -0.009 , time * -0.013 , 32.0 , 0.0\n"
		"\t}\n"
		"\t{\n"
		"\t\tblend\tgl_dst_alpha, gl_one\n"
		"\t\tmaskalpha\n"
		"\t\tnoGlow\n"
		"\t\tcubeMap\tenv/gen2\n"
		"\t\tred\t0.55\n"
		"\t\tgreen\t0.68\n"
		"\t\tblue\t0.75\n"
		"\t\ttexgen\treflect\n"
		"\t}\n"
		"}\n";

	static const char* const slimeMatText =
		"material _sj_fluid_slime\n"
		"{\n"
		"\ttranslucent\n"
		"\tunlit\n"
		"\tnonsolid\n"
		"\tnoimpact\n"
		"\tnoShadows\n"
		"\tnoSelfShadow\n"
		"\ttwoSided\n"
		"\twater\n"
		"\tliquid\n"
		"\t{\n"
		"\t\tblend\tbumpmap\n"
		"\t\tmap\ttextures/_baked_bump/mancubus_slime_local_54558a5c.png\n"
		"\t\tscale\t0.79 , 0.79\n"
		"\t\trotate\ttime * -0.0025 + 0.39\n"
		"\t\ttranslate\ttime * -0.004 , time * 0.005\n"
		"\t}\n"
		"\t{\n"
		"\t\tprogram\trefract\n"
		"\t\tvertexParm\t0\t1.39 , 0.0 , 0.0 , 0.72\n"
		"\t\tvertexParm\t1\t0.042 , 0.0065 , 0.048 , 0.035\n"
		"\t\tvertexParm\t2\t1.0 , 56.0 , 0.45 , 0.0\n"
		"\t\tvertexParm\t3\ttime * 0.006 , time * -0.009 , 115.0 , 0.0\n"
		"\t}\n"
		"\t{\n"
		"\t\tblend\tgl_dst_alpha, gl_one\n"
		"\t\tmaskalpha\n"
		"\t\tnoGlow\n"
		"\t\tcubeMap\tenv/gen2\n"
		"\t\tred\t0.38\n"
		"\t\tgreen\t0.82\n"
		"\t\tblue\t0.30\n"
		"\t\ttexgen\treflect\n"
		"\t}\n"
		"}\n";

	static const char* const bloodMatText =
		"material _sj_fluid_blood\n"
		"{\n"
		"\ttranslucent\n"
		"\tunlit\n"
		"\tnonsolid\n"
		"\tnoimpact\n"
		"\tnoShadows\n"
		"\tnoSelfShadow\n"
		"\ttwoSided\n"
		"\twater\n"
		"\tliquid\n"
		"\t{\n"
		"\t\tblend\tbumpmap\n"
		"\t\tmap\ttextures/_baked_bump/blood_stream1_h_local_55f8fdfb.png\n"
		"\t\tscale\t0.83 , 0.83\n"
		"\t\trotate\ttime * 0.0029 + 0.53\n"
		"\t\ttranslate\ttime * 0.005 , time * 0.007\n"
		"\t}\n"
		"\t{\n"
		"\t\tprogram\trefract\n"
		"\t\tvertexParm\t0\t1.38 , 0.0 , 0.0 , 0.68\n"
		"\t\tvertexParm\t1\t0.012 , 0.075 , 0.082 , 0.050\n"
		"\t\tvertexParm\t2\t1.0 , 48.0 , 0.50 , 0.0\n"
		"\t\tvertexParm\t3\ttime * -0.007 , time * -0.009 , -25.0 , 0.0\n"
		"\t}\n"
		"\t{\n"
		"\t\tblend\tgl_dst_alpha, gl_one\n"
		"\t\tmaskalpha\n"
		"\t\tnoGlow\n"
		"\t\tcubeMap\tenv/gen2\n"
		"\t\tred\t0.68\n"
		"\t\tgreen\t0.26\n"
		"\t\tblue\t0.24\n"
		"\t\ttexgen\treflect\n"
		"\t}\n"
		"}\n";

	static const char* const oilMatText =
		"material _sj_fluid_oil\n"
		"{\n"
		"\ttranslucent\n"
		"\tunlit\n"
		"\tnonsolid\n"
		"\tnoimpact\n"
		"\tnoShadows\n"
		"\tnoSelfShadow\n"
		"\ttwoSided\n"
		"\twater\n"
		"\tliquid\n"
		"\t{\n"
		"\t\tblend\tbumpmap\n"
		"\t\tmap\ttextures/_baked_bump/blood_stream1_h_local_55f8fdfb.png\n"
		"\t\tscale\t0.73 , 0.73\n"
		"\t\trotate\ttime * -0.0037 + 0.71\n"
		"\t\ttranslate\ttime * -0.003 , time * -0.005\n"
		"\t}\n"
		"\t{\n"
		"\t\tprogram\trefract\n"
		"\t\tvertexParm\t0\t1.49 , 0.022 , 0.0 , 0.48\n"
		"\t\tvertexParm\t1\t0.034 , 0.044 , 0.062 , 0.035\n"
		"\t\tvertexParm\t2\t1.0 , 64.0 , 0.38 , 0.0\n"
		"\t\tvertexParm\t3\ttime * 0.005 , time * -0.007 , 65.0 , 0.0\n"
		"\t}\n"
		"\t{\n"
		"\t\tblend\tgl_dst_alpha, gl_one\n"
		"\t\tmaskalpha\n"
		"\t\tnoGlow\n"
		"\t\tcubeMap\tenv/gen2\n"
		"\t\tred\t0.82\n"
		"\t\tgreen\t0.78\n"
		"\t\tblue\t0.88\n"
		"\t\ttexgen\treflect\n"
		"\t}\n"
		"}\n";

	static const char* const lavaMatText =
		"material _sj_fluid_lava\n"
		"{\n"
		"\tnoSelfShadow\n"
		"\tnoShadows\n"
		"\tnonsolid\n"
		"\tnoimpact\n"
		"\ttwoSided\n"
		"\tliquid\n"
		"\t{\n"
		"\t\tblend\tbumpmap\n"
		"\t\tmap\ttextures/_baked_bump/lava1_local_9ccbc60c.png\n"
		"\t\tscale\t0.73 , 0.73\n"
		"\t\trotate\ttime * 0.0033 + 0.17\n"
		"\t\ttranslate\ttime * 0.008 , time * -0.013\n"
		"\t}\n"
		"\t{\n"
		"\t\tblend\tdiffusemap\n"
		"\t\tmap\ttextures/hell/lavascroll.tga\n"
		"\t\tscale\t0.73 , 0.73\n"
		"\t\trotate\ttime * 0.0033 + 0.17\n"
		"\t\ttranslate\ttime * 0.008 , time * -0.013\n"
		"\t}\n"
		"\t{\n"
		"\t\tblend\trmaomap\n"
		"\t\tmap\ttextures/hell/lava1_rmao.png\n"
		"\t\tscale\t0.73 , 0.73\n"
		"\t\trotate\ttime * -0.0027 + 0.41\n"
		"\t\ttranslate\ttime * -0.009 , time * 0.011\n"
		"\t}\n"
		"\t{\n"
		"\t\tmap\ttextures/hell/lavascroll\n"
		"\t\tscale\t0.67 , 0.67\n"
		"\t\trotate\ttime * 0.0037 + 0.17\n"
		"\t\ttranslate\ttime * 0.007 , time * -0.011\n"
		"\t\tmaskcolor\n"
		"\t}\n"
		"\t{\n"
		"\t\tblend\tgl_dst_alpha, gl_one\n"
		"\t\tmap\ttextures/hell/lava1fx.tga\n"
		"\t\trgb\tfireballtable[ time * 0.07 ]\n"
		"\t\tscale\t0.67 , 0.67\n"
		"\t\trotate\ttime * 0.0037 + 0.17\n"
		"\t\ttranslate\ttime * 0.011 , time * -0.006\n"
		"\t}\n"
		"\t{\n"
		"\t\tmap\ttextures/hell/lavascroll\n"
		"\t\tscale\t1.29 , 1.29\n"
		"\t\trotate\ttime * -0.0029 + 0.59\n"
		"\t\ttranslate\ttime * -0.009 , time * 0.006\n"
		"\t\tmaskcolor\n"
		"\t}\n"
		"\t{\n"
		"\t\tblend\tgl_dst_alpha, gl_one\n"
		"\t\tmap\ttextures/hell/lava1fx.tga\n"
		"\t\trgb\tfireballtable[ time * 0.19 ]\n"
		"\t\tscale\t1.29 , 1.29\n"
		"\t\trotate\ttime * -0.0029 + 0.59\n"
		"\t\ttranslate\ttime * -0.013 , time * 0.010\n"
		"\t}\n"
		"\t{\n"
		"\t\tblend\tadd\n"
		"\t\tmap\ttextures/hell/lava1fx.tga\n"
		"\t\tscale\t0.43 , 0.43\n"
		"\t\trotate\ttime * 0.0023 + 0.37\n"
		"\t\ttranslate\ttime * 0.006 , time * 0.009\n"
		"\t\tred\t0.30\n"
		"\t\tgreen\t0.08\n"
		"\t\tblue\t0.015\n"
		"\t}\n"
		"}\n";

	g_fvFluidMaterials[SJ_ELEM_WATER]	= EnsureImplicitFluidMaterial( "_sj_fluid_water", waterMatText );
	g_fvFluidMaterials[SJ_ELEM_SLIME]	= EnsureImplicitFluidMaterial( "_sj_fluid_slime", slimeMatText );
	g_fvFluidMaterials[SJ_ELEM_BLOOD]	= EnsureImplicitFluidMaterial( "_sj_fluid_blood", bloodMatText );
	g_fvFluidMaterials[SJ_ELEM_OIL]	= EnsureImplicitFluidMaterial( "_sj_fluid_oil", oilMatText );
	g_fvFluidMaterials[SJ_ELEM_LAVA]	= EnsureImplicitFluidMaterial( "_sj_fluid_lava", lavaMatText );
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
	delete entry.wave;
	entry.wave = NULL;
	entry.builtStamp = 0u;
	entry.builtDisplacerHash = 0ull;
	entry.builtLodEpoch = 0u;
	entry.hasBuiltOnce = false;
	entry.hasLava = false;
	entry.builtFineSubdiv = false;
	entry.waveDirty = false;
}

int FindTileEntryIndex( int tx, int ty )
{
	const int key = FV_TileHashKey( tx, ty );
	for( int idx = g_tileEntryHash.First( key ); idx >= 0; idx = g_tileEntryHash.Next( idx ) )
	{
		if( g_tileEntries[idx].tileX == tx && g_tileEntries[idx].tileY == ty )
		{
			return idx;
		}
	}
	return -1;
}

uint64_t HashSingleDisplacerPose( const sjFluidDisplacer_t& d )
{
	uint64_t h = 14695981039346656037ull;
	h = FV_HashMixU64( h, d.id );
	h = FV_HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.origin.x * 4.0f + 0.5f ) ) ) ) );
	h = FV_HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.origin.y * 4.0f + 0.5f ) ) ) ) );
	h = FV_HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.origin.z * 4.0f + 0.5f ) ) ) ) );
	for( int r = 0; r < 3; ++r )
	{
		for( int c = 0; c < 3; ++c )
		{
			const int q = idMath::Ftoi( idMath::Floor( d.axis[r][c] * 256.0f + 0.5f ) );
			h = FV_HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( q ) ) );
		}
	}
	h = FV_HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.halfExtents.x * 4.0f + 0.5f ) ) ) ) );
	h = FV_HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.halfExtents.y * 4.0f + 0.5f ) ) ) ) );
	h = FV_HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.halfExtents.z * 4.0f + 0.5f ) ) ) ) );
	if( !d.atRest )
	{
		h = FV_HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.linearVelocity.x * 0.5f + 0.5f ) ) ) ) );
		h = FV_HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.linearVelocity.y * 0.5f + 0.5f ) ) ) ) );
		h = FV_HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.linearVelocity.z * 0.5f + 0.5f ) ) ) ) );
	}
	h = FV_HashMixU64( h, ( d.isActor ? 1ull : 0ull ) | ( d.atRest ? 2ull : 0ull ) );
	return h;
}

uint64_t ComputeTileDisplacerHash(
	int tileX,
	int tileY,
	const idList<sjFluidDisplacer_t>& displacers,
	const idList<uint64_t>& poseHashes )
{
	if( displacers.Num() == 0 )
	{
		return 0ull;
	}
	const float tileOriginX = float( tileX ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
	const float tileOriginY = float( tileY ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
	const float minX = tileOriginX - 8.0f;
	const float maxX = tileOriginX + 264.0f;
	const float minY = tileOriginY - 8.0f;
	const float maxY = tileOriginY + 264.0f;

	uint64_t h = 0ull;
	bool anyHit = false;
	for( int i = 0; i < displacers.Num(); ++i )
	{
		const sjFluidDisplacer_t& d = displacers[i];
		if( d.worldBounds[1].x + 24.0f >= minX && d.worldBounds[0].x - 24.0f <= maxX &&
			d.worldBounds[1].y + 24.0f >= minY && d.worldBounds[0].y - 24.0f <= maxY )
		{
			if( !anyHit )
			{
				h = 14695981039346656037ull;
				anyHit = true;
			}
			h = FV_HashMixU64( h, poseHashes[i] );
		}
	}
	if( anyHit && h == 0ull )
	{
		h = 1ull;
	}
	return h;
}

bool TileHaloHasMultiSpan(
	const idList<sjFluidVisualTile_t>& allTiles,
	const idHashIndex& exportedTileHash,
	const sjFluidVisualTile_t& tile )
{
	uint8_t gridCount[20][20] = {};
	for( int dy = -1; dy <= 1; ++dy )
	{
		for( int dx = -1; dx <= 1; ++dx )
		{
			const sjFluidVisualTile_t* srcTile = ( dx == 0 && dy == 0 ) ? &tile : NULL;
			if( srcTile == NULL )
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
				if( ( c.topElement == SJ_ELEM_NONE || c.liquidDepth <= 0.05f ) && !FV_CellHasLavaBody( c ) )
				{
					continue;
				}
				const int gx = c.localX + offX;
				const int gy = c.localY + offY;
				if( gx >= 0 && gx < 20 && gy >= 0 && gy < 20 )
				{
					if( ++gridCount[gx][gy] > 1 )
					{
						return true;
					}
				}
			}
		}
	}
	return false;
}

void PopulateTileWaveOpenMask(
	float tileOriginX,
	float tileOriginY,
	const sjFluidVisualCell_t* const cellGrid[SJ_FLUID_TILE_DIM][SJ_FLUID_TILE_DIM],
	const idList<sjFluidDisplacer_t>& displacers,
	const idList<int>& flatDispIndices,
	int dispStart,
	int dispCount,
	tileWaveState_t& wave )
{
	for( int iy = 0; iy < kFluidSubDim; ++iy )
	{
		const int ly = iy >> 2;
		const int y = iy + 2;
		for( int ix = 0; ix < kFluidSubDim; ++ix )
		{
			const int lx = ix >> 2;
			const int x = ix + 2;
			const sjFluidVisualCell_t* c = cellGrid[ly][lx];
			const uint8_t open = ( c != NULL && c->liquidDepth > 0.25f && !FV_IsCellCeilingPinned( *c ) ) ? 1u : 0u;
			wave.openMask[y][x] = open;
			if( open == 0u )
			{
				wave.curr[y][x] = 0.0f;
				wave.prev[y][x] = 0.0f;
			}
		}
	}

	// Mark sub-cells deeply inside solid surface-piercing OBB hulls (dObb < -4.0f) as reflective walls (0).
	for( int k = 0; k < dispCount; ++k )
	{
		const sjFluidDisplacer_t& disp = displacers[flatDispIndices[dispStart + k]];
		const int ix0 = idMath::ClampInt( 0, kFluidSubDim - 1, idMath::Ftoi( idMath::Floor( ( disp.worldBounds[0].x - tileOriginX ) / kFluidSubPitchU ) ) );
		const int ix1 = idMath::ClampInt( 0, kFluidSubDim - 1, idMath::Ftoi( idMath::Floor( ( disp.worldBounds[1].x - tileOriginX ) / kFluidSubPitchU ) ) );
		const int iy0 = idMath::ClampInt( 0, kFluidSubDim - 1, idMath::Ftoi( idMath::Floor( ( disp.worldBounds[0].y - tileOriginY ) / kFluidSubPitchU ) ) );
		const int iy1 = idMath::ClampInt( 0, kFluidSubDim - 1, idMath::Ftoi( idMath::Floor( ( disp.worldBounds[1].y - tileOriginY ) / kFluidSubPitchU ) ) );
		if( ix1 < ix0 || iy1 < iy0 )
		{
			continue;
		}
		for( int iy = iy0; iy <= iy1; ++iy )
		{
			const int ly = iy >> 2;
			const int y = iy + 2;
			const float wy = tileOriginY + ( float( iy ) + 0.5f ) * kFluidSubPitchU;
			for( int ix = ix0; ix <= ix1; ++ix )
			{
				const int x = ix + 2;
				if( wave.openMask[y][x] == 0u )
				{
					continue;
				}
				const sjFluidVisualCell_t* c = cellGrid[ly][ix >> 2];
				if( c == NULL )
				{
					continue;
				}
				const float surfZ = FV_GetCellSurfaceZ( *c );
				if( disp.worldBounds[0].z >= surfZ + 1.0f || disp.worldBounds[1].z <= surfZ - 6.0f )
				{
					continue;
				}
				const float wx = tileOriginX + ( float( ix ) + 0.5f ) * kFluidSubPitchU;
				idVec2 outWorld;
				const float dObb = FV_EvalDisplacerHullSdf( disp, wx, wy, surfZ, outWorld );
				if( dObb < -4.0f )
				{
					wave.openMask[y][x] = 0u;
					wave.curr[y][x] = 0.0f;
					wave.prev[y][x] = 0.0f;
				}
			}
		}
	}
}

void ExchangeTileWaveHalos( const idList<int>& waveEntryIndices, bool markDirtyOnChange )
{
	for( int wi = 0; wi < waveEntryIndices.Num(); ++wi )
	{
		tileVisualEntry_t& entry = g_tileEntries[waveEntryIndices[wi]];
		if( entry.wave == NULL )
		{
			continue;
		}
		tileWaveState_t& dst = *entry.wave;
		bool haloChanged = false;

		for( int ndy = -1; ndy <= 1; ++ndy )
		{
			const int dstY0 = ( ndy < 0 ) ? 0 : ( ( ndy > 0 ) ? ( kFluidSubDim + 2 ) : 2 );
			const int srcY0 = ( ndy < 0 ) ? kFluidSubDim : 2;
			const int cntY  = ( ndy == 0 ) ? kFluidSubDim : 2;

			for( int ndx = -1; ndx <= 1; ++ndx )
			{
				if( ndx == 0 && ndy == 0 )
				{
					continue;
				}
				const int dstX0 = ( ndx < 0 ) ? 0 : ( ( ndx > 0 ) ? ( kFluidSubDim + 2 ) : 2 );
				const int srcX0 = ( ndx < 0 ) ? kFluidSubDim : 2;
				const int cntX  = ( ndx == 0 ) ? kFluidSubDim : 2;

				const int nEntryIdx = FindTileEntryIndex( entry.tileX + ndx, entry.tileY + ndy );
				const tileWaveState_t* src = ( nEntryIdx >= 0 ) ? g_tileEntries[nEntryIdx].wave : NULL;
				if( src != NULL )
				{
					for( int ry = 0; ry < cntY; ++ry )
					{
						const int dy = dstY0 + ry;
						const int sy = srcY0 + ry;
						for( int rx = 0; rx < cntX; ++rx )
						{
							const int dx = dstX0 + rx;
							const int sx = srcX0 + rx;
							const float sv = src->curr[sy][sx];
							const uint8_t sm = src->openMask[sy][sx];
							if( dst.curr[dy][dx] != sv || dst.openMask[dy][dx] != sm )
							{
								dst.curr[dy][dx] = sv;
								dst.openMask[dy][dx] = sm;
								haloChanged = true;
							}
						}
					}
				}
				else
				{
					for( int ry = 0; ry < cntY; ++ry )
					{
						const int dy = dstY0 + ry;
						for( int rx = 0; rx < cntX; ++rx )
						{
							const int dx = dstX0 + rx;
							if( dst.curr[dy][dx] != 0.0f || dst.openMask[dy][dx] != 0u )
							{
								dst.curr[dy][dx] = 0.0f;
								dst.openMask[dy][dx] = 0u;
								haloChanged = true;
							}
						}
					}
				}
			}
		}

		if( markDirtyOnChange && haloChanged )
		{
			entry.waveDirty = true;
		}
	}
}

void StepFluidTileWaves(
	const idList<sjFluidVisualTile_t>& tiles,
	const idList<int>& tileToEntryIdx,
	const idList<sjFluidVisualStream_t>& streams,
	const idList<sjFluidDisplacer_t>& displacers,
	const idList<uint64_t>& dispPoseHashes,
	const idVec3& viewOrigin,
	int timeMs )
{
	// Detect displacer pose changes / newly entered bodies against the previous stepped pose snapshot.
	idList<uint8_t> dispPoseChanged;
	idList<uint8_t> dispNewlyEntered;
	idList<idVec3> dispDeltaOrigin;
	dispPoseChanged.SetNum( displacers.Num() );
	dispNewlyEntered.SetNum( displacers.Num() );
	dispDeltaOrigin.SetNum( displacers.Num() );
	for( int di = 0; di < displacers.Num(); ++di )
	{
		dispPoseChanged[di] = 0u;
		dispNewlyEntered[di] = 0u;
		dispDeltaOrigin[di].Zero();
		if( !g_prevDisplacerPosesInit )
		{
			continue;
		}
		const uint64_t id = displacers[di].id;
		int prevIdx = -1;
		for( int pi = 0; pi < g_prevDisplacerPoses.Num(); ++pi )
		{
			if( g_prevDisplacerPoses[pi].id == id )
			{
				prevIdx = pi;
				break;
			}
		}
		if( prevIdx < 0 )
		{
			dispPoseChanged[di] = 1u;
			dispNewlyEntered[di] = 1u;
		}
		else if( g_prevDisplacerPoses[prevIdx].poseHash != dispPoseHashes[di] )
		{
			dispPoseChanged[di] = 1u;
			dispDeltaOrigin[di] = displacers[di].origin - g_prevDisplacerPoses[prevIdx].origin;
		}
	}

	struct waveTileCtx_t
	{
		int		tileIdx;
		int		entryIdx;
		float	tileOriginX;
		float	tileOriginY;
		float	minFloorZ;
		float	maxSurfZ;
		int		dispStart;
		int		dispCount;
		bool	hasDisturbance;
		bool	hasFastFlow;
		bool	hasAnyOpenWet;
		const sjFluidVisualCell_t* cellGrid[SJ_FLUID_TILE_DIM][SJ_FLUID_TILE_DIM];
	};

	const float maxWaveDistSq = Square( kFluidWaveSimDistU );
	idList<waveTileCtx_t> nearCtxs;
	idList<int> entryToCtx;
	entryToCtx.SetNum( g_tileEntries.Num() );
	for( int i = 0; i < entryToCtx.Num(); ++i )
	{
		entryToCtx[i] = -1;
	}
	idList<int> flatDispIndices;
	bool wasAnyWaveActive = false;
	bool anyNewDisturbance = false;

	for( int t = 0; t < tiles.Num(); ++t )
	{
		const int entryIdx = tileToEntryIdx[t];
		if( entryIdx < 0 )
		{
			continue;
		}
		tileVisualEntry_t& entry = g_tileEntries[entryIdx];
		const sjFluidVisualTile_t& tile = tiles[t];
		const float distSq = FV_TileClosestDistSqXY( tile.tileX, tile.tileY, viewOrigin );
		if( distSq > maxWaveDistSq )
		{
			if( entry.wave != NULL )
			{
				delete entry.wave;
				entry.wave = NULL;
				entry.waveDirty = false;
			}
			continue;
		}

		if( entry.wave != NULL && entry.wave->active )
		{
			wasAnyWaveActive = true;
		}

		const int ctxIdx = nearCtxs.Num();
		waveTileCtx_t& ctx = nearCtxs.Alloc();
		ctx.tileIdx = t;
		ctx.entryIdx = entryIdx;
		ctx.tileOriginX = float( tile.tileX ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
		ctx.tileOriginY = float( tile.tileY ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
		ctx.minFloorZ = 1.0e30f;
		ctx.maxSurfZ = -1.0e30f;
		ctx.dispStart = flatDispIndices.Num();
		ctx.dispCount = 0;
		ctx.hasDisturbance = false;
		ctx.hasFastFlow = false;
		ctx.hasAnyOpenWet = false;
		memset( ctx.cellGrid, 0, sizeof( ctx.cellGrid ) );
		entryToCtx[entryIdx] = ctxIdx;

		for( int ci = 0; ci < tile.cells.Num(); ++ci )
		{
			const sjFluidVisualCell_t& c = tile.cells[ci];
			if( c.topElement == SJ_ELEM_NONE || c.liquidDepth <= 0.25f || FV_IsCellCeilingPinned( c ) )
			{
				continue;
			}
			if( c.localX < 0 || c.localX >= SJ_FLUID_TILE_DIM || c.localY < 0 || c.localY >= SJ_FLUID_TILE_DIM )
			{
				continue;
			}
			const sjFluidVisualCell_t*& slot = ctx.cellGrid[c.localY][c.localX];
			if( slot == NULL || c.currSurfaceZ > slot->currSurfaceZ )
			{
				slot = &c;
			}
			ctx.minFloorZ = Min( ctx.minFloorZ, c.floorZ );
			ctx.maxSurfZ = Max( ctx.maxSurfZ, FV_GetCellSurfaceZ( c ) );
			ctx.hasAnyOpenWet = true;
			if( c.flowVelXY.LengthSqr() > ( 22.0f * 22.0f ) )
			{
				ctx.hasFastFlow = true;
				ctx.hasDisturbance = true;
			}
		}

		if( !ctx.hasAnyOpenWet )
		{
			continue;
		}

		const float minX = ctx.tileOriginX - 16.0f;
		const float maxX = ctx.tileOriginX + 272.0f;
		const float minY = ctx.tileOriginY - 16.0f;
		const float maxY = ctx.tileOriginY + 272.0f;

		for( int di = 0; di < displacers.Num(); ++di )
		{
			const sjFluidDisplacer_t& d = displacers[di];
			if( d.worldBounds[0].z >= ctx.maxSurfZ + 2.0f || d.worldBounds[1].z <= ctx.minFloorZ )
			{
				continue;
			}
			if( d.worldBounds[1].x + 12.0f >= minX && d.worldBounds[0].x - 12.0f <= maxX &&
				d.worldBounds[1].y + 12.0f >= minY && d.worldBounds[0].y - 12.0f <= maxY )
			{
				flatDispIndices.Append( di );
				++ctx.dispCount;
				if( !d.atRest || d.linearVelocity.LengthSqr() > 25.0f || dispPoseChanged[di] != 0u )
				{
					ctx.hasDisturbance = true;
				}
			}
		}

		for( int si = 0; si < streams.Num(); ++si )
		{
			const sjFluidVisualStream_t& st = streams[si];
			if( st.currentPos.x < minX || st.currentPos.x > maxX ||
				st.currentPos.y < minY || st.currentPos.y > maxY )
			{
				continue;
			}
			const int clx = idMath::ClampInt( 0, SJ_FLUID_TILE_DIM - 1, idMath::Ftoi( idMath::Floor( ( st.currentPos.x - ctx.tileOriginX ) * SJ_FLUID_INV_CELL_SIZE ) ) );
			const int cly = idMath::ClampInt( 0, SJ_FLUID_TILE_DIM - 1, idMath::Ftoi( idMath::Floor( ( st.currentPos.y - ctx.tileOriginY ) * SJ_FLUID_INV_CELL_SIZE ) ) );
			bool nearWet = false;
			for( int oy = -1; oy <= 1 && !nearWet; ++oy )
			{
				const int ny = cly + oy;
				if( ny < 0 || ny >= SJ_FLUID_TILE_DIM )
				{
					continue;
				}
				for( int ox = -1; ox <= 1; ++ox )
				{
					const int nx = clx + ox;
					if( nx < 0 || nx >= SJ_FLUID_TILE_DIM )
					{
						continue;
					}
					const sjFluidVisualCell_t* c = ctx.cellGrid[ny][nx];
					if( c != NULL && idMath::Fabs( st.currentPos.z - FV_GetCellSurfaceZ( *c ) ) <= 24.0f )
					{
						nearWet = true;
						break;
					}
				}
			}
			if( nearWet )
			{
				ctx.hasDisturbance = true;
				break;
			}
		}

		if( ctx.hasDisturbance )
		{
			anyNewDisturbance = true;
		}
	}

	auto savePrevDisplacerPoses = [&]()
	{
		g_prevDisplacerPoses.SetNum( displacers.Num() );
		for( int di = 0; di < displacers.Num(); ++di )
		{
			g_prevDisplacerPoses[di].id = displacers[di].id;
			g_prevDisplacerPoses[di].poseHash = dispPoseHashes[di];
			g_prevDisplacerPoses[di].origin = displacers[di].origin;
		}
		g_prevDisplacerPosesInit = true;
	};

	if( !wasAnyWaveActive && !anyNewDisturbance )
	{
		g_anyTileWaveActive = false;
		savePrevDisplacerPoses();
		return;
	}

	// Compute synchronized 60 Hz (16 ms) substep count (clamped to <= 3 substeps per frame).
	int numSubsteps = 0;
	if( !wasAnyWaveActive || g_waveSimClockMs < 0 )
	{
		g_waveSimClockMs = timeMs - 16;
		numSubsteps = 1;
	}
	else
	{
		int dtMs = timeMs - g_waveSimClockMs;
		if( dtMs < 0 )
		{
			g_waveSimClockMs = timeMs;
			dtMs = 0;
		}
		else if( dtMs > 48 )
		{
			g_waveSimClockMs = timeMs - 48;
			dtMs = 48;
		}
		numSubsteps = Min( 3, dtMs / 16 );
	}

	if( numSubsteps <= 0 )
	{
		g_anyTileWaveActive = wasAnyWaveActive || anyNewDisturbance;
		if( !g_prevDisplacerPosesInit )
		{
			savePrevDisplacerPoses();
		}
		return;
	}

	// Allocate tileWaveState_t on demand for disturbed tiles and refresh openMask on all allocated near tiles.
	idList<int> activeCtxIndices;
	idList<int> waveEntryIndices;
	auto ensureCtxWaveAllocated = [&]( int ctxIdx ) -> bool
	{
		const waveTileCtx_t& ctx = nearCtxs[ctxIdx];
		if( !ctx.hasAnyOpenWet )
		{
			return false;
		}
		tileVisualEntry_t& entry = g_tileEntries[ctx.entryIdx];
		if( entry.wave == NULL )
		{
			entry.wave = new tileWaveState_t();
			entry.wave->lastStepMs = g_waveSimClockMs;
			PopulateTileWaveOpenMask(
				ctx.tileOriginX, ctx.tileOriginY, ctx.cellGrid,
				displacers, flatDispIndices, ctx.dispStart, ctx.dispCount, *entry.wave );
			activeCtxIndices.Append( ctxIdx );
			waveEntryIndices.Append( ctx.entryIdx );
			return true;
		}
		return false;
	};

	for( int ci = 0; ci < nearCtxs.Num(); ++ci )
	{
		const waveTileCtx_t& ctx = nearCtxs[ci];
		tileVisualEntry_t& entry = g_tileEntries[ctx.entryIdx];
		if( entry.wave != NULL )
		{
			PopulateTileWaveOpenMask(
				ctx.tileOriginX, ctx.tileOriginY, ctx.cellGrid,
				displacers, flatDispIndices, ctx.dispStart, ctx.dispCount, *entry.wave );
			activeCtxIndices.Append( ci );
			waveEntryIndices.Append( ctx.entryIdx );
		}
		else if( ctx.hasDisturbance )
		{
			ensureCtxWaveAllocated( ci );
		}
	}

	// Wake calm wet neighbor tiles when active wave energy reaches a shared 2-sample border.
	auto wakeBorderNeighbors = [&]()
	{
		const int initialCount = activeCtxIndices.Num();
		for( int ai = 0; ai < initialCount; ++ai )
		{
			const waveTileCtx_t& ctx = nearCtxs[activeCtxIndices[ai]];
			const tileVisualEntry_t& entry = g_tileEntries[ctx.entryIdx];
			if( entry.wave == NULL )
			{
				continue;
			}
			const tileWaveState_t& w = *entry.wave;
			for( int ndy = -1; ndy <= 1; ++ndy )
			{
				const int y0 = ( ndy < 0 ) ? 2 : ( ( ndy > 0 ) ? kFluidSubDim : 2 );
				const int y1 = ( ndy < 0 ) ? 3 : ( ( ndy > 0 ) ? ( kFluidSubDim + 1 ) : ( kFluidSubDim + 1 ) );
				for( int ndx = -1; ndx <= 1; ++ndx )
				{
					if( ndx == 0 && ndy == 0 )
					{
						continue;
					}
					const int nEntryIdx = FindTileEntryIndex( entry.tileX + ndx, entry.tileY + ndy );
					if( nEntryIdx < 0 || g_tileEntries[nEntryIdx].wave != NULL )
					{
						continue;
					}
					const int nCtxIdx = entryToCtx[nEntryIdx];
					if( nCtxIdx < 0 || !nearCtxs[nCtxIdx].hasAnyOpenWet )
					{
						continue;
					}
					const int x0 = ( ndx < 0 ) ? 2 : ( ( ndx > 0 ) ? kFluidSubDim : 2 );
					const int x1 = ( ndx < 0 ) ? 3 : ( ( ndx > 0 ) ? ( kFluidSubDim + 1 ) : ( kFluidSubDim + 1 ) );
					bool borderEnergy = false;
					for( int y = y0; y <= y1 && !borderEnergy; ++y )
					{
						for( int x = x0; x <= x1; ++x )
						{
							if( idMath::Fabs( w.curr[y][x] ) > 0.004f )
							{
								borderEnergy = true;
								break;
							}
						}
					}
					if( borderEnergy )
					{
						ensureCtxWaveAllocated( nCtxIdx );
					}
				}
			}
		}
	};

	for( int sub = 0; sub < numSubsteps; ++sub )
	{
		g_waveSimClockMs += 16;
		const int subTimeMs = g_waveSimClockMs;

		// 1. Impulse Injection into wave->curr[2..65][2..65]
		for( int ai = 0; ai < activeCtxIndices.Num(); ++ai )
		{
			const waveTileCtx_t& ctx = nearCtxs[activeCtxIndices[ai]];
			if( !ctx.hasAnyOpenWet )
			{
				continue;
			}
			tileVisualEntry_t& entry = g_tileEntries[ctx.entryIdx];
			tileWaveState_t& wave = *entry.wave;

			// 1a. Moving / heaving / pose-changed displacer bow-push, plunge, and splash rings
			for( int k = 0; k < ctx.dispCount; ++k )
			{
				const int di = flatDispIndices[ctx.dispStart + k];
				const sjFluidDisplacer_t& disp = displacers[di];
				const bool isMoving = ( !disp.atRest || disp.linearVelocity.LengthSqr() > 25.0f );
				const bool poseChanged = ( dispPoseChanged[di] != 0u );
				if( !isMoving && !( poseChanged && sub == 0 ) )
				{
					continue;
				}

				const int ix0 = idMath::ClampInt( 0, kFluidSubDim - 1, idMath::Ftoi( idMath::Floor( ( disp.worldBounds[0].x - 10.0f - ctx.tileOriginX ) / kFluidSubPitchU ) ) );
				const int ix1 = idMath::ClampInt( 0, kFluidSubDim - 1, idMath::Ftoi( idMath::Floor( ( disp.worldBounds[1].x + 10.0f - ctx.tileOriginX ) / kFluidSubPitchU ) ) );
				const int iy0 = idMath::ClampInt( 0, kFluidSubDim - 1, idMath::Ftoi( idMath::Floor( ( disp.worldBounds[0].y - 10.0f - ctx.tileOriginY ) / kFluidSubPitchU ) ) );
				const int iy1 = idMath::ClampInt( 0, kFluidSubDim - 1, idMath::Ftoi( idMath::Floor( ( disp.worldBounds[1].y + 10.0f - ctx.tileOriginY ) / kFluidSubPitchU ) ) );
				if( ix1 < ix0 || iy1 < iy0 )
				{
					continue;
				}

				const float poseStepLen = ( poseChanged && sub == 0 ) ? dispDeltaOrigin[di].Length() : 0.0f;
				const float splashRingAmp = ( poseChanged && sub == 0 )
					? ( ( dispNewlyEntered[di] != 0u ) ? 0.65f : idMath::ClampFloat( 0.12f, 0.55f, poseStepLen * 0.16f ) )
					: 0.0f;

				for( int iy = iy0; iy <= iy1; ++iy )
				{
					const int ly = iy >> 2;
					const int y = iy + 2;
					const float wy = ctx.tileOriginY + ( float( iy ) + 0.5f ) * kFluidSubPitchU;
					for( int ix = ix0; ix <= ix1; ++ix )
					{
						const int x = ix + 2;
						if( wave.openMask[y][x] == 0u )
						{
							continue;
						}
						const sjFluidVisualCell_t* c = ctx.cellGrid[ly][ix >> 2];
						if( c == NULL )
						{
							continue;
						}
						const float surfZ = FV_GetCellSurfaceZ( *c );
						if( disp.worldBounds[0].z >= surfZ + 2.0f || disp.worldBounds[1].z <= c->floorZ )
						{
							continue;
						}
						const float surfacePierce = FV_FluidSmoothStep( surfZ - 16.0f, surfZ - 1.0f, disp.worldBounds[1].z );
						if( surfacePierce <= 1.0e-3f )
						{
							continue;
						}
						const float wx = ctx.tileOriginX + ( float( ix ) + 0.5f ) * kFluidSubPitchU;
						idVec2 outWorld( 1.0f, 0.0f );
						const float dObb = FV_EvalDisplacerHullSdf( disp, wx, wy, surfZ, outWorld );
						if( dObb < -2.0f || dObb > 8.0f )
						{
							continue;
						}

						const float ringEnv = FV_FluidSmoothStep( -2.0f, 1.0f, dObb ) * ( 1.0f - FV_FluidSmoothStep( 2.0f, 8.0f, dObb ) );
						if( ringEnv <= 1.0e-4f )
						{
							continue;
						}

						float imp = 0.0f;
						if( isMoving )
						{
							const float pushDot = outWorld.x * disp.linearVelocity.x + outWorld.y * disp.linearVelocity.y;
							imp += idMath::ClampFloat( -0.22f, 0.22f, pushDot * 0.0022f );
							imp += idMath::ClampFloat( -0.25f, 0.32f, -disp.linearVelocity.z * 0.0028f );
						}
						if( splashRingAmp > 0.0f )
						{
							const float stepPush = outWorld.x * dispDeltaOrigin[di].x + outWorld.y * dispDeltaOrigin[di].y;
							imp += idMath::ClampFloat( -0.14f, 0.14f, stepPush * 0.04f ) + Min( 0.22f, splashRingAmp * 0.35f );
						}
						wave.curr[y][x] = idMath::ClampFloat( -0.85f, 0.85f, wave.curr[y][x] + imp * ringEnv * surfacePierce );
					}
				}
			}

			// 1b. Active ballistic streams impacting within 24u vertically of a wet cell surface
			for( int si = 0; si < streams.Num(); ++si )
			{
				const sjFluidVisualStream_t& st = streams[si];
				if( st.currentPos.x < ctx.tileOriginX - 16.0f || st.currentPos.x > ctx.tileOriginX + 272.0f ||
					st.currentPos.y < ctx.tileOriginY - 16.0f || st.currentPos.y > ctx.tileOriginY + 272.0f )
				{
					continue;
				}
				const int ix0 = idMath::ClampInt( 0, kFluidSubDim - 1, idMath::Ftoi( idMath::Floor( ( st.currentPos.x - 14.0f - ctx.tileOriginX ) / kFluidSubPitchU ) ) );
				const int ix1 = idMath::ClampInt( 0, kFluidSubDim - 1, idMath::Ftoi( idMath::Floor( ( st.currentPos.x + 14.0f - ctx.tileOriginX ) / kFluidSubPitchU ) ) );
				const int iy0 = idMath::ClampInt( 0, kFluidSubDim - 1, idMath::Ftoi( idMath::Floor( ( st.currentPos.y - 14.0f - ctx.tileOriginY ) / kFluidSubPitchU ) ) );
				const int iy1 = idMath::ClampInt( 0, kFluidSubDim - 1, idMath::Ftoi( idMath::Floor( ( st.currentPos.y + 14.0f - ctx.tileOriginY ) / kFluidSubPitchU ) ) );
				if( ix1 < ix0 || iy1 < iy0 )
				{
					continue;
				}

				const float volU3 = Max( 1.0f, float( st.volumeQ ) / float( SJ_FLUID_Q_PER_U3 ) );
				const float volBoost = idMath::ClampFloat( 0.55f, 1.35f, idMath::Pow( volU3, 1.0f / 3.0f ) * 0.12f );
				const float tMs = float( subTimeMs );
				const float ph = float( si ) * 2.399963f; // golden angle
				const float osc = 0.55f * idMath::Sin( tMs * 0.0137f + ph )
								+ 0.30f * idMath::Sin( tMs * 0.0223f + ph * 1.618f + 0.7f )
								+ 0.15f * idMath::Sin( tMs * 0.0359f + ph * 2.414f + 1.9f );
				const float amp = 0.065f * volBoost * osc;

				for( int iy = iy0; iy <= iy1; ++iy )
				{
					const int ly = iy >> 2;
					const int y = iy + 2;
					const float wy = ctx.tileOriginY + ( float( iy ) + 0.5f ) * kFluidSubPitchU;
					const float dy = wy - st.currentPos.y;
					for( int ix = ix0; ix <= ix1; ++ix )
					{
						const int x = ix + 2;
						if( wave.openMask[y][x] == 0u )
						{
							continue;
						}
						const sjFluidVisualCell_t* c = ctx.cellGrid[ly][ix >> 2];
						if( c == NULL )
						{
							continue;
						}
						const float surfZ = FV_GetCellSurfaceZ( *c );
						if( idMath::Fabs( st.currentPos.z - surfZ ) > 24.0f )
						{
							continue;
						}
						const float wx = ctx.tileOriginX + ( float( ix ) + 0.5f ) * kFluidSubPitchU;
						const float dx = wx - st.currentPos.x;
						const float r2 = dx * dx + dy * dy;
						if( r2 >= 14.0f * 14.0f )
						{
							continue;
						}
						const float r = idMath::Sqrt( r2 );
						const float radial = expf( -r2 / 36.0f ) * cosf( r * ( idMath::PI / 8.0f ) );
						wave.curr[y][x] = idMath::ClampFloat( -0.85f, 0.85f, wave.curr[y][x] + amp * radial );
					}
				}
			}

			// 1c. Fast horizontal cell currents (dam breach / sluice flood chop)
			if( ctx.hasFastFlow )
			{
				const float tSec = float( subTimeMs ) * 0.001f;
				const sjFluidVisualTile_t& tile = tiles[ctx.tileIdx];
				for( int ci = 0; ci < tile.cells.Num(); ++ci )
				{
					const sjFluidVisualCell_t& c = tile.cells[ci];
					if( c.topElement == SJ_ELEM_NONE || c.liquidDepth <= 0.25f || FV_IsCellCeilingPinned( c ) )
					{
						continue;
					}
					const float velSq = c.flowVelXY.LengthSqr();
					if( velSq <= ( 30.0f * 30.0f ) )
					{
						continue;
					}
					const float speed = idMath::Sqrt( velSq );
					const float chopAmp = idMath::ClampFloat( 0.0f, 0.028f, ( speed - 30.0f ) * 0.00032f );
					const int baseIx = c.localX * kFluidSubDiv;
					const int baseIy = c.localY * kFluidSubDiv;
					for( int sy = 0; sy < kFluidSubDiv; ++sy )
					{
						const int iy = baseIy + sy;
						const int y = iy + 2;
						const float wy = ctx.tileOriginY + ( float( iy ) + 0.5f ) * kFluidSubPitchU;
						const float advY = wy - c.flowVelXY.y * tSec * 0.35f;
						for( int sx = 0; sx < kFluidSubDiv; ++sx )
						{
							const int ix = baseIx + sx;
							const int x = ix + 2;
							if( wave.openMask[y][x] == 0u )
							{
								continue;
							}
							const float wx = ctx.tileOriginX + ( float( ix ) + 0.5f ) * kFluidSubPitchU;
							const float advX = wx - c.flowVelXY.x * tSec * 0.35f;
							const float phaseMod = 0.6f * idMath::Sin( wx * 0.037f - wy * 0.043f );
							const float phaseMod2 = 0.45f * idMath::Cos( wx * 0.029f + wy * 0.051f );
							const float p0 = ( advX * 0.9455f + advY * 0.3256f ) * 0.143f + tSec * 4.3f + phaseMod;
							const float p1 = ( advX * -0.6561f + advY * 0.7547f ) * 0.211f - tSec * 5.9f - phaseMod + phaseMod2;
							const float p2 = ( advX * -0.3907f - advY * 0.9205f ) * 0.293f + tSec * 7.1f + phaseMod2;
							const float chop = 0.45f * idMath::Sin( p0 )
											 + 0.33f * idMath::Sin( p1 )
											 + 0.22f * idMath::Sin( p2 );
							wave.curr[y][x] = idMath::ClampFloat( -0.85f, 0.85f, wave.curr[y][x] + chopAmp * chop );
						}
					}
				}
			}
		}

		// 2. Wake calm neighbors touching newly disturbed borders and exchange 2-sample cross-tile halos
		wakeBorderNeighbors();
		ExchangeTileWaveHalos( waveEntryIndices, false );

		// 3. CFL-stable 2D damped wave PDE step with zero-flux Neumann reflection
		idList<float> tileMaxEnergy;
		tileMaxEnergy.SetNum( activeCtxIndices.Num() );
		for( int ai = 0; ai < activeCtxIndices.Num(); ++ai )
		{
			const waveTileCtx_t& ctx = nearCtxs[activeCtxIndices[ai]];
			tileWaveState_t& wave = *g_tileEntries[ctx.entryIdx].wave;
			float maxAbs = 0.0f;
			for( int iy = 0; iy < kFluidSubDim; ++iy )
			{
				const int y = iy + 2;
				for( int ix = 0; ix < kFluidSubDim; ++ix )
				{
					const int x = ix + 2;
					if( wave.openMask[y][x] == 0u )
					{
						wave.next[y][x] = 0.0f;
						continue;
					}
					const float c = wave.curr[y][x];
					const float p = wave.prev[y][x];
					const float L = ( wave.openMask[y][x - 1] != 0u ) ? wave.curr[y][x - 1] : c;
					const float R = ( wave.openMask[y][x + 1] != 0u ) ? wave.curr[y][x + 1] : c;
					const float D = ( wave.openMask[y - 1][x] != 0u ) ? wave.curr[y - 1][x] : c;
					const float U = ( wave.openMask[y + 1][x] != 0u ) ? wave.curr[y + 1][x] : c;
					const float lap = ( L + R + D + U ) - 4.0f * c;
					float n = ( 2.0f * c - p + 0.14f * lap ) * 0.925f;
					n = idMath::ClampFloat( -0.85f, 0.85f, n );
					wave.next[y][x] = n;
					const float e = Max( idMath::Fabs( n ), idMath::Fabs( c ) );
					if( e > maxAbs )
					{
						maxAbs = e;
					}
				}
			}
			tileMaxEnergy[ai] = maxAbs;
		}

		// 4. Commit buffers and settle calm tiles back to zero
		for( int ai = 0; ai < activeCtxIndices.Num(); ++ai )
		{
			const waveTileCtx_t& ctx = nearCtxs[activeCtxIndices[ai]];
			tileVisualEntry_t& entry = g_tileEntries[ctx.entryIdx];
			tileWaveState_t& wave = *entry.wave;
			wave.lastStepMs = subTimeMs;

			if( tileMaxEnergy[ai] < 0.008f )
			{
				const bool wasActive = wave.active;
				// Zero interior [2..65][2..65] only; leave [0..1]/[66..67] halo intact until the final
				// ExchangeTileWaveHalos pass so neighbor transitions to 0 still flag haloChanged/waveDirty.
				for( int iy = 0; iy < kFluidSubDim; ++iy )
				{
					const int y = iy + 2;
					for( int ix = 0; ix < kFluidSubDim; ++ix )
					{
						const int x = ix + 2;
						wave.curr[y][x] = 0.0f;
						wave.prev[y][x] = 0.0f;
						wave.next[y][x] = 0.0f;
					}
				}
				wave.active = false;
				if( wasActive )
				{
					entry.waveDirty = true;
				}
			}
			else
			{
				for( int iy = 0; iy < kFluidSubDim; ++iy )
				{
					const int y = iy + 2;
					for( int ix = 0; ix < kFluidSubDim; ++ix )
					{
						const int x = ix + 2;
						wave.prev[y][x] = wave.curr[y][x];
						wave.curr[y][x] = wave.next[y][x];
					}
				}
				wave.active = true;
				entry.waveDirty = true;
			}
		}
	}

	// Final post-step neighbor wake & 2-sample cross-tile halo sync so BuildTileRenderModel reads bit-identical borders.
	wakeBorderNeighbors();
	ExchangeTileWaveHalos( waveEntryIndices, true );

	g_anyTileWaveActive = false;
	for( int i = 0; i < g_tileEntries.Num(); ++i )
	{
		if( g_tileEntries[i].wave != NULL && g_tileEntries[i].wave->active )
		{
			g_anyTileWaveActive = true;
			break;
		}
	}
	savePrevDisplacerPoses();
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

	const bool fineLodViewShifted =
		( g_lastFineLodViewOrigin.x > 1.0e20f ) ||
		( Square( viewOrigin.x - g_lastFineLodViewOrigin.x ) + Square( viewOrigin.y - g_lastFineLodViewOrigin.y ) > Square( 64.0f ) );
	const idVec3 nearQueryOrigin = fineLodViewShifted ? viewOrigin : g_lastFineLodViewOrigin;

	idList<sjFluidDisplacer_t> displacers;
	SJ_FluidExportDisplacers( displacers );

	idList<uint64_t> dispPoseHashes;
	dispPoseHashes.SetNum( displacers.Num() );
	uint64_t curGlobalNearDisplacerHash = 0ull;
	bool anyNearDisplacer = false;
	bool hasMovingNearDisplacer = false;
	const float nearDispRadius = kFluidWaveSimDistU + 256.0f;
	for( int di = 0; di < displacers.Num(); ++di )
	{
		const sjFluidDisplacer_t& d = displacers[di];
		const uint64_t ph = HashSingleDisplacerPose( d );
		dispPoseHashes[di] = ph;
		if( d.worldBounds[1].x + 24.0f >= nearQueryOrigin.x - nearDispRadius &&
			d.worldBounds[0].x - 24.0f <= nearQueryOrigin.x + nearDispRadius &&
			d.worldBounds[1].y + 24.0f >= nearQueryOrigin.y - nearDispRadius &&
			d.worldBounds[0].y - 24.0f <= nearQueryOrigin.y + nearDispRadius )
		{
			if( !anyNearDisplacer )
			{
				curGlobalNearDisplacerHash = 14695981039346656037ull;
				anyNearDisplacer = true;
			}
			curGlobalNearDisplacerHash = FV_HashMixU64( curGlobalNearDisplacerHash, ph );
			if( d.linearVelocity.LengthSqr() > 25.0f )
			{
				hasMovingNearDisplacer = true;
			}
		}
	}
	if( anyNearDisplacer && curGlobalNearDisplacerHash == 0ull )
	{
		curGlobalNearDisplacerHash = 1ull;
	}

	sjFluidStats_t fluidStats;
	SJ_FluidGetStats( fluidStats );
	const bool hasNearActiveStreams = ( fluidStats.activeStreams > 0 ) || FV_HasActiveStreamHandle();

	if( curStamp == g_lastVisualChangeStamp &&
		g_lastVisualChangeStamp != 0u &&
		!g_hasDeferredTileRebuilds &&
		!g_anyTileWaveActive &&
		curGlobalNearDisplacerHash == g_lastGlobalDisplacerHash &&
		!hasNearActiveStreams &&
		!fineLodViewShifted &&
		!hasMovingNearDisplacer )
	{
		FV_UpdateUnderwaterMediaVolume( viewOrigin, timeMs );
		FV_PulseActiveLavaGlowLights( timeMs );
		FV_UpdateEntityCoats( timeMs );
		return;
	}

	if( fineLodViewShifted )
	{
		g_lastFineLodViewOrigin = viewOrigin;
		++g_fineLodEpoch;
		if( g_fineLodEpoch == 0u )
		{
			g_fineLodEpoch = 1u;
		}
	}
	const idVec3 lodViewOrigin = g_lastFineLodViewOrigin;

	idList<sjFluidVisualTile_t> tiles;
	idList<sjFluidVisualStream_t> streams;
	SJ_FluidExportVisualState( tiles, streams );

	if( tiles.Num() == 0 && streams.Num() == 0 && !FV_HasEntityCoats() )
	{
		if( g_tileEntries.Num() > 0 || FV_HasAnyActiveFxState() )
		{
			SJ_FluidClearVisuals();
		}
		g_lastVisualChangeStamp = curStamp;
		g_lastGlobalDisplacerHash = curGlobalNearDisplacerHash;
		g_anyTileWaveActive = false;
		g_hasDeferredTileRebuilds = false;
		return;
	}

	idHashIndex exportedTileHash;
	for( int t = 0; t < tiles.Num(); ++t )
	{
		exportedTileHash.Add( FV_TileHashKey( tiles[t].tileX, tiles[t].tileY ), t );
	}

	for( int i = 0; i < g_tileEntries.Num(); ++i )
	{
		g_tileEntries[i].seen = false;
	}

	for( int t = 0; t < tiles.Num(); ++t )
	{
		const sjFluidVisualTile_t& tile = tiles[t];
		int foundIdx = FindTileEntryIndex( tile.tileX, tile.tileY );
		if( foundIdx < 0 )
		{
			tileVisualEntry_t fresh;
			fresh.tileX = tile.tileX;
			fresh.tileY = tile.tileY;
			fresh.seen = true;
			foundIdx = g_tileEntries.Append( fresh );
			g_tileEntryHash.Add( FV_TileHashKey( tile.tileX, tile.tileY ), foundIdx );
		}
		g_tileEntries[foundIdx].seen = true;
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
			g_tileEntryHash.Add( FV_TileHashKey( g_tileEntries[i].tileX, g_tileEntries[i].tileY ), i );
		}
	}

	idList<int> tileToEntryIdx;
	tileToEntryIdx.SetNum( tiles.Num() );
	for( int t = 0; t < tiles.Num(); ++t )
	{
		tileToEntryIdx[t] = FindTileEntryIndex( tiles[t].tileX, tiles[t].tileY );
	}

	// Step 60 Hz 2D damped wave solver with 2-sample cross-tile halo exchange before rebuilding dirty tile meshes.
	StepFluidTileWaves( tiles, tileToEntryIdx, streams, displacers, dispPoseHashes, lodViewOrigin, timeMs );

	struct dirtyTileJob_t
	{
		int			tileIdx;
		int			entryIdx;
		float		distSq;
		uint64_t	displacerHash;
	};
	idList<dirtyTileJob_t> dirtyJobs;

	for( int t = 0; t < tiles.Num(); ++t )
	{
		const int entryIdx = tileToEntryIdx[t];
		if( entryIdx < 0 )
		{
			continue;
		}
		const sjFluidVisualTile_t& tile = tiles[t];
		tileVisualEntry_t& entry = g_tileEntries[entryIdx];

		const float closestDistSq = FV_TileClosestDistSqXY( tile.tileX, tile.tileY, lodViewOrigin );
		const bool wantFineSubdiv = ( closestDistSq <= Square( kFluidFineSubdivDistU ) ) && !TileHaloHasMultiSpan( tiles, exportedTileHash, tile );
		const uint64_t tileDispHash = wantFineSubdiv ? ComputeTileDisplacerHash( tile.tileX, tile.tileY, displacers, dispPoseHashes ) : 0ull;

		if( !wantFineSubdiv && entry.waveDirty )
		{
			entry.waveDirty = false;
		}

		bool lodTaperDirty = false;
		if( wantFineSubdiv && entry.builtLodEpoch != g_fineLodEpoch )
		{
			const float furthestDistSq = FV_TileFurthestDistSqXY( tile.tileX, tile.tileY, lodViewOrigin );
			const bool hasFineDetail = ( tileDispHash != 0ull ) || ( entry.wave != NULL && entry.wave->active );
			if( furthestDistSq > Square( 832.0f ) && hasFineDetail )
			{
				lodTaperDirty = true;
			}
		}

		const bool needRebuild =
			!entry.hasBuiltOnce ||
			entry.builtStamp != tile.visualStamp ||
			entry.builtFineSubdiv != wantFineSubdiv ||
			( wantFineSubdiv && entry.waveDirty ) ||
			( wantFineSubdiv && entry.builtDisplacerHash != tileDispHash ) ||
			lodTaperDirty;

		if( needRebuild )
		{
			const float tileCx = ( float( tile.tileX ) + 0.5f ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
			const float tileCy = ( float( tile.tileY ) + 0.5f ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
			const float dx = tileCx - viewOrigin.x;
			const float dy = tileCy - viewOrigin.y;
			dirtyJobs.Append( { t, entryIdx, dx * dx + dy * dy, tileDispHash } );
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
		FV_BuildTileRenderModel(
			tiles, exportedTileHash, tiles[job.tileIdx], g_tileEntries[job.entryIdx],
			displacers, lodViewOrigin, job.displacerHash, g_fineLodEpoch, timeMs );
	}

	const bool hasGasCells = ( fluidStats.gasCells > 0 );
	const bool hasFireOrSteamCells = ( fluidStats.burningCells > 0 || fluidStats.gasCells > 0 );

	FV_UpdateStreamVisuals( streams );
	FV_UpdateMediaVolumes( tiles, viewOrigin, timeMs, hasGasCells );
	FV_UpdateFireAndHeatHaze( tiles, viewOrigin, timeMs, hasFireOrSteamCells );
	FV_UpdateLavaGlowLights( tiles, viewOrigin, timeMs );
	FV_UpdateLavaTileShaderParms( timeMs );
	FV_UpdateEntityCoats( timeMs );
	g_hasDeferredTileRebuilds = ( deferredRebuilds > 0 );
	if( !g_hasDeferredTileRebuilds )
	{
		g_lastVisualChangeStamp = curStamp;
		g_lastGlobalDisplacerHash = curGlobalNearDisplacerHash;
	}
}

void SJ_FluidClearVisuals()
{
	for( int i = 0; i < g_tileEntries.Num(); ++i )
	{
		FreeTileEntry( g_tileEntries[i] );
	}
	g_tileEntries.Clear();
	g_tileEntryHash.Free();
	g_lastVisualChangeStamp = 0u;
	g_lastGlobalDisplacerHash = 0ull;
	g_lastFineLodViewOrigin.Set( 1.0e30f, 1.0e30f, 1.0e30f );
	g_fineLodEpoch = 1u;
	g_anyTileWaveActive = false;
	g_hasDeferredTileRebuilds = false;
	g_waveSimClockMs = -1;
	g_prevDisplacerPoses.Clear();
	g_prevDisplacerPosesInit = false;
	g_fluidMaterialsInit = false;
	memset( g_fvFluidMaterials, 0, sizeof( g_fvFluidMaterials ) );

	FV_ClearFxVisuals();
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
