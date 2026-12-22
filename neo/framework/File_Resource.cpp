/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2024 Robert Beckebans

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

#include "../sound/WaveFile.h"
#include "../renderer/CmdlineProgressbar.h"

/*
================================================================================================

idResourceContainer

================================================================================================
*/

/*
========================
idResourceCacheEntry::ReadValidated
========================
*/
bool idResourceCacheEntry::ReadValidated( idFile* f, uint64 containerFileLen )
{
	Clear();
	if( f == NULL )
	{
		return false;
	}

	int32 strLen = 0;
	if( CacheFile_BytesLeft( f ) < 4 || f->ReadInt( strLen ) != 4 )
	{
		return false;
	}
	if( strLen < 0 || strLen > 255 )
	{
		return false;
	}
	if( CacheFile_BytesLeft( f ) < ( int64 )strLen + 8 )
	{
		return false;
	}

	char tmp[256];
	if( strLen > 0 )
	{
		if( f->Read( tmp, strLen ) != strLen )
		{
			return false;
		}
		if( memchr( tmp, '\0', ( size_t )strLen ) != NULL )
		{
			return false;
		}
	}
	tmp[strLen] = '\0';
	filename = tmp;

	if( f->ReadBig( offset ) != sizeof( offset ) )
	{
		Clear();
		return false;
	}
	if( f->ReadBig( length ) != sizeof( length ) )
	{
		Clear();
		return false;
	}
	if( offset < 0 || length < 0 ||
		( uint64 )offset > containerFileLen ||
		( uint64 )length > containerFileLen - ( uint64 )offset )
	{
		Clear();
		return false;
	}
	return true;
}

/*
========================
ResourceContainer_ValidateHeader
========================
*/
bool ResourceContainer_ValidateHeader( uint64 fileLen, uint32 magic, int tableOffset, int tableLength, int& outMaxEntries )
{
	outMaxEntries = 0;
	if( fileLen < 12ULL )
	{
		return false;
	}
	if( magic != RESOURCE_FILE_MAGIC )
	{
		return false;
	}
	if( tableOffset < 12 )
	{
		return false;
	}
	if( tableLength < 4 || tableLength > 128 * 1024 * 1024 )
	{
		return false;
	}
	if( ( uint64 )tableOffset > fileLen || ( uint64 )tableLength > fileLen - ( uint64 )tableOffset )
	{
		return false;
	}
	outMaxEntries = Min( 1 << 20, ( tableLength - 4 ) / 12 );
	return true;
}

/*
========================
idResourceContainer::Init
========================
*/
bool idResourceContainer::Init( const char* fullOSPath, const char* relativeFileName, bool quietIfMissing )
{
	posFile.Close();
	cacheTable.Clear();
	cacheHash.Clear();
	fileName.Empty();
	osPath.Clear();
	cachedFileSize = 0;
	cachedMtime = 0;
	tableOffset = 0;
	tableLength = 0;
	resourceMagic = 0;
	numFileResources = 0;

	if( fullOSPath == NULL || fullOSPath[ 0 ] == '\0' )
	{
		if( !quietIfMissing )
		{
			idLib::Warning( "Unable to open resource file: empty path" );
		}
		return false;
	}

	if( !posFile.Open( fullOSPath ) )
	{
		if( !quietIfMissing )
		{
			idLib::Warning( "Unable to open resource file %s", fullOSPath );
		}
		return false;
	}

	if( !posFile.GetFileSizeAndTime( cachedFileSize, cachedMtime ) )
	{
		idLib::Warning( "Unable to stat resource file %s", fullOSPath );
		posFile.Close();
		return false;
	}

	byte hdrBuf[12];
	if( posFile.ReadAt( 0, hdrBuf, sizeof( hdrBuf ), false ) != ( int64 )sizeof( hdrBuf ) )
	{
		idLib::Warning( "Resource file %s is truncated (< 12 bytes)", fullOSPath );
		posFile.Close();
		return false;
	}

	uint32 magic = 0;
	int tOffset = 0;
	int tLength = 0;
	memcpy( &magic, hdrBuf + 0, sizeof( magic ) );
	memcpy( &tOffset, hdrBuf + 4, sizeof( tOffset ) );
	memcpy( &tLength, hdrBuf + 8, sizeof( tLength ) );
	idSwap::Big( magic );
	idSwap::Big( tOffset );
	idSwap::Big( tLength );

	int maxEntries = 0;
	if( !ResourceContainer_ValidateHeader( cachedFileSize, magic, tOffset, tLength, maxEntries ) )
	{
		idLib::Warning( "Invalid resource file header in %s (magic=0x%08x tableOffset=%d tableLength=%d fileSize=%llu)",
						fullOSPath, magic, tOffset, tLength, ( unsigned long long )cachedFileSize );
		posFile.Close();
		return false;
	}

	resourceMagic = magic;
	tableOffset = tOffset;
	tableLength = tLength;

	// Read the directory table into a single temporary memory buffer
	char* const buf = ( char* )Mem_Alloc( ( size_t )tableLength, TAG_RESOURCE );
	if( buf == NULL )
	{
		posFile.Close();
		return false;
	}

	if( posFile.ReadAt( ( uint64 )tableOffset, buf, ( size_t )tableLength, false ) != ( int64 )tableLength )
	{
		idLib::Warning( "Failed to read resource table from %s", fullOSPath );
		Mem_Free( buf );
		posFile.Close();
		return false;
	}

	idFile_Memory memFile( "resourceHeader", ( const char* )buf, tableLength );

	int parsedNum = 0;
	if( memFile.ReadBig( parsedNum ) != sizeof( parsedNum ) || parsedNum < 0 || parsedNum > maxEntries )
	{
		idLib::Warning( "Invalid resource entry count %d (max %d) in %s", parsedNum, maxEntries, fullOSPath );
		Mem_Free( buf );
		posFile.Close();
		return false;
	}

	numFileResources = parsedNum;
	cacheTable.SetNum( numFileResources );

	for( int i = 0; i < numFileResources; i++ )
	{
		idResourceCacheEntry& rt = cacheTable[ i ];
		if( !rt.ReadValidated( &memFile, cachedFileSize ) )
		{
			idLib::Warning( "Corrupt resource entry %d/%d in %s", i, numFileResources, fullOSPath );
			Mem_Free( buf );
			cacheTable.Clear();
			cacheHash.Clear();
			numFileResources = 0;
			posFile.Close();
			return false;
		}
		rt.filename.BackSlashesToSlashes();
		rt.filename.ToLower();
		rt.owner = this;

		// idHashIndex::Add inserts at bucket head so duplicate retail names resolve last-wins.
		const int key = cacheHash.GenerateKey( rt.filename, false );
		cacheHash.Add( key, i );
	}
	Mem_Free( buf );

	osPath = fullOSPath;
	fileName = ( relativeFileName != NULL && relativeFileName[ 0 ] != '\0' ) ? relativeFileName : fullOSPath;

	return true;
}


/*
========================
idResourceContainer::WriteManifestFile
========================
*/
void idResourceContainer::WriteManifestFile( const char* name, const idStrList& list )
{
	idStr filename( name );
	filename.SetFileExtension( "manifest" );
	filename.Insert( "maps/", 0 );
	idFile* outFile = fileSystem->OpenFileWrite( filename );
	if( outFile != NULL )
	{
		int num = list.Num();
		outFile->WriteBig( num );
		for( int i = 0; i < num; i++ )
		{
			outFile->WriteString( list[ i ] );
		}
		delete outFile;
	}
}

/*
========================
idResourceContainer::ReadManifestFile
========================
*/
int idResourceContainer::ReadManifestFile( const char* name, idStrList& list )
{
	idFile* inFile = fileSystem->OpenFileRead( name );
	if( inFile != NULL )
	{
		list.SetGranularity( 16384 );
		idStr str;
		int num = 0;
		list.Clear();
		if( inFile->ReadBig( num ) == sizeof( num ) && num >= 0 && num <= 1000000 && CacheFile_Fits( inFile, num, 4, 1000000 ) )
		{
			for( int i = 0; i < num; i++ )
			{
				if( !CacheFile_ReadString( inFile, str, MAX_OSPATH ) )
				{
					list.Clear();
					break;
				}
				list.Append( str );
			}
		}
		delete inFile;
	}
	return list.Num();
}


/*
========================
idResourceContainer::UpdateResourceFile
========================
*/
void idResourceContainer::UpdateResourceFile( const char* _filename, const idStrList& _filesToUpdate )
{
	idFile* outFile = fileSystem->OpenFileWrite( va( "%s.new", _filename ) );
	if( outFile == NULL )
	{
		idLib::Warning( "Unable to open resource file %s or new output file", _filename );
		return;
	}

	uint32 magic = 0;
	int _tableOffset = 0;
	int _tableLength = 0;
	idList< idResourceCacheEntry > entries;
	idStrList filesToUpdate = _filesToUpdate;

	idFile* inFile = fileSystem->OpenFileRead( _filename );
	if( inFile == NULL )
	{
		magic = RESOURCE_FILE_MAGIC;

		outFile->WriteBig( magic );
		outFile->WriteBig( _tableOffset );
		outFile->WriteBig( _tableLength );

	}
	else
	{
		const int64 inFileLen64 = inFile->Length64();
		int maxEntries = 0;
		if( inFileLen64 < 12 ||
			inFile->ReadBig( magic ) != sizeof( magic ) ||
			inFile->ReadBig( _tableOffset ) != sizeof( _tableOffset ) ||
			inFile->ReadBig( _tableLength ) != sizeof( _tableLength ) ||
			!ResourceContainer_ValidateHeader( ( uint64 )inFileLen64, magic, _tableOffset, _tableLength, maxEntries ) )
		{
			idLib::Warning( "UpdateResourceFile: invalid header in %s", _filename );
			delete inFile;
			delete outFile;
			return;
		}

		// read this into a memory buffer with a single read
		char* const buf = ( char* )Mem_Alloc( ( size_t )_tableLength, TAG_RESOURCE );
		if( buf == NULL ||
			inFile->Seek64( ( int64 )_tableOffset, FS_SEEK_SET ) != 0 ||
			inFile->Read( buf, _tableLength ) != _tableLength )
		{
			idLib::Warning( "UpdateResourceFile: failed reading table in %s", _filename );
			Mem_Free( buf );
			delete inFile;
			delete outFile;
			return;
		}
		idFile_Memory memFile( "resourceHeader", ( const char* )buf, _tableLength );

		int _numFileResources = 0;
		if( memFile.ReadBig( _numFileResources ) != sizeof( _numFileResources ) ||
			_numFileResources < 0 || _numFileResources > maxEntries )
		{
			idLib::Warning( "UpdateResourceFile: invalid entry count %d in %s", _numFileResources, _filename );
			Mem_Free( buf );
			delete inFile;
			delete outFile;
			return;
		}

		entries.SetNum( _numFileResources );
		for( int i = 0; i < _numFileResources; i++ )
		{
			if( !entries[ i ].ReadValidated( &memFile, ( uint64 )inFileLen64 ) )
			{
				idLib::Warning( "UpdateResourceFile: corrupt entry %d/%d in %s", i, _numFileResources, _filename );
				Mem_Free( buf );
				delete inFile;
				delete outFile;
				return;
			}
		}

		outFile->WriteBig( magic );
		outFile->WriteBig( _tableOffset );
		outFile->WriteBig( _tableLength );

		for( int i = 0; i < _numFileResources; i++ )
		{
			idLib::Printf( "examining %s\n", entries[ i ].filename.c_str() );
			byte* fileData = NULL;

			for( int j = filesToUpdate.Num() - 1; j >= 0; j-- )
			{
				if( filesToUpdate[ j ].Icmp( entries[ i ].filename ) == 0 )
				{
					idFile* newFile = fileSystem->OpenFileReadMemory( filesToUpdate[ j ] );
					if( newFile != NULL )
					{
						idLib::Printf( "Updating %s\n", filesToUpdate[ j ].c_str() );
						entries[ i ].length = newFile->Length();
						if( entries[ i ].length > 0 )
						{
							fileData = ( byte* )Mem_Alloc( ( size_t )entries[ i ].length, TAG_TEMP );
							newFile->Read( fileData, entries[ i ].length );
						}
						delete newFile;
					}
					filesToUpdate.RemoveIndex( j );
				}
			}

			if( fileData == NULL && entries[ i ].length > 0 )
			{
				inFile->Seek64( ( int64 )entries[ i ].offset, FS_SEEK_SET );
				fileData = ( byte* )Mem_Alloc( ( size_t )entries[ i ].length, TAG_TEMP );
				inFile->Read( fileData, entries[ i ].length );
			}

			entries[ i ].offset = outFile->Tell();
			if( entries[ i ].length > 0 && fileData != NULL )
			{
				outFile->Write( ( void* )fileData, entries[ i ].length );
			}

			Mem_Free( fileData );
		}

		Mem_Free( buf );
	}

	while( filesToUpdate.Num() > 0 )
	{
		idFile* newFile = fileSystem->OpenFileReadMemory( filesToUpdate[ 0 ] );
		if( newFile != NULL )
		{
			idLib::Printf( "Appending %s\n", filesToUpdate[ 0 ].c_str() );
			idResourceCacheEntry rt;
			rt.filename = filesToUpdate[ 0 ];
			rt.length = newFile->Length();
			byte* fileData = ( byte* )Mem_Alloc( rt.length, TAG_TEMP );
			newFile->Read( fileData, rt.length );
			int idx = entries.Append( rt );
			if( idx >= 0 )
			{
				entries[ idx ].offset = outFile->Tell();
				outFile->Write( ( void* )fileData, entries[ idx ].length );
			}
			delete newFile;
			Mem_Free( fileData );
		}
		filesToUpdate.RemoveIndex( 0 );
	}

	_tableOffset = outFile->Tell();
	outFile->WriteBig( entries.Num() );

	// write the individual resource entries
	for( int i = 0; i < entries.Num(); i++ )
	{
		entries[ i ].Write( outFile );
	}

	// go back and write the header offsets again, now that we have file offsets and lengths
	_tableLength = outFile->Tell() - _tableOffset;
	outFile->Seek( 0, FS_SEEK_SET );
	outFile->WriteBig( magic );
	outFile->WriteBig( _tableOffset );
	outFile->WriteBig( _tableLength );

	delete outFile;
	delete inFile;
}

/*
========================
idResourceContainer::ExtractResourceFile
========================
*/
void idResourceContainer::ExtractResourceFile( const char* _fileName, const char* _outPath, bool _copyWavs, bool _all )
{
	idFile* inFile = fileSystem->OpenFileRead( _fileName );

	if( inFile == NULL )
	{
		idLib::Warning( "Unable to open resource file %s", _fileName );
		return;
	}

	const int64 inFileLen64 = inFile->Length64();
	uint32 magic = 0;
	int _tableOffset = 0;
	int _tableLength = 0;
	int maxEntries = 0;
	if( inFileLen64 < 12 ||
		inFile->ReadBig( magic ) != sizeof( magic ) ||
		inFile->ReadBig( _tableOffset ) != sizeof( _tableOffset ) ||
		inFile->ReadBig( _tableLength ) != sizeof( _tableLength ) ||
		!ResourceContainer_ValidateHeader( ( uint64 )inFileLen64, magic, _tableOffset, _tableLength, maxEntries ) )
	{
		idLib::Warning( "ExtractResourceFile: invalid resource header in %s", _fileName );
		delete inFile;
		return;
	}

	common->Printf( "extracting resource file %s\n", _fileName );

	// read this into a memory buffer with a single read
	char* const buf = ( char* )Mem_Alloc( ( size_t )_tableLength, TAG_RESOURCE );
	if( buf == NULL ||
		inFile->Seek64( ( int64 )_tableOffset, FS_SEEK_SET ) != 0 ||
		inFile->Read( buf, _tableLength ) != _tableLength )
	{
		idLib::Warning( "ExtractResourceFile: failed reading table in %s", _fileName );
		Mem_Free( buf );
		delete inFile;
		return;
	}
	idFile_Memory memFile( "resourceHeader", ( const char* )buf, _tableLength );

	int _numFileResources = 0;
	if( memFile.ReadBig( _numFileResources ) != sizeof( _numFileResources ) ||
		_numFileResources < 0 || _numFileResources > maxEntries )
	{
		idLib::Warning( "ExtractResourceFile: invalid entry count %d in %s", _numFileResources, _fileName );
		Mem_Free( buf );
		delete inFile;
		return;
	}

#if !defined( TYPEINFOPROJECT ) && !defined( DMAP )
	CommandlineProgressBar progressBar( _numFileResources, renderSystem->GetWidth(), renderSystem->GetHeight() );
	if( _copyWavs )
	{
		progressBar.Start();
	}
#endif

	for( int i = 0; i < _numFileResources; i++ )
	{
		idResourceCacheEntry rt;
		if( !rt.ReadValidated( &memFile, ( uint64 )inFileLen64 ) )
		{
			idLib::Warning( "ExtractResourceFile: corrupt entry %d/%d in %s", i, _numFileResources, _fileName );
			break;
		}
		// Reject unsafe paths before slash normalization
		if( rt.filename.IsEmpty() ||
			rt.filename[ 0 ] == '/' ||
			rt.filename.Find( '\\' ) >= 0 ||
			rt.filename.Find( ':' ) >= 0 ||
			rt.filename.Find( ".." ) >= 0 )
		{
			idLib::Warning( "ExtractResourceFile: rejecting unsafe path '%s' in %s", rt.filename.c_str(), _fileName );
			continue;
		}
		rt.filename.BackSlashesToSlashes();
		rt.filename.ToLower();
		byte* fbuf = NULL;

		if( _copyWavs && ( rt.filename.Find( ".idwav" ) >= 0 ||  rt.filename.Find( ".idxma" ) >= 0 ||  rt.filename.Find( ".idmsf" ) >= 0 ) )
		{
#if !defined( TYPEINFOPROJECT ) && !defined( DMAP )
			idFileLocal fileIn( fileSystem->OpenFileReadMemory( rt.filename ) );
			if( fileIn != NULL )
			{
				struct sampleBuffer_t
				{
					void* buffer;
					int bufferSize;
					int numSamples;
				};

				ID_TIME_T		timestamp;
				bool			loaded;
				int				playBegin;
				int				playLength;
				idWaveFile::waveFmt_t	format;
				idList<byte, TAG_AMPLITUDE> amplitude;
				int				totalBufferSize;
				idList<sampleBuffer_t, TAG_AUDIO> buffers;

				uint32 magic;
				fileIn->ReadBig( magic );
				fileIn->ReadBig( timestamp );
				fileIn->ReadBig( loaded );
				fileIn->ReadBig( playBegin );
				fileIn->ReadBig( playLength );
				idWaveFile::ReadWaveFormatDirect( format, fileIn );

				int num;
				fileIn->ReadBig( num );
				amplitude.Clear();
				amplitude.SetNum( num );

				fileIn->Read( amplitude.Ptr(), amplitude.Num() );

				fileIn->ReadBig( totalBufferSize );
				fileIn->ReadBig( num );
				buffers.SetNum( num );

				for( int i = 0; i < num; i++ )
				{
					fileIn->ReadBig( buffers[ i ].numSamples );
					fileIn->ReadBig( buffers[ i ].bufferSize );
					buffers[ i ].buffer = Mem_Alloc( buffers[ i ].bufferSize, TAG_AUDIO );
					fileIn->Read( buffers[ i ].buffer, buffers[ i ].bufferSize );
					//buffers[ i ].buffer = GPU_CONVERT_CPU_TO_CPU_CACHED_READONLY_ADDRESS( buffers[ i ].buffer );
				}

				// write it as .wav file
				if( format.basic.formatTag == idWaveFile::FORMAT_ADPCM )
				{
					rt.filename.SetFileExtension( "wav" );
					rt.filename.Replace( "generated/", "" );

					idStr outName = _outPath;
					outName.AppendPath( rt.filename );
					idFileLocal fileOut( fileSystem->OpenExplicitFileWrite( outName ) );
					if( fileOut != NULL )
					{
						//common->Printf( "writing %s\n", outName.c_str() );

						uint32 fileSize = 12 + 24 + 2 + format.extraSize + 8 + totalBufferSize;
						fileSize -= 8;

						idWaveFile::WriteHeaderDirect( fileSize, fileOut );
						idWaveFile::WriteWaveFormatDirect( format, fileOut, true );
						idWaveFile::WriteDataDirect( ( char* ) buffers[ 0 ].buffer, totalBufferSize, fileOut );
					}
				}

				for( int i = 0; i < num; i++ )
				{
					Mem_Free( buffers[ i ].buffer );
				}
			}
#endif
		}
		else
		{
			// RB: filter out all unwanted binary files
			if( !_all && (
						rt.filename.IcmpPrefix( "renderprogs" ) == 0 ||
						rt.filename.IcmpPrefix( "generated" ) == 0 )
					/*
					rt.filename.Find( ".bcmodel") >= 0 ||
					rt.filename.Find( ".bcanim") >= 0 ||
					rt.filename.Find( ".bmd5mesh") >= 0 ||
					rt.filename.Find( ".bmd5anim") >= 0 ||
					rt.filename.Find( ".bimage") >= 0 ||
					rt.filename.Find( ".base") >= 0 ||
					rt.filename.Find( ".blwo") >= 0 ||
					rt.filename.Find( ".bprt") >= 0 ||
					rt.filename.Find( ".bswf") >= 0 )*/ )
			{
				continue;
			}

			if( rt.length > 0 )
			{
				if( inFile->Seek64( ( int64 )rt.offset, FS_SEEK_SET ) != 0 )
				{
					continue;
				}
				fbuf = ( byte* )Mem_Alloc( ( size_t )rt.length, TAG_RESOURCE );
				if( fbuf == NULL || inFile->Read( fbuf, rt.length ) != rt.length )
				{
					Mem_Free( fbuf );
					continue;
				}
			}

			idStr outName = _outPath;
			outName.AppendPath( rt.filename );
			idFile* outFile = fileSystem->OpenExplicitFileWrite( outName );
			if( outFile != NULL )
			{
				if( rt.length > 0 && fbuf != NULL )
				{
					outFile->Write( ( byte* )fbuf, rt.length );
				}
				delete outFile;
			}
			Mem_Free( fbuf );
		}

#if !defined( TYPEINFOPROJECT ) && !defined( DMAP )
		if( _copyWavs )
		{
			progressBar.Increment( true );
		}
#endif
	}
	delete inFile;
	Mem_Free( buf );
}



/*
========================
idResourceContainer::Open
========================
*/
void idResourceContainer::WriteResourceFile( const char* manifestName, const idStrList& manifest, const bool& _writeManifest )
{

	if( manifest.Num() == 0 )
	{
		return;
	}

	idLib::Printf( "Writing resource file %s\n", manifestName );

	// build multiple output files at 1GB each
	idList < idStrList > outPutFiles;

	idFileManifest outManifest;
	int64 size = 0;
	idStrList flist;
	flist.SetGranularity( 16384 );
	for( int i = 0; i < manifest.Num(); i++ )
	{
		flist.Append( manifest[ i ] );
		size += fileSystem->GetFileLength( manifest[ i ] );
		if( size > 1024 * 1024 * 1024 )
		{
			outPutFiles.Append( flist );
			size = 0;
			flist.Clear();
		}
		outManifest.AddFile( manifest[ i ] );
	}

	outPutFiles.Append( flist );

	if( _writeManifest )
	{
		idStr temp = manifestName;
		temp.Replace( "maps/", "manifests/" );
		temp.StripFileExtension();
		temp.SetFileExtension( "manifest" );
		outManifest.WriteManifestFile( temp );
	}

	for( int idx = 0; idx < outPutFiles.Num(); idx++ )
	{

		idStrList& fileList = outPutFiles[ idx ];
		if( fileList.Num() == 0 )
		{
			continue;
		}

		idStr fileName = manifestName;
		if( idx > 0 )
		{
			fileName = va( "%s_%02d", manifestName, idx );
		}
		fileName.SetFileExtension( "resources" );

		idFile* resFile = fileSystem->OpenFileWrite( fileName );

		if( resFile == NULL )
		{
			idLib::Warning( "Cannot open %s for writing.\n", fileName.c_str() );
			return;
		}

		idLib::Printf( "Writing resource file %s\n", fileName.c_str() );

		int	tableOffset = 0;
		int	tableLength = 0;
		int	tableNewLength = 0;
		uint32	resourceFileMagic = RESOURCE_FILE_MAGIC;

		resFile->WriteBig( resourceFileMagic );
		resFile->WriteBig( tableOffset );
		resFile->WriteBig( tableLength );

		idList< idResourceCacheEntry > entries;

		entries.Resize( fileList.Num() );

		for( int i = 0; i < fileList.Num(); i++ )
		{
			idResourceCacheEntry ent;

			ent.filename = fileList[ i ];
			ent.length = 0;
			ent.offset = 0;

			idFile* file = fileSystem->OpenFileReadMemory( ent.filename, false );
			idFile_Memory* fm = dynamic_cast< idFile_Memory* >( file );
			if( fm == NULL )
			{
				continue;
			}
			// if the entry is uncompressed, align the file pointer to a 16 byte boundary
			// so it will be usable if memory mapped
			ent.length = fm->Length();

			// always get the offset, even if the file will have zero length
			ent.offset = resFile->Tell();

			entries.Append( ent );

			if( ent.length == 0 )
			{
				ent.filename = "";
				delete fm;
				continue;
			}

			resFile->Write( fm->GetDataPtr(), ent.length );

			delete fm;

			// pacifier every ten megs
			if( ( ent.offset + ent.length ) / 10000000 != ent.offset / 10000000 )
			{
				idLib::Printf( "." );
			}
		}

		idLib::Printf( "\n" );

		// write the table out now that we have all the files
		tableOffset = resFile->Tell();

		// count how many we are going to write for this platform
		int	numFileResources = entries.Num();

		resFile->WriteBig( numFileResources );

		// write the individual resource entries
		for( int i = 0; i < entries.Num(); i++ )
		{
			entries[ i ].Write( resFile );
			if( i + 1 == numFileResources )
			{
				// we just wrote out the last new entry
				tableNewLength = resFile->Tell() - tableOffset;
			}
		}

		// go back and write the header offsets again, now that we have file offsets and lengths
		tableLength = resFile->Tell() - tableOffset;
		resFile->Seek( 0, FS_SEEK_SET );
		resFile->WriteBig( resourceFileMagic );
		resFile->WriteBig( tableOffset );
		resFile->WriteBig( tableLength );
		delete resFile;
	}
}
