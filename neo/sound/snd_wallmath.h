//puncho - W1-R: shared arithmetic only, also compiled by the offline mixer host.
#ifndef __SND_WALLMATH_H__
#define __SND_WALLMATH_H__

#include <float.h>
#include <math.h>

static inline bool SndWall_Finite( const float value )
{
	return value >= -FLT_MAX && value <= FLT_MAX;
}

// False invalidates the whole ray, including any surfaces already accumulated.
static inline bool SndWall_SurfaceLoss( const float transmission[2], float loss[2] )
{
	loss[0] = loss[1] = 0.0f;
	float result[2];
	for( int b = 0; b < 2; b++ )
	{
		if( !SndWall_Finite( transmission[b] ) || transmission[b] < 0.0f )
		{
			return false;
		}
		result[b] = transmission[b] <= 0.000001f ? 60.0f : -10.0f * log10f( transmission[b] );
		if( !SndWall_Finite( result[b] ) )
		{
			return false;
		}
		result[b] = result[b] < 0.0f ? 0.0f : ( result[b] > 60.0f ? 60.0f : result[b] );
	}
	loss[0] = result[0];
	loss[1] = result[1];
	return true;
}

static inline bool SndWall_RayTotal( const float sum[2], const float scale, const float limit, float loss[2] )
{
	loss[0] = loss[1] = 0.0f;
	if( !SndWall_Finite( scale ) || !SndWall_Finite( limit ) || scale < 0.0f || limit < 0.0f )
	{
		return false;
	}
	float result[2];
	for( int b = 0; b < 2; b++ )
	{
		if( !SndWall_Finite( sum[b] ) || sum[b] < 0.0f )
		{
			return false;
		}
		const float scaled = sum[b] * scale;
		if( !SndWall_Finite( scaled ) )
		{
			return false;
		}
		result[b] = scaled < limit ? scaled : limit;
	}
	loss[0] = result[0];
	loss[1] = result[1];
	return true;
}

//puncho - CR3 (CR3-DESIGN D2): the power mean of the 1 or 4 rays in each band, SndWall_Targets' first half split out for the
// route legs (snd_occlusion.cpp's WallLeg); false on any invalid ray or intermediate, combined then unwritten
static inline bool SndWall_Mean( const float loss[][2], const int count, float combined[2] )
{
	if( count != 1 && count != 4 )
	{
		return false;
	}
	float mean[2];
	for( int b = 0; b < 2; b++ )
	{
		float power = 0.0f;
		for( int i = 0; i < count; i++ )
		{
			if( !SndWall_Finite( loss[i][b] ) || loss[i][b] < 0.0f )
			{
				return false;
			}
			power += powf( 10.0f, -loss[i][b] * 0.1f );
		}
		if( power <= 0.0f || !SndWall_Finite( power ) )
		{
			return false;
		}
		mean[b] = -10.0f * log10f( power / count );
		if( !SndWall_Finite( mean[b] ) )
		{
			return false;
		}
		// Clear rays produce positive zero, including the all-clear case.
		if( mean[b] <= 0.0f ) { mean[b] = 0.0f; }
	}
	combined[0] = mean[0];
	combined[1] = mean[1];
	return true;
}

//puncho - CR3: SndWall_Targets' second half, the level and the low-pass fitted from the two bands' means
static inline bool SndWall_Fit( const float combined[2], const float muffle, const float minCutoff, float& level, float& occlusion )
{
	level = occlusion = 0.0f;
	if( !SndWall_Finite( muffle ) || !SndWall_Finite( minCutoff ) || muffle < 0.0f || minCutoff <= 0.0f )
	{
		return false;
	}
	const float delta = muffle * ( combined[1] - combined[0] );
	if( !SndWall_Finite( delta ) ) { return false; }
	float filter = 0.0f;
	if( delta > 0.0f )
	{
		const float excess = powf( 10.0f, delta * 0.1f ) - 1.0f;
		if( !SndWall_Finite( excess ) ) { return false; }
		if( excess > 0.0f )
		{
			const float cutoff = 2500.0f / sqrtf( excess );
			if( !SndWall_Finite( cutoff ) ) { return false; }
			filter = 1000.0f / ( cutoff > minCutoff ? cutoff : minCutoff );
			if( !SndWall_Finite( filter ) ) { return false; }
		}
	}
	level = combined[0];
	occlusion = filter;
	return true;
}

// Convert between reciprocal-cutoff occlusion (1000 / cutoff_Hz) and 2.5 kHz band-excess dB
// so filter smoothing glides smoothly in dB domain instead of slamming cutoff on frame 1.
static inline float SndWall_DeltaDbFromOcc( const float occ )
{
	if( !SndWall_Finite( occ ) || !( occ > 0.0f ) )
	{
		return 0.0f;
	}
	const float ratio = 2.5f * occ;
	const float db = 10.0f * log10f( 1.0f + ratio * ratio );
	return SndWall_Finite( db ) && db > 0.0f ? db : 0.0f;
}

static inline float SndWall_OccFromDeltaDb( const float deltaDb, const float minCutoff )
{
	if( !SndWall_Finite( deltaDb ) || !( deltaDb > 0.0f ) || !SndWall_Finite( minCutoff ) || !( minCutoff > 0.0f ) )
	{
		return 0.0f;
	}
	const float excess = powf( 10.0f, deltaDb * 0.1f ) - 1.0f;
	if( !SndWall_Finite( excess ) || !( excess > 0.0f ) )
	{
		return 0.0f;
	}
	const float cutoff = 2500.0f / sqrtf( excess );
	if( !SndWall_Finite( cutoff ) )
	{
		return 0.0f;
	}
	const float clamped = ( cutoff > minCutoff ) ? cutoff : minCutoff;
	const float occ = 1000.0f / clamped;
	return SndWall_Finite( occ ) && occ > 0.0f ? occ : 0.0f;
}

//puncho - NPD: (NP-DESIGN r2 section 6) Maekawa / ISO 9613-2 single- and double-edge diffraction loss,
// 72..96 u power fade, and power-sum combination with the centre ray's through-wall loss.
static inline float SndWall_MaekawaLoss( const float deltaM, const float lambdaM, const float edgeSpanM = 0.0f )
{
	if( !SndWall_Finite( deltaM ) || deltaM <= 0.0f || !SndWall_Finite( lambdaM ) || lambdaM <= 0.0f )
	{
		return 0.0f;
	}
	// ISO 9613-2 double-diffraction factor C3 (1.0 for single edge e == 0, rising smoothly to 3.0 for thick walls e >> 5*lambda).
	float c3 = 1.0f;
	if( SndWall_Finite( edgeSpanM ) && edgeSpanM > 0.0f )
	{
		const float invR = edgeSpanM / ( 5.0f * lambdaM );
		const float invR2 = invR * invR;
		c3 = ( invR2 + 1.0f ) / ( invR2 * ( 1.0f / 3.0f ) + 1.0f );
		if( !SndWall_Finite( c3 ) || c3 < 1.0f ) { c3 = 1.0f; }
		if( c3 > 3.0f ) { c3 = 3.0f; }
	}
	// Smooth cap: 20 dB at C3 = 1 (single edge) rising continuously to 25 dB at C3 = 3 (thick barrier).
	const float capDb = 20.0f + 2.5f * ( c3 - 1.0f );
	const float capPow = powf( 10.0f, 0.1f * capDb );
	const float maxN = ( capPow - 3.0f ) / ( 20.0f * c3 );
	if( deltaM >= 0.5f * maxN * lambdaM )
	{
		return capDb;
	}
	const float N = ( 2.0f * deltaM ) / lambdaM;
	if( !SndWall_Finite( N ) || N <= 0.0f )
	{
		return 0.0f;
	}
	// Linear ramp from 0 dB at N=0 to 10*log10(3 + 2*C3) at N=0.1 for exact C0 continuity across all C3.
	const float kneeDb = 10.0f * log10f( 3.0f + 2.0f * c3 );
	const float loss = ( N < 0.1f ) ? ( ( N * 10.0f ) * kneeDb ) : ( 10.0f * log10f( 3.0f + 20.0f * N * c3 ) );
	if( !SndWall_Finite( loss ) || loss <= 0.0f )
	{
		return 0.0f;
	}
	return loss > capDb ? capDb : loss;
}

static inline float SndWall_EdgeFade( const float edgeDistUnits )
{
	if( !SndWall_Finite( edgeDistUnits ) || edgeDistUnits >= 96.0f )
	{
		return 0.0f;
	}
	if( edgeDistUnits <= 72.0f )
	{
		return 1.0f;
	}
	return ( 96.0f - edgeDistUnits ) / 24.0f;
}

static inline bool SndWall_CombineEdgePower( const float throughDb[2], const float pRound[2], const float maxLossDb, float out[2] )
{
	if( !SndWall_Finite( maxLossDb ) || maxLossDb < 0.0f )
	{
		return false;
	}
	float combined[2];
	for( int b = 0; b < 2; b++ )
	{
		if( !SndWall_Finite( throughDb[b] ) || throughDb[b] < 0.0f || !SndWall_Finite( pRound[b] ) || pRound[b] < 0.0f )
		{
			return false;
		}
		const float pThrough = powf( 10.0f, -0.1f * throughDb[b] );
		const float pTotal = pThrough + pRound[b];
		if( !SndWall_Finite( pTotal ) || pTotal <= 0.0f )
		{
			return false;
		}
		float db = -10.0f * log10f( pTotal );
		if( !SndWall_Finite( db ) )
		{
			return false;
		}
		if( db < 0.0f ) { db = 0.0f; }
		if( db > maxLossDb ) { db = maxLossDb; }
		combined[b] = db;
	}
	out[0] = combined[0];
	out[1] = combined[1];
	return true;
}

static inline bool SndWall_CombineEdge( const float throughDb[2], const float deltaM, const float edgeDistUnits,
	const float maxLossDb, float out[2], const float edgeSpanM = 0.0f )
{
	static const float lambdaM[2] = { 0.86f, 0.137f };	// 400 Hz and 2.5 kHz in air
	if( !SndWall_Finite( deltaM ) || !SndWall_Finite( edgeDistUnits ) || !SndWall_Finite( maxLossDb ) || maxLossDb < 0.0f )
	{
		return false;
	}
	const float fadeW = SndWall_EdgeFade( edgeDistUnits );
	float pRound[2];
	for( int b = 0; b < 2; b++ )
	{
		const float edgeDb = SndWall_MaekawaLoss( deltaM, lambdaM[b], edgeSpanM );
		pRound[b] = ( fadeW > 0.0f ) ? ( fadeW * powf( 10.0f, -0.1f * edgeDb ) ) : 0.0f;
	}
	return SndWall_CombineEdgePower( throughDb, pRound, maxLossDb, out );
}

// On any invalid input or intermediate, both emitter targets remain direct.
//puncho - CR3: the two halves above, in their order of build 179 (the cvars tested first), bit for bit its results
static inline bool SndWall_Targets( const float loss[][2], const int count, const float muffle,
	const float minCutoff, float& level, float& occlusion )
{
	level = occlusion = 0.0f;
	if( ( count != 1 && count != 4 ) || !SndWall_Finite( muffle ) || !SndWall_Finite( minCutoff ) ||
		muffle < 0.0f || minCutoff <= 0.0f )
	{
		return false;
	}
	float combined[2];
	return SndWall_Mean( loss, count, combined ) && SndWall_Fit( combined, muffle, minCutoff, level, occlusion );
}

#endif /* !__SND_WALLMATH_H__ */
