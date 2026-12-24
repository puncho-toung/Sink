/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014 Carl Kenner
Copyright (C) 2016-2017 Dustin Land
Copyright (C) 2013-2024 Robert Beckebans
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
#include "Framebuffer.h"
#include "RenderPass.h"
#include <sys/DeviceManager.h>
#include <nvrhi/utils.h>

#include "VolumetricFog.h"
#include "RenderBackend_local.h"

/*
==============================================================================================

SHADOW MAPS RENDERING

==============================================================================================
*/

/*
same as D3DXMatrixOrthoOffCenterRH

http://msdn.microsoft.com/en-us/library/bb205348(VS.85).aspx
*/
static void MatrixOrthogonalProjectionRH( float m[16], float left, float right, float bottom, float top, float zNear, float zFar )
{
	m[0] = 2 / ( right - left );
	m[4] = 0;
	m[8] = 0;
	m[12] = ( left + right ) / ( left - right );
	m[1] = 0;
	m[5] = 2 / ( top - bottom );
	m[9] = 0;
	m[13] = ( top + bottom ) / ( bottom - top );
	m[2] = 0;
	m[6] = 0;
	m[10] = 1 / ( zNear - zFar );
	m[14] = zNear / ( zNear - zFar );
	m[3] = 0;
	m[7] = 0;
	m[11] = 0;
	m[15] = 1;
}

void MatrixCrop( float m[16], const idVec3 mins, const idVec3 maxs )
{
	float			scaleX, scaleY, scaleZ;
	float			offsetX, offsetY, offsetZ;

	scaleX = 2.0f / ( maxs[0] - mins[0] );
	scaleY = 2.0f / ( maxs[1] - mins[1] );

	offsetX = -0.5f * ( maxs[0] + mins[0] ) * scaleX;
	offsetY = -0.5f * ( maxs[1] + mins[1] ) * scaleY;

	scaleZ = 1.0f / ( maxs[2] - mins[2] );
	offsetZ = -mins[2] * scaleZ;

	m[ 0] = scaleX;
	m[ 4] = 0;
	m[ 8] = 0;
	m[12] = offsetX;
	m[ 1] = 0;
	m[ 5] = scaleY;
	m[ 9] = 0;
	m[13] = offsetY;
	m[ 2] = 0;
	m[ 6] = 0;
	m[10] = scaleZ;
	m[14] = offsetZ;
	m[ 3] = 0;
	m[ 7] = 0;
	m[11] = 0;
	m[15] = 1;
}

void MatrixLookAtRH( float m[16], const idVec3& eye, const idVec3& dir, const idVec3& up )
{
	idVec3 dirN;
	idVec3 upN;
	idVec3 sideN;

	sideN = dir.Cross( up );
	sideN.Normalize();

	upN = sideN.Cross( dir );
	upN.Normalize();

	dirN = dir;
	dirN.Normalize();

	m[ 0] = sideN[0];
	m[ 4] = sideN[1];
	m[ 8] = sideN[2];
	m[12] = -( sideN * eye );
	m[ 1] = upN[0];
	m[ 5] = upN[1];
	m[ 9] = upN[2];
	m[13] = -( upN * eye );
	m[ 2] = -dirN[0];
	m[ 6] = -dirN[1];
	m[10] = -dirN[2];
	m[14] = ( dirN * eye );
	m[ 3] = 0;
	m[ 7] = 0;
	m[11] = 0;
	m[15] = 1;
}


/*
=====================
idRenderBackend::SetupShadowMapMatrices
=====================
*/
void idRenderBackend::SetupShadowMapMatrices( viewLight_t* vLight, int side, idRenderMatrix& lightProjectionRenderMatrix, idRenderMatrix& lightViewRenderMatrix )
{
	if( vLight->parallel && side >= 0 )
	{
		assert( side >= 0 && side < 6 );

		// ---- TRACK S ( S1 ): the primary sun's cascade on the map-anchored grid ----
		// the frontend's decide pass placed this cascade's window ( r_shadowCache >= 1, main view );
		// without a record this is today's crop below
		const shadowCacheCascade_t* cascade = R_ShadowCacheCascade( viewDef, vLight, side );
		if( cascade != NULL )
		{
			R_ShadowCacheParallelMatrices( *viewDef->shadowCacheView, *cascade, lightViewRenderMatrix, lightProjectionRenderMatrix );

			vLight->shadowV[side] = lightViewRenderMatrix;
			vLight->shadowP[side] = lightProjectionRenderMatrix;

#if defined( USE_NVRHI )
			ALIGNTYPE16 const idRenderMatrix matClipToUvzw(
				1.0f,  0.0f, 0.0f,  0.0f,
				0.0f, -1.0f, 0.0f,  0.0f,
				0.0f,  0.0f, 2.0f, -1.0f,
				0.0f,  0.0f, 0.0f,  1.0f
			);

			idRenderMatrix::Multiply( matClipToUvzw, lightProjectionRenderMatrix, vLight->shadowP[side] );
#endif
			return;
		}
		// ---- END TRACK S ----

		// original light direction is from surface to light origin
		idVec3 lightDir = -vLight->lightCenter;
		if( lightDir.Normalize() == 0.0f )
		{
			lightDir[2] = -1.0f;
		}

		idMat3 rotation = lightDir.ToMat3();
		//idAngles angles = lightDir.ToAngles();
		//idMat3 rotation = angles.ToMat3();

		const idVec3 viewDir = viewDef->renderView.viewaxis[0];
		// relative eye: the light volume ( inverseBaseLightProject ) and the cascade corners
		// ( frustumMVPs ) below are both relative to the view's renderOrigin
		const idVec3 viewPos = R_RelativeEye( viewDef );

#if 1
		idRenderMatrix::CreateViewMatrix( viewPos, rotation, lightViewRenderMatrix );
#else
		float lightViewMatrix[16];
		MatrixLookAtRH( lightViewMatrix, viewPos, lightDir, viewDir );
		idRenderMatrix::Transpose( *( idRenderMatrix* )lightViewMatrix, lightViewRenderMatrix );
#endif

		idBounds lightBounds;
		lightBounds.Clear();

		ALIGNTYPE16 frustumCorners_t corners;
		idRenderMatrix::GetFrustumCorners( corners, vLight->inverseBaseLightProject, bounds_zeroOneCube );

		idVec4 point, transf;
		for( int j = 0; j < 8; j++ )
		{
			point[0] = corners.x[j];
			point[1] = corners.y[j];
			point[2] = corners.z[j];
			point[3] = 1;

			lightViewRenderMatrix.TransformPoint( point, transf );
			transf[0] /= transf[3];
			transf[1] /= transf[3];
			transf[2] /= transf[3];

			lightBounds.AddPoint( transf.ToVec3() );
		}

		float lightProjectionMatrix[16];
		MatrixOrthogonalProjectionRH( lightProjectionMatrix, lightBounds[0][0], lightBounds[1][0], lightBounds[0][1], lightBounds[1][1], -lightBounds[1][2], -lightBounds[0][2] );
		idRenderMatrix::Transpose( *( idRenderMatrix* )lightProjectionMatrix, lightProjectionRenderMatrix );


		// 	'frustumMVP' goes from global space -> camera local space -> camera projective space
		// invert the MVP projection so we can deform zero-to-one cubes into the frustum pyramid shape and calculate global bounds

		idRenderMatrix splitFrustumInverse;
		if( !idRenderMatrix::Inverse( viewDef->frustumMVPs[FRUSTUM_CASCADE1 + side], splitFrustumInverse ) )
		{
			idLib::Warning( "splitFrustumMVP invert failed" );
		}

		// splitFrustumCorners in global space
		ALIGNTYPE16 frustumCorners_t splitFrustumCorners;
		idRenderMatrix::GetFrustumCorners( splitFrustumCorners, splitFrustumInverse, bounds_unitCube );

#if 0
		idBounds splitFrustumBounds;
		splitFrustumBounds.Clear();
		for( int j = 0; j < 8; j++ )
		{
			point[0] = splitFrustumCorners.x[j];
			point[1] = splitFrustumCorners.y[j];
			point[2] = splitFrustumCorners.z[j];

			splitFrustumBounds.AddPoint( point.ToVec3() );
		}

		idVec3 center = splitFrustumBounds.GetCenter();
		float radius = splitFrustumBounds.GetRadius( center );

		//ALIGNTYPE16 frustumCorners_t splitFrustumCorners;
		splitFrustumBounds[0] = idVec3( -radius, -radius, -radius );
		splitFrustumBounds[1] = idVec3( radius, radius, radius );
		splitFrustumBounds.TranslateSelf( viewPos );
		idVec3 splitFrustumCorners2[8];
		splitFrustumBounds.ToPoints( splitFrustumCorners2 );

		for( int j = 0; j < 8; j++ )
		{
			splitFrustumCorners.x[j] = splitFrustumCorners2[j].x;
			splitFrustumCorners.y[j] = splitFrustumCorners2[j].y;
			splitFrustumCorners.z[j] = splitFrustumCorners2[j].z;
		}
#endif


		idRenderMatrix lightViewProjectionRenderMatrix;
		idRenderMatrix::Multiply( lightProjectionRenderMatrix, lightViewRenderMatrix, lightViewProjectionRenderMatrix );

		// find the bounding box of the current split in the light's clip space
		idBounds cropBounds;
		cropBounds.Clear();
		for( int j = 0; j < 8; j++ )
		{
			point[0] = splitFrustumCorners.x[j];
			point[1] = splitFrustumCorners.y[j];
			point[2] = splitFrustumCorners.z[j];
			point[3] = 1;

			lightViewRenderMatrix.TransformPoint( point, transf );
			transf[0] /= transf[3];
			transf[1] /= transf[3];
			transf[2] /= transf[3];

			cropBounds.AddPoint( transf.ToVec3() );
		}

		// don't let the frustum AABB be bigger than the light AABB
		if( cropBounds[0][0] < lightBounds[0][0] )
		{
			cropBounds[0][0] = lightBounds[0][0];
		}

		if( cropBounds[0][1] < lightBounds[0][1] )
		{
			cropBounds[0][1] = lightBounds[0][1];
		}

		if( cropBounds[1][0] > lightBounds[1][0] )
		{
			cropBounds[1][0] = lightBounds[1][0];
		}

		if( cropBounds[1][1] > lightBounds[1][1] )
		{
			cropBounds[1][1] = lightBounds[1][1];
		}

		cropBounds[0][2] = lightBounds[0][2];
		cropBounds[1][2] = lightBounds[1][2];

		// ---- TRACK J ( WP-J17 ): without TAA ( a view whose projection takes no jitter; captures excepted, which keep their
		// picture ) this cascade is snapped, as the shadow cache's windows of the main view's primary sun are: a window of the
		// split's bounding sphere's diameter, which turning the camera does not change, on a grid of its own texels anchored to
		// the map, so a moving camera moves the window by whole texels and the sun's edges stand still instead of crawling
		// ( the owner's "fold them in", 2026-11-28 ). The light's box replaces the window on an axis only where it fits whole,
		// as the cache clamps. With TAA, as before ----
		if( !viewDef->taaJittered && !( viewDef->renderView.rdflags & RDF_IRRADIANCE ) )
		{
			idVec3 splitCorners[8];
			idVec3 centre( 0.0f, 0.0f, 0.0f );
			for( int j = 0; j < 8; j++ )
			{
				point[0] = splitFrustumCorners.x[j];
				point[1] = splitFrustumCorners.y[j];
				point[2] = splitFrustumCorners.z[j];
				point[3] = 1;
				lightViewRenderMatrix.TransformPoint( point, transf );
				splitCorners[j].Set( transf[0] / transf[3], transf[1] / transf[3], transf[2] / transf[3] );
				centre += splitCorners[j];
			}
			centre *= 1.0f / 8.0f;
			// the split's radius from its near, far and the field of view ( viewDef_t::frustumSplitRadius ), the same in every
			// frame the camera turns in; the light's view is rigid, so it is the radius here too. Measured from the corners only
			// where the front end made none. Held to an eighth of a unit either way ( phase B, the reviews' cascade-snap finding )
			float radius = viewDef->frustumSplitRadius[ idMath::ClampInt( 0, MAX_FRUSTUMS - 1, FRUSTUM_CASCADE1 + side ) ];
			if( !( radius > 0.0f ) )
			{
				for( int j = 0; j < 8; j++ )
				{
					radius = Max( radius, ( splitCorners[j] - centre ).Length() );
				}
			}
			radius = idMath::Ceil( radius * 8.0f ) / 8.0f;
			const int res = shadowMapResolutions[ idMath::ClampInt( 0, MAX_SHADOWMAP_RESOLUTIONS - 1, vLight->shadowLOD ) ];
			if( radius > 0.0f && res > 1 )
			{
				// res texels cover the diameter and one texel more, so the window snapped down still holds the sphere
				const double texel = ( 2.0 * radius ) / ( res - 1 );
				const double window = texel * res;
				// the light view's x and y axes ( its first two rows ) at the light view's origin in map coordinates
				const idVec3d originAbs( viewDef->renderOrigin.x + viewPos.x, viewDef->renderOrigin.y + viewPos.y, viewDef->renderOrigin.z + viewPos.z );
				for( int k = 0; k < 2; k++ )
				{
					const double anchor = ( double )lightViewRenderMatrix[k][0] * originAbs.x + ( double )lightViewRenderMatrix[k][1] * originAbs.y + ( double )lightViewRenderMatrix[k][2] * originAbs.z;
					const double lo = floor( ( ( double )centre[k] - radius + anchor ) / texel ) * texel - anchor;
					if( lightBounds[1][k] - lightBounds[0][k] <= window )
					{
						cropBounds[0][k] = lightBounds[0][k];
						cropBounds[1][k] = lightBounds[1][k];
					}
					else
					{
						cropBounds[0][k] = ( float )lo;
						cropBounds[1][k] = ( float )( lo + window );
					}
				}
			}
		}
		// ---- END TRACK J ----

		//float cropMatrix[16];
		//MatrixCrop(cropMatrix, cropBounds[0], cropBounds[1]);

		//idRenderMatrix cropRenderMatrix;
		//idRenderMatrix::Transpose( *( idRenderMatrix* )cropMatrix, cropRenderMatrix );

		//idRenderMatrix tmp = lightProjectionRenderMatrix;
		//idRenderMatrix::Multiply( cropRenderMatrix, tmp, lightProjectionRenderMatrix );

		MatrixOrthogonalProjectionRH( lightProjectionMatrix, cropBounds[0][0], cropBounds[1][0], cropBounds[0][1], cropBounds[1][1], -cropBounds[1][2], -cropBounds[0][2] );
		idRenderMatrix::Transpose( *( idRenderMatrix* )lightProjectionMatrix, lightProjectionRenderMatrix );

		vLight->shadowV[side] = lightViewRenderMatrix;
		vLight->shadowP[side] = lightProjectionRenderMatrix;

#if defined( USE_NVRHI )
		ALIGNTYPE16 const idRenderMatrix matClipToUvzw(
			1.0f,  0.0f, 0.0f,  0.0f,
			0.0f, -1.0f, 0.0f,  0.0f,
			0.0f,  0.0f, 2.0f, -1.0f,
			0.0f,  0.0f, 0.0f,  1.0f
		);

		idRenderMatrix::Multiply( matClipToUvzw, lightProjectionRenderMatrix, vLight->shadowP[side] );
#endif
	}
	else if( vLight->pointLight && side >= 0 )
	{
		assert( side >= 0 && side < 6 );

		float	viewMatrix[16] = {0};

		idVec3	vec;
		idVec3	origin = vLight->globalLightOrigin;

		// side of a point light
		switch( side )
		{
			case 0:
				viewMatrix[0] = 1;
				viewMatrix[9] = 1;
				viewMatrix[6] = -1;
				break;
			case 1:
				viewMatrix[0] = -1;
				viewMatrix[9] = -1;
				viewMatrix[6] = -1;
				break;
			case 2:
				viewMatrix[4] = 1;
				viewMatrix[1] = -1;
				viewMatrix[10] = 1;
				break;
			case 3:
				viewMatrix[4] = -1;
				viewMatrix[1] = -1;
				viewMatrix[10] = -1;
				break;
			case 4:
				viewMatrix[8] = 1;
				viewMatrix[1] = -1;
				viewMatrix[6] = -1;
				break;
			case 5:
				viewMatrix[8] = -1;
				viewMatrix[1] = 1;
				viewMatrix[6] = -1;
				break;
		}

		viewMatrix[12] = -origin[0] * viewMatrix[0] + -origin[1] * viewMatrix[4] + -origin[2] * viewMatrix[8];
		viewMatrix[13] = -origin[0] * viewMatrix[1] + -origin[1] * viewMatrix[5] + -origin[2] * viewMatrix[9];
		viewMatrix[14] = -origin[0] * viewMatrix[2] + -origin[1] * viewMatrix[6] + -origin[2] * viewMatrix[10];

		viewMatrix[3] = 0;
		viewMatrix[7] = 0;
		viewMatrix[11] = 0;
		viewMatrix[15] = 1;

		// from world space to light origin, looking down the X axis
		float	unflippedLightViewMatrix[16];

		// from world space to OpenGL view space, looking down the negative Z axis
		float	lightViewMatrix[16];

		static float	s_flipMatrix[16] =
		{
			// convert from our coordinate system (looking down X)
			// to OpenGL's coordinate system (looking down -Z)
			0, 0, -1, 0,
			-1, 0, 0, 0,
			0, 1, 0, 0,
			0, 0, 0, 1
		};

		memcpy( unflippedLightViewMatrix, viewMatrix, sizeof( unflippedLightViewMatrix ) );
		R_MatrixMultiply( viewMatrix, s_flipMatrix, lightViewMatrix );

		idRenderMatrix::Transpose( *( idRenderMatrix* )lightViewMatrix, lightViewRenderMatrix );

		// set up 90 degree projection matrix
		const float zNear = 4;
		// TRACK S ( S2a ): with a snapshot the faces are the ones the frontend culled the casters against
		const float	fov = viewDef->shadowSkipSet.valid ? viewDef->shadowSkipSet.shadowMapFrustumFOV : r_shadowMapFrustumFOV.GetFloat();

		float ymax = zNear * tan( fov * idMath::PI / 360.0f );
		float ymin = -ymax;

		float xmax = zNear * tan( fov * idMath::PI / 360.0f );
		float xmin = -xmax;

		const float width = xmax - xmin;
		const float height = ymax - ymin;

		// from OpenGL view space to OpenGL NDC ( -1 : 1 in XYZ )
		float lightProjectionMatrix[16];

		lightProjectionMatrix[0 * 4 + 0] = -2.0f * zNear / width;
		lightProjectionMatrix[1 * 4 + 0] = 0.0f;
		lightProjectionMatrix[2 * 4 + 0] = ( xmax + xmin ) / width;	// normally 0
		lightProjectionMatrix[3 * 4 + 0] = 0.0f;

		lightProjectionMatrix[0 * 4 + 1] = 0.0f;
		lightProjectionMatrix[1 * 4 + 1] = 2.0f * zNear / height;
		lightProjectionMatrix[2 * 4 + 1] = ( ymax + ymin ) / height;	// normally 0
		lightProjectionMatrix[3 * 4 + 1] = 0.0f;

		// this is the far-plane-at-infinity formulation, and
		// crunches the Z range slightly so w=0 vertexes do not
		// rasterize right at the wraparound point
		lightProjectionMatrix[0 * 4 + 2] = 0.0f;
		lightProjectionMatrix[1 * 4 + 2] = 0.0f;
		lightProjectionMatrix[2 * 4 + 2] = -0.999f; // adjust value to prevent imprecision issues

		// the D3D clip space Z is in range [0,1] instead of [-1,1]
		// FIXME -1.0f * zNear kills shadow depth
		lightProjectionMatrix[3 * 4 + 2] = -2.0f * zNear;

		lightProjectionMatrix[0 * 4 + 3] = 0.0f;
		lightProjectionMatrix[1 * 4 + 3] = 0.0f;
		lightProjectionMatrix[2 * 4 + 3] = -1.0f;
		lightProjectionMatrix[3 * 4 + 3] = 0.0f;

		idRenderMatrix::Transpose( *( idRenderMatrix* )lightProjectionMatrix, lightProjectionRenderMatrix );

		vLight->shadowV[side] = lightViewRenderMatrix;
		vLight->shadowP[side] = lightProjectionRenderMatrix;

#if defined( USE_NVRHI )
		ALIGNTYPE16 const idRenderMatrix matClipToUvzw(
			1.0f,  0.0f, 0.0f,  0.0f,
			0.0f, -1.0f, 0.0f,  0.0f,
			0.0f,  0.0f, 2.0f, -1.0f,
			0.0f,  0.0f, 0.0f,  1.0f
		);

		idRenderMatrix::Multiply( matClipToUvzw, lightProjectionRenderMatrix, vLight->shadowP[side] );
#endif
	}
	else
	{
		// spot light
		lightViewRenderMatrix.Identity();
		//puncho start - an emitter spot culls with a frustum whose apex is behind the bulb; it shadows from
		// the bulb. The shape test matches the frontend, which fills the matrix for a spot only
		lightProjectionRenderMatrix = ( vLight->emitter != NULL && vLight->emitter->shape == EM_SPOT ) ? vLight->emitter->shadowProject : vLight->baseLightProject;
		//puncho end

		vLight->shadowV[0] = lightViewRenderMatrix;
		vLight->shadowP[0] = lightProjectionRenderMatrix;

#if defined( USE_NVRHI )
		// Calculate alternate matrix that maps to [0, 1] UV space instead of [-1, 1] clip space
		ALIGNTYPE16 const idRenderMatrix matClipToUvzw(
			0.5f,  0.0f, 0.0f, 0.5f,
			0.0f, -0.5f, 0.0f, 0.5f,
			0.0f,  0.0f, 1.0f, 0.0f,
			0.0f,  0.0f, 0.0f, 1.0f
		);

		idRenderMatrix shadowToClip;
		idRenderMatrix::Multiply( renderMatrix_windowSpaceToClipSpace, lightProjectionRenderMatrix, shadowToClip );
		idRenderMatrix::Multiply( matClipToUvzw, shadowToClip, vLight->shadowP[0] );
#endif
	}
}

/*
=====================
idRenderBackend::ShadowMapPassPerforated
=====================
*/
void idRenderBackend::ShadowMapPassPerforated( const drawSurf_t** drawSurfs, int numDrawSurfs, viewLight_t* vLight, int side, const idRenderMatrix& lightProjectionRenderMatrix, const idRenderMatrix& lightViewRenderMatrix )
{
	if( r_skipShadows.GetBool() )
	{
		return;
	}

	if( drawSurfs == NULL || numDrawSurfs <= 0 )
	{
		return;
	}

	if( viewDef->renderView.rdflags & RDF_NOSHADOWS )
	{
		return;
	}

	renderLog.OpenBlock( "Render_ShadowMapsPerforated", colorBrown );

	const float polygonFactor = r_shadowMapPolygonFactor.GetFloat();
	float polygonOffset = r_dxShadowMapPolygonOffset.GetFloat();
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		polygonOffset = r_vkShadowMapPolygonOffset.GetFloat();
	}

	uint64 baseGLState = GLS_POLYGON_OFFSET;
	float basePolygonFactor = polygonFactor;
	float basePolygonOffset = polygonOffset;
	switch( r_shadowMapOccluderFacing.GetInteger() )
	{
		case 0:
			baseGLState |= GLS_CULL_FRONTSIDED;
			break;

		case 1:
			baseGLState |= GLS_CULL_BACKSIDED;
			basePolygonFactor = -polygonFactor;
			basePolygonOffset = -polygonOffset;
			break;

		default:
			baseGLState |= GLS_CULL_TWOSIDED;
			break;
	}

	GL_State( baseGLState );
	GL_PolygonOffset( basePolygonFactor, basePolygonOffset );

	// process the chain of shadows with the current rendering state
	currentSpace = NULL;

	for( int surfNum = 0; surfNum < numDrawSurfs; surfNum++ )
	{
		const drawSurf_t* drawSurf = drawSurfs[ surfNum ];

		if( drawSurf->space != currentSpace )
		{
			// model -> world
			idRenderMatrix modelRenderMatrix;
			idRenderMatrix::Transpose( *( idRenderMatrix* )drawSurf->space->modelMatrixRel, modelRenderMatrix );

			// world -> light = light camera view of model in Doom
			idRenderMatrix modelToLightRenderMatrix;
			idRenderMatrix::Multiply( lightViewRenderMatrix, modelRenderMatrix, modelToLightRenderMatrix );

			idRenderMatrix clipMVP;
			idRenderMatrix::Multiply( lightProjectionRenderMatrix, modelToLightRenderMatrix, clipMVP );

			if( vLight->parallel )
			{
				// cascaded sun light shadowmap
				RB_SetMVP( clipMVP );
			}
			else if( side < 0 )
			{
				// spot light
				idRenderMatrix MVP;
				idRenderMatrix::Multiply( renderMatrix_windowSpaceToClipSpace, clipMVP, MVP );

				RB_SetMVP( MVP );
			}
			else
			{
				// point light
				RB_SetMVP( clipMVP );
			}

			// set the local light position to allow the vertex program to project the shadow volume end cap to infinity
			/*
			idVec4 localLight( 0.0f );
			R_GlobalPointToLocal( drawSurf->space->modelMatrix, vLight->globalLightOrigin, localLight.ToVec3() );
			SetVertexParm( RENDERPARM_LOCALLIGHTORIGIN, localLight.ToFloatPtr() );
			*/

			currentSpace = drawSurf->space;
		}

		bool didDraw = false;
		const bool woundedSurf = R_SurfaceIsWounded( drawSurf );

		const idMaterial* shader = drawSurf->material;

		// get the expressions for conditionals / color / texcoords
		const float* regs = drawSurf->shaderRegisters;
		idVec4 color( 0, 0, 0, 1 );

		const uint64 surfGLState = baseGLState;
		float surfPolygonFactor = basePolygonFactor;
		float surfPolygonOffset = basePolygonOffset;
		const bool hasSurfPolygonOffset = ( shader && shader->TestMaterialFlag( MF_POLYGONOFFSET ) );

		// set polygon offset if necessary
		if( hasSurfPolygonOffset )
		{
			surfPolygonFactor = r_offsetFactor.GetFloat();
			surfPolygonOffset = r_offsetUnits.GetFloat() * shader->GetPolygonOffset();
			GL_PolygonOffset( surfPolygonFactor, surfPolygonOffset );
		}

		if( shader && shader->Coverage() == MC_PERFORATED )
		{
			// perforated surfaces may have multiple alpha tested stages
			for( int stage = 0; stage < shader->GetNumStages(); stage++ )
			{
				const shaderStage_t* pStage = shader->GetStage( stage );

				if( !pStage->hasAlphaTest )
				{
					continue;
				}

				// check the stage enable condition
				if( regs[ pStage->conditionRegister ] == 0 )
				{
					continue;
				}

				// if we at least tried to draw an alpha tested stage,
				// we won't draw the opaque surface
				didDraw = true;

				// set the alpha modulate
				color[3] = regs[ pStage->color.registers[3] ];

				// skip the entire stage if alpha would be black
				if( color[3] <= 0.0f )
				{
					continue;
				}

				uint64 stageGLState = surfGLState;

				// set privatePolygonOffset if necessary
				if( pStage->privatePolygonOffset )
				{
					GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * pStage->privatePolygonOffset );
					stageGLState |= GLS_POLYGON_OFFSET;
				}

				GL_Color( color );

				GL_State( stageGLState );
				idVec4 alphaTestValue( regs[ pStage->alphaTestRegister ] );
				SetFragmentParm( RENDERPARM_ALPHA_TEST, alphaTestValue.ToFloatPtr() );

				const bool useWind = !woundedSurf && !drawSurf->jointCache && r_windSway.GetBool() && shader->HasWindSway();
				RB_SetWindSwayParms( drawSurf->space, useWind ? shader : NULL, ( useWind && drawSurf->space == &viewDef->worldSpace ) ? RB_ComputeWindWorldBaseZ( drawSurf ) : 0.0f );
				if( woundedSurf )
				{
					renderProgManager.BindShader_TextureVertexColorWound( drawSurf->jointCache != 0, false );
				}
				else if( drawSurf->jointCache )
				{
					renderProgManager.BindShader_TextureVertexColorSkinned();
				}
				else if( useWind )
				{
					renderProgManager.BindShader_TextureVertexColorWindSway();
				}
				else
				{
					renderProgManager.BindShader_TextureVertexColor();
				}

				RB_SetVertexColorParms( SVC_IGNORE );

				// bind the texture
				GL_SelectTexture( 0 );
				pStage->texture.image->Bind();

				// set texture matrix and texGens
				PrepareStageTexturing( pStage, drawSurf );

				// must render with less-equal for Z-Cull to work properly
				assert( ( GL_GetCurrentState() & GLS_DEPTHFUNC_BITS ) == GLS_DEPTHFUNC_LESS );

				// draw it
				DrawElementsWithCounters( drawSurf, true );

				// clean up
				FinishStageTexturing( pStage, drawSurf );

				// unset privatePolygonOffset if necessary
				if( pStage->privatePolygonOffset )
				{
					GL_PolygonOffset( surfPolygonFactor, surfPolygonOffset );
				}
			}
		}

		if( !didDraw )
		{
			GL_State( surfGLState );
			const bool useWind = !woundedSurf && !drawSurf->jointCache && r_windSway.GetBool() && shader != NULL && shader->HasWindSway();
			RB_SetWindSwayParms( drawSurf->space, useWind ? shader : NULL, ( useWind && drawSurf->space == &viewDef->worldSpace ) ? RB_ComputeWindWorldBaseZ( drawSurf ) : 0.0f );
			if( woundedSurf )
			{
				renderProgManager.BindShader_DepthWound( drawSurf->jointCache != 0 );
			}
			else if( drawSurf->jointCache )
			{
				renderProgManager.BindShader_DepthSkinned();
			}
			else if( useWind )
			{
				renderProgManager.BindShader_DepthWindSway();
			}
			else
			{
				renderProgManager.BindShader_Depth();
			}

			DrawElementsWithCounters( drawSurf, true );
		}

		if( hasSurfPolygonOffset )
		{
			GL_PolygonOffset( basePolygonFactor, basePolygonOffset );
		}
	}

	renderLog.CloseBlock();
}

/*
=====================
idRenderBackend::DrawShadowOpaqueArray

WP-RR9: shared opaque shadow-caster emitter for ShadowMapPassFast and ShadowMapPassFastArray.
Batches repeated non-skinned cross-entity opaque meshes into instanced depth draws (count >= 2)
while preserving RB_JoinTouching on single-entity chunks and supporting GPU wind sway.
=====================
*/
void idRenderBackend::DrawShadowOpaqueArray( const drawSurf_t* const* drawSurfs, int numDrawSurfs, viewLight_t* vLight, int side, const idRenderMatrix& lightProjectionRenderMatrix, const idRenderMatrix& lightViewRenderMatrix )
{
	if( numDrawSurfs <= 0 )
	{
		return;
	}

	auto computeShadowMVP = [&]( const viewEntity_t* space, idRenderMatrix& outMVP )
	{
		idRenderMatrix modelRenderMatrix;
		idRenderMatrix::Transpose( *( const idRenderMatrix* )space->modelMatrixRel, modelRenderMatrix );

		idRenderMatrix modelToLightRenderMatrix;
		idRenderMatrix::Multiply( lightViewRenderMatrix, modelRenderMatrix, modelToLightRenderMatrix );

		idRenderMatrix clipMVP;
		idRenderMatrix::Multiply( lightProjectionRenderMatrix, modelToLightRenderMatrix, clipMVP );

		if( vLight->parallel || side >= 0 )
		{
			outMVP = clipMVP;
		}
		else
		{
			idRenderMatrix::Multiply( renderMatrix_windowSpaceToClipSpace, clipMVP, outMVP );
		}
	};

	const bool useWindSway = r_windSway.GetBool();
	const bool logSurfs = r_logLevel.GetInteger() > 0;

	depthInstBatches.SetNum( 0 );
	depthInstanceStaging.SetNum( 0 );
	if( numDrawSurfs > depthInstMarked.Num() )
	{
		depthInstMarked.SetNum( idMath::CeilPowerOfTwo( Max( numDrawSurfs, 1024 ) ) );
	}
	memset( depthInstMarked.Ptr(), 0, ( size_t )numDrawSurfs );

	if( r_depthShadowInstancing.GetBool() && numDrawSurfs >= 8 && depthInstanceFrameOffset < MAX_DEPTH_INSTANCES )
	{
		if( numDrawSurfs > depthInstNext.Num() )
		{
			depthInstNext.SetNum( idMath::CeilPowerOfTwo( Max( numDrawSurfs, 1024 ) ) );
		}
		const int tableSize = idMath::CeilPowerOfTwo( Max( 256, numDrawSurfs * 2 ) );
		depthInstHashHeads.SetNum( tableSize );
		memset( depthInstHashHeads.Ptr(), -1, ( size_t )tableSize * sizeof( int ) );
		depthInstBucketRep.SetNum( 0 );
		depthInstBucketCount.SetNum( 0 );

		auto keysMatch = [&]( const drawSurf_t* a, const drawSurf_t* b ) -> bool
		{
			if( a->ambientCache != b->ambientCache || a->indexCache != b->indexCache || a->numIndexes != b->numIndexes )
			{
				return false;
			}
			const idMaterial* ma = a->material;
			const idMaterial* mb = b->material;
			if( useWindSway )
			{
				const bool wa = ma->HasWindSway();
				const bool wb = mb->HasWindSway();
				if( wa != wb )
				{
					return false;
				}
				if( wa && ( ma->GetWindSwayMode() != mb->GetWindSwayMode()
						|| memcmp( ma->GetWindSwayParms().ToFloatPtr(), mb->GetWindSwayParms().ToFloatPtr(), sizeof( idVec4 ) ) != 0 ) )
				{
					return false;
				}
			}
			return true;
		};

		const int tableMask = tableSize - 1;
		for( int i = 0; i < numDrawSurfs; i++ )
		{
			const drawSurf_t* s = drawSurfs[i];
			if( s == NULL || s->numIndexes <= 0 || s->material == NULL || s->space == NULL
					|| s->space == &viewDef->worldSpace
					|| s->jointCache != 0 || s->gxBufferHandle != 0
					|| s->space->weaponDepthHack || s->space->modelDepthHack != 0.0f
					|| s->extraGLState != 0
					|| s->ambientCache == 0 || s->indexCache == 0 )
			{
				continue;
			}
			const idMaterial* mat = s->material;
			if( mat->Coverage() != MC_OPAQUE || mat->TestMaterialFlag( MF_POLYGONOFFSET ) || R_SurfaceIsWounded( s ) )
			{
				continue;
			}

			const uint64 windKey = useWindSway ? mat->GetWindSwayKey() : 0ull;
			uint64 h = 14695981039346656037ull;
			h = ( h ^ ( uint64 )s->ambientCache ) * 1099511628211ull;
			h = ( h ^ ( uint64 )s->indexCache ) * 1099511628211ull;
			h = ( h ^ ( uint64 )( uint32 )s->numIndexes ) * 1099511628211ull;
			h = ( h ^ windKey ) * 1099511628211ull;
			h ^= ( h >> 33 );

			int slot = ( int )( h & ( uint64 )tableMask );
			int foundBucket = -1;
			while( depthInstHashHeads[slot] != -1 )
			{
				const int b = depthInstHashHeads[slot];
				if( keysMatch( drawSurfs[depthInstBucketRep[b]], s ) )
				{
					foundBucket = b;
					break;
				}
				slot = ( slot + 1 ) & tableMask;
			}
			if( foundBucket >= 0 )
			{
				depthInstNext[i] = depthInstBucketRep[foundBucket];
				depthInstBucketRep[foundBucket] = i;
				depthInstBucketCount[foundBucket]++;
			}
			else
			{
				const int b = depthInstBucketCount.Num();
				depthInstHashHeads[slot] = b;
				depthInstBucketRep.Append( i );
				depthInstBucketCount.Append( 1 );
				depthInstNext[i] = -1;
			}
		}

		for( int b = 0; b < depthInstBucketCount.Num(); b++ )
		{
			const uint32_t cnt = ( uint32_t )depthInstBucketCount[b];
			if( cnt < 8u )
			{
				continue;
			}
			if( depthInstanceFrameOffset + ( uint32_t )depthInstanceStaging.Num() + cnt > MAX_DEPTH_INSTANCES )
			{
				continue;
			}

			const int headIdx = depthInstBucketRep[b];
			const drawSurf_t* repSurf = drawSurfs[headIdx];
			depthInstBatch_t batch;
			batch.repSurf = repSurf;
			batch.baseInstance = depthInstanceFrameOffset + ( uint32_t )depthInstanceStaging.Num();
			batch.count = cnt;
			batch.hasWindSway = useWindSway && repSurf->material->HasWindSway();

			for( int idx = headIdx; idx != -1; idx = depthInstNext[idx] )
			{
				depthInstMarked[idx] = 1;
				const drawSurf_t* instSurf = drawSurfs[idx];
				idRenderMatrix shadowMVP;
				computeShadowMVP( instSurf->space, shadowMVP );
				depthInstance_t inst;
				inst.mvpX.Set( shadowMVP[0][0], shadowMVP[0][1], shadowMVP[0][2], shadowMVP[0][3] );
				inst.mvpY.Set( shadowMVP[1][0], shadowMVP[1][1], shadowMVP[1][2], shadowMVP[1][3] );
				inst.mvpZ.Set( shadowMVP[2][0], shadowMVP[2][1], shadowMVP[2][2], shadowMVP[2][3] );
				inst.mvpW.Set( shadowMVP[3][0], shadowMVP[3][1], shadowMVP[3][2], shadowMVP[3][3] );
				if( batch.hasWindSway )
				{
					RB_ComputeWindDirPhaseOS( viewDef, instSurf->space, inst.windDirPhaseOS );
				}
				else
				{
					inst.windDirPhaseOS.Zero();
				}
				depthInstanceStaging.Append( inst );
			}
			depthInstBatches.Append( batch );
		}

		if( depthInstanceStaging.Num() > 0 )
		{
			if( EnsureDepthInstanceBuffer() )
			{
				UploadDepthInstances( depthInstanceFrameOffset, depthInstanceStaging.Ptr(), ( uint32_t )depthInstanceStaging.Num() );
				depthInstanceFrameOffset += ( uint32_t )depthInstanceStaging.Num();
			}
			else
			{
				memset( depthInstMarked.Ptr(), 0, ( size_t )numDrawSurfs );
				depthInstBatches.SetNum( 0 );
			}
		}
	}

	currentSpace = NULL;
	int lastShaderMode = -1; // 0 = Depth, 1 = DepthSkinned, 2 = DepthWindSway
	for( int si = 0; si < numDrawSurfs; si++ )
	{
		if( depthInstMarked[si] != 0 )
		{
			continue;
		}
		const drawSurf_t* drawSurf = drawSurfs[si];
		const idMaterial* shader = drawSurf->material;

		if( drawSurf->space != currentSpace )
		{
			idRenderMatrix shadowMVP;
			computeShadowMVP( drawSurf->space, shadowMVP );
			RB_SetMVP( shadowMVP );
			currentSpace = drawSurf->space;
		}

		if( logSurfs )
		{
			renderLog.OpenBlock( shader->GetName(), colorMdGrey );
		}

		const bool skinned = ( drawSurf->jointCache != 0 );
		const bool surfWind = !skinned && useWindSway && shader->HasWindSway();
		const float surfWorldBaseZ = ( surfWind && drawSurf->space == &viewDef->worldSpace ) ? RB_ComputeWindWorldBaseZ( drawSurf ) : 0.0f;
		RB_SetWindSwayParms( drawSurf->space, surfWind ? shader : NULL, surfWorldBaseZ );

		const int wantMode = skinned ? 1 : ( surfWind ? 2 : 0 );
		if( wantMode != lastShaderMode )
		{
			if( wantMode == 1 )
			{
				renderProgManager.BindShader_DepthSkinned();
			}
			else if( wantMode == 2 )
			{
				renderProgManager.BindShader_DepthWindSway();
			}
			else
			{
				renderProgManager.BindShader_Depth();
			}
			lastShaderMode = wantMode;
		}

		assert( ( GL_GetCurrentState() & GLS_DEPTHFUNC_BITS ) == GLS_DEPTHFUNC_LESS );

		const uint64 surfWindKey = surfWind ? shader->GetWindSwayKey() : 0ull;
		const drawSurf_t* runFirst = drawSurf;
		vertCacheHandle_t runIndexCache = drawSurf->indexCache;
		int runNumIndexes = drawSurf->numIndexes;
		while( si + 1 < numDrawSurfs )
		{
			if( depthInstMarked[si + 1] != 0 )
			{
				break;
			}
			const drawSurf_t* next = drawSurfs[si + 1];
			if( ( useWindSway && next->material->GetWindSwayKey() != surfWindKey )
					|| ( surfWind && drawSurf->space == &viewDef->worldSpace && RB_ComputeWindWorldBaseZ( next ) != surfWorldBaseZ )
					|| R_SurfaceIsWounded( next )
					|| !RB_JoinTouching( runFirst, runIndexCache, runNumIndexes, next ) )
			{
				break;
			}
			si++;
		}

		if( runNumIndexes != runFirst->numIndexes )
		{
			drawSurf_t joined = *runFirst;
			joined.indexCache = runIndexCache;
			joined.numIndexes = runNumIndexes;
			DrawElementsWithCounters( &joined, true );
		}
		else
		{
			DrawElementsWithCounters( runFirst, true );
		}

		if( logSurfs )
		{
			renderLog.CloseBlock();
		}
	}

	// Emit cross-entity instanced shadow batches
	for( int b = 0; b < depthInstBatches.Num(); b++ )
	{
		const depthInstBatch_t& batch = depthInstBatches[b];
		if( logSurfs )
		{
			renderLog.OpenBlock( batch.repSurf->material->GetName(), colorMdGrey );
		}
		if( batch.hasWindSway )
		{
			RB_SetWindSwayParms( batch.repSurf->space, batch.repSurf->material );
			renderProgManager.BindShader_DepthInstancedWindSway();
		}
		else
		{
			renderProgManager.BindShader_DepthInstanced();
		}
		DrawElementsWithCountersInstanced( batch.repSurf, batch.baseInstance, batch.count, true );
		if( logSurfs )
		{
			renderLog.CloseBlock();
		}
	}
	if( depthInstBatches.Num() > 0 )
	{
		currentSpace = NULL;
	}
}

/*
=====================
idRenderBackend::ShadowMapPassFast
=====================
*/
void idRenderBackend::ShadowMapPassFast( const drawSurf_t* drawSurfs, viewLight_t* vLight, int side, bool atlas, const byte* casterBits, int casterMask, int casterWant, const shadowCacheOp_t* cacheOp, Framebuffer* cacheTarget, const shadowCacheToroidalRect_t* cachePiece )
{
	if( r_skipShadows.GetBool() )
	{
		return;
	}

	if( drawSurfs == NULL )
	{
		return;
	}

	if( viewDef->renderView.rdflags & RDF_NOSHADOWS )
	{
		return;
	}

	renderLog.OpenBlock( "Render_ShadowMaps", colorBrown );

	const float polygonFactor = r_shadowMapPolygonFactor.GetFloat();
	float polygonOffset = r_dxShadowMapPolygonOffset.GetFloat();
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		polygonOffset = r_vkShadowMapPolygonOffset.GetFloat();
	}

	uint64 cullBits = GLS_CULL_TWOSIDED;
	switch( r_shadowMapOccluderFacing.GetInteger() )
	{
		case 0:
			cullBits = GLS_CULL_FRONTSIDED;
			GL_PolygonOffset( polygonFactor, polygonOffset );
			break;

		case 1:
			cullBits = GLS_CULL_BACKSIDED;
			GL_PolygonOffset( -polygonFactor, -polygonOffset );
			break;

		default:
			GL_PolygonOffset( polygonFactor, polygonOffset );
			break;
	}
	GL_State( GLS_POLYGON_OFFSET | cullBits );

	idRenderMatrix lightProjectionRenderMatrix;
	idRenderMatrix lightViewRenderMatrix;
	SetupShadowMapMatrices( vLight, side, lightProjectionRenderMatrix, lightViewRenderMatrix );

	int slice = Max( 0, side );

	if( cacheOp != NULL )
	{
		// TRACK S ( S2c ): the static casters of a cached unit, into the unit's region of its cache image
		if( cacheTarget == NULL )
		{
			renderLog.CloseBlock();
			return;
		}
		cacheTarget->Bind();

		if( cachePiece != NULL )
		{
			assert( cacheOp->x == 0 && cacheOp->y == 0 );		// a cascade map sits at ( 0, 0 ) of its own image
			// TRACK S ( S4 ): one piece of a strip of a cascade in toroidal storage: the window's own projection through a
			// viewport of the map's size whose corner the wrap moved ( it may reach past the map ), and the piece as the
			// scissor ( which may not )
			GL_Viewport( cachePiece->viewportX, cachePiece->viewportY, cacheOp->size, cacheOp->size );
			GL_Scissor( cachePiece->physical.x0, cachePiece->physical.y0, cachePiece->physical.x1 - cachePiece->physical.x0, cachePiece->physical.y1 - cachePiece->physical.y0 );
		}
		else
		{
			GL_ViewportAndScissor( cacheOp->x, cacheOp->y, cacheOp->size, cacheOp->size );
		}
	}
	else if( atlas )
	{
		assert( !vLight->IsSideDirectCache( slice ) );
		globalFramebuffers.shadowAtlasFBO->Bind();

		GL_ViewportAndScissor( vLight->imageAtlasOffset[slice].x, vLight->imageAtlasOffset[slice].y, vLight->imageSize.x, vLight->imageSize.y );
	}
	else
	{
		globalFramebuffers.shadowFBO[vLight->shadowLOD][slice]->Bind();

		GL_ViewportAndScissor( 0, 0, shadowMapResolutions[vLight->shadowLOD], shadowMapResolutions[vLight->shadowLOD] );

		const nvrhi::FramebufferAttachment& att = currentFrameBuffer->GetApiObject()->getDesc().depthAttachment;
		if( att.texture )
		{
			commandList->clearDepthStencilTexture( att.texture, nvrhi::TextureSubresourceSet().setArraySlices( slice, 1 ), true, 1.f, false, 0x80 );
			ResetGraphicsStateCache();
		}
	}

	pc.c_shadowViews++;

	// Collect opaque & perforated casters into scratch arrays for shared instanced + RB_JoinTouching pass
	int numPerforatedSurfaces = 0;
	depthInstCandidates.SetNum( 0 );

	int casterIndex = -1;
	for( const drawSurf_t* drawSurf = drawSurfs; drawSurf != NULL; drawSurf = drawSurf->nextOnLight )
	{
		casterIndex++;

		// TRACK S ( S2a ): the frontend's bits for this caster ( the per-side cull, later static or active )
		if( casterBits != NULL )
		{
			assert( casterIndex < vLight->numShadowCasterBits );
			const int bits = ( casterIndex < vLight->numShadowCasterBits ) ? casterBits[casterIndex] : SCB_SIDE_MASK;
			if( ( bits & casterMask ) != casterWant )
			{
				continue;
			}
		}

		if( drawSurf->numIndexes == 0 )
		{
			continue;	// a job may have created an empty shadow geometry
		}

		const idMaterial* shader = drawSurf->material;
		if( shader == NULL || shader->Coverage() == MC_TRANSLUCENT )
		{
			continue;
		}

		if( shader->Coverage() == MC_PERFORATED || R_SurfaceIsWounded( drawSurf ) )
		{
			if( numPerforatedSurfaces >= perforatedScratch.Num() )
			{
				perforatedScratch.SetNum( Max( perforatedScratch.Num() * 2, 1024 ) );
			}
			perforatedScratch[ numPerforatedSurfaces++ ] = drawSurf;
			continue;
		}

		depthInstCandidates.Append( drawSurf );
	}

	if( depthInstCandidates.Num() > 0 )
	{
		DrawShadowOpaqueArray( depthInstCandidates.Ptr(), depthInstCandidates.Num(), vLight, side, lightProjectionRenderMatrix, lightViewRenderMatrix );
	}

	// draw all perforated surfaces with the general code path
	if( numPerforatedSurfaces > 0 )
	{
		ShadowMapPassPerforated( perforatedScratch.Ptr(), numPerforatedSurfaces, vLight, side, lightProjectionRenderMatrix, lightViewRenderMatrix );
	}

	renderLog.CloseBlock();
}

/*
=====================
idRenderBackend::ShadowMapPassFastArray

WP-RR6 (R-15b) + WP-RR9: flat-array counterpart to ShadowMapPassFast for pre-bucketed shadow casters
(avoids re-walking vLight->globalShadows per toroidal rect piece while preserving RB_JoinTouching and instancing).
=====================
*/
void idRenderBackend::ShadowMapPassFastArray( const drawSurf_t* const* drawSurfs, int numDrawSurfs, viewLight_t* vLight, int side, bool atlas, const shadowCacheOp_t* cacheOp, Framebuffer* cacheTarget, const shadowCacheToroidalRect_t* cachePiece )
{
	if( r_skipShadows.GetBool() || drawSurfs == NULL || numDrawSurfs <= 0 )
	{
		return;
	}

	if( viewDef->renderView.rdflags & RDF_NOSHADOWS )
	{
		return;
	}

	renderLog.OpenBlock( "Render_ShadowMaps", colorBrown );

	const float polygonFactor = r_shadowMapPolygonFactor.GetFloat();
	float polygonOffset = r_dxShadowMapPolygonOffset.GetFloat();
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		polygonOffset = r_vkShadowMapPolygonOffset.GetFloat();
	}

	uint64 cullBits = GLS_CULL_TWOSIDED;
	switch( r_shadowMapOccluderFacing.GetInteger() )
	{
		case 0:
			cullBits = GLS_CULL_FRONTSIDED;
			GL_PolygonOffset( polygonFactor, polygonOffset );
			break;

		case 1:
			cullBits = GLS_CULL_BACKSIDED;
			GL_PolygonOffset( -polygonFactor, -polygonOffset );
			break;

		default:
			GL_PolygonOffset( polygonFactor, polygonOffset );
			break;
	}
	GL_State( GLS_POLYGON_OFFSET | cullBits );

	idRenderMatrix lightProjectionRenderMatrix;
	idRenderMatrix lightViewRenderMatrix;
	SetupShadowMapMatrices( vLight, side, lightProjectionRenderMatrix, lightViewRenderMatrix );

	int slice = Max( 0, side );

	if( cacheOp != NULL )
	{
		if( cacheTarget == NULL )
		{
			renderLog.CloseBlock();
			return;
		}
		cacheTarget->Bind();

		if( cachePiece != NULL )
		{
			assert( cacheOp->x == 0 && cacheOp->y == 0 );
			GL_Viewport( cachePiece->viewportX, cachePiece->viewportY, cacheOp->size, cacheOp->size );
			GL_Scissor( cachePiece->physical.x0, cachePiece->physical.y0, cachePiece->physical.x1 - cachePiece->physical.x0, cachePiece->physical.y1 - cachePiece->physical.y0 );
		}
		else
		{
			GL_ViewportAndScissor( cacheOp->x, cacheOp->y, cacheOp->size, cacheOp->size );
		}
	}
	else if( atlas )
	{
		assert( !vLight->IsSideDirectCache( slice ) );
		globalFramebuffers.shadowAtlasFBO->Bind();

		GL_ViewportAndScissor( vLight->imageAtlasOffset[slice].x, vLight->imageAtlasOffset[slice].y, vLight->imageSize.x, vLight->imageSize.y );
	}
	else
	{
		globalFramebuffers.shadowFBO[vLight->shadowLOD][slice]->Bind();

		GL_ViewportAndScissor( 0, 0, shadowMapResolutions[vLight->shadowLOD], shadowMapResolutions[vLight->shadowLOD] );

		const nvrhi::FramebufferAttachment& att = currentFrameBuffer->GetApiObject()->getDesc().depthAttachment;
		if( att.texture )
		{
			commandList->clearDepthStencilTexture( att.texture, nvrhi::TextureSubresourceSet().setArraySlices( slice, 1 ), true, 1.f, false, 0x80 );
			ResetGraphicsStateCache();
		}
	}

	pc.c_shadowViews++;

	int numPerforatedSurfaces = 0;
	depthInstCandidates.SetNum( 0 );

	for( int si = 0; si < numDrawSurfs; si++ )
	{
		const drawSurf_t* drawSurf = drawSurfs[si];

		if( drawSurf->numIndexes == 0 )
		{
			continue;
		}

		const idMaterial* shader = drawSurf->material;
		if( shader == NULL || shader->Coverage() == MC_TRANSLUCENT )
		{
			continue;
		}

		if( shader->Coverage() == MC_PERFORATED || R_SurfaceIsWounded( drawSurf ) )
		{
			if( numPerforatedSurfaces >= perforatedScratch.Num() )
			{
				perforatedScratch.SetNum( Max( perforatedScratch.Num() * 2, 1024 ) );
			}
			perforatedScratch[ numPerforatedSurfaces++ ] = drawSurf;
			continue;
		}

		depthInstCandidates.Append( drawSurf );
	}

	if( depthInstCandidates.Num() > 0 )
	{
		DrawShadowOpaqueArray( depthInstCandidates.Ptr(), depthInstCandidates.Num(), vLight, side, lightProjectionRenderMatrix, lightViewRenderMatrix );
	}

	if( numPerforatedSurfaces > 0 )
	{
		ShadowMapPassPerforated( perforatedScratch.Ptr(), numPerforatedSurfaces, vLight, side, lightProjectionRenderMatrix, lightViewRenderMatrix );
	}

	renderLog.CloseBlock();
}


class idSortrects : public idSort_Quick< int, idSortrects >
{
public:
	int SizeMetric( idVec2i v ) const
	{
		// skinny rects will sort earlier than square ones, because
		// they are more likely to grow the entire region
		return v.x * v.x + v.y * v.y;
	}
	int Compare( const int& a, const int& b ) const
	{
		return SizeMetric( ( *inputSizes )[b] ) - SizeMetric( ( *inputSizes )[a] );
	}
	const idList<idVec2i>* inputSizes;
};

static ID_INLINE int R_CountActiveBits6( const byte mask )
{
	int c = 0;
	for( int s = 0; s < 6; s++ )
	{
		c += ( mask >> s ) & 1;
	}
	return c;
}

void idRenderBackend::TransitionShadowCacheAtlasForSampling()
{
	if( shadowCacheDirectSampleView && shadowCacheAtlasViewTex != nullptr )
	{
		commandList->setTextureState( shadowCacheAtlasViewTex, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), nvrhi::ResourceStates::ShaderResource );
		commandList->commitBarriers();
		ResetGraphicsStateCache();
	}
}

void idRenderBackend::ShadowAtlasPass( const viewDef_t* _viewDef )
{
	shadowCacheDirectSampleView = false;
	shadowCacheAtlasViewTex = nullptr;

	// ---- TRACK S ( S2a ): the frontend's snapshot ( D36 ). With a valid one the pass takes from it what must
	// match the frontend's own data: the cascade count, the single-side setting, the caster bits. Whether shadows
	// and the atlas are on is read from the cvars here, as every other backend reader of them does ( the
	// interaction program select, the matrix upload, the non-atlas path ): a toggle between the frontend and the
	// backend of one frame must not make the backend disagree with itself
	const shadowSkipSet_t& skipSet = viewDef->shadowSkipSet;
	const bool snapshot = skipSet.valid;
	const int numCascades = ( snapshot ? skipSet.shadowMapSplits : r_shadowMapSplits.GetInteger() ) + 1;
	const int singleSide = snapshot ? skipSet.shadowMapSingleSide : r_shadowMapSingleSide.GetInteger();
	// ---- END TRACK S ----

	if( ( viewDef->renderView.rdflags & RDF_NOSHADOWS ) != 0 || r_skipShadows.GetBool() || !r_useShadowAtlas.GetBool() || viewDef->viewLights == NULL )
	{
		TransitionShadowCacheAtlasForSampling();
		return;
	}

	// ---- TRACK S ( S2c ): the static maps of this view's cached units, in their own main block, opened and
	// closed before the atlas block opens ( D70 ) ----
	if( snapshot && viewDef->numShadowOps > 0 )
	{
		//puncho - reconcile: account for the renderer upgrade pass.
		if( concurrencyStats )
		{
			MarkBackendPass( BP_SHADOW_CACHE );
		}
		ShadowCacheDrawStaticMaps();
		//puncho - reconcile: resume atlas work after static cache builds.
		if( concurrencyStats )
		{
			MarkBackendPass( BP_SHADOW );
		}
	}
	// ---- END TRACK S ----

	nvrhi::ITexture* cacheAtlasTex = ( r_shadowCacheDirectSample.GetBool() && r_shadowCache.GetInteger() >= 2
									   && globalImages->shadowCacheAtlasImage != NULL && globalImages->shadowCacheAtlasImage->IsLoaded() )
									 ? globalImages->shadowCacheAtlasImage->GetTextureHandle().Get()
									 : nullptr;
	const bool directSampleEnabled = ( cacheAtlasTex != nullptr );
	shadowCacheDirectSampleView = directSampleEnabled;
	shadowCacheAtlasViewTex = cacheAtlasTex;

	// ---- Wave 4e: Defer shadowAtlasFBO bind, clear, and MRB_SHADOW_ATLAS_PASS until after CPU tile collection ----
	// S2: 5-plane camera-space frustum for uncached (and Wave 5A cached) omni cube-face culling
	const bool s2CullEnabled = r_shadowFaceFrustumCull.GetBool();
	const bool s2CachedEnabled = s2CullEnabled && r_shadowCacheS2Cull.GetBool();
	idPlane s2Planes[5];
	float s2FaceTan = 1.0f;
	const float s2Pad = 4.0f;
	if( s2CullEnabled )
	{
		const float fov = snapshot ? skipSet.shadowMapFrustumFOV : r_shadowMapFrustumFOV.GetFloat();
		R_ShadowSetupS2Frustum( viewDef, fov, s2Planes, s2FaceTan );
	}

	//
	// sort lights into atlas
	//

	int						shadowIndex = 0;
	idList<idVec2i>			inputSizes;
	idList<viewLight_t*>	tileOwner;

	// Compute S2 face allocation masks once (independent of shadowLOD)
	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( vLight->lightShader->IsFogLight() || vLight->lightShader->IsBlendLight() )
		{
			continue;
		}
		if( !R_ViewLightIsLit( vLight ) || !R_ViewLightHasShadowMap( vLight ) )
		{
			continue;
		}

		vLight->shadowAllocatedSides = 0x3F;
		const bool s2UncachedEligible = s2CullEnabled && !vLight->parallel && vLight->pointLight && singleSide == -1
										&& vLight->shadowOp == 0 && !vLight->shadowFullGather;
		const bool s2CachedEligible = s2CachedEnabled && !vLight->parallel && vLight->pointLight && singleSide == -1
									  && vLight->shadowOp != 0;
		if( s2UncachedEligible )
		{
			const byte activeMask = ( snapshot && vLight->shadowCasterBits != NULL && vLight->localShadows == NULL )
									? vLight->shadowActiveSides
									: ( ( vLight->globalShadows != NULL || vLight->localShadows != NULL ) ? 0x3F : 0x00 );
			vLight->shadowAllocatedSides = R_ShadowComputeAllocatedSides( vLight, s2Planes, s2FaceTan, s2Pad, activeMask );
		}
		else if( s2CachedEligible )
		{
			// Cached omni faces hold static casters even when shadowActiveSides == 0: frustum-cull only.
			vLight->shadowAllocatedSides = R_ShadowComputeAllocatedSides( vLight, s2Planes, s2FaceTan, s2Pad, 0x3F );
		}
	}

	auto collectTiles = [&]()
	{
		inputSizes.SetNum( 0 );
		tileOwner.SetNum( 0 );
		for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
		{
			if( vLight->lightShader->IsFogLight() || vLight->lightShader->IsBlendLight() )
			{
				continue;
			}
			if( !R_ViewLightIsLit( vLight ) || !R_ViewLightHasShadowMap( vLight ) )
			{
				continue;
			}

			for( int s = 0; s < 6; s++ )
			{
				vLight->imageAtlasOffset[ s ].Set( -1, -1 );
			}

			int side, sideStop;
			if( vLight->parallel )
			{
				side = 0;
				sideStop = numCascades;
			}
			else if( vLight->pointLight )
			{
				if( singleSide != -1 )
				{
					side = singleSide;
					sideStop = side + 1;
				}
				else
				{
					side = 0;
					sideStop = 6;
				}
			}
			else
			{
				side = -1;
				sideStop = 0;
			}

			const bool s2Active = !vLight->parallel && vLight->pointLight && singleSide == -1;
			const int lodSize = shadowMapResolutions[ vLight->shadowLOD ];

			for( ; side < sideStop; side++ )
			{
				const int slice = Max( 0, side );
				if( s2Active && ( vLight->shadowAllocatedSides & ( 1u << slice ) ) == 0 )
				{
					continue;
				}

				if( directSampleEnabled && snapshot && vLight->shadowOp != 0 && !vLight->parallel )
				{
					const int bit = 1 << slice;
					if( ( vLight->shadowActiveSides & bit ) == 0 )
					{
						const shadowCacheOp_t& cacheOp = viewDef->shadowOps[ vLight->shadowOp - 1 + slice ];
						if( cacheOp.target < 0 && cacheOp.size == lodSize && cacheOp.serial != 0
								&& shadowCacheBuilt[ R_ShadowCacheSlot( cacheOp ) ] == cacheOp.serial )
						{
							vLight->SetSideDirectCache( slice, cacheOp.x, cacheOp.y );
							continue;
						}
					}
				}

				idVec2i size( lodSize, lodSize );
				inputSizes.Append( size );
				tileOwner.Append( vLight );
			}
		}
	};

	collectTiles();
	shadowIndex = inputSizes.Num();

	if( inputSizes.Num() == 0 && ( r_shadowCacheInstancedCopy.GetBool() || directSampleEnabled ) )
	{
		bool viewAnyDirectCache = false;
		for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
		{
			if( vLight->lightShader->IsFogLight() || vLight->lightShader->IsBlendLight() )
			{
				continue;
			}
			if( !R_ViewLightIsLit( vLight ) || !R_ViewLightHasShadowMap( vLight ) )
			{
				vLight->imageSize.x = vLight->imageSize.y = -1;
				continue;
			}
			if( !vLight->parallel && vLight->pointLight && singleSide == -1 && ( vLight->shadowAllocatedSides & 0x3F ) == 0 )
			{
				vLight->imageSize.x = -1;
				vLight->imageSize.y = -1;
				for( int s = 0; s < 6; s++ )
				{
					vLight->imageAtlasOffset[s].Set( -1, -1 );
				}
				continue;
			}

			int side, sideStop;
			if( vLight->parallel )
			{
				side = 0;
				sideStop = numCascades;
			}
			else if( vLight->pointLight )
			{
				if( singleSide != -1 )
				{
					side = singleSide;
					sideStop = side + 1;
				}
				else
				{
					side = 0;
					sideStop = 6;
				}
			}
			else
			{
				side = -1;
				sideStop = 0;
			}

			bool anyDirectCache = false;
			for( int s = side; s < sideStop; s++ )
			{
				const int slice = Max( 0, s );
				if( vLight->IsSideDirectCache( slice ) )
				{
					anyDirectCache = true;
					idRenderMatrix lightProjectionRenderMatrix;
					idRenderMatrix lightViewRenderMatrix;
					SetupShadowMapMatrices( vLight, s, lightProjectionRenderMatrix, lightViewRenderMatrix );
				}
			}
			if( anyDirectCache )
			{
				viewAnyDirectCache = true;
				const int lodSize = shadowMapResolutions[ vLight->shadowLOD ];
				vLight->imageSize.x = lodSize;
				vLight->imageSize.y = lodSize;
				if( R_ViewLightLightsOnlyFog( vLight ) )
				{
					pc.c_shadowAtlasFogOnlyLights++;
				}
			}
			else
			{
				vLight->imageSize.x = vLight->imageSize.y = -1;
			}
		}
		if( viewAnyDirectCache && globalFramebuffers.shadowAtlasFBO != NULL && globalFramebuffers.shadowAtlasFBO->GetApiObject() != NULL )
		{
			const nvrhi::FramebufferAttachment& attDepth = globalFramebuffers.shadowAtlasFBO->GetApiObject()->getDesc().depthAttachment;
			if( attDepth.texture != NULL && attDepth.texture != shadowAtlasClearedTex )
			{
				commandList->clearDepthStencilTexture( attDepth.texture, nvrhi::AllSubresources, true, 1.0f, false, 0x80 );
				ResetGraphicsStateCache();
				shadowAtlasClearedTex = attDepth.texture;
			}
		}
		TransitionShadowCacheAtlasForSampling();
		if( snapshot && viewDef->numShadowOps > 0 )
		{
			renderProgManager.Unbind();
			GL_State( GLS_DEFAULT );
			SetFragmentParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );
			ResetViewportAndScissorToDefaultCamera( _viewDef );
			GL_SelectTexture( 0 );
		}
		return;
	}

	idList<idVec2i>	outputPositions;
	idList<int>		outputSizes;
	idList<int>		sizeRemap;

	const int atlasSize = r_shadowMapAtlasSize.GetInteger();
	const int smallestRes = shadowMapResolutions[ MAX_SHADOWMAP_RESOLUTIONS - 1 ];
	const int atlasUsageBefore = pc.c_shadowAtlasUsage;
	const int64 atlasArea = ( int64 )atlasSize * ( int64 )atlasSize;

	// RB: we don't use RectAllocatorQuadTree here because we don't want to rebuild the quad tree every frame
	// WP-RR6 (R-15a): retry packing up to MAX_SHADOWMAP_RESOLUTIONS times if tileMap overflows by stepping down
	// entire shrinkable victim light(s)' shadowLOD (never a single face), clearing direct-cache flags & rebuilding inputSizes.
	for( int retryAttempt = 0; ; retryAttempt++ )
	{
		const int numTiles = inputSizes.Num();
		outputPositions.SetNum( numTiles );
		outputSizes.SetNum( numTiles );
		sizeRemap.SetNum( numTiles );
		for( int i = 0; i < numTiles; i++ )
		{
			sizeRemap[i] = i;
		}

		// Sort the rects from largest to smallest (it makes allocating them in the image better)
		idSortrects sortrectsBySize;
		sortrectsBySize.inputSizes = &inputSizes;
		if( snapshot )
		{
			// TRACK S ( S2a ): a stable order, size class first and then the order of the view's lights. Largest
			// first is what the quad tree needs; a stable order gives a light the same tile from frame to frame
			// while the view's lights and their order hold ( these tiles are handed out anew every frame; only
			// the cache atlas keeps places from frame to frame )
			int numSorted = 0;
			for( int size = shadowMapResolutions[0]; size >= smallestRes; size >>= 1 )
			{
				for( int i = 0; i < numTiles; i++ )
				{
					if( inputSizes[i].x == size )
					{
						sizeRemap[numSorted++] = i;
					}
				}
			}
			if( numSorted != numTiles )
			{
				// a size outside the table's powers of two: cannot happen with shadowMapResolutions as it is
				assert( false );
				for( int i = 0; i < numTiles; i++ )
				{
					sizeRemap[i] = i;
				}
				sizeRemap.SortWithTemplate( sortrectsBySize );
			}
		}
		else
		{
			sizeRemap.SortWithTemplate( sortrectsBySize );
		}

		pc.c_shadowAtlasUsage = atlasUsageBefore;
		tileMap.Clear();

		bool overflowed = false;
		for( int i = 0; i < numTiles; i++ )
		{
			shadowIndex = sizeRemap[i];

			idVec2i size = inputSizes[ shadowIndex ];
			int area = Max( size.x, size.y );

			Tile tile;
			bool result = tileMap.GetTile( area, tile );

			if( !result )
			{
				outputPositions[ shadowIndex ].Set( -1, -1 );
				outputSizes[ shadowIndex ] = area;
				overflowed = true;
			}
			else
			{
				int imageSize = tile.size * atlasSize;
				outputSizes[ shadowIndex ] = imageSize;

				// convert from [-1..-1] -> [0..1] and flip y
				idVec2 uvPos;
				uvPos.x = tile.position.x * 0.5f + 0.5f;
				uvPos.y = tile.position.y * 0.5f + 0.5f;

				idVec2i iPos;
				iPos.x = uvPos.x * atlasSize;
				iPos.y = uvPos.y * atlasSize;

				// RB: this is really odd but necessary
				iPos.x -= imageSize * 0.5f;
				iPos.y -= imageSize * 0.5f;

				outputPositions[ shadowIndex ].x = iPos.x;
				outputPositions[ shadowIndex ].y = iPos.y;

				pc.c_shadowAtlasUsage += ( imageSize * imageSize );
			}
		}

		if( !overflowed || retryAttempt >= MAX_SHADOWMAP_RESOLUTIONS )
		{
			break;
		}

		struct retryLightEntry_t
		{
			viewLight_t*	vLight;
			int				tileCount;
			int				allSides;
		};
		idList<retryLightEntry_t> retryLights;
		int64 estDemand = 0;
		for( int i = 0; i < numTiles; )
		{
			viewLight_t* owner = tileOwner[i];
			int count = 0;
			while( i < numTiles && tileOwner[i] == owner )
			{
				estDemand += ( int64 )inputSizes[i].x * ( int64 )inputSizes[i].y;
				count++;
				i++;
			}
			retryLightEntry_t entry;
			entry.vLight = owner;
			entry.tileCount = count;
			if( owner->parallel )
			{
				entry.allSides = numCascades;
			}
			else if( owner->pointLight )
			{
				entry.allSides = ( singleSide != -1 ) ? 1 : R_CountActiveBits6( owner->shadowAllocatedSides );
			}
			else
			{
				entry.allSides = 1;
			}
			retryLights.Append( entry );
		}

		bool anyShrunk = false;
		while( !anyShrunk || estDemand > atlasArea )
		{
			int victimIdx = -1;
			bool victimOversized = false;
			bool victimIsSun = false;
			int victimArea = 0;
			int victimRes = 0;

			for( int li = 0; li < retryLights.Num(); li++ )
			{
				viewLight_t* cand = retryLights[li].vLight;
				if( cand->shadowLOD < 0 )
				{
					continue;
				}
				const int res = shadowMapResolutions[ cand->shadowLOD ];
				if( res <= smallestRes )
				{
					continue;
				}
				const bool oversized = ( res > atlasSize );
				const bool isSun = ( cand->isPrimarySun && cand->parallel );
				const int scissorArea = Max( 0, cand->scissorRect.x2 - cand->scissorRect.x1 + 1 ) * Max( 0, cand->scissorRect.y2 - cand->scissorRect.y1 + 1 );
				bool better = false;
				if( victimIdx < 0 )
				{
					better = true;
				}
				else if( oversized != victimOversized )
				{
					better = oversized;
				}
				else if( isSun != victimIsSun )
				{
					better = !isSun;
				}
				else if( scissorArea != victimArea )
				{
					better = scissorArea < victimArea;
				}
				else
				{
					better = res >= victimRes;
				}
				if( better )
				{
					victimIdx = li;
					victimOversized = oversized;
					victimIsSun = isSun;
					victimArea = scissorArea;
					victimRes = res;
				}
			}

			if( victimIdx < 0 )
			{
				break;
			}

			retryLightEntry_t& entry = retryLights[victimIdx];
			viewLight_t* victim = entry.vLight;
			int level = victim->shadowLOD;
			while( level + 1 < MAX_SHADOWMAP_RESOLUTIONS && shadowMapResolutions[level] == victimRes )
			{
				level++;
			}
			const int newRes = shadowMapResolutions[level];
			if( newRes >= victimRes )
			{
				break;
			}

			const int64 oldCharge = ( int64 )entry.tileCount * ( int64 )victimRes * ( int64 )victimRes;
			victim->shadowLOD = level;
			if( victim->shadowSoftHalvings < MAX_SHADOWMAP_RESOLUTIONS - 1 )
			{
				victim->shadowSoftHalvings++;
			}
			for( int s = 0; s < 6; s++ )
			{
				victim->imageAtlasOffset[s].Set( -1, -1 );
			}
			entry.tileCount = entry.allSides;
			const int64 newCharge = ( int64 )entry.tileCount * ( int64 )newRes * ( int64 )newRes;
			estDemand += ( newCharge - oldCharge );
			anyShrunk = true;
		}

		if( !anyShrunk )
		{
			break;
		}

		collectTiles();
	}

	// ---- TRACK S / Wave 4e: Collect and group static-cache copies by source texture on CPU before opening the atlas render pass ----
	byte* tileCopied = NULL;
	idList<shadowCacheCopyConstants_t> sortedCopiesList;
	shadowCacheCopyConstants_t* sortedCopies = NULL;
	nvrhi::ITexture* copySrcTex[6] = {};
	int groupStart[6] = {};
	int groupCount[6] = {};
	int totalCopies = 0;
	if( snapshot && viewDef->numShadowOps > 0 && inputSizes.Num() > 0 )
	{
		tileCopied = ( byte* )_alloca( inputSizes.Num() );
		memset( tileCopied, 0, inputSizes.Num() );

		idList<shadowCacheCopyConstants_t> rawCopies;
		rawCopies.SetNum( inputSizes.Num() );
		idList<byte> rawSlots;
		rawSlots.SetNum( inputSizes.Num() );

		int tileIndex = 0;
		for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
		{
			if( vLight->lightShader->IsFogLight() || vLight->lightShader->IsBlendLight() )
			{
				continue;
			}
			if( !R_ViewLightIsLit( vLight ) || !R_ViewLightHasShadowMap( vLight ) )
			{
				continue;
			}

			int side, sideStop;
			if( vLight->parallel )
			{
				side = 0;
				sideStop = numCascades;
			}
			else if( vLight->pointLight )
			{
				if( singleSide != -1 )
				{
					side = singleSide;
					sideStop = side + 1;
				}
				else
				{
					side = 0;
					sideStop = 6;
				}
			}
			else
			{
				side = -1;
				sideStop = 0;
			}

			// Walk sides in the exact same order as Loop 1 so tileIndex tracks inputSizes while slice indexes shadowOps.
			for( ; side < sideStop; side++ )
			{
				const int slice = Max( 0, side );
				if( !vLight->parallel && vLight->pointLight && singleSide == -1 && ( vLight->shadowAllocatedSides & ( 1u << slice ) ) == 0 )
				{
					continue;
				}
				if( vLight->IsSideDirectCache( slice ) )
				{
					continue;
				}

				const int curTile = tileIndex++;
				if( vLight->shadowOp == 0 )
				{
					continue;		// drawn without the cache
				}
				if( outputPositions[curTile].x == -1 || outputPositions[curTile].y == -1 )
				{
					continue;		// didn't fit into the atlas: the light loop counts it
				}
				const shadowCacheOp_t& cacheOp = viewDef->shadowOps[vLight->shadowOp - 1 + slice];
				idImage* cacheImage = ( cacheOp.target < 0 ) ? globalImages->shadowCacheAtlasImage : globalImages->shadowCacheCascadeImage[cacheOp.target];
				nvrhi::ITexture* tex = cacheImage->GetTextureHandle().Get();
				if( tex == NULL )
				{
					// no cache image to copy from ( none yet, given back, or failed to create ): the static pass skipped the unit too
					continue;
				}
				if( cacheOp.serial == 0 || shadowCacheBuilt[R_ShadowCacheSlot( cacheOp )] != cacheOp.serial )
				{
					// S3a: the map the frontend expects is not in the cache ( the frame that built it was never
					// executed, or the cache images were lost; serial 0 is the empty stamp, which a build only
					// gets after the 2^32 wrap ). The frontend is told ( D74 )
					shadowCacheMissed[shadowCacheMisses & 127] = cacheOp.serial;
					shadowCacheMisses++;
					continue;
				}

				if( cacheOp.size != outputSizes[curTile] )
				{
					// a cached map is shown only at the tile's own size ( copied reduced it keeps the polygon
					// offset of its own texels and shows acne ). The frontend asks for nothing else; should it
					// ever, the unit is drawn from the chain
					continue;
				}

				assert( cacheOp.target >= -1 && cacheOp.target < SHADOWCACHE_MAX_CASCADES );
				const int slot = ( cacheOp.target < 0 ) ? 0 : ( 1 + cacheOp.target );

				shadowCacheCopyConstants_t constants;
				memset( &constants, 0, sizeof( constants ) );
				constants.tileOrigin[0] = outputPositions[curTile].x;
				constants.tileOrigin[1] = outputPositions[curTile].y;
				constants.sourceOrigin[0] = cacheOp.x;
				constants.sourceOrigin[1] = cacheOp.y;
				constants.res = cacheOp.size;
				constants.tileRes = outputSizes[curTile];
				// S4: a cascade's map is in toroidal storage and the draw unwraps it; every other unit's wrap is ( 0, 0 )
				constants.wrap[0] = cacheOp.wrap[0];
				constants.wrap[1] = cacheOp.wrap[1];

				rawCopies[totalCopies] = constants;
				rawSlots[totalCopies] = ( byte )slot;
				copySrcTex[slot] = tex;
				groupCount[slot]++;
				totalCopies++;
				tileCopied[curTile] = 1;
			}
		}
		assert( tileIndex == inputSizes.Num() );

		if( totalCopies > 0 )
		{
			sortedCopiesList.SetNum( totalCopies );
			sortedCopies = sortedCopiesList.Ptr();
			int cursor[6];
			int running = 0;
			for( int slot = 0; slot < 6; slot++ )
			{
				groupStart[slot] = running;
				cursor[slot] = running;
				running += groupCount[slot];
			}
			for( int i = 0; i < totalCopies; i++ )
			{
				const int slot = rawSlots[i];
				sortedCopies[cursor[slot]++] = rawCopies[i];
			}
		}
	}

	//OPTICK_EVENT( "Render_ShadowAtlas" );

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "Render_ShadowAtlas" );

	renderLog.OpenMainBlock( MRB_SHADOW_ATLAS_PASS );
	renderLog.OpenBlock( "Render_ShadowAtlas", colorYellow );

	// Upload instance table and pre-transition source cache images BEFORE binding shadowAtlasFBO or clearing depth
	if( totalCopies > 0 )
	{
		if( r_shadowCacheInstancedCopy.GetBool() )
		{
			ShadowCacheUploadCopyInstances( sortedCopies, totalCopies );
		}
		bool anyBarrier = false;
		for( int slot = 0; slot < 6; slot++ )
		{
			if( groupCount[slot] > 0 && copySrcTex[slot] != NULL )
			{
				commandList->setTextureState( copySrcTex[slot], nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), nvrhi::ResourceStates::ShaderResource );
				anyBarrier = true;
			}
		}
		if( anyBarrier )
		{
			commandList->commitBarriers();
		}
	}

	GL_SelectTexture( 0 );

	Framebuffer* previousFramebuffer = Framebuffer::GetActiveFramebuffer();

	globalFramebuffers.shadowAtlasFBO->Bind();

	GL_ViewportAndScissor( 0, 0, atlasSize, atlasSize );

	/*
	const nvrhi::FramebufferAttachment& attColor = currentFrameBuffer->GetApiObject()->getDesc().colorAttachments[0];
	if( attColor.texture )
	{
		commandList->clearTextureFloat( attColor.texture, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
	}
	*/

	const nvrhi::FramebufferAttachment& attDepth = currentFrameBuffer->GetApiObject()->getDesc().depthAttachment;
	if( attDepth.texture )
	{
		// WP-RR3 (F-18) + 1A-P2-4: avoid clearing the entire 8192^2 atlas unconditionally once initialized,
		// EXCEPT when r_shadowTileClamp == 0 (unclamped PCF filter taps can bleed across tile borders into
		// stale previous-frame depth unless the full atlas is cleared).
		bool needFullClear = ( attDepth.texture != shadowAtlasClearedTex ) || !r_shadowTileClamp.GetBool();
		if( !needFullClear )
		{
			int nonCopiedCount = 0;
			int64 nonCopiedArea = 0;
			const int numTiles = inputSizes.Num();
			for( int ti = 0; ti < numTiles; ti++ )
			{
				if( outputPositions[ti].x < 0 || outputPositions[ti].y < 0 )
				{
					continue;
				}
				if( tileCopied != NULL && tileCopied[ti] != 0 )
				{
					continue;
				}
				const int sz = outputSizes[ti];
				nonCopiedArea += ( int64 )sz * ( int64 )sz;
				nonCopiedCount++;
			}
			const int64 atlasArea = ( int64 )atlasSize * ( int64 )atlasSize;
			if( nonCopiedCount == 0 )
			{
				// Every placed tile will be overwritten with ComparisonFunc::Always by ShadowCacheCopy*
			}
			else if( nonCopiedArea * 2 < atlasArea )
			{
				bool allCleared = true;
				nvrhi::IFramebuffer* atlasFb = currentFrameBuffer->GetApiObject();
				for( int ti = 0; ti < numTiles; ti++ )
				{
					if( outputPositions[ti].x < 0 || outputPositions[ti].y < 0 )
					{
						continue;
					}
					if( tileCopied != NULL && tileCopied[ti] != 0 )
					{
						continue;
					}
					const int x0 = outputPositions[ti].x;
					const int y0 = outputPositions[ti].y;
					const int sz = outputSizes[ti];
					if( !ShadowCacheClearDraw( atlasFb, x0, x0 + sz, y0, y0 + sz ) )
					{
						allCleared = false;
						break;
					}
				}
				ResetGraphicsStateCache();
				if( !allCleared )
				{
					needFullClear = true;
				}
			}
			else
			{
				needFullClear = true;
			}
		}
		if( needFullClear )
		{
			commandList->clearDepthStencilTexture( attDepth.texture, nvrhi::AllSubresources, true, 1.0f, false, 0x80 );
			ResetGraphicsStateCache();
			shadowAtlasClearedTex = attDepth.texture;
		}
	}

	// ---- TRACK S ( S3b ): every copy of this view before any light is drawn, so that the copies follow one
	// another on one pipeline and the engine's state cache is reset once instead of once per unit ( reviews
	// SF P1, S3aF P2 ). ----
	if( snapshot && viewDef->numShadowOps > 0 )
	{
		//puncho - reconcile: account for the renderer upgrade pass.
		if( concurrencyStats )
		{
			MarkBackendPass( BP_SHADOW_CACHE );
		}

		renderLog.OpenBlock( "Render_ShadowCacheCopies", colorYellow );

		if( totalCopies > 0 )
		{
			nvrhi::IFramebuffer* atlasFb = globalFramebuffers.shadowAtlasFBO->GetApiObject();
			bool anyCopyFailed = false;
			auto copyOrClearSlotGroup = [&]( int slot )
			{
				for( int k = 0; k < groupCount[slot]; k++ )
				{
					const shadowCacheCopyConstants_t& c = sortedCopies[groupStart[slot] + k];
					if( !ShadowCacheCopyDraw( atlasFb, 0, copySrcTex[slot], c ) )
					{
						// 1A-P2-4: never leave stale prior-frame shadow depth in a tile whose copy failed
						if( !ShadowCacheClearDraw( atlasFb, ( int )c.tileOrigin[0], ( int )( c.tileOrigin[0] + c.tileRes ), ( int )c.tileOrigin[1], ( int )( c.tileOrigin[1] + c.tileRes ) ) )
						{
							anyCopyFailed = true;
						}
					}
				}
			};
			if( r_shadowCacheInstancedCopy.GetBool() )
			{
				for( int slot = 0; slot < 6; slot++ )
				{
					if( groupCount[slot] > 0 )
					{
						if( shadowCacheCopyInstanceBuffer && copySrcTex[slot] != NULL )
						{
							ShadowCacheCopyInstancedDraw( atlasFb, atlasSize, copySrcTex[slot], ( uint32 )groupStart[slot], ( uint32 )groupCount[slot] );
							if( !shadowCacheCopyInstPipeline )
							{
								copyOrClearSlotGroup( slot );
							}
						}
						else
						{
							copyOrClearSlotGroup( slot );
						}
					}
				}
			}
			else
			{
				for( int slot = 0; slot < 6; slot++ )
				{
					if( groupCount[slot] > 0 )
					{
						copyOrClearSlotGroup( slot );
					}
				}
			}
			if( anyCopyFailed )
			{
				// Fallback: invalidate cleared-atlas tracking and clear depth cleanly so no stale shadows persist
				shadowAtlasClearedTex = NULL;
				if( attDepth.texture )
				{
					commandList->clearDepthStencilTexture( attDepth.texture, nvrhi::AllSubresources, true, 1.0f, false, 0x80 );
				}
			}

			// the copies set the device's state behind the engine's back ( D34 )
			ResetGraphicsStateCache();
		}

		renderLog.CloseBlock();

		//puncho - reconcile: active casters and fallback maps belong to the atlas.
		if( concurrencyStats )
		{
			MarkBackendPass( BP_SHADOW );
		}
	}
	// ---- END TRACK S ----

	//
	// for each light, perform shadowing to a big atlas Framebuffer
	//
	shadowIndex = 0;
	int failedNum = 0;
	//puncho start
	const int profileLights = r_profileLights.GetInteger();
	PROFILE_STATIC_DESC( descEmitterCpu, "ShadowAtlas_Emitter", Optick::Category::Rendering );
	PROFILE_STATIC_DESC( descEmitterGpu, "ShadowAtlas_Emitter", Optick::Category::GPU_Shadows );
	PROFILE_STATIC_DESC( descLightCpu, "ShadowAtlas_Light", Optick::Category::Rendering );
	PROFILE_STATIC_DESC( descLightGpu, "ShadowAtlas_Light", Optick::Category::GPU_Shadows );
	//puncho end

	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( vLight->lightShader->IsFogLight() )
		{
			continue;
		}

		if( vLight->lightShader->IsBlendLight() )
		{
			continue;
		}

		if( !R_ViewLightIsLit( vLight ) )
		{
			continue;
		}

		if( !R_ViewLightHasShadowMap( vLight ) )
		{
			// light doesn't cast shadows
			vLight->imageSize.x = vLight->imageSize.y = -1;
			continue;
		}

		const idMaterial* lightShader = vLight->lightShader;
		//puncho start
		const bool isEmitter = R_LightUsesEmitterPath( vLight );
		const bool profileLight = ( profileLights == 2 ) || ( profileLights == 1 && isEmitter );
		idOptionalGpuProfileScope lightScope( profileLight ? ( isEmitter ? descEmitterCpu : descLightCpu ) : NULL,
											  profileLight ? ( isEmitter ? descEmitterGpu : descLightGpu ) : NULL );
		if( profileLight && isEmitter )
		{
			PROFILE_EVENT_TAG( "lightShader", lightShader->GetName() );
		}
		//puncho end
		renderLog.OpenBlock( lightShader->GetName(), colorMdGrey );

		int	side, sideStop;

		if( vLight->parallel )
		{
			side = 0;
			sideStop = numCascades;
		}
		else if( vLight->pointLight )
		{
			if( singleSide != -1 )
			{
				side = singleSide;
				sideStop = side + 1;
			}
			else
			{
				side = 0;
				sideStop = 6;
			}
		}
		else
		{
			side = -1;
			sideStop = 0;
		}

		//vLight->imageSize.x = shadowMapResolutions[ vLight->shadowLOD ];
		//vLight->imageSize.y = shadowMapResolutions[ vLight->shadowLOD ];

		if( !vLight->parallel && vLight->pointLight && singleSide == -1 && ( vLight->shadowAllocatedSides & 0x3F ) == 0 )
		{
			vLight->imageSize.x = -1;
			vLight->imageSize.y = -1;
			for( int s = 0; s < 6; s++ )
			{
				vLight->imageAtlasOffset[ s ].Set( -1, -1 );
			}
			renderLog.CloseBlock();
			continue;
		}

		const int lodSize = shadowMapResolutions[ vLight->shadowLOD ];
		vLight->imageSize.x = lodSize;
		vLight->imageSize.y = lodSize;

		bool imageFitsIntoAtlas = true;
		bool anySidePlaced = false;

		for( ; side < sideStop ; side++ )
		{
			int slice = Max( 0, side );
			if( !vLight->parallel && vLight->pointLight && singleSide == -1 && ( vLight->shadowAllocatedSides & ( 1u << slice ) ) == 0 )
			{
				vLight->imageAtlasOffset[ slice ].Set( -1, -1 );
				continue;
			}
			if( vLight->IsSideDirectCache( slice ) )
			{
				anySidePlaced = true;
				idRenderMatrix lightProjectionRenderMatrix;
				idRenderMatrix lightViewRenderMatrix;
				SetupShadowMapMatrices( vLight, side, lightProjectionRenderMatrix, lightViewRenderMatrix );
				continue;
			}

			assert( outputSizes[ shadowIndex ] == lodSize );
			vLight->imageAtlasOffset[ slice ].x = outputPositions[ shadowIndex ].x;
			vLight->imageAtlasOffset[ slice ].y = outputPositions[ shadowIndex ].y;

			const int tileIndex = shadowIndex;		// TRACK S ( S3b ): this side's tile, as the copy loop counted it
			shadowIndex++;

			if( vLight->imageAtlasOffset[ slice ].x == -1 || vLight->imageAtlasOffset[ slice ].y == -1 )
			{
				// didn't fit into atlas anymore
				imageFitsIntoAtlas = false;
				failedNum++;
				continue;
			}
			anySidePlaced = true;
			// ---- TRACK V ( V5, row 66 ): this side's texels, where the light lights only the fog ----
			if( R_ViewLightLightsOnlyFog( vLight ) )
			{
				pc.c_shadowAtlasFogOnlyTexels += vLight->imageSize.x * vLight->imageSize.y;
			}
			// ---- END TRACK V ----

			if( tileCopied != NULL && tileCopied[tileIndex] != 0 )
			{
				// TRACK S ( S2c, S3b ): a cached unit: its static map was copied into the tile before this
				// loop; its active casters are drawn on top. Shading reads shadowV and shadowP whether or not
				// a caster is drawn: ShadowMapPassFast sets them when it runs, so they are set here only when
				// it does not
				const int bit = 1 << slice;
				if( ( vLight->shadowActiveSides & bit ) != 0 )
				{
					ShadowMapPassFast( vLight->globalShadows, vLight, side, true, vLight->shadowCasterBits, bit | SCB_STATIC, bit );
				}
				else
				{
					idRenderMatrix lightProjectionRenderMatrix;
					idRenderMatrix lightViewRenderMatrix;
					SetupShadowMapMatrices( vLight, side, lightProjectionRenderMatrix, lightViewRenderMatrix );
				}
			}
			else if( snapshot && vLight->shadowCasterBits != NULL )
			{
				// TRACK S ( S2a ): only the casters whose bounds reach this side
				ShadowMapPassFast( vLight->globalShadows, vLight, side, true, vLight->shadowCasterBits, 1 << slice, 1 << slice );
			}
			else
			{
				ShadowMapPassFast( vLight->globalShadows, vLight, side, true );
			}
		}

		// WP-RR3 (R-14): preserve placed sides under partial atlas pressure; only mark the whole light unplaced if no side fit.
		if( !anySidePlaced )
		{
			vLight->imageSize.x = -1;
		}

		// ---- TRACK V ( V5, row 66 ): what the fog takes of the atlas. A light that lights only the fog and has all its places
		// ( its texels are counted per side above ); a light with surfaces that the atlas refused ( shadows its surfaces lost ) ----
		if( R_ViewLightLightsOnlyFog( vLight ) )
		{
			if( imageFitsIntoAtlas )
			{
				pc.c_shadowAtlasFogOnlyLights++;
			}
			else
			{
				pc.c_shadowAtlasFogOnlyRefused++;		// V6 ( row 181 ): a light that lights only the fog and lost a place
			}
		}
		else if( !imageFitsIntoAtlas )
		{
			pc.c_shadowAtlasSurfaceRefused++;
		}
		// ---- END TRACK V ----

		renderLog.CloseBlock();
	}

	assert( shadowIndex == inputSizes.Num() );

	pc.c_shadowAtlasFailed += failedNum;
	if( failedNum > shadowAtlasFailedHighWater )
	{
		shadowAtlasFailedHighWater = failedNum;
		common->Warning( "shadow atlas overflow: %d lights", failedNum );
	}

	// go back to main render target
	if( previousFramebuffer != NULL )
	{
		previousFramebuffer->Bind();
	}
	else
	{
		Framebuffer::Unbind();
	}
	renderProgManager.Unbind();

	GL_State( GLS_DEFAULT );

	SetFragmentParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );

	// go back from light view to default camera view
	ResetViewportAndScissorToDefaultCamera( _viewDef );

	// unbind texture units
	GL_SelectTexture( 0 );

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();

	TransitionShadowCacheAtlasForSampling();
}

/*
==================
idRenderBackend::ShadowMapsForLightNoAtlas

One light's shadow maps rendered into the shared per-LOD images - the non-atlas path, moved out of
DrawInteractionsPass so DrawTranslucentInteractions can render them again before that light's
translucent chain samples the same images.
==================
*/
void idRenderBackend::ShadowMapsForLightNoAtlas( const viewLight_t* vLight, Framebuffer* previousFramebuffer )
{
	int	side, sideStop;

	if( vLight->parallel )
	{
		side = 0;
		sideStop = r_shadowMapSplits.GetInteger() + 1;
	}
	else if( vLight->pointLight )
	{
		if( r_shadowMapSingleSide.GetInteger() != -1 )
		{
			side = r_shadowMapSingleSide.GetInteger();
			sideStop = side + 1;
		}
		else
		{
			side = 0;
			sideStop = 6;
		}
	}
	else
	{
		side = -1;
		sideStop = 0;
	}

	for( ; side < sideStop ; side++ )
	{
		// vLight is const but we make an exception here to store the shadow matrices per vLight
		// OPTIMIZE: these calculations could be moved to the renderer frontend into the multithreaded job
		ShadowMapPassFast( vLight->globalShadows, ( viewLight_t* ) vLight, side, false );
	}

	// go back to main render target
	if( previousFramebuffer != NULL )
	{
		previousFramebuffer->Bind();
	}
	else
	{
		Framebuffer::Unbind();
	}
	renderProgManager.Unbind();
}

