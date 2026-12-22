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

===========================================================================
*/

//puncho - DLE5 (R-DLE-6, R-DLE-7): the sound definitions' energy sidecar: one shared table of reaches in metres,
// fs_savepath/<write-game>/sound/energy-overrides.dle, read before playback (snd_system.cpp) and written only by the
// sound editor's Save Definition through a verified replace. The codec, the baseline read and the save are here, inline
// and idlib only (no engine state), so the host probe compiles them against planted disks; snd_system.cpp hands them the
// file system's exact-path calls and holds the committed table
#ifndef __SND_ENERGYOVERRIDES_H__
#define __SND_ENERGYOVERRIDES_H__

#if defined( USE_SOUND_MIXER )

#include <float.h>

/*
===============================================================================

	The table (R-DLE-6): UTF-8 text, an optional byte-order mark, then

		DLEnergy 1 metres
		{
			"player_chaingun_fire" 60
		}

	The header on its own line names the format, its version and its unit. One row a line: a definition's name in
	double quotes, then its reach, a decimal above 0 that rounds to a finite float (no sign, no hex, no inf or nan).
	Spaces and tabs around a line, blank lines and CRLF line ends are allowed; nothing may follow the closing brace.
	Names compare in any case, as DL's rows match them, so two rows of one name are refused. A row whose name no
	mounted definition has stays in the table (it may be a mod's). A definition with no row inherits. Save writes the
	rows sorted by name, each reach in the shortest decimal that reads back to the same float

===============================================================================
*/

#define SND_ENERGY_FILE			"sound/energy-overrides.dle"	// under fs_savepath, in the write game's folder
#define SND_ENERGY_MAGIC		"DLEnergy"
#define SND_ENERGY_VERSION		1
#define SND_ENERGY_UNITS		"metres"

static const int SND_ENERGY_MAX_BYTES = 8 << 20;	// the one read per activation (C-DLE-3) stays bounded
static const int SND_ENERGY_MAX_ROWS = 65536;
static const int SND_ENERGY_MAX_NAME = 255;

// one row: a sound definition's name and its raw reach, finite and above 0 (DL's SndDistance_RawValid)
struct sndEnergyRow_t
{
	idStr	name;
	float	metres;
};

// rows in the saved order: by name in any case, then by exact name (a valid table holds no two names that tie)
class idSort_SndEnergyRows : public idSort_Quick< sndEnergyRow_t, idSort_SndEnergyRows >
{
public:
	int Compare( const sndEnergyRow_t& a, const sndEnergyRow_t& b ) const
	{
		const int c = idStr::Icmp( a.name, b.name );
		return ( c != 0 ) ? c : idStr::Cmp( a.name, b.name );
	}
};

inline void SndEnergy_Sort( idList<sndEnergyRow_t>& rows )
{
	rows.SortWithTemplate( idSort_SndEnergyRows() );
}

// the index of the row named 'name' in any case, -1 for none
inline int SndEnergy_Find( const idList<sndEnergyRow_t>& rows, const char* name )
{
	for( int i = 0; i < rows.Num(); i++ )
	{
		if( rows[ i ].name.Icmp( name ) == 0 )
		{
			return i;
		}
	}
	return -1;
}

// the offset of the first byte that is not well-formed UTF-8 (overlong forms and surrogates included) or is a control
// character other than tab, CR and LF; -1 when every byte is text
inline int SndEnergy_BadByte( const char* text, int length )
{
	const unsigned char* s = ( const unsigned char* )text;
	for( int i = 0; i < length; )
	{
		const unsigned int c = s[ i ];
		if( c < 0x80 )
		{
			if( ( c < 0x20 && c != '\t' && c != '\r' && c != '\n' ) || c == 0x7f )
			{
				return i;
			}
			i++;
			continue;
		}
		int follow;
		unsigned int cp;
		unsigned int least;
		if( ( c & 0xe0 ) == 0xc0 )
		{
			follow = 1;
			cp = c & 0x1f;
			least = 0x80;
		}
		else if( ( c & 0xf0 ) == 0xe0 )
		{
			follow = 2;
			cp = c & 0x0f;
			least = 0x800;
		}
		else if( ( c & 0xf8 ) == 0xf0 )
		{
			follow = 3;
			cp = c & 0x07;
			least = 0x10000;
		}
		else
		{
			return i;
		}
		if( i + follow >= length )
		{
			return i;
		}
		for( int k = 1; k <= follow; k++ )
		{
			if( ( s[ i + k ] & 0xc0 ) != 0x80 )
			{
				return i;
			}
			cp = ( cp << 6 ) | ( s[ i + k ] & 0x3f );
		}
		if( cp < least || cp > 0x10ffff || ( cp >= 0xd800 && cp <= 0xdfff ) )
		{
			return i;
		}
		i += follow + 1;
	}
	return -1;
}

// a reach as the table writes it: digits with an optional fraction and exponent, no sign; true with 'metres' when the
// value rounds to a float that is finite and above 0, so 0, an underflow and anything that rounds to infinity are refused
inline bool SndEnergy_ParseMetres( const char* token, int length, float& metres )
{
	if( length <= 0 || length > 64 )
	{
		return false;
	}
	int i = 0;
	int digits = 0;
	while( i < length && token[ i ] >= '0' && token[ i ] <= '9' )
	{
		i++;
		digits++;
	}
	if( i < length && token[ i ] == '.' )
	{
		i++;
		while( i < length && token[ i ] >= '0' && token[ i ] <= '9' )
		{
			i++;
			digits++;
		}
	}
	if( digits == 0 )
	{
		return false;
	}
	if( i < length && ( token[ i ] == 'e' || token[ i ] == 'E' ) )
	{
		i++;
		if( i < length && ( token[ i ] == '+' || token[ i ] == '-' ) )
		{
			i++;
		}
		int exponent = 0;
		while( i < length && token[ i ] >= '0' && token[ i ] <= '9' )
		{
			i++;
			exponent++;
		}
		if( exponent == 0 )
		{
			return false;
		}
	}
	if( i != length )
	{
		return false;
	}
	char buffer[ 72 ];
	memcpy( buffer, token, length );
	buffer[ length ] = '\0';
	char* end = NULL;
	const double d = strtod( buffer, &end );
	if( end != buffer + length )
	{
		return false;
	}
	// below 2^128 - 2^103 a double rounds to a finite float, FLT_MAX at most; at or above it, to infinity
	if( !( d > 0.0 ) || !( d < ldexp( 1.0, 128 ) - ldexp( 1.0, 103 ) ) )
	{
		return false;
	}
	const float f = ( float )d;
	if( !( f > 0.0f ) )
	{
		return false;
	}
	metres = f;
	return true;
}

// the shortest decimal SndEnergy_ParseMetres reads back to exactly 'metres' (finite, above 0), without an exponent
// where nine digits hold the whole part (60, not 6e+01)
inline void SndEnergy_FormatMetres( float metres, idStr& out )
{
	char text[ 64 ];
	int shortest = 9;
	for( int p = 1; p <= 9; p++ )
	{
		idStr::snPrintf( text, sizeof( text ), "%.*g", p, metres );
		float back = 0.0f;
		if( SndEnergy_ParseMetres( text, ( int )strlen( text ), back ) && back == metres )
		{
			shortest = p;
			break;
		}
	}
	int digits = shortest;
	if( metres >= 1.0f && metres < 1e9f )
	{
		int whole = 1;
		for( double t = 10.0; t <= ( double )metres; t *= 10.0 )
		{
			whole++;
		}
		digits = ( whole > shortest ) ? whole : shortest;
	}
	idStr::snPrintf( text, sizeof( text ), "%.*g", digits, metres );
	float back = 0.0f;
	if( !SndEnergy_ParseMetres( text, ( int )strlen( text ), back ) || back != metres )
	{
		idStr::snPrintf( text, sizeof( text ), "%.9g", metres );
	}
	out = text;
}

// a name the table can hold: 1 to 255 bytes of UTF-8 text with no double quote, tab or control character
inline bool SndEnergy_NameValid( const char* name, int length )
{
	if( length <= 0 || length > SND_ENERGY_MAX_NAME || SndEnergy_BadByte( name, length ) >= 0 )
	{
		return false;
	}
	for( int i = 0; i < length; i++ )
	{
		if( name[ i ] == '"' || name[ i ] == '\t' || name[ i ] == '\r' || name[ i ] == '\n' )
		{
			return false;
		}
	}
	return true;
}

// the 1-based line holding byte 'offset'
inline int SndEnergy_LineOf( const char* text, int offset )
{
	int line = 1;
	for( int i = 0; i < offset; i++ )
	{
		line += ( text[ i ] == '\n' ) ? 1 : 0;
	}
	return line;
}

/*
========================
SndEnergy_Parse

A table's text to its rows, sorted. False on a malformed or future format, a bad row or a repeated name, with the
1-based line and the reason; 'rows' then holds nothing
========================
*/
inline bool SndEnergy_Parse( const char* text, int length, idList<sndEnergyRow_t>& rows, int& line, idStr& why )
{
	rows.Clear();
	line = 0;
	why.Clear();
	if( length < 0 || length > SND_ENERGY_MAX_BYTES )
	{
		line = 1;
		why.Format( "the file is %d bytes, beyond the table's %d", length, SND_ENERGY_MAX_BYTES );
		return false;
	}
	int pos = 0;
	if( length >= 3 && ( unsigned char )text[ 0 ] == 0xef && ( unsigned char )text[ 1 ] == 0xbb && ( unsigned char )text[ 2 ] == 0xbf )
	{
		pos = 3;
	}
	const int bad = SndEnergy_BadByte( text + pos, length - pos );
	if( bad >= 0 )
	{
		line = SndEnergy_LineOf( text, pos + bad );
		why.Format( "byte %d is not UTF-8 text (or is a control character)", pos + bad );
		return false;
	}

	enum
	{
		WANT_HEADER,
		WANT_OPEN,
		IN_ROWS,
		AFTER_CLOSE
	} state = WANT_HEADER;
	idHashIndex hash;
	idList<int> rowLines;
	int lineNo = 0;
	for( int start = pos; start < length; )
	{
		int end = start;
		while( end < length && text[ end ] != '\n' )
		{
			end++;
		}
		const int next = end + 1;
		lineNo++;
		line = lineNo;
		if( end > start && text[ end - 1 ] == '\r' )
		{
			end--;
		}
		for( int i = start; i < end; i++ )
		{
			if( text[ i ] == '\r' )
			{
				why = "a carriage return inside a line";
				rows.Clear();
				return false;
			}
		}
		int s = start;
		int e = end;
		while( s < e && ( text[ s ] == ' ' || text[ s ] == '\t' ) )
		{
			s++;
		}
		while( e > s && ( text[ e - 1 ] == ' ' || text[ e - 1 ] == '\t' ) )
		{
			e--;
		}
		start = next;
		if( s == e )
		{
			continue;
		}

		if( state == WANT_HEADER )
		{
			// the words of the header: the format's name, its version and its unit
			int wordStart[ 4 ] = { 0, 0, 0, 0 };
			int wordEnd[ 4 ] = { 0, 0, 0, 0 };
			int words = 0;
			for( int i = s; i < e && words < 4; )
			{
				while( i < e && ( text[ i ] == ' ' || text[ i ] == '\t' ) )
				{
					i++;
				}
				if( i >= e )
				{
					break;
				}
				wordStart[ words ] = i;
				while( i < e && text[ i ] != ' ' && text[ i ] != '\t' )
				{
					i++;
				}
				wordEnd[ words++ ] = i;
			}
			const int magicLength = ( int )strlen( SND_ENERGY_MAGIC );
			if( wordEnd[ 0 ] - wordStart[ 0 ] != magicLength || memcmp( text + wordStart[ 0 ], SND_ENERGY_MAGIC, magicLength ) != 0 )
			{
				why = "not an energy table: its first line must be 'DLEnergy 1 metres'";
				return false;
			}
			int version = 0;
			bool number = ( words >= 2 && wordEnd[ 1 ] > wordStart[ 1 ] && wordEnd[ 1 ] - wordStart[ 1 ] <= 9 );
			for( int i = ( words >= 2 ) ? wordStart[ 1 ] : 0; number && i < wordEnd[ 1 ]; i++ )
			{
				number = ( text[ i ] >= '0' && text[ i ] <= '9' );
				version = version * 10 + ( text[ i ] - '0' );
			}
			if( !number )
			{
				why = "the header names no format version: it must be 'DLEnergy 1 metres'";
				return false;
			}
			if( version > SND_ENERGY_VERSION )
			{
				why.Format( "the table is format version %d, newer than this build reads (%d)", version, SND_ENERGY_VERSION );
				return false;
			}
			if( version != SND_ENERGY_VERSION )
			{
				why.Format( "format version %d is not one this build reads (%d)", version, SND_ENERGY_VERSION );
				return false;
			}
			const int unitsLength = ( int )strlen( SND_ENERGY_UNITS );
			if( words != 3 || wordEnd[ 2 ] - wordStart[ 2 ] != unitsLength || memcmp( text + wordStart[ 2 ], SND_ENERGY_UNITS, unitsLength ) != 0 )
			{
				why = "the header must be 'DLEnergy 1 metres': this build reads reaches in metres only";
				return false;
			}
			state = WANT_OPEN;
			continue;
		}
		if( state == WANT_OPEN )
		{
			if( e - s != 1 || text[ s ] != '{' )
			{
				why = "the header must be followed by a line holding only '{'";
				return false;
			}
			state = IN_ROWS;
			continue;
		}
		if( state == AFTER_CLOSE )
		{
			why = "text after the table's closing '}'";
			rows.Clear();
			return false;
		}

		// IN_ROWS: the closing brace, or one row: "name" metres
		if( e - s == 1 && text[ s ] == '}' )
		{
			state = AFTER_CLOSE;
			continue;
		}
		if( text[ s ] != '"' )
		{
			why = "a row must be a quoted name and a reach, one row a line";
			rows.Clear();
			return false;
		}
		int q = s + 1;
		while( q < e && text[ q ] != '"' )
		{
			q++;
		}
		if( q >= e )
		{
			why = "a row's name has no closing quote";
			rows.Clear();
			return false;
		}
		const int nameLength = q - ( s + 1 );
		if( !SndEnergy_NameValid( text + s + 1, nameLength ) )
		{
			why = ( nameLength == 0 ) ? "a row's name is empty" : "a row's name is longer than 255 bytes or holds a tab";
			rows.Clear();
			return false;
		}
		int v = q + 1;
		if( v >= e || ( text[ v ] != ' ' && text[ v ] != '\t' ) )
		{
			why = "a row must be a quoted name, a space and a reach";
			rows.Clear();
			return false;
		}
		while( v < e && ( text[ v ] == ' ' || text[ v ] == '\t' ) )
		{
			v++;
		}
		for( int i = v; i < e; i++ )
		{
			if( text[ i ] == ' ' || text[ i ] == '\t' || text[ i ] == '"' )
			{
				why = "one row a line: a row holds a name and one reach";
				rows.Clear();
				return false;
			}
		}
		float metres = 0.0f;
		if( !SndEnergy_ParseMetres( text + v, e - v, metres ) )
		{
			why.Format( "'%.*s' is not a reach: a decimal number of metres above 0 that fits a float", Min( e - v, 64 ), text + v );
			rows.Clear();
			return false;
		}
		if( rows.Num() >= SND_ENERGY_MAX_ROWS )
		{
			why.Format( "more than %d rows", SND_ENERGY_MAX_ROWS );
			rows.Clear();
			return false;
		}
		idStr name;
		name.Append( text + s + 1, nameLength );
		const int key = hash.GenerateKey( name.c_str(), false );
		for( int i = hash.First( key ); i != -1; i = hash.Next( i ) )
		{
			if( rows[ i ].name.Icmp( name ) == 0 )
			{
				why.Format( "\"%s\" repeats the row of line %d (names compare in any case)", name.c_str(), rowLines[ i ] );
				rows.Clear();
				return false;
			}
		}
		const int index = rows.Append( sndEnergyRow_t() );
		rows[ index ].name = name;
		rows[ index ].metres = metres;
		rowLines.Append( lineNo );
		hash.Add( key, index );
	}

	if( state != AFTER_CLOSE )
	{
		line = ( lineNo > 0 ) ? lineNo : 1;
		why = ( state == WANT_HEADER ) ? "the file is empty: no 'DLEnergy 1 metres' header" :
			  ( state == WANT_OPEN ) ? "the table ends before its '{'" : "the table ends before its closing '}'";
		rows.Clear();
		return false;
	}
	line = 0;
	SndEnergy_Sort( rows );
	return true;
}

// rows a table can hold, for a save: valid names and reaches, no name twice in any case, at most the row limit
inline bool SndEnergy_Validate( const idList<sndEnergyRow_t>& rows, idStr& why )
{
	if( rows.Num() > SND_ENERGY_MAX_ROWS )
	{
		why.Format( "%d rows, beyond the table's %d", rows.Num(), SND_ENERGY_MAX_ROWS );
		return false;
	}
	idHashIndex hash;
	for( int i = 0; i < rows.Num(); i++ )
	{
		const sndEnergyRow_t& r = rows[ i ];
		if( !SndEnergy_NameValid( r.name.c_str(), r.name.Length() ) )
		{
			why.Format( "the name \"%s\" cannot be written to the table", r.name.c_str() );
			return false;
		}
		if( !( r.metres > 0.0f && r.metres <= FLT_MAX ) )
		{
			why.Format( "the reach of %s is not finite and above 0", r.name.c_str() );
			return false;
		}
		const int key = hash.GenerateKey( r.name.c_str(), false );
		for( int j = hash.First( key ); j != -1; j = hash.Next( j ) )
		{
			if( rows[ j ].name.Icmp( r.name ) == 0 )
			{
				why.Format( "%s and %s are one name in any case", rows[ j ].name.c_str(), r.name.c_str() );
				return false;
			}
		}
		hash.Add( key, i );
	}
	return true;
}

// a table's text from valid rows: the header, the rows sorted by name, the closing brace; LF line ends, no mark
inline void SndEnergy_Format( const idList<sndEnergyRow_t>& rows, idStr& out )
{
	idList<sndEnergyRow_t> sorted = rows;
	SndEnergy_Sort( sorted );
	out.Clear();
	out += SND_ENERGY_MAGIC;
	out += va( " %d ", SND_ENERGY_VERSION );
	out += SND_ENERGY_UNITS;
	out += "\n{\n";
	idStr metres;
	for( int i = 0; i < sorted.Num(); i++ )
	{
		SndEnergy_FormatMetres( sorted[ i ].metres, metres );
		out += "\t\"";
		out += sorted[ i ].name;
		out += "\" ";
		out += metres;
		out += "\n";
	}
	out += "}\n";
}

/*
===============================================================================

	The destination and the verified save (R-DLE-7)

===============================================================================
*/

// the destination as last read or written: only an OS missing-file or missing-path result is absence
enum sndEnergyBaseState_t
{
	SND_ENERGY_BASE_NONE = 0,	// never read
	SND_ENERGY_BASE_ABSENT,		// the OS said there is no such file or path
	SND_ENERGY_BASE_BYTES,		// these bytes, a valid table
	SND_ENERGY_BASE_MALFORMED,	// these bytes, not a table this build reads ('line', 'why')
	SND_ENERGY_BASE_ERROR,		// the read failed ('osError', 'why'): neither absence nor bytes
	SND_ENERGY_BASE_UNVERIFIED	// a save replaced the file and its read-back failed or differed
};

struct sndEnergyBaseline_t
{
	int		state;
	idStr	osPath;
	idStr	bytes;
	int		osError;
	int		line;
	idStr	why;

	sndEnergyBaseline_t() : state( SND_ENERGY_BASE_NONE ), osError( 0 ), line( 0 ) {}
};

enum sndEnergyRead_t
{
	SND_ENERGY_READ_OK = 0,
	SND_ENERGY_READ_ABSENT,		// the OS's missing file or missing path, nothing else
	SND_ENERGY_READ_ERROR
};

enum sndEnergySave_t
{
	SND_ENERGY_SAVE_REFUSED = 0,	// nothing published: the destination is as it was, the temp removed
	SND_ENERGY_SAVE_VERIFIED,		// published and read back as written
	SND_ENERGY_SAVE_UNVERIFIED		// published, but the read-back failed or differed: the old bytes are gone
};

// the disk operations the read and the save use, one exact path each: the engine hands in the file system's, the host
// probe its own with planted faults. Read answers SND_ENERGY_READ_*; WriteNew answers 0 when it created nothing (a
// file already there included), 1 when the file it created is not whole, 2 when every byte was written, flushed and
// closed; Replace renames the temp over the destination within one directory; Remove deletes one path
//puncho - DLE r4 (AXDLE5-1, -2): Replace takes the two exact paths (the file system's wide rename, not a relative
// ANSI one) and 'replace': false is a no-replace rename, which a file at osTo refuses
struct sndEnergyIo_t
{
	int		( *Read )( const char* osPath, idStr& bytes, int& osError, idStr& why );
	int		( *WriteNew )( const char* osPath, const idStr& bytes, int& osError );
	bool	( *Replace )( const char* osFrom, const char* osTo, bool replace, int& osError );
	bool	( *Remove )( const char* osPath, int& osError );
};

inline bool SndEnergy_SameBytes( const idStr& a, const idStr& b )
{
	return a.Length() == b.Length() && memcmp( a.c_str(), b.c_str(), a.Length() ) == 0;
}

// the destination read as the baseline: absent, a valid table's bytes (its rows in 'rows', sorted), a malformed file's
// bytes, or a read error; 'rows' is empty unless the file is a valid table
inline void SndEnergy_ReadBaseline( const sndEnergyIo_t& io, const char* osPath, sndEnergyBaseline_t& base,
									idList<sndEnergyRow_t>& rows )
{
	rows.Clear();
	base.osPath = osPath;
	base.bytes.Clear();
	base.osError = 0;
	base.line = 0;
	base.why.Clear();
	const int read = io.Read( osPath, base.bytes, base.osError, base.why );
	if( read == SND_ENERGY_READ_ABSENT )
	{
		base.state = SND_ENERGY_BASE_ABSENT;
		base.bytes.Clear();
		return;
	}
	if( read != SND_ENERGY_READ_OK )
	{
		base.state = SND_ENERGY_BASE_ERROR;
		base.bytes.Clear();
		return;
	}
	if( !SndEnergy_Parse( base.bytes.c_str(), base.bytes.Length(), rows, base.line, base.why ) )
	{
		base.state = SND_ENERGY_BASE_MALFORMED;
		return;
	}
	base.state = SND_ENERGY_BASE_BYTES;
}

// one line on the baseline, for the panel and the console
inline void SndEnergy_DescribeBaseline( const sndEnergyBaseline_t& base, idStr& out )
{
	switch( base.state )
	{
		case SND_ENERGY_BASE_ABSENT:
			out.Format( "%s is absent: every definition inherits", base.osPath.c_str() );
			break;
		case SND_ENERGY_BASE_BYTES:
			out.Format( "%s: %d bytes, a valid table", base.osPath.c_str(), base.bytes.Length() );
			break;
		case SND_ENERGY_BASE_MALFORMED:
			out.Format( "%s line %d: %s", base.osPath.c_str(), base.line, base.why.c_str() );
			break;
		case SND_ENERGY_BASE_ERROR:
			out.Format( "%s could not be read (OS error %d%s%s)", base.osPath.c_str(), base.osError, base.why.IsEmpty() ? "" : ": ",
						base.why.c_str() );
			break;
		case SND_ENERGY_BASE_UNVERIFIED:
			out.Format( "%s was replaced but not verified (%s): reload it", base.osPath.c_str(), base.why.c_str() );
			break;
		default:
			out.Format( "%s has not been read", base.osPath.IsEmpty() ? SND_ENERGY_FILE : base.osPath.c_str() );
			break;
	}
}

// the destination as it is now against the baseline: absent where it was absent, the same bytes where it held bytes;
// false with the reason otherwise (a read error included)
inline bool SndEnergy_MatchesBaseline( const sndEnergyIo_t& io, const char* osDest, const sndEnergyBaseline_t& base, idStr& why )
{
	idStr now;
	idStr readWhy;
	int osError = 0;
	const int read = io.Read( osDest, now, osError, readWhy );
	if( read == SND_ENERGY_READ_ERROR )
	{
		why.Format( "%s could not be read again (OS error %d%s%s): nothing was written", osDest, osError,
					readWhy.IsEmpty() ? "" : ": ", readWhy.c_str() );
		return false;
	}
	if( base.state == SND_ENERGY_BASE_ABSENT )
	{
		if( read != SND_ENERGY_READ_ABSENT )
		{
			why.Format( "%s appeared on disk since it was read: nothing was written; reload the table", osDest );
			return false;
		}
		return true;
	}
	if( read == SND_ENERGY_READ_ABSENT )
	{
		why.Format( "%s was removed since it was read: nothing was written; reload the table", osDest );
		return false;
	}
	if( !SndEnergy_SameBytes( now, base.bytes ) )
	{
		why.Format( "%s changed on disk since it was read: nothing was written; reload the table", osDest );
		return false;
	}
	return true;
}

/*
========================
SndEnergy_SaveVerified

'bytes' published at osDest only from a baseline of this exact path that is absent or verified bytes, and only while
the disk still matches it: the temp is this save's own, created exclusively beside the destination; it must be written,
flushed and closed whole and read back as written; the destination is checked again right before the rename and read
back after it. Any failure before the rename leaves the destination untouched and removes only the temp this save
created (a temp it did not create is never touched)

DLE r4 (AXDLE5-1, -2, -6): the rename is the exact wide one; from an absent baseline it is no-replace, so a table that
appeared after the last check is never overwritten (the race with an independent writer of an existing table, between
the last check and the rename, is a documented limit: DLE7); the temp's whole path is checked before it is used
========================
*/
inline int SndEnergy_SaveVerified( const sndEnergyIo_t& io, const char* osDest, const sndEnergyBaseline_t& base,
								   const idStr& bytes, unsigned int nonce, idStr& why )
{
	if( base.osPath.Icmp( osDest ) != 0 )
	{
		why.Format( "the table was read from %s, but the write root is now %s: reload it before saving", base.osPath.c_str(), osDest );
		return SND_ENERGY_SAVE_REFUSED;
	}
	switch( base.state )
	{
		case SND_ENERGY_BASE_ABSENT:
		case SND_ENERGY_BASE_BYTES:
			break;
		case SND_ENERGY_BASE_MALFORMED:
			why.Format( "%s line %d: %s: repair the file and reload it before saving", osDest, base.line, base.why.c_str() );
			return SND_ENERGY_SAVE_REFUSED;
		case SND_ENERGY_BASE_ERROR:
			why.Format( "%s could not be read (OS error %d%s%s): fix it and reload it before saving", osDest, base.osError,
						base.why.IsEmpty() ? "" : ": ", base.why.c_str() );
			return SND_ENERGY_SAVE_REFUSED;
		case SND_ENERGY_BASE_UNVERIFIED:
			why.Format( "%s was replaced but not verified: reload it before saving again", osDest );
			return SND_ENERGY_SAVE_REFUSED;
		default:
			why.Format( "%s has not been read: reload it before saving", osDest );
			return SND_ENERGY_SAVE_REFUSED;
	}
	if( !SndEnergy_MatchesBaseline( io, osDest, base, why ) )
	{
		return SND_ENERGY_SAVE_REFUSED;
	}

	idStr suffix;
	suffix.Format( ".dle-%08x.tmp", nonce );
	idStr osTmp = osDest;
	osTmp += suffix;
	//puncho - DLE r4 (AXDLE5-6): the complete temp path, before any copy of it: a destination near the engine's path limit
	// gets a temp past it (the file system copied it into a 1,024-byte static string)
	if( osTmp.Length() >= MAX_OSPATH )
	{
		why.Format( "the temp beside %s would be %d bytes, beyond the engine's %d: nothing was written", osDest, osTmp.Length(),
					MAX_OSPATH - 1 );
		return SND_ENERGY_SAVE_REFUSED;
	}
	int osError = 0;
	const int created = io.WriteNew( osTmp.c_str(), bytes, osError );
	if( created == 0 )
	{
		why.Format( "%s could not be created (OS error %d): nothing was written", osTmp.c_str(), osError );
		return SND_ENERGY_SAVE_REFUSED;
	}
	idStr check;
	idStr readWhy;
	if( created != 2 )
	{
		why.Format( "%s could not be written whole: nothing was written", osTmp.c_str() );
	}
	else if( io.Read( osTmp.c_str(), check, osError, readWhy ) != SND_ENERGY_READ_OK || !SndEnergy_SameBytes( check, bytes ) )
	{
		why.Format( "%s does not read back as written: nothing was written", osTmp.c_str() );
	}
	else if( !SndEnergy_MatchesBaseline( io, osDest, base, why ) )
	{
		// 'why' says how the destination changed while the save ran
	}
	//puncho - DLE r4 (AXDLE5-2): from an absent baseline the rename never replaces a file that appeared meanwhile
	else if( !io.Replace( osTmp.c_str(), osDest, base.state != SND_ENERGY_BASE_ABSENT, osError ) )
	{
		why.Format( "%s could not replace %s (OS error %d): the table was left as it was", osTmp.c_str(), osDest, osError );
	}
	else
	{
		if( io.Read( osDest, check, osError, readWhy ) != SND_ENERGY_READ_OK || !SndEnergy_SameBytes( check, bytes ) )
		{
			why.Format( "%s was replaced but does not read back as written: reload the table", osDest );
			return SND_ENERGY_SAVE_UNVERIFIED;
		}
		why = osDest;
		return SND_ENERGY_SAVE_VERIFIED;
	}

	int removeError = 0;
	if( !io.Remove( osTmp.c_str(), removeError ) )
	{
		why += va( "; the temp %s could not be removed (OS error %d)", osTmp.c_str(), removeError );
	}
	return SND_ENERGY_SAVE_REFUSED;
}

/*
===============================================================================

	//puncho start - DLE6 (R-DLE-8, R-DLE-9): the sound editor's live reach and dB, pure (idlib and sound.h's types
	only), so dle_checkParms and the host probe run the very functions the inspector and the game bridge use

===============================================================================
*/

#define SND_ENERGY_KEY_REACH	"s_energy"	// a speaker's raw reach in metres; no key, no raw
#define SND_ENERGY_KEY_DB		"s_volume"	// a speaker's dB; no key (or 0) is Inherit: the shader's dB plays

// a speaker key's text for 'value' as Save Map writes it and ParseSpawnArgsToRefSound reads it back (atof into a float):
// the reach's shortest decimal, signed; "" for 0, the key's absence. False for a value no text holds exactly
inline bool SndEnergy_FormatKey( float value, idStr& out )
{
	out.Clear();
	if( value == 0.0f )
	{
		return true;
	}
	if( !( value >= -FLT_MAX && value <= FLT_MAX ) )
	{
		return false;
	}
	idStr magnitude;
	SndEnergy_FormatMetres( ( value < 0.0f ) ? -value : value, magnitude );
	out = ( value < 0.0f ) ? "-" : "";
	out += magnitude;
	return ( float )atof( out.c_str() ) == value;
}

// the keys of 'diff' onto 'args' as the editor's keys mean them: a text sets the key, "" removes it
inline void SndEnergy_ApplyKeys( const idDict& diff, idDict& args )
{
	for( int i = 0; i < diff.GetNumKeyVals(); i++ )
	{
		const idKeyValue* kv = diff.GetKeyVal( i );
		if( kv->GetValue().IsEmpty() )
		{
			args.Delete( kv->GetKey() );
		}
		else
		{
			args.Set( kv->GetKey(), kv->GetValue() );
		}
	}
}

// R-DLE-9: the SPEAKER edit for a change of a speaker's keys ('diff': s_energy and s_volume only, "" removing one), the
// values as the engine reads the keys back. Only what changes is set: a dB-only change sets the volume bit alone and
// leaves the reach UNCHANGED (a zeroed patch keeps the raw); a reach-only change sets no field; s_volume removed is the
// volume 0, Inherit. False with the reason, and nothing to send, for another key or a value DL refuses
inline bool SndEnergy_SpeakerEdit( const idDict& diff, sndDistanceEdit_t& out, idStr& why )
{
	memset( &out, 0, sizeof( out ) );
	out.target = SND_DISTANCE_EDIT_SPEAKER;
	out.energy.op = SND_ENERGY_UNCHANGED;
	for( int i = 0; i < diff.GetNumKeyVals(); i++ )
	{
		const idKeyValue* kv = diff.GetKeyVal( i );
		const float value = ( float )atof( kv->GetValue().c_str() );
		if( kv->GetKey().Icmp( SND_ENERGY_KEY_REACH ) == 0 )
		{
			if( kv->GetValue().IsEmpty() )
			{
				out.energy.op = SND_ENERGY_CLEAR;
				out.energy.metres = 0.0f;
				continue;
			}
			if( !( value > 0.0f && value <= FLT_MAX ) )
			{
				why.Format( "'%s' is not a reach (a finite number of metres above 0)", kv->GetValue().c_str() );
				return false;
			}
			out.energy.op = SND_ENERGY_SET;
			out.energy.metres = value;
		}
		else if( kv->GetKey().Icmp( SND_ENERGY_KEY_DB ) == 0 )
		{
			if( !( value >= -FLT_MAX && value <= FLT_MAX ) )
			{
				why.Format( "'%s' is not a dB value", kv->GetValue().c_str() );
				return false;
			}
			out.fields |= SND_DISTANCE_FIELD_VOLUME;
			out.volumeDb = value;
		}
		else
		{
			why.Format( "%s is not a reach or dB key", kv->GetKey().c_str() );
			return false;
		}
	}
	return true;
}

// one RAW query (R-DLE-8): the legacy pair and the raws given (0 absent), the definition by its canonical name
inline sndDistanceQuery_t SndEnergy_RawQuery( float legacyMinM, float legacyMaxM, float speakerM, float shaderM, const char* name,
		bool bypass, int mode, double distanceM )
{
	sndDistanceQuery_t q;
	memset( &q, 0, sizeof( q ) );
	q.kind = SND_DISTANCE_QUERY_RAW;
	q.mode = mode;
	q.distanceM = distanceM;
	q.bypass = bypass;
	q.legacyMinM = legacyMinM;
	q.legacyMaxM = legacyMaxM;
	q.speakerM = speakerM;
	q.shaderM = shaderM;
	q.definitionName = name;
	return q;
}

// where a reach comes from, by sndDistanceLayer_t
inline const char* SndEnergy_LayerName( int layer )
{
	static const char* const names[ 5 ] = { "this channel", "this speaker", "the definition row", "the shader",
											 "inferred: twice the stock max"
										   };
	return ( layer >= 0 && layer < 5 ) ? names[ layer ] : "nothing";
}

// R-DLE-8, both laws: 'range' the curve that plays under 'mode' (law 0: full level to the original min, silent at the
// stock max; law 1: near, the reach and its layer), 'other' the other law's figure marked as not playing, 'skipped' the
// raws kept at or below near ("" for none). Law 0 never calls its max a reach
inline void SndEnergy_DescribeDistance( const sndDistanceResult_t& r, int mode, idStr& range, idStr& other, idStr& skipped )
{
	const char* bypass = r.bypass ? "; bypass (global): unity at any distance" : "";
	if( mode == 0 )
	{
		range.Format( "law 0 (stock): full level to %.6g m, stock max %.6g m (silent there)%s", r.legacyMinM, r.legacyMaxM, bypass );
		other.Format( "law 1 (not playing): reach %.6g m from %s", r.reachM, SndEnergy_LayerName( r.layer ) );
	}
	else
	{
		range.Format( "law 1 (energy): near %.6g m, reach %.6g m from %s%s", r.nearM, r.reachM, SndEnergy_LayerName( r.layer ), bypass );
		other.Format( "law 0 (not playing): stock max %.6g m", r.legacyMaxM );
	}
	skipped.Clear();
	for( int layer = 0; layer < 4; layer++ )
	{
		if( ( r.skippedMask & ( 1 << layer ) ) != 0 )
		{
			skipped += va( "%s%s %.6g m", skipped.IsEmpty() ? "skipped, at or below near: " : ", ", SndEnergy_LayerName( layer ),
						   r.rawM[ layer ] );
		}
	}
}

// R-DLE-8: a speaker's dB: 0 is Inherit (the shader's dB plays), never 0 dB
inline void SndEnergy_DescribeVolume( float speakerDb, float shaderDb, idStr& out )
{
	if( speakerDb == 0.0f )
	{
		out.Format( "Inherit (the shader's %.6g dB)", shaderDb );
	}
	else
	{
		out.Format( "%.6g dB (this speaker's; the shader's %.6g dB)", speakerDb, shaderDb );
	}
}

/*
========================
SndEnergy_CheckParms, SndEnergy_CheckLive

dle_checkParms's lines (A-DLE-6, A-DLE-7's engine side) on a sound system's QueryDistance, RefreshDistance and presets:
the engine's own in snd_system.cpp, or the host probe's model of them (where a planted fault must fail the named line).
The live lines run on one continuing loop: its world and emitter, the id 'start' acquired for it, the speaker keys the
game holds for it (staged, refreshed and installed as the game bridge does) and its shader's name and dB
========================
*/
struct sndEnergyCheckAllocation_t
{
	const void*		channel;
	const void*		leadin;
	const void*		looping;
	const void*		voice;
	int				startTime;
	int				endTime;
	float			volumeDb;
};

struct sndEnergyCheck_t
{
	void*			ctx;
	bool			( *Query )( void* ctx, const sndDistanceQuery_t& in, sndDistanceResult_t& out );
	bool			( *Refresh )( void* ctx, const sndDistanceEdit_t* edits, int count );
	const sndEnergyPreset_t* ( *Presets )( void* ctx, int& count );
	void			( *Line )( void* ctx, const char* name, bool pass );
	int				( *Now )( void* ctx );
	bool			( *Allocation )( void* ctx, uint64 id, sndEnergyCheckAllocation_t& out );
	idSoundWorld*	world;
	idSoundEmitter*	emitter;
	uint64			startId;
	idDict*			keys;
	const char*		loopName;
	float			loopShaderDb;
};

inline bool SndEnergy_CheckLayer( const sndEnergyCheck_t& c, const sndDistanceQuery_t& q, int layer, double reachM )
{
	sndDistanceResult_t r;
	return c.Query( c.ctx, q, r ) && r.layer == layer && r.reachM == reachM;
}

inline bool SndEnergy_CheckRow( const sndEnergyCheck_t& c, const char* name, sndEnergyOp_t op, float metres )
{
	sndDistanceEdit_t e;
	memset( &e, 0, sizeof( e ) );
	e.target = SND_DISTANCE_EDIT_DEFINITION;
	e.energy.op = op;
	e.energy.metres = metres;
	e.definitionName = name;
	return c.Refresh( c.ctx, &e, 1 );
}

// the A-DLE-6 lines: 'row' a definition name no row holds (the check's own), left without a row
inline void SndEnergy_CheckParms( const sndEnergyCheck_t& c, const char* row )
{
	static const char* const names[ 5 ] = { "footstep", "voice", "gunfire", "explosion", "large explosion" };
	static const float metres[ 5 ] = { 20.0f, 30.0f, 60.0f, 120.0f, 240.0f };
	int count = 0;
	const sndEnergyPreset_t* p = c.Presets( c.ctx, count );
	bool ok = ( p != NULL && count == 5 );
	for( int i = 0; ok && i < 5; i++ )
	{
		ok = ( idStr::Cmp( p[ i ].name, names[ i ] ) == 0 && p[ i ].metres == metres[ i ] );
	}
	c.Line( c.ctx, "presets: footstep 20, voice 30, gunfire 60, explosion 120, large explosion 240 m", ok );

	sndDistanceQuery_t q = SndEnergy_RawQuery( 2.0f, 10.0f, 40.0f, 30.0f, row, false, 1, 1.0 );
	q.channelM = 50.0f;
	ok = SndEnergy_CheckRow( c, row, SND_ENERGY_SET, 45.0f ) && SndEnergy_CheckLayer( c, q, SND_DISTANCE_FROM_CHANNEL, 50.0 );
	q.channelM = 0.0f;
	ok = ok && SndEnergy_CheckLayer( c, q, SND_DISTANCE_FROM_SPEAKER, 40.0 );
	q.speakerM = 0.0f;
	ok = ok && SndEnergy_CheckLayer( c, q, SND_DISTANCE_FROM_DEFINITION, 45.0 );
	ok = SndEnergy_CheckRow( c, row, SND_ENERGY_CLEAR, 0.0f ) && ok && SndEnergy_CheckLayer( c, q, SND_DISTANCE_FROM_SHADER, 30.0 );
	q.shaderM = 0.0f;
	ok = ok && SndEnergy_CheckLayer( c, q, SND_DISTANCE_FROM_INFERRED, 20.0 );
	c.Line( c.ctx, "RAW, near 2, stock max 10: channel 50, speaker 40, definition 45, shader 30, inferred 20, each in turn", ok );

	sndDistanceResult_t r;
	q = SndEnergy_RawQuery( 2.0f, 10.0f, 1.5f, 30.0f, row, false, 1, 1.0 );
	ok = c.Query( c.ctx, q, r ) && r.layer == SND_DISTANCE_FROM_SHADER && r.reachM == 30.0 &&
		 r.skippedMask == ( 1 << SND_DISTANCE_FROM_SPEAKER ) && r.rawM[ SND_DISTANCE_FROM_SPEAKER ] == 1.5f;
	q.legacyMinM = 1.0f;
	ok = ok && SndEnergy_CheckLayer( c, q, SND_DISTANCE_FROM_SPEAKER, 1.5 );
	c.Line( c.ctx, "a raw at or below near is kept and skipped: speaker 1.5 under near 2 gives shader 30, wins under near 1", ok );

	q = SndEnergy_RawQuery( 2.0f, 10.0f, 0.0f, 30.0f, row, false, 1, 1.0 );
	ok = SndEnergy_CheckRow( c, row, SND_ENERGY_SET, 60.0f ) && SndEnergy_CheckLayer( c, q, SND_DISTANCE_FROM_DEFINITION, 60.0 );
	ok = SndEnergy_CheckRow( c, row, SND_ENERGY_UNCHANGED, 99.0f ) && ok && SndEnergy_CheckLayer( c, q, SND_DISTANCE_FROM_DEFINITION, 60.0 );
	ok = SndEnergy_CheckRow( c, row, SND_ENERGY_CLEAR, 0.0f ) && ok && SndEnergy_CheckLayer( c, q, SND_DISTANCE_FROM_SHADER, 30.0 );
	c.Line( c.ctx, "definition row: SET 60 plays 60, UNCHANGED (metres 99 ignored) keeps 60, CLEAR gives the shader's 30", ok );

	idDict diff;
	idStr why;
	sndDistanceEdit_t e;
	diff.Set( SND_ENERGY_KEY_DB, "-6" );
	ok = SndEnergy_SpeakerEdit( diff, e, why ) && e.fields == SND_DISTANCE_FIELD_VOLUME && e.volumeDb == -6.0f &&
		 e.energy.op == SND_ENERGY_UNCHANGED;
	diff.Clear();
	diff.Set( SND_ENERGY_KEY_REACH, "20" );
	ok = ok && SndEnergy_SpeakerEdit( diff, e, why ) && e.fields == 0 && e.energy.op == SND_ENERGY_SET && e.energy.metres == 20.0f;
	diff.Set( SND_ENERGY_KEY_REACH, "" );
	ok = ok && SndEnergy_SpeakerEdit( diff, e, why ) && e.fields == 0 && e.energy.op == SND_ENERGY_CLEAR;
	diff.Clear();
	diff.Set( SND_ENERGY_KEY_DB, "" );
	ok = ok && SndEnergy_SpeakerEdit( diff, e, why ) && e.fields == SND_DISTANCE_FIELD_VOLUME && e.volumeDb == 0.0f &&
		 e.energy.op == SND_ENERGY_UNCHANGED;
	diff.Set( "s_shader", "x" );
	ok = ok && !SndEnergy_SpeakerEdit( diff, e, why );
	c.Line( c.ctx, "edit masks: dB only sets the volume bit alone (reach UNCHANGED); reach SET or CLEAR sets no field", ok );

	idStr text;
	SndEnergy_DescribeVolume( 0.0f, -12.0f, text );
	ok = ( text.Find( "Inherit" ) == 0 && text.Find( "-12 dB" ) >= 0 );
	SndEnergy_DescribeVolume( -6.0f, -12.0f, text );
	ok = ok && text.Find( "Inherit" ) < 0 && text.Find( "-6 dB" ) == 0;
	ok = ok && SndEnergy_FormatKey( 0.0f, text ) && text.IsEmpty();
	c.Line( c.ctx, "dB 0 reads Inherit (the shader's -12 dB), not 0 dB; -6 is the speaker's own; a dB of 0 writes no key", ok );

	idStr range;
	idStr other;
	idStr skipped;
	q = SndEnergy_RawQuery( 2.0f, 10.0f, 0.0f, 30.0f, row, false, 0, 10.0 );
	ok = c.Query( c.ctx, q, r ) && r.exactZero && r.attenuationDb == -120.0f;
	SndEnergy_DescribeDistance( r, 0, range, other, skipped );
	ok = ok && range.Find( "stock max 10 m" ) >= 0 && range.Find( "reach" ) < 0 && other.Find( "reach 30 m" ) >= 0;
	q.mode = 1;
	ok = ok && c.Query( c.ctx, q, r ) && !r.exactZero;
	SndEnergy_DescribeDistance( r, 1, range, other, skipped );
	ok = ok && range.Find( "reach 30 m from the shader" ) >= 0 && other.Find( "stock max 10 m" ) >= 0 && skipped.IsEmpty();
	c.Line( c.ctx, "law 0 reads the stock max as the stock max (silent there, -120 dB); law 1 the reach and its source", ok );

	static const float values[ 4 ] = { 4e-7f, 20.0f, -6.0f, 0.1f };
	ok = true;
	for( int i = 0; ok && i < 4; i++ )
	{
		ok = SndEnergy_FormatKey( values[ i ], text ) && ( float )atof( text.c_str() ) == values[ i ];
	}
	ok = ok && SndEnergy_FormatKey( 20.0f, text ) && text == "20" && SndEnergy_FormatKey( -6.0f, text ) && text == "-6";
	c.Line( c.ctx, "keys: 4e-7 m, 20 m, -6 dB and 0.1 round-trip through their key text (20 writes \"20\")", ok );
}

// one speaker key change as the game bridge makes it: staged, refreshed (a bound emitter), installed only on true
inline bool SndEnergy_CheckSpeaker( const sndEnergyCheck_t& c, const char* key, const char* value )
{
	idDict diff;
	diff.Set( key, value );
	sndDistanceEdit_t e;
	idStr why;
	if( !SndEnergy_SpeakerEdit( diff, e, why ) )
	{
		return false;
	}
	e.world = c.world;
	e.emitter = c.emitter;
	if( !c.Refresh( c.ctx, &e, 1 ) )
	{
		return false;
	}
	SndEnergy_ApplyKeys( diff, *c.keys );
	return true;
}

inline bool SndEnergy_CheckChannel( const sndEnergyCheck_t& c, int layer, double reachM )
{
	sndDistanceQuery_t q;
	memset( &q, 0, sizeof( q ) );
	q.kind = SND_DISTANCE_QUERY_CHANNEL;
	q.mode = 1;
	q.distanceM = 1.0;
	q.world = c.world;
	q.emitter = c.emitter;
	q.channelId = c.startId;
	return SndEnergy_CheckLayer( c, q, layer, reachM );
}

// the A-DLE-7 lines on the continuing loop: with a 60 m definition row, SET speaker 20, a dB-only change, Inherit dB, then
// CLEAR: SPEAKER 20, SPEAKER 20, DEFINITION 60, on the same allocation (id, start, samples, voice) never stopped
inline void SndEnergy_CheckLive( const sndEnergyCheck_t& c )
{
	sndEnergyCheckAllocation_t first;
	sndEnergyCheckAllocation_t now;
	const bool held = ( c.startId != 0 && c.Allocation( c.ctx, c.startId, first ) );
	c.Line( c.ctx, "live: the loop answers by the allocation id start acquired, its clock past its start", held &&
			c.Now( c.ctx ) > first.startTime );
	bool ok = held && SndEnergy_CheckRow( c, c.loopName, SND_ENERGY_SET, 60.0f ) && SndEnergy_CheckChannel( c, SND_DISTANCE_FROM_DEFINITION, 60.0 );
	c.Line( c.ctx, "live: a 60 m definition row: DEFINITION 60 on the loop", ok );
	ok = held && SndEnergy_CheckSpeaker( c, SND_ENERGY_KEY_REACH, "20" ) && SndEnergy_CheckChannel( c, SND_DISTANCE_FROM_SPEAKER, 20.0 ) &&
		 idStr::Cmp( c.keys->GetString( SND_ENERGY_KEY_REACH ), "20" ) == 0;
	c.Line( c.ctx, "live: speaker SET 20 m: SPEAKER 20, the key s_energy \"20\"", ok );
	ok = held && SndEnergy_CheckSpeaker( c, SND_ENERGY_KEY_DB, "-6" ) && SndEnergy_CheckChannel( c, SND_DISTANCE_FROM_SPEAKER, 20.0 ) &&
		 c.Allocation( c.ctx, c.startId, now ) && now.volumeDb == -6.0f;
	c.Line( c.ctx, "live: dB only (-6): SPEAKER 20 still, the loop at -6 dB", ok );
	ok = held && SndEnergy_CheckSpeaker( c, SND_ENERGY_KEY_DB, "" ) && SndEnergy_CheckChannel( c, SND_DISTANCE_FROM_SPEAKER, 20.0 ) &&
		 c.Allocation( c.ctx, c.startId, now ) && now.volumeDb == c.loopShaderDb && now.volumeDb != 0.0f &&
		 c.keys->FindKey( SND_ENERGY_KEY_DB ) == NULL;
	c.Line( c.ctx, va( "live: dB Inherit (0): the loop at the shader's %.6g dB, not 0 dB, and no s_volume key", c.loopShaderDb ), ok );
	ok = held && SndEnergy_CheckSpeaker( c, SND_ENERGY_KEY_REACH, "" ) && SndEnergy_CheckChannel( c, SND_DISTANCE_FROM_DEFINITION, 60.0 ) &&
		 c.keys->FindKey( SND_ENERGY_KEY_REACH ) == NULL;
	c.Line( c.ctx, "live: speaker CLEAR: DEFINITION 60, no s_energy key", ok );
	ok = held && c.Allocation( c.ctx, c.startId, now ) && now.channel == first.channel && now.leadin == first.leadin &&
		 now.looping == first.looping && now.voice == first.voice && now.startTime == first.startTime && now.endTime == first.endTime;
	c.Line( c.ctx, "live: the same allocation throughout: id, start time, samples and voice, never stopped", ok );
	ok = SndEnergy_CheckRow( c, c.loopName, SND_ENERGY_CLEAR, 0.0f ) && held && SndEnergy_CheckChannel( c, SND_DISTANCE_FROM_INFERRED, 20.0 );
	c.Line( c.ctx, "live: the row CLEAR: the loop back to its inferred 20 m", ok );
}
//puncho end

/*
===============================================================================

	The engine's side, in snd_system.cpp: the committed table (the selected root's last good one, which DL's definition
	rows hold), its baseline, the explicit reload, Save Definition, and the sound editor's hold on a live draft (a
	reload refuses while one is held). Every call on the serial game or tool thread

===============================================================================
*/
const idList<sndEnergyRow_t>&	SndEnergy_Committed();
const sndEnergyBaseline_t&		SndEnergy_Baseline();
bool							SndEnergy_Reload( const char* reason, idStr& why );
int								SndEnergy_Save( const idList<sndEnergyRow_t>& rows, idStr& why );
void							SndEnergy_HoldDraft( bool held );
//puncho - DLE r4 (AXDLE5-4): a Save whose read-back after the rename failed or differed leaves a pending record (the rows
// and bytes it published); the last verified table stays committed. VerifyPending reads the file again, never writes:
// VERIFIED commits the record, UNVERIFIED keeps it; DropPending (the draft discarded) forgets it, and the baseline stays
// unverified until a reload, which also drops it
bool							SndEnergy_Pending();
int								SndEnergy_VerifyPending( idStr& why );
void							SndEnergy_DropPending();

#endif // USE_SOUND_MIXER

#endif // !__SND_ENERGYOVERRIDES_H__
