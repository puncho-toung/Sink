/*
===========================================================================

SinkX Deterministic Physics Engine
Private internal inline helpers shared across SinkX_island*.cpp.

===========================================================================
*/

#ifndef SINKX_ISLAND_LOCAL_H
#define SINKX_ISLAND_LOCAL_H

#include "SinkX_island.h"

namespace sxIslandInternal
{

inline void SatInc( uint64& counter )
{
	if( counter < UINT64_MAX )
	{
		++counter;
	}
}

inline bool ValidateLiveBodyHandle( const sxIslandBodyAccess_t& bodies, const sxBodyHandle_t h )
{
	if( !SX_HandleValid( h ) )
	{
		return false;
	}
	const uint32 slot = SX_HandleIndex( h );
	if( slot >= bodies.capacity )
	{
		return false;
	}
	if( bodies.slotMeta != NULL )
	{
		if( ( bodies.slotMeta[slot].state != SX_SLOT_LIVE ) ||
			( bodies.slotMeta[slot].generation != SX_HandleGen( h ) ) )
		{
			return false;
		}
	}
	return true;
}

inline bool LookupPairKey( const sxIslandPairLookup_t* lookup, const uint32 pairIdx, sxIslandPairKey_t& outKey )
{
	if( ( lookup == NULL ) || ( pairIdx >= lookup->pairCap ) )
	{
		return false;
	}
	if( lookup->keys != NULL )
	{
		outKey = lookup->keys[pairIdx];
		return true;
	}
	if( lookup->pairs != NULL )
	{
		const sxPair_t& p = lookup->pairs[pairIdx];
		outKey.bodyA = p.bodyA;
		outKey.bodyB = p.bodyB;
		outKey.pieceA = p.pieceA;
		outKey.pieceB = p.pieceB;
		return true;
	}
	return false;
}

} // namespace sxIslandInternal

#endif // SINKX_ISLAND_LOCAL_H
