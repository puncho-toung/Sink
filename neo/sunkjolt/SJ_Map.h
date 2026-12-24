#ifndef SJ_MAP_H
#define SJ_MAP_H

// Borrowed, immutable arrays in model space (Doom units). Nothing in this
// header requires the host to adopt Jolt types, allocation or SIMD flags.
struct sjMapVertex_t
{
	float xyz[3];
};

struct sjMapPolygon_t
{
	unsigned firstIndex, numIndices, polygonID, contents, materialID;
	float normal[3];
};

struct sjMapInput_t
{
	const sjMapVertex_t* vertices;
	const unsigned* indices;
	const sjMapPolygon_t* polygons;
	unsigned numVertices, numIndices, numPolygons;
	unsigned worldPolygons = ~0u; // Polygons at index >= worldPolygons use EntityCM tolerance (welded static props).
};

struct sjMeshStats_t
{
	unsigned vertices, triangles, degenerate, duplicates, conflicting, validationBatches, splits, ambiguous, sheetCopies;
};

struct sjMapStats_t
{
	sjMeshStats_t mesh;
	unsigned polygons, generation, maxBodies, numBodies;
	int concurrency;
};

struct sjMapHit_t
{
	float point[3], normal[3];
	unsigned polygonID, materialID, contents;
};

struct sjMapDrop_t
{
	float height;
	bool landed, sleeping;
	double idleMicros;
};

// Owner-thread calls only, between updates. An empty map has no static body.
// Each successful load owns its copy of the geometry until SJ_FreeMap.
bool SJ_LoadMap( const sjMapInput_t& input, int concurrency, const char*& error, unsigned& polygon );
bool SJ_LoadMapEx( const sjMapInput_t& input, int concurrency, unsigned maxBodies, const char*& error, unsigned& polygon );
bool SJ_FreeMap();
bool SJ_MapStats( sjMapStats_t& out );
bool SJ_MapRay( const float start[3], const float end[3], sjMapHit_t& out );
bool SJ_MapDrop( const float start[3], sjMapDrop_t& out );

#endif
