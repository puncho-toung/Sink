// froxel_media_layers_look.cs.hlsl - the layer kernel with the look bite's options ( track M, 2026-12-02 ): froxel_media_layers.cs.hlsl
// compiled with MEDIA_LAYERS_LOOK 1 and up to 16 steps a slice, so that the M1c kernel's blob stays as it was. The adapter
// ( renderer/Passes/FroxelMediaLayers.cpp ) runs it only where an option is off its default: more steps a slice, the step
// rule's tolerance, the cut detail held over the piece, or a layer with a look key ( penumbra, falloff, tail, outline noise,
// the edge noise to the outline ).

#define MEDIA_LAYERS_LOOK 1
#define ML_BAND_KNOTS 1		// lane L S1 fix, step a only ( as l:S1 ): the S1 review's finding 4 takes it out in step b
#define ML_MAX_STEPS 16
#include "builtin/volumetrics/froxel_media_layers.cs.hlsl"
