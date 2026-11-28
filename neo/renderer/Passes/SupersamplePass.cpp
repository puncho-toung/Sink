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

The two permutations of supersample_shrink ( found by name and suffix, as the bloom finds its programs ), their layout
and pipelines, and the three window-size images. Each image starts and ends a command list as a shader resource: the
pass writes it as an unordered access view, the tonemap and the bloom read it
========================
*/
SupersampleShrinkPass::SupersampleShrinkPass( nvrhi::IDevice* device, int windowWidth, int windowHeight )
	: m_Device( device )
	, m_Valid( false )
	, m_NextSet( 0 )
{
	memset( m_SetInputs, 0, sizeof( m_SetInputs ) );

	const idList<shaderMacro_t> generalMacros = { { "SHRINK_2X2", "0" } };
	const idList<shaderMacro_t> twoByTwoMacros = { { "SHRINK_2X2", "1" } };
	m_GeneralCS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/supersample_shrink", SHADER_STAGE_COMPUTE, "", generalMacros, true, LAYOUT_DRAW_VERT ) );
	m_TwoByTwoCS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/supersample_shrink", SHADER_STAGE_COMPUTE, "_2x2", twoByTwoMacros, true, LAYOUT_DRAW_VERT ) );
	if( !m_GeneralCS || !m_TwoByTwoCS )
	{
		common->Warning( "SupersampleShrinkPass: the shrink's shaders are missing; supersampled views are drawn without it" );
		return;
	}

	nvrhi::BindingLayoutDesc layoutDesc;
	layoutDesc.visibility = nvrhi::ShaderType::Compute;
	layoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( supersampleShrinkConstants_t ) ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 2 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 0 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 1 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 2 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 3 )
	};
	m_Layout = m_Device->createBindingLayout( layoutDesc );
	if( !m_Layout )
	{
		return;
	}

	nvrhi::ComputePipelineDesc pipelineDesc;
	pipelineDesc.bindingLayouts = { m_Layout };
	pipelineDesc.CS = m_GeneralCS;
	m_GeneralPipeline = m_Device->createComputePipeline( pipelineDesc );
	pipelineDesc.CS = m_TwoByTwoCS;
	m_TwoByTwoPipeline = m_Device->createComputePipeline( pipelineDesc );

	nvrhi::TextureDesc desc;
	desc.dimension = nvrhi::TextureDimension::Texture2D;
	desc.width = Max( windowWidth, 1 );
	desc.height = Max( windowHeight, 1 );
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

	// the bloom binds the depth as it binds the Hi-Z: whole for level 0, level 2 alone for the fog's glow
	desc.format = nvrhi::Format::R32_FLOAT;
	desc.mipLevels = 3;
	desc.debugName = "_supersampleDepth";
	m_Depth = m_Device->createTexture( desc );

	m_Valid = m_GeneralPipeline && m_TwoByTwoPipeline && m_Color && m_Mask && m_Depth;
	if( !m_Valid )
	{
		common->Warning( "SupersampleShrinkPass: the device could not make the shrink's pipelines or images; supersampled views are drawn without it" );
	}
}

/*
========================
SupersampleShrinkPass::Shrink
========================
*/
void SupersampleShrinkPass::Shrink( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, nvrhi::ITexture* frame, nvrhi::ITexture* mask, nvrhi::ITexture* hiZ, uint32_t flags )
{
	if( !m_Valid || frame == NULL || mask == NULL || hiZ == NULL )
	{
		return;
	}

	// the set for these inputs, made again when one of them is another image
	int setIndex = -1;
	for( int i = 0; i < MAX_SETS; i++ )
	{
		if( m_Sets[i] && m_SetInputs[i][0] == frame && m_SetInputs[i][1] == mask && m_SetInputs[i][2] == hiZ )
		{
			setIndex = i;
			break;
		}
	}
	if( setIndex < 0 )
	{
		setIndex = m_NextSet;
		m_NextSet = ( m_NextSet + 1 ) % MAX_SETS;

		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::PushConstants( 0, sizeof( supersampleShrinkConstants_t ) ),
			nvrhi::BindingSetItem::Texture_SRV( 0, frame ),
			nvrhi::BindingSetItem::Texture_SRV( 1, mask ),
			nvrhi::BindingSetItem::Texture_SRV( 2, hiZ ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_Color ),
			nvrhi::BindingSetItem::Texture_UAV( 1, m_Mask ),
			nvrhi::BindingSetItem::Texture_UAV( 2, m_Depth, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_UAV( 3, m_Depth, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 2, 1, 0, 1 ) )
		};
		m_Sets[setIndex] = m_Device->createBindingSet( setDesc, m_Layout );
		m_SetInputs[setIndex][0] = m_Sets[setIndex] ? frame : NULL;
		m_SetInputs[setIndex][1] = m_Sets[setIndex] ? mask : NULL;
		m_SetInputs[setIndex][2] = m_Sets[setIndex] ? hiZ : NULL;
		if( !m_Sets[setIndex] )
		{
			return;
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
		return;
	}
	// the scale is the viewport's size over the place's on each axis exactly: at an odd size the rounding makes it a
	// little more or less than the factor
	constants.scale[0] = ( float )constants.srcRect[2] / ( float )constants.dstRect[2];
	constants.scale[1] = ( float )constants.srcRect[3] / ( float )constants.dstRect[3];
	// TAA's PQ range, as TemporalAntiAliasingPass sets it
	constants.pqC = idMath::ClampFloat( 1e-4f, 1e8f, r_taaMaxRadiance.GetFloat() );
	constants.invPqC = 1.0f / constants.pqC;
	constants.flags = flags;

	// the 2 x 2 form where the viewport is exactly twice the place on both axes ( every view at factor 2 ): chosen by the
	// sizes, not by the cvar
	const bool twoByTwo = ( constants.srcRect[2] == 2 * constants.dstRect[2] && constants.srcRect[3] == 2 * constants.dstRect[3] );

	commandList->beginMarker( "SupersampleShrink" );

	nvrhi::ComputeState state;
	state.pipeline = twoByTwo ? m_TwoByTwoPipeline : m_GeneralPipeline;
	state.bindings = { m_Sets[setIndex] };
	commandList->setComputeState( state );
	commandList->setPushConstants( &constants, sizeof( constants ) );
	commandList->dispatch( ( constants.dstRect[2] + 15 ) / 16, ( constants.dstRect[3] + 15 ) / 16, 1 );

	commandList->endMarker();
}
