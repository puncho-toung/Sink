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

#ifndef __FILE_RESOURCE_H__
#define __FILE_RESOURCE_H__

#include "PositionedIO.h"

/*
==============================================================

  Resource containers

==============================================================
*/
class idResourceContainer;

class idResourceCacheEntry
{
public:
	idResourceCacheEntry()
	{
		Clear();
	}
	void Clear()
	{
		filename.Empty();
		offset = 0;
		length = 0;
		owner = NULL;
	}
	bool ReadValidated( idFile* f, uint64 containerFileLen );
	size_t Write( idFile* f )
	{
		size_t sz = f->WriteString( filename );
		sz += f->WriteBig( offset );
		sz += f->WriteBig( length );
		return sz;
	}

	// part of .resources file format
	idStrStatic< 256 >	filename;
	int					offset;							// into the resource file
	int 				length;

	// helpers only in memory
	idResourceContainer* owner;
};

static const uint32 RESOURCE_FILE_MAGIC = 0xD000000D;

bool ResourceContainer_ValidateHeader( uint64 fileLen, uint32 magic, int tableOffset, int tableLength, int& outMaxEntries );

class idResourceContainer
{
	friend class	idFileSystemLocal;
	//friend class	idReadSpawnThread;
public:
	idResourceContainer()
	{
		cachedFileSize = 0;
		cachedMtime = 0;
		tableOffset = 0;
		tableLength = 0;
		resourceMagic = 0;
		numFileResources = 0;
	}
	~idResourceContainer()
	{
		posFile.Close();
		cacheTable.Clear();
		cacheHash.Clear();
	}
	bool Init( const char* fullOSPath, const char* relativeFileName, bool quietIfMissing = false );
	static void WriteResourceFile( const char* fileName, const idStrList& manifest, const bool& _writeManifest );
	static void WriteManifestFile( const char* name, const idStrList& list );
	static int ReadManifestFile( const char* filename, idStrList& list );
	static void ExtractResourceFile( const char* fileName, const char* outPath, bool copyWavs, bool all );
	static void UpdateResourceFile( const char* filename, const idStrList& filesToAdd );
	const char* GetFileName() const
	{
		return fileName.c_str();
	}
	const char* GetOSPath() const
	{
		return osPath.c_str();
	}
	const idPositionedFile& GetPositionedFile() const
	{
		return posFile;
	}
	bool GetFileSizeAndTime( uint64& outSize, ID_TIME_T& outMtime ) const
	{
		if( !posFile.IsOpen() )
		{
			outSize = 0;
			outMtime = 0;
			return false;
		}
		outSize = cachedFileSize;
		outMtime = cachedMtime;
		return true;
	}
	int64 ReadAt( uint64 offset, void* dst, size_t len, bool countGlobalBytes = true ) const
	{
		return posFile.ReadAt( offset, dst, len, countGlobalBytes );
	}

	int GetNumFileResources() const
	{
		return numFileResources;
	}
private:
	idStrStatic< 256 > fileName;
	idStr		osPath;
	idPositionedFile posFile;
	uint64		cachedFileSize;
	ID_TIME_T	cachedMtime;
	// offset should probably be a 64 bit value for development, but 4 gigs won't fit on
	// a DVD layer, so it isn't a retail limitation.
	int		tableOffset;			// table offset
	int		tableLength;			// table length
	uint32	resourceMagic;			// magic
	int		numFileResources;		// number of file resources in this container
	idList< idResourceCacheEntry, TAG_RESOURCE>	cacheTable;
	idHashIndex	cacheHash;
};


#endif /* !__FILE_RESOURCE_H__ */
