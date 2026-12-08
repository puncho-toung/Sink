// froxel_inject_shadow_billows.cs.hlsl - the self-shadow forms with the billows shaded ( track M; lane L S1, the owner's ruling 7, "Shade
// the billows: go on, shade the billows"; rebuilt in lane L B2, the owner's ruling 37, "Shaded billows: rebuild them the right way, then
// show me" ): froxel_inject_shadow.cs.hlsl compiled with FROXEL_MEDIA_BILLOWS 1 and the core's ML_BILLOWS 1, so that the self-shadow forms
// without it hold none of the billows' code ( r_fieldFogBillows 0, and every view without the map-wide mist's top noise, runs those forms ).
// renderer/Passes/FroxelMediaLayers.cpp runs these only where the map of the mist's top ( froxel_billow_map.cs.hlsl ) holds for the view.

// Wave 5A: include-stamp for direct shadow-cache sampling (t15).
#define FROXEL_MEDIA_BILLOWS 1
#define ML_BILLOWS 1
#include "builtin/volumetrics/froxel_inject_shadow.cs.hlsl"
