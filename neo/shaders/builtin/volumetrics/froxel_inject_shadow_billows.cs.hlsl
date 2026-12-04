// froxel_inject_shadow_billows.cs.hlsl - the self-shadow forms with the billows shaded ( track M, lane L S1; the owner's ruling 7, "Shade
// the billows: go on, shade the billows" ): froxel_inject_shadow.cs.hlsl compiled with FROXEL_MEDIA_BILLOWS 1, so that the self-shadow forms
// without it hold none of the billows' code ( the S1 review's finding 3: r_fieldFogBillows 0, and every view whose layers the billows never
// take, runs those forms ). renderer/Passes/FroxelMediaLayers.cpp runs these only where the billows' field kernel
// ( froxel_media_layers_field_billows.cs.hlsl ) wrote the billows' plane in the same view.

#define FROXEL_MEDIA_BILLOWS 1
#include "builtin/volumetrics/froxel_inject_shadow.cs.hlsl"
