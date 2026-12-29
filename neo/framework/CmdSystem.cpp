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

#include <cmath>

#ifdef ID_RETAIL
	idCVar net_allowCheats( "net_allowCheats", "0", CVAR_BOOL | CVAR_ROM, "Allow cheats in multiplayer" );
#else
	idCVar net_allowCheats( "net_allowCheats", "0", CVAR_BOOL | CVAR_NOCHEAT, "Allow cheats in multiplayer" );
#endif

// ---- TRACK J ( bake prep, the owner's ruling 13 of 2026-12-03: "The wait fix: take it, off by default, bake scripts turn it
// on" ): the buffer runs once a frame and once more for every OS event of that frame ( idEventLoop::RunEventLoop ), and each
// run took one count off `wait`, so `wait N` ran fewer than N frames whenever events arrived ( lanes/j/capture-repeat ).
// At 1 a wait takes at most one count a frame ( idLib::frameNumber ); at 0 one count a run, as before. Not archived ----
idCVar com_waitPerFrame( "com_waitPerFrame", "0", CVAR_SYSTEM | CVAR_BOOL, "1 = wait N waits N frames; 0 = one count each time the command buffer runs ( an OS event runs it once more in a frame ), as before" );
static int cmdWaitLastFrame = -1;
int cmdWaitExtraRuns = 0;		// buffer runs during a wait that were not the frame's first ( the bakes print it )
// ---- END TRACK J ----

/*
===============================================================================

	idCmdSystemLocal

===============================================================================
*/

struct commandDef_t
{
	char* 					name;
	cmdFunction_t			function;
	argCompletion_t			argCompletion;
	cmdArgCompleter_t		completerEx;
	int						flags;
	char* 					description;
};

namespace
{
struct legacyCompletionBridge_t
{
	idCmdCompletionList*	out;
	const char*				cmdName;
	int						cmdNameLen;
};

thread_local legacyCompletionBridge_t tlsLegacyCompletionBridge = { NULL, NULL, 0 };

class idScopedLegacyCompletionBridge
{
public:
	idScopedLegacyCompletionBridge( idCmdCompletionList* out, const char* cmdName ) :
		previous( tlsLegacyCompletionBridge )
	{
		tlsLegacyCompletionBridge.out = out;
		tlsLegacyCompletionBridge.cmdName = cmdName;
		tlsLegacyCompletionBridge.cmdNameLen = ( cmdName != NULL ) ? idStr::Length( cmdName ) : 0;
	}

	~idScopedLegacyCompletionBridge()
	{
		tlsLegacyCompletionBridge = previous;
	}

private:
	idScopedLegacyCompletionBridge( const idScopedLegacyCompletionBridge& );
	idScopedLegacyCompletionBridge& operator=( const idScopedLegacyCompletionBridge& );

	legacyCompletionBridge_t previous;
};

void LegacyArgCompletionTrampoline( const char* s )
{
	const legacyCompletionBridge_t& bridge = tlsLegacyCompletionBridge;
	if( bridge.out == NULL || s == NULL )
	{
		return;
	}

	const char* cand = s;
	if( bridge.cmdName != NULL && bridge.cmdNameLen > 0 )
	{
		if( idStr::Icmpn( cand, bridge.cmdName, bridge.cmdNameLen ) == 0 && cand[bridge.cmdNameLen] == ' ' )
		{
			cand += bridge.cmdNameLen + 1;
		}
	}

	if( cand[0] == '\0' )
	{
		return;
	}

	uint8 candFlags = CMD_CAND_NONE;
	const int candLen = idStr::Length( cand );
	if( candLen > 0 && cand[candLen - 1] == '/' )
	{
		candFlags = static_cast<uint8>( CMD_CAND_DIRECTORY | CMD_CAND_NO_SPACE );
	}

	bridge.out->AddCandidate( cand, NULL, NULL, candFlags );
}

class idLegacyCallbackCompletionList : public idCmdCompletionList
{
public:
	idLegacyCallbackCompletionList( const idStr& prefixCmd, void( *cb )( const char* s ) ) :
		prefixCmd( prefixCmd ),
		callback( cb )
	{
	}

	virtual void AddCandidate( const char* insertArg, const char* badge = NULL,
							   const char* description = NULL, uint8 flags = CMD_CAND_NONE )
	{
		( void )badge;
		( void )description;
		( void )flags;
		if( insertArg == NULL || insertArg[0] == '\0' )
		{
			return;
		}
		scratch = prefixCmd;
		scratch.Append( ' ' );
		scratch.Append( insertArg );
		callback( scratch.c_str() );
	}

private:
	idStr prefixCmd;
	idStr scratch;
	void ( *callback )( const char* s );
};

bool StripLeadingOnceIcmp( idStr& s, const char* prefix )
{
	if( prefix == NULL || prefix[0] == '\0' )
	{
		return false;
	}
	const int prefixLen = idStr::Length( prefix );
	const int len = s.Length();
	if( len < prefixLen || s.Icmpn( prefix, prefixLen ) != 0 )
	{
		return false;
	}
	const int newLen = len - prefixLen;
	for( int i = 0; i < newLen; i++ )
	{
		s[i] = s[i + prefixLen];
	}
	s.CapLength( newLen );
	return true;
}

void AppendFlagToken( idStr& dst, const char* token )
{
	if( dst.Length() > 0 )
	{
		dst.Append( ", " );
	}
	dst.Append( token );
}

void FormatCmdFlags( int flags, idStr& out )
{
	out.Empty();
	if( ( flags & CMD_FL_SYSTEM ) != 0 )
	{
		AppendFlagToken( out, "SYSTEM" );
	}
	if( ( flags & CMD_FL_RENDERER ) != 0 )
	{
		AppendFlagToken( out, "RENDERER" );
	}
	if( ( flags & CMD_FL_SOUND ) != 0 )
	{
		AppendFlagToken( out, "SOUND" );
	}
	if( ( flags & CMD_FL_GAME ) != 0 )
	{
		AppendFlagToken( out, "GAME" );
	}
	if( ( flags & CMD_FL_TOOL ) != 0 )
	{
		AppendFlagToken( out, "TOOL" );
	}
	if( ( flags & CMD_FL_CHEAT ) != 0 )
	{
		AppendFlagToken( out, "CHEAT" );
	}
	if( out.IsEmpty() )
	{
		out = "NONE";
	}
}

void FormatCVarFlags( int flags, idStr& out )
{
	out.Empty();
	if( ( flags & CVAR_SYSTEM ) != 0 )
	{
		AppendFlagToken( out, "SYSTEM" );
	}
	if( ( flags & CVAR_RENDERER ) != 0 )
	{
		AppendFlagToken( out, "RENDERER" );
	}
	if( ( flags & CVAR_SOUND ) != 0 )
	{
		AppendFlagToken( out, "SOUND" );
	}
	if( ( flags & CVAR_GUI ) != 0 )
	{
		AppendFlagToken( out, "GUI" );
	}
	if( ( flags & CVAR_GAME ) != 0 )
	{
		AppendFlagToken( out, "GAME" );
	}
	if( ( flags & CVAR_TOOL ) != 0 )
	{
		AppendFlagToken( out, "TOOL" );
	}
	if( ( flags & CVAR_ARCHIVE ) != 0 )
	{
		AppendFlagToken( out, "ARCHIVE" );
	}
	if( ( flags & CVAR_ROM ) != 0 )
	{
		AppendFlagToken( out, "ROM" );
	}
	if( ( flags & CVAR_INIT ) != 0 )
	{
		AppendFlagToken( out, "INIT" );
	}
	if( ( flags & CVAR_CHEAT ) != 0 )
	{
		AppendFlagToken( out, "CHEAT" );
	}
	if( ( flags & CVAR_SERVERINFO ) != 0 )
	{
		AppendFlagToken( out, "SERVERINFO" );
	}
	if( ( flags & CVAR_NETWORKSYNC ) != 0 )
	{
		AppendFlagToken( out, "NETWORKSYNC" );
	}
	if( ( flags & CVAR_STATIC ) != 0 )
	{
		AppendFlagToken( out, "STATIC" );
	}
	if( ( flags & CVAR_MODIFIED ) != 0 )
	{
		AppendFlagToken( out, "MODIFIED" );
	}
	if( out.IsEmpty() )
	{
		out = "NONE";
	}
}
}

/*
================================================
idCmdSystemLocal
================================================
*/
class idCmdSystemLocal : public idCmdSystem
{
public:
							idCmdSystemLocal() :
								sortedDirty( true ),
								wait( 0 ),
								textLength( 0 ),
								folderCacheValid( false ),
								folderCacheFsGen( 0u ),
								folderCacheStripFolder( 0 ),
								folderCacheHasExtArg( false )
							{
							}

	virtual void			Init();
	virtual void			Shutdown();

	virtual void			AddCommand( const char* cmdName, cmdFunction_t function, int flags, const char* description, argCompletion_t argCompletion = NULL );
	virtual void			RemoveCommand( const char* cmdName );
	virtual void			RemoveFlaggedCommands( int flags );

	virtual void			CommandCompletion( void( *callback )( const char* s ) );
	virtual void			ArgCompletion( const char* cmdString, void( *callback )( const char* s ) );
	virtual void			ExecuteCommandText( const char* text );
	virtual void			AppendCommandText( const char* text );

	virtual void			BufferCommandText( cmdExecution_t exec, const char* text );
	virtual void			ExecuteCommandBuffer();

	virtual void			ArgCompletion_FolderExtension( const idCmdArgs& args, void( *callback )( const char* s ), const char* folder, int stripFolder, ... );
	virtual void			ArgCompletion_DeclName( const idCmdArgs& args, void( *callback )( const char* s ), int type );

	virtual void			BufferCommandArgs( cmdExecution_t exec, const idCmdArgs& args );

	virtual void			SetupReloadEngine( const idCmdArgs& args );
	virtual bool			PostReloadEngine();

	virtual void			AddCommandEx( const char* cmdName, cmdFunction_t function, int flags, const char* description, cmdArgCompleter_t completer );
	virtual bool			FindCommandInfo( const char* cmdName, cmdInfo_t& out ) const;
	virtual int				GetNumCommands() const;
	virtual bool			GetCommandInfoBySortedIndex( int sortedIndex, cmdInfo_t& out ) const;
	virtual bool			CompleteCommandArgs( const cmdCompletionContext_t& ctx, idCmdCompletionList& out );

	void					SetWait( int numFrames )
	{
		wait = numFrames;
	}

private:
	static const int		MAX_CMD_BUFFER = 0x10000;

	idList<commandDef_t*>	commands;
	idHashIndex				commandHash;
	mutable idList<int>		sortedCmdIndices;
	mutable bool			sortedDirty;

	int						wait;
	int						textLength;
	byte					textBuf[MAX_CMD_BUFFER];

	bool					folderCacheValid;
	uint32					folderCacheFsGen;
	int						folderCacheStripFolder;
	bool					folderCacheHasExtArg;
	idStr					folderCacheFolder;
	idStr					folderCacheDirPath;
	idStr					folderCacheJoinedExts;
	idStrList				folderCacheEntries;

	// piggybacks on the text buffer, avoids tokenize again and screwing it up
	idList<idCmdArgs>		tokenizedCmds;

	// a command stored to be executed after a reloadEngine and all associated commands have been processed
	idCmdArgs				postReload;

private:
	int						FindCommandIndex( const char* cmdName ) const;
	void					AddCommandInternal( const char* cmdName, cmdFunction_t function, int flags, const char* description, argCompletion_t argCompletion, cmdArgCompleter_t completerEx );
	void					EnsureSorted() const;
	void					ExecuteTokenizedString( const idCmdArgs& args );
	void					InsertCommandText( const char* text );

	static void				ListByFlags( const idCmdArgs& args, cmdFlags_t flags );
	static void				List_f( const idCmdArgs& args );
	static void				SystemList_f( const idCmdArgs& args );
	static void				RendererList_f( const idCmdArgs& args );
	static void				SoundList_f( const idCmdArgs& args );
	static void				GameList_f( const idCmdArgs& args );
	static void				ToolList_f( const idCmdArgs& args );
	static void				Exec_f( const idCmdArgs& args );
	static void				Vstr_f( const idCmdArgs& args );
	static void				Vstr_Complete_f( const cmdCompletionContext_t& ctx, idCmdCompletionList& out );
	static void				Help_f( const idCmdArgs& args );
	static void				Help_Complete_f( const cmdCompletionContext_t& ctx, idCmdCompletionList& out );
	static void				Echo_f( const idCmdArgs& args );
	static void				Parse_f( const idCmdArgs& args );
	static void				Wait_f( const idCmdArgs& args );
	static void				PrintMemInfo_f( const idCmdArgs& args );
};

idCmdSystemLocal			cmdSystemLocal;
idCmdSystem* 				cmdSystem = &cmdSystemLocal;

/*
================================================
idSort_CmdIndex
================================================
*/
class idSort_CmdIndex : public idSort_Quick< int, idSort_CmdIndex >
{
public:
	explicit idSort_CmdIndex( const commandDef_t* const* cmds ) :
		cmds( cmds )
	{
	}

	int Compare( const int& a, const int& b ) const
	{
		const int r = idStr::Icmp( cmds[a]->name, cmds[b]->name );
		if( r != 0 )
		{
			return r;
		}
		return idStr::Cmp( cmds[a]->name, cmds[b]->name );
	}

private:
	const commandDef_t* const* cmds;
};

/*
============
idCmdSystemLocal::FindCommandIndex
============
*/
int idCmdSystemLocal::FindCommandIndex( const char* cmdName ) const
{
	if( cmdName == NULL || cmdName[0] == '\0' )
	{
		return -1;
	}

	const int hash = commandHash.GenerateKey( cmdName, false );
	for( int i = commandHash.First( hash ); i != -1; i = commandHash.Next( i ) )
	{
		if( idStr::Icmp( commands[i]->name, cmdName ) == 0 )
		{
			return i;
		}
	}
	return -1;
}

/*
============
idCmdSystemLocal::EnsureSorted
============
*/
void idCmdSystemLocal::EnsureSorted() const
{
	if( !sortedDirty )
	{
		return;
	}

	const int count = commands.Num();
	sortedCmdIndices.SetNum( count );
	for( int i = 0; i < count; i++ )
	{
		sortedCmdIndices[i] = i;
	}
	if( count > 1 )
	{
		sortedCmdIndices.SortWithTemplate( idSort_CmdIndex( commands.Ptr() ) );
	}
	sortedDirty = false;
}

/*
============
idCmdSystemLocal::ListByFlags
============
*/
void idCmdSystemLocal::ListByFlags( const idCmdArgs& args, cmdFlags_t flags )
{
	int i;
	idStr match;
	const commandDef_t* cmd;

	if( args.Argc() > 1 )
	{
		match = args.Args( 1, -1 );
		match.Replace( " ", "" );
	}
	else
	{
		match = "";
	}

	cmdSystemLocal.EnsureSorted();

	int numListed = 0;
	for( i = 0; i < cmdSystemLocal.sortedCmdIndices.Num(); i++ )
	{
		cmd = cmdSystemLocal.commands[ cmdSystemLocal.sortedCmdIndices[i] ];
		if( flags != CMD_FL_ALL && !( cmd->flags & flags ) )
		{
			continue;
		}
		if( match.Length() && idStr( cmd->name ).Filter( match, false ) == 0 )
		{
			continue;
		}

		common->Printf( "  %-21s %s\n", cmd->name, cmd->description );
		numListed++;
	}

	common->Printf( "%i commands\n", numListed );
}

/*
============
idCmdSystemLocal::List_f
============
*/
void idCmdSystemLocal::List_f( const idCmdArgs& args )
{
	idCmdSystemLocal::ListByFlags( args, CMD_FL_ALL );
}

/*
============
idCmdSystemLocal::SystemList_f
============
*/
void idCmdSystemLocal::SystemList_f( const idCmdArgs& args )
{
	idCmdSystemLocal::ListByFlags( args, CMD_FL_SYSTEM );
}

/*
============
idCmdSystemLocal::RendererList_f
============
*/
void idCmdSystemLocal::RendererList_f( const idCmdArgs& args )
{
	idCmdSystemLocal::ListByFlags( args, CMD_FL_RENDERER );
}

/*
============
idCmdSystemLocal::SoundList_f
============
*/
void idCmdSystemLocal::SoundList_f( const idCmdArgs& args )
{
	idCmdSystemLocal::ListByFlags( args, CMD_FL_SOUND );
}

/*
============
idCmdSystemLocal::GameList_f
============
*/
void idCmdSystemLocal::GameList_f( const idCmdArgs& args )
{
	idCmdSystemLocal::ListByFlags( args, CMD_FL_GAME );
}

/*
============
idCmdSystemLocal::ToolList_f
============
*/
void idCmdSystemLocal::ToolList_f( const idCmdArgs& args )
{
	idCmdSystemLocal::ListByFlags( args, CMD_FL_TOOL );
}

/*
===============
idCmdSystemLocal::Exec_f
===============
*/
void idCmdSystemLocal::Exec_f( const idCmdArgs& args )
{
	char* 	f;
	int		len;
	idStr	filename;

	if( args.Argc() != 2 )
	{
		common->Printf( "exec <filename> : execute a script file\n" );
		return;
	}

	filename = args.Argv( 1 );
	filename.DefaultFileExtension( ".cfg" );
	len = fileSystem->ReadFile( filename, reinterpret_cast<void**>( &f ), NULL );
	if( !f )
	{
		common->Printf( "couldn't exec %s\n", args.Argv( 1 ) );
		return;
	}
	common->Printf( "execing %s\n", args.Argv( 1 ) );

	cmdSystemLocal.BufferCommandText( CMD_EXEC_INSERT, f );

	fileSystem->FreeFile( f );
}

/*
===============
idCmdSystemLocal::Vstr_f

Inserts the current value of a cvar as command text
===============
*/
void idCmdSystemLocal::Vstr_f( const idCmdArgs& args )
{
	const char* v;

	if( args.Argc() != 2 )
	{
		common->Printf( "vstr <variablename> : execute a variable command\n" );
		return;
	}

	v = cvarSystem->GetCVarString( args.Argv( 1 ) );

	cmdSystemLocal.BufferCommandText( CMD_EXEC_APPEND, va( "%s\n", v ) );
}

/*
===============
idCmdSystemLocal::Vstr_Complete_f
===============
*/
void idCmdSystemLocal::Vstr_Complete_f( const cmdCompletionContext_t& ctx, idCmdCompletionList& out )
{
	if( ctx.argIndex != 1 || cvarSystem == NULL )
	{
		return;
	}

	const int numCVars = cvarSystem->GetNumCVars();
	idStr badge;
	cvarInfo_t info;
	for( int i = 0; i < numCVars; i++ )
	{
		if( !cvarSystem->GetCVarInfoBySortedIndex( i, info ) || info.name == NULL || info.name[0] == '\0' )
		{
			continue;
		}
		badge = "= ";
		badge.Append( ( info.value != NULL ) ? info.value : "" );
		out.AddCandidate( info.name, badge.c_str(), info.description );
	}
}

/*
===============
idCmdSystemLocal::Help_Complete_f
===============
*/
void idCmdSystemLocal::Help_Complete_f( const cmdCompletionContext_t& ctx, idCmdCompletionList& out )
{
	if( ctx.argIndex != 1 )
	{
		return;
	}

	if( cmdSystem != NULL )
	{
		const int numCmds = cmdSystem->GetNumCommands();
		cmdInfo_t cmdInfo;
		for( int i = 0; i < numCmds; i++ )
		{
			if( !cmdSystem->GetCommandInfoBySortedIndex( i, cmdInfo ) || cmdInfo.name == NULL || cmdInfo.name[0] == '\0' )
			{
				continue;
			}
			out.AddCandidate( cmdInfo.name, "[CMD]", cmdInfo.description );
		}
	}

	if( cvarSystem != NULL )
	{
		const int numCVars = cvarSystem->GetNumCVars();
		cvarInfo_t cvarInfo;
		for( int i = 0; i < numCVars; i++ )
		{
			if( !cvarSystem->GetCVarInfoBySortedIndex( i, cvarInfo ) || cvarInfo.name == NULL || cvarInfo.name[0] == '\0' )
			{
				continue;
			}
			const char* typeBadge = "[STR]";
			if( ( cvarInfo.flags & CVAR_BOOL ) != 0 )
			{
				typeBadge = "[BOOL]";
			}
			else if( ( cvarInfo.flags & CVAR_INTEGER ) != 0 )
			{
				typeBadge = "[INT]";
			}
			else if( ( cvarInfo.flags & CVAR_FLOAT ) != 0 )
			{
				typeBadge = "[FLT]";
			}
			out.AddCandidate( cvarInfo.name, typeBadge, cvarInfo.description );
		}
	}
}

/*
===============
idCmdSystemLocal::Help_f
===============
*/
void idCmdSystemLocal::Help_f( const idCmdArgs& args )
{
	if( args.Argc() < 2 || args.Argv( 1 )[0] == '\0' )
	{
		common->Printf( "usage: help <command_or_cvar>\n" );
		return;
	}

	const char* query = args.Argv( 1 );
	cmdInfo_t cmdInfo;
	cvarInfo_t cvarInfo;
	const bool foundCmd = ( cmdSystem != NULL ) && cmdSystem->FindCommandInfo( query, cmdInfo );
	const bool foundCVar = ( cvarSystem != NULL ) && cvarSystem->FindCVarInfo( query, cvarInfo );

	if( foundCmd )
	{
		idStr flagsStr;
		FormatCmdFlags( cmdInfo.flags, flagsStr );
		common->Printf( S_COLOR_CYAN "%s" S_COLOR_WHITE " [command]\n", cmdInfo.name );
		common->Printf( "  flags:       %s\n", flagsStr.c_str() );
		common->Printf( "  completion:  %s\n", cmdInfo.hasArgCompletion ? "yes" : "no" );
		if( cmdInfo.description != NULL && cmdInfo.description[0] != '\0' )
		{
			common->Printf( "  description: %s\n", cmdInfo.description );
		}
	}

	if( foundCVar )
	{
		const char* typeName = "string";
		if( ( cvarInfo.flags & CVAR_BOOL ) != 0 )
		{
			typeName = "bool";
		}
		else if( ( cvarInfo.flags & CVAR_INTEGER ) != 0 )
		{
			typeName = "int";
		}
		else if( ( cvarInfo.flags & CVAR_FLOAT ) != 0 )
		{
			typeName = "float";
		}

		idStr flagsStr;
		FormatCVarFlags( cvarInfo.flags, flagsStr );
		const char* curVal = ( cvarInfo.value != NULL ) ? cvarInfo.value : "";
		const char* defVal = ( cvarInfo.resetValue != NULL ) ? cvarInfo.resetValue : "";

		common->Printf( S_COLOR_CYAN "%s" S_COLOR_WHITE " [cvar: %s]\n", cvarInfo.name, typeName );
		common->Printf( "  value:       \"%s\"\n", curVal );
		common->Printf( "  default:     \"%s\"\n", defVal );
		if( cvarInfo.valueStrings != NULL && cvarInfo.valueStrings[0] != NULL )
		{
			idStr valuesStr;
			for( int i = 0; cvarInfo.valueStrings[i] != NULL; i++ )
			{
				if( i > 0 )
				{
					valuesStr.Append( ", " );
				}
				valuesStr.Append( cvarInfo.valueStrings[i] );
			}
			common->Printf( "  values:      [%s]\n", valuesStr.c_str() );
		}
		else if( std::isfinite( cvarInfo.valueMin ) && std::isfinite( cvarInfo.valueMax ) && cvarInfo.valueMin < cvarInfo.valueMax )
		{
			common->Printf( "  range:       [%s..%s]\n", idStr( cvarInfo.valueMin ).c_str(), idStr( cvarInfo.valueMax ).c_str() );
		}
		common->Printf( "  flags:       %s\n", flagsStr.c_str() );
		if( cvarInfo.description != NULL && cvarInfo.description[0] != '\0' )
		{
			common->Printf( "  description: %s\n", cvarInfo.description );
		}
	}

	if( !foundCmd && !foundCVar )
	{
		common->Printf( "help: no command or cvar named '%s'\n", query );

		static const int MAX_SUGGESTIONS = 8;
		const char* suggestions[MAX_SUGGESTIONS];
		const char* suggestionKinds[MAX_SUGGESTIONS];
		int numSuggestions = 0;

		if( cmdSystem != NULL )
		{
			const int numCmds = cmdSystem->GetNumCommands();
			for( int i = 0; i < numCmds && numSuggestions < MAX_SUGGESTIONS; i++ )
			{
				if( cmdSystem->GetCommandInfoBySortedIndex( i, cmdInfo ) && cmdInfo.name != NULL )
				{
					if( idStr::FindText( cmdInfo.name, query, false ) != -1 )
					{
						suggestions[numSuggestions] = cmdInfo.name;
						suggestionKinds[numSuggestions] = "[CMD]";
						numSuggestions++;
					}
				}
			}
		}

		if( cvarSystem != NULL )
		{
			const int numCVars = cvarSystem->GetNumCVars();
			for( int i = 0; i < numCVars && numSuggestions < MAX_SUGGESTIONS; i++ )
			{
				if( cvarSystem->GetCVarInfoBySortedIndex( i, cvarInfo ) && cvarInfo.name != NULL )
				{
					if( idStr::FindText( cvarInfo.name, query, false ) != -1 )
					{
						suggestions[numSuggestions] = cvarInfo.name;
						suggestionKinds[numSuggestions] = "[CVAR]";
						numSuggestions++;
					}
				}
			}
		}

		if( numSuggestions > 0 )
		{
			common->Printf( "Did you mean:\n" );
			for( int i = 0; i < numSuggestions; i++ )
			{
				common->Printf( "  %-32s %s\n", suggestions[i], suggestionKinds[i] );
			}
		}
	}
}

/*
===============
idCmdSystemLocal::Echo_f

Just prints the rest of the line to the console
===============
*/
void idCmdSystemLocal::Echo_f( const idCmdArgs& args )
{
	int		i;

	for( i = 1; i < args.Argc(); i++ )
	{
		common->Printf( "%s ", args.Argv( i ) );
	}
	common->Printf( "\n" );
}

/*
============
idCmdSystemLocal::Wait_f

Causes execution of the remainder of the command buffer to be delayed until next frame.
============
*/
void idCmdSystemLocal::Wait_f( const idCmdArgs& args )
{
	if( args.Argc() == 2 )
	{
		cmdSystemLocal.SetWait( atoi( args.Argv( 1 ) ) );
	}
	else
	{
		cmdSystemLocal.SetWait( 1 );
	}
}

/*
============
idCmdSystemLocal::Parse_f

This just prints out how the rest of the line was parsed, as a debugging tool.
============
*/
void idCmdSystemLocal::Parse_f( const idCmdArgs& args )
{
	int		i;

	for( i = 0; i < args.Argc(); i++ )
	{
		common->Printf( "%i: %s\n", i, args.Argv( i ) );
	}
}

/*
============
idCmdSystemLocal::Init
============
*/
void idCmdSystemLocal::Init()
{

	AddCommand( "listCmds", List_f, CMD_FL_SYSTEM, "lists commands" );
	AddCommand( "listSystemCmds", SystemList_f, CMD_FL_SYSTEM, "lists system commands" );
	AddCommand( "listRendererCmds", RendererList_f, CMD_FL_SYSTEM, "lists renderer commands" );
	AddCommand( "listSoundCmds", SoundList_f, CMD_FL_SYSTEM, "lists sound commands" );
	AddCommand( "listGameCmds", GameList_f, CMD_FL_SYSTEM, "lists game commands" );
	AddCommand( "listToolCmds", ToolList_f, CMD_FL_SYSTEM, "lists tool commands" );
	AddCommand( "exec", Exec_f, CMD_FL_SYSTEM, "executes a config file", ArgCompletion_ConfigName );
	AddCommandEx( "vstr", Vstr_f, CMD_FL_SYSTEM, "inserts the current value of a cvar as command text", Vstr_Complete_f );
	AddCommandEx( "help", Help_f, CMD_FL_SYSTEM, "prints detailed help for a command or cvar", Help_Complete_f );
	AddCommand( "echo", Echo_f, CMD_FL_SYSTEM, "prints text" );
	AddCommand( "parse", Parse_f, CMD_FL_SYSTEM, "prints tokenized string" );
	AddCommand( "wait", Wait_f, CMD_FL_SYSTEM, "delays remaining buffered commands one or more frames" );

	// link in all the commands declared with static idCommandLink variables or CONSOLE_COMMAND macros
	for( idCommandLink* link = CommandLinks(); link != NULL; link = link->next )
	{
		if( link->cmdName_ == NULL || link->cmdName_[0] == '\0' )
		{
			continue;
		}
		const int flags = ( link->flags_ != 0 ) ? link->flags_ : CMD_FL_SYSTEM;
		if( link->completerEx_ != NULL )
		{
			AddCommandEx( link->cmdName_, link->function_, flags, link->description_, link->completerEx_ );
		}
		else
		{
			AddCommand( link->cmdName_, link->function_, flags, link->description_, link->argCompletion_ );
		}
	}

	folderCacheValid = false;
	folderCacheFsGen = 0u;
	folderCacheStripFolder = 0;
	folderCacheHasExtArg = false;
	folderCacheFolder.Clear();
	folderCacheDirPath.Clear();
	folderCacheJoinedExts.Clear();
	folderCacheEntries.Clear();

	textLength = 0;
}

/*
============
idCmdSystemLocal::Shutdown
============
*/
void idCmdSystemLocal::Shutdown()
{
	for( int i = 0; i < commands.Num(); i++ )
	{
		commandDef_t* cmd = commands[i];
		Mem_Free( cmd->name );
		Mem_Free( cmd->description );
		delete cmd;
	}
	commands.Clear();
	commandHash.Free();
	sortedCmdIndices.Clear();
	sortedDirty = true;

	folderCacheValid = false;
	folderCacheFsGen = 0u;
	folderCacheStripFolder = 0;
	folderCacheHasExtArg = false;
	folderCacheFolder.Clear();
	folderCacheDirPath.Clear();
	folderCacheJoinedExts.Clear();
	folderCacheEntries.Clear();
	tokenizedCmds.Clear();
	postReload.Clear();
}

/*
============
idCmdSystemLocal::AddCommandInternal
============
*/
void idCmdSystemLocal::AddCommandInternal( const char* cmdName, cmdFunction_t function, int flags, const char* description, argCompletion_t argCompletion, cmdArgCompleter_t completerEx )
{
	if( cmdName == NULL || cmdName[0] == '\0' )
	{
		return;
	}

	if( description == NULL )
	{
		description = "";
	}

	if( flags == 0 )
	{
		flags = CMD_FL_SYSTEM;
	}

	// fail if the command already exists
	const int existingIdx = FindCommandIndex( cmdName );
	if( existingIdx != -1 )
	{
		if( function != commands[existingIdx]->function )
		{
			common->Printf( "idCmdSystemLocal::AddCommand: %s already defined\n", cmdName );
		}
		return;
	}

	commandDef_t* cmd = new( TAG_SYSTEM ) commandDef_t;
	cmd->name = Mem_CopyString( cmdName );
	cmd->function = function;
	cmd->argCompletion = argCompletion;
	cmd->completerEx = completerEx;
	cmd->flags = flags;
	cmd->description = Mem_CopyString( description );

	const int idx = commands.Append( cmd );
	const int hash = commandHash.GenerateKey( cmd->name, false );
	commandHash.Add( hash, idx );
	sortedDirty = true;
}

/*
============
idCmdSystemLocal::AddCommand
============
*/
void idCmdSystemLocal::AddCommand( const char* cmdName, cmdFunction_t function, int flags, const char* description, argCompletion_t argCompletion )
{
	AddCommandInternal( cmdName, function, flags, description, argCompletion, NULL );
}

/*
============
idCmdSystemLocal::AddCommandEx
============
*/
void idCmdSystemLocal::AddCommandEx( const char* cmdName, cmdFunction_t function, int flags, const char* description, cmdArgCompleter_t completer )
{
	AddCommandInternal( cmdName, function, flags, description, NULL, completer );
}

/*
============
idCmdSystemLocal::RemoveCommand
============
*/
void idCmdSystemLocal::RemoveCommand( const char* cmdName )
{
	if( cmdName == NULL || cmdName[0] == '\0' )
	{
		return;
	}

	const int idx = FindCommandIndex( cmdName );
	if( idx == -1 )
	{
		return;
	}

	commandDef_t* cmd = commands[idx];
	const int hash = commandHash.GenerateKey( cmd->name, false );
	Mem_Free( cmd->name );
	Mem_Free( cmd->description );
	delete cmd;

	commands.RemoveIndex( idx );
	commandHash.RemoveIndex( hash, idx );
	sortedDirty = true;
}

/*
============
idCmdSystemLocal::RemoveFlaggedCommands
============
*/
void idCmdSystemLocal::RemoveFlaggedCommands( int flags )
{
	int writeIdx = 0;
	bool removedAny = false;

	for( int i = 0; i < commands.Num(); i++ )
	{
		commandDef_t* cmd = commands[i];
		if( cmd->flags & flags )
		{
			Mem_Free( cmd->name );
			Mem_Free( cmd->description );
			delete cmd;
			removedAny = true;
		}
		else
		{
			commands[writeIdx++] = cmd;
		}
	}

	if( !removedAny )
	{
		return;
	}

	commands.SetNum( writeIdx );

	commandHash.Clear();
	for( int i = 0; i < commands.Num(); i++ )
	{
		const int hash = commandHash.GenerateKey( commands[i]->name, false );
		commandHash.Add( hash, i );
	}
	sortedDirty = true;
}

/*
============
idCmdSystemLocal::CommandCompletion
============
*/
void idCmdSystemLocal::CommandCompletion( void( *callback )( const char* s ) )
{
	if( callback == NULL )
	{
		return;
	}

	EnsureSorted();
	for( int i = 0; i < sortedCmdIndices.Num(); i++ )
	{
		callback( commands[ sortedCmdIndices[i] ]->name );
	}
}

/*
============
idCmdSystemLocal::ArgCompletion
============
*/
void idCmdSystemLocal::ArgCompletion( const char* cmdString, void( *callback )( const char* s ) )
{
	if( cmdString == NULL || callback == NULL )
	{
		return;
	}

	idCmdArgs args;
	args.TokenizeString( cmdString, false );
	if( args.Argc() < 1 )
	{
		return;
	}

	const int idx = FindCommandIndex( args.Argv( 0 ) );
	if( idx == -1 )
	{
		return;
	}

	const commandDef_t* cmd = commands[idx];
	const argCompletion_t legacyCompleter = cmd->argCompletion;
	const cmdArgCompleter_t completerEx = cmd->completerEx;

	if( legacyCompleter != NULL )
	{
		legacyCompleter( args, callback );
	}
	else if( completerEx != NULL )
	{
		// Detect unquoted trailing whitespace so "cmd arg1 " completes argIndex 2 with empty prefix.
		bool inQuotes = false;
		bool lastWasUnquotedSpace = false;
		for( const char* p = cmdString; *p != '\0'; p++ )
		{
			if( *p == '"' )
			{
				inQuotes = !inQuotes;
				lastWasUnquotedSpace = false;
			}
			else if( !inQuotes && ( ( uint8 )( *p ) <= 0x20 ) )
			{
				lastWasUnquotedSpace = true;
			}
			else
			{
				lastWasUnquotedSpace = false;
			}
		}

		int argIndex = 1;
		const char* argPrefix = "";
		idStr prefixCmd;
		if( lastWasUnquotedSpace )
		{
			argIndex = args.Argc();
			argPrefix = "";
			prefixCmd = args.Args( 0, args.Argc() - 1 );
		}
		else if( args.Argc() > 1 )
		{
			argIndex = args.Argc() - 1;
			argPrefix = args.Argv( args.Argc() - 1 );
			prefixCmd = args.Args( 0, argIndex - 1 );
		}
		else
		{
			argIndex = 1;
			argPrefix = "";
			prefixCmd = args.Argv( 0 );
		}

		const cmdCompletionContext_t ctx = { args, argIndex, argPrefix };
		idLegacyCallbackCompletionList listAdapter( prefixCmd, callback );
		completerEx( ctx, listAdapter );
	}
}

/*
============
idCmdSystemLocal::FindCommandInfo
============
*/
bool idCmdSystemLocal::FindCommandInfo( const char* cmdName, cmdInfo_t& out ) const
{
	const int idx = FindCommandIndex( cmdName );
	if( idx == -1 )
	{
		memset( &out, 0, sizeof( out ) );
		return false;
	}

	const commandDef_t* cmd = commands[idx];
	out.name = cmd->name;
	out.description = cmd->description;
	out.flags = cmd->flags;
	out.hasArgCompletion = ( cmd->argCompletion != NULL || cmd->completerEx != NULL );
	return true;
}

/*
============
idCmdSystemLocal::GetNumCommands
============
*/
int idCmdSystemLocal::GetNumCommands() const
{
	return commands.Num();
}

/*
============
idCmdSystemLocal::GetCommandInfoBySortedIndex
============
*/
bool idCmdSystemLocal::GetCommandInfoBySortedIndex( int sortedIndex, cmdInfo_t& out ) const
{
	if( sortedIndex < 0 || sortedIndex >= commands.Num() )
	{
		memset( &out, 0, sizeof( out ) );
		return false;
	}

	EnsureSorted();
	const commandDef_t* cmd = commands[ sortedCmdIndices[sortedIndex] ];
	out.name = cmd->name;
	out.description = cmd->description;
	out.flags = cmd->flags;
	out.hasArgCompletion = ( cmd->argCompletion != NULL || cmd->completerEx != NULL );
	return true;
}

/*
============
idCmdSystemLocal::CompleteCommandArgs
============
*/
bool idCmdSystemLocal::CompleteCommandArgs( const cmdCompletionContext_t& ctx, idCmdCompletionList& out )
{
	if( ctx.args.Argc() < 1 || ctx.args.Argv( 0 )[0] == '\0' )
	{
		return false;
	}

	const int idx = FindCommandIndex( ctx.args.Argv( 0 ) );
	if( idx == -1 )
	{
		return false;
	}

	const commandDef_t* cmd = commands[idx];
	const cmdArgCompleter_t completerEx = cmd->completerEx;
	const argCompletion_t legacyCompleter = cmd->argCompletion;
	const char* prefix = ( ctx.prefix != NULL ) ? ctx.prefix : "";

	if( completerEx != NULL )
	{
		const cmdCompletionContext_t normalizedCtx = { ctx.args, ctx.argIndex, prefix };
		completerEx( normalizedCtx, out );
		return true;
	}

	if( legacyCompleter == NULL || ctx.argIndex != 1 )
	{
		return false;
	}

	idScopedLegacyCompletionBridge scope( &out, ctx.args.Argv( 0 ) );
	if( ctx.args.Argc() > 2 || idStr::Cmp( ctx.args.Argv( 1 ), prefix ) != 0 )
	{
		idCmdArgs legacyArgs;
		legacyArgs.AppendArg( ctx.args.Argv( 0 ) );
		if( prefix[0] != '\0' )
		{
			legacyArgs.AppendArg( prefix );
		}
		legacyCompleter( legacyArgs, LegacyArgCompletionTrampoline );
	}
	else
	{
		legacyCompleter( ctx.args, LegacyArgCompletionTrampoline );
	}
	return true;
}

/*
============
idCmdSystemLocal::ExecuteTokenizedString
============
*/
void idCmdSystemLocal::ExecuteTokenizedString( const idCmdArgs& args )
{
	// execute the command line
	if( !args.Argc() )
	{
		return;		// no tokens
	}

	// check registered command functions
	const int idx = FindCommandIndex( args.Argv( 0 ) );
	if( idx != -1 )
	{
		const commandDef_t* cmd = commands[idx];
		const cmdFunction_t fn = cmd->function;
		const int flags = cmd->flags;

		if( ( flags & ( CMD_FL_CHEAT | CMD_FL_TOOL ) ) && common->IsMultiplayer() && !net_allowCheats.GetBool() )
		{
			common->Printf( "Command '%s' not valid in multiplayer mode.\n", cmd->name );
			return;
		}
		// perform the action
		if( fn != NULL )
		{
			fn( args );
			return;
		}
	}

	// check cvars
	if( cvarSystem->Command( args ) )
	{
		return;
	}

	common->Printf( "Unknown command '%s'\n", args.Argv( 0 ) );
}

/*
============
idCmdSystemLocal::ExecuteCommandText

Tokenizes, then executes.
============
*/
void idCmdSystemLocal::ExecuteCommandText( const char* text )
{
	ExecuteTokenizedString( idCmdArgs( text, false ) );
}

/*
============
idCmdSystemLocal::InsertCommandText

Adds command text immediately after the current command
Adds a \n to the text
============
*/
void idCmdSystemLocal::InsertCommandText( const char* text )
{
	int		len;
	int		i;

	len = strlen( text ) + 1;
	if( len + textLength > ( int )sizeof( textBuf ) )
	{
		common->Printf( "idCmdSystemLocal::InsertText: buffer overflow\n" );
		return;
	}

	// move the existing command text
	for( i = textLength - 1; i >= 0; i-- )
	{
		textBuf[ i + len ] = textBuf[ i ];
	}

	// copy the new text in
	memcpy( textBuf, text, len - 1 );

	// add a \n
	textBuf[ len - 1 ] = '\n';

	textLength += len;
}

/*
============
idCmdSystemLocal::AppendCommandText

Adds command text at the end of the buffer, does NOT add a final \n
============
*/
void idCmdSystemLocal::AppendCommandText( const char* text )
{
	int l;

	l = strlen( text );

	if( textLength + l >= ( int )sizeof( textBuf ) )
	{
		common->Printf( "idCmdSystemLocal::AppendText: buffer overflow\n" );
		return;
	}
	memcpy( textBuf + textLength, text, l );
	textLength += l;
}

/*
============
idCmdSystemLocal::BufferCommandText
============
*/
void idCmdSystemLocal::BufferCommandText( cmdExecution_t exec, const char* text )
{
	switch( exec )
	{
		case CMD_EXEC_NOW:
		{
			ExecuteCommandText( text );
			break;
		}
		case CMD_EXEC_INSERT:
		{
			InsertCommandText( text );
			break;
		}
		case CMD_EXEC_APPEND:
		{
			AppendCommandText( text );
			break;
		}
		default:
		{
			common->FatalError( "idCmdSystemLocal::BufferCommandText: bad exec type" );
		}
	}
}

/*
============
idCmdSystemLocal::BufferCommandArgs
============
*/
void idCmdSystemLocal::BufferCommandArgs( cmdExecution_t exec, const idCmdArgs& args )
{
	switch( exec )
	{
		case CMD_EXEC_NOW:
		{
			ExecuteTokenizedString( args );
			break;
		}
		case CMD_EXEC_APPEND:
		{
			AppendCommandText( "_execTokenized\n" );
			tokenizedCmds.Append( args );
			break;
		}
		default:
		{
			common->FatalError( "idCmdSystemLocal::BufferCommandArgs: bad exec type" );
		}
	}
}

/*
============
idCmdSystemLocal::ExecuteCommandBuffer
============
*/
void idCmdSystemLocal::ExecuteCommandBuffer()
{
	int			i;
	char* 		text;
	int			quotes;
	idCmdArgs	args;

	while( textLength )
	{

		// ---- TRACK J ( bake prep, ruling 13; Neon's review D1 ): at 1, a frame that took a count off a wait runs nothing
		// after it in that frame, also when that count was the last and an OS event runs the buffer again: the commands after
		// `wait N` run N frames later, never N - 1 ----
		if( com_waitPerFrame.GetBool() && cmdWaitLastFrame == idLib::frameNumber )
		{
			cmdWaitExtraRuns++;
			break;
		}
		// ---- END TRACK J ----

		if( wait )
		{
			// skip out while text still remains in buffer, leaving it for next frame
			// ---- TRACK J ( bake prep, ruling 13 ) ----
			if( cmdWaitLastFrame == idLib::frameNumber )
			{
				cmdWaitExtraRuns++;
			}
			if( !com_waitPerFrame.GetBool() || cmdWaitLastFrame != idLib::frameNumber )
			{
				wait--;
				cmdWaitLastFrame = idLib::frameNumber;
			}
			// ---- END TRACK J ----
			break;
		}

		// find a \n or ; line break
		text = ( char* )textBuf;

		quotes = 0;
		for( i = 0; i < textLength; i++ )
		{
			if( text[i] == '"' )
			{
				quotes++;
			}
			if( !( quotes & 1 ) &&  text[i] == ';' )
			{
				break;	// don't break if inside a quoted string
			}
			if( text[i] == '\n' || text[i] == '\r' )
			{
				break;
			}
		}

		text[i] = 0;

		if( !idStr::Cmp( text, "_execTokenized" ) )
		{
			args = tokenizedCmds[ 0 ];
			tokenizedCmds.RemoveIndex( 0 );
		}
		else
		{
			args.TokenizeString( text, false );
		}

		// delete the text from the command buffer and move remaining commands down
		// this is necessary because commands (exec) can insert data at the
		// beginning of the text buffer

		if( i == textLength )
		{
			textLength = 0;
		}
		else
		{
			i++;
			textLength -= i;
			memmove( text, text + i, textLength );
		}

		// execute the command line that we have already tokenized
		ExecuteTokenizedString( args );
	}
}

/*
============
idCmdSystemLocal::ArgCompletion_FolderExtension
============
*/
// SRS - Changed stripFolder type from bool to int for compatibility with va_start()
void idCmdSystemLocal::ArgCompletion_FolderExtension( const idCmdArgs& args, void( *callback )( const char* s ), const char* folder, int stripFolder, ... )
{
	if( callback == NULL || folder == NULL || fileSystem == NULL || !fileSystem->IsInitialized() )
	{
		return;
	}

	idStr joinedExts;
	bool hasExtArg = false;
	va_list argPtr;
	va_start( argPtr, stripFolder );
	for( const char* extension = va_arg( argPtr, const char* ); extension != NULL; extension = va_arg( argPtr, const char* ) )
	{
		if( hasExtArg )
		{
			joinedExts.Append( '|' );
		}
		joinedExts.Append( extension );
		hasExtArg = true;
	}
	va_end( argPtr );

	idStr parm = args.Argv( 1 );
	parm.BackSlashesToSlashes();
	idStr path;
	parm.ExtractFilePath( path );
	if( stripFolder || path.Length() == 0 )
	{
		if( stripFolder )
		{
			path.StripLeading( '/' );
		}
		path = folder + path;
	}
	path.StripTrailing( '/' );
	path.StripLeading( '/' );

	const uint32 fsGen = fileSystem->GetSearchPathGeneration();
	const int stripFlag = ( stripFolder != 0 ) ? 1 : 0;

	const bool cacheHit = folderCacheValid
		&& folderCacheFsGen == fsGen
		&& folderCacheStripFolder == stripFlag
		&& folderCacheHasExtArg == hasExtArg
		&& folderCacheFolder.Cmp( folder ) == 0
		&& folderCacheDirPath.Cmp( path ) == 0
		&& folderCacheJoinedExts.Cmp( joinedExts ) == 0;

	if( !cacheHit )
	{
		folderCacheEntries.Clear();

		const bool isMapsFolder = ( idStr::Icmp( folder, "maps/" ) == 0 || idStr::Icmp( folder, "maps" ) == 0 );
		const char* stripPrefix = ( stripFlag != 0 ) ? folder : "/";
		idStr name;

		// Call 1: subdirectories
		idFileList* names = fileSystem->ListFiles( path, "/", true, true );
		if( names != NULL )
		{
			for( int i = 0; i < names->GetNumFiles(); i++ )
			{
				name = names->GetFile( i );
				StripLeadingOnceIcmp( name, stripPrefix );
				StripLeadingOnceIcmp( name, "/" );
				name.StripTrailing( '/' );
				if( name.IsEmpty() )
				{
					continue;
				}
				name.Append( '/' );
				folderCacheEntries.Append( name );
			}
			fileSystem->FreeFileList( names );
		}

		// Call 2: all extensions pipe-joined in a single ListFiles call
		if( hasExtArg )
		{
			names = fileSystem->ListFiles( path, joinedExts.c_str(), true, true );
			if( names != NULL )
			{
				for( int i = 0; i < names->GetNumFiles(); i++ )
				{
					name = names->GetFile( i );
					StripLeadingOnceIcmp( name, stripPrefix );
					StripLeadingOnceIcmp( name, "/" );
					if( name.IsEmpty() )
					{
						continue;
					}
					if( isMapsFolder )
					{
						if( idStr::FindText( name, "autosave", false ) != -1 ||
							idStr::FindText( name, "_extra_ents", false ) != -1 ||
							idStr::FindText( name, "_relight", false ) != -1 )
						{
							continue;
						}
					}
					folderCacheEntries.Append( name );
				}
				fileSystem->FreeFileList( names );
			}
		}

		folderCacheFsGen = fsGen;
		folderCacheStripFolder = stripFlag;
		folderCacheHasExtArg = hasExtArg;
		folderCacheFolder = folder;
		folderCacheDirPath = path;
		folderCacheJoinedExts = joinedExts;
		folderCacheValid = true;
	}

	const char* cmdName = args.Argv( 0 );
	idStr full;
	for( int i = 0; i < folderCacheEntries.Num(); i++ )
	{
		full = cmdName;
		full.Append( ' ' );
		full.Append( folderCacheEntries[i] );
		callback( full.c_str() );
	}
}

/*
============
idCmdSystemLocal::ArgCompletion_DeclName
============
*/
void idCmdSystemLocal::ArgCompletion_DeclName( const idCmdArgs& args, void( *callback )( const char* s ), int type )
{
	int i, num;

	if( declManager == NULL || callback == NULL )
	{
		return;
	}
	num = declManager->GetNumDecls( ( declType_t )type );
	const char* cmdName = args.Argv( 0 );
	idStr full;
	for( i = 0; i < num; i++ )
	{
		const char* declName = declManager->GetDeclNameByIndex( ( declType_t )type, i );
		if( declName == NULL || declName[0] == '\0' )
		{
			continue;
		}
		full = cmdName;
		full.Append( ' ' );
		full.Append( declName );
		callback( full.c_str() );
	}
}

/*
============
idCmdSystemLocal::SetupReloadEngine
============
*/
void idCmdSystemLocal::SetupReloadEngine( const idCmdArgs& args )
{
	BufferCommandText( CMD_EXEC_APPEND, "reloadEngine\n" );
	postReload = args;
}

/*
============
idCmdSystemLocal::PostReloadEngine
============
*/
bool idCmdSystemLocal::PostReloadEngine()
{
	if( !postReload.Argc() )
	{
		return false;
	}
	BufferCommandArgs( CMD_EXEC_APPEND, postReload );
	postReload.Clear();
	return true;
}
