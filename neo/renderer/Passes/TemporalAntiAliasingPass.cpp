/*
* Copyright (c) 2014-2021, NVIDIA CORPORATION. All rights reserved.
* Copyright (C) 2022-2025 Robert Beckebans (id Tech 4x integration)
*
* Permission is hereby granted, free of charge, to any person obtaining a
* copy of this software and associated documentation files (the "Software"),
* to deal in the Software without restriction, including without limitation
* the rights to use, copy, modify, merge, publish, distribute, sublicense,
* and/or sell copies of the Software, and to permit persons to whom the
* Software is furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice shall be included in
* all copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
* THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
* LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
* FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
* DEALINGS IN THE SOFTWARE.
*/

#include "precompiled.h"
#pragma hdrstop

#include "TemporalAntiAliasingPass.h"
#include "TemporalAntiAliasingPass_cb.h"
#include "CommonPasses.h"

#include "renderer/RenderCommon.h"
#include <sys/DeviceManager.h>
extern DeviceManager* deviceManager;

#include <nvrhi/utils.h>

#include <assert.h>
#include <cmath>
#include <random>

TemporalAntiAliasingPass::TemporalAntiAliasingPass()
	: m_CommonPasses( NULL )
	, m_FrameIndex( 0 )
	, m_StencilMask( 0 )
	, m_HistoryTextureSize( 1.0f, 1.0f )		// TRACK J ( WP-J32 ): set by Init
	, pcEnabled( false )
{
}

void TemporalAntiAliasingPass::Init(
	nvrhi::IDevice* device,
	CommonRenderPasses* _commonPasses,
	const viewDef_t* viewDef,
	const CreateParameters& params )
{
	m_CommonPasses = _commonPasses;
	m_Device = device;
	m_UnresolvedColor = params.unresolvedColor;
	m_MotionVectors = params.motionVectors;
	m_ResolvedColor = params.resolvedColor;
	m_Feedback1 = params.feedback1;
	m_Feedback2 = params.feedback2;
	m_ResolveSsrBindingLayout = nullptr;
	m_ResolveSsrPso = nullptr;
	m_ResolveSharpenSsrPso = nullptr;
	ClearSsrCache();
	m_PingPong = 0;

	const nvrhi::TextureDesc& unresolvedColorDesc = params.unresolvedColor->getDesc();
	const nvrhi::TextureDesc& resolvedColorDesc = params.resolvedColor->getDesc();
	const nvrhi::TextureDesc& feedback1Desc = params.feedback1->getDesc();
	const nvrhi::TextureDesc& feedback2Desc = params.feedback2->getDesc();

	assert( feedback1Desc.width == feedback2Desc.width );
	assert( feedback1Desc.height == feedback2Desc.height );
	assert( feedback1Desc.format == feedback2Desc.format );
	assert( feedback1Desc.isUAV );
	assert( feedback2Desc.isUAV );
	assert( resolvedColorDesc.isUAV );

	// ---- TRACK J ( WP-J32 ): the history's read scale comes from the history's own size ----
	m_HistoryTextureSize = idVec2( float( feedback1Desc.width ), float( feedback1Desc.height ) );
	// ---- END TRACK J ----

	bool useStencil = false;
	nvrhi::Format stencilFormat = nvrhi::Format::UNKNOWN;
	if( params.motionVectorStencilMask )
	{
		useStencil = true;

		nvrhi::Format depthFormat = params.sourceDepth->getDesc().format;

		if( depthFormat == nvrhi::Format::D24S8 )
		{
			stencilFormat = nvrhi::Format::X24G8_UINT;
		}
		else if( depthFormat == nvrhi::Format::D32S8 )
		{
			stencilFormat = nvrhi::Format::X32G8_UINT;
		}
		else
		{
			common->Error( "the format of sourceDepth texture doesn't have a stencil plane" );
		}
	}

	// determine if push constants can be used (with various cases below)
	size_t pcSize = sizeof( TemporalAntiAliasingConstants );

	// ---- TRACK J ( WP-J17 ): one sample a pixel always: under MSAA TAA runs on the resolved picture; the dead MSAA variants
	// of before and their switch are gone ----
	{
		auto taaResolveShaderInfo = renderProgManager.GetProgramInfo( BUILTIN_TAA_RESOLVE );
		m_TemporalAntiAliasingCS = taaResolveShaderInfo.cs;
		pcEnabled = taaResolveShaderInfo.usesPushConstants;
	}
	// ---- END TRACK J ----

	nvrhi::SamplerDesc samplerDesc;
	samplerDesc.addressU = samplerDesc.addressV = samplerDesc.addressW = nvrhi::SamplerAddressMode::Border;
	samplerDesc.borderColor = nvrhi::Color( 0.0f );
	m_BilinearSampler = device->createSampler( samplerDesc );

	if( !pcEnabled )
	{
		nvrhi::BufferDesc constantBufferDesc;
		constantBufferDesc.byteSize = pcSize;
		constantBufferDesc.debugName = "TemporalAntiAliasingConstants";
		constantBufferDesc.isConstantBuffer = true;
		constantBufferDesc.isVolatile = true;
		constantBufferDesc.maxVersions = params.numConstantBufferVersions;
		m_TemporalAntiAliasingCB = device->createBuffer( constantBufferDesc );
	}

	{
		nvrhi::BindingSetDesc bindingSetDesc;
		if( pcEnabled )
		{
			bindingSetDesc.bindings =
			{
				nvrhi::BindingSetItem::PushConstants( 0, pcSize ),
				nvrhi::BindingSetItem::Sampler( 0, m_BilinearSampler ),
				nvrhi::BindingSetItem::Texture_SRV( 0, params.unresolvedColor ),
				nvrhi::BindingSetItem::Texture_SRV( 1, params.motionVectors ),
				nvrhi::BindingSetItem::Texture_SRV( 2, params.feedback1 ),
				nvrhi::BindingSetItem::Texture_UAV( 0, params.resolvedColor ),
				nvrhi::BindingSetItem::Texture_UAV( 1, params.feedback2 )
			};
		}
		else
		{
			bindingSetDesc.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 0, m_TemporalAntiAliasingCB ),
				nvrhi::BindingSetItem::Sampler( 0, m_BilinearSampler ),
				nvrhi::BindingSetItem::Texture_SRV( 0, params.unresolvedColor ),
				nvrhi::BindingSetItem::Texture_SRV( 1, params.motionVectors ),
				nvrhi::BindingSetItem::Texture_SRV( 2, params.feedback1 ),
				nvrhi::BindingSetItem::Texture_UAV( 0, params.resolvedColor ),
				nvrhi::BindingSetItem::Texture_UAV( 1, params.feedback2 )
			};
		}

		nvrhi::utils::CreateBindingSetAndLayout( device, nvrhi::ShaderType::Compute, 0, bindingSetDesc, m_ResolveBindingLayout, m_ResolveBindingSet );

		// Swap resolvedColor and resolvedColorPrevious (t2 and u0)
		bindingSetDesc.bindings[4].resourceHandle = params.feedback2;
		bindingSetDesc.bindings[6].resourceHandle = params.feedback1;
		m_ResolveBindingSetPrevious = device->createBindingSet( bindingSetDesc, m_ResolveBindingLayout );

		nvrhi::ComputePipelineDesc pipelineDesc;
		pipelineDesc.CS = m_TemporalAntiAliasingCS;
		pipelineDesc.bindingLayouts = { m_ResolveBindingLayout };

		m_ResolvePso = R_CreateComputePipelineTimed( device, pipelineDesc );

		// ---- TAA REPAIR: the same pipeline with the sharpening's permutation ( one sample a pixel; the unused MSAA
		// forms have none ). Its layout and its constants are the resolve's ----
		m_TemporalAntiAliasingSharpenCS = renderProgManager.GetProgramInfo( BUILTIN_TAA_RESOLVE_SHARPEN ).cs;
		if( m_TemporalAntiAliasingSharpenCS )
		{
			pipelineDesc.CS = m_TemporalAntiAliasingSharpenCS;
			m_ResolveSharpenPso = R_CreateComputePipelineTimed( device, pipelineDesc );
		}
		// ---- END TAA REPAIR ----

		// ---- Wave 5B (M6): fused TAA + _ssrColor mips 0..3 pipelines ----
		auto taaSsrInfo = renderProgManager.GetProgramInfo( BUILTIN_TAA_RESOLVE_SSR );
		auto taaSharpenSsrInfo = renderProgManager.GetProgramInfo( BUILTIN_TAA_RESOLVE_SHARPEN_SSR );
		if( taaSsrInfo.cs && taaSsrInfo.usesPushConstants == pcEnabled )
		{
			nvrhi::BindingLayoutDesc ssrLayoutDesc;
			ssrLayoutDesc.visibility = nvrhi::ShaderType::Compute;
			ssrLayoutDesc.bindings =
			{
				pcEnabled ? nvrhi::BindingLayoutItem::PushConstants( 0, pcSize ) : nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
				nvrhi::BindingLayoutItem::Sampler( 0 ),
				nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
				nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
				nvrhi::BindingLayoutItem::Texture_SRV( 2 ),
				nvrhi::BindingLayoutItem::Texture_UAV( 0 ),
				nvrhi::BindingLayoutItem::Texture_UAV( 1 ),
				nvrhi::BindingLayoutItem::Texture_UAV( 2 ),
				nvrhi::BindingLayoutItem::Texture_UAV( 3 ),
				nvrhi::BindingLayoutItem::Texture_UAV( 4 ),
				nvrhi::BindingLayoutItem::Texture_UAV( 5 )
			};
			m_ResolveSsrBindingLayout = device->createBindingLayout( ssrLayoutDesc );
			if( m_ResolveSsrBindingLayout )
			{
				nvrhi::ComputePipelineDesc ssrPipelineDesc;
				ssrPipelineDesc.bindingLayouts = { m_ResolveSsrBindingLayout };
				ssrPipelineDesc.CS = taaSsrInfo.cs;
				m_ResolveSsrPso = R_CreateComputePipelineTimed( device, ssrPipelineDesc );
				if( taaSharpenSsrInfo.cs && taaSharpenSsrInfo.usesPushConstants == pcEnabled )
				{
					ssrPipelineDesc.CS = taaSharpenSsrInfo.cs;
					m_ResolveSharpenSsrPso = R_CreateComputePipelineTimed( device, ssrPipelineDesc );
				}
			}
		}
	}
}

void TemporalAntiAliasingPass::ClearSsrCache()
{
	m_ResolveSsrBindingSet[0] = nullptr;
	m_ResolveSsrBindingSet[1] = nullptr;
	m_ResolveSsrColor = nullptr;
}

void TemporalAntiAliasingPass::ResetForLevelLoad()
{
	ClearSsrCache();
	m_FrameIndex = 0;
}

bool TemporalAntiAliasingPass::TemporalResolve(
	nvrhi::ICommandList* commandList,
	const TemporalAntiAliasingParameters& params,
	bool feedbackIsValid,
	const viewDef_t* viewDef,
	nvrhi::ITexture* ssrColor )
{
	nvrhi::Viewport viewportInput{ ( float )viewDef->viewport.x1,
								   ( float )viewDef->viewport.x2,
								   ( float )viewDef->viewport.y1,
								   ( float )viewDef->viewport.y2,
								   viewDef->viewport.zmin,
								   viewDef->viewport.zmax };

	const nvrhi::Viewport viewportOutput = viewportInput;

	TemporalAntiAliasingConstants taaConstants = {};
	const float marginSize = 1.f;
	taaConstants.inputViewOrigin = idVec2( viewportInput.minX, viewportInput.minY );
	taaConstants.inputViewSize = idVec2( viewportInput.width() + 1, viewportInput.height() + 1 );
	taaConstants.outputViewOrigin = idVec2( viewportOutput.minX, viewportOutput.minY );
	taaConstants.outputViewSize = idVec2( viewportOutput.width() + 1, viewportOutput.height() + 1 );
	taaConstants.inputPixelOffset = GetCurrentPixelOffset( viewDef->taaFrameCount );
	// ---- TRACK J ( WP-J32 ): from the history images' own size, which is the window's at factor 1 ( the number of before )
	// and the render size under supersampling with TAA ----
	taaConstants.outputTextureSizeInv = idVec2( 1.0f, 1.0f ) / m_HistoryTextureSize;
	// ---- END TRACK J ----
	taaConstants.inputOverOutputViewSize = taaConstants.inputViewSize / taaConstants.outputViewSize;
	taaConstants.outputOverInputViewSize = taaConstants.outputViewSize / taaConstants.inputViewSize;
	taaConstants.clampingFactor = params.enableHistoryClamping ? params.clampingFactor : -1.0f;
	taaConstants.newFrameWeight = feedbackIsValid ? params.newFrameWeight : 1.0f;
	taaConstants.pqC = idMath::ClampFloat( 1e-4f, 1e8f, params.maxRadiance );
	taaConstants.invPqC = 1.f / taaConstants.pqC;
	// ---- TAA REPAIR: what the weight gains at full motion, never negative; the two flags ----
	taaConstants.motionWeightAdd = Max( 0.0f, params.motionFrameWeight - params.newFrameWeight );
	taaConstants.repairFlags = ( params.clampTakesCenter ? 1u : 0u ) | ( params.fiveHistoryTaps ? 2u : 0u );
	taaConstants.sharpen = Max( 0.0f, params.sharpen );
	// ---- END TAA REPAIR ----

	if( !pcEnabled )
	{
		commandList->writeBuffer( m_TemporalAntiAliasingCB, &taaConstants, sizeof( taaConstants ) );
	}

	nvrhi::ComputeState state;
	// TAA REPAIR: the sharpening's permutation only while it is asked for; at 0 the program of before runs
	state.pipeline = ( taaConstants.sharpen > 0.0f && m_ResolveSharpenPso ) ? m_ResolveSharpenPso : m_ResolvePso;
	state.bindings = { m_ResolveBindingSet };

	bool fusedSsr = false;
	if( ssrColor != nullptr && m_ResolveSsrPso && m_ResolveSsrBindingLayout )
	{
		if( m_ResolveSsrColor != ssrColor )
		{
			m_ResolveSsrBindingSet[0] = nullptr;
			m_ResolveSsrBindingSet[1] = nullptr;
			m_ResolveSsrColor = ssrColor;
		}
		if( !m_ResolveSsrBindingSet[m_PingPong] )
		{
			const size_t pcSize = sizeof( TemporalAntiAliasingConstants );
			nvrhi::ITexture* feedbackIn = m_PingPong ? m_Feedback2.Get() : m_Feedback1.Get();
			nvrhi::ITexture* feedbackOut = m_PingPong ? m_Feedback1.Get() : m_Feedback2.Get();
			nvrhi::BindingSetDesc ssrSetDesc;
			if( pcEnabled )
			{
				ssrSetDesc.bindings.push_back( nvrhi::BindingSetItem::PushConstants( 0, pcSize ) );
			}
			else
			{
				ssrSetDesc.bindings.push_back( nvrhi::BindingSetItem::ConstantBuffer( 0, m_TemporalAntiAliasingCB ) );
			}
			ssrSetDesc.bindings.push_back( nvrhi::BindingSetItem::Sampler( 0, m_BilinearSampler ) );
			ssrSetDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 0, m_UnresolvedColor ) );
			ssrSetDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 1, m_MotionVectors ) );
			ssrSetDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 2, feedbackIn ) );
			ssrSetDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_UAV( 0, m_ResolvedColor ) );
			ssrSetDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_UAV( 1, feedbackOut ) );
			for( int mip = 0; mip < 4; mip++ )
			{
				ssrSetDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_UAV( 2 + mip, ssrColor, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( mip, 1, 0, 1 ) ) );
			}
			m_ResolveSsrBindingSet[m_PingPong] = m_Device->createBindingSet( ssrSetDesc, m_ResolveSsrBindingLayout );
		}
		if( m_ResolveSsrBindingSet[m_PingPong] )
		{
			nvrhi::IComputePipeline* pso = ( taaConstants.sharpen > 0.0f && m_ResolveSharpenSsrPso ) ? m_ResolveSharpenSsrPso.Get() : m_ResolveSsrPso.Get();
			if( pso != nullptr )
			{
				state.pipeline = pso;
				state.bindings = { m_ResolveSsrBindingSet[m_PingPong] };
				fusedSsr = true;
			}
		}
	}

	commandList->setComputeState( state );

	if( pcEnabled )
	{
		commandList->setPushConstants( &taaConstants, sizeof( taaConstants ) );
	}

	idVec2i viewportSize = idVec2i( taaConstants.outputViewSize.x, taaConstants.outputViewSize.y );
	idVec2i gridSize = ( viewportSize + 15 ) / 16;

	commandList->dispatch( gridSize.x, gridSize.y, 1 );

	// WP-RR4 (F-15b): advance history ping-pong only when a resolve actually executes
	m_FrameIndex++;
	std::swap( m_ResolveBindingSet, m_ResolveBindingSetPrevious );
	m_PingPong ^= 1;

	return fusedSsr;
}

void TemporalAntiAliasingPass::AdvanceFrame()
{
	// WP-RR4 (R-17d, F-15b): ping-pong history swap now occurs inside TemporalResolve,
	// and R2 jitter is computed statelessly from frameIndex in GetCurrentPixelOffset.
}

static float VanDerCorput( size_t base, size_t index )
{
	float ret = 0.0f;
	float denominator = float( base );
	while( index > 0 )
	{
		size_t multiplier = index % base;
		ret += float( multiplier ) / denominator;
		index = index / base;
		denominator *= base;
	}
	return ret;
}

idVec2 TemporalAntiAliasingPass::GetCurrentPixelOffset( int frameIndex )
{
	switch( r_taaJitter.GetInteger() )
	{
		default:
		case( int )TemporalAntiAliasingJitter::MSAA:
		{
			const idVec2 offsets[] =
			{
				idVec2( 0.0625f, -0.1875f ), idVec2( -0.0625f, 0.1875f ), idVec2( 0.3125f, 0.0625f ), idVec2( -0.1875f, -0.3125f ),
				idVec2( -0.3125f, 0.3125f ), idVec2( -0.4375f, 0.0625f ), idVec2( 0.1875f, 0.4375f ), idVec2( 0.4375f, -0.4375f )
			};

			return offsets[frameIndex % 8];
		}
		case( int )TemporalAntiAliasingJitter::Halton:
		{
			uint32_t index = ( frameIndex % 16 ) + 1;
			return idVec2{ VanDerCorput( 2, index ), VanDerCorput( 3, index ) } - idVec2( 0.5f, 0.5f );
		}
		case( int )TemporalAntiAliasingJitter::R2:
		{
			// WP-RR4 (R-17d): stateless R2 quasirandom sequence directly from frameIndex
			// http://extremelearning.com.au/unreasonable-effectiveness-of-quasirandom-sequences/
			constexpr double g = 1.32471795724474602596;
			constexpr double a1 = 1.0 / g;
			constexpr double a2 = 1.0 / ( g * g );
			const double n = double( static_cast<uint32_t>( frameIndex ) );
			const double x = n * a1;
			const double y = n * a2;
			return idVec2( float( ( x - std::floor( x ) ) - 0.5 ), float( ( y - std::floor( y ) ) - 0.5 ) );
		}
		case( int )TemporalAntiAliasingJitter::WhiteNoise:
		{
			std::mt19937 rng( frameIndex );
			std::uniform_real_distribution<float> dist( -0.5f, 0.5f );
			return idVec2{ dist( rng ), dist( rng ) };
		}
		case( int )TemporalAntiAliasingJitter::None:
		{
			return idVec2( 0, 0 );
		}
	}
}