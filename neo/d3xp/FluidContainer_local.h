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

#ifndef __FLUID_CONTAINER_LOCAL_H__
#define __FLUID_CONTAINER_LOCAL_H__

#include "Game_local.h"
#include "FluidContainer.h"

inline constexpr float		SJ_WATER_LB_PER_U3				= 0.036127292f;	// 62.428 lb/ft^3 / 1728 in^3/ft^3
inline constexpr float		SJ_CONTAINER_MIN_MASS_LB		= 0.5f;
inline constexpr float		SJ_CONTAINER_COM_HYSTERESIS_U	= 0.75f;
inline constexpr float		SJ_CONTAINER_MAX_LIN_ACCEL		= 4000.0f;		// u/s^2 spike clamp
inline constexpr float		SJ_CONTAINER_MAX_ANG_ACCEL		= 80.0f;		// rad/s^2 spike clamp
inline constexpr float		SJ_CONTAINER_MAX_OMEGA			= 18.0f;		// rad/s slosh clamp
inline constexpr float		SJ_CONTAINER_LIP_TOLERANCE_U	= 0.35f;		// gentle-walk zero-spill lip margin
inline constexpr float		SJ_CONTAINER_SPLASH_RADIUS_U	= 72.0f;
inline constexpr int		SJ_CONTAINER_SPILL_MAX_AGE_MS	= 2500;
inline constexpr int		SJ_CONTAINER_MAX_GLASS_SHARDS	= 64;
inline constexpr int		SJ_CONTAINER_SHARD_LIFETIME_MS	= 2500;

struct sjSloshStepParams_t
{
	sjFluidElement_t	element;
	int64_t				capacityQ;
	float				rimRadiusU;
	float				rimHeightU;
	float				localBottomZ;
	float				appliedComLocalZ;
	bool				hasAppliedComLocalZ;
	float				sloshNaturalFreqHz;
	float				sloshDampingRatio;
	bool				openTop;
	bool				shattered;
	bool				atRest;
};

struct sjSloshStepOutput_t
{
	idVec3				reactionForceWorld	= vec3_origin;
	bool				hasForce			= false;
	idVec3				reactionTorqueWorld = vec3_origin;
	bool				hasTorque			= false;
	int64_t				spillQ				= 0;
	idVec3				spillPos			= vec3_origin;
	idVec3				spillVel			= vec3_origin;
};

static ID_INLINE void FC_WriteInt64Save( idSaveGame* savefile, int64_t val )
{
	const uint64_t u = static_cast<uint64_t>( val );
	savefile->WriteInt( static_cast<int>( u & 0xFFFFFFFFull ) );
	savefile->WriteInt( static_cast<int>( ( u >> 32 ) & 0xFFFFFFFFull ) );
}

static ID_INLINE void FC_ReadInt64Restore( idRestoreGame* savefile, int64_t& val )
{
	int lo = 0;
	int hi = 0;
	savefile->ReadInt( lo );
	savefile->ReadInt( hi );
	const uint64_t u = static_cast<uint64_t>( static_cast<uint32_t>( lo ) ) |
					   ( static_cast<uint64_t>( static_cast<uint32_t>( hi ) ) << 32 );
	val = static_cast<int64_t>( u );
}

// FluidContainer.cpp
void FC_ClearContainerLiquidMaterials();
float FC_ComputeFluidMassLb( sjFluidElement_t elem, int64_t volumeQ );
bool FC_ShouldUpdateDynamicMass( float totalMassLb, float appliedMassLb, float emptyMassLb, int64_t volumeQ, int64_t capacityQ, bool forceUpdate );
void FC_ComputeHollowPartBoxes( float rimRadiusU, float rimHeightU, float localBottomZ, idBounds outBoxes[SJ_CONTAINER_HOLLOW_PART_COUNT] );
bool FC_TraceLocalBoxes( const idBounds* boxes, int boxCount, const idVec3& org, const idMat3& axis, int entityNumber, const idVec3& start, const idVec3& end, int contentMask, trace_t& results );
void FC_ComputeHydrostaticEquilibrium( const idMat3& axis, const idVec3& gravity, float& outThetaEqX, float& outThetaEqY );
void FC_StepContainerSloshODE(
	const sjSloshStepParams_t& params, const idVec3& origin, const idMat3& axis,
	const idVec3& linVel, const idVec3& angVel, const idVec3& gravity, float dtSec,
	idVec3& prevLinVel, idVec3& prevAngVel, bool& velHistoryValid,
	float& thetaX, float& thetaY, float& omegaX, float& omegaY,
	int64_t& volumeQ, bool& isBurning, sjSloshStepOutput_t& out );

// FluidContainer_world.cpp
void FC_RegisterLiveContainer( idFluidContainer* container );
void FC_UnregisterLiveContainer( idFluidContainer* container );
int64_t FC_InjectFluidWithFallback( const idVec3& pos, const idVec3& normal, sjFluidElement_t elem, int64_t volumeQ, const idVec3& vel );
void FC_SpawnOrCoalesceSpillParcel( sjFluidElement_t elem, int64_t volQ, const idVec3& pos, const idVec3& vel, bool burning, const idEntity* sourceEnt );
void FC_ApplyFluidSplashHazardToActor( idEntity* hitEnt, sjFluidElement_t elem, bool isBurning, int64_t volumeQ, const idVec3& dir, idEntity* inflictor, idEntity* attackerEnt );
void FC_SpawnGlassShards( const idVec3& impactPos, const idVec3& impactNormal );

#endif /* !__FLUID_CONTAINER_LOCAL_H__ */
