/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2024-2026 Robert Beckebans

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

#include "precompiled.h"
#pragma hdrstop

#include "ConsoleLog.h"

#include <stdint.h>
#include <stdlib.h>

static const uint64 CON_PENDING_CHUNK_SENTINEL = ~( uint64 )0;

/*
================
Con_IsColorSlice
Bounds-safe equivalent of idStr::IsColor for a non-NUL-assumed slice [pos, len).
================
*/
static ID_INLINE bool Con_IsColorSlice( const char* s, uint32 pos, uint32 len )
{
	return ( pos + 1 < len && s[ pos ] == C_COLOR_ESCAPE && s[ pos + 1 ] != '\0' && s[ pos + 1 ] != ' ' );
}

/*
================
Con_IsColorPtr
Bounds-safe equivalent of idStr::IsColor for a pointer slice [p, end).
================
*/
static ID_INLINE bool Con_IsColorPtr( const char* p, const char* end )
{
	return ( ( end - p ) >= 2 ) && p[ 0 ] == C_COLOR_ESCAPE && p[ 1 ] != '\0' && p[ 1 ] != ' ';
}

/*
================
Con_HasPrefixN
Strictly end-bounded case-sensitive prefix check (never reads at or past end).
================
*/
static ID_INLINE bool Con_HasPrefixN( const char* p, const char* end, const char* lit, size_t litLen )
{
	if( ( size_t )( end - p ) < litLen )
	{
		return false;
	}
	return ( memcmp( p, lit, litLen ) == 0 );
}

/*
================
Con_HasPrefixI
Strictly end-bounded case-insensitive prefix check (never reads at or past end).
================
*/
static ID_INLINE bool Con_HasPrefixI( const char* p, const char* end, const char* lowerLit, size_t litLen )
{
	if( ( size_t )( end - p ) < litLen )
	{
		return false;
	}
	for( size_t i = 0; i < litLen; i++ )
	{
		if( idStr::ToLower( ( unsigned char )p[ i ] ) != ( unsigned char )lowerLit[ i ] )
		{
			return false;
		}
	}
	return true;
}

/*
================
Con_FindSubstrBounded
Strictly end-bounded substring search within [hay, end).
================
*/
static const char* Con_FindSubstrBounded( const char* hay, const char* end, const char* needle, size_t needleLen )
{
	if( needleLen == 0 )
	{
		return hay;
	}
	const size_t hayLen = ( size_t )( end - hay );
	if( hayLen < needleLen )
	{
		return NULL;
	}
	const size_t maxStart = hayLen - needleLen;
	for( size_t i = 0; i <= maxStart; i++ )
	{
		if( hay[ i ] == needle[ 0 ] && memcmp( hay + i, needle, needleLen ) == 0 )
		{
			return hay + i;
		}
	}
	return NULL;
}

/*
================
Con_ColorFromEscapeChar
================
*/
static ID_INLINE uint8 Con_ColorFromEscapeChar( char code )
{
	if( code == C_COLOR_DEFAULT )
	{
		return ( uint8 )idStr::ColorIndex( C_COLOR_WHITE );
	}
	return ( uint8 )idStr::ColorIndex( code );
}

/*
================
Con_StripLineColors
================
*/
uint32 Con_StripLineColors( const char* src, uint32 len, char* dst, uint32 dstCap )
{
	if( dst == NULL || dstCap == 0 )
	{
		return 0;
	}
	if( src == NULL || len == 0 )
	{
		dst[ 0 ] = '\0';
		return 0;
	}

	uint32 out = 0;
	const uint32 maxOut = dstCap - 1;
	for( uint32 i = 0; i < len; )
	{
		if( Con_IsColorSlice( src, i, len ) )
		{
			i += 2;
			continue;
		}
		if( out < maxOut )
		{
			dst[ out++ ] = src[ i ];
		}
		i++;
	}
	dst[ out ] = '\0';
	return out;
}

/*
===============================================================================

	idConsoleLog

===============================================================================
*/

idConsoleLog::idConsoleLog() :
	nextChunkId( 0 ),
	baseSeq( 0 ),
	nextSeq( 0 ),
	viewStartSeq( 0 ),
	viewWarnStartIdx( 0 ),
	evictionGeneration( 0 ),
	totalChunkBytes( 0 ),
	totalWarnings( 0 ),
	totalErrors( 0 ),
	totalHitches( 0 ),
	viewErrorCount( 0 ),
	evictedLines( 0 ),
	pendingLen( 0 ),
	pendingVisLen( 0 ),
	pendingInitialColor( ( uint8 )idStr::ColorIndex( C_COLOR_WHITE ) ),
	activeColor( ( uint8 )idStr::ColorIndex( C_COLOR_WHITE ) ),
	pendingCR( false ),
	pendingMultiLineFlags( CON_FLAG_NONE ),
	pendingFlags( CON_FLAG_NONE )
{
	pendingBuf[ 0 ] = '\0';
}

idConsoleLog::~idConsoleLog()
{
	// Only release if Shutdown() was not already called explicitly (e.g., stack-allocated tests).
	if( chunks.Num() > 0 || chunks.Capacity() > 0 || lines.Capacity() > 0 || warnHitchSeqs.Capacity() > 0 )
	{
		Shutdown();
	}
}

void idConsoleLog::Shutdown()
{
	for( uint32 i = 0; i < chunks.Num(); i++ )
	{
		if( chunks[ i ].data != NULL )
		{
			Mem_Free( chunks[ i ].data );
			chunks[ i ].data = NULL;
		}
	}
	chunks.Shutdown();
	lines.Shutdown();
	warnHitchSeqs.Shutdown();

	nextChunkId = 0;
	baseSeq = 0;
	nextSeq = 0;
	viewStartSeq = 0;
	viewWarnStartIdx = 0;
	evictionGeneration = 0;
	totalChunkBytes = 0;
	totalWarnings = 0;
	totalErrors = 0;
	totalHitches = 0;
	viewErrorCount = 0;
	evictedLines = 0;
	pendingLen = 0;
	pendingVisLen = 0;
	pendingBuf[ 0 ] = '\0';
	pendingInitialColor = ( uint8 )idStr::ColorIndex( C_COLOR_WHITE );
	activeColor = ( uint8 )idStr::ColorIndex( C_COLOR_WHITE );
	pendingCR = false;
	pendingMultiLineFlags = CON_FLAG_NONE;
	pendingFlags = CON_FLAG_NONE;
}

size_t idConsoleLog::GetTotalAllocatedBytes() const
{
	return totalChunkBytes + chunks.AllocatedBytes() + lines.AllocatedBytes() + warnHitchSeqs.AllocatedBytes();
}

void idConsoleLog::ComputeBudgets( size_t maxBytes, size_t& outMaxChunkBytes, uint32& outMaxLines )
{
	const size_t effectiveMaxBytes = ( maxBytes < ( size_t )( CON_LOG_CHUNK_SIZE * 2 ) )
									 ? ( size_t )( CON_LOG_CHUNK_SIZE * 2 )
									 : maxBytes;
	const size_t metaBudget = effectiveMaxBytes / 4;
	outMaxChunkBytes = effectiveMaxBytes - metaBudget;
	const size_t perLineBudget = sizeof( conLogLine_t ) + ( sizeof( uint64 ) / 4 );
	const uint64 computedLines = ( uint64 )( metaBudget / perLineBudget );
	if( computedLines < 4096ULL )
	{
		outMaxLines = 4096u;
	}
	else if( computedLines > 0x3FFFFFFFULL )
	{
		outMaxLines = 0x3FFFFFFFu;
	}
	else
	{
		outMaxLines = ( uint32 )computedLines;
	}
}

/*
================
idConsoleLog::ClassifyLine
================
*/
uint8 idConsoleLog::ClassifyLine( const char* line, uint32 len, uint8& outMultiLineCarryFlags )
{
	outMultiLineCarryFlags = CON_FLAG_NONE;
	if( line == NULL || len == 0 )
	{
		return CON_FLAG_NONE;
	}

	const char* const end = line + len;
	uint8 flags = CON_FLAG_NONE;

	// Skip leading Doom ^X color codes
	const char* p = line;
	while( Con_IsColorPtr( p, end ) )
	{
		p += 2;
	}

	if( p < end && p[ 0 ] == ']' )
	{
		flags |= CON_FLAG_COMMAND;
	}

	// Skip optional com_timestampPrints prefix: '[' + spaces/digits/'.' (at least one digit) + ']'
	if( p < end && p[ 0 ] == '[' )
	{
		const char* q = p + 1;
		bool hasDigit = false;
		while( q < end && ( *q == ' ' || ( *q >= '0' && *q <= '9' ) || *q == '.' ) )
		{
			if( *q >= '0' && *q <= '9' )
			{
				hasDigit = true;
			}
			q++;
		}
		if( hasDigit && q < end && *q == ']' )
		{
			p = q + 1;
			while( Con_IsColorPtr( p, end ) )
			{
				p += 2;
			}
			if( p < end && p[ 0 ] == ']' )
			{
				flags |= CON_FLAG_COMMAND;
			}
		}
	}

	// Skip leading spaces/tabs and any interleaved color codes
	while( p < end && ( *p == ' ' || *p == '\t' || Con_IsColorPtr( p, end ) ) )
	{
		if( Con_IsColorPtr( p, end ) )
		{
			p += 2;
		}
		else
		{
			p++;
		}
	}

	if( p >= end )
	{
		return flags;
	}

	switch( idStr::ToLower( ( unsigned char )*p ) )
	{
		case 'w':
			if( Con_HasPrefixI( p, end, "warning:", 8 ) )
			{
				flags |= CON_FLAG_WARNING;
				outMultiLineCarryFlags |= CON_FLAG_WARNING;

				const char* afterWarn = p + 8;
				while( afterWarn < end && ( *afterWarn == ' ' || *afterWarn == '\t' || Con_IsColorPtr( afterWarn, end ) ) )
				{
					if( Con_IsColorPtr( afterWarn, end ) )
					{
						afterWarn += 2;
					}
					else
					{
						afterWarn++;
					}
				}
				if( Con_HasPrefixN( afterWarn, end, "RENDER WATCHDOG:", 16 ) )
				{
					flags |= CON_FLAG_HITCH;
					outMultiLineCarryFlags |= CON_FLAG_HITCH;
				}
			}
			break;

		case 'e':
			if( Con_HasPrefixI( p, end, "error:", 6 ) )
			{
				flags |= CON_FLAG_ERROR;
				outMultiLineCarryFlags |= CON_FLAG_ERROR;
			}
			break;

		case 'f':
			if( Con_HasPrefixI( p, end, "fatal", 5 ) )
			{
				const char* afterFatal = p + 5;
				if( ( afterFatal < end && *afterFatal == ':' ) ||
					Con_HasPrefixI( afterFatal, end, " error:", 7 ) )
				{
					flags |= CON_FLAG_ERROR;
					outMultiLineCarryFlags |= CON_FLAG_ERROR;
				}
			}
			break;

		case 'h':
			if( Con_HasPrefixN( p, end, "HITCH frame=", 12 ) )
			{
				flags |= CON_FLAG_HITCH;
			}
			break;

		case 'r':
			if( Con_HasPrefixN( p, end, "RENDER WATCHDOG:", 16 ) )
			{
				flags |= CON_FLAG_HITCH;
				outMultiLineCarryFlags |= CON_FLAG_HITCH;
			}
			break;

		case 't':
			if( Con_HasPrefixN( p, end, "TRANSITION_READY ", 17 ) )
			{
				const char* hitchStr = Con_FindSubstrBounded( p, end, "hitch_ms=", 9 );
				if( hitchStr != NULL )
				{
					const char* numStart = hitchStr + 9;
					char numBuf[ 64 ];
					size_t n = 0;
					while( numStart + n < end && n < sizeof( numBuf ) - 1 )
					{
						const char c = numStart[ n ];
						if( c == ' ' || c == '\t' || c == '\r' || c == '\n' )
						{
							break;
						}
						numBuf[ n++ ] = c;
					}
					numBuf[ n ] = '\0';
					char* endPtr = NULL;
					const double hitchMs = strtod( numBuf, &endPtr );
					if( endPtr != numBuf && hitchMs > 25.0 )
					{
						flags |= CON_FLAG_HITCH;
					}
				}
			}
			break;

		case 'm':
			if( Con_HasPrefixN( p, end, "mixer fence:", 12 ) )
			{
				const char* waitStr = Con_FindSubstrBounded( p, end, "waitUs=", 7 );
				if( waitStr != NULL )
				{
					const char* numStart = waitStr + 7;
					char numBuf[ 64 ];
					size_t n = 0;
					while( numStart + n < end && n < sizeof( numBuf ) - 1 )
					{
						const char c = numStart[ n ];
						if( c == ' ' || c == '\t' || c == '\r' || c == '\n' )
						{
							break;
						}
						numBuf[ n++ ] = c;
					}
					numBuf[ n ] = '\0';
					if( n > 0 && numBuf[ 0 ] >= '0' && numBuf[ 0 ] <= '9' )
					{
						char* endPtr = NULL;
						const unsigned long long waitUs = strtoull( numBuf, &endPtr, 10 );
						if( endPtr != numBuf && waitUs >= 250000ULL )
						{
							flags |= CON_FLAG_HITCH;
						}
					}
				}
			}
			break;

		default:
			break;
	}

	return flags;
}

/*
================
idConsoleLog::LowerBoundWarnSeq
================
*/
uint32 idConsoleLog::LowerBoundWarnSeq( uint64 targetSeq ) const
{
	uint32 lo = 0;
	uint32 hi = warnHitchSeqs.Num();
	while( lo < hi )
	{
		const uint32 mid = lo + ( ( hi - lo ) >> 1 );
		if( warnHitchSeqs[ mid ] < targetSeq )
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return lo;
}

/*
================
idConsoleLog::RecomputeViewWarnStartIdx
================
*/
void idConsoleLog::RecomputeViewWarnStartIdx()
{
	viewWarnStartIdx = LowerBoundWarnSeq( viewStartSeq );
}

/*
================
idConsoleLog::EvictOldestChunk
================
*/
void idConsoleLog::EvictOldestChunk()
{
	if( chunks.Num() == 0 )
	{
		return;
	}

	conLogChunk_t& c0 = chunks.Front();
	const uint64 evictChunkId = c0.chunkId;
	if( c0.data != NULL )
	{
		Mem_Free( c0.data );
		c0.data = NULL;
	}
	totalChunkBytes -= c0.capacity;
	chunks.PopFront();

	while( lines.Num() > 0 && lines.Front().chunkId == evictChunkId )
	{
		const conLogLine_t& evicted = lines.Front();
		const uint8 flags = evicted.flags;
		if( ( flags & CON_FLAG_WARNING ) != 0 && totalWarnings > 0 )
		{
			totalWarnings--;
		}
		if( ( flags & CON_FLAG_ERROR ) != 0 )
		{
			if( totalErrors > 0 )
			{
				totalErrors--;
			}
			if( evicted.seq >= viewStartSeq && viewErrorCount > 0 )
			{
				viewErrorCount--;
			}
		}
		if( ( flags & CON_FLAG_HITCH ) != 0 && totalHitches > 0 )
		{
			totalHitches--;
		}
		lines.PopFront();
		baseSeq++;
		evictedLines++;
	}

	while( warnHitchSeqs.Num() > 0 && warnHitchSeqs.Front() < baseSeq )
	{
		warnHitchSeqs.PopFront();
	}

	if( viewStartSeq < baseSeq )
	{
		viewStartSeq = baseSeq;
	}

	RecomputeViewWarnStartIdx();
	evictionGeneration++;
}

/*
================
idConsoleLog::EvictFrontLinesToCap
================
*/
bool idConsoleLog::EvictFrontLinesToCap( uint32 maxLines )
{
	if( lines.Num() <= maxLines )
	{
		return false;
	}

	while( lines.Num() > maxLines )
	{
		const conLogLine_t& evicted = lines.Front();
		const uint8 flags = evicted.flags;
		if( ( flags & CON_FLAG_WARNING ) != 0 && totalWarnings > 0 )
		{
			totalWarnings--;
		}
		if( ( flags & CON_FLAG_ERROR ) != 0 )
		{
			if( totalErrors > 0 )
			{
				totalErrors--;
			}
			if( evicted.seq >= viewStartSeq && viewErrorCount > 0 )
			{
				viewErrorCount--;
			}
		}
		if( ( flags & CON_FLAG_HITCH ) != 0 && totalHitches > 0 )
		{
			totalHitches--;
		}
		if( chunks.Num() > 0 && evicted.chunkId == chunks.Front().chunkId && chunks.Front().lineCount > 0 )
		{
			chunks.Front().lineCount--;
		}
		lines.PopFront();
		baseSeq++;
		evictedLines++;
	}

	while( warnHitchSeqs.Num() > 0 && warnHitchSeqs.Front() < baseSeq )
	{
		warnHitchSeqs.PopFront();
	}

	if( viewStartSeq < baseSeq )
	{
		viewStartSeq = baseSeq;
	}

	// Keep front chunk maxVisLen / maxWarnVisLen exact after front-line trimming.
	if( chunks.Num() > 0 )
	{
		conLogChunk_t& frontChunk = chunks.Front();
		if( frontChunk.lineCount == 0 )
		{
			frontChunk.used = 0;
			frontChunk.maxVisLen = 0;
			frontChunk.maxWarnVisLen = 0;
		}
		else
		{
			uint32 maxAll = 0;
			uint32 maxWarn = 0;
			for( uint32 i = 0; i < lines.Num() && lines[ i ].chunkId == frontChunk.chunkId; i++ )
			{
				const conLogLine_t& ln = lines[ i ];
				if( ln.visLen > maxAll )
				{
					maxAll = ln.visLen;
				}
				if( ( ln.flags & CON_FLAG_WARN_HITCH_MASK ) != 0 && ln.visLen > maxWarn )
				{
					maxWarn = ln.visLen;
				}
			}
			frontChunk.maxVisLen = maxAll;
			frontChunk.maxWarnVisLen = maxWarn;
		}
	}

	RecomputeViewWarnStartIdx();
	evictionGeneration++;
	return true;
}

/*
================
idConsoleLog::EnsureChunkSpace
================
*/
bool idConsoleLog::EnsureChunkSpace( uint32 neededBytes, size_t maxBytes )
{
	size_t maxChunkBytes = 0;
	uint32 maxLines = 4096;
	ComputeBudgets( maxBytes, maxChunkBytes, maxLines );

	if( chunks.Num() > 0 )
	{
		const conLogChunk_t& back = chunks.Back();
		if( back.used + neededBytes <= back.capacity && back.lineCount < CON_MAX_LINES_PER_CHUNK )
		{
			// Still enforce line-count cap smoothly if lowered or reached mid-chunk.
			while( chunks.Num() > 1 && lines.Num() >= maxLines )
			{
				EvictOldestChunk();
			}
			return true;
		}
	}

	const uint32 newCap = ( neededBytes > CON_LOG_CHUNK_SIZE ) ? neededBytes : CON_LOG_CHUNK_SIZE;

	// Evict oldest chunks while text chunk bytes or live line count exceed their split budgets.
	// Never gate on grow-only ring AllocatedBytes() so short-line floods do not collapse chunk retention.
	while( chunks.Num() > 1 &&
		   ( ( totalChunkBytes + newCap ) > maxChunkBytes || lines.Num() >= maxLines ) )
	{
		EvictOldestChunk();
	}

	char* chunkMem = ( char* )Mem_Alloc( newCap, TAG_SYSTEM );
	if( chunkMem == NULL )
	{
		return false;
	}

	conLogChunk_t chunk;
	chunk.data = chunkMem;
	chunk.used = 0;
	chunk.capacity = newCap;
	chunk.lineCount = 0;
	chunk.maxVisLen = 0;
	chunk.maxWarnVisLen = 0;
	chunk.chunkId = nextChunkId++;
	if( !chunks.PushBack( chunk, 16 ) )
	{
		Mem_Free( chunkMem );
		nextChunkId--;
		return false;
	}
	totalChunkBytes += newCap;
	return true;
}

/*
================
idConsoleLog::CommitPendingLine
================
*/
void idConsoleLog::CommitPendingLine( size_t maxBytes, bool clearInheritedCarry )
{
	pendingBuf[ pendingLen ] = '\0';

	uint8 carryFlags = CON_FLAG_NONE;
	uint8 flags = ClassifyLine( pendingBuf, pendingLen, carryFlags );
	flags |= pendingMultiLineFlags;
	pendingMultiLineFlags = clearInheritedCarry ? carryFlags : ( pendingMultiLineFlags | carryFlags );

	const uint32 needed = pendingLen + 1;
	if( !EnsureChunkSpace( needed, maxBytes ) )
	{
		pendingLen = 0;
		pendingVisLen = 0;
		pendingBuf[ 0 ] = '\0';
		pendingInitialColor = activeColor;
		pendingFlags = CON_FLAG_NONE;
		return;
	}

	conLogChunk_t& chunk = chunks.Back();
	const uint32 offset = chunk.used;

	conLogLine_t line;
	line.seq = nextSeq;
	line.chunkId = chunk.chunkId;
	line.offset = offset;
	line.len = pendingLen;
	line.visLen = pendingVisLen;
	line.flags = flags;
	line.initialColor = pendingInitialColor;
	line.pad = 0;

	if( !lines.PushBack( line, 1024 ) )
	{
		pendingLen = 0;
		pendingVisLen = 0;
		pendingBuf[ 0 ] = '\0';
		pendingInitialColor = activeColor;
		pendingFlags = CON_FLAG_NONE;
		return;
	}

	memcpy( chunk.data + offset, pendingBuf, needed );
	chunk.used += needed;
	chunk.lineCount++;
	if( pendingVisLen > chunk.maxVisLen )
	{
		chunk.maxVisLen = pendingVisLen;
	}
	if( ( flags & CON_FLAG_WARN_HITCH_MASK ) != 0 && pendingVisLen > chunk.maxWarnVisLen )
	{
		chunk.maxWarnVisLen = pendingVisLen;
	}

	if( ( flags & CON_FLAG_WARNING ) != 0 )
	{
		totalWarnings++;
	}
	if( ( flags & CON_FLAG_ERROR ) != 0 )
	{
		totalErrors++;
		viewErrorCount++;
	}
	if( ( flags & CON_FLAG_HITCH ) != 0 )
	{
		totalHitches++;
	}
	if( ( flags & CON_FLAG_WARN_HITCH_MASK ) != 0 )
	{
		warnHitchSeqs.PushBack( line.seq, 256 );
	}

	nextSeq++;

	// Reset staging buffer and carry activeColor across \n within the same AppendText call.
	pendingLen = 0;
	pendingVisLen = 0;
	pendingBuf[ 0 ] = '\0';
	pendingInitialColor = activeColor;
	pendingFlags = CON_FLAG_NONE;
}

/*
================
idConsoleLog::AppendText
================
*/
void idConsoleLog::AppendText( const char* txt, size_t maxBytes )
{
	if( txt == NULL || txt[ 0 ] == '\0' )
	{
		return;
	}

	bool hadPendingCROnEntry = pendingCR;
	bool inheritedMultiLineFlags = ( pendingLen > 0 && pendingMultiLineFlags != CON_FLAG_NONE );
	bool inheritedActiveColor = ( pendingLen > 0 );
	if( pendingLen == 0 )
	{
		activeColor = ( uint8 )idStr::ColorIndex( C_COLOR_WHITE );
		pendingInitialColor = activeColor;
		pendingMultiLineFlags = CON_FLAG_NONE;
	}

	const char* p = txt;
	while( *p != '\0' )
	{
		if( pendingCR )
		{
			if( *p == '\n' )
			{
				pendingCR = false;
				if( inheritedActiveColor )
				{
					activeColor = ( uint8 )idStr::ColorIndex( C_COLOR_WHITE );
					inheritedActiveColor = false;
				}
				CommitPendingLine( maxBytes, inheritedMultiLineFlags );
				inheritedMultiLineFlags = false;
				hadPendingCROnEntry = false;
				p++;
				continue;
			}
			else if( *p == '\r' )
			{
				p++;
				continue;
			}
			else
			{
				// Progress overwrite: discard staged line and start from column 0.
				pendingCR = false;
				pendingLen = 0;
				pendingVisLen = 0;
				pendingBuf[ 0 ] = '\0';
				if( hadPendingCROnEntry )
				{
					activeColor = ( uint8 )idStr::ColorIndex( C_COLOR_WHITE );
					pendingMultiLineFlags = CON_FLAG_NONE;
					inheritedMultiLineFlags = false;
					inheritedActiveColor = false;
					hadPendingCROnEntry = false;
				}
				pendingInitialColor = activeColor;
				pendingFlags = CON_FLAG_NONE;
			}
		}

		if( *p == C_COLOR_ESCAPE && idStr::IsColor( p ) )
		{
			if( pendingLen + 2 > CON_MAX_SINGLE_LINE )
			{
				CommitPendingLine( maxBytes );
			}
			if( pendingLen == 0 )
			{
				pendingInitialColor = activeColor;
			}
			pendingBuf[ pendingLen++ ] = p[ 0 ];
			pendingBuf[ pendingLen++ ] = p[ 1 ];
			activeColor = Con_ColorFromEscapeChar( p[ 1 ] );
			inheritedActiveColor = false;
			p += 2;
			continue;
		}

		const unsigned char ch = ( unsigned char )*p;
		if( ch == '\r' )
		{
			pendingCR = true;
			p++;
			continue;
		}
		if( ch == '\n' )
		{
			if( inheritedActiveColor )
			{
				activeColor = ( uint8 )idStr::ColorIndex( C_COLOR_WHITE );
				inheritedActiveColor = false;
			}
			CommitPendingLine( maxBytes, inheritedMultiLineFlags );
			inheritedMultiLineFlags = false;
			hadPendingCROnEntry = false;
			p++;
			continue;
		}
		if( ch == '\t' )
		{
			const uint32 spaces = 4u - ( pendingVisLen & 3u );
			for( uint32 s = 0; s < spaces; s++ )
			{
				if( pendingLen >= CON_MAX_SINGLE_LINE )
				{
					CommitPendingLine( maxBytes );
				}
				if( pendingLen == 0 )
				{
					pendingInitialColor = activeColor;
				}
				pendingBuf[ pendingLen++ ] = ' ';
				pendingVisLen++;
			}
			p++;
			continue;
		}

		if( ch < 32 )
		{
			p++;
			continue;
		}

		if( pendingLen >= CON_MAX_SINGLE_LINE )
		{
			CommitPendingLine( maxBytes );
		}
		if( pendingLen == 0 )
		{
			pendingInitialColor = activeColor;
		}

		const uint32 avail = CON_MAX_SINGLE_LINE - pendingLen;
		const char* const runStart = p;
		uint32 runLen = 0;
		while( runLen < avail )
		{
			const unsigned char rc = ( unsigned char )runStart[ runLen ];
			if( rc < 32 || rc == ( unsigned char )C_COLOR_ESCAPE )
			{
				break;
			}
			runLen++;
		}
		if( runLen > 0 )
		{
			memcpy( pendingBuf + pendingLen, runStart, runLen );
			pendingLen += runLen;
			pendingVisLen += runLen;
			p += runLen;
		}
		else
		{
			// Literal '^' that was not a valid color escape (e.g. "^ " or trailing "^").
			pendingBuf[ pendingLen++ ] = *p++;
			pendingVisLen++;
		}
	}

	pendingBuf[ pendingLen ] = '\0';
	if( pendingLen > 0 )
	{
		uint8 dummyCarry = CON_FLAG_NONE;
		pendingFlags = ClassifyLine( pendingBuf, pendingLen, dummyCarry ) | pendingMultiLineFlags;
	}
	else
	{
		pendingFlags = CON_FLAG_NONE;
	}
}

/*
================
idConsoleLog::ClearView
================
*/
void idConsoleLog::ClearView()
{
	viewStartSeq = nextSeq;
	viewWarnStartIdx = warnHitchSeqs.Num();
	viewErrorCount = 0;
	pendingLen = 0;
	pendingVisLen = 0;
	pendingBuf[ 0 ] = '\0';
	pendingCR = false;
	pendingMultiLineFlags = CON_FLAG_NONE;
	activeColor = ( uint8 )idStr::ColorIndex( C_COLOR_WHITE );
	pendingInitialColor = activeColor;
	pendingFlags = CON_FLAG_NONE;
}

/*
================
idConsoleLog::EnforceBudget
================
*/
bool idConsoleLog::EnforceBudget( size_t maxBytes )
{
	size_t maxChunkBytes = 0;
	uint32 maxLines = 4096;
	ComputeBudgets( maxBytes, maxChunkBytes, maxLines );

	bool evictedAny = false;
	while( chunks.Num() > 1 && ( totalChunkBytes > maxChunkBytes || lines.Num() > maxLines ) )
	{
		EvictOldestChunk();
		evictedAny = true;
	}
	if( lines.Num() > maxLines )
	{
		if( EvictFrontLinesToCap( maxLines ) )
		{
			evictedAny = true;
		}
	}

	lines.ShrinkToFit( 4096 );
	warnHitchSeqs.ShrinkToFit( 256 );
	chunks.ShrinkToFit( 16 );
	return evictedAny;
}

/*
================
idConsoleLog::GetMaxCommittedVisLen
================
*/
uint32 idConsoleLog::GetMaxCommittedVisLen( uint64 fromSeq, bool warnHitchOnly ) const
{
	if( chunks.Num() == 0 || lines.Num() == 0 || fromSeq >= nextSeq )
	{
		return 0;
	}

	uint32 best = 0;
	if( fromSeq <= baseSeq )
	{
		for( uint32 c = 0; c < chunks.Num(); c++ )
		{
			const uint32 chunkMax = warnHitchOnly ? chunks[ c ].maxWarnVisLen : chunks[ c ].maxVisLen;
			if( chunkMax > best )
			{
				best = chunkMax;
			}
		}
		return best;
	}

	const uint64 rel64 = fromSeq - baseSeq;
	if( rel64 >= ( uint64 )lines.Num() )
	{
		return 0;
	}
	const uint32 rel = ( uint32 )rel64;
	const uint64 startChunkId = lines[ rel ].chunkId;

	for( uint32 i = rel; i < lines.Num() && lines[ i ].chunkId == startChunkId; i++ )
	{
		const conLogLine_t& ln = lines[ i ];
		if( warnHitchOnly && ( ln.flags & CON_FLAG_WARN_HITCH_MASK ) == 0 )
		{
			continue;
		}
		if( ln.visLen > best )
		{
			best = ln.visLen;
		}
	}
	for( uint32 c = 0; c < chunks.Num(); c++ )
	{
		if( chunks[ c ].chunkId > startChunkId )
		{
			const uint32 chunkMax = warnHitchOnly ? chunks[ c ].maxWarnVisLen : chunks[ c ].maxVisLen;
			if( chunkMax > best )
			{
				best = chunkMax;
			}
		}
	}
	return best;
}

/*
================
idConsoleLog::GetPendingLineMeta
================
*/
conLogLine_t idConsoleLog::GetPendingLineMeta() const
{
	conLogLine_t line;
	line.seq = nextSeq;
	line.chunkId = CON_PENDING_CHUNK_SENTINEL;
	line.offset = 0;
	line.len = pendingLen;
	line.visLen = pendingVisLen;
	line.flags = pendingFlags;
	line.initialColor = pendingInitialColor;
	line.pad = 0;
	return line;
}

/*
================
idConsoleLog::GetViewErrorCount
================
*/
uint64 idConsoleLog::GetViewErrorCount() const
{
	uint64 count = viewErrorCount;
	if( pendingLen > 0 && ( pendingFlags & CON_FLAG_ERROR ) != 0 )
	{
		count++;
	}
	return count;
}

/*
================
idConsoleLog::GetViewAllCount
================
*/
uint64 idConsoleLog::GetViewAllCount() const
{
	const uint64 committed = ( nextSeq >= viewStartSeq ) ? ( nextSeq - viewStartSeq ) : 0;
	return committed + ( ( pendingLen > 0 ) ? 1ULL : 0ULL );
}

/*
================
idConsoleLog::GetViewWarnHitchCount
================
*/
uint64 idConsoleLog::GetViewWarnHitchCount() const
{
	const uint64 committed = ( warnHitchSeqs.Num() >= viewWarnStartIdx ) ? ( uint64 )( warnHitchSeqs.Num() - viewWarnStartIdx ) : 0;
	if( pendingLen > 0 && ( pendingFlags & CON_FLAG_WARN_HITCH_MASK ) != 0 )
	{
		return committed + 1ULL;
	}
	return committed;
}

/*
================
idConsoleLog::GetSessionAllCount
================
*/
uint64 idConsoleLog::GetSessionAllCount() const
{
	const uint64 committed = ( nextSeq >= baseSeq ) ? ( nextSeq - baseSeq ) : 0;
	return committed + ( ( pendingLen > 0 ) ? 1ULL : 0ULL );
}

/*
================
idConsoleLog::GetSessionWarnHitchCount
================
*/
uint64 idConsoleLog::GetSessionWarnHitchCount() const
{
	const uint64 committed = ( uint64 )warnHitchSeqs.Num();
	if( pendingLen > 0 && ( pendingFlags & CON_FLAG_WARN_HITCH_MASK ) != 0 )
	{
		return committed + 1ULL;
	}
	return committed;
}

/*
================
idConsoleLog::GetLineText
================
*/
const char* idConsoleLog::GetLineText( const conLogLine_t& line ) const
{
	if( line.chunkId == CON_PENDING_CHUNK_SENTINEL )
	{
		return pendingBuf;
	}
	if( chunks.Num() == 0 )
	{
		return "";
	}
	const uint64 firstId = chunks.Front().chunkId;
	if( line.chunkId < firstId )
	{
		return "";
	}
	const uint64 idx = line.chunkId - firstId;
	if( idx >= ( uint64 )chunks.Num() )
	{
		return "";
	}
	const conLogChunk_t& c = chunks[ ( uint32 )idx ];
	if( c.data == NULL || line.offset + line.len > c.used )
	{
		return "";
	}
	return c.data + line.offset;
}

/*
================
idConsoleLog::GetLineBySeq
================
*/
bool idConsoleLog::GetLineBySeq( uint64 seq, conLogLine_t& outLine, const char*& outText ) const
{
	if( seq >= baseSeq && seq < nextSeq )
	{
		const uint64 rel = seq - baseSeq;
		if( rel < ( uint64 )lines.Num() )
		{
			outLine = lines[ ( uint32 )rel ];
			outText = GetLineText( outLine );
			if( outLine.len > 0 && ( outText == NULL || outText[ 0 ] == '\0' ) )
			{
				return false;
			}
			return true;
		}
	}
	if( seq == nextSeq && pendingLen > 0 )
	{
		outLine = GetPendingLineMeta();
		outText = pendingBuf;
		return true;
	}
	return false;
}

/*
================
idConsoleLog::BuildStrippedExportBuffer
================
*/
bool idConsoleLog::BuildStrippedExportBuffer( bool warnHitchOnly, bool crlfLineEndings, char*& outBuf, size_t& outLen, uint64& outLineCount, bool viewOnly ) const
{
	outBuf = NULL;
	outLen = 0;
	outLineCount = 0;

	const size_t eolBytes = crlfLineEndings ? 2 : 1;
	const uint32 startLineIdx = ( viewOnly && viewStartSeq > baseSeq )
								? ( ( ( viewStartSeq - baseSeq ) < ( uint64 )lines.Num() ) ? ( uint32 )( viewStartSeq - baseSeq ) : lines.Num() )
								: 0;
	const uint32 startWarnIdx = viewOnly ? viewWarnStartIdx : 0;

	// Pass 1: exact upper-bound byte size (raw len + eol per line) for single allocation.
	size_t maxNeeded = 1;
	uint64 count = 0;
	if( !warnHitchOnly )
	{
		for( uint32 i = startLineIdx; i < lines.Num(); i++ )
		{
			const size_t add = ( size_t )lines[ i ].len + eolBytes;
			if( add < eolBytes || add > SIZE_MAX - maxNeeded )
			{
				return false;
			}
			maxNeeded += add;
			count++;
		}
		if( pendingLen > 0 )
		{
			const size_t add = ( size_t )pendingLen + eolBytes;
			if( add < eolBytes || add > SIZE_MAX - maxNeeded )
			{
				return false;
			}
			maxNeeded += add;
			count++;
		}
	}
	else
	{
		for( uint32 i = startWarnIdx; i < warnHitchSeqs.Num(); i++ )
		{
			conLogLine_t line;
			const char* text = NULL;
			if( GetLineBySeq( warnHitchSeqs[ i ], line, text ) )
			{
				const size_t add = ( size_t )line.len + eolBytes;
				if( add < eolBytes || add > SIZE_MAX - maxNeeded )
				{
					return false;
				}
				maxNeeded += add;
				count++;
			}
		}
		if( pendingLen > 0 && ( pendingFlags & CON_FLAG_WARN_HITCH_MASK ) != 0 )
		{
			const size_t add = ( size_t )pendingLen + eolBytes;
			if( add < eolBytes || add > SIZE_MAX - maxNeeded )
			{
				return false;
			}
			maxNeeded += add;
			count++;
		}
	}

	char* buf = ( char* )Mem_Alloc( maxNeeded, TAG_SYSTEM );
	if( buf == NULL )
	{
		return false;
	}

	size_t writePos = 0;
	auto appendExportLine = [&]( const char* text, uint32 len )
	{
		if( text == NULL )
		{
			text = "";
		}
		// maxNeeded starts at 1 for the trailing NUL, so (maxNeeded - writePos) > eolBytes
		// always leaves at least 1 byte for Con_StripLineColors' NUL (later overwritten by EOL)
		// and guarantees space for EOL + the final buf[writePos] = '\0'.
		if( len > 0 && writePos < maxNeeded && ( maxNeeded - writePos ) > eolBytes )
		{
			const size_t stripCap64 = ( maxNeeded - writePos ) - eolBytes;
			const uint32 stripCap = ( stripCap64 > ( size_t )UINT32_MAX ) ? UINT32_MAX : ( uint32 )stripCap64;
			const uint32 written = Con_StripLineColors( text, len, buf + writePos, stripCap );
			writePos += written;
		}
		if( writePos < maxNeeded && ( maxNeeded - writePos ) > eolBytes )
		{
			if( crlfLineEndings )
			{
				buf[ writePos++ ] = '\r';
			}
			buf[ writePos++ ] = '\n';
		}
	};

	if( !warnHitchOnly )
	{
		for( uint32 i = startLineIdx; i < lines.Num(); i++ )
		{
			const conLogLine_t& line = lines[ i ];
			appendExportLine( GetLineText( line ), line.len );
		}
		if( pendingLen > 0 )
		{
			appendExportLine( pendingBuf, pendingLen );
		}
	}
	else
	{
		for( uint32 i = startWarnIdx; i < warnHitchSeqs.Num(); i++ )
		{
			conLogLine_t line;
			const char* text = NULL;
			if( GetLineBySeq( warnHitchSeqs[ i ], line, text ) )
			{
				appendExportLine( text, line.len );
			}
		}
		if( pendingLen > 0 && ( pendingFlags & CON_FLAG_WARN_HITCH_MASK ) != 0 )
		{
			appendExportLine( pendingBuf, pendingLen );
		}
	}

	buf[ writePos ] = '\0';
	outBuf = buf;
	outLen = writePos;
	outLineCount = count;
	return true;
}

/*
===============================================================================

	idConsoleWrapCache

===============================================================================
*/

idConsoleWrapCache::idConsoleWrapCache() :
	rows( NULL ),
	rowCount( 0 ),
	rowCap( 0 ),
	firstRow( 0 ),
	committedRowCount( 0 ),
	committedMaxVisLen( 0 ),
	maxVisLen( 0 ),
	fullRebuildCount( 0 ),
	cachedMaxCols( 0 ),
	cachedWarnHitchOnly( false ),
	cachedWordWrap( true ),
	cachedViewStartSeq( 0 ),
	cachedEvictionGen( 0 ),
	lastCommittedSeq( 0 ),
	lastCommittedWarnIdx( 0 ),
	initialized( false )
{
}

idConsoleWrapCache::~idConsoleWrapCache()
{
	if( rows != NULL )
	{
		Shutdown();
	}
}

void idConsoleWrapCache::Shutdown()
{
	if( rows != NULL )
	{
		Mem_Free( rows );
		rows = NULL;
	}
	rowCount = 0;
	rowCap = 0;
	firstRow = 0;
	committedRowCount = 0;
	committedMaxVisLen = 0;
	maxVisLen = 0;
	fullRebuildCount = 0;
	cachedMaxCols = 0;
	cachedWarnHitchOnly = false;
	cachedWordWrap = true;
	cachedViewStartSeq = 0;
	cachedEvictionGen = 0;
	lastCommittedSeq = 0;
	lastCommittedWarnIdx = 0;
	initialized = false;
}

void idConsoleWrapCache::CompactFront()
{
	if( firstRow == 0 )
	{
		return;
	}
	const uint32 live = ( rowCount > firstRow ) ? ( rowCount - firstRow ) : 0;
	const uint32 liveCommitted = ( committedRowCount > firstRow ) ? ( committedRowCount - firstRow ) : 0;
	if( live > 0 )
	{
		memmove( rows, rows + firstRow, ( size_t )live * sizeof( conVisualRow_t ) );
	}
	rowCount = live;
	committedRowCount = liveCommitted;
	firstRow = 0;
}

void idConsoleWrapCache::ShrinkIfOversized()
{
	const uint32 live = ( rowCount > firstRow ) ? ( rowCount - firstRow ) : 0;
	if( rows == NULL || rowCap <= 16384u || live >= ( rowCap / 4u ) )
	{
		return;
	}
	const uint32 minNeed = ( live + 256u > 4096u ) ? ( live + 256u ) : 4096u;
	uint32 targetCap = 4096u;
	while( targetCap < minNeed && targetCap < rowCap )
	{
		if( targetCap >= ( 1u << 30 ) )
		{
			return;
		}
		targetCap <<= 1;
	}
	if( targetCap >= rowCap )
	{
		return;
	}
	conVisualRow_t* newRows = ( conVisualRow_t* )Mem_Alloc( ( size_t )targetCap * sizeof( conVisualRow_t ), TAG_SYSTEM );
	if( newRows == NULL )
	{
		return;
	}
	if( live > 0 )
	{
		memcpy( newRows, rows + firstRow, ( size_t )live * sizeof( conVisualRow_t ) );
	}
	Mem_Free( rows );
	rows = newRows;
	rowCap = targetCap;
	rowCount = live;
	committedRowCount = live;
	firstRow = 0;
}

void idConsoleWrapCache::PushRow( const conVisualRow_t& row )
{
	if( rowCount == rowCap )
	{
		// Reclaim dead front slots in-place before growing backing array.
		if( firstRow > 0 && ( rowCount - firstRow ) < ( rowCap / 2 ) )
		{
			CompactFront();
		}
		else
		{
			const uint32 live = ( rowCount > firstRow ) ? ( rowCount - firstRow ) : 0;
			const uint32 newCap = ( rowCap == 0 ) ? 1024 : ( rowCap * 2 );
			conVisualRow_t* newRows = ( conVisualRow_t* )Mem_Alloc( ( size_t )newCap * sizeof( conVisualRow_t ), TAG_SYSTEM );
			if( newRows == NULL )
			{
				return;
			}
			if( live > 0 )
			{
				memcpy( newRows, rows + firstRow, ( size_t )live * sizeof( conVisualRow_t ) );
			}
			if( rows != NULL )
			{
				Mem_Free( rows );
			}
			rows = newRows;
			rowCap = newCap;
			committedRowCount = ( committedRowCount > firstRow ) ? ( committedRowCount - firstRow ) : 0;
			rowCount = live;
			firstRow = 0;
		}
	}
	rows[ rowCount++ ] = row;
}

void idConsoleWrapCache::AppendRowsForLine( const conLogLine_t& line, const char* text, uint32 maxCols, bool wordWrap )
{
	if( line.visLen > maxVisLen )
	{
		maxVisLen = line.visLen;
	}

	// O(1) fast path: no wrapping needed or line fits in one visual row.
	if( !wordWrap || line.visLen <= maxCols )
	{
		conVisualRow_t r;
		r.lineSeq = line.seq;
		r.byteOffset = 0;
		r.byteLen = ( uint16 )line.len;
		r.startColor = line.initialColor;
		r.isContinuation = 0;
		PushRow( r );
		return;
	}

	const uint32 len = line.len;
	uint32 rowStart = 0;
	uint8 rowStartColor = line.initialColor;
	uint8 curColor = line.initialColor;
	uint32 col = 0;
	uint32 lastBreakPos = 0;
	uint8 lastBreakColor = line.initialColor;
	uint8 isCont = 0;

	uint32 i = 0;
	while( i < len )
	{
		if( Con_IsColorSlice( text, i, len ) )
		{
			curColor = Con_ColorFromEscapeChar( text[ i + 1 ] );
			i += 2;
			continue;
		}

		if( col >= maxCols )
		{
			uint32 splitPos = i;
			uint8 splitColor = curColor;
			if( lastBreakPos > rowStart )
			{
				splitPos = lastBreakPos;
				splitColor = lastBreakColor;
			}

			conVisualRow_t r;
			r.lineSeq = line.seq;
			r.byteOffset = rowStart;
			r.byteLen = ( uint16 )( splitPos - rowStart );
			r.startColor = rowStartColor;
			r.isContinuation = isCont;
			PushRow( r );

			rowStart = splitPos;
			rowStartColor = splitColor;
			i = splitPos;
			curColor = splitColor;
			col = 0;
			lastBreakPos = 0;
			lastBreakColor = splitColor;
			isCont = 1;
			continue;
		}

		const char ch = text[ i ];
		col++;
		i++;

		if( ch == ' ' || ch == '|' )
		{
			lastBreakPos = i;
			lastBreakColor = curColor;
		}
	}

	if( rowStart < len || isCont == 0 )
	{
		conVisualRow_t r;
		r.lineSeq = line.seq;
		r.byteOffset = rowStart;
		r.byteLen = ( uint16 )( len - rowStart );
		r.startColor = rowStartColor;
		r.isContinuation = isCont;
		PushRow( r );
	}
}

void idConsoleWrapCache::Update( const idConsoleLog& log, uint32 maxCols, bool warnHitchOnly, bool wordWrap, uint32* outDroppedFrontRows )
{
	if( outDroppedFrontRows != NULL )
	{
		*outDroppedFrontRows = 0;
	}

	const uint32 safeMaxCols = ( maxCols < 8 ) ? 8 : maxCols;
	const uint64 viewStart = log.GetViewStartSeq();
	const uint64 baseSeq = log.GetBaseSeq();
	const uint64 activeStartSeq = ( viewStart > baseSeq ) ? viewStart : baseSeq;
	const uint64 evictGen = log.GetEvictionGeneration();

	const bool colsAffectLayout = wordWrap && ( cachedMaxCols != safeMaxCols );
	const bool needFullRebuild = !initialized ||
								 colsAffectLayout ||
								 cachedWarnHitchOnly != warnHitchOnly ||
								 cachedWordWrap != wordWrap ||
								 cachedViewStartSeq > viewStart ||
								 lastCommittedSeq < cachedViewStartSeq ||
								 lastCommittedSeq > log.GetNextSeq();

	if( needFullRebuild )
	{
		rowCount = 0;
		firstRow = 0;
		committedRowCount = 0;
		committedMaxVisLen = 0;
		maxVisLen = 0;
		cachedMaxCols = safeMaxCols;
		cachedWarnHitchOnly = warnHitchOnly;
		cachedWordWrap = wordWrap;
		cachedViewStartSeq = viewStart;
		cachedEvictionGen = evictGen;
		lastCommittedSeq = activeStartSeq;
		lastCommittedWarnIdx = log.GetViewWarnStartIdx();
		initialized = true;
		fullRebuildCount++;
	}
	else
	{
		// Drop any previous trailing virtual rows for uncommitted pendingBuf.
		rowCount = committedRowCount;
		maxVisLen = committedMaxVisLen;

		// O(dropped) front eviction / forward ClearView without rebuilding surviving rows.
		if( cachedEvictionGen != evictGen || cachedViewStartSeq < viewStart )
		{
			uint32 dropped = 0;
			uint32 maxDroppedByteLen = 0;
			while( firstRow < committedRowCount && rows[ firstRow ].lineSeq < activeStartSeq )
			{
				if( rows[ firstRow ].byteLen > maxDroppedByteLen )
				{
					maxDroppedByteLen = rows[ firstRow ].byteLen;
				}
				firstRow++;
				dropped++;
			}
			if( outDroppedFrontRows != NULL )
			{
				*outDroppedFrontRows = dropped;
			}
			if( firstRow == committedRowCount )
			{
				rowCount = 0;
				firstRow = 0;
				committedRowCount = 0;
				committedMaxVisLen = 0;
				maxVisLen = 0;
			}
			else
			{
				if( firstRow >= ( rowCount / 2 ) && firstRow >= 4096 )
				{
					CompactFront();
				}
				if( dropped > 0 && ( wordWrap || maxDroppedByteLen >= committedMaxVisLen ) )
				{
					committedMaxVisLen = log.GetMaxCommittedVisLen( activeStartSeq, warnHitchOnly );
					maxVisLen = committedMaxVisLen;
				}
			}

			if( lastCommittedSeq < activeStartSeq )
			{
				lastCommittedSeq = activeStartSeq;
			}
			if( warnHitchOnly )
			{
				lastCommittedWarnIdx = log.LowerBoundWarnSeq( lastCommittedSeq );
			}
			cachedEvictionGen = evictGen;
			cachedViewStartSeq = viewStart;
		}
	}

	// Incremental append for newly committed lines
	if( !warnHitchOnly )
	{
		const uint64 endSeq = log.GetNextSeq();
		for( uint64 seq = lastCommittedSeq; seq < endSeq; seq++ )
		{
			conLogLine_t line;
			const char* text = NULL;
			if( log.GetLineBySeq( seq, line, text ) )
			{
				AppendRowsForLine( line, text, safeMaxCols, wordWrap );
			}
		}
		lastCommittedSeq = endSeq;
	}
	else
	{
		const uint32 warnTotal = log.GetWarnHitchSeqCount();
		if( lastCommittedWarnIdx < log.GetViewWarnStartIdx() )
		{
			lastCommittedWarnIdx = log.GetViewWarnStartIdx();
		}
		for( uint32 i = lastCommittedWarnIdx; i < warnTotal; i++ )
		{
			const uint64 seq = log.GetWarnHitchSeqAt( i );
			conLogLine_t line;
			const char* text = NULL;
			if( log.GetLineBySeq( seq, line, text ) )
			{
				AppendRowsForLine( line, text, safeMaxCols, wordWrap );
			}
		}
		lastCommittedWarnIdx = warnTotal;
		lastCommittedSeq = log.GetNextSeq();
	}

	committedRowCount = rowCount;
	committedMaxVisLen = maxVisLen;
	ShrinkIfOversized();

	// Append optional trailing virtual line for uncommitted pendingBuf
	if( log.HasPendingLine() )
	{
		const conLogLine_t pend = log.GetPendingLineMeta();
		if( !warnHitchOnly || ( pend.flags & CON_FLAG_WARN_HITCH_MASK ) != 0 )
		{
			AppendRowsForLine( pend, log.GetPendingLineText(), safeMaxCols, wordWrap );
		}
	}
}
