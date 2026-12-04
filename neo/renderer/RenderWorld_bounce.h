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

#ifndef __RENDERWORLD_BOUNCE_H__
#define __RENDERWORLD_BOUNCE_H__

/*
===============================================================================

TRACK J ( WP-J30, WP-J31 ): bounce light from moving lights ( RenderWorld_bounce.cpp ). A main view's bounce points, for the
command that writes them into the light grid's live atlases.

Not reached by the precompiled header.

===============================================================================
*/

static const int BOUNCE_MAX_POINTS = 512;		// a frame's points at most ( the GPU buffer's room )
static const int BOUNCE_MASK_POINTS = 64;		// an area's points a probe's mask can name; more: every point is tested
static const float BOUNCE_MIN_DISTANCE = 32.0f;	// the design's floor on a point's distance from a probe ( bounce_points.cs ): nothing near a point flares

// a bounce point as the GPU takes it ( three float4 )
struct bouncePoint_t
{
	idVec3				origin;
	float				patchArea;		// A: the area of the lit patch the point stands for
	idVec3				normal;			// the patch's normal, on the light's side
	float				pad0;
	idVec3				power;			// P: the patch's radiance times its area, rgb, in the light grid's units
	float				pad1;
};

// one area's share of a frame's points: points[firstPoint .. firstPoint + numPoints), reaching the area's valid probes
// probes[0 .. numProbes) ( ascending ), masks[i] the bits of the area's points ( from firstPoint ) that reach probes[i]
struct bounceArea_t
{
	int					areaNum;
	int					firstPoint;
	int					numPoints;
	const int*			probes;
	const uint64*		masks;
	int					numProbes;
};

// a main view's points ( frame memory ); every later view of the same frame takes the same
struct bounceFrame_t
{
	int					stamp;			// tr.frameCount of the main view that cast them
	float				reach;			// r_bounceReach when they were gathered ( the bounce program's too )
	const bouncePoint_t*	points;
	int					numPoints;
	const bounceArea_t*	areas;
	int					numAreas;
};

// r_bounceLights is on and the view's world can take bounce light ( the game's trace, the grid drawn, no bake )
bool					R_BounceWanted( const viewDef_t* viewDef );
// the main view's rays and points, serially in R_RenderView after tr.frontEndJobList->Wait(); NULL: not a casting view.
// A frame with no point is still a frame ( numPoints 0 ): the tiles the last one lit go back
const bounceFrame_t*	R_BounceCastView( viewDef_t* viewDef );
// a world's packed lattices forgotten ( NULL: every world's ): its grid loaded, a bake wrote it ( R_LightSetsEnsureWorld ), or the
// world freed ( R_LightSetsFree ); the front end's, no cast running
void					R_BounceForgetLattices( const idRenderWorldLocal* world );
// the renderer's shutdown: the front end's kept lists given back
void					R_BounceShutdown();

#endif /* !__RENDERWORLD_BOUNCE_H__ */
