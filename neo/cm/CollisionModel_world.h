#ifndef COLLISIONMODEL_WORLD_H
#define COLLISIONMODEL_WORLD_H

#include "../sunkjolt/SJ_Map.h"

// Transient ownership on the CM side. No pointers into a loaded map escape.
struct cmWorldSnapshot_t
{
	idList< sjMapVertex_t, TAG_COLLISION > vertices;
	idList< unsigned, TAG_COLLISION > indices;
	idList< sjMapPolygon_t, TAG_COLLISION > polygons;

	float maxPlaneError = 0.0f;
	int worstPolygon = -1;
	unsigned worldPolygons = ~0u;

	sjMapInput_t View() const
	{
		return { vertices.Ptr(), indices.Ptr(), polygons.Ptr(),
			unsigned( vertices.Num() ), unsigned( indices.Num() ), unsigned( polygons.Num() ), worldPolygons };
	}
};

bool CM_ExportCollider( cmHandle_t handle, int mask, cmWorldSnapshot_t& snapshot, int& failedPolygon );
bool CM_ExportWorld( int mask, cmWorldSnapshot_t& snapshot, int& failedPolygon );
bool CM_AppendModel( cmHandle_t handle, int mask, const idVec3& origin, const idMat3& axis, cmWorldSnapshot_t& snapshot, int& failedPolygon );

#endif
