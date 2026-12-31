/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2024 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel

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
#include "Model_local.h"
#include "VolumetricFog.h"
#include "tr_frontend_addmodels_local.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
extern idCVar r_skinCompute;

/*
===================
R_SetupDrawSurfShader
===================
*/
void R_SetupDrawSurfShader( drawSurf_t* drawSurf, const idMaterial* shader, const renderEntity_t* renderEntity, const emissivePanel_t* emissivePanel )
{
	drawSurf->material = shader;
	drawSurf->sort = shader->GetSort();

	// process the shader expressions for conditionals / color / texcoords
	const float*	constRegs = shader->ConstantRegisters();
	if( likely( constRegs != NULL ) )
	{
		// shader only uses constant values
		drawSurf->shaderRegisters = constRegs;
	}
	else
	{
		// by default evaluate with the entityDef's shader parms
		const float* shaderParms = renderEntity->shaderParms;

		// a reference shader will take the calculated stage color value from another shader
		// and use that for the parm0-parm3 of the current shader, which allows a stage of
		// a light model and light flares to pick up different flashing tables from
		// different light shaders
		float generatedShaderParms[MAX_ENTITY_SHADER_PARMS];
		if( unlikely( renderEntity->referenceShader != NULL ) )
		{
			// evaluate the reference shader to find our shader parms
			float refRegs[MAX_EXPRESSION_REGISTERS];
			renderEntity->referenceShader->EvaluateRegisters( refRegs, renderEntity->shaderParms,
					tr.viewDef->renderView.shaderParms,
					tr.viewDef->renderView.time[renderEntity->timeGroup] * 0.001f, renderEntity->referenceSound );

			const shaderStage_t* pStage = renderEntity->referenceShader->GetStage( 0 );

			memcpy( generatedShaderParms, renderEntity->shaderParms, sizeof( generatedShaderParms ) );
			generatedShaderParms[0] = refRegs[ pStage->color.registers[0] ];
			generatedShaderParms[1] = refRegs[ pStage->color.registers[1] ];
			generatedShaderParms[2] = refRegs[ pStage->color.registers[2] ];

			shaderParms = generatedShaderParms;
		}
		if( unlikely( emissivePanel != NULL ) )
		{
			if( shaderParms != generatedShaderParms )
			{
				memcpy( generatedShaderParms, renderEntity->shaderParms, sizeof( generatedShaderParms ) );
			}
			generatedShaderParms[0] = emissivePanel->color.x;
			generatedShaderParms[1] = emissivePanel->color.y;
			generatedShaderParms[2] = emissivePanel->color.z;
			generatedShaderParms[SHADERPARM_EMISSIVE_SCALE] = emissivePanel->scale - 1.0f;
			generatedShaderParms[SHADERPARM_EMISSIVE_BAKE] = emissivePanel->bake - 1.0f;
			shaderParms = generatedShaderParms;
		}

		// allocate frame memory for the shader register values
		float* regs = ( float* )R_FrameAlloc( shader->GetNumRegisters() * sizeof( float ), FRAME_ALLOC_SHADER_REGISTER );
		drawSurf->shaderRegisters = regs;

		// process the shader expressions for conditionals / color / texcoords
		shader->EvaluateRegisters( regs, shaderParms, tr.viewDef->renderView.shaderParms,
								   tr.viewDef->renderView.time[renderEntity->timeGroup] * 0.001f, renderEntity->referenceSound );
	}
}

/*
===================
R_SetupDrawSurfJoints
===================
*/
bool R_SetupDrawSurfJoints( drawSurf_t* drawSurf, const srfTriangles_t* tri, const idMaterial* shader, nvrhi::ICommandList* commandList )
{
	// RB: added check wether GPU skinning is available at all
	if( tri->staticModelWithJoints == NULL || !r_useGPUSkinning.GetBool() )
	{
		drawSurf->jointCache = 0;
		return true;
	}
	// RB end

	idRenderModelStatic* model = tri->staticModelWithJoints;
	assert( model->jointsInverted != NULL );

	if( !vertexCache.CacheIsCurrent( model->jointsInvertedBuffer ) )
	{
		const vertCacheHandle_t handle = vertexCache.TryAllocJoint( model->jointsInverted, model->numInvertedJoints, sizeof( idJointMat ), commandList );
		if( handle == 0 )
		{
			static std::atomic<int> lastWarnFrame( -1000 );
			const int curFrame = tr.frameCount;
			int prevWarn = lastWarnFrame.load( std::memory_order_relaxed );
			if( ( curFrame - prevWarn >= 120 || curFrame < prevWarn ) && lastWarnFrame.compare_exchange_strong( prevWarn, curFrame, std::memory_order_relaxed ) )
			{
				idLib::Warning( "R_SetupDrawSurfJoints: out of per-frame joint buffer cache (%d joints)", model->numInvertedJoints );
			}
			model->jointsInvertedBuffer = 0;
			drawSurf->jointCache = 0;
			return false;
		}
		model->jointsInvertedBuffer = handle;
	}
	drawSurf->jointCache = model->jointsInvertedBuffer;
	return true;
}

/*
===================
R_TrackSkinnedMotionHistory

Track A.5 (Phase 2): advance on-demand heap joint history at most once per entityDef
per main-view frame and upload previous-frame joints only when joints actually changed.
===================
*/
static void R_TrackSkinnedMotionHistory( idRenderEntityLocal* entityDef, viewEntity_t* vEntity, const viewDef_t* viewDef,
		const idRenderModelStatic* model, vertCacheHandle_t currJointCache )
{
	if( entityDef == NULL || vEntity == NULL || viewDef == NULL || model == NULL || currJointCache == 0 )
	{
		return;
	}
	const int jointCount = model->numInvertedJoints;
	if( model->jointsInverted == NULL || jointCount <= 0 )
	{
		return;
	}
	const int frameCount = viewDef->taaFrameCount;
	const size_t jointBytes = ( size_t )jointCount * sizeof( idJointMat );
	const uint64 curPose = R_ReadEntityPoseVersion( &entityDef->parms );
	bool poseUnchangedFromPrev = false;

	if( entityDef->stagedJointFrame != frameCount )
	{
		// WP-F1: fast-path skip memcpy/memcmp when curPose matches last frame's stagedJoints on the same model
		if( entityDef->stagedJoints != NULL && entityDef->stagedJointFrame == ( frameCount - 1 ) &&
			entityDef->stagedJointCount == jointCount && entityDef->stagedJointsModel == model &&
			curPose != 0 && curPose == entityDef->stagedJointsPoseVersion )
		{
			entityDef->prevJointFrame = entityDef->stagedJointFrame;
			entityDef->prevJointCount = entityDef->stagedJointCount;
			entityDef->prevJointsPoseVersion = entityDef->stagedJointsPoseVersion;
			entityDef->stagedJointFrame = frameCount;
			poseUnchangedFromPrev = true;
		}
		else
		{
			if( entityDef->stagedJoints != NULL && entityDef->stagedJointFrame == ( frameCount - 1 ) && entityDef->stagedJointCount == jointCount )
			{
				idJointMat* tmpPtr = entityDef->prevJoints;
				entityDef->prevJoints = entityDef->stagedJoints;
				entityDef->stagedJoints = tmpPtr;

				const int tmpCap = entityDef->prevJointCap;
				entityDef->prevJointCap = entityDef->stagedJointCap;
				entityDef->stagedJointCap = tmpCap;

				entityDef->prevJointFrame = entityDef->stagedJointFrame;
				entityDef->prevJointCount = entityDef->stagedJointCount;
				entityDef->prevJointsPoseVersion = entityDef->stagedJointsPoseVersion;
			}
			else
			{
				entityDef->prevJointFrame = -1;
				entityDef->prevJointCount = 0;
				entityDef->prevJointsPoseVersion = 0;
			}

			if( entityDef->stagedJointCap < jointCount )
			{
				if( entityDef->stagedJoints != NULL )
				{
					Mem_Free( entityDef->stagedJoints );
					entityDef->stagedJoints = NULL;
					entityDef->stagedJointCap = 0;
				}
				entityDef->stagedJoints = ( idJointMat* )Mem_Alloc16( jointBytes, TAG_JOINTMAT );
				entityDef->stagedJointCap = ( entityDef->stagedJoints != NULL ) ? jointCount : 0;
			}
			if( entityDef->stagedJoints != NULL && entityDef->stagedJointCap >= jointCount )
			{
				memcpy( entityDef->stagedJoints, model->jointsInverted, jointBytes );
				entityDef->stagedJointCount = jointCount;
				entityDef->stagedJointFrame = frameCount;
				entityDef->stagedJointsPoseVersion = curPose;
				entityDef->stagedJointsModel = model;
			}
			else
			{
				entityDef->stagedJointCount = 0;
				entityDef->stagedJointFrame = -1;
				entityDef->stagedJointsPoseVersion = 0;
				entityDef->stagedJointsModel = NULL;
			}
		}
	}
	else if( entityDef->stagedJoints != NULL && entityDef->stagedJointCount == jointCount && entityDef->stagedJointsModel == model &&
			 curPose != 0 && curPose == entityDef->stagedJointsPoseVersion &&
			 entityDef->prevJointFrame == ( frameCount - 1 ) && entityDef->prevJointCount == jointCount &&
			 entityDef->prevJointsPoseVersion == curPose )
	{
		poseUnchangedFromPrev = true;
	}

	if( poseUnchangedFromPrev )
	{
		if( vEntity->rigidMotionChanged )
		{
			vEntity->prevJointCache = currJointCache;
			vEntity->skinMotionChanged = true;
		}
	}
	else if( entityDef->prevJointFrame == ( frameCount - 1 ) && entityDef->prevJointCount == jointCount && entityDef->prevJoints != NULL )
	{
		if( memcmp( entityDef->prevJoints, model->jointsInverted, jointBytes ) != 0 )
		{
			const int64 alloced = vertexCache.frameData[vertexCache.listNum].jointBuffer.GetAllocedSize();
			const int64 reserve = Max<int64>( 262144, alloced / 4 );
			vEntity->prevJointCache = vertexCache.TryAllocJoint( entityDef->prevJoints, entityDef->prevJointCount, sizeof( idJointMat ), NULL, reserve );
			if( vEntity->prevJointCache != 0 )
			{
				vEntity->skinMotionChanged = true;
			}
		}
		else if( vEntity->rigidMotionChanged )
		{
			vEntity->prevJointCache = currJointCache;
			vEntity->skinMotionChanged = true;
		}
	}
}

/*
===================
R_GrowContactedLights

Track F ( F1 ): an entity that touches more lights than its two arrays hold moves both to frame memory at twice
the size. Only such an entity pays; the arrays of every other stay on the stack of R_AddSingleModel.
===================
*/
static void R_GrowContactedLights( viewLight_t**& contactedLights, idInteraction**& staticInteractions, int& maxContactedLights )
{
	const int grown = maxContactedLights * 2;
	viewLight_t** lights = ( viewLight_t** )R_FrameAlloc( grown * sizeof( viewLight_t* ), FRAME_ALLOC_UNKNOWN );
	idInteraction** interactions = ( idInteraction** )R_FrameAlloc( grown * sizeof( idInteraction* ), FRAME_ALLOC_UNKNOWN );
	memcpy( lights, contactedLights, maxContactedLights * sizeof( viewLight_t* ) );
	memcpy( interactions, staticInteractions, maxContactedLights * sizeof( idInteraction* ) );
	contactedLights = lights;
	staticInteractions = interactions;
	maxContactedLights = grown;
}

// ---- TRACK F: the lights of one surface ( F7, row 197 ( b ) ) ----
/*
===================
R_SurfLightSlot

Track F ( F7 ): the place in the entity's contacted lights of the light lightIndex, or -1 when the view has not
brought it to this entity. slots holds ( light index << 32 ) | place for every contacted light with a live static
interaction, sorted.
===================
*/
static int R_SurfLightSlot( const uint64* slots, int numSlots, int lightIndex )
{
	int lo = 0;
	int hi = numSlots - 1;
	while( lo <= hi )
	{
		const int mid = ( lo + hi ) >> 1;
		const int midLight = ( int )( slots[mid] >> 32 );
		if( midLight < lightIndex )
		{
			lo = mid + 1;
		}
		else if( midLight > lightIndex )
		{
			hi = mid - 1;
		}
		else
		{
			return ( int )( uint32 )slots[mid];
		}
	}
	return -1;
}

class idSort_SurfLightSlots : public idSort_Quick< uint64, idSort_SurfLightSlots >
{
public:
	int Compare( const uint64& a, const uint64& b ) const
	{
		return ( a < b ) ? -1 : ( ( a > b ) ? 1 : 0 );
	}
};
// ---- END TRACK F ----

// ---- TRACK T ( WP-T2 ) ----
/*
===================
R_SoftParticleCullNearIndexes

A .prt snapshot is built once per frame by the first view that reaches it, and every later view of the frame
draws the very same vertices ( R_EntityDefDynamicModel hands back the cached model while
def->dynamicModelFrameCount == tr.frameCount ). So the near-camera cull must not touch the snapshot: it drops
whole quads from THIS view's index list instead. Model_prt lays a particle system out as vertices 4q..4q+3
with indexes 6q..6q+5, so the kept quads' six indexes are copied, in order, into this frame's index memory.
When nothing goes the surface keeps its own cached index list; when everything goes it is left with no indexes,
which DrawShaderPasses skips. Returns the number of culled quads.
===================
*/
static int R_SoftParticleCullNearIndexes( drawSurf_t* ds, const srfTriangles_t* tri, float baseDepth, const idVec3& localForward, float threshold )
{
	if( ( tri->numVerts & 3 ) != 0 || tri->numIndexes != ( tri->numVerts >> 2 ) * 6 )
	{
		return 0;	// not the plain quad layout Model_prt builds; draw it whole
	}
	// Early out on the surface's bounds: no point of it is nearer than the bounds' corner nearest along the view's
	// forward axis, and a surface that starts beyond the threshold keeps every quad. This is the common case for every
	// emitter that is not at the eye, and it costs three multiplies
	if( tri->bounds.IsCleared() )
	{
		return 0;
	}
	float nearestDepth = baseDepth;
	for( int i = 0; i < 3; i++ )
	{
		nearestDepth += Min( tri->bounds[0][i] * localForward[i], tri->bounds[1][i] * localForward[i] );
	}
	if( nearestDepth > threshold )
	{
		return 0;
	}
	const int numQuads = tri->numVerts >> 2;

	int culledQuads = 0;
	for( int q = 0; q < numQuads; q++ )
	{
		if( R_SoftParticleQuadInZeroZone( tri->verts + q * 4, baseDepth, localForward, threshold ) )
		{
			culledQuads++;
		}
	}
	if( culledQuads == 0 )
	{
		return 0;	// nothing goes, so no index block and no index copy
	}

	const int keptQuads = numQuads - culledQuads;
	if( keptQuads == 0 )
	{
		ds->numIndexes = 0;		// "some deforms may disable themselves by setting numIndexes = 0"
		return culledQuads;
	}

	// The kept indexes go straight into this frame's index memory: reserve the block with a NULL source ( which
	// uploads nothing and leaves the block mapped, as idGuiModel::BeginFrame does ) and write it through the map.
	// A private scratch array would be read past its end: idIndexBuffer::Update copies the length rounded up to 16
	// bytes ( idBufferObject::UpdateSpan ), so keptQuads * 6 indexes is up to 14 bytes too few
	const vertCacheHandle_t handle = vertexCache.AllocIndex( NULL, keptQuads * 6 );
	triIndex_t* dst = ( triIndex_t* )vertexCache.MappedIndexBuffer( handle );
	int kept = 0;
	for( int q = 0; q < numQuads; q++ )
	{
		if( R_SoftParticleQuadInZeroZone( tri->verts + q * 4, baseDepth, localForward, threshold ) )
		{
			continue;
		}
		memcpy( dst + kept * 6, tri->indexes + q * 6, 6 * sizeof( triIndex_t ) );
		kept++;
	}

	ds->indexCache = handle;
	ds->numIndexes = keptQuads * 6;
	return culledQuads;
}
// ---- END TRACK T ----

static bool R_ModelHasShadowProxy( const idRenderModel* m, const renderEntity_t* renderEntity, const idMaterial* globalMaterial )
{
	if( m == NULL )
	{
		return false;
	}
	if( globalMaterial != NULL )
	{
		if( !globalMaterial->IsShadowProxy() )
		{
			return false;
		}
	}
	else if( renderEntity->customShader != NULL )
	{
		if( !renderEntity->customShader->IsShadowProxy() )
		{
			return false;
		}
	}
	else if( renderEntity->customSkin == NULL && !m->ModelHasShadowProxySurfaces() )
	{
		return false;
	}
	for( int surfaceNum = 0; surfaceNum < m->NumSurfaces(); surfaceNum++ )
	{
		const modelSurface_t* surf = m->Surface( surfaceNum );
		if( surf->geometry == NULL || surf->geometry->numIndexes == 0 )
		{
			continue;
		}
		const idMaterial* s = surf->shader;
		if( s == NULL || ( !s->IsDrawn() && !s->SurfaceCastsShadow() ) )
		{
			continue;
		}
		if( renderEntity->customShader != NULL )
		{
			if( s->Deform() )
			{
				continue;
			}
			s = renderEntity->customShader;
		}
		else if( renderEntity->customSkin != NULL )
		{
			s = renderEntity->customSkin->RemapShaderBySkin( s );
			if( s == NULL || ( !s->IsDrawn() && !s->SurfaceCastsShadow() ) )
			{
				continue;
			}
		}
		if( globalMaterial != NULL )
		{
			s = globalMaterial;
		}
		if( s->IsShadowProxy() )
		{
			return true;
		}
	}
	return false;
}

static ID_INLINE float R_ComputeWindSwayCullPad( const idMaterial* shader, float windIntensity )
{
	if( shader == NULL || !shader->HasWindSway() || windIntensity <= 0.0f )
	{
		return 0.0f;
	}
	const idVec4& wp = shader->GetWindSwayParms();
	// Exact peak displacement upper bounds matching wind_sway.inc.hlsl:
	// Mode 1: trunkWave <= 1.45, branchWave <= 1.35, flutterWave <= 1.0; Mode 2: (wave1 + wave2) * gust <= 1.35.
	const float rawAmp = ( shader->GetWindSwayMode() == 1 )
						 ? ( 1.45f * idMath::Fabs( wp.x ) + 1.35f * idMath::Fabs( wp.y ) + idMath::Fabs( wp.z ) )
						 : ( 1.35f * idMath::Fabs( wp.x ) );
	return rawAmp * windIntensity;
}

float R_ComputeEntityWindSwayPad( const idRenderEntityLocal* entityDef, float windIntensity )
{
	if( entityDef == NULL || windIntensity <= 0.0f || entityDef->parms.joints != NULL )
	{
		return 0.0f;
	}
	const idMaterial* customShader = entityDef->parms.customShader;
	if( customShader != NULL )
	{
		return R_ComputeWindSwayCullPad( customShader, windIntensity );
	}
	const idRenderModel* hModel = entityDef->parms.hModel;
	if( hModel == NULL || hModel->IsDynamicModel() != DM_STATIC )
	{
		return 0.0f;
	}
	float maxPad = 0.0f;
	const int numSurfs = hModel->NumSurfaces();
	for( int s = 0; s < numSurfs; s++ )
	{
		const modelSurface_t* surf = hModel->Surface( s );
		if( surf == NULL || surf->shader == NULL )
		{
			continue;
		}
		const idMaterial* mat = surf->shader;
		if( entityDef->parms.customSkin != NULL )
		{
			mat = entityDef->parms.customSkin->RemapShaderBySkin( mat );
			if( mat == NULL )
			{
				continue;
			}
		}
		const float pad = R_ComputeWindSwayCullPad( mat, windIntensity );
		if( pad > maxPad )
		{
			maxPad = pad;
		}
	}
	return maxPad;
}

static bool R_SurfaceLodVisible( const idMaterial* shader, const srfTriangles_t* tri, const idBounds& entityLocalBounds, const idVec3& localViewOrigin )
{
	if( !shader->IsLOD() )
	{
		return true;
	}
	// ( a copy: tri->bounds is shared by every view and job that draws this model )
	idBounds localBounds = tri->bounds;
	if( tri->staticModelWithJoints || tri->isAutoChunked )
	{
		// skeletal and auto-chunked models share entity reference bounds so LOD switches atomically
		localBounds = entityLocalBounds;
	}
	const float* bounds = localBounds.ToFloatPtr();
	idVec3 nearestPointOnBounds = localViewOrigin;
	nearestPointOnBounds.x = Max( nearestPointOnBounds.x, bounds[0] );
	nearestPointOnBounds.x = Min( nearestPointOnBounds.x, bounds[3] );
	nearestPointOnBounds.y = Max( nearestPointOnBounds.y, bounds[1] );
	nearestPointOnBounds.y = Min( nearestPointOnBounds.y, bounds[4] );
	nearestPointOnBounds.z = Max( nearestPointOnBounds.z, bounds[2] );
	nearestPointOnBounds.z = Min( nearestPointOnBounds.z, bounds[5] );
	const idVec3 delta = nearestPointOnBounds - localViewOrigin;
	const float distance = delta.LengthFast();
	return shader->IsLODVisibleForDistance( distance, r_lodMaterialDistance.GetFloat() );
}

static void R_AccumulateShadowSideStats( const viewDef_t* viewDef, viewEntity_t* vEntity, const viewLight_t* vLight, const srfTriangles_t* tri )
{
	//puncho - occupancy only: never store a mask or change shadow submission.
	if( !viewDef->shadowSideStats || !vLight->pointLight || vLight->parallel )
	{
		return;
	}
	int sideCount = 6;
	const float fov = viewDef->shadowSideFrustumFOV;
	const float* matrix = vEntity->modelMatrixRel;
	bool valid = !viewDef->shadowSidePSX && std::isfinite( fov ) && fov > 0.0f && fov < 180.0f;
	if( valid )
	{
		for( int i = 0; i < 16; i++ )
		{
			valid = valid && std::isfinite( matrix[i] );
		}
		// The bounds transform below is affine, as is the backend's model matrix.
		valid = valid && matrix[3] == 0.0f && matrix[7] == 0.0f && matrix[11] == 0.0f && matrix[15] == 1.0f;
		for( int i = 0; i < 3; i++ )
		{
			valid = valid && std::isfinite( tri->bounds[0][i] ) && std::isfinite( tri->bounds[1][i] ) &&
					std::isfinite( vLight->globalLightOrigin[i] ) && tri->bounds[0][i] <= tri->bounds[1][i];
		}
	}
	if( valid )
	{
		const idMat3 axis( matrix[0], matrix[1], matrix[2], matrix[4], matrix[5], matrix[6], matrix[8], matrix[9], matrix[10] );
		const idVec3 origin( matrix[12], matrix[13], matrix[14] );
		idBounds box;
		box.FromTransformedBounds( tri->bounds, origin, axis );
		box.TranslateSelf( -vLight->globalLightOrigin );
		const idVec3 extent = box[1] - box[0];
		const float margin = 1.0f + 0.01f * Max( extent[0], Max( extent[1], extent[2] ) );
		box.ExpandSelf( margin );
		valid = std::isfinite( margin );
		for( int i = 0; i < 3; i++ )
		{
			valid = valid && std::isfinite( box[0][i] ) && std::isfinite( box[1][i] ) && box[0][i] <= box[1][i];
		}

		// SetupShadowMapMatrices' degree conversion and rounded projection scale.
		// Inverting that scale in double avoids narrowing the backend's side planes.
		const float zNear = 4;
		const float xmax = zNear * tan( fov * idMath::PI / 360.0f );
		const float xmin = -xmax;
		const float width = xmax - xmin;
		const float projectionScale = 2.0f * zNear / width;
		valid = valid && std::isfinite( width ) && width > 0.0f &&
				std::isfinite( projectionScale ) && projectionScale > 0.0f;
		if( valid )
		{
			const double tangent = 1.0 / static_cast<double>( projectionScale );
			sideCount = 0;
			for( int side = 0; side < 6; side++ )
			{
				// SetupShadowMapMatrices, before its OpenGL flip: +X,-X,+Y,-Y,+Z,-Z.
				const int a = side / 2;
				const int b = ( a + 1 ) % 3;
				const int c = ( a + 2 ) % 3;
				const double forward = ( side & 1 ) ? -static_cast<double>( box[0][a] ) : static_cast<double>( box[1][a] );
				const double reach = forward * tangent;
				// Reject only when the entire box is outside one side plane; no near/far rejection.
				if( reach < box[0][b] || reach < -static_cast<double>( box[1][b] ) ||
					reach < box[0][c] || reach < -static_cast<double>( box[1][c] ) )
				{
					continue;
				}
				sideCount++;
			}
			// A narrow/degenerate frustum may leave gaps. Keep uncertainty in the six-side bin.
			if( sideCount == 0 )
			{
				sideCount = 6;
			}
		}
	}
	vEntity->shadowSideHist[sideCount - 1]++;
}

/*
===================
R_AddSingleModel

May be run in parallel.

Here is where dynamic models actually get instantiated, and necessary
interaction surfaces get created. This is all done on a sort-by-model
basis to keep source data in cache (most likely L2) as any interactions
and shadows are generated, since dynamic models will typically be lit by
two or more lights.
===================
*/
template< bool FeCensus >
struct frontendModelJobCensusScope_t
{
	ID_INLINE frontendModelJobCensusScope_t() {}
};

template<>
struct frontendModelJobCensusScope_t< true >
{
	uint64	startTicks;
	uint64	scans;
	uint64	hits;
	uint64	scanTicks;

	ID_INLINE frontendModelJobCensusScope_t() : startTicks( ( uint64 )Sys_GetClockTicks() ), scans( 0 ), hits( 0 ), scanTicks( 0 )
	{
	}

	ID_INLINE ~frontendModelJobCensusScope_t()
	{
		const uint64 endTicks = ( uint64 )Sys_GetClockTicks();
		const uint64 elapsedTicks = ( endTicks > startTicks ) ? ( endTicks - startTicks ) : 0ull;
		R_FrontendCensusAddModelJob( scans, hits, scanTicks, elapsedTicks );
	}
};

#if !defined( ID_RETAIL )
idSysInterlockedInteger r_ad2ContactedVerifyMismatches;
#endif

template< bool FeCensus >
static void R_AddSingleModel_Core( viewEntity_t* vEntity, frontendModelJobCensusScope_t< FeCensus >& feCensus )
{
	( void )feCensus;

	// we will add all interaction surfs here, to be chained to the lights in later serial code
	vEntity->drawSurfs = NULL;
	vEntity->contactedCapHits = 0;
	vEntity->surfLightPairs = 0;		// track F ( F7a )
	vEntity->preSkinEntityKey = 0;
	vEntity->preSkinPoseVersion = 0;
	vEntity->preSkinModelId = 0;
	vEntity->preSkinGeomGen = 0;
	vEntity->preSkinEntryIdx = -1;

	// globals we really should pass in...
	const viewDef_t* viewDef = tr.viewDef;

	//puncho - clear before every early return; only this job writes its histogram.
	if( viewDef->shadowSideStats )
	{
		memset( vEntity->shadowSideHist, 0, sizeof( vEntity->shadowSideHist ) );
	}

	idRenderEntityLocal* entityDef = vEntity->entityDef;
	vEntity->xrayIndex = ( byte )entityDef->parms.xrayIndex;	//puncho - E-R4-3 (L-D1): the back end reads this copy
	vEntity->woundSlot = r_woundCutouts.GetBool() ? entityDef->woundSlot : 0u;	// WP-RR10 (RR-D6): backend reads frame snapshot slot
	const renderEntity_t* renderEntity = &entityDef->parms;
	const idRenderWorldLocal* world = entityDef->world;

	if( viewDef->isXraySubview && entityDef->parms.xrayIndex == 1 )
	{
		return;
	}
	else if( !viewDef->isXraySubview && entityDef->parms.xrayIndex == 2 )
	{
		return;
	}

	//puncho - a fixed name: the profiler makes one description a call site, so a model's or a material's name passed here
	// labelled every later one with the first's
	SCOPED_PROFILE_EVENT( "R_AddSingleModel" );

	// calculate the znear for testing whether or not the view is inside a shadow projection
	const float znear = ( viewDef->renderView.cramZNear ) ? ( r_znear.GetFloat() * 0.25f ) : r_znear.GetFloat();

	// if the entity wasn't seen through a portal chain, it was added just for light shadows
	bool modelIsVisible = !vEntity->scissorRect.IsEmpty();
	bool addInteractions = modelIsVisible && ( !viewDef->isXraySubview || entityDef->parms.xrayIndex == 2 );
	const int entityIndex = entityDef->index;

	//---------------------------
	// Find which of the visible lights contact this entity
	//
	// If the entity doesn't accept light or cast shadows from any surface,
	// this can be skipped.
	//
	// OPTIMIZE: world areas can assume all referenced lights are used
	//---------------------------
	int	numContactedLights = 0;
	// ---- TRACK F: no cap on the lights of an entity ( F1, D78 ) ----
	// An entity keeps every light of the view that touches it, and with them the casters of those lights ( a world
	// area is one entity ). Until F1 the two arrays held 128 entries and the lights past them were dropped, in the
	// view's order. They start on the stack at that size, and an entity that touches more lights moves them to
	// frame memory ( R_GrowContactedLights )
	static const int STACK_CONTACTED_LIGHTS = 128;
	viewLight_t* stackContactedLights[STACK_CONTACTED_LIGHTS];
	idInteraction* stackStaticInteractions[STACK_CONTACTED_LIGHTS];
	viewLight_t** contactedLights = stackContactedLights;
	idInteraction** staticInteractions = stackStaticInteractions;
	int maxContactedLights = STACK_CONTACTED_LIGHTS;
	// ---- END TRACK F ----

	if( renderEntity->hModel == NULL ||
			renderEntity->hModel->ModelHasInteractingSurfaces() ||
			renderEntity->hModel->ModelHasShadowCastingSurfaces() )
	{
		SCOPED_PROFILE_EVENT( "Find lights" );
		uint64 scanStartTicks = 0ull;
		if constexpr( FeCensus )
		{
			scanStartTicks = ( uint64 )Sys_GetClockTicks();
		}
		if( viewDef->hasPreContactedLights )
		{
			const int preCount = vEntity->numPreContactedLights;
			viewLight_t* const* preLights = vEntity->preContactedLights;
			for( int li = 0; li < preCount; li++ )
			{
				viewLight_t* vLight = preLights[ li ];
				if( numContactedLights == maxContactedLights )
				{
					R_GrowContactedLights( contactedLights, staticInteractions, maxContactedLights );		// track F
				}
				contactedLights[ numContactedLights ] = vLight;
				staticInteractions[ numContactedLights ] = world->GetInteraction( vLight->lightDef->index, entityIndex );
				numContactedLights++;
				if constexpr( FeCensus )
				{
					feCensus.scans++;
					feCensus.hits++;
				}
			}
#if !defined( ID_RETAIL )
			if( unlikely( r_areaEntityVerify.GetBool() ) )
			{
				int stockCount = 0;
				bool mismatch = false;
				for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
				{
					if( vLight->scissorRect.IsEmpty() )
					{
						continue;
					}
					if( vLight->entityInteractionState != NULL )
					{
						if( vLight->entityInteractionState[ entityIndex ] == viewLight_t::INTERACTION_YES )
						{
							if( stockCount >= numContactedLights || contactedLights[ stockCount ] != vLight )
							{
								mismatch = true;
								break;
							}
							stockCount++;
						}
					}
					else
					{
						mismatch = true;
						break;
					}
				}
				if( mismatch || stockCount != numContactedLights )
				{
					r_ad2ContactedVerifyMismatches.Increment();
				}
			}
#endif
		}
		else
		{
			idBounds entityGlobalCullBounds = entityDef->globalReferenceBounds;
			idBounds entityLocalCullBounds = entityDef->localReferenceBounds;
			if( r_windSway.GetBool() && viewDef->windIntensity > 0.0f && renderEntity->joints == NULL )
			{
				const float viewWindPad = R_ComputeEntityWindSwayPad( entityDef, viewDef->windIntensity );
				const float extraPad = Max( 0.0f, viewWindPad - entityDef->appliedWindPad );
				if( extraPad > 0.0f )
				{
					entityGlobalCullBounds.ExpandSelf( extraPad );
					entityLocalCullBounds.ExpandSelf( extraPad );
				}
			}

			for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
			{
				if constexpr( FeCensus )
				{
					feCensus.scans++;
				}
				if( vLight->scissorRect.IsEmpty() )
				{
					continue;
				}
				if( vLight->entityInteractionState != NULL )
				{
					// new code path, everything was done in AddLight
					if( vLight->entityInteractionState[entityIndex] == viewLight_t::INTERACTION_YES )
					{
						if( numContactedLights == maxContactedLights )
						{
							R_GrowContactedLights( contactedLights, staticInteractions, maxContactedLights );		// track F
						}
						contactedLights[numContactedLights] = vLight;
						staticInteractions[numContactedLights] = world->GetInteraction( vLight->lightDef->index, entityIndex );
						numContactedLights++;
						if constexpr( FeCensus )
						{
							feCensus.hits++;
						}
					}
					continue;
				}

				const idRenderLightLocal* lightDef = vLight->lightDef;

				if( !lightDef->globalLightBounds.IntersectsBounds( entityGlobalCullBounds ) )
				{
					continue;
				}

				if( R_CullModelBoundsToLight( lightDef, entityLocalCullBounds, entityDef->modelRenderMatrix ) )
				{
					continue;
				}

				if( !modelIsVisible )
				{
					// some lights have their center of projection outside the world
					if( lightDef->areaNum != -1 )
					{
						// if no part of the model is in an area that is connected to
						// the light center (it is behind a solid, closed door), we can ignore it
						bool areasConnected = false;
						for( areaReference_t* ref = entityDef->entityRefs; ref != NULL; ref = ref->ownerNext )
						{
							if( world->AreasAreConnected( lightDef->areaNum, ref->area->areaNum, PS_BLOCK_VIEW ) )
							{
								areasConnected = true;
								break;
							}
						}
						if( areasConnected == false )
						{
							// can't possibly be seen or shadowed
							continue;
						}
					}

					// check more precisely for shadow visibility
					idBounds shadowBounds;
					R_ShadowBounds( entityGlobalCullBounds, lightDef->globalLightBounds, lightDef->globalLightOrigin, shadowBounds );

					// this doesn't say that the shadow can't effect anything, only that it can't
					// effect anything in the view

					// track S ( S2c ): see R_AddSingleLight: a cacheable caster of a light that draws its static
					// maps is kept even when its shadow misses the view
					if( !( vLight->shadowFullGather && R_ShadowCacheEntityCacheable( entityDef ) ) && idRenderMatrix::CullBoundsToMVP( viewDef->worldCullUnjitteredMVP, shadowBounds ) )	//puncho - F-FRONTEND-ND
					{
						continue;
					}
				}
				if( numContactedLights == maxContactedLights )
				{
					R_GrowContactedLights( contactedLights, staticInteractions, maxContactedLights );				// track F
				}
				contactedLights[numContactedLights] = vLight;
				staticInteractions[numContactedLights] = world->GetInteraction( vLight->lightDef->index, entityIndex );
				numContactedLights++;
				if constexpr( FeCensus )
				{
					feCensus.hits++;
				}
			}
		}
		if constexpr( FeCensus )
		{
			const uint64 scanEndTicks = ( uint64 )Sys_GetClockTicks();
			feCensus.scanTicks += ( scanEndTicks > scanStartTicks ) ? ( scanEndTicks - scanStartTicks ) : 0ull;
		}
	}

	// if we aren't visible and none of the shadows stretch into the view,
	// we don't need to do anything else
	if( !modelIsVisible && numContactedLights == 0 )
	{
		return;
	}

	//---------------------------
	// create a dynamic model if the geometry isn't static
	//---------------------------
	R_EnsureEntityDefCallbackInline( entityDef, &viewDef->renderView );
	idRenderModel* model = R_EntityDefDynamicModel( entityDef );
	if( model == NULL || model->NumSurfaces() <= 0 )
	{
		return;
	}

	// Rendering alone may use a sibling. R_EntityDefDynamicModel and every trace retain LOD0.
	idRenderModel* baseGeometry = model;
	int lodLevel = 0;
	idRenderModel* source = entityDef->parms.hModel;
	const float modelDepthHack = R_ComputeViewModelDepthHack( viewDef, renderEntity, source );
	if( source->NumLods() > 0 && !renderEntity->weaponDepthHack && modelDepthHack == 0.0f )
	{
		const float scale = ( renderEntity->lodScale > 0.0f ? renderEntity->lodScale : 1.0f ) * viewDef->modelLodScale;
		const idVec3 size = entityDef->globalReferenceBounds[1] - entityDef->globalReferenceBounds[0];
		float projectedHeight = 0.0f;
		for( int axis = 0; axis < 3; axis++ )
		{
			projectedHeight += size[axis] * idMath::Fabs( viewDef->renderView.viewaxis[2][axis] );
		}
		const float diameter = size.Length();
		const float pixels = diameter > 0.0f ? R_ProjectedBoundsPixels( entityDef->globalReferenceBounds, viewDef ) * projectedHeight / diameter : 0.0f;
		for( int n = 0; n < source->NumLods(); n++ )
		{
			const float hysteresis = viewDef->isSubview ? 1.0f : ( entityDef->lodLevel > n ? 1.1f : 0.9f );
			if( pixels < viewDef->modelLodPixels[n] * scale * hysteresis )
			{
				lodLevel = n + 1;
			}
		}
		if( !viewDef->isSubview && lodLevel != entityDef->lodLevel )
		{
			vEntity->lodSwitches = 1;
			vEntity->lodThrash = tr.frameCount - entityDef->lodSwitchFrame < 30;
			entityDef->lodSwitchFrame = tr.frameCount;
			entityDef->lodLevel = lodLevel;
		}
		if( lodLevel > 0 )
		{
			idRenderModel* sibling = source->Lod( lodLevel );
			if( sibling->IsDynamicModel() != DM_STATIC )
			{
				//puncho - model LOD (P2 review): one snapshot per level, skinned once per frame as stock skins
				// cachedDynamicModel. A view and a subview that pick different levels in one frame each keep their
				// own, so neither deletes the model the other's drawSurfs point into, nor rebuilds it on the heap
				const int slot = lodLevel - 1;
				const uint64 curPose = R_ReadEntityPoseVersion( renderEntity );
				const bool lodPoseCurrent = r_frontendPoseCache.GetBool() &&
					( entityDef->lodDynamicModel[slot] != NULL ) &&
					!r_showSkel.GetInteger() &&
					( curPose != 0 && entityDef->lodDynamicModelPoseVersion[slot] == curPose );
				if( entityDef->lodDynamicModelFrameCount[slot] != tr.frameCount )
				{
					if( !lodPoseCurrent )
					{
						vEntity->lodCacheBuilds += entityDef->lodDynamicModel[slot] == NULL;
						entityDef->lodDynamicModel[slot] = sibling->InstantiateDynamicModel( renderEntity, viewDef, entityDef->lodDynamicModel[slot] );
						entityDef->lodDynamicModelPoseVersion[slot] = curPose;
					}
					entityDef->lodDynamicModelFrameCount[slot] = tr.frameCount;
				}
				model = entityDef->lodDynamicModel[slot];
				if( r_frontendPoseCache.GetBool() && r_useGPUSkinning.GetBool() && model != NULL && entityDef->sharedJointsValid &&
					curPose != 0 && entityDef->sharedJointsPoseVersion == curPose )
				{
					const idRenderModelStatic* sibStatic = ( sibling != NULL ) ? sibling->AsStaticModel() : NULL;
					idRenderModelStatic* baseStatic = ( baseGeometry != NULL ) ? baseGeometry->AsStaticModel() : NULL;
					idRenderModelStatic* lodStatic = model->AsStaticModel();
					if( sibStatic != NULL && sibStatic->sharesRigWithBase && baseStatic != NULL && lodStatic != NULL &&
						baseStatic->jointsInverted != NULL && baseStatic->numInvertedJoints == lodStatic->numInvertedJoints )
					{
						if( !vertexCache.CacheIsCurrent( baseStatic->jointsInvertedBuffer ) )
						{
							baseStatic->jointsInvertedBuffer = vertexCache.TryAllocJoint( baseStatic->jointsInverted, baseStatic->numInvertedJoints, sizeof( idJointMat ) );
						}
						lodStatic->jointsInvertedBuffer = baseStatic->jointsInvertedBuffer;
					}
				}
			}
			else
			{
				model = sibling;
			}
			if( model == NULL )
			{
				model = baseGeometry;
				lodLevel = 0;
			}
		}
	}
	vEntity->lodLevel = lodLevel;
	if( lodLevel > 0 )
	{
		//puncho - model LOD (P2 review): binary static models may store a surface without geometry
		for( int i = 0; i < baseGeometry->NumSurfaces(); i++ )
		{
			const srfTriangles_t* geometry = baseGeometry->Surface( i )->geometry;
			vEntity->lodTrisSaved += geometry != NULL ? geometry->numIndexes / 3 : 0;
		}
		for( int i = 0; i < model->NumSurfaces(); i++ )
		{
			const srfTriangles_t* geometry = model->Surface( i )->geometry;
			vEntity->lodTrisSaved -= geometry != NULL ? geometry->numIndexes / 3 : 0;
		}
		// Static interaction surface indices belong to the base mesh, never to its sibling.
		for( int i = 0; i < numContactedLights; i++ )
		{
			staticInteractions[i] = NULL;
		}
	}

	//---------------------------
	// copy matrix related stuff for back-end use
	// and setup a render matrix for faster culling
	//---------------------------
	// WP-SK2 (G-2 / O2-5 / Trap 6): populate unified pre-skinning key tuple strictly when r_skinCompute is active
	if( r_skinCompute.GetBool() && r_useGPUSkinning.GetBool() && !vEntity->isGuiSurface && model != NULL )
	{
		const idRenderModel* lodSource = ( lodLevel > 0 && source != NULL && source->Lod( lodLevel ) != NULL ) ? source->Lod( lodLevel ) : source;
		if( lodSource != NULL && !lodSource->IsStaticWorldModel() && lodSource->NumJoints() > 0 )
		{
			const idRenderModelStatic* dynStatic = model->AsStaticModel();
			if( dynStatic != NULL && dynStatic->jointsInverted != NULL && dynStatic->numInvertedJoints > 0 )
			{
				uint32 modelIdHash = 0u;
				uint32 geomGen = 0u;
				if( lodSource->GetPreSkinIdentity( modelIdHash, geomGen ) )
				{
					const uint64 entityUid = ( uint64 )( uint32 )( ( entityDef->uniqueId != 0 ) ? entityDef->uniqueId : ( entityDef->index + 1 ) );
					vEntity->preSkinEntityKey = entityUid;
					vEntity->preSkinPoseVersion = R_ReadEntityPoseVersion( renderEntity );
					vEntity->preSkinModelId = modelIdHash;
					vEntity->preSkinGeomGen = geomGen;
					vEntity->preSkinEntryIdx = -1;
				}
			}
		}
	}

	vEntity->modelDepthHack = modelDepthHack;
	vEntity->weaponDepthHack = renderEntity->weaponDepthHack;
	vEntity->noShadow = renderEntity->noShadow;
	vEntity->skipMotionBlur = renderEntity->skipMotionBlur;
	vEntity->bloomStyle = renderEntity->bloomStyle;		// WP-J27: the source's own bloom, for the stage loop
	vEntity->noGlow = renderEntity->noGlow;				// WP-J21: the glow switch, read there too
	vEntity->isBeamOrMd3 = source->UsesLegacyModelParms();	// WP-E1 ( Wave 2C )
	vEntity->pbrStatusPacked = entityDef->pbrStatusPacked;	// WP-RR1 ( T1.8 / RR-D6 )
	vEntity->isStaticWorldModel = ( renderEntity->hModel != NULL && renderEntity->hModel->IsStaticWorldModel() );

	// WP-RR11 (OA-06): mark viewEntity only if its world AABB intersects active world-splat tiles (0-cost skip in clean areas/rooms)
	{
		extern idCVar r_worldSplatAtlas;
		bool entityHasSplats = false;
		if( r_worldSplatAtlas.GetBool() && viewDef->renderWorld != NULL && viewDef->renderWorld->HasAnyWorldSplats()
			&& !renderEntity->weaponDepthHack && modelDepthHack == 0.0f && renderEntity->joints == NULL )
		{
			if( viewDef->renderWorld->numPortalAreas <= 1 )
			{
				entityHasSplats = viewDef->renderWorld->BoundsTouchWorldSplats( -1, entityDef->globalReferenceBounds );
			}
			else
			{
				for( const areaReference_t* ref = entityDef->entityRefs; ref != NULL; ref = ref->ownerNext )
				{
					if( ref->area != NULL && ref->area->areaHasSplats )
					{
						const int areaIdx = ( int )( ref->area - viewDef->renderWorld->portalAreas );
						if( viewDef->renderWorld->BoundsTouchWorldSplats( areaIdx, entityDef->globalReferenceBounds ) )
						{
							entityHasSplats = true;
							break;
						}
					}
				}
			}
		}
		vEntity->hasWorldSplats = entityHasSplats;
	}

	// the absolute matrix for the frontend, and the matrix relative to the render origin for the
	// model view and the backend; at a zero origin both are the def's matrix
	const idVec3d& renderOrigin = viewDef->renderOrigin;
	memcpy( vEntity->modelMatrixAbs, entityDef->modelMatrix, sizeof( vEntity->modelMatrixAbs ) );
	memcpy( vEntity->modelMatrixRel, vEntity->modelMatrixAbs, sizeof( vEntity->modelMatrixRel ) );
	if( !renderOrigin.IsZero() )
	{
		// only the translation moves, subtracted in double from the def's own matrix
		vEntity->modelMatrixRel[3 * 4 + 0] = float( double( vEntity->modelMatrixAbs[3 * 4 + 0] ) - renderOrigin.x );
		vEntity->modelMatrixRel[3 * 4 + 1] = float( double( vEntity->modelMatrixAbs[3 * 4 + 1] ) - renderOrigin.y );
		vEntity->modelMatrixRel[3 * 4 + 2] = float( double( vEntity->modelMatrixAbs[3 * 4 + 2] ) - renderOrigin.z );
	}

	// Track A.5 (Phase 1..3): per-object previous modelMatrix/joints tracking, advanced only on main non-subview non-capture views
	vEntity->hasPrevModelMatrix = false;
	vEntity->rigidMotionChanged = false;
	vEntity->prevJointCache = 0;
	vEntity->skinMotionChanged = false;
	const bool isMainViewEligible = viewDef->isMainView && !viewDef->isSubview && !viewDef->is2Dgui
									&& viewDef->targetRender == NULL
									&& !( viewDef->renderView.rdflags & ( RDF_NOAMBIENT | RDF_IRRADIANCE ) );
	const bool isMainMotionView = isMainViewEligible
								  && r_objectMotionVectors.GetBool()
								  && ( viewDef->taaJittered || r_motionBlur.GetInteger() > 0 );
	if( isMainViewEligible && !isMainMotionView && ( entityDef->prevJoints != NULL || entityDef->stagedJoints != NULL ) )
	{
		entityDef->FreeJointHistory();
	}
	const bool isMotionTrackedEntity = renderEntity->callback == NULL
									   && ( ( renderEntity->joints == NULL && renderEntity->numJoints == 0 && ( renderEntity->entityFlags & RE_FLAG_GPU_CLOTH ) == 0 )
											|| ( renderEntity->joints != NULL && renderEntity->numJoints > 0 )
											|| ( renderEntity->entityFlags & RE_FLAG_GPU_CLOTH ) != 0 );
	if( isMainMotionView && isMotionTrackedEntity )
	{
		if( entityDef->stagedModelFrame != viewDef->taaFrameCount )
		{
			if( entityDef->hasStagedModelMatrix && entityDef->stagedModelFrame == ( viewDef->taaFrameCount - 1 ) )
			{
				memcpy( entityDef->prevModelMatrix, entityDef->stagedModelMatrix, sizeof( entityDef->prevModelMatrix ) );
				entityDef->prevModelFrame = entityDef->stagedModelFrame;
				entityDef->hasPrevModelMatrix = true;
			}
			else
			{
				entityDef->prevModelFrame = -1;
				entityDef->hasPrevModelMatrix = false;
			}
			memcpy( entityDef->stagedModelMatrix, vEntity->modelMatrixAbs, sizeof( entityDef->stagedModelMatrix ) );
			entityDef->stagedModelFrame = viewDef->taaFrameCount;
			entityDef->hasStagedModelMatrix = true;
		}
		if( entityDef->hasPrevModelMatrix && entityDef->prevModelFrame == ( viewDef->taaFrameCount - 1 ) )
		{
			memcpy( vEntity->prevModelMatrix, entityDef->prevModelMatrix, sizeof( vEntity->prevModelMatrix ) );
			vEntity->hasPrevModelMatrix = true;
			vEntity->rigidMotionChanged = ( memcmp( vEntity->modelMatrixAbs, vEntity->prevModelMatrix, sizeof( vEntity->modelMatrixAbs ) ) != 0 );
		}
	}
	bool skinHistoryResolved = false;
	const idRenderModelStatic* overlaySkinModel = NULL;
	vertCacheHandle_t overlayJointCache = 0;
	R_MatrixMultiply( vEntity->modelMatrixRel, viewDef->worldSpace.modelViewMatrix, vEntity->modelViewMatrix );

	idRenderMatrix viewMat;
	idRenderMatrix::Transpose( *( idRenderMatrix* )vEntity->modelViewMatrix, viewMat );
	idRenderMatrix::Multiply( viewDef->projectionRenderMatrix, viewMat, vEntity->mvp );
	idRenderMatrix::Multiply( viewDef->unjitteredProjectionRenderMatrix, viewMat, vEntity->unjitteredMVP );
	//puncho start - F-FRONTEND-ND: the surface cull takes the unjittered matrix ( the jitter phase differs between
	// processes ), with the same depth hacks as the draw ( they move only the z row )
	idRenderMatrix cullMVP = vEntity->unjitteredMVP;
	if( renderEntity->weaponDepthHack )
	{
		idRenderMatrix::ApplyDepthHack( vEntity->mvp );
		idRenderMatrix::ApplyDepthHack( cullMVP );
	}
	if( modelDepthHack != 0.0f )
	{
		idRenderMatrix::ApplyModelDepthHack( vEntity->mvp, modelDepthHack );
		idRenderMatrix::ApplyModelDepthHack( cullMVP, modelDepthHack );
	}
	//puncho end - F-FRONTEND-ND

	// local light and view origins are used to determine if the view is definitely outside
	// an extruded shadow volume, which means we can skip drawing the end caps.
	// The eye relative to the render origin, in the relative matrix's local space: the same
	// point as the absolute pair gives, and the value the backend uploads
	const idVec3 eye = renderOrigin.IsZero() ? viewDef->renderView.vieworg : ( idVec3d( viewDef->renderView.vieworg ) - renderOrigin ).ToVec3();
	R_GlobalPointToLocal( vEntity->modelMatrixRel, eye, vEntity->localViewOrigin );
	const idVec3& localViewOrigin = vEntity->localViewOrigin;

#if defined(USE_INTRINSICS_SSE)
	const bool mocEnabled = r_useMaskedOcclusionCulling.GetBool() &&
							tr.maskedOcclusionCulling != NULL &&
							!viewDef->isMirror &&
							!viewDef->isSubview &&
							!renderEntity->weaponDepthHack &&
							modelDepthHack == 0.0f;
	unsigned int mocWidth = 0, mocHeight = 0;
	mocNearCamera_t mocCam;
	idVec3 localMargin( vec3_zero );
	if( modelIsVisible && mocEnabled )
	{
		tr.maskedOcclusionCulling->GetResolution( mocWidth, mocHeight );
		R_MocNearCamera( renderEntity->origin, renderEntity->axis, viewDef->renderView.vieworg, R_MocNearRadius( viewDef ), mocCam );
		const float margin = Max( 0.0f, r_mocSurfaceMargin.GetFloat() );
		localMargin = mocCam.invPerpScale * margin;

		// Entity-level MOC pre-test for static multi-surface non-world entities (skips decals, overlays,
		// and all per-surface base/lit/MOC work while leaving shadow-caster generation untouched).
		if( !model->IsStaticWorldModel() &&
				model->NumSurfaces() >= 2 &&
				source->IsDynamicModel() == DM_STATIC &&
				model->IsDynamicModel() == DM_STATIC &&
				( renderEntity->customShader == NULL || renderEntity->customShader->Deform() == DFRM_NONE ) )
		{
			bool anyDeformSurface = false;
			for( int s = 0; s < model->NumSurfaces(); s++ )
			{
				const idMaterial* sShader = model->Surface( s )->shader;
				if( sShader == NULL )
				{
					continue;
				}
				if( renderEntity->customSkin != NULL )
				{
					sShader = renderEntity->customSkin->RemapShaderBySkin( sShader );
					if( sShader == NULL )
					{
						continue;
					}
				}
				if( sShader->Deform() != DFRM_NONE || ( r_windSway.GetBool() && sShader->HasWindSway() ) )
				{
					anyDeformSurface = true;
					break;
				}
			}

			if( !anyDeformSurface )
			{
				idBounds entityBounds = model->Bounds( renderEntity );
				entityBounds.AddBounds( entityDef->localReferenceBounds );
				if( !entityBounds.IsCleared() )
				{
					if( margin > 0.0f )
					{
						entityBounds[0] -= localMargin;
						entityBounds[1] += localMargin;
					}
					const bool viewInsideEntity = ( r_mocFixes.GetInteger() & 4 ) ?
						R_MocBoxNearCamera( entityBounds, mocCam ) : entityBounds.ContainsPoint( localViewOrigin );
					if( !viewInsideEntity )
					{
						vEntity->mocTests += 1;
						vEntity->mocIndexes += 36;
						vEntity->mocVerts += 8;

						idRenderMatrix invProjectMVPMatrix;
						idRenderMatrix::OffsetScaleForBounds( vEntity->unjitteredMVP, entityBounds, invProjectMVPMatrix );

						if( !R_MocTestBox( invProjectMVPMatrix, tr.maskedUnitCubeVerts, entityBounds,
								vEntity->scissorRect, viewDef->viewport.GetWidth(), viewDef->viewport.GetHeight(),
								znear, mocCam.determinant, mocWidth, mocHeight ) )
						{
							vEntity->mocCulled += 1;
							modelIsVisible = false;
							addInteractions = false;
							if( numContactedLights == 0 )
							{
								return;
							}
						}
					}
				}
			}
		}
	}
#endif

	// add the lightweight blood decal surfaces if the model is directly visible
	if( modelIsVisible && lodLevel == 0 )
	{
		assert( !vEntity->scissorRect.IsEmpty() );

		if( entityDef->decals != NULL && !r_skipDecals.GetBool() )
		{
			entityDef->decals->CreateDeferredDecals( model );

			unsigned int numDrawSurfs = entityDef->decals->GetNumDecalDrawSurfs();
			for( unsigned int i = 0; i < numDrawSurfs; i++ )
			{
				drawSurf_t* decalDrawSurf = entityDef->decals->CreateDecalDrawSurf( vEntity, i );
				if( decalDrawSurf != NULL )
				{
					decalDrawSurf->linkChain = NULL;
					decalDrawSurf->nextOnLight = vEntity->drawSurfs;
					vEntity->drawSurfs = decalDrawSurf;
				}
			}
		}

		if( entityDef->overlays != NULL && !r_skipOverlays.GetBool() )
		{
			entityDef->overlays->CreateDeferredOverlays( model );

			unsigned int numDrawSurfs = entityDef->overlays->GetNumOverlayDrawSurfs();
			for( unsigned int i = 0; i < numDrawSurfs; i++ )
			{
				drawSurf_t* overlayDrawSurf = entityDef->overlays->CreateOverlayDrawSurf( vEntity, model, i );
				if( overlayDrawSurf != NULL )
				{
					if( overlaySkinModel == NULL && overlayDrawSurf->jointCache != 0 && overlayDrawSurf->frontEndGeo != NULL && overlayDrawSurf->frontEndGeo->staticModelWithJoints != NULL )
					{
						overlaySkinModel = overlayDrawSurf->frontEndGeo->staticModelWithJoints;
						overlayJointCache = overlayDrawSurf->jointCache;
					}
					overlayDrawSurf->linkChain = NULL;
					overlayDrawSurf->nextOnLight = vEntity->drawSurfs;
					vEntity->drawSurfs = overlayDrawSurf;
				}
			}
		}
	}

	// ---- TRACK F: each surface's own lights ( F7, row 197 ( b ) ) ----
	// A contacted light with a live static interaction is in the list of exactly the surfaces it reaches
	// ( entityDef->surfLights, Interaction.cpp ): each surface finds its own in staticSlots. The other contacted lights
	// ( moved or made after the load, and every light of a model drawn at a lower level of detail, whose
	// staticInteractions were cleared above ) are dynamicSlots, tested by every surface's bounds as before
	// ( review CN1-1: not at a lower level of detail, whose model is a sibling with surfaces of its own )
	const entitySurfLights_t* surfLights = ( lodLevel == 0 ) ? entityDef->surfLights : NULL;
	if( surfLights != NULL && surfLights->numSurfaces != model->NumSurfaces() )
	{
		assert( false );		// the lists belong to the model the static interactions were made from
		surfLights = NULL;
	}
	uint64 stackStaticSlots[STACK_CONTACTED_LIGHTS];
	int stackDynamicSlots[STACK_CONTACTED_LIGHTS];
	int stackWorkSlots[STACK_CONTACTED_LIGHTS];
	const surfLightRef_t* stackWorkRefs[STACK_CONTACTED_LIGHTS];
	uint64* staticSlots = stackStaticSlots;
	int* dynamicSlots = stackDynamicSlots;
	int* workSlots = stackWorkSlots;
	const surfLightRef_t** workRefs = stackWorkRefs;
	if( numContactedLights > STACK_CONTACTED_LIGHTS )
	{
		staticSlots = ( uint64* )R_FrameAlloc( numContactedLights * sizeof( uint64 ), FRAME_ALLOC_UNKNOWN );
		dynamicSlots = ( int* )R_FrameAlloc( numContactedLights * sizeof( int ), FRAME_ALLOC_UNKNOWN );
		workSlots = ( int* )R_FrameAlloc( numContactedLights * sizeof( int ), FRAME_ALLOC_UNKNOWN );
		workRefs = ( const surfLightRef_t** )R_FrameAlloc( numContactedLights * sizeof( surfLightRef_t* ), FRAME_ALLOC_UNKNOWN );
	}
	int numStaticSlots = 0;
	int numDynamicSlots = 0;
	bool hasShadowCastingLight = false;
	for( int i = 0; i < numContactedLights; i++ )
	{
		if( contactedLights[i]->lightDef->LightCastsShadows() )
		{
			hasShadowCastingLight = true;
		}
		const idInteraction* interaction = staticInteractions[i];
		if( surfLights != NULL && interaction > INTERACTION_EMPTY && interaction->staticInteraction )
		{
			staticSlots[numStaticSlots++] = ( ( uint64 )( uint32 )contactedLights[i]->lightDef->index << 32 ) | ( uint32 )i;
		}
		else
		{
			dynamicSlots[numDynamicSlots++] = i;
		}
	}
	if( numStaticSlots > 1 )
	{
		idSort_SurfLightSlots().Sort( staticSlots, numStaticSlots );
	}
	// ---- END TRACK F ----

	//---------------------------
	// add all the model surfaces
	//---------------------------
	const bool entityMayCastShadow = hasShadowCastingLight && !entityDef->parms.noShadow;
	const bool modelHasShadowProxy = entityMayCastShadow && R_ModelHasShadowProxy( model, renderEntity, tr.primaryRenderView.globalMaterial );

	// WP-G2: resolve coarser shadow LOD on uncached/dynamic casters in non-bake views when no explicit proxy exists
	idRenderModel* shadowModel = model;
	if( entityMayCastShadow && source->NumLods() > 0 && !renderEntity->weaponDepthHack && modelDepthHack == 0.0f &&
			r_shadowModelLodBias.GetInteger() > 0 && ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) == 0 &&
			!modelHasShadowProxy && !R_ShadowCacheEntityCacheable( entityDef ) )
	{
		const int shadowLod = idMath::ClampInt( 0, source->NumLods(), lodLevel + r_shadowModelLodBias.GetInteger() );
		if( shadowLod != lodLevel )
		{
			idRenderModel* sibling = source->Lod( shadowLod );
			if( sibling != NULL && sibling != model )
			{
				if( sibling->IsDynamicModel() != DM_STATIC )
				{
					const int slot = shadowLod - 1;
					const uint64 curPose = R_ReadEntityPoseVersion( renderEntity );
					const bool lodPoseCurrent = r_frontendPoseCache.GetBool() &&
						( entityDef->lodDynamicModel[slot] != NULL ) &&
						!r_showSkel.GetInteger() &&
						( curPose != 0 && entityDef->lodDynamicModelPoseVersion[slot] == curPose );
					if( entityDef->lodDynamicModelFrameCount[slot] != tr.frameCount )
					{
						if( !lodPoseCurrent )
						{
							vEntity->lodCacheBuilds += entityDef->lodDynamicModel[slot] == NULL;
							entityDef->lodDynamicModel[slot] = sibling->InstantiateDynamicModel( renderEntity, viewDef, entityDef->lodDynamicModel[slot] );
							entityDef->lodDynamicModelPoseVersion[slot] = curPose;
						}
						entityDef->lodDynamicModelFrameCount[slot] = tr.frameCount;
					}
					shadowModel = entityDef->lodDynamicModel[slot];
					if( r_frontendPoseCache.GetBool() && r_useGPUSkinning.GetBool() && shadowModel != NULL && entityDef->sharedJointsValid &&
						curPose != 0 && entityDef->sharedJointsPoseVersion == curPose )
					{
						const idRenderModelStatic* sibStatic = sibling->AsStaticModel();
						idRenderModelStatic* baseStatic = ( baseGeometry != NULL ) ? baseGeometry->AsStaticModel() : NULL;
						idRenderModelStatic* lodStatic = shadowModel->AsStaticModel();
						if( sibStatic != NULL && sibStatic->sharesRigWithBase && baseStatic != NULL && lodStatic != NULL &&
							baseStatic->jointsInverted != NULL && baseStatic->numInvertedJoints == lodStatic->numInvertedJoints )
						{
							if( !vertexCache.CacheIsCurrent( baseStatic->jointsInvertedBuffer ) )
							{
								baseStatic->jointsInvertedBuffer = vertexCache.TryAllocJoint( baseStatic->jointsInverted, baseStatic->numInvertedJoints, sizeof( idJointMat ) );
							}
							lodStatic->jointsInvertedBuffer = baseStatic->jointsInvertedBuffer;
						}
					}
				}
				else
				{
					shadowModel = sibling;
				}
				if( shadowModel == NULL )
				{
					shadowModel = model;
				}
			}
		}
	}

	// WP-E3 ( Wave 2C ) + WP-DL1 ( Wave 3D ) + WP-EMISSIVE ( P0-2 ): resolve world area number once when map has panels, decal projections, or active emissive proxies in bakeLightGrids capture
	bool isLightGridCaptureView = false;
	for( const viewDef_t* v = viewDef; v != NULL; v = v->superView )
	{
		if( R_LightGridCaptureView( v ) )
		{
			isLightGridCaptureView = true;
			break;
		}
	}
	const bool worldHasPanels = ( entityDef->world != NULL && entityDef->world->HasEmissivePanels() );
	const bool worldHasDecalProjs = ( entityDef->world != NULL && entityDef->world->HasDecalProjs() );
	const bool worldHasEmissiveProxies = ( isLightGridCaptureView && entityDef->world != NULL && entityDef->world->AreEmissiveProxiesActive() );
	const int worldAreaNum = ( ( worldHasPanels || worldHasDecalProjs || worldHasEmissiveProxies ) && baseGeometry->IsStaticWorldModel() )
		? entityDef->world->AreaNumForWorldModel( baseGeometry )
		: -1;
	const lightListView_t* llv = viewDef->lightListView;
	const bool checkDecalProj = ( worldAreaNum >= 0 && worldHasDecalProjs
								  && r_decalBrushBlend.GetBool() && r_dualLayerPbr.GetBool()
								  && viewDef->isMainView && !viewDef->isSubview
								  && ( viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_NOAMBIENT ) ) == 0
								  && llv != NULL && llv->lists && llv->allMaterials && llv->expandMaterials );

	// WP-G2: cache EvaluateRegisters results per (vEntity, material) so sibling chunks share shaderRegisters
	struct entityShaderRegsEntry_t
	{
		const idMaterial*	shader;
		const float*		regs;
	};
	static const int ENTITY_REGS_CACHE_CAP = 16;
	entityShaderRegsEntry_t regsCache[ENTITY_REGS_CACHE_CAP];
	int regsCacheCount = 0;
	auto getShaderRegs = [&]( const idMaterial* mat, const emissivePanel_t* panel ) -> const float*
	{
		if( panel == NULL )
		{
			for( int r = 0; r < regsCacheCount; r++ )
			{
				if( regsCache[r].shader == mat )
				{
					return regsCache[r].regs;
				}
			}
		}
		drawSurf_t scratchSurf;
		R_SetupDrawSurfShader( &scratchSurf, mat, renderEntity, panel );
		if( panel == NULL && regsCacheCount < ENTITY_REGS_CACHE_CAP )
		{
			regsCache[regsCacheCount++] = { mat, scratchSurf.shaderRegisters };
		}
		return scratchSurf.shaderRegisters;
	};

	for( int surfaceNum = 0; surfaceNum < model->NumSurfaces(); surfaceNum++ )
	{
		const modelSurface_t* surf = model->Surface( surfaceNum );
		const emissivePanel_t* emissivePanel = ( worldAreaNum >= 0 && worldHasPanels )
			? entityDef->world->FindEmissivePanelForAreaSurface( worldAreaNum, surfaceNum )
			: NULL;
		uint16 surfDecalProjId = 0;
		if( checkDecalProj )
		{
			bool isDecalFallback = false;
			surfDecalProjId = entityDef->world->FindDecalProjForAreaSurface( worldAreaNum, surfaceNum, isDecalFallback );
			if( isDecalFallback )
			{
				continue;	// WP-DL1: discrete fallback suppressed when brush-blend is active in main view
			}
			if( surfDecalProjId != 0 && ( surf->shader == NULL || !surf->shader->CanForwardList() || surf->shader->Deform() != DFRM_NONE || surf->shader->Coverage() == MC_TRANSLUCENT ) )
			{
				surfDecalProjId = 0;
			}
		}

		// for debugging, only show a single surface at a time
		if( r_singleSurface.GetInteger() >= 0 && surfaceNum != r_singleSurface.GetInteger() )
		{
			continue;
		}

		srfTriangles_t* tri = surf->geometry;
		if( tri == NULL )
		{
			continue;
		}
		if( tri->numIndexes == 0 )
		{
			continue;		// happens for particles
		}
		const idMaterial* shader = surf->shader;
		if( shader == NULL )
		{
			continue;
		}

		// foresthale 2014-09-01: don't skip surfaces that use the "forceShadows" flag
		if( !shader->IsDrawn() && !shader->SurfaceCastsShadow() )
		{
			continue;		// collision hulls, etc
		}

		// RemapShaderBySkin
		if( entityDef->parms.customShader != NULL )
		{
			// this is sort of a hack, but causes deformed surfaces to map to empty surfaces,
			// so the item highlight overlay doesn't highlight the autosprite surface
			if( shader->Deform() )
			{
				continue;
			}
			shader = entityDef->parms.customShader;
		}
		else if( entityDef->parms.customSkin )
		{
			shader = entityDef->parms.customSkin->RemapShaderBySkin( shader );
			if( shader == NULL )
			{
				continue;
			}
			// foresthale 2014-09-01: don't skip surfaces that use the "forceShadows" flag
			if( !shader->IsDrawn() && !shader->SurfaceCastsShadow() )
			{
				continue;
			}
		}

		// motorsep 11-24-2014; checking for LOD surface for LOD1 iteration
		// WP-RR3 (H-07b): evaluate LOD visibility on post-remap shader so it matches R_ShadowCacheSurfaceCacheable
		if( !R_SurfaceLodVisible( shader, tri, vEntity->entityDef->localReferenceBounds, localViewOrigin ) )
		{
			continue;
		}

		// optionally override with the renderView->globalMaterial
		if( tr.primaryRenderView.globalMaterial != NULL )
		{
			shader = tr.primaryRenderView.globalMaterial;
		}

		const bool isShadowProxy = shader->IsShadowProxy();
		const bool surfDraws = !isShadowProxy && shader->IsDrawn();
		const bool surfCastsShadow = ( shadowModel == model ) &&
									 ( !modelHasShadowProxy || isShadowProxy ) &&
									 ( shader->SurfaceCastsShadow() || ( r_forceShadowMapsOnAlphaTestedSurfaces.GetBool() && shader->Coverage() == MC_PERFORATED ) );
		const uint16 clothGxHandle = ( ( entityDef->parms.entityFlags & RE_FLAG_GPU_CLOTH ) != 0 && shader->Deform() == DFRM_NONE )
									 ? R_ClothResolveGxHandleForEntity( entityDef->parms.entityNum, viewDef->taaFrameCount, surfaceNum )
									 : 0;

		//puncho - a fixed name: the profiler makes one description a call site, so a model's or a material's name passed here
		// labelled every later one with the first's
		SCOPED_PROFILE_EVENT( "R_AddSingleModel_Surface" );

		// RB: added check wether GPU skinning is available at all
		const bool gpuSkinned = ( tri->staticModelWithJoints != NULL && r_useGPUSkinning.GetBool() );

		// debugging tool to make sure we have the correct pre-calculated bounds
		if( r_checkBounds.GetBool() )
		{
			if( gpuSkinned )
			{
				const idJointMat* jointsInverted = tri->staticModelWithJoints->jointsInverted;
				const int numInvertedJoints = tri->staticModelWithJoints->numInvertedJoints;
				if( jointsInverted != NULL && numInvertedJoints > 0 && tri->verts != NULL )
				{
					for( int j = 0; j < tri->numVerts; j++ )
					{
						const idDrawVert& vert = tri->verts[j];
						bool activeJointInvalid = false;
						bool allJointsInBounds = true;
						for( int w = 0; w < 4; w++ )
						{
							if( ( int )vert.color[w] >= numInvertedJoints )
							{
								allJointsInBounds = false;
								if( vert.color2[w] > 0 )
								{
									activeJointInvalid = true;
								}
							}
						}
						if( activeJointInvalid )
						{
							common->Printf( "bad joint index on %s:%s\n", entityDef->parms.hModel->Name(), shader->GetName() );
							break;
						}
						idDrawVert safeVert = vert;
						if( !allJointsInBounds )
						{
							for( int w = 0; w < 4; w++ )
							{
								if( safeVert.color2[w] == 0 && ( int )safeVert.color[w] >= numInvertedJoints )
								{
									safeVert.color[w] = 0;
								}
							}
						}

						const idVec3 vPos = idDrawVert::GetSkinnedDrawVertPosition( allJointsInBounds ? vert : safeVert, jointsInverted );
						int k;
						for( k = 0; k < 3; k++ )
						{
							if( vPos[k] > tri->bounds[1][k] + CHECK_BOUNDS_EPSILON
									|| vPos[k] < tri->bounds[0][k] - CHECK_BOUNDS_EPSILON )
							{
								common->Printf( "bad tri->bounds on %s:%s\n", entityDef->parms.hModel->Name(), shader->GetName() );
								break;
							}
							if( vPos[k] > entityDef->localReferenceBounds[1][k] + CHECK_BOUNDS_EPSILON
									|| vPos[k] < entityDef->localReferenceBounds[0][k] - CHECK_BOUNDS_EPSILON )
							{
								common->Printf( "bad referenceBounds on %s:%s\n", entityDef->parms.hModel->Name(), shader->GetName() );
								break;
							}
						}
						if( k != 3 )
						{
							break;
						}
					}
				}
			}
			else
			{
				for( int j = 0; j < tri->numVerts; j++ )
				{
					int k;
					for( k = 0; k < 3; k++ )
					{
						if( tri->verts[j].xyz[k] > tri->bounds[1][k] + CHECK_BOUNDS_EPSILON
								|| tri->verts[j].xyz[k] < tri->bounds[0][k] - CHECK_BOUNDS_EPSILON )
						{
							common->Printf( "bad tri->bounds on %s:%s\n", entityDef->parms.hModel->Name(), shader->GetName() );
							break;
						}
						if( tri->verts[j].xyz[k] > entityDef->localReferenceBounds[1][k] + CHECK_BOUNDS_EPSILON
								|| tri->verts[j].xyz[k] < entityDef->localReferenceBounds[0][k] - CHECK_BOUNDS_EPSILON )
						{
							common->Printf( "bad referenceBounds on %s:%s\n", entityDef->parms.hModel->Name(), shader->GetName() );
							break;
						}
					}
					if( k != 3 )
					{
						break;
					}
				}
			}
		}

		// view frustum culling for the precise surface bounds, which is tighter
		// than the entire entity reference bounds
		// If the entire model wasn't visible, there is no need to check the
		// individual surfaces.
		// OB-12 + P1-WINDSWAY: expand local cull/MOC/light bounds by exact peak wind sway displacement (1.45x/1.35x * windIntensity)
		idBounds surfCullBounds = tri->bounds;
		if( r_windSway.GetBool() && shader->HasWindSway() && tri->staticModelWithJoints == NULL )
		{
			const float windPad = R_ComputeWindSwayCullPad( shader, viewDef->windIntensity );
			if( windPad > 0.0f )
			{
				surfCullBounds.ExpandSelf( windPad );
			}
		}
		bool surfaceDirectlyVisible = modelIsVisible && !idRenderMatrix::CullBoundsToMVP( cullMVP, surfCullBounds );	//puncho - F-FRONTEND-ND

		//const char* shaderName = shader->GetName();
		//if( idStr::Cmp( shaderName, "textures/rock/sharprock_dark") == 0 )
		//{
		//	vEntity->mocTests += 0;
		//}

#if defined(USE_INTRINSICS_SSE)
		if( surfaceDirectlyVisible && mocEnabled && surfDraws )
		{
			const bool mocUseEntityBounds = gpuSkinned && ( surfCullBounds.IsCleared() || shader->Deform() != DFRM_NONE );
			idBounds surfaceBounds = mocUseEntityBounds ? entityDef->localReferenceBounds : surfCullBounds;

			// renderer upgrade F6: off its own occluder depth ( r_mocSurfaceMargin ), expanded before near-camera test
			// and scaled per local axis for uniform world-space margin.
			if( r_mocSurfaceMargin.GetFloat() > 0.0f )
			{
				surfaceBounds[0] -= localMargin;
				surfaceBounds[1] += localMargin;
			}

			const bool viewInsideSurface = ( r_mocFixes.GetInteger() & 4 ) ?
				R_MocBoxNearCamera( surfaceBounds, mocCam ) : surfaceBounds.ContainsPoint( localViewOrigin );

			if( !viewInsideSurface )
			{
				vEntity->mocTests += 1;
				vEntity->mocIndexes += 36;
				vEntity->mocVerts += 8;

				idRenderMatrix invProjectMVPMatrix;
				idRenderMatrix::OffsetScaleForBounds( vEntity->unjitteredMVP, surfaceBounds, invProjectMVPMatrix );

				if( !R_MocTestBox( invProjectMVPMatrix, tr.maskedUnitCubeVerts, surfaceBounds,
						vEntity->scissorRect, viewDef->viewport.GetWidth(), viewDef->viewport.GetHeight(),
						znear, mocCam.determinant, mocWidth, mocHeight ) )
				{
					vEntity->mocCulled += 1;
					surfaceDirectlyVisible = false;
				}
			}
		}
#endif // #if defined(USE_INTRINSICS_SSE)

		//--------------------------
		// base drawing surface
		//--------------------------
		const float* shaderRegisters = NULL;
		drawSurf_t* baseDrawSurf = NULL;
		bool baseLinked = false;									// track F: only a surface linked to the view can hold a run
		if( surfaceDirectlyVisible && surfDraws )
		{
			//puncho - static arena (P2b.1.8): a stale static handle (its segment reset since) fails CacheIsCurrent, which
			// counts it in staticStaleHandles, and is re-uploaded here into this frame's buffers, never drawn
			// make sure we have an ambient cache and all necessary normals / tangents
			if( !vertexCache.CacheIsCurrent( tri->indexCache ) )
			{
				tri->indexCache = vertexCache.AllocIndex( tri->indexes, tri->numIndexes );
			}

			if( !vertexCache.CacheIsCurrent( tri->ambientCache ) )
			{
				// we are going to use it for drawing, so make sure we have the tangents and normals
				if( shader->ReceivesLighting() && !tri->tangentsCalculated )
				{
					assert( tri->staticModelWithJoints == NULL );
					R_DeriveTangents( tri );

					// RB: this was hit by parametric particle models ..
					//assert( false );	// this should no longer be hit
					// RB end
				}
				tri->ambientCache = vertexCache.AllocVertex( tri->verts, tri->numVerts );
			}

			// add the surface for drawing
			// we can re-use some of the values for light interaction surfaces
			baseDrawSurf = ( drawSurf_t* )R_FrameAlloc( sizeof( *baseDrawSurf ), FRAME_ALLOC_DRAW_SURFACE );
			baseDrawSurf->frontEndGeo = tri;
			baseDrawSurf->space = vEntity;
			baseDrawSurf->scissorRect = vEntity->scissorRect;
			baseDrawSurf->extraGLState = 0;
			// ---- TRACK T ( WP-T1 ) + WP-SFX1 (SFX-D6) ----
			baseDrawSurf->softParticle = tri->particleQuads ? 1 : 0;
			baseDrawSurf->particleStripFrames = tri->particleStripFrames;
			baseDrawSurf->gxBufferHandle = clothGxHandle;
			baseDrawSurf->decalProjId = surfDecalProjId;
			byte baseSurfFlags = ( ( surfDecalProjId != 0 ) ? SURF_FLAG_DECAL_PROJ : 0 )
								 | ( tri->particleQuads ? SURF_FLAG_PARTICLE_QUAD : 0 )
								 | ( ( ( entityDef->parms.entityFlags & RE_FLAG_PROJECTILE ) != 0 ) ? SURF_FLAG_PROJECTILE : 0 );
			if( worldHasEmissiveProxies && worldAreaNum >= 0 && entityDef->world->IsAreaSurfaceCoveredByEmissiveProxy( worldAreaNum, surfaceNum ) )
			{
				baseSurfFlags |= SURF_FLAG_SKIP_EMISSIVE_BAKE;
			}
			// OA-06 + 1A-P2-3: tighten splat promotion to per-surface world AABB intersection (guarding cleared tri->bounds)
			if( vEntity->hasWorldSplats && shader->Coverage() != MC_TRANSLUCENT && shader->Deform() == DFRM_NONE && !tri->particleQuads && !tri->bounds.IsCleared() && viewDef->renderWorld != NULL )
			{
				idBounds surfWorldBounds;
				for( int r = 0; r < 3; ++r )
				{
					float mn = entityDef->modelMatrix[3 * 4 + r];
					float mx = mn;
					for( int c = 0; c < 3; ++c )
					{
						const float e = entityDef->modelMatrix[c * 4 + r] * tri->bounds[0][c];
						const float f = entityDef->modelMatrix[c * 4 + r] * tri->bounds[1][c];
						if( e < f )
						{
							mn += e;
							mx += f;
						}
						else
						{
							mn += f;
							mx += e;
						}
					}
					surfWorldBounds[0][r] = mn;
					surfWorldBounds[1][r] = mx;
				}
				if( viewDef->renderWorld->BoundsTouchWorldSplats( -1, surfWorldBounds ) )
				{
					baseSurfFlags |= SURF_FLAG_HAS_SPLATS;
				}
			}
			baseDrawSurf->surfFlags = baseSurfFlags;
			baseDrawSurf->pprPanelId = 0;
			// ---- END TRACK T ----

			baseDrawSurf->material = shader;
			baseDrawSurf->sort = shader->GetSort();
			baseDrawSurf->shaderRegisters = getShaderRegs( shader, emissivePanel );

			shaderRegisters = baseDrawSurf->shaderRegisters;

			// Check for deformations (eyeballs, flares, etc)
			const deform_t shaderDeform = shader->Deform();
			if( shaderDeform != DFRM_NONE )
			{
				drawSurf_t* deformDrawSurf = R_DeformDrawSurf( baseDrawSurf );
				if( deformDrawSurf != NULL )
				{
					// any deforms may have created multiple draw surfaces
					for( drawSurf_t* surf = deformDrawSurf, * next = NULL; surf != NULL; surf = next )
					{
						next = surf->nextOnLight;

						surf->linkChain = NULL;
						surf->nextOnLight = vEntity->drawSurfs;
						vEntity->drawSurfs = surf;
					}
				}
			}

			// Most deform source surfaces do not need to be rendered.
			// However, particles are rendered in conjunction with the source surface.
			if( shaderDeform == DFRM_NONE || shaderDeform == DFRM_PARTICLE || shaderDeform == DFRM_PARTICLE2 )
			{
				// copy verts and indexes to this frame's hardware memory if they aren't already there
				if( !vertexCache.CacheIsCurrent( tri->ambientCache ) )
				{
					tri->ambientCache = vertexCache.AllocVertex( tri->verts, tri->numVerts );
				}
				if( !vertexCache.CacheIsCurrent( tri->indexCache ) )
				{
					tri->indexCache = vertexCache.AllocIndex( tri->indexes, tri->numIndexes );
				}

				if( R_SetupDrawSurfJoints( baseDrawSurf, tri, shader ) )
				{
					if( isMainMotionView && isMotionTrackedEntity && !skinHistoryResolved && baseDrawSurf->jointCache != 0 && tri->staticModelWithJoints != NULL )
					{
						R_TrackSkinnedMotionHistory( entityDef, vEntity, viewDef, tri->staticModelWithJoints, baseDrawSurf->jointCache );
						skinHistoryResolved = true;
					}

					baseDrawSurf->numIndexes = tri->numIndexes;
					baseDrawSurf->ambientCache = tri->ambientCache;
					baseDrawSurf->indexCache = tri->indexCache;

					// ---- TRACK T ( WP-T2 ): the near-camera cull of a .prt surface, per view on its index list: the snapshot's
					// vertices are shared by every view of the frame, so they are never touched ----
					if( tri->particleQuads && shaderDeform == DFRM_NONE && tri->staticModelWithJoints == NULL )
					{
						float nearBaseDepth = 0.0f, nearThreshold = 0.0f;
						idVec3 nearLocalForward( vec3_zero );
						if( R_SoftParticleNearCullSetup( vEntity, renderEntity, viewDef, shader, nearBaseDepth, nearLocalForward, nearThreshold ) )
						{
							const int culled = R_SoftParticleCullNearIndexes( baseDrawSurf, tri, nearBaseDepth, nearLocalForward, nearThreshold );
							if( culled > 0 )
							{
								tr.softParticleQuadsCulled.Add( culled );
							}
						}
					}
					// ---- END TRACK T ----

					baseDrawSurf->linkChain = NULL;		// link to the view
					baseLinked = true;
					baseDrawSurf->nextOnLight = vEntity->drawSurfs;
					vEntity->drawSurfs = baseDrawSurf;
				}
			}

			// RB: use area the surface is in because a model can span multiple areas #965
			baseDrawSurf->area = NULL;

			if( shader->ReceivesLighting() )
			{
				if( entityDef->entityRefs != NULL && entityDef->entityRefs->ownerNext == NULL )
				{
					// WP-G2: single-area entities skip per-surface bounds transform and PointInArea walk
					areaReference_t* ref = entityDef->entityRefs;
					idImage* lightGridImage = ref->area->lightGrid.irradianceImage;
					if( ref->area->lightGrid.lightGridPoints.Num() && lightGridImage != NULL && !lightGridImage->IsDefaulted() )
					{
						baseDrawSurf->area = ref->area;
					}
				}
				else
				{
					idVec3 surfaceCenter;
					idVec3 triCenter = tri->bounds.GetCenter();

					idRenderMatrix modelRenderMatrix;
					idRenderMatrix::CreateFromOriginAxis( renderEntity->origin, renderEntity->axis, modelRenderMatrix );
					modelRenderMatrix.TransformPoint( triCenter, surfaceCenter );

					idRenderWorldLocal* areaWorld = ( entityDef->world != NULL ) ? entityDef->world : tr.viewDef->renderWorld;
					int surfaceArea = ( areaWorld != NULL ) ? areaWorld->PointInArea( surfaceCenter ) : -1;

					for( areaReference_t* ref = entityDef->entityRefs; ref != NULL; ref = ref->ownerNext )
					{
						// TRACK J ( WP-J29, review 13 ): the baked atlas, read by the front end's jobs; the live copy is the back end's
						idImage* lightGridImage = ref->area->lightGrid.irradianceImage;

						if( surfaceArea == ref->area->areaNum && ref->area->lightGrid.lightGridPoints.Num() && lightGridImage != NULL && !lightGridImage->IsDefaulted() )
						{
							baseDrawSurf->area = ref->area;
							break;
						}
					}

					// RB: use first valid lightgrid
					// this would be wrong but less wrong than a flickering env_probe fallback
					if( baseDrawSurf->area == NULL )
					{
						for( areaReference_t* ref = entityDef->entityRefs; ref != NULL; ref = ref->ownerNext )
						{
							idImage* lightGridImage = ref->area->lightGrid.irradianceImage;		// TRACK J ( WP-J29, review 13 )

							if( ref->area->lightGrid.lightGridPoints.Num() && lightGridImage != NULL && !lightGridImage->IsDefaulted() )
							{
								baseDrawSurf->area = ref->area;
								break;
							}
						}
					}
				}

#if 0
				// show which area the surface is coming from
				//if( baseDrawSurf->area == NULL )
				{
					idBounds surfaceBounds;
					if( gpuSkinned )
					{
						surfaceBounds = vEntity->entityDef->localReferenceBounds;
					}
					else
					{
						surfaceBounds = tri->bounds;
					}

					idRenderMatrix modelRenderMatrix;
					idRenderMatrix::CreateFromOriginAxis( renderEntity->origin, renderEntity->axis, modelRenderMatrix );

					idRenderMatrix inverseBaseModelProject;
					idRenderMatrix::OffsetScaleForBounds( modelRenderMatrix, surfaceBounds, inverseBaseModelProject );

					// NOTE: unit cube instead of zeroToOne cube
					idVec4* verts = tr.maskedUnitCubeVerts;
					idVec4 triVerts[8];

					for( int i = 0; i < 8; i++ )
					{
						// transform to clip space
						inverseBaseModelProject.TransformPoint( verts[i], triVerts[i] );
					}

					static idVec4 colors[] = { colorBrown, colorBlue, colorCyan, colorGreen, colorYellow, colorRed, colorWhite };
					idVec4 color = colors[surfaceArea & 7];

					if( baseDrawSurf->area == NULL )
					{
						color = colorPurple;
					}

					// same as idRenderWorldLocal::DebugBox
					const int lifetime = 0;
					for( int i = 0; i < 4; i++ )
					{
						tr.viewDef->renderWorld->DebugLine( color, triVerts[i].ToVec3(), triVerts[( i + 1 ) & 3].ToVec3(), lifetime );
						tr.viewDef->renderWorld->DebugLine( color, triVerts[4 + i].ToVec3(), triVerts[4 + ( ( i + 1 ) & 3 )].ToVec3(), lifetime );
						tr.viewDef->renderWorld->DebugLine( color, triVerts[i].ToVec3(), triVerts[4 + i].ToVec3(), lifetime );
					}

					tr.viewDef->renderWorld->DebugAxis( surfaceCenter, renderEntity->axis );
				}
#endif
			}
		}

		// ---- TRACK F: the lights this surface's loop visits ( F7 ) ----
		// A surface that can give neither a lit surface nor a shadow skips the loop ( review O2-10: the loop body's own
		// tests, taken before it ). Else its own lights that this entity has from the view, then the dynamic ones.
		// Each light comes once: a surface's list holds a light once, and a light is static or dynamic for the entity
		int numWork = 0;
		const bool surfaceMayLight = addInteractions && surfaceDirectlyVisible && !isShadowProxy && shader->ReceivesLighting();
		const bool surfaceMayShadow = surfCastsShadow && !entityDef->parms.noShadow;
		if( surfaceMayLight || surfaceMayShadow )
		{
			if( numStaticSlots > 0 )
			{
				const surfLightList_t& list = surfLights->lists[surfaceNum];
				for( int i = 0; i < list.num && numWork < numStaticSlots; i++ )
				{
					const int slot = R_SurfLightSlot( staticSlots, numStaticSlots, list.refs[i].lightIndex );
					if( slot >= 0 )
					{
						workSlots[numWork] = slot;
						workRefs[numWork] = &list.refs[i];
						numWork++;
					}
				}
			}
			for( int i = 0; i < numDynamicSlots; i++ )
			{
				workSlots[numWork] = dynamicSlots[i];
				workRefs[numWork] = NULL;
				numWork++;
			}
		}
		vEntity->surfLightPairs += numWork;		// F7a's column: the pairs the loop below visits
		// ---- END TRACK F ----

		//----------------------------------------
		// add all light interactions
		//----------------------------------------
		for( int work = 0; work < numWork; work++ )
		{
			viewLight_t* vLight = contactedLights[workSlots[work]];
			const idRenderLightLocal* lightDef = vLight->lightDef;

			// a static interaction that was calculated accurately, or NULL ( track F, F7: the surface's own ref )
			const surfLightRef_t* surfInter = workRefs[work];
			if( surfInter == NULL )
			{
				// try to do a more precise cull of this model surface to the light
				if( R_CullModelBoundsToLight( lightDef, surfCullBounds, entityDef->modelRenderMatrix ) )
				{
					continue;
				}
			}

			// "invisible ink" lights and shaders (imp spawn drawing on walls, etc)
			if( shader->Spectrum() != lightDef->lightShader->Spectrum() )
			{
				continue;
			}

			//--------------------------
			// surface light interactions
			//--------------------------

			if( addInteractions && surfaceDirectlyVisible && !isShadowProxy && shader->ReceivesLighting() )
			{
				// static interactions can commonly find that no triangles from a surface
				// contact the light, even when the total model does
				//puncho - static arena (P2b.1.8): stage 4 inherits this: the light tris' static index cache (segment 1)
				// is used without CacheIsCurrent's generation test; P2b.4.11 adds it
				if( surfInter == NULL || surfInter->lightTrisIndexCache > 0 )
				{
					// make sure we have a valid shader register even if we didn't generate a drawn mesh above
					if( shaderRegisters == NULL )
					{
						shaderRegisters = getShaderRegs( shader, emissivePanel );
					}

					// ---- TRACK F: the pair is listed on the base surface instead of getting a lit surface ( C5, C13 ) ----
					// The tests above ( the spectrum, the static interaction's empty triangle list, the entity's interaction
					// state ) all ran, so every exclusion the job applies is in the run. The shadow surface below is made
					// either way: a listed pair keeps its caster ( D9 )
					const int pairListed = ( shaderRegisters != NULL ) ? R_LightListTakePair( viewDef, vLight, shader, baseLinked ? baseDrawSurf : NULL, numWork ) : LL_PAIR_LEGACY;		// F7: the run sized by the surface ( review O2-11 )
					// ---- END TRACK F ----
					if( shaderRegisters != NULL && pairListed != LL_PAIR_LISTED )
					{
						// create a drawSurf for this interaction
						drawSurf_t* lightDrawSurf = ( drawSurf_t* )R_FrameAlloc( sizeof( *lightDrawSurf ), FRAME_ALLOC_DRAW_SURFACE );
						lightDrawSurf->gxBufferHandle = clothGxHandle;
						lightDrawSurf->decalProjId = 0;
						lightDrawSurf->surfFlags = 0;
						lightDrawSurf->pprPanelId = 0;
						if( pairListed == LL_PAIR_TWIN )
						{
							lightDrawSurf->lightList = ( lightListSurface_t* )&lightListTwinMark;	// track F: the difference view's copy of a listed pair ( D49 ); read only
						}

						if( clothGxHandle != 0 )
						{
							if( !vertexCache.CacheIsCurrent( tri->indexCache ) )
							{
								tri->indexCache = vertexCache.AllocIndex( tri->indexes, tri->numIndexes );
							}
							lightDrawSurf->numIndexes = tri->numIndexes;
							lightDrawSurf->indexCache = tri->indexCache;
						}
						else if( surfInter != NULL )
						{
							// optimized static interaction
							lightDrawSurf->numIndexes = surfInter->numLightTrisIndexes;
							lightDrawSurf->indexCache = surfInter->lightTrisIndexCache;
						}
						else
						{
							// throw the entire source surface at it without any per-triangle culling
							lightDrawSurf->numIndexes = tri->numIndexes;
							lightDrawSurf->indexCache = tri->indexCache;
						}

						lightDrawSurf->ambientCache = tri->ambientCache;
						// track F ( F7k ): the block went stale and the surface's own vertexes were copied this frame: its light tris
						// count from the block, so the surface's own indexes ( copied with them ) are drawn whole
						if( surfInter != NULL && tri->staticBlockVertex > 0 && !vertexCache.CacheIsStatic( tri->ambientCache ) )
						{
							if( !vertexCache.CacheIsCurrent( tri->indexCache ) )
							{
								tri->indexCache = vertexCache.AllocIndex( tri->indexes, tri->numIndexes );
							}
							lightDrawSurf->numIndexes = tri->numIndexes;
							lightDrawSurf->indexCache = tri->indexCache;
						}
						lightDrawSurf->frontEndGeo = tri;
						lightDrawSurf->space = vEntity;
						lightDrawSurf->material = shader;
						lightDrawSurf->extraGLState = 0;
						lightDrawSurf->scissorRect = vLight->scissorRect; // interactionScissor;
						lightDrawSurf->sort = 0.0f;
						lightDrawSurf->shaderRegisters = shaderRegisters;

						if( R_SetupDrawSurfJoints( lightDrawSurf, tri, shader ) )
						{
							// Determine which linked list to add the light surface to.
							// There will only be localSurfaces if the light casts shadows and
							// there are surfaces with NOSELFSHADOW.
							if( shader->Coverage() == MC_TRANSLUCENT )
							{
								lightDrawSurf->linkChain = &vLight->translucentInteractions;
							}
							else if( !lightDef->parms.noShadows && shader->TestMaterialFlag( MF_NOSELFSHADOW ) )
							{
								lightDrawSurf->linkChain = &vLight->localInteractions;
							}
							else
							{
								lightDrawSurf->linkChain = &vLight->globalInteractions;
							}
							lightDrawSurf->nextOnLight = vEntity->drawSurfs;
							vEntity->drawSurfs = lightDrawSurf;
						}
					}
				}
			}

			//--------------------------
			// surface shadows
			//--------------------------

#if 1
			if( !surfCastsShadow )
			{
				continue;
			}
#else
			// Steel Storm 2 behaviour - this destroys many alpha tested shadows in vanilla BFG

			// motorsep 11-08-2014; if r_forceShadowMapsOnAlphaTestedSurfaces is 0 when shadow mapping is on,
			// don't render shadows from all alphaTest surfaces.
			// Useful as global performance booster for old GPUs to disable shadows from grass/foliage/etc.
			if( r_useShadowMapping.GetBool() )
			{
				if( shader->Coverage() == MC_PERFORATED )
				{
					if( !r_forceShadowMapsOnAlphaTestedSurfaces.GetBool() )
					{
						continue;
					}
				}
			}

			// if material has "noShadows" global key
			if( !shader->SurfaceCastsShadow() )
			{
				// motorsep 11-08-2014; if r_forceShadowMapsOnAlphaTestedSurfaces is 1 when shadow mapping is on,
				// check if a surface IS NOT alphaTested and has "noShadows" global key;
				// or if a surface IS alphaTested and has "noShadows" global key;
				// if either is true, don't make surfaces cast shadow maps.
				if( r_useShadowMapping.GetBool() )
				{
					if( shader->Coverage() != MC_PERFORATED && shader->TestMaterialFlag( MF_NOSHADOWS ) )
					{
						continue;
					}
					else if( shader->Coverage() == MC_PERFORATED && shader->TestMaterialFlag( MF_NOSHADOWS ) )
					{
						continue;
					}
				}
				else
				{
					continue;
				}
			}
#endif

			if( !lightDef->LightCastsShadows() )
			{
				continue;
			}

			// some entities, like view weapons, don't cast any shadows
			if( entityDef->parms.noShadow )
			{
				continue;
			}

			// No shadow if it's suppressed for this light.
			if( entityDef->parms.suppressShadowInLightID && entityDef->parms.suppressShadowInLightID == lightDef->parms.lightId )
			{
				continue;
			}


			// RB: draw shadow occluder using shadow mapping
			// OPTIMIZE: check if projected occluder box intersects the view
			//
			//if( addInteractions && surfaceDirectlyVisible && shader->ReceivesLighting() )
			{
				// static interactions can commonly find that no triangles from a surface
				// contact the light, even when the total model does
				//puncho - static arena (P2b.1.8): stage 4 inherits this: the light tris' static index cache (segment 1)
				// is used without CacheIsCurrent's generation test; P2b.4.11 adds it
				if( surfInter == NULL || surfInter->lightTrisIndexCache > 0 )
				{
					// create a drawSurf for this interaction
					drawSurf_t* shadowDrawSurf = ( drawSurf_t* )R_FrameAlloc( sizeof( *shadowDrawSurf ), FRAME_ALLOC_DRAW_SURFACE );
					shadowDrawSurf->gxBufferHandle = clothGxHandle;
					shadowDrawSurf->decalProjId = 0;
					shadowDrawSurf->surfFlags = 0;
					shadowDrawSurf->pprPanelId = 0;

					if( clothGxHandle != 0 )
					{
						if( !vertexCache.CacheIsCurrent( tri->indexCache ) )
						{
							tri->indexCache = vertexCache.AllocIndex( tri->indexes, tri->numIndexes );
						}
						shadowDrawSurf->numIndexes = tri->numIndexes;
						shadowDrawSurf->indexCache = tri->indexCache;
					}
					else if( surfInter != NULL )
					{
						// optimized static interaction
						shadowDrawSurf->numIndexes = surfInter->numLightTrisIndexes;
						shadowDrawSurf->indexCache = surfInter->lightTrisIndexCache;
					}
					else
					{
						// make sure we have an ambient cache and all necessary normals / tangents
						if( !vertexCache.CacheIsCurrent( tri->indexCache ) )
						{
							tri->indexCache = vertexCache.AllocIndex( tri->indexes, tri->numIndexes );
						}

						// throw the entire source surface at it without any per-triangle culling
						shadowDrawSurf->numIndexes = tri->numIndexes;
						shadowDrawSurf->indexCache = tri->indexCache;
					}

					if( !vertexCache.CacheIsCurrent( tri->ambientCache ) )
					{
						// we are going to use it for drawing, so make sure we have the tangents and normals
						if( shader->ReceivesLighting() && !tri->tangentsCalculated )
						{
							assert( tri->staticModelWithJoints == NULL );
							R_DeriveTangents( tri );

							// RB: this was hit by parametric particle models ..
							//assert( false );	// this should no longer be hit
							// RB end
						}
						tri->ambientCache = vertexCache.AllocVertex( tri->verts, tri->numVerts );
					}

					shadowDrawSurf->ambientCache = tri->ambientCache;
					// track F ( F7k ): as the lit surface's: a stale block's surface draws its own indexes
					if( surfInter != NULL && tri->staticBlockVertex > 0 && !vertexCache.CacheIsStatic( tri->ambientCache ) )
					{
						if( !vertexCache.CacheIsCurrent( tri->indexCache ) )
						{
							tri->indexCache = vertexCache.AllocIndex( tri->indexes, tri->numIndexes );
						}
						shadowDrawSurf->numIndexes = tri->numIndexes;
						shadowDrawSurf->indexCache = tri->indexCache;
					}
					shadowDrawSurf->frontEndGeo = tri;
					shadowDrawSurf->space = vEntity;
					shadowDrawSurf->material = shader;
					shadowDrawSurf->extraGLState = 0;
					shadowDrawSurf->scissorRect = vLight->scissorRect; // interactionScissor;
					shadowDrawSurf->sort = 0.0f;
					//shadowDrawSurf->shaderRegisters = baseDrawSurf->shaderRegisters; // TODO FIXME

					if( shader->Coverage() == MC_PERFORATED )
					{
						if( shaderRegisters == NULL )
						{
							shaderRegisters = getShaderRegs( shader, emissivePanel );
						}
						shadowDrawSurf->material = shader;
						shadowDrawSurf->sort = shader->GetSort();
						shadowDrawSurf->shaderRegisters = shaderRegisters;
					}

					if( R_SetupDrawSurfJoints( shadowDrawSurf, tri, shader ) )
					{
						R_AccumulateShadowSideStats( viewDef, vEntity, vLight, tri );

						// determine which linked list to add the shadow surface to

						//shadowDrawSurf->linkChain = shader->TestMaterialFlag( MF_NOSELFSHADOW ) ? &vLight->localShadows : &vLight->globalShadows;

						shadowDrawSurf->linkChain = &vLight->globalShadows;
						shadowDrawSurf->nextOnLight = vEntity->drawSurfs;

						vEntity->drawSurfs = shadowDrawSurf;
					}

				}
			}
			// RB end
		}
		if( baseLinked )
		{
			R_LightListFinishSurface( viewDef, baseDrawSurf );		// track F: the run becomes an ascending set and the path is chosen, here on the job
		}
	}

	if( isMainMotionView && isMotionTrackedEntity && !skinHistoryResolved && overlaySkinModel != NULL && overlayJointCache != 0 )
	{
		R_TrackSkinnedMotionHistory( entityDef, vEntity, viewDef, overlaySkinModel, overlayJointCache );
		skinHistoryResolved = true;
	}

	// WP-G2: emit shadow drawSurfs from coarser shadowModel when r_shadowModelLodBias chose one
	if( shadowModel != model && !entityDef->parms.noShadow && numContactedLights > 0 )
	{
		const bool shadowModelHasProxy = R_ModelHasShadowProxy( shadowModel, renderEntity, tr.primaryRenderView.globalMaterial );
		for( int surfaceNum = 0; surfaceNum < shadowModel->NumSurfaces(); surfaceNum++ )
		{
			const modelSurface_t* surf = shadowModel->Surface( surfaceNum );
			srfTriangles_t* tri = surf->geometry;
			if( tri == NULL || tri->numIndexes == 0 )
			{
				continue;
			}
			const idMaterial* shader = surf->shader;
			if( shader == NULL )
			{
				continue;
			}
			if( !R_SurfaceLodVisible( shader, tri, entityDef->localReferenceBounds, localViewOrigin ) )
			{
				continue;
			}
			if( !shader->IsDrawn() && !shader->SurfaceCastsShadow() )
			{
				continue;
			}
			if( entityDef->parms.customShader != NULL )
			{
				if( shader->Deform() )
				{
					continue;
				}
				shader = entityDef->parms.customShader;
			}
			else if( entityDef->parms.customSkin )
			{
				shader = entityDef->parms.customSkin->RemapShaderBySkin( shader );
				if( shader == NULL || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
				{
					continue;
				}
			}
			if( tr.primaryRenderView.globalMaterial != NULL )
			{
				shader = tr.primaryRenderView.globalMaterial;
			}
			if( shadowModelHasProxy && !shader->IsShadowProxy() )
			{
				continue;
			}
			if( !shader->SurfaceCastsShadow() && !( r_forceShadowMapsOnAlphaTestedSurfaces.GetBool() && shader->Coverage() == MC_PERFORATED ) )
			{
				continue;
			}
			const uint16 shadowClothGxHandle = ( ( entityDef->parms.entityFlags & RE_FLAG_GPU_CLOTH ) != 0 && shader->Deform() == DFRM_NONE )
											   ? R_ClothResolveGxHandleForEntity( entityDef->parms.entityNum, viewDef->taaFrameCount, surfaceNum )
											   : 0;
			idBounds shadowSurfBounds = tri->bounds;
			if( r_windSway.GetBool() && shader->HasWindSway() && tri->staticModelWithJoints == NULL )
			{
				const float windPad = R_ComputeWindSwayCullPad( shader, viewDef->windIntensity );
				if( windPad > 0.0f )
				{
					shadowSurfBounds.ExpandSelf( windPad );
				}
			}
			const float* shadowRegs = NULL;
			for( int lightIdx = 0; lightIdx < numContactedLights; lightIdx++ )
			{
				viewLight_t* vLight = contactedLights[lightIdx];
				const idRenderLightLocal* lightDef = vLight->lightDef;
				if( !lightDef->LightCastsShadows() )
				{
					continue;
				}
				if( entityDef->parms.suppressShadowInLightID && entityDef->parms.suppressShadowInLightID == lightDef->parms.lightId )
				{
					continue;
				}
				if( shader->Spectrum() != lightDef->lightShader->Spectrum() )
				{
					continue;
				}
				if( R_CullModelBoundsToLight( lightDef, shadowSurfBounds, entityDef->modelRenderMatrix ) )
				{
					continue;
				}
				if( !vertexCache.CacheIsCurrent( tri->indexCache ) )
				{
					tri->indexCache = vertexCache.AllocIndex( tri->indexes, tri->numIndexes );
				}
				if( !vertexCache.CacheIsCurrent( tri->ambientCache ) )
				{
					if( shader->ReceivesLighting() && !tri->tangentsCalculated )
					{
						assert( tri->staticModelWithJoints == NULL );
						R_DeriveTangents( tri );
					}
					tri->ambientCache = vertexCache.AllocVertex( tri->verts, tri->numVerts );
				}
				drawSurf_t* shadowDrawSurf = ( drawSurf_t* )R_FrameAlloc( sizeof( *shadowDrawSurf ), FRAME_ALLOC_DRAW_SURFACE );
				shadowDrawSurf->gxBufferHandle = shadowClothGxHandle;
				shadowDrawSurf->decalProjId = 0;
				shadowDrawSurf->surfFlags = SURF_FLAG_NO_PRESKIN;
				shadowDrawSurf->pprPanelId = 0;
				shadowDrawSurf->numIndexes = tri->numIndexes;
				shadowDrawSurf->indexCache = tri->indexCache;
				shadowDrawSurf->ambientCache = tri->ambientCache;
				shadowDrawSurf->frontEndGeo = tri;
				shadowDrawSurf->space = vEntity;
				shadowDrawSurf->material = shader;
				shadowDrawSurf->extraGLState = 0;
				shadowDrawSurf->scissorRect = vLight->scissorRect;
				shadowDrawSurf->sort = 0.0f;
				if( shader->Coverage() == MC_PERFORATED )
				{
					if( shadowRegs == NULL )
					{
						shadowRegs = getShaderRegs( shader, NULL );
					}
					shadowDrawSurf->material = shader;
					shadowDrawSurf->sort = shader->GetSort();
					shadowDrawSurf->shaderRegisters = shadowRegs;
				}
				if( R_SetupDrawSurfJoints( shadowDrawSurf, tri, shader ) )
				{
					R_AccumulateShadowSideStats( viewDef, vEntity, vLight, tri );
					shadowDrawSurf->linkChain = &vLight->globalShadows;
					shadowDrawSurf->nextOnLight = vEntity->drawSurfs;
					vEntity->drawSurfs = shadowDrawSurf;
				}
			}
		}
	}
}

void R_AddSingleModel( viewEntity_t* vEntity )
{
	if( unlikely( r_frontendCensus.GetBool() ) )
	{
		frontendModelJobCensusScope_t< true > feCensus;
		R_AddSingleModel_Core< true >( vEntity, feCensus );
	}
	else
	{
		frontendModelJobCensusScope_t< false > feCensus;
		R_AddSingleModel_Core< false >( vEntity, feCensus );
	}
}

REGISTER_PARALLEL_JOB( R_AddSingleModel, "R_AddSingleModel" );

void R_AddModelBatch( addModelBatch_t* batch )
{
	if( unlikely( r_frontendCensus.GetBool() ) )
	{
		frontendModelJobCensusScope_t< true > feCensus;
		for( int i = 0; i < batch->count; i++ )
		{
			R_AddSingleModel_Core< true >( batch->entities[ i ], feCensus );
		}
	}
	else
	{
		frontendModelJobCensusScope_t< false > feCensus;
		for( int i = 0; i < batch->count; i++ )
		{
			R_AddSingleModel_Core< false >( batch->entities[ i ], feCensus );
		}
	}
}

REGISTER_PARALLEL_JOB( R_AddModelBatch, "R_AddModelBatch" );

