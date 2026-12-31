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
constexpr int	kMaxFluidLavaLights		= 12;
constexpr int	kMaxEntityCoats			= 256;
constexpr int	kMaxSplatHistory		= 32;
constexpr float	kFluidMacroTileU		= 128.0f;	// 8 * SJ_FLUID_CELL_SIZE (1.0 UV = 128u world scale)
constexpr float	kFluidCellUvStep		= 0.125f;	// 1 / 8 per 16u cell
constexpr int	kFluidSubDiv			= 4;		// 4x4 sub-cells per 16u cell -> 4u fine height-field pitch
constexpr int	kFluidSubDim			= SJ_FLUID_TILE_DIM * kFluidSubDiv; // 64 sub-cells per 256u tile
constexpr float	kFluidSubPitchU			= SJ_FLUID_CELL_SIZE / float( kFluidSubDiv ); // 4.0f
constexpr float	kFluidSubUvStep			= kFluidCellUvStep / float( kFluidSubDiv );   // 0.03125f
constexpr float	kFluidFineSubdivDistU	= 1024.0f;	// 4u 3D displaced height-field within 1024u of camera
constexpr float	kFluidWaveSimDistU		= 1280.0f;	// 60 Hz 2D damped wave solver radius

struct tileWaveState_t
{
	float		curr[kFluidSubDim + 4][kFluidSubDim + 4]{};	// [2..65] interior, [0..1] & [66..67] 2-sample cross-tile halo
	float		prev[kFluidSubDim + 4][kFluidSubDim + 4]{};
	float		next[kFluidSubDim + 4][kFluidSubDim + 4]{};
	uint8_t		openMask[kFluidSubDim + 4][kFluidSubDim + 4]{};
	bool		active			= false;
	int			lastStepMs		= 0;
};

struct tileVisualEntry_t
{
	int				tileX				= 0;
	int				tileY				= 0;
	idRenderModel*	model				= NULL;
	renderEntity_t	re					= {};
	qhandle_t		defHandle			= -1;
	uint32_t		builtStamp			= 0u;
	uint64_t		builtDisplacerHash	= 0ull;
	uint32_t		builtLodEpoch		= 0u;
	tileWaveState_t* wave				= NULL;
	bool			seen				= false;
	bool			hasBuiltOnce		= false;
	bool			hasLava				= false;
	bool			builtFineSubdiv		= false;
	bool			waveDirty			= false;
};

struct prevDisplacerPose_t
{
	uint64_t		id			= 0ull;
	uint64_t		poseHash	= 0ull;
	idVec3			origin		= vec3_origin;
};

struct tileFineScratch_t
{
	float			subZ[kFluidSubDim + 3][kFluidSubDim + 3];
	uint8_t			subValid[kFluidSubDim + 3][kFluidSubDim + 3];
	idVec3			subNorm[kFluidSubDim + 1][kFluidSubDim + 1];
	int				sharedSubVert[kFluidSubDim + 1][kFluidSubDim + 1];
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

struct lavaGlowLightDesc_t
{
	idVec3			origin		= vec3_origin;
	float			radius		= 220.0f;
	float			intensity	= 1.0f;
	float			phase		= 0.0f;
};

const idMaterial*				g_fluidMaterials[SJ_NUM_LIQUID_ELEMS] = {};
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
tileFineScratch_t				g_fineScratch;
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

const idMaterial*				g_fireLightShader = NULL;
qhandle_t						g_fireLightHandles[kMaxFluidFireLights];
bool							g_fireLightHandlesInit = false;
int								g_activeFireLightCount = 0;

qhandle_t						g_lavaLightHandles[kMaxFluidLavaLights];
lavaGlowLightDesc_t				g_lavaLightDescs[kMaxFluidLavaLights];
bool							g_lavaLightHandlesInit = false;
int								g_activeLavaLightCount = 0;
qhandle_t						g_underwaterLavaLightHandle = -1;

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
	if( !g_lavaLightHandlesInit )
	{
		for( int i = 0; i < kMaxFluidLavaLights; ++i )
		{
			g_lavaLightHandles[i] = -1;
		}
		g_lavaLightHandlesInit = true;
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

const idMaterial* GetFireLightShader()
{
	if( g_fireLightShader == NULL && declManager != NULL )
	{
		g_fireLightShader = declManager->FindMaterial( "lights/defaultPointLight", false );
	}
	return g_fireLightShader;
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
			if( g_fluidMaterials[i] == NULL || ( g_fluidMaterials[i]->IsImplicit() && g_fluidMaterials[i]->GetState() == DS_DEFAULTED ) )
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

ID_INLINE int TileHashKey( int tx, int ty )
{
	const uint32_t h = ( static_cast<uint32_t>( tx ) * 73856093u ) ^ ( static_cast<uint32_t>( ty ) * 19349663u );
	return static_cast<int>( h & 0x7FFFFFFFu );
}

int FindTileEntryIndex( int tx, int ty )
{
	const int key = TileHashKey( tx, ty );
	for( int idx = g_tileEntryHash.First( key ); idx >= 0; idx = g_tileEntryHash.Next( idx ) )
	{
		if( g_tileEntries[idx].tileX == tx && g_tileEntries[idx].tileY == ty )
		{
			return idx;
		}
	}
	return -1;
}

ID_INLINE float FluidSmoothStep( float edge0, float edge1, float x )
{
	if( edge1 <= edge0 )
	{
		return ( x >= edge1 ) ? 1.0f : 0.0f;
	}
	const float t = idMath::ClampFloat( 0.0f, 1.0f, ( x - edge0 ) / ( edge1 - edge0 ) );
	return t * t * ( 3.0f - 2.0f * t );
}

ID_INLINE float TileClosestDistSqXY( int tileX, int tileY, const idVec3& p )
{
	const float tileSpan = float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
	const float x0 = float( tileX ) * tileSpan;
	const float y0 = float( tileY ) * tileSpan;
	const float cx = idMath::ClampFloat( x0, x0 + tileSpan, p.x );
	const float cy = idMath::ClampFloat( y0, y0 + tileSpan, p.y );
	const float dx = cx - p.x;
	const float dy = cy - p.y;
	return dx * dx + dy * dy;
}

ID_INLINE float TileFurthestDistSqXY( int tileX, int tileY, const idVec3& p )
{
	const float tileSpan = float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
	const float x0 = float( tileX ) * tileSpan;
	const float y0 = float( tileY ) * tileSpan;
	const float dx = Max( idMath::Fabs( p.x - x0 ), idMath::Fabs( p.x - ( x0 + tileSpan ) ) );
	const float dy = Max( idMath::Fabs( p.y - y0 ), idMath::Fabs( p.y - ( y0 + tileSpan ) ) );
	return dx * dx + dy * dy;
}

ID_INLINE uint64_t HashMixU64( uint64_t h, uint64_t v )
{
	h ^= v;
	h *= 1099511628211ull;
	return h;
}

uint64_t HashSingleDisplacerPose( const sjFluidDisplacer_t& d )
{
	uint64_t h = 14695981039346656037ull;
	h = HashMixU64( h, d.id );
	h = HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.origin.x * 4.0f + 0.5f ) ) ) ) );
	h = HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.origin.y * 4.0f + 0.5f ) ) ) ) );
	h = HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.origin.z * 4.0f + 0.5f ) ) ) ) );
	for( int r = 0; r < 3; ++r )
	{
		for( int c = 0; c < 3; ++c )
		{
			const int q = idMath::Ftoi( idMath::Floor( d.axis[r][c] * 256.0f + 0.5f ) );
			h = HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( q ) ) );
		}
	}
	h = HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.halfExtents.x * 4.0f + 0.5f ) ) ) ) );
	h = HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.halfExtents.y * 4.0f + 0.5f ) ) ) ) );
	h = HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.halfExtents.z * 4.0f + 0.5f ) ) ) ) );
	if( !d.atRest )
	{
		h = HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.linearVelocity.x * 0.5f + 0.5f ) ) ) ) );
		h = HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.linearVelocity.y * 0.5f + 0.5f ) ) ) ) );
		h = HashMixU64( h, static_cast<uint64_t>( static_cast<int64_t>( idMath::Ftoi( idMath::Floor( d.linearVelocity.z * 0.5f + 0.5f ) ) ) ) );
	}
	h = HashMixU64( h, ( d.isActor ? 1ull : 0ull ) | ( d.atRest ? 2ull : 0ull ) );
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
			h = HashMixU64( h, poseHashes[i] );
		}
	}
	if( anyHit && h == 0ull )
	{
		h = 1ull;
	}
	return h;
}

// Signed 2D horizontal distance to a displacer hull at water plane z = surfZ.
// Actors use a rounded horizontal capsule/cylinder (r = 0.48 * Min(hx, hy));
// rigid bodies use a rounded 2D OBB (cornerRadius = Min(2.5, 0.25 * Min(hx, hy))).
float EvalDisplacerHullSdf(
	const sjFluidDisplacer_t& disp,
	float wx,
	float wy,
	float surfZ,
	idVec2& outWorld )
{
	const idVec3 delta( wx - disp.origin.x, wy - disp.origin.y, surfZ - disp.origin.z );

	if( disp.isActor )
	{
		const float lx = delta * disp.axis[0];
		const float ly = delta * disp.axis[1];
		const float hx = Max( 1.0f, disp.halfExtents.x );
		const float hy = Max( 1.0f, disp.halfExtents.y );
		const float r = Max( 2.0f, 0.48f * Min( hx, hy ) );
		const float capX = Max( 0.0f, 0.48f * hx - r );
		const float capY = Max( 0.0f, 0.48f * hy - r );
		const float cx = idMath::ClampFloat( -capX, capX, lx );
		const float cy = idMath::ClampFloat( -capY, capY, ly );
		const float rx = lx - cx;
		const float ry = ly - cy;
		const float dist = idMath::Sqrt( rx * rx + ry * ry );

		idVec2 outLocal( 1.0f, 0.0f );
		if( dist > 1.0e-4f )
		{
			outLocal.Set( rx / dist, ry / dist );
		}
		else if( idMath::Fabs( lx ) > 1.0e-4f || idMath::Fabs( ly ) > 1.0e-4f )
		{
			outLocal.Set( lx, ly );
			outLocal.Normalize();
		}
		const idVec3 out3 = disp.axis[0] * outLocal.x + disp.axis[1] * outLocal.y;
		outWorld.Set( out3.x, out3.y );
		if( outWorld.Normalize() <= 1.0e-4f )
		{
			outWorld.Set( 1.0f, 0.0f );
		}
		return dist - r;
	}

	// Pick the two most horizontal local axes (normally axis[0] and axis[1] for upright/tilted bodies;
	// handles crates rolled 90 deg onto their side cleanly without degenerate projection).
	const float az0 = idMath::Fabs( disp.axis[0].z );
	const float az1 = idMath::Fabs( disp.axis[1].z );
	const float az2 = idMath::Fabs( disp.axis[2].z );
	int ax0 = 0;
	int ax1 = 1;
	if( az0 > az2 && az0 >= az1 )
	{
		ax0 = 1;
		ax1 = 2;
	}
	else if( az1 > az2 && az1 > az0 )
	{
		ax0 = 0;
		ax1 = 2;
	}

	const float lx = delta * disp.axis[ax0];
	const float ly = delta * disp.axis[ax1];
	const float hx = Max( 1.0f, disp.halfExtents[ax0] );
	const float hy = Max( 1.0f, disp.halfExtents[ax1] );
	const float cr = Min( 2.5f, 0.25f * Min( hx, hy ) );
	const float ix = Max( 0.0f, hx - cr );
	const float iy = Max( 0.0f, hy - cr );

	const float qx = idMath::Fabs( lx ) - ix;
	const float qy = idMath::Fabs( ly ) - iy;
	const float ox = Max( qx, 0.0f );
	const float oy = Max( qy, 0.0f );
	const float outDist = idMath::Sqrt( ox * ox + oy * oy );
	const float inDist = Min( Max( qx, qy ), 0.0f );
	const float dObb = outDist + inDist - cr;

	float gx = 0.0f;
	float gy = 0.0f;
	if( outDist > 1.0e-4f )
	{
		gx = ( lx >= 0.0f ? 1.0f : -1.0f ) * ( ox / outDist );
		gy = ( ly >= 0.0f ? 1.0f : -1.0f ) * ( oy / outDist );
	}
	else if( qx > qy )
	{
		gx = ( lx >= 0.0f ? 1.0f : -1.0f );
	}
	else
	{
		gy = ( ly >= 0.0f ? 1.0f : -1.0f );
	}

	const idVec3 out3 = disp.axis[ax0] * gx + disp.axis[ax1] * gy;
	outWorld.Set( out3.x, out3.y );
	if( outWorld.Normalize() <= 1.0e-4f )
	{
		outWorld.Set( 1.0f, 0.0f );
	}
	return dObb;
}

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

		const float surfacePierce = FluidSmoothStep( hBase - 16.0f, hBase - 1.0f, disp.worldBounds[1].z );
		const float bottomContact = FluidSmoothStep( -1.5f, 0.5f, hBase - disp.worldBounds[0].z );
		const float verticalWeight = surfacePierce * bottomContact;
		if( verticalWeight <= 1.0e-4f )
		{
			continue;
		}

		idVec2 outWorld( 1.0f, 0.0f );
		const float dObb = EvalDisplacerHullSdf( disp, wx, wy, hBase, outWorld );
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
				const float tailFade = 1.0f - FluidSmoothStep( 14.0f, 18.0f, dObb );
				totalH += restAmp * expf( -dObb / 5.5f ) * cosf( Min( dObb, 16.0f ) * ( idMath::PI / 13.0f ) ) * tailFade;
			}
			else
			{
				totalH += restAmp * FluidSmoothStep( -6.0f, 0.0f, dObb );
			}
		}

		// Dynamic bow-wave / wake trough and radial plunge crest when moving
		if( !disp.atRest )
		{
			const float dynEnv = ( dObb >= 0.0f )
				? ( expf( -dObb / 7.5f ) * ( 1.0f - FluidSmoothStep( 16.0f, 22.0f, dObb ) ) )
				: FluidSmoothStep( -6.0f, 0.0f, dObb );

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

ID_INLINE bool IsCellCeilingPinned( const sjFluidVisualCell_t& c )
{
	return ( c.ceilingZ > c.floorZ && c.currSurfaceZ >= c.ceilingZ - 0.05f );
}

ID_INLINE float GetCellCeilingCapZ( const sjFluidVisualCell_t& c )
{
	if( c.ceilingZ > c.floorZ )
	{
		return ( ( c.ceilingZ - c.floorZ ) > 0.5f ) ? ( c.ceilingZ - 0.125f ) : c.ceilingZ;
	}
	return 1.0e30f;
}

ID_INLINE float GetCellSurfaceZ( const sjFluidVisualCell_t& c )
{
	return ( c.ceilingZ > c.floorZ ) ? Min( c.currSurfaceZ, GetCellCeilingCapZ( c ) ) : c.currSurfaceZ;
}

ID_INLINE bool CellHasLavaBody( const sjFluidVisualCell_t& c )
{
	return ( c.topElement == SJ_ELEM_LAVA && c.liquidDepth > 0.05f ) ||
		( c.hasLavaLayer && ( c.lavaTopZ - c.lavaBottomZ ) > 0.05f );
}

ID_INLINE float GetCellLavaBottomZ( const sjFluidVisualCell_t& c )
{
	return c.hasLavaLayer ? c.lavaBottomZ : c.floorZ;
}

ID_INLINE bool IsCellLavaCeilingPinned( const sjFluidVisualCell_t& c )
{
	if( c.topElement == SJ_ELEM_LAVA )
	{
		return IsCellCeilingPinned( c );
	}
	return ( c.ceilingZ > GetCellLavaBottomZ( c ) && c.lavaTopZ >= c.ceilingZ - 0.05f );
}

ID_INLINE float GetCellLavaTopZ( const sjFluidVisualCell_t& c )
{
	if( c.topElement == SJ_ELEM_LAVA )
	{
		return GetCellSurfaceZ( c );
	}
	float z = ( c.ceilingZ > c.floorZ ) ? Min( c.lavaTopZ, GetCellCeilingCapZ( c ) ) : c.lavaTopZ;
	const float surfZ = GetCellSurfaceZ( c );
	const float botZ = GetCellLavaBottomZ( c );
	if( surfZ > botZ + 0.20f )
	{
		z = Min( z, surfZ - 0.10f );
	}
	return Max( botZ, z );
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
		const float cBotZ = GetCellLavaBottomZ( *c );
		const float effCCeil = ( c->ceilingZ > cBotZ ) ? c->ceilingZ : 1.0e30f;
		if( Min( effRefCeil, effCCeil ) <= Max( refFloorZ, cBotZ ) + 0.5f )
		{
			continue;
		}
		const float dz = idMath::Fabs( GetCellLavaTopZ( *c ) - refLavaTopZ );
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
		const float dz = idMath::Fabs( GetCellSurfaceZ( *c ) - refSurfaceZ );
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
			const int offX = dx * SJ_FLUID_TILE_DIM + 2;
			const int offY = dy * SJ_FLUID_TILE_DIM + 2;
			for( int ci = 0; ci < srcTile->cells.Num(); ++ci )
			{
				const sjFluidVisualCell_t& c = srcTile->cells[ci];
				if( ( c.topElement == SJ_ELEM_NONE || c.liquidDepth <= 0.05f ) && !CellHasLavaBody( c ) )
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
			const uint8_t open = ( c != NULL && c->liquidDepth > 0.25f && !IsCellCeilingPinned( *c ) ) ? 1u : 0u;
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
				const float surfZ = GetCellSurfaceZ( *c );
				if( disp.worldBounds[0].z >= surfZ + 1.0f || disp.worldBounds[1].z <= surfZ - 6.0f )
				{
					continue;
				}
				const float wx = tileOriginX + ( float( ix ) + 0.5f ) * kFluidSubPitchU;
				idVec2 outWorld;
				const float dObb = EvalDisplacerHullSdf( disp, wx, wy, surfZ, outWorld );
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
		const float distSq = TileClosestDistSqXY( tile.tileX, tile.tileY, viewOrigin );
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
			if( c.topElement == SJ_ELEM_NONE || c.liquidDepth <= 0.25f || IsCellCeilingPinned( c ) )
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
			ctx.maxSurfZ = Max( ctx.maxSurfZ, GetCellSurfaceZ( c ) );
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
					if( c != NULL && idMath::Fabs( st.currentPos.z - GetCellSurfaceZ( *c ) ) <= 24.0f )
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
						const float surfZ = GetCellSurfaceZ( *c );
						if( disp.worldBounds[0].z >= surfZ + 2.0f || disp.worldBounds[1].z <= c->floorZ )
						{
							continue;
						}
						const float surfacePierce = FluidSmoothStep( surfZ - 16.0f, surfZ - 1.0f, disp.worldBounds[1].z );
						if( surfacePierce <= 1.0e-3f )
						{
							continue;
						}
						const float wx = ctx.tileOriginX + ( float( ix ) + 0.5f ) * kFluidSubPitchU;
						idVec2 outWorld( 1.0f, 0.0f );
						const float dObb = EvalDisplacerHullSdf( disp, wx, wy, surfZ, outWorld );
						if( dObb < -2.0f || dObb > 8.0f )
						{
							continue;
						}

						const float ringEnv = FluidSmoothStep( -2.0f, 1.0f, dObb ) * ( 1.0f - FluidSmoothStep( 2.0f, 8.0f, dObb ) );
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
						const float surfZ = GetCellSurfaceZ( *c );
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
					if( c.topElement == SJ_ELEM_NONE || c.liquidDepth <= 0.25f || IsCellCeilingPinned( c ) )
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

void BuildTileRenderModel(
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
				if( CellHasLavaBody( c ) )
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
							const float cellShoreFloor = ( nc->hasLavaLayer && nc->topElement != SJ_ELEM_LAVA ) ? GetCellLavaTopZ( *nc ) : nc->floorZ;
							maxShoreFloor = Max( maxShoreFloor, cellShoreFloor );
							const float effCeil = ( nc->ceilingZ > nc->floorZ ) ? nc->ceilingZ : 1.0e30f;
							minEffCeil = Min( minEffCeil, effCeil );
							if( !IsCellCeilingPinned( *nc ) )
							{
								maxOpenSurfZ = Max( maxOpenSurfZ, GetCellSurfaceZ( *nc ) );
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
					if( IsCellCeilingPinned( *nc ) && maxOpenSurfZ > nc->ceilingZ + 0.25f )
					{
						continue;
					}
					const float nSurfZ = GetCellSurfaceZ( *nc );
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
		const float refSurfZ = GetCellSurfaceZ( refCell );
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
					const float nSurfZ = GetCellSurfaceZ( *nc );
					if( idMath::Fabs( nSurfZ - refSurfZ ) <= 16.0f )
					{
						nbrs[numNbrs++] = nc;
						if( !IsCellCeilingPinned( *nc ) )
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
			if( IsCellCeilingPinned( *nc ) && maxOpenSurfZ > nc->ceilingZ + 0.25f )
			{
				continue;
			}
			sum += GetCellSurfaceZ( *nc );
			++count;
		}

		if( count > 0 )
		{
			outValid = true;
			float z = sum / float( count );
			if( refCell.ceilingZ > refCell.floorZ )
			{
				z = Min( z, GetCellCeilingCapZ( refCell ) );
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
				return Min( gz, GetCellCeilingCapZ( c ) );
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

	const float tileDistSq = TileClosestDistSqXY( tile.tileX, tile.tileY, lodViewOrigin );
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
						localCeilCapZ = Min( localCeilCapZ, GetCellCeilingCapZ( *nc ) );
						if( IsCellCeilingPinned( *nc ) )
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
				float detailFade = 1.0f - FluidSmoothStep( 832.0f, kFluidFineSubdivDistU, distToViewXY );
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
							detailFade *= FluidSmoothStep( 0.05f, 1.5f, floorClear );
						}
						if( localCeilCapZ < 1.0e20f )
						{
							const float ceilClear = localCeilCapZ - hBase;
							if( ceilClear < 2.0f )
							{
								detailFade *= FluidSmoothStep( 0.05f, 2.0f, ceilClear );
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
		const idMaterial* mat = g_fluidMaterials[elemInt];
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
									const float nBotZ = GetCellLavaBottomZ( *nc );
									maxFloor = Max( maxFloor, nBotZ );
									const float effCeil = ( nc->ceilingZ > nBotZ ) ? nc->ceilingZ : 1.0e30f;
									minEffCeil = Min( minEffCeil, effCeil );
									if( nc->topElement != SJ_ELEM_LAVA )
									{
										anySubmerged = true;
									}
									if( !IsCellLavaCeilingPinned( *nc ) )
									{
										maxOpenLavaTopZ = Max( maxOpenLavaTopZ, GetCellLavaTopZ( *nc ) );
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
							if( IsCellLavaCeilingPinned( *nc ) && maxOpenLavaTopZ > nc->ceilingZ + 0.25f )
							{
								continue;
							}
							const float nTopZ = GetCellLavaTopZ( *nc );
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
				const float refTopZ = GetCellLavaTopZ( refCell );
				const float refBotZ = GetCellLavaBottomZ( refCell );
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
							const float nTopZ = GetCellLavaTopZ( *nc );
							if( idMath::Fabs( nTopZ - refTopZ ) <= 16.0f )
							{
								nbrs[numNbrs++] = nc;
								if( !IsCellLavaCeilingPinned( *nc ) )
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
					if( IsCellLavaCeilingPinned( *nc ) && maxOpenTopZ > nc->ceilingZ + 0.25f )
					{
						continue;
					}
					sum += GetCellLavaTopZ( *nc );
					++count;
				}

				if( count > 0 )
				{
					outValid = true;
					float z = sum / float( count );
					if( refCell.ceilingZ > refBotZ )
					{
						z = Min( z, GetCellCeilingCapZ( refCell ) );
					}
					if( refCell.topElement != SJ_ELEM_LAVA )
					{
						const float surfZ = GetCellSurfaceZ( refCell );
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
				const float botZ = GetCellLavaBottomZ( c );
				if( !lavaHasMultiSpan && lavaCornerValid[vy + 1][vx + 1] != 0u )
				{
					float gz = lavaCornerZ[vy + 1][vx + 1];
					if( c.ceilingZ > botZ )
					{
						gz = Min( gz, GetCellCeilingCapZ( c ) );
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
								const float nBotZ = GetCellLavaBottomZ( *nc );
								localFloorZ = Max( localFloorZ, nBotZ );
								if( nc->ceilingZ > nBotZ )
								{
									localCeilCapZ = Min( localCeilCapZ, GetCellCeilingCapZ( *nc ) );
								}
								if( IsCellLavaCeilingPinned( *nc ) )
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
						float detailFade = 1.0f - FluidSmoothStep( 832.0f, kFluidFineSubdivDistU, distToViewXY );
						if( anyCeilingPinned )
						{
							detailFade = 0.0f;
						}
						else
						{
							const float floorClear = hBase - localFloorZ;
							if( floorClear < 1.5f )
							{
								detailFade *= FluidSmoothStep( 0.05f, 1.5f, floorClear );
							}
							if( localCeilCapZ < 1.0e20f )
							{
								const float ceilClear = localCeilCapZ - hBase;
								if( ceilClear < 2.0f )
								{
									detailFade *= FluidSmoothStep( 0.05f, 2.0f, ceilClear );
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
				if( !CellHasLavaBody( cell ) )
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

				const float cellLavaTopZ = GetCellLavaTopZ( cell );
				const float lavaBotZ = GetCellLavaBottomZ( cell );
				const float cellCapZ = ( cell.ceilingZ > lavaBotZ ) ? GetCellCeilingCapZ( cell ) : 1.0e30f;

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
						const bool cellPinned = IsCellLavaCeilingPinned( cell );
						const bool isSubmerged = ( cell.topElement != SJ_ELEM_LAVA );
						const float lavaDispScale = isSubmerged ? 0.20f : 0.45f;
						const float overSurfZ = GetCellSurfaceZ( cell );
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
									float detailFade = 1.0f - FluidSmoothStep( 832.0f, kFluidFineSubdivDistU, distToViewXY );
									const float floorClear = hBase - lavaBotZ;
									if( floorClear < 1.5f )
									{
										detailFade *= FluidSmoothStep( 0.05f, 1.5f, floorClear );
									}
									if( cellCapZ < 1.0e20f )
									{
										const float ceilClear = cellCapZ - hBase;
										if( ceilClear < 2.0f )
										{
											detailFade *= FluidSmoothStep( 0.05f, 2.0f, ceilClear );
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
							const float nLavaBotZ = GetCellLavaBottomZ( *nLavaCell );
							const float nCapZ = ( nLavaCell->ceilingZ > nLavaBotZ ) ? GetCellCeilingCapZ( *nLavaCell ) : 1.0e30f;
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

						const float nLavaBotZ = GetCellLavaBottomZ( *nLavaCell );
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

			const float cellSurfZ = GetCellSurfaceZ( cell );
			const float cellCapZ = GetCellCeilingCapZ( cell );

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
					const bool cellPinned = IsCellCeilingPinned( cell );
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
								float detailFade = 1.0f - FluidSmoothStep( 832.0f, kFluidFineSubdivDistU, distToViewXY );
								const float floorClear = hBase - cell.floorZ;
								if( floorClear < 1.5f )
								{
									detailFade *= FluidSmoothStep( 0.05f, 1.5f, floorClear );
								}
								if( cellCapZ < 1.0e20f )
								{
									const float ceilClear = cellCapZ - hBase;
									if( ceilClear < 2.0f )
									{
										detailFade *= FluidSmoothStep( 0.05f, 2.0f, ceilClear );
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
						const float nCapZ = GetCellCeilingCapZ( *nCell );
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

		verts.SetNum( 0 );
		indexes.SetNum( 0 );

		auto flushStreamSurface = [&]()
		{
			if( verts.Num() > 0 && indexes.Num() > 0 )
			{
				srfTriangles_t* tris = g_streamModel->AllocSurfaceTriangles( verts.Num(), indexes.Num() );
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
				g_streamModel->AddSurface( surf );
			}
			verts.SetNum( 0 );
			indexes.SetNum( 0 );
		};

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

			// Keep U/V strictly inside [0..1] at 1:1 world texel aspect (fixed 128u macro-tile segments)
			// so animated sprite-sheet stages never bleed or slide across interior joints.
			const float uHalf = idMath::ClampFloat( 0.02f, 0.48f, halfW / kFluidMacroTileU );
			const float u0 = 0.5f - uHalf;
			const float u1 = 0.5f + uHalf;
			const int numSegs = idMath::ClampInt( 1, 256, idMath::Ftoi( idMath::Ceil( len / kFluidMacroTileU ) ) );

			const idVec3 axes[2] = { side1, side2 };
			const idVec3 norms[2] = { side2, side1 };
			for( int planeIdx = 0; planeIdx < 2; ++planeIdx )
			{
				const idVec3 off = axes[planeIdx] * halfW;
				for( int s = 0; s < numSegs; ++s )
				{
					const float d0 = float( s ) * kFluidMacroTileU;
					const float d1 = Min( len, float( s + 1 ) * kFluidMacroTileU );
					if( d1 - d0 <= 0.05f )
					{
						break;
					}
					if( verts.Num() + 64 > 65535 )
					{
						flushStreamSurface();
					}
					const idVec3 sP0 = p0 + seg * d0;
					const idVec3 sP1 = p0 + seg * d1;
					const float v0 = 0.0f;
					const float v1 = idMath::ClampFloat( 0.001f, 1.0f, ( d1 - d0 ) / kFluidMacroTileU );
					const int bv = verts.Num();
					const idVec3 pts[4] =
					{
						sP0 - off,
						sP0 + off,
						sP1 + off,
						sP1 - off
					};
					const idVec2 uvs[4] =
					{
						idVec2( u0, v0 ),
						idVec2( u1, v0 ),
						idVec2( u1, v1 ),
						idVec2( u0, v1 )
					};
					for( int k = 0; k < 4; ++k )
					{
						idDrawVert& dv = verts.Alloc();
						dv.Clear();
						dv.xyz = pts[k];
						dv.SetTexCoord( uvs[k] );
						dv.SetNormal( norms[planeIdx] );
						dv.SetTangent( axes[planeIdx] );
						dv.SetBiTangent( seg );
						dv.color[0] = dv.color[1] = dv.color[2] = dv.color[3] = 255;
					}
					// planeIdx 0 (axes=side1, norms=side2): (c-a) x (b-a) == +side2 with (0,1,2),(0,2,3).
					// planeIdx 1 (axes=side2, norms=side1): (c-a) x (b-a) == +side1 with (0,2,1),(0,3,2).
					if( planeIdx == 0 )
					{
						indexes.Append( static_cast<triIndex_t>( bv + 0 ) );
						indexes.Append( static_cast<triIndex_t>( bv + 1 ) );
						indexes.Append( static_cast<triIndex_t>( bv + 2 ) );
						indexes.Append( static_cast<triIndex_t>( bv + 0 ) );
						indexes.Append( static_cast<triIndex_t>( bv + 2 ) );
						indexes.Append( static_cast<triIndex_t>( bv + 3 ) );
					}
					else
					{
						indexes.Append( static_cast<triIndex_t>( bv + 0 ) );
						indexes.Append( static_cast<triIndex_t>( bv + 2 ) );
						indexes.Append( static_cast<triIndex_t>( bv + 1 ) );
						indexes.Append( static_cast<triIndex_t>( bv + 0 ) );
						indexes.Append( static_cast<triIndex_t>( bv + 3 ) );
						indexes.Append( static_cast<triIndex_t>( bv + 2 ) );
					}
				}
			}
		}

		flushStreamSurface();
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

void UpdateUnderwaterMediaVolume( const idVec3& viewOrigin, int timeMs )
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
		if( g_underwaterLavaLightHandle >= 0 )
		{
			gameRenderWorld->FreeLightDef( g_underwaterLavaLightHandle );
			g_underwaterLavaLightHandle = -1;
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
	if( underElem == SJ_ELEM_LAVA )
	{
		m.distance = 16.0f;
		m.albedo = 0.92f;
	}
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

	if( underElem == SJ_ELEM_LAVA )
	{
		renderLight_t rl;
		memset( &rl, 0, sizeof( rl ) );
		rl.axis.Identity();
		rl.origin = viewOrigin;
		rl.pointLight = true;
		rl.noShadows = true;
		rl.volumetricMode = 1; // illuminate dense molten froxel media surrounding submerged camera
		rl.lightRadius.Set( 384.0f, 384.0f, 384.0f );
		rl.shader = GetFireLightShader();
		const float tMs = float( timeMs );
		const float pulse = 0.90f + 0.06f * idMath::Sin( tMs * 0.0041f ) + 0.04f * idMath::Sin( tMs * 0.0067f + 1.1f );
		rl.shaderParms[SHADERPARM_RED] = 2.2f * pulse;
		rl.shaderParms[SHADERPARM_GREEN] = 0.58f * pulse;
		rl.shaderParms[SHADERPARM_BLUE] = 0.08f * pulse;
		rl.shaderParms[SHADERPARM_ALPHA] = 1.0f;

		if( g_underwaterLavaLightHandle < 0 )
		{
			g_underwaterLavaLightHandle = gameRenderWorld->AddLightDef( &rl );
		}
		else
		{
			gameRenderWorld->UpdateLightDef( g_underwaterLavaLightHandle, &rl );
		}
	}
	else if( g_underwaterLavaLightHandle >= 0 )
	{
		gameRenderWorld->FreeLightDef( g_underwaterLavaLightHandle );
		g_underwaterLavaLightHandle = -1;
	}
}

void UpdateMediaVolumes( const idList<sjFluidVisualTile_t>& tiles, const idVec3& viewOrigin, int timeMs, bool hasGasCells )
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
		UpdateUnderwaterMediaVolume( viewOrigin, timeMs );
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

	UpdateUnderwaterMediaVolume( viewOrigin, timeMs );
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
	const idMaterial* defaultPointLight = GetFireLightShader();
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

void BuildMoltenLavaRenderLight(
	const lavaGlowLightDesc_t& desc,
	int timeMs,
	const idMaterial* lightShader,
	renderLight_t& outLight )
{
	memset( &outLight, 0, sizeof( outLight ) );
	outLight.axis.Identity();
	outLight.origin = desc.origin;
	outLight.pointLight = true;
	outLight.noShadows = true;
	outLight.volumetricMode = 1; // illuminate overlying froxel steam/water media without shadows
	outLight.lightRadius.Set( desc.radius, desc.radius, desc.radius );
	outLight.shader = lightShader;
	const float tMs = float( timeMs );
	const float gentlePulse = 0.92f
		+ 0.05f * idMath::Sin( tMs * 0.0023f + desc.phase )
		+ 0.03f * idMath::Sin( tMs * 0.0037f + desc.phase * 1.618f );
	const float scale = desc.intensity * gentlePulse;
	outLight.shaderParms[SHADERPARM_RED] = 1.15f * scale;
	outLight.shaderParms[SHADERPARM_GREEN] = 0.30f * scale;
	outLight.shaderParms[SHADERPARM_BLUE] = 0.04f * scale;
	outLight.shaderParms[SHADERPARM_ALPHA] = 1.0f;
}

void PulseActiveLavaGlowLights( int timeMs )
{
	if( gameRenderWorld == NULL || g_activeLavaLightCount <= 0 )
	{
		return;
	}
	const idMaterial* lightShader = GetFireLightShader();
	for( int i = 0; i < g_activeLavaLightCount; ++i )
	{
		if( g_lavaLightHandles[i] < 0 )
		{
			continue;
		}
		renderLight_t rl;
		BuildMoltenLavaRenderLight( g_lavaLightDescs[i], timeMs, lightShader, rl );
		gameRenderWorld->UpdateLightDef( g_lavaLightHandles[i], &rl );
	}
}

void UpdateLavaGlowLights( const idList<sjFluidVisualTile_t>& tiles, const idVec3& viewOrigin, int timeMs )
{
	if( gameRenderWorld == NULL )
	{
		return;
	}
	EnsureHandlePoolsInit();

	constexpr float kMaxLavaLightDistU = 1536.0f;
	constexpr float kMaxLavaLightDistSq = kMaxLavaLightDistU * kMaxLavaLightDistU;

	struct lavaLightCandidate_t
	{
		float		distSq;
		idVec3		centroid;
		idBounds	bounds;
		float		minOpenCeilZ;
		int			cellCount;
		int			tileX;
		int			tileY;
	};
	idList<lavaLightCandidate_t> candidates;

	for( int t = 0; t < tiles.Num(); ++t )
	{
		const sjFluidVisualTile_t& tile = tiles[t];
		if( TileClosestDistSqXY( tile.tileX, tile.tileY, viewOrigin ) > kMaxLavaLightDistSq )
		{
			continue;
		}

		const float tileOriginX = float( tile.tileX ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
		const float tileOriginY = float( tile.tileY ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;

		idBounds lavaBounds;
		lavaBounds.Clear();
		float sumX = 0.0f;
		float sumY = 0.0f;
		float sumTopZ = 0.0f;
		float minOpenCeilZ = 1.0e30f;
		int lavaCellCount = 0;

		for( int c = 0; c < tile.cells.Num(); ++c )
		{
			const sjFluidVisualCell_t& cell = tile.cells[c];
			if( !CellHasLavaBody( cell ) )
			{
				continue;
			}
			const float x0 = tileOriginX + float( cell.localX ) * SJ_FLUID_CELL_SIZE;
			const float y0 = tileOriginY + float( cell.localY ) * SJ_FLUID_CELL_SIZE;
			const float botZ = GetCellLavaBottomZ( cell );
			const float topZ = GetCellLavaTopZ( cell );
			lavaBounds.AddPoint( idVec3( x0, y0, botZ ) );
			lavaBounds.AddPoint( idVec3( x0 + SJ_FLUID_CELL_SIZE, y0 + SJ_FLUID_CELL_SIZE, topZ ) );
			sumX += x0 + 0.5f * SJ_FLUID_CELL_SIZE;
			sumY += y0 + 0.5f * SJ_FLUID_CELL_SIZE;
			sumTopZ += topZ;
			if( cell.ceilingZ > topZ + 1.0f )
			{
				minOpenCeilZ = Min( minOpenCeilZ, cell.ceilingZ );
			}
			++lavaCellCount;
		}

		if( lavaCellCount == 0 || lavaBounds.IsCleared() )
		{
			continue;
		}

		const float invCount = 1.0f / float( lavaCellCount );
		const idVec3 centroid( sumX * invCount, sumY * invCount, sumTopZ * invCount );
		const float distSq = ( centroid - viewOrigin ).LengthSqr();
		if( distSq > kMaxLavaLightDistSq )
		{
			continue;
		}

		candidates.Append( { distSq, centroid, lavaBounds, minOpenCeilZ, lavaCellCount, tile.tileX, tile.tileY } );
	}

	if( candidates.Num() > 1 )
	{
		std::sort( candidates.Ptr(), candidates.Ptr() + candidates.Num(),
			[]( const lavaLightCandidate_t& a, const lavaLightCandidate_t& b ) { return a.distSq < b.distSq; } );
	}

	int usedLights = 0;
	const idMaterial* lightShader = GetFireLightShader();
	for( int i = 0; i < candidates.Num() && usedLights < kMaxFluidLavaLights; ++i )
	{
		const lavaLightCandidate_t& cand = candidates[i];
		const float extentXY = 0.5f * Max( cand.bounds[1].x - cand.bounds[0].x, cand.bounds[1].y - cand.bounds[0].y );
		const float cellFrac = idMath::ClampFloat( 0.0f, 1.0f, float( cand.cellCount ) / 96.0f );
		const float extentFrac = idMath::ClampFloat( 0.0f, 1.0f, extentXY / 128.0f );
		const float radius = idMath::ClampFloat( 220.0f, 340.0f, 220.0f + 120.0f * Max( cellFrac, extentFrac ) );

		const float dist = idMath::Sqrt( cand.distSq );
		const float distFade = 1.0f - FluidSmoothStep( 1280.0f, kMaxLavaLightDistU, dist );
		const float sizeIntensity = idMath::ClampFloat( 0.65f, 1.15f, 0.65f + 0.50f * idMath::Sqrt( idMath::ClampFloat( 0.0f, 1.0f, float( cand.cellCount ) / 64.0f ) ) );
		const float intensity = sizeIntensity * distFade;
		if( intensity <= 0.01f )
		{
			continue;
		}

		idVec3 lightOrigin = cand.centroid + idVec3( 0.0f, 0.0f, 18.0f );
		if( cand.minOpenCeilZ < 1.0e20f && lightOrigin.z > cand.minOpenCeilZ - 2.0f )
		{
			lightOrigin.z = Max( cand.centroid.z + 2.0f, cand.minOpenCeilZ - 2.0f );
		}

		lavaGlowLightDesc_t desc;
		desc.origin = lightOrigin;
		desc.radius = radius;
		desc.intensity = intensity;
		desc.phase = float( cand.tileX * 17 + cand.tileY * 31 ) * 0.618f;

		renderLight_t rl;
		BuildMoltenLavaRenderLight( desc, timeMs, lightShader, rl );

		if( g_lavaLightHandles[usedLights] < 0 )
		{
			g_lavaLightHandles[usedLights] = gameRenderWorld->AddLightDef( &rl );
		}
		else
		{
			gameRenderWorld->UpdateLightDef( g_lavaLightHandles[usedLights], &rl );
		}
		if( g_lavaLightHandles[usedLights] >= 0 )
		{
			g_lavaLightDescs[usedLights] = desc;
			++usedLights;
		}
	}

	for( int i = usedLights; i < g_activeLavaLightCount; ++i )
	{
		if( g_lavaLightHandles[i] >= 0 )
		{
			gameRenderWorld->FreeLightDef( g_lavaLightHandles[i] );
			g_lavaLightHandles[i] = -1;
		}
	}
	g_activeLavaLightCount = usedLights;
}

void UpdateLavaTileShaderParms( int /*timeMs*/ )
{
	// _sj_fluid_lava animates globally on the GPU via fireballtable and scrolling textures;
	// per-tile shaderParms modulation caused adjacent 256u lava tiles to pulse out of phase.
	return;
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
			curGlobalNearDisplacerHash = HashMixU64( curGlobalNearDisplacerHash, ph );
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
	const bool hasNearActiveStreams = ( fluidStats.activeStreams > 0 ) || ( g_streamDefHandle >= 0 );

	if( curStamp == g_lastVisualChangeStamp &&
		g_lastVisualChangeStamp != 0u &&
		!g_hasDeferredTileRebuilds &&
		!g_anyTileWaveActive &&
		curGlobalNearDisplacerHash == g_lastGlobalDisplacerHash &&
		!hasNearActiveStreams &&
		!fineLodViewShifted &&
		!hasMovingNearDisplacer )
	{
		UpdateUnderwaterMediaVolume( viewOrigin, timeMs );
		PulseActiveLavaGlowLights( timeMs );
		UpdateEntityCoats( timeMs );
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

	if( tiles.Num() == 0 && streams.Num() == 0 && g_entityCoats.Num() == 0 )
	{
		if( g_tileEntries.Num() > 0 || g_streamDefHandle >= 0 || g_activeMediaCount > 0 || g_underwaterMediaHandle >= 0 || g_underwaterLavaLightHandle >= 0 || g_activeFxCount > 0 || g_activeFireLightCount > 0 || g_activeLavaLightCount > 0 )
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
		exportedTileHash.Add( TileHashKey( tiles[t].tileX, tiles[t].tileY ), t );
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
			g_tileEntryHash.Add( TileHashKey( tile.tileX, tile.tileY ), foundIdx );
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
			g_tileEntryHash.Add( TileHashKey( g_tileEntries[i].tileX, g_tileEntries[i].tileY ), i );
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

		const float closestDistSq = TileClosestDistSqXY( tile.tileX, tile.tileY, lodViewOrigin );
		const bool wantFineSubdiv = ( closestDistSq <= Square( kFluidFineSubdivDistU ) ) && !TileHaloHasMultiSpan( tiles, exportedTileHash, tile );
		const uint64_t tileDispHash = wantFineSubdiv ? ComputeTileDisplacerHash( tile.tileX, tile.tileY, displacers, dispPoseHashes ) : 0ull;

		if( !wantFineSubdiv && entry.waveDirty )
		{
			entry.waveDirty = false;
		}

		bool lodTaperDirty = false;
		if( wantFineSubdiv && entry.builtLodEpoch != g_fineLodEpoch )
		{
			const float furthestDistSq = TileFurthestDistSqXY( tile.tileX, tile.tileY, lodViewOrigin );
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
		BuildTileRenderModel(
			tiles, exportedTileHash, tiles[job.tileIdx], g_tileEntries[job.entryIdx],
			displacers, lodViewOrigin, job.displacerHash, g_fineLodEpoch, timeMs );
	}

	const bool hasGasCells = ( fluidStats.gasCells > 0 );
	const bool hasFireOrSteamCells = ( fluidStats.burningCells > 0 || fluidStats.gasCells > 0 );

	UpdateStreamVisuals( streams );
	UpdateMediaVolumes( tiles, viewOrigin, timeMs, hasGasCells );
	UpdateFireAndHeatHaze( tiles, viewOrigin, timeMs, hasFireOrSteamCells );
	UpdateLavaGlowLights( tiles, viewOrigin, timeMs );
	UpdateLavaTileShaderParms( timeMs );
	UpdateEntityCoats( timeMs );
	g_hasDeferredTileRebuilds = ( deferredRebuilds > 0 );
	if( !g_hasDeferredTileRebuilds )
	{
		g_lastVisualChangeStamp = curStamp;
		g_lastGlobalDisplacerHash = curGlobalNearDisplacerHash;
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
	g_lastGlobalDisplacerHash = 0ull;
	g_lastFineLodViewOrigin.Set( 1.0e30f, 1.0e30f, 1.0e30f );
	g_fineLodEpoch = 1u;
	g_anyTileWaveActive = false;
	g_hasDeferredTileRebuilds = false;
	g_waveSimClockMs = -1;
	g_prevDisplacerPoses.Clear();
	g_prevDisplacerPosesInit = false;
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
	for( int i = 0; i < kMaxFluidLavaLights; ++i )
	{
		if( g_lavaLightHandles[i] >= 0 && gameRenderWorld != NULL )
		{
			gameRenderWorld->FreeLightDef( g_lavaLightHandles[i] );
		}
		g_lavaLightHandles[i] = -1;
	}
	if( g_underwaterLavaLightHandle >= 0 && gameRenderWorld != NULL )
	{
		gameRenderWorld->FreeLightDef( g_underwaterLavaLightHandle );
	}
	g_underwaterLavaLightHandle = -1;
	g_fireLightShader = NULL;
	for( int i = 0; i < g_entityCoats.Num(); ++i )
	{
		SafeClearEntityCoatPbrStatus( g_entityCoats[i] );
	}

	g_activeMediaCount = 0;
	g_activeFxCount = 0;
	g_activeFireLightCount = 0;
	g_activeLavaLightCount = 0;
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
