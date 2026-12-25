/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2022 Robert Beckebans
Copyright (C) 2016-2017 Dustin Land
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

#include "../RenderCommon.h"
#include "../RenderBackend.h"
#include "../Passes/LightFroxelPass.h"			// TRACK L ( WP-L1 )
#include "../Passes/PprPass.h"				// WP-PPR0..2 ( Wave 3C )
#include "../Passes/AvboitPass.h"			// WP-R8 ( Wave 4D )
#include "../Passes/SsrRtPass.h"			// WP-RTSSR

#include "nvrhi/utils.h"
#include <sys/DeviceManager.h>
#include "RenderBackend_NVRHI_local.h"

namespace
{
	ID_INLINE idImage* R_SafeBindImg( idImage* img, idImage* semanticFallback )
	{
		if( img != nullptr && img->GetTextureID() != nullptr )
		{
			return img;
		}
		if( semanticFallback != nullptr && semanticFallback->GetTextureID() != nullptr )
		{
			return semanticFallback;
		}
		return globalImages->blackImage;
	}

	ID_INLINE nvrhi::ITexture* R_SafeBindTex( idImage* img, idImage* semanticFallback )
	{
		idImage* resolved = R_SafeBindImg( img, semanticFallback );
		return ( resolved != nullptr ) ? ( nvrhi::ITexture* )resolved->GetTextureID() : nullptr;
	}

	ID_INLINE nvrhi::ITexture* R_SafeBindCubeTex( idImage* img, idImage* semanticFallback )
	{
		auto asCube = []( idImage* candidate ) -> nvrhi::ITexture*
		{
			if( candidate == nullptr )
			{
				return nullptr;
			}
			nvrhi::ITexture* tex = ( nvrhi::ITexture* )candidate->GetTextureID();
			if( tex == nullptr || tex->getDesc().dimension != nvrhi::TextureDimension::TextureCube )
			{
				return nullptr;
			}
			return tex;
		};
		if( nvrhi::ITexture* tex = asCube( img ) )
		{
			return tex;
		}
		if( nvrhi::ITexture* tex = asCube( semanticFallback ) )
		{
			return tex;
		}
		if( nvrhi::ITexture* tex = asCube( globalImages->defaultUACRadianceCube ) )
		{
			return tex;
		}
		if( nvrhi::ITexture* tex = asCube( globalImages->defaultUACIrradianceCube ) )
		{
			return tex;
		}
		return ( globalImages->blackImage != nullptr ) ? ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID() : nullptr;
	}

	ID_INLINE nvrhi::ISampler* R_SafeBindSampler( idImage* img, idImage* semanticFallback, SamplerCache& samplerCache )
	{
		idImage* resolved = R_SafeBindImg( img, semanticFallback );
		return ( resolved != nullptr ) ? ( nvrhi::ISampler* )resolved->GetSampler( samplerCache ) : nullptr;
	}
}

bool idRenderBackend::CanFastUpdateMaterialSet1( int type ) const
{
	switch( type )
	{
		case BINDING_LAYOUT_FORWARD:
		case BINDING_LAYOUT_FORWARD_SKINNED:
		case BINDING_LAYOUT_FORWARD_SSR:
		case BINDING_LAYOUT_FORWARD_SSR_SKINNED:
		case BINDING_LAYOUT_FORWARD_SSS:
		case BINDING_LAYOUT_FORWARD_SSS_SKINNED:
		case BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR:
		case BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR_SKINNED:
		case BINDING_LAYOUT_FORWARD_DUAL:
		case BINDING_LAYOUT_FORWARD_FLOW:
		case BINDING_LAYOUT_AMBIENT_LIGHTING_IBL:
		case BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED:
		case BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR:
		case BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED:
		case BINDING_LAYOUT_DRAW_INTERACTION:
		case BINDING_LAYOUT_DRAW_INTERACTION_FOG:
		case BINDING_LAYOUT_DRAW_INTERACTION_SKINNED:
		case BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG:
		case BINDING_LAYOUT_DRAW_INTERACTION_SM:
		case BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED:
		case BINDING_LAYOUT_INTERACTION_SM_FOG:
		case BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG:
		case BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL:
		case BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED:
		case BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG:
		case BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG:
		case BINDING_LAYOUT_INTERACTION_SM_SSS:
		case BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED:
		case BINDING_LAYOUT_INTERACTION_SM_SSS_FOG:
		case BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG:
			return true;
		default:
			return false;
	}
}

void idRenderBackend::UpdateMaterialBindingSet1( int type )
{
	auto& set1 = pendingBindingSetDescs[type][1].bindings;
	set1[0].resourceHandle = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
	set1[1].resourceHandle = R_SafeBindTex( GetImageAt( 1 ), globalImages->defaultRmaoImage );
	set1[2].resourceHandle = R_SafeBindTex( GetImageAt( 2 ), globalImages->whiteImage );
}

void idRenderBackend::GetCurrentBindingLayout( int type )
{
	if( type < 0 || type >= NUM_BINDING_LAYOUTS )
	{
		common->FatalError( "Invalid binding set %d\n", type );
	}

	// F9: bind the entire joint buffer once per buffer handle; per-draw vec4 base offset
	// is supplied through RENDERPARM_JOINT_OFFSET instead of per-offset BindingSets.
	const nvrhi::BufferRange jointBufferRange = nvrhi::EntireBuffer;
	auto& desc = pendingBindingSetDescs[type];

	if( desc.Num() == 0 )
	{
		desc.SetNum( nvrhi::c_MaxBindingLayouts );
	}

	nvrhi::IBuffer* paramCb = renderProgManager.ConstantBuffer();
	auto range = nvrhi::EntireBuffer;

	auto uniformsBindingSetItem = nvrhi::BindingSetItem::ConstantBuffer( 0, paramCb, range );
	if( renderProgManager.layoutTypeAttributes[type].pcEnabled )
	{
		uniformsBindingSetItem = nvrhi::BindingSetItem::PushConstants( 0, renderProgManager.layoutTypeAttributes[type].rpBufSize );
	}
	// WP-RR7 Stage 2 (R-11 / RR-D3): Set 9 / Set 11 view/light-frequency volatile CB at b3 in Set 0
	nvrhi::IBuffer* viewParamCb = renderProgManager.ViewConstantBuffer( type );
	auto viewUniformsBindingSetItem = nvrhi::BindingSetItem::ConstantBuffer( RP_VIEWPARMS_SLOT, viewParamCb, range );

	// WP-RR11: active world-splat atlas handles (always non-null, falling back to 1x1x1 / 32B dummies at 0 splats)
	nvrhi::ITexture* splatAtlasTex = ( worldSplatAtlasTex != nullptr ) ? worldSplatAtlasTex : worldSplatDummyAtlas.Get();
	nvrhi::IBuffer* splatTableBuf = ( worldSplatTileTableBuf != nullptr ) ? worldSplatTileTableBuf : worldSplatDummyTable.Get();
	nvrhi::ITexture* splatDetailTex = ( globalImages->worldSplatDetailImage != nullptr && globalImages->worldSplatDetailImage->IsLoaded() )
									  ? ( nvrhi::ITexture* )globalImages->worldSplatDetailImage->GetTextureID()
									  : ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
	nvrhi::ISampler* splatWrapSampler = R_UsePixelatedLook() ? commonPasses.m_PointWrapSampler.Get() : commonPasses.m_AnisotropicWrapSampler.Get();

	// WP-RR7 (R-13): O(1) switch jump table across all binding layouts
	switch( type )
	{
	// ---- TRACK K ( WP-K5 ): an SSR twin's sets are its base's ( built by the base's branch below, item for item ) with the
	// resolved reflections appended to set 2, as its layout appends t26 ( RenderProgs.cpp ). Only tagged draws in a view that
	// traces bind a twin ( DrawSingleInteraction ), and the pass exists there ----
	case BINDING_LAYOUT_FORWARD_SSR:
	case BINDING_LAYOUT_FORWARD_SSR_SKINNED:
	case BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR:
	case BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED:
	{
		const int baseType = ( type == BINDING_LAYOUT_FORWARD_SSR ) ? BINDING_LAYOUT_FORWARD :
							 ( type == BINDING_LAYOUT_FORWARD_SSR_SKINNED ) ? BINDING_LAYOUT_FORWARD_SKINNED :
							 ( type == BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR ) ? BINDING_LAYOUT_AMBIENT_LIGHTING_IBL : BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED;
		GetCurrentBindingLayout( baseType );
		const auto& baseDesc = pendingBindingSetDescs[baseType];
		auto& ssrDesc = pendingBindingSetDescs[type];
		const bool hasFroxelRes = ( type == BINDING_LAYOUT_FORWARD_SSR || type == BINDING_LAYOUT_FORWARD_SSR_SKINNED );
		for( int i = 0; i < baseDesc.Num(); i++ )
		{
			CopyBindingSetDescInPlace( ssrDesc[i], baseDesc[i], ( i == 2 ) ? ( hasFroxelRes ? 2 : 1 ) : 0 );
		}
		const size_t baseSet2Count = baseDesc[2].bindings.size();
		nvrhi::ITexture* resolved = ( ssrPass != NULL ) ? ssrPass->GetResolved() : NULL;
		if( resolved == NULL )
		{
			resolved = ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
		}
		ssrDesc[2].bindings[baseSet2Count] = nvrhi::BindingSetItem::Texture_SRV( 26, resolved );
		if( hasFroxelRes )
		{
			nvrhi::ITexture* froxelRes = ( volumetricFogPass != NULL && volumetricFogPass->GetResolved() != NULL ) ? volumetricFogPass->GetResolved() : froxelDummyVolume.Get();
			ssrDesc[2].bindings[baseSet2Count + 1] = nvrhi::BindingSetItem::Texture_SRV( 36, froxelRes );
		}
		return;
	}
	// ---- TRACK K end ----
	// Unified Source-caliber + 3D volumetric glass (Sets 0,2,3,4 copied from FORWARD_SSR[_SKINNED]; Set 1 holds 10 glass/scene SRVs)
	case BINDING_LAYOUT_GLASS_PBR:
	case BINDING_LAYOUT_GLASS_PBR_SKINNED:
	{
		const bool skinned = ( type == BINDING_LAYOUT_GLASS_PBR_SKINNED );
		const int baseType = skinned ? BINDING_LAYOUT_FORWARD_SSR_SKINNED : BINDING_LAYOUT_FORWARD_SSR;
		GetCurrentBindingLayout( baseType );
		const auto& baseDesc = pendingBindingSetDescs[baseType];
		auto& glassDesc = pendingBindingSetDescs[type];
		for( int i = 0; i < baseDesc.Num(); i++ )
		{
			if( i != 1 )
			{
				CopyBindingSetDescInPlace( glassDesc[i], baseDesc[i], 0 );
			}
		}

		nvrhi::ITexture* blackTex = ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
		nvrhi::ITexture* whiteTex = ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		nvrhi::ITexture* flatNormTex = ( nvrhi::ITexture* )globalImages->flatNormalMap->GetTextureID();
		// A-m5: never fall back to a 2D image for a TextureCube slot; validate TextureCube dimension on every candidate.
		auto ResolveCubeTex = []( idImage* img ) -> nvrhi::ITexture*
		{
			if( img == nullptr || !img->IsLoaded() || img->GetCubeFiles() == CF_2D )
			{
				return nullptr;
			}
			nvrhi::ITexture* tex = ( nvrhi::ITexture* )img->GetTextureID();
			if( tex == nullptr || tex->getDesc().dimension != nvrhi::TextureDimension::TextureCube )
			{
				return nullptr;
			}
			return tex;
		};
		nvrhi::ITexture* defaultCubeTex = ResolveCubeTex( globalImages->defaultUACRadianceCube );
		if( defaultCubeTex == nullptr )
		{
			defaultCubeTex = ResolveCubeTex( globalImages->defaultUACIrradianceCube );
		}
		if( defaultCubeTex == nullptr )
		{
			defaultCubeTex = ResolveCubeTex( GetImageAt( 8 ) ); // INTERACTION_TEXUNIT_SPECULAR_CUBE1
		}
		if( defaultCubeTex == nullptr )
		{
			defaultCubeTex = ResolveCubeTex( GetImageAt( 7 ) ); // INTERACTION_TEXUNIT_AMBIENT_CUBE1
		}
		if( defaultCubeTex == nullptr && baseDesc[2].bindings.size() > 3 )
		{
			nvrhi::ITexture* set2Cube = static_cast<nvrhi::ITexture*>( baseDesc[2].bindings[3].resourceHandle );
			if( set2Cube != nullptr && set2Cube->getDesc().dimension == nvrhi::TextureDimension::TextureCube )
			{
				defaultCubeTex = set2Cube;
			}
		}

		idImage* img0 = GetImageAt( 0 );
		idImage* img1 = GetImageAt( 1 );
		idImage* img2 = GetImageAt( 2 );
		idImage* img16 = GetImageAt( 16 );
		idImage* img17 = GetImageAt( 17 );

		nvrhi::ITexture* normTex = ( img0 != nullptr && img0->IsLoaded() ) ? ( nvrhi::ITexture* )img0->GetTextureID() : flatNormTex;
		nvrhi::ITexture* maskTex = ( img1 != nullptr && img1->IsLoaded() ) ? ( nvrhi::ITexture* )img1->GetTextureID() : blackTex;
		nvrhi::ITexture* dirtTex = ( img2 != nullptr && img2->IsLoaded() ) ? ( nvrhi::ITexture* )img2->GetTextureID() : whiteTex;
		nvrhi::ITexture* vtxMaskTex = ( img16 != nullptr && img16->IsLoaded() ) ? ( nvrhi::ITexture* )img16->GetTextureID() : whiteTex;
		nvrhi::ITexture* sceneTex = ( refractSceneTex != nullptr ) ? refractSceneTex : blackTex;
		const bool hasHiZ = ( globalImages->hierarchicalZbufferImage != nullptr && globalImages->hierarchicalZbufferImage->IsLoaded() );
		nvrhi::ITexture* hiZTex = hasHiZ ? ( nvrhi::ITexture* )globalImages->hierarchicalZbufferImage->GetTextureID() : blackTex;
		nvrhi::ITexture* frostTex = ( refractFrostTex != nullptr ) ? refractFrostTex : sceneTex;
		nvrhi::ITexture* ssrColTex = ( ssrPass != NULL && ssrPass->GetColor() != NULL ) ? ssrPass->GetColor() : blackTex;
		nvrhi::ITexture* cubeTex = ResolveCubeTex( img17 );
		if( cubeTex == nullptr )
		{
			cubeTex = defaultCubeTex;
		}
		nvrhi::ITexture* avboitTex = ( avboitPass != NULL ) ? avboitPass->GetTransmittanceOrDummy() : froxelDummyVolume.Get();

		const nvrhi::BindingSetItem hiZItem = hasHiZ
											  ? nvrhi::BindingSetItem::Texture_SRV( 31, hiZTex, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) )
											  : nvrhi::BindingSetItem::Texture_SRV( 31, blackTex );

		if( glassDesc[1].bindings.empty() )
		{
			glassDesc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, normTex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, maskTex ),
				nvrhi::BindingSetItem::Texture_SRV( 2, dirtTex ),
				nvrhi::BindingSetItem::Texture_SRV( 27, vtxMaskTex ),
				nvrhi::BindingSetItem::Texture_SRV( 30, sceneTex ),
				hiZItem,
				nvrhi::BindingSetItem::Texture_SRV( 32, frostTex ),
				nvrhi::BindingSetItem::Texture_SRV( 33, ssrColTex ),
				nvrhi::BindingSetItem::Texture_SRV( 34, cubeTex ),
				nvrhi::BindingSetItem::Texture_SRV( 35, avboitTex )
			};
		}
		else
		{
			auto& b = glassDesc[1].bindings;
			b[0].resourceHandle = normTex;
			b[1].resourceHandle = maskTex;
			b[2].resourceHandle = dirtTex;
			b[3].resourceHandle = vtxMaskTex;
			b[4].resourceHandle = sceneTex;
			b[5] = hiZItem;
			b[6].resourceHandle = frostTex;
			b[7].resourceHandle = ssrColTex;
			b[8].resourceHandle = cubeTex;
			b[9].resourceHandle = avboitTex;
		}
		return;
	}
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): Forward+ SSS layout (+t27 StructuredBuffer<sssProfile_t> in Set 2) ----
	case BINDING_LAYOUT_FORWARD_SSS:
	case BINDING_LAYOUT_FORWARD_SSS_SKINNED:
	{
		const int baseType = ( type == BINDING_LAYOUT_FORWARD_SSS ) ? BINDING_LAYOUT_FORWARD : BINDING_LAYOUT_FORWARD_SKINNED;
		GetCurrentBindingLayout( baseType );
		const auto& baseDesc = pendingBindingSetDescs[baseType];
		auto& sssDesc = pendingBindingSetDescs[type];
		for( int i = 0; i < baseDesc.Num(); i++ )
		{
			CopyBindingSetDescInPlace( sssDesc[i], baseDesc[i], ( i == 2 ) ? 1 : 0 );
		}
		sssDesc[2].bindings[baseDesc[2].bindings.size()] = nvrhi::BindingSetItem::StructuredBuffer_SRV( 27, GetSssProfileBuffer() );
		return;
	}
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- WP-PPR2 ( Wave 3C ): translucent planar PPR forward layout extends BINDING_LAYOUT_FORWARD[_SKINNED] set 2 with t26, t33, t34, t35 ----
	case BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR:
	case BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR_SKINNED:
	{
		const int baseType = ( type == BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR ) ? BINDING_LAYOUT_FORWARD : BINDING_LAYOUT_FORWARD_SKINNED;
		GetCurrentBindingLayout( baseType );
		const auto& baseDesc = pendingBindingSetDescs[baseType];
		auto& pprDesc = pendingBindingSetDescs[type];
		for( int i = 0; i < baseDesc.Num(); i++ )
		{
			CopyBindingSetDescInPlace( pprDesc[i], baseDesc[i], ( i == 2 ) ? 5 : 0 );
		}
		const size_t baseSet2Count = baseDesc[2].bindings.size();
		nvrhi::ITexture* hiZ = ( globalImages->hierarchicalZbufferImage != NULL ) ? globalImages->hierarchicalZbufferImage->GetTextureHandle().Get() : NULL;
		if( hiZ == NULL )
		{
			hiZ = ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
		}
		nvrhi::ITexture* sceneCol = pprCapturedSceneColor;
		if( sceneCol == NULL )
		{
			sceneCol = ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
		}
		nvrhi::IBuffer* transAtlas = ( pprPass != NULL ) ? pprPass->GetTransAtlas() : NULL;
		nvrhi::IBuffer* transData = ( pprPass != NULL ) ? pprPass->GetTransDataBuffer() : NULL;
		if( transAtlas == NULL || transData == NULL )
		{
			common->FatalError( "BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR bound without allocated _pprTransAtlas / _pprTransData" );
		}
		nvrhi::ITexture* froxelRes = ( volumetricFogPass != NULL && volumetricFogPass->GetResolved() != NULL ) ? volumetricFogPass->GetResolved() : froxelDummyVolume.Get();
		pprDesc[2].bindings[baseSet2Count + 0] = nvrhi::BindingSetItem::Texture_SRV( 26, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) );
		pprDesc[2].bindings[baseSet2Count + 1] = nvrhi::BindingSetItem::RawBuffer_SRV( 33, transAtlas );
		pprDesc[2].bindings[baseSet2Count + 2] = nvrhi::BindingSetItem::Texture_SRV( 34, sceneCol );
		pprDesc[2].bindings[baseSet2Count + 3] = nvrhi::BindingSetItem::StructuredBuffer_SRV( 35, transData );
		pprDesc[2].bindings[baseSet2Count + 4] = nvrhi::BindingSetItem::Texture_SRV( 36, froxelRes );
		return;
	}
	// ---- END WP-PPR2 ----

	// ---- WP-DL0 ( Wave 3D ): One-Pass Dual-Layer PBR G-buffer & Forward layouts (+t30..t32 in Set 1) ----
	case BINDING_LAYOUT_GBUFFER_DUAL:
	{
		GetCurrentBindingLayout( BINDING_LAYOUT_SSR_GBUFFER );
		const auto& baseDesc = pendingBindingSetDescs[BINDING_LAYOUT_SSR_GBUFFER];
		auto& dualDesc = pendingBindingSetDescs[type];
		CopyBindingSetDescInPlace( dualDesc[0], baseDesc[0] );
		CopyBindingSetDescInPlace( dualDesc[2], baseDesc[2] );
		CopyBindingSetDescInPlace( dualDesc[3], baseDesc[3] );
		nvrhi::ITexture* bumpATex = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* specATex = R_SafeBindTex( GetImageAt( 1 ), globalImages->defaultRmaoImage );
		nvrhi::ITexture* diffATex = R_SafeBindTex( GetImageAt( 2 ), globalImages->whiteImage );
		nvrhi::ITexture* bumpBTex = R_SafeBindTex( GetImageAt( 16 ), globalImages->flatNormalMap );
		nvrhi::ITexture* specBTex = R_SafeBindTex( GetImageAt( 17 ), globalImages->defaultRmaoImage );
		nvrhi::ITexture* diffBTex = R_SafeBindTex( GetImageAt( 18 ), globalImages->whiteImage );
		if( dualDesc[1].bindings.empty() )
		{
			dualDesc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, bumpATex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, specATex ),
				nvrhi::BindingSetItem::Texture_SRV( 2, diffATex ),
				nvrhi::BindingSetItem::Texture_SRV( 30, bumpBTex ),
				nvrhi::BindingSetItem::Texture_SRV( 31, specBTex ),
				nvrhi::BindingSetItem::Texture_SRV( 32, diffBTex )
			};
		}
		else
		{
			dualDesc[1].bindings[0].resourceHandle = bumpATex;
			dualDesc[1].bindings[1].resourceHandle = specATex;
			dualDesc[1].bindings[2].resourceHandle = diffATex;
			dualDesc[1].bindings[3].resourceHandle = bumpBTex;
			dualDesc[1].bindings[4].resourceHandle = specBTex;
			dualDesc[1].bindings[5].resourceHandle = diffBTex;
		}
		return;
	}
	case BINDING_LAYOUT_FORWARD_DUAL:
	{
		GetCurrentBindingLayout( BINDING_LAYOUT_FORWARD_SSR );
		const auto& baseDesc = pendingBindingSetDescs[BINDING_LAYOUT_FORWARD_SSR];
		auto& dualDesc = pendingBindingSetDescs[type];
		for( int i = 0; i < baseDesc.Num(); i++ )
		{
			CopyBindingSetDescInPlace( dualDesc[i], baseDesc[i], ( i == 1 ) ? 3 : 0 );
		}
		const size_t baseSet1Count = baseDesc[1].bindings.size();
		dualDesc[1].bindings[baseSet1Count + 0] = nvrhi::BindingSetItem::Texture_SRV( 30, R_SafeBindTex( GetImageAt( 16 ), globalImages->flatNormalMap ) );
		dualDesc[1].bindings[baseSet1Count + 1] = nvrhi::BindingSetItem::Texture_SRV( 31, R_SafeBindTex( GetImageAt( 17 ), globalImages->defaultRmaoImage ) );
		dualDesc[1].bindings[baseSet1Count + 2] = nvrhi::BindingSetItem::Texture_SRV( 32, R_SafeBindTex( GetImageAt( 18 ), globalImages->whiteImage ) );
		return;
	}
	// ---- END WP-DL0 ----

	// ---- WP-RR10: Opaque FlowMap G-buffer & Forward+ layouts (+t30..t32 flowMap, flowNoise, sludgeMap in Set 1) ----
	case BINDING_LAYOUT_GBUFFER_FLOW:
	{
		GetCurrentBindingLayout( BINDING_LAYOUT_SSR_GBUFFER );
		const auto& baseDesc = pendingBindingSetDescs[BINDING_LAYOUT_SSR_GBUFFER];
		auto& flowDesc = pendingBindingSetDescs[type];
		CopyBindingSetDescInPlace( flowDesc[0], baseDesc[0] );
		CopyBindingSetDescInPlace( flowDesc[2], baseDesc[2] );
		CopyBindingSetDescInPlace( flowDesc[3], baseDesc[3] );
		nvrhi::ITexture* bumpATex = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* specATex = R_SafeBindTex( GetImageAt( 1 ), globalImages->defaultRmaoImage );
		nvrhi::ITexture* diffATex = R_SafeBindTex( GetImageAt( 2 ), globalImages->whiteImage );
		nvrhi::ITexture* flowTex = R_SafeBindTex( GetImageAt( 16 ), globalImages->flatNormalMap );
		nvrhi::ITexture* noiseTex = R_SafeBindTex( GetImageAt( 17 ), globalImages->blueNoiseImage256 );
		nvrhi::ITexture* sludgeTex = R_SafeBindTex( GetImageAt( 18 ), globalImages->blackImage );
		if( flowDesc[1].bindings.empty() )
		{
			flowDesc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, bumpATex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, specATex ),
				nvrhi::BindingSetItem::Texture_SRV( 2, diffATex ),
				nvrhi::BindingSetItem::Texture_SRV( 30, flowTex ),
				nvrhi::BindingSetItem::Texture_SRV( 31, noiseTex ),
				nvrhi::BindingSetItem::Texture_SRV( 32, sludgeTex )
			};
		}
		else
		{
			flowDesc[1].bindings[0].resourceHandle = bumpATex;
			flowDesc[1].bindings[1].resourceHandle = specATex;
			flowDesc[1].bindings[2].resourceHandle = diffATex;
			flowDesc[1].bindings[3].resourceHandle = flowTex;
			flowDesc[1].bindings[4].resourceHandle = noiseTex;
			flowDesc[1].bindings[5].resourceHandle = sludgeTex;
		}
		return;
	}
	case BINDING_LAYOUT_FORWARD_FLOW:
	{
		GetCurrentBindingLayout( BINDING_LAYOUT_FORWARD_SSR );
		const auto& baseDesc = pendingBindingSetDescs[BINDING_LAYOUT_FORWARD_SSR];
		auto& flowDesc = pendingBindingSetDescs[type];
		for( int i = 0; i < baseDesc.Num(); i++ )
		{
			CopyBindingSetDescInPlace( flowDesc[i], baseDesc[i], ( i == 1 ) ? 3 : 0 );
		}
		const size_t baseSet1Count = baseDesc[1].bindings.size();
		flowDesc[1].bindings[baseSet1Count + 0] = nvrhi::BindingSetItem::Texture_SRV( 30, R_SafeBindTex( GetImageAt( 16 ), globalImages->flatNormalMap ) );
		flowDesc[1].bindings[baseSet1Count + 1] = nvrhi::BindingSetItem::Texture_SRV( 31, R_SafeBindTex( GetImageAt( 17 ), globalImages->blueNoiseImage256 ) );
		flowDesc[1].bindings[baseSet1Count + 2] = nvrhi::BindingSetItem::Texture_SRV( 32, R_SafeBindTex( GetImageAt( 18 ), globalImages->blackImage ) );
		return;
	}
	// ---- END WP-RR10 ----

	// ---- TRACK L ( WP-L1 ): interactionSM light froxel twins (+t8/t9 in set 2, +s4 LinearClamp in set 3) ----
	case BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL:
	case BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED:
	case BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG:
	case BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG:
	{
		const int baseType = ( type == BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) ? BINDING_LAYOUT_DRAW_INTERACTION_SM :
							 ( type == BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) ? BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED :
							 ( type == BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG ) ? BINDING_LAYOUT_INTERACTION_SM_FOG :
							 BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG;
		GetCurrentBindingLayout( baseType );
		const auto& baseDesc = pendingBindingSetDescs[baseType];
		auto& lfDesc = pendingBindingSetDescs[type];
		for( int i = 0; i < baseDesc.Num(); i++ )
		{
			CopyBindingSetDescInPlace( lfDesc[i], baseDesc[i], ( i == 2 ) ? 2 : ( ( i == 3 ) ? 1 : 0 ) );
		}
		nvrhi::IBuffer* rowsBuf = ( lightFroxelRows != NULL ) ? lightFroxelRows : lightFroxelDummyRows.Get();
		nvrhi::ITexture* atlasTex = ( lightFroxelAtlas != NULL ) ? lightFroxelAtlas : lightFroxelDummyAtlas.Get();
		const size_t baseSet2Count = baseDesc[2].bindings.size();
		lfDesc[2].bindings[baseSet2Count + 0] = nvrhi::BindingSetItem::StructuredBuffer_SRV( 8, rowsBuf );
		lfDesc[2].bindings[baseSet2Count + 1] = nvrhi::BindingSetItem::Texture_SRV( 9, atlasTex );
		lfDesc[3].bindings[baseDesc[3].bindings.size()] = nvrhi::BindingSetItem::Sampler( 4, commonPasses.m_LinearClampSampler );
		return;
	}
	// ---- TRACK L end ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): interactionSM SSS layouts (+t27 StructuredBuffer<sssProfile_t> in Set 2) ----
	case BINDING_LAYOUT_INTERACTION_SM_SSS:
	case BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED:
	case BINDING_LAYOUT_INTERACTION_SM_SSS_FOG:
	case BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG:
	{
		const int lfBaseType = ( type == BINDING_LAYOUT_INTERACTION_SM_SSS ) ? BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL :
							   ( type == BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED ) ? BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED :
							   ( type == BINDING_LAYOUT_INTERACTION_SM_SSS_FOG ) ? BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG :
							   BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG;
		GetCurrentBindingLayout( lfBaseType );
		const auto& baseDesc = pendingBindingSetDescs[lfBaseType];
		auto& sssDesc = pendingBindingSetDescs[type];
		for( int i = 0; i < baseDesc.Num(); i++ )
		{
			CopyBindingSetDescInPlace( sssDesc[i], baseDesc[i], ( i == 2 ) ? 1 : 0 );
		}
		sssDesc[2].bindings[baseDesc[2].bindings.size()] = nvrhi::BindingSetItem::StructuredBuffer_SRV( 27, GetSssProfileBuffer() );
		return;
	}
	// ---- END WP-SSS0/1 + WP-J14 ----

	// ---- WP-J15 & WP-J25 ( Wave 4C ): unified refractive / frosted / hero-mirror layouts ----
	case BINDING_LAYOUT_REFRACT:
	case BINDING_LAYOUT_REFRACT_SKINNED:
	case BINDING_LAYOUT_REFRACT_FOG:
	case BINDING_LAYOUT_REFRACT_SKINNED_FOG:
	{
		const bool skinned = ( type == BINDING_LAYOUT_REFRACT_SKINNED || type == BINDING_LAYOUT_REFRACT_SKINNED_FOG );
		const bool fog = ( type == BINDING_LAYOUT_REFRACT_FOG || type == BINDING_LAYOUT_REFRACT_SKINNED_FOG );
		if( skinned )
		{
			if( desc[0].bindings.empty() )
			{
				desc[0].bindings =
				{
					uniformsBindingSetItem,
					viewUniformsBindingSetItem,
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
				};
			}
			else
			{
				desc[0].bindings[0] = uniformsBindingSetItem;
				desc[0].bindings[1] = viewUniformsBindingSetItem;
				desc[0].bindings[2].resourceHandle = currentJointBuffer;
				desc[0].bindings[2].range = jointBufferRange;
			}
		}
		else
		{
			if( desc[0].bindings.empty() )
			{
				desc[0].bindings = { uniformsBindingSetItem, viewUniformsBindingSetItem };
			}
			else
			{
				desc[0].bindings[0] = uniformsBindingSetItem;
				desc[0].bindings[1] = viewUniformsBindingSetItem;
			}
		}

		nvrhi::ITexture* blackTex = ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
		nvrhi::ITexture* sceneTex = ( refractSceneTex != nullptr ) ? refractSceneTex : blackTex;
		idImage* bumpImg = GetImageAt( 1 );
		nvrhi::ITexture* bumpTex = ( bumpImg != nullptr ) ? ( nvrhi::ITexture* )bumpImg->GetTextureID() : ( nvrhi::ITexture* )globalImages->flatNormalMap->GetTextureID();
		const bool hasHiZ = ( globalImages->hierarchicalZbufferImage != nullptr && globalImages->hierarchicalZbufferImage->IsLoaded() );
		nvrhi::ITexture* hiZTex = hasHiZ ? ( nvrhi::ITexture* )globalImages->hierarchicalZbufferImage->GetTextureID() : blackTex;
		nvrhi::ITexture* frostTex = ( refractFrostTex != nullptr ) ? refractFrostTex : blackTex;
		idImage* mirrorImg = GetImageAt( 4 );
		nvrhi::ITexture* mirrorTex = ( mirrorImg != nullptr && mirrorImg->IsLoaded() ) ? ( nvrhi::ITexture* )mirrorImg->GetTextureID() : blackTex;
		idImage* flowImg = GetImageAt( 5 );
		nvrhi::ITexture* flowTex = ( flowImg != nullptr && flowImg->IsLoaded() ) ? ( nvrhi::ITexture* )flowImg->GetTextureID() : ( nvrhi::ITexture* )globalImages->flatNormalMap->GetTextureID();
		idImage* flowNoiseImg = GetImageAt( 6 );
		nvrhi::ITexture* flowNoiseTex = ( flowNoiseImg != nullptr && flowNoiseImg->IsLoaded() ) ? ( nvrhi::ITexture* )flowNoiseImg->GetTextureID() : ( nvrhi::ITexture* )globalImages->blueNoiseImage256->GetTextureID();
		idImage* sludgeImg = GetImageAt( 7 );
		nvrhi::ITexture* sludgeTex = ( sludgeImg != nullptr && sludgeImg->IsLoaded() ) ? ( nvrhi::ITexture* )sludgeImg->GetTextureID() : blackTex;

		const nvrhi::BindingSetItem hiZItem = hasHiZ
											  ? nvrhi::BindingSetItem::Texture_SRV( 2, hiZTex, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) )
											  : nvrhi::BindingSetItem::Texture_SRV( 2, blackTex );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, sceneTex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, bumpTex ),
				hiZItem,
				nvrhi::BindingSetItem::Texture_SRV( 3, frostTex ),
				nvrhi::BindingSetItem::Texture_SRV( 4, mirrorTex ),
				nvrhi::BindingSetItem::Texture_SRV( 5, flowTex ),
				nvrhi::BindingSetItem::Texture_SRV( 6, flowNoiseTex ),
				nvrhi::BindingSetItem::Texture_SRV( 7, sludgeTex )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = sceneTex;
			desc[1].bindings[1].resourceHandle = bumpTex;
			desc[1].bindings[2] = hiZItem;
			desc[1].bindings[3].resourceHandle = frostTex;
			desc[1].bindings[4].resourceHandle = mirrorTex;
			desc[1].bindings[5].resourceHandle = flowTex;
			desc[1].bindings[6].resourceHandle = flowNoiseTex;
			desc[1].bindings[7].resourceHandle = sludgeTex;
		}

		nvrhi::ISampler* wrapSamp = R_UsePixelatedLook() ? commonPasses.m_PointWrapSampler : commonPasses.m_AnisotropicWrapSampler;
		nvrhi::ISampler* clampSamp = R_UsePixelatedLook() ? commonPasses.m_PointClampSampler : commonPasses.m_LinearClampSampler;
		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, wrapSamp ),
				nvrhi::BindingSetItem::Sampler( 1, clampSamp )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = wrapSamp;
			desc[2].bindings[1].resourceHandle = clampSamp;
		}

		if( fog )
		{
			desc[3].bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 1, froxelFogParms ),
				nvrhi::BindingSetItem::Texture_SRV( 15, froxelVolume ),
				nvrhi::BindingSetItem::Sampler( 5, commonPasses.m_LinearClampSampler )
			};
		}
		return;
	}
	// ---- END WP-J15 & WP-J25 ----

	case BINDING_LAYOUT_DEFAULT:
	case BINDING_LAYOUT_TEXTURE:
	case BINDING_LAYOUT_TEXTURE_WINDSWAY:
	case BINDING_LAYOUT_TEXGEN:
	case BINDING_LAYOUT_LEGACY:
	case BINDING_LAYOUT_DEBUG:
	case BINDING_LAYOUT_POST_PROCESS:
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		nvrhi::ITexture* tex0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ISampler* samp0 = R_SafeBindSampler( GetImageAt( 0 ), globalImages->blackImage, samplerCache );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, tex0 )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = tex0;
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, samp0 )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = samp0;
		}
	}
	break;
	case BINDING_LAYOUT_GBUFFER:
	case BINDING_LAYOUT_GBUFFER_WINDSWAY:
	case BINDING_LAYOUT_GBUFFER_SKINNED:
	{
		if( type == BINDING_LAYOUT_GBUFFER_SKINNED )
		{
			if( desc[0].bindings.empty() )
			{
				desc[0].bindings =
				{
					uniformsBindingSetItem,
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
				};
			}
			else
			{
				auto& bindings = desc[0].bindings;
				bindings[0] = uniformsBindingSetItem;
				bindings[1].resourceHandle = currentJointBuffer;
				bindings[1].range = jointBufferRange;
			}
		}
		else
		{
			if( desc[0].bindings.empty() )
			{
				desc[0].bindings = { uniformsBindingSetItem };
			}
			else
			{
				desc[0].bindings[0] = uniformsBindingSetItem;
			}
		}

		nvrhi::ITexture* bumpTex = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ISampler* bumpSamp = R_SafeBindSampler( GetImageAt( 0 ), globalImages->flatNormalMap, samplerCache );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, bumpTex )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = bumpTex;
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, bumpSamp )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = bumpSamp;
		}

		// WP-RR11: Set 3 worldSplatLayout is attached ONLY to the _SPLAT G-buffer programs
		if( renderProgManager.GetCurrentBindingLayouts()->Num() > 3 )
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Texture_SRV( 39, splatAtlasTex ),
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 40, splatTableBuf ),
					nvrhi::BindingSetItem::Texture_SRV( 41, splatDetailTex ),
					nvrhi::BindingSetItem::Sampler( 7, commonPasses.m_LinearClampSampler ),
					nvrhi::BindingSetItem::Sampler( 8, splatWrapSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = splatAtlasTex;
				desc[3].bindings[1].resourceHandle = splatTableBuf;
				desc[3].bindings[2].resourceHandle = splatDetailTex;
				desc[3].bindings[3].resourceHandle = commonPasses.m_LinearClampSampler;
				desc[3].bindings[4].resourceHandle = splatWrapSampler;
			}
		}
	}
	break;
	case BINDING_LAYOUT_DEFAULT_SKINNED:
	case BINDING_LAYOUT_TEXTURE_SKINNED:
	case BINDING_LAYOUT_DEBUG_SKINNED:
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}

		nvrhi::ITexture* tex0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ISampler* samp0 = R_SafeBindSampler( GetImageAt( 0 ), globalImages->blackImage, samplerCache );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, tex0 )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = tex0;
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, samp0 )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = samp0;
		}
	}
	break;
	case BINDING_LAYOUT_CONSTANT_BUFFER_ONLY:
	case BINDING_LAYOUT_DEPTH_WINDSWAY:
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}
	}
	break;
	case BINDING_LAYOUT_DEPTH_INSTANCED:
	case BINDING_LAYOUT_DEPTH_INSTANCED_WINDSWAY:
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentDepthInstanceBuffer, nvrhi::Format::UNKNOWN, nvrhi::EntireBuffer )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentDepthInstanceBuffer;
			bindings[1].range = nvrhi::EntireBuffer;
		}
	}
	break;
	case BINDING_LAYOUT_CONSTANT_BUFFER_ONLY_SKINNED:
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}
	}
	break;
	// ---- WP-RR10: wound-cutout depth & alpha-tested layouts (Set 0 carries t37/t38 [+s6 on DEPTH_WOUND*]) ----
	case BINDING_LAYOUT_DEPTH_WOUND:
	{
		nvrhi::IBuffer* woundsBuf = GetEntityWoundsBuffer();
		nvrhi::ITexture* woundMaskTex = ( globalImages->woundCutoutMaskImage != nullptr && globalImages->woundCutoutMaskImage->GetTextureID() != nullptr )
										? ( nvrhi::ITexture* )globalImages->woundCutoutMaskImage->GetTextureID()
										: ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex ),
				nvrhi::BindingSetItem::Sampler( 6, commonPasses.m_LinearClampSampler )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = woundsBuf;
			bindings[2].resourceHandle = woundMaskTex;
			bindings[3].resourceHandle = commonPasses.m_LinearClampSampler;
		}
	}
	break;
	case BINDING_LAYOUT_DEPTH_WOUND_SKINNED:
	{
		nvrhi::IBuffer* woundsBuf = GetEntityWoundsBuffer();
		nvrhi::ITexture* woundMaskTex = ( globalImages->woundCutoutMaskImage != nullptr && globalImages->woundCutoutMaskImage->GetTextureID() != nullptr )
										? ( nvrhi::ITexture* )globalImages->woundCutoutMaskImage->GetTextureID()
										: ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex ),
				nvrhi::BindingSetItem::Sampler( 6, commonPasses.m_LinearClampSampler )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
			bindings[2].resourceHandle = woundsBuf;
			bindings[3].resourceHandle = woundMaskTex;
			bindings[4].resourceHandle = commonPasses.m_LinearClampSampler;
		}
	}
	break;
	case BINDING_LAYOUT_TEXTURE_WOUND:
	case BINDING_LAYOUT_TEXTURE_WOUND_FOG:
	case BINDING_LAYOUT_TEXTURE_WOUND_SKINNED:
	case BINDING_LAYOUT_TEXTURE_WOUND_SKINNED_FOG:
	case BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE:
	case BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_FOG:
	case BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_SKINNED:
	case BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_SKINNED_FOG:
	{
		const bool skinned = ( type == BINDING_LAYOUT_TEXTURE_WOUND_SKINNED || type == BINDING_LAYOUT_TEXTURE_WOUND_SKINNED_FOG
							   || type == BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_SKINNED || type == BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_SKINNED_FOG );
		const bool emissive = ( type == BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE || type == BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_FOG
								|| type == BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_SKINNED || type == BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_SKINNED_FOG );
		const bool fog = ( type == BINDING_LAYOUT_TEXTURE_WOUND_FOG || type == BINDING_LAYOUT_TEXTURE_WOUND_SKINNED_FOG
						   || type == BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_FOG || type == BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_SKINNED_FOG );

		nvrhi::IBuffer* woundsBuf = GetEntityWoundsBuffer();
		nvrhi::ITexture* woundMaskTex = ( globalImages->woundCutoutMaskImage != nullptr && globalImages->woundCutoutMaskImage->GetTextureID() != nullptr )
										? ( nvrhi::ITexture* )globalImages->woundCutoutMaskImage->GetTextureID()
										: ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		if( skinned )
		{
			if( desc[0].bindings.empty() )
			{
				desc[0].bindings =
				{
					uniformsBindingSetItem,
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange ),
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
					nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex )
				};
			}
			else
			{
				auto& bindings = desc[0].bindings;
				bindings[0] = uniformsBindingSetItem;
				bindings[1].resourceHandle = currentJointBuffer;
				bindings[1].range = jointBufferRange;
				bindings[2].resourceHandle = woundsBuf;
				bindings[3].resourceHandle = woundMaskTex;
			}
		}
		else
		{
			if( desc[0].bindings.empty() )
			{
				desc[0].bindings =
				{
					uniformsBindingSetItem,
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
					nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex )
				};
			}
			else
			{
				auto& bindings = desc[0].bindings;
				bindings[0] = uniformsBindingSetItem;
				bindings[1].resourceHandle = woundsBuf;
				bindings[2].resourceHandle = woundMaskTex;
			}
		}

		nvrhi::ITexture* tex0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ISampler* samp0 = R_SafeBindSampler( GetImageAt( 0 ), globalImages->blackImage, samplerCache );
		if( emissive )
		{
			nvrhi::ITexture* tex1 = R_SafeBindTex( GetImageAt( 1 ), globalImages->blackImage );
			if( desc[1].bindings.empty() )
			{
				desc[1].bindings =
				{
					nvrhi::BindingSetItem::Texture_SRV( 0, tex0 ),
					nvrhi::BindingSetItem::Texture_SRV( 1, tex1 )
				};
			}
			else
			{
				desc[1].bindings[0].resourceHandle = tex0;
				desc[1].bindings[1].resourceHandle = tex1;
			}
		}
		else
		{
			if( desc[1].bindings.empty() )
			{
				desc[1].bindings = { nvrhi::BindingSetItem::Texture_SRV( 0, tex0 ) };
			}
			else
			{
				desc[1].bindings[0].resourceHandle = tex0;
			}
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings = { nvrhi::BindingSetItem::Sampler( 0, samp0 ) };
		}
		else
		{
			desc[2].bindings[0].resourceHandle = samp0;
		}

		if( fog )
		{
			desc[3].bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 1, froxelFogParms ),
				nvrhi::BindingSetItem::Texture_SRV( 15, froxelVolume ),
				nvrhi::BindingSetItem::Sampler( 5, commonPasses.m_LinearClampSampler )
			};
		}
	}
	break;
	// ---- END WP-RR10 ----
	case BINDING_LAYOUT_AMBIENT_LIGHTING_IBL:
	{
		nvrhi::IBuffer* woundsBuf = GetEntityWoundsBuffer();
		nvrhi::ITexture* woundMaskTex = ( globalImages->woundCutoutMaskImage != nullptr && globalImages->woundCutoutMaskImage->GetTextureID() != nullptr )
										? ( nvrhi::ITexture* )globalImages->woundCutoutMaskImage->GetTextureID()
										: ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				viewUniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1] = viewUniformsBindingSetItem;
			desc[0].bindings[2].resourceHandle = woundsBuf;
			desc[0].bindings[3].resourceHandle = woundMaskTex;
		}

		nvrhi::ITexture* matBumpTex = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* matSpecTex = R_SafeBindTex( GetImageAt( 1 ), globalImages->defaultRmaoImage );
		nvrhi::ITexture* matDiffTex = R_SafeBindTex( GetImageAt( 2 ), globalImages->whiteImage );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, matBumpTex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, matSpecTex ),
				nvrhi::BindingSetItem::Texture_SRV( 2, matDiffTex )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = matBumpTex;
			desc[1].bindings[1].resourceHandle = matSpecTex;
			desc[1].bindings[2].resourceHandle = matDiffTex;
		}

		nvrhi::ITexture* brdfTex = R_SafeBindTex( GetImageAt( 3 ), globalImages->brdfLutImage );
		nvrhi::ITexture* ssaoTex = R_SafeBindTex( GetImageAt( 4 ), globalImages->whiteImage );
		nvrhi::ITexture* irrTex = R_SafeBindTex( GetImageAt( 7 ), globalImages->defaultUACIrradianceCube );
		nvrhi::ITexture* radCube1 = R_SafeBindCubeTex( GetImageAt( 8 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* radCube2 = R_SafeBindCubeTex( GetImageAt( 9 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* radCube3 = R_SafeBindCubeTex( GetImageAt( 10 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* depthCube1 = R_SafeBindCubeTex( GetImageAt( 12 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* depthCube2 = R_SafeBindCubeTex( GetImageAt( 13 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* depthCube3 = R_SafeBindCubeTex( GetImageAt( 14 ), globalImages->defaultUACRadianceCube );
		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, brdfTex ),
				nvrhi::BindingSetItem::Texture_SRV( 4, ssaoTex ),
				nvrhi::BindingSetItem::Texture_SRV( 7, irrTex ),
				nvrhi::BindingSetItem::Texture_SRV( 8, radCube1 ),
				nvrhi::BindingSetItem::Texture_SRV( 9, radCube2 ),
				nvrhi::BindingSetItem::Texture_SRV( 10, radCube3 ),
				nvrhi::BindingSetItem::Texture_SRV( 12, depthCube1 ),
				nvrhi::BindingSetItem::Texture_SRV( 13, depthCube2 ),
				nvrhi::BindingSetItem::Texture_SRV( 14, depthCube3 ),
				nvrhi::BindingSetItem::Texture_SRV( 25, brdfConeLut ? brdfConeLut : froxelDummyVolume ),
				nvrhi::BindingSetItem::Texture_SRV( 39, splatAtlasTex ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 40, splatTableBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 41, splatDetailTex )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = brdfTex;
			desc[2].bindings[1].resourceHandle = ssaoTex;
			desc[2].bindings[2].resourceHandle = irrTex;
			desc[2].bindings[3].resourceHandle = radCube1;
			desc[2].bindings[4].resourceHandle = radCube2;
			desc[2].bindings[5].resourceHandle = radCube3;
			desc[2].bindings[6].resourceHandle = depthCube1;
			desc[2].bindings[7].resourceHandle = depthCube2;
			desc[2].bindings[8].resourceHandle = depthCube3;
			desc[2].bindings[9].resourceHandle = brdfConeLut ? brdfConeLut : froxelDummyVolume;
			desc[2].bindings[10].resourceHandle = splatAtlasTex;
			desc[2].bindings[11].resourceHandle = splatTableBuf;
			desc[2].bindings[12].resourceHandle = splatDetailTex;
		}

		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
			}
		}
	}
	break;
	case BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED:
	{
		nvrhi::IBuffer* woundsBuf = GetEntityWoundsBuffer();
		nvrhi::ITexture* woundMaskTex = ( globalImages->woundCutoutMaskImage != nullptr && globalImages->woundCutoutMaskImage->GetTextureID() != nullptr )
										? ( nvrhi::ITexture* )globalImages->woundCutoutMaskImage->GetTextureID()
										: ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				viewUniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1] = viewUniformsBindingSetItem;
			bindings[2].resourceHandle = currentJointBuffer;
			bindings[2].range = jointBufferRange;
			bindings[3].resourceHandle = woundsBuf;
			bindings[4].resourceHandle = woundMaskTex;
		}

		nvrhi::ITexture* matBumpTex = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* matSpecTex = R_SafeBindTex( GetImageAt( 1 ), globalImages->defaultRmaoImage );
		nvrhi::ITexture* matDiffTex = R_SafeBindTex( GetImageAt( 2 ), globalImages->whiteImage );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, matBumpTex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, matSpecTex ),
				nvrhi::BindingSetItem::Texture_SRV( 2, matDiffTex )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = matBumpTex;
			desc[1].bindings[1].resourceHandle = matSpecTex;
			desc[1].bindings[2].resourceHandle = matDiffTex;
		}

		nvrhi::ITexture* brdfTex = R_SafeBindTex( GetImageAt( 3 ), globalImages->brdfLutImage );
		nvrhi::ITexture* ssaoTex = R_SafeBindTex( GetImageAt( 4 ), globalImages->whiteImage );
		nvrhi::ITexture* irrTex = R_SafeBindTex( GetImageAt( 7 ), globalImages->defaultUACIrradianceCube );
		nvrhi::ITexture* radCube1 = R_SafeBindCubeTex( GetImageAt( 8 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* radCube2 = R_SafeBindCubeTex( GetImageAt( 9 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* radCube3 = R_SafeBindCubeTex( GetImageAt( 10 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* depthCube1 = R_SafeBindCubeTex( GetImageAt( 12 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* depthCube2 = R_SafeBindCubeTex( GetImageAt( 13 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* depthCube3 = R_SafeBindCubeTex( GetImageAt( 14 ), globalImages->defaultUACRadianceCube );
		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, brdfTex ),
				nvrhi::BindingSetItem::Texture_SRV( 4, ssaoTex ),
				nvrhi::BindingSetItem::Texture_SRV( 7, irrTex ),
				nvrhi::BindingSetItem::Texture_SRV( 8, radCube1 ),
				nvrhi::BindingSetItem::Texture_SRV( 9, radCube2 ),
				nvrhi::BindingSetItem::Texture_SRV( 10, radCube3 ),
				nvrhi::BindingSetItem::Texture_SRV( 12, depthCube1 ),
				nvrhi::BindingSetItem::Texture_SRV( 13, depthCube2 ),
				nvrhi::BindingSetItem::Texture_SRV( 14, depthCube3 ),
				nvrhi::BindingSetItem::Texture_SRV( 25, brdfConeLut ? brdfConeLut : froxelDummyVolume ),
				nvrhi::BindingSetItem::Texture_SRV( 39, splatAtlasTex ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 40, splatTableBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 41, splatDetailTex )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = brdfTex;
			desc[2].bindings[1].resourceHandle = ssaoTex;
			desc[2].bindings[2].resourceHandle = irrTex;
			desc[2].bindings[3].resourceHandle = radCube1;
			desc[2].bindings[4].resourceHandle = radCube2;
			desc[2].bindings[5].resourceHandle = radCube3;
			desc[2].bindings[6].resourceHandle = depthCube1;
			desc[2].bindings[7].resourceHandle = depthCube2;
			desc[2].bindings[8].resourceHandle = depthCube3;
			desc[2].bindings[9].resourceHandle = brdfConeLut ? brdfConeLut : froxelDummyVolume;
			desc[2].bindings[10].resourceHandle = splatAtlasTex;
			desc[2].bindings[11].resourceHandle = splatTableBuf;
			desc[2].bindings[12].resourceHandle = splatDetailTex;
		}

		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
			}
		}
	}
	break;
	case BINDING_LAYOUT_DRAW_INTERACTION:
	case BINDING_LAYOUT_DRAW_INTERACTION_FOG:		// TRACK V ( V5 ): and its fog twin
	{
		// renderparms: 0
		nvrhi::IBuffer* woundsBuf = GetEntityWoundsBuffer();
		nvrhi::ITexture* woundMaskTex = ( globalImages->woundCutoutMaskImage != nullptr && globalImages->woundCutoutMaskImage->GetTextureID() != nullptr )
										? ( nvrhi::ITexture* )globalImages->woundCutoutMaskImage->GetTextureID()
										: ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1].resourceHandle = woundsBuf;
			desc[0].bindings[2].resourceHandle = woundMaskTex;
		}

		// materials: 1
		nvrhi::ITexture* matBumpTex = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* matSpecTex = R_SafeBindTex( GetImageAt( 1 ), globalImages->defaultRmaoImage );
		nvrhi::ITexture* matDiffTex = R_SafeBindTex( GetImageAt( 2 ), globalImages->whiteImage );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, matBumpTex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, matSpecTex ),
				nvrhi::BindingSetItem::Texture_SRV( 2, matDiffTex )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = matBumpTex;
			desc[1].bindings[1].resourceHandle = matSpecTex;
			desc[1].bindings[2].resourceHandle = matDiffTex;
		}

		// light projection: 2
		nvrhi::ITexture* falloffTex = R_SafeBindTex( GetImageAt( 3 ), globalImages->whiteImage );
		nvrhi::ITexture* projTex = R_SafeBindTex( GetImageAt( 4 ), globalImages->whiteImage );
		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, falloffTex ),
				nvrhi::BindingSetItem::Texture_SRV( 4, projTex )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = falloffTex;
			desc[2].bindings[1].resourceHandle = projTex;
		}

		// samplers: 3
		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
			}
		}

		// ---- TRACK V ( V5 ): the fog twin's fog set, 4 - written whole on every call ( see BINDING_LAYOUT_FORWARD ) ----
		if( type == BINDING_LAYOUT_DRAW_INTERACTION_FOG )
		{
			SetFogBindingSetInPlace( desc[4], froxelFogParms, froxelVolume, commonPasses.m_LinearClampSampler );
		}
		// ---- END TRACK V ----
	}
	break;
	case BINDING_LAYOUT_DRAW_INTERACTION_SKINNED:
	case BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG:		// TRACK V ( V5 ): and its fog twin
	{
		// renderparms / skinning joints: 0
		nvrhi::IBuffer* woundsBuf = GetEntityWoundsBuffer();
		nvrhi::ITexture* woundMaskTex = ( globalImages->woundCutoutMaskImage != nullptr && globalImages->woundCutoutMaskImage->GetTextureID() != nullptr )
										? ( nvrhi::ITexture* )globalImages->woundCutoutMaskImage->GetTextureID()
										: ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
			bindings[2].resourceHandle = woundsBuf;
			bindings[3].resourceHandle = woundMaskTex;
		}

		// materials: 1
		nvrhi::ITexture* matBumpTex = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* matSpecTex = R_SafeBindTex( GetImageAt( 1 ), globalImages->defaultRmaoImage );
		nvrhi::ITexture* matDiffTex = R_SafeBindTex( GetImageAt( 2 ), globalImages->whiteImage );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, matBumpTex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, matSpecTex ),
				nvrhi::BindingSetItem::Texture_SRV( 2, matDiffTex )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = matBumpTex;
			desc[1].bindings[1].resourceHandle = matSpecTex;
			desc[1].bindings[2].resourceHandle = matDiffTex;
		}

		// light projection: 2
		nvrhi::ITexture* falloffTex = R_SafeBindTex( GetImageAt( 3 ), globalImages->whiteImage );
		nvrhi::ITexture* projTex = R_SafeBindTex( GetImageAt( 4 ), globalImages->whiteImage );
		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, falloffTex ),
				nvrhi::BindingSetItem::Texture_SRV( 4, projTex )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = falloffTex;
			desc[2].bindings[1].resourceHandle = projTex;
		}

		// samplers: 3
		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
			}
		}

		// ---- TRACK V ( V5 ): the fog twin's fog set, 4 - written whole on every call ( see BINDING_LAYOUT_FORWARD ) ----
		if( type == BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG )
		{
			SetFogBindingSetInPlace( desc[4], froxelFogParms, froxelVolume, commonPasses.m_LinearClampSampler );
		}
		// ---- END TRACK V ----
	}
	break;
	case BINDING_LAYOUT_DRAW_INTERACTION_SM:
	{
		// renderparms: 0
		nvrhi::IBuffer* woundsBuf = GetEntityWoundsBuffer();
		nvrhi::ITexture* woundMaskTex = ( globalImages->woundCutoutMaskImage != nullptr && globalImages->woundCutoutMaskImage->GetTextureID() != nullptr )
										? ( nvrhi::ITexture* )globalImages->woundCutoutMaskImage->GetTextureID()
										: ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				viewUniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1] = viewUniformsBindingSetItem;
			desc[0].bindings[2].resourceHandle = woundsBuf;
			desc[0].bindings[3].resourceHandle = woundMaskTex;
		}

		// materials: 1
		nvrhi::ITexture* matBumpTex = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* matSpecTex = R_SafeBindTex( GetImageAt( 1 ), globalImages->defaultRmaoImage );
		nvrhi::ITexture* matDiffTex = R_SafeBindTex( GetImageAt( 2 ), globalImages->whiteImage );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, matBumpTex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, matSpecTex ),
				nvrhi::BindingSetItem::Texture_SRV( 2, matDiffTex )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = matBumpTex;
			bindings[1].resourceHandle = matSpecTex;
			bindings[2].resourceHandle = matDiffTex;
		}

		// light projection: 2
		nvrhi::ITexture* falloffTex = R_SafeBindTex( GetImageAt( 3 ), globalImages->whiteImage );
		nvrhi::ITexture* projTex = R_SafeBindTex( GetImageAt( 4 ), globalImages->whiteImage );
		nvrhi::ITexture* shadowTex = R_SafeBindTex( GetImageAt( 5 ), globalImages->whiteImage );
		nvrhi::ITexture* jitterTex = R_SafeBindTex( GetImageAt( 6 ), globalImages->blueNoiseImage256 );
		if( desc[2].bindings.empty() )
		{
			auto& bindings = desc[2].bindings;
			bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, falloffTex ),
				nvrhi::BindingSetItem::Texture_SRV( 4, projTex ),
				nvrhi::BindingSetItem::Texture_SRV( 5, shadowTex ),
				nvrhi::BindingSetItem::Texture_SRV( 6, jitterTex ),
				nvrhi::BindingSetItem::Texture_SRV( 7, R_ShadowCacheAtlasTexture() )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = falloffTex;
			bindings[1].resourceHandle = projTex;
			bindings[2].resourceHandle = shadowTex;
			bindings[3].resourceHandle = jitterTex;
			bindings[4].resourceHandle = R_ShadowCacheAtlasTexture();
		}

		// samplers: 3
		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
	}
	break;
	case BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED:
	{
		// renderparms: 0
		nvrhi::IBuffer* woundsBuf = GetEntityWoundsBuffer();
		nvrhi::ITexture* woundMaskTex = ( globalImages->woundCutoutMaskImage != nullptr && globalImages->woundCutoutMaskImage->GetTextureID() != nullptr )
										? ( nvrhi::ITexture* )globalImages->woundCutoutMaskImage->GetTextureID()
										: ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				viewUniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1] = viewUniformsBindingSetItem;
			bindings[2].resourceHandle = currentJointBuffer;
			bindings[2].range = jointBufferRange;
			bindings[3].resourceHandle = woundsBuf;
			bindings[4].resourceHandle = woundMaskTex;
		}

		// materials: 1
		nvrhi::ITexture* matBumpTex = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* matSpecTex = R_SafeBindTex( GetImageAt( 1 ), globalImages->defaultRmaoImage );
		nvrhi::ITexture* matDiffTex = R_SafeBindTex( GetImageAt( 2 ), globalImages->whiteImage );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, matBumpTex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, matSpecTex ),
				nvrhi::BindingSetItem::Texture_SRV( 2, matDiffTex )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = matBumpTex;
			bindings[1].resourceHandle = matSpecTex;
			bindings[2].resourceHandle = matDiffTex;
		}

		// light projection: 2
		nvrhi::ITexture* falloffTex = R_SafeBindTex( GetImageAt( 3 ), globalImages->whiteImage );
		nvrhi::ITexture* projTex = R_SafeBindTex( GetImageAt( 4 ), globalImages->whiteImage );
		nvrhi::ITexture* shadowTex = R_SafeBindTex( GetImageAt( 5 ), globalImages->whiteImage );
		nvrhi::ITexture* jitterTex = R_SafeBindTex( GetImageAt( 6 ), globalImages->blueNoiseImage256 );
		if( desc[2].bindings.empty() )
		{
			auto& bindings = desc[2].bindings;
			bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, falloffTex ),
				nvrhi::BindingSetItem::Texture_SRV( 4, projTex ),
				nvrhi::BindingSetItem::Texture_SRV( 5, shadowTex ),
				nvrhi::BindingSetItem::Texture_SRV( 6, jitterTex ),
				nvrhi::BindingSetItem::Texture_SRV( 7, R_ShadowCacheAtlasTexture() )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = falloffTex;
			bindings[1].resourceHandle = projTex;
			bindings[2].resourceHandle = shadowTex;
			bindings[3].resourceHandle = jitterTex;
			bindings[4].resourceHandle = R_ShadowCacheAtlasTexture();
		}

		// samplers: 3
		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
	}
	break;
	case BINDING_LAYOUT_FOG:
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		nvrhi::ITexture* tex0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ITexture* tex1 = R_SafeBindTex( GetImageAt( 1 ), globalImages->blackImage );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, tex0 ),
				nvrhi::BindingSetItem::Texture_SRV( 1, tex1 )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = tex0;
			bindings[1].resourceHandle = tex1;
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearClampSampler ),
				nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = commonPasses.m_LinearClampSampler;
			bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
		}
	}
	break;
	case BINDING_LAYOUT_FOG_SKINNED:
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}

		nvrhi::ITexture* tex0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ITexture* tex1 = R_SafeBindTex( GetImageAt( 1 ), globalImages->blackImage );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, tex0 ),
				nvrhi::BindingSetItem::Texture_SRV( 1, tex1 )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = tex0;
			bindings[1].resourceHandle = tex1;
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearClampSampler ),
				nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = commonPasses.m_LinearClampSampler;
			bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
		}
	}
	break;
	case BINDING_LAYOUT_BLENDLIGHT:
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		nvrhi::ITexture* tex0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ITexture* tex1 = R_SafeBindTex( GetImageAt( 1 ), globalImages->blackImage );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, tex0 ),
				nvrhi::BindingSetItem::Texture_SRV( 1, tex1 )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = tex0;
			bindings[1].resourceHandle = tex1;
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearBorderSampler )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = commonPasses.m_LinearBorderSampler;
		}
	}
	break;
	case BINDING_LAYOUT_BLENDLIGHT_SKINNED:
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}

		nvrhi::ITexture* tex0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ITexture* tex1 = R_SafeBindTex( GetImageAt( 1 ), globalImages->blackImage );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, tex0 ),
				nvrhi::BindingSetItem::Texture_SRV( 1, tex1 )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = tex0;
			bindings[1].resourceHandle = tex1;
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearBorderSampler )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = commonPasses.m_LinearBorderSampler;
		}
	}
	break;
	case BINDING_LAYOUT_POST_PROCESS_INGAME:
	case BINDING_LAYOUT_POST_PROCESS_INGAME_SKINNED:
	{
		const bool skinnedPost = ( type == BINDING_LAYOUT_POST_PROCESS_INGAME_SKINNED );
		nvrhi::ITexture* avboitTransTex = ( avboitDistortionValid && avboitPass != NULL && CurrentProgramIsBuiltInHeatHaze() )
										  ? avboitPass->GetTransmittanceOrDummy()
										  : froxelDummyVolume.Get();
		nvrhi::ITexture* blackTex = ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
		nvrhi::ITexture* hiZTex = ( globalImages->hierarchicalZbufferImage != NULL && globalImages->hierarchicalZbufferImage->IsLoaded() )
								  ? globalImages->hierarchicalZbufferImage->GetTextureHandle().Get()
								  : NULL;
		nvrhi::BindingSetItem hiZItem = ( hiZTex != NULL )
										? nvrhi::BindingSetItem::Texture_SRV( 4, hiZTex, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) )
										: nvrhi::BindingSetItem::Texture_SRV( 4, blackTex );
		nvrhi::ITexture* postTex0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ITexture* postTex1 = R_SafeBindTex( GetImageAt( 1 ), globalImages->flatNormalMap );
		nvrhi::ITexture* postTex2 = R_SafeBindTex( GetImageAt( 2 ), globalImages->blackImage );
		if( desc[0].bindings.empty() )
		{
			if( skinnedPost )
			{
				desc[0].bindings =
				{
					uniformsBindingSetItem,
					nvrhi::BindingSetItem::Texture_SRV( 0, postTex0 ),
					nvrhi::BindingSetItem::Texture_SRV( 1, postTex1 ),
					nvrhi::BindingSetItem::Texture_SRV( 2, postTex2 ),
					nvrhi::BindingSetItem::Texture_SRV( 3, avboitTransTex ),
					hiZItem,
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
				};
			}
			else
			{
				desc[0].bindings =
				{
					uniformsBindingSetItem,
					nvrhi::BindingSetItem::Texture_SRV( 0, postTex0 ),
					nvrhi::BindingSetItem::Texture_SRV( 1, postTex1 ),
					nvrhi::BindingSetItem::Texture_SRV( 2, postTex2 ),
					nvrhi::BindingSetItem::Texture_SRV( 3, avboitTransTex ),
					hiZItem
				};
			}
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1].resourceHandle = postTex0;
			desc[0].bindings[2].resourceHandle = postTex1;
			desc[0].bindings[3].resourceHandle = postTex2;
			desc[0].bindings[4].resourceHandle = avboitTransTex;
			desc[0].bindings[5] = hiZItem;
			if( skinnedPost )
			{
				desc[0].bindings[6].resourceHandle = currentJointBuffer;
				desc[0].bindings[6].range = jointBufferRange;
			}
		}

		nvrhi::ISampler* clampSamp = R_UsePixelatedLook() ? commonPasses.m_PointClampSampler : commonPasses.m_LinearClampSampler;
		nvrhi::ISampler* wrapSamp = R_UsePixelatedLook() ? commonPasses.m_PointWrapSampler : commonPasses.m_AnisotropicWrapSampler;
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, clampSamp ),
				nvrhi::BindingSetItem::Sampler( 1, wrapSamp )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = clampSamp;
			desc[1].bindings[1].resourceHandle = wrapSamp;
		}
	}
	break;
	case BINDING_LAYOUT_POST_PROCESS_FINAL:
	{
		nvrhi::ITexture* pp0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ITexture* pp1 = R_SafeBindTex( GetImageAt( 1 ), globalImages->blueNoiseImage256 );
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::Texture_SRV( 0, pp0 ),
				nvrhi::BindingSetItem::Texture_SRV( 1, pp1 )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1].resourceHandle = pp0;
			desc[0].bindings[2].resourceHandle = pp1;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearClampSampler ),
				nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearWrapSampler )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = commonPasses.m_LinearClampSampler;
			desc[1].bindings[1].resourceHandle = commonPasses.m_LinearWrapSampler;
		}
	}
	break;
	case BINDING_LAYOUT_POST_PROCESS_FINAL2:
	{
		nvrhi::ITexture* pp0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ITexture* pp1 = R_SafeBindTex( GetImageAt( 1 ), globalImages->blackImage );
		nvrhi::ITexture* pp2 = R_SafeBindTex( GetImageAt( 2 ), globalImages->blackImage );
		nvrhi::ITexture* pp3 = R_SafeBindTex( GetImageAt( 3 ), globalImages->blackImage );
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::Texture_SRV( 0, pp0 ),
				nvrhi::BindingSetItem::Texture_SRV( 1, pp1 ),
				nvrhi::BindingSetItem::Texture_SRV( 2, pp2 ),
				nvrhi::BindingSetItem::Texture_SRV( 3, pp3 )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1].resourceHandle = pp0;
			desc[0].bindings[2].resourceHandle = pp1;
			desc[0].bindings[3].resourceHandle = pp2;
			desc[0].bindings[4].resourceHandle = pp3;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearClampSampler ),
				nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearWrapSampler )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = commonPasses.m_LinearClampSampler;
			desc[1].bindings[1].resourceHandle = commonPasses.m_LinearWrapSampler;
		}
	}
	break;
	case BINDING_LAYOUT_POST_PROCESS_CRT:
	{
		nvrhi::ITexture* crt0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ITexture* crt1 = R_SafeBindTex( GetImageAt( 1 ), globalImages->blackImage );
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::Texture_SRV( 0, crt0 ),
				nvrhi::BindingSetItem::Texture_SRV( 1, crt1 )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1].resourceHandle = crt0;
			desc[0].bindings[2].resourceHandle = crt1;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointClampSampler ),
				nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearWrapSampler )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = commonPasses.m_PointClampSampler;
			desc[1].bindings[1].resourceHandle = commonPasses.m_LinearWrapSampler;
		}
	}
	break;
	case BINDING_LAYOUT_NORMAL_CUBE:
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		nvrhi::ITexture* tex0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* tex1 = R_SafeBindTex( GetImageAt( 1 ), globalImages->flatNormalMap );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, tex0 ),
				nvrhi::BindingSetItem::Texture_SRV( 1, tex1 )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = tex0;
			bindings[1].resourceHandle = tex1;
		}

		if( R_UsePixelatedLook() )
		{
			if( desc[2].bindings.empty() )
			{
				desc[2].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler )
				};
			}
			else
			{
				desc[2].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[2].bindings.empty() )
			{
				desc[2].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearWrapSampler )
				};
			}
			else
			{
				desc[2].bindings[0].resourceHandle = commonPasses.m_LinearWrapSampler;
			}
		}
	}
	break;
	case BINDING_LAYOUT_NORMAL_CUBE_SKINNED:
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}

		nvrhi::ITexture* tex0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* tex1 = R_SafeBindTex( GetImageAt( 1 ), globalImages->flatNormalMap );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, tex0 ),
				nvrhi::BindingSetItem::Texture_SRV( 1, tex1 )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = tex0;
			bindings[1].resourceHandle = tex1;
		}

		if( R_UsePixelatedLook() )
		{
			if( desc[2].bindings.empty() )
			{
				desc[2].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler )
				};
			}
			else
			{
				desc[2].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[2].bindings.empty() )
			{
				desc[2].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearWrapSampler )
				};
			}
			else
			{
				desc[2].bindings[0].resourceHandle = commonPasses.m_LinearWrapSampler;
			}
		}
	}
	break;
	case BINDING_LAYOUT_OCTAHEDRON_CUBE:
	case BINDING_LAYOUT_OCTAHEDRON_CUBE_SKINNED:
	{
		if( type == BINDING_LAYOUT_OCTAHEDRON_CUBE_SKINNED )
		{
			if( desc[0].bindings.empty() )
			{
				desc[0].bindings =
				{
					uniformsBindingSetItem,
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
				};
			}
			else
			{
				auto& bindings = desc[0].bindings;
				bindings[0] = uniformsBindingSetItem;
				bindings[1].resourceHandle = currentJointBuffer;
				bindings[1].range = jointBufferRange;
			}
		}
		else
		{
			if( desc[0].bindings.empty() )
			{
				desc[0].bindings =
				{
					uniformsBindingSetItem,
				};
			}
			else
			{
				desc[0].bindings[0] = uniformsBindingSetItem;
			}
		}

		nvrhi::ITexture* envNorm = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* envCol = R_SafeBindTex( GetImageAt( 1 ), globalImages->blackImage );
		nvrhi::ITexture* envScreenNorm = R_SafeBindTex( GetImageAt( 2 ), globalImages->flatNormalMap );
		nvrhi::ITexture* envDepth = R_SafeBindTex( GetImageAt( 3 ), globalImages->blackImage );
		nvrhi::ITexture* envCube1 = R_SafeBindCubeTex( GetImageAt( 4 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* envCube2 = R_SafeBindCubeTex( GetImageAt( 5 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* envCube3 = R_SafeBindCubeTex( GetImageAt( 6 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* glassRmaoTex = R_SafeBindTex( GetImageAt( 7 ), globalImages->defaultRmaoImage );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, envNorm ),
				nvrhi::BindingSetItem::Texture_SRV( 1, envCol ),
				nvrhi::BindingSetItem::Texture_SRV( 2, envScreenNorm ),
				nvrhi::BindingSetItem::Texture_SRV( 3, envDepth ),
				nvrhi::BindingSetItem::Texture_SRV( 4, envCube1 ),
				nvrhi::BindingSetItem::Texture_SRV( 5, envCube2 ),
				nvrhi::BindingSetItem::Texture_SRV( 6, envCube3 ),
				nvrhi::BindingSetItem::Texture_SRV( 7, glassRmaoTex )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = envNorm;
			bindings[1].resourceHandle = envCol;
			bindings[2].resourceHandle = envScreenNorm;
			bindings[3].resourceHandle = envDepth;
			bindings[4].resourceHandle = envCube1;
			bindings[5].resourceHandle = envCube2;
			bindings[6].resourceHandle = envCube3;
			bindings[7].resourceHandle = glassRmaoTex;
		}
		// ---- TRACK K ( WP-K6 ): the blood stage's SSR form reads WP-K5's colour chain at t1 ( PrepareStageTexturing names it
		// while the stage is drawn; the pass clears the engine's binding cache when the chain dies ) ----
		if( ssrBloodChain != NULL )
		{
			desc[1].bindings[1].resourceHandle = ssrBloodChain;
		}
		// ---- TRACK K end ----

		if( R_UsePixelatedLook() )
		{
			if( desc[2].bindings.empty() )
			{
				desc[2].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler )
				};
			}
			else
			{
				desc[2].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				desc[2].bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
			}
		}
		else
		{
			if( desc[2].bindings.empty() )
			{
				desc[2].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler )
				};
			}
			else
			{
				desc[2].bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				desc[2].bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
			}
		}
	}
	break;
	case BINDING_LAYOUT_BINK_VIDEO:
	{
		nvrhi::ITexture* bink0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ITexture* bink1 = R_SafeBindTex( GetImageAt( 1 ), globalImages->blackImage );
		nvrhi::ITexture* bink2 = R_SafeBindTex( GetImageAt( 2 ), globalImages->blackImage );
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::Texture_SRV( 0, bink0 ),
				nvrhi::BindingSetItem::Texture_SRV( 1, bink1 ),
				nvrhi::BindingSetItem::Texture_SRV( 2, bink2 )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1].resourceHandle = bink0;
			desc[0].bindings[2].resourceHandle = bink1;
			desc[0].bindings[3].resourceHandle = bink2;
		}

		if( R_UsePixelatedLook() )
		{
			if( desc[1].bindings.empty() )
			{
				desc[1].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler )
				};
			}
			else
			{
				desc[1].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[1].bindings.empty() )
			{
				desc[1].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearWrapSampler )
				};
			}
			else
			{
				desc[1].bindings[0].resourceHandle = commonPasses.m_LinearWrapSampler;
			}
		}
	}
	break;
	case BINDING_LAYOUT_TAA_MOTION_VECTORS:
	{
		nvrhi::ITexture* mv0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ITexture* mv1 = R_SafeBindTex( GetImageAt( 1 ), globalImages->blackImage );
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::Texture_SRV( 0, mv0 ),
				nvrhi::BindingSetItem::Texture_SRV( 1, mv1 )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1].resourceHandle = mv0;
			desc[0].bindings[2].resourceHandle = mv1;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearClampSampler )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = commonPasses.m_LinearClampSampler;
		}
	}
	break;
	case BINDING_LAYOUT_FORWARD:
	{
		// X0: each of the seven seam layouts has a branch of its own although five repeat an existing branch
		// plus the fog set. The plan asks for it ( D35, S82a ): the shared branches serve layouts with one set
		// fewer, and a track must be able to change its own layout's sets without touching another's.
		// ---- TRACK F: the forward layouts' binding sets ( five sets, the fog set last ) ----
		// X0: the forward light-list pass and the froxel-fog twins - one branch per new layout type ( D35 ).
		// Each set supplies exactly what its bindingLayouts[...] object in RenderProgs.cpp declares, item for
		// item in order; NVRHI compares a set with its layout positionally, so a mismatch is a draw-time fatal.
		// F3: the uniforms set ends with the per-draw lane's push-constant range ( uniformsLayout ); the item
		// holds no resource, so only the first item is written again
		nvrhi::IBuffer* woundsBuf = GetEntityWoundsBuffer();
		nvrhi::ITexture* woundMaskTex = ( globalImages->woundCutoutMaskImage != nullptr && globalImages->woundCutoutMaskImage->GetTextureID() != nullptr )
										? ( nvrhi::ITexture* )globalImages->woundCutoutMaskImage->GetTextureID()
										: ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				viewUniformsBindingSetItem,
				nvrhi::BindingSetItem::PushConstants( RP_SURFLIGHTS_SLOT, sizeof( idVec4 ) ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1] = viewUniformsBindingSetItem;
			desc[0].bindings[3].resourceHandle = woundsBuf;
			desc[0].bindings[4].resourceHandle = woundMaskTex;
		}

		nvrhi::ITexture* matBumpTex = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* matSpecTex = R_SafeBindTex( GetImageAt( 1 ), globalImages->defaultRmaoImage );
		nvrhi::ITexture* matDiffTex = R_SafeBindTex( GetImageAt( 2 ), globalImages->whiteImage );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, matBumpTex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, matSpecTex ),
				nvrhi::BindingSetItem::Texture_SRV( 2, matDiffTex )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = matBumpTex;
			desc[1].bindings[1].resourceHandle = matSpecTex;
			desc[1].bindings[2].resourceHandle = matDiffTex;
		}

		// the IBL images in their order, then the shadow atlas and jitter units, then the five light-list
		// tables ( track F )
		nvrhi::ITexture* brdfTex = R_SafeBindTex( GetImageAt( 3 ), globalImages->brdfLutImage );
		nvrhi::ITexture* ssaoTex = R_SafeBindTex( GetImageAt( 4 ), globalImages->whiteImage );
		nvrhi::ITexture* irrTex = R_SafeBindTex( GetImageAt( 7 ), globalImages->defaultUACIrradianceCube );
		nvrhi::ITexture* radCube1 = R_SafeBindCubeTex( GetImageAt( 8 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* radCube2 = R_SafeBindCubeTex( GetImageAt( 9 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* radCube3 = R_SafeBindCubeTex( GetImageAt( 10 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* depthCube1 = R_SafeBindCubeTex( GetImageAt( 12 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* depthCube2 = R_SafeBindCubeTex( GetImageAt( 13 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* depthCube3 = R_SafeBindCubeTex( GetImageAt( 14 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* shadowTex = R_SafeBindTex( GetImageAt( 5 ), globalImages->whiteImage );
		nvrhi::ITexture* jitterTex = R_SafeBindTex( GetImageAt( 6 ), globalImages->blueNoiseImage256 );
		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, brdfTex ),
				nvrhi::BindingSetItem::Texture_SRV( 4, ssaoTex ),
				nvrhi::BindingSetItem::Texture_SRV( 7, irrTex ),
				nvrhi::BindingSetItem::Texture_SRV( 8, radCube1 ),
				nvrhi::BindingSetItem::Texture_SRV( 9, radCube2 ),
				nvrhi::BindingSetItem::Texture_SRV( 10, radCube3 ),
				nvrhi::BindingSetItem::Texture_SRV( 12, depthCube1 ),
				nvrhi::BindingSetItem::Texture_SRV( 13, depthCube2 ),
				nvrhi::BindingSetItem::Texture_SRV( 14, depthCube3 ),
				nvrhi::BindingSetItem::Texture_SRV( 5, shadowTex ),
				nvrhi::BindingSetItem::Texture_SRV( 6, jitterTex ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 16, recordLightsBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 17, shadowRowsBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 18, lightPoolBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 19, zBinsBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 20, tileBitsBuffer ),
				// ---- TRACK F: the three default light images ( D39 ) ----
				nvrhi::BindingSetItem::Texture_SRV( 21, R_ForwardDefaultLightImage( 0 ) ),
				nvrhi::BindingSetItem::Texture_SRV( 22, R_ForwardDefaultLightImage( 1 ) ),
				nvrhi::BindingSetItem::Texture_SRV( 23, R_ForwardDefaultLightImage( 2 ) ),
				// ---- END TRACK F ----
				nvrhi::BindingSetItem::Texture_SRV( 24, R_ShadowCacheAtlasTexture() ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 28, lightFroxelRows ),
				nvrhi::BindingSetItem::Texture_SRV( 29, lightFroxelAtlas ),
				nvrhi::BindingSetItem::Texture_SRV( 25, brdfConeLut ? brdfConeLut : froxelDummyVolume ),
				nvrhi::BindingSetItem::Texture_SRV( 39, splatAtlasTex ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 40, splatTableBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 41, splatDetailTex )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = brdfTex;
			bindings[1].resourceHandle = ssaoTex;
			bindings[2].resourceHandle = irrTex;
			bindings[3].resourceHandle = radCube1;
			bindings[4].resourceHandle = radCube2;
			bindings[5].resourceHandle = radCube3;
			bindings[6].resourceHandle = depthCube1;
			bindings[7].resourceHandle = depthCube2;
			bindings[8].resourceHandle = depthCube3;
			bindings[9].resourceHandle = shadowTex;
			bindings[10].resourceHandle = jitterTex;
			bindings[11].resourceHandle = recordLightsBuffer;
			bindings[12].resourceHandle = shadowRowsBuffer;
			bindings[13].resourceHandle = lightPoolBuffer;
			bindings[14].resourceHandle = zBinsBuffer;
			bindings[15].resourceHandle = tileBitsBuffer;
			// ---- TRACK F: the three default light images ( D39 ) ----
			bindings[16].resourceHandle = R_ForwardDefaultLightImage( 0 );
			bindings[17].resourceHandle = R_ForwardDefaultLightImage( 1 );
			bindings[18].resourceHandle = R_ForwardDefaultLightImage( 2 );
			// ---- END TRACK F ----
			bindings[19].resourceHandle = R_ShadowCacheAtlasTexture();
			bindings[20].resourceHandle = lightFroxelRows;
			bindings[21].resourceHandle = lightFroxelAtlas;
			bindings[22].resourceHandle = brdfConeLut ? brdfConeLut : froxelDummyVolume;
			bindings[23].resourceHandle = splatAtlasTex;
			bindings[24].resourceHandle = splatTableBuf;
			bindings[25].resourceHandle = splatDetailTex;
		}

		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),					// material wrap
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler ),					// brdf lut, ssao
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),			// shadow compare
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_LinearBorderSampler ),					// light images
					nvrhi::BindingSetItem::Sampler( 4, commonPasses.m_PointWrapSampler )						// blue noise
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
				desc[3].bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				desc[3].bindings[3].resourceHandle = commonPasses.m_LinearBorderSampler;
				desc[3].bindings[4].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 4, commonPasses.m_PointWrapSampler )						// blue noise
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
				desc[3].bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				desc[3].bindings[3].resourceHandle = commonPasses.m_LinearBorderSampler;
				desc[3].bindings[4].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}

		// fog: 4 - update in-place (track V swaps froxelVolume between dummy and real volume)
		SetFogBindingSetInPlace( desc[4], froxelFogParms, froxelVolume, commonPasses.m_LinearClampSampler );
	}
	break;
	case BINDING_LAYOUT_FORWARD_SKINNED:
	{
		nvrhi::IBuffer* woundsBuf = GetEntityWoundsBuffer();
		nvrhi::ITexture* woundMaskTex = ( globalImages->woundCutoutMaskImage != nullptr && globalImages->woundCutoutMaskImage->GetTextureID() != nullptr )
										? ( nvrhi::ITexture* )globalImages->woundCutoutMaskImage->GetTextureID()
										: ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				viewUniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange ),
				nvrhi::BindingSetItem::PushConstants( RP_SURFLIGHTS_SLOT, sizeof( idVec4 ) ),	// F3: the per-draw lane
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1] = viewUniformsBindingSetItem;
			bindings[2].resourceHandle = currentJointBuffer;
			bindings[2].range = jointBufferRange;
			bindings[4].resourceHandle = woundsBuf;
			bindings[5].resourceHandle = woundMaskTex;
		}

		nvrhi::ITexture* matBumpTex = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* matSpecTex = R_SafeBindTex( GetImageAt( 1 ), globalImages->defaultRmaoImage );
		nvrhi::ITexture* matDiffTex = R_SafeBindTex( GetImageAt( 2 ), globalImages->whiteImage );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, matBumpTex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, matSpecTex ),
				nvrhi::BindingSetItem::Texture_SRV( 2, matDiffTex )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = matBumpTex;
			desc[1].bindings[1].resourceHandle = matSpecTex;
			desc[1].bindings[2].resourceHandle = matDiffTex;
		}

		nvrhi::ITexture* brdfTex = R_SafeBindTex( GetImageAt( 3 ), globalImages->brdfLutImage );
		nvrhi::ITexture* ssaoTex = R_SafeBindTex( GetImageAt( 4 ), globalImages->whiteImage );
		nvrhi::ITexture* irrTex = R_SafeBindTex( GetImageAt( 7 ), globalImages->defaultUACIrradianceCube );
		nvrhi::ITexture* radCube1 = R_SafeBindCubeTex( GetImageAt( 8 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* radCube2 = R_SafeBindCubeTex( GetImageAt( 9 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* radCube3 = R_SafeBindCubeTex( GetImageAt( 10 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* depthCube1 = R_SafeBindCubeTex( GetImageAt( 12 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* depthCube2 = R_SafeBindCubeTex( GetImageAt( 13 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* depthCube3 = R_SafeBindCubeTex( GetImageAt( 14 ), globalImages->defaultUACRadianceCube );
		nvrhi::ITexture* shadowTex = R_SafeBindTex( GetImageAt( 5 ), globalImages->whiteImage );
		nvrhi::ITexture* jitterTex = R_SafeBindTex( GetImageAt( 6 ), globalImages->blueNoiseImage256 );
		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, brdfTex ),
				nvrhi::BindingSetItem::Texture_SRV( 4, ssaoTex ),
				nvrhi::BindingSetItem::Texture_SRV( 7, irrTex ),
				nvrhi::BindingSetItem::Texture_SRV( 8, radCube1 ),
				nvrhi::BindingSetItem::Texture_SRV( 9, radCube2 ),
				nvrhi::BindingSetItem::Texture_SRV( 10, radCube3 ),
				nvrhi::BindingSetItem::Texture_SRV( 12, depthCube1 ),
				nvrhi::BindingSetItem::Texture_SRV( 13, depthCube2 ),
				nvrhi::BindingSetItem::Texture_SRV( 14, depthCube3 ),
				nvrhi::BindingSetItem::Texture_SRV( 5, shadowTex ),
				nvrhi::BindingSetItem::Texture_SRV( 6, jitterTex ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 16, recordLightsBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 17, shadowRowsBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 18, lightPoolBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 19, zBinsBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 20, tileBitsBuffer ),
				// ---- TRACK F: the three default light images ( D39 ) ----
				nvrhi::BindingSetItem::Texture_SRV( 21, R_ForwardDefaultLightImage( 0 ) ),
				nvrhi::BindingSetItem::Texture_SRV( 22, R_ForwardDefaultLightImage( 1 ) ),
				nvrhi::BindingSetItem::Texture_SRV( 23, R_ForwardDefaultLightImage( 2 ) ),
				// ---- END TRACK F ----
				nvrhi::BindingSetItem::Texture_SRV( 24, R_ShadowCacheAtlasTexture() ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 28, lightFroxelRows ),
				nvrhi::BindingSetItem::Texture_SRV( 29, lightFroxelAtlas ),
				nvrhi::BindingSetItem::Texture_SRV( 25, brdfConeLut ? brdfConeLut : froxelDummyVolume ),
				nvrhi::BindingSetItem::Texture_SRV( 39, splatAtlasTex ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 40, splatTableBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 41, splatDetailTex )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = brdfTex;
			bindings[1].resourceHandle = ssaoTex;
			bindings[2].resourceHandle = irrTex;
			bindings[3].resourceHandle = radCube1;
			bindings[4].resourceHandle = radCube2;
			bindings[5].resourceHandle = radCube3;
			bindings[6].resourceHandle = depthCube1;
			bindings[7].resourceHandle = depthCube2;
			bindings[8].resourceHandle = depthCube3;
			bindings[9].resourceHandle = shadowTex;
			bindings[10].resourceHandle = jitterTex;
			bindings[11].resourceHandle = recordLightsBuffer;
			bindings[12].resourceHandle = shadowRowsBuffer;
			bindings[13].resourceHandle = lightPoolBuffer;
			bindings[14].resourceHandle = zBinsBuffer;
			bindings[15].resourceHandle = tileBitsBuffer;
			// ---- TRACK F: the three default light images ( D39 ) ----
			bindings[16].resourceHandle = R_ForwardDefaultLightImage( 0 );
			bindings[17].resourceHandle = R_ForwardDefaultLightImage( 1 );
			bindings[18].resourceHandle = R_ForwardDefaultLightImage( 2 );
			// ---- END TRACK F ----
			bindings[19].resourceHandle = R_ShadowCacheAtlasTexture();
			bindings[20].resourceHandle = lightFroxelRows;
			bindings[21].resourceHandle = lightFroxelAtlas;
			bindings[22].resourceHandle = brdfConeLut ? brdfConeLut : froxelDummyVolume;
			bindings[23].resourceHandle = splatAtlasTex;
			bindings[24].resourceHandle = splatTableBuf;
			bindings[25].resourceHandle = splatDetailTex;
		}

		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 4, commonPasses.m_PointWrapSampler )						// blue noise
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
				desc[3].bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				desc[3].bindings[3].resourceHandle = commonPasses.m_LinearBorderSampler;
				desc[3].bindings[4].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 4, commonPasses.m_PointWrapSampler )						// blue noise
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
				desc[3].bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				desc[3].bindings[3].resourceHandle = commonPasses.m_LinearBorderSampler;
				desc[3].bindings[4].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}

		// fog: 4 - update in-place
		SetFogBindingSetInPlace( desc[4], froxelFogParms, froxelVolume, commonPasses.m_LinearClampSampler );
		// ---- END TRACK F ----
	}
	break;
	case BINDING_LAYOUT_TEXTURE_FOG:
	case BINDING_LAYOUT_TEXTURE_WINDSWAY_FOG:
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		nvrhi::ITexture* tex0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ISampler* samp0 = R_SafeBindSampler( GetImageAt( 0 ), globalImages->blackImage, samplerCache );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, tex0 )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = tex0;
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, samp0 )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = samp0;
		}

		// fog: 3 - written whole on every call ( see BINDING_LAYOUT_FORWARD )
		desc[3].bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, froxelFogParms ),
			nvrhi::BindingSetItem::Texture_SRV( 15, froxelVolume ),
			nvrhi::BindingSetItem::Sampler( 5, commonPasses.m_LinearClampSampler )
		};
	}
	break;
	// ---- TRACK T ( WP-T1 ) ----
	case BINDING_LAYOUT_TEXTURE_SOFT:
	case BINDING_LAYOUT_TEXTURE_SOFT_FOG:
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings = { uniformsBindingSetItem };
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		nvrhi::ITexture* softTex0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ISampler* softSamp0 = R_SafeBindSampler( GetImageAt( 0 ), globalImages->blackImage, samplerCache );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings = { nvrhi::BindingSetItem::Texture_SRV( 0, softTex0 ) };
		}
		else
		{
			desc[1].bindings[0].resourceHandle = softTex0;
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings = { nvrhi::BindingSetItem::Sampler( 0, softSamp0 ) };
		}
		else
		{
			desc[2].bindings[0].resourceHandle = softSamp0;
		}

		int softSetIndex = 3;
		if( type == BINDING_LAYOUT_TEXTURE_SOFT_FOG )
		{
			desc[3].bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 1, froxelFogParms ),
				nvrhi::BindingSetItem::Texture_SRV( 15, froxelVolume ),
				nvrhi::BindingSetItem::Sampler( 5, commonPasses.m_LinearClampSampler )
			};
			softSetIndex = 4;
		}

		// written whole every call so _cszBuffer resize / supersample rebuilds are always picked up
		nvrhi::ITexture* softHiZ = ( globalImages->hierarchicalZbufferImage != NULL ) ? globalImages->hierarchicalZbufferImage->GetTextureHandle().Get() : NULL;
		if( softHiZ == NULL )
		{
			softHiZ = ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
		}
		desc[softSetIndex].bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 2, softParticleParms ),
			nvrhi::BindingSetItem::Texture_SRV( 16, softHiZ )
		};
	}
	break;
	// ---- END TRACK T ----
	// ---- WP-E1 ( Wave 2C ) + WP-EMISSIVE + WP-SFX2: unskinned, skinned, and soft+emissive stage variants (t0 base colour, t1 specular mask) ----
	case BINDING_LAYOUT_TEXTURE_EMISSIVE:
	case BINDING_LAYOUT_TEXTURE_EMISSIVE_FOG:
	case BINDING_LAYOUT_TEXTURE_EMISSIVE_SKINNED:
	case BINDING_LAYOUT_TEXTURE_EMISSIVE_SKINNED_FOG:
	case BINDING_LAYOUT_TEXTURE_EMISSIVE_SOFT:
	case BINDING_LAYOUT_TEXTURE_EMISSIVE_SOFT_FOG:
	{
		const bool skinned = ( type == BINDING_LAYOUT_TEXTURE_EMISSIVE_SKINNED || type == BINDING_LAYOUT_TEXTURE_EMISSIVE_SKINNED_FOG );
		const bool fog = ( type == BINDING_LAYOUT_TEXTURE_EMISSIVE_FOG || type == BINDING_LAYOUT_TEXTURE_EMISSIVE_SKINNED_FOG || type == BINDING_LAYOUT_TEXTURE_EMISSIVE_SOFT_FOG );
		const bool soft = ( type == BINDING_LAYOUT_TEXTURE_EMISSIVE_SOFT || type == BINDING_LAYOUT_TEXTURE_EMISSIVE_SOFT_FOG );

		if( skinned )
		{
			if( desc[0].bindings.empty() )
			{
				desc[0].bindings =
				{
					uniformsBindingSetItem,
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
				};
			}
			else
			{
				desc[0].bindings[0] = uniformsBindingSetItem;
				desc[0].bindings[1].resourceHandle = currentJointBuffer;
				desc[0].bindings[1].range = jointBufferRange;
			}
		}
		else
		{
			if( desc[0].bindings.empty() )
			{
				desc[0].bindings = { uniformsBindingSetItem };
			}
			else
			{
				desc[0].bindings[0] = uniformsBindingSetItem;
			}
		}

		nvrhi::ITexture* emTex0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ITexture* emTex1 = R_SafeBindTex( GetImageAt( 1 ), globalImages->blackImage );
		nvrhi::ISampler* emSamp0 = R_SafeBindSampler( GetImageAt( 0 ), globalImages->blackImage, samplerCache );
		desc[1].bindings =
		{
			nvrhi::BindingSetItem::Texture_SRV( 0, emTex0 ),
			nvrhi::BindingSetItem::Texture_SRV( 1, emTex1 )
		};

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings = { nvrhi::BindingSetItem::Sampler( 0, emSamp0 ) };
		}
		else
		{
			desc[2].bindings[0].resourceHandle = emSamp0;
		}

		int nextSetIndex = 3;
		if( fog )
		{
			desc[3].bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 1, froxelFogParms ),
				nvrhi::BindingSetItem::Texture_SRV( 15, froxelVolume ),
				nvrhi::BindingSetItem::Sampler( 5, commonPasses.m_LinearClampSampler )
			};
			nextSetIndex = 4;
		}
		if( soft )
		{
			nvrhi::ITexture* softHiZ = ( globalImages->hierarchicalZbufferImage != NULL ) ? globalImages->hierarchicalZbufferImage->GetTextureHandle().Get() : NULL;
			if( softHiZ == NULL )
			{
				softHiZ = ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
			}
			desc[nextSetIndex].bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 2, softParticleParms ),
				nvrhi::BindingSetItem::Texture_SRV( 16, softHiZ )
			};
		}
	}
	break;
	// ---- END WP-E1 / WP-EMISSIVE / WP-SFX2 ----
	// ---- TRACK K ( WP-K4 ): the G-buffer's ROUGHNESS program ( RenderProgs.cpp ). Written whole every call; the program is
	// bound only while the pass exists ( DrawSingleInteraction ), so its census buffer is there ----
	case BINDING_LAYOUT_SSR_GBUFFER:
	case BINDING_LAYOUT_SSR_GBUFFER_SKINNED:
	case BINDING_LAYOUT_SSR_CENSUS:
	case BINDING_LAYOUT_SSR_CENSUS_SKINNED:
	{
		const bool census = ( type == BINDING_LAYOUT_SSR_CENSUS || type == BINDING_LAYOUT_SSR_CENSUS_SKINNED );
		nvrhi::IBuffer* woundsBuf = GetEntityWoundsBuffer();
		nvrhi::ITexture* woundMaskTex = ( globalImages->woundCutoutMaskImage != nullptr && globalImages->woundCutoutMaskImage->GetTextureID() != nullptr )
										? ( nvrhi::ITexture* )globalImages->woundCutoutMaskImage->GetTextureID()
										: ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		if( type == BINDING_LAYOUT_SSR_GBUFFER_SKINNED || type == BINDING_LAYOUT_SSR_CENSUS_SKINNED )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				viewUniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex )
			};
		}
		else
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				viewUniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex )
			};
		}
		nvrhi::ITexture* ssrBump = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* ssrSpec = R_SafeBindTex( GetImageAt( 1 ), globalImages->defaultRmaoImage );
		nvrhi::ITexture* ssrDiff = R_SafeBindTex( GetImageAt( 2 ), globalImages->whiteImage );
		nvrhi::ISampler* ssrBumpSamp = R_SafeBindSampler( GetImageAt( 0 ), globalImages->flatNormalMap, samplerCache );
		desc[1].bindings =
		{
			nvrhi::BindingSetItem::Texture_SRV( 0, ssrBump ),
			nvrhi::BindingSetItem::Texture_SRV( 1, ssrSpec ),
			nvrhi::BindingSetItem::Texture_SRV( 2, ssrDiff )
		};
		// s0 the normal image's own sampler, as the plain G-buffer program binds it; s1 the forward's material sampler
		desc[2].bindings =
		{
			nvrhi::BindingSetItem::Sampler( 0, ssrBumpSamp ),
			nvrhi::BindingSetItem::Sampler( 1, R_UsePixelatedLook() ? commonPasses.m_PointWrapSampler : commonPasses.m_AnisotropicWrapSampler )
		};
		if( census )
		{
			desc[3].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, ( nvrhi::ITexture* )globalImages->brdfLutImage->GetTextureID() ),
				nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampSampler ),
				nvrhi::BindingSetItem::RawBuffer_UAV( 0, ssrPass != NULL ? ssrPass->GetCensusBuffer() : NULL )
			};
		}
		// WP-RR11: worldSplatLayout in Set 3 (SSR_GBUFFER*) or Set 4 (SSR_CENSUS*)
		desc[census ? 4 : 3].bindings =
		{
			nvrhi::BindingSetItem::Texture_SRV( 39, splatAtlasTex ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 40, splatTableBuf ),
			nvrhi::BindingSetItem::Texture_SRV( 41, splatDetailTex ),
			nvrhi::BindingSetItem::Sampler( 7, commonPasses.m_LinearClampSampler ),
			nvrhi::BindingSetItem::Sampler( 8, splatWrapSampler )
		};
	}
	break;
	// ---- TRACK K end ----
	// ---- WP-DEC1 ( Wave 3A / H5 ): decalNormals G-buffer stamp ( normal t0, mask t1, optional prev _currentNormals scratch t2 ) ----
	case BINDING_LAYOUT_DECAL_NORMALS:
	case BINDING_LAYOUT_DECAL_NORMALS_SKINNED:
	case BINDING_LAYOUT_DECAL_NORMALS_RMW:
	case BINDING_LAYOUT_DECAL_NORMALS_RMW_SKINNED:
	{
		const bool rmw = ( type == BINDING_LAYOUT_DECAL_NORMALS_RMW || type == BINDING_LAYOUT_DECAL_NORMALS_RMW_SKINNED );
		if( type == BINDING_LAYOUT_DECAL_NORMALS_SKINNED || type == BINDING_LAYOUT_DECAL_NORMALS_RMW_SKINNED )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			desc[0].bindings = { uniformsBindingSetItem };
		}
		nvrhi::ITexture* decalNorm = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* decalMask = R_SafeBindTex( GetImageAt( 1 ), globalImages->whiteImage );
		nvrhi::ISampler* decalNormSamp = R_SafeBindSampler( GetImageAt( 0 ), globalImages->flatNormalMap, samplerCache );
		nvrhi::ISampler* decalMaskSamp = R_SafeBindSampler( GetImageAt( 1 ), globalImages->whiteImage, samplerCache );
		desc[1].bindings =
		{
			nvrhi::BindingSetItem::Texture_SRV( 0, decalNorm ),
			nvrhi::BindingSetItem::Texture_SRV( 1, decalMask )
		};
		if( rmw )
		{
			nvrhi::ITexture* prevTex = decalNormalsScratch.Get() != nullptr ? decalNormalsScratch.Get() : ( nvrhi::ITexture* )globalImages->flatNormalMap->GetTextureID();
			desc[1].bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 2, prevTex ) );
		}
		desc[2].bindings =
		{
			nvrhi::BindingSetItem::Sampler( 0, decalNormSamp ),
			nvrhi::BindingSetItem::Sampler( 1, decalMaskSamp )
		};
	}
	break;
	// ---- END WP-DEC1 ----
	case BINDING_LAYOUT_TEXTURE_SKINNED_FOG:
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}

		nvrhi::ITexture* tex0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ISampler* samp0 = R_SafeBindSampler( GetImageAt( 0 ), globalImages->blackImage, samplerCache );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, tex0 )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = tex0;
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, samp0 )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = samp0;
		}

		// fog: 3 - written whole on every call ( see BINDING_LAYOUT_FORWARD )
		desc[3].bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, froxelFogParms ),
			nvrhi::BindingSetItem::Texture_SRV( 15, froxelVolume ),
			nvrhi::BindingSetItem::Sampler( 5, commonPasses.m_LinearClampSampler )
		};
	}
	break;
	case BINDING_LAYOUT_TEXGEN_FOG:
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		nvrhi::ITexture* tex0 = R_SafeBindTex( GetImageAt( 0 ), globalImages->blackImage );
		nvrhi::ISampler* samp0 = R_SafeBindSampler( GetImageAt( 0 ), globalImages->blackImage, samplerCache );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, tex0 )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = tex0;
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, samp0 )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = samp0;
		}

		// fog: 3 - written whole on every call ( see BINDING_LAYOUT_FORWARD )
		desc[3].bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, froxelFogParms ),
			nvrhi::BindingSetItem::Texture_SRV( 15, froxelVolume ),
			nvrhi::BindingSetItem::Sampler( 5, commonPasses.m_LinearClampSampler )
		};
	}
	break;
	case BINDING_LAYOUT_INTERACTION_SM_FOG:
	{
		// renderparms: 0
		nvrhi::IBuffer* woundsBuf = GetEntityWoundsBuffer();
		nvrhi::ITexture* woundMaskTex = ( globalImages->woundCutoutMaskImage != nullptr && globalImages->woundCutoutMaskImage->GetTextureID() != nullptr )
										? ( nvrhi::ITexture* )globalImages->woundCutoutMaskImage->GetTextureID()
										: ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				viewUniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1] = viewUniformsBindingSetItem;
			desc[0].bindings[2].resourceHandle = woundsBuf;
			desc[0].bindings[3].resourceHandle = woundMaskTex;
		}

		// materials: 1
		nvrhi::ITexture* matBumpTex = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* matSpecTex = R_SafeBindTex( GetImageAt( 1 ), globalImages->defaultRmaoImage );
		nvrhi::ITexture* matDiffTex = R_SafeBindTex( GetImageAt( 2 ), globalImages->whiteImage );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, matBumpTex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, matSpecTex ),
				nvrhi::BindingSetItem::Texture_SRV( 2, matDiffTex )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = matBumpTex;
			bindings[1].resourceHandle = matSpecTex;
			bindings[2].resourceHandle = matDiffTex;
		}

		// light projection: 2
		nvrhi::ITexture* falloffTex = R_SafeBindTex( GetImageAt( 3 ), globalImages->whiteImage );
		nvrhi::ITexture* projTex = R_SafeBindTex( GetImageAt( 4 ), globalImages->whiteImage );
		nvrhi::ITexture* shadowTex = R_SafeBindTex( GetImageAt( 5 ), globalImages->whiteImage );
		nvrhi::ITexture* jitterTex = R_SafeBindTex( GetImageAt( 6 ), globalImages->blueNoiseImage256 );
		if( desc[2].bindings.empty() )
		{
			auto& bindings = desc[2].bindings;
			bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, falloffTex ),
				nvrhi::BindingSetItem::Texture_SRV( 4, projTex ),
				nvrhi::BindingSetItem::Texture_SRV( 5, shadowTex ),
				nvrhi::BindingSetItem::Texture_SRV( 6, jitterTex ),
				nvrhi::BindingSetItem::Texture_SRV( 7, R_ShadowCacheAtlasTexture() )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = falloffTex;
			bindings[1].resourceHandle = projTex;
			bindings[2].resourceHandle = shadowTex;
			bindings[3].resourceHandle = jitterTex;
			bindings[4].resourceHandle = R_ShadowCacheAtlasTexture();
		}

		// samplers: 3
		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}

		// fog: 4 - update in-place
		SetFogBindingSetInPlace( desc[4], froxelFogParms, froxelVolume, commonPasses.m_LinearClampSampler );
	}
	break;
	case BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG:
	{
		// renderparms: 0
		nvrhi::IBuffer* woundsBuf = GetEntityWoundsBuffer();
		nvrhi::ITexture* woundMaskTex = ( globalImages->woundCutoutMaskImage != nullptr && globalImages->woundCutoutMaskImage->GetTextureID() != nullptr )
										? ( nvrhi::ITexture* )globalImages->woundCutoutMaskImage->GetTextureID()
										: ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				viewUniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, woundsBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 38, woundMaskTex )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1] = viewUniformsBindingSetItem;
			bindings[2].resourceHandle = currentJointBuffer;
			bindings[2].range = jointBufferRange;
			bindings[3].resourceHandle = woundsBuf;
			bindings[4].resourceHandle = woundMaskTex;
		}

		// materials: 1
		nvrhi::ITexture* matBumpTex = R_SafeBindTex( GetImageAt( 0 ), globalImages->flatNormalMap );
		nvrhi::ITexture* matSpecTex = R_SafeBindTex( GetImageAt( 1 ), globalImages->defaultRmaoImage );
		nvrhi::ITexture* matDiffTex = R_SafeBindTex( GetImageAt( 2 ), globalImages->whiteImage );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, matBumpTex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, matSpecTex ),
				nvrhi::BindingSetItem::Texture_SRV( 2, matDiffTex )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = matBumpTex;
			bindings[1].resourceHandle = matSpecTex;
			bindings[2].resourceHandle = matDiffTex;
		}

		// light projection: 2
		nvrhi::ITexture* falloffTex = R_SafeBindTex( GetImageAt( 3 ), globalImages->whiteImage );
		nvrhi::ITexture* projTex = R_SafeBindTex( GetImageAt( 4 ), globalImages->whiteImage );
		nvrhi::ITexture* shadowTex = R_SafeBindTex( GetImageAt( 5 ), globalImages->whiteImage );
		nvrhi::ITexture* jitterTex = R_SafeBindTex( GetImageAt( 6 ), globalImages->blueNoiseImage256 );
		if( desc[2].bindings.empty() )
		{
			auto& bindings = desc[2].bindings;
			bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, falloffTex ),
				nvrhi::BindingSetItem::Texture_SRV( 4, projTex ),
				nvrhi::BindingSetItem::Texture_SRV( 5, shadowTex ),
				nvrhi::BindingSetItem::Texture_SRV( 6, jitterTex ),
				nvrhi::BindingSetItem::Texture_SRV( 7, R_ShadowCacheAtlasTexture() )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = falloffTex;
			bindings[1].resourceHandle = projTex;
			bindings[2].resourceHandle = shadowTex;
			bindings[3].resourceHandle = jitterTex;
			bindings[4].resourceHandle = R_ShadowCacheAtlasTexture();
		}

		// samplers: 3
		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}

		// fog: 4 - update in-place
		SetFogBindingSetInPlace( desc[4], froxelFogParms, froxelVolume, commonPasses.m_LinearClampSampler );
	}
	break;
	default:
	{
		common->FatalError( "Invalid binding set %d\n", renderProgManager.BindingLayoutType() );
	}
	break;
	}
}

