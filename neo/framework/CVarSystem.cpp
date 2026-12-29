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

#include <float.h>	//puncho - R1.2: FLT_MAX bounds checked float conversion

idCVar* idCVar::staticVars = NULL;

extern idCVar net_allowCheats;

/*
===============================================================================

	idInternalCVar

===============================================================================
*/

class idInternalCVar : public idCVar
{
	friend class idCVarSystemLocal;
public:
	idInternalCVar();
	idInternalCVar( const char* newName, const char* newValue, int newFlags );
	idInternalCVar( const idCVar* cvar );
	virtual					~idInternalCVar();

	const char** 			CopyValueStrings( const char** strings );
	void					Update( const idCVar* cvar );
	bool					UpdateValue( const char* newValue );	//puncho - R1.2: numeric refusal leaves the current value intact
	void					UpdateCheat();
	bool					CanModifyFromConsole( bool printReason, bool allowInit ) const;
	void					Set( const char* newValue, bool force, bool fromServer );
	void					Reset();

private:
	idStr					nameString;				// name
	idStr					resetString;			// resetting will change to this value
	idStr					valueString;			// value
	idStr					descriptionString;		// description

	virtual const char* 	InternalGetResetString() const;

	virtual void			InternalSetString( const char* newValue );
	virtual void			InternalServerSetString( const char* newValue );
	virtual void			InternalSetBool( const bool newValue );
	virtual void			InternalSetInteger( const int newValue );
	virtual void			InternalSetFloat( const float newValue );
};

/*
============
idInternalCVar::idInternalCVar
============
*/
idInternalCVar::idInternalCVar()
{
}

/*
============
idInternalCVar::idInternalCVar
============
*/
idInternalCVar::idInternalCVar( const char* newName, const char* newValue, int newFlags )
{
	nameString = newName;
	name = nameString.c_str();
	valueString = newValue;
	value = valueString.c_str();
	resetString = newValue;
	descriptionString = "";
	description = descriptionString.c_str();
	flags = ( newFlags & ~CVAR_STATIC ) | CVAR_MODIFIED;
	valueMin = 1;
	valueMax = -1;
	valueStrings = NULL;
	valueCompletion = 0;
	//puncho start - R1.2: refused defaults retain their text with initialized numeric caches
	integerValue = 0;
	floatValue = 0.0f;
	UpdateValue( newValue );
	//puncho end
	UpdateCheat();
	internalVar = this;
}

/*
============
idInternalCVar::idInternalCVar
============
*/
idInternalCVar::idInternalCVar( const idCVar* cvar )
{
	nameString = cvar->GetName();
	name = nameString.c_str();
	valueString = cvar->GetString();
	value = valueString.c_str();
	resetString = cvar->GetString();
	descriptionString = cvar->GetDescription();
	description = descriptionString.c_str();
	flags = cvar->GetFlags() | CVAR_MODIFIED;
	valueMin = cvar->GetMinValue();
	valueMax = cvar->GetMaxValue();
	valueStrings = CopyValueStrings( cvar->GetValueStrings() );
	valueCompletion = cvar->GetValueCompletion();
	//puncho start - R1.2: refused defaults retain their text with initialized numeric caches
	integerValue = 0;
	floatValue = 0.0f;
	UpdateValue( cvar->GetString() );
	//puncho end
	UpdateCheat();
	internalVar = this;
}

/*
============
idInternalCVar::~idInternalCVar
============
*/
idInternalCVar::~idInternalCVar()
{
	Mem_Free( valueStrings );
	valueStrings = NULL;
}


/*
============
idInternalCVar::CopyValueStrings
============
*/
const char** idInternalCVar::CopyValueStrings( const char** strings )
{
	int i, totalLength;
	const char** ptr;
	char* str;

	if( !strings )
	{
		return NULL;
	}

	totalLength = 0;
	for( i = 0; strings[i] != NULL; i++ )
	{
		totalLength += idStr::Length( strings[i] ) + 1;
	}

	ptr = ( const char** ) Mem_Alloc( ( i + 1 ) * sizeof( char* ) + totalLength, TAG_CVAR );
	str = ( char* )( ( ( byte* )ptr ) + ( i + 1 ) * sizeof( char* ) );

	for( i = 0; strings[i] != NULL; i++ )
	{
		ptr[i] = str;
		strcpy( str, strings[i] );
		str += idStr::Length( strings[i] ) + 1;
	}
	ptr[i] = NULL;

	return ptr;
}

/*
============
idInternalCVar::Update
============
*/
void idInternalCVar::Update( const idCVar* cvar )
{

	// if this is a statically declared variable
	if( cvar->GetFlags() & CVAR_STATIC )
	{

		if( flags & CVAR_STATIC )
		{

			// the code has more than one static declaration of the same variable, make sure they have the same properties
			if( resetString.Icmp( cvar->GetString() ) != 0 )
			{
				common->Warning( "CVar '%s' declared multiple times with different initial value", nameString.c_str() );
			}
			if( ( flags & ( CVAR_BOOL | CVAR_INTEGER | CVAR_FLOAT ) ) != ( cvar->GetFlags() & ( CVAR_BOOL | CVAR_INTEGER | CVAR_FLOAT ) ) )
			{
				common->Warning( "CVar '%s' declared multiple times with different type", nameString.c_str() );
			}
			if( valueMin != cvar->GetMinValue() || valueMax != cvar->GetMaxValue() )
			{
				common->Warning( "CVar '%s' declared multiple times with different minimum/maximum", nameString.c_str() );
			}

		}

		// the code is now specifying a variable that the user already set a value for, take the new value as the reset value
		resetString = cvar->GetString();
		descriptionString = cvar->GetDescription();
		description = descriptionString.c_str();
		valueMin = cvar->GetMinValue();
		valueMax = cvar->GetMaxValue();
		Mem_Free( valueStrings );
		valueStrings = CopyValueStrings( cvar->GetValueStrings() );
		valueCompletion = cvar->GetValueCompletion();
		UpdateValue( valueString );	//puncho - R1.2: re-convert existing text under the registered range with an alias-safe copy
		cvarSystem->SetModifiedFlags( cvar->GetFlags() );
	}

	flags |= cvar->GetFlags();

	UpdateCheat();

	// only allow one non-empty reset string without a warning
	if( resetString.Length() == 0 )
	{
		resetString = cvar->GetString();
	}
	else if( cvar->GetString()[0] && resetString.Cmp( cvar->GetString() ) != 0 )
	{
		common->Warning( "cvar \"%s\" given initial values: \"%s\" and \"%s\"\n", nameString.c_str(), resetString.c_str(), cvar->GetString() );
	}
}

//puncho start - R1.2: saturating numeric caches avoid overflow; publish text and caches only after conversion succeeds
/*
============
CVar_IntegerPrefix
============
*/
static int CVar_IntegerPrefix( const char* s )
{
	while( *s == ' ' || ( *s >= '\t' && *s <= '\r' ) )
	{
		s++;
	}
	const bool negative = ( *s == '-' );
	if( *s == '+' || *s == '-' )
	{
		s++;
	}
	const uint64 limit = ( uint64 )INT_MAX + ( negative ? 1 : 0 );
	uint64 n = 0;
	while( *s >= '0' && *s <= '9' )
	{
		const uint64 digit = *s - '0';
		n = ( n > ( limit - digit ) / 10 ) ? limit : n * 10 + digit;
		s++;
	}
	return negative ? ( int )( -( int64 )n ) : ( int )n;
}

/*
============
CVar_FloatToInteger
============
*/
static int CVar_FloatToInteger( float f )
{
	return ( double )f <= INT_MIN ? INT_MIN : ( ( double )f >= INT_MAX ? INT_MAX : ( int )f );
}

/*
============
idInternalCVar::UpdateValue
============
*/
bool idInternalCVar::UpdateValue( const char* newValue )
{
	idStr text = newValue;
	int integer;
	float floating;
	bool clamped = false;

	if( flags & CVAR_BOOL )
	{
		integer = ( CVar_IntegerPrefix( text ) != 0 );
		floating = integer;
		if( idStr::Icmp( text, "0" ) != 0 && idStr::Icmp( text, "1" ) != 0 )
		{
			text = idStr( ( bool )( integer != 0 ) );
		}
	}
	else if( flags & CVAR_INTEGER )
	{
		int64 wide = CVar_IntegerPrefix( text );
		if( valueMin < valueMax )
		{
			if( ( double )wide < valueMin )
			{
				wide = CVar_FloatToInteger( valueMin );	// a bound beyond int32 saturates before any cast
				clamped = true;
			}
			else if( ( double )wide > valueMax )
			{
				wide = CVar_FloatToInteger( valueMax );
				clamped = true;
			}
		}
		integer = ( int )wide;
		if( clamped || !idStr::IsNumeric( text ) || idStr::FindChar( text, '.' ) )
		{
			text = idStr( integer );
		}
		floating = ( float )integer;
	}
	else if( flags & CVAR_FLOAT )
	{
		double d = strtod( text, NULL );
		if( !std::isfinite( d ) )
		{
			common->Warning( "CVar '%s': non-finite or unrepresentable numeric value '%s'", nameString.c_str(), newValue );
			return false;
		}
		const bool bounded = valueMin < valueMax;
		if( bounded && ( !std::isfinite( valueMin ) || !std::isfinite( valueMax ) ) )
		{
			common->Warning( "CVar '%s': non-finite or unrepresentable numeric value '%s'", nameString.c_str(), newValue );
			return false;
		}
		if( d < -FLT_MAX || d > FLT_MAX )
		{
			if( !bounded )
			{
				common->Warning( "CVar '%s': non-finite or unrepresentable numeric value '%s'", nameString.c_str(), newValue );
				return false;
			}
			if( d < valueMin )
			{
				d = valueMin;
			}
			else if( d > valueMax )
			{
				d = valueMax;
			}
			clamped = true;
		}
		float f = ( float )d;
		if( bounded )
		{
			if( f < valueMin )
			{
				f = valueMin;
				clamped = true;
			}
			else if( f > valueMax )
			{
				f = valueMax;
				clamped = true;
			}
		}
		if( clamped || !idStr::IsNumeric( text ) )
		{
			text = idStr( f );
		}
		floating = f;
		integer = CVar_FloatToInteger( f );
	}
	else
	{
		if( valueStrings && valueStrings[0] )
		{
			integer = 0;
			for( int i = 0; valueStrings[i]; i++ )
			{
				if( text.Icmp( valueStrings[i] ) == 0 )
				{
					integer = i;
					break;
				}
			}
			text = valueStrings[integer];
			floating = ( float )integer;
		}
		else if( text.Length() < 32 )
		{
			double d = strtod( text, NULL );
			if( std::isfinite( d ) && d >= -FLT_MAX && d <= FLT_MAX )
			{
				floating = ( float )d;
				integer = CVar_FloatToInteger( floating );
			}
			else
			{
				floating = 0.0f;
				integer = 0;
			}
		}
		else
		{
			floating = 0.0f;
			integer = 0;
		}
	}

	valueString = text;
	value = valueString.c_str();
	integerValue = integer;
	floatValue = floating;
	return true;
}
//puncho end

/*
============
idInternalCVar::UpdateCheat
============
*/
void idInternalCVar::UpdateCheat()
{
	// all variables are considered cheats except for a few types
	if( flags & ( CVAR_NOCHEAT | CVAR_INIT | CVAR_ROM | CVAR_ARCHIVE | CVAR_SERVERINFO | CVAR_NETWORKSYNC ) )
	{
		flags &= ~CVAR_CHEAT;
	}
	else
	{
		flags |= CVAR_CHEAT;
	}
}

/*
============
idInternalCVar::CanModifyFromConsole
============
*/
bool idInternalCVar::CanModifyFromConsole( bool printReason, bool allowInit ) const
{
	if( common != NULL && common->IsMultiplayer() )
	{
#ifndef ID_TYPEINFO
		if( ( flags & CVAR_NETWORKSYNC ) && common->IsClient() )
		{
			if( printReason )
			{
				common->Printf( "%s is a synced over the network and cannot be changed on a multiplayer client.\n", nameString.c_str() );
			}
			return false;
		}
#endif
		if( ( flags & CVAR_CHEAT ) && !net_allowCheats.GetBool() )
		{
			if( printReason )
			{
				common->Printf( "%s cannot be changed in multiplayer.\n", nameString.c_str() );
			}
			return false;
		}
	}

	if( flags & CVAR_ROM )
	{
		if( printReason && common != NULL )
		{
			common->Printf( "%s is read only.\n", nameString.c_str() );
		}
		return false;
	}

	if( ( flags & CVAR_INIT ) && !allowInit )
	{
		if( printReason && common != NULL )
		{
			common->Printf( "%s is write protected and can only be set from the cmdline (or autoexec.cfg).\n", nameString.c_str() );
		}
		return false;
	}

	return true;
}

/*
============
idInternalCVar::Set
============
*/
void idInternalCVar::Set( const char* newValue, bool force, bool fromServer )
{
	if( common->IsMultiplayer() && !fromServer )
	{
#ifndef ID_TYPEINFO
		if( ( flags & CVAR_NETWORKSYNC ) && common->IsClient() )
		{
			common->Printf( "%s is a synced over the network and cannot be changed on a multiplayer client.\n", nameString.c_str() );
			return;
		}
#endif
		if( ( flags & CVAR_CHEAT ) && !net_allowCheats.GetBool() )
		{
			common->Printf( "%s cannot be changed in multiplayer.\n", nameString.c_str() );
			return;
		}
	}

	if( !newValue )
	{
		newValue = resetString.c_str();
	}

	if( !force )
	{
		if( flags & CVAR_ROM )
		{
			common->Printf( "%s is read only.\n", nameString.c_str() );
			return;
		}

		if( flags & CVAR_INIT )
		{
			common->Printf( "%s is write protected and can only be set from the cmdline (or autoexec.cfg).\n", nameString.c_str() );
			return;
		}
	}

	if( valueString.Icmp( newValue ) == 0 )
	{
		return;
	}

	//puncho start - R1.2: refused numeric values leave text, caches and modified flags unchanged
	if( !UpdateValue( newValue ) )
	{
		return;
	}
	//puncho end

	SetModified();
	cvarSystem->SetModifiedFlags( flags );
}

/*
============
idInternalCVar::Reset
============
*/
void idInternalCVar::Reset()
{
	UpdateValue( resetString );	//puncho - R1.2: a refused reset preserves the current value and caches
}

/*
============
idInternalCVar::InternalGetResetString
============
*/
const char* idInternalCVar::InternalGetResetString() const
{
	return resetString;
}

/*
============
idInternalCVar::InternalSetString
============
*/
void idInternalCVar::InternalSetString( const char* newValue )
{
	Set( newValue, true, false );
}

/*
===============
idInternalCVar::InternalServerSetString
===============
*/
void idInternalCVar::InternalServerSetString( const char* newValue )
{
	Set( newValue, true, true );
}

/*
============
idInternalCVar::InternalSetBool
============
*/
void idInternalCVar::InternalSetBool( const bool newValue )
{
	Set( idStr( newValue ), true, false );
}

/*
============
idInternalCVar::InternalSetInteger
============
*/
void idInternalCVar::InternalSetInteger( const int newValue )
{
	Set( idStr( newValue ), true, false );
}

/*
============
idInternalCVar::InternalSetFloat
============
*/
void idInternalCVar::InternalSetFloat( const float newValue )
{
	Set( idStr( newValue ), true, false );
}


/*
===============================================================================

	idCVarSystemLocal

===============================================================================
*/

class idCVarSystemLocal : public idCVarSystem
{
public:
	idCVarSystemLocal();

	virtual					~idCVarSystemLocal() {}

	virtual void			Init();
	virtual void			Shutdown();
	virtual bool			IsInitialized() const;

	virtual void			Register( idCVar* cvar );

	virtual idCVar* 		Find( const char* name );

	virtual void			SetCVarString( const char* name, const char* value, int flags = 0 );
	virtual void			SetCVarBool( const char* name, const bool value, int flags = 0 );
	virtual void			SetCVarInteger( const char* name, const int value, int flags = 0 );
	virtual void			SetCVarFloat( const char* name, const float value, int flags = 0 );

	virtual const char* 	GetCVarString( const char* name ) const;
	virtual bool			GetCVarBool( const char* name ) const;
	virtual int				GetCVarInteger( const char* name ) const;
	virtual float			GetCVarFloat( const char* name ) const;

	virtual bool			Command( const idCmdArgs& args );

	virtual void			CommandCompletion( void( *callback )( const char* s ) );
	virtual void			ArgCompletion( const char* cmdString, void( *callback )( const char* s ) );

	virtual void			SetModifiedFlags( int flags );
	virtual int				GetModifiedFlags() const;
	virtual void			ClearModifiedFlags( int flags );

	virtual void			ResetFlaggedVariables( int flags );
	virtual void			RemoveFlaggedAutoCompletion( int flags );
	virtual void			WriteFlaggedVariables( int flags, const char* setCmd, idFile* f ) const;

	virtual void			MoveCVarsToDict( int flags, idDict& dict, bool onlyModified ) const;
	virtual void			SetCVarsFromDict( const idDict& dict );

	virtual int				GetNumCVars() const;
	virtual const idCVar*	GetCVarBySortedIndex( int sortedIndex ) const;
	virtual bool			FindCVarInfo( const char* name, cvarInfo_t& out ) const;
	virtual bool			GetCVarInfoBySortedIndex( int sortedIndex, cvarInfo_t& out ) const;
	virtual bool			CompleteCVarValue( const char* name, const cmdCompletionContext_t& ctx, idCmdCompletionList& out );

	void					RegisterInternal( idCVar* cvar );
	idInternalCVar* 		FindInternal( const char* name ) const;
	void					SetInternal( const char* name, const char* value, int flags );

private:
	bool					initialized;
	idList<idInternalCVar*, TAG_CVAR>	cvars;
	idHashIndex				cvarHash;
	int						modifiedFlags;
	mutable idList<int, TAG_CVAR>		sortedCVarIndices;
	mutable bool			sortedDirty;

	void					EnsureSorted() const;

private:
	static void				Toggle_f( const idCmdArgs& args );
	static void				Set_f( const idCmdArgs& args );
	static void				Reset_f( const idCmdArgs& args );
	static void				ListByFlags( const idCmdArgs& args, cvarFlags_t flags );
	static void				List_f( const idCmdArgs& args );
	static void				Restart_f( const idCmdArgs& args );
	static void				CvarAdd_f( const idCmdArgs& args );
	static void				CVarSetOrToggle_Complete_f( const cmdCompletionContext_t& ctx, idCmdCompletionList& out );
	static void				CVarReset_Complete_f( const cmdCompletionContext_t& ctx, idCmdCompletionList& out );
	static void				CVarAdd_Complete_f( const cmdCompletionContext_t& ctx, idCmdCompletionList& out );
};

idCVarSystemLocal			localCVarSystem;
idCVarSystem* 				cvarSystem = &localCVarSystem;

class idSort_CVarIndex : public idSort_Quick< int, idSort_CVarIndex >
{
public:
	explicit idSort_CVarIndex( const idList<idInternalCVar*, TAG_CVAR>& list ) : cvars( list ) {}

	int Compare( const int& a, const int& b ) const
	{
		const char* nameA = cvars[a]->GetName();
		const char* nameB = cvars[b]->GetName();
		const int icmp = idStr::Icmp( nameA, nameB );
		if( icmp != 0 )
		{
			return icmp;
		}
		return idStr::Cmp( nameA, nameB );
	}

private:
	const idList<idInternalCVar*, TAG_CVAR>& cvars;
};

struct cvarLegacyCompletionState_t
{
	idCmdCompletionList*	out;
	const char*				cvarName;
	int						cvarNameLen;
};

static thread_local cvarLegacyCompletionState_t s_cvarLegacyCompletion = { NULL, NULL, 0 };

class idScopedCVarLegacyCompletion
{
public:
	idScopedCVarLegacyCompletion( idCmdCompletionList* outList, const char* name )
		: prev( s_cvarLegacyCompletion )
	{
		s_cvarLegacyCompletion.out = outList;
		s_cvarLegacyCompletion.cvarName = name;
		s_cvarLegacyCompletion.cvarNameLen = ( name != NULL ) ? idStr::Length( name ) : 0;
	}

	~idScopedCVarLegacyCompletion()
	{
		s_cvarLegacyCompletion = prev;
	}

	idScopedCVarLegacyCompletion( const idScopedCVarLegacyCompletion& ) = delete;
	idScopedCVarLegacyCompletion& operator=( const idScopedCVarLegacyCompletion& ) = delete;

private:
	cvarLegacyCompletionState_t	prev;
};

static void CVarLegacyCompletionCallback( const char* s )
{
	if( s == NULL || s_cvarLegacyCompletion.out == NULL )
	{
		return;
	}

	const char* candidate = s;
	const int nameLen = s_cvarLegacyCompletion.cvarNameLen;
	if( nameLen > 0 && s_cvarLegacyCompletion.cvarName != NULL )
	{
		if( idStr::Icmpn( candidate, s_cvarLegacyCompletion.cvarName, nameLen ) == 0 && candidate[nameLen] == ' ' )
		{
			candidate += nameLen + 1;
		}
	}

	if( candidate[0] == '\0' )
	{
		return;
	}

	const int candLen = idStr::Length( candidate );
	const uint8 flags = ( candLen > 0 && candidate[candLen - 1] == '/' )
		? ( uint8 )( CMD_CAND_DIRECTORY | CMD_CAND_NO_SPACE )
		: ( uint8 )CMD_CAND_NONE;

	s_cvarLegacyCompletion.out->AddCandidate( candidate, NULL, NULL, flags );
}

static const char* CVarValueBadge( bool isCurrent, bool isDefault )
{
	if( isCurrent && isDefault )
	{
		return "[current, default]";
	}
	if( isCurrent )
	{
		return "[current]";
	}
	if( isDefault )
	{
		return "[default]";
	}
	return NULL;
}

static void FillCVarInfo( const idInternalCVar* cvar, cvarInfo_t& out )
{
	out.name = cvar->GetName();
	out.value = cvar->GetString();
	out.resetValue = cvar->GetDefaultString();
	out.description = cvar->GetDescription();
	out.flags = cvar->GetFlags();
	out.valueMin = cvar->GetMinValue();
	out.valueMax = cvar->GetMaxValue();
	out.valueStrings = cvar->GetValueStrings();
	out.hasValueCompletion = ( cvar->GetValueCompletion() != NULL );
}

#define NUM_COLUMNS				77		// 78 - 1
#define NUM_NAME_CHARS			33
#define NUM_DESCRIPTION_CHARS	( NUM_COLUMNS - NUM_NAME_CHARS )
#define FORMAT_STRING			"%-32s "

const char* CreateColumn( const char* text, int columnWidth, const char* indent, idStr& string )
{
	int i, lastLine;

	string.Clear();
	if( text == NULL )
	{
		return string.c_str();
	}
	if( columnWidth < 1 )
	{
		columnWidth = 1;
	}

	for( lastLine = i = 0; text[i] != '\0'; i++ )
	{
		if( text[i] == '\n' )
		{
			while( lastLine < i )
			{
				string.Append( text[lastLine++] );
			}
			string.Append( indent );
			lastLine++;
		}
		else if( i - lastLine >= columnWidth )
		{
			while( i > lastLine && ( uint8 )text[i] > 0x20 && text[i] != '/' && text[i] != ',' && text[i] != '\\' )
			{
				i--;
			}
			if( i == lastLine )
			{
				i = lastLine + columnWidth;
				// Avoid splitting a multi-byte UTF-8 sequence mid-codepoint while guaranteeing forward progress
				while( i > lastLine + 1 && ( ( uint8 )text[i] & 0xC0 ) == 0x80 )
				{
					i--;
				}
				while( lastLine < i )
				{
					string.Append( text[lastLine++] );
				}
				string.Append( indent );
				i--;
			}
			else
			{
				const bool consumeBreak = ( ( uint8 )text[i] <= 0x20 );
				const int endPos = consumeBreak ? i : ( ( i < lastLine + columnWidth ) ? ( i + 1 ) : i );
				while( lastLine < endPos )
				{
					string.Append( text[lastLine++] );
				}
				string.Append( indent );
				if( consumeBreak )
				{
					lastLine++;
				}
				else
				{
					i = lastLine - 1;
				}
			}
		}
	}
	while( lastLine < i )
	{
		string.Append( text[lastLine++] );
	}
	return string.c_str();
}

/*
============
idCVarSystemLocal::EnsureSorted
============
*/
void idCVarSystemLocal::EnsureSorted() const
{
	if( !sortedDirty && sortedCVarIndices.Num() == cvars.Num() )
	{
		return;
	}

	const int count = cvars.Num();
	sortedCVarIndices.SetNum( count );
	for( int i = 0; i < count; i++ )
	{
		sortedCVarIndices[i] = i;
	}
	if( count > 1 )
	{
		sortedCVarIndices.SortWithTemplate( idSort_CVarIndex( cvars ) );
	}
	sortedDirty = false;
}

/*
============
idCVarSystemLocal::FindInternal
============
*/
idInternalCVar* idCVarSystemLocal::FindInternal( const char* name ) const
{
	if( name == NULL || name[0] == '\0' )
	{
		return NULL;
	}

	int hash = cvarHash.GenerateKey( name, false );
	for( int i = cvarHash.First( hash ); i != -1; i = cvarHash.Next( i ) )
	{
		if( cvars[i]->nameString.Icmp( name ) == 0 )
		{
			return cvars[i];
		}
	}
	return NULL;
}

/*
============
idCVarSystemLocal::SetInternal
============
*/
void idCVarSystemLocal::SetInternal( const char* name, const char* value, int flags )
{
	if( name == NULL || name[0] == '\0' )
	{
		return;
	}
	if( value == NULL )
	{
		value = "";
	}

	int hash;
	idInternalCVar* internal;

	internal = FindInternal( name );

	if( internal )
	{
		internal->InternalSetString( value );
		internal->flags |= flags & ~CVAR_STATIC;
		internal->UpdateCheat();
	}
	else
	{
		internal = new( TAG_SYSTEM ) idInternalCVar( name, value, flags );
		hash = cvarHash.GenerateKey( internal->nameString.c_str(), false );
		cvarHash.Add( hash, cvars.Append( internal ) );
		sortedDirty = true;
	}
}

/*
============
idCVarSystemLocal::idCVarSystemLocal
============
*/
idCVarSystemLocal::idCVarSystemLocal()
{
	initialized = false;
	modifiedFlags = 0;
	sortedDirty = true;
}

/*
============
idCVarSystemLocal::Init
============
*/
void idCVarSystemLocal::Init()
{

	modifiedFlags = 0;

	cmdSystem->AddCommandEx( "toggle", Toggle_f, CMD_FL_SYSTEM, "toggles a cvar", CVarSetOrToggle_Complete_f );
	cmdSystem->AddCommandEx( "set", Set_f, CMD_FL_SYSTEM, "sets a cvar", CVarSetOrToggle_Complete_f );
	cmdSystem->AddCommandEx( "seta", Set_f, CMD_FL_SYSTEM, "sets a cvar", CVarSetOrToggle_Complete_f );
	cmdSystem->AddCommandEx( "sets", Set_f, CMD_FL_SYSTEM, "sets a cvar", CVarSetOrToggle_Complete_f );
	cmdSystem->AddCommandEx( "sett", Set_f, CMD_FL_SYSTEM, "sets a cvar", CVarSetOrToggle_Complete_f );
	cmdSystem->AddCommandEx( "setu", Set_f, CMD_FL_SYSTEM, "sets a cvar", CVarSetOrToggle_Complete_f );
	cmdSystem->AddCommandEx( "reset", Reset_f, CMD_FL_SYSTEM, "resets a cvar", CVarReset_Complete_f );
	cmdSystem->AddCommand( "listCvars", List_f, CMD_FL_SYSTEM, "lists cvars" );
	cmdSystem->AddCommand( "cvar_restart", Restart_f, CMD_FL_SYSTEM, "restart the cvar system" );
	cmdSystem->AddCommandEx( "cvarAdd", CvarAdd_f, CMD_FL_SYSTEM, "adds a value to a numeric cvar", CVarAdd_Complete_f );

	initialized = true;
}

/*
============
idCVarSystemLocal::Shutdown
============
*/
void idCVarSystemLocal::Shutdown()
{
	cvars.DeleteContents( true );
	cvarHash.Free();
	sortedCVarIndices.Clear();
	sortedDirty = true;
	initialized = false;
}

/*
============
idCVarSystemLocal::IsInitialized
============
*/
bool idCVarSystemLocal::IsInitialized() const
{
	return initialized;
}

/*
============
idCVarSystemLocal::Register
============
*/
void idCVarSystemLocal::Register( idCVar* cvar )
{
	int hash;
	idInternalCVar* internal;

	cvar->SetInternalVar( cvar );

	internal = FindInternal( cvar->GetName() );

	if( internal )
	{
		internal->Update( cvar );
	}
	else
	{
		internal = new( TAG_SYSTEM ) idInternalCVar( cvar );
		hash = cvarHash.GenerateKey( internal->nameString.c_str(), false );
		cvarHash.Add( hash, cvars.Append( internal ) );
		sortedDirty = true;
	}

	cvar->SetInternalVar( internal );
}

/*
============
idCVarSystemLocal::Find
============
*/
idCVar* idCVarSystemLocal::Find( const char* name )
{
	return FindInternal( name );
}

/*
============
idCVarSystemLocal::SetCVarString
============
*/
void idCVarSystemLocal::SetCVarString( const char* name, const char* value, int flags )
{
	SetInternal( name, value, flags );
}

/*
============
idCVarSystemLocal::SetCVarBool
============
*/
void idCVarSystemLocal::SetCVarBool( const char* name, const bool value, int flags )
{
	SetInternal( name, idStr( value ), flags );
}

/*
============
idCVarSystemLocal::SetCVarInteger
============
*/
void idCVarSystemLocal::SetCVarInteger( const char* name, const int value, int flags )
{
	SetInternal( name, idStr( value ), flags );
}

/*
============
idCVarSystemLocal::SetCVarFloat
============
*/
void idCVarSystemLocal::SetCVarFloat( const char* name, const float value, int flags )
{
	SetInternal( name, idStr( value ), flags );
}

/*
============
idCVarSystemLocal::GetCVarString
============
*/
const char* idCVarSystemLocal::GetCVarString( const char* name ) const
{
	idInternalCVar* internal = FindInternal( name );
	if( internal )
	{
		return internal->GetString();
	}
	return "";
}

/*
============
idCVarSystemLocal::GetCVarBool
============
*/
bool idCVarSystemLocal::GetCVarBool( const char* name ) const
{
	idInternalCVar* internal = FindInternal( name );
	if( internal )
	{
		return internal->GetBool();
	}
	return false;
}

/*
============
idCVarSystemLocal::GetCVarInteger
============
*/
int idCVarSystemLocal::GetCVarInteger( const char* name ) const
{
	idInternalCVar* internal = FindInternal( name );
	if( internal )
	{
		return internal->GetInteger();
	}
	return 0;
}

/*
============
idCVarSystemLocal::GetCVarFloat
============
*/
float idCVarSystemLocal::GetCVarFloat( const char* name ) const
{
	idInternalCVar* internal = FindInternal( name );
	if( internal )
	{
		return internal->GetFloat();
	}
	return 0.0f;
}

/*
============
idCVarSystemLocal::Command
============
*/
bool idCVarSystemLocal::Command( const idCmdArgs& args )
{
	idInternalCVar* internal;

	internal = FindInternal( args.Argv( 0 ) );

	if( internal == NULL )
	{
		return false;
	}

	if( args.Argc() == 1 )
	{
		// print the variable
		common->Printf( "\"%s\" is:\"%s\"" S_COLOR_WHITE " default:\"%s\"\n",
						internal->nameString.c_str(), internal->valueString.c_str(), internal->resetString.c_str() );
		if( idStr::Length( internal->GetDescription() ) > 0 )
		{
			common->Printf( S_COLOR_WHITE "%s\n", internal->GetDescription() );
		}
	}
	else
	{
		// set the value
		internal->Set( args.Args(), false, false );
	}
	return true;
}

/*
============
idCVarSystemLocal::CommandCompletion
============
*/
void idCVarSystemLocal::CommandCompletion( void( *callback )( const char* s ) )
{
	if( callback == NULL )
	{
		return;
	}
	EnsureSorted();
	for( int i = 0; i < sortedCVarIndices.Num(); i++ )
	{
		callback( cvars[ sortedCVarIndices[i] ]->GetName() );
	}
}

/*
============
idCVarSystemLocal::ArgCompletion
============
*/
void idCVarSystemLocal::ArgCompletion( const char* cmdString, void( *callback )( const char* s ) )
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

	idInternalCVar* cvar = FindInternal( args.Argv( 0 ) );
	if( cvar != NULL && cvar->valueCompletion != NULL )
	{
		cvar->valueCompletion( args, callback );
	}
}

/*
============
idCVarSystemLocal::SetModifiedFlags
============
*/
void idCVarSystemLocal::SetModifiedFlags( int flags )
{
	modifiedFlags |= flags;
}

/*
============
idCVarSystemLocal::GetModifiedFlags
============
*/
int idCVarSystemLocal::GetModifiedFlags() const
{
	return modifiedFlags;
}

/*
============
idCVarSystemLocal::ClearModifiedFlags
============
*/
void idCVarSystemLocal::ClearModifiedFlags( int flags )
{
	modifiedFlags &= ~flags;
}

/*
============
idCVarSystemLocal::ResetFlaggedVariables
============
*/
void idCVarSystemLocal::ResetFlaggedVariables( int flags )
{
	for( int i = 0; i < cvars.Num(); i++ )
	{
		idInternalCVar* cvar = cvars[i];
		if( cvar->GetFlags() & flags )
		{
			cvar->Set( NULL, true, true );
		}
	}
}

/*
============
idCVarSystemLocal::RemoveFlaggedAutoCompletion
============
*/
void idCVarSystemLocal::RemoveFlaggedAutoCompletion( int flags )
{
	for( int i = 0; i < cvars.Num(); i++ )
	{
		idInternalCVar* cvar = cvars[i];
		if( cvar->GetFlags() & flags )
		{
			cvar->valueCompletion = NULL;
		}
	}
}

/*
============
idCVarSystemLocal::WriteFlaggedVariables

Appends lines containing "set variable value" for all variables
with the "flags" flag set to true.
============
*/
void idCVarSystemLocal::WriteFlaggedVariables( int flags, const char* setCmd, idFile* f ) const
{
	for( int i = 0; i < cvars.Num(); i++ )
	{
		idInternalCVar* cvar = cvars[i];
		if( cvar->GetFlags() & flags )
		{
			f->Printf( "%s %s \"%s\"\n", setCmd, cvar->GetName(), cvar->GetString() );
		}
	}
}

/*
============
idCVarSystemLocal::MoveCVarsToDict
============
*/
void idCVarSystemLocal::MoveCVarsToDict( int flags, idDict& dict, bool onlyModified ) const
{
	dict.Clear();
	for( int i = 0; i < cvars.Num(); i++ )
	{
		idCVar* cvar = cvars[i];
		if( cvar->GetFlags() & flags )
		{
			if( onlyModified && idStr::Icmp( cvar->GetString(), cvar->GetDefaultString() ) == 0 )
			{
				continue;
			}
			dict.Set( cvar->GetName(), cvar->GetString() );
		}
	}
}

/*
============
idCVarSystemLocal::SetCVarsFromDict
============
*/
void idCVarSystemLocal::SetCVarsFromDict( const idDict& dict )
{
	idInternalCVar* internal;

	for( int i = 0; i < dict.GetNumKeyVals(); i++ )
	{
		const idKeyValue* kv = dict.GetKeyVal( i );
		internal = FindInternal( kv->GetKey() );
		if( internal )
		{
			internal->InternalServerSetString( kv->GetValue() );
		}
	}
}

/*
============
idCVarSystemLocal::GetNumCVars
============
*/
int idCVarSystemLocal::GetNumCVars() const
{
	return cvars.Num();
}

/*
============
idCVarSystemLocal::GetCVarBySortedIndex
============
*/
const idCVar* idCVarSystemLocal::GetCVarBySortedIndex( int sortedIndex ) const
{
	EnsureSorted();
	if( sortedIndex < 0 || sortedIndex >= sortedCVarIndices.Num() )
	{
		return NULL;
	}
	return cvars[ sortedCVarIndices[sortedIndex] ];
}

/*
============
idCVarSystemLocal::FindCVarInfo
============
*/
bool idCVarSystemLocal::FindCVarInfo( const char* name, cvarInfo_t& out ) const
{
	const idInternalCVar* cvar = FindInternal( name );
	if( cvar == NULL )
	{
		memset( &out, 0, sizeof( out ) );
		return false;
	}
	FillCVarInfo( cvar, out );
	return true;
}

/*
============
idCVarSystemLocal::GetCVarInfoBySortedIndex
============
*/
bool idCVarSystemLocal::GetCVarInfoBySortedIndex( int sortedIndex, cvarInfo_t& out ) const
{
	EnsureSorted();
	if( sortedIndex < 0 || sortedIndex >= sortedCVarIndices.Num() )
	{
		memset( &out, 0, sizeof( out ) );
		return false;
	}
	FillCVarInfo( cvars[ sortedCVarIndices[sortedIndex] ], out );
	return true;
}

/*
============
idCVarSystemLocal::CompleteCVarValue
============
*/
bool idCVarSystemLocal::CompleteCVarValue( const char* name, const cmdCompletionContext_t& ctx, idCmdCompletionList& out )
{
	idInternalCVar* cvar = FindInternal( name );
	if( cvar == NULL )
	{
		return false;
	}

	if( ( cvar->flags & ( CVAR_ROM | CVAR_INIT ) ) != 0 )
	{
		return true;
	}

	if( cvar->valueCompletion != NULL && cvar->valueCompletion != idCmdSystem::ArgCompletion_Boolean )
	{
		idCmdArgs adaptedArgs;
		const char* argv[2] = { cvar->GetName(), ( ctx.prefix != NULL ) ? ctx.prefix : "" };
		adaptedArgs.SetArgs( 2, argv );
		{
			idScopedCVarLegacyCompletion guard( &out, cvar->GetName() );
			cvar->valueCompletion( adaptedArgs, CVarLegacyCompletionCallback );
		}
		return true;
	}

	if( cvar->valueStrings != NULL && cvar->valueStrings[0] != NULL )
	{
		const char* currentVal = cvar->GetString();
		const char* defaultVal = cvar->resetString.c_str();
		for( int i = 0; cvar->valueStrings[i] != NULL; i++ )
		{
			const char* option = cvar->valueStrings[i];
			const bool isCurrent = ( idStr::Icmp( option, currentVal ) == 0 );
			const bool isDefault = ( idStr::Icmp( option, defaultVal ) == 0 );
			out.AddCandidate( option, CVarValueBadge( isCurrent, isDefault ) );
		}
		return true;
	}

	if( ( cvar->flags & CVAR_BOOL ) != 0 )
	{
		const bool currentBool = cvar->GetBool();
		const bool defaultBool = ( CVar_IntegerPrefix( cvar->resetString.c_str() ) != 0 );
		out.AddCandidate( "0", CVarValueBadge( !currentBool, !defaultBool ), "off" );
		out.AddCandidate( "1", CVarValueBadge( currentBool, defaultBool ), "on" );
		return true;
	}

	if( ( cvar->flags & CVAR_INTEGER ) != 0
		&& std::isfinite( cvar->valueMin )
		&& std::isfinite( cvar->valueMax )
		&& cvar->valueMax > cvar->valueMin
		&& ( ( double )cvar->valueMax - ( double )cvar->valueMin ) <= 16.0 )
	{
		const int minVal = CVar_FloatToInteger( cvar->valueMin );
		const int maxVal = CVar_FloatToInteger( cvar->valueMax );
		if( maxVal > minVal && ( ( int64 )maxVal - ( int64 )minVal ) <= 16 )
		{
			const int currentVal = cvar->GetInteger();
			const bool hasDefault = ( cvar->resetString.Length() > 0 );
			int defaultVal = 0;
			if( hasDefault )
			{
				int64 wideDefault = CVar_IntegerPrefix( cvar->resetString.c_str() );
				if( minVal < maxVal )
				{
					if( ( double )wideDefault < cvar->valueMin )
					{
						wideDefault = minVal;
					}
					else if( ( double )wideDefault > cvar->valueMax )
					{
						wideDefault = maxVal;
					}
				}
				defaultVal = ( int )wideDefault;
			}
			char numBuf[32];
			for( int64 v = minVal; v <= ( int64 )maxVal; v++ )
			{
				const int iv = ( int )v;
				idStr::snPrintf( numBuf, sizeof( numBuf ), "%d", iv );
				out.AddCandidate( numBuf, CVarValueBadge( iv == currentVal, hasDefault && iv == defaultVal ) );
			}
			return true;
		}
	}

	const char* currentVal = cvar->GetString();
	const char* defaultVal = cvar->resetString.c_str();
	const bool hasCurrent = ( currentVal != NULL && currentVal[0] != '\0' );
	const bool hasDefault = ( cvar->resetString.Length() > 0 );
	const bool sameAsDefault = ( hasCurrent && hasDefault && idStr::Icmp( currentVal, defaultVal ) == 0 );

	if( hasCurrent )
	{
		out.AddCandidate( currentVal, sameAsDefault ? "[current, default]" : "[current]" );
	}
	if( hasDefault && !sameAsDefault )
	{
		out.AddCandidate( defaultVal, "[default]" );
	}
	return true;
}

/*
============
idCVarSystemLocal::CVarSetOrToggle_Complete_f
============
*/
void idCVarSystemLocal::CVarSetOrToggle_Complete_f( const cmdCompletionContext_t& ctx, idCmdCompletionList& out )
{
	if( ctx.argIndex == 1 )
	{
		const int numCVars = localCVarSystem.GetNumCVars();
		idStr badge;
		cvarInfo_t info;
		for( int i = 0; i < numCVars; i++ )
		{
			if( !localCVarSystem.GetCVarInfoBySortedIndex( i, info ) || info.name == NULL || info.name[0] == '\0' )
			{
				continue;
			}
			if( ( info.flags & ( CVAR_ROM | CVAR_INIT ) ) != 0 )
			{
				continue;
			}
			badge = "= ";
			badge.Append( ( info.value != NULL ) ? info.value : "" );
			out.AddCandidate( info.name, badge.c_str(), info.description );
		}
		return;
	}

	const bool isToggle = ( idStr::Icmp( ctx.args.Argv( 0 ), "toggle" ) == 0 );
	if( ctx.argIndex == 2 || ( isToggle && ctx.argIndex >= 2 ) )
	{
		if( ctx.args.Argc() >= 2 && ctx.args.Argv( 1 )[0] != '\0' )
		{
			localCVarSystem.CompleteCVarValue( ctx.args.Argv( 1 ), ctx, out );
		}
	}
}

/*
============
idCVarSystemLocal::CVarReset_Complete_f
============
*/
void idCVarSystemLocal::CVarReset_Complete_f( const cmdCompletionContext_t& ctx, idCmdCompletionList& out )
{
	if( ctx.argIndex != 1 )
	{
		return;
	}

	const int numCVars = localCVarSystem.GetNumCVars();
	idStr badge;
	cvarInfo_t info;
	for( int i = 0; i < numCVars; i++ )
	{
		if( !localCVarSystem.GetCVarInfoBySortedIndex( i, info ) || info.name == NULL || info.name[0] == '\0' )
		{
			continue;
		}
		if( ( info.flags & ( CVAR_ROM | CVAR_INIT ) ) != 0 )
		{
			continue;
		}
		const char* val = ( info.value != NULL ) ? info.value : "";
		const char* resetVal = ( info.resetValue != NULL ) ? info.resetValue : "";
		const bool modified = ( idStr::Icmp( val, resetVal ) != 0 );
		if( modified )
		{
			out.AddCandidate( info.name, "[modified]", info.description );
		}
		else
		{
			badge = "= ";
			badge.Append( val );
			out.AddCandidate( info.name, badge.c_str(), info.description );
		}
	}
}

/*
============
idCVarSystemLocal::CVarAdd_Complete_f
============
*/
void idCVarSystemLocal::CVarAdd_Complete_f( const cmdCompletionContext_t& ctx, idCmdCompletionList& out )
{
	if( ctx.argIndex != 1 )
	{
		return;
	}

	const int numCVars = localCVarSystem.GetNumCVars();
	idStr badge;
	cvarInfo_t info;
	for( int i = 0; i < numCVars; i++ )
	{
		if( !localCVarSystem.GetCVarInfoBySortedIndex( i, info ) || info.name == NULL || info.name[0] == '\0' )
		{
			continue;
		}
		if( ( info.flags & ( CVAR_ROM | CVAR_INIT ) ) != 0 )
		{
			continue;
		}
		if( ( info.flags & ( CVAR_INTEGER | CVAR_FLOAT | CVAR_BOOL ) ) == 0 )
		{
			continue;
		}
		badge = "= ";
		badge.Append( ( info.value != NULL ) ? info.value : "" );
		out.AddCandidate( info.name, badge.c_str(), info.description );
	}
}

/*
============
idCVarSystemLocal::Toggle_f
============
*/
void idCVarSystemLocal::Toggle_f( const idCmdArgs& args )
{
	int argc, i;
	const char* text;

	argc = args.Argc();
	if( argc < 2 )
	{
		common->Printf( "usage:\n"
						"   toggle <variable>  - toggles between 0 and 1\n"
						"   toggle <variable> <value> - toggles between 0 and <value>\n"
						"   toggle <variable> [string 1] [string 2]...[string n] - cycles through all strings\n" );
		return;
	}

	idInternalCVar* cvar = localCVarSystem.FindInternal( args.Argv( 1 ) );

	if( cvar == NULL )
	{
		common->Warning( "Toggle_f: cvar \"%s\" not found", args.Argv( 1 ) );
		return;
	}

	if( !cvar->CanModifyFromConsole( true, false ) )
	{
		return;
	}

	if( argc > 3 )
	{
		// cycle through multiple values
		text = cvar->GetString();
		for( i = 2; i < argc; i++ )
		{
			if( !idStr::Icmp( text, args.Argv( i ) ) )
			{
				// point to next value
				i++;
				break;
			}
		}
		if( i >= argc )
		{
			i = 2;
		}

		cvar->Set( args.Argv( i ), false, false );
		common->Printf( "set %s = %s\n", cvar->GetName(), cvar->GetString() );
	}
	else
	{
		// toggle between 0 and <value> (default 1)
		double current = cvar->GetFloat();
		double set = 1.0;
		if( argc == 3 )
		{
			set = strtod( args.Argv( 2 ), NULL );
			if( !std::isfinite( set ) || set < -FLT_MAX || set > FLT_MAX )
			{
				common->Warning( "Toggle_f: non-finite or out-of-range value \"%s\" for cvar \"%s\"", args.Argv( 2 ), cvar->GetName() );
				return;
			}
		}
		if( current == 0.0 )
		{
			current = set;
		}
		else
		{
			current = 0.0;
		}
		cvar->Set( idStr( ( float )current ), false, false );
		common->Printf( "set %s = %s\n", cvar->GetName(), cvar->GetString() );
	}
}

/*
============
idCVarSystemLocal::Set_f
============
*/
void idCVarSystemLocal::Set_f( const idCmdArgs& args )
{
	if( args.Argc() < 3 || args.Argv( 1 )[0] == '\0' )
	{
		common->Printf( "usage: %s <variable> <value>\n", args.Argv( 0 ) );
		return;
	}

	const char* name = args.Argv( 1 );
	const char* str = args.Args( 2, args.Argc() - 1 );

	int extraFlags = 0;
	if( idStr::Icmp( args.Argv( 0 ), "seta" ) == 0 )
	{
		extraFlags = CVAR_ARCHIVE;
	}
	else if( idStr::Icmp( args.Argv( 0 ), "sets" ) == 0 )
	{
		extraFlags = CVAR_SERVERINFO;
	}

	idInternalCVar* cvar = localCVarSystem.FindInternal( name );
	if( cvar != NULL )
	{
		const bool allowInit = ( common != NULL && !common->IsInitialized() );
		if( !cvar->CanModifyFromConsole( true, allowInit ) )
		{
			return;
		}

		cvar->Set( str, allowInit && ( ( cvar->flags & CVAR_INIT ) != 0 ), false );

		if( extraFlags != 0 )
		{
			// Never promote declaration flags on existing static, ROM, or init CVars
			// (UpdateCheat() would strip CVAR_CHEAT and CVAR_ARCHIVE would pollute config files).
			if( ( cvar->flags & ( CVAR_STATIC | CVAR_ROM | CVAR_INIT ) ) == 0 )
			{
				cvar->flags |= extraFlags;
				cvar->UpdateCheat();
				localCVarSystem.SetModifiedFlags( extraFlags );
			}
			else if( ( cvar->flags & extraFlags ) != 0 )
			{
				localCVarSystem.SetModifiedFlags( cvar->flags & extraFlags );
			}
		}
	}
	else
	{
		localCVarSystem.SetInternal( name, str, extraFlags );
		if( extraFlags != 0 )
		{
			localCVarSystem.SetModifiedFlags( extraFlags );
		}
	}
}

/*
============
idCVarSystemLocal::Reset_f
============
*/
void idCVarSystemLocal::Reset_f( const idCmdArgs& args )
{
	idInternalCVar* cvar;

	if( args.Argc() != 2 )
	{
		common->Printf( "usage: reset <variable>\n" );
		return;
	}
	cvar = localCVarSystem.FindInternal( args.Argv( 1 ) );
	if( !cvar )
	{
		return;
	}
	if( !cvar->CanModifyFromConsole( true, false ) )
	{
		return;
	}

	cvar->Set( NULL, false, false );
}

/*
============
idCVarSystemLocal::CvarAdd_f
============
*/
void idCVarSystemLocal::CvarAdd_f( const idCmdArgs& args )
{
	if( args.Argc() != 3 )
	{
		common->Printf( "usage: cvarAdd <variable> <value>\n" );
		return;
	}

	idInternalCVar* cvar = localCVarSystem.FindInternal( args.Argv( 1 ) );
	if( !cvar )
	{
		return;
	}

	if( !cvar->CanModifyFromConsole( true, false ) )
	{
		return;
	}

	const double delta = strtod( args.Argv( 2 ), NULL );
	if( !std::isfinite( delta ) )
	{
		common->Warning( "CvarAdd_f: non-finite value \"%s\" for cvar \"%s\"", args.Argv( 2 ), cvar->GetName() );
		return;
	}

	const double sum = ( double )cvar->GetFloat() + delta;
	if( !std::isfinite( sum ) || sum < -FLT_MAX || sum > FLT_MAX )
	{
		common->Warning( "CvarAdd_f: non-finite or out-of-range result for cvar \"%s\"", cvar->GetName() );
		return;
	}

	cvar->Set( idStr( ( float )sum ), false, false );
	common->Printf( "%s = %s\n", cvar->GetName(), cvar->GetString() );
}

void idCVarSystemLocal::ListByFlags( const idCmdArgs& args, cvarFlags_t flags )
{
	int i, argNum;
	idStr match, indent, string;
	const idInternalCVar* cvar;
	idList<const idInternalCVar*, TAG_CVAR>cvarList;

	enum
	{
		SHOW_VALUE,
		SHOW_DESCRIPTION,
		SHOW_TYPE,
		SHOW_FLAGS
	} show;

	argNum = 1;
	show = SHOW_VALUE;

	if( idStr::Icmp( args.Argv( argNum ), "-" ) == 0 || idStr::Icmp( args.Argv( argNum ), "/" ) == 0 )
	{
		if( idStr::Icmp( args.Argv( argNum + 1 ), "help" ) == 0 || idStr::Icmp( args.Argv( argNum + 1 ), "?" ) == 0 )
		{
			argNum = 3;
			show = SHOW_DESCRIPTION;
		}
		else if( idStr::Icmp( args.Argv( argNum + 1 ), "type" ) == 0 || idStr::Icmp( args.Argv( argNum + 1 ), "range" ) == 0 )
		{
			argNum = 3;
			show = SHOW_TYPE;
		}
		else if( idStr::Icmp( args.Argv( argNum + 1 ), "flags" ) == 0 )
		{
			argNum = 3;
			show = SHOW_FLAGS;
		}
	}

	bool onlyNew = false; // RB: added to only show new cvars
	for( int j = 1; j < args.Argc(); j++ )
	{
		idStr option = args.Argv( j );
		if( option.Icmp( "new" ) == 0 )
		{
			onlyNew = true;
			argNum = j + 1;
		}
	}

	if( args.Argc() > argNum )
	{
		match = args.Args( argNum, -1 );
		match.Replace( " ", "" );
	}
	else
	{
		match = "";
	}

	localCVarSystem.EnsureSorted();
	for( i = 0; i < localCVarSystem.sortedCVarIndices.Num(); i++ )
	{
		cvar = localCVarSystem.cvars[ localCVarSystem.sortedCVarIndices[i] ];

		if( flags != CVAR_ALL && !( cvar->GetFlags() & flags ) )
		{
			continue;
		}

		if( onlyNew && !( cvar->GetFlags() & CVAR_NEW ) )
		{
			continue;
		}

		if( match.Length() && !cvar->nameString.Filter( match, false ) )
		{
			continue;
		}

		cvarList.Append( cvar );
	}

	switch( show )
	{
		case SHOW_VALUE:
		{
			for( i = 0; i < cvarList.Num(); i++ )
			{
				cvar = cvarList[i];
				common->Printf( FORMAT_STRING S_COLOR_WHITE "\"%s\"\n", cvar->nameString.c_str(), cvar->valueString.c_str() );
			}
			break;
		}
		case SHOW_DESCRIPTION:
		{
			indent.Fill( ' ', NUM_NAME_CHARS );
			indent.Insert( "\n", 0 );

			for( i = 0; i < cvarList.Num(); i++ )
			{
				cvar = cvarList[i];
				common->Printf( FORMAT_STRING S_COLOR_WHITE "%s\n", cvar->nameString.c_str(), CreateColumn( cvar->GetDescription(), NUM_DESCRIPTION_CHARS, indent, string ) );
			}
			break;
		}
		case SHOW_TYPE:
		{
			for( i = 0; i < cvarList.Num(); i++ )
			{
				cvar = cvarList[i];
				if( cvar->GetFlags() & CVAR_BOOL )
				{
					common->Printf( FORMAT_STRING S_COLOR_CYAN "bool\n", cvar->GetName() );
				}
				else if( cvar->GetFlags() & CVAR_INTEGER )
				{
					if( cvar->GetMinValue() < cvar->GetMaxValue() )
					{
						common->Printf( FORMAT_STRING S_COLOR_GREEN "int " S_COLOR_WHITE "[%d, %d]\n", cvar->GetName(), ( int ) cvar->GetMinValue(), ( int ) cvar->GetMaxValue() );
					}
					else
					{
						common->Printf( FORMAT_STRING S_COLOR_GREEN "int\n", cvar->GetName() );
					}
				}
				else if( cvar->GetFlags() & CVAR_FLOAT )
				{
					if( cvar->GetMinValue() < cvar->GetMaxValue() )
					{
						common->Printf( FORMAT_STRING S_COLOR_RED "float " S_COLOR_WHITE "[%s, %s]\n", cvar->GetName(), idStr( cvar->GetMinValue() ).c_str(), idStr( cvar->GetMaxValue() ).c_str() );
					}
					else
					{
						common->Printf( FORMAT_STRING S_COLOR_RED "float\n", cvar->GetName() );
					}
				}
				else if( cvar->GetValueStrings() )
				{
					common->Printf( FORMAT_STRING S_COLOR_WHITE "string " S_COLOR_WHITE "[", cvar->GetName() );
					for( int j = 0; cvar->GetValueStrings()[j] != NULL; j++ )
					{
						if( j )
						{
							common->Printf( S_COLOR_WHITE ", %s", cvar->GetValueStrings()[j] );
						}
						else
						{
							common->Printf( S_COLOR_WHITE "%s", cvar->GetValueStrings()[j] );
						}
					}
					common->Printf( S_COLOR_WHITE "]\n" );
				}
				else
				{
					common->Printf( FORMAT_STRING S_COLOR_WHITE "string\n", cvar->GetName() );
				}
			}
			break;
		}
		case SHOW_FLAGS:
		{
			for( i = 0; i < cvarList.Num(); i++ )
			{
				cvar = cvarList[i];
				common->Printf( FORMAT_STRING, cvar->GetName() );
				string = "";
				if( cvar->GetFlags() & CVAR_BOOL )
				{
					string += S_COLOR_CYAN "B ";
				}
				else if( cvar->GetFlags() & CVAR_INTEGER )
				{
					string += S_COLOR_GREEN "I ";
				}
				else if( cvar->GetFlags() & CVAR_FLOAT )
				{
					string += S_COLOR_RED "F ";
				}
				else
				{
					string += S_COLOR_WHITE "S ";
				}
				if( cvar->GetFlags() & CVAR_SYSTEM )
				{
					string += S_COLOR_WHITE "SYS  ";
				}
				else if( cvar->GetFlags() & CVAR_RENDERER )
				{
					string += S_COLOR_WHITE "RNDR ";
				}
				else if( cvar->GetFlags() & CVAR_SOUND )
				{
					string += S_COLOR_WHITE "SND  ";
				}
				else if( cvar->GetFlags() & CVAR_GUI )
				{
					string += S_COLOR_WHITE "GUI  ";
				}
				else if( cvar->GetFlags() & CVAR_GAME )
				{
					string += S_COLOR_WHITE "GAME ";
				}
				else if( cvar->GetFlags() & CVAR_TOOL )
				{
					string += S_COLOR_WHITE "TOOL ";
				}
				else
				{
					string += S_COLOR_WHITE "     ";
				}
				string += ( cvar->GetFlags() & CVAR_SERVERINFO ) ?	"SI "	: "   ";
				string += ( cvar->GetFlags() & CVAR_STATIC ) ?		"ST "	: "   ";
				string += ( cvar->GetFlags() & CVAR_CHEAT ) ?		"CH "	: "   ";
				string += ( cvar->GetFlags() & CVAR_INIT ) ?		"IN "	: "   ";
				string += ( cvar->GetFlags() & CVAR_ROM ) ?			"RO "	: "   ";
				string += ( cvar->GetFlags() & CVAR_ARCHIVE ) ?		"AR "	: "   ";
				string += ( cvar->GetFlags() & CVAR_MODIFIED ) ?	"MO "	: "   ";
				string += "\n";
				common->Printf( "%s", string.c_str() );
			}
			break;
		}
	}

	common->Printf( "\n%i cvars listed\n\n", cvarList.Num() );
	common->Printf(	"listCvar [search string]          = list cvar values\n"
					"listCvar -help [search string]    = list cvar descriptions\n"
					"listCvar -type [search string]    = list cvar types\n"
					"listCvar -flags [search string]   = list cvar flags\n"
					"listCvar -new [search string]     = list new RBDoom vars\n"	);
}

/*
============
idCVarSystemLocal::List_f
============
*/
void idCVarSystemLocal::List_f( const idCmdArgs& args )
{
	ListByFlags( args, CVAR_ALL );
}

/*
============
idCVarSystemLocal::Restart_f
============
*/
void idCVarSystemLocal::Restart_f( const idCmdArgs& args )
{
	int i, hash;
	idInternalCVar* cvar;

	for( i = 0; i < localCVarSystem.cvars.Num(); i++ )
	{
		cvar = localCVarSystem.cvars[i];

		// don't mess with rom values
		if( cvar->flags & ( CVAR_ROM | CVAR_INIT ) )
		{
			continue;
		}

		// throw out any variables the user created
		if( !( cvar->flags & CVAR_STATIC ) )
		{
			hash = localCVarSystem.cvarHash.GenerateKey( cvar->nameString, false );
			delete cvar;
			localCVarSystem.cvars.RemoveIndex( i );
			localCVarSystem.cvarHash.RemoveIndex( hash, i );
			localCVarSystem.sortedDirty = true;
			i--;
			continue;
		}

		cvar->Reset();
	}
}
