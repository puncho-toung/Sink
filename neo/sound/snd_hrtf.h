// CIPIC-124 measured HRIR table interface and 1st-order Ambisonic (ACN/SN3D max-rE) cube quadrature fold.
// Plain C++, no engine state, no heap allocations; uses the frozen TOOLS/conv/hrtfdemo/hrtf_table_cipic124.cpp payload.
#ifndef __SND_HRTF_H__
#define __SND_HRTF_H__

#include <stdint.h>

#define SND_HRTF_RATE		44100
#define SND_HRTF_EARS		2
#define SND_HRTF_DIRS		1250
#define SND_HRTF_TAPS		200
#define SND_HRTF_EQ_TAPS	128
#define SND_HRTF_FIELD_TAPS	( SND_HRTF_TAPS + SND_HRTF_EQ_TAPS - 1 )	// 327 taps after common minimum-phase diffuse-field EQ
#define SND_HRTF_CHANNELS	4	// ACN order: 0=W, 1=Y(+left), 2=Z(+up), 3=X(+forward)

// Frozen CIPIC subject 124 dataset compiled from TOOLS/conv/hrtfdemo/hrtf_table_cipic124.cpp.
extern const float hrtfTable_cipic124[SND_HRTF_EARS][SND_HRTF_DIRS][SND_HRTF_TAPS];
extern const uint64_t hrtfTableFnv_cipic124;

// Returns pointer to 200 taps for (ear, dir), or NULL if out of range.
const float* SndHrtf_Taps( int ear, int direction );

// Folds the 8 max-rE cube virtual speaker HRIRs into 8x327-tap diffuse-field-equalized FOA-to-ear filters
// normalized so own-room (W+Y, W-Y) unit white noise has total ear power 2.0 (matching stereo).
// If QOut != NULL, writes the exact 4x4 energy Gram matrix Q[k][l] = sum_{e,t} F[e][k][t]*F[e][l][t].
bool SndHrtf_BuildField( float out[SND_HRTF_EARS][SND_HRTF_CHANNELS][SND_HRTF_FIELD_TAPS], double QOut[SND_HRTF_CHANNELS][SND_HRTF_CHANNELS] );

// Decoded output power of a 4-channel encode vector/matrix under Q.
double SndHrtf_DecodedPower2( const float encode[2][4], const double Q[4][4] );

// Copies the cached 4x4 CIPIC-124 field energy Gram matrix Q (computed once from SndHrtf_BuildField).
void SndHrtf_GetFieldQ( double QOut[SND_HRTF_CHANNELS][SND_HRTF_CHANNELS] );

#endif /* !__SND_HRTF_H__ */
