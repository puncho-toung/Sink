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

#ifndef __CONSOLECOMPLETION_H__
#define __CONSOLECOMPLETION_H__

/*
===============================================================================

	Single-pass console completion engine, cursor-aware verbatim parser,
	UTF-8-safe span replacer, and 5-tier candidate scorer.

===============================================================================
*/

class idConsoleHistory;

struct conParseCtx_t
{
	idCmdArgs	args;				// tokens in active ';'-delimited statement (populated via SetArgs, NO idLexer)
	int			stmtStart;			// byte offset of active statement start (after last unquoted ';')
	int			argIndex;			// 0 = completing command/cvar name, >= 1 = completing argument
	int			tokenStart;			// byte offset in line where active token begins (includes opening '"' if quoted)
	int			tokenEnd;			// byte offset in line where active token ends (includes closing '"' if present)
	int			contentStart;		// byte offset where unquoted token content starts
	int			contentEnd;			// byte offset where unquoted token content ends
	int			cmdTokenStart;		// byte offset of token 0 in line
	int			cmdTokenEnd;		// byte offset of end of token 0 in line
	idStr		prefix;				// unquoted text of active token strictly up to cursorByte
	bool		quoted;				// active token started with '"'
	bool		hasClosingQuote;	// active token has matching closing '"'
	bool		cursorAtTokenEnd;	// cursorByte == tokenEnd (or == contentEnd right before closing '"')
};

void Con_ParseCompletionContext( const char* line, int cursorByte, conParseCtx_t& out );

struct conReplaceParams_t
{
	int			spanStart = 0;
	int			spanEnd = 0;
	const char*	insertText = NULL;
	bool		isDirectory = false;		// keep cursor right after '/', never append trailing space
	bool		noTrailingSpace = false;	// do not append trailing space
	bool		preserveOuterQuote = false;	// replacing an inner token inside an already-quoted outer string (e.g. bind F5 "saveGame |")
	bool		outerHasCloseQuote = false;	// whether the enclosing outer quote already has a closing '"'
	int			expandCmdStart = -1;		// optional unique-prefix token-0 expansion (-1 if unused)
	int			expandCmdEnd = -1;
	const char*	expandedCmdName = NULL;
};

int Con_ReplaceCompletionSpan( const char* line, int maxLineBytes, const conReplaceParams_t& params, idStr& outLine );

enum conMatchTier_t : uint8
{
	CON_TIER_EXACT			= 0,	// exact case-insensitive match (exact-case tie-break)
	CON_TIER_PREFIX_CASE	= 1,	// exact-case prefix match
	CON_TIER_PREFIX_ICASE	= 2,	// case-insensitive prefix match (also empty query)
	CON_TIER_BOUNDARY		= 3,	// word-segment / camelCase boundary match (after '_', '/', '.', '-', or lower->Upper)
	CON_TIER_SUBSTRING		= 4		// case-insensitive substring (enabled only when queryLen >= 2)
};

struct conMatchResult_t
{
	uint8	tier;
	bool	exactCase;
	int16	matchStart;
	int16	matchLen;
};

bool Con_MatchToken( const char* candidate, const char* query, conMatchResult_t& out );

enum conCandidateKind_t : uint8
{
	CON_CAND_CMD		= 0,
	CON_CAND_CVAR		= 1,
	CON_CAND_ARG		= 2,
	CON_CAND_HISTORY	= 3
};

enum conPopupMode_t : uint8
{
	POPUP_CLOSED		= 0,
	POPUP_PASSIVE		= 1,
	POPUP_ACTIVE		= 2
};

struct conCandidate_t
{
	idStr	insertArg;
	idStr	displayLabel;
	idStr	badge;
	idStr	summary;
	uint8	kind;
	uint8	candFlags;
	uint8	matchTier;
	bool	exactCase;
	bool	recentlyUsed;
	int16	matchStart;
	int16	matchLen;
	int32	rawFlags;
};

class idConsoleCompletionSession
{
public:
	static const int MAX_GATHERED_CANDIDATES = 2048;

	idConsoleCompletionSession();

	void	Reset();
	void	Gather( const char* line, int cursorByte, const idConsoleHistory* history = NULL );

	bool	ApplyCandidate( int index, const char* line, int maxLineBytes,
							idStr& outLine, int& outCursor, bool& outDescendDir ) const;

	idStr	ComputeLongestCommonPrefix() const;
	idStr	GetInlineGhostSuffix( int index ) const;

	int								NumCandidates() const { return candidates.Num(); }
	const idList<conCandidate_t>&	GetCandidates() const { return candidates; }
	const conParseCtx_t&			GetParseContext() const { return parseCtx; }
	int								GetActiveSpanStart() const { return activeSpanStart; }
	int								GetActiveSpanEnd() const { return activeSpanEnd; }
	const idStr&					GetActivePrefix() const { return activePrefix; }
	const idStr&					GetHeaderHint() const { return headerHint; }
	const idStr&					GetExpandedCmdName() const { return expandedCmdName; }
	bool							IsNestedBind() const { return nestedBind; }

private:
	void	GatherCommandAndCVarNames( const idStr& query, const idConsoleHistory* history );
	void	GatherArgumentCandidates( const idCmdArgs& resolvedArgs, int argIndex, const idStr& query,
									  bool allowNestedBind, const conParseCtx_t& outerCtx,
									  const idConsoleHistory* history );

	conParseCtx_t			parseCtx;
	idList<conCandidate_t>	candidates;
	idStr					activePrefix;
	idStr					headerHint;
	idStr					expandedCmdName;
	int						activeSpanStart;
	int						activeSpanEnd;
	int						expandCmdStart;
	int						expandCmdEnd;
	bool					nestedBind;
	bool					nestedHasCloseQuote;
	bool					activeCursorAtEnd;
};

#endif /* !__CONSOLECOMPLETION_H__ */
