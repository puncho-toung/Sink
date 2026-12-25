/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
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

#pragma hdrstop
#include "precompiled.h"

#include "../RenderCommon.h"
#include "../RenderBackend.h"
#include "../LightLists.h"
#include "../MediaVolume.h"
#include "../MediaLayers.h"
#include "../VolumetricFog.h"
#include "VolumetricFogPass_cb.h"
#include "FroxelMediaLayers.h"
#include "VolumetricFogPass.h"
#include "LightFroxelPass.h"

idCVar r_lightFroxels( "r_lightFroxels", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE | CVAR_NEW,
					   "WP-L1: per-light froxel media shadow volumes (0 = off / strict 0-parity, 1 = mediaShadows lights, 2 = force all eligible lights)", 0, 2 );
idCVar r_lightFroxelsMaxLights( "r_lightFroxelsMaxLights", "16", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE | CVAR_NEW,
								 "WP-L1: maximum active lights per view allocated in the light froxel atlas", 1, LF_MAX_ROWS );
idCVar r_lightFroxelTileSize( "r_lightFroxelTileSize", "64", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE | CVAR_NEW,
							  "WP-L1: base tile resolution per light (power of two clamped 32..256)", 32, 256 );
idCVar r_lightFroxelAlpha( "r_lightFroxelAlpha", "0.25", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE | CVAR_NEW,
						   "WP-L1: temporal EMA blend factor when media or light state is steady", 0.05f, 1.0f );
idCVar r_lightFroxelSunRange( "r_lightFroxelSunRange", "2048", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE | CVAR_NEW,
							  "WP-L2: half-extent in world units of the texel-snapped sun light froxel ortho volume", 256.0f, 8192.0f );
idCVar r_lightFroxelsDebug( "r_lightFroxelsDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW,
							"WP-L1: print per-frame light froxel statistics and diagnostics (0 = off, 1 = verbose)", 0, 1 );

static bool s_LightFroxelProbeRequested = false;

CONSOLE_COMMAND( lightFroxelProbe, "WP-L1/L2: request GPU readback of LightFroxelPass transmittance slices and atlas state", NULL )
{
	s_LightFroxelProbeRequested = true;
	common->Printf( "lightFroxelProbe: queued for next main view\n" );
}

extern idCVar r_volumetricFog;
extern idCVar r_fieldFogCutHeight;
extern bool R_FieldFogLayered();

namespace
{

struct lightFroxelFillCB_t
{
	idVec4	parms0;		// x = numMediaVolumes, y = blanketIndexPlus1, z = numV4Media, w = numSwirlEddies
	idVec4	parms1;		// x = numStirTiles, y = globalSigmaT (raw 1/unit), z = 1/1024, w = maxFootprint
	idVec4	parms2;		// xy = blanket noiseOffset, z = tolScale, w = detailFlag
	idVec4	parms3;		// x = topHeld, y = cutHeightFlag, z = stirClearScale, w = stirSpeedClearScale
	idVec4	parms4;		// x = numWorkGroups, yzw = 0
};
compile_time_assert( sizeof( lightFroxelFillCB_t ) == 80 );

static int LF_SnapTileSize( int requested )
{
	const int clamped = idMath::ClampInt( 32, 256, requested );
	if( clamped >= 256 )
	{
		return 256;
	}
	if( clamped >= 128 )
	{
		return 128;
	}
	if( clamped >= 64 )
	{
		return 64;
	}
	return 32;
}

static uint64 LF_HashBytes( uint64 h, const void* ptr, int bytes )
{
	const byte* p = ( const byte* )ptr;
	int i = 0;
	for( ; i + 8 <= bytes; i += 8 )
	{
		uint64 w = 0;
		memcpy( &w, p + i, sizeof( w ) );
		h ^= w;
		h *= 1099511628211ULL;
	}
	for( ; i < bytes; i++ )
	{
		h ^= ( uint64 )p[i];
		h *= 1099511628211ULL;
	}
	return h;
}

static int LF_CompareCandidates( const void* a, const void* b )
{
	const lightCandidate_t* ca = ( const lightCandidate_t* )a;
	const lightCandidate_t* cb = ( const lightCandidate_t* )b;
	if( ca->score > cb->score )
	{
		return -1;
	}
	if( ca->score < cb->score )
	{
		return 1;
	}
	return 0;
}

static int LF_ClassifyViewLightKind( const viewLight_t* vLight )
{
	if( vLight == NULL )
	{
		return LF_KIND_NONE;
	}
	if( vLight->parallel )
	{
		return LF_KIND_SUN;
	}
	if( R_LightUsesEmitterPath( vLight ) && vLight->emitter != NULL && vLight->emitter->shape == EM_SPOT )
	{
		return LF_KIND_SPOT_EMITTER;
	}
	if( !vLight->pointLight )
	{
		return LF_KIND_SPOT_PROJ;
	}
	return LF_KIND_POINT;
}

static float LF_GetGlobalSigmaT()
{
	if( !r_volumetricFog.GetBool() || R_FieldFogLayered() )
	{
		return 0.0f;
	}
	const idCVar* distVar = cvarSystem->Find( "r_volumetricFogDistance" );
	if( distVar == NULL )
	{
		return 0.0f;
	}
	const float dist = distVar->GetFloat();
	if( dist <= 0.0f )
	{
		return 0.0f;
	}
	return 4.632f / Max( 0.1f, dist );
}

static uint64 LF_ComputeLightGeomHash( int kind, const viewLight_t* vLight )
{
	uint64 h = 14695981039346656037ULL;
	h = LF_HashBytes( h, &kind, sizeof( kind ) );
	for( int r = 0; r < 4; r++ )
	{
		const float linear[3] = { vLight->baseLightProject[r][0], vLight->baseLightProject[r][1], vLight->baseLightProject[r][2] };
		h = LF_HashBytes( h, linear, sizeof( linear ) );
	}
	for( int i = 0; i < 4; i++ )
	{
		const float normal[3] = { vLight->lightProject[i][0], vLight->lightProject[i][1], vLight->lightProject[i][2] };
		h = LF_HashBytes( h, normal, sizeof( normal ) );
	}
	if( kind == LF_KIND_SPOT_EMITTER && vLight->emitter != NULL )
	{
		h = LF_HashBytes( h, &vLight->emitter->parms[0], sizeof( vLight->emitter->parms[0] ) );
	}
	return h;
}

static void LF_ComputeViewMediaBounds( const viewDef_t* viewDef, const fogMediaList_t& v4List, bool fogMediaOn, bool& outHasAny, bool& outUnbounded, idBounds& outWorldBounds )
{
	outHasAny = false;
	outUnbounded = false;
	outWorldBounds.Clear();

	if( LF_GetGlobalSigmaT() > 0.0f )
	{
		outHasAny = true;
		outUnbounded = true;
	}

	const int numVolumes = fogMediaOn ? FroxelMediaLayers::ViewVolumes( viewDef, true ) : 0;
	if( numVolumes > 0 && viewDef->mediaView != NULL )
	{
		outHasAny = true;
		if( viewDef->mediaView->blanket >= 0 )
		{
			outUnbounded = true;
		}
		if( viewDef->mediaView->worldBounds != NULL )
		{
			for( int i = 0; i < numVolumes; i++ )
			{
				outWorldBounds.AddBounds( viewDef->mediaView->worldBounds[i] );
			}
		}
	}

	if( fogMediaOn && v4List.count > 0 )
	{
		outHasAny = true;
		for( int i = 0; i < v4List.count; i++ )
		{
			const fogMedium_t& m = v4List.media[i];
			if( m.sphere.w <= 0.0f )
			{
				outUnbounded = true;
			}
			else
			{
				const float r = idMath::Sqrt( 1.0f / m.sphere.w );
				const idVec3 centerWorld(
					( float )( m.sphere.x + viewDef->renderOrigin.x ),
					( float )( m.sphere.y + viewDef->renderOrigin.y ),
					( float )( m.sphere.z + viewDef->renderOrigin.z ) );
				outWorldBounds.AddPoint( centerWorld - idVec3( r, r, r ) );
				outWorldBounds.AddPoint( centerWorld + idVec3( r, r, r ) );
			}
		}
	}
}

static void LF_ComputeSunBasis( const idVec3& sunDir, idVec3& outRight, idVec3& outUp )
{
	const idVec3 refUp = ( idMath::Fabs( sunDir.z ) < 0.99f ) ? idVec3( 0.0f, 0.0f, 1.0f ) : idVec3( 1.0f, 0.0f, 0.0f );
	outRight = refUp.Cross( sunDir );
	outRight.Normalize();
	outUp = sunDir.Cross( outRight );
	outUp.Normalize();
}

} // namespace

void R_LightFroxelComputeViewMedia( const viewDef_t* viewDef, lightFroxelViewMedia_t& outMedia, fogMediaList_t* outV4List )
{
	outMedia.hasAny = false;
	outMedia.unbounded = false;
	outMedia.worldBounds.Clear();
	if( outV4List != NULL )
	{
		outV4List->count = 0;
		outV4List->boxValid = false;
		outV4List->fallbackStamp = 0;
	}
	if( r_lightFroxels.GetInteger() <= 0 || !r_volumetricFog.GetBool() || viewDef == NULL )
	{
		return;
	}
	if( !viewDef->isMainView || viewDef->isSubview
			|| ( viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_PROBECAPTURE | RDF_PROBEHARMONICS ) ) != 0 )
	{
		return;
	}
	fogMediaList_t localList;
	const fogMediaList_t* v4List = NULL;
	const bool fogMediaOn = R_VolumetricFogMediaEnabled();
	if( fogMediaOn )
	{
		if( viewDef->fogMediaList != NULL )
		{
			v4List = viewDef->fogMediaList;
			if( outV4List != NULL )
			{
				*outV4List = *v4List;
			}
		}
		else
		{
			fogMediaList_t* dst = ( outV4List != NULL ) ? outV4List : &localList;
			dst->count = 0;
			dst->boxValid = false;
			dst->fallbackStamp = 0;
			R_VolumetricFogMediaList( viewDef, *dst );
			v4List = dst;
		}
	}
	else
	{
		localList.count = 0;
		localList.boxValid = false;
		localList.fallbackStamp = 0;
		v4List = &localList;
	}
	LF_ComputeViewMediaBounds( viewDef, *v4List, fogMediaOn, outMedia.hasAny, outMedia.unbounded, outMedia.worldBounds );
}

void R_LightFroxelPrepareView( viewDef_t* viewDef )
{
	if( viewDef == NULL )
	{
		return;
	}
	viewDef->fogMediaList = NULL;
	viewDef->lightFroxelView = NULL;

	if( r_lightFroxels.GetInteger() <= 0 || !r_volumetricFog.GetBool() )
	{
		return;
	}
	if( !viewDef->isMainView || viewDef->isSubview
			|| ( viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_PROBECAPTURE | RDF_PROBEHARMONICS ) ) != 0 )
	{
		return;
	}

	const bool fogMediaOn = R_VolumetricFogMediaEnabled();
	if( fogMediaOn )
	{
		fogMediaList_t* cachedList = ( fogMediaList_t* )R_ClearedFrameAlloc( ( int )sizeof( fogMediaList_t ), FRAME_ALLOC_UNKNOWN );
		R_VolumetricFogMediaList( viewDef, *cachedList );
		viewDef->fogMediaList = cachedList;
	}

	lightFroxelViewMedia_t viewMedia;
	R_LightFroxelComputeViewMedia( viewDef, viewMedia );
	if( !viewMedia.hasAny )
	{
		return;
	}

	int numEligible = 0;
	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( R_LightFroxelEligible( viewDef, vLight, viewMedia ) )
		{
			vLight->noSpecular |= viewLight_t::VLSF_LIGHTFROXEL_ELIGIBLE;
			numEligible++;
		}
	}
	if( numEligible <= 0 )
	{
		return;
	}

	lightFroxelView_t* lfv = ( lightFroxelView_t* )R_FrameAlloc( ( int )sizeof( lightFroxelView_t ), FRAME_ALLOC_UNKNOWN );
	lfv->entries = ( lightFroxelEntry_t* )R_FrameAlloc( numEligible * ( int )sizeof( lightFroxelEntry_t ), FRAME_ALLOC_UNKNOWN );
	lfv->numEntries = 0;
	for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( ( vLight->noSpecular & viewLight_t::VLSF_LIGHTFROXEL_ELIGIBLE ) == 0 || vLight->lightDef == NULL )
		{
			continue;
		}
		lightFroxelEntry_t& entry = lfv->entries[lfv->numEntries++];
		entry.vLight = vLight;
		entry.uniqueId = vLight->lightDef->uniqueId;
		entry.heroTagged = ( vLight->lightDef->parms.mediaShadows != 0 );
	}
	viewDef->lightFroxelView = lfv;
}

bool R_LightFroxelEligible( const viewDef_t* viewDef, const viewLight_t* vLight, const lightFroxelViewMedia_t& media )
{
	if( r_lightFroxels.GetInteger() <= 0 || !r_volumetricFog.GetBool() || viewDef == NULL || vLight == NULL )
	{
		return false;
	}
	if( !viewDef->isMainView || viewDef->isSubview )
	{
		return false;
	}
	if( ( viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_PROBECAPTURE | RDF_PROBEHARMONICS ) ) != 0 )
	{
		return false;
	}
	if( vLight->removeFromList || vLight->lightDef == NULL || vLight->lightShader == NULL )
	{
		return false;
	}
	if( vLight->lightShader->IsAmbientLight() || vLight->lightShader->IsFogLight() || vLight->lightShader->IsBlendLight() )
	{
		return false;
	}
	const bool heroTagged = ( vLight->lightDef->parms.mediaShadows != 0 );
	if( !heroTagged && r_lightFroxels.GetInteger() < 2 )
	{
		return false;
	}
	if( !media.hasAny )
	{
		return false;
	}
	if( media.unbounded || vLight->parallel )
	{
		return true;
	}
	return vLight->lightDef->globalLightBounds.IntersectsBounds( media.worldBounds );
}

bool LightFroxelPass::ProbeRequested()
{
	return s_LightFroxelProbeRequested;
}

LightFroxelPass::LightFroxelPass( nvrhi::IDevice* device )
	: m_Device( device )
	, m_FillShaderIndex( -1 )
	, m_WarnedUnsupported( false )
	, m_UploadedRowCount( 0 )
	, m_RowsUploaded( false )
	, m_ActiveRows( 0 )
	, m_LastTileSize( 0 )
	, m_IdleFrames( 0 )
	, m_LastStaticSkips( 0 )
	, m_LastGlobalMediaHash( 0 )
	, m_LastViewTimeMs( 0 )
	, m_HasLastViewTime( false )
	, m_Rendered( false )
	, m_RenderedView( NULL )
	, m_LastWorld( NULL )
	, m_ProbeWait( 0 )
	, m_ProbeStaged( false )
	, m_ProbeNumRows( 0 )
	, m_ProbeStaticSkips( 0 )
	, m_ProbeAtlasBytes( 0 )
{
	memset( m_FillSetKey, 0, sizeof( m_FillSetKey ) );
	memset( m_Tiles, 0, sizeof( m_Tiles ) );
	memset( m_GridUsed, 0, sizeof( m_GridUsed ) );
	memset( m_RowMappings, 0, sizeof( m_RowMappings ) );
	memset( m_LastUploadedRows, 0, sizeof( m_LastUploadedRows ) );
	memset( m_ProbeRows, 0, sizeof( m_ProbeRows ) );
}

LightFroxelPass::~LightFroxelPass()
{
	ReleaseResources();
}

void LightFroxelPass::ReleaseResources()
{
	const bool hadResources = ( m_Atlas != nullptr || m_RowsBuffer != nullptr
			|| m_FillExtraBuffer != nullptr || m_TileWorkBuffer != nullptr || m_V4MediaBuffer != nullptr
			|| m_ConstantBuffer != nullptr || m_DummyVolBuf != nullptr || m_FillSet != nullptr
			|| m_ProbeStrip != nullptr || m_ProbeStaging != nullptr
			|| backEnd.lightFroxelRows != backEnd.lightFroxelDummyRows.Get()
			|| backEnd.lightFroxelAtlas != backEnd.lightFroxelDummyAtlas.Get() );
	if( !hadResources )
	{
		m_ActiveRows = 0;
		m_Rendered = false;
		m_RenderedView = NULL;
		m_LastWorld = NULL;
		return;
	}

	backEnd.lightFroxelRows = backEnd.lightFroxelDummyRows.Get();
	backEnd.lightFroxelAtlas = backEnd.lightFroxelDummyAtlas.Get();

	backEnd.DropBindingSets();
	if( backEnd.volumetricFogPass != NULL )
	{
		backEnd.volumetricFogPass->InvalidateInjectSets();
	}

	m_FillSet = nullptr;
	memset( m_FillSetKey, 0, sizeof( m_FillSetKey ) );

	m_Atlas = nullptr;
	m_RowsBuffer = nullptr;
	m_FillExtraBuffer = nullptr;
	m_TileWorkBuffer = nullptr;
	m_V4MediaBuffer = nullptr;
	m_ConstantBuffer = nullptr;

	m_DummyVolBuf = nullptr;
	m_DummyLayerBuf = nullptr;
	m_DummyElemBuf = nullptr;
	m_DummyLookBuf = nullptr;
	m_DummySwirlBuf = nullptr;
	m_DummyStirTex = nullptr;
	m_DummyStirMetaBuf = nullptr;

	m_ProbeStrip = nullptr;
	m_ProbeStaging = nullptr;
	m_ProbeWait = 0;
	m_ProbeStaged = false;

	memset( m_Tiles, 0, sizeof( m_Tiles ) );
	memset( m_GridUsed, 0, sizeof( m_GridUsed ) );
	memset( m_RowMappings, 0, sizeof( m_RowMappings ) );
	m_UploadedRowCount = 0;
	m_RowsUploaded = false;
	m_ActiveRows = 0;
	m_LastTileSize = 0;
	m_IdleFrames = 0;
	m_LastStaticSkips = 0;
	m_LastGlobalMediaHash = 0;
	m_HasLastViewTime = false;
	m_Rendered = false;
	m_RenderedView = NULL;
	m_LastWorld = NULL;
}

void LightFroxelPass::ReleaseLevelResources()
{
	// WP-SFX5 (F2 P1-14): clear world/light state & binding sets while preserving compiled compute PSO
	ReleaseResources();
}

void LightFroxelPass::ResetForLevelLoad()
{
	ReleaseLevelResources();
}

void LightFroxelPass::WarmUpPipelines()
{
	EnsurePipeline();
}

void LightFroxelPass::ResetPipelines()
{
	m_FillPipeline = nullptr;
	m_FillShader = nullptr;
	m_FillShaderIndex = -1;
}

bool LightFroxelPass::EnsurePipeline()
{
	if( m_Device == nullptr )
	{
		return false;
	}
	if( m_FillPipeline && m_FillLayout && m_FillShader && m_FillShaderIndex >= 0
			&& renderProgManager.GetShader( m_FillShaderIndex ).Get() == m_FillShader.Get() )
	{
		return true;
	}

	const nvrhi::FormatSupport needAtlas = nvrhi::FormatSupport::Texture
										   | nvrhi::FormatSupport::ShaderSample
										   | nvrhi::FormatSupport::ShaderUavLoad
										   | nvrhi::FormatSupport::ShaderUavStore;
	if( ( m_Device->queryFormatSupport( nvrhi::Format::R16_FLOAT ) & needAtlas ) != needAtlas )
	{
		if( !m_WarnedUnsupported )
		{
			m_WarnedUnsupported = true;
			common->Warning( "LightFroxelPass: device lacks R16_FLOAT UAV load/store support; per-light froxel shadows disabled" );
		}
		return false;
	}

	if( m_FillShaderIndex < 0 )
	{
		const idList<shaderMacro_t> noMacros;
		m_FillShaderIndex = renderProgManager.FindShader( "builtin/volumetrics/light_froxel_fill", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT );
		if( m_FillShaderIndex < 0 )
		{
			return false;
		}
	}

	nvrhi::ShaderHandle curShader = renderProgManager.GetShader( m_FillShaderIndex );
	if( !curShader )
	{
		return false;
	}
	m_FillShader = curShader;

	if( !m_FillLayout )
	{
		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::Compute;
		layoutDesc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 2 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 4 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 5 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 6 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 7 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 8 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 9 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 10 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 11 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 )
		};
		m_FillLayout = m_Device->createBindingLayout( layoutDesc );
		if( !m_FillLayout )
		{
			return false;
		}
	}

	nvrhi::ComputePipelineDesc pipeDesc;
	pipeDesc.bindingLayouts = { m_FillLayout };
	pipeDesc.CS = m_FillShader;
	m_FillPipeline = R_CreateComputePipelineTimed( m_Device, pipeDesc );
	if( !m_FillPipeline )
	{
		return false;
	}

	m_FillSet = nullptr;
	memset( m_FillSetKey, 0, sizeof( m_FillSetKey ) );
	return true;
}

bool LightFroxelPass::EnsureResources( nvrhi::ICommandList* commandList )
{
	if( m_Device == nullptr )
	{
		return false;
	}
	if( !m_Atlas )
	{
		nvrhi::TextureDesc atlasDesc;
		atlasDesc.dimension = nvrhi::TextureDimension::Texture3D;
		atlasDesc.width = LF_ATLAS_DIM;
		atlasDesc.height = LF_ATLAS_DIM;
		atlasDesc.depth = LF_ATLAS_SLICES;
		atlasDesc.mipLevels = 1;
		atlasDesc.format = nvrhi::Format::R16_FLOAT;
		atlasDesc.isUAV = true;
		atlasDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		atlasDesc.keepInitialState = true;
		atlasDesc.debugName = "LightFroxel/Atlas";
		m_Atlas = m_Device->createTexture( atlasDesc );
		if( !m_Atlas )
		{
			return false;
		}
		commandList->clearTextureFloat( m_Atlas, nvrhi::AllSubresources, nvrhi::Color( 1.0f ) );
	}

	if( !m_RowsBuffer )
	{
		nvrhi::BufferDesc d;
		d.byteSize = LF_MAX_ROWS * sizeof( lightFroxelRow_t );
		d.structStride = 16;
		d.debugName = "LightFroxel/Rows";
		d.initialState = nvrhi::ResourceStates::ShaderResource;
		d.keepInitialState = true;
		m_RowsBuffer = m_Device->createBuffer( d );
		if( !m_RowsBuffer )
		{
			return false;
		}
	}

	if( !m_FillExtraBuffer )
	{
		nvrhi::BufferDesc d;
		d.byteSize = LF_MAX_ROWS * 4 * sizeof( idVec4 );
		d.structStride = 16;
		d.debugName = "LightFroxel/FillExtra";
		d.initialState = nvrhi::ResourceStates::ShaderResource;
		d.keepInitialState = true;
		m_FillExtraBuffer = m_Device->createBuffer( d );
		if( !m_FillExtraBuffer )
		{
			return false;
		}
	}

	if( !m_TileWorkBuffer )
	{
		nvrhi::BufferDesc d;
		d.byteSize = LF_MAX_WORK_GROUPS * sizeof( uint32 ) * 4;
		d.structStride = 16;
		d.debugName = "LightFroxel/TileWork";
		d.initialState = nvrhi::ResourceStates::ShaderResource;
		d.keepInitialState = true;
		m_TileWorkBuffer = m_Device->createBuffer( d );
		if( !m_TileWorkBuffer )
		{
			return false;
		}
	}

	if( !m_V4MediaBuffer )
	{
		nvrhi::BufferDesc d;
		d.byteSize = FOG_MEDIA_MAX * sizeof( fogMedium_t );
		d.structStride = sizeof( fogMedium_t );
		d.debugName = "LightFroxel/V4Media";
		d.initialState = nvrhi::ResourceStates::ShaderResource;
		d.keepInitialState = true;
		m_V4MediaBuffer = m_Device->createBuffer( d );
		if( !m_V4MediaBuffer )
		{
			return false;
		}
	}

	if( !m_ConstantBuffer )
	{
		nvrhi::BufferDesc d;
		d.byteSize = sizeof( lightFroxelFillCB_t );
		d.debugName = "LightFroxel/Constants";
		d.isConstantBuffer = true;
		d.isVolatile = true;
		d.maxVersions = 16;
		m_ConstantBuffer = m_Device->createBuffer( d );
		if( !m_ConstantBuffer )
		{
			return false;
		}
	}

	if( !m_DummyVolBuf )
	{
		auto makeDummyBuf = [this]( const char* name, uint64 size, uint32 stride ) -> nvrhi::BufferHandle
		{
			nvrhi::BufferDesc bd;
			bd.byteSize = size;
			bd.structStride = stride;
			bd.debugName = name;
			bd.initialState = nvrhi::ResourceStates::ShaderResource;
			bd.keepInitialState = true;
			return m_Device->createBuffer( bd );
		};
		m_DummyVolBuf = makeDummyBuf( "LightFroxel/DummyVol", sizeof( mediaGpuVolume_t ), sizeof( mediaGpuVolume_t ) );
		m_DummyLayerBuf = makeDummyBuf( "LightFroxel/DummyLayer", sizeof( mediaGpuLayer_t ), sizeof( mediaGpuLayer_t ) );
		m_DummyElemBuf = makeDummyBuf( "LightFroxel/DummyElem", sizeof( mediaGpuElement_t ), sizeof( mediaGpuElement_t ) );
		m_DummyLookBuf = makeDummyBuf( "LightFroxel/DummyLook", sizeof( idVec4 ), sizeof( idVec4 ) );
		m_DummySwirlBuf = makeDummyBuf( "LightFroxel/DummySwirl", sizeof( swirlEddy_t ), sizeof( swirlEddy_t ) );
		m_DummyStirMetaBuf = makeDummyBuf( "LightFroxel/DummyStirMeta", 16, 16 );

		nvrhi::TextureDesc td;
		td.dimension = nvrhi::TextureDimension::Texture2DArray;
		td.width = 1;
		td.height = 1;
		td.arraySize = 1;
		td.mipLevels = 1;
		td.format = nvrhi::Format::RG16_FLOAT;
		td.initialState = nvrhi::ResourceStates::ShaderResource;
		td.keepInitialState = true;
		td.debugName = "LightFroxel/DummyStirTex";
		m_DummyStirTex = m_Device->createTexture( td );

		if( !m_DummyVolBuf || !m_DummyLayerBuf || !m_DummyElemBuf || !m_DummyLookBuf
				|| !m_DummySwirlBuf || !m_DummyStirMetaBuf || !m_DummyStirTex )
		{
			return false;
		}
		static const byte zeros[256] = {};
		commandList->writeBuffer( m_DummyVolBuf, zeros, sizeof( mediaGpuVolume_t ) );
		commandList->writeBuffer( m_DummyLayerBuf, zeros, sizeof( mediaGpuLayer_t ) );
		commandList->writeBuffer( m_DummyElemBuf, zeros, sizeof( mediaGpuElement_t ) );
		commandList->writeBuffer( m_DummyLookBuf, zeros, sizeof( idVec4 ) );
		commandList->writeBuffer( m_DummySwirlBuf, zeros, sizeof( swirlEddy_t ) );
		commandList->writeBuffer( m_DummyStirMetaBuf, zeros, 16 );
		commandList->writeTexture( m_DummyStirTex, 0, 0, zeros, 4 );
	}

	return true;
}

void LightFroxelPass::ClearGridCells()
{
	memset( m_GridUsed, 0, sizeof( m_GridUsed ) );
}

void LightFroxelPass::MarkGridCells( int cx, int cy, int cw, int ch, bool occupied )
{
	for( int y = cy; y < cy + ch && y < LF_GRID_CELLS; y++ )
	{
		for( int x = cx; x < cx + cw && x < LF_GRID_CELLS; x++ )
		{
			m_GridUsed[y][x] = occupied;
		}
	}
}

bool LightFroxelPass::CellsFree( int cx, int cy, int cw, int ch ) const
{
	if( cx < 0 || cy < 0 || cx + cw > LF_GRID_CELLS || cy + ch > LF_GRID_CELLS )
	{
		return false;
	}
	for( int y = cy; y < cy + ch; y++ )
	{
		for( int x = cx; x < cx + cw; x++ )
		{
			if( m_GridUsed[y][x] )
			{
				return false;
			}
		}
	}
	return true;
}

int LightFroxelPass::AllocateTileSlot( int uniqueId, int kind, int cellsW, int cellsH, int frame )
{
	// Reuse existing persistent slot if geometry matches
	for( int i = 0; i < LF_MAX_ROWS; i++ )
	{
		if( m_Tiles[i].used && m_Tiles[i].uniqueId == uniqueId )
		{
			if( m_Tiles[i].cellsW == cellsW && m_Tiles[i].cellsH == cellsH && m_Tiles[i].kind == kind )
			{
				m_Tiles[i].lastUsedFrame = frame;
				return i;
			}
			// Shape/kind/tile-size changed: free old grid footprint cleanly
			MarkGridCells( m_Tiles[i].cellX, m_Tiles[i].cellY, m_Tiles[i].cellsW, m_Tiles[i].cellsH, false );
			memset( &m_Tiles[i], 0, sizeof( m_Tiles[i] ) );
			break;
		}
	}

	auto findFreeBlock = [&]( int cw, int ch, int& outX, int& outY ) -> bool
	{
		for( int y = 0; y <= LF_GRID_CELLS - ch; y++ )
		{
			for( int x = 0; x <= LF_GRID_CELLS - cw; x++ )
			{
				if( CellsFree( x, y, cw, ch ) )
				{
					outX = x;
					outY = y;
					return true;
				}
			}
		}
		return false;
	};

	int cellX = -1, cellY = -1;
	if( !findFreeBlock( cellsW, cellsH, cellX, cellY ) )
	{
		// Evict least-recently-used stale entries (not used this frame) until block fits
		for( int attempt = 0; attempt < LF_MAX_ROWS; attempt++ )
		{
			int lruIdx = -1;
			int lruFrame = frame;
			for( int i = 0; i < LF_MAX_ROWS; i++ )
			{
				if( m_Tiles[i].used && m_Tiles[i].lastUsedFrame < lruFrame )
				{
					lruFrame = m_Tiles[i].lastUsedFrame;
					lruIdx = i;
				}
			}
			if( lruIdx < 0 )
			{
				break;
			}
			MarkGridCells( m_Tiles[lruIdx].cellX, m_Tiles[lruIdx].cellY, m_Tiles[lruIdx].cellsW, m_Tiles[lruIdx].cellsH, false );
			memset( &m_Tiles[lruIdx], 0, sizeof( m_Tiles[lruIdx] ) );
			if( findFreeBlock( cellsW, cellsH, cellX, cellY ) )
			{
				break;
			}
		}
	}

	if( cellX < 0 )
	{
		return -1;
	}

	int slotIdx = -1;
	for( int i = 0; i < LF_MAX_ROWS; i++ )
	{
		if( !m_Tiles[i].used )
		{
			slotIdx = i;
			break;
		}
	}
	if( slotIdx < 0 )
	{
		return -1;
	}

	MarkGridCells( cellX, cellY, cellsW, cellsH, true );
	memset( &m_Tiles[slotIdx], 0, sizeof( m_Tiles[slotIdx] ) );
	m_Tiles[slotIdx].used = true;
	m_Tiles[slotIdx].uniqueId = uniqueId;
	m_Tiles[slotIdx].lastUsedFrame = frame;
	m_Tiles[slotIdx].kind = kind;
	m_Tiles[slotIdx].cellX = cellX;
	m_Tiles[slotIdx].cellY = cellY;
	m_Tiles[slotIdx].cellsW = cellsW;
	m_Tiles[slotIdx].cellsH = cellsH;
	return slotIdx;
}

int LightFroxelPass::RowForViewLight( const viewLight_t* vLight ) const
{
	if( !m_Rendered || vLight == NULL )
	{
		return 0;
	}
	for( int i = 0; i < m_ActiveRows; i++ )
	{
		if( m_RowMappings[i].vLight == vLight )
		{
			return m_RowMappings[i].row1Based;
		}
	}
	return 0;
}

void LightFroxelPass::StageProbe( nvrhi::ICommandList* commandList, const lightFroxelRow_t* rows, int numRows )
{
	const int probeCount = Min( numRows, MAX_PROBE_ROWS );
	if( probeCount <= 0 || !m_Atlas )
	{
		return;
	}
	const int stripHeight = MAX_PROBE_ROWS * PROBE_SAMPLES_PER_ROW;
	if( !m_ProbeStrip || !m_ProbeStaging )
	{
		nvrhi::TextureDesc td;
		td.dimension = nvrhi::TextureDimension::Texture3D;
		td.width = LF_ATLAS_SLICES;
		td.height = stripHeight;
		td.depth = 1;
		td.mipLevels = 1;
		td.format = nvrhi::Format::R16_FLOAT;
		td.initialState = nvrhi::ResourceStates::CopyDest;
		td.keepInitialState = true;
		td.debugName = "LightFroxel/ProbeStrip";
		m_ProbeStrip = m_Device->createTexture( td );

		td.debugName = "LightFroxel/ProbeStaging";
		m_ProbeStaging = m_Device->createStagingTexture( td, nvrhi::CpuAccessMode::Read );
		if( !m_ProbeStrip || !m_ProbeStaging )
		{
			return;
		}
	}

	m_ProbeNumRows = probeCount;
	m_ProbeStaticSkips = m_LastStaticSkips;
	m_ProbeAtlasBytes = AtlasBytes();

	for( int r = 0; r < probeCount; r++ )
	{
		const lightFroxelRow_t& row = rows[r];
		const int tileW = idMath::ClampInt( 8, 256, m_RowMappings[r].tileW );
		const int atlasX = idMath::ClampInt( 0, LF_ATLAS_DIM - tileW, m_RowMappings[r].atlasX );
		const int atlasY = idMath::ClampInt( 0, LF_ATLAS_DIM - tileW, m_RowMappings[r].atlasY );

		m_ProbeRows[r].row1Based = r + 1;
		m_ProbeRows[r].kind = idMath::Ftoi( row.meta.x + 0.5f );
		m_ProbeRows[r].tileX = atlasX;
		m_ProbeRows[r].tileY = atlasY;
		m_ProbeRows[r].tileW = tileW;

		const int sx[PROBE_SAMPLES_PER_ROW] = { atlasX + tileW / 2, atlasX + tileW / 4, atlasX + 1 };
		const int sy[PROBE_SAMPLES_PER_ROW] = { atlasY + tileW / 2, atlasY + tileW / 4, atlasY + 1 };
		for( int s = 0; s < PROBE_SAMPLES_PER_ROW; s++ )
		{
			const int dstY = r * PROBE_SAMPLES_PER_ROW + s;
			for( int z = 0; z < LF_ATLAS_SLICES; z++ )
			{
				commandList->copyTexture(
					m_ProbeStrip, nvrhi::TextureSlice().setOrigin( z, dstY, 0 ).setSize( 1, 1, 1 ),
					m_Atlas, nvrhi::TextureSlice().setOrigin( sx[s], sy[s], z ).setSize( 1, 1, 1 ) );
			}
		}
	}
	commandList->copyTexture( m_ProbeStaging, nvrhi::TextureSlice(), m_ProbeStrip, nvrhi::TextureSlice() );
	m_ProbeWait = NUM_FRAME_DATA;
	m_ProbeStaged = true;
}

void LightFroxelPass::PollProbe()
{
	if( !m_ProbeStaged || m_ProbeWait <= 0 )
	{
		return;
	}
	m_ProbeWait--;
	if( m_ProbeWait > 0 )
	{
		return;
	}
	m_ProbeStaged = false;
	if( !m_ProbeStaging || m_Device == nullptr )
	{
		return;
	}
	size_t rowPitch = 0;
	const byte* data = ( const byte* )m_Device->mapStagingTexture( m_ProbeStaging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch );
	if( data == NULL )
	{
		common->Printf( "lightFroxelProbe: staging readback failed\n" );
		return;
	}
	common->Printf( "lightFroxelProbe: activeRows=%d atlasBytes=%llu staticSkips=%d\n",
					m_ProbeNumRows, ( unsigned long long )m_ProbeAtlasBytes, m_ProbeStaticSkips );
	for( int r = 0; r < m_ProbeNumRows; r++ )
	{
		const probeRowInfo_t& info = m_ProbeRows[r];
		float center[3] = { 1.0f, 1.0f, 1.0f };
		float mid[3]    = { 1.0f, 1.0f, 1.0f };
		float edge[3]   = { 1.0f, 1.0f, 1.0f };
		const int sliceIdx[3] = { 1, 15, 31 };
		const halfFloat_t* hC = ( const halfFloat_t* )( data + ( size_t )( r * PROBE_SAMPLES_PER_ROW + 0 ) * rowPitch );
		const halfFloat_t* hM = ( const halfFloat_t* )( data + ( size_t )( r * PROBE_SAMPLES_PER_ROW + 1 ) * rowPitch );
		const halfFloat_t* hE = ( const halfFloat_t* )( data + ( size_t )( r * PROBE_SAMPLES_PER_ROW + 2 ) * rowPitch );
		for( int i = 0; i < 3; i++ )
		{
			center[i] = F16toF32( hC[sliceIdx[i]] );
			mid[i]    = F16toF32( hM[sliceIdx[i]] );
			edge[i]   = F16toF32( hE[sliceIdx[i]] );
		}
		common->Printf( "  row %d: kind=%d tile=(%d,%d %dx%d) center(z1=%.4f,z15=%.4f,z31=%.4f) mid(z15=%.4f,z31=%.4f) corner(z15=%.4f,z31=%.4f)\n",
						info.row1Based, info.kind, info.tileX, info.tileY, info.tileW, info.tileW,
						center[0], center[1], center[2], mid[1], mid[2], edge[1], edge[2] );
	}
	m_Device->unmapStagingTexture( m_ProbeStaging );
}

void LightFroxelPass::Render( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
	if( viewDef == NULL || commandList == NULL )
	{
		return;
	}
	// Never allocate or run in subviews, portal mirrors, or irradiance/envprobe bakes
	if( !viewDef->isMainView || viewDef->isSubview
			|| ( viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_PROBECAPTURE | RDF_PROBEHARMONICS ) ) != 0 )
	{
		return;
	}

	PollProbe();

	m_ActiveRows = 0;
	m_LastStaticSkips = 0;
	m_Rendered = false;
	m_RenderedView = NULL;

	if( r_lightFroxels.GetInteger() <= 0 || !r_volumetricFog.GetBool() )
	{
		ReleaseResources();
		m_IdleFrames = 0;
		if( s_LightFroxelProbeRequested )
		{
			s_LightFroxelProbeRequested = false;
			common->Printf( "lightFroxelProbe: idle (%s) activeRows=0 atlasBytes=%llu\n",
							( r_lightFroxels.GetInteger() <= 0 ) ? "r_lightFroxels 0" : "r_volumetricFog 0",
							( unsigned long long )AtlasBytes() );
		}
		return;
	}

	if( m_LastWorld != NULL && viewDef->renderWorld != m_LastWorld )
	{
		ReleaseLevelResources();
	}
	m_LastWorld = viewDef->renderWorld;

	// Collect eligible lights from the frontend snapshot (never dereferencing vLight->lightDef in backend)
	idList<lightCandidate_t>& candidates = m_Candidates;
	candidates.SetNum( 0 );
	const lightFroxelView_t* lfv = viewDef->lightFroxelView;
	if( lfv != NULL && lfv->entries != NULL )
	{
		for( int i = 0; i < lfv->numEntries; i++ )
		{
			const lightFroxelEntry_t& e = lfv->entries[i];
			const viewLight_t* vLight = e.vLight;
			if( vLight == NULL || vLight->removeFromList )
			{
				continue;
			}
			const int kind = LF_ClassifyViewLightKind( vLight );
			float score = e.heroTagged ? 1.0e6f : 0.0f;
			if( kind == LF_KIND_SUN )
			{
				score += 5.0e5f;
			}
			else
			{
				const float distSq = Max( vLight->globalLightOrigin.LengthSqr(), 1.0f );
				score += 1.0e5f / distSq;
			}
			lightCandidate_t cand;
			cand.vLight = vLight;
			cand.uniqueId = e.uniqueId;
			cand.kind = kind;
			cand.score = score;
			candidates.Append( cand );
		}
	}
	const int numCandidates = candidates.Num();

	if( numCandidates == 0 )
	{
		backEnd.lightFroxelRows = backEnd.lightFroxelDummyRows.Get();
		backEnd.lightFroxelAtlas = backEnd.lightFroxelDummyAtlas.Get();
		if( s_LightFroxelProbeRequested )
		{
			s_LightFroxelProbeRequested = false;
			common->Printf( "lightFroxelProbe: idle (no eligible lights with active media) activeRows=0 atlasBytes=%llu\n", ( unsigned long long )AtlasBytes() );
		}
		if( m_Atlas != nullptr || m_RowsBuffer != nullptr )
		{
			static const int LF_IDLE_RELEASE_FRAMES = 600;
			m_IdleFrames++;
			if( m_IdleFrames >= LF_IDLE_RELEASE_FRAMES )
			{
				ReleaseResources();
			}
		}
		else
		{
			m_IdleFrames = 0;
		}
		return;
	}

	m_IdleFrames = 0;
	if( numCandidates > 1 )
	{
		qsort( candidates.Ptr(), numCandidates, sizeof( lightCandidate_t ), LF_CompareCandidates );
	}

	const int maxLights = idMath::ClampInt( 1, LF_MAX_ROWS, r_lightFroxelsMaxLights.GetInteger() );
	const int tileBase = LF_SnapTileSize( r_lightFroxelTileSize.GetInteger() );
	if( m_LastTileSize != 0 && m_LastTileSize != tileBase )
	{
		memset( m_Tiles, 0, sizeof( m_Tiles ) );
		ClearGridCells();
	}
	m_LastTileSize = tileBase;

	if( !EnsurePipeline() || !EnsureResources( commandList ) )
	{
		ReleaseResources();
		return;
	}

	// Ensure Track M volumes, layers, elements, swirl eddies, and stir tiles are uploaded once for this view
	const bool fogMediaOn = R_VolumetricFogMediaEnabled();
	FroxelMediaLayers* fogLayers = ( backEnd.volumetricFogPass != NULL ) ? &backEnd.volumetricFogPass->GetMediaLayers() : NULL;
	const int viewVolCount = fogMediaOn ? FroxelMediaLayers::ViewVolumes( viewDef, true ) : 0;
	if( fogLayers != NULL && viewVolCount > 0 )
	{
		fogLayers->UploadMediaDataForView( commandList, viewDef );
	}

	// Reuse the view's frontend-built V4 media list (built once in R_LightFroxelPrepareView); read media control CVars once
	const fogMediaList_t* v4List = ( fogMediaOn && viewDef->fogMediaList != NULL ) ? viewDef->fogMediaList : NULL;
	const int v4Count = ( v4List != NULL ) ? v4List->count : 0;
	const bool v4BoxValid = ( v4List != NULL ) && v4List->boxValid;
	const int v4FallbackStamp = ( v4List != NULL ) ? v4List->fallbackStamp : 0;

	const idCVar* cutTolVar = cvarSystem->Find( "r_volumetricMediaCutTolerance" );
	const idCVar* detailVar = cvarSystem->Find( "r_volumetricMediaDetail" );
	const idCVar* topHeldVar = cvarSystem->Find( "r_fieldFogNoiseHeld" );
	const float tolScale = ( cutTolVar != NULL ) ? idMath::ClampFloat( 0.25f, 64.0f, cutTolVar->GetFloat() ) : 8.0f;
	const float detailFlag = ( detailVar != NULL && detailVar->GetBool() ) ? 1.0f : 0.0f;
	const float topHeldFlag = ( topHeldVar == NULL || topHeldVar->GetBool() ) ? 1.0f : 0.0f;
	const float cutHeightFlag = r_fieldFogCutHeight.GetBool() ? 1.0f : 0.0f;

	const float globalSigmaT = LF_GetGlobalSigmaT();
	const int viewTimeMs = viewDef->renderView.time[0];
	const bool timeAdvancing = !m_HasLastViewTime || ( viewTimeMs != m_LastViewTimeMs );
	m_LastViewTimeMs = viewTimeMs;
	m_HasLastViewTime = true;

	uint64 mediaHash = 14695981039346656037ULL;
	mediaHash = LF_HashBytes( mediaHash, &globalSigmaT, sizeof( globalSigmaT ) );
	mediaHash = LF_HashBytes( mediaHash, &tolScale, sizeof( tolScale ) );
	mediaHash = LF_HashBytes( mediaHash, &detailFlag, sizeof( detailFlag ) );
	mediaHash = LF_HashBytes( mediaHash, &topHeldFlag, sizeof( topHeldFlag ) );
	mediaHash = LF_HashBytes( mediaHash, &cutHeightFlag, sizeof( cutHeightFlag ) );
	mediaHash = LF_HashBytes( mediaHash, &v4Count, sizeof( v4Count ) );
	mediaHash = LF_HashBytes( mediaHash, &v4BoxValid, sizeof( v4BoxValid ) );
	if( v4BoxValid )
	{
		mediaHash = LF_HashBytes( mediaHash, &v4List->boxMins, sizeof( v4List->boxMins ) );
		mediaHash = LF_HashBytes( mediaHash, &v4List->boxMaxs, sizeof( v4List->boxMaxs ) );
	}
	mediaHash = LF_HashBytes( mediaHash, &v4FallbackStamp, sizeof( v4FallbackStamp ) );
	for( int i = 0; i < v4Count; i++ )
	{
		const fogMedium_t& m = v4List->media[i];
		const int shapeType = idMath::Ftoi( m.shape.x + 0.5f );
		mediaHash = LF_HashBytes( mediaHash, &m.sigma, sizeof( m.sigma ) );
		mediaHash = LF_HashBytes( mediaHash, &shapeType, sizeof( shapeType ) );
		if( shapeType == FOG_SHAPE_HEIGHT )
		{
			const int64 worldHeightQ = ( int64 )llround( ( ( double )m.shape.y + viewDef->renderOrigin.z ) * 16.0 );
			mediaHash = LF_HashBytes( mediaHash, &worldHeightQ, sizeof( worldHeightQ ) );
			mediaHash = LF_HashBytes( mediaHash, &m.shape.z, 2 * sizeof( float ) );
		}
		else
		{
			mediaHash = LF_HashBytes( mediaHash, &m.shape.y, 3 * sizeof( float ) );
		}
		if( shapeType == FOG_SHAPE_ALL )
		{
			const double origin[3] = { viewDef->renderOrigin.x, viewDef->renderOrigin.y, viewDef->renderOrigin.z };
			const double noise[3] = { m.noiseOffset.x, m.noiseOffset.y, m.noiseOffset.z };
			int64 dustQ[3];
			for( int k = 0; k < 3; k++ )
			{
				double wrapped = fmod( noise[k] - origin[k], 1024.0 );
				if( wrapped < 0.0 )
				{
					wrapped += 1024.0;
				}
				dustQ[k] = ( int64 )llround( wrapped * 16.0 ) & 16383LL;
			}
			mediaHash = LF_HashBytes( mediaHash, dustQ, sizeof( dustQ ) );
			mediaHash = LF_HashBytes( mediaHash, &m.noiseOffset.w, sizeof( m.noiseOffset.w ) );
		}
		else
		{
			mediaHash = LF_HashBytes( mediaHash, &m.noiseOffset, sizeof( m.noiseOffset ) );
		}
		mediaHash = LF_HashBytes( mediaHash, m.slot, sizeof( m.slot ) );
		// Convert sphere & frame planes to world space (quantized to 1/16 unit) so camera motion does not hash-miss stationary V4 media
		int64 worldSphereQ[3] = { 0, 0, 0 };
		if( m.sphere.w > 0.0f )
		{
			worldSphereQ[0] = ( int64 )llround( ( ( double )m.sphere.x + viewDef->renderOrigin.x ) * 16.0 );
			worldSphereQ[1] = ( int64 )llround( ( ( double )m.sphere.y + viewDef->renderOrigin.y ) * 16.0 );
			worldSphereQ[2] = ( int64 )llround( ( ( double )m.sphere.z + viewDef->renderOrigin.z ) * 16.0 );
		}
		mediaHash = LF_HashBytes( mediaHash, worldSphereQ, sizeof( worldSphereQ ) );
		mediaHash = LF_HashBytes( mediaHash, &m.sphere.w, sizeof( m.sphere.w ) );
		int64 worldFrameWQ[3] = { 0, 0, 0 };
		for( int row = 0; row < 3; row++ )
		{
			const idVec4& f = m.frame[row];
			mediaHash = LF_HashBytes( mediaHash, &f.x, 3 * sizeof( float ) );
			if( shapeType == FOG_SHAPE_ALL || shapeType == FOG_SHAPE_HEIGHT )
			{
				worldFrameWQ[row] = ( int64 )llround( ( double )f.w * 16.0 );
			}
			else
			{
				const double ww = ( double )f.w - ( ( double )f.x * viewDef->renderOrigin.x + ( double )f.y * viewDef->renderOrigin.y + ( double )f.z * viewDef->renderOrigin.z );
				worldFrameWQ[row] = ( int64 )llround( ww * 16.0 );
			}
		}
		mediaHash = LF_HashBytes( mediaHash, worldFrameWQ, sizeof( worldFrameWQ ) );
	}
	const mediaView_t* mv = ( fogLayers != NULL && viewVolCount > 0 ) ? viewDef->mediaView : NULL;
	const int numMediaVolumes = ( mv != NULL && fogLayers->VolumesBuffer() != NULL ) ? Min( viewVolCount, MAX_MEDIA_VIEW_VOLUMES + 1 ) : 0;
	if( numMediaVolumes > 0 )
	{
		mediaHash = LF_HashBytes( mediaHash, &mv->numVolumes, sizeof( mv->numVolumes ) );
		mediaHash = LF_HashBytes( mediaHash, &mv->blanket, sizeof( mv->blanket ) );
		if( mv->layers != NULL && mv->numLayers > 0 )
		{
			for( int l = 0; l < mv->numLayers; l++ )
			{
				mediaHash = LF_HashBytes( mediaHash, &mv->layers[l].info.w, sizeof( mv->layers[l].info.w ) );
			}
		}
		if( mv->ids != NULL )
		{
			mediaHash = LF_HashBytes( mediaHash, mv->ids, numMediaVolumes * sizeof( int ) );
		}
		if( mv->stamps != NULL )
		{
			mediaHash = LF_HashBytes( mediaHash, mv->stamps, numMediaVolumes * sizeof( int ) );
		}
		const int eddies = fogLayers->ActiveSwirlCount();
		const int stirs = fogLayers->ActiveStirCount();
		const int stirClear = fogLayers->StirClearSerial();
		mediaHash = LF_HashBytes( mediaHash, &eddies, sizeof( eddies ) );
		mediaHash = LF_HashBytes( mediaHash, &stirs, sizeof( stirs ) );
		mediaHash = LF_HashBytes( mediaHash, &stirClear, sizeof( stirClear ) );
		if( timeAdvancing && ( eddies > 0 || fogLayers->StirStepped() || mv->numFieldEvents > 0 ) )
		{
			mediaHash = LF_HashBytes( mediaHash, &viewTimeMs, sizeof( viewTimeMs ) );
		}
	}

	const bool globalMediaChanged = ( mediaHash != m_LastGlobalMediaHash );
	m_LastGlobalMediaHash = mediaHash;

	lightFroxelRow_t cpuRows[LF_MAX_ROWS];
	idVec4 cpuExtra[LF_MAX_ROWS * 4];
	uint32 cpuWork[LF_MAX_WORK_GROUPS * 4];
	bool rowNeedsWork[LF_MAX_ROWS];
	memset( cpuRows, 0, sizeof( cpuRows ) );
	memset( cpuExtra, 0, sizeof( cpuExtra ) );
	memset( rowNeedsWork, 0, sizeof( rowNeedsWork ) );

	int rowCount = 0;
	const float steadyAlpha = idMath::ClampFloat( 0.05f, 1.0f, r_lightFroxelAlpha.GetFloat() );
	const float sunHalfRange = idMath::ClampFloat( 256.0f, 8192.0f, r_lightFroxelSunRange.GetFloat() );
	const float sunBoxWidth = 2.0f * sunHalfRange;
	const float sunBoxDepth = 2.0f * sunHalfRange;
	const idVec3d camWorld( viewDef->renderView.vieworg[0], viewDef->renderView.vieworg[1], viewDef->renderView.vieworg[2] );
	const idBounds zeroOneCube( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 1.0f, 1.0f, 1.0f ) );

	for( int ci = 0; ci < numCandidates && rowCount < maxLights; ci++ )
	{
		const viewLight_t* vLight = candidates[ci].vLight;
		const int kind = candidates[ci].kind;
		const int uniqueId = candidates[ci].uniqueId;

		int tileW = tileBase;
		if( kind == LF_KIND_SUN )
		{
			tileW = Max( tileBase, 128 );
		}
		const int cellsPerSide = tileW / LF_CELL_SIZE;
		int cellsW = ( kind == LF_KIND_POINT ) ? ( cellsPerSide * 2 ) : cellsPerSide;
		int cellsH = cellsPerSide;

		int slotIdx = AllocateTileSlot( uniqueId, kind, cellsW, cellsH, tr.frameCount );
		if( slotIdx < 0 && kind == LF_KIND_SUN && tileW > tileBase )
		{
			// Fallback to base tile size if atlas is tight
			tileW = tileBase;
			cellsW = tileW / LF_CELL_SIZE;
			cellsH = cellsW;
			slotIdx = AllocateTileSlot( uniqueId, kind, cellsW, cellsH, tr.frameCount );
		}
		if( slotIdx < 0 )
		{
			continue;
		}

		tileSlot_t& slot = m_Tiles[slotIdx];
		const int atlasTileX = slot.cellX * LF_CELL_SIZE;
		const int atlasTileY = slot.cellY * LF_CELL_SIZE;
		const float invDim = 1.0f / ( float )LF_ATLAS_DIM;
		const float invTileW = 1.0f / ( float )tileW;
		const float tileU0 = ( float )atlasTileX * invDim;
		const float tileV0 = ( float )atlasTileY * invDim;
		const float tileSpan = ( float )tileW * invDim;

		lightFroxelRow_t& row = cpuRows[rowCount];
		idVec4* extra = &cpuExtra[rowCount * 4];

		const idVec3d worldOrigin = idVec3d( vLight->globalLightOrigin ) + viewDef->renderOrigin;
		idVec3 lightCenterNow = vLight->lightCenter;
		float rangeNow = 0.0f;
		int64 sunGridNow[3] = { 0, 0, 0 };
		const uint64 geomHash = ( kind == LF_KIND_SUN ) ? 0ULL : LF_ComputeLightGeomHash( kind, vLight );
		bool moved = false;

		if( slot.convergedFrames == 0 )
		{
			moved = true;
		}
		else if( geomHash != slot.lastGeomHash )
		{
			moved = true;
		}
		else if( kind == LF_KIND_SUN )
		{
			if( ( lightCenterNow - slot.lastLightCenter ).LengthSqr() > 1e-6f || idMath::Fabs( sunHalfRange - slot.lastSunHalfRange ) > 0.1f )
			{
				moved = true;
			}
		}
		else
		{
			if( ( worldOrigin - slot.lastWorldOrigin ).ToVec3().LengthSqr() > 1e-4f )
			{
				moved = true;
			}
		}

		if( kind == LF_KIND_SPOT_PROJ )
		{
			row.projX.Set( vLight->baseLightProject[0][0], vLight->baseLightProject[0][1], vLight->baseLightProject[0][2], vLight->baseLightProject[0][3] );
			row.projY.Set( vLight->baseLightProject[1][0], vLight->baseLightProject[1][1], vLight->baseLightProject[1][2], vLight->baseLightProject[1][3] );
			row.projQ.Set( vLight->baseLightProject[3][0], vLight->baseLightProject[3][1], vLight->baseLightProject[3][2], vLight->baseLightProject[3][3] );

			// Copy inverseBaseLightProject rows for GPU ray reconstruction
			for( int r = 0; r < 4; r++ )
			{
				extra[r].Set(
					vLight->inverseBaseLightProject[r][0],
					vLight->inverseBaseLightProject[r][1],
					vLight->inverseBaseLightProject[r][2],
					vLight->inverseBaseLightProject[r][3] );
			}

			float minQ = 1.0e30f;
			float maxQ = 1.0f;
			for( int corner = 0; corner < 8; corner++ )
			{
				const idVec3 c( ( corner & 1 ) ? 1.0f : 0.0f, ( corner & 2 ) ? 1.0f : 0.0f, ( corner & 4 ) ? 1.0f : 0.0f );
				idVec4 p4;
				vLight->inverseBaseLightProject.TransformPoint( c, p4 );
				const float invW = ( idMath::Fabs( p4.w ) > 1e-6f ) ? ( 1.0f / p4.w ) : 1.0f;
				const idVec3 pRel = p4.ToVec3() * invW;
				const float q = row.projQ.ToVec3() * pRel + row.projQ.w;
				if( ( corner & 4 ) == 0 )
				{
					minQ = Min( minQ, q );
				}
				else
				{
					maxQ = Max( maxQ, q );
				}
			}
			const float nearZ = Max( minQ, 1.0f );
			const float farZ = Max( maxQ, nearZ + 16.0f );
			const float knee = Max( ( farZ - nearZ ) * 0.1f, 8.0f );
			const float logDenom = idMath::Log( 1.0f + ( farZ - nearZ ) / knee );
			rangeNow = farZ;
			if( idMath::Fabs( rangeNow - slot.lastRange ) > 0.25f )
			{
				moved = true;
			}

			row.originNear.Set( vLight->globalLightOrigin.x, vLight->globalLightOrigin.y, vLight->globalLightOrigin.z, nearZ );
			row.rangeWarp.Set( farZ, 1.0f / Max( logDenom, 1e-5f ), knee, invTileW );
			row.aux.Set( 0.0f, 0.0f, 0.0f, 1.0f / ( float )LF_ATLAS_SLICES );
		}
		else if( kind == LF_KIND_SPOT_EMITTER )
		{
			idVec3 ax0 = vLight->lightProject[0].Normal();
			const float ax0Len = Max( ax0.Normalize(), 1e-6f );
			idVec3 ax1 = vLight->lightProject[1].Normal();
			ax1.Normalize();
			idVec3 ax2 = vLight->lightProject[3].Normal();
			ax2.Normalize();
			const float range = Max( 0.5f / ax0Len, 16.0f );
			const float cotH = Max( vLight->emitter->parms[0].z, 1e-4f );
			const float cotV = Max( vLight->emitter->parms[0].w, 1e-4f );
			const float tanH = 1.0f / cotH;
			const float tanV = 1.0f / cotV;

			row.projX.Set( ax1.x * 0.5f * cotH, ax1.y * 0.5f * cotH, ax1.z * 0.5f * cotH, 0.0f );
			row.projY.Set( ax2.x * 0.5f * cotV, ax2.y * 0.5f * cotV, ax2.z * 0.5f * cotV, 0.0f );
			row.projQ.Set( ax0.x, ax0.y, ax0.z, 0.0f );

			extra[0].Set( ax0.x, ax0.y, ax0.z, 0.0f );
			extra[1].Set( ax1.x * tanH, ax1.y * tanH, ax1.z * tanH, 0.0f );
			extra[2].Set( ax2.x * tanV, ax2.y * tanV, ax2.z * tanV, 0.0f );
			extra[3].Zero();

			const float nearZ = Max( Min( 8.0f, range * 0.05f ), 1.0f );
			const float farZ = Max( range, nearZ + 16.0f );
			const float knee = Max( ( farZ - nearZ ) * 0.1f, 8.0f );
			const float logDenom = idMath::Log( 1.0f + ( farZ - nearZ ) / knee );
			rangeNow = farZ;
			if( idMath::Fabs( rangeNow - slot.lastRange ) > 0.25f )
			{
				moved = true;
			}

			row.originNear.Set( vLight->globalLightOrigin.x, vLight->globalLightOrigin.y, vLight->globalLightOrigin.z, nearZ );
			row.rangeWarp.Set( farZ, 1.0f / Max( logDenom, 1e-5f ), knee, invTileW );
			row.aux.Set( 0.0f, 0.0f, 0.0f, 1.0f / ( float )LF_ATLAS_SLICES );
		}
		else if( kind == LF_KIND_POINT )
		{
			idBounds relBounds;
			idRenderMatrix::ProjectedBounds( relBounds, vLight->inverseBaseLightProject, zeroOneCube, false );
			float radius = 16.0f;
			for( int corner = 0; corner < 8; corner++ )
			{
				const idVec3 p(
					relBounds[ ( corner & 1 ) ? 1 : 0 ].x,
					relBounds[ ( corner & 2 ) ? 1 : 0 ].y,
					relBounds[ ( corner & 4 ) ? 1 : 0 ].z );
				radius = Max( radius, ( p - vLight->globalLightOrigin ).Length() );
			}
			const float nearZ = Max( Min( 8.0f, radius * 0.05f ), 1.0f );
			const float farZ = Max( radius, nearZ + 16.0f );
			const float knee = Max( ( farZ - nearZ ) * 0.1f, 16.0f );
			const float logDenom = idMath::Log( 1.0f + ( farZ - nearZ ) / knee );
			rangeNow = farZ;
			if( idMath::Fabs( rangeNow - slot.lastRange ) > 0.25f )
			{
				moved = true;
			}

			row.originNear.Set( vLight->globalLightOrigin.x, vLight->globalLightOrigin.y, vLight->globalLightOrigin.z, nearZ );
			row.rangeWarp.Set( farZ, 1.0f / Max( logDenom, 1e-5f ), knee, invTileW );
			row.aux.Set( ( float )tileW * invDim, 0.0f, 0.0f, 1.0f / ( float )LF_ATLAS_SLICES );
		}
		else // LF_KIND_SUN
		{
			idVec3 sunDir = vLight->lightCenter;
			if( sunDir.Normalize() == 0.0f )
			{
				sunDir.Set( 0.0f, 0.0f, 1.0f );
			}
			idVec3 sunRight, sunUp;
			LF_ComputeSunBasis( sunDir, sunRight, sunUp );

			const double texelStep = ( double )sunBoxWidth / ( double )tileW;
			const double sliceStep = ( double )sunBoxDepth / ( double )( LF_ATLAS_SLICES - 1 );
			const double dotR = camWorld.x * sunRight.x + camWorld.y * sunRight.y + camWorld.z * sunRight.z;
			const double dotU = camWorld.x * sunUp.x + camWorld.y * sunUp.y + camWorld.z * sunUp.z;
			const double dotD = camWorld.x * sunDir.x + camWorld.y * sunDir.y + camWorld.z * sunDir.z;

			sunGridNow[0] = ( int64 )floor( dotR / texelStep + 0.5 );
			sunGridNow[1] = ( int64 )floor( dotU / texelStep + 0.5 );
			sunGridNow[2] = ( int64 )floor( dotD / sliceStep + 0.5 );

			if( sunGridNow[0] != slot.lastSunGrid[0] || sunGridNow[1] != slot.lastSunGrid[1] || sunGridNow[2] != slot.lastSunGrid[2] )
			{
				moved = true;
			}

			const double snapR = ( double )sunGridNow[0] * texelStep;
			const double snapU = ( double )sunGridNow[1] * texelStep;
			const double snapD = ( double )sunGridNow[2] * sliceStep;
			const idVec3d boxTopWorld(
				sunRight.x * snapR + sunUp.x * snapU + sunDir.x * ( snapD + ( double )sunHalfRange ),
				sunRight.y * snapR + sunUp.y * snapU + sunDir.y * ( snapD + ( double )sunHalfRange ),
				sunRight.z * snapR + sunUp.z * snapU + sunDir.z * ( snapD + ( double )sunHalfRange ) );
			const idVec3 boxTopRel(
				( float )( boxTopWorld.x - viewDef->renderOrigin.x ),
				( float )( boxTopWorld.y - viewDef->renderOrigin.y ),
				( float )( boxTopWorld.z - viewDef->renderOrigin.z ) );

			row.projX.Set( sunRight.x / sunBoxWidth, sunRight.y / sunBoxWidth, sunRight.z / sunBoxWidth, 0.0f );
			row.projY.Set( sunUp.x / sunBoxWidth, sunUp.y / sunBoxWidth, sunUp.z / sunBoxWidth, 0.0f );
			row.projQ.Set( -sunDir.x, -sunDir.y, -sunDir.z, 0.0f );
			row.originNear.Set( boxTopRel.x, boxTopRel.y, boxTopRel.z, 0.0f );
			row.rangeWarp.Set( sunBoxDepth, 1.0f / sunBoxDepth, 1.0f, invTileW );
			row.aux.Set( 0.0f, sunBoxDepth, 0.0f, 1.0f / ( float )LF_ATLAS_SLICES );

			extra[0].Set( sunRight.x * sunBoxWidth, sunRight.y * sunBoxWidth, sunRight.z * sunBoxWidth, ( float )texelStep );
			extra[1].Set( sunUp.x * sunBoxWidth, sunUp.y * sunBoxWidth, sunUp.z * sunBoxWidth, 0.0f );
			extra[2].Set( -sunDir.x, -sunDir.y, -sunDir.z, sunBoxDepth );
			extra[3].Zero();
		}

		row.atlasRect.Set( tileU0, tileV0, tileSpan, tileSpan );

		const bool mediaChanged = ( slot.convergedFrames == 0 ) || globalMediaChanged || ( slot.lastMediaHash != mediaHash );
		const bool rowDirty = moved || mediaChanged;
		uint32 rowFlags = 0u;
		float alpha = 1.0f;
		const bool wasConverging = ( slot.convergedFrames < 12 );
		if( rowDirty )
		{
			slot.convergedFrames = 1;
			rowFlags = LFR_DIRTY;
			alpha = 1.0f;
			rowNeedsWork[rowCount] = true;
		}
		else
		{
			rowFlags = LFR_TEMPORAL_VALID;
			alpha = steadyAlpha;
			if( wasConverging )
			{
				rowNeedsWork[rowCount] = true;
			}
			slot.convergedFrames = Min( slot.convergedFrames + 1, 1000 );
		}
		if( timeAdvancing && ( rowDirty || wasConverging ) )
		{
			row.aux.z = ( float )( ( tr.frameCount & 63 ) + 1 ) * ( 1.0f / 64.0f );
		}

		slot.lastWorldOrigin = worldOrigin;
		slot.lastLightCenter = lightCenterNow;
		slot.lastRange = rangeNow;
		slot.lastSunGrid[0] = sunGridNow[0];
		slot.lastSunGrid[1] = sunGridNow[1];
		slot.lastSunGrid[2] = sunGridNow[2];
		slot.lastSunHalfRange = sunHalfRange;
		slot.lastMediaHash = mediaHash;
		slot.lastGeomHash = geomHash;

		row.meta.Set( ( float )kind, ( float )rowFlags, alpha, ( float )tileW );

		m_RowMappings[rowCount].vLight = vLight;
		m_RowMappings[rowCount].row1Based = rowCount + 1;
		m_RowMappings[rowCount].slotIdx = slotIdx;
		m_RowMappings[rowCount].atlasX = atlasTileX;
		m_RowMappings[rowCount].atlasY = atlasTileY;
		m_RowMappings[rowCount].tileW = tileW;

		// Stamp into CPU recordLights BEFORE R_BuildShadowRows uploads recordLightsBuffer
		if( viewDef->recordLights != NULL && vLight->recordNumber >= 0 && vLight->recordNumber < viewDef->numRecordLights )
		{
			recordLight_t& rec = viewDef->recordLights[ vLight->recordNumber ];
			rec.flags |= RLF_LIGHTFROXEL;
			rec.ids.w = ( float )( rowCount + 1 );
		}

		rowCount++;
	}

	if( rowCount == 0 )
	{
		if( s_LightFroxelProbeRequested )
		{
			s_LightFroxelProbeRequested = false;
			common->Printf( "lightFroxelProbe: idle (no eligible lights allocated) activeRows=0 atlasBytes=%llu\n", ( unsigned long long )AtlasBytes() );
		}
		backEnd.lightFroxelRows = backEnd.lightFroxelDummyRows.Get();
		backEnd.lightFroxelAtlas = backEnd.lightFroxelDummyAtlas.Get();
		return;
	}

	// Single in-place UAV atlas: dispatch only rows that are dirty or still converging; static rows skip individually
	int numWorkGroups = 0;
	int staticSkips = 0;
	for( int r = 0; r < rowCount; r++ )
	{
		if( !rowNeedsWork[r] )
		{
			staticSkips++;
			continue;
		}
		const lightFroxelRow_t& row = cpuRows[r];
		const int kind = idMath::Ftoi( row.meta.x + 0.5f );
		const int tileW = m_RowMappings[r].tileW;
		const int groupsPerSide = ( tileW + 7 ) / 8;
		const int hemis = ( kind == LF_KIND_POINT ) ? 2 : 1;
		const uint32 atlasOriginX = ( uint32 )idMath::ClampInt( 0, LF_ATLAS_DIM - tileW, m_RowMappings[r].atlasX );
		const uint32 atlasOriginY = ( uint32 )idMath::ClampInt( 0, LF_ATLAS_DIM - tileW, m_RowMappings[r].atlasY );
		const uint32 packedAtlas = ( atlasOriginX << 16u ) | atlasOriginY;

		for( int h = 0; h < hemis; h++ )
		{
			for( int gy = 0; gy < groupsPerSide; gy++ )
			{
				for( int gx = 0; gx < groupsPerSide; gx++ )
				{
					if( numWorkGroups >= LF_MAX_WORK_GROUPS )
					{
						break;
					}
					const uint32 base = ( uint32 )numWorkGroups * 4u;
					cpuWork[base + 0] = ( uint32 )r;
					cpuWork[base + 1] = ( ( uint32 )( gx * 8 ) << 16u ) | ( uint32 )( gy * 8 );
					cpuWork[base + 2] = packedAtlas;
					cpuWork[base + 3] = ( uint32 )h;
					numWorkGroups++;
				}
			}
		}
	}
	m_LastStaticSkips = staticSkips;

	const size_t rowsBytes = ( size_t )rowCount * sizeof( lightFroxelRow_t );
	if( !m_RowsUploaded || m_UploadedRowCount != rowCount || memcmp( cpuRows, m_LastUploadedRows, rowsBytes ) != 0 )
	{
		commandList->writeBuffer( m_RowsBuffer, cpuRows, rowsBytes );
		memcpy( m_LastUploadedRows, cpuRows, rowsBytes );
		m_UploadedRowCount = rowCount;
		m_RowsUploaded = true;
	}

	if( numWorkGroups > 0 )
	{
		commandList->writeBuffer( m_FillExtraBuffer, cpuExtra, rowCount * 4 * sizeof( idVec4 ) );
		commandList->writeBuffer( m_TileWorkBuffer, cpuWork, numWorkGroups * 4 * sizeof( uint32 ) );
		if( v4Count > 0 )
		{
			commandList->writeBuffer( m_V4MediaBuffer, v4List->media, ( size_t )v4Count * sizeof( fogMedium_t ) );
		}

		const bool hasBlanket = ( mv != NULL && mv->blanket >= 0 );

		lightFroxelFillCB_t cb;
		cb.parms0.Set( ( float )numMediaVolumes, hasBlanket ? ( float )( mv->blanket + 1 ) : 0.0f,
					   ( float )v4Count, ( fogLayers != NULL ) ? ( float )fogLayers->ActiveSwirlCount() : 0.0f );
		cb.parms1.Set( ( fogLayers != NULL ) ? ( float )fogLayers->ActiveStirCount() : 0.0f,
					   globalSigmaT, 1.0f / 1024.0f, FroxelMediaLayers::MAX_FOOTPRINT );
		cb.parms2.Set( hasBlanket ? mv->blanketPlan.x : 0.0f, hasBlanket ? mv->blanketPlan.y : 0.0f, tolScale, detailFlag );
		cb.parms3.Set( topHeldFlag, cutHeightFlag, 0.12f, 0.025f );
		cb.parms4.Set( ( float )numWorkGroups, 0.0f, 0.0f, 0.0f );
		commandList->writeBuffer( m_ConstantBuffer, &cb, sizeof( cb ) );

		nvrhi::IBuffer* volBuf = ( numMediaVolumes > 0 && fogLayers->VolumesBuffer() != NULL ) ? fogLayers->VolumesBuffer() : m_DummyVolBuf.Get();
		nvrhi::IBuffer* layerBuf = ( numMediaVolumes > 0 && fogLayers->LayersBuffer() != NULL ) ? fogLayers->LayersBuffer() : m_DummyLayerBuf.Get();
		nvrhi::IBuffer* elemBuf = ( numMediaVolumes > 0 && fogLayers->ElementsBuffer() != NULL ) ? fogLayers->ElementsBuffer() : m_DummyElemBuf.Get();
		nvrhi::IBuffer* lookBuf = ( numMediaVolumes > 0 && fogLayers->LayerLookBuffer() != NULL ) ? fogLayers->LayerLookBuffer() : m_DummyLookBuf.Get();
		nvrhi::IBuffer* swirlBuf = ( fogLayers != NULL && fogLayers->SwirlEddiesBuffer() != NULL ) ? fogLayers->SwirlEddiesBuffer() : m_DummySwirlBuf.Get();
		nvrhi::ITexture* stirTex = ( fogLayers != NULL && fogLayers->StirTilesTexture() != NULL ) ? fogLayers->StirTilesTexture() : m_DummyStirTex.Get();
		nvrhi::IBuffer* stirMetaBuf = ( fogLayers != NULL && fogLayers->StirTileMetaBuffer() != NULL ) ? fogLayers->StirTileMetaBuffer() : m_DummyStirMetaBuf.Get();

		nvrhi::IResource* key[9] =
		{
			m_Atlas.Get(),
			volBuf, layerBuf, elemBuf, lookBuf,
			swirlBuf, stirTex, stirMetaBuf, m_V4MediaBuffer.Get()
		};
		if( !m_FillSet || memcmp( key, m_FillSetKey, sizeof( key ) ) != 0 )
		{
			nvrhi::BindingSetDesc setDesc;
			setDesc.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 0, m_ConstantBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, m_RowsBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, m_FillExtraBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 2, m_TileWorkBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 4, volBuf ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 5, layerBuf ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 6, elemBuf ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 7, lookBuf ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 8, swirlBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 9, stirTex ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 10, stirMetaBuf ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, m_V4MediaBuffer ),
				nvrhi::BindingSetItem::Texture_UAV( 0, m_Atlas )
			};
			m_FillSet = m_Device->createBindingSet( setDesc, m_FillLayout );
			memcpy( m_FillSetKey, key, sizeof( key ) );
		}

		if( m_FillSet )
		{
			OPTICK_GPU_EVENT( "LightFroxels" );
			renderLog.OpenMainBlock( MRB_LIGHT_FROXELS );
			renderLog.OpenBlock( "LightFroxels" );

			nvrhi::ComputeState state;
			state.pipeline = m_FillPipeline;
			state.bindings = { m_FillSet };
			commandList->setComputeState( state );
			commandList->dispatch( ( uint32 )numWorkGroups, 1, 1 );

			renderLog.CloseBlock();
			renderLog.CloseMainBlock();
			backEnd.ResetGraphicsStateCache();
		}
		else
		{
			for( int r = 0; r < rowCount; r++ )
			{
				if( rowNeedsWork[r] )
				{
					m_Tiles[ m_RowMappings[r].slotIdx ].convergedFrames = 0;
				}
			}
		}
	}

	m_ActiveRows = rowCount;
	m_Rendered = true;
	m_RenderedView = viewDef;

	backEnd.lightFroxelRows = m_RowsBuffer.Get();
	backEnd.lightFroxelAtlas = m_Atlas.Get();

	if( s_LightFroxelProbeRequested && m_ProbeWait == 0 )
	{
		s_LightFroxelProbeRequested = false;
		StageProbe( commandList, cpuRows, rowCount );
	}

	if( r_lightFroxelsDebug.GetInteger() > 0 )
	{
		common->Printf( "LightFroxels: frame=%d rows=%d workGroups=%d staticSkips=%d slot=0 atlasBytes=%llu\n",
						tr.frameCount, rowCount, numWorkGroups, m_LastStaticSkips, ( unsigned long long )AtlasBytes() );
	}
}
