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

#ifndef __GAME_FLUID_GRID_H__
#define __GAME_FLUID_GRID_H__

#include <atomic>
#include <cstdint>
#include <vector>
#include "FluidSystem.h"
#include "FluidReactions.h"

/*
===============================================================================

	SJ4-B Sparse 16u Tile-Page Layered Height Field, Connected Body Tracker,
	Ballistic Fall Streams, Worker-Safe Double-Buffered Snapshot & FS1-FS14

===============================================================================
*/

struct sjFluidSpan_t
{
	float		floorZ				= 0.0f;
	float		ceilingZ			= 0.0f;
	int64_t		crustHeightQ		= 0;

	int64_t		liquidQ[SJ_NUM_LIQUID_ELEMS]{};
	uint32_t	bodyId[SJ_NUM_LIQUID_ELEMS]{};
	uint32_t	bodyGen[SJ_NUM_LIQUID_ELEMS]{};

	float		prevSurfaceZ		= 0.0f;
	float		velX				= 0.0f;
	float		velY				= 0.0f;

	uint8_t		bloodSourceDist		= 255;
	int			bloodConvertedTick	= -1;

	bool		burning				= false;
	bool		spentScorch			= false;
	bool		spentSurfaceFuel	= false;
	uint8_t		surfaceFuelKind		= 0;		// idMaterial::SURF_FUEL_*
	int			surfaceFuelBurnRemainingMs = 0;
	int			ignitedTick			= -1;
	int			scorchExpireMs		= 0;
	int			burnSubQ			= 0;

	bool		dousePending		= false;
	bool		scaldingSteam		= false;
	float		scaldDps			= 0.0f;
	int			scaldExpireMs		= 0;

	bool		electricShocked		= false;
	int			shockExpireMs		= 0;

	float		gasCeilingU[SJ_NUM_GAS_ELEMS]{};
	float		gasRisingU[SJ_NUM_GAS_ELEMS]{};
	float		gasPlumeZ[SJ_NUM_GAS_ELEMS]{};

	int			wetLastTimeMs		= -1;
	float		highWaterZ			= 0.0f;
	int			drySubQ				= 0;

	float		pressureHeadZ		= 0.0f;		// transient piezometric head for full confined spans
	uint8_t		staticFaceBlockedMask		= 0;	// bits 0..3 (+X, -X, +Y, -Y) full-height solid
	uint8_t		staticFaceMidBlockedMask	= 0;	// bits 0..3 (+X, -X, +Y, -Y) solid at mid Z
	uint8_t		staticFaceHighBlockedMask	= 0;	// bits 0..3 (+X, -X, +Y, -Y) solid at high Z
	uint8_t		staticFaceSampledMask		= 0;	// bits 0..3 (+X, -X, +Y, -Y) lazily sampled
	uint8_t		lastBlockedFaceMask			= 0;	// bits 0..3 (+X, -X, +Y, -Y) cached dynamic/aperture/static block
	float		staticFaceSillZ[4]			= { -1e30f, -1e30f, -1e30f, -1e30f }; // transient static curb/sill top Z per face
	int64_t		solidDisplacedQ				= 0;	// transient Archimedes solid-volume rise in Q (hydraulic head)
	int64_t		solidSurfaceDisplacedQ		= 0;	// transient buoyancy/visual-safe surface rise in Q (<= solidDisplacedQ)
	int64_t		prevSolidDisplacedQ			= 0;	// previous tick's solidDisplacedQ for delta wake detection
	float		surfaceOpenFrac				= 1.0f;	// transient open free-surface area fraction in [0.18..1.0] for CFL-safe flux

	int64_t		TotalLiquidQ() const
	{
		return liquidQ[0] + liquidQ[1] + liquidQ[2] + liquidQ[3] + liquidQ[4];
	}

	float		CrustTopZ() const
	{
		return floorZ + float( crustHeightQ ) * ( 1.0f / float( SJ_FLUID_Q_PER_CELL_UNIT ) );
	}

	int64_t		RawMaxLiquidQ() const
	{
		const double headRoomU = double( ceilingZ ) - double( CrustTopZ() );
		if( headRoomU <= 0.0 )
		{
			return 0;
		}
		return Max<int64_t>( 0, int64_t( headRoomU * double( SJ_FLUID_Q_PER_CELL_UNIT ) ) );
	}

	int64_t		MaxLiquidQ() const
	{
		const int64_t rawMaxQ = RawMaxLiquidQ();
		if( rawMaxQ <= 0 || solidDisplacedQ <= 0 )
		{
			return rawMaxQ;
		}
		return Max<int64_t>( rawMaxQ / 5, rawMaxQ - solidDisplacedQ );
	}

	int64_t		RemainingCapQ() const
	{
		return Max<int64_t>( 0, MaxLiquidQ() - TotalLiquidQ() );
	}

	float		TotalDepthU() const
	{
		return float( TotalLiquidQ() ) * ( 1.0f / float( SJ_FLUID_Q_PER_CELL_UNIT ) );
	}

	float		SolidDisplacedU() const
	{
		return ( TotalLiquidQ() > 0 && solidDisplacedQ > 0 )
			? ( float( solidDisplacedQ ) * ( 1.0f / float( SJ_FLUID_Q_PER_CELL_UNIT ) ) )
			: 0.0f;
	}

	float		SolidSurfaceDisplacedU() const
	{
		return ( TotalLiquidQ() > 0 && solidSurfaceDisplacedQ > 0 )
			? ( float( solidSurfaceDisplacedQ ) * ( 1.0f / float( SJ_FLUID_Q_PER_CELL_UNIT ) ) )
			: 0.0f;
	}

	float		UnclampedSurfaceZ() const
	{
		return CrustTopZ() + TotalDepthU() + SolidDisplacedU();
	}

	float		SurfaceZ() const
	{
		return Min( ceilingZ, CrustTopZ() + TotalDepthU() + SolidSurfaceDisplacedU() );
	}

	float		EffectiveHeadZ() const
	{
		const float sZ = SurfaceZ();
		const float uncZ = UnclampedSurfaceZ();
		float headZ = ( uncZ > sZ ) ? uncZ : sZ;
		const int64_t maxQ = MaxLiquidQ();
		if( maxQ > 0 && TotalLiquidQ() >= maxQ && pressureHeadZ > headZ )
		{
			headZ = pressureHeadZ;
		}
		return headZ;
	}

	bool		HasAnyGas() const
	{
		return gasCeilingU[0] > 0.0f || gasCeilingU[1] > 0.0f || gasCeilingU[2] > 0.0f ||
			   gasRisingU[0] > 0.0f || gasRisingU[1] > 0.0f || gasRisingU[2] > 0.0f;
	}

	bool		HasActiveState( int simTimeMs = -1 ) const
	{
		const bool scorchActive = spentScorch && ( simTimeMs < 0 || scorchExpireMs <= 0 || simTimeMs < scorchExpireMs );
		const bool wetActive = ( wetLastTimeMs >= 0 ) && ( simTimeMs < 0 || ( simTimeMs - wetLastTimeMs ) < int( SJ_FLUID_WET_DECAY_SEC * 1000.0f ) );
		const bool scaldActive = scaldingSteam && ( simTimeMs < 0 || scaldExpireMs <= 0 || simTimeMs < scaldExpireMs );
		const bool shockActive = electricShocked && ( simTimeMs < 0 || shockExpireMs <= 0 || simTimeMs < shockExpireMs );
		return TotalLiquidQ() > 0 || crustHeightQ > 0 || burning || scorchActive ||
			   spentSurfaceFuel || scaldActive || shockActive || HasAnyGas() || wetActive;
	}
};

struct sjFluidColumn_t
{
	uint8_t			numSpans		= 0;
	bool			geometrySampled	= false;
	sjFluidSpan_t	spans[SJ_FLUID_MAX_SPANS_PER_COL];
};

// ---------------------------------------------------------------------------
// Immutable worker-thread-safe double-buffered snapshot structs (WP-CQ4 safe)
// ---------------------------------------------------------------------------
constexpr uint32_t SJ_SNAP_FLAG_BURNING			= 1u << 0;
constexpr uint32_t SJ_SNAP_FLAG_SPENT_SCORCH	= 1u << 1;
constexpr uint32_t SJ_SNAP_FLAG_SHOCKED			= 1u << 2;
constexpr uint32_t SJ_SNAP_FLAG_SCALDING_STEAM	= 1u << 3;

struct sjFluidSnapTileHashSlot_t
{
	int32_t		tileX		= 0;
	int32_t		tileY		= 0;
	int32_t		tileIdx		= -1;
};

struct sjFluidSnapSpan_t
{
	float				floorZ				= 0.0f;
	float				ceilingZ			= 0.0f;
	float				crustTopZ			= 0.0f;
	float				surfaceZ			= 0.0f;
	float				totalDepth			= 0.0f;
	int					contentsMask		= 0;
	sjFluidElement_t	topElem				= SJ_ELEM_NONE;
	sjFluidElement_t	domElem				= SJ_ELEM_NONE;
	float				effDensity			= 1.0f;
	float				effVisc				= 1.0f;
	float				velX				= 0.0f;
	float				velY				= 0.0f;
	uint32_t			flags				= 0u;
	float				scaldDps			= 0.0f;
	float				gasCeilingU[SJ_NUM_GAS_ELEMS]{};
	float				gasRisingU[SJ_NUM_GAS_ELEMS]{};
	float				gasPlumeZ[SJ_NUM_GAS_ELEMS]{};
	float				wetness				= 0.0f;
	float				highWaterZ			= 0.0f;
	uint32_t			bodyId				= 0u;
	uint32_t			bodyGen				= 0u;
	uint32_t			layerBodyId[SJ_NUM_LIQUID_ELEMS]{};
	float				layerBottomZ[SJ_NUM_LIQUID_ELEMS]{};
	float				layerTopZ[SJ_NUM_LIQUID_ELEMS]{};
	uint8_t				faceOpenMask		= 0x0Fu;	// bits 0..3 (+X, -X, +Y, -Y) open face mask for barrier-aware queries
};

struct sjTileBodyVolEntry_t
{
	uint32_t			bodyId				= 0u;
	uint8_t				elem				= 0u;
	int					cellCount			= 0;
	int64_t				volQ				= 0;
	double				sumSurfZ			= 0.0;
	idBounds			bounds;
};

struct sjFluidTile_t
{
	int				tileX			= 0;
	int				tileY			= 0;
	bool			sleeping		= false;
	uint8_t			calmTicks		= 0;
	uint32_t		visualStamp		= 1u;
	uint32_t		lastStepTick	= 0u;
	int				lodAccumDtMs	= 0;
	sjFluidColumn_t	cols[SJ_FLUID_TILE_COLS];

	// Incremental per-tile caches (invalidated when visualStamp changes or timers expire)
	uint32_t		cachedSummaryStamp		= 0u;
	bool			cachedStatsValid		= false;
	int				cachedWetCols			= 0;
	int				cachedActiveCols		= 0;
	int				cachedBurningSpans		= 0;
	int				cachedScorchSpans		= 0;
	int				cachedGasCols			= 0;
	int64_t			cachedLiquidQ[SJ_NUM_LIQUID_ELEMS]{};
	int				cachedEmptySinceMs		= -1;
	int				cachedNextExpiryMs		= -1;

	uint32_t		cachedSnapStamp			= 0u;
	int				cachedSnapSimTimeMs		= -1;
	bool			cachedSnapValid			= false;
	bool			cachedHasDecayingWet	= false;
	bool			cachedAnyLiveActive		= false;
	bool			cachedHasWetLiquid		= false;
	bool			cachedHasSmoke			= false;
	uint8_t			presentElemMask			= 0u;
	uint32_t		damSliceStart			= 0u;
	uint32_t		damSliceCount			= 0u;
	uint32_t		damSpatialStamp			= 0u;
	uint32_t		cachedTileBodyVolStamp	= 0u;
	bool			cachedTileBodyVolValid	= false;
	std::vector<sjTileBodyVolEntry_t> cachedTileBodyVols;
	idBounds		cachedSnapBounds;
	idBounds		cachedSmokeBounds;
	uint32_t		cachedSnapColStart[SJ_FLUID_TILE_COLS]{};
	uint8_t			cachedSnapColCount[SJ_FLUID_TILE_COLS]{};
	std::vector<sjFluidSnapSpan_t> cachedSnapSpans;
};

struct sjFluidStream_t
{
	sjFluidElement_t	element		= SJ_ELEM_WATER;
	int64_t				volumeQ		= 0;
	uint32_t			bodyId		= 0u;
	uint32_t			bodyGen		= 0u;
	idVec3				startPos	= vec3_origin;
	idVec3				initialVel	= vec3_origin;
	idVec3				currentPos	= vec3_origin;
	idVec3				vel			= vec3_origin;
	float				ageSec		= 0.0f;
};

struct sjFluidSnapTile_t
{
	int			tileX					= 0;
	int			tileY					= 0;
	uint32_t	colSpanStart[SJ_FLUID_TILE_COLS]{};
	uint8_t		colNumSpans[SJ_FLUID_TILE_COLS]{};
};

struct sjFluidSnapshot_t
{
	int32_t								hashMask		= 0;
	bool								hasWetLiquid	= false;
	bool								hasSmoke		= false;
	idBounds							worldBounds;
	idBounds							smokeBounds;
	idBounds							lastSteppedBounds;
	idList<sjFluidSnapTileHashSlot_t>	hashSlots;
	idList<sjFluidSnapTile_t>			tiles;
	idList<sjFluidSnapSpan_t>			spans;
};

struct sjFluidActiveTileEntry_t
{
	sjFluidTile_t*	tile		= NULL;
	float			distSq		= 0.0f;
	int				cellCount	= 0;
	int				effDtMs		= 0;
};

struct sjFluidFluxTransfer_t
{
	sjFluidSpan_t*	src			= NULL;
	sjFluidSpan_t*	dst			= NULL;
	int				srcCx		= 0;
	int				srcCy		= 0;
	int				srcSpanIdx	= 0;
	int				dstCx		= 0;
	int				dstCy		= 0;
	int				dstTileX	= 0;
	int				dstTileY	= 0;
	int				dir			= 0;
	uint8_t			srcBloodDist = 255;
	float			dtSec		= 0.016f;
	int64_t			q[SJ_NUM_LIQUID_ELEMS]{};
	bool			isWeir		= false;
	idVec3			weirPos		= vec3_origin;
	idVec3			weirVel		= vec3_origin;
};

struct sjFluidConfinedSpanRef_t
{
	int				ai			= 0;
	int				colIdx		= 0;
	int				si			= 0;
};

struct sjBodyNode_t
{
	uint64_t		canonKey;
	sjFluidTile_t*	tile;
	int				cx;
	int				cy;
	int				colIdx;
	int				spanIdx;
	sjFluidSpan_t*	span;
	int64_t			volQ;
	uint32_t		oldBodyId;
	uint32_t		oldBodyGen;
	int				compIdx;
};

struct sjFluidGasTransfer_t
{
	sjFluidSpan_t*	src			= NULL;
	sjFluidSpan_t*	dst			= NULL;
	int				dstTileX	= 0;
	int				dstTileY	= 0;
	float			u[SJ_NUM_GAS_ELEMS]{};
};

// Synthetic solid geometry box used by isolated FS1-FS14 gate tests.
struct sjFluidSynthSolid_t
{
	idBounds	bounds;
};

struct sjFluidOccupiedSpanRef_t
{
	int				cx			= 0;
	int				cy			= 0;
	int				spanIdx		= 0;
};

struct sjFluidDisplacerHit_t
{
	sjFluidTile_t*	tile		= NULL;
	sjFluidSpan_t*	span		= NULL;
	int				cx			= 0;
	int				cy			= 0;
	int				spanIdx		= 0;
	int				dispIdx		= 0;
	float			areaU2		= 0.0f;
	float			zBot		= 0.0f;
	float			zTop		= 0.0f;
};

struct sjFluidSimState_t
{
	static constexpr uint32_t	NUM_SNAPSHOT_SLOTS	= 8u;

	bool						initialized			= false;
	int							simTimeMs			= 0;
	int							tickCounter			= 0;
	int							nextSleepExpiryMs	= -1;
	uint32_t					nextBodyId			= 0x10000u;
	bool						bodiesDirty			= false;
	bool						bodyVolumesDirty	= false;
	bool						statsDirty			= false;
	bool						snapshotDirty		= false;
	bool						hasSteppedTick		= false;
	int							lastSteppedActiveCells = 0;
	uint32_t					visualChangeStamp	= 0u;
	uint32_t					simChangeStamp		= 0u;
	uint64_t					snapshotPublishCount = 0ull;
	idBounds					pendingSteppedBounds;
	idVec3						activeCenter		= vec3_origin;
	sjFluidMapConfig_t			mapConfig;

	int32_t						tileHashMask		= 0;
	idList<sjFluidSnapTileHashSlot_t> tileHashSlots;
	idList<sjFluidTile_t*>		tiles;

	idList<sjFluidStream_t>		streams;
	idList<sjFluidBodyInfo_t>	bodies;
	idList<sjFluidDamBox_t>		dynamicDams;
	idBounds					dynamicDamsUnion;
	idList<int>					tileDamIndices;
	uint32_t					damSpatialStamp		= 1u;
	uint32_t					builtDamSpatialStamp = 0u;

	idList<sjFluidDisplacer_t>	displacers;
	bool						hasExplicitDisplacers = false;
	bool						needsInitialDisplacerSync = false;

	sjFluidStats_t				stats;

	// Persistent per-tick scratch buffers (capacity retained across ticks -> 0 heap churn)
	std::vector<sjFluidActiveTileEntry_t>	scratchActiveList;
	std::vector<sjFluidFluxTransfer_t>		scratchFluxList;
	std::vector<sjFluidGasTransfer_t>		scratchGasList;
	std::vector<uint8_t>					scratchTileDirty;
	std::vector<float>						scratchTileMaxGrad;
	std::vector<sjFluidSpan_t*>				scratchInflowSpans;
	std::vector<sjFluidConfinedSpanRef_t>	scratchConfinedSpans;
	std::vector<sjFluidOccupiedSpanRef_t>	scratchOccupiedSpans;
	std::vector<sjFluidOccupiedSpanRef_t>	scratchPrevOccupiedSpans;
	std::vector<float>						scratchOccupiedPhysDispU;
	std::vector<sjFluidDisplacerHit_t>		scratchDisplacerHits;
	std::vector<sjBodyNode_t>				scratchElemNodes[SJ_NUM_LIQUID_ELEMS];
	std::vector<int>						scratchBodyHashSlots;
	std::vector<int>						scratchBfsQueue;

	// Synthetic geometry override for isolated FS1-FS14 unit tests
	bool						useSyntheticGeom	= false;
	idBounds					synthWorldBounds;
	idList<sjFluidSynthSolid_t>	synthSolids;

	// 8-slot ring buffer of immutable snapshots for lock-free worker queries
	sjFluidSnapshot_t			snapshots[NUM_SNAPSHOT_SLOTS];
	std::atomic<uint32_t>		snapshotReaders[NUM_SNAPSHOT_SLOTS]{};
	std::atomic<uint32_t>		publishedSnapshotSlot{ 0u };
	uint32_t					writeSnapshotCursor	= 0u;
};

#endif /* !__GAME_FLUID_GRID_H__ */
