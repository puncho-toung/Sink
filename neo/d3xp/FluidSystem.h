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

#ifndef __GAME_FLUID_SYSTEM_H__
#define __GAME_FLUID_SYSTEM_H__

/*
===============================================================================

	SJ4-B Interactive Layered Liquids, Elemental Reactions, Fuel Fire & Gas
	Shared compiler-checked contract across:
	- FluidGrid.{h,cpp} & FluidReactions.{h,cpp} (16u height field, connected
	  water bodies, reactions, FL7-G fire/scorch, FL7-C2 ceiling gas, immutable
	  worker-safe published snapshot, save/restore, FS1-FS14 gates)
	- FluidEntities.{h,cpp} & FluidVisuals.{h,cpp} (func_fluid brush seeding,
	  sources/drains, script queries, UnifiedRenderer0.92 refract/media/FX/PBR)
	- Clip, Player, Projectiles, Physics_SJColliders, AI & FL4-A2 AAS overlay

===============================================================================
*/

class idSaveGame;
class idRestoreGame;
class idMapFile;
class idEntity;
class idCmdArgs;

// ---------------------------------------------------------------------------
// Constants & Exact Integer Volume Units (1 Q = 1/16 u^3)
// 16u x 16u cell * 1u height = 256 u^3 = 4096 Q.
// 1/512 u/s thin-film drying = 8 Q/s per cell (exact integer).
// 1 US gallon = 231 u^3 = 3696 Q.
// ---------------------------------------------------------------------------
constexpr float		SJ_FLUID_CELL_SIZE				= 16.0f;
constexpr float		SJ_FLUID_INV_CELL_SIZE			= 1.0f / 16.0f;
constexpr int		SJ_FLUID_TILE_DIM				= 16;		// 16x16 = 256 cols/tile (256u x 256u)
constexpr int		SJ_FLUID_TILE_COLS				= 256;
constexpr int		SJ_FLUID_MAX_SPANS_PER_COL		= 4;
constexpr int		SJ_FLUID_MAX_ACTIVE_CELLS		= 64000;	// FQ29 hard moving-cell cap
constexpr int64_t	SJ_FLUID_Q_PER_U3				= 16;
constexpr int64_t	SJ_FLUID_Q_PER_CELL_UNIT		= 4096;		// 16 * 16 * 16 Q per 1u cell depth
constexpr int64_t	SJ_FLUID_Q_PER_GALLON			= 3696;		// 231 * 16 Q
constexpr float		SJ_FLUID_DEPTH_WATER_MIN		= 16.0f;	// FQ4: >= 16u counts as CONTENTS_WATER
constexpr float		SJ_FLUID_FACE_SPEED_CAP			= 320.0f;	// SXR-86b: max horizontal face speed (u/s)
constexpr float		SJ_FLUID_CURRENT_PUSH_MIN		= 32.0f;	// FQ19: player pushed above 32 u/s
constexpr float		SJ_FLUID_LOD_HALF_RATE_DIST		= 2048.0f;	// half-rate distant tiles beyond 2048u
constexpr int		SJ_FLUID_SCORCH_DURATION_MS		= 20 * 60 * 1000; // FQ47: 20 min persistent burn mark
constexpr float		SJ_FLUID_WET_DECAY_SEC			= 60.0f;	// FQ27: 60s wetness decay
constexpr float		SJ_FLUID_DAM_MIN_MASS_LB		= 141.0f;	// heavy sleeping props >= 141 lb dam faces
constexpr float		SJ_FLUID_DAM_MIN_EXTENT_U		= 16.0f;	// wider than 16u in both X and Y

enum sjFluidElement_t : int
{
	SJ_ELEM_NONE	= -1,
	SJ_ELEM_WATER	= 0,
	SJ_ELEM_SLIME	= 1,	// acid / slime
	SJ_ELEM_BLOOD	= 2,
	SJ_ELEM_OIL		= 3,
	SJ_ELEM_LAVA	= 4,
	SJ_NUM_LIQUID_ELEMS = 5
};

enum sjFluidGas_t : int
{
	SJ_GAS_SMOKE	= 0,
	SJ_GAS_STEAM	= 1,
	SJ_GAS_TOXIC	= 2,
	SJ_NUM_GAS_ELEMS = 3
};

enum sjFluidStimulusFlags_t : int
{
	SJ_STIM_NONE			= 0,
	SJ_STIM_FIRE			= BIT( 0 ),	// flame / incendiary / explosion heat -> ignites oil & fuel
	SJ_STIM_SPARK_ELECTRIC	= BIT( 1 ),	// plasma / electrical spark -> ignites oil, shocks conductive water/blood/slime
	SJ_STIM_WATER_DOUSE		= BIT( 2 ),	// douses surface fire -> 4x scalding steam
	SJ_STIM_CRYO			= BIT( 3 )	// cools lava / quenches heat
};

struct sjFluidElementSpec_t
{
	sjFluidElement_t	element				= SJ_ELEM_WATER;
	const char*			name				= "water";
	float				relDensity			= 1.0f;		// water = 1.0 (0.0361273 lb/u^3)
	float				viscosity			= 1.0f;		// relative viscosity (lava = 20.0)
	float				yieldDepthU			= 0.0f;		// Bingham yield thickness in u (lava = 2.0)
	float				drownSec			= 20.0f;	// full-lung breath survival time
	float				dpsFeet				= 0.0f;
	float				dpsWaist			= 0.0f;
	float				dpsHead				= 0.0f;
	float				burnRateU_PerSec	= 0.0f;		// > 0 if flammable liquid (oil = 0.35)
	bool				conductive			= true;
	int					contentsFlags		= 0;		// CONTENTS_WATER | element flag
	int					renderMediaSlot		= -1;		// index in renderWorld SetMediaElement table
	float				opticalDistance		= 160.0f;
	idVec3				albedo				= idVec3( 0.15f, 0.35f, 0.42f );
	float				phaseG				= 0.5f;
};

struct sjFluidGasSpec_t
{
	sjFluidGas_t		gas					= SJ_GAS_SMOKE;
	const char*			name				= "smoke";
	float				riseSpeedU			= 60.0f;
	float				spreadSpeedU		= 30.0f;
	float				thinRateU			= 0.5f;
	float				drownSec			= 20.0f;	// 0 = non-suffocating (steam)
	float				contactDps			= 0.0f;		// toxic gas DPS
	int					renderMediaSlot		= -1;
	float				opticalDistance		= 96.0f;
	idVec3				albedo				= idVec3( 0.18f, 0.18f, 0.18f );
	float				phaseG				= 0.35f;
};

// Captured at map load from func_fluid brush entities before RemovePrimitiveData().
struct sjFluidSeedBrush_t
{
	idStr				name;
	int					mapOrdinal			= -1;
	sjFluidElement_t	element				= SJ_ELEM_WATER;
	bool				useFillLevel		= false;	// false = fill brush bounds/hull; true = fill up to fillLevelZ
	float				fillLevelZ			= 0.0f;
	float				temperature			= 20.0f;
	bool				startBurning		= false;
	idBounds			worldBounds;
	idList<idPlane>		brushPlanes;					// inward/outward half-space planes of each primitive brush
	idList<int>			brushPlaneCounts;				// number of planes per brush in brushPlanes
};

struct sjFluidMapConfig_t
{
	int					bloodWaterReach		= 8;		// FQ48 default reach 8, overridable via info_fluid "reach"
	int					maxActiveCells		= SJ_FLUID_MAX_ACTIVE_CELLS;
	bool				enableFilmDrying	= true;
};

// Tracked connected body of liquid (FS13-FS14).
struct sjFluidBodyInfo_t
{
	uint32_t			bodyId				= 0u;
	uint32_t			generation			= 0u;
	sjFluidElement_t	element				= SJ_ELEM_NONE;
	int64_t				cellVolumeQ			= 0;
	int64_t				streamInFlightQ		= 0;
	int64_t				totalVolumeQ		= 0;		// cellVolumeQ + streamInFlightQ
	int					cellCount			= 0;
	int					activeCellCount		= 0;
	float				meanSurfaceZ		= 0.0f;
	idBounds			worldBounds;
};

// Heavy sleeping Jolt rigid prop acting as a dynamic dam face blocker.
struct sjFluidDamBox_t
{
	idBounds			worldBounds;
	uint64_t			serial				= 0ull;
};

// Live dynamic/actor solid body displacing liquid volume & driving 4u surface waves/menisci.
struct sjFluidDisplacer_t
{
	uint64_t			id					= 0ull;
	idBounds			worldBounds;
	idVec3				origin				= vec3_origin;
	idMat3				axis				= mat3_identity;
	idVec3				halfExtents			= vec3_origin;
	idVec3				linearVelocity		= vec3_origin;
	float				volumeScale			= 0.80f;
	bool				isActor				= false;
	bool				atRest				= false;
};

// Thread-safe immutable point/column sample returned from the published fluid snapshot.
struct sjFluidSample_t
{
	bool				hasSpan				= false;
	int					contentsMask		= 0;		// CONTENTS_WATER | CONTENTS_SLIME | CONTENTS_LAVA | CONTENTS_BLOOD
	float				floorZ				= 0.0f;
	float				ceilingZ			= 0.0f;
	float				crustTopZ			= 0.0f;
	float				surfaceZ			= 0.0f;
	float				totalLiquidDepth	= 0.0f;		// surfaceZ - crustTopZ in Doom units
	float				submersionDepth		= 0.0f;		// Max( 0, surfaceZ - queryPoint.z ) when inside span
	sjFluidElement_t	topElement			= SJ_ELEM_NONE;
	sjFluidElement_t	dominantElement		= SJ_ELEM_NONE;
	sjFluidElement_t	elementAtPoint		= SJ_ELEM_NONE;
	float				effectiveDensity	= 1.0f;		// relDensity at query point / column
	float				effectiveViscosity	= 1.0f;
	idVec3				velocity			= vec3_origin; // horizontal current + stream vel (<= 320 u/s)
	bool				isBurning			= false;	// FL7-G active surface fire
	bool				isSpentScorch		= false;	// FQ47 burned out (never re-lights)
	bool				isElectricShocked	= false;	// transient electrical discharge in conductive pool
	bool				isScaldingSteam		= false;	// FQ38 water+fire -> 4x scalding steam active
	float				scaldDps			= 0.0f;		// <= 12 HP/s during steam scald window
	float				smokeDensity		= 0.0f;		// [0..1] at queryPoint.z
	float				steamDensity		= 0.0f;		// [0..1] at queryPoint.z
	float				toxicDensity		= 0.0f;		// [0..1] at queryPoint.z
	float				wetness				= 0.0f;		// [0..1] 60s decaying cell wetness
	float				highWaterZ			= 0.0f;		// FQ27 high-water mark Z
	uint32_t			bodyId				= 0u;
	uint32_t			bodyGen				= 0u;
	uint32_t			layerBodyId[SJ_NUM_LIQUID_ELEMS]{};
	float				wetFraction			= 1.0f;
	idVec2				wetCentroidXY		= vec2_zero;
	bool				hasWetCentroid		= false;
};

// Read-only visual cell record exported per tile for FluidVisuals.cpp.
struct sjFluidVisualCell_t
{
	int16_t				localX				= 0;		// [0..15]
	int16_t				localY				= 0;		// [0..15]
	int16_t				spanIdx				= 0;		// [0..3]
	sjFluidElement_t	topElement			= SJ_ELEM_NONE;
	float				floorZ				= 0.0f;
	float				ceilingZ			= 0.0f;
	float				prevSurfaceZ		= 0.0f;		// 1-tick smooth blend (FL3-B2)
	float				currSurfaceZ		= 0.0f;
	float				liquidDepth			= 0.0f;
	idVec2				flowVelXY			= vec2_origin;
	bool				burning				= false;
	bool				spentScorch			= false;
	bool				scaldingSteam		= false;
	float				smokeThicknessU		= 0.0f;
	float				steamThicknessU		= 0.0f;
	float				toxicThicknessU		= 0.0f;
	float				wetness				= 0.0f;
	float				highWaterZ			= 0.0f;
	uint8_t				solidWallMask		= 0u;		// bits 0..3 (+X, -X, +Y, -Y) solid wall/barrier on dry edge
	bool				hasLavaLayer		= false;	// true whenever span holds molten lava (even submerged under water/oil)
	float				lavaBottomZ			= 0.0f;		// bottom Z of visual lava body (floorZ)
	float				lavaTopZ			= 0.0f;		// top Z of stratified lava layer (currSurfaceZ if topElement==LAVA, else interface Z)
	float				prevLavaTopZ		= 0.0f;		// previous tick lavaTopZ for 1-tick smooth interpolation
};

struct sjFluidVisualTile_t
{
	int					tileX				= 0;
	int					tileY				= 0;
	uint32_t			visualStamp			= 0u;		// monotonic dirty stamp per tile
	bool				sleeping			= false;
	idBounds			tileWorldBounds;
	idList<sjFluidVisualCell_t> cells;
};

struct sjFluidVisualStream_t
{
	sjFluidElement_t	element				= SJ_ELEM_WATER;
	idVec3				startPos			= vec3_origin;
	idVec3				currentPos			= vec3_origin;
	idVec3				velocity			= vec3_origin;
	int64_t				volumeQ				= 0;
};

struct sjFluidStats_t
{
	int					allocatedTiles		= 0;
	int					activeTiles			= 0;
	int					sleepingTiles		= 0;
	int					wetCells			= 0;
	int					activeCells			= 0;
	int					rawActiveCells		= 0;
	int					budgetDeferredCells	= 0;
	int					burningCells		= 0;
	int					spentScorchCells	= 0;
	int					gasCells			= 0;
	int					activeStreams		= 0;
	int					trackedBodies		= 0;
	int64_t				totalLiquidQ[SJ_NUM_LIQUID_ELEMS]{};
	int64_t				totalInFlightQ		= 0;
	int64_t				totalInjectedQ		= 0;
	int64_t				totalDrainedQ		= 0;
	int64_t				totalReactedQ		= 0;
	int64_t				totalDriedQ			= 0;
	float				lastStepTimeUs		= 0.0f;
};

// ---------------------------------------------------------------------------
// 1. Decls, Implicit EntityDefs & Map Load / Teardown
// ---------------------------------------------------------------------------
void						SJ_FluidRegisterImplicitEntityDefs();
void						SJ_FluidInitDecls();
const sjFluidElementSpec_t&	SJ_FluidGetElementSpec( sjFluidElement_t elem );
const sjFluidGasSpec_t&		SJ_FluidGetGasSpec( sjFluidGas_t gas );
sjFluidElement_t			SJ_FluidFindElementByName( const char* name );

// FluidEntities.cpp -> captures func_fluid & info_fluid before mapFile->RemovePrimitiveData()
void						SJ_FluidCaptureMapBrushes( idMapFile* mapFile );
const idList<sjFluidSeedBrush_t>& SJ_FluidGetCapturedSeedBrushes();
const sjFluidMapConfig_t&	SJ_FluidGetCapturedMapConfig();
void						SJ_FluidClearCapturedBrushes();

// FluidGrid.cpp -> initializes grid from captured brushes + world collision
void						SJ_FluidInitMap( const idVec3& activeCenter );
void						SJ_FluidShutdownMap();
bool						SJ_FluidHasAnyActiveOrWetState();
bool						SJ_FluidHasAnyWetState();
bool						SJ_FluidHasAnySmoke();
uint32_t					SJ_FluidGetSimChangeStamp();
uint64_t					SJ_FluidGetSnapshotPublishCount();
bool						SJ_FluidGetLastSteppedBounds( idBounds& outBounds );
bool						SJ_FluidHasWetCellNearBounds( const idBounds& worldBounds );
void						SJ_FluidRebindRestoredDamSerials( const sjFluidDamBox_t* dams, int count );
void						SJ_FluidInvalidateStaticGeometry( const idBounds& worldBounds );
uint32_t					SJ_FluidGetVisualChangeStamp();
bool						SJ_FluidGetActiveWorldBounds( idBounds& outBounds );

// ---------------------------------------------------------------------------
// 2. Dynamic Volume Injection, Drains, Stimuli & Prop Damming (Game Thread)
// ---------------------------------------------------------------------------
int64_t						SJ_FluidInjectVolume(
								const idVec3& worldPos,
								sjFluidElement_t elem,
								int64_t volumeQ,
								const idVec3& initialVel = vec3_origin,
								uint32_t preferredBodyId = 0u );

int64_t						SJ_FluidSpawnStream(
								const idVec3& startPos,
								const idVec3& velocity,
								sjFluidElement_t elem,
								int64_t volumeQ );

int64_t						SJ_FluidDrainVolume(
								const idBounds& worldBounds,
								int elemMask,
								int64_t maxDrainQ,
								sjFluidElement_t* outDrainedElem = NULL,
								uint32_t requiredBodyId = 0u,
								float refSpanZ = 0.0f,
								bool restrictToRefSpanZ = false );

void						SJ_FluidApplyBlastImpulse( const idVec3& center, float radius, float pushSpeed );
void						SJ_FluidTriggerStimulus( const idVec3& worldPos, float radius, int stimulusFlags );
void						SJ_FluidSetDynamicDams( const sjFluidDamBox_t* dams, int count );
void						SJ_FluidSetDisplacers( const sjFluidDisplacer_t* displacers, int count );
void						SJ_FluidExportDisplacers( idList<sjFluidDisplacer_t>& outDisplacers );

// ---------------------------------------------------------------------------
// 3. Connected Water Body Queries (FS13-FS14 & Script Events)
// ---------------------------------------------------------------------------
int64_t						SJ_FluidGetVolumeInBounds( const idBounds& worldBounds, int elemFilter = -1, uint32_t* outDominantBodyId = NULL );
bool						SJ_FluidGetBodyInfo( uint32_t bodyId, sjFluidBodyInfo_t& outInfo );
uint32_t					SJ_FluidGetNextBodyId( uint32_t afterBodyId, int elemFilter = -1 );
int							SJ_FluidGetAllBodies( idList<sjFluidBodyInfo_t>& outBodies );

// ---------------------------------------------------------------------------
// 4. Worker-Thread-Safe Immutable Snapshot Queries (WP-CQ4 g_clipParallel safe!)
//    Zero allocations, zero idScratchScope, zero mutable shared counters.
// ---------------------------------------------------------------------------
int							SJ_FluidContentsAtBounds( const idBounds& worldBounds, int contentMask );
bool						SJ_FluidSamplePoint( const idVec3& worldPoint, sjFluidSample_t& outSample );
bool						SJ_FluidSampleColumnBounds( const idBounds& worldBounds, sjFluidSample_t& outSample );

// FQ24: linear hitscan attenuation & early stopping (stop distance = 64u / relDensity).
// Returns remaining damage multiplier in [0..1]; sets outStopped = true and outStopPoint if stopped in liquid.
float						SJ_FluidRayAttenuateHitscan(
								const idVec3& start,
								const idVec3& end,
								idVec3& outStopPoint,
								bool& outStopped,
								idVec3* outEntrySplashPos = NULL,
								sjFluidElement_t* outEntryElem = NULL );

// FL7-C2: returns true if thick ceiling/room smoke (>= 0.35 density) accumulates >= blockDistUnits along segment.
bool						SJ_FluidLineOccludedBySmoke( const idVec3& start, const idVec3& end, float blockDistUnits = 32.0f );

// ---------------------------------------------------------------------------
// 5. Phase 3 Fluid Step, Visual Export & Save/Restore
// ---------------------------------------------------------------------------
void						SJ_FluidStepTick( int dtMs, const idVec3& activeCenter );
void						SJ_FluidExportVisualState( idList<sjFluidVisualTile_t>& outTiles, idList<sjFluidVisualStream_t>& outStreams );

// FluidVisuals.cpp
void						SJ_FluidUpdateVisuals( const idVec3& viewOrigin, int timeMs );
void						SJ_FluidClearVisuals();
void						SJ_FluidApplyEntityCoat( idEntity* ent, const sjFluidSample_t& sample, int timeMs );
void						SJ_FluidNotifyWorldScorchOrWet( const idVec3& pos, const idVec3& normal, float radius, bool isScorch, float strength = 1.0f );
bool						SJ_FluidIsCameraUnderwater( const idVec3& viewOrigin, sjFluidElement_t* outElem = NULL );

// Save / Restore (BUILD_NUMBER_SAVE_VERSION_FLUID = 1440)
void						SJ_FluidSave( idSaveGame* savefile );
void						SJ_FluidRestore( idRestoreGame* savefile );

// Diagnostics, Console Spawning & FS1-FS15 Self-Test Gates
void						SJ_FluidGetStats( sjFluidStats_t& outStats );
bool						SJ_FluidRunGateTests( idStr& outReport );
void						Cmd_SJFluidStats_f( const idCmdArgs& args );
void						Cmd_SJFluidTest_f( const idCmdArgs& args );
void						Cmd_SJFluidSpawn_f( const idCmdArgs& args );
void						ArgCompletion_SJFluidSpawn( const idCmdArgs& args, void( *callback )( const char* s ) );

#endif /* !__GAME_FLUID_SYSTEM_H__ */
