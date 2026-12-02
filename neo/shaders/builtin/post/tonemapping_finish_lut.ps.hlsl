// tonemapping_finish_lut.ps.hlsl - TRACK K ( WP-K1 ): the LUT variant of the FINISH program: tonemapping.ps.hlsl compiled with FINISH and LUT on, the table read after the
// response and before the grain and the dither. Macros and constants as tonemapping_finish's ( 96 bytes )

#define FINISH 1
#define LUT 1
#include "tonemapping.ps.hlsl"
