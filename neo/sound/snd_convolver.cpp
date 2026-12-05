//puncho - C1-K: R-C1-1 to R-C1-16. No engine state; both hosts compile this file.
//puncho - WP-R4ab (R4a1, R4a2): above 128 partitions a 16-partition head plus 7680-point tail groups, R-R4-1 to R-R4-9.
#include "snd_convolver.h"
#include "../libs/pffft/pffft.h"
#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/*
========================
idSoundConvolver::idSoundConvolver
========================
*/
idSoundConvolver::idSoundConvolver() :
	setup( NULL ), largeSetup( NULL ), irSpectra( NULL ), inputSpectra( NULL ), accumulators( NULL ),
	window( NULL ), timeBuffer( NULL ), work( NULL ), largeIr( NULL ), largeHistory( NULL ), sums( NULL ),
	largeWindow( NULL ), largeTime( NULL ), largeWork( NULL ), ready( NULL ), live( NULL ), loadedMask( NULL ), dirty( NULL ),
	capacity( 0 ), smallSlots( 0 ), liveBytes( 0 ), capacityGroups( 0 ), partitions( 0 ), groups( 0 ), ringLength( 0 ),
	head( 0 ), earlyHead( 0 ), tail( 0 ), lateTail( 0 ), earlyTail( 0 ),
	newestGroup( 0 ), localPhase( 0 ), lastPhase( 0 ), lastRoomPhase( 0 ), lastGlobal( false ),
	loading( false ), jobLive( false ), readyLive( false ), collectLive( false ), previousCollectLive( false ),
	previousInGain( 0.0f ), previousEarlyInGain( 0.0f ), previousEarlyGain( 0.0f ), previousLateGain( 0.0f ), previousLive( false ),
	previousEarlyLive( false ), gainsValid( false )
#ifndef NDEBUG
	, busy( false )
#endif
{
	memset( nearInputs, 0, sizeof( nearInputs ) );	//puncho - TE7a2a r1: O-3, both near inputs (POD)
	nearTurn = 0;	//puncho - TE7a2a r2: price
}

/*
========================
SndConvolver_NearSlots

TE7a2a r1 (AXTE7A2A-O-3): a near input's ring length for a count of partitions (the
arena's capacity, or the committed response's). Input 0 feeds partitions 0..7, so it
keeps min( n, 8 ) spectra; input 1 feeds 8..15, and partition 15 reads the spectrum of
15 blocks back, so it keeps min( n, 16 ) of them, and none when n < 9 (no partition 8).
========================
*/
static_assert( 2 * SND_CONV_NEAR_PARTITIONS == SND_CONV_HEAD_PARTITIONS, "the two near inputs are a long room's head" );

static int SndConvolver_NearSlots( int count, int input )
{
	if ( input == 0 )
	{
		return count < SND_CONV_NEAR_PARTITIONS ? count : SND_CONV_NEAR_PARTITIONS;
	}
	return count <= SND_CONV_NEAR_PARTITIONS ? 0 : ( count < 2 * SND_CONV_NEAR_PARTITIONS ? count : 2 * SND_CONV_NEAR_PARTITIONS );
}

/*
========================
idSoundConvolver::MemoryBytes

WP-R4 C-R4-2. E = min( C, 8 ) early-input slots, an eighth small scratch FFT and E
flag bytes hold R4c's combined early input; R4a1 reserved them, so the size stands.
C <= 128: 2C IR, C history, E early, 8 scratch, then C + E flags.
C > 128: 2H IR, H history, E early, 8 scratch; 2G tail IR, G raw taps/history,
two sums, window, time and work of 7680; the stereo ready group; then H + 8G ring
flags, E early flags, G loaded masks and G dirty flags.
TE7a2a (TE7 D5), r1 (O-1, O-3): either size then grows by each near input's slots
(SndConvolver_NearSlots), its window and its cross-fade's two accumulators after every
float array, and its flags after every flag: 115,216 or 115,232 bytes (the flags'
rounding) an arena of 16 partitions or more, sized here so the audio thread allocates
nothing.
========================
*/
size_t idSoundConvolver::MemoryBytes( int maxPartitions )
{
	if ( maxPartitions < 1 || maxPartitions > SND_CONV_MAX_PARTITIONS )
	{
		return 0;
	}
	const size_t early = maxPartitions < SND_CONV_EARLY_PARTITIONS ? maxPartitions : SND_CONV_EARLY_PARTITIONS;
	//puncho - TE7a2a r1: O-3: two near inputs, each slots + window + two fade accumulators of floats, slots of flags
	const size_t nearSlots = SndConvolver_NearSlots( maxPartitions, 0 ) + SndConvolver_NearSlots( maxPartitions, 1 );
	const size_t nearFloats = ( nearSlots + ( SndConvolver_NearSlots( maxPartitions, 1 ) > 0 ? 6 : 3 ) ) * SND_CONV_FFT;
	if ( maxPartitions <= SND_CONV_SHORT_PARTITIONS )
	{
		// Every float array is a whole FFT; flags come last, rounded to 16 bytes.
		return ( ( 3 * (size_t)maxPartitions + early + 8 ) * SND_CONV_FFT + nearFloats ) * sizeof( float ) +
			( ( maxPartitions + early + nearSlots + 15 ) & ~(size_t)15 );
	}
	const size_t groupCount = ( maxPartitions - SND_CONV_HEAD_PARTITIONS + SND_CONV_GROUP_PARTITIONS - 1 ) / SND_CONV_GROUP_PARTITIONS;
	const size_t floats = ( 3 * SND_CONV_HEAD_PARTITIONS + early + 8 ) * SND_CONV_FFT + ( 3 * groupCount + 5 ) * SND_CONV_LARGE_FFT + 2 * SND_CONV_GROUP +
		nearFloats;
	return floats * sizeof( float ) + ( ( SND_CONV_HEAD_PARTITIONS + early + 10 * groupCount + nearSlots + 15 ) & ~(size_t)15 );
}

bool idSoundConvolver::Init( void* memory, int maxPartitions )
{
	assert( !busy );
	assert( setup == NULL );
	if ( setup != NULL || MemoryBytes( maxPartitions ) == 0 || memory == NULL || ( (uintptr_t)memory & 15 ) != 0 )
	{
		return false;
	}
	const bool longArena = maxPartitions > SND_CONV_SHORT_PARTITIONS;
	if ( ( SND_CONV_FFT != 1024 && SND_CONV_FFT != 960 ) || !pffft_is_valid_size( SND_CONV_FFT, PFFFT_REAL ) ||
		( longArena && !pffft_is_valid_size( SND_CONV_LARGE_FFT, PFFFT_REAL ) ) )
	{
		return false;
	}
#ifndef NDEBUG
	busy = true;
#endif
	setup = pffft_new_setup( SND_CONV_FFT, PFFFT_REAL );
	largeSetup = setup != NULL && longArena ? pffft_new_setup( SND_CONV_LARGE_FFT, PFFFT_REAL ) : NULL;
	if ( setup == NULL || ( longArena && largeSetup == NULL ) )
	{
		// R-R4-9: unwind the first setup; the instance stays uninitialised and safe to call.
		if ( setup != NULL )
		{
			pffft_destroy_setup( (PFFFT_Setup*)setup );
			setup = NULL;
		}
#ifndef NDEBUG
		busy = false;
#endif
		return false;
	}
	capacity = maxPartitions;
	smallSlots = longArena ? SND_CONV_HEAD_PARTITIONS : capacity;
	capacityGroups = longArena ? ( capacity - SND_CONV_HEAD_PARTITIONS + SND_CONV_GROUP_PARTITIONS - 1 ) / SND_CONV_GROUP_PARTITIONS : 0;
	liveBytes = longArena ? SND_CONV_HEAD_PARTITIONS + SND_CONV_GROUP_PARTITIONS * capacityGroups : capacity;
	const int early = capacity < SND_CONV_EARLY_PARTITIONS ? capacity : SND_CONV_EARLY_PARTITIONS;
	irSpectra = (float*)memory;
	inputSpectra = irSpectra + 2 * smallSlots * SND_CONV_FFT;
	// R4c's combined slots follow the history; its combined window follows the window. The three are found from
	// inputSpectra, window and live where used, which keeps the object at its size.
	accumulators = inputSpectra + ( smallSlots + early ) * SND_CONV_FFT;
	window = accumulators + 4 * SND_CONV_FFT;
	timeBuffer = window + 2 * SND_CONV_FFT;
	work = timeBuffer + SND_CONV_FFT;
	float* end = work + SND_CONV_FFT;
	if ( longArena )
	{
		largeIr = end;
		largeHistory = largeIr + 2 * capacityGroups * SND_CONV_LARGE_FFT;
		sums = largeHistory + capacityGroups * SND_CONV_LARGE_FFT;
		largeWindow = sums + 2 * SND_CONV_LARGE_FFT;
		largeTime = largeWindow + SND_CONV_LARGE_FFT;
		largeWork = largeTime + SND_CONV_LARGE_FFT;
		ready = largeWork + SND_CONV_LARGE_FFT;
		end = ready + 2 * SND_CONV_GROUP;
	}
	//puncho - TE7a2a r1: O-1, O-3 (on D5): each near input's ring, window and two fade accumulators follow every other
	// float region (all whole FFTs or 3528-float halves, so 16-byte aligned), its flags every other flag; MemoryBytes
	// counts them. Input 1 has none of them in an arena of 8 partitions or fewer.
	memset( nearInputs, 0, sizeof( nearInputs ) );
	for ( int n = 0; n < 2; ++n )
	{
		const int slots = SndConvolver_NearSlots( capacity, n );
		if ( slots > 0 )
		{
			nearInputs[n].spectra = end;
			nearInputs[n].window = end + slots * SND_CONV_FFT;
			nearInputs[n].fade = nearInputs[n].window + SND_CONV_FFT;
			end = nearInputs[n].fade + 2 * SND_CONV_FFT;
		}
	}
	live = (unsigned char*)end;
	// R4c's early-input flags follow the ring flags.
	loadedMask = longArena ? live + liveBytes + early : NULL;
	dirty = longArena ? loadedMask + capacityGroups : NULL;
	nearInputs[0].flags = live + liveBytes + early + ( longArena ? 2 * capacityGroups : 0 );	//puncho - TE7a2a r1: O-3
	nearInputs[1].flags = nearInputs[1].spectra != NULL ? nearInputs[0].flags + SndConvolver_NearSlots( capacity, 0 ) : NULL;
	// Touch every page on the caller's thread so the first audio blocks take no page fault.
	memset( memory, 0, MemoryBytes( maxPartitions ) );
	partitions = groups = ringLength = 0;
	loading = false;
	ClearHistory();
#ifndef NDEBUG
	busy = false;
#endif
	return true;
}

void idSoundConvolver::Shutdown()
{
	assert( !busy );
#ifndef NDEBUG
	busy = true;
#endif
	pffft_destroy_setup( (PFFFT_Setup*)setup );
	pffft_destroy_setup( (PFFFT_Setup*)largeSetup );
	setup = largeSetup = NULL;
	irSpectra = inputSpectra = accumulators = window = timeBuffer = work = NULL;
	largeIr = largeHistory = sums = largeWindow = largeTime = largeWork = ready = NULL;
	live = loadedMask = dirty = NULL;
	capacity = smallSlots = liveBytes = capacityGroups = partitions = groups = ringLength = head = tail = 0;
	earlyHead = lateTail = earlyTail = 0;
	newestGroup = localPhase = lastPhase = lastRoomPhase = 0;
	lastGlobal = loading = jobLive = readyLive = collectLive = previousCollectLive = false;
	previousInGain = previousEarlyInGain = previousEarlyGain = previousLateGain = 0.0f;
	previousLive = previousEarlyLive = gainsValid = false;
	memset( nearInputs, 0, sizeof( nearInputs ) );	//puncho - TE7a2a r1: O-3
	nearTurn = 0;	//puncho - TE7a2a r2: price
#ifndef NDEBUG
	busy = false;
#endif
}

/*
========================
idSoundConvolver::ClearWindows

R-R4-7: every history is invalidated by its flags and the bounded windows and ready
group are zeroed, so that nothing old or padded reappears and the next first feed
sees the zero prefix. The local clock restarts. Spectra stay; nothing is allocated.
R4c (DR-500, AXDC-4): the combined ring goes by its flags, and the combined window
is zeroed with L's: both preallocated input windows (R-R4-7).
========================
*/
void idSoundConvolver::ClearWindows()
{
	memset( live, 0, liveBytes );
	memset( live + liveBytes, 0, capacity < SND_CONV_EARLY_PARTITIONS ? capacity : SND_CONV_EARLY_PARTITIONS );
	memset( window + SND_CONV_FFT, 0, SND_CONV_FFT * sizeof( float ) );
	memset( window, 0, SND_CONV_FFT * sizeof( float ) );
	if ( largeSetup != NULL )
	{
		memset( largeWindow, 0, SND_CONV_LARGE_FFT * sizeof( float ) );
		memset( ready, 0, 2 * SND_CONV_GROUP * sizeof( float ) );
	}
	head = 0;
	earlyHead = 0;
	newestGroup = 0;
	localPhase = 0;
	previousLive = false;
	previousEarlyLive = false;
	jobLive = readyLive = collectLive = previousCollectLive = false;
	//puncho - TE7a2a r1: O-3 (on D5): each near ring goes by its flags and its window is zeroed, as E's
	for ( int n = 0; n < 2; ++n )
	{
		nearInput_t& in = nearInputs[n];
		if ( in.spectra != NULL )
		{
			memset( in.flags, 0, SndConvolver_NearSlots( capacity, n ) );
			memset( in.window, 0, SND_CONV_FFT * sizeof( float ) );
		}
		in.head = 0;
		in.previousLive = false;
	}
	//puncho - TE7a2a r3: AXTE7A2A-M-R1-1: here, not in ClearHistory, so a slot drained by itself and reused starts input 0 too
	nearTurn = 0;	//puncho - TE7a2a r2: price: a reset room's first contested block goes to input 0, so runs repeat
}

void idSoundConvolver::ClearHistory()
{
	ClearWindows();
	lateTail = earlyTail = 0;
	tail = 0;
	gainsValid = false;
	previousInGain = previousEarlyInGain = previousEarlyGain = previousLateGain = 0.0f;
	//puncho - TE7a2a r1: O-3 (on D8): a reset ring is silent, so each input's next live call snaps its scales
	for ( int n = 0; n < 2; ++n )
	{
		nearInputs[n].tail = 0;
		memset( nearInputs[n].scales, 0, sizeof( nearInputs[n].scales ) );
	}
}

void idSoundConvolver::BeginIR()
{
	assert( !busy );
	if ( setup == NULL )
	{
		return;
	}
#ifndef NDEBUG
	busy = true;
#endif
	partitions = groups = ringLength = 0;
	memset( irSpectra, 0, 2 * smallSlots * SND_CONV_FFT * sizeof( float ) );
	//puncho - DR-476 (AXQ-5): the main thread also writes every other region the audio path writes, so that after a
	// working-set trim the first audio calls of the new room fault no arena page back in: the small history, the
	// accumulators, the time and work buffers, and in a long arena the sums and the 7680 time and work. ClearHistory
	// writes the window, the ring flags, the 7680 window and the ready group. R4c: also the combined slots (they follow
	// the history); ClearHistory writes the combined window and flags. The contents are never read before the audio
	// path writes them. The PFFFT setups live outside the arena and are not touched here (DR-482, AXQ2-1): after
	// a trim, a setup the load did not use (the 7680 one when no tail group was transformed, as in a sparse long room)
	// faults its tables on its first audio transform (PX5R-1, R4b1's).
	const int early = capacity < SND_CONV_EARLY_PARTITIONS ? capacity : SND_CONV_EARLY_PARTITIONS;
	memset( inputSpectra, 0, ( smallSlots + early ) * SND_CONV_FFT * sizeof( float ) );
	memset( accumulators, 0, 4 * SND_CONV_FFT * sizeof( float ) );
	memset( timeBuffer, 0, SND_CONV_FFT * sizeof( float ) );
	memset( work, 0, SND_CONV_FFT * sizeof( float ) );
	//puncho - TE7a2a r1: O-1, O-3 (DR-476's rule): each near ring and its fade accumulators too; ClearHistory writes the windows
	// and flags
	for ( int n = 0; n < 2; ++n )
	{
		if ( nearInputs[n].spectra != NULL )
		{
			memset( nearInputs[n].spectra, 0, SndConvolver_NearSlots( capacity, n ) * SND_CONV_FFT * sizeof( float ) );
			memset( nearInputs[n].fade, 0, 2 * SND_CONV_FFT * sizeof( float ) );
		}
	}
	if ( largeSetup != NULL )
	{
		//puncho - R4b1 (PX5R-1, PX5-4): the tail IR and the raw taps (4.42 MB at C400) are not cleared here. EndIR
		// zeroes what the committed response uses and the loads did not write (SndConvolver_ZeroHoles), so a partition
		// never loaded is still a hole of zeros (R-R4-6) and the audio path still writes only pages main touched.
		memset( sums, 0, 2 * SND_CONV_LARGE_FFT * sizeof( float ) );
		memset( largeTime, 0, SND_CONV_LARGE_FFT * sizeof( float ) );
		memset( largeWork, 0, SND_CONV_LARGE_FFT * sizeof( float ) );
		memset( loadedMask, 0, capacityGroups );
		memset( dirty, 0, capacityGroups );
	}
	loading = true;
	ClearHistory();
#ifndef NDEBUG
	busy = false;
#endif
}

/*
========================
idSoundConvolver::TransformGroup

A tail group's raw taps, left then right 3528 each in its slot, padded to 7680 and
scaled once by 1/7680 (R-R4-3).
========================
*/
void idSoundConvolver::TransformGroup( int group )
{
	for ( int channel = 0; channel < 2; ++channel )
	{
		memcpy( largeTime, largeHistory + group * SND_CONV_LARGE_FFT + channel * SND_CONV_GROUP, SND_CONV_GROUP * sizeof( float ) );
		memset( largeTime + SND_CONV_GROUP, 0, ( SND_CONV_LARGE_FFT - SND_CONV_GROUP ) * sizeof( float ) );
		float* spectrum = largeIr + ( 2 * group + channel ) * SND_CONV_LARGE_FFT;
		pffft_transform( (PFFFT_Setup*)largeSetup, largeTime, spectrum, largeWork, PFFFT_FORWARD );
		for ( int i = 0; i < SND_CONV_LARGE_FFT; ++i )
		{
			spectrum[i] *= 1.0f / SND_CONV_LARGE_FFT;
		}
	}
	dirty[group] = 0;
}

/*
========================
SndConvolver_ZeroHoles

R4b1: EndIR's share of the clear BeginIR no longer does. A group slot the committed
response uses gets zeros where no load wrote, so that its holes are zeros and every
page of it is touched on main: the whole slot if nothing was loaded, else each
missing partition of both channels and the slot's tail beyond 2L, which only the
audio path's forward transforms write.
========================
*/
static void SndConvolver_ZeroHoles( float* slot, unsigned char loaded )
{
	if ( loaded == 0 )
	{
		memset( slot, 0, SND_CONV_LARGE_FFT * sizeof( float ) );
		return;
	}
	for ( int part = 0; part < SND_CONV_GROUP_PARTITIONS; ++part )
	{
		if ( ( loaded & ( 1 << part ) ) == 0 )
		{
			memset( slot + part * SND_CONV_BLOCK, 0, SND_CONV_BLOCK * sizeof( float ) );
			memset( slot + SND_CONV_GROUP + part * SND_CONV_BLOCK, 0, SND_CONV_BLOCK * sizeof( float ) );
		}
	}
	memset( slot + 2 * SND_CONV_GROUP, 0, ( SND_CONV_LARGE_FFT - 2 * SND_CONV_GROUP ) * sizeof( float ) );
}

void idSoundConvolver::LoadPartition( int k, const float* left, const float* right )
{
	assert( !busy );
	assert( setup != NULL && loading && k >= 0 && k < capacity && left != NULL && right != NULL );
	if ( setup == NULL || !loading || k < 0 || k >= capacity || left == NULL || right == NULL )
	{
		return;
	}
#ifndef NDEBUG
	busy = true;
#endif
	if ( k < smallSlots )
	{
		for ( int channel = 0; channel < 2; ++channel )
		{
			const float* taps = channel == 0 ? left : right;
			for ( int i = 0; i < SND_CONV_BLOCK; ++i )
			{
				// These comparisons reject both infinities and NaN, without a platform macro.
				timeBuffer[i] = taps[i] >= -FLT_MAX && taps[i] <= FLT_MAX ? taps[i] : 0.0f;
			}
			memset( timeBuffer + SND_CONV_BLOCK, 0, ( SND_CONV_FFT - SND_CONV_BLOCK ) * sizeof( float ) );
			float* spectrum = irSpectra + ( 2 * k + channel ) * SND_CONV_FFT;
			pffft_transform( (PFFFT_Setup*)setup, timeBuffer, spectrum, work, PFFFT_FORWARD );
			// R-C1-7: normalize exactly once, while loading. Multiply-add uses scale 1.
			for ( int i = 0; i < SND_CONV_FFT; ++i )
			{
				spectrum[i] *= 1.0f / SND_CONV_FFT;
			}
		}
	}
	else
	{
		// R-R4-6: a tail partition is copied raw into its group's slot. The group transforms on its eighth distinct
		// partition and again on any later replacement; k is never a cursor.
		const int group = ( k - SND_CONV_HEAD_PARTITIONS ) / SND_CONV_GROUP_PARTITIONS;
		const int part = ( k - SND_CONV_HEAD_PARTITIONS ) % SND_CONV_GROUP_PARTITIONS;
		for ( int channel = 0; channel < 2; ++channel )
		{
			const float* taps = channel == 0 ? left : right;
			float* raw = largeHistory + group * SND_CONV_LARGE_FFT + channel * SND_CONV_GROUP + part * SND_CONV_BLOCK;
			for ( int i = 0; i < SND_CONV_BLOCK; ++i )
			{
				raw[i] = taps[i] >= -FLT_MAX && taps[i] <= FLT_MAX ? taps[i] : 0.0f;
			}
		}
		loadedMask[group] |= (unsigned char)( 1 << part );
		dirty[group] = 1;
		if ( loadedMask[group] == 0xff )
		{
			TransformGroup( group );
		}
	}
#ifndef NDEBUG
	busy = false;
#endif
}

void idSoundConvolver::EndIR( int numPartitions )
{
	assert( !busy );
	assert( setup != NULL && loading && numPartitions >= 0 && numPartitions <= capacity );
	if ( setup == NULL || !loading || numPartitions < 0 || numPartitions > capacity )
	{
		return;
	}
#ifndef NDEBUG
	busy = true;
#endif
	partitions = numPartitions;
	groups = 0;
	ringLength = numPartitions;
	if ( numPartitions > SND_CONV_SHORT_PARTITIONS )
	{
		// R-R4-6: drop the taps at and beyond 441P in the final group, then transform every group still dirty.
		groups = ( numPartitions - SND_CONV_HEAD_PARTITIONS + SND_CONV_GROUP_PARTITIONS - 1 ) / SND_CONV_GROUP_PARTITIONS;
		const int kept = numPartitions - SND_CONV_HEAD_PARTITIONS - ( groups - 1 ) * SND_CONV_GROUP_PARTITIONS;
		if ( kept < SND_CONV_GROUP_PARTITIONS )
		{
			float* raw = largeHistory + ( groups - 1 ) * SND_CONV_LARGE_FFT + kept * SND_CONV_BLOCK;
			memset( raw, 0, ( SND_CONV_GROUP - kept * SND_CONV_BLOCK ) * sizeof( float ) );
			memset( raw + SND_CONV_GROUP, 0, ( SND_CONV_GROUP - kept * SND_CONV_BLOCK ) * sizeof( float ) );
			dirty[groups - 1] = 1;
		}
		for ( int group = 0; group < groups; ++group )
		{
			SndConvolver_ZeroHoles( largeHistory + group * SND_CONV_LARGE_FFT, loadedMask[group] );
			if ( loadedMask[group] == 0 )
			{
				// R4b1: a group never loaded has zero spectra; no transform is needed to know it.
				memset( largeIr + 2 * group * SND_CONV_LARGE_FFT, 0, 2 * SND_CONV_LARGE_FFT * sizeof( float ) );
				dirty[group] = 0;
			}
			if ( dirty[group] )
			{
				TransformGroup( group );
			}
		}
		ringLength = SND_CONV_HEAD_PARTITIONS;
	}
	else if ( largeSetup != NULL )
	{
		// R-R4-3: a short response in a long arena runs the uniform algorithm. Its partitions 16.. become small
		// spectra in the tail IR region, from the raw taps, before those raw slots become its history.
		const int tailPartitions = numPartitions > SND_CONV_HEAD_PARTITIONS ? numPartitions - SND_CONV_HEAD_PARTITIONS : 0;
		for ( int group = 0; group * SND_CONV_GROUP_PARTITIONS < tailPartitions; ++group )
		{
			SndConvolver_ZeroHoles( largeHistory + group * SND_CONV_LARGE_FFT, loadedMask[group] );
		}
		for ( int k = SND_CONV_HEAD_PARTITIONS; k < numPartitions; ++k )
		{
			const int tailIndex = k - SND_CONV_HEAD_PARTITIONS;
			const float* raw = largeHistory + ( tailIndex / SND_CONV_GROUP_PARTITIONS ) * SND_CONV_LARGE_FFT +
				( tailIndex % SND_CONV_GROUP_PARTITIONS ) * SND_CONV_BLOCK;
			for ( int channel = 0; channel < 2; ++channel )
			{
				memcpy( timeBuffer, raw + channel * SND_CONV_GROUP, SND_CONV_BLOCK * sizeof( float ) );
				memset( timeBuffer + SND_CONV_BLOCK, 0, ( SND_CONV_FFT - SND_CONV_BLOCK ) * sizeof( float ) );
				float* spectrum = largeIr + ( 2 * tailIndex + channel ) * SND_CONV_FFT;
				pffft_transform( (PFFFT_Setup*)setup, timeBuffer, spectrum, work, PFFFT_FORWARD );
				for ( int i = 0; i < SND_CONV_FFT; ++i )
				{
					spectrum[i] *= 1.0f / SND_CONV_FFT;
				}
			}
		}
		// R4b1: the raw slots now hold the history of partitions 16.., S floats each, which only the audio path writes.
		memset( largeHistory, 0, (size_t)tailPartitions * SND_CONV_FFT * sizeof( float ) );
	}
	loading = false;
	ClearHistory();
#ifndef NDEBUG
	busy = false;
#endif
}

void idSoundConvolver::Flush()
{
	assert( !busy );
	if ( setup == NULL )
	{
		return;
	}
#ifndef NDEBUG
	busy = true;
#endif
	ClearHistory();
#ifndef NDEBUG
	busy = false;
#endif
}

int idSoundConvolver::TailBlocksLeft() const
{
	assert( !busy );
	return tail;
}

/*
========================
idSoundConvolver::CostUnits

R-R4-5: the peak work of one room per block, in uniform 441-partition units, for
R2b2's budget of 800. A long room's peak (head plus F+2I or a product slice) is
reserved as 128 uniform partitions. 400 is R1's room cap; an invalid count costs
801, so that it can never enter the budget as free work.
TE7a2a (trap 7), r1 (DR-717): this prices the response alone. The near inputs add the
same work on every block and every phase, whatever P is (two forwards and at most 32
products; on a block where scales move, up to 8 more products and two inverses for
the cross-fade; r2, at most four partitions of one input): the pool reserves
SND_CONV_NEAR_UNITS once, for P's slot.
========================
*/
int idSoundConvolver::CostUnits( int numPartitions )
{
	if ( numPartitions < 0 || numPartitions > 400 )
	{
		return 801;
	}
	return numPartitions <= SND_CONV_SHORT_PARTITIONS ? numPartitions : SND_CONV_SHORT_PARTITIONS;
}

// The output ramp of C1: (i + 1) / 441 of the way from the old to the new gain.
static void SndConvolver_AddRamped( float* out, const float* samples, float oldGain, float newGain )
{
	if ( oldGain == newGain )
	{
		for ( int i = 0; i < SND_CONV_BLOCK; ++i )
		{
			out[i] += samples[i] * newGain;
		}
	}
	else
	{
		const double step = ( (double)newGain - oldGain ) / SND_CONV_BLOCK;
		for ( int i = 0; i < SND_CONV_BLOCK; ++i )
		{
			const float gain = (float)( oldGain + step * ( i + 1 ) );
			out[i] += samples[i] * gain;
		}
	}
}

//puncho - TE7a2a r1: AXTE7A2A-O-1: a moved near scale's change, s_old - s_new times its products, added under the
// group's ramp and faded out by 1 - ( i + 1 ) / 441, so that with s_new in the group's own sum the partition plays
// s_old + ( s_new - s_old )( i + 1 ) / 441: a scale ramps across the block exactly as a gain does.
static void SndConvolver_AddFaded( float* out, const float* samples, float oldGain, float newGain )
{
	if ( oldGain == newGain )
	{
		for ( int i = 0; i < SND_CONV_BLOCK; ++i )
		{
			out[i] += samples[i] * newGain * ( (float)( SND_CONV_BLOCK - 1 - i ) * ( 1.0f / SND_CONV_BLOCK ) );
		}
	}
	else
	{
		const double step = ( (double)newGain - oldGain ) / SND_CONV_BLOCK;
		for ( int i = 0; i < SND_CONV_BLOCK; ++i )
		{
			const float gain = (float)( oldGain + step * ( i + 1 ) );
			out[i] += samples[i] * gain * ( (float)( SND_CONV_BLOCK - 1 - i ) * ( 1.0f / SND_CONV_BLOCK ) );
		}
	}
}

void idSoundConvolver::Process( const float* in, float inGain, float earlyGain, float lateGain, float* outLeft, float* outRight )
{
	ProcessClocked( NULL, in, 0.0f, inGain, earlyGain, lateGain, outLeft, outRight, -1, 0 );
}

/*
========================
idSoundConvolver::ProcessClocked

The 441-sample overlap and 441 new samples precede the zero padding. Circular
wrap can only contaminate the discarded prefix, even with the 960-point FFT.

R-R4-4, a long room's tail. Call rel 0 (blockPhase == roomPhase, or local phase 0)
completes an input group of eight blocks: it inverts the job the last seven calls
finished, then forward-transforms the group over the oldest slot of the ring and
opens the next job. Calls rel 1..7 multiply-add groups floor((rel-1)G/7) to
floor(rel*G/7)-1 of it. An inverted group is heard over the eight calls after the
next completion, so a tap at 7056 sounds 16 blocks after its input: no added delay.
========================
*/
void idSoundConvolver::ProcessClocked( const float* earlyIn, const float* lateIn, float earlyInGain, float lateInGain,
	float earlyGain, float lateGain, float* outLeft, float* outRight, int blockPhase, int roomPhase,
	const float* nearIn, int nearCount, const float* nearTargets, const float* nearLateIn, int nearLateCount, const float* nearLateTargets )
{
	assert( !busy );
	const bool global = blockPhase >= 0;
	assert( blockPhase >= -1 && blockPhase < 8 && ( !global || ( roomPhase >= 0 && roomPhase < 8 ) ) );
	//puncho - R4b1 (R2a round 3): the gains are the caller's contract (finite; |input gain| <= 4 from R4c; the mixer zeroes
	// a non-finite gain first). Debug asserts a loose bound that rejects NaN and keeps every product far inside the float
	// range for |input| <= 1 and stored taps <= 65536; release checks nothing, so the per-sample loops are unchanged.
	assert( lateInGain >= -65536.0f && lateInGain <= 65536.0f && earlyGain >= -65536.0f && earlyGain <= 65536.0f &&
		lateGain >= -65536.0f && lateGain <= 65536.0f && earlyInGain >= -65536.0f && earlyInGain <= 65536.0f );
	if ( setup == NULL || blockPhase < -1 || blockPhase > 7 || ( global && ( roomPhase < 0 || roomPhase > 7 ) ) )
	{
		return;
	}
	assert( !loading );
#ifndef NDEBUG
	busy = true;
#endif
	// R-R4-1: the clock must run on while the tail rings; a drained room realigns to any phase.
	const bool jump = tail > 0 && ( global != lastGlobal || ( global && ( roomPhase != lastRoomPhase || blockPhase != ( ( lastPhase + 1 ) & 7 ) ) ) );
	assert( !jump );
	if ( jump )
	{
		ClearHistory();
	}
	const int phase = global ? blockPhase : localPhase;
	const int rel = ( phase - ( global ? roomPhase : 0 ) ) & 7;
	lastGlobal = global;
	lastPhase = phase;
	lastRoomPhase = roomPhase;
	localPhase = ( localPhase + 1 ) & 7;

	// R-R4-2: each input keeps its own previous gain; the first call after a reset snaps all four controls.
	const float oldIn = gainsValid ? previousInGain : lateInGain;
	const float oldEarlyIn = gainsValid ? previousEarlyInGain : earlyInGain;
	const float oldEarly = gainsValid ? previousEarlyGain : earlyGain;
	const float oldLate = gainsValid ? previousLateGain : lateGain;
	previousInGain = lateInGain;
	previousEarlyInGain = earlyInGain;
	previousEarlyGain = earlyGain;
	previousLateGain = lateGain;
	gainsValid = true;
	// inputLive is the late input's; neither input's samples are scanned.
	const bool inputLive = lateIn != NULL && ( lateInGain != 0.0f || oldIn != 0.0f );
	const bool earlyLive = earlyIn != NULL && ( earlyInGain != 0.0f || oldEarlyIn != 0.0f );
	//puncho - TE7a2a r1: O-3 (on D5, trap 2): a near input is live on a call that passes it (its row is fresh: the caller's
	// rule) and has partitions to feed: input n feeds partitions 8n..nearEnd[n]-1, nearEnd[n] its ring's length. Its ring is
	// heard while it is live or its countdown runs; a silent ring takes no near work at all, which keeps NULL near inputs
	// on a never-live convolver today's path bit for bit (trap 10).
	const float* const nearSamples[2] = { nearIn, nearLateIn };
	const float* const nearGoals[2] = { nearTargets, nearLateTargets };
	const int nearCounts[2] = { nearCount, nearLateCount };
	const int nearEnd[2] = { SndConvolver_NearSlots( partitions, 0 ), SndConvolver_NearSlots( partitions, 1 ) };
	bool nearLive[2];
	for ( int n = 0; n < 2; ++n )
	{
		nearLive[n] = nearSamples[n] != NULL && nearGoals[n] != NULL && nearCounts[n] > 0 && nearEnd[n] > n * SND_CONV_NEAR_PARTITIONS;
	}
	if ( partitions == 0 || ( !inputLive && !earlyLive && !nearLive[0] && !nearLive[1] && tail == 0 ) )
	{
#ifndef NDEBUG
		busy = false;
#endif
		return;
	}

	memcpy( window, window + SND_CONV_BLOCK, SND_CONV_BLOCK * sizeof( float ) );
	if ( !inputLive )
	{
		memset( window + SND_CONV_BLOCK, 0, SND_CONV_BLOCK * sizeof( float ) );
	}
	else if ( oldIn == lateInGain )
	{
		for ( int i = 0; i < SND_CONV_BLOCK; ++i )
		{
			window[SND_CONV_BLOCK + i] = lateIn[i] * lateInGain;
		}
	}
	else
	{
		const double step = ( (double)lateInGain - oldIn ) / SND_CONV_BLOCK;
		for ( int i = 0; i < SND_CONV_BLOCK; ++i )
		{
			const float gain = (float)( oldIn + step * ( i + 1 ) );
			window[SND_CONV_BLOCK + i] = lateIn[i] * gain;
		}
	}
	memset( window + 2 * SND_CONV_BLOCK, 0, ( SND_CONV_FFT - 2 * SND_CONV_BLOCK ) * sizeof( float ) );
	//puncho - WP-R4c R-R4-2, R-R4-7: partitions 0..7 hear the combined window, float( E + L ) after each input's own
	// ramp. While E has fed neither half of it (this call and the last), it equals L's window bit for bit and L's
	// spectrum stands in: no second forward for a NULL or drained E. Otherwise its previous half is the last combined
	// block, or L's previous block if E has just begun, and it is transformed into the newest combined slot, live even
	// when E = -L. The ring holds min( P, 8 ) slots: only those partitions read it.
	const int earlyLength = partitions < SND_CONV_EARLY_PARTITIONS ? partitions : SND_CONV_EARLY_PARTITIONS;
	float* const earlySpectra = inputSpectra + smallSlots * SND_CONV_FFT;
	float* const earlyWindow = window + SND_CONV_FFT;
	unsigned char* const earlyFlags = live + liveBytes;
	const bool earlyOwn = earlyLive || previousEarlyLive;
	if ( earlyOwn )
	{
		memcpy( earlyWindow, previousEarlyLive ? earlyWindow + SND_CONV_BLOCK : window, SND_CONV_BLOCK * sizeof( float ) );
		if ( !earlyLive )
		{
			memcpy( earlyWindow + SND_CONV_BLOCK, window + SND_CONV_BLOCK, SND_CONV_BLOCK * sizeof( float ) );
		}
		else if ( oldEarlyIn == earlyInGain )
		{
			for ( int i = 0; i < SND_CONV_BLOCK; ++i )
			{
				earlyWindow[SND_CONV_BLOCK + i] = earlyIn[i] * earlyInGain + window[SND_CONV_BLOCK + i];
			}
		}
		else
		{
			const double step = ( (double)earlyInGain - oldEarlyIn ) / SND_CONV_BLOCK;
			for ( int i = 0; i < SND_CONV_BLOCK; ++i )
			{
				const float gain = (float)( oldEarlyIn + step * ( i + 1 ) );
				earlyWindow[SND_CONV_BLOCK + i] = earlyIn[i] * gain + window[SND_CONV_BLOCK + i];
			}
		}
		memset( earlyWindow + 2 * SND_CONV_BLOCK, 0, ( SND_CONV_FFT - 2 * SND_CONV_BLOCK ) * sizeof( float ) );
		pffft_transform( (PFFFT_Setup*)setup, earlyWindow, earlySpectra + earlyHead * SND_CONV_FFT, work, PFFFT_FORWARD );
	}
	earlyFlags[earlyHead] = (unsigned char)earlyOwn;
	previousEarlyLive = earlyLive;
	live[head] = (unsigned char)( inputLive || previousLive );
	previousLive = inputLive;
	if ( live[head] )
	{
		float* history = head < smallSlots ? inputSpectra + head * SND_CONV_FFT : largeHistory + ( head - smallSlots ) * SND_CONV_FFT;
		pffft_transform( (PFFFT_Setup*)setup, window, history, work, PFFFT_FORWARD );
	}
	//puncho start - TE7a2a r1: O-1, O-3, M-1 (on D5, D8), r2: price: each live input's targets are read first; on a silent
	// ring its scales snap to them (nothing the ring made is sounding, so nothing can click), on a ringing one they move
	// below by the rule of DR-718, the change (old - new) kept for the cross-fade; a NULL call reads no targets and holds
	// them, so the drain plays at the scales it began with. A target outside the gains' bound or not finite is 0, in
	// release too (M-1), so no scale can latch at NaN or out of reach. Then the input's window, its last block and this
	// one (zeros for a NULL call or before the input began), goes into its newest slot while either half is live: one
	// 960-point forward each.
	bool nearHeard[2];
	bool nearFadeLive[2] = { false, false };
	float nearFade[2][SND_CONV_NEAR_PARTITIONS];
	float nearTarget[2][SND_CONV_NEAR_PARTITIONS];
	bool nearMoves[2] = { false, false };	//puncho - TE7a2a r2: price: a live input on a ringing ring off its targets
	int nearSlot[2] = { 0, 0 };
	for ( int n = 0; n < 2; ++n )
	{
		nearInput_t& in = nearInputs[n];
		nearHeard[n] = nearLive[n] || in.tail > 0;
		if ( !nearHeard[n] )
		{
			continue;
		}
		const int length = nearEnd[n] - n * SND_CONV_NEAR_PARTITIONS;
		const int count = nearCounts[n] < length ? nearCounts[n] : length;
		for ( int j = 0; j < length; ++j )
		{
			nearFade[n][j] = 0.0f;
			if ( !nearLive[n] )
			{
				continue;
			}
			const float goal = j < count ? nearGoals[n][j] : 0.0f;
			assert( goal >= -65536.0f && goal <= 65536.0f );
			nearTarget[n][j] = goal >= -65536.0f && goal <= 65536.0f ? goal : 0.0f;
			if ( in.tail == 0 )
			{
				in.scales[j] = nearTarget[n][j];
			}
			nearMoves[n] = nearMoves[n] || in.scales[j] != nearTarget[n][j];
		}
		if ( in.previousLive )
		{
			memcpy( in.window, in.window + SND_CONV_BLOCK, SND_CONV_BLOCK * sizeof( float ) );
		}
		else
		{
			memset( in.window, 0, SND_CONV_BLOCK * sizeof( float ) );
		}
		if ( nearLive[n] )
		{
			memcpy( in.window + SND_CONV_BLOCK, nearSamples[n], SND_CONV_BLOCK * sizeof( float ) );
		}
		else
		{
			memset( in.window + SND_CONV_BLOCK, 0, SND_CONV_BLOCK * sizeof( float ) );
		}
		memset( in.window + 2 * SND_CONV_BLOCK, 0, ( SND_CONV_FFT - 2 * SND_CONV_BLOCK ) * sizeof( float ) );
		in.flags[in.head] = (unsigned char)( nearLive[n] || in.previousLive );
		if ( in.flags[in.head] )
		{
			pffft_transform( (PFFFT_Setup*)setup, in.window, in.spectra + in.head * SND_CONV_FFT, work, PFFFT_FORWARD );
		}
		in.previousLive = nearLive[n];
		// Partition 8n reads the slot 8n blocks back.
		nearSlot[n] = in.head - n * SND_CONV_NEAR_PARTITIONS;
		if ( nearSlot[n] < 0 )
		{
			nearSlot[n] += nearEnd[n];
		}
	}
	//puncho - TE7a2a r2: price (DR-718): one input moves a block, the other's turn next when both have moves, and at most
	// SND_CONV_NEAR_MOVES of its scales, the largest remaining distance first (a strict compare keeps the lower partition on a
	// tie), each by at most SND_CONV_NEAR_STEP; the change of each goes to the cross-fade. Every other scale holds: a block's
	// fade work is at most four partitions' products and one input's two inverses. A snapped input has nothing to move.
	const int nearMover = nearMoves[0] && nearMoves[1] ? nearTurn : ( nearMoves[0] ? 0 : ( nearMoves[1] ? 1 : -1 ) );
	if ( nearMover >= 0 )
	{
		nearTurn = 1 - nearMover;
		nearInput_t& in = nearInputs[nearMover];
		const int length = nearEnd[nearMover] - nearMover * SND_CONV_NEAR_PARTITIONS;
		unsigned int chosen = 0;
		for ( int pick = 0; pick < SND_CONV_NEAR_MOVES; ++pick )
		{
			//puncho - TE7a2a r3: AXTE7A2A-P-R1-1: a candidate is a scale off its target, whatever its distance: under the audio
			// thread's FTZ|DAZ two normal floats a subnormal apart compare unequal but their difference flushes to 0, and such a
			// scale must still be picked (it then snaps) or it never arrives and keeps stealing the other input's turns.
			int best = -1;
			float bestDistance = -1.0f;
			for ( int j = 0; j < length; ++j )
			{
				const float distance = fabsf( nearTarget[nearMover][j] - in.scales[j] );
				if ( ( chosen & ( 1u << j ) ) == 0 && in.scales[j] != nearTarget[nearMover][j] && distance > bestDistance )
				{
					best = j;
					bestDistance = distance;
				}
			}
			if ( best < 0 )
			{
				break;
			}
			chosen |= 1u << best;
			const float old = in.scales[best];
			const float move = nearTarget[nearMover][best] - old;
			in.scales[best] = move >= -SND_CONV_NEAR_STEP && move <= SND_CONV_NEAR_STEP ? nearTarget[nearMover][best] :
				old + ( move > 0.0f ? SND_CONV_NEAR_STEP : -SND_CONV_NEAR_STEP );
			nearFade[nearMover][best] = old - in.scales[best];
		}
	}
	// The head loop reaches the near products only below nearLimit: 0 while both rings are silent.
	const int nearLimit = nearHeard[1] ? nearEnd[1] : ( nearHeard[0] ? nearEnd[0] : 0 );
	//puncho end

	// R-R4-3: the uniform algorithm runs all P partitions of a short room and the 16-partition head of a long one.
	const int headPartitions = groups > 0 ? SND_CONV_HEAD_PARTITIONS : partitions;
	bool groupLive[2] = { false, false };
	int slot = head;
	int earlySlot = earlyHead;
	for ( int k = 0; k < headPartitions; ++k )
	{
		// k < 8 reads the combined slot of the same block when it holds its own spectrum, else L's slot.
		const bool own = k < SND_CONV_EARLY_PARTITIONS && earlyFlags[earlySlot] != 0;
		if ( own || live[slot] )
		{
			const int group = k < SND_CONV_EARLY_PARTITIONS ? 0 : 1;
			float* sum = accumulators + 2 * group * SND_CONV_FFT;
			if ( !groupLive[group] )
			{
				memset( sum, 0, 2 * SND_CONV_FFT * sizeof( float ) );
				groupLive[group] = true;
			}
			const float* input = slot < smallSlots ? inputSpectra + slot * SND_CONV_FFT : largeHistory + ( slot - smallSlots ) * SND_CONV_FFT;
			if ( own )
			{
				input = earlySpectra + earlySlot * SND_CONV_FFT;
			}
			const float* ir = k < smallSlots ? irSpectra + 2 * k * SND_CONV_FFT : largeIr + 2 * ( k - smallSlots ) * SND_CONV_FFT;
			// PFFFT's API is mono: both calls read input. Adjacency permits cache reuse,
			// but does not meet R-C1-6's literal single-read claim (reported obstacle).
			pffft_zconvolve_accumulate( (PFFFT_Setup*)setup, input, ir, sum, 1.0f );
			pffft_zconvolve_accumulate( (PFFFT_Setup*)setup, input, ir + SND_CONV_FFT, sum + SND_CONV_FFT, 1.0f );
		}
		if ( --slot < 0 )
		{
			slot = ringLength - 1;
		}
		if ( --earlySlot < 0 )
		{
			earlySlot = earlyLength - 1;
		}
		//puncho - TE7a2a r1: O-1, O-3 (on D5): partition k's near product from input k / 8 at its own scale, after its own and
		// into the same accumulator, so it leaves through that group's inverse at that group's gain; on a block where the
		// scale moved, the change's product too, into the input's fade accumulators (O-1). A scale or change of exactly 0
		// adds nothing and is skipped. k < 16 <= smallSlots, so H_k is always a small spectrum, in a long arena too.
		if ( k < nearLimit )
		{
			const int n = k < SND_CONV_NEAR_PARTITIONS ? 0 : 1;	// the input, and the group
			if ( nearHeard[n] )
			{
				nearInput_t& in = nearInputs[n];
				const float scale = in.scales[k - n * SND_CONV_NEAR_PARTITIONS];
				const float change = nearFade[n][k - n * SND_CONV_NEAR_PARTITIONS];
				if ( in.flags[nearSlot[n]] != 0 && ( scale != 0.0f || change != 0.0f ) )
				{
					const float* nearSpectrum = in.spectra + nearSlot[n] * SND_CONV_FFT;
					const float* ir = irSpectra + 2 * k * SND_CONV_FFT;
					if ( scale != 0.0f )
					{
						float* sum = accumulators + 2 * n * SND_CONV_FFT;
						if ( !groupLive[n] )
						{
							memset( sum, 0, 2 * SND_CONV_FFT * sizeof( float ) );
							groupLive[n] = true;
						}
						pffft_zconvolve_accumulate( (PFFFT_Setup*)setup, nearSpectrum, ir, sum, scale );
						pffft_zconvolve_accumulate( (PFFFT_Setup*)setup, nearSpectrum, ir + SND_CONV_FFT, sum + SND_CONV_FFT, scale );
					}
					if ( change != 0.0f )
					{
						if ( !nearFadeLive[n] )
						{
							memset( in.fade, 0, 2 * SND_CONV_FFT * sizeof( float ) );
							nearFadeLive[n] = true;
						}
						pffft_zconvolve_accumulate( (PFFFT_Setup*)setup, nearSpectrum, ir, in.fade, change );
						pffft_zconvolve_accumulate( (PFFFT_Setup*)setup, nearSpectrum, ir + SND_CONV_FFT, in.fade + SND_CONV_FFT, change );
					}
				}
				if ( --nearSlot[n] < 0 )
				{
					nearSlot[n] = nearEnd[n] - 1;
				}
			}
		}
	}
	for ( int group = 0; group < 2; ++group )
	{
		if ( !groupLive[group] )
		{
			continue;
		}
		const float oldGain = group == 0 ? oldEarly : oldLate;
		const float newGain = group == 0 ? earlyGain : lateGain;
		for ( int channel = 0; channel < 2; ++channel )
		{
			pffft_transform( (PFFFT_Setup*)setup, accumulators + ( 2 * group + channel ) * SND_CONV_FFT, timeBuffer, work, PFFFT_BACKWARD );
			SndConvolver_AddRamped( channel == 0 ? outLeft : outRight, timeBuffer + SND_CONV_BLOCK, oldGain, newGain );
		}
	}
	//puncho - TE7a2a r1: O-1: each input whose scales moved adds its change's products, faded out across the block under
	// its group's ramp (input 0 is group 0's, input 1 group 1's): two more inverses an input, only on such a block
	for ( int n = 0; n < 2; ++n )
	{
		if ( !nearFadeLive[n] )
		{
			continue;
		}
		for ( int channel = 0; channel < 2; ++channel )
		{
			pffft_transform( (PFFFT_Setup*)setup, nearInputs[n].fade + channel * SND_CONV_FFT, timeBuffer, work, PFFFT_BACKWARD );
			SndConvolver_AddFaded( channel == 0 ? outLeft : outRight, timeBuffer + SND_CONV_BLOCK, n == 0 ? oldEarly : oldLate,
				n == 0 ? earlyGain : lateGain );
		}
	}
	if ( ++head == ringLength )
	{
		head = 0;
	}
	if ( ++earlyHead == earlyLength )
	{
		earlyHead = 0;
	}
	for ( int n = 0; n < 2; ++n )	//puncho - TE7a2a r1: O-3: a near ring advances only while heard
	{
		if ( nearHeard[n] && ++nearInputs[n].head == nearEnd[n] )
		{
			nearInputs[n].head = 0;
		}
	}

	if ( groups > 0 )
	{
		// R-R4-4: this call's block of the group being collected; rel 0 is the eighth and last.
		const int block = ( rel + 7 ) & 7;
		unsigned char* groupHistoryLive = live + SND_CONV_HEAD_PARTITIONS;
		if ( readyLive )
		{
			SndConvolver_AddRamped( outLeft, ready + block * SND_CONV_BLOCK, oldLate, lateGain );
			SndConvolver_AddRamped( outRight, ready + SND_CONV_GROUP + block * SND_CONV_BLOCK, oldLate, lateGain );
		}
		memcpy( largeWindow + SND_CONV_GROUP + block * SND_CONV_BLOCK, window + SND_CONV_BLOCK, SND_CONV_BLOCK * sizeof( float ) );
		collectLive = collectLive || inputLive;
		if ( rel == 0 )
		{
			// The old ready group's last slice is out: first invert the finished job, keeping L..2L-1...
			readyLive = jobLive;
			if ( jobLive )
			{
				for ( int channel = 0; channel < 2; ++channel )
				{
					pffft_transform( (PFFFT_Setup*)largeSetup, sums + channel * SND_CONV_LARGE_FFT, largeTime, largeWork, PFFFT_BACKWARD );
					memcpy( ready + channel * SND_CONV_GROUP, largeTime + SND_CONV_GROUP, SND_CONV_GROUP * sizeof( float ) );
				}
			}
			jobLive = false;
			// ...then transform the completed group over the oldest slot, which no later job needs.
			newestGroup = newestGroup + 1 == groups ? 0 : newestGroup + 1;
			groupHistoryLive[newestGroup] = (unsigned char)( collectLive || previousCollectLive );
			if ( groupHistoryLive[newestGroup] )
			{
				pffft_transform( (PFFFT_Setup*)largeSetup, largeWindow, largeHistory + newestGroup * SND_CONV_LARGE_FFT, largeWork, PFFFT_FORWARD );
			}
			memcpy( largeWindow, largeWindow + SND_CONV_GROUP, SND_CONV_GROUP * sizeof( float ) );
			previousCollectLive = collectLive;
			collectLive = false;
		}
		else
		{
			// Dead groups are skipped, never rescheduled: their products are zero.
			const int first = ( ( rel - 1 ) * groups ) / 7;
			const int last = ( rel * groups ) / 7;
			int groupSlot = newestGroup - first;
			if ( groupSlot < 0 )
			{
				groupSlot += groups;
			}
			for ( int j = first; j < last; ++j )
			{
				if ( groupHistoryLive[groupSlot] )
				{
					if ( !jobLive )
					{
						//puncho - DR-476 (AXD-1, AXQ-2): the job's two sums are zeroed on its first call with a live
						// product: rel 1 under a steady feed (by floor((rel-1)G/7) the slice with the fewest products);
						// in a drain, whose newest groups are dead, the first later slice that reaches a live group.
						// Not at rel 0, where the job opens: that call already holds the forward and the two inverses
						// that R-R4-5's reservation prices. No live product, no clear and no inverse. R4b1 prices a
						// phase as its products plus this clear of 61,440 B.
						memset( sums, 0, 2 * SND_CONV_LARGE_FFT * sizeof( float ) );
						jobLive = true;
					}
					const float* input = largeHistory + groupSlot * SND_CONV_LARGE_FFT;
					const float* ir = largeIr + 2 * j * SND_CONV_LARGE_FFT;
					pffft_zconvolve_accumulate( (PFFFT_Setup*)largeSetup, input, ir, sums, 1.0f );
					pffft_zconvolve_accumulate( (PFFFT_Setup*)largeSetup, input, ir + SND_CONV_LARGE_FFT, sums + SND_CONV_LARGE_FFT, 1.0f );
				}
				if ( --groupSlot < 0 )
				{
					groupSlot = groups - 1;
				}
			}
		}
	}
	// R-R4-7 (R4c): E's countdown is min( P, 8 ), L's is P; both saturate at zero and TailBlocksLeft is the larger.
	//puncho - TE7a2a r1: M-2, P-3: the larger of four now: L's, E's and the two near rings' (below)
	const bool lateRang = lateTail > 0;
	lateTail = inputLive ? partitions : ( lateTail > 0 ? lateTail - 1 : 0 );
	earlyTail = earlyLive ? earlyLength : ( earlyTail > 0 ? earlyTail - 1 : 0 );
	tail = lateTail > earlyTail ? lateTail : earlyTail;
	//puncho - TE7a2a r1: O-3 (on trap 8): each near countdown is its ring's length after a live call (8, or min( P, 16 ) for
	// partitions 8..15), so the reverb its samples started finishes after it goes NULL: its last window is heard by its
	// last partition on the call that reaches 0. Both are part of tail.
	bool nearRang[2];
	for ( int n = 0; n < 2; ++n )
	{
		nearInput_t& in = nearInputs[n];
		nearRang[n] = in.tail > 0;
		in.tail = nearLive[n] ? nearEnd[n] : ( in.tail > 0 ? in.tail - 1 : 0 );
		tail = in.tail > tail ? in.tail : tail;
	}
	if ( tail == 0 )
	{
		// No old slot, partial job or ready group may reappear after the idle return stops the clock's work.
		ClearWindows();
	}
	else if ( lateRang && lateTail == 0 )
	{
		// L has drained while E still rings: L's slots, job and ready group end as a drain ends them, so the padding
		// past 441P never sounds. The clock and the combined ring run on.
		memset( live, 0, liveBytes );
		previousLive = false;
		jobLive = readyLive = collectLive = previousCollectLive = false;
	}
	for ( int n = 0; n < 2; ++n )
	{
		nearInput_t& in = nearInputs[n];
		if ( tail != 0 && nearRang[n] && in.tail == 0 )
		{
			//puncho - TE7a2a r1: O-3 (on trap 8): a near ring has drained while the room still rings. Its slots end as a drain ends
			// them (the call that reached 0 played its last window, whose flag would still stand), so a later input starts
			// on a silent ring and snaps its scales instead of reading an old spectrum.
			memset( in.flags, 0, nearEnd[n] );
			in.head = 0;
			in.previousLive = false;
		}
	}
	//puncho - TE7a2a r3: AXTE7A2A-P-R1-2: both near rings silent now while L still rings: the turn resets as ClearWindows
	// resets it when the whole room drains, so the near output never depends on whether L was live
	if ( ( nearRang[0] || nearRang[1] ) && nearInputs[0].tail == 0 && nearInputs[1].tail == 0 )
	{
		nearTurn = 0;
	}
#ifndef NDEBUG
	busy = false;
#endif
}

// Self-test helpers have no state outside the invocation. The reference consumes
// the exact float values supplied to Process/LoadPartition, promoted to double.
struct convolverError_t
{
	double	peakRelative;
	double	rmsRelative;
	int		failed;
};

static float ConvolverTestNoise( uint32_t& seed )
{
	seed = seed * 1664525u + 1013904223u;
	return (float)( seed >> 8 ) * ( 1.0f / 8388608.0f ) - 1.0f;
}

static void ConvolverTestIR( float* left, float* right, int count, int kind )
{
	uint32_t seed = 0x613f27a5u;
	const int length = count * SND_CONV_BLOCK;
	memset( left, 0, length * sizeof( float ) );
	memset( right, 0, length * sizeof( float ) );
	if ( kind < 2 )
	{
		const int tap = kind == 0 ? 0 : 5000;
		left[tap] = 1.0f;
		right[tap] = -0.5f;
		return;
	}
	for ( int i = 0; i < length; ++i )
	{
		if ( kind == 2 )
		{
			left[i] = ConvolverTestNoise( seed );
			right[i] = ConvolverTestNoise( seed );
		}
		else
		{
			left[i] = (float)exp( -6.907755278982137 * i / SND_CONV_RATE );
			right[i] = (float)( -0.75 * exp( -9.210340371976184 * i / SND_CONV_RATE ) );
		}
	}
}

static void ConvolverTestLoad( idSoundConvolver& convolver, const float* left, const float* right, int count )
{
	convolver.BeginIR();
	// Reverse order also checks that loading does not advance an implicit cursor.
	for ( int k = count - 1; k >= 0; --k )
	{
		convolver.LoadPartition( k, left + k * SND_CONV_BLOCK, right + k * SND_CONV_BLOCK );
	}
	convolver.EndIR( count );
}

static void ConvolverTestRender( idSoundConvolver& convolver, const float* input, int inputBlocks, int outputBlocks,
	float early, float late, float* left, float* right )
{
	convolver.Flush();
	memset( left, 0, outputBlocks * SND_CONV_BLOCK * sizeof( float ) );
	memset( right, 0, outputBlocks * SND_CONV_BLOCK * sizeof( float ) );
	for ( int block = 0; block < outputBlocks; ++block )
	{
		convolver.Process( block < inputBlocks ? input + block * SND_CONV_BLOCK : NULL, 1.0f, early, late,
			left + block * SND_CONV_BLOCK, right + block * SND_CONV_BLOCK );
	}
}

static void ConvolverTestReference( const float* input, int inputLength, const float* irLeft, const float* irRight,
	int firstTap, int lastTap, double* left, double* right, int outputLength )
{
	memset( left, 0, outputLength * sizeof( double ) );
	memset( right, 0, outputLength * sizeof( double ) );
	for ( int i = 0; i < inputLength; ++i )
	{
		const double sample = input[i];
		if ( sample == 0.0 )
		{
			continue;
		}
		for ( int tap = firstTap; tap < lastTap; ++tap )
		{
			left[i + tap] += sample * irLeft[tap];
			right[i + tap] += sample * irRight[tap];
		}
	}
}

static void ConvolverTestError( const float* actual, const double* reference, int length, convolverError_t& worst )
{
	double peak = 0.0;
	double maxError = 0.0;
	double referenceSquares = 0.0;
	double errorSquares = 0.0;
	for ( int i = 0; i < length; ++i )
	{
		const double error = fabs( actual[i] - reference[i] );
		const double amplitude = fabs( reference[i] );
		if ( !( error <= DBL_MAX ) )
		{
			++worst.failed;
			worst.peakRelative = worst.rmsRelative = DBL_MAX;
			return;
		}
		if ( amplitude > peak )
		{
			peak = amplitude;
		}
		if ( error > maxError )
		{
			maxError = error;
		}
		referenceSquares += reference[i] * reference[i];
		errorSquares += error * error;
	}
	const double peakRelative = peak > 0.0 ? maxError / peak : ( maxError == 0.0 ? 0.0 : DBL_MAX );
	const double rmsRelative = referenceSquares > 0.0 ? sqrt( errorSquares / referenceSquares ) : ( errorSquares == 0.0 ? 0.0 : DBL_MAX );
	if ( peakRelative > worst.peakRelative )
	{
		worst.peakRelative = peakRelative;
	}
	if ( rmsRelative > worst.rmsRelative )
	{
		worst.rmsRelative = rmsRelative;
	}
	worst.failed += peakRelative > 2e-5 || rmsRelative > 1e-5;
}

//puncho - TE7a2a r1: AXTE7A2A-O-5, r2: price, r4: AXTE7B-O-2: A-C1-7's targets: input 0's and input 1's, held, or
// moved at block 2 by 0.62 to 0.9, so that each scale takes two moves of up to 0.55 and the inputs' moves alternate
static float ConvolverTestNearTarget( int mode, int input, int block, int j )
{
	const float held = input == 0 ? -0.3f - 0.05f * j : -0.6f + 0.04f * j;
	if ( mode == 0 || block < 2 )
	{
		return held;
	}
	return held + ( input == 0 ? 0.9f : -0.8f ) - ( input == 0 ? 0.04f : 0.02f ) * j;
}

static int ConvolverTestNonzeroBits( const float* samples, int length )
{
	int count = 0;
	for ( int i = 0; i < length; ++i )
	{
		uint32_t bits;
		memcpy( &bits, samples + i, sizeof( bits ) );
		count += bits != 0;
	}
	return count;
}

static double ConvolverTestRampError( const float* left, const float* right, double from, double to )
{
	double peak = 0.0;
	double maxError = 0.0;
	for ( int i = 0; i < SND_CONV_BLOCK; ++i )
	{
		const double expected = from + ( to - from ) * ( i + 1 ) / SND_CONV_BLOCK;
		const double leftError = fabs( left[i] - expected );
		const double rightError = fabs( right[i] - expected );
		if ( !( leftError <= DBL_MAX && rightError <= DBL_MAX ) )
		{
			return DBL_MAX;
		}
		if ( fabs( expected ) > peak )
		{
			peak = fabs( expected );
		}
		if ( leftError > maxError )
		{
			maxError = leftError;
		}
		if ( rightError > maxError )
		{
			maxError = rightError;
		}
	}
	return peak > 0.0 ? maxError / peak : ( maxError == 0.0 ? 0.0 : DBL_MAX );
}

/*
========================
SndConvolver_SelfTest

A-C1-1: inputs are 4 blocks (40 ms), retaining every input kind, IR kind,
partition boundary and the complete tail.
========================
*/
int SndConvolver_SelfTest( void ( *print )( const char* line ), void* ( *alloc16 )( size_t ), void ( *free16 )( void* ) )
{
	if ( print == NULL || alloc16 == NULL || free16 == NULL )
	{
		return 6;
	}
	const int inputBlocks = 4;
	const int inputLength = inputBlocks * SND_CONV_BLOCK;
	const int maxTaps = SND_CONV_MAX_PARTITIONS * SND_CONV_BLOCK;
	const int maxFrames = ( inputBlocks + SND_CONV_MAX_PARTITIONS + 2 ) * SND_CONV_BLOCK;
	const size_t floatCount = inputLength + 2 * maxTaps + 6 * maxFrames;
	float* data = (float*)alloc16( floatCount * sizeof( float ) );
	double* reference = (double*)alloc16( 2 * maxFrames * sizeof( double ) );
	void* memoryA = alloc16( idSoundConvolver::MemoryBytes( SND_CONV_MAX_PARTITIONS ) );
	void* memoryB = alloc16( idSoundConvolver::MemoryBytes( SND_CONV_MAX_PARTITIONS ) );
	idSoundConvolver a, b;
	if ( data == NULL || reference == NULL || memoryA == NULL || memoryB == NULL ||
		!a.Init( memoryA, SND_CONV_MAX_PARTITIONS ) || !b.Init( memoryB, SND_CONV_MAX_PARTITIONS ) )
	{
		a.Shutdown();
		b.Shutdown();
		if ( memoryA != NULL )
		{
			free16( memoryA );
		}
		if ( memoryB != NULL )
		{
			free16( memoryB );
		}
		if ( data != NULL )
		{
			free16( data );
		}
		if ( reference != NULL )
		{
			free16( reference );
		}
		print( "A-C1-1..6 FAIL self-test allocation/Init failed" );
		return 6;
	}
	float* input = data;
	float* irLeft = input + inputLength;
	float* irRight = irLeft + maxTaps;
	float* outputs[6];
	for ( int i = 0; i < 6; ++i )
	{
		outputs[i] = irRight + maxTaps + i * maxFrames;
	}
	double* refLeft = reference;
	double* refRight = reference + maxFrames;
	char line[512];
	int failures = 0;
	int repeatedDifferences = 0;
	int cases = 0;
	const int lengths[] = { 1, 7, 8, 9, 50, 100 };
	convolverError_t convolution = {};
	for ( int signal = 0; signal < 3; ++signal )
	{
		uint32_t seed = 0xc3a59b17u;
		for ( int i = 0; i < inputLength; ++i )
		{
			if ( signal == 0 )
			{
				input[i] = i == 220 ? 1.0f : 0.0f;
			}
			else if ( signal == 1 )
			{
				input[i] = ConvolverTestNoise( seed );
			}
			else
			{
				const double sweepRate = log( 1000.0 ) / ( (double)inputLength / SND_CONV_RATE );
				input[i] = (float)sin( 6.283185307179586 * 20.0 * ( exp( sweepRate * i / SND_CONV_RATE ) - 1.0 ) / sweepRate );
			}
		}
		for ( int irCase = 0; irCase < 14; ++irCase )
		{
			const int count = irCase == 0 ? 1 : ( irCase == 1 ? 12 : lengths[( irCase - 2 ) % 6] );
			const int kind = irCase < 2 ? irCase : ( irCase < 8 ? 2 : 3 );
			const int blocks = inputBlocks + count + 2;
			const int frames = blocks * SND_CONV_BLOCK;
			ConvolverTestIR( irLeft, irRight, count, kind );
			ConvolverTestLoad( a, irLeft, irRight, count );
			ConvolverTestReference( input, inputLength, irLeft, irRight, 0, count * SND_CONV_BLOCK, refLeft, refRight, frames );
			ConvolverTestRender( a, input, inputBlocks, blocks, 1.0f, 1.0f, outputs[0], outputs[1] );
			ConvolverTestError( outputs[0], refLeft, frames, convolution );
			ConvolverTestError( outputs[1], refRight, frames, convolution );
			ConvolverTestRender( a, input, inputBlocks, blocks, 1.0f, 1.0f, outputs[2], outputs[3] );
			repeatedDifferences += memcmp( outputs[0], outputs[2], frames * sizeof( float ) ) != 0;
			repeatedDifferences += memcmp( outputs[1], outputs[3], frames * sizeof( float ) ) != 0;
			++cases;
		}
	}
	snprintf( line, sizeof( line ), "A-C1-1 %s cases=%d input_frames=%d max_error/peak=%.17g error_rms/ref_rms_db=%.17g failed_channels=%d",
		convolution.failed == 0 ? "PASS" : "FAIL", cases, inputLength, convolution.peakRelative,
		20.0 * log10( convolution.rmsRelative ), convolution.failed );
	print( line );
	failures += convolution.failed != 0;

	const int offsets[] = { 0, 1, 220, 440 };
	double delayError = 0.0;
	ConvolverTestIR( irLeft, irRight, 1, 0 );
	ConvolverTestLoad( a, irLeft, irRight, 1 );
	for ( int test = 0; test < 4; ++test )
	{
		a.Flush();
		memset( input, 0, SND_CONV_BLOCK * sizeof( float ) );
		input[offsets[test]] = 1.0f;
		for ( int i = 0; i < SND_CONV_BLOCK; ++i )
		{
			outputs[0][i] = 0.25f;
			outputs[1][i] = -0.125f;
		}
		a.Process( input, 1.0f, 1.0f, 1.0f, outputs[0], outputs[1] );
		for ( int i = 0; i < SND_CONV_BLOCK; ++i )
		{
			const double e0 = fabs( outputs[0][i] - ( 0.25 + ( i == offsets[test] ? 1.0 : 0.0 ) ) );
			const double e1 = fabs( outputs[1][i] - ( -0.125 - ( i == offsets[test] ? 0.5 : 0.0 ) ) );
			if ( e0 > delayError )
			{
				delayError = e0;
			}
			if ( e1 > delayError )
			{
				delayError = e1;
			}
		}
	}
	snprintf( line, sizeof( line ), "A-C1-2 %s j=0,1,220,440 delay_samples=0 additive_max_error/peak=%.17g", delayError <= 2e-5 ? "PASS" : "FAIL", delayError );
	print( line );
	failures += delayError > 2e-5;

	int countErrors = 0;
	int lastTailNonzero = 0;
	int afterTailBits = 0;
	int flushBits = 0;
	const int tailLengths[] = { 1, 8, 9, 100 };
	for ( int test = 0; test < 4; ++test )
	{
		const int count = tailLengths[test];
		memset( irLeft, 0, count * SND_CONV_BLOCK * sizeof( float ) );
		memset( irRight, 0, count * SND_CONV_BLOCK * sizeof( float ) );
		irLeft[count * SND_CONV_BLOCK - 1] = 1.0f;
		irRight[count * SND_CONV_BLOCK - 1] = -0.5f;
		ConvolverTestLoad( a, irLeft, irRight, count );
		for ( int mode = 0; mode < 2; ++mode )
		{
			a.Flush();
			for ( int i = 0; i < SND_CONV_BLOCK; ++i )
			{
				input[i] = 1.0f;
			}
			memset( outputs[0], 0, SND_CONV_BLOCK * sizeof( float ) );
			memset( outputs[1], 0, SND_CONV_BLOCK * sizeof( float ) );
			a.Process( input, 1.0f, 1.0f, 1.0f, outputs[0], outputs[1] );
			countErrors += a.TailBlocksLeft() != count;
			if ( mode == 1 )
			{
				// The transition to zero is still a non-silent ramp block (R-C1-13).
				a.Process( input, 0.0f, 1.0f, 1.0f, outputs[0], outputs[1] );
				countErrors += a.TailBlocksLeft() != count;
			}
			for ( int block = 1; block <= count + 2; ++block )
			{
				memset( outputs[0], 0, SND_CONV_BLOCK * sizeof( float ) );
				memset( outputs[1], 0, SND_CONV_BLOCK * sizeof( float ) );
				a.Process( mode == 0 ? NULL : input, mode == 0 ? 1.0f : 0.0f, 1.0f, 1.0f, outputs[0], outputs[1] );
				countErrors += a.TailBlocksLeft() != ( block < count ? count - block : 0 );
				if ( block == count )
				{
					// A-C1-3: this call emits the final valid tail before the count is zero.
					lastTailNonzero += ConvolverTestNonzeroBits( outputs[0], SND_CONV_BLOCK );
					lastTailNonzero += ConvolverTestNonzeroBits( outputs[1], SND_CONV_BLOCK );
				}
				else if ( block > count )
				{
					afterTailBits += ConvolverTestNonzeroBits( outputs[0], SND_CONV_BLOCK );
					afterTailBits += ConvolverTestNonzeroBits( outputs[1], SND_CONV_BLOCK );
				}
			}
			a.Process( input, 1.0f, 1.0f, 1.0f, outputs[0], outputs[1] );
			a.Flush();
			memset( outputs[0], 0, SND_CONV_BLOCK * sizeof( float ) );
			memset( outputs[1], 0, SND_CONV_BLOCK * sizeof( float ) );
			a.Process( NULL, 1.0f, 1.0f, 1.0f, outputs[0], outputs[1] );
			flushBits += ConvolverTestNonzeroBits( outputs[0], SND_CONV_BLOCK );
			flushBits += ConvolverTestNonzeroBits( outputs[1], SND_CONV_BLOCK );
			countErrors += a.TailBlocksLeft() != 0;
		}
	}
	const bool tailFailed = countErrors != 0 || afterTailBits != 0 || flushBits != 0;
	snprintf( line, sizeof( line ), "A-C1-3 %s count_errors=%d last_valid_tail_nonzero_samples=%d after_final_tail=%d after_flush=%d",
		tailFailed ? "FAIL" : "PASS", countErrors, lastTailNonzero, afterTailBits, flushBits );
	print( line );
	failures += tailFailed;

	convolverError_t splitError = {};
	double splitRelative = 0.0;
	uint32_t seed = 0xf6913a27u;
	for ( int i = 0; i < inputLength; ++i )
	{
		input[i] = ConvolverTestNoise( seed );
	}
	for ( int test = 0; test < 6; ++test )
	{
		const int count = lengths[test];
		const int taps = count * SND_CONV_BLOCK;
		const int split = count < SND_CONV_EARLY_PARTITIONS ? taps : SND_CONV_EARLY_PARTITIONS * SND_CONV_BLOCK;
		const int blocks = inputBlocks + count + 2;
		const int frames = blocks * SND_CONV_BLOCK;
		ConvolverTestIR( irLeft, irRight, count, 2 );
		ConvolverTestLoad( a, irLeft, irRight, count );
		for ( int path = 0; path < 3; ++path )
		{
			ConvolverTestRender( a, input, inputBlocks, blocks, path == 2 ? 0.0f : 1.0f, path == 1 ? 0.0f : 1.0f, outputs[2 * path], outputs[2 * path + 1] );
			ConvolverTestReference( input, inputLength, irLeft, irRight, path == 2 ? split : 0, path == 1 ? split : taps, refLeft, refRight, frames );
			ConvolverTestError( outputs[2 * path], refLeft, frames, splitError );
			ConvolverTestError( outputs[2 * path + 1], refRight, frames, splitError );
		}
		for ( int channel = 0; channel < 2; ++channel )
		{
			double peak = 0.0;
			double error = 0.0;
			for ( int i = 0; i < frames; ++i )
			{
				const double amplitude = fabs( outputs[channel][i] );
				const double difference = fabs( (double)outputs[channel][i] - ( outputs[2 + channel][i] + outputs[4 + channel][i] ) );
				if ( amplitude > peak )
				{
					peak = amplitude;
				}
				if ( difference > error )
				{
					error = difference;
				}
			}
			if ( error / peak > splitRelative )
			{
				splitRelative = error / peak;
			}
		}
	}
	const bool splitFailed = splitError.failed != 0 || splitRelative > 1e-6;
	snprintf( line, sizeof( line ), "A-C1-4 %s max_error/peak=%.17g error_rms/ref_rms_db=%.17g split_sum_error/peak=%.17g failed_channels=%d",
		splitFailed ? "FAIL" : "PASS", splitError.peakRelative, 20.0 * log10( splitError.rmsRelative ), splitRelative, splitError.failed );
	print( line );
	failures += splitFailed;

	double rampError[3] = {};
	double flushError = 0.0;
	for ( int control = 0; control < 3; ++control )
	{
		const int count = control == 2 ? 9 : 1;
		memset( irLeft, 0, count * SND_CONV_BLOCK * sizeof( float ) );
		memset( irRight, 0, count * SND_CONV_BLOCK * sizeof( float ) );
		irLeft[( count - 1 ) * SND_CONV_BLOCK] = irRight[( count - 1 ) * SND_CONV_BLOCK] = 1.0f;
		ConvolverTestLoad( a, irLeft, irRight, count );
		for ( int i = 0; i < SND_CONV_BLOCK; ++i )
		{
			input[i] = 1.0f;
		}
		float gains[3] = { 1.0f, 1.0f, 1.0f };
		gains[control] = 0.0f;
		for ( int block = 0; block < 10; ++block )
		{
			memset( outputs[0], 0, SND_CONV_BLOCK * sizeof( float ) );
			memset( outputs[1], 0, SND_CONV_BLOCK * sizeof( float ) );
			a.Process( input, gains[0], gains[1], gains[2], outputs[0], outputs[1] );
		}
		for ( int step = 0; step < 2; ++step )
		{
			const double old = gains[control];
			gains[control] = step == 0 ? 1.0f : 0.25f;
			memset( outputs[0], 0, SND_CONV_BLOCK * sizeof( float ) );
			memset( outputs[1], 0, SND_CONV_BLOCK * sizeof( float ) );
			a.Process( input, gains[0], gains[1], gains[2], outputs[0], outputs[1] );
			const double error = ConvolverTestRampError( outputs[0], outputs[1], old, gains[control] );
			if ( error > rampError[control] )
			{
				rampError[control] = error;
			}
		}
		a.Flush();
		for ( int block = 0; block < count; ++block )
		{
			memset( outputs[0], 0, SND_CONV_BLOCK * sizeof( float ) );
			memset( outputs[1], 0, SND_CONV_BLOCK * sizeof( float ) );
			a.Process( input, gains[0], gains[1], gains[2], outputs[0], outputs[1] );
		}
		const double error = ConvolverTestRampError( outputs[0], outputs[1], 0.25, 0.25 );
		if ( error > flushError )
		{
			flushError = error;
		}
	}
	const bool rampFailed = rampError[0] > 2e-5 || rampError[1] > 2e-5 || rampError[2] > 2e-5 || flushError > 2e-5;
	snprintf( line, sizeof( line ), "A-C1-5 %s max_error/peak_input=%.17g early=%.17g late=%.17g after_flush=%.17g bound=2e-5",
		rampFailed ? "FAIL" : "PASS", rampError[0], rampError[1], rampError[2], flushError );
	print( line );
	failures += rampFailed;

	// Fill the old IR and its history before replacing it with a sparse, dirty IR.
	ConvolverTestIR( irLeft, irRight, 100, 2 );
	ConvolverTestLoad( a, irLeft, irRight, 100 );
	a.Process( input, 1.0f, 1.0f, 1.0f, outputs[0], outputs[1] );
	a.BeginIR();
	b.Shutdown();
	const bool freshOK = b.Init( memoryB, 9 );
	b.BeginIR();
	ConvolverTestIR( irLeft, irRight, 9, 2 );
	const int sparse[] = { 8, 0, 3 };
	for ( int index = 0; index < 3; ++index )
	{
		const int k = sparse[index];
		const uint32_t bad[] = { 0x7fc00001u, 0x7f800000u, 0xff800000u };
		for ( int n = 0; n < 3; ++n )
		{
			memcpy( irLeft + k * SND_CONV_BLOCK + n, bad + n, sizeof( float ) );
			memcpy( irRight + k * SND_CONV_BLOCK + n + 4, bad + n, sizeof( float ) );
		}
		a.LoadPartition( k, irLeft + k * SND_CONV_BLOCK, irRight + k * SND_CONV_BLOCK );
		for ( int n = 0; n < 3; ++n )
		{
			irLeft[k * SND_CONV_BLOCK + n] = 0.0f;
			irRight[k * SND_CONV_BLOCK + n + 4] = 0.0f;
		}
		b.LoadPartition( k, irLeft + k * SND_CONV_BLOCK, irRight + k * SND_CONV_BLOCK );
	}
	a.EndIR( 9 );
	b.EndIR( 9 );
	seed = 0x71343275u;
	for ( int i = 0; i < inputLength; ++i )
	{
		input[i] = ConvolverTestNoise( seed );
	}
	ConvolverTestRender( a, input, inputBlocks, inputBlocks + 11, 1.0f, 1.0f, outputs[0], outputs[1] );
	ConvolverTestRender( b, input, inputBlocks, inputBlocks + 11, 1.0f, 1.0f, outputs[2], outputs[3] );
	int reloadDifferences = !freshOK;
	for ( int channel = 0; channel < 2; ++channel )
	{
		reloadDifferences += memcmp( outputs[channel], outputs[channel + 2], ( inputBlocks + 11 ) * SND_CONV_BLOCK * sizeof( float ) ) != 0;
	}
	idSoundConvolver invalid;
	int invalidErrors = 0;
	invalidErrors += invalid.Init( NULL, 1 );
	invalidErrors += invalid.Init( (char*)memoryA + 1, 1 );
	invalidErrors += invalid.Init( memoryA, 0 );
#ifdef USE_SOUND_MIXER
	//puncho: R1 tests the raised capacity boundary without changing off-build tests.
	invalidErrors += invalid.Init( memoryA, SND_CONV_MAX_PARTITIONS + 1 );
	invalidErrors += idSoundConvolver::MemoryBytes( 0 ) != 0 || idSoundConvolver::MemoryBytes( SND_CONV_MAX_PARTITIONS + 1 ) != 0;
#else
	invalidErrors += invalid.Init( memoryA, 401 );
	invalidErrors += idSoundConvolver::MemoryBytes( 0 ) != 0 || idSoundConvolver::MemoryBytes( 401 ) != 0;
#endif
	invalid.Shutdown();
	const bool repeatFailed = repeatedDifferences != 0 || reloadDifferences != 0 || invalidErrors != 0;
	snprintf( line, sizeof( line ), "A-C1-6 %s repeat_channel_mismatches=%d reload_nonfinite_channel_mismatches=%d invalid_init_errors=%d capacities=100,9 sparse=8,0,3",
		repeatFailed ? "FAIL" : "PASS", repeatedDifferences, reloadDifferences, invalidErrors );
	print( line );
	failures += repeatFailed;

	//puncho start - TE7a2a r1: AXTE7A2A-O-5: A-C1-7. Both near inputs against a direct convolution: each partition times
	// its scale, ramped across a block where it moved, and its group's gain; held and slewing; rooms of 5 (no partition
	// for the second input), 12 and the capacity; L live on the first blocks. Then NULL: with and without the near inputs
	// bit-equal once both rings have drained, and NULL inputs given counts and targets bit-equal to none.
	b.Shutdown();
	int nearNullDifferences = !b.Init( memoryB, SND_CONV_MAX_PARTITIONS );
	int nearDrainDifferences = 0;
	convolverError_t nearError = {};
	const int nearRooms[3] = { 5, 12, SND_CONV_MAX_PARTITIONS };
	const int nearFirst[2] = { 0, 1 };
	const int nearStop[2] = { 6, 7 };
	const int nearBlocks = 7 + 2 * SND_CONV_NEAR_PARTITIONS + 2;
	const int nearFrames = nearBlocks * SND_CONV_BLOCK;
	float rampFrom[nearBlocks][2 * SND_CONV_NEAR_PARTITIONS];
	float rampTo[nearBlocks][2 * SND_CONV_NEAR_PARTITIONS];
	float* const nearSignal[2] = { outputs[4], outputs[5] };
	for ( int n = 0; n < 2; ++n )
	{
		memset( nearSignal[n], 0, nearFrames * sizeof( float ) );
		for ( int i = nearFirst[n] * SND_CONV_BLOCK; i < nearStop[n] * SND_CONV_BLOCK; ++i )
		{
			nearSignal[n][i] = ConvolverTestNoise( seed );
		}
	}
	for ( int room = 0; room < 3; ++room )
	{
		const int count = nearRooms[room];
		const int ring[2] = { count < 8 ? count : 8, count <= 8 ? 0 : ( count < 16 ? count : 16 ) };
		ConvolverTestIR( irLeft, irRight, count, 2 );
		ConvolverTestLoad( a, irLeft, irRight, count );
		ConvolverTestLoad( b, irLeft, irRight, count );
		for ( int mode = 0; mode < 2; ++mode )
		{
			// The scales as the contract gives them: each block's two ends of its ramp (equal on a snap or a hold). r2: price:
			// a snap on a silent ring, else one input's (alternating when both have moves) four largest distances moved by at
			// most SND_CONV_NEAR_STEP, ties to the lower partition, every other scale held.
			int lastNear = 0;
			float modelScale[2][SND_CONV_NEAR_PARTITIONS] = {};
			int countdown[2] = { 0, 0 };
			int turn = 0;
			for ( int block = 0; block < nearBlocks; ++block )
			{
				float target[2][SND_CONV_NEAR_PARTITIONS];
				bool moves[2] = { false, false };
				bool live[2];
				for ( int n = 0; n < 2; ++n )
				{
					const int length = ring[n] - n * SND_CONV_NEAR_PARTITIONS;
					live[n] = block >= nearFirst[n] && block < nearStop[n] && length > 0;
					for ( int j = 0; j < SND_CONV_NEAR_PARTITIONS; ++j )
					{
						target[n][j] = ConvolverTestNearTarget( mode, n, block, j );
						if ( live[n] && j < length && countdown[n] == 0 )
						{
							modelScale[n][j] = target[n][j];
						}
						rampFrom[block][n * SND_CONV_NEAR_PARTITIONS + j] = modelScale[n][j];
						moves[n] = moves[n] || ( live[n] && j < length && modelScale[n][j] != target[n][j] );
					}
				}
				const int mover = moves[0] && moves[1] ? turn : ( moves[0] ? 0 : ( moves[1] ? 1 : -1 ) );
				if ( mover >= 0 )
				{
					turn = 1 - mover;
					const int length = ring[mover] - mover * SND_CONV_NEAR_PARTITIONS;
					unsigned int chosen = 0;
					for ( int pick = 0; pick < 4; ++pick )
					{
						int best = -1;
						float bestDistance = -1.0f;	//puncho - TE7a2a r3: AXTE7A2A-P-R1-1, as ProcessClocked
						for ( int j = 0; j < length; ++j )
						{
							const float distance = fabsf( target[mover][j] - modelScale[mover][j] );
							if ( ( chosen & ( 1u << j ) ) == 0 && modelScale[mover][j] != target[mover][j] && distance > bestDistance )
							{
								best = j;
								bestDistance = distance;
							}
						}
						if ( best < 0 )
						{
							break;
						}
						chosen |= 1u << best;
						const float move = target[mover][best] - modelScale[mover][best];
						modelScale[mover][best] = move >= -SND_CONV_NEAR_STEP && move <= SND_CONV_NEAR_STEP ? target[mover][best] :	//puncho - TE7a2a r4: AXTE7B-O-2
							modelScale[mover][best] + ( move > 0.0f ? SND_CONV_NEAR_STEP : -SND_CONV_NEAR_STEP );
					}
				}
				for ( int n = 0; n < 2; ++n )
				{
					for ( int j = 0; j < SND_CONV_NEAR_PARTITIONS; ++j )
					{
						rampTo[block][n * SND_CONV_NEAR_PARTITIONS + j] = modelScale[n][j];
					}
					countdown[n] = live[n] ? ring[n] : ( countdown[n] > 0 ? countdown[n] - 1 : 0 );
				}
				turn = countdown[0] == 0 && countdown[1] == 0 ? 0 : turn;	//puncho - TE7a2a r3: AXTE7A2A-P-R1-2
			}
			for ( int n = 0; n < 2; ++n )
			{
				if ( ring[n] > n * SND_CONV_NEAR_PARTITIONS && nearStop[n] - 1 + ring[n] > lastNear )
				{
					lastNear = nearStop[n] - 1 + ring[n];
				}
			}
			a.Flush();
			b.Flush();
			for ( int i = 0; i < 4; ++i )
			{
				memset( outputs[i], 0, nearFrames * sizeof( float ) );
			}
			for ( int block = 0; block < nearBlocks; ++block )
			{
				float targets[2][SND_CONV_NEAR_PARTITIONS];
				const float* nearRows[2];
				for ( int n = 0; n < 2; ++n )
				{
					for ( int j = 0; j < SND_CONV_NEAR_PARTITIONS; ++j )
					{
						targets[n][j] = ConvolverTestNearTarget( mode, n, block, j );
					}
					nearRows[n] = block >= nearFirst[n] && block < nearStop[n] ? nearSignal[n] + block * SND_CONV_BLOCK : NULL;
				}
				const float* late = block < inputBlocks ? input + block * SND_CONV_BLOCK : NULL;
				const int at = block * SND_CONV_BLOCK;
				a.ProcessClocked( NULL, late, 0.0f, 1.0f, 0.75f, 0.5f, outputs[0] + at, outputs[1] + at, -1, 0,
					nearRows[0], SND_CONV_NEAR_PARTITIONS, targets[0], nearRows[1], SND_CONV_NEAR_PARTITIONS, targets[1] );
				b.ProcessClocked( NULL, late, 0.0f, 1.0f, 0.75f, 0.5f, outputs[2] + at, outputs[3] + at, -1, 0 );
			}
			for ( int block = lastNear + 1; block < nearBlocks; ++block )
			{
				const int at = block * SND_CONV_BLOCK;
				nearDrainDifferences += memcmp( outputs[0] + at, outputs[2] + at, SND_CONV_BLOCK * sizeof( float ) ) != 0;
				nearDrainDifferences += memcmp( outputs[1] + at, outputs[3] + at, SND_CONV_BLOCK * sizeof( float ) ) != 0;
			}
			memset( refLeft, 0, nearFrames * sizeof( double ) );
			memset( refRight, 0, nearFrames * sizeof( double ) );
			const int heard = count < 2 * SND_CONV_NEAR_PARTITIONS ? count : 2 * SND_CONV_NEAR_PARTITIONS;
			for ( int k = 0; k < heard; ++k )
			{
				const int n = k < SND_CONV_NEAR_PARTITIONS ? 0 : 1;
				const double gain = n == 0 ? 0.75 : 0.5;
				for ( int s = nearFirst[n] * SND_CONV_BLOCK; s < nearStop[n] * SND_CONV_BLOCK; ++s )
				{
					const double x = nearSignal[n][s];
					for ( int j = 0; j < SND_CONV_BLOCK && s + k * SND_CONV_BLOCK + j < nearFrames; ++j )
					{
						const int t = s + k * SND_CONV_BLOCK + j;
						const int block = t / SND_CONV_BLOCK;
						const double from = rampFrom[block][k];
						const double scale = from + ( (double)rampTo[block][k] - from ) * ( t - block * SND_CONV_BLOCK + 1 ) / SND_CONV_BLOCK;
						refLeft[t] += gain * scale * x * irLeft[k * SND_CONV_BLOCK + j];
						refRight[t] += gain * scale * x * irRight[k * SND_CONV_BLOCK + j];
					}
				}
			}
			for ( int i = 0; i < nearFrames; ++i )
			{
				outputs[0][i] = (float)( (double)outputs[0][i] - outputs[2][i] );
				outputs[1][i] = (float)( (double)outputs[1][i] - outputs[3][i] );
			}
			ConvolverTestError( outputs[0], refLeft, nearFrames, nearError );
			ConvolverTestError( outputs[1], refRight, nearFrames, nearError );
			// NULL inputs with counts and targets are no inputs: bit-equal to the call without them.
			a.Flush();
			memset( outputs[0], 0, nearFrames * sizeof( float ) );
			memset( outputs[1], 0, nearFrames * sizeof( float ) );
			const float zeros[SND_CONV_NEAR_PARTITIONS] = {};
			for ( int block = 0; block < nearBlocks; ++block )
			{
				const int at = block * SND_CONV_BLOCK;
				a.ProcessClocked( NULL, block < inputBlocks ? input + at : NULL, 0.0f, 1.0f, 0.75f, 0.5f, outputs[0] + at, outputs[1] + at, -1, 0,
					NULL, SND_CONV_NEAR_PARTITIONS, zeros, NULL, SND_CONV_NEAR_PARTITIONS, zeros );
			}
			nearNullDifferences += memcmp( outputs[0], outputs[2], nearFrames * sizeof( float ) ) != 0;
			nearNullDifferences += memcmp( outputs[1], outputs[3], nearFrames * sizeof( float ) ) != 0;
		}
	}
	const bool nearFailed = nearError.failed != 0 || nearDrainDifferences != 0 || nearNullDifferences != 0;
	snprintf( line, sizeof( line ), "A-C1-7 %s rooms=5,12,%d held,slewing max_error/peak=%.17g error_rms/ref_rms_db=%.17g after_drain_mismatches=%d null_mismatches=%d failed_channels=%d",
		nearFailed ? "FAIL" : "PASS", SND_CONV_MAX_PARTITIONS, nearError.peakRelative, 20.0 * log10( nearError.rmsRelative ), nearDrainDifferences,
		nearNullDifferences, nearError.failed );
	print( line );
	failures += nearFailed;
	//puncho end
	a.Shutdown();
	b.Shutdown();
	free16( memoryA );
	free16( memoryB );
	free16( data );
	free16( reference );
	return failures;
}
