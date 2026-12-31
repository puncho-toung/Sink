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

#ifndef __GAME_FLUID_CONTAINER_H__
#define __GAME_FLUID_CONTAINER_H__

/*
===============================================================================

	SJ4-C Handheld Container Slosh, Spill & Fill Puzzles
	- idFluidContainer (func_fluid_container / moveable_fluid_container):
	  * Hollow 5-part compound Jolt body (bottom plate + 4 perimeter walls)
	  * Sub-stepped (<= 4) +-85 deg clamped 2-DOF damped spherical pendulum slosh
	  * Hysteresis-guarded dynamic mass/COM/inertia coupled to HL2 idGrabber servo
	  * Rim-overflow ballistic spill parcels (enemy hazard coat/DPS + exact 16u grid Q)
	  * Pool dipping & func_fluid_source / fall-stream refilling
	  * Fragile glass shatter -> instant puddle + M4-B glass shards + splash hazard
	  * Clipped interior standard stage/PBR liquid surface mesh
	- idFuncFluidScale (func_fluid_scale) & idInfoFluidGoal (info_fluid_goal)

===============================================================================
*/

#include "Moveable.h"
#include "FluidSystem.h"
#include "../sunkjolt/SJ_Collider.h"

constexpr float		SJ_CONTAINER_MAX_SLOSH_DEG			= 85.0f;
constexpr int		SJ_CONTAINER_MAX_SLOSH_SUBSTEPS		= 4;
constexpr float		SJ_CONTAINER_MASS_HYSTERESIS_LB		= 0.25f;
constexpr int		SJ_CONTAINER_MAX_SPILL_PARCELS		= 64;
constexpr float		SJ_CONTAINER_WALL_THICKNESS_U		= 1.5f;
constexpr int		SJ_CONTAINER_HOLLOW_PART_COUNT		= 5;	// 1 bottom + 4 side walls

struct sjSpillParcel_t
{
	bool				active				= false;
	bool				burning				= false;
	sjFluidElement_t	element				= SJ_ELEM_WATER;
	int64_t				volumeQ				= 0;
	idVec3				pos					= vec3_origin;
	idVec3				vel					= vec3_origin;
	int					ageMs				= 0;
	int					sourceEntityNum		= ENTITYNUM_NONE;
	uint32_t			sourceSpawnId		= 0u;
};

/*
===============================================================================

	idFluidContainer

===============================================================================
*/

class idFluidContainer : public idMoveable
{
public:
	CLASS_PROTOTYPE( idFluidContainer );

#define FLUID_CONTAINER_RECORD_SCHEMA( X, s ) \
	X( s, FluidState,	HAND,	R,	RAW,	10,	BUILD_NUMBER_SAVE_VERSION_CONTAINER,	NOKEY,	NODEF,	NOEDIT,	OBJ )

	enum
	{
		FLUID_CONTAINER_RECORD_SCHEMA( SCHEMA_RECORD_INDEX, _ )
		FLUID_CONTAINER_RECORD_FIELDS
	};
	compile_time_assert( FLUID_CONTAINER_RECORD_FIELDS <= 64 );

							idFluidContainer();
	virtual					~idFluidContainer();

	void					Spawn();
	void					SpawnContainer();
	void					Save( idSaveGame* savefile ) const;
	void					Restore( idRestoreGame* savefile );

	virtual void			Think() override;
	virtual void			Present() override;
	virtual void			Hide() override;
	virtual void			Show() override;
	virtual void			FreeModelDef() override;
	virtual bool			CanCrossTransition() const override { return false; }
	virtual void			WriteRecord( idRecordOut& rec, const recordFrame_t& frame ) const override;
	virtual recordApply_t	ApplyRecord( idRecordIn& rec, const recordFrame_t& frame ) override;
	static bool				CheckRecordSection( idRecordIn& rec );
	bool					RecordFluidStateChanged( const idRecordOut& rec ) const;
	void					WriteRecordFluidState( idRecordOut& rec ) const;
	bool					ApplyRecordFluidState( idRecordIn& rec );
	static bool				CheckRecordFluidState( idRecordIn& rec );

	virtual void			Damage( idEntity* inflictor, idEntity* attacker, const idVec3& dir, const char* damageDefName, const float damageScale, const int location ) override;
	virtual void			Killed( idEntity* inflictor, idEntity* attacker, int damage, const idVec3& dir, int location ) override;
	virtual bool			Collide( const trace_t& collision, const idVec3& velocity ) override;
	virtual void			ApplyImpulse( idEntity* ent, int id, const idVec3& point, const idVec3& impulse ) override;

	virtual void			WriteToSnapshot( idBitMsg& msg ) const override;
	virtual void			ReadFromSnapshot( const idBitMsg& msg ) override;

	// Hollow compound collider contract for Physics_SJColliders.cpp
	bool					UsesHollowCompound() const { return openTop && hollowCompound && !shattered; }
	uint64_t				GetCompoundPartMaskLo() const { return UsesHollowCompound() ? ( ( 1ull << SJ_CONTAINER_HOLLOW_PART_COUNT ) - 1ull ) : 0ull; }
	bool					BuildCompoundParts( unsigned mapGeneration, idList<sjCompoundPart_t>& outParts, const char*& outError ) const;
	bool					TraceCompoundParts( trace_t& results, const idVec3& start, const idVec3& end, int contentMask ) const;

	// Container state & puzzle queries
	sjFluidElement_t		GetElement() const { return element; }
	int64_t					GetVolumeQ() const { return volumeQ; }
	int64_t					GetCapacityQ() const { return capacityQ; }
	float					GetFillFraction() const { return ( capacityQ > 0 ) ? idMath::ClampFloat( 0.0f, 1.0f, float( double( volumeQ ) / double( capacityQ ) ) ) : 0.0f; }
	float					GetTotalMassLb() const;
	float					GetFluidMassLb() const;
	float					GetEmptyMassLb() const { return emptyMassLb; }
	float					GetRimRadiusU() const { return rimRadiusU; }
	float					GetRimHeightU() const { return rimHeightU; }
	float					GetLocalBottomZ() const { return localBottomZ; }
	bool					IsOpenTop() const { return openTop; }
	bool					IsBurning() const { return isBurning; }
	bool					IsShattered() const { return shattered; }
	idVec2					GetSloshAnglesRad() const { return idVec2( thetaX, thetaY ); }

	void					SetFluidContents( sjFluidElement_t newElem, int64_t newVolumeQ, bool burning = false );
	int64_t					AddFluidVolume( sjFluidElement_t incomingElem, int64_t addQ, bool incomingBurning = false );
	void					IgniteContents();
	void					ShatterContainer( const idVec3& impactPos, const idVec3& impactNormal, idEntity* attackerEnt = NULL );

private:
	sjFluidElement_t		element;
	int64_t					volumeQ;
	int64_t					capacityQ;
	sjFluidElement_t		spawnElement;
	int64_t					spawnVolumeQ;
	bool					spawnBurning;
	float					emptyMassLb;
	float					appliedMassLb;
	idVec3					appliedComLocal;
	float					rimRadiusU;
	float					rimHeightU;
	float					localBottomZ;
	bool					openTop;
	bool					hollowCompound;
	bool					breakableGlass;
	int						glassHealth;
	float					impactShatterSpeed;
	bool					isBurning;
	bool					shattered;

	// 2-DOF damped spherical pendulum slosh state (container-local radians & rad/s)
	float					thetaX;
	float					thetaY;
	float					omegaX;
	float					omegaY;
	float					sloshNaturalFreqHz;
	float					sloshDampingRatio;
	idVec3					prevLinVel;
	idVec3					prevAngVel;
	int						lastSloshTimeMs;
	bool					velHistoryValid;

	// Clipped interior liquid surface visual (transient, not serialized)
	renderEntity_t			liquidRenderEntity;
	qhandle_t				liquidModelDefHandle;
	idRenderModel*			liquidRenderModel;
	int64_t					lastVisualVolumeQ;
	sjFluidElement_t		lastVisualElem;
	float					lastVisualThetaX;
	float					lastVisualThetaY;
	bool					lastVisualBurning;
	idVec3					lastVisualOrigin;
	idMat3					lastVisualAxis;
	int						lastThinkFrame;
	int						nextAtRestProbeTimeMs;
	int						lastDipProbeTimeMs;

	void					ParseGeometrySpawnArgs();
	void					MakeShatteredInert();
	void					SyncDynamicMassAndCOM( bool forceUpdate, bool fromSnapshot = false );
	void					StepSloshAndSpill( float dtSec );
	void					StepDippingAndRefill( float dtSec );
	void					UpdateLiquidSurfaceVisual( bool forceRebuild );
	void					FreeLiquidModelDef();
	void					GetHollowPartBoxesLocal( idBounds outBoxes[SJ_CONTAINER_HOLLOW_PART_COUNT] ) const;

	void					Event_GetContainerVolume();
	void					Event_GetContainerFillFraction();
	void					Event_GetContainerElement();
	void					Event_SetContainerVolume( float newVolQ );
};

/*
===============================================================================

	idFuncFluidScale - Weight / Container-Volume Measurement Plate / Trigger

===============================================================================
*/

class idFuncFluidScale : public idEntity
{
public:
	CLASS_PROTOTYPE( idFuncFluidScale );

#define FLUID_SCALE_RECORD_SCHEMA( X, s ) \
	X( s, PuzzleState,	HAND,	R,	RAW,	1,	BUILD_NUMBER_SAVE_VERSION_CONTAINER,	NOKEY,	NODEF,	NOEDIT,	OBJ )

	enum
	{
		FLUID_SCALE_RECORD_SCHEMA( SCHEMA_RECORD_INDEX, _ )
		FLUID_SCALE_RECORD_FIELDS
	};
	compile_time_assert( FLUID_SCALE_RECORD_FIELDS <= 64 );

							idFuncFluidScale();
	virtual					~idFuncFluidScale();

	void					Spawn();
	void					Save( idSaveGame* savefile ) const;
	void					Restore( idRestoreGame* savefile );

	virtual void			Think() override;
	virtual void			WriteRecord( idRecordOut& rec, const recordFrame_t& frame ) const override;
	virtual recordApply_t	ApplyRecord( idRecordIn& rec, const recordFrame_t& frame ) override;
	static bool				CheckRecordSection( idRecordIn& rec );
	bool					RecordPuzzleStateChanged( const idRecordOut& rec ) const { return satisfied || hasFiredOnce; }
	void					WriteRecordPuzzleState( idRecordOut& rec ) const;
	bool					ApplyRecordPuzzleState( idRecordIn& rec );
	static bool				CheckRecordPuzzleState( idRecordIn& rec );

	bool					IsSatisfied() const { return satisfied; }
	int64_t					GetMeasuredVolumeQ() const { return measuredVolumeQ; }
	float					GetMeasuredWeightLb() const { return measuredWeightLb; }
	bool					EvaluateNow();

private:
	idBounds				senseLocalBounds;
	int						requiredElement;		// -1 = any liquid element
	int64_t					minVolumeQ;
	float					minFillFraction;
	float					minWeightLb;
	bool					repeatable;
	bool					fireOnUnsatisfy;
	bool					satisfied;
	bool					hasFiredOnce;
	int64_t					measuredVolumeQ;
	float					measuredWeightLb;
	int						nextEvalTimeMs;

	void					Event_GetMeasuredVolume();
	void					Event_GetMeasuredWeight();
};

/*
===============================================================================

	idInfoFluidGoal - Container-Delivery or World-Basin Volume Puzzle Goal

===============================================================================
*/

class idInfoFluidGoal : public idEntity
{
public:
	CLASS_PROTOTYPE( idInfoFluidGoal );

#define FLUID_GOAL_RECORD_SCHEMA( X, s ) \
	X( s, PuzzleState,	HAND,	R,	RAW,	1,	BUILD_NUMBER_SAVE_VERSION_CONTAINER,	NOKEY,	NODEF,	NOEDIT,	OBJ )

	enum
	{
		FLUID_GOAL_RECORD_SCHEMA( SCHEMA_RECORD_INDEX, _ )
		FLUID_GOAL_RECORD_FIELDS
	};
	compile_time_assert( FLUID_GOAL_RECORD_FIELDS <= 64 );

							idInfoFluidGoal();
	virtual					~idInfoFluidGoal();

	void					Spawn();
	void					Save( idSaveGame* savefile ) const;
	void					Restore( idRestoreGame* savefile );

	virtual void			Think() override;
	virtual void			WriteRecord( idRecordOut& rec, const recordFrame_t& frame ) const override;
	virtual recordApply_t	ApplyRecord( idRecordIn& rec, const recordFrame_t& frame ) override;
	static bool				CheckRecordSection( idRecordIn& rec );
	bool					RecordPuzzleStateChanged( const idRecordOut& rec ) const { return satisfied || hasFiredOnce; }
	void					WriteRecordPuzzleState( idRecordOut& rec ) const;
	bool					ApplyRecordPuzzleState( idRecordIn& rec );
	static bool				CheckRecordPuzzleState( idRecordIn& rec );

	bool					IsSatisfied() const { return satisfied; }
	int64_t					GetCurrentVolumeQ() const { return currentVolumeQ; }
	int64_t					GetTargetVolumeQ() const { return targetVolumeQ; }
	float					GetProgress() const;
	bool					EvaluateNow();

private:
	float					goalRadiusU;
	idBounds				goalLocalBounds;
	idBounds				goalWorldBounds;
	int						requiredElement;		// -1 = any liquid element
	int64_t					targetVolumeQ;
	bool					acceptContainers;
	bool					acceptWorldGrid;
	bool					repeatable;
	bool					satisfied;
	bool					hasFiredOnce;
	int64_t					currentVolumeQ;
	int						nextEvalTimeMs;

	void					Event_GetGoalVolume();
	void					Event_GetGoalProgress();
};

// ---------------------------------------------------------------------------
// Global Lifecycle, Spill Parcel Simulation, Save/Restore & Gate Tests
// ---------------------------------------------------------------------------
void						SJ_ContainerRegisterImplicitEntityDefs();
void						SJ_ContainerStepSpillParcels( int dtMs );
int64_t						SJ_ContainerInterceptOverheadFluid(
								const idVec3& oldPos,
								const idVec3& newPos,
								sjFluidElement_t elem,
								int64_t volumeQ,
								bool isBurning = false,
								int ignoreEntityNum = ENTITYNUM_NONE );
int							SJ_ContainerGetActiveGlassShardCount();
bool						SJ_ContainerGetGlassShardZRange( float& outMinZ, float& outMaxZ );
void						SJ_ContainerRegisterLive( idFluidContainer* container );
void						SJ_ContainerWakeRestingForFluid();
int64_t						SJ_ContainerGetInFlightSpillQ( int elemFilter = -1 );
int							SJ_ContainerGetActiveSpillParcelCount();
void						SJ_ContainerFlushAllSpillParcelsToGrid();
void						SJ_ContainerClearMap();
void						SJ_ContainerSave( idSaveGame* savefile );
void						SJ_ContainerRestore( idRestoreGame* savefile );

bool						SJ_ContainerRunGateTests( idStr& outReport );
void						Cmd_SJContainerTest_f( const idCmdArgs& args );

#endif /* !__GAME_FLUID_CONTAINER_H__ */
