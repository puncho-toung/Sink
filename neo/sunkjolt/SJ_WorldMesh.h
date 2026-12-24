#ifndef SJ_WORLD_MESH_H
#define SJ_WORLD_MESH_H

#include "SJ_Map.h"
#include "SJ_Runtime.h"
#include <vector>

// Immutable after publication. Supply a completed CM model in Doom units,
// already filtered by the caller's world mask. Jolt must be initialized.
enum class sjMeshSource { Strict, EntityCM };

class idSJWorldMesh
{
public:
	// Failed builds leave the previous shape and its source mapping intact.
	// A successful empty model has no shape. Diagnostics describe this call.
	bool Build( const sjMapInput_t& input, sjMeshStats_t& stats, JPH::JobSystem* jobs = nullptr, sjMeshSource source = sjMeshSource::Strict );
	const JPH::Shape* Shape() const { return shape.GetPtr(); }
	// Only use triangle IDs returned by this exact, unwrapped mesh. Jolt's
	// block decoder does not validate stale IDs or arbitrary integer values.
	const sjMapPolygon_t* Source( JPH::SubShapeID id ) const;
	const sjMapPolygon_t* Source( JPH::SubShapeID id, unsigned mask ) const;
	unsigned LastFailedPolygon() const { return failedPolygon; }
	const char* LastError() const { return error; }

private:
	// Same-facing coincident surfaces share a single triangle
	// skin but can carry different material and contents masks.
	struct alias_t { unsigned source; sjMapPolygon_t polygon; };
	std::vector<alias_t> aliases;
	JPH::ShapeRefC					shape;
	std::vector<sjMapPolygon_t>		sources;
	unsigned						failedPolygon = ~0U;
	const char*						error = "";
};
#endif
