#include "precompiled.h"
#pragma hdrstop
#include "Prefetch.h"
#include "BinaryContainer.h"
#include "PositionedIO.h"
#include "File_Smf.h"
#include "../renderer/Image.h"
#include "../renderer/BinaryImage.h"
#include <atomic>

extern idCVar fs_resourceLoadPriority;

idCVar com_prefetch( "com_prefetch", "0", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_BOOL, "read the next map's cooked bytes on a private worker" );
idCVar com_prefetchBudgetMB( "com_prefetchBudgetMB", "256", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_INTEGER, "maximum prefetched byte buffers", 1, 2048 );
idCVar com_prefetchSliceUs( "com_prefetchSliceUs", "150", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_INTEGER, "main-thread prefetch resolution budget", 1, 10000 );
idCVar com_prefetchHoldMs( "com_prefetchHoldMs", "30000", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_INTEGER, "free a prefetched store no load has used after this many ms; 0 keeps it until the next request or load", 0, 600000 );

static const int MAX_PREFETCH_ENTRIES = 4096;
struct prefetchEntry_t
{
	char path[MAX_OSPATH];
	resolvedFile_t source;
	byte* bytes;
	int16 altGroup;
	int16 pairedSourceIdx;
	bool hasPairedSource;
	ID_TIME_T expectedSourceTime;
	uint64 expectedSourceLen;
	bool ready, used;
	int error;
};
//puncho - transitions (stage 3 review): 4096 MAX_OSPATH paths and descriptors are ~8.6 MiB. Allocated on the first request,
// so a process at com_prefetch 0 never holds it, and only [0, entryCount) is touched: Add initialises each entry
static prefetchEntry_t* prefetchEntries;
static const int MAX_PREFETCH_ALT_GROUPS = 256;
static int altGroupCount;
static bool altGroupResolved[MAX_PREFETCH_ALT_GROUPS];
static int requestRing[MAX_PREFETCH_ENTRIES], completionRing[MAX_PREFETCH_ENTRIES];
static std::atomic<int> requestHead( 0 ), requestTail( 0 ), completionHead( 0 ), completionTail( 0 );
static std::atomic<bool> prefetchAbort( false ), requestsDone( false ), workerFinished( true );
static thread_local bool onPrefetchWorker;
static bool workerStarted, prefetchActive;
bool prefetchServing;	//puncho - P2b.1.5: Prefetch.h; the VFS tests it before an open consults the store
static int mapEntryCount;
static int entryCount, resolveIndex, completedCount, hitCount, missCount, skippedCount;
static uint64 reservedBytes, hitBytes, maxSliceUs;
static uint64 maxResolveUs, maxResolveStepUs, maxCompletionUs, maxPublishUs, maxRequestUs;
//puncho - transitions (stage 3 review): admission step costs are decaying maxima that survive requests, so one slow OS
// call (a cold stat or pack open, a preemption, a large Mem_Free) raises the next slices' reservation for a few steps; as
// process-lifetime maxima it held every later pump to one resolve and one completion. The reporting maxima are per request
static uint64 admissionResolveStepUs, admissionCompletionUs;
static int sliceOverruns, resolveOverruns, completionOverruns;
static char requestedMap[MAX_OSPATH];
static char pendingMap[MAX_OSPATH];
static bool pendingRequest;
static idHashIndex prefetchHash;
// The preload manifest's walk (an asset lookup and string building per entry) runs in pump slices, not in the request.
static idPreloadManifest preloadManifest;
static int preloadIndex;
static int requestTime;

bool Prefetch_IsWorker()
{
	return onPrefetchWorker;
}

class idPrefetchThread : public idSysThread
{
private:
	static const int PACK_LRU_SLOTS = 8;
	static const uint64 STORE_ABORT_SLICE_BYTES = 1024ULL * 1024ULL;

	struct packLruSlot_t
	{
		char				osPath[MAX_OSPATH];
		idPositionedFile	file;
		uint64				lastUsed;
		bool				inUse;
	};

	packLruSlot_t	packLru[PACK_LRU_SLOTS];
	uint64			packLruClock;

	static bool ShouldAbortWorker( void* user )
	{
		const idPrefetchThread* self = static_cast<const idPrefetchThread*>( user );
		return prefetchAbort.load( std::memory_order_relaxed ) || self->IsTerminating();
	}

	void ClearPackLru()
	{
		for( int i = 0; i < PACK_LRU_SLOTS; ++i )
		{
			packLru[i].file.Close();
			packLru[i].osPath[0] = '\0';
			packLru[i].lastUsed = 0;
			packLru[i].inUse = false;
		}
		packLruClock = 0;
	}

	// Pack-only (kind == 3, plus kind == 1 when ENABLE_LEGACY_RESOURCES) 8-slot LRU handle cache.
	// NEVER called for kind == 0 loose files so Win32 AtomicFileStage renames are never blocked.
	idPositionedFile* AcquirePackHandle( const char* path, uint64 expectedSize, ID_TIME_T expectedTime )
	{
		for( int i = 0; i < PACK_LRU_SLOTS; ++i )
		{
			if( packLru[i].inUse && strcmp( packLru[i].osPath, path ) == 0 )
			{
				uint64 curSize = 0;
				ID_TIME_T curTime = 0;
				if( packLru[i].file.GetFileSizeAndTime( curSize, curTime ) &&
					curSize == expectedSize && curTime == expectedTime )
				{
					packLru[i].lastUsed = ++packLruClock;
					return &packLru[i].file;
				}
				packLru[i].file.Close();
				packLru[i].osPath[0] = '\0';
				packLru[i].lastUsed = 0;
				packLru[i].inUse = false;
				break;
			}
		}

		int victim = 0;
		for( int i = 0; i < PACK_LRU_SLOTS; ++i )
		{
			if( !packLru[i].inUse )
			{
				victim = i;
				break;
			}
			if( packLru[i].lastUsed < packLru[victim].lastUsed )
			{
				victim = i;
			}
		}

		packLruSlot_t& slot = packLru[victim];
		slot.file.Close();
		slot.inUse = false;
		slot.osPath[0] = '\0';

		if( !slot.file.Open( path ) )
		{
			return NULL;
		}

		uint64 curSize = 0;
		ID_TIME_T curTime = 0;
		if( !slot.file.GetFileSizeAndTime( curSize, curTime ) ||
			curSize != expectedSize || curTime != expectedTime )
		{
			slot.file.Close();
			return NULL;
		}

		idStr::Copynz( slot.osPath, path, sizeof( slot.osPath ) );
		slot.inUse = true;
		slot.lastUsed = ++packLruClock;
		return &slot.file;
	}

	void ReadSourceIntoEntry( prefetchEntry_t& entry )
	{
		const resolvedFile_t& source = entry.source;
		entry.error = 1;
		if( source.length == 0 || source.length > SMF_MAX_MEMORY_ENTRY_BYTES )
		{
			entry.error = 2;
			return;
		}

		if( source.kind == 0 )
		{
			// Loose files NEVER enter packLru; open, validate handle stat, read, re-stat, and close immediately.
			idPositionedFile looseFile;
			if( !looseFile.Open( source.osPath ) )
			{
				return;
			}
			uint64 curSize = 0;
			ID_TIME_T curTime = 0;
			if( !looseFile.GetFileSizeAndTime( curSize, curTime ) ||
				curSize != source.archiveSize || curTime != source.archiveTime )
			{
				looseFile.Close();
				return;
			}
			entry.bytes = ( byte* )Mem_AllocAligned( ( size_t )source.length, 64, TAG_IDFILE );
			uint64 read = 0;
			if( entry.bytes != NULL )
			{
				while( read < source.length && !prefetchAbort.load( std::memory_order_relaxed ) && !IsTerminating() )
				{
					const size_t amount = ( size_t )Min<uint64>( STORE_ABORT_SLICE_BYTES, source.length - read );
					const int64 got = looseFile.ReadAt( source.offset + read, entry.bytes + read, amount, false );
					if( got <= 0 ) { break; }
					read += ( uint64 )got;
				}
			}
			entry.error = ( entry.bytes != NULL && read == source.length ) ? 0 : 2;
			if( entry.error == 0 &&
				( !looseFile.GetFileSizeAndTime( curSize, curTime ) ||
				  curSize != source.archiveSize || curTime != source.archiveTime ) )
			{
				entry.error = 3;
			}
			looseFile.Close();
			return;
		}

#if ENABLE_LEGACY_RESOURCES
		if( source.kind == 1 || source.kind == 3 )
#else
		if( source.kind == 3 )
#endif
		{
			idPositionedFile* pf = AcquirePackHandle( source.osPath, source.archiveSize, source.archiveTime );
			if( pf == NULL )
			{
				return;
			}
			entry.bytes = ( byte* )Mem_AllocAligned( ( size_t )source.length, 64, TAG_IDFILE );
			if( entry.bytes == NULL )
			{
				entry.error = 2;
				return;
			}

			bool readOk = false;
			if( source.kind == 3 && source.compression == SMF_COMP_LZ4_CHUNKED )
			{
				readOk = idSmfContainer::DecodeLz4Chunked(
					*pf, source.offset, source.length, source.compressedSize,
					entry.bytes, false, false, &ShouldAbortWorker, this, NULL );
			}
#if ENABLE_LEGACY_RESOURCES
			else if( source.kind == 1 || source.compression == SMF_COMP_NONE )
#else
			else if( source.compression == SMF_COMP_NONE )
#endif
			{
				uint64 read = 0;
				while( read < source.length && !prefetchAbort.load( std::memory_order_relaxed ) && !IsTerminating() )
				{
					const size_t amount = ( size_t )Min<uint64>( STORE_ABORT_SLICE_BYTES, source.length - read );
					const int64 got = pf->ReadAt( source.offset + read, entry.bytes + read, amount, false );
					if( got <= 0 ) { break; }
					read += ( uint64 )got;
				}
				readOk = ( read == source.length );
			}

			entry.error = readOk ? 0 : 2;
			uint64 curSize = 0;
			ID_TIME_T curTime = 0;
			if( entry.error == 0 &&
				( !pf->GetFileSizeAndTime( curSize, curTime ) ||
				  curSize != source.archiveSize || curTime != source.archiveTime ) )
			{
				entry.error = 3;
			}

			// Verify full SMF uncompressedCRC32 off-thread (in 1 MiB abort-checked slices).
			if( entry.error == 0 && source.kind == 3 )
			{
				uint32_t crc = UbcCRC32_Init();
				size_t done = 0;
				const size_t total = ( size_t )source.length;
				while( done < total )
				{
					if( prefetchAbort.load( std::memory_order_relaxed ) || IsTerminating() )
					{
						entry.error = 2;
						break;
					}
					const size_t chunk = Min<size_t>( ( size_t )STORE_ABORT_SLICE_BYTES, total - done );
					crc = UbcCRC32_Update( crc, entry.bytes + done, chunk );
					done += chunk;
				}
				if( entry.error == 0 && UbcCRC32_Finish( crc ) != source.crc )
				{
					entry.error = 5;
				}
			}
			return;
		}

		entry.error = 2;
	}

public:
	idPrefetchThread() : packLruClock( 0 )
	{
		for( int i = 0; i < PACK_LRU_SLOTS; ++i )
		{
			packLru[i].osPath[0] = '\0';
			packLru[i].lastUsed = 0;
			packLru[i].inUse = false;
		}
	}

	virtual ~idPrefetchThread()
	{
		prefetchAbort.store( true, std::memory_order_release );
		StopThread( true );
		while( !workerFinished.load( std::memory_order_acquire ) )
		{
			Sys_Sleep( 1 );
		}
		ClearPackLru();
		if( prefetchEntries != NULL )
		{
			for( int i = 0; i < entryCount; i++ )
			{
				Mem_FreeAligned( prefetchEntries[i].bytes );
				prefetchEntries[i].bytes = NULL;
			}
			Mem_Free( prefetchEntries );
			prefetchEntries = NULL;
		}
		entryCount = 0;
		prefetchHash.Free();
	}

	virtual int Run()
	{
		onPrefetchWorker = true;
		ClearPackLru();
		//puncho - transitions (stage 3 review): IsTerminating as well, so the static object's destructor (FatalError's
		// exit() runs it without fileSystem->Shutdown) can join a worker that is waiting for requestsDone
		while( !prefetchAbort.load( std::memory_order_acquire ) && !IsTerminating() )
		{
			const int tail = requestTail.load( std::memory_order_relaxed );
			if( tail == requestHead.load( std::memory_order_acquire ) )
			{
				if( requestsDone.load( std::memory_order_acquire ) ) { break; }
				Sys_Sleep( 1 );
				continue;
			}
			const int index = requestRing[tail % MAX_PREFETCH_ENTRIES];
			requestTail.store( tail + 1, std::memory_order_release );
			prefetchEntry_t& entry = prefetchEntries[index];
			const resolvedFile_t& source = entry.source;
			ReadSourceIntoEntry( entry );

			if( entry.error == 0 && entry.bytes != NULL &&
				source.length >= sizeof( ubcHeader_t ) &&
				memcmp( entry.bytes, UBC_MAGIC, 4 ) == 0 )
			{
				ubcHeader_t hdr;
				memcpy( &hdr, entry.bytes, sizeof( hdr ) );

				const uint64_t dirBytes = ( hdr.numSections <= UBC_MAX_SECTIONS )
					? ( uint64_t )hdr.numSections * ( uint64_t )sizeof( ubcSectionEntry_t )
					: ( uint64_t )UINT64_MAX;
				ubcSectionEntry_t dir[ UBC_MAX_SECTIONS ];
				bool hdrValid = ( hdr.numSections <= UBC_MAX_SECTIONS ) &&
								( ( uint64_t )sizeof( ubcHeader_t ) + dirBytes <= ( uint64_t )source.length );
				if( hdrValid )
				{
					if( dirBytes > 0 )
					{
						memcpy( dir, entry.bytes + sizeof( ubcHeader_t ), ( size_t )dirBytes );
					}
					hdrValid = idBinContainerReader::ValidateHeaderAndDirectory( hdr, dir, ( uint64_t )source.length, NULL, 1, 0xFFFFu, NULL );
				}

				if( !hdrValid )
				{
					entry.error = 5;
				}
				else if( ( hdr.containerFlags & UBC_FLAG_FROM_SOURCE_CACHE ) != 0u && entry.hasPairedSource &&
						 ( hdr.sourceTimestamp != ( int64_t )entry.expectedSourceTime ||
						   hdr.sourceLength != ( uint64_t )entry.expectedSourceLen ) )
				{
					entry.error = 4;
				}
				else
				{
					static constexpr size_t kCrcSliceBytes = 1024u * 1024u;
					for( uint16_t s = 0; s < hdr.numSections && entry.error == 0; ++s )
					{
						const ubcSectionEntry_t& sec = dir[ s ];
						if( ( sec.flags & UBC_SEC_FLAG_HAS_CRC32 ) != 0u )
						{
							uint32_t crc = UbcCRC32_Init();
							size_t done = 0;
							const size_t total = ( size_t )sec.size;
							while( done < total )
							{
								if( prefetchAbort.load( std::memory_order_relaxed ) || IsTerminating() )
								{
									entry.error = 2;
									break;
								}
								const size_t chunk = Min<size_t>( kCrcSliceBytes, total - done );
								crc = UbcCRC32_Update( crc, entry.bytes + ( size_t )sec.offset + done, chunk );
								done += chunk;
							}
							if( entry.error == 0 && UbcCRC32_Finish( crc ) != sec.crc32 )
							{
								entry.error = 5;
							}
						}
					}
				}
			}

			int fallbackIdx = -1;
			if( entry.error == 4 && entry.hasPairedSource &&
				entry.pairedSourceIdx >= 0 && entry.pairedSourceIdx < entryCount )
			{
				Mem_FreeAligned( entry.bytes );
				entry.bytes = NULL;
				if( !prefetchAbort.load( std::memory_order_relaxed ) && !IsTerminating() )
				{
					fallbackIdx = entry.pairedSourceIdx;
					ReadSourceIntoEntry( prefetchEntries[ fallbackIdx ] );
				}
			}

			// At most 4096 requests exist, and paired source entries are skipped in Pump when
			// their cache entry is scheduled, so total completion pushes stay <= MAX_PREFETCH_ENTRIES.
			int head = completionHead.load( std::memory_order_relaxed );
			completionRing[head % MAX_PREFETCH_ENTRIES] = index;
			head++;
			if( fallbackIdx >= 0 )
			{
				completionRing[head % MAX_PREFETCH_ENTRIES] = fallbackIdx;
				head++;
			}
			completionHead.store( head, std::memory_order_release );
		}
		ClearPackLru();
		onPrefetchWorker = false;
		workerFinished.store( true, std::memory_order_release );
		return 0;
	}
};
static idPrefetchThread prefetchThread;

static uint64 Prefetch_DecayEstimate( uint64 estimate, uint64 sample )
{
	return Max( sample, estimate - ( estimate >> 2 ) );
}

static int Prefetch_AdmitCount( uint64 remainingUs, uint64 estimateUs )
{
	// Admission by count: the steps the estimate fits in what is left of the slice, at least one so a slow medium
	// still progresses, at most one batch. The pump's deadline only stops a run the estimate underrated.
	return ( int )Max( ( uint64 )1, Min( ( uint64 )32, remainingUs / Max( ( uint64 )1, estimateUs ) ) );
}

// limit is the admitted count; deadline (0 for the unmeasured final drain) stops after the first step
static void Prefetch_Drain( int limit, uint64 deadline, uint64 sliceBudget )
{
	int tail = completionTail.load( std::memory_order_relaxed );
	const int head = completionHead.load( std::memory_order_acquire );
	int drained = 0;
	while( tail != head && drained < limit )
	{
		const uint64 start = deadline != 0 ? Sys_Microseconds() : 0;
		if( deadline != 0 && drained > 0 && start >= deadline )
		{
			break;
		}
		prefetchEntry_t& entry = prefetchEntries[completionRing[tail % MAX_PREFETCH_ENTRIES]];
		entry.ready = entry.error == 0;
		if( entry.error != 0 )
		{
			if( entry.error == 5 )
			{
				idLib::Warning( "Prefetch: CRC verification failed for '%s' in '%s'", entry.path, entry.source.osPath );
			}
			Mem_FreeAligned( entry.bytes );
			entry.bytes = NULL;
		}
		completedCount++;
		tail++;
		drained++;
		if( deadline != 0 )
		{
			const uint64 elapsed = Sys_Microseconds() - start;
			maxCompletionUs = Max( maxCompletionUs, elapsed );
			admissionCompletionUs = Prefetch_DecayEstimate( admissionCompletionUs, elapsed );
			completionOverruns += elapsed > sliceBudget;
		}
	}
	completionTail.store( tail, std::memory_order_release );
}

void Prefetch_StopWorker()
{
	if( !workerStarted ) { return; }
	const bool completedBeforeStop = workerFinished.load( std::memory_order_acquire ) && requestsDone.load( std::memory_order_acquire );
	prefetchAbort.store( true, std::memory_order_release );
	const int start = Sys_Milliseconds();
	while( !workerFinished.load( std::memory_order_acquire ) && Sys_Milliseconds() - start < 500 ) { Sys_Sleep( 1 ); }
	if( Sys_Milliseconds() - start > 100 ) { common->Printf( "PREFETCH stop wait %d ms\n", Sys_Milliseconds() - start ); }
	// Join before any buffer can be reclaimed, even when an OS read exceeds the diagnostic timeout.
	prefetchThread.StopThread( true );
	workerStarted = false;
	Prefetch_Drain( MAX_PREFETCH_ENTRIES, 0, 0 );
	// Report outside the timed pump; the final slice includes all drain/order/publish work.
	common->Printf( "PREFETCH done %s complete=%d skipped=%d bytes=%llu maxSliceUs=%llu resolved=%d entries=%d cancelled=%d\n", requestedMap, completedCount, skippedCount, ( unsigned long long )reservedBytes, ( unsigned long long )maxSliceUs, resolveIndex, entryCount, !completedBeforeStop );
	common->Printf( "PREFETCH budget maxResolveUs=%llu maxResolveStepUs=%llu maxCompletionUs=%llu maxPublishUs=%llu maxRequestUs=%llu sliceOverruns=%d resolveOverruns=%d completionOverruns=%d\n", ( unsigned long long )maxResolveUs, ( unsigned long long )maxResolveStepUs, ( unsigned long long )maxCompletionUs, ( unsigned long long )maxPublishUs, ( unsigned long long )maxRequestUs, sliceOverruns, resolveOverruns, completionOverruns );
	common->Printf( "PREFETCH admission resolveStepUs=%llu completionUs=%llu\n", ( unsigned long long )admissionResolveStepUs, ( unsigned long long )admissionCompletionUs );
}

void Prefetch_Clear()
{
	Prefetch_StopWorker();
	if( prefetchEntries != NULL )
	{
		for( int i = 0; i < entryCount; i++ )
		{
			Mem_FreeAligned( prefetchEntries[i].bytes );
			prefetchEntries[i].bytes = NULL;
		}
	}
	entryCount = resolveIndex = completedCount = hitCount = missCount = skippedCount = 0;
	reservedBytes = hitBytes = maxSliceUs = 0;
	maxResolveUs = maxResolveStepUs = maxCompletionUs = maxPublishUs = maxRequestUs = 0;
	sliceOverruns = resolveOverruns = completionOverruns = 0;
	requestHead.store( 0 ); requestTail.store( 0 );
	completionHead.store( 0 ); completionTail.store( 0 );
	prefetchHash.Clear();
	altGroupCount = 0;
	memset( altGroupResolved, 0, sizeof( altGroupResolved ) );
	prefetchActive = prefetchServing = false;
	pendingRequest = false;
	preloadManifest.Clear();
	preloadIndex = 0;
	requestedMap[0] = 0;
#if ENABLE_LEGACY_RESOURCES
	// The predicted map's container was opened only to resolve against; the load mounts its own.
	fileSystem->ReleasePrefetchResource();
#endif
}

void Prefetch_Shutdown()
{
	Prefetch_Clear();
	if( prefetchEntries != NULL )
	{
		Mem_Free( prefetchEntries );
		prefetchEntries = NULL;
	}
	prefetchHash.Free();
}

static int Prefetch_Add( const char* path, int altGroup = -1 )
{
	if( entryCount == MAX_PREFETCH_ENTRIES || idStr::Length( path ) >= MAX_OSPATH ) { skippedCount++; return -1; }
	idStrStatic< MAX_OSPATH > name = path;
	name.BackSlashesToSlashes();
	name.ToLower();
	const int key = prefetchHash.GenerateKey( name, false );
	for( int i = prefetchHash.First( key ); i != -1; i = prefetchHash.Next( i ) )
	{
		if( name == prefetchEntries[i].path ) { return i; }
	}
	// source stays unset until LocateFile fills it; nothing reads it before ready
	const int idx = entryCount++;
	prefetchEntry_t& entry = prefetchEntries[idx];
	idStr::Copynz( entry.path, name, MAX_OSPATH );
	entry.bytes = NULL;
	entry.altGroup = ( int16 )altGroup;
	entry.pairedSourceIdx = -1;
	entry.hasPairedSource = false;
	entry.expectedSourceTime = 0;
	entry.expectedSourceLen = 0;
	entry.ready = entry.used = false;
	entry.error = 0;
	prefetchHash.Add( key, idx );
	return idx;
}

static void Prefetch_AddPreload( const preloadEntry_s& p )
{
	idStr name;
	if( p.resType == PRELOAD_IMAGE )
	{
		idImage* image = globalImages->GetImageWithParameters( p.resourceName, ( textureFilter_t )p.imgData.filter, ( textureRepeat_t )p.imgData.repeat, ( textureUsage_t )p.imgData.usage, ( cubeFiles_t )p.imgData.cubeMap );
		if( image != NULL && image->IsLoaded() ) { return; }
		name = p.resourceName;
		idImage::GetGeneratedName( name, ( textureUsage_t )p.imgData.usage, ( cubeFiles_t )p.imgData.cubeMap );
		idStr generated;
		idBinaryImage::GetGeneratedFileName( generated, name );
		name = generated;
	}
	else if( p.resType == PRELOAD_MODEL )
	{
		if( renderModelManager->IsResident( p.resourceName ) ) { return; }
		renderModelManager->GetPreloadCacheFileName( p.resourceName, name );
	}
	else if( p.resType == PRELOAD_SAMPLE )
	{
		if( soundSystem->IsSampleResident( p.resourceName ) ) { return; }
		name = "generated/";
		name += p.resourceName;
		name.SetFileExtension( "idwav" );
	}
	else if( p.resType == PRELOAD_PARTICLE )
	{
		name = "generated/particles/";
		name += p.resourceName;
		name += ".bprt";
	}
	if( !name.IsEmpty() ) { Prefetch_Add( name ); }
}

void Prefetch_Queue( const char* mapName )
{
	// Game writes before the Game/Draw join; main consumes after that join.
	idStr::Copynz( pendingMap, mapName, sizeof( pendingMap ) );
	pendingRequest = true;
}

void Prefetch_Request( const char* mapName )
{
	assert( !Prefetch_IsWorker() );
	if( !com_prefetch.GetBool() ) { common->Printf( "PREFETCH disabled\n" ); return; }
	idStr map = mapName;
	map.BackSlashesToSlashes();
	map.StripLeadingOnce( "maps/" );
	map.StripFileExtension();
	if( map.IsEmpty() || map.Find( ".." ) >= 0 || map.Find( ':' ) >= 0 ) { common->Warning( "invalid prefetch map" ); return; }
	//puncho - transitions (stage 3 review): the store is keyed by the predicted map; a repeated prediction (a resent
	// reliable, the intent after its prefetch) keeps the work done and restarts the hold, a new map replaces it
	if( !prefetchServing && requestedMap[0] && !map.Icmp( requestedMap ) )
	{
		requestTime = Sys_Milliseconds();
		return;
	}
	Prefetch_Clear();
	if( prefetchEntries == NULL )
	{
		prefetchEntries = ( prefetchEntry_t* )Mem_Alloc( MAX_PREFETCH_ENTRIES * sizeof( prefetchEntry_t ), TAG_IDFILE );
		if( prefetchEntries == NULL )
		{
			common->Warning( "prefetch entry table allocation failed" );
			return;
		}
	}
	idStr::Copynz( requestedMap, map, sizeof( requestedMap ) );
	requestTime = Sys_Milliseconds();
	idStr base;
	map.ExtractFileBase( base );
#if ENABLE_LEGACY_RESOURCES
	if( fileSystem->UsingResourceFiles() )
	{
		fileSystem->MountPrefetchResource( va( "%s.resources", base.c_str() ) );
	}
#endif
	auto allocAltGroup = []() -> int
	{
		return ( altGroupCount < MAX_PREFETCH_ALT_GROUPS ) ? altGroupCount++ : -1;
	};
	Prefetch_Add( va( "maps/%s.map", map.c_str() ) );
	{
		const int procGrp = allocAltGroup();
		const int genProcIdx = Prefetch_Add( va( "generated/maps/%s.bproc", map.c_str() ), procGrp );
		const int srcProcIdx = Prefetch_Add( va( "maps/%s.proc", map.c_str() ), procGrp );
		if( genProcIdx >= 0 && srcProcIdx >= 0 )
		{
			prefetchEntries[genProcIdx].pairedSourceIdx = ( int16 )srcProcIdx;
		}
	}
	{
		const int cmGrp = allocAltGroup();
		const int genCmIdx = Prefetch_Add( va( "generated/maps/%s.bcm", map.c_str() ), cmGrp );
		const int srcCmIdx = Prefetch_Add( va( "maps/%s.cm", map.c_str() ), cmGrp );
		if( genCmIdx >= 0 && srcCmIdx >= 0 )
		{
			prefetchEntries[genCmIdx].pairedSourceIdx = ( int16 )srcCmIdx;
		}
	}
	Prefetch_Add( va( "generated/guis/%s.bgui", map.c_str() ) );
	Prefetch_Add( va( "generated/maps/%s.bpvs", map.c_str() ) );
	{
		const int lgGrp = allocAltGroup();
		const int genLgIdx = Prefetch_Add( va( "generated/maps/%s.blightgrid", map.c_str() ), lgGrp );
		const int srcLgIdx = Prefetch_Add( va( "maps/%s.lightgrid", map.c_str() ), lgGrp );
		if( genLgIdx >= 0 && srcLgIdx >= 0 )
		{
			prefetchEntries[genLgIdx].pairedSourceIdx = ( int16 )srcLgIdx;
		}
	}
	{
		idStr lsPath = va( "env/maps/%s/lightsets.bin", map.c_str() );
		lsPath.ToLower();
		Prefetch_Add( lsPath.c_str() );
	}
	const bool useBinaryAAS = cvarSystem->GetCVarBool( "aas_loadBinary" );
	const idDeclEntityDef* aasTypes = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, "aas_types", false ) );
	if( aasTypes != NULL )
	{
		for( const idKeyValue* kv = aasTypes->dict.MatchPrefix( "type" ); kv != NULL; kv = aasTypes->dict.MatchPrefix( "type", kv ) )
		{
			const idStr baseAas = va( "maps/%s.%s", map.c_str(), kv->GetValue().c_str() );
			if( useBinaryAAS )
			{
				const int grp = allocAltGroup();
				Prefetch_Add( ( baseAas + ".baas" ).c_str(), grp );
				Prefetch_Add( baseAas.c_str(), grp );
			}
			else
			{
				Prefetch_Add( baseAas.c_str() );
			}
			for( int p = 0; p < 2; p++ )
			{
				const idStr stem = va( "%s.%s", baseAas.c_str(), ( p == 0 ) ? "walk" : "fly" );
				const int listGrp = allocAltGroup();
				Prefetch_Add( ( stem + ".nlw5" ).c_str(), listGrp );
				Prefetch_Add( ( stem + ".nlw4" ).c_str(), listGrp );
				Prefetch_Add( ( stem + ".nld4" ).c_str() );
			}
		}
	}
	// The recorded file manifest includes mod-defined AAS classes and environment files.
	idFileManifest files;
	if( files.LoadManifest( va( "maps/%s.manifest", base.c_str() ) ) )
	{
		for( int i = 0; i < files.NumFiles(); i++ )
		{
			const char* entryPath = files.GetFileNameByIndex( i );
			const idStr entry = entryPath;
			idStr ext;
			entry.ExtractFileExtension( ext );
			if( ext.Icmp( "baas" ) == 0 )
			{
				idStr txtPath = entry;
				txtPath.IStripTrailingOnce( ".baas" );
				if( useBinaryAAS )
				{
					const int grp = allocAltGroup();
					Prefetch_Add( entry.c_str(), grp );
					Prefetch_Add( txtPath.c_str(), grp );
				}
				else
				{
					Prefetch_Add( txtPath.c_str() );
				}
				continue;
			}
			if( useBinaryAAS && !ext.Icmpn( "aas", 3 ) && ext.Icmp( "aasvis" ) != 0 )
			{
				const int grp = allocAltGroup();
				Prefetch_Add( ( entry + ".baas" ).c_str(), grp );
				Prefetch_Add( entry.c_str(), grp );
				continue;
			}
			Prefetch_Add( entryPath );
		}
	}
	mapEntryCount = entryCount;
	idStr manifestName;
	idCommon::PreloadManifestName( map, manifestName );
	// LoadManifest leaves the entries alone when the file is missing
	preloadManifest.Clear();
	preloadManifest.LoadManifest( manifestName );
	preloadIndex = 0;
	prefetchAbort.store( false );
	requestsDone.store( false );
	workerFinished.store( false );
	workerStarted = prefetchThread.StartThread( "map-prefetch", CORE_ANY, THREAD_BELOW_NORMAL );
	prefetchActive = workerStarted;
	if( !workerStarted ) { workerFinished.store( true ); common->Warning( "prefetch worker creation failed" ); }
	common->Printf( "PREFETCH request %s entries=%d preload=%d budget=%d MB\n", requestedMap, entryCount, preloadManifest.NumResources(), com_prefetchBudgetMB.GetInteger() );
}

void Prefetch_Pump()
{
	if( !pendingRequest && !prefetchActive )
	{
		//puncho - transitions (stage 3 review): a speculative store no load has consumed (up to com_prefetchBudgetMB) is
		// freed after com_prefetchHoldMs instead of staying resident until the next request or load
		if( entryCount > 0 && !prefetchServing && com_prefetchHoldMs.GetInteger() > 0 && Sys_Milliseconds() - requestTime >= com_prefetchHoldMs.GetInteger() )
		{
			common->Printf( "PREFETCH expired %s after %d ms\n", requestedMap, Sys_Milliseconds() - requestTime );
			Prefetch_Clear();
		}
		return;
	}
	if( pendingRequest )
	{
		//puncho - transitions (stage 3 review): the request (the store's first allocation, two manifest reads, the
		// worker's start) takes a frame of its own outside the resolution slice; its preload walk is sliced below
		const uint64 requestStart = Sys_Microseconds();
		pendingRequest = false;
		Prefetch_Request( pendingMap );
		maxRequestUs = Max( maxRequestUs, Sys_Microseconds() - requestStart );
		return;
	}
	const uint64 start = Sys_Microseconds();
	const uint64 sliceBudget = ( uint64 )com_prefetchSliceUs.GetInteger();
	const uint64 deadline = start + sliceBudget;
	Prefetch_Drain( Prefetch_AdmitCount( sliceBudget, admissionCompletionUs ), deadline, sliceBudget );
	// The preload walk: up to 32 entries, within the first half of the slice after the first.
	for( int walked = 0; preloadIndex < preloadManifest.NumResources() && walked < 32; walked++ )
	{
		if( walked > 0 && Sys_Microseconds() - start >= sliceBudget / 2 )
		{
			break;
		}
		Prefetch_AddPreload( preloadManifest.GetPreloadByIndex( preloadIndex++ ) );
	}
	const bool walkDone = preloadIndex >= preloadManifest.NumResources();
	if( walkDone && preloadManifest.NumResources() > 0 )
	{
		preloadManifest.Clear();
		preloadIndex = 0;
	}
	const uint64 budget = ( uint64 )com_prefetchBudgetMB.GetInteger() * 1024 * 1024;
	const uint64 walkedUs = Sys_Microseconds() - start;
	const int admitted = Prefetch_AdmitCount( sliceBudget - Min( walkedUs, sliceBudget ), admissionResolveStepUs );
	int batch[32];
	int batchCount = 0;
	for( int attempts = 0; resolveIndex < entryCount && attempts < admitted; attempts++ )
	{
		const uint64 stepStart = Sys_Microseconds();
		if( attempts > 0 && stepStart >= deadline )
		{
			break;
		}
		const int index = resolveIndex++;
		prefetchEntry_t& entry = prefetchEntries[index];
		if( entry.altGroup >= 0 && entry.altGroup < MAX_PREFETCH_ALT_GROUPS && altGroupResolved[entry.altGroup] )
		{
			skippedCount++;
			continue;
		}
		const bool resolved = fileSystem->LocateFile( entry.path, entry.source, FSFLAG_SEARCH_DIRS | RESOLVE_PREDICTED );
		bool skipShadowedCache = false;
		if( resolved && entry.pairedSourceIdx >= 0 && entry.pairedSourceIdx < entryCount )
		{
			const char* srcPath = prefetchEntries[entry.pairedSourceIdx].path;
			resolvedFile_t pairedSrc;
			if( fileSystem->LocateFile( srcPath, pairedSrc, FSFLAG_SEARCH_DIRS | RESOLVE_PREDICTED ) )
			{
				const int genLayer = entry.source.layer;
				const int srcLayer = pairedSrc.layer;
				const bool resourcePriority = ( fs_resourceLoadPriority.GetInteger() == 1 );
				const bool isWriteLayerLoose = ( entry.source.kind == 0 && genLayer == fileSystem->GetWriteLayer() );
				if( srcLayer > genLayer && !isWriteLayerLoose )
				{
					skipShadowedCache = true;
				}
				else if( srcLayer <= genLayer && ( fileSystem->InProductionMode() || ( entry.source.kind != 0 && resourcePriority ) ) )
				{
					entry.hasPairedSource = false;
				}
				else
				{
					prefetchEntries[entry.pairedSourceIdx].source = pairedSrc;
					entry.hasPairedSource = true;
					entry.expectedSourceTime = pairedSrc.timestamp;
					entry.expectedSourceLen = pairedSrc.length;
				}
			}
		}
		const uint64 resolveUs = Sys_Microseconds() - stepStart;
		maxResolveUs = Max( maxResolveUs, resolveUs );
		resolveOverruns += resolveUs > sliceBudget;
		const uint64 fallbackLen = ( entry.hasPairedSource && entry.expectedSourceLen <= INT_MAX ) ? entry.expectedSourceLen : 0;
		const uint64 reserveLen = Max<uint64>( entry.source.length, fallbackLen );
		if( skipShadowedCache || !resolved || entry.source.length == 0 || entry.source.length > INT_MAX || reserveLen > budget - Min( reservedBytes, budget ) )
		{
			skippedCount++;
		}
		else
		{
			if( entry.altGroup >= 0 && entry.altGroup < MAX_PREFETCH_ALT_GROUPS )
			{
				altGroupResolved[entry.altGroup] = true;
			}
			reservedBytes += reserveLen;
			// Charge ordering to the admitted step. Preserve map-own priority and
			// stable container/offset ordering within this bounded ready batch.
			int j = batchCount;
			while( j > 0 && index >= mapEntryCount && batch[j - 1] >= mapEntryCount )
			{
				const resolvedFile_t& a = entry.source;
				const resolvedFile_t& b = prefetchEntries[batch[j - 1]].source;
				const int order = idStr::Cmp( a.osPath, b.osPath );
				if( order > 0 || ( order == 0 && a.offset >= b.offset ) ) { break; }
				batch[j] = batch[j - 1];
				j--;
			}
			batch[j] = index;
			batchCount++;
		}
		const uint64 stepUs = Sys_Microseconds() - stepStart;
		maxResolveStepUs = Max( maxResolveStepUs, stepUs );
		admissionResolveStepUs = Prefetch_DecayEstimate( admissionResolveStepUs, stepUs );
	}
	const uint64 publishStart = Sys_Microseconds();
	const int head = requestHead.load( std::memory_order_relaxed );
	for( int i = 0; i < batchCount; i++ )
	{
		requestRing[( head + i ) % MAX_PREFETCH_ENTRIES] = batch[i];
	}
	requestHead.store( head + batchCount, std::memory_order_release );
	// Until the walk is done it can still add entries the resolver has caught up with.
	if( resolveIndex == entryCount && walkDone ) { requestsDone.store( true, std::memory_order_release ); }
	if( workerFinished.load( std::memory_order_acquire ) && completionTail.load( std::memory_order_relaxed ) == completionHead.load( std::memory_order_acquire ) )
	{
		prefetchActive = false;
	}
	maxPublishUs = Max( maxPublishUs, Sys_Microseconds() - publishStart );
	const uint64 elapsed = Sys_Microseconds() - start;
	maxSliceUs = Max( maxSliceUs, elapsed );
	sliceOverruns += elapsed > sliceBudget;
}

void Prefetch_BeginLoad()
{
	if( !com_prefetch.GetBool() )
	{
		Prefetch_Clear();
		return;
	}
	Prefetch_StopWorker();
	prefetchActive = false;
	prefetchServing = entryCount > 0;
}

//puncho start - P2b.1.5
// the store's entry for path, -1 when it holds none
static int Prefetch_Find( const char* path )
{
	idStrStatic< MAX_OSPATH > name = path;
	name.BackSlashesToSlashes();
	name.ToLower();
	const int key = prefetchHash.GenerateKey( name, false );
	for( int i = prefetchHash.First( key ); i != -1; i = prefetchHash.Next( i ) )
	{
		if( name == prefetchEntries[i].path ) { return i; }
	}
	return -1;
}

const resolvedFile_t* Prefetch_Ready( const char* path )
{
	if( !prefetchServing ) { return NULL; }
	const int index = Prefetch_Find( path );
	if( index == -1 ) { return NULL; }
	if( !prefetchEntries[index].ready )
	{
		missCount++;
		return NULL;
	}
	return &prefetchEntries[index].source;
}

static bool Prefetch_IdentityMatches( const resolvedFile_t& a, const resolvedFile_t& b )
{
	if( a.kind != b.kind ||
		a.layer != b.layer ||
		a.compression != b.compression ||
		a.offset != b.offset ||
		a.length != b.length ||
		a.compressedSize != b.compressedSize ||
		a.archiveSize != b.archiveSize ||
		a.timestamp != b.timestamp ||
		a.archiveTime != b.archiveTime ||
		a.crc != b.crc )
	{
		return false;
	}
	if( strcmp( a.osPath, b.osPath ) != 0 )
	{
		return false;
	}
	return true;
}

idFile* Prefetch_Take( const char* path, const resolvedFile_t& source )
{
	if( !prefetchServing ) { return NULL; }
	const int index = Prefetch_Find( path );
	if( index == -1 ) { return NULL; }
	prefetchEntry_t& entry = prefetchEntries[index];
	if( !entry.ready || source.kind < 0 || !Prefetch_IdentityMatches( source, entry.source ) )
	{
		missCount++;
		return NULL;
	}
	//puncho - transitions (stage 3 review): the file takes the buffer (TakeDataOwnership frees it with Mem_Free,
	// as it was allocated), so an opener that keeps it past EndLevelLoad (a RoQ cinematic) never reads freed
	// bytes; a second open of the path goes to the VFS
	idFile_Memory* file = new( TAG_IDFILE ) idFile_Memory( path, ( const char* )entry.bytes, ( int )entry.source.length );
	file->TakeDataOwnership( 64 );
	file->SetTimestamp( entry.source.timestamp );
	entry.bytes = NULL;
	entry.ready = false;
	entry.used = true;
	hitCount++;
	hitBytes += entry.source.length;
	return file;
}
//puncho end

void Prefetch_EndLoad()
{
	if( !prefetchServing ) { return; }
	uint64 unused = 0;
	for( int i = 0; i < entryCount; i++ ) { if( prefetchEntries[i].ready ) { unused += prefetchEntries[i].source.length; } }
	common->Printf( "PREFETCH load hit=%d miss=%d kb=%llu unused_kb=%llu\n", hitCount, missCount, ( unsigned long long )( hitBytes / 1024 ), ( unsigned long long )( unused / 1024 ) );
	common->ReportTransitionMetric( TRANSITION_PF_HIT, hitCount );
	common->ReportTransitionMetric( TRANSITION_PF_MISS, missCount );
	common->ReportTransitionMetric( TRANSITION_PF_KB, hitBytes / 1024 );
	Prefetch_Clear();
}

CONSOLE_COMMAND( prefetchMap, "prefetch a map's cooked bytes", idCmdSystem::ArgCompletion_MapName )
{
	if( args.Argc() == 2 ) { Prefetch_Request( args.Argv( 1 ) ); }
}
CONSOLE_COMMAND( cancelPrefetch, "cancel and free the next-map byte store", NULL )
{
	Prefetch_Clear();
	common->Printf( "PREFETCH cancelled\n" );
}
CONSOLE_COMMAND( listPrefetch, "inspect the next-map byte store", NULL )
{
	common->Printf( "PREFETCH %s entries=%d resolved=%d complete=%d skipped=%d bytes=%llu hit=%d miss=%d maxSliceUs=%llu\n", requestedMap, entryCount, resolveIndex, completedCount, skippedCount, ( unsigned long long )reservedBytes, hitCount, missCount, ( unsigned long long )maxSliceUs );
	for( int i = 0; i < entryCount; i++ )
	{
		common->Printf( "%4d %s ready=%d used=%d\n", i, prefetchEntries[i].path, prefetchEntries[i].ready, prefetchEntries[i].used );
	}
}
