// tonemapping_lut.ps.hlsl - TRACK K ( WP-K1 ): the tonemap pass's LUT variant: tonemapping.ps.hlsl compiled with LUT on, the map's colour table read with one 3D tap
// after the ACES curve and the gamma, in the main view only. Macros and constants as tonemapping's ( 80 bytes ); t2 is the 32^3 table

#define LUT 1
#include "tonemapping.ps.hlsl"
