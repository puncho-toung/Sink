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

#include "framework/Common_local.h"
#include "RenderCommon.h"
#include "Framebuffer.h"
#include "RenderPass.h"
#include <sys/DeviceManager.h>
#include <nvrhi/utils.h>

#include "Passes/PprPass.h"
#include "Passes/SsrRtPass.h"
#include "RenderBackend_local.h"

bool idRenderBackend::MotionVectorsWanted() const
{
	if( !viewDef->viewEntitys )
	{
		// 3D views only
		return false;
	}

	// TRACK J ( WP-J32 ): in a scaled view TAA is what the frame decided ( R_SupersampleViewTaa ), not the cvar of now
	// WP-RR4 (F-15c): MotionBlur() is #if 0 (RR-D5); TAA is the sole MV consumer
	if( !R_SupersampleViewTaa( viewDef ) )
	{
		return false;
	}

	if( viewDef->isSubview || !viewDef->isMainView )
	{
		return false;
	}

	// ---- TRACK J ( WP-J32 ): under SSAA alone the motion vectors' image is the window's size and nothing reads it ----
	if( !R_SupersampleTaaFits( viewDef ) )
	{
		return false;
	}
	// ---- END TRACK J ----

	if( viewDef->renderView.rdflags & ( RDF_NOAMBIENT | RDF_IRRADIANCE | RDF_PORTALSKY ) )
	{
		return false;
	}

	return true;
}

static bool R_ClothHasObjectMotionVectors( const drawSurf_t* surf, const viewDef_t* viewDef )
{
	if( !r_objectMotionVectors.GetBool() || !backEnd.HasValidMotionHistory() || viewDef == NULL || !viewDef->isMainView )
	{
		return false;
	}
	if( surf == NULL || surf->gxBufferHandle == 0 || surf->space == NULL || !surf->space->hasPrevModelMatrix )
	{
		return false;
	}
	gxBufferBinding_t gb;
	if( !R_GxGetBuffer( surf->gxBufferHandle, gb ) )
	{
		return false;
	}
	return gb.hasPrevVertexBuffer && gb.prevVertexBuffer != nullptr;
}

/*
==================
idRenderBackend::DrawMotionVectorMask

TRACK J ( WP-J17 ): the hands and the weapon as alpha 0 in the picture, everything else 1, so the motion vectors leave
them out; into the bound framebuffer, from DrawMotionVectors, after the post-process stages, as before. A multisampled main
view draws it there too, into its resolved colour against its single-sampled prepass's depth ( phase B; phase A drew it
into the multisampled colour before the post-process stages, which could then overwrite it: the reviews' weapon-mask finding )
==================
*/
void idRenderBackend::DrawMotionVectorMask()
{
	// clear the alpha buffer
	GL_State( GLS_COLORMASK | GLS_DEPTHMASK );

	// draw only the hands + weapon into the alpha buffer so
	// we can avoid blurring them
	GL_State( GLS_COLORMASK | GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS | GLS_CULL_TWOSIDED );
	GL_Color( 0, 0, 0, 1 );

	renderProgManager.BindShader_Color();

	currentSpace = NULL;
	RB_SetMVP( renderMatrix_fullscreen );

	DrawElementsWithCounters( &unitSquareSurface );

	// draw the hands + weapon with alpha 0
	GL_State( GLS_COLORMASK | GLS_DEPTHMASK );
	GL_Color( 0, 0, 0, 0 );

	GL_SelectTexture( 0 );
	globalImages->blackImage->Bind();
	currentSpace = NULL;

	drawSurf_t** drawSurfs = ( drawSurf_t** )&viewDef->drawSurfs[0];
	for( int surfNum = 0; surfNum < viewDef->numDrawSurfs; surfNum++ )
	{
		const drawSurf_t* surf = drawSurfs[ surfNum ];

		// WP-RR4 (R-17b): do not mask skipMotionBlur movers — carried lifts/platforms need exact per-object MVs under TAA
		if( !surf->space->weaponDepthHack && !surf->material->HasSubview() )//&& !surf->space->isGuiSurface )
		{
			// don't apply TAA to this object
			continue;
		}

		const idMaterial* shader = surf->material;
		if( shader->Coverage() == MC_TRANSLUCENT )
		{
			// muzzle flash, etc
			continue;
		}

		// set mvp matrix
		if( surf->space != currentSpace )
		{
			RB_SetMVP( surf->space->mvp );
			currentSpace = surf->space;
		}

		// this could just be a color, but we don't have a skinned color-only prog
		const bool useWind = !R_SurfaceIsWounded( surf ) && !surf->jointCache && r_windSway.GetBool() && shader->HasWindSway();
		RB_SetWindSwayParms( surf, useWind ? shader : NULL );
		if( surf->jointCache )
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

		// draw it solid
		DrawElementsWithCounters( surf );
	}

}

/*
==================
idRenderBackend::DrawMotionVectors
==================
*/
void idRenderBackend::DrawMotionVectors()
{
	// TRACK J ( WP-J17 ): the early outs are MotionVectorsWanted's, the weapon's mask DrawMotionVectorMask's
	if( !MotionVectorsWanted() )
	{
		return;
	}

	//OPTICK_EVENT( "Render_MotionVectors" );

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "Render_MotionVectors" );

	renderLog.OpenMainBlock( MRB_MOTION_VECTORS );
	renderLog.OpenBlock( "Render_MotionVectors" );

	// in stereo rendering, each eye needs to get a separate previous frame mvp
	int mvpIndex = ( viewDef->renderView.viewEyeBuffer == 1 ) ? 1 : 0;

	// derive the matrix to go from current pixels to previous frame pixels
	// motionMatrix is written only where cameraMoved is set, and read only when it is
	bool cameraMoved = false;
	idRenderMatrix	motionMatrix;

	// only the player's main view keeps previous-frame state: the portal sky and GUI-world views
	// look through other cameras and would make every main view a cut
	if( viewDef->isMainView )
	{
		// the eye's translation since the previous frame, in double; with a relative MVP a pure
		// strafe leaves unjitteredMVP bit-identical and the whole motion is in d
		const idVec3d d = viewDef->renderOrigin - prevRenderOrigin[mvpIndex];

		if( viewHistoryCut )
		{
			// a camera cut or the first main view after a map load: the draw below is skipped and
			// TemporalAAPass resolves without history, then sets prevViewsValid again
			prevViewsValid = false;
		}
		else if( memcmp( &viewDef->worldSpace.unjitteredMVP[0][0], &prevMVP[mvpIndex][0][0], sizeof( idRenderMatrix ) ) != 0 || !d.IsZero() )
		{
			// Track A.5: _currentDepth was rasterized with jittered worldSpace.mvp; unproject with
			// its inverse so moving-camera motion vectors do not inherit subpixel jitter bias
			idRenderMatrix	inverseMVP;
			idRenderMatrix::Inverse( viewDef->worldSpace.mvp, inverseMVP );

			if( d.IsZero() )
			{
				// every frame at r_cameraRelative 0 ( both origins zero ): today's product, bit for bit
				idRenderMatrix::Multiply( prevMVP[mvpIndex], inverseMVP, motionMatrix );
			}
			else
			{
				// prevMVP takes points relative to the previous origin; T( d ) first moves a point relative
				// to this frame's origin there, so it sits on the right of prevMVP
				idRenderMatrix	translation;
				translation.Identity();
				translation[0][3] = float( d.x );
				translation[1][3] = float( d.y );
				translation[2][3] = float( d.z );

				idRenderMatrix	prevTranslatedMVP;
				idRenderMatrix::Multiply( prevMVP[mvpIndex], translation, prevTranslatedMVP );
				idRenderMatrix::Multiply( prevTranslatedMVP, inverseMVP, motionMatrix );
			}

			cameraMoved = true;
		}
	}

	// WP-RR4 (F-15d): only paint currentRenderHDRImage.a mask (while hdrFBO is still bound!) when camera MVs will actually run
	const bool needCameraMVs = r_taaMotionVectors.GetBool() && prevViewsValid && cameraMoved;
	if( needCameraMVs )
	{
		DrawMotionVectorMask();
	}

	globalFramebuffers.taaMotionVectorsFBO->Bind();

	commandList->clearTextureFloat( globalImages->taaMotionVectorsImage->GetTextureHandle(), nvrhi::AllSubresources, nvrhi::Color( 0.f ) );
	ResetGraphicsStateCache();

	// make sure rpWindowCoord is set even without post processing surfaces in the view
	int x = viewDef->viewport.x1;
	int y = viewDef->viewport.y1;
	int	w = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
	int	h = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;

	// window coord to 0.0 to 1.0 conversion
	float windowCoordParm[4];
	windowCoordParm[0] = 1.0f / w;
	windowCoordParm[1] = 1.0f / h;
	windowCoordParm[2] = w;
	windowCoordParm[3] = h;
	SetFragmentParm( RENDERPARM_WINDOWCOORD, windowCoordParm ); // rpWindowCoord

	// Track A.5: current TAA pixel jitter shift relative to unjittered screen coords
	// (matching prevJitterShiftPx = (-0.5*vw*p8, +0.5*vh*p9))
	const float p8 = viewDef->projectionMatrix[2 * 4 + 0];
	const float p9 = viewDef->projectionMatrix[2 * 4 + 1];
	const float jitterShiftX = -0.5f * float( w ) * p8;
	const float jitterShiftY = 0.5f * float( h ) * p9;
	float screenCorrectionParm[4];
	screenCorrectionParm[0] = jitterShiftX;
	screenCorrectionParm[1] = jitterShiftY;
	screenCorrectionParm[2] = jitterShiftX / float( w );
	screenCorrectionParm[3] = jitterShiftY / float( h );
	SetFragmentParm( RENDERPARM_SCREENCORRECTIONFACTOR, screenCorrectionParm ); // rpScreenCorrectionFactor

	if( needCameraMVs )
	{
		RB_SetMVP( motionMatrix );

		GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_CULL_TWOSIDED );

		renderProgManager.BindShader_MotionVectors();

		GL_SelectTexture( 0 );
		globalImages->currentRenderHDRImage->Bind();

		GL_SelectTexture( 1 );
		globalImages->currentDepthImage->Bind();

		DrawElementsWithCounters( &unitSquareSurface );
	}

	if( r_taaMotionVectors.GetBool() && r_objectMotionVectors.GetBool() && !viewHistoryCut && prevViewsValid && viewDef->isMainView )
	{
		DrawObjectMotionVectors();
	}

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();
}

// ---- Track A.5: per-object motion vectors (0: rigid, 1: skinned, 2: cloth dual-stream) ----

struct objectMotionVectorsCB_t
{
	idRenderMatrix	currMVP;
	idRenderMatrix	currUnjitteredMVP;
	idRenderMatrix	prevUnjitteredMVP;
	idVec4			viewportSize;		// xy = (w, h), zw = (1/w, 1/h)
	idVec4			pad[3];				// pad[0].xy = asuint(currJointVecOffset, prevJointVecOffset) for MV_MODE == 1
};
compile_time_assert( sizeof( objectMotionVectorsCB_t ) == 256 );

static const uint32_t OBJ_MV_MAX_CB_VERSIONS = 4096;

void idRenderBackend::ObjMvClearCaches()
{
	objMvSharedTried = false;
	objMvSharedFailed = false;
	objMvPS = nullptr;
	objMvCB = nullptr;
	objMvSimpleLayout = nullptr;
	objMvSimpleBindingSet = nullptr;
	objMvSkinnedLayout = nullptr;
	for( int m = 0; m < OBJ_MV_NUM_MODES; m++ )
	{
		objMvModeTried[m] = false;
		objMvModeFailed[m] = false;
		objMvVS[m] = nullptr;
		objMvInputLayout[m] = nullptr;
		for( int c = 0; c < 3; c++ )
		{
			objMvPipelines[m][c] = nullptr;
			objMvPipelineFailed[m][c] = false;
		}
	}
	for( int i = 0; i < OBJ_MV_MAX_SKINNED_BINDING_SETS; i++ )
	{
		objMvSkinnedBindings[i].currBuffer = nullptr;
		objMvSkinnedBindings[i].prevBuffer = nullptr;
		objMvSkinnedBindings[i].bindingSet = nullptr;
	}
	objMvNumSkinnedBindings = 0;
	objMvSkinnedNextEvict = 0;
	objMvPipelineTarget = NULL;
}

bool idRenderBackend::ObjMvEnsureShared()
{
	if( objMvSharedFailed )
	{
		return false;
	}
	if( objMvSharedTried )
	{
		return objMvPS != nullptr && objMvCB != nullptr;
	}
	objMvSharedTried = true;

	nvrhi::IDevice* device = deviceManager != nullptr ? deviceManager->GetDevice() : nullptr;
	if( device == nullptr )
	{
		objMvSharedFailed = true;
		return false;
	}

	const idList<shaderMacro_t> noMacros;
	const int psIdx = renderProgManager.FindOptionalShader( "builtin/post/object_motion_vectors", SHADER_STAGE_FRAGMENT, "", noMacros, true, LAYOUT_DRAW_VERT );
	objMvPS = ( psIdx >= 0 ) ? renderProgManager.GetShader( psIdx ) : nullptr;
	if( objMvPS == nullptr )
	{
		objMvSharedFailed = true;
		common->Warning( "Track A.5: object_motion_vectors pixel shader missing from blobs; per-object motion vectors disabled" );
		return false;
	}

	nvrhi::BufferDesc cbDesc;
	cbDesc.byteSize = sizeof( objectMotionVectorsCB_t );
	cbDesc.debugName = "ObjectMotionVectorsCB";
	cbDesc.isConstantBuffer = true;
	cbDesc.isVolatile = true;
	cbDesc.maxVersions = OBJ_MV_MAX_CB_VERSIONS * 4;
	objMvCB = device->createBuffer( cbDesc );
	if( objMvCB == nullptr )
	{
		objMvPS = nullptr;
		objMvSharedFailed = true;
		return false;
	}

	return true;
}

bool idRenderBackend::ObjMvEnsureMode( int mode )
{
	if( mode < 0 || mode >= OBJ_MV_NUM_MODES )
	{
		return false;
	}
	if( objMvModeFailed[mode] )
	{
		return false;
	}
	if( objMvModeTried[mode] )
	{
		if( mode == 1 || mode == 3 )
		{
			return objMvVS[mode] != nullptr && objMvInputLayout[mode] != nullptr && objMvSkinnedLayout != nullptr;
		}
		return objMvVS[mode] != nullptr && objMvInputLayout[mode] != nullptr && objMvSimpleLayout != nullptr && objMvSimpleBindingSet != nullptr;
	}
	objMvModeTried[mode] = true;

	nvrhi::IDevice* device = deviceManager != nullptr ? deviceManager->GetDevice() : nullptr;
	if( device == nullptr || !ObjMvEnsureShared() )
	{
		objMvModeFailed[mode] = true;
		return false;
	}

	static const char* const modeSuffixes[OBJ_MV_NUM_MODES] = { "_mv0", "_mv1", "_mv2", "_mv3" };
	static const char* const modeDefs[OBJ_MV_NUM_MODES] = { "0", "1", "2", "3" };
	const bool skinVsOpt = ( mode == 1 || mode == 3 ) && r_skinVsOpt.GetBool();
	idList<shaderMacro_t> vsMacros;
	vsMacros.Append( shaderMacro_t( "MV_MODE", modeDefs[mode] ) );
	if( mode == 1 || mode == 3 )
	{
		vsMacros.Append( shaderMacro_t( "USE_SKIN_VS_OPT", skinVsOpt ? "1" : "0" ) );
	}
	const vertexLayoutType_t vsLayout = skinVsOpt ? LAYOUT_DRAW_VERT_SKINNED : LAYOUT_DRAW_VERT;
	const int vsIdx = renderProgManager.FindOptionalShader( "builtin/post/object_motion_vectors", SHADER_STAGE_VERTEX, modeSuffixes[mode], vsMacros, true, vsLayout );
	objMvVS[mode] = ( vsIdx >= 0 ) ? renderProgManager.GetShader( vsIdx ) : nullptr;
	if( objMvVS[mode] == nullptr )
	{
		objMvModeFailed[mode] = true;
		common->Warning( "Track A.5: object_motion_vectors vertex shader (MV_MODE=%d) missing from blobs", mode );
		return false;
	}

	if( mode == 0 )
	{
		// WP-RR9: include NORMAL and COLOR0 in MV_MODE=0 so windSway & windTarp match prepass bit-identically
		static const nvrhi::VertexAttributeDesc rigidAttrs[3] =
		{
			nvrhi::VertexAttributeDesc()
				.setName( "POSITION" )
				.setFormat( nvrhi::Format::RGB32_FLOAT )
				.setOffset( offsetof( idDrawVert, xyz ) )
				.setElementStride( sizeof( idDrawVert ) ),
			nvrhi::VertexAttributeDesc()
				.setName( "NORMAL" )
				.setFormat( nvrhi::Format::RGBA8_UNORM )
				.setOffset( offsetof( idDrawVert, normal ) )
				.setElementStride( sizeof( idDrawVert ) ),
			nvrhi::VertexAttributeDesc()
				.setName( "COLOR" )
				.setFormat( nvrhi::Format::RGBA8_UNORM )
				.setOffset( offsetof( idDrawVert, color ) )
				.setElementStride( sizeof( idDrawVert ) )
		};
		objMvInputLayout[0] = device->createInputLayout( rigidAttrs, 3, objMvVS[0] );
	}
	else if( mode == 1 )
	{
		if( skinVsOpt )
		{
			static const nvrhi::VertexAttributeDesc skinnedOptAttrs[3] =
			{
				nvrhi::VertexAttributeDesc()
					.setName( "POSITION" )
					.setFormat( nvrhi::Format::RGB32_FLOAT )
					.setOffset( offsetof( idDrawVert, xyz ) )
					.setElementStride( sizeof( idDrawVert ) ),
				nvrhi::VertexAttributeDesc()
					.setName( "BLENDINDICES" )
					.setFormat( nvrhi::Format::RGBA8_UINT )
					.setOffset( offsetof( idDrawVert, color ) )
					.setElementStride( sizeof( idDrawVert ) ),
				nvrhi::VertexAttributeDesc()
					.setName( "BLENDWEIGHT" )
					.setFormat( nvrhi::Format::RGBA8_UNORM )
					.setOffset( offsetof( idDrawVert, color2 ) )
					.setElementStride( sizeof( idDrawVert ) )
			};
			objMvInputLayout[1] = device->createInputLayout( skinnedOptAttrs, 3, objMvVS[1] );
		}
		else
		{
			static const nvrhi::VertexAttributeDesc skinnedAttrs[2] =
			{
				nvrhi::VertexAttributeDesc()
					.setName( "POSITION" )
					.setFormat( nvrhi::Format::RGB32_FLOAT )
					.setOffset( offsetof( idDrawVert, xyz ) )
					.setElementStride( sizeof( idDrawVert ) ),
				nvrhi::VertexAttributeDesc()
					.setName( "COLOR" )
					.setArraySize( 2 )
					.setFormat( nvrhi::Format::RGBA8_UNORM )
					.setOffset( offsetof( idDrawVert, color ) )
					.setElementStride( sizeof( idDrawVert ) )
			};
			objMvInputLayout[1] = device->createInputLayout( skinnedAttrs, 2, objMvVS[1] );
		}
	}
	else if( mode == 2 )
	{
		static const nvrhi::VertexAttributeDesc clothAttrs[2] =
		{
			nvrhi::VertexAttributeDesc()
				.setName( "POSITION" )
				.setFormat( nvrhi::Format::RGB32_FLOAT )
				.setBufferIndex( 0 )
				.setOffset( offsetof( idDrawVert, xyz ) )
				.setElementStride( sizeof( idDrawVert ) ),
			nvrhi::VertexAttributeDesc()
				.setName( "TEXCOORD" )
				.setFormat( nvrhi::Format::RGB32_FLOAT )
				.setBufferIndex( 1 )
				.setOffset( offsetof( idDrawVert, xyz ) )
				.setElementStride( sizeof( idDrawVert ) )
		};
		objMvInputLayout[2] = device->createInputLayout( clothAttrs, 2, objMvVS[2] );
	}
	else
	{
		if( skinVsOpt )
		{
			static const nvrhi::VertexAttributeDesc preSkinnedOptAttrs[4] =
			{
				nvrhi::VertexAttributeDesc()
					.setName( "POSITION" )
					.setFormat( nvrhi::Format::RGB32_FLOAT )
					.setBufferIndex( 0 )
					.setOffset( 0 )
					.setElementStride( idPreSkinManager::PRESKIN_VERT_STRIDE ),
				nvrhi::VertexAttributeDesc()
					.setName( "TEXCOORD" )
					.setFormat( nvrhi::Format::RGB32_FLOAT )
					.setBufferIndex( 1 )
					.setOffset( offsetof( idDrawVert, xyz ) )
					.setElementStride( sizeof( idDrawVert ) ),
				nvrhi::VertexAttributeDesc()
					.setName( "BLENDINDICES" )
					.setFormat( nvrhi::Format::RGBA8_UINT )
					.setBufferIndex( 1 )
					.setOffset( offsetof( idDrawVert, color ) )
					.setElementStride( sizeof( idDrawVert ) ),
				nvrhi::VertexAttributeDesc()
					.setName( "BLENDWEIGHT" )
					.setFormat( nvrhi::Format::RGBA8_UNORM )
					.setBufferIndex( 1 )
					.setOffset( offsetof( idDrawVert, color2 ) )
					.setElementStride( sizeof( idDrawVert ) )
			};
			objMvInputLayout[3] = device->createInputLayout( preSkinnedOptAttrs, 4, objMvVS[3] );
		}
		else
		{
			static const nvrhi::VertexAttributeDesc preSkinnedAttrs[3] =
			{
				nvrhi::VertexAttributeDesc()
					.setName( "POSITION" )
					.setFormat( nvrhi::Format::RGB32_FLOAT )
					.setBufferIndex( 0 )
					.setOffset( 0 )
					.setElementStride( idPreSkinManager::PRESKIN_VERT_STRIDE ),
				nvrhi::VertexAttributeDesc()
					.setName( "TEXCOORD" )
					.setFormat( nvrhi::Format::RGB32_FLOAT )
					.setBufferIndex( 1 )
					.setOffset( offsetof( idDrawVert, xyz ) )
					.setElementStride( sizeof( idDrawVert ) ),
				nvrhi::VertexAttributeDesc()
					.setName( "COLOR" )
					.setArraySize( 2 )
					.setFormat( nvrhi::Format::RGBA8_UNORM )
					.setBufferIndex( 1 )
					.setOffset( offsetof( idDrawVert, color ) )
					.setElementStride( sizeof( idDrawVert ) )
			};
			objMvInputLayout[3] = device->createInputLayout( preSkinnedAttrs, 3, objMvVS[3] );
		}
	}

	if( objMvInputLayout[mode] == nullptr )
	{
		objMvVS[mode] = nullptr;
		objMvModeFailed[mode] = true;
		return false;
	}

	if( mode == 1 || mode == 3 )
	{
		if( objMvSkinnedLayout == nullptr )
		{
			nvrhi::BindingLayoutDesc layoutDesc;
			layoutDesc.visibility = nvrhi::ShaderType::Vertex | nvrhi::ShaderType::Pixel;
			layoutDesc.bindings =
			{
				nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 )
			};
			objMvSkinnedLayout = device->createBindingLayout( layoutDesc );
			if( objMvSkinnedLayout == nullptr )
			{
				objMvInputLayout[mode] = nullptr;
				objMvVS[mode] = nullptr;
				objMvModeFailed[mode] = true;
				return false;
			}
		}
	}
	else
	{
		if( objMvSimpleLayout == nullptr )
		{
			nvrhi::BindingLayoutDesc layoutDesc;
			layoutDesc.visibility = nvrhi::ShaderType::Vertex | nvrhi::ShaderType::Pixel;
			layoutDesc.bindings =
			{
				nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 )
			};
			objMvSimpleLayout = device->createBindingLayout( layoutDesc );
		}
		if( objMvSimpleLayout != nullptr && objMvSimpleBindingSet == nullptr )
		{
			nvrhi::BindingSetDesc setDesc;
			setDesc.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 0, objMvCB )
			};
			objMvSimpleBindingSet = device->createBindingSet( setDesc, objMvSimpleLayout );
		}
		if( objMvSimpleLayout == nullptr || objMvSimpleBindingSet == nullptr )
		{
			objMvInputLayout[mode] = nullptr;
			objMvVS[mode] = nullptr;
			objMvModeFailed[mode] = true;
			return false;
		}
	}

	return true;
}

nvrhi::IBindingSet* idRenderBackend::ObjMvGetSkinnedBindingSet( nvrhi::IBuffer* currJointBuf, nvrhi::IBuffer* prevJointBuf )
{
	if( currJointBuf == nullptr || prevJointBuf == nullptr || objMvSkinnedLayout == nullptr || objMvCB == nullptr )
	{
		return nullptr;
	}
	for( int i = 0; i < objMvNumSkinnedBindings; i++ )
	{
		if( objMvSkinnedBindings[i].currBuffer == currJointBuf && objMvSkinnedBindings[i].prevBuffer == prevJointBuf )
		{
			return objMvSkinnedBindings[i].bindingSet.Get();
		}
	}

	nvrhi::IDevice* device = deviceManager != nullptr ? deviceManager->GetDevice() : nullptr;
	if( device == nullptr )
	{
		return nullptr;
	}

	nvrhi::BindingSetDesc setDesc;
	setDesc.bindings =
	{
		nvrhi::BindingSetItem::ConstantBuffer( 0, objMvCB ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, currJointBuf, nvrhi::Format::UNKNOWN, nvrhi::EntireBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, prevJointBuf, nvrhi::Format::UNKNOWN, nvrhi::EntireBuffer )
	};
	nvrhi::BindingSetHandle created = device->createBindingSet( setDesc, objMvSkinnedLayout );
	if( created == nullptr )
	{
		return nullptr;
	}

	int slot = 0;
	if( objMvNumSkinnedBindings < OBJ_MV_MAX_SKINNED_BINDING_SETS )
	{
		slot = objMvNumSkinnedBindings++;
	}
	else
	{
		slot = objMvSkinnedNextEvict;
		objMvSkinnedNextEvict = ( objMvSkinnedNextEvict + 1 ) % OBJ_MV_MAX_SKINNED_BINDING_SETS;
	}
	objMvSkinnedBindings[slot].currBuffer = currJointBuf;
	objMvSkinnedBindings[slot].prevBuffer = prevJointBuf;
	objMvSkinnedBindings[slot].bindingSet = created;
	return created.Get();
}

nvrhi::IGraphicsPipeline* idRenderBackend::ObjMvGetPipeline( int mode, int cullIdx, Framebuffer* target )
{
	if( target == NULL || mode < 0 || mode >= OBJ_MV_NUM_MODES || cullIdx < 0 || cullIdx >= 3 )
	{
		return nullptr;
	}
	if( objMvPipelineTarget != target )
	{
		for( int m = 0; m < OBJ_MV_NUM_MODES; m++ )
		{
			for( int c = 0; c < 3; c++ )
			{
				objMvPipelines[m][c] = nullptr;
				objMvPipelineFailed[m][c] = false;
			}
		}
		objMvPipelineTarget = target;
	}
	if( objMvPipelines[mode][cullIdx] != nullptr || objMvPipelineFailed[mode][cullIdx] )
	{
		return objMvPipelines[mode][cullIdx];
	}
	if( !ObjMvEnsureMode( mode ) )
	{
		objMvPipelineFailed[mode][cullIdx] = true;
		return nullptr;
	}

	nvrhi::IBindingLayout* layout = ( mode == 1 || mode == 3 ) ? objMvSkinnedLayout.Get() : objMvSimpleLayout.Get();
	if( layout == nullptr || objMvInputLayout[mode] == nullptr || objMvVS[mode] == nullptr || objMvPS == nullptr )
	{
		objMvPipelineFailed[mode][cullIdx] = true;
		return nullptr;
	}

	nvrhi::GraphicsPipelineDesc desc;
	desc.bindingLayouts = { layout };
	desc.inputLayout = objMvInputLayout[mode];
	desc.VS = objMvVS[mode];
	desc.PS = objMvPS;
	desc.primType = nvrhi::PrimitiveType::TriangleList;
	desc.renderState.rasterState.setFrontCounterClockwise( true );
	desc.renderState.rasterState.setFillMode( nvrhi::RasterFillMode::Solid );
	desc.renderState.rasterState.enableScissor().enableDepthClip();
	if( cullIdx == 2 )
	{
		desc.renderState.rasterState.setCullNone();
	}
	else if( cullIdx == 1 )
	{
		desc.renderState.rasterState.setCullBack();
	}
	else
	{
		desc.renderState.rasterState.setCullFront();
	}
	desc.renderState.depthStencilState.depthTestEnable = true;
	desc.renderState.depthStencilState.depthWriteEnable = false;
	desc.renderState.depthStencilState.depthFunc = nvrhi::ComparisonFunc::Equal;
	desc.renderState.depthStencilState.stencilEnable = false;

	nvrhi::BlendState::RenderTarget blendTarget;
	blendTarget.disableBlend();
	blendTarget.setColorWriteMask( nvrhi::ColorMask::All );
	desc.renderState.blendState.setRenderTarget( 0, blendTarget );

	objMvPipelines[mode][cullIdx] = R_CreateGraphicsPipelineTimed( deviceManager->GetDevice(), desc, target->GetApiObject() );
	if( objMvPipelines[mode][cullIdx] == nullptr )
	{
		objMvPipelineFailed[mode][cullIdx] = true;
		common->Warning( "Track A.5: failed to create object_motion_vectors pipeline (mode %d, cull %d)", mode, cullIdx );
	}
	return objMvPipelines[mode][cullIdx];
}

static bool R_IsEligibleMotionSurf( const drawSurf_t* surf, const viewDef_t* viewDef, int* outMode = NULL )
{
	if( surf == NULL || viewDef == NULL || surf->space == NULL || surf->space->isGuiSurface )
	{
		return false;
	}
	const idMaterial* shader = surf->material;
	if( shader == NULL )
	{
		return false;
	}
	const bool windSwaySurf = !R_SurfaceIsWounded( surf ) && r_windSway.GetBool() && shader->HasWindSway()
							  && surf->jointCache == 0 && surf->gxBufferHandle == 0
							  && viewDef->windIntensity > 0.0f;
	if( !windSwaySurf && ( surf->space == &viewDef->worldSpace || !surf->space->hasPrevModelMatrix ) )
	{
		return false;
	}
	if( surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f )
	{
		return false;
	}
	// WP-RR4 (R-17b): allow skipMotionBlur movers to emit per-object MVs for TAA
	const bool clothHasMv = R_ClothHasObjectMotionVectors( surf, viewDef );
	if( ( surf->surfFlags & SURF_FLAG_PARTICLE_QUAD ) != 0 || surf->softParticle != 0 || surf->numIndexes <= 0 )
	{
		return false;
	}
	const materialCoverage_t cov = shader->Coverage();
	if( cov == MC_TRANSLUCENT )
	{
		return false;
	}
	if( cov == MC_PERFORATED && shader->TestMaterialFlag( MF_POLYGONOFFSET ) )
	{
		return false;
	}
	if( shader->GetSort() == SS_SUBVIEW || shader->HasSubview() || shader->Deform() != DFRM_NONE || shader->IsPortalSky() )
	{
		return false;
	}

	int mode = -1;
	if( surf->gxBufferHandle != 0 )
	{
		if( !clothHasMv )
		{
			return false;
		}
		mode = 2;
	}
	else if( surf->jointCache != 0 )
	{
		if( surf->space->prevJointCache == 0 || !surf->space->skinMotionChanged )
		{
			return false;
		}
		mode = 1;
	}
	else
	{
		if( !surf->space->rigidMotionChanged && !windSwaySurf )
		{
			return false;
		}
		mode = 0;
	}

	if( outMode != NULL )
	{
		*outMode = mode;
	}
	return true;
}

static bool R_ComputeObjMvScissor( const viewDef_t* viewDef, const idScreenRect& rect, nvrhi::Rect& outRect )
{
	const int vx1 = viewDef->viewport.x1;
	const int vy1 = viewDef->viewport.y1;
	const int vx2 = viewDef->viewport.x2 + 1;
	const int vy2 = viewDef->viewport.y2 + 1;

	int sx1 = vx1 + viewDef->scissor.x1;
	int sy1 = viewDef->viewport.y2 - viewDef->scissor.y2;
	int sx2 = sx1 + ( viewDef->scissor.x2 + 1 - viewDef->scissor.x1 );
	int sy2 = sy1 + ( viewDef->scissor.y2 + 1 - viewDef->scissor.y1 );

	if( r_useScissor.GetBool() && !rect.IsEmpty() )
	{
		const int rsx1 = vx1 + rect.x1;
		const int rsy1 = viewDef->viewport.y2 - rect.y2;
		const int rsx2 = rsx1 + ( rect.x2 + 1 - rect.x1 );
		const int rsy2 = rsy1 + ( rect.y2 + 1 - rect.y1 );
		sx1 = Max( sx1, rsx1 );
		sy1 = Max( sy1, rsy1 );
		sx2 = Min( sx2, rsx2 );
		sy2 = Min( sy2, rsy2 );
	}

	sx1 = Max( sx1, vx1 );
	sy1 = Max( sy1, vy1 );
	sx2 = Min( sx2, vx2 );
	sy2 = Min( sy2, vy2 );
	if( sx1 >= sx2 || sy1 >= sy2 )
	{
		return false;
	}

	outRect = nvrhi::Rect( sx1, sx2, sy1, sy2 );
	return true;
}

void idRenderBackend::DrawObjectMotionVectors()
{
	Framebuffer* target = globalFramebuffers.taaMotionVectorsDepthFBO;
	if( target == NULL || viewDef == NULL || viewDef->drawSurfs == NULL || viewDef->numDrawSurfs <= 0 )
	{
		return;
	}

	const int mvpIndex = ( viewDef->renderView.viewEyeBuffer == 1 ) ? 1 : 0;
	const int w = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
	const int h = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;
	if( w <= 0 || h <= 0 )
	{
		return;
	}

	const nvrhi::Viewport viewport( ( float )viewDef->viewport.x1, ( float )( viewDef->viewport.x2 + 1 ),
									( float )viewDef->viewport.y1, ( float )( viewDef->viewport.y2 + 1 ), 0.0f, 1.0f );

	bool passStarted = false;
	uint32_t cbWrites = 0;
	const viewEntity_t* lastSpace = NULL;
	int lastCbMode = -1;
	uint64 lastWindKey = 0ull;
	float lastWorldBaseZ = 0.0f;
	vertCacheHandle_t lastCurrJointCache = 0;
	vertCacheHandle_t lastPrevJointCache = 0;
	nvrhi::IGraphicsPipeline* lastPipeline = nullptr;
	nvrhi::IBindingSet* lastBindingSet = nullptr;
	nvrhi::IBuffer* lastVB = nullptr;
	uint64 lastVBOffset = 0;
	nvrhi::IBuffer* lastPrevVB = nullptr;
	uint64 lastPrevVBOffset = 0;
	nvrhi::IBuffer* lastIB = nullptr;
	nvrhi::Format lastIndexFormat = nvrhi::Format::R16_UINT;
	nvrhi::Rect lastScissor( 0, 0, 0, 0 );

	const drawSurf_t* const* drawSurfs = ( const drawSurf_t* const* )&viewDef->drawSurfs[0];
	for( int surfNum = 0; surfNum < viewDef->numDrawSurfs; surfNum++ )
	{
		const drawSurf_t* surf = drawSurfs[surfNum];
		int mode = -1;
		if( !R_IsEligibleMotionSurf( surf, viewDef, &mode ) )
		{
			continue;
		}

		nvrhi::Rect scissorRect( 0, 0, 0, 0 );
		if( !R_ComputeObjMvScissor( viewDef, surf->scissorRect, scissorRect ) )
		{
			continue;
		}

		nvrhi::IBuffer* vb = nullptr;
		nvrhi::IBuffer* prevVB = nullptr;
		nvrhi::IBuffer* ib = nullptr;
		uint vertOffset = 0;
		uint indexOffset = 0;
		uint64 vbOffset = 0;
		uint64 prevVBOffset = 0;
		nvrhi::Format indexFormat = nvrhi::Format::R16_UINT;
		if( mode == 2 )
		{
			gxBufferBinding_t gb;
			if( !R_GxGetBuffer( surf->gxBufferHandle, gb ) || !gb.hasPrevVertexBuffer
					|| gb.vertexBuffer.Get() == nullptr || gb.prevVertexBuffer.Get() == nullptr
					|| gb.indexBuffer.Get() == nullptr || gb.vertexStride != sizeof( idDrawVert ) )
			{
				continue;
			}
			vb = gb.vertexBuffer.Get();
			vertOffset = gb.vertexOffset;
			vbOffset = vertOffset;
			prevVB = gb.prevVertexBuffer.Get();
			prevVBOffset = gb.prevVertexOffset;
			ib = gb.indexBuffer.Get();
			indexOffset = gb.indexOffset;
			indexFormat = gb.index32Bit ? nvrhi::Format::R32_UINT : nvrhi::Format::R16_UINT;
		}
		else
		{
			if( !ResolveDrawSurfBuffers( surf, vb, vertOffset, ib, indexOffset, indexFormat ) || vb == nullptr || ib == nullptr )
			{
				continue;
			}
		}

		nvrhi::IBuffer* currJointBuf = nullptr;
		nvrhi::IBuffer* prevJointBuf = nullptr;
		uint currJointOffset = 0;
		uint prevJointOffset = 0;
		if( mode == 1 )
		{
			if( !ResolveJointBufferHandle( surf->jointCache, currJointBuf, currJointOffset )
					|| !ResolveJointBufferHandle( surf->space->prevJointCache, prevJointBuf, prevJointOffset ) )
			{
				continue;
			}
		}

		if( !ObjMvEnsureShared() )
		{
			if( passStarted )
			{
				globalFramebuffers.taaMotionVectorsFBO->Bind();
				ResetGraphicsStateCache();
				renderLog.CloseBlock();
			}
			return;
		}

		int cullIdx = 0;
		switch( surf->material->GetCullType() )
		{
			case CT_TWO_SIDED:
				cullIdx = 2;
				break;
			case CT_BACK_SIDED:
				cullIdx = 1;
				break;
			case CT_FRONT_SIDED:
			default:
				cullIdx = 0;
				break;
		}

		// O2-1 / Contract 4.4 / Trap 1: for pre-skinned surfaces, use MV_MODE == 3 reading
		// currLocalPos from Stream 0 (preSkinPool @ poolVertBase * 32) and rest+weights from
		// Stream 1 (staticVB @ vertOffset) with startVertexLocation = 0 so SV_Position matches
		// depth.vs.hlsl (USE_PRESKINNED=1) bit-for-bit under ComparisonFunc::Equal.
		nvrhi::IGraphicsPipeline* pipeline = nullptr;
		if( mode == 1 && ( surf->surfFlags & SURF_FLAG_PRESKINNED ) != 0 && preSkinManager.IsActive()
			&& !( r_woundCutouts.GetBool() && surf->space->woundSlot != 0u ) )
		{
			const int32 poolVertBase = preSkinManager.ResolveDrawSurfVertBase( surf->space->preSkinEntryIdx, surf->ambientCache );
			nvrhi::IBuffer* const poolBuf = ( poolVertBase >= 0 ) ? preSkinManager.GetPreSkinPoolBuffer() : nullptr;
			if( poolBuf != nullptr )
			{
				pipeline = ObjMvGetPipeline( 3, cullIdx, target );
				if( pipeline != nullptr )
				{
					mode = 3;
					prevVB = vb;
					prevVBOffset = ( uint64 )vertOffset;
					vb = poolBuf;
					vbOffset = ( uint64 )poolVertBase * ( uint64 )idPreSkinManager::PRESKIN_VERT_STRIDE;
				}
			}
		}
		if( pipeline == nullptr )
		{
			pipeline = ObjMvGetPipeline( mode, cullIdx, target );
		}
		if( pipeline == nullptr )
		{
			continue;
		}

		const bool isSkinnedMode = ( mode == 1 || mode == 3 );
		nvrhi::IBindingSet* bindingSet = isSkinnedMode ? ObjMvGetSkinnedBindingSet( currJointBuf, prevJointBuf ) : objMvSimpleBindingSet.Get();
		if( bindingSet == nullptr )
		{
			continue;
		}

		const uint64 surfWindKey = ( mode == 0 && !R_SurfaceIsWounded( surf ) && r_windSway.GetBool() && surf->material->HasWindSway() && viewDef->windIntensity > 0.0f )
								   ? surf->material->GetWindSwayKey() : 0ull;
		const bool worldBrushMode1 = ( surfWindKey != 0ull && R_IsWorldBrushSpace( viewDef, surf->space ) && surf->material->GetWindSwayMode() == 1 );
		const float surfWorldBaseZ = worldBrushMode1 ? RB_ComputeWindWorldBaseZ( surf ) : 0.0f;
		const bool lastWasSkinnedMode = ( lastCbMode == 1 || lastCbMode == 3 );
		const bool needCbUpdate = ( surf->space != lastSpace )
								  || ( mode == 0 && ( lastCbMode != 0 || surfWindKey != lastWindKey || ( worldBrushMode1 && surfWorldBaseZ != lastWorldBaseZ ) ) )
								  || ( isSkinnedMode && ( !lastWasSkinnedMode || surf->jointCache != lastCurrJointCache || surf->space->prevJointCache != lastPrevJointCache ) );
		// A-P2-19: Reserve the last 512 CB slots exclusively for real rigid/skinned/cloth movers and
		// continue instead of breaking so surfaces reusing the cached CB still draw with zero extra writes.
		const bool isWindOnlyMover = ( mode == 0 && surfWindKey != 0ull && !surf->space->rigidMotionChanged );
		const uint32_t cbLimit = isWindOnlyMover ? ( OBJ_MV_MAX_CB_VERSIONS - 512u ) : OBJ_MV_MAX_CB_VERSIONS;
		if( needCbUpdate && cbWrites >= cbLimit )
		{
			continue;
		}

		if( !passStarted )
		{
			renderLog.OpenBlock( "Render_ObjectMotionVectors" );
			target->Bind();
			ResetGraphicsStateCache();
			passStarted = true;
		}

		if( needCbUpdate )
		{
			const viewEntity_t* space = surf->space;
			float prevModelRel[16];
			if( space == &viewDef->worldSpace )
			{
				memset( prevModelRel, 0, sizeof( prevModelRel ) );
				prevModelRel[0] = prevModelRel[5] = prevModelRel[10] = prevModelRel[15] = 1.0f;
			}
			else if( space->hasPrevModelMatrix )
			{
				memcpy( prevModelRel, space->prevModelMatrix, sizeof( prevModelRel ) );
			}
			else
			{
				memcpy( prevModelRel, space->modelMatrixAbs, sizeof( prevModelRel ) );
			}
			const float prevAbsX = prevModelRel[12];
			const float prevAbsY = prevModelRel[13];
			const float prevAbsZ = prevModelRel[14];
			if( !prevRenderOrigin[mvpIndex].IsZero() )
			{
				prevModelRel[3 * 4 + 0] = float( double( prevModelRel[3 * 4 + 0] ) - prevRenderOrigin[mvpIndex].x );
				prevModelRel[3 * 4 + 1] = float( double( prevModelRel[3 * 4 + 1] ) - prevRenderOrigin[mvpIndex].y );
				prevModelRel[3 * 4 + 2] = float( double( prevModelRel[3 * 4 + 2] ) - prevRenderOrigin[mvpIndex].z );
			}
			idRenderMatrix prevModelRow;
			idRenderMatrix::Transpose( *( const idRenderMatrix* )prevModelRel, prevModelRow );

			objectMotionVectorsCB_t cb = {};
			cb.currMVP = space->mvp;
			cb.currUnjitteredMVP = space->unjitteredMVP;
			idRenderMatrix::Multiply( prevMVP[mvpIndex], prevModelRow, cb.prevUnjitteredMVP );
			cb.viewportSize.Set( float( w ), float( h ), 1.0f / float( w ), 1.0f / float( h ) );
			if( isSkinnedMode )
			{
				const uint32_t currVecOff = static_cast<uint32_t>( currJointOffset / sizeof( idVec4 ) );
				const uint32_t prevVecOff = static_cast<uint32_t>( prevJointOffset / sizeof( idVec4 ) );
				memcpy( &cb.pad[0].x, &currVecOff, sizeof( currVecOff ) );
				memcpy( &cb.pad[0].y, &prevVecOff, sizeof( prevVecOff ) );
				lastCurrJointCache = surf->jointCache;
				lastPrevJointCache = space->prevJointCache;
			}
			else if( mode == 0 && surfWindKey != 0ull )
			{
				// WP-RR9 + A-P2-18 + R1-F1: pack curr windDirPhaseOS (pad[0]), curr windAmpsAndTime (pad[1]),
				// prev windDirOS + prevWindTime (pad[2]), and prevWindPhase (viewportSize.z) for exact TAA motion vectors.
				RB_ComputeWindDirPhaseOS( viewDef, space, cb.pad[0], worldBrushMode1, surfWorldBaseZ );
				RB_ComputeWindAmpsTime( viewDef, surf->material, cb.pad[1] );
				if( worldBrushMode1 )
				{
					uint32_t packedZ = 0u;
					memcpy( &packedZ, &cb.pad[1].z, sizeof( packedZ ) );
					packedZ |= 0x00008000u;
					memcpy( &cb.pad[1].z, &packedZ, sizeof( packedZ ) );
				}
				idVec3 prevLocalDir;
				float prevPhase = 0.0f;
				if( space == &viewDef->worldSpace )
				{
					prevLocalDir = viewDef->windDirWorld * viewDef->windIntensity;
					prevPhase = worldBrushMode1 ? surfWorldBaseZ : 0.0f;
				}
				else
				{
					const idVec3& wd = viewDef->windDirWorld;
					prevLocalDir.Set(
						wd.x * prevModelRel[0] + wd.y * prevModelRel[1] + wd.z * prevModelRel[2],
						wd.x * prevModelRel[4] + wd.y * prevModelRel[5] + wd.z * prevModelRel[6],
						wd.x * prevModelRel[8] + wd.y * prevModelRel[9] + wd.z * prevModelRel[10] );
					const float pLen = prevLocalDir.Length();
					if( pLen > 1e-6f )
					{
						prevLocalDir *= ( viewDef->windIntensity / pLen );
					}
					else
					{
						prevLocalDir = wd * viewDef->windIntensity;
					}
					prevPhase = worldBrushMode1 ? surfWorldBaseZ : ( prevAbsX * 0.037f + prevAbsY * 0.053f + prevAbsZ * 0.029f );
				}
				cb.viewportSize.z = prevPhase;
				cb.pad[2].Set( prevLocalDir.x, prevLocalDir.y, prevLocalDir.z, viewDef->prevWindTime );
				lastCurrJointCache = 0;
				lastPrevJointCache = 0;
			}
			else
			{
				lastCurrJointCache = 0;
				lastPrevJointCache = 0;
			}
			commandList->writeBuffer( objMvCB, &cb, sizeof( cb ) );

			cbWrites++;
			lastSpace = space;
			lastCbMode = mode;
			lastWindKey = surfWindKey;
			lastWorldBaseZ = surfWorldBaseZ;
		}

		if( needCbUpdate || pipeline != lastPipeline || bindingSet != lastBindingSet || vb != lastVB || vbOffset != lastVBOffset
				|| prevVB != lastPrevVB || prevVBOffset != lastPrevVBOffset || ib != lastIB || indexFormat != lastIndexFormat || scissorRect != lastScissor )
		{
			nvrhi::GraphicsState state = {};
			state.indexBuffer = { ib, indexFormat, 0 };
			if( mode == 2 || mode == 3 )
			{
				state.vertexBuffers = { { vb, 0, vbOffset }, { prevVB, 1, prevVBOffset } };
			}
			else
			{
				state.vertexBuffers = { { vb, 0, 0 } };
			}
			state.pipeline = pipeline;
			state.framebuffer = target->GetApiObject();
			state.bindings = { bindingSet };
			state.viewport.addViewport( viewport );
			state.viewport.addScissorRect( scissorRect );
			commandList->setGraphicsState( state );

			lastPipeline = pipeline;
			lastBindingSet = bindingSet;
			lastVB = vb;
			lastVBOffset = vbOffset;
			lastPrevVB = prevVB;
			lastPrevVBOffset = prevVBOffset;
			lastIB = ib;
			lastIndexFormat = indexFormat;
			lastScissor = scissorRect;
		}

		const uint indexStride = ( indexFormat == nvrhi::Format::R32_UINT ) ? 4u : ( uint )sizeof( triIndex_t );
		nvrhi::DrawArguments args;
		args.instanceCount = 1;
		args.startVertexLocation = ( mode == 2 || mode == 3 ) ? 0u : ( vertOffset / sizeof( idDrawVert ) );
		args.startIndexLocation = indexOffset / indexStride;
		args.vertexCount = surf->numIndexes;
		commandList->drawIndexed( args );
		if( concurrencyStats )
		{
			pc.passDraws[currentPass]++;
		}
	}

	if( passStarted )
	{
		globalFramebuffers.taaMotionVectorsFBO->Bind();
		ResetGraphicsStateCache();
		renderLog.CloseBlock();
	}
}
// ---- END Track A.5 ----

void idRenderBackend::TemporalAAPass( const viewDef_t* _viewDef )
{
	// if we are just doing 2D rendering, no need for HDR TAA
	if( viewDef->viewEntitys == NULL )
	{
		return;
	}

	// TRACK J ( WP-J32 ): in a scaled view TAA is what the frame decided ( R_SupersampleViewTaa ), not the cvar of now
	if( !R_SupersampleViewTaa( viewDef ) )
	{
		return;
	}

	// WP-RR4 (R-17c): only the main view resolves into and validates TAA history
	if( viewDef->isSubview || !viewDef->isMainView )
	{
		return;
	}

	if( viewDef->renderView.rdflags & ( RDF_NOAMBIENT | RDF_IRRADIANCE | RDF_PORTALSKY ) )
	{
		return;
	}

	// ---- TRACK J ( WP-J32 ): TAA's images are the window's size under SSAA alone; a frame made under SSAA and drawn after
	// the cvar turned TAA on runs none ( the next frame's resize gives TAA its images ) ----
	if( !R_SupersampleTaaFits( viewDef ) )
	{
		return;
	}
	// ---- END TRACK J ----

	//OPTICK_EVENT( "Render_TemporalAA" );

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "Render_TemporalAA" );

	renderLog.OpenMainBlock( MRB_TAA );
	renderLog.OpenBlock( "Render_TemporalAA" );

	TemporalAntiAliasingParameters params =
	{
		r_taaNewFrameWeight.GetFloat(),
		r_taaClampingFactor.GetFloat(),
		r_taaMaxRadiance.GetFloat(),
		r_taaEnableHistoryClamping.GetBool()
	};
	// ---- TAA REPAIR ----
	params.motionFrameWeight = r_taaMotionFrameWeight.GetFloat();
	params.clampTakesCenter = r_taaClampCenter.GetBool();
	params.fiveHistoryTaps = r_taaHistoryTaps.GetInteger() <= 5;
	params.sharpen = r_taaSharpen.GetFloat();
	// ---- END TAA REPAIR ----
	// ---- TRACK J ( WP-J32 ): TAA sharpens the render pixel and the shrink averages part of that away, so in a scaled view
	// the strength is r_taaSharpen times the factor's number ( R_SupersampleSharpenScale: 1.9 at 1.5 an axis, 1 at 2 );
	// every other view takes r_taaSharpen itself ----
	if( R_ViewIsScaled( _viewDef ) )
	{
		params.sharpen *= R_SupersampleSharpenScale( _viewDef->superSample );
	}
	// ---- END TRACK J ----
	// Wave 5B (M6): fuse _ssrColor mips 0..3 into TAA resolve when eligible; drop cached binding sets if _ssrColor was released
	nvrhi::ITexture* ssrColorTex = ( ssrPass != NULL ) ? ssrPass->GetColor() : NULL;
	if( ssrColorTex == NULL )
	{
		taaPass->ClearSsrCache();
	}
	const bool taaWillFuseSsr = CanFuseSsrColor( globalImages->taaResolvedImage->GetTextureHandle(), _viewDef );
	const bool fusedSsr = taaPass->TemporalResolve( commandList, params, prevViewsValid, _viewDef, taaWillFuseSsr ? ssrColorTex : NULL );
	if( fusedSsr )
	{
		ssrColorPrebuiltMips = 4;
	}
	prevViewsValid = true;
	taaResolvedThisView = true;		// TRACK J ( WP-J32 ): the shrink reads _taaResolved

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();
	ResetGraphicsStateCache();
}

/*
==================
idRenderBackend::SupersampleShrink

TRACK J ( WP-J32 ): a scaled view's shrink ( SupersamplePass.h ), from TAA's output where TAA resolved this view and
from the scene's frame otherwise ( SSAA alone ). The glow mask is shrunk where the bloom's gate reads one ( a view under
the gate in which a stage wrote it ); the depth's two levels wherever the bloom serves the view and the Hi-Z exists, gated
or not, so the weapon rule and the distance tail hold under the open gate too. From here the view's bloom reads the
shrink's images ( ssBloomView ); where no stage wrote a mask the bloom clears the shrink's, as it clears the scene's
==================
*/
nvrhi::ITexture* idRenderBackend::SupersampleShrink( const viewDef_t* _viewDef )
{
	if( supersamplePass == NULL || !supersamplePass->IsValid() )
	{
		return NULL;
	}

	nvrhi::ITexture* frame = taaResolvedThisView ? globalImages->taaResolvedImage->GetTextureHandle().Get() : globalImages->currentRenderHDRImage->GetTextureHandle().Get();

	// the view's bloom, as the tonemap's block decides it
	const bool bloomView = ( bloomPass != NULL ) && BloomPass::WantedForView( _viewDef );
	uint32 flags = 0;
	if( bloomView && glowGateView && glowMaskWritten )
	{
		flags |= SUPERSAMPLE_SHRINK_MASK;
	}
	if( bloomView && R_UseHiZ() )
	{
		flags |= SUPERSAMPLE_SHRINK_DEPTH;
	}

	OPTICK_GPU_EVENT( "Render_SupersampleShrink" );
	// the shrink's own GPU timer ( the map rows' gpuSupersample ), named at its close as the tonemap's is
	renderLog.OpenMainBlock( MRB_SUPERSAMPLE );
	renderLog.OpenBlock( "Render_SupersampleShrink", colorBlue );
	const bool shrunk = supersamplePass->Shrink( commandList, _viewDef, frame, globalImages->glowMaskImage->GetTextureHandle(), globalImages->hierarchicalZbufferImage->GetTextureHandle(), flags );
	renderLog.CloseBlock();
	renderLog.CloseMainBlock( MRB_SUPERSAMPLE );
	ResetGraphicsStateCache();
	if( !shrunk )
	{
		return NULL;
	}

	if( bloomView )
	{
		ssBloomView = true;
		ssBloomMask = supersamplePass->GetMask();
		ssBloomDepth = ( flags & SUPERSAMPLE_SHRINK_DEPTH ) ? supersamplePass->GetDepth() : NULL;
	}
	return supersamplePass->GetColor();
}

/*
==================
idRenderBackend::SupersampleBlitDown

TRACK J ( WP-J32 ): the fallback where the shrink could not run. The view's frame ( TAA's output, or the scene's frame )
is copied by a plain filtered blit from its viewport in the render-size image to its place in the window in
_currentRender, which is the window's size and free at this point ( a scaled view's copies of the screen went to the
scene's copy ): the picture is whole, softer than the shrink's, and the tonemap reads it there. The bloom is left out of
the view, since its inputs are the shrink's
==================
*/
nvrhi::ITexture* idRenderBackend::SupersampleBlitDown( const viewDef_t* _viewDef )
{
	nvrhi::ITexture* frame = taaResolvedThisView ? globalImages->taaResolvedImage->GetTextureHandle().Get() : globalImages->currentRenderHDRImage->GetTextureHandle().Get();
	const nvrhi::TextureDesc& frameDesc = frame->getDesc();
	const idScreenRect& src = _viewDef->viewport;
	const idScreenRect& dst = _viewDef->windowRect;

	renderLog.OpenBlock( "Render_SupersampleBlitDown", colorBlue );
	BlitParameters blitParms;
	blitParms.sourceTexture = frame;
	blitParms.sourceBox = idVec4( src.x1 / ( float )frameDesc.width, src.y1 / ( float )frameDesc.height,
								  ( src.x2 - src.x1 + 1 ) / ( float )frameDesc.width, ( src.y2 - src.y1 + 1 ) / ( float )frameDesc.height );
	blitParms.targetFramebuffer = globalFramebuffers.postProcFBO->GetApiObject();
	blitParms.targetViewport = nvrhi::Viewport( ( float )dst.x1, ( float )( dst.x2 + 1 ), ( float )dst.y1, ( float )( dst.y2 + 1 ), 0.0f, 1.0f );
	commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
	renderLog.CloseBlock();
	ResetGraphicsStateCache();
	return globalImages->currentRenderImage->GetTextureHandle().Get();
}

idVec2 idRenderBackend::GetCurrentPixelOffset( int frameIndex ) const
{
	if( taaPass )
	{
		return taaPass->GetCurrentPixelOffset( frameIndex );
	}

	return idVec2( 0, 0 );
}

/*
==================
idRenderBackend::AoDumpView

GTAO ( 2026-12-03 ): aoDump <name> writes the ambient occlusion term of the next main view, the 8-bit image the lit passes
read at t4 ( _ao0 ), to aodump/<name>.pgm in the save path: the term value for value ( r_ssaoDebug's picture has the lights
drawn over it; this is how GTAO's term was compared with the removed SSAO's ). Copied in the frame it is asked for, read
three frames later, as ssrDump's images.
==================
*/
static bool	aoDumpArmed = false;
static char	aoDumpName[256];

CONSOLE_COMMAND_SHIP( aoDump, "writes the ambient occlusion term of the next main view ( the image the lit passes read ) to aodump/<name>.pgm in the save path, three frames later", NULL )
{
	if( args.Argc() < 2 )
	{
		common->Printf( "usage: aoDump <name>\n" );
		return;
	}
	idStr::Copynz( aoDumpName, args.Argv( 1 ), sizeof( aoDumpName ) );
	aoDumpArmed = true;
}

void idRenderBackend::AoDumpView( const viewDef_t* _viewDef )
{
	if( aoDumpFrame >= 0 && tr.frameCount - aoDumpFrame >= 3 && aoDumpStaging )
	{
		aoDumpFrame = -1;
		size_t rowPitch = 0;
		const byte* data = ( const byte* )deviceManager->GetDevice()->mapStagingTexture( aoDumpStaging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch );
		if( data == NULL )
		{
			common->Printf( "aoDump: the copy could not be mapped\n" );
		}
		else
		{
			const idStr header = va( "P5\n%i %i\n255\n", aoDumpSize[0], aoDumpSize[1] );
			idTempArray<byte> out( header.Length() + aoDumpSize[0] * aoDumpSize[1] );
			memcpy( out.Ptr(), header.c_str(), header.Length() );
			for( int y = 0; y < aoDumpSize[1]; y++ )
			{
				const byte* srcRow = data + y * rowPitch;
				byte* dstRow = out.Ptr() + header.Length() + y * aoDumpSize[0];
				if( aoDumpIsRGBA8 )
				{
					for( int x = 0; x < aoDumpSize[0]; x++ )
					{
						dstRow[x] = srcRow[x * 4 + 3];
					}
				}
				else
				{
					memcpy( dstRow, srcRow, aoDumpSize[0] );
				}
			}
			deviceManager->GetDevice()->unmapStagingTexture( aoDumpStaging );
			const idStr path = va( "aodump/%s.pgm", aoDumpName );
			fileSystem->WriteFile( path.c_str(), out.Ptr(), out.Size(), "fs_savepath" );
			common->Printf( "aoDump: wrote %s ( %i x %i )\n", path.c_str(), aoDumpSize[0], aoDumpSize[1] );
		}
		aoDumpStaging = nullptr;
	}

	if( !aoDumpArmed || aoDumpFrame >= 0 || !_viewDef->isMainView || !_viewDef->viewEntitys || _viewDef->is2Dgui )
	{
		return;
	}
	aoDumpArmed = false;

	nvrhi::ITexture* term = globalImages->ambientOcclusionImage[0]->GetTextureHandle();
	const nvrhi::TextureDesc& termDesc = term->getDesc();
	if( termDesc.format != nvrhi::Format::R8_UNORM && termDesc.format != nvrhi::Format::RGBA8_UNORM )
	{
		common->Printf( "aoDump: the term is not an 8-bit image; nothing dumped\n" );
		return;
	}
	aoDumpIsRGBA8 = ( termDesc.format == nvrhi::Format::RGBA8_UNORM );
	nvrhi::TextureDesc desc;
	desc.dimension = nvrhi::TextureDimension::Texture2D;
	desc.width = termDesc.width;
	desc.height = termDesc.height;
	desc.mipLevels = 1;
	desc.format = termDesc.format;
	desc.debugName = "_aoDumpStaging";
	desc.initialState = nvrhi::ResourceStates::CopyDest;
	desc.keepInitialState = true;
	aoDumpStaging = deviceManager->GetDevice()->createStagingTexture( desc, nvrhi::CpuAccessMode::Read );
	if( !aoDumpStaging )
	{
		return;
	}
	commandList->copyTexture( aoDumpStaging, nvrhi::TextureSlice().setWidth( termDesc.width ).setHeight( termDesc.height ), term,
							  nvrhi::TextureSlice().setWidth( termDesc.width ).setHeight( termDesc.height ) );
	aoDumpSize[0] = termDesc.width;
	aoDumpSize[1] = termDesc.height;
	aoDumpFrame = tr.frameCount;
	ResetGraphicsStateCache();
}

/*
==================
R_GtaoExclusion

GTAO ( 2026-12-03 ): how a surface is left out of GTAO: bit 0 it receives no occlusion, bit 1 it casts none. By its
material's keywords ( aoNoReceive, aoNoCast ), and for the view weapon and hands by r_gtaoWeapon. Only what the prepass
drew can be marked: a translucent surface has no depth of its own
==================
*/
static int R_GtaoExclusion( const drawSurf_t* surf, const int weapon )
{
	const idMaterial* material = surf->material;
	if( material == NULL || material->Coverage() == MC_TRANSLUCENT )
	{
		return 0;
	}
	int bits = 0;
	if( material->TestMaterialFlag( MF_AO_NORECEIVE ) )
	{
		bits |= 1;
	}
	if( material->TestMaterialFlag( MF_AO_NOCAST ) )
	{
		bits |= 2;
	}
	if( surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f )
	{
		bits |= weapon;
	}
	return bits;
}

/*
==================
idRenderBackend::DrawGtaoMask

GTAO ( 2026-12-03 ): _gtaoMask for this view: red where a pixel's surface receives no occlusion, green where it casts
none. The excluded surfaces are drawn again, depth-equal against the prepass, so each marks exactly its own visible
pixels. A view that excludes nothing ( every view, until a material or r_gtaoWeapon says otherwise ) draws nothing and
returns false: the pass then binds no mask and its shaders never read one.
==================
*/
bool idRenderBackend::DrawGtaoMask( const viewDef_t* _viewDef )
{
	const int weapon = idMath::ClampInt( 0, 3, r_gtaoWeapon.GetInteger() );
	drawSurf_t** drawSurfs = ( drawSurf_t** )&_viewDef->drawSurfs[0];
	int first = -1;
	for( int surfNum = 0; surfNum < _viewDef->numDrawSurfs; surfNum++ )
	{
		if( R_GtaoExclusion( drawSurfs[surfNum], weapon ) != 0 )
		{
			first = surfNum;
			break;
		}
	}
	if( first < 0 )
	{
		return false;
	}

	renderLog.OpenBlock( "Render_GtaoMask", colorBlue );
	Framebuffer* previousFramebuffer = Framebuffer::GetActiveFramebuffer();

	globalFramebuffers.gtaoMaskFBO->Bind();
	commandList->clearTextureFloat( globalImages->gtaoMaskImage->GetTextureHandle(), nvrhi::AllSubresources, nvrhi::Color( 0.f ) );
	ResetGraphicsStateCache();

	// depth-equal, no depth write, both faces: what is hidden fails the test
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL | GLS_CULL_TWOSIDED );
	RB_SetVertexColorParms( SVC_IGNORE );

	GL_SelectTexture( 0 );
	globalImages->whiteImage->Bind();
	currentSpace = NULL;

	for( int surfNum = first; surfNum < _viewDef->numDrawSurfs; surfNum++ )
	{
		const drawSurf_t* surf = drawSurfs[surfNum];
		const int bits = R_GtaoExclusion( surf, weapon );
		if( bits == 0 )
		{
			continue;
		}

		if( surf->space != currentSpace )
		{
			RB_SetMVP( surf->space->mvp );
			currentSpace = surf->space;
		}

		GL_Color( ( bits & 1 ) ? 1.0f : 0.0f, ( bits & 2 ) ? 1.0f : 0.0f, 0.0f, 1.0f );

		// a colour alone would do, but there is no skinned colour-only program ( as DrawMotionVectorMask )
		const bool useWind = !R_SurfaceIsWounded( surf ) && !surf->jointCache && r_windSway.GetBool() && surf->material->HasWindSway();
		RB_SetWindSwayParms( surf, useWind ? surf->material : NULL );
		if( surf->jointCache )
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

		DrawElementsWithCounters( surf );
	}

	renderProgManager.Unbind();
	if( previousFramebuffer != NULL )
	{
		previousFramebuffer->Bind();
	}
	else
	{
		Framebuffer::Unbind();
	}
	GL_State( GLS_DEFAULT );
	currentSpace = NULL;
	renderLog.CloseBlock();
	return true;
}

/*
==================
idRenderBackend::DrawGtao

GTAO ( 2026-12-03, Passes/GtaoPass.h ): the view's ambient occlusion into _ao0, in the place and for the views of the SSAO
it replaced and under its timer ( MRB_SSAO_PASS: the HUD's SSAO row and the map rows' gpuSSAO ). The back end
gives the pass what only it holds: last frame's matrix. A pixel's view position ( right, up, forward ) goes to this
frame's eye space ( forward is -z ), to the render world by the inverse of the view matrix, and to last frame's clip by
last frame's unjittered MVP with the render origin's move folded in, as the motion vectors take it ( DrawMotionVectors ).
Only the main view has such a matrix, and not across a camera cut ( viewHistoryCut ).
==================
*/
void idRenderBackend::DrawGtao( const viewDef_t* _viewDef )
{
	if( !r_useSSAO.GetBool() || gtaoPass == NULL || !gtaoPass->IsValid() )
	{
		return;
	}

	if( !_viewDef->viewEntitys || _viewDef->is2Dgui )
	{
		// 3D views only
		return;
	}

	// skipped in subviews, as SSAO
	if( _viewDef->isSubview )
	{
		return;
	}

	if( _viewDef->renderView.rdflags & ( RDF_NOAMBIENT | RDF_IRRADIANCE ) )
	{
		return;
	}

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "Render_GTAO" );
	R_BakeCountScreenPass( _viewDef, BAKE_PASS_GTAO );		// TRACK J ( bake prep, step 5 )

	renderLog.OpenMainBlock( MRB_SSAO_PASS );
	renderLog.OpenBlock( "Render_GTAO", colorBlue );

	if( r_gtaoBentNormal.GetBool() && !gtaoPass->BentNormalSupported() )
	{
		r_gtaoBentNormal.SetBool( false );
	}
	const bool wantBent = r_gtaoBentNormal.GetBool() && gtaoPass->BentNormalSupported();
	const nvrhi::Format wantFormat = wantBent ? nvrhi::Format::RGBA8_UNORM : nvrhi::Format::R8_UNORM;
	nvrhi::ITexture* aoTex = globalImages->ambientOcclusionImage[0]->GetTextureHandle();
	if( aoTex == nullptr || aoTex->getDesc().format != wantFormat )
	{
		R_ForgetBoundImage( globalImages->ambientOcclusionImage[0] );
		globalImages->ambientOcclusionImage[0]->Reload( true, commandList );
		DropBindingSets();
	}

	gtaoFrame_t frame;
	memset( &frame, 0, sizeof( frame ) );
	frame.bentNormal = wantBent;
	frame.depth = globalImages->currentDepthImage->GetTextureHandle();
	frame.normals = globalImages->gbufferNormalsRoughnessImage->GetTextureHandle();
	frame.noise = globalImages->blueNoiseImage256->GetTextureHandle();
	frame.mask = DrawGtaoMask( _viewDef ) ? globalImages->gtaoMaskImage->GetTextureHandle() : NULL;
	frame.dest = globalImages->ambientOcclusionImage[0]->GetTextureHandle();
	frame.noiseMoves = R_ShadowFilterRotates( _viewDef );		// where TAA averages the frames, as the shadow filter's rotation
	frame.frameIndex = tr.frameCount;

	const int historyIndex = ( _viewDef->renderView.viewEyeBuffer == 1 ) ? 1 : 0;
	frame.mainView = _viewDef->isMainView && historyIndex == 0;
	frame.historyUsable = frame.mainView && !viewHistoryCut;
	if( frame.historyUsable )
	{
		idRenderMatrix viewMatrix;
		idRenderMatrix::Transpose( *( idRenderMatrix* ) _viewDef->worldSpace.modelViewMatrix, viewMatrix );
		idRenderMatrix inverseView;
		if( idRenderMatrix::Inverse( viewMatrix, inverseView ) )
		{
			const idVec3d d = _viewDef->renderOrigin - prevRenderOrigin[historyIndex];
			idRenderMatrix translation;
			translation.Identity();
			translation[0][3] = float( d.x );
			translation[1][3] = float( d.y );
			translation[2][3] = float( d.z );
			idRenderMatrix prevTranslatedMvp;
			idRenderMatrix::Multiply( prevJitteredMVP[historyIndex], translation, prevTranslatedMvp );
			idRenderMatrix reproject;
			idRenderMatrix::Multiply( prevTranslatedMvp, inverseView, reproject );
			for( int r = 0; r < 4; r++ )
			{
				frame.reproject[r][0] = reproject[r][0];
				frame.reproject[r][1] = reproject[r][1];
				frame.reproject[r][2] = -reproject[r][2];		// forward is the eye's -z
				frame.reproject[r][3] = reproject[r][3];
			}
			const float vw = ( float )( _viewDef->viewport.x2 - _viewDef->viewport.x1 + 1 );
			const float vh = ( float )( _viewDef->viewport.y2 - _viewDef->viewport.y1 + 1 );
			const float p8 = _viewDef->projectionMatrix[2 * 4 + 0];
			const float p9 = _viewDef->projectionMatrix[2 * 4 + 1];
			frame.jitterDelta[0] = prevJitterShiftPx[historyIndex].x - ( -0.5f * vw * p8 );
			frame.jitterDelta[1] = prevJitterShiftPx[historyIndex].y - ( 0.5f * vh * p9 );
		}
		else
		{
			frame.historyUsable = false;
		}
	}

	// a view the pass cannot draw ( too small, an image not made ) keeps a clear term
	if( gtaoPass->Render( commandList, _viewDef, frame ) )
	{
		gtaoBentNormalForView = wantBent;
	}
	else
	{
		// gtaoBentNormalForView is turned off below, so shaders read .r as AO; clear to 1.0 in all channels
		commandList->clearTextureFloat( globalImages->ambientOcclusionImage[0]->GetTextureHandle(), nvrhi::AllSubresources, nvrhi::Color( 1.0f ) );
		gtaoBentNormalForView = false;
	}

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();
	ResetGraphicsStateCache();
}

/*
==================
idRenderBackend::MsaaView

TRACK J ( WP-J17 ): true for the view that draws into MSAA's targets: the game's main view, 3D, in the Doom 3 render mode, at
factor 1 ( MSAA and supersampling never run together ), while the targets exist ( a count above 1 at r_antiAliasing 3 or 4 ).
Subviews ( mirrors, portals, remote cameras, the x-ray view ), the portal sky's view, captures ( probe and light-grid bakes,
envshots ), GUI views and views without ambient draw single-sampled as before; an in-place subview's picture is seeded into
the multisampled colour ( DrawViewInternal )
==================
*/
bool idRenderBackend::MsaaView( const viewDef_t* _viewDef ) const
{
	return globalFramebuffers.msaaFBO != NULL && globalFramebuffers.msaaSamples > 1
		   && _viewDef->viewEntitys != NULL && !_viewDef->is2Dgui && _viewDef->isMainView && !_viewDef->isSubview
		   && _viewDef->targetRender == NULL && !( _viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_NOAMBIENT ) )
		   && !R_ViewIsScaled( _viewDef ) && r_renderMode.GetInteger() == RENDERMODE_DOOM;
}

// TRACK J ( WP-J17 ): the push constants of msaa_resolve.ps.hlsl ( the copy is given them too, unread )
struct msaaResolveConstants_t
{
	float		toneExposure;			// the tonemap's exposure over its adapted luminance
	float		whitePointInvSquared;
	float		maxRadiance;
	float		weightMode;				// r_msaaResolve
	float		weightExposure;			// the tonemap's exposure scale ( mode 1 )
	float		pad[3];
	int			glowRect[4];			// Wave 5B (M7): inclusive [x1, y1, x2, y2] of emitting stages in top-down pixels
};
compile_time_assert( sizeof( msaaResolveConstants_t ) == 48 );

// TRACK J ( WP-J17 ): the index of a count in the shader and pipeline tables
static int R_MsaaCountIndex( const int samples )
{
	return ( samples >= 8 ) ? 2 : ( samples >= 4 ) ? 1 : 0;
}

/*
==================
idRenderBackend::MsaaFindShaders

TRACK J ( WP-J17 ): the colour resolve's and the reflection copy's shaders and their binding layout, found once ( their
pipelines are made per framebuffer ); false where one is missing, and the view then draws single-sampled
==================
*/
bool idRenderBackend::MsaaFindShaders()
{
	if( msaaShadersFound )
	{
		return msaaResolveLayout != NULL;
	}
	msaaShadersFound = true;

	static const char* counts[3] = { "2", "4", "8" };
	const idList<shaderMacro_t> noMacros;
	msaaResolveVS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/msaa_resolve", SHADER_STAGE_VERTEX, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	bool found = msaaResolveVS != NULL;
	bool depthFound = msaaResolveVS != NULL;
	for( int c = 0; c < 3; c++ )
	{
		for( int i = 0; i < 2; i++ )
		{
			const idList<shaderMacro_t> macros = { { "SAMPLE_COUNT", counts[c] }, { "RESOLVE_GLOW", i ? "1" : "0" } };
			msaaResolvePS[c][i] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/msaa_resolve", SHADER_STAGE_FRAGMENT, va( "_%s_%d", counts[c], i ), macros, true, LAYOUT_DRAW_VERT ) );
			const idList<shaderMacro_t> copyMacros = { { "SAMPLE_COUNT", counts[c] }, { "COPY_MEAN", i ? "1" : "0" } };
			msaaCopyPS[c][i] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/msaa_copy", SHADER_STAGE_FRAGMENT, va( "_%s_%d", counts[c], i ), copyMacros, true, LAYOUT_DRAW_VERT ) );
			found = found && msaaResolvePS[c][i] != NULL && msaaCopyPS[c][i] != NULL;
		}
		const idList<shaderMacro_t> depthResolveMacros = { { "SAMPLE_COUNT", counts[c] } };
		msaaDepthResolvePS[c] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/msaa_depth_resolve", SHADER_STAGE_FRAGMENT, va( "_%s", counts[c] ), depthResolveMacros, true, LAYOUT_DRAW_VERT ) );
		depthFound = depthFound && msaaDepthResolvePS[c] != NULL;
	}
	if( !found )
	{
		common->Warning( "MSAA: a resolve's shader is missing from the blobs; the main view draws single-sampled" );
		return false;
	}

	// both draw with it: the copy reads the colour alone and is given the constants all the same
	nvrhi::BindingLayoutDesc colorLayout;
	colorLayout.visibility = nvrhi::ShaderType::Pixel;
	colorLayout.bindings =
	{
		nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( msaaResolveConstants_t ) ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 1 )
	};
	msaaResolveLayout = deviceManager->GetDevice()->createBindingLayout( colorLayout );

	if( depthFound )
	{
		nvrhi::BindingLayoutDesc depthLayout;
		depthLayout.visibility = nvrhi::ShaderType::Pixel;
		depthLayout.bindings =
		{
			nvrhi::BindingLayoutItem::Texture_SRV( 0 )
		};
		msaaDepthResolveLayout = deviceManager->GetDevice()->createBindingLayout( depthLayout );
	}
	else
	{
		common->Warning( "MSAA: depth resolve shader is missing from the blobs; Pass-2 depth prepass takes its place" );
	}

	return msaaResolveLayout != NULL;
}

// one triangle over the view's rectangle into a framebuffer, with a resolve's shaders; the pipeline is made at its first use.
// Where the device does not make it, failed is set and it is not asked for again until the caches are cleared
// ( MsaaClearCaches ); the caller's plain resolve then takes its place, said once for each such failure
static nvrhi::GraphicsPipelineHandle R_MsaaResolvePipeline( nvrhi::GraphicsPipelineHandle& pipeline, bool& failed, nvrhi::IShader* vs, nvrhi::IShader* ps,
		nvrhi::IBindingLayout* layout, Framebuffer* target, const char* what )
{
	if( !pipeline && !failed )
	{
		nvrhi::GraphicsPipelineDesc desc;
		desc.bindingLayouts = { layout };
		desc.VS = vs;
		desc.PS = ps;
		desc.primType = nvrhi::PrimitiveType::TriangleList;
		desc.renderState.rasterState.setCullNone();
		desc.renderState.rasterState.enableScissor();
		desc.renderState.depthStencilState.depthTestEnable = false;
		desc.renderState.depthStencilState.depthWriteEnable = false;
		desc.renderState.depthStencilState.stencilEnable = false;
		for( auto& blendTarget : desc.renderState.blendState.targets )
		{
			blendTarget.disableBlend();
		}
		pipeline = R_CreateGraphicsPipelineTimed( deviceManager->GetDevice(), desc, target->GetApiObject() );
		if( !pipeline )
		{
			failed = true;
			common->Warning( "MSAA: the %s's pipeline could not be made; a plain resolve takes its place", what );
		}
	}
	return pipeline;
}

static void R_MsaaResolveDraw( nvrhi::ICommandList* commandList, nvrhi::IGraphicsPipeline* pipeline, Framebuffer* target, nvrhi::IBindingSet* bindings,
							   const viewDef_t* viewDef, const void* constants, const size_t constantsSize, const idScreenRect* scissorRect = NULL )
{
	const nvrhi::Viewport viewport( ( float )viewDef->viewport.x1, ( float )( viewDef->viewport.x2 + 1 ), ( float )viewDef->viewport.y1, ( float )( viewDef->viewport.y2 + 1 ), 0.0f, 1.0f );
	nvrhi::GraphicsState state;
	state.indexBuffer = {};					// the fork leaves this one member uninitialized
	state.pipeline = pipeline;
	state.framebuffer = target->GetApiObject();
	state.bindings = { bindings };
	state.viewport.addViewport( viewport );
	const nvrhi::Rect scissor = ( scissorRect != NULL && !scissorRect->IsEmpty() )
								? nvrhi::Rect( Max( ( int )viewDef->viewport.x1, ( int )scissorRect->x1 ),
											   Min( ( int )viewDef->viewport.x2 + 1, ( int )scissorRect->x2 + 1 ),
											   Max( ( int )viewDef->viewport.y1, ( int )scissorRect->y1 ),
											   Min( ( int )viewDef->viewport.y2 + 1, ( int )scissorRect->y2 + 1 ) )
								: nvrhi::Rect( viewport );
	state.viewport.addScissorRect( scissor );
	commandList->setGraphicsState( state );
	commandList->setPushConstants( constants, constantsSize );
	nvrhi::DrawArguments args;
	args.instanceCount = 1;
	args.vertexCount = 3;
	commandList->draw( args );
}

/*
==================
idRenderBackend::MsaaCopyColor

TRACK J ( WP-J17 ): a multisampled main view's copy of the screen for its reflection stages, where every other view blits
_currentRenderHDR into _currentRender ( DrawViewInternal, behind the lit passes ): the multisampled colour drawn so far, one
sample a pixel, into the copy's target ( _currentRender ): r_msaaCopy 1 ( the default ) the samples' plain mean, 0 sample 0,
2 the graphics API's resolve. The reflections so read the frame they are drawn in, as without MSAA ( phase A read the frame
before: a lag of one frame in motion, and a stale picture where no reflection was drawn for a while )
==================
*/
void idRenderBackend::MsaaCopyColor( const viewDef_t* _viewDef, Framebuffer* target )
{
	const int c = R_MsaaCountIndex( globalFramebuffers.msaaSamples );
	const int mean = ( r_msaaCopy.GetInteger() == 1 ) ? 1 : 0;
	if( msaaCopyTarget != target )
	{
		// made for another framebuffer ( the list was made again since )
		for( int i = 0; i < 3; i++ )
		{
			msaaCopyPipeline[i][0] = nullptr;
			msaaCopyPipeline[i][1] = nullptr;
			msaaCopyPipelineFailed[i][0] = false;
			msaaCopyPipelineFailed[i][1] = false;
		}
		msaaCopyTarget = target;
	}
	nvrhi::IGraphicsPipeline* pipeline = ( r_msaaCopy.GetInteger() == 2 ) ? NULL : R_MsaaResolvePipeline( msaaCopyPipeline[c][mean], msaaCopyPipelineFailed[c][mean], msaaResolveVS, msaaCopyPS[c][mean], msaaResolveLayout, target, "reflection copy" );
	if( pipeline != NULL )
	{
		msaaResolveConstants_t constants;
		memset( &constants, 0, sizeof( constants ) );
		nvrhi::BindingSetDesc bindingSetDesc;
		bindingSetDesc.bindings =
		{
			nvrhi::BindingSetItem::PushConstants( 0, sizeof( msaaResolveConstants_t ) ),
			nvrhi::BindingSetItem::Texture_SRV( 0, globalFramebuffers.msaaColor ),
			nvrhi::BindingSetItem::Texture_SRV( 1, globalFramebuffers.msaaColor )		// not read
		};
		nvrhi::BindingSetHandle bindings = bindingCache.GetOrCreateBindingSet( bindingSetDesc, msaaResolveLayout );
		R_MsaaResolveDraw( commandList, pipeline, target, bindings, _viewDef, &constants, sizeof( constants ), rb_refractCaptureRectValid ? &rb_refractCaptureRect : NULL );
		if( concurrencyStats )
		{
			pc.passDraws[currentPass]++;
		}
	}
	else
	{
		// no pipeline: a box resolve ( _currentRender has _currentRenderHDR's format )
		commandList->resolveTexture( target->GetApiObject()->getDesc().colorAttachments[0].texture, nvrhi::AllSubresources, globalFramebuffers.msaaColor, nvrhi::AllSubresources );
	}
	globalFramebuffers.msaaFBO->Bind();
	ResetGraphicsStateCache();
}

/*
==================
idRenderBackend::MsaaResolveColor

TRACK J ( WP-J17 ): the end of a multisampled main view's multisampled part, behind its fog lights and before its post
process: the colour into _currentRenderHDR matched to the tone curve ( msaa_resolve.ps.hlsl; r_msaaResolve picks another
weight for comparison ), and the glow mask, where the stage loops wrote one, into _glowMask keeping each pixel's brightest
sample whole. _hdr is bound behind it: everything after draws single-sampled, the weapon's mask for the motion vectors
too, against the single-sampled prepass's depth, as in every other view. Timed as MRB_MSAA_RESOLVE
==================
*/
bool idRenderBackend::CanFuseSsrColor( nvrhi::ITexture* frame, const viewDef_t* _viewDef ) const
{
	return !ssrColorCapturedPreTrans && r_ssrFuseResolve.GetBool() && ssrWantColorChain && ssrPass != NULL
		   && ssrPass->ReduceFusedEnabled() && !ssrPass->Sleeping()
		   && SsrWantsWholeColorChain( _viewDef )
		   && !r_ssrTestScrub.GetBool() && !r_ssrTestColorOwed.GetBool()
		   && ssrPass->CanFuseColor( frame, _viewDef->viewport );
}

void idRenderBackend::MsaaResolveColor( const viewDef_t* _viewDef )
{
	msaaActive = false;

	const int c = R_MsaaCountIndex( globalFramebuffers.msaaSamples );
	const int glow = ( glowMaskWritten && globalFramebuffers.msaaGlowMask != NULL && globalFramebuffers.msaaResolveFBO[1] != NULL ) ? 1 : 0;

	ToneMappingParameters toneParms;
	msaaResolveConstants_t constants;
	memset( &constants, 0, sizeof( constants ) );
	constants.weightExposure = R_ViewExposureScale( _viewDef );
	constants.toneExposure = constants.weightExposure / TONEMAP_ADAPTED_LUMINANCE;
	constants.whitePointInvSquared = 1.0f / ( toneParms.whitePoint * toneParms.whitePoint );
	constants.maxRadiance = Max( r_taaMaxRadiance.GetFloat(), 1.0f );
	int resolveMode = idMath::ClampInt( 0, 2, r_msaaResolve.GetInteger() );
	if( resolveMode == 2 && r_tonemapCurve.GetInteger() != 0 )
	{
		// Mode 2 hardcodes inverse Reinhard + Narkowicz ACES; use curve-agnostic Karis weighting for filmic curves.
		resolveMode = 1;
	}
	constants.weightMode = ( float )resolveMode;
	if( glow && r_glowRectOptimize.GetBool() && !glowMaskRect.IsEmpty() )
	{
		constants.glowRect[0] = glowMaskRect.x1;
		constants.glowRect[1] = glowMaskRect.y1;
		constants.glowRect[2] = glowMaskRect.x2;
		constants.glowRect[3] = glowMaskRect.y2;
	}
	else
	{
		constants.glowRect[0] = 0;
		constants.glowRect[1] = 0;
		constants.glowRect[2] = 0x3fffffff;
		constants.glowRect[3] = 0x3fffffff;
	}

	Framebuffer* target = globalFramebuffers.msaaResolveFBO[glow];

	nvrhi::IGraphicsPipeline* pipeline = ( target != NULL ) ? R_MsaaResolvePipeline( msaaResolvePipeline[c][glow], msaaResolvePipelineFailed[c][glow], msaaResolveVS, msaaResolvePS[c][glow], msaaResolveLayout, target, "colour resolve" ) : NULL;
	if( pipeline != NULL )
	{
		nvrhi::BindingSetDesc bindingSetDesc;
		bindingSetDesc.bindings =
		{
			nvrhi::BindingSetItem::PushConstants( 0, sizeof( msaaResolveConstants_t ) ),
			nvrhi::BindingSetItem::Texture_SRV( 0, globalFramebuffers.msaaColor ),
			nvrhi::BindingSetItem::Texture_SRV( 1, glow ? globalFramebuffers.msaaGlowMask : globalFramebuffers.msaaColor )		// not read without the glow
		};
		nvrhi::BindingSetHandle bindings = bindingCache.GetOrCreateBindingSet( bindingSetDesc, msaaResolveLayout );
		R_MsaaResolveDraw( commandList, pipeline, target, bindings, _viewDef, &constants, sizeof( constants ) );
		if( glow != 0 )
		{
			// WP-EMISSIVE (P1-4): single-sampled _glowMask was written across the view only when glow == 1
			glowMaskCleared = true;
		}
		if( concurrencyStats )
		{
			pc.passDraws[currentPass]++;
		}
	}
	else
	{
		// no pipeline ( said by R_MsaaResolvePipeline where it failed ) or no target: a box resolve, so the picture is whole
		static bool warned = false;
		if( target == NULL && !warned )
		{
			warned = true;
			common->Warning( "MSAA: the colour resolve's framebuffer is missing; a plain resolve takes its place" );
		}
		commandList->resolveTexture( globalImages->currentRenderHDRImage->GetTextureHandle(), nvrhi::AllSubresources, globalFramebuffers.msaaColor, nvrhi::AllSubresources );
		if( glowMaskWritten && globalFramebuffers.msaaGlowMask != NULL )
		{
			commandList->resolveTexture( globalImages->glowMaskImage->GetTextureHandle(), nvrhi::AllSubresources, globalFramebuffers.msaaGlowMask, nvrhi::AllSubresources );
			glowMaskCleared = true;
		}
	}

	globalFramebuffers.hdrFBO->Bind();
	ResetGraphicsStateCache();
}

/*
==================
idRenderBackend::MsaaResolveDepth

Track B.1a: resolves single-sampled _currentDepth (via globalFramebuffers.hdrDepthFBO) from multisampled
_msaaDepth using conservative farthest depth (min under reversed-Z) when G-buffer and motion vectors are
not needed, replacing the single-sampled Pass-2 FillDepthBufferFast. Timed as MRB_FILL_DEPTH_BUFFER.
==================
*/
bool idRenderBackend::MsaaResolveDepth( const viewDef_t* _viewDef )
{
	Framebuffer* target = globalFramebuffers.hdrDepthFBO;
	if( _viewDef == NULL || target == NULL || globalFramebuffers.msaaDepth == NULL
			|| msaaResolveVS == nullptr || msaaDepthResolveLayout == nullptr )
	{
		return false;
	}
	if( _viewDef->viewport.x2 < _viewDef->viewport.x1 || _viewDef->viewport.y2 < _viewDef->viewport.y1 )
	{
		return false;
	}
	const int c = R_MsaaCountIndex( globalFramebuffers.msaaSamples );
	if( msaaDepthResolvePS[c] == nullptr )
	{
		return false;
	}
	if( msaaDepthResolveTarget != target )
	{
		for( int i = 0; i < 3; i++ )
		{
			msaaDepthResolvePipeline[i] = nullptr;
			msaaDepthResolvePipelineFailed[i] = false;
		}
		msaaDepthResolveTarget = target;
	}
	if( !msaaDepthResolvePipeline[c] && !msaaDepthResolvePipelineFailed[c] )
	{
		nvrhi::GraphicsPipelineDesc desc;
		desc.bindingLayouts = { msaaDepthResolveLayout };
		desc.VS = msaaResolveVS;
		desc.PS = msaaDepthResolvePS[c];
		desc.primType = nvrhi::PrimitiveType::TriangleList;
		desc.renderState.rasterState.setCullNone();
		desc.renderState.rasterState.enableScissor();
		desc.renderState.depthStencilState.depthTestEnable = true;
		desc.renderState.depthStencilState.depthWriteEnable = true;
		desc.renderState.depthStencilState.depthFunc = nvrhi::ComparisonFunc::Always;
		desc.renderState.depthStencilState.stencilEnable = false;
		msaaDepthResolvePipeline[c] = R_CreateGraphicsPipelineTimed( deviceManager->GetDevice(), desc, target->GetApiObject() );
		if( !msaaDepthResolvePipeline[c] )
		{
			msaaDepthResolvePipelineFailed[c] = true;
			common->Warning( "MSAA: the depth resolve's pipeline could not be made; Pass-2 depth prepass takes its place" );
		}
	}
	if( !msaaDepthResolvePipeline[c] )
	{
		return false;
	}

	nvrhi::BindingSetDesc bindingSetDesc;
	bindingSetDesc.bindings =
	{
		nvrhi::BindingSetItem::Texture_SRV( 0, globalFramebuffers.msaaDepth )
	};
	nvrhi::BindingSetHandle bindings = bindingCache.GetOrCreateBindingSet( bindingSetDesc, msaaDepthResolveLayout );
	if( !bindings )
	{
		return false;
	}

	OPTICK_GPU_EVENT( "Render_MsaaDepthResolve" );
	renderLog.OpenMainBlock( MRB_FILL_DEPTH_BUFFER );
	renderLog.OpenBlock( "Render_MsaaDepthResolve", colorBlue );

	const nvrhi::Viewport viewport( ( float )_viewDef->viewport.x1, ( float )( _viewDef->viewport.x2 + 1 ),
									( float )_viewDef->viewport.y1, ( float )( _viewDef->viewport.y2 + 1 ), 0.0f, 1.0f );
	nvrhi::GraphicsState state;
	state.indexBuffer = {};					// the fork leaves this one member uninitialized
	state.pipeline = msaaDepthResolvePipeline[c];
	state.framebuffer = target->GetApiObject();
	state.bindings = { bindings };
	state.viewport.addViewport( viewport );
	state.viewport.addScissorRect( nvrhi::Rect( viewport ) );
	commandList->setGraphicsState( state );
	nvrhi::DrawArguments args;
	args.instanceCount = 1;
	args.vertexCount = 3;
	commandList->draw( args );
	if( concurrencyStats )
	{
		pc.passDraws[currentPass]++;
	}

	renderLog.CloseBlock();
	renderLog.CloseMainBlock( MRB_FILL_DEPTH_BUFFER );

	globalFramebuffers.hdrFBO->Bind();
	ResetGraphicsStateCache();
	ResetViewportAndScissorToDefaultCamera( _viewDef );
	return true;
}

/*
==================
idRenderBackend::BuildHierarchicalDepth

The Hi-Z pyramid from _currentDepth, right behind the view's prepass ( TRACK J, WP-J17: a function of its own since phase A;
a multisampled main view builds it from its single-sampled prepass, as every other view )
==================
*/
void idRenderBackend::BuildHierarchicalDepth()
{
	OPTICK_GPU_EVENT( "Render_HiZ" );
	renderLog.OpenMainBlock( MRB_FILL_HIZ_BUFFER );
	renderLog.OpenBlock( "Render_HiZ" );

	const bool fastHiZ = r_hiZFastDispatch.GetBool();
	if( !fastHiZ || !hiZCleared )
	{
		// cleared to the far plane; the mip reduction keeps the farthest depth ( MODE_MAX, or
		// MODE_MIN under reversed-Z, picked in the BUILTIN_MIPMAPGEN_CS table entry )
		commandList->clearTextureFloat( globalImages->hierarchicalZbufferImage->GetTextureHandle(), nvrhi::AllSubresources, nvrhi::Color( DEPTH_CONVENTION_CLEAR ) );
		if( fastHiZ )
		{
			hiZCleared = true;
		}
	}

	commonPasses.BlitTexture(
		commandList,
		globalFramebuffers.csDepthFBO[0]->GetApiObject(),
		globalImages->currentDepthImage->GetTextureHandle(),
		&bindingCache );

	int maxLOD = MAX_HIERARCHICAL_ZBUFFERS;
	if( fastHiZ )
	{
		maxLOD = 0;
		if( hiZForceAllMips || r_showDepth.GetInteger() != 0 )
		{
			maxLOD = MAX_HIERARCHICAL_ZBUFFERS;
		}
		else if( viewDef != NULL )
		{
			const bool fogViewEligible = viewDef->isMainView && viewDef->viewEntitys
										 && !( viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_NOAMBIENT | RDF_NOFOG ) );
			if( !R_ViewIsScaled( viewDef ) && fogViewEligible && volumetricFogPass != NULL
					&& BloomPass::FogGlowWantedForView( viewDef ) && volumetricFogPass->HasMedium( viewDef ) )
			{
				maxLOD = Max( maxLOD, 2 );
			}
			if( R_ViewIsScaled( viewDef ) && bloomPass != NULL && BloomPass::WantedForView( viewDef ) )
			{
				const int srcW = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
				const int srcH = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;
				const int dstW = viewDef->windowRect.x2 - viewDef->windowRect.x1 + 1;
				const int dstH = viewDef->windowRect.y2 - viewDef->windowRect.y1 + 1;
				if( srcW == 2 * dstW && srcH == 2 * dstH )
				{
					maxLOD = Max( maxLOD, 3 );
				}
			}
		}
	}

	if( maxLOD > 0 )
	{
		hiZGenPass->Dispatch( commandList, maxLOD );
	}

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();
	ResetGraphicsStateCache();
}

/*
==================
idRenderBackend::MotionBlur

Experimental feature
Dead ( compiled out, its call in DrawView is commented out ); reviving it needs DrawMotionVectors' T( d ) and main-view handling
==================
*/
void idRenderBackend::MotionBlur()
{
#if 0
	if( !viewDef->viewEntitys )
	{
		// 3D views only
		return;
	}
	if( r_motionBlur.GetInteger() <= 0 )
	{
		return;
	}
	if( viewDef->isSubview )
	{
		return;
	}

	// clear the alpha buffer and draw only the hands + weapon into it so
	// we can avoid blurring them
	GL_State( GLS_COLORMASK | GLS_DEPTHMASK );

	GL_Color( 0, 0, 0, 0 );
	GL_SelectTexture( 0 );
	globalImages->blackImage->Bind();
	currentSpace = NULL;

	drawSurf_t** drawSurfs = ( drawSurf_t** )&viewDef->drawSurfs[0];
	for( int surfNum = 0; surfNum < viewDef->numDrawSurfs; surfNum++ )
	{
		const drawSurf_t* surf = drawSurfs[ surfNum ];

		if( !surf->space->weaponDepthHack && !( surf->space->skipMotionBlur && !R_ClothHasObjectMotionVectors( surf, viewDef ) ) && !surf->material->HasSubview() )
		{
			// Apply motion blur to this object
			continue;
		}

		const idMaterial* shader = surf->material;
		if( shader->Coverage() == MC_TRANSLUCENT )
		{
			// muzzle flash, etc
			continue;
		}

		// set mvp matrix
		if( surf->space != currentSpace )
		{
			RB_SetMVP( surf->space->mvp );
			currentSpace = surf->space;
		}

		// this could just be a color, but we don't have a skinned color-only prog
		const bool useWind = !R_SurfaceIsWounded( surf ) && !surf->jointCache && r_windSway.GetBool() && shader->HasWindSway();
		RB_SetWindSwayParms( surf, useWind ? shader : NULL );
		if( surf->jointCache )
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

		// draw it solid
		DrawElementsWithCounters( surf );
	}

	GL_State( GLS_DEPTHFUNC_ALWAYS );

	// copy off the color buffer and the depth buffer for the motion blur prog
	// we use the viewport dimensions for copying the buffers in case resolution scaling is enabled.
	const idScreenRect& viewport = viewDef->viewport;
	globalImages->currentRenderImage->CopyFramebuffer( viewport.x1, viewport.y1, viewport.GetWidth(), viewport.GetHeight() );

	// in stereo rendering, each eye needs to get a separate previous frame mvp
	int mvpIndex = ( viewDef->renderView.viewEyeBuffer == 1 ) ? 1 : 0;

	// derive the matrix to go from current pixels to previous frame pixels
	idRenderMatrix	inverseMVP;
	idRenderMatrix::Inverse( viewDef->worldSpace.mvp, inverseMVP );

	idRenderMatrix	motionMatrix;
	idRenderMatrix::Multiply( prevMVP[mvpIndex], inverseMVP, motionMatrix );

	prevMVP[mvpIndex] = viewDef->worldSpace.mvp;

	RB_SetMVP( motionMatrix );

	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_CULL_TWOSIDED );

	renderProgManager.BindShader_MotionBlur();

	// let the fragment program know how many samples we are going to use
	idVec4 samples( ( float )( 1 << r_motionBlur.GetInteger() ) );
	SetFragmentParm( RENDERPARM_OVERBRIGHT, samples.ToFloatPtr() );

	GL_SelectTexture( 0 );
	globalImages->currentRenderImage->Bind();

	GL_SelectTexture( 1 );
	globalImages->currentDepthImage->Bind();

	DrawElementsWithCounters( &unitSquareSurface );
#endif
}

/*
==================
idRenderBackend::PostProcess

==================
*/
void idRenderBackend::PostProcess( const void* data )
{
	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "PostProcess" );

	if( viewDef->renderView.rdflags & RDF_IRRADIANCE )
	{
		if( deviceManager == nullptr || deviceManager->HasAcquiredSwapChainImage() )
		{
			OPTICK_GPU_EVENT( "Blit_EnvProbePostFX" );

			// we haven't changed ldrImage so it's basically the previewsRenderLDR
			BlitParameters blitParms;
			blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
			blitParms.targetFramebuffer = deviceManager->GetCurrentFramebuffer();
			blitParms.targetViewport = nvrhi::Viewport( renderSystem->GetNativeWidth(), renderSystem->GetNativeHeight() );
			commonPasses.BlitTexture( commandList, blitParms, &bindingCache );

			blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->envprobeHDRImage->GetTextureID();
			blitParms.targetFramebuffer = deviceManager->GetCurrentFramebuffer();
			blitParms.targetViewport = nvrhi::Viewport( ENVPROBE_CAPTURE_SIZE, ENVPROBE_CAPTURE_SIZE );
			commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
			ResetGraphicsStateCache();
		}
		swapchainNeedsBlit = false;

		return;
	}

	postProcessCommand_t* cmd = ( postProcessCommand_t* )data;
	const bool coalesce = r_coalescePostBlits.GetBool();
	const bool retroActive = r_renderMode.GetInteger() > 0 && !R_ViewIsScaled( cmd->viewDef );
	bool needPostProcCopy = !coalesce || ( tr.testImage != NULL );
	if( !needPostProcCopy )
	{
		for( const emptyCommand_t* next = ( const emptyCommand_t* )cmd->next; next != NULL; next = ( const emptyCommand_t* )next->next )
		{
			if( next->commandId == RC_COPY_RENDER )
			{
				const copyRenderCommand_t* copyCmd = ( const copyRenderCommand_t* )next;
				if( copyCmd->image == globalImages->currentRenderImage || copyCmd->image == globalImages->originalCurrentRenderImage )
				{
					break;
				}
			}
			else if( next->commandId == RC_DRAW_VIEW_GUI || next->commandId == RC_DRAW_VIEW_3D )
			{
				const viewDef_t* nv = ( ( const drawSurfsCommand_t* )next )->viewDef;
				if( nv != NULL && nv->readsCurrentRender )
				{
					needPostProcCopy = true;
					break;
				}
			}
		}
	}

	if( coalesce && !retroActive && !needPostProcCopy )
	{
		return;
	}

	renderLog.OpenMainBlock( MRB_POSTPROCESS );
	renderLog.OpenBlock( "Render_PostProcessing", colorBlue );

	// TRACK J ( WP-J32 ): after a scaled view's shrink its picture is in its place in the window
	const idScreenRect& viewport = R_ViewWindowRect( cmd->viewDef );

	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS |  GLS_CULL_TWOSIDED );

	int screenWidth = renderSystem->GetWidth();
	int screenHeight = renderSystem->GetHeight();

	// set the window clipping
	GL_Viewport( 0, 0, screenWidth, screenHeight );
	GL_Scissor( 0, 0, screenWidth, screenHeight );

	// ---- TRACK J ( WP-J32 ): SMAA removed at the owner's word ( plan row 367 ): its three passes ( edge detection, blending
	// weights, neighbourhood blending ) ran here at r_antiAliasing 1. _smaaBlend stays, the owner's "Only the image":
	// the filmic pass below and the CRT pass copy the LDR picture into it and read it back ----
	// ---- END TRACK J ----

	// ---- TRACK J ( WP-J3 ): the filmic pass runs for the retro modes alone, as it did there ( it was
	// r_useFilmicPostFX.GetBool() || r_renderMode.GetInteger() > 0 ). In the Doom 3 mode the view's own tonemap draws the
	// film finish ( TonemapPass's FINISH variants at r_useFilmicPostFX 1: today's response in every view that issues this
	// command, the grain and the dither in the main view ), so ldrImage already holds the finished picture. _smaaBlend
	// only ever held the pass's input; the CRT pass fills it before it reads it ( SMAA did too: removed, WP-J32 ) ----
	// ---- END TRACK J ----
	// TRACK J ( WP-J32 ): not for a view its frame drew scaled ( in the Doom 3 mode ): the retro modes read the normals and
	// the depth at the window's pixel, and the cvar may already say the next frame's mode
	Framebuffer* retroSmaaFbo = NULL;
	if( r_renderMode.GetInteger() > 0 && !R_ViewIsScaled( cmd->viewDef ) && ( retroSmaaFbo = R_SmaaBlendFBO() ) != NULL )
	{
		OPTICK_GPU_EVENT( "Render_FilmicPostFX" );

		BlitParameters blitParms;
		blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
		blitParms.targetFramebuffer = retroSmaaFbo->GetApiObject();

		blitParms.targetViewport = nvrhi::Viewport( renderSystem->GetWidth(), renderSystem->GetHeight() );
		commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
		ResetGraphicsStateCache();

		retroSmaaFbo->Bind();

		//GL_Viewport( 0, 0, screenWidth, screenHeight );
		//GL_Scissor( 0, 0, screenWidth, screenHeight );

		if( r_renderMode.GetInteger() == RENDERMODE_CPC || r_renderMode.GetInteger() == RENDERMODE_CPC_HIGHRES )
		{
			// clear the alpha buffer and draw only the hands + weapon into it so
			// we can avoid blurring them
			renderLog.OpenBlock( "Render_HandsAlpha" );

			GL_State( GLS_COLORMASK | GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS |  GLS_CULL_TWOSIDED );
			GL_Color( 0, 0, 0, 1 );

			renderProgManager.BindShader_Color();

			currentSpace = NULL;

			// draw shader over entire screen
			RB_SetMVP( renderMatrix_identity );

			DrawElementsWithCounters( &unitSquareSurface );

			// draw the hands + weapon with alpha 0
			GL_Color( 0, 0, 0, 0 );

			drawSurf_t** drawSurfs = ( drawSurf_t** )&viewDef->drawSurfs[0];
			for( int surfNum = 0; surfNum < viewDef->numDrawSurfs; surfNum++ )
			{
				const drawSurf_t* surf = drawSurfs[ surfNum ];

				if( !surf->space->weaponDepthHack && !( surf->space->skipMotionBlur && !R_ClothHasObjectMotionVectors( surf, viewDef ) ) && !surf->material->HasSubview() )
				{
					// Apply motion blur to this object
					continue;
				}

				const idMaterial* shader = surf->material;
				if( shader->Coverage() == MC_TRANSLUCENT )
				{
					// muzzle flash, etc
					continue;
				}

				// set mvp matrix
				if( surf->space != currentSpace )
				{
					RB_SetMVP( surf->space->mvp );
					currentSpace = surf->space;
				}

				// this could just be a color, but we don't have a skinned color-only prog
				if( surf->jointCache )
				{
					renderProgManager.BindShader_TextureVertexColorSkinned();
				}
				else
				{
					renderProgManager.BindShader_TextureVertexColor();
				}

				// draw it solid
				DrawElementsWithCounters( surf );
			}

			renderLog.CloseBlock();
		}

		GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS |  GLS_CULL_TWOSIDED );

		GL_SelectTexture( 0 );
		globalImages->smaaBlendImage->Bind();

		GL_SelectTexture( 1 );
		globalImages->blueNoiseImage256->Bind();

		GL_SelectTexture( 2 );
		globalImages->gbufferNormalsRoughnessImage->Bind();

		GL_SelectTexture( 3 );
		if( R_UseHiZ() )
		{
			globalImages->hierarchicalZbufferImage->Bind();
		}
		else
		{
			globalImages->currentDepthImage->Bind();
		}

		globalFramebuffers.ldrFBO->Bind();

		float jitterTexScale[4] = {};

		if( r_renderMode.GetInteger() == RENDERMODE_2BIT || r_renderMode.GetInteger() == RENDERMODE_2BIT_HIGHRES )
		{
			jitterTexScale[0] = r_renderMode.GetInteger() == RENDERMODE_2BIT_HIGHRES ? 2.0 : 1.0;

			renderProgManager.BindShader_PostProcess_Retro2Bit();
		}
		else if( r_renderMode.GetInteger() == RENDERMODE_C64 || r_renderMode.GetInteger() == RENDERMODE_C64_HIGHRES )
		{
			jitterTexScale[0] = r_renderMode.GetInteger() == RENDERMODE_C64_HIGHRES ? 2.0 : 1.0;

			renderProgManager.BindShader_PostProcess_RetroC64();
		}
		else if( r_renderMode.GetInteger() == RENDERMODE_CPC || r_renderMode.GetInteger() == RENDERMODE_CPC_HIGHRES )
		{
			jitterTexScale[0] = r_renderMode.GetInteger() == RENDERMODE_CPC_HIGHRES ? 2.0 : 1.0;

			renderProgManager.BindShader_PostProcess_RetroCPC();
		}
		else if( r_renderMode.GetInteger() == RENDERMODE_GENESIS || r_renderMode.GetInteger() == RENDERMODE_GENESIS_HIGHRES )
		{
			jitterTexScale[0] = r_renderMode.GetInteger() == RENDERMODE_GENESIS_HIGHRES ? 2.0 : 1.0;

			renderProgManager.BindShader_PostProcess_RetroGenesis();
		}
		else if( r_renderMode.GetInteger() == RENDERMODE_PSX )
		{
			renderProgManager.BindShader_PostProcess_RetroPSX();
		}
		else
		{
			renderProgManager.BindShader_PostProcess();		// WP-J3: not reached: the block runs for r_renderMode 1 to 9 ( the cvar holds 0 to 9 ), each named above
		}

		jitterTexScale[1] = r_retroDitherScale.GetFloat();
		SetFragmentParm( RENDERPARM_JITTERTEXSCALE, jitterTexScale ); // rpJitterTexScale

		float jitterTexOffset[4];
		jitterTexOffset[0] = 1.0f / globalImages->blueNoiseImage256->GetUploadWidth();
		jitterTexOffset[1] = 1.0f / globalImages->blueNoiseImage256->GetUploadHeight();

		if( r_shadowMapRandomizeJitter.GetBool() )
		{
			jitterTexOffset[2] = Sys_Milliseconds() / 1000.0f;
			jitterTexOffset[3] = tr.frameCount % 64;
		}
		else
		{
			jitterTexOffset[2] = 0.0f;
			jitterTexOffset[3] = 0.0f;
		}

		SetFragmentParm( RENDERPARM_JITTERTEXOFFSET, jitterTexOffset ); // rpJitterTexOffset

		//SetVertexParms( RENDERPARM_MODELMATRIX_X, viewDef->unprojectionToCameraRenderMatrix[0], 4 );
		SetVertexParms( RENDERPARM_MODELMATRIX_X, viewDef->unprojectionToWorldRenderMatrix[0], 4 );

		// unprojectionToWorld is relative to renderOrigin, so a world-fixed pattern adds the origin
		// back; only its remainder modulo 1024, a whole number of dither periods, matters. Wrapping
		// in double before the float conversion keeps the value small at any distance; it is
		// exactly zero at a zero origin ( r_cameraRelative 0 )
		float worldOffset[4];
		worldOffset[0] = ( float )( viewDef->renderOrigin.x - 1024.0 * floor( viewDef->renderOrigin.x / 1024.0 ) );
		worldOffset[1] = ( float )( viewDef->renderOrigin.y - 1024.0 * floor( viewDef->renderOrigin.y / 1024.0 ) );
		worldOffset[2] = ( float )( viewDef->renderOrigin.z - 1024.0 * floor( viewDef->renderOrigin.z / 1024.0 ) );
		worldOffset[3] = 0.0f;
		SetFragmentParm( RENDERPARM_WORLDOFFSET, worldOffset ); // rpWorldOffset

		// Draw
		DrawElementsWithCounters( &unitSquareSurface );
		if( coalesce )
		{
			swapchainNeedsBlit = true;
		}
	}

	GL_SelectTexture( 0 );
	renderProgManager.Unbind();

	const bool doSwapBlit = !coalesce && ( deviceManager == nullptr || deviceManager->HasAcquiredSwapChainImage() );
	if( doSwapBlit || needPostProcCopy )
	{
		OPTICK_GPU_EVENT( "Blit_FilmicPostFX" );

		BlitParameters blitParms;
		if( doSwapBlit )
		{
			// copy LDR result to DX12 / Vulkan swapchain image
			blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
			blitParms.targetFramebuffer = deviceManager->GetCurrentFramebuffer();
			blitParms.targetViewport = nvrhi::Viewport( renderSystem->GetNativeWidth(), renderSystem->GetNativeHeight() );
			commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
		}

		if( needPostProcCopy )
		{
			// copy LDR result to postProcFBO which is HDR but also used by postFX
			blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
			blitParms.targetFramebuffer = globalFramebuffers.postProcFBO->GetApiObject();
			blitParms.targetViewport = nvrhi::Viewport( viewport.x1, viewport.x2, viewport.y1, viewport.y2, viewport.zmin, viewport.zmax );
			commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
		}
		ResetGraphicsStateCache();
	}

	GL_SelectTexture( 0 );
	globalImages->currentRenderImage->Bind();

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();
}

void idRenderBackend::CRTPostProcess()
{
#define CRT_QUARTER_RES 0

	const bool coalesce = r_coalescePostBlits.GetBool();
	if( coalesce && r_useCRTPostFX.GetInteger() <= 0 )
	{
		return;
	}

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "CRTPostProcess" );

	renderLog.OpenMainBlock( MRB_CRT_POSTPROCESS );
	renderLog.OpenBlock( "Render_CRTPostFX", colorBlue );

	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS |  GLS_CULL_TWOSIDED );

	int screenWidth = renderSystem->GetWidth();
	int screenHeight = renderSystem->GetHeight();

	// set the window clipping
	GL_Viewport( 0, 0, screenWidth, screenHeight );
	GL_Scissor( 0, 0, screenWidth, screenHeight );

#if CRT_QUARTER_RES
#if defined(USE_DOOMCLASSIC)
	bool quarterRes = r_useCRTPostFX.GetInteger() == 3 && ( ( game != NULL && !game->Shell_IsActive() && !game->IsPDAOpen() ) || ( !console->Active() && ( common->GetCurrentGame() == DOOM_CLASSIC || common->GetCurrentGame() == DOOM2_CLASSIC ) ) );
#else
	bool quarterRes = false; //r_useCRTPostFX.GetInteger() == 3 && ( !game->Shell_IsActive() && !game->IsPDAOpen() && !console->Active() );
#endif
#else
	bool quarterRes = false;
#endif


	Framebuffer* crtSmaaFbo = NULL;
	if( r_useCRTPostFX.GetInteger() > 0 && ( crtSmaaFbo = R_SmaaBlendFBO() ) != NULL )
	{
		OPTICK_GPU_EVENT( "Render_CRTPostFX" );

		// ---- TRACK G: the quarter-size CRT path ( CRT_QUARTER_RES, never compiled ) drew into the old
		// bloom's quarter-size target; that target is gone and the path with it ----
		// ---- END TRACK G ----
		{
			BlitParameters blitParms;
			blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
			blitParms.targetFramebuffer = crtSmaaFbo->GetApiObject();

			blitParms.targetViewport = nvrhi::Viewport( renderSystem->GetWidth(), renderSystem->GetHeight() );
			commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
			ResetGraphicsStateCache();

			GL_SelectTexture( 0 );
			globalFramebuffers.smaaBlendImage->Bind();
		}

		globalFramebuffers.ldrFBO->Bind();

		GL_SelectTexture( 1 );
		globalImages->blueNoiseImage256->Bind();

		if( r_useCRTPostFX.GetInteger() == 1 )
		{
			renderProgManager.BindShader_CrtMattias();
		}
		else if( r_useCRTPostFX.GetInteger() == 2 )
		{
			renderProgManager.BindShader_CrtNewPixie();
		}
		else
		{
			renderProgManager.BindShader_CrtEasyMode();
		}

		// screen power of two correction factor
		idVec4 sourceSizeParam;
		if( quarterRes )
		{
			sourceSizeParam.x = renderSystem->GetWidth() / 4;
			sourceSizeParam.y = renderSystem->GetHeight() / 4;
		}
		else
		{
			sourceSizeParam.x = screenWidth;
			sourceSizeParam.y = screenHeight;
		}
		sourceSizeParam.z = 1.0f / sourceSizeParam.x;
		sourceSizeParam.w = 1.0f / sourceSizeParam.y;

		SetFragmentParm( RENDERPARM_SCREENCORRECTIONFACTOR, sourceSizeParam.ToFloatPtr() ); // rpScreenCorrectionFactor

		float windowCoordParm[4];
		windowCoordParm[0] = r_crtCurvature.GetFloat();
		windowCoordParm[1] = r_crtVignette.GetFloat();
		windowCoordParm[2] = screenWidth;
		windowCoordParm[3] = screenHeight;
		SetFragmentParm( RENDERPARM_WINDOWCOORD, windowCoordParm ); // rpWindowCoord

		float jitterTexOffset[4];
		jitterTexOffset[0] = 1.0f / globalImages->blueNoiseImage256->GetUploadWidth();
		jitterTexOffset[1] = 1.0f / globalImages->blueNoiseImage256->GetUploadHeight();

		if( r_shadowMapRandomizeJitter.GetBool() )
		{
			jitterTexOffset[2] = Sys_Milliseconds() / 1000.0f;
			jitterTexOffset[3] = tr.frameCount % 64;
		}
		else
		{
			jitterTexOffset[2] = 0.0f;
			jitterTexOffset[3] = 0.0f;
		}

		SetFragmentParm( RENDERPARM_JITTERTEXOFFSET, jitterTexOffset ); // rpJitterTexOffset

		// JINC2 interpolation settings
		idVec4 jincParms;
		jincParms.x = 0.44f;
		jincParms.y = 0.82f;
		jincParms.z = 0.5f;
		jincParms.w = 0;

		SetFragmentParm( RENDERPARM_DIFFUSEMODIFIER, jincParms.ToFloatPtr() );

		// Draw
		DrawElementsWithCounters( &unitSquareSurface );
		if( coalesce )
		{
			swapchainNeedsBlit = true;
		}
	}

	//GL_SelectTexture( 0 );
	//renderProgManager.Unbind();

	if( !coalesce && ( deviceManager == nullptr || deviceManager->HasAcquiredSwapChainImage() ) )
	{
		OPTICK_GPU_EVENT( "Blit_CRTPostFX" );

		// copy LDR result to DX12 / Vulkan swapchain image
		BlitParameters blitParms;
		blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
		blitParms.targetFramebuffer = deviceManager->GetCurrentFramebuffer();
		blitParms.targetViewport = nvrhi::Viewport( renderSystem->GetNativeWidth(), renderSystem->GetNativeHeight() );
		commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
		ResetGraphicsStateCache();
	}

	GL_SelectTexture( 0 );
	globalImages->currentRenderImage->Bind();

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();
}

