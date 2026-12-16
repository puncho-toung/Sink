/*
===========================================================================

SinkX Deterministic Physics Engine
Shared primitive types, handles, and ABI foundations (M1-0).

===========================================================================
*/

#ifndef __SINKX_TYPES_H__
#define __SINKX_TYPES_H__

// Force GCC to bypass idlib's O3 precompiled.h.gch so SinkX's strict FP flags apply cleanly.
struct sxSettings_t;

#include "../idlib/precompiled.h"

#include <stddef.h>
#include <type_traits>

static constexpr uint32 SX_ABI_VERSION = 1U;

static constexpr uint32 SX_HANDLE_INDEX_BITS = 20U;
static constexpr uint32 SX_HANDLE_INDEX_MASK = ( 1U << SX_HANDLE_INDEX_BITS ) - 1U;
static constexpr uint32 SX_HANDLE_GEN_SHIFT = 20U;
static constexpr uint32 SX_HANDLE_GEN_MAX = 4095U;

static constexpr uint32 SX_ABSENT_INDEX = 0xFFFFFFFFU;
static constexpr uint32 SX_ABSENT_FACE = 127U;
static constexpr uint32 SX_ABSENT_ID = 255U;

static constexpr uint32 SX_MAX_HULL_VERTS = 64U;
static constexpr uint32 SX_MAX_HULL_FACES = 124U;
static constexpr uint32 SX_MAX_HULL_EDGES = 186U;
static constexpr uint32 SX_MAX_HULL_LOOPS = 372U;
static constexpr uint32 SX_MAX_SHAPE_PIECES = 64U;
static constexpr uint32 SX_MAX_MANIFOLD_POINTS = 4U;

enum sxStatus_t : uint32
{
	SX_OK = 0U,
	SX_INVALID_ARGUMENT = 1U,
	SX_STALE = 2U,
	SX_CAPACITY = 3U,
	SX_BUSY = 4U,
	SX_UNSUPPORTED = 5U,
	SX_CORRUPT = 6U,
	SX_NUMERICAL_FAILURE = 7U,
	SX_NOT_INITIALIZED = 8U
};

struct sxBodyHandle_t
{
	uint32	bits;
};

struct sxSleepHandle_t
{
	uint32	bits;
};

struct sxPose_t
{
	idVec3	position;
	idQuat	orientation;
};

struct sxVelocity_t
{
	idVec3	linear;
	idVec3	angular;
};

typedef idBounds sxBounds_t;

struct sxVec3d_t
{
	double	x;
	double	y;
	double	z;
};

struct sxSpan_t
{
	uint32	first;
	uint32	count;
};

template< typename T >
struct sxView_t
{
	T*		data;
	uint32	count;
	uint32	reserved;
};

struct sxImpulseRequest_t
{
	idVec3	worldPoint;
	idVec3	impulse;
};

inline bool operator==( const sxBodyHandle_t a, const sxBodyHandle_t b )
{
	return a.bits == b.bits;
}

inline bool operator!=( const sxBodyHandle_t a, const sxBodyHandle_t b )
{
	return a.bits != b.bits;
}

inline bool operator==( const sxSleepHandle_t a, const sxSleepHandle_t b )
{
	return a.bits == b.bits;
}

inline bool operator!=( const sxSleepHandle_t a, const sxSleepHandle_t b )
{
	return a.bits != b.bits;
}

inline bool operator==( const sxSpan_t a, const sxSpan_t b )
{
	return ( a.first == b.first ) && ( a.count == b.count );
}

inline bool operator!=( const sxSpan_t a, const sxSpan_t b )
{
	return !( a == b );
}

inline sxBodyHandle_t SX_BodyHandleInvalid()
{
	sxBodyHandle_t h;
	h.bits = 0U;
	return h;
}

inline sxSleepHandle_t SX_SleepHandleInvalid()
{
	sxSleepHandle_t h;
	h.bits = 0U;
	return h;
}

inline bool SX_HandleValid( const sxBodyHandle_t h )
{
	return ( h.bits >> SX_HANDLE_GEN_SHIFT ) != 0U;
}

inline bool SX_HandleValid( const sxSleepHandle_t h )
{
	return ( h.bits >> SX_HANDLE_GEN_SHIFT ) != 0U;
}

inline uint32 SX_HandleIndex( const sxBodyHandle_t h )
{
	return h.bits & SX_HANDLE_INDEX_MASK;
}

inline uint32 SX_HandleIndex( const sxSleepHandle_t h )
{
	return h.bits & SX_HANDLE_INDEX_MASK;
}

inline uint32 SX_HandleGen( const sxBodyHandle_t h )
{
	return h.bits >> SX_HANDLE_GEN_SHIFT;
}

inline uint32 SX_HandleGen( const sxSleepHandle_t h )
{
	return h.bits >> SX_HANDLE_GEN_SHIFT;
}

inline sxBodyHandle_t SX_MakeBodyHandle( const uint32 index, const uint32 generation )
{
	sxBodyHandle_t h;
	h.bits = ( ( generation & 0xFFFU ) << SX_HANDLE_GEN_SHIFT ) | ( index & SX_HANDLE_INDEX_MASK );
	return h;
}

inline sxSleepHandle_t SX_MakeSleepHandle( const uint32 index, const uint32 generation )
{
	sxSleepHandle_t h;
	h.bits = ( ( generation & 0xFFFU ) << SX_HANDLE_GEN_SHIFT ) | ( index & SX_HANDLE_INDEX_MASK );
	return h;
}

// Handles compare canonically in (index, generation) order rather than packed integer order.
inline int SX_CompareHandles( const sxBodyHandle_t a, const sxBodyHandle_t b )
{
	const uint32 ia = SX_HandleIndex( a );
	const uint32 ib = SX_HandleIndex( b );
	if( ia != ib )
	{
		return ( ia < ib ) ? -1 : 1;
	}
	const uint32 ga = SX_HandleGen( a );
	const uint32 gb = SX_HandleGen( b );
	if( ga != gb )
	{
		return ( ga < gb ) ? -1 : 1;
	}
	return 0;
}

static_assert( sizeof( sxStatus_t ) == 4, "sxStatus_t ABI size" );
static_assert( sizeof( sxBodyHandle_t ) == 4, "sxBodyHandle_t ABI size" );
static_assert( sizeof( sxSleepHandle_t ) == 4, "sxSleepHandle_t ABI size" );
static_assert( sizeof( idVec2 ) == 8, "idVec2 ABI size" );
static_assert( sizeof( idVec3 ) == 12, "idVec3 ABI size" );
static_assert( sizeof( idQuat ) == 16, "idQuat ABI size" );
static_assert( sizeof( idMat3 ) == 36, "idMat3 ABI size" );
static_assert( sizeof( sxPose_t ) == 28, "sxPose_t ABI size" );
static_assert( sizeof( sxVelocity_t ) == 24, "sxVelocity_t ABI size" );
static_assert( sizeof( sxBounds_t ) == 24, "sxBounds_t ABI size" );
static_assert( sizeof( sxVec3d_t ) == 24, "sxVec3d_t ABI size" );
static_assert( sizeof( sxSpan_t ) == 8, "sxSpan_t ABI size" );
static_assert( sizeof( sxView_t<sxBodyHandle_t> ) == 16, "sxView_t ABI size" );
static_assert( sizeof( sxImpulseRequest_t ) == 24, "sxImpulseRequest_t ABI size" );

#endif /* !__SINKX_TYPES_H__ */
