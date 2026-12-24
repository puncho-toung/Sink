#ifndef SJ_TRACE_H
#define SJ_TRACE_H

#include "SJ_Map.h"

// Borrowed snapshot of idTraceModel in model-local Doom units. Only the
// counted elements are significant. Signed edges index slots 1..numEdges.
struct sjTraceFace_t
{
	float normal[3];
	int numEdges;
	int edges[16];
	float dist = 0; // Native plane n dot x = dist, in Doom units.
};

struct sjTraceInput_t
{
	int type, numVertices, numEdges, numFaces;
	bool convex;
	sjMapVertex_t vertices[32];
	int edges[33][2];
	sjTraceFace_t faces[16];
};

#endif
