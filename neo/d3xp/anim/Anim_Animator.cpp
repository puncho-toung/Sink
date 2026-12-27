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

#include "precompiled.h"
#pragma hdrstop

#if !defined( DMAP )

#include "../Game_local.h"
#include "../gamesys/Schema.h"	//puncho - schema (P1-A1a): expands ANIMATOR_SCHEMA and the AF pose element lists
#include "Anim_Blend_local.h"
#include <atomic>
#include "AnimCensus.h"

// WP-U0 / WP-AD0: Zero-allocation animation CreateFrame & blend telemetry (lock-free; no mutexes).
// Writers: game thread, main thread (com_smp 0 / ModelTrace), and parallel front-end job threads
// (R_AddModels -> tr.frontEndJobList -> R_AddSingleModel -> ModelCallback -> CreateFrame).
// Readers/resetters: main/console thread (skinCensus -> AnimCensus_Print / AnimCensus_Reset while jobs are idle).
// Counters use relaxed std::atomic<uint64>; per-call blends accumulate in thread_local t_animFrameAcc;
// level-2 slots key on atomic uint32 declKey (0 = empty, modelDef->Index() + 1 = claimed) with name lookup only on print.

idCVar g_skinProfile( "g_skinProfile", "0", CVAR_GAME | CVAR_INTEGER, "animation CreateFrame telemetry: 0 = off, 1 = totals, 2 = per-model breakdown", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );

static const int ANIM_CENSUS_MODEL_SLOTS = 512;	// power of two; zero heap allocation

// First five entries are the disjoint CreateFrame outcomes; their sum is total calls.
enum animStat_t
{
	ANIM_STAT_SKIPPED = 0,
	ANIM_STAT_EARLY_SAME_TIME,
	ANIM_STAT_EARLY_STOPPED,
	ANIM_STAT_NO_ANIM,
	ANIM_STAT_BUILT,
	ANIM_STAT_TICKS,
	ANIM_STAT_BUILT_TICKS,
	ANIM_STAT_DECODE_TICKS,
	ANIM_STAT_BLEND_TICKS,
	ANIM_STAT_CONVERT_TICKS,
	ANIM_STAT_HIERARCHY_TICKS,
	ANIM_STAT_JOINTS,
	ANIM_STAT_AF_OR_MOD,
	ANIM_STAT_AF,
	ANIM_STAT_JOINT_MOD,
	ANIM_STAT_INTERP,
	ANIM_STAT_BACKLERP_ZERO,
	ANIM_STAT_BACKLERP_ONE,
	ANIM_STAT_EXPLICIT_SINGLE,
	ANIM_STAT_OVERFLOWS,
	ANIM_STAT_COUNT
};

enum animModelStat_t
{
	ANIM_MSTAT_CALLS = 0,
	ANIM_MSTAT_EARLY,
	ANIM_MSTAT_BUILT,
	ANIM_MSTAT_TICKS,
	ANIM_MSTAT_JOINTS,
	ANIM_MSTAT_AF_OR_MOD,
	ANIM_MSTAT_INTERP,
	ANIM_MSTAT_SINGLE,
	ANIM_MSTAT_COUNT
};

struct animModelSlot_t
{
	std::atomic<uint32>	declKey;	// 0 = empty, (uint32)modelDef->Index() + 1 = claimed
	std::atomic<uint64>	c[ ANIM_MSTAT_COUNT ];
};

struct animFrameAcc_t
{
	uint32	interpBlends;
	uint32	interpBacklerpZero;
	uint32	interpBacklerpOne;
	uint32	explicitSingleFrames;
	uint64	decodeTicks;
	uint64	blendTicks;
	uint64	convertTicks;
	uint64	hierarchyTicks;
};

static std::atomic<uint64>			s_animStats[ ANIM_STAT_COUNT ];
static animModelSlot_t				s_animModelTable[ ANIM_CENSUS_MODEL_SLOTS ];
static thread_local animFrameAcc_t*	t_animFrameAcc = NULL;

static ID_INLINE void AnimAdd( std::atomic<uint64>& dst, uint64 n )
{
	if( n != 0 ) { dst.fetch_add( n, std::memory_order_relaxed ); }
}

static ID_INLINE uint64 AnimLoad( const std::atomic<uint64>& src )
{
	return src.load( std::memory_order_relaxed );
}

static animModelSlot_t* AnimCensus_FindOrClaimModelSlot( uint32 key )
{
	const uint32 mask = ( uint32 )( ANIM_CENSUS_MODEL_SLOTS - 1 );
	const uint32 start = ( key * 2654435761u ) & mask;
	for( uint32 p = 0; p < ( uint32 )ANIM_CENSUS_MODEL_SLOTS; p++ )
	{
		animModelSlot_t& slot = s_animModelTable[ ( start + p ) & mask ];
		uint32 cur = slot.declKey.load( std::memory_order_relaxed );
		if( cur == key || ( cur == 0 && ( slot.declKey.compare_exchange_strong( cur, key, std::memory_order_relaxed ) || cur == key ) ) )
		{
			return &slot;
		}
	}
	AnimAdd( s_animStats[ ANIM_STAT_OVERFLOWS ], 1 );
	return NULL;
}

// Called from idMD5Anim::GetInterpolatedFrame (Anim.cpp) when g_skinProfile > 0;
// records only while a CreateFrame scope is open on this thread (ignores ANIM_CreateAnimFrame callers).
void AnimCensus_RecordInterpBlend( float backlerp )
{
	animFrameAcc_t* acc = t_animFrameAcc;
	if( acc == NULL ) { return; }
	acc->interpBlends++;
	if( backlerp <= 0.0f ) { acc->interpBacklerpZero++; }
	else if( backlerp >= 1.0f ) { acc->interpBacklerpOne++; }
}

// Called from idAnimBlend::BlendAnim (Anim_Channel.cpp) when g_skinProfile > 0.
void AnimCensus_RecordExplicitSingle()
{
	animFrameAcc_t* acc = t_animFrameAcc;
	if( acc == NULL ) { return; }
	acc->explicitSingleFrames++;
}

// Called from idMD5Anim::GetInterpolatedFrame / GetSingleFrame (Anim.cpp) when g_skinProfile > 0.
void AnimCensus_RecordDecodeTicks( uint64 ticks )
{
	animFrameAcc_t* acc = t_animFrameAcc;
	if( acc == NULL ) { return; }
	acc->decodeTicks += ticks;
}

struct animCreateFrameScope_t
{
	int				profileLevel;
	uint64			startTicks;
	animFrameAcc_t	acc;
	animFrameAcc_t*	prevAcc;
	uint32			declKey;
	int				numJoints;
	animStat_t		outcome;
	bool			hasAF;
	bool			hasJointMods;

	// With g_skinProfile 0, avoid touching Sys_GetClockTicks() and TLS.
	explicit animCreateFrameScope_t( int level ) :
		profileLevel( level ),
		startTicks( 0 ),
		acc{},
		prevAcc( NULL ),
		declKey( 0 ),
		numJoints( 0 ),
		outcome( ANIM_STAT_SKIPPED ),
		hasAF( false ),
		hasJointMods( false )
	{
		if( unlikely( level > 0 ) )
		{
			startTicks = ( uint64 )Sys_GetClockTicks();
			prevAcc = t_animFrameAcc;
			t_animFrameAcc = &acc;
		}
	}

	~animCreateFrameScope_t()
	{
		if( likely( profileLevel <= 0 ) ) { return; }
		t_animFrameAcc = prevAcc;
		const uint64 endTicks = ( uint64 )Sys_GetClockTicks();
		const uint64 elapsed = ( endTicks > startTicks ) ? ( endTicks - startTicks ) : 0;
		const bool isBuilt = ( outcome == ANIM_STAT_BUILT );
		const bool isAfOrMod = isBuilt && ( hasAF || hasJointMods );
		const uint64 jointsProduced = ( isBuilt && numJoints > 0 ) ? ( uint64 )numJoints : 0;

		AnimAdd( s_animStats[ outcome ], 1 );
		AnimAdd( s_animStats[ ANIM_STAT_TICKS ], elapsed );
		if( isBuilt )
		{
			AnimAdd( s_animStats[ ANIM_STAT_BUILT_TICKS ], elapsed );
			AnimAdd( s_animStats[ ANIM_STAT_DECODE_TICKS ], acc.decodeTicks );
			AnimAdd( s_animStats[ ANIM_STAT_BLEND_TICKS ], acc.blendTicks );
			AnimAdd( s_animStats[ ANIM_STAT_CONVERT_TICKS ], acc.convertTicks );
			AnimAdd( s_animStats[ ANIM_STAT_HIERARCHY_TICKS ], acc.hierarchyTicks );
			AnimAdd( s_animStats[ ANIM_STAT_JOINTS ], jointsProduced );
			AnimAdd( s_animStats[ ANIM_STAT_AF ], hasAF ? 1 : 0 );
			AnimAdd( s_animStats[ ANIM_STAT_JOINT_MOD ], hasJointMods ? 1 : 0 );
			AnimAdd( s_animStats[ ANIM_STAT_AF_OR_MOD ], isAfOrMod ? 1 : 0 );
		}
		AnimAdd( s_animStats[ ANIM_STAT_INTERP ], acc.interpBlends );
		AnimAdd( s_animStats[ ANIM_STAT_BACKLERP_ZERO ], acc.interpBacklerpZero );
		AnimAdd( s_animStats[ ANIM_STAT_BACKLERP_ONE ], acc.interpBacklerpOne );
		AnimAdd( s_animStats[ ANIM_STAT_EXPLICIT_SINGLE ], acc.explicitSingleFrames );

		if( profileLevel >= 2 && declKey != 0 )
		{
			animModelSlot_t* slot = AnimCensus_FindOrClaimModelSlot( declKey );
			if( slot != NULL )
			{
				AnimAdd( slot->c[ ANIM_MSTAT_CALLS ], 1 );
				AnimAdd( slot->c[ ANIM_MSTAT_TICKS ], elapsed );
				if( outcome == ANIM_STAT_EARLY_SAME_TIME || outcome == ANIM_STAT_EARLY_STOPPED )
				{
					AnimAdd( slot->c[ ANIM_MSTAT_EARLY ], 1 );
				}
				else if( isBuilt )
				{
					AnimAdd( slot->c[ ANIM_MSTAT_BUILT ], 1 );
					AnimAdd( slot->c[ ANIM_MSTAT_JOINTS ], jointsProduced );
					AnimAdd( slot->c[ ANIM_MSTAT_AF_OR_MOD ], isAfOrMod ? 1 : 0 );
				}
				AnimAdd( slot->c[ ANIM_MSTAT_INTERP ], acc.interpBlends );
				AnimAdd( slot->c[ ANIM_MSTAT_SINGLE ], acc.interpBacklerpZero + acc.interpBacklerpOne );
			}
		}
	}
};

void AnimCensus_Reset()
{
	for( int i = 0; i < ANIM_STAT_COUNT; i++ )
	{
		s_animStats[ i ].store( 0, std::memory_order_relaxed );
	}
	for( int i = 0; i < ANIM_CENSUS_MODEL_SLOTS; i++ )
	{
		s_animModelTable[ i ].declKey.store( 0, std::memory_order_relaxed );
		for( int j = 0; j < ANIM_MSTAT_COUNT; j++ )
		{
			s_animModelTable[ i ].c[ j ].store( 0, std::memory_order_relaxed );
		}
	}
}

void AnimCensus_Print()
{
	const int profileMode = g_skinProfile.GetInteger();
	uint64 s[ ANIM_STAT_COUNT ];
	for( int i = 0; i < ANIM_STAT_COUNT; i++ ) { s[ i ] = AnimLoad( s_animStats[ i ] ); }

	const uint64 earlyCurrent = s[ ANIM_STAT_EARLY_SAME_TIME ] + s[ ANIM_STAT_EARLY_STOPPED ];
	const uint64 calls = s[ ANIM_STAT_SKIPPED ] + earlyCurrent + s[ ANIM_STAT_NO_ANIM ] + s[ ANIM_STAT_BUILT ];
	common->Printf( "Animation CreateFrame (g_skinProfile=%d):\n", profileMode );
	if( calls == 0 )
	{
		common->Printf( "  note: no CreateFrame samples recorded yet (set g_skinProfile 1 or 2 and advance frames)\n" );
		return;
	}

	// On POSIX (Linux / macOS fallback) the first Sys_ClockTicksPerSecond() call calibrates via Sys_Sleep(1000);
	// on Win64 it reads QueryPerformanceFrequency with no sleep.
	const double ticksPerSec = Sys_ClockTicksPerSecond();
	const double tickToMs = ( ticksPerSec > 0.0 ) ? ( 1000.0 / ticksPerSec ) : 0.0;
	const double tickToUs = ( ticksPerSec > 0.0 ) ? ( 1000000.0 / ticksPerSec ) : 0.0;
	const uint64 built = s[ ANIM_STAT_BUILT ];
	const uint64 interp = s[ ANIM_STAT_INTERP ];
	const uint64 interpSingle = s[ ANIM_STAT_BACKLERP_ZERO ] + s[ ANIM_STAT_BACKLERP_ONE ];

	common->Printf( "  calls        : total %llu | built %llu | earlyCurrent %llu (%.2f%%: sameTime %llu, stopped %llu) | noAnim %llu | skipped %llu\n",
					( unsigned long long )calls, ( unsigned long long )built,
					( unsigned long long )earlyCurrent, 100.0 * ( double )earlyCurrent / ( double )calls,
					( unsigned long long )s[ ANIM_STAT_EARLY_SAME_TIME ], ( unsigned long long )s[ ANIM_STAT_EARLY_STOPPED ],
					( unsigned long long )s[ ANIM_STAT_NO_ANIM ], ( unsigned long long )s[ ANIM_STAT_SKIPPED ] );
	common->Printf( "  time         : total %llu ticks (%.3f ms) | built %llu ticks (%.3f ms) | avg/call %.3f us | avg/built %.3f us\n",
					( unsigned long long )s[ ANIM_STAT_TICKS ], ( double )s[ ANIM_STAT_TICKS ] * tickToMs,
					( unsigned long long )s[ ANIM_STAT_BUILT_TICKS ], ( double )s[ ANIM_STAT_BUILT_TICKS ] * tickToMs,
					( double )s[ ANIM_STAT_TICKS ] * tickToUs / ( double )calls,
					( built > 0 ) ? ( ( double )s[ ANIM_STAT_BUILT_TICKS ] * tickToUs / ( double )built ) : 0.0 );
	const uint64 builtTicks = s[ ANIM_STAT_BUILT_TICKS ];
	const double stagePct = ( builtTicks > 0 ) ? ( 100.0 / ( double )builtTicks ) : 0.0;
	common->Printf( "  stages       : decode %.3f ms (%.1f%%), blend+ch %.3f ms (%.1f%%), convert %.3f ms (%.1f%%), hier+mods %.3f ms (%.1f%%)\n",
					( double )s[ ANIM_STAT_DECODE_TICKS ] * tickToMs, ( double )s[ ANIM_STAT_DECODE_TICKS ] * stagePct,
					( double )s[ ANIM_STAT_BLEND_TICKS ] * tickToMs, ( double )s[ ANIM_STAT_BLEND_TICKS ] * stagePct,
					( double )s[ ANIM_STAT_CONVERT_TICKS ] * tickToMs, ( double )s[ ANIM_STAT_CONVERT_TICKS ] * stagePct,
					( double )s[ ANIM_STAT_HIERARCHY_TICKS ] * tickToMs, ( double )s[ ANIM_STAT_HIERARCHY_TICKS ] * stagePct );
	common->Printf( "  joints       : total %llu (avg %.1f/built) | afOrMod %llu/%llu (%.2f%%: af %llu, jointMod %llu)\n",
					( unsigned long long )s[ ANIM_STAT_JOINTS ], ( built > 0 ) ? ( ( double )s[ ANIM_STAT_JOINTS ] / ( double )built ) : 0.0,
					( unsigned long long )s[ ANIM_STAT_AF_OR_MOD ], ( unsigned long long )built,
					( built > 0 ) ? ( 100.0 * ( double )s[ ANIM_STAT_AF_OR_MOD ] / ( double )built ) : 0.0,
					( unsigned long long )s[ ANIM_STAT_AF ], ( unsigned long long )s[ ANIM_STAT_JOINT_MOD ] );
	common->Printf( "  blends       : interp %llu | singleFrame(backlerp<=0||>=1) %llu (%.2f%%: <=0 %llu, >=1 %llu) | explicitSingle %llu\n",
					( unsigned long long )interp, ( unsigned long long )interpSingle,
					( interp > 0 ) ? ( 100.0 * ( double )interpSingle / ( double )interp ) : 0.0,
					( unsigned long long )s[ ANIM_STAT_BACKLERP_ZERO ], ( unsigned long long )s[ ANIM_STAT_BACKLERP_ONE ],
					( unsigned long long )s[ ANIM_STAT_EXPLICIT_SINGLE ] );

	int order[ ANIM_CENSUS_MODEL_SLOTS ];
	uint32 sortKeys[ ANIM_CENSUS_MODEL_SLOTS ];
	uint64 sortTicks[ ANIM_CENSUS_MODEL_SLOTS ];
	int activeCount = 0;

	for( int i = 0; i < ANIM_CENSUS_MODEL_SLOTS; i++ )
	{
		const uint32 key = s_animModelTable[ i ].declKey.load( std::memory_order_relaxed );
		if( key != 0 && AnimLoad( s_animModelTable[ i ].c[ ANIM_MSTAT_CALLS ] ) > 0 )
		{
			order[ activeCount ] = i;
			sortKeys[ activeCount ] = key;
			sortTicks[ activeCount ] = AnimLoad( s_animModelTable[ i ].c[ ANIM_MSTAT_TICKS ] );
			activeCount++;
		}
	}

	if( activeCount == 0 )
	{
		common->Printf( "  perModel     : %s (table %d slots, overflows %llu)\n",
						( profileMode < 2 ) ? "disabled (set g_skinProfile 2)" : "0 models recorded",
						ANIM_CENSUS_MODEL_SLOTS, ( unsigned long long )s[ ANIM_STAT_OVERFLOWS ] );
		return;
	}

	for( int i = 1; i < activeCount; i++ )
	{
		const int idx = order[ i ];
		const uint32 k = sortKeys[ i ];
		const uint64 t = sortTicks[ i ];
		int j = i - 1;
		while( j >= 0 && sortTicks[ j ] < t )
		{
			order[ j + 1 ] = order[ j ];
			sortKeys[ j + 1 ] = sortKeys[ j ];
			sortTicks[ j + 1 ] = sortTicks[ j ];
			j--;
		}
		order[ j + 1 ] = idx;
		sortKeys[ j + 1 ] = k;
		sortTicks[ j + 1 ] = t;
	}

	const int numModelDecls = ( declManager != NULL ) ? declManager->GetNumDecls( DECL_MODELDEF ) : 0;
	common->Printf( "  perModel     : %d models (table %d slots, overflows %llu):\n",
					activeCount, ANIM_CENSUS_MODEL_SLOTS, ( unsigned long long )s[ ANIM_STAT_OVERFLOWS ] );
	for( int i = 0; i < activeCount; i++ )
	{
		const animModelSlot_t& slot = s_animModelTable[ order[ i ] ];
		const int declIdx = ( int )( sortKeys[ i ] - 1u );
		const char* modelName = "<unknown>";
		if( declIdx >= 0 && declIdx < numModelDecls )
		{
			const idDeclModelDef* def = static_cast<const idDeclModelDef*>( declManager->DeclByIndex( DECL_MODELDEF, declIdx, false ) );
			if( def != NULL )
			{
				const char* meshName = def->GetModelName();
				modelName = ( meshName != NULL && meshName[ 0 ] != '\0' ) ? meshName : def->GetName();
			}
		}
		const uint64 mInterp = AnimLoad( slot.c[ ANIM_MSTAT_INTERP ] );
		const uint64 mSingle = AnimLoad( slot.c[ ANIM_MSTAT_SINGLE ] );
		common->Printf( "    %-48s calls %6llu early %6llu built %6llu %8.3f ms joints %8llu afMod %5llu single %llu/%llu (%5.1f%%)\n",
						modelName,
						( unsigned long long )AnimLoad( slot.c[ ANIM_MSTAT_CALLS ] ),
						( unsigned long long )AnimLoad( slot.c[ ANIM_MSTAT_EARLY ] ),
						( unsigned long long )AnimLoad( slot.c[ ANIM_MSTAT_BUILT ] ),
						( double )sortTicks[ i ] * tickToMs,
						( unsigned long long )AnimLoad( slot.c[ ANIM_MSTAT_JOINTS ] ),
						( unsigned long long )AnimLoad( slot.c[ ANIM_MSTAT_AF_OR_MOD ] ),
						( unsigned long long )mSingle, ( unsigned long long )mInterp,
						( mInterp > 0 ) ? ( 100.0 * ( double )mSingle / ( double )mInterp ) : 0.0 );
	}
}

/***********************************************************************

	WP-F1: Monotonic Pose Version Allocator

***********************************************************************/

uint64 Anim_AllocPoseVersion()
{
	static std::atomic<uint64> g_nextPoseVersion{ 1 };
	uint64 v = g_nextPoseVersion.fetch_add( 1, std::memory_order_relaxed );
	while( unlikely( v == 0 ) )
	{
		v = g_nextPoseVersion.fetch_add( 1, std::memory_order_relaxed );
	}
	return v;
}

/***********************************************************************

	idAnimator

***********************************************************************/

/*
=====================
idAnimator::idAnimator
=====================
*/
idAnimator::idAnimator() :
	poseVersion( 0 )
{
	int	i, j;

	modelDef				= NULL;
	entity					= NULL;
	numJoints				= 0;
	joints					= NULL;
	lastTransformTime		= -1;
	stoppedAnimatingUpdate	= false;
	removeOriginOffset		= false;
	forceUpdate				= false;

	frameBounds.Clear();

	AFPoseJoints.SetGranularity( 1 );
	AFPoseJointMods.SetGranularity( 1 );
	AFPoseJointFrame.SetGranularity( 1 );

	ClearAFPose();

	for( i = ANIMCHANNEL_ALL; i < ANIM_NumAnimChannels; i++ )
	{
		for( j = 0; j < ANIM_MaxAnimsPerChannel; j++ )
		{
			channels[ i ][ j ].Reset( NULL );
		}
	}
}

/*
=====================
idAnimator::~idAnimator
=====================
*/
idAnimator::~idAnimator()
{
	FreeData();
}

/*
=====================
idAnimator::Allocated
=====================
*/
size_t idAnimator::Allocated() const
{
	size_t	size;

	size = jointMods.Allocated() + numJoints * sizeof( joints[0] ) + jointMods.Num() * sizeof( jointMods[ 0 ] ) + AFPoseJointMods.Allocated() + AFPoseJointFrame.Allocated() + AFPoseJoints.Allocated();

	return size;
}

//puncho start - schema (P1-A1a): the element lists of idAnimator's two struct lists, and their element functions
#define AFPOSEJOINTMOD_SCHEMA( X, s ) \
	X( s, mod,		ENUM,	S,	RAW,	0,	SCHEMA_STOCK,	NOKEY,	NODEF,	NOEDIT,	OBJ ) \
	X( s, axis,		MAT3,	S,	RAW,	0,	SCHEMA_STOCK,	NOKEY,	NODEF,	NOEDIT,	OBJ ) \
	X( s, origin,	VEC3,	S,	RAW,	0,	SCHEMA_STOCK,	NOKEY,	NODEF,	NOEDIT,	OBJ )
#define JOINTQUAT_SCHEMA( X, s ) \
	X( s, q,		QUAT,	S,	RAW,	0,	SCHEMA_STOCK,	NOKEY,	NODEF,	NOEDIT,	OBJ ) \
	X( s, t,		VEC3,	S,	RAW,	0,	SCHEMA_STOCK,	NOKEY,	NODEF,	NOEDIT,	OBJ )
SCHEMA_STRUCT_FUNCTIONS( AFPoseJointMod, idAFPoseJointMod, AFPOSEJOINTMOD_SCHEMA )
SCHEMA_STRUCT_FUNCTIONS( JointQuat, idJointQuat, JOINTQUAT_SCHEMA )
//puncho end

/*
=====================
idAnimator::Save

archives object for save game file
=====================
*/
void idAnimator::Save( idSaveGame* savefile ) const
{
	ANIMATOR_SCHEMA( SCHEMA_SAVE, ( *this ) )	//puncho - schema (P1-A1a): the list is in Anim.h
}

/*
=====================
idAnimator::Restore

unarchives object from save game file
=====================
*/
void idAnimator::Restore( idRestoreGame* savefile )
{
	//puncho - schema (P1-A1a): the stock restore set the AF pose lists' granularity of 1 again; the constructor has
	ANIMATOR_SCHEMA( SCHEMA_RESTORE, ( *this ) )
	if( joints != NULL && numJoints > 0 )
	{
		poseVersion.store( Anim_AllocPoseVersion(), std::memory_order_release );
	}
	else
	{
		poseVersion.store( 0, std::memory_order_release );
	}
}

//puncho start - schema (P1-A1a): the hatches (K8), the stock code at its place in the list
/*
=====================
idAnimator::SaveJointMods
=====================
*/
void idAnimator::SaveJointMods( idSaveGame* savefile ) const
{
	savefile->WriteInt( jointMods.Num() );
	for( int i = 0; i < jointMods.Num(); i++ )
	{
		savefile->WriteInt( jointMods[ i ]->jointnum );
		savefile->WriteMat3( jointMods[ i ]->mat );
		savefile->WriteVec3( jointMods[ i ]->pos );
		savefile->WriteInt( ( int& )jointMods[ i ]->transform_pos );
		savefile->WriteInt( ( int& )jointMods[ i ]->transform_axis );
	}
}

/*
=====================
idAnimator::RestoreJointMods
=====================
*/
void idAnimator::RestoreJointMods( idRestoreGame* savefile )
{
	int num;

	savefile->ReadInt( num );
	jointMods.SetNum( num );
	for( int i = 0; i < num; i++ )
	{
		jointMods[ i ] = new( TAG_ANIM ) jointMod_t;
		savefile->ReadInt( ( int& )jointMods[ i ]->jointnum );
		savefile->ReadMat3( jointMods[ i ]->mat );
		savefile->ReadVec3( jointMods[ i ]->pos );
		savefile->ReadInt( ( int& )jointMods[ i ]->transform_pos );
		savefile->ReadInt( ( int& )jointMods[ i ]->transform_axis );
	}
}

/*
=====================
idAnimator::SaveJoints
=====================
*/
void idAnimator::SaveJoints( idSaveGame* savefile ) const
{
	if( numJoints <= 0 )
	{
		return;
	}
	// idJointMat is 12 contiguous floats (assert_sizeof( idJointMat, 4*3*4 ) in JointTransform.h)
	savefile->WriteBigFloatArray( joints[0].ToFloatPtr(), numJoints * 12 );
}

/*
=====================
idAnimator::RestoreJoints
=====================
*/
void idAnimator::RestoreJoints( idRestoreGame* savefile )
{
	joints = ( idJointMat* ) Mem_Alloc16( SIMD_ROUND_JOINTS( numJoints ) * sizeof( joints[0] ), TAG_JOINTMAT );
	for( int i = 0; i < numJoints; i++ )
	{
		float* data = joints[i].ToFloatPtr();
		for( int j = 0; j < 12; j++ )
		{
			savefile->ReadFloat( data[j] );
		}
	}
	SIMD_INIT_LAST_JOINT( joints, numJoints );
}

/*
=====================
idAnimator::SaveChannels
=====================
*/
void idAnimator::SaveChannels( idSaveGame* savefile ) const
{
	for( int i = ANIMCHANNEL_ALL; i < ANIM_NumAnimChannels; i++ )
	{
		for( int j = 0; j < ANIM_MaxAnimsPerChannel; j++ )
		{
			channels[ i ][ j ].Save( savefile );
		}
	}
}

/*
=====================
idAnimator::RestoreChannels
=====================
*/
void idAnimator::RestoreChannels( idRestoreGame* savefile )
{
	for( int i = ANIMCHANNEL_ALL; i < ANIM_NumAnimChannels; i++ )
	{
		for( int j = 0; j < ANIM_MaxAnimsPerChannel; j++ )
		{
			channels[ i ][ j ].Restore( savefile, modelDef );
		}
	}
}
//puncho end

/*
=====================
idAnimator::FreeData
=====================
*/
void idAnimator::FreeData()
{
	int	i, j;

	if( entity )
	{
		entity->BecomeInactive( TH_ANIMATE );
	}

	for( i = ANIMCHANNEL_ALL; i < ANIM_NumAnimChannels; i++ )
	{
		for( j = 0; j < ANIM_MaxAnimsPerChannel; j++ )
		{
			channels[ i ][ j ].Reset( NULL );
		}
	}

	jointMods.DeleteContents( true );

	Mem_Free16( joints );
	joints = NULL;
	numJoints = 0;
	poseVersion.store( 0, std::memory_order_release );

	modelDef = NULL;

	ForceUpdate();
}

/*
=====================
idAnimator::BumpPoseVersion
=====================
*/
void idAnimator::BumpPoseVersion()
{
	if( joints != NULL && numJoints > 0 )
	{
		poseVersion.store( Anim_AllocPoseVersion(), std::memory_order_release );
	}
	else
	{
		poseVersion.store( 0, std::memory_order_release );
	}
}

/*
=====================
idAnimator::GetPoseSortKey
=====================
*/
uint32 idAnimator::GetPoseSortKey() const
{
	if( modelDef == NULL )
	{
		return 0u;
	}
	const int defIndex = modelDef->Index();
	if( defIndex < 0 )
	{
		return 0u;
	}
	int primaryAnim = channels[ ANIMCHANNEL_ALL ][ 0 ].AnimNum();
	if( primaryAnim <= 0 )
	{
		primaryAnim = channels[ ANIMCHANNEL_LEGS ][ 0 ].AnimNum();
	}
	if( primaryAnim <= 0 )
	{
		for( int c = ANIMCHANNEL_TORSO; c < ANIM_NumAnimChannels; c++ )
		{
			const int animNum = channels[ c ][ 0 ].AnimNum();
			if( animNum > 0 )
			{
				primaryAnim = animNum;
				break;
			}
		}
	}
	if( primaryAnim < 0 )
	{
		primaryAnim = 0;
	}
	uint32 hi = ( uint32 )( defIndex + 1 ) & 0xFFFFu;
	if( hi == 0u )
	{
		hi = 1u;
	}
	return ( hi << 16 ) | ( ( uint32 )primaryAnim & 0xFFFFu );
}

/*
=====================
idAnimator::PushAnims
=====================
*/
void idAnimator::PushAnims( int channelNum, int currentTime, int blendTime )
{
	int			i;
	idAnimBlend* channel;

	channel = channels[ channelNum ];
	if( ( channel[ 0 ].GetWeight( currentTime ) == 0.0 ) || ( channel[ 0 ].starttime == currentTime ) )
	{
		return;
	}

	for( i = ANIM_MaxAnimsPerChannel - 1; i > 0; i-- )
	{
		channel[ i ] = channel[ i - 1 ];
	}

	channel[ 0 ].Reset( modelDef );
	channel[ 1 ].Clear( currentTime, blendTime );
	ForceUpdate();
}

/*
=====================
idAnimator::SetModel
=====================
*/
idRenderModel* idAnimator::SetModel( const char* modelname )
{
	int i, j;

	FreeData();

	// check if we're just clearing the model
	if( !modelname || !*modelname )
	{
		return NULL;
	}

	modelDef = static_cast<const idDeclModelDef*>( declManager->FindType( DECL_MODELDEF, modelname, false ) );
	if( !modelDef )
	{
		return NULL;
	}

	idRenderModel* renderModel = modelDef->ModelHandle();
	if( !renderModel )
	{
		modelDef = NULL;
		return NULL;
	}

	// make sure model hasn't been purged
	modelDef->Touch();

	modelDef->SetupJoints( &numJoints, &joints, frameBounds, removeOriginOffset );
	modelDef->ModelHandle()->Reset();

	if( joints != NULL && numJoints > 0 )
	{
		poseVersion.store( Anim_AllocPoseVersion(), std::memory_order_release );
	}
	else
	{
		poseVersion.store( 0, std::memory_order_release );
	}

	// set the modelDef on all channels
	for( i = ANIMCHANNEL_ALL; i < ANIM_NumAnimChannels; i++ )
	{
		for( j = 0; j < ANIM_MaxAnimsPerChannel; j++ )
		{
			channels[ i ][ j ].Reset( modelDef );
		}
	}

	return modelDef->ModelHandle();
}

/*
=====================
idAnimator::Size
=====================
*/
size_t idAnimator::Size() const
{
	return sizeof( *this ) + Allocated();
}

/*
=====================
idAnimator::SetEntity
=====================
*/
void idAnimator::SetEntity( idEntity* ent )
{
	entity = ent;
}

/*
=====================
idAnimator::GetEntity
=====================
*/
idEntity* idAnimator::GetEntity() const
{
	return entity;
}

/*
=====================
idAnimator::RemoveOriginOffset
=====================
*/
void idAnimator::RemoveOriginOffset( bool remove )
{
	if( removeOriginOffset != remove )
	{
		removeOriginOffset = remove;
		ForceUpdate();
	}
}

/*
=====================
idAnimator::RemoveOrigin
=====================
*/
bool idAnimator::RemoveOrigin() const
{
	return removeOriginOffset;
}

/*
=====================
idAnimator::GetJointList
=====================
*/
void idAnimator::GetJointList( const char* jointnames, idList<jointHandle_t>& jointList ) const
{
	if( modelDef )
	{
		modelDef->GetJointList( jointnames, jointList );
	}
}

/*
=====================
idAnimator::NumAnims
=====================
*/
int	idAnimator::NumAnims() const
{
	if( !modelDef )
	{
		return 0;
	}

	return modelDef->NumAnims();
}

/*
=====================
idAnimator::GetAnim
=====================
*/
const idAnim* idAnimator::GetAnim( int index ) const
{
	if( !modelDef )
	{
		return NULL;
	}

	return modelDef->GetAnim( index );
}

/*
=====================
idAnimator::GetAnim
=====================
*/
int idAnimator::GetAnim( const char* name ) const
{
	if( !modelDef )
	{
		return 0;
	}

	return modelDef->GetAnim( name );
}

/*
=====================
idAnimator::HasAnim
=====================
*/
bool idAnimator::HasAnim( const char* name ) const
{
	if( !modelDef )
	{
		return false;
	}

	return modelDef->HasAnim( name );
}

/*
=====================
idAnimator::NumJoints
=====================
*/
int	idAnimator::NumJoints() const
{
	return numJoints;
}

/*
=====================
idAnimator::ModelHandle
=====================
*/
idRenderModel* idAnimator::ModelHandle() const
{
	if( !modelDef )
	{
		return NULL;
	}

	return modelDef->ModelHandle();
}

/*
=====================
idAnimator::ModelDef
=====================
*/
const idDeclModelDef* idAnimator::ModelDef() const
{
	return modelDef;
}

/*
=====================
idAnimator::CurrentAnim
=====================
*/
idAnimBlend* idAnimator::CurrentAnim( int channelNum )
{
	if( ( channelNum < 0 ) || ( channelNum >= ANIM_NumAnimChannels ) )
	{
		gameLocal.Error( "idAnimator::CurrentAnim : channel out of range" );
		return NULL;
	}

	return &channels[ channelNum ][ 0 ];
}

/*
=====================
idAnimator::Clear
=====================
*/
void idAnimator::Clear( int channelNum, int currentTime, int cleartime )
{
	int			i;
	idAnimBlend*	blend;

	if( ( channelNum < 0 ) || ( channelNum >= ANIM_NumAnimChannels ) )
	{
		gameLocal.Error( "idAnimator::Clear : channel out of range" );
		return;
	}

	blend = channels[ channelNum ];
	for( i = 0; i < ANIM_MaxAnimsPerChannel; i++, blend++ )
	{
		blend->Clear( currentTime, cleartime );
	}
	ForceUpdate();
}

/*
=====================
idAnimator::SetFrame
=====================
*/
void idAnimator::SetFrame( int channelNum, int animNum, int frame, int currentTime, int blendTime )
{
	if( ( channelNum < 0 ) || ( channelNum >= ANIM_NumAnimChannels ) )
	{
		gameLocal.Error( "idAnimator::SetFrame : channel out of range" );
	}

	if( !modelDef || !modelDef->GetAnim( animNum ) )
	{
		return;
	}

	PushAnims( channelNum, currentTime, blendTime );
	channels[ channelNum ][ 0 ].SetFrame( modelDef, animNum, frame, currentTime, blendTime );
	ForceUpdate();
	if( entity )
	{
		entity->BecomeActive( TH_ANIMATE );
	}
}

/*
=====================
idAnimator::CycleAnim
=====================
*/
void idAnimator::CycleAnim( int channelNum, int animNum, int currentTime, int blendTime )
{
	if( ( channelNum < 0 ) || ( channelNum >= ANIM_NumAnimChannels ) )
	{
		gameLocal.Error( "idAnimator::CycleAnim : channel out of range" );
	}

	if( !modelDef || !modelDef->GetAnim( animNum ) )
	{
		return;
	}

	PushAnims( channelNum, currentTime, blendTime );
	channels[ channelNum ][ 0 ].CycleAnim( modelDef, animNum, currentTime, blendTime );
	ForceUpdate();
	if( entity )
	{
		entity->BecomeActive( TH_ANIMATE );
	}
}

/*
=====================
idAnimator::PlayAnim
=====================
*/
void idAnimator::PlayAnim( int channelNum, int animNum, int currentTime, int blendTime )
{
	if( ( channelNum < 0 ) || ( channelNum >= ANIM_NumAnimChannels ) )
	{
		gameLocal.Error( "idAnimator::PlayAnim : channel out of range" );
	}

	if( !modelDef || !modelDef->GetAnim( animNum ) )
	{
		return;
	}

	PushAnims( channelNum, currentTime, blendTime );
	channels[ channelNum ][ 0 ].PlayAnim( modelDef, animNum, currentTime, blendTime );
	ForceUpdate();
	if( entity )
	{
		entity->BecomeActive( TH_ANIMATE );
	}
}

/*
=====================
idAnimator::SyncAnimChannels
=====================
*/
void idAnimator::SyncAnimChannels( int channelNum, int fromChannelNum, int currentTime, int blendTime )
{
	if( ( channelNum < 0 ) || ( channelNum >= ANIM_NumAnimChannels ) || ( fromChannelNum < 0 ) || ( fromChannelNum >= ANIM_NumAnimChannels ) )
	{
		gameLocal.Error( "idAnimator::SyncToChannel : channel out of range" );
		return;
	}

	idAnimBlend& fromBlend = channels[ fromChannelNum ][ 0 ];
	idAnimBlend& toBlend = channels[ channelNum ][ 0 ];

	float weight = fromBlend.blendEndValue;
	if( ( fromBlend.Anim() != toBlend.Anim() ) || ( fromBlend.GetStartTime() != toBlend.GetStartTime() ) || ( fromBlend.GetEndTime() != toBlend.GetEndTime() ) )
	{
		PushAnims( channelNum, currentTime, blendTime );
		toBlend = fromBlend;
		toBlend.blendStartValue = 0.0f;
		toBlend.blendEndValue = 0.0f;
	}
	toBlend.SetWeight( weight, currentTime - 1, blendTime );
	ForceUpdate();

	// disable framecommands on the current channel so that commands aren't called twice
	toBlend.AllowFrameCommands( false );

	if( entity )
	{
		entity->BecomeActive( TH_ANIMATE );
	}
}

/*
=====================
idAnimator::SetJointPos
=====================
*/
void idAnimator::SetJointPos( jointHandle_t jointnum, jointModTransform_t transform_type, const idVec3& pos )
{
	int i;
	jointMod_t* jointMod;

	if( !modelDef || !modelDef->ModelHandle() || ( jointnum < 0 ) || ( jointnum >= numJoints ) )
	{
		return;
	}

	jointMod = NULL;
	for( i = 0; i < jointMods.Num(); i++ )
	{
		if( jointMods[ i ]->jointnum == jointnum )
		{
			jointMod = jointMods[ i ];
			break;
		}
		else if( jointMods[ i ]->jointnum > jointnum )
		{
			break;
		}
	}

	if( !jointMod )
	{
		jointMod = new( TAG_ANIM ) jointMod_t;
		jointMod->jointnum = jointnum;
		jointMod->mat.Identity();
		jointMod->transform_axis = JOINTMOD_NONE;
		jointMods.Insert( jointMod, i );
	}
	else if( jointMod->transform_pos == transform_type && memcmp( &jointMod->pos, &pos, sizeof( idVec3 ) ) == 0 )
	{
		return;
	}

	jointMod->pos = pos;
	jointMod->transform_pos = transform_type;

	if( entity )
	{
		entity->BecomeActive( TH_ANIMATE );
	}
	ForceUpdate();
}

/*
=====================
idAnimator::SetJointAxis
=====================
*/
void idAnimator::SetJointAxis( jointHandle_t jointnum, jointModTransform_t transform_type, const idMat3& mat )
{
	int i;
	jointMod_t* jointMod;

	if( !modelDef || !modelDef->ModelHandle() || ( jointnum < 0 ) || ( jointnum >= numJoints ) )
	{
		return;
	}

	jointMod = NULL;
	for( i = 0; i < jointMods.Num(); i++ )
	{
		if( jointMods[ i ]->jointnum == jointnum )
		{
			jointMod = jointMods[ i ];
			break;
		}
		else if( jointMods[ i ]->jointnum > jointnum )
		{
			break;
		}
	}

	if( !jointMod )
	{
		jointMod = new( TAG_ANIM ) jointMod_t;
		jointMod->jointnum = jointnum;
		jointMod->pos.Zero();
		jointMod->transform_pos = JOINTMOD_NONE;
		jointMods.Insert( jointMod, i );
	}
	else if( jointMod->transform_axis == transform_type && memcmp( &jointMod->mat, &mat, sizeof( idMat3 ) ) == 0 )
	{
		return;
	}

	jointMod->mat = mat;
	jointMod->transform_axis = transform_type;

	if( entity )
	{
		entity->BecomeActive( TH_ANIMATE );
	}
	ForceUpdate();
}

/*
=====================
idAnimator::ClearJoint
=====================
*/
void idAnimator::ClearJoint( jointHandle_t jointnum )
{
	int i;

	if( !modelDef || !modelDef->ModelHandle() || ( jointnum < 0 ) || ( jointnum >= numJoints ) )
	{
		return;
	}

	for( i = 0; i < jointMods.Num(); i++ )
	{
		if( jointMods[ i ]->jointnum == jointnum )
		{
			delete jointMods[ i ];
			jointMods.RemoveIndex( i );
			ForceUpdate();
			break;
		}
		else if( jointMods[ i ]->jointnum > jointnum )
		{
			break;
		}
	}
}

/*
=====================
idAnimator::ClearAllJoints
=====================
*/
void idAnimator::ClearAllJoints()
{
	if( jointMods.Num() )
	{
		ForceUpdate();
	}
	jointMods.DeleteContents( true );
}

/*
=====================
idAnimator::ClearAllAnims
=====================
*/
void idAnimator::ClearAllAnims( int currentTime, int cleartime )
{
	int	i;

	for( i = 0; i < ANIM_NumAnimChannels; i++ )
	{
		Clear( i, currentTime, cleartime );
	}

	ClearAFPose();
	ForceUpdate();
}

/*
====================
idAnimator::GetDelta
====================
*/
void idAnimator::GetDelta( int fromtime, int totime, idVec3& delta ) const
{
	int					i;
	const idAnimBlend*	blend;
	float				blendWeight;

	if( !modelDef || !modelDef->ModelHandle() || ( fromtime == totime ) )
	{
		delta.Zero();
		return;
	}

	delta.Zero();
	blendWeight = 0.0f;

	blend = channels[ ANIMCHANNEL_ALL ];
	for( i = 0; i < ANIM_MaxAnimsPerChannel; i++, blend++ )
	{
		blend->BlendDelta( fromtime, totime, delta, blendWeight );
	}

	if( modelDef->Joints()[ 0 ].channel )
	{
		blend = channels[ modelDef->Joints()[ 0 ].channel ];
		for( i = 0; i < ANIM_MaxAnimsPerChannel; i++, blend++ )
		{
			blend->BlendDelta( fromtime, totime, delta, blendWeight );
		}
	}
}

/*
====================
idAnimator::GetDeltaRotation
====================
*/
bool idAnimator::GetDeltaRotation( int fromtime, int totime, idMat3& delta ) const
{
	int					i;
	const idAnimBlend*	blend;
	float				blendWeight;
	idQuat				q;

	if( !modelDef || !modelDef->ModelHandle() || ( fromtime == totime ) )
	{
		delta.Identity();
		return false;
	}

	q.Set( 0.0f, 0.0f, 0.0f, 1.0f );
	blendWeight = 0.0f;

	blend = channels[ ANIMCHANNEL_ALL ];
	for( i = 0; i < ANIM_MaxAnimsPerChannel; i++, blend++ )
	{
		blend->BlendDeltaRotation( fromtime, totime, q, blendWeight );
	}

	if( modelDef->Joints()[ 0 ].channel )
	{
		blend = channels[ modelDef->Joints()[ 0 ].channel ];
		for( i = 0; i < ANIM_MaxAnimsPerChannel; i++, blend++ )
		{
			blend->BlendDeltaRotation( fromtime, totime, q, blendWeight );
		}
	}

	if( blendWeight > 0.0f )
	{
		delta = q.ToMat3();
		return true;
	}
	else
	{
		delta.Identity();
		return false;
	}
}

/*
====================
idAnimator::GetOrigin
====================
*/
void idAnimator::GetOrigin( int currentTime, idVec3& pos ) const
{
	int					i;
	const idAnimBlend*	blend;
	float				blendWeight;

	if( !modelDef || !modelDef->ModelHandle() )
	{
		pos.Zero();
		return;
	}

	pos.Zero();
	blendWeight = 0.0f;

	blend = channels[ ANIMCHANNEL_ALL ];
	for( i = 0; i < ANIM_MaxAnimsPerChannel; i++, blend++ )
	{
		blend->BlendOrigin( currentTime, pos, blendWeight, removeOriginOffset );
	}

	if( modelDef->Joints()[ 0 ].channel )
	{
		blend = channels[ modelDef->Joints()[ 0 ].channel ];
		for( i = 0; i < ANIM_MaxAnimsPerChannel; i++, blend++ )
		{
			blend->BlendOrigin( currentTime, pos, blendWeight, removeOriginOffset );
		}
	}

	pos += modelDef->GetVisualOffset();
}

/*
====================
idAnimator::GetBounds
====================
*/
bool idAnimator::GetBounds( int currentTime, idBounds& bounds )
{
	int					i, j;
	const idAnimBlend*	blend;
	int					count;

	if( !modelDef || !modelDef->ModelHandle() )
	{
		return false;
	}

	if( AFPoseJoints.Num() )
	{
		bounds = AFPoseBounds;
		count = 1;
	}
	else
	{
		bounds.Clear();
		count = 0;
	}

	blend = channels[ 0 ];
	for( i = ANIMCHANNEL_ALL; i < ANIM_NumAnimChannels; i++ )
	{
		for( j = 0; j < ANIM_MaxAnimsPerChannel; j++, blend++ )
		{
			if( blend->AddBounds( currentTime, bounds, removeOriginOffset ) )
			{
				count++;
			}
		}
	}

	if( !count )
	{
		if( !frameBounds.IsCleared() )
		{
			bounds = frameBounds;
			return true;
		}
		else
		{
			bounds.Zero();
			return false;
		}
	}

	bounds.TranslateSelf( modelDef->GetVisualOffset() );

	if( g_debugBounds.GetBool() )
	{
		if( bounds[1][0] - bounds[0][0] > 2048 || bounds[1][1] - bounds[0][1] > 2048 )
		{
			if( entity )
			{
				gameLocal.Warning( "big frameBounds on entity '%s' with model '%s': %f,%f", entity->name.c_str(), modelDef->ModelHandle()->Name(), bounds[1][0] - bounds[0][0], bounds[1][1] - bounds[0][1] );
			}
			else
			{
				gameLocal.Warning( "big frameBounds on model '%s': %f,%f", modelDef->ModelHandle()->Name(), bounds[1][0] - bounds[0][0], bounds[1][1] - bounds[0][1] );
			}
		}
	}

	frameBounds = bounds;

	return true;
}

/*
=====================
idAnimator::InitAFPose
=====================
*/
void idAnimator::InitAFPose()
{

	if( !modelDef )
	{
		return;
	}

	AFPoseJoints.SetNum( modelDef->Joints().Num() );
	AFPoseJoints.SetNum( 0 );
	AFPoseJointMods.SetNum( modelDef->Joints().Num() );
	AFPoseJointFrame.SetNum( modelDef->Joints().Num() );
}

/*
=====================
idAnimator::SetAFPoseJointMod
=====================
*/
void idAnimator::SetAFPoseJointMod( const jointHandle_t jointNum, const AFJointModType_t mod, const idMat3& axis, const idVec3& origin )
{
	AFPoseJointMods[jointNum].mod = mod;
	AFPoseJointMods[jointNum].axis = axis;
	AFPoseJointMods[jointNum].origin = origin;

	int index = idBinSearch_GreaterEqual<int>( AFPoseJoints.Ptr(), AFPoseJoints.Num(), jointNum );
	if( index >= AFPoseJoints.Num() || jointNum != AFPoseJoints[index] )
	{
		AFPoseJoints.Insert( jointNum, index );
	}
	BumpPoseVersion();
}

/*
=====================
idAnimator::FinishAFPose
=====================
*/
void idAnimator::FinishAFPose( int animNum, const idBounds& bounds, const int time )
{
	int					i, j;
	int					numJoints;
	int					parentNum;
	int					jointMod;
	int					jointNum;
	const int* 			jointParent;

	if( !modelDef )
	{
		return;
	}

	const idAnim* anim = modelDef->GetAnim( animNum );
	if( !anim )
	{
		return;
	}

	numJoints = modelDef->Joints().Num();
	if( !numJoints )
	{
		return;
	}

	idRenderModel*		md5 = modelDef->ModelHandle();
	const idMD5Anim*		md5anim = anim->MD5Anim( 0 );

	if( numJoints != md5anim->NumJoints() )
	{
		gameLocal.Warning( "Model '%s' has different # of joints than anim '%s'", md5->Name(), md5anim->Name() );
		return;
	}

	idJointQuat* jointFrame = ( idJointQuat* )_alloca16( numJoints * sizeof( *jointFrame ) );
	md5anim->GetSingleFrame( 0, jointFrame, modelDef->GetChannelJoints( ANIMCHANNEL_ALL ), modelDef->NumJointsOnChannel( ANIMCHANNEL_ALL ) );

	if( removeOriginOffset )
	{
#ifdef VELOCITY_MOVE
		jointFrame[ 0 ].t.x = 0.0f;
#else
		jointFrame[ 0 ].t.Zero();
#endif
	}

	idJointMat* joints = ( idJointMat* )_alloca16( numJoints * sizeof( *joints ) );

	// convert the joint quaternions to joint matrices
	SIMDProcessor->ConvertJointQuatsToJointMats( joints, jointFrame, numJoints );

	// first joint is always root of entire hierarchy (scan cleanly past any <= 0 entries)
	for( j = 0; j < AFPoseJoints.Num() && AFPoseJoints[j] <= 0; j++ )
	{
		if( AFPoseJoints[j] != 0 )
		{
			continue;
		}
		switch( AFPoseJointMods[0].mod )
		{
			case AF_JOINTMOD_AXIS:
			{
				joints[0].SetRotation( AFPoseJointMods[0].axis );
				break;
			}
			case AF_JOINTMOD_ORIGIN:
			{
				joints[0].SetTranslation( AFPoseJointMods[0].origin );
				break;
			}
			case AF_JOINTMOD_BOTH:
			{
				joints[0].SetRotation( AFPoseJointMods[0].axis );
				joints[0].SetTranslation( AFPoseJointMods[0].origin );
				break;
			}
		}
	}

	// pointer to joint info
	jointParent = modelDef->JointParents();

	// transform the child joints
	for( i = 1; j < AFPoseJoints.Num(); j++, i++ )
	{
		jointMod = AFPoseJoints[j];

		// transform any joints preceding the joint modifier
		SIMDProcessor->TransformJoints( joints, jointParent, i, jointMod - 1 );
		i = jointMod;

		parentNum = jointParent[i];

		if( parentNum < 0 )
		{
			// multi-root safety: root joint has identity parent (never index joints[-1])
			switch( AFPoseJointMods[jointMod].mod )
			{
				case AF_JOINTMOD_AXIS:
				{
					joints[i].SetRotation( AFPoseJointMods[jointMod].axis );
					break;
				}
				case AF_JOINTMOD_ORIGIN:
				{
					joints[i].SetTranslation( AFPoseJointMods[jointMod].origin );
					break;
				}
				case AF_JOINTMOD_BOTH:
				{
					joints[i].SetRotation( AFPoseJointMods[jointMod].axis );
					joints[i].SetTranslation( AFPoseJointMods[jointMod].origin );
					break;
				}
			}
			continue;
		}

		switch( AFPoseJointMods[jointMod].mod )
		{
			case AF_JOINTMOD_AXIS:
			{
				joints[i].SetRotation( AFPoseJointMods[jointMod].axis );
				joints[i].SetTranslation( joints[parentNum].ToVec3() + joints[i].ToVec3() * joints[parentNum].ToMat3() );
				break;
			}
			case AF_JOINTMOD_ORIGIN:
			{
				joints[i].SetRotation( joints[i].ToMat3() * joints[parentNum].ToMat3() );
				joints[i].SetTranslation( AFPoseJointMods[jointMod].origin );
				break;
			}
			case AF_JOINTMOD_BOTH:
			{
				joints[i].SetRotation( AFPoseJointMods[jointMod].axis );
				joints[i].SetTranslation( AFPoseJointMods[jointMod].origin );
				break;
			}
		}
	}

	// transform the rest of the hierarchy
	SIMDProcessor->TransformJoints( joints, jointParent, i, numJoints - 1 );

	// untransform hierarchy
	SIMDProcessor->UntransformJoints( joints, jointParent, 1, numJoints - 1 );

	// convert joint matrices back to joint quaternions
	SIMDProcessor->ConvertJointMatsToJointQuats( AFPoseJointFrame.Ptr(), joints, numJoints );

	// find all modified joints and their parents
	bool* blendJoints = ( bool* ) _alloca16( numJoints * sizeof( bool ) );
	memset( blendJoints, 0, numJoints * sizeof( bool ) );

	// mark all modified joints and their parents
	for( i = 0; i < AFPoseJoints.Num(); i++ )
	{
		if( AFPoseJoints[i] < 0 )
		{
			continue;
		}
		for( jointNum = AFPoseJoints[i]; jointNum >= 0; jointNum = jointParent[jointNum] )
		{
			blendJoints[jointNum] = true;
		}
	}

	// lock all parents of modified joints
	AFPoseJoints.SetNum( 0 );
	for( i = 0; i < numJoints; i++ )
	{
		if( blendJoints[i] )
		{
			AFPoseJoints.Append( i );
		}
	}

	AFPoseBounds = bounds;
	AFPoseTime = time;

	ForceUpdate();
}

/*
=====================
idAnimator::SetAFPoseBlendWeight
=====================
*/
void idAnimator::SetAFPoseBlendWeight( float blendWeight )
{
	if( AFPoseBlendWeight != blendWeight )
	{
		AFPoseBlendWeight = blendWeight;
		ForceUpdate();
	}
}

/*
=====================
idAnimator::BlendAFPose
=====================
*/
bool idAnimator::BlendAFPose( idJointQuat* blendFrame ) const
{

	if( !AFPoseJoints.Num() )
	{
		return false;
	}

	SIMDProcessor->BlendJoints( blendFrame, AFPoseJointFrame.Ptr(), AFPoseBlendWeight, AFPoseJoints.Ptr(), AFPoseJoints.Num() );

	return true;
}

/*
=====================
idAnimator::ClearAFPose
=====================
*/
void idAnimator::ClearAFPose()
{
	if( AFPoseJoints.Num() )
	{
		ForceUpdate();
	}
	AFPoseBlendWeight = 1.0f;
	AFPoseJoints.SetNum( 0 );
	AFPoseBounds.Clear();
	AFPoseTime = 0;
}

/*
=====================
idAnimator::ServiceAnims
=====================
*/
void idAnimator::ServiceAnims( int fromtime, int totime )
{
	int			i, j;
	idAnimBlend*	blend;

	if( !modelDef )
	{
		return;
	}

	if( modelDef->ModelHandle() )
	{
		blend = channels[ 0 ];
		for( i = 0; i < ANIM_NumAnimChannels; i++ )
		{
			for( j = 0; j < ANIM_MaxAnimsPerChannel; j++, blend++ )
			{
				blend->CallFrameCommands( entity, fromtime, totime );
			}
		}
	}

	if( !IsAnimating( totime ) )
	{
		stoppedAnimatingUpdate = true;
		if( entity )
		{
			entity->BecomeInactive( TH_ANIMATE );

			// present one more time with stopped animations so the renderer can properly recreate interactions
			entity->BecomeActive( TH_UPDATEVISUALS );
		}
	}
}

/*
=====================
idAnimator::IsAnimating
=====================
*/
bool idAnimator::IsAnimating( int currentTime ) const
{
	int					i, j;
	const idAnimBlend*	blend;

	if( !modelDef || !modelDef->ModelHandle() )
	{
		return false;
	}

	// if animating with an articulated figure
	if( AFPoseJoints.Num() && currentTime <= AFPoseTime )
	{
		return true;
	}

	blend = channels[ 0 ];
	for( i = 0; i < ANIM_NumAnimChannels; i++ )
	{
		for( j = 0; j < ANIM_MaxAnimsPerChannel; j++, blend++ )
		{
			if( !blend->IsDone( currentTime ) )
			{
				return true;
			}
		}
	}

	return false;
}

/*
=====================
idAnimator::FrameHasChanged
=====================
*/
bool idAnimator::FrameHasChanged( int currentTime ) const
{
	int					i, j;
	const idAnimBlend*	blend;

	if( !modelDef || !modelDef->ModelHandle() )
	{
		return false;
	}

	// if animating with an articulated figure
	if( AFPoseJoints.Num() && currentTime <= AFPoseTime )
	{
		return true;
	}

	blend = channels[ 0 ];
	for( i = 0; i < ANIM_NumAnimChannels; i++ )
	{
		for( j = 0; j < ANIM_MaxAnimsPerChannel; j++, blend++ )
		{
			if( blend->FrameHasChanged( currentTime ) )
			{
				return true;
			}
		}
	}

	if( forceUpdate && IsAnimating( currentTime ) )
	{
		return true;
	}

	return false;
}

/*
=====================
idAnimator::CreateFrame
=====================
*/
bool idAnimator::CreateFrame( int currentTime, bool force )
{
	int					i, j;
	int					numJoints;
	int					parentNum;
	bool				hasAnim;
	bool				debugInfo;
	float				baseBlend;
	float				blendWeight;
	const idAnimBlend* 	blend;
	const int* 			jointParent;
	const jointMod_t* 	jointMod;
	const idJointQuat* 	defaultPose;

	extern idCVar		r_showSkel;		// the renderer's: a static one here registered on the first call, in whatever thread, and blanked its description

	const int			profileLevel = g_skinProfile.GetInteger();
	animCreateFrameScope_t profileScope( profileLevel );

	// a forced call is a setup whose caller reads the joints next: it runs in a skipped cinematic too
	if( !force && gameLocal.inCinematic && gameLocal.skipCinematic )
	{
		return false;
	}

	if( !modelDef || !modelDef->ModelHandle() )
	{
		return false;
	}

	if( unlikely( profileLevel >= 2 ) )
	{
		const int idx = modelDef->Index();
		profileScope.declKey = ( idx >= 0 ) ? ( uint32 )idx + 1u : 0u;
	}

	if( !force && !r_showSkel.GetInteger() )
	{
		if( lastTransformTime == currentTime )
		{
			if( unlikely( profileLevel > 0 ) )
			{
				profileScope.outcome = ANIM_STAT_EARLY_SAME_TIME;
			}
			return false;
		}
		if( lastTransformTime != -1 && !stoppedAnimatingUpdate && !IsAnimating( currentTime ) )
		{
			if( unlikely( profileLevel > 0 ) )
			{
				profileScope.outcome = ANIM_STAT_EARLY_STOPPED;
			}
			return false;
		}
	}

	lastTransformTime = currentTime;
	stoppedAnimatingUpdate = false;

	if( entity && ( ( g_debugAnim.GetInteger() == entity->entityNumber ) || ( g_debugAnim.GetInteger() == -2 ) ) )
	{
		debugInfo = true;
		gameLocal.Printf( "---------------\n%d: entity '%s':\n", currentTime, entity->GetName() );
		gameLocal.Printf( "model '%s':\n", modelDef->GetModelName() );
	}
	else
	{
		debugInfo = false;
	}

	// init the joint buffer
	int defaultPoseNumJoints = 0;
	if( AFPoseJoints.Num() )
	{
		// initialize with AF pose anim for the case where there are no other animations and no AF pose joint modifications
		defaultPose = AFPoseJointFrame.Ptr();
		defaultPoseNumJoints = AFPoseJointFrame.Num();
	}
	else
	{
		defaultPose = modelDef->GetDefaultPose();
		defaultPoseNumJoints = modelDef->ModelHandle() ? modelDef->ModelHandle()->NumJoints() : 0;
	}

	if( !defaultPose )
	{
		//gameLocal.Warning( "idAnimator::CreateFrame: no defaultPose on '%s'", modelDef->Name() );
		return false;
	}

	numJoints = modelDef->Joints().Num();
	idJointQuat* jointFrame = ( idJointQuat* )_alloca16( numJoints * sizeof( jointFrame[0] ) );
	// P2-2: guard against hot-reload swapping in a rig with fewer joints than modelDef->Joints()
	const int copyJoints = Min( numJoints, defaultPoseNumJoints );
	if( copyJoints > 0 )
	{
		SIMDProcessor->Memcpy( jointFrame, defaultPose, copyJoints * sizeof( jointFrame[0] ) );
	}
	for( int initIdx = copyJoints; initIdx < numJoints; initIdx++ )
	{
		jointFrame[ initIdx ].q.Set( 0.0f, 0.0f, 0.0f, 1.0f );
		jointFrame[ initIdx ].t.Zero();
		jointFrame[ initIdx ].w = 0.0f;
	}

	hasAnim = false;

	uint64 blendBlockStart = 0;
	if( unlikely( profileLevel > 0 ) )
	{
		blendBlockStart = ( uint64 )Sys_GetClockTicks();
	}

	// blend the all channel
	baseBlend = 0.0f;
	blend = channels[ ANIMCHANNEL_ALL ];
	for( j = 0; j < ANIM_MaxAnimsPerChannel; j++, blend++ )
	{
		if( blend->BlendAnim( currentTime, ANIMCHANNEL_ALL, numJoints, jointFrame, baseBlend, removeOriginOffset, false, debugInfo ) )
		{
			hasAnim = true;
			if( baseBlend >= 1.0f )
			{
				break;
			}
		}
	}

	// only blend other channels if there's enough space to blend into
	if( baseBlend < 1.0f )
	{
		for( i = ANIMCHANNEL_ALL + 1; i < ANIM_NumAnimChannels; i++ )
		{
			if( !modelDef->NumJointsOnChannel( i ) )
			{
				continue;
			}
			if( i == ANIMCHANNEL_EYELIDS )
			{
				// eyelids blend over any previous anims, so skip it and blend it later
				continue;
			}
			blendWeight = baseBlend;
			blend = channels[ i ];
			for( j = 0; j < ANIM_MaxAnimsPerChannel; j++, blend++ )
			{
				if( blend->BlendAnim( currentTime, i, numJoints, jointFrame, blendWeight, removeOriginOffset, false, debugInfo ) )
				{
					hasAnim = true;
					if( blendWeight >= 1.0f )
					{
						// fully blended
						break;
					}
				}
			}

			if( debugInfo && !AFPoseJoints.Num() && !blendWeight )
			{
				gameLocal.Printf( "%d: %s using default pose in model '%s'\n", currentTime, channelNames[ i ], modelDef->GetModelName() );
			}
		}
	}

	// blend in the eyelids
	if( modelDef->NumJointsOnChannel( ANIMCHANNEL_EYELIDS ) )
	{
		blend = channels[ ANIMCHANNEL_EYELIDS ];
		blendWeight = baseBlend;
		for( j = 0; j < ANIM_MaxAnimsPerChannel; j++, blend++ )
		{
			if( blend->BlendAnim( currentTime, ANIMCHANNEL_EYELIDS, numJoints, jointFrame, blendWeight, removeOriginOffset, true, debugInfo ) )
			{
				hasAnim = true;
				if( blendWeight >= 1.0f )
				{
					// fully blended
					break;
				}
			}
		}
	}

	// blend the articulated figure pose
	if( BlendAFPose( jointFrame ) )
	{
		hasAnim = true;
	}

	if( unlikely( profileLevel > 0 ) )
	{
		const uint64 blendBlockEnd = ( uint64 )Sys_GetClockTicks();
		const uint64 blendBlockElapsed = ( blendBlockEnd > blendBlockStart ) ? ( blendBlockEnd - blendBlockStart ) : 0;
		profileScope.acc.blendTicks = ( blendBlockElapsed > profileScope.acc.decodeTicks )
									  ? ( blendBlockElapsed - profileScope.acc.decodeTicks )
									  : 0;
	}

	if( !hasAnim && !jointMods.Num() )
	{
		// no animations were updated
		if( unlikely( profileLevel > 0 ) )
		{
			profileScope.outcome = ANIM_STAT_NO_ANIM;
		}
		return false;
	}

	uint64 stageTick = 0;
	if( unlikely( profileLevel > 0 ) )
	{
		stageTick = ( uint64 )Sys_GetClockTicks();
	}

	// convert the joint quaternions to rotation matrices
	SIMDProcessor->ConvertJointQuatsToJointMats( joints, jointFrame, numJoints );

	if( unlikely( profileLevel > 0 ) )
	{
		const uint64 afterConvert = ( uint64 )Sys_GetClockTicks();
		if( afterConvert > stageTick )
		{
			profileScope.acc.convertTicks += afterConvert - stageTick;
		}
		stageTick = afterConvert;
	}

	// check if we need to modify the origin (scan cleanly past any <= 0 entries)
	for( j = 0; j < jointMods.Num() && jointMods[j]->jointnum <= 0; j++ )
	{
		if( jointMods[j]->jointnum != 0 )
		{
			continue;
		}
		jointMod = jointMods[j];

		switch( jointMod->transform_axis )
		{
			case JOINTMOD_NONE:
				break;

			case JOINTMOD_LOCAL:
				joints[0].SetRotation( jointMod->mat * joints[0].ToMat3() );
				break;

			case JOINTMOD_WORLD:
				joints[0].SetRotation( joints[0].ToMat3() * jointMod->mat );
				break;

			case JOINTMOD_LOCAL_OVERRIDE:
			case JOINTMOD_WORLD_OVERRIDE:
				joints[0].SetRotation( jointMod->mat );
				break;
		}

		switch( jointMod->transform_pos )
		{
			case JOINTMOD_NONE:
				break;

			case JOINTMOD_LOCAL:
				joints[0].SetTranslation( joints[0].ToVec3() + jointMod->pos );
				break;

			case JOINTMOD_LOCAL_OVERRIDE:
			case JOINTMOD_WORLD:
			case JOINTMOD_WORLD_OVERRIDE:
				joints[0].SetTranslation( jointMod->pos );
				break;
		}
	}

	// add in the model offset
	joints[0].SetTranslation( joints[0].ToVec3() + modelDef->GetVisualOffset() );

	// pointer to joint info
	jointParent = modelDef->JointParents();

	// add in any joint modifications
	for( i = 1; j < jointMods.Num(); j++, i++ )
	{
		jointMod = jointMods[j];

		// transform any joints preceding the joint modifier
		SIMDProcessor->TransformJoints( joints, jointParent, i, jointMod->jointnum - 1 );
		i = jointMod->jointnum;

		parentNum = jointParent[i];

		if( parentNum < 0 )
		{
			// P2-2: multi-root safety — second root joint has identity parent (never index joints[-1])
			switch( jointMod->transform_axis )
			{
				case JOINTMOD_NONE:
					break;

				case JOINTMOD_LOCAL:
					joints[i].SetRotation( jointMod->mat * joints[i].ToMat3() );
					break;

				case JOINTMOD_WORLD:
					joints[i].SetRotation( joints[i].ToMat3() * jointMod->mat );
					break;

				case JOINTMOD_LOCAL_OVERRIDE:
				case JOINTMOD_WORLD_OVERRIDE:
					joints[i].SetRotation( jointMod->mat );
					break;
			}

			switch( jointMod->transform_pos )
			{
				case JOINTMOD_NONE:
					break;

				case JOINTMOD_LOCAL:
				case JOINTMOD_WORLD:
					joints[i].SetTranslation( joints[i].ToVec3() + jointMod->pos );
					break;

				case JOINTMOD_LOCAL_OVERRIDE:
				case JOINTMOD_WORLD_OVERRIDE:
					joints[i].SetTranslation( jointMod->pos );
					break;
			}
			continue;
		}

		// modify the axis
		switch( jointMod->transform_axis )
		{
			case JOINTMOD_NONE:
				joints[i].SetRotation( joints[i].ToMat3() * joints[ parentNum ].ToMat3() );
				break;

			case JOINTMOD_LOCAL:
				joints[i].SetRotation( jointMod->mat * ( joints[i].ToMat3() * joints[parentNum].ToMat3() ) );
				break;

			case JOINTMOD_LOCAL_OVERRIDE:
				joints[i].SetRotation( jointMod->mat * joints[parentNum].ToMat3() );
				break;

			case JOINTMOD_WORLD:
				joints[i].SetRotation( ( joints[i].ToMat3() * joints[parentNum].ToMat3() ) * jointMod->mat );
				break;

			case JOINTMOD_WORLD_OVERRIDE:
				joints[i].SetRotation( jointMod->mat );
				break;
		}

		// modify the position
		switch( jointMod->transform_pos )
		{
			case JOINTMOD_NONE:
				joints[i].SetTranslation( joints[parentNum].ToVec3() + joints[i].ToVec3() * joints[parentNum].ToMat3() );
				break;

			case JOINTMOD_LOCAL:
				joints[i].SetTranslation( joints[parentNum].ToVec3() + ( joints[i].ToVec3() + jointMod->pos ) * joints[parentNum].ToMat3() );
				break;

			case JOINTMOD_LOCAL_OVERRIDE:
				joints[i].SetTranslation( joints[parentNum].ToVec3() + jointMod->pos * joints[parentNum].ToMat3() );
				break;

			case JOINTMOD_WORLD:
				joints[i].SetTranslation( joints[parentNum].ToVec3() + joints[i].ToVec3() * joints[parentNum].ToMat3() + jointMod->pos );
				break;

			case JOINTMOD_WORLD_OVERRIDE:
				joints[i].SetTranslation( jointMod->pos );
				break;
		}
	}

	// transform the rest of the hierarchy
	SIMDProcessor->TransformJoints( joints, jointParent, i, numJoints - 1 );

	if( unlikely( profileLevel > 0 ) )
	{
		const uint64 afterHierarchy = ( uint64 )Sys_GetClockTicks();
		if( afterHierarchy > stageTick )
		{
			profileScope.acc.hierarchyTicks += afterHierarchy - stageTick;
		}
	}

	// WP-F1: publish fresh monotonic pose version ONLY after joints are fully written
	poseVersion.store( Anim_AllocPoseVersion(), std::memory_order_release );

	if( unlikely( profileLevel > 0 ) )
	{
		profileScope.outcome = ANIM_STAT_BUILT;
		profileScope.numJoints = numJoints;
		profileScope.hasAF = ( AFPoseJoints.Num() > 0 );
		profileScope.hasJointMods = ( jointMods.Num() > 0 );
	}

	return true;
}

/*
=====================
idAnimator::ForceUpdate
=====================
*/
void idAnimator::ForceUpdate()
{
	lastTransformTime = -1;
	forceUpdate = true;
	BumpPoseVersion();
}

/*
=====================
idAnimator::ClearForceUpdate
=====================
*/
void idAnimator::ClearForceUpdate()
{
	forceUpdate = false;
}

/*
=====================
idAnimator::GetJointTransform>	gamex86.dll!idAnimator::ForceUpdate()  Line 4268	C++

=====================
*/
bool idAnimator::GetJointTransform( jointHandle_t jointHandle, int currentTime, idVec3& offset, idMat3& axis )
{
	if( !modelDef || ( jointHandle < 0 ) || ( jointHandle >= modelDef->NumJoints() ) )
	{
		return false;
	}

	CreateFrame( currentTime, false );

	offset = joints[ jointHandle ].ToVec3();
	axis = joints[ jointHandle ].ToMat3();

	return true;
}

/*
=====================
idAnimator::GetJointLocalTransform
=====================
*/
bool idAnimator::GetJointLocalTransform( jointHandle_t jointHandle, int currentTime, idVec3& offset, idMat3& axis )
{
	if( !modelDef )
	{
		return false;
	}

	const idList<jointInfo_t>& modelJoints = modelDef->Joints();

	if( ( jointHandle < 0 ) || ( jointHandle >= modelJoints.Num() ) )
	{
		return false;
	}

	// FIXME: overkill
	CreateFrame( currentTime, false );

	// RB: long neck GCC compiler bug workaround from dhewm3 ...
	if( jointHandle == 0 || modelJoints[ jointHandle ].parentNum < 0 )
	{
		offset = joints[ jointHandle ].ToVec3();
		axis = joints[ jointHandle ].ToMat3();

		return true;
	}

	idJointMat m = joints[ jointHandle ];
	m /= joints[ modelJoints[ jointHandle ].parentNum ];
	offset = m.ToVec3();
	axis = m.ToMat3();
	// RB end

	return true;
}

/*
=====================
idAnimator::GetJointHandle
=====================
*/
jointHandle_t idAnimator::GetJointHandle( const char* name ) const
{
	if( !modelDef || !modelDef->ModelHandle() )
	{
		return INVALID_JOINT;
	}

	return modelDef->ModelHandle()->GetJointHandle( name );
}

/*
=====================
idAnimator::GetJointName
=====================
*/
const char* idAnimator::GetJointName( jointHandle_t handle ) const
{
	if( !modelDef || !modelDef->ModelHandle() )
	{
		return "";
	}

	return modelDef->ModelHandle()->GetJointName( handle );
}

/*
=====================
idAnimator::GetChannelForJoint
=====================
*/
int idAnimator::GetChannelForJoint( jointHandle_t joint ) const
{
	if( !modelDef )
	{
		gameLocal.Error( "idAnimator::GetChannelForJoint: NULL model" );
		return -1;
	}

	if( ( joint < 0 ) || ( joint >= numJoints ) )
	{
		gameLocal.Error( "idAnimator::GetChannelForJoint: invalid joint num (%d)", joint );
		return -1;
	}

	return modelDef->GetJoint( joint )->channel;
}

/*
=====================
idAnimator::GetFirstChild
=====================
*/
jointHandle_t idAnimator::GetFirstChild( const char* name ) const
{
	return GetFirstChild( GetJointHandle( name ) );
}

/*
=====================
idAnimator::GetFirstChild
=====================
*/
jointHandle_t idAnimator::GetFirstChild( jointHandle_t jointnum ) const
{
	int					i;
	int					num;
	const jointInfo_t*	joint;

	if( !modelDef )
	{
		return INVALID_JOINT;
	}

	num = modelDef->NumJoints();
	if( !num )
	{
		return jointnum;
	}
	joint = modelDef->GetJoint( 0 );
	for( i = 0; i < num; i++, joint++ )
	{
		if( joint->parentNum == jointnum )
		{
			return ( jointHandle_t )joint->num;
		}
	}
	return jointnum;
}

/*
=====================
idAnimator::GetJoints
=====================
*/
void idAnimator::GetJoints( int* numJoints, idJointMat** jointsPtr )
{
	*numJoints = this->numJoints;
	*jointsPtr = this->joints;
}

/*
=====================
idAnimator::GetAnimFlags
=====================
*/
const animFlags_t idAnimator::GetAnimFlags( int animNum ) const
{
	animFlags_t result;

	const idAnim* anim = GetAnim( animNum );
	if( anim )
	{
		return anim->GetAnimFlags();
	}

	memset( &result, 0, sizeof( result ) );
	return result;
}

/*
=====================
idAnimator::NumFrames
=====================
*/
int	idAnimator::NumFrames( int animNum ) const
{
	const idAnim* anim = GetAnim( animNum );
	if( anim )
	{
		return anim->NumFrames();
	}
	else
	{
		return 0;
	}
}

/*
=====================
idAnimator::NumSyncedAnims
=====================
*/
int	idAnimator::NumSyncedAnims( int animNum ) const
{
	const idAnim* anim = GetAnim( animNum );
	if( anim )
	{
		return anim->NumAnims();
	}
	else
	{
		return 0;
	}
}

/*
=====================
idAnimator::AnimName
=====================
*/
const char* idAnimator::AnimName( int animNum ) const
{
	const idAnim* anim = GetAnim( animNum );
	if( anim )
	{
		return anim->Name();
	}
	else
	{
		return "";
	}
}

/*
=====================
idAnimator::AnimFullName
=====================
*/
const char* idAnimator::AnimFullName( int animNum ) const
{
	const idAnim* anim = GetAnim( animNum );
	if( anim )
	{
		return anim->FullName();
	}
	else
	{
		return "";
	}
}

/*
=====================
idAnimator::AnimLength
=====================
*/
int	idAnimator::AnimLength( int animNum ) const
{
	const idAnim* anim = GetAnim( animNum );
	if( anim )
	{
		return anim->Length();
	}
	else
	{
		return 0;
	}
}

/*
=====================
idAnimator::TotalMovementDelta
=====================
*/
const idVec3& idAnimator::TotalMovementDelta( int animNum ) const
{
	const idAnim* anim = GetAnim( animNum );
	if( anim )
	{
		return anim->TotalMovementDelta();
	}
	else
	{
		return vec3_origin;
	}
}

#endif // #if !defined( DMAP )
