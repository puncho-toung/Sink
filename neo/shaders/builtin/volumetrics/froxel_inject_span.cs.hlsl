// froxel_inject_span.cs.hlsl - the froxel inject's span forms ( track M, WP-M1b ): froxel_inject.cs.hlsl compiled with
// FROXEL_MEDIA_SPAN 1, so that its own blob stays as it was. The pass runs these forms in a view whose media pass summed
// placed volumes ( renderer/Passes/FroxelMediaLayers.cpp ): the depth jitter is narrowed into the span of the slice the
// volumes' layers occupy ( t17 ), and a placed volume's moved box is met by the slice's piece of the column's ray.

// Wave 5A: include-stamp for direct shadow-cache sampling (t15).
#define FROXEL_MEDIA_SPAN 1
#include "builtin/volumetrics/froxel_inject.cs.hlsl"
