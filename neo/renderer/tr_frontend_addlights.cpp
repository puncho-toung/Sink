/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2024 Robert Beckebans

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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#if defined(USE_INTRINSICS_SSE)
	#if MOC_MULTITHREADED
		#include "CullingThreadPool.h"
	#else
		#include "../libs/moc/MaskedOcclusionCulling.h"
	#endif
#endif

#include "RenderCommon.h"
#include <vector>

extern idCVar r_useAreasConnectedForShadowCulling;
extern idCVar r_useParallelAddShadows;
extern idCVar r_forceShadowCaps;
extern idCVar r_useShadowPreciseInsideTest;

idCVar r_useAreasConnectedForShadowCulling( "r_useAreasConnectedForShadowCulling", "2", CVAR_RENDERER | CVAR_INTEGER, "cull entities cut off by doors" );
idCVar r_useParallelAddLights( "r_useParallelAddLights", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NOCHEAT, "aadd all lights in parallel with jobs" );

// ---- TRACK J ( WP-J10, Session J-d ): the lamp's size and the shadow's softness ( 01-lights.md B1, as cut by plan row 391 ) ----
idCVar r_lightKeys( "r_lightKeys", "1", CVAR_RENDERER | CVAR_INTEGER, "1 = the lights' lamp_radius, sun_angle and shadow_softness keys apply; 0 = they are ignored ( today's light ). The softness needs r_useLightScissors above 0, which picks the shadow map's size", 0, 1 );
idCVar r_lampRadiusForce( "r_lampRadiusForce", "-1", CVAR_RENDERER | CVAR_FLOAT, "test: 0 or more gives every light this lamp_radius ( 0 to 256 units ), but a parallel, ambient, fog or blend light; -1 = each light's own key" );
idCVar r_sunAngleForce( "r_sunAngleForce", "-1", CVAR_RENDERER | CVAR_FLOAT, "test: 0 or more gives every parallel light ( a sun ) this sun_angle ( 0 to 30 degrees, its angular diameter ); -1 = each sun's own key" );
idCVar r_shadowSoftnessSunBias( "r_shadowSoftnessSunBias", "2", CVAR_RENDERER | CVAR_FLOAT, "a sun whose softness drew its cascades smaller: its receiver depth bias ( 1 - r_shadowMapSunDepthBiasScale ) times this for each halving ( 1 to 8; 1 = no growth ), so a curved receiver does not band with rings" );
idCVar r_shadowSoftnessLocalBias( "r_shadowSoftnessLocalBias", "0.015", CVAR_RENDERER | CVAR_FLOAT, "a point or spot light whose softness drew its map smaller: its receivers are tested at d / ( 1 + k ), k = this times ( 2^halvings - 1 ) ( 0 to 1; 0 = none ), a constant number of map texels at every distance, so a curved receiver does not band itself" );
idCVar r_shadowBaseLocalBias( "r_shadowBaseLocalBias", "2.0", CVAR_RENDERER | CVAR_FLOAT, "WP-RR3: base perspective-proportional shadow depth bias in shadow-map texels for point/spot lights (0 = legacy multiplicative)" );
idCVar r_shadowCascadeBlend( "r_shadowCascadeBlend", "0.10", CVAR_RENDERER | CVAR_FLOAT, "WP-RR3: fractional depth overlap at sun cascade boundaries for smooth cascade blending (0 = hard switch, max 0.5)" );
idCVar r_shadowPcfEarlyOut( "r_shadowPcfEarlyOut", "1", CVAR_RENDERER | CVAR_BOOL, "WP-RR3: use 6-tap {0, N-5..N-1} + SM 6.0 quad-agreement Vogel PCF early-out when sampleCount >= 12 (0 = full PCF)" );
idCVar r_shadowLodTapScale( "r_shadowLodTapScale", "1", CVAR_RENDERER | CVAR_BOOL, "WP-RR3: scale local-light PCF tap count down on coarser picked shadowLOD resolutions (<= 128 -> 4, <= 256 -> 8)" );
idCVar r_shadowReceiverPlaneBias( "r_shadowReceiverPlaneBias", "1.0", CVAR_RENDERER | CVAR_FLOAT, "WP-RR3: analytical dPdx/dPdy receiver-plane slope depth bias scale for Forward+ PCF shadow taps (0 = off, max 4.0)" );
idCVar r_shadowSoftnessForce( "r_shadowSoftnessForce", "-1", CVAR_RENDERER | CVAR_FLOAT, "test: above 0 gives every light this shadow_softness ( 0.4 to 4 ), but an ambient, fog or blend light; 0 = every light's key absent ( the softness from its lamp_radius or sun_angle ); -1 = each light's own key" );
idCVar r_lightKeysLog( "r_lightKeysLog", "0", CVAR_RENDERER | CVAR_BOOL, "test: print every shadowed light's picked and drawn shadow map size, the filter's step and the lamp's radius, once per view ( the lights are then added serially; the shadow cache's atlas plan may still lower a level under pressure, after this )" );

/*
====================
R_LightTakesKeys / R_SunHalfAngle / R_LightLampRadius

The lamp the shaders take ( viewLight_t::lampRadius ): a light's lamp_radius R in units, or on a parallel light ( a sun, since the
owner's "include the suns" of 2026-12-01 ) sin of its angular radius, sun_angle being the diameter in degrees. The shaders form
s = R / d, or take s as it is on a parallel light, for Karis's representative point and the energy's alpha' = alpha + s / 2.
0 under r_lightKeys 0 and on an ambient, fog or blend light, which has no highlight ( interactionAmbient.vs.hlsl normalizes
rpLocalLightOrigin - position with its w, so its w must stay 0 there ).
====================
*/
static bool R_LightTakesKeys( const idRenderLightLocal* light )
{
	const idMaterial* shader = light->lightShader;
	return r_lightKeys.GetInteger() != 0 && shader != NULL && !shader->IsAmbientLight() && !shader->IsFogLight() && !shader->IsBlendLight();
}

static float R_SunHalfAngle( const idRenderLightLocal* light )
{
	const float force = r_sunAngleForce.GetFloat();
	const float diameter = idMath::ClampFloat( 0.0f, 30.0f, ( force >= 0.0f ) ? force : light->parms.sunAngle );
	return DEG2RAD( 0.5f * diameter );
}

static float R_LightLampRadius( const idRenderLightLocal* light )
{
	if( !R_LightTakesKeys( light ) )
	{
		return 0.0f;
	}
	if( light->parms.parallel )
	{
		return idMath::Sin( R_SunHalfAngle( light ) );
	}
	const float force = r_lampRadiusForce.GetFloat();
	return idMath::ClampFloat( 0.0f, 256.0f, ( force >= 0.0f ) ? force : light->parms.lampRadius );
}

/*
====================
R_LightShadowSoftness

The light's shadow softness S, 1 = today's: its shadow_softness key, or from its lamp when the key is absent ( B1-3 ( a ) ): S
makes the filter's world radius about the lamp's where the light falls, a rule of thumb for a caster halfway between lamp and
receiver,

	S = R M / ( jitterScale 2 tanHalf dRef ),  1 to 4,

M the picked map's size, tanHalf its half field ( 1 on a point light's face, an emitter spot's cone ), dRef half the light's
reach, emitter or texture light. A light seen from far away ( picked at 128 texels ) gets no softer; one picked at 256 at most
twice, at 512 at most four times today's edge. A sun of angular radius theta casts a penumbra of about g tan( theta ) behind a
caster g units above its receiver: with g 256 units and cascade 0's extent about 2.5 times its far, the same rule reads

	S = 256 tan( theta ) M / ( jitterScale 2.5 zFar0 ),  1 to 4

( the sun scout's, review/neon_sun.md 2.2: the real sun's 0.53 degrees stays 1, 1.5 degrees about 2, 3 degrees 4 ).
====================
*/
static float R_LightShadowSoftness( const idRenderLightLocal* light, const float lampRadius, const int pickedLod )
{
	if( !R_LightTakesKeys( light ) )
	{
		return 1.0f;
	}
	const float force = r_shadowSoftnessForce.GetFloat();
	const float key = ( force >= 0.0f ) ? force : light->parms.shadowSoftness;
	if( key > 0.0f )
	{
		return idMath::ClampFloat( 0.4f, 4.0f, key );		// below 0.4 the step would pass under one texel; above 4 nothing is softer ( two halvings of
															// the largest local map, 512, reach the smallest, 128; a sun's 1024 stops at 256 ); the parser clamps the key so too
	}
	if( lampRadius <= 0.0f )
	{
		return 1.0f;
	}
	const renderLight_t& parms = light->parms;
	const float jitterScale = Max( r_shadowMapJitterScale.GetFloat(), 0.01f );
	if( parms.parallel )
	{
		const viewDef_t* viewDef = tr.viewDef;
		float zFar0 = viewDef->shadowCascadeFar;
		if( r_shadowMapSplits.GetInteger() > 0 && viewDef->frustumSplitDistances[ 0 ] < idMath::INFINITUM )
		{
			zFar0 = viewDef->frustumSplitDistances[ 0 ];
		}
		const float extent0 = 2.5f * Max( zFar0, 1.0f );
		return idMath::ClampFloat( 1.0f, 4.0f, 256.0f * idMath::Tan( R_SunHalfAngle( light ) ) * float( shadowMapResolutions[ pickedLod ] ) / ( jitterScale * extent0 ) );
	}
	float tanHalf = 1.0f;
	float dRef;
	if( parms.pointLight )
	{
		dRef = 0.5f * Max( parms.lightRadius.x, Max( parms.lightRadius.y, parms.lightRadius.z ) );
	}
	else
	{
		const float target = parms.target.Length();
		tanHalf = ( target > 0.0f ) ? Max( parms.right.Length(), parms.up.Length() ) / target : 1.0f;
		dRef = 0.5f * target;
	}
	if( R_LightUsesEmitterPath( parms.emitter ) )
	{
		// half its reach, as a texture light's ( an emitter's start + size is where its curve ends; review F-7 )
		dRef = 0.5f * EM_Range( parms.lightRadius );
		if( parms.emitter.shape == EM_SPOT )
		{
			// an emitter spot's map is its cone's frustum ( RenderWorld_defs.cpp, tanHalfH and tanHalfV ); target, right and up
			// are zero on an emitter
			tanHalf = Max( parms.emitter.tanHalfH, parms.emitter.tanHalfV );
		}
	}
	// at least 1: a lamp never casts a sharper shadow than a point light, and a small lamp joins today's edge without a step
	// at a radius of 0 ( review B-1; only the key itself sharpens, down to 0.4 )
	const float denom = jitterScale * 2.0f * Max( tanHalf, 0.01f ) * Max( dRef, 1.0f );
	return idMath::ClampFloat( 1.0f, 4.0f, lampRadius * float( shadowMapResolutions[ pickedLod ] ) / denom );
}

/*
====================
R_LightSoftnessLevel

Splits S into the level the light's map is drawn at and the filter's step ( B1 ): S above 1 halves the picked size b times,
b = ceil( log2 S ) but never below the smallest local size, and the step is min( S / 2^b, 1 ) of today's; S of 1 or less
keeps the level and shortens the step to max( S, 0.4 ). The step never passes today's r_shadowMapJitterScale texels, so
the 16 taps never spread wider than today and the shadow cache's margin holds. The level returned is the first of the
halved size after the picked one ( levels 2 and 3 are both 256 ). A light already at the smallest size gets no softer; a
sun's smallest is 256 ( its cascades at 128 would lose whole buildings and break the cache's kept window, the sun scout's 2.2 ).
====================
*/
static int R_LightSoftnessLevel( const float softness, const int pickedLod, const int smallest, float& stepScale )
{
	if( softness <= 1.0f )
	{
		stepScale = Max( softness, 0.4f );
		return pickedLod;
	}
	const int picked = shadowMapResolutions[ pickedLod ];
	const int want = idMath::Ftoi( ceilf( log2f( softness ) - 1e-4f ) );
	int b = 0;
	while( b < want && ( picked >> ( b + 1 ) ) >= smallest )
	{
		b++;
	}
	stepScale = Min( softness / float( 1 << b ), 1.0f );
	if( b == 0 )
	{
		return pickedLod;
	}
	const int size = picked >> b;
	int lod = pickedLod + 1;
	while( lod < MAX_SHADOWMAP_RESOLUTIONS - 1 && shadowMapResolutions[ lod ] != size )
	{
		lod++;
	}
	return lod;
}
// ---- END TRACK J ----

/*
============================
R_ShadowBounds

Even though the extruded shadows are drawn projected to infinity, their effects are limited
to a fraction of the light's volume.  An extruded box would require 12 faces to specify and
be a lot of trouble, but an axial bounding box is quick and easy to determine.

If the light is completely contained in the view, there is no value in trying to cull the
shadows, as they will all pass.

Pure function.
============================
*/
void R_ShadowBounds( const idBounds& modelBounds, const idBounds& lightBounds, const idVec3& lightOrigin, idBounds& shadowBounds )
{
	for( int i = 0; i < 3; i++ )
	{
		shadowBounds[0][i] = __fsels( modelBounds[0][i] - lightOrigin[i], modelBounds[0][i], lightBounds[0][i] );
		shadowBounds[1][i] = __fsels( lightOrigin[i] - modelBounds[1][i], modelBounds[1][i], lightBounds[1][i] );
	}
}

/*
============================
idRenderEntityLocal::IsDirectlyVisible()
============================
*/
bool idRenderEntityLocal::IsDirectlyVisible() const
{
	if( viewCount != tr.viewCount )
	{
		return false;
	}
	if( viewEntity->scissorRect.IsEmpty() )
	{
		// a viewEntity was created for shadow generation, but the
		// model global reference bounds isn't directly visible
		return false;
	}
	return true;
}

/*
===================
R_TranslateViewLight

Re-expresses the positional fields just copied from the light def relative to the view's
render origin: one translation by -origin, computed in double and rounded to float once, so
the large map coordinates cancel before anything is stored. The light def stays absolute,
because the def-level culls and the interaction caches read it for every view.

Returns at once on a zero origin, so with r_cameraRelative 0 the copies stay bit-identical
( and a -0 never becomes +0 ).

idRenderMatrix is row-major ( m[row][col], translation in column 3 ) and idPlane's raw
constant is [3] ( = -Dist() ). For an absolute point x = x' + origin:
	globalLightOrigin			x' = x - origin
	lightProject[i]				n.x + d = n.x' + ( d + n.origin )
	baseLightProject			B T(+origin): column 3 gains B[r][0..2] . origin, all four rows
	inverseBaseLightProject		T(-origin) Inv: rows 0..2 lose origin[r] times row 3, all four columns
A spot light's row 3 is not ( 0, 0, 0, 1 ), so neither matrix reduces to its translation.
idRenderMatrix::Multiply is float and would bring the cancellation back.
===================
*/
static void R_TranslateViewLight( viewLight_t* vLight, const idVec3d& origin )
{
	if( origin.IsZero() )
	{
		return;
	}

	const double o[3] = { origin.x, origin.y, origin.z };

	vLight->globalLightOrigin = ( idVec3d( vLight->globalLightOrigin ) - origin ).ToVec3();

	for( int i = 0; i < 4; i++ )
	{
		idPlane& plane = vLight->lightProject[i];
		plane[3] = float( double( plane[3] ) + ( double( plane[0] ) * o[0] + double( plane[1] ) * o[1] + double( plane[2] ) * o[2] ) );
	}

	idRenderMatrix& project = vLight->baseLightProject;
	for( int r = 0; r < 4; r++ )
	{
		project[r][3] = float( double( project[r][3] ) + ( double( project[r][0] ) * o[0] + double( project[r][1] ) * o[1] + double( project[r][2] ) * o[2] ) );
	}

	//puncho start - an emitter spot's shadow projection is read in place of baseLightProject by
	// SetupShadowMapMatrices, so it moves the same way; no other light has one
	if( vLight->emitter != NULL && vLight->emitter->shape == EM_SPOT )
	{
		idRenderMatrix& shadowProject = vLight->emitter->shadowProject;
		for( int r = 0; r < 4; r++ )
		{
			shadowProject[r][3] = float( double( shadowProject[r][3] ) + ( double( shadowProject[r][0] ) * o[0] + double( shadowProject[r][1] ) * o[1] + double( shadowProject[r][2] ) * o[2] ) );
		}
	}
	//puncho end

	idRenderMatrix& inverseProject = vLight->inverseBaseLightProject;
	for( int r = 0; r < 3; r++ )
	{
		for( int c = 0; c < 4; c++ )
		{
			inverseProject[r][c] = float( double( inverseProject[r][c] ) - o[r] * double( inverseProject[3][c] ) );
		}
	}
}

// ---- TRACK J ( WP-J26, Carbon's review 1 ) ----
/*
===================
R_SnapColorEmitterStages

An emitter at emit_texture 1 is the sum of its stages that pass their condition: the interaction pass draws each through one
curve, and the light lists, the froxel fog's record, the ray bake and the light sets' weight add them up. The snap of
R_AddSingleLight and R_BakeViewLight stops at the first stage that lights, so a later stage could still be negative or under
0.001: the interaction pass skips one whose three channels are all at most 0 and draws a negative channel of the others, while a
sum adds every one. Snapping every passing stage after 'firstLit' the same way gives each reader the colours the interaction pass
draws. Other lights keep today's snap.
===================
*/
static void R_SnapColorEmitterStages( const idRenderLightLocal* light, const idMaterial* lightShader, float* regs, int firstLit )
{
	if( !R_LightUsesEmitterPath( light->parms.emitter ) || light->parms.emitter.textureMode != EMT_COLOR )
	{
		return;
	}
	for( int s = firstLit + 1; s < lightShader->GetNumStages(); s++ )
	{
		const shaderStage_t* stage = lightShader->GetStage( s );
		if( !regs[ stage->conditionRegister ] )
		{
			continue;
		}
		const int* registers = stage->color.registers;
		for( int c = 0; c < 3; c++ )
		{
			if( regs[ registers[c] ] < 0.001f )
			{
				regs[ registers[c] ] = 0.0f;
			}
		}
	}
}
// ---- END TRACK J ----

/*
===================
R_AddSingleLight

May be run in parallel.

Sets vLight->removeFromList to true if the light should be removed from the list.
Builds a chain of entities that need to be added for shadows only off vLight->shadowOnlyViewEntities.
Allocates and fills in vLight->entityInteractionState.

Calc the light shader values, removing any light from the viewLight list
if it is determined to not have any visible effect due to being flashed off or turned off.

Add any precomputed shadow volumes.
===================
*/
static bool R_SpotLightMocArgs( const idRenderMatrix& unjitteredMVP, const idRenderMatrix& inverseBaseLightProject,
								   float absOriginDistance, const idScreenRect& scissor, int viewWidth, int viewHeight, float zNear, float ndcRect[4], float& wmin )
{
	idRenderMatrix cubeToClip;
	idRenderMatrix::Multiply( unjitteredMVP, inverseBaseLightProject, cubeToClip );
	const float* weightRow = inverseBaseLightProject[3];

	wmin = idMath::INFINITUM;
	float nearWeight = 0.0f;					// 1 / n: the weight of the near face
	float farWeight = idMath::INFINITUM;		// 1 / ( n + f ): the far face
	for( int i = 0; i < 8; i++ )
	{
		const idVec4 corner( float( i & 1 ), float( ( i >> 1 ) & 1 ), float( ( i >> 2 ) & 1 ), 1.0f );
		const float weight = weightRow[0] * corner.x + weightRow[1] * corner.y + weightRow[2] * corner.z + weightRow[3];
		if( weight <= 0.0f )
		{
			return false;		// no spot, point or parallel light has this: a degenerate volume, not tested
		}
		nearWeight = Max( nearWeight, weight );
		farWeight = Min( farWeight, weight );
		idVec4 clip;
		cubeToClip.TransformPoint( corner, clip );
		wmin = Min( wmin, clip.w / weight );
	}

	// float error: a far corner comes out of terms of size |position| / n that cancel. The suite measures at most
	// 19 * 2^-24 * ( |position| + w ) * ( n + f ) / n with the engine's Inverse; test 32 of those nearer.
	// Corner 0, ( 0, 0, 0 ), lies on the near face, next to the light's origin. Use Max(rel, abs) so camera-relative
	// translation doesn't understate single-precision cancellation error inside Inverse(baseLightProject).
	const float relPosition = idVec3( inverseBaseLightProject[0][3], inverseBaseLightProject[1][3], inverseBaseLightProject[2][3] ).Length() /
							  inverseBaseLightProject[3][3];
	const float position = Max( relPosition, absOriginDistance );
	wmin -= 32.0f * 5.9604645e-8f * ( position + wmin ) * ( nearWeight / farWeight );
	if( wmin <= zNear )
	{
		return false;
	}

	// pixel x covers [ x, x + 1 ): the inclusive rect [ x1, x2 ] is [ x1, x2 + 1 ), widened to [ x1 - 1, x2 + 2 )
	ndcRect[0] = Max( -1.0f, -1.0f + 2.0f * float( scissor.x1 - 1 ) / float( viewWidth ) );
	ndcRect[1] = Max( -1.0f, -1.0f + 2.0f * float( scissor.y1 - 1 ) / float( viewHeight ) );
	ndcRect[2] = Min( 1.0f, -1.0f + 2.0f * float( scissor.x2 + 2 ) / float( viewWidth ) );
	ndcRect[3] = Min( 1.0f, -1.0f + 2.0f * float( scissor.y2 + 2 ) / float( viewHeight ) );
	return true;
}

// WP-AD2: Thread-safe per-light INTERACTION_YES side-table chunk append (R_FrameAlloc uses atomic bump + cache-line clear)
static ID_INLINE void R_AppendLightContact( lightContactList_t& list, const int entityIndex )
{
	lightContactChunk_t* tail = list.tail;
	if( tail == NULL || tail->count == LIGHT_CONTACT_CHUNK_CAP )
	{
		lightContactChunk_t* chunk = ( lightContactChunk_t* )R_FrameAlloc( sizeof( lightContactChunk_t ), FRAME_ALLOC_INTERACTION_STATE );
		chunk->next = NULL;
		chunk->count = 0;
		if( tail != NULL )
		{
			tail->next = chunk;
		}
		else
		{
			list.head = chunk;
		}
		list.tail = chunk;
		tail = chunk;
	}
	tail->entities[ tail->count++ ] = entityIndex;
	list.total++;
}

#if !defined( ID_RETAIL )
static idSysInterlockedInteger s_ad2LightCacheableMismatches;
#endif

template< bool FeCensus >
static void R_AddSingleLight_Impl( viewLight_t* vLight )
{
	uint64 localProbes = 0;
	uint64 localTableHits = 0;
	uint64 localDynamicChecks = 0;
	uint64 localBoundsHits = 0;

	vLight->lightRefsWalked = 0;
	// until proven otherwise
	vLight->removeFromList = true;
	vLight->shadowOnlyViewEntities = NULL;

	// globals we really should pass in...
	const viewDef_t* viewDef = tr.viewDef;

	const idRenderLightLocal* light = vLight->lightDef;
	const idMaterial* lightShader = light->lightShader;

	// ---- TRACK J ( WP-J10 ): today's step and no lamp until the keys say otherwise; the step changes only where the
	// shadow level is picked below ----
	vLight->lampRadius = R_LightLampRadius( light );
	vLight->SetShadowStepScale( 1.0f );
	vLight->shadowSoftHalvings = 0;
	// ---- END TRACK J ----
	if( lightShader == NULL )
	{
		common->Error( "R_AddSingleLight: NULL lightShader" );
		return;
	}

	//puncho start
	PROFILE_STATIC_DESC( descEmitter, "R_AddSingleLight_Emitter", Optick::Category::Rendering );
	PROFILE_STATIC_DESC( descLight, "R_AddSingleLight_Light", Optick::Category::Rendering );
	SCOPED_PROFILE_EVENT_DESC( R_LightUsesEmitterPath( light->parms.emitter ) ? descEmitter : descLight );
	PROFILE_EVENT_TAG( "lightShader", lightShader->GetName() );
	PROFILE_EVENT_TAG( "lightIndex", light->index );
	//puncho end

	// see if we are suppressing the light in this view
	if( !r_skipSuppress.GetBool() )
	{
		if( light->parms.suppressLightInViewID && light->parms.suppressLightInViewID == viewDef->renderView.viewID )
		{
			return;
		}
		if( light->parms.allowLightInViewID && light->parms.allowLightInViewID != viewDef->renderView.viewID )
		{
			return;
		}
	}

	// evaluate the light shader registers
	float* lightRegs = ( float* )R_FrameAlloc( lightShader->GetNumRegisters() * sizeof( float ), FRAME_ALLOC_SHADER_REGISTER );
	lightShader->EvaluateRegisters( lightRegs, light->parms.shaderParms, viewDef->renderView.shaderParms,
									tr.viewDef->renderView.time[0] * 0.001f, light->parms.referenceSound );

	// if this is a purely additive light and no stage in the light shader evaluates
	// to a positive light value, we can completely skip the light
	if( !lightShader->IsFogLight() && !lightShader->IsBlendLight() )
	{
		int lightStageNum;
		for( lightStageNum = 0; lightStageNum < lightShader->GetNumStages(); lightStageNum++ )
		{
			const shaderStage_t*	lightStage = lightShader->GetStage( lightStageNum );

			// ignore stages that fail the condition
			if( !lightRegs[ lightStage->conditionRegister ] )
			{
				continue;
			}

			const int* registers = lightStage->color.registers;

			// snap tiny values to zero
			if( lightRegs[ registers[0] ] < 0.001f )
			{
				lightRegs[ registers[0] ] = 0.0f;
			}
			if( lightRegs[ registers[1] ] < 0.001f )
			{
				lightRegs[ registers[1] ] = 0.0f;
			}
			if( lightRegs[ registers[2] ] < 0.001f )
			{
				lightRegs[ registers[2] ] = 0.0f;
			}

			if( lightRegs[ registers[0] ] > 0.0f ||
					lightRegs[ registers[1] ] > 0.0f ||
					lightRegs[ registers[2] ] > 0.0f )
			{
				break;
			}
		}

		if( lightStageNum == lightShader->GetNumStages() )
		{
			// we went through all the stages and didn't find one that adds anything
			// remove the light from the viewLights list, and change its frame marker
			// so interaction generation doesn't think the light is visible and
			// create a shadow for it
			return;
		}
		R_SnapColorEmitterStages( light, lightShader, lightRegs, lightStageNum );		// TRACK J ( WP-J26, Carbon's review 1 )
	}


	//--------------------------------------------
	// copy data used by backend
	//--------------------------------------------
	vLight->globalLightOrigin = light->globalLightOrigin;
	vLight->lightProject[0] = light->lightProject[0];
	vLight->lightProject[1] = light->lightProject[1];
	vLight->lightProject[2] = light->lightProject[2];
	vLight->lightProject[3] = light->lightProject[3];

	// copy the matrix for deforming the 'zeroOneCubeModel' to exactly cover the light volume in world space
	vLight->inverseBaseLightProject = light->inverseBaseLightProject;

	// RB begin
	vLight->baseLightProject = light->baseLightProject;
	vLight->pointLight = light->parms.pointLight;
	vLight->parallel = light->parms.parallel;
	vLight->isPrimarySun = light->isPrimarySun;	// X0 ( D73 ): the world picked its sun; the view light copies the flag
	vLight->recordNumber = -1;					// X0: no record until F1 numbers the lights (the allocation is cleared, so the other X0 fields are already zero)
	vLight->lightCenter = light->parms.lightCenter;
	vLight->shadowAllocatedSides = 0x3F;		// S2: all cube faces enabled until ShadowAtlasPass culls empty/outside ones (keep shadowActiveSides 0)
	// RB end

	//puncho start - an emitter's part of the view light, for an emitter only: every other light keeps the
	// NULL of R_SetLightDefViewLight's cleared allocation and pays nothing more. Taken before the
	// translation below, which moves a spot's shadow projection with baseLightProject.
	// R_FrameAlloc is safe in this parallel job, as for the shader registers above: it claims its block
	// with one interlocked add on frameMemoryAllocated and clears only that block, so two jobs never
	// share a byte; the block lives until the frame's backend is done, as the view light does
	if( R_LightUsesEmitterPath( light->parms.emitter ) )
	{
		const emitterData_t& em = light->parms.emitter;
		viewEmitter_t* vEmitter = ( viewEmitter_t* )R_FrameAlloc( sizeof( *vEmitter ), FRAME_ALLOC_VIEW_LIGHT );

		// G0 section 5 and 8, packed once per view: they depend on the light and two debug cvars, not
		// on the surface or the stage. The range and radii are at least 1, as the derive takes them
		const float range = Max( EM_Range( light->parms.lightRadius ), 1.0f );

		// the curve is authored in world units; EMFalloffCurve takes it as fractions of the range
		const float start = idMath::ClampFloat( 0.0f, range - 1.0f, em.start );
		const float inner = start / range;
		const float k = ( range - start ) / Max( em.size, 1.0f );

		// a spot's two slots carry its beam; an omni or a sun has none, so they carry the box's
		// proportions, which turn the shader's position into world units for the pattern. A spot's
		// radii are equal ( R, R, R ), so its pattern needs no proportions
		const idVec3& radius = light->parms.lightRadius;
		const float radiusX = ( em.shape == EM_SPOT ) ? range : Max( radius.x, 1.0f );
		float cotH;
		float cotV;
		if( em.shape == EM_SPOT )
		{
			cotH = 1.0f / Max( em.tanHalfH, 1e-4f );
			cotV = 1.0f / Max( em.tanHalfV, 1e-4f );
		}
		else
		{
			cotH = Max( radius.y, 1.0f ) / radiusX;
			cotV = Max( radius.z, 1.0f ) / radiusX;
		}

		// the pattern is in world units: emit_pattern_scale 1 is what a light of radius 256 showed (optical keeps angular units)
		const float patternScale = ( em.pattern == EMP_OPTICAL ) ? em.patternScale : ( em.patternScale * radiusX * ( 1.0f / 256.0f ) );

		// 8 and above selects the emitter path; 16 more allows the early-out
		const int showEmitters = idMath::ClampInt( 0, 4, r_showEmitters.GetInteger() );
		const float emMode = ( float )( 8 + showEmitters + ( r_emitterEarlyOut.GetBool() ? 16 : 0 ) );
		const int packedShape = ( em.shape == EM_SPOT && R_IsEmissiveProxyLight( light ) ) ? EM_SPOT_PANEL : em.shape;
		const float emIds = ( float )( packedShape + 8 * em.falloff + 64 * em.pattern );

		vEmitter->parms[0].Set( emMode, emIds, cotH, cotV );
		vEmitter->parms[1].Set( k, inner, em.squareness, em.penumbra );
		vEmitter->parms[2].Set( em.patternStrength, patternScale, em.patternPhase, em.energyClamp ? 1.0f : 0.0f );
		vEmitter->shape = em.shape;
		vEmitter->falloff = em.falloff;
		vEmitter->pattern = em.pattern;

		// the derive stores it for a spot only; an omni's or a sun's stays zero, and no reader asks
		if( em.shape == EM_SPOT )
		{
			vEmitter->shadowProject = light->emitterShadowProject;
		}

		vLight->emitter = vEmitter;
	}
	//puncho end

	// from here on vLight-> is relative to the view's render origin and light-> stays absolute;
	// the culls below pair light-> only with absolute data ( the worldCull matrices, vieworg )
	R_TranslateViewLight( vLight, viewDef->renderOrigin );

	// the fog plane is the light far clip plane, taken from the relative projection
	idPlane fogPlane(	vLight->baseLightProject[2][0] - vLight->baseLightProject[3][0],
						vLight->baseLightProject[2][1] - vLight->baseLightProject[3][1],
						vLight->baseLightProject[2][2] - vLight->baseLightProject[3][2],
						vLight->baseLightProject[2][3] - vLight->baseLightProject[3][3] );
	const float planeScale = idMath::InvSqrt( fogPlane.Normal().LengthSqr() );
	vLight->fogPlane[0] = fogPlane[0] * planeScale;
	vLight->fogPlane[1] = fogPlane[1] * planeScale;
	vLight->fogPlane[2] = fogPlane[2] * planeScale;
	vLight->fogPlane[3] = fogPlane[3] * planeScale;

	vLight->falloffImage = light->falloffImage;
	vLight->lightShader = light->lightShader;
	vLight->shaderRegisters = lightRegs;

	const bool lightCastsShadows = light->LightCastsShadows();

	// track S ( S2c ): a light that draws its static shadow maps this frame keeps every cacheable caster of
	// its volume in its chain, whatever the camera sees; R_AddSingleModel reads the flag
	vLight->shadowFullGather = lightCastsShadows && R_ShadowCacheFullGather( viewDef, light );

	if( r_useLightScissors.GetInteger() != 0 )
	{
		// Calculate the matrix that projects the zero-to-one cube to exactly cover the
		// light frustum in clip space.
		idRenderMatrix invProjectMVPMatrix;
		//puncho - F-FRONTEND-ND: unjittered, as every visibility decision; Expand() below keeps the rect a pixel
		// wider than the jittered draw needs
		idRenderMatrix::Multiply( viewDef->worldCullUnjitteredMVP, light->inverseBaseLightProject, invProjectMVPMatrix );

		// Calculate the projected bounds, either not clipped at all, near clipped, or fully clipped.
		idBounds projected;
		if( r_useLightScissors.GetInteger() == 1 )
		{
			idRenderMatrix::ProjectedBounds( projected, invProjectMVPMatrix, bounds_zeroOneCube );
		}
		else if( r_useLightScissors.GetInteger() == 2 )
		{
			idRenderMatrix::ProjectedNearClippedBounds( projected, invProjectMVPMatrix, bounds_zeroOneCube );
		}
		else
		{
			idRenderMatrix::ProjectedFullyClippedBounds( projected, invProjectMVPMatrix, bounds_zeroOneCube );
		}

		if( projected[0][2] >= projected[1][2] )
		{
			// the light was culled to the view frustum
			return;
		}

		float screenWidth = ( float )viewDef->viewport.x2 - ( float )viewDef->viewport.x1;
		float screenHeight = ( float )viewDef->viewport.y2 - ( float )viewDef->viewport.y1;

		idScreenRect lightScissorRect;
		lightScissorRect.x1 = idMath::Ftoi( projected[0][0] * screenWidth );
		lightScissorRect.x2 = idMath::Ftoi( projected[1][0] * screenWidth );
		lightScissorRect.y1 = idMath::Ftoi( projected[0][1] * screenHeight );
		lightScissorRect.y2 = idMath::Ftoi( projected[1][1] * screenHeight );
		lightScissorRect.Expand();

		vLight->scissorRect.Intersect( lightScissorRect );
		vLight->scissorRect.zmin = projected[0][2];
		vLight->scissorRect.zmax = projected[1][2];

		if( r_emitterTightSpotBounds.GetBool() && r_showEmitters.GetInteger() == 0 && vLight->emitter != NULL && vLight->emitter->shape == EM_SPOT )
		{
			idBounds tightLocalBounds;
			if( R_ComputeTightEmitterSpotLocalBounds( light, tightLocalBounds ) )
			{
				idRenderMatrix lightToWorld;
				idRenderMatrix::CreateFromOriginAxis( ( idVec3d( light->parms.origin ) - viewDef->renderOrigin ).ToVec3(), light->parms.axis, lightToWorld );
				idRenderMatrix tightMVP;
				idRenderMatrix::Multiply( viewDef->worldSpace.unjitteredMVP, lightToWorld, tightMVP );

				idBounds tightProjected;
				if( r_useLightScissors.GetInteger() == 1 )
				{
					idRenderMatrix::ProjectedBounds( tightProjected, tightMVP, tightLocalBounds );
				}
				else if( r_useLightScissors.GetInteger() == 2 )
				{
					idRenderMatrix::ProjectedNearClippedBounds( tightProjected, tightMVP, tightLocalBounds );
				}
				else
				{
					idRenderMatrix::ProjectedFullyClippedBounds( tightProjected, tightMVP, tightLocalBounds );
				}

				if( tightProjected[0][2] >= tightProjected[1][2] )
				{
					vLight->scissorRect.Clear();
					return;
				}

				idScreenRect tightScissorRect;
				tightScissorRect.x1 = idMath::Ftoi( tightProjected[0][0] * screenWidth );
				tightScissorRect.x2 = idMath::Ftoi( tightProjected[1][0] * screenWidth );
				tightScissorRect.y1 = idMath::Ftoi( tightProjected[0][1] * screenHeight );
				tightScissorRect.y2 = idMath::Ftoi( tightProjected[1][1] * screenHeight );
				tightScissorRect.Expand();

				vLight->scissorRect.Intersect( tightScissorRect );
				vLight->scissorRect.zmin = Max( vLight->scissorRect.zmin, tightProjected[0][2] );
				vLight->scissorRect.zmax = Min( vLight->scissorRect.zmax, tightProjected[1][2] );
				if( vLight->scissorRect.IsEmpty() || vLight->scissorRect.zmin >= vLight->scissorRect.zmax )
				{
					vLight->scissorRect.Clear();
					return;
				}
			}
		}

		const bool viewInsideLight = !idRenderMatrix::CullPointToMVP( light->baseLightProject, viewDef->renderView.vieworg, true ) ||
			( ( r_mocFixes.GetInteger() & 4 ) && ( vLight->pointLight || vLight->parallel ) &&
			R_MocNearBounds( light->globalLightBounds, vec3_origin, mat3_identity, viewDef ) );

		// RB: test surface visibility by drawing the triangles of the bounds
#if defined(USE_INTRINSICS_SSE)

		if( r_useMaskedOcclusionCulling.GetBool() && !viewInsideLight && !viewDef->isMirror && !viewDef->isSubview )
		{
			vLight->mocIndexes += 36;
			vLight->mocVerts += 8;

			//puncho start - emitter occlusion (RV-C-EI-01): below, an emitter spot always takes R_SpotLightMocArgs,
			// whatever r_mocFixes says ( G0 section 7, "Occlusion test" ): its culling inverse is projective, so
			// a corner's clip w is its depth times its weight ( 1/8 near, 1 / ( R + 8 ) far ), and only the
			// divide there turns it into a depth. Texture lights take the path they always took.
			// EC-03 ( G0 section 7, "The corner work runs once" ): the branch's condition is computed once, here,
			// and a light that takes R_SpotLightMocArgs skips the corner block, whose triVerts and wmin only the
			// other two branches read. The counters count what they counted
			const bool isPointOrParallel = ( vLight->pointLight || vLight->parallel );
			const bool spotMocArgs = !isPointOrParallel &&
									 ( ( r_mocFixes.GetInteger() & 1 ) || ( vLight->emitter != NULL && vLight->emitter->shape == EM_SPOT ) );
			vLight->mocTests += 1;

			if( isPointOrParallel )
			{
				idRenderMatrix invProjectMVPMatrix;
				if( r_mocFixes.GetInteger() & 4 )
				{
					idRenderMatrix::Multiply( viewDef->worldSpace.unjitteredMVP, vLight->inverseBaseLightProject, invProjectMVPMatrix );
				}
				else
				{
					idRenderMatrix scaledInverseBaseLightProject = vLight->inverseBaseLightProject;
					for( int r = 0; r < 3; r++ )
					{
						scaledInverseBaseLightProject[r][0] *= 0.99f;
						scaledInverseBaseLightProject[r][1] *= 0.99f;
						scaledInverseBaseLightProject[r][2] *= 0.99f;
					}
					idRenderMatrix::Multiply( viewDef->worldSpace.unjitteredMVP, scaledInverseBaseLightProject, invProjectMVPMatrix );
				}

				const idRenderMatrix& m = vLight->inverseBaseLightProject;
				const idVec3 r0( m[0][0], m[0][1], m[0][2] );
				const idVec3 r1( m[1][0], m[1][1], m[1][2] );
				const idVec3 r2( m[2][0], m[2][1], m[2][2] );
				const float det = r0 * r1.Cross( r2 );

				unsigned int mocWidth = 0, mocHeight = 0;
				tr.maskedOcclusionCulling->GetResolution( mocWidth, mocHeight );
				const float zNear = r_znear.GetFloat() * ( viewDef->renderView.cramZNear ? 0.25f : 1.0f );

				if( !R_MocTestBox( invProjectMVPMatrix, tr.maskedZeroOneCubeVerts, bounds_zeroOneCube,
						vLight->scissorRect, viewDef->viewport.GetWidth(), viewDef->viewport.GetHeight(),
						zNear, det, mocWidth, mocHeight ) )
				{
					vLight->mocCulled += 1;
					return;
				}
			}
			else if( spotMocArgs )	//puncho - emitter occlusion (RV-C-EI-01, EC-03): was r_mocFixes & 1 alone
			{
				float rect[4], depth;
				const float zNear = r_znear.GetFloat() * ( viewDef->renderView.cramZNear ? 0.25f : 1.0f );
				const float absW = light->inverseBaseLightProject[3][3];
				const float absOriginDist = ( idMath::Fabs( absW ) > 1e-10f ) ?
					( idVec3( light->inverseBaseLightProject[0][3], light->inverseBaseLightProject[1][3], light->inverseBaseLightProject[2][3] ).Length() / idMath::Fabs( absW ) ) : 0.0f;
				if( R_SpotLightMocArgs( viewDef->worldSpace.unjitteredMVP, vLight->inverseBaseLightProject, absOriginDist,
					vLight->scissorRect, viewDef->viewport.GetWidth(), viewDef->viewport.GetHeight(), zNear, rect, depth ) )
				{
					vLight->mocSpotTests++;
					const MaskedOcclusionCulling::CullingResult result = tr.maskedOcclusionCulling->TestRect( rect[0], rect[1], rect[2], rect[3], depth );
					if( result != MaskedOcclusionCulling::VISIBLE )
					{
						vLight->mocSpotCulls++;
						vLight->mocCulled++;
						return;
					}
				}
			}
			else
			{
				// legacy scissor test alternative (r_mocFixes 0 non-emitter spotlights)
				idRenderMatrix invProjectMVPMatrix;
				if( r_mocFixes.GetInteger() & 4 )
				{
					idRenderMatrix::Multiply( viewDef->worldSpace.unjitteredMVP, vLight->inverseBaseLightProject, invProjectMVPMatrix );
				}
				else
				{
					idRenderMatrix scaledInverseBaseLightProject = vLight->inverseBaseLightProject;
					for( int r = 0; r < 3; r++ )
					{
						scaledInverseBaseLightProject[r][0] *= 0.99f;
						scaledInverseBaseLightProject[r][1] *= 0.99f;
						scaledInverseBaseLightProject[r][2] *= 0.99f;
					}
					idRenderMatrix::Multiply( viewDef->worldSpace.unjitteredMVP, scaledInverseBaseLightProject, invProjectMVPMatrix );
				}

				float wmin = idMath::INFINITUM;
				idVec4* verts = tr.maskedZeroOneCubeVerts;
				for( int i = 0; i < 8; i++ )
				{
					idVec4 clip;
					invProjectMVPMatrix.TransformPoint( verts[i], clip );
					wmin = Min( wmin, clip.w );
				}

				// source scissor rectangle has GL convention and starts in the lower left corner
				// convert to NDC values
				float x1 = -1.0f + ( float( vLight->scissorRect.x1 ) / screenWidth ) * 2.0f;
				float x2 = -1.0f + ( float( vLight->scissorRect.x2 ) / screenWidth ) * 2.0f;
				float y1 = -1.0f + ( float( vLight->scissorRect.y1 ) / screenHeight ) * 2.0f;
				float y2 = -1.0f + ( float( vLight->scissorRect.y2 ) / screenHeight ) * 2.0f;

#if ID_REVERSED_Z
				// the nearest depth of the light volume is zmax, and it already is the reversed
				// depth ( about zNear / distance ) that the forward branch builds from 1 - zmin
				float zmin = vLight->scissorRect.zmax;
#else
				float zmin = vLight->scissorRect.zmin;
				//zmin = 2.0f * zmin -1.0f;
				zmin = 1.0 - zmin; // reverse depth
#endif
				if( zmin > 0.0f )
				{
					float wmin2 = ( 1.0 / zmin );
					wmin2 *= wmin;
					wmin2 = Max( wmin2, 0.0f );

					MaskedOcclusionCulling::CullingResult result = tr.maskedOcclusionCulling->TestRect( x1, y1, x2, y2, wmin2 );
					if( result != MaskedOcclusionCulling::VISIBLE )
					{
						vLight->mocCulled += 1;
						return;
					}
				}
			}
		}
#endif
		// RB end

		// RB: calculate shadow LOD similar to Q3A .md3 LOD code

		// -1 means no shadows
		vLight->shadowLOD = -1;
		vLight->shadowFadeOut = 0;

		if( lightCastsShadows && ( tr.viewDef->renderView.rdflags & RDF_NOSHADOWS ) == 0 )
		{
			float           flod, lodscale;
			float           projectedRadius;
			int             lod;
			int             numLods;

			vLight->shadowLOD = 0;

			numLods = MAX_SHADOWMAP_RESOLUTIONS;

			// compute projected bounding sphere
			// and use that as a criteria for selecting LOD
			idVec3 center = projected.GetCenter();
			projectedRadius = projected.GetRadius( center );
			if( projectedRadius > 1.0f )
			{
				projectedRadius = 1.0f;
			}

			if( projectedRadius != 0 )
			{
				lodscale = r_shadowMapLodScale.GetFloat();

				if( lodscale > 20 )
				{
					lodscale = 20;
				}

				flod = 1.0f - projectedRadius * lodscale;
			}
			else
			{
				// object intersects near view plane, e.g. view weapon
				flod = 0;
			}

			// +1 allow to be so distant so we turn off shadow mapping
			flod *= ( numLods + 1 );

			if( flod < 0 )
			{
				flod = 0;
			}

			lod = idMath::Ftoi( flod );
			lod += r_shadowMapLodBias.GetInteger();

			if( lod < 0 )
			{
				lod = 0;
			}

			if( lod >= numLods )
			{
				// don't draw any shadow
				lod = -1;
			}

			if( lod == ( numLods - 1 ) )
			{
				// blend shadows smoothly in
				vLight->shadowFadeOut = idMath::Frac( flod );
			}

			// 2048^2 ultra quality is only for cascaded shadow mapping with sun lights
			if( lod == 0 && !light->parms.parallel )
			{
				lod = 1;
			}

			// ---- TRACK J ( WP-J10 ): the softness pushes the map to a smaller level after the pick, its cut-off test
			// and its fade, which follow the picked level, so no light loses its shadow sooner; a sun ( level 0, its
			// cascades ) down to 256 texels, every other light to 128
			if( lod >= 0 )
			{
				// WP-EMISSIVE-LIGHTS (F1 P1-3): cap Tier-1 emissive proxy shadow resolution to 256^2 (LOD >= 2)
				// before picked/softness so halvings == 0 and PCF edge stays crisp independent of r_dynamicShadowMaxSize.
				if( R_IsEmissiveProxyLight( light ) )
				{
					lod = Max( lod, 2 );
				}
				const int picked = lod;
				const float softness = R_LightShadowSoftness( light, vLight->lampRadius, picked );
				const int smallest = light->parms.parallel ? 256 : shadowMapResolutions[ MAX_SHADOWMAP_RESOLUTIONS - 1 ];
				float stepScale = 1.0f;
				lod = R_LightSoftnessLevel( softness, picked, smallest, stepScale );
				vLight->SetShadowStepScale( stepScale );
				if( ( light->parms.dynamicShadowFlags & RL_DYNSHADOW_LOD256 ) != 0 )
				{
					const int maxSize = r_dynamicShadowMaxSize.GetInteger();
					if( maxSize > 0 )
					{
						while( lod < MAX_SHADOWMAP_RESOLUTIONS - 1 && shadowMapResolutions[ lod ] > maxSize )
						{
							lod++;
						}
					}
				}
				int halvings = 0;
				while( ( shadowMapResolutions[ picked ] >> halvings ) > shadowMapResolutions[ lod ] )
				{
					halvings++;
				}
				vLight->shadowSoftHalvings = ( byte )halvings;
				// the test log ( R_AddLights then adds the lights serially: common->Printf is not for the frontend's jobs )
				if( r_lightKeysLog.GetBool() )
				{
					common->Printf( "lightKeys: light %d at %s softness %.3f picked %d ( %d ) drawn %d ( %d ) step %.4f ( %.3f texels ) lamp %.4f parallel %d\n",
									light->index, light->parms.origin.ToString( 0 ), softness, picked, shadowMapResolutions[ picked ], lod,
									shadowMapResolutions[ lod ], vLight->ShadowStepScale(), vLight->ShadowStepScale() * r_shadowMapJitterScale.GetFloat(),
									vLight->lampRadius, light->parms.parallel ? 1 : 0 );
				}
			}
			// ---- END TRACK J ----

			vLight->shadowLOD = lod;
		}
		// RB end
	}

	// ---- TRACK J ( WP-J10 ): the shading lanes ( the record's color.w, rpLocalLightOrigin.w, drawLamp ) take the lamp only for a
	// light with a highlight: a nospecular or diffuse-only bounce light keeps its radius for the softness above and draws no widened D ( review N-3 ) ----
	if( light->parms.noSpecular || light->parms.noSpecularDiffuseOnly )
	{
		vLight->lampRadius = 0.0f;
	}
	// ---- END TRACK J ----

	// this one stays on the list
	vLight->removeFromList = false;

	//--------------------------------------------
	// create interactions with all entities the light may touch, and add viewEntities
	// that may cast shadows, even if they aren't directly visible.  Any real work
	// will be deferred until we walk through the viewEntities
	//--------------------------------------------
	const int renderViewID = viewDef->renderView.viewID;

	const idRenderWorldLocal* world = light->world;
	const int numEntityDefs = world->entityDefs.Num();
	const bool useAreaPack = r_areaEntityPack.GetBool() && world->cullHot != NULL;
	int contactSlot = -1;
	if( useAreaPack && viewDef->lightContactLists != NULL && viewDef->lightContactDefToSlot != NULL &&
		light->index >= 0 && light->index < viewDef->lightContactDefToSlotCap )
	{
		contactSlot = viewDef->lightContactDefToSlot[ light->index ];
	}
	lightContactList_t localContacts = { NULL, NULL, 0, 0 };
	const renderEntityCullHot_t* cullHot = world->cullHot;
	const int curViewCount = tr.viewCount;
	const bool distCullEnabled = r_distanceCull.GetBool();
	const bool skipSuppress = r_skipSuppress.GetBool();
	const int singleEntity = r_singleEntity.GetInteger();
	const int lightId = light->parms.lightId;
#if !defined( ID_RETAIL )
	const bool verify = r_areaEntityVerify.GetBool();
#else
	const bool verify = false;
#endif

	// WP-RR6 (F-09): when using the area entity pack without r_areaEntityVerify, skip per-light
	// R_ClearedFrameAlloc(numEntityDefs) zeroing and deduplicate via a thread-local generation stamp.
	const bool useStampDedup = ( contactSlot >= 0 && !verify );
	uint32* entityStamps = NULL;
	uint32 entityStampGen = 0u;
	if( useStampDedup )
	{
		vLight->entityInteractionState = NULL;
		thread_local std::vector<uint32> s_lightEntityStamps;
		thread_local uint32 s_lightEntityGen = 0u;
		if( ( int )s_lightEntityStamps.size() < numEntityDefs )
		{
			s_lightEntityStamps.resize( ( size_t )numEntityDefs, 0u );
		}
		if( ++s_lightEntityGen == 0u )
		{
			if( !s_lightEntityStamps.empty() )
			{
				memset( s_lightEntityStamps.data(), 0, s_lightEntityStamps.size() * sizeof( uint32 ) );
			}
			s_lightEntityGen = 1u;
		}
		entityStamps = s_lightEntityStamps.data();
		entityStampGen = s_lightEntityGen;
	}
	else
	{
		// this bool array will be set true whenever the entity will visibly interact with the light
		vLight->entityInteractionState = ( byte* )R_ClearedFrameAlloc( numEntityDefs * sizeof( vLight->entityInteractionState[0] ), FRAME_ALLOC_INTERACTION_STATE );
	}

	for( areaReference_t* lref = light->references; lref != NULL; lref = lref->ownerNext )
	{
		portalArea_t* area = lref->area;

		// some lights have their center of projection outside the world, but otherwise
		// we want to ignore areas that are not connected to the light center due to a closed door
		if( light->areaNum != -1 && r_useAreasConnectedForShadowCulling.GetInteger() == 2 )
		{
			if( !light->world->AreasAreConnected( light->areaNum, area->areaNum, PS_BLOCK_VIEW ) )
			{
				// can't possibly be seen or shadowed
				continue;
			}
		}

		const lightGatherArea_t* grid = viewDef->lightGatherAreas != NULL ? &viewDef->lightGatherAreas[area->areaNum] : NULL;
		//puncho start - light gather (P2 review): a light over most of a gridded area ( a huge or parallel light ) costs
		// more through the count, fill and sort below than through the plain walk, which visits the same refs in the
		// same order, so it takes the plain walk
		if( grid != NULL && grid->refs != NULL )
		{
			const idBounds& lightBounds = light->globalLightBounds;
			const float gridWidth = grid->width * grid->cellSize;
			const float gridHeight = grid->height * grid->cellSize;
			const float coverX = Min( lightBounds[1].x, grid->origin.x + gridWidth ) - Max( lightBounds[0].x, grid->origin.x );
			const float coverY = Min( lightBounds[1].y, grid->origin.y + gridHeight ) - Max( lightBounds[0].y, grid->origin.y );
			if( coverX > 0.0f && coverY > 0.0f && coverX * coverY * 2.0f > gridWidth * gridHeight )
			{
				grid = NULL;
			}
		}
		//puncho end
		int* selected = NULL;
		int selectedCount = 0;
		if( grid != NULL && grid->refs != NULL )
		{
			const idBounds query = light->globalLightBounds.Expand( grid->cellSize * 0.5f );
			const int x1 = idMath::ClampInt( 0, grid->width - 1, idMath::Ftoi( idMath::Floor( ( query[0].x - grid->origin.x ) / grid->cellSize ) ) );
			const int x2 = idMath::ClampInt( 0, grid->width - 1, idMath::Ftoi( idMath::Floor( ( query[1].x - grid->origin.x ) / grid->cellSize ) ) );
			const int y1 = idMath::ClampInt( 0, grid->height - 1, idMath::Ftoi( idMath::Floor( ( query[0].y - grid->origin.y ) / grid->cellSize ) ) );
			const int y2 = idMath::ClampInt( 0, grid->height - 1, idMath::Ftoi( idMath::Floor( ( query[1].y - grid->origin.y ) / grid->cellSize ) ) );
			int candidateCount = 0;
			for( int i = grid->oversize; i != -1; i = grid->refs[i].next )
			{
				candidateCount++;
			}
			for( int y = y1; y <= y2; y++ )
			{
				for( int x = x1; x <= x2; x++ )
				{
					for( int i = grid->heads[y * grid->width + x]; i != -1; i = grid->refs[i].next )
					{
						candidateCount++;
					}
				}
			}
			// The grid must save frame memory as well as interaction tests for sparse lights.
			selected = ( int* )R_FrameAlloc( Max( 1, candidateCount ) * sizeof( int ), FRAME_ALLOC_INTERACTION_STATE );
			for( int i = grid->oversize; i != -1; i = grid->refs[i].next )
			{
				selected[selectedCount++] = i;
			}
			for( int y = y1; y <= y2; y++ )
			{
				for( int x = x1; x <= x2; x++ )
				{
					for( int i = grid->heads[y * grid->width + x]; i != -1; i = grid->refs[i].next )
					{
						selected[selectedCount++] = i;
					}
				}
			}
			// Preserve the original area-list order, including shadow-only list insertion order.
			idSort_QuickDefault<int>().Sort( selected, selectedCount );
			if( r_lightGatherCompare.GetBool() )
			{
				int cursor = 0;
				for( int i = 0; i < grid->numRefs; i++ )
				{
					if( cursor < selectedCount && selected[cursor] == i )
					{
						cursor++;
						continue;
					}
					const idRenderEntityLocal* entity = grid->refs[i].entity;
					//puncho - light gather (P2 review): mirror the walk's table and bounds tests below. It takes a table
					// entry without a bounds test, so a dropped ref with a live or EMPTY entry ( bar a static model's
					// skipped EMPTY ) is a mismatch even when its bounds miss the light: it lights nothing, but it changes
					// entityInteractionState and the shadow-only list
					const idInteraction* entry = light->world->GetInteraction( light->index, entity->index );
					const idRenderModel* entryModel = entity->parms.hModel;
					const bool boundsTested = entry == NULL || ( entry == INTERACTION_EMPTY && entryModel != NULL && !entryModel->IsDynamicModel() );
					if( !boundsTested || !R_CullModelBoundsToLight( light, entity->localReferenceBounds, entity->modelRenderMatrix ) )
					{
						vLight->gatherMismatch++;
					}
				}
			}
		}

		if( useAreaPack )
		{
			const portalAreaEntityPack_t& pack = area->entityPack;
			const uint32* packEntries = pack.entries;
			const int packNum = pack.num;
			int packSlot = 0;
			int selectedIndex = 0;
			while( selected != NULL ? selectedIndex < selectedCount : packSlot < packNum )
			{
				int eIdx;
				idRenderEntityLocal* edef = NULL;
				if( selected != NULL )
				{
					edef = grid->refs[ selected[ selectedIndex++ ] ].entity;
					eIdx = edef->index;
				}
				else
				{
					const uint32 entry = packEntries[ packSlot++ ];
					if( ( entry & AREA_ENTITY_TOMBSTONE ) != 0 )
					{
						continue;
					}
					eIdx = ( int )entry;
				}

				vLight->lightRefsWalked++;
				if constexpr( FeCensus )
				{
					localProbes++;
				}

				if( useStampDedup )
				{
					if( entityStamps[ eIdx ] == entityStampGen )
					{
						continue;
					}
					entityStamps[ eIdx ] = entityStampGen;
				}
				else
				{
					if( vLight->entityInteractionState[ eIdx ] != viewLight_t::INTERACTION_UNCHECKED )
					{
						continue;
					}
					// until proven otherwise
					vLight->entityInteractionState[ eIdx ] = viewLight_t::INTERACTION_NO;
				}

				const idInteraction* inter = world->GetInteraction( light->index, eIdx );
				if constexpr( FeCensus )
				{
					if( inter != NULL )
					{
						localTableHits++;
					}
				}

				const renderEntityCullHot_t& hot = cullHot[ eIdx ];
				const uint32 hFlags = hot.flags;

				// Static INTERACTION_EMPTY skip with zero virtual calls
				if( inter == INTERACTION_EMPTY && ( hFlags & REHF_HAS_HMODEL ) != 0 && ( hFlags & REHF_DYNAMIC_MODEL ) == 0 )
				{
					if( ( hFlags & REHF_HAS_LODS ) == 0 )
					{
						continue;
					}
					if( edef == NULL )
					{
						edef = world->entityDefs[ eIdx ];
					}
					if( R_CullModelBoundsToLight( light, edef->localReferenceBounds, edef->modelRenderMatrix ) )
					{
						continue;
					}
				}

				const bool directlyVisible = HotIsDirectlyVisible( hot, curViewCount );

				// non-shadow casting entities don't need to be added if they aren't directly visible
				if( ( ( hFlags & REHF_NO_SHADOW ) != 0 || ( ( hFlags & REHF_HAS_HMODEL ) != 0 && ( hFlags & REHF_HAS_SHADOW_SURFS ) == 0 ) ) && !directlyVisible )
				{
					continue;
				}

				// if the model doesn't accept lighting or cast shadows, it doesn't need to be added
				if( ( hFlags & REHF_HAS_HMODEL ) != 0 && ( hFlags & ( REHF_HAS_INTERACTING_SURFS | REHF_HAS_SHADOW_SURFS ) ) == 0 )
				{
					continue;
				}

				// no interaction present, so either the light or entity has moved
				if( inter == NULL )
				{
					if( ( hFlags & REHF_NO_DYN_INTERACTIONS ) != 0 )
					{
						continue;
					}

					if constexpr( FeCensus )
					{
						localDynamicChecks++;
					}

					if( edef == NULL )
					{
						edef = world->entityDefs[ eIdx ];
					}
					if( R_CullModelBoundsToLight( light, edef->localReferenceBounds, edef->modelRenderMatrix ) )
					{
						continue;
					}

					if constexpr( FeCensus )
					{
						localBoundsHits++;
					}
				}

				// we now know that the entity and light do overlap
				if( directlyVisible )
				{
					if( !useStampDedup )
					{
						vLight->entityInteractionState[ eIdx ] = viewLight_t::INTERACTION_YES;
					}
					if( contactSlot >= 0 )
					{
						R_AppendLightContact( localContacts, eIdx );
					}
					continue;
				}

				if( ( hFlags & REHF_CULL_SHADOW ) != 0 && distCullEnabled &&
					( hFlags & ( REHF_WEAPON_DEPTH_HACK | REHF_MODEL_DEPTH_HACK | REHF_STATIC_WORLD_MODEL ) ) == 0 )
				{
					int cullReason = 0;
					R_VisibilityFade( hot.globalBounds, hot.maxVisDist, hot.minVisPixels, viewDef, cullReason );
					if( cullReason != 0 )
					{
						vLight->cullShadowSkips++;
						continue;
					}
				}

				if( !lightCastsShadows )
				{
					continue;
				}

				if( !skipSuppress )
				{
					const int suppressShadowViewID = ( hot.suppressShadowInViewID != VIEWID_COLD_FALLBACK )
						? ( int )hot.suppressShadowInViewID
						: ( ( edef != NULL ? edef : ( edef = world->entityDefs[ eIdx ] ) )->parms.suppressShadowInViewID );
					if( suppressShadowViewID && suppressShadowViewID == renderViewID )
					{
						continue;
					}
					if( ( hFlags & REHF_SHADOW_LIGHT_SUPPRESS ) != 0 )
					{
						if( edef == NULL )
						{
							edef = world->entityDefs[ eIdx ];
						}
						if( edef->parms.suppressShadowInLightID && edef->parms.suppressShadowInLightID == lightId )
						{
							continue;
						}
					}
				}

				idBounds shadowBounds;
				R_ShadowBounds( hot.globalBounds, light->globalLightBounds, light->globalLightOrigin, shadowBounds );

				const bool hotCacheable = vLight->shadowFullGather && HotShadowCacheEntityCacheable( hot, distCullEnabled );
#if !defined( ID_RETAIL )
				if( unlikely( verify && vLight->shadowFullGather ) )
				{
					if( edef == NULL )
					{
						edef = world->entityDefs[ eIdx ];
					}
					if( hotCacheable != R_ShadowCacheEntityCacheable( edef ) )
					{
						s_ad2LightCacheableMismatches.Increment();
					}
				}
#endif
				if( !hotCacheable && idRenderMatrix::CullBoundsToMVP( viewDef->worldCullUnjitteredMVP, shadowBounds ) )
				{
					continue;
				}

				if( singleEntity >= 0 && singleEntity != eIdx )
				{
					continue;
				}

				// we do need it for shadows
				if( !useStampDedup )
				{
					vLight->entityInteractionState[ eIdx ] = viewLight_t::INTERACTION_YES;
				}
				if( contactSlot >= 0 )
				{
					R_AppendLightContact( localContacts, eIdx );
				}

				if( edef == NULL )
				{
					edef = world->entityDefs[ eIdx ];
				}
				shadowOnlyEntity_t* shadEnt = ( shadowOnlyEntity_t* )R_FrameAlloc( sizeof( shadowOnlyEntity_t ), FRAME_ALLOC_SHADOW_ONLY_ENTITY );
				shadEnt->next = vLight->shadowOnlyViewEntities;
				shadEnt->edef = edef;
				vLight->shadowOnlyViewEntities = shadEnt;
			}
		}
		else
		{
			areaReference_t* eref = area->entityRefs.areaNext;
			int selectedIndex = 0;
			while( selected != NULL ? selectedIndex < selectedCount : eref != &area->entityRefs )
			{
				idRenderEntityLocal* edef;
				if( selected != NULL )
				{
					edef = grid->refs[selected[selectedIndex++]].entity;
				}
				else
				{
					edef = eref->entity;
					eref = eref->areaNext;
				}
				vLight->lightRefsWalked++;
				if constexpr( FeCensus )
				{
					localProbes++;
				}

				if( vLight->entityInteractionState[ edef->index ] != viewLight_t::INTERACTION_UNCHECKED )
				{
					continue;
				}
				// until proven otherwise
				vLight->entityInteractionState[ edef->index ] = viewLight_t::INTERACTION_NO;

				// The table is updated at interaction::AllocAndLink() and interaction::UnlinkAndFree()

				// TODO(Stephen): interactionTableRow is null if renderDef is used in a gui.sub
				const idInteraction* inter = light->world->GetInteraction( light->index, edef->index );
				if constexpr( FeCensus )
				{
					if( inter != NULL )
					{
						localTableHits++;
					}
				}

				const renderEntity_t& eParms = edef->parms;
				const idRenderModel* eModel = eParms.hModel;

				// a large fraction of static entity / light pairs will still have no interactions even though
				// they are both present in the same area(s)
				//puncho - model LOD (P2 review): the cheap table test first, the virtual calls after it. A static model
				// with LOD siblings may render a sibling whose triangles the empty base interaction never tested, so it
				// keeps the skip only when its bounds miss the light; dropping the skip for it made every light sharing
				// an area with a LOD prop contact it and crowd the lights that reach it out of MAX_CONTACTED_LIGHTS
				if( inter == INTERACTION_EMPTY && eModel != NULL && !eModel->IsDynamicModel() &&
						( eModel->NumLods() == 0 || R_CullModelBoundsToLight( light, edef->localReferenceBounds, edef->modelRenderMatrix ) ) )
				{
					// the interaction was statically checked, and it didn't generate any surfaces,
					// so there is no need to force the entity onto the view list if it isn't
					// already there
					continue;
				}

				// non-shadow casting entities don't need to be added if they aren't
				// directly visible
				if( ( eParms.noShadow || ( eModel && !eModel->ModelHasShadowCastingSurfaces() ) ) && !edef->IsDirectlyVisible() )
				{
					continue;
				}

				// if the model doesn't accept lighting or cast shadows, it doesn't need to be added
				if( eModel && !eModel->ModelHasInteractingSurfaces() && !eModel->ModelHasShadowCastingSurfaces() )
				{
					continue;
				}

				// no interaction present, so either the light or entity has moved
				// assert( lightHasMoved || edef->entityHasMoved );
				if( inter == NULL )
				{
					// some big outdoor meshes are flagged to not create any dynamic interactions
					// when the level designer knows that nearby moving lights shouldn't actually hit them
					if( eParms.noDynamicInteractions )
					{
						continue;
					}

					if constexpr( FeCensus )
					{
						localDynamicChecks++;
					}

					// do a check of the entity reference bounds against the light frustum to see if they can't
					// possibly interact, despite sharing one or more world areas
					if( R_CullModelBoundsToLight( light, edef->localReferenceBounds, edef->modelRenderMatrix ) )
					{
						continue;
					}

					if constexpr( FeCensus )
					{
						localBoundsHits++;
					}
				}

				// we now know that the entity and light do overlap

				if( edef->IsDirectlyVisible() )
				{
					// entity is directly visible, so the interaction is definitely needed
					vLight->entityInteractionState[ edef->index ] = viewLight_t::INTERACTION_YES;
					continue;
				}

				int cullReason;
				if( eParms.cullShadow && R_CullEntityDistance( edef, viewDef, cullReason ) )
				{
					vLight->cullShadowSkips++;
					continue;
				}

				// the entity is not directly visible, but if we can tell that it may cast
				// shadows onto visible surfaces, we must make a viewEntity for it
				if( !lightCastsShadows )
				{
					// surfaces are never shadowed in this light
					continue;
				}
				// if we are suppressing its shadow in this view (player shadows, etc), skip
				if( !r_skipSuppress.GetBool() )
				{
					if( eParms.suppressShadowInViewID && eParms.suppressShadowInViewID == renderViewID )
					{
						continue;
					}
					if( eParms.suppressShadowInLightID && eParms.suppressShadowInLightID == light->parms.lightId )
					{
						continue;
					}
				}

				// should we use the shadow bounds from pre-calculated interactions?
				idBounds shadowBounds;
				R_ShadowBounds( edef->globalReferenceBounds, light->globalLightBounds, light->globalLightOrigin, shadowBounds );

				// track S ( S2c ): a cacheable caster of a light that draws its static maps is kept even when its
				// shadow misses the view: the static map must hold it when the camera turns
				if( !( vLight->shadowFullGather && R_ShadowCacheEntityCacheable( edef ) ) && idRenderMatrix::CullBoundsToMVP( viewDef->worldCullUnjitteredMVP, shadowBounds ) )	//puncho - F-FRONTEND-ND
				{
					continue;
				}

				// debug tool to allow viewing of only one entity at a time
				if( r_singleEntity.GetInteger() >= 0 && r_singleEntity.GetInteger() != edef->index )
				{
					continue;
				}

				// we do need it for shadows
				vLight->entityInteractionState[ edef->index ] = viewLight_t::INTERACTION_YES;

				// we will need to create a viewEntity_t for it in the serial code section
				shadowOnlyEntity_t* shadEnt = ( shadowOnlyEntity_t* )R_FrameAlloc( sizeof( shadowOnlyEntity_t ), FRAME_ALLOC_SHADOW_ONLY_ENTITY );
				shadEnt->next = vLight->shadowOnlyViewEntities;
				shadEnt->edef = edef;
				vLight->shadowOnlyViewEntities = shadEnt;
			}
		}
	}

	if( contactSlot >= 0 )
	{
		localContacts.populated = 1;
		viewDef->lightContactLists[ contactSlot ] = localContacts;
	}

	if constexpr( FeCensus )
	{
		if( localProbes > 0 )
		{
			R_FrontendCensusAddLightJob( localProbes, localTableHits, localDynamicChecks, localBoundsHits );
		}
	}
}

static void R_AddSingleLight( viewLight_t* vLight )
{
	if( unlikely( r_frontendCensus.GetBool() ) )
	{
		R_AddSingleLight_Impl< true >( vLight );
	}
	else
	{
		R_AddSingleLight_Impl< false >( vLight );
	}
}

REGISTER_PARALLEL_JOB( R_AddSingleLight, "R_AddSingleLight" );

/*
=================
R_AddLights
=================
*/
void R_AddLights()
{
	SCOPED_PROFILE_EVENT( "R_AddLights" );

	const bool census = r_frontendCensus.GetBool();
	const uint64 startTicks = unlikely( census ) ? ( uint64 )Sys_GetClockTicks() : 0ull;

	tr.viewDef->lightGatherAreas = NULL;
	tr.viewDef->lightContactLists = NULL;
	tr.viewDef->lightContactDefToSlot = NULL;
	tr.viewDef->lightContactDefToSlotCap = 0;
	tr.viewDef->numLightContactLists = 0;
	tr.viewDef->hasPreContactedLights = false;

	idRenderWorldLocal* world = static_cast<idRenderWorldLocal*>( tr.viewDef->renderWorld );
	const bool useAreaPack = r_areaEntityPack.GetBool() && world != NULL && world->cullHot != NULL;

	if( r_lightGatherGrid.GetInteger() > 0 && world != NULL )
	{
		lightGatherArea_t* grids = ( lightGatherArea_t* )R_ClearedFrameAlloc( world->numPortalAreas * sizeof( lightGatherArea_t ), FRAME_ALLOC_INTERACTION_STATE );
		tr.viewDef->lightGatherAreas = grids;
		// Mark only areas touched by this view's lights; no persistent grid invalidation state.
		for( viewLight_t* light = tr.viewDef->viewLights; light != NULL; light = light->next )
		{
			for( areaReference_t* ref = light->lightDef->references; ref != NULL; ref = ref->ownerNext )
			{
				grids[ref->area->areaNum].numRefs = -1;
			}
		}
		const renderEntityCullHot_t* cullHot = world->cullHot;
		for( int areaNum = 0; areaNum < world->numPortalAreas; areaNum++ )
		{
			lightGatherArea_t& grid = grids[areaNum];
			if( grid.numRefs != -1 )
			{
				continue;
			}
			grid.numRefs = 0;
			portalArea_t& area = world->portalAreas[areaNum];
			idBounds bounds = area.globalBounds;
			if( useAreaPack )
			{
				const portalAreaEntityPack_t& pack = area.entityPack;
				const uint32* entries = pack.entries;
				const int packNum = pack.num;
				for( int s = 0; s < packNum; s++ )
				{
					const uint32 entry = entries[ s ];
					if( ( entry & AREA_ENTITY_TOMBSTONE ) != 0 )
					{
						continue;
					}
					grid.numRefs++;
					bounds.AddBounds( cullHot[ entry ].globalBounds );
				}
			}
			else
			{
				for( areaReference_t* ref = area.entityRefs.areaNext; ref != &area.entityRefs; ref = ref->areaNext )
				{
					grid.numRefs++;
					bounds.AddBounds( ref->entity->globalReferenceBounds );
				}
			}
			if( grid.numRefs < r_lightGatherGrid.GetInteger() )
			{
				continue;
			}
			const idVec3 extent = bounds[1] - bounds[0];
			grid.origin = bounds[0];
			grid.cellSize = Max( Max( 1.0f, r_lightGatherCell.GetFloat() ), Max( extent.x, extent.y ) / 128.0f );
			grid.width = idMath::ClampInt( 1, 128, idMath::Ftoi( idMath::Ceil( extent.x / grid.cellSize ) ) );
			grid.height = idMath::ClampInt( 1, 128, idMath::Ftoi( idMath::Ceil( extent.y / grid.cellSize ) ) );
			grid.heads = ( int* )R_FrameAlloc( grid.width * grid.height * sizeof( int ), FRAME_ALLOC_INTERACTION_STATE );
			grid.refs = ( lightGatherRef_t* )R_FrameAlloc( grid.numRefs * sizeof( lightGatherRef_t ), FRAME_ALLOC_INTERACTION_STATE );
			for( int i = 0; i < grid.width * grid.height; i++ )
			{
				grid.heads[i] = -1;
			}
			grid.oversize = -1;
			int ordinal = 0;
			if( useAreaPack )
			{
				const portalAreaEntityPack_t& pack = area.entityPack;
				const uint32* entries = pack.entries;
				const int packNum = pack.num;
				for( int s = 0; s < packNum; s++ )
				{
					const uint32 entry = entries[ s ];
					if( ( entry & AREA_ENTITY_TOMBSTONE ) != 0 )
					{
						continue;
					}
					const idBounds& entityBounds = cullHot[ entry ].globalBounds;
					const idVec3 center = entityBounds.GetCenter();
					int* head = &grid.oversize;
					if( entityBounds[1].x - entityBounds[0].x <= grid.cellSize && entityBounds[1].y - entityBounds[0].y <= grid.cellSize )
					{
						const int x = idMath::ClampInt( 0, grid.width - 1, idMath::Ftoi( ( center.x - grid.origin.x ) / grid.cellSize ) );
						const int y = idMath::ClampInt( 0, grid.height - 1, idMath::Ftoi( ( center.y - grid.origin.y ) / grid.cellSize ) );
						head = &grid.heads[y * grid.width + x];
					}
					grid.refs[ordinal].entity = world->entityDefs[ entry ];
					grid.refs[ordinal].next = *head;
					*head = ordinal;
					ordinal++;
				}
			}
			else
			{
				for( areaReference_t* ref = area.entityRefs.areaNext; ref != &area.entityRefs; ref = ref->areaNext, ordinal++ )
				{
					const idBounds& entityBounds = ref->entity->globalReferenceBounds;
					const idVec3 center = entityBounds.GetCenter();
					int* head = &grid.oversize;
					if( entityBounds[1].x - entityBounds[0].x <= grid.cellSize && entityBounds[1].y - entityBounds[0].y <= grid.cellSize )
					{
						const int x = idMath::ClampInt( 0, grid.width - 1, idMath::Ftoi( ( center.x - grid.origin.x ) / grid.cellSize ) );
						const int y = idMath::ClampInt( 0, grid.height - 1, idMath::Ftoi( ( center.y - grid.origin.y ) / grid.cellSize ) );
						head = &grid.heads[y * grid.width + x];
					}
					grid.refs[ordinal].entity = ref->entity;
					grid.refs[ordinal].next = *head;
					*head = ordinal;
				}
			}
			tr.pc.c_gatherAreas++;
		}
	}

	// WP-AD2: allocate per-light INTERACTION_YES side table on viewDef_t (zero changes to viewLight_t)
	if( useAreaPack )
	{
		int numViewLights = 0;
		for( viewLight_t* vLight = tr.viewDef->viewLights; vLight != NULL; vLight = vLight->next )
		{
			numViewLights++;
		}
		const int defCap = world->lightDefs.Num();
		if( numViewLights > 0 && defCap > 0 )
		{
			lightContactList_t* lists = ( lightContactList_t* )R_ClearedFrameAlloc( numViewLights * ( int )sizeof( lightContactList_t ), FRAME_ALLOC_INTERACTION_STATE );
			int* defToSlot = ( int* )R_FrameAlloc( defCap * ( int )sizeof( int ), FRAME_ALLOC_INTERACTION_STATE );
			for( int i = 0; i < defCap; i++ )
			{
				defToSlot[ i ] = -1;
			}
			int slot = 0;
			for( viewLight_t* vLight = tr.viewDef->viewLights; vLight != NULL; vLight = vLight->next )
			{
				const int lIdx = vLight->lightDef->index;
				if( lIdx >= 0 && lIdx < defCap )
				{
					defToSlot[ lIdx ] = slot++;
				}
			}
			tr.viewDef->lightContactLists = lists;
			tr.viewDef->lightContactDefToSlot = defToSlot;
			tr.viewDef->lightContactDefToSlotCap = defCap;
			tr.viewDef->numLightContactLists = slot;
		}
	}

#if !defined( ID_RETAIL )
	s_ad2LightCacheableMismatches.SetValue( 0 );
#endif

	//-------------------------------------------------
	// check each light individually, possibly in parallel
	//-------------------------------------------------

	if( r_useParallelAddLights.GetBool() && !r_lightKeysLog.GetBool() )		// TRACK J ( WP-J10 ): the test log prints from R_AddSingleLight, so serially
	{
		for( viewLight_t* vLight = tr.viewDef->viewLights; vLight != NULL; vLight = vLight->next )
		{
			tr.frontEndJobList->AddJob( ( jobRun_t )R_AddSingleLight, vLight );
		}
		tr.frontEndJobList->Submit();
		tr.frontEndJobList->Wait();
	}
	else
	{
		for( viewLight_t* vLight = tr.viewDef->viewLights; vLight != NULL; vLight = vLight->next )
		{
			R_AddSingleLight( vLight );
		}
	}

	//-------------------------------------------------
	// cull lights from the list if they turned out to not be needed
	//-------------------------------------------------

#if !defined( ID_RETAIL )
	if( unlikely( s_ad2LightCacheableMismatches.GetValue() > 0 ) )
	{
		common->Error( "r_areaEntityVerify: HotShadowCacheEntityCacheable mismatch (%d)", s_ad2LightCacheableMismatches.GetValue() );
	}
	const bool verifyContacts = useAreaPack && r_areaEntityVerify.GetBool() && tr.viewDef->lightContactLists != NULL && tr.viewDef->lightContactDefToSlot != NULL;
	const int verifyNumEntities = ( verifyContacts && world != NULL ) ? world->entityDefs.Num() : 0;
#endif

	viewLight_t** ptr = &tr.viewDef->viewLights;
	while( *ptr != NULL )
	{
		viewLight_t* vLight = *ptr;
		tr.pc.c_lightRefsWalked += vLight->lightRefsWalked;
		tr.pc.c_mocIndexes += vLight->mocIndexes;
		tr.pc.c_mocVerts += vLight->mocVerts;
		tr.pc.c_mocTests += vLight->mocTests;
		tr.pc.c_mocCulledLights += vLight->mocCulled;
		tr.pc.c_mocSpotTests += vLight->mocSpotTests;
		tr.pc.c_mocSpotCulls += vLight->mocSpotCulls;
		if( ( r_mocFixes.GetInteger() & 8 ) && vLight->mocCulled )
		{
			common->DPrintf( "moccull %d %d %d %d %d\n", vLight->lightDef->index, vLight->scissorRect.x1, vLight->scissorRect.y1, vLight->scissorRect.x2, vLight->scissorRect.y2 );
		}
		tr.pc.c_lightRefsWalkedMax = Max( tr.pc.c_lightRefsWalkedMax, vLight->lightRefsWalked );
		tr.pc.c_cullShadowSkips += vLight->cullShadowSkips;
		tr.pc.c_gatherMismatch += vLight->gatherMismatch;

		if( vLight->removeFromList )
		{
			vLight->lightDef->viewCount = -1;	// this probably doesn't matter with current code
			*ptr = vLight->next;
			continue;
		}

		ptr = &vLight->next;

#if !defined( ID_RETAIL )
		if( unlikely( verifyContacts && vLight->entityInteractionState != NULL ) )
		{
			const int lIdx = vLight->lightDef->index;
			const int slot = ( lIdx >= 0 && lIdx < tr.viewDef->lightContactDefToSlotCap ) ? tr.viewDef->lightContactDefToSlot[ lIdx ] : -1;
			if( slot < 0 || slot >= tr.viewDef->numLightContactLists )
			{
				common->Error( "r_areaEntityVerify: light %d missing lightContactLists slot", lIdx );
			}
			const lightContactList_t& list = tr.viewDef->lightContactLists[ slot ];
			int stateYesCount = 0;
			for( int ei = 0; ei < verifyNumEntities; ei++ )
			{
				if( vLight->entityInteractionState[ ei ] == viewLight_t::INTERACTION_YES )
				{
					stateYesCount++;
				}
			}
			int chunkCount = 0;
			for( const lightContactChunk_t* chunk = list.head; chunk != NULL; chunk = chunk->next )
			{
				for( int ci = 0; ci < chunk->count; ci++ )
				{
					const int eIdx = chunk->entities[ ci ];
					if( eIdx < 0 || eIdx >= verifyNumEntities || vLight->entityInteractionState[ eIdx ] != viewLight_t::INTERACTION_YES )
					{
						common->Error( "r_areaEntityVerify: light %d contact list recorded non-YES entity %d", lIdx, eIdx );
					}
					chunkCount++;
				}
			}
			if( list.total != stateYesCount || chunkCount != stateYesCount )
			{
				common->Error( "r_areaEntityVerify: light %d contact list count mismatch (total %d, chunks %d, stateYes %d)",
							   lIdx, list.total, chunkCount, stateYesCount );
			}
		}
#endif

		// serial work
		//puncho start - c_viewLights and c_emitterViewLights are counted in R_OptimizeViewLightsList: a light
		// that passed the portal, frustum and occlusion tests above can still hold no visible surface, and
		// the backend skips such a light entirely
		//puncho end

		for( shadowOnlyEntity_t* shadEnt = vLight->shadowOnlyViewEntities; shadEnt != NULL; shadEnt = shadEnt->next )
		{
			// this will add it to the viewEntities list, but with an empty scissor rect
			R_SetEntityDefViewEntity( shadEnt->edef );
		}

		if( r_showLightScissors.GetBool() )
		{
			R_ShowColoredScreenRect( vLight->scissorRect, vLight->lightDef->index );
		}
	}

	if( unlikely( census ) )
	{
		const uint64 endTicks = ( uint64 )Sys_GetClockTicks();
		const uint64 elapsedTicks = ( endTicks > startTicks ) ? ( endTicks - startTicks ) : 0ull;
		R_FrontendCensusAddLightsTotal( elapsedTicks );
	}
}

/*
=====================
R_OptimizeViewLightsList
=====================
*/
void R_OptimizeViewLightsList()
{
	// go through each visible light
	int numViewLights = 0;
	//puncho start - reset per view, so the last view of the frame wins
	tr.pc.c_viewLights = 0;
	tr.pc.c_emitterViewLights = 0;
	//puncho end
	for( viewLight_t* vLight = tr.viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		numViewLights++;
		// If the light didn't have any lit surfaces visible, there is no need to
		// draw any of the shadows.  We still keep the vLight for debugging draws.
		if( !R_ViewLightIsLit( vLight ) )
		{
			vLight->localShadows = NULL;
			vLight->globalShadows = NULL;

			//puncho start - DrawInteractions skips this light (no shadow map, no interaction pass), so it is
			// not in view; a fog or blend light still draws its volume in FogAllLights
			if( !vLight->lightShader->IsFogLight() && !vLight->lightShader->IsBlendLight() )
			{
				continue;
			}
			//puncho end
		}

		//puncho start - in view means the backend will draw it. Counted here and not in R_AddLights so that a
		// light whose volume passed the portal, frustum and occlusion tests there but holds no visible
		// surface is left out. The HUD comment in Console.cpp says why a light behind a wall can still count
		// V2: a light that only the froxel fog keeps lit ( fogRelevant ) counts too; the backend draws its shadow maps and no surface
		tr.pc.c_viewLights++;
		if( R_LightUsesEmitterPath( vLight ) )
		{
			tr.pc.c_emitterViewLights++;
		}
		//puncho end
	}

	if( r_useShadowSurfaceScissor.GetBool() )
	{
		// shrink the light scissor rect to only intersect the surfaces that will actually be drawn.
		// This doesn't seem to actually help, perhaps because the surface scissor
		// rects aren't actually the surface, but only the portal clippings.
		for( viewLight_t* vLight = tr.viewDef->viewLights; vLight; vLight = vLight->next )
		{
			drawSurf_t* surf;
			idScreenRect surfRect;

			if( !vLight->lightShader->LightCastsShadows() )
			{
				continue;
			}

			// X0 ( F39 ): a light that is lit only through the light lists or the fog has no chain rectangles to unite;
			// shrinking would empty its scissor. An unlit light still goes through the shrink exactly as before X0.
			if( !vLight->localInteractions && !vLight->globalInteractions && !vLight->translucentInteractions && R_ViewLightIsLit( vLight ) )
			{
				continue;
			}

			surfRect.Clear();

			for( surf = vLight->globalInteractions; surf != NULL; surf = surf->nextOnLight )
			{
				surfRect.Union( surf->scissorRect );
			}
			for( surf = vLight->localInteractions; surf != NULL; surf = surf->nextOnLight )
			{
				surfRect.Union( surf->scissorRect );
			}
			for( surf = vLight->translucentInteractions; surf != NULL; surf = surf->nextOnLight )
			{
				surfRect.Union( surf->scissorRect );
			}

			vLight->scissorRect.Intersect( surfRect );
		}
	}

	// sort the viewLights list so the largest lights come first, which will reduce
	// the chance of GPU pipeline bubbles
	struct sortLight_t
	{
		viewLight_t* 	vLight;
		int				screenArea;
		static int sort( const void* a, const void* b )
		{
			return ( ( sortLight_t* )a )->screenArea - ( ( sortLight_t* )b )->screenArea;
		}
	};
	sortLight_t* sortLights = ( sortLight_t* )_alloca( sizeof( sortLight_t ) * numViewLights );
	int	numSortLightsFilled = 0;
	for( viewLight_t* vLight = tr.viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		sortLights[ numSortLightsFilled ].vLight = vLight;
		sortLights[ numSortLightsFilled ].screenArea = vLight->scissorRect.GetArea();
		numSortLightsFilled++;
	}

	qsort( sortLights, numSortLightsFilled, sizeof( sortLights[0] ), sortLight_t::sort );

	// rebuild the linked list in order
	tr.viewDef->viewLights = NULL;
	for( int i = 0; i < numSortLightsFilled; i++ )
	{
		sortLights[i].vLight->next = tr.viewDef->viewLights;
		tr.viewDef->viewLights = sortLights[i].vLight;
	}
}

// ---- TRACK J ( WP-J33 ): the light-grid bake by rays lights with every light of the map, in no view ----
/*
====================
R_BakeViewLight

A view light for the ray bake ( RenderWorld_lightgrid_rays.cpp ): the fields R_AddSingleLight copies for the back end and the
record ( R_LightListBakeRecord ), for one light of the world at the time and global parms of renderView, in the map's own frame
( a render origin of zero: the bake has no view ). No culling, scissor, shadow LOD or interaction state: the bake takes every
light, a capture only those its view reaches. The registers go to regs ( GetNumRegisters() floats ) and an emitter's lanes to
*emitter, both the caller's, so nothing here lives in the frame's memory. Returns false where R_AddSingleLight drops the light
for adding nothing ( no stage passes its condition with a colour of at least 0.001 ). The emitter lanes and the snapping below
are R_AddSingleLight's lines, kept in step by hand: a change there is a change here.
====================
*/
bool R_BakeViewLight( const idRenderLightLocal* light, const renderView_t& view, float* regs, viewEmitter_t* emitter, viewLight_t* vLight, bool reference )
{
	memset( vLight, 0, sizeof( *vLight ) );
	const idMaterial* lightShader = light->lightShader;
	if( lightShader == NULL )
	{
		return false;
	}
	vLight->lightDef = const_cast<idRenderLightLocal*>( light );
	vLight->lampRadius = R_LightLampRadius( light );
	vLight->SetShadowStepScale( 1.0f );

	// TRACK J ( WP-J29 ): a light set's pass lights a set's lights at their reference strength ( Material.h )
	if( reference )
	{
		lightShader->EvaluateRegistersReference( regs, light->parms.shaderParms, view.shaderParms, view.time[0] * 0.001f );
	}
	else
	{
		lightShader->EvaluateRegisters( regs, light->parms.shaderParms, view.shaderParms, view.time[0] * 0.001f, light->parms.referenceSound );
	}
	if( !R_IsEmissiveProxyLight( light ) && !lightShader->IsFogLight() && !lightShader->IsBlendLight() )
	{
		int lightStageNum;
		for( lightStageNum = 0; lightStageNum < lightShader->GetNumStages(); lightStageNum++ )
		{
			const shaderStage_t* lightStage = lightShader->GetStage( lightStageNum );
			if( !regs[ lightStage->conditionRegister ] )
			{
				continue;
			}
			const int* registers = lightStage->color.registers;
			for( int c = 0; c < 3; c++ )
			{
				if( regs[ registers[c] ] < 0.001f )
				{
					regs[ registers[c] ] = 0.0f;
				}
			}
			if( regs[ registers[0] ] > 0.0f || regs[ registers[1] ] > 0.0f || regs[ registers[2] ] > 0.0f )
			{
				break;
			}
		}
		if( lightStageNum == lightShader->GetNumStages() )
		{
			return false;
		}
		R_SnapColorEmitterStages( light, lightShader, regs, lightStageNum );		// TRACK J ( WP-J26, Carbon's review 1 ): as R_AddSingleLight
	}

	vLight->globalLightOrigin = light->globalLightOrigin;
	for( int i = 0; i < 4; i++ )
	{
		vLight->lightProject[i] = light->lightProject[i];
	}
	vLight->inverseBaseLightProject = light->inverseBaseLightProject;
	vLight->baseLightProject = light->baseLightProject;
	vLight->pointLight = light->parms.pointLight;
	vLight->parallel = light->parms.parallel;
	vLight->isPrimarySun = light->isPrimarySun;
	vLight->recordNumber = -1;
	vLight->lightCenter = light->parms.lightCenter;
	vLight->noSpecular = ( light->parms.noSpecular ? viewLight_t::VLSF_NO_SPECULAR : 0 )
						 | ( light->parms.noSpecularDiffuseOnly ? viewLight_t::VLSF_BOUNCE_NOSPEC : 0 )
						 | ( ( light->parms.dynamicShadowFlags & RL_DYNSHADOW_FAST_PCF ) != 0 ? viewLight_t::VLSF_FAST_PCF : 0 )
						 | ( light->parms.mediaShadows != 0 ? viewLight_t::VLSF_MEDIA_SHADOWS : 0 );

	if( R_LightUsesEmitterPath( light->parms.emitter ) )
	{
		const emitterData_t& em = light->parms.emitter;
		memset( emitter, 0, sizeof( *emitter ) );
		const float range = Max( EM_Range( light->parms.lightRadius ), 1.0f );
		const float start = idMath::ClampFloat( 0.0f, range - 1.0f, em.start );
		const float inner = start / range;
		const float k = ( range - start ) / Max( em.size, 1.0f );
		const idVec3& radius = light->parms.lightRadius;
		const float radiusX = ( em.shape == EM_SPOT ) ? range : Max( radius.x, 1.0f );
		float cotH;
		float cotV;
		if( em.shape == EM_SPOT )
		{
			cotH = 1.0f / Max( em.tanHalfH, 1e-4f );
			cotV = 1.0f / Max( em.tanHalfV, 1e-4f );
		}
		else
		{
			cotH = Max( radius.y, 1.0f ) / radiusX;
			cotV = Max( radius.z, 1.0f ) / radiusX;
		}
		const float patternScale = ( em.pattern == EMP_OPTICAL ) ? em.patternScale : ( em.patternScale * radiusX * ( 1.0f / 256.0f ) );
		const int showEmitters = idMath::ClampInt( 0, 4, r_showEmitters.GetInteger() );
		const float emMode = ( float )( 8 + showEmitters + ( r_emitterEarlyOut.GetBool() ? 16 : 0 ) );
		const int packedShape = ( em.shape == EM_SPOT && R_IsEmissiveProxyLight( light ) ) ? EM_SPOT_PANEL : em.shape;
		const float emIds = ( float )( packedShape + 8 * em.falloff + 64 * em.pattern );
		emitter->parms[0].Set( emMode, emIds, cotH, cotV );
		emitter->parms[1].Set( k, inner, em.squareness, em.penumbra );
		emitter->parms[2].Set( em.patternStrength, patternScale, em.patternPhase, em.energyClamp ? 1.0f : 0.0f );
		emitter->shape = em.shape;
		emitter->falloff = em.falloff;
		emitter->pattern = em.pattern;
		if( em.shape == EM_SPOT )
		{
			emitter->shadowProject = light->emitterShadowProject;
		}
		vLight->emitter = emitter;
	}

	idPlane fogPlane(	vLight->baseLightProject[2][0] - vLight->baseLightProject[3][0],
						vLight->baseLightProject[2][1] - vLight->baseLightProject[3][1],
						vLight->baseLightProject[2][2] - vLight->baseLightProject[3][2],
						vLight->baseLightProject[2][3] - vLight->baseLightProject[3][3] );
	const float planeScale = idMath::InvSqrt( fogPlane.Normal().LengthSqr() );
	vLight->fogPlane[0] = fogPlane[0] * planeScale;
	vLight->fogPlane[1] = fogPlane[1] * planeScale;
	vLight->fogPlane[2] = fogPlane[2] * planeScale;
	vLight->fogPlane[3] = fogPlane[3] * planeScale;

	vLight->falloffImage = light->falloffImage;
	vLight->lightShader = lightShader;
	vLight->shaderRegisters = regs;
	vLight->cullFade = 1.0f;
	if( light->parms.noSpecular || light->parms.noSpecularDiffuseOnly )
	{
		vLight->lampRadius = 0.0f;
	}
	return true;
}
// ---- END TRACK J ----
