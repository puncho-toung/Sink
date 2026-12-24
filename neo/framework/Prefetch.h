#ifndef __FRAMEWORK_PREFETCH_H__
#define __FRAMEWORK_PREFETCH_H__

#include <stdint.h>

class idSmfContainer;
struct smfEntry_t;

// Main resolves; the worker owns only this immutable description and its byte buffer.
struct alignas( 8 ) resolvedFile_t
{
	uint64						offset;
	uint64						length;
	uint64						compressedSize;
	uint64						archiveSize;
	ID_TIME_T					timestamp;
	ID_TIME_T					archiveTime;

	int							kind;				// 0 loose, 1 resource (when ENABLE_LEGACY_RESOURCES), 3 smf; -1 an open's source with nothing to compare (P2b.1.5)
	int							layer;				// VFS layer index where resolved (-1 when unresolved)
	unsigned int				crc;				// SMF uncompressedCRC32
	int							searchPath;			// FindInLayer loose search path (zeroed by FillIdentity)
	int							smfEntryIndex;		// FindInLayer SMF entry index (zeroed by FillIdentity)

	uint8						compression;		// SMF compression codec (0 = NONE, 1 = LZ4_CHUNKED)
	uint8						pad[3];				// Explicit zeroed padding (zero implicit compiler holes)

	//puncho start - P2b.1.5: idFileSystemLocal::FindInLayer's container and entry, read by the open that searched: a
	// packed file's entry in its container's table, or a loose file's open handle (the searcher's to open from or close),
	// search path and OS path (osPath). FillIdentity zeroes them, so a stored descriptor holds no pointer
#if ENABLE_LEGACY_RESOURCES
	const idResourceCacheEntry*	resourceEntry;
#endif
	const idSmfContainer*		smfContainer;
	const smfEntry_t*			smfEntry;
	idFileHandle				handle;
#if !ENABLE_LEGACY_RESOURCES && ( UINTPTR_MAX == 0xFFFFFFFFu )
	uint32						pad32;				// Explicit 8-byte alignment pad on 32-bit builds when resourceEntry is compiled out
#endif
	//puncho end

	char						osPath[MAX_OSPATH];
};

static_assert( sizeof( resolvedFile_t ) ==
	sizeof( uint64 ) * 4 +
	sizeof( ID_TIME_T ) * 2 +
	sizeof( int ) * 4 +
	sizeof( unsigned int ) +
	sizeof( uint8 ) * 4 +
#if ENABLE_LEGACY_RESOURCES
	sizeof( const idResourceCacheEntry* ) +
#endif
	sizeof( const idSmfContainer* ) +
	sizeof( const smfEntry_t* ) +
	sizeof( idFileHandle ) +
#if !ENABLE_LEGACY_RESOURCES && ( UINTPTR_MAX == 0xFFFFFFFFu )
	sizeof( uint32 ) +
#endif
	MAX_OSPATH,
	"resolvedFile_t must have zero implicit compiler padding" );

#if defined( DMAP )
// The offline compiler shares the VFS but has no game transition worker.
ID_INLINE bool Prefetch_IsWorker() { return false; }
ID_INLINE void Prefetch_Clear() {}
ID_INLINE void Prefetch_Shutdown() {}
ID_INLINE void Prefetch_EndLoad() {}
static const bool prefetchServing = false;
ID_INLINE const resolvedFile_t* Prefetch_Ready( const char* ) { return NULL; }
ID_INLINE idFile* Prefetch_Take( const char*, const resolvedFile_t& ) { return NULL; }
#else
void Prefetch_Queue( const char* mapName );
void Prefetch_Request( const char* mapName );
void Prefetch_Pump();
void Prefetch_StopWorker();
void Prefetch_BeginLoad();
void Prefetch_EndLoad();
void Prefetch_Clear();
void Prefetch_Shutdown();
//puncho start - P2b.1.5: an open consults the store only while prefetchServing (Prefetch_BeginLoad to the load's
// end); Prefetch_Ready is the walk's descriptor of a path the store holds ready, or NULL (a held path that is not
// ready counts a miss), and Prefetch_Take its bytes as an owning file when source, the identity of what the open's own
// search found, is that descriptor, else NULL and a miss (source.kind -1: nothing comparable)
extern bool prefetchServing;
const resolvedFile_t* Prefetch_Ready( const char* path );
idFile* Prefetch_Take( const char* path, const resolvedFile_t& source );
//puncho end
bool Prefetch_IsWorker();
#endif
#endif
