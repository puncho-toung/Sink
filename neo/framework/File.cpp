/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2012 Robert Beckebans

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

thread_local bool fileReadContainer;
static idSysInterlockedInteger fileReadBytes;
unsigned int FileReadBytes() { return ( unsigned int )fileReadBytes.GetValue(); }

//puncho - P2b.0.4b: the load spans' switch, and this thread's twins of fileReadBytes (which stays process-global for the
// phase rows) and of the time spent inside reads, plus the time inside the load pacifier. Here because rbdmap compiles
// this file and never sets the switch; LoadPhase sets it while a timed load runs, and only then is a clock read
std::atomic<bool> loadSpanTiming;
static thread_local uint64 fileThreadReadBytes;
static thread_local uint64 fileThreadReadUs;
thread_local uint64 loadPacifierUs;		// written by idCommonLocal::UpdateLevelLoadPacifier

uint64 FileThreadReadBytes()
{
	return fileThreadReadBytes;
}

uint64 FileThreadReadUs()
{
	return fileThreadReadUs;
}

uint64 LoadThreadPacifierUs()
{
	return loadPacifierUs;
}

#include "Unzip.h"
#include "PositionedIO.h"
#include "Prefetch.h"

#if !defined( _WIN32 )
	#include <unistd.h>
#endif

bool File_IsLoadSpanTiming()
{
	return loadSpanTiming.load( std::memory_order_relaxed );
}

void File_RecordPositionedRead( int bytes, uint64 elapsedUs, bool countGlobalBytes )
{
	if( loadSpanTiming.load( std::memory_order_relaxed ) )
	{
		fileThreadReadUs += elapsedUs;
		if( bytes > 0 )
		{
			fileThreadReadBytes += ( uint64 )bytes;
		}
	}
	if( countGlobalBytes && bytes > 0 && !Prefetch_IsWorker() )
	{
		fileReadBytes.Add( bytes );
	}
}

//puncho start - TC1: bounded output with sticky errors and abort on unwind.
thread_local idFile_WriteBuffer* idFile_WriteBuffer::liveWriters = NULL;		// TRACK J ( WP-J12c ): a list a thread ( File.h )

idFile_WriteBuffer::idFile_WriteBuffer() : previous( NULL ), next( NULL ), dst( NULL ), buf( NULL ), used( 0 ), failed( false ), timeWrites( false ), writeMilliseconds( 0 )
{
}

idFile_WriteBuffer::~idFile_WriteBuffer()
{
	Abort();
}

void idFile_WriteBuffer::Init( idFile* destination, bool measureWrites )
{
	assert( dst == NULL && buf == NULL && destination != NULL );
	dst = destination;
	next = liveWriters;
	if( next != NULL )
	{
		next->previous = this;
	}
	liveWriters = this;
	used = 0;
	failed = false;
	timeWrites = measureWrites;
	writeMilliseconds = 0;
	buf = ( byte* )Mem_Alloc( BUFFER_SIZE, TAG_TOOLS );
}

int idFile_WriteBuffer::WriteThrough( const void* buffer, int len ) const
{
	int written;
	if( timeWrites )
	{
		const int started = Sys_Milliseconds();
		written = dst->Write( buffer, len );
		writeMilliseconds += Sys_Milliseconds() - started;
	}
	else
	{
		written = dst->Write( buffer, len );
	}
	if( written != len )
	{
		failed = true;
	}
	return written;
}

bool idFile_WriteBuffer::FlushBuffer() const
{
	if( failed || dst == NULL )
	{
		return false;
	}
	if( used != 0 )
	{
		const int written = WriteThrough( buf, used );
		// Keep the unwritten suffix until explicit abort, including on a short write.
		if( written > 0 && written <= used )
		{
			used -= written;
			memmove( buf, buf + written, used );
		}
	}
	return !failed;
}

int idFile_WriteBuffer::Write( const void* buffer, int len )
{
	if( failed || dst == NULL || len < 0 )
	{
		failed = true;
		return 0;
	}
	if( len >= BUFFER_SIZE )
	{
		// Unaccepted direct-write bytes remain the caller's; never claim success for them.
		return FlushBuffer() ? WriteThrough( buffer, len ) : 0;
	}
	if( len > BUFFER_SIZE - used && !FlushBuffer() )
	{
		return 0;
	}
	if( len > 0 )
	{
		memcpy( buf + used, buffer, len );
		used += len;
	}
	if( used == BUFFER_SIZE && !FlushBuffer() )
	{
		return 0;
	}
	return len;
}

//puncho - TC1: metadata describes the destination after draining both layers.
int idFile_WriteBuffer::Length() const
{
	return const_cast<idFile_WriteBuffer*>( this )->FlushChecked() ? dst->Length() : -1;
}

int64 idFile_WriteBuffer::Length64() const
{
	return const_cast<idFile_WriteBuffer*>( this )->FlushChecked() ? dst->Length64() : -1;
}

ID_TIME_T idFile_WriteBuffer::Timestamp() const
{
	return const_cast<idFile_WriteBuffer*>( this )->FlushChecked() ? dst->Timestamp() : FILE_NOT_FOUND_TIMESTAMP;
}

int idFile_WriteBuffer::Tell() const
{
	return FlushBuffer() ? dst->Tell() : -1;
}

int64 idFile_WriteBuffer::Tell64() const
{
	return FlushBuffer() ? dst->Tell64() : -1;
}

int idFile_WriteBuffer::Seek( long offset, fsOrigin_t origin )
{
	return Seek64( ( int64 )offset, origin );
}

int idFile_WriteBuffer::Seek64( int64 offset, fsOrigin_t origin )
{
	if( !FlushBuffer() )
	{
		return -1;
	}
	const int result = dst->Seek64( offset, origin );
	if( result != 0 )
	{
		failed = true;
	}
	return result;
}

bool idFile_WriteBuffer::FlushChecked()
{
	if( !FlushBuffer() )
	{
		return false;
	}
	if( !dst->FlushChecked() )
	{
		failed = true;
	}
	return !failed;
}

bool idFile_WriteBuffer::SyncChecked()
{
	if( !FlushBuffer() )
	{
		return false;
	}
	if( !dst->SyncChecked() )
	{
		failed = true;
	}
	return !failed;
}

void idFile_WriteBuffer::Flush()
{
	FlushChecked();
}

void idFile_WriteBuffer::ForceFlush()
{
	if( FlushBuffer() )
	{
		dst->ForceFlush();
	}
}

const char* idFile_WriteBuffer::GetName() const
{
	return dst != NULL ? dst->GetName() : "";
}

const char* idFile_WriteBuffer::GetFullPath() const
{
	return dst != NULL ? dst->GetFullPath() : "";
}

bool idFile_WriteBuffer::Close()
{
	if( !FlushChecked() )
	{
		Abort();
		return false;
	}
	Unlink();
	fileSystem->CloseFile( dst );
	dst = NULL;
	Mem_Free( buf );
	buf = NULL;
	return true;
}

void idFile_WriteBuffer::Abort()
{
	if( dst != NULL )
	{
		// The relative-name removal API deletes from multiple search roots.
		const idStr path = dst->GetFullPath();
		Unlink();
		fileSystem->CloseFile( dst );
		dst = NULL;
		bool removed = false;
#if defined( _WIN32 )
		int wideErr = 0;
		wchar_t* widePath = FS_ExplicitWidePath( path.c_str(), wideErr );
		if( widePath != NULL )
		{
			removed = DeleteFileW( widePath ) != 0;
			free( widePath );
		}
#else
		removed = remove( path.c_str() ) == 0;
#endif
		common->Warning( removed ? "Aborted incomplete output %s" : "Failed to remove incomplete output %s", path.c_str() );
		failed = true;
	}
	Mem_Free( buf );
	buf = NULL;
	used = 0;
}

void idFile_WriteBuffer::Unlink()
{
	if( previous != NULL )
	{
		previous->next = next;
	}
	else
	{
		liveWriters = next;
	}
	if( next != NULL )
	{
		next->previous = previous;
	}
	previous = next = NULL;
}

void idFile_WriteBuffer::AbortAll()
{
	// Compiler outputs are owned by one thread; this list needs no allocation or lock ( TRACK J, WP-J12c: each thread has
	// its own, so this aborts the calling thread's writers, all of the compiler's ).
	while( liveWriters != NULL )
	{
		liveWriters->Abort();
	}
}
//puncho end


/*
=================
FS_WriteFloatString
=================
*/
int FS_WriteFloatString( char* buf, int bufsize, const char* fmt, va_list argPtr )
{
	// DG: replaced long with int for 64bit compatibility in the whole function
	int i;
	unsigned int u;
	double f;
	char* str;
	int index;
	idStr tmp, format;

	index = 0;

	while( *fmt )
	{
		switch( *fmt )
		{
			case '%':
				format = "";
				format += *fmt++;
				while( ( *fmt >= '0' && *fmt <= '9' ) ||
						*fmt == '.' || *fmt == '-' || *fmt == '+' || *fmt == '#' )
				{
					format += *fmt++;
				}
				format += *fmt;
				switch( *fmt )
				{
					case 'f':
					case 'e':
					case 'E':
					case 'g':
					case 'G':
						f = va_arg( argPtr, double );
						if( format.Length() <= 2 )
						{
							// high precision floating point number without trailing zeros
							sprintf( tmp, "%1.10f", f );
							tmp.StripTrailing( '0' );
							tmp.StripTrailing( '.' );
							index += idStr::snPrintf( buf + index, bufsize - index, "%s", tmp.c_str() );
						}
						else
						{
							index += idStr::snPrintf( buf + index, bufsize - index, format.c_str(), f );
						}
						break;
					case 'd':
					case 'i':
						i = va_arg( argPtr, int );
						index += idStr::snPrintf( buf + index, bufsize - index, format.c_str(), i );
						break;
					case 'u':
						u = va_arg( argPtr, unsigned int );
						index += idStr::snPrintf( buf + index, bufsize - index, format.c_str(), u );
						break;
					case 'o':
						u = va_arg( argPtr, unsigned int );
						index += idStr::snPrintf( buf + index, bufsize - index, format.c_str(), u );
						break;
					case 'x':
						u = va_arg( argPtr, unsigned int );
						index += idStr::snPrintf( buf + index, bufsize - index, format.c_str(), u );
						break;
					case 'X':
						u = va_arg( argPtr, unsigned int );
						index += idStr::snPrintf( buf + index, bufsize - index, format.c_str(), u );
						break;
					case 'c':
						i = va_arg( argPtr, int );
						index += idStr::snPrintf( buf + index, bufsize - index, format.c_str(), ( char ) i );
						break;
					case 's':
						str = va_arg( argPtr, char* );
						index += idStr::snPrintf( buf + index, bufsize - index, format.c_str(), str );
						break;
					case '%':
						index += idStr::snPrintf( buf + index, bufsize - index, "%s", format.c_str() );
						break;
					default:
						common->Error( "FS_WriteFloatString: invalid format %s", format.c_str() );
						break;
				}
				fmt++;
				break;
			case '\\':
				fmt++;
				switch( *fmt )
				{
					case 't':
						index += idStr::snPrintf( buf + index, bufsize - index, "\t" );
						break;
					case 'v':
						index += idStr::snPrintf( buf + index, bufsize - index, "\v" );
						break;
					case 'n':
						index += idStr::snPrintf( buf + index, bufsize - index, "\n" );
						break;
					case '\\':
						index += idStr::snPrintf( buf + index, bufsize - index, "\\" );
						break;
					default:
						common->Error( "FS_WriteFloatString: unknown escape character \'%c\'", *fmt );
						break;
				}
				fmt++;
				break;
			default:
				index += idStr::snPrintf( buf + index, bufsize - index, "%c", *fmt );
				fmt++;
				break;
		}
	}

	return index;
	// DG end
}

/*
=================================================================================

idFile

=================================================================================
*/

/*
=================
idFile::GetName
=================
*/
const char* idFile::GetName() const
{
	return "";
}

/*
=================
idFile::GetFullPath
=================
*/
const char* idFile::GetFullPath() const
{
	return "";
}

/*
=================
idFile::Read
=================
*/
int idFile::Read( void* buffer, int len )
{
	common->FatalError( "idFile::Read: cannot read from idFile" );
	return 0;
}

/*
=================
idFile::Write
=================
*/
int idFile::Write( const void* buffer, int len )
{
	common->FatalError( "idFile::Write: cannot write to idFile" );
	return 0;
}

/*
=================
idFile::Length
=================
*/
int idFile::Length() const
{
	return 0;
}

/*
=================
idFile::Timestamp
=================
*/
ID_TIME_T idFile::Timestamp() const
{
	return 0;
}

/*
=================
idFile::Tell
=================
*/
int idFile::Tell() const
{
	return 0;
}

/*
=================
idFile::ForceFlush
=================
*/
void idFile::ForceFlush()
{
}

/*
=================
idFile::Flush
=================
*/
void idFile::Flush()
{
}

//puncho - TC1: memory/other destinations retain their existing flush behavior.
bool idFile::FlushChecked()
{
	Flush();
	return true;
}

/*
=================
idFile::Seek
=================
*/
int idFile::Seek( long offset, fsOrigin_t origin )
{
	return -1;
}

/*
=================
idFile::Rewind
=================
*/
void idFile::Rewind()
{
	Seek( 0, FS_SEEK_SET );
}

/*
=================
idFile::Printf
=================
*/
int idFile::Printf( const char* fmt, ... )
{
	char buf[MAX_PRINT_MSG];
	int length;
	va_list argptr;

	va_start( argptr, fmt );
	length = idStr::vsnPrintf( buf, sizeof( buf ), fmt, argptr );
	va_end( argptr );

	// so notepad formats the lines correctly
	idStr	work( buf );
	work.Replace( "\n", "\r\n" );

	return Write( work.c_str(), work.Length() );
}

/*
=================
idFile::VPrintf
=================
*/
int idFile::VPrintf( const char* fmt, va_list args )
{
	char buf[MAX_PRINT_MSG];
	int length;

	length = idStr::vsnPrintf( buf, sizeof( buf ), fmt, args );
	if( length < 0 )
	{
		length = sizeof( buf ) - 1;
	}
	return Write( buf, length );
}

/*
=================
idFile::WriteFloatString
=================
*/
int idFile::WriteFloatString( const char* fmt, ... )
{
	char buf[MAX_PRINT_MSG];
	int len;
	va_list argPtr;

	va_start( argPtr, fmt );
	len = FS_WriteFloatString( buf, sizeof( buf ), fmt, argPtr );
	va_end( argPtr );

	return Write( buf, len );
}

/*
 =================
 idFile::ReadInt
 =================
 */
int idFile::ReadInt( int& value )
{
	int result = Read( &value, sizeof( value ) );
	value = LittleLong( value );
	return result;
}

/*
 =================
 idFile::ReadUnsignedInt
 =================
 */
int idFile::ReadUnsignedInt( unsigned int& value )
{
	int result = Read( &value, sizeof( value ) );
	value = LittleLong( value );
	return result;
}

/*
 =================
 idFile::ReadShort
 =================
 */
int idFile::ReadShort( short& value )
{
	int result = Read( &value, sizeof( value ) );
	value = LittleShort( value );
	return result;
}

/*
 =================
 idFile::ReadUnsignedShort
 =================
 */
int idFile::ReadUnsignedShort( unsigned short& value )
{
	int result = Read( &value, sizeof( value ) );
	value = LittleShort( value );
	return result;
}

/*
 =================
 idFile::ReadChar
 =================
 */
int idFile::ReadChar( char& value )
{
	return Read( &value, sizeof( value ) );
}

/*
 =================
 idFile::ReadUnsignedChar
 =================
 */
int idFile::ReadUnsignedChar( unsigned char& value )
{
	return Read( &value, sizeof( value ) );
}

/*
 =================
 idFile::ReadFloat
 =================
 */
int idFile::ReadFloat( float& value )
{
	int result = Read( &value, sizeof( value ) );
	value = LittleFloat( value );
	return result;
}

/*
 =================
 idFile::ReadBool
 =================
 */
int idFile::ReadBool( bool& value )
{
	//puncho - DLE6r2 (AXR2M-1): the read may touch nothing at the end of a file, so an EOF read gives false
	unsigned char c = 0;
	int result = ReadUnsignedChar( c );
	value = c ? true : false;
	return result;
}

/*
 =================
 idFile::ReadString
 =================
 */
int idFile::ReadString( idStr& string )
{
	//puncho - DLE6r2 (AXR2M-1): len may stay uninitialized at the end of a file, so an EOF read gives an empty string
	int len = 0;
	int result = 0;

	ReadInt( len );
	if( len >= 0 )
	{
		string.Fill( ' ', len );
		result = Read( &string[ 0 ], len );
	}
	return result;
}

/*
 =================
 idFile::ReadVec2
 =================
 */
int idFile::ReadVec2( idVec2& vec )
{
	int result = Read( &vec, sizeof( vec ) );
	LittleRevBytes( &vec, sizeof( float ), sizeof( vec ) / sizeof( float ) );
	return result;
}

/*
 =================
 idFile::ReadVec3
 =================
 */
int idFile::ReadVec3( idVec3& vec )
{
	int result = Read( &vec, sizeof( vec ) );
	LittleRevBytes( &vec, sizeof( float ), sizeof( vec ) / sizeof( float ) );
	return result;
}

/*
 =================
 idFile::ReadVec4
 =================
 */
int idFile::ReadVec4( idVec4& vec )
{
	int result = Read( &vec, sizeof( vec ) );
	LittleRevBytes( &vec, sizeof( float ), sizeof( vec ) / sizeof( float ) );
	return result;
}

/*
 =================
 idFile::ReadVec6
 =================
 */
int idFile::ReadVec6( idVec6& vec )
{
	int result = Read( &vec, sizeof( vec ) );
	LittleRevBytes( &vec, sizeof( float ), sizeof( vec ) / sizeof( float ) );
	return result;
}

/*
 =================
 idFile::ReadMat3
 =================
 */
int idFile::ReadMat3( idMat3& mat )
{
	int result = Read( &mat, sizeof( mat ) );
	LittleRevBytes( &mat, sizeof( float ), sizeof( mat ) / sizeof( float ) );
	return result;
}

/*
 =================
 idFile::WriteInt
 =================
 */
int idFile::WriteInt( const int value )
{
	int v = LittleLong( value );
	return Write( &v, sizeof( v ) );
}

/*
 =================
 idFile::WriteUnsignedInt
 =================
 */
int idFile::WriteUnsignedInt( const unsigned int value )
{
	unsigned int v = LittleLong( value );
	return Write( &v, sizeof( v ) );
}

/*
 =================
 idFile::WriteShort
 =================
 */
int idFile::WriteShort( const short value )
{
	short v = LittleShort( value );
	return Write( &v, sizeof( v ) );
}

/*
 =================
 idFile::WriteUnsignedShort
 =================
 */
int idFile::WriteUnsignedShort( const unsigned short value )
{
	unsigned short v = LittleShort( value );
	return Write( &v, sizeof( v ) );
}

/*
 =================
 idFile::WriteChar
 =================
 */
int idFile::WriteChar( const char value )
{
	return Write( &value, sizeof( value ) );
}

/*
 =================
 idFile::WriteUnsignedChar
 =================
 */
int idFile::WriteUnsignedChar( const unsigned char value )
{
	return Write( &value, sizeof( value ) );
}

/*
 =================
 idFile::WriteFloat
 =================
 */
int idFile::WriteFloat( const float value )
{
	float v = LittleFloat( value );
	return Write( &v, sizeof( v ) );
}

/*
 =================
 idFile::WriteBool
 =================
 */
int idFile::WriteBool( const bool value )
{
	unsigned char c = value;
	return WriteUnsignedChar( c );
}

/*
 =================
 idFile::WriteString
 =================
 */
int idFile::WriteString( const char* value )
{
	int len = strlen( value );
	WriteInt( len );
	return Write( value, len );
}

/*
 =================
 idFile::WriteVec2
 =================
 */
int idFile::WriteVec2( const idVec2& vec )
{
	idVec2 v = vec;
	LittleRevBytes( &v, sizeof( float ), sizeof( v ) / sizeof( float ) );
	return Write( &v, sizeof( v ) );
}

/*
 =================
 idFile::WriteVec3
 =================
 */
int idFile::WriteVec3( const idVec3& vec )
{
	idVec3 v = vec;
	LittleRevBytes( &v, sizeof( float ), sizeof( v ) / sizeof( float ) );
	return Write( &v, sizeof( v ) );
}

/*
 =================
 idFile::WriteVec4
 =================
 */
int idFile::WriteVec4( const idVec4& vec )
{
	idVec4 v = vec;
	LittleRevBytes( &v, sizeof( float ), sizeof( v ) / sizeof( float ) );
	return Write( &v, sizeof( v ) );
}

/*
 =================
 idFile::WriteVec6
 =================
 */
int idFile::WriteVec6( const idVec6& vec )
{
	idVec6 v = vec;
	LittleRevBytes( &v, sizeof( float ), sizeof( v ) / sizeof( float ) );
	return Write( &v, sizeof( v ) );
}

/*
 =================
 idFile::WriteMat3
 =================
 */
int idFile::WriteMat3( const idMat3& mat )
{
	idMat3 v = mat;
	LittleRevBytes( &v, sizeof( float ), sizeof( v ) / sizeof( float ) );
	return Write( &v, sizeof( v ) );
}

const byte* idFile::GetMemoryBuffer( int64* outLen ) const
{
	if( outLen != NULL )
	{
		*outLen = 0;
	}
	return NULL;
}

byte* idFile::DetachBuffer( int64* outLen, size_t minAlign )
{
	( void )minAlign;
	if( outLen != NULL )
	{
		*outLen = 0;
	}
	return NULL;
}

bool idFile::SyncChecked()
{
	return FlushChecked();
}

int64 idFile::Length64() const
{
	return ( int64 )Length();
}

int64 idFile::Tell64() const
{
	return ( int64 )Tell();
}

int idFile::Seek64( int64 offset, fsOrigin_t origin )
{
	if( offset < ( int64 )LONG_MIN || offset > ( int64 )LONG_MAX )
	{
		return -1;
	}
	return Seek( ( long )offset, origin );
}

/*
=================================================================================

idFile_Memory

=================================================================================
*/


/*
=================
idFile_Memory::idFile_Memory
=================
*/
idFile_Memory::idFile_Memory()
{
	name = "*unknown*";
	maxSize = 0;
	fileSize = 0;
	allocated = 0;
	allocAlign = 16;
	granularity = 16384;

	mode = ( 1 << FS_WRITE );
	filePtr = NULL;
	curPtr = NULL;
	ownsMemory = true;
	timestamp = 0;	//puncho - OQ-B5
}

/*
=================
idFile_Memory::idFile_Memory
=================
*/
idFile_Memory::idFile_Memory( const char* name )
{
	this->name = name;
	maxSize = 0;
	fileSize = 0;
	allocated = 0;
	allocAlign = 16;
	granularity = 16384;

	mode = ( 1 << FS_WRITE );
	filePtr = NULL;
	curPtr = NULL;
	ownsMemory = true;
	timestamp = 0;	//puncho - OQ-B5
}

/*
=================
idFile_Memory::idFile_Memory
=================
*/
idFile_Memory::idFile_Memory( const char* name, char* data, int length )
{
	this->name = name;
	maxSize = ( length > 0 ) ? ( size_t )length : 0;
	fileSize = 0;
	allocated = maxSize;
	allocAlign = 16;
	granularity = 16384;

	mode = ( 1 << FS_WRITE );
	filePtr = data;
	curPtr = data;
	ownsMemory = false;
	timestamp = 0;	//puncho - OQ-B5
}

/*
=================
idFile_Memory::idFile_Memory
=================
*/
idFile_Memory::idFile_Memory( const char* name, const char* data, int length )
{
	this->name = name;
	maxSize = 0;
	fileSize = ( length > 0 ) ? ( size_t )length : 0;
	allocated = 0;
	allocAlign = 16;
	granularity = 16384;

	mode = ( 1 << FS_READ );
	filePtr = const_cast<char*>( data );
	curPtr = const_cast<char*>( data );
	ownsMemory = false;
	timestamp = 0;	//puncho - OQ-B5
}

/*
=================
idFile_Memory::TakeDataOwnership

this also makes the file read only
=================
*/
void idFile_Memory::TakeDataOwnership( size_t align )
{
	allocAlign = ( align > 0 ) ? align : 16;
	if( filePtr != NULL && fileSize > 0 )
	{
		maxSize = 0;
		mode = ( 1 << FS_READ );
		allocated = fileSize;
		ownsMemory = true;
	}
	else if( fileSize == 0 )
	{
		// P2-1: an empty (0-byte) file read into memory must still be in read mode so binary cache readers
		// see EOF cleanly instead of hitting FatalError("not opened in read mode").
		mode = ( 1 << FS_READ );
	}
}

/*
=================
idFile_Memory::~idFile_Memory
=================
*/
idFile_Memory::~idFile_Memory()
{
	if( filePtr != NULL && ownsMemory )
	{
		Mem_FreeAligned( filePtr );
	}
}

/*
=================
idFile_Memory::Read
=================
*/
int idFile_Memory::Read( void* buffer, int len )
{
	if( !( mode & ( 1 << FS_READ ) ) )
	{
		common->FatalError( "idFile_Memory::Read: %s not opened in read mode", name.c_str() );
		return 0;
	}

	if( len <= 0 || fileSize == 0 || filePtr == NULL || curPtr == NULL )
	{
		return 0;
	}

	const size_t pos = ( size_t )( curPtr - filePtr );
	if( pos >= fileSize )
	{
		return 0;
	}

	const size_t avail = fileSize - pos;
	const size_t toRead = ( ( size_t )len > avail ) ? avail : ( size_t )len;
	memcpy( buffer, curPtr, toRead );
	curPtr += toRead;
	return ( int )toRead;
}

/*
=================
idFile_Memory::Write
=================
*/
idHashTableT< int, int > histogram;
CONSOLE_COMMAND( outputHistogram, "", 0 )
{
	for( int i = 0; i < histogram.Num(); i++ )
	{
		int key;
		histogram.GetIndexKey( i, key );
		int* value = histogram.GetIndex( i );

		idLib::Printf( "%d\t%d\n", key, *value );
	}
}

CONSOLE_COMMAND( clearHistogram, "", 0 )
{
	histogram.Clear();
}

int idFile_Memory::Write( const void* buffer, int len )
{
	if( len <= 0 )
	{
		// ~4% falls into this case for some reason...
		return 0;
	}

	if( !( mode & ( 1 << FS_WRITE ) ) )
	{
		common->FatalError( "idFile_Memory::Write: %s not opened in write mode", name.c_str() );
		return 0;
	}

	const size_t curOffset = ( filePtr != NULL && curPtr != NULL ) ? ( size_t )( curPtr - filePtr ) : 0;
	const size_t writeLen = ( size_t )len;
	if( curOffset > SIZE_MAX - writeLen - 1 )
	{
		common->Error( "idFile_Memory::Write: size overflow" );
		return 0;
	}
	const size_t needed = curOffset + writeLen + 1; // need room for len + NUL terminator
	if( needed > allocated )
	{
		if( maxSize != 0 || ( filePtr != NULL && !ownsMemory ) )
		{
			common->Error( "idFile_Memory::Write: exceeded maximum size %" PRIuSIZE "", maxSize );
			return 0;
		}
		const size_t gran = ( granularity > 0 ) ? ( size_t )granularity : 16384;
		const size_t deficit = needed - allocated;
		const size_t chunks = 1 + ( deficit / gran );
		if( chunks > ( SIZE_MAX - allocated ) / gran )
		{
			common->Error( "idFile_Memory::Write: allocation overflow" );
			return 0;
		}
		const size_t newAllocated = allocated + chunks * gran;
		char* newPtr = ( char* )Mem_AllocAligned( newAllocated, allocAlign, TAG_IDFILE );
		if( newPtr == NULL )
		{
			common->FatalError( "idFile_Memory::Write: out of memory allocating %" PRIuSIZE " bytes", newAllocated );
			return 0;
		}
		if( allocated > 0 && filePtr != NULL )
		{
			memcpy( newPtr, filePtr, allocated );
		}
		if( filePtr != NULL && ownsMemory )
		{
			Mem_FreeAligned( filePtr );
		}
		filePtr = newPtr;
		curPtr = newPtr + curOffset;
		allocated = newAllocated;
		ownsMemory = true;
	}

	memcpy( curPtr, buffer, writeLen );

	//puncho start - OQ-B1: an overwrite after a seek back leaves the length alone. Only a write past the end moves the
	// end and its terminator, and the room test above (len + 1 from curPtr) made space for both. An unmoved end keeps
	// the terminator it has, or has none when SetLength sized the block exactly
	const size_t writeEnd = curOffset + writeLen;
	curPtr += writeLen;
	if( writeEnd > fileSize )
	{
		fileSize = writeEnd;
		filePtr[ fileSize ] = 0; // len + 1
	}
	//puncho end
	return len;
}

/*
=================
idFile_Memory::Length
=================
*/
int idFile_Memory::Length() const
{
	return ( fileSize > ( size_t )INT_MAX ) ? -1 : ( int )fileSize;
}

/*
=================
idFile_Memory::Length64
=================
*/
int64 idFile_Memory::Length64() const
{
	return ( int64 )fileSize;
}

/*
========================
idFile_Memory::SetLength
========================
*/
void idFile_Memory::SetLength( size_t len )
{
	PreAllocate( len );
	fileSize = len;
}

/*
========================
idFile_Memory::PreAllocate
========================
*/
void idFile_Memory::PreAllocate( size_t len )
{
	if( len > allocated )
	{
		if( maxSize != 0 || ( filePtr != NULL && !ownsMemory ) )
		{
			idLib::Error( "idFile_Memory::SetLength: exceeded maximum size %" PRIuSIZE "", maxSize );
			return;
		}
		const size_t curOffset = ( filePtr != NULL && curPtr != NULL ) ? ( size_t )( curPtr - filePtr ) : 0;
		char* newPtr = ( char* )Mem_AllocAligned( len, allocAlign, TAG_IDFILE );
		if( newPtr == NULL )
		{
			idLib::FatalError( "idFile_Memory::PreAllocate: out of memory allocating %" PRIuSIZE " bytes", len );
			return;
		}
		if( allocated > 0 && filePtr != NULL )
		{
			memcpy( newPtr, filePtr, allocated );
		}
		if( filePtr != NULL && ownsMemory )
		{
			Mem_FreeAligned( filePtr );
		}
		filePtr = newPtr;
		curPtr = newPtr + curOffset;
		allocated = len;
		ownsMemory = true;
	}
}

/*
=================
idFile_Memory::Timestamp
=================
*/
ID_TIME_T idFile_Memory::Timestamp() const
{
	return timestamp;	//puncho - OQ-B5: 0 unless SetTimestamp gave the source file's
}

/*
=================
idFile_Memory::Tell
=================
*/
int idFile_Memory::Tell() const
{
	const int64 pos = Tell64();
	return ( pos < 0 || pos > ( int64 )INT_MAX ) ? -1 : ( int )pos;
}

/*
=================
idFile_Memory::Tell64
=================
*/
int64 idFile_Memory::Tell64() const
{
	return ( filePtr != NULL && curPtr != NULL ) ? ( int64 )( curPtr - filePtr ) : 0;
}

/*
=================
idFile_Memory::ForceFlush
=================
*/
void idFile_Memory::ForceFlush()
{
}

/*
=================
idFile_Memory::Flush
=================
*/
void idFile_Memory::Flush()
{
}

/*
=================
idFile_Memory::Seek

  returns zero on success and -1 on failure
=================
*/
int idFile_Memory::Seek( long offset, fsOrigin_t origin )
{
	return Seek64( ( int64 )offset, origin );
}

/*
=================
idFile_Memory::Seek64

  returns zero on success and -1 on failure
=================
*/
int idFile_Memory::Seek64( int64 offset, fsOrigin_t origin )
{
	//puncho start - OQ-B1: the target is computed and clamped as an offset, so curPtr never leaves
	// [filePtr, filePtr + fileSize], not even for the pointer arithmetic
	const int64 cur = Tell64();
	int64 target = 0;
	switch( origin )
	{
		case FS_SEEK_CUR:
		{
			if( ( offset > 0 && cur > INT64_MAX - offset ) || ( offset < 0 && cur < INT64_MIN - offset ) )
			{
				return -1;
			}
			target = cur + offset;
			break;
		}
		case FS_SEEK_END:
		{
			if( offset < 0 && ( int64 )fileSize > INT64_MAX + offset )
			{
				return -1;
			}
			target = ( int64 )fileSize - offset;
			break;
		}
		case FS_SEEK_SET:
		{
			target = offset;
			break;
		}
		default:
		{
			common->FatalError( "idFile_Memory::Seek64: bad origin for %s\n", name.c_str() );
			return -1;
		}
	}
	if( filePtr == NULL )
	{
		if( fileSize == 0 && target == 0 )
		{
			curPtr = NULL;
			return 0;
		}
		return -1;
	}
	if( target < 0 )
	{
		curPtr = filePtr;
		return -1;
	}
	if( target > ( int64 )fileSize )
	{
		curPtr = filePtr + fileSize;
		return -1;
	}
	curPtr = filePtr + target;
	//puncho end
	return 0;
}

/*
=================
idFile_Memory::GetMemoryBuffer
=================
*/
const byte* idFile_Memory::GetMemoryBuffer( int64* outLen ) const
{
	if( outLen != NULL )
	{
		*outLen = ( int64 )fileSize;
	}
	return ( const byte* )filePtr;
}

/*
=================
idFile_Memory::DetachBuffer
=================
*/
byte* idFile_Memory::DetachBuffer( int64* outLen, size_t minAlign )
{
	if( filePtr == NULL || !ownsMemory || allocated == 0 || maxSize != 0 ||
		allocAlign < minAlign ||
		( minAlign != 0 && ( ( uintptr_t )filePtr % minAlign ) != 0 ) )
	{
		if( outLen != NULL )
		{
			*outLen = 0;
		}
		return NULL;
	}

	byte* detached = ( byte* )filePtr;
	if( outLen != NULL )
	{
		*outLen = ( int64 )fileSize;
	}
	filePtr = NULL;
	curPtr = NULL;
	fileSize = 0;
	allocated = 0;
	maxSize = 0;
	allocAlign = 16;
	ownsMemory = false;
	return detached;
}

/*
========================
idFile_Memory::SetMaxLength
========================
*/
void idFile_Memory::SetMaxLength( size_t len )
{
	size_t oldLength = fileSize;

	SetLength( len );

	maxSize = len;
	fileSize = oldLength;
}

/*
=================
idFile_Memory::MakeReadOnly
=================
*/
void idFile_Memory::MakeReadOnly()
{
	mode = ( 1 << FS_READ );
	Rewind();
}

/*
========================
idFile_Memory::MakeWritable
========================
*/
void idFile_Memory::MakeWritable()
{
	mode = ( 1 << FS_WRITE );
	Rewind();
}

/*
=================
idFile_Memory::Clear
=================
*/
void idFile_Memory::Clear( bool freeMemory )
{
	fileSize = 0;
	granularity = 16384;
	if( freeMemory )
	{
		if( filePtr != NULL && ownsMemory )
		{
			Mem_FreeAligned( filePtr );
		}
		allocated = 0;
		maxSize = 0;
		filePtr = NULL;
		curPtr = NULL;
		allocAlign = 16;
		ownsMemory = true;
	}
	else
	{
		curPtr = filePtr;
	}
}

/*
=================
idFile_Memory::SetData
=================
*/
void idFile_Memory::SetData( const char* data, int length )
{
	if( filePtr != NULL && ownsMemory )
	{
		Mem_FreeAligned( filePtr );
	}
	maxSize = 0;
	fileSize = ( length > 0 ) ? ( size_t )length : 0;
	allocated = 0;
	allocAlign = 16;
	granularity = 16384;

	mode = ( 1 << FS_READ );
	filePtr = const_cast<char*>( data );
	curPtr = const_cast<char*>( data );
	ownsMemory = false;
	timestamp = 0;	//puncho - OQ-B5
}

/*
========================
idFile_Memory::TruncateData
========================
*/
void idFile_Memory::TruncateData( size_t len )
{
	if( len > allocated )
	{
		idLib::Error( "idFile_Memory::TruncateData: len (%" PRIuSIZE ") exceeded allocated size (%" PRIuSIZE ")", len, allocated );
	}
	else
	{
		fileSize = len;
	}
}

/*
=================================================================================

idFile_BitMsg

=================================================================================
*/

/*
=================
idFile_BitMsg::idFile_BitMsg
=================
*/
idFile_BitMsg::idFile_BitMsg( idBitMsg& msg )
{
	name = "*unknown*";
	mode = ( 1 << FS_WRITE );
	this->msg = &msg;
}

/*
=================
idFile_BitMsg::idFile_BitMsg
=================
*/
idFile_BitMsg::idFile_BitMsg( const idBitMsg& msg )
{
	name = "*unknown*";
	mode = ( 1 << FS_READ );
	this->msg = const_cast<idBitMsg*>( &msg );
}

/*
=================
idFile_BitMsg::~idFile_BitMsg
=================
*/
idFile_BitMsg::~idFile_BitMsg()
{
}

/*
=================
idFile_BitMsg::Read
=================
*/
int idFile_BitMsg::Read( void* buffer, int len )
{

	if( !( mode & ( 1 << FS_READ ) ) )
	{
		common->FatalError( "idFile_BitMsg::Read: %s not opened in read mode", name.c_str() );
		return 0;
	}

	return msg->ReadData( buffer, len );
}

/*
=================
idFile_BitMsg::Write
=================
*/
int idFile_BitMsg::Write( const void* buffer, int len )
{

	if( !( mode & ( 1 << FS_WRITE ) ) )
	{
		common->FatalError( "idFile_Memory::Write: %s not opened in write mode", name.c_str() );
		return 0;
	}

	msg->WriteData( buffer, len );
	return len;
}

/*
=================
idFile_BitMsg::Length
=================
*/
int idFile_BitMsg::Length() const
{
	return msg->GetSize();
}

/*
=================
idFile_BitMsg::Timestamp
=================
*/
ID_TIME_T idFile_BitMsg::Timestamp() const
{
	return 0;
}

/*
=================
idFile_BitMsg::Tell
=================
*/
int idFile_BitMsg::Tell() const
{
	if( mode == FS_READ )
	{
		return msg->GetReadCount();
	}
	else
	{
		return msg->GetSize();
	}
}

/*
=================
idFile_BitMsg::ForceFlush
=================
*/
void idFile_BitMsg::ForceFlush()
{
}

/*
=================
idFile_BitMsg::Flush
=================
*/
void idFile_BitMsg::Flush()
{
}

/*
=================
idFile_BitMsg::Seek

  returns zero on success and -1 on failure
=================
*/
int idFile_BitMsg::Seek( long offset, fsOrigin_t origin )
{
	return -1;
}


/*
=================================================================================

idFile_Permanent

=================================================================================
*/

/*
=================
idFile_Permanent::idFile_Permanent
=================
*/
idFile_Permanent::idFile_Permanent()
{
	name = "invalid";
	o = NULL;
	mode = 0;
	fileSize = 0;
	curPos = 0;
	handleSync = false;
	writeFailed = false;
}

/*
=================
idFile_Permanent::~idFile_Permanent
=================
*/
idFile_Permanent::~idFile_Permanent()
{
	if( o )
	{
		// RB begin
#if defined(_WIN32)
		CloseHandle( o );
#else
		fclose( o );
#endif
		// RB end
	}
}

/*
=================
idFile_Permanent::Read

Properly handles partial reads
=================
*/
int idFile_Permanent::Read( void* buffer, int len )
{
	int		block, remaining;
	int		read;
	byte* 	buf;
	int		tries;

	if( len <= 0 )
	{
		return 0;
	}

	if( !( mode & ( 1 << FS_READ ) ) )
	{
		common->FatalError( "idFile_Permanent::Read: %s not opened in read mode", name.c_str() );
		return 0;
	}

	if( !o )
	{
		return 0;
	}

	buf = ( byte* )buffer;

	// the leaf of every file read, so the thread twin and its time count here even inside ReadFromBGL
	const bool timed = loadSpanTiming.load( std::memory_order_relaxed );
	remaining = len;
	tries = 0;
	while( remaining )
	{
		block = remaining;

		const uint64 readStart = timed ? Sys_Microseconds() : 0;
		// RB begin
#if defined(_WIN32)
		DWORD bytesRead = 0;
		if( !ReadFile( o, buf, block, &bytesRead, NULL ) )
		{
			idLib::Warning( "idFile_Permanent::Read failed with %lu from %s", ( unsigned long )GetLastError(), name.c_str() );
			if( timed )
			{
				fileThreadReadUs += Sys_Microseconds() - readStart;
			}
			return len - remaining;
		}
		read = ( int )bytesRead;
#else
		read = ( int )fread( buf, 1, ( size_t )block, o );
#endif
		// RB end
		if( timed )
		{
			fileThreadReadUs += Sys_Microseconds() - readStart;
		}

		if( read == 0 )
		{
			// we might have been trying to read from a CD, which
			// sometimes returns a 0 read on windows
			if( !tries )
			{
				tries = 1;
			}
			else
			{
				return len - remaining;
			}
		}

		if( read == -1 )
		{
			common->FatalError( "idFile_Permanent::Read: -1 bytes read from %s", name.c_str() );
		}

		// inside ReadFromBGL fileReadBytes counts at the idFile_InnerResource, not here; the thread twin counts here
		if( !fileReadContainer && read > 0 )
		{
			fileReadBytes.Add( read );
		}
		if( timed && read > 0 )
		{
			fileThreadReadBytes += read;
		}
		if( read > 0 )
		{
			curPos += read;
		}
		remaining -= read;
		buf += read;
	}
	return len;
}

/*
=================
idFile_Permanent::Write

Properly handles partial writes
=================
*/
int idFile_Permanent::Write( const void* buffer, int len )
{
	int		block, remaining;
	int		written;
	byte* 	buf;
	int		tries;

	if( len <= 0 )
	{
		return 0;
	}

	if( !( mode & ( 1 << FS_WRITE ) ) )
	{
		common->FatalError( "idFile_Permanent::Write: %s not opened in write mode", name.c_str() );
		return 0;
	}

	if( !o )
	{
		return 0;
	}

	buf = ( byte* )buffer;

	// Chillax
	if( buf == NULL )
	{
		common->Printf( "idFile_Permanent::Write: buffer is null, 0 bytes written to %s\n", name.c_str() );
		return 0;
	}

	remaining = len;
	tries = 0;
	while( remaining )
	{
		block = remaining;

		// RB begin
#if defined(_WIN32)
		DWORD bytesWritten = 0;
		if( !WriteFile( o, buf, block, &bytesWritten, NULL ) )
		{
			writeFailed = true;
			idLib::Warning( "idFile_Permanent::Write failed with %lu to %s", ( unsigned long )GetLastError(), name.c_str() );
			return len - remaining;
		}
		written = ( int )bytesWritten;
#else
		written = ( int )fwrite( buf, 1, ( size_t )block, o );
#endif
		// RB end

		if( written == 0 )
		{
			if( !tries )
			{
				tries = 1;
			}
			else
			{
				writeFailed = true;
				common->Printf( "idFile_Permanent::Write: 0 bytes written to %s\n", name.c_str() );
				return len - remaining;
			}
		}

		if( written == -1 )
		{
			writeFailed = true;
			common->Printf( "idFile_Permanent::Write: -1 bytes written to %s\n", name.c_str() );
			return len - remaining;
		}

#if !defined( _WIN32 )
		if( ( mode & ( 1 << FS_APPEND ) ) != 0 )
		{
			curPos = fileSize;
		}
#endif
		remaining -= written;
		buf += written;
		curPos += written;
		if( curPos > fileSize )
		{
			fileSize = curPos;
		}
	}
	if( handleSync )
	{
		Flush();
	}
	return len;
}

/*
=================
idFile_Permanent::ForceFlush
=================
*/
void idFile_Permanent::ForceFlush()
{
	// RB begin
#if defined(_WIN32)
	if( o != NULL )
	{
		FlushFileBuffers( o );
	}
#else
	if( o != NULL )
	{
		fflush( o );
	}
	handleSync = true;
#endif
	// RB end
}

/*
=================
idFile_Permanent::Flush
=================
*/
void idFile_Permanent::Flush()
{
	// RB begin
#if defined(_WIN32)
	if( o != NULL )
	{
		FlushFileBuffers( o );
	}
#else
	if( o != NULL )
	{
		fflush( o );
	}
#endif
	// RB end
}

//puncho - TC1: fwrite acceptance is not completion until stdio has drained.
bool idFile_Permanent::FlushChecked()
{
#if defined( _WIN32 )
	// WriteFile is already unbuffered at this layer. Do not add FlushFileBuffers.
	return o != NULL && !writeFailed;
#else
	return o != NULL && !writeFailed && fflush( o ) == 0 && ferror( o ) == 0;
#endif
}

bool idFile_Permanent::SyncChecked()
{
#if defined( _WIN32 )
	return o != NULL && !writeFailed && FlushFileBuffers( o ) != 0;
#else
	return o != NULL && !writeFailed && fflush( o ) == 0 && ferror( o ) == 0 && fsync( fileno( o ) ) == 0;
#endif
}

/*
=================
idFile_Permanent::Tell
=================
*/
int idFile_Permanent::Tell() const
{
	const int64 pos = Tell64();
	return ( pos < 0 || pos > ( int64 )INT_MAX ) ? -1 : ( int )pos;
}

/*
=================
idFile_Permanent::Tell64
=================
*/
int64 idFile_Permanent::Tell64() const
{
#if defined( _WIN32 )
	if( o == NULL )
	{
		return -1;
	}
	LARGE_INTEGER zero = {};
	LARGE_INTEGER pos = {};
	return SetFilePointerEx( o, zero, &pos, FILE_CURRENT ) ? ( int64 )pos.QuadPart : -1;
#else
	if( o == NULL )
	{
		return -1;
	}
	static_assert( sizeof( off_t ) == 8, "64-bit off_t required" );
	return ( int64 )ftello( o );
#endif
}

/*
================
idFile_Permanent::Length
================
*/
int idFile_Permanent::Length() const
{
	return ( fileSize < 0 || fileSize > ( int64 )INT_MAX ) ? -1 : ( int )fileSize;
}

/*
================
idFile_Permanent::Length64
================
*/
int64 idFile_Permanent::Length64() const
{
	return fileSize;
}

/*
================
idFile_Permanent::Timestamp
================
*/
ID_TIME_T idFile_Permanent::Timestamp() const
{
	ID_TIME_T ts = Sys_FileTimeStamp( o );
	return ts;
}

/*
=================
idFile_Permanent::Seek

  returns zero on success and -1 on failure
=================
*/
int idFile_Permanent::Seek( long offset, fsOrigin_t origin )
{
	return Seek64( ( int64 )offset, origin );
}

/*
=================
idFile_Permanent::Seek64

  returns zero on success and -1 on failure
=================
*/
int idFile_Permanent::Seek64( int64 offset, fsOrigin_t origin )
{
	if( o == NULL )
	{
		return -1;
	}
#if defined( _WIN32 )
	DWORD moveMethod = FILE_CURRENT;
	switch( origin )
	{
		case FS_SEEK_CUR:
			moveMethod = FILE_CURRENT;
			break;
		case FS_SEEK_END:
			moveMethod = FILE_END;
			break;
		case FS_SEEK_SET:
			moveMethod = FILE_BEGIN;
			break;
		default:
			common->FatalError( "idFile_Permanent::Seek64: bad origin for %s\n", name.c_str() );
			return -1;
	}
	LARGE_INTEGER dist;
	dist.QuadPart = offset;
	LARGE_INTEGER newPos = {};
	if( !SetFilePointerEx( o, dist, &newPos, moveMethod ) )
	{
		return -1;
	}
	curPos = ( int64 )newPos.QuadPart;
	return 0;
#else
	static_assert( sizeof( off_t ) == 8, "64-bit off_t required" );
	int _origin = SEEK_CUR;
	switch( origin )
	{
		case FS_SEEK_CUR:
			_origin = SEEK_CUR;
			break;
		case FS_SEEK_END:
			_origin = SEEK_END;
			break;
		case FS_SEEK_SET:
			_origin = SEEK_SET;
			break;
		default:
			common->FatalError( "idFile_Permanent::Seek64: bad origin for %s\n", name.c_str() );
			return -1;
	}
	if( fseeko( o, ( off_t )offset, _origin ) != 0 )
	{
		return -1;
	}
	const int64 pos = idFile_Permanent::Tell64();
	if( pos >= 0 )
	{
		curPos = pos;
	}
	return 0;
#endif
}

#if 1
/*
=================================================================================

idFile_Cached

=================================================================================
*/

/*
=================
idFile_Cached::idFile_Cached
=================
*/
idFile_Cached::idFile_Cached() : idFile_Permanent()
{
	internalFilePos = 0;
	bufferedStartOffset = 0;
	bufferedEndOffset = 0;
	buffered = NULL;
}

/*
=================
idFile_Cached::~idFile_Cached
=================
*/
idFile_Cached::~idFile_Cached()
{
	Mem_Free( buffered );
}

/*
=================
idFile_ReadBuffered::BufferData

Buffer a section of the file
=================
*/
void idFile_Cached::CacheData( uint64 offset, uint64 length )
{
	Mem_Free( buffered );
	buffered = NULL;
	bufferedStartOffset = 0;
	bufferedEndOffset = 0;
	if( length == 0 || length > ( uint64 )INT_MAX || offset > ( uint64 )INT64_MAX - length )
	{
		return;
	}
	byte* tmp = ( byte* )Mem_Alloc( ( size_t )length, TAG_RESOURCE );
	if( tmp == NULL )
	{
		return;
	}
	const int64 savedPos = idFile_Permanent::Tell64();
	const bool ok = ( idFile_Permanent::Seek64( ( int64 )offset, FS_SEEK_SET ) == 0 ) &&
					( idFile_Permanent::Read( tmp, ( int )length ) == ( int )length );
	if( savedPos >= 0 )
	{
		idFile_Permanent::Seek64( savedPos, FS_SEEK_SET );
	}
	if( !ok )
	{
		Mem_Free( tmp );
		return;
	}
	buffered = tmp;
	bufferedStartOffset = offset;
	bufferedEndOffset = offset + length;
}

/*
=================
idFile_ReadBuffered::Read

=================
*/
int idFile_Cached::Read( void* buffer, int len )
{
	if( len <= 0 )
	{
		return 0;
	}
	if( buffered != NULL &&
		internalFilePos >= bufferedStartOffset &&
		internalFilePos <= bufferedEndOffset &&
		( uint64 )len <= bufferedEndOffset - internalFilePos )
	{
		// this is in the buffer
		memcpy( buffer, ( void* )&buffered[ internalFilePos - bufferedStartOffset ], ( size_t )len );
		internalFilePos += ( uint64 )len;
		return len;
	}
	if( idFile_Permanent::Tell64() != ( int64 )internalFilePos )
	{
		if( idFile_Permanent::Seek64( ( int64 )internalFilePos, FS_SEEK_SET ) != 0 )
		{
			return 0;
		}
	}
	int read = idFile_Permanent::Read( buffer, len );
	if( read > 0 )
	{
		internalFilePos += ( uint64 )read;
	}
	return read;
}

/*
=================
idFile_Cached::Tell
=================
*/
int idFile_Cached::Tell() const
{
	return ( internalFilePos > ( uint64 )INT_MAX ) ? -1 : ( int )internalFilePos;
}

/*
=================
idFile_Cached::Tell64
=================
*/
int64 idFile_Cached::Tell64() const
{
	return ( int64 )internalFilePos;
}

/*
=================
idFile_Cached::Seek

  returns zero on success and -1 on failure
=================
*/
int idFile_Cached::Seek( long offset, fsOrigin_t origin )
{
	return Seek64( ( int64 )offset, origin );
}

/*
=================
idFile_Cached::Seek64

  returns zero on success and -1 on failure
=================
*/
int idFile_Cached::Seek64( int64 offset, fsOrigin_t origin )
{
	int64 target = offset;
	fsOrigin_t effOrigin = origin;
	if( origin == FS_SEEK_CUR )
	{
		if( ( offset > 0 && internalFilePos > ( uint64 )INT64_MAX - ( uint64 )offset ) ||
			( offset < 0 && ( uint64 )( -( offset + 1 ) ) + 1ULL > internalFilePos ) )
		{
			return -1;
		}
		target = ( int64 )internalFilePos + offset;
		effOrigin = FS_SEEK_SET;
	}
	if( effOrigin == FS_SEEK_SET && buffered != NULL && target >= 0 &&
		( uint64 )target >= bufferedStartOffset && ( uint64 )target <= bufferedEndOffset )
	{
		// don't do anything to the actual file ptr, just update our internal position
		internalFilePos = ( uint64 )target;
		return 0;
	}

	const int retVal = idFile_Permanent::Seek64( target, effOrigin );
	if( retVal == 0 )
	{
		const int64 pos = idFile_Permanent::Tell64();
		if( pos >= 0 )
		{
			internalFilePos = ( uint64 )pos;
		}
	}
	return retVal;
}
#endif

/*
=================================================================================

idFile_InZip

=================================================================================
*/

/*
=================
idFile_InZip::idFile_InZip
=================
*/
idFile_InZip::idFile_InZip()
{
	name = "invalid";
	zipFilePos = 0;
	fileSize = 0;
	memset( &z, 0, sizeof( z ) );
	timestamp = 0;	//puncho - OQ-B5
}

/*
=================
idFile_InZip::~idFile_InZip
=================
*/
idFile_InZip::~idFile_InZip()
{
	unzCloseCurrentFile( z );
	unzClose( z );
}

/*
=================
idFile_InZip::Read

Properly handles partial reads
=================
*/
int idFile_InZip::Read( void* buffer, int len )
{
	// a leaf too (a .resources opened from a .pk4 is read through here), and its time includes the inflate CPU
	const bool timed = loadSpanTiming.load( std::memory_order_relaxed );
	const uint64 readStart = timed ? Sys_Microseconds() : 0;
	int l = unzReadCurrentFile( z, buffer, len );
	if( timed )
	{
		fileThreadReadUs += Sys_Microseconds() - readStart;
	}
	if( l > 0 )
	{
		fileReadBytes.Add( l );
		if( timed )
		{
			fileThreadReadBytes += l;
		}
	}
	return l;
}

/*
=================
idFile_InZip::Write
=================
*/
int idFile_InZip::Write( const void* buffer, int len )
{
	common->FatalError( "idFile_InZip::Write: cannot write to the zipped file %s", name.c_str() );
	return 0;
}

/*
=================
idFile_InZip::ForceFlush
=================
*/
void idFile_InZip::ForceFlush()
{
	common->FatalError( "idFile_InZip::ForceFlush: cannot flush the zipped file %s", name.c_str() );
}

/*
=================
idFile_InZip::Flush
=================
*/
void idFile_InZip::Flush()
{
	common->FatalError( "idFile_InZip::Flush: cannot flush the zipped file %s", name.c_str() );
}

/*
=================
idFile_InZip::Tell
=================
*/
int idFile_InZip::Tell() const
{
	// DG: make sure the value fits into an int
	// it's a long after all, and there'S also unztell64 that returns ZPOS64_T
	// OTOH idFile in general seems to assume file-length <= INT_MAX so it may be ok..
	z_off_t ret = unztell( z );
	assert( ret <= INT_MAX );
	return ret;
	// DG end
}

/*
================
idFile_InZip::Length
================
*/
int idFile_InZip::Length() const
{
	return fileSize;
}

/*
================
idFile_InZip::Timestamp
================
*/
ID_TIME_T idFile_InZip::Timestamp() const
{
	return timestamp;	//puncho - OQ-B5: was 0, so no cache built from a .pk4 file ever went stale
}

/*
=================
idFile_InZip::Seek

  returns zero on success and -1 on failure
=================
*/
#define ZIP_SEEK_BUF_SIZE	(1<<15)

int idFile_InZip::Seek( long offset, fsOrigin_t origin )
{
	int res, i;
	char* buf;

	switch( origin )
	{
		case FS_SEEK_END:
		{
			offset = fileSize - offset;
		}
		// FALLTHROUGH
		case FS_SEEK_SET:
		{
			// set the file position in the zip file (also sets the current file info)
			// DG use standard unzip.h function instead of custom one (not needed anymore with minizip 1.1)
			unzSetOffset64( z, zipFilePos );
			unzOpenCurrentFile( z );
			if( offset <= 0 )
			{
				return 0;
			}
		}
		// FALLTHROUGH
		case FS_SEEK_CUR:
		{
			//puncho - P2b.0.4b: inflating to skip is read time for the spans; no bytes reach the caller, so none count
			const bool timed = loadSpanTiming.load( std::memory_order_relaxed );
			const uint64 seekStart = timed ? Sys_Microseconds() : 0;
			buf = ( char* ) _alloca16( ZIP_SEEK_BUF_SIZE );
			for( i = 0; i < ( offset - ZIP_SEEK_BUF_SIZE ); i += ZIP_SEEK_BUF_SIZE )
			{
				res = unzReadCurrentFile( z, buf, ZIP_SEEK_BUF_SIZE );
				if( res < ZIP_SEEK_BUF_SIZE )
				{
					if( timed )
					{
						fileThreadReadUs += Sys_Microseconds() - seekStart;
					}
					return -1;
				}
			}
			res = i + unzReadCurrentFile( z, buf, offset - i );
			if( timed )
			{
				fileThreadReadUs += Sys_Microseconds() - seekStart;
			}
			return ( res == offset ) ? 0 : -1;
		}
		default:
		{
			common->FatalError( "idFile_InZip::Seek: bad origin for %s\n", name.c_str() );
			break;
		}
	}
	return -1;
}

/*
=================================================================================

idFile_InnerResource

=================================================================================
*/

/*
=================
idFile_InnerResource::idFile_InnerResource
=================
*/
idFile_InnerResource::idFile_InnerResource( const char* _name, const idPositionedFile* posFile, int64 _offset, int64 _len )
{
	name = _name;
	offset = _offset;
	length = _len;
	positionedFile = posFile;
	internalFilePos = 0;
}

/*
=================
idFile_InnerResource::~idFile_InnerResource
=================
*/
idFile_InnerResource::~idFile_InnerResource()
{
}

/*
=================
idFile_InnerResource::Read

Properly handles partial reads
=================
*/
int idFile_InnerResource::Read( void* buffer, int len )
{
	if( positionedFile == NULL || !positionedFile->IsOpen() || len <= 0 || internalFilePos < 0 || internalFilePos >= length )
	{
		return 0;
	}

	const int64 avail = length - internalFilePos;
	const int want = ( int )Min<int64>( ( int64 )len, avail );
	if( want <= 0 )
	{
		return 0;
	}

	const int64 got = positionedFile->ReadAt( ( uint64 )( offset + internalFilePos ), buffer, ( size_t )want, true );
	if( got <= 0 )
	{
		return 0;
	}
	internalFilePos += got;
	return ( int )got;
}

/*
=================
idFile_InnerResource::Length
=================
*/
int idFile_InnerResource::Length() const
{
	return ( length < 0 || length > ( int64 )INT_MAX ) ? -1 : ( int )length;
}

/*
=================
idFile_InnerResource::Length64
=================
*/
int64 idFile_InnerResource::Length64() const
{
	return length;
}

/*
=================
idFile_InnerResource::Tell
=================
*/
int idFile_InnerResource::Tell() const
{
	return ( internalFilePos < 0 || internalFilePos > ( int64 )INT_MAX ) ? -1 : ( int )internalFilePos;
}

/*
=================
idFile_InnerResource::Tell64
=================
*/
int64 idFile_InnerResource::Tell64() const
{
	return internalFilePos;
}

/*
=================
idFile_InnerResource::Seek

  returns zero on success and -1 on failure
=================
*/
int idFile_InnerResource::Seek( long seekOffset, fsOrigin_t origin )
{
	return Seek64( ( int64 )seekOffset, origin );
}

/*
=================
idFile_InnerResource::Seek64

  returns zero on success and -1 on failure
=================
*/
int idFile_InnerResource::Seek64( int64 seekOffset, fsOrigin_t origin )
{
	int64 target = 0;
	switch( origin )
	{
		case FS_SEEK_END:
		{
			if( seekOffset < 0 || seekOffset > length )
			{
				return -1;
			}
			target = length - seekOffset;
			break;
		}
		case FS_SEEK_SET:
		{
			if( seekOffset < 0 || seekOffset > length )
			{
				return -1;
			}
			target = seekOffset;
			break;
		}
		case FS_SEEK_CUR:
		{
			if( seekOffset < -internalFilePos || seekOffset > length - internalFilePos )
			{
				return -1;
			}
			target = internalFilePos + seekOffset;
			break;
		}
		default:
		{
			common->FatalError( "idFile_InnerResource::Seek64: bad origin for %s\n", name.c_str() );
			return -1;
		}
	}
	internalFilePos = target;
	return 0;
}

/*
================================================================================================

idFileLocal

================================================================================================
*/

/*
========================
idFileLocal::~idFileLocal

Destructor that will destroy (close) the managed file when this wrapper class goes out of scope.
========================
*/
idFileLocal::~idFileLocal()
{
	if( file != NULL )
	{
		delete file;
		file = NULL;
	}
}

static const char* testEndianNessFilename = "temp.bin";
struct testEndianNess_t
{
	testEndianNess_t()
	{
		a = 0x12345678;
		b = 0x12345678;
		c = 3.0f;
		d = -4.0f;
		e = "test";
		f = idVec3( 1.0f, 2.0f, -3.0f );
		g = false;
		h = true;
		for( int index = 0; index < sizeof( i ); index++ )
		{
			i[index] = 0x37;
		}
	}
	bool operator==( testEndianNess_t& test ) const
	{
		return a == test.a &&
			   b == test.b &&
			   c == test.c &&
			   d == test.d &&
			   e == test.e &&
			   f == test.f &&
			   g == test.g &&
			   h == test.h &&
			   ( memcmp( i, test.i, sizeof( i ) ) == 0 );
	}
	int				a;
	unsigned int	b;
	float			c;
	float			d;
	idStr			e;
	idVec3			f;
	bool			g;
	bool			h;
	byte			i[10];
};
CONSOLE_COMMAND( testEndianNessWrite, "Tests the read/write compatibility between platforms", 0 )
{
	idFileLocal file( fileSystem->OpenFileWrite( testEndianNessFilename ) );
	if( file == NULL )
	{
		idLib::Printf( "Couldn't open the %s testfile.\n", testEndianNessFilename );
		return;
	}

	testEndianNess_t testData;

	file->WriteBig( testData.a );
	file->WriteBig( testData.b );
	file->WriteFloat( testData.c );
	file->WriteFloat( testData.d );
	file->WriteString( testData.e );
	file->WriteVec3( testData.f );
	file->WriteBig( testData.g );
	file->WriteBig( testData.h );
	file->Write( testData.i, sizeof( testData.i ) / sizeof( testData.i[0] ) );
}

CONSOLE_COMMAND( testEndianNessRead, "Tests the read/write compatibility between platforms", 0 )
{
	idFileLocal file( fileSystem->OpenFileRead( testEndianNessFilename ) );
	if( file == NULL )
	{
		idLib::Printf( "Couldn't find the %s testfile.\n", testEndianNessFilename );
		return;
	}

	testEndianNess_t srcData;
	testEndianNess_t testData;

	memset( &testData, 0, sizeof( testData ) );

	file->ReadBig( testData.a );
	file->ReadBig( testData.b );
	file->ReadFloat( testData.c );
	file->ReadFloat( testData.d );
	file->ReadString( testData.e );
	file->ReadVec3( testData.f );
	file->ReadBig( testData.g );
	file->ReadBig( testData.h );
	file->Read( testData.i, sizeof( testData.i ) / sizeof( testData.i[0] ) );

	assert( srcData == testData );
}

CONSOLE_COMMAND( testEndianNessReset, "Tests the read/write compatibility between platforms", 0 )
{
	fileSystem->RemoveFile( testEndianNessFilename );
}

// RB
CONSOLE_COMMAND( testListFiles, "Tests the list files function", 0 )
{
	if( args.Argc() < 2 )
	{
		common->Printf( "Usage: testListFiles [extensions] <folder>\n" );
		return;
	}

	idStr extensionList;
	if( args.Argc() > 2 )
	{
		extensionList = args.Argv( args.Argc() - 2 );
	}

	idStr folderName = args.Argv( args.Argc() - 1 );
	idFileList* files = fileSystem->ListFilesTree( folderName, extensionList, true );

	idStrList list = files->GetList();
	for( int i = 0; i < files->GetNumFiles(); i++ )
	{
		idStr filename = list[i];

		idLib::Printf( "%s\n", filename.c_str() );
	}

	fileSystem->FreeFileList( files );
}

/*
========================
CacheFile_ReadString
========================
*/
bool CacheFile_ReadString( idFile* file, idStr& out, int maxLength )
{
	int length = 0;
	out.Clear();
	if( CacheFile_BytesLeft( file ) < ( int64 )sizeof( length ) || file->ReadInt( length ) != sizeof( length ) )
	{
		return false;
	}
	if( length < 0 || length > maxLength || length > CacheFile_BytesLeft( file ) )
	{
		return false;
	}
	if( length > 0 )
	{
		out.Fill( ' ', length );
		if( file->Read( &out[ 0 ], length ) != length )
		{
			out.Clear();
			return false;
		}
	}
	return true;
}
