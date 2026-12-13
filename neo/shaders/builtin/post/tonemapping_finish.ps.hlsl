// tonemapping_finish.ps.hlsl - TRACK J ( WP-J3 ): the tonemap pass's FINISH variant, tonemapping.ps.hlsl compiled with
// FINISH on: after the gamma, today's tone response as a curve, the grain and the 8-bit dither, for the main view only.
// The cfg fixes SOURCE_ARRAY and QUAD_Z to 0 for it and carries the tonemapping pixel shader's other macros, so the pass
// draws it with the same vertex shader and the same constants plus FINISH's 16 bytes ( 96 in all )

#define FINISH 1
#include "tonemapping.ps.hlsl"
