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

#ifndef __CONSOLE_LOG_H__
#define __CONSOLE_LOG_H__

/*
===============================================================================

	Structured Dev Console Session Log & Wrap Cache

	Zero ImGui / zero renderer dependencies.
	Chunked char arena + power-of-2 ring buffers with bounded-cap eviction,
	single-pass line classification, color-stripped export, and incremental
	visual row wrap caching with O(dropped) front eviction.

===============================================================================
*/

static const uint32 CON_LOG_CHUNK_SIZE		= 256 * 1024;
static const uint32 CON_MAX_SINGLE_LINE		= 16 * 1024;
static const uint32 CON_MAX_LINES_PER_CHUNK	= 8192;

enum conLogFlags_t : uint8
{
	CON_FLAG_NONE				= 0,
	CON_FLAG_WARNING			= 1 << 0,
	CON_FLAG_ERROR				= 1 << 1,
	CON_FLAG_HITCH				= 1 << 2,
	CON_FLAG_COMMAND			= 1 << 3,
	CON_FLAG_WARN_HITCH_MASK	= CON_FLAG_WARNING | CON_FLAG_ERROR | CON_FLAG_HITCH
};

struct conLogChunk_t
{
	char*		data;
	uint32		used;
	uint32		capacity;
	uint32		lineCount;
	uint32		maxVisLen;
	uint32		maxWarnVisLen;
	uint64		chunkId;
};

struct conLogLine_t
{
	uint64		seq;
	uint64		chunkId;
	uint32		offset;
	uint32		len;
	uint32		visLen;
	uint8		flags;
	uint8		initialColor;
	uint16		pad;
};

struct conVisualRow_t
{
	uint64		lineSeq;
	uint32		byteOffset;
	uint16		byteLen;
	uint8		startColor;
	uint8		isContinuation;
};

// Strips Doom ^0..^9 color codes from src[0..len) into dst[0..dstCap), always NUL-terminating when dstCap > 0.
// Returns the number of bytes written (excluding NUL).
uint32 Con_StripLineColors( const char* src, uint32 len, char* dst, uint32 dstCap );

/*
===============================================================================
	Power-of-2 ring buffer allocated via Mem_Alloc( TAG_SYSTEM ) / Mem_Free.
===============================================================================
*/
template< typename T >
class idConRingBuf
{
public:
	idConRingBuf() : data( NULL ), cap( 0 ), head( 0 ), count( 0 ) {}
	~idConRingBuf()
	{
		if( data != NULL )
		{
			Shutdown();
		}
	}

	void Shutdown()
	{
		if( data != NULL )
		{
			Mem_Free( data );
			data = NULL;
		}
		cap = 0;
		head = 0;
		count = 0;
	}

	void Clear()
	{
		head = 0;
		count = 0;
	}

	bool PushBack( const T& val, uint32 initialCap = 64 )
	{
		if( count == cap )
		{
			if( !Grow( ( cap == 0 ) ? initialCap : ( cap * 2 ) ) )
			{
				return false;
			}
		}
		data[ ( head + count ) & ( cap - 1 ) ] = val;
		count++;
		return true;
	}

	void PopFront()
	{
		assert( count > 0 );
		head = ( head + 1 ) & ( cap - 1 );
		count--;
	}

	T& operator[]( uint32 idx )
	{
		assert( idx < count );
		return data[ ( head + idx ) & ( cap - 1 ) ];
	}

	const T& operator[]( uint32 idx ) const
	{
		assert( idx < count );
		return data[ ( head + idx ) & ( cap - 1 ) ];
	}

	T& Front()
	{
		assert( count > 0 );
		return data[ head ];
	}

	const T& Front() const
	{
		assert( count > 0 );
		return data[ head ];
	}

	T& Back()
	{
		assert( count > 0 );
		return data[ ( head + count - 1 ) & ( cap - 1 ) ];
	}

	const T& Back() const
	{
		assert( count > 0 );
		return data[ ( head + count - 1 ) & ( cap - 1 ) ];
	}

	uint32 Num() const
	{
		return count;
	}

	uint32 Capacity() const
	{
		return cap;
	}

	size_t AllocatedBytes() const
	{
		return ( size_t )cap * sizeof( T );
	}

	void ShrinkToFit( uint32 minCap )
	{
		if( data == NULL || cap <= minCap || count > ( cap / 4 ) )
		{
			return;
		}
		const uint32 need = ( count * 2u > minCap ) ? ( count * 2u ) : minCap;
		uint32 targetCap = 16;
		while( targetCap < need && targetCap < cap )
		{
			if( targetCap >= ( 1u << 30 ) )
			{
				return;
			}
			targetCap <<= 1;
		}
		if( targetCap >= cap )
		{
			return;
		}
		T* newData = ( T* )Mem_Alloc( ( size_t )targetCap * sizeof( T ), TAG_SYSTEM );
		if( newData == NULL )
		{
			return;
		}
		if( count > 0 )
		{
			const uint32 firstPart = ( count < ( cap - head ) ) ? count : ( cap - head );
			memcpy( newData, data + head, ( size_t )firstPart * sizeof( T ) );
			if( count > firstPart )
			{
				memcpy( newData + firstPart, data, ( size_t )( count - firstPart ) * sizeof( T ) );
			}
		}
		Mem_Free( data );
		data = newData;
		cap = targetCap;
		head = 0;
	}

private:
	idConRingBuf( const idConRingBuf& );
	idConRingBuf& operator=( const idConRingBuf& );

	bool Grow( uint32 newCap )
	{
		uint32 pow2 = 16;
		while( pow2 < newCap )
		{
			if( pow2 >= ( 1u << 30 ) )
			{
				return false;
			}
			pow2 <<= 1;
		}
		T* newData = ( T* )Mem_Alloc( ( size_t )pow2 * sizeof( T ), TAG_SYSTEM );
		if( newData == NULL )
		{
			return false;
		}
		if( count > 0 )
		{
			const uint32 firstPart = ( count < ( cap - head ) ) ? count : ( cap - head );
			memcpy( newData, data + head, ( size_t )firstPart * sizeof( T ) );
			if( count > firstPart )
			{
				memcpy( newData + firstPart, data, ( size_t )( count - firstPart ) * sizeof( T ) );
			}
		}
		if( data != NULL )
		{
			Mem_Free( data );
		}
		data = newData;
		cap = pow2;
		head = 0;
		return true;
	}

	T*			data;
	uint32		cap;
	uint32		head;
	uint32		count;
};

/*
===============================================================================
	idConsoleLog
===============================================================================
*/
class idConsoleLog
{
public:
	idConsoleLog();
	~idConsoleLog();

	void			Shutdown();

	void			AppendText( const char* txt, size_t maxBytes );
	void			ClearView();
	bool			EnforceBudget( size_t maxBytes );

	// Classify a raw line slice [line, line + len) (does not require NUL termination; may contain Doom ^X color codes and optional timestamp).
	// outMultiLineCarryFlags receives flags that carry across '\n' within the same AppendText() call (and into an unterminated partial continuation until its '\n').
	static uint8	ClassifyLine( const char* line, uint32 len, uint8& outMultiLineCarryFlags );

	uint64			GetBaseSeq() const { return baseSeq; }
	uint64			GetNextSeq() const { return nextSeq; }
	uint64			GetViewStartSeq() const { return viewStartSeq; }
	uint64			GetEvictionGeneration() const { return evictionGeneration; }

	size_t			GetTotalChunkBytes() const { return totalChunkBytes; }
	size_t			GetTotalAllocatedBytes() const;
	uint32			GetChunkCount() const { return chunks.Num(); }
	uint32			GetLiveLineCount() const { return lines.Num(); }

	uint64			GetTotalWarnings() const { return totalWarnings; }
	uint64			GetTotalErrors() const { return totalErrors; }
	uint64			GetTotalHitches() const { return totalHitches; }
	uint64			GetViewErrorCount() const;
	uint64			GetEvictedLines() const { return evictedLines; }

	bool			HasPendingLine() const { return pendingLen > 0; }
	conLogLine_t	GetPendingLineMeta() const;
	const char*		GetPendingLineText() const { return pendingBuf; }

	uint64			GetViewAllCount() const;
	uint64			GetViewWarnHitchCount() const;
	uint64			GetSessionAllCount() const;
	uint64			GetSessionWarnHitchCount() const;

	uint32			GetWarnHitchSeqCount() const { return warnHitchSeqs.Num(); }
	uint32			GetViewWarnStartIdx() const { return viewWarnStartIdx; }
	uint64			GetWarnHitchSeqAt( uint32 idx ) const { return warnHitchSeqs[ idx ]; }
	uint32			LowerBoundWarnSeq( uint64 targetSeq ) const;
	uint32			GetMaxCommittedVisLen( uint64 fromSeq, bool warnHitchOnly = false ) const;

	// O(1) lookup by sequence number (supports committed [baseSeq, nextSeq) and optional pending line at nextSeq).
	bool			GetLineBySeq( uint64 seq, conLogLine_t& outLine, const char*& outText ) const;
	const char*		GetLineText( const conLogLine_t& line ) const;

	// Snapshots color-stripped unwrapped logical lines into a caller-freed Mem_Alloc buffer (free with Mem_Free).
	// Safe to call under consoleMutex. If viewOnly is true, exports from viewStartSeq onward; otherwise full session.
	bool			BuildStrippedExportBuffer( bool warnHitchOnly, bool crlfLineEndings, char*& outBuf, size_t& outLen, uint64& outLineCount, bool viewOnly = false ) const;

private:
	idConsoleLog( const idConsoleLog& );
	idConsoleLog& operator=( const idConsoleLog& );

	static void		ComputeBudgets( size_t maxBytes, size_t& outMaxChunkBytes, uint32& outMaxLines );

	void			CommitPendingLine( size_t maxBytes, bool clearInheritedCarry = false );
	bool			EnsureChunkSpace( uint32 neededBytes, size_t maxBytes );
	void			EvictOldestChunk();
	bool			EvictFrontLinesToCap( uint32 maxLines );
	void			RecomputeViewWarnStartIdx();

	idConRingBuf<conLogChunk_t>	chunks;
	idConRingBuf<conLogLine_t>	lines;
	idConRingBuf<uint64>		warnHitchSeqs;

	uint64			nextChunkId;
	uint64			baseSeq;
	uint64			nextSeq;
	uint64			viewStartSeq;
	uint32			viewWarnStartIdx;
	uint64			evictionGeneration;

	size_t			totalChunkBytes;
	uint64			totalWarnings;
	uint64			totalErrors;
	uint64			totalHitches;
	uint64			viewErrorCount;
	uint64			evictedLines;

	char			pendingBuf[ CON_MAX_SINGLE_LINE + 1 ];
	uint32			pendingLen;
	uint32			pendingVisLen;
	uint8			pendingInitialColor;
	uint8			activeColor;
	bool			pendingCR;
	uint8			pendingMultiLineFlags;
	uint8			pendingFlags;
};

/*
===============================================================================
	idConsoleWrapCache
===============================================================================
*/
class idConsoleWrapCache
{
public:
	idConsoleWrapCache();
	~idConsoleWrapCache();

	void					Shutdown();
	void					Update( const idConsoleLog& log, uint32 maxCols, bool warnHitchOnly, bool wordWrap, uint32* outDroppedFrontRows = NULL );

	uint32					GetRowCount() const { return ( rowCount > firstRow ) ? ( rowCount - firstRow ) : 0; }
	const conVisualRow_t&	GetRow( uint32 idx ) const
	{
		assert( idx < GetRowCount() );
		return rows[ firstRow + idx ];
	}
	uint32					GetMaxVisLen() const { return maxVisLen; }
	uint64					GetFullRebuildCount() const { return fullRebuildCount; }

private:
	idConsoleWrapCache( const idConsoleWrapCache& );
	idConsoleWrapCache& operator=( const idConsoleWrapCache& );

	void					CompactFront();
	void					ShrinkIfOversized();
	void					PushRow( const conVisualRow_t& row );
	void					AppendRowsForLine( const conLogLine_t& line, const char* text, uint32 maxCols, bool wordWrap );

	conVisualRow_t*			rows;
	uint32					rowCount;
	uint32					rowCap;
	uint32					firstRow;
	uint32					committedRowCount;
	uint32					committedMaxVisLen;
	uint32					maxVisLen;
	uint64					fullRebuildCount;

	uint32					cachedMaxCols;
	bool					cachedWarnHitchOnly;
	bool					cachedWordWrap;
	uint64					cachedViewStartSeq;
	uint64					cachedEvictionGen;
	uint64					lastCommittedSeq;
	uint32					lastCommittedWarnIdx;
	bool					initialized;
};

#endif /* !__CONSOLE_LOG_H__ */
