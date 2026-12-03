// froxel_media_place.cs.hlsl - the froxel media pass with placed volumes as the fallback's boxes ( track M, WP-B1: r_fieldFog 0 ).
// The plain media pass ( froxel_media.cs.hlsl ) with the FOG_SHAPE_PLACEMENT medium compiled in; the plain pass's blob is
// unchanged and still runs where the view's list holds no such box.
#define FROXEL_MEDIA_PLACEMENT 1
#include "builtin/volumetrics/froxel_media.cs.hlsl"
