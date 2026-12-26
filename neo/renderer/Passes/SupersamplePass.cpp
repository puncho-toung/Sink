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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "renderer/RenderCommon.h"
#include "SupersamplePass.h"

// WP-J32: supersampling's shrink ( SupersamplePass.h )

compile_time_assert( sizeof( supersampleShrinkConstants_t ) == 64 );

/*
========================
SupersampleShrinkPass::SupersampleShrinkPass

The four permutations of supersample_shrink ( found by name and suffix, as the bloom finds its programs ), their two
layouts and four pipelines, and the three window-size images. Each image starts and ends a command list as a shader
resource: the pass writes it as an unordered access view, the tonemap and the bloom read it. A window smaller than
4 x 4 cannot hold the depth's three levels: the pass is then not valid and the back end takes its fallback
========================
*/
SupersampleShrinkPass::SupersampleShrinkPass( nvrhi::IDevice* device, int windowWidth, int windowHeight )
	: m_Device( device )
	, m_Valid( false )
	, m_Fresh( true )
{
	memset( m_SetInputs, 0, sizeof( m_SetInputs ) );
	m_NextSet[0] = 0;
	m_NextSet[1] = 0;

	if( windowWidth < 4 || windowHeight < 4 )
	{
		return;
	}

	static const char* suffixes[2][2] = { { "_color", "" }, { "_2x2_color", "_2x2" } };
	for( int form = 0; form < 2; form++ )
	{
		for( int outputs = 0; outputs < 2; outputs++ )
		{
			const idList<shaderMacro_t> macros = { { "SHRINK_2X2", form ? "1" : "0" }, { "SHRINK_OUTPUTS", outputs ? "1" : "0" } };
			m_Shaders[form][outputs] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/supersample_shrink", SHADER_STAGE_COMPUTE, suffixes[form][outputs], macros, true, LAYOUT_DRAW_VERT ) );
			if( !m_Shaders[form][outputs] )
			{
				common->Warning( "SupersampleShrinkPass: the shrink's shaders are missing; supersampled views are drawn by a plain copy" );
				return;
			}
		}
	}

	for( int outputs = 0; outputs < 2; outputs++ )
	{
		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::Compute;
		layoutDesc.bindings =
		{
			nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( supersampleShrinkConstants_t ) ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 )
		};
		if( outputs )
		{
			layoutDesc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) );
			layoutDesc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 2 ) );
			layoutDesc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_UAV( 1 ) );
			layoutDesc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_UAV( 2 ) );
			layoutDesc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_UAV( 3 ) );
		}
		m_Layouts[outputs] = m_Device->createBindingLayout( layoutDesc );
		if( !m_Layouts[outputs] )
		{
			return;
		}
		for( int form = 0; form < 2; form++ )
		{
			nvrhi::ComputePipelineDesc pipelineDesc;
			pipelineDesc.bindingLayouts = { m_Layouts[outputs] };
			pipelineDesc.CS = m_Shaders[form][outputs];
			m_Pipelines[form][outputs] = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
			if( !m_Pipelines[form][outputs] )
			{
				return;
			}
		}
	}

	nvrhi::TextureDesc desc;
	desc.dimension = nvrhi::TextureDimension::Texture2D;
	desc.width = windowWidth;
	desc.height = windowHeight;
	desc.mipLevels = 1;
	desc.isUAV = true;
	desc.initialState = nvrhi::ResourceStates::ShaderResource;
	desc.keepInitialState = true;

	desc.format = nvrhi::Format::RGBA16_FLOAT;
	desc.debugName = "_supersampleColor";
	m_Color = m_Device->createTexture( desc );

	desc.format = nvrhi::Format::RG16_FLOAT;
	desc.debugName = "_supersampleGlowMask";
	m_Mask = m_Device->createTexture( desc );

	// the bloom binds the depth as it binds the Hi-Z: whole for level 0, level 2 alone for the fog's glow; level 1 is
	// never written and stays as the first use's clear left it. Three levels fit: the window is 4 x 4 or more
	desc.format = nvrhi::Format::R32_FLOAT;
	desc.mipLevels = 3;
	desc.debugName = "_supersampleDepth";
	m_Depth = m_Device->createTexture( desc );

	m_Valid = m_Color && m_Mask && m_Depth;
	if( !m_Valid )
	{
		common->Warning( "SupersampleShrinkPass: the device could not make the shrink's images; supersampled views are drawn by a plain copy" );
	}
}

/*
========================
SupersampleShrinkPass::Shrink
========================
*/
void SupersampleShrinkPass::ResetForLevelLoad()
{
	// WP-SFX5 (P0-8): clear external binding sets & raw input pointers while preserving compiled compute PSOs
	for( int o = 0; o < 2; o++ )
	{
		for( int s = 0; s < MAX_SETS; s++ )
		{
			m_Sets[o][s] = nullptr;
			m_SetInputs[o][s][0] = NULL;
			m_SetInputs[o][s][1] = NULL;
			m_SetInputs[o][s][2] = NULL;
		}
		m_NextSet[o] = 0;
	}
	m_Fresh = true;
}

bool SupersampleShrinkPass::Shrink( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, nvrhi::ITexture* frame, nvrhi::ITexture* mask, nvrhi::ITexture* hiZ, uint32_t flags )
{
	if( !m_Valid || frame == NULL || ( flags != 0 && ( mask == NULL || hiZ == NULL ) ) )
	{
		return false;
	}

	// the colour alone where the bloom wants neither the mask nor the depth: nothing else is bound or written
	const int outputs = ( flags != 0 ) ? 1 : 0;

	// the set for these inputs, made again when one of them is another image
	int setIndex = -1;
	for( int i = 0; i < MAX_SETS; i++ )
	{
		if( m_Sets[outputs][i] && m_SetInputs[outputs][i][0] == frame && ( !outputs || ( m_SetInputs[outputs][i][1] == mask && m_SetInputs[outputs][i][2] == hiZ ) ) )
		{
			setIndex = i;
			break;
		}
	}
	if( setIndex < 0 )
	{
		setIndex = m_NextSet[outputs];
		m_NextSet[outputs] = ( m_NextSet[outputs] + 1 ) % MAX_SETS;

		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::PushConstants( 0, sizeof( supersampleShrinkConstants_t ) ),
			nvrhi::BindingSetItem::Texture_SRV( 0, frame ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_Color )
		};
		if( outputs )
		{
			setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 1, mask ) );
			setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 2, hiZ ) );
			setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_UAV( 1, m_Mask ) );
			setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_UAV( 2, m_Depth, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ) );
			setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_UAV( 3, m_Depth, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 2, 1, 0, 1 ) ) );
		}
		m_Sets[outputs][setIndex] = m_Device->createBindingSet( setDesc, m_Layouts[outputs] );
		const bool made = m_Sets[outputs][setIndex] != NULL;
		m_SetInputs[outputs][setIndex][0] = made ? frame : NULL;
		m_SetInputs[outputs][setIndex][1] = made ? mask : NULL;
		m_SetInputs[outputs][setIndex][2] = made ? hiZ : NULL;
		if( !made )
		{
			return false;
		}
	}

	const idScreenRect& src = viewDef->viewport;
	const idScreenRect& dst = viewDef->windowRect;

	supersampleShrinkConstants_t constants;
	memset( &constants, 0, sizeof( constants ) );
	constants.srcRect[0] = src.x1;
	constants.srcRect[1] = src.y1;
	constants.srcRect[2] = src.x2 - src.x1 + 1;
	constants.srcRect[3] = src.y2 - src.y1 + 1;
	constants.dstRect[0] = dst.x1;
	constants.dstRect[1] = dst.y1;
	constants.dstRect[2] = dst.x2 - dst.x1 + 1;
	constants.dstRect[3] = dst.y2 - dst.y1 + 1;
	if( constants.srcRect[2] <= 0 || constants.srcRect[3] <= 0 || constants.dstRect[2] <= 0 || constants.dstRect[3] <= 0 )
	{
		return false;
	}
	// the scale is the viewport's size over the place's on each axis exactly: at an odd size the rounding makes it a
	// little more or less than the factor
	constants.scale[0] = ( float )constants.srcRect[2] / ( float )constants.dstRect[2];
	constants.scale[1] = ( float )constants.srcRect[3] / ( float )constants.dstRect[3];
	// TAA's PQ range, as TemporalAntiAliasingPass sets it ( jss_pq_check.py compares the two )
	constants.pqC = idMath::ClampFloat( 1e-4f, 1e8f, r_taaMaxRadiance.GetFloat() );
	constants.invPqC = 1.0f / constants.pqC;
	constants.flags = flags;

	// the 2 x 2 form where the viewport is exactly twice the place on both axes ( every view at factor 2 ): chosen by the
	// sizes, not by the cvar
	const int form = ( constants.srcRect[2] == 2 * constants.dstRect[2] && constants.srcRect[3] == 2 * constants.dstRect[3] ) ? 1 : 0;

	commandList->beginMarker( "SupersampleShrink" );

	// the images' first use: every level cleared, so what the pass never writes is zero and in a known state
	if( m_Fresh )
	{
		commandList->clearTextureFloat( m_Color, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		commandList->clearTextureFloat( m_Mask, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		commandList->clearTextureFloat( m_Depth, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		m_Fresh = false;
	}

	nvrhi::ComputeState state;
	state.pipeline = m_Pipelines[form][outputs];
	state.bindings = { m_Sets[outputs][setIndex] };
	commandList->setComputeState( state );
	commandList->setPushConstants( &constants, sizeof( constants ) );
	commandList->dispatch( ( constants.dstRect[2] + 15 ) / 16, ( constants.dstRect[3] + 15 ) / 16, 1 );

	commandList->endMarker();
	return true;
}
