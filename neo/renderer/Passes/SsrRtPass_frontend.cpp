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
#include <precompiled.h>
#pragma hdrstop

#include "SsrRtPass.h"
#include "VolumetricFogPass.h"
#include "../RenderWorld_local.h"
#include "../Model_local.h"
#include "../RenderBackend.h"
#include "sys/DeviceManager.h"

#include <nvrhi/utils.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits.h>
#include <new>

#include "SsrRtPass_local.h"

// =========================================================================
// Frontend Cache & Payload Reclamation State
// =========================================================================

struct ssrRtFeSurfMeta_t
{
	int					origSurfIdx;
	uint32				localSurfIdx;
	const idMaterial*	shader;
	bool				hasSky;
	bool				isDynamic;
	bool				guiSensitive;
};

struct ssrRtFeModel_t
{
	uint64								modelId;
	uint32								geomGen;
	const idMaterial*					customShader;
	const idDeclSkin*					customSkin;
	uint32								numRtSurfaces;
	bool								hasAnyGeometry;
	bool								hasAnyDynamic;
	bool								hasAnyGuiSensitive;
	bool								confirmed;
	uint64								sentSeq;
	idList<ssrRtFeSurfMeta_t, TAG_RENDER>	surfMeta;
};

struct ssrRtFeAnimPoseEntry_t
{
	int						entityUniqueId;
	const idRenderModel*	rtSource;
	uint32					geomGen;
	int						numJoints;
	uint64					poseVersion;
	uint64					poseHash;
	uint64					lastUsedGatherSeq;
};

static ssrRtPayloadBox_t*			s_FramePayloadHeads[NUM_FRAME_DATA];
static int							s_CurrentSmpSlot = 0;

static idList<ssrRtFeModel_t*, TAG_RENDER>			s_FeModels;
static idHashIndex									s_FeModelHash;
static idList<ssrRtFeAnimPoseEntry_t, TAG_RENDER>	s_FeAnimPoses;
static idHashIndex									s_FeAnimPoseHash;
static idList<ssrRtBuiltKey_t, TAG_RENDER>			s_PublishedConfirmations;
static uint64								s_FeWorldKey = 0;
static int									s_FeWorldSerial = -1;
static uint64								s_FeEpoch = 0;
static bool									s_FeDecalBrushBlend = false;
static uint64								s_FeGatherSeq = 1;

struct ssrRtLightCand_t
{
	ssrRtLightSnapshot_t	snap;
	uint32					areaBitsOffset;
	float					distSq;
};

struct ssrRtLightOrder_t
{
	float	distSq;
	int		idx;
};

struct ssrRtAnimCand_t
{
	idRenderEntityLocal*	edef;
	int						homeArea;
	float					distSq;
	bool					isPlayerSuppressed;
};

// Persistent frontend gather scratch (reused with SetNum(0) while active, Clear()'d when disabled/reclaimed -> 0 B idle)
struct ssrRtFeScratch_t
{
	idList<ssrRtPayloadBox_t*, TAG_RENDER>	newPayloads;
	idList<ssrRtInstSnapshot_t, TAG_RENDER>	instances;
	idList<uint32, TAG_RENDER>				instAreas;
	idList<uint32, TAG_RENDER>				dynSurfMap;
	idList<ssrRtSurfaceEval_t, TAG_RENDER>	dynSurfaces;
	idList<ssrRtInterEval_t, TAG_RENDER>	dynInters;
	idList<ssrRtStageEval_t, TAG_RENDER>	dynStages;
	idList<float, TAG_RENDER>				scratchRegs;
	idList<uint32, TAG_RENDER>				lightAreaPool;
	idList<ssrRtLightCand_t, TAG_RENDER>	regLightCands;
	idList<ssrRtLightCand_t, TAG_RENDER>	blendLightCands;
	idList<ssrRtLightOrder_t, TAG_RENDER>	lightOrder;
	idList<int, TAG_RENDER>					entitySeenStamp;
	idList<int, TAG_RENDER>					lightSeenStamp;
	idList<uint32, TAG_RENDER>				tempInstAreas;
	idList<uint32, TAG_RENDER>				lightAreaMask;
	idList<ssrRtAnimCand_t, TAG_RENDER>		animReadyCands;
	idList<ssrRtAnimCand_t, TAG_RENDER>		animOffscreenCands;
	idList<idJointMat, TAG_RENDER>			animJoints;
	idList<idJointMat, TAG_RENDER>			sibJointsStorage;
	int										seenStamp = 0;

	void Clear()
	{
		newPayloads.Clear();
		instances.Clear();
		instAreas.Clear();
		dynSurfMap.Clear();
		dynSurfaces.Clear();
		dynInters.Clear();
		dynStages.Clear();
		scratchRegs.Clear();
		lightAreaPool.Clear();
		regLightCands.Clear();
		blendLightCands.Clear();
		lightOrder.Clear();
		entitySeenStamp.Clear();
		lightSeenStamp.Clear();
		tempInstAreas.Clear();
		lightAreaMask.Clear();
		animReadyCands.Clear();
		animOffscreenCands.Clear();
		animJoints.Clear();
		sibJointsStorage.Clear();
		seenStamp = 0;
	}
};

static ssrRtFeScratch_t	s_FeScratch;
static bool				s_FeScratchAllocated = false;

static void R_SsrRtClearFeScratch()
{
	if( s_FeScratchAllocated )
	{
		s_FeScratch.Clear();
		s_FeScratchAllocated = false;
	}
	s_FeAnimPoses.Clear();
	s_FeAnimPoseHash.Clear();
}

// =========================================================================
// Helper Functions
// =========================================================================

static uint64 SsrRtHashBytes64( uint64 h, const void* data, size_t len )
{
	const uint8* p = static_cast<const uint8*>( data );
	size_t i = 0;
	for( ; i + sizeof( uint64 ) <= len; i += sizeof( uint64 ) )
	{
		uint64 w = 0ull;
		memcpy( &w, p + i, sizeof( w ) );
		h ^= w;
		h *= 1099511628211ull;
	}
	for( ; i < len; ++i )
	{
		h ^= p[i];
		h *= 1099511628211ull;
	}
	h ^= h >> 33;
	h *= 0xff51afd7ed558ccdull;
	h ^= h >> 33;
	return h;
}

static int RtBlendCode( uint64 factor, bool source )
{
	if( source )
	{
		switch( factor )
		{
			case GLS_SRCBLEND_ZERO:					return SSR_RT_BLEND_ZERO;
			case GLS_SRCBLEND_ONE:					return SSR_RT_BLEND_ONE;
			case GLS_SRCBLEND_DST_COLOR:			return SSR_RT_BLEND_OTHER_COLOR;
			case GLS_SRCBLEND_ONE_MINUS_DST_COLOR:	return SSR_RT_BLEND_ONE_MINUS_OTHER_COLOR;
			case GLS_SRCBLEND_SRC_ALPHA:			return SSR_RT_BLEND_SRC_ALPHA;
			case GLS_SRCBLEND_ONE_MINUS_SRC_ALPHA:	return SSR_RT_BLEND_ONE_MINUS_SRC_ALPHA;
			default:								return -1;
		}
	}
	switch( factor )
	{
		case GLS_DSTBLEND_ZERO:					return SSR_RT_BLEND_ZERO;
		case GLS_DSTBLEND_ONE:					return SSR_RT_BLEND_ONE;
		case GLS_DSTBLEND_SRC_COLOR:			return SSR_RT_BLEND_OTHER_COLOR;
		case GLS_DSTBLEND_ONE_MINUS_SRC_COLOR:	return SSR_RT_BLEND_ONE_MINUS_OTHER_COLOR;
		case GLS_DSTBLEND_SRC_ALPHA:			return SSR_RT_BLEND_SRC_ALPHA;
		case GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA:	return SSR_RT_BLEND_ONE_MINUS_SRC_ALPHA;
		default:								return -1;
	}
}

static int RtBlendWord( uint64 bits )
{
	if( ( bits & GLS_BLENDOP_BITS ) != GLS_BLENDOP_ADD )
	{
		return -1;
	}
	const int src = RtBlendCode( bits & GLS_SRCBLEND_BITS, true );
	const int dst = RtBlendCode( bits & GLS_DSTBLEND_BITS, false );
	if( src < 0 || dst < 0 )
	{
		return -1;
	}
	const int mask = ( ( bits & GLS_REDMASK ) ? 1 : 0 ) | ( ( bits & GLS_GREENMASK ) ? 2 : 0 ) | ( ( bits & GLS_BLUEMASK ) ? 4 : 0 );
	return src | ( dst << 4 ) | ( mask << 8 );
}

static uint32 RtSamplerCode( idImage* image )
{
	if( image == NULL )
	{
		return 0u;
	}
	const nvrhi::SamplerDesc* desc = image->GetSamplerDesc();
	if( desc == NULL || desc->addressU == nvrhi::SamplerAddressMode::Repeat || desc->addressU == nvrhi::SamplerAddressMode::Wrap )
	{
		return 0u;
	}
	if( desc->addressU == nvrhi::SamplerAddressMode::ClampToBorder || desc->addressU == nvrhi::SamplerAddressMode::Border )
	{
		return ( desc->borderColor.a < 0.5f ) ? 3u : 1u;
	}
	return 2u;
}

static void RtEvalStageMatrix( const shaderStage_t* stage, const float* regs, idVec4& S, idVec4& T )
{
	if( stage->texture.hasMatrix )
	{
		S.Set( regs[stage->texture.matrix[0][0]], regs[stage->texture.matrix[0][1]], 0.0f, regs[stage->texture.matrix[0][2]] );
		T.Set( regs[stage->texture.matrix[1][0]], regs[stage->texture.matrix[1][1]], 0.0f, regs[stage->texture.matrix[1][2]] );
		if( S.w < -40.0f || S.w > 40.0f )
		{
			S.w -= idMath::Ftoi( S.w );
		}
		if( T.w < -40.0f || T.w > 40.0f )
		{
			T.w -= idMath::Ftoi( T.w );
		}
	}
	else
	{
		S.Set( 1.0f, 0.0f, 0.0f, 0.0f );
		T.Set( 0.0f, 1.0f, 0.0f, 0.0f );
	}
}

static void RtEvalStageColor( const shaderStage_t* stage, const float* regs, idVec4& color )
{
	for( int i = 0; i < 4; i++ )
	{
		color[i] = idMath::ClampFloat( 0.0f, 1.0f, regs[stage->color.registers[i]] );
	}
}

static bool SsrRtShaderHasAlphaStage( const idMaterial* shader )
{
	for( int st = 0; st < shader->GetNumStages(); st++ )
	{
		if( shader->GetStage( st )->hasAlphaTest )
		{
			return true;
		}
	}
	return false;
}

static bool SsrRtShaderHasSkyStage( const idMaterial* shader )
{
	for( int st = 0; st < shader->GetNumStages(); st++ )
	{
		const shaderStage_t* stage = shader->GetStage( st );
		if( stage->lighting == SL_AMBIENT && ( stage->texture.texgen == TG_SKYBOX_CUBE || stage->texture.texgen == TG_WOBBLESKY_CUBE ) )
		{
			return true;
		}
	}
	return false;
}

static const float* SsrRtEvaluateShaderRegs( const idMaterial* shader, const renderEntity_t& parms, const renderView_t& view, const emissivePanel_t* emissivePanel, idList<float, TAG_RENDER>& scratchRegs )
{
	if( shader->ConstantRegisters() != NULL && parms.referenceShader == NULL && emissivePanel == NULL )
	{
		return shader->ConstantRegisters();
	}
	const int numRegs = Max( 1, shader->GetNumRegisters() );
	if( scratchRegs.Num() < numRegs )
	{
		scratchRegs.SetNum( numRegs );
	}
	const float* surfaceParms = parms.shaderParms;
	float generatedParms[MAX_ENTITY_SHADER_PARMS];
	if( parms.referenceShader != NULL )
	{
		float refRegs[MAX_EXPRESSION_REGISTERS];
		parms.referenceShader->EvaluateRegisters( refRegs, parms.shaderParms, view.shaderParms, view.time[parms.timeGroup] * 0.001f, parms.referenceSound );
		const shaderStage_t* refStage = parms.referenceShader->GetStage( 0 );
		memcpy( generatedParms, parms.shaderParms, sizeof( generatedParms ) );
		if( refStage != NULL )
		{
			generatedParms[0] = refRegs[refStage->color.registers[0]];
			generatedParms[1] = refRegs[refStage->color.registers[1]];
			generatedParms[2] = refRegs[refStage->color.registers[2]];
		}
		surfaceParms = generatedParms;
	}
	if( emissivePanel != NULL )
	{
		if( surfaceParms != generatedParms )
		{
			memcpy( generatedParms, parms.shaderParms, sizeof( generatedParms ) );
		}
		generatedParms[0] = emissivePanel->color.x;
		generatedParms[1] = emissivePanel->color.y;
		generatedParms[2] = emissivePanel->color.z;
		generatedParms[SHADERPARM_EMISSIVE_SCALE] = emissivePanel->scale - 1.0f;
		generatedParms[SHADERPARM_EMISSIVE_BAKE] = emissivePanel->bake - 1.0f;
		surfaceParms = generatedParms;
	}
	shader->EvaluateRegisters( scratchRegs.Ptr(), surfaceParms, view.shaderParms, view.time[parms.timeGroup] * 0.001f, parms.referenceSound );
	return scratchRegs.Ptr();
}

static void SsrRtEvaluateSurfaceFrontend(
	const idMaterial* shader,
	const renderEntity_t& parms,
	const renderView_t& view,
	const float* regs,
	bool drawn,
	bool isDynamic,
	idList<ssrRtInterEval_t, TAG_RENDER>& outInters,
	idList<ssrRtStageEval_t, TAG_RENDER>& outStages,
	ssrRtSurfaceEval_t& outSurf )
{
	outSurf.flags = 0u;
	outSurf.spectrum = ( uint32 )shader->Spectrum();
	outSurf.isDynamic = isDynamic;
	outSurf.hasAlpha = false;
	outSurf.alpha.image = NULL;
	outSurf.alpha.samplerCode = 0u;
	outSurf.alpha.s.Zero();
	outSurf.alpha.t.Zero();
	outSurf.alpha.parms.Zero();
	outSurf.hasDualLayer = false;
	memset( &outSurf.dualLayer, 0, sizeof( outSurf.dualLayer ) );
	outSurf.firstInter = ( uint32 )outInters.Num();
	outSurf.numInter = 0u;
	outSurf.firstStage = ( uint32 )outStages.Num();
	outSurf.numStages = 0u;
	outSurf.decalRoughness = ( shader->TestMaterialFlag( MF_DECAL_NORMALS ) && shader->GetDecalRoughness() >= 0.0f ) ? shader->GetDecalRoughness() : -1.0f;

	const materialCoverage_t cov = shader->Coverage();
	bool anyStageOn = false;
	for( int st = 0; st < shader->GetNumStages(); st++ )
	{
		if( regs[shader->GetStage( st )->conditionRegister] != 0.0f )
		{
			anyStageOn = true;
			break;
		}
	}

	if( cov == MC_PERFORATED )
	{
		bool tested = false;
		for( int st = 0; st < shader->GetNumStages(); st++ )
		{
			const shaderStage_t* stage = shader->GetStage( st );
			if( !stage->hasAlphaTest || regs[stage->conditionRegister] == 0.0f )
			{
				continue;
			}
			tested = true;
			if( regs[stage->color.registers[3]] <= 0.0f )
			{
				continue;
			}
			outSurf.hasAlpha = true;
			outSurf.alpha.image = ( stage->texture.image != NULL ) ? stage->texture.image : globalImages->whiteImage;
			outSurf.alpha.samplerCode = RtSamplerCode( stage->texture.image );
			float matrix[16];
			RB_GetShaderTextureMatrix( regs, &stage->texture, matrix );
			if( stage->texture.hasMatrix )
			{
				outSurf.alpha.s.Set( matrix[0], matrix[4], 0.0f, matrix[12] );
				outSurf.alpha.t.Set( matrix[1], matrix[5], 0.0f, matrix[13] );
			}
			else
			{
				outSurf.alpha.s.Set( 1.0f, 0.0f, 0.0f, 0.0f );
				outSurf.alpha.t.Set( 0.0f, 1.0f, 0.0f, 0.0f );
			}
			outSurf.alpha.parms.Set( regs[stage->alphaTestRegister], regs[stage->color.registers[3]], 0.0f, 0.0f );
			break;
		}
		if( !outSurf.hasAlpha && tested )
		{
			outSurf.hasAlpha = true;
			outSurf.alpha.image = globalImages->whiteImage;
			outSurf.alpha.samplerCode = 0u;
			outSurf.alpha.s.Set( 1.0f, 0.0f, 0.0f, 0.0f );
			outSurf.alpha.t.Set( 0.0f, 1.0f, 0.0f, 0.0f );
			outSurf.alpha.parms.Set( 2.0f, 1.0f, 1.0f, 0.0f );
		}
	}

	if( drawn && anyStageOn && cov != MC_TRANSLUCENT )
	{
		ssrRtInterEval_t cur;
		cur.bump = NULL;
		cur.diffuse = NULL;
		cur.specular = NULL;
		cur.isSsr = false;
		cur.interFlags = 0u;
		cur.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f );
		cur.bumpS.Zero();
		cur.bumpT.Zero();
		cur.diffuseS.Zero();
		cur.diffuseT.Zero();
		cur.specularS.Zero();
		cur.specularT.Zero();
		cur.diffuseColor.Zero();
		cur.specularColor.Zero();
		stageVertexColor_t vcMode = SVC_IGNORE;

		auto emitInter = [&]()
		{
			if( cur.bump == NULL )
			{
				return;
			}
			idImage* d = ( cur.diffuse != NULL ) ? cur.diffuse : globalImages->blackDiffuseImage;
			idImage* sp = ( cur.specular != NULL ) ? cur.specular : globalImages->defaultRmaoImage;
			const bool diffuseBlack = ( d == globalImages->blackImage ) || ( cur.diffuseColor.x <= 0.0f && cur.diffuseColor.y <= 0.0f && cur.diffuseColor.z <= 0.0f );
			const bool spFallback = ( sp == globalImages->blackImage || sp == globalImages->defaultRmaoImage || sp->IsDefaulted() );
			const bool specularBlack = spFallback || ( cur.specularColor.x <= 0.0f && cur.specularColor.y <= 0.0f && cur.specularColor.z <= 0.0f );
			if( diffuseBlack && specularBlack )
			{
				return;
			}
			ssrRtInterEval_t out = cur;
			if( spFallback )
			{
				sp = globalImages->defaultRmaoImage;
			}
			if( specularBlack )
			{
				out.specularColor.Zero();
			}
			out.diffuse = d;
			out.specular = sp;
			out.isSsr = shader->TestMaterialFlag( MF_SSR ) || shader->TestMaterialFlag( MF_PPR );
			// WP-BC7-SLOTS ( Stage 2 ): the raster's metallic precedence ( rpShading.z bit 14 ): a repurposed RMAO.g takes the
			// blanket scalar, on the material's own specular map only ( the fallback RMAO keeps its .g, 0 )
			out.interFlags = 0u;
			if( !spFallback && shader->HasRepurposedSpecG() )
			{
				const uint32 metal8 = ( uint32 )idMath::Ftoi( idMath::ClampFloat( 0.0f, 1.0f, shader->GetResolvedScalarMetallic() ) * 255.0f + 0.5f ) & 255u;
				out.interFlags = SSR_RT_INTER_SCALAR_METALLIC | ( metal8 << 8u );
			}
			switch( vcMode )
			{
				case SVC_MODULATE:			out.vertexColor.Set( 1.0f, 0.0f, 0.0f, 0.0f ); break;
				case SVC_INVERSE_MODULATE:	out.vertexColor.Set( -1.0f, 1.0f, 0.0f, 0.0f ); break;
				default:					out.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f ); break;
			}
			outInters.Append( out );
		};

		for( int st = 0; st < shader->GetNumStages(); st++ )
		{
			const shaderStage_t* stage = shader->GetStage( st );
			if( stage->lighting != SL_BUMP && stage->lighting != SL_DIFFUSE && stage->lighting != SL_SPECULAR )
			{
				continue;
			}
			if( regs[stage->conditionRegister] == 0.0f )
			{
				continue;
			}
			if( stage->lighting == SL_BUMP )
			{
				if( cur.bump != NULL )
				{
					emitInter();
				}
				cur.bump = stage->texture.image;
				cur.diffuse = NULL;
				cur.specular = NULL;
				cur.diffuseColor.Zero();
				cur.specularColor.Zero();
				RtEvalStageMatrix( stage, regs, cur.bumpS, cur.bumpT );
			}
			else if( stage->lighting == SL_DIFFUSE )
			{
				if( cur.diffuse != NULL )
				{
					emitInter();
				}
				cur.diffuse = stage->texture.image;
				vcMode = stage->vertexColor;
				RtEvalStageMatrix( stage, regs, cur.diffuseS, cur.diffuseT );
				RtEvalStageColor( stage, regs, cur.diffuseColor );
			}
			else
			{
				if( cur.specular != NULL )
				{
					emitInter();
				}
				cur.specular = stage->texture.image;
				vcMode = stage->vertexColor;
				RtEvalStageMatrix( stage, regs, cur.specularS, cur.specularT );
				RtEvalStageColor( stage, regs, cur.specularColor );
			}
		}
		emitInter();
	}
	outSurf.numInter = ( uint32 )outInters.Num() - outSurf.firstInter;

	if( drawn && anyStageOn && cov != MC_TRANSLUCENT && shader->TestMaterialFlag( MF_DUAL_LAYER ) && shader->GetDualLayer() != NULL )
	{
		const idMaterial::dualLayer_t* dl = shader->GetDualLayer();
		outSurf.hasDualLayer = true;
		outSurf.dualLayer.bump = dl->bumpImage;
		outSurf.dualLayer.diffuse = dl->diffuseImage;
		const bool dlSpecFallback = ( dl->specularImage == NULL || dl->specularImage == globalImages->blackImage || dl->specularImage == globalImages->defaultRmaoImage || dl->specularImage->IsDefaulted() );
		outSurf.dualLayer.specular = dlSpecFallback ? globalImages->defaultRmaoImage : dl->specularImage;
		outSurf.dualLayer.blendFromRed = dl->blendFromRed;
		outSurf.dualLayer.heightSharpness = dl->heightSharpness;
		outSurf.dualLayer.heightBias = dl->heightBias;
		outSurf.dualLayer.bumpS = dl->bumpMatrix[0];
		outSurf.dualLayer.bumpT = dl->bumpMatrix[1];
		outSurf.dualLayer.diffuseS = dl->diffuseMatrix[0];
		outSurf.dualLayer.diffuseT = dl->diffuseMatrix[1];
		outSurf.dualLayer.diffuseColor = dl->diffuseColor;
		outSurf.dualLayer.specularColor = dlSpecFallback ? vec3_zero : dl->specularColor;
	}

	outSurf.firstStage = ( uint32 )outStages.Num();
	if( drawn && anyStageOn )
	{
		for( int st = 0; st < shader->GetNumStages(); st++ )
		{
			const shaderStage_t* stage = shader->GetStage( st );
			if( stage->lighting != SL_AMBIENT || regs[stage->conditionRegister] == 0.0f || stage->newStage != NULL || stage->texture.cinematic != NULL )
			{
				continue;
			}
			const uint64 bits = stage->drawStateBits;
			if( ( bits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ZERO | GLS_DSTBLEND_ONE ) )
			{
				continue;
			}
			const bool sky = ( stage->texture.texgen == TG_SKYBOX_CUBE || stage->texture.texgen == TG_WOBBLESKY_CUBE );
			if( stage->texture.texgen != TG_EXPLICIT && !sky )
			{
				continue;
			}
			const int blend = RtBlendWord( bits );
			if( blend < 0 )
			{
				continue;
			}
			idVec4 color( regs[stage->color.registers[0]], regs[stage->color.registers[1]], regs[stage->color.registers[2]], regs[stage->color.registers[3]] );
			if( ( bits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE ) && color.x <= 0.0f && color.y <= 0.0f && color.z <= 0.0f )
			{
				continue;
			}
			if( ( bits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA ) && color.w <= 0.0f )
			{
				continue;
			}

			static const uint32 SSR_RT_STAGE_LINEAR_COLOR = ( 1u << 14 ); // matches RT_STAGE_LINEAR_COLOR in ssr_rt_miss.cs.hlsl

			ssrRtStageEval_t rstage;
			rstage.image = stage->texture.image;
			rstage.specImage = NULL;
			rstage.blendWord = ( uint32 )blend;
			rstage.samplerCode = 0u;
			rstage.flags = 0u;
			rstage.maskMode = EMISSIVE_MASK_NONE;
			rstage.emissiveScale = 1.0f;
			rstage.maskStrength = 0.0f;
			rstage.s.Zero();
			rstage.t.Zero();
			rstage.cube.Zero();

			if( sky )
			{
				for( int c = 0; c < 4; c++ )
				{
					color[c] = idMath::ClampFloat( 0.0f, 1.0f, color[c] );
				}
				if( stage->texture.image == NULL )
				{
					continue;
				}
				outSurf.flags |= SSR_RT_SURF_SKY;
				const nvrhi::SamplerDesc* sd = stage->texture.image->GetSamplerDesc();
				rstage.flags = SSR_RT_STAGE_CUBE;
				rstage.samplerCode = ( sd != NULL && sd->maxAnisotropy > 1.0f ) ? 0u : 2u;

				idMat3 rows = parms.axis;
				if( stage->texture.texgen == TG_WOBBLESKY_CUBE )
				{
					// Match RenderWorld_lightgrid_rays.cpp wobblesky evaluation at view.time[0]
					const int* texGen = shader->GetTexGenRegisters();
					const float wobbleDegrees = regs[texGen[0]] * ( idMath::PI / 180.0f );
					const float wobbleSpeed = regs[texGen[1]] * ( 2.0f * idMath::PI / 60.0f );
					const float rotateSpeed = regs[texGen[2]] * ( 2.0f * idMath::PI / 60.0f );
					idVec3 axis[3];
					float sVal, cVal;
					idMath::SinCos( wobbleSpeed * view.time[0] * 0.001f, sVal, cVal );
					float ws, wc;
					idMath::SinCos( wobbleDegrees, ws, wc );
					axis[2][0] = ws * cVal;
					axis[2][1] = ws * sVal;
					axis[2][2] = wc;
					axis[1][0] = -sVal * sVal * ws;
					axis[1][2] = -sVal * ws * ws;
					axis[1][1] = idMath::Sqrt( idMath::Fabs( 1.0f - ( axis[1][0] * axis[1][0] + axis[1][2] * axis[1][2] ) ) );
					axis[1] -= ( axis[2] * axis[1] ) * axis[2];
					axis[1].Normalize();
					axis[0].Cross( axis[1], axis[2] );
					float rsin, rc;
					idMath::SinCos( rotateSpeed * view.time[0] * 0.001f, rsin, rc );
					idMat3 wobble;
					wobble[0] = axis[0] * rc + axis[1] * rsin;
					wobble[1] = axis[1] * rc - axis[0] * rsin;
					wobble[2] = axis[2];
					idMat3 m;
					for( int r = 0; r < 3; r++ )
					{
						m[r] = parms.axis[0] * wobble[r][0] + parms.axis[1] * wobble[r][1] + parms.axis[2] * wobble[r][2];
					}
					rows = m;
					color.Set( 1.0f, 1.0f, 1.0f, 1.0f );
				}
				rstage.s.Set( rows[0].x, rows[0].y, rows[0].z, 0.0f );
				rstage.t.Set( rows[1].x, rows[1].y, rows[1].z, 0.0f );
				rstage.cube.Set( rows[2].x, rows[2].y, rows[2].z, 0.0f );
				rstage.color = color;
				if( stage->texture.texgen == TG_SKYBOX_CUBE )
				{
					rstage.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f );
				}
				else
				{
					switch( stage->vertexColor )
					{
						case SVC_MODULATE:			rstage.vertexColor.Set( 1.0f, 0.0f, 0.0f, 0.0f ); break;
						case SVC_INVERSE_MODULATE:	rstage.vertexColor.Set( -1.0f, 1.0f, 0.0f, 0.0f ); break;
						default:					rstage.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f ); break;
					}
				}
			}
			else
			{
				const bool isGui = ( shader->HasGui() || parms.gui[0] != NULL || parms.gui[1] != NULL || parms.gui[2] != NULL );
				const bool isEmissiveStage = ( stage->isEmissive != 0 && shader->IsEmissive() && !isGui );
				const bool isUntaggedEmitting = ( !isGui && R_IsUntaggedEmittingStage( shader, stage ) );
				const bool isBeamOrMd3 = ( parms.hModel != NULL && parms.hModel->UsesLegacyModelParms() );
				float totalScale = 1.0f;
				if( isEmissiveStage )
				{
					// WP-EMISSIVE (SFX-D1 / P0-1): DO NOT multiply by r_emissiveScale here (multiplied live on GPU via g_Rt.renderOrigin.w);
					// use GetEmissiveBaseReg() for beams/MD3s matching RenderBackend_stages.cpp:715-717.
					totalScale = Max( 0.0f, isBeamOrMd3 ? regs[shader->GetEmissiveBaseReg()] : regs[shader->GetEmissiveScaleReg()] );
					if( totalScale <= 0.0f )
					{
						continue;
					}
					rstage.flags = SSR_RT_STAGE_EMISSIVE;
					rstage.emissiveScale = totalScale;
					idImage* resolvedSpec = NULL;
					float maskStrength = 0.0f;
					const int resolvedMode = shader->ResolveEmissiveMask( &resolvedSpec, maskStrength );
					if( resolvedMode != EMISSIVE_MASK_NONE && resolvedSpec != NULL && !resolvedSpec->IsDefaulted() && maskStrength > 0.0f )
					{
						rstage.specImage = resolvedSpec;
						rstage.maskMode = ( uint32 )resolvedMode;
						rstage.maskStrength = maskStrength;
					}
				}
				// WP-EMISSIVE (SFX-D2 / F2 P0-3): flag-gated linear stage color (excludes RT_STAGE_CUBE & GUIs)
				const bool useLinearStageColor = ( !isGui && R_StageEligibleForLinearColor( shader, stage, regs, bits ) );
				if( useLinearStageColor )
				{
					if( isUntaggedEmitting )
					{
						// Pack linear stage color WITHOUT r_emissiveScale and delegate r_emissiveScale to GPU g_Rt.renderOrigin.w via SSR_RT_STAGE_EMISSIVE
						for( int c = 0; c < 3; c++ )
						{
							float v = idMath::ClampFloat( 0.0f, 16.0f, regs[stage->color.registers[c]] );
							if( !stage->colorUsesEntityParms )
							{
								v = ( v <= 1.0f ) ? R_SrgbToLinearFloat( v ) : v;
							}
							color[c] = v;
						}
						color[3] = idMath::ClampFloat( 0.0f, 1.0f, regs[stage->color.registers[3]] );
						const float surfaceUnit = 0.5f * R_LightScaleForView( NULL );
						rstage.flags = SSR_RT_STAGE_EMISSIVE;
						rstage.emissiveScale = surfaceUnit;
					}
					else
					{
						R_EvalLinearStageColor( shader, stage, regs, NULL, false, color );
					}
					rstage.blendWord |= SSR_RT_STAGE_LINEAR_COLOR;
				}
				else
				{
					for( int c = 0; c < 4; c++ )
					{
						color[c] = idMath::ClampFloat( 0.0f, 1.0f, color[c] );
					}
				}
				rstage.samplerCode = RtSamplerCode( stage->texture.image );
				RtEvalStageMatrix( stage, regs, rstage.s, rstage.t );
				const spriteSheetSpec_t* ss = shader->GetSpriteSheetSpec();
				if( ss != NULL && stage->texture.texgen == TG_EXPLICIT && stage->texture.cinematic == NULL )
				{
					const uint16 cols = Max<uint16>( 1, ss->cols );
					const uint16 rows = Max<uint16>( 1, ss->rows );
					const int frameCount = idMath::ClampInt( 1, ( int )cols * ( int )rows, ( int )ss->frameCount );
					int f0 = 0;
					if( ss->playMode == SPRITE_PLAY_SCRUB )
					{
						const int parmIdx = idMath::ClampInt( 0, MAX_ENTITY_SHADER_PARMS - 1, ( int )ss->scrubParm );
						const float rawScrub = ( regs != NULL ) ? regs[EXP_REG_PARM0 + parmIdx] : 0.0f;
						const float scrub = idMath::ClampFloat( 0.0f, 0.99999f, rawScrub + ss->phase );
						f0 = idMath::ClampInt( 0, frameCount - 1, ( int )floorf( scrub * ( float )frameCount ) );
					}
					else if( ss->playMode == SPRITE_PLAY_LOOP )
					{
						float modF = fmodf( ss->phase, ( float )frameCount );
						if( modF < 0.0f )
						{
							modF += ( float )frameCount;
						}
						f0 = idMath::ClampInt( 0, frameCount - 1, ( int )floorf( modF ) );
					}
					else // SPRITE_PLAY_PINGPONG / SPRITE_PLAY_ONCE
					{
						f0 = idMath::ClampInt( 0, frameCount - 1, ( int )floorf( ss->phase ) );
					}
					const int col = f0 % ( int )cols;
					const int row = f0 / ( int )cols;
					const idImage* img = stage->texture.image;
					const int rawW = ( img != NULL ) ? img->GetUploadWidth() : 0;
					const int rawH = ( img != NULL ) ? img->GetUploadHeight() : 0;
					const float insetU = ( rawW > 0 ) ? Min( 0.5f / ( float )rawW, 0.49f / ( float )cols ) : 0.0f;
					const float insetV = ( rawH > 0 ) ? Min( 0.5f / ( float )rawH, 0.49f / ( float )rows ) : 0.0f;
					const float scaleU = ( 1.0f / ( float )cols ) - 2.0f * insetU;
					const float offU = ( ( float )col / ( float )cols ) + insetU;
					const float scaleV = ( 1.0f / ( float )rows ) - 2.0f * insetV;
					const float offV = ( ( float )row / ( float )rows ) + insetV;
					rstage.s.Set( rstage.s.x * scaleU, rstage.s.y * scaleU, 0.0f, rstage.s.w * scaleU + offU );
					rstage.t.Set( rstage.t.x * scaleV, rstage.t.y * scaleV, 0.0f, rstage.t.w * scaleV + offV );
				}
				rstage.color = color;
				switch( stage->vertexColor )
				{
					case SVC_MODULATE:			rstage.vertexColor.Set( 1.0f, 0.0f, 0.0f, 0.0f ); break;
					case SVC_INVERSE_MODULATE:	rstage.vertexColor.Set( -1.0f, 1.0f, 0.0f, 0.0f ); break;
					default:					rstage.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f ); break;
				}
			}
			outStages.Append( rstage );
		}
	}
	outSurf.numStages = ( uint32 )outStages.Num() - outSurf.firstStage;

	if( shader->GetCullType() == CT_TWO_SIDED )
	{
		outSurf.flags |= SSR_RT_SURF_TWO_SIDED;
	}
	if( cov != MC_TRANSLUCENT && shader->ReceivesLighting() )
	{
		outSurf.flags |= SSR_RT_SURF_RECEIVES_LIGHT;
	}
}

static bool SsrRtRayBakeLightAreaCutOff( const idRenderWorldLocal* world, const idRenderLightLocal* light, int areaNum )
{
	if( light->areaNum == -1 || r_useAreasConnectedForShadowCulling.GetInteger() != 2 )
	{
		return false;
	}
	return !world->AreasAreConnected( light->areaNum, areaNum, PS_BLOCK_VIEW );
}

void R_SsrRtReclaimFramePayloads( int smpSlot )
{
	const int slot = ( ( smpSlot >= 0 ) ? smpSlot : 0 ) % NUM_FRAME_DATA;
	ssrRtPayloadBox_t* node = s_FramePayloadHeads[slot];
	s_FramePayloadHeads[slot] = NULL;
	while( node != NULL )
	{
		ssrRtModelPayload_t* payload = node->ptr.exchange( nullptr, std::memory_order_acq_rel );
		delete payload;
		node = node->frameNext;
	}
	s_CurrentSmpSlot = slot;
}

static void R_SsrRtClearFeModels()
{
	for( int i = 0; i < s_FeModels.Num(); i++ )
	{
		delete s_FeModels[i];
	}
	s_FeModels.Clear();
	s_FeModelHash.Clear();
	s_FeAnimPoses.Clear();
	s_FeAnimPoseHash.Clear();
	s_PublishedConfirmations.Clear();
}

static ssrRtFeAnimPoseEntry_t* R_SsrRtFindOrCreateFeAnimPose( int entityUniqueId, uint64 gatherSeq )
{
	const int key = ( int )( ( uint32 )entityUniqueId & 0x7FFFFFFFu );
	for( int idx = s_FeAnimPoseHash.First( key ); idx != -1; idx = s_FeAnimPoseHash.Next( idx ) )
	{
		if( s_FeAnimPoses[ idx ].entityUniqueId == entityUniqueId )
		{
			return &s_FeAnimPoses[ idx ];
		}
	}

	// Keep animated pose-hash cache strictly bounded on long-running sessions
	if( s_FeAnimPoses.Num() >= 1024 )
	{
		int writeIdx = 0;
		for( int i = 0; i < s_FeAnimPoses.Num(); i++ )
		{
			if( gatherSeq >= s_FeAnimPoses[ i ].lastUsedGatherSeq && ( gatherSeq - s_FeAnimPoses[ i ].lastUsedGatherSeq ) <= 300ull )
			{
				if( writeIdx != i )
				{
					s_FeAnimPoses[ writeIdx ] = s_FeAnimPoses[ i ];
				}
				writeIdx++;
			}
		}
		if( writeIdx >= 1024 )
		{
			s_FeAnimPoses.Clear();
			s_FeAnimPoseHash.Clear();
		}
		else if( writeIdx < s_FeAnimPoses.Num() )
		{
			s_FeAnimPoses.SetNum( writeIdx );
			s_FeAnimPoseHash.Clear();
			for( int i = 0; i < writeIdx; i++ )
			{
				const int k = ( int )( ( uint32 )s_FeAnimPoses[ i ].entityUniqueId & 0x7FFFFFFFu );
				s_FeAnimPoseHash.Add( k, i );
			}
		}
	}

	ssrRtFeAnimPoseEntry_t entry = {};
	entry.entityUniqueId = entityUniqueId;
	entry.lastUsedGatherSeq = gatherSeq;
	const int newIdx = s_FeAnimPoses.Append( entry );
	s_FeAnimPoseHash.Add( key, newIdx );
	return &s_FeAnimPoses[ newIdx ];
}

void R_SsrRtReclaimAllPayloads()
{
	for( int i = 0; i < NUM_FRAME_DATA; i++ )
	{
		R_SsrRtReclaimFramePayloads( i );
	}
	R_SsrRtClearFeModels();
	R_SsrRtClearFeScratch();
}

void R_SsrRtPublish()
{
	SsrRtPass* rtPass = backEnd.ssrRtPass;
	SsrPass* ssrPass = backEnd.ssrPass;

	g_ssrRtPubPassInvalid.store( ( rtPass != nullptr && !rtPass->IsValid() ), std::memory_order_release );
	const bool sleeping = ( ssrPass != nullptr && ssrPass->Sleeping() );
	g_ssrRtPubSsrSleeping.store( sleeping, std::memory_order_release );

	if( rtPass != nullptr )
	{
		g_ssrRtPubEpoch.store( rtPass->GetCacheEpoch(), std::memory_order_release );
		g_ssrRtPubWorldKey.store( rtPass->GetCachedWorldKey(), std::memory_order_release );
		g_ssrRtPubExecutedSeq.store( rtPass->GetLastExecutedSeq(), std::memory_order_release );
		rtPass->DrainBuiltKeys( s_PublishedConfirmations );
	}
	else
	{
		g_ssrRtPubEpoch.store( 0, std::memory_order_release );
		g_ssrRtPubWorldKey.store( 0, std::memory_order_release );
		g_ssrRtPubExecutedSeq.store( 0, std::memory_order_release );
		s_PublishedConfirmations.SetNum( 0 );
	}
}

// =========================================================================
// Frontend Gather (runs strictly on frontend thread in R_RenderView)
// =========================================================================

static ssrRtFeModel_t* R_SsrRtFindFeModel( uint64 modelId, uint32 geomGen, const idMaterial* customShader, const idDeclSkin* customSkin )
{
	const int hash = SsrRtHashModelKey( modelId, geomGen, customShader, customSkin );
	for( int idx = s_FeModelHash.First( hash ); idx >= 0; idx = s_FeModelHash.Next( idx ) )
	{
		ssrRtFeModel_t* e = s_FeModels[idx];
		if( e->modelId == modelId && e->geomGen == geomGen && e->customShader == customShader && e->customSkin == customSkin )
		{
			return e;
		}
	}
	return NULL;
}

static ssrRtModelPayload_t* R_SsrRtBuildModelPayloadInternal(
	const idRenderModel* model,
	const idRenderModelStatic* staticModel,
	bool isAnimated,
	int numJoints,
	uint64 modelId,
	uint32 geomGen,
	const idMaterial* customShader,
	const idDeclSkin* customSkin,
	int areaNum,
	idRenderWorldLocal* world,
	bool decalBrushBlendActive,
	const renderView_t& view,
	const renderEntity_t& parms,
	ssrRtFeModel_t* feEntry )
{
	ssrRtModelPayload_t* payload = new ssrRtModelPayload_t();
	payload->modelId = modelId;
	payload->geomGen = geomGen;
	payload->customShader = customShader;
	payload->customSkin = customSkin;
	payload->isAnimated = isAnimated;
	payload->hasAnyGeometry = false;
	payload->singleSurfAmbientCache = 0ull;
	for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
	{
		payload->buckets[b].localBounds.Clear();
		payload->buckets[b].twoSided = ( ( b & 1 ) != 0 );
		payload->buckets[b].isAlpha = ( ( b & 2 ) != 0 );
		payload->buckets[b].drawn = ( ( b & 4 ) != 0 );
		payload->buckets[b].caster = ( ( b & 8 ) != 0 );
		payload->buckets[b].isDecal = ( b >= 16 );
		if( b >= 16 )
		{
			payload->buckets[b].twoSided = ( b == 17 );
			payload->buckets[b].isAlpha = false;
			payload->buckets[b].drawn = true;
			payload->buckets[b].caster = false;
		}
	}

	int worldAreaNum = -1;
	if( !isAnimated && staticModel->IsStaticWorldModel() )
	{
		worldAreaNum = ( world != NULL ) ? world->AreaNumForWorldModel( staticModel ) : -1;
		if( worldAreaNum < 0 && idStr::Icmpn( staticModel->Name(), "_area", 5 ) == 0 )
		{
			worldAreaNum = atoi( staticModel->Name() + 5 );
		}
		if( areaNum >= 0 && worldAreaNum >= 0 && worldAreaNum != areaNum )
		{
			worldAreaNum = areaNum;
		}
	}

	idList<float, TAG_RENDER> scratchRegs;
	feEntry->surfMeta.SetNum( 0 );
	feEntry->hasAnyDynamic = false;
	feEntry->hasAnyGuiSensitive = false;

	const int numSrcSurfs = isAnimated ? model->NumRtSkinSurfaces() : staticModel->NumSurfaces();
	const uint32 maxJointIdx = ( numJoints > 0 ) ? ( uint32 )( numJoints - 1 ) : 0u;
	uint64 firstAnimAmbientCache = 0ull;
	for( int s = 0; s < numSrcSurfs; s++ )
	{
		const idMaterial* shader = NULL;
		const idDrawVert* srcVerts = NULL;
		const triIndex_t* srcIndexes = NULL;
		int numVerts = 0;
		int numIndexes = 0;
		uint64 surfAmbientCache = 0ull;
		if( isAnimated )
		{
			rtSkinSurface_t rs = {};
			if( !model->GetRtSkinSurface( s, rs ) )
			{
				continue;
			}
			shader = rs.shader;
			srcVerts = rs.verts;
			srcIndexes = rs.indexes;
			numVerts = rs.numVerts;
			numIndexes = rs.numIndexes;
			surfAmbientCache = rs.ambientCache;
		}
		else
		{
			const modelSurface_t* surf = staticModel->Surface( s );
			const srfTriangles_t* tri = ( surf != NULL ) ? surf->geometry : NULL;
			shader = ( surf != NULL ) ? surf->shader : NULL;
			if( tri == NULL || shader == NULL || tri->verts == NULL || tri->indexes == NULL || tri->numVerts == 0 || tri->numIndexes < 3 )
			{
				continue;
			}
			srcVerts = tri->verts;
			srcIndexes = tri->indexes;
			numVerts = tri->numVerts;
			numIndexes = tri->numIndexes;
		}

		if( !isAnimated && decalBrushBlendActive && worldAreaNum >= 0 && world != NULL )
		{
			bool isDecalFallback = false;
			world->FindDecalProjForAreaSurface( worldAreaNum, s, isDecalFallback );
			if( isDecalFallback )
			{
				continue;
			}
		}

		if( customShader != NULL )
		{
			if( shader->Deform() != DFRM_NONE )
			{
				continue;
			}
			shader = customShader;
		}
		else if( customSkin != NULL )
		{
			shader = customSkin->RemapShaderBySkin( shader );
			if( shader == NULL )
			{
				continue;
			}
		}

		if( shader->Deform() != DFRM_NONE || shader->GetSort() >= SS_POST_PROCESS || shader->IsPortalSky() || shader->IsLOD() )
		{
			continue;
		}

		const materialCoverage_t cov = shader->Coverage();
		const bool caster = ( cov != MC_TRANSLUCENT ) &&
							( shader->SurfaceCastsShadow() || ( r_forceShadowMapsOnAlphaTestedSurfaces.GetBool() && cov == MC_PERFORATED ) );
		const bool drawn = shader->IsDrawn() && ( cov == MC_OPAQUE || cov == MC_PERFORATED );
		const bool isTranslucentDecal = !isAnimated && !drawn && ( cov == MC_TRANSLUCENT ) && shader->IsDrawn()
			&& ( shader->GetSort() <= SS_DECAL )
			&& shader->TestMaterialFlag( MF_POLYGONOFFSET )
			&& !shader->TestMaterialFlag( MF_PPR )
			&& !shader->TestMaterialFlag( MF_REFRACT );
		if( !drawn && !caster && !isTranslucentDecal )
		{
			continue;
		}

		const bool hasSky = SsrRtShaderHasSkyStage( shader );
		const bool guiSensitive = shader->IsEmissive() && !shader->HasGui();
		const bool isDynamic = ( shader->ConstantRegisters() == NULL ) || hasSky;
		if( isDynamic )
		{
			feEntry->hasAnyDynamic = true;
		}
		if( guiSensitive )
		{
			feEntry->hasAnyGuiSensitive = true;
		}

		const uint32 localSurfIdx = ( uint32 )payload->surfaces.Num();
		if( isAnimated && localSurfIdx == 0u )
		{
			firstAnimAmbientCache = surfAmbientCache;
		}
		ssrRtFeSurfMeta_t meta;
		meta.origSurfIdx = s;
		meta.localSurfIdx = localSurfIdx;
		meta.shader = shader;
		meta.hasSky = hasSky;
		meta.isDynamic = isDynamic;
		meta.guiSensitive = guiSensitive;
		feEntry->surfMeta.Append( meta );

		const emissivePanel_t* emissivePanel = ( worldAreaNum >= 0 && world != NULL ) ? world->FindEmissivePanelForAreaSurface( worldAreaNum, s ) : NULL;
		const float* regs = SsrRtEvaluateShaderRegs( shader, parms, view, emissivePanel, scratchRegs );

		ssrRtSurfaceEval_t evalSurf;
		SsrRtEvaluateSurfaceFrontend( shader, parms, view, regs, drawn || isTranslucentDecal, isDynamic, payload->inters, payload->stages, evalSurf );
		payload->surfaces.Append( evalSurf );

		const bool isAlpha = ( cov == MC_PERFORATED ) && SsrRtShaderHasAlphaStage( shader );
		const cullType_t cull = shader->GetCullType();
		const bool twoSided = ( cull == CT_TWO_SIDED );
		const bool flip = ( cull == CT_BACK_SIDED );
		const bool applyPolygonOffset = !isAnimated && shader->TestMaterialFlag( MF_POLYGONOFFSET );
		const int bucketIdx = isTranslucentDecal ? ( twoSided ? 17 : 16 ) : ( ( twoSided ? 1 : 0 ) | ( isAlpha ? 2 : 0 ) | ( drawn ? 4 : 0 ) | ( caster ? 8 : 0 ) );
		ssrRtBucketBuild_t& bb = payload->buckets[bucketIdx];

		int localBaseVert = 0;
		if( isAnimated )
		{
			localBaseVert = bb.skinVerts.Num();
			SsrRtReserve( bb.skinVerts, localBaseVert + numVerts );
			for( int v = 0; v < numVerts; v++ )
			{
				const idDrawVert& dv = srcVerts[v];
				const idVec3 n( VERTEX_BYTE_TO_FLOAT( dv.normal[0] ), VERTEX_BYTE_TO_FLOAT( dv.normal[1] ), VERTEX_BYTE_TO_FLOAT( dv.normal[2] ) );
				const idVec3 t( VERTEX_BYTE_TO_FLOAT( dv.tangent[0] ), VERTEX_BYTE_TO_FLOAT( dv.tangent[1] ), VERTEX_BYTE_TO_FLOAT( dv.tangent[2] ) );
				const idVec2 st = dv.GetTexCoord();
				const uint32 j0 = Min( ( uint32 )dv.color[0], maxJointIdx );
				const uint32 j1 = Min( ( uint32 )dv.color[1], maxJointIdx );
				const uint32 j2 = Min( ( uint32 )dv.color[2], maxJointIdx );
				const uint32 j3 = Min( ( uint32 )dv.color[3], maxJointIdx );
				const uint32 jp = j0 | ( j1 << 8 ) | ( j2 << 16 ) | ( j3 << 24 );
				const uint32 wp = ( uint32 )dv.color2[0] | ( ( uint32 )dv.color2[1] << 8 ) | ( ( uint32 )dv.color2[2] << 16 ) | ( ( uint32 )dv.color2[3] << 24 );

				rtSkinVert_t& sv = bb.skinVerts[localBaseVert + v];
				sv.pos = dv.xyz;
				sv.jointsPacked = jp;
				sv.normalS.Set( n.x, n.y, n.z, st.x );
				sv.tangentT.Set( t.x, t.y, t.z, st.y );
				sv.weightsPacked = wp;
				sv.bitangentSign = VERTEX_BYTE_TO_FLOAT( dv.tangent[3] );
				sv.pad0 = 0u;
				sv.pad1 = 0u;
			}
		}
		else
		{
			localBaseVert = bb.posVerts.Num();
			SsrRtReserve( bb.posVerts, localBaseVert + numVerts );
			SsrRtReserve( bb.verts, localBaseVert + numVerts );
			for( int v = 0; v < numVerts; v++ )
			{
				const idDrawVert& dv = srcVerts[v];
				bb.posVerts[localBaseVert + v] = dv.xyz;

				const idVec3 n( VERTEX_BYTE_TO_FLOAT( dv.normal[0] ), VERTEX_BYTE_TO_FLOAT( dv.normal[1] ), VERTEX_BYTE_TO_FLOAT( dv.normal[2] ) );
				const idVec3 t( VERTEX_BYTE_TO_FLOAT( dv.tangent[0] ), VERTEX_BYTE_TO_FLOAT( dv.tangent[1] ), VERTEX_BYTE_TO_FLOAT( dv.tangent[2] ) );
				const idVec3 bt = n.Cross( t ) * VERTEX_BYTE_TO_FLOAT( dv.tangent[3] );
				const idVec2 st = dv.GetTexCoord();
				const uint32 color = ( uint32 )dv.color[0] | ( ( uint32 )dv.color[1] << 8 ) | ( ( uint32 )dv.color[2] << 16 ) | ( ( uint32 )dv.color[3] << 24 );

				rtVertex_t& rv = bb.verts[localBaseVert + v];
				rv.pos = dv.xyz;
				rv.color = color;
				rv.normalS.Set( n.x, n.y, n.z, st.x );
				rv.tangentT.Set( t.x, t.y, t.z, st.y );
				rv.bitangent.Set( bt.x, bt.y, bt.z, 0.0f );
			}

			// Bias non-fallback coplanar decals slightly forward along area-weighted face normal (< 0.05 rayBiasMin) to eliminate BVH tie-breaking Z-fighting
			if( applyPolygonOffset )
			{
				idList<idVec3, TAG_RENDER> polyOffsetNormals;
				polyOffsetNormals.SetNum( numVerts );
				for( int v = 0; v < numVerts; v++ )
				{
					polyOffsetNormals[v].Zero();
				}
				const int numPolyTris = numIndexes / 3;
				for( int t = 0; t < numPolyTris; t++ )
				{
					const uint32 i0 = srcIndexes[t * 3 + 0];
					uint32 i1 = srcIndexes[t * 3 + 1];
					uint32 i2 = srcIndexes[t * 3 + 2];
					if( flip )
					{
						SwapValues( i1, i2 );
					}
					const idVec3& a = srcVerts[i0].xyz;
					const idVec3& bPos = srcVerts[i1].xyz;
					const idVec3& c = srcVerts[i2].xyz;
					const idVec3 gn = ( c - a ).Cross( bPos - a );
					polyOffsetNormals[i0] += gn;
					polyOffsetNormals[i1] += gn;
					polyOffsetNormals[i2] += gn;
				}
				static const float SSR_RT_POLYGON_OFFSET_NUDGE = 0.03f;
				for( int v = 0; v < numVerts; v++ )
				{
					idVec3 nudgeN = polyOffsetNormals[v];
					if( nudgeN.LengthSqr() > 1e-20f )
					{
						nudgeN.Normalize();
					}
					else
					{
						const idVec3 fallbackN = bb.verts[localBaseVert + v].normalS.ToVec3();
						if( fallbackN.LengthSqr() > 1e-20f )
						{
							nudgeN = fallbackN;
							nudgeN.Normalize();
						}
						else
						{
							nudgeN.Set( 0.0f, 0.0f, 1.0f );
						}
					}
					const idVec3 nudgedPos = bb.posVerts[localBaseVert + v] + nudgeN * SSR_RT_POLYGON_OFFSET_NUDGE;
					bb.posVerts[localBaseVert + v] = nudgedPos;
					bb.verts[localBaseVert + v].pos = nudgedPos;
				}
			}
		}

		const int numTris = numIndexes / 3;
		const int baseIdx = bb.indexes.Num();
		const int baseTri = bb.tris.Num();
		SsrRtReserve( bb.indexes, baseIdx + numTris * 3 );
		SsrRtReserve( bb.triVerts, ( baseTri + numTris ) * 4 );
		SsrRtReserve( bb.tris, baseTri + numTris );
		for( int t = 0; t < numTris; t++ )
		{
			uint32 i0 = srcIndexes[t * 3 + 0];
			uint32 i1 = srcIndexes[t * 3 + 1];
			uint32 i2 = srcIndexes[t * 3 + 2];
			if( flip )
			{
				SwapValues( i1, i2 );
			}
			const uint32 li0 = ( uint32 )localBaseVert + i0;
			const uint32 li1 = ( uint32 )localBaseVert + i1;
			const uint32 li2 = ( uint32 )localBaseVert + i2;
			bb.indexes[baseIdx + t * 3 + 0] = li0;
			bb.indexes[baseIdx + t * 3 + 1] = li1;
			bb.indexes[baseIdx + t * 3 + 2] = li2;

			uint32* tv = &bb.triVerts[( baseTri + t ) * 4];
			tv[0] = li0;
			tv[1] = li1;
			tv[2] = li2;
			tv[3] = 0u;

			idVec4 rec( 0.0f, 0.0f, 1.0f, 0.0f );
			if( !isAnimated )
			{
				const idVec3& a = bb.posVerts[li0];
				const idVec3& bPos = bb.posVerts[li1];
				const idVec3& c = bb.posVerts[li2];
				idVec3 gn = ( c - a ).Cross( bPos - a );
				if( gn.LengthSqr() > 1e-20f )
				{
					gn.Normalize();
				}
				else
				{
					gn.Set( 0.0f, 0.0f, 1.0f );
				}
				rec.Set( gn.x, gn.y, gn.z, 0.0f );
			}
			memcpy( &rec.w, &localSurfIdx, sizeof( localSurfIdx ) );
			bb.tris[baseTri + t] = rec;
		}
		if( isTranslucentDecal )
		{
			for( int v = 0; v < numVerts; v++ )
			{
				bb.localBounds.AddPoint( bb.posVerts[localBaseVert + v] );
			}
		}
		if( bb.isAlpha )
		{
			bb.localSurfaces.AddUnique( localSurfIdx );
		}
		payload->hasAnyGeometry = true;
	}

	payload->singleSurfAmbientCache = ( isAnimated && payload->surfaces.Num() == 1 ) ? firstAnimAmbientCache : 0ull;
	feEntry->numRtSurfaces = ( uint32 )payload->surfaces.Num();
	feEntry->hasAnyGeometry = payload->hasAnyGeometry;
	return payload;
}

void R_GatherSsrRtView( viewDef_t* viewDef )
{
	if( viewDef == NULL )
	{
		return;
	}
	viewDef->ssrRtView = NULL;

	if( !SsrRtPass::IsDeviceSupported() || g_ssrRtPubPassInvalid.load( std::memory_order_acquire ) )
	{
		R_SsrRtClearFeScratch();
		return;
	}
	if( !r_ssrRtFallback.GetBool() || ( !r_ssr.GetBool() && !r_ppr.GetBool() ) )
	{
		R_SsrRtClearFeScratch();
		return;
	}
	const bool wantSsr = r_ssr.GetBool() && viewDef->ssrSurfaces;
	const bool wantPprOpaque = r_ppr.GetBool() && viewDef->pprView != NULL && viewDef->pprView->numOpaquePlanes > 0;
	if( ( !wantSsr && !wantPprOpaque ) || r_ssrTestHitPosition.GetBool() )
	{
		return;
	}
	if( !viewDef->isMainView || viewDef->isSubview )
	{
		return;
	}
	if( viewDef->targetRender != NULL || ( viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_NOAMBIENT ) ) )
	{
		return;
	}
	if( !R_UseHiZ() || r_renderMode.GetInteger() != RENDERMODE_DOOM )
	{
		return;
	}
	if( !viewDef->invalidateHistory && g_ssrRtPubSsrSleeping.load( std::memory_order_acquire ) && !( viewDef->ssrBlood && r_useSSR.GetBool() ) && !( viewDef->ssrGlass && r_useSSR.GetBool() ) && !wantPprOpaque )
	{
		return;
	}

	idRenderWorldLocal* world = viewDef->renderWorld;
	if( world == NULL || world->NumAreas() <= 0 )
	{
		return;
	}

	const uint64 curWorldKey = ( uint64 )( uintptr_t )world;
	const int curWorldSerial = world->shadowCacheWorldSerial;
	const uint64 curEpoch = g_ssrRtPubEpoch.load( std::memory_order_acquire );
	const uint64 pubExecuted = g_ssrRtPubExecutedSeq.load( std::memory_order_acquire );
	const lightListView_t* llv = viewDef->lightListView;
	const bool decalBrushBlendActive = ( world->HasDecalProjs()
										 && r_decalBrushBlend.GetBool() && r_dualLayerPbr.GetBool()
										 && llv != NULL && llv->lists && llv->allMaterials && llv->expandMaterials );

	if( curWorldKey != s_FeWorldKey || curWorldSerial != s_FeWorldSerial || curEpoch != s_FeEpoch || decalBrushBlendActive != s_FeDecalBrushBlend )
	{
		R_SsrRtClearFeModels();
		s_FeWorldKey = curWorldKey;
		s_FeWorldSerial = curWorldSerial;
		s_FeEpoch = curEpoch;
		s_FeDecalBrushBlend = decalBrushBlendActive;
	}
	else if( s_PublishedConfirmations.Num() > 0 )
	{
		for( int i = 0; i < s_PublishedConfirmations.Num(); i++ )
		{
			const ssrRtBuiltKey_t& k = s_PublishedConfirmations[i];
			ssrRtFeModel_t* e = R_SsrRtFindFeModel( k.modelId, k.geomGen, k.customShader, k.customSkin );
			if( e != NULL )
			{
				e->confirmed = true;
			}
		}
		s_PublishedConfirmations.SetNum( 0 );
	}

	const uint64 gatherSeq = ++s_FeGatherSeq;
	const int numAreas = world->NumAreas();
	const uint32 lightAreaWords = ( uint32 )( ( numAreas + 31 ) / 32 );

	// Persistent frontend scratch lists (SetNum(0) avoids per-frame heap churn; freed on feature-off / reclaim)
	s_FeScratchAllocated = true;
	idList<ssrRtPayloadBox_t*, TAG_RENDER>& newPayloads = s_FeScratch.newPayloads;
	idList<ssrRtInstSnapshot_t, TAG_RENDER>& instances = s_FeScratch.instances;
	idList<uint32, TAG_RENDER>& instAreas = s_FeScratch.instAreas;
	idList<uint32, TAG_RENDER>& dynSurfMap = s_FeScratch.dynSurfMap;
	idList<ssrRtSurfaceEval_t, TAG_RENDER>& dynSurfaces = s_FeScratch.dynSurfaces;
	idList<ssrRtInterEval_t, TAG_RENDER>& dynInters = s_FeScratch.dynInters;
	idList<ssrRtStageEval_t, TAG_RENDER>& dynStages = s_FeScratch.dynStages;
	idList<float, TAG_RENDER>& scratchRegs = s_FeScratch.scratchRegs;
	idList<uint32, TAG_RENDER>& lightAreaPool = s_FeScratch.lightAreaPool;
	idList<ssrRtLightCand_t, TAG_RENDER>& regLightCands = s_FeScratch.regLightCands;
	idList<ssrRtLightCand_t, TAG_RENDER>& blendLightCands = s_FeScratch.blendLightCands;
	idList<ssrRtLightOrder_t, TAG_RENDER>& lightOrder = s_FeScratch.lightOrder;
	idList<int, TAG_RENDER>& entitySeenStamp = s_FeScratch.entitySeenStamp;
	idList<int, TAG_RENDER>& lightSeenStamp = s_FeScratch.lightSeenStamp;
	idList<uint32, TAG_RENDER>& tempInstAreas = s_FeScratch.tempInstAreas;
	idList<uint32, TAG_RENDER>& lightAreaMask = s_FeScratch.lightAreaMask;
	idList<ssrRtAnimCand_t, TAG_RENDER>& animReadyCands = s_FeScratch.animReadyCands;
	idList<ssrRtAnimCand_t, TAG_RENDER>& animOffscreenCands = s_FeScratch.animOffscreenCands;
	idList<idJointMat, TAG_RENDER>& animJoints = s_FeScratch.animJoints;
	idList<idJointMat, TAG_RENDER>& sibJointsStorage = s_FeScratch.sibJointsStorage;

	newPayloads.SetNum( 0 );
	instances.SetNum( 0 );
	instAreas.SetNum( 0 );
	dynSurfMap.SetNum( 0 );
	dynSurfaces.SetNum( 0 );
	dynInters.SetNum( 0 );
	dynStages.SetNum( 0 );
	lightAreaPool.SetNum( 0 );
	regLightCands.SetNum( 0 );
	blendLightCands.SetNum( 0 );
	lightOrder.SetNum( 0 );
	tempInstAreas.SetNum( 0 );
	animReadyCands.SetNum( 0 );
	animOffscreenCands.SetNum( 0 );
	animJoints.SetNum( 0 );

	bool stampWrapped = false;
	if( s_FeScratch.seenStamp >= INT_MAX - 1 || s_FeScratch.seenStamp <= 0 )
	{
		s_FeScratch.seenStamp = 1;
		stampWrapped = true;
	}
	else
	{
		s_FeScratch.seenStamp++;
	}
	const int seenStamp = s_FeScratch.seenStamp;

	const int numEntityDefs = world->entityDefs.Num();
	if( stampWrapped )
	{
		if( numEntityDefs > entitySeenStamp.Num() )
		{
			entitySeenStamp.SetNum( numEntityDefs );
		}
		if( entitySeenStamp.Num() > 0 )
		{
			memset( entitySeenStamp.Ptr(), 0, ( size_t )entitySeenStamp.Num() * sizeof( int ) );
		}
	}
	else if( numEntityDefs > entitySeenStamp.Num() )
	{
		const int prevNum = entitySeenStamp.Num();
		entitySeenStamp.SetNum( numEntityDefs );
		memset( entitySeenStamp.Ptr() + prevNum, 0, ( size_t )( numEntityDefs - prevNum ) * sizeof( int ) );
	}

	const int numLightDefs = world->lightDefs.Num();
	if( stampWrapped )
	{
		if( numLightDefs > lightSeenStamp.Num() )
		{
			lightSeenStamp.SetNum( numLightDefs );
		}
		if( lightSeenStamp.Num() > 0 )
		{
			memset( lightSeenStamp.Ptr(), 0, ( size_t )lightSeenStamp.Num() * sizeof( int ) );
		}
	}
	else if( numLightDefs > lightSeenStamp.Num() )
	{
		const int prevNum = lightSeenStamp.Num();
		lightSeenStamp.SetNum( numLightDefs );
		memset( lightSeenStamp.Ptr() + prevNum, 0, ( size_t )( numLightDefs - prevNum ) * sizeof( int ) );
	}

	int frameBuiltModels = 0;
	int frameBuiltTris = 0;
	const idVec3 eyeAbs = viewDef->renderView.vieworg;
	const idVec3d renderOriginD = viewDef->renderOrigin;
	const double ox = renderOriginD.x;
	const double oy = renderOriginD.y;
	const double oz = renderOriginD.z;

	// Grid areas (baked image & geometry only; backend decides live vs baked lightsets)
	ssrRtGridAreaSnapshot_t* gridAreas = ( ssrRtGridAreaSnapshot_t* )R_FrameAlloc( numAreas * ( int )sizeof( ssrRtGridAreaSnapshot_t ), FRAME_ALLOC_UNKNOWN );
	for( int a = 0; a < numAreas; a++ )
	{
		ssrRtGridAreaSnapshot_t& G = gridAreas[a];
		G.valid = false;
		G.bakedImage = NULL;
		const LightGrid& grid = world->portalAreas[a].lightGrid;
		if( grid.lightGridBounds[0] <= 0 || grid.lightGridBounds[1] <= 0 || grid.lightGridBounds[2] <= 0 ||
				grid.lightGridSize.x <= 0.0f || grid.lightGridSize.y <= 0.0f || grid.lightGridSize.z <= 0.0f )
		{
			continue;
		}
		if( grid.lightGridPoints.Num() <= 0 || grid.irradianceImage == NULL || grid.irradianceImage->IsDefaulted() )
		{
			continue;
		}
		const idVec3 gridOrigRel = ( idVec3d( grid.lightGridOrigin ) - renderOriginD ).ToVec3();
		G.origin.Set( gridOrigRel.x, gridOrigRel.y, gridOrigRel.z, 1.0f );
		G.size.Set( grid.lightGridSize.x, grid.lightGridSize.y, grid.lightGridSize.z, 1.0f );
		G.bounds.Set( ( float )grid.lightGridBounds[0], ( float )grid.lightGridBounds[1], ( float )grid.lightGridBounds[2], 1.0f );
		R_LightGridTileParms( grid, G.tile );
		G.bakedImage = grid.irradianceImage;
		G.valid = true;
	}

	lightAreaMask.SetNum( ( int )lightAreaWords );

	auto appendEntityInstance = [&]( idRenderEntityLocal* edef, int homeArea, const idRenderModel* modelPtr, const idRenderModelStatic* staticModel,
									 bool isAnimated, int numJoints, uint32 firstJoint, uint64 poseHash, float distSq )
	{
		const renderEntity_t& parms = edef->parms;
		const uint64 modelId = staticModel->EnsureSsrRtModelId();
		const uint32 geomGen = staticModel->ssrRtGeomGen;

		ssrRtFeModel_t* feEntry = R_SsrRtFindFeModel( modelId, geomGen, parms.customShader, parms.customSkin );
		if( feEntry == NULL )
		{
			const bool overBudget = ( frameBuiltModels > 0 ) && ( frameBuiltModels >= SSR_RT_MAX_FRAME_BUILD_MODELS || frameBuiltTris >= SSR_RT_MAX_FRAME_BUILD_TRIS );
			if( overBudget )
			{
				return;
			}
			feEntry = new ssrRtFeModel_t();
			feEntry->modelId = modelId;
			feEntry->geomGen = geomGen;
			feEntry->customShader = parms.customShader;
			feEntry->customSkin = parms.customSkin;
			feEntry->numRtSurfaces = 0u;
			feEntry->hasAnyGeometry = false;
			feEntry->hasAnyDynamic = false;
			feEntry->hasAnyGuiSensitive = false;
			feEntry->confirmed = false;
			feEntry->sentSeq = gatherSeq;

			ssrRtModelPayload_t* payload = R_SsrRtBuildModelPayloadInternal( modelPtr, staticModel, isAnimated, numJoints, modelId, geomGen, parms.customShader, parms.customSkin, homeArea, world, decalBrushBlendActive, viewDef->renderView, parms, feEntry );
			staticModel->ssrRtCached = true;

			const int feIdx = s_FeModels.Append( feEntry );
			s_FeModelHash.Add( SsrRtHashModelKey( modelId, geomGen, parms.customShader, parms.customSkin ), feIdx );

			ssrRtPayloadBox_t* box = ( ssrRtPayloadBox_t* )R_FrameAlloc( ( int )sizeof( ssrRtPayloadBox_t ), FRAME_ALLOC_UNKNOWN );
			new( box ) ssrRtPayloadBox_t();
			box->ptr.store( payload, std::memory_order_release );
			box->frameNext = s_FramePayloadHeads[s_CurrentSmpSlot];
			s_FramePayloadHeads[s_CurrentSmpSlot] = box;
			newPayloads.Append( box );

			int totalPayloadTris = 0;
			for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
			{
				totalPayloadTris += payload->buckets[b].tris.Num();
			}
			frameBuiltModels++;
			frameBuiltTris += totalPayloadTris;
		}
		else if( !feEntry->confirmed && feEntry->sentSeq <= pubExecuted && ( gatherSeq - feEntry->sentSeq ) > ( uint64 )NUM_FRAME_DATA )
		{
			// Previous frame carrying this payload was dropped before backend Execute; rebuild under budget
			const bool overBudget = ( frameBuiltModels > 0 ) && ( frameBuiltModels >= SSR_RT_MAX_FRAME_BUILD_MODELS || frameBuiltTris >= SSR_RT_MAX_FRAME_BUILD_TRIS );
			if( !overBudget )
			{
				ssrRtModelPayload_t* payload = R_SsrRtBuildModelPayloadInternal( modelPtr, staticModel, isAnimated, numJoints, modelId, geomGen, parms.customShader, parms.customSkin, homeArea, world, decalBrushBlendActive, viewDef->renderView, parms, feEntry );
				feEntry->sentSeq = gatherSeq;
				staticModel->ssrRtCached = true;

				ssrRtPayloadBox_t* box = ( ssrRtPayloadBox_t* )R_FrameAlloc( ( int )sizeof( ssrRtPayloadBox_t ), FRAME_ALLOC_UNKNOWN );
				new( box ) ssrRtPayloadBox_t();
				box->ptr.store( payload, std::memory_order_release );
				box->frameNext = s_FramePayloadHeads[s_CurrentSmpSlot];
				s_FramePayloadHeads[s_CurrentSmpSlot] = box;
				newPayloads.Append( box );

				int totalPayloadTris = 0;
				for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
				{
					totalPayloadTris += payload->buckets[b].tris.Num();
				}
				frameBuiltModels++;
				frameBuiltTris += totalPayloadTris;
			}
		}

		if( !feEntry->hasAnyGeometry )
		{
			return;
		}

		uint32 gridAreaIdx = ( homeArea >= 0 && gridAreas[homeArea].valid ) ? ( uint32 )homeArea : SSR_RT_AREA_NONE;
		tempInstAreas.SetNum( 0 );
		for( areaReference_t* r = edef->entityRefs; r != NULL; r = r->ownerNext )
		{
			if( r->area != NULL && r->area->areaNum >= 0 && r->area->areaNum < numAreas )
			{
				const int rArea = r->area->areaNum;
				if( gridAreaIdx == SSR_RT_AREA_NONE && gridAreas[rArea].valid )
				{
					gridAreaIdx = ( uint32 )rArea;
				}
				tempInstAreas.AddUnique( ( uint32 )rArea );
			}
		}
		if( tempInstAreas.Num() == 0 && homeArea >= 0 )
		{
			tempInstAreas.Append( ( uint32 )homeArea );
		}
		const uint32 firstInstArea = ( uint32 )instAreas.Num();
		const uint32 numInstAreas = ( uint32 )tempInstAreas.Num();
		for( int ai = 0; ai < tempInstAreas.Num(); ai++ )
		{
			instAreas.Append( tempInstAreas[ai] );
		}

		const bool hasGui = ( parms.gui[0] != NULL || parms.gui[1] != NULL || parms.gui[2] != NULL );
		const bool needDynMap = feEntry->hasAnyDynamic || ( parms.referenceShader != NULL ) || ( hasGui && feEntry->hasAnyGuiSensitive );
		uint32 firstDynMap = 0u;
		uint32 numDynMap = 0u;
		if( needDynMap && feEntry->numRtSurfaces > 0u )
		{
			firstDynMap = ( uint32 )dynSurfMap.Num();
			numDynMap = feEntry->numRtSurfaces;
			SsrRtReserve( dynSurfMap, ( int )( firstDynMap + numDynMap ) );
			memset( dynSurfMap.Ptr() + firstDynMap, 0, ( size_t )numDynMap * sizeof( uint32 ) );

			int worldAreaNum = -1;
			if( !isAnimated && idStr::Icmpn( staticModel->Name(), "_area", 5 ) == 0 )
			{
				worldAreaNum = atoi( staticModel->Name() + 5 );
				if( homeArea >= 0 && worldAreaNum != homeArea )
				{
					worldAreaNum = homeArea;
				}
			}

			for( int ms = 0; ms < feEntry->surfMeta.Num(); ms++ )
			{
				const ssrRtFeSurfMeta_t& sm = feEntry->surfMeta[ms];
				const bool surfDyn = sm.isDynamic || ( parms.referenceShader != NULL ) || ( hasGui && sm.guiSensitive );
				if( !surfDyn )
				{
					continue;
				}
				const emissivePanel_t* emissivePanel = ( worldAreaNum >= 0 ) ? world->FindEmissivePanelForAreaSurface( worldAreaNum, sm.origSurfIdx ) : NULL;
				const float* regs = SsrRtEvaluateShaderRegs( sm.shader, parms, viewDef->renderView, emissivePanel, scratchRegs );
				const materialCoverage_t dynCov = sm.shader->Coverage();
				const bool drawn = sm.shader->IsDrawn() && ( dynCov == MC_OPAQUE || dynCov == MC_PERFORATED ||
					( !isAnimated && dynCov == MC_TRANSLUCENT && ( sm.shader->GetSort() <= SS_DECAL ) && sm.shader->TestMaterialFlag( MF_POLYGONOFFSET ) && !sm.shader->TestMaterialFlag( MF_PPR ) && !sm.shader->TestMaterialFlag( MF_REFRACT ) ) );

				ssrRtSurfaceEval_t evalSurf;
				SsrRtEvaluateSurfaceFrontend( sm.shader, parms, viewDef->renderView, regs, drawn, true, dynInters, dynStages, evalSurf );
				const uint32 dynSurfIdx = ( uint32 )dynSurfaces.Append( evalSurf );
				dynSurfMap[firstDynMap + sm.localSurfIdx] = dynSurfIdx | SSR_RT_DYN_BIT;
			}
		}

		const idVec3 relOrigin = ( idVec3d( parms.origin ) - renderOriginD ).ToVec3();
		ssrRtInstSnapshot_t inst;
		inst.modelId = modelId;
		inst.geomGen = geomGen;
		inst.customShader = parms.customShader;
		inst.customSkin = parms.customSkin;
		inst.areaIndex = gridAreaIdx;
		inst.suppressShadowInLightID = ( uint32 )parms.suppressShadowInLightID;
		inst.firstInstArea = firstInstArea;
		inst.numInstAreas = numInstAreas;
		inst.firstDynSurfMap = firstDynMap;
		inst.numDynSurfMap = numDynMap;
		inst.modelToWorld[0].Set( parms.axis[0][0], parms.axis[1][0], parms.axis[2][0], relOrigin.x );
		inst.modelToWorld[1].Set( parms.axis[0][1], parms.axis[1][1], parms.axis[2][1], relOrigin.y );
		inst.modelToWorld[2].Set( parms.axis[0][2], parms.axis[1][2], parms.axis[2][2], relOrigin.z );
		inst.noShadow = parms.noShadow || ( parms.suppressShadowInViewID != 0 && parms.suppressShadowInViewID == viewDef->renderView.viewID );
		inst.isAnimated = isAnimated;
		inst.entityUniqueId = isAnimated ? ( ( edef->uniqueId != 0 ) ? edef->uniqueId : ( edef->index + 1 ) ) : 0;
		inst.firstJoint = firstJoint;
		inst.numJoints = ( uint32 )numJoints;
		inst.poseHash = poseHash;
		inst.distToEyeSq = distSq;
		instances.Append( inst );
	};

	const bool animEnabled = r_ssrRtAnim.GetBool();
	const bool allowPlayerBody = animEnabled && r_ssrRtPlayerBody.GetBool();
	const bool allowOffscreen = animEnabled && r_ssrRtAnimOffscreen.GetBool();
	const float offscreenMaxDist = Max( 64.0f, r_ssrRtAnimOffscreenDist.GetFloat() );
	const float offscreenMaxDistSq = offscreenMaxDist * offscreenMaxDist;

	const bool useAreaPack = r_areaEntityPack.GetBool() && world->cullHot != NULL;
	const renderEntityCullHot_t* cullHot = world->cullHot;
	const int cullHotCap = world->cullHotCap;
	const int ssrViewID = viewDef->renderView.viewID;
	const uint32 rtWantedMask = REHF_RT_STATIC_MODEL | ( animEnabled ? REHF_RT_SKINNED_MODEL : 0u );
#if !defined( ID_RETAIL )
	const bool verifyAreaPack = useAreaPack && r_areaEntityVerify.GetBool();
	int packSeenCount = 0;
#endif

	auto processSsrEntity = [&]( idRenderEntityLocal* edef, const int homeArea, const bool isPlayerSuppressed )
	{
		const renderEntity_t& parms = edef->parms;
		if( parms.xrayIndex == 2 )
		{
			return;
		}
		if( ( parms.entityFlags & ( RE_FLAG_GPU_CLOTH | RE_FLAG_DEBRIS_PIECE ) ) != 0 )
		{
			return;
		}

		const dynamicModel_t dynType = parms.hModel->IsDynamicModel();
		if( animEnabled && dynType == DM_CACHED && parms.hModel->NumJoints() > 0 && parms.hModel->NumRtSkinSurfaces() > 0 )
		{
			float distSq = 0.0f;
			const idBounds& gb = edef->globalReferenceBounds;
			if( !gb.IsCleared() )
			{
				const idVec3 clamped(
					idMath::ClampFloat( gb[0].x, gb[1].x, eyeAbs.x ),
					idMath::ClampFloat( gb[0].y, gb[1].y, eyeAbs.y ),
					idMath::ClampFloat( gb[0].z, gb[1].z, eyeAbs.z ) );
				distSq = ( clamped - eyeAbs ).LengthSqr();
			}
			else
			{
				distSq = ( parms.origin - eyeAbs ).LengthSqr();
			}

			const uint64 curPoseCheck = R_ReadEntityPoseVersion( &parms );
			const bool poseVersionCurrent = ( curPoseCheck == 0 ) || ( curPoseCheck == edef->lastBuiltPoseVersion );
			const bool poseCurrent = ( edef->dynamicModel != NULL ) && poseVersionCurrent &&
				( edef->dynamicModelFrameCount == tr.frameCount || parms.callback == NULL );
			if( poseCurrent && !isPlayerSuppressed )
			{
				ssrRtAnimCand_t c;
				c.edef = edef;
				c.homeArea = homeArea;
				c.distSq = distSq;
				c.isPlayerSuppressed = false;
				animReadyCands.Append( c );
			}
			else if( isPlayerSuppressed || ( allowOffscreen && distSq <= offscreenMaxDistSq ) )
			{
				ssrRtAnimCand_t c;
				c.edef = edef;
				c.homeArea = homeArea;
				c.distSq = distSq;
				c.isPlayerSuppressed = isPlayerSuppressed;
				animOffscreenCands.Append( c );
			}
			return;
		}

		if( isPlayerSuppressed || parms.callback != NULL || ( parms.entityFlags & RE_FLAG_NO_STATIC_SHADOW_CACHE ) != 0 || dynType != DM_STATIC )
		{
			return;
		}

		const idRenderModelStatic* staticModel = parms.hModel->AsStaticModel();
		if( staticModel == NULL )
		{
			return;
		}
		appendEntityInstance( edef, homeArea, parms.hModel, staticModel, false, 0, 0u, 0ull, 0.0f );
	};

	for( int a = 0; a < numAreas; a++ )
	{
		if( viewDef->connectedAreas != NULL && !viewDef->connectedAreas[a] )
		{
			continue;
		}
		portalArea_t* area = &world->portalAreas[a];

		if( useAreaPack )
		{
			const portalAreaEntityPack_t& pack = area->entityPack;
			const uint32* entries = pack.entries;
			const int packNum = pack.num;
			for( int slot = 0; slot < packNum; slot++ )
			{
				const uint32 entry = entries[ slot ];
				if( ( entry & AREA_ENTITY_TOMBSTONE ) != 0 )
				{
					continue;
				}
				const int eIdx = ( int )entry;
				if( eIdx < 0 || eIdx >= numEntityDefs )
				{
					continue;
				}
				if( entitySeenStamp[ eIdx ] == seenStamp )
				{
					continue;
				}
				entitySeenStamp[ eIdx ] = seenStamp;
#if !defined( ID_RETAIL )
				if( unlikely( verifyAreaPack ) )
				{
					packSeenCount++;
				}
#endif

				// WP-AD2: fast early rejects from 64-B cullHot BEFORE touching cold edef.
				// CRITICAL: NEVER reject non-visible defs here — RT reflections specifically gather offscreen geometry!
				bool isPlayerSuppressed = false;
				idRenderEntityLocal* edef = NULL;
				if( eIdx < cullHotCap )
				{
					const renderEntityCullHot_t& hot = cullHot[ eIdx ];
					const uint32 hFlags = hot.flags;
					if( ( hFlags & rtWantedMask ) == 0 ||
						( hFlags & ( REHF_WEAPON_DEPTH_HACK | REHF_MODEL_DEPTH_HACK ) ) != 0 )
					{
						continue;
					}
					const int suppressID = ( hot.suppressSurfaceInViewID != VIEWID_COLD_FALLBACK )
						? ( int )hot.suppressSurfaceInViewID
						: ( ( edef = world->entityDefs[ eIdx ] ) != NULL ? edef->parms.suppressSurfaceInViewID : 0 );
					isPlayerSuppressed = ( suppressID != 0 && suppressID == ssrViewID );
					if( isPlayerSuppressed && ( !allowPlayerBody || ( hFlags & REHF_RT_SKINNED_MODEL ) == 0 ) )
					{
						continue;
					}
					const int allowID = ( hot.allowSurfaceInViewID != VIEWID_COLD_FALLBACK )
						? ( int )hot.allowSurfaceInViewID
						: ( ( edef != NULL ? edef : ( edef = world->entityDefs[ eIdx ] ) ) != NULL ? edef->parms.allowSurfaceInViewID : 0 );
					if( allowID && allowID != ssrViewID )
					{
						continue;
					}
					if( edef == NULL )
					{
						edef = world->entityDefs[ eIdx ];
					}
					if( edef == NULL )
					{
						continue;
					}
				}
				else
				{
					edef = world->entityDefs[ eIdx ];
					if( edef == NULL )
					{
						continue;
					}
					const renderEntity_t& parms = edef->parms;
					if( parms.hModel == NULL || parms.weaponDepthHack || parms.modelDepthHack != 0.0f || parms.hModel->DepthHack() != 0.0f )
					{
						continue;
					}
					isPlayerSuppressed = ( parms.suppressSurfaceInViewID != 0 && parms.suppressSurfaceInViewID == ssrViewID );
					if( isPlayerSuppressed && !allowPlayerBody )
					{
						continue;
					}
					if( parms.allowSurfaceInViewID && parms.allowSurfaceInViewID != ssrViewID )
					{
						continue;
					}
				}

				processSsrEntity( edef, a, isPlayerSuppressed );
			}
		}
		else
		{
			for( areaReference_t* eref = area->entityRefs.areaNext; eref != &area->entityRefs; eref = eref->areaNext )
			{
				idRenderEntityLocal* edef = eref->entity;
				if( edef == NULL || edef->index < 0 || edef->index >= numEntityDefs )
				{
					continue;
				}
				if( entitySeenStamp[edef->index] == seenStamp )
				{
					continue;
				}
				entitySeenStamp[edef->index] = seenStamp;

				const renderEntity_t& parms = edef->parms;
				if( parms.hModel == NULL || parms.weaponDepthHack || parms.modelDepthHack != 0.0f || parms.hModel->DepthHack() != 0.0f )
				{
					continue;
				}
				const bool isPlayerSuppressed = ( parms.suppressSurfaceInViewID != 0 && parms.suppressSurfaceInViewID == ssrViewID );
				if( isPlayerSuppressed && !allowPlayerBody )
				{
					continue;
				}
				if( parms.allowSurfaceInViewID && parms.allowSurfaceInViewID != ssrViewID )
				{
					continue;
				}

				processSsrEntity( edef, a, isPlayerSuppressed );
			}
		}

		// Lights reachable in connected areas (regular + blend)
		for( areaReference_t* lref = area->lightRefs.areaNext; lref != &area->lightRefs; lref = lref->areaNext )
		{
			idRenderLightLocal* ldef = lref->light;
			if( ldef == NULL || ldef->index < 0 || ldef->index >= numLightDefs )
			{
				continue;
			}
			if( lightSeenStamp[ldef->index] == seenStamp )
			{
				continue;
			}
			lightSeenStamp[ldef->index] = seenStamp;

			if( ldef->parms.allowLightInViewID && ldef->parms.allowLightInViewID != viewDef->renderView.viewID )
			{
				continue;
			}
			if( ldef->parms.suppressLightInViewID && ldef->parms.suppressLightInViewID == viewDef->renderView.viewID )
			{
				continue;
			}
			const idMaterial* lightShader = ldef->lightShader;
			if( lightShader == NULL || lightShader->IsFogLight() )
			{
				continue;
			}
			const bool blendLight = lightShader->IsBlendLight();
			if( blendLight && r_skipBlendLights.GetBool() )
			{
				continue;
			}

			// Compute light-to-area mask with closed-portal cutoff parity
			memset( lightAreaMask.Ptr(), 0, ( size_t )lightAreaWords * sizeof( uint32 ) );
			bool anyArea = false;
			for( const areaReference_t* ref = ldef->references; ref != NULL; ref = ref->ownerNext )
			{
				if( ref->area != NULL && ref->area->areaNum >= 0 && ref->area->areaNum < numAreas )
				{
					const int la = ref->area->areaNum;
					if( viewDef->connectedAreas != NULL && !viewDef->connectedAreas[la] )
					{
						continue;
					}
					if( SsrRtRayBakeLightAreaCutOff( world, ldef, la ) )
					{
						continue;
					}
					lightAreaMask[la >> 5] |= ( 1u << ( la & 31 ) );
					anyArea = true;
				}
			}
			if( !anyArea )
			{
				continue;
			}

			float fade = 1.0f;
			if( r_distanceCull.GetBool() )
			{
				int cullReason = 0;
				fade = R_VisibilityFade( ldef->globalLightBounds, ldef->parms.maxVisDist, ldef->parms.minVisPixels, viewDef, cullReason );
				if( fade <= 0.0f )
				{
					continue;
				}
			}

			scratchRegs.SetNum( Max( 1, lightShader->GetNumRegisters() ) );
			viewLight_t vLight;
			viewEmitter_t vEmitter;
			if( !R_BakeViewLight( ldef, viewDef->renderView, scratchRegs.Ptr(), &vEmitter, &vLight, false ) )
			{
				continue;
			}
			vLight.cullFade = fade;
			const float viewLightScale = R_LightScaleForView( viewDef );
			recordLight_t base;
			R_LightListBakeRecord( &vLight, viewLightScale, base );

			const bool emitter = !blendLight && R_LightUsesEmitterPath( &vLight );
			const bool shadows = !blendLight && ldef->LightCastsShadows();
			const bool ambient = !blendLight && lightShader->IsAmbientLight();
			uint32 baseFlags = 0u;
			if( shadows )				baseFlags |= SSR_RT_LIGHT_SHADOWS;
			if( ldef->parms.parallel )	baseFlags |= SSR_RT_LIGHT_PARALLEL;
			if( ambient )				baseFlags |= SSR_RT_LIGHT_AMBIENT;
			if( ldef->parms.pointLight )baseFlags |= SSR_RT_LIGHT_POINT;
			if( ldef->parms.noSpecular )			baseFlags |= SSR_RT_LIGHT_NOSPECULAR;
			if( ldef->parms.noSpecularDiffuseOnly )	baseFlags |= SSR_RT_LIGHT_BOUNCE_NOSPEC;
			if( emitter )				baseFlags |= SSR_RT_LIGHT_EMITTER;
			if( blendLight )			baseFlags |= SSR_RT_LIGHT_BLEND;
			const uint32 spectrumBits = ( ( uint32 )lightShader->Spectrum() & 0xFFFFu ) << 16u;

			const idVec3 origRel( ( float )( ( double )base.originInvRadiusSq.x - ox ),
								  ( float )( ( double )base.originInvRadiusSq.y - oy ),
								  ( float )( ( double )base.originInvRadiusSq.z - oz ) );
			const idBounds& gb = ldef->globalLightBounds;
			const idVec4 boundsMinRel( ( float )( ( double )gb[0].x - ox ), ( float )( ( double )gb[0].y - oy ), ( float )( ( double )gb[0].z - oz ), 0.0f );
			const idVec4 boundsMaxRel( ( float )( ( double )gb[1].x - ox ), ( float )( ( double )gb[1].y - oy ), ( float )( ( double )gb[1].z - oz ), 0.0f );

			auto shiftPlane = [&]( const idVec4& p ) -> idVec4
			{
				const double nw = ( double )p.w + ( double )p.x * ox + ( double )p.y * oy + ( double )p.z * oz;
				return idVec4( p.x, p.y, p.z, ( float )nw );
			};

			const float distSq = ldef->parms.parallel ? 0.0f : ( ldef->globalLightOrigin - eyeAbs ).LengthSqr();
			uint32 lightAreaOff = SSR_RT_NO_INDEX;
			auto ensureLightAreaStored = [&]() -> uint32
			{
				if( lightAreaOff == SSR_RT_NO_INDEX )
				{
					lightAreaOff = ( uint32 )lightAreaPool.Num();
					if( lightAreaWords > 0u )
					{
						SsrRtReserve( lightAreaPool, ( int )( lightAreaOff + lightAreaWords ) );
						memcpy( lightAreaPool.Ptr() + lightAreaOff, lightAreaMask.Ptr(), ( size_t )lightAreaWords * sizeof( uint32 ) );
					}
				}
				return lightAreaOff;
			};
			for( int st = 0; st < lightShader->GetNumStages(); st++ )
			{
				const shaderStage_t* stage = lightShader->GetStage( st );
				if( !scratchRegs[stage->conditionRegister] )
				{
					continue;
				}
				const int* reg = stage->color.registers;
				if( emitter && ldef->parms.emitter.textureMode == EMT_COLOR &&
						scratchRegs[reg[0]] <= 0.0f && scratchRegs[reg[1]] <= 0.0f && scratchRegs[reg[2]] <= 0.0f )
				{
					continue;
				}
				int blendWord = 0;
				if( blendLight )
				{
					blendWord = RtBlendWord( stage->drawStateBits );
					if( blendWord < 0 )
					{
						continue;
					}
				}

				ssrRtLightCand_t cand;
				cand.distSq = distSq;
				cand.areaBitsOffset = 0u;
				rtLight_t& L = cand.snap.data;
				memset( &L, 0, sizeof( L ) );
				L.originInvRadiusSq.Set( origRel.x, origRel.y, origRel.z, base.originInvRadiusSq.w );
				if( blendLight )
				{
					L.color.Set( idMath::ClampFloat( 0.0f, 1.0f, scratchRegs[reg[0]] ),
								 idMath::ClampFloat( 0.0f, 1.0f, scratchRegs[reg[1]] ),
								 idMath::ClampFloat( 0.0f, 1.0f, scratchRegs[reg[2]] ),
								 idMath::ClampFloat( 0.0f, 1.0f, scratchRegs[reg[3]] ) );
				}
				else if( emitter && ldef->parms.emitter.textureMode == EMT_COLOR )
				{
					L.color.Set( base.color.x, base.color.y, base.color.z, base.color.w );
					if( L.color.x <= 0.0f && L.color.y <= 0.0f && L.color.z <= 0.0f )
					{
						continue;
					}
				}
				else
				{
					const float stageScale = viewLightScale * fade;
					L.color.Set( stageScale * scratchRegs[reg[0]],
								 stageScale * scratchRegs[reg[1]],
								 stageScale * scratchRegs[reg[2]],
								 base.color.w );
					if( L.color.x <= 0.0f && L.color.y <= 0.0f && L.color.z <= 0.0f )
					{
						continue;
					}
				}
				cand.areaBitsOffset = ensureLightAreaStored();
				L.spotDir = base.spotDir;
				L.boundsMin = boundsMinRel;
				L.boundsMax = boundsMaxRel;

				idPlane projPlanes[4];
				for( int p = 0; p < 4; p++ )
				{
					projPlanes[p] = vLight.lightProject[p];
				}
				L.volumeS = shiftPlane( projPlanes[0].ToVec4() );
				L.volumeT = shiftPlane( projPlanes[1].ToVec4() );

				uint32 stFlags = baseFlags;
				if( stage->texture.hasMatrix && !emitter && !blendLight )
				{
					float matrix[16];
					RB_GetShaderTextureMatrix( scratchRegs.Ptr(), &stage->texture, matrix );
					idPlane matPlanes[3] = { projPlanes[0], projPlanes[1], projPlanes[2] };
					RB_BakeTextureMatrixIntoTexgen( matPlanes, matrix );
					projPlanes[0] = matPlanes[0];
					projPlanes[1] = matPlanes[1];
					stFlags |= SSR_RT_LIGHT_MATRIX;
				}
				for( int p = 0; p < 4; p++ )
				{
					L.lightProject[p] = shiftPlane( projPlanes[p].ToVec4() );
				}

				L.meta[0] = ( stFlags & 0xFFFFu ) | spectrumBits;
				L.meta[1] = blendLight ? ( uint32 )blendWord : ( uint32 )ldef->parms.lightId;
				cand.snap.isEmitter = emitter;
				cand.snap.recordUniqueId = blendLight ? 0 : ldef->uniqueId;
				if( emitter )
				{
					cand.snap.projImage = NULL;
					cand.snap.falloffImage = NULL;
					L.emitter[0] = vEmitter.parms[0];
					L.emitter[1] = vEmitter.parms[1];
					L.emitter[2] = vEmitter.parms[2];
					regLightCands.Append( cand );
					break;
				}
				cand.snap.projImage = stage->texture.image;
				cand.snap.falloffImage = vLight.falloffImage;
				if( blendLight )
				{
					blendLightCands.Append( cand );
				}
				else
				{
					regLightCands.Append( cand );
				}
			}
		}
	}

#if !defined( ID_RETAIL )
	if( unlikely( verifyAreaPack ) )
	{
		// WP-AD2: verify exact entitySeenStamp count & membership parity against stock area->entityRefs walk
		int stockSeenCount = 0;
		idList<byte> stockSeen;
		stockSeen.SetNum( numEntityDefs );
		if( numEntityDefs > 0 )
		{
			memset( stockSeen.Ptr(), 0, ( size_t )numEntityDefs );
		}
		for( int a = 0; a < numAreas; a++ )
		{
			if( viewDef->connectedAreas != NULL && !viewDef->connectedAreas[a] )
			{
				continue;
			}
			portalArea_t* area = &world->portalAreas[a];
			for( areaReference_t* eref = area->entityRefs.areaNext; eref != &area->entityRefs; eref = eref->areaNext )
			{
				idRenderEntityLocal* edef = eref->entity;
				if( edef == NULL || edef->index < 0 || edef->index >= numEntityDefs )
				{
					continue;
				}
				if( stockSeen[ edef->index ] == 0 )
				{
					stockSeen[ edef->index ] = 1;
					stockSeenCount++;
					if( entitySeenStamp[ edef->index ] != seenStamp )
					{
						common->Error( "r_areaEntityVerify: SsrRtPass missed entity %d in area %d", edef->index, a );
					}
				}
			}
		}
		if( stockSeenCount != packSeenCount )
		{
			common->Error( "r_areaEntityVerify: SsrRtPass entitySeenStamp count mismatch (pack %d vs stock %d)", packSeenCount, stockSeenCount );
		}
	}
#endif

	auto cmpFiniteDist = []( float a, float b ) -> int
	{
		const bool fa = std::isfinite( a );
		const bool fb = std::isfinite( b );
		if( fa != fb )
		{
			return fa ? -1 : 1;
		}
		if( fa && a != b )
		{
			return ( a < b ) ? -1 : 1;
		}
		return 0;
	};

	if( animOffscreenCands.Num() > 0 )
	{
		const int poseCap = Min( animOffscreenCands.Num(), SSR_RT_MAX_OFFSCREEN_POSES_PER_FRAME );
		if( animOffscreenCands.Num() > 1 )
		{
			auto offscreenCmp = [&]( const ssrRtAnimCand_t& a, const ssrRtAnimCand_t& b ) -> bool
			{
				if( a.isPlayerSuppressed != b.isPlayerSuppressed )
				{
					return a.isPlayerSuppressed;
				}
				const int dc = cmpFiniteDist( a.distSq, b.distSq );
				if( dc != 0 )
				{
					return dc < 0;
				}
				const int ia = ( a.edef != NULL ) ? a.edef->index : INT_MAX;
				const int ib = ( b.edef != NULL ) ? b.edef->index : INT_MAX;
				return ia < ib;
			};
			std::partial_sort( animOffscreenCands.Ptr(), animOffscreenCands.Ptr() + poseCap, animOffscreenCands.Ptr() + animOffscreenCands.Num(), offscreenCmp );
		}
		for( int i = 0; i < poseCap; i++ )
		{
			ssrRtAnimCand_t c = animOffscreenCands[i];
			R_EnsureEntityDefCallback( c.edef, &viewDef->renderView );
			R_EntityDefDynamicModel( c.edef );
			const renderEntity_t& p2 = c.edef->parms;
			if( c.edef->dynamicModel == NULL || p2.hModel == NULL || p2.weaponDepthHack || p2.modelDepthHack != 0.0f || p2.hModel->DepthHack() != 0.0f ||
				p2.hModel->IsDynamicModel() != DM_CACHED || p2.hModel->NumJoints() <= 0 || p2.hModel->NumRtSkinSurfaces() <= 0 )
			{
				continue;
			}
			animReadyCands.Append( c );
		}
	}

	if( animReadyCands.Num() > 0 )
	{
		if( animReadyCands.Num() > 1 )
		{
			auto readyCmp = [&]( const ssrRtAnimCand_t& a, const ssrRtAnimCand_t& b ) -> bool
			{
				const int dc = cmpFiniteDist( a.distSq, b.distSq );
				if( dc != 0 )
				{
					return dc < 0;
				}
				const int ia = ( a.edef != NULL ) ? a.edef->index : INT_MAX;
				const int ib = ( b.edef != NULL ) ? b.edef->index : INT_MAX;
				return ia < ib;
			};
			std::sort( animReadyCands.Ptr(), animReadyCands.Ptr() + animReadyCands.Num(), readyCmp );
		}

		const int lodBias = idMath::ClampInt( 0, 3, r_ssrRtAnimLodBias.GetInteger() );
		const int protoCount = r_ssrRtAnimProtoCount.GetInteger();
		const int firstAnimInstStart = instances.Num();

		for( int ci = 0; ci < animReadyCands.Num(); ci++ )
		{
			const ssrRtAnimCand_t& c = animReadyCands[ci];
			idRenderEntityLocal* edef = c.edef;
			const renderEntity_t& parms = edef->parms;
			const idRenderModelStatic* snap = ( edef->dynamicModel != NULL ) ? edef->dynamicModel->AsStaticModel() : NULL;
			idRenderModel* baseModel = parms.hModel;
			const int numJoints = baseModel->NumJoints();
			if( snap == NULL || snap->jointsInverted == NULL || snap->numInvertedJoints < numJoints || numJoints <= 0 )
			{
				continue;
			}

			const idRenderModel* rtSource = baseModel;
			const idJointMat* useJointsInv = snap->jointsInverted;
			const uint64 curPoseVersion = R_ReadEntityPoseVersion( &parms );

			if( lodBias > 0 && baseModel->NumLods() > 0 )
			{
				const int pickLod = Min( baseModel->NumLods(), lodBias );
				idRenderModel* sib = baseModel->Lod( pickLod );
				if( sib != NULL && sib != baseModel && sib->IsDynamicModel() == DM_CACHED && sib->NumJoints() == numJoints && sib->NumRtSkinSurfaces() > 0 )
				{
					const int slot = pickLod - 1;
					const idRenderModelStatic* sibStatic = sib->AsStaticModel();
					const bool canShareBaseJoints = ( r_frontendPoseCache.GetBool() && sibStatic != NULL && sibStatic->sharesRigWithBase &&
						edef->sharedJointsValid && curPoseVersion != 0 && edef->sharedJointsPoseVersion == curPoseVersion &&
						snap->jointsInverted != NULL && snap->numInvertedJoints >= numJoints );
					const idRenderModelStatic* lodSnap = ( slot >= 0 && slot < 3 && edef->lodDynamicModelFrameCount[slot] == tr.frameCount && edef->lodDynamicModel[slot] != NULL )
						? edef->lodDynamicModel[slot]->AsStaticModel()
						: NULL;
					if( canShareBaseJoints )
					{
						rtSource = sib;
						useJointsInv = snap->jointsInverted;
					}
					else if( lodSnap != NULL && lodSnap->jointsInverted != NULL && lodSnap->numInvertedJoints >= numJoints )
					{
						rtSource = sib;
						useJointsInv = lodSnap->jointsInverted;
					}
					else if( parms.joints != NULL && parms.numJoints == numJoints && sib->GetInvertedDefaultPose() != NULL )
					{
						sibJointsStorage.SetNum( numJoints );
						const idJointMat* sibInv = sib->GetInvertedDefaultPose();
						for( int j = 0; j < numJoints; j++ )
						{
							idJointMat::Multiply( sibJointsStorage[j], parms.joints[j], sibInv[j] );
						}
						rtSource = sib;
						useJointsInv = sibJointsStorage.Ptr();
					}
				}
			}

			const idRenderModelStatic* rtStatic = ( rtSource != NULL ) ? rtSource->AsStaticModel() : NULL;
			if( rtStatic == NULL )
			{
				continue;
			}

			const int entityUniqueId = ( edef->uniqueId != 0 ) ? edef->uniqueId : ( edef->index + 1 );
			ssrRtFeAnimPoseEntry_t* poseEntry = R_SsrRtFindOrCreateFeAnimPose( entityUniqueId, gatherSeq );
			const size_t jByteLen = ( size_t )numJoints * sizeof( idJointMat );
			uint64 poseHash = 0ull;
			// WP-F1 §5.1: fast-path skip FNV-1a joint hashing ONLY when poseVersion is non-zero, matches cache, and protoCount == 0
			if( r_frontendPoseCache.GetBool() && curPoseVersion != 0 && curPoseVersion == poseEntry->poseVersion && protoCount == 0 &&
				poseEntry->rtSource == rtSource && poseEntry->geomGen == rtStatic->ssrRtGeomGen && poseEntry->numJoints == numJoints )
			{
				poseHash = poseEntry->poseHash;
			}
			else
			{
				poseHash = SsrRtHashBytes64( 14695981039346656037ull, useJointsInv, jByteLen );
				if( protoCount > 0 && instances.Num() == firstAnimInstStart )
				{
					poseHash ^= ( ( uint64 )tr.frameCount * 0x9E3779B97F4A7C15ull );
				}
				poseEntry->rtSource = rtSource;
				poseEntry->geomGen = rtStatic->ssrRtGeomGen;
				poseEntry->numJoints = numJoints;
				poseEntry->poseVersion = ( protoCount == 0 ) ? curPoseVersion : 0ull;
				poseEntry->poseHash = poseHash;
			}
			poseEntry->lastUsedGatherSeq = gatherSeq;

			const uint32 firstJoint = ( uint32 )animJoints.Num();
			animJoints.SetNum( ( int )firstJoint + numJoints );
			memcpy( animJoints.Ptr() + firstJoint, useJointsInv, jByteLen );

			appendEntityInstance( edef, c.homeArea, rtSource, rtStatic, true, numJoints, firstJoint, poseHash, c.distSq );
		}

		if( protoCount > 0 && instances.Num() > firstAnimInstStart )
		{
			const ssrRtInstSnapshot_t protoSrc = instances[firstAnimInstStart];
			int curAnim = 0;
			for( int ii = firstAnimInstStart; ii < instances.Num(); ii++ )
			{
				if( instances[ii].isAnimated )
				{
					curAnim++;
				}
			}
			int cloneIdx = 0;
			while( curAnim < protoCount )
			{
				ssrRtInstSnapshot_t clone = protoSrc;
				clone.entityUniqueId = -( cloneIdx + 1 );
				const int gridIdx = cloneIdx + 1;
				clone.modelToWorld[0].w += ( float )( ( gridIdx % 5 ) - 2 ) * 48.0f;
				clone.modelToWorld[1].w += ( float )( gridIdx / 5 ) * 48.0f;
				clone.poseHash = protoSrc.poseHash ^ ( ( uint64 )( cloneIdx + 1 ) * 0xBF58476D1CE4E5B9ull );
				instances.Append( clone );
				curAnim++;
				cloneIdx++;
			}
		}
	}

	if( instances.Num() == 0 && newPayloads.Num() == 0 )
	{
		return;
	}

	const int keepRegLights = Min( regLightCands.Num(), SSR_RT_MAX_LIGHTS );
	const int keepBlendLights = Min( blendLightCands.Num(), SSR_RT_MAX_BLEND_LIGHTS );
	const int totalLights = keepRegLights + keepBlendLights;

	ssrRtView_t* outView = ( ssrRtView_t* )R_ClearedFrameAlloc( ( int )sizeof( ssrRtView_t ), FRAME_ALLOC_UNKNOWN );
	outView->worldKey = curWorldKey;
	outView->worldSerial = curWorldSerial;
	outView->decalBrushBlendActive = decalBrushBlendActive;
	outView->gatherSeq = gatherSeq;
	outView->ambientScale = R_LightScaleForView( viewDef ) * r_forceAmbient.GetFloat();
	outView->lightAreaWords = lightAreaWords;
	outView->gridAreas = gridAreas;
	outView->numGridAreas = numAreas;

	if( newPayloads.Num() > 0 )
	{
		outView->newPayloads = ( ssrRtPayloadBox_t** )R_FrameAlloc( newPayloads.Num() * ( int )sizeof( ssrRtPayloadBox_t* ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->newPayloads, newPayloads.Ptr(), ( size_t )newPayloads.Num() * sizeof( ssrRtPayloadBox_t* ) );
		outView->numNewPayloads = newPayloads.Num();
	}
	if( instances.Num() > 0 )
	{
		outView->instances = ( ssrRtInstSnapshot_t* )R_FrameAlloc( instances.Num() * ( int )sizeof( ssrRtInstSnapshot_t ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->instances, instances.Ptr(), ( size_t )instances.Num() * sizeof( ssrRtInstSnapshot_t ) );
		outView->numInstances = instances.Num();
	}
	if( instAreas.Num() > 0 )
	{
		outView->instAreas = ( uint32* )R_FrameAlloc( instAreas.Num() * ( int )sizeof( uint32 ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->instAreas, instAreas.Ptr(), ( size_t )instAreas.Num() * sizeof( uint32 ) );
		outView->numInstAreas = instAreas.Num();
	}
	if( dynSurfMap.Num() > 0 )
	{
		outView->dynSurfMap = ( uint32* )R_FrameAlloc( dynSurfMap.Num() * ( int )sizeof( uint32 ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->dynSurfMap, dynSurfMap.Ptr(), ( size_t )dynSurfMap.Num() * sizeof( uint32 ) );
		outView->numDynSurfMap = dynSurfMap.Num();
	}
	if( dynSurfaces.Num() > 0 )
	{
		outView->dynSurfaces = ( ssrRtSurfaceEval_t* )R_FrameAlloc( dynSurfaces.Num() * ( int )sizeof( ssrRtSurfaceEval_t ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->dynSurfaces, dynSurfaces.Ptr(), ( size_t )dynSurfaces.Num() * sizeof( ssrRtSurfaceEval_t ) );
		outView->numDynSurfaces = dynSurfaces.Num();
	}
	if( dynInters.Num() > 0 )
	{
		outView->dynInters = ( ssrRtInterEval_t* )R_FrameAlloc( dynInters.Num() * ( int )sizeof( ssrRtInterEval_t ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->dynInters, dynInters.Ptr(), ( size_t )dynInters.Num() * sizeof( ssrRtInterEval_t ) );
		outView->numDynInters = dynInters.Num();
	}
	if( dynStages.Num() > 0 )
	{
		outView->dynStages = ( ssrRtStageEval_t* )R_FrameAlloc( dynStages.Num() * ( int )sizeof( ssrRtStageEval_t ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->dynStages, dynStages.Ptr(), ( size_t )dynStages.Num() * sizeof( ssrRtStageEval_t ) );
		outView->numDynStages = dynStages.Num();
	}
	if( animJoints.Num() > 0 )
	{
		outView->animJoints = ( idJointMat* )R_FrameAlloc( animJoints.Num() * ( int )sizeof( idJointMat ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->animJoints, animJoints.Ptr(), ( size_t )animJoints.Num() * sizeof( idJointMat ) );
		outView->numAnimJoints = animJoints.Num();
	}
	if( totalLights > 0 )
	{
		outView->lights = ( ssrRtLightSnapshot_t* )R_FrameAlloc( totalLights * ( int )sizeof( ssrRtLightSnapshot_t ), FRAME_ALLOC_UNKNOWN );
		outView->lightAreas = ( uint32* )R_FrameAlloc( totalLights * ( int )lightAreaWords * ( int )sizeof( uint32 ), FRAME_ALLOC_UNKNOWN );
		outView->numLights = keepRegLights;
		outView->numBlendLights = keepBlendLights;
		int writeIdx = 0;
		auto emitSelectedLights = [&]( const idList<ssrRtLightCand_t, TAG_RENDER>& cands, int keepCount )
		{
			if( keepCount <= 0 )
			{
				return;
			}
			if( cands.Num() <= keepCount )
			{
				for( int i = 0; i < keepCount; i++, writeIdx++ )
				{
					outView->lights[writeIdx] = cands[i].snap;
					if( lightAreaWords > 0u )
					{
						memcpy( outView->lightAreas + writeIdx * ( int )lightAreaWords, lightAreaPool.Ptr() + cands[i].areaBitsOffset, ( size_t )lightAreaWords * sizeof( uint32 ) );
					}
				}
				return;
			}
			lightOrder.SetNum( cands.Num() );
			for( int i = 0; i < cands.Num(); i++ )
			{
				lightOrder[i].distSq = cands[i].distSq;
				lightOrder[i].idx = i;
			}
			std::partial_sort( lightOrder.Ptr(), lightOrder.Ptr() + keepCount, lightOrder.Ptr() + cands.Num(),
				[]( const ssrRtLightOrder_t& a, const ssrRtLightOrder_t& b )
				{
					return ( a.distSq < b.distSq ) || ( a.distSq == b.distSq && a.idx < b.idx );
				} );
			for( int i = 0; i < keepCount; i++, writeIdx++ )
			{
				const ssrRtLightCand_t& src = cands[ lightOrder[i].idx ];
				outView->lights[writeIdx] = src.snap;
				if( lightAreaWords > 0u )
				{
					memcpy( outView->lightAreas + writeIdx * ( int )lightAreaWords, lightAreaPool.Ptr() + src.areaBitsOffset, ( size_t )lightAreaWords * sizeof( uint32 ) );
				}
			}
		};
		emitSelectedLights( regLightCands, keepRegLights );
		emitSelectedLights( blendLightCands, keepBlendLights );
	}

	viewDef->ssrRtView = outView;
}

