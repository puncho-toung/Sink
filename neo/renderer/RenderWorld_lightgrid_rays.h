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

// what the shade pass puts in a face texel
enum rayBakeShade_t
{
	RAYBAKE_SHADE_STANDIN	= 0,	// bite 6's stand-in: N.L and a shadow ray to each shadow-casting light that reaches the hit
	RAYBAKE_SHADE_DISTANCE	= 1,	// geometry only: red = the hit's distance from the probe, green = 1 on a front face, blue = 1 on a hit
	RAYBAKE_SHADE_NOSHADOW	= 2,	// the stand-in without shadow rays: a later bounce's cost ( no grid read yet )
	RAYBAKE_SHADE_FULL		= 3		// part C: the shade programs ( lightgrid_shade.cs, USE_PBR 0 and 1: LL_EvaluateRecord, shadow rays, the materials )
};

struct rayBakeTraceParms_t
{
	int					faceSize;		// 32, 64, 128 or 256
	int					sub;			// sub-rays a texel side
	rayBakeShade_t		shade;
	bool				cullBackFaces;	// the primary rays cull back faces ( the instances of two-sided materials never do )
	float				nearPlane;		// > 0: a ray starts where it crosses the plane this far along its face's axis ( rayCompare )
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
bool	R_RayBakeBuildScene( idRenderWorldLocal* world, const renderView_t& view, bool printInfo );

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
