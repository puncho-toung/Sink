// Real-time 960-point PFFFT 1st-order Ambisonic (ACN/SN3D) to binaural ear decoder (CIPIC-124).
// Compiles without precompiled.h, /fp:precise / -ffp-contract=off.
#include "snd_fielddecode.h"
#include "../libs/pffft/pffft.h"
#include <math.h>
#include <string.h>

static inline float SndField_Bound( double v )
{
	if( !isfinite( v ) )
	{
		return 0.0f;
	}
	if( v > 1.0e12 ) { return 1.0e12f; }
	if( v < -1.0e12 ) { return -1.0e12f; }
	return ( float )v;
}

idSoundFieldDecode::idSoundFieldDecode()
	: setup( NULL ), arena( NULL ), spectra( NULL ), busSpec( NULL ), accum( NULL ),
	  window( NULL ), timeOut( NULL ), work( NULL ), headWeight( 0.0f ), rawTailFrames( 0 ), ownsArena( false ), ready( false )
{
	memset( history, 0, sizeof( history ) );
	memset( Q, 0, sizeof( Q ) );
}

idSoundFieldDecode::~idSoundFieldDecode()
{
	Shutdown();
}

bool idSoundFieldDecode::Init( float* externalArena )
{
	if( ready )
	{
		return true;
	}
	Shutdown();

	float taps[SND_HRTF_EARS][SND_HRTF_CHANNELS][SND_HRTF_FIELD_TAPS];
	if( !SndHrtf_BuildField( taps, Q ) )
	{
		return false;
	}

	setup = pffft_new_setup( SND_FIELD_FFT, PFFFT_REAL );
	if( setup == NULL )
	{
		return false;
	}

	// Single aligned arena: 8 HRTF spectra + 4 bus spectra + 2 accumulators + window + timeOut + work = 17 x 768 floats (~52 KB).
	const size_t totalFloats = ( size_t )SND_FIELD_ARENA_FLOATS;
	if( externalArena != NULL && ( ( ( uintptr_t )externalArena ) & 15 ) == 0 )
	{
		arena = externalArena;
		ownsArena = false;
	}
	else
	{
		arena = ( float* )pffft_aligned_malloc( totalFloats * sizeof( float ) );
		if( arena == NULL )
		{
			Shutdown();
			return false;
		}
		ownsArena = true;
	}
	memset( arena, 0, totalFloats * sizeof( float ) );

	spectra = arena;
	busSpec = spectra + 8 * SND_FIELD_FFT;
	accum   = busSpec + 4 * SND_FIELD_FFT;
	window  = accum + 2 * SND_FIELD_FFT;
	timeOut = window + SND_FIELD_FFT;
	work    = timeOut + SND_FIELD_FFT;

	PFFFT_Setup* s = ( PFFFT_Setup* )setup;
	const float invN = 1.0f / ( float )SND_FIELD_FFT;
	for( int e = 0; e < SND_HRTF_EARS; e++ )
	{
		for( int ch = 0; ch < SND_HRTF_CHANNELS; ch++ )
		{
			memset( window, 0, SND_FIELD_FFT * sizeof( float ) );
			memcpy( window, taps[e][ch], SND_HRTF_FIELD_TAPS * sizeof( float ) );
			float* dst = spectra + ( e * SND_HRTF_CHANNELS + ch ) * SND_FIELD_FFT;
			pffft_transform( s, window, dst, work, PFFFT_FORWARD );
			for( int n = 0; n < SND_FIELD_FFT; n++ )
			{
				dst[n] *= invN;
			}
		}
	}

	memset( history, 0, sizeof( history ) );
	headWeight = 0.0f;
	rawTailFrames = 0;
	ready = true;
	return true;
}

void idSoundFieldDecode::Shutdown()
{
	if( setup != NULL )
	{
		pffft_destroy_setup( ( PFFFT_Setup* )setup );
		setup = NULL;
	}
	if( arena != NULL )
	{
		if( ownsArena )
		{
			pffft_aligned_free( arena );
		}
		arena = NULL;
	}
	ownsArena = false;
	spectra = busSpec = accum = window = timeOut = work = NULL;
	memset( history, 0, sizeof( history ) );
	memset( Q, 0, sizeof( Q ) );
	headWeight = 0.0f;
	rawTailFrames = 0;
	ready = false;
}

void idSoundFieldDecode::Reset()
{
	memset( history, 0, sizeof( history ) );
	headWeight = 0.0f;
	rawTailFrames = 0;
}

int idSoundFieldDecode::Process( const float bus[4][SND_FIELD_BLOCK], bool busActive, bool wantHeadphones, int decodeMode,
								 float* wetLeft, float* wetRight )
{
	const bool allowHead = ready && wantHeadphones && decodeMode == 0;
	const float w0 = headWeight;
	const float targetW = allowHead ? 1.0f : 0.0f;
	const float maxStep = 1.0f / ( float )SND_FIELD_FADE_BLOCKS;
	float w1 = w0;
	if( targetW > w0 )
	{
		w1 = ( w0 + maxStep < targetW ) ? ( w0 + maxStep ) : targetW;
	}
	else if( targetW < w0 )
	{
		w1 = ( w0 - maxStep > targetW ) ? ( w0 - maxStep ) : targetW;
	}
	headWeight = w1;

	const bool headActive = ( w0 > 0.0f || w1 > 0.0f );
	const bool hadTail = ( rawTailFrames > 0 );
	const bool runHrtf = ready && headActive && ( busActive || hadTail );
	const bool runMatrix = busActive && ( w0 < 1.0f || w1 < 1.0f );

	float earOut[2][SND_FIELD_BLOCK];
	if( runHrtf )
	{
		PFFFT_Setup* s = ( PFFFT_Setup* )setup;
		for( int ch = 0; ch < SND_HRTF_CHANNELS; ch++ )
		{
			memcpy( window, history[ch], SND_FIELD_HISTORY * sizeof( float ) );
			if( busActive )
			{
				memcpy( window + SND_FIELD_HISTORY, bus[ch], SND_FIELD_BLOCK * sizeof( float ) );
			}
			else
			{
				memset( window + SND_FIELD_HISTORY, 0, SND_FIELD_BLOCK * sizeof( float ) );
			}
			pffft_transform( s, window, busSpec + ch * SND_FIELD_FFT, work, PFFFT_FORWARD );
		}

		for( int e = 0; e < SND_HRTF_EARS; e++ )
		{
			float* acc = accum + e * SND_FIELD_FFT;
			memset( acc, 0, SND_FIELD_FFT * sizeof( float ) );
			for( int ch = 0; ch < SND_HRTF_CHANNELS; ch++ )
			{
				pffft_zconvolve_accumulate( s, busSpec + ch * SND_FIELD_FFT,
											spectra + ( e * SND_HRTF_CHANNELS + ch ) * SND_FIELD_FFT, acc, 1.0f );
			}
			pffft_transform( s, acc, timeOut, work, PFFFT_BACKWARD );
			memcpy( earOut[e], timeOut + SND_FIELD_HISTORY, SND_FIELD_BLOCK * sizeof( float ) );
		}
	}

	// Always advance the rolling history (even in bypass) so toggling headphones never clicks.
	// F3-08: use preprocessor #if so the dead branch never forms out-of-bounds pointer/size expressions.
	if( busActive || hadTail )
	{
#if SND_FIELD_HISTORY > SND_FIELD_BLOCK
		const int keep = SND_FIELD_HISTORY - SND_FIELD_BLOCK;
		for( int ch = 0; ch < SND_HRTF_CHANNELS; ch++ )
		{
			memmove( history[ch], history[ch] + SND_FIELD_BLOCK, ( size_t )keep * sizeof( float ) );
			if( busActive )
			{
				memcpy( history[ch] + keep, bus[ch], SND_FIELD_BLOCK * sizeof( float ) );
			}
			else
			{
				memset( history[ch] + keep, 0, SND_FIELD_BLOCK * sizeof( float ) );
			}
		}
#else
		const int tailOff = SND_FIELD_BLOCK - SND_FIELD_HISTORY;
		for( int ch = 0; ch < SND_HRTF_CHANNELS; ch++ )
		{
			if( busActive )
			{
				memcpy( history[ch], bus[ch] + tailOff, SND_FIELD_HISTORY * sizeof( float ) );
			}
			else
			{
				memset( history[ch], 0, SND_FIELD_HISTORY * sizeof( float ) );
			}
		}
#endif
	}

	if( busActive )
	{
		rawTailFrames = SND_FIELD_TAIL_FRAMES;
	}
	else if( rawTailFrames > 0 )
	{
		rawTailFrames = ( rawTailFrames > SND_FIELD_BLOCK ) ? ( rawTailFrames - SND_FIELD_BLOCK ) : 0;
	}

	if( runHrtf || runMatrix )
	{
		const double wStep = ( ( double )w1 - ( double )w0 ) / ( double )SND_FIELD_BLOCK;
		for( int n = 0; n < SND_FIELD_BLOCK; n++ )
		{
			const double w = ( n == SND_FIELD_BLOCK - 1 ) ? ( double )w1 : ( double )w0 + ( n + 1 ) * wStep;
			const double mW = 1.0 - w;
			double addL = 0.0, addR = 0.0;
			if( runHrtf )
			{
				addL += w * ( double )earOut[0][n];
				addR += w * ( double )earOut[1][n];
			}
			if( runMatrix )
			{
				if( decodeMode == 0 )
				{
					addL += mW * 0.5 * ( ( double )bus[0][n] + ( double )bus[1][n] );
					addR += mW * 0.5 * ( ( double )bus[0][n] - ( double )bus[1][n] );
				}
				else if( decodeMode == 1 )
				{
					addL += mW * ( double )0.70710678f * ( double )bus[0][n];
				}
			}
			if( decodeMode == 1 )
			{
				wetLeft[n] = SndField_Bound( ( double )wetLeft[n] + addL );
			}
			else
			{
				wetLeft[n] = SndField_Bound( ( double )wetLeft[n] + addL );
				wetRight[n] = SndField_Bound( ( double )wetRight[n] + addR );
			}
		}
	}

	const int emitted = ( runHrtf && ( busActive || hadTail ) ) ? 2 : 0;
	const int remain = ( headActive && rawTailFrames > 0 ) ? 1 : 0;
	return emitted | remain;
}
