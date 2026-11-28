// tonemapping_bloom_finish.ps.hlsl - TRACK J ( WP-J3 ): the FINISH variant of the bloom program, tonemapping.ps.hlsl
// compiled with BLOOM and FINISH on: the bloom mix before the exposure, then FINISH after the gamma, for the main view
// only. Macros as tonemapping_bloom's; constants the bloom's 128 bytes plus FINISH's 16 ( 144 in all )

#define BLOOM 1
#define FINISH 1
#include "tonemapping.ps.hlsl"
