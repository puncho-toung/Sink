"""add_cachetrailer.py: the cache-file trailer helpers in my tree's framework/File.h and File.cpp ( CRLF )."""
H = r"D:\NecroGame\claudespace\rbdoom-u7-sk\neo\framework\File.h"
C = r"D:\NecroGame\claudespace\rbdoom-u7-sk\neo\framework\File.cpp"


def crlf(t):
    return t.replace("\r\n", "\n").replace("\n", "\r\n")


HDR = r'''
/*
================================================
The engine's own cache files ( generated/rendermodels, generated/anim ) end in a 12-byte trailer: a magic, the CRC-32 of every
byte before it, and that count, all big-endian. A file the engine writes carries it; a file without it was written by
another build or comes from a shipped pack; a file whose trailer does not match its bytes was damaged after it was written
( a build stopped half-way, a disk or copy fault ).

CacheFile_Write writes payload and trailer with one WriteFile. CacheFile_Payload reads an opened cache file whole and returns
the file to parse ( the payload alone, owned by the caller ), or NULL to refuse it with the reason in 'refusal': a damaged
trailer always, a file without one when the source exists ( it is then built again from the source, and written with a
trailer ). A file without a trailer and without a source ( a pack's ) is returned whole: only its reader's own checks stand
between it and the engine.
================================================
*/
static const unsigned int CACHE_FILE_TRAILER_MAGIC = ( 'G' << 24 ) | ( 'C' << 16 ) | ( 'R' << 8 ) | 'C';
static const int CACHE_FILE_TRAILER_SIZE = 12;

void		CacheFile_Write( const char* relativePath, const void* payload, int length, const char* basePath = "fs_basepath" );
idFile*		CacheFile_Payload( idFile* file, bool sourceExists, idStr& refusal );
'''

SRC = r'''
/*
================================================================================================

	Cache file trailer ( see File.h )

================================================================================================
*/

/*
========================
CacheFile_Write
========================
*/
void CacheFile_Write( const char* relativePath, const void* payload, int length, const char* basePath )
{
	if( length < 0 )
	{
		return;
	}
	byte* buffer = ( byte* )Mem_Alloc( length + CACHE_FILE_TRAILER_SIZE, TAG_IDFILE );
	if( length > 0 )
	{
		memcpy( buffer, payload, length );
	}
	const unsigned int words[3] = { CACHE_FILE_TRAILER_MAGIC, CRC32_BlockChecksum( payload, length ), ( unsigned int )length };
	for( int i = 0; i < 3; i++ )
	{
		buffer[ length + i * 4 + 0 ] = ( byte )( words[i] >> 24 );
		buffer[ length + i * 4 + 1 ] = ( byte )( words[i] >> 16 );
		buffer[ length + i * 4 + 2 ] = ( byte )( words[i] >> 8 );
		buffer[ length + i * 4 + 3 ] = ( byte )( words[i] );
	}
	fileSystem->WriteFile( relativePath, buffer, length + CACHE_FILE_TRAILER_SIZE, basePath );
	Mem_Free( buffer );
}

/*
========================
CacheFile_Payload
========================
*/
idFile* CacheFile_Payload( idFile* file, bool sourceExists, idStr& refusal )
{
	refusal.Clear();
	if( file == NULL )
	{
		return NULL;
	}
	const int length = file->Length();
	if( length < 0 )
	{
		refusal = "it cannot be read";
		return NULL;
	}
	char* buffer = ( char* )Mem_Alloc( Max( length, 1 ), TAG_IDFILE );
	file->Seek( 0, FS_SEEK_SET );
	if( file->Read( buffer, length ) != length )
	{
		Mem_Free( buffer );
		refusal = "it cannot be read whole";
		return NULL;
	}
	int payload = length;
	if( length >= CACHE_FILE_TRAILER_SIZE )
	{
		const byte* t = ( const byte* )buffer + length - CACHE_FILE_TRAILER_SIZE;
		unsigned int words[3];
		for( int i = 0; i < 3; i++ )
		{
			words[i] = ( ( unsigned int )t[i * 4] << 24 ) | ( ( unsigned int )t[i * 4 + 1] << 16 ) | ( ( unsigned int )t[i * 4 + 2] << 8 ) | t[i * 4 + 3];
		}
		if( words[0] == CACHE_FILE_TRAILER_MAGIC )
		{
			payload = length - CACHE_FILE_TRAILER_SIZE;
			if( words[2] != ( unsigned int )payload || words[1] != CRC32_BlockChecksum( buffer, payload ) )
			{
				Mem_Free( buffer );
				refusal = "its trailer does not match its bytes ( the file was damaged after it was written )";
				return NULL;
			}
		}
	}
	if( payload == length && sourceExists )
	{
		Mem_Free( buffer );
		refusal = ( length < CACHE_FILE_TRAILER_SIZE ) ? "it is shorter than a trailer" : "it has no trailer ( another build wrote it )";
		return NULL;
	}
	if( payload == 0 )
	{
		Mem_Free( buffer );
		return new( TAG_IDFILE ) idFile_Memory( file->GetName(), ( const char* )NULL, 0 );
	}
	idFile_Memory* out = new( TAG_IDFILE ) idFile_Memory( file->GetName(), buffer, payload );
	out->TakeDataOwnership();
	return out;
}
'''

h = open(H, "rb").read().decode("utf-8")
assert "CacheFile_Payload" not in h
end = "#endif /* !__FILE_H__ */"
i = h.rindex(end)
h = h[:i] + crlf(HDR).lstrip("\r\n") + "\r\n" + h[i:]
open(H, "wb").write(h.encode("utf-8"))

c = open(C, "rb").read().decode("utf-8")
assert "CacheFile_Payload" not in c
c = c.rstrip("\r\n") + "\r\n" + crlf(SRC)
open(C, "wb").write(c.encode("utf-8"))
print("ok")
