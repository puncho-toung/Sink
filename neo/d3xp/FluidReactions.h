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

#ifndef __GAME_FLUID_REACTIONS_H__
#define __GAME_FLUID_REACTIONS_H__

#include "FluidSystem.h"

/*
===============================================================================

	SJ4-B Elemental Specs, Chemical Reactions, FL7-G Fuel Fire, FQ38 Scalding
	Steam, FQ48 Blood Reach-8 & FL7-C2 Gas Emission Helpers

===============================================================================
*/

struct sjFluidReactionConfig_t
{
	int		bloodWaterReach		= 8;
	float	lavaWaterRateU		= 1.0f;		// u/s per interface
	float	lavaSteamMult		= 4.0f;		// 4x steam yield
	float	oilBurnRateU		= 0.35f;	// u/s oil consumption
	float	oilSmokeYield		= 2.0f;		// smoke thickness multiplier per burned u
	float	douseSteamMult		= 4.0f;		// 4x scalding steam on water douse
	float	scaldDps			= 12.0f;	// <= 12 HP/s
	int		scaldDurationMs		= 750;		// 0.25..1.0 s window
	int		shockDurationMs		= 500;
};

// Mutable per-span state view passed between FluidGrid and FluidReactions.
struct sjFluidReactionSpan_t
{
	int64_t*	liquidQ				= NULL;		// [SJ_NUM_LIQUID_ELEMS]
	int64_t*	crustHeightQ		= NULL;
	uint8_t*	bloodSourceDist		= NULL;
	int*		bloodConvertedTick	= NULL;
	bool*		burning				= NULL;
	bool*		spentScorch			= NULL;
	bool*		spentSurfaceFuel	= NULL;
	uint8_t		surfaceFuelKind		= 0;
	int*		surfaceFuelBurnRemainingMs = NULL;
	int*		ignitedTick			= NULL;
	int*		scorchExpireMs		= NULL;
	int*		burnSubQ			= NULL;
	bool*		dousePending		= NULL;
	bool*		scaldingSteam		= NULL;
	float*		scaldDps			= NULL;
	int*		scaldExpireMs		= NULL;
	bool*		electricShocked		= NULL;
	int*		shockExpireMs		= NULL;
	float*		gasCeilingU			= NULL;		// [SJ_NUM_GAS_ELEMS]
	float*		gasRisingU			= NULL;		// [SJ_NUM_GAS_ELEMS]
	float*		gasPlumeZ			= NULL;		// [SJ_NUM_GAS_ELEMS]
	float		floorZ				= 0.0f;
	float		ceilingZ			= 0.0f;
	float		surfaceZ			= 0.0f;
	idVec3		worldCenter			= vec3_origin;
};

const sjFluidReactionConfig_t&	SJ_FluidGetReactionConfig();
void							SJ_FluidResetDeclsCache();

// Canonical density ordering: bottom (heaviest) to top (lightest)
const sjFluidElement_t*			SJ_FluidGetDensityOrderBottomToTop();
const sjFluidElement_t*			SJ_FluidGetDensityOrderTopToBottom();

// Emits rising gas into a span (initializes plume height near liquid surface).
void							SJ_FluidEmitGasInSpan( sjFluidReactionSpan_t& span, sjFluidGas_t gas, float amountU );

// Applies instantaneous stimulus flags (fire, spark, water douse, cryo) to a span.
// Returns true if any state changed.
bool							SJ_FluidApplyStimulusToSpan(
									sjFluidReactionSpan_t& span,
									int stimulusFlags,
									int simTimeMs,
									int64_t& outReactedQ,
									bool& outNotifyScorch,
									int currentTick = -1 );

// Steps same-span reactions: FL7-G oil fire, FQ38 water douse -> scalding steam,
// lava + water/slime/blood -> crust + steam/toxic, FQ48 same-span blood+water.
// Returns true if cell state/flux/visuals changed.
bool							SJ_FluidStepSpanLocalReactions(
									sjFluidReactionSpan_t& span,
									int dtMs,
									int simTimeMs,
									int currentTick,
									int bloodWaterReach,
									int64_t& outReactedQ,
									bool& outNotifyScorch,
									bool& outTriggerScaldSpread );

// Steps face/proximity reaction propagation between src (active) and dst (neighbor):
// FL7-G fire spread, FQ48 blood->water reach-8 (1 hop/tick), lava+water contact, lava->oil ignition.
// Returns true if dst changed.
bool							SJ_FluidStepSpanNeighborReaction(
									sjFluidReactionSpan_t& src,
									sjFluidReactionSpan_t& dst,
									int dtMs,
									int simTimeMs,
									int currentTick,
									int bloodWaterReach,
									bool allowFireSpread,
									bool allowBloodSpread,
									bool allowLavaContact,
									int64_t& outReactedQ );

#endif /* !__GAME_FLUID_REACTIONS_H__ */
