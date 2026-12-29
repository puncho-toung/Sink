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

#include "ConsoleCompletion.h"
#include "ConsoleHistory.h"

#include <cmath>

namespace
{
const int CON_INT16_MAX = 32767;

/*
========================
Con_IsAsciiSpace
True for ASCII whitespace and control bytes (0x01..0x20); preserves UTF-8 bytes >= 0x80.
========================
*/
ID_INLINE bool Con_IsAsciiSpace( char c )
{
	const uint8 uc = static_cast<uint8>( c );
	return ( uc != 0 && uc <= 0x20 );
}

/*
========================
Con_AsciiLower
Unsigned ASCII case folding (avoids signed char UB with tolower()).
========================
*/
ID_INLINE uint8 Con_AsciiLower( char c )
{
	const uint8 uc = static_cast<uint8>( c );
	return ( uc >= static_cast<uint8>( 'A' ) && uc <= static_cast<uint8>( 'Z' ) )
		? static_cast<uint8>( uc + ( 'a' - 'A' ) )
		: uc;
}

/*
========================
Con_IsAsciiLower
========================
*/
ID_INLINE bool Con_IsAsciiLower( char c )
{
	const uint8 uc = static_cast<uint8>( c );
	return ( uc >= static_cast<uint8>( 'a' ) && uc <= static_cast<uint8>( 'z' ) );
}

/*
========================
Con_IsAsciiUpper
========================
*/
ID_INLINE bool Con_IsAsciiUpper( char c )
{
	const uint8 uc = static_cast<uint8>( c );
	return ( uc >= static_cast<uint8>( 'A' ) && uc <= static_cast<uint8>( 'Z' ) );
}

/*
========================
Con_ClampInt16
========================
*/
ID_INLINE int16 Con_ClampInt16( int v )
{
	if( v < 0 )
	{
		return 0;
	}
	if( v > CON_INT16_MAX )
	{
		return static_cast<int16>( CON_INT16_MAX );
	}
	return static_cast<int16>( v );
}

/*
========================
Con_IsWordBoundary
True when pos > 0 follows a delimiter ('_', '/', '.', '-') or an ASCII lower->Upper transition.
========================
*/
ID_INLINE bool Con_IsWordBoundary( const char* s, int pos )
{
	if( pos <= 0 )
	{
		return false;
	}
	const char prev = s[pos - 1];
	if( prev == '_' || prev == '/' || prev == '.' || prev == '-' )
	{
		return true;
	}
	return Con_IsAsciiLower( prev ) && Con_IsAsciiUpper( s[pos] );
}

/*
========================
Con_Utf8StripIncompleteTail
Removes any trailing truncated multi-byte UTF-8 sequence from str.
========================
*/
void Con_Utf8StripIncompleteTail( idStr& str )
{
	const int len = str.Length();
	if( len <= 0 )
	{
		return;
	}

	// Walk back at most 3 continuation bytes (10xxxxxx) to inspect the lead byte.
	int p = len - 1;
	int back = 0;
	while( p > 0 && back < 3 && ( ( static_cast<uint8>( str[p] ) & 0xC0 ) == 0x80 ) )
	{
		p--;
		back++;
	}

	const uint8 lead = static_cast<uint8>( str[p] );
	if( lead >= 0xC2 && lead <= 0xF4 )
	{
		const int expected = ( lead <= 0xDF ) ? 2 : ( ( lead <= 0xEF ) ? 3 : 4 );
		const int avail = len - p;
		if( avail < expected )
		{
			str.CapLength( p );
		}
	}
}

/*
========================
Con_NeedsQuoting
True if text contains ASCII whitespace (<= 0x20), ';', or '"'.
========================
*/
bool Con_NeedsQuoting( const char* text )
{
	if( text == NULL )
	{
		return false;
	}
	for( const char* p = text; *p != '\0'; p++ )
	{
		if( Con_IsAsciiSpace( *p ) || *p == ';' || *p == '"' )
		{
			return true;
		}
	}
	return false;
}

/*
========================
Con_ResetParseCtx
========================
*/
static const int CON_MAX_PARSE_ARGS = 64;

void Con_ResetParseCtx( conParseCtx_t& ctx )
{
	ctx.args.Clear();
	ctx.stmtStart = 0;
	ctx.argIndex = 0;
	ctx.tokenStart = 0;
	ctx.tokenEnd = 0;
	ctx.contentStart = 0;
	ctx.contentEnd = 0;
	ctx.cmdTokenStart = 0;
	ctx.cmdTokenEnd = 0;
	ctx.prefix.Clear();
	ctx.quoted = false;
	ctx.hasClosingQuote = false;
	ctx.cursorAtTokenEnd = true;
}

/*
========================
Con_BuildCVarBadge
Formats type, value, modified indicator, default value, numeric bounds, and access flags.
========================
*/
void Con_BuildCVarBadge( const cvarInfo_t& info, idStr& outBadge )
{
	if( ( info.flags & CVAR_BOOL ) != 0 )
	{
		outBadge = "[BOOL]";
	}
	else if( ( info.flags & CVAR_INTEGER ) != 0 )
	{
		outBadge = "[INT]";
	}
	else if( ( info.flags & CVAR_FLOAT ) != 0 )
	{
		outBadge = "[FLT]";
	}
	else
	{
		outBadge = "[STR]";
	}

	const char* val = ( info.value != NULL ) ? info.value : "";
	const char* def = ( info.resetValue != NULL ) ? info.resetValue : "";

	outBadge.Append( " = " );
	outBadge.Append( ( val[0] != '\0' ) ? val : "\"\"" );

	if( idStr::Icmp( val, def ) != 0 )
	{
		outBadge.Append( "* (def: " );
		outBadge.Append( ( def[0] != '\0' ) ? def : "\"\"" );
		outBadge.Append( ")" );
	}

	if( std::isfinite( info.valueMin ) && std::isfinite( info.valueMax ) && info.valueMin < info.valueMax )
	{
		char rangeBuf[64];
		const bool intBounds = ( ( info.flags & CVAR_INTEGER ) != 0 )
			&& info.valueMin >= -2147483648.0f
			&& info.valueMax <= 2147483520.0f
			&& std::floor( info.valueMin ) == info.valueMin
			&& std::floor( info.valueMax ) == info.valueMax;
		if( intBounds )
		{
			idStr::snPrintf( rangeBuf, sizeof( rangeBuf ), " [%d..%d]",
							 static_cast<int>( info.valueMin ), static_cast<int>( info.valueMax ) );
		}
		else
		{
			idStr::snPrintf( rangeBuf, sizeof( rangeBuf ), " [%.6g..%.6g]",
							 static_cast<double>( info.valueMin ), static_cast<double>( info.valueMax ) );
		}
		outBadge.Append( rangeBuf );
	}

	if( ( info.flags & CVAR_ROM ) != 0 )
	{
		outBadge.Append( " [ROM]" );
	}
	if( ( info.flags & CVAR_INIT ) != 0 )
	{
		outBadge.Append( " [INIT]" );
	}
	if( ( info.flags & CVAR_CHEAT ) != 0 )
	{
		outBadge.Append( " [CHEAT]" );
	}
}

/*
========================
Con_MapInnerOffsetToOuter
Maps an unescaped byte offset inside a nested bind command token back into the outer line's
raw byte span [outerCtx.contentStart, outerCtx.contentEnd].
========================
*/
int Con_MapInnerOffsetToOuter( const conParseCtx_t& outerCtx, const char* unescapedText, int unescapedLen, int innerOffset )
{
	if( innerOffset <= 0 )
	{
		return outerCtx.contentStart;
	}
	if( !outerCtx.quoted || unescapedText == NULL )
	{
		return idMath::ClampInt( outerCtx.contentStart, outerCtx.contentEnd, outerCtx.contentStart + innerOffset );
	}

	// Inside a quoted token, every unescaped '"' corresponds to 2 raw bytes ('\"'); all other bytes are 1:1.
	const int limit = Min( innerOffset, unescapedLen );
	int rawOffset = 0;
	for( int i = 0; i < limit; i++ )
	{
		rawOffset += ( unescapedText[i] == '"' ) ? 2 : 1;
	}
	if( innerOffset > limit )
	{
		rawOffset += ( innerOffset - limit );
	}
	return idMath::ClampInt( outerCtx.contentStart, outerCtx.contentEnd, outerCtx.contentStart + rawOffset );
}

struct conParsedToken_t
{
	idStr	value;
	int		tokenStart;
	int		tokenEnd;
	int		contentStart;
	int		contentEnd;
	bool	quoted;
	bool	hasClosingQuote;
};

/*
================================================
idSort_ConsoleCandidateIndex
Deterministic strict-total-order index sorter avoiding heavy idStr swaps during quicksort.
================================================
*/
class idSort_ConsoleCandidateIndex : public idSort_Quick< int, idSort_ConsoleCandidateIndex >
{
public:
	explicit idSort_ConsoleCandidateIndex( const conCandidate_t* cands ) :
		items( cands )
	{
	}

	int Compare( const int& idxA, const int& idxB ) const
	{
		if( idxA == idxB )
		{
			return 0;
		}

		const conCandidate_t& a = items[idxA];
		const conCandidate_t& b = items[idxB];

		if( a.matchTier != b.matchTier )
		{
			return ( a.matchTier < b.matchTier ) ? -1 : 1;
		}

		if( a.matchTier == CON_TIER_EXACT && a.exactCase != b.exactCase )
		{
			return a.exactCase ? -1 : 1;
		}

		const bool aRecent = ( ( a.kind == CON_CAND_CMD || a.kind == CON_CAND_CVAR ) && a.recentlyUsed );
		const bool bRecent = ( ( b.kind == CON_CAND_CMD || b.kind == CON_CAND_CVAR ) && b.recentlyUsed );
		if( aRecent != bRecent )
		{
			return aRecent ? -1 : 1;
		}

		if( a.matchTier == CON_TIER_PREFIX_CASE || a.matchTier == CON_TIER_PREFIX_ICASE )
		{
			const int lenA = a.insertArg.Length();
			const int lenB = b.insertArg.Length();
			if( lenA != lenB )
			{
				return ( lenA < lenB ) ? -1 : 1;
			}
		}

		const int icmp = idStr::Icmp( a.insertArg.c_str(), b.insertArg.c_str() );
		if( icmp != 0 )
		{
			return ( icmp < 0 ) ? -1 : 1;
		}

		const int cmp = idStr::Cmp( a.insertArg.c_str(), b.insertArg.c_str() );
		if( cmp != 0 )
		{
			return ( cmp < 0 ) ? -1 : 1;
		}

		if( a.kind != b.kind )
		{
			return ( a.kind < b.kind ) ? -1 : 1;
		}

		return ( idxA < idxB ) ? -1 : 1;
	}

private:
	const conCandidate_t* items;
};

/*
========================
Con_SortAndCommitCandidates
Sorts candidate indices and moves at most MAX_GATHERED_CANDIDATES into out.
========================
*/
void Con_SortAndCommitCandidates( idList<conCandidate_t>& scratch, idList<conCandidate_t>& out )
{
	const int total = scratch.Num();
	if( total <= 0 )
	{
		out.SetNum( 0 );
		return;
	}

	idList<int> indices;
	indices.SetNum( total );
	for( int i = 0; i < total; i++ )
	{
		indices[i] = i;
	}

	if( total > 1 )
	{
		indices.SortWithTemplate( idSort_ConsoleCandidateIndex( scratch.Ptr() ) );
	}

	const int keep = Min( total, idConsoleCompletionSession::MAX_GATHERED_CANDIDATES );
	out.SetGranularity( 64 );
	out.SetNum( keep );
	for( int i = 0; i < keep; i++ )
	{
		out[i] = std::move( scratch[ indices[i] ] );
	}
}

/*
================================================
idConsoleCandidateCollector
Scores and case-insensitively deduplicates argument completion candidates.
================================================
*/
class idConsoleCandidateCollector : public idCmdCompletionList
{
public:
	idConsoleCandidateCollector( const char* queryStr, idList<conCandidate_t>& outList ) :
		query( ( queryStr != NULL ) ? queryStr : "" ),
		list( outList ),
		seenHash( 1024, 1024 )
	{
		for( int i = 0; i < list.Num(); i++ )
		{
			const int hashKey = seenHash.GenerateKey( list[i].insertArg.c_str(), false );
			seenHash.Add( hashKey, i );
		}
	}

	virtual void AddCandidate( const char* insertArg, const char* badge = NULL,
							   const char* description = NULL, uint8 flags = CMD_CAND_NONE )
	{
		if( insertArg == NULL || insertArg[0] == '\0' )
		{
			return;
		}

		conMatchResult_t mr;
		if( !Con_MatchToken( insertArg, query.c_str(), mr ) )
		{
			return;
		}

		const int hashKey = seenHash.GenerateKey( insertArg, false );
		for( int idx = seenHash.First( hashKey ); idx != idHashIndex::NULL_INDEX; idx = seenHash.Next( idx ) )
		{
			if( idStr::Icmp( list[idx].insertArg.c_str(), insertArg ) == 0 )
			{
				const bool betterTier = ( mr.tier < list[idx].matchTier );
				const bool sameTierBetterExact = ( mr.tier == list[idx].matchTier && mr.exactCase && !list[idx].exactCase );
				if( betterTier || sameTierBetterExact )
				{
					list[idx].insertArg = insertArg;
					list[idx].displayLabel = insertArg;
					if( badge != NULL && badge[0] != '\0' )
					{
						list[idx].badge = badge;
					}
					if( description != NULL && description[0] != '\0' )
					{
						list[idx].summary = description;
					}
					list[idx].candFlags |= flags;
					list[idx].matchTier = mr.tier;
					list[idx].exactCase = mr.exactCase;
					list[idx].matchStart = mr.matchStart;
					list[idx].matchLen = mr.matchLen;
				}
				else
				{
					if( list[idx].badge.IsEmpty() && badge != NULL && badge[0] != '\0' )
					{
						list[idx].badge = badge;
					}
					if( list[idx].summary.IsEmpty() && description != NULL && description[0] != '\0' )
					{
						list[idx].summary = description;
					}
					list[idx].candFlags |= flags;
				}
				return;
			}
		}

		const int newIdx = list.Num();
		conCandidate_t& cand = list.Alloc();
		PopulateCandidate( cand, insertArg, badge, description, flags, mr );
		seenHash.Add( hashKey, newIdx );
	}

private:
	static void PopulateCandidate( conCandidate_t& cand, const char* insertArg, const char* badge,
								   const char* description, uint8 flags, const conMatchResult_t& mr )
	{
		cand.insertArg = insertArg;
		cand.displayLabel = insertArg;
		cand.badge = ( badge != NULL ) ? badge : "";
		cand.summary = ( description != NULL ) ? description : "";
		cand.kind = CON_CAND_ARG;
		cand.candFlags = flags;
		cand.matchTier = mr.tier;
		cand.exactCase = mr.exactCase;
		cand.recentlyUsed = false;
		cand.matchStart = mr.matchStart;
		cand.matchLen = mr.matchLen;
		cand.rawFlags = 0;
	}

	idStr					query;
	idList<conCandidate_t>&	list;
	idHashIndex				seenHash;
};
} // anonymous namespace

/*
========================
Con_ParseCompletionContext
O(N) cursor-aware verbatim scanner with ';'-statement scoping and quoted-string handling.
Does NOT use idLexer so hyphens, '//' paths, '$cvar', '%s', backslashes, and UTF-8 bytes
are preserved verbatim.
========================
*/
void Con_ParseCompletionContext( const char* line, int cursorByte, conParseCtx_t& out )
{
	Con_ResetParseCtx( out );

	const char* safeLine = ( line != NULL ) ? line : "";
	const int lineLen = idStr::Length( safeLine );
	const int clampedCursor = idMath::ClampInt( 0, lineLen, cursorByte );

	idList<conParsedToken_t> tokens;
	tokens.SetGranularity( 16 );

	int stmtStart = 0;
	int p = 0;

	while( p < lineLen )
	{
		while( p < lineLen && Con_IsAsciiSpace( safeLine[p] ) )
		{
			p++;
		}
		if( p >= lineLen )
		{
			break;
		}

		// Unquoted ';' splits statements: discard statements strictly before cursor, stop at/after cursor.
		if( safeLine[p] == ';' )
		{
			if( p < clampedCursor )
			{
				tokens.SetNum( 0 );
				stmtStart = p + 1;
				p++;
				continue;
			}
			break;
		}

		conParsedToken_t& tok = tokens.Alloc();
		tok.value.Clear();
		tok.tokenStart = p;
		tok.quoted = false;
		tok.hasClosingQuote = false;

		if( safeLine[p] == '"' )
		{
			tok.quoted = true;
			tok.contentStart = p + 1;
			p++;

			while( p < lineLen )
			{
				if( safeLine[p] == '\\' && ( p + 1 ) < lineLen && safeLine[p + 1] == '"' )
				{
					tok.value.Append( '"' );
					p += 2;
				}
				else if( safeLine[p] == '"' )
				{
					tok.contentEnd = p;
					tok.tokenEnd = p + 1;
					tok.hasClosingQuote = true;
					p++;
					break;
				}
				else
				{
					tok.value.Append( safeLine[p] );
					p++;
				}
			}

			if( !tok.hasClosingQuote )
			{
				tok.contentEnd = lineLen;
				tok.tokenEnd = lineLen;
			}
		}
		else
		{
			tok.contentStart = p;
			while( p < lineLen && !Con_IsAsciiSpace( safeLine[p] ) && safeLine[p] != ';' && safeLine[p] != '"' )
			{
				p++;
			}
			tok.contentEnd = p;
			tok.tokenEnd = p;
			tok.value.CopyRange( safeLine, tok.contentStart, tok.contentEnd );
		}
	}

	out.stmtStart = stmtStart;

	const int numTokens = tokens.Num();
	if( numTokens == 0 )
	{
		out.argIndex = 0;
		out.tokenStart = clampedCursor;
		out.tokenEnd = clampedCursor;
		out.contentStart = clampedCursor;
		out.contentEnd = clampedCursor;
		out.cmdTokenStart = clampedCursor;
		out.cmdTokenEnd = clampedCursor;
		out.prefix.Clear();
		out.quoted = false;
		out.hasClosingQuote = false;
		out.cursorAtTokenEnd = true;
		return;
	}

	const char* argPtrs[CON_MAX_PARSE_ARGS];
	const int setCount = Min( numTokens, CON_MAX_PARSE_ARGS );
	for( int i = 0; i < setCount; i++ )
	{
		argPtrs[i] = tokens[i].value.c_str();
	}
	out.args.SetArgs( setCount, argPtrs );

	out.cmdTokenStart = tokens[0].tokenStart;
	out.cmdTokenEnd = tokens[0].tokenEnd;

	int activeIdx = -1;
	int precedingCount = 0;
	for( int i = 0; i < numTokens; i++ )
	{
		if( clampedCursor >= tokens[i].tokenStart && clampedCursor <= tokens[i].tokenEnd )
		{
			activeIdx = i;
			break;
		}
		if( tokens[i].tokenEnd < clampedCursor )
		{
			precedingCount++;
		}
	}

	if( activeIdx >= 0 )
	{
		const conParsedToken_t& active = tokens[activeIdx];
		out.argIndex = Min( activeIdx, out.args.Argc() );
		out.tokenStart = active.tokenStart;
		out.tokenEnd = active.tokenEnd;
		out.contentStart = active.contentStart;
		out.contentEnd = active.contentEnd;
		out.quoted = active.quoted;
		out.hasClosingQuote = active.hasClosingQuote;
		out.cursorAtTokenEnd = ( clampedCursor == active.tokenEnd )
			|| ( active.quoted && active.hasClosingQuote && clampedCursor == active.contentEnd );

		const int prefixLimit = Min( clampedCursor, active.contentEnd );
		if( prefixLimit > active.contentStart )
		{
			if( active.quoted )
			{
				int q = active.contentStart;
				while( q < prefixLimit )
				{
					if( safeLine[q] == '\\' && ( q + 1 ) < active.contentEnd && safeLine[q + 1] == '"' )
					{
						if( ( q + 1 ) < prefixLimit )
						{
							out.prefix.Append( '"' );
							q += 2;
						}
						else
						{
							out.prefix.Append( '\\' );
							q++;
						}
					}
					else
					{
						out.prefix.Append( safeLine[q] );
						q++;
					}
				}
			}
			else
			{
				out.prefix.CopyRange( safeLine, active.contentStart, prefixLimit );
			}
		}
	}
	else
	{
		out.argIndex = Min( precedingCount, out.args.Argc() );
		out.tokenStart = clampedCursor;
		out.tokenEnd = clampedCursor;
		out.contentStart = clampedCursor;
		out.contentEnd = clampedCursor;
		out.prefix.Clear();
		out.quoted = false;
		out.hasClosingQuote = false;
		out.cursorAtTokenEnd = true;
	}
}

/*
========================
Con_ReplaceCompletionSpan
Replaces [spanStart, spanEnd) with formatted insertText, optionally expanding a unique-prefix
token 0 first, handling auto-quoting, directories, trailing spaces, and UTF-8-safe truncation.
Returns the resulting cursor byte offset clamped to [0, outLine.Length()].
========================
*/
int Con_ReplaceCompletionSpan( const char* line, int maxLineBytes, const conReplaceParams_t& params, idStr& outLine )
{
	const char* safeLine = ( line != NULL ) ? line : "";
	const char* safeInsert = ( params.insertText != NULL ) ? params.insertText : "";

	// Copy inputs first so aliasing (line == outLine.c_str()) is always safe.
	idStr work( safeLine );
	int workLen = work.Length();

	int spanStart = idMath::ClampInt( 0, workLen, params.spanStart );
	int spanEnd = idMath::ClampInt( spanStart, workLen, params.spanEnd );

	// Optional unique-prefix token-0 expansion strictly to the left of spanStart.
	if( params.expandCmdStart >= 0
		&& params.expandCmdEnd > params.expandCmdStart
		&& params.expandedCmdName != NULL
		&& params.expandedCmdName[0] != '\0'
		&& params.expandCmdEnd <= spanStart )
	{
		const int cmdStart = params.expandCmdStart;
		const int cmdEnd = params.expandCmdEnd;
		const int expandedLen = idStr::Length( params.expandedCmdName );
		const int delta = expandedLen - ( cmdEnd - cmdStart );

		idStr expanded;
		if( cmdStart > 0 )
		{
			expanded.Append( work.c_str(), cmdStart );
		}
		expanded.Append( params.expandedCmdName, expandedLen );
		if( cmdEnd < workLen )
		{
			expanded.Append( work.c_str() + cmdEnd, workLen - cmdEnd );
		}

		work = expanded;
		workLen = work.Length();
		spanStart += delta;
		spanEnd += delta;
	}

	idStr formatted;
	int newCursor = spanStart;

	if( params.preserveOuterQuote )
	{
		// Already inside an enclosing outer quote: wrap inner tokens containing spaces, tabs,
		// semicolons, or quotes in escaped inner quotes (\"...\") so bind execution preserves
		// them as a single argument, without adding extra outer quotes.
		const bool needsInnerQuote = Con_NeedsQuoting( safeInsert );
		if( needsInnerQuote )
		{
			formatted.Append( "\\\"" );
			for( const char* p = safeInsert; *p != '\0'; p++ )
			{
				if( *p == '"' )
				{
					formatted.Append( "\\\"" );
				}
				else
				{
					formatted.Append( *p );
				}
			}
			const int beforeCloseQuote = formatted.Length();
			formatted.Append( "\\\"" );

			// For directories, place cursor immediately after '/' BEFORE the closing '\"'.
			newCursor = spanStart + ( params.isDirectory ? beforeCloseQuote : formatted.Length() );
		}
		else
		{
			formatted = safeInsert;
			newCursor = spanStart + formatted.Length();
		}

		if( !params.isDirectory && !params.noTrailingSpace )
		{
			if( spanEnd < workLen && Con_IsAsciiSpace( work[spanEnd] ) )
			{
				if( work[spanEnd] == ' ' || work[spanEnd] == '\t' )
				{
					newCursor++;
				}
			}
			else if( !( spanEnd < workLen && work[spanEnd] == ';' ) )
			{
				formatted.Append( ' ' );
				newCursor = spanStart + formatted.Length();
			}
		}
	}
	else
	{
		const bool needsQuote = Con_NeedsQuoting( safeInsert );
		if( needsQuote )
		{
			formatted.Append( '"' );
			for( const char* p = safeInsert; *p != '\0'; p++ )
			{
				if( *p == '"' )
				{
					formatted.Append( '\\' );
					formatted.Append( '"' );
				}
				else
				{
					formatted.Append( *p );
				}
			}
			const int beforeCloseQuote = formatted.Length();
			formatted.Append( '"' );

			// For directories, place cursor immediately after '/' BEFORE the closing quote.
			newCursor = spanStart + ( params.isDirectory ? beforeCloseQuote : formatted.Length() );
		}
		else
		{
			formatted = safeInsert;
			newCursor = spanStart + formatted.Length();
		}

		if( !params.isDirectory && !params.noTrailingSpace )
		{
			if( spanEnd < workLen && Con_IsAsciiSpace( work[spanEnd] ) )
			{
				if( work[spanEnd] == ' ' || work[spanEnd] == '\t' )
				{
					newCursor++;
				}
			}
			else if( !( spanEnd < workLen && work[spanEnd] == ';' ) )
			{
				formatted.Append( ' ' );
				newCursor = spanStart + formatted.Length();
			}
		}
	}

	outLine.Clear();
	if( spanStart > 0 )
	{
		outLine.Append( work.c_str(), spanStart );
	}
	outLine.Append( formatted );
	if( spanEnd < workLen )
	{
		outLine.Append( work.c_str() + spanEnd, workLen - spanEnd );
	}

	if( maxLineBytes > 0 )
	{
		const int maxContentLen = maxLineBytes - 1;
		if( outLine.Length() > maxContentLen )
		{
			outLine.CapLength( maxContentLen );
			Con_Utf8StripIncompleteTail( outLine );
		}
	}

	return idMath::ClampInt( 0, outLine.Length(), newCursor );
}

/*
========================
Con_MatchToken
5-tier candidate matcher using unsigned ASCII case folding.
========================
*/
bool Con_MatchToken( const char* candidate, const char* query, conMatchResult_t& out )
{
	out.tier = CON_TIER_SUBSTRING;
	out.exactCase = false;
	out.matchStart = 0;
	out.matchLen = 0;

	if( candidate == NULL || candidate[0] == '\0' )
	{
		return false;
	}

	if( query == NULL || query[0] == '\0' )
	{
		out.tier = CON_TIER_PREFIX_ICASE;
		out.exactCase = true;
		out.matchStart = 0;
		out.matchLen = 0;
		return true;
	}

	const int candLen = idStr::Length( candidate );
	const int queryLen = idStr::Length( query );
	if( queryLen > candLen )
	{
		return false;
	}

	// Tiers 0, 1, 2: exact and prefix matches starting at index 0.
	bool prefixICase = true;
	bool prefixExact = true;
	for( int i = 0; i < queryLen; i++ )
	{
		if( candidate[i] != query[i] )
		{
			prefixExact = false;
			if( Con_AsciiLower( candidate[i] ) != Con_AsciiLower( query[i] ) )
			{
				prefixICase = false;
				break;
			}
		}
	}

	if( prefixICase )
	{
		out.matchStart = 0;
		out.matchLen = Con_ClampInt16( queryLen );
		out.exactCase = prefixExact;
		if( candLen == queryLen )
		{
			out.tier = CON_TIER_EXACT;
		}
		else if( prefixExact )
		{
			out.tier = CON_TIER_PREFIX_CASE;
		}
		else
		{
			out.tier = CON_TIER_PREFIX_ICASE;
		}
		return true;
	}

	const int lastPos = candLen - queryLen;

	// Tier 3: word-segment / camelCase boundary match (prefer exact case within tier).
	int bestBoundaryPos = -1;
	bool bestBoundaryExact = false;
	for( int pos = 1; pos <= lastPos; pos++ )
	{
		if( !Con_IsWordBoundary( candidate, pos ) )
		{
			continue;
		}

		bool matched = true;
		bool exact = true;
		for( int j = 0; j < queryLen; j++ )
		{
			if( candidate[pos + j] != query[j] )
			{
				exact = false;
				if( Con_AsciiLower( candidate[pos + j] ) != Con_AsciiLower( query[j] ) )
				{
					matched = false;
					break;
				}
			}
		}
		if( matched )
		{
			if( bestBoundaryPos < 0 || ( exact && !bestBoundaryExact ) )
			{
				bestBoundaryPos = pos;
				bestBoundaryExact = exact;
				if( exact )
				{
					break;
				}
			}
		}
	}
	if( bestBoundaryPos >= 0 )
	{
		out.tier = CON_TIER_BOUNDARY;
		out.exactCase = bestBoundaryExact;
		if( bestBoundaryPos <= INT16_MAX && bestBoundaryPos + queryLen <= INT16_MAX )
		{
			out.matchStart = static_cast<int16>( bestBoundaryPos );
			out.matchLen = static_cast<int16>( queryLen );
		}
		else
		{
			out.matchStart = 0;
			out.matchLen = 0;
		}
		return true;
	}

	// Tier 4: case-insensitive substring (enabled only when queryLen >= 2; prefer exact case).
	if( queryLen >= 2 )
	{
		int bestSubPos = -1;
		bool bestSubExact = false;
		for( int pos = 1; pos <= lastPos; pos++ )
		{
			bool matched = true;
			bool exact = true;
			for( int j = 0; j < queryLen; j++ )
			{
				if( candidate[pos + j] != query[j] )
				{
					exact = false;
					if( Con_AsciiLower( candidate[pos + j] ) != Con_AsciiLower( query[j] ) )
					{
						matched = false;
						break;
					}
				}
			}
			if( matched )
			{
				if( bestSubPos < 0 || ( exact && !bestSubExact ) )
				{
					bestSubPos = pos;
					bestSubExact = exact;
					if( exact )
					{
						break;
					}
				}
			}
		}
		if( bestSubPos >= 0 )
		{
			out.tier = CON_TIER_SUBSTRING;
			out.exactCase = bestSubExact;
			if( bestSubPos <= INT16_MAX && bestSubPos + queryLen <= INT16_MAX )
			{
				out.matchStart = static_cast<int16>( bestSubPos );
				out.matchLen = static_cast<int16>( queryLen );
			}
			else
			{
				out.matchStart = 0;
				out.matchLen = 0;
			}
			return true;
		}
	}

	return false;
}

/*
========================
idConsoleCompletionSession::idConsoleCompletionSession
========================
*/
idConsoleCompletionSession::idConsoleCompletionSession() :
	activeSpanStart( 0 ),
	activeSpanEnd( 0 ),
	expandCmdStart( -1 ),
	expandCmdEnd( -1 ),
	nestedBind( false ),
	nestedHasCloseQuote( false ),
	activeCursorAtEnd( true )
{
	Reset();
}

/*
========================
idConsoleCompletionSession::Reset
========================
*/
void idConsoleCompletionSession::Reset()
{
	Con_ResetParseCtx( parseCtx );
	candidates.SetNum( 0 );
	activePrefix.Clear();
	headerHint.Clear();
	expandedCmdName.Clear();
	activeSpanStart = 0;
	activeSpanEnd = 0;
	expandCmdStart = -1;
	expandCmdEnd = -1;
	nestedBind = false;
	nestedHasCloseQuote = false;
	activeCursorAtEnd = true;
}

/*
========================
idConsoleCompletionSession::Gather
========================
*/
void idConsoleCompletionSession::Gather( const char* line, int cursorByte, const idConsoleHistory* history )
{
	// Parse before Reset() so callers passing a pointer derived from this session never hit UAF.
	conParseCtx_t nextCtx;
	Con_ParseCompletionContext( line, cursorByte, nextCtx );

	Reset();
	parseCtx = nextCtx;

	activeSpanStart = parseCtx.tokenStart;
	activeSpanEnd = parseCtx.tokenEnd;
	activePrefix = parseCtx.prefix;
	activeCursorAtEnd = parseCtx.cursorAtTokenEnd;

	if( parseCtx.argIndex == 0 )
	{
		GatherCommandAndCVarNames( parseCtx.prefix, history );
	}
	else
	{
		GatherArgumentCandidates( parseCtx.args, parseCtx.argIndex, parseCtx.prefix, true, parseCtx, history );
	}
}

/*
========================
idConsoleCompletionSession::GatherCommandAndCVarNames
========================
*/
void idConsoleCompletionSession::GatherCommandAndCVarNames( const idStr& query, const idConsoleHistory* history )
{
	idList<conCandidate_t> gathered;
	gathered.SetGranularity( 512 );

	idHashIndex seenHash( 1024, 1024 );

	// Gather commands first so commands win over identically named CVars.
	if( cmdSystem != NULL )
	{
		const int numCmds = cmdSystem->GetNumCommands();
		for( int i = 0; i < numCmds; i++ )
		{
			cmdInfo_t info;
			if( !cmdSystem->GetCommandInfoBySortedIndex( i, info ) || info.name == NULL || info.name[0] == '\0' )
			{
				continue;
			}

			conMatchResult_t mr;
			if( !Con_MatchToken( info.name, query.c_str(), mr ) )
			{
				continue;
			}

			const int hashKey = seenHash.GenerateKey( info.name, false );
			bool duplicate = false;
			for( int idx = seenHash.First( hashKey ); idx != idHashIndex::NULL_INDEX; idx = seenHash.Next( idx ) )
			{
				if( idStr::Icmp( gathered[idx].insertArg.c_str(), info.name ) == 0 )
				{
					duplicate = true;
					break;
				}
			}
			if( duplicate )
			{
				continue;
			}

			const int newIdx = gathered.Num();
			conCandidate_t& cand = gathered.Alloc();
			cand.insertArg = info.name;
			cand.displayLabel = info.name;
			cand.badge = "[CMD]";
			if( ( info.flags & CMD_FL_CHEAT ) != 0 )
			{
				cand.badge.Append( " [CHEAT]" );
			}
			cand.summary = ( info.description != NULL ) ? info.description : "";
			cand.kind = CON_CAND_CMD;
			cand.candFlags = CMD_CAND_NONE;
			cand.matchTier = mr.tier;
			cand.exactCase = mr.exactCase;
			cand.recentlyUsed = ( history != NULL ) ? history->WasRecentlyUsed( info.name ) : false;
			cand.matchStart = mr.matchStart;
			cand.matchLen = mr.matchLen;
			cand.rawFlags = info.flags;

			seenHash.Add( hashKey, newIdx );
		}
	}

	// Gather CVars, skipping any name already claimed by a command.
	if( cvarSystem != NULL )
	{
		const int numCVars = cvarSystem->GetNumCVars();
		for( int i = 0; i < numCVars; i++ )
		{
			cvarInfo_t info;
			if( !cvarSystem->GetCVarInfoBySortedIndex( i, info ) || info.name == NULL || info.name[0] == '\0' )
			{
				continue;
			}

			conMatchResult_t mr;
			if( !Con_MatchToken( info.name, query.c_str(), mr ) )
			{
				continue;
			}

			const int hashKey = seenHash.GenerateKey( info.name, false );
			bool duplicate = false;
			for( int idx = seenHash.First( hashKey ); idx != idHashIndex::NULL_INDEX; idx = seenHash.Next( idx ) )
			{
				if( idStr::Icmp( gathered[idx].insertArg.c_str(), info.name ) == 0 )
				{
					duplicate = true;
					break;
				}
			}
			if( duplicate )
			{
				continue;
			}

			const int newIdx = gathered.Num();
			conCandidate_t& cand = gathered.Alloc();
			cand.insertArg = info.name;
			cand.displayLabel = info.name;
			Con_BuildCVarBadge( info, cand.badge );
			cand.summary = ( info.description != NULL ) ? info.description : "";
			cand.kind = CON_CAND_CVAR;
			cand.candFlags = ( ( info.flags & ( CVAR_ROM | CVAR_INIT ) ) != 0 )
				? static_cast<uint8>( CMD_CAND_READONLY )
				: static_cast<uint8>( CMD_CAND_NONE );
			cand.matchTier = mr.tier;
			cand.exactCase = mr.exactCase;
			cand.recentlyUsed = ( history != NULL ) ? history->WasRecentlyUsed( info.name ) : false;
			cand.matchStart = mr.matchStart;
			cand.matchLen = mr.matchLen;
			cand.rawFlags = info.flags;

			seenHash.Add( hashKey, newIdx );
		}
	}

	Con_SortAndCommitCandidates( gathered, candidates );
}

/*
========================
idConsoleCompletionSession::GatherArgumentCandidates
========================
*/
void idConsoleCompletionSession::GatherArgumentCandidates( const idCmdArgs& resolvedArgs, int argIndex, const idStr& query,
														   bool allowNestedBind, const conParseCtx_t& outerCtx,
														   const idConsoleHistory* history )
{
	if( resolvedArgs.Argc() < 1 )
	{
		return;
	}

	const char* rawVerb = resolvedArgs.Argv( 0 );
	if( rawVerb == NULL || rawVerb[0] == '\0' )
	{
		return;
	}

	cmdInfo_t cmdInfo;
	memset( &cmdInfo, 0, sizeof( cmdInfo ) );
	cvarInfo_t cvarInfo;
	memset( &cvarInfo, 0, sizeof( cvarInfo ) );

	bool isCmd = ( cmdSystem != NULL && cmdSystem->FindCommandInfo( rawVerb, cmdInfo ) );
	bool isCVar = ( !isCmd && cvarSystem != NULL && cvarSystem->FindCVarInfo( rawVerb, cvarInfo ) );

	idCmdArgs effectiveArgs;
	effectiveArgs = resolvedArgs;

	// If token 0 is neither an exact command nor an exact CVar, try unique-prefix expansion
	// (only if an outer statement has not already claimed the single token-0 expansion slot).
	if( !isCmd && !isCVar && expandCmdStart < 0 )
	{
		const int rawVerbLen = idStr::Length( rawVerb );
		int matchCount = 0;
		bool matchedIsCmd = false;
		cmdInfo_t uniqueCmdInfo;
		memset( &uniqueCmdInfo, 0, sizeof( uniqueCmdInfo ) );
		cvarInfo_t uniqueCVarInfo;
		memset( &uniqueCVarInfo, 0, sizeof( uniqueCVarInfo ) );

		if( cmdSystem != NULL )
		{
			const int numCmds = cmdSystem->GetNumCommands();
			for( int i = 0; i < numCmds; i++ )
			{
				cmdInfo_t info;
				if( !cmdSystem->GetCommandInfoBySortedIndex( i, info ) || info.name == NULL || info.name[0] == '\0' )
				{
					continue;
				}
				if( idStr::Icmpn( info.name, rawVerb, rawVerbLen ) == 0 )
				{
					matchCount++;
					if( matchCount == 1 )
					{
						matchedIsCmd = true;
						uniqueCmdInfo = info;
					}
					else
					{
						break;
					}
				}
			}
		}

		if( matchCount <= 1 && cvarSystem != NULL )
		{
			const int numCVars = cvarSystem->GetNumCVars();
			for( int i = 0; i < numCVars; i++ )
			{
				cvarInfo_t info;
				if( !cvarSystem->GetCVarInfoBySortedIndex( i, info ) || info.name == NULL || info.name[0] == '\0' )
				{
					continue;
				}
				if( idStr::Icmpn( info.name, rawVerb, rawVerbLen ) == 0 )
				{
					if( matchCount == 1 && matchedIsCmd && uniqueCmdInfo.name != NULL
						&& idStr::Icmp( uniqueCmdInfo.name, info.name ) == 0 )
					{
						continue;
					}
					matchCount++;
					if( matchCount == 1 )
					{
						matchedIsCmd = false;
						uniqueCVarInfo = info;
					}
					else
					{
						break;
					}
				}
			}
		}

		if( matchCount != 1 )
		{
			return;
		}

		isCmd = matchedIsCmd;
		isCVar = !matchedIsCmd;
		if( isCmd )
		{
			cmdInfo = uniqueCmdInfo;
		}
		else
		{
			cvarInfo = uniqueCVarInfo;
		}

		const char* canonicalName = isCmd ? cmdInfo.name : cvarInfo.name;
		if( canonicalName == NULL || canonicalName[0] == '\0' )
		{
			return;
		}

		// Record token-0 expansion span unless an outer statement already claimed it.
		if( expandCmdStart < 0 )
		{
			expandedCmdName = canonicalName;
			expandCmdStart = outerCtx.cmdTokenStart;
			expandCmdEnd = outerCtx.cmdTokenEnd;
		}

		const int argc = Min( resolvedArgs.Argc(), CON_MAX_PARSE_ARGS );
		const char* argPtrs[CON_MAX_PARSE_ARGS];
		argPtrs[0] = canonicalName;
		for( int i = 1; i < argc; i++ )
		{
			argPtrs[i] = resolvedArgs.Argv( i );
		}
		effectiveArgs.SetArgs( argc, argPtrs );
	}

	if( isCmd )
	{
		const char* resolvedName = ( cmdInfo.name != NULL ) ? cmdInfo.name : effectiveArgs.Argv( 0 );

		// Nested quoted bind / bindunbindtwo completion (max depth 1; never recurses infinitely).
		if( allowNestedBind
			&& argIndex == 2
			&& ( idStr::Icmp( resolvedName, "bind" ) == 0 || idStr::Icmp( resolvedName, "bindunbindtwo" ) == 0 )
			&& outerCtx.quoted )
		{
			const idStr innerFull = ( argIndex < outerCtx.args.Argc() )
				? idStr( outerCtx.args.Argv( argIndex ) )
				: query;
			const int innerCursor = idMath::ClampInt( 0, innerFull.Length(), query.Length() );

			conParseCtx_t innerCtx;
			Con_ParseCompletionContext( innerFull.c_str(), innerCursor, innerCtx );

			nestedBind = true;
			nestedHasCloseQuote = outerCtx.hasClosingQuote;
			activePrefix = innerCtx.prefix;
			activeSpanStart = Con_MapInnerOffsetToOuter( outerCtx, innerFull.c_str(), innerFull.Length(), innerCtx.tokenStart );
			activeSpanEnd = Con_MapInnerOffsetToOuter( outerCtx, innerFull.c_str(), innerFull.Length(), innerCtx.tokenEnd );
			activeCursorAtEnd = innerCtx.cursorAtTokenEnd;

			if( innerCtx.argIndex == 0 )
			{
				GatherCommandAndCVarNames( innerCtx.prefix, history );
			}
			else
			{
				innerCtx.tokenStart = activeSpanStart;
				innerCtx.tokenEnd = activeSpanEnd;
				innerCtx.cmdTokenStart = Con_MapInnerOffsetToOuter( outerCtx, innerFull.c_str(), innerFull.Length(), innerCtx.cmdTokenStart );
				innerCtx.cmdTokenEnd = Con_MapInnerOffsetToOuter( outerCtx, innerFull.c_str(), innerFull.Length(), innerCtx.cmdTokenEnd );
				GatherArgumentCandidates( innerCtx.args, innerCtx.argIndex, innerCtx.prefix, false, innerCtx, history );
			}
			return;
		}

		// Surface read-only header hint when editing a CVAR_ROM/CVAR_INIT value via set*/toggle/cvarAdd.
		if( argIndex >= 2
			&& effectiveArgs.Argc() >= 2
			&& cvarSystem != NULL
			&& ( idStr::Icmp( resolvedName, "set" ) == 0
				|| idStr::Icmp( resolvedName, "seta" ) == 0
				|| idStr::Icmp( resolvedName, "sets" ) == 0
				|| idStr::Icmp( resolvedName, "sett" ) == 0
				|| idStr::Icmp( resolvedName, "setu" ) == 0
				|| idStr::Icmp( resolvedName, "toggle" ) == 0
				|| idStr::Icmp( resolvedName, "cvarAdd" ) == 0 ) )
		{
			cvarInfo_t targetInfo;
			memset( &targetInfo, 0, sizeof( targetInfo ) );
			if( cvarSystem->FindCVarInfo( effectiveArgs.Argv( 1 ), targetInfo )
				&& ( targetInfo.flags & ( CVAR_ROM | CVAR_INIT ) ) != 0 )
			{
				const char* lockTag = ( ( targetInfo.flags & CVAR_ROM ) != 0 ) ? "[ROM]" : "[INIT]";
				const char* cvarName = ( targetInfo.name != NULL ) ? targetInfo.name : "";
				const char* cvarVal = ( targetInfo.value != NULL ) ? targetInfo.value : "";
				headerHint.Format( "%s %s = \"%s\"", lockTag, cvarName, cvarVal );
				return;
			}
		}

		const cmdCompletionContext_t ctx = { effectiveArgs, argIndex, query.c_str() };
		idList<conCandidate_t> gathered;
		gathered.SetGranularity( 64 );
		idConsoleCandidateCollector collector( query.c_str(), gathered );
		if( cmdSystem != NULL )
		{
			cmdSystem->CompleteCommandArgs( ctx, collector );
		}
		Con_SortAndCommitCandidates( gathered, candidates );
		return;
	}

	if( isCVar && argIndex >= 1 )
	{
		if( ( cvarInfo.flags & ( CVAR_ROM | CVAR_INIT ) ) != 0 )
		{
			const char* lockTag = ( ( cvarInfo.flags & CVAR_ROM ) != 0 ) ? "[ROM]" : "[INIT]";
			const char* cvarName = ( cvarInfo.name != NULL ) ? cvarInfo.name : "";
			const char* cvarVal = ( cvarInfo.value != NULL ) ? cvarInfo.value : "";
			headerHint.Format( "%s %s = \"%s\"", lockTag, cvarName, cvarVal );
			return;
		}

		if( argIndex == 1 )
		{
			const cmdCompletionContext_t ctx = { effectiveArgs, argIndex, query.c_str() };
			idList<conCandidate_t> gathered;
			gathered.SetGranularity( 32 );
			idConsoleCandidateCollector collector( query.c_str(), gathered );
			if( cvarSystem != NULL && cvarInfo.name != NULL )
			{
				cvarSystem->CompleteCVarValue( cvarInfo.name, ctx, collector );
			}
			Con_SortAndCommitCandidates( gathered, candidates );
		}
	}
}

/*
========================
idConsoleCompletionSession::ApplyCandidate
========================
*/
bool idConsoleCompletionSession::ApplyCandidate( int index, const char* line, int maxLineBytes,
												 idStr& outLine, int& outCursor, bool& outDescendDir ) const
{
	if( index < 0 || index >= candidates.Num() )
	{
		outDescendDir = false;
		return false;
	}

	const conCandidate_t& cand = candidates[index];
	const bool isDir = ( ( cand.candFlags & CMD_CAND_DIRECTORY ) != 0 );

	conReplaceParams_t params;
	params.spanStart = activeSpanStart;
	params.spanEnd = activeSpanEnd;
	params.insertText = cand.insertArg.c_str();
	params.isDirectory = isDir;
	params.noTrailingSpace = ( ( cand.candFlags & CMD_CAND_NO_SPACE ) != 0 )
		|| ( nestedBind && nestedHasCloseQuote && cand.kind == CON_CAND_ARG );
	params.preserveOuterQuote = nestedBind;
	params.outerHasCloseQuote = nestedHasCloseQuote;
	params.expandCmdStart = expandCmdStart;
	params.expandCmdEnd = expandCmdEnd;
	params.expandedCmdName = expandedCmdName.IsEmpty() ? NULL : expandedCmdName.c_str();

	outCursor = Con_ReplaceCompletionSpan( line, maxLineBytes, params, outLine );
	outDescendDir = isDir;
	return true;
}

/*
========================
idConsoleCompletionSession::ComputeLongestCommonPrefix
Computes the longest case-insensitive common prefix across all candidates with
matchTier <= CON_TIER_PREFIX_ICASE, preserving the casing of candidate 0.
========================
*/
idStr idConsoleCompletionSession::ComputeLongestCommonPrefix() const
{
	int firstPrefixIdx = -1;
	for( int i = 0; i < candidates.Num(); i++ )
	{
		if( candidates[i].matchTier <= CON_TIER_PREFIX_ICASE )
		{
			firstPrefixIdx = i;
			break;
		}
	}

	if( firstPrefixIdx < 0 )
	{
		return idStr();
	}

	const idStr& base = candidates[firstPrefixIdx].insertArg;
	int commonLen = base.Length();

	for( int i = firstPrefixIdx + 1; i < candidates.Num() && commonLen > 0; i++ )
	{
		if( candidates[i].matchTier > CON_TIER_PREFIX_ICASE )
		{
			continue;
		}

		const idStr& other = candidates[i].insertArg;
		const int maxCheck = Min( commonLen, other.Length() );
		int j = 0;
		while( j < maxCheck && Con_AsciiLower( base[j] ) == Con_AsciiLower( other[j] ) )
		{
			j++;
		}
		commonLen = j;
	}

	if( commonLen <= 0 )
	{
		return idStr();
	}

	idStr result;
	result.CopyRange( base.c_str(), 0, commonLen );
	Con_Utf8StripIncompleteTail( result );
	return result;
}

/*
========================
idConsoleCompletionSession::GetInlineGhostSuffix
========================
*/
idStr idConsoleCompletionSession::GetInlineGhostSuffix( int index ) const
{
	if( index < 0 || index >= candidates.Num() )
	{
		return idStr();
	}
	if( !activeCursorAtEnd || activePrefix.IsEmpty() )
	{
		return idStr();
	}

	const conCandidate_t& cand = candidates[index];
	if( cand.matchTier > CON_TIER_PREFIX_ICASE )
	{
		return idStr();
	}

	const int prefixLen = activePrefix.Length();
	if( cand.insertArg.Length() <= prefixLen )
	{
		return idStr();
	}

	for( int i = 0; i < prefixLen; i++ )
	{
		char a = Con_AsciiLower( cand.insertArg[i] );
		char b = Con_AsciiLower( activePrefix[i] );
		if( a == '\\' )
		{
			a = '/';
		}
		if( b == '\\' )
		{
			b = '/';
		}
		if( a != b )
		{
			return idStr();
		}
	}

	return idStr( cand.insertArg.c_str() + prefixLen );
}
