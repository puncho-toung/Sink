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


#include "../Game_local.h"
#include "StreamTrace.h"	//puncho - stream-trace (P1-A1c)

/*
Save game related helper classes.

Save games are implemented in two classes, idSaveGame and idRestoreGame, that implement write/read functions for
common types.  They're passed in to each entity and object for them to archive themselves.  Each class
implements save/restore functions for it's own data.  When restoring, all the objects are instantiated,
then the restore function is called on each, superclass first, then subclasses.

Pointers are restored by saving out an object index for each unique object pointer and adding them to a list of
objects that are to be saved.  Restore instantiates all the objects in the list before calling the Restore function
on each object so that the pointers returned are valid.  No object's restore function should rely on any other objects
being fully instantiated until after the restore process is complete.  Post restore fixup should be done by posting
events with 0 delay.

The savegame header will have the Game Name, Version, Map Name, and Player Persistent Info.

Changes in version make savegames incompatible, and the game will start from the beginning of the level with
the player's persistent info.

Changes to classes that don't need to break compatibilty can use the build number as the savegame version.
Later versions are responsible for restoring from previous versions by ignoring any unused data and initializing
variables that weren't in previous versions with safe information.

At the head of the save game is enough information to restore the player to the beginning of the level should the
file be unloadable in some way (for example, due to script changes).
*/

//puncho start - stream-trace (P1-A1c, MP-A1 tier 1): an armed idStreamTrace (StreamTrace.h) records each primitive below
// once its bytes moved, behind one pointer test. A primitive that used to go through another (a string's table
// offset, an object index, a winding's point count) now writes or reads that int with file->WriteBig / ReadBig itself,
// the same bytes, so it is one entry. A struct writer opens its scope with EnterStruct and calls itself to run its
// body inside it; a class level's Save or Restore gets its scope in CallSave_r / CallRestore_r
//puncho end

//puncho - P2b.1.10k: test scaffolding for the refusal's gate, so not in a retail build
#if !defined( ID_RETAIL )
static idCVar g_testSaveOverflow( "g_testSaveOverflow", "0", CVAR_GAME | CVAR_CHEAT, "plants into each save, last in its stream: strings = a 5 MiB string table, stream = incompressible bytes ending the compressed stream half a block past 4 MiB, 0 = nothing" );
#endif

/*
================
idSaveGame::idSaveGame()
================
*/
idSaveGame::idSaveGame( idFile* savefile, idFile* stringTableFile, int saveVersion, bool allowWriteBufIn )
{
	//compressor = idCompressor::AllocLZW();
	//compressor->Init( savefile, true, 8 );
	//file = compressor;
	//puncho - P2b.1.10k: the stream goes through the counter
	counter.file = savefile;
	file = &counter;
	stringFile = stringTableFile;
#if defined( USE_SOUND_MIXER )
	//puncho - DL3r (R-DL-5): saveVersion is the wire (CurrentSaveWire); Save code compares its decoded base
	wire = saveVersion;
	taggedRecords = SaveWire_TaggedRecords( saveVersion );
	version = taggedRecords ? ( saveVersion & SAVE_WIRE_BASE_MASK ) : saveVersion;
#else
	version = saveVersion;
#endif
	objectBytes = 0;	//puncho - P2b.1.10k
	writeBufUsed = 0;
	allowWriteBuf = allowWriteBufIn;
	useWriteBuf = false;

	// Put NULL at the start of the list so we can skip over it.
	objects.Clear();
	objects.SetGranularity( 1024 );	//puncho - E-R4-6 (L-D1; Opus reviewer B): 16 a step made 2,000 copies at 32,000 entities
	objects.Append( NULL );
	//puncho - E-R4-6 (L-D1): 16,384 buckets, about two objects a bucket at 32,000 entities; the NULL is not hashed
	objectHash.Clear( 16384, 16384 );
	// the strings alike: at the default 1,024 buckets every WriteString compared its way down a chain of tens of strings
	stringHash.Clear( 65536, 65536 );
	stringTable.SetGranularity( 2048 );

	//puncho start - stream-trace (P1-A1c, K1): an armed trace sees every byte from here on
	streamTrace = idStreamTrace::armed;
	if( streamTrace != NULL )
	{
		file = streamTrace->Attach( &counter );	//puncho - P2b.1.10k: in front of the counter, which dies with this save; the checker's trace.Finish() lets go of it
	}
	//puncho end
#if !defined( ID_RETAIL )	//puncho - dev guard (P2b.1.10k): g_testSaveOverflow stream keeps the stream's bytes to size its plant
	if( idStr::Icmp( g_testSaveOverflow.GetString(), "stream" ) == 0 )
	{
		counter.capture = &testStream;
	}
#endif

	// Inline 32 KiB write buffer eliminates per-primitive virtual dispatch for real gameplay save streams
	// when neither tracing, capture, nor g_flushSave is active.
	// Plain idFile_Memory unit tests (e.g. recordTestMixed) pass allowWriteBuf=false so saveFile.Length() stays unbuffered.
	useWriteBuf = ( allowWriteBuf && streamTrace == NULL && counter.capture == NULL && !g_flushSave.GetBool() );
}

/*
================
idSaveGame::~idSaveGame()
================
*/
idSaveGame::~idSaveGame()
{
	// Do not call Close() or FlushWriteBuf() here: both normal callers invoke Close() explicitly,
	// and unwinding after common->Error() -> Stop() -> MapClear(true) has already freed objects[].
}

/*
================
idSaveGame::FlushWriteBuf
================
*/
void idSaveGame::FlushWriteBuf()
{
	if( writeBufUsed > 0 )
	{
		counter.file->Write( writeBuf, writeBufUsed );
		writeBufUsed = 0;
	}
}

/*
================
idSaveGame::WriteBuffered
================
*/
void idSaveGame::WriteBuffered( const void* buffer, int len )
{
	if( len <= 0 )
	{
		return;
	}
	if( !useWriteBuf || streamTrace != NULL || counter.capture != NULL )
	{
		if( writeBufUsed > 0 )
		{
			FlushWriteBuf();
		}
		file->Write( buffer, len );
		return;
	}

	counter.count += len;
	if( len <= WRITE_BUF_SIZE - writeBufUsed )
	{
		memcpy( writeBuf + writeBufUsed, buffer, ( size_t )len );
		writeBufUsed += len;
		return;
	}

	FlushWriteBuf();
	if( len < WRITE_BUF_SIZE )
	{
		memcpy( writeBuf, buffer, ( size_t )len );
		writeBufUsed = len;
	}
	else
	{
		counter.file->Write( buffer, len );
	}
}

/*
================
idSaveGame::Close

False past MIN_SAVEGAME_SIZE_BYTES or MAX_SAVEGAME_STRING_TABLE_SIZE: the save is refused, with every byte written. The stream's
Length() is the compressed bytes of the blocks flushed so far, so idCommonLocal::SaveGame tests it again after Finish.
================
*/
bool idSaveGame::Close()
{
	WriteSoundCommands();

	// read trace models
	BeginTraceScope( "<tracemodels>" );	//puncho - stream-trace (P1-A1c, K1)
	idClipModel::SaveTraceModels( this );
	EndTraceScope();	//puncho - stream-trace

	const int objectStart = counter.count;	//puncho - P2b.1.10k
	for( int i = 1; i < objects.Num(); i++ )
	{
		//puncho start - stream-trace (P1-A1c, K1): the object index of the scopes its Save chain opens
		if( streamTrace != NULL )
		{
			streamTrace->SetObject( i );
		}
		//puncho end
		CallSave_r( objects[ i ]->GetType(), objects[ i ] );
	}
	objectBytes = counter.count - objectStart;	//puncho - P2b.1.10k

	// WP-RR11: optional backward-compatible dword-RLE world-splat chunk (0 bytes emitted when 0 splats!)
	if( gameRenderWorld != NULL && gameRenderWorld->HasAnyWorldSplats() )
	{
		idList<byte> splatChunk;
		splatChunk.SetGranularity( 16384 );
		gameRenderWorld->SerializeWorldSplatsRLE( splatChunk );
		if( splatChunk.Num() > 0 )
		{
			if( streamTrace != NULL )
			{
				streamTrace->SetObject( -1 );
			}
			BeginTraceScope( "<worldsplats>" );
			static const char kSplatMagic[4] = { 'W', 'S', 'P', 'L' };
			Write( kSplatMagic, 4 );
			WriteInt( 1 );
			WriteInt( splatChunk.Num() );
			Write( splatChunk.Ptr(), splatChunk.Num() );
			EndTraceScope();
		}
	}

	objects.Clear();
	objectHash.Free();	//puncho - E-R4-6 (L-D1)

#if !defined( ID_RETAIL )
	//puncho start - P2b.1.10k: g_testSaveOverflow's plants
	if( idStr::Icmp( g_testSaveOverflow.GetString(), "strings" ) == 0 )
	{
		// 5120 distinct strings of 1020 characters: the table takes 4 + 1020 bytes for each, 5 MiB, the stream 20 KiB
		char text[1021];
		memset( text, 'x', sizeof( text ) - 1 );
		text[ sizeof( text ) - 1 ] = 0;
		for( int i = 0; i < 5120; i++ )
		{
			text[0] = ( char )( 'a' + i % 26 );
			text[1] = ( char )( 'a' + ( i / 26 ) % 26 );
			text[2] = ( char )( 'a' + i / ( 26 * 26 ) );
			WriteString( text );
		}
	}
	else if( counter.capture == &testStream )	// stream: the constructor set the capture
	{
		// the stream so far through a scratch pipeline, compressed as this save's is (block size, zlib settings, block
		// checksums); then bytes deflate stores, the top byte of each idRandom state, as many as end the compressed stream
		// at 4 MiB + 64 KiB: past the limit, inside the 33rd 128 KiB block, so only Finish's flush crosses 4 MiB and Close's
		// test, which sees the flushed blocks (32 at most, 4 MiB), lets it through
		idFile_Memory scratch;
		idFile_SaveGamePipelined* pipeline = new( TAG_SAVEGAMES ) idFile_SaveGamePipelined();
		pipeline->OpenForWriting( &scratch );
		pipeline->Write( testStream.Ptr(), testStream.Num() );
		pipeline->Finish();
		const int compressed = pipeline->Length();
		delete pipeline;
		counter.capture = NULL;
		testStream.Clear();

		idRandom random( 0x10000 );
		byte bytes[4096];
		for( int left = MIN_SAVEGAME_SIZE_BYTES + idFile_SaveGamePipelined::COMPRESSED_BLOCK_SIZE / 2 - compressed; left > 0; )
		{
			const int num = Min( left, ( int )sizeof( bytes ) );
			for( int i = 0; i < num; i++ )
			{
				random.RandomInt();
				bytes[i] = ( byte )( ( unsigned int )random.GetSeed() >> 24 );
			}
			file->Write( bytes, num );
			left -= num;
		}
	}
	//puncho end
#endif

	// All unique strings were streamed directly into stringFile in table-index order by WriteString.
	stringHash.Free();
	stringTable.Clear();

	FlushWriteBuf();

	// For deferred-compressed saves (idFile_SaveGame memory buffer; pipelined SaveTraced returns NULL),
	// file->Length() is uncompressed (~5-15 MiB) while the compressed MIN_SAVEGAME_SIZE_BYTES limit is
	// enforced after zlib compression on the Savegame thread.
	const bool isDeferredCompress = ( allowWriteBuf && counter.file->GetMemoryBuffer( NULL ) != NULL );
	static const int MAX_DEFERRED_RAW_SAVEGAME_BYTES = 64 * 1024 * 1024;
	const int streamLimit = isDeferredCompress ? MAX_DEFERRED_RAW_SAVEGAME_BYTES : MIN_SAVEGAME_SIZE_BYTES;
	if( file->Length() > streamLimit || stringFile->Length() > MAX_SAVEGAME_STRING_TABLE_SIZE )
	{
		return false;	//puncho - P2b.1.10k: was FatalError( "OVERFLOWED SAVE GAME FILE BUFFER" ); common prints the refusal
	}

#ifdef ID_DEBUG_MEMORY
	idStr gameState = file->GetName();
	gameState.StripFileExtension();
	WriteGameState_f( idCmdArgs( va( "test %s_save", gameState.c_str() ), false ) );
#endif
	return true;	//puncho - P2b.1.10k
}

/*
================
idSaveGame::WriteDecls
================
*/
void idSaveGame::WriteDecls()
{
	WriteInt( declManager->GetNumDeclTypes() );
	// Write out all loaded decls
	for( int t = 0; t < declManager->GetNumDeclTypes(); t++ )
	{
		for( int d = 0; d < declManager->GetNumDecls( ( declType_t )t ); d++ )
		{
			const idDecl* decl = declManager->DeclByIndex( ( declType_t )t, d, false );
			if( decl == NULL || decl->GetState() == DS_UNPARSED )
			{
				continue;
			}
			const char* declName = decl->GetName();
			if( declName[0] == 0 )
			{
				continue;
			}
			WriteString( declName );
		}
		WriteString( 0 );
	}
}

/*
================
idSaveGame::WriteObjectList
================
*/
void idSaveGame::WriteObjectList()
{
	WriteInt( objects.Num() - 1 );
	for( int i = 1; i < objects.Num(); i++ )
	{
		WriteString( objects[ i ]->GetClassname() );
	}
}

/*
================
idSaveGame::CallSave_r
================
*/
void idSaveGame::CallSave_r( const idTypeInfo* cls, const idClass* obj )
{
	if( cls->super )
	{
		CallSave_r( cls->super, obj );
		if( !cls->ownSave )	//puncho - OQ-B7: was cls->super->Save == cls->Save, which identical-code folding can fool
		{
			// don't call save on this inheritance level since the function was called in the super class
			return;
		}
	}

	//puncho start - stream-trace (P1-A1c, K1): each class level's Save is a scope, (object index, class name); a
	// WriteStaticObject reaches here too and nests inside its owner's
	if( streamTrace != NULL )
	{
		streamTrace->BeginScope( cls->classname );
		( obj->*cls->Save )( this );
		streamTrace->EndScope();
		return;
	}
	//puncho end

	( obj->*cls->Save )( this );
}

//puncho start - stream-trace (P1-A1c, K1)
/*
================
idSaveGame::BeginTraceScope
================
*/
void idSaveGame::BeginTraceScope( const char* name )
{
	if( streamTrace != NULL )
	{
		streamTrace->BeginScope( name );
	}
}

/*
================
idSaveGame::EndTraceScope
================
*/
void idSaveGame::EndTraceScope()
{
	if( streamTrace != NULL )
	{
		streamTrace->EndScope();
	}
}
//puncho end

/*
================
idSaveGame::AddObject
================
*/
void idSaveGame::AddObject( const idClass* obj )
{
	//puncho start - E-R4-6 (L-D1): as objects.AddUnique, through the hash; the indices come out in the same order
	if( FindObject( obj ) < 0 )
	{
		objectHash.Add( ( int )( ( uintptr_t )obj >> 4 ), objects.Append( obj ) );
	}
	//puncho end
}

/*
================
idSaveGame::FindObject

E-R4-6 (L-D1): objects.FindIndex through objectHash: the object's index, 0 for NULL, -1 for an object not in the list
================
*/
int idSaveGame::FindObject( const idClass* obj ) const
{
	if( obj == NULL )
	{
		return 0;
	}
	// the key does not go through GenerateKey: Add and First mask it themselves, and GenerateKey masks with the mask of the
	// default size (1,023), which Clear( 16384, 16384 ) does not change before the first Add allocates: the first object went
	// into a bucket no later lookup searched
	const int key = ( int )( ( uintptr_t )obj >> 4 );
	for( int i = objectHash.First( key ); i != -1; i = objectHash.Next( i ) )
	{
		if( objects[ i ] == obj )
		{
			return i;
		}
	}
	return -1;
}

/*
================
idSaveGame::GetObjectIndex
================
*/
int idSaveGame::GetObjectIndex( const idClass* obj ) const
{
	if( obj == NULL )
	{
		return 0;
	}
	int index = FindObject( obj );	//puncho - E-R4-6 (L-D1): through the hash, as objects.FindIndex
	if( index < 0 )
	{
		gameLocal.DPrintf( "idSaveGame::WriteObject - WriteObject FindIndex failed\n" );
		index = 0;
	}
	return index;
}

/*
================
idSaveGame::Write
================
*/
void idSaveGame::Write( const void* buffer, int len )
{
	WriteBuffered( buffer, len );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_RAW, len, 0 );
	}
	//puncho end
}

/*
================
idSaveGame::WriteBigIntArray
================
*/
void idSaveGame::WriteBigIntArray( const int* values, int count )
{
	if( count <= 0 )
	{
		return;
	}
	if( streamTrace != NULL )
	{
		for( int i = 0; i < count; ++i )
		{
			WriteInt( values[i] );
		}
		return;
	}
	int chunk[ 512 ];
	for( int i = 0; i < count; )
	{
		const int n = Min( 512, count - i );
		memcpy( chunk, values + i, ( size_t )n * sizeof( int ) );
		idSwap::BigArray( chunk, n );
		WriteBuffered( chunk, n * ( int )sizeof( int ) );
		i += n;
	}
}

/*
================
idSaveGame::WriteBigFloatArray
================
*/
void idSaveGame::WriteBigFloatArray( const float* values, int count )
{
	if( count <= 0 )
	{
		return;
	}
	if( streamTrace != NULL )
	{
		for( int i = 0; i < count; ++i )
		{
			WriteFloat( values[i] );
		}
		return;
	}
	float chunk[ 512 ];
	for( int i = 0; i < count; )
	{
		const int n = Min( 512, count - i );
		memcpy( chunk, values + i, ( size_t )n * sizeof( float ) );
		idSwap::BigArray( chunk, n );
		WriteBuffered( chunk, n * ( int )sizeof( float ) );
		i += n;
	}
}

/*
================
idSaveGame::WriteInt
================
*/
void idSaveGame::WriteInt( const int value )
{
	WriteBigBuffered( value );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_INT, sizeof( value ), 0 );
	}
	//puncho end
}

/*
================
idSaveGame::WriteJoint
================
*/
void idSaveGame::WriteJoint( const jointHandle_t value )
{
	const int v = ( int )value;
	WriteBigBuffered( v );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_JOINT, sizeof( int ), 0 );
	}
	//puncho end
}

/*
================
idSaveGame::WriteShort
================
*/
void idSaveGame::WriteShort( const short value )
{
	WriteBigBuffered( value );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_SHORT, sizeof( value ), 0 );
	}
	//puncho end
}

/*
================
idSaveGame::WriteByte
================
*/
void idSaveGame::WriteByte( const byte value )
{
	WriteBuffered( &value, sizeof( value ) );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_BYTE, sizeof( value ), 0 );
	}
	//puncho end
}

/*
================
idSaveGame::WriteSignedChar
================
*/
void idSaveGame::WriteSignedChar( const signed char value )
{
	WriteBuffered( &value, sizeof( value ) );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_SIGNEDCHAR, sizeof( value ), 0 );
	}
	//puncho end
}

/*
================
idSaveGame::WriteFloat
================
*/
void idSaveGame::WriteFloat( const float value )
{
	WriteBigBuffered( value );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_FLOAT, sizeof( value ), 0 );
	}
	//puncho end
}

/*
================
idSaveGame::WriteBool
================
*/
void idSaveGame::WriteBool( const bool value )
{
	const byte b = value ? 1 : 0;
	WriteBuffered( &b, sizeof( b ) );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_BOOL, sizeof( value ), 0 );
	}
	//puncho end
}

/*
================
idSaveGame::WriteString
================
*/
void idSaveGame::WriteString( const char* string )
{
	//puncho start - stream-trace (P1-A1c, K1): one exit, so the string is one STRING primitive hashed by its text, never by
	// its table offset; the offset goes out through WriteBigBuffered as WriteInt sent it
	int offset = -1;
	if( string != NULL && *string != 0 )
	{
		const int strLen = ( int )strlen( string );
		// If we already have this string in our hash, write out its offset in the table
		const int hash = idStr::Hash( string );		// not GenerateKey: its mask is the default size's until the first Add ( FindObject )
		const char* tableData = ( const char* )stringFile->GetMemoryBuffer( NULL );
		assert( tableData != NULL || stringTable.Num() == 0 );
		if( tableData != NULL )
		{
			for( int i = stringHash.First( hash ); i != -1; i = stringHash.Next( i ) )
			{
				const stringTableIndex_s& entry = stringTable[i];
				if( entry.length == strLen && memcmp( tableData + entry.fileOffset + 4, string, ( size_t )strLen ) == 0 )
				{
					offset = entry.fileOffset;
					break;
				}
			}
		}

		if( offset < 0 )
		{
			// Stream the unique string directly into stringFile in exact idFile::WriteString wire format
			// (4-byte LittleLong length + raw chars, no trailing NUL) and store only { fileOffset, length }.
			const int fileOffset = stringFile->Length();
			const int littleLen = LittleLong( strLen );
			if( strLen <= 252 )
			{
				char stackEntry[ 256 ];
				memcpy( stackEntry, &littleLen, 4 );
				memcpy( stackEntry + 4, string, ( size_t )strLen );
				stringFile->Write( stackEntry, 4 + strLen );
			}
			else
			{
				stringFile->Write( &littleLen, 4 );
				stringFile->Write( string, strLen );
			}

			stringTableIndex_s& tableIndex = stringTable.Alloc();
			tableIndex.fileOffset = fileOffset;
			tableIndex.length = strLen;
			stringHash.Add( hash, stringTable.Num() - 1 );

			offset = fileOffset;
		}
	}

	WriteBigBuffered( offset );
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_STRING, sizeof( offset ), idStreamTrace::StringHash( string ) );
	}
	//puncho end
}

/*
================
idSaveGame::WriteVec2
================
*/
void idSaveGame::WriteVec2( const idVec2& vec )
{
	WriteBigBuffered( vec );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_VEC2, sizeof( vec ), 0 );
	}
	//puncho end
}

/*
================
idSaveGame::WriteVec3
================
*/
void idSaveGame::WriteVec3( const idVec3& vec )
{
	WriteBigBuffered( vec );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_VEC3, sizeof( vec ), 0 );
	}
	//puncho end
}

/*
================
idSaveGame::WriteVec4
================
*/
void idSaveGame::WriteVec4( const idVec4& vec )
{
	WriteBigBuffered( vec );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_VEC4, sizeof( vec ), 0 );
	}
	//puncho end
}

/*
================
idSaveGame::WriteVec6
================
*/
void idSaveGame::WriteVec6( const idVec6& vec )
{
	WriteBigBuffered( vec );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_VEC6, sizeof( vec ), 0 );
	}
	//puncho end
}

/*
================
idSaveGame::WriteBounds
================
*/
void idSaveGame::WriteBounds( const idBounds& bounds )
{
	WriteBigBuffered( bounds );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_BOUNDS, sizeof( bounds ), 0 );
	}
	//puncho end
}

/*
================
idSaveGame::WriteBounds
================
*/
void idSaveGame::WriteWinding( const idWinding& w )
{
	int i, num;
	num = w.GetNumPoints();
	WriteBigBuffered( num );
	for( i = 0; i < num; i++ )
	{
		WriteBigBuffered( w[i] );
	}
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_WINDING, sizeof( num ) + num * sizeof( idVec5 ), 0 );
	}
	//puncho end
}


/*
================
idSaveGame::WriteMat3
================
*/
void idSaveGame::WriteMat3( const idMat3& mat )
{
	WriteBigBuffered( mat );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_MAT3, sizeof( mat ), 0 );
	}
	//puncho end
}

/*
================
idSaveGame::WriteAngles
================
*/
void idSaveGame::WriteAngles( const idAngles& angles )
{
	WriteBigBuffered( angles );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_ANGLES, sizeof( angles ), 0 );
	}
	//puncho end
}

/*
================
idSaveGame::WriteObject
================
*/
void idSaveGame::WriteObject( const idClass* obj )
{
	const int index = GetObjectIndex( obj );

	//puncho start - stream-trace (P1-A1c): one OBJECT primitive; the index goes out as WriteInt sent it
	WriteBigBuffered( index );
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_OBJECT, sizeof( index ), 0 );
	}
	//puncho end
}

//puncho start - saves (P1-m10b)
/*
================
idSaveGame::WriteRenderHandle

WriteInt's bytes, traced as an SP_HANDLE named by field: the one entry the round trip's byte compare lets differ.
================
*/
void idSaveGame::WriteRenderHandle( const int handle, const char* field )
{
	WriteBigBuffered( handle );
	if( streamTrace != NULL )
	{
		streamTrace->Handle( field );
	}
}
//puncho end

/*
================
idSaveGame::WriteStaticObject
================
*/
void idSaveGame::WriteStaticObject( const idClass& obj )
{
	CallSave_r( obj.GetType(), &obj );
}

/*
================
idSaveGame::WriteDict
================
*/
void idSaveGame::WriteDict( const idDict* dict )
{
	int num;
	int i;
	const idKeyValue* kv;

	//puncho start - stream-trace (P1-A1c, K1): a struct scope, one entry in its owner however many keys it holds
	if( streamTrace != NULL && streamTrace->EnterStruct( "idDict" ) )
	{
		WriteDict( dict );
		streamTrace->EndScope();
		return;
	}
	//puncho end

	if( !dict )
	{
		WriteInt( -1 );
	}
	else
	{
		num = dict->GetNumKeyVals();
		WriteInt( num );
		for( i = 0; i < num; i++ )
		{
			kv = dict->GetKeyVal( i );
			WriteString( kv->GetKey() );
			WriteString( kv->GetValue() );
		}
	}
}

/*
================
idSaveGame::WriteMaterial
================
*/
void idSaveGame::WriteMaterial( const idMaterial* material )
{
	if( !material )
	{
		WriteString( "" );
	}
	else
	{
		WriteString( material->GetName() );
	}
}

/*
================
idSaveGame::WriteSkin
================
*/
void idSaveGame::WriteSkin( const idDeclSkin* skin )
{
	if( !skin )
	{
		WriteString( "" );
	}
	else
	{
		WriteString( skin->GetName() );
	}
}

/*
================
idSaveGame::WriteParticle
================
*/
void idSaveGame::WriteParticle( const idDeclParticle* particle )
{
	if( !particle )
	{
		WriteString( "" );
	}
	else
	{
		WriteString( particle->GetName() );
	}
}

/*
================
idSaveGame::WriteFX
================
*/
void idSaveGame::WriteFX( const idDeclFX* fx )
{
	if( !fx )
	{
		WriteString( "" );
	}
	else
	{
		WriteString( fx->GetName() );
	}
}

/*
================
idSaveGame::WriteModelDef
================
*/
void idSaveGame::WriteModelDef( const idDeclModelDef* modelDef )
{
	if( !modelDef )
	{
		WriteString( "" );
	}
	else
	{
		WriteString( modelDef->GetName() );
	}
}

/*
================
idSaveGame::WriteSoundShader
================
*/
void idSaveGame::WriteSoundShader( const idSoundShader* shader )
{
	const char* name;

	if( !shader )
	{
		WriteString( "" );
	}
	else
	{
		name = shader->GetName();
		WriteString( name );
	}
}

/*
================
idSaveGame::WriteModel
================
*/
void idSaveGame::WriteModel( const idRenderModel* model )
{
	const char* name;

	if( !model )
	{
		WriteString( "" );
	}
	else
	{
		name = model->Name();
		WriteString( name );
	}
}

/*
================
idSaveGame::WriteUserInterface
================
*/
void idSaveGame::WriteUserInterface( const idUserInterface* ui, bool unique )
{
	const char* name;

	if( !ui )
	{
		WriteString( "" );
	}
	else
	{
		name = ui->Name();
		WriteString( name );
		WriteBool( unique );
		FlushWriteBuf();
		//puncho start - stream-trace (P1-A1c, K1): the GUI's state bypasses the primitives, one OPAQUE entry
		bool written;
		if( streamTrace != NULL )
		{
			const int start = streamTrace->Tell();
			written = ui->WriteToSaveGame( file );
			streamTrace->Opaque( start );
		}
		else
		{
			written = ui->WriteToSaveGame( file );
		}
		//puncho end
		if( written == false )	//puncho - stream-trace (P1-A1c)
		{
			gameLocal.Error( "idSaveGame::WriteUserInterface: ui failed to write properly\n" );
		}
	}
}

/*
================
idSaveGame::WriteRenderEntity
================
*/
void idSaveGame::WriteRenderEntity( const renderEntity_t& renderEntity )
{
	int i;

	//puncho start - stream-trace (P1-A1c, K3): a struct scope; the owner writes the entity's handle beside it with
	// WriteRenderHandle (P1-m10b)
	if( streamTrace != NULL && streamTrace->EnterStruct( "renderEntity_t" ) )
	{
		WriteRenderEntity( renderEntity );
		streamTrace->EndScope();
		return;
	}
	//puncho end

	WriteModel( renderEntity.hModel );

	WriteInt( renderEntity.entityNum );
	WriteInt( renderEntity.bodyId );

	WriteBounds( renderEntity.bounds );

	// callback is set by class's Restore function

	WriteInt( renderEntity.suppressSurfaceInViewID );
	WriteInt( renderEntity.suppressShadowInViewID );
	WriteInt( renderEntity.suppressShadowInLightID );
	WriteInt( renderEntity.allowSurfaceInViewID );

	WriteVec3( renderEntity.origin );
	WriteMat3( renderEntity.axis );

	WriteMaterial( renderEntity.customShader );
	WriteMaterial( renderEntity.referenceShader );
	WriteSkin( renderEntity.customSkin );

	if( renderEntity.referenceSound != NULL )
	{
		WriteInt( renderEntity.referenceSound->Index() );
	}
	else
	{
		WriteInt( 0 );
	}

	for( i = 0; i < MAX_ENTITY_SHADER_PARMS; i++ )
	{
		WriteFloat( renderEntity.shaderParms[ i ] );
	}

	for( i = 0; i < MAX_RENDERENTITY_GUI; i++ )
	{
		WriteUserInterface( renderEntity.gui[ i ], renderEntity.gui[ i ] ? renderEntity.gui[ i ]->IsUniqued() : false );
	}

	WriteFloat( renderEntity.modelDepthHack );

	WriteBool( renderEntity.noSelfShadow );
	WriteBool( renderEntity.noShadow );
	WriteBool( renderEntity.noDynamicInteractions );
	WriteBool( renderEntity.weaponDepthHack );

	WriteInt( renderEntity.forceUpdate );

	WriteInt( renderEntity.timeGroup );
	WriteInt( renderEntity.xrayIndex );
}

/*
================
idSaveGame::WriteRenderLight
================
*/
void idSaveGame::WriteRenderLight( const renderLight_t& renderLight )
{
	int i;

	//puncho start - stream-trace (P1-A1c, K3): a struct scope, as WriteRenderEntity's
	if( streamTrace != NULL && streamTrace->EnterStruct( "renderLight_t" ) )
	{
		WriteRenderLight( renderLight );
		streamTrace->EndScope();
		return;
	}
	//puncho end

	WriteMat3( renderLight.axis );
	WriteVec3( renderLight.origin );

	WriteInt( renderLight.suppressLightInViewID );
	WriteInt( renderLight.allowLightInViewID );
	WriteBool( renderLight.noShadows );
	WriteBool( renderLight.noSpecular );
	WriteBool( renderLight.pointLight );
	WriteBool( renderLight.parallel );

	WriteVec3( renderLight.lightRadius );
	WriteVec3( renderLight.lightCenter );

	WriteVec3( renderLight.target );
	WriteVec3( renderLight.right );
	WriteVec3( renderLight.up );
	WriteVec3( renderLight.start );
	WriteVec3( renderLight.end );

	// only idLight has a prelightModel and it's always based on the entityname, so we'll restore it there
	// WriteModel( renderLight.prelightModel );

	WriteInt( renderLight.lightId );

	WriteMaterial( renderLight.shader );

	for( i = 0; i < MAX_ENTITY_SHADER_PARMS; i++ )
	{
		WriteFloat( renderLight.shaderParms[ i ] );
	}

	if( renderLight.referenceSound != NULL )
	{
		WriteInt( renderLight.referenceSound->Index() );
	}
	else
	{
		WriteInt( 0 );
	}

	//puncho start - emitter block, field by field, and only when it is enabled ( G0 section 7 ): every
	// other render light costs one bool. The pad is not written
	const emitterData_t& e = renderLight.emitter;
	WriteBool( e.enabled );
	if( e.enabled )
	{
		WriteInt( e.shape );
		WriteInt( e.falloff );
		WriteInt( e.pattern );
		WriteInt( e.effect );
		WriteFloat( e.size );
		WriteFloat( e.start );
		WriteFloat( e.coneH );
		WriteFloat( e.coneV );
		WriteFloat( e.tanHalfH );
		WriteFloat( e.tanHalfV );
		WriteFloat( e.penumbra );
		WriteFloat( e.squareness );
		WriteFloat( e.patternStrength );
		WriteFloat( e.patternScale );
		WriteFloat( e.patternPhase );
		WriteFloat( e.effectSpeed );
		WriteFloat( e.effectAmount );
		WriteFloat( e.effectPhase );
		WriteBool( e.energyClamp );
		WriteByte( e.textureMode );		// TRACK J ( WP-J26 ): from BUILD_NUMBER_SAVE_VERSION_EMIT_TEXTURE
	}
	//puncho end
}

// RB begin
void idSaveGame::WriteRenderEnvprobe( const renderEnvironmentProbe_t& renderEnvprobe )
{
	WriteVec3( renderEnvprobe.origin );

	WriteInt( renderEnvprobe.suppressEnvprobeInViewID );
	WriteInt( renderEnvprobe.allowEnvprobeInViewID );

	for( int i = 0; i < MAX_ENTITY_SHADER_PARMS; i++ )
	{
		WriteFloat( renderEnvprobe.shaderParms[ i ] );
	}
}
// Rb end

/*
================
idSaveGame::WriteRefSound
================
*/
void idSaveGame::WriteRefSound( const refSound_t& refSound )
{
	if( refSound.referenceSound )
	{
		WriteInt( refSound.referenceSound->Index() );
	}
	else
	{
		WriteInt( 0 );
	}
	WriteVec3( refSound.origin );
	WriteInt( refSound.listenerId );
	WriteSoundShader( refSound.shader );
	WriteFloat( refSound.diversity );
	WriteBool( refSound.waitfortrigger );

	WriteFloat( refSound.parms.minDistance );
	WriteFloat( refSound.parms.maxDistance );
	WriteFloat( refSound.parms.volume );
	WriteFloat( refSound.parms.shakes );
#if defined( USE_SOUND_MIXER )
	//puncho start - DL3r (R-DL-5): a tagged record flags a raw energy (the speaker's s_energy) and writes it after
	// soundClass; no live SSF_* bit may sit where the wire's go (BuildVersion.h)
	if( taggedRecords )
	{
		assert( ( refSound.parms.soundShaderFlags & SAVE_WIRE_FLAGS ) == 0 );
		const bool hasEnergy = ( refSound.parms.energy != 0.0f );
		WriteInt( ( refSound.parms.soundShaderFlags & ~SAVE_WIRE_FLAGS ) | ( hasEnergy ? SAVE_WIRE_FLAG_ENERGY : 0 ) );
		WriteInt( refSound.parms.soundClass );
		if( hasEnergy )
		{
			WriteFloat( refSound.parms.energy );
		}
		return;
	}
	//puncho end
#endif
	WriteInt( refSound.parms.soundShaderFlags );
	WriteInt( refSound.parms.soundClass );
}

/*
================
idSaveGame::WriteRenderView
================
*/
void idSaveGame::WriteRenderView( const renderView_t& view )
{
	int i;

	WriteInt( view.viewID );
	WriteInt( 0 /* view.x */ );
	WriteInt( 0 /* view.y */ );
	WriteInt( 0 /* view.width */ );
	WriteInt( 0 /* view.height */ );

	WriteFloat( view.fov_x );
	WriteFloat( view.fov_y );
	WriteVec3( view.vieworg );
	WriteMat3( view.viewaxis );

	WriteBool( view.cramZNear );

	WriteInt( view.time[0] );

	for( i = 0; i < MAX_GLOBAL_SHADER_PARMS; i++ )
	{
		WriteFloat( view.shaderParms[ i ] );
	}
}

/*
===================
idSaveGame::WriteUsercmd
===================
*/
void idSaveGame::WriteUsercmd( const usercmd_t& usercmd )
{
	//puncho start - stream-trace (P1-A1c, K3): a struct scope; the save driver's dummy one is all zeros (usercmd_t's
	// constructor), so it compares like any other
	if( streamTrace != NULL && streamTrace->EnterStruct( "usercmd_t" ) )
	{
		WriteUsercmd( usercmd );
		streamTrace->EndScope();
		return;
	}
	//puncho end

	WriteByte( usercmd.buttons );
	WriteSignedChar( usercmd.forwardmove );
	WriteSignedChar( usercmd.rightmove );
	WriteShort( usercmd.angles[0] );
	WriteShort( usercmd.angles[1] );
	WriteShort( usercmd.angles[2] );
	WriteShort( usercmd.mx );
	WriteShort( usercmd.my );
	WriteByte( usercmd.impulse );
	WriteByte( usercmd.impulseSequence );
}

/*
===================
idSaveGame::WriteContactInfo
===================
*/
void idSaveGame::WriteContactInfo( const contactInfo_t& contactInfo )
{
	WriteInt( ( int )contactInfo.type );
	WriteVec3( contactInfo.point );
	WriteVec3( contactInfo.normal );
	WriteFloat( contactInfo.dist );
	WriteInt( contactInfo.contents );
	WriteMaterial( contactInfo.material );
	WriteInt( contactInfo.modelFeature );
	WriteInt( contactInfo.trmFeature );
	WriteInt( contactInfo.entityNum );
	WriteInt( contactInfo.id );
}

/*
===================
idSaveGame::WriteTrace
===================
*/
void idSaveGame::WriteTrace( const trace_t& trace )
{
	WriteFloat( trace.fraction );
	WriteVec3( trace.endpos );
	WriteMat3( trace.endAxis );
	WriteContactInfo( trace.c );
}

/*
 ===================
 idRestoreGame::WriteTraceModel
 ===================
 */
void idSaveGame::WriteTraceModel( const idTraceModel& trace )
{
	int j, k;

	WriteInt( ( int& )trace.type );
	WriteInt( trace.numVerts );
	for( j = 0; j < MAX_TRACEMODEL_VERTS; j++ )
	{
		WriteVec3( trace.verts[j] );
	}
	WriteInt( trace.numEdges );
	for( j = 0; j < ( MAX_TRACEMODEL_EDGES + 1 ); j++ )
	{
		WriteInt( trace.edges[j].v[0] );
		WriteInt( trace.edges[j].v[1] );
		WriteVec3( trace.edges[j].normal );
	}
	WriteInt( trace.numPolys );
	for( j = 0; j < MAX_TRACEMODEL_POLYS; j++ )
	{
		WriteVec3( trace.polys[j].normal );
		WriteFloat( trace.polys[j].dist );
		WriteBounds( trace.polys[j].bounds );
		WriteInt( trace.polys[j].numEdges );
		for( k = 0; k < MAX_TRACEMODEL_POLYEDGES; k++ )
		{
			WriteInt( trace.polys[j].edges[k] );
		}
	}
	WriteVec3( trace.offset );
	WriteBounds( trace.bounds );
	WriteBool( trace.isConvex );
	// padding win32 native structs
	char tmp[3];
	memset( tmp, 0, sizeof( tmp ) );
	WriteBuffered( tmp, 3 );
	//puncho start - stream-trace (P1-A1c, K1): the padding bypasses the primitives, one OPAQUE entry
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_OPAQUE, sizeof( tmp ), 0 );
	}
	//puncho end
}

/*
===================
idSaveGame::WriteClipModel
===================
*/
void idSaveGame::WriteClipModel( const idClipModel* clipModel )
{
	if( clipModel != NULL )
	{
		WriteBool( true );
		//puncho start - stream-trace (P1-A1c, K3): idClipModel is no idClass, so its Save gets its scope here
		if( streamTrace != NULL )
		{
			streamTrace->BeginScope( "idClipModel" );
			clipModel->Save( this );
			streamTrace->EndScope();
		}
		else
		{
			clipModel->Save( this );
		}
		//puncho end
	}
	else
	{
		WriteBool( false );
	}
}

/*
===================
idSaveGame::WriteSoundCommands
===================
*/
void idSaveGame::WriteSoundCommands()
{
	FlushWriteBuf();
	//puncho start - stream-trace (P1-A1c, K1): the sound world bypasses the primitives, one OPAQUE entry in <sound>
	if( streamTrace != NULL )
	{
		streamTrace->BeginScope( "<sound>" );
		const int start = streamTrace->Tell();
#if defined( USE_SOUND_MIXER )
		//puncho - DLvt (AXDLEB-21, DR-586): renamed Wire, the base's last virtual
		gameSoundWorld->WriteToSaveGameWire( file, wire );	//puncho - DL3r (R-DL-5): the records' layout by the wire
#else
		gameSoundWorld->WriteToSaveGame( file );
#endif
		streamTrace->Opaque( start );
		streamTrace->EndScope();
		return;
	}
	//puncho end

#if defined( USE_SOUND_MIXER )
	//puncho - DLvt (AXDLEB-21, DR-586): renamed Wire, the base's last virtual
	gameSoundWorld->WriteToSaveGameWire( file, wire );	//puncho - DL3r (R-DL-5): as the traced call
#else
	gameSoundWorld->WriteToSaveGame( file );
#endif
}

/*
======================
idSaveGame::WriteBuildNumber
======================
*/
void idSaveGame::WriteBuildNumber( const int value )
{
	WriteInt( BUILD_NUMBER );
}

/***********************************************************************

	idRestoreGame

***********************************************************************/

/*
================
idRestoreGame::RestoreGame
================
*/
idRestoreGame::idRestoreGame( idFile* savefile, idFile* stringTableFile, int saveVersion )
{
	file = savefile;
	rawFile = savefile;		// WP-RR11: keep unwrapped file pointer for 0-touch EOF peek
	stringFile = stringTableFile;
#if defined( USE_SOUND_MIXER )
	//puncho - DL3r (R-DL-5): saveVersion is the raw wire every gate accepted (Game_local's InitFromSaveGame); Restore
	// code compares its decoded base, and the records are read in the wire's layout
	wire = saveVersion;
	taggedRecords = SaveWire_TaggedRecords( saveVersion );
	version = taggedRecords ? ( saveVersion & SAVE_WIRE_BASE_MASK ) : saveVersion;
#else
	version = saveVersion;
#endif

	//puncho start - stream-trace (P1-A1c, K1): an armed trace sees every byte from here on
	streamTrace = idStreamTrace::armed;
	if( streamTrace != NULL )
	{
		file = streamTrace->Attach( savefile );
	}
	//puncho end
}

/*
================
idRestoreGame::~idRestoreGame()
================
*/
idRestoreGame::~idRestoreGame()
{
}

/*
================
idRestoreGame::ReadDecls
================
*/
void idRestoreGame::ReadDecls()
{
	idStr declName;
	int types = 15;
	if( GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_WORLD_STORE )
	{
		ReadInt( types );
	}
	if( types < 0 || types > 256 )
	{
		Error( "Invalid saved decl type count" );
	}
	for( int t = 0; t < types; t++ )
	{
		while( true )
		{
			ReadString( declName );
			if( declName.IsEmpty() )
			{
				break;
			}
			if( t < declManager->GetNumDeclTypes() )
			{
				declManager->FindType( ( declType_t )t, declName );
			}
		}
	}
}

/*
================
void idRestoreGame::CreateObjects
================
*/
void idRestoreGame::CreateObjects()
{
	//puncho - DLE6r2 (AXR2M-R1-2): a read at the end of a file leaves num as it was: 0, never stack contents
	int i, num = 0;
	idStr classname;
	idTypeInfo* type;

	ReadInt( num );

	// create all the objects
	objects.SetNum( num + 1 );
	memset( objects.Ptr(), 0, sizeof( objects[ 0 ] ) * objects.Num() );

	for( i = 1; i < objects.Num(); i++ )
	{
		ReadString( classname );
		type = idClass::GetClass( classname );
		if( type == NULL )
		{
			Error( "idRestoreGame::CreateObjects: Unknown class '%s'", classname.c_str() );
			return;
		}
		objects[ i ] = type->CreateInstance();

#ifdef ID_DEBUG_MEMORY
		InitTypeVariables( objects[i], type->classname, 0xce );
#endif
	}
}

/*
================
void idRestoreGame::RestoreObjects
================
*/
void idRestoreGame::RestoreObjects()
{
	int i;

	ReadSoundCommands();

	// read trace models
	BeginTraceScope( "<tracemodels>" );	//puncho - stream-trace (P1-A1c, K1)
	idClipModel::RestoreTraceModels( this );
	EndTraceScope();	//puncho - stream-trace

	// restore all the objects
	for( i = 1; i < objects.Num(); i++ )
	{
		//puncho start - stream-trace (P1-A1c, K1): the object index of the scopes its Restore chain opens
		if( streamTrace != NULL )
		{
			streamTrace->SetObject( i );
		}
		//puncho end
		CallRestore_r( objects[ i ]->GetType(), objects[ i ] );
	}

	// WP-RR11: clear existing splats, then peek rawFile for optional trailing WSPL chunk without touching streamTrace at EOF
	if( gameRenderWorld != NULL )
	{
		gameRenderWorld->ClearWorldSplats();
	}
	if( rawFile != NULL )
	{
		char magic[4] = {};
		const int got = rawFile->Read( magic, 4 );
		if( got == 4 && memcmp( magic, "WSPL", 4 ) == 0 )
		{
			if( streamTrace != NULL )
			{
				streamTrace->SetObject( -1 );
			}
			BeginTraceScope( "<worldsplats>" );
			if( streamTrace != NULL )
			{
				streamTrace->NoteRawRead( magic, 4 );
			}
			int chunkVersion = 0;
			int chunkLen = 0;
			ReadInt( chunkVersion );
			ReadInt( chunkLen );
			if( chunkLen < 0 || chunkLen > 16 * 1024 * 1024 )
			{
				common->Warning( "idRestoreGame::RestoreObjects: invalid worldsplats chunkLen %d (must be 0..16 MB); dropping splats", chunkLen );
			}
			else if( chunkVersion == 1 && chunkLen > 0 )
			{
				idList<byte> splatChunk;
				splatChunk.SetNum( chunkLen );
				const int bytesRead = file->Read( splatChunk.Ptr(), chunkLen );
				if( streamTrace != NULL && bytesRead > 0 )
				{
					streamTrace->Primitive( SP_RAW, bytesRead, 0 );
				}
				if( bytesRead != chunkLen )
				{
					common->Warning( "idRestoreGame::RestoreObjects: truncated worldsplats chunk (%d/%d bytes); clearing splats", bytesRead, chunkLen );
					if( gameRenderWorld != NULL )
					{
						gameRenderWorld->ClearWorldSplats();
					}
				}
				else if( gameRenderWorld != NULL && !gameRenderWorld->DeserializeWorldSplatsRLE( splatChunk.Ptr(), splatChunk.Num() ) )
				{
					common->Warning( "idRestoreGame::RestoreObjects: corrupt worldsplats chunk (%d bytes); splats cleared", chunkLen );
				}
			}
			else if( chunkLen > 0 )
			{
				idList<byte> skipBuf;
				skipBuf.SetNum( chunkLen );
				const int bytesRead = file->Read( skipBuf.Ptr(), chunkLen );
				if( streamTrace != NULL && bytesRead > 0 )
				{
					streamTrace->Primitive( SP_RAW, bytesRead, 0 );
				}
				if( bytesRead != chunkLen )
				{
					common->Warning( "idRestoreGame::RestoreObjects: truncated unknown worldsplats v%d chunk (%d/%d bytes)", chunkVersion, bytesRead, chunkLen );
				}
			}
			EndTraceScope();
		}
	}

	// regenerate render entities and render lights because are not saved
	for( i = 1; i < objects.Num(); i++ )
	{
		if( objects[ i ]->IsType( idEntity::Type ) )
		{
			idEntity* ent = static_cast<idEntity*>( objects[ i ] );
			ent->PostRestoreMigrateLegacyScale();
			ent->UpdateVisuals();
			ent->Present();
		}
	}
	// the restores linked the combat models before any entity was presented: one whose entity had no render entity in the
	// save was left unlinked (LinkCombat); now that the render entities exist, link them
	for( i = 1; i < objects.Num(); i++ )
	{
		if( objects[ i ]->IsType( idAFEntity_Base::Type ) )
		{
			static_cast<idAFEntity_Base*>( objects[ i ] )->LinkCombat();
		}
		else if( objects[ i ]->IsType( idAFAttachment::Type ) )
		{
			static_cast<idAFAttachment*>( objects[ i ] )->LinkCombat();
		}
	}

#ifdef ID_DEBUG_MEMORY
	idStr gameState = file->GetName();
	gameState.StripFileExtension();
	WriteGameState_f( idCmdArgs( va( "test %s_restore", gameState.c_str() ), false ) );
	//CompareGameState_f( idCmdArgs( va( "test %s_save", gameState.c_str() ) ) );
	gameLocal.Error( "dumped game states" );
#endif
}

/*
====================
void idRestoreGame::DeleteObjects
====================
*/
void idRestoreGame::DeleteObjects()
{

	// Remove the NULL object before deleting
	objects.RemoveIndex( 0 );

	objects.DeleteContents( true );
}

/*
================
idRestoreGame::Error
================
*/
void idRestoreGame::Error( const char* fmt, ... )
{
	va_list	argptr;
	char	text[ 1024 ];

	va_start( argptr, fmt );
	idStr::vsnPrintf( text, sizeof( text ), fmt, argptr );
	va_end( argptr );

	objects.DeleteContents( true );

	gameLocal.Error( "%s", text );
}

/*
================
idRestoreGame::CallRestore_r
================
*/
void idRestoreGame::CallRestore_r( const idTypeInfo* cls, idClass* obj )
{
	if( cls->super )
	{
		CallRestore_r( cls->super, obj );
		if( !cls->ownRestore )	//puncho - OQ-B7: was cls->super->Restore == cls->Restore
		{
			// don't call save on this inheritance level since the function was called in the super class
			return;
		}
	}

	//puncho start - stream-trace (P1-A1c, K1): the scope CallSave_r opened for this class level
	if( streamTrace != NULL )
	{
		streamTrace->BeginScope( cls->classname );
		( obj->*cls->Restore )( this );
		streamTrace->EndScope();
		return;
	}
	//puncho end

	( obj->*cls->Restore )( this );
}

//puncho start - stream-trace (P1-A1c, K1)
/*
================
idRestoreGame::BeginTraceScope
================
*/
void idRestoreGame::BeginTraceScope( const char* name )
{
	if( streamTrace != NULL )
	{
		streamTrace->BeginScope( name );
	}
}

/*
================
idRestoreGame::EndTraceScope
================
*/
void idRestoreGame::EndTraceScope()
{
	if( streamTrace != NULL )
	{
		streamTrace->EndScope();
	}
}
//puncho end

/*
================
idRestoreGame::Read
================
*/
void idRestoreGame::Read( void* buffer, int len )
{
	file->Read( buffer, len );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_RAW, len, 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadInt
================
*/
void idRestoreGame::ReadInt( int& value )
{
	file->ReadBig( value );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_INT, sizeof( value ), 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadJoint
================
*/
void idRestoreGame::ReadJoint( jointHandle_t& value )
{
	file->ReadBig( ( int& )value );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_JOINT, sizeof( int ), 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadShort
================
*/
void idRestoreGame::ReadShort( short& value )
{
	file->ReadBig( value );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_SHORT, sizeof( value ), 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadByte
================
*/
void idRestoreGame::ReadByte( byte& value )
{
	file->Read( &value, sizeof( value ) );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_BYTE, sizeof( value ), 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadSignedChar
================
*/
void idRestoreGame::ReadSignedChar( signed char& value )
{
	file->Read( &value, sizeof( value ) );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_SIGNEDCHAR, sizeof( value ), 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadFloat
================
*/
void idRestoreGame::ReadFloat( float& value )
{
	file->ReadBig( value );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_FLOAT, sizeof( value ), 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadBool
================
*/
void idRestoreGame::ReadBool( bool& value )
{
	file->ReadBig( value );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_BOOL, sizeof( value ), 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadString
================
*/
void idRestoreGame::ReadString( idStr& string )
{
	string.Empty();

	//puncho start - stream-trace (P1-A1c, K1): one exit, so the string is one STRING primitive hashed by the text it read;
	// the offset comes in through file->ReadBig as ReadInt took it
	int offset = -1;
	file->ReadBig( offset );

	if( offset >= 0 )
	{
		stringFile->Seek( offset, FS_SEEK_SET );
		stringFile->ReadString( string );
	}

	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_STRING, sizeof( offset ), idStreamTrace::StringHash( string.c_str() ) );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadVec2
================
*/
void idRestoreGame::ReadVec2( idVec2& vec )
{
	file->ReadBig( vec );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_VEC2, sizeof( vec ), 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadVec3
================
*/
void idRestoreGame::ReadVec3( idVec3& vec )
{
	file->ReadBig( vec );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_VEC3, sizeof( vec ), 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadVec4
================
*/
void idRestoreGame::ReadVec4( idVec4& vec )
{
	file->ReadBig( vec );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_VEC4, sizeof( vec ), 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadVec6
================
*/
void idRestoreGame::ReadVec6( idVec6& vec )
{
	file->ReadBig( vec );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_VEC6, sizeof( vec ), 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadBounds
================
*/
void idRestoreGame::ReadBounds( idBounds& bounds )
{
	file->ReadBig( bounds );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_BOUNDS, sizeof( bounds ), 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadWinding
================
*/
void idRestoreGame::ReadWinding( idWinding& w )
{
	int i, num;
	file->ReadBig( num );	//puncho - stream-trace (P1-A1c): as ReadInt took it, so the winding is one primitive
	w.SetNumPoints( num );
	for( i = 0; i < num; i++ )
	{
		idVec5& v = w[i];
		file->ReadBig( v );
	}
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_WINDING, sizeof( num ) + num * sizeof( idVec5 ), 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadMat3
================
*/
void idRestoreGame::ReadMat3( idMat3& mat )
{
	file->ReadBig( mat );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_MAT3, sizeof( mat ), 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadAngles
================
*/
void idRestoreGame::ReadAngles( idAngles& angles )
{
	file->ReadBig( angles );
	//puncho start - stream-trace (P1-A1c)
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_ANGLES, sizeof( angles ), 0 );
	}
	//puncho end
}

/*
================
idRestoreGame::ReadObject
================
*/
void idRestoreGame::ReadObject( idClass*& obj )
{
	int index;

	//puncho start - stream-trace (P1-A1c): one OBJECT primitive; the index comes in as ReadInt took it
	file->ReadBig( index );
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_OBJECT, sizeof( index ), 0 );
	}
	//puncho end
	if( ( index < 0 ) || ( index >= objects.Num() ) )
	{
		Error( "idRestoreGame::ReadObject: invalid object index" );
	}
	obj = objects[ index ];
}

//puncho start - saves (P1-m10b)
/*
================
idRestoreGame::ReadRenderHandle

The int WriteRenderHandle wrote, traced under the same field name.
================
*/
void idRestoreGame::ReadRenderHandle( int& handle, const char* field )
{
	file->ReadBig( handle );
	if( streamTrace != NULL )
	{
		streamTrace->Handle( field );
	}
}
//puncho end

/*
================
idRestoreGame::ReadStaticObject
================
*/
void idRestoreGame::ReadStaticObject( idClass& obj )
{
	CallRestore_r( obj.GetType(), &obj );
}

/*
================
idRestoreGame::ReadDict
================
*/
void idRestoreGame::ReadDict( idDict* dict )
{
	int num;
	int i;
	idStr key;
	idStr value;

	//puncho start - stream-trace (P1-A1c, K1): the struct scope WriteDict opened
	if( streamTrace != NULL && streamTrace->EnterStruct( "idDict" ) )
	{
		ReadDict( dict );
		streamTrace->EndScope();
		return;
	}
	//puncho end

	ReadInt( num );

	if( num < 0 )
	{
		dict = NULL;
	}
	else
	{
		dict->Clear();
		for( i = 0; i < num; i++ )
		{
			ReadString( key );
			ReadString( value );
			dict->Set( key, value );
		}
	}
}

/*
================
idRestoreGame::ReadMaterial
================
*/
void idRestoreGame::ReadMaterial( const idMaterial*& material )
{
	idStr name;

	ReadString( name );
	if( !name.Length() )
	{
		material = NULL;
	}
	else
	{
		material = declManager->FindMaterial( name );
	}
}

/*
================
idRestoreGame::ReadSkin
================
*/
void idRestoreGame::ReadSkin( const idDeclSkin*& skin )
{
	idStr name;

	ReadString( name );
	if( !name.Length() )
	{
		skin = NULL;
	}
	else
	{
		skin = declManager->FindSkin( name );
	}
}

/*
================
idRestoreGame::ReadParticle
================
*/
void idRestoreGame::ReadParticle( const idDeclParticle*& particle )
{
	idStr name;

	ReadString( name );
	if( !name.Length() )
	{
		particle = NULL;
	}
	else
	{
		particle = static_cast<const idDeclParticle*>( declManager->FindType( DECL_PARTICLE, name ) );
	}
}

/*
================
idRestoreGame::ReadFX
================
*/
void idRestoreGame::ReadFX( const idDeclFX*& fx )
{
	idStr name;

	ReadString( name );
	if( !name.Length() )
	{
		fx = NULL;
	}
	else
	{
		fx = static_cast<const idDeclFX*>( declManager->FindType( DECL_FX, name ) );
	}
}

/*
================
idRestoreGame::ReadSoundShader
================
*/
void idRestoreGame::ReadSoundShader( const idSoundShader*& shader )
{
	idStr name;

	ReadString( name );
	if( !name.Length() )
	{
		shader = NULL;
	}
	else
	{
		shader = declManager->FindSound( name );
	}
}

/*
================
idRestoreGame::ReadModelDef
================
*/
void idRestoreGame::ReadModelDef( const idDeclModelDef*& modelDef )
{
	idStr name;

	ReadString( name );
	if( !name.Length() )
	{
		modelDef = NULL;
	}
	else
	{
		modelDef = static_cast<const idDeclModelDef*>( declManager->FindType( DECL_MODELDEF, name, false ) );
	}
}

/*
================
idRestoreGame::ReadModel
================
*/
void idRestoreGame::ReadModel( idRenderModel*& model )
{
	idStr name;

	ReadString( name );
	if( !name.Length() )
	{
		model = NULL;
	}
	else if( name.IcmpPrefix( "_gxcloth_" ) == 0 )
	{
		// GX1-2: idFuncCloth::Restore rebuilds its dynamic clothModel from the captured map record.
		// Hand back the built-in default model so idEntity::Restore's AddEntityDef has a valid hModel
		// without synthesizing a per-cloth placeholder model or warning on names containing '.'.
		model = renderModelManager->DefaultModel();
	}
	else if( idStr::Icmp( name, "_Destruct_Snapshot_" ) == 0 )
	{
		// SJ4-A: idFuncDestruct::Restore / idDestructPiece::Restore rebuild their owned models directly.
		model = renderModelManager->DefaultModel();
	}
	else
	{
		model = renderModelManager->FindModel( name );
	}
}

/*
================
idRestoreGame::ReadUserInterface
================
*/
void idRestoreGame::ReadUserInterface( idUserInterface*& ui )
{
	idStr name;

	ReadString( name );
	if( !name.Length() )
	{
		ui = NULL;
	}
	else
	{
		bool unique;
		ReadBool( unique );
		ui = uiManager->FindGui( name, true, unique );
		if( ui )
		{
			//puncho start - stream-trace (P1-A1c, K1): the GUI's state bypasses the primitives, one OPAQUE entry
			bool restored;
			if( streamTrace != NULL )
			{
				const int start = streamTrace->Tell();
				restored = ui->ReadFromSaveGame( file );
				streamTrace->Opaque( start );
			}
			else
			{
				restored = ui->ReadFromSaveGame( file );
			}
			//puncho end
			if( restored == false )	//puncho - stream-trace (P1-A1c)
			{
				Error( "idSaveGame::ReadUserInterface: ui failed to read properly\n" );
			}
			else
			{
				ui->StateChanged( gameLocal.time );
			}
		}
	}
}

/*
================
idRestoreGame::ReadRenderEntity
================
*/
void idRestoreGame::ReadRenderEntity( renderEntity_t& renderEntity )
{
	int i;
	int index;

	//puncho start - stream-trace (P1-A1c, K3): the struct scope WriteRenderEntity opened
	if( streamTrace != NULL && streamTrace->EnterStruct( "renderEntity_t" ) )
	{
		ReadRenderEntity( renderEntity );
		streamTrace->EndScope();
		return;
	}
	//puncho end

	memset( &renderEntity, 0, sizeof( renderEntity ) );

	renderEntity.maxVisDist = renderEntity.minVisPixels = 0.0f;
	renderEntity.cullShadow = 0;
	renderEntity.lodScale = 1.0f;
	// WP-J21, WP-J27: neither is in the stream ( its format is unchanged ). An idLight sets both again from its dict, on its
	// visual model in its Restore and on its modelTarget by an event once every object is restored; every other entity gets
	// the defaults: it glows, with the view's bloom ( a cleared style )
	renderEntity.noGlow = false;
	renderEntity.entityFlags = RE_FLAG_NONE;		// H7: not in save stream; clear to default on restore
	memset( &renderEntity.bloomStyle, 0, sizeof( renderEntity.bloomStyle ) );
	ReadModel( renderEntity.hModel );

	ReadInt( renderEntity.entityNum );
	ReadInt( renderEntity.bodyId );

	ReadBounds( renderEntity.bounds );

	// callback is set by class's Restore function
	renderEntity.callback = NULL;
	renderEntity.callbackData = NULL;

	ReadInt( renderEntity.suppressSurfaceInViewID );
	ReadInt( renderEntity.suppressShadowInViewID );
	ReadInt( renderEntity.suppressShadowInLightID );
	ReadInt( renderEntity.allowSurfaceInViewID );

	ReadVec3( renderEntity.origin );
	ReadMat3( renderEntity.axis );

	ReadMaterial( renderEntity.customShader );
	ReadMaterial( renderEntity.referenceShader );
	ReadSkin( renderEntity.customSkin );

	ReadInt( index );
	renderEntity.referenceSound = gameSoundWorld->EmitterForIndex( index );

	for( i = 0; i < MAX_ENTITY_SHADER_PARMS; i++ )
	{
		ReadFloat( renderEntity.shaderParms[ i ] );
	}

	for( i = 0; i < MAX_RENDERENTITY_GUI; i++ )
	{
		ReadUserInterface( renderEntity.gui[ i ] );
	}

	// idEntity will restore "cameraTarget", which will be used in idEntity::Present to restore the remoteRenderView
	renderEntity.remoteRenderView = NULL;

	renderEntity.joints = NULL;
	renderEntity.numJoints = 0;
	renderEntity.poseSortKey = 0;
	renderEntity.poseVersionPtr = NULL;
	renderEntity.poseVersion = 0;

	ReadFloat( renderEntity.modelDepthHack );

	ReadBool( renderEntity.noSelfShadow );
	ReadBool( renderEntity.noShadow );
	ReadBool( renderEntity.noDynamicInteractions );
	ReadBool( renderEntity.weaponDepthHack );

	ReadInt( renderEntity.forceUpdate );

	ReadInt( renderEntity.timeGroup );
	ReadInt( renderEntity.xrayIndex );
}

/*
================
idRestoreGame::ReadRenderLight
================
*/
void idRestoreGame::ReadRenderLight( renderLight_t& renderLight )
{
	int index;
	int i;

	//puncho start - stream-trace (P1-A1c, K3): the struct scope WriteRenderLight opened
	if( streamTrace != NULL && streamTrace->EnterStruct( "renderLight_t" ) )
	{
		ReadRenderLight( renderLight );
		streamTrace->EndScope();
		return;
	}
	//puncho end

	renderLight.maxVisDist = renderLight.minVisPixels = 0.0f;
	renderLight.primarySun = false;		// X0: neither field is in the stream; an idLight re-reads both from its dict,
	renderLight.forwardMode = 0;			// every other owner ( an FX light restored into uncleared memory ) gets the defaults
	renderLight.volumetricMode = 0;		// V2: the same
	renderLight.fogAlbedo = 0.0f;			// V4: the same
	renderLight.fogEmissionBias = 0.0f;	// V7: the same ( glow 1 )
	renderLight.fogEdge = 0.0f;				// V7: the same ( hard sides )
	renderLight.noGlow = false;				// WP-J21: the same ( emit_glow 1 )
	renderLight.lampRadius = 0.0f;			// WP-J10: the same ( a point )
	renderLight.shadowSoftness = 0.0f;		// WP-J10: the same ( absent )
	renderLight.sunAngle = 0.0f;			// WP-J10: the same ( a point )
	renderLight.bounceSet = 0;				// WP-J29: the same ( the baked base; idLight::RestoreRenderLight derives its key again )
	renderLight.bounceId = 0;				// WP-J29: the same ( its identity, derived again with the key )
	renderLight.causticMode = 0;			// WP-J16: derived again by idLight::RestoreRenderLight from spawnArgs
	renderLight.causticAmp8 = 0;
	renderLight.noSpecularDiffuseOnly = false;
	renderLight.bouncePad[0] = 0;
	renderLight.mediaShadows = 0;			// WP-L1: reserved 0 in Phase 0
	renderLight.fogAlbedoOwn = 0;			// TRACK J ( WP-J23 ): the same ( no key: the cvar's albedo; idLight reads its key again )
	renderLight.dynamicShadowFlags = RL_DYNSHADOW_NONE;
	ReadMat3( renderLight.axis );
	ReadVec3( renderLight.origin );

	ReadInt( renderLight.suppressLightInViewID );
	ReadInt( renderLight.allowLightInViewID );
	ReadBool( renderLight.noShadows );
	ReadBool( renderLight.noSpecular );
	ReadBool( renderLight.pointLight );
	ReadBool( renderLight.parallel );

	ReadVec3( renderLight.lightRadius );
	ReadVec3( renderLight.lightCenter );

	ReadVec3( renderLight.target );
	ReadVec3( renderLight.right );
	ReadVec3( renderLight.up );
	ReadVec3( renderLight.start );
	ReadVec3( renderLight.end );

	ReadInt( renderLight.lightId );

	ReadMaterial( renderLight.shader );

	for( i = 0; i < MAX_ENTITY_SHADER_PARMS; i++ )
	{
		ReadFloat( renderLight.shaderParms[ i ] );
	}

	ReadInt( index );
	renderLight.referenceSound = gameSoundWorld->EmitterForIndex( index );

	//puncho start - saves from BUILD_NUMBER_SAVE_VERSION_MATH_LIGHTS ( 1404 ) to 1431 hold the math light
	// block here, as WriteRenderLight wrote it before BUILD_NUMBER_SAVE_VERSION_NO_MATH_LIGHTS: one bool,
	// three ints, seven floats, one bool. It is read and dropped, so such a light comes back as a
	// texture light, or as an emitter when the emitter block below says so
	if( GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_MATH_LIGHTS && GetBuildNumber() < BUILD_NUMBER_SAVE_VERSION_NO_MATH_LIGHTS )
	{
		bool	dropBool;
		int		dropInt;
		float	dropFloat;

		ReadBool( dropBool );		// enabled
		ReadInt( dropInt );			// type
		ReadInt( dropInt );			// falloff
		ReadInt( dropInt );			// pattern
		for( i = 0; i < 7; i++ )
		{
			ReadFloat( dropFloat );	// falloffExp, innerRadius, shapeExp, penumbra, patternStrength, patternScale, patternPhase
		}
		ReadBool( dropBool );		// energyClamp
	}
	//puncho end

	//puncho start - emitter block, the mirror of WriteRenderLight: the flag, then the rest only when it is
	// set. A disabled block, and a save from before emitters, read as the cleared block the parse makes;
	// the pad is not in the stream and stays 0
	emitterData_t& e = renderLight.emitter;
	memset( &e, 0, sizeof( e ) );
	if( GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_EMITTERS )
	{
		ReadBool( e.enabled );
		if( e.enabled )
		{
			ReadInt( e.shape );
			ReadInt( e.falloff );
			ReadInt( e.pattern );
			ReadInt( e.effect );
			ReadFloat( e.size );
			ReadFloat( e.start );
			ReadFloat( e.coneH );
			ReadFloat( e.coneV );
			ReadFloat( e.tanHalfH );
			ReadFloat( e.tanHalfV );
			ReadFloat( e.penumbra );
			ReadFloat( e.squareness );
			ReadFloat( e.patternStrength );
			ReadFloat( e.patternScale );
			ReadFloat( e.patternPhase );
			ReadFloat( e.effectSpeed );
			ReadFloat( e.effectAmount );
			ReadFloat( e.effectPhase );
			ReadBool( e.energyClamp );
			// TRACK J ( WP-J26 ): emit_texture; an older save's emitter is today's ( 0 ). A value past 2 from a damaged stream is 0, as
			// the parse reads one
			if( GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_EMIT_TEXTURE )
			{
				ReadByte( e.textureMode );
				if( e.textureMode >= EMT_COUNT )
				{
					e.textureMode = EMT_OWN;
				}
			}
		}
	}
	//puncho end
}

// RB begin
void idRestoreGame::ReadRenderEnvprobe( renderEnvironmentProbe_t& renderEnvprobe )
{
	ReadVec3( renderEnvprobe.origin );

	ReadInt( renderEnvprobe.suppressEnvprobeInViewID );
	ReadInt( renderEnvprobe.allowEnvprobeInViewID );

	for( int i = 0; i < MAX_ENTITY_SHADER_PARMS; i++ )
	{
		ReadFloat( renderEnvprobe.shaderParms[ i ] );
	}
}
// RB end

/*
================
idRestoreGame::ReadRefSound
================
*/
void idRestoreGame::ReadRefSound( refSound_t& refSound )
{
	int		index;
	ReadInt( index );

	refSound.referenceSound = gameSoundWorld->EmitterForIndex( index );
	ReadVec3( refSound.origin );
	ReadInt( refSound.listenerId );
	ReadSoundShader( refSound.shader );
	ReadFloat( refSound.diversity );
	ReadBool( refSound.waitfortrigger );

	ReadFloat( refSound.parms.minDistance );
	ReadFloat( refSound.parms.maxDistance );
	ReadFloat( refSound.parms.volume );
	ReadFloat( refSound.parms.shakes );
	ReadInt( refSound.parms.soundShaderFlags );
	ReadInt( refSound.parms.soundClass );
#if defined( USE_SOUND_MIXER )
	//puncho start - DL3r (R-DL-5): a tagged record's raw follows soundClass when its flag says so, and the wire's bits
	// never reach the game; an untagged record holds none (idEntity::Restore takes the old owner's s_energy again)
	refSound.parms.energy = 0.0f;
	if( taggedRecords )
	{
		const int wireBits = refSound.parms.soundShaderFlags & SAVE_WIRE_FLAGS;
		refSound.parms.soundShaderFlags &= ~SAVE_WIRE_FLAGS;
		if( ( wireBits & SAVE_WIRE_FLAG_ENERGY ) != 0 )
		{
			ReadFloat( refSound.parms.energy );
		}
	}
	//puncho end
#endif
}

/*
================
idRestoreGame::ReadRenderView
================
*/
void idRestoreGame::ReadRenderView( renderView_t& view )
{
	int i;

	ReadInt( view.viewID );
	ReadInt( i /* view.x */ );
	ReadInt( i /* view.y */ );
	ReadInt( i /* view.width */ );
	ReadInt( i /* view.height */ );

	ReadFloat( view.fov_x );
	ReadFloat( view.fov_y );
	ReadVec3( view.vieworg );
	ReadMat3( view.viewaxis );

	ReadBool( view.cramZNear );

	ReadInt( view.time[0] );

	for( i = 0; i < MAX_GLOBAL_SHADER_PARMS; i++ )
	{
		ReadFloat( view.shaderParms[ i ] );
	}

	// WP-J1: not saved; the effect that sets it brings its term back in its next frame
	view.exposureStops = 0.0f;
}

/*
=================
idRestoreGame::ReadUsercmd
=================
*/
void idRestoreGame::ReadUsercmd( usercmd_t& usercmd )
{
	//puncho start - stream-trace (P1-A1c, K3): the struct scope WriteUsercmd opened
	if( streamTrace != NULL && streamTrace->EnterStruct( "usercmd_t" ) )
	{
		ReadUsercmd( usercmd );
		streamTrace->EndScope();
		return;
	}
	//puncho end

	ReadByte( usercmd.buttons );
	ReadSignedChar( usercmd.forwardmove );
	ReadSignedChar( usercmd.rightmove );
	ReadShort( usercmd.angles[0] );
	ReadShort( usercmd.angles[1] );
	ReadShort( usercmd.angles[2] );
	ReadShort( usercmd.mx );
	ReadShort( usercmd.my );
	ReadByte( usercmd.impulse );
	ReadByte( usercmd.impulseSequence );
}

/*
===================
idRestoreGame::ReadContactInfo
===================
*/
void idRestoreGame::ReadContactInfo( contactInfo_t& contactInfo )
{
	ReadInt( ( int& )contactInfo.type );
	ReadVec3( contactInfo.point );
	ReadVec3( contactInfo.normal );
	ReadFloat( contactInfo.dist );
	ReadInt( contactInfo.contents );
	ReadMaterial( contactInfo.material );
	ReadInt( contactInfo.modelFeature );
	ReadInt( contactInfo.trmFeature );
	ReadInt( contactInfo.entityNum );
	ReadInt( contactInfo.id );
}

/*
===================
idRestoreGame::ReadTrace
===================
*/
void idRestoreGame::ReadTrace( trace_t& trace )
{
	ReadFloat( trace.fraction );
	ReadVec3( trace.endpos );
	ReadMat3( trace.endAxis );
	ReadContactInfo( trace.c );
}

/*
 ===================
 idRestoreGame::ReadTraceModel
 ===================
 */
void idRestoreGame::ReadTraceModel( idTraceModel& trace )
{
	int j, k;

	ReadInt( ( int& )trace.type );
	ReadInt( trace.numVerts );
	for( j = 0; j < MAX_TRACEMODEL_VERTS; j++ )
	{
		ReadVec3( trace.verts[j] );
	}
	ReadInt( trace.numEdges );
	for( j = 0; j < ( MAX_TRACEMODEL_EDGES + 1 ); j++ )
	{
		ReadInt( trace.edges[j].v[0] );
		ReadInt( trace.edges[j].v[1] );
		ReadVec3( trace.edges[j].normal );
	}
	ReadInt( trace.numPolys );
	for( j = 0; j < MAX_TRACEMODEL_POLYS; j++ )
	{
		ReadVec3( trace.polys[j].normal );
		ReadFloat( trace.polys[j].dist );
		ReadBounds( trace.polys[j].bounds );
		ReadInt( trace.polys[j].numEdges );
		for( k = 0; k < MAX_TRACEMODEL_POLYEDGES; k++ )
		{
			ReadInt( trace.polys[j].edges[k] );
		}
	}
	ReadVec3( trace.offset );
	ReadBounds( trace.bounds );
	ReadBool( trace.isConvex );
	// padding win32 native structs
	char tmp[3];
	file->Read( tmp, 3 );
	//puncho start - stream-trace (P1-A1c, K1): the padding bypasses the primitives, one OPAQUE entry
	if( streamTrace != NULL )
	{
		streamTrace->Primitive( SP_OPAQUE, sizeof( tmp ), 0 );
	}
	//puncho end
}

/*
=====================
idRestoreGame::ReadClipModel
=====================
*/
void idRestoreGame::ReadClipModel( idClipModel*& clipModel )
{
	bool restoreClipModel;

	ReadBool( restoreClipModel );
	if( restoreClipModel )
	{
		clipModel = new( TAG_SAVEGAMES ) idClipModel();
		//puncho start - stream-trace (P1-A1c, K3): the scope WriteClipModel opened
		if( streamTrace != NULL )
		{
			streamTrace->BeginScope( "idClipModel" );
			clipModel->Restore( this );
			streamTrace->EndScope();
		}
		else
		{
			clipModel->Restore( this );
		}
		//puncho end
	}
	else
	{
		clipModel = NULL;
	}
}

/*
=====================
idRestoreGame::ReadSoundCommands
=====================
*/
void idRestoreGame::ReadSoundCommands()
{
	gameSoundWorld->StopAllSounds();

	//puncho start - stream-trace (P1-A1c, K1): the sound world bypasses the primitives, one OPAQUE entry in <sound>
	if( streamTrace != NULL )
	{
		streamTrace->BeginScope( "<sound>" );
		const int start = streamTrace->Tell();
#if defined( USE_SOUND_MIXER )
		//puncho - DLvt (AXDLEB-21, DR-586): renamed Wire, the base's last virtual
		gameSoundWorld->ReadFromSaveGameWire( file, wire );	//puncho - DL3r (R-DL-5): the records' layout by the wire
#else
		gameSoundWorld->ReadFromSaveGame( file );
#endif
		streamTrace->Opaque( start );
		streamTrace->EndScope();
		return;
	}
	//puncho end

#if defined( USE_SOUND_MIXER )
	//puncho - DLvt (AXDLEB-21, DR-586): renamed Wire, the base's last virtual
	gameSoundWorld->ReadFromSaveGameWire( file, wire );	//puncho - DL3r (R-DL-5): as the traced call
#else
	gameSoundWorld->ReadFromSaveGame( file );
#endif
}
