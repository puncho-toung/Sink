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

static ID_INLINE bool CmdArgs_PtrInBuffer( const char* ptr, const char* base, size_t size, size_t& outOffset )
{
	const uintptr_t p = ( uintptr_t )ptr;
	const uintptr_t b = ( uintptr_t )base;
	if( ptr == NULL || p < b || ( p - b ) >= size )
	{
		return false;
	}
	outOffset = ( size_t )( p - b );
	return true;
}

/*
============
idCmdArgs::operator=
============
*/
void idCmdArgs::operator=( const idCmdArgs& args )
{
	if( this == &args )
	{
		return;
	}

	if( args.argc < 0 )
	{
		argc = 0;
	}
	else if( args.argc > MAX_COMMAND_ARGS )
	{
		argc = MAX_COMMAND_ARGS;
	}
	else
	{
		argc = args.argc;
	}

	memcpy( tokenized, args.tokenized, MAX_COMMAND_STRING );
	tokenized[MAX_COMMAND_STRING - 1] = '\0';
	for( int i = 0; i < argc; i++ )
	{
		size_t offset = 0;
		if( CmdArgs_PtrInBuffer( args.argv[i], args.tokenized, MAX_COMMAND_STRING, offset ) )
		{
			argv[i] = tokenized + offset;
		}
		else
		{
			argv[i] = tokenized + ( MAX_COMMAND_STRING - 1 );
		}
	}
}

/*
============
idCmdArgs::Args
============
*/
const char* idCmdArgs::Args( int start, int end, bool escapeArgs ) const
{
	thread_local static char cmd_args[MAX_COMMAND_STRING];

	assert( argc >= 0 && argc <= MAX_COMMAND_ARGS );
	const int safeArgc = ( argc < 0 ) ? 0 : ( ( argc > MAX_COMMAND_ARGS ) ? MAX_COMMAND_ARGS : argc );

	if( start < 0 )
	{
		start = 0;
	}
	if( end < 0 || end >= safeArgc )
	{
		end = safeArgc - 1;
	}

	cmd_args[0] = '\0';
	if( start > end )
	{
		return cmd_args;
	}

	int outLen = 0;
	const int maxOut = MAX_COMMAND_STRING - 1;
	// Reserve 1 byte for closing '"' when escapeArgs is true so quotes stay balanced on saturation.
	const int maxContent = escapeArgs ? ( maxOut - 1 ) : maxOut;

	auto appendChar = [&]( char c ) -> bool
	{
		if( outLen < maxContent )
		{
			cmd_args[outLen++] = c;
			return true;
		}
		return false;
	};

	auto appendStr = [&]( const char* s )
	{
		if( s == NULL )
		{
			return;
		}
		while( *s != '\0' && outLen < maxContent )
		{
			cmd_args[outLen++] = *s++;
		}
	};

	if( escapeArgs )
	{
		appendChar( '"' );
	}
	for( int i = start; i <= end && outLen < maxContent; i++ )
	{
		if( i > start )
		{
			if( escapeArgs )
			{
				if( outLen + 3 > maxContent )
				{
					break;
				}
				cmd_args[outLen++] = '"';
				cmd_args[outLen++] = ' ';
				cmd_args[outLen++] = '"';
			}
			else
			{
				appendChar( ' ' );
			}
		}

		const char* arg = ( argv[i] != NULL ) ? argv[i] : "";
		if( escapeArgs )
		{
			for( const char* p = arg; *p != '\0' && outLen < maxContent; p++ )
			{
				if( *p == '\\' )
				{
					if( outLen + 2 > maxContent )
					{
						break;
					}
					cmd_args[outLen++] = '\\';
					cmd_args[outLen++] = '\\';
				}
				else
				{
					cmd_args[outLen++] = *p;
				}
			}
		}
		else
		{
			appendStr( arg );
		}
	}
	if( escapeArgs && outLen < maxOut )
	{
		cmd_args[outLen++] = '"';
	}

	cmd_args[outLen] = '\0';
	return cmd_args;
}

/*
============
idCmdArgs::TokenizeString

Parses the given string into command line tokens.
The text is copied to a separate buffer and 0 characters
are inserted in the appropriate place. The argv array
will point into this temporary buffer.
============
*/
void idCmdArgs::TokenizeString( const char* text, bool keepAsStrings )
{
	idLexer		lex;
	idToken		token, number;
	int			len, totalLen;

	// clear previous args
	argc = 0;

	if( !text )
	{
		return;
	}

	lex.LoadMemory( text, strlen( text ), "idCmdSystemLocal::TokenizeString" );
	lex.SetFlags( LEXFL_NOERRORS
				  | LEXFL_NOWARNINGS
				  | LEXFL_NOSTRINGCONCAT
				  | LEXFL_ALLOWPATHNAMES
				  | LEXFL_NOSTRINGESCAPECHARS
				  | LEXFL_ALLOWIPADDRESSES | ( keepAsStrings ? LEXFL_ONLYSTRINGS : 0 ) );

	totalLen = 0;

	while( 1 )
	{
		if( argc == MAX_COMMAND_ARGS )
		{
			return;			// this is usually something malicious
		}

		if( !lex.ReadToken( &token ) )
		{
			return;
		}

		// check for negative numbers
		if( !keepAsStrings && ( token == "-" ) )
		{
			if( lex.CheckTokenType( TT_NUMBER, 0, &number ) )
			{
				token = "-" + number;
			}
		}

		// check for cvar expansion
		if( token == "$" )
		{
			if( !lex.ReadToken( &token ) )
			{
				return;
			}
			if( idLib::cvarSystem )
			{
				token = idLib::cvarSystem->GetCVarString( token.c_str() );
			}
			else
			{
				token = "<unknown>";
			}
		}

		len = token.Length();

		if( totalLen + len + 1 > sizeof( tokenized ) )
		{
			return;			// this is usually something malicious
		}

		// regular token
		argv[argc] = tokenized + totalLen;
		argc++;

		idStr::Copynz( tokenized + totalLen, token.c_str(), sizeof( tokenized ) - totalLen );

		totalLen += len + 1;
	}
}

/*
============
idCmdArgs::AppendArg
============
*/
void idCmdArgs::AppendArg( const char* text )
{
	if( argc < 0 || argc >= MAX_COMMAND_ARGS )
	{
		return;
	}
	if( text == NULL )
	{
		text = "";
	}
	size_t used = 0;
	if( argc > 0 )
	{
		size_t prevOffset = 0;
		if( !CmdArgs_PtrInBuffer( argv[argc - 1], tokenized, MAX_COMMAND_STRING, prevOffset ) )
		{
			return;
		}
		const size_t maxPrevLen = MAX_COMMAND_STRING - prevOffset;
		size_t prevLen = 0;
		while( prevLen < maxPrevLen && argv[argc - 1][prevLen] != '\0' )
		{
			prevLen++;
		}
		if( prevLen >= maxPrevLen )
		{
			return;
		}
		used = prevOffset + prevLen + 1;
	}
	if( used >= MAX_COMMAND_STRING )
	{
		return;
	}
	const size_t avail = MAX_COMMAND_STRING - used;
	const size_t textLen = strlen( text );
	if( textLen + 1 > avail )
	{
		return;
	}
	char* dst = tokenized + used;
	memcpy( dst, text, textLen + 1 );
	argv[argc] = dst;
	argc++;
}

/*
============
idCmdArgs::SetArgs
============
*/
void idCmdArgs::SetArgs( int count, const char* const* values )
{
	Clear();
	if( count <= 0 || values == NULL )
	{
		return;
	}

	size_t totalLen = 0;
	for( int i = 0; i < count && argc < MAX_COMMAND_ARGS; i++ )
	{
		const char* src = ( values[i] != NULL ) ? values[i] : "";
		const size_t srcLen = strlen( src );
		if( totalLen >= MAX_COMMAND_STRING || srcLen + 1 > ( MAX_COMMAND_STRING - totalLen ) )
		{
			break;
		}
		memcpy( tokenized + totalLen, src, srcLen + 1 );
		argv[argc] = tokenized + totalLen;
		argc++;
		totalLen += srcLen + 1;
	}
}

/*
============
idCmdArgs::GetArgs
============
*/
const char* const* idCmdArgs::GetArgs( int* _argc )
{
	if( _argc != NULL )
	{
		*_argc = argc;
	}
	return ( const char** )&argv[0];
}

