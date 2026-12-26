/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2025 Robert Beckebans
Copyright (C) 2026 Phillip Melnichenko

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

#include "RenderCommon.h"
#include "TraceSkinCache.h"

/*
=================================================================================

ENTITY DEFS

=================================================================================
*/

/*
=================
R_DeriveEntityData
=================
*/
void R_DeriveEntityData( idRenderEntityLocal* entity )
{
	R_AxisToModelMatrix( entity->parms.axis, entity->parms.origin, entity->modelMatrix );

	idRenderMatrix::CreateFromOriginAxis( entity->parms.origin, entity->parms.axis, entity->modelRenderMatrix );

	// calculate the matrix that transforms the unit cube to exactly cover the model in world space
	idRenderMatrix::OffsetScaleForBounds( entity->modelRenderMatrix, entity->localReferenceBounds, entity->inverseBaseModelProject );

	// calculate the global model bounds by inverse projecting the unit cube with the 'inverseBaseModelProject'
	idRenderMatrix::ProjectedBounds( entity->globalReferenceBounds, entity->inverseBaseModelProject, bounds_unitCube, false );
}

/*
===================
R_FreeEntityDefDerivedData

Used by both FreeEntityDef and UpdateEntityDef
Does not actually free the entityDef.
===================
*/
void R_FreeEntityDefDerivedData( idRenderEntityLocal* def, bool keepDecals, bool keepCachedDynamicModel )
{
	// WP-F1: unconditionally clear callback, pose-version, shared-rig, and LOD snapshot frame stamps
	// at function top BEFORE any keepCachedDynamicModel branch or early exit.
	def->callbackFrameCount = 0;
	def->callbackViewCount = 0;
	def->callbackGameTime = -1;
	def->prepareTraceFrameCount = 0;
	def->prepareTraceGameTime = -1;
	def->lastBuiltPoseVersion = 0;
	def->lastCallbackPoseVersion = 0;
	def->sharedJointsValid = false;
	def->sharedJointsPoseVersion = 0;
	for( int i = 0; i < 3; i++ )
	{
		def->lodDynamicModelFrameCount[i] = 0;
		def->lodDynamicModelPoseVersion[i] = 0;
	}

	// free all the interactions
	while( def->firstInteraction != NULL )
	{
		def->firstInteraction->UnlinkAndFree();
	}
	def->dynamicModelFrameCount = 0;
	def->dynamicModelGameTime = -1;

	// clear the dynamic model if present
	if( def->dynamicModel )
	{
		def->dynamicModel = NULL;
	}

	if( !keepDecals )
	{
		R_FreeEntityDefDecals( def );
		R_FreeEntityDefOverlay( def );
	}

	if( !keepCachedDynamicModel )
	{
		R_TraceSkinCache_InvalidateEntity( def );
		delete def->cachedDynamicModel;
		def->cachedDynamicModel = NULL;
		for( int i = 0; i < 3; i++ )
		{
			delete def->lodDynamicModel[i];
			def->lodDynamicModel[i] = NULL;
			def->lodDynamicModelFrameCount[i] = 0;
		}
		def->lodLevel = 0;
	}

	// free the entityRefs from the areas
	areaReference_t* next = NULL;
	for( areaReference_t* ref = def->entityRefs; ref != NULL; ref = next )
	{
		next = ref->ownerNext;

		def->world->PackRemoveEntityRef( ref->area, ref );

		// unlink from the area
		ref->areaNext->areaPrev = ref->areaPrev;
		ref->areaPrev->areaNext = ref->areaNext;

		// put it back on the free list for reuse
		def->world->areaReferenceAllocator.Free( ref );
	}
	def->entityRefs = NULL;
}

/*
===================
R_FreeEntityDefDecals
===================
*/
void R_FreeEntityDefDecals( idRenderEntityLocal* def )
{
	def->decals = NULL;
	if( def->world != NULL )
	{
		def->world->SyncEntityCullHotDecalFlag( def );
	}
}

/*
===================
R_FreeEntityDefFadedDecals
===================
*/
void R_FreeEntityDefFadedDecals( idRenderEntityLocal* def, int time )
{
	if( def->decals != NULL )
	{
		def->decals->RemoveFadedDecals( time );
		if( def->decals == NULL && def->world != NULL )
		{
			def->world->SyncEntityCullHotDecalFlag( def );
		}
	}
}

/*
===================
R_FreeEntityDefOverlay
===================
*/
void R_FreeEntityDefOverlay( idRenderEntityLocal* def )
{
	def->overlays = NULL;
}

/*
===============
R_CreateEntityRefs

Creates all needed model references in portal areas,
chaining them to both the area and the entityDef.

Bumps tr.viewCount, which means viewCount can change many times each frame.
===============
*/
void R_CreateEntityRefs( idRenderEntityLocal* entity )
{
	if( entity->parms.hModel == NULL )
	{
		entity->parms.hModel = renderModelManager->DefaultModel();
	}

	// if the entity hasn't been fully specified due to expensive animation calcs
	// for md5 and particles, use the provided conservative bounds.
	if( entity->parms.callback != NULL )
	{
		entity->localReferenceBounds = entity->parms.bounds;
	}
	else
	{
		entity->localReferenceBounds = entity->parms.hModel->Bounds( &entity->parms );
	}

	// some models, like empty particles, may not need to be added at all
	if( entity->localReferenceBounds.IsCleared() )
	{
		entity->appliedWindPad = 0.0f;
		entity->world->EnsureCullHotCapacity( entity->index + 1 );
		entity->world->SyncEntityCullHot( entity );
		return;
	}

	// WP-RR9 (A-P2-17): expand entity reference bounds by nominal wind sway pad before R_DeriveEntityData
	// so hot.globalBounds, inverseBaseModelProject (CullEntityByPortals), distance fade, and BSP area refs include sway.
	const float windPad = R_ComputeEntityWindSwayPad( entity, 1.0f );
	if( windPad > 0.0f )
	{
		entity->localReferenceBounds.ExpandSelf( windPad );
		entity->appliedWindPad = windPad;
	}
	else
	{
		entity->appliedWindPad = 0.0f;
	}

	if( r_showUpdates.GetBool() &&
			( entity->localReferenceBounds[1][0] - entity->localReferenceBounds[0][0] > 1024.0f ||
			  entity->localReferenceBounds[1][1] - entity->localReferenceBounds[0][1] > 1024.0f ) )
	{
		common->Printf( "big entityRef: %f,%f\n", entity->localReferenceBounds[1][0] - entity->localReferenceBounds[0][0],
						entity->localReferenceBounds[1][1] - entity->localReferenceBounds[0][1] );
	}

	// derive entity data
	R_DeriveEntityData( entity );

	// WP-AD2: sync 64 B cullHot row after globalReferenceBounds is derived and before linking area refs
	entity->world->EnsureCullHotCapacity( entity->index + 1 );
	entity->world->SyncEntityCullHot( entity );

	// bump the view count so we can tell if an
	// area already has a reference
	tr.viewCount++;

	// push the model frustum down the BSP tree into areas
	entity->world->PushFrustumIntoTree( entity, NULL, entity->inverseBaseModelProject, bounds_unitCube );
}

/*
=================================================================================

LIGHT DEFS

=================================================================================
*/

// TRACK J ( J-d editor ): a light radius the projection can divide by ( Carbon's review C8: zero radii from a map or a script )
static float R_SafeLightRadius( const float radius )
{
	return ( radius > 0.0f && radius < idMath::INFINITUM ) ? radius : 1.0f;
}

/*
========================
R_ComputePointLightProjectionMatrix

Computes the light projection matrix for a point light.
========================
*/
static float R_ComputePointLightProjectionMatrix( idRenderLightLocal* light, idRenderMatrix& localProject )
{
	assert( light->parms.pointLight );

	// A point light uses a box projection.
	// This projects into the 0.0 - 1.0 texture range instead of -1.0 to 1.0 clip space range.
	localProject.Zero();
	// TRACK J ( J-d editor ): a radius of 0, below 0, NaN or inf ( a hand-edited map, a scripted light ) divided by zero here and
	// filled the projection with inf and NaN; such an axis reads 1 unit instead. A positive finite radius is used as before, bit for bit
	localProject[0][0] = 0.5f / R_SafeLightRadius( light->parms.lightRadius[0] );
	localProject[1][1] = 0.5f / R_SafeLightRadius( light->parms.lightRadius[1] );
	localProject[2][2] = 0.5f / R_SafeLightRadius( light->parms.lightRadius[2] );
	localProject[0][3] = 0.5f;
	localProject[1][3] = 0.5f;
	localProject[2][3] = 0.5f;
	localProject[3][3] = 1.0f;	// identity perspective

	return 1.0f;
}

static const float SPOT_LIGHT_MIN_Z_NEAR	= 8.0f;
static const float SPOT_LIGHT_MIN_Z_FAR		= 16.0f;

/*
========================
R_ComputeSpotLightProjectionMatrix

Computes the light projection matrix for a spot light.
========================
*/
static float R_ComputeSpotLightProjectionMatrix( idRenderLightLocal* light, idRenderMatrix& localProject )
{
	const float targetDistSqr = light->parms.target.LengthSqr();
	const float invTargetDist = idMath::InvSqrt( targetDistSqr );
	const float targetDist = invTargetDist * targetDistSqr;

	const idVec3 normalizedTarget = light->parms.target * invTargetDist;
	const idVec3 normalizedRight = light->parms.right * ( 0.5f * targetDist / light->parms.right.LengthSqr() );
	const idVec3 normalizedUp = light->parms.up * ( -0.5f * targetDist / light->parms.up.LengthSqr() );

	localProject[0][0] = normalizedRight[0];
	localProject[0][1] = normalizedRight[1];
	localProject[0][2] = normalizedRight[2];
	localProject[0][3] = 0.0f;

	localProject[1][0] = normalizedUp[0];
	localProject[1][1] = normalizedUp[1];
	localProject[1][2] = normalizedUp[2];
	localProject[1][3] = 0.0f;

	localProject[3][0] = normalizedTarget[0];
	localProject[3][1] = normalizedTarget[1];
	localProject[3][2] = normalizedTarget[2];
	localProject[3][3] = 0.0f;

	// Set the falloff vector.
	// This is similar to the Z calculation for depth buffering, which means that the
	// mapped texture is going to be perspective distorted heavily towards the zero end.
	const float zNear = Max( light->parms.start * normalizedTarget, SPOT_LIGHT_MIN_Z_NEAR );
	const float zFar = Max( light->parms.end * normalizedTarget, SPOT_LIGHT_MIN_Z_FAR );
	const float zScale = ( zNear + zFar ) / zFar;

	localProject[2][0] = normalizedTarget[0] * zScale;
	localProject[2][1] = normalizedTarget[1] * zScale;
	localProject[2][2] = normalizedTarget[2] * zScale;
	localProject[2][3] = - zNear * zScale;

	// now offset to the 0.0 - 1.0 texture range instead of -1.0 to 1.0 clip space range
	idVec4 projectedTarget;
	localProject.TransformPoint( light->parms.target, projectedTarget );

	const float ofs0 = 0.5f - projectedTarget[0] / projectedTarget[3];
	localProject[0][0] += ofs0 * localProject[3][0];
	localProject[0][1] += ofs0 * localProject[3][1];
	localProject[0][2] += ofs0 * localProject[3][2];
	localProject[0][3] += ofs0 * localProject[3][3];

	const float ofs1 = 0.5f - projectedTarget[1] / projectedTarget[3];
	localProject[1][0] += ofs1 * localProject[3][0];
	localProject[1][1] += ofs1 * localProject[3][1];
	localProject[1][2] += ofs1 * localProject[3][2];
	localProject[1][3] += ofs1 * localProject[3][3];

	return 1.0f / ( zNear + zFar );
}

//puncho start
/*
========================
R_ComputeSpotProjectionFromVectors

The body of R_ComputeSpotLightProjectionMatrix with the five vectors passed in, so that an emitter
can build a frustum that is not described by its parms. The original stays as it is, so texture
spots keep every bit of their projection. The ( zNear + zFar ) factor is not returned: an emitter
takes its shading frame from a box, never from this matrix.
========================
*/
static void R_ComputeSpotProjectionFromVectors( const idVec3& target, const idVec3& right, const idVec3& up, const idVec3& start, const idVec3& end, idRenderMatrix& localProject )
{
	const float targetDistSqr = target.LengthSqr();
	const float invTargetDist = idMath::InvSqrt( targetDistSqr );
	const float targetDist = invTargetDist * targetDistSqr;

	const idVec3 normalizedTarget = target * invTargetDist;
	const idVec3 normalizedRight = right * ( 0.5f * targetDist / right.LengthSqr() );
	const idVec3 normalizedUp = up * ( -0.5f * targetDist / up.LengthSqr() );

	localProject[0][0] = normalizedRight[0];
	localProject[0][1] = normalizedRight[1];
	localProject[0][2] = normalizedRight[2];
	localProject[0][3] = 0.0f;

	localProject[1][0] = normalizedUp[0];
	localProject[1][1] = normalizedUp[1];
	localProject[1][2] = normalizedUp[2];
	localProject[1][3] = 0.0f;

	localProject[3][0] = normalizedTarget[0];
	localProject[3][1] = normalizedTarget[1];
	localProject[3][2] = normalizedTarget[2];
	localProject[3][3] = 0.0f;

	// the engine puts the far plane at zNear + zFar, not at zFar
	const float zNear = Max( start * normalizedTarget, SPOT_LIGHT_MIN_Z_NEAR );
	const float zFar = Max( end * normalizedTarget, SPOT_LIGHT_MIN_Z_FAR );
	const float zScale = ( zNear + zFar ) / zFar;

	localProject[2][0] = normalizedTarget[0] * zScale;
	localProject[2][1] = normalizedTarget[1] * zScale;
	localProject[2][2] = normalizedTarget[2] * zScale;
	localProject[2][3] = - zNear * zScale;

	// now offset to the 0.0 - 1.0 texture range instead of -1.0 to 1.0 clip space range
	idVec4 projectedTarget;
	localProject.TransformPoint( target, projectedTarget );

	const float ofs0 = 0.5f - projectedTarget[0] / projectedTarget[3];
	localProject[0][0] += ofs0 * localProject[3][0];
	localProject[0][1] += ofs0 * localProject[3][1];
	localProject[0][2] += ofs0 * localProject[3][2];
	localProject[0][3] += ofs0 * localProject[3][3];

	const float ofs1 = 0.5f - projectedTarget[1] / projectedTarget[3];
	localProject[1][0] += ofs1 * localProject[3][0];
	localProject[1][1] += ofs1 * localProject[3][1];
	localProject[1][2] += ofs1 * localProject[3][2];
	localProject[1][3] += ofs1 * localProject[3][3];
}

/*
========================
R_EmitterSpotShadowProject

An emitter spot's shadow projection, apex on the bulb ( G0 section 7 ). The engine ends a spot at
8 + its far distance, so a far distance of range - 8 ends it at the range; this is also the texture
spot an emitter converts to, so both shadow alike.

EC-02: the bulb's frame is the culling apex's frame moved by pullBack along axis[0], which
CreateFromOriginAxis puts in its first column: bulb = apex * T( pullBack, 0, 0 ). So
inverse( bulb ) = T( -pullBack, 0, 0 ) * inverse( apex ): the apex's inverse with pullBack times its
last row taken from its first row, and no second general inverse. A pullBack of 0 with the bulb's own
general inverse gives what the derive built before EC-02; le_selfTest compares the two.
========================
*/
void R_EmitterSpotShadowProject( const emitterData_t& em, float range, float pullBack, const idRenderMatrix& inverseApexMatrix, idRenderMatrix& shadowProject )
{
	const float shadowFar = Max( range - 8.0f, 16.0f );

	idRenderMatrix localProject;
	R_ComputeSpotProjectionFromVectors(
		idVec3( shadowFar, 0.0f, 0.0f ),
		idVec3( 0.0f, -shadowFar * em.tanHalfH, 0.0f ),
		idVec3( 0.0f, 0.0f, shadowFar * em.tanHalfV ),
		vec3_zero,
		idVec3( shadowFar, 0.0f, 0.0f ),
		localProject );

	idRenderMatrix inverseBulbMatrix = inverseApexMatrix;
	inverseBulbMatrix[0][0] -= pullBack * inverseApexMatrix[3][0];
	inverseBulbMatrix[0][1] -= pullBack * inverseApexMatrix[3][1];
	inverseBulbMatrix[0][2] -= pullBack * inverseApexMatrix[3][2];
	inverseBulbMatrix[0][3] -= pullBack * inverseApexMatrix[3][3];

	idRenderMatrix::Multiply( localProject, inverseBulbMatrix, shadowProject );
}

bool R_ComputeTightEmitterSpotLocalBounds( const idRenderLightLocal* light, idBounds& outLocalBounds )
{
	if( light == NULL || !R_LightUsesEmitterPath( light->parms.emitter ) || light->parms.emitter.shape != EM_SPOT )
	{
		return false;
	}
	const emitterData_t& em = light->parms.emitter;
	if( !( em.squareness > 0.0f ) || !( em.tanHalfH >= 0.0f ) || !( em.tanHalfV >= 0.0f ) )
	{
		return false;
	}
	const idMat3& ax = light->parms.axis;
	if( !( idMath::Fabs( ax[0].LengthSqr() - 1.0f ) <= 1e-3f ) ||
		!( idMath::Fabs( ax[1].LengthSqr() - 1.0f ) <= 1e-3f ) ||
		!( idMath::Fabs( ax[2].LengthSqr() - 1.0f ) <= 1e-3f ) ||
		!( idMath::Fabs( ax[0] * ax[1] ) <= 1e-3f ) ||
		!( idMath::Fabs( ax[0] * ax[2] ) <= 1e-3f ) ||
		!( idMath::Fabs( ax[1] * ax[2] ) <= 1e-3f ) )
	{
		return false;
	}
	const float range = Max( EM_Range( light->parms.lightRadius ), 1.0f );
	const float start = idMath::ClampFloat( 0.0f, range - 1.0f, em.start );
	const float inner = start / range;
	if( !( 1.0f - inner >= 1e-3f ) )
	{
		return false;
	}
	const float tanH = Max( em.tanHalfH, 1e-4f );
	const float tanV = Max( em.tanHalfV, 1e-4f );
	const float sinHalfH = ( tanH >= 1e10f ) ? 1.0f : ( tanH * idMath::InvSqrt( 1.0f + tanH * tanH ) );
	const float sinHalfV = ( tanV >= 1e10f ) ? 1.0f : ( tanV * idMath::InvSqrt( 1.0f + tanV * tanV ) );
	const float eps = Max( 0.25f, range * 2e-3f );
	const float maxY = range * sinHalfH + eps;
	const float maxZ = range * sinHalfV + eps;
	outLocalBounds[0].Set( -eps, -maxY, -maxZ );
	outLocalBounds[1].Set( range + eps, maxY, maxZ );
	return true;
}
//puncho end

/*
========================
R_ComputeParallelLightProjectionMatrix

Computes the light projection matrix for a parallel light.
========================
*/
static float R_ComputeParallelLightProjectionMatrix( idRenderLightLocal* light, idRenderMatrix& localProject )
{
	assert( light->parms.parallel );

	// A parallel light uses a box projection.
	// This projects into the 0.0 - 1.0 texture range instead of -1.0 to 1.0 clip space range.
	localProject.Zero();
	// TRACK J ( J-d editor ): a radius of 0, below 0, NaN or inf ( a hand-edited map, a scripted light ) divided by zero here and
	// filled the projection with inf and NaN; such an axis reads 1 unit instead. A positive finite radius is used as before, bit for bit
	localProject[0][0] = 0.5f / R_SafeLightRadius( light->parms.lightRadius[0] );
	localProject[1][1] = 0.5f / R_SafeLightRadius( light->parms.lightRadius[1] );
	localProject[2][2] = 0.5f / R_SafeLightRadius( light->parms.lightRadius[2] );
	localProject[0][3] = 0.5f;
	localProject[1][3] = 0.5f;
	localProject[2][3] = 0.5f;
	localProject[3][3] = 1.0f;	// identity perspective

	return 1.0f;
}

/*
=================
R_DeriveLightData

Fills everything in based on light->parms
=================
*/
void R_DeriveLightData( idRenderLightLocal* light )
{

	// decide which light shader we are going to use
	if( light->parms.shader != NULL )
	{
		light->lightShader = light->parms.shader;
	}
	// TRACK J ( WP-J26 ): every derive without a material picks its kind's default, so a light that loses its material ( a switch
	// from emit_texture 0 or 1 to 2 with a texture that does not resolve, a script's setShader of none ) does not keep the old one
	else
	{
		if( light->parms.pointLight )
		{
			light->lightShader = tr.defaultPointLight;
		}
		else
		{
			light->lightShader = tr.defaultProjectedLight;
		}
	}

	// get the falloff image
	light->falloffImage = light->lightShader->LightFalloffImage();

	if( light->falloffImage == NULL )
	{
		// use the falloff from the default shader of the correct type
		const idMaterial* defaultShader;

		if( light->parms.pointLight )
		{
			defaultShader = tr.defaultPointLight;

			// Touch the default shader. to make sure it's decl has been parsed ( it might have been purged ).
			declManager->Touch( static_cast< const idDecl*>( defaultShader ) );

			light->falloffImage = defaultShader->LightFalloffImage();

		}
		else
		{
			// projected lights by default don't diminish with distance
			defaultShader = tr.defaultProjectedLight;

			// Touch the light shader. to make sure it's decl has been parsed ( it might have been purged ).
			declManager->Touch( static_cast< const idDecl*>( defaultShader ) );

			light->falloffImage = defaultShader->LightFalloffImage();
		}
	}

	//puncho start - an emitter's volume follows from the lamp, every time the light derives, so a
	// radius set by a script or a snapshot moves the shading and the culling together. Both shapes
	// shade from a box round the bulb, so the pixel shader decodes one light-local position. A spot
	// culls with a frustum whose apex sits behind the bulb, which puts the near plane on the bulb, and
	// shadows with one whose apex is the bulb. A sun is a parallel light and takes the path below.
	// TRACK J ( WP-J26 ): an emitter at emit_texture 2 derives as the texture light it is drawn as, as R_LightUsesEmitterPath says
	if( R_LightUsesEmitterPath( light->parms.emitter ) && light->parms.emitter.shape != EM_SUN )
	{
		const emitterData_t& em = light->parms.emitter;
		const bool isSpot = ( em.shape == EM_SPOT );
		// a script's setRadius 0 must not divide by zero below: the range and each radius are at
		// least 1, as the game's parse already makes them ( G0 section 7, RV-C-EI-05 )
		const float range = Max( EM_Range( light->parms.lightRadius ), 1.0f );

		// an omni's light_center moves its bulb; a spot's beam starts at its origin
		idVec3 bulb = light->parms.origin;
		if( !isSpot )
		{
			bulb = light->parms.origin + light->parms.axis * light->parms.lightCenter;
		}

		// a spot's frame is a cube of the range, so the length of the decoded position is the
		// distance from the bulb in units of the range
		const idVec3& radius = light->parms.lightRadius;
		const idVec3 boxRadius = isSpot ? idVec3( range, range, range ) : idVec3( Max( radius.x, 1.0f ), Max( radius.y, 1.0f ), Max( radius.z, 1.0f ) );

		idRenderMatrix boxProject;
		boxProject.Zero();
		boxProject[0][0] = 0.5f / boxRadius[0];
		boxProject[1][1] = 0.5f / boxRadius[1];
		boxProject[2][2] = 0.5f / boxRadius[2];
		boxProject[0][3] = 0.5f;
		boxProject[1][3] = 0.5f;
		boxProject[2][3] = 0.5f;
		boxProject[3][3] = 1.0f;

		// old style light projection with Z and W flipped; a box has no ( zNear + zFar ) divide
		for( int i = 0; i < 4; i++ )
		{
			light->lightProject[0][i] = boxProject[0][i];
			light->lightProject[1][i] = boxProject[1][i];
			light->lightProject[2][i] = boxProject[3][i];
			light->lightProject[3][i] = boxProject[2][i];
		}

		float lightTransform[16];
		R_AxisToModelMatrix( light->parms.axis, bulb, lightTransform );
		for( int i = 0; i < 4; i++ )
		{
			idPlane temp = light->lightProject[i];
			R_LocalPlaneToGlobal( lightTransform, temp, light->lightProject[i] );
		}

		light->globalLightOrigin = bulb;

		// culling volume: the omni's box, or the spot frustum from an apex pulled back by b along the
		// beam; with zNear = b the near plane lies on the bulb and the far plane at the range
		idRenderMatrix cullProject = boxProject;
		idVec3 cullApex = bulb;
		float pullBack = 0.0f;
		if( isSpot )
		{
			pullBack = Max( 8.0f, range / 512.0f );
			cullApex = light->parms.origin - light->parms.axis[0] * pullBack;
			R_ComputeSpotProjectionFromVectors(
				idVec3( range + pullBack, 0.0f, 0.0f ),
				idVec3( 0.0f, -range * em.tanHalfH, 0.0f ),
				idVec3( 0.0f, 0.0f, range * em.tanHalfV ),
				idVec3( pullBack, 0.0f, 0.0f ),
				idVec3( range, 0.0f, 0.0f ),
				cullProject );
		}

		idRenderMatrix cullMatrix;
		idRenderMatrix::CreateFromOriginAxis( cullApex, light->parms.axis, cullMatrix );

		idRenderMatrix inverseCullMatrix = renderMatrix_identity;
		if( !idRenderMatrix::Inverse( cullMatrix, inverseCullMatrix ) )
		{
			idLib::Warning( "emitter lightMatrix invert failed" );
			idRenderMatrix::CreateFromOriginAxis( cullApex, mat3_identity, cullMatrix );
			idRenderMatrix::Inverse( cullMatrix, inverseCullMatrix );
		}

		idRenderMatrix::Multiply( cullProject, inverseCullMatrix, light->baseLightProject );

		// shadow projection: the shadow map must see from the bulb, which the culling apex is not. Its
		// inverse frame comes from the apex's, so a spot runs two general inverses, as a texture spot
		// does ( G0 section 7, EC-02 )
		if( isSpot )
		{
			R_EmitterSpotShadowProject( em, range, pullBack, inverseCullMatrix, light->emitterShadowProject );
		}

		if( !idRenderMatrix::Inverse( light->baseLightProject, light->inverseBaseLightProject ) )
		{
			idLib::Warning( "baseLightProject invert failed" );
			light->inverseBaseLightProject = renderMatrix_identity;
		}

		idRenderMatrix::ProjectedBounds( light->globalLightBounds, light->inverseBaseLightProject, bounds_zeroOneCube, false );
		if( isSpot && r_emitterTightSpotBounds.GetBool() && r_showEmitters.GetInteger() == 0 )
		{
			idBounds tightLocalBounds;
			if( R_ComputeTightEmitterSpotLocalBounds( light, tightLocalBounds ) )
			{
				idRenderMatrix lightToWorld;
				idRenderMatrix::CreateFromOriginAxis( light->parms.origin, light->parms.axis, lightToWorld );
				idBounds tightWorldBounds;
				idRenderMatrix::ProjectedBounds( tightWorldBounds, lightToWorld, tightLocalBounds, false );
				light->globalLightBounds.IntersectSelf( tightWorldBounds );
			}
		}
		return;
	}
	//puncho end

	// ------------------------------------
	// compute the light projection matrix
	// ------------------------------------

	idRenderMatrix localProject;
	float zScale = 1.0f;
	if( light->parms.parallel )
	{
		zScale = R_ComputeParallelLightProjectionMatrix( light, localProject );
	}
	else if( light->parms.pointLight )
	{
		zScale = R_ComputePointLightProjectionMatrix( light, localProject );
	}
	else
	{
		zScale = R_ComputeSpotLightProjectionMatrix( light, localProject );
	}

	// set the old style light projection where Z and W are flipped and
	// for projected lights lightProject[3] is divided by ( zNear + zFar )
	light->lightProject[0][0] = localProject[0][0];
	light->lightProject[0][1] = localProject[0][1];
	light->lightProject[0][2] = localProject[0][2];
	light->lightProject[0][3] = localProject[0][3];

	light->lightProject[1][0] = localProject[1][0];
	light->lightProject[1][1] = localProject[1][1];
	light->lightProject[1][2] = localProject[1][2];
	light->lightProject[1][3] = localProject[1][3];

	light->lightProject[2][0] = localProject[3][0];
	light->lightProject[2][1] = localProject[3][1];
	light->lightProject[2][2] = localProject[3][2];
	light->lightProject[2][3] = localProject[3][3];

	light->lightProject[3][0] = localProject[2][0] * zScale;
	light->lightProject[3][1] = localProject[2][1] * zScale;
	light->lightProject[3][2] = localProject[2][2] * zScale;
	light->lightProject[3][3] = localProject[2][3] * zScale;

	// transform the lightProject
	float lightTransform[16];
	R_AxisToModelMatrix( light->parms.axis, light->parms.origin, lightTransform );
	for( int i = 0; i < 4; i++ )
	{
		idPlane temp = light->lightProject[i];
		R_LocalPlaneToGlobal( lightTransform, temp, light->lightProject[i] );
	}

	// adjust global light origin for off center projections and parallel projections
	// we are just faking parallel by making it a very far off center for now
	if( light->parms.parallel )
	{
		idVec3 dir = light->parms.lightCenter;
		if( dir.Normalize() == 0.0f )
		{
			// make point straight up if not specified
			dir[2] = 1.0f;
		}
		// PARALLEL_LIGHT_FAKE_DISTANCE and why 1e9: see RenderWorld.h
		light->globalLightOrigin = light->parms.origin + dir * PARALLEL_LIGHT_FAKE_DISTANCE;
	}
	else
	{
		light->globalLightOrigin = light->parms.origin + light->parms.axis * light->parms.lightCenter;
	}

	// Rotate and translate the light projection by the light matrix.
	// 99% of lights remain axis aligned in world space.
	idRenderMatrix lightMatrix;
	idRenderMatrix::CreateFromOriginAxis( light->parms.origin, light->parms.axis, lightMatrix );

	idRenderMatrix inverseLightMatrix;
	if( !idRenderMatrix::Inverse( lightMatrix, inverseLightMatrix ) )
	{
		idLib::Warning( "lightMatrix invert failed" );
	}

	// 'baseLightProject' goes from global space -> light local space -> light projective space
	idRenderMatrix::Multiply( localProject, inverseLightMatrix, light->baseLightProject );

	// Invert the light projection so we can deform zero-to-one cubes into
	// the light model and calculate global bounds.
	if( !idRenderMatrix::Inverse( light->baseLightProject, light->inverseBaseLightProject ) )
	{
		idLib::Warning( "baseLightProject invert failed" );
	}

	// calculate the global light bounds by inverse projecting the zero to one cube with the 'inverseBaseLightProject'
	idRenderMatrix::ProjectedBounds( light->globalLightBounds, light->inverseBaseLightProject, bounds_zeroOneCube, false );
}

/*
====================
R_FreeLightDefDerivedData

Frees all references and lit surfaces from the light
====================
*/
void R_FreeLightDefDerivedData( idRenderLightLocal* ldef )
{
	// remove any portal fog references
	for( doublePortal_t* dp = ldef->foggedPortals; dp != NULL; dp = dp->nextFoggedPortal )
	{
		dp->fogLight = NULL;
	}

	// free all the interactions
	while( ldef->firstInteraction != NULL )
	{
		ldef->firstInteraction->UnlinkAndFree();
	}

	// free all the references to the light
	areaReference_t* nextRef = NULL;
	for( areaReference_t* lref = ldef->references; lref != NULL; lref = nextRef )
	{
		nextRef = lref->ownerNext;

		// unlink from the area
		lref->areaNext->areaPrev = lref->areaPrev;
		lref->areaPrev->areaNext = lref->areaNext;

		// put it back on the free list for reuse
		ldef->world->areaReferenceAllocator.Free( lref );
	}
	ldef->references = NULL;
}

// RB begin
void R_RenderLightFrustum( const renderLight_t& renderLight, idPlane lightFrustum[6] )
{
	idRenderLightLocal	fakeLight;

	fakeLight.parms = renderLight;

	R_DeriveLightData( &fakeLight );

	idRenderMatrix::GetFrustumPlanes( lightFrustum, fakeLight.baseLightProject, true, true );

	// the DOOM 3 frustum planes point outside the frustum
	for( int i = 0; i < 6; i++ )
	{
		lightFrustum[i] = -lightFrustum[i];
	}
}



/*
=====================
R_PolytopeSurface

Generate vertexes and indexes for a polytope, and optionally returns the polygon windings.
The positive sides of the planes will be visible.
=====================
*/
srfTriangles_t* R_PolytopeSurface( int numPlanes, const idPlane* planes, idWinding** windings )
{
	int i, j;
	srfTriangles_t* tri;

	const int MAX_POLYTOPE_PLANES = 6;

	idFixedWinding planeWindings[MAX_POLYTOPE_PLANES];
	int numVerts, numIndexes;

	if( numPlanes > MAX_POLYTOPE_PLANES )
	{
		common->Error( "R_PolytopeSurface: more than %d planes", MAX_POLYTOPE_PLANES );
	}

	numVerts = 0;
	numIndexes = 0;
	for( i = 0; i < numPlanes; i++ )
	{
		const idPlane& plane = planes[i];
		idFixedWinding& w = planeWindings[i];

		w.BaseForPlane( plane );
		for( j = 0; j < numPlanes; j++ )
		{
			const idPlane& plane2 = planes[j];
			if( j == i )
			{
				continue;
			}
			if( !w.ClipInPlace( -plane2, ON_EPSILON ) )
			{
				break;
			}
		}
		if( w.GetNumPoints() <= 2 )
		{
			continue;
		}
		numVerts += w.GetNumPoints();
		numIndexes += ( w.GetNumPoints() - 2 ) * 3;
	}

	// allocate the surface
	tri = R_AllocStaticTriSurf();
	R_AllocStaticTriSurfVerts( tri, numVerts );
	R_AllocStaticTriSurfIndexes( tri, numIndexes );

	// copy the data from the windings
	for( i = 0; i < numPlanes; i++ )
	{
		idFixedWinding& w = planeWindings[i];
		if( !w.GetNumPoints() )
		{
			continue;
		}
		for( j = 0 ; j < w.GetNumPoints() ; j++ )
		{
			tri->verts[tri->numVerts + j ].Clear();
			tri->verts[tri->numVerts + j ].xyz = w[j].ToVec3();
		}

		for( j = 1 ; j < w.GetNumPoints() - 1 ; j++ )
		{
			tri->indexes[ tri->numIndexes + 0 ] = tri->numVerts;
			tri->indexes[ tri->numIndexes + 1 ] = tri->numVerts + j;
			tri->indexes[ tri->numIndexes + 2 ] = tri->numVerts + j + 1;
			tri->numIndexes += 3;
		}
		tri->numVerts += w.GetNumPoints();

		// optionally save the winding
		if( windings )
		{
			windings[i] = new idWinding( w.GetNumPoints() );
			*windings[i] = w;
		}
	}

	R_BoundTriSurf( tri );

	return tri;
}
// RB end

/*
===============
WindingCompletelyInsideLight
===============
*/
static bool WindingCompletelyInsideLight( const idWinding* w, const idRenderLightLocal* ldef )
{
	for( int i = 0; i < w->GetNumPoints(); i++ )
	{
		if( idRenderMatrix::CullPointToMVP( ldef->baseLightProject, ( *w )[i].ToVec3(), true ) )
		{
			return false;
		}
	}
	return true;
}

/*
======================
R_CreateLightDefFogPortals

When a fog light is created or moved, see if it completely
encloses any portals, which may allow them to be fogged closed.
======================
*/
static void R_CreateLightDefFogPortals( idRenderLightLocal* ldef )
{
	ldef->foggedPortals = NULL;

	if( !ldef->lightShader->IsFogLight() )
	{
		return;
	}

	// some fog lights will explicitly disallow portal fogging
	if( ldef->lightShader->TestMaterialFlag( MF_NOPORTALFOG ) )
	{
		return;
	}

	for( areaReference_t* lref = ldef->references; lref != NULL; lref = lref->ownerNext )
	{
		// check all the models in this area
		portalArea_t* area = lref->area;

		for( portal_t* prt = area->portals; prt != NULL; prt = prt->next )
		{
			doublePortal_t* dp = prt->doublePortal;

			// we only handle a single fog volume covering a portal
			// this will never cause incorrect drawing, but it may
			// fail to cull a portal
			if( dp->fogLight )
			{
				continue;
			}

			if( WindingCompletelyInsideLight( prt->w, ldef ) )
			{
				dp->fogLight = ldef;
				dp->nextFoggedPortal = ldef->foggedPortals;
				ldef->foggedPortals = dp;
			}
		}
	}
}

/*
=================
R_CreateLightRefs
=================
*/
void R_CreateLightRefs( idRenderLightLocal* light )
{
	// derive light data
	R_DeriveLightData( light );

	// determine the areaNum for the light origin, which may let us
	// cull the light if it is behind a closed door
	// it is debatable if we want to use the entity origin or the center offset origin,
	// but we definitely don't want to use a parallel offset origin
	if( light->parms.parallel )
	{
		// the sun reaches every area its volume touches, not only those connected to the
		// sun entity's area, so -1 ( outside the world ) turns off the connected-area culls
		light->areaNum = -1;
	}
	else
	{
		light->areaNum = light->world->PointInArea( light->globalLightOrigin );
		if( light->areaNum == -1 )
		{
			light->areaNum = light->world->PointInArea( light->parms.origin );
		}
	}

	// bump the view count so we can tell if an
	// area already has a reference
	tr.viewCount++;

	// if we have a prelight model that includes all the shadows for the major world occluders,
	// we can limit the area references to those visible through the portals from the light center.
	// We can't do this in the normal case, because shadows are cast from back facing triangles, which
	// may be in areas not directly visible to the light projection center.
	/*
	if( light->parms.prelightModel != NULL && r_useLightPortalFlow.GetBool() && light->lightShader->LightCastsShadows() )
	{
		light->world->FlowLightThroughPortals( light );
	}
	else
	*/
	{
		// push the light frustum down the BSP tree into areas
		light->world->PushFrustumIntoTree( NULL, light, light->inverseBaseLightProject, bounds_zeroOneCube );
	}

	R_CreateLightDefFogPortals( light );
}

/*
========================
idRenderWorldLocal::LoadSHProbesFile

lazy, once-per-map parse of <mapbase>.shprobes — the per-probe L2 SH
sidecar written at the end of bakeEnvironmentProbes. Mirrors LoadLightGridFile's
text conventions; no binary cache because ~150 probes x 27 floats parses in
microseconds. Keyed by the map name so re-initing this world for a different
map self-invalidates.
========================
*/
void idRenderWorldLocal::LoadSHProbesFile()
{
	if (shProbesLoadedForMap == mapName)
	{
		return;
	}

	shProbesLoadedForMap = mapName;
	shProbeEntries.Clear();

	idStr fileName = mapName;
	if( idStr::Icmpn( fileName.c_str(), "_bridge/", 8 ) == 0 )
	{
		fileName = fileName.c_str() + 8;
	}
	fileName.StripFileExtension();
	fileName.SetFileExtension("shprobes");

	idLexer src(fileName, LEXFL_NOSTRINGCONCAT | LEXFL_NODOLLARPRECOMPILE);
	if (!src.IsLoaded())
	{
		// no sidecar (pre-Part-3 bake) — probes keep zeroed SH
		return;
	}

	idToken token;

	if (!src.ExpectTokenString("SHPROBES"))
	{
		return;
	}

	// version
	if (!src.ReadToken(&token) || token != "1")
	{
		common->Warning("LoadSHProbesFile: unsupported version '%s' in %s", token.c_str(), fileName.c_str());
		return;
	}

	int numProbes = src.ParseInt();
	if (numProbes < 0 || numProbes > 65536)
	{
		common->Warning("LoadSHProbesFile: bad probe count %i in %s", numProbes, fileName.c_str());
		return;
	}

	shProbeEntries.SetNum(numProbes);

	for (int i = 0; i < numProbes; i++)
	{
		shProbeEntry_t& e = shProbeEntries[i];

		e.areaNum = src.ParseInt();
		src.Parse1DMatrix(3, e.origin.ToFloatPtr());
		src.Parse1DMatrix(27, e.sh[0].ToFloatPtr());		// idVec3[9] is 27 contiguous floats —
		// same trick ParseLightGridPoints uses
	}

	common->Printf("loaded %i SH probe entries from %s\n", numProbes, fileName.c_str());
}

/*
=================================================================================

ENVPROBE DEFS

=================================================================================
*/

void R_DeriveEnvprobeData( RenderEnvprobeLocal* probe )
{
	idScopedLoadSpan probeSpan( SPAN_PROBE_DEFS );
	idStr basename = probe->world->mapName;
	if( idStr::Icmpn( basename.c_str(), "_bridge/", 8 ) == 0 )
	{
		basename = basename.c_str() + 8;
	}
	basename.StripFileExtension();

	idStr fullname;

	// determine the areaNum for the envprobe origin, which may let us
	// cull the envprobe if it is behind a closed door
	int areaNum = probe->world->PointInArea( probe->parms.origin );

	if( areaNum != -1 )
	{
		// HACK: this should be in the gamecode and set by the entity properties
		probe->globalProbeBounds = probe->world->AreaBounds( areaNum );
	}
	else
	{
		probe->globalProbeBounds.Clear();
	}

	// the probe index and entity name are bad indicators to cache the light data
	// use the snapped world position instead
	idVec3 point = probe->parms.origin;
	point.SnapInt();

	probe->world->LoadSHProbesFile();

	int resolvedArea = areaNum;
	bool foundShProbe = false;
	for (int i = 0; i < probe->world->shProbeEntries.Num(); i++)
	{
		const shProbeEntry_t& e = probe->world->shProbeEntries[i];

		if ((probe->world->isExternalBridge || e.areaNum == areaNum) &&
			int(e.origin.x) == int(point.x) &&
			int(e.origin.y) == int(point.y) &&
			int(e.origin.z) == int(point.z))
		{
			for (int j = 0; j < 9; j++)
			{
				probe->shIrradiance[j] = e.sh[j];
			}
			if (probe->world->isExternalBridge)
			{
				resolvedArea = e.areaNum;
			}
			foundShProbe = true;
			break;
		}
	}

	if (probe->world->isExternalBridge && !foundShProbe && !basename.IsEmpty())
	{
		idStr suffix;
		suffix.Format("_envprobe_%i_%i_%i_amb", int(point.x), int(point.y), int(point.z));
		suffix.ReplaceChar('-', '_');
		idFileList* files = fileSystem->ListFiles(va("env/%s", basename.c_str()), "");
		if (files != NULL)
		{
			for (int fi = 0; fi < files->GetNumFiles(); fi++)
			{
				idStr fname = files->GetFile(fi);
				fname.StripFileExtension();
				if (fname.Icmpn("area", 4) == 0 && fname.Find(suffix.c_str(), false) >= 4)
				{
					resolvedArea = atoi(fname.c_str() + 4);
					break;
				}
			}
			fileSystem->FreeFileList(files);
		}
	}

	// load preconvolved cubemaps as mipmap chain packed octahedrons
	fullname.Format( "env/%s/area%i_envprobe_%i_%i_%i_amb", basename.c_str(), resolvedArea, int( point.x ), int( point.y ), int( point.z ) );
	fullname.ReplaceChar( '-', '_' );

	probe->irradianceImage = globalImages->ImageFromFile( fullname, TF_LINEAR, TR_CLAMP, TD_HDR_LIGHTPROBE, CF_2D_PACKED_MIPCHAIN );

	fullname.Format( "env/%s/area%i_envprobe_%i_%i_%i_spec", basename.c_str(), resolvedArea, int( point.x ), int( point.y ), int( point.z ) );
	fullname.ReplaceChar( '-', '_' );

	probe->radianceImage = globalImages->ImageFromFile(fullname, TF_DEFAULT, TR_CLAMP, TD_HDR_LIGHTPROBE, CF_NATIVE_HDR);

	fullname.Format("env/%s/area%i_envprobe_%i_%i_%i_depth", basename.c_str(), resolvedArea, int(point.x), int(point.y), int(point.z));
	fullname.ReplaceChar('-', '_');

	probe->depthImage = globalImages->ImageFromFile(fullname, TF_LINEAR, TR_CLAMP, TD_HDRI, CF_NATIVE_HDR);

	// ------------------------------------
	// compute the probe projection matrix
	// ------------------------------------

	idMat3 axis;
	axis.Identity();

	idRenderMatrix modelRenderMatrix;
	idRenderMatrix::CreateFromOriginAxis( vec3_origin, axis, modelRenderMatrix );

	// render from mins to maxs for debug rendering
	//idRenderMatrix::CreateFromOriginAxis( probe->globalProbeBounds[0], axis, modelRenderMatrix );

	idRenderMatrix inverseModelMatrix;
	if( !idRenderMatrix::Inverse( modelRenderMatrix, inverseModelMatrix ) )
	{
		idLib::Warning( "lightMatrix invert failed" );
	}

	// move local bounds to center
	idBounds localBounds;

#if 0
	idVec3 corners[8];
	probe->globalProbeBounds.ToPoints( corners );

	idVec3 corners2[8];
	for( int i = 0; i < 8; i++ )
	{
		idVec4 p( corners[i].x, corners[i].y, corners[i].z, 1.0f );
		idVec4 o;

		inverseModelMatrix.TransformPoint( p, o );

		corners2[i].Set( o.x, o.y, o.z );
	}

	localBounds.FromPoints( corners2, 8 );
#else
	//idVec3 center = probe->globalProbeBounds.GetCenter();

	// offset it so it sits on 0 0 0
	//center += center;

	localBounds[0] = probe->globalProbeBounds[0] * 2;
	localBounds[1] = probe->globalProbeBounds[1] * 2;

	//idRenderMatrix::CreateFromOriginAxis( -probe->globalProbeBounds[0] * 2, axis, modelRenderMatrix );
#endif

	// calculate the matrix that transforms the unit cube to exactly cover the model in world space
	idRenderMatrix::OffsetScaleForBounds( modelRenderMatrix, localBounds, probe->inverseBaseProbeProject );

	// calculate the global model bounds by inverse projecting the unit cube with the 'inverseBaseModelProject'
	//idRenderMatrix::ProjectedBounds( probe->globalProbeBounds, probe->inverseBaseProbeProject, bounds_unitCube, false );
}

void R_CreateEnvprobeRefs( RenderEnvprobeLocal* probe )
{
	// derive envprobe data
	R_DeriveEnvprobeData( probe );

	// determine the areaNum for the envprobe origin, which may let us
	// cull the envprobe if it is behind a closed door
	probe->areaNum = probe->world->PointInArea( probe->parms.origin );

	// bump the view count so we can tell if an
	// area already has a reference
	tr.viewCount++;

	// push the probe down the BSP tree into areas
	probe->world->PushEnvprobeIntoTree_r( probe, 0 );
}

void R_FreeEnvprobeDefDerivedData( RenderEnvprobeLocal* probe )
{
	// free all the references to the envprobe
	areaReference_t* nextRef = NULL;
	for( areaReference_t* lref = probe->references; lref != NULL; lref = nextRef )
	{
		nextRef = lref->ownerNext;

		// unlink from the area
		lref->areaNext->areaPrev = lref->areaPrev;
		lref->areaPrev->areaNext = lref->areaNext;

		// put it back on the free list for reuse
		probe->world->areaReferenceAllocator.Free( lref );
	}
	probe->references = NULL;
}

/*
=================================================================================

WORLD MODEL & LIGHT DEFS

=================================================================================
*/

/*
===================
R_FreeDerivedData

ReloadModels and RegenerateWorld call this
===================
*/
void R_FreeDerivedData()
{
	// ---- TRACK S: this free reaches no notify call ----
	R_ShadowCacheInvalidateAll();
	// ---- END TRACK S ----
	R_TraceSkinCache_PurgeAll();
	for( int j = 0; j < tr.worlds.Num(); j++ )
	{
		idRenderWorldLocal* rw = tr.worlds[j];

		for( int i = 0; i < rw->entityDefs.Num(); i++ )
		{
			idRenderEntityLocal* def = rw->entityDefs[i];
			if( def == NULL )
			{
				continue;
			}
			R_FreeEntityDefDerivedData( def, false, false );
		}

		for( int i = 0; i < rw->lightDefs.Num(); i++ )
		{
			idRenderLightLocal* light = rw->lightDefs[i];
			if( light == NULL )
			{
				continue;
			}
			R_FreeLightDefDerivedData( light );
		}

		// RB begin
		for( int i = 0; i < rw->envprobeDefs.Num(); i++ )
		{
			RenderEnvprobeLocal* probe = rw->envprobeDefs[i];
			if( probe == NULL )
			{
				continue;
			}
			R_FreeEnvprobeDefDerivedData( probe );
		}
		// RB end
	}
}

/*
===================
R_CheckForEntityDefsUsingModel
===================
*/
void R_CheckForEntityDefsUsingModel( idRenderModel* model )
{
	R_TraceSkinCache_PurgeModel( model );
	// ---- TRACK S: this free reaches no notify call ----
	//puncho - H7: the whole cache used to be thrown away for any entity on this model, even one that could
	// never have been in a static map ( no shadow, skinned, or H7-flagged ). Collect whether at least one
	// of them could have lived there, and invalidate once after the loops
	bool invalidateShadowCache = false;
	// ---- END TRACK S ----

	for( int j = 0; j < tr.worlds.Num(); j++ )
	{
		idRenderWorldLocal* rw = tr.worlds[j];

		for( int i = 0; i < rw->entityDefs.Num(); i++ )
		{
			idRenderEntityLocal*	 def = rw->entityDefs[i];
			if( !def )
			{
				continue;
			}
			if( def->parms.hModel == model )
			{
				//assert( 0 );
				// this should never happen but Radiant messes it up all the time so just free the derived data
				// the model is still alive here ( the caller deletes it after this call ), so the cacheable test
				// may ask it. A callback entity is included: it may have been drawn into a map before it gained
				// the callback
				if( !def->parms.noShadow && def->parms.joints == NULL &&
					( def->parms.entityFlags & ( RE_FLAG_NO_STATIC_SHADOW_CACHE | RE_FLAG_GPU_CLOTH | RE_FLAG_DEBRIS_PIECE ) ) == 0 &&
					( def->parms.callback != NULL || R_ShadowCacheEntityCacheable( def ) ) )
				{
					invalidateShadowCache = true;
				}
				R_FreeEntityDefDerivedData( def, false, false );
			}
		}
	}

	if( invalidateShadowCache )
	{
		R_ShadowCacheInvalidateAll();
	}
}

/*
===================
R_ReCreateWorldReferences

ReloadModels and RegenerateWorld call this
===================
*/
void R_ReCreateWorldReferences()
{
	// let the interaction generation code know this
	// shouldn't be optimized for a particular view
	tr.viewDef = NULL;

	for( int j = 0; j < tr.worlds.Num(); j++ )
	{
		idRenderWorldLocal* rw = tr.worlds[j];

		for( int i = 0; i < rw->entityDefs.Num(); i++ )
		{
			idRenderEntityLocal* def = rw->entityDefs[i];
			if( def == NULL )
			{
				continue;
			}
			// the world model entities are put specifically in a single
			// area, instead of just pushing their bounds into the tree
			if( !rw->isExternalBridge && i < rw->numPortalAreas )
			{
				// WP-AD2 (E1): ensure cullHot is live & synced before direct AddEntityRefToArea
				rw->EnsureCullHotCapacity( def->index + 1 );
				rw->SyncEntityCullHot( def );
				rw->AddEntityRefToArea( def, &rw->portalAreas[i] );
			}
			else
			{
				R_CreateEntityRefs( def );
			}
		}

		for( int i = 0; i < rw->lightDefs.Num(); i++ )
		{
			idRenderLightLocal* light = rw->lightDefs[i];
			if( light == NULL )
			{
				continue;
			}
			renderLight_t parms = light->parms;

			light->world->FreeLightDef( i );
			rw->UpdateLightDef( i, &parms );
		}

		// RB begin
		for( int i = 0; i < rw->envprobeDefs.Num(); i++ )
		{
			RenderEnvprobeLocal* probe = rw->envprobeDefs[i];
			if( probe == NULL )
			{
				continue;
			}
			renderEnvironmentProbe_t parms = probe->parms;

			probe->world->FreeEnvprobeDef( i );
			rw->UpdateEnvprobeDef( i, &parms );
		}
		// RB end
	}
}

/*
====================
R_ModulateLights_f

Modifies the shaderParms on all the lights so the level
designers can easily test different color schemes
====================
*/
void R_ModulateLights_f( const idCmdArgs& args )
{
	if( !tr.primaryWorld )
	{
		return;
	}
	if( args.Argc() != 4 )
	{
		common->Printf( "usage: modulateLights <redFloat> <greenFloat> <blueFloat>\n" );
		return;
	}

	float modulate[3];
	for( int i = 0; i < 3; i++ )
	{
		modulate[i] = atof( args.Argv( i + 1 ) );
	}

	int count = 0;
	for( int i = 0; i < tr.primaryWorld->lightDefs.Num(); i++ )
	{
		idRenderLightLocal* light = tr.primaryWorld->lightDefs[i];
		if( light != NULL )
		{
			count++;
			for( int j = 0; j < 3; j++ )
			{
				light->parms.shaderParms[j] *= modulate[j];
			}
		}
	}
	common->Printf( "modulated %i lights\n", count );
}
