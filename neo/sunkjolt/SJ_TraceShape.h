#ifndef SJ_TRACE_SHAPE_H
#define SJ_TRACE_SHAPE_H

#include "SJ_Trace.h"
#include "SJ_WorldMesh.h"

// Immutable after publication. Supply the native model origin to Jolt, which
// applies the shape's center of mass once, including for offset actor boxes.
class idSJTraceShape
{
public:
	// Jolt must be initialized. On failure the last successful build survives.
	bool Build( const sjTraceInput_t& input );
	const JPH::Shape* Shape() const { return solid ? solid.GetPtr() : mesh.Shape(); }
	const char* LastError() const { return error; }
	bool IsSolid() const { return solid != nullptr; }
	// Requires a hit on this shape. Mesh IDs identify original polygons.
	// A convex subshape has no face index. Only a unique matching outward
	// face normal resolves, with -1 for ambiguous or missing evidence.
	int Face( JPH::SubShapeID id, JPH::Vec3Arg modelNormal ) const;

private:
	JPH::ShapeRefC		solid;
	idSJWorldMesh		mesh;
	JPH::Vec3			normals[16] = {};
	int					numNormals = 0;
	const char*			error = "";
};

#endif
