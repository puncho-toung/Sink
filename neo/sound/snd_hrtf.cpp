// CIPIC-124 1st-order Ambisonic (ACN/SN3D max-rE cube quadrature) binaural filter folding.
// Compiles without precompiled.h, /fp:precise / -ffp-contract=off.
#include "snd_hrtf.h"
#include <math.h>
#include <string.h>

const float* SndHrtf_Taps( int ear, int direction )
{
	if( ear < 0 || ear >= SND_HRTF_EARS || direction < 0 || direction >= SND_HRTF_DIRS )
	{
		return NULL;
	}
	return hrtfTable_cipic124[ear][direction];
}

static void SndHrtf_Radix2FFT( double* re, double* im, int n, bool inverse )
{
	for( int i = 1, j = 0; i < n; i++ )
	{
		int bit = n >> 1;
		for( ; ( j & bit ) != 0; bit >>= 1 )
		{
			j ^= bit;
		}
		j ^= bit;
		if( i < j )
		{
			const double tr = re[i]; re[i] = re[j]; re[j] = tr;
			const double ti = im[i]; im[i] = im[j]; im[j] = ti;
		}
	}
	const double twoPi = 6.28318530717958647692;
	for( int len = 2; len <= n; len <<= 1 )
	{
		const double ang = ( inverse ? twoPi : -twoPi ) / ( double )len;
		const double wLenRe = cos( ang );
		const double wLenIm = sin( ang );
		const int half = len >> 1;
		for( int i = 0; i < n; i += len )
		{
			double wRe = 1.0, wIm = 0.0;
			for( int j = 0; j < half; j++ )
			{
				const int u = i + j;
				const int v = u + half;
				const double vr = re[v] * wRe - im[v] * wIm;
				const double vi = re[v] * wIm + im[v] * wRe;
				re[v] = re[u] - vr;
				im[v] = im[u] - vi;
				re[u] += vr;
				im[u] += vi;
				const double nextRe = wRe * wLenRe - wIm * wLenIm;
				wIm = wRe * wLenIm + wIm * wLenRe;
				wRe = nextRe;
			}
		}
	}
	if( inverse )
	{
		const double invN = 1.0 / ( double )n;
		for( int i = 0; i < n; i++ )
		{
			re[i] *= invN;
			im[i] *= invN;
		}
	}
}

bool SndHrtf_BuildField( float out[SND_HRTF_EARS][SND_HRTF_CHANNELS][SND_HRTF_FIELD_TAPS], double QOut[SND_HRTF_CHANNELS][SND_HRTF_CHANNELS] )
{
	if( out == NULL )
	{
		return false;
	}

	// Exact 8 cube corners u_v = (sx, sy, sz) / sqrt(3), v bit0=x, bit1=y, bit2=z (+1 if set, -1 if clear).
	// phi = asin(-sy / sqrt(3)) = +/- 35.26438968275465 deg lies strictly between CIPIC rings +/-35 and +/-40.
	// theta = 180 + atan2(-sx, sz) = {45, 135, 225, 315} deg lies exactly on CIPIC elevation samples k = {0, 16, 32, 48}.
	const double degPerRad = 180.0 / 3.14159265358979323846;
	const double phiMag = asin( 1.0 / sqrt( 3.0 ) ) * degPerRad;	// 35.26438968275465...
	const double wPos = ( phiMag - 35.0 ) / 5.0;				// ~0.052877936551 (between +35 ring 19 and +40 ring 20)
	const double wNeg = ( -phiMag - ( -40.0 ) ) / 5.0;			// ~0.947122063449 (between -40 ring 4 and -35 ring 5)

	double Fraw[SND_HRTF_EARS][SND_HRTF_CHANNELS][SND_HRTF_TAPS];
	memset( Fraw, 0, sizeof( Fraw ) );

	for( int v = 0; v < 8; v++ )
	{
		const double sx = ( v & 1 ) ? 1.0 : -1.0;
		const double sy = ( v & 2 ) ? 1.0 : -1.0;
		const double sz = ( v & 4 ) ? 1.0 : -1.0;

		// Elevation sample index k on the 50-sample CIPIC ring:
		// (sx, sz): (-,-)->48, (+,-)->0, (-,+)->32, (+,+)->16
		const int k = ( sz < 0.0 ) ? ( sx < 0.0 ? 48 : 0 ) : ( sx < 0.0 ? 32 : 16 );
		const int loIdx = ( sy > 0.0 ? 4 : 19 ) * 50 + k;
		const int hiIdx = loIdx + 50;
		const double hiW = ( sy > 0.0 ) ? wNeg : wPos;
		const double loW = 1.0 - hiW;

		// Max-rE ACN/SN3D virtual speaker row: d_v = (1/8) * [1, sy, sz, sx]
		const double d[SND_HRTF_CHANNELS] = { 0.125, 0.125 * sy, 0.125 * sz, 0.125 * sx };

		for( int e = 0; e < SND_HRTF_EARS; e++ )
		{
			const float* hLo = hrtfTable_cipic124[e][loIdx];
			const float* hHi = hrtfTable_cipic124[e][hiIdx];
			for( int t = 0; t < SND_HRTF_TAPS; t++ )
			{
				const double h = loW * ( double )hLo[t] + hiW * ( double )hHi[t];
				for( int ch = 0; ch < SND_HRTF_CHANNELS; ch++ )
				{
					Fraw[e][ch][t] += d[ch] * h;
				}
			}
		}
	}

	// Common minimum-phase diffuse-field EQ across all 8 folded filters so the 8-corner ITD sum
	// stays tonally flat (preserving ITD/ILD identically across ears and channels).
	// Consistent with full-width diffuse FOA (E[W^2]=E[Y^2]=E[Z^2]=E[X^2], c=1.0).
	static const int EQ_FFT = 512;
	static const int EQ_HALF = EQ_FFT / 2;
	double power[EQ_HALF + 1];
	memset( power, 0, sizeof( power ) );
	double re[EQ_FFT], im[EQ_FFT];
	for( int e = 0; e < SND_HRTF_EARS; e++ )
	{
		for( int ch = 0; ch < SND_HRTF_CHANNELS; ch++ )
		{
			memset( re, 0, sizeof( re ) );
			memset( im, 0, sizeof( im ) );
			for( int t = 0; t < SND_HRTF_TAPS; t++ )
			{
				re[t] = Fraw[e][ch][t];
			}
			SndHrtf_Radix2FFT( re, im, EQ_FFT, false );
			for( int k = 0; k <= EQ_HALF; k++ )
			{
				power[k] += re[k] * re[k] + im[k] * im[k];
			}
		}
	}

	// 1/3-octave arithmetic power smoothing, geometric-mean reference over 200 Hz..2 kHz, smooth LF hold below ~172 Hz (bin 2).
	const double thirdOct = 1.122462048309373;	// 2^(1/6)
	double smoothP[EQ_HALF + 1];
	for( int k = 1; k <= EQ_HALF; k++ )
	{
		int lo = ( int )floor( ( double )k / thirdOct );
		int hi = ( int )ceil( ( double )k * thirdOct );
		if( lo < 1 ) { lo = 1; }
		if( hi > EQ_HALF ) { hi = EQ_HALF; }
		double s = 0.0;
		for( int j = lo; j <= hi; j++ )
		{
			s += power[j];
		}
		smoothP[k] = s / ( double )( hi - lo + 1 );
	}
	smoothP[0] = smoothP[1];

	double refLogSum = 0.0;
	int refCount = 0;
	for( int k = 3; k <= 23; k++ )	// ~258 Hz .. 1981 Hz at 44100/512 Hz/bin
	{
		const double p = smoothP[k] > 1.0e-30 ? smoothP[k] : 1.0e-30;
		refLogSum += log( p );
		refCount++;
	}
	const double pRef = exp( refLogSum / ( double )refCount );
	const double eqMin = pow( 10.0, -12.0 / 20.0 );
	const double eqMax = pow( 10.0, 12.0 / 20.0 );

	memset( re, 0, sizeof( re ) );
	memset( im, 0, sizeof( im ) );
	for( int k = 0; k <= EQ_HALF; k++ )
	{
		const double pEff = ( k < 2 ) ? smoothP[2] : smoothP[k];
		const double pSafe = pEff > 1.0e-30 ? pEff : 1.0e-30;
		double gBin = sqrt( pRef / pSafe );
		if( gBin < eqMin ) { gBin = eqMin; }
		if( gBin > eqMax ) { gBin = eqMax; }
		const double lg = log( gBin );
		re[k] = lg;
		if( k > 0 && k < EQ_HALF )
		{
			re[EQ_FFT - k] = lg;
		}
	}
	// Real-cepstrum minimum-phase filter (128 taps with 8-tap half-Hann tail fade).
	SndHrtf_Radix2FFT( re, im, EQ_FFT, true );
	for( int k = 1; k < EQ_HALF; k++ )
	{
		re[k] *= 2.0;
	}
	for( int k = EQ_HALF + 1; k < EQ_FFT; k++ )
	{
		re[k] = 0.0;
	}
	memset( im, 0, sizeof( im ) );
	SndHrtf_Radix2FFT( re, im, EQ_FFT, false );
	for( int k = 0; k < EQ_FFT; k++ )
	{
		const double mag = exp( re[k] );
		const double ph = im[k];
		re[k] = mag * cos( ph );
		im[k] = mag * sin( ph );
	}
	SndHrtf_Radix2FFT( re, im, EQ_FFT, true );

	double hEq[SND_HRTF_EQ_TAPS];
	const double pi = 3.14159265358979323846;
	for( int t = 0; t < SND_HRTF_EQ_TAPS; t++ )
	{
		double w = 1.0;
		if( t >= SND_HRTF_EQ_TAPS - 8 )
		{
			w = 0.5 * ( 1.0 + cos( pi * ( double )( t - ( SND_HRTF_EQ_TAPS - 9 ) ) / 9.0 ) );
		}
		hEq[t] = re[t] * w;
	}

	double Feq[SND_HRTF_EARS][SND_HRTF_CHANNELS][SND_HRTF_FIELD_TAPS];
	memset( Feq, 0, sizeof( Feq ) );
	for( int e = 0; e < SND_HRTF_EARS; e++ )
	{
		for( int ch = 0; ch < SND_HRTF_CHANNELS; ch++ )
		{
			for( int t = 0; t < SND_HRTF_TAPS; t++ )
			{
				const double ft = Fraw[e][ch][t];
				for( int k = 0; k < SND_HRTF_EQ_TAPS; k++ )
				{
					Feq[e][ch][t + k] += ft * hEq[k];
				}
			}
		}
	}

	// Normalize by single scalar g so own-room (W+Y, W-Y) unit white noise has total ear power 2.0 (matches stereo).
	double ownEnergy = 0.0;
	for( int e = 0; e < SND_HRTF_EARS; e++ )
	{
		for( int t = 0; t < SND_HRTF_FIELD_TAPS; t++ )
		{
			const double fw = Feq[e][0][t];
			const double fy = Feq[e][1][t];
			ownEnergy += fw * fw + fy * fy;
		}
	}
	if( !( ownEnergy > 0.0 ) || !isfinite( ownEnergy ) )
	{
		return false;
	}
	const double g = 1.0 / sqrt( ownEnergy );
	for( int e = 0; e < SND_HRTF_EARS; e++ )
	{
		for( int ch = 0; ch < SND_HRTF_CHANNELS; ch++ )
		{
			for( int t = 0; t < SND_HRTF_FIELD_TAPS; t++ )
			{
				out[e][ch][t] = ( float )( g * Feq[e][ch][t] );
			}
		}
	}

	if( QOut != NULL )
	{
		for( int k = 0; k < SND_HRTF_CHANNELS; k++ )
		{
			for( int l = 0; l < SND_HRTF_CHANNELS; l++ )
			{
				double sum = 0.0;
				for( int e = 0; e < SND_HRTF_EARS; e++ )
				{
					for( int t = 0; t < SND_HRTF_FIELD_TAPS; t++ )
					{
						sum += ( double )out[e][k][t] * ( double )out[e][l][t];
					}
				}
				QOut[k][l] = sum;
			}
		}
	}
	return true;
}

double SndHrtf_DecodedPower2( const float encode[2][4], const double Q[4][4] )
{
	double power = 0.0;
	for( int o = 0; o < 2; o++ )
	{
		for( int k = 0; k < 4; k++ )
		{
			for( int l = 0; l < 4; l++ )
			{
				power += ( double )encode[o][k] * Q[k][l] * ( double )encode[o][l];
			}
		}
	}
	return power;
}

void SndHrtf_GetFieldQ( double QOut[SND_HRTF_CHANNELS][SND_HRTF_CHANNELS] )
{
	struct cachedQ_t
	{
		double Q[SND_HRTF_CHANNELS][SND_HRTF_CHANNELS];
		cachedQ_t()
		{
			memset( Q, 0, sizeof( Q ) );
			float taps[SND_HRTF_EARS][SND_HRTF_CHANNELS][SND_HRTF_FIELD_TAPS];
			SndHrtf_BuildField( taps, Q );
		}
	};
	static const cachedQ_t cached;
	memcpy( QOut, cached.Q, sizeof( cached.Q ) );
}
