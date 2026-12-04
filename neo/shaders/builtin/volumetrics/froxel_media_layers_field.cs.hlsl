// froxel_media_layers_field.cs.hlsl - the layer kernel for fog placements ( track M, WP-B1: the unified design's 3.6 ):
// froxel_media_layers.cs.hlsl with the look bite's options and MEDIA_LAYERS_FIELD 1: the map's blanket outside the group's
// 64-volume mask, the innermost rule among placements, the froxel at its column's farthest surface solved for that surface and
// the light samples' spans kept in front of it. The adapter runs it in every view whose list holds a placement or the blanket;
// the M1c and look kernels' blobs stay as they were.

#define MEDIA_LAYERS_LOOK 1
#define ML_BAND_KNOTS 1		// lane L S1 fix, step a only ( as l:S1 ): the S1 review's finding 4 takes it out in step b
#define MEDIA_LAYERS_FIELD 1
#define ML_MAX_STEPS 16
#include "builtin/volumetrics/froxel_media_layers.cs.hlsl"
