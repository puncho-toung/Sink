//puncho: WP-C2. Envelopes carry integrated stereo energy, before band filtering.
#include "snd_irbuilder.h"

#include <assert.h>
#include <float.h>
#include <math.h>
#include <string.h>

static const uint32_t sndIRSeeds[2][3] =
{
	{ 0x243f6a88u, 0x85a308d3u, 0x13198a2eu },
	{ 0x03707344u, 0xa4093822u, 0x299f31d0u }
};

static float SndIR_Clamp( float value, float lower, float upper )
{
	// Both infinities, as well as NaN, take the lower bound.
	if ( !( value >= -FLT_MAX && value <= FLT_MAX ) || value < lower )
	{
		return lower;
	}
	return value > upper ? upper : value;
}

void SndIR_Butterworth4( bool highPass, double frequency, float b[2][3], float a[2][2] )
{
	assert( frequency > 0.0 && frequency < 0.5 * SND_IR_RATE );
	const double angle = frequency * ( 2.0 * 3.14159265358979323846 / SND_IR_RATE );
	const double cosine = cos( angle );
	const double sine = sin( angle );
	const double sign = highPass ? -1.0 : 1.0;
	const double numerator = 0.5 * ( 1.0 - sign * cosine );
	for ( int section = 0; section < 2; section++ )
	{
		const double quality = section == 0 ? 0.54119610 : 1.30656296;
		const double alpha = sine / ( 2.0 * quality );
		const double normalizer = 1.0 / ( 1.0 + alpha );
		b[section][0] = ( float )( numerator * normalizer );
		b[section][1] = ( float )( 2.0 * sign * numerator * normalizer );
		b[section][2] = b[section][0];
		a[section][0] = ( float )( -2.0 * cosine * normalizer );
		a[section][1] = ( float )( ( 1.0 - alpha ) * normalizer );
	}
}

#ifdef USE_SOUND_MIXER
//puncho: R1a1 bake-only helpers. No engine, allocator or platform state.
static double SndIR_Bin( const float* bins, int count, double ratio, int index )
{
	if ( index < count )
	{
		return bins[index];
	}
	return bins[count] == 0.0f ? 0.0 : ( double )bins[count] * pow( ratio, index - count );
}

static double SndIR_Power( double e, double previous, double next, int sample, bool initial )
{
	const double d0 = initial ? e : ( previous > 0.0 && e > 0.0 ? 2.0 * previous * e / ( previous + e ) : 0.0 );
	const double d1 = e > 0.0 && next > 0.0 ? 2.0 * e * next / ( e + next ) : 0.0;
	const double h = 1.0 / 441.0, u = sample * h;
	const double c2 = 3.0 * e - 2.0 * d0 - d1, c3 = -2.0 * e + d0 + d1;
	// Polynomial difference factored by h; no subtraction of nearly equal C(u).
	const double power = h * ( d0 + c2 * ( 2.0 * u + h ) + c3 * ( 3.0 * u * u + 3.0 * u * h + h * h ) );
	return power > 0.0 ? power : 0.0;
}

static void SndIR_InitLevels( const sndIRRecord_t& record, sndIRLevel_t* levels )
{
	memset( levels, 0, 2 * sizeof( *levels ) );
	for ( int group = 0; group < 2; group++ )
	{
		const float db = group == 0 ? record.earlyDb : record.lateDb;
		levels[group].silent = true;
		levels[group].db = -100.0;
		levels[group].recordLevelValid = db > SND_IR_SILENT_DB && db <= FLT_MAX;
		levels[group].recordOffsetDb = levels[group].recordLevelValid && db != 0.0f ? db : 0.0;
	}
}

static void SndIR_AccumulatePartition( const float* left, const float* right, int first, sndIRLevel_t* levels )
{
	for ( int i = 0; i < SND_IR_PARTITION; i++ )
	{
		const double l = left[i], r = right[i];
		levels[first + i < SND_IR_EARLY_SAMPLES ? 0 : 1].energy += l * l + r * r;
	}
}

static void SndIR_FinishLevels( sndIRLevel_t* levels )
{
	for ( int group = 0; group < 2; group++ )
	{
		sndIRLevel_t& level = levels[group];
		level.silent = level.energy == 0.0;
		level.db = level.silent ? -100.0 : 10.0 * log10( level.energy / 1.00000004909 );
		level.offsetValid = level.recordLevelValid && !level.silent;
		level.recordOffsetDb = level.offsetValid ? level.db - level.recordOffsetDb : 0.0;
		if ( level.db == 0.0 )
		{
			level.db = 0.0;
		}
		if ( level.recordOffsetDb == 0.0 )
		{
			level.recordOffsetDb = 0.0;
		}
	}
}

static bool SndIR_EncodePartition( const float* left, const float* right, unsigned char* bytes )
{
	float peaks[2] = {};
	for ( int channel = 0; channel < 2; channel++ )
	{
		const float* taps = channel == 0 ? left : right;
		for ( int i = 0; i < SND_IR_PARTITION; i++ )
		{
			if ( !( taps[i] >= -SND_IR_MAX_STORED_SCALE && taps[i] <= SND_IR_MAX_STORED_SCALE ) )
			{
				return false;
			}
			const float value = fabsf( taps[i] );
			if ( value > peaks[channel] )
			{
				peaks[channel] = value;
			}
		}
	}
	for ( int channel = 0; channel < 2; channel++ )
	{
		const float* taps = channel == 0 ? left : right;
		const float scale = peaks[channel] < 1.0e-30f ? 0.0f : peaks[channel];
		uint32_t bits;
		memcpy( &bits, &scale, sizeof( bits ) );
		for ( int b = 0; b < 4; b++ )
		{
			bytes[channel * 4 + b] = ( unsigned char )( bits >> ( 8 * b ) );
		}
		for ( int i = 0; i < SND_IR_PARTITION; i++ )
		{
			const double value = scale == 0.0f ? 0.0 : 32767.0 * ( double )taps[i] / scale;
			const int q = ( int )( value < 0.0 ? ceil( value - 0.5 ) : floor( value + 0.5 ) );
			const unsigned int word = ( unsigned int )q & 65535u;
			bytes[8 + channel * 882 + i * 2] = ( unsigned char )word;
			bytes[9 + channel * 882 + i * 2] = ( unsigned char )( word >> 8 );
		}
	}
	return true;
}

static void SndIR_DecodePartition( const unsigned char* bytes, float* left, float* right )
{
	for ( int channel = 0; channel < 2; channel++ )
	{
		uint32_t bits = 0;
		for ( int b = 0; b < 4; b++ )
		{
			bits |= ( uint32_t )bytes[channel * 4 + b] << ( 8 * b );
		}
		float scale;
		memcpy( &scale, &bits, sizeof( scale ) );
		float* taps = channel == 0 ? left : right;
		for ( int i = 0; i < SND_IR_PARTITION; i++ )
		{
			const int word = bytes[8 + channel * 882 + i * 2] | ( bytes[9 + channel * 882 + i * 2] << 8 );
			const int q = word >= 32768 ? word - 65536 : word;
			taps[i] = scale == 0.0f ? 0.0f : ( float )( ( double )q * ( ( double )scale / 32767.0 ) );
		}
	}
}

static bool SndIR_StorePartition( float* left, float* right, unsigned char* bytes, int first, sndIRLevel_t* levels )
{
	if ( !SndIR_EncodePartition( left, right, bytes ) )
	{
		return false;
	}
	SndIR_DecodePartition( bytes, left, right );
	SndIR_AccumulatePartition( left, right, first, levels );
	return true;
}
#endif

idSoundIRBuilder::idSoundIRBuilder()
{
	memset( this, 0, sizeof( *this ) );
}

void idSoundIRBuilder::Begin( const sndIRRecord_t& input, unsigned int zoneSeed )
{
	memset( this, 0, sizeof( *this ) );
	for ( int band = 0; band < 3; band++ )
	{
		record.decayTime[band] = SndIR_Clamp( input.decayTime[band], 0.1f, 20.0f );
		decayStep[band] = pow( 10.0, -3.0 / ( ( double )record.decayTime[band] * SND_IR_RATE ) );
		sampleStep[band] = ( float )decayStep[band];
	}
#ifdef USE_SOUND_MIXER
	//puncho: Share only setup; legacy sample arithmetic below stays intact.
	InitStreams( zoneSeed );
#else
	// Low: sections 0-1; mid: 2-5; high: 6-7. State is separate per channel.
	SndIR_Butterworth4( false, 800.0, filterB, filterA );
	SndIR_Butterworth4( true, 800.0, filterB + 2, filterA + 2 );
	SndIR_Butterworth4( false, 8000.0, filterB + 4, filterA + 4 );
	SndIR_Butterworth4( true, 8000.0, filterB + 6, filterA + 6 );
#endif
	record.earlyDb = SndIR_Clamp( input.earlyDb, -100.0f, 40.0f );
	record.lateDb = SndIR_Clamp( input.lateDb, -100.0f, 40.0f );
	record.preDelay = SndIR_Clamp( input.preDelay, 0.0f, 0.3f );
	const float minimumLate = record.preDelay > 0.08f ? record.preDelay : 0.08f;
	record.lateDelay = SndIR_Clamp( input.lateDelay, minimumLate, 0.4f );
	earlyStart = ( int )floor( ( double )record.preDelay * SND_IR_RATE + 0.5 );
	lateStart = ( int )floor( ( double )record.lateDelay * SND_IR_RATE + 0.5 );
	if ( lateStart < SND_IR_EARLY_SAMPLES )
	{
		lateStart = SND_IR_EARLY_SAMPLES;
	}

	const double q = decayStep[1] * decayStep[1];
	if ( earlyStart < SND_IR_EARLY_SAMPLES && record.earlyDb > SND_IR_SILENT_DB )
	{
		const double earlyEnergy = pow( 10.0, ( double )record.earlyDb / 10.0 );
		const double earlySum = 1.0 - pow( q, SND_IR_EARLY_SAMPLES - earlyStart );
		earlyAmplitude = sqrt( 0.5 * earlyEnergy * ( 1.0 - q ) / earlySum );
#ifndef USE_SOUND_MIXER
		numPartitions = ( SND_IR_EARLY_SAMPLES + SND_IR_TAPER_SAMPLES ) / SND_IR_PARTITION;
#endif
	}
	if ( record.lateDb > SND_IR_SILENT_DB )
	{
		const double lateEnergy = pow( 10.0, ( double )record.lateDb / 10.0 );
		lateAmplitude = sqrt( 0.5 * lateEnergy * ( 1.0 - q ) );
#ifndef USE_SOUND_MIXER
		float longestDecay = record.decayTime[0];
		for ( int band = 1; band < 3; band++ )
		{
			if ( record.decayTime[band] > longestDecay )
			{
				longestDecay = record.decayTime[band];
			}
		}
		const int samples = lateStart + ( int )ceil( ( double )longestDecay * SND_IR_RATE - 1.0e-3 );
		numPartitions = ( samples + SND_IR_PARTITION - 1 ) / SND_IR_PARTITION;
		if ( numPartitions > SND_IR_MAX_PARTITIONS )
		{
			numPartitions = SND_IR_MAX_PARTITIONS;
		}
#endif
	}

#ifndef USE_SOUND_MIXER
	const uint32_t seed = ( uint32_t )zoneSeed * UINT32_C( 2654435761 );
	for ( int channel = 0; channel < 2; channel++ )
	{
		for ( int band = 0; band < 3; band++ )
		{
			const uint32_t mixed = sndIRSeeds[channel][band] ^ seed;
			noiseState[channel][band] = mixed != 0 ? mixed : sndIRSeeds[channel][band];
		}
	}
#else
	//puncho: One pure length rule for B1 planning and generation; original levels precede clamps.
	sndIRPlan_t b1Plan;
	PlanRecord( input, b1Plan );
	numPartitions = b1Plan.numPartitions;
	tailCapped = b1Plan.tailCapped;
	SndIR_InitLevels( input, levels );
	levelsReady = numPartitions == 0;
	if ( levelsReady )
	{
		SndIR_FinishLevels( levels );
	}
#endif
}

bool idSoundIRBuilder::NextPartition( float* left, float* right )
{
#ifdef USE_SOUND_MIXER
	//puncho: A failed encode has advanced the filters; only Begin may restart it.
	if ( numBins < 0 )
	{
		return false;
	}
#endif
	if ( partitionsDone == numPartitions )
	{
		return false;
	}
#ifdef USE_SOUND_MIXER
	//puncho: R1b1 (R-R1-12), a stored view: one validated partition decoded, no taper, gain or level work.
	if ( storedMode )
	{
		SndIR_DecodePartition( storedSamples + ( size_t )partitionsDone * 1772, left, right );
		partitionsDone++;
		return true;
	}
#endif
	float* channels[2] = { left, right };
	memset( left, 0, SND_IR_PARTITION * sizeof( *left ) );
	memset( right, 0, SND_IR_PARTITION * sizeof( *right ) );
	const int first = partitionsDone * SND_IR_PARTITION;
	for ( int band = 0; band < 3; band++ )
	{
		// Re-anchor both parts in double, including an onset inside this partition.
		const int earlyOffset = first > earlyStart ? first - earlyStart : 0;
		const int lateOffset = first > lateStart ? first - lateStart : 0;
		float early = ( float )( earlyAmplitude * pow( decayStep[band], earlyOffset ) );
		float late = ( float )( lateAmplitude * pow( decayStep[band], lateOffset ) );
		const int firstSection = band == 0 ? 0 : ( band == 1 ? 2 : 6 );
		const int sectionCount = band == 1 ? 4 : 2;
#ifdef USE_SOUND_MIXER
		const double e = histogramMode ? SndIR_Bin( histogram[band], numBins, decayStep[band], partitionsDone ) : 0.0;
		const double previous = !histogramMode || partitionsDone == 0 ? e : SndIR_Bin( histogram[band], numBins, decayStep[band], partitionsDone - 1 );
		const double next = histogramMode ? SndIR_Bin( histogram[band], numBins, decayStep[band], partitionsDone + 1 ) : 0.0;
#endif
		for ( int i = 0; i < SND_IR_PARTITION; i++ )
		{
			const int sample = first + i;
			float amplitude = 0.0f;
			if ( sample >= earlyStart && sample < SND_IR_EARLY_SAMPLES )
			{
				amplitude = early;
				early *= sampleStep[band];
			}
			else if ( sample >= lateStart )
			{
				amplitude = late;
				late *= sampleStep[band];
			}
#ifdef USE_SOUND_MIXER
			//puncho: Histogram mass precedes the existing persistent filters.
			if ( histogramMode )
			{
				amplitude = ( float )sqrt( 6.28318530717958647692 * SndIR_Power( e, previous, next, i, partitionsDone == 0 ) );
			}
#endif
			const float gain = amplitude * 1.7320508075688772935f;
			for ( int channel = 0; channel < 2; channel++ )
			{
				uint32_t& noise = noiseState[channel][band];
				noise ^= noise << 13;
				noise ^= noise >> 17;
				noise ^= noise << 5;
				const float white = ( ( int )( noise >> 8 ) - 8388608 ) * ( 1.0f / 8388608.0f );
				float value = gain * white;
				for ( int section = firstSection; section < firstSection + sectionCount; section++ )
				{
					float* state = filterState[channel][section];
					const float output = filterB[section][0] * value + state[0];
					state[0] = filterB[section][1] * value - filterA[section][0] * output + state[1];
					state[1] = filterB[section][2] * value - filterA[section][1] * output;
					value = output;
				}
				channels[channel][i] += value;
			}
		}
	}

	const int total = numPartitions * SND_IR_PARTITION;
	const int taperStart = total - SND_IR_TAPER_SAMPLES;
	if ( first + SND_IR_PARTITION > taperStart )
	{
		const int start = taperStart > first ? taperStart - first : 0;
		for ( int i = start; i < SND_IR_PARTITION; i++ )
		{
			const float ramp = ( float )( total - 1 - first - i ) / ( SND_IR_TAPER_SAMPLES - 1 );
			left[i] *= ramp;
			right[i] *= ramp;
		}
	}
#ifdef USE_SOUND_MIXER
	//puncho: Only decoded, filtered and tapered taps contribute to baked levels.
	encodedReady = false;
	if ( histogramMode )
	{
		if ( !SndIR_StorePartition( left, right, encoded, first, levels ) )
		{
			numBins = -1;
			levelsReady = false;
			return false;
		}
		encodedReady = true;
	}
	else
	{
		SndIR_AccumulatePartition( left, right, first, levels );
	}
#endif
	partitionsDone++;
#ifdef USE_SOUND_MIXER
	if ( partitionsDone == numPartitions )
	{
		SndIR_FinishLevels( levels );
		levelsReady = true;
	}
#endif
	return true;
}

#ifdef USE_SOUND_MIXER
//puncho: R1 planners do no synthesis, filtering, allocation or random draws.
void idSoundIRBuilder::PlanRecord( const sndIRRecord_t& input, sndIRPlan_t& plan )
{
	memset( &plan, 0, sizeof( plan ) );
	const float pre = SndIR_Clamp( input.preDelay, 0.0f, 0.3f );
	const int early = ( int )floor( ( double )pre * SND_IR_RATE + 0.5 );
	if ( early < SND_IR_EARLY_SAMPLES && SndIR_Clamp( input.earlyDb, -100.0f, 40.0f ) > SND_IR_SILENT_DB )
	{
		plan.numPartitions = 10;
	}
	if ( SndIR_Clamp( input.lateDb, -100.0f, 40.0f ) > SND_IR_SILENT_DB )
	{
		float longest = 0.1f;
		for ( int band = 0; band < 3; band++ )
		{
			const float t = SndIR_Clamp( input.decayTime[band], 0.1f, 20.0f );
			if ( t > longest )
			{
				longest = t;
			}
		}
		int late = ( int )floor( ( double )SndIR_Clamp( input.lateDelay, pre > 0.08f ? pre : 0.08f, 0.4f ) * SND_IR_RATE + 0.5 );
		if ( late < SND_IR_EARLY_SAMPLES )
		{
			late = SND_IR_EARLY_SAMPLES;
		}
		const int samples = late + ( int )ceil( ( double )longest * SND_IR_RATE - 1.0e-3 );
		plan.numPartitions = ( samples + SND_IR_PARTITION - 1 ) / SND_IR_PARTITION;
		plan.tailCapped = plan.numPartitions > 100;
		if ( plan.tailCapped )
		{
			plan.numPartitions = 100;
		}
	}
}

bool idSoundIRBuilder::PlanHistogram( const sndIRRecord_t& input, const sndIRHistogram_t& view, sndIRPlan_t& plan )
{
	memset( &plan, 0, sizeof( plan ) );
	if ( view.numBins < 1 || view.numBins > 400 )
	{
		return false;
	}
	int last = -1;
	for ( int band = 0; band < 3; band++ )
	{
		if ( view.bins[band] == NULL )
		{
			return false;
		}
		double peak = 0.0;
		for ( int i = 0; i <= view.numBins; i++ )
		{
			const float e = i == view.numBins ? view.continuationEnergy[band] : view.bins[band][i];
			if ( !( e >= 0.0f && e <= FLT_MAX ) || signbit( e ) )
			{
				return false;
			}
			if ( e > peak )
			{
				peak = e;
			}
		}
		double ratio = 0.0;
		if ( view.continuationEnergy[band] > 0.0f )
		{
			if ( !( input.decayTime[band] >= 0.1f && input.decayTime[band] <= 20.0f ) )
			{
				return false;
			}
			ratio = pow( 10.0, -0.06 / ( double )input.decayTime[band] );
		}
		for ( int i = 0; i <= 400; i++ )
		{
			const double e = i < view.numBins ? view.bins[band][i] : ( double )view.continuationEnergy[band] * pow( ratio, i - view.numBins );
			if ( e > 0.0 && e >= 1.0e-6 * peak && i > last )
			{
				last = i;
			}
		}
	}
	plan.numPartitions = last < 0 ? 0 : last + 3;
	plan.tailCapped = plan.numPartitions > 400;
	if ( plan.tailCapped )
	{
		plan.numPartitions = 400;
	}
	return true;
}

void idSoundIRBuilder::InitStreams( unsigned int zoneSeed )
{
	// Low: sections 0-1; mid: 2-5; high: 6-7. State is separate per channel.
	SndIR_Butterworth4( false, 800.0, filterB, filterA );
	SndIR_Butterworth4( true, 800.0, filterB + 2, filterA + 2 );
	SndIR_Butterworth4( false, 8000.0, filterB + 4, filterA + 4 );
	SndIR_Butterworth4( true, 8000.0, filterB + 6, filterA + 6 );
	const uint32_t seed = ( uint32_t )zoneSeed * UINT32_C( 2654435761 );
	for ( int channel = 0; channel < 2; channel++ )
	{
		for ( int band = 0; band < 3; band++ )
		{
			const uint32_t mixed = sndIRSeeds[channel][band] ^ seed;
			noiseState[channel][band] = mixed != 0 ? mixed : sndIRSeeds[channel][band];
		}
	}
}

bool idSoundIRBuilder::BeginHistogram( const sndIRRecord_t& input, const sndIRHistogram_t& view, unsigned int seed )
{
	memset( this, 0, sizeof( *this ) );
	sndIRPlan_t plan;
	if ( !PlanHistogram( input, view, plan ) )
	{
		return false;
	}
	record = input;
	numPartitions = plan.numPartitions;
	tailCapped = plan.tailCapped;
	numBins = view.numBins;
	histogramMode = true;
	for ( int band = 0; band < 3; band++ )
	{
		memcpy( histogram[band], view.bins[band], numBins * sizeof( float ) );
		histogram[band][numBins] = view.continuationEnergy[band];
		decayStep[band] = view.continuationEnergy[band] == 0.0f ? 0.0 : pow( 10.0, -0.06 / ( double )input.decayTime[band] );
	}
	InitStreams( seed );
	SndIR_InitLevels( input, levels );
	levelsReady = numPartitions == 0;
	if ( levelsReady )
	{
		SndIR_FinishLevels( levels );
	}
	return true;
}

bool idSoundIRBuilder::WasTailCapped() const
{
	return tailCapped;
}

const unsigned char* idSoundIRBuilder::EncodedPartition() const
{
	return encodedReady ? encoded : NULL;
}

bool idSoundIRBuilder::GetEarlyLevels( sndIRLevel_t& out ) const
{
	if ( !levelsReady )
	{
		return false;
	}
	out = levels[0];
	return true;
}
bool idSoundIRBuilder::GetLateLevels( sndIRLevel_t& out ) const
{
	if ( !levelsReady )
	{
		return false;
	}
	out = levels[1];
	return true;
}
//puncho: R1b1 (DR-446), the stored IR's map and view; record fields read little-endian byte by byte.
static uint32_t SndIR_ReadU32( const unsigned char* p )
{
	uint32_t value = 0;
	for ( int b = 0; b < 4; b++ )
	{
		value |= ( uint32_t )p[b] << ( 8 * b );
	}
	return value;
}

static double SndIR_ReadDouble( const unsigned char* p )
{
	uint32_t bits[2];
	bits[0] = SndIR_ReadU32( p );
	bits[1] = SndIR_ReadU32( p + 4 );
	double value;
	memcpy( &value, bits, sizeof( value ) );
	return value;
}

sndIRStoredView_t::sndIRStoredView_t()
: samples( NULL ), sampleBytes( 0 ), seed( 0 ), numPartitions( 0 ),
  valid( false ), tailCapped( false ), early(), late()
{
}

bool sndIRStoredView_t::IsValid() const
{
	return valid;
}

sndIRStoredMap_t::sndIRStoredMap_t()
: section( NULL ), sectionBytes( 0 ), numZones( 0 )
{
}

bool sndIRStoredMap_t::IsValid() const
{
	return section != NULL;
}

int sndIRStoredMap_t::NumZones() const
{
	return section != NULL ? numZones : 0;
}

bool sndIRStoredMap_t::GetZoneIR( int zone, sndIRStoredView_t& out ) const
{
	if ( section == NULL || zone < 0 || zone >= numZones )
	{
		return false;
	}
	const unsigned char* record = section + 48 + 80 * zone;
	sndIRStoredView_t view;
	view.numPartitions = ( int )SndIR_ReadU32( record );
	view.tailCapped = SndIR_ReadU32( record + 4 ) != 0;
	const unsigned int offset = SndIR_ReadU32( record + 8 );
	view.seed = SndIR_ReadU32( record + 12 );
	const unsigned char* early = record + 16;
	view.early.energy = SndIR_ReadDouble( early );
	view.early.db = SndIR_ReadDouble( early + 8 );
	view.early.recordOffsetDb = SndIR_ReadDouble( early + 16 );
	const unsigned int earlyFlags = SndIR_ReadU32( early + 24 );
	view.early.silent = ( earlyFlags & 1u ) != 0;
	view.early.recordLevelValid = ( earlyFlags & 2u ) != 0;
	view.early.offsetValid = ( earlyFlags & 4u ) != 0;
	const unsigned char* late = record + 48;
	view.late.energy = SndIR_ReadDouble( late );
	view.late.db = SndIR_ReadDouble( late + 8 );
	view.late.recordOffsetDb = SndIR_ReadDouble( late + 16 );
	const unsigned int lateFlags = SndIR_ReadU32( late + 24 );
	view.late.silent = ( lateFlags & 1u ) != 0;
	view.late.recordLevelValid = ( lateFlags & 2u ) != 0;
	view.late.offsetValid = ( lateFlags & 4u ) != 0;
	if ( view.numPartitions > 0 )
	{
		view.samples = section + offset;
		view.sampleBytes = 1772u * ( unsigned int )view.numPartitions;
	}
	else
	{
		view.samples = NULL;
		view.sampleBytes = 0;
	}
	view.valid = true;
	out = view;
	return true;
}

bool idSoundIRBuilder::PlanStored( const sndIRStoredView_t& view, sndIRPlan_t& plan )
{
	if ( !view.IsValid() )
	{
		plan.numPartitions = 0;
		plan.tailCapped = false;
		return false;
	}
	plan.numPartitions = view.numPartitions;
	plan.tailCapped = view.tailCapped;
	return true;
}

bool idSoundIRBuilder::ReadStoredLevels( const sndIRStoredView_t& view, sndIRLevel_t& early, sndIRLevel_t& late )
{
	if ( !view.IsValid() )
	{
		return false;
	}
	early = view.early;
	late = view.late;
	return true;
}

bool idSoundIRBuilder::BeginStored( const sndIRStoredView_t& view )
{
	storedMode = false;
	storedSamples = NULL;
	partitionsDone = 0;
	encodedReady = false;
	numBins = 0;
	histogramMode = false;
	if ( !view.IsValid() )
	{
		numPartitions = 0;
		tailCapped = false;
		levelsReady = false;
		return false;
	}
	storedMode = true;
	storedSamples = view.samples;
	numPartitions = view.numPartitions;
	tailCapped = view.tailCapped;
	levels[0] = view.early;
	levels[1] = view.late;
	levelsReady = true;
	return true;
}
#endif
