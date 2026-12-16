/*
===========================================================================

SinkX Deterministic Physics Engine
Deterministic arithmetic, FP scope, arena, radix sort, feature keys,
and canonical serialization/hash primitives (M1-0 + SXR-2/7).

===========================================================================
*/

#ifndef __SINKX_DET_H__
#define __SINKX_DET_H__

#include "SinkX_records.h"

static constexpr uint32 SX_MXCSR_PHYSICS = 0x00009FC0U;
static constexpr uint32 SX_QNAN_F32_BITS = 0x7FC00000U;
static constexpr uint64 SX_QNAN_F64_BITS = 0x7FF8000000000000ULL;

static constexpr double SX_HALF_PI_D = 0x1.921fb54442d18p+0;
static constexpr double SX_QUARTER_PI_D = 0x1.921fb54442d18p-1;
static constexpr double SX_PI_D = 0x1.921fb54442d18p+1;

static constexpr uint64 SX_FNV1A64_OFFSET = 0xCBF29CE484222325ULL;
static constexpr uint64 SX_FNV1A64_PRIME = 0x100000001B3ULL;

// Read active thread MXCSR with compiler memory barrier.
uint32		SX_GetMxcsr();

// Roots, outward binary32 rounding, and vector/quaternion normalization (M1-0 §4, M1-C §4).
float		SX_SqrtF( float x );
float		SX_InvSqrtF( float x );
double		SX_SqrtD( double x );
float		SX_RoundUpF32( double v );
float		SX_RoundDownF32( double v );

bool		SX_NormalizeVec3( const idVec3& in, idVec3& out );
bool		SX_NormalizeVec3( idVec3& v );
bool		SX_NormalizeQuat( const idQuat& in, idQuat& out );
bool		SX_NormalizeQuat( idQuat& q );

// Deterministic contact tangent basis (SXR-7 / M1-0 §4).
void		SX_ContactTangentBasis( const idVec3& normal, idVec3& outT1, idVec3& outT2 );

// High-precision range-reduced binary32 trigonometry (M1-0 §4).
void		SX_SinCos( float angle, float& outSin, float& outCos );
float		SX_Sin( float angle );
float		SX_Cos( float angle );
float		SX_ATan2( float y, float x );
float		SX_ACos( float x );

// Bounded per-tick frame arena operations (M1-0 §4).
void		SX_ArenaInit( sxArena_t& arena, void* buffer, uint32 capacityBytes );
void		SX_ArenaReset( sxArena_t& arena );
uint32		SX_ArenaMark( const sxArena_t& arena );
void		SX_ArenaRewind( sxArena_t& arena, uint32 mark );
sxSpan_t	SX_ArenaAllocSpan( sxArena_t& arena, uint32 bytes, uint32 alignment );
void*		SX_ArenaAlloc( sxArena_t& arena, uint32 bytes, uint32 alignment );

// Stable 8-pass LSD unsigned 64-bit radix sort; result ends in items (M1-0 §4).
sxStatus_t	SX_RadixSort( sxSortItem_t* items, sxSortItem_t* scratch, uint32 count );

// Provenance feature key pack / unpack (M1-0 §2).
uint64		SX_PackFeature( uint32 pieceA, uint32 pieceB, uint32 canonicalRefSide, uint32 faceA, uint32 faceB, uint32 kind, uint32 idA, uint32 idB );

// Canonical float/double validation & zero/subnormal canonicalization, plus FNV-1a-64.
uint32		SX_CanonicalFloatBits( float v, bool& ok );
uint64		SX_CanonicalDoubleBits( double v, bool& ok );
uint64		SX_Fnv1a64( uint64 seed, const void* data, uint64 len );

// Save header and unified canonical field visitor sink (count / write / hash).
enum sxSinkMode_t : uint32
{
	SX_SINK_WRITE = 0U,
	SX_SINK_COUNT = 1U,
	SX_SINK_HASH = 2U
};

struct sxStreamSink_t
{
	sxSinkMode_t	mode;
	sxWriter_t*		writer;
	uint64			bytesWritten;
	uint64			hash;
	sxStatus_t		status;
};

void		SX_WriterInit( sxWriter_t& w, byte* buffer, uint64 capacity );
void		SX_ReaderInit( sxReader_t& r, const byte* buffer, uint64 length );

sxStatus_t	SX_WriteBytes( sxWriter_t& w, const void* data, uint64 len );
sxStatus_t	SX_ReadBytes( sxReader_t& r, void* data, uint64 len );
sxStatus_t	SX_WriteSaveHeader( sxWriter_t& w, uint64 payloadBytes );
sxStatus_t	SX_ReadSaveHeader( sxReader_t& r, sxSaveHeader_t& out );

void		SX_SinkInitWrite( sxStreamSink_t& s, sxWriter_t& writer );
void		SX_SinkInitCount( sxStreamSink_t& s );
void		SX_SinkInitHash( sxStreamSink_t& s );

void		SX_SinkBytes( sxStreamSink_t& s, const void* data, uint64 len );
void		SX_SinkU8( sxStreamSink_t& s, uint8 v );
void		SX_SinkU16( sxStreamSink_t& s, uint16 v );
void		SX_SinkU32( sxStreamSink_t& s, uint32 v );
void		SX_SinkU64( sxStreamSink_t& s, uint64 v );
void		SX_SinkF32( sxStreamSink_t& s, float v );
void		SX_SinkF64( sxStreamSink_t& s, double v );
void		SX_SinkVec2( sxStreamSink_t& s, const idVec2& v );
void		SX_SinkVec3( sxStreamSink_t& s, const idVec3& v );
void		SX_SinkQuat( sxStreamSink_t& s, const idQuat& q );
void		SX_SinkMat3( sxStreamSink_t& s, const idMat3& m );
void		SX_SinkBounds( sxStreamSink_t& s, const sxBounds_t& b );
void		SX_SinkPose( sxStreamSink_t& s, const sxPose_t& p );
void		SX_SinkVelocity( sxStreamSink_t& s, const sxVelocity_t& v );
void		SX_SinkSettings( sxStreamSink_t& s, const sxSettings_t& settings );

#endif /* !__SINKX_DET_H__ */
