/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 BFG Edition Source Code.  If not, see <http://www.gnu.org/licenses/>.

===========================================================================
*/

// TRACK J ( WP-J33 ): the light grid by rays ( bakeLightGrids rays ). The ray source's interface to the bake command
// ( RenderWorld_lightgrid.cpp ) and to R_BakeEnd ( RenderSystem_init.cpp ). Everything it makes on the GPU lives from
// R_RayBakeBuildScene to R_RayBakeRelease, which R_BakeEnd calls on every way out of a bake, an error's included.
// Not reached by the precompiled header.

#ifndef __RENDERWORLD_LIGHTGRID_RAYS_H__
#define __RENDERWORLD_LIGHTGRID_RAYS_H__

class idRenderWorldLocal;
struct lightGridCosineTable_t;

// what the shade pass puts in a face texel
enum rayBakeShade_t
{
	RAYBAKE_SHADE_STANDIN	= 0,	// bite 6's stand-in: N.L and a shadow ray to each shadow-casting light that reaches the hit
	RAYBAKE_SHADE_DISTANCE	= 1,	// geometry only: red = the hit's distance from the probe, green = 1 on a front face, blue = 1 on a hit
	RAYBAKE_SHADE_NOSHADOW	= 2,	// the stand-in without shadow rays: a later bounce's cost ( no grid read yet )
	RAYBAKE_SHADE_FULL		= 3,	// part C: the shade program ( lightgrid_shade.cs: LL_EvaluateRecord, shadow rays, the materials )
	RAYBAKE_SHADE_BOUNCE	= 4		// part D: a later bounce by the shortcut ( lightgrid_bounce.cs: the bounce term through the chain's slope )
};

struct rayBakeTraceParms_t
{
	int					faceSize;		// 32, 64, 128 or 256
	int					sub;			// sub-rays a texel side
	rayBakeShade_t		shade;
	bool				cullBackFaces;	// the primary rays cull back faces ( the instances of two-sided materials never do )
	float				nearPlane;		// > 0: a ray starts where it crosses the plane this far along its face's axis ( rayCompare )
	// part D
	int					batchProbes;	// > 0: at most this many probes a GPU batch ( rayBatch<n>, gate 6 ); 0: R_RayBakeBatchProbes
	bool				addBounce;		// RAYBAKE_SHADE_FULL: the bounce term added to the shade's radiance ( rayNoShortcut, gate 3b )
	float				bounceGain;		// the ambient colour of a grid capture's later bounce ( bounceGain<k> )
	bool				census;			// RAYBAKE_SHADE_DISTANCE: the census's left-out translucent mark too ( R_RayBakeCensus )
};

// part D: the light filter ( WP-J29's base and set passes, gate 10 ): NULL lightDefs = every light. A light of the list adds
// its light; a light that only modifies what lies below ( a blend or a fog light ) is always drawn. lightsOnly: the lights
// alone through the chain after the lit colour ( no unlit stage, additive surface or fog colour adds: a set's pass )
struct rayBakeLightFilter_t
{
	const idList<int, TAG_RENDER>*	lightDefs;	// indexes into the world's lightDefs
	bool							lightsOnly;
	bool							reference;	// TRACK J ( WP-J29 ): the listed lights at their reference strength ( a light set's pass )
	bool							quiet;		// TRACK J ( WP-J29 ): no line a light ( a light set's passes: hundreds a map )
};

struct rayBakeTimes_t
{
	double				traceMs;		// GPU, by timer queries
	double				shadeMs;
	double				resolveMs;
	double				wallMs;			// the CPU's wait for the batches, the readback and the conversion included
	uint64				primaryRays;
	uint64				additiveCandidates;
	uint64				shadowRays;
	uint64				alphaRejected;	// candidates the alpha test ( or a spared light ) turned away in the trace
	uint64				filterCrossings;	// part E: filter surfaces ( stain decals ) crossed up to the hit
	uint64				worldBackRays;		// review stage 2: primary rays ended black on a world back face
	uint64				hits;
	uint64				frontHits;
	int					probes;
	int					batches;
};

// true when this process can trace: Vulkan, started with r_bakeRayTracing 1, ray queries and acceleration structures on
// the device. Prints why not when it cannot
bool	R_RayBakeAvailable( bool printWhy );

// the scene of the loaded world: every static model into acceleration structures, the lights and each surface's list
// of the lights that reach it; part C: the lights' records, the surfaces' interactions and alpha tests, the vertexes'
// attributes and the texture table, with the materials' and lights' registers at view's time and global parms ( the
// primary view's, as a capture takes them ). Prints the counts ( always ) and the sizes and times ( printInfo ). False if
// nothing could be built ( printed )
bool	R_RayBakeBuildScene( idRenderWorldLocal* world, const renderView_t& view, bool printInfo, const rayBakeLightFilter_t* filter = NULL, bool drawFilters = true, bool drawSky = true, bool blockClosedPortals = true, int worldBackMode = 1, bool preloadAllLightImages = false );

// Fast light-filter update on an already-built scene (reuses geometry, BLAS, TLAS, materials, and texture table).
// Returns false if a referenced light image is missing from the table (caller falls back to R_RayBakeBuildScene).
bool	R_RayBakeSetLightFilter( idRenderWorldLocal* world, const renderView_t& view, const rayBakeLightFilter_t* filter );

// part D, bite 9: before a later bounce's trace: the previous bounce's atlas of every area the bake wrote ( prevAtlases[a],
// the bake's RGB16F atlas; an RGBA16F copy is made of each ) or, with useBC6H, the BC6H atlases the reload made, as a capture
// reads them; each area's grid parameters; and every surface's area by the ambient pass's rule ( the surface bounds' centre,
// the first valid grid as fallback ). False on an error ( printed )
bool	R_RayBakeBounceSetup( idRenderWorldLocal* world, const idList<idList<halfFloat_t>, TAG_RENDER>& prevAtlases, bool useBC6H, bool quiet = false );

// GPU cosine-sum tile projection setup: uploads sorted cosine table & 256 octahedral tile directions once per bake.
bool	R_RayBakeSetupCosineProject( const lightGridCosineTable_t* table, int faceSize, const idVec3* tileDirs );

// GPU bounce-0 store allocation (grow-only, freed in R_RayBakeRelease): holds numProbes * LIGHTGRID_BOUNCE0_FLOATS floats in VRAM.
bool	R_RayBakeAllocGpuBounce0( int numProbes );

// Traces numProbes probes in adaptive TDR-safe multi-batch chunks and projects directly to 16x16 RGB16F octahedral tiles on GPU.
// outTiles must hold numProbes * LIGHTGRID_IRRADIANCE_SIZE * LIGHTGRID_IRRADIANCE_SIZE * 3 half-floats.
bool	R_RayBakeTraceTiles( const idVec3* origins, int numProbes, const rayBakeTraceParms_t& parms, int bounce0Mode, int bounce0Base, float dirGain, halfFloat_t* outTiles, int* nonFinite, rayBakeTimes_t* times, int* testBatches, int testBounce1Based, void ( *progressFn )( int doneDelta, void* user ), void* progressUser );

// part D, bite 9: the bounce-0 store, numFloats floats ( probes x LIGHTGRID_BOUNCE0_FLOATS ), owned by the ray source and
// freed by R_RayBakeRelease ( R_BakeEnd, any way out ). NULL if it cannot be had
float*	R_RayBakeBounce0Store( int64 numFloats );

// part D, bite 10: the back-face census of numProbes probes ( rayFace32 raySub1, no culling, no shading ): per probe the rays
// that hit a back face ( backHits ) and the rays that hit anything ( hits ), of 6 x 32 x 32 rays; leftOut ( may be NULL ): the rays that
// crossed a translucent surface the scene leaves out ( RB-2: decals, glass ) up to a unit beyond their hit. False on an error
bool	R_RayBakeCensus( const idVec3* origins, int numProbes, int* backHits, int* hits, int* leftOut, rayBakeTimes_t* times );
static const int RAYBAKE_CENSUS_RAYS = 6 * 32 * 32;

// traces numProbes probes ( any count; batched inside ) and fills faces[probe * 6 + side] with a newly allocated
// ( Mem_Alloc ) face of faceSize x faceSize RGB16F texels in the layout CalculateLightGridPointJob reads. Adds the
// faces' non-finite texels to *nonFinite. times may be NULL
bool	R_RayBakeTrace( const idVec3* origins, int numProbes, const rayBakeTraceParms_t& parms, halfFloat_t** faces, int* nonFinite, rayBakeTimes_t* times );

// the probes a trace batch holds at most at this face size and sub-ray count
int		R_RayBakeBatchProbes( int faceSize, int sub );

// rayInfo's lines for a set of times
void	R_RayBakePrintTimes( const char* label, const rayBakeTimes_t& t, int faceSize, int sub );

// GPU memory this process holds, from the kernel's per-client counts ( Linux: /proc/self/fdinfo, drm-total-* ), in KiB;
// -1 where they cannot be read
int64	R_RayBakeProcessGpuKiB();

// everything the ray source made on the GPU, given back; prints what it released and what was still referenced
// elsewhere. Safe to call at any time, also with nothing built
void	R_RayBakeRelease( bool print );

#endif /* !__RENDERWORLD_LIGHTGRID_RAYS_H__ */
