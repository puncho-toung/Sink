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

#ifdef __APPLE__
	#include <mach/mach_time.h>
#endif

#include "Simd_Generic.h"
#include "Simd_SSE.h"
#include "Simd_AVX2.h"

idSIMDProcessor*		processor = NULL;			// pointer to active SIMD processor
idSIMDProcessor*		processorSSE = NULL;		// persistent SSE2 SIMD implementation
idSIMDProcessor*		processorAVX2 = NULL;		// persistent AVX2 SIMD implementation
idSIMDProcessor* 	generic = NULL;				// pointer to generic SIMD implementation
idSIMDProcessorPtr	SIMDProcessor;

idCVar com_simdMode( "com_simdMode", "2", CVAR_SYSTEM | CVAR_INTEGER, "joint maths: 0 = generic, 1 = SSE2, 2 = AVX2 (non-FMA, bit-exact)", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );

/*
================
idSIMD::Init
================
*/
void idSIMD::Init()
{
	generic = new( TAG_MATH ) idSIMD_Generic;
	generic->cpuid = CPUID_GENERIC;
	processor = NULL;
	processorSSE = NULL;
	processorAVX2 = NULL;
	SIMDProcessor.Set( generic );
}

/*
============
idSIMD::InitProcessor

Called by the main thread at startup, and again whenever com_forceGenericSIMD or com_simdMode changes.
============
*/
void idSIMD::InitProcessor( const char* module, bool forceGeneric )
{
	const cpuid_t cpuid = idLib::sys->GetProcessorId();
	const int mode = forceGeneric ? 0 : com_simdMode.GetInteger();
	idSIMDProcessor* newProcessor = generic;

	// Allocated once on demand and kept until Shutdown, so a live change of mode only swaps the atomic
	// pointer and never frees a processor that another thread is inside.
#if defined( ID_SIMD_HAVE_AVX2 )
	if( mode >= 2 && ( cpuid & CPUID_AVX2 ) )
	{
		if( processorAVX2 == NULL )
		{
			processorAVX2 = new( TAG_MATH ) idSIMD_AVX2;
			processorAVX2->cpuid = cpuid;
		}
		newProcessor = processorAVX2;
	}
	else
#endif
#if defined(USE_INTRINSICS_SSE)
	if( mode >= 1 && ( cpuid & CPUID_SSE ) && ( cpuid & CPUID_SSE2 ) )
	{
		// the kernels need SSE2 and no MMX, which the 64-bit Windows build does not report
		if( processorSSE == NULL )
		{
			processorSSE = new( TAG_MATH ) idSIMD_SSE;
			processorSSE->cpuid = cpuid;
		}
		newProcessor = processorSSE;
	}
#endif

	processor = newProcessor;
	com_simdMode.ClearModified();

	if( newProcessor != SIMDProcessor.Get() )
	{
		SIMDProcessor.Set( newProcessor );
		idLib::common->Printf( "%s using %s for SIMD processing\n", module, newProcessor->GetName() );
	}

	if( cpuid & CPUID_FTZ )
	{
		idLib::sys->FPU_SetFTZ( true );
		idLib::common->Printf( "enabled Flush-To-Zero mode\n" );
	}

	if( cpuid & CPUID_DAZ )
	{
		idLib::sys->FPU_SetDAZ( true );
		idLib::common->Printf( "enabled Denormals-Are-Zero mode\n" );
	}
}

/*
================
idSIMD::Shutdown
================
*/
void idSIMD::Shutdown()
{
	SIMDProcessor.Set( NULL );
	delete processorAVX2;
	delete processorSSE;
	delete generic;
	processorAVX2 = NULL;
	processorSSE = NULL;
	generic = NULL;
	processor = NULL;
}


//===============================================================
//
// Test code
//
//===============================================================

#define COUNT		999			// data count (odd to catch edge cases)
#define BIG_COUNT	COUNT*5		// Some tests need a larger count
#define NUMTESTS	2048		// number of tests

#define RANDOM_SEED		1013904223L	//((int)idLib::sys->GetClockTicks())

idSIMDProcessor* p_simd;
idSIMDProcessor* p_generic;
int baseClocks = 0; // DG: use int instead of long for 64bit compatibility

#if defined(_MSC_VER) && defined(_M_IX86)
#define TIME_TYPE int

#pragma warning(disable : 4731)     // frame pointer register 'ebx' modified by inline assembly code

long saved_ebx = 0;

#define StartRecordTime( start )			\
	__asm mov saved_ebx, ebx				\
	__asm xor eax, eax						\
	__asm cpuid								\
	__asm rdtsc								\
	__asm mov start, eax					\
	__asm xor eax, eax						\
	__asm cpuid

#define StopRecordTime( end )				\
	__asm xor eax, eax						\
	__asm cpuid								\
	__asm rdtsc								\
	__asm mov end, eax						\
	__asm mov ebx, saved_ebx				\
	__asm xor eax, eax						\
	__asm cpuid

#elif defined(__APPLE__) // DG: versions for OSX and others from dhewm3

double ticksPerNanosecond;

#define TIME_TYPE uint64_t

#define StartRecordTime( start )			\
	start = mach_absolute_time();

#define StopRecordTime( end )				\
	end = mach_absolute_time();

#else // not _MSC_VER and _M_IX86 or __APPLE__
// FIXME: meaningful values/functions here for Linux?
#define TIME_TYPE int

#define StartRecordTime( start )			\
	start = 0;

#define StopRecordTime( end )				\
	end = 1;

#endif // DG end

#define GetBest( start, end, best )			\
	if ( !best || end - start < best ) {	\
		best = end - start;					\
	}


/*
============
PrintClocks
============
*/
void PrintClocks( const char* string, int dataCount, int clocks, int otherClocks = 0 )
{
	int i;

	idLib::common->Printf( string );
	for( i = idStr::LengthWithoutColors( string ); i < 48; i++ )
	{
		idLib::common->Printf( " " );
	}
	clocks -= baseClocks;
	if( otherClocks && clocks )
	{
		otherClocks -= baseClocks;
		float p = ( float )otherClocks / ( float )clocks;
		idLib::common->Printf( "c = %4d, clcks = %5d, %.1fX\n", dataCount, clocks, p );
	}
	else
	{
		idLib::common->Printf( "c = %4d, clcks = %5d\n", dataCount, clocks );
	}
}

/*
============
GetBaseClocks
============
*/
void GetBaseClocks()
{
	int i, start, end, bestClocks;

	bestClocks = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
	}
	baseClocks = bestClocks;
}

/*
============
TestMinMax
============
*/
void TestMinMax()
{
	int i;
	TIME_TYPE start, end, bestClocksGeneric, bestClocksSIMD;
	ALIGN16( float fsrc0[COUNT] );
	ALIGN16( idVec2 v2src0[COUNT] );
	ALIGN16( idVec3 v3src0[COUNT] );
	ALIGN16( idDrawVert drawVerts[COUNT] );
	ALIGN16( triIndex_t indexes[COUNT] );
	float min = 0.0f, max = 0.0f, min2 = 0.0f, max2 = 0.0f;
	idVec2 v2min, v2max, v2min2, v2max2;
	idVec3 vmin, vmax, vmin2, vmax2;
	const char* result;

	idRandom srnd( RANDOM_SEED );

	for( i = 0; i < COUNT; i++ )
	{
		fsrc0[i] = srnd.CRandomFloat() * 10.0f;
		v2src0[i][0] = srnd.CRandomFloat() * 10.0f;
		v2src0[i][1] = srnd.CRandomFloat() * 10.0f;
		v3src0[i][0] = srnd.CRandomFloat() * 10.0f;
		v3src0[i][1] = srnd.CRandomFloat() * 10.0f;
		v3src0[i][2] = srnd.CRandomFloat() * 10.0f;
		drawVerts[i].xyz = v3src0[i];
		indexes[i] = i;
	}

	idLib::common->Printf( "====================================\n" );

	bestClocksGeneric = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		min = idMath::INFINITUM;
		max = -idMath::INFINITUM;
		StartRecordTime( start );
		p_generic->MinMax( min, max, fsrc0, COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksGeneric );
	}
	PrintClocks( "generic->MinMax( float[] )", COUNT, bestClocksGeneric );

	bestClocksSIMD = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_simd->MinMax( min2, max2, fsrc0, COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksSIMD );
	}

	result = ( min == min2 && max == max2 ) ? "ok" : S_COLOR_RED"X";
	PrintClocks( va( "   simd->MinMax( float[] ) %s", result ), COUNT, bestClocksSIMD, bestClocksGeneric );

	bestClocksGeneric = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_generic->MinMax( v2min, v2max, v2src0, COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksGeneric );
	}
	PrintClocks( "generic->MinMax( idVec2[] )", COUNT, bestClocksGeneric );

	bestClocksSIMD = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_simd->MinMax( v2min2, v2max2, v2src0, COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksSIMD );
	}

	result = ( v2min == v2min2 && v2max == v2max2 ) ? "ok" : S_COLOR_RED"X";
	PrintClocks( va( "   simd->MinMax( idVec2[] ) %s", result ), COUNT, bestClocksSIMD, bestClocksGeneric );

	bestClocksGeneric = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_generic->MinMax( vmin, vmax, v3src0, COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksGeneric );
	}
	PrintClocks( "generic->MinMax( idVec3[] )", COUNT, bestClocksGeneric );

	bestClocksSIMD = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_simd->MinMax( vmin2, vmax2, v3src0, COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksSIMD );
	}

	result = ( vmin == vmin2 && vmax == vmax2 ) ? "ok" : S_COLOR_RED"X";
	PrintClocks( va( "   simd->MinMax( idVec3[] ) %s", result ), COUNT, bestClocksSIMD, bestClocksGeneric );

	bestClocksGeneric = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_generic->MinMax( vmin, vmax, drawVerts, COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksGeneric );
	}
	PrintClocks( "generic->MinMax( idDrawVert[] )", COUNT, bestClocksGeneric );

	bestClocksSIMD = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_simd->MinMax( vmin2, vmax2, drawVerts, COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksSIMD );
	}

	result = ( vmin == vmin2 && vmax == vmax2 ) ? "ok" : S_COLOR_RED"X";
	PrintClocks( va( "   simd->MinMax( idDrawVert[] ) %s", result ), COUNT, bestClocksSIMD, bestClocksGeneric );

	bestClocksGeneric = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_generic->MinMax( vmin, vmax, drawVerts, indexes, COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksGeneric );
	}
	PrintClocks( "generic->MinMax( idDrawVert[], indexes[] )", COUNT, bestClocksGeneric );

	bestClocksSIMD = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_simd->MinMax( vmin2, vmax2, drawVerts, indexes, COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksSIMD );
	}

	result = ( vmin == vmin2 && vmax == vmax2 ) ? "ok" : S_COLOR_RED"X";
	PrintClocks( va( "   simd->MinMax( idDrawVert[], indexes[] ) %s", result ), COUNT, bestClocksSIMD, bestClocksGeneric );
}

/*
============
TestMemcpy
============
*/
void TestMemcpy()
{
	TIME_TYPE start, end, bestClocksGeneric, bestClocksSIMD;
	int i;
	byte test0[BIG_COUNT];
	byte test1[BIG_COUNT];
	const char* result;

	idRandom random( RANDOM_SEED );
	for( i = 0; i < BIG_COUNT; i++ )
	{
		test0[i] = random.RandomInt( 255 );
	}

	idLib::common->Printf( "====================================\n" );

	bestClocksGeneric = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_generic->Memcpy( test1, test0, BIG_COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksGeneric );
	}
	PrintClocks( "generic->Memcpy()", BIG_COUNT, bestClocksGeneric );

	for( i = 0; i < BIG_COUNT; i++ )
	{
		test0[i] = random.RandomInt( 255 );
	}

	bestClocksSIMD = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_simd->Memcpy( test1, test0, BIG_COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksSIMD );
	}
	for( i = 0; i < BIG_COUNT; i++ )
	{
		if( test1[i] != test0[i] )
		{
			break;
		}
	}
	result = ( i >= BIG_COUNT ) ? "ok" : S_COLOR_RED"X";
	PrintClocks( va( "   simd->Memcpy() %s", result ), BIG_COUNT, bestClocksSIMD, bestClocksGeneric );
}

/*
============
TestMemset
============
*/
void TestMemset()
{
	TIME_TYPE start, end, bestClocksGeneric, bestClocksSIMD;
	int i, j;
	const char* result;
	byte test0[BIG_COUNT];

	idRandom random( RANDOM_SEED );
	j = 1 + random.RandomInt( 254 );

	idLib::common->Printf( "====================================\n" );

	bestClocksGeneric = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_generic->Memset( test0, j, BIG_COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksGeneric );
	}
	PrintClocks( "generic->Memset()", BIG_COUNT, bestClocksGeneric );

	j = 1 + random.RandomInt( 254 );

	bestClocksSIMD = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_simd->Memset( test0, j, BIG_COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksSIMD );
	}
	for( i = 0; i < BIG_COUNT; i++ )
	{
		if( test0[i] != j )
		{
			break;
		}
	}
	result = ( i >= BIG_COUNT ) ? "ok" : S_COLOR_RED"X";
	PrintClocks( va( "   simd->Memset() %s", result ), BIG_COUNT, bestClocksSIMD, bestClocksGeneric );

	j = 0;

	bestClocksGeneric = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_generic->Memset( test0, j, BIG_COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksGeneric );
	}
	PrintClocks( "generic->Memset( 0 )", BIG_COUNT, bestClocksGeneric );

	bestClocksSIMD = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_simd->Memset( test0, j, BIG_COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksSIMD );
	}
	for( i = 0; i < BIG_COUNT; i++ )
	{
		if( test0[i] != j )
		{
			break;
		}
	}
	result = ( i >= BIG_COUNT ) ? "ok" : S_COLOR_RED"X";
	PrintClocks( va( "   simd->Memset( 0 ) %s", result ), BIG_COUNT, bestClocksSIMD, bestClocksGeneric );
}

/*
============
TestBlendJoints
============
*/
void TestBlendJoints()
{
	int i, j;
	TIME_TYPE start, end, bestClocksGeneric, bestClocksSIMD;
	idTempArray< idJointQuat > baseJoints( COUNT );
	idTempArray< idJointQuat > joints1( COUNT );
	idTempArray< idJointQuat > joints2( COUNT );
	idTempArray< idJointQuat > blendJoints( COUNT );
	idTempArray< int > index( COUNT );
	float lerp = 0.3f;
	const char* result;

	idRandom srnd( RANDOM_SEED );

	for( i = 0; i < COUNT; i++ )
	{
		idAngles angles;
		angles[0] = srnd.CRandomFloat() * 180.0f;
		angles[1] = srnd.CRandomFloat() * 180.0f;
		angles[2] = srnd.CRandomFloat() * 180.0f;
		baseJoints[i].q = angles.ToQuat();
		baseJoints[i].t[0] = srnd.CRandomFloat() * 10.0f;
		baseJoints[i].t[1] = srnd.CRandomFloat() * 10.0f;
		baseJoints[i].t[2] = srnd.CRandomFloat() * 10.0f;
		baseJoints[i].w = 0.0f;
		angles[0] = srnd.CRandomFloat() * 180.0f;
		angles[1] = srnd.CRandomFloat() * 180.0f;
		angles[2] = srnd.CRandomFloat() * 180.0f;
		blendJoints[i].q = angles.ToQuat();
		blendJoints[i].t[0] = srnd.CRandomFloat() * 10.0f;
		blendJoints[i].t[1] = srnd.CRandomFloat() * 10.0f;
		blendJoints[i].t[2] = srnd.CRandomFloat() * 10.0f;
		blendJoints[i].w = 0.0f;
		index[i] = i;
	}

	bestClocksGeneric = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		for( j = 0; j < COUNT; j++ )
		{
			joints1[j] = baseJoints[j];
		}
		StartRecordTime( start );
		p_generic->BlendJoints( joints1.Ptr(), blendJoints.Ptr(), lerp, index.Ptr(), COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksGeneric );
	}
	PrintClocks( "generic->BlendJoints()", COUNT, bestClocksGeneric );

	bestClocksSIMD = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		for( j = 0; j < COUNT; j++ )
		{
			joints2[j] = baseJoints[j];
		}
		StartRecordTime( start );
		p_simd->BlendJoints( joints2.Ptr(), blendJoints.Ptr(), lerp, index.Ptr(), COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksSIMD );
	}

	for( i = 0; i < COUNT; i++ )
	{
		if( !joints1[i].t.Compare( joints2[i].t, 1e-3f ) )
		{
			break;
		}
		if( !joints1[i].q.Compare( joints2[i].q, 1e-2f ) )
		{
			break;
		}
	}
	result = ( i >= COUNT ) ? "ok" : S_COLOR_RED"X";
	PrintClocks( va( "   simd->BlendJoints() %s", result ), COUNT, bestClocksSIMD, bestClocksGeneric );
}

/*
============
TestBlendJoints
============
*/
void TestBlendJointsFast()
{
	int i, j;
	TIME_TYPE start, end, bestClocksGeneric, bestClocksSIMD;
	idTempArray< idJointQuat > baseJoints( COUNT );
	idTempArray< idJointQuat > joints1( COUNT );
	idTempArray< idJointQuat > joints2( COUNT );
	idTempArray< idJointQuat > blendJoints( COUNT );
	idTempArray< int > index( COUNT );
	float lerp = 0.3f;
	const char* result;

	idRandom srnd( RANDOM_SEED );

	for( i = 0; i < COUNT; i++ )
	{
		idAngles angles;
		angles[0] = srnd.CRandomFloat() * 180.0f;
		angles[1] = srnd.CRandomFloat() * 180.0f;
		angles[2] = srnd.CRandomFloat() * 180.0f;
		baseJoints[i].q = angles.ToQuat();
		baseJoints[i].t[0] = srnd.CRandomFloat() * 10.0f;
		baseJoints[i].t[1] = srnd.CRandomFloat() * 10.0f;
		baseJoints[i].t[2] = srnd.CRandomFloat() * 10.0f;
		baseJoints[i].w = 0.0f;
		angles[0] = srnd.CRandomFloat() * 180.0f;
		angles[1] = srnd.CRandomFloat() * 180.0f;
		angles[2] = srnd.CRandomFloat() * 180.0f;
		blendJoints[i].q = angles.ToQuat();
		blendJoints[i].t[0] = srnd.CRandomFloat() * 10.0f;
		blendJoints[i].t[1] = srnd.CRandomFloat() * 10.0f;
		blendJoints[i].t[2] = srnd.CRandomFloat() * 10.0f;
		blendJoints[i].w = 0.0f;
		index[i] = i;
	}

	bestClocksGeneric = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		for( j = 0; j < COUNT; j++ )
		{
			joints1[j] = baseJoints[j];
		}
		StartRecordTime( start );
		p_generic->BlendJointsFast( joints1.Ptr(), blendJoints.Ptr(), lerp, index.Ptr(), COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksGeneric );
	}
	PrintClocks( "generic->BlendJointsFast()", COUNT, bestClocksGeneric );

	bestClocksSIMD = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		for( j = 0; j < COUNT; j++ )
		{
			joints2[j] = baseJoints[j];
		}
		StartRecordTime( start );
		p_simd->BlendJointsFast( joints2.Ptr(), blendJoints.Ptr(), lerp, index.Ptr(), COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksSIMD );
	}

	for( i = 0; i < COUNT; i++ )
	{
		if( !joints1[i].t.Compare( joints2[i].t, 1e-3f ) )
		{
			break;
		}
		if( !joints1[i].q.Compare( joints2[i].q, 1e-2f ) )
		{
			break;
		}
	}
	result = ( i >= COUNT ) ? "ok" : S_COLOR_RED"X";
	PrintClocks( va( "   simd->BlendJointsFast() %s", result ), COUNT, bestClocksSIMD, bestClocksGeneric );
}

/*
============
TestConvertJointQuatsToJointMats
============
*/
void TestConvertJointQuatsToJointMats()
{
	int i;
	TIME_TYPE start, end, bestClocksGeneric, bestClocksSIMD;
	idTempArray< idJointQuat > baseJoints( COUNT );
	idTempArray< idJointMat > joints1( COUNT );
	idTempArray< idJointMat > joints2( COUNT );
	const char* result;

	idRandom srnd( RANDOM_SEED );

	for( i = 0; i < COUNT; i++ )
	{
		idAngles angles;
		angles[0] = srnd.CRandomFloat() * 180.0f;
		angles[1] = srnd.CRandomFloat() * 180.0f;
		angles[2] = srnd.CRandomFloat() * 180.0f;
		baseJoints[i].q = angles.ToQuat();
		baseJoints[i].t[0] = srnd.CRandomFloat() * 10.0f;
		baseJoints[i].t[1] = srnd.CRandomFloat() * 10.0f;
		baseJoints[i].t[2] = srnd.CRandomFloat() * 10.0f;
	}

	bestClocksGeneric = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_generic->ConvertJointQuatsToJointMats( joints1.Ptr(), baseJoints.Ptr(), COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksGeneric );
	}
	PrintClocks( "generic->ConvertJointQuatsToJointMats()", COUNT, bestClocksGeneric );

	bestClocksSIMD = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_simd->ConvertJointQuatsToJointMats( joints2.Ptr(), baseJoints.Ptr(), COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksSIMD );
	}

	for( i = 0; i < COUNT; i++ )
	{
		if( !joints1[i].Compare( joints2[i], 1e-4f ) )
		{
			break;
		}
	}
	result = ( i >= COUNT ) ? "ok" : S_COLOR_RED"X";
	PrintClocks( va( "   simd->ConvertJointQuatsToJointMats() %s", result ), COUNT, bestClocksSIMD, bestClocksGeneric );
}

/*
============
TestConvertJointMatsToJointQuats
============
*/
void TestConvertJointMatsToJointQuats()
{
	int i;
	TIME_TYPE start, end, bestClocksGeneric, bestClocksSIMD;
	idTempArray< idJointMat > baseJoints( COUNT );
	idTempArray< idJointQuat > joints1( COUNT );
	idTempArray< idJointQuat > joints2( COUNT );
	const char* result;

	idRandom srnd( RANDOM_SEED );

	for( i = 0; i < COUNT; i++ )
	{
		idAngles angles;
		angles[0] = srnd.CRandomFloat() * 180.0f;
		angles[1] = srnd.CRandomFloat() * 180.0f;
		angles[2] = srnd.CRandomFloat() * 180.0f;
		baseJoints[i].SetRotation( angles.ToMat3() );
		idVec3 v;
		v[0] = srnd.CRandomFloat() * 10.0f;
		v[1] = srnd.CRandomFloat() * 10.0f;
		v[2] = srnd.CRandomFloat() * 10.0f;
		baseJoints[i].SetTranslation( v );
	}

	bestClocksGeneric = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_generic->ConvertJointMatsToJointQuats( joints1.Ptr(), baseJoints.Ptr(), COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksGeneric );
	}
	PrintClocks( "generic->ConvertJointMatsToJointQuats()", COUNT, bestClocksGeneric );

	bestClocksSIMD = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_simd->ConvertJointMatsToJointQuats( joints2.Ptr(), baseJoints.Ptr(), COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksSIMD );
	}

	for( i = 0; i < COUNT; i++ )
	{
		if( !joints1[i].q.Compare( joints2[i].q, 1e-4f ) )
		{
			break;
		}
		if( !joints1[i].t.Compare( joints2[i].t, 1e-4f ) )
		{
			break;
		}
	}
	result = ( i >= COUNT ) ? "ok" : S_COLOR_RED"X";
	PrintClocks( va( "   simd->ConvertJointMatsToJointQuats() %s", result ), COUNT, bestClocksSIMD, bestClocksGeneric );
}

/*
============
TestTransformJoints
============
*/
void TestTransformJoints()
{
	int i, j;
	TIME_TYPE start, end, bestClocksGeneric, bestClocksSIMD;
	idTempArray< idJointMat > joints( COUNT + 1 );
	idTempArray< idJointMat > joints1( COUNT + 1 );
	idTempArray< idJointMat > joints2( COUNT + 1 );
	idTempArray< int > parents( COUNT + 1 );
	const char* result;

	idRandom srnd( RANDOM_SEED );

	for( i = 0; i <= COUNT; i++ )
	{
		idAngles angles;
		angles[0] = srnd.CRandomFloat() * 180.0f;
		angles[1] = srnd.CRandomFloat() * 180.0f;
		angles[2] = srnd.CRandomFloat() * 180.0f;
		joints[i].SetRotation( angles.ToMat3() );
		idVec3 v;
		v[0] = srnd.CRandomFloat() * 2.0f;
		v[1] = srnd.CRandomFloat() * 2.0f;
		v[2] = srnd.CRandomFloat() * 2.0f;
		joints[i].SetTranslation( v );
		parents[i] = i - 1;
	}

	bestClocksGeneric = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		for( j = 0; j <= COUNT; j++ )
		{
			joints1[j] = joints[j];
		}
		StartRecordTime( start );
		p_generic->TransformJoints( joints1.Ptr(), parents.Ptr(), 1, COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksGeneric );
	}
	PrintClocks( "generic->TransformJoints()", COUNT, bestClocksGeneric );

	bestClocksSIMD = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		for( j = 0; j <= COUNT; j++ )
		{
			joints2[j] = joints[j];
		}
		StartRecordTime( start );
		p_simd->TransformJoints( joints2.Ptr(), parents.Ptr(), 1, COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksSIMD );
	}

	for( i = 1; i <= COUNT; i++ )
	{
		if( !joints1[i].Compare( joints2[i], 1e-3f ) )
		{
			break;
		}
	}
	result = ( i >= COUNT ) ? "ok" : S_COLOR_RED"X";
	PrintClocks( va( "   simd->TransformJoints() %s", result ), COUNT, bestClocksSIMD, bestClocksGeneric );
}

/*
============
TestUntransformJoints
============
*/
void TestUntransformJoints()
{
	int i, j;
	TIME_TYPE start, end, bestClocksGeneric, bestClocksSIMD;
	idTempArray< idJointMat > joints( COUNT + 1 );
	idTempArray< idJointMat > joints1( COUNT + 1 );
	idTempArray< idJointMat > joints2( COUNT + 1 );
	idTempArray< int > parents( COUNT + 1 );
	const char* result;

	idRandom srnd( RANDOM_SEED );

	for( i = 0; i <= COUNT; i++ )
	{
		idAngles angles;
		angles[0] = srnd.CRandomFloat() * 180.0f;
		angles[1] = srnd.CRandomFloat() * 180.0f;
		angles[2] = srnd.CRandomFloat() * 180.0f;
		joints[i].SetRotation( angles.ToMat3() );
		idVec3 v;
		v[0] = srnd.CRandomFloat() * 2.0f;
		v[1] = srnd.CRandomFloat() * 2.0f;
		v[2] = srnd.CRandomFloat() * 2.0f;
		joints[i].SetTranslation( v );
		parents[i] = i - 1;
	}

	bestClocksGeneric = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		for( j = 0; j <= COUNT; j++ )
		{
			joints1[j] = joints[j];
		}
		StartRecordTime( start );
		p_generic->UntransformJoints( joints1.Ptr(), parents.Ptr(), 1, COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksGeneric );
	}
	PrintClocks( "generic->UntransformJoints()", COUNT, bestClocksGeneric );

	bestClocksSIMD = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		for( j = 0; j <= COUNT; j++ )
		{
			joints2[j] = joints[j];
		}
		StartRecordTime( start );
		p_simd->UntransformJoints( joints2.Ptr(), parents.Ptr(), 1, COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksSIMD );
	}

	for( i = 1; i <= COUNT; i++ )
	{
		if( !joints1[i].Compare( joints2[i], 1e-3f ) )
		{
			break;
		}
	}
	result = ( i >= COUNT ) ? "ok" : S_COLOR_RED"X";
	PrintClocks( va( "   simd->UntransformJoints() %s", result ), COUNT, bestClocksSIMD, bestClocksGeneric );
}

/*
============
TestMultiplyJoints
============
*/
void TestMultiplyJoints()
{
	int i;
	TIME_TYPE start, end, bestClocksGeneric, bestClocksSIMD;
	idTempArray< idJointMat > inJoints1( COUNT );
	idTempArray< idJointMat > inJoints2( COUNT );
	idTempArray< idJointMat > outJoints1( COUNT );
	idTempArray< idJointMat > outJoints2( COUNT );
	const char* result;

	idRandom srnd( RANDOM_SEED );

	for( i = 0; i < COUNT; i++ )
	{
		idAngles angles;
		idVec3 v;
		angles[0] = srnd.CRandomFloat() * 180.0f;
		angles[1] = srnd.CRandomFloat() * 180.0f;
		angles[2] = srnd.CRandomFloat() * 180.0f;
		inJoints1[i].SetRotation( angles.ToMat3() );
		v[0] = srnd.CRandomFloat() * 10.0f;
		v[1] = srnd.CRandomFloat() * 10.0f;
		v[2] = srnd.CRandomFloat() * 10.0f;
		inJoints1[i].SetTranslation( v );

		angles[0] = srnd.CRandomFloat() * 180.0f;
		angles[1] = srnd.CRandomFloat() * 180.0f;
		angles[2] = srnd.CRandomFloat() * 180.0f;
		inJoints2[i].SetRotation( angles.ToMat3() );
		v[0] = srnd.CRandomFloat() * 10.0f;
		v[1] = srnd.CRandomFloat() * 10.0f;
		v[2] = srnd.CRandomFloat() * 10.0f;
		inJoints2[i].SetTranslation( v );
	}

	bestClocksGeneric = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_generic->MultiplyJoints( outJoints1.Ptr(), inJoints1.Ptr(), inJoints2.Ptr(), COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksGeneric );
	}
	PrintClocks( "generic->MultiplyJoints()", COUNT, bestClocksGeneric );

	bestClocksSIMD = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		p_simd->MultiplyJoints( outJoints2.Ptr(), inJoints1.Ptr(), inJoints2.Ptr(), COUNT );
		StopRecordTime( end );
		GetBest( start, end, bestClocksSIMD );
	}

	for( i = 0; i < COUNT; i++ )
	{
		if( memcmp( &outJoints1[i], &outJoints2[i], sizeof( idJointMat ) ) != 0 )
		{
			break;
		}
	}
	result = ( i >= COUNT ) ? "ok" : S_COLOR_RED"X";
	PrintClocks( va( "   simd->MultiplyJoints() %s", result ), COUNT, bestClocksSIMD, bestClocksGeneric );
}

/*
============
TestMath
============
*/
void TestMath()
{
	int i;
	TIME_TYPE start, end, bestClocks;

	idLib::common->Printf( "====================================\n" );

	float tst = -1.0f;
	float tst2 = 1.0f;
	float testvar = 1.0f;
	idRandom rnd;

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = fabs( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "            fabs( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		int tmp = * ( int* ) &tst;
		tmp &= 0x7FFFFFFF;
		tst = * ( float* ) &tmp;
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "    idMath::Fabs( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = 10.0f + 100.0f * rnd.RandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = sqrt( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst * 0.01f;
		tst = 10.0f + 100.0f * rnd.RandomFloat();
	}
	PrintClocks( "            sqrt( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.RandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::Sqrt( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.RandomFloat();
	}
	PrintClocks( "    idMath::Sqrt( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.RandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::Sqrt16( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.RandomFloat();
	}
	PrintClocks( "  idMath::Sqrt16( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::Sin( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "     idMath::Sin( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::Sin16( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "   idMath::Sin16( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::Cos( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "     idMath::Cos( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::Cos16( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "   idMath::Cos16( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		idMath::SinCos( tst, tst, tst2 );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "  idMath::SinCos( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		idMath::SinCos16( tst, tst, tst2 );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "idMath::SinCos16( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::Tan( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "     idMath::Tan( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::Tan16( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "   idMath::Tan16( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::ASin( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst * ( 1.0f / idMath::PI );
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "    idMath::ASin( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::ASin16( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst * ( 1.0f / idMath::PI );
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "  idMath::ASin16( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::ACos( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst * ( 1.0f / idMath::PI );
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "    idMath::ACos( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::ACos16( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst * ( 1.0f / idMath::PI );
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "  idMath::ACos16( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::ATan( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "    idMath::ATan( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::ATan16( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "  idMath::ATan16( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::Pow( 2.7f, tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst * 0.1f;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "    idMath::Pow( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::Pow16( 2.7f, tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst * 0.1f;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "  idMath::Pow16( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::Exp( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst * 0.1f;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "    idMath::Exp( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		tst = idMath::Exp16( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst * 0.1f;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "  idMath::Exp16( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		tst = fabs( tst ) + 1.0f;
		StartRecordTime( start );
		tst = idMath::Log( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "    idMath::Log( tst )", 1, bestClocks );

	bestClocks = 0;
	tst = rnd.CRandomFloat();
	for( i = 0; i < NUMTESTS; i++ )
	{
		tst = fabs( tst ) + 1.0f;
		StartRecordTime( start );
		tst = idMath::Log16( tst );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
		testvar = ( testvar + tst ) * tst;
		tst = rnd.CRandomFloat();
	}
	PrintClocks( "  idMath::Log16( tst )", 1, bestClocks );

	idLib::common->Printf( "testvar = %f\n", testvar );

	idMat3 resultMat3;
	idQuat fromQuat, toQuat, resultQuat;
	idCQuat cq;
	idAngles ang;

	fromQuat = idAngles( 30, 45, 0 ).ToQuat();
	toQuat = idAngles( 45, 0, 0 ).ToQuat();
	cq = idAngles( 30, 45, 0 ).ToQuat().ToCQuat();
	ang = idAngles( 30, 40, 50 );

	bestClocks = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		resultMat3 = fromQuat.ToMat3();
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
	}
	PrintClocks( "       idQuat::ToMat3()", 1, bestClocks );

	bestClocks = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		resultQuat.Slerp( fromQuat, toQuat, 0.3f );
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
	}
	PrintClocks( "        idQuat::Slerp()", 1, bestClocks );

	bestClocks = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		resultQuat = cq.ToQuat();
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
	}
	PrintClocks( "      idCQuat::ToQuat()", 1, bestClocks );

	bestClocks = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		resultQuat = ang.ToQuat();
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
	}
	PrintClocks( "     idAngles::ToQuat()", 1, bestClocks );

	bestClocks = 0;
	for( i = 0; i < NUMTESTS; i++ )
	{
		StartRecordTime( start );
		resultMat3 = ang.ToMat3();
		StopRecordTime( end );
		GetBest( start, end, bestClocks );
	}
	PrintClocks( "     idAngles::ToMat3()", 1, bestClocks );
}

/*
============
idSIMD::Test_f
============
*/
void idSIMD::Test_f( const idCmdArgs& args )
{
	bool ownedSimd = false;
	p_simd = ( processor != NULL ) ? processor : generic;
	p_generic = generic;

	if( idStr::Length( args.Argv( 1 ) ) != 0 )
	{
		cpuid_t cpuid = idLib::sys->GetProcessorId();
		idStr argString = args.Args();

		argString.Replace( " ", "" );

#if defined( ID_SIMD_HAVE_AVX2 )
		if( idStr::Icmp( argString, "AVX2" ) == 0 )
		{
			if( !( cpuid & CPUID_AVX2 ) )
			{
				common->Printf( "CPU does not support AVX2\n" );
				p_simd = NULL;
				p_generic = NULL;
				return;
			}
			p_simd = new( TAG_MATH ) idSIMD_AVX2;
			ownedSimd = true;
		}
		else
#endif
#if defined(USE_INTRINSICS_SSE)
		if( idStr::Icmp( argString, "SSE" ) == 0 || idStr::Icmp( argString, "SSE2" ) == 0 )
		{
			if( !( cpuid & CPUID_SSE ) || !( cpuid & CPUID_SSE2 ) )
			{
				common->Printf( "CPU does not support SSE2\n" );
				p_simd = NULL;
				p_generic = NULL;
				return;
			}
			p_simd = new( TAG_MATH ) idSIMD_SSE;
			ownedSimd = true;
		}
		else
#endif
		{
			common->Printf( "invalid argument, use: SSE, SSE2, AVX2\n" );
			p_simd = NULL;
			p_generic = NULL;
			return;
		}
	}
	else if( p_simd == generic )
	{
		// O1-7: when com_simdMode == 0 and no CLI arg is given, test the best supported SIMD ISA instead of generic vs generic
		const cpuid_t cpuid = idLib::sys->GetProcessorId();
#if defined( ID_SIMD_HAVE_AVX2 )
		if( cpuid & CPUID_AVX2 )
		{
			if( processorAVX2 != NULL )
			{
				p_simd = processorAVX2;
			}
			else
			{
				p_simd = new( TAG_MATH ) idSIMD_AVX2;
				ownedSimd = true;
			}
		}
		else
#endif
#if defined(USE_INTRINSICS_SSE)
		if( ( cpuid & CPUID_SSE ) && ( cpuid & CPUID_SSE2 ) )
		{
			if( processorSSE != NULL )
			{
				p_simd = processorSSE;
			}
			else
			{
				p_simd = new( TAG_MATH ) idSIMD_SSE;
				ownedSimd = true;
			}
		}
#endif
	}

	// RB begin
#if defined(_WIN32)
	SetThreadPriority( GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL );
#endif
	// RB end

	idLib::common->SetRefreshOnPrint( true );

	idLib::common->Printf( "using %s for SIMD processing\n", p_simd->GetName() );

	GetBaseClocks();

	TestMath();
	TestMinMax();
	TestMemcpy();
	TestMemset();

	idLib::common->Printf( "====================================\n" );

	TestBlendJoints();
	TestBlendJointsFast();
	TestConvertJointQuatsToJointMats();
	TestConvertJointMatsToJointQuats();
	TestTransformJoints();
	TestUntransformJoints();
	TestMultiplyJoints();

	idLib::common->Printf( "====================================\n" );

	idLib::common->SetRefreshOnPrint( false );

	if( ownedSimd )
	{
		delete p_simd;
	}
	p_simd = NULL;
	p_generic = NULL;

	// RB begin
#if defined(_WIN32)
	SetThreadPriority( GetCurrentThread(), THREAD_PRIORITY_NORMAL );
#endif
	// RB end
}

#if !defined( ID_RETAIL )

//===============================================================
//
// Parity test
//
//===============================================================

static const int	PARITY_MAX_JOINTS	= 256;
static const int	PARITY_TIME_JOINTS	= 52;		// the joints of an average monster
static const int	PARITY_TIME_POSES	= 32;
static const int	PARITY_TIME_RUNS	= 200;

enum parityKernel_t
{
	PARITY_BLEND_JOINTS,
	PARITY_QUATS_TO_MATS,
	PARITY_TRANSFORM_JOINTS,
	PARITY_UNTRANSFORM_JOINTS,
	PARITY_MATS_TO_QUATS,
	PARITY_MULTIPLY_JOINTS,
	NUM_PARITY_KERNELS
};

static const char* parityKernelNames[NUM_PARITY_KERNELS] =
{
	"BlendJoints", "ConvertJointQuatsToJointMats", "TransformJoints", "UntransformJoints", "ConvertJointMatsToJointQuats", "MultiplyJoints"
};

// what the kernels read
struct parityPose_t
{
	idJointQuat		joints[PARITY_MAX_JOINTS];
	idJointQuat		blendJoints[PARITY_MAX_JOINTS];
	idJointMat		localMats[PARITY_MAX_JOINTS];	// the joints as matrices
	idJointMat		modelMats[PARITY_MAX_JOINTS];	// the same, transformed by their parents
	int				parents[PARITY_MAX_JOINTS];
	int				index[PARITY_MAX_JOINTS];		// the joints to blend
	int				numJoints;
	int				numIndexes;
	int				firstJoint;
	int				multiplyAlias;
	float			lerp;
};

/*
============
ParityRandomPose

With 'clip' the two poses are as close as two frames of an animation are, otherwise there are harder pairs too.
============
*/
static void ParityRandomPose( parityPose_t& pose, idRandom2& random, const int numJoints, const int firstJoint, const float lerp, const bool clip )
{
	const bool allJoints = ( random.RandomInt( 2 ) == 0 ) || clip;

	pose.numJoints = numJoints;
	pose.numIndexes = 0;
	pose.firstJoint = firstJoint;
	pose.multiplyAlias = 0;
	pose.lerp = lerp;

	for( int i = 0; i < numJoints; i++ )
	{
		idJointQuat* pair[2] = { &pose.joints[i], &pose.blendJoints[i] };
		for( int j = 0; j < 2; j++ )
		{
			idAngles angles;
			for( int k = 0; k < 3; k++ )
			{
				angles[k] = random.CRandomFloat() * 180.0f;
				pair[j]->t[k] = random.CRandomFloat() * 10.0f;
			}
			pair[j]->q = angles.ToQuat();
			pair[j]->w = 1.0f;		// BlendJoints clears it
		}

		// idQuat::Slerp costs less for equal quaternions and for those too close for an arc; the shares of both
		// are what the monster animations of alphalabs4 have
		const idQuat& quat = pose.joints[i].q;
		idQuat& blendQuat = pose.blendJoints[i].q;
		const int relation = random.RandomInt( 16 );
		if( relation == 0 )
		{
			blendQuat = quat;
		}
		else if( relation < 5 )
		{
			blendQuat = quat + blendQuat * 0.0005f;
			blendQuat.Normalize();
		}
		else if( relation < 9 || clip )
		{
			blendQuat = quat + blendQuat * 0.02f;
			blendQuat.Normalize();
		}
		else if( relation < 11 )
		{
			blendQuat = -quat;
		}

		// mostly chains, some branches, and now and then another root
		pose.parents[i] = i - 1;
		if( i > 0 && random.RandomInt( 3 ) == 0 )
		{
			pose.parents[i] = ( random.RandomInt( 50 ) == 0 ) ? -1 : random.RandomInt( i );
		}

		if( allJoints || random.RandomInt( 2 ) == 0 )
		{
			pose.index[pose.numIndexes++] = i;
		}
	}

	generic->ConvertJointQuatsToJointMats( pose.localMats, pose.joints, numJoints );
	memcpy( pose.modelMats, pose.localMats, numJoints * sizeof( pose.modelMats[0] ) );
	generic->TransformJoints( pose.modelMats, pose.parents, 0, numJoints - 1 );
}

/*
============
ParityPrepareKernel

Puts the joints in place that a kernel changes.
============
*/
static void ParityPrepareKernel( const int kernel, const parityPose_t& pose, idJointQuat* quats, idJointMat* mats )
{
	if( kernel == PARITY_BLEND_JOINTS )
	{
		memcpy( quats, pose.joints, pose.numJoints * sizeof( quats[0] ) );
	}
	else if( kernel == PARITY_TRANSFORM_JOINTS )
	{
		memcpy( mats, pose.localMats, pose.numJoints * sizeof( mats[0] ) );
	}
	else if( kernel == PARITY_UNTRANSFORM_JOINTS )
	{
		memcpy( mats, pose.modelMats, pose.numJoints * sizeof( mats[0] ) );
	}
	else if( kernel == PARITY_MULTIPLY_JOINTS )
	{
		if( pose.multiplyAlias == 1 || pose.multiplyAlias == 4 )
		{
			memcpy( mats, pose.modelMats, pose.numJoints * sizeof( mats[0] ) );
		}
		else if( pose.multiplyAlias == 2 )
		{
			memcpy( mats, pose.localMats, pose.numJoints * sizeof( mats[0] ) );
		}
	}
}

/*
============
ParityRunKernel
============
*/
static void ParityRunKernel( idSIMDProcessor* simd, const int kernel, const parityPose_t& pose, idJointQuat* quats, idJointMat* mats )
{
	switch( kernel )
	{
		case PARITY_BLEND_JOINTS:
			simd->BlendJoints( quats, pose.blendJoints, pose.lerp, pose.index, pose.numIndexes );
			break;
		case PARITY_QUATS_TO_MATS:
			simd->ConvertJointQuatsToJointMats( mats, pose.joints, pose.numJoints );
			break;
		case PARITY_TRANSFORM_JOINTS:
			simd->TransformJoints( mats, pose.parents, pose.firstJoint, pose.numJoints - 1 );
			break;
		case PARITY_UNTRANSFORM_JOINTS:
			simd->UntransformJoints( mats, pose.parents, pose.firstJoint, pose.numJoints - 1 );
			break;
		case PARITY_MATS_TO_QUATS:
			simd->ConvertJointMatsToJointQuats( quats, pose.modelMats, pose.numJoints );
			break;
		case PARITY_MULTIPLY_JOINTS:
			if( pose.multiplyAlias == 1 )
			{
				simd->MultiplyJoints( mats, mats, pose.localMats, pose.numJoints );
			}
			else if( pose.multiplyAlias == 2 )
			{
				simd->MultiplyJoints( mats, pose.modelMats, mats, pose.numJoints );
			}
			else if( pose.multiplyAlias == 3 )
			{
				simd->MultiplyJoints( mats, pose.modelMats, pose.modelMats, pose.numJoints );
			}
			else if( pose.multiplyAlias == 4 )
			{
				simd->MultiplyJoints( mats, mats, mats, pose.numJoints );
			}
			else
			{
				simd->MultiplyJoints( mats, pose.modelMats, pose.localMats, pose.numJoints );
			}
			break;
	}
}

/*
============
idSIMD::ParityTest_f

Runs the joint kernels of every mode on random skeletons, compares the results bit for bit with those of the generic
code, and times them. The processors are its own, so it neither needs a com_simdMode nor changes the one in use.
============
*/
void idSIMD::ParityTest_f( const idCmdArgs& args )
{
	static const float lerps[] = { 0.0f, 0.25f, 0.5f, 0.99f, 1.0f };
	static const int numLerps = sizeof( lerps ) / sizeof( lerps[0] );

	const int count = ( args.Argc() > 1 ) ? idMath::ClampInt( 1, 100000, atoi( args.Argv( 1 ) ) ) : 2000;
	const int seed = ( args.Argc() > 2 ) ? atoi( args.Argv( 2 ) ) : 1;

	idSIMDProcessor* modes[3] = { generic, NULL, NULL };
	int numModes = 1;
#if defined(USE_INTRINSICS_SSE)
	idSIMD_SSE sse;
	const cpuid_t cpuid = idLib::sys->GetProcessorId();
	if( ( cpuid & CPUID_SSE ) && ( cpuid & CPUID_SSE2 ) )
	{
		modes[numModes++] = &sse;
	}
#if defined( ID_SIMD_HAVE_AVX2 )
	idSIMD_AVX2 avx2;
	if( cpuid & CPUID_AVX2 )
	{
		modes[numModes++] = &avx2;
	}
#endif
#endif

	idTempArray< parityPose_t > poses( PARITY_TIME_POSES );
	idTempArray< idJointQuat > quats( PARITY_TIME_POSES * PARITY_MAX_JOINTS );
	idTempArray< idJointMat > mats( PARITY_TIME_POSES * PARITY_MAX_JOINTS );

	// the results: the first pose's worth of quats and mats is the generic code's, the second the other mode's
	float worst[3][NUM_PARITY_KERNELS] = {};
	int numOtherBits[3][NUM_PARITY_KERNELS] = {};
	int numValues[NUM_PARITY_KERNELS] = {};

	idRandom2 random( seed );
	for( int i = 0; i < count; i++ )
	{
		const int numJoints = 1 + i % PARITY_MAX_JOINTS;
		const int firstJoint = ( random.RandomInt( 2 ) == 0 ) ? 0 : random.RandomInt( numJoints );
		ParityRandomPose( poses[0], random, numJoints, firstJoint, lerps[i % numLerps], false );
		poses[0].multiplyAlias = i % 5;

		for( int kernel = 0; kernel < NUM_PARITY_KERNELS; kernel++ )
		{
			const bool isQuats = ( kernel == PARITY_BLEND_JOINTS || kernel == PARITY_MATS_TO_QUATS );
			const int num = numJoints * ( isQuats ? sizeof( idJointQuat ) : sizeof( idJointMat ) ) / sizeof( float );
			const float* expected = isQuats ? quats[0].ToFloatPtr() : mats[0].ToFloatPtr();
			const float* result = isQuats ? quats[PARITY_MAX_JOINTS].ToFloatPtr() : mats[PARITY_MAX_JOINTS].ToFloatPtr();

			ParityPrepareKernel( kernel, poses[0], &quats[0], &mats[0] );
			ParityRunKernel( generic, kernel, poses[0], &quats[0], &mats[0] );
			numValues[kernel] += num;

			for( int mode = 1; mode < numModes; mode++ )
			{
				ParityPrepareKernel( kernel, poses[0], &quats[PARITY_MAX_JOINTS], &mats[PARITY_MAX_JOINTS] );
				ParityRunKernel( modes[mode], kernel, poses[0], &quats[PARITY_MAX_JOINTS], &mats[PARITY_MAX_JOINTS] );

				for( int j = 0; j < num; j++ )
				{
					const float error = idMath::Fabs( expected[j] - result[j] );
					if( error > worst[mode][kernel] )
					{
						worst[mode][kernel] = error;
					}
					if( memcmp( &expected[j], &result[j], sizeof( float ) ) != 0 )
					{
						numOtherBits[mode][kernel]++;
					}
				}
			}
		}
	}

	// Sparse signed-zero (-0.0f) and +4-byte unaligned pointer parity torture for MultiplyJoints
	{
		static const int EDGE_JOINTS = 17;
		static const int EDGE_FLOATS = EDGE_JOINTS * 12;
		idTempArray< float > rawA( EDGE_FLOATS + 4 );
		idTempArray< float > rawB( EDGE_FLOATS + 4 );
		idTempArray< float > rawRef( EDGE_FLOATS + 4 );
		idTempArray< float > rawGot( EDGE_FLOATS + 4 );
		for( int off = 0; off < 2; off++ )
		{
			const int shift = off; // 0 = 16-byte aligned, 1 = +4-byte unaligned
			float* pA = rawA.Ptr() + shift;
			float* pB = rawB.Ptr() + shift;
			float* pRef = rawRef.Ptr() + shift;
			float* pGot = rawGot.Ptr() + shift;
			for( int f = 0; f < EDGE_FLOATS; f++ )
			{
				const int pat = ( f + off * 7 ) % 6;
				pA[f] = ( pat == 0 ) ? -0.0f : ( pat == 1 ) ? 0.0f : ( pat == 2 ) ? -1.0f : ( pat == 3 ) ? 1.0f : ( pat == 4 ) ? -0.0f : 0.5f;
				pB[f] = ( pat == 0 ) ? 0.0f : ( pat == 1 ) ? -0.0f : ( pat == 2 ) ? 0.0f : ( pat == 3 ) ? -0.0f : ( pat == 4 ) ? 1.0f : -0.5f;
			}
			idJointMat* jmA = reinterpret_cast<idJointMat*>( pA );
			idJointMat* jmB = reinterpret_cast<idJointMat*>( pB );
			idJointMat* jmRef = reinterpret_cast<idJointMat*>( pRef );
			idJointMat* jmGot = reinterpret_cast<idJointMat*>( pGot );
			generic->MultiplyJoints( jmRef, jmA, jmB, EDGE_JOINTS );
			numValues[PARITY_MULTIPLY_JOINTS] += EDGE_FLOATS;
			for( int mode = 1; mode < numModes; mode++ )
			{
				modes[mode]->MultiplyJoints( jmGot, jmA, jmB, EDGE_JOINTS );
				for( int j = 0; j < EDGE_FLOATS; j++ )
				{
					const float error = idMath::Fabs( pRef[j] - pGot[j] );
					if( error > worst[mode][PARITY_MULTIPLY_JOINTS] )
					{
						worst[mode][PARITY_MULTIPLY_JOINTS] = error;
					}
					if( memcmp( &pRef[j], &pGot[j], sizeof( float ) ) != 0 )
					{
						numOtherBits[mode][PARITY_MULTIPLY_JOINTS]++;
					}
				}
			}
		}
	}

	// the best of many runs over a set of poses, as the clock only has ticks of 100 ns on Windows
	const double nsPerTick = 1000000000.0 / idLib::sys->ClockTicksPerSecond();
	double nsPerCall[3][NUM_PARITY_KERNELS] = {};

	for( int i = 0; i < PARITY_TIME_POSES; i++ )
	{
		ParityRandomPose( poses[i], random, PARITY_TIME_JOINTS, 1, 0.4f, true );
	}
	for( int mode = 0; mode < numModes; mode++ )
	{
		for( int kernel = 0; kernel < NUM_PARITY_KERNELS; kernel++ )
		{
			double best = idMath::INFINITUM;
			for( int run = 0; run < PARITY_TIME_RUNS; run++ )
			{
				for( int i = 0; i < PARITY_TIME_POSES; i++ )
				{
					ParityPrepareKernel( kernel, poses[i], &quats[i * PARITY_TIME_JOINTS], &mats[i * PARITY_TIME_JOINTS] );
				}
				const double start = idLib::sys->GetClockTicks();
				for( int i = 0; i < PARITY_TIME_POSES; i++ )
				{
					ParityRunKernel( modes[mode], kernel, poses[i], &quats[i * PARITY_TIME_JOINTS], &mats[i * PARITY_TIME_JOINTS] );
				}
				const double end = idLib::sys->GetClockTicks();
				best = Min( best, end - start );
			}
			nsPerCall[mode][kernel] = best * nsPerTick / PARITY_TIME_POSES;
		}
	}

	idLib::common->Printf( "simdTest: %d poses of 1 to %d joints, seed %d, in use: %s\n", count, PARITY_MAX_JOINTS, seed, SIMDProcessor->GetName() );
	idLib::common->Printf( "%-12s %-30s %10s %20s %s\n", "mode", "kernel", "max error", "other bits", va( "ns for %d joints", PARITY_TIME_JOINTS ) );

	bool passed = true;
	for( int mode = 0; mode < numModes; mode++ )
	{
		for( int kernel = 0; kernel < NUM_PARITY_KERNELS; kernel++ )
		{
			const bool kernelPassed = ( numOtherBits[mode][kernel] == 0 );
			passed &= kernelPassed;
			idLib::common->Printf( "%-12s %-30s %10.2e %9d/%-10d %6.0f %5.1fX %s\n", modes[mode]->GetName(), parityKernelNames[kernel],
								   worst[mode][kernel], numOtherBits[mode][kernel], numValues[kernel], nsPerCall[mode][kernel],
								   nsPerCall[0][kernel] / Max( nsPerCall[mode][kernel], 0.001 ), kernelPassed ? "pass" : S_COLOR_RED "FAIL" S_COLOR_DEFAULT );
		}
	}
	idLib::common->Printf( "simdTest: %s\n", passed ? "passed, every bit equal" : S_COLOR_RED "FAILED" S_COLOR_DEFAULT );
}

#endif // !ID_RETAIL
