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

#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include "RenderWorld_bounce.h"

/*
===============================================================================

TRACK J ( WP-J30, WP-J31 ): bounce light from moving lights. Design: plans/renderer-upgrade/bounce-2026-11-27/00-PROPOSAL.md
sections 4 and 5; the form built: jkl-2026-12-02/lanes/j/J30/DESIGN-NOTES.md.

Each main view, serially in the front end ( R_RenderView, after the previous frame's shadow jobs are waited for and before
R_AddLights ), the lights of the view's flood that carry a bounce kind ( renderLight_t::bounceKind, written by the game ) are
ranked by their colour now over their distance from the eye, and the first r_bounceLights cast rays through the game's own
collision trace ( idRenderWorld::SetBounceTrace ): a projected light ( the flashlight ) nine through its frustum, from the view's
own origin and axis when it is at the eye; a point light six along its axes. Each hit is a bounce point: the light the lit
patch there sends ( its radiance, as a light-grid capture sees it, times its area ) and the patch's area. The points go to the
area each lies in, with the probes of that area within r_bounceReach. Each frame's points are made from that frame alone.

===============================================================================
*/

idCVar r_bounceLights( "r_bounceLights", "8", CVAR_RENDERER | CVAR_INTEGER, "bounce light from moving lights ( the flashlight, projectiles, explosions, fx lights, muzzle flashes ) into the light grid: the most lights a frame that send bounce points, the brightest and nearest first; 0 = off", 0, 64 );
idCVar r_bouncePoints( "r_bouncePoints", "51", CVAR_RENDERER | CVAR_INTEGER, "the most bounce points a frame: the flashlight's nine and seven point lights' six ( a light whose rays do not all fit sends none )", 0, BOUNCE_MAX_POINTS );
idCVar r_bounceReach( "r_bounceReach", "256", CVAR_RENDERER | CVAR_FLOAT, "how far a bounce point's light reaches in the light grid, in units ( the probes of its own area within this distance )", 64, 1024 );
idCVar r_bounceFlashlight( "r_bounceFlashlight", "1", CVAR_RENDERER | CVAR_BOOL, "1 = the flashlight's beam sends bounce light into the light grid ( r_bounceLights )" );
idCVar r_bounceProjectiles( "r_bounceProjectiles", "1", CVAR_RENDERER | CVAR_BOOL, "1 = a projectile's light in flight sends bounce light into the light grid ( r_bounceLights )" );
idCVar r_bounceExplosions( "r_bounceExplosions", "1", CVAR_RENDERER | CVAR_BOOL, "1 = a projectile's explosion light sends bounce light into the light grid ( r_bounceLights )" );
idCVar r_bounceFx( "r_bounceFx", "1", CVAR_RENDERER | CVAR_BOOL, "1 = an fx light sends bounce light into the light grid ( r_bounceLights; never one bound to a mover )" );
idCVar r_bounceMuzzle( "r_bounceMuzzle", "1", CVAR_RENDERER | CVAR_BOOL, "1 = a muzzle flash, the player's or a monster's, sends bounce light into the light grid ( r_bounceLights )" );
idCVar r_bounceTest( "r_bounceTest", "0", CVAR_RENDERER | CVAR_INTEGER, "test: 1 = every bounce point sends nothing, its tiles still written ( the energy gate's atlas before )", 0, 1 );
idCVar r_bounceTestMapLights( "r_bounceTestMapLights", "0", CVAR_RENDERER | CVAR_BOOL, "test: the view's point map lights count as fx lights ( the budget's gate )" );

static const float BOUNCE_MIN_DISTANCE = 32.0f;		// the design's floor ( the GPU's ): nothing near a point flares
static const float BOUNCE_EYE_NEAR = 64.0f;			// the ranking's floor on a light's distance from the eye
static const float BOUNCE_FLASHLIGHT_AT_EYE = 64.0f;	// a projected light further from the eye than this is cast from its own place
static const float BOUNCE_MIN_COSINE = 0.05f;		// a grazing hit's patch held finite
static const int BOUNCE_PLANE_SAMPLES = 4;			// a point light's cross-section on the hit's plane: 4 x 4 samples over its box

static const char* bounceKindNames[BOUNCE_KIND_COUNT] = { "none", "flashlight", "projectile", "explosion", "fx", "muzzle" };

// ---- the last main view's record, for listBouncePoints ( the front end's ) ----
struct bounceCandidate_t
{
	int					lightIndex;
	int					kind;
	idVec3				colour;
	float				importance;
	int					rays;			// -1: not taken
};

struct bounceRecordPoint_t
{
	bouncePoint_t		point;
	int					lightIndex;
	int					kind;
	int					ray;
	int					area;
	int					probes;
	const idMaterial*	material;
	idVec3				albedo;
	idVec3				lit;			// the light's colour times its attenuation at the hit ( a projected light )
	float				omega;			// the ray's solid angle ( a projected light ); 0 for a point light
	float				distance;
	float				cosine;
	float				flux;			// a point light: the cross-section's sum ( lit x cos x area, its largest channel )
	float				patchLimit;
};

// an area's share of the last main view's points, as the gather left it ( listBouncePoints: the proof that a change to the gather
// keeps its result )
struct bounceRecordArea_t
{
	int					area;
	int					firstPoint;
	int					numPoints;
	int					firstProbe;		// in bounceRecord_t::probes / masks
	int					numProbes;
	uint32				hash;			// FNV-1a over the area's probes and masks, in order
};

static struct bounceRecord_t
{
	int										frame;
	idList<bounceCandidate_t, TAG_RENDER>	candidates;
	idList<bounceRecordPoint_t, TAG_RENDER>	points;
	idList<bounceRecordArea_t, TAG_RENDER>	areas;
	idList<int, TAG_RENDER>					probes;
	idList<uint64, TAG_RENDER>				masks;
	int										rays;
	int										misses;
	int										usTraces;
	int										usGather;
	int										usTotal;
} bounceRecord;

// the last casts' CPU times on the thread that runs the front end, for bounceTimes ( the timing gate )
static const int BOUNCE_TIME_FRAMES = 1024;
static struct bounceTimes_t
{
	int					total[BOUNCE_TIME_FRAMES];
	int					traces[BOUNCE_TIME_FRAMES];
	int					gather[BOUNCE_TIME_FRAMES];
	int					rays[BOUNCE_TIME_FRAMES];
	int					count;			// casts recorded since the last reset ( the ring holds the last BOUNCE_TIME_FRAMES )
} bounceTimes;

/*
==================
R_BounceLinear

global_inc.hlsl's sRGBToLinearRGB on one channel, clamped to 0 .. 1, by a table ( 1,024 steps and a lerp: the light's images
are 8-bit, so the table is finer than its data )
==================
*/
static float R_BounceLinear( float c )
{
	static float table[1025];
	static bool made = false;
	if( !made )
	{
		for( int i = 0; i <= 1024; i++ )
		{
			const float v = i / 1024.0f;
			table[i] = ( v <= 0.04045f ) ? v * ( 1.0f / 12.92f ) : idMath::Pow( ( v + 0.055f ) * ( 1.0f / 1.055f ), 2.4f );
		}
		made = true;
	}
	const float x = idMath::ClampFloat( 0.0f, 1.0f, c ) * 1024.0f;
	const int i = Min( idMath::Ftoi( x ), 1023 );
	const float f = x - i;
	return table[i] * ( 1.0f - f ) + table[i + 1] * f;
}

/*
==================
R_BounceMaterialAlbedo

The diffuse albedo a bounce point takes from the hit's material: its first diffuse stage's image mean ( kept at upload,
idImage::GetBounceAverage ), sRGB to linear as the interaction shaders read it, times the stage's colour ( the material's
constant registers, else its registers with the entity parms at 1 at the view's time ); a PBR material's metal ( its _rmao
image's mean green, raw as the shader reads it ) sends no diffuse light. false: no diffuse stage or no mean: no point
==================
*/
static bool R_BounceMaterialAlbedo( const idMaterial* material, float time, const float* globalParms, idList<float, TAG_RENDER>& regs, idVec3& albedo )
{
	albedo.Zero();
	if( material == NULL )
	{
		return false;
	}
	const shaderStage_t* diffuse = NULL;
	const shaderStage_t* specular = NULL;
	for( int s = 0; s < material->GetNumStages(); s++ )
	{
		const shaderStage_t* stage = material->GetStage( s );
		if( stage->lighting == SL_DIFFUSE && diffuse == NULL )
		{
			diffuse = stage;
		}
		else if( stage->lighting == SL_SPECULAR && specular == NULL )
		{
			specular = stage;
		}
	}
	idVec3 mean;
	if( diffuse == NULL || diffuse->texture.image == NULL || !diffuse->texture.image->GetBounceAverage( mean ) )
	{
		return false;
	}
	const float* constant = material->ConstantRegisters();
	const float* r = constant;
	if( r == NULL )
	{
		static const float unitParms[MAX_ENTITY_SHADER_PARMS] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
		regs.SetNum( Max( ( int )EXP_REG_NUM_PREDEFINED, material->GetNumRegisters() ) );
		material->EvaluateRegisters( regs.Ptr(), unitParms, globalParms, time, NULL );
		r = regs.Ptr();
	}
	for( int c = 0; c < 3; c++ )
	{
		albedo[c] = R_BounceLinear( mean[c] ) * idMath::ClampFloat( 0.0f, 1.0f, r[diffuse->color.registers[c]] );
	}
	idVec3 rmao;
	if( specular != NULL && specular->texture.image != NULL &&
			( specular->texture.image->GetUsage() == TD_SPECULAR_PBR_RMAO || specular->texture.image->GetUsage() == TD_SPECULAR_PBR_RMAOD ) &&
			specular->texture.image->GetBounceAverage( rmao ) )
	{
		albedo *= 1.0f - idMath::ClampFloat( 0.0f, 1.0f, rmao.y );
	}
	return albedo.x > 0.0f || albedo.y > 0.0f || albedo.z > 0.0f;
}

/*
==================
R_BounceLightAt

The light a light's stages send at the coordinates ( s, t ) of their projection images and u of the light's falloff image, as
interaction.ps.hlsl lights a surface: for each stage whose condition passes, its colour ( the registers, each channel under
0.001 as 0, as R_AddSingleLight ) times sRGBToLinear( projection x falloff ), the images sampled from their CPU copies
( idImage::SampleBounceThumb; an image with none counts 1 ). colour, when given, gets the stages' colours alone
==================
*/
static idVec3 R_BounceLightAt( const idRenderLightLocal* light, const float* regs, float s, float t, float u, idVec3* colour )
{
	idVec3 sum( 0.0f, 0.0f, 0.0f );
	if( colour != NULL )
	{
		colour->Zero();
	}
	idVec3 falloff( 1.0f, 1.0f, 1.0f );
	if( light->falloffImage != NULL )
	{
		light->falloffImage->SampleBounceThumb( u, 0.5f, falloff );
	}
	const idMaterial* shader = light->lightShader;
	for( int i = 0; i < shader->GetNumStages(); i++ )
	{
		const shaderStage_t* stage = shader->GetStage( i );
		if( !regs[stage->conditionRegister] )
		{
			continue;
		}
		idVec3 c;
		for( int k = 0; k < 3; k++ )
		{
			const float v = regs[stage->color.registers[k]];
			c[k] = ( v < 0.001f ) ? 0.0f : v;
		}
		if( colour != NULL )
		{
			*colour += c;
		}
		idVec3 proj( 1.0f, 1.0f, 1.0f );
		if( stage->texture.image != NULL )
		{
			stage->texture.image->SampleBounceThumb( s, t, proj );
		}
		for( int k = 0; k < 3; k++ )
		{
			sum[k] += c[k] * R_BounceLinear( proj[k] * falloff[k] );
		}
	}
	return sum;
}

// the light at a world point through the light's own projection planes ( the shader's texgen: s / q, t / q, the falloff at
// plane 3, row 0.5 )
static idVec3 R_BounceLightAtPoint( const idRenderLightLocal* light, const float* regs, const idVec3& p )
{
	const float q = light->lightProject[2].Distance( p );
	if( q <= 0.0f )
	{
		return vec3_zero;
	}
	const float s = light->lightProject[0].Distance( p ) / q;
	const float t = light->lightProject[1].Distance( p ) / q;
	const float u = light->lightProject[3].Distance( p );
	if( s < 0.0f || s > 1.0f || t < 0.0f || t > 1.0f || u < 0.0f || u > 1.0f )
	{
		return vec3_zero;		// outside the light's box ( its images clamp to zero there )
	}
	return R_BounceLightAt( light, regs, s, t, u, NULL );
}

// a ray of a light: from start along dir ( unit ) to length; a projected light's ray stands for omega steradians at ( s, t )
// of its images, its falloff coordinate ( depth along axis - depthStart ) x depthScale
struct bounceRay_t
{
	idVec3				start;
	idVec3				dir;
	float				length;
	float				omega;
	float				s, t;
	idVec3				axis;
	float				depthStart, depthScale;
};

// the solid angle on the plane one unit ahead from the axis to ( x, y ), a corner of a pyramid's rectangle
static float R_BouncePyramid( float x, float y )
{
	return idMath::ATan( x * y / idMath::Sqrt( 1.0f + x * x + y * y ) );
}

/*
==================
R_BounceProjectedRays

The design's nine rays of a projected light: the centres of a 3 x 3 grid over its frustum ( the centre, the four edge middles
and the four corners: "the centre and two rings of four" ), each with its cell's exact solid angle; from the VIEW's origin and
along the view's axis when the light is at the eye ( the lamp sways with the weapon, the camera need not: the design's rule 2 ),
else from the light's own place and axis ( a camera or third-person view )
==================
*/
static int R_BounceProjectedRays( const idRenderLightLocal* light, const viewDef_t* viewDef, bounceRay_t rays[9] )
{
	const renderLight_t& parms = light->parms;
	const float targetLength = parms.target.Length();
	if( targetLength < 1.0f )
	{
		return 0;
	}
	const float tanRight = parms.right.Length() / targetLength;
	const float tanUp = parms.up.Length() / targetLength;
	idVec3 origin, forward, right, up;
	const renderView_t& view = viewDef->renderView;
	if( ( parms.origin - view.vieworg ).LengthSqr() <= Square( BOUNCE_FLASHLIGHT_AT_EYE ) )
	{
		origin = view.vieworg;
		forward = view.viewaxis[0];
		right = -view.viewaxis[1];
		up = view.viewaxis[2];
	}
	else
	{
		origin = parms.origin;
		forward = parms.target * parms.axis;
		right = parms.right * parms.axis;
		up = parms.up * parms.axis;
		forward.Normalize();
		right.Normalize();
		up.Normalize();
	}
	// the falloff runs from start to end along the axis ( R_ComputeSpotLightProjectionMatrix; an unset start is 0, an unset end the
	// target )
	const float startDepth = parms.start.Length();
	const float endDepth = ( ( parms.end.LengthSqr() > 0.0f ) ? parms.end : parms.target ).Length();
	if( endDepth - startDepth < 1.0f )
	{
		return 0;
	}
	int n = 0;
	for( int j = 0; j < 3; j++ )
	{
		for( int i = 0; i < 3; i++ )
		{
			const float x0 = tanRight * ( -1.0f + 2.0f * i / 3.0f );
			const float x1 = tanRight * ( -1.0f + 2.0f * ( i + 1 ) / 3.0f );
			const float y0 = tanUp * ( -1.0f + 2.0f * j / 3.0f );
			const float y1 = tanUp * ( -1.0f + 2.0f * ( j + 1 ) / 3.0f );
			bounceRay_t& ray = rays[n++];
			ray.omega = R_BouncePyramid( x1, y1 ) - R_BouncePyramid( x0, y1 ) - R_BouncePyramid( x1, y0 ) + R_BouncePyramid( x0, y0 );
			idVec3 dir = forward + right * ( 0.5f * ( x0 + x1 ) ) + up * ( 0.5f * ( y0 + y1 ) );
			const float stretch = dir.Normalize();
			ray.start = origin;
			ray.dir = dir;
			ray.length = endDepth * stretch;		// to the frustum's far end
			ray.s = ( i + 0.5f ) / 3.0f;
			ray.t = ( j + 0.5f ) / 3.0f;
			ray.axis = forward;
			ray.depthStart = startDepth;
			ray.depthScale = 1.0f / ( endDepth - startDepth );
		}
	}
	return n;
}

// a point light's six rays along its own axes, from where it lights, to its radius on that axis
static int R_BouncePointRays( const idRenderLightLocal* light, bounceRay_t rays[6] )
{
	const renderLight_t& parms = light->parms;
	int n = 0;
	for( int k = 0; k < 3; k++ )
	{
		for( int sign = -1; sign <= 1; sign += 2 )
		{
			bounceRay_t& ray = rays[n++];
			ray.start = light->globalLightOrigin;
			ray.dir = parms.axis[k] * ( float )sign;
			ray.length = parms.lightRadius[k];
			ray.omega = 0.0f;
			ray.s = ray.t = 0.5f;
			ray.axis.Zero();
			ray.depthStart = 0.0f;
			ray.depthScale = 0.0f;
		}
	}
	return n;
}

/*
==================
R_BouncePlaneFlux

A point light's light on the whole plane a ray hit ( the design's "the cone's share" does not fit a light that does not fall
off with the square of the distance: a blast two units from a wall would send almost nothing from that wall ): the plane
through the hit with its normal, sampled on a 4 x 4 grid over the light's box about the foot of the light's perpendicular,
sum( lit x cos x cell ); lit area the cells where the light is not 0
==================
*/
static idVec3 R_BouncePlaneFlux( const idRenderLightLocal* light, const float* regs, const idVec3& hit, const idVec3& normal, float& litArea )
{
	litArea = 0.0f;
	const idVec3& lightAt = light->globalLightOrigin;
	const float h = normal * ( lightAt - hit );		// the light's height above the plane ( the normal is on its side )
	if( h <= 0.0f )
	{
		return vec3_zero;
	}
	const idVec3 foot = lightAt - normal * h;
	idVec3 e1, e2;
	normal.NormalVectors( e1, e2 );
	const float extent = Max( light->parms.lightRadius.x, Max( light->parms.lightRadius.y, light->parms.lightRadius.z ) );
	const float cell = 2.0f * extent / BOUNCE_PLANE_SAMPLES;
	const float cellArea = cell * cell;
	idVec3 flux( 0.0f, 0.0f, 0.0f );
	for( int j = 0; j < BOUNCE_PLANE_SAMPLES; j++ )
	{
		for( int i = 0; i < BOUNCE_PLANE_SAMPLES; i++ )
		{
			const idVec3 q = foot + e1 * ( -extent + ( i + 0.5f ) * cell ) + e2 * ( -extent + ( j + 0.5f ) * cell );
			const idVec3 lit = R_BounceLightAtPoint( light, regs, q );
			if( lit.x <= 0.0f && lit.y <= 0.0f && lit.z <= 0.0f )
			{
				continue;
			}
			const float cosine = h / ( q - lightAt ).Length();
			flux += lit * ( cosine * cellArea );
			litArea += cellArea;
		}
	}
	return flux;
}

static bool R_BounceKindOn( int kind )
{
	switch( kind )
	{
		case BOUNCE_KIND_FLASHLIGHT:
			return r_bounceFlashlight.GetBool();
		case BOUNCE_KIND_PROJECTILE:
			return r_bounceProjectiles.GetBool();
		case BOUNCE_KIND_EXPLOSION:
			return r_bounceExplosions.GetBool();
		case BOUNCE_KIND_FX:
			return r_bounceFx.GetBool();
		case BOUNCE_KIND_MUZZLE:
			return r_bounceMuzzle.GetBool();
		default:
			return false;
	}
}

bool R_BounceWanted( const viewDef_t* viewDef )
{
	if( r_bounceLights.GetInteger() <= 0 || tr.bake != NULL || !r_useLightGrid.GetBool() || viewDef == NULL || viewDef->renderWorld == NULL )
	{
		return false;
	}
	const idRenderWorldLocal* world = static_cast<const idRenderWorldLocal*>( viewDef->renderWorld );
	return world->bounceTrace != NULL;
}

static int R_BounceSortCandidates( const void* a, const void* b )
{
	const bounceCandidate_t* ca = ( const bounceCandidate_t* )a;
	const bounceCandidate_t* cb = ( const bounceCandidate_t* )b;
	if( ca->importance != cb->importance )
	{
		return ( ca->importance > cb->importance ) ? -1 : 1;
	}
	return ca->lightIndex - cb->lightIndex;		// a fixed order for equal lights ( a still frame repeats )
}

// BOUNCE_LATTICE_GATHER begin ( lanes/j/J30/tools/gather_test: these two structs and the function are compiled alone against a
// brute-force gather )
// an area's lattice as the gather walks it: the grid's lattice ( origin, cell size, spots an axis ), each probe's place and
// validity packed ( x, y, z, 1 valid / 0 not: the grid's own points carry their harmonics, about 300 bytes a probe, and a walk
// over them took a cache miss a probe ), and the farthest any valid probe lies from its lattice spot ( the bake nudges a probe
// out of solid: R_FindValidLightGridOrigin, at most 18 units an axis ). Made again when the grid changed ( a map load, a bake )
struct bounceLattice_t
{
	idVec3						origin;
	idVec3						size;
	int							bounds[3];
	int							numProbes;
	const idVec4*				probes;
	float						maxMove;
};

// one point's span of the lattice in the walk: its place from the lattice's origin, the planes and the spots on a row its grown
// reach's box covers, its rows on the plane being walked
struct bounceSpan_t
{
	idVec3						rel;
	int							zLo, zHi;
	int							xLo, xHi;
	int							yLo, yHi;
};

/*
==================
R_BounceLatticeGather

The probes of one area that its points reach: every valid probe within reach of one of the points ( its distance to the point
under reach ), in ascending lattice order, each with the mask of the points that reach it ( bit p for point p; with more than
BOUNCE_MASK_POINTS points every bit ), and for each point the count of probes it reaches ( reached ).

The lattice is a box of spots, so the probes near a point are found directly: the spots within its reach grown by the lattice's
largest probe move ( grown ). The walk goes plane by plane ( z ) and row by row ( y ), ascending: a plane takes the rows the
grown spheres cross ( each sphere's chord ), a row the spots of the grown boxes of the points whose sphere crosses it, and each
valid spot on it is tested against every point at once, four points to an SSE operation. A spot is tested against points whose
grown sphere does not hold it too: those lie further than grown from the spot, so further than reach from its probe, and add no
bit. The output is ascending with no search and no sort, each probe written once. The arithmetic of a test is the scalar
expression's, in the same order ( ex * ex + ey * ey ) + ez * ez against reach * reach, lane by lane: SSE and the scalar
fallback give the same bits.

outProbes and outMasks hold at least numProbes entries; reached and spans numPoints rounded up to four; soa three times that
many floats. Returns the number of probes written
==================
*/
static int R_BounceLatticeGather( const bounceLattice_t& lattice, const bouncePoint_t* points, int numPoints, float reach,
								  int* outProbes, uint64* outMasks, int* reached, bounceSpan_t* spans, float* soa )
{
	const int* bounds = lattice.bounds;
	const idVec3& size = lattice.size;
	const idVec3 inv( 1.0f / size.x, 1.0f / size.y, 1.0f / size.z );
	const float grown = reach + lattice.maxMove + 1.0f;		// every spot whose probe can be within reach; 1 unit of rounding room
	const float grown2 = grown * grown;
	const float reach2 = reach * reach;
	const int rowStride = bounds[0];
	const int planeStride = bounds[0] * bounds[1];
	const idVec4* probes = lattice.probes;
	const int padded = ( numPoints + 3 ) & ~3;
	float* px = soa;
	float* py = soa + padded;
	float* pz = soa + 2 * padded;
	// a span's ends: the lowest spot at or above v and the highest at or below w, in spots, held to the lattice ( truncation is
	// floor and the + 1 a ceiling for every v the walk keeps: below 0 the low end is 0 either way, a high end below 0 an empty span;
	// held in float before the conversion, so a far point or a tiny cell cannot overflow an int )
	int zMin = bounds[2];
	int zMax = -1;
	for( int p = 0; p < padded; p++ )
	{
		reached[p] = 0;
		if( p >= numPoints )
		{
			px[p] = py[p] = pz[p] = 1e18f;		// a lane no probe reaches ( its distance squared 1e36, finite )
			continue;
		}
		const idVec3& at = points[p].origin;
		px[p] = at.x;
		py[p] = at.y;
		pz[p] = at.z;
		bounceSpan_t& s = spans[p];
		s.rel = at - lattice.origin;
		float lo = ( s.rel.z - grown ) * inv.z;
		float hi = ( s.rel.z + grown ) * inv.z;
		s.zLo = ( lo <= 0.0f ) ? 0 : ( lo >= ( float )bounds[2] ) ? bounds[2] : ( int )lo;
		s.zHi = ( hi < 0.0f ) ? -1 : ( hi >= ( float )bounds[2] ) ? bounds[2] - 1 : Min( bounds[2] - 1, ( int )hi + 1 );
		lo = ( s.rel.x - grown ) * inv.x;
		hi = ( s.rel.x + grown ) * inv.x;
		s.xLo = ( lo <= 0.0f ) ? 0 : ( lo >= ( float )bounds[0] ) ? bounds[0] : ( int )lo;
		s.xHi = ( hi < 0.0f ) ? -1 : ( hi >= ( float )bounds[0] ) ? bounds[0] - 1 : Min( bounds[0] - 1, ( int )hi + 1 );
		if( s.zLo <= s.zHi && s.xLo <= s.xHi )
		{
			zMin = Min( zMin, s.zLo );
			zMax = Max( zMax, s.zHi );
		}
	}
	int written = 0;
	for( int z = zMin; z <= zMax; z++ )
	{
		// the rows of this plane each point's grown sphere crosses ( its chord )
		int yMin = bounds[1];
		int yMax = -1;
		for( int p = 0; p < numPoints; p++ )
		{
			bounceSpan_t& s = spans[p];
			s.yLo = 0;
			s.yHi = -1;
			if( z < s.zLo || z > s.zHi || s.xLo > s.xHi )
			{
				continue;
			}
			const float dz = z * size.z - s.rel.z;
			const float restZ = grown2 - dz * dz;
			if( restZ < 0.0f )
			{
				continue;
			}
			const float ry = idMath::Sqrt( restZ );
			const float lo = ( s.rel.y - ry ) * inv.y;
			const float hi = ( s.rel.y + ry ) * inv.y;
			s.yLo = ( lo <= 0.0f ) ? 0 : ( lo >= ( float )bounds[1] ) ? bounds[1] : ( int )lo;
			s.yHi = ( hi < 0.0f ) ? -1 : ( hi >= ( float )bounds[1] ) ? bounds[1] - 1 : Min( bounds[1] - 1, ( int )hi + 1 );
			if( s.yLo <= s.yHi )
			{
				yMin = Min( yMin, s.yLo );
				yMax = Max( yMax, s.yHi );
			}
		}
		for( int y = yMin; y <= yMax; y++ )
		{
			const int rowBase = y * rowStride + z * planeStride;
			int xMin = bounds[0];
			int xMax = -1;
			for( int p = 0; p < numPoints; p++ )
			{
				const bounceSpan_t& s = spans[p];
				if( y >= s.yLo && y <= s.yHi )
				{
					xMin = Min( xMin, s.xLo );
					xMax = Max( xMax, s.xHi );
				}
			}
			xMax = Min( xMax, lattice.numProbes - 1 - rowBase );		// indices from numProbes on do not exist
			for( int x = xMin; x <= xMax; x++ )
			{
				const idVec4& gp = probes[rowBase + x];
				if( gp.w == 0.0f )
				{
					continue;
				}
				uint64 mask = 0;
				int any = 0;
#if defined( USE_INTRINSICS_SSE )
				const int groups = padded / 4;
				const __m128 gx = _mm_set1_ps( gp.x );
				const __m128 gy = _mm_set1_ps( gp.y );
				const __m128 gz = _mm_set1_ps( gp.z );
				const __m128 r2 = _mm_set1_ps( reach2 );
				for( int g = 0; g < groups; g++ )
				{
					const __m128 ex = _mm_sub_ps( gx, _mm_loadu_ps( px + g * 4 ) );
					const __m128 ey = _mm_sub_ps( gy, _mm_loadu_ps( py + g * 4 ) );
					const __m128 ez = _mm_sub_ps( gz, _mm_loadu_ps( pz + g * 4 ) );
					const __m128 d2 = _mm_add_ps( _mm_add_ps( _mm_mul_ps( ex, ex ), _mm_mul_ps( ey, ey ) ), _mm_mul_ps( ez, ez ) );
					const __m128 in = _mm_cmplt_ps( d2, r2 );
					const int bits = _mm_movemask_ps( in );
					if( bits != 0 )
					{
						any |= bits;
						if( g < 16 )
						{
							mask |= ( uint64 )bits << ( g * 4 );
						}
						__m128i* count = ( __m128i* )( reached + g * 4 );
						_mm_storeu_si128( count, _mm_sub_epi32( _mm_loadu_si128( count ), _mm_castps_si128( in ) ) );
					}
				}
#else
				for( int p = 0; p < numPoints; p++ )
				{
					const float ex = gp.x - px[p];
					const float ey = gp.y - py[p];
					const float ez = gp.z - pz[p];
					if( ex * ex + ey * ey + ez * ez < reach2 )
					{
						any = 1;
						if( p < 64 )
						{
							mask |= ( uint64 )1 << p;
						}
						reached[p]++;
					}
				}
#endif
				if( any != 0 )
				{
					outProbes[written] = rowBase + x;
					outMasks[written] = ( numPoints <= BOUNCE_MASK_POINTS ) ? mask : ~( uint64 )0;
					written++;
				}
			}
		}
	}
	return written;
}
// BOUNCE_LATTICE_GATHER end

// the lattice of an area's grid, its packed probes made once ( the front end's alone: serial ), again when the grid changed
struct bounceLatticeCache_t
{
	const lightGridPoint_t*		source;
	bounceLattice_t				lattice;
	idList<idVec4, TAG_RENDER>	probes;
};

static const bounceLattice_t& R_BounceAreaLattice( const LightGrid& grid, int area )
{
	static idList<bounceLatticeCache_t, TAG_RENDER> caches;
	if( caches.Num() <= area )
	{
		const int old = caches.Num();
		caches.SetNum( area + 1 );
		for( int i = old; i < caches.Num(); i++ )
		{
			caches[i].source = NULL;
			caches[i].lattice.numProbes = -1;
		}
	}
	bounceLatticeCache_t& c = caches[area];
	bounceLattice_t& l = c.lattice;
	if( c.source != grid.lightGridPoints.Ptr() || l.numProbes != grid.lightGridPoints.Num() || l.origin != grid.lightGridOrigin || l.size != grid.lightGridSize ||
			l.bounds[0] != grid.lightGridBounds[0] || l.bounds[1] != grid.lightGridBounds[1] || l.bounds[2] != grid.lightGridBounds[2] )
	{
		c.source = grid.lightGridPoints.Ptr();
		l.origin = grid.lightGridOrigin;
		l.size = grid.lightGridSize;
		for( int k = 0; k < 3; k++ )
		{
			l.bounds[k] = grid.lightGridBounds[k];
		}
		l.numProbes = grid.lightGridPoints.Num();
		l.maxMove = 0.0f;
		c.probes.SetNum( l.numProbes );
		const int rowStride = Max( 1, l.bounds[0] );
		const int planeStride = Max( 1, l.bounds[0] * l.bounds[1] );
		for( int i = 0; i < l.numProbes; i++ )
		{
			const lightGridPoint_t& gp = grid.lightGridPoints[i];
			c.probes[i].Set( gp.origin.x, gp.origin.y, gp.origin.z, gp.valid ? 1.0f : 0.0f );
			if( gp.valid )
			{
				// the probe's lattice spot, as CalculateLightGridPointPositions places it before a nudge
				const int x = i % rowStride;
				const int y = ( i / rowStride ) % Max( 1, l.bounds[1] );
				const int z = i / planeStride;
				const idVec3 spot = l.origin + idVec3( x * l.size[0], y * l.size[1], z * l.size[2] );
				l.maxMove = Max( l.maxMove, ( gp.origin - spot ).Length() );
			}
		}
	}
	l.probes = c.probes.Ptr();		// the list may have moved when caches grew ( its elements are copied )
	return l;
}

/*
==================
R_BounceGather

The frame's points in frame memory, grouped by the area each lies in, and for each area its valid probes within the reach of one
of its points ( R_BounceLatticeGather: each probe once, ascending ), each with the mask of the area's points that reach it
==================
*/
static bounceFrame_t* R_BounceGather( idRenderWorldLocal* world, bounceRecord_t& rec )
{
	bounceFrame_t* frame = ( bounceFrame_t* )R_FrameAlloc( sizeof( bounceFrame_t ), FRAME_ALLOC_DRAW_COMMAND );
	frame->stamp = tr.frameCount;
	frame->points = NULL;
	frame->numPoints = 0;
	frame->areas = NULL;
	frame->numAreas = 0;
	const int numPoints = rec.points.Num();
	if( numPoints == 0 )
	{
		return frame;
	}
	// by area ( insertion: a few dozen points; equal areas keep their order )
	for( int i = 1; i < numPoints; i++ )
	{
		for( int j = i; j > 0 && rec.points[j - 1].area > rec.points[j].area; j-- )
		{
			SwapValues( rec.points[j - 1], rec.points[j] );
		}
	}
	bouncePoint_t* points = ( bouncePoint_t* )R_FrameAlloc( numPoints * sizeof( bouncePoint_t ), FRAME_ALLOC_DRAW_COMMAND );
	bounceArea_t* areas = ( bounceArea_t* )R_FrameAlloc( numPoints * sizeof( bounceArea_t ), FRAME_ALLOC_DRAW_COMMAND );
	const float reach = r_bounceReach.GetFloat();
	// the front end's alone ( serial ): the gather's output and working rows, grown to the largest area met
	static idList<int, TAG_RENDER> found;
	static idList<uint64, TAG_RENDER> foundMasks;
	static idList<bounceSpan_t, TAG_RENDER> spans;
	static idList<int, TAG_RENDER> reached;
	static idList<float, TAG_RENDER> soa;
	int numAreas = 0;
	for( int i = 0; i < numPoints; )
	{
		const int a = rec.points[i].area;
		int end = i;
		while( end < numPoints && rec.points[end].area == a )
		{
			points[end] = rec.points[end].point;
			end++;
		}
		const bounceLattice_t& lattice = R_BounceAreaLattice( world->portalAreas[a].lightGrid, a );
		if( found.Num() < lattice.numProbes )
		{
			found.SetNum( lattice.numProbes );
			foundMasks.SetNum( lattice.numProbes );
		}
		const int padded = ( end - i + 3 ) & ~3;
		if( spans.Num() < padded )
		{
			spans.SetNum( padded );
			reached.SetNum( padded );
			soa.SetNum( 3 * padded );
		}
		const int numFound = R_BounceLatticeGather( lattice, points + i, end - i, reach, found.Ptr(), foundMasks.Ptr(), reached.Ptr(), spans.Ptr(), soa.Ptr() );
		for( int p = i; p < end; p++ )
		{
			rec.points[p].probes = reached[p - i];
		}
		int* probes = ( int* )R_FrameAlloc( Max( 1, numFound ) * sizeof( int ), FRAME_ALLOC_DRAW_COMMAND );
		uint64* masks = ( uint64* )R_FrameAlloc( Max( 1, numFound ) * sizeof( uint64 ), FRAME_ALLOC_DRAW_COMMAND );
		memcpy( probes, found.Ptr(), numFound * sizeof( int ) );
		memcpy( masks, foundMasks.Ptr(), numFound * sizeof( uint64 ) );
		bounceArea_t& ba = areas[numAreas++];
		ba.areaNum = a;
		ba.firstPoint = i;
		ba.numPoints = end - i;
		ba.probes = probes;
		ba.masks = masks;
		ba.numProbes = numFound;
		i = end;
	}
	frame->points = points;
	frame->numPoints = numPoints;
	frame->areas = areas;
	frame->numAreas = numAreas;
	return frame;
}

/*
==================
R_BounceRecordAreas

The frame's areas, probes and masks copied into the record for listBouncePoints, each area with a hash of its probes and masks
in order ( FNV-1a over their bytes )
==================
*/
static void R_BounceRecordAreas( const bounceFrame_t* frame, bounceRecord_t& rec )
{
	rec.areas.SetNum( 0 );
	rec.probes.SetNum( 0 );
	rec.masks.SetNum( 0 );
	for( int i = 0; i < frame->numAreas; i++ )
	{
		const bounceArea_t& ba = frame->areas[i];
		bounceRecordArea_t& ra = rec.areas.Alloc();
		ra.area = ba.areaNum;
		ra.firstPoint = ba.firstPoint;
		ra.numPoints = ba.numPoints;
		ra.firstProbe = rec.probes.Num();
		ra.numProbes = ba.numProbes;
		uint32 hash = 2166136261u;
		for( int k = 0; k < ba.numProbes; k++ )
		{
			rec.probes.Append( ba.probes[k] );
			rec.masks.Append( ba.masks[k] );
			const byte* bytes[2] = { ( const byte* )&ba.probes[k], ( const byte* )&ba.masks[k] };
			const int sizes[2] = { ( int )sizeof( int ), ( int )sizeof( uint64 ) };
			for( int part = 0; part < 2; part++ )
			{
				for( int j = 0; j < sizes[part]; j++ )
				{
					hash = ( hash ^ bytes[part][j] ) * 16777619u;
				}
			}
		}
		ra.hash = hash;
	}
}

/*
==================
R_BounceCastView
==================
*/
const bounceFrame_t* R_BounceCastView( viewDef_t* viewDef )
{
	if( viewDef == NULL || !viewDef->isMainView || ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) != 0 || !R_BounceWanted( viewDef ) )
	{
		return NULL;
	}
	const uint64 start = Sys_Microseconds();
	idRenderWorldLocal* world = static_cast<idRenderWorldLocal*>( viewDef->renderWorld );
	const renderView_t& view = viewDef->renderView;
	const float time = view.time[0] * 0.001f;		// R_AddSingleLight's
	bounceRecord_t& rec = bounceRecord;
	rec.frame = tr.frameCount;
	rec.candidates.SetNum( 0 );
	rec.points.SetNum( 0 );
	rec.rays = 0;
	rec.misses = 0;
	rec.usTraces = 0;
	static idList<float, TAG_RENDER> regs;		// the front end's alone ( serial )
	static idList<float, TAG_RENDER> materialRegs;
	// each material's albedo once a cast: it rests on the material, the view's time and its global parms alone
	struct bounceAlbedo_t
	{
		const idMaterial*	material;
		idVec3				albedo;
		bool				known;
	};
	static idList<bounceAlbedo_t, TAG_RENDER> albedos;
	albedos.SetNum( 0 );

	// ---- the candidates: lights of this view's flood with a kind whose switch is on ----
	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		const idRenderLightLocal* light = vLight->lightDef;
		if( light == NULL || light->lightShader == NULL || light->parms.parallel )
		{
			continue;
		}
		int kind = light->parms.bounceKind & 0xff;
		if( kind == BOUNCE_KIND_NONE && r_bounceTestMapLights.GetBool() && light->parms.pointLight )
		{
			kind = BOUNCE_KIND_FX;		// test: a map light ranked and cast as an fx light
		}
		if( kind == BOUNCE_KIND_NONE || kind >= BOUNCE_KIND_COUNT || !R_BounceKindOn( kind ) )
		{
			continue;
		}
		// R_AddSingleLight's view tests ( a weapon's light for its owner's view only, its world light for every other )
		if( light->parms.suppressLightInViewID && light->parms.suppressLightInViewID == view.viewID )
		{
			continue;
		}
		if( light->parms.allowLightInViewID && light->parms.allowLightInViewID != view.viewID )
		{
			continue;
		}
		const idMaterial* shader = light->lightShader;
		regs.SetNum( Max( ( int )EXP_REG_NUM_PREDEFINED, shader->GetNumRegisters() ) );
		shader->EvaluateRegisters( regs.Ptr(), light->parms.shaderParms, view.shaderParms, time, light->parms.referenceSound );
		idVec3 colour;
		R_BounceLightAt( light, regs.Ptr(), 0.5f, 0.5f, 0.5f, &colour );
		const float brightest = Max( colour.x, Max( colour.y, colour.z ) );
		if( !( brightest > 0.0f ) || IsNAN( colour ) )
		{
			continue;
		}
		bounceCandidate_t& c = rec.candidates.Alloc();
		c.lightIndex = light->index;
		c.kind = kind;
		c.colour = colour;
		c.importance = brightest / Max( ( light->globalLightOrigin - view.vieworg ).Length(), BOUNCE_EYE_NEAR );
		c.rays = -1;
	}
	if( rec.candidates.Num() > 1 )
	{
		qsort( rec.candidates.Ptr(), rec.candidates.Num(), sizeof( bounceCandidate_t ), R_BounceSortCandidates );
	}

	// ---- the budget, then each taken light's rays and points ----
	const int maxLights = r_bounceLights.GetInteger();
	const int maxPoints = Min( r_bouncePoints.GetInteger(), BOUNCE_MAX_POINTS );
	const bool sendNothing = r_bounceTest.GetInteger() == 1;
	int lights = 0;
	int rays = 0;
	for( int ci = 0; ci < rec.candidates.Num() && lights < maxLights; ci++ )
	{
		bounceCandidate_t& c = rec.candidates[ci];
		const idRenderLightLocal* light = world->lightDefs[c.lightIndex];
		bounceRay_t lightRays[9];
		const bool projected = !light->parms.pointLight;		// the shape follows the light, not the kind
		const int n = projected ? R_BounceProjectedRays( light, viewDef, lightRays ) : R_BouncePointRays( light, lightRays );
		if( n == 0 || rays + n > maxPoints )
		{
			continue;		// a light whose rays do not all fit sends none; a smaller one after it may
		}
		lights++;
		rays += n;
		c.rays = n;
		const idMaterial* shader = light->lightShader;
		regs.SetNum( Max( ( int )EXP_REG_NUM_PREDEFINED, shader->GetNumRegisters() ) );
		shader->EvaluateRegisters( regs.Ptr(), light->parms.shaderParms, view.shaderParms, time, light->parms.referenceSound );
		const int skipEntity = ( ( light->parms.bounceKind >> 8 ) & 0xffff ) - 1;
		// the light's rays in one call ( the game shares the work they have in common )
		idVec3 starts[9];
		idVec3 ends[9];
		int traced[9];
		bounceTraceHit_t hits[9];
		int numTraced = 0;
		for( int r = 0; r < n; r++ )
		{
			const bounceRay_t& ray = lightRays[r];
			if( ray.length < 1.0f )
			{
				continue;
			}
			starts[numTraced] = ray.start;
			ends[numTraced] = ray.start + ray.dir * ray.length;
			traced[numTraced++] = r;
		}
		const uint64 t0 = Sys_Microseconds();
		if( numTraced > 0 )
		{
			world->bounceTrace( starts, ends, numTraced, skipEntity, hits );
		}
		rec.usTraces += ( int )( Sys_Microseconds() - t0 );
		for( int q = 0; q < numTraced; q++ )
		{
			const int r = traced[q];
			const bounceRay_t& ray = lightRays[r];
			const bounceTraceHit_t& hit = hits[q];
			rec.rays++;
			if( !hit.hit )
			{
				rec.misses++;
				continue;
			}
			int known = -1;
			for( int k = 0; k < albedos.Num(); k++ )
			{
				if( albedos[k].material == hit.material )
				{
					known = k;
					break;
				}
			}
			if( known < 0 )
			{
				bounceAlbedo_t& entry = albedos.Alloc();
				entry.material = hit.material;
				entry.known = R_BounceMaterialAlbedo( hit.material, time, view.shaderParms, materialRegs, entry.albedo );
				known = albedos.Num() - 1;
			}
			const idVec3 albedo = albedos[known].albedo;
			if( !albedos[known].known )
			{
				continue;		// a material without a known diffuse image sends nothing
			}
			idVec3 normal = hit.normal;
			float cosine = -( normal * ray.dir );
			if( cosine < 0.0f )
			{
				normal = -normal;		// a two-sided surface seen from behind
				cosine = -cosine;
			}
			const float d = ( hit.point - ray.start ) * ray.dir;
			if( !( d > 1.0f ) || normal.LengthSqr() < 0.5f )
			{
				continue;
			}
			bounceRecordPoint_t p;
			p.lit.Zero();
			p.omega = ray.omega;
			p.flux = 0.0f;
			idVec3 power;
			float area;
			if( projected )
			{
				// the patch the ray stands for: omega d^2 / cos, held finite at grazing and to the entity's size; its radiance
				// albedo x lit x 3 x cos ( the bake's fixed light scale, LIGHTGRID_BAKE_LIGHT_SCALE ); P = radiance x area
				const float depth = ( hit.point - ray.start ) * ray.axis;
				const float u = Max( ( depth - ray.depthStart ) * ray.depthScale, 1.0f / 16.0f );		// the falloff image's black edge texel
				p.lit = R_BounceLightAt( light, regs.Ptr(), ray.s, ray.t, u, NULL );
				area = ray.omega * d * d / Max( cosine, BOUNCE_MIN_COSINE );
				if( hit.patchLimit > 0.0f )
				{
					area = Min( area, hit.patchLimit );
				}
				for( int k = 0; k < 3; k++ )
				{
					power[k] = albedo[k] * p.lit[k] * LIGHTGRID_BAKE_LIGHT_SCALE * cosine * area;
				}
			}
			else
			{
				// the light's cross-section on the hit's plane: P = albedo x 3 x sum( lit x cos x cell ), A its lit cells; held to the
				// entity's size by the share of the cells kept
				float litArea;
				const idVec3 flux = R_BouncePlaneFlux( light, regs.Ptr(), hit.point, normal, litArea );
				area = litArea;
				float keep = 1.0f;
				if( hit.patchLimit > 0.0f && litArea > hit.patchLimit )
				{
					keep = hit.patchLimit / litArea;
					area = hit.patchLimit;
				}
				for( int k = 0; k < 3; k++ )
				{
					power[k] = albedo[k] * flux[k] * LIGHTGRID_BAKE_LIGHT_SCALE * keep;
				}
				p.flux = Max( flux.x, Max( flux.y, flux.z ) );
			}
			if( IsNAN( power ) || !( Max( power.x, Max( power.y, power.z ) ) > 0.0f ) || !( area > 0.0f ) )
			{
				continue;
			}
			const int areaNum = world->PointInArea( hit.point + normal );
			if( areaNum < 0 || areaNum >= world->NumAreas() || world->portalAreas[areaNum].lightGrid.lightGridPoints.Num() == 0 )
			{
				continue;		// outside every area, or an area without a grid
			}
			p.point.origin = hit.point;
			p.point.patchArea = area;
			p.point.normal = normal;
			p.point.pad0 = 0.0f;
			p.point.power = sendNothing ? vec3_zero : power;
			p.point.pad1 = 0.0f;
			p.lightIndex = c.lightIndex;
			p.kind = c.kind;
			p.ray = r;
			p.area = areaNum;
			p.probes = 0;
			p.material = hit.material;
			p.albedo = albedo;
			p.distance = d;
			p.cosine = cosine;
			p.patchLimit = hit.patchLimit;
			rec.points.Append( p );
		}
	}
	const uint64 gatherStart = Sys_Microseconds();
	const bounceFrame_t* frame = R_BounceGather( world, rec );
	const uint64 end = Sys_Microseconds();
	rec.usGather = ( int )( end - gatherStart );
	rec.usTotal = ( int )( end - start );
	R_BounceRecordAreas( frame, rec );		// after the timed step
	const int slot = bounceTimes.count % BOUNCE_TIME_FRAMES;
	bounceTimes.total[slot] = rec.usTotal;
	bounceTimes.traces[slot] = rec.usTraces;
	bounceTimes.gather[slot] = rec.usGather;
	bounceTimes.rays[slot] = rec.rays;
	bounceTimes.count++;
	return frame;
}

/*
==================
bounceTimes

The timing gate's CPU side: over the last casts ( at most 1,024; bounceTimes reset starts again ), the medians, 90th percentiles
and largest of the whole step's time and the traces' time, in microseconds, on the thread that runs the front end
==================
*/
static int R_BounceSortInts( const void* a, const void* b )
{
	return *( const int* )a - *( const int* )b;
}

CONSOLE_COMMAND( bounceTimes, "bounce light's CPU time a cast: medians, 90th percentiles and largest over the last casts; bounceTimes reset", NULL )
{
	extern void R_BounceGpuTimes( int& count, const int*& us );		// RenderWorld_lightsets.cpp: the bounce passes' GPU times
	extern void R_BounceGpuTimesReset();
	if( args.Argc() > 1 && !idStr::Icmp( args.Argv( 1 ), "reset" ) )
	{
		bounceTimes.count = 0;
		R_BounceGpuTimesReset();
		common->Printf( "bounceTimes: reset\n" );
		return;
	}
	const int n = Min( bounceTimes.count, BOUNCE_TIME_FRAMES );
	if( n == 0 )
	{
		common->Printf( "bounceTimes: no cast recorded\n" );
		return;
	}
	idTempArray<int> sorted( n );
	const int* series[4] = { bounceTimes.total, bounceTimes.traces, bounceTimes.gather, bounceTimes.rays };
	const char* names[4] = { "step us", "traces us", "probes us", "rays" };
	for( int s = 0; s < 4; s++ )
	{
		memcpy( sorted.Ptr(), series[s], n * sizeof( int ) );
		qsort( sorted.Ptr(), n, sizeof( int ), R_BounceSortInts );
		common->Printf( "bounceTimes: %s over %i casts: median %i p90 %i max %i\n", names[s], n, sorted[n / 2], sorted[( n * 9 ) / 10], sorted[n - 1] );
	}
	int gn = 0;
	const int* gus = NULL;
	R_BounceGpuTimes( gn, gus );
	if( gn > 0 )
	{
		idTempArray<int> g( gn );
		memcpy( g.Ptr(), gus, gn * sizeof( int ) );
		qsort( g.Ptr(), gn, sizeof( int ), R_BounceSortInts );
		common->Printf( "bounceTimes: GPU us ( the bounce passes, a frame ) over %i frames: median %i p90 %i max %i\n", gn, g[gn / 2], g[( gn * 9 ) / 10], g[gn - 1] );
	}
}

/*
==================
listBouncePoints

The last main view's candidates and points, with every number the energy gate checks: a projected light's P = albedo x lit x 3
x cos x A, A = omega x d^2 / max( cos, 0.05 ) held to the entity's patch limit; a point light's P = albedo x 3 x its
cross-section's sum, A its lit cells
==================
*/
CONSOLE_COMMAND( listBouncePoints, "lists the last main view's bounce lights and points ( r_bounceLights )", NULL )
{
	const bounceRecord_t& rec = bounceRecord;
	common->Printf( "bounce frame %i ( now %i ): %i candidates, %i rays, %i misses, %i points; traces %i us, probes %i us, the whole step %i us; r_bounceLights %i r_bouncePoints %i r_bounceReach %g r_bounceTest %i\n",
					rec.frame, tr.frameCount, rec.candidates.Num(), rec.rays, rec.misses, rec.points.Num(), rec.usTraces, rec.usGather, rec.usTotal,
					r_bounceLights.GetInteger(), r_bouncePoints.GetInteger(), r_bounceReach.GetFloat(), r_bounceTest.GetInteger() );
	for( int i = 0; i < rec.candidates.Num(); i++ )
	{
		const bounceCandidate_t& c = rec.candidates[i];
		common->Printf( "bounce light %i: def %i kind %s colour %.6g %.6g %.6g importance %.6g rays %i\n", i, c.lightIndex, bounceKindNames[c.kind],
						c.colour.x, c.colour.y, c.colour.z, c.importance, c.rays );
	}
	const bool listProbes = args.Argc() > 1 && !idStr::Icmp( args.Argv( 1 ), "probes" );
	if( args.Argc() > 1 && !listProbes && tr.primaryWorld != NULL )
	{
		// listBouncePoints all: every light def that carries a bounce kind now
		const idRenderWorldLocal* world = tr.primaryWorld;
		for( int i = 0; i < world->lightDefs.Num(); i++ )
		{
			const idRenderLightLocal* light = world->lightDefs[i];
			if( light == NULL || light->parms.bounceKind == 0 )
			{
				continue;
			}
			common->Printf( "bounce def %i: kind %i owner %i point %i at %.1f %.1f %.1f allow %i suppress %i shader %s parms %.3g %.3g %.3g\n", i,
							light->parms.bounceKind & 0xff, ( ( light->parms.bounceKind >> 8 ) & 0xffff ) - 1, light->parms.pointLight ? 1 : 0,
							light->parms.origin.x, light->parms.origin.y, light->parms.origin.z, light->parms.allowLightInViewID, light->parms.suppressLightInViewID,
							light->lightShader ? light->lightShader->GetName() : "-", light->parms.shaderParms[0], light->parms.shaderParms[1], light->parms.shaderParms[2] );
		}
	}
	for( int i = 0; i < rec.points.Num(); i++ )
	{
		const bounceRecordPoint_t& p = rec.points[i];
		common->Printf( "bounce point %i: def %i kind %s ray %i area %i at %.3f %.3f %.3f normal %.4f %.4f %.4f material %s albedo %.6g %.6g %.6g lit %.6g %.6g %.6g omega %.6g d %.4f cos %.5f flux %.6g limit %.6g A %.6g P %.6g %.6g %.6g probes %i\n",
						i, p.lightIndex, bounceKindNames[p.kind], p.ray, p.area, p.point.origin.x, p.point.origin.y, p.point.origin.z,
						p.point.normal.x, p.point.normal.y, p.point.normal.z, p.material ? p.material->GetName() : "-",
						p.albedo.x, p.albedo.y, p.albedo.z, p.lit.x, p.lit.y, p.lit.z, p.omega, p.distance, p.cosine, p.flux, p.patchLimit,
						p.point.patchArea, p.point.power.x, p.point.power.y, p.point.power.z, p.probes );
	}
	// each area's probes as the gather gave them: their count and hash; listBouncePoints probes: every probe and its mask
	for( int i = 0; i < rec.areas.Num(); i++ )
	{
		const bounceRecordArea_t& ra = rec.areas[i];
		common->Printf( "bounce area %i: area %i points %i .. %i probes %i hash %08x\n", i, ra.area, ra.firstPoint, ra.firstPoint + ra.numPoints - 1, ra.numProbes, ra.hash );
		if( listProbes )
		{
			for( int k = 0; k < ra.numProbes; k++ )
			{
				const uint64 mask = rec.masks[ra.firstProbe + k];
				common->Printf( "bounce probe %i: area %i probe %i mask %08x%08x\n", k, ra.area, rec.probes[ra.firstProbe + k], ( uint32 )( mask >> 32 ), ( uint32 )mask );
			}
		}
	}
}

/*
==================
imageBounceInfo

A test: an image's kept mean and its CPU copy's size ( idImage::GetBounceAverage ), and a material's albedo as a bounce point
takes it
==================
*/
CONSOLE_COMMAND( imageBounceInfo, "test: imageBounceInfo <image or material>: the bounce light's CPU copies of an image, or a material's albedo", NULL )
{
	if( args.Argc() < 2 )
	{
		common->Printf( "imageBounceInfo <image or material>\n" );
		return;
	}
	idImage* image = globalImages->GetImage( args.Argv( 1 ) );
	if( image != NULL )
	{
		idVec3 mean, centre( -1.0f, -1.0f, -1.0f );
		const bool known = image->GetBounceAverage( mean );
		const bool thumb = image->SampleBounceThumb( 0.5f, 0.5f, centre );
		common->Printf( "imageBounceInfo: image %s usage %i format %i: mean %s %.6g %.6g %.6g, copy %s, centre %.6g %.6g %.6g\n", image->GetName(),
						( int )image->GetUsage(), ( int )image->GetOpts().format, known ? "known" : "NOT KNOWN", mean.x, mean.y, mean.z,
						thumb ? "kept" : "none", centre.x, centre.y, centre.z );
	}
	const idMaterial* material = declManager->FindMaterial( args.Argv( 1 ), false );
	if( material != NULL )
	{
		idList<float, TAG_RENDER> regs;
		idVec3 albedo;
		const float zeros[MAX_GLOBAL_SHADER_PARMS] = {};
		const bool ok = R_BounceMaterialAlbedo( material, 0.0f, zeros, regs, albedo );
		common->Printf( "imageBounceInfo: material %s: albedo %s %.6g %.6g %.6g\n", material->GetName(), ok ? "" : "( none )", albedo.x, albedo.y, albedo.z );
	}
}
