/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013 Robert Beckebans
Copyright (C) 1997-2012 Sam Lantinga <slouken@libsdl.org>  (MS ADPCM decoder)
Copyright (c) 2011 Chris Robinson <chris.kcat@gmail.com> (OpenAL helpers)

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
//puncho - C3b-V. Compile with /fp:precise (MSVC), -ffp-contract=off (GCC/Clang).
// No multiply/add contraction; the scalar expression order is the signal law.
#include "snd_voice.h"
#include <stddef.h>
#include <math.h>
#include <string.h>
#include <assert.h>
#if !defined( SND_VOICE_PLAIN ) && ( defined( _M_X64 ) || defined( __x86_64__ ) )
#define SND_VOICE_SSE2 1
#include <emmintrin.h>
#else
#define SND_VOICE_SSE2 0
#endif

bool SndSample_ViewValid( const sndSampleView_t& view )
{
	if ( view.data == NULL || view.numFrames < 0 || view.rate < 1000 || view.rate > 192000 ||
		( view.channels != 1 && view.channels != 2 ) )
	{
		return false;
	}
	if ( view.format == SND_SAMPLE_PCM16 )
	{
		return true;
	}
	if ( view.format != SND_SAMPLE_MSADPCM || view.blockFrames < 4 || view.blockFrames > SND_VOICE_ADPCM_FRAMES )
	{
		return false;
	}
	const int nibbles = ( view.blockFrames - 2 ) * view.channels;
	return ( nibbles & 1 ) == 0 && view.blockBytes == 7 * view.channels + nibbles / 2 &&
		view.numFrames % view.blockFrames == 0;
}

struct sndAdpcmState_t
{
	short			coef1, coef2;
	unsigned short	iDelta;
	short			iSamp1, iSamp2;
};

// The arithmetic from AL_SoundSample.cpp, including both signed divisions and
// the unsigned delta truncation. Only the engine integer type names changed.
static int SndAdpcm_Nibble( sndAdpcmState_t* state, signed char nybble )
{
	const int max_audioval = ( ( 1 << ( 16 - 1 ) ) - 1 );
	const int min_audioval = -( 1 << ( 16 - 1 ) );
	static const int adaptive[] =
	{
		230, 230, 230, 230, 307, 409, 512, 614,
		768, 614, 512, 409, 307, 230, 230, 230
	};

	int new_sample, delta;

	new_sample = ( ( state->iSamp1 * state->coef1 ) +
				   ( state->iSamp2 * state->coef2 ) ) / 256;

	if( nybble & 0x08 )
	{
		new_sample += state->iDelta * ( nybble - 0x10 );
	}
	else
	{
		new_sample += state->iDelta * nybble;
	}

	if( new_sample < min_audioval )
	{
		new_sample = min_audioval;
	}
	else if( new_sample > max_audioval )
	{
		new_sample = max_audioval;
	}

	delta = ( ( int ) state->iDelta * adaptive[nybble] ) / 256;
	if( delta < 16 )
	{
		delta = 16;
	}

	state->iDelta = ( unsigned short ) delta;
	state->iSamp2 = state->iSamp1;
	state->iSamp1 = ( short ) new_sample;

	return ( new_sample );
}

template< int channels > static int SndAdpcm_DecodeChannels( const sndSampleView_t& view, int block, short* out )
{
	const unsigned char* encoded = view.data + (size_t)block * view.blockBytes;
	sndAdpcmState_t states[2] = {};
	for ( int c = 0; c < channels; c++ )
	{
		const int predictor = *encoded > 6 ? 6 : *encoded;
		encoded++;
		states[c].coef1 = view.coef[predictor][0];
		states[c].coef2 = view.coef[predictor][1];
	}
	for ( int c = 0; c < channels; c++ )
	{
		states[c].iDelta = (unsigned short)( encoded[0] | ( encoded[1] << 8 ) );
		encoded += 2;
	}
	for ( int c = 0; c < channels; c++ )
	{
		states[c].iSamp1 = (short)( encoded[0] | ( encoded[1] << 8 ) );
		encoded += 2;
	}
	for ( int c = 0; c < channels; c++ )
	{
		states[c].iSamp2 = (short)( encoded[0] | ( encoded[1] << 8 ) );
		encoded += 2;
	}
	for ( int c = 0; c < channels; c++ )
	{
		*out++ = states[c].iSamp2;
	}
	for ( int c = 0; c < channels; c++ )
	{
		*out++ = states[c].iSamp1;
	}
	for ( int remaining = ( view.blockFrames - 2 ) * channels; remaining > 0; remaining -= 2 )
	{
		*out++ = (short)SndAdpcm_Nibble( &states[0], (signed char)( *encoded >> 4 ) );
		*out++ = (short)SndAdpcm_Nibble( &states[channels - 1], (signed char)( *encoded & 15 ) );
		encoded++;
	}
	return view.blockFrames;
}

int SndAdpcm_DecodeBlock( const sndSampleView_t& view, int block, short* out )
{
	return view.channels == 1 ? SndAdpcm_DecodeChannels< 1 >( view, block, out ) : SndAdpcm_DecodeChannels< 2 >( view, block, out );
}

static float SndVoice_Coef( float value )
{
	return !isfinite( value ) || value < 0.0f || value > 1.0f ? 1.0f : value;
}

static uint64_t SndVoice_Step( float pitch, int rate )
{
	if ( !isfinite( pitch ) || pitch <= 0.0f )
	{
		pitch = 1.0f;
	}
	double step = (double)pitch * (double)rate / 44100.0;
	step = step < 1.0 / 64.0 ? 1.0 / 64.0 : ( step > 8.0 ? 8.0 : step );
	return (uint64_t)( step * 4294967296.0 + 0.5 );
}

void SndVoice_Start( sndVoiceState_t& state, const sndVoiceCmd_t& cmd )
{
	memset( &state, 0, sizeof( state ) );
	state.generation = cmd.generation;
	state.active = true;
	state.edgeIn = true;
	state.cacheBlock = -1;
	state.filterCoef = SndVoice_Coef( cmd.filterCoef );
	const bool loop = SndVoice_HasLoop( cmd );
	assert( cmd.startFrame >= 0 );
	state.inLoop = cmd.startInLoop != 0 && loop;
	state.position = (uint64_t)cmd.startFrame << 32;
	if ( !state.inLoop && loop && cmd.startFrame >= cmd.leadin.numFrames )
	{
		state.position -= (uint64_t)cmd.leadin.numFrames << 32;
		state.inLoop = true;
	}
	if ( state.inLoop )
	{
		state.position %= (uint64_t)cmd.loop.numFrames << 32;
	}
	state.readerInLoop = state.inLoop;
	state.readerFrame = (int)( state.position >> 32 ) - 1;
	if ( !loop && cmd.startFrame >= cmd.leadin.numFrames )
	{
		state.active = false;
		state.ended = true;
	}
}

// At most one rate change occurs in a block. Positions here are unwrapped,
// relative to its first whole source frame; the state stays sample-relative.
struct sndVoiceSpan_t
{
	uint64_t position;
	uint64_t step;
	int first;
	int count;
};

struct sndVoicePlan_t
{
	sndVoiceSpan_t spans[2];
	int numSpans;
	int count;
	int next;
	int live;
};

static void SndVoice_Plan( sndVoiceState_t& state, const sndVoiceCmd_t& cmd, sndVoicePlan_t& plan )
{
	const bool loop = SndVoice_HasLoop( cmd );
	const sndSampleView_t& sample = state.inLoop ? cmd.loop : cmd.leadin;
	const uint64_t step = SndVoice_Step( cmd.pitch, sample.rate );
	const uint64_t end = (uint64_t)sample.numFrames << 32;
	const uint64_t fraction = (uint32_t)state.position;
	plan.numSpans = 1;
	plan.live = SND_VOICE_BLOCK;
	plan.spans[0].position = fraction;
	plan.spans[0].step = step;
	plan.spans[0].first = 0;
	plan.spans[0].count = SND_VOICE_BLOCK;
	if ( !state.inLoop )
	{
		const uint64_t beforeEnd = state.position >= end ? 0 : ( end - state.position + step - 1 ) / step;
		if ( beforeEnd < SND_VOICE_BLOCK )
		{
			if ( loop )
			{
				plan.spans[0].count = (int)beforeEnd;
				plan.numSpans = 2;
				plan.spans[1].position = fraction + beforeEnd * step;
				plan.spans[1].step = SndVoice_Step( cmd.pitch, cmd.loop.rate );
				plan.spans[1].first = (int)beforeEnd;
				plan.spans[1].count = SND_VOICE_BLOCK - (int)beforeEnd;
			}
			else
			{
				plan.live = (int)beforeEnd;
				state.ended = true;
				state.active = false;
			}
		}
	}
	const sndVoiceSpan_t& tail = plan.spans[plan.numSpans - 1];
	const uint64_t next = tail.position + tail.step * tail.count;
	const uint64_t last = next - tail.step;
	plan.next = (int)( next >> 32 );
	plan.count = (int)( last >> 32 ) + 4;
	if ( plan.count < plan.next + 1 )
	{
		plan.count = plan.next + 1;
	}
	assert( plan.count <= SND_VOICE_FETCH_FRAMES );
	state.position += next - fraction;
	if ( !state.inLoop && loop && state.position >= end )
	{
		state.position -= end;
		state.inLoop = true;
	}
	if ( state.inLoop )
	{
		state.position %= (uint64_t)cmd.loop.numFrames << 32;
	}
}

static void SndVoice_Convert( const short* input, int channels, int count, float* left, float* right )
{
	int n = 0;
#if SND_VOICE_SSE2
	const __m128 scale = _mm_set1_ps( 1.0f / 32768.0f );
	if ( channels == 1 )
	{
		for ( ; n + 8 <= count; n += 8 )
		{
			const __m128i x = _mm_loadu_si128( (const __m128i*)( input + n ) );
			const __m128i sign = _mm_srai_epi16( x, 15 );
			_mm_storeu_ps( left + n, _mm_mul_ps( _mm_cvtepi32_ps( _mm_unpacklo_epi16( x, sign ) ), scale ) );
			_mm_storeu_ps( left + n + 4, _mm_mul_ps( _mm_cvtepi32_ps( _mm_unpackhi_epi16( x, sign ) ), scale ) );
		}
	}
	else
	{
		for ( ; n + 4 <= count; n += 4 )
		{
			const __m128i x = _mm_loadu_si128( (const __m128i*)( input + 2 * n ) );
			_mm_storeu_ps( left + n, _mm_mul_ps( _mm_cvtepi32_ps( _mm_srai_epi32( _mm_slli_epi32( x, 16 ), 16 ) ), scale ) );
			_mm_storeu_ps( right + n, _mm_mul_ps( _mm_cvtepi32_ps( _mm_srai_epi32( x, 16 ) ), scale ) );
		}
	}
#endif
	if ( channels == 1 )
	{
		for ( ; n < count; n++ )
		{
			left[n] = input[n] * ( 1.0f / 32768.0f );
		}
	}
	else
	{
		for ( ; n < count; n++ )
		{
			left[n] = input[n * 2] * ( 1.0f / 32768.0f );
			right[n] = input[n * 2 + 1] * ( 1.0f / 32768.0f );
		}
	}
}

static void SndVoice_Read( sndVoiceState_t& state, const sndVoiceCmd_t& cmd, const sndVoicePlan_t& plan, float* fetch )
{
	const int channels = cmd.leadin.channels;
	for ( int c = 0; c < channels; c++ )
	{
		memcpy( fetch + c * SND_VOICE_FETCH_FRAMES, state.carry[c], state.carryCount * sizeof( float ) );
	}
	int at = state.carryCount;
	while ( at < plan.count )
	{
		const sndSampleView_t& sample = state.readerInLoop ? cmd.loop : cmd.leadin;
		if ( state.readerFrame >= sample.numFrames || sample.numFrames == 0 )
		{
			if ( SndVoice_HasLoop( cmd ) )
			{
				state.readerFrame = 0;
				state.readerInLoop = true;
				state.cacheBlock = -1;
				continue;
			}
			for ( int c = 0; c < channels; c++ )
			{
				memset( fetch + c * SND_VOICE_FETCH_FRAMES + at, 0, ( plan.count - at ) * sizeof( float ) );
			}
			break;
		}
		const int frame = state.readerFrame < 0 ? 0 : state.readerFrame;
		int count = sample.numFrames - frame;
		if ( count > plan.count - at )
		{
			count = plan.count - at;
		}
		if ( state.readerFrame < 0 )
		{
			count = 1;
		}
		const short* input;
		if ( sample.format == SND_SAMPLE_MSADPCM )
		{
			const int block = frame / sample.blockFrames;
			const int offset = frame % sample.blockFrames;
			if ( count > sample.blockFrames - offset )
			{
				count = sample.blockFrames - offset;
			}
			if ( state.cacheBlock != block )
			{
				SndAdpcm_DecodeBlock( sample, block, state.decoded );
				state.cacheBlock = block;
			}
			input = state.decoded + offset * channels;
		}
		else
		{
			input = (const short*)sample.data + (size_t)frame * channels;
		}
		SndVoice_Convert( input, channels, count, fetch + at, fetch + SND_VOICE_FETCH_FRAMES + at );
		state.readerFrame += count;
		at += count;
	}
	state.carryCount = plan.count - plan.next;
	assert( state.carryCount >= 1 && state.carryCount <= 4 );
	for ( int c = 0; c < channels; c++ )
	{
		memcpy( state.carry[c], fetch + c * SND_VOICE_FETCH_FRAMES + plan.next, state.carryCount * sizeof( float ) );
	}
}

static void SndVoice_Cubic( const sndVoicePlan_t& plan, int channels, const float* fetch, float* scratch )
{
	for ( int c = 0; c < channels; c++ )
	{
		const float* input = fetch + c * SND_VOICE_FETCH_FRAMES;
		float* output = scratch + c * SND_VOICE_BLOCK;
		for ( int s = 0; s < plan.numSpans; s++ )
		{
			const sndVoiceSpan_t& span = plan.spans[s];
			uint64_t position = span.position;
			const int end = span.first + span.count < plan.live ? span.first + span.count : plan.live;
			int n = span.first;
			if ( span.step == UINT64_C( 4294967296 ) && (uint32_t)position == 0 )
			{
				if ( end > n )
				{
					memcpy( output + n, input + ( position >> 32 ) + 1, ( end - n ) * sizeof( float ) );
				}
				continue;
			}
#if SND_VOICE_SSE2
			const __m128 half = _mm_set1_ps( 0.5f ), two = _mm_set1_ps( 2.0f ), three = _mm_set1_ps( 3.0f );
			const __m128 four = _mm_set1_ps( 4.0f ), five = _mm_set1_ps( 5.0f );
			for ( ; n + 4 <= end; n += 4, position += span.step * 4 )
			{
				const uint64_t q0 = position, q1 = q0 + span.step, q2 = q1 + span.step, q3 = q2 + span.step;
				const __m128 t = _mm_mul_ps( _mm_cvtepi32_ps( _mm_setr_epi32( (uint32_t)q0 >> 8, (uint32_t)q1 >> 8,
					(uint32_t)q2 >> 8, (uint32_t)q3 >> 8 ) ), _mm_set1_ps( 1.0f / 16777216.0f ) );
				__m128 a = _mm_loadu_ps( input + ( q0 >> 32 ) ), b = _mm_loadu_ps( input + ( q1 >> 32 ) );
				__m128 d = _mm_loadu_ps( input + ( q3 >> 32 ) ), cc = _mm_loadu_ps( input + ( q2 >> 32 ) );
				_MM_TRANSPOSE4_PS( a, b, cc, d );
				const __m128 inner = _mm_sub_ps( _mm_add_ps( _mm_mul_ps( three, _mm_sub_ps( b, cc ) ), d ), a );
				const __m128 middle = _mm_add_ps( _mm_sub_ps( _mm_add_ps( _mm_sub_ps( _mm_mul_ps( two, a ), _mm_mul_ps( five, b ) ),
					_mm_mul_ps( four, cc ) ), d ), _mm_mul_ps( t, inner ) );
				const __m128 x = _mm_add_ps( b, _mm_mul_ps( _mm_mul_ps( half, t ), _mm_add_ps( _mm_sub_ps( cc, a ), _mm_mul_ps( t, middle ) ) ) );
				_mm_storeu_ps( output + n, x );
			}
#endif
			// Scalar twin and tail: every bracket is also a rounding point above.
			for ( ; n < end; n++, position += span.step )
			{
				const int i = (int)( position >> 32 );
				const float t = (float)( (uint32_t)position >> 8 ) * ( 1.0f / 16777216.0f );
				const float p0 = input[i], p1 = input[i + 1], p2 = input[i + 2], p3 = input[i + 3];
				output[n] = p1 + 0.5f * t * ( p2 - p0 + t * ( 2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * ( 3.0f * ( p1 - p2 ) + p3 - p0 ) ) );
			}
		}
		memset( output + plan.live, 0, ( SND_VOICE_BLOCK - plan.live ) * sizeof( float ) );
	}
}

static void SndVoice_Filter( sndVoiceState_t& state, float target, int channels, int live, float* scratch )
{
	const float before = state.filterCoef;
	const float delta = ( target - before ) / 441.0f;
	for ( int c = 0; c < channels; c++ )
	{
		float* row = scratch + c * SND_VOICE_BLOCK;
		if ( before == 1.0f && target == 1.0f )
		{
			state.z[c] = row[SND_VOICE_BLOCK - 1];
			continue;
		}
		float z = state.z[c];
		for ( int n = 0; n < live; n++ )
		{
			const float coef = n == SND_VOICE_BLOCK - 1 ? target : before + (float)( n + 1 ) * delta;
			z += coef * ( row[n] - z );
			row[n] = z;
		}
		state.z[c] = z;
	}
	state.filterCoef = target;
}

#if defined( USE_SOUND_MIXER )
//puncho start - CR3 r3 (AXCR-P-9, DR-779): the dry's one-pole with the coupled send's own pole (snd_voice.h, RenderTap's pole).
// Both filtering: the pole's chain in the loop of the dry's first channel, then the second channel as SndVoice_Filter runs it;
// each chain keeps its own expressions in its own order, so the rows are build 182's SndVoice_Filter and SndVoice_CoupledPole
// bit for bit. Either chain open at both ends: each on its own as there (an open pole's row is the tap)
static void SndVoice_FilterPole( sndVoiceState_t& state, float target, int channels, int live, float* scratch, float poleTarget,
	const float* tap, float* pole )
{
	const float before = state.filterCoef, poleBefore = state.coupledFilterCoef;
	state.coupledFilterCoef = poleTarget;
	memcpy( pole + live, tap + live, ( SND_VOICE_BLOCK - live ) * sizeof( float ) );	// past the live frames: the tap's zeros
	if ( poleBefore == 1.0f && poleTarget == 1.0f )
	{
		memcpy( pole, tap, live * sizeof( float ) );
		state.coupledZ = tap[SND_VOICE_BLOCK - 1];
		SndVoice_Filter( state, target, channels, live, scratch );
		return;
	}
	const float poleDelta = ( poleTarget - poleBefore ) / 441.0f;
	float poleZ = state.coupledZ;
	if ( before == 1.0f && target == 1.0f )
	{
		for ( int n = 0; n < live; n++ )
		{
			const float poleCoef = n == SND_VOICE_BLOCK - 1 ? poleTarget : poleBefore + (float)( n + 1 ) * poleDelta;
			poleZ += poleCoef * ( tap[n] - poleZ );
			pole[n] = poleZ;
		}
		state.coupledZ = poleZ;
		SndVoice_Filter( state, target, channels, live, scratch );
		return;
	}
	const float delta = ( target - before ) / 441.0f;
	float z = state.z[0];
	for ( int n = 0; n < live; n++ )
	{
		const float coef = n == SND_VOICE_BLOCK - 1 ? target : before + (float)( n + 1 ) * delta;
		const float poleCoef = n == SND_VOICE_BLOCK - 1 ? poleTarget : poleBefore + (float)( n + 1 ) * poleDelta;
		z += coef * ( scratch[n] - z );
		poleZ += poleCoef * ( tap[n] - poleZ );
		scratch[n] = z;
		pole[n] = poleZ;
	}
	state.z[0] = z;
	state.coupledZ = poleZ;
	if ( channels == 2 )
	{
		float* right = scratch + SND_VOICE_BLOCK;
		float zr = state.z[1];
		for ( int n = 0; n < live; n++ )
		{
			const float coef = n == SND_VOICE_BLOCK - 1 ? target : before + (float)( n + 1 ) * delta;
			zr += coef * ( right[n] - zr );
			right[n] = zr;
		}
		state.z[1] = zr;
	}
	state.filterCoef = target;
}
//puncho end
#endif

static float SndVoice_Measure( const float* scratch, int channels )
{
	float sum = 0.0f;
	for ( int n = 0; n < SND_VOICE_BLOCK * channels; n++ )
	{
		sum += scratch[n] * scratch[n];
	}
	return sum / (float)( SND_VOICE_BLOCK * channels );
}

//puncho - R2a (R-R2-5): Render's steps; the tap is the mono sum between the resampler and the one-pole.
float SndVoice_RenderTap( sndVoiceState_t& state, const sndVoiceCmd_t& cmd, float* fetch, float* scratch, float* tap SND_VOICE_POLE_ROW )
{
#if defined( USE_SOUND_MIXER )
	//puncho start - CR3 r3 (AXCR-P-9, DR-779): the pole's target (the command's, else the one last applied, its send ramping
	// out), and its start where the last block did not apply it: round 2's SndVoice_CoupledPole's rules, moved here
	assert( pole == NULL || tap != NULL );
	float poleTarget = 1.0f;
	if ( pole != NULL )
	{
		poleTarget = cmd.coupledPole != 0 ? SndVoice_Coef( cmd.coupledFilterCoef ) : state.coupledFilterCoef;
		if ( state.coupledPole == 0 )
		{
			state.coupledZ = 0.0f;
			state.coupledFilterCoef = poleTarget;
		}
	}
	//puncho end
#endif
	if ( state.inLoop && !SndVoice_HasLoop( cmd ) )
	{
		state.ended = true;
		state.active = false;
	}
	if ( !state.active || state.ended )
	{
		memset( scratch, 0, cmd.leadin.channels * SND_VOICE_BLOCK * sizeof( float ) );
		if ( tap != NULL )
		{
			memset( tap, 0, SND_VOICE_BLOCK * sizeof( float ) );	// SR2ab-9: a tap is never left stale
		}
#if defined( USE_SOUND_MIXER )
		state.liveFrames = 0;	//puncho - DL6 (R-DL-11): nothing played, no end ahead
		state.eofFrames = -1;
		if ( pole != NULL )
		{
			//puncho - CR3 r3 (AXCR-P-9): the pole's row zero as the tap; its state as round 2's pass left it over no live frame
			memset( pole, 0, SND_VOICE_BLOCK * sizeof( float ) );
			state.coupledZ = state.coupledFilterCoef == 1.0f && poleTarget == 1.0f ? 0.0f : state.coupledZ;
			state.coupledFilterCoef = poleTarget;
		}
#endif
		return 0.0f;
	}
	sndVoicePlan_t plan;
#if defined( USE_SOUND_MIXER )
	//puncho - DL6 (R-DL-11): the end of file ahead in output frames at this block's pitch, counted as Plan counts it
	state.eofFrames = -1;
	if ( !state.inLoop && !SndVoice_HasLoop( cmd ) )
	{
		const uint64_t step = SndVoice_Step( cmd.pitch, cmd.leadin.rate );
		const uint64_t end = (uint64_t)cmd.leadin.numFrames << 32;
		const uint64_t ahead = state.position >= end ? 0 : ( end - state.position + step - 1 ) / step;
		state.eofFrames = ahead > 0x7fffffff ? 0x7fffffff : (int)ahead;
	}
#endif
	SndVoice_Plan( state, cmd, plan );
#if defined( USE_SOUND_MIXER )
	state.liveFrames = plan.live;	//puncho - DL6 (R-DL-11)
#endif
	SndVoice_Read( state, cmd, plan, fetch );
	SndVoice_Cubic( plan, cmd.leadin.channels, fetch, scratch );
	if ( tap != NULL )
	{
		// The send's own mono sum (SndVoice_Add), so a tapped and an untapped send differ only by the one-pole.
		const float* right = cmd.leadin.channels == 2 ? scratch + SND_VOICE_BLOCK : NULL;
		for ( int n = 0; n < SND_VOICE_BLOCK; n++ )
		{
			tap[n] = right == NULL ? scratch[n] : 0.5f * ( scratch[n] + right[n] );
		}
	}
#if defined( USE_SOUND_MIXER )
	if ( pole != NULL )
	{
		//puncho - CR3 r3 (AXCR-P-9, DR-779): the dry's one-pole and the coupled send's own pole, in one loop where both filter
		SndVoice_FilterPole( state, SndVoice_Coef( cmd.filterCoef ), cmd.leadin.channels, plan.live, scratch, poleTarget, tap, pole );
		return SndVoice_Measure( scratch, cmd.leadin.channels );
	}
#endif
	SndVoice_Filter( state, SndVoice_Coef( cmd.filterCoef ), cmd.leadin.channels, plan.live, scratch );
	return SndVoice_Measure( scratch, cmd.leadin.channels );
}

float SndVoice_Render( sndVoiceState_t& state, const sndVoiceCmd_t& cmd, float* fetch, float* scratch )
{
	return SndVoice_RenderTap( state, cmd, fetch, scratch, NULL SND_VOICE_POLE_ARG( NULL ) );	//puncho - CR3 r3: no pole
}

// The same ramp operates on one dry channel or the send's mono sum.
static void SndVoice_Add( const float* left, const float* right, float* row, float before, float target, bool edgeIn, bool last )
{
	if ( last )
	{
		target = 0.0f;
	}
	if ( edgeIn )
	{
		before = 0.0f;
	}
	if ( before == 0.0f && target == 0.0f )
	{
		return;
	}
	const float delta = ( target - before ) / 441.0f;
	const int count = last ? SND_VOICE_EDGE_FRAMES : SND_VOICE_BLOCK;
	int n = 0;
#if SND_VOICE_SSE2
	// Edges keep their division form in the scalar twin below. They are rare;
	// steady blocks vectorize without changing the final frame's explicit target.
	if ( !last && !edgeIn )
	{
		const __m128 start = _mm_set1_ps( before ), change = _mm_set1_ps( delta );
		const __m128 finish = _mm_set1_ps( target );
		__m128 at = _mm_setr_ps( 1, 2, 3, 4 );
		for ( ; n + 4 < count; n += 4, at = _mm_add_ps( at, _mm_set1_ps( 4 ) ) )
		{
			const __m128 gain = before == target ? finish : _mm_add_ps( start, _mm_mul_ps( at, change ) );
			__m128 sample = _mm_loadu_ps( left + n );
			if ( right != NULL )
			{
				sample = _mm_mul_ps( _mm_set1_ps( 0.5f ), _mm_add_ps( sample, _mm_loadu_ps( right + n ) ) );
			}
			_mm_storeu_ps( row + n, _mm_add_ps( _mm_loadu_ps( row + n ), _mm_mul_ps( sample, gain ) ) );
		}
	}
#endif
	for ( ; n < count; n++ )
	{
		float gain;
#if SND_VOICE_EDGE_FRAMES > 0
		if ( last )
		{
			gain = before * ( (float)( SND_VOICE_EDGE_FRAMES - 1 - n ) / (float)SND_VOICE_EDGE_FRAMES );
		}
		else if ( edgeIn && n < SND_VOICE_EDGE_FRAMES )
		{
			gain = target * ( (float)( n + 1 ) / (float)SND_VOICE_EDGE_FRAMES );
		}
		else
#endif
		if ( edgeIn || before == target || n == SND_VOICE_BLOCK - 1 )
		{
			gain = target;
		}
		else
		{
			gain = before + (float)( n + 1 ) * delta;
		}
		const float sample = right == NULL ? left[n] : 0.5f * ( left[n] + right[n] );
		row[n] += sample * gain;
	}
}

//puncho start - TE4r1: AXTE4P-1: SndVoice_Add on two rows at once (a weighted voice's early send and its echo send: one
// path, two gains), the sample read once a frame and each row's gain and sum in SndVoice_Add's own expressions, so each row
// gets exactly the bits its own call would give. A row NULL, or with both its gains 0 after the edges, is left out
static void SndVoice_Add2( const float* left, const float* right, float* row0, float before0, float target0, float* row1,
	float before1, float target1, bool edgeIn, bool last )
{
	if ( last )
	{
		target0 = 0.0f;
		target1 = 0.0f;
	}
	if ( edgeIn )
	{
		before0 = 0.0f;
		before1 = 0.0f;
	}
	const bool use0 = row0 != NULL && ( before0 != 0.0f || target0 != 0.0f );
	const bool use1 = row1 != NULL && ( before1 != 0.0f || target1 != 0.0f );
	if ( !use0 || !use1 )
	{
		if ( use0 )
		{
			SndVoice_Add( left, right, row0, before0, target0, edgeIn, last );
		}
		if ( use1 )
		{
			SndVoice_Add( left, right, row1, before1, target1, edgeIn, last );
		}
		return;
	}
	const float delta0 = ( target0 - before0 ) / 441.0f;
	const float delta1 = ( target1 - before1 ) / 441.0f;
	const int count = last ? SND_VOICE_EDGE_FRAMES : SND_VOICE_BLOCK;
	int n = 0;
#if SND_VOICE_SSE2
	if ( !last && !edgeIn )
	{
		const __m128 start0 = _mm_set1_ps( before0 ), change0 = _mm_set1_ps( delta0 ), finish0 = _mm_set1_ps( target0 );
		const __m128 start1 = _mm_set1_ps( before1 ), change1 = _mm_set1_ps( delta1 ), finish1 = _mm_set1_ps( target1 );
		__m128 at = _mm_setr_ps( 1, 2, 3, 4 );
		for ( ; n + 4 < count; n += 4, at = _mm_add_ps( at, _mm_set1_ps( 4 ) ) )
		{
			const __m128 gain0 = before0 == target0 ? finish0 : _mm_add_ps( start0, _mm_mul_ps( at, change0 ) );
			const __m128 gain1 = before1 == target1 ? finish1 : _mm_add_ps( start1, _mm_mul_ps( at, change1 ) );
			__m128 sample = _mm_loadu_ps( left + n );
			if ( right != NULL )
			{
				sample = _mm_mul_ps( _mm_set1_ps( 0.5f ), _mm_add_ps( sample, _mm_loadu_ps( right + n ) ) );
			}
			_mm_storeu_ps( row0 + n, _mm_add_ps( _mm_loadu_ps( row0 + n ), _mm_mul_ps( sample, gain0 ) ) );
			_mm_storeu_ps( row1 + n, _mm_add_ps( _mm_loadu_ps( row1 + n ), _mm_mul_ps( sample, gain1 ) ) );
		}
	}
#endif
	for ( ; n < count; n++ )
	{
		float gain0, gain1;
#if SND_VOICE_EDGE_FRAMES > 0
		if ( last )
		{
			gain0 = before0 * ( (float)( SND_VOICE_EDGE_FRAMES - 1 - n ) / (float)SND_VOICE_EDGE_FRAMES );
			gain1 = before1 * ( (float)( SND_VOICE_EDGE_FRAMES - 1 - n ) / (float)SND_VOICE_EDGE_FRAMES );
		}
		else if ( edgeIn && n < SND_VOICE_EDGE_FRAMES )
		{
			gain0 = target0 * ( (float)( n + 1 ) / (float)SND_VOICE_EDGE_FRAMES );
			gain1 = target1 * ( (float)( n + 1 ) / (float)SND_VOICE_EDGE_FRAMES );
		}
		else
#endif
		{
			gain0 = edgeIn || before0 == target0 || n == SND_VOICE_BLOCK - 1 ? target0 : before0 + (float)( n + 1 ) * delta0;
			gain1 = edgeIn || before1 == target1 || n == SND_VOICE_BLOCK - 1 ? target1 : before1 + (float)( n + 1 ) * delta1;
		}
		const float sample = right == NULL ? left[n] : 0.5f * ( left[n] + right[n] );
		row0[n] += sample * gain0;
		row1[n] += sample * gain1;
	}
}
//puncho end

#if defined( USE_SOUND_MIXER )
//puncho - DL6 (R-DL-11): an energy-law stop's or pause's last block: one channel or the send's mono sum from the applied
// gain to an exact 0 over the release's frames, frame 0 at the applied gain; a stock last block keeps its edge
static void SndVoice_AddRelease( const float* left, const float* right, float* row, float before )
{
	if ( before == 0.0f )
	{
		return;
	}
	for ( int n = 0; n < SND_VOICE_RELEASE_FRAMES; n++ )
	{
		const float sample = right == NULL ? left[n] : 0.5f * ( left[n] + right[n] );
		row[n] += sample * ( before * SndVoice_ReleaseGain( (float)n ) );
	}
}

float SndVoice_EndWindow( sndVoiceState_t& state, int channels, float* scratch, float* tap, bool* join, float* pole )
{
	static_assert( 2 * SND_VOICE_RELEASE_FRAMES <= SND_VOICE_BLOCK, "DL6: a tiny end and its join fit one block" );
	*join = false;
	const int live = state.liveFrames, ahead = state.eofFrames;
	if ( ahead < 0 || ( !state.lawRelease && !state.eofOn ) )
	{
		return 1.0f;
	}
	//puncho - DL6 r2 (AXDL6-3): the window's position k at frame n is k0 + n + 1, one step an output frame whatever the
	// pitch, so it reaches zeroAt at the end of file when it begins zeroAt + 1 frames before it, and a slowed window
	// still ends in its 132 frames (the voice then runs on at 0); round 1's rates spread over the frames to the end
	const float zeroAt = (float)( SND_VOICE_RELEASE_FRAMES - 1 );
	float k0;
	if ( state.eofOn )
	{
		k0 = state.eofK;
	}
	else
	{
		// AXDL6-5: an end beyond this block and a release begins nothing here, so the count (held to INT_MAX) is never
		// widened or rounded below. AXDL6-2, -3: one nearer than a whole window (a tiny end, a late law or pitch, at
		// no live frame too), or a start's or resume's end within a release (its attack kept), plays as rendered: then
		// the join at level 1
		if ( ahead >= SND_VOICE_BLOCK + SND_VOICE_RELEASE_FRAMES )
		{
			return 1.0f;
		}
		if ( ahead < SND_VOICE_RELEASE_FRAMES - 2 || ( state.edgeIn && ahead < SND_VOICE_RELEASE_FRAMES ) )
		{
			*join = true;
			return 1.0f;
		}
		k0 = zeroAt - (float)( ahead + 1 );
		if ( k0 + (float)live <= 0.0f )
		{
			return 1.0f;
		}
	}
	float gain = SndVoice_ReleaseGain( k0 );	// the level at the last frame played, where none plays here
	for ( int n = 0; n < live; n++ )
	{
		const float k = k0 + (float)( n + 1 );
		if ( k <= 0.0f )
		{
			gain = 1.0f;
			continue;
		}
		gain = SndVoice_ReleaseGain( k );
		for ( int c = 0; c < channels; c++ )
		{
			scratch[c * SND_VOICE_BLOCK + n] *= gain;
		}
		if ( tap != NULL )
		{
			tap[n] *= gain;
		}
		if ( pole != NULL )
		{
			pole[n] *= gain;	//puncho - CR3 r2 (AXCR-O-6): the coupled send's own pole's row, as the tap
		}
	}
	state.eofOn = 1;
	state.eofK = k0 + (float)live < zeroAt ? k0 + (float)live : zeroAt;
	// The end of file in this block before the window's end: the frames played to their last level, then the join
	*join = ahead < SND_VOICE_BLOCK && k0 + (float)( ahead + 1 ) < zeroAt;
	return gain;
}

//puncho - CR3 r3 (AXCR-P-9, DR-779): round 2's SndVoice_CoupledPole stood here; its pole is SndVoice_FilterPole's (above)

//puncho - DL6 r2 (AXDL6-2, -3): the gain SndVoice_Add applies at frame n (0 to 440) of a ramp, in its own expressions so
// a join's first frame is the last frame played exactly; n -1: the gain applied before the block
static float SndVoice_AddGain( float before, float target, bool edgeIn, bool last, int n )
{
	if ( last )
	{
		target = 0.0f;
	}
	if ( edgeIn )
	{
		before = 0.0f;
	}
	if ( n < 0 )
	{
		return before;
	}
	if ( ( before == 0.0f && target == 0.0f ) || ( last && n >= SND_VOICE_EDGE_FRAMES ) )
	{
		return 0.0f;
	}
#if SND_VOICE_EDGE_FRAMES > 0
	if ( last )
	{
		return before * ( (float)( SND_VOICE_EDGE_FRAMES - 1 - n ) / (float)SND_VOICE_EDGE_FRAMES );
	}
	if ( edgeIn && n < SND_VOICE_EDGE_FRAMES )
	{
		return target * ( (float)( n + 1 ) / (float)SND_VOICE_EDGE_FRAMES );
	}
#endif
	if ( edgeIn || before == target || n == SND_VOICE_BLOCK - 1 )
	{
		return target;
	}
	return before + (float)( n + 1 ) * ( ( target - before ) / 441.0f );
}
#endif

void SndVoice_Mix( sndVoiceState_t& state, const sndVoiceCmd_t& cmd, const float* scratch, float factor,
	bool last, float* const* rows, int numOut, float* send )
{
	for ( int c = 0; c < cmd.leadin.channels; c++ )
	{
		for ( int o = 0; o < numOut; o++ )
		{
			float target = cmd.dryGain * factor * cmd.matrix[c][o];
			if ( !isfinite( target ) )
			{
				target = 0.0f;
			}
#if defined( USE_SOUND_MIXER )
			if ( last && state.lawRelease )	//puncho - DL6 (R-DL-11): the energy law's stop
			{
				SndVoice_AddRelease( scratch + c * SND_VOICE_BLOCK, NULL, rows[o], state.dryGain[c][o] );
				state.dryGain[c][o] = 0.0f;
				continue;
			}
#endif
			SndVoice_Add( scratch + c * SND_VOICE_BLOCK, NULL, rows[o], state.dryGain[c][o], target, state.edgeIn, last );
			state.dryGain[c][o] = last ? 0.0f : target;
		}
	}
	float target = cmd.sendGain * factor;
	if ( !isfinite( target ) )
	{
		target = 0.0f;
	}
#if defined( USE_SOUND_MIXER )
	if ( last && state.lawRelease && send != NULL )	//puncho - DL6 (R-DL-11): the energy law's stop on the shared row
	{
		SndVoice_AddRelease( scratch, cmd.leadin.channels == 2 ? scratch + SND_VOICE_BLOCK : NULL, send, state.sendGain );
		send = NULL;	// the call below adds nothing more
	}
#endif
	if ( send != NULL )
	{
		SndVoice_Add( scratch, cmd.leadin.channels == 2 ? scratch + SND_VOICE_BLOCK : NULL,
			send, state.sendGain, target, state.edgeIn, last );
	}
	state.sendGain = last ? 0.0f : target;
	state.edgeIn = last;
	if ( last )
	{
		memset( state.dryGain, 0, sizeof( state.dryGain ) );
	}
}

//puncho - R2a (R-R2-6): the row a send's slot value names: 0 the shared row (NULL for the coupled send), 1 to 6 a room row.
static float* SndVoice_SlotRow( int slot, float* shared, float* const* roomRows )
{
	return slot == 0 ? shared : slot <= SND_VOICE_SEND_ROWS ? roomRows[slot - 1] : NULL;
}

static unsigned int SndVoice_SlotBit( int slot )
{
	return slot >= 1 && slot <= SND_VOICE_SEND_ROWS ? 1u << ( slot - 1 ) : 0u;
}

// One send from the applied ( slot s0, gain g0, source old ) to the command's ( s1, g1, source left/right ): on the same
// row and source one ramp with today's edges; else the old source out of the old row and the new into the new row, each
// across the block, so neither row steps (r2, AXR2S-3: a source switch on one row crossfades the two; r3, DR-488 AXR2S2-1:
// on the voice's last block too, where g1 is 0 and the applied source ramps out across the whole block).
static void SndVoice_Send( const float* left, const float* right, const float* oldLeft, const float* oldRight, float* row0,
	float* row1, int s0, int s1, float g0, float g1, bool edgeIn, bool last, unsigned int* rowsUsed )
{
	if ( s0 == s1 && ( oldLeft == left || edgeIn ) )
	{
		if ( row0 != NULL )
		{
			SndVoice_Add( left, right, row0, g0, g1, edgeIn, last );
			*rowsUsed |= ( !edgeIn && g0 != 0.0f ) || g1 != 0.0f ? SndVoice_SlotBit( s0 ) : 0u;
		}
		return;
	}
	//puncho - R2c r2 (DR-522, AXCS-1): a voice's first block from none or the shared row to a room slot starts the room
	// row with today's edge, as the dry rows and the shared row do, and adds nothing to s0; later changes ramp as above.
	// r3 (DR-524, AXCS2-1): edgeIn also marks a resume's first block after a last one (the room slot retired while idle);
	// today's shared row takes the edge there too (A-R2-12's resume scenes). A block skipped with no last keeps the ramp.
	if ( edgeIn && SndVoice_SlotBit( s0 ) == 0u && SndVoice_SlotBit( s1 ) != 0u )
	{
		if ( row1 != NULL )	// NULL: a loop lost at entry sends to no room
		{
			SndVoice_Add( left, right, row1, 0.0f, g1, true, last );
			*rowsUsed |= g1 != 0.0f ? SndVoice_SlotBit( s1 ) : 0u;
		}
		return;
	}
	if ( row0 != NULL )
	{
		SndVoice_Add( oldLeft, oldRight, row0, g0, 0.0f, false, false );
		*rowsUsed |= g0 != 0.0f ? SndVoice_SlotBit( s0 ) : 0u;
	}
	if ( row1 != NULL )
	{
		SndVoice_Add( left, right, row1, 0.0f, g1, false, false );
		*rowsUsed |= g1 != 0.0f ? SndVoice_SlotBit( s1 ) : 0u;
	}
}

//puncho - TE4r1: AXTE4P-1: SndVoice_Send for two sends on one path (the same sources, slots s0 and s1, edges): rows a and
// b, each with its own gains and its own used bits, every branch SndVoice_Send's (SndVoice_Add2 in place of SndVoice_Add)
static void SndVoice_Send2( const float* left, const float* right, const float* oldLeft, const float* oldRight, int s0, int s1,
	bool edgeIn, bool last, float* row0a, float* row1a, float g0a, float g1a, unsigned int* usedA, float* row0b, float* row1b,
	float g0b, float g1b, unsigned int* usedB )
{
	if ( s0 == s1 && ( oldLeft == left || edgeIn ) )
	{
		SndVoice_Add2( left, right, row0a, g0a, g1a, row0b, g0b, g1b, edgeIn, last );
		*usedA |= row0a != NULL && ( ( !edgeIn && g0a != 0.0f ) || g1a != 0.0f ) ? SndVoice_SlotBit( s0 ) : 0u;
		*usedB |= row0b != NULL && ( ( !edgeIn && g0b != 0.0f ) || g1b != 0.0f ) ? SndVoice_SlotBit( s0 ) : 0u;
		return;
	}
	if ( edgeIn && SndVoice_SlotBit( s0 ) == 0u && SndVoice_SlotBit( s1 ) != 0u )
	{
		SndVoice_Add2( left, right, row1a, 0.0f, g1a, row1b, 0.0f, g1b, true, last );
		*usedA |= row1a != NULL && g1a != 0.0f ? SndVoice_SlotBit( s1 ) : 0u;
		*usedB |= row1b != NULL && g1b != 0.0f ? SndVoice_SlotBit( s1 ) : 0u;
		return;
	}
	SndVoice_Add2( oldLeft, oldRight, row0a, g0a, 0.0f, row0b, g0b, 0.0f, false, false );
	*usedA |= row0a != NULL && g0a != 0.0f ? SndVoice_SlotBit( s0 ) : 0u;
	*usedB |= row0b != NULL && g0b != 0.0f ? SndVoice_SlotBit( s0 ) : 0u;
	SndVoice_Add2( left, right, row1a, 0.0f, g1a, row1b, 0.0f, g1b, false, false );
	*usedA |= row1a != NULL && g1a != 0.0f ? SndVoice_SlotBit( s1 ) : 0u;
	*usedB |= row1b != NULL && g1b != 0.0f ? SndVoice_SlotBit( s1 ) : 0u;
}

//puncho start - TE7a3 r2: AXTE7A3-P-1: SndVoice_Add2 over up to four rows (see SndVoice_AddN below)
//puncho end
//puncho start - TE7a3 r2: AXTE7A3-P-1
// three or four rows: SndVoice_AddRows< ROWS >, the row count fixed at compile time so the loops unroll and each row's gain
// stays in a register (a loop over a run-time count kept them in memory and cost more than two SndVoice_Add2 passes)
template< int ROWS >
static void SndVoice_AddRows( const float* left, const float* right, float* const* rowIn, const float* b0, const float* b1, bool edgeIn,
	bool last )
{
	float* row[ROWS];
	float delta[ROWS];
	for ( int i = 0; i < ROWS; i++ )
	{
		row[i] = rowIn[i];
		delta[i] = ( b1[i] - b0[i] ) / 441.0f;
	}
	const int frames = last ? SND_VOICE_EDGE_FRAMES : SND_VOICE_BLOCK;
	int n = 0;
#if SND_VOICE_SSE2
	if ( !last && !edgeIn )
	{
		__m128 start[ROWS], change[ROWS];
		bool steady[ROWS];
		for ( int i = 0; i < ROWS; i++ )
		{
			steady[i] = b0[i] == b1[i];
			start[i] = _mm_set1_ps( steady[i] ? b1[i] : b0[i] );
			change[i] = _mm_set1_ps( delta[i] );
		}
		__m128 at = _mm_setr_ps( 1, 2, 3, 4 );
		for ( ; n + 4 < frames; n += 4, at = _mm_add_ps( at, _mm_set1_ps( 4 ) ) )
		{
			__m128 sample = _mm_loadu_ps( left + n );
			if ( right != NULL )
			{
				sample = _mm_mul_ps( _mm_set1_ps( 0.5f ), _mm_add_ps( sample, _mm_loadu_ps( right + n ) ) );
			}
			for ( int i = 0; i < ROWS; i++ )
			{
				const __m128 gain = steady[i] ? start[i] : _mm_add_ps( start[i], _mm_mul_ps( at, change[i] ) );
				_mm_storeu_ps( row[i] + n, _mm_add_ps( _mm_loadu_ps( row[i] + n ), _mm_mul_ps( sample, gain ) ) );
			}
		}
	}
#endif
	for ( ; n < frames; n++ )
	{
		const float sample = right == NULL ? left[n] : 0.5f * ( left[n] + right[n] );
		for ( int i = 0; i < ROWS; i++ )
		{
			float gain;
#if SND_VOICE_EDGE_FRAMES > 0
			if ( last )
			{
				gain = b0[i] * ( (float)( SND_VOICE_EDGE_FRAMES - 1 - n ) / (float)SND_VOICE_EDGE_FRAMES );
			}
			else if ( edgeIn && n < SND_VOICE_EDGE_FRAMES )
			{
				gain = b1[i] * ( (float)( n + 1 ) / (float)SND_VOICE_EDGE_FRAMES );
			}
			else
#endif
			{
				gain = edgeIn || b0[i] == b1[i] || n == SND_VOICE_BLOCK - 1 ? b1[i] : b0[i] + (float)( n + 1 ) * delta[i];
			}
			row[i][n] += sample * gain;
		}
	}
}

//puncho end
//puncho start - TE7a3 r2: AXTE7A3-P-1: SndVoice_AddN: (a near voice's early, echo, late taps' and near late
// sends: one path, four gains), the sample read once a frame and each row's gain and sum in SndVoice_Add's own expressions,
// so each row gets exactly the bits its own call would give. A row NULL, or with both its gains 0 after the edges, is left
// out; one row left is SndVoice_Add, two SndVoice_Add2 (TE4r1's paths, unchanged)
#define SND_VOICE_FUSED_ROWS	4
static void SndVoice_AddN( const float* left, const float* right, float* const* rows, const float* before, const float* target, const int count,
	bool edgeIn, bool last )
{
	float* row[SND_VOICE_FUSED_ROWS];
	float b0[SND_VOICE_FUSED_ROWS], b1[SND_VOICE_FUSED_ROWS];
	int used = 0;
	for ( int i = 0; i < count && i < SND_VOICE_FUSED_ROWS; i++ )
	{
		const float from = edgeIn ? 0.0f : before[i], to = last ? 0.0f : target[i];
		if ( rows[i] != NULL && ( from != 0.0f || to != 0.0f ) )
		{
			row[used] = rows[i];
			b0[used] = from;
			b1[used] = to;
			used++;
		}
	}
	if ( used == 0 )
	{
		return;
	}
	if ( used == 1 )
	{
		SndVoice_Add( left, right, row[0], b0[0], b1[0], edgeIn, last );
		return;
	}
	if ( used == 2 )
	{
		SndVoice_Add2( left, right, row[0], b0[0], b1[0], row[1], b0[1], b1[1], edgeIn, last );
		return;
	}
	if ( used == 3 )
	{
		SndVoice_AddRows< 3 >( left, right, row, b0, b1, edgeIn, last );
		return;
	}
	SndVoice_AddRows< 4 >( left, right, row, b0, b1, edgeIn, last );
}

// SndVoice_Send2 for up to four sends on one path (the same sources, slots s0 and s1, edges): each row with its own gains and
// its own used bits, every branch SndVoice_Send2's (SndVoice_AddN in place of SndVoice_Add2)
static void SndVoice_SendN( const float* left, const float* right, const float* oldLeft, const float* oldRight, int s0, int s1,
	bool edgeIn, bool last, float* const* row0, float* const* row1, const float* g0, const float* g1, unsigned int* const* used, const int count )
{
	const float zero[SND_VOICE_FUSED_ROWS] = { 0.0f, 0.0f, 0.0f, 0.0f };
	if ( s0 == s1 && ( oldLeft == left || edgeIn ) )
	{
		SndVoice_AddN( left, right, row0, g0, g1, count, edgeIn, last );
		for ( int i = 0; i < count; i++ )
		{
			*used[i] |= row0[i] != NULL && ( ( !edgeIn && g0[i] != 0.0f ) || g1[i] != 0.0f ) ? SndVoice_SlotBit( s0 ) : 0u;
		}
		return;
	}
	if ( edgeIn && SndVoice_SlotBit( s0 ) == 0u && SndVoice_SlotBit( s1 ) != 0u )
	{
		SndVoice_AddN( left, right, row1, zero, g1, count, true, last );
		for ( int i = 0; i < count; i++ )
		{
			*used[i] |= row1[i] != NULL && g1[i] != 0.0f ? SndVoice_SlotBit( s1 ) : 0u;
		}
		return;
	}
	SndVoice_AddN( oldLeft, oldRight, row0, g0, zero, count, false, false );
	SndVoice_AddN( left, right, row1, zero, g1, count, false, false );
	for ( int i = 0; i < count; i++ )
	{
		*used[i] |= row0[i] != NULL && g0[i] != 0.0f ? SndVoice_SlotBit( s0 ) : 0u;
		*used[i] |= row1[i] != NULL && g1[i] != 0.0f ? SndVoice_SlotBit( s1 ) : 0u;
	}
}
//puncho end

void SndVoice_MixRooms( sndVoiceState_t& state, const sndVoiceCmd_t& cmd, const float* scratch, const float* tap, float factor,
	bool last, float* const* rows, int numOut, float* legacySend, float* const* roomRows,
	const unsigned int* roomIncarnation, unsigned int* rowsUsed SND_VOICE_POLE_PARAM )
{
	const bool edgeIn = state.edgeIn;
	const int own0 = state.sendSlots & 15, own1 = cmd.sendSlots & 15;
	const int coupled0 = state.sendSlots >> 4, coupled1 = cmd.sendSlots >> 4;
	float ownGain0 = state.sendGain, coupledGain0 = state.coupledGain;
	// A slot reloaded or flushed under the send: its stale gain must not ramp into the successor.
	if ( SndVoice_SlotBit( own0 ) && roomIncarnation[own0 - 1] != state.ownIncarnation )
	{
		ownGain0 = 0.0f;
	}
	if ( SndVoice_SlotBit( coupled0 ) && roomIncarnation[coupled0 - 1] != state.coupledIncarnation )
	{
		coupledGain0 = 0.0f;
	}
	// r4 (DR-489): a room send's gain enters through the contract; the own send to the shared row stays today's
	float ownGain1 = ( SndVoice_SlotBit( own1 ) ? SndRoom_CleanGain( cmd.sendGain ) : cmd.sendGain ) * factor;
	float coupledGain1 = SndRoom_CleanGain( cmd.coupledGain ) * factor;
	if ( last || !isfinite( ownGain1 ) || ( own1 != 0 && !SndVoice_SlotBit( own1 ) ) )
	{
		ownGain1 = 0.0f;
	}
	if ( last || !isfinite( coupledGain1 ) || !SndVoice_SlotBit( coupled1 ) )
	{
		coupledGain1 = 0.0f;
	}
	// The dry rows and their edges exactly as SndVoice_Mix; with no send row it only records its own send gain.
	SndVoice_Mix( state, cmd, scratch, factor, last, rows, numOut, NULL );
	const bool tapped = cmd.tap != 0 && tap != NULL, wasTapped = state.tap != 0 && tap != NULL;
	const float* right = cmd.leadin.channels == 2 ? scratch + SND_VOICE_BLOCK : NULL;
	//puncho start - CR3 r2 (AXCR-O-6, DR-777): the coupled send's sources, this block's and the one last applied: its own
	// pole's row where the command asks for it with its tap and the row is given, else the filtered mono sum (build 179's)
#if defined( USE_SOUND_MIXER )
	const bool poled = cmd.coupledPole != 0 && cmd.tap != 0 && pole != NULL, wasPoled = state.coupledPole != 0 && pole != NULL;
#else
	const float* const pole = NULL;
	const bool poled = false, wasPoled = false;
#endif
	const float* const coupledLeft = poled ? pole : scratch;
	const float* const coupledRight = poled ? NULL : right;
	const float* const coupledOldLeft = wasPoled ? pole : scratch;
	const float* const coupledOldRight = wasPoled ? NULL : right;
	//puncho end
#if defined( USE_SOUND_MIXER )
	//puncho - DL6 (R-DL-11): the energy law's stop: each applied send leaves its applied row from its applied source
	// (a slot reloaded under it was zeroed above), once; the calls below then add nothing
	if ( last && state.lawRelease )
	{
		float* const ownRow = SndVoice_SlotRow( own0, legacySend, roomRows );
		float* const coupledRow = SndVoice_SlotRow( coupled0, NULL, roomRows );
		if ( ownRow != NULL && ownGain0 != 0.0f )
		{
			SndVoice_AddRelease( wasTapped ? tap : scratch, wasTapped ? NULL : right, ownRow, ownGain0 );
			*rowsUsed |= SndVoice_SlotBit( own0 );
		}
		if ( coupledRow != NULL && coupledGain0 != 0.0f )
		{
			SndVoice_AddRelease( coupledOldLeft, coupledOldRight, coupledRow, coupledGain0 );	//puncho - CR3 r2: its applied source
			*rowsUsed |= SndVoice_SlotBit( coupled0 );
		}
		ownGain0 = coupledGain0 = 0.0f;
	}
#endif
	SndVoice_Send( tapped ? tap : scratch, tapped ? NULL : right, wasTapped ? tap : scratch, wasTapped ? NULL : right,
		SndVoice_SlotRow( own0, legacySend, roomRows ), SndVoice_SlotRow( own1, legacySend, roomRows ), own0, own1, ownGain0,
		ownGain1, edgeIn, last, rowsUsed );
	SndVoice_Send( coupledLeft, coupledRight, coupledOldLeft, coupledOldRight, SndVoice_SlotRow( coupled0, NULL, roomRows ),	//puncho - CR3 r2
		SndVoice_SlotRow( coupled1, NULL, roomRows ), coupled0, coupled1, coupledGain0, coupledGain1, edgeIn, last, rowsUsed );
	state.tap = (unsigned char)tapped;
#if defined( USE_SOUND_MIXER )
	state.coupledPole = (unsigned char)poled;	//puncho - CR3 r2
#endif
	state.sendGain = ownGain1;
	state.coupledGain = coupledGain1;
	state.ownIncarnation = SndVoice_SlotBit( own1 ) ? roomIncarnation[own1 - 1] : 0u;
	state.coupledIncarnation = SndVoice_SlotBit( coupled1 ) ? roomIncarnation[coupled1 - 1] : 0u;
	state.sendSlots = (unsigned char)( ( coupled1 << 4 ) | own1 );
}

//puncho start - PB5 (WP-R5 R-R5-2, cut): the own send's early correction. MixRooms' own gains as it will take them, each
// times its extra: the applied product (0 when its slot was reloaded or flushed under it, or is no room slot) to the
// command's (0 on a last block or with no room slot), on the rows the own send's path uses, from its sources, with its
// edges: so the early part hears exactly ( 1 + e ) times the own send while e holds, and the late part is MixRooms' alone
//puncho - TE4 (D7): with the echo send beside it, the own send's path a third time at the own gains times w ( 1 + e )
// into the tap line's row, and the extra SndVoice_EchoExtra's; at w 0 the early part is PB5's expression bit for bit
void SndVoice_MixEarly( sndVoiceState_t& state, const sndVoiceCmd_t& cmd, const float* scratch, const float* tap, float factor,
	bool last, float* const* earlyRows, const unsigned int* roomIncarnation, unsigned int* earlyUsed,
	int echoSlot, float echoRefill, float* const* echoRows, unsigned int* echoUsed, float* const* lateRows,
	const sndVoiceLate_t* late, float* const* srcRows, float srcFeed, float srcQ, float srcWeight, unsigned int* srcUsed )
{
	//puncho - TE7a4 (D10): the near late rows beside the late taps' (NULL: none, both)
	//puncho - TE7d r3: AXTE7A4-P-2: one late row (c = w_l), the late taps' and partitions 8..15's
	const int own0 = state.sendSlots & 15, own1 = cmd.sendSlots & 15;
	float early0 = state.earlyGain;
	float echo0 = state.echoGain;	//puncho - TE4
	float late0 = lateRows != NULL ? state.echoLateGain : 0.0f;	//puncho - TE7a3: no late row, no late send
	float src0 = srcRows != NULL ? state.srcGain : 0.0f;	//puncho - TE8: no source row, no source send
	if ( !SndVoice_SlotBit( own0 ) || roomIncarnation[own0 - 1] != state.ownIncarnation )
	{
		early0 = 0.0f;
		echo0 = 0.0f;
		late0 = 0.0f;
		src0 = 0.0f;		//puncho - TE8
	}
	float echoShare = 0.0f;
	//puncho - TE7a2b (D6, trap 11): the refill's extra, inside its bound in a debug build (snd_voice.h)
	//puncho - TE8 (DR-763): a holder whose line plays takes its w_eff and q (SND_VOICE_SOURCE_MIN_EXTRA its least)
	const float extra = SndVoice_EchoExtra( cmd, own1, echoSlot, echoRefill, &echoShare, srcQ, srcWeight );
	assert( extra >= ( srcQ > 0.0f ? SND_VOICE_SOURCE_MIN_EXTRA : SND_VOICE_ECHO_MIN_EXTRA ) && extra <= SND_VOICE_ECHO_MAX_EXTRA );
	float early1 = SndRoom_CleanGain( cmd.sendGain ) * factor * extra;
	if ( last || !isfinite( early1 ) || !SndVoice_SlotBit( own1 ) )
	{
		early1 = 0.0f;
	}
	float echo1 = SndRoom_CleanGain( cmd.sendGain ) * factor * echoShare;	//puncho - TE4
	if ( last || !isfinite( echo1 ) || !SndVoice_SlotBit( own1 ) )
	{
		echo1 = 0.0f;
	}
	//puncho - TE7a3 (D8): the late send, the own gains times w where the line offers its late row
	//puncho - TE7a4 (D10): times w_l, and the near late send times c (SndVoice_EchoLate on the set's late words)
	const float lateShare = late != NULL ? SndVoice_EchoLate( cmd, own1, echoSlot, late->ratio2, srcQ, srcWeight ) :
		SndVoice_EchoLate( cmd, own1, echoSlot, 1.0f, srcQ, srcWeight );	//puncho - TE8 (DR-763): w_eff for a holder
	float late1 = lateRows != NULL ? SndRoom_CleanGain( cmd.sendGain ) * factor * lateShare : 0.0f;
	if ( last || !isfinite( late1 ) || !SndVoice_SlotBit( own1 ) )
	{
		late1 = 0.0f;
	}
	//puncho - TE8: the source send, the own gains times ( 1 + e ) its line's feed, where the mixer gives the voice its line's row
	float src1 = srcRows != NULL ? SndRoom_CleanGain( cmd.sendGain ) * factor * ( 1.0f + SndVoice_PlaceExtra( cmd.earlyPlace ) ) * srcFeed : 0.0f;
	if ( last || !isfinite( src1 ) || !SndVoice_SlotBit( own1 ) )
	{
		src1 = 0.0f;
	}
	state.earlyGain = early1;
	state.echoGain = echo1;
	state.echoLateGain = late1;
	state.srcGain = src1;		//puncho - TE8
	if ( early0 == 0.0f && early1 == 0.0f && echo0 == 0.0f && echo1 == 0.0f && late0 == 0.0f && late1 == 0.0f && src0 == 0.0f && src1 == 0.0f )
	{
		return;		// no place or echo applied or asked: today's work, no row, no bit
	}
	const bool tapped = cmd.tap != 0 && tap != NULL, wasTapped = state.tap != 0 && tap != NULL;
	const float* right = cmd.leadin.channels == 2 ? scratch + SND_VOICE_BLOCK : NULL;
#if defined( USE_SOUND_MIXER )
	// the energy law's stop: the applied correction leaves its row from its applied source with the send's release
	if ( last && state.lawRelease )
	{
		float* const row = SndVoice_SlotRow( own0, NULL, earlyRows );
		if ( row != NULL && early0 != 0.0f )
		{
			SndVoice_AddRelease( wasTapped ? tap : scratch, wasTapped ? NULL : right, row, early0 );
			*earlyUsed |= SndVoice_SlotBit( own0 );
		}
		//puncho - TE4: and the echo send leaves the line's row the same way
		float* const echoRow = SndVoice_SlotRow( own0, NULL, echoRows );
		if ( echoRow != NULL && echo0 != 0.0f )
		{
			SndVoice_AddRelease( wasTapped ? tap : scratch, wasTapped ? NULL : right, echoRow, echo0 );
			*echoUsed |= SndVoice_SlotBit( own0 );
		}
		//puncho - TE7a3: and the late send its late row
		float* const lateRow = lateRows != NULL ? SndVoice_SlotRow( own0, NULL, lateRows ) : NULL;
		if ( lateRow != NULL && late0 != 0.0f )
		{
			SndVoice_AddRelease( wasTapped ? tap : scratch, wasTapped ? NULL : right, lateRow, late0 );
			*echoUsed |= SndVoice_SlotBit( own0 );
		}
		//puncho - TE8: and the source send its line's row
		float* const srcRow = srcRows != NULL ? SndVoice_SlotRow( own0, NULL, srcRows ) : NULL;
		if ( srcRow != NULL && src0 != 0.0f )
		{
			SndVoice_AddRelease( wasTapped ? tap : scratch, wasTapped ? NULL : right, srcRow, src0 );
			*srcUsed |= SndVoice_SlotBit( own0 );
		}
		return;
	}
#endif
	//puncho - TE4r1: AXTE4P-1: both sends at once on their one path (each row bit-equal to its own pass, Carbon's measure 1.5
	// to 1.7 times faster at 128 voices); one alone as TE4
	//puncho - TE7a3 (D8): the late send on the same path into the late row (one more send a near voice while a set by bin plays)
	//puncho start - TE7a3 r2: AXTE7A3-P-1: every row this voice sends on its own path (the early correction, the echo send, the
	// late taps' row and the near late row) in one fused pass, SndVoice_SendN: each row bit-equal to its own pass. A row whose
	// gains are both 0 is left out (as before, where its Send was not called). TE7a4 took two passes (Send2 twice)
	float* row0[SND_VOICE_FUSED_ROWS];
	float* row1[SND_VOICE_FUSED_ROWS];
	float g0[SND_VOICE_FUSED_ROWS], g1[SND_VOICE_FUSED_ROWS];
	unsigned int* used[SND_VOICE_FUSED_ROWS];
	int rows = 0;
	if ( early0 != 0.0f || early1 != 0.0f )
	{
		row0[rows] = SndVoice_SlotRow( own0, NULL, earlyRows );
		row1[rows] = SndVoice_SlotRow( own1, NULL, earlyRows );
		g0[rows] = early0;
		g1[rows] = early1;
		used[rows++] = earlyUsed;
	}
	if ( echo0 != 0.0f || echo1 != 0.0f )
	{
		row0[rows] = SndVoice_SlotRow( own0, NULL, echoRows );
		row1[rows] = SndVoice_SlotRow( own1, NULL, echoRows );
		g0[rows] = echo0;
		g1[rows] = echo1;
		used[rows++] = echoUsed;
	}
	if ( late0 != 0.0f || late1 != 0.0f )
	{
		row0[rows] = SndVoice_SlotRow( own0, NULL, lateRows );
		row1[rows] = SndVoice_SlotRow( own1, NULL, lateRows );
		g0[rows] = late0;
		g1[rows] = late1;
		used[rows++] = echoUsed;
	}
	//puncho - TE8: the source send, the fourth row (SND_VOICE_FUSED_ROWS 4)
	if ( src0 != 0.0f || src1 != 0.0f )
	{
		row0[rows] = SndVoice_SlotRow( own0, NULL, srcRows );
		row1[rows] = SndVoice_SlotRow( own1, NULL, srcRows );
		g0[rows] = src0;
		g1[rows] = src1;
		used[rows++] = srcUsed;
	}
	if ( rows == 0 )	//puncho - TE7d r3: AXTE7A3R2-P-1
	{
		return;
	}
	if ( rows == 2 )	// two rows: TE4r1's own pass, as before
	{
		SndVoice_Send2( tapped ? tap : scratch, tapped ? NULL : right, wasTapped ? tap : scratch, wasTapped ? NULL : right, own0, own1,
			state.edgeIn, last, row0[0], row1[0], g0[0], g1[0], used[0], row0[1], row1[1], g0[1], g1[1], used[1] );
		return;
	}
	SndVoice_SendN( tapped ? tap : scratch, tapped ? NULL : right, wasTapped ? tap : scratch, wasTapped ? NULL : right, own0, own1,
		state.edgeIn, last, row0, row1, g0, g1, used, rows );
}
//puncho end

#if defined( USE_SOUND_MIXER )
//puncho - DL6 r2 (AXDL6-2, -3): a send path, kept where its slot is a room slot and its gain not 0
//puncho - CR3 r2 (AXCR-O-6): source, a sendTap value (0 the filtered sum, 1 the tap, 2 the coupled send's own pole's row)
static void SndVoice_SetPath( sndVoicePaths_t& paths, int i, int slot, float gain, unsigned char source, const unsigned int* roomIncarnation )
{
	if ( SndVoice_SlotBit( slot ) != 0u && gain != 0.0f )
	{
		paths.sendGain[i] = gain;
		paths.sendIncarnation[i] = roomIncarnation[slot - 1];
		paths.sendSlot[i] = (unsigned char)slot;
		paths.sendTap[i] = source;
	}
}

// One send's paths at frame n as SndVoice_Send takes them: one row from the new source, or the old source out of its row
// and the new into its row
//puncho - CR3 r2 (AXCR-O-6): the sources as sendTap values, so the coupled send's own pole is one
static void SndVoice_SendPaths( int s0, int s1, float g0, float g1, bool sameSource, unsigned char tapped, unsigned char wasTapped, bool edgeIn,
	bool last, int n, const unsigned int* roomIncarnation, sndVoicePaths_t& paths, int first )
{
	float gains[2] = { 0.0f, 0.0f };
	int slots[2] = { s0, s1 };
	unsigned char taps[2] = { wasTapped, tapped };
	if ( s0 == s1 && ( sameSource || edgeIn ) )
	{
		gains[1] = SndVoice_AddGain( g0, g1, edgeIn, last, n );
	}
	else if ( edgeIn && SndVoice_SlotBit( s0 ) == 0u && SndVoice_SlotBit( s1 ) != 0u )
	{
		gains[1] = SndVoice_AddGain( 0.0f, g1, true, last, n );
	}
	else
	{
		gains[0] = SndVoice_AddGain( g0, 0.0f, false, false, n );
		gains[1] = SndVoice_AddGain( 0.0f, g1, false, false, n );
	}
	for ( int i = 0; i < 2; i++ )
	{
		SndVoice_SetPath( paths, first + i, slots[i], gains[i], taps[i], roomIncarnation );
	}
}

void SndVoice_PathsAt( const sndVoiceState_t& state, const sndVoiceCmd_t& cmd, float factor, bool last, bool rooms,
	bool tapRow, const unsigned int* roomIncarnation, int n, sndVoicePaths_t& paths )
{
	memset( &paths, 0, sizeof( paths ) );
	const bool edgeIn = state.edgeIn, release = last && state.lawRelease;	// release: the energy law's stop (AddRelease)
	const float stop = SndVoice_ReleaseGain( (float)n );
	for ( int c = 0; c < cmd.leadin.channels && c < 2; c++ )
	{
		for ( int o = 0; o < SND_VOICE_MAX_OUT; o++ )
		{
			float target = cmd.dryGain * factor * cmd.matrix[c][o];	// SndVoice_Mix's
			if ( !isfinite( target ) )
			{
				target = 0.0f;
			}
			paths.dryGain[c][o] = release ? state.dryGain[c][o] * stop :
				SndVoice_AddGain( state.dryGain[c][o], target, edgeIn, last, n );
		}
	}
	if ( !rooms )
	{
		return;
	}
	// SndVoice_MixRooms' gains and sources
	const int own0 = state.sendSlots & 15, own1 = cmd.sendSlots & 15;
	const int coupled0 = state.sendSlots >> 4, coupled1 = cmd.sendSlots >> 4;
	float ownGain0 = state.sendGain, coupledGain0 = state.coupledGain;
	if ( SndVoice_SlotBit( own0 ) && roomIncarnation[own0 - 1] != state.ownIncarnation )
	{
		ownGain0 = 0.0f;
	}
	if ( SndVoice_SlotBit( coupled0 ) && roomIncarnation[coupled0 - 1] != state.coupledIncarnation )
	{
		coupledGain0 = 0.0f;
	}
	float ownGain1 = ( SndVoice_SlotBit( own1 ) ? SndRoom_CleanGain( cmd.sendGain ) : cmd.sendGain ) * factor;
	float coupledGain1 = SndRoom_CleanGain( cmd.coupledGain ) * factor;
	if ( last || !isfinite( ownGain1 ) || ( own1 != 0 && !SndVoice_SlotBit( own1 ) ) )
	{
		ownGain1 = 0.0f;
	}
	if ( last || !isfinite( coupledGain1 ) || !SndVoice_SlotBit( coupled1 ) )
	{
		coupledGain1 = 0.0f;
	}
	const bool tapped = cmd.tap != 0 && tapRow, wasTapped = state.tap != 0 && tapRow;
	//puncho - CR3 r2 (AXCR-O-6): the coupled send's sources as SndVoice_MixRooms takes them (the mixer makes the pole's row
	// with the tap's, while the command asks for it or the send stands on it): 2 its own pole's row, 0 the filtered sum
	const unsigned char poled = (unsigned char)( cmd.coupledPole != 0 && cmd.tap != 0 && tapRow ? 2 : 0 );
	const unsigned char wasPoled = (unsigned char)( state.coupledPole != 0 && tapRow ? 2 : 0 );
	if ( release )
	{
		// the stop: each applied send from its applied source on its applied row
		SndVoice_SetPath( paths, 0, own0, ownGain0 * stop, wasTapped, roomIncarnation );
		SndVoice_SetPath( paths, 2, coupled0, coupledGain0 * stop, wasPoled, roomIncarnation );
		return;
	}
	SndVoice_SendPaths( own0, own1, ownGain0, ownGain1, tapped == wasTapped, tapped, wasTapped, edgeIn, last, n,
		roomIncarnation, paths, 0 );
	SndVoice_SendPaths( coupled0, coupled1, coupledGain0, coupledGain1, poled == wasPoled, poled, wasPoled, edgeIn, last, n,
		roomIncarnation, paths, 2 );
}
#endif
