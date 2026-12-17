/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014 Robert Beckebans
Copyright (C) 2022 Stephen Pridham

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
#include "Model_local.h"

/*
==========================================================================================

SUBVIEW SURFACES

==========================================================================================
*/

struct orientation_t
{
	idVec3		origin;
	idMat3		axis;
};

/*
=================
R_MirrorPoint
=================
*/
static void R_MirrorPoint( const idVec3 in, orientation_t* surface, orientation_t* camera, idVec3& out )
{
	const idVec3 local = in - surface->origin;

	idVec3 transformed( 0.0f );
	for( int i = 0; i < 3; i++ )
	{
		const float d = local * surface->axis[i];
		transformed += d * camera->axis[i];
	}

	out = transformed + camera->origin;
}

/*
=================
R_MirrorVector
=================
*/
static void R_MirrorVector( const idVec3 in, orientation_t* surface, orientation_t* camera, idVec3& out )
{
	out.Zero();
	for( int i = 0; i < 3; i++ )
	{
		const float d = in * surface->axis[i];
		out += d * camera->axis[i];
	}
}

/*
=============
R_PlaneForSurface

Returns the plane for the first triangle in the surface
FIXME: check for degenerate triangle?
=============
*/
static void R_PlaneForSurface( const srfTriangles_t* tri, idPlane& plane )
{
	idDrawVert* v1 = tri->verts + tri->indexes[0];
	idDrawVert* v2 = tri->verts + tri->indexes[1];
	idDrawVert* v3 = tri->verts + tri->indexes[2];
	plane.FromPoints( v1->xyz, v2->xyz, v3->xyz );
}

/*
=========================
R_PreciseCullSurface

Check the surface for visibility on a per-triangle basis
for cases when it is going to be VERY expensive to draw (subviews)

If not culled, also returns the bounding box of the surface in
Normalized Device Coordinates, so it can be used to crop the scissor rect.

OPTIMIZE: we could also take exact portal passing into consideration
=========================
*/
bool R_PreciseCullSurface( const drawSurf_t* drawSurf, idBounds& ndcBounds )
{
	const srfTriangles_t* tri = drawSurf->frontEndGeo;

	unsigned int pointOr = 0;
	unsigned int pointAnd = ( unsigned int )~0;

	// get an exact bounds of the triangles for scissor cropping
	ndcBounds.Clear();

	// RB: added check wether GPU skinning is available at all
	const idJointMat* joints = ( tri->staticModelWithJoints != NULL && r_useGPUSkinning.GetBool() ) ? tri->staticModelWithJoints->jointsInverted : NULL;
	// RB end

	for( int i = 0; i < tri->numVerts; i++ )
	{
		const idVec3 vXYZ = idDrawVert::GetSkinnedDrawVertPosition( tri->verts[i], joints );

		idPlane eye, clip;
		R_TransformModelToClip( vXYZ, drawSurf->space->modelViewMatrix, tr.viewDef->unjitteredProjectionMatrix, eye, clip );	//puncho - F-FRONTEND-ND

		unsigned int pointFlags = 0;
		for( int j = 0; j < 3; j++ )
		{
			if( clip[j] >= clip[3] )
			{
				pointFlags |= ( 1 << ( j * 2 + 0 ) );
			}
			else if( clip[j] <= -clip[3] )  	// FIXME: the D3D near clip plane is at zero instead of -1
			{
				pointFlags |= ( 1 << ( j * 2 + 1 ) );
			}
		}

		pointAnd &= pointFlags;
		pointOr |= pointFlags;
	}

	// trivially reject
	if( pointAnd != 0 )
	{
		return true;
	}

	// backface and frustum cull
	idVec3 localViewOrigin;
	R_GlobalPointToLocal( drawSurf->space->modelMatrixAbs, tr.viewDef->renderView.vieworg, localViewOrigin );

	for( int i = 0; i < tri->numIndexes; i += 3 )
	{
		const idVec3 v1 = idDrawVert::GetSkinnedDrawVertPosition( tri->verts[ tri->indexes[ i + 0 ] ], joints );
		const idVec3 v2 = idDrawVert::GetSkinnedDrawVertPosition( tri->verts[ tri->indexes[ i + 1 ] ], joints );
		const idVec3 v3 = idDrawVert::GetSkinnedDrawVertPosition( tri->verts[ tri->indexes[ i + 2 ] ], joints );

		// this is a hack, because R_GlobalPointToLocal doesn't work with the non-normalized
		// axis that we get from the gui view transform.  It doesn't hurt anything, because
		// we know that all gui generated surfaces are front facing
		if( tr.guiRecursionLevel == 0 )
		{
			// we don't care that it isn't normalized,
			// all we want is the sign
			const idVec3 d1 = v2 - v1;
			const idVec3 d2 = v3 - v1;
			const idVec3 normal = d2.Cross( d1 );

			const idVec3 dir = v1 - localViewOrigin;

			const float dot = normal * dir;
			if( dot >= 0.0f )
			{
				return true;
			}
		}

		// now find the exact screen bounds of the clipped triangle
		idFixedWinding w;
		w.SetNumPoints( 3 );
		R_LocalPointToGlobal( drawSurf->space->modelMatrixAbs, v1, w[0].ToVec3() );
		R_LocalPointToGlobal( drawSurf->space->modelMatrixAbs, v2, w[1].ToVec3() );
		R_LocalPointToGlobal( drawSurf->space->modelMatrixAbs, v3, w[2].ToVec3() );
		w[0].s = w[0].t = w[1].s = w[1].t = w[2].s = w[2].t = 0.0f;

		for( int j = 0; j < 4; j++ )
		{
			if( !w.ClipInPlace( -tr.viewDef->frustums[FRUSTUM_PRIMARY][j], 0.1f ) )
			{
				break;
			}
		}
		for( int j = 0; j < w.GetNumPoints(); j++ )
		{
			idVec3 screen;

			R_GlobalToNormalizedDeviceCoordinates( w[j].ToVec3(), screen );
			ndcBounds.AddPoint( screen );
		}
	}

	// if we don't enclose any area, return
	if( ndcBounds.IsCleared() )
	{
		return true;
	}

	return false;
}

/*
========================
R_PreciseCullRefractMirrorSurface

Cull/bounds test for WP-J25 hero mirror selection honoring CT_BACK_SIDED and CT_TWO_SIDED
so back-sided or two-sided water/glass candidates are not discarded by front-sided winding.
========================
*/
static bool R_PreciseCullRefractMirrorSurface( const drawSurf_t* drawSurf, idBounds& ndcBounds )
{
	const srfTriangles_t* tri = drawSurf->frontEndGeo;
	const cullType_t cullType = drawSurf->material->GetCullType();

	unsigned int pointOr = 0;
	unsigned int pointAnd = ( unsigned int )~0;

	ndcBounds.Clear();

	const idJointMat* joints = ( tri->staticModelWithJoints != NULL && r_useGPUSkinning.GetBool() ) ? tri->staticModelWithJoints->jointsInverted : NULL;

	for( int i = 0; i < tri->numVerts; i++ )
	{
		const idVec3 vXYZ = idDrawVert::GetSkinnedDrawVertPosition( tri->verts[i], joints );

		idPlane eye, clip;
		R_TransformModelToClip( vXYZ, drawSurf->space->modelViewMatrix, tr.viewDef->unjitteredProjectionMatrix, eye, clip );

		unsigned int pointFlags = 0;
		for( int j = 0; j < 3; j++ )
		{
			if( clip[j] >= clip[3] )
			{
				pointFlags |= ( 1 << ( j * 2 + 0 ) );
			}
			else if( clip[j] <= -clip[3] )
			{
				pointFlags |= ( 1 << ( j * 2 + 1 ) );
			}
		}

		pointAnd &= pointFlags;
		pointOr |= pointFlags;
	}

	if( pointAnd != 0 )
	{
		return true;
	}

	idVec3 localViewOrigin;
	R_GlobalPointToLocal( drawSurf->space->modelMatrixAbs, tr.viewDef->renderView.vieworg, localViewOrigin );

	for( int i = 0; i < tri->numIndexes; i += 3 )
	{
		const idVec3 v1 = idDrawVert::GetSkinnedDrawVertPosition( tri->verts[ tri->indexes[ i + 0 ] ], joints );
		const idVec3 v2 = idDrawVert::GetSkinnedDrawVertPosition( tri->verts[ tri->indexes[ i + 1 ] ], joints );
		const idVec3 v3 = idDrawVert::GetSkinnedDrawVertPosition( tri->verts[ tri->indexes[ i + 2 ] ], joints );

		if( tr.guiRecursionLevel == 0 && cullType != CT_TWO_SIDED )
		{
			const idVec3 d1 = v2 - v1;
			const idVec3 d2 = v3 - v1;
			const idVec3 normal = d2.Cross( d1 );
			const idVec3 dir = v1 - localViewOrigin;
			const float dot = normal * dir;
			if( cullType == CT_BACK_SIDED ? ( dot <= 0.0f ) : ( dot >= 0.0f ) )
			{
				return true;
			}
		}

		idFixedWinding w;
		w.SetNumPoints( 3 );
		R_LocalPointToGlobal( drawSurf->space->modelMatrixAbs, v1, w[0].ToVec3() );
		R_LocalPointToGlobal( drawSurf->space->modelMatrixAbs, v2, w[1].ToVec3() );
		R_LocalPointToGlobal( drawSurf->space->modelMatrixAbs, v3, w[2].ToVec3() );
		w[0].s = w[0].t = w[1].s = w[1].t = w[2].s = w[2].t = 0.0f;

		for( int j = 0; j < 4; j++ )
		{
			if( !w.ClipInPlace( -tr.viewDef->frustums[FRUSTUM_PRIMARY][j], 0.1f ) )
			{
				break;
			}
		}
		for( int j = 0; j < w.GetNumPoints(); j++ )
		{
			idVec3 screen;
			R_GlobalToNormalizedDeviceCoordinates( w[j].ToVec3(), screen );
			ndcBounds.AddPoint( screen );
		}
	}

	if( ndcBounds.IsCleared() )
	{
		return true;
	}

	return false;
}

/*
========================
R_MirrorViewBySurface
========================
*/
static viewDef_t* R_MirrorViewBySurface( const drawSurf_t* drawSurf )
{
	// copy the viewport size from the original
	viewDef_t* parms = ( viewDef_t* )R_FrameAlloc( sizeof( *parms ) );
	*parms = *tr.viewDef;
	parms->renderView.viewID = 0;	// clear to allow player bodies to show up, and suppress view weapons
	parms->targetRender = nullptr;

	parms->isSubview = true;
	parms->isMirror = true;

	// create plane axis for the portal we are seeing
	idPlane originalPlane, plane;
	R_PlaneForSurface( drawSurf->frontEndGeo, originalPlane );
	R_LocalPlaneToGlobal( drawSurf->space->modelMatrixAbs, originalPlane, plane );

	orientation_t surface;
	surface.origin = plane.Normal() * -plane[3];
	surface.axis[0] = plane.Normal();
	surface.axis[0].NormalVectors( surface.axis[1], surface.axis[2] );
	surface.axis[2] = -surface.axis[2];

	orientation_t camera;
	camera.origin = surface.origin;
	camera.axis[0] = -surface.axis[0];
	camera.axis[1] = surface.axis[1];
	camera.axis[2] = surface.axis[2];

	// set the mirrored origin and axis
	R_MirrorPoint( tr.viewDef->renderView.vieworg, &surface, &camera, parms->renderView.vieworg );

	R_MirrorVector( tr.viewDef->renderView.viewaxis[0], &surface, &camera, parms->renderView.viewaxis[0] );
	R_MirrorVector( tr.viewDef->renderView.viewaxis[1], &surface, &camera, parms->renderView.viewaxis[1] );
	R_MirrorVector( tr.viewDef->renderView.viewaxis[2], &surface, &camera, parms->renderView.viewaxis[2] );

	// make the view origin 16 units away from the center of the surface
	const idVec3 center = ( drawSurf->frontEndGeo->bounds[0] + drawSurf->frontEndGeo->bounds[1] ) * 0.5f;
	const idVec3 viewOrigin = center + ( originalPlane.Normal() * 16.0f );

	R_LocalPointToGlobal( drawSurf->space->modelMatrixAbs, viewOrigin, parms->initialViewAreaOrigin );

	// set the mirror clip plane
	parms->numClipPlanes = 1;
	parms->clipPlanes[0] = -camera.axis[0];

	parms->clipPlanes[0][3] = -( camera.origin * parms->clipPlanes[0].Normal() );

	return parms;
}


/*
========================
R_PortalViewBySurface
========================
*/
static viewDef_t* R_PortalViewBySurface( const drawSurf_t* surf )
{
	if( !surf->space->entityDef->parms.remoteRenderView )
	{
		return nullptr;
	}

	// copy the viewport size from the original
	viewDef_t* parms = ( viewDef_t* )R_FrameAlloc( sizeof( *parms ) );
	*parms = *tr.viewDef;

	idMat3 viewaxis = parms->renderView.viewaxis;
	idMat3 remoteViewAxis = surf->space->entityDef->parms.remoteRenderView->viewaxis;
	const idVec3 orig = parms->renderView.vieworg;
	float fov_x = parms->renderView.fov_x;
	float fov_y = parms->renderView.fov_y;

	parms->renderView = *surf->space->entityDef->parms.remoteRenderView;
	parms->renderView.fov_x = fov_x;
	parms->renderView.fov_y = fov_y;

	idAngles ang = viewaxis.ToAngles();
	idAngles angleDiff;

	idMat3 surfViewAxis;

	// Difference in view axis
	idPlane originalPlane, plane;
	R_PlaneForSurface( surf->frontEndGeo, originalPlane );
	R_LocalPlaneToGlobal( surf->space->modelMatrixAbs, originalPlane, plane );

	orientation_t surface;
	surface.origin = plane.Normal() * -plane[3];
	surface.axis[0] = plane.Normal();
	surface.axis[0].NormalVectors( surface.axis[1], surface.axis[2] );
	surface.axis[2] = -surface.axis[2];

	surfViewAxis = surface.axis;
	idAngles surfAng = surfViewAxis.ToAngles();
	angleDiff = surfAng - ang;

	idAngles origAngle = parms->renderView.viewaxis.ToAngles();
	origAngle = origAngle - angleDiff;
	origAngle.yaw -= 180;
	origAngle.Normalize180();

	parms->renderView.viewaxis = origAngle.ToMat3();

	// Direction vector in camera space.
	const idMat3 inverseSurfView = surfViewAxis.Transpose();
	idVec3 dirToPortal = ( surf->space->entityDef->parms.origin - orig ) * inverseSurfView;
	dirToPortal.z = -dirToPortal.z;
	parms->renderView.vieworg += dirToPortal * remoteViewAxis;

	// Set up oblique view clipping plane
	parms->numClipPlanes = 1;
	parms->clipPlanes[0] = remoteViewAxis[0];
	parms->clipPlanes[0][3] = -( surf->space->entityDef->parms.remoteRenderView->vieworg * parms->clipPlanes[0].Normal() );
	float dist = parms->clipPlanes[0].Dist();
	float viewdist = parms->renderView.vieworg * parms->clipPlanes[0].Normal();
	float fDist = -dist + viewdist;
	// fudge avoids depth precision artifacts when performing oblique projection
	static const float fudge = 2.f;
	if( fDist > fudge || fDist < -fudge )
	{
		if( fDist < 0.f )
		{
			fDist += fudge;
		}
		else
		{
			fDist -= fudge;
		}
	}
	parms->clipPlanes[0][3] = fDist;
	parms->isObliqueProjection = true;

	parms->renderView.viewID = 0;	// clear to allow player bodies to show up, and suppress view weapons
	parms->initialViewAreaOrigin = parms->renderView.vieworg;
	parms->isSubview = true;
	parms->isMirror = false;

	return parms;
}

/*
========================
R_XrayViewBySurface
========================
*/
static viewDef_t* R_XrayViewBySurface( const drawSurf_t* drawSurf )
{
	// copy the viewport size from the original
	viewDef_t* parms = ( viewDef_t* )R_FrameAlloc( sizeof( *parms ) );
	*parms = *tr.viewDef;
	parms->renderView.viewID = 0;	// clear to allow player bodies to show up, and suppress view weapons

	parms->isSubview = true;
	parms->isXraySubview = true;

	return parms;
}

/*
===============
R_RemoteRender
===============
*/
static void R_RemoteRender( const drawSurf_t* surf, textureStage_t* stage )
{
	// remote views can be reused in a single frame
	if( stage->dynamicFrameCount == tr.frameCount )
	{
		return;
	}

	// if the entity doesn't have a remoteRenderView, do nothing
	if( !surf->space->entityDef->parms.remoteRenderView )
	{
		return;
	}

	int stageWidth = stage->width;
	int stageHeight = stage->height;

	// copy the viewport size from the original
	viewDef_t* parms = ( viewDef_t* )R_FrameAlloc( sizeof( *parms ) );
	*parms = *tr.viewDef;

	parms->renderView = *surf->space->entityDef->parms.remoteRenderView;
	parms->renderView.viewID = 0;	// clear to allow player bodies to show up, and suppress view weapons
	parms->initialViewAreaOrigin = parms->renderView.vieworg;
	parms->isSubview = true;
	parms->isMirror = false;

	tr.CropRenderSize( stageWidth, stageHeight );

	tr.GetCroppedViewport( &parms->viewport );
	// ---- TRACK J ( WP-J32 ): a texture subview crops to its texture's own size and is never scaled ----
	parms->windowRect = parms->viewport;
	parms->superSample = 1.0f;
	// ---- END TRACK J ----

	parms->scissor.x1 = 0;
	parms->scissor.y1 = 0;
	parms->scissor.x2 = parms->viewport.x2 - parms->viewport.x1;
	parms->scissor.y2 = parms->viewport.y2 - parms->viewport.y1;

	parms->superView = tr.viewDef;
	parms->subviewSurface = surf;

	// generate render commands for it
	R_RenderView( parms );

	// copy this rendering to the image
	stage->dynamicFrameCount = tr.frameCount;
	if( stage->image == NULL )
	{
		stage->image = globalImages->scratchImage;
	}

	tr.CaptureRenderToImage( stage->image->GetName(), true );
	tr.UnCrop();
}

/*
=================
R_MirrorRender
=================
*/
void R_MirrorRender( const drawSurf_t* surf, textureStage_t* stage, idScreenRect scissor )
{
	// remote views can be reused in a single frame
	if( stage->dynamicFrameCount == tr.frameCount )
	{
		return;
	}

	// issue a new view command
	viewDef_t* parms = R_MirrorViewBySurface( surf );
	if( parms == NULL )
	{
		return;
	}

	tr.CropRenderSize( stage->width, stage->height );

	tr.GetCroppedViewport( &parms->viewport );
	// ---- TRACK J ( WP-J32 ): a mirror texture crops to its texture's own size and is never scaled ----
	parms->windowRect = parms->viewport;
	parms->superSample = 1.0f;
	// ---- END TRACK J ----

	parms->scissor.x1 = 0;
	parms->scissor.y1 = 0;
	parms->scissor.x2 = parms->viewport.x2 - parms->viewport.x1;
	parms->scissor.y2 = parms->viewport.y2 - parms->viewport.y1;

	parms->superView = tr.viewDef;
	parms->subviewSurface = surf;

	// triangle culling order changes with mirroring
	parms->isMirror = ( ( ( int )parms->isMirror ^ ( int )tr.viewDef->isMirror ) != 0 );

	// generate render commands for it
	R_RenderView( parms );

	// copy this rendering to the image
	stage->dynamicFrameCount = tr.frameCount;
	stage->image = globalImages->scratchImage;

	tr.CaptureRenderToImage( stage->image->GetName() );
	tr.UnCrop();
}

/*
=================
R_XrayRender
=================
*/
void R_XrayRender( const drawSurf_t* surf, textureStage_t* stage, idScreenRect scissor )
{
	// remote views can be reused in a single frame
	if( stage->dynamicFrameCount == tr.frameCount )
	{
		return;
	}

	// issue a new view command
	viewDef_t* parms = R_XrayViewBySurface( surf );
	if( parms == NULL )
	{
		return;
	}

	int stageWidth = stage->width;
	int stageHeight = stage->height;

	tr.CropRenderSize( stageWidth, stageHeight );

	tr.GetCroppedViewport( &parms->viewport );
	// ---- TRACK J ( WP-J32 ): the x-ray view crops to its texture's own size and is never scaled ----
	parms->windowRect = parms->viewport;
	parms->superSample = 1.0f;
	// ---- END TRACK J ----

	parms->scissor.x1 = 0;
	parms->scissor.y1 = 0;
	parms->scissor.x2 = parms->viewport.x2 - parms->viewport.x1;
	parms->scissor.y2 = parms->viewport.y2 - parms->viewport.y1;

	parms->superView = tr.viewDef;
	parms->subviewSurface = surf;

	// triangle culling order changes with mirroring
	parms->isMirror = ( ( ( int )parms->isMirror ^ ( int )tr.viewDef->isMirror ) != 0 );

	// generate render commands for it
	R_RenderView( parms );

	// copy this rendering to the image
	stage->dynamicFrameCount = tr.frameCount;
	stage->image = globalImages->scratchImage2;

	tr.CaptureRenderToImage( stage->image->GetName(), true );
	tr.UnCrop();
}

/*
==================
R_GenerateSurfaceSubview
==================
*/
bool R_GenerateSurfaceSubview( const drawSurf_t* drawSurf )
{
	// for testing the performance hit
	if( r_skipSubviews.GetBool() )
	{
		return false;
	}

	idBounds ndcBounds;
	if( R_PreciseCullSurface( drawSurf, ndcBounds ) )
	{
		return false;
	}

	const idMaterial* shader = drawSurf->material;
	if( shader == NULL || shader->TestMaterialFlag( MF_REFRACT ) )
	{
		return false;
	}

	// never recurse through a subview surface that we are
	// already seeing through
	viewDef_t* parms = NULL;
	for( parms = tr.viewDef; parms != NULL; parms = parms->superView )
	{
		if( parms->subviewSurface != NULL
				&& parms->subviewSurface->frontEndGeo == drawSurf->frontEndGeo
				&& parms->subviewSurface->space->entityDef == drawSurf->space->entityDef )
		{
			break;
		}
	}
	if( parms )
	{
		return false;
	}

	// crop the scissor bounds based on the precise cull
	assert( tr.viewDef != NULL );
	idScreenRect* v = &tr.viewDef->viewport;
	idScreenRect scissor;
	scissor.x1 = v->x1 + idMath::Ftoi( ( v->x2 - v->x1 + 1 ) * 0.5f * ( ndcBounds[0][0] + 1.0f ) );
	scissor.y1 = v->y1 + idMath::Ftoi( ( v->y2 - v->y1 + 1 ) * 0.5f * ( ndcBounds[0][1] + 1.0f ) );
	scissor.x2 = v->x1 + idMath::Ftoi( ( v->x2 - v->x1 + 1 ) * 0.5f * ( ndcBounds[1][0] + 1.0f ) );
	scissor.y2 = v->y1 + idMath::Ftoi( ( v->y2 - v->y1 + 1 ) * 0.5f * ( ndcBounds[1][1] + 1.0f ) );

	// nudge a bit for safety
	scissor.Expand();

	scissor.Intersect( tr.viewDef->scissor );

	if( scissor.IsEmpty() )
	{
		// cropped out
		return false;
	}

	// see what kind of subview we are making
	if( shader->GetSort() != SS_SUBVIEW )
	{
		for( int i = 0; i < shader->GetNumStages(); i++ )
		{
			const shaderStage_t*	stage = shader->GetStage( i );
			switch( stage->texture.dynamic )
			{
				case DI_REMOTE_RENDER:
					R_RemoteRender( drawSurf, const_cast<textureStage_t*>( &stage->texture ) );
					break;

				case DI_MIRROR_RENDER:
					R_MirrorRender( drawSurf, const_cast<textureStage_t*>( &stage->texture ), scissor );
					break;

				case DI_XRAY_RENDER:
					R_XrayRender( drawSurf, const_cast<textureStage_t*>( &stage->texture ), scissor );
					break;

				case DI_GUI_RENDER:
				case DI_RENDER_TARGET:
					return false;
			}
		}
		return true;
	}

	if( shader->IsMirrorSubView() )
	{
		// issue a new view command
		parms = R_MirrorViewBySurface( drawSurf );
		if( parms == NULL )
		{
			return false;
		}

		parms->scissor = scissor;
		parms->superView = tr.viewDef;
		parms->subviewSurface = drawSurf;

		// triangle culling order changes with mirroring
		parms->isMirror = ( ( ( int )parms->isMirror ^ ( int )tr.viewDef->isMirror ) != 0 );

		// generate render commands for it
		R_RenderView( parms );

		return true;
	}
	else if( shader->IsPortalSubView() )
	{
		parms = R_PortalViewBySurface( drawSurf );
		if( parms == nullptr )
		{
			return false;
		}

		parms->scissor = scissor;
		parms->superView = tr.viewDef;
		parms->subviewSurface = drawSurf;

		R_RenderView( parms );

		return true;
	}

	return false;
}

/*
=================
R_EnvironmentProbeRender
=================
*/
static void R_EnvironmentProbeRender( const RenderEnvprobeLocal* )
{
#if 0
	// remote views can be reused in a single frame
	//if( stage->dynamicFrameCount == tr.frameCount )
	//{
	//	return;
	//}

	// issue a new view command
	// copy the viewport size from the original
	viewDef_t* parms = ( viewDef_t* )R_FrameAlloc( sizeof( *parms ) );
	*parms = *tr.viewDef;
	parms->renderView.viewID = 0;	// clear to allow player bodies to show up, and suppress view weapons

	parms->isSubview = true;
	//parms->isXraySubview = true;

	if( parms == NULL )
	{
		return;
	}

	int stageWidth = 256;
	int stageHeight = 256;

	tr.CropRenderSize( stageWidth, stageHeight );

	tr.GetCroppedViewport( &parms->viewport );

	parms->scissor.x1 = 0;
	parms->scissor.y1 = 0;
	parms->scissor.x2 = parms->viewport.x2 - parms->viewport.x1;
	parms->scissor.y2 = parms->viewport.y2 - parms->viewport.y1;

	parms->superView = tr.viewDef;
	//parms->subviewSurface = surf;

	// generate render commands for it
	R_RenderView( parms );

	// copy this rendering to the image
	//stage->dynamicFrameCount = tr.frameCount;
	//stage->image = globalImages->scratchImage2;

	tr.CaptureRenderToImage( globalImages->scratchImage2->GetName(), true );
	tr.UnCrop();
#endif
}

/*
==========================================================================================

WP-PPR0 / H4: PIXEL-PROJECTED PLANAR REFLECTION PLANE EXTRACTOR

==========================================================================================
*/

struct pprExtPlaneReg_t
{
	const viewDef_t*	viewDef;
	idPlane				worldPlane;
	idBounds			worldBounds;
	bool				translucent;
	int					frameCount;
};

static pprExtPlaneReg_t	s_pprExtPlanes[ PPR_MAX_PLANES ];
static int				s_numPprExtPlanes = 0;

void R_PprRegisterExternalPlane( const viewDef_t* viewDef, const idPlane& worldPlane, const idBounds& worldBounds, bool translucent )
{
	const float len = worldPlane.Normal().Length();
	if( len <= 1e-6f )
	{
		return;
	}
	if( s_numPprExtPlanes >= PPR_MAX_PLANES )
	{
		return;
	}
	pprExtPlaneReg_t& reg = s_pprExtPlanes[ s_numPprExtPlanes++ ];
	reg.viewDef = viewDef;
	const float invLen = 1.0f / len;
	reg.worldPlane.SetNormal( worldPlane.Normal() * invLen );
	reg.worldPlane[3] = worldPlane[3] * invLen;
	reg.worldBounds = worldBounds;
	reg.translucent = translucent;
	reg.frameCount = tr.frameCount;
}

void R_PprClearExternalPlanes()
{
	s_numPprExtPlanes = 0;
}

static bool R_PprCheckSurfacePlanarity( const srfTriangles_t* tri, const idJointMat* joints, const float modelMatrixRel[16],
										float scaleMin, float scaleMax, float eps, bool isTwoSided, bool isStaticGeo, const char* matName )
{
	if( tri == NULL || tri->verts == NULL || tri->indexes == NULL || tri->numVerts < 3 || tri->numIndexes < 3 )
	{
		return false;
	}

	const bool isUniformUnit = ( idMath::Fabs( scaleMax - 1.0f ) < 1e-3f ) && ( idMath::Fabs( scaleMin - 1.0f ) < 1e-3f );
	const bool isUniform = ( scaleMax > 1e-4f ) && ( scaleMin >= scaleMax * 0.999f );
	const int cacheShift = isTwoSided ? 2 : 0;
	const byte cached = ( tri->pprPlanarityCache >> cacheShift ) & 3;
	const bool canCache = isStaticGeo && ( joints == NULL ) && isUniformUnit && ( idMath::Fabs( eps - 0.25f ) < 1e-3f );
	if( canCache && cached == 2 )
	{
		return false;
	}
	if( canCache && cached == 1 )
	{
		return true;
	}

	auto evalPos = [&]( int vertIdx ) -> idVec3
	{
		const idVec3 localPos = idDrawVert::GetSkinnedDrawVertPosition( tri->verts[ vertIdx ], joints );
		if( isUniform )
		{
			return localPos;
		}
		idVec3 relPos;
		R_LocalPointToGlobal( modelMatrixRel, localPos, relPos );
		return relPos;
	};

	int seedIdx = -1;
	idVec3 seedNormal( 0.0f, 0.0f, 1.0f );
	idVec3 seedV1( 0.0f );
	for( int i = 0; i + 2 < tri->numIndexes; i += 3 )
	{
		const idVec3 v1 = evalPos( tri->indexes[ i + 0 ] );
		const idVec3 v2 = evalPos( tri->indexes[ i + 1 ] );
		const idVec3 v3 = evalPos( tri->indexes[ i + 2 ] );
		const idVec3 n = ( v3 - v1 ).Cross( v2 - v1 );
		const float lenSqr = n.LengthSqr();
		if( lenSqr > 1e-8f )
		{
			seedIdx = i;
			seedNormal = n * idMath::InvSqrt( lenSqr );
			seedV1 = v1;
			break;
		}
	}
	if( seedIdx < 0 )
	{
		return false;
	}

	idPlane checkPlane;
	checkPlane.SetNormal( seedNormal );
	checkPlane[3] = -( seedNormal * seedV1 );

	bool isPlanar = true;
	const float checkEps = isUniform ? ( ( scaleMax > 1e-4f ) ? ( eps / scaleMax ) : eps ) : eps;
	for( int v = 0; v < tri->numVerts; v++ )
	{
		const idVec3 pos = evalPos( v );
		if( idMath::Fabs( checkPlane.Distance( pos ) ) > checkEps )
		{
			isPlanar = false;
			break;
		}
	}
	if( isPlanar )
	{
		for( int i = seedIdx + 3; i + 2 < tri->numIndexes; i += 3 )
		{
			const idVec3 v1 = evalPos( tri->indexes[ i + 0 ] );
			const idVec3 v2 = evalPos( tri->indexes[ i + 1 ] );
			const idVec3 v3 = evalPos( tri->indexes[ i + 2 ] );
			const idVec3 n = ( v3 - v1 ).Cross( v2 - v1 );
			const float lenSqr = n.LengthSqr();
			if( lenSqr <= 1e-8f )
			{
				continue;
			}
			const float align = ( n * idMath::InvSqrt( lenSqr ) ) * seedNormal;
			if( ( isTwoSided ? idMath::Fabs( align ) : align ) < 0.999f )
			{
				isPlanar = false;
				break;
			}
		}
	}

	if( canCache )
	{
		tri->pprPlanarityCache = ( byte )( ( tri->pprPlanarityCache & ~( 3u << cacheShift ) ) | ( ( isPlanar ? 1u : 2u ) << cacheShift ) );
		if( !isPlanar )
		{
			common->Warning( "material '%s': keyword 'ppr' assigned to non-planar mesh ( dev > %.2f or normal spread ); falling back cleanly", matName, eps );
		}
	}
	return isPlanar;
}

static bool R_PprBuildRelativePlane( const srfTriangles_t* tri, const idJointMat* joints, const float modelMatrixRel[16], idPlane& outRelPlane )
{
	for( int i = 0; i + 2 < tri->numIndexes; i += 3 )
	{
		idVec3 rv1, rv2, rv3;
		R_LocalPointToGlobal( modelMatrixRel, idDrawVert::GetSkinnedDrawVertPosition( tri->verts[ tri->indexes[ i + 0 ] ], joints ), rv1 );
		R_LocalPointToGlobal( modelMatrixRel, idDrawVert::GetSkinnedDrawVertPosition( tri->verts[ tri->indexes[ i + 1 ] ], joints ), rv2 );
		R_LocalPointToGlobal( modelMatrixRel, idDrawVert::GetSkinnedDrawVertPosition( tri->verts[ tri->indexes[ i + 2 ] ], joints ), rv3 );
		const idVec3 n = ( rv3 - rv1 ).Cross( rv2 - rv1 );
		const float lenSqr = n.LengthSqr();
		if( lenSqr > 1e-8f )
		{
			const idVec3 unitN = n * idMath::InvSqrt( lenSqr );
			outRelPlane.SetNormal( unitN );
			outRelPlane[3] = -( unitN * rv1 );
			return true;
		}
	}
	return false;
}

static void R_PprClipWindingToScissor( idFixedWinding& w, const viewDef_t* viewDef, const idPlane& nearClipPlane, int vw, int vh,
									  float& minPx, float& maxPx, float& minPy, float& maxPy, bool& anyClippedPt )
{
	for( int j = 0; j < 4; j++ )
	{
		if( !w.ClipInPlace( -viewDef->frustums[ FRUSTUM_PRIMARY ][ j ], 0.1f ) )
		{
			return;
		}
	}
	if( !w.ClipInPlace( nearClipPlane, 0.01f ) )
	{
		return;
	}
	for( int j = 0; j < w.GetNumPoints(); j++ )
	{
		idVec4 clip;
		viewDef->worldCullUnjitteredMVP.TransformPoint( w[j].ToVec3(), clip );
		if( clip.w <= 1e-4f )
		{
			continue;
		}
		const float invW = 1.0f / clip.w;
		const float px = ( clip.x * invW * 0.5f + 0.5f ) * ( float )vw;
		const float py = ( 0.5f - clip.y * invW * 0.5f ) * ( float )vh;
		minPx = Min( minPx, px );
		maxPx = Max( maxPx, px );
		minPy = Min( minPy, py );
		maxPy = Max( maxPy, py );
		anyClippedPt = true;
	}
}

static bool R_PprClipSurfaceScissor( const drawSurf_t* surf, const viewDef_t* viewDef, const idJointMat* joints,
									 const idPlane& nearClipPlane, cullType_t cullType, int vw, int vh, int outScissor[4] )
{
	const srfTriangles_t* tri = surf->frontEndGeo;
	idVec3 localViewOrigin;
	R_GlobalPointToLocal( surf->space->modelMatrixAbs, viewDef->renderView.vieworg, localViewOrigin );

	float minPx = ( float )vw;
	float maxPx = -1.0f;
	float minPy = ( float )vh;
	float maxPy = -1.0f;
	bool anyClippedPt = false;

	for( int i = 0; i + 2 < tri->numIndexes; i += 3 )
	{
		const idVec3 v1 = idDrawVert::GetSkinnedDrawVertPosition( tri->verts[ tri->indexes[ i + 0 ] ], joints );
		const idVec3 v2 = idDrawVert::GetSkinnedDrawVertPosition( tri->verts[ tri->indexes[ i + 1 ] ], joints );
		const idVec3 v3 = idDrawVert::GetSkinnedDrawVertPosition( tri->verts[ tri->indexes[ i + 2 ] ], joints );

		if( cullType != CT_TWO_SIDED )
		{
			const idVec3 d1 = v2 - v1;
			const idVec3 d2 = v3 - v1;
			const idVec3 normal = d2.Cross( d1 );
			const idVec3 dir = v1 - localViewOrigin;
			const float side = normal * dir;
			if( ( cullType == CT_BACK_SIDED ) ? ( side <= 0.0f ) : ( side >= 0.0f ) )
			{
				continue;	// triangle backfacing; skip only this triangle, never whole surface
			}
		}

		idFixedWinding w;
		w.SetNumPoints( 3 );
		R_LocalPointToGlobal( surf->space->modelMatrixAbs, v1, w[0].ToVec3() );
		R_LocalPointToGlobal( surf->space->modelMatrixAbs, v2, w[1].ToVec3() );
		R_LocalPointToGlobal( surf->space->modelMatrixAbs, v3, w[2].ToVec3() );
		w[0].s = w[0].t = w[1].s = w[1].t = w[2].s = w[2].t = 0.0f;
		R_PprClipWindingToScissor( w, viewDef, nearClipPlane, vw, vh, minPx, maxPx, minPy, maxPy, anyClippedPt );
	}

	if( !anyClippedPt )
	{
		return false;
	}
	outScissor[0] = Max( 0, ( int )idMath::Floor( minPx ) );
	outScissor[1] = Max( 0, ( int )idMath::Floor( minPy ) );
	outScissor[2] = Min( vw - 1, ( int )idMath::Ceil( maxPx ) );
	outScissor[3] = Min( vh - 1, ( int )idMath::Ceil( maxPy ) );
	return outScissor[0] <= outScissor[2] && outScissor[1] <= outScissor[3];
}

static bool R_PprClipBoxCornersScissor( const idVec3 corners[8], const viewDef_t* viewDef, const idPlane& nearClipPlane, int vw, int vh, int outScissor[4] )
{
	static const int faces[6][4] =
	{
		{ 0, 1, 2, 3 }, { 7, 6, 5, 4 },
		{ 0, 4, 5, 1 }, { 1, 5, 6, 2 },
		{ 2, 6, 7, 3 }, { 3, 7, 4, 0 }
	};

	float minPx = ( float )vw;
	float maxPx = -1.0f;
	float minPy = ( float )vh;
	float maxPy = -1.0f;
	bool anyClippedPt = false;
	for( int f = 0; f < 6; f++ )
	{
		idFixedWinding w;
		w.SetNumPoints( 4 );
		for( int k = 0; k < 4; k++ )
		{
			w[k].ToVec3() = corners[ faces[f][k] ];
			w[k].s = w[k].t = 0.0f;
		}
		R_PprClipWindingToScissor( w, viewDef, nearClipPlane, vw, vh, minPx, maxPx, minPy, maxPy, anyClippedPt );
	}
	if( !anyClippedPt )
	{
		return false;
	}
	outScissor[0] = Max( 0, ( int )idMath::Floor( minPx ) );
	outScissor[1] = Max( 0, ( int )idMath::Floor( minPy ) );
	outScissor[2] = Min( vw - 1, ( int )idMath::Ceil( maxPx ) );
	outScissor[3] = Min( vh - 1, ( int )idMath::Ceil( maxPy ) );
	return outScissor[0] <= outScissor[2] && outScissor[1] <= outScissor[3];
}

static bool R_PprClipBoundsScissor( const idBounds& bounds, const viewDef_t* viewDef, const idPlane& nearClipPlane, int vw, int vh, int outScissor[4] )
{
	if( bounds.IsCleared() )
	{
		return false;
	}
	const idVec3& b0 = bounds[0];
	const idVec3& b1 = bounds[1];
	const idVec3 corners[8] =
	{
		idVec3( b0.x, b0.y, b0.z ), idVec3( b1.x, b0.y, b0.z ), idVec3( b1.x, b1.y, b0.z ), idVec3( b0.x, b1.y, b0.z ),
		idVec3( b0.x, b0.y, b1.z ), idVec3( b1.x, b0.y, b1.z ), idVec3( b1.x, b1.y, b1.z ), idVec3( b0.x, b1.y, b1.z )
	};
	return R_PprClipBoxCornersScissor( corners, viewDef, nearClipPlane, vw, vh, outScissor );
}

struct pprSurfNode_t
{
	drawSurf_t*		surf;
	pprSurfNode_t*	next;
};

struct pprCluster_t
{
	idPlane			relPlane;
	idVec3			origin;
	idVec3			axisU;
	idVec3			axisV;
	float			minU, maxU;
	float			minV, maxV;
	int				scissor[4];
	uint32			flags;
	pprSurfNode_t*	surfHead;
};

struct pprClusterList_t
{
	pprCluster_t*	items;
	int				num;
	int				cap;
};

static void R_PprAccumulateBoxSlabExtents( pprCluster_t& cluster, const idPlane& relPlane, const idVec3 cornersRel[8], float eps )
{
	auto addPt = [&]( const idVec3& pt )
	{
		const idVec3 d = pt - cluster.origin;
		const float u = d * cluster.axisU;
		const float vv = d * cluster.axisV;
		cluster.minU = Min( cluster.minU, u );
		cluster.maxU = Max( cluster.maxU, u );
		cluster.minV = Min( cluster.minV, vv );
		cluster.maxV = Max( cluster.maxV, vv );
	};

	const float slabEps = eps + 1e-3f;
	float dCorner[8];
	bool allInSlab = true;
	for( int c = 0; c < 8; c++ )
	{
		dCorner[c] = relPlane.Distance( cornersRel[c] );
		if( idMath::Fabs( dCorner[c] ) > slabEps )
		{
			allInSlab = false;
		}
	}
	if( allInSlab )
	{
		for( int c = 0; c < 8; c++ )
		{
			addPt( cornersRel[c] );
		}
		return;
	}

	static const int boxEdges[12][2] =
	{
		{ 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 },
		{ 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 },
		{ 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 }
	};

	bool anyAdded = false;
	for( int c = 0; c < 8; c++ )
	{
		if( idMath::Fabs( dCorner[c] ) <= slabEps )
		{
			addPt( cornersRel[c] );
			anyAdded = true;
		}
	}
	for( int e = 0; e < 12; e++ )
	{
		const int a = boxEdges[e][0];
		const int b = boxEdges[e][1];
		const float dA = dCorner[a];
		const float dB = dCorner[b];
		const float denom = dB - dA;
		if( idMath::Fabs( denom ) <= 1e-6f )
		{
			continue;
		}
		if( ( dA < -slabEps && dB > -slabEps ) || ( dA > -slabEps && dB < -slabEps ) )
		{
			const float t = ( -slabEps - dA ) / denom;
			addPt( cornersRel[a] + ( cornersRel[b] - cornersRel[a] ) * t );
			anyAdded = true;
		}
		if( ( dA < slabEps && dB > slabEps ) || ( dA > slabEps && dB < slabEps ) )
		{
			const float t = ( slabEps - dA ) / denom;
			addPt( cornersRel[a] + ( cornersRel[b] - cornersRel[a] ) * t );
			anyAdded = true;
		}
	}
	if( !anyAdded )
	{
		for( int c = 0; c < 8; c++ )
		{
			addPt( cornersRel[c] );
		}
	}
}

static int R_PprInsertCluster( pprClusterList_t& clusters, const idPlane& relPlane, const int scissor[4], float eps, uint32 flags )
{
	for( int i = 0; i < clusters.num; i++ )
	{
		pprCluster_t& c = clusters.items[i];
		if( ( c.relPlane.Normal() * relPlane.Normal() ) > 0.9998f && idMath::Fabs( c.relPlane[3] - relPlane[3] ) <= eps )
		{
			c.scissor[0] = Min( c.scissor[0], scissor[0] );
			c.scissor[1] = Min( c.scissor[1], scissor[1] );
			c.scissor[2] = Max( c.scissor[2], scissor[2] );
			c.scissor[3] = Max( c.scissor[3], scissor[3] );
			c.flags |= flags;
			return i;
		}
	}
	if( clusters.num >= clusters.cap )
	{
		const int newCap = ( clusters.cap > 0 ) ? ( clusters.cap * 2 ) : ( PPR_MAX_PLANES * 4 );
		pprCluster_t* newItems = ( pprCluster_t* )R_FrameAlloc( newCap * ( int )sizeof( pprCluster_t ) );
		if( clusters.num > 0 )
		{
			memcpy( newItems, clusters.items, ( size_t )clusters.num * sizeof( pprCluster_t ) );
		}
		clusters.items = newItems;
		clusters.cap = newCap;
	}
	pprCluster_t& nc = clusters.items[ clusters.num++ ];
	nc.relPlane = relPlane;
	nc.origin = relPlane.Normal() * -relPlane[3];
	relPlane.Normal().NormalVectors( nc.axisU, nc.axisV );
	nc.axisU.Normalize();
	nc.axisV.Normalize();
	nc.minU = 1e30f;
	nc.maxU = -1e30f;
	nc.minV = 1e30f;
	nc.maxV = -1e30f;
	memcpy( nc.scissor, scissor, sizeof( nc.scissor ) );
	nc.flags = flags;
	nc.surfHead = NULL;
	return clusters.num - 1;
}

static void R_PprFinalizeClusters( pprClusterList_t& clusters, int maxKeep, bool assignPanelId, bool fallbackDropped, bool& outAnyFallback,
								   pprPlane_t outPlanes[ PPR_MAX_PLANES ], int& outCount )
{
	outAnyFallback = false;
	const int total = clusters.num;
	if( total <= 0 )
	{
		outCount = 0;
		return;
	}
	int* order = ( int* )R_FrameAlloc( total * ( int )sizeof( int ) );
	for( int i = 0; i < total; i++ )
	{
		order[i] = i;
	}
	auto areaOf = [&]( const pprCluster_t& c ) -> int64
	{
		return int64( Max( 0, c.scissor[2] - c.scissor[0] + 1 ) ) * int64( Max( 0, c.scissor[3] - c.scissor[1] + 1 ) );
	};
	for( int i = 1; i < total; i++ )
	{
		const int key = order[i];
		const int64 keyArea = areaOf( clusters.items[ key ] );
		int j = i - 1;
		while( j >= 0 && areaOf( clusters.items[ order[j] ] ) < keyArea )
		{
			order[ j + 1 ] = order[j];
			j--;
		}
		order[ j + 1 ] = key;
	}

	outCount = Min( total, maxKeep );
	for( int k = 0; k < outCount; k++ )
	{
		pprCluster_t& c = clusters.items[ order[k] ];
		const float centerU = ( c.minU <= c.maxU ) ? 0.5f * ( c.minU + c.maxU ) : 0.0f;
		const float centerV = ( c.minV <= c.maxV ) ? 0.5f * ( c.minV + c.maxV ) : 0.0f;
		const float halfExtU = ( c.minU <= c.maxU ) ? Max( 0.01f, 0.5f * ( c.maxU - c.minU ) ) : 1e4f;
		const float halfExtV = ( c.minV <= c.maxV ) ? Max( 0.01f, 0.5f * ( c.maxV - c.minV ) ) : 1e4f;
		const idVec3 center = c.origin + centerU * c.axisU + centerV * c.axisV;

		pprPlane_t& p = outPlanes[k];
		p.plane.Set( c.relPlane[0], c.relPlane[1], c.relPlane[2], c.relPlane[3] );
		p.centerAndExtU.Set( center.x, center.y, center.z, halfExtU );
		p.axisUAndExtV.Set( c.axisU.x, c.axisU.y, c.axisU.z, halfExtV );
		p.axisVAndPad.Set( c.axisV.x, c.axisV.y, c.axisV.z, 0.0f );
		memcpy( p.scissor, c.scissor, sizeof( p.scissor ) );
		p.meta[0] = 0;
		p.meta[1] = 0;
		p.meta[2] = 0;
		p.meta[3] = c.flags;

		if( assignPanelId )
		{
			for( pprSurfNode_t* node = c.surfHead; node != NULL; node = node->next )
			{
				node->surf->pprPanelId = ( byte )( k + 1 );
			}
		}
	}
	if( fallbackDropped )
	{
		for( int k = outCount; k < total; k++ )
		{
			pprCluster_t& c = clusters.items[ order[k] ];
			for( pprSurfNode_t* node = c.surfHead; node != NULL; node = node->next )
			{
				node->surf->pprPanelId = 0xFF;
				outAnyFallback = true;
			}
		}
	}

	for( int i = 0; i < outCount; i++ )
	{
		pprPlane_t& pi = outPlanes[i];
		const idVec3 ni( pi.plane.x, pi.plane.y, pi.plane.z );
		const float di = pi.plane.w;
		uint32 mask = 0;
		for( int j = 0; j < outCount; j++ )
		{
			if( i == j )
			{
				continue;
			}
			const pprPlane_t& pj = outPlanes[j];
			if( pj.scissor[2] < pi.scissor[0] || pj.scissor[0] > pi.scissor[2] || pj.scissor[3] < pi.scissor[1] || pj.scissor[1] > pi.scissor[3] )
			{
				continue;
			}
			const idVec3 cj( pj.centerAndExtU.x, pj.centerAndExtU.y, pj.centerAndExtU.z );
			const idVec3 uVec = idVec3( pj.axisUAndExtV.x, pj.axisUAndExtV.y, pj.axisUAndExtV.z ) * pj.centerAndExtU.w;
			const idVec3 vVec = idVec3( pj.axisVAndPad.x, pj.axisVAndPad.y, pj.axisVAndPad.z ) * pj.axisUAndExtV.w;
			const idVec3 corners[4] =
			{
				cj - uVec - vVec,
				cj + uVec - vVec,
				cj + uVec + vVec,
				cj - uVec + vVec
			};
			for( int c = 0; c < 4; c++ )
			{
				if( ( ni * corners[c] + di ) > 0.05f )
				{
					mask |= ( 1u << j );
					break;
				}
			}
		}
		pi.meta[0] = mask;
	}
}

void R_ExtractPprPlanes( viewDef_t* viewDef )
{
	if( viewDef == NULL )
	{
		return;
	}
	viewDef->pprView = NULL;

	auto compactExtPlanesForSkip = [&]()
	{
		int writeIdx = 0;
		for( int i = 0; i < s_numPprExtPlanes; i++ )
		{
			const pprExtPlaneReg_t& reg = s_pprExtPlanes[i];
			if( reg.frameCount == tr.frameCount && reg.viewDef != viewDef )
			{
				s_pprExtPlanes[ writeIdx++ ] = reg;
			}
		}
		s_numPprExtPlanes = writeIdx;
	};

	if( !r_ppr.GetBool() || !viewDef->isMainView || viewDef->isSubview || viewDef->targetRender != NULL
			|| ( viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_NOAMBIENT ) ) )
	{
		compactExtPlanesForSkip();
		return;
	}

	if( !viewDef->pprOpaqueSurfaces && !viewDef->pprTranslucentSurfaces && s_numPprExtPlanes == 0 )
	{
		return;
	}

	const int vw = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
	const int vh = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;
	if( vw < 2 || vh < 2 )
	{
		compactExtPlanesForSkip();
		return;
	}

	const float eps = Max( 0.01f, r_pprPlanarEpsilon.GetFloat() );
	const int maxPlanes = idMath::ClampInt( 1, PPR_MAX_PLANES, r_pprMaxPlanes.GetInteger() );
	const idVec3 eyeRel = R_RelativeEye( viewDef );

	idPlane nearClipPlane;
	nearClipPlane.Normal() = viewDef->renderView.viewaxis[0];
	nearClipPlane.Normalize();
	const float zNear = Max( r_znear.GetFloat(), 0.1f );
	nearClipPlane[3] = -( nearClipPlane.Normal() * ( viewDef->renderView.vieworg + nearClipPlane.Normal() * zNear ) );

	pprClusterList_t opaqueClusters = { NULL, 0, 0 };
	pprClusterList_t translucentClusters = { NULL, 0, 0 };

	for( int i = 0; i < viewDef->numDrawSurfs; i++ )
	{
		drawSurf_t* surf = viewDef->drawSurfs[i];
		if( surf == NULL || surf->material == NULL || !surf->material->TestMaterialFlag( MF_PPR ) )
		{
			continue;
		}
		if( surf->space == NULL || surf->space->isGuiSurface || surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f )
		{
			continue;
		}
		// H7: skip non-structural debris shards
		const idRenderEntityLocal* entityDef = surf->space->entityDef;
		if( entityDef != NULL && ( entityDef->parms.entityFlags & RE_FLAG_DEBRIS_PIECE ) != 0 )
		{
			continue;
		}
		const srfTriangles_t* tri = surf->frontEndGeo;
		if( tri == NULL || tri->verts == NULL || tri->indexes == NULL || tri->numVerts < 3 || tri->numIndexes < 3 )
		{
			continue;
		}

		const bool isTranslucent = ( surf->material->Coverage() == MC_TRANSLUCENT );
		if( isTranslucent && surf->material->GetSort() < SS_FAR )
		{
			continue;
		}
		const cullType_t cullType = surf->material->GetCullType();
		const bool isTwoSided = ( cullType == CT_TWO_SIDED );
		const bool isBackSided = ( cullType == CT_BACK_SIDED );
		const idJointMat* joints = ( tri->staticModelWithJoints != NULL && r_useGPUSkinning.GetBool() ) ? tri->staticModelWithJoints->jointsInverted : NULL;
		const bool isStaticGeo = ( entityDef != NULL && entityDef->parms.hModel != NULL
								   && entityDef->parms.hModel->IsDynamicModel() == DM_STATIC
								   && entityDef->parms.callback == NULL
								   && ( entityDef->parms.entityFlags & RE_FLAG_GPU_CLOTH ) == 0
								   && surf->material->Deform() == DFRM_NONE );

		const float* mAbs = surf->space->modelMatrixAbs;
		float minColSq = 0.0f;
		float maxColSq = 0.0f;
		for( int c = 0; c < 3; c++ )
		{
			const float lenSq = mAbs[c * 4 + 0] * mAbs[c * 4 + 0] + mAbs[c * 4 + 1] * mAbs[c * 4 + 1] + mAbs[c * 4 + 2] * mAbs[c * 4 + 2];
			if( c == 0 )
			{
				minColSq = lenSq;
				maxColSq = lenSq;
			}
			else
			{
				minColSq = Min( minColSq, lenSq );
				maxColSq = Max( maxColSq, lenSq );
			}
		}
		const float scaleMin = idMath::Sqrt( minColSq );
		const float scaleMax = idMath::Sqrt( maxColSq );

		if( !R_PprCheckSurfacePlanarity( tri, joints, surf->space->modelMatrixRel, scaleMin, scaleMax, eps, isTwoSided, isStaticGeo, surf->material->GetName() ) )
		{
			if( !isTranslucent )
			{
				surf->pprPanelId = 0xFF;	// route curved opaque misuse to SSR / envprobe fallback
				extern idCVar r_ssr;
				if( r_ssr.GetBool() )
				{
					viewDef->ssrSurfaces = true;
				}
			}
			continue;
		}

		idPlane relPlane;
		if( !R_PprBuildRelativePlane( tri, joints, surf->space->modelMatrixRel, relPlane ) )
		{
			continue;
		}
		if( isBackSided )
		{
			relPlane = -relPlane;
		}

		float eyeDist = relPlane.Distance( eyeRel );
		if( isTwoSided && eyeDist < -0.05f )
		{
			relPlane = -relPlane;
			eyeDist = -eyeDist;
		}
		if( eyeDist <= 0.05f )
		{
			continue;
		}

		const bool useBoundsFastPath = ( joints == NULL && !tri->bounds.IsCleared() && surf->material->Deform() == DFRM_NONE );
		idVec3 localCorners[8];
		idVec3 cornersAbs[8];
		int scissor[4];
		if( useBoundsFastPath )
		{
			const idVec3& b0 = tri->bounds[0];
			const idVec3& b1 = tri->bounds[1];
			localCorners[0].Set( b0.x, b0.y, b0.z );
			localCorners[1].Set( b1.x, b0.y, b0.z );
			localCorners[2].Set( b1.x, b1.y, b0.z );
			localCorners[3].Set( b0.x, b1.y, b0.z );
			localCorners[4].Set( b0.x, b0.y, b1.z );
			localCorners[5].Set( b1.x, b0.y, b1.z );
			localCorners[6].Set( b1.x, b1.y, b1.z );
			localCorners[7].Set( b0.x, b1.y, b1.z );
			for( int c = 0; c < 8; c++ )
			{
				R_LocalPointToGlobal( surf->space->modelMatrixAbs, localCorners[c], cornersAbs[c] );
			}
			if( !R_PprClipBoxCornersScissor( cornersAbs, viewDef, nearClipPlane, vw, vh, scissor ) )
			{
				continue;
			}
		}
		else if( !R_PprClipSurfaceScissor( surf, viewDef, joints, nearClipPlane, cullType, vw, vh, scissor ) )
		{
			continue;
		}

		pprClusterList_t& dstList = isTranslucent ? translucentClusters : opaqueClusters;
		const int cIdx = R_PprInsertCluster( dstList, relPlane, scissor, eps, isTranslucent ? 1u : 0u );
		pprCluster_t& cluster = dstList.items[ cIdx ];
		if( useBoundsFastPath )
		{
			idVec3 cornersRel[8];
			for( int c = 0; c < 8; c++ )
			{
				R_LocalPointToGlobal( surf->space->modelMatrixRel, localCorners[c], cornersRel[c] );
			}
			R_PprAccumulateBoxSlabExtents( cluster, relPlane, cornersRel, eps );
		}
		else
		{
			for( int v = 0; v < tri->numVerts; v++ )
			{
				idVec3 vRel;
				R_LocalPointToGlobal( surf->space->modelMatrixRel, idDrawVert::GetSkinnedDrawVertPosition( tri->verts[v], joints ), vRel );
				const idVec3 d = vRel - cluster.origin;
				const float u = d * cluster.axisU;
				const float vv = d * cluster.axisV;
				cluster.minU = Min( cluster.minU, u );
				cluster.maxU = Max( cluster.maxU, u );
				cluster.minV = Min( cluster.minV, vv );
				cluster.maxV = Max( cluster.maxV, vv );
			}
		}
		pprSurfNode_t* node = ( pprSurfNode_t* )R_FrameAlloc( ( int )sizeof( pprSurfNode_t ) );
		node->surf = surf;
		node->next = cluster.surfHead;
		cluster.surfHead = node;
	}

	// H4: ingest external fluid / basin planes registered for this frame/view
	int extWriteIdx = 0;
	for( int i = 0; i < s_numPprExtPlanes; i++ )
	{
		const pprExtPlaneReg_t& reg = s_pprExtPlanes[i];
		if( reg.frameCount != tr.frameCount )
		{
			continue;
		}
		if( reg.viewDef != NULL && reg.viewDef != viewDef )
		{
			s_pprExtPlanes[ extWriteIdx++ ] = reg;
			continue;
		}
		idPlane relPlane = reg.worldPlane;
		const idVec3 n = relPlane.Normal();
		const idVec3 ro( ( float )viewDef->renderOrigin.x, ( float )viewDef->renderOrigin.y, ( float )viewDef->renderOrigin.z );
		relPlane[3] = reg.worldPlane[3] + ( n * ro );

		float eyeDist = relPlane.Distance( eyeRel );
		if( eyeDist <= 0.05f )
		{
			continue;
		}

		int scissor[4];
		if( !R_PprClipBoundsScissor( reg.worldBounds, viewDef, nearClipPlane, vw, vh, scissor ) )
		{
			continue;
		}

		pprClusterList_t& dstList = reg.translucent ? translucentClusters : opaqueClusters;
		const uint32 flags = ( reg.translucent ? 1u : 0u ) | 2u;
		const int cIdx = R_PprInsertCluster( dstList, relPlane, scissor, eps, flags );
		pprCluster_t& cluster = dstList.items[ cIdx ];
		const idVec3 b0 = reg.worldBounds[0] - ro;
		const idVec3 b1 = reg.worldBounds[1] - ro;
		for( int c = 0; c < 8; c++ )
		{
			const idVec3 pt( ( c & 1 ) ? b1.x : b0.x, ( c & 2 ) ? b1.y : b0.y, ( c & 4 ) ? b1.z : b0.z );
			const idVec3 d = pt - cluster.origin;
			const float u = d * cluster.axisU;
			const float vv = d * cluster.axisV;
			cluster.minU = Min( cluster.minU, u );
			cluster.maxU = Max( cluster.maxU, u );
			cluster.minV = Min( cluster.minV, vv );
			cluster.maxV = Max( cluster.maxV, vv );
		}
	}
	s_numPprExtPlanes = extWriteIdx;

	if( opaqueClusters.num == 0 && translucentClusters.num == 0 )
	{
		return;
	}

	pprView_t* pprView = ( pprView_t* )R_ClearedFrameAlloc( sizeof( pprView_t ) );
	bool anyOpaqueFallback = false;
	bool anyTransFallback = false;
	R_PprFinalizeClusters( opaqueClusters, maxPlanes, true, true, anyOpaqueFallback, pprView->opaquePlanes, pprView->numOpaquePlanes );
	R_PprFinalizeClusters( translucentClusters, maxPlanes, true, false, anyTransFallback, pprView->translucentPlanes, pprView->numTranslucentPlanes );
	if( anyOpaqueFallback )
	{
		extern idCVar r_ssr;
		if( r_ssr.GetBool() )
		{
			viewDef->ssrSurfaces = true;
		}
	}
	if( pprView->numOpaquePlanes == 0 && pprView->numTranslucentPlanes == 0 )
	{
		return;
	}
	viewDef->pprView = pprView;
}

/*
================
R_BuildWorldPlaneForSurf

WP-J25 ( Wave 4C ): computes the world-space plane of the first non-degenerate triangle
of a surface (matching R_PlaneForSurface / CT_BACK_SIDED convention).
================
*/
static bool R_BuildWorldPlaneForSurf( const drawSurf_t* surf, idPlane& outPlane )
{
	if( surf == NULL || surf->frontEndGeo == NULL || surf->space == NULL || surf->material == NULL )
	{
		return false;
	}
	const srfTriangles_t* tri = surf->frontEndGeo;
	if( tri->verts == NULL || tri->indexes == NULL || tri->numIndexes < 3 )
	{
		return false;
	}

	const idJointMat* joints = ( tri->staticModelWithJoints != NULL && r_useGPUSkinning.GetBool() ) ? tri->staticModelWithJoints->jointsInverted : NULL;
	for( int idx = 0; idx + 2 < tri->numIndexes; idx += 3 )
	{
		const idVec3 l0 = idDrawVert::GetSkinnedDrawVertPosition( tri->verts[tri->indexes[idx + 0]], joints );
		const idVec3 l1 = idDrawVert::GetSkinnedDrawVertPosition( tri->verts[tri->indexes[idx + 1]], joints );
		const idVec3 l2 = idDrawVert::GetSkinnedDrawVertPosition( tri->verts[tri->indexes[idx + 2]], joints );
		idVec3 g0, g1, g2;
		R_LocalPointToGlobal( surf->space->modelMatrixAbs, l0, g0 );
		R_LocalPointToGlobal( surf->space->modelMatrixAbs, l1, g1 );
		R_LocalPointToGlobal( surf->space->modelMatrixAbs, l2, g2 );
		if( outPlane.FromPoints( g0, g1, g2, true ) )
		{
			if( surf->material->GetCullType() == CT_BACK_SIDED )
			{
				outPlane = -outPlane;
			}
			return true;
		}
	}
	return false;
}

/*
================
R_GenerateHeroMirrorSubView

WP-J25 ( Wave 4C ): renders at most one opt-in linear HDR planar reflection subview into
_mirrorRender0 for MF_REFRACT surfaces that declare mirrorRenderMap while r_refract 1
and r_heroMirrors 1. Coplanar front-facing hero surfaces share _mirrorRender0 via
SURF_FLAG_REFRACT_MIRROR; off-plane/other-height pools fall back cleanly to cubemap + F.
Must run BEFORE SS_SUBVIEW surfaces so clearing _currentRenderHDR never wipes retail mirrors.
================
*/
static void R_GenerateHeroMirrorSubView( const drawSurf_t* const drawSurfs[], const int numDrawSurfs )
{
	if( tr.viewDef == NULL || tr.viewDef->isSubview || tr.viewDef->isRefractMirror
			|| tr.viewDef->targetRender != NULL
			|| ( tr.viewDef->renderView.rdflags & RDF_IRRADIANCE ) != 0
			|| !tr.viewDef->hasRefractMirrorSurfaces )
	{
		return;
	}
	if( !r_refract.GetBool() || !r_heroMirrors.GetBool() || !R_UseHiZ() )
	{
		return;
	}

	const drawSurf_t* bestSurf = NULL;
	idPlane bestPlane;
	float bestEyeDist = 0.0f;
	float bestScore = 0.0f;

	for( int i = 0; i < numDrawSurfs; i++ )
	{
		const drawSurf_t* surf = drawSurfs[i];
		if( surf == NULL || surf->material == NULL || surf->space == NULL )
		{
			continue;
		}
		const idMaterial* mat = surf->material;
		if( !mat->TestMaterialFlag( MF_REFRACT ) || !mat->HasRefractMirror() )
		{
			continue;
		}
		if( surf->space->isGuiSurface || surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f )
		{
			continue;
		}

		idPlane worldPlane;
		if( !R_BuildWorldPlaneForSurf( surf, worldPlane ) )
		{
			continue;
		}
		if( mat->GetCullType() == CT_TWO_SIDED && worldPlane.Distance( tr.viewDef->renderView.vieworg ) < 0.0f )
		{
			worldPlane = -worldPlane;
		}
		const float eyeDist = worldPlane.Distance( tr.viewDef->renderView.vieworg );
		if( eyeDist <= 0.05f )
		{
			continue;
		}

		idBounds ndcBounds;
		if( R_PreciseCullRefractMirrorSurface( surf, ndcBounds ) )
		{
			continue;
		}
		const idScreenRect* v = &tr.viewDef->viewport;
		idScreenRect scissor;
		scissor.x1 = v->x1 + idMath::Ftoi( ( v->x2 - v->x1 + 1 ) * 0.5f * ( ndcBounds[0][0] + 1.0f ) );
		scissor.y1 = v->y1 + idMath::Ftoi( ( v->y2 - v->y1 + 1 ) * 0.5f * ( ndcBounds[0][1] + 1.0f ) );
		scissor.x2 = v->x1 + idMath::Ftoi( ( v->x2 - v->x1 + 1 ) * 0.5f * ( ndcBounds[1][0] + 1.0f ) );
		scissor.y2 = v->y1 + idMath::Ftoi( ( v->y2 - v->y1 + 1 ) * 0.5f * ( ndcBounds[1][1] + 1.0f ) );
		scissor.Expand();
		scissor.Intersect( tr.viewDef->scissor );
		if( scissor.IsEmpty() )
		{
			continue;
		}

		const float score = ( float )( scissor.GetWidth() * scissor.GetHeight() ) / Max( 1.0f, eyeDist );
		if( bestSurf == NULL || score > bestScore )
		{
			bestSurf = surf;
			bestPlane = worldPlane;
			bestEyeDist = eyeDist;
			bestScore = score;
		}
	}

	if( bestSurf == NULL )
	{
		return;
	}

	const idMaterial* bestMat = bestSurf->material;
	const int maxRes = idMath::ClampInt( 64, 2048, r_mirrorMaxRes.GetInteger() );
	const int w = idMath::ClampInt( 16, Min( maxRes, renderSystem->GetWidth() ), ( int )bestMat->GetRefractMirrorWidth() );
	const int h = idMath::ClampInt( 16, Min( maxRes, renderSystem->GetHeight() ), ( int )bestMat->GetRefractMirrorHeight() );

	viewDef_t* parms = ( viewDef_t* )R_FrameAlloc( sizeof( *parms ) );
	*parms = *tr.viewDef;
	parms->renderView.viewID = 0;
	parms->targetRender = nullptr;
	parms->isSubview = true;
	parms->isMirror = ( ( ( int )true ^ ( int )tr.viewDef->isMirror ) != 0 );
	parms->isRefractMirror = true;

	orientation_t surface;
	surface.origin = bestPlane.Normal() * -bestPlane[3];
	surface.axis[0] = bestPlane.Normal();
	surface.axis[0].NormalVectors( surface.axis[1], surface.axis[2] );
	surface.axis[2] = -surface.axis[2];

	orientation_t camera;
	camera.origin = surface.origin;
	camera.axis[0] = -surface.axis[0];
	camera.axis[1] = surface.axis[1];
	camera.axis[2] = surface.axis[2];

	R_MirrorPoint( tr.viewDef->renderView.vieworg, &surface, &camera, parms->renderView.vieworg );
	R_MirrorVector( tr.viewDef->renderView.viewaxis[0], &surface, &camera, parms->renderView.viewaxis[0] );
	R_MirrorVector( tr.viewDef->renderView.viewaxis[1], &surface, &camera, parms->renderView.viewaxis[1] );
	R_MirrorVector( tr.viewDef->renderView.viewaxis[2], &surface, &camera, parms->renderView.viewaxis[2] );

	idVec3 globalCenter( 0.0f );
	if( bestSurf->frontEndGeo != NULL && !bestSurf->frontEndGeo->bounds.IsCleared() )
	{
		const idVec3 localCenter = ( bestSurf->frontEndGeo->bounds[0] + bestSurf->frontEndGeo->bounds[1] ) * 0.5f;
		R_LocalPointToGlobal( bestSurf->space->modelMatrixAbs, localCenter, globalCenter );
	}
	const float centerDist = bestPlane.Distance( globalCenter );
	parms->initialViewAreaOrigin = globalCenter + bestPlane.Normal() * ( 16.0f - centerDist );

	// Shift oblique clip plane slightly below the mirror plane (bestPlane[3] + clipOffset)
	// so points at and above the water surface satisfy (N . X + dShifted) > 0, while
	// GLMatrix R_ObliqueProjection receives camera-space offset directly via clipPlanes[0][3].
	const float clipOffset = Min( 1.0f, bestEyeDist * 0.5f );
	const float dShifted = bestPlane[3] + clipOffset;
	parms->numClipPlanes = 1;
	parms->clipPlanes[0].SetNormal( bestPlane.Normal() );
	parms->clipPlanes[0][3] = ( bestPlane.Normal() * parms->renderView.vieworg ) + dShifted;
	parms->isObliqueProjection = true;

	tr.CropRenderSize( w, h );
	tr.GetCroppedViewport( &parms->viewport );
	parms->windowRect = parms->viewport;
	parms->superSample = 1.0f;
	parms->scissor.x1 = 0;
	parms->scissor.y1 = 0;
	parms->scissor.x2 = parms->viewport.x2 - parms->viewport.x1;
	parms->scissor.y2 = parms->viewport.y2 - parms->viewport.y1;
	parms->superView = tr.viewDef;
	parms->subviewSurface = bestSurf;

	R_RenderView( parms );
	tr.CaptureRenderToImage( "_mirrorRender0", false );
	tr.UnCrop();

	tr.viewDef->hasHeroMirrorPlane = true;
	tr.viewDef->heroMirrorPlane = bestPlane;

	// Share _mirrorRender0 across coplanar front-facing hero refract surfaces; off-plane pools
	// keep SURF_FLAG_REFRACT_MIRROR cleared and fall back cleanly to cubemap + Fresnel.
	for( int i = 0; i < numDrawSurfs; i++ )
	{
		const drawSurf_t* surf = drawSurfs[i];
		if( surf == NULL || surf->material == NULL || surf->space == NULL )
		{
			continue;
		}
		if( !surf->material->TestMaterialFlag( MF_REFRACT ) || !surf->material->HasRefractMirror() )
		{
			continue;
		}
		if( surf->space->isGuiSurface || surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f )
		{
			continue;
		}
		idPlane surfPlane;
		if( !R_BuildWorldPlaneForSurf( surf, surfPlane ) )
		{
			continue;
		}
		if( surf->material->GetCullType() == CT_TWO_SIDED && surfPlane.Distance( tr.viewDef->renderView.vieworg ) < 0.0f )
		{
			surfPlane = -surfPlane;
		}
		const float surfEyeDist = surfPlane.Distance( tr.viewDef->renderView.vieworg );
		if( surfEyeDist > 0.05f
				&& ( surfPlane.Normal() * bestPlane.Normal() ) > 0.999f
				&& idMath::Fabs( surfPlane[3] - bestPlane[3] ) <= 1.0f )
		{
			const_cast<drawSurf_t*>( surf )->surfFlags |= SURF_FLAG_REFRACT_MIRROR;
		}
	}
}

/*
================
R_GenerateSubViews

If we need to render another view to complete the current view,
generate it first.

It is important to do this after all drawSurfs for the current
view have been generated, because it may create a subview which
would change tr.viewCount.
================
*/
bool R_GenerateSubViews( const drawSurf_t* const drawSurfs[], const int numDrawSurfs )
{
	SCOPED_PROFILE_EVENT( "R_GenerateSubViews" );

	// for testing the performance hit
	if( r_skipSubviews.GetBool() || ( tr.viewDef != NULL && tr.viewDef->isRefractMirror ) )
	{
		return false;
	}

	// WP-J25 ( Wave 4C ): render hero planar mirror before SS_SUBVIEW so clearing _currentRenderHDR never wipes retail mirrors.
	R_GenerateHeroMirrorSubView( drawSurfs, numDrawSurfs );

	// scan the surfaces until we either find a subview, or determine
	// there are no more subview surfaces.
	bool subviews = false;
	for( int i = 0; i < numDrawSurfs; i++ )
	{
		const drawSurf_t* drawSurf = drawSurfs[i];

		if( !drawSurf->material->HasSubview() )
		{
			continue;
		}

		if( R_GenerateSurfaceSubview( drawSurf ) )
		{
			subviews = true;
		}
	}

	// RB: generate subviews for environment probes that need an update
#if 0
	if( tr.viewDef->areaNum != -1 )
	{
		// go through each visible probe
		int numViewProbes = 0;

		for( viewEnvprobe_t* vProbe = tr.viewDef->viewEnvprobes; vProbe != NULL; vProbe = vProbe->next )
		{
			numViewProbes++;

			if( !vProbe->envprobeDef->irradianceImage )
			{
				R_EnvironmentProbeRender( vProbe->envprobeDef );

				subviews = true;
			}
		}
	}
#endif
	// RB end

	return subviews;
}
