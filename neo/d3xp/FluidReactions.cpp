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

#include <cmath>
#include <cfloat>
#include "Game_local.h"
#include "FluidReactions.h"

namespace
{
bool					sjDeclsInitialized = false;
bool					sjDeclsLoaded = false;
const idRenderWorld*	sjDeclsRenderWorld = NULL;
int						sjDeclsElemCount = -1;
sjFluidElementSpec_t	sjElemSpecs[SJ_NUM_LIQUID_ELEMS];
sjFluidGasSpec_t		sjGasSpecs[SJ_NUM_GAS_ELEMS];
sjFluidReactionConfig_t	sjReactionConfig;

// Heaviest at bottom -> lightest at top:
// lava (2.60) -> slime (1.10) -> blood (1.06) -> water (1.00) -> oil (0.80)
const sjFluidElement_t sjOrderBottomToTop[SJ_NUM_LIQUID_ELEMS] =
{
	SJ_ELEM_LAVA,
	SJ_ELEM_SLIME,
	SJ_ELEM_BLOOD,
	SJ_ELEM_WATER,
	SJ_ELEM_OIL
};

const sjFluidElement_t sjOrderTopToBottom[SJ_NUM_LIQUID_ELEMS] =
{
	SJ_ELEM_OIL,
	SJ_ELEM_WATER,
	SJ_ELEM_BLOOD,
	SJ_ELEM_SLIME,
	SJ_ELEM_LAVA
};

void SJ_SetCanonicalDefaults()
{
	sjElemSpecs[SJ_ELEM_WATER] = sjFluidElementSpec_t{};
	sjElemSpecs[SJ_ELEM_WATER].element			= SJ_ELEM_WATER;
	sjElemSpecs[SJ_ELEM_WATER].name				= "water";
	sjElemSpecs[SJ_ELEM_WATER].relDensity		= 1.00f;
	sjElemSpecs[SJ_ELEM_WATER].viscosity		= 1.0f;
	sjElemSpecs[SJ_ELEM_WATER].yieldDepthU		= 0.0f;
	sjElemSpecs[SJ_ELEM_WATER].drownSec			= 20.0f;
	sjElemSpecs[SJ_ELEM_WATER].dpsFeet			= 0.0f;
	sjElemSpecs[SJ_ELEM_WATER].dpsWaist			= 0.0f;
	sjElemSpecs[SJ_ELEM_WATER].dpsHead			= 0.0f;
	sjElemSpecs[SJ_ELEM_WATER].burnRateU_PerSec	= 0.0f;
	sjElemSpecs[SJ_ELEM_WATER].conductive		= true;
	sjElemSpecs[SJ_ELEM_WATER].contentsFlags	= CONTENTS_WATER;
	sjElemSpecs[SJ_ELEM_WATER].renderMediaSlot	= -1;
	sjElemSpecs[SJ_ELEM_WATER].opticalDistance	= 480.0f;
	sjElemSpecs[SJ_ELEM_WATER].albedo			= idVec3( 0.22f, 0.38f, 0.44f );
	sjElemSpecs[SJ_ELEM_WATER].phaseG			= 0.55f;

	sjElemSpecs[SJ_ELEM_SLIME] = sjFluidElementSpec_t{};
	sjElemSpecs[SJ_ELEM_SLIME].element			= SJ_ELEM_SLIME;
	sjElemSpecs[SJ_ELEM_SLIME].name				= "slime";
	sjElemSpecs[SJ_ELEM_SLIME].relDensity		= 1.10f;
	sjElemSpecs[SJ_ELEM_SLIME].viscosity		= 1.2f;
	sjElemSpecs[SJ_ELEM_SLIME].yieldDepthU		= 0.0f;
	sjElemSpecs[SJ_ELEM_SLIME].drownSec			= 12.0f;
	sjElemSpecs[SJ_ELEM_SLIME].dpsFeet			= 2.0f;
	sjElemSpecs[SJ_ELEM_SLIME].dpsWaist			= 5.0f;
	sjElemSpecs[SJ_ELEM_SLIME].dpsHead			= 10.0f;
	sjElemSpecs[SJ_ELEM_SLIME].burnRateU_PerSec	= 0.0f;
	sjElemSpecs[SJ_ELEM_SLIME].conductive		= true;
	sjElemSpecs[SJ_ELEM_SLIME].contentsFlags	= CONTENTS_WATER | CONTENTS_SLIME;
	sjElemSpecs[SJ_ELEM_SLIME].renderMediaSlot	= -1;
	sjElemSpecs[SJ_ELEM_SLIME].opticalDistance	= 96.0f;
	sjElemSpecs[SJ_ELEM_SLIME].albedo			= idVec3( 0.34f, 0.72f, 0.24f );
	sjElemSpecs[SJ_ELEM_SLIME].phaseG			= 0.10f;

	sjElemSpecs[SJ_ELEM_BLOOD] = sjFluidElementSpec_t{};
	sjElemSpecs[SJ_ELEM_BLOOD].element			= SJ_ELEM_BLOOD;
	sjElemSpecs[SJ_ELEM_BLOOD].name				= "blood";
	sjElemSpecs[SJ_ELEM_BLOOD].relDensity		= 1.06f;
	sjElemSpecs[SJ_ELEM_BLOOD].viscosity		= 1.1f;
	sjElemSpecs[SJ_ELEM_BLOOD].yieldDepthU		= 0.0f;
	sjElemSpecs[SJ_ELEM_BLOOD].drownSec			= 15.0f;
	sjElemSpecs[SJ_ELEM_BLOOD].dpsFeet			= 0.0f;
	sjElemSpecs[SJ_ELEM_BLOOD].dpsWaist			= 0.0f;
	sjElemSpecs[SJ_ELEM_BLOOD].dpsHead			= 0.0f;
	sjElemSpecs[SJ_ELEM_BLOOD].burnRateU_PerSec	= 0.0f;
	sjElemSpecs[SJ_ELEM_BLOOD].conductive		= true;
	sjElemSpecs[SJ_ELEM_BLOOD].contentsFlags	= CONTENTS_WATER | CONTENTS_BLOOD;
	sjElemSpecs[SJ_ELEM_BLOOD].renderMediaSlot	= -1;
	sjElemSpecs[SJ_ELEM_BLOOD].opticalDistance	= 72.0f;
	sjElemSpecs[SJ_ELEM_BLOOD].albedo			= idVec3( 0.55f, 0.07f, 0.06f );
	sjElemSpecs[SJ_ELEM_BLOOD].phaseG			= 0.15f;

	sjElemSpecs[SJ_ELEM_OIL] = sjFluidElementSpec_t{};
	sjElemSpecs[SJ_ELEM_OIL].element			= SJ_ELEM_OIL;
	sjElemSpecs[SJ_ELEM_OIL].name				= "oil";
	sjElemSpecs[SJ_ELEM_OIL].relDensity			= 0.80f;
	sjElemSpecs[SJ_ELEM_OIL].viscosity			= 1.4f;
	sjElemSpecs[SJ_ELEM_OIL].yieldDepthU		= 0.0f;
	sjElemSpecs[SJ_ELEM_OIL].drownSec			= 18.0f;
	sjElemSpecs[SJ_ELEM_OIL].dpsFeet			= 0.0f;
	sjElemSpecs[SJ_ELEM_OIL].dpsWaist			= 0.0f;
	sjElemSpecs[SJ_ELEM_OIL].dpsHead			= 0.0f;
	sjElemSpecs[SJ_ELEM_OIL].burnRateU_PerSec	= 0.35f;
	sjElemSpecs[SJ_ELEM_OIL].conductive			= false;
	sjElemSpecs[SJ_ELEM_OIL].contentsFlags		= CONTENTS_WATER;
	sjElemSpecs[SJ_ELEM_OIL].renderMediaSlot	= -1;
	sjElemSpecs[SJ_ELEM_OIL].opticalDistance	= 64.0f;
	sjElemSpecs[SJ_ELEM_OIL].albedo				= idVec3( 0.14f, 0.13f, 0.12f );
	sjElemSpecs[SJ_ELEM_OIL].phaseG				= 0.10f;

	sjElemSpecs[SJ_ELEM_LAVA] = sjFluidElementSpec_t{};
	sjElemSpecs[SJ_ELEM_LAVA].element			= SJ_ELEM_LAVA;
	sjElemSpecs[SJ_ELEM_LAVA].name				= "lava";
	sjElemSpecs[SJ_ELEM_LAVA].relDensity		= 2.60f;
	sjElemSpecs[SJ_ELEM_LAVA].viscosity			= 20.0f;
	sjElemSpecs[SJ_ELEM_LAVA].yieldDepthU		= 2.0f;
	sjElemSpecs[SJ_ELEM_LAVA].drownSec			= 4.0f;
	sjElemSpecs[SJ_ELEM_LAVA].dpsFeet			= 10.0f;
	sjElemSpecs[SJ_ELEM_LAVA].dpsWaist			= 25.0f;
	sjElemSpecs[SJ_ELEM_LAVA].dpsHead			= 50.0f;
	sjElemSpecs[SJ_ELEM_LAVA].burnRateU_PerSec	= 0.0f;
	sjElemSpecs[SJ_ELEM_LAVA].conductive		= false;
	sjElemSpecs[SJ_ELEM_LAVA].contentsFlags		= CONTENTS_WATER | CONTENTS_LAVA;
	sjElemSpecs[SJ_ELEM_LAVA].renderMediaSlot	= -1;
	sjElemSpecs[SJ_ELEM_LAVA].opticalDistance	= 18.0f;
	sjElemSpecs[SJ_ELEM_LAVA].albedo			= idVec3( 1.00f, 0.34f, 0.05f );
	sjElemSpecs[SJ_ELEM_LAVA].phaseG			= 0.20f;

	sjGasSpecs[SJ_GAS_SMOKE] = sjFluidGasSpec_t{};
	sjGasSpecs[SJ_GAS_SMOKE].gas				= SJ_GAS_SMOKE;
	sjGasSpecs[SJ_GAS_SMOKE].name				= "smoke";
	sjGasSpecs[SJ_GAS_SMOKE].riseSpeedU			= 60.0f;
	sjGasSpecs[SJ_GAS_SMOKE].spreadSpeedU		= 30.0f;
	sjGasSpecs[SJ_GAS_SMOKE].thinRateU			= 0.5f;
	sjGasSpecs[SJ_GAS_SMOKE].drownSec			= 20.0f;
	sjGasSpecs[SJ_GAS_SMOKE].contactDps			= 0.0f;
	sjGasSpecs[SJ_GAS_SMOKE].renderMediaSlot	= -1;
	sjGasSpecs[SJ_GAS_SMOKE].opticalDistance	= 96.0f;
	sjGasSpecs[SJ_GAS_SMOKE].albedo				= idVec3( 0.38f, 0.39f, 0.40f );
	sjGasSpecs[SJ_GAS_SMOKE].phaseG				= 0.35f;

	sjGasSpecs[SJ_GAS_STEAM] = sjFluidGasSpec_t{};
	sjGasSpecs[SJ_GAS_STEAM].gas				= SJ_GAS_STEAM;
	sjGasSpecs[SJ_GAS_STEAM].name				= "steam";
	sjGasSpecs[SJ_GAS_STEAM].riseSpeedU			= 60.0f;
	sjGasSpecs[SJ_GAS_STEAM].spreadSpeedU		= 30.0f;
	sjGasSpecs[SJ_GAS_STEAM].thinRateU			= 0.5f;
	sjGasSpecs[SJ_GAS_STEAM].drownSec			= 0.0f;
	sjGasSpecs[SJ_GAS_STEAM].contactDps			= 0.0f;
	sjGasSpecs[SJ_GAS_STEAM].renderMediaSlot	= -1;
	sjGasSpecs[SJ_GAS_STEAM].opticalDistance	= 64.0f;
	sjGasSpecs[SJ_GAS_STEAM].albedo				= idVec3( 0.94f, 0.96f, 0.98f );
	sjGasSpecs[SJ_GAS_STEAM].phaseG				= 0.45f;

	sjGasSpecs[SJ_GAS_TOXIC] = sjFluidGasSpec_t{};
	sjGasSpecs[SJ_GAS_TOXIC].gas				= SJ_GAS_TOXIC;
	sjGasSpecs[SJ_GAS_TOXIC].name				= "toxic";
	sjGasSpecs[SJ_GAS_TOXIC].riseSpeedU			= 60.0f;
	sjGasSpecs[SJ_GAS_TOXIC].spreadSpeedU		= 30.0f;
	sjGasSpecs[SJ_GAS_TOXIC].thinRateU			= 0.5f;
	sjGasSpecs[SJ_GAS_TOXIC].drownSec			= 12.0f;
	sjGasSpecs[SJ_GAS_TOXIC].contactDps			= 6.0f;
	sjGasSpecs[SJ_GAS_TOXIC].renderMediaSlot	= -1;
	sjGasSpecs[SJ_GAS_TOXIC].opticalDistance	= 144.0f;
	sjGasSpecs[SJ_GAS_TOXIC].albedo				= idVec3( 0.42f, 0.78f, 0.36f );
	sjGasSpecs[SJ_GAS_TOXIC].phaseG				= 0.20f;

	sjReactionConfig = sjFluidReactionConfig_t{};
	sjDeclsInitialized = true;
}

int SJ_FindGasIndexByName( const char* name )
{
	if( name == NULL || name[0] == '\0' )
	{
		return -1;
	}
	if( idStr::Icmp( name, "smoke" ) == 0 )
	{
		return SJ_GAS_SMOKE;
	}
	if( idStr::Icmp( name, "steam" ) == 0 )
	{
		return SJ_GAS_STEAM;
	}
	if( idStr::Icmp( name, "toxic" ) == 0 || idStr::Icmp( name, "toxic_gas" ) == 0 )
	{
		return SJ_GAS_TOXIC;
	}
	return -1;
}

bool SJ_CanIgniteSpanFuel( const sjFluidReactionSpan_t& span )
{
	if( span.liquidQ == NULL || span.burning == NULL || span.spentScorch == NULL )
	{
		return false;
	}
	if( *span.burning )
	{
		return false;
	}
	const int64_t oilQ = span.liquidQ[SJ_ELEM_OIL];
	if( oilQ > 0 )
	{
		// FQ47: spent scorch/surface fuel never re-lights; only fresh liquid oil > 256 Q can burn.
		if( ( *span.spentScorch || ( span.spentSurfaceFuel != NULL && *span.spentSurfaceFuel ) ) && oilQ <= 256 )
		{
			return false;
		}
		return true;
	}
	// R2-PG1 / FQ47: unburned dry map material fuel (<kind> != 0) ignites once unless already spent.
	if( span.surfaceFuelKind != 0 &&
		!*span.spentScorch &&
		( span.spentSurfaceFuel == NULL || !*span.spentSurfaceFuel ) )
	{
		return true;
	}
	return false;
}

void SJ_IgniteSpan( sjFluidReactionSpan_t& span, int currentTick )
{
	if( span.burning != NULL )
	{
		*span.burning = true;
	}
	if( span.ignitedTick != NULL && currentTick >= 0 )
	{
		*span.ignitedTick = currentTick;
	}
	if( ( span.liquidQ == NULL || span.liquidQ[SJ_ELEM_OIL] <= 0 ) &&
		span.surfaceFuelKind != 0 &&
		span.surfaceFuelBurnRemainingMs != NULL &&
		*span.surfaceFuelBurnRemainingMs <= 0 )
	{
		*span.surfaceFuelBurnRemainingMs = 6000;
	}
}

void SJ_MarkSpanFuelSpent( sjFluidReactionSpan_t& span, int simTimeMs, bool& outNotifyScorch )
{
	if( span.burning != NULL )
	{
		*span.burning = false;
	}
	if( span.burnSubQ != NULL )
	{
		*span.burnSubQ = 0;
	}
	if( span.surfaceFuelBurnRemainingMs != NULL )
	{
		*span.surfaceFuelBurnRemainingMs = 0;
	}
	if( span.spentScorch != NULL )
	{
		*span.spentScorch = true;
	}
	if( span.spentSurfaceFuel != NULL )
	{
		*span.spentSurfaceFuel = true;
	}
	if( span.scorchExpireMs != NULL )
	{
		*span.scorchExpireMs = simTimeMs + SJ_FLUID_SCORCH_DURATION_MS;
	}
	outNotifyScorch = true;
}

bool SJ_HasConductiveLiquid( const sjFluidReactionSpan_t& span )
{
	if( span.liquidQ == NULL )
	{
		return false;
	}
	return span.liquidQ[SJ_ELEM_WATER] > 0 || span.liquidQ[SJ_ELEM_SLIME] > 0 || span.liquidQ[SJ_ELEM_BLOOD] > 0;
}

void SJ_ActivateScaldingSteam( sjFluidReactionSpan_t& span, int simTimeMs, float steamAmountU )
{
	const sjFluidReactionConfig_t& cfg = SJ_FluidGetReactionConfig();
	if( steamAmountU > 0.0f )
	{
		SJ_FluidEmitGasInSpan( span, SJ_GAS_STEAM, steamAmountU );
	}
	if( span.scaldingSteam != NULL )
	{
		*span.scaldingSteam = true;
	}
	if( span.scaldDps != NULL )
	{
		*span.scaldDps = Max( *span.scaldDps, cfg.scaldDps );
	}
	if( span.scaldExpireMs != NULL )
	{
		*span.scaldExpireMs = Max( *span.scaldExpireMs, simTimeMs + cfg.scaldDurationMs );
	}
}
} // namespace

void SJ_FluidResetDeclsCache()
{
	sjDeclsLoaded = false;
	sjDeclsRenderWorld = NULL;
	sjDeclsElemCount = -1;
}

void SJ_FluidInitDecls()
{
	if( sjDeclsLoaded &&
		sjDeclsRenderWorld == gameRenderWorld &&
		declManager != NULL &&
		declManager->GetNumDecls( DECL_ELEMENT ) == sjDeclsElemCount )
	{
		return;
	}

	SJ_SetCanonicalDefaults();

	if( declManager == NULL )
	{
		return;
	}

	const int numElemDecls = declManager->GetNumDecls( DECL_ELEMENT );
	for( int i = 0; i < numElemDecls; ++i )
	{
		const idDeclElement* el = static_cast<const idDeclElement*>( declManager->DeclByIndex( DECL_ELEMENT, i, true ) );
		if( el == NULL )
		{
			continue;
		}
		const char* name = el->GetName();
		const int slot = ( i < MAX_MEDIA_ELEMENTS ) ? i : -1;

		const sjFluidElement_t liquidIdx = SJ_FluidFindElementByName( name );
		if( liquidIdx != SJ_ELEM_NONE )
		{
			sjFluidElementSpec_t& spec = sjElemSpecs[liquidIdx];
			spec.renderMediaSlot = slot;
			if( el->GetDistance() > 0.0f )
			{
				spec.opticalDistance = el->GetDistance();
			}
			spec.albedo = el->GetAlbedo();
			spec.phaseG = el->GetPhaseG();

			// Only override canonical SJ4-B physical u/s rates if the decl explicitly provides fluid_burn_rate_u / fluid_rate_u.
			if( liquidIdx == SJ_ELEM_OIL )
			{
				const float declBurnU = el->GetReservedParms().GetFloat( "fluid_burn_rate_u", -1.0f );
				if( declBurnU > 0.0f )
				{
					spec.burnRateU_PerSec = declBurnU;
					sjReactionConfig.oilBurnRateU = declBurnU;
				}
			}
			else if( liquidIdx == SJ_ELEM_LAVA )
			{
				const float declLavaRateU = el->GetReservedParms().GetFloat( "fluid_rate_u", -1.0f );
				if( declLavaRateU > 0.0f )
				{
					sjReactionConfig.lavaWaterRateU = declLavaRateU;
				}
			}
		}
		else
		{
			const int gasIdx = SJ_FindGasIndexByName( name );
			if( gasIdx >= 0 )
			{
				sjFluidGasSpec_t& gspec = sjGasSpecs[gasIdx];
				gspec.renderMediaSlot = slot;
				if( el->GetDistance() > 0.0f )
				{
					gspec.opticalDistance = el->GetDistance();
				}
				gspec.albedo = el->GetAlbedo();
				gspec.phaseG = el->GetPhaseG();
			}
		}

		if( gameRenderWorld != NULL && slot >= 0 && slot < MAX_MEDIA_ELEMENTS )
		{
			renderMediaElement_t rme = {};
			rme.distance = el->GetDistance();
			rme.albedo = el->GetAlbedo();
			rme.phaseG = el->GetPhaseG();
			gameRenderWorld->SetMediaElement( slot, rme );
		}
	}

	int nextSlot = Max( 0, numElemDecls );
	for( int e = 0; e < SJ_NUM_LIQUID_ELEMS && nextSlot < MAX_MEDIA_ELEMENTS; ++e )
	{
		sjFluidElementSpec_t& spec = sjElemSpecs[e];
		if( spec.renderMediaSlot < 0 )
		{
			spec.renderMediaSlot = nextSlot++;
			if( gameRenderWorld != NULL )
			{
				renderMediaElement_t rme = {};
				rme.distance = spec.opticalDistance;
				rme.albedo = spec.albedo;
				rme.phaseG = spec.phaseG;
				gameRenderWorld->SetMediaElement( spec.renderMediaSlot, rme );
			}
		}
	}
	for( int g = 0; g < SJ_NUM_GAS_ELEMS && nextSlot < MAX_MEDIA_ELEMENTS; ++g )
	{
		sjFluidGasSpec_t& gspec = sjGasSpecs[g];
		if( gspec.renderMediaSlot < 0 )
		{
			gspec.renderMediaSlot = nextSlot++;
			if( gameRenderWorld != NULL )
			{
				renderMediaElement_t rme = {};
				rme.distance = gspec.opticalDistance;
				rme.albedo = gspec.albedo;
				rme.phaseG = gspec.phaseG;
				gameRenderWorld->SetMediaElement( gspec.renderMediaSlot, rme );
			}
		}
	}

	const int numReactDecls = declManager->GetNumDecls( DECL_REACTION );
	for( int i = 0; i < numReactDecls; ++i )
	{
		const idDeclReaction* rx = static_cast<const idDeclReaction*>( declManager->DeclByIndex( DECL_REACTION, i, true ) );
		if( rx == NULL || !rx->IsValidReaction() )
		{
			continue;
		}
		const char* a = rx->GetElemA();
		const char* b = rx->GetElemB();
		if( ( idStr::Icmp( a, "blood" ) == 0 && idStr::Icmp( b, "water" ) == 0 ) ||
			( idStr::Icmp( a, "water" ) == 0 && idStr::Icmp( b, "blood" ) == 0 ) )
		{
			if( rx->GetReach() > 0 )
			{
				sjReactionConfig.bloodWaterReach = rx->GetReach();
			}
		}
		else if( ( idStr::Icmp( a, "lava" ) == 0 && idStr::Icmp( b, "water" ) == 0 ) ||
				 ( idStr::Icmp( a, "water" ) == 0 && idStr::Icmp( b, "lava" ) == 0 ) )
		{
			// Track M's prototype lava_water reaction decl uses unitless rate 1.0; keep canonical u/s rate unless
			// overridden via fluid_rate_u on the element decl.
		}
	}

	sjDeclsLoaded = true;
	sjDeclsRenderWorld = gameRenderWorld;
	sjDeclsElemCount = numElemDecls;
}

const sjFluidElementSpec_t& SJ_FluidGetElementSpec( sjFluidElement_t elem )
{
	if( !sjDeclsInitialized )
	{
		SJ_SetCanonicalDefaults();
	}
	if( elem < 0 || elem >= SJ_NUM_LIQUID_ELEMS )
	{
		return sjElemSpecs[SJ_ELEM_WATER];
	}
	return sjElemSpecs[elem];
}

const sjFluidGasSpec_t& SJ_FluidGetGasSpec( sjFluidGas_t gas )
{
	if( !sjDeclsInitialized )
	{
		SJ_SetCanonicalDefaults();
	}
	if( gas < 0 || gas >= SJ_NUM_GAS_ELEMS )
	{
		return sjGasSpecs[SJ_GAS_SMOKE];
	}
	return sjGasSpecs[gas];
}

sjFluidElement_t SJ_FluidFindElementByName( const char* name )
{
	if( name == NULL || name[0] == '\0' )
	{
		return SJ_ELEM_NONE;
	}
	if( idStr::Icmp( name, "water" ) == 0 )
	{
		return SJ_ELEM_WATER;
	}
	if( idStr::Icmp( name, "slime" ) == 0 || idStr::Icmp( name, "acid" ) == 0 )
	{
		return SJ_ELEM_SLIME;
	}
	if( idStr::Icmp( name, "blood" ) == 0 )
	{
		return SJ_ELEM_BLOOD;
	}
	if( idStr::Icmp( name, "oil" ) == 0 )
	{
		return SJ_ELEM_OIL;
	}
	if( idStr::Icmp( name, "lava" ) == 0 )
	{
		return SJ_ELEM_LAVA;
	}
	return SJ_ELEM_NONE;
}

const sjFluidReactionConfig_t& SJ_FluidGetReactionConfig()
{
	if( !sjDeclsInitialized )
	{
		SJ_SetCanonicalDefaults();
	}
	return sjReactionConfig;
}

const sjFluidElement_t* SJ_FluidGetDensityOrderBottomToTop()
{
	return sjOrderBottomToTop;
}

const sjFluidElement_t* SJ_FluidGetDensityOrderTopToBottom()
{
	return sjOrderTopToBottom;
}

void SJ_FluidEmitGasInSpan( sjFluidReactionSpan_t& span, sjFluidGas_t gas, float amountU )
{
	if( amountU <= 0.0f || gas < 0 || gas >= SJ_NUM_GAS_ELEMS || span.gasCeilingU == NULL || span.gasRisingU == NULL || span.gasPlumeZ == NULL )
	{
		return;
	}
	const float spanHeight = Max( 0.0f, span.ceilingZ - span.floorZ );
	if( spanHeight <= 1.0f )
	{
		return;
	}
	const float baseZ = idMath::ClampFloat( span.floorZ, span.ceilingZ, Max( span.surfaceZ, span.floorZ ) + 16.0f );
	if( span.gasRisingU[gas] <= 0.0f )
	{
		span.gasPlumeZ[gas] = baseZ;
	}
	if( span.gasPlumeZ[gas] >= span.ceilingZ - 1.0f )
	{
		span.gasCeilingU[gas] = Min( spanHeight, span.gasCeilingU[gas] + amountU );
	}
	else
	{
		span.gasRisingU[gas] = Min( spanHeight, span.gasRisingU[gas] + amountU );
	}
}

bool SJ_FluidApplyStimulusToSpan(
	sjFluidReactionSpan_t& span,
	int stimulusFlags,
	int simTimeMs,
	int64_t& outReactedQ,
	bool& outNotifyScorch,
	int currentTick )
{
	bool changed = false;
	const sjFluidReactionConfig_t& cfg = SJ_FluidGetReactionConfig();

	if( ( stimulusFlags & ( SJ_STIM_FIRE | SJ_STIM_SPARK_ELECTRIC ) ) != 0 )
	{
		if( SJ_CanIgniteSpanFuel( span ) )
		{
			SJ_IgniteSpan( span, currentTick );
			changed = true;
		}
	}

	if( ( stimulusFlags & SJ_STIM_SPARK_ELECTRIC ) != 0 )
	{
		if( SJ_HasConductiveLiquid( span ) && span.electricShocked != NULL && span.shockExpireMs != NULL )
		{
			*span.electricShocked = true;
			*span.shockExpireMs = Max( *span.shockExpireMs, simTimeMs + cfg.shockDurationMs );
			changed = true;
		}
	}

	if( ( stimulusFlags & SJ_STIM_WATER_DOUSE ) != 0 )
	{
		if( span.burning != NULL && *span.burning )
		{
			*span.burning = false;
			if( span.dousePending != NULL )
			{
				*span.dousePending = false;
			}
			const float oilU = ( span.liquidQ != NULL ) ? float( span.liquidQ[SJ_ELEM_OIL] ) / float( SJ_FLUID_Q_PER_CELL_UNIT ) : 0.0f;
			if( oilU <= 0.0f && span.surfaceFuelKind != 0 )
			{
				SJ_MarkSpanFuelSpent( span, simTimeMs, outNotifyScorch );
			}
			const float quenchU = Max( 1.0f, Min( 4.0f, oilU ) );
			SJ_ActivateScaldingSteam( span, simTimeMs, quenchU * cfg.douseSteamMult );
			changed = true;
		}
	}

	if( ( stimulusFlags & SJ_STIM_CRYO ) != 0 )
	{
		if( span.burning != NULL && *span.burning )
		{
			*span.burning = false;
			if( ( span.liquidQ == NULL || span.liquidQ[SJ_ELEM_OIL] <= 0 ) && span.surfaceFuelKind != 0 )
			{
				SJ_MarkSpanFuelSpent( span, simTimeMs, outNotifyScorch );
			}
			changed = true;
		}
		if( span.liquidQ != NULL && span.crustHeightQ != NULL && span.liquidQ[SJ_ELEM_LAVA] > 0 )
		{
			const int64_t coolQ = Min( span.liquidQ[SJ_ELEM_LAVA], SJ_FLUID_Q_PER_CELL_UNIT );
			span.liquidQ[SJ_ELEM_LAVA] -= coolQ;
			*span.crustHeightQ = Min<int64_t>( 8 * SJ_FLUID_Q_PER_CELL_UNIT, *span.crustHeightQ + coolQ );
			outReactedQ += coolQ;
			SJ_FluidEmitGasInSpan( span, SJ_GAS_STEAM, float( coolQ ) * 2.0f / float( SJ_FLUID_Q_PER_CELL_UNIT ) );
			changed = true;
		}
	}

	return changed;
}

bool SJ_FluidStepSpanLocalReactions(
	sjFluidReactionSpan_t& span,
	int dtMs,
	int simTimeMs,
	int currentTick,
	int bloodWaterReach,
	int64_t& outReactedQ,
	bool& outNotifyScorch,
	bool& outTriggerScaldSpread )
{
	if( dtMs <= 0 || span.liquidQ == NULL )
	{
		return false;
	}

	const sjFluidReactionConfig_t& cfg = SJ_FluidGetReactionConfig();
	bool changed = false;
	outNotifyScorch = false;
	outTriggerScaldSpread = false;

	// 1. Expire transient flags (scald, shock, 20-min scorch mark)
	if( span.scaldingSteam != NULL && *span.scaldingSteam && span.scaldExpireMs != NULL && simTimeMs >= *span.scaldExpireMs )
	{
		*span.scaldingSteam = false;
		if( span.scaldDps != NULL )
		{
			*span.scaldDps = 0.0f;
		}
		changed = true;
	}
	if( span.electricShocked != NULL && *span.electricShocked && span.shockExpireMs != NULL && simTimeMs >= *span.shockExpireMs )
	{
		*span.electricShocked = false;
		changed = true;
	}
	if( span.spentScorch != NULL && *span.spentScorch && span.scorchExpireMs != NULL && *span.scorchExpireMs > 0 && simTimeMs >= *span.scorchExpireMs )
	{
		// Note: spentSurfaceFuel remains permanently true per FQ47; visual scorch mark fades after 20 min.
		*span.spentScorch = false;
		changed = true;
	}

	// 2. FQ38: Pending water douse quenches active fire -> 4x scalding steam
	if( span.dousePending != NULL && *span.dousePending )
	{
		*span.dousePending = false;
		if( span.burning != NULL && *span.burning )
		{
			*span.burning = false;
			const float oilU = float( span.liquidQ[SJ_ELEM_OIL] ) / float( SJ_FLUID_Q_PER_CELL_UNIT );
			if( oilU <= 0.0f && span.surfaceFuelKind != 0 )
			{
				SJ_MarkSpanFuelSpent( span, simTimeMs, outNotifyScorch );
			}
			const float quenchU = Max( 1.0f, Min( 4.0f, oilU ) );
			SJ_ActivateScaldingSteam( span, simTimeMs, quenchU * cfg.douseSteamMult );
			outTriggerScaldSpread = true;
			changed = true;
		}
	}

	// 3. Lava in same span ignites oil or dry surface fuel (unless spent per FQ47)
	if( span.liquidQ[SJ_ELEM_LAVA] > 0 && SJ_CanIgniteSpanFuel( span ) )
	{
		SJ_IgniteSpan( span, currentTick );
		changed = true;
	}

	// 4. FL7-G: Active fuel fire on oil or dry surface fuel
	if( span.burning != NULL && *span.burning )
	{
		if( span.liquidQ[SJ_ELEM_OIL] > 0 )
		{
			const int burnRateQPerSec = idMath::Ftoi( cfg.oilBurnRateU * float( SJ_FLUID_Q_PER_CELL_UNIT ) + 0.5f );
			int accum = ( span.burnSubQ != NULL ? *span.burnSubQ : 0 ) + burnRateQPerSec * dtMs;
			int64_t burnQ = int64_t( accum / 1000 );
			if( span.burnSubQ != NULL )
			{
				*span.burnSubQ = accum % 1000;
			}
			if( burnQ > span.liquidQ[SJ_ELEM_OIL] )
			{
				burnQ = span.liquidQ[SJ_ELEM_OIL];
			}
			if( burnQ > 0 )
			{
				span.liquidQ[SJ_ELEM_OIL] -= burnQ;
				outReactedQ += burnQ;
				const float burnedU = float( burnQ ) / float( SJ_FLUID_Q_PER_CELL_UNIT );
				// Emit visible ceiling/rising smoke while burning.
				SJ_FluidEmitGasInSpan( span, SJ_GAS_SMOKE, Max( burnedU * cfg.oilSmokeYield, 16.0f * ( float( dtMs ) * 0.001f ) ) );
				changed = true;
			}
			else
			{
				SJ_FluidEmitGasInSpan( span, SJ_GAS_SMOKE, 8.0f * ( float( dtMs ) * 0.001f ) );
			}
		}

		if( span.liquidQ[SJ_ELEM_OIL] <= 0 )
		{
			const bool hasDryFuel = ( span.surfaceFuelKind != 0 ) &&
									( span.spentSurfaceFuel == NULL || !*span.spentSurfaceFuel ) &&
									( span.surfaceFuelBurnRemainingMs != NULL );
			if( hasDryFuel )
			{
				if( *span.surfaceFuelBurnRemainingMs <= 0 )
				{
					*span.surfaceFuelBurnRemainingMs = 6000;
				}
				*span.surfaceFuelBurnRemainingMs -= dtMs;
				SJ_FluidEmitGasInSpan( span, SJ_GAS_SMOKE, 16.0f * ( float( dtMs ) * 0.001f ) );
				changed = true;
				if( *span.surfaceFuelBurnRemainingMs <= 0 )
				{
					SJ_MarkSpanFuelSpent( span, simTimeMs, outNotifyScorch );
				}
			}
			else
			{
				SJ_MarkSpanFuelSpent( span, simTimeMs, outNotifyScorch );
				changed = true;
			}
		}
	}

	// 5. Lava + (Water / Slime / Blood) contact reaction -> solid crust + 4x steam (+ toxic if slime)
	if( span.liquidQ[SJ_ELEM_LAVA] > 0 && span.crustHeightQ != NULL )
	{
		const sjFluidElement_t coolants[3] = { SJ_ELEM_WATER, SJ_ELEM_SLIME, SJ_ELEM_BLOOD };
		const int64_t rateQ = Max( int64_t( 1 ), int64_t( cfg.lavaWaterRateU * float( SJ_FLUID_Q_PER_CELL_UNIT ) * float( dtMs ) * 0.001f + 0.5f ) );
		for( int c = 0; c < 3; ++c )
		{
			const sjFluidElement_t ce = coolants[c];
			if( span.liquidQ[ce] <= 0 || span.liquidQ[SJ_ELEM_LAVA] <= 0 )
			{
				continue;
			}
			const int64_t consumePerSide = Min( rateQ, Min( span.liquidQ[SJ_ELEM_LAVA], span.liquidQ[ce] ) );
			if( consumePerSide <= 0 )
			{
				continue;
			}
			span.liquidQ[SJ_ELEM_LAVA] -= consumePerSide;
			span.liquidQ[ce] -= consumePerSide;
			*span.crustHeightQ = Min<int64_t>( 8 * SJ_FLUID_Q_PER_CELL_UNIT, *span.crustHeightQ + consumePerSide );
			outReactedQ += consumePerSide * 2;

			const float reactedU = float( consumePerSide * 2 ) / float( SJ_FLUID_Q_PER_CELL_UNIT );
			SJ_FluidEmitGasInSpan( span, SJ_GAS_STEAM, reactedU * cfg.lavaSteamMult );
			if( ce == SJ_ELEM_SLIME )
			{
				SJ_FluidEmitGasInSpan( span, SJ_GAS_TOXIC, reactedU * 2.0f );
			}
			changed = true;
		}
	}

	// 6. FQ48: Same-span Blood + Water conversion when bloodSourceDist < reach (1:1 conserved)
	if( span.liquidQ[SJ_ELEM_BLOOD] > 0 && span.liquidQ[SJ_ELEM_WATER] > 0 && span.bloodSourceDist != NULL )
	{
		if( int( *span.bloodSourceDist ) < bloodWaterReach )
		{
			const int64_t convQ = span.liquidQ[SJ_ELEM_WATER];
			span.liquidQ[SJ_ELEM_WATER] = 0;
			span.liquidQ[SJ_ELEM_BLOOD] += convQ;
			if( span.bloodConvertedTick != NULL )
			{
				*span.bloodConvertedTick = currentTick;
			}
			changed = true;
		}
	}

	return changed;
}

bool SJ_FluidStepSpanNeighborReaction(
	sjFluidReactionSpan_t& src,
	sjFluidReactionSpan_t& dst,
	int dtMs,
	int simTimeMs,
	int currentTick,
	int bloodWaterReach,
	bool allowFireSpread,
	bool allowBloodSpread,
	bool allowLavaContact,
	int64_t& outReactedQ )
{
	if( src.liquidQ == NULL || dst.liquidQ == NULL )
	{
		return false;
	}
	const sjFluidReactionConfig_t& cfg = SJ_FluidGetReactionConfig();
	bool changed = false;

	// 1. FL7-G: Fire spread across connected oil / dry fuel (1 hop/tick via ignitedTick) or adjacent lava -> oil/fuel
	if( allowFireSpread )
	{
		const bool srcFreshlyIgnited = ( src.ignitedTick != NULL && *src.ignitedTick == currentTick );
		const bool srcHot = ( src.burning != NULL && *src.burning && !srcFreshlyIgnited ) || ( src.liquidQ[SJ_ELEM_LAVA] > 0 );
		if( srcHot && SJ_CanIgniteSpanFuel( dst ) )
		{
			SJ_IgniteSpan( dst, currentTick );
			changed = true;
		}
	}

	// 2. FQ48: Blood + Water Reach-8 neighbor conversion (strictly 1 hop per tick)
	if( allowBloodSpread && src.liquidQ[SJ_ELEM_BLOOD] > 0 && dst.liquidQ[SJ_ELEM_WATER] > 0 &&
		src.bloodSourceDist != NULL && dst.bloodSourceDist != NULL &&
		src.bloodConvertedTick != NULL && dst.bloodConvertedTick != NULL )
	{
		const int srcDist = int( *src.bloodSourceDist );
		// Require src to have existed before this tick's conversion wave so it propagates 1 cell/tick
		if( *src.bloodConvertedTick != currentTick && srcDist < bloodWaterReach )
		{
			const int nextDist = srcDist + 1;
			if( nextDist <= bloodWaterReach )
			{
				const int64_t convQ = dst.liquidQ[SJ_ELEM_WATER];
				dst.liquidQ[SJ_ELEM_WATER] = 0;
				dst.liquidQ[SJ_ELEM_BLOOD] += convQ;
				*dst.bloodSourceDist = uint8_t( Min( int( *dst.bloodSourceDist ), nextDist ) );
				*dst.bloodConvertedTick = currentTick;
				changed = true;
			}
		}
	}

	// 3. Adjacent Lava + Water/Slime/Blood contact across open face
	if( allowLavaContact && src.liquidQ[SJ_ELEM_LAVA] > 0 && src.crustHeightQ != NULL )
	{
		const sjFluidElement_t coolants[3] = { SJ_ELEM_WATER, SJ_ELEM_SLIME, SJ_ELEM_BLOOD };
		const int64_t rateQ = Max( int64_t( 1 ), int64_t( cfg.lavaWaterRateU * float( SJ_FLUID_Q_PER_CELL_UNIT ) * float( dtMs ) * 0.001f * 0.5f + 0.5f ) );
		for( int c = 0; c < 3; ++c )
		{
			const sjFluidElement_t ce = coolants[c];
			if( dst.liquidQ[ce] <= 0 || src.liquidQ[SJ_ELEM_LAVA] <= 0 )
			{
				continue;
			}
			const int64_t consumePerSide = Min( rateQ, Min( src.liquidQ[SJ_ELEM_LAVA], dst.liquidQ[ce] ) );
			if( consumePerSide <= 0 )
			{
				continue;
			}
			src.liquidQ[SJ_ELEM_LAVA] -= consumePerSide;
			dst.liquidQ[ce] -= consumePerSide;
			*src.crustHeightQ = Min<int64_t>( 8 * SJ_FLUID_Q_PER_CELL_UNIT, *src.crustHeightQ + consumePerSide );
			outReactedQ += consumePerSide * 2;

			const float reactedU = float( consumePerSide * 2 ) / float( SJ_FLUID_Q_PER_CELL_UNIT );
			SJ_FluidEmitGasInSpan( src, SJ_GAS_STEAM, reactedU * cfg.lavaSteamMult );
			if( ce == SJ_ELEM_SLIME )
			{
				SJ_FluidEmitGasInSpan( src, SJ_GAS_TOXIC, reactedU * 2.0f );
			}
			changed = true;
		}
	}

	( void )simTimeMs;
	return changed;
}
