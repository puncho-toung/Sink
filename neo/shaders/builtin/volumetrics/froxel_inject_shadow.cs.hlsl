// froxel_inject_shadow.cs.hlsl - the inject's span forms with the fog's self-shadow ( track M, the look bite, 2026-12-02 ):
// froxel_inject.cs.hlsl compiled with FROXEL_MEDIA_SPAN 1 and FROXEL_MEDIA_SHADOW 1, so that every other inject blob stays as it
// was. Each light record's addition to a sample ( not the sun's ) is dimmed by the placed volumes' fog between the sample and
// the light ( renderer/Passes/FroxelMediaLayers.cpp runs it with r_volumetricMediaSelfShadow 1 ).

// Wave 5A: include-stamp for direct shadow-cache sampling (t15).
#define FROXEL_MEDIA_SPAN 1
#define FROXEL_MEDIA_SHADOW 1
#define MEDIA_LAYERS_LOOK 1
// lane L S1 ( review 2, finding 4 ): the march's knots at a penumbra band's inner edge, here alone, where a lamp's segment is long; the field
// and look kernels' pieces are a slice long and keep the march as it was ( the S1 review's finding 4 )
#define ML_BAND_KNOTS 1
#define ML_MAX_STEPS 4
#define ML_NO_NOISE 1
#include "builtin/volumetrics/froxel_inject.cs.hlsl"
