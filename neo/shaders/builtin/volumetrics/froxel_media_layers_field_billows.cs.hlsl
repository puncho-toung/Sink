// froxel_media_layers_field_billows.cs.hlsl - the field kernel that also writes the billows' plane ( track M, lane L S1; the owner's ruling
// 7, "Shade the billows: go on, shade the billows" ): froxel_media_layers_field.cs.hlsl compiled with FROXEL_MEDIA_BILLOWS 1, so that the
// field kernel without it is the field kernel before the billows ( the S1 review's finding 3 ). renderer/Passes/FroxelMediaLayers.cpp runs
// it only where the billows run: the self-shadow on, r_fieldFogBillows 1, and a listed layer the billows take ( finding 6 ).

#define FROXEL_MEDIA_BILLOWS 1
#include "builtin/volumetrics/froxel_media_layers_field.cs.hlsl"
