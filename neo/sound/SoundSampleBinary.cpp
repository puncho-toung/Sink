/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2026 Robert Beckebans and contributors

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

#include "SoundSampleBinary.h"

#if defined( USE_SOUND_MIXER ) && defined( SND_MIX_QUARANTINE ) && !defined( _WIN32 )
#include <sys/mman.h>
#include <unistd.h>
#include <mutex>
#include <unordered_map>

namespace
{
	std::mutex							s_quarantineMutex;
	std::unordered_map< void*, size_t >	s_quarantineMap;

	size_t QuarantinePageSize()
	{
		const long ps = sysconf( _SC_PAGESIZE );
		return ( ps > 0 ) ? ( size_t )ps : 4096u;
	}
}
#endif

static constexpr int SOUND_BINARY_MAX_AMPLITUDE = ( 1 << 24 );
static constexpr int SOUND_BINARY_MAX_BUFFERS   = 4096;
static constexpr int SOUND_BINARY_MAX_BUFSIZE   = ( 1 << 28 );

/*
========================
SoundSample_AllocBuffer
========================
*/
void* SoundSample_AllocBuffer( int size, const char* name )
{
	if( size <= 0 )
	{
		return NULL;
	}
#if defined( USE_SOUND_MIXER ) && defined( SND_MIX_QUARANTINE )
#if defined( _WIN32 )
	// A separate reservation for every sample buffer, never reused this run.
	void* p = VirtualAlloc( NULL, Max( 1, size ), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE );
	if( p == NULL )
	{
		idLib::FatalError( "sound quarantine: allocating %d bytes for %s failed", size, name != NULL ? name : "<null>" );
	}
	return p;
#else
	const size_t pageSize = QuarantinePageSize();
	const size_t reqSize = ( size_t )Max( 1, size );
	const size_t rem = reqSize % pageSize;
	const size_t pad = ( rem == 0 ) ? 0u : ( pageSize - rem );
	if( reqSize > ( ~( size_t )0u ) - pad )
	{
		idLib::FatalError( "sound quarantine: size overflow allocating %d bytes for %s", size, name != NULL ? name : "<null>" );
	}
	const size_t mappedSize = reqSize + pad;
	void* p = mmap( NULL, mappedSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0 );
	if( p == MAP_FAILED )
	{
		idLib::FatalError( "sound quarantine: allocating %d bytes for %s failed", size, name != NULL ? name : "<null>" );
	}
	{
		std::lock_guard< std::mutex > lock( s_quarantineMutex );
		s_quarantineMap[ p ] = mappedSize;
	}
	return p;
#endif
#else
	( void )name;
	return Mem_Alloc( size, TAG_AUDIO );
#endif
}

/*
========================
SoundSample_FreeBuffer
========================
*/
void SoundSample_FreeBuffer( void* p )
{
#if defined( USE_SOUND_MIXER ) && defined( SND_MIX_QUARANTINE )
	if( p == NULL )
	{
		return;
	}
#if defined( _WIN32 )
	MEMORY_BASIC_INFORMATION info;
	if( VirtualQuery( p, &info, sizeof( info ) ) != sizeof( info ) || info.AllocationBase != p || info.State != MEM_COMMIT )
	{
		idLib::FatalError( "sound quarantine: invalid buffer at free" );
	}
	memset( p, 0xDD, info.RegionSize );
	// Decommit removes access and physical storage, but keeps the address reserved forever.
	if( !VirtualFree( p, info.RegionSize, MEM_DECOMMIT ) )
	{
		idLib::FatalError( "sound quarantine: decommitting a buffer failed" );
	}
#else
	size_t mappedSize = 0;
	{
		std::lock_guard< std::mutex > lock( s_quarantineMutex );
		auto it = s_quarantineMap.find( p );
		if( it == s_quarantineMap.end() )
		{
			idLib::FatalError( "sound quarantine: invalid buffer at free" );
		}
		mappedSize = it->second;
		s_quarantineMap.erase( it );
	}
	memset( p, 0xDD, mappedSize );
	// Keep the virtual address reserved forever and unreadable so any use-after-free faults immediately.
	if( mprotect( p, mappedSize, PROT_NONE ) != 0 )
	{
		idLib::FatalError( "sound quarantine: mprotect(PROT_NONE) failed" );
	}
	madvise( p, mappedSize, MADV_DONTNEED );
#endif
#else
	Mem_Free( p );
#endif
}

/*
========================
SoundSample_WriteGenerated
========================
*/
bool SoundSample_WriteGenerated( idFile* fileOut,
								 ID_TIME_T timestamp,
								 bool loaded,
								 int playBegin,
								 int playLength,
								 idWaveFile::waveFmt_t& format,
								 const idList< byte, TAG_AMPLITUDE >& amplitude,
								 int totalBufferSize,
								 const idList< soundSampleBuffer_t, TAG_AUDIO >& buffers )
{
	if( fileOut == NULL )
	{
		return false;
	}

	const uint32 magic = SOUND_MAGIC_IDMSA;
	if( fileOut->WriteBig( magic ) != sizeof( magic ) ||
		fileOut->WriteBig( timestamp ) != sizeof( timestamp ) ||
		fileOut->WriteBig( loaded ) != sizeof( loaded ) ||
		fileOut->WriteBig( playBegin ) != sizeof( playBegin ) ||
		fileOut->WriteBig( playLength ) != sizeof( playLength ) )
	{
		return false;
	}

	if( !idWaveFile::WriteWaveFormatDirect( format, fileOut, false ) )
	{
		return false;
	}

	const int ampNum = amplitude.Num();
	if( fileOut->WriteBig( ampNum ) != sizeof( ampNum ) )
	{
		return false;
	}
	if( ampNum > 0 && fileOut->Write( amplitude.Ptr(), ampNum ) != ampNum )
	{
		return false;
	}

	const int numBuffers = buffers.Num();
	if( fileOut->WriteBig( totalBufferSize ) != sizeof( totalBufferSize ) ||
		fileOut->WriteBig( numBuffers ) != sizeof( numBuffers ) )
	{
		return false;
	}

	for( int i = 0; i < numBuffers; i++ )
	{
		const int numSamples = buffers[ i ].numSamples;
		const int bufSize = buffers[ i ].bufferSize;
		if( fileOut->WriteBig( numSamples ) != sizeof( numSamples ) ||
			fileOut->WriteBig( bufSize ) != sizeof( bufSize ) )
		{
			return false;
		}
		if( bufSize > 0 && fileOut->Write( buffers[ i ].buffer, bufSize ) != bufSize )
		{
			return false;
		}
	}

	return true;
}

/*
========================
SoundSample_ReadGenerated
========================
*/
bool SoundSample_ReadGenerated( idFile* fileIn,
								const char* sampleName,
								ID_TIME_T& timestamp,
								bool& loaded,
								int& playBegin,
								int& playLength,
								idWaveFile::waveFmt_t& format,
								idList< byte, TAG_AMPLITUDE >& amplitude,
								int& totalBufferSize,
								idList< soundSampleBuffer_t, TAG_AUDIO >& buffers )
{
	if( fileIn == NULL )
	{
		return false;
	}

	const int fileLen = fileIn->Length();
	auto HasRemainingBytes = [ fileIn, fileLen ]( int64 need ) -> bool
	{
		if( need < 0 )
		{
			return false;
		}
		if( fileLen <= 0 )
		{
			return need == 0;
		}
		const int pos = fileIn->Tell();
		if( pos < 0 || pos > fileLen )
		{
			return false;
		}
		return need <= ( int64 )( fileLen - pos );
	};

	uint32 magic = 0;
	if( fileIn->ReadBig( magic ) != sizeof( magic ) || magic != SOUND_MAGIC_IDMSA )
	{
		return false;
	}

	ID_TIME_T inTimestamp = FILE_NOT_FOUND_TIMESTAMP;
	bool inLoaded = false;
	int inPlayBegin = 0;
	int inPlayLength = 0;
	if( fileIn->ReadBig( inTimestamp ) != sizeof( inTimestamp ) ||
		fileIn->ReadBig( inLoaded ) != sizeof( inLoaded ) ||
		fileIn->ReadBig( inPlayBegin ) != sizeof( inPlayBegin ) ||
		fileIn->ReadBig( inPlayLength ) != sizeof( inPlayLength ) )
	{
		return false;
	}

	if( inPlayBegin < 0 || inPlayLength < 0 )
	{
		return false;
	}

	idWaveFile::waveFmt_t inFormat;
	memset( &inFormat, 0, sizeof( inFormat ) );
	if( !idWaveFile::ReadWaveFormatDirect( inFormat, fileIn ) )
	{
		return false;
	}
	if( inFormat.basic.numChannels < 1 || inFormat.basic.numChannels > 8 || inFormat.basic.samplesPerSec == 0 )
	{
		return false;
	}

	int amplitudeNum = 0;
	if( fileIn->ReadBig( amplitudeNum ) != sizeof( amplitudeNum ) )
	{
		return false;
	}
	if( amplitudeNum < 0 || amplitudeNum > SOUND_BINARY_MAX_AMPLITUDE || !HasRemainingBytes( amplitudeNum ) )
	{
		return false;
	}

	idList< byte, TAG_AMPLITUDE > inAmplitude;
	if( amplitudeNum > 0 )
	{
		inAmplitude.SetNum( amplitudeNum );
		if( fileIn->Read( inAmplitude.Ptr(), amplitudeNum ) != amplitudeNum )
		{
			return false;
		}
	}

	int inTotalBufferSize = 0;
	int numBuffers = 0;
	if( fileIn->ReadBig( inTotalBufferSize ) != sizeof( inTotalBufferSize ) ||
		fileIn->ReadBig( numBuffers ) != sizeof( numBuffers ) )
	{
		return false;
	}
	if( inTotalBufferSize < 0 || numBuffers <= 0 || numBuffers > SOUND_BINARY_MAX_BUFFERS )
	{
		return false;
	}

	idList< soundSampleBuffer_t, TAG_AUDIO > inBuffers;
	inBuffers.SetNum( numBuffers );
	for( int i = 0; i < numBuffers; i++ )
	{
		inBuffers[ i ].buffer = NULL;
		inBuffers[ i ].bufferSize = 0;
		inBuffers[ i ].numSamples = 0;
	}

	auto FreeInBuffers = [ &inBuffers ]()
	{
		for( int j = 0; j < inBuffers.Num(); j++ )
		{
			if( inBuffers[ j ].buffer != NULL )
			{
				SoundSample_FreeBuffer( inBuffers[ j ].buffer );
				inBuffers[ j ].buffer = NULL;
			}
		}
		inBuffers.Clear();
	};

	int64 sumBufBytes = 0;
	for( int i = 0; i < numBuffers; i++ )
	{
		int numSamples = 0;
		int bufSize = 0;
		if( fileIn->ReadBig( numSamples ) != sizeof( numSamples ) ||
			fileIn->ReadBig( bufSize ) != sizeof( bufSize ) )
		{
			FreeInBuffers();
			return false;
		}
		if( bufSize <= 0 || bufSize > SOUND_BINARY_MAX_BUFSIZE || !HasRemainingBytes( bufSize ) )
		{
			FreeInBuffers();
			return false;
		}
		sumBufBytes += ( int64 )bufSize;
		if( sumBufBytes > ( int64 )inTotalBufferSize )
		{
			FreeInBuffers();
			return false;
		}

		void* buf = SoundSample_AllocBuffer( bufSize, sampleName );
		if( buf == NULL )
		{
			FreeInBuffers();
			return false;
		}
		if( fileIn->Read( buf, bufSize ) != bufSize )
		{
			SoundSample_FreeBuffer( buf );
			FreeInBuffers();
			return false;
		}

		inBuffers[ i ].numSamples = numSamples;
		inBuffers[ i ].bufferSize = bufSize;
		inBuffers[ i ].buffer = buf;
	}

	timestamp = inTimestamp;
	loaded = inLoaded;
	playBegin = inPlayBegin;
	playLength = inPlayLength;
	format = inFormat;
	amplitude = inAmplitude;
	totalBufferSize = inTotalBufferSize;
	for( int i = 0; i < buffers.Num(); i++ )
	{
		if( buffers[ i ].buffer != NULL )
		{
			SoundSample_FreeBuffer( buffers[ i ].buffer );
			buffers[ i ].buffer = NULL;
		}
	}
	buffers = inBuffers;
	inBuffers.Clear();
	return true;
}
