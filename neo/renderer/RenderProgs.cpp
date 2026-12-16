/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2025 Robert Beckebans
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
#include "Passes/MipMapGenPass_cb.h"
#include "Passes/TemporalAntiAliasingPass_cb.h"
#include "Passes/TonemapPass_cb.h"

#include <sys/DeviceManager.h>
#include <nvrhi/utils.h>
extern DeviceManager* deviceManager;

idRenderProgManager renderProgManager;

//puncho start - R1.2: version counts fill whole bit widths like the entity space (1 << BITS)
// Registration clamps requests to [1 << MIN, 1 << MAX]; Init rounds up to a power of two.
// Default 32768: the d580 overview and diagonal ran twice without exhaustion at it and at half of it (16384).
// Skinned layouts keep 1 << RENDER_PARM_SKINNED_BITS as a workload choice; exhaustion stays NVRHI's explicit refusal.
#define RENDER_PARM_MIN_BITS		10
#define RENDER_PARM_MAX_BITS		18
#define RENDER_PARM_SKINNED_BITS	13

idCVar r_renderParmVersions( "r_renderParmVersions", "32768", CVAR_RENDERER | CVAR_INTEGER | CVAR_INIT | CVAR_ARCHIVE | CVAR_NEW, "versions of each non-skinned volatile render-parm buffer; restart", 1 << RENDER_PARM_MIN_BITS, 1 << RENDER_PARM_MAX_BITS );

//puncho - R1 close: a plain table, so static initialisation allocates nothing
static const bindingLayoutType_t rpSkinnedLayoutTypes[] =
{
	BINDING_LAYOUT_DEFAULT_SKINNED, BINDING_LAYOUT_GBUFFER_SKINNED, BINDING_LAYOUT_TEXTURE_SKINNED, BINDING_LAYOUT_DEBUG_SKINNED,
	BINDING_LAYOUT_CONSTANT_BUFFER_ONLY_SKINNED, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED,
	BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED, BINDING_LAYOUT_FOG_SKINNED, BINDING_LAYOUT_BLENDLIGHT_SKINNED,
	BINDING_LAYOUT_NORMAL_CUBE_SKINNED, BINDING_LAYOUT_OCTAHEDRON_CUBE_SKINNED,
	// the skinned layouts of the renderer upgrade: the forward pass ( F2 ) and the fog twins ( X0 )
	BINDING_LAYOUT_FORWARD_SKINNED, BINDING_LAYOUT_TEXTURE_SKINNED_FOG, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG,
	BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG,
	// ---- WP-DEC1 ( Wave 3A / H5 ) ----
	BINDING_LAYOUT_DECAL_NORMALS_SKINNED, BINDING_LAYOUT_DECAL_NORMALS_RMW_SKINNED,
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ) ----
	BINDING_LAYOUT_FORWARD_SSS_SKINNED, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG,
	// ---- WP-J15 & WP-J25 ( Wave 4C ) ----
	BINDING_LAYOUT_REFRACT_SKINNED, BINDING_LAYOUT_REFRACT_SKINNED_FOG
};
//puncho end

/*
================================================================================================
idRenderProgManager::idRenderProgManager()
================================================================================================
*/
idRenderProgManager::idRenderProgManager()
{
	// ---- TRACK V ( V6 ): no load pass ----
	blobCacheThread = 0;
	blobCacheReads = 0;
	memset( blobCacheHits, 0, sizeof( blobCacheHits ) );
	blobCacheBytes = 0;
	// ---- END TRACK V ----
	// ---- MS ( S-b1 EXT; the _def rows ) ----
	for( int i = 0; i < MAX_BUILTINS; i++ )
	{
		shadingExtTwin[i] = -1;
		shadingDefTwin[i] = -1;
	}
	// ---- END MS ----
}

/*
================================================================================================
idRenderProgManager::~idRenderProgManager()
================================================================================================
*/
idRenderProgManager::~idRenderProgManager()
{
}

/*
================================================================================================
R_ReloadShaders
================================================================================================
*/
static void R_ReloadShaders( const idCmdArgs& args )
{
	renderProgManager.KillAllShaders();
	renderProgManager.LoadAllShaders();
}

// ---- TRACK F ( F3, D51 ): the forward programs' wave row ----
idCVar r_forwardWaveOps( "r_forwardWaveOps", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_INIT | CVAR_NEW, "the forward pass's Z-bin loop uses wave intrinsics where the device runs them in a pixel shader; 0 = the row without them ( read when the render programs are made, at start-up: vid_restart does not remake them )" );
// ---- END TRACK F ----

/*
================================================================================================
uniformsLayout
================================================================================================
*/
nvrhi::BindingLayoutHandle idRenderProgManager::uniformsLayout( bindingLayoutType_t layoutType, bool skinning )
{
	// SRS - Create initial layout item based on choice of static vs. volatile constant buffer
	auto rpLayoutItem = layoutTypeAttributes[layoutType].cbStatic ? nvrhi::BindingLayoutItem::ConstantBuffer( 0 ) : nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 );

	// SRS - Optionally override based on push constant enablement for binding layout type
	if( layoutTypeAttributes[layoutType].pcEnabled )
	{
		rpLayoutItem = nvrhi::BindingLayoutItem::PushConstants( 0, layoutTypeAttributes[layoutType].rpBufSize );
	}

	// SRS - Create and return uniforms layout based on above choices and skinning enablement
	if( skinning )
	{
		auto skinningLayoutDesc = nvrhi::BindingLayoutDesc()
								  .setVisibility( nvrhi::ShaderType::All )
								  .addItem( rpLayoutItem )
								  .addItem( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 11 ) ); // joint buffer;

		// ---- TRACK F ( F3 ): the per-draw lane's push-constant range, the set's last item ----
		if( layoutTypeAttributes[layoutType].pcSurfLights )
		{
			skinningLayoutDesc.addItem( nvrhi::BindingLayoutItem::PushConstants( RP_SURFLIGHTS_SLOT, sizeof( idVec4 ) ) );
		}
		// ---- END TRACK F ----
		return device->createBindingLayout( skinningLayoutDesc );
	}
	else
	{
		auto uniformsLayoutDesc = nvrhi::BindingLayoutDesc()
								  .setVisibility( nvrhi::ShaderType::All )
								  .addItem( rpLayoutItem );

		// ---- TRACK F ( F3 ): the per-draw lane's push-constant range, the set's last item ----
		if( layoutTypeAttributes[layoutType].pcSurfLights )
		{
			uniformsLayoutDesc.addItem( nvrhi::BindingLayoutItem::PushConstants( RP_SURFLIGHTS_SLOT, sizeof( idVec4 ) ) );
		}
		// ---- END TRACK F ----
		return device->createBindingLayout( uniformsLayoutDesc );
	}
}

/*
================================================================================================
idRenderProgManager::Init()
================================================================================================
*/
void idRenderProgManager::Init( nvrhi::IDevice* device )
{
	common->Printf( "----- Initializing Render Shaders -----\n" );

	for( int i = 0; i < MAX_BUILTINS; i++ )
	{
		builtinShaders[i] = -1;
	}

	this->device = device;

	ZeroUniforms();

	// F3: the commit counters ( CheckFrameCommits )
	memset( frameCommits, 0, sizeof( frameCommits ) );
	memset( frameCommitsWarned, 0, sizeof( frameCommitsWarned ) );

	// === Main draw vertex layout ===
	vertexLayoutDescs.SetNum( NUM_VERTEX_LAYOUTS, {} );

	vertexLayoutDescs[LAYOUT_DRAW_VERT].Append(
		nvrhi::VertexAttributeDesc()
		.setName( "POSITION" )
		.setFormat( nvrhi::Format::RGB32_FLOAT )
		.setOffset( offsetof( idDrawVert, xyz ) )
		.setElementStride( sizeof( idDrawVert ) ) );

	vertexLayoutDescs[LAYOUT_DRAW_VERT].Append(
		nvrhi::VertexAttributeDesc()
		.setName( "TEXCOORD" )
		.setFormat( nvrhi::Format::RG16_FLOAT )
		.setOffset( offsetof( idDrawVert, st ) )
		.setElementStride( sizeof( idDrawVert ) ) );

	vertexLayoutDescs[LAYOUT_DRAW_VERT].Append(
		nvrhi::VertexAttributeDesc()
		.setName( "NORMAL" )
		.setFormat( nvrhi::Format::RGBA8_UNORM )
		.setOffset( offsetof( idDrawVert, normal ) )
		.setElementStride( sizeof( idDrawVert ) ) );

	vertexLayoutDescs[LAYOUT_DRAW_VERT].Append(
		nvrhi::VertexAttributeDesc()
		.setName( "TANGENT" )
		.setFormat( nvrhi::Format::RGBA8_UNORM )
		.setOffset( offsetof( idDrawVert, tangent ) )
		.setElementStride( sizeof( idDrawVert ) ) );

	vertexLayoutDescs[LAYOUT_DRAW_VERT].Append(
		nvrhi::VertexAttributeDesc()
		.setName( "COLOR" )
		.setArraySize( 2 )
		.setFormat( nvrhi::Format::RGBA8_UNORM )
		.setOffset( offsetof( idDrawVert, color ) )
		.setElementStride( sizeof( idDrawVert ) ) );

	/*
	// === Shadow vertex ===

	vertexLayoutDescs[LAYOUT_DRAW_SHADOW_VERT].Append(
		nvrhi::VertexAttributeDesc()
		.setName( "POSITION" )
		.setFormat( nvrhi::Format::RGBA32_FLOAT )
		.setOffset( offsetof( idShadowVert, xyzw ) )
		.setElementStride( sizeof( idShadowVert ) ) );

	// === Shadow vertex skinned ===

	vertexLayoutDescs[LAYOUT_DRAW_SHADOW_VERT_SKINNED].Append(
		nvrhi::VertexAttributeDesc()
		.setName( "POSITION" )
		.setFormat( nvrhi::Format::RGBA32_FLOAT )
		.setOffset( offsetof( idShadowVertSkinned, xyzw ) )
		.setElementStride( sizeof( idShadowVertSkinned ) ) );

	vertexLayoutDescs[LAYOUT_DRAW_SHADOW_VERT_SKINNED].Append(
		nvrhi::VertexAttributeDesc()
		.setName( "COLOR" )
		.setArraySize( 2 )
		.setFormat( nvrhi::Format::RGBA8_UNORM )
		.setOffset( offsetof( idShadowVertSkinned, color ) )
		.setElementStride( sizeof( idShadowVertSkinned ) ) );
	*/

	bindingLayouts.SetNum( NUM_BINDING_LAYOUTS );

	// SRS - Check to make sure renderparm subsets are within push constant size limits
	if( rpMinimalSet0.Num() * sizeof( idVec4 )  > sizeof( rpMinimalSet ) ||
			rpMinimalSet1.Num() * sizeof( idVec4 )  > sizeof( rpMinimalSet ) ||
			rpMinimalSet2.Num() * sizeof( idVec4 )  > sizeof( rpMinimalSet ) ||
			rpNominalSet3.Num() * sizeof( idVec4 )  > sizeof( rpNominalSet ) ||
			rpNominalSet4.Num() * sizeof( idVec4 )  > sizeof( rpNominalSet ) ||
			rpNominalSet5.Num() * sizeof( idVec4 )  > sizeof( rpNominalSet ) ||
			rpNominalSet6.Num() * sizeof( idVec4 )  > sizeof( rpNominalSet ) ||
			rpNominalSet7.Num() * sizeof( idVec4 )  > sizeof( rpNominalSet ) ||
			rpNominalSet8.Num() * sizeof( idVec4 )  > sizeof( rpNominalSet ) ||
			rpMaximalSet9.Num() * sizeof( idVec4 )  > sizeof( rpMaximalSet ) ||
			rpMaximalSet10.Num() * sizeof( idVec4 ) > sizeof( rpMaximalSet ) ||
			rpMaximalSet11.Num() * sizeof( idVec4 ) > sizeof( rpMaximalSet ) ||
			rpNominalSet12.Num() * sizeof( idVec4 ) > sizeof( rpNominalSet ) ||
			rpNominalSet13.Num() * sizeof( idVec4 ) > sizeof( rpNominalSet ) ||
			rpMaximalSet14.Num() * sizeof( idVec4 ) > sizeof( rpMaximalSet ) )
	{
		common->FatalError( "Renderparm subset sizes exceed push constant buffer sizes" );
	}

	for( int layoutType = 0; layoutType < NUM_BINDING_LAYOUTS; layoutType++ )
	{
		// SRS - Define renderparm subset attributes for each binding layout type
		if( rpMinimalSet0LayoutTypes.Find( ( bindingLayoutType_t )layoutType ) )
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmSet0;
			layoutTypeAttributes[layoutType].rpBufSize = rpMinimalSet0.Num() * sizeof( idVec4 );
			layoutTypeAttributes[layoutType].cbStatic  = false;

			// SRS - create renderparm to binding layout types mapping for efficient render-time lookups
			for( int i = 0; i < rpMinimalSet0.Num(); i++ )
			{
				renderParmLayoutTypes[rpMinimalSet0[i]].AddUnique( ( bindingLayoutType_t )layoutType );
			}
		}
		else if( rpMinimalSet1LayoutTypes.Find( ( bindingLayoutType_t )layoutType ) )
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmSet1;
			layoutTypeAttributes[layoutType].rpBufSize = rpMinimalSet1.Num() * sizeof( idVec4 );
			layoutTypeAttributes[layoutType].cbStatic  = false;

			for( int i = 0; i < rpMinimalSet1.Num(); i++ )
			{
				renderParmLayoutTypes[rpMinimalSet1[i]].AddUnique( ( bindingLayoutType_t )layoutType );
			}
		}
		else if( rpMinimalSet2LayoutTypes.Find( ( bindingLayoutType_t )layoutType ) )
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmSet2;
			layoutTypeAttributes[layoutType].rpBufSize = rpMinimalSet2.Num() * sizeof( idVec4 );
			layoutTypeAttributes[layoutType].cbStatic  = false;

			for( int i = 0; i < rpMinimalSet2.Num(); i++ )
			{
				renderParmLayoutTypes[rpMinimalSet2[i]].AddUnique( ( bindingLayoutType_t )layoutType );
			}
		}
		else if( rpNominalSet3LayoutTypes.Find( ( bindingLayoutType_t )layoutType ) )
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmSet3;
			layoutTypeAttributes[layoutType].rpBufSize = rpNominalSet3.Num() * sizeof( idVec4 );
			layoutTypeAttributes[layoutType].cbStatic  = false;

			for( int i = 0; i < rpNominalSet3.Num(); i++ )
			{
				renderParmLayoutTypes[rpNominalSet3[i]].AddUnique( ( bindingLayoutType_t )layoutType );
			}
		}
		else if( rpNominalSet4LayoutTypes.Find( ( bindingLayoutType_t )layoutType ) )
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmSet4;
			layoutTypeAttributes[layoutType].rpBufSize = rpNominalSet4.Num() * sizeof( idVec4 );
			layoutTypeAttributes[layoutType].cbStatic  = false;

			for( int i = 0; i < rpNominalSet4.Num(); i++ )
			{
				renderParmLayoutTypes[rpNominalSet4[i]].AddUnique( ( bindingLayoutType_t )layoutType );
			}
		}
		else if( rpNominalSet5LayoutTypes.Find( ( bindingLayoutType_t )layoutType ) )
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmSet5;
			layoutTypeAttributes[layoutType].rpBufSize = rpNominalSet5.Num() * sizeof( idVec4 );
			layoutTypeAttributes[layoutType].cbStatic  = false;

			for( int i = 0; i < rpNominalSet5.Num(); i++ )
			{
				renderParmLayoutTypes[rpNominalSet5[i]].AddUnique( ( bindingLayoutType_t )layoutType );
			}
		}
		else if( rpNominalSet6LayoutTypes.Find( ( bindingLayoutType_t )layoutType ) )
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmSet6;
			layoutTypeAttributes[layoutType].rpBufSize = rpNominalSet6.Num() * sizeof( idVec4 );
			layoutTypeAttributes[layoutType].cbStatic  = false;

			for( int i = 0; i < rpNominalSet6.Num(); i++ )
			{
				renderParmLayoutTypes[rpNominalSet6[i]].AddUnique( ( bindingLayoutType_t )layoutType );
			}
		}
		else if( rpNominalSet7LayoutTypes.Find( ( bindingLayoutType_t )layoutType ) )
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmSet7;
			layoutTypeAttributes[layoutType].rpBufSize = rpNominalSet7.Num() * sizeof( idVec4 );
			layoutTypeAttributes[layoutType].cbStatic  = false;

			for( int i = 0; i < rpNominalSet7.Num(); i++ )
			{
				renderParmLayoutTypes[rpNominalSet7[i]].AddUnique( ( bindingLayoutType_t )layoutType );
			}
		}
		else if( rpNominalSet8LayoutTypes.Find( ( bindingLayoutType_t )layoutType ) )
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmSet8;
			layoutTypeAttributes[layoutType].rpBufSize = rpNominalSet8.Num() * sizeof( idVec4 );
			layoutTypeAttributes[layoutType].cbStatic  = false;

			for( int i = 0; i < rpNominalSet8.Num(); i++ )
			{
				renderParmLayoutTypes[rpNominalSet8[i]].AddUnique( ( bindingLayoutType_t )layoutType );
			}
		}
		else if( rpMaximalSet9LayoutTypes.Find( ( bindingLayoutType_t )layoutType ) )
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmSet9;
			layoutTypeAttributes[layoutType].rpBufSize = rpMaximalSet9.Num() * sizeof( idVec4 );
			layoutTypeAttributes[layoutType].cbStatic  = false;

			for( int i = 0; i < rpMaximalSet9.Num(); i++ )
			{
				renderParmLayoutTypes[rpMaximalSet9[i]].AddUnique( ( bindingLayoutType_t )layoutType );
			}
		}
		else if( rpMaximalSet10LayoutTypes.Find( ( bindingLayoutType_t )layoutType ) )
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmSet10;
			layoutTypeAttributes[layoutType].rpBufSize = rpMaximalSet10.Num() * sizeof( idVec4 );
			layoutTypeAttributes[layoutType].cbStatic  = false;

			for( int i = 0; i < rpMaximalSet10.Num(); i++ )
			{
				renderParmLayoutTypes[rpMaximalSet10[i]].AddUnique( ( bindingLayoutType_t )layoutType );
			}
		}
		else if( rpMaximalSet11LayoutTypes.Find( ( bindingLayoutType_t )layoutType ) )
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmSet11;
			layoutTypeAttributes[layoutType].rpBufSize = rpMaximalSet11.Num() * sizeof( idVec4 );
			layoutTypeAttributes[layoutType].cbStatic  = false;

			for( int i = 0; i < rpMaximalSet11.Num(); i++ )
			{
				renderParmLayoutTypes[rpMaximalSet11[i]].AddUnique( ( bindingLayoutType_t )layoutType );
			}
		}
		else if( rpNominalSet12LayoutTypes.Find( ( bindingLayoutType_t )layoutType ) )
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmSet12;
			layoutTypeAttributes[layoutType].rpBufSize = rpNominalSet12.Num() * sizeof( idVec4 );
			layoutTypeAttributes[layoutType].cbStatic  = false;

			for( int i = 0; i < rpNominalSet12.Num(); i++ )
			{
				renderParmLayoutTypes[rpNominalSet12[i]].AddUnique( ( bindingLayoutType_t )layoutType );
			}
		}
		else if( rpNominalSet13LayoutTypes.Find( ( bindingLayoutType_t )layoutType ) )
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmSet13;
			layoutTypeAttributes[layoutType].rpBufSize = rpNominalSet13.Num() * sizeof( idVec4 );
			layoutTypeAttributes[layoutType].cbStatic  = false;

			for( int i = 0; i < rpNominalSet13.Num(); i++ )
			{
				renderParmLayoutTypes[rpNominalSet13[i]].AddUnique( ( bindingLayoutType_t )layoutType );
			}
		}
		else if( rpMaximalSet14LayoutTypes.Find( ( bindingLayoutType_t )layoutType ) )
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmSet14;
			layoutTypeAttributes[layoutType].rpBufSize = rpMaximalSet14.Num() * sizeof( idVec4 );
			layoutTypeAttributes[layoutType].cbStatic  = false;

			for( int i = 0; i < rpMaximalSet14.Num(); i++ )
			{
				renderParmLayoutTypes[rpMaximalSet14[i]].AddUnique( ( bindingLayoutType_t )layoutType );
			}
		}
		else
		{
			layoutTypeAttributes[layoutType].rpSubSet  = renderParmNullSet;
			layoutTypeAttributes[layoutType].rpBufSize = 0;
			layoutTypeAttributes[layoutType].cbStatic  = false;
		}

		layoutTypeAttributes[layoutType].pcEnabled = layoutTypeAttributes[layoutType].rpBufSize <= deviceManager->GetMaxPushConstantSize() && layoutTypeAttributes[layoutType].rpSubSet != renderParmNullSet;
		layoutTypeAttributes[layoutType].pcSurfLights = false;	// F3: true for the two forward layouts, below
	}

	memset( renderParmLayoutMask, 0, sizeof( renderParmLayoutMask ) );
	for( int rp = 0; rp < RENDERPARM_TOTAL; rp++ )
	{
		for( int i = 0; i < renderParmLayoutTypes[rp].Num(); i++ )
		{
			const int layoutType = renderParmLayoutTypes[rp][i];
			renderParmLayoutMask[rp][layoutType >> 6] |= 1ull << ( layoutType & 63 );
		}
	}

	// RB: isolated render passes can have their own push constant buffer sizes
	layoutTypeAttributes[BINDING_LAYOUT_MIPMAPGEN].pcEnabled = sizeof( MipmmapGenConstants ) <= deviceManager->GetMaxPushConstantSize();
	layoutTypeAttributes[BINDING_LAYOUT_TAA_RESOLVE].pcEnabled = sizeof( TemporalAntiAliasingConstants ) <= deviceManager->GetMaxPushConstantSize();
	layoutTypeAttributes[BINDING_LAYOUT_TONEMAP].pcEnabled = sizeof( ToneMappingConstants ) <= deviceManager->GetMaxPushConstantSize();

	// SRS - Apply push constant workarounds for Vulkan running on AMD vs. other GPUs (and also needs to work for Universal Binaries on macOS)
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN && glConfig.vendor == VENDOR_AMD )
	{
		// SRS - FIXME: Workaround - Disable push constants for select shaders to reduce GPU Timeout Errors (seen on Linux+AMD and macOS+AMD)
		//     - Possibly due to exceeding push constant resource limits or perhaps a driver sync problem with AMD GPUs
		//     - Note this may not be required on Windows Vulkan+AMD, but being conservative with no negative impact
		layoutTypeAttributes[BINDING_LAYOUT_GBUFFER].pcEnabled = false;
		layoutTypeAttributes[BINDING_LAYOUT_GBUFFER_SKINNED].pcEnabled = false;
		layoutTypeAttributes[BINDING_LAYOUT_TEXTURE].pcEnabled = false;
		layoutTypeAttributes[BINDING_LAYOUT_TEXTURE_FOG].pcEnabled = false;
		layoutTypeAttributes[BINDING_LAYOUT_TEXTURE_SKINNED].pcEnabled = false;
		layoutTypeAttributes[BINDING_LAYOUT_TEXTURE_SKINNED_FOG].pcEnabled = false;
		// ---- TRACK T ( WP-T1 ) ----
		layoutTypeAttributes[BINDING_LAYOUT_TEXTURE_SOFT].pcEnabled = false;
		layoutTypeAttributes[BINDING_LAYOUT_TEXTURE_SOFT_FOG].pcEnabled = false;
		// ---- END TRACK T ----
		// ---- WP-E1 ( Wave 2C ) ----
		layoutTypeAttributes[BINDING_LAYOUT_TEXTURE_EMISSIVE].pcEnabled = false;
		layoutTypeAttributes[BINDING_LAYOUT_TEXTURE_EMISSIVE_FOG].pcEnabled = false;
		// ---- END WP-E1 ----
		// ---- WP-DEC1 ( Wave 3A / H5 ) ----
		layoutTypeAttributes[BINDING_LAYOUT_DECAL_NORMALS].pcEnabled = false;
		layoutTypeAttributes[BINDING_LAYOUT_DECAL_NORMALS_SKINNED].pcEnabled = false;
		layoutTypeAttributes[BINDING_LAYOUT_DECAL_NORMALS_RMW].pcEnabled = false;
		layoutTypeAttributes[BINDING_LAYOUT_DECAL_NORMALS_RMW_SKINNED].pcEnabled = false;
		// ---- END WP-DEC1 ----
	}

	// X0 ( C4, D51 ): the forward shaders are compiled without a USE_PUSH_CONSTANTS axis, so their layouts
	// always take the volatile constant buffer, also where the device's push-constant limit would fit set 9
	// ( MoltenVK reports 4096 bytes )
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD].pcEnabled = false;
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_SKINNED].pcEnabled = false;
	// ---- TRACK K ( WP-K4 ): the ROUGHNESS program's layouts take the forward's volatile buffer ( its ring, FroxelFogParmRing ) ----
	layoutTypeAttributes[BINDING_LAYOUT_SSR_GBUFFER].pcEnabled = false;
	layoutTypeAttributes[BINDING_LAYOUT_SSR_GBUFFER_SKINNED].pcEnabled = false;
	layoutTypeAttributes[BINDING_LAYOUT_SSR_CENSUS].pcEnabled = false;
	layoutTypeAttributes[BINDING_LAYOUT_SSR_CENSUS_SKINNED].pcEnabled = false;
	// ---- TRACK K end ----
	// ---- TRACK F ( F3 ): the per-draw lane of the two forward layouts ----
	// rpSurfLights is a push-constant range of 16 bytes beside the volatile buffer ( every device has room: Vulkan
	// guarantees 128 bytes, a D3D12 root signature 64 words ). A listing surface's lane then takes no version of
	// that buffer. A forward draw still commits the buffer when a value of set 9 has changed ( a model space, a
	// stage colour ) and when the draw before it had another layout, as a draw of any layout does: the lane's own
	// commit is gone, the ring's limit is not ( CheckFrameCommits ). The range does not ask r_vkUsePushConstants
	// or r_dxUsePushConstants, which decide whether a layout's WHOLE parm set is pushed: the forward shaders have
	// one form, with the lane in the range ( D51 ). On D3D12, where that switch is off by default, the range is
	// the main draw path's only root constants
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD].pcSurfLights = true;
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_SKINNED].pcSurfLights = true;
	// ---- END TRACK F ----
	// ---- TRACK K ( WP-K5 ): the forward SSR twins' layouts are the forward's: the volatile buffer and the per-draw lane. The
	// ambient twins' keep what the loop above gave them, which is their bases' ( the same parm set 9 ) ----
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_SSR].pcEnabled = false;
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_SSR_SKINNED].pcEnabled = false;
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_SSR].pcSurfLights = true;
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_SSR_SKINNED].pcSurfLights = true;
	// ---- TRACK K end ----
	// ---- WP-PPR2 ( Wave 3C ): translucent planar PPR layouts share forward volatile uniforms + pcSurfLights ----
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR].pcEnabled = false;
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR_SKINNED].pcEnabled = false;
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR].pcSurfLights = true;
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR_SKINNED].pcSurfLights = true;
	// ---- END WP-PPR2 ----
	// ---- WP-DL0 ( Wave 3D ): dual-layer layouts share Set 9 volatile uniforms; Forward Dual adds pcSurfLights ----
	layoutTypeAttributes[BINDING_LAYOUT_GBUFFER_DUAL].pcEnabled = false;
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_DUAL].pcEnabled = false;
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_DUAL].pcSurfLights = true;
	// ---- END WP-DL0 ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): SSS forward layouts use volatile uniforms + pcSurfLights ----
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_SSS].pcEnabled = false;
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_SSS_SKINNED].pcEnabled = false;
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_SSS].pcSurfLights = true;
	layoutTypeAttributes[BINDING_LAYOUT_FORWARD_SSS_SKINNED].pcSurfLights = true;
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- WP-J15 & WP-J25 ( Wave 4C ): refract layouts use Set 9 volatile uniforms ----
	layoutTypeAttributes[BINDING_LAYOUT_REFRACT].pcEnabled = false;
	layoutTypeAttributes[BINDING_LAYOUT_REFRACT_SKINNED].pcEnabled = false;
	layoutTypeAttributes[BINDING_LAYOUT_REFRACT_FOG].pcEnabled = false;
	layoutTypeAttributes[BINDING_LAYOUT_REFRACT_SKINNED_FOG].pcEnabled = false;
	// ---- END WP-J15 & WP-J25 ----

	auto defaultLayoutDesc = nvrhi::BindingLayoutDesc()
							 .setVisibility( nvrhi::ShaderType::Pixel )
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) );

	auto defaultLayout = device->createBindingLayout( defaultLayoutDesc );

	auto samplerOneLayoutDesc = nvrhi::BindingLayoutDesc()
								.setVisibility( nvrhi::ShaderType::Pixel )
								.addItem( nvrhi::BindingLayoutItem::Sampler( 0 ) );
	auto samplerOneBindingLayout = device->createBindingLayout( samplerOneLayoutDesc );

	// X0: the froxel-fog set - one object, the last set of all seven new layouts ( D35 ); the parms buffer is
	// backEnd.froxelFogParms, written before any draw binds it, so no shader ever reads it unwritten
	auto froxelFogLayoutDesc = nvrhi::BindingLayoutDesc()
							   .setVisibility( nvrhi::ShaderType::Pixel )
							   .addItem( nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ) )	// froxel fog parms
							   .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 15 ) )				// froxel volume
							   .addItem( nvrhi::BindingLayoutItem::Sampler( 5 ) );					// volume sampler
	auto froxelFogLayout = device->createBindingLayout( froxelFogLayoutDesc );
	// ---- TRACK T ( WP-T1 ) ----
	auto softParticleLayoutDesc = nvrhi::BindingLayoutDesc()
								  .setVisibility( nvrhi::ShaderType::Pixel )
								  .addItem( nvrhi::BindingLayoutItem::VolatileConstantBuffer( 2 ) )	// soft particle parms
								  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 16 ) );			// scene depth (_cszBuffer mip 0)
	auto softParticleLayout = device->createBindingLayout( softParticleLayoutDesc );
	// ---- END TRACK T ----

	bindingLayouts[BINDING_LAYOUT_DEFAULT] = { uniformsLayout( BINDING_LAYOUT_DEFAULT, false ), defaultLayout, samplerOneBindingLayout };
	bindingLayouts[BINDING_LAYOUT_DEFAULT_SKINNED] = { uniformsLayout( BINDING_LAYOUT_DEFAULT_SKINNED, true ), defaultLayout, samplerOneBindingLayout };

	bindingLayouts[BINDING_LAYOUT_GBUFFER] = { uniformsLayout( BINDING_LAYOUT_GBUFFER, false ), defaultLayout, samplerOneBindingLayout };
	bindingLayouts[BINDING_LAYOUT_GBUFFER_SKINNED] = { uniformsLayout( BINDING_LAYOUT_GBUFFER_SKINNED, true ), defaultLayout, samplerOneBindingLayout };

	bindingLayouts[BINDING_LAYOUT_TEXTURE] = { uniformsLayout( BINDING_LAYOUT_TEXTURE, false ), defaultLayout, samplerOneBindingLayout };
	bindingLayouts[BINDING_LAYOUT_TEXTURE_SKINNED] = { uniformsLayout( BINDING_LAYOUT_TEXTURE_SKINNED, true ), defaultLayout, samplerOneBindingLayout };
	bindingLayouts[BINDING_LAYOUT_TEXGEN] = { uniformsLayout( BINDING_LAYOUT_TEXGEN, false ), defaultLayout, samplerOneBindingLayout };

	// X0: the fog twins - the base layout plus the froxel-fog set as the fourth
	bindingLayouts[BINDING_LAYOUT_TEXTURE_FOG] = { uniformsLayout( BINDING_LAYOUT_TEXTURE_FOG, false ), defaultLayout, samplerOneBindingLayout, froxelFogLayout };
	bindingLayouts[BINDING_LAYOUT_TEXTURE_SKINNED_FOG] = { uniformsLayout( BINDING_LAYOUT_TEXTURE_SKINNED_FOG, true ), defaultLayout, samplerOneBindingLayout, froxelFogLayout };
	bindingLayouts[BINDING_LAYOUT_TEXGEN_FOG] = { uniformsLayout( BINDING_LAYOUT_TEXGEN_FOG, false ), defaultLayout, samplerOneBindingLayout, froxelFogLayout };
	// ---- TRACK T ( WP-T1 ) ----
	bindingLayouts[BINDING_LAYOUT_TEXTURE_SOFT] = { uniformsLayout( BINDING_LAYOUT_TEXTURE_SOFT, false ), defaultLayout, samplerOneBindingLayout, softParticleLayout };
	bindingLayouts[BINDING_LAYOUT_TEXTURE_SOFT_FOG] = { uniformsLayout( BINDING_LAYOUT_TEXTURE_SOFT_FOG, false ), defaultLayout, samplerOneBindingLayout, froxelFogLayout, softParticleLayout };
	// ---- WP-E1 ( Wave 2C ): unskinned emissive stage variants ( t0 base colour, t1 specular mask ) ----
	{
		auto emissiveMaterialLayoutDesc = nvrhi::BindingLayoutDesc()
										  .setVisibility( nvrhi::ShaderType::Pixel )
										  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )
										  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) );
		auto emissiveMaterialLayout = device->createBindingLayout( emissiveMaterialLayoutDesc );
		bindingLayouts[BINDING_LAYOUT_TEXTURE_EMISSIVE] = { uniformsLayout( BINDING_LAYOUT_TEXTURE_EMISSIVE, false ), emissiveMaterialLayout, samplerOneBindingLayout };
		bindingLayouts[BINDING_LAYOUT_TEXTURE_EMISSIVE_FOG] = { uniformsLayout( BINDING_LAYOUT_TEXTURE_EMISSIVE_FOG, false ), emissiveMaterialLayout, samplerOneBindingLayout, froxelFogLayout };
	}
	// ---- END WP-E1 ----
	// ---- TRACK K ( WP-K4 ): the G-buffer's ROUGHNESS program ( ssr_gbuffer ): set 1 the material's normal and specular; set 2
	// the normal image's own sampler ( the plain G-buffer's ) and the forward's material sampler. Its census rows: set 1 adds
	// the base colour, set 3 the BRDF table, its sampler and the counters ( Neon's design read, C: no UAV in a plain draw ) ----
	nvrhi::BindingLayoutHandle ssrSamplerLayout;
	{
		auto ssrMaterialLayoutDesc = nvrhi::BindingLayoutDesc()
									  .setVisibility( nvrhi::ShaderType::Pixel )
									  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )		// normal
									  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) );	// specular
		auto ssrMaterialLayout = device->createBindingLayout( ssrMaterialLayoutDesc );
		auto ssrCensusMaterialLayoutDesc = nvrhi::BindingLayoutDesc()
											.setVisibility( nvrhi::ShaderType::Pixel )
											.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )		// normal
											.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) )		// specular
											.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 2 ) );	// base colour
		auto ssrCensusMaterialLayout = device->createBindingLayout( ssrCensusMaterialLayoutDesc );
		auto ssrSamplerLayoutDesc = nvrhi::BindingLayoutDesc()
									 .setVisibility( nvrhi::ShaderType::Pixel )
									 .addItem( nvrhi::BindingLayoutItem::Sampler( 0 ) )		// the normal image's own
									 .addItem( nvrhi::BindingLayoutItem::Sampler( 1 ) );		// the forward's s_Material
		ssrSamplerLayout = device->createBindingLayout( ssrSamplerLayoutDesc );
		auto ssrCensusLayoutDesc = nvrhi::BindingLayoutDesc()
									.setVisibility( nvrhi::ShaderType::Pixel )
									.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 3 ) )		// the BRDF table
									.addItem( nvrhi::BindingLayoutItem::Sampler( 2 ) )			// linear clamp
									.addItem( nvrhi::BindingLayoutItem::RawBuffer_UAV( 0 ) );	// the census's counters
		auto ssrCensusLayout = device->createBindingLayout( ssrCensusLayoutDesc );
		bindingLayouts[BINDING_LAYOUT_SSR_GBUFFER] = { uniformsLayout( BINDING_LAYOUT_SSR_GBUFFER, false ), ssrMaterialLayout, ssrSamplerLayout };
		bindingLayouts[BINDING_LAYOUT_SSR_GBUFFER_SKINNED] = { uniformsLayout( BINDING_LAYOUT_SSR_GBUFFER_SKINNED, true ), ssrMaterialLayout, ssrSamplerLayout };
		bindingLayouts[BINDING_LAYOUT_SSR_CENSUS] = { uniformsLayout( BINDING_LAYOUT_SSR_CENSUS, false ), ssrCensusMaterialLayout, ssrSamplerLayout, ssrCensusLayout };
		bindingLayouts[BINDING_LAYOUT_SSR_CENSUS_SKINNED] = { uniformsLayout( BINDING_LAYOUT_SSR_CENSUS_SKINNED, true ), ssrCensusMaterialLayout, ssrSamplerLayout, ssrCensusLayout };
	}
	// ---- TRACK K end ----
	// ---- WP-DEC1 ( Wave 3A / H5 ): decalNormals G-buffer stamp layouts ( normal + mask, optional prev normals RMW ) ----
	{
		auto decalNormalsLayoutDesc = nvrhi::BindingLayoutDesc()
									  .setVisibility( nvrhi::ShaderType::Pixel )
									  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )		// normal
									  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) );		// mask
		auto decalNormalsLayout = device->createBindingLayout( decalNormalsLayoutDesc );
		auto decalNormalsRmwLayoutDesc = nvrhi::BindingLayoutDesc()
										 .setVisibility( nvrhi::ShaderType::Pixel )
										 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )		// normal
										 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) )		// mask
										 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 2 ) );	// prev _currentNormals scratch
		auto decalNormalsRmwLayout = device->createBindingLayout( decalNormalsRmwLayoutDesc );
		auto decalSamplerLayoutDesc = nvrhi::BindingLayoutDesc()
									  .setVisibility( nvrhi::ShaderType::Pixel )
									  .addItem( nvrhi::BindingLayoutItem::Sampler( 0 ) )			// normal sampler
									  .addItem( nvrhi::BindingLayoutItem::Sampler( 1 ) );			// mask sampler
		auto decalSamplerLayout = device->createBindingLayout( decalSamplerLayoutDesc );
		bindingLayouts[BINDING_LAYOUT_DECAL_NORMALS] = { uniformsLayout( BINDING_LAYOUT_DECAL_NORMALS, false ), decalNormalsLayout, decalSamplerLayout };
		bindingLayouts[BINDING_LAYOUT_DECAL_NORMALS_SKINNED] = { uniformsLayout( BINDING_LAYOUT_DECAL_NORMALS_SKINNED, true ), decalNormalsLayout, decalSamplerLayout };
		bindingLayouts[BINDING_LAYOUT_DECAL_NORMALS_RMW] = { uniformsLayout( BINDING_LAYOUT_DECAL_NORMALS_RMW, false ), decalNormalsRmwLayout, decalSamplerLayout };
		bindingLayouts[BINDING_LAYOUT_DECAL_NORMALS_RMW_SKINNED] = { uniformsLayout( BINDING_LAYOUT_DECAL_NORMALS_RMW_SKINNED, true ), decalNormalsRmwLayout, decalSamplerLayout };
	}
	// ---- END WP-DEC1 ----
	// ---- END TRACK T ----

	bindingLayouts[BINDING_LAYOUT_LEGACY] = { uniformsLayout( BINDING_LAYOUT_LEGACY, false ), defaultLayout, samplerOneBindingLayout };

	bindingLayouts[BINDING_LAYOUT_DEBUG] = { uniformsLayout( BINDING_LAYOUT_DEBUG, false ), defaultLayout, samplerOneBindingLayout };
	bindingLayouts[BINDING_LAYOUT_DEBUG_SKINNED] = { uniformsLayout( BINDING_LAYOUT_DEBUG_SKINNED, true ), defaultLayout, samplerOneBindingLayout };

	bindingLayouts[BINDING_LAYOUT_POST_PROCESS] = { uniformsLayout( BINDING_LAYOUT_POST_PROCESS, false ), defaultLayout, samplerOneBindingLayout };

	bindingLayouts[BINDING_LAYOUT_CONSTANT_BUFFER_ONLY] = { uniformsLayout( BINDING_LAYOUT_CONSTANT_BUFFER_ONLY, false ) };
	bindingLayouts[BINDING_LAYOUT_CONSTANT_BUFFER_ONLY_SKINNED] = { uniformsLayout( BINDING_LAYOUT_CONSTANT_BUFFER_ONLY_SKINNED, true ) };

	auto defaultMaterialLayoutDesc = nvrhi::BindingLayoutDesc()
									 .setVisibility( nvrhi::ShaderType::Pixel )
									 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )		// normal
									 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) )		// specular
									 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 2 ) );	// base color

	auto defaultMaterialLayout = device->createBindingLayout( defaultMaterialLayoutDesc );

	auto ambientIblLayoutDesc = nvrhi::BindingLayoutDesc()
								.setVisibility( nvrhi::ShaderType::Pixel )
								.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 3 ) )		// brdf lut
								.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 4 ) )		// ssao
								.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 7 ) )		// irradiance cube map
								.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 8 ) )	    // radiance cube map 1
								.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 9 ) )      // radiance cube map 2
								.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 10 ) )	    // radiance cube map 3
								.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 12 ) )     // depth cube
								.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 13 ) )	    // inter-probe distance, probe 1
								.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 14 ) )     // inter-probe distance, probe 2
								.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 25 ) );    // 3D cone BRDF LUT ( WP-R7 )
								
								

	auto ambientIblLayout = device->createBindingLayout( ambientIblLayoutDesc );

	// X0: the forward pass's image set - every ambientIblLayout item in its order, then the frozen C4 tail;
	// the item order is frozen, the HLSL binds each by position
	auto forwardLayoutDesc = nvrhi::BindingLayoutDesc()
							 .setVisibility( nvrhi::ShaderType::Pixel )
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 3 ) )					// brdf lut
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 4 ) )					// ssao
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 7 ) )					// irradiance cube map
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 8 ) )					// radiance cube map 1
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 9 ) )					// radiance cube map 2
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 10 ) )					// radiance cube map 3
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 12 ) )					// depth cube
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 13 ) )					// inter-probe distance, probe 1
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 14 ) )					// inter-probe distance, probe 2
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 5 ) )					// shadow atlas
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 6 ) )					// jitter
							 .addItem( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 16 ) )		// light records
							 .addItem( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 17 ) )		// atlas rows
							 .addItem( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 18 ) )		// record pool
							 .addItem( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 19 ) )		// cluster bins
							 .addItem( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 20 ) )		// tile bits
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 21 ) )					// default projection image
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 22 ) )					// point default falloff
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 23 ) )					// projected default falloff
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 24 ) )					// shadow cache atlas
							 .addItem( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 28 ) )		// light froxel rows
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 29 ) )					// light froxel atlas
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 25 ) );					// 3D cone BRDF LUT ( WP-R7 )
	auto forwardLayout = device->createBindingLayout( forwardLayoutDesc );

	auto samplerTwoBindingLayoutDesc = nvrhi::BindingLayoutDesc()
									   .setVisibility( nvrhi::ShaderType::Pixel )
									   .addItem( nvrhi::BindingLayoutItem::Sampler( 0 ) )	// (Wrap) Anisotropic sampler: normal sampler & specular sampler
									   .addItem( nvrhi::BindingLayoutItem::Sampler( 1 ) );	// (Clamp) Linear sampler: brdf lut sampler & ssao sampler
	auto samplerTwoBindingLayout = device->createBindingLayout( samplerTwoBindingLayoutDesc );

	// X0: the forward pass's five samplers, in place of the IBL pair ( C4 )
	auto samplerFiveBindingLayoutDesc = nvrhi::BindingLayoutDesc()
										.setVisibility( nvrhi::ShaderType::Pixel )
										.addItem( nvrhi::BindingLayoutItem::Sampler( 0 ) )	// material wrap
										.addItem( nvrhi::BindingLayoutItem::Sampler( 1 ) )	// LinearClamp
										.addItem( nvrhi::BindingLayoutItem::Sampler( 2 ) )	// shadow compare
										.addItem( nvrhi::BindingLayoutItem::Sampler( 3 ) )	// LinearBorder for the light images
										.addItem( nvrhi::BindingLayoutItem::Sampler( 4 ) );	// PointWrap for blue noise
	auto samplerFiveBindingLayout = device->createBindingLayout( samplerFiveBindingLayoutDesc );

	bindingLayouts[BINDING_LAYOUT_AMBIENT_LIGHTING_IBL] =
	{
		uniformsLayout( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL, false ), defaultMaterialLayout, ambientIblLayout, samplerTwoBindingLayout
	};
	bindingLayouts[BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED] =
	{
		uniformsLayout( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED, true ), defaultMaterialLayout, ambientIblLayout, samplerTwoBindingLayout
	};

	// X0: the forward light-list pass - five sets, NVRHI's cap ( uniforms + joints, material, images, samplers, fog )
	bindingLayouts[BINDING_LAYOUT_FORWARD] =
	{
		uniformsLayout( BINDING_LAYOUT_FORWARD, false ), defaultMaterialLayout, forwardLayout, samplerFiveBindingLayout, froxelFogLayout
	};
	bindingLayouts[BINDING_LAYOUT_FORWARD_SKINNED] =
	{
		uniformsLayout( BINDING_LAYOUT_FORWARD_SKINNED, true ), defaultMaterialLayout, forwardLayout, samplerFiveBindingLayout, froxelFogLayout
	};
	// ---- TRACK K ( WP-K5 ): the SSR twins' layouts: their bases' with the resolved reflections at t26, set 2's last item
	// ( LEDGER ruling 8 ); GetCurrentBindingLayout builds their sets as the bases' plus that item ----
	nvrhi::BindingLayoutHandle forwardSsrLayout;
	{
		nvrhi::BindingLayoutDesc forwardSsrLayoutDesc = forwardLayoutDesc;
		forwardSsrLayoutDesc.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 26 ) )		// _ssrResolved
							.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 36 ) );	// _froxelResolved
		forwardSsrLayout = device->createBindingLayout( forwardSsrLayoutDesc );
		nvrhi::BindingLayoutDesc ambientIblSsrLayoutDesc = ambientIblLayoutDesc;
		ambientIblSsrLayoutDesc.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 26 ) );	// _ssrResolved
		auto ambientIblSsrLayout = device->createBindingLayout( ambientIblSsrLayoutDesc );
		bindingLayouts[BINDING_LAYOUT_FORWARD_SSR] =
		{
			uniformsLayout( BINDING_LAYOUT_FORWARD_SSR, false ), defaultMaterialLayout, forwardSsrLayout, samplerFiveBindingLayout, froxelFogLayout
		};
		bindingLayouts[BINDING_LAYOUT_FORWARD_SSR_SKINNED] =
		{
			uniformsLayout( BINDING_LAYOUT_FORWARD_SSR_SKINNED, true ), defaultMaterialLayout, forwardSsrLayout, samplerFiveBindingLayout, froxelFogLayout
		};
		bindingLayouts[BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR] =
		{
			uniformsLayout( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR, false ), defaultMaterialLayout, ambientIblSsrLayout, samplerTwoBindingLayout
		};
		bindingLayouts[BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED] =
		{
			uniformsLayout( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED, true ), defaultMaterialLayout, ambientIblSsrLayout, samplerTwoBindingLayout
		};
	}
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): Forward+ SSS layouts (+t27 StructuredBuffer<sssProfile_t> in Set 2) ----
	{
		nvrhi::BindingLayoutDesc forwardSssLayoutDesc = forwardLayoutDesc;
		forwardSssLayoutDesc.addItem( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 27 ) );
		auto forwardSssLayout = device->createBindingLayout( forwardSssLayoutDesc );
		bindingLayouts[BINDING_LAYOUT_FORWARD_SSS] =
		{
			uniformsLayout( BINDING_LAYOUT_FORWARD_SSS, false ), defaultMaterialLayout, forwardSssLayout, samplerFiveBindingLayout, froxelFogLayout
		};
		bindingLayouts[BINDING_LAYOUT_FORWARD_SSS_SKINNED] =
		{
			uniformsLayout( BINDING_LAYOUT_FORWARD_SSS_SKINNED, true ), defaultMaterialLayout, forwardSssLayout, samplerFiveBindingLayout, froxelFogLayout
		};
	}
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- WP-J15 & WP-J25 ( Wave 4C ): unified refractive / frosted / hero-mirror layouts ----
	{
		auto refractTextureLayoutDesc = nvrhi::BindingLayoutDesc()
										.setVisibility( nvrhi::ShaderType::Pixel )
										.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )		// t0: captured HDR scene
										.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) )		// t1: normal map
										.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 2 ) )		// t2: _cszBuffer mip 0
										.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 3 ) )		// t3: _currentRenderFrost
										.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 4 ) );		// t4: _mirrorRender0
		auto refractTextureLayout = device->createBindingLayout( refractTextureLayoutDesc );
		bindingLayouts[BINDING_LAYOUT_REFRACT] =
		{
			uniformsLayout( BINDING_LAYOUT_REFRACT, false ), refractTextureLayout, samplerTwoBindingLayout
		};
		bindingLayouts[BINDING_LAYOUT_REFRACT_SKINNED] =
		{
			uniformsLayout( BINDING_LAYOUT_REFRACT_SKINNED, true ), refractTextureLayout, samplerTwoBindingLayout
		};
		bindingLayouts[BINDING_LAYOUT_REFRACT_FOG] =
		{
			uniformsLayout( BINDING_LAYOUT_REFRACT_FOG, false ), refractTextureLayout, samplerTwoBindingLayout, froxelFogLayout
		};
		bindingLayouts[BINDING_LAYOUT_REFRACT_SKINNED_FOG] =
		{
			uniformsLayout( BINDING_LAYOUT_REFRACT_SKINNED_FOG, true ), refractTextureLayout, samplerTwoBindingLayout, froxelFogLayout
		};
	}
	// ---- END WP-J15 & WP-J25 ----
	// ---- TRACK K end ----
	// ---- WP-PPR2 ( Wave 3C ): translucent planar PPR forward layout ( base forward + t26 hiZ, t33 atlas, t34 scene color, t35 trans data ) ----
	{
		nvrhi::BindingLayoutDesc forwardTransPprLayoutDesc = forwardLayoutDesc;
		forwardTransPprLayoutDesc.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 26 ) )				// _cszBuffer mip 0
								 .addItem( nvrhi::BindingLayoutItem::RawBuffer_SRV( 33 ) )			// _pprTransAtlas
								 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 34 ) )			// t_PprCurrentColor
								 .addItem( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 35 ) )	// _pprTransData
								 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 36 ) );			// _froxelResolved
		auto forwardTransPprLayout = device->createBindingLayout( forwardTransPprLayoutDesc );
		bindingLayouts[BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR] =
		{
			uniformsLayout( BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR, false ), defaultMaterialLayout, forwardTransPprLayout, samplerFiveBindingLayout, froxelFogLayout
		};
		bindingLayouts[BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR_SKINNED] =
		{
			uniformsLayout( BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR_SKINNED, true ), defaultMaterialLayout, forwardTransPprLayout, samplerFiveBindingLayout, froxelFogLayout
		};
	}
	// ---- END WP-PPR2 ----
	// ---- WP-DL0 ( Wave 3D ): One-Pass Dual-Layer PBR G-buffer & Forward layouts (+t30..t32 in Set 1) ----
	{
		auto defaultMaterialDualLayoutDesc = defaultMaterialLayoutDesc;
		defaultMaterialDualLayoutDesc.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 30 ) )	// Layer-B normal
									 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 31 ) )	// Layer-B specular/rmaod
									 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 32 ) );	// Layer-B base color
		auto defaultMaterialDualLayout = device->createBindingLayout( defaultMaterialDualLayoutDesc );

		bindingLayouts[BINDING_LAYOUT_GBUFFER_DUAL] =
		{
			uniformsLayout( BINDING_LAYOUT_GBUFFER_DUAL, false ), defaultMaterialDualLayout, ssrSamplerLayout
		};
		bindingLayouts[BINDING_LAYOUT_FORWARD_DUAL] =
		{
			uniformsLayout( BINDING_LAYOUT_FORWARD_DUAL, false ), defaultMaterialDualLayout, forwardSsrLayout, samplerFiveBindingLayout, froxelFogLayout
		};
	}
	// ---- END WP-DL0 ----

	auto blitLayoutDesc = nvrhi::BindingLayoutDesc()
						  .setVisibility( nvrhi::ShaderType::All )
						  .addItem( nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ) ); // blit constants

	bindingLayouts[BINDING_LAYOUT_BLIT] = { device->createBindingLayout( blitLayoutDesc ) };

	auto interactionBindingLayoutDesc = nvrhi::BindingLayoutDesc()
										.setVisibility( nvrhi::ShaderType::Pixel )
										.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 3 ) )	// light falloff
										.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 4 ) );	// light projection

	auto interactionBindingLayout = device->createBindingLayout( interactionBindingLayoutDesc );

	bindingLayouts[BINDING_LAYOUT_DRAW_INTERACTION] =
	{
		uniformsLayout( BINDING_LAYOUT_DRAW_INTERACTION, false ), defaultMaterialLayout, interactionBindingLayout, samplerTwoBindingLayout
	};
	bindingLayouts[BINDING_LAYOUT_DRAW_INTERACTION_SKINNED] =
	{
		uniformsLayout( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED, true ), defaultMaterialLayout, interactionBindingLayout, samplerTwoBindingLayout
	};
	// ---- TRACK V ( V5 ): their fog twins, the fog set as the fifth, as X0's SM twins ( D35, D83 ) ----
	bindingLayouts[BINDING_LAYOUT_DRAW_INTERACTION_FOG] =
	{
		uniformsLayout( BINDING_LAYOUT_DRAW_INTERACTION_FOG, false ), defaultMaterialLayout, interactionBindingLayout, samplerTwoBindingLayout, froxelFogLayout
	};
	bindingLayouts[BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG] =
	{
		uniformsLayout( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG, true ), defaultMaterialLayout, interactionBindingLayout, samplerTwoBindingLayout, froxelFogLayout
	};
	// ---- END TRACK V ----

	auto interactionSmBindingLayoutDesc = nvrhi::BindingLayoutDesc()
										  .setVisibility( nvrhi::ShaderType::Pixel )
										  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 3 ) ) // light falloff
										  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 4 ) ) // light projection
										  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 5 ) ) // shadow map array
										  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 6 ) ) // jitter
										  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 7 ) ); // shadow cache atlas

	auto interactionSmBindingLayout = device->createBindingLayout( interactionSmBindingLayoutDesc );

	auto samplerFourBindingLayoutDesc = nvrhi::BindingLayoutDesc()
										.setVisibility( nvrhi::ShaderType::Pixel )
										.addItem( nvrhi::BindingLayoutItem::Sampler( 0 ) )	 // material
										.addItem( nvrhi::BindingLayoutItem::Sampler( 1 ) )	 // lighting
										.addItem( nvrhi::BindingLayoutItem::Sampler( 2 ) )	 // shadow compare
										.addItem( nvrhi::BindingLayoutItem::Sampler( 3 ) );	 // blue noise for shadow jitter
	auto samplerFourBindingLayout = device->createBindingLayout( samplerFourBindingLayoutDesc );

	bindingLayouts[BINDING_LAYOUT_DRAW_INTERACTION_SM] =
	{
		uniformsLayout( BINDING_LAYOUT_DRAW_INTERACTION_SM, false ), defaultMaterialLayout, interactionSmBindingLayout, samplerFourBindingLayout
	};
	bindingLayouts[BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED] =
	{
		uniformsLayout( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED, true ), defaultMaterialLayout, interactionSmBindingLayout, samplerFourBindingLayout
	};

	// X0: the fog twins of the shadow-mapped interactions - the fog set as the fifth, at NVRHI's cap
	bindingLayouts[BINDING_LAYOUT_INTERACTION_SM_FOG] =
	{
		uniformsLayout( BINDING_LAYOUT_INTERACTION_SM_FOG, false ), defaultMaterialLayout, interactionSmBindingLayout, samplerFourBindingLayout, froxelFogLayout
	};
	bindingLayouts[BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG] =
	{
		uniformsLayout( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG, true ), defaultMaterialLayout, interactionSmBindingLayout, samplerFourBindingLayout, froxelFogLayout
	};

	// ---- TRACK L ( WP-L1 ): interactionSM light froxel twins (+t8/t9 in set 2, +s4 LinearClamp in set 3) ----
	auto interactionSmLightFroxelBindingLayoutDesc = interactionSmBindingLayoutDesc;
	interactionSmLightFroxelBindingLayoutDesc.addItem( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 8 ) );
	interactionSmLightFroxelBindingLayoutDesc.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 9 ) );
	auto interactionSmLightFroxelBindingLayout = device->createBindingLayout( interactionSmLightFroxelBindingLayoutDesc );

	auto samplerFiveSmBindingLayoutDesc = samplerFourBindingLayoutDesc;
	samplerFiveSmBindingLayoutDesc.addItem( nvrhi::BindingLayoutItem::Sampler( 4 ) );
	auto samplerFiveSmBindingLayout = device->createBindingLayout( samplerFiveSmBindingLayoutDesc );

	bindingLayouts[BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL] =
	{
		uniformsLayout( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL, false ), defaultMaterialLayout, interactionSmLightFroxelBindingLayout, samplerFiveSmBindingLayout
	};
	bindingLayouts[BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED] =
	{
		uniformsLayout( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED, true ), defaultMaterialLayout, interactionSmLightFroxelBindingLayout, samplerFiveSmBindingLayout
	};
	bindingLayouts[BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG] =
	{
		uniformsLayout( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG, false ), defaultMaterialLayout, interactionSmLightFroxelBindingLayout, samplerFiveSmBindingLayout, froxelFogLayout
	};
	bindingLayouts[BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG] =
	{
		uniformsLayout( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG, true ), defaultMaterialLayout, interactionSmLightFroxelBindingLayout, samplerFiveSmBindingLayout, froxelFogLayout
	};
	// ---- TRACK L end ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): interactionSM SSS layouts (+t27 StructuredBuffer<sssProfile_t> in Set 2) ----
	auto interactionSmSssBindingLayoutDesc = interactionSmLightFroxelBindingLayoutDesc;
	interactionSmSssBindingLayoutDesc.addItem( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 27 ) );
	auto interactionSmSssBindingLayout = device->createBindingLayout( interactionSmSssBindingLayoutDesc );
	bindingLayouts[BINDING_LAYOUT_INTERACTION_SM_SSS] =
	{
		uniformsLayout( BINDING_LAYOUT_INTERACTION_SM_SSS, false ), defaultMaterialLayout, interactionSmSssBindingLayout, samplerFiveSmBindingLayout
	};
	bindingLayouts[BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED] =
	{
		uniformsLayout( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED, true ), defaultMaterialLayout, interactionSmSssBindingLayout, samplerFiveSmBindingLayout
	};
	bindingLayouts[BINDING_LAYOUT_INTERACTION_SM_SSS_FOG] =
	{
		uniformsLayout( BINDING_LAYOUT_INTERACTION_SM_SSS_FOG, false ), defaultMaterialLayout, interactionSmSssBindingLayout, samplerFiveSmBindingLayout, froxelFogLayout
	};
	bindingLayouts[BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG] =
	{
		uniformsLayout( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG, true ), defaultMaterialLayout, interactionSmSssBindingLayout, samplerFiveSmBindingLayout, froxelFogLayout
	};
	// ---- END WP-SSS0/1 + WP-J14 ----

	auto fogBindingLayoutDesc = nvrhi::BindingLayoutDesc()
								.setVisibility( nvrhi::ShaderType::Pixel )
								.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )
								.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) );

	auto fogBindingLayout = device->createBindingLayout( fogBindingLayoutDesc );

	bindingLayouts[BINDING_LAYOUT_FOG] =
	{
		uniformsLayout( BINDING_LAYOUT_FOG, false ), fogBindingLayout, samplerTwoBindingLayout
	};
	bindingLayouts[BINDING_LAYOUT_FOG_SKINNED] =
	{
		uniformsLayout( BINDING_LAYOUT_FOG_SKINNED, true ), fogBindingLayout, samplerTwoBindingLayout
	};

	auto blendLightBindingLayoutDesc = nvrhi::BindingLayoutDesc()
									   .setVisibility( nvrhi::ShaderType::Pixel )
									   .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) ) // light 1
									   .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) ); // light 2

	auto blendLightBindingLayout = device->createBindingLayout( blendLightBindingLayoutDesc );

	bindingLayouts[BINDING_LAYOUT_BLENDLIGHT] =
	{
		uniformsLayout( BINDING_LAYOUT_BLENDLIGHT, false ), blendLightBindingLayout, samplerOneBindingLayout
	};
	bindingLayouts[BINDING_LAYOUT_BLENDLIGHT_SKINNED] =
	{
		uniformsLayout( BINDING_LAYOUT_BLENDLIGHT_SKINNED, true ), blendLightBindingLayout, samplerOneBindingLayout
	};

	auto pp3DLayoutItem = layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_INGAME].cbStatic ? nvrhi::BindingLayoutItem::ConstantBuffer( 0 ) : nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 );

	if( layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_INGAME].pcEnabled )
	{
		pp3DLayoutItem = nvrhi::BindingLayoutItem::PushConstants( 0, layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_INGAME].rpBufSize );
	}

	auto pp3DBindingLayout = nvrhi::BindingLayoutDesc()
							 .setVisibility( nvrhi::ShaderType::All )
							 .addItem( pp3DLayoutItem )
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )		// HDR _currentRender
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) )		// normal map
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 2 ) )		// mask
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 3 ) );	// Wave 4D (AVBOIT): optional 3D transmittance volume for heatHaze

	bindingLayouts[BINDING_LAYOUT_POST_PROCESS_INGAME] = { device->createBindingLayout( pp3DBindingLayout ), samplerOneBindingLayout };

	auto ppFxLayoutItem = layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_FINAL].cbStatic ? nvrhi::BindingLayoutItem::ConstantBuffer( 0 ) : nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 );

	if( layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_FINAL].pcEnabled )
	{
		ppFxLayoutItem = nvrhi::BindingLayoutItem::PushConstants( 0, layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_FINAL].rpBufSize );
	}

	auto ppFxBindingLayout = nvrhi::BindingLayoutDesc()
							 .setVisibility( nvrhi::ShaderType::All )
							 .addItem( ppFxLayoutItem )
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )		// LDR _currentRender
							 .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) );	// _blueNoise

	bindingLayouts[BINDING_LAYOUT_POST_PROCESS_FINAL] = { device->createBindingLayout( ppFxBindingLayout ), samplerTwoBindingLayout };

	auto ppCrtLayoutItem = layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_CRT].cbStatic ? nvrhi::BindingLayoutItem::ConstantBuffer( 0 ) : nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 );

	if( layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_CRT].pcEnabled )
	{
		ppCrtLayoutItem = nvrhi::BindingLayoutItem::PushConstants( 0, layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_CRT].rpBufSize );
	}

	auto ppCrtBindingLayout = nvrhi::BindingLayoutDesc()
							  .setVisibility( nvrhi::ShaderType::All )
							  .addItem( ppCrtLayoutItem )
							  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )	// LDR _currentRender
							  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) );	// _blueNoise

	bindingLayouts[BINDING_LAYOUT_POST_PROCESS_CRT] = { device->createBindingLayout( ppCrtBindingLayout ), samplerTwoBindingLayout };

	auto ppFx2LayoutItem = layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_FINAL2].cbStatic ? nvrhi::BindingLayoutItem::ConstantBuffer( 0 ) : nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 );

	if( layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_FINAL2].pcEnabled )
	{
		ppFx2LayoutItem = nvrhi::BindingLayoutItem::PushConstants( 0, layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_FINAL2].rpBufSize );
	}

	auto ppFx2BindingLayout = nvrhi::BindingLayoutDesc()
							  .setVisibility( nvrhi::ShaderType::All )
							  .addItem( ppFx2LayoutItem )
							  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )	// LDR _currentRender
							  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) )	// _blueNoise
							  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 2 ) )	// _currentNormals
							  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 3 ) );	// _currentDepth

	bindingLayouts[BINDING_LAYOUT_POST_PROCESS_FINAL2] = { device->createBindingLayout( ppFx2BindingLayout ), samplerTwoBindingLayout };

	auto normalCubeBindingLayoutDesc = nvrhi::BindingLayoutDesc()
									   .setVisibility( nvrhi::ShaderType::Pixel )
									   .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )	// cube map
									   .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) );	// normal map

	auto normalCubeBindingLayout = device->createBindingLayout( normalCubeBindingLayoutDesc );

	bindingLayouts[BINDING_LAYOUT_NORMAL_CUBE] =
	{
		uniformsLayout( BINDING_LAYOUT_NORMAL_CUBE, false ), normalCubeBindingLayout, samplerOneBindingLayout
	};
	bindingLayouts[BINDING_LAYOUT_NORMAL_CUBE_SKINNED] =
	{
		uniformsLayout( BINDING_LAYOUT_NORMAL_CUBE_SKINNED, true ), normalCubeBindingLayout, samplerOneBindingLayout
	};

	auto octahedronCubeBindingLayoutDesc = nvrhi::BindingLayoutDesc()
										   .setVisibility( nvrhi::ShaderType::Pixel )
										   .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )	// normal map
										   .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) )	// HDR _currentRender
										   .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 2 ) )	// _currentNormals
										   .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 3 ) )	// _currentDepth
										   .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 4 ) )	// radiance cube map 1
										   .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 5 ) )	// radiance cube map 2
										   .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 6 ) );	// radiance cube map 3

	auto octahedronCubeBindingLayout = device->createBindingLayout( octahedronCubeBindingLayoutDesc );

	bindingLayouts[BINDING_LAYOUT_OCTAHEDRON_CUBE] =
	{
		uniformsLayout( BINDING_LAYOUT_OCTAHEDRON_CUBE, false ),  octahedronCubeBindingLayout, samplerTwoBindingLayout
	};
	bindingLayouts[BINDING_LAYOUT_OCTAHEDRON_CUBE_SKINNED] =
	{
		uniformsLayout( BINDING_LAYOUT_OCTAHEDRON_CUBE_SKINNED, true ),  octahedronCubeBindingLayout, samplerTwoBindingLayout
	};

	auto binkVideoLayoutItem = layoutTypeAttributes[BINDING_LAYOUT_BINK_VIDEO].cbStatic ? nvrhi::BindingLayoutItem::ConstantBuffer( 0 ) : nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 );

	if( layoutTypeAttributes[BINDING_LAYOUT_BINK_VIDEO].pcEnabled )
	{
		binkVideoLayoutItem = nvrhi::BindingLayoutItem::PushConstants( 0, layoutTypeAttributes[BINDING_LAYOUT_BINK_VIDEO].rpBufSize );
	}

	auto binkVideoBindingLayout = nvrhi::BindingLayoutDesc()
								  .setVisibility( nvrhi::ShaderType::All )
								  .addItem( binkVideoLayoutItem )
								  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )	// image Y
								  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) )	// image Cr
								  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 2 ) );	// image Cb

	bindingLayouts[BINDING_LAYOUT_BINK_VIDEO] = { device->createBindingLayout( binkVideoBindingLayout ), samplerOneBindingLayout };

	auto motionVectorsLayoutItem = layoutTypeAttributes[BINDING_LAYOUT_TAA_MOTION_VECTORS].cbStatic ? nvrhi::BindingLayoutItem::ConstantBuffer( 0 ) : nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 );

	if( layoutTypeAttributes[BINDING_LAYOUT_TAA_MOTION_VECTORS].pcEnabled )
	{
		motionVectorsLayoutItem = nvrhi::BindingLayoutItem::PushConstants( 0, layoutTypeAttributes[BINDING_LAYOUT_TAA_MOTION_VECTORS].rpBufSize );
	}

	auto motionVectorsBindingLayout = nvrhi::BindingLayoutDesc()
									  .setVisibility( nvrhi::ShaderType::All )
									  .addItem( motionVectorsLayoutItem )
									  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) )	// HDR _currentRender
									  .addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) );	// _currentDepth

	bindingLayouts[BINDING_LAYOUT_TAA_MOTION_VECTORS] = { device->createBindingLayout( motionVectorsBindingLayout ), samplerOneBindingLayout };

	bindingLayouts[BINDING_LAYOUT_TAA_RESOLVE] = { };

	// SRS - allocate static/volatile constant buffers after renderparm buffer sizes are defined for each binding layout type
	//	   - allocate constant buffers only when needed, i.e. when push constants are not enabled for binding layout type
	//puncho start - R1.2: buffers keep this capacity until backend reinitialization; later sets affect only the next Init
	const int requestedVersions = r_renderParmVersions.GetInteger();
	const int versions = idMath::CeilPowerOfTwo( requestedVersions );
	assert( idMath::IsPowerOfTwo( versions ) && versions >= ( 1 << RENDER_PARM_MIN_BITS ) && versions <= ( 1 << RENDER_PARM_MAX_BITS ) );
	common->Printf( "render-parm versions: %d requested, %d effective\n", requestedVersions, versions );
	const uint64 alignment = deviceManager->GetVolatileConstantBufferAlignment();
	int volatileCount = 0;
	uint64 familyBytes = 0;	// aligned bytes of one version of every non-skinned volatile buffer
	uint64 totalBytes = 0;
	uint32 skinnedVersions = 0;	//puncho - R1 close: the skinned descs' actual maxVersions, for the bytes line
	//puncho end
	for( int i = 0; i < NUM_BINDING_LAYOUTS; i++ )
	{
		// X0: a seam layout got no RenderParams buffer until its track's first builtins[] row ( every seam layout has rows
		// since V5 ).
		// ---- TRACK F: the forward layouts have builtins since F2 and take their RenderParams buffer ----
		// ---- END TRACK F ----
		// ---- TRACK V ( V5e, review O2-1 ): a fog twin layout takes its base's buffer, below: no ring of its own ( 8192
		// versions of host-visible memory on Vulkan ) ----
		if( FroxelFogParmRing( i ) != i )
		{
			continue;
		}
		// ---- END TRACK V ----
		if( !renderProgManager.layoutTypeAttributes[i].pcEnabled )
		{
			nvrhi::BufferDesc constantBufferDesc;
			//puncho start - R1 close: named layouts select the skinned capacity and accounting
			bool skinned = false;
			for( int j = 0; j < ( int )ARRAY_COUNT( rpSkinnedLayoutTypes ); j++ )
			{
				if( rpSkinnedLayoutTypes[ j ] == ( bindingLayoutType_t )i )
				{
					skinned = true;
					break;
				}
			}
			// the preflight's stride and versions, which the created desc must repeat
			int layoutVersions = 0;
			uint64 stride = 0;
			//puncho end

			// SRS - allocate static constant buffer for specific binding layouts, otherwise volatile
			if( layoutTypeAttributes[i].cbStatic )
			{
				constantBufferDesc = nvrhi::utils::CreateStaticConstantBufferDesc( layoutTypeAttributes[i].rpBufSize, va( "RenderParams_%d", i ) );
				constantBufferDesc.initialState = nvrhi::ResourceStates::ConstantBuffer;
				constantBufferDesc.keepInitialState = true;
			}
			else
			{
				//puncho start - R1.2: preflight every version's dynamic offset before allocating versioned storage
				layoutVersions = skinned ? ( 1 << RENDER_PARM_SKINNED_BITS ) : versions;
				if( alignment != 0 )
				{
					// nvrhi narrows each dynamic offset version * stride to uint32 (vulkan-resource-bindings.cpp:919-922);
					// uint32 size and alignment below 2^32 and versions below 2^19 keep this uint64 arithmetic exact
					stride = ( ( uint64 )layoutTypeAttributes[i].rpBufSize + alignment - 1 ) & ~( alignment - 1 );
					if( ( uint64 )( layoutVersions - 1 ) * stride >= UINT32_MAX )
					{
						common->FatalError( "render-parm dynamic offset exceeds uint32" );
					}
				}
				constantBufferDesc = nvrhi::utils::CreateVolatileConstantBufferDesc( layoutTypeAttributes[i].rpBufSize, va( "RenderParams_%d", i ), layoutVersions );
				//puncho end
			}

			constantBuffer[i] = device->createBuffer( constantBufferDesc );
			//puncho start - R1.2: refuse positive-size allocation failures before use; nvrhi's zero-size NULL stays allowed
			if( constantBuffer[i] == NULL && layoutTypeAttributes[i].rpBufSize > 0 )
			{
				common->FatalError( "render-parm buffer allocation failed" );
			}
			if( constantBuffer[i] != NULL && !layoutTypeAttributes[i].cbStatic )
			{
				const nvrhi::BufferDesc& actual = constantBuffer[i]->getDesc();
				//puncho start - R1 close: the preflight guarded the engine's stride and versions; nvrhi's desc must be the same
				if( alignment != 0 && ( actual.byteSize != stride || actual.maxVersions != ( uint32 )layoutVersions ) )
				{
					common->FatalError( "render-parm buffer desc differs from preflight" );
				}
				//puncho end
				volatileCount++;
				totalBytes += actual.byteSize * actual.maxVersions;	// Vulkan's desc holds the aligned stride
				if( !skinned )
				{
					familyBytes += actual.byteSize;
				}
				else
				{
					skinnedVersions = actual.maxVersions;	//puncho - R1 close
				}
			}
			//puncho end
		}
	}

	//puncho start - R1.2: report allocated versioned storage only on APIs that keep it
	if( alignment != 0 )
	{
		common->Printf( "render-parm buffers: %d volatile, %d + %d versions, alignment %u B, %llu B/family-version, %llu B (%.1f MiB)\n",
						volatileCount, versions, ( int )skinnedVersions, ( unsigned int )alignment, ( unsigned long long )familyBytes,
						( unsigned long long )totalBytes, ( double )totalBytes / ( 1024.0 * 1024.0 ) );
	}
	//puncho end

	// ---- TRACK V ( V5e, review O2-1 ): the fog twins' buffers are their bases' ----
	for( int i = 0; i < NUM_BINDING_LAYOUTS; i++ )
	{
		constantBuffer[i] = constantBuffer[ FroxelFogParmRing( i ) ];
	}
	// ---- END TRACK V ----

	// SRS - added support for runtime configuration of push constants
#define usePushConstants( layoutType ) ( layoutTypeAttributes[layoutType].pcEnabled ? "1" : "0" )

	// ---- TRACK F ( F3, D51 ): the run-time choice of the forward programs' USE_WAVE_OPS row ----
	// Both rows are compiled ( shaders.cfg ) and draw the same picture: with the intrinsics the Z-bin loop walks the
	// union of a wave's bits, so every record index the wave visits is uniform ( lightloop.inc.hlsl ). The device
	// says whether a pixel shader may use them; the cvar is the way back to the row without
	const char* useWaveOps = ( r_forwardWaveOps.GetBool() && deviceManager->GetWaveOpsSupported() ) ? "1" : "0";
	common->Printf( "forward light loop: wave intrinsics %s ( device %s, r_forwardWaveOps %d )\n", useWaveOps[0] == '1' ? "on" : "off", deviceManager->GetWaveOpsSupported() ? "yes" : "no", r_forwardWaveOps.GetInteger() );
	// ---- END TRACK F ----

	// RB: added checks for GPU skinning
	struct builtinShaders_t
	{
		int						index;
		const char*				name;
		const char*				nameOutSuffix;
		idList<shaderMacro_t>	macros;
		bool					requireGPUSkinningSupport;
		rpStage_t				stages;
		vertexLayoutType_t		layout;
		bindingLayoutType_t		bindingLayout;
		//bindingLayoutType_t		bindingLayout2;
	} builtins[] =
	{
		{ BUILTIN_GUI, "builtin/gui", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DEFAULT ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DEFAULT },
		{ BUILTIN_COLOR, "builtin/color", "", { { "USE_GPU_SKINNING", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_CONSTANT_BUFFER_ONLY ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_CONSTANT_BUFFER_ONLY },

		{ BUILTIN_COLOR_SKINNED, "builtin/color", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_CONSTANT_BUFFER_ONLY_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_CONSTANT_BUFFER_ONLY_SKINNED },
		{ BUILTIN_VERTEX_COLOR, "builtin/vertex_color", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_CONSTANT_BUFFER_ONLY ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_CONSTANT_BUFFER_ONLY },

		{ BUILTIN_AMBIENT_LIGHTING_IBL, "builtin/lighting/ambient_lighting_IBL", "", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_SKINNED, "builtin/lighting/ambient_lighting_IBL", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_PBR, "builtin/lighting/ambient_lighting_IBL", "_PBR", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_PBR_SKINNED, "builtin/lighting/ambient_lighting_IBL", "_PBR_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED },

		{ BUILTIN_AMBIENT_LIGHTGRID_IBL, "builtin/lighting/ambient_lightgrid_IBL", "", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_SKINNED, "builtin/lighting/ambient_lightgrid_IBL", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_PBR, "builtin/lighting/ambient_lightgrid_IBL", "_PBR", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_PBR_SKINNED, "builtin/lighting/ambient_lightgrid_IBL", "_PBR_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED },

		{ BUILTIN_SMALL_GEOMETRY_BUFFER, "builtin/gbuffer", "", { { "USE_GPU_SKINNING", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_GBUFFER ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_GBUFFER },
		{ BUILTIN_SMALL_GEOMETRY_BUFFER_SKINNED, "builtin/gbuffer", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_GBUFFER_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_GBUFFER_SKINNED },

		{ BUILTIN_TEXTURED, "builtin/texture", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE },
		{ BUILTIN_TEXTURE_VERTEXCOLOR, "builtin/texture_color", "", { { "USE_GPU_SKINNING", "0" }, {"USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE },
		{ BUILTIN_TEXTURE_VERTEXCOLOR_SRGB, "builtin/texture_color", "_sRGB", { { "USE_GPU_SKINNING", "0" }, {"USE_SRGB", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE },
		{ BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED, "builtin/texture_color", "_skinned", { { "USE_GPU_SKINNING", "1" }, {"USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE_SKINNED },
		{ BUILTIN_TEXTURE_TEXGEN_VERTEXCOLOR, "builtin/texture_color_texgen", "", { { "USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXGEN ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXGEN },
		{ BUILTIN_TEXTURE_TEXGEN_VERTEXCOLOR_SRGB, "builtin/texture_color_texgen", "_sRGB", { { "USE_SRGB", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXGEN ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXGEN },

		{ BUILTIN_INTERACTION, "builtin/lighting/interaction", "", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION },
		{ BUILTIN_INTERACTION_SKINNED, "builtin/lighting/interaction", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED },

		{ BUILTIN_INTERACTION_AMBIENT, "builtin/lighting/interactionAmbient", "", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION },
		{ BUILTIN_INTERACTION_AMBIENT_SKINNED, "builtin/lighting/interactionAmbient", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED },

		// PBR variants
		{ BUILTIN_PBR_INTERACTION, "builtin/lighting/interaction", "_PBR", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION },
		{ BUILTIN_PBR_INTERACTION_SKINNED, "builtin/lighting/interaction", "_skinned_PBR", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED },

		{ BUILTIN_PBR_INTERACTION_AMBIENT, "builtin/lighting/interactionAmbient", "_PBR", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION },
		{ BUILTIN_PBR_INTERACTION_AMBIENT_SKINNED, "builtin/lighting/interactionAmbient", "_skinned_PBR", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED },

		// regular shadow mapping
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT, "builtin/lighting/interactionSM", "_spot", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED, "builtin/lighting/interactionSM", "_spot_skinned", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },

		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT, "builtin/lighting/interactionSM", "_point", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_SKINNED, "builtin/lighting/interactionSM", "_point_skinned", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },

		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL, "builtin/lighting/interactionSM", "_parallel", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED, "builtin/lighting/interactionSM", "_parallel_skinned", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },

		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT, "builtin/lighting/interactionSM", "_spot_PBR", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED, "builtin/lighting/interactionSM", "_spot_skinned_PBR", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },

		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT, "builtin/lighting/interactionSM", "_point_PBR", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED, "builtin/lighting/interactionSM", "_point_skinned_PBR", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },

		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL, "builtin/lighting/interactionSM", "_parallel_PBR", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED, "builtin/lighting/interactionSM", "_parallel_skinned_PBR", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },

		// shadow mapping using a big atlas
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT, "builtin/lighting/interactionSM", "_atlas_spot", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED, "builtin/lighting/interactionSM", "_atlas_spot_skinned", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },

		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT, "builtin/lighting/interactionSM", "_atlas_point", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_SKINNED, "builtin/lighting/interactionSM", "_atlas_point_skinned", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },

		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL, "builtin/lighting/interactionSM", "_atlas_parallel", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED, "builtin/lighting/interactionSM", "_atlas_parallel_skinned", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },

		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT, "builtin/lighting/interactionSM", "_atlas_spot_PBR", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED, "builtin/lighting/interactionSM", "_atlas_spot_skinned_PBR", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },

		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT, "builtin/lighting/interactionSM", "_atlas_point_PBR", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED, "builtin/lighting/interactionSM", "_atlas_point_skinned_PBR", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },

		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL, "builtin/lighting/interactionSM", "_atlas_parallel_PBR", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_PBR", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },

		// debug stuff
		{ BUILTIN_DEBUG_LIGHTGRID, "builtin/debug/lightgrid", "", { { "USE_GPU_SKINNING", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DEBUG ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DEBUG },
		{ BUILTIN_DEBUG_LIGHTGRID_SKINNED, "builtin/debug/lightgrid", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DEBUG_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DEBUG_SKINNED },

		{ BUILTIN_DEBUG_OCTAHEDRON, "builtin/debug/octahedron", "", { { "USE_GPU_SKINNING", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DEFAULT ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DEFAULT },
		{ BUILTIN_DEBUG_OCTAHEDRON_SKINNED, "builtin/debug/octahedron", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DEFAULT_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DEFAULT_SKINNED },

		{ BUILTIN_ENVIRONMENT, "builtin/legacy/environment", "", { { "USE_GPU_SKINNING", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DEFAULT ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DEFAULT },
		{ BUILTIN_ENVIRONMENT_SKINNED, "builtin/legacy/environment", "_skinned",  { { "USE_GPU_SKINNING", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DEFAULT_SKINNED ) } }, true , SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DEFAULT_SKINNED },
		{ BUILTIN_BUMPY_ENVIRONMENT, "builtin/legacy/bumpyenvironment", "", { { "USE_GPU_SKINNING", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_NORMAL_CUBE ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_NORMAL_CUBE },
		{ BUILTIN_BUMPY_ENVIRONMENT_SKINNED, "builtin/legacy/bumpyenvironment", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_NORMAL_CUBE_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_NORMAL_CUBE_SKINNED },
		{ BUILTIN_BUMPY_ENVIRONMENT2, "builtin/legacy/bumpyenvironment2", "", { { "USE_GPU_SKINNING", "0" }, { "USE_SSR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_OCTAHEDRON_CUBE ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_OCTAHEDRON_CUBE },
		{ BUILTIN_BUMPY_ENVIRONMENT2_SKINNED, "builtin/legacy/bumpyenvironment2", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_SSR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_OCTAHEDRON_CUBE_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_OCTAHEDRON_CUBE_SKINNED },
		{ BUILTIN_BUMPY_ENVIRONMENT2_SSR, "builtin/legacy/bumpyenvironment2", "_SSR", { { "USE_GPU_SKINNING", "0" }, { "USE_SSR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_OCTAHEDRON_CUBE ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_OCTAHEDRON_CUBE },
		{ BUILTIN_BUMPY_ENVIRONMENT2_SSR_SKINNED, "builtin/legacy/bumpyenvironment2", "_SSR_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_SSR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_OCTAHEDRON_CUBE_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_OCTAHEDRON_CUBE_SKINNED },

		{ BUILTIN_DEPTH, "builtin/depth", "", { { "USE_GPU_SKINNING", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_CONSTANT_BUFFER_ONLY ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_CONSTANT_BUFFER_ONLY },
		{ BUILTIN_DEPTH_SKINNED, "builtin/depth", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_CONSTANT_BUFFER_ONLY_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_CONSTANT_BUFFER_ONLY_SKINNED },

		{ BUILTIN_BLENDLIGHT, "builtin/fog/blendlight", "",  { { "USE_GPU_SKINNING", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_BLENDLIGHT ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_BLENDLIGHT },
		{ BUILTIN_BLENDLIGHT_SKINNED, "builtin/fog/blendlight", "_skinned",  { { "USE_GPU_SKINNING", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_BLENDLIGHT_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_BLENDLIGHT_SKINNED },
		{ BUILTIN_FOG, "builtin/fog/fog", "", { { "USE_GPU_SKINNING", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_FOG ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FOG },
		{ BUILTIN_FOG_SKINNED, "builtin/fog/fog", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_FOG_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FOG_SKINNED },
		{ BUILTIN_SKYBOX, "builtin/legacy/skybox", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_LEGACY ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_LEGACY },
		{ BUILTIN_WOBBLESKY, "builtin/legacy/wobblesky", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_LEGACY ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_LEGACY },
		{ BUILTIN_POSTPROCESS, "builtin/post/postprocess", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_POST_PROCESS_FINAL ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_POST_PROCESS_FINAL },
		{ BUILTIN_POSTPROCESS_RETRO_2BIT, "builtin/post/retro_2bit", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_POST_PROCESS_FINAL ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_POST_PROCESS_FINAL },
		{ BUILTIN_POSTPROCESS_RETRO_C64, "builtin/post/retro_c64", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_POST_PROCESS_FINAL ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_POST_PROCESS_FINAL },
		{ BUILTIN_POSTPROCESS_RETRO_CPC, "builtin/post/retro_cpc", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_POST_PROCESS_FINAL2 ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_POST_PROCESS_FINAL2 },
		{ BUILTIN_POSTPROCESS_RETRO_GENESIS, "builtin/post/retro_genesis", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_POST_PROCESS_FINAL ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_POST_PROCESS_FINAL },
		{ BUILTIN_POSTPROCESS_RETRO_PSX, "builtin/post/retro_ps1", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_POST_PROCESS_FINAL ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_POST_PROCESS_FINAL },
		{ BUILTIN_CRT_MATTIAS, "builtin/post/crt_mattias", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_POST_PROCESS_CRT ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_POST_PROCESS_CRT },
		{ BUILTIN_CRT_NUPIXIE, "builtin/post/crt_newpixie", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_POST_PROCESS_CRT ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_POST_PROCESS_CRT },
		{ BUILTIN_CRT_EASYMODE, "builtin/post/crt_advanced", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_POST_PROCESS_FINAL ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_POST_PROCESS_FINAL }, // FINAL for linear filtering

		{ BUILTIN_SCREEN, "builtin/post/screen", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXGEN ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXGEN },
		{ BUILTIN_TONEMAP, "builtin/post/tonemap", "", { { "BRIGHTPASS", "0" }, { "HDR_DEBUG", "0"}, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_POST_PROCESS ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_POST_PROCESS },
		{ BUILTIN_HDR_DEBUG, "builtin/post/tonemap", "_debug", { { "BRIGHTPASS", "0" }, { "HDR_DEBUG", "1"}, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_POST_PROCESS ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_POST_PROCESS },

		// SRS - changed from BUILTIN_MOTION_BLUR to BUILTIN_TAA_MOTION_VECTORS
		{ BUILTIN_TAA_MOTION_VECTORS, "builtin/post/motionBlur", "_vectors", { { "VECTORS_ONLY", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TAA_MOTION_VECTORS ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TAA_MOTION_VECTORS },

		// RB: without access to the renderpass code itself we don't know wether we need the push constants or constant buffer versions
		{ BUILTIN_TAA_RESOLVE, "builtin/post/taa", "", { { "SAMPLE_COUNT", "1" }, { "USE_CATMULL_ROM_FILTER", "1" }, { "USE_SHARPEN", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TAA_RESOLVE ) } }, false, SHADER_STAGE_COMPUTE, LAYOUT_UNKNOWN, BINDING_LAYOUT_TAA_RESOLVE },
		// TAA REPAIR: the same resolve with the sharpening of what is shown; the pass picks it while r_taaSharpen is above 0
		{ BUILTIN_TAA_RESOLVE_SHARPEN, "builtin/post/taa", "_sharpen", { { "SAMPLE_COUNT", "1" }, { "USE_CATMULL_ROM_FILTER", "1" }, { "USE_SHARPEN", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TAA_RESOLVE ) } }, false, SHADER_STAGE_COMPUTE, LAYOUT_UNKNOWN, BINDING_LAYOUT_TAA_RESOLVE },
		{ BUILTIN_TAA_RESOLVE_SSR, "builtin/post/taa", "_ssr", { { "SAMPLE_COUNT", "1" }, { "USE_CATMULL_ROM_FILTER", "1" }, { "USE_SHARPEN", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TAA_RESOLVE ) }, { "USE_SSR_COLOR", "1" } }, false, SHADER_STAGE_COMPUTE, LAYOUT_UNKNOWN, BINDING_LAYOUT_TAA_RESOLVE },
		{ BUILTIN_TAA_RESOLVE_SHARPEN_SSR, "builtin/post/taa", "_sharpen_ssr", { { "SAMPLE_COUNT", "1" }, { "USE_CATMULL_ROM_FILTER", "1" }, { "USE_SHARPEN", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TAA_RESOLVE ) }, { "USE_SSR_COLOR", "1" } }, false, SHADER_STAGE_COMPUTE, LAYOUT_UNKNOWN, BINDING_LAYOUT_TAA_RESOLVE },

		{ BUILTIN_DEEP_GBUFFER_RADIOSITY_SSGI, "builtin/SSGI/DeepGBufferRadiosity_radiosity", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DEBUG ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DEBUG },
		{ BUILTIN_DEEP_GBUFFER_RADIOSITY_BLUR, "builtin/SSGI/DeepGBufferRadiosity_blur", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DEBUG ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DEBUG },
		{ BUILTIN_DEEP_GBUFFER_RADIOSITY_BLUR_AND_OUTPUT, "builtin/SSGI/DeepGBufferRadiosity_blur", "_write", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DEBUG ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DEBUG },

		{ BUILTIN_STEREO_DEGHOST, "builtin/VR/stereoDeGhost", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DEFAULT ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DEFAULT },
		{ BUILTIN_STEREO_WARP, "builtin/VR/stereoWarp", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DEFAULT ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DEFAULT },
		{ BUILTIN_BINK, "builtin/video/bink", "",  { {"USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_BINK_VIDEO ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_BINK_VIDEO },
		{ BUILTIN_BINK_SRGB, "builtin/video/bink", "_sRGB", { {"USE_SRGB", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_BINK_VIDEO ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_BINK_VIDEO },
		{ BUILTIN_BINK_GUI, "builtin/video/bink_gui", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_BINK_VIDEO ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_BINK_VIDEO },
		{ BUILTIN_STEREO_INTERLACE, "builtin/VR/stereoInterlace", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DEFAULT ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DEFAULT },

		// SRS - disabled VECTORS_ONLY now that BUILTIN_TAA_MOTION_VECTORS is properly defined
		{ BUILTIN_MOTION_BLUR, "builtin/post/motionBlur", "", { { "VECTORS_ONLY", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TAA_MOTION_VECTORS ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TAA_MOTION_VECTORS },

		{ BUILTIN_DEBUG_SHADOWMAP, "builtin/debug/debug_shadowmap", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXGEN ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXGEN },

		// SP begin
		{ BUILTIN_BLIT, "builtin/blit", "", { { "TEXTURE_ARRAY", "0" } }, false, SHADER_STAGE_FRAGMENT, LAYOUT_UNKNOWN, BINDING_LAYOUT_BLIT },
		{ BUILTIN_RECT, "builtin/rect", "", { }, false, SHADER_STAGE_VERTEX, LAYOUT_DRAW_VERT, BINDING_LAYOUT_BLIT },

		// the Hi-Z reduction ( its only user; MipMapGenPass ignores its mode argument ) keeps the farthest
		// depth: MODE_MAX in the forward convention, MODE_MIN under reversed-Z ( both are in shaders.cfg )
#if ID_REVERSED_Z
		{ BUILTIN_MIPMAPGEN_CS, "builtin/mipmapgen", "", { { "MODE", std::to_string( MipMapGenPass::Mode::MODE_MIN ).c_str() }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_MIPMAPGEN ) } }, false, SHADER_STAGE_COMPUTE, LAYOUT_UNKNOWN, BINDING_LAYOUT_MIPMAPGEN },
#else
		{ BUILTIN_MIPMAPGEN_CS, "builtin/mipmapgen", "", { { "MODE", std::to_string( MipMapGenPass::Mode::MODE_MAX ).c_str() }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_MIPMAPGEN ) } }, false, SHADER_STAGE_COMPUTE, LAYOUT_UNKNOWN, BINDING_LAYOUT_MIPMAPGEN },
#endif
		{ BUILTIN_TONEMAPPING, "builtin/post/tonemapping", "", { { "HISTOGRAM_BINS", "256" }, { "SOURCE_ARRAY", "0" }, { "QUAD_Z", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TONEMAP ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_UNKNOWN, BINDING_LAYOUT_TONEMAP },
		{ BUILTIN_TONEMAPPING_TEX_ARRAY, "builtin/post/tonemapping", "_tex_array", { { "HISTOGRAM_BINS", "256" }, { "SOURCE_ARRAY", "1" }, { "QUAD_Z", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TONEMAP ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_UNKNOWN, BINDING_LAYOUT_TONEMAP },
		// SP end

		// r_showDepth ( DBG_ShowDepth ): reuses the retro post-process layout, whose t3 is a depth texture
		{ BUILTIN_DEBUG_DEPTH, "builtin/debug/depth", "", { { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_POST_PROCESS_FINAL2 ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_POST_PROCESS_FINAL2 },
		// ---- TRACK F: builtins[] rows ( keep the enum order ) ----
		// the forward program ( F2 ). No USE_PUSH_CONSTANTS key: the forward layouts always take the constant buffer
		// ( D51 ). USE_WAVE_OPS: the row the device check above picked ( F3 ). USE_TRANSLUCENT 0: the opaque program;
		// the rows with 1 follow these eight ( F4 )
		{ BUILTIN_FORWARD, "builtin/lighting/forward", "", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_SKINNED, "builtin/lighting/forward", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_FORWARD_PBR, "builtin/lighting/forward", "_PBR", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_PBR_SKINNED, "builtin/lighting/forward", "_PBR_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_FORWARD_LIGHTGRID, "builtin/lighting/forward", "_lightgrid", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_LIGHTGRID_SKINNED, "builtin/lighting/forward", "_lightgrid_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_FORWARD_LIGHTGRID_PBR, "builtin/lighting/forward", "_lightgrid_PBR", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_LIGHTGRID_PBR_SKINNED, "builtin/lighting/forward", "_lightgrid_PBR_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		// F4: the lit translucent program, USE_TRANSLUCENT 1. USE_LIGHTGRID 0: it draws no ambient term, so no row needs
		// the light grid's half
		{ BUILTIN_FORWARD_TRANSLUCENT, "builtin/lighting/forward", "_translucent", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_TRANSLUCENT_SKINNED, "builtin/lighting/forward", "_translucent_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_FORWARD_TRANSLUCENT_PBR, "builtin/lighting/forward", "_translucent_PBR", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_TRANSLUCENT_PBR_SKINNED, "builtin/lighting/forward", "_translucent_PBR_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		// ---- END TRACK F ----
		// ---- TRACK V: builtins[] rows ( keep the enum order ) ----
		// V5: the fog twins of the translucent stage programs; USE_FROXEL_FOG comes LAST, as the cfg's second lines have it
		{ BUILTIN_TEXTURE_VERTEXCOLOR_FOG, "builtin/texture_color", "_fog", { { "USE_GPU_SKINNING", "0" }, {"USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE_FOG },
		{ BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED_FOG, "builtin/texture_color", "_skinned_fog", { { "USE_GPU_SKINNING", "1" }, {"USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE_SKINNED_FOG },
		{ BUILTIN_TEXTURE_TEXGEN_VERTEXCOLOR_FOG, "builtin/texture_color_texgen", "_fog", { { "USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXGEN_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXGEN_FOG },
		{ BUILTIN_TEXTURE_TEXGEN_VERTEXCOLOR_SRGB_FOG, "builtin/texture_color_texgen", "_sRGB_fog", { { "USE_SRGB", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXGEN_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXGEN_FOG },
		// V5b: the fog twins of the interactionSM rows and the plain interaction rows, in their order
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_FOG, "builtin/lighting/interactionSM", "_spot_fog", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_FOG, "builtin/lighting/interactionSM", "_spot_skinned_fog", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_FOG, "builtin/lighting/interactionSM", "_point_fog", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_FOG, "builtin/lighting/interactionSM", "_point_skinned_fog", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_FOG, "builtin/lighting/interactionSM", "_parallel_fog", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_FOG, "builtin/lighting/interactionSM", "_parallel_skinned_fog", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_FOG, "builtin/lighting/interactionSM", "_spot_PBR_fog", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_FOG, "builtin/lighting/interactionSM", "_spot_skinned_PBR_fog", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_FOG, "builtin/lighting/interactionSM", "_point_PBR_fog", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_FOG, "builtin/lighting/interactionSM", "_point_skinned_PBR_fog", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_FOG, "builtin/lighting/interactionSM", "_parallel_PBR_fog", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_FOG, "builtin/lighting/interactionSM", "_parallel_skinned_PBR_fog", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_FOG, "builtin/lighting/interactionSM", "_atlas_spot_fog", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_FOG, "builtin/lighting/interactionSM", "_atlas_spot_skinned_fog", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_FOG, "builtin/lighting/interactionSM", "_atlas_point_fog", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_FOG, "builtin/lighting/interactionSM", "_atlas_point_skinned_fog", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_FOG, "builtin/lighting/interactionSM", "_atlas_parallel_fog", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_FOG, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_fog", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_FOG, "builtin/lighting/interactionSM", "_atlas_spot_PBR_fog", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_FOG, "builtin/lighting/interactionSM", "_atlas_spot_skinned_PBR_fog", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_FOG, "builtin/lighting/interactionSM", "_atlas_point_PBR_fog", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_FOG, "builtin/lighting/interactionSM", "_atlas_point_skinned_PBR_fog", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_FOG, "builtin/lighting/interactionSM", "_atlas_parallel_PBR_fog", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_FOG, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_PBR_fog", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_FOG, "builtin/lighting/interaction", "_fog", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_FOG },
		{ BUILTIN_INTERACTION_SKINNED_FOG, "builtin/lighting/interaction", "_skinned_fog", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG },
		{ BUILTIN_INTERACTION_AMBIENT_FOG, "builtin/lighting/interactionAmbient", "_fog", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_FOG },
		{ BUILTIN_INTERACTION_AMBIENT_SKINNED_FOG, "builtin/lighting/interactionAmbient", "_skinned_fog", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_FOG, "builtin/lighting/interaction", "_PBR_fog", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_FOG },
		{ BUILTIN_PBR_INTERACTION_SKINNED_FOG, "builtin/lighting/interaction", "_skinned_PBR_fog", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_AMBIENT_FOG, "builtin/lighting/interactionAmbient", "_PBR_fog", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_FOG ) }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_FOG },
		{ BUILTIN_PBR_INTERACTION_AMBIENT_SKINNED_FOG, "builtin/lighting/interactionAmbient", "_skinned_PBR_fog", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG },
		// ---- END TRACK V ----
		// ---- WP-J21: the glow twins ( keep the enum order ); USE_GLOW comes LAST, as the cfg's lines have it, so no existing
		// permutation's macros change; each twin has its base's binding layout ----
		{ BUILTIN_TEXTURE_VERTEXCOLOR_GLOW, "builtin/texture_color", "_glow", { { "USE_GPU_SKINNING", "0" }, {"USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE ) }, { "USE_GLOW", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE },
		{ BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED_GLOW, "builtin/texture_color", "_skinned_glow", { { "USE_GPU_SKINNING", "1" }, {"USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE_SKINNED ) }, { "USE_GLOW", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE_SKINNED },
		{ BUILTIN_TEXTURE_VERTEXCOLOR_FOG_GLOW, "builtin/texture_color", "_fog_glow", { { "USE_GPU_SKINNING", "0" }, {"USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_GLOW", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE_FOG },
		{ BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED_FOG_GLOW, "builtin/texture_color", "_skinned_fog_glow", { { "USE_GPU_SKINNING", "1" }, {"USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_GLOW", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE_SKINNED_FOG },
		{ BUILTIN_BINK_GLOW, "builtin/video/bink", "_glow", { {"USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_BINK_VIDEO ) }, { "USE_GLOW", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_BINK_VIDEO },
		// ---- END WP-J21 ----
		// ---- TRACK J ( WP-J17 ): alpha to coverage in the multisampled prepass ( keep the enum order ); USE_ALPHA_TO_COVERAGE comes
		// LAST, as the cfg's lines have it, so no existing permutation's macros change ----
		{ BUILTIN_TEXTURE_VERTEXCOLOR_A2C, "builtin/texture_color", "_a2c", { { "USE_GPU_SKINNING", "0" }, {"USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE ) }, { "USE_ALPHA_TO_COVERAGE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE },
		{ BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED_A2C, "builtin/texture_color", "_skinned_a2c", { { "USE_GPU_SKINNING", "1" }, {"USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE_SKINNED ) }, { "USE_ALPHA_TO_COVERAGE", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE_SKINNED },
		// ---- END TRACK J ----
		// ---- TRACK T ( WP-T1 ) ----
		{ BUILTIN_TEXTURE_VERTEXCOLOR_SOFT, "builtin/texture_color", "_soft", { { "USE_GPU_SKINNING", "0" }, { "USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE_SOFT ) }, { "USE_SOFT_PARTICLE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE_SOFT },
		{ BUILTIN_TEXTURE_VERTEXCOLOR_SOFT_FOG, "builtin/texture_color", "_soft_fog", { { "USE_GPU_SKINNING", "0" }, { "USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE_SOFT_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SOFT_PARTICLE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE_SOFT_FOG },
		{ BUILTIN_TEXTURE_VERTEXCOLOR_SOFT_GLOW, "builtin/texture_color", "_soft_glow", { { "USE_GPU_SKINNING", "0" }, { "USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE_SOFT ) }, { "USE_SOFT_PARTICLE", "1" }, { "USE_GLOW", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE_SOFT },
		{ BUILTIN_TEXTURE_VERTEXCOLOR_SOFT_FOG_GLOW, "builtin/texture_color", "_soft_fog_glow", { { "USE_GPU_SKINNING", "0" }, { "USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE_SOFT_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SOFT_PARTICLE", "1" }, { "USE_GLOW", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE_SOFT_FOG },
		// ---- END TRACK T ----
		// ---- MS ( S-b1 EXT ): the USE_SHADING_EXT pixel twins, one per base row of the five lit programs ( interactionAmbient
		// excepted ), in the enum's order: the base row's name, its suffix + "_ext", its macros + USE_SHADING_EXT 1 ( last, as
		// shaders.cfg's twin lines have it ), every other field the base row's. FindShader gives the vertex stage the base row's
		// vertex shader ( it drops the macro and the suffix ). Written by plans/renderer-upgrade/ms-2026-11-30/tools/gen_ext_twins.py
		{ BUILTIN_AMBIENT_LIGHTING_IBL_EXT, "builtin/lighting/ambient_lighting_IBL", "_ext", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_SKINNED_EXT, "builtin/lighting/ambient_lighting_IBL", "_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_PBR_EXT, "builtin/lighting/ambient_lighting_IBL", "_PBR_ext", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_PBR_SKINNED_EXT, "builtin/lighting/ambient_lighting_IBL", "_PBR_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_EXT, "builtin/lighting/ambient_lightgrid_IBL", "_ext", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_SKINNED_EXT, "builtin/lighting/ambient_lightgrid_IBL", "_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_PBR_EXT, "builtin/lighting/ambient_lightgrid_IBL", "_PBR_ext", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_PBR_SKINNED_EXT, "builtin/lighting/ambient_lightgrid_IBL", "_PBR_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED },
		{ BUILTIN_INTERACTION_EXT, "builtin/lighting/interaction", "_ext", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION },
		{ BUILTIN_INTERACTION_SKINNED_EXT, "builtin/lighting/interaction", "_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED },
		{ BUILTIN_PBR_INTERACTION_EXT, "builtin/lighting/interaction", "_PBR_ext", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION },
		{ BUILTIN_PBR_INTERACTION_SKINNED_EXT, "builtin/lighting/interaction", "_skinned_PBR_ext", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_EXT, "builtin/lighting/interactionSM", "_spot_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_EXT, "builtin/lighting/interactionSM", "_spot_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_EXT, "builtin/lighting/interactionSM", "_point_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_EXT, "builtin/lighting/interactionSM", "_point_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_EXT, "builtin/lighting/interactionSM", "_parallel_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_EXT, "builtin/lighting/interactionSM", "_parallel_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_EXT, "builtin/lighting/interactionSM", "_spot_PBR_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_EXT, "builtin/lighting/interactionSM", "_spot_skinned_PBR_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_EXT, "builtin/lighting/interactionSM", "_point_PBR_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_EXT, "builtin/lighting/interactionSM", "_point_skinned_PBR_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_EXT, "builtin/lighting/interactionSM", "_parallel_PBR_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_EXT, "builtin/lighting/interactionSM", "_parallel_skinned_PBR_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_EXT, "builtin/lighting/interactionSM", "_atlas_spot_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_EXT, "builtin/lighting/interactionSM", "_atlas_spot_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_EXT, "builtin/lighting/interactionSM", "_atlas_point_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_EXT, "builtin/lighting/interactionSM", "_atlas_point_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_EXT, "builtin/lighting/interactionSM", "_atlas_parallel_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_EXT, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_EXT, "builtin/lighting/interactionSM", "_atlas_spot_PBR_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_EXT, "builtin/lighting/interactionSM", "_atlas_spot_skinned_PBR_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_EXT, "builtin/lighting/interactionSM", "_atlas_point_PBR_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_EXT, "builtin/lighting/interactionSM", "_atlas_point_skinned_PBR_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_EXT, "builtin/lighting/interactionSM", "_atlas_parallel_PBR_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_EXT, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_PBR_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_FORWARD_EXT, "builtin/lighting/forward", "_ext", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_SKINNED_EXT, "builtin/lighting/forward", "_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_FORWARD_PBR_EXT, "builtin/lighting/forward", "_PBR_ext", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_PBR_SKINNED_EXT, "builtin/lighting/forward", "_PBR_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_FORWARD_LIGHTGRID_EXT, "builtin/lighting/forward", "_lightgrid_ext", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_LIGHTGRID_SKINNED_EXT, "builtin/lighting/forward", "_lightgrid_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_FORWARD_LIGHTGRID_PBR_EXT, "builtin/lighting/forward", "_lightgrid_PBR_ext", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_LIGHTGRID_PBR_SKINNED_EXT, "builtin/lighting/forward", "_lightgrid_PBR_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_FORWARD_TRANSLUCENT_EXT, "builtin/lighting/forward", "_translucent_ext", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_TRANSLUCENT_SKINNED_EXT, "builtin/lighting/forward", "_translucent_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_FORWARD_TRANSLUCENT_PBR_EXT, "builtin/lighting/forward", "_translucent_PBR_ext", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_TRANSLUCENT_PBR_SKINNED_EXT, "builtin/lighting/forward", "_translucent_PBR_skinned_ext", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_FOG_EXT, "builtin/lighting/interactionSM", "_spot_fog_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_FOG_EXT, "builtin/lighting/interactionSM", "_spot_skinned_fog_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_FOG_EXT, "builtin/lighting/interactionSM", "_point_fog_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_FOG_EXT, "builtin/lighting/interactionSM", "_point_skinned_fog_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_FOG_EXT, "builtin/lighting/interactionSM", "_parallel_fog_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_FOG_EXT, "builtin/lighting/interactionSM", "_parallel_skinned_fog_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_FOG_EXT, "builtin/lighting/interactionSM", "_spot_PBR_fog_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_FOG_EXT, "builtin/lighting/interactionSM", "_spot_skinned_PBR_fog_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_FOG_EXT, "builtin/lighting/interactionSM", "_point_PBR_fog_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_FOG_EXT, "builtin/lighting/interactionSM", "_point_skinned_PBR_fog_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_FOG_EXT, "builtin/lighting/interactionSM", "_parallel_PBR_fog_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_FOG_EXT, "builtin/lighting/interactionSM", "_parallel_skinned_PBR_fog_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_FOG_EXT, "builtin/lighting/interactionSM", "_atlas_spot_fog_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_FOG_EXT, "builtin/lighting/interactionSM", "_atlas_spot_skinned_fog_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_FOG_EXT, "builtin/lighting/interactionSM", "_atlas_point_fog_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_FOG_EXT, "builtin/lighting/interactionSM", "_atlas_point_skinned_fog_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_FOG_EXT, "builtin/lighting/interactionSM", "_atlas_parallel_fog_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_FOG_EXT, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_fog_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_FOG_EXT, "builtin/lighting/interactionSM", "_atlas_spot_PBR_fog_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_FOG_EXT, "builtin/lighting/interactionSM", "_atlas_spot_skinned_PBR_fog_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_FOG_EXT, "builtin/lighting/interactionSM", "_atlas_point_PBR_fog_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_FOG_EXT, "builtin/lighting/interactionSM", "_atlas_point_skinned_PBR_fog_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_FOG_EXT, "builtin/lighting/interactionSM", "_atlas_parallel_PBR_fog_ext", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_FOG_EXT, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_PBR_fog_ext", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_FOG_EXT, "builtin/lighting/interaction", "_fog_ext", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_FOG },
		{ BUILTIN_INTERACTION_SKINNED_FOG_EXT, "builtin/lighting/interaction", "_skinned_fog_ext", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_FOG_EXT, "builtin/lighting/interaction", "_PBR_fog_ext", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_FOG },
		{ BUILTIN_PBR_INTERACTION_SKINNED_FOG_EXT, "builtin/lighting/interaction", "_skinned_PBR_fog_ext", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG },
		// ---- MS ( the _def rows, 2026-11-30 ): each _ext row of forward, interaction and interactionSM again with
		// USE_SHADING_EXT 2 and the suffix "_def": the ruled defaults as constants ( make_def_set.py ) ----
		{ BUILTIN_INTERACTION_DEF, "builtin/lighting/interaction", "_def", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION },
		{ BUILTIN_INTERACTION_SKINNED_DEF, "builtin/lighting/interaction", "_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED },
		{ BUILTIN_PBR_INTERACTION_DEF, "builtin/lighting/interaction", "_PBR_def", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION },
		{ BUILTIN_PBR_INTERACTION_SKINNED_DEF, "builtin/lighting/interaction", "_skinned_PBR_def", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_DEF, "builtin/lighting/interactionSM", "_spot_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_DEF, "builtin/lighting/interactionSM", "_spot_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_DEF, "builtin/lighting/interactionSM", "_point_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_DEF, "builtin/lighting/interactionSM", "_point_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_DEF, "builtin/lighting/interactionSM", "_parallel_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_DEF, "builtin/lighting/interactionSM", "_parallel_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_DEF, "builtin/lighting/interactionSM", "_spot_PBR_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_DEF, "builtin/lighting/interactionSM", "_spot_skinned_PBR_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_DEF, "builtin/lighting/interactionSM", "_point_PBR_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_DEF, "builtin/lighting/interactionSM", "_point_skinned_PBR_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_DEF, "builtin/lighting/interactionSM", "_parallel_PBR_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_DEF, "builtin/lighting/interactionSM", "_parallel_skinned_PBR_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_DEF, "builtin/lighting/interactionSM", "_atlas_spot_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_DEF, "builtin/lighting/interactionSM", "_atlas_spot_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_DEF, "builtin/lighting/interactionSM", "_atlas_point_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_DEF, "builtin/lighting/interactionSM", "_atlas_point_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_DEF, "builtin/lighting/interactionSM", "_atlas_parallel_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_DEF, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_DEF, "builtin/lighting/interactionSM", "_atlas_spot_PBR_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_DEF, "builtin/lighting/interactionSM", "_atlas_spot_skinned_PBR_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_DEF, "builtin/lighting/interactionSM", "_atlas_point_PBR_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_DEF, "builtin/lighting/interactionSM", "_atlas_point_skinned_PBR_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_DEF, "builtin/lighting/interactionSM", "_atlas_parallel_PBR_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_DEF, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_PBR_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_FORWARD_DEF, "builtin/lighting/forward", "_def", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_SKINNED_DEF, "builtin/lighting/forward", "_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_FORWARD_PBR_DEF, "builtin/lighting/forward", "_PBR_def", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_PBR_SKINNED_DEF, "builtin/lighting/forward", "_PBR_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_FORWARD_LIGHTGRID_DEF, "builtin/lighting/forward", "_lightgrid_def", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_LIGHTGRID_SKINNED_DEF, "builtin/lighting/forward", "_lightgrid_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_FORWARD_LIGHTGRID_PBR_DEF, "builtin/lighting/forward", "_lightgrid_PBR_def", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_LIGHTGRID_PBR_SKINNED_DEF, "builtin/lighting/forward", "_lightgrid_PBR_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_FORWARD_TRANSLUCENT_DEF, "builtin/lighting/forward", "_translucent_def", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_TRANSLUCENT_SKINNED_DEF, "builtin/lighting/forward", "_translucent_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_FORWARD_TRANSLUCENT_PBR_DEF, "builtin/lighting/forward", "_translucent_PBR_def", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD },
		{ BUILTIN_FORWARD_TRANSLUCENT_PBR_SKINNED_DEF, "builtin/lighting/forward", "_translucent_PBR_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_FOG_DEF, "builtin/lighting/interactionSM", "_spot_fog_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_FOG_DEF, "builtin/lighting/interactionSM", "_spot_skinned_fog_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_FOG_DEF, "builtin/lighting/interactionSM", "_point_fog_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_FOG_DEF, "builtin/lighting/interactionSM", "_point_skinned_fog_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_FOG_DEF, "builtin/lighting/interactionSM", "_parallel_fog_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_FOG_DEF, "builtin/lighting/interactionSM", "_parallel_skinned_fog_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_FOG_DEF, "builtin/lighting/interactionSM", "_spot_PBR_fog_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_FOG_DEF, "builtin/lighting/interactionSM", "_spot_skinned_PBR_fog_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_FOG_DEF, "builtin/lighting/interactionSM", "_point_PBR_fog_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_FOG_DEF, "builtin/lighting/interactionSM", "_point_skinned_PBR_fog_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_FOG_DEF, "builtin/lighting/interactionSM", "_parallel_PBR_fog_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_FOG_DEF, "builtin/lighting/interactionSM", "_parallel_skinned_PBR_fog_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_FOG_DEF, "builtin/lighting/interactionSM", "_atlas_spot_fog_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_FOG_DEF, "builtin/lighting/interactionSM", "_atlas_spot_skinned_fog_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_FOG_DEF, "builtin/lighting/interactionSM", "_atlas_point_fog_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_FOG_DEF, "builtin/lighting/interactionSM", "_atlas_point_skinned_fog_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_FOG_DEF, "builtin/lighting/interactionSM", "_atlas_parallel_fog_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_FOG_DEF, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_fog_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_FOG_DEF, "builtin/lighting/interactionSM", "_atlas_spot_PBR_fog_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_FOG_DEF, "builtin/lighting/interactionSM", "_atlas_spot_skinned_PBR_fog_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_FOG_DEF, "builtin/lighting/interactionSM", "_atlas_point_PBR_fog_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_FOG_DEF, "builtin/lighting/interactionSM", "_atlas_point_skinned_PBR_fog_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_FOG_DEF, "builtin/lighting/interactionSM", "_atlas_parallel_PBR_fog_def", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_FOG_DEF, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_PBR_fog_def", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG },
		{ BUILTIN_INTERACTION_FOG_DEF, "builtin/lighting/interaction", "_fog_def", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_FOG },
		{ BUILTIN_INTERACTION_SKINNED_FOG_DEF, "builtin/lighting/interaction", "_skinned_fog_def", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_FOG_DEF, "builtin/lighting/interaction", "_PBR_fog_def", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_FOG },
		{ BUILTIN_PBR_INTERACTION_SKINNED_FOG_DEF, "builtin/lighting/interaction", "_skinned_PBR_fog_def", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG },
		// ---- TRACK J ( WP-J12, the owner's defaults of 2026-12-01 ): the ambient programs' _def rows, made from their _ext
		// rows as make_def_set.py made the others: Distant Bump Roughness's round widening as a constant ----
		{ BUILTIN_AMBIENT_LIGHTING_IBL_DEF, "builtin/lighting/ambient_lighting_IBL", "_def", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_SKINNED_DEF, "builtin/lighting/ambient_lighting_IBL", "_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_PBR_DEF, "builtin/lighting/ambient_lighting_IBL", "_PBR_def", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_PBR_SKINNED_DEF, "builtin/lighting/ambient_lighting_IBL", "_PBR_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_DEF, "builtin/lighting/ambient_lightgrid_IBL", "_def", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_SKINNED_DEF, "builtin/lighting/ambient_lightgrid_IBL", "_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_PBR_DEF, "builtin/lighting/ambient_lightgrid_IBL", "_PBR_def", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL ) }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_PBR_SKINNED_DEF, "builtin/lighting/ambient_lightgrid_IBL", "_PBR_skinned_def", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED ) }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED },
		// ---- END TRACK J ----
		// ---- END MS ----
		// ---- TRACK K ( WP-K4 ): the G-buffer's ROUGHNESS program ( keep the enum order: skinning, PBR, the set, the census ). The
		// suffixes end in neither _ext nor _def, so the twin tables do not take them; USE_SHADING_EXT comes last and FindShader
		// drops it for the vertex stage, whose blob holds the other three macros ----
		{ BUILTIN_SSR_GBUFFER, "builtin/ssr/ssr_gbuffer", "_rough", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "SSR_CENSUS", "0" }, { "USE_SHADING_EXT", "0" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_GBUFFER },
		{ BUILTIN_SSR_GBUFFER_SKINNED, "builtin/ssr/ssr_gbuffer", "_rough_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "SSR_CENSUS", "0" }, { "USE_SHADING_EXT", "0" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_GBUFFER_SKINNED },
		{ BUILTIN_SSR_GBUFFER_PBR, "builtin/ssr/ssr_gbuffer", "_rough_PBR", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "SSR_CENSUS", "0" }, { "USE_SHADING_EXT", "0" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_GBUFFER },
		{ BUILTIN_SSR_GBUFFER_PBR_SKINNED, "builtin/ssr/ssr_gbuffer", "_rough_PBR_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "SSR_CENSUS", "0" }, { "USE_SHADING_EXT", "0" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_GBUFFER_SKINNED },
		{ BUILTIN_SSR_GBUFFER_XSET, "builtin/ssr/ssr_gbuffer", "_rough_xset", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "SSR_CENSUS", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_GBUFFER },
		{ BUILTIN_SSR_GBUFFER_SKINNED_XSET, "builtin/ssr/ssr_gbuffer", "_rough_skinned_xset", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "SSR_CENSUS", "0" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_GBUFFER_SKINNED },
		{ BUILTIN_SSR_GBUFFER_PBR_XSET, "builtin/ssr/ssr_gbuffer", "_rough_PBR_xset", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "SSR_CENSUS", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_GBUFFER },
		{ BUILTIN_SSR_GBUFFER_PBR_SKINNED_XSET, "builtin/ssr/ssr_gbuffer", "_rough_PBR_skinned_xset", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "SSR_CENSUS", "0" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_GBUFFER_SKINNED },
		{ BUILTIN_SSR_GBUFFER_DSET, "builtin/ssr/ssr_gbuffer", "_rough_dset", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "SSR_CENSUS", "0" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_GBUFFER },
		{ BUILTIN_SSR_GBUFFER_SKINNED_DSET, "builtin/ssr/ssr_gbuffer", "_rough_skinned_dset", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "SSR_CENSUS", "0" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_GBUFFER_SKINNED },
		{ BUILTIN_SSR_GBUFFER_PBR_DSET, "builtin/ssr/ssr_gbuffer", "_rough_PBR_dset", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "SSR_CENSUS", "0" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_GBUFFER },
		{ BUILTIN_SSR_GBUFFER_PBR_SKINNED_DSET, "builtin/ssr/ssr_gbuffer", "_rough_PBR_skinned_dset", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "SSR_CENSUS", "0" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_GBUFFER_SKINNED },
		{ BUILTIN_SSR_GBUFFER_CENSUS, "builtin/ssr/ssr_gbuffer", "_rough_census", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "SSR_CENSUS", "1" }, { "USE_SHADING_EXT", "0" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_CENSUS },
		{ BUILTIN_SSR_GBUFFER_SKINNED_CENSUS, "builtin/ssr/ssr_gbuffer", "_rough_skinned_census", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "SSR_CENSUS", "1" }, { "USE_SHADING_EXT", "0" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_CENSUS_SKINNED },
		{ BUILTIN_SSR_GBUFFER_PBR_CENSUS, "builtin/ssr/ssr_gbuffer", "_rough_PBR_census", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "SSR_CENSUS", "1" }, { "USE_SHADING_EXT", "0" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_CENSUS },
		{ BUILTIN_SSR_GBUFFER_PBR_SKINNED_CENSUS, "builtin/ssr/ssr_gbuffer", "_rough_PBR_skinned_census", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "SSR_CENSUS", "1" }, { "USE_SHADING_EXT", "0" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_CENSUS_SKINNED },
		{ BUILTIN_SSR_GBUFFER_XSET_CENSUS, "builtin/ssr/ssr_gbuffer", "_rough_xset_census", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "SSR_CENSUS", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_CENSUS },
		{ BUILTIN_SSR_GBUFFER_SKINNED_XSET_CENSUS, "builtin/ssr/ssr_gbuffer", "_rough_skinned_xset_census", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "SSR_CENSUS", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_CENSUS_SKINNED },
		{ BUILTIN_SSR_GBUFFER_PBR_XSET_CENSUS, "builtin/ssr/ssr_gbuffer", "_rough_PBR_xset_census", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "SSR_CENSUS", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_CENSUS },
		{ BUILTIN_SSR_GBUFFER_PBR_SKINNED_XSET_CENSUS, "builtin/ssr/ssr_gbuffer", "_rough_PBR_skinned_xset_census", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "SSR_CENSUS", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_CENSUS_SKINNED },
		{ BUILTIN_SSR_GBUFFER_DSET_CENSUS, "builtin/ssr/ssr_gbuffer", "_rough_dset_census", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "SSR_CENSUS", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_CENSUS },
		{ BUILTIN_SSR_GBUFFER_SKINNED_DSET_CENSUS, "builtin/ssr/ssr_gbuffer", "_rough_skinned_dset_census", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "SSR_CENSUS", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_CENSUS_SKINNED },
		{ BUILTIN_SSR_GBUFFER_PBR_DSET_CENSUS, "builtin/ssr/ssr_gbuffer", "_rough_PBR_dset_census", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "SSR_CENSUS", "1" }, { "USE_SHADING_EXT", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_CENSUS },
		{ BUILTIN_SSR_GBUFFER_PBR_SKINNED_DSET_CENSUS, "builtin/ssr/ssr_gbuffer", "_rough_PBR_skinned_dset_census", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "SSR_CENSUS", "1" }, { "USE_SHADING_EXT", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_SSR_CENSUS_SKINNED },
		// ---- TRACK K end ----
		// ---- TRACK K ( WP-K5 ): the SSR twins of the 8 opaque _ext ambient rows and the 8 opaque _ext forward rows, in the
		// enum's order. Files of their own that include the bases with USE_SSR 1 ( builtin/ssr/*_ssr ); the suffix ends in _xssr,
		// so the _ext / _def twin tables do not take them; USE_SHADING_EXT last, which FindShader drops for the vertex stage ----
		{ BUILTIN_AMBIENT_LIGHTING_IBL_XSSR, "builtin/ssr/ambient_lighting_ssr", "_xssr", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_SKINNED_XSSR, "builtin/ssr/ambient_lighting_ssr", "_skinned_xssr", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_PBR_XSSR, "builtin/ssr/ambient_lighting_ssr", "_PBR_xssr", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_PBR_SKINNED_XSSR, "builtin/ssr/ambient_lighting_ssr", "_PBR_skinned_xssr", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_XSSR, "builtin/ssr/ambient_lightgrid_ssr", "_xssr", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_SKINNED_XSSR, "builtin/ssr/ambient_lightgrid_ssr", "_skinned_xssr", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_PBR_XSSR, "builtin/ssr/ambient_lightgrid_ssr", "_PBR_xssr", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR ) }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_PBR_SKINNED_XSSR, "builtin/ssr/ambient_lightgrid_ssr", "_PBR_skinned_xssr", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED ) }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED },
		{ BUILTIN_FORWARD_XSSR, "builtin/ssr/forward_ssr", "_xssr", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR },
		{ BUILTIN_FORWARD_SKINNED_XSSR, "builtin/ssr/forward_ssr", "_skinned_xssr", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR_SKINNED },
		{ BUILTIN_FORWARD_PBR_XSSR, "builtin/ssr/forward_ssr", "_PBR_xssr", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR },
		{ BUILTIN_FORWARD_PBR_SKINNED_XSSR, "builtin/ssr/forward_ssr", "_PBR_skinned_xssr", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR_SKINNED },
		{ BUILTIN_FORWARD_LIGHTGRID_XSSR, "builtin/ssr/forward_ssr", "_lightgrid_xssr", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR },
		{ BUILTIN_FORWARD_LIGHTGRID_SKINNED_XSSR, "builtin/ssr/forward_ssr", "_lightgrid_skinned_xssr", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR_SKINNED },
		{ BUILTIN_FORWARD_LIGHTGRID_PBR_XSSR, "builtin/ssr/forward_ssr", "_lightgrid_PBR_xssr", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR },
		{ BUILTIN_FORWARD_LIGHTGRID_PBR_SKINNED_XSSR, "builtin/ssr/forward_ssr", "_lightgrid_PBR_skinned_xssr", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR_SKINNED },
		// ---- TRACK K end ----
		// ---- TRACK L ( WP-L1 ): Light Froxel twins of shadow-mapped interactionSM rows ----
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_XLF, "builtin/lighting/interactionSM", "_spot_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_XLF, "builtin/lighting/interactionSM", "_spot_skinned_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_XLF, "builtin/lighting/interactionSM", "_point_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_XLF, "builtin/lighting/interactionSM", "_point_skinned_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_XLF, "builtin/lighting/interactionSM", "_parallel_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_XLF, "builtin/lighting/interactionSM", "_parallel_skinned_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_XLF, "builtin/lighting/interactionSM", "_spot_PBR_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_XLF, "builtin/lighting/interactionSM", "_spot_skinned_PBR_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_XLF, "builtin/lighting/interactionSM", "_point_PBR_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_XLF, "builtin/lighting/interactionSM", "_point_skinned_PBR_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_XLF, "builtin/lighting/interactionSM", "_parallel_PBR_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_XLF, "builtin/lighting/interactionSM", "_parallel_skinned_PBR_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_XLF, "builtin/lighting/interactionSM", "_atlas_spot_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_XLF, "builtin/lighting/interactionSM", "_atlas_spot_skinned_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_XLF, "builtin/lighting/interactionSM", "_atlas_point_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_XLF, "builtin/lighting/interactionSM", "_atlas_point_skinned_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_XLF, "builtin/lighting/interactionSM", "_atlas_parallel_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_XLF, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_XLF, "builtin/lighting/interactionSM", "_atlas_spot_PBR_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_XLF, "builtin/lighting/interactionSM", "_atlas_spot_skinned_PBR_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_XLF, "builtin/lighting/interactionSM", "_atlas_point_PBR_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_XLF, "builtin/lighting/interactionSM", "_atlas_point_skinned_PBR_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_XLF, "builtin/lighting/interactionSM", "_atlas_parallel_PBR_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_XLF, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_PBR_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_FOG_XLF, "builtin/lighting/interactionSM", "_spot_fog_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_FOG_XLF, "builtin/lighting/interactionSM", "_spot_skinned_fog_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_FOG_XLF, "builtin/lighting/interactionSM", "_point_fog_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_FOG_XLF, "builtin/lighting/interactionSM", "_point_skinned_fog_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_FOG_XLF, "builtin/lighting/interactionSM", "_parallel_fog_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_FOG_XLF, "builtin/lighting/interactionSM", "_parallel_skinned_fog_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_FOG_XLF, "builtin/lighting/interactionSM", "_spot_PBR_fog_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_FOG_XLF, "builtin/lighting/interactionSM", "_spot_skinned_PBR_fog_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_FOG_XLF, "builtin/lighting/interactionSM", "_point_PBR_fog_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_FOG_XLF, "builtin/lighting/interactionSM", "_point_skinned_PBR_fog_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_FOG_XLF, "builtin/lighting/interactionSM", "_parallel_PBR_fog_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_FOG_XLF, "builtin/lighting/interactionSM", "_parallel_skinned_PBR_fog_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_FOG_XLF, "builtin/lighting/interactionSM", "_atlas_spot_fog_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_FOG_XLF, "builtin/lighting/interactionSM", "_atlas_spot_skinned_fog_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_FOG_XLF, "builtin/lighting/interactionSM", "_atlas_point_fog_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_FOG_XLF, "builtin/lighting/interactionSM", "_atlas_point_skinned_fog_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_FOG_XLF, "builtin/lighting/interactionSM", "_atlas_parallel_fog_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_FOG_XLF, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_fog_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_FOG_XLF, "builtin/lighting/interactionSM", "_atlas_spot_PBR_fog_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_FOG_XLF, "builtin/lighting/interactionSM", "_atlas_spot_skinned_PBR_fog_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_FOG_XLF, "builtin/lighting/interactionSM", "_atlas_point_PBR_fog_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_FOG_XLF, "builtin/lighting/interactionSM", "_atlas_point_skinned_PBR_fog_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_FOG_XLF, "builtin/lighting/interactionSM", "_atlas_parallel_PBR_fog_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_FOG_XLF, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_PBR_fog_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG },
		// ---- TRACK L end ----
		{ BUILTIN_DEPTH_ONLY, "builtin/depth", "", { { "USE_GPU_SKINNING", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_CONSTANT_BUFFER_ONLY ) } }, false, SHADER_STAGE_VERTEX, LAYOUT_DRAW_VERT, BINDING_LAYOUT_CONSTANT_BUFFER_ONLY },
		{ BUILTIN_DEPTH_ONLY_SKINNED, "builtin/depth", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_CONSTANT_BUFFER_ONLY_SKINNED ) } }, true, SHADER_STAGE_VERTEX, LAYOUT_DRAW_VERT, BINDING_LAYOUT_CONSTANT_BUFFER_ONLY_SKINNED },
		// ---- WP-E1 ( Wave 2C ): unskinned emissive stage variants & glow twins ----
		{ BUILTIN_TEXTURE_VERTEXCOLOR_EMISSIVE, "builtin/texture_color", "_emissive", { { "USE_GPU_SKINNING", "0" }, { "USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE_EMISSIVE ) }, { "USE_EMISSIVE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE_EMISSIVE },
		{ BUILTIN_TEXTURE_VERTEXCOLOR_EMISSIVE_FOG, "builtin/texture_color", "_emissive_fog", { { "USE_GPU_SKINNING", "0" }, { "USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE_EMISSIVE_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_EMISSIVE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE_EMISSIVE_FOG },
		{ BUILTIN_TEXTURE_VERTEXCOLOR_EMISSIVE_GLOW, "builtin/texture_color", "_emissive_glow", { { "USE_GPU_SKINNING", "0" }, { "USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE_EMISSIVE ) }, { "USE_EMISSIVE", "1" }, { "USE_GLOW", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE_EMISSIVE },
		{ BUILTIN_TEXTURE_VERTEXCOLOR_EMISSIVE_FOG_GLOW, "builtin/texture_color", "_emissive_fog_glow", { { "USE_GPU_SKINNING", "0" }, { "USE_SRGB", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_TEXTURE_EMISSIVE_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_EMISSIVE", "1" }, { "USE_GLOW", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_TEXTURE_EMISSIVE_FOG },
		// ---- END WP-E1 ----
		// ---- WP-DEC1 ( Wave 3A / H5 ): _currentNormals decal stamp builtins ----
		{ BUILTIN_DECAL_NORMALS, "builtin/decal_normals", "", { { "USE_GPU_SKINNING", "0" }, { "DECAL_ROUGHNESS_RMW", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DECAL_NORMALS ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DECAL_NORMALS },
		{ BUILTIN_DECAL_NORMALS_SKINNED, "builtin/decal_normals", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "DECAL_ROUGHNESS_RMW", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DECAL_NORMALS_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DECAL_NORMALS_SKINNED },
		{ BUILTIN_DECAL_NORMALS_RMW, "builtin/decal_normals", "_rmw", { { "USE_GPU_SKINNING", "0" }, { "DECAL_ROUGHNESS_RMW", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DECAL_NORMALS_RMW ) } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DECAL_NORMALS_RMW },
		{ BUILTIN_DECAL_NORMALS_RMW_SKINNED, "builtin/decal_normals", "_rmw_skinned", { { "USE_GPU_SKINNING", "1" }, { "DECAL_ROUGHNESS_RMW", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DECAL_NORMALS_RMW_SKINNED ) } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DECAL_NORMALS_RMW_SKINNED },
		// ---- END WP-DEC1 ----
		// ---- WP-PPR2 ( Wave 3C ): translucent planar PPR forward builtins ( suffix _xppr avoids _ext/_def table ) ----
		{ BUILTIN_FORWARD_TRANSLUCENT_XPPR, "builtin/ppr/forward_translucent_ppr", "_translucent_xppr", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR },
		{ BUILTIN_FORWARD_TRANSLUCENT_SKINNED_XPPR, "builtin/ppr/forward_translucent_ppr", "_translucent_skinned_xppr", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR_SKINNED },
		{ BUILTIN_FORWARD_TRANSLUCENT_PBR_XPPR, "builtin/ppr/forward_translucent_ppr", "_translucent_PBR_xppr", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR },
		{ BUILTIN_FORWARD_TRANSLUCENT_PBR_SKINNED_XPPR, "builtin/ppr/forward_translucent_ppr", "_translucent_PBR_skinned_xppr", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR_SKINNED },
		// ---- END WP-PPR2 ----
		// ---- WP-DL0 ( Wave 3D ): One-Pass Dual-Layer PBR builtins ( suffix _xdual avoids _ext/_def table ) ----
		{ BUILTIN_GBUFFER_DUAL_XDUAL, "builtin/dual/gbuffer_dual", "_xdual", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "WRITE_ROUGHNESS", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_GBUFFER_DUAL },
		{ BUILTIN_GBUFFER_DUAL_PBR_XDUAL, "builtin/dual/gbuffer_dual", "_PBR_xdual", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "WRITE_ROUGHNESS", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_GBUFFER_DUAL },
		{ BUILTIN_GBUFFER_DUAL_ROUGHNESS_XDUAL, "builtin/dual/gbuffer_dual", "_rough_xdual", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "WRITE_ROUGHNESS", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_GBUFFER_DUAL },
		{ BUILTIN_GBUFFER_DUAL_ROUGHNESS_PBR_XDUAL, "builtin/dual/gbuffer_dual", "_rough_PBR_xdual", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "WRITE_ROUGHNESS", "1" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_GBUFFER_DUAL },
		{ BUILTIN_FORWARD_DUAL_XDUAL, "builtin/dual/forward_dual", "_xdual", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_DUAL },
		{ BUILTIN_FORWARD_DUAL_PBR_XDUAL, "builtin/dual/forward_dual", "_PBR_xdual", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_DUAL },
		{ BUILTIN_FORWARD_DUAL_LIGHTGRID_XDUAL, "builtin/dual/forward_dual", "_lightgrid_xdual", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_DUAL },
		{ BUILTIN_FORWARD_DUAL_LIGHTGRID_PBR_XDUAL, "builtin/dual/forward_dual", "_lightgrid_PBR_xdual", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_DUAL },
		// ---- END WP-DL0 ----
		// ---- WP-SLOT ( Wave 4A ): 22 _xslot (lean) + 22 _xpom (POM + self-shadow) PBR builtins ----
		{ BUILTIN_FORWARD_PBR_XSLOT, "builtin/lighting/forward", "_PBR_xslot", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR },
		{ BUILTIN_FORWARD_PBR_SKINNED_XSLOT, "builtin/lighting/forward", "_PBR_skinned_xslot", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR_SKINNED },
		{ BUILTIN_FORWARD_LIGHTGRID_PBR_XSLOT, "builtin/lighting/forward", "_lightgrid_PBR_xslot", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR },
		{ BUILTIN_FORWARD_LIGHTGRID_PBR_SKINNED_XSLOT, "builtin/lighting/forward", "_lightgrid_PBR_skinned_xslot", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR_SKINNED },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_PBR_XSLOT, "builtin/lighting/ambient_lighting_IBL", "_PBR_xslot", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_PBR_SKINNED_XSLOT, "builtin/lighting/ambient_lighting_IBL", "_PBR_skinned_xslot", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_PBR_XSLOT, "builtin/lighting/ambient_lightgrid_IBL", "_PBR_xslot", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_PBR_SKINNED_XSLOT, "builtin/lighting/ambient_lightgrid_IBL", "_PBR_skinned_xslot", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED },
		{ BUILTIN_PBR_INTERACTION_XSLOT, "builtin/lighting/interaction", "_PBR_xslot", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION },
		{ BUILTIN_PBR_INTERACTION_SKINNED_XSLOT, "builtin/lighting/interaction", "_skinned_PBR_xslot", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_XSLOT, "builtin/lighting/interactionSM", "_spot_PBR_xslot", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_XSLOT, "builtin/lighting/interactionSM", "_spot_skinned_PBR_xslot", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_XSLOT, "builtin/lighting/interactionSM", "_point_PBR_xslot", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_XSLOT, "builtin/lighting/interactionSM", "_point_skinned_PBR_xslot", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_XSLOT, "builtin/lighting/interactionSM", "_parallel_PBR_xslot", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_XSLOT, "builtin/lighting/interactionSM", "_parallel_skinned_PBR_xslot", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_XSLOT, "builtin/lighting/interactionSM", "_atlas_spot_PBR_xslot", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_XSLOT, "builtin/lighting/interactionSM", "_atlas_spot_skinned_PBR_xslot", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_XSLOT, "builtin/lighting/interactionSM", "_atlas_point_PBR_xslot", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_XSLOT, "builtin/lighting/interactionSM", "_atlas_point_skinned_PBR_xslot", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_XSLOT, "builtin/lighting/interactionSM", "_atlas_parallel_PBR_xslot", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_XSLOT, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_PBR_xslot", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_FORWARD_PBR_XPOM, "builtin/lighting/forward", "_PBR_xpom", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR },
		{ BUILTIN_FORWARD_PBR_SKINNED_XPOM, "builtin/lighting/forward", "_PBR_skinned_xpom", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR_SKINNED },
		{ BUILTIN_FORWARD_LIGHTGRID_PBR_XPOM, "builtin/lighting/forward", "_lightgrid_PBR_xpom", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR },
		{ BUILTIN_FORWARD_LIGHTGRID_PBR_SKINNED_XPOM, "builtin/lighting/forward", "_lightgrid_PBR_skinned_xpom", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSR_SKINNED },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_PBR_XPOM, "builtin/lighting/ambient_lighting_IBL", "_PBR_xpom", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR },
		{ BUILTIN_AMBIENT_LIGHTING_IBL_PBR_SKINNED_XPOM, "builtin/lighting/ambient_lighting_IBL", "_PBR_skinned_xpom", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_PBR_XPOM, "builtin/lighting/ambient_lightgrid_IBL", "_PBR_xpom", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR },
		{ BUILTIN_AMBIENT_LIGHTGRID_IBL_PBR_SKINNED_XPOM, "builtin/lighting/ambient_lightgrid_IBL", "_PBR_skinned_xpom", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED },
		{ BUILTIN_PBR_INTERACTION_XPOM, "builtin/lighting/interaction", "_PBR_xpom", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION },
		{ BUILTIN_PBR_INTERACTION_SKINNED_XPOM, "builtin/lighting/interaction", "_skinned_PBR_xpom", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_XPOM, "builtin/lighting/interactionSM", "_spot_PBR_xpom", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_XPOM, "builtin/lighting/interactionSM", "_spot_skinned_PBR_xpom", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_XPOM, "builtin/lighting/interactionSM", "_point_PBR_xpom", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_XPOM, "builtin/lighting/interactionSM", "_point_skinned_PBR_xpom", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_XPOM, "builtin/lighting/interactionSM", "_parallel_PBR_xpom", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_XPOM, "builtin/lighting/interactionSM", "_parallel_skinned_PBR_xpom", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_XPOM, "builtin/lighting/interactionSM", "_atlas_spot_PBR_xpom", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_XPOM, "builtin/lighting/interactionSM", "_atlas_spot_skinned_PBR_xpom", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_XPOM, "builtin/lighting/interactionSM", "_atlas_point_PBR_xpom", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_XPOM, "builtin/lighting/interactionSM", "_atlas_point_skinned_PBR_xpom", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_XPOM, "builtin/lighting/interactionSM", "_atlas_parallel_PBR_xpom", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_XPOM, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_PBR_xpom", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_XSLOT_XLF, "builtin/lighting/interactionSM", "_spot_PBR_xslot_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_XSLOT_XLF, "builtin/lighting/interactionSM", "_spot_skinned_PBR_xslot_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_XSLOT_XLF, "builtin/lighting/interactionSM", "_point_PBR_xslot_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_XSLOT_XLF, "builtin/lighting/interactionSM", "_point_skinned_PBR_xslot_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_XSLOT_XLF, "builtin/lighting/interactionSM", "_parallel_PBR_xslot_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_XSLOT_XLF, "builtin/lighting/interactionSM", "_parallel_skinned_PBR_xslot_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_XSLOT_XLF, "builtin/lighting/interactionSM", "_atlas_spot_PBR_xslot_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_XSLOT_XLF, "builtin/lighting/interactionSM", "_atlas_spot_skinned_PBR_xslot_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_XSLOT_XLF, "builtin/lighting/interactionSM", "_atlas_point_PBR_xslot_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_XSLOT_XLF, "builtin/lighting/interactionSM", "_atlas_point_skinned_PBR_xslot_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_XSLOT_XLF, "builtin/lighting/interactionSM", "_atlas_parallel_PBR_xslot_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_XSLOT_XLF, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_PBR_xslot_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "1" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_XPOM_XLF, "builtin/lighting/interactionSM", "_spot_PBR_xpom_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_XPOM_XLF, "builtin/lighting/interactionSM", "_spot_skinned_PBR_xpom_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_XPOM_XLF, "builtin/lighting/interactionSM", "_point_PBR_xpom_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_XPOM_XLF, "builtin/lighting/interactionSM", "_point_skinned_PBR_xpom_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_XPOM_XLF, "builtin/lighting/interactionSM", "_parallel_PBR_xpom_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_XPOM_XLF, "builtin/lighting/interactionSM", "_parallel_skinned_PBR_xpom_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_XPOM_XLF, "builtin/lighting/interactionSM", "_atlas_spot_PBR_xpom_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_XPOM_XLF, "builtin/lighting/interactionSM", "_atlas_spot_skinned_PBR_xpom_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_XPOM_XLF, "builtin/lighting/interactionSM", "_atlas_point_PBR_xpom_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_XPOM_XLF, "builtin/lighting/interactionSM", "_atlas_point_skinned_PBR_xpom_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_XPOM_XLF, "builtin/lighting/interactionSM", "_atlas_parallel_PBR_xpom_xlf", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" }, { "USE_LIGHTFROXEL", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_XPOM_XLF, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_PBR_xpom_xlf", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SLOT_MODE", "2" }, { "USE_LIGHTFROXEL", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED },
		// ---- END WP-SLOT ----
		// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): 62 _xsss builtins ----
		{ BUILTIN_FORWARD_XSSS, "builtin/lighting/forward", "_xsss", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSS },
		{ BUILTIN_FORWARD_SKINNED_XSSS, "builtin/lighting/forward", "_skinned_xsss", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSS_SKINNED },
		{ BUILTIN_FORWARD_PBR_XSSS, "builtin/lighting/forward", "_PBR_xsss", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSS },
		{ BUILTIN_FORWARD_PBR_SKINNED_XSSS, "builtin/lighting/forward", "_PBR_skinned_xsss", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSS_SKINNED },
		{ BUILTIN_FORWARD_LIGHTGRID_XSSS, "builtin/lighting/forward", "_lightgrid_xsss", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSS },
		{ BUILTIN_FORWARD_LIGHTGRID_SKINNED_XSSS, "builtin/lighting/forward", "_lightgrid_skinned_xsss", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSS_SKINNED },
		{ BUILTIN_FORWARD_LIGHTGRID_PBR_XSSS, "builtin/lighting/forward", "_lightgrid_PBR_xsss", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSS },
		{ BUILTIN_FORWARD_LIGHTGRID_PBR_SKINNED_XSSS, "builtin/lighting/forward", "_lightgrid_PBR_skinned_xsss", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "1" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "0" }, { "USE_SHADING_EXT", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSS_SKINNED },
		{ BUILTIN_FORWARD_TRANSLUCENT_XSSS, "builtin/lighting/forward", "_translucent_xsss", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSS },
		{ BUILTIN_FORWARD_TRANSLUCENT_SKINNED_XSSS, "builtin/lighting/forward", "_translucent_skinned_xsss", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "0" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSS_SKINNED },
		{ BUILTIN_FORWARD_TRANSLUCENT_PBR_XSSS, "builtin/lighting/forward", "_translucent_PBR_xsss", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSS },
		{ BUILTIN_FORWARD_TRANSLUCENT_PBR_SKINNED_XSSS, "builtin/lighting/forward", "_translucent_PBR_skinned_xsss", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_LIGHTGRID", "0" }, { "USE_WAVE_OPS", useWaveOps }, { "USE_TRANSLUCENT", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_FORWARD_SSS_SKINNED },
		{ BUILTIN_PBR_INTERACTION_XSSS, "builtin/lighting/interaction", "_PBR_xsss", { { "USE_GPU_SKINNING", "0" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION ) }, { "USE_SHADING_EXT", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION },
		{ BUILTIN_PBR_INTERACTION_SKINNED_XSSS, "builtin/lighting/interaction", "_skinned_PBR_xsss", { { "USE_GPU_SKINNING", "1" }, { "USE_PBR", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_DRAW_INTERACTION_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_DRAW_INTERACTION_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_XSSS, "builtin/lighting/interactionSM", "_spot_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_XSSS, "builtin/lighting/interactionSM", "_spot_skinned_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_XSSS, "builtin/lighting/interactionSM", "_point_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_XSSS, "builtin/lighting/interactionSM", "_point_skinned_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_XSSS, "builtin/lighting/interactionSM", "_parallel_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_XSSS, "builtin/lighting/interactionSM", "_parallel_skinned_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_XSSS, "builtin/lighting/interactionSM", "_spot_PBR_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_XSSS, "builtin/lighting/interactionSM", "_spot_skinned_PBR_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_XSSS, "builtin/lighting/interactionSM", "_point_PBR_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_XSSS, "builtin/lighting/interactionSM", "_point_skinned_PBR_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_XSSS, "builtin/lighting/interactionSM", "_parallel_PBR_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_XSSS, "builtin/lighting/interactionSM", "_parallel_skinned_PBR_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_XSSS, "builtin/lighting/interactionSM", "_atlas_spot_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_XSSS, "builtin/lighting/interactionSM", "_atlas_spot_skinned_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_XSSS, "builtin/lighting/interactionSM", "_atlas_point_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_XSSS, "builtin/lighting/interactionSM", "_atlas_point_skinned_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_XSSS, "builtin/lighting/interactionSM", "_atlas_parallel_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_XSSS, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_XSSS, "builtin/lighting/interactionSM", "_atlas_spot_PBR_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_XSSS, "builtin/lighting/interactionSM", "_atlas_spot_skinned_PBR_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_XSSS, "builtin/lighting/interactionSM", "_atlas_point_PBR_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_XSSS, "builtin/lighting/interactionSM", "_atlas_point_skinned_PBR_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_XSSS, "builtin/lighting/interactionSM", "_atlas_parallel_PBR_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_XSSS, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_PBR_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED ) }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_FOG_XSSS, "builtin/lighting/interactionSM", "_spot_fog_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_FOG_XSSS, "builtin/lighting/interactionSM", "_spot_skinned_fog_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_FOG_XSSS, "builtin/lighting/interactionSM", "_point_fog_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_FOG_XSSS, "builtin/lighting/interactionSM", "_point_skinned_fog_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_FOG_XSSS, "builtin/lighting/interactionSM", "_parallel_fog_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_FOG },
		{ BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_FOG_XSSS, "builtin/lighting/interactionSM", "_parallel_skinned_fog_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_FOG_XSSS, "builtin/lighting/interactionSM", "_spot_PBR_fog_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_FOG_XSSS, "builtin/lighting/interactionSM", "_spot_skinned_PBR_fog_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_FOG_XSSS, "builtin/lighting/interactionSM", "_point_PBR_fog_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_FOG_XSSS, "builtin/lighting/interactionSM", "_point_skinned_PBR_fog_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_FOG_XSSS, "builtin/lighting/interactionSM", "_parallel_PBR_fog_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_FOG_XSSS, "builtin/lighting/interactionSM", "_parallel_skinned_PBR_fog_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_FOG_XSSS, "builtin/lighting/interactionSM", "_atlas_spot_fog_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_FOG_XSSS, "builtin/lighting/interactionSM", "_atlas_spot_skinned_fog_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_FOG_XSSS, "builtin/lighting/interactionSM", "_atlas_point_fog_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_FOG_XSSS, "builtin/lighting/interactionSM", "_atlas_point_skinned_fog_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_FOG_XSSS, "builtin/lighting/interactionSM", "_atlas_parallel_fog_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_FOG },
		{ BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_FOG_XSSS, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_fog_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "0" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_FOG_XSSS, "builtin/lighting/interactionSM", "_atlas_spot_PBR_fog_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_FOG_XSSS, "builtin/lighting/interactionSM", "_atlas_spot_skinned_PBR_fog_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_FOG_XSSS, "builtin/lighting/interactionSM", "_atlas_point_PBR_fog_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_FOG_XSSS, "builtin/lighting/interactionSM", "_atlas_point_skinned_PBR_fog_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "1" }, { "LIGHT_PARALLEL", "0" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_FOG_XSSS, "builtin/lighting/interactionSM", "_atlas_parallel_PBR_fog_xsss", { { "USE_GPU_SKINNING", "0" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_FOG },
		{ BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_FOG_XSSS, "builtin/lighting/interactionSM", "_atlas_parallel_skinned_PBR_fog_xsss", { { "USE_GPU_SKINNING", "1" }, { "LIGHT_POINT", "0" }, { "LIGHT_PARALLEL", "1" }, { "USE_PBR", "1" }, { "USE_NORMAL_FMT_RGB8", "0" }, { "USE_SHADOW_ATLAS", "1" }, { "USE_PUSH_CONSTANTS", usePushConstants( BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG ) }, { "USE_FROXEL_FOG", "1" }, { "USE_SHADING_EXT", "1" }, { "USE_LIGHTFROXEL", "1" }, { "USE_SSS", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG },
		// ---- END WP-SSS0/1 + WP-J14 ----
		// ---- WP-J15 & WP-J25 ( Wave 4C ): unified refractive / frosted / hero-mirror surface ----
		{ BUILTIN_REFRACT, "refract", "", { { "USE_GPU_SKINNING", "0" }, { "USE_MIRROR", "0" }, { "USE_FROXEL_FOG", "0" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_REFRACT },
		{ BUILTIN_REFRACT_FOG, "refract", "_fog", { { "USE_GPU_SKINNING", "0" }, { "USE_MIRROR", "0" }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_REFRACT_FOG },
		{ BUILTIN_REFRACT_MIRROR, "refract", "_mirror", { { "USE_GPU_SKINNING", "0" }, { "USE_MIRROR", "1" }, { "USE_FROXEL_FOG", "0" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_REFRACT },
		{ BUILTIN_REFRACT_MIRROR_FOG, "refract", "_mirror_fog", { { "USE_GPU_SKINNING", "0" }, { "USE_MIRROR", "1" }, { "USE_FROXEL_FOG", "1" } }, false, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_REFRACT_FOG },
		{ BUILTIN_REFRACT_SKINNED, "refract", "_skinned", { { "USE_GPU_SKINNING", "1" }, { "USE_MIRROR", "0" }, { "USE_FROXEL_FOG", "0" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_REFRACT_SKINNED },
		{ BUILTIN_REFRACT_SKINNED_FOG, "refract", "_skinned_fog", { { "USE_GPU_SKINNING", "1" }, { "USE_MIRROR", "0" }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_REFRACT_SKINNED_FOG },
		{ BUILTIN_REFRACT_SKINNED_MIRROR, "refract", "_skinned_mirror", { { "USE_GPU_SKINNING", "1" }, { "USE_MIRROR", "1" }, { "USE_FROXEL_FOG", "0" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_REFRACT_SKINNED },
		{ BUILTIN_REFRACT_SKINNED_MIRROR_FOG, "refract", "_skinned_mirror_fog", { { "USE_GPU_SKINNING", "1" }, { "USE_MIRROR", "1" }, { "USE_FROXEL_FOG", "1" } }, true, SHADER_STAGE_DEFAULT, LAYOUT_DRAW_VERT, BINDING_LAYOUT_REFRACT_SKINNED_FOG },
		// ---- END WP-J15 & WP-J25 ----
	};
	int numBuiltins = sizeof( builtins ) / sizeof( builtins[0] );

	renderProgs.SetNum( numBuiltins );

	BlobCacheBegin();		// TRACK V ( V6, row 179 ): the rows of one file read it once
	for( int i = 0; i < numBuiltins; i++ )
	{
		renderProg_t& prog = renderProgs[i];

		prog.name = builtins[i].name;
		prog.builtin = true;
		prog.vertexLayout = builtins[i].layout;
		prog.bindingLayoutType = builtins[i].bindingLayout;

		builtinShaders[builtins[i].index] = i;
		// ---- TRACK V ( V5 ): BindShader_Builtin( i ) binds program i, and the fog twins' map ( FroxelFogTwin ) rests on it:
		// a row out of the enum's order would bind another program ( consultant CN2-1 ) ----
		if( builtins[i].index != i )
		{
			common->FatalError( "builtins[] row %d is builtin %d: the rows must keep the enum's order", i, builtins[i].index );
		}
		// ---- END TRACK V ----

		//if( builtins[i].requireGPUSkinningSupport && !glConfig.gpuSkinningAvailable )
		//{
		// RB: don't try to load shaders that would break the GLSL compiler in the OpenGL driver
		//	continue;
		//}

		//if( i == BUILTIN_TONEMAPPING )
		//{
		//	idLib::Printf( "Loading shader program %s\n", prog.name.c_str() );
		//}

		int vIndex = -1;
		if( builtins[i].stages & SHADER_STAGE_VERTEX )
		{
			vIndex = FindShader( builtins[i].name, SHADER_STAGE_VERTEX, builtins[i].nameOutSuffix, builtins[i].macros, true, builtins[i].layout );
		}

		int fIndex = -1;
		if( builtins[i].stages & SHADER_STAGE_FRAGMENT )
		{
			fIndex = FindShader( builtins[i].name, SHADER_STAGE_FRAGMENT, builtins[i].nameOutSuffix, builtins[i].macros, true, builtins[i].layout );
		}

		int cIndex = -1;
		if( builtins[i].stages & SHADER_STAGE_COMPUTE )
		{
			cIndex = FindShader( builtins[i].name, SHADER_STAGE_COMPUTE, builtins[i].nameOutSuffix, builtins[i].macros, true, builtins[i].layout );
		}

		idLib::Printf( "Loading shader program %s\n", prog.name.c_str() );

		if( vIndex > -1 && ( fIndex > -1 || ( builtins[i].stages & SHADER_STAGE_FRAGMENT ) == 0 ) )
		{
			LoadProgram( i, vIndex, fIndex );
		}

		if( cIndex > -1 )
		{
			LoadComputeProgram( i, cIndex );
		}
	}
	BlobCacheEnd( "start-up" );		// TRACK V ( V6 )

	r_pbrDebug.ClearModified();

	uniforms.SetNum( RENDERPARM_TOTAL, vec4_zero );

	{
		renderProgs[builtinShaders[BUILTIN_COLOR_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_INTERACTION_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_INTERACTION_AMBIENT_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_ENVIRONMENT_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_BUMPY_ENVIRONMENT_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_BUMPY_ENVIRONMENT2_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_BUMPY_ENVIRONMENT2_SSR_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_DEPTH_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_DEPTH_ONLY_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_BLENDLIGHT_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_FOG_SKINNED]].usesJoints = true;

		renderProgs[builtinShaders[BUILTIN_DEBUG_LIGHTGRID_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_DEBUG_OCTAHEDRON_SKINNED]].usesJoints = true;

		renderProgs[builtinShaders[BUILTIN_AMBIENT_LIGHTING_IBL_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_AMBIENT_LIGHTING_IBL_PBR_SKINNED]].usesJoints = true;

		renderProgs[builtinShaders[BUILTIN_AMBIENT_LIGHTGRID_IBL_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_AMBIENT_LIGHTGRID_IBL_PBR_SKINNED]].usesJoints = true;

		// ---- TRACK K ( WP-K4 ): the ROUGHNESS rows with skinning ( every second row, skinning fastest ) ----
		for( int k = BUILTIN_SSR_GBUFFER; k <= BUILTIN_SSR_GBUFFER_PBR_SKINNED_DSET_CENSUS; k++ )
		{
			if( ( ( k - BUILTIN_SSR_GBUFFER ) & 1 ) != 0 )
			{
				renderProgs[builtinShaders[k]].usesJoints = true;
			}
		}
		// ---- TRACK K end ----
		// ---- TRACK K ( WP-K5 ): the SSR twins with skinning ( every second row, skinning fastest ) ----
		for( int k = BUILTIN_AMBIENT_LIGHTING_IBL_XSSR; k <= BUILTIN_FORWARD_LIGHTGRID_PBR_SKINNED_XSSR; k++ )
		{
			if( ( ( k - BUILTIN_AMBIENT_LIGHTING_IBL_XSSR ) & 1 ) != 0 )
			{
				renderProgs[builtinShaders[k]].usesJoints = true;
			}
		}
		// ---- TRACK K end ----
		// ---- TRACK L ( WP-L1 ): skinned light froxel interactionSM twins ----
		for( int k = BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_XLF; k <= BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_FOG_XLF; k++ )
		{
			if( ( ( k - BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_XLF ) & 1 ) != 0 )
			{
				renderProgs[builtinShaders[k]].usesJoints = true;
			}
		}
		// ---- TRACK L end ----

		// track F ( F2 )
		renderProgs[builtinShaders[BUILTIN_FORWARD_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_FORWARD_PBR_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_FORWARD_LIGHTGRID_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_FORWARD_LIGHTGRID_PBR_SKINNED]].usesJoints = true;
		// ---- WP-PPR2 ( Wave 3C ): skinned translucent forward + XPPR builtins ----
		renderProgs[builtinShaders[BUILTIN_FORWARD_TRANSLUCENT_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_FORWARD_TRANSLUCENT_PBR_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_FORWARD_TRANSLUCENT_SKINNED_XPPR]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_FORWARD_TRANSLUCENT_PBR_SKINNED_XPPR]].usesJoints = true;

		renderProgs[builtinShaders[BUILTIN_SMALL_GEOMETRY_BUFFER_SKINNED]].usesJoints = true;
		// ---- WP-DEC1 ( Wave 3A / H5 ) ----
		renderProgs[builtinShaders[BUILTIN_DECAL_NORMALS_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_DECAL_NORMALS_RMW_SKINNED]].usesJoints = true;

		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_AMBIENT_SKINNED]].usesJoints = true;

		renderProgs[builtinShaders[BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED]].usesJoints = true;

		renderProgs[builtinShaders[BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED]].usesJoints = true;

		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED]].usesJoints = true;

		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED]].usesJoints = true;

		// ---- TRACK V ( V5 ): the skinned fog twins, as their bases ----
		renderProgs[builtinShaders[BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED_GLOW]].usesJoints = true;			// WP-J21
		renderProgs[builtinShaders[BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED_FOG_GLOW]].usesJoints = true;		// WP-J21
		renderProgs[builtinShaders[BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED_A2C]].usesJoints = true;			// TRACK J ( WP-J17 )
		renderProgs[builtinShaders[BUILTIN_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_POINT_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_PARALLEL_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_INTERACTION_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_INTERACTION_AMBIENT_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_PBR_INTERACTION_AMBIENT_SKINNED_FOG]].usesJoints = true;
		// ---- END TRACK V ----
		// ---- WP-J15 & WP-J25 ( Wave 4C ) ----
		renderProgs[builtinShaders[BUILTIN_REFRACT_SKINNED]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_REFRACT_SKINNED_FOG]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_REFRACT_SKINNED_MIRROR]].usesJoints = true;
		renderProgs[builtinShaders[BUILTIN_REFRACT_SKINNED_MIRROR_FOG]].usesJoints = true;
		// ---- END WP-J15 & WP-J25 ----
	}

	// ---- MS ( S-b1 EXT ): the twin table, from the rows' names: a row whose suffix ends in "_ext" is the twin of the earlier
	// row with the same name and the suffix without it. Fails at start-up on an unmatched or doubled twin, a twin whose binding
	// layout or skinning differs from its base row's, or a count other than the 76 rows above. A skinned twin uses joints ----
	// The _def rows ( 2026-11-30 ) are matched the same way into shadingDefTwin: suffix "_def", 76 rows ( the ambient 8 since
	// 2026-12-01 ), each base row one
	// that has an _ext twin too
	for( int i = 0; i < MAX_BUILTINS; i++ )
	{
		shadingExtTwin[i] = -1;
		shadingDefTwin[i] = -1;
	}
	int shadingExtTwinCount = 0;
	int shadingDefTwinCount = 0;
	for( int i = 0; i < numBuiltins; i++ )
	{
		const int suffixLen = idStr::Length( builtins[i].nameOutSuffix );
		if( suffixLen < 4 )
		{
			continue;
		}
		const bool isExt = idStr::Icmp( builtins[i].nameOutSuffix + suffixLen - 4, "_ext" ) == 0;
		const bool isDef = idStr::Icmp( builtins[i].nameOutSuffix + suffixLen - 4, "_def" ) == 0;
		if( !isExt && !isDef )
		{
			continue;
		}
		int* table = isExt ? shadingExtTwin : shadingDefTwin;
		idStr baseSuffix( builtins[i].nameOutSuffix );
		baseSuffix.CapLength( suffixLen - 4 );
		int baseRow = -1;
		for( int j = 0; j < i; j++ )
		{
			if( idStr::Icmp( builtins[j].name, builtins[i].name ) == 0 && idStr::Icmp( builtins[j].nameOutSuffix, baseSuffix.c_str() ) == 0 )
			{
				baseRow = j;
				break;
			}
		}
		if( baseRow < 0 || table[builtins[baseRow].index] >= 0 )
		{
			common->FatalError( "builtins[] row %d ( %s%s ): no base row, or its base row has a twin already", i, builtins[i].name, builtins[i].nameOutSuffix );
		}
		if( isDef && shadingExtTwin[builtins[baseRow].index] < 0 )
		{
			common->FatalError( "builtins[] row %d ( %s%s ): a _def row whose base row has no _ext twin above it", i, builtins[i].name, builtins[i].nameOutSuffix );
		}
		if( builtins[i].bindingLayout != builtins[baseRow].bindingLayout || builtins[i].requireGPUSkinningSupport != builtins[baseRow].requireGPUSkinningSupport )
		{
			common->FatalError( "builtins[] row %d ( %s%s ): its binding layout or skinning differs from its base row's", i, builtins[i].name, builtins[i].nameOutSuffix );
		}
		table[builtins[baseRow].index] = builtins[i].index;
		if( builtins[i].requireGPUSkinningSupport )
		{
			renderProgs[builtinShaders[builtins[i].index]].usesJoints = true;
		}
		if( isExt )
		{
			shadingExtTwinCount++;
		}
		else
		{
			shadingDefTwinCount++;
		}
	}
	if( shadingExtTwinCount != 76 || shadingDefTwinCount != 76 )
	{
		common->FatalError( "builtins[]: %d USE_SHADING_EXT twins and %d _def rows, 76 and 76 expected", shadingExtTwinCount, shadingDefTwinCount );
	}
	// ---- END MS ----

	// ---- WP-SLOT ( Wave 4A ): populate slotLeanTwin (_xslot) and slotPomTwin (_xpom) tables ----
	for( int i = 0; i < MAX_BUILTINS; i++ )
	{
		slotLeanTwin[i] = -1;
		slotPomTwin[i] = -1;
	}
	int slotLeanCount = 0;
	int slotPomCount = 0;
	for( int i = 0; i < numBuiltins; i++ )
	{
		const int suffixLen = idStr::Length( builtins[i].nameOutSuffix );
		const bool isLean = ( suffixLen >= 6 && idStr::Icmp( builtins[i].nameOutSuffix + suffixLen - 6, "_xslot" ) == 0 );
		const bool isPom = ( suffixLen >= 5 && idStr::Icmp( builtins[i].nameOutSuffix + suffixLen - 5, "_xpom" ) == 0 );
		if( !isLean && !isPom )
		{
			continue;
		}
		int* table = isLean ? slotLeanTwin : slotPomTwin;
		idStr baseSuffix( builtins[i].nameOutSuffix );
		baseSuffix.CapLength( suffixLen - ( isLean ? 6 : 5 ) );
		int baseRow = -1;
		for( int j = 0; j < i; j++ )
		{
			if( idStr::Icmp( builtins[j].name, builtins[i].name ) == 0 && idStr::Icmp( builtins[j].nameOutSuffix, baseSuffix.c_str() ) == 0 )
			{
				baseRow = j;
				break;
			}
		}
		if( baseRow < 0 || table[builtins[baseRow].index] >= 0 )
		{
			common->FatalError( "builtins[] row %d ( %s%s ): no base row, or its base row has a slot twin already", i, builtins[i].name, builtins[i].nameOutSuffix );
		}
		const int baseIdx = builtins[baseRow].index;
		if( shadingExtTwin[baseIdx] < 0 )
		{
			common->FatalError( "builtins[] row %d ( %s%s ): base row has no _ext twin", i, builtins[i].name, builtins[i].nameOutSuffix );
		}
		bindingLayoutType_t expectedLayout = builtins[baseRow].bindingLayout;
		if( expectedLayout == BINDING_LAYOUT_FORWARD )
		{
			expectedLayout = BINDING_LAYOUT_FORWARD_SSR;
		}
		else if( expectedLayout == BINDING_LAYOUT_FORWARD_SKINNED )
		{
			expectedLayout = BINDING_LAYOUT_FORWARD_SSR_SKINNED;
		}
		else if( expectedLayout == BINDING_LAYOUT_AMBIENT_LIGHTING_IBL )
		{
			expectedLayout = BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR;
		}
		else if( expectedLayout == BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED )
		{
			expectedLayout = BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED;
		}
		if( builtins[i].bindingLayout != expectedLayout || builtins[i].requireGPUSkinningSupport != builtins[baseRow].requireGPUSkinningSupport )
		{
			common->FatalError( "builtins[] row %d ( %s%s ): unexpected binding layout or skinning for slot twin", i, builtins[i].name, builtins[i].nameOutSuffix );
		}
		table[baseIdx] = builtins[i].index;
		table[shadingExtTwin[baseIdx]] = builtins[i].index;
		if( builtins[i].requireGPUSkinningSupport )
		{
			renderProgs[builtinShaders[builtins[i].index]].usesJoints = true;
		}
		if( isLean )
		{
			slotLeanCount++;
		}
		else
		{
			slotPomCount++;
		}
	}
	if( slotLeanCount != 22 || slotPomCount != 22 )
	{
		common->FatalError( "builtins[]: %d _xslot and %d _xpom rows, 22 and 22 expected", slotLeanCount, slotPomCount );
	}
	for( int k = BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_XSLOT_XLF; k <= BUILTIN_PBR_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_XPOM_XLF; k++ )
	{
		if( ( ( k - BUILTIN_PBR_INTERACTION_SHADOW_MAPPING_SPOT_XSLOT_XLF ) & 1 ) != 0 )
		{
			renderProgs[builtinShaders[k]].usesJoints = true;
		}
	}
	// ---- END WP-SLOT ----

	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): populate sssTwin (_xsss) table ----
	for( int i = 0; i < MAX_BUILTINS; i++ )
	{
		sssTwin[i] = -1;
	}
	int sssTwinCount = 0;
	for( int i = 0; i < numBuiltins; i++ )
	{
		const int suffixLen = idStr::Length( builtins[i].nameOutSuffix );
		if( suffixLen < 5 || idStr::Icmp( builtins[i].nameOutSuffix + suffixLen - 5, "_xsss" ) != 0 )
		{
			continue;
		}
		idStr baseSuffix( builtins[i].nameOutSuffix );
		baseSuffix.CapLength( suffixLen - 5 );
		int baseRow = -1;
		for( int j = 0; j < i; j++ )
		{
			if( idStr::Icmp( builtins[j].name, builtins[i].name ) == 0 && idStr::Icmp( builtins[j].nameOutSuffix, baseSuffix.c_str() ) == 0 )
			{
				baseRow = j;
				break;
			}
		}
		if( baseRow < 0 || sssTwin[builtins[baseRow].index] >= 0 )
		{
			common->FatalError( "builtins[] row %d ( %s%s ): no base row, or its base row has an sss twin already", i, builtins[i].name, builtins[i].nameOutSuffix );
		}
		const int baseIdx = builtins[baseRow].index;
		if( shadingExtTwin[baseIdx] < 0 )
		{
			common->FatalError( "builtins[] row %d ( %s%s ): base row has no _ext twin", i, builtins[i].name, builtins[i].nameOutSuffix );
		}
		bindingLayoutType_t expectedLayout = builtins[baseRow].bindingLayout;
		if( expectedLayout == BINDING_LAYOUT_FORWARD )
		{
			expectedLayout = BINDING_LAYOUT_FORWARD_SSS;
		}
		else if( expectedLayout == BINDING_LAYOUT_FORWARD_SKINNED )
		{
			expectedLayout = BINDING_LAYOUT_FORWARD_SSS_SKINNED;
		}
		else if( expectedLayout == BINDING_LAYOUT_DRAW_INTERACTION_SM )
		{
			expectedLayout = BINDING_LAYOUT_INTERACTION_SM_SSS;
		}
		else if( expectedLayout == BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED )
		{
			expectedLayout = BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED;
		}
		else if( expectedLayout == BINDING_LAYOUT_INTERACTION_SM_FOG )
		{
			expectedLayout = BINDING_LAYOUT_INTERACTION_SM_SSS_FOG;
		}
		else if( expectedLayout == BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG )
		{
			expectedLayout = BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG;
		}
		if( builtins[i].bindingLayout != expectedLayout || builtins[i].requireGPUSkinningSupport != builtins[baseRow].requireGPUSkinningSupport )
		{
			common->FatalError( "builtins[] row %d ( %s%s ): unexpected binding layout or skinning for sss twin", i, builtins[i].name, builtins[i].nameOutSuffix );
		}
		sssTwin[baseIdx] = builtins[i].index;
		sssTwin[shadingExtTwin[baseIdx]] = builtins[i].index;
		if( builtins[i].requireGPUSkinningSupport )
		{
			renderProgs[builtinShaders[builtins[i].index]].usesJoints = true;
		}
		sssTwinCount++;
	}
	if( sssTwinCount != 62 )
	{
		common->FatalError( "builtins[]: %d _xsss rows, 62 expected", sssTwinCount );
	}
	// ---- END WP-SSS0/1 + WP-J14 ----

	cmdSystem->AddCommand( "reloadShaders", R_ReloadShaders, CMD_FL_RENDERER, "reloads shaders" );
}

/*
================================================================================================
idRenderProgManager::LoadAllShaders()
================================================================================================
*/
void idRenderProgManager::LoadAllShaders()
{
	BlobCacheBegin();		// TRACK V ( V6, row 179 ): the shaders of one file that follow each other read it once
	for( int i = 0; i < shaders.Num(); i++ )
	{
		LoadShader( i, shaders[i].stage );
	}
	BlobCacheEnd( "reloadShaders" );		// TRACK V ( V6 )

	for( int i = 0; i < renderProgs.Num(); ++i )
	{
		if( renderProgs[i].computeShaderIndex != -1 )
		{
			LoadComputeProgram( i, renderProgs[i].computeShaderIndex );
			continue;
		}
		if( renderProgs[i].vertexShaderIndex == -1 )
		{
			// RB: skip reloading because we didn't load it initially
			continue;
		}

		LoadProgram( i, renderProgs[i].vertexShaderIndex, renderProgs[i].fragmentShaderIndex );
	}
}



/*
================================================================================================
idRenderProgManager::Shutdown()
================================================================================================
*/
void idRenderProgManager::Shutdown()
{
	KillAllShaders();

	// SRS - Delete renderprogs builtin binding layouts
	for( int i = 0; i < renderProgs.Num(); i++ )
	{
		for( int j = 0; j < renderProgs[i].bindingLayouts.Num(); j++ )
		{
			renderProgs[i].bindingLayouts[j].Reset();
		}
	}

	// SRS - Delete binding layouts
	for( int i = 0; i < bindingLayouts.Num(); i++ )
	{
		for( int j = 0; j < bindingLayouts[i].Num(); j++ )
		{
			bindingLayouts[i][j].Reset();
		}
	}

	// SRS - Unmap buffer memory using overloaded = operator
	for( int i = 0; i < constantBuffer.Num(); i++ )
	{
		constantBuffer[i] = nullptr;
	}
}

/*
================================================================================================
idRenderProgManager::FindVertexShader
================================================================================================
*/

// TODO REMOVE
int idRenderProgManager::FindShader( const char* name, rpStage_t stage )
{
	idStr shaderName( name );
	shaderName.StripFileExtension();

	for( int i = 0; i < shaders.Num(); i++ )
	{
		shader_t& shader = shaders[i];
		if( shader.name.Icmp( shaderName.c_str() ) == 0 && shader.stage == stage )
		{
			LoadShader( i, stage );
			return i;
		}
	}

	// Load it.
	shader_t shader;
	shader.name = shaderName;
	shader.stage = stage;

	int index = shaders.Append( shader );
	LoadShader( index, stage );

	return index;
}


int idRenderProgManager::FindShader( const char* name, rpStage_t stage, const char* nameOutSuffix, const idList<shaderMacro_t>& macros, bool builtin, vertexLayoutType_t vertexLayout )
{
	idStr shaderName( name );
	shaderName.StripFileExtension();

	// ---- MS ( S-b1 EXT ): USE_SHADING_EXT twins only the pixel stage ( shaders.cfg has no vertex lines with it ). A vertex
	// lookup with the macro drops it and the suffix's "_ext", so it finds, or loads, the base row's vertex shader ----
	idStr effectiveSuffix( nameOutSuffix );
	idList<shaderMacro_t> filteredMacros;
	const idList<shaderMacro_t>* effectiveMacros = &macros;
	// ---- WP-J15 & WP-J25 ( Wave 4C ): refract VS only permutes USE_GPU_SKINNING; PS only permutes USE_MIRROR & USE_FROXEL_FOG ----
	if( idStr::Icmp( shaderName, "refract" ) == 0 )
	{
		if( stage == SHADER_STAGE_VERTEX )
		{
			bool isSkinned = false;
			for( int i = 0; i < macros.Num(); i++ )
			{
				if( macros[i].name.Cmp( "USE_GPU_SKINNING" ) == 0 )
				{
					filteredMacros.Append( macros[i] );
					isSkinned = ( macros[i].definition.Cmp( "1" ) == 0 );
				}
			}
			effectiveMacros = &filteredMacros;
			effectiveSuffix = isSkinned ? "_skinned" : "";
		}
		else if( stage == SHADER_STAGE_FRAGMENT )
		{
			for( int i = 0; i < macros.Num(); i++ )
			{
				if( macros[i].name.Cmp( "USE_MIRROR" ) == 0 || macros[i].name.Cmp( "USE_FROXEL_FOG" ) == 0 )
				{
					filteredMacros.Append( macros[i] );
				}
			}
			effectiveMacros = &filteredMacros;
			effectiveSuffix.Replace( "_skinned", "" );
		}
	}
	else if( stage == SHADER_STAGE_VERTEX )
	{
		bool droppedShadingExt = false;
		bool droppedEmissive = false;
		for( int i = 0; i < macros.Num(); i++ )
		{
			if( macros[i].name.Cmp( "USE_SHADING_EXT" ) == 0 || macros[i].name.Cmp( "USE_LIGHTFROXEL" ) == 0 || macros[i].name.Cmp( "USE_SLOT_MODE" ) == 0 || macros[i].name.Cmp( "USE_SSS" ) == 0 )
			{
				droppedShadingExt = true;
			}
			else if( macros[i].name.Cmp( "USE_EMISSIVE" ) == 0 )
			{
				droppedEmissive = true;
			}
			else
			{
				filteredMacros.Append( macros[i] );
			}
		}
		if( droppedShadingExt || droppedEmissive )
		{
			effectiveMacros = &filteredMacros;
			if( droppedEmissive )
			{
				effectiveSuffix.Replace( "_emissive", "" );
			}
			// Strip WP-SSS "_xsss" first so "_spot_fog_xsss" -> "_spot_fog"
			if( droppedShadingExt && effectiveSuffix.Length() >= 5 && idStr::Icmp( effectiveSuffix.c_str() + effectiveSuffix.Length() - 5, "_xsss" ) == 0 )
			{
				effectiveSuffix.CapLength( effectiveSuffix.Length() - 5 );
			}
			// Strip "_ext", "_def", and WP-L1 "_xlf" first so compound "_xslot_xlf" / "_xpom_xlf" also strip cleanly
			if( droppedShadingExt && effectiveSuffix.Length() >= 4 && ( idStr::Icmp( effectiveSuffix.c_str() + effectiveSuffix.Length() - 4, "_ext" ) == 0 ||
												   idStr::Icmp( effectiveSuffix.c_str() + effectiveSuffix.Length() - 4, "_def" ) == 0 ||
												   idStr::Icmp( effectiveSuffix.c_str() + effectiveSuffix.Length() - 4, "_xlf" ) == 0 ) )
			{
				effectiveSuffix.CapLength( effectiveSuffix.Length() - 4 );
			}
			// "_xslot" (6) / "_xpom" (5) reuse base row vertex shaders directly
			if( droppedShadingExt && effectiveSuffix.Length() >= 6 && idStr::Icmp( effectiveSuffix.c_str() + effectiveSuffix.Length() - 6, "_xslot" ) == 0 )
			{
				effectiveSuffix.CapLength( effectiveSuffix.Length() - 6 );
			}
			else if( droppedShadingExt && effectiveSuffix.Length() >= 5 && idStr::Icmp( effectiveSuffix.c_str() + effectiveSuffix.Length() - 5, "_xpom" ) == 0 )
			{
				effectiveSuffix.CapLength( effectiveSuffix.Length() - 5 );
			}
		}
	}
	// ---- END MS ----

	for( int i = 0; i < shaders.Num(); i++ )
	{
		shader_t& shader = shaders[i];
		if( shader.name.Icmp( shaderName ) == 0 && shader.stage == stage && shader.nameOutSuffix.Icmp( effectiveSuffix.c_str() ) == 0 )
		{
			LoadShader( i, stage );
			return i;
		}
	}

	// Load it.
	shader_t shader;
	shader.name = shaderName;
	shader.nameOutSuffix = effectiveSuffix;		// MS ( S-b1 EXT )
	shader.shaderFeatures = 0;
	shader.builtin = builtin;
	shader.stage = stage;
	shader.macros = *effectiveMacros;			// MS ( S-b1 EXT )

	int index = shaders.Append( shader );
	LoadShader( index, stage );

	return index;
}

nvrhi::ShaderHandle idRenderProgManager::GetShader( int index )
{
	return shaders[index].handle;
}

programInfo_t idRenderProgManager::GetProgramInfo( int index )
{
	programInfo_t info;

	renderProg_t& prog = renderProgs[index];

	info.bindingLayoutType = prog.bindingLayoutType;

	info.usesPushConstants = layoutTypeAttributes[prog.bindingLayoutType].pcEnabled;

	if( prog.vertexShaderIndex > -1 && prog.vertexShaderIndex < shaders.Num() )
	{
		info.vs = GetShader( prog.vertexShaderIndex );
	}
	if( prog.fragmentShaderIndex > -1 && prog.fragmentShaderIndex < shaders.Num() )
	{
		info.ps = GetShader( prog.fragmentShaderIndex );
	}
	if( prog.computeShaderIndex > -1 && prog.computeShaderIndex < shaders.Num() )
	{
		info.cs = GetShader( prog.computeShaderIndex );
	}
	info.inputLayout = prog.inputLayout;
	info.bindingLayouts = &prog.bindingLayouts;

	return info;
}

idStr idRenderProgManager::GetProgramId( int index ) const
{
	const renderProg_t& prog = renderProgs[index];
	idStr id;
	const int stages[2] = { prog.vertexShaderIndex, prog.fragmentShaderIndex };
	for( int i = 0; i < 2; i++ )
	{
		if( stages[i] >= 0 && stages[i] < shaders.Num() )
		{
			id += shaders[stages[i]].name;
			id += shaders[stages[i]].nameOutSuffix;
		}
		id += "|";
	}
	id += va( "%d|%d", ( int )prog.vertexLayout, ( int )prog.bindingLayoutType );
	return id;
}

bool idRenderProgManager::IsShaderBound() const
{
	return ( currentIndex != -1 );
}

/*
================================================================================================
idRenderProgManager::SetRenderParms
================================================================================================
*/
void idRenderProgManager::SetRenderParms( renderParm_t rp, const float values[], int num )
{
	for( int i = 0; i < num; i++ )
	{
		SetRenderParm( ( renderParm_t )( rp + i ), values + ( i * 4 ) );
	}
}

/*
================================================================================================
idRenderProgManager::SetRenderParm
================================================================================================
*/
void idRenderProgManager::SetRenderParm( renderParm_t rp, const float value[4] )
{
	SetUniformValue( rp, value );
}


/*
========================
RpPrintState
========================
*/
void RpPrintState( uint64 stateBits )
{

	// culling
	idLib::Printf( "Culling: " );
	switch( stateBits & GLS_CULL_BITS )
	{
		case GLS_CULL_FRONTSIDED:
			idLib::Printf( "FRONTSIDED -> BACK" );
			break;
		case GLS_CULL_BACKSIDED:
			idLib::Printf( "BACKSIDED -> FRONT" );
			break;
		case GLS_CULL_TWOSIDED:
			idLib::Printf( "TWOSIDED" );
			break;
		default:
			idLib::Printf( "NA" );
			break;
	}
	idLib::Printf( "\n" );

	// polygon mode
	idLib::Printf( "PolygonMode: %s\n", ( stateBits & GLS_POLYMODE_LINE ) ? "LINE" : "FILL" );

	// color mask
	idLib::Printf( "ColorMask: " );
	idLib::Printf( ( stateBits & GLS_REDMASK ) ? "_" : "R" );
	idLib::Printf( ( stateBits & GLS_GREENMASK ) ? "_" : "G" );
	idLib::Printf( ( stateBits & GLS_BLUEMASK ) ? "_" : "B" );
	idLib::Printf( ( stateBits & GLS_ALPHAMASK ) ? "_" : "A" );
	idLib::Printf( "\n" );

	// blend
	idLib::Printf( "Blend: src=" );
	switch( stateBits & GLS_SRCBLEND_BITS )
	{
		case GLS_SRCBLEND_ZERO:
			idLib::Printf( "ZERO" );
			break;
		case GLS_SRCBLEND_ONE:
			idLib::Printf( "ONE" );
			break;
		case GLS_SRCBLEND_DST_COLOR:
			idLib::Printf( "DST_COLOR" );
			break;
		case GLS_SRCBLEND_ONE_MINUS_DST_COLOR:
			idLib::Printf( "ONE_MINUS_DST_COLOR" );
			break;
		case GLS_SRCBLEND_SRC_ALPHA:
			idLib::Printf( "SRC_ALPHA" );
			break;
		case GLS_SRCBLEND_ONE_MINUS_SRC_ALPHA:
			idLib::Printf( "ONE_MINUS_SRC_ALPHA" );
			break;
		case GLS_SRCBLEND_DST_ALPHA:
			idLib::Printf( "DST_ALPHA" );
			break;
		case GLS_SRCBLEND_ONE_MINUS_DST_ALPHA:
			idLib::Printf( "ONE_MINUS_DST_ALPHA" );
			break;
		default:
			idLib::Printf( "NA" );
			break;
	}
	idLib::Printf( ", dst=" );
	switch( stateBits & GLS_DSTBLEND_BITS )
	{
		case GLS_DSTBLEND_ZERO:
			idLib::Printf( "ZERO" );
			break;
		case GLS_DSTBLEND_ONE:
			idLib::Printf( "ONE" );
			break;
		case GLS_DSTBLEND_SRC_COLOR:
			idLib::Printf( "SRC_COLOR" );
			break;
		case GLS_DSTBLEND_ONE_MINUS_SRC_COLOR:
			idLib::Printf( "ONE_MINUS_SRC_COLOR" );
			break;
		case GLS_DSTBLEND_SRC_ALPHA:
			idLib::Printf( "SRC_ALPHA" );
			break;
		case GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA:
			idLib::Printf( "ONE_MINUS_SRC_ALPHA" );
			break;
		case GLS_DSTBLEND_DST_ALPHA:
			idLib::Printf( "DST_ALPHA" );
			break;
		case GLS_DSTBLEND_ONE_MINUS_DST_ALPHA:
			idLib::Printf( "ONE_MINUS_DST_ALPHA" );
			break;
		default:
			idLib::Printf( "NA" );
	}
	idLib::Printf( "\n" );

	// depth func
	idLib::Printf( "DepthFunc: " );
	switch( stateBits & GLS_DEPTHFUNC_BITS )
	{
		case GLS_DEPTHFUNC_EQUAL:
			idLib::Printf( "EQUAL" );
			break;
		case GLS_DEPTHFUNC_ALWAYS:
			idLib::Printf( "ALWAYS" );
			break;
		case GLS_DEPTHFUNC_LESS:
			idLib::Printf( "LEQUAL" );
			break;
		case GLS_DEPTHFUNC_GREATER:
			idLib::Printf( "GEQUAL" );
			break;
		default:
			idLib::Printf( "NA" );
			break;
	}
	idLib::Printf( "\n" );

	// depth mask
	idLib::Printf( "DepthWrite: %s\n", ( stateBits & GLS_DEPTHMASK ) ? "FALSE" : "TRUE" );

	// depth bounds
	idLib::Printf( "DepthBounds: %s\n", ( stateBits & GLS_DEPTH_TEST_MASK ) ? "TRUE" : "FALSE" );

	// depth bias
	idLib::Printf( "DepthBias: %s\n", ( stateBits & GLS_POLYGON_OFFSET ) ? "TRUE" : "FALSE" );

	// stencil
	auto printStencil = [&]( stencilFace_t face, uint64 bits, uint64 mask, uint64 ref )
	{
		idLib::Printf( "Stencil: %s, ", ( bits & ( GLS_STENCIL_FUNC_BITS | GLS_STENCIL_OP_BITS ) ) ? "ON" : "OFF" );
		idLib::Printf( "Face=" );
		switch( face )
		{
			case STENCIL_FACE_FRONT:
				idLib::Printf( "FRONT" );
				break;
			case STENCIL_FACE_BACK:
				idLib::Printf( "BACK" );
				break;
			default:
				idLib::Printf( "BOTH" );
				break;
		}
		idLib::Printf( ", Func=" );
		switch( bits & GLS_STENCIL_FUNC_BITS )
		{
			case GLS_STENCIL_FUNC_NEVER:
				idLib::Printf( "NEVER" );
				break;
			case GLS_STENCIL_FUNC_LESS:
				idLib::Printf( "LESS" );
				break;
			case GLS_STENCIL_FUNC_EQUAL:
				idLib::Printf( "EQUAL" );
				break;
			case GLS_STENCIL_FUNC_LEQUAL:
				idLib::Printf( "LEQUAL" );
				break;
			case GLS_STENCIL_FUNC_GREATER:
				idLib::Printf( "GREATER" );
				break;
			case GLS_STENCIL_FUNC_NOTEQUAL:
				idLib::Printf( "NOTEQUAL" );
				break;
			case GLS_STENCIL_FUNC_GEQUAL:
				idLib::Printf( "GEQUAL" );
				break;
			case GLS_STENCIL_FUNC_ALWAYS:
				idLib::Printf( "ALWAYS" );
				break;
			default:
				idLib::Printf( "NA" );
				break;
		}
		idLib::Printf( ", OpFail=" );
		switch( bits & GLS_STENCIL_OP_FAIL_BITS )
		{
			case GLS_STENCIL_OP_FAIL_KEEP:
				idLib::Printf( "KEEP" );
				break;
			case GLS_STENCIL_OP_FAIL_ZERO:
				idLib::Printf( "ZERO" );
				break;
			case GLS_STENCIL_OP_FAIL_REPLACE:
				idLib::Printf( "REPLACE" );
				break;
			case GLS_STENCIL_OP_FAIL_INCR:
				idLib::Printf( "INCR" );
				break;
			case GLS_STENCIL_OP_FAIL_DECR:
				idLib::Printf( "DECR" );
				break;
			case GLS_STENCIL_OP_FAIL_INVERT:
				idLib::Printf( "INVERT" );
				break;
			case GLS_STENCIL_OP_FAIL_INCR_WRAP:
				idLib::Printf( "INCR_WRAP" );
				break;
			case GLS_STENCIL_OP_FAIL_DECR_WRAP:
				idLib::Printf( "DECR_WRAP" );
				break;
			default:
				idLib::Printf( "NA" );
				break;
		}
		idLib::Printf( ", ZFail=" );
		switch( bits & GLS_STENCIL_OP_ZFAIL_BITS )
		{
			case GLS_STENCIL_OP_ZFAIL_KEEP:
				idLib::Printf( "KEEP" );
				break;
			case GLS_STENCIL_OP_ZFAIL_ZERO:
				idLib::Printf( "ZERO" );
				break;
			case GLS_STENCIL_OP_ZFAIL_REPLACE:
				idLib::Printf( "REPLACE" );
				break;
			case GLS_STENCIL_OP_ZFAIL_INCR:
				idLib::Printf( "INCR" );
				break;
			case GLS_STENCIL_OP_ZFAIL_DECR:
				idLib::Printf( "DECR" );
				break;
			case GLS_STENCIL_OP_ZFAIL_INVERT:
				idLib::Printf( "INVERT" );
				break;
			case GLS_STENCIL_OP_ZFAIL_INCR_WRAP:
				idLib::Printf( "INCR_WRAP" );
				break;
			case GLS_STENCIL_OP_ZFAIL_DECR_WRAP:
				idLib::Printf( "DECR_WRAP" );
				break;
			default:
				idLib::Printf( "NA" );
				break;
		}
		idLib::Printf( ", OpPass=" );
		switch( bits & GLS_STENCIL_OP_PASS_BITS )
		{
			case GLS_STENCIL_OP_PASS_KEEP:
				idLib::Printf( "KEEP" );
				break;
			case GLS_STENCIL_OP_PASS_ZERO:
				idLib::Printf( "ZERO" );
				break;
			case GLS_STENCIL_OP_PASS_REPLACE:
				idLib::Printf( "REPLACE" );
				break;
			case GLS_STENCIL_OP_PASS_INCR:
				idLib::Printf( "INCR" );
				break;
			case GLS_STENCIL_OP_PASS_DECR:
				idLib::Printf( "DECR" );
				break;
			case GLS_STENCIL_OP_PASS_INVERT:
				idLib::Printf( "INVERT" );
				break;
			case GLS_STENCIL_OP_PASS_INCR_WRAP:
				idLib::Printf( "INCR_WRAP" );
				break;
			case GLS_STENCIL_OP_PASS_DECR_WRAP:
				idLib::Printf( "DECR_WRAP" );
				break;
			default:
				idLib::Printf( "NA" );
				break;
		}
		idLib::Printf( ", mask=%llu, ref=%llu\n", mask, ref );
	};

	uint32 mask = uint32( ( stateBits & GLS_STENCIL_FUNC_MASK_BITS ) >> GLS_STENCIL_FUNC_MASK_SHIFT );
	uint32 ref = uint32( ( stateBits & GLS_STENCIL_FUNC_REF_BITS ) >> GLS_STENCIL_FUNC_REF_SHIFT );
	if( stateBits & GLS_SEPARATE_STENCIL )
	{
		printStencil( STENCIL_FACE_FRONT, ( stateBits & GLS_STENCIL_FRONT_OPS ), mask, ref );
		printStencil( STENCIL_FACE_BACK, ( ( stateBits & GLS_STENCIL_BACK_OPS ) >> 12 ), mask, ref );
	}
	else
	{
		printStencil( STENCIL_FACE_NUM, stateBits, mask, ref );
	}
}
