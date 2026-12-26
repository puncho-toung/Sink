/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2024 Robert Beckebans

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
#include <vector>

float R_MocNearRadius( const viewDef_t* view )
{
	const idRenderMatrix& projection = view->unjitteredProjectionRenderMatrix;
	const float zNear = r_znear.GetFloat() * ( view->renderView.cramZNear ? 0.25f : 1.0f );
	const float tx = ( 1.0f + idMath::Fabs( projection[0][2] ) ) / projection[0][0];
	const float ty = ( 1.0f + idMath::Fabs( projection[1][2] ) ) / projection[1][1];
	return zNear * idMath::Sqrt( 1.0f + tx * tx + ty * ty );
}

void R_MocNearCamera( const idVec3& origin, const idMat3& axis, const idVec3& vieworg, float nearRadius, mocNearCamera_t& out )
{
	const float determinant = axis[0] * axis[1].Cross( axis[2] );
	out.determinant = determinant;
	if( idMath::Fabs( determinant ) < 1e-10f )
	{
		out.degenerate = true;
		out.localEye.Zero();
		out.localReach.Zero();
		out.invPerpScale.Zero();
		return;
	}
	out.degenerate = false;
	const float absDet = idMath::Fabs( determinant );
	const idVec3 delta = vieworg - origin;
	for( int i = 0; i < 3; i++ )
	{
		// Solve the scaled model axis rather than assuming an orthonormal rotation.
		const idVec3 normal = axis[( i + 1 ) % 3].Cross( axis[( i + 2 ) % 3] );
		out.localEye[i] = ( delta * normal ) / determinant;
		const float invScale = normal.Length() / absDet;
		out.invPerpScale[i] = invScale;
		out.localReach[i] = nearRadius * invScale;
	}
}

bool R_MocBoxNearCamera( const idBounds& bounds, const mocNearCamera_t& cam )
{
	if( cam.degenerate )
	{
		return true;
	}
	for( int i = 0; i < 3; i++ )
	{
		if( cam.localEye[i] < bounds[0][i] - cam.localReach[i] || cam.localEye[i] > bounds[1][i] + cam.localReach[i] )
		{
			return false;
		}
	}
	return true;
}

bool R_MocNearBounds( const idBounds& bounds, const idVec3& origin, const idMat3& axis, const viewDef_t* view )
{
	mocNearCamera_t cam;
	R_MocNearCamera( origin, axis, view->renderView.vieworg, R_MocNearRadius( view ), cam );
	return R_MocBoxNearCamera( bounds, cam );
}

#if defined(USE_INTRINSICS_SSE)
bool R_MocTestBox( const idRenderMatrix& boxToClip, const idVec4* cubeVerts, const idBounds& localBounds,
				   const idScreenRect& scissorRect, int viewWidth, int viewHeight, float zNear,
				   float axisDet, unsigned int mocWidth, unsigned int mocHeight )
{
	if( tr.maskedOcclusionCulling == NULL || mocWidth == 0 || mocHeight == 0 )
	{
		return true;
	}

	idVec4 triVerts[8];
	float wmin = idMath::INFINITUM;
	float ndcMinX = idMath::INFINITUM, ndcMinY = idMath::INFINITUM;
	float ndcMaxX = -idMath::INFINITUM, ndcMaxY = -idMath::INFINITUM;
	unsigned int clipMask = 0;

	for( int i = 0; i < 8; i++ )
	{
		boxToClip.TransformPoint( cubeVerts[i], triVerts[i] );
		const float x = triVerts[i].x;
		const float y = triVerts[i].y;
		const float w = triVerts[i].w;
		wmin = Min( wmin, w );

		if( w <= zNear )
		{
			clipMask |= MaskedOcclusionCulling::CLIP_PLANE_NEAR;
		}
		if( x < -w )
		{
			clipMask |= MaskedOcclusionCulling::CLIP_PLANE_LEFT;
		}
		if( x > w )
		{
			clipMask |= MaskedOcclusionCulling::CLIP_PLANE_RIGHT;
		}
		if( y < -w )
		{
			clipMask |= MaskedOcclusionCulling::CLIP_PLANE_BOTTOM;
		}
		if( y > w )
		{
			clipMask |= MaskedOcclusionCulling::CLIP_PLANE_TOP;
		}
		if( w > zNear )
		{
			const float invW = 1.0f / w;
			const float nx = x * invW;
			const float ny = y * invW;
			ndcMinX = Min( ndcMinX, nx );
			ndcMaxX = Max( ndcMaxX, nx );
			ndcMinY = Min( ndcMinY, ny );
			ndcMaxY = Max( ndcMaxY, ny );
		}
	}

	// Broadphase TestRect when all 8 corners sit in front of zNear.
	// Dilate by 1 full MOC pixel (2 / mocDim in NDC) so TAA jitter, half-res rasterization,
	// and TestRect cvttps truncation cannot falsely cull thin or subpixel geometry.
	if( wmin > zNear )
	{
		const float dilX = 2.0f / float( mocWidth );
		const float dilY = 2.0f / float( mocHeight );
		float rectMinX = Max( -1.0f, ndcMinX - dilX );
		float rectMaxX = Min( 1.0f, ndcMaxX + dilX );
		float rectMinY = Max( -1.0f, ndcMinY - dilY );
		float rectMaxY = Min( 1.0f, ndcMaxY + dilY );

		if( !scissorRect.IsEmpty() && viewWidth > 0 && viewHeight > 0 )
		{
			const float scisMinX = -1.0f + 2.0f * float( scissorRect.x1 - 1 ) / float( viewWidth ) - dilX;
			const float scisMaxX = -1.0f + 2.0f * float( scissorRect.x2 + 2 ) / float( viewWidth ) + dilX;
			const float scisMinY = -1.0f + 2.0f * float( scissorRect.y1 - 1 ) / float( viewHeight ) - dilY;
			const float scisMaxY = -1.0f + 2.0f * float( scissorRect.y2 + 2 ) / float( viewHeight ) + dilY;
			rectMinX = Max( rectMinX, scisMinX );
			rectMaxX = Min( rectMaxX, scisMaxX );
			rectMinY = Max( rectMinY, scisMinY );
			rectMaxY = Min( rectMaxY, scisMaxY );
		}

		if( rectMinX >= rectMaxX || rectMinY >= rectMaxY )
		{
			return false;
		}

#if MOC_MULTITHREADED
		if( tr.maskedOcclusionThreaded->TestRect( rectMinX, rectMinY, rectMaxX, rectMaxY, wmin ) != MaskedOcclusionCulling::VISIBLE )
#else
		if( tr.maskedOcclusionCulling->TestRect( rectMinX, rectMinY, rectMaxX, rectMaxY, wmin ) != MaskedOcclusionCulling::VISIBLE )
#endif
		{
			return false;
		}
	}

	int degenerateAxes = 0;
	for( int a = 0; a < 3; a++ )
	{
		if( ( localBounds[1][a] - localBounds[0][a] ) <= 1e-4f )
		{
			degenerateAxes++;
		}
	}
	if( degenerateAxes >= 2 )
	{
		// 1D line or 0D point box passed TestRect; zero-area triangles would falsely return OCCLUDED.
		return true;
	}

	MaskedOcclusionCulling::BackfaceWinding bfWinding;
	if( degenerateAxes == 1 || idMath::Fabs( axisDet ) < 1e-10f )
	{
		bfWinding = MaskedOcclusionCulling::BACKFACE_NONE;
	}
	else
	{
		bfWinding = ( axisDet > 0.0f ) ? MaskedOcclusionCulling::BACKFACE_CCW : MaskedOcclusionCulling::BACKFACE_CW;
	}

#if MOC_MULTITHREADED
	tr.maskedOcclusionThreaded->SetMatrix( NULL );
	const MaskedOcclusionCulling::CullingResult result = tr.maskedOcclusionThreaded->TestTriangles(
				( float* )triVerts, tr.maskedZeroOneCubeIndexes, 12, bfWinding, ( MaskedOcclusionCulling::ClipPlanes )clipMask );
#else
	const MaskedOcclusionCulling::CullingResult result = tr.maskedOcclusionCulling->TestTriangles(
				( float* )triVerts, tr.maskedZeroOneCubeIndexes, 12, NULL, bfWinding, ( MaskedOcclusionCulling::ClipPlanes )clipMask );
#endif
	return result == MaskedOcclusionCulling::VISIBLE;
}
#endif

static const float CHECK_BOUNDS_EPSILON = 1.0f;

/*
==================
R_SortViewEntities
==================
*/
viewEntity_t* R_SortViewEntities( viewEntity_t* vEntities )
{
	SCOPED_PROFILE_EVENT( "R_SortViewEntities" );

	// We want to avoid having a single AddModel for something complex be
	// the last thing processed and hurt the parallel occupancy, so
	// sort dynamic models first, _area models second (preserving nearest-first portal order via areasTail), then everything else.
	viewEntity_t* dynamics = NULL;
	viewEntity_t* areas = NULL;
	viewEntity_t* areasTail = NULL;
	viewEntity_t* others = NULL;
	for( viewEntity_t* vEntity = vEntities; vEntity != NULL; )
	{
		viewEntity_t* next = vEntity->next;
		const idRenderModel* model = vEntity->entityDef->parms.hModel;
		if( model->IsDynamicModel() != DM_STATIC )
		{
			vEntity->next = dynamics;
			dynamics = vEntity;
		}
		else if( model->IsStaticWorldModel() )
		{
			vEntity->next = areas;
			if( areasTail == NULL )
			{
				areasTail = vEntity;
			}
			areas = vEntity;
		}
		else
		{
			vEntity->next = others;
			others = vEntity;
		}
		vEntity = next;
	}

	// concatenate the lists
	viewEntity_t* all = others;

	if( areas != NULL )
	{
		// portal flood prepended nearest-first, so vEntities was farthest-first;
		// prepending onto areas reversed it once to nearest-first -> splice directly without reversing again
		areasTail->next = all;
		all = areas;
	}

	for( viewEntity_t* vEntity = dynamics; vEntity != NULL; )
	{
		viewEntity_t* next = vEntity->next;
		vEntity->next = all;
		all = vEntity;
		vEntity = next;
	}

	return all;
}

#if defined(USE_INTRINSICS_SSE)
struct mocOccluderCandidate_t
{
	srfTriangles_t*							tri;
	idRenderMatrix							mvpT;
	float									sortDistSqr;
	float									negBoundsDiagSqr;
	int										isWorldArea;
	int										orderIndex;
	bool									isDynamic;
	MaskedOcclusionCulling::BackfaceWinding	bfWinding;
};

static bool R_MocHasEnabledStage( const idMaterial* shader, const renderEntity_t* renderEntity, const viewDef_t* viewDef )
{
	const int numStages = shader->GetNumStages();
	if( numStages <= 0 )
	{
		return false;
	}

	const float* regs = shader->ConstantRegisters();
	float evaluatedRegs[MAX_EXPRESSION_REGISTERS];
	if( regs == NULL )
	{
		const float* shaderParms = renderEntity->shaderParms;
		float generatedShaderParms[MAX_ENTITY_SHADER_PARMS];
		if( unlikely( renderEntity->referenceShader != NULL ) )
		{
			float refRegs[MAX_EXPRESSION_REGISTERS];
			renderEntity->referenceShader->EvaluateRegisters( refRegs, renderEntity->shaderParms,
					viewDef->renderView.shaderParms,
					viewDef->renderView.time[renderEntity->timeGroup] * 0.001f, renderEntity->referenceSound );
			const shaderStage_t* pStage = ( renderEntity->referenceShader->GetNumStages() > 0 ) ? renderEntity->referenceShader->GetStage( 0 ) : NULL;
			memcpy( generatedShaderParms, renderEntity->shaderParms, sizeof( generatedShaderParms ) );
			if( pStage != NULL )
			{
				generatedShaderParms[0] = refRegs[pStage->color.registers[0]];
				generatedShaderParms[1] = refRegs[pStage->color.registers[1]];
				generatedShaderParms[2] = refRegs[pStage->color.registers[2]];
			}
			shaderParms = generatedShaderParms;
		}
		shader->EvaluateRegisters( evaluatedRegs, shaderParms, viewDef->renderView.shaderParms,
								   viewDef->renderView.time[renderEntity->timeGroup] * 0.001f, renderEntity->referenceSound );
		regs = evaluatedRegs;
	}

	for( int stage = 0; stage < numStages; stage++ )
	{
		if( regs[shader->GetStage( stage )->conditionRegister] != 0.0f )
		{
			return true;
		}
	}
	return false;
}

static const idMaterial* R_MocResolveSurfaceShader( const idMaterial* shader, const renderEntity_t* renderEntity )
{
	if( shader == NULL )
	{
		return NULL;
	}

	if( renderEntity->customShader != NULL )
	{
		if( shader->Deform() != DFRM_NONE )
		{
			return NULL;
		}
		shader = renderEntity->customShader;
	}
	else if( renderEntity->customSkin != NULL )
	{
		shader = renderEntity->customSkin->RemapShaderBySkin( shader );
		if( shader == NULL )
		{
			return NULL;
		}
		if( !shader->IsDrawn() && !shader->SurfaceCastsShadow() && !shader->IsOccluder() )
		{
			return NULL;
		}
	}

	if( tr.primaryRenderView.globalMaterial != NULL )
	{
		shader = tr.primaryRenderView.globalMaterial;
	}
	return shader;
}
#endif


/*
===================
R_CollectModelOccluders

Collects candidate occluder surfaces for front-to-back MOC fill.
===================
*/
#if defined(USE_INTRINSICS_SSE)
static void R_CollectModelOccluders( viewEntity_t* vEntity, std::vector<mocOccluderCandidate_t>& candidates )
{
	const viewDef_t* viewDef = tr.viewDef;

	idRenderEntityLocal* entityDef = vEntity->entityDef;
	const renderEntity_t* renderEntity = &entityDef->parms;

	if( viewDef->isXraySubview && entityDef->parms.xrayIndex == 1 )
	{
		return;
	}
	else if( !viewDef->isXraySubview && entityDef->parms.xrayIndex == 2 )
	{
		return;
	}
	if( ( renderEntity->entityFlags & ( RE_FLAG_GPU_CLOTH | RE_FLAG_DEBRIS_PIECE ) ) != 0 )
	{
		return;
	}

	SCOPED_PROFILE_EVENT( "R_RenderSingleModel" );

	// if the entity wasn't seen through a portal chain, it was added just for light shadows
	if( vEntity->scissorRect.IsEmpty() )
	{
		return;
	}

	//---------------------------
	// create a dynamic model if the geometry isn't static
	//---------------------------
	R_EnsureEntityDefCallback( entityDef, &viewDef->renderView );
	idRenderModel* model = R_EntityDefDynamicModel( entityDef );
	if( model == NULL || model->NumSurfaces() <= 0 )
	{
		return;
	}

	const float det = renderEntity->axis[0] * renderEntity->axis[1].Cross( renderEntity->axis[2] );
	if( idMath::Fabs( det ) < 1e-10f )
	{
		return;
	}

	//---------------------------
	// setup relative modelView / unjitteredMVP / cullMVP (jittered mvp is unused in MOC)
	//---------------------------
	const float modelDepthHack = R_ComputeViewModelDepthHack( viewDef, renderEntity, renderEntity->hModel );
	vEntity->modelDepthHack = modelDepthHack;
	vEntity->weaponDepthHack = renderEntity->weaponDepthHack;
	vEntity->skipMotionBlur = renderEntity->skipMotionBlur;
	vEntity->bloomStyle = renderEntity->bloomStyle;		// WP-J27: the source's own bloom, for the stage loop
	vEntity->noGlow = renderEntity->noGlow;				// WP-J21: the glow switch, read there too
	vEntity->isStaticWorldModel = ( renderEntity->hModel != NULL && renderEntity->hModel->IsStaticWorldModel() );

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
	R_MatrixMultiply( vEntity->modelMatrixRel, viewDef->worldSpace.modelViewMatrix, vEntity->modelViewMatrix );

	idRenderMatrix viewMat;
	idRenderMatrix::Transpose( *( idRenderMatrix* )vEntity->modelViewMatrix, viewMat );
	idRenderMatrix::Multiply( viewDef->unjitteredProjectionRenderMatrix, viewMat, vEntity->unjitteredMVP );

	idRenderMatrix cullMVP = vEntity->unjitteredMVP;
	if( renderEntity->weaponDepthHack )
	{
		idRenderMatrix::ApplyDepthHack( cullMVP );
	}
	if( modelDepthHack != 0.0f )
	{
		idRenderMatrix::ApplyModelDepthHack( cullMVP, modelDepthHack );
	}

	idRenderMatrix mvpT;
	idRenderMatrix::Transpose( vEntity->unjitteredMVP, mvpT );

	const idVec3 eye = renderOrigin.IsZero() ? viewDef->renderView.vieworg : ( idVec3d( viewDef->renderView.vieworg ) - renderOrigin ).ToVec3();
	R_GlobalPointToLocal( vEntity->modelMatrixRel, eye, vEntity->localViewOrigin );
	const idVec3& localViewOrigin = vEntity->localViewOrigin;

	extern idCVar r_lodMaterialDistance;

	// Scan after resolving customShader/customSkin so skin-remapped occluder materials activate occlusionSurface filtering.
	bool occlusionSurface = false;
	for( int surfaceNum = 0; surfaceNum < model->NumSurfaces(); surfaceNum++ )
	{
		const idMaterial* resolvedShader = R_MocResolveSurfaceShader( model->Surface( surfaceNum )->shader, renderEntity );
		if( resolvedShader != NULL && resolvedShader->IsOccluder() )
		{
			occlusionSurface = true;
			break;
		}
	}

	const bool isStaticWorld = model->IsStaticWorldModel();
	const bool isDynamicModel = ( renderEntity->hModel->IsDynamicModel() != DM_STATIC );
	const float minPixels = r_mocOccluderMinPixels.GetFloat();
	const float maxDist = r_mocOccluderMaxDist.GetFloat();
	const float maxDistSqr = Square( maxDist );

	for( int surfaceNum = 0; surfaceNum < model->NumSurfaces(); surfaceNum++ )
	{
		const modelSurface_t* surf = model->Surface( surfaceNum );

		if( r_singleSurface.GetInteger() >= 0 && surfaceNum != r_singleSurface.GetInteger() )
		{
			continue;
		}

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

		// Ignore non-drawn collision hulls before skin remap except explicit occluders.
		if( !shader->IsDrawn() && !shader->SurfaceCastsShadow() && !shader->IsOccluder() )
		{
			continue;
		}

		shader = R_MocResolveSurfaceShader( shader, renderEntity );
		if( shader == NULL )
		{
			continue;
		}

		// If the model has explicit occlusion surfaces, only rasterize those.
		if( occlusionSurface && !shader->IsOccluder() )
		{
			continue;
		}

		if( shader == NULL || shader->IsShadowProxy() )
		{
			continue;
		}

		const bool isExplicitOccluder = shader->IsOccluder();
		// H7: an intact non-world structural piece ( RE_FLAG_STRUCTURAL_OCCLUDER on a static model ) joins
		// the world's own opaque surfaces as an occluder; cloth, debris, callbacks, skinned, and LOD models are excluded
		const bool isStructuralFlagged = !isDynamicModel &&
			renderEntity->callback == NULL && renderEntity->joints == NULL && model->NumLods() == 0 &&
			( renderEntity->entityFlags & RE_FLAG_STRUCTURAL_OCCLUDER ) != 0 &&
			( renderEntity->entityFlags & ( RE_FLAG_GPU_CLOTH | RE_FLAG_DEBRIS_PIECE ) ) == 0;
		const bool isStructuralOpaque = ( isStaticWorld || isStructuralFlagged ) && shader->IsDrawn() && shader->Coverage() == MC_OPAQUE &&
										  !renderEntity->weaponDepthHack && modelDepthHack == 0.0f &&
										  shader->Deform() == DFRM_NONE && !( r_windSway.GetBool() && shader->HasWindSway() ) &&
										  !shader->TestMaterialFlag( MF_POLYGONOFFSET ) &&
										  !shader->IsPortalSky() && !shader->HasSubview();

		if( !isExplicitOccluder && !isStructuralOpaque )
		{
			continue;
		}

		// LOD surface distance check
		if( shader->IsLOD() )
		{
			idBounds localBounds = tri->bounds;
			if( tri->staticModelWithJoints || tri->isAutoChunked )
			{
				localBounds = entityDef->localReferenceBounds;
			}
			const float* bounds = localBounds.ToFloatPtr();
			idVec3 nearestPointOnBounds = localViewOrigin;
			nearestPointOnBounds.x = Max( nearestPointOnBounds.x, bounds[0] );
			nearestPointOnBounds.x = Min( nearestPointOnBounds.x, bounds[3] );
			nearestPointOnBounds.y = Max( nearestPointOnBounds.y, bounds[1] );
			nearestPointOnBounds.y = Min( nearestPointOnBounds.y, bounds[4] );
			nearestPointOnBounds.z = Max( nearestPointOnBounds.z, bounds[2] );
			nearestPointOnBounds.z = Min( nearestPointOnBounds.z, bounds[5] );
			const float distance = ( nearestPointOnBounds - localViewOrigin ).LengthFast();

			if( !shader->IsLODVisibleForDistance( distance, r_lodMaterialDistance.GetFloat() ) )
			{
				continue;
			}
		}

		// Skip surfaces hidden by GPU skinning (vertex buffer only holds bind pose)
		const bool gpuSkinned = ( tri->staticModelWithJoints != NULL && r_useGPUSkinning.GetBool() );
		if( gpuSkinned )
		{
			continue;
		}

		SCOPED_PROFILE_EVENT( "R_RenderSingleModel_Surface" );

		if( r_checkBounds.GetBool() )
		{
			for( int j = 0; j < tri->numVerts; j++ )
			{
				int k;
				for( k = 0; k < 3; k++ )
				{
					if( tri->verts[j].xyz[k] > tri->bounds[1][k] + CHECK_BOUNDS_EPSILON ||
							tri->verts[j].xyz[k] < tri->bounds[0][k] - CHECK_BOUNDS_EPSILON )
					{
						common->Printf( "bad tri->bounds on %s:%s\n", entityDef->parms.hModel->Name(), shader->GetName() );
						break;
					}
					if( tri->verts[j].xyz[k] > entityDef->localReferenceBounds[1][k] + CHECK_BOUNDS_EPSILON ||
							tri->verts[j].xyz[k] < entityDef->localReferenceBounds[0][k] - CHECK_BOUNDS_EPSILON )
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

		if( idRenderMatrix::CullBoundsToMVP( cullMVP, tri->bounds ) )
		{
			continue;
		}

		if( !isExplicitOccluder && !R_MocHasEnabledStage( shader, renderEntity, viewDef ) )
		{
			continue;
		}

		idBounds worldBounds;
		worldBounds.FromTransformedBounds( tri->bounds, renderEntity->origin, renderEntity->axis );

		idVec3 nearestPoint;
		nearestPoint.x = idMath::ClampFloat( worldBounds[0].x, worldBounds[1].x, viewDef->renderView.vieworg.x );
		nearestPoint.y = idMath::ClampFloat( worldBounds[0].y, worldBounds[1].y, viewDef->renderView.vieworg.y );
		nearestPoint.z = idMath::ClampFloat( worldBounds[0].z, worldBounds[1].z, viewDef->renderView.vieworg.z );
		const float distSqr = ( nearestPoint - viewDef->renderView.vieworg ).LengthSqr();

		if( ( minPixels > 0.0f && R_ProjectedBoundsPixels( worldBounds, viewDef ) < minPixels ) ||
				( maxDist > 0.0f && distSqr > maxDistSqr ) )
		{
			tr.pc.c_mocSkippedSize++;
			continue;
		}

		MaskedOcclusionCulling::BackfaceWinding bfWinding;
		const cullType_t cullType = shader->GetCullType();
		if( cullType == CT_TWO_SIDED )
		{
			bfWinding = MaskedOcclusionCulling::BACKFACE_NONE;
		}
		else if( cullType == CT_BACK_SIDED )
		{
			bfWinding = ( det > 0.0f ) ? MaskedOcclusionCulling::BACKFACE_CW : MaskedOcclusionCulling::BACKFACE_CCW;
		}
		else
		{
			bfWinding = ( det > 0.0f ) ? MaskedOcclusionCulling::BACKFACE_CCW : MaskedOcclusionCulling::BACKFACE_CW;
		}

		candidates.emplace_back();
		mocOccluderCandidate_t& cand = candidates.back();
		cand.tri = tri;
		cand.mvpT = mvpT;
		cand.sortDistSqr = distSqr;
		cand.negBoundsDiagSqr = -( worldBounds[1] - worldBounds[0] ).LengthSqr();
		cand.isWorldArea = isStaticWorld ? 1 : 0;
		cand.orderIndex = ( int )candidates.size() - 1;
		cand.isDynamic = isDynamicModel;
		cand.bfWinding = bfWinding;
	}
}
#endif

//REGISTER_PARALLEL_JOB( R_AddSingleModel, "R_AddSingleModel" );



/*
===================
R_FillMaskedOcclusionBufferWithModels
===================
*/
void R_FillMaskedOcclusionBufferWithModels( viewDef_t* viewDef )
{
	SCOPED_PROFILE_EVENT( "R_FillMaskedOcclusionBufferWithModels" );

	tr.viewDef->viewEntitys = R_SortViewEntities( tr.viewDef->viewEntitys );

#if defined(USE_INTRINSICS_SSE)
	if( !r_useMaskedOcclusionCulling.GetBool() || viewDef->isMirror || viewDef->isSubview )
	{
		return;
	}

	int startTime = Sys_Microseconds();

	// ---- TRACK J ( WP-J32 ): the buffer is half the view's place in the window, as at factor 1, not half its render-size
	// viewport: the culler rasterises in its own pixels from the projection, so its size is only its cost ( 2.5 ) ----
	const idScreenRect& mocRect = R_ViewWindowRect( viewDef );
	int viewWidth = mocRect.x2 - mocRect.x1 + 1;
	int viewHeight = mocRect.y2 - mocRect.y1 + 1;
	// ---- END TRACK J ----

	// reduce to half res, capped at 1920 wide to keep AVX-512 PRECISE_COVERAGE fixed-point edge math safely within int32
	viewWidth = idMath::Floor( viewWidth * 0.5f );
	viewHeight = idMath::Floor( viewHeight * 0.5f );
	if( viewWidth > 1920 )
	{
		viewHeight = Max( 16, ( int )( ( int64 )viewHeight * 1920 / viewWidth ) );
		viewWidth = 1920;
	}

	if( viewWidth & 7 )
	{
		// must be multiple of 8
		viewWidth = ( viewWidth + 7 ) & ~7;
	}

	if( viewHeight & 3 )
	{
		// must be multiple of 4
		viewHeight = ( viewHeight + 3 ) & ~3;
	}

	if( r_mocFixes.GetInteger() & 2 )
	{
		viewWidth = Min( 1920, Max( 32, ( viewWidth + 31 ) & ~31 ) );
		viewHeight = Max( 16, ( viewHeight + 15 ) & ~15 );
	}
	tr.pc.c_mocOccluderTris = tr.pc.c_mocSkippedSize = tr.pc.c_mocSkippedBudget = 0;
	R_SupersampleNoteCuller( viewDef, viewWidth, viewHeight );		// TRACK J ( WP-J32 ): supersampleInfo

	const float zNear = ( viewDef->renderView.cramZNear ) ? ( r_znear.GetFloat() * 0.25f ) : r_znear.GetFloat();

#if MOC_MULTITHREADED
	tr.maskedOcclusionThreaded->SetResolution( viewWidth, viewHeight );
	tr.maskedOcclusionThreaded->SetNearClipPlane( zNear );
	tr.maskedOcclusionThreaded->ClearBuffer();

#else
	tr.maskedOcclusionCulling->SetResolution( viewWidth, viewHeight );
	tr.maskedOcclusionCulling->SetNearClipPlane( zNear );
	tr.maskedOcclusionCulling->ClearBuffer();
#endif

	//-------------------------------------------------
	// Collect candidate occluders across eligible entities, sort front-to-back,
	// apply triangle budget to nearest surfaces, and rasterize.
	//-------------------------------------------------
	{
		// WP-RR6 (F-09): persistent std::vector avoids per-view heap churn and idList static teardown after Mem_Shutdown.
		static std::vector<mocOccluderCandidate_t> candidates;
		candidates.clear();
		if( candidates.capacity() < 128 )
		{
			candidates.reserve( 128 );
		}

		const idRenderWorldLocal* world = static_cast<const idRenderWorldLocal*>( viewDef->renderWorld );
		const bool useAreaPack = r_areaEntityPack.GetBool() && world != NULL && world->cullHot != NULL;
		const renderEntityCullHot_t* cullHot = useAreaPack ? world->cullHot : NULL;
		const int cullHotCap = useAreaPack ? world->cullHotCap : 0;

		for( viewEntity_t* vEntity = tr.viewDef->viewEntitys; vEntity != NULL; vEntity = vEntity->next )
		{
			if( vEntity->scissorRect.IsEmpty() )
			{
				continue;
			}
			const idRenderEntityLocal* edef = vEntity->entityDef;
			if( edef == NULL )
			{
				continue;
			}
			if( useAreaPack && edef->index >= 0 && edef->index < cullHotCap )
			{
				if( ( cullHot[ edef->index ].flags & REHF_MOC_CANDIDATE ) == 0 )
				{
					continue;
				}
				const renderEntity_t& parms = edef->parms;
				if( ( viewDef->isXraySubview && parms.xrayIndex == 1 ) || ( !viewDef->isXraySubview && parms.xrayIndex == 2 ) )
				{
					continue;
				}
			}
			else
			{
				const renderEntity_t& parms = edef->parms;
				if( ( viewDef->isXraySubview && parms.xrayIndex == 1 ) || ( !viewDef->isXraySubview && parms.xrayIndex == 2 ) )
				{
					continue;
				}
				if( parms.hModel == NULL )
				{
					continue;
				}
				if( ( parms.entityFlags & ( RE_FLAG_GPU_CLOTH | RE_FLAG_DEBRIS_PIECE ) ) != 0 )
				{
					continue;
				}
				// H7: an intact non-world structural piece carries RE_FLAG_STRUCTURAL_OCCLUDER so its opaque
				// surfaces can occlude; cloth, debris, callbacks, skinned, and LOD models are excluded
				const bool isStructuralFlagged = parms.callback == NULL && parms.joints == NULL &&
					( parms.hModel->IsDynamicModel() == DM_STATIC ) && parms.hModel->NumLods() == 0 &&
					( parms.entityFlags & RE_FLAG_STRUCTURAL_OCCLUDER ) != 0 &&
					( parms.entityFlags & ( RE_FLAG_GPU_CLOTH | RE_FLAG_DEBRIS_PIECE ) ) == 0;
				if( !( parms.hModel->IsStaticWorldModel() ||
						isStructuralFlagged ||
						parms.hModel->ModelHasOccluderSurfaces() ||
						( parms.customShader != NULL && parms.customShader->IsOccluder() ) ||
						( parms.customSkin != NULL && parms.customSkin->HasOccluderMapping() ) ) )
				{
					continue;
				}
			}

			R_CollectModelOccluders( vEntity, candidates );
		}

		if( candidates.size() > 1 )
		{
			std::sort( candidates.begin(), candidates.end(),
					   []( const mocOccluderCandidate_t& a, const mocOccluderCandidate_t& b )
			{
				if( a.sortDistSqr != b.sortDistSqr )
				{
					return a.sortDistSqr < b.sortDistSqr;
				}
				if( a.isWorldArea != b.isWorldArea )
				{
					return a.isWorldArea > b.isWorldArea;
				}
				if( a.negBoundsDiagSqr != b.negBoundsDiagSqr )
				{
					return a.negBoundsDiagSqr < b.negBoundsDiagSqr;
				}
				return a.orderIndex < b.orderIndex;
			} );
		}

		//puncho - MOC occluders (P2 review): the triangle budget is the fill's own state, kept here and not in the
		// perf counter it is reported through, so it holds whatever reads or resets tr.pc
		int occluderTris = 0;
		const int triBudget = r_mocTriangleBudget.GetInteger();
		const int numCandidates = ( int )candidates.size();
		for( int i = 0; i < numCandidates; i++ )
		{
			const mocOccluderCandidate_t& cand = candidates[i];
			srfTriangles_t* tri = cand.tri;
			const int triangles = tri->numIndexes / 3;
			if( triBudget > 0 && triangles > triBudget - occluderTris )
			{
				tr.pc.c_mocSkippedBudget++;
				continue;
			}

			occluderTris += triangles;
			tr.pc.c_mocIndexes += tri->numIndexes;
			tr.pc.c_mocVerts += tri->numVerts;

			R_CreateMaskedOcclusionCullingTris( tri, cand.isDynamic );

#if MOC_MULTITHREADED
			tr.maskedOcclusionThreaded->SetMatrix( ( float* )&cand.mvpT[0][0] );
			tr.maskedOcclusionThreaded->RenderTriangles( tri->mocVerts->ToFloatPtr(), tri->mocIndexes, triangles, cand.bfWinding, MaskedOcclusionCulling::CLIP_PLANE_ALL );
#else
			tr.maskedOcclusionCulling->RenderTriangles( tri->mocVerts->ToFloatPtr(), tri->mocIndexes, triangles, ( float* )&cand.mvpT[0][0], cand.bfWinding, MaskedOcclusionCulling::CLIP_PLANE_ALL, MaskedOcclusionCulling::VertexLayout( 16, 4, 8 ) );
#endif
		}
		tr.pc.c_mocOccluderTris = occluderTris;
	}

#if MOC_MULTITHREADED
	// wait for jobs to be finished
	tr.maskedOcclusionThreaded->Flush();
#endif

	int endTime = Sys_Microseconds();

	tr.pc.mocMicroSec += endTime - startTime;
#endif
}

#if defined(USE_INTRINSICS_SSE)
static void TonemapDepth( float* depth, unsigned char* image, int w, int h )
{
	// Find min/max w coordinate (discard cleared pixels)
	float minW = idMath::INFINITUM, maxW = 0.0f;
	for( int i = 0; i < w * h; ++i )
	{
		if( depth[i] > 0.0f )
		{
			minW = std::min( minW, depth[i] );
			maxW = std::max( maxW, depth[i] );
		}
	}

	const bool flatDepth = ( maxW <= minW );

	// Tonemap depth values
	for( int i = 0; i < w * h; ++i )
	{
		int intensity = 0;
		if( depth[i] > 0.0f )
		{
			if( flatDepth )
			{
				intensity = 128;
			}
			else
			{
				intensity = ( unsigned char )( 223.0 * ( depth[i] - minW ) / ( maxW - minW ) + 32.0 );
			}
		}

		image[i * 3 + 0] = intensity;
		image[i * 3 + 1] = intensity;
		image[i * 3 + 2] = intensity;
	}
}

CONSOLE_COMMAND( maskShot, "Dumping masked occlusion culling buffer", NULL )
{
	if( tr.maskedOcclusionCulling == NULL )
	{
		common->Printf( "maskShot: MOC not initialized\n" );
		return;
	}

	unsigned int width = 0, height = 0;
	tr.maskedOcclusionCulling->GetResolution( width, height );
	if( width == 0 || height == 0 )
	{
		common->Printf( "maskShot: MOC buffer is empty\n" );
		return;
	}

	// compute a per pixel depth buffer from the hierarchical depth buffer, used for visualization
	float* perPixelZBuffer = new float[width * height];

#if MOC_MULTITHREADED
	tr.maskedOcclusionThreaded->ComputePixelDepthBuffer( perPixelZBuffer, false );
#else
	tr.maskedOcclusionCulling->ComputePixelDepthBuffer( perPixelZBuffer, false );
#endif

	halfFloat_t* halfImage = new halfFloat_t[width * height * 3];

	for( unsigned int i = 0; i < ( width * height ); i++ )
	{
		float depth = perPixelZBuffer[i];
		halfFloat_t f16Depth = F32toF16( depth );

		halfImage[ i * 3 + 0 ] = f16Depth;
		halfImage[ i * 3 + 1 ] = f16Depth;
		halfImage[ i * 3 + 2 ] = f16Depth;
	}

	// write raw values
	R_WriteEXR( "screenshots/soft_occlusion_buffer.exr", halfImage, 3, width, height, "fs_basepath" );

	// tonemap the image
	unsigned char* image = new unsigned char[width * height * 3];
	TonemapDepth( perPixelZBuffer, image, width, height );

	R_WritePNG( "screenshots/soft_occlusion_buffer.png", image, 3, width, height, "fs_basepath" );
	delete[] image;
	delete[] halfImage;
	delete[] perPixelZBuffer;
}
#endif
