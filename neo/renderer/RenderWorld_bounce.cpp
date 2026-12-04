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
#include "Model_local.h"		// idRenderModelMD5's meshes ( R_BounceEntityMaterial )

/*
===============================================================================

TRACK J ( WP-J30, WP-J31 ): bounce light from moving lights. Design: plans/renderer-upgrade/bounce-2026-11-27/00-PROPOSAL.md
sections 4 and 5; the form built: jkl-2026-12-02/lanes/j/J30/DESIGN-NOTES.md.

Each main view, serially in the front end ( R_RenderView, after the previous frame's shadow jobs are waited for and before
R_AddLights ), the lights of the view's flood that carry a bounce kind ( renderLight_t::bounceKind, written by the game ) are
ranked by their colour now over their distance from the eye ( the view's own flashlight before all ), and the first r_bounceLights cast rays through the game's own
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

static const float BOUNCE_EYE_NEAR = 64.0f;			// the ranking's floor on a light's distance from the eye
static const float BOUNCE_FLASHLIGHT_AT_EYE = 64.0f;	// a projected light further from the eye than this is cast from its own place
static const float BOUNCE_MIN_COSINE = 0.05f;		// a grazing hit's patch held finite
static const float BOUNCE_SPOT_MIN_Z_NEAR = 8.0f;	// R_ComputeSpotLightProjectionMatrix's ( RenderWorld_defs.cpp )
static const float BOUNCE_SPOT_MIN_Z_FAR = 16.0f;
static const float BOUNCE_AREA_STEP = 1.0f;			// a hit's area is the one this far back along its ray

static const char* bounceKindNames[BOUNCE_KIND_COUNT] = { "none", "flashlight", "projectile", "explosion", "fx", "muzzle" };

// ---- the last main view's record, for listBouncePoints ( the front end's ) ----
struct bounceCandidate_t
{
	int					lightIndex;
	int					kind;
	idVec3				colour;
	float				importance;
	int					rays;			// -1: not taken
	int					regs;			// its registers' first in bounceScratch.candidateRegs ( this cast's )
	bool				first;			// the view's own flashlight: it takes its rays before every other light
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
	float				flux;			// a point light: the light on its part of its plane ( lit x cos x area, its largest channel )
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
};

// a hit that made no point, and why ( listBouncePoints: a gate can see a ray's fate )
struct bounceRecordDrop_t
{
	int					lightIndex;
	int					ray;
	idVec3				point;
	const idMaterial*	material;
	int					entityHandle;
	const char*			reason;
};

static struct bounceRecord_t
{
	int										frame;
	idList<bounceCandidate_t, TAG_RENDER>	candidates;
	idList<bounceRecordPoint_t, TAG_RENDER>	points;
	idList<bounceRecordDrop_t, TAG_RENDER>	drops;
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

// each material's albedo, found once a cast
struct bounceAlbedo_t
{
	const idMaterial*	material;
	idVec3				albedo;
	bool				known;
};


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
	// a NaN as 0 ( ClampFloat passes it, and its index was INT_MIN: the second review of WP-J30, Neon 3 )
	const float x = ( c > 0.0f ) ? ( ( c < 1.0f ) ? c * 1024.0f : 1024.0f ) : 0.0f;
	const int i = idMath::ClampInt( 0, 1023, idMath::Ftoi( x ) );
	const float f = x - i;
	return table[i] * ( 1.0f - f ) + table[i + 1] * f;
}

// v held to 0 .. 1, a NaN as 0 ( idMath::ClampFloat passes a NaN: the second review of WP-J30, Neon 3 )
static float R_BounceSaturate( float v )
{
	return ( v > 0.0f ) ? ( ( v < 1.0f ) ? v : 1.0f ) : 0.0f;
}

/*
==================
R_BounceMaterialAlbedo

The diffuse albedo a bounce point takes from the hit's material: the image mean of its first diffuse stage whose condition
passes, each texel's sRGB to linear first as the interaction shaders read it ( idImage::GetBounceAverageLinear: a mean taken
before the conversion read a high-contrast map darker, the review of WP-J30, Carbon 8 ), times the stage's colour; the
registers are the material's with the entity parms at 1 at the view's time. A PBR material's metal ( the _rmao image of its
first specular stage that passes, its mean green raw as the shader reads it ) sends no diffuse light. false: no such diffuse
stage or no mean: no point
==================
*/
static bool R_BounceMaterialAlbedo( const idMaterial* material, float time, const float* globalParms, idList<float, TAG_RENDER>& regs, idVec3& albedo )
{
	albedo.Zero();
	if( material == NULL )
	{
		return false;
	}
	static const float unitParms[MAX_ENTITY_SHADER_PARMS] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
	regs.SetNum( Max( ( int )EXP_REG_NUM_PREDEFINED, material->GetNumRegisters() ) );
	material->EvaluateRegisters( regs.Ptr(), unitParms, globalParms, time, NULL );
	const float* r = regs.Ptr();
	// the first stage of each kind that draws now ( a stage switched off by its condition hides nothing behind it: the review of
	// WP-J30, Neon 9 )
	const shaderStage_t* diffuse = NULL;
	const shaderStage_t* specular = NULL;
	for( int s = 0; s < material->GetNumStages(); s++ )
	{
		const shaderStage_t* stage = material->GetStage( s );
		if( !r[stage->conditionRegister] )
		{
			continue;
		}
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
	// a defaulted image ( its file missing ) carries a copy of black, what the GPU samples: no albedo ( the second review of WP-J30,
	// Carbon 6; the third, Neon 1: the copy, published atomically, not idImage::defaulted, which the load rewrites while the cast runs;
	// under com_developer 1 the default pattern is drawn, and its copy bounces as drawn )
	if( diffuse == NULL || diffuse->texture.image == NULL || !diffuse->texture.image->GetBounceAverageLinear( mean ) )
	{
		return false;
	}
	for( int c = 0; c < 3; c++ )
	{
		albedo[c] = R_BounceSaturate( mean[c] ) * R_BounceSaturate( r[diffuse->color.registers[c]] );
	}
	idVec3 rmao;
	if( specular != NULL && specular->texture.image != NULL &&
			( specular->texture.image->GetUsage() == TD_SPECULAR_PBR_RMAO || specular->texture.image->GetUsage() == TD_SPECULAR_PBR_RMAOD ) &&
			specular->texture.image->GetBounceAverage( rmao ) )
	{
		albedo *= 1.0f - R_BounceSaturate( rmao.y );
	}
	return albedo.x > 0.0f || albedo.y > 0.0f || albedo.z > 0.0f;
}

// a light image's value at ( s, t ) from its CPU copy; an image without a copy ( too large without mips, a format the CPU does not
// decode ) counts its mean, and one with neither counts 1 ( the review of WP-J30, Neon 9 ); a defaulted image ( its file missing ) carries
// a copy of black, as the cleared texture the GPU samples ( the second review of WP-J30, Carbon 6; the third, Neon 1: read from the copy,
// not from idImage::defaulted )
static void R_BounceSampleLightImage( const idImage* image, float s, float t, idVec3& rgb )
{
	rgb.Set( 1.0f, 1.0f, 1.0f );
	if( image != NULL && !image->SampleBounceThumb( s, t, rgb ) )
	{
		image->GetBounceAverage( rgb );
	}
}

/*
==================
R_BounceLightAt

The light a light's stages send at the coordinates ( s, t ) of their projection images and u of the light's falloff image, as
interaction.ps.hlsl lights a surface: for each stage whose condition passes, its colour ( the registers, each channel under
0.001 as 0, as R_AddSingleLight ) times sRGBToLinear( projection x falloff ), the images sampled from their CPU copies
( R_BounceSampleLightImage )
==================
*/
static idVec3 R_BounceLightAt( const idRenderLightLocal* light, const float* regs, float s, float t, float u )
{
	idVec3 sum( 0.0f, 0.0f, 0.0f );
	idVec3 falloff;
	R_BounceSampleLightImage( light->falloffImage, u, 0.5f, falloff );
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
		idVec3 proj;
		R_BounceSampleLightImage( stage->texture.image, s, t, proj );
		for( int k = 0; k < 3; k++ )
		{
			sum[k] += c[k] * R_BounceLinear( proj[k] * falloff[k] );
		}
	}
	return sum;
}

// the sum of the colours of a light's stages whose condition passes, each channel under 0.001 as 0 ( R_BounceLightAt's colours,
// no image read: the budget's ranking, the review of WP-J30, Neon 17 )
static idVec3 R_BounceLightColour( const idRenderLightLocal* light, const float* regs )
{
	idVec3 colour( 0.0f, 0.0f, 0.0f );
	const idMaterial* shader = light->lightShader;
	for( int i = 0; i < shader->GetNumStages(); i++ )
	{
		const shaderStage_t* stage = shader->GetStage( i );
		if( !regs[stage->conditionRegister] )
		{
			continue;
		}
		for( int k = 0; k < 3; k++ )
		{
			const float v = regs[stage->color.registers[k]];
			colour[k] += ( v < 0.001f ) ? 0.0f : v;
		}
	}
	return colour;
}

// every channel a finite number ( a NaN or an infinity fails: the review of WP-J30, Neon 7 )
static bool R_BounceFinite( const idVec3& v )
{
	return v.x * 0.0f == 0.0f && v.y * 0.0f == 0.0f && v.z * 0.0f == 0.0f;
}

// the light at a world point through the light's own projection planes ( the shader's texgen: s / q, t / q, the falloff at
// plane 3, row 0.5 )
static idVec3 R_BounceLightAtPoint( const idRenderLightLocal* light, const float* regs, const idVec3& p )
{
	const float q = light->lightProject[2].Distance( p );
	if( !( q > 0.0f ) )
	{
		return vec3_zero;
	}
	const float s = light->lightProject[0].Distance( p ) / q;
	const float t = light->lightProject[1].Distance( p ) / q;
	const float u = light->lightProject[3].Distance( p );
	// the tests as the ranges they keep, so that a NaN fails them ( the second review of WP-J30, Neon 3 )
	if( !( s >= 0.0f && s <= 1.0f && t >= 0.0f && t <= 1.0f && u >= 0.0f && u <= 1.0f ) )
	{
		return vec3_zero;		// outside the light's box ( its images clamp to zero there )
	}
	return R_BounceLightAt( light, regs, s, t, u );
}

// a ray of a light: from start along dir ( unit ) to length; a projected light's ray stands for omega steradians at ( s, t )
// of its images, its falloff coordinate ( depth along axis - depthStart ) x depthScale, lit for depths depthStart to depthEnd
struct bounceRay_t
{
	idVec3				start;
	idVec3				dir;
	float				length;
	float				omega;
	float				s, t;
	idVec3				axis;
	float				depthStart, depthScale, depthEnd;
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
and the four corners: "the centre and two rings of four" ), each with its cell's exact solid angle. The view's own light at the
eye ( allowLightInViewID, the flashlight or a weapon's beam, which sway with the weapon while the camera need not: the design's
rule 2 ) casts from the VIEW's origin along the view's axis; any other from its own place and axis ( a camera or third-person
view, another player's light ). Depths as R_ComputeSpotLightProjectionMatrix makes them: lit from zNear = max( start . target,
8 ) to zNear + zFar, zFar = max( end . target, 16 ), the falloff at ( depth - zNear ) / zFar; the image's t runs down the light's
up vector ( the review of WP-J30: Neon 4, Carbon 6 )
==================
*/
static int R_BounceProjectedRays( const idRenderLightLocal* light, const viewDef_t* viewDef, bounceRay_t rays[9] )
{
	const renderLight_t& parms = light->parms;
	const float targetLength = parms.target.Length();
	if( !( targetLength >= 1.0f ) || !R_BounceFinite( parms.target ) || !R_BounceFinite( parms.right ) || !R_BounceFinite( parms.up ) ||
			!R_BounceFinite( parms.origin ) || !R_BounceFinite( parms.start ) || !R_BounceFinite( parms.end ) )
	{
		return 0;		// a NaN or an infinity in the light's frustum casts nothing ( the second review of WP-J30, Neon 3 )
	}
	const float tanRight = parms.right.Length() / targetLength;
	const float tanUp = parms.up.Length() / targetLength;
	if( !( tanRight * 0.0f == 0.0f ) || !( tanUp * 0.0f == 0.0f ) )
	{
		return 0;
	}
	idVec3 origin, forward, right, up;
	const renderView_t& view = viewDef->renderView;
	if( parms.allowLightInViewID != 0 && parms.allowLightInViewID == view.viewID && ( parms.origin - view.vieworg ).LengthSqr() <= Square( BOUNCE_FLASHLIGHT_AT_EYE ) )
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
	const idVec3 normalizedTarget = parms.target * ( 1.0f / targetLength );
	const float zNear = Max( parms.start * normalizedTarget, BOUNCE_SPOT_MIN_Z_NEAR );
	const float zFar = Max( parms.end * normalizedTarget, BOUNCE_SPOT_MIN_Z_FAR );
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
			ray.length = ( zNear + zFar ) * stretch;		// to the frustum's far end
			ray.s = ( i + 0.5f ) / 3.0f;
			ray.t = 1.0f - ( j + 0.5f ) / 3.0f;		// row 0 is +up: t 0 ( the matrix's up row is negated )
			ray.axis = forward;
			ray.depthStart = zNear;
			ray.depthScale = 1.0f / zFar;
			ray.depthEnd = zNear + zFar;
		}
	}
	return n;
}

// a point light's six rays along its own axes, from where it lights to the face of its box on that axis ( its lightCenter may
// stand off the box's centre )
static int R_BouncePointRays( const idRenderLightLocal* light, bounceRay_t rays[6] )
{
	const renderLight_t& parms = light->parms;
	const idVec3 offset = light->globalLightOrigin - parms.origin;
	int n = 0;
	for( int k = 0; k < 3; k++ )
	{
		for( int sign = -1; sign <= 1; sign += 2 )
		{
			bounceRay_t& ray = rays[n++];
			ray.start = light->globalLightOrigin;
			ray.dir = parms.axis[k] * ( float )sign;
			ray.length = parms.lightRadius[k] - ( float )sign * ( offset * parms.axis[k] );
			ray.omega = 0.0f;
			ray.s = ray.t = 0.5f;
			ray.axis.Zero();
			ray.depthStart = 0.0f;
			ray.depthScale = 0.0f;
			ray.depthEnd = 0.0f;
		}
	}
	return n;
}

// BOUNCE_POINT_FLUX begin ( lanes/j/J30/tools/energy_ref: these lines are compiled alone and checked against a brute-force integral
// of the light over a room's surfaces )
static const int BOUNCE_FLUX_MAX_PLANES = 6;
static const int BOUNCE_FLUX_MAX_VERTS = 32;

static const float BOUNCE_FLUX_MIN_HEIGHT = 0.01f;	// a plane the light stands nearer than this takes nothing ( its cosine's integral is ~0 )

// a point light's ray's hit as a plane: the hit, the surface's unit normal on the light's side; patchLimit > 0: an entity's box,
// whose patch is a square of that area about the hit ( a monster hides only itself: its plane cuts no wall ); entity: the hit
// entity's key ( -1 the world; two hits are one plane only with the same key ); the bounds of the area the hit lies in ( the
// surface lies in them, and a wall no ray hit stands at their edge in a box-shaped area ), areaMins.x > areaMaxs.x: none known.
// valid: a hit with a plane; sends: its material's diffuse albedo is known, so its point can send the light on its part; cuts: a
// drawn world surface, which hides from the light what lies behind it ( a clip brush, a nodraw face or an entity's box does not:
// the second review of WP-J30, Carbon 4 )
struct bounceFluxPlane_t
{
	idVec3				point;
	idVec3				normal;
	idVec3				areaMins;
	idVec3				areaMaxs;
	float				patchLimit;
	int					entity;
	bool				valid;
	bool				sends;
	bool				cuts;
};

// the light at a world point, rgb, 0 outside the light's box
typedef idVec3 ( *bounceLitFunc_t )( const void* context, const idVec3& p );

// the convex polygon in[0 .. n) cut to the side of the plane where normal . p + dist >= 0, into out; returns its count
static int R_BounceClipPolygon( const idVec3* in, int n, const idVec3& normal, float dist, idVec3* out )
{
	int m = 0;
	for( int i = 0; i < n; i++ )
	{
		const idVec3& a = in[i];
		const idVec3& b = in[( i + 1 ) % n];
		const float da = normal * a + dist;
		const float db = normal * b + dist;
		if( da >= 0.0f && m < BOUNCE_FLUX_MAX_VERTS )
		{
			out[m++] = a;
		}
		// a crossing only where the edge's ends lie strictly on the two sides: an end on the plane is kept as itself ( it was kept
		// twice, a + 0 after a, filling the list with copies: the second review of WP-J30, Neon 10 )
		if( ( ( da > 0.0f && db < 0.0f ) || ( da < 0.0f && db > 0.0f ) ) && m < BOUNCE_FLUX_MAX_VERTS )
		{
			out[m++] = a + ( b - a ) * ( da / ( da - db ) );
		}
	}
	return m;
}

// the exact integral of cos over the convex polygon v[0 .. n) ( counter-clockwise about normal ) on a plane height above lightAt: height
// times the integral of 1 / | q - lightAt | dA, a log and two arctangents an edge ( Wilton et al., 1984, the potential of a uniform
// polygon ). R + l is taken as ( R^2 - l^2 ) / ( R - l ) where l < 0: a light near the plane would cancel it away in float
static float R_BouncePolygonCosine( const idVec3* v, int n, const idVec3& normal, const idVec3& lightAt, float height )
{
	if( !( height >= BOUNCE_FLUX_MIN_HEIGHT ) )
	{
		return 0.0f;		// h^2 held clear of the flush to zero ( the second review of WP-J30, Neon 3 )
	}
	const idVec3 foot = lightAt - normal * height;
	const float h2 = height * height;
	float sum = 0.0f;
	for( int i = 0; i < n; i++ )
	{
		const idVec3 a = v[i] - foot;
		const idVec3 b = v[( i + 1 ) % n] - foot;
		idVec3 l = b - a;
		if( !( l.Normalize() >= 1e-4f ) )
		{
			continue;
		}
		const idVec3 u = l.Cross( normal );		// the edge's outward normal in the plane
		const float t0 = a * u;
		if( idMath::Fabs( t0 ) < 1e-6f )
		{
			continue;		// an edge through the foot adds nothing ( its terms are t0 times finite ones )
		}
		const float lm = a * l;
		const float lp = b * l;
		const float r0 = t0 * t0 + h2;
		const float rm = idMath::Sqrt( lm * lm + r0 );
		const float rp = idMath::Sqrt( lp * lp + r0 );
		const float em = ( lm >= 0.0f ) ? rm + lm : r0 / ( rm - lm );
		const float ep = ( lp >= 0.0f ) ? rp + lp : r0 / ( rp - lp );
		sum += t0 * idMath::Log( ep / em ) - height * ( idMath::ATan( t0 * lp / ( r0 + height * rp ) ) - idMath::ATan( t0 * lm / ( r0 + height * rm ) ) );
	}
	return height * sum;
}

// the point of the convex polygon v[0 .. n) ( counter-clockwise about normal ) nearest p, a point of its plane: p where it lies inside
static idVec3 R_BounceNearestOnPolygon( const idVec3* v, int n, const idVec3& normal, const idVec3& p, bool& inside )
{
	inside = true;
	float bestDist = idMath::INFINITUM;
	idVec3 best = v[0];
	for( int i = 0; i < n; i++ )
	{
		const idVec3& a = v[i];
		const idVec3 e = v[( i + 1 ) % n] - a;
		if( ( p - a ) * e.Cross( normal ) > 0.0f )
		{
			inside = false;		// past this edge, outward
		}
		const float len2 = e.LengthSqr();
		const float f = ( len2 > 0.0f ) ? idMath::ClampFloat( 0.0f, 1.0f, ( ( p - a ) * e ) / len2 ) : 0.0f;
		const idVec3 q = a + e * f;
		const float d = ( q - p ).LengthSqr();
		if( d < bestDist )
		{
			bestDist = d;
			best = q;
		}
	}
	return inside ? p : best;
}

// three-point Gauss-Legendre on 0 .. 1
static const float bounceGaussNodes[3] = { 0.11270166537925831f, 0.5f, 0.88729833462074169f };
static const float bounceGaussWeights[3] = { 5.0f / 18.0f, 8.0f / 18.0f, 5.0f / 18.0f };

/*
==================
R_BouncePolygonFlux

Over the convex polygon v[0 .. n) ( counter-clockwise about normal ) on a plane height above lightAt: flux += the sum of lit x cos x
dA, cos the angle at the point between the normal and the light; litArea += the area where lit is not 0.

The polygon is fanned from the point of it nearest the light's foot ( the foot itself where it lies inside ), where cos peaks; each
fan triangle's cosine integral is exact ( R_BouncePolygonCosine ) and its light the cos-weighted mean of nine samples placed in
polar form about the fan's apex: three Gauss points across the far edge, uniform in u with l = r0 sinh( u ) ( l the place along the
edge from the apex's perpendicular foot on it, r0 the apex's distance from it with H beside: r0^2 = t0^2 + H^2 ), and three along
each ray, uniform in s = sqrt( r^2 + H^2 ), H the light's distance from the apex. Then dA = t0 s1 s / ( s1 + H ) du ds ( s1 the far
edge's s ), and where the apex is the foot cos = h / s, so a sample weighs h t0 s1 / ( s1 + h ), within a factor 2 of uniform in u
and s: no sample beside the foot weighs for the triangle. The
second review of WP-J30 ( Neon 2, Carbon 1 ): the fan from a corner with the samples fixed in the triangles read a light a unit from
a wall 2 to 10 times high where a sample fell on its foot. The third ( Neon 3 ): the far edge cut evenly in its length put 98 % of
the weight on the samples beside the foot when the edge passed close to it ( a light's radial falloff read 18 % high, `polytest`
A_triangle ). The third ( Neon 4 ): s1 - H and s^2 - H^2 are taken as D^2 / ( s1 + H ) and from it, without the cancellation that
dropped a small patch far from the foot ( lanes/j/J30/tools/energy_ref/polytest.cpp )
==================
*/
static void R_BouncePolygonFlux( const idVec3* v, int n, const idVec3& normal, float height, const idVec3& lightAt, bounceLitFunc_t lit, const void* context,
								 idVec3& flux, float& litArea )
{
	if( n < 3 || !( height >= BOUNCE_FLUX_MIN_HEIGHT ) )
	{
		return;
	}
	const idVec3 foot = lightAt - normal * height;
	bool inside = false;
	const idVec3 apex = R_BounceNearestOnPolygon( v, n, normal, foot, inside );
	const float h2 = height * height;
	const float H2 = h2 + ( apex - foot ).LengthSqr();		// the light's distance from the apex, squared
	const float H = idMath::Sqrt( H2 );
	for( int i = 0; i < n; i++ )
	{
		const idVec3& b = v[i];
		const idVec3& c = v[( i + 1 ) % n];
		const float twice = ( ( b - apex ).Cross( c - apex ) ) * normal;		// twice the triangle's area, signed
		const float edgeLength = ( c - b ).Length();
		if( !( twice > 1e-6f ) || !( edgeLength > 1e-6f ) )
		{
			continue;		// the edge the apex lies on, or a sliver
		}
		// a triangle small beside the light's distance ( every corner within H / 4 of the apex: the cosine changes by a few percent over
		// it ) takes its cosine from the samples below, where the exact form's logs and arctangents cancel in float ( a 0.1-unit patch 500
		// away read 2 times or nothing: the third review, Neon 4, `polytest` far_patch )
		const bool small = Max( ( b - apex ).LengthSqr(), ( c - apex ).LengthSqr() ) < 0.0625f * H2;
		float exact = 0.0f;
		if( !small )
		{
			const idVec3 triangle[3] = { apex, b, c };
			exact = R_BouncePolygonCosine( triangle, 3, normal, lightAt, height );
			if( !( exact > 0.0f ) )
			{
				continue;
			}
		}
		// the far edge from its point nearest the apex: l along it, t0 the apex's distance from its line, l = r0 sinh( u ), so s1 = r0 cosh( u )
		// and dl = s1 du; a point apex + lambda D, D = q( l ) - apex: dA = t0 dl lambda dlambda, lambda dlambda = s ds / D^2, D^2 = s1^2 - H^2
		const idVec3 e = ( c - b ) * ( 1.0f / edgeLength );
		const float t0 = twice / edgeLength;
		const float r0 = idMath::Sqrt( t0 * t0 + H2 );
		const float lm = ( b - apex ) * e;
		const float um = asinhf( lm / r0 );
		const float du = asinhf( ( ( c - apex ) * e ) / r0 ) - um;
		idVec3 weighted( 0.0f, 0.0f, 0.0f );
		float weights = 0.0f;
		float areaSum = 0.0f;
		float lightArea = 0.0f;
		for( int j = 0; j < 3; j++ )
		{
			const float u = um + du * bounceGaussNodes[j];
			const float l = r0 * sinhf( u );
			const float s1 = r0 * coshf( u );
			const idVec3 D = b + e * ( l - lm ) - apex;
			const float D2 = t0 * t0 + l * l;
			const float sum = s1 + H;
			const float span = D2 / sum;		// s1 - H without the cancellation ( the third review, Neon 4 )
			for( int k = 0; k < 3; k++ )
			{
				const float s = H + span * bounceGaussNodes[k];
				const float lambda = idMath::Sqrt( bounceGaussNodes[k] * ( s + H ) / sum );		// sqrt( s^2 - H^2 ) / |D|, never above 1
				const idVec3 q = apex + D * lambda;
				const float areaWeight = t0 * du * bounceGaussWeights[j] * bounceGaussWeights[k] * s * s1 / sum;
				const float w = areaWeight * height / ( inside ? s : idMath::Sqrt( ( q - foot ).LengthSqr() + h2 ) );		// x cos ( h / s where the apex is the foot )
				weights += w;
				areaSum += areaWeight;
				const idVec3 light = lit( context, q );
				if( light.x > 0.0f || light.y > 0.0f || light.z > 0.0f )
				{
					weighted += light * w;
					lightArea += areaWeight;
				}
			}
		}
		if( weights > 0.0f && areaSum > 0.0f )
		{
			flux += weighted * ( small ? 1.0f : exact / weights );
			litArea += 0.5f * twice * ( lightArea / areaSum );		// the lit share of the triangle's area ( three points in u do not sum its area )
		}
	}
}

/*
==================
R_BouncePointFlux

A point light's light on the surfaces its six rays hit, with no light counted twice ( the review of WP-J30: Neon 3, Carbon 2 ).
Each hit stands for its plane; a direction from the light belongs to the first of those planes it meets, so the part of plane i
that point i sends is the plane cut to the light's box ( boxNormals . p + boxDists >= 0, six planes ) and to the light's side of
every other wall plane that cuts ( a wall seen past another is behind it ) and to the bounds of its own area ( a wall no ray hit: the
light past it is not counted on the plane behind ). Two rays that hit one plane ( an oblique wall ) are one: its light goes to the
first of them that sends, the others nothing; two hits are one plane only when both are the world's, or both one entity's ( an
entity's box flush with a wall, or a patch of the wall with no albedo met first, took the wall's light and its cut with it: the
second review of WP-J30, Carbon 2, Neon 5, Qwen A new 1 ). A plane cuts the others when any of its hits is a drawn world surface
( a clip brush cut real walls away: Carbon 4 ). An entity's box ( patchLimit > 0 ) sends a square of its patch limit about the
hit, cut the same way, and cuts no wall: it hides only itself. extent: a distance from lightAt to every point of the box.

flux[i] = the sum over that part of lit( q ) x cos( q ) dA, rgb ( the light the surface there takes in, the interaction shader's
diffuse term without the albedo and the light scale ); litArea[i] = the part's area where lit is not 0. A missed ray, a plane the
light is behind, a hit that does not send or a later copy: 0.

For a box-shaped area the parts tile the light's reach exactly, whatever walls the rays hit; where a wall no ray hit stands
inside the area's bounds ( a concave room, an oblique wall between the axes ) the light past it counts on the plane behind:
lanes/j/J30/tools/energy_ref measures both against the brute-force integral
==================
*/
static void R_BouncePointFlux( const idVec3& lightAt, const idVec3* boxNormals, const float* boxDists, float extent, const bounceFluxPlane_t* planes,
							   int numPlanes, bounceLitFunc_t lit, const void* context, idVec3* flux, float* litArea )
{
	numPlanes = Min( numPlanes, BOUNCE_FLUX_MAX_PLANES );
	// each plane's first copy among the hits ( a plane two rays hit is one: the world's with the world's, an entity's with its own ),
	// the light's height above it, the copy that sends its light ( the first whose albedo is known ) and the copy that cuts ( the first
	// drawn world surface: its own plane cuts, not a clip brush's half a unit off it: the third review of WP-J30, Neon 8 )
	int first[BOUNCE_FLUX_MAX_PLANES];
	int sender[BOUNCE_FLUX_MAX_PLANES];
	int cutter[BOUNCE_FLUX_MAX_PLANES];
	float height[BOUNCE_FLUX_MAX_PLANES];
	for( int i = 0; i < numPlanes; i++ )
	{
		flux[i].Zero();
		litArea[i] = 0.0f;
		first[i] = i;
		sender[i] = -1;
		cutter[i] = -1;
		height[i] = planes[i].valid ? planes[i].normal * ( lightAt - planes[i].point ) : 0.0f;
		for( int j = 0; j < i && first[i] == i; j++ )
		{
			if( planes[j].valid && first[j] == j && planes[i].valid && planes[i].entity == planes[j].entity && planes[i].normal * planes[j].normal > 0.9999f &&
					idMath::Fabs( planes[j].normal * ( planes[i].point - planes[j].point ) ) < 0.5f )
			{
				first[i] = j;
			}
		}
		if( planes[i].valid )
		{
			const int root = first[i];
			if( planes[i].sends && sender[root] < 0 )
			{
				sender[root] = i;
			}
			if( planes[i].cuts && planes[i].patchLimit <= 0.0f && cutter[root] < 0 )
			{
				cutter[root] = i;
			}
		}
	}
	for( int r = 0; r < numPlanes; r++ )
	{
		const int i = sender[r];
		if( first[r] != r || i < 0 || !( height[i] >= BOUNCE_FLUX_MIN_HEIGHT ) )
		{
			continue;		// not a plane's first copy, no copy that sends, or the light in the sending copy's plane or behind it
		}
		const bounceFluxPlane_t& plane = planes[i];		// the sending copy's plane ( its copies lie within half a unit of it )
		const idVec3& n = plane.normal;
		idVec3 e1 = ( idMath::Fabs( n.x ) < 0.6f ) ? idVec3( 0.0f, n.z, -n.y ) : idVec3( -n.z, 0.0f, n.x );
		e1.Normalize();
		const idVec3 e2 = n.Cross( e1 );
		idVec3 bufferA[BOUNCE_FLUX_MAX_VERTS];
		idVec3 bufferB[BOUNCE_FLUX_MAX_VERTS];
		idVec3* polygon = bufferA;
		idVec3* scratch = bufferB;
		// a wall: a square about the light's foot that holds the box's cut; an entity: its patch about the hit
		const idVec3 centre = ( plane.patchLimit > 0.0f ) ? plane.point : lightAt - n * height[i];
		const float half = ( plane.patchLimit > 0.0f ) ? 0.5f * idMath::Sqrt( plane.patchLimit ) : extent;
		polygon[0] = centre - e1 * half - e2 * half;
		polygon[1] = centre + e1 * half - e2 * half;
		polygon[2] = centre + e1 * half + e2 * half;
		polygon[3] = centre - e1 * half + e2 * half;
		int count = 4;
		for( int b = 0; b < 6 && count >= 3; b++ )
		{
			count = R_BounceClipPolygon( polygon, count, boxNormals[b], boxDists[b], scratch );
			SwapValues( polygon, scratch );
		}
		for( int b = 0; b < 3 && count >= 3 && plane.areaMins.x <= plane.areaMaxs.x; b++ )
		{
			// the area's bounds grown by a unit: the hit's own wall lies on them
			idVec3 axis( 0.0f, 0.0f, 0.0f );
			axis[b] = 1.0f;
			count = R_BounceClipPolygon( polygon, count, axis, 1.0f - plane.areaMins[b], scratch );
			SwapValues( polygon, scratch );
			if( count >= 3 )
			{
				count = R_BounceClipPolygon( polygon, count, -axis, plane.areaMaxs[b] + 1.0f, scratch );
				SwapValues( polygon, scratch );
			}
		}
		for( int j = 0; j < numPlanes && count >= 3; j++ )
		{
			const int k = ( j != r && first[j] == j ) ? cutter[j] : -1;
			if( k < 0 || !( height[k] > 0.0f ) )
			{
				continue;		// its own plane, a later copy, a plane that hides nothing, or one the light is behind
			}
			count = R_BounceClipPolygon( polygon, count, planes[k].normal, -( planes[k].normal * planes[k].point ), scratch );
			SwapValues( polygon, scratch );
		}
		if( count >= 3 )
		{
			R_BouncePolygonFlux( polygon, count, n, height[i], lightAt, lit, context, flux[i], litArea[i] );
		}
	}
}
// BOUNCE_POINT_FLUX end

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
	if( ca->first != cb->first )
	{
		return ca->first ? -1 : 1;
	}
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

// the front end's working lists, kept from cast to cast ( no heap block a frame ) and given back at the renderer's shutdown
// ( R_BounceShutdown ); the front end's alone: the cast is serial
static struct bounceScratch_t
{
	idList<float, TAG_RENDER>			candidateRegs;		// each candidate light's registers, one after another
	idList<float, TAG_RENDER>			materialRegs;
	idList<bounceAlbedo_t, TAG_RENDER>	albedos;
	idList<int, TAG_RENDER>				found;				// the gather's output and working rows, grown to the largest area met
	idList<uint64, TAG_RENDER>			foundMasks;
	idList<bounceSpan_t, TAG_RENDER>	spans;
	idList<int, TAG_RENDER>				reached;
	idList<float, TAG_RENDER>			soa;
} bounceScratch;

// the lattice of an area's grid, its packed probes made once ( the front end's alone: serial ); forgotten whenever a world's grid
// loads or a bake writes it ( R_BounceForgetLattices, from R_LightSetsEnsureWorld ), and again when the grid's list or shape changed
// ( the review of WP-J30, Neon 10: a bake in place keeps the list's place and shape and changes the probes' places and validity )
struct bounceLatticeCache_t
{
	const idRenderWorldLocal*	world;
	const lightGridPoint_t*		source;
	bounceLattice_t				lattice;
	idList<idVec4, TAG_RENDER>	probes;
};

static idList<bounceLatticeCache_t, TAG_RENDER> bounceLattices;

// that world's entries only: another world's grid loading ( a menu's ) no longer throws the game world's away, and a freed world's
// are given back with it ( the second review of WP-J30: Carbon 9, Neon 15 )
void R_BounceForgetLattices( const idRenderWorldLocal* world )
{
	if( world == NULL )
	{
		bounceLattices.Clear();
		return;
	}
	for( int i = 0; i < bounceLattices.Num(); i++ )
	{
		bounceLatticeCache_t& c = bounceLattices[i];
		if( c.world == world )
		{
			c.world = NULL;
			c.source = NULL;
			c.lattice.numProbes = -1;
			c.probes.Clear();
		}
	}
}

static const bounceLattice_t& R_BounceAreaLattice( const idRenderWorldLocal* world, const LightGrid& grid, int area )
{
	idList<bounceLatticeCache_t, TAG_RENDER>& caches = bounceLattices;
	if( caches.Num() <= area )
	{
		const int old = caches.Num();
		caches.SetNum( area + 1 );
		for( int i = old; i < caches.Num(); i++ )
		{
			caches[i].world = NULL;
			caches[i].source = NULL;
			caches[i].lattice.numProbes = -1;
		}
	}
	bounceLatticeCache_t& c = caches[area];
	bounceLattice_t& l = c.lattice;
	if( c.world != world || c.source != grid.lightGridPoints.Ptr() || l.numProbes != grid.lightGridPoints.Num() || l.origin != grid.lightGridOrigin || l.size != grid.lightGridSize ||
			l.bounds[0] != grid.lightGridBounds[0] || l.bounds[1] != grid.lightGridBounds[1] || l.bounds[2] != grid.lightGridBounds[2] )
	{
		c.world = world;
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
	frame->reach = r_bounceReach.GetFloat();		// the back end's too: the cvar may change before it runs ( the review of WP-J30, Neon 16 )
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
	const float reach = frame->reach;
	idList<int, TAG_RENDER>& found = bounceScratch.found;
	idList<uint64, TAG_RENDER>& foundMasks = bounceScratch.foundMasks;
	idList<bounceSpan_t, TAG_RENDER>& spans = bounceScratch.spans;
	idList<int, TAG_RENDER>& reached = bounceScratch.reached;
	idList<float, TAG_RENDER>& soa = bounceScratch.soa;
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
		const bounceLattice_t& lattice = R_BounceAreaLattice( world, world->portalAreas[a].lightGrid, a );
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

The frame's areas, probes and masks copied into the record for listBouncePoints ( which hashes them: no hash a frame, the review
of WP-J30, Neon 17 )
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
		for( int k = 0; k < ba.numProbes; k++ )
		{
			rec.probes.Append( ba.probes[k] );
			rec.masks.Append( ba.masks[k] );
		}
	}
}

/*
==================
R_BounceEntityMaterial

The material a hit entity is drawn with where its box has none: its custom shader, else of its model's surfaces as the renderer
draws them ( a dynamic model's instantiated snapshot, which the def keeps across pose updates: an MD5 model's surfaces are its
meshes, the review of WP-J30, Carbon 5 ) with its skin applied, the drawn one with the most triangles ( the body, not an eye:
Neon 13 ). The front end's, before this frame's R_AddModels: nothing changes the def's models while it reads. NULL: none known
( a dynamic model not drawn since its last change )
==================
*/
static int R_BounceAlbedoEntry( idList<bounceAlbedo_t, TAG_RENDER>& albedos, const idMaterial* material, float time, const float* globalParms );

// one of an entity's drawn materials, its triangles: the largest that has a known albedo wins
static void R_BounceEntityConsider( const idRenderEntityLocal* def, const idMaterial* surfaceShader, int tris, idList<bounceAlbedo_t, TAG_RENDER>& albedos,
									float time, const float* globalParms, const idMaterial*& best, int& bestTris )
{
	if( surfaceShader == NULL )
	{
		return;
	}
	const idMaterial* shader = R_RemapShaderBySkin( surfaceShader, def->parms.customSkin, def->parms.customShader );
	if( shader == NULL || !shader->IsDrawn() || tris <= bestTris )
	{
		return;
	}
	if( albedos[R_BounceAlbedoEntry( albedos, shader, time, globalParms )].known )
	{
		best = shader;
		bestTris = tris;
	}
}

static const idMaterial* R_BounceEntityMaterial( const idRenderWorldLocal* world, int handle, idList<bounceAlbedo_t, TAG_RENDER>& albedos, float time, const float* globalParms )
{
	if( handle < 0 || handle >= world->entityDefs.Num() || world->entityDefs[handle] == NULL )
	{
		return NULL;
	}
	const idRenderEntityLocal* def = world->entityDefs[handle];
	if( def->parms.customShader != NULL )
	{
		return def->parms.customShader;
	}
	const idMaterial* best = NULL;
	int bestTris = -1;
	const idRenderModel* model = def->parms.hModel;
	// an MD5 model's meshes as they are loaded, whose materials its instance takes with the skin applied: always ( not instantiated
	// since its model changed, a monster's first frame or one out of every view and light: the second review of WP-J30, Neon 11, Carbon 5;
	// an instance cached before a skin change lacks the meshes the old skin hid: the third, Neon 9 )
	const idRenderModelMD5* md5 = dynamic_cast<const idRenderModelMD5*>( model );
	if( md5 != NULL )
	{
		for( int i = 0; i < md5->NumMeshes(); i++ )
		{
			R_BounceEntityConsider( def, md5->MeshShader( i ), md5->MeshTris( i ), albedos, time, globalParms, best, bestTris );
		}
		return best;
	}
	// another dynamic model's instance where it has one, else its own surfaces ( a glTF model's: the third review, Neon 9 )
	if( model != NULL && model->IsDynamicModel() != DM_STATIC && def->cachedDynamicModel != NULL )
	{
		model = def->cachedDynamicModel;
	}
	if( model == NULL )
	{
		return NULL;
	}
	for( int i = 0; i < model->NumSurfaces(); i++ )
	{
		const modelSurface_t* surf = model->Surface( i );
		if( surf == NULL )
		{
			continue;
		}
		R_BounceEntityConsider( def, surf->shader, ( surf->geometry != NULL ) ? surf->geometry->numIndexes / 3 : 0, albedos, time, globalParms, best, bestTris );
	}
	return best;
}

static void R_BounceDrop( bounceRecord_t& rec, int lightIndex, int ray, const bounceTraceHit_t& hit, const idMaterial* material, const char* reason )
{
	bounceRecordDrop_t& drop = rec.drops.Alloc();
	drop.lightIndex = lightIndex;
	drop.ray = ray;
	drop.point = hit.point;
	drop.material = material;
	drop.entityHandle = hit.entityHandle;
	drop.reason = reason;
}

// a material's albedo in the cast's list, found once a cast ( it rests on the material, the view's time and its global parms )
static int R_BounceAlbedoEntry( idList<bounceAlbedo_t, TAG_RENDER>& albedos, const idMaterial* material, float time, const float* globalParms )
{
	for( int k = 0; k < albedos.Num(); k++ )
	{
		if( albedos[k].material == material )
		{
			return k;
		}
	}
	bounceAlbedo_t& entry = albedos.Alloc();
	entry.material = material;
	entry.known = R_BounceMaterialAlbedo( material, time, globalParms, bounceScratch.materialRegs, entry.albedo );
	return albedos.Num() - 1;
}

// the light at a world point for R_BouncePointFlux
struct bounceLitContext_t
{
	const idRenderLightLocal*	light;
	const float*				regs;
};

static idVec3 R_BounceLitAt( const void* context, const idVec3& p )
{
	const bounceLitContext_t* c = ( const bounceLitContext_t* )context;
	return R_BounceLightAtPoint( c->light, c->regs, p );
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
	rec.drops.SetNum( 0 );
	rec.rays = 0;
	rec.misses = 0;
	rec.usTraces = 0;
	idList<float, TAG_RENDER>& candidateRegs = bounceScratch.candidateRegs;
	candidateRegs.SetNum( 0 );
	// each material's albedo once a cast: it rests on the material, the view's time and its global parms alone
	idList<bounceAlbedo_t, TAG_RENDER>& albedos = bounceScratch.albedos;
	albedos.SetNum( 0 );

	// ---- the candidates: lights of this view's flood with a kind whose switch is on; each one's registers kept for its rays ----
	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		const idRenderLightLocal* light = vLight->lightDef;
		if( light == NULL || light->lightShader == NULL || light->parms.parallel )
		{
			continue;
		}
		int kind = light->parms.bounceKind & 0xff;
		if( kind == BOUNCE_KIND_NONE && r_bounceTestMapLights.GetBool() && light->parms.pointLight && !light->lightShader->IsFogLight() &&
				!light->lightShader->IsBlendLight() && !light->lightShader->IsAmbientLight() )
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
		const int at = candidateRegs.Num();
		candidateRegs.SetNum( at + Max( ( int )EXP_REG_NUM_PREDEFINED, shader->GetNumRegisters() ) );
		shader->EvaluateRegisters( candidateRegs.Ptr() + at, light->parms.shaderParms, view.shaderParms, time, light->parms.referenceSound );
		const idVec3 colour = R_BounceLightColour( light, candidateRegs.Ptr() + at );
		const float brightest = Max( colour.x, Max( colour.y, colour.z ) );
		if( !( brightest > 0.0f ) || !R_BounceFinite( colour ) )
		{
			candidateRegs.SetNum( at );
			continue;
		}
		bounceCandidate_t& c = rec.candidates.Alloc();
		c.lightIndex = light->index;
		c.kind = kind;
		c.colour = colour;
		c.importance = brightest / Max( ( light->globalLightOrigin - view.vieworg ).Length(), BOUNCE_EYE_NEAR );
		c.rays = -1;
		c.regs = at;
		// the player's flashlight first, always ( the director's choice, 2026-12-04, after the review of WP-J30, Carbon 9: sparks of colour 1 within
		// 64 units of the eye tied or beat it and could take the eight lights' budget ); every other light by the ruled order, brightest and
		// nearest first, for what is left
		c.first = kind == BOUNCE_KIND_FLASHLIGHT && light->parms.allowLightInViewID != 0 && light->parms.allowLightInViewID == view.viewID;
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
		const float* regs = candidateRegs.Ptr() + c.regs;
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
			// a ray at least a unit long and finite, from a finite start ( a NaN or an infinity in a light's radius or place traced
			// nothing: the second review of WP-J30, Neon 3 )
			if( !( ray.length >= 1.0f ) || !( ray.length * 0.0f == 0.0f ) || !R_BounceFinite( ray.start ) || !R_BounceFinite( ray.dir ) )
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

		// each hit: its unit normal on the ray's side, its distance, its material and albedo
		bounceFluxPlane_t planes[9];
		const idMaterial* materials[9];
		float cosines[9];
		float distances[9];
		int areaNums[9];
		int albedoAt[9];
		for( int q = 0; q < numTraced; q++ )
		{
			const bounceRay_t& ray = lightRays[traced[q]];
			const bounceTraceHit_t& hit = hits[q];
			planes[q].valid = false;
			rec.rays++;
			if( !hit.hit )
			{
				rec.misses++;
				continue;
			}
			idVec3 normal = hit.normal;
			// unit here, whatever the trace gave ( the review of WP-J30, Neon 8 ); finite ( the second review, Neon 3 )
			if( !( normal.Normalize() >= 0.5f ) || !R_BounceFinite( normal ) || !R_BounceFinite( hit.point ) )
			{
				R_BounceDrop( rec, c.lightIndex, traced[q], hit, hit.material, "no normal" );
				continue;
			}
			float cosine = -( normal * ray.dir );
			if( cosine < 0.0f )
			{
				normal = -normal;		// a two-sided surface seen from behind
				cosine = -cosine;
			}
			const float d = ( hit.point - ray.start ) * ray.dir;
			if( !( d > 1.0f ) )
			{
				R_BounceDrop( rec, c.lightIndex, traced[q], hit, hit.material, "at the start" );
				continue;
			}
			planes[q].point = hit.point;
			planes[q].normal = normal;
			planes[q].patchLimit = hit.patchLimit;
			planes[q].valid = true;
			// the area on the light's side of the hit: a step back along the ray stays where the light came from ( a step along the
			// normal could cross a door's or a monster's face into the room behind it: the review of WP-J30, Carbon 4 )
			areaNums[q] = world->PointInArea( hit.point - ray.dir * BOUNCE_AREA_STEP );
			if( areaNums[q] >= 0 && areaNums[q] < world->NumAreas() )
			{
				planes[q].areaMins = world->portalAreas[areaNums[q]].globalBounds[0];
				planes[q].areaMaxs = world->portalAreas[areaNums[q]].globalBounds[1];
			}
			else
			{
				planes[q].areaMins.Set( 1.0f, 1.0f, 1.0f );
				planes[q].areaMaxs.Set( -1.0f, -1.0f, -1.0f );
			}
			cosines[q] = cosine;
			distances[q] = d;
			// the hit's material, else, on an entity, the one it is drawn with ( a monster's box answers with the trace model's )
			materials[q] = hit.material;
			albedoAt[q] = R_BounceAlbedoEntry( albedos, materials[q], time, view.shaderParms );
			if( !albedos[albedoAt[q]].known && hit.entityHandle >= 0 )
			{
				const idMaterial* drawn = R_BounceEntityMaterial( world, hit.entityHandle, albedos, time, view.shaderParms );
				if( drawn != NULL )
				{
					materials[q] = drawn;
					albedoAt[q] = R_BounceAlbedoEntry( albedos, materials[q], time, view.shaderParms );
				}
			}
			// the plane's roles ( the second review of WP-J30: Carbon 2, 4, Neon 5 ): it sends only once its albedo is known; it cuts
			// the other planes only as a drawn world surface; two hits are one plane only with the same entity ( -1 the world; an
			// entity with no render handle a key of its own )
			planes[q].entity = ( hit.patchLimit > 0.0f ) ? ( ( hit.entityHandle >= 0 ) ? hit.entityHandle : -2 - q ) : -1;
			planes[q].sends = albedos[albedoAt[q]].known;
			planes[q].cuts = hit.patchLimit <= 0.0f && hit.material != NULL && hit.material->IsDrawn() && hit.material->Coverage() != MC_TRANSLUCENT;		// world glass hides nothing ( the third review, Neon 10 )
		}
		// a point light: every hit's plane first, each with the light that falls on its own part ( no light counted twice )
		idVec3 fluxes[9];
		float litAreas[9];
		if( !projected && numTraced > 0 )
		{
			const idPlane& lq = light->lightProject[2];
			const idPlane sides[6] = { light->lightProject[0], lq - light->lightProject[0], light->lightProject[1], lq - light->lightProject[1],
									   light->lightProject[3], idPlane( 0.0f, 0.0f, 0.0f, 1.0f ) - light->lightProject[3]
									 };
			idVec3 boxNormals[6];
			float boxDists[6];
			bool finite = true;
			for( int b = 0; b < 6; b++ )
			{
				boxNormals[b] = sides[b].Normal();
				boxDists[b] = sides[b][3];
				finite = finite && R_BounceFinite( boxNormals[b] ) && boxDists[b] * 0.0f == 0.0f;
			}
			const float extent = ( light->globalLightOrigin - light->parms.origin ).Length() + light->parms.lightRadius.Length() + 1.0f;
			if( finite && extent * 0.0f == 0.0f )
			{
				bounceLitContext_t context;
				context.light = light;
				context.regs = regs;
				R_BouncePointFlux( light->globalLightOrigin, boxNormals, boxDists, extent, planes, numTraced, R_BounceLitAt, &context, fluxes, litAreas );
			}
			else
			{
				for( int q = 0; q < numTraced; q++ )
				{
					fluxes[q].Zero();		// the light's box not finite: nothing sent ( the second review of WP-J30, Neon 3 )
					litAreas[q] = 0.0f;
				}
			}
		}
		for( int q = 0; q < numTraced; q++ )
		{
			if( !planes[q].valid )
			{
				continue;
			}
			if( !albedos[albedoAt[q]].known )
			{
				R_BounceDrop( rec, c.lightIndex, traced[q], hits[q], materials[q], ( materials[q] == NULL ) ? "no material" : "no diffuse albedo" );
				continue;		// a material without a known diffuse image sends nothing
			}
			const int r = traced[q];
			const bounceRay_t& ray = lightRays[r];
			const bounceTraceHit_t& hit = hits[q];
			const idVec3 albedo = albedos[albedoAt[q]].albedo;
			const float cosine = cosines[q];
			const float d = distances[q];
			bounceRecordPoint_t p;
			p.lit.Zero();
			p.omega = ray.omega;
			p.flux = 0.0f;
			idVec3 power;
			float area;
			if( projected )
			{
				// the patch the ray stands for: omega d^2 / cos, held finite at grazing and to the entity's size; its radiance
				// albedo x lit x 3 x cos ( the bake's fixed light scale, LIGHTGRID_BAKE_LIGHT_SCALE ); P = radiance x area. A hit nearer
				// than the frustum's near plane or past its far one takes no light ( the review of WP-J30, Neon 4 )
				const float depth = ( hit.point - ray.start ) * ray.axis;
				if( !( depth >= ray.depthStart && depth <= ray.depthEnd ) )		// a NaN fails too ( the second review of WP-J30, Neon 3 )
				{
					R_BounceDrop( rec, c.lightIndex, r, hit, materials[q], "outside the frustum's depths" );
					continue;
				}
				const float u = Max( ( depth - ray.depthStart ) * ray.depthScale, 1.0f / 16.0f );		// the falloff image's black edge texel
				p.lit = R_BounceLightAt( light, regs, ray.s, ray.t, u );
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
				// the light on this hit's own part of its plane ( R_BouncePointFlux ): P = albedo x 3 x its sum, A its lit area
				area = litAreas[q];
				for( int k = 0; k < 3; k++ )
				{
					power[k] = albedo[k] * fluxes[q][k] * LIGHTGRID_BAKE_LIGHT_SCALE;
				}
				p.flux = Max( fluxes[q].x, Max( fluxes[q].y, fluxes[q].z ) );
			}
			if( !R_BounceFinite( power ) || !( Max( power.x, Max( power.y, power.z ) ) > 0.0f ) || !( area > 0.0f ) || !( area * 0.0f == 0.0f ) )
			{
				R_BounceDrop( rec, c.lightIndex, r, hit, materials[q], "no light" );
				continue;
			}
			const int areaNum = areaNums[q];
			if( areaNum < 0 || areaNum >= world->NumAreas() || world->portalAreas[areaNum].lightGrid.lightGridPoints.Num() == 0 )
			{
				R_BounceDrop( rec, c.lightIndex, r, hit, materials[q], "no area with a grid" );
				continue;		// outside every area, or an area without a grid
			}
			p.point.origin = hit.point;
			p.point.patchArea = area;
			p.point.normal = planes[q].normal;
			p.point.pad0 = 0.0f;
			p.point.power = sendNothing ? vec3_zero : power;
			p.point.pad1 = 0.0f;
			p.lightIndex = c.lightIndex;
			p.kind = c.kind;
			p.ray = r;
			p.area = areaNum;
			p.probes = 0;
			p.material = materials[q];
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

// the renderer's shutdown ( R_LightSetsShutdown ): the front end's kept lists given back
void R_BounceShutdown()
{
	bounceScratch.candidateRegs.Clear();
	bounceScratch.materialRegs.Clear();
	bounceScratch.albedos.Clear();
	bounceScratch.found.Clear();
	bounceScratch.foundMasks.Clear();
	bounceScratch.spans.Clear();
	bounceScratch.reached.Clear();
	bounceScratch.soa.Clear();
	bounceRecord.candidates.Clear();
	bounceRecord.points.Clear();
	bounceRecord.drops.Clear();
	bounceRecord.areas.Clear();
	bounceRecord.probes.Clear();
	bounceRecord.masks.Clear();
	R_BounceForgetLattices( NULL );
	// the image copies later uploads replaced, given back while the allocator lives ( the game thread is stopped: no cast reads
	// them ); the list's own memory too ( the second review of WP-J30: Neon 8, Carbon 8, Qwen C 3 )
	idImage::FreeRetiredBounceCopies();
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
		common->Printf( "bounce light %i: def %i kind %s%s colour %.6g %.6g %.6g importance %.6g rays %i\n", i, c.lightIndex, bounceKindNames[c.kind], c.first ? " ( first )" : "",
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
	for( int i = 0; i < rec.drops.Num(); i++ )
	{
		const bounceRecordDrop_t& drop = rec.drops[i];
		common->Printf( "bounce drop %i: def %i ray %i at %.3f %.3f %.3f material %s entity %i: %s\n", i, drop.lightIndex, drop.ray, drop.point.x, drop.point.y, drop.point.z,
						drop.material ? drop.material->GetName() : "-", drop.entityHandle, drop.reason );
	}
	// each area's probes as the gather gave them: their count and hash; listBouncePoints probes: every probe and its mask
	for( int i = 0; i < rec.areas.Num(); i++ )
	{
		const bounceRecordArea_t& ra = rec.areas[i];
		uint32 hash = 2166136261u;		// FNV-1a over the area's probes and masks, in order
		for( int k = 0; k < ra.numProbes; k++ )
		{
			const byte* bytes[2] = { ( const byte* )&rec.probes[ra.firstProbe + k], ( const byte* )&rec.masks[ra.firstProbe + k] };
			const int sizes[2] = { ( int )sizeof( int ), ( int )sizeof( uint64 ) };
			for( int part = 0; part < 2; part++ )
			{
				for( int j = 0; j < sizes[part]; j++ )
				{
					hash = ( hash ^ bytes[part][j] ) * 16777619u;
				}
			}
		}
		common->Printf( "bounce area %i: area %i points %i .. %i probes %i hash %08x\n", i, ra.area, ra.firstPoint, ra.firstPoint + ra.numPoints - 1, ra.numProbes, hash );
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
