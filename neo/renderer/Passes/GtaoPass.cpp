/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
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

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "renderer/RenderCommon.h"
#include "GtaoPass.h"

// GTAO ( GtaoPass.h )

compile_time_assert( sizeof( gtaoConstants_t ) == 336 );

static const float GTAO_UNITS_PER_METRE = 1.0f / 0.0254f;

// XeGTAO's auto-tuned constants ( XeGTAO.h ): the radius is searched 1.457 x wider than asked, to counter what a screen
// cannot see, and the depth levels are filtered with its default falloff
static const float GTAO_RADIUS_MULTIPLIER	= 1.457f;
static const float GTAO_MIP_FALLOFF_RANGE	= 0.615f;
static const float GTAO_SAMPLE_DISTRIBUTION	= 2.0f;
static const float GTAO_MIP_SAMPLING_OFFSET	= 3.30f;
static const float GTAO_DENOISE_BLUR_BETA	= 1.2f;
static const float GTAO_NO_FALLOFF_RANGE	= 0.05f;	// "falloff off": the last twentieth of the radius still ramps, so the cut does not alias
static const float GTAO_LINEAR_THICKNESS_AT	= 5.0f;		// metres: where the linear thickness equals the uniform one

idCVar r_gtaoQuality( "r_gtaoQuality", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER | CVAR_NEW, "ambient occlusion's quality, all filtered in space and over the frames: 0 = low ( a quarter of the pixels, 2 slices x 2 steps, upscaled ), 1 = medium ( every second pixel, the other half the next frame, 2 x 2 ), 2 = high ( every pixel, 3 x 3 ), 3 = ultra ( every pixel, 4 x 4, visibility bitmasks, the surface-aligned filter twice )", 0, 3 );
static idCVar r_gtaoResolution( "r_gtaoResolution", "-1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "GTAO is searched at: 0 = every pixel, 1 = every second pixel in a checkerboard, filled in the same frame, 2 = a quarter of the pixels, upscaled; -1 = the quality level's", -1, 2 );
static idCVar r_gtaoSlices( "r_gtaoSlices", "-1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "GTAO's slices through each pixel ( directions on screen ), 1 to 9; -1 = the quality level's", -1, 9 );
static idCVar r_gtaoSteps( "r_gtaoSteps", "-1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "GTAO's depth samples along each side of a slice, 1 to 16; -1 = the quality level's", -1, 16 );
static idCVar r_gtaoBitmask( "r_gtaoBitmask", "-1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "GTAO by: 0 = the horizon of each side ( everything behind a depth sample is solid ), 1 = visibility bitmasks ( each sample has r_gtaoThickness; light passes behind thin things ); -1 = the quality level's", -1, 1 );
static idCVar r_gtaoDenoise( "r_gtaoDenoise", "-1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "GTAO's filter: 0 = none, 1 = in space, 2 = over the frames, 3 = both; -1 = the quality level's", -1, 3 );
static idCVar r_gtaoSpatialPasses( "r_gtaoSpatialPasses", "-1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "passes of GTAO's filter in space, 1 = sharp, 2 = medium, 3 = soft; -1 = the quality level's", -1, 3 );
static idCVar r_gtaoSpatialKernel( "r_gtaoSpatialKernel", "-1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "GTAO's filter in space: 0 = 3 x 3, stopped at depth edges, 1 = surface-aligned ( a ring squeezed to the surface's lean, weighted by distance from its plane ); -1 = the quality level's", -1, 1 );
static idCVar r_gtaoUpscale( "r_gtaoUpscale", "-1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "quarter-resolution GTAO is brought back by: 0 = the four nearest values, 1 = twelve taps under an edge-following Lanczos window; both weighted by depth; -1 = the quality level's", -1, 1 );

static idCVar r_gtaoRadius( "r_gtaoRadius", "0.5", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "GTAO: how far round a point occluders are looked for, in meters", 0.02f, 10.0f );
static idCVar r_gtaoIntensity( "r_gtaoIntensity", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "GTAO's strength: 0 = none, 1 = as computed", 0.0f, 2.0f );
static idCVar r_gtaoPower( "r_gtaoPower", "2.2", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "GTAO's final power: higher darkens the occluded places more", 0.5f, 5.0f );
static idCVar r_gtaoFalloff( "r_gtaoFalloff", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "GTAO: an occluder counts less as it nears the radius ( r_gtaoFalloffRange ); 0 = everything inside the radius counts in full ( more contrast in crevices; meant for visibility bitmasks )" );
static idCVar r_gtaoFalloffRange( "r_gtaoFalloffRange", "0.615", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "GTAO: the outer part of the radius over which an occluder fades out", 0.05f, 1.0f );
static idCVar r_gtaoThickness( "r_gtaoThickness", "0.25", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "visibility bitmasks: how thick a depth sample is taken to be, in meters", 0.01f, 5.0f );
static idCVar r_gtaoThicknessMode( "r_gtaoThicknessMode", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "visibility bitmasks' thickness: 0 = uniform, 1 = linear ( r_gtaoThickness at 5 meters from the eye, growing in proportion to the distance )", 0, 1 );
static idCVar r_gtaoThinCompensation( "r_gtaoThinCompensation", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the horizon search's thin occluder compensation ( XeGTAO ): samples behind the point count sooner as out of reach", 0.0f, 0.7f );
static idCVar r_gtaoMinRadiusPixels( "r_gtaoMinRadiusPixels", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "GTAO's search radius on screen never shrinks under this many pixels, so far surfaces keep their occlusion; 0 = it shrinks with distance", 0.0f, 128.0f );
static idCVar r_gtaoMaxRadiusPixels( "r_gtaoMaxRadiusPixels", "256", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "GTAO's search radius cap on screen at 1080p, scaled with viewport height (capped at 1024 pixels)", 16.0f, 1024.0f );
static idCVar r_gtaoFadeStart( "r_gtaoFadeStart", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "GTAO fades out from this distance, in meters", 0.0f, 10000.0f );
static idCVar r_gtaoFadeEnd( "r_gtaoFadeEnd", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "GTAO is gone ( and not computed ) past this distance, in meters; 0 = no fade", 0.0f, 10000.0f );
static idCVar r_gtaoDither( "r_gtaoDither", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "GTAO's term is dithered by under one step of its 8 bits, so its gradients do not band" );
static idCVar r_gtaoTemporalFrames( "r_gtaoTemporalFrames", "64", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "GTAO's filter over the frames: the most frames a still pixel averages ( fewer in motion ); more is steadier and follows a slow change of occlusion later", 2, 192 );
static idCVar r_gtaoTemporalClamp( "r_gtaoTemporalClamp", "0.1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "GTAO's filter over the frames: how far the history may stand outside this frame's range round the pixel; lower follows moving occlusion faster and averages noise less", 0.0f, 1.0f );
idCVar r_gtaoBentNormal( "r_gtaoBentNormal", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "WP-R6: compute Cartesian world-space bent normals in GTAO (RGBA8 _ao0 + R10G10B10A2 history); 0 restores scalar R8 GTAO" );

// The quality levels: resolution, slices, steps, bitmask, spatial, temporal, spatial passes, kernel, Lanczos upscale.
// Measured 2026-12-03 ( README of plans/renderer-upgrade/gtao-2026-12-03 ): low and medium cost less than the SSAO pass
// they replaced, high about one and a half times it. Low takes the four-tap upscale: after the temporal filter the
// twelve-tap one showed next to no gain for a third more of the level's cost
static const gtaoSettings_t gtaoQualityLevels[4] =
{
	{ GTAO_RES_QUARTER, 2, 2, false, true, true, 1, 0, false },
	{ GTAO_RES_CHECKER, 2, 2, false, true, true, 1, 0, true },
	{ GTAO_RES_FULL, 3, 3, false, true, true, 1, 0, true },
	{ GTAO_RES_FULL, 4, 4, true, true, true, 2, 1, true }
};

/*
========================
GtaoPass::Settings
========================
*/
void GtaoPass::ResetForLevelLoad()
{
	// WP-SFX5 (P0-8): clear external BindingSet cache & temporal history while keeping all compiled compute PSOs
	m_Sets.Clear();
	m_HistoryFrame = -1;
	m_HistoryUsed = -1;
	memset( m_HistoryRect, 0, sizeof( m_HistoryRect ) );
}

void GtaoPass::Settings( gtaoSettings_t& settings )
{
	settings = gtaoQualityLevels[ idMath::ClampInt( 0, 3, r_gtaoQuality.GetInteger() ) ];
	if( r_gtaoResolution.GetInteger() >= 0 )
	{
		settings.resolution = idMath::ClampInt( 0, 2, r_gtaoResolution.GetInteger() );
	}
	if( r_gtaoSlices.GetInteger() > 0 )
	{
		settings.slices = idMath::ClampInt( 1, 9, r_gtaoSlices.GetInteger() );
	}
	if( r_gtaoSteps.GetInteger() > 0 )
	{
		settings.steps = idMath::ClampInt( 1, 16, r_gtaoSteps.GetInteger() );
	}
	if( r_gtaoBitmask.GetInteger() >= 0 )
	{
		settings.bitmask = r_gtaoBitmask.GetInteger() != 0;
	}
	if( r_gtaoDenoise.GetInteger() >= 0 )
	{
		settings.spatial = ( r_gtaoDenoise.GetInteger() & 1 ) != 0;
		settings.temporal = ( r_gtaoDenoise.GetInteger() & 2 ) != 0;
	}
	if( r_gtaoSpatialPasses.GetInteger() > 0 )
	{
		settings.spatialPasses = idMath::ClampInt( 1, 3, r_gtaoSpatialPasses.GetInteger() );
	}
	if( r_gtaoSpatialKernel.GetInteger() >= 0 )
	{
		settings.spatialKernel = idMath::ClampInt( 0, 1, r_gtaoSpatialKernel.GetInteger() );
	}
	if( r_gtaoUpscale.GetInteger() >= 0 )
	{
		settings.lanczos = r_gtaoUpscale.GetInteger() != 0;
	}
}

/*
========================
GtaoPass::GtaoPass

The programs ( found by name and macros ), a layout and a pipeline each, the constants. The images wait for the first view
========================
*/
GtaoPass::GtaoPass( nvrhi::IDevice* device, CommonRenderPasses* commonPasses )
	: m_Device( device )
	, m_CommonPasses( commonPasses )
	, m_Valid( false )
	, m_Resolution( -1 )
	, m_DepthIndex( 0 )
	, m_HistorySupported( false )
	, m_HistoryFrame( -1 )
	, m_HistoryIndex( 0 )
	, m_HistoryUsed( 0 )
	, m_BentNormalSupported( false )
	, m_BentNormal( false )
	, m_BentHistoryFormat( nvrhi::Format::R10G10B10A2_UNORM )
{
	m_RenderSize[0] = m_RenderSize[1] = 0;
	m_GridSize[0] = m_GridSize[1] = 0;
	memset( m_HistoryRect, 0, sizeof( m_HistoryRect ) );
	m_Sets.Init( device );

	// every image the stages write is an unordered access view of a format Vulkan does not promise ( RADV and D3D12 have them )
	const nvrhi::FormatSupport need = nvrhi::FormatSupport::Texture | nvrhi::FormatSupport::ShaderLoad | nvrhi::FormatSupport::ShaderUavStore;
	if( ( m_Device->queryFormatSupport( nvrhi::Format::R16_FLOAT ) & need ) != need || ( m_Device->queryFormatSupport( nvrhi::Format::R8_UNORM ) & need ) != need )
	{
		common->Warning( "GtaoPass: the device cannot write R16F or R8 from a shader; GTAO is not drawn" );
		return;
	}
	m_HistorySupported = ( m_Device->queryFormatSupport( nvrhi::Format::R16_UNORM ) & need ) == need;
	if( !m_HistorySupported )
	{
		common->Warning( "GtaoPass: the device cannot write R16 from a shader; GTAO is not filtered over the frames" );
	}
	// WP-R6: the bent-normal path writes RGBA8 ( the term ) and R10G10B10A2 ( its history ) from shaders
	const bool rgba8Ok = ( m_Device->queryFormatSupport( nvrhi::Format::RGBA8_UNORM ) & need ) == need;
	const bool rgb10a2Ok = ( m_Device->queryFormatSupport( nvrhi::Format::R10G10B10A2_UNORM ) & need ) == need;
	if( !rgba8Ok )
	{
		common->Warning( "GtaoPass: the device cannot write RGBA8_UNORM from a shader; bent-normal GTAO disabled" );
	}
	else if( !rgb10a2Ok )
	{
		common->Warning( "GtaoPass: the device cannot write R10G10B10A2_UNORM from a shader; bent-normal GTAO disabled" );
	}

	const idList<shaderMacro_t> noMacros;
	// WP-R6: the scalar programs now carry GTAO_BENT_NORMAL=0 so they match the {0,1} variants shaders.cfg builds
	const idList<shaderMacro_t> bentOff = { { "GTAO_BENT_NORMAL", "0" } };
	m_DepthShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/SSAO/gtao_depth", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_TemporalShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/SSAO/gtao_temporal", SHADER_STAGE_COMPUTE, "", bentOff, true, LAYOUT_DRAW_VERT ) );
	m_UpscaleShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/SSAO/gtao_upscale", SHADER_STAGE_COMPUTE, "", bentOff, true, LAYOUT_DRAW_VERT ) );
	static const char* bitmaskValues[2] = { "0", "1" };
	static const char* stepValues[3] = { "0", "2", "3" };
	static const char* mainSuffixes[2][3] = { { "_horizon", "_horizon2", "_horizon3" }, { "_bitmask", "_bitmask2", "_bitmask3" } };
	for( int bitmask = 0; bitmask < 2; bitmask++ )
	{
		for( int steps = 0; steps < 3; steps++ )
		{
			const idList<shaderMacro_t> macros = { { "GTAO_BITMASK", bitmaskValues[bitmask] }, { "GTAO_STEPS", stepValues[steps] }, { "GTAO_BENT_NORMAL", "0" } };
			m_MainShaders[bitmask][steps] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/SSAO/gtao_main", SHADER_STAGE_COMPUTE, mainSuffixes[bitmask][steps], macros, true, LAYOUT_DRAW_VERT ) );
			if( !m_MainShaders[bitmask][steps] )
			{
				common->Warning( "GtaoPass: GTAO's shaders are missing; GTAO is not drawn" );
				return;
			}
		}
	}
	static const char* denoiseValues[3] = { "0", "1", "2" };
	static const char* denoiseSuffixes[3] = { "_edge", "_fill", "_surface" };
	for( int kernel = 0; kernel < 3; kernel++ )
	{
		const idList<shaderMacro_t> macros = { { "GTAO_DENOISE", denoiseValues[kernel] }, { "GTAO_BENT_NORMAL", "0" } };
		m_DenoiseShaders[kernel] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/SSAO/gtao_denoise", SHADER_STAGE_COMPUTE, denoiseSuffixes[kernel], macros, true, LAYOUT_DRAW_VERT ) );
		if( !m_DenoiseShaders[kernel] )
		{
			common->Warning( "GtaoPass: GTAO's shaders are missing; GTAO is not drawn" );
			return;
		}
	}
	if( !m_DepthShader || !m_TemporalShader || !m_UpscaleShader )
	{
		common->Warning( "GtaoPass: GTAO's shaders are missing; GTAO is not drawn" );
		return;
	}

	nvrhi::BindingLayoutDesc depthDesc;
	depthDesc.visibility = nvrhi::ShaderType::Compute;
	depthDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),		// _currentDepth
		nvrhi::BindingLayoutItem::Texture_SRV( 1 ),		// the mask
		nvrhi::BindingLayoutItem::Texture_UAV( 0 ),		// _gtaoDepth, level 0 ...
		nvrhi::BindingLayoutItem::Texture_UAV( 1 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 2 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 3 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 4 ),		// ... to level 4
		nvrhi::BindingLayoutItem::Texture_UAV( 5 )		// _gtaoShade
	};
	m_DepthLayout = m_Device->createBindingLayout( depthDesc );

	nvrhi::BindingLayoutDesc mainDesc;
	mainDesc.visibility = nvrhi::ShaderType::Compute;
	mainDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),		// _gtaoDepth
		nvrhi::BindingLayoutItem::Texture_SRV( 1 ),		// its shaded level
		nvrhi::BindingLayoutItem::Texture_SRV( 2 ),		// _currentNormals
		nvrhi::BindingLayoutItem::Texture_SRV( 3 ),		// _blueNoise256
		nvrhi::BindingLayoutItem::Texture_SRV( 4 ),		// the mask
		nvrhi::BindingLayoutItem::Sampler( 0 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 0 ),		// the term
		nvrhi::BindingLayoutItem::Texture_UAV( 1 )		// the edges
	};
	m_MainLayout = m_Device->createBindingLayout( mainDesc );

	nvrhi::BindingLayoutDesc denoiseDesc;
	denoiseDesc.visibility = nvrhi::ShaderType::Compute;
	denoiseDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),		// the term
		nvrhi::BindingLayoutItem::Texture_SRV( 1 ),		// the edges
		nvrhi::BindingLayoutItem::Texture_SRV( 2 ),		// _gtaoDepth's shaded level
		nvrhi::BindingLayoutItem::Texture_SRV( 3 ),		// _currentNormals
		nvrhi::BindingLayoutItem::Sampler( 0 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 0 )
	};
	m_DenoiseLayout = m_Device->createBindingLayout( denoiseDesc );

	nvrhi::BindingLayoutDesc temporalDesc;
	temporalDesc.visibility = nvrhi::ShaderType::Compute;
	temporalDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),		// the term
		nvrhi::BindingLayoutItem::Texture_SRV( 1 ),		// _gtaoDepth's shaded level
		nvrhi::BindingLayoutItem::Texture_SRV( 2 ),		// last frame's history
		nvrhi::BindingLayoutItem::Texture_SRV( 3 ),		// last frame's _gtaoDepth, its shaded level
		nvrhi::BindingLayoutItem::Sampler( 0 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 0 ),		// this frame's history
		nvrhi::BindingLayoutItem::Texture_UAV( 1 )		// the finished term
	};
	m_TemporalLayout = m_Device->createBindingLayout( temporalDesc );

	nvrhi::BindingLayoutDesc upscaleDesc;
	upscaleDesc.visibility = nvrhi::ShaderType::Compute;
	upscaleDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),		// the term at quarter resolution
		nvrhi::BindingLayoutItem::Texture_SRV( 1 ),		// _gtaoDepth level 1
		nvrhi::BindingLayoutItem::Texture_SRV( 2 ),		// _gtaoDepth level 0
		nvrhi::BindingLayoutItem::Sampler( 0 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 0 )
	};
	m_UpscaleLayout = m_Device->createBindingLayout( upscaleDesc );

	if( !m_DepthLayout || !m_MainLayout || !m_DenoiseLayout || !m_TemporalLayout || !m_UpscaleLayout )
	{
		return;
	}

	nvrhi::ComputePipelineDesc pipelineDesc;
	pipelineDesc.bindingLayouts = { m_DepthLayout };
	pipelineDesc.CS = m_DepthShader;
	m_DepthPipeline = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
	pipelineDesc.bindingLayouts = { m_TemporalLayout };
	pipelineDesc.CS = m_TemporalShader;
	m_TemporalPipeline = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
	pipelineDesc.bindingLayouts = { m_UpscaleLayout };
	pipelineDesc.CS = m_UpscaleShader;
	m_UpscalePipeline = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
	if( !m_DepthPipeline || !m_TemporalPipeline || !m_UpscalePipeline )
	{
		return;
	}
	for( int bitmask = 0; bitmask < 2; bitmask++ )
	{
		for( int steps = 0; steps < 3; steps++ )
		{
			pipelineDesc.bindingLayouts = { m_MainLayout };
			pipelineDesc.CS = m_MainShaders[bitmask][steps];
			m_MainPipelines[bitmask][steps] = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
			if( !m_MainPipelines[bitmask][steps] )
			{
				return;
			}
		}
	}
	for( int kernel = 0; kernel < 3; kernel++ )
	{
		pipelineDesc.bindingLayouts = { m_DenoiseLayout };
		pipelineDesc.CS = m_DenoiseShaders[kernel];
		m_DenoisePipelines[kernel] = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
		if( !m_DenoisePipelines[kernel] )
		{
			return;
		}
	}

	// a view writes the constants once a stage, at most eight stages
	nvrhi::BufferDesc constantsDesc;
	constantsDesc.byteSize = sizeof( gtaoConstants_t );
	constantsDesc.debugName = "GtaoConstants";
	constantsDesc.isConstantBuffer = true;
	constantsDesc.isVolatile = true;
	constantsDesc.maxVersions = 64;
	m_Constants = m_Device->createBuffer( constantsDesc );
	if( !m_Constants )
	{
		return;
	}

	m_Valid = true;

	// ---- WP-R6: the bent-normal programs, tried on top of the working scalar pass. Their failure only turns the bent mode
	// off ( m_BentNormalSupported stays false ); scalar GTAO still runs ----
	if( rgba8Ok && rgb10a2Ok )
	{
		nvrhi::BindingLayoutDesc temporalBentDesc;
		temporalBentDesc.visibility = nvrhi::ShaderType::Compute;
		temporalBentDesc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),		// the term
			nvrhi::BindingLayoutItem::Texture_SRV( 1 ),		// _gtaoDepth's shaded level
			nvrhi::BindingLayoutItem::Texture_SRV( 2 ),		// last frame's history
			nvrhi::BindingLayoutItem::Texture_SRV( 3 ),		// last frame's _gtaoDepth, its shaded level
			nvrhi::BindingLayoutItem::Texture_SRV( 4 ),		// last frame's bent history
			nvrhi::BindingLayoutItem::Sampler( 0 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 ),		// this frame's history
			nvrhi::BindingLayoutItem::Texture_UAV( 1 ),		// the finished term
			nvrhi::BindingLayoutItem::Texture_UAV( 2 )		// this frame's bent history
		};
		m_TemporalBentLayout = m_Device->createBindingLayout( temporalBentDesc );

		const idList<shaderMacro_t> bentMacros = { { "GTAO_BENT_NORMAL", "1" } };
		m_TemporalBentShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/SSAO/gtao_temporal", SHADER_STAGE_COMPUTE, "_bent", bentMacros, true, LAYOUT_DRAW_VERT ) );
		m_UpscaleBentShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/SSAO/gtao_upscale", SHADER_STAGE_COMPUTE, "_bent", bentMacros, true, LAYOUT_DRAW_VERT ) );
		for( int bitmask = 0; bitmask < 2; bitmask++ )
		{
			for( int steps = 0; steps < 3; steps++ )
			{
				const idList<shaderMacro_t> macros = { { "GTAO_BITMASK", bitmaskValues[bitmask] }, { "GTAO_STEPS", stepValues[steps] }, { "GTAO_BENT_NORMAL", "1" } };
				m_MainBentShaders[bitmask][steps] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/SSAO/gtao_main", SHADER_STAGE_COMPUTE, va( "%s_bent", mainSuffixes[bitmask][steps] ), macros, true, LAYOUT_DRAW_VERT ) );
			}
		}
		for( int kernel = 0; kernel < 3; kernel++ )
		{
			const idList<shaderMacro_t> macros = { { "GTAO_DENOISE", denoiseValues[kernel] }, { "GTAO_BENT_NORMAL", "1" } };
			m_DenoiseBentShaders[kernel] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/SSAO/gtao_denoise", SHADER_STAGE_COMPUTE, va( "%s_bent", denoiseSuffixes[kernel] ), macros, true, LAYOUT_DRAW_VERT ) );
		}

		bool bentOk = m_TemporalBentLayout && m_TemporalBentShader && m_UpscaleBentShader;
		for( int bitmask = 0; bitmask < 2 && bentOk; bitmask++ )
		{
			for( int steps = 0; steps < 3 && bentOk; steps++ )
			{
				if( !m_MainBentShaders[bitmask][steps] )
				{
					bentOk = false;
				}
			}
		}
		for( int kernel = 0; kernel < 3 && bentOk; kernel++ )
		{
			if( !m_DenoiseBentShaders[kernel] )
			{
				bentOk = false;
			}
		}

		if( bentOk )
		{
			nvrhi::ComputePipelineDesc bentPipelineDesc;
			bentPipelineDesc.bindingLayouts = { m_TemporalBentLayout };
			bentPipelineDesc.CS = m_TemporalBentShader;
			m_TemporalBentPipeline = R_CreateComputePipelineTimed( m_Device, bentPipelineDesc );
			bentPipelineDesc.bindingLayouts = { m_UpscaleLayout };
			bentPipelineDesc.CS = m_UpscaleBentShader;
			m_UpscaleBentPipeline = R_CreateComputePipelineTimed( m_Device, bentPipelineDesc );
			if( !m_TemporalBentPipeline || !m_UpscaleBentPipeline )
			{
				bentOk = false;
			}
			for( int bitmask = 0; bitmask < 2 && bentOk; bitmask++ )
			{
				for( int steps = 0; steps < 3 && bentOk; steps++ )
				{
					bentPipelineDesc.bindingLayouts = { m_MainLayout };
					bentPipelineDesc.CS = m_MainBentShaders[bitmask][steps];
					m_MainBentPipelines[bitmask][steps] = R_CreateComputePipelineTimed( m_Device, bentPipelineDesc );
					if( !m_MainBentPipelines[bitmask][steps] )
					{
						bentOk = false;
					}
				}
			}
			for( int kernel = 0; kernel < 3 && bentOk; kernel++ )
			{
				bentPipelineDesc.bindingLayouts = { m_DenoiseLayout };
				bentPipelineDesc.CS = m_DenoiseBentShaders[kernel];
				m_DenoiseBentPipelines[kernel] = R_CreateComputePipelineTimed( m_Device, bentPipelineDesc );
				if( !m_DenoiseBentPipelines[kernel] )
				{
					bentOk = false;
				}
			}
		}

		if( bentOk )
		{
			m_BentNormalSupported = true;
		}
		else
		{
			common->Warning( "GtaoPass: bent-normal GTAO's shaders or pipelines failed; bent-normal GTAO disabled" );
		}
	}
}

/*
========================
GtaoPass::MakeImages

The images for this render size, resolution and filter; made again when one of those changes ( the history is then lost,
and every binding set with them )
========================
*/
bool GtaoPass::MakeImages( int renderWidth, int renderHeight, const gtaoSettings_t& settings, bool history, bool bentNormal )
{
	if( renderWidth < 64 || renderHeight < 64 )
	{
		return false;
	}

	if( !m_Depth[0] || renderWidth != m_RenderSize[0] || renderHeight != m_RenderSize[1] || settings.resolution != m_Resolution || bentNormal != m_BentNormal )
	{
		m_Sets.Clear();
		m_Depth[0] = m_Depth[1] = nullptr;
		m_Shade[0] = m_Shade[1] = nullptr;
		m_DepthIndex = 0;
		m_Work[0] = m_Work[1] = nullptr;
		m_Edges = nullptr;
		m_History[0] = m_History[1] = nullptr;
		m_BentHistory[0] = m_BentHistory[1] = nullptr;
		m_HistoryFrame = -1;

		m_RenderSize[0] = renderWidth;
		m_RenderSize[1] = renderHeight;
		m_Resolution = settings.resolution;
		m_BentNormal = bentNormal;
		// quarter resolution works on blocks of four pixels: half the size each way ( _gtaoShade's, and depth level 1's )
		m_GridSize[0] = ( settings.resolution == GTAO_RES_QUARTER ) ? ( renderWidth >> 1 ) : renderWidth;
		m_GridSize[1] = ( settings.resolution == GTAO_RES_QUARTER ) ? ( renderHeight >> 1 ) : renderHeight;

		nvrhi::TextureDesc desc;
		desc.dimension = nvrhi::TextureDimension::Texture2D;
		desc.isUAV = true;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;

		desc.width = renderWidth;
		desc.height = renderHeight;
		desc.mipLevels = GTAO_DEPTH_LEVELS;
		desc.format = nvrhi::Format::R16_FLOAT;
		desc.debugName = "_gtaoDepth0";
		m_Depth[0] = m_Device->createTexture( desc );

		// what quarter resolution shades: always there ( the depth stage's layout names it ), written only at quarter resolution
		desc.width = Max( 1, renderWidth >> 1 );
		desc.height = Max( 1, renderHeight >> 1 );
		desc.mipLevels = 1;
		desc.debugName = "_gtaoShade0";
		m_Shade[0] = m_Device->createTexture( desc );

		desc.width = m_GridSize[0];
		desc.height = m_GridSize[1];
		desc.mipLevels = 1;
		desc.format = bentNormal ? nvrhi::Format::RGBA8_UNORM : nvrhi::Format::R8_UNORM;
		desc.debugName = "_gtaoWork0";
		m_Work[0] = m_Device->createTexture( desc );
		desc.debugName = "_gtaoWork1";
		m_Work[1] = m_Device->createTexture( desc );
		desc.format = nvrhi::Format::R8_UNORM;
		desc.debugName = "_gtaoEdges";
		m_Edges = m_Device->createTexture( desc );

		if( !m_Depth[0] || !m_Shade[0] || !m_Work[0] || !m_Work[1] || !m_Edges )
		{
			m_Depth[0] = nullptr;
			return false;
		}
	}

	if( history && !m_History[0] )
	{
		nvrhi::TextureDesc desc;
		desc.dimension = nvrhi::TextureDimension::Texture2D;
		desc.isUAV = true;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		desc.width = m_GridSize[0];
		desc.height = m_GridSize[1];
		desc.mipLevels = 1;
		desc.format = nvrhi::Format::R16_UNORM;
		desc.debugName = "_gtaoHistory0";
		m_History[0] = m_Device->createTexture( desc );
		desc.debugName = "_gtaoHistory1";
		m_History[1] = m_Device->createTexture( desc );
		if( bentNormal )
		{
			// WP-R6: the bent history rides along with the scalar one, same grid, R10G10B10A2
			desc.format = m_BentHistoryFormat;
			desc.debugName = "_gtaoBentHistory0";
			m_BentHistory[0] = m_Device->createTexture( desc );
			desc.debugName = "_gtaoBentHistory1";
			m_BentHistory[1] = m_Device->createTexture( desc );
		}
		// and the second set of depth levels, so last frame's stay while this frame's are written
		desc.width = m_RenderSize[0];
		desc.height = m_RenderSize[1];
		desc.mipLevels = GTAO_DEPTH_LEVELS;
		desc.format = nvrhi::Format::R16_FLOAT;
		desc.debugName = "_gtaoDepth1";
		m_Depth[1] = m_Device->createTexture( desc );
		desc.width = Max( 1, m_RenderSize[0] >> 1 );
		desc.height = Max( 1, m_RenderSize[1] >> 1 );
		desc.mipLevels = 1;
		desc.debugName = "_gtaoShade1";
		m_Shade[1] = m_Device->createTexture( desc );
		m_HistoryFrame = -1;
		m_HistoryIndex = 0;
		if( !m_History[0] || !m_History[1] || !m_Depth[1] || !m_Shade[1] || ( bentNormal && ( !m_BentHistory[0] || !m_BentHistory[1] ) ) )
		{
			m_History[0] = m_History[1] = nullptr;
			m_BentHistory[0] = m_BentHistory[1] = nullptr;
			m_Depth[1] = nullptr;
			m_Shade[1] = nullptr;
			m_DepthIndex = 0;
			return false;
		}
	}
	else if( !history && m_History[0] && tr.frameCount - m_HistoryUsed > 600 )
	{
		// the filter over the frames has been off for a while: its images are let go
		m_Sets.Clear();
		m_History[0] = m_History[1] = nullptr;
		m_BentHistory[0] = m_BentHistory[1] = nullptr;
		m_Depth[1] = nullptr;
		m_Shade[1] = nullptr;
		m_DepthIndex = 0;
		m_HistoryFrame = -1;
	}

	if( history && bentNormal && m_History[0] && !m_BentHistory[0] )
	{
		// WP-R6: the history was made before the bent mode came on: its companion is made now
		nvrhi::TextureDesc desc;
		desc.dimension = nvrhi::TextureDimension::Texture2D;
		desc.isUAV = true;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		desc.width = m_GridSize[0];
		desc.height = m_GridSize[1];
		desc.mipLevels = 1;
		desc.format = m_BentHistoryFormat;
		desc.debugName = "_gtaoBentHistory0";
		m_BentHistory[0] = m_Device->createTexture( desc );
		desc.debugName = "_gtaoBentHistory1";
		m_BentHistory[1] = m_Device->createTexture( desc );
		if( !m_BentHistory[0] || !m_BentHistory[1] )
		{
			m_BentHistory[0] = m_BentHistory[1] = nullptr;
			return false;
		}
	}

	return true;
}

/*
========================
GtaoPass::Dispatch

One stage: the constants as they stand, written before the state that binds them ( D3D12 ), then threadsX x threadsY
threads in groups of groupX x 8
========================
*/
void GtaoPass::Dispatch( nvrhi::ICommandList* commandList, nvrhi::IComputePipeline* pipeline, nvrhi::IBindingSet* set, const gtaoConstants_t& constants, int threadsX, int threadsY, int groupX )
{
	commandList->writeBuffer( m_Constants, &constants, sizeof( constants ) );
	nvrhi::ComputeState state;
	state.pipeline = pipeline;
	state.bindings = { set };
	commandList->setComputeState( state );
	commandList->dispatch( ( threadsX + groupX - 1 ) / groupX, ( threadsY + 7 ) / 8, 1 );
}

/*
========================
GtaoPass::Render

The stages of one view, in the order of GtaoPass.h. A stage reads what the stage before wrote through a set of its own, so
NVRHI places every barrier
========================
*/
bool GtaoPass::Render( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, const gtaoFrame_t& frame )
{
	if( !m_Valid || frame.depth == NULL || frame.normals == NULL || frame.noise == NULL || frame.dest == NULL )
	{
		return false;
	}

	gtaoSettings_t settings;
	Settings( settings );

	const nvrhi::TextureDesc& depthDesc = frame.depth->getDesc();
	const nvrhi::TextureDesc& destDesc = frame.dest->getDesc();
	if( destDesc.width != depthDesc.width || destDesc.height != depthDesc.height )
	{
		return false;
	}

	const bool quarter = settings.resolution == GTAO_RES_QUARTER;
	const bool checker = settings.resolution == GTAO_RES_CHECKER;
	const bool temporal = settings.temporal && frame.mainView && m_HistorySupported;
	// WP-R6: bent normals only when the frame asks, the pass supports it, and _ao0 was made RGBA8 to hold them
	const bool bent = frame.bentNormal && m_BentNormalSupported && destDesc.format == nvrhi::Format::RGBA8_UNORM;

	if( !MakeImages( depthDesc.width, depthDesc.height, settings, temporal, bent ) )
	{
		return false;
	}

	const int x1 = viewDef->viewport.x1;
	const int y1 = viewDef->viewport.y1;
	const int vw = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
	const int vh = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;
	if( vw < 16 || vh < 16 || x1 < 0 || y1 < 0 || x1 + vw > m_RenderSize[0] || y1 + vh > m_RenderSize[1] )
	{
		return false;
	}

	// ---- the constants every stage shares ----
	gtaoConstants_t constants;
	memset( &constants, 0, sizeof( constants ) );

	constants.viewRect[0] = x1;
	constants.viewRect[1] = y1;
	constants.viewRect[2] = vw;
	constants.viewRect[3] = vh;
	constants.viewBounds[0] = x1 + 0.5f;
	constants.viewBounds[1] = y1 + 0.5f;
	constants.viewBounds[2] = x1 + vw - 0.5f;
	constants.viewBounds[3] = y1 + vh - 0.5f;
	constants.imagePixelSize[0] = 1.0f / m_RenderSize[0];
	constants.imagePixelSize[1] = 1.0f / m_RenderSize[1];
	constants.imagePixelSize[2] = 1.0f / m_GridSize[0];
	constants.imagePixelSize[3] = 1.0f / m_GridSize[1];

	// The projection that rasterized the depth ( its TAA jitter included ): clip x = P0 * x + P8 * z, clip w = -z, with the
	// eye looking down -z. ndc x = 2 u - 1, ndc y = 1 - 2 v over the view, so with d the distance in front of the eye
	// x = ( ndc x + P8 ) * d / P0 and y = ( ndc y + P9 ) * d / P5
	const float* projection = viewDef->projectionMatrix;
	const float p0 = projection[0 * 4 + 0];
	const float p5 = projection[1 * 4 + 1];
	const float p8 = projection[2 * 4 + 0];
	const float p9 = projection[2 * 4 + 1];
	constants.pixToView[0] = 2.0f / ( vw * p0 );
	constants.pixToView[1] = -2.0f / ( vh * p5 );
	constants.pixToView[2] = ( p8 - 1.0f - 2.0f * x1 / vw ) / p0;
	constants.pixToView[3] = ( p9 + 1.0f + 2.0f * y1 / vh ) / p5;

	const float texelPixels = quarter ? 2.0f : 1.0f;
	constants.depthParms[0] = projection[3 * 4 + 2];		// zNear: reversed-Z with the far plane at infinity, z = zNear / distance
	constants.depthParms[1] = GTAO_FAR_DISTANCE;
	constants.depthParms[2] = 1.3f * texelPixels;			// XeGTAO's pixelTooCloseThreshold
	constants.depthParms[3] = texelPixels;

	const float radius = idMath::ClampFloat( 0.02f, 10.0f, r_gtaoRadius.GetFloat() ) * GTAO_UNITS_PER_METRE * GTAO_RADIUS_MULTIPLIER;
	const float falloffRange = r_gtaoFalloff.GetBool() ? idMath::ClampFloat( 0.05f, 1.0f, r_gtaoFalloffRange.GetFloat() ) : GTAO_NO_FALLOFF_RANGE;
	constants.radiusParms[0] = radius;
	constants.radiusParms[1] = 1.0f / falloffRange;
	constants.radiusParms[2] = GTAO_SAMPLE_DISTRIBUTION;
	constants.radiusParms[3] = GTAO_MIP_SAMPLING_OFFSET;

	constants.shapeParms[0] = idMath::ClampFloat( 0.0f, 0.7f, r_gtaoThinCompensation.GetFloat() );
	constants.shapeParms[1] = idMath::ClampFloat( 0.5f, 5.0f, r_gtaoPower.GetFloat() );
	constants.shapeParms[2] = idMath::ClampFloat( 0.0f, 2.0f, r_gtaoIntensity.GetFloat() );
	constants.shapeParms[3] = r_gtaoDither.GetBool() ? ( 1.0f / 255.0f ) : 0.0f;

	const float thickness = idMath::ClampFloat( 0.01f, 5.0f, r_gtaoThickness.GetFloat() ) * GTAO_UNITS_PER_METRE;
	const float resScale = Max( 0.25f, float( vh ) / 1080.0f );
	constants.pixelParms[0] = Max( 0.0f, r_gtaoMinRadiusPixels.GetFloat() );
	constants.pixelParms[1] = Max( 16.0f, Max( constants.pixelParms[0], Min( r_gtaoMaxRadiusPixels.GetFloat() * resScale, 1024.0f ) ) );
	constants.pixelParms[2] = ( r_gtaoThicknessMode.GetInteger() == 1 ) ? 0.0f : thickness;
	constants.pixelParms[3] = ( r_gtaoThicknessMode.GetInteger() == 1 ) ? thickness / ( GTAO_LINEAR_THICKNESS_AT * GTAO_UNITS_PER_METRE ) : 0.0f;

	const float fadeEnd = r_gtaoFadeEnd.GetFloat() * GTAO_UNITS_PER_METRE;
	if( fadeEnd > 0.0f )
	{
		const float fadeStart = Min( Max( 0.0f, r_gtaoFadeStart.GetFloat() * GTAO_UNITS_PER_METRE ), fadeEnd - 1.0f );
		constants.fadeParms[0] = 1.0f / ( fadeEnd - fadeStart );
		constants.fadeParms[1] = -fadeStart / ( fadeEnd - fadeStart );
	}
	constants.fadeParms[2] = GTAO_DENOISE_BLUR_BETA;
	constants.fadeParms[3] = GTAO_TERM_SCALE;

	constants.workParms[2] = settings.resolution;
	constants.workParms[3] = ( temporal || frame.noiseMoves ) ? ( frame.frameIndex & 63 ) : 0;
	constants.countParms[0] = settings.slices;
	constants.countParms[1] = settings.steps;
	// with the temporal filter the checkerboard shades the other half of the pixels each frame; without it, always the same half
	constants.countParms[3] = ( checker && temporal ) ? ( frame.frameIndex & 1 ) : 0;

	// world to view: the engine's eye looks down -z, the shaders' view space forward
	const float* modelView = viewDef->worldSpace.modelViewMatrix;
	for( int i = 0; i < 3; i++ )
	{
		constants.worldToView[0][i] = modelView[i * 4 + 0];
		constants.worldToView[1][i] = modelView[i * 4 + 1];
		constants.worldToView[2][i] = -modelView[i * 4 + 2];
	}
	memcpy( constants.reproject, frame.reproject, sizeof( constants.reproject ) );

	constants.temporalParms[0] = ( float )idMath::ClampInt( 2, 192, r_gtaoTemporalFrames.GetInteger() ) - 1.0f;	// the history's share; this frame is the last one
	constants.temporalParms[1] = idMath::ClampFloat( 0.0f, 1.0f, r_gtaoTemporalClamp.GetFloat() ) / GTAO_TERM_SCALE;	// in the stored term's scale
	constants.temporalParms[2] = 0.02f;			// a history texel within 2 % of the distance the pixel had ( plus the slope )
	constants.temporalParms[3] = 1.0f / 16.0f;	// sixteen pixels of motion a frame leave the shortest history ...
	constants.mipParms[0] = 0.75f * radius;		// XeGTAO_DepthMIPFilter's depthRangeScaleFactor
	constants.mipParms[1] = 1.0f / GTAO_MIP_FALLOFF_RANGE;
	constants.mipParms[2] = 3.0f;				// ... of three frames
	constants.jitterParms[0] = frame.jitterDelta[0];
	constants.jitterParms[1] = frame.jitterDelta[1];

	// this frame's depth levels; with the temporal filter the other set holds last frame's
	nvrhi::ITexture* depthLevels = m_Depth[m_DepthIndex];

	const int maskFlag = ( frame.mask != NULL ) ? GTAO_FLAG_MASK : 0;
	nvrhi::ITexture* mask = ( frame.mask != NULL ) ? frame.mask : m_CommonPasses->m_BlackTexture.Get();
	// what the stages after the depth shade: depth level 0, or at quarter resolution _gtaoShade; last frame's for the
	// temporal filter is the other of the pair
	const nvrhi::TextureSubresourceSet level0( 0, 1, 0, 1 );
	nvrhi::ITexture* shaded = quarter ? m_Shade[m_DepthIndex].Get() : depthLevels;
	nvrhi::ITexture* shadedBefore = quarter ? m_Shade[1 - m_DepthIndex].Get() : m_Depth[1 - m_DepthIndex].Get();

	// the view in the working grid ( at quarter resolution a texel of two pixels, counted from the images' corner )
	const int gridX1 = quarter ? ( x1 >> 1 ) : x1;
	const int gridY1 = quarter ? ( y1 >> 1 ) : y1;
	const int gridW = quarter ? Min( ( ( x1 + vw - 1 ) >> 1 ) + 1, m_GridSize[0] ) - gridX1 : vw;
	const int gridH = quarter ? Min( ( ( y1 + vh - 1 ) >> 1 ) + 1, m_GridSize[1] ) - gridY1 : vh;

	// ---- the depth levels: groups of 16 x 16 pixels, counted from the images' corner so every level's texels line up ----
	{
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, m_Constants ),
			nvrhi::BindingSetItem::Texture_SRV( 0, frame.depth ),
			nvrhi::BindingSetItem::Texture_SRV( 1, mask ),
			nvrhi::BindingSetItem::Texture_UAV( 0, depthLevels, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_UAV( 1, depthLevels, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 1, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_UAV( 2, depthLevels, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 2, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_UAV( 3, depthLevels, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 3, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_UAV( 4, depthLevels, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 4, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_UAV( 5, m_Shade[m_DepthIndex] )
		};
		nvrhi::BindingSetHandle set = m_Sets.GetOrCreateBindingSet( setDesc, m_DepthLayout );
		if( !set )
		{
			return false;
		}
		const int ax = x1 & ~15;
		const int ay = y1 & ~15;
		constants.workParms[0] = ax >> 1;
		constants.workParms[1] = ay >> 1;
		constants.countParms[2] = maskFlag | ( quarter ? GTAO_FLAG_SHADE : 0 );
		// a thread is a 2 x 2 of pixels
		Dispatch( commandList, m_DepthPipeline, set, constants, ( x1 + vw - ax + 1 ) >> 1, ( y1 + vh - ay + 1 ) >> 1, 8 );
	}

	// ---- the search ----
	{
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, m_Constants ),
			nvrhi::BindingSetItem::Texture_SRV( 0, depthLevels ),
			nvrhi::BindingSetItem::Texture_SRV( 1, shaded, nvrhi::Format::UNKNOWN, level0 ),
			nvrhi::BindingSetItem::Texture_SRV( 2, frame.normals ),
			nvrhi::BindingSetItem::Texture_SRV( 3, frame.noise ),
			nvrhi::BindingSetItem::Texture_SRV( 4, mask ),
			nvrhi::BindingSetItem::Sampler( 0, m_CommonPasses->m_PointClampSampler ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_Work[0] ),
			nvrhi::BindingSetItem::Texture_UAV( 1, m_Edges )
		};
		nvrhi::BindingSetHandle set = m_Sets.GetOrCreateBindingSet( setDesc, m_MainLayout );
		if( !set )
		{
			return false;
		}
		const int stepsIndex = ( settings.steps == 2 ) ? 1 : ( ( settings.steps == 3 ) ? 2 : 0 );
		constants.countParms[2] = maskFlag;
		if( checker )
		{
			// a thread is a pair of pixels, counted from the images' left edge
			constants.workParms[0] = x1 >> 1;
			constants.workParms[1] = y1;
			Dispatch( commandList, bent ? m_MainBentPipelines[settings.bitmask ? 1 : 0][stepsIndex] : m_MainPipelines[settings.bitmask ? 1 : 0][stepsIndex], set, constants, ( ( x1 + vw + 1 ) >> 1 ) - ( x1 >> 1 ), vh, 8 );
		}
		else
		{
			constants.workParms[0] = gridX1;
			constants.workParms[1] = gridY1;
			Dispatch( commandList, bent ? m_MainBentPipelines[settings.bitmask ? 1 : 0][stepsIndex] : m_MainPipelines[settings.bitmask ? 1 : 0][stepsIndex], set, constants, gridW, gridH, 8 );
		}
	}

	// ---- the passes in space. The checkerboard's fill is the first of them, and runs with the filter off too; without the
	// temporal filter a pass after it hides the fill's pattern. Where nothing comes after, one pass runs with the filter off
	// as well: it unpacks the term ----
	int passes = settings.spatial ? settings.spatialPasses : 0;
	if( checker || ( !temporal && !quarter ) )
	{
		passes = Max( passes, 1 );
	}
	if( checker && !temporal && settings.spatial )
	{
		passes = Max( passes, 2 );
	}
	int source = 0;
	constants.workParms[0] = gridX1;
	constants.workParms[1] = gridY1;
	for( int i = 0; i < passes; i++ )
	{
		const bool last = ( i == passes - 1 );
		const bool finishes = last && !temporal && !quarter;
		const int kernel = ( checker && i == 0 ) ? 1 : ( ( settings.spatial && settings.spatialKernel == 1 ) ? 2 : 0 );
		nvrhi::ITexture* out = finishes ? frame.dest : m_Work[1 - source].Get();

		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, m_Constants ),
			nvrhi::BindingSetItem::Texture_SRV( 0, m_Work[source] ),
			nvrhi::BindingSetItem::Texture_SRV( 1, m_Edges ),
			nvrhi::BindingSetItem::Texture_SRV( 2, shaded, nvrhi::Format::UNKNOWN, level0 ),
			nvrhi::BindingSetItem::Texture_SRV( 3, frame.normals ),
			nvrhi::BindingSetItem::Sampler( 0, m_CommonPasses->m_PointClampSampler ),
			nvrhi::BindingSetItem::Texture_UAV( 0, out )
		};
		nvrhi::BindingSetHandle set = m_Sets.GetOrCreateBindingSet( setDesc, m_DenoiseLayout );
		if( !set )
		{
			return false;
		}
		constants.countParms[2] = finishes ? GTAO_FLAG_FINAL : 0;
		// XeGTAO: the centre's weight; the last pass keeps more of it than the ones before, and with the filter off it is all
		constants.fadeParms[2] = !settings.spatial ? 1e4f : ( last ? GTAO_DENOISE_BLUR_BETA : GTAO_DENOISE_BLUR_BETA / 5.0f );
		if( kernel == 0 )
		{
			Dispatch( commandList, bent ? m_DenoiseBentPipelines[0] : m_DenoisePipelines[0], set, constants, ( gridW + 1 ) >> 1, gridH, 8 );		// a thread filters two pixels
		}
		else
		{
			Dispatch( commandList, bent ? m_DenoiseBentPipelines[kernel] : m_DenoisePipelines[kernel], set, constants, gridW, gridH, 8 );
		}
		if( !finishes )
		{
			source = 1 - source;
		}
	}

	// ---- over the frames ----
	if( temporal )
	{
		// The history and the back end's last-frame matrix are both the main view's last frame, however long ago that was
		// ( a main view drawn without this filter drops the history, below )
		const bool historyValid = frame.historyUsable && m_HistoryFrame >= 0 && m_HistoryRect[0] == x1 && m_HistoryRect[1] == y1 && m_HistoryRect[2] == vw && m_HistoryRect[3] == vh;
		nvrhi::ITexture* previous = m_History[m_HistoryIndex];
		nvrhi::ITexture* current = m_History[1 - m_HistoryIndex];
		// at quarter resolution the upscale finishes the term: this stage then writes it as the stages before store it
		nvrhi::ITexture* out = quarter ? m_Work[1 - source].Get() : frame.dest;

		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings.push_back( nvrhi::BindingSetItem::ConstantBuffer( 0, m_Constants ) );
		setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 0, m_Work[source] ) );
		setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 1, shaded, nvrhi::Format::UNKNOWN, level0 ) );
		setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 2, previous ) );
		setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 3, shadedBefore, nvrhi::Format::UNKNOWN, level0 ) );
		if( bent )
		{
			setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 4, m_BentHistory[m_HistoryIndex] ) );
		}
		setDesc.bindings.push_back( nvrhi::BindingSetItem::Sampler( 0, m_CommonPasses->m_PointClampSampler ) );
		setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_UAV( 0, current ) );
		setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_UAV( 1, out ) );
		if( bent )
		{
			// WP-R6: the bent history rides in sync with the scalar history, read and written in turn
			setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_UAV( 2, m_BentHistory[1 - m_HistoryIndex] ) );
		}
		nvrhi::BindingLayoutHandle temporalLayout = bent ? m_TemporalBentLayout : m_TemporalLayout;
		nvrhi::IComputePipeline* temporalPipeline = bent ? m_TemporalBentPipeline : m_TemporalPipeline;
		nvrhi::BindingSetHandle set = m_Sets.GetOrCreateBindingSet( setDesc, temporalLayout );
		if( !set )
		{
			return false;
		}
		constants.countParms[2] = ( historyValid ? GTAO_FLAG_HISTORY : 0 ) | ( quarter ? 0 : GTAO_FLAG_FINAL );
		Dispatch( commandList, temporalPipeline, set, constants, gridW, gridH, 8 );
		if( quarter )
		{
			source = 1 - source;
		}

		// the next views write the other set of depth levels: this one is last frame's when this view comes again
		m_DepthIndex = 1 - m_DepthIndex;
		m_HistoryIndex = 1 - m_HistoryIndex;
		m_HistoryFrame = frame.frameIndex;
		m_HistoryUsed = frame.frameIndex;
		m_HistoryRect[0] = x1;
		m_HistoryRect[1] = y1;
		m_HistoryRect[2] = vw;
		m_HistoryRect[3] = vh;
	}

	else if( frame.mainView )
	{
		// the main view drawn without the filter: the back end's matrix moves on, the history would not follow
		m_HistoryFrame = -1;
	}

	// ---- quarter resolution back to every pixel ----
	if( quarter )
	{
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, m_Constants ),
			nvrhi::BindingSetItem::Texture_SRV( 0, m_Work[source] ),
			nvrhi::BindingSetItem::Texture_SRV( 1, shaded ),
			nvrhi::BindingSetItem::Texture_SRV( 2, depthLevels, nvrhi::Format::UNKNOWN, level0 ),
			nvrhi::BindingSetItem::Sampler( 0, m_CommonPasses->m_PointClampSampler ),
			nvrhi::BindingSetItem::Texture_UAV( 0, frame.dest )
		};
		nvrhi::BindingSetHandle set = m_Sets.GetOrCreateBindingSet( setDesc, m_UpscaleLayout );
		if( !set )
		{
			return false;
		}
		constants.workParms[0] = x1;
		constants.workParms[1] = y1;
		constants.countParms[2] = GTAO_FLAG_FINAL | ( settings.lanczos ? GTAO_FLAG_LANCZOS : 0 );
		constants.fadeParms[3] = GTAO_TERM_SCALE;
		Dispatch( commandList, bent ? m_UpscaleBentPipeline : m_UpscalePipeline, set, constants, vw, vh, 8 );
	}

	return true;
}

/*
========================
GtaoPass::PrintImages
========================
*/
void GtaoPass::PrintImages() const
{
	gtaoSettings_t settings;
	Settings( settings );
	static const char* resolutionNames[3] = { "every pixel", "every second pixel ( checkerboard )", "a quarter of the pixels" };
	common->Printf( "GTAO: quality %d: %s, %d slices x %d steps a side, %s, filter: %s%s%s, %d pass(es) of the %s kernel%s\n",
					r_gtaoQuality.GetInteger(), resolutionNames[settings.resolution], settings.slices, settings.steps,
					settings.bitmask ? "visibility bitmasks" : "horizons",
					settings.spatial ? "space" : "", ( settings.spatial && settings.temporal ) ? " and " : "", settings.temporal ? "frames" : ( settings.spatial ? "" : "none" ),
					settings.spatialPasses, ( settings.spatialKernel == 1 ) ? "surface-aligned" : "3 x 3",
					( settings.resolution == GTAO_RES_QUARTER ) ? ( settings.lanczos ? ", twelve-tap upscale" : ", four-tap upscale" ) : "" );
	common->Printf( "GTAO: bent normals: %s\n", m_BentNormalSupported ? ( r_gtaoBentNormal.GetBool() ? "on" : "supported, off" ) : "not supported" );
	if( !m_Depth[0] )
	{
		common->Printf( "GTAO: no images yet\n" );
		return;
	}
	const int64 depthBytes = ( int64 )m_RenderSize[0] * m_RenderSize[1] * 2 * 4 / 3 * ( m_Depth[1] ? 2 : 1 );
	const int64 gridBytes = ( int64 )m_GridSize[0] * m_GridSize[1];
	const int64 workBytes = m_BentNormal ? 4 : 1;		// the term: R8 scalar, RGBA8 with bent normals
	const int64 historyBytes = ( m_History[0] ? gridBytes * 2 * 2 : 0 ) + ( m_BentHistory[0] ? gridBytes * 4 * 2 : 0 );
	common->Printf( "GTAO: render size %d x %d, working size %d x %d; _gtaoDepth %.1f MB, the term and edges %.1f MB, history %.1f MB%s%s\n",
					m_RenderSize[0], m_RenderSize[1], m_GridSize[0], m_GridSize[1],
					depthBytes / ( 1024.0f * 1024.0f ), gridBytes * ( 2 * workBytes + 1 ) / ( 1024.0f * 1024.0f ), historyBytes / ( 1024.0f * 1024.0f ),
					( m_History[0] && m_HistoryFrame < 0 ) ? " ( not yet written )" : "",
					m_BentNormal ? " ( bent normals )" : "" );
}

/*
========================
GtaoPass::ImagesCommand
========================
*/
void GtaoPass::ImagesCommand()
{
	if( backEnd.gtaoPass == NULL )
	{
		common->Printf( "gtaoImages: no GTAO pass ( ambient occlusion is off, r_useSSAO 0 )\n" );
	}
	else
	{
		backEnd.gtaoPass->PrintImages();
	}
}

CONSOLE_COMMAND_SHIP( gtaoImages, "prints what GTAO's quality level and cvars come to, and the images the pass holds on the graphics card", NULL )
{
	GtaoPass::ImagesCommand();
}
