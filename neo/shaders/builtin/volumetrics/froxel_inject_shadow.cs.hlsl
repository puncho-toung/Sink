// froxel_inject_shadow.cs.hlsl - the inject's span forms with the fog's self-shadow ( track M, the look bite, 2026-12-02 ):
// froxel_inject.cs.hlsl compiled with FROXEL_MEDIA_SPAN 1 and FROXEL_MEDIA_SHADOW 1, so that every other inject blob stays as it
// was. Each light record's addition to a sample ( not the sun's ) is dimmed by the placed volumes' fog between the sample and
// the light ( renderer/Passes/FroxelMediaLayers.cpp runs it with r_volumetricMediaSelfShadow 1 ).

#define FROXEL_MEDIA_SPAN 1
#define FROXEL_MEDIA_SHADOW 1
#define MEDIA_LAYERS_LOOK 1
#define MEDIA_LAYERS_BILLOW 1		// lane L S1: the billows' plane ( the core's MEDIA_NOISE_PLANE )
#define ML_MAX_STEPS 4
#include "builtin/volumetrics/froxel_inject.cs.hlsl"
