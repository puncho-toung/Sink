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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#ifndef __AI_TACTICAL_NGRAM_H__
#define __AI_TACTICAL_NGRAM_H__

/*
===============================================================================

	WP-AD6 Module C1 — Tactical History N-Grams (idAITacticalNgram)

	Strictly decoupled from shortest-path AAS routing (uses only public idAAS
	interface; never touches idAASLocal, idAASRouter, idRoutingCache, or
	aasFlowField_t). Ephemeral runtime state (ED4): zero savegame/wire impact,
	cleared on map/save transitions, deterministic integer Q16.16 half-life
	decay and Katz/Witten-Bell backoff.

===============================================================================
*/

#include "AAS.h"

struct aiNgramEntry_t
{
	uint64	key;			// (order << 60) | (r_prev2 << 40) | (r_prev1 << 20) | r_next
	uint32	weightQ16;		// Q16.16 decayed count
	uint32	lastUpdateTic;	// framenum
	int32	exitPortal;		// 32-bit portal index (0 = none / virtual cell)
	uint16	avgDwellTics;	// clamped 0..65535
	uint16	obsCount;		// clamped 0..65535
};
compile_time_assert( sizeof( aiNgramEntry_t ) == 24 );

static const int AI_NGRAM_RING_SIZE = 16;

struct aiNgramTarget_t
{
	static const int RING_SIZE = AI_NGRAM_RING_SIZE;

	int32	entityNumber;
	int32	spawnId;
	uint32	currentRegion;
	int32	enterTic;
	int32	pendingPortal;
	int32	lastSeenTic;
	int32	ringHead;
	int32	ringCount;
	uint32	ringRegion[RING_SIZE];
	int32	ringEnterTic[RING_SIZE];
	int32	ringExitPortal[RING_SIZE];
};

struct aiNgramPrediction_t
{
	uint32	regionId;		// predicted next cluster (> 0) or virtual 2048u cell ID
	uint32	probQ16;		// Q16.16 probability [0 .. 65536]
	int32	exitPortal;		// most-recent observed portal index (0 = none)
	uint16	avgDwellTics;	// expected dwell tics before leaving context
	uint16	obsCount;		// observation count at highest matching order
};

struct aiNgramLoopInfo_t
{
	bool	detected;
	int		cycleLen;		// 2..6 when detected, 0 otherwise
	int		repeats;		// number of consecutive cycle repetitions (>= 2)
	uint32	cycleRegions[6];
};

struct aiNgramIntercept_t
{
	int32	portalNum;		// AAS portal index (1..numPortals-1) or 0 in virtual-cell mode
	uint32	clusterId;		// predicted destination cluster or virtual cell ID
	idVec3	position;		// intercept point (portal AreaCenter or virtual cell center)
	uint32	scoreQ16;		// Q16.16 priority score
};

struct aiNgramContextCache_t
{
	uint32	updateRev;
	int32	evalTic;
	uint32	halfLifeTics;
	uint32	prev2;
	uint32	prev1;
	uint64	totalW3;
	uint64	totalW2;
	uint64	totalW1;
	uint32	num3;
	uint32	num2;
	uint32	lambda3Q16;
	uint32	lambda2Q16;
	bool	valid;
};

class idAITacticalNgram
{
public:
	static const int	MAX_ENTRIES = 2048;
	static const int	MAX_TARGETS = 16;
	static const int	RING_SIZE = AI_NGRAM_RING_SIZE;
	static const uint32	REGION_MASK = ( 1u << 20 ) - 1u;

						idAITacticalNgram();

	void				Clear();
	void				Tick( int framenum );

	// Observation intake (world-position or pre-resolved region ID)
	void				RecordObservation( int entityNumber, int spawnId, const idAAS* aas, const idVec3& pos, int framenum );
	void				RecordRegionObservation( int entityNumber, int spawnId, uint32 regionId, int exitPortal, int framenum );

	// Region & decay helpers (deterministic integer Q16.16 math)
	static uint32		VirtualCellId( const idVec3& pos );
	static idVec3		VirtualCellCenter( uint32 cellId, float z );
	static uint32		ResolveRegionId( const idAAS* aas, const idVec3& pos, int& outPortal );
	static uint64		MakeKey( uint32 order, uint32 r2, uint32 r1, uint32 rNext );
	static uint32		HalfLifeTics();
	static uint32		DecayWeightQ16( uint32 wQ16, uint32 dt, uint32 halfLifeTics );

	// 6-Method General Toolkit API
	int					PredictNextClusters( int targetEntNum, aiNgramPrediction_t* out, int maxOut, int currentTic = -1 ) const;
	int					PredictFromContext( uint32 prev2, uint32 prev1, aiNgramPrediction_t* out, int maxOut, int currentTic = -1 ) const;
	int					PredictTrajectory( int targetEntNum, int horizonSteps, aiNgramPrediction_t* outPath, int currentTic = -1 ) const;
	bool				DetectLoop( int targetEntNum, aiNgramLoopInfo_t& outLoop ) const;
	uint32				ScoreSearchCluster( int targetEntNum, uint32 regionId, int currentTic = -1 ) const;
	int					AssignInterceptPortals( int targetEntNum, const idAAS* aas, const idVec3& seekerPos, aiNgramIntercept_t* out, int maxOut, int currentTic = -1 ) const;
	int					PredictExitFromSound( const idAAS* aas, const idVec3& soundOrigin, int soundEntNum, aiNgramPrediction_t* out, int maxOut, int currentTic = -1 ) const;

	// Inspection & diagnostics
	uint32				GetUpdateRev() const { return updateRev; }
	int					GetPrimaryTargetEntityNum() const;
	uint32				GetTargetCurrentRegion( int targetEntNum ) const;
	const idAAS*		GetTrackedAAS() const { return trackedAas; }

#if !defined( ID_RETAIL )
	uint32				DebugGetEntryWeightQ16( uint64 key ) const;
	void				VerifyIntegrity() const;
#endif

private:
	static const int	MAX_PROBE = 16;
	static const uint32	ONE_Q16 = 65536u;

	aiNgramEntry_t		entries[MAX_ENTRIES];
	aiNgramTarget_t		targets[MAX_TARGETS];
	uint32				updateRev;
	const idAAS*		trackedAas;
	mutable aiNgramContextCache_t ctxCache;

	static uint32		DecayWeightStepQ16( uint32 wQ16, uint32 dt, uint32 halfLifeTics, uint32& outConsumedTics );

	static uint32		HashKey( uint64 key );
	const aiNgramEntry_t* FindEntry( uint64 key ) const;
	aiNgramEntry_t*		FindOrAllocEntry( uint64 key, uint32 evalTic, uint32 hlTics );
	void				UpsertEntry( uint64 key, int32 exitPortal, uint32 dwellTics, uint32 evalTic, uint32 hlTics );

	const aiNgramTarget_t* FindTarget( int targetEntNum ) const;
	aiNgramTarget_t*	FindOrAllocTarget( int entityNumber, int spawnId, int framenum );
	void				GetTargetContext( const aiNgramTarget_t* target, uint32& outPrev2, uint32& outPrev1 ) const;
	void				ComputeContextStats( uint32 prev2, uint32 prev1, int32 evalTic, uint32 hlTics, aiNgramContextCache_t& outStats ) const;
	uint32				ComputeBackoffProbQ16( const aiNgramContextCache_t& stats, uint32 w3, uint32 w2, uint32 w1 ) const;
};

#endif /* !__AI_TACTICAL_NGRAM_H__ */
