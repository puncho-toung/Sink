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

===========================================================================
*/

/*
TRACK J ( WP-J33 ): the ray bake's scene gathering, acceleration structure build, and fast light-filter update.
Split from RenderWorld_lightgrid_rays.cpp; shares state via RenderWorld_lightgrid_rays_local.h ( idRayBake::rb ).
*/

#include "precompiled.h"
#pragma hdrstop

#include "RenderWorld_lightgrid_rays_local.h"

using idRayBake::rb;

// the CPU side's output besides the categories
struct rbGather_t
{
	idList<rbSurface_t, TAG_RENDER>		surfaces;
	idList<uint32, TAG_RENDER>			lightList;
	idList<rbLight_t, TAG_RENDER>		lights;
	idList<recordLight_t, TAG_RENDER>	records;
	idList<rbInter_t, TAG_RENDER>		inters;
	idList<rbAlpha_t, TAG_RENDER>		alphas;
	idList<rbStage_t, TAG_RENDER>		stages;		// bite 8
	idList<rbFog_t, TAG_RENDER>			fogs;		// part D
};

static uint32 R_RayBakeImage( idImage* image, idImage* fallback );

// review stage 2 ( half A, finding 3 ): room for at least need elements, the allocation at least doubled when it grows
template< class T >
static void R_RayBakeReserve( idList<T, TAG_RENDER>& list, int need )
{
	if( need > list.NumAllocated() )
	{
		list.Resize( Max( need, list.NumAllocated() * 2 ) );
	}
}

static void R_RayBakeStageMatrix( const shaderStage_t* stage, const float* regs, idVec4& S, idVec4& T );
static uint32 R_RayBakeSamplerCode( idImage* image );
static float R_RayBakeImageSize( uint32 index );

// bite 8: a GL blend factor as the bake's code, -1 where the bake does not take it ( destination alpha, constant colours )
static int R_RayBakeBlendCode( uint64 factor, bool source )
{
	if( source )
	{
		switch( factor )
		{
			case GLS_SRCBLEND_ZERO:
				return RB_BLEND_ZERO;
			case GLS_SRCBLEND_ONE:
				return RB_BLEND_ONE;
			case GLS_SRCBLEND_DST_COLOR:
				return RB_BLEND_OTHER_COLOR;
			case GLS_SRCBLEND_ONE_MINUS_DST_COLOR:
				return RB_BLEND_ONE_MINUS_OTHER_COLOR;
			case GLS_SRCBLEND_SRC_ALPHA:
				return RB_BLEND_SRC_ALPHA;
			case GLS_SRCBLEND_ONE_MINUS_SRC_ALPHA:
				return RB_BLEND_ONE_MINUS_SRC_ALPHA;
			default:
				return -1;
		}
	}
	switch( factor )
	{
		case GLS_DSTBLEND_ZERO:
			return RB_BLEND_ZERO;
		case GLS_DSTBLEND_ONE:
			return RB_BLEND_ONE;
		case GLS_DSTBLEND_SRC_COLOR:
			return RB_BLEND_OTHER_COLOR;
		case GLS_DSTBLEND_ONE_MINUS_SRC_COLOR:
			return RB_BLEND_ONE_MINUS_OTHER_COLOR;
		case GLS_DSTBLEND_SRC_ALPHA:
			return RB_BLEND_SRC_ALPHA;
		case GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA:
			return RB_BLEND_ONE_MINUS_SRC_ALPHA;
		default:
			return -1;
	}
}

// the blend word of a draw state ( -1: not taken )
static int R_RayBakeBlendWord( uint64 bits )
{
	if( ( bits & GLS_BLENDOP_BITS ) != GLS_BLENDOP_ADD )
	{
		return -1;		// subtract, min, max ( Neon, part C review 6 )
	}
	const int src = R_RayBakeBlendCode( bits & GLS_SRCBLEND_BITS, true );
	const int dst = R_RayBakeBlendCode( bits & GLS_DSTBLEND_BITS, false );
	if( src < 0 || dst < 0 )
	{
		return -1;
	}
	const int mask = ( ( bits & GLS_REDMASK ) ? 1 : 0 ) | ( ( bits & GLS_GREENMASK ) ? 2 : 0 ) | ( ( bits & GLS_BLUEMASK ) ? 4 : 0 );
	return src | ( dst << 4 ) | ( mask << 8 );
}

/*
==================
R_RayBakeUnlitStages

Bite 8: a surface's unlit stages as DrawShaderPasses draws them in a capture view: every stage lit by no light
( SL_AMBIENT ) that passes its condition, through the texture_color program ( its texture by the stage's matrix, times the
stage's colour registers and the vertex colour, to linear ), blended by the stage's draw state; the skips of that loop
( ZERO, ONE; an additive stage of no colour; an alpha blend of no alpha ). Only explicit texture coordinates: the sky
box, the wobble sky, the reflection cubes and the screen's texgens, a stage with a program of its own and a blend with
the destination's alpha are counted and left out.

Part F: the stage's colour goes in clamped to 0..1, as GL_Color hands it to the program ( the skips above read it
unclamped, as DrawShaderPasses does ). The sky box and wobble sky stages of a surface drawn opaque or perforated
( allowSky ) are drawn as PrepareStageTexturing binds them: the cube along ( P - the view origin ) in the model's frame,
the view origin of a probe's capture being the probe, turned by the wobble sky's matrix at the view's time
( renderView.time[0], as there ); see sky stages in NOTES.md section O.
==================
*/
static int R_RayBakeCube( idImage* image );
static constexpr uint32 RB_STAGE_LINEAR_COLOR = ( 1u << 14 );	// WP-EMISSIVE (SFX-D2): matches raybake.inc.hlsl

static void R_RayBakeUnlitStages( const idMaterial* shader, const float* regs, const renderEntity_t& parms, const renderView_t& view, bool allowSky,
								  bool skipEmissiveForProxy, idList<rbStage_t, TAG_RENDER>& stages, rbStats_t& stats )
{
	for( int st = 0; st < shader->GetNumStages(); st++ )
	{
		const shaderStage_t* stage = shader->GetStage( st );
		if( stage->lighting != SL_AMBIENT || regs[stage->conditionRegister] == 0.0f )
		{
			continue;
		}
		const uint64 bits = stage->drawStateBits;
		if( ( bits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ZERO | GLS_DSTBLEND_ONE ) )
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
		if( stage->newStage != NULL )
		{
			stats.stagesProgram++;
			continue;
		}
		const bool sky = ( stage->texture.texgen == TG_SKYBOX_CUBE || stage->texture.texgen == TG_WOBBLESKY_CUBE ) && stage->texture.cinematic == NULL;
		if( ( stage->texture.texgen != TG_EXPLICIT && !sky ) || stage->texture.cinematic != NULL )
		{
			stats.stagesOtherTexgen++;		// a cinematic too ( BindVariableStageImage's frame )
			continue;
		}
		const int blend = R_RayBakeBlendWord( bits );
		if( blend < 0 )
		{
			stats.stagesBlendUnknown++;
			continue;
		}
		rbStage_t rs;
		memset( &rs, 0, sizeof( rs ) );
		if( sky )
		{
			// GL_Color's clamp ( part F: part C took the registers unclamped ); cubes/skies stay on the legacy sRGB path
			for( int i = 0; i < 4; i++ )
			{
				color[i] = idMath::ClampFloat( 0.0f, 1.0f, color[i] );
			}
			const int slot = ( allowSky && rb.drawSky ) ? R_RayBakeCube( stage->texture.image ) : -1;
			if( slot < 0 )
			{
				stats.stagesOtherTexgen++;
				stats.stagesSkyLeftOut++;
				continue;
			}
			// the cube's own sampler ( idImage::CreateSampler: TF_DEFAULT anisotropic, else linear; a cube ignores the address mode )
			const nvrhi::SamplerDesc* desc = stage->texture.image->GetSamplerDesc();
			rs.image[0] = ( uint32 )slot;
			rs.image[1] = ( uint32 )blend | RB_STAGE_CUBE;
			rs.image[2] = ( desc != NULL && desc->maxAnisotropy > 1.0f ) ? RB_CUBE_SAMPLER_ANISO : RB_CUBE_SAMPLER_LINEAR;
			rs.image[3] = ( uint32 )Max( 1, stage->texture.image->GetUploadResolution().x );

			// the rows of axis: skybox.vs's texcoord is ( vertex - rpLocalViewOrigin ) in the model's frame, so at a point P of
			// the world it is axis . ( P - viewOrigin ) ( R_GlobalPointToLocal )
			idMat3 rows = parms.axis;
			if( stage->texture.texgen == TG_WOBBLESKY_CUBE )
			{
				// PrepareStageTexturing's wobble, line for line, at the view's time; wobblesky.vs turns the texcoord by its rows
				const int* texGen = shader->GetTexGenRegisters();
				const float wobbleDegrees = regs[texGen[0]] * ( idMath::PI / 180.0f );
				const float wobbleSpeed = regs[texGen[1]] * ( 2.0f * idMath::PI / 60.0f );
				const float rotateSpeed = regs[texGen[2]] * ( 2.0f * idMath::PI / 60.0f );
				idVec3 axis[3];
				float s, c;
				idMath::SinCos( wobbleSpeed * view.time[0] * 0.001f, s, c );
				float ws, wc;
				idMath::SinCos( wobbleDegrees, ws, wc );
				axis[2][0] = ws * c;
				axis[2][1] = ws * s;
				axis[2][2] = wc;
				axis[1][0] = -s * s * ws;
				axis[1][2] = -s * ws * ws;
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
				// row r of ( wobble x axis ): sum over k of wobble[r][k] x axis[k]
				idMat3 m;
				for( int r = 0; r < 3; r++ )
				{
					m[r] = parms.axis[0] * wobble[r][0] + parms.axis[1] * wobble[r][1] + parms.axis[2] * wobble[r][2];
				}
				rows = m;
				// wobblesky.vs: the colour is the vertex colour by the stage's modulate / add; rpColor is not read
				color.Set( 1.0f, 1.0f, 1.0f, 1.0f );
			}
			rs.s = idVec4( rows[0].x, rows[0].y, rows[0].z, 0.0f );
			rs.t = idVec4( rows[1].x, rows[1].y, rows[1].z, 0.0f );
			rs.cube = idVec4( rows[2].x, rows[2].y, rows[2].z, 0.0f );
			rs.color = color;
			// skybox.vs: the colour is rpColor alone ( the vertex colour is not read )
			if( stage->texture.texgen == TG_SKYBOX_CUBE )
			{
				rs.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f );
				stages.Append( rs );
				stats.stagesSky++;
				continue;
			}
		}
		else
		{
			const bool isGui = ( shader->HasGui() || parms.gui[0] != NULL || parms.gui[1] != NULL || parms.gui[2] != NULL );
			const bool isEmissiveStage = ( stage->isEmissive != 0 && shader->IsEmissive() && !isGui );
			// WP-EMISSIVE-LIGHTS (SFX-D13, F1 P0-1): inverted bake rule — skip 0th-bounce direct panel emission
			// for surfaces covered by an active Tier-1 proxy light (the proxy light itself provides direct + bounce).
			if( isEmissiveStage && skipEmissiveForProxy )
			{
				continue;
			}
			float totalScale = 1.0f;
			if( isEmissiveStage )
			{
				const bool isBeamOrMd3 = ( parms.hModel != NULL && parms.hModel->UsesLegacyModelParms() );
				const float scaleRegVal = isBeamOrMd3 ? regs[ shader->GetEmissiveBaseReg() ] : regs[ shader->GetEmissiveScaleReg() ];
				const float bakeRegVal = isBeamOrMd3 ? 1.0f : regs[ shader->GetEmissiveBakeReg() ];
				totalScale = Max( 0.0f, scaleRegVal * r_emissiveScale.GetFloat()
											* bakeRegVal * r_bakeEmissiveScale.GetFloat() );
				if( totalScale <= 0.0f )
				{
					continue;
				}
			}
			// WP-EMISSIVE (SFX-D2): flag-gated physical linear stage color (excludes RB_STAGE_CUBE & GUIs)
			const bool useLinearStageColor = !isGui && R_StageEligibleForLinearColor( shader, stage, regs, bits );
			if( useLinearStageColor )
			{
				if( !R_EvalLinearStageColor( shader, stage, regs, NULL, true, color ) )
				{
					continue;
				}
			}
			else
			{
				for( int i = 0; i < 4; i++ )
				{
					color[i] = idMath::ClampFloat( 0.0f, 1.0f, color[i] );
				}
			}
			rs.image[0] = R_RayBakeImage( stage->texture.image, globalImages->whiteImage );
			rs.image[2] = R_RayBakeSamplerCode( stage->texture.image );
			rs.image[3] = ( uint32 )R_RayBakeImageSize( rs.image[0] );
			// WP-E4 ( Wave 2C ): additive emissive scale + specular mask matching texture_color.ps.hlsl
			if( isEmissiveStage )
			{
				idImage* rawSpec = shader->GetEmissiveSpecImage();
				uint32 specIdx = 0;
				uint32 maskMode = EMISSIVE_MASK_NONE;
				float maskStrength = 0.0f;
				if( rawSpec != NULL && shader->GetEmissiveMaskMode() != EMISSIVE_MASK_NONE && shader->GetEmissiveMaskStrength() > 0.0f )
				{
					specIdx = R_RayBakeImage( rawSpec, globalImages->whiteImage );
					if( rb.images[specIdx] == rawSpec && !rawSpec->IsDefaulted() )
					{
						idImage* resolvedSpec = NULL;
						maskMode = ( uint32 )shader->ResolveEmissiveMask( &resolvedSpec, maskStrength );
						if( maskMode == EMISSIVE_MASK_NONE || resolvedSpec == NULL )
						{
							maskMode = EMISSIVE_MASK_NONE;
							maskStrength = 0.0f;
						}
					}
				}
				if( maskMode == EMISSIVE_MASK_NONE )
				{
					specIdx = R_RayBakeImage( globalImages->whiteImage, globalImages->whiteImage );
				}
				// Use the base stage's sampler code (rs.image[2]) to match texture_color.ps.hlsl:116 (s_Sampler)
				const uint32 specMeta = ( maskMode & 0xFu ) | ( rs.image[2] << 4 );
				rs.image[1] = ( uint32 )blend | RB_STAGE_EMISSIVE | ( useLinearStageColor ? RB_STAGE_LINEAR_COLOR : 0u );
				rs.cube.x = totalScale;
				rs.cube.y = maskStrength;
				memcpy( &rs.cube.z, &specIdx, sizeof( specIdx ) );
				memcpy( &rs.cube.w, &specMeta, sizeof( specMeta ) );
			}
			else
			{
				rs.image[1] = ( uint32 )blend | ( useLinearStageColor ? RB_STAGE_LINEAR_COLOR : 0u );
			}
			R_RayBakeStageMatrix( stage, regs, rs.s, rs.t );
			rs.color = color;
		}
		switch( stage->vertexColor )
		{
			case SVC_MODULATE:
				rs.vertexColor.Set( 1.0f, 0.0f, 0.0f, 0.0f );
				break;
			case SVC_INVERSE_MODULATE:
				rs.vertexColor.Set( -1.0f, 1.0f, 0.0f, 0.0f );
				break;
			default:
				rs.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f );
				break;
		}
		stages.Append( rs );
		if( sky )
		{
			stats.stagesSky++;		// a wobble sky
		}
		else
		{
			stats.stagesUnlit++;
		}
	}
}

// part F: a sky stage's cube image in set 0's cube slots ( -1: not a loaded cube, or the slots are full )
static int R_RayBakeCube( idImage* image )
{
	if( image == NULL )
	{
		return -1;
	}
	const int index = rb.cubes.FindIndex( image );
	if( index >= 0 )
	{
		return index;
	}
	if( rb.cubes.Num() >= RB_CUBE_SLOTS )
	{
		return -1;		// Neon F4: before a fifth cube is loaded for nothing
	}
	if( !image->IsLoaded() )
	{
		rb.stats.imagesNotLoaded++;
		image->ActuallyLoadImage( false, rb.cmd );
	}
	const idImageOpts& opts = image->GetOpts();
	if( !image->IsLoaded() || image->GetTextureHandle() == NULL || opts.textureType != DTT_CUBIC || opts.isRenderTarget || image->GetTextureHandle()->getDesc().dimension != nvrhi::TextureDimension::TextureCube )
	{
		return -1;
	}
	return rb.cubes.Append( image );
}

// the texture table's index of an image; an image the map's load did not load is loaded here, on the bake's list
static uint32 R_RayBakeImage( idImage* image, idImage* fallback )
{
	if( image == NULL )
	{
		image = fallback;
	}
	int index = rb.images.FindIndex( image );
	if( index >= 0 )
	{
		return ( uint32 )index;
	}
	if( !image->IsLoaded() )
	{
		rb.stats.imagesNotLoaded++;
		image->ActuallyLoadImage( false, rb.cmd );
	}
	// the table is untracked ( Neon, part C review 2 ): only a loaded plain 2D texture in the shader-resource state for good
	// may go in; a render target, a cube, an array, a multisampled image or one with no texture takes the fallback
	const idImageOpts& opts = image->GetOpts();
	if( !image->IsLoaded() || image->GetTextureHandle() == NULL || opts.textureType != DTT_2D || opts.isRenderTarget || opts.samples > 1 )
	{
		rb.stats.imagesRefused++;
		if( image == fallback )
		{
			fallback = globalImages->whiteImage;
		}
		image = fallback;
		if( image != NULL && !image->IsLoaded() )
		{
			image->ActuallyLoadImage( false, rb.cmd );
		}
		if( image == NULL || !image->IsLoaded() || image->GetTextureHandle() == NULL )
		{
			image = globalImages->whiteImage;
			if( !image->IsLoaded() )
			{
				image->ActuallyLoadImage( false, rb.cmd );
			}
		}
		index = rb.images.FindIndex( image );
		if( index >= 0 )
		{
			return ( uint32 )index;
		}
	}
	return ( uint32 )rb.images.Append( image );
}

// Read-only table lookup matching R_RayBakeImage's NULL/refused-image fallback rules (for R_RayBakeSetLightFilter).
// Returns false only if a valid 2D loaded image was not preloaded into rb.images.
static bool R_RayBakeLookupImage( idImage* image, idImage* fallback, uint32& outIndex )
{
	if( image == NULL )
	{
		image = fallback;
	}
	int index = rb.images.FindIndex( image );
	if( index >= 0 )
	{
		outIndex = ( uint32 )index;
		return true;
	}
	// If the image is not yet loaded, return false so R_RayBakeSetLightFilter falls back to a full build (which loads it)
	if( !image->IsLoaded() )
	{
		return false;
	}
	const idImageOpts& opts = image->GetOpts();
	if( image->GetTextureHandle() == NULL || opts.textureType != DTT_2D || opts.isRenderTarget || opts.samples > 1 )
	{
		if( image == fallback )
		{
			fallback = globalImages->whiteImage;
		}
		index = rb.images.FindIndex( fallback );
		if( index >= 0 )
		{
			outIndex = ( uint32 )index;
			return true;
		}
		return false;
	}
	return false;
}

// the sampler a stage's image is drawn with in the capture ( its own sampler's address mode, idImage::CreateSampler ): 0 the
// materials' wrap, 1 black beyond the edge ( clamp to zero ), 2 clamped to the edge ( raybake.inc.hlsl RB_StageSample )
static uint32 R_RayBakeSamplerCode( idImage* image )
{
	if( image == NULL )
	{
		return 0;
	}
	const nvrhi::SamplerDesc* desc = image->GetSamplerDesc();
	if( desc == NULL || desc->addressU == nvrhi::SamplerAddressMode::Repeat || desc->addressU == nvrhi::SamplerAddressMode::Wrap )
	{
		return 0;
	}
	if( desc->addressU == nvrhi::SamplerAddressMode::ClampToBorder || desc->addressU == nvrhi::SamplerAddressMode::Border )
	{
		// review stage 1 ( Neon N3 ): TR_CLAMP_TO_ZERO_ALPHA's border is ( 0, 0, 0, 0 ), TR_CLAMP_TO_ZERO's ( 0, 0, 0, 1 )
		return ( desc->borderColor.a < 0.5f ) ? 3 : 1;
	}
	return 2;
}

static float R_RayBakeImageSize( uint32 index )
{
	const idVec2i r = rb.images[index]->GetUploadResolution();
	return ( float )Max( 1, Max( r.x, r.y ) );
}

// RenderInteractions' and SetupInteractionStage's texture matrix of a stage, as the two rows the vertex stage takes
static void R_RayBakeStageMatrix( const shaderStage_t* stage, const float* regs, idVec4& S, idVec4& T )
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

static void R_RayBakeStageColor( const shaderStage_t* stage, const float* regs, idVec4& color )
{
	for( int i = 0; i < 4; i++ )
	{
		color[i] = idMath::ClampFloat( 0.0f, 1.0f, regs[stage->color.registers[i]] );
	}
}

/*
==================
R_RayBakeInteractions

A surface's interactions as RenderInteractions' slow path draws them for a light ( r_skipInteractionFastPath 1, the
default ): its bump, diffuse and specular stages in order, a new interaction where a stage of a kind already set comes,
each drawn with DrawSingleInteraction's defaults ( no diffuse: the black diffuse image; no specular: the black image )
and skipped where that function skips it ( no bump, or diffuse and specular both black ). A nospecular light skips the
specular stages there, which can split the groups otherwise: not followed ( LL_EvaluateRecord takes the light's
nospecular per record ).
==================
*/
static void R_RayBakeInteractions( const idMaterial* shader, const float* regs, idList<rbInter_t, TAG_RENDER>& inters, rbStats_t& stats )
{
	rbInter_t cur;
	memset( &cur, 0, sizeof( cur ) );
	idImage* bump = NULL;
	idImage* diffuse = NULL;
	idImage* specular = NULL;
	stageVertexColor_t vertexColor = SVC_IGNORE;

	auto emit = [&]()
	{
		if( bump == NULL )
		{
			return;
		}
		idImage* d = ( diffuse != NULL ) ? diffuse : globalImages->blackDiffuseImage;
		idImage* sp = ( specular != NULL ) ? specular : globalImages->defaultRmaoImage;
		const bool diffuseBlack = d == globalImages->blackImage || ( cur.diffuseColor.x <= 0.0f && cur.diffuseColor.y <= 0.0f && cur.diffuseColor.z <= 0.0f );
		const bool spFallback = ( sp == globalImages->blackImage || sp == globalImages->defaultRmaoImage || sp->IsDefaulted() );
		const bool specularBlack = spFallback || ( cur.specularColor.x <= 0.0f && cur.specularColor.y <= 0.0f && cur.specularColor.z <= 0.0f );
		if( diffuseBlack && specularBlack )
		{
			return;
		}
		rbInter_t out = cur;
		if( spFallback )
		{
			sp = globalImages->defaultRmaoImage;
		}
		if( specularBlack )
		{
			out.specularColor.Zero();
		}
		out.images[0] = R_RayBakeImage( bump, globalImages->flatNormalMap );
		out.images[1] = R_RayBakeImage( d, globalImages->blackDiffuseImage );
		out.images[2] = R_RayBakeImage( sp, globalImages->defaultRmaoImage );
		out.images[3] = 0;
		if( diffuseBlack )
		{
			out.images[3] |= RB_INTER_DIFFUSE_BLACK;		// part D: the ambient pass skips it ( its specular is 0 in a grid capture )
		}
		const idImageOpts& diffOpts = rb.images[out.images[1]]->GetOpts();
		if( R_IsHardwareSrgbFormat( diffOpts.format ) || diffOpts.colorFormat != CFM_YCOCG_DXT5 )
		{
			out.images[3] |= RB_INTER_DIFFUSE_BC7;		// linear / non-YCoCg diffuse: skip YCoCg decode
		}
		// WP-BC7-SLOTS ( Stage 2 ): the raster's metallic precedence ( rpShading.z bit 14 ): a repurposed RMAO.g takes the
		// blanket scalar, on the material's own specular map only ( the fallback RMAO keeps its .g, 0 )
		if( !spFallback && shader != NULL && shader->HasRepurposedSpecG() )
		{
			const uint32 metal8 = ( uint32 )idMath::Ftoi( idMath::ClampFloat( 0.0f, 1.0f, shader->GetResolvedScalarMetallic() ) * 255.0f + 0.5f ) & 255u;
			out.images[3] |= RB_INTER_SCALAR_METALLIC | ( metal8 << 8u );
		}
		switch( vertexColor )
		{
			case SVC_MODULATE:
				out.vertexColor.Set( 1.0f, 0.0f, 0.0f, 0.0f );
				break;
			case SVC_INVERSE_MODULATE:
				out.vertexColor.Set( -1.0f, 1.0f, 0.0f, 0.0f );
				break;
			default:
				out.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f );
				break;
		}
		inters.Append( out );
		stats.interactions++;
	};

	for( int st = 0; st < shader->GetNumStages(); st++ )
	{
		const shaderStage_t* stage = shader->GetStage( st );
		if( stage->lighting != SL_BUMP && stage->lighting != SL_DIFFUSE && stage->lighting != SL_SPECULAR )
		{
			continue;
		}
		if( !regs[stage->conditionRegister] )
		{
			continue;
		}
		if( stage->lighting == SL_BUMP )
		{
			if( bump != NULL )
			{
				emit();
			}
			bump = stage->texture.image;
			diffuse = NULL;
			specular = NULL;
			cur.specularColor.Zero();
			R_RayBakeStageMatrix( stage, regs, cur.bumpS, cur.bumpT );
		}
		else if( stage->lighting == SL_DIFFUSE )
		{
			if( diffuse != NULL )
			{
				emit();
			}
			diffuse = stage->texture.image;
			vertexColor = stage->vertexColor;
			R_RayBakeStageMatrix( stage, regs, cur.diffuseS, cur.diffuseT );
			R_RayBakeStageColor( stage, regs, cur.diffuseColor );
		}
		else
		{
			if( specular != NULL )
			{
				emit();
			}
			specular = stage->texture.image;
			vertexColor = stage->vertexColor;
			R_RayBakeStageMatrix( stage, regs, cur.specularS, cur.specularT );
			R_RayBakeStageColor( stage, regs, cur.specularColor );
		}
	}
	emit();
}

// the alpha test the depth fill draws a perforated surface with: its first alpha-tested stage that passes its condition
// and has a stage alpha above 0 ( FillDepthBufferGeneric ); RB_NO_INDEX when none does ( the surface is then drawn solid )
static uint32 R_RayBakeAlpha( const idMaterial* shader, const float* regs, idList<rbAlpha_t, TAG_RENDER>& alphas, rbStats_t& stats )
{
	if( shader->Coverage() != MC_PERFORATED )
	{
		return RB_NO_INDEX;
	}
	uint32 index = RB_NO_INDEX;
	int found = 0;
	bool tested = false;		// an alpha-tested stage passed its condition: the surface is no longer drawn solid ( didDraw )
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
		found++;
		if( index != RB_NO_INDEX )
		{
			continue;
		}
		rbAlpha_t a;
		memset( &a, 0, sizeof( a ) );
		a.image[0] = R_RayBakeImage( stage->texture.image, globalImages->whiteImage );
		a.image[1] = R_RayBakeSamplerCode( stage->texture.image );
		float matrix[16];
		RB_GetShaderTextureMatrix( regs, &stage->texture, matrix );
		if( stage->texture.hasMatrix )
		{
			a.s.Set( matrix[0], matrix[4], 0.0f, matrix[12] );
			a.t.Set( matrix[1], matrix[5], 0.0f, matrix[13] );
		}
		else
		{
			a.s.Set( 1.0f, 0.0f, 0.0f, 0.0f );
			a.t.Set( 0.0f, 1.0f, 0.0f, 0.0f );
		}
		a.parms.Set( regs[stage->alphaTestRegister], regs[stage->color.registers[3]], R_RayBakeImageSize( a.image[0] ), 0.0f );
		index = alphas.Append( a );
	}
	if( index == RB_NO_INDEX && tested )
	{
		// FillDepthBufferGeneric and ShadowMapPassPerforated: a passing alpha-tested stage of alpha 0 draws nothing and the
		// surface is not drawn solid either: a test no texel passes
		rbAlpha_t a;
		memset( &a, 0, sizeof( a ) );
		a.image[0] = R_RayBakeImage( globalImages->whiteImage, globalImages->whiteImage );
		a.s.Set( 1.0f, 0.0f, 0.0f, 0.0f );
		a.t.Set( 0.0f, 1.0f, 0.0f, 0.0f );
		a.parms.Set( 2.0f, 1.0f, 1.0f, 0.0f );
		index = alphas.Append( a );
	}
	if( index != RB_NO_INDEX )
	{
		stats.surfacesAlpha++;
		if( found > 1 )
		{
			stats.surfacesAlphaMulti++;
		}
	}
	return index;
}

/*
==================
R_RayBakeLightAreaCutOff

Review stage 2 ( half B, 1 ): R_AddSingleLight's test ( tr_frontend_addlights.cpp ), the same cvar and connection: true when a
closed portal ( a shut door ) cuts the area off from the light's centre, so a capture never lights a surface there
==================
*/
static bool R_RayBakeLightAreaCutOff( const idRenderWorldLocal* world, const idRenderLightLocal* light, int areaNum )
{
	if( light->areaNum == -1 || r_useAreasConnectedForShadowCulling.GetInteger() != 2 )
	{
		return false;
	}
	return !world->AreasAreConnected( light->areaNum, areaNum, PS_BLOCK_VIEW );
}

/*
==================
R_RayBakeGather

The CPU side of the scene: the categories' triangles in world space, the surfaces with their light lists, the lights.
In the order of the render world's lists, so a bake does not depend on anything but the world.
==================
*/
static void R_RayBakeGather( idRenderWorldLocal* world, const renderView_t& view, rbCategory_t* cats, rbGather_t& g, rbStats_t& stats, const rayBakeLightFilter_t* filter, bool preloadAllLightImages )
{
	// WP-EMISSIVE-LIGHTS (SFX-D13, F1 P0-1): sync Tier-1 proxy lights before gathering so console toggles
	// (e.g. "r_emissiveLights 2; bakeLightGrids") take effect immediately without waiting for a render view.
	world->UpdateEmissiveProxyLights( NULL, &view );
	const bool proxiesActive = world->AreEmissiveProxiesActive();
	const int numAreas = world->NumAreas();

	// the lights: everything a light-grid capture lights with ( fog and blend lights are drawn after, bite 8 ). Each
	// light that a forward record can express ( one stage, no texture matrix, not "ambient" ) gets a view light of the
	// bake ( R_BakeViewLight ) and its record ( R_LightListBakeRecord ), its own images for the projection and the falloff
	idList<int, TAG_RENDER> lightOfRecord;		// the light def's index in world->lightDefs
	idList<idBounds, TAG_RENDER> lightBounds;
	idList<byte, TAG_RENDER> lightAreas;		// records x areas
	idList<float, TAG_RENDER> regs;
	for( int l = 0; l < world->lightDefs.Num(); l++ )
	{
		const idRenderLightLocal* light = world->lightDefs[l];
		if( light == NULL || light->lightShader == NULL )
		{
			continue;
		}
		if( light->parms.allowLightInViewID != 0 )
		{
			continue;		// a light of one view only ( tr_frontend_addlights.cpp ), as the player's flashlight
		}
		const idMaterial* lightShader = light->lightShader;
		// part D: the light filter takes the lights that add light; blend and fog lights only modify what lies below
		if( filter != NULL && filter->lightDefs != NULL && !lightShader->IsFogLight() && !lightShader->IsBlendLight() && filter->lightDefs->FindIndex( l ) < 0 )
		{
			stats.lightsFiltered++;
			// Pillar 1 (Carbon Flaw 5): unconditionally preload all projection/falloff textures of light-set lights into rb.images
			// without gating on R_BakeViewLight(..., false) or conditionRegister (lights off at reference=false turn on at reference=true).
			if( preloadAllLightImages )
			{
				if( R_LightUsesEmitterPath( light->parms.emitter ) )
				{
					R_RayBakeImage( globalImages->whiteImage, globalImages->whiteImage );
				}
				else
				{
					R_RayBakeImage( light->falloffImage, globalImages->whiteImage );
					for( int st = 0; st < lightShader->GetNumStages(); st++ )
					{
						R_RayBakeImage( lightShader->GetStage( st )->texture.image, globalImages->whiteImage );
					}
				}
			}
			continue;
		}
		if( lightShader->IsFogLight() )
		{
			// part D: FogPass's fog ( RenderBackend.cpp ): its first stage's colour clamped ( GL_Color ), its alpha the fog's
			// distance ( DEFAULT_FOG_DISTANCE at 1 or less ), the volume and the far plane of the light's projection
			stats.lightsFogBlend++;
			stats.lightsFog++;
			regs.SetNum( Max( 1, lightShader->GetNumRegisters() ) );
			viewLight_t fogLight;
			viewEmitter_t fogEmitter;
			if( lightShader->GetNumStages() < 1 || !R_BakeViewLight( light, view, regs.Ptr(), &fogEmitter, &fogLight ) )
			{
				stats.lightsDropped++;
				continue;
			}
			const shaderStage_t* stage = lightShader->GetStage( 0 );
			idVec4 color;
			for( int c = 0; c < 4; c++ )
			{
				color[c] = regs[stage->color.registers[c]];
			}
			rbFog_t fog;
			memset( &fog, 0, sizeof( fog ) );
			fog.parms.x = -0.5f / ( ( color[3] <= 1.0f ) ? DEFAULT_FOG_DISTANCE : color[3] );
			for( int c = 0; c < 4; c++ )
			{
				fog.color[c] = idMath::ClampFloat( 0.0f, 1.0f, color[c] );
			}
			fog.fogPlane = fogLight.fogPlane.ToVec4();
			// 0 <= s, t, r <= q: rows 0, 1, 2 and q minus each
			const idRenderMatrix& p = fogLight.baseLightProject;
			for( int r = 0; r < 3; r++ )
			{
				fog.planes[r * 2 + 0].Set( p[r][0], p[r][1], p[r][2], p[r][3] );
				fog.planes[r * 2 + 1].Set( p[3][0] - p[r][0], p[3][1] - p[r][1], p[3][2] - p[r][2], p[3][3] - p[r][3] );
			}
			fog.images[0] = R_RayBakeImage( globalImages->fogImage, globalImages->whiteImage );
			fog.images[1] = R_RayBakeSamplerCode( globalImages->fogImage );
			fog.images[2] = R_RayBakeImage( globalImages->fogEnterImage, globalImages->whiteImage );
			fog.images[3] = R_RayBakeSamplerCode( globalImages->fogEnterImage );

			rbLight_t gl;
			memset( &gl, 0, sizeof( gl ) );
			const int fogFlags = RB_LIGHT_FOG;
			const idBounds& fb = light->globalLightBounds;
			gl.originFlags = idVec4( light->globalLightOrigin.x, light->globalLightOrigin.y, light->globalLightOrigin.z, 0.0f );
			memcpy( &gl.originFlags.w, &fogFlags, sizeof( fogFlags ) );
			gl.boundsMin = idVec4( fb[0].x, fb[0].y, fb[0].z, 0.0f );
			gl.boundsMax = idVec4( fb[1].x, fb[1].y, fb[1].z, 0.0f );
			gl.ext[0] = ( uint32 )g.fogs.Num();
			gl.ext[2] = ( uint32 )light->parms.lightId;
			g.fogs.Append( fog );
			recordLight_t none;
			memset( &none, 0, sizeof( none ) );
			none.shadowRow = -1;
			g.lights.Append( gl );
			g.records.Append( none );
			lightOfRecord.Append( l );
			lightBounds.Append( fb );
			const int areaBase = lightAreas.Num();
			lightAreas.SetNum( areaBase + numAreas );
			memset( lightAreas.Ptr() + areaBase, 0, numAreas );
			const int cachedAreaStart = rb.cachedModLightAreas.Num();
			for( const areaReference_t* ref = light->references; ref != NULL; ref = ref->ownerNext )
			{
				if( ref->area != NULL && ref->area->areaNum >= 0 && ref->area->areaNum < numAreas )
				{
					// review stage 2 ( half B, 1 ): R_AddSingleLight's cull ( tr_frontend_addlights.cpp ), for every kind of light: an
					// area a closed portal cuts off from the light's centre is never lit by it in a capture, whatever its shadows
					if( R_RayBakeLightAreaCutOff( world, light, ref->area->areaNum ) )
					{
						stats.lightAreasCutOff++;
						continue;
					}
					if( lightAreas[areaBase + ref->area->areaNum] == 0 )
					{
						lightAreas[areaBase + ref->area->areaNum] = 1;
						rb.cachedModLightAreas.Append( ref->area->areaNum );
					}
				}
			}
			rbCachedModLight_t cml;
			cml.lightDefIndex = l;
			cml.light = gl;
			cml.record = none;
			cml.bounds = fb;
			cml.spectrum = lightShader->Spectrum();
			cml.isFogOrBlend = true;
			cml.isAmbient = false;
			cml.areaOffset = cachedAreaStart;
			cml.areaCount = rb.cachedModLightAreas.Num() - cachedAreaStart;
			rb.cachedModLights.Append( cml );
			continue;
		}
		const bool blendLight = lightShader->IsBlendLight();
		if( blendLight )
		{
			stats.lightsFogBlend++;
			stats.lightsBlend++;
		}

		regs.SetNum( Max( 1, lightShader->GetNumRegisters() ) );
		viewLight_t vLight;
		viewEmitter_t vEmitter;
		// TRACK J ( WP-J29 ): a light set's pass lights the set's lights at their reference strength; blend lights as they are
		const bool reference = filter != NULL && filter->reference && filter->lightDefs != NULL && !blendLight && filter->lightDefs->FindIndex( l ) >= 0;
		if( !R_BakeViewLight( light, view, regs.Ptr(), &vEmitter, &vLight, reference ) )
		{
			stats.lightsDropped++;
			continue;
		}
		recordLight_t base;
		R_LightListBakeRecord( &vLight, LIGHTGRID_BAKE_LIGHT_SCALE, base );
		const bool shadows = !blendLight && light->LightCastsShadows();
		base.shadowRow = shadows ? 0 : -1;		// the bake's body test ( lightgrid_shade.cs LL_BakeShadowBody )

		int flags = 0;
		if( shadows )
		{
			flags |= RB_LIGHT_SHADOWS;
			stats.lightsShadowing++;
		}
		if( light->parms.parallel )
		{
			flags |= RB_LIGHT_PARALLEL;
			stats.lightsParallel++;
		}
		if( lightShader->IsAmbientLight() )
		{
			flags |= RB_LIGHT_AMBIENT;
			stats.lightsAmbient++;
		}

		const idBounds& b = light->globalLightBounds;
		float radius = ( b[1] - b[0] ).Length() * 0.5f;
		if( light->parms.parallel )
		{
			radius = 1e30f;		// no falloff with distance
		}
		else if( light->parms.pointLight )
		{
			radius = Max( light->parms.lightRadius.x, Max( light->parms.lightRadius.y, light->parms.lightRadius.z ) );
		}

		if( blendLight )
		{
			flags |= RB_LIGHT_BLEND;
		}

		// one record a stage that passes its condition, as RenderInteractions ( and BlendLight ) loop the light's stages:
		// the stage's colour at the bake's scale ( a blend light's raw, its alpha in w ), its image, its texture matrix in the
		// planes S and T ( RB_BakeTextureMatrixIntoTexgen; a blend light's program takes no matrix, an emitter's planes are
		// its box )
		const bool emitter = R_LightUsesEmitterPath( &vLight );
		int stagesTaken = 0;
		for( int st = 0; st < lightShader->GetNumStages(); st++ )
		{
			const shaderStage_t* stage = lightShader->GetStage( st );
			if( !regs[stage->conditionRegister] )
			{
				continue;
			}
			const int* reg = stage->color.registers;
			// TRACK J ( WP-J26, Carbon's review 1 ): a stage of an emitter at emit_texture 1 that lights nothing after R_BakeViewLight's
			// snap is skipped, as the interaction pass skips it; the light's other stages are summed by their records
			if( emitter && light->parms.emitter.textureMode == EMT_COLOR && regs[reg[0]] <= 0.0f && regs[reg[1]] <= 0.0f && regs[reg[2]] <= 0.0f )
			{
				continue;
			}
			recordLight_t rec = base;
			int stageFlags = flags;
			if( blendLight )
			{
				// GL_Color clamps a blend light's colour to 0..1 ( BlendLight; part D, Neon D10 )
				rec.color.Set( idMath::ClampFloat( 0.0f, 1.0f, regs[reg[0]] ), idMath::ClampFloat( 0.0f, 1.0f, regs[reg[1]] ), idMath::ClampFloat( 0.0f, 1.0f, regs[reg[2]] ), idMath::ClampFloat( 0.0f, 1.0f, regs[reg[3]] ) );
			}
			else if( R_IsEmissiveProxyLight( light ) )
			{
				// WP-EMISSIVE-LIGHTS (SFX-D13, F1 P0-1): evaluate exact baked proxy radiance including
				// panelBake * regs[GetEmissiveBakeReg()] * r_bakeEmissiveScale (immune to r_lightScale drift).
				const emissiveProxyLight_t* proxy = world->FindEmissiveProxyByLightHandle( l );
				if( proxy == NULL || !proxiesActive )
				{
					continue;
				}
				const idVec3 bakeL = world->EvaluateEmissiveProxyRadiance( *proxy, &view, true, reference );
				if( bakeL.x <= 0.0f && bakeL.y <= 0.0f && bakeL.z <= 0.0f )
				{
					continue;
				}
				rec.color.Set( bakeL.x, bakeL.y, bakeL.z, base.color.w );
			}
			else
			{
				rec.color.Set( LIGHTGRID_BAKE_LIGHT_SCALE * regs[reg[0]], LIGHTGRID_BAKE_LIGHT_SCALE * regs[reg[1]], LIGHTGRID_BAKE_LIGHT_SCALE * regs[reg[2]], base.color.w );
			}
			if( stage->texture.hasMatrix && !emitter && !blendLight )
			{
				float matrix[16];
				RB_GetShaderTextureMatrix( regs.Ptr(), &stage->texture, matrix );
				idPlane planes[3];
				for( int p = 0; p < 3; p++ )
				{
					planes[p] = idPlane( rec.lightProject[p].x, rec.lightProject[p].y, rec.lightProject[p].z, rec.lightProject[p].w );
				}
				RB_BakeTextureMatrixIntoTexgen( planes, matrix );
				for( int p = 0; p < 2; p++ )
				{
					rec.lightProject[p] = planes[p].ToVec4();
				}
				// the matrix moves the image, not the light: the legacy pass draws only inside the light's volume
				// ( its scissor, depth bounds and interaction culling ), so the shade tests the planes without it
				stageFlags |= RB_LIGHT_MATRIX;
				stats.lightMatrixRecords++;
			}
			if( stagesTaken > 0 )
			{
				stats.lightStageRecords++;
			}
			stagesTaken++;

			rbLight_t gl;
			memset( &gl, 0, sizeof( gl ) );
			gl.originFlags = idVec4( light->globalLightOrigin.x, light->globalLightOrigin.y, light->globalLightOrigin.z, 0.0f );
			memcpy( &gl.originFlags.w, &stageFlags, sizeof( stageFlags ) );
			gl.volumeS = base.lightProject[0];
			gl.volumeT = base.lightProject[1];
			gl.boundsMin = idVec4( b[0].x, b[0].y, b[0].z, radius );
			gl.boundsMax = idVec4( b[1].x, b[1].y, b[1].z, 0.0f );
			gl.color = idVec4( rec.color.x, rec.color.y, rec.color.z, 0.0f );
			// an emitter's light is its curve: the interaction pass binds white images, the record's EMEvaluate reads none
			gl.ext[0] = R_RayBakeImage( emitter ? globalImages->whiteImage : stage->texture.image, globalImages->whiteImage );
			gl.ext[1] = R_RayBakeImage( emitter ? globalImages->whiteImage : vLight.falloffImage, globalImages->whiteImage );
			gl.ext[2] = ( uint32 )light->parms.lightId;
			if( blendLight && R_RayBakeBlendWord( stage->drawStateBits ) < 0 )
			{
				stats.stagesBlendUnknown++;		// a blend the bake does not take: the stage is left out ( not a black )
				continue;
			}
			gl.ext[3] = blendLight ? ( uint32 )R_RayBakeBlendWord( stage->drawStateBits ) : 0;
			g.lights.Append( gl );
			g.records.Append( rec );
			lightOfRecord.Append( l );
			lightBounds.Append( b );
			stats.lightsRecorded++;

			const int areaBase = lightAreas.Num();
			lightAreas.SetNum( areaBase + numAreas );
			memset( lightAreas.Ptr() + areaBase, 0, numAreas );
			const int cachedAreaStart = rb.cachedModLightAreas.Num();
			for( const areaReference_t* ref = light->references; ref != NULL; ref = ref->ownerNext )
			{
				if( ref->area != NULL && ref->area->areaNum >= 0 && ref->area->areaNum < numAreas )
				{
					// review stage 2 ( half B, 1 ): R_AddSingleLight's cull ( tr_frontend_addlights.cpp ), for every kind of light: an
					// area a closed portal cuts off from the light's centre is never lit by it in a capture, whatever its shadows
					if( R_RayBakeLightAreaCutOff( world, light, ref->area->areaNum ) )
					{
						stats.lightAreasCutOff++;
						continue;
					}
					if( lightAreas[areaBase + ref->area->areaNum] == 0 )
					{
						lightAreas[areaBase + ref->area->areaNum] = 1;
						if( blendLight )
						{
							rb.cachedModLightAreas.Append( ref->area->areaNum );
						}
					}
				}
			}
			if( blendLight )
			{
				rbCachedModLight_t cml;
				cml.lightDefIndex = l;
				cml.light = gl;
				cml.record = rec;
				cml.bounds = b;
				cml.spectrum = lightShader->Spectrum();
				cml.isFogOrBlend = true;
				cml.isAmbient = false;
				cml.areaOffset = cachedAreaStart;
				cml.areaCount = rb.cachedModLightAreas.Num() - cachedAreaStart;
				rb.cachedModLights.Append( cml );
			}
		}
	}
	stats.lights = g.records.Num();

	idList<int, TAG_RENDER> entityAreas;
	for( int e = 0; e < world->entityDefs.Num(); e++ )
	{
		const idRenderEntityLocal* def = world->entityDefs[e];
		if( def == NULL )
		{
			continue;
		}
		stats.entities++;
		const renderEntity_t& parms = def->parms;
		if( parms.hModel == NULL || parms.callback != NULL || parms.hModel->IsDynamicModel() != DM_STATIC )
		{
			stats.dynamicEntities++;		// md5 models, particles, anything made each frame ( RB-2 )
			continue;
		}
		if( parms.weaponDepthHack || parms.allowSurfaceInViewID != 0 || parms.xrayIndex == 2 )
		{
			stats.viewOnlyEntities++;		// a view's own models ( RB-3 )
			continue;
		}
		// H7 ( WP-E4 ): exclude dynamic destructible / GPU cloth / debris props from static ray-bake scene
		if( ( parms.entityFlags & ( RE_FLAG_NO_STATIC_SHADOW_CACHE | RE_FLAG_GPU_CLOTH | RE_FLAG_DEBRIS_PIECE ) ) != 0 )
		{
			continue;
		}
		stats.staticEntities++;

		const bool mirrored = parms.axis.Determinant() < 0.0f;
		const bool worldModel = parms.hModel->IsStaticWorldModel();		// review stage 2: an area model ( the BSP's surfaces )
		const int worldAreaNum = ( worldModel && ( world->HasEmissivePanels() || proxiesActive ) ) ? world->AreaNumForWorldModel( parms.hModel ) : -1;
		if( mirrored )
		{
			stats.mirroredEntities++;
		}

		entityAreas.SetNum( 0 );
		for( const areaReference_t* ref = def->entityRefs; ref != NULL; ref = ref->ownerNext )
		{
			if( ref->area != NULL && ref->area->areaNum >= 0 && ref->area->areaNum < numAreas )
			{
				entityAreas.AddUnique( ref->area->areaNum );
			}
		}

		// the light this entity's surfaces do not shadow ( R_AddSingleModel: suppressShadowInLightID against the light's lightId )
		const uint32 spares = ( uint32 )parms.suppressShadowInLightID;

		const idRenderModel* model = parms.hModel;
		for( int s = 0; s < model->NumSurfaces(); s++ )
		{
			const modelSurface_t* surf = model->Surface( s );
			const srfTriangles_t* tri = surf->geometry;
			if( tri == NULL || tri->numIndexes == 0 || surf->shader == NULL )
			{
				continue;
			}
			stats.surfaces++;

			// tr_frontend_addmodels.cpp's choice of the surface's material, at a view's distance of 0
			const idMaterial* shader = surf->shader;
			if( shader->IsLOD() )
			{
				stats.surfacesLod++;
				if( !shader->IsLODVisibleForDistance( 0.0f, r_lodMaterialDistance.GetFloat() ) )
				{
					continue;
				}
			}
			if( !shader->IsDrawn() && !shader->SurfaceCastsShadow() )
			{
				stats.surfacesNotDrawn++;
				continue;
			}
			if( parms.customShader != NULL )
			{
				if( shader->Deform() )
				{
					stats.surfacesDeform++;
					continue;
				}
				shader = parms.customShader;
			}
			else if( parms.customSkin != NULL )
			{
				shader = parms.customSkin->RemapShaderBySkin( shader );
				if( shader == NULL || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
				{
					stats.surfacesNotDrawn++;
					continue;
				}
			}

			// what the design leaves out ( RB-2 ): deforms ( autosprites, tubes, flares ... ), post-process surfaces
			if( shader->Deform() != DFRM_NONE )
			{
				stats.surfacesDeform++;
				continue;
			}
			if( shader->GetSort() >= SS_POST_PROCESS )
			{
				stats.surfacesPost++;
				continue;
			}
			if( tri->verts == NULL || tri->indexes == NULL )
			{
				stats.surfacesNoCpuCopy++;
				continue;
			}

			int vis = RB_VIS_NONE;
			if( shader->IsDrawn() )
			{
				if( shader->Coverage() == MC_OPAQUE )
				{
					vis = RB_VIS_OPAQUE;
				}
				else if( shader->Coverage() == MC_PERFORATED )
				{
					vis = RB_VIS_ALPHA;
				}
				else
				{
					// a translucent surface counts when each of its stages only adds ( a lamp's glow, a beam )
					bool additive = shader->GetNumStages() > 0;
					for( int st = 0; st < shader->GetNumStages(); st++ )
					{
						const uint64 bits = shader->GetStage( st )->drawStateBits;
						const uint64 src = bits & GLS_SRCBLEND_BITS;
						const uint64 dst = bits & GLS_DSTBLEND_BITS;
						if( dst != GLS_DSTBLEND_ONE || ( src != GLS_SRCBLEND_ONE && src != GLS_SRCBLEND_SRC_ALPHA ) || ( bits & GLS_BLENDOP_BITS ) != GLS_BLENDOP_ADD )
						{
							additive = false;
						}
					}
					// part E: a filter ( a stain decal ): every stage unlit, explicit texture coordinates, no program of its own,
					// added by a blend whose source factor is zero or the destination's colour, so the stage is the colour below
					// times a slope ( RB_BlendSlope ) and the stages commute: drawn over the hit in any order. A lit decal or
					// glass stays left out. Neon's review: only a sort at or before SS_DECAL ( drawn before the additive surfaces,
					// which the shade adds after the filters ), no alpha test, the depth test LESS or EQUAL, no portal sky
					bool filterOnly = shader->GetNumStages() > 0 && shader->GetSort() <= SS_DECAL && !shader->IsPortalSky();
					for( int st = 0; st < shader->GetNumStages() && filterOnly; st++ )
					{
						const shaderStage_t* stage = shader->GetStage( st );
						const uint64 bits = stage->drawStateBits;
						const uint64 src = bits & GLS_SRCBLEND_BITS;
						const uint64 depthFunc = bits & GLS_DEPTHFUNC_BITS;
						if( stage->lighting != SL_AMBIENT || stage->newStage != NULL || stage->texture.texgen != TG_EXPLICIT || stage->texture.cinematic != NULL ||
								stage->hasAlphaTest || ( depthFunc != GLS_DEPTHFUNC_LESS && depthFunc != GLS_DEPTHFUNC_EQUAL ) ||
								( src != GLS_SRCBLEND_ZERO && src != GLS_SRCBLEND_DST_COLOR ) || R_RayBakeBlendWord( bits ) < 0 )
						{
							filterOnly = false;
						}
					}
					if( filterOnly )
					{
						stats.surfacesFilter++;		// counted with rayNoFilter too ( then left out below )
					}
					filterOnly = filterOnly && rb.drawFilters;
					if( additive )
					{
						vis = RB_VIS_ADDITIVE;
					}
					else if( filterOnly )
					{
						vis = RB_VIS_FILTER;
					}
					else
					{
						stats.surfacesTranslucent++;		// glass and other blends ( RB-2 )
						vis = RB_VIS_LEFTOUT;				// part D: kept for the census's count only ( never drawn, never casts )
						const int m = rb.leftOutMaterials.FindIndex( shader );
						if( m >= 0 )
						{
							rb.leftOutCounts[m]++;
						}
						else
						{
							rb.leftOutMaterials.Append( shader );
							rb.leftOutCounts.Append( 1 );
						}
					}
				}
			}
			// tr_frontend_addmodels.cpp's caster rule; translucent surfaces never cast ( ShadowMapPassFast )
			const bool caster = shader->Coverage() != MC_TRANSLUCENT && !parms.noShadow &&
								( shader->SurfaceCastsShadow() || ( r_forceShadowMapsOnAlphaTestedSurfaces.GetBool() && shader->Coverage() == MC_PERFORATED ) );
			if( vis == RB_VIS_NONE && !caster )
			{
				continue;
			}

			// part C: the material at the bake's time ( tr_frontend_addmodels.cpp's registers: the entity's parms, the view's
			// globals, the entity's time group )
			regs.SetNum( Max( 1, shader->GetNumRegisters() ) );
			const float* surfaceParms = parms.shaderParms;
			float generatedParms[MAX_ENTITY_SHADER_PARMS];
			if( parms.referenceShader != NULL )
			{
				// R_SetupDrawSurfShader: a reference shader's first stage colour becomes the entity's parms 0 to 2
				float refRegs[MAX_EXPRESSION_REGISTERS];
				parms.referenceShader->EvaluateRegisters( refRegs, parms.shaderParms, view.shaderParms, view.time[parms.timeGroup] * 0.001f, parms.referenceSound );
				const shaderStage_t* refStage = parms.referenceShader->GetStage( 0 );
				memcpy( generatedParms, parms.shaderParms, sizeof( generatedParms ) );
				generatedParms[0] = refRegs[refStage->color.registers[0]];
				generatedParms[1] = refRegs[refStage->color.registers[1]];
				generatedParms[2] = refRegs[refStage->color.registers[2]];
				surfaceParms = generatedParms;
			}
			// WP-E4 ( Wave 2C ): apply func_emissive panel dials on world area surfaces
			const emissivePanel_t* emissivePanel = ( worldAreaNum >= 0 ) ? world->FindEmissivePanelForAreaSurface( worldAreaNum, s ) : NULL;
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
			shader->EvaluateRegisters( regs.Ptr(), surfaceParms, view.shaderParms, view.time[parms.timeGroup] * 0.001f, parms.referenceSound );
			// review stage 1 ( Neon N4 ): an opaque or perforated surface whose every stage is conditioned off draws nothing in
			// the capture ( FillDepthBufferGeneric's skip, RenderBackend.cpp ), so it is not a visible hit here; it still casts
			if( vis == RB_VIS_OPAQUE || vis == RB_VIS_ALPHA )
			{
				bool anyStageOn = false;
				for( int st = 0; st < shader->GetNumStages() && !anyStageOn; st++ )
				{
					anyStageOn = ( regs[shader->GetStage( st )->conditionRegister] != 0.0f );
				}
				if( !anyStageOn )
				{
					stats.surfacesConditionedOff++;
					vis = RB_VIS_NONE;
					if( !caster )
					{
						continue;
					}
				}
			}
			const uint32 alpha = R_RayBakeAlpha( shader, regs.Ptr(), g.alphas, stats );
			// an alpha-tested caster that is not drawn, or a caster that spares a light, goes to a non-opaque instance
			const bool special = ( spares != 0 && caster ) || ( alpha != RB_NO_INDEX && vis == RB_VIS_NONE );
			if( spares != 0 && caster )
			{
				stats.surfacesSpare++;
			}
			if( shader->GetAnisotropy() != 0.0f && vis != RB_VIS_NONE )
			{
				stats.surfacesAniso++;
			}

			const cullType_t cull = shader->GetCullType();
			const bool twoSided = ( cull == CT_TWO_SIDED );
			const bool flip = ( cull == CT_BACK_SIDED ) != mirrored;
			if( twoSided )
			{
				stats.twoSidedSurfaces++;
			}
			if( cull == CT_BACK_SIDED )
			{
				stats.backSidedSurfaces++;
			}

			// review stage 2 ( Neon ): a lit two-sided material is front-sided by now and its model holds a reversed coplanar twin
			// ( ShouldCreateBackSides ): its back face is the twin's front, never a wall's back; it stays out of the world's run
			const bool worldBackCat = worldModel && !shader->ShouldCreateBackSides() && vis == RB_VIS_OPAQUE && !special && !twoSided;
			const int category = ( ( ( vis * 2 + ( caster ? 1 : 0 ) ) * 2 + ( twoSided ? 1 : 0 ) ) * 2 + ( special ? 1 : 0 ) ) + ( worldBackCat ? RB_BASE_CATEGORIES : 0 );
			rbCategory_t& cat = cats[category];
			if( worldBackCat )
			{
				stats.worldBackSurfaces++;
			}
			const uint32 surfaceIndex = g.surfaces.Num();
			const uint32 firstVert = cat.verts.Num();

			idBounds bounds;
			bounds.Clear();
			// review stage 2 ( half A, finding 3 ): the lists grow by doubling; SetNum to the exact size and idList's granularity of
			// 16 copied every element on every surface ( quadratic in a category's triangles: 1.3 s on mc_underground )
			R_RayBakeReserve( cat.verts, firstVert + tri->numVerts );
			R_RayBakeReserve( cat.attribs, firstVert + tri->numVerts );
			R_RayBakeReserve( cat.indexes, cat.indexes.Num() + tri->numIndexes );
			R_RayBakeReserve( cat.tris, cat.tris.Num() + tri->numIndexes / 3 );
			cat.verts.SetNum( firstVert + tri->numVerts );
			cat.attribs.SetNum( firstVert + tri->numVerts );
			for( int v = 0; v < tri->numVerts; v++ )
			{
				const idDrawVert& dv = tri->verts[v];
				const idVec3 w = parms.origin + dv.xyz * parms.axis;
				cat.verts[firstVert + v] = w;
				bounds.AddPoint( w );

				// the interaction vertex stage's frame ( interaction.vs.hlsl ): the bytes decoded, not normalised, the
				// bitangent formed in the model's frame; then turned into the world by the entity's axis
				const idVec3 n( VERTEX_BYTE_TO_FLOAT( dv.normal[0] ), VERTEX_BYTE_TO_FLOAT( dv.normal[1] ), VERTEX_BYTE_TO_FLOAT( dv.normal[2] ) );
				const idVec3 t( VERTEX_BYTE_TO_FLOAT( dv.tangent[0] ), VERTEX_BYTE_TO_FLOAT( dv.tangent[1] ), VERTEX_BYTE_TO_FLOAT( dv.tangent[2] ) );
				const idVec3 bt = n.Cross( t ) * VERTEX_BYTE_TO_FLOAT( dv.tangent[3] );
				const idVec3 nw = n * parms.axis;
				const idVec3 tw = t * parms.axis;
				const idVec3 bw = bt * parms.axis;
				const idVec2 st = dv.GetTexCoord();
				const uint32 color = ( uint32 )dv.color[0] | ( ( uint32 )dv.color[1] << 8 ) | ( ( uint32 )dv.color[2] << 16 ) | ( ( uint32 )dv.color[3] << 24 );
				rbVertex_t& a = cat.attribs[firstVert + v];
				a.posColor.Set( w.x, w.y, w.z, 0.0f );
				memcpy( &a.posColor.w, &color, sizeof( color ) );
				a.normalS.Set( nw.x, nw.y, nw.z, st.x );
				a.tangentT.Set( tw.x, tw.y, tw.z, st.y );
				a.bitangent.Set( bw.x, bw.y, bw.z, 0.0f );
			}

			const int numTris = tri->numIndexes / 3;
			for( int t = 0; t < numTris; t++ )
			{
				uint32 i0 = tri->indexes[t * 3 + 0];
				uint32 i1 = tri->indexes[t * 3 + 1];
				uint32 i2 = tri->indexes[t * 3 + 2];
				if( flip )
				{
					SwapValues( i1, i2 );
				}
				cat.indexes.Append( firstVert + i0 );
				cat.indexes.Append( firstVert + i1 );
				cat.indexes.Append( firstVert + i2 );

				const idVec3& a = cat.verts[firstVert + i0];
				const idVec3& b = cat.verts[firstVert + i1];
				const idVec3& c = cat.verts[firstVert + i2];
				idVec3 n = ( c - a ).Cross( b - a );		// Doom's outward normal ( R_DeriveNormalsAndTangents )
				if( n.LengthSqr() > 1e-20f ) { n.Normalize(); } else { n.Set( 0.0f, 0.0f, 1.0f ); }		// review stage 2 ( half A, note 6 ): no NaN for a zero-area triangle
				idVec4 rec( n.x, n.y, n.z, 0.0f );
				memcpy( &rec.w, &surfaceIndex, sizeof( surfaceIndex ) );
				cat.tris.Append( rec );
			}

			// the lights that reach the surface: bounds that meet and an area in common ( the engine's pairing,
			// R_CullModelBoundsToLight's frustum test left to the shade's per-hit test, LL_RecordPlanes )
			rbSurface_t rs;
			memset( &rs, 0, sizeof( rs ) );
			rs.firstLight = g.lightList.Num();
			rs.numLights = 0;
			rs.alpha = alpha;
			rs.spares = spares;
			uint32 surfaceFlags = 0;
			for( int r = 0; r < lightOfRecord.Num(); r++ )
			{
				const idMaterial* lightShader = world->lightDefs[lightOfRecord[r]]->lightShader;
				if( !lightBounds[r].IntersectsBounds( bounds ) || lightShader->Spectrum() != shader->Spectrum() )
				{
					continue;
				}
				// a surface no light draws on ( an unlit material ) takes no light, blend lights included ( Interaction.cpp:
				// the interactions of a surface that does not receive lighting are empty )
				if( !shader->ReceivesLighting() || vis == RB_VIS_LEFTOUT || vis == RB_VIS_FILTER )	// part D: a left-out surface is never shaded; part E: nor a filter
				{
					continue;
				}
				bool shared = false;
				for( int a = 0; a < entityAreas.Num() && !shared; a++ )
				{
					shared = lightAreas[r * numAreas + entityAreas[a]] != 0;
				}
				if( !shared )
				{
					continue;
				}
				g.lightList.Append( r );
				rs.numLights++;
				surfaceFlags |= ( lightShader->IsBlendLight() || lightShader->IsFogLight() ) ? RB_SURF_BLEND_LIGHT : lightShader->IsAmbientLight() ? RB_SURF_AMBIENT_LIGHT : 0;	// part D: fog lights in the PBR pass's tail too
			}
			// the interactions only where the surface is drawn lit: a caster that is not drawn has none
			rs.firstInter = g.inters.Num();
			if( vis == RB_VIS_OPAQUE || vis == RB_VIS_ALPHA )
			{
				R_RayBakeInteractions( shader, regs.Ptr(), g.inters, stats );
			}
			rs.numInter = g.inters.Num() - rs.firstInter;
			if( twoSided )
			{
				surfaceFlags |= RB_SURF_TWO_SIDED;
			}
			if( vis == RB_VIS_FILTER && shader->TestMaterialFlag( MF_POLYGONOFFSET ) )
			{
				surfaceFlags |= RB_SURF_POLYGON_OFFSET;
			}
			// review stage 2: a world surface of the back-face query carries its area + 1 in bits 22 to 31 ( 0: none, or over
			// 1022 areas ): the trace blackens a back face only of another area than the probe's own ( RB_SURF_AREA_SHIFT )
			if( worldBackCat && entityAreas.Num() == 1 && entityAreas[0] < RB_SURF_AREA_MAX )
			{
				surfaceFlags |= ( uint32 )( entityAreas[0] + 1 ) << RB_SURF_AREA_SHIFT;
			}
			rs.numInter |= surfaceFlags;		// the flags above 16 bits ( raybake.inc.hlsl RB_SURF_* )
			// bite 8: the unlit stages of a drawn surface; an additive surface's stages are all unlit
			rs.firstStage = g.stages.Num();
			if( vis != RB_VIS_NONE && vis != RB_VIS_LEFTOUT && !shader->IsPortalSky() )	// part D: nor a left-out one
			{
				// part F: sky stages only on a surface the shade colours itself ( an additive or filter surface's stages are summed
				// or multiplied in the trace by RB_AdditiveColor and RB_FilterSlope, which read 2D stages only )
				const bool skipEmissiveForProxy = proxiesActive && worldAreaNum >= 0 && world->IsAreaSurfaceCoveredByEmissiveProxy( worldAreaNum, s );
				R_RayBakeUnlitStages( shader, regs.Ptr(), parms, view, vis == RB_VIS_OPAQUE || vis == RB_VIS_ALPHA, skipEmissiveForProxy, g.stages, stats );
			}
			rs.numStage = g.stages.Num() - rs.firstStage;
			g.surfaces.Append( rs );

			rbCachedSurf_t cs;
			cs.baseSurf = rs;
			cs.baseSurf.firstLight = 0;
			cs.baseSurf.numLights = 0;
			cs.baseSurf.numInter &= ~( RB_SURF_BLEND_LIGHT | RB_SURF_AMBIENT_LIGHT );
			cs.bounds = bounds;
			cs.spectrum = shader->Spectrum();
			cs.canReceiveLight = shader->ReceivesLighting() && vis != RB_VIS_LEFTOUT && vis != RB_VIS_FILTER;
			rb.cachedSurfs.Append( cs );

			// part D: what the ambient pass's area rule needs ( tr_frontend_addmodels.cpp: the area of the surface bounds'
			// centre if the entity references it, else the first referenced area with a grid ); a surface that receives no
			// light gets no grid there ( -2 )
			int centreArea = -2;
			if( shader->ReceivesLighting() )
			{
				const idVec3 surfaceCenter = parms.origin + tri->bounds.GetCenter() * parms.axis;
				centreArea = world->PointInArea( surfaceCenter );
			}
			rb.surfaceCentreArea.Append( centreArea );
			rb.surfaceRefFirst.Append( rb.surfaceRefAreas.Num() );
			rb.surfaceRefCount.Append( entityAreas.Num() );
			rb.surfaceRefAreas.Append( entityAreas );

			stats.surfacesKept++;
			stats.byVisibility[vis]++;
			if( caster )
			{
				stats.casterSurfaces++;
			}
			stats.triangles += numTris;
			stats.vertexes += tri->numVerts;
		}
	}

	// part G ( the director's ruling 2 ): a capture's view floods through open portals only, so behind a closed areaportal
	// ( PS_BLOCK_VIEW, a shut door ) it draws nothing: black, at the far plane. The rays copy that picture: every closed
	// portal's winding is a black surface in the scene, seen from both sides, drawn by the primary rays only ( it casts no
	// shadow: the capture's shadow maps ignore portals ), unlit, with no stage, no light and no grid area, so it is black in every
	// bounce. raySeeClosedPortals leaves them out ( the rays see the room beyond, as before part G ). Portals the capture closes
	// for being fogged out ( R_PortalIsFoggedOut ) are not copied
	{
		const int category = ( ( RB_VIS_PORTAL * 2 + 0 ) * 2 + 1 ) * 2 + 0;		// the portal query's, no caster, two-sided, not special
		rbCategory_t& cat = cats[category];
		for( int p = 0; p < world->numInterAreaPortals; p++ )
		{
			const doublePortal_t& dp = world->doublePortals[p];
			if( ( dp.blockingBits & PS_BLOCK_VIEW ) == 0 || dp.portals[0] == NULL || dp.portals[0]->w == NULL )
			{
				continue;
			}
			const idWinding& w = *dp.portals[0]->w;
			if( w.GetNumPoints() < 3 )
			{
				continue;
			}
			stats.closedPortals++;
			if( !rb.blockClosedPortals )
			{
				continue;		// Neon G4: counted with raySeeClosedPortals too
			}
			stats.surfaces++;		// Neon G6
			stats.twoSidedSurfaces++;
			const uint32 surfaceIndex = g.surfaces.Num();
			const uint32 firstVert = cat.verts.Num();
			const idVec3 pn = dp.portals[0]->plane.Normal();
			cat.verts.SetNum( firstVert + w.GetNumPoints() );
			cat.attribs.SetNum( firstVert + w.GetNumPoints() );
			for( int v = 0; v < w.GetNumPoints(); v++ )
			{
				const idVec3 pos = w[v].ToVec3();
				cat.verts[firstVert + v] = pos;
				rbVertex_t& a = cat.attribs[firstVert + v];
				memset( &a, 0, sizeof( a ) );
				a.posColor.Set( pos.x, pos.y, pos.z, 0.0f );
				a.normalS.Set( pn.x, pn.y, pn.z, 0.0f );
			}
			for( int v = 1; v + 1 < w.GetNumPoints(); v++ )
			{
				cat.indexes.Append( firstVert );
				cat.indexes.Append( firstVert + v );
				cat.indexes.Append( firstVert + v + 1 );
				const idVec3& a = cat.verts[firstVert];
				const idVec3& b = cat.verts[firstVert + v];
				const idVec3& c = cat.verts[firstVert + v + 1];
				idVec3 n = ( c - a ).Cross( b - a );
				n.Normalize();
				idVec4 rec( n.x, n.y, n.z, 0.0f );
				memcpy( &rec.w, &surfaceIndex, sizeof( surfaceIndex ) );
				cat.tris.Append( rec );
				stats.triangles++;
			}
			rbSurface_t rs;
			memset( &rs, 0, sizeof( rs ) );
			rs.firstLight = g.lightList.Num();
			rs.firstInter = g.inters.Num();
			rs.numInter = RB_SURF_TWO_SIDED;
			rs.alpha = RB_NO_INDEX;
			rs.firstStage = g.stages.Num();
			g.surfaces.Append( rs );
			rbCachedSurf_t cs;
			cs.baseSurf = rs;
			cs.baseSurf.firstLight = 0;
			cs.baseSurf.numLights = 0;
			cs.bounds.Clear();
			cs.spectrum = 0;
			cs.canReceiveLight = false;
			rb.cachedSurfs.Append( cs );
			rb.surfaceCentreArea.Append( -2 );		// receives no light: no grid in a later bounce
			rb.surfaceRefFirst.Append( rb.surfaceRefAreas.Num() );
			rb.surfaceRefCount.Append( 0 );
			stats.surfacesKept++;
			stats.byVisibility[RB_VIS_PORTAL]++;
			stats.vertexes += w.GetNumPoints();
		}
	}
	stats.lightListEntries = g.lightList.Num();
	stats.images = rb.images.Num();
}

/*
==================
R_RayBakeBuildScene
==================
*/
bool R_RayBakeBuildScene( idRenderWorldLocal* world, const renderView_t& view, bool printInfo, const rayBakeLightFilter_t* filter, bool drawFilters, bool drawSky, bool blockClosedPortals, int worldBackMode, bool preloadAllLightImages )
{
	R_RayBakeRelease( false );

	if( !R_RayBakeAvailable( true ) )
	{
		return false;
	}

	nvrhi::IDevice* device = deviceManager->GetDevice();
	memset( &rb.stats, 0, sizeof( rb.stats ) );
	rb.drawFilters = drawFilters;		// part E: before the CPU side sorts the surfaces
	rb.drawSky = drawSky;				// part F
	rb.blockClosedPortals = blockClosedPortals;	// part G
	rb.blackWorldBack = worldBackMode != 0;		// review stage 2: 0 raySeeWorldBackFaces, 1 another area than the probe's ( default ), 2 rayWorldBackAll
	rb.worldBackAll = worldBackMode == 2;
	rb.world = world;							// review stage 2: the probes' areas in the trace
	rb.gpuKiBBefore = R_RayBakeProcessGpuKiB();
	rb.gpuKiBPeak = rb.gpuKiBBefore;

	// the bake's command list is open from here: an image the map's load left unloaded is loaded on it while gathering
	nvrhi::CommandListParameters clp;
	clp.setScratchChunkSize( 32 * 1024 * 1024 );
	clp.setUploadChunkSize( 4 * 1024 * 1024 );
	rb.cmd = device->createCommandList( clp );
	rb.cmd->open();
	rb.cmdOpen = true;

	const uint64 gatherStart = Sys_Microseconds();
	struct rbCategoriesHolder_t
	{
		rbCategory_t* p;
		~rbCategoriesHolder_t()
		{
			delete[] p;
		}
	} catsHolder = { new rbCategory_t[RB_CATEGORIES] };		// freed on an error's way out too
	rbCategory_t* cats = catsHolder.p;
	rbGather_t g;
	rb.images.Clear();
	rb.cubes.Clear();		// part F
	rb.leftOutMaterials.Clear();
	rb.leftOutCounts.Clear();
	rb.surfaceCentreArea.Clear();
	rb.surfaceRefFirst.Clear();
	rb.surfaceRefCount.Clear();
	rb.surfaceRefAreas.Clear();
	rb.cachedSurfs.Clear();
	rb.cachedModLights.Clear();
	rb.cachedModLightAreas.Clear();
	rb.tableSlotTex.Clear();
	rb.bounceAtlasSizes.Clear();
	R_RayBakeGather( world, view, cats, g, rb.stats, filter, preloadAllLightImages );
	// part D: the BRDF table the bounce reads ( ambient_lightgrid_IBL's t_BrdfLut ), the fog lights, the light filter
	rb.brdfLutImage = R_RayBakeImage( globalImages->brdfLutImage, globalImages->whiteImage );
	// part F ( Neon F1 ): the cube slots' stand-in when the scene has no sky cube: a 1 x 1 cube of the bake's own, never read
	// ( an engine image could fall back to a 2D default and break the slots' cube view )
	if( rb.cubes.Num() == 0 )
	{
		nvrhi::TextureDesc cd;
		cd.width = 1;
		cd.height = 1;
		cd.arraySize = 6;
		cd.dimension = nvrhi::TextureDimension::TextureCube;
		cd.format = nvrhi::Format::RGBA8_UNORM;
		cd.debugName = "RayBake/StandInCube";
		cd.initialState = nvrhi::ResourceStates::ShaderResource;
		cd.keepInitialState = true;
		rb.dummyCube = device->createTexture( cd );
		if( rb.dummyCube == NULL )
		{
			common->Printf( "rays: the stand-in cube could not be made\n" );
			return false;
		}
	}
	rb.numFogs = g.fogs.Num();
	rb.numAreas = world->NumAreas();
	rb.lightsOnly = ( filter != NULL && filter->lightsOnly );
	if( filter != NULL && filter->lightDefs != NULL )
	{
		common->Printf( "rays: light filter: %i lights taken, %i left out%s\n", filter->lightDefs->Num(), rb.stats.lightsFiltered,
						rb.lightsOnly ? "; the lights alone through the chain ( no unlit stage, additive surface or fog colour adds )" : "" );
		for( int l = 0; l < world->lightDefs.Num() && !filter->quiet; l++ )		// TRACK J ( WP-J29 ): quiet
		{
			const idRenderLightLocal* light = world->lightDefs[l];
			if( light != NULL && light->lightShader != NULL )
			{
				common->Printf( "rays: light filter: light def %i at ( %.1f %.1f %.1f ) %s: %s\n", l, light->globalLightOrigin.x, light->globalLightOrigin.y, light->globalLightOrigin.z,
								light->lightShader->GetName(), filter->lightDefs->FindIndex( l ) >= 0 ? "taken" : "left out" );
			}
		}
	}
	const idList<rbSurface_t, TAG_RENDER>& surfaces = g.surfaces;
	const idList<uint32, TAG_RENDER>& lightList = g.lightList;
	const idList<rbLight_t, TAG_RENDER>& lights = g.lights;
	const uint64 gatherEnd = Sys_Microseconds();
	if( r_skipInteractionFastPath.GetBool() == false )
	{
		common->Printf( "rays: r_skipInteractionFastPath is 0: the capture draws the materials' fast path, the bake their stages as the slow path groups them\n" );
	}

	// the categories' places in the shared buffers
	uint64 numVerts = 0, numIndexes = 0;
	uint32 numTris = 0;
	for( int c = 0; c < RB_CATEGORIES; c++ )
	{
		cats[c].vertexOffset = numVerts * sizeof( idVec3 );
		cats[c].indexOffset = numIndexes * sizeof( uint32 );
		cats[c].firstTri = numTris;
		numVerts += cats[c].verts.Num();
		numIndexes += cats[c].indexes.Num();
		numTris += cats[c].tris.Num();
	}
	if( numTris == 0 )
	{
		common->Printf( "rays: the world has no static triangles to trace\n" );
		return false;		// the open list: R_RayBakeRelease closes and runs it
	}
	if( numTris >= ( 1u << 24 ) )
	{
		common->Printf( "rays: %u triangles: more than an instance's 24-bit index can name\n", numTris );
		return false;
	}

	rb.vertexBuffer = R_RayBakeBuffer( device, "RayBake/Vertexes", numVerts * sizeof( idVec3 ), 0, false, true, nvrhi::ResourceStates::AccelStructBuildInput );
	rb.indexBuffer = R_RayBakeBuffer( device, "RayBake/Indexes", numIndexes * sizeof( uint32 ), 0, false, true, nvrhi::ResourceStates::AccelStructBuildInput );
	rb.triBuffer = R_RayBakeBuffer( device, "RayBake/Triangles", numTris * sizeof( idVec4 ), sizeof( idVec4 ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.lightListCapacity = Max( 1, lightList.Num() );
	rb.lightCapacity = Max( 1, lights.Num() );
	rb.recordCapacity = Max( 1, g.records.Num() );
	rb.surfaceBuffer = R_RayBakeBuffer( device, "RayBake/Surfaces", surfaces.Num() * sizeof( rbSurface_t ), sizeof( rbSurface_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.lightListBuffer = R_RayBakeBuffer( device, "RayBake/LightList", ( uint64 )rb.lightListCapacity * sizeof( uint32 ), sizeof( uint32 ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.lightBuffer = R_RayBakeBuffer( device, "RayBake/Lights", ( uint64 )rb.lightCapacity * sizeof( rbLight_t ), sizeof( rbLight_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.triVertBuffer = R_RayBakeBuffer( device, "RayBake/TriangleVertexes", numTris * 16ull, 16, false, false, nvrhi::ResourceStates::ShaderResource );
	rb.vertexAttribBuffer = R_RayBakeBuffer( device, "RayBake/VertexAttributes", numVerts * sizeof( rbVertex_t ), sizeof( rbVertex_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.interBuffer = R_RayBakeBuffer( device, "RayBake/Interactions", g.inters.Num() * sizeof( rbInter_t ), sizeof( rbInter_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.alphaBuffer = R_RayBakeBuffer( device, "RayBake/AlphaTests", g.alphas.Num() * sizeof( rbAlpha_t ), sizeof( rbAlpha_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.recordBuffer = R_RayBakeBuffer( device, "RayBake/LightRecords", ( uint64 )rb.recordCapacity * sizeof( recordLight_t ), sizeof( recordLight_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.stageBuffer = R_RayBakeBuffer( device, "RayBake/Stages", g.stages.Num() * sizeof( rbStage_t ), sizeof( rbStage_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	// part D: one element at least ( R_RayBakeBuffer ); the areas' and surfaces' entries are filled for each later bounce
	rb.fogBuffer = R_RayBakeBuffer( device, "RayBake/Fogs", g.fogs.Num() * sizeof( rbFog_t ), sizeof( rbFog_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.gridAreaBuffer = R_RayBakeBuffer( device, "RayBake/GridAreas", rb.numAreas * sizeof( rbGridArea_t ), sizeof( rbGridArea_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.surfaceAreaBuffer = R_RayBakeBuffer( device, "RayBake/SurfaceAreas", surfaces.Num() * sizeof( uint32 ), sizeof( uint32 ), false, false, nvrhi::ResourceStates::ShaderResource );
	{
		idList<rbGridArea_t, TAG_RENDER> noAreas;
		noAreas.SetNum( Max( 1, rb.numAreas ) );
		memset( noAreas.Ptr(), 0, noAreas.Num() * sizeof( rbGridArea_t ) );
		R_RayBakeWrite( rb.cmd, rb.gridAreaBuffer, noAreas.Ptr(), rb.numAreas * sizeof( rbGridArea_t ) );
		idList<uint32, TAG_RENDER> noSurfaceAreas;
		noSurfaceAreas.SetNum( Max( 1, surfaces.Num() ) );
		for( int i = 0; i < noSurfaceAreas.Num(); i++ )
		{
			noSurfaceAreas[i] = RB_NO_INDEX;
		}
		R_RayBakeWrite( rb.cmd, rb.surfaceAreaBuffer, noSurfaceAreas.Ptr(), surfaces.Num() * sizeof( uint32 ) );
		R_RayBakeWrite( rb.cmd, rb.fogBuffer, g.fogs.Ptr(), g.fogs.Num() * sizeof( rbFog_t ) );
	}

	// the categories go into one array each first: a few writes, not a few a category
	{
		idList<idVec3, TAG_RENDER> allVerts;
		idList<rbVertex_t, TAG_RENDER> allAttribs;
		idList<uint32, TAG_RENDER> allIndexes;
		idList<idVec4, TAG_RENDER> allTris;
		idList<uint32, TAG_RENDER> allTriVerts;		// four a triangle: its vertexes in the whole vertex array, in the BLAS's order
		allVerts.SetNum( ( int )numVerts );
		allAttribs.SetNum( ( int )numVerts );
		allIndexes.SetNum( ( int )numIndexes );
		allTris.SetNum( ( int )numTris );
		allTriVerts.SetNum( ( int )numTris * 4 );
		for( int c = 0; c < RB_CATEGORIES; c++ )
		{
			const uint32 baseVert = ( uint32 )( cats[c].vertexOffset / sizeof( idVec3 ) );
			if( cats[c].verts.Num() )
			{
				memcpy( ( byte* )allVerts.Ptr() + cats[c].vertexOffset, cats[c].verts.Ptr(), cats[c].verts.Num() * sizeof( idVec3 ) );
				memcpy( allAttribs.Ptr() + baseVert, cats[c].attribs.Ptr(), cats[c].attribs.Num() * sizeof( rbVertex_t ) );
			}
			if( cats[c].indexes.Num() )
			{
				memcpy( ( byte* )allIndexes.Ptr() + cats[c].indexOffset, cats[c].indexes.Ptr(), cats[c].indexes.Num() * sizeof( uint32 ) );
			}
			if( cats[c].tris.Num() )
			{
				memcpy( allTris.Ptr() + cats[c].firstTri, cats[c].tris.Ptr(), cats[c].tris.Num() * sizeof( idVec4 ) );
				for( int t = 0; t < cats[c].tris.Num(); t++ )
				{
					uint32* tv = allTriVerts.Ptr() + ( cats[c].firstTri + t ) * 4;
					tv[0] = baseVert + cats[c].indexes[t * 3 + 0];
					tv[1] = baseVert + cats[c].indexes[t * 3 + 1];
					tv[2] = baseVert + cats[c].indexes[t * 3 + 2];
					tv[3] = 0;
				}
			}
		}
		R_RayBakeWrite( rb.cmd, rb.vertexBuffer, allVerts.Ptr(), numVerts * sizeof( idVec3 ) );
		R_RayBakeWrite( rb.cmd, rb.indexBuffer, allIndexes.Ptr(), numIndexes * sizeof( uint32 ) );
		R_RayBakeWrite( rb.cmd, rb.triBuffer, allTris.Ptr(), numTris * sizeof( idVec4 ) );
		R_RayBakeWrite( rb.cmd, rb.triVertBuffer, allTriVerts.Ptr(), numTris * 16ull );
		R_RayBakeWrite( rb.cmd, rb.vertexAttribBuffer, allAttribs.Ptr(), numVerts * sizeof( rbVertex_t ) );
	}
	R_RayBakeWrite( rb.cmd, rb.surfaceBuffer, surfaces.Ptr(), surfaces.Num() * sizeof( rbSurface_t ) );
	R_RayBakeWrite( rb.cmd, rb.lightListBuffer, lightList.Ptr(), lightList.Num() * sizeof( uint32 ) );
	R_RayBakeWrite( rb.cmd, rb.lightBuffer, lights.Ptr(), lights.Num() * sizeof( rbLight_t ) );
	R_RayBakeWrite( rb.cmd, rb.interBuffer, g.inters.Ptr(), g.inters.Num() * sizeof( rbInter_t ) );
	R_RayBakeWrite( rb.cmd, rb.alphaBuffer, g.alphas.Ptr(), g.alphas.Num() * sizeof( rbAlpha_t ) );
	R_RayBakeWrite( rb.cmd, rb.recordBuffer, g.records.Ptr(), g.records.Num() * sizeof( recordLight_t ) );
	R_RayBakeWrite( rb.cmd, rb.stageBuffer, g.stages.Ptr(), g.stages.Num() * sizeof( rbStage_t ) );

	// one bottom-level structure a category, one instance each
	nvrhi::rt::InstanceDesc instances[RB_CATEGORIES];
	rb.numInstances = 0;
	for( int c = 0; c < RB_CATEGORIES; c++ )
	{
		const rbCategory_t& cat = cats[c];
		if( cat.tris.Num() == 0 )
		{
			continue;
		}
		const int cb = c % RB_BASE_CATEGORIES;
		const bool worldCat = c >= RB_BASE_CATEGORIES;		// review stage 2: the area models' surfaces
		const int vis = cb / 8;
		const bool caster = ( ( cb / 4 ) & 1 ) != 0;
		const bool twoSided = ( ( cb / 2 ) & 1 ) != 0;
		const bool special = ( cb & 1 ) != 0;		// non-opaque for the candidate loops ( a spared light, an undrawn alpha-tested caster )

		nvrhi::rt::GeometryTriangles triangles;
		triangles.setVertexBuffer( rb.vertexBuffer ).setVertexOffset( cat.vertexOffset ).setVertexFormat( nvrhi::Format::RGB32_FLOAT )
		.setVertexStride( sizeof( idVec3 ) ).setVertexCount( cat.verts.Num() )
		.setIndexBuffer( rb.indexBuffer ).setIndexOffset( cat.indexOffset ).setIndexFormat( nvrhi::Format::R32_UINT ).setIndexCount( cat.indexes.Num() );
		nvrhi::rt::GeometryDesc geometry;
		geometry.setTriangles( triangles );
		// a non-opaque triangle is reported once a ray: the additive query counts every candidate ( Neon, part B review )
		geometry.setFlags( ( ( vis == RB_VIS_OPAQUE || vis == RB_VIS_NONE ) && !special ) ? nvrhi::rt::GeometryFlags::Opaque : nvrhi::rt::GeometryFlags::NoDuplicateAnyHitInvocation );

		nvrhi::rt::AccelStructDesc blasDesc;
		blasDesc.setDebugName( va( "RayBake/BLAS%i", c ) );
		blasDesc.addBottomLevelGeometry( geometry );
		blasDesc.setBuildFlags( nvrhi::rt::AccelStructBuildFlags::PreferFastTrace );
		rb.blas[c] = device->createAccelStruct( blasDesc );
		rb.cmd->buildBottomLevelAccelStruct( rb.blas[c], &geometry, 1, nvrhi::rt::AccelStructBuildFlags::PreferFastTrace );

		uint32 mask = caster ? RB_MASK_CASTER : 0;
		nvrhi::rt::InstanceFlags flags = nvrhi::rt::InstanceFlags::ForceOpaque;
		if( vis == RB_VIS_OPAQUE )
		{
			mask |= RB_MASK_OPAQUE;
			if( special )
			{
				flags = nvrhi::rt::InstanceFlags::ForceNonOpaque;
			}
			else if( worldCat && !twoSided )
			{
				mask |= RB_MASK_WORLD;		// review stage 2: the back-face query's ( a world surface the capture culls from behind )
			}
		}
		else if( vis == RB_VIS_NONE && special )
		{
			flags = nvrhi::rt::InstanceFlags::ForceNonOpaque;
		}
		else if( vis == RB_VIS_ALPHA )
		{
			mask |= RB_MASK_ALPHA;
			flags = nvrhi::rt::InstanceFlags::ForceNonOpaque;
		}
		else if( vis == RB_VIS_LEFTOUT )
		{
			mask = RB_MASK_LEFTOUT;		// part D: the census's query alone
			flags = nvrhi::rt::InstanceFlags::ForceNonOpaque;
		}
		else if( vis == RB_VIS_ADDITIVE )
		{
			mask |= RB_MASK_ADDITIVE;
			flags = nvrhi::rt::InstanceFlags::ForceNonOpaque;
		}
		else if( vis == RB_VIS_FILTER )
		{
			mask = RB_MASK_FILTER;		// part E: the trace's filter query alone ( translucent: never casts )
			flags = nvrhi::rt::InstanceFlags::ForceNonOpaque;
		}
		else if( vis == RB_VIS_PORTAL )
		{
			mask = RB_MASK_PORTAL;		// part G: the portal query alone ( never casts )
		}
		if( twoSided )
		{
			flags = flags | nvrhi::rt::InstanceFlags::TriangleCullDisable;
		}
		if( RB_FRONT_COUNTERCLOCKWISE )
		{
			flags = flags | nvrhi::rt::InstanceFlags::TriangleFrontCounterclockwise;
		}

		nvrhi::rt::InstanceDesc& inst = instances[rb.numInstances++];
		inst = nvrhi::rt::InstanceDesc();
		inst.setBLAS( rb.blas[c] );
		inst.setInstanceID( cat.firstTri );
		inst.setInstanceMask( mask );
		inst.setFlags( flags );
		inst.setTransform( nvrhi::rt::c_IdentityTransform );
	}

	nvrhi::rt::AccelStructDesc tlasDesc;
	tlasDesc.setDebugName( "RayBake/TLAS" );
	tlasDesc.setIsTopLevel( true );
	tlasDesc.setTopLevelMaxInstances( rb.numInstances );
	rb.tlas = device->createAccelStruct( tlasDesc );
	rb.cmd->buildTopLevelAccelStruct( rb.tlas, instances, rb.numInstances );
	rb.cmd->close();
	rb.cmdOpen = false;

	const uint64 buildStart = Sys_Microseconds();
	device->executeCommandList( rb.cmd );
	device->waitForIdle();
	device->runGarbageCollection();
	const uint64 buildEnd = Sys_Microseconds();

	// Carbon Flaw 7: recreate rb.cmd with scratchChunkSize = 0 after BLAS/TLAS build to immediately release
	// 150-400 MiB of dead eDeviceLocal scratch and geometry upload chunks before allocating ray batch buffers.
	{
		nvrhi::CommandListParameters traceClp;
		traceClp.setScratchChunkSize( 0 );
		traceClp.setUploadChunkSize( 4 * 1024 * 1024 );
		rb.cmd = device->createCommandList( traceClp );
		device->runGarbageCollection();
	}

	rb.accelBytes = 0;
	for( int c = 0; c < RB_CATEGORIES; c++ )
	{
		if( rb.blas[c] != NULL )
		{
			rb.accelBytes += device->getAccelStructMemoryRequirements( rb.blas[c] ).size;
		}
	}
	const uint64 tlasBytes = device->getAccelStructMemoryRequirements( rb.tlas ).size;
	rb.accelBytes += tlasBytes;
	rb.sceneBytes = rb.accelBytes + R_RayBakeBufferBytes( device, rb.vertexBuffer ) + R_RayBakeBufferBytes( device, rb.indexBuffer ) +
					R_RayBakeBufferBytes( device, rb.triBuffer ) + R_RayBakeBufferBytes( device, rb.surfaceBuffer ) +
					R_RayBakeBufferBytes( device, rb.lightListBuffer ) + R_RayBakeBufferBytes( device, rb.lightBuffer ) +
					R_RayBakeBufferBytes( device, rb.triVertBuffer ) + R_RayBakeBufferBytes( device, rb.vertexAttribBuffer ) +
					R_RayBakeBufferBytes( device, rb.interBuffer ) + R_RayBakeBufferBytes( device, rb.alphaBuffer ) +
					R_RayBakeBufferBytes( device, rb.recordBuffer ) + R_RayBakeBufferBytes( device, rb.stageBuffer );

	// the texture table ( set 1 of the trace and the shades ): every image the bake names, the engine's own textures.
	// The table holds no reference ( NVRHI's descriptor tables do not ): the images are the image manager's, loaded for the
	// map and kept until the next level load, and in the shader-resource state for good ( setPermanentTextureState )
	nvrhi::BindlessLayoutDesc tableDesc;
	tableDesc.visibility = nvrhi::ShaderType::Compute;
	tableDesc.firstSlot = 0;
	// part D: the bounce atlases take the slots after the images, one an area
	rb.atlasTableBase = ( uint32 )rb.images.Num();
	tableDesc.maxCapacity = Max( RB_TABLE_FIRST, ( uint32 )( rb.images.Num() + rb.numAreas ) );
	tableDesc.registerSpaces = { nvrhi::BindingLayoutItem::Texture_SRV( 0 ) };
	rb.tableLayout = device->createBindlessLayout( tableDesc );
	rb.table = device->createDescriptorTable( rb.tableLayout );
	device->resizeDescriptorTable( rb.table, tableDesc.maxCapacity, false );
	for( int i = 0; i < rb.images.Num(); i++ )
	{
		device->writeDescriptorTable( rb.table, nvrhi::BindingSetItem::Texture_SRV( i, rb.images[i]->GetTextureHandle() ) );
	}
	// part D ( Neon D1 ): the atlas slots name a lasting image until a bounce fills them, and again before its copies go
	nvrhi::ITexture* blackTex = globalImages->blackImage->GetTextureHandle();
	rb.tableSlotTex.SetNum( rb.numAreas );
	for( int a = 0; a < rb.numAreas; a++ )
	{
		device->writeDescriptorTable( rb.table, nvrhi::BindingSetItem::Texture_SRV( rb.atlasTableBase + a, blackTex ) );
		rb.tableSlotTex[a] = blackTex;
	}
	rb.stats.images = rb.images.Num();
	R_RayBakeNoteGpuMemory();
	rb.built = true;

	const rbStats_t& s = rb.stats;
	common->Printf( "rays: scene: %i entities, %i static ( %i mirrored ), %i dynamic left out, %i view-only left out\n",
					s.entities, s.staticEntities, s.mirroredEntities, s.dynamicEntities, s.viewOnlyEntities );
	common->Printf( "rays: scene: %i surfaces, %i kept ( opaque %i, alpha-tested %i, additive %i, caster only %i, translucent kept for the census only %i; casting %i; two-sided %i, back-sided %i ); left out: deform %i, post-process %i, translucent %i, no CPU copy %i, not drawn %i ( LOD materials %i ), every stage conditioned off %i\n",
					s.surfaces, s.surfacesKept, s.byVisibility[RB_VIS_OPAQUE], s.byVisibility[RB_VIS_ALPHA], s.byVisibility[RB_VIS_ADDITIVE], s.byVisibility[RB_VIS_NONE], s.byVisibility[RB_VIS_LEFTOUT],
					s.casterSurfaces, s.twoSidedSurfaces, s.backSidedSurfaces, s.surfacesDeform, s.surfacesPost, s.surfacesTranslucent, s.surfacesNoCpuCopy, s.surfacesNotDrawn, s.surfacesLod, s.surfacesConditionedOff );
	common->Printf( "rays: scene: %lld triangles, %lld vertexes, %i instances; %i lights ( shadowing %i, parallel %i, ambient %i; fog and blend lights %i apart ), %i light-list entries ( %.1f a surface )\n",
					( long long )s.triangles, ( long long )s.vertexes, rb.numInstances, s.lights, s.lightsShadowing, s.lightsParallel, s.lightsAmbient, s.lightsFogBlend,
					s.lightListEntries, s.surfacesKept > 0 ? s.lightListEntries / ( float )s.surfacesKept : 0.0f );
	common->Printf( "rays: scene: %i records ( a light's later stages %i, with a texture matrix %i; %i lights add no light ); %i interactions; %i alpha tests ( %i surfaces with more than one alpha stage: the first taken ); %i casters spare a light; %i anisotropic surfaces ( _def here, _ext in a capture ); %i images ( %i loaded by the bake )\n",
					s.lightsRecorded, s.lightStageRecords, s.lightMatrixRecords, s.lightsDropped, s.interactions, s.surfacesAlpha, s.surfacesAlphaMulti, s.surfacesSpare, s.surfacesAniso, s.images, s.imagesNotLoaded );
	common->Printf( "rays: scene: unlit stages %i drawn; left out: %i of another texgen or a cinematic ( sky, wobble sky, reflection cubes, screen ), %i with a program of their own, %i with a blend the bake does not take ( blend lights' stages too ); blend lights %i; fog lights %i ( drawn: FogPass's form ); %i images refused ( not a plain loaded 2D texture: the fallback )\n",
					s.stagesUnlit, s.stagesOtherTexgen, s.stagesProgram, s.stagesBlendUnknown, s.lightsBlend, s.lightsFog, s.imagesRefused );
	common->Printf( "rays: scene: filter surfaces ( stain decals: unlit stages that only multiply, sort up to decal ) %i ( kept %i ), %s\n", s.surfacesFilter, s.byVisibility[RB_VIS_FILTER],
					rb.drawFilters ? "drawn over the hits they cover" : "left out ( rayNoFilter )" );
	common->Printf( "rays: scene: closed areaportals %i %s\n", s.closedPortals, rb.blockClosedPortals ? "drawn black ( the capture draws nothing behind them )" : "left out ( raySeeClosedPortals: the rays see the rooms beyond )" );
	common->Printf( "rays: scene: lights' areas cut off by closed portals %i ( not lit, as a capture's R_AddSingleLight; r_useAreasConnectedForShadowCulling %i )\n",
					s.lightAreasCutOff, r_useAreasConnectedForShadowCulling.GetInteger() );
	common->Printf( "rays: scene: world surfaces opaque and one-sided %i: a back face of one met before the hit is %s\n", s.worldBackSurfaces,
					rb.blackWorldBack ? "black ( the capture culls it and draws nothing its portal flood did not reach )" : "passed ( raySeeWorldBackFaces )" );
	common->Printf( "rays: scene: sky stages ( sky box, wobble sky ) %i drawn from %i cube images, %i left out ( counted above with the other texgens )%s\n",
					s.stagesSky, rb.cubes.Num(), s.stagesSkyLeftOut, rb.drawSky ? "" : " ( rayNoSky )" );
	if( printInfo )
	{
		for( int c = 0; c < RB_CATEGORIES; c++ )
		{
			if( rb.blas[c] == NULL )
			{
				continue;
			}
			static const char* visNames[RB_VIS_COUNT] = { "caster-only", "opaque", "alpha", "additive", "left-out", "filter", "portal" };
			const int cb = c % RB_BASE_CATEGORIES;
			common->Printf( "rays: BLAS %3i %-11s %-9s %-9s %-10s %-6s %9i triangles %8.2f MB\n", c, visNames[cb / 8], ( ( cb / 4 ) & 1 ) ? "casting" : "-", ( ( cb / 2 ) & 1 ) ? "two-sided" : "culled", ( cb & 1 ) ? "non-opaque" : "-", c >= RB_BASE_CATEGORIES ? "world" : "entity",
							cats[c].tris.Num(), device->getAccelStructMemoryRequirements( rb.blas[c] ).size / ( 1024.0 * 1024.0 ) );
		}
		common->Printf( "rays: acceleration structures %.2f MB ( TLAS %.3f MB, %.1f bytes a triangle ), scene buffers %.2f MB, scene in all %.2f MB\n",
						rb.accelBytes / ( 1024.0 * 1024.0 ), tlasBytes / ( 1024.0 * 1024.0 ), ( rb.accelBytes - tlasBytes ) / ( double )Max( 1u, numTris ),
						( rb.sceneBytes - rb.accelBytes ) / ( 1024.0 * 1024.0 ), rb.sceneBytes / ( 1024.0 * 1024.0 ) );
		// the translucent surfaces left out ( RB-2 ), by material, most first: what they are and how a capture draws them
		{
			idList<int, TAG_RENDER> order;
			for( int m = 0; m < rb.leftOutMaterials.Num(); m++ )
			{
				order.Append( m );
			}
			for( int i = 1; i < order.Num(); i++ )
			{
				for( int j = i; j > 0 && rb.leftOutCounts[order[j]] > rb.leftOutCounts[order[j - 1]]; j-- )
				{
					SwapValues( order[j], order[j - 1] );
				}
			}
			for( int i = 0; i < order.Num() && i < 20; i++ )
			{
				const idMaterial* mat = rb.leftOutMaterials[order[i]];
				int lit = 0, stages = 0;
				uint64 firstBlend = 0;
				for( int st = 0; st < mat->GetNumStages(); st++ )
				{
					const shaderStage_t* stage = mat->GetStage( st );
					if( stage->lighting != SL_AMBIENT )
					{
						lit++;
						continue;
					}
					if( stages++ == 0 )
					{
						firstBlend = stage->drawStateBits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS );
					}
				}
				common->Printf( "rays: left out: %5i surfaces of %s ( sort %.0f, %i lit stages: the capture's DrawTranslucentInteractions; %i unlit stages, the first's blend 0x%llx: DrawShaderPasses over what lies behind )\n",
								rb.leftOutCounts[order[i]], mat->GetName(), mat->GetSort(), lit, stages, ( unsigned long long )firstBlend );
			}
			common->Printf( "rays: left out: %i translucent surfaces in %i materials\n", rb.stats.surfacesTranslucent, rb.leftOutMaterials.Num() );
		}
		common->Printf( "rays: build: gather %.1f ms ( CPU ), upload and build %.1f ms ( submit to idle ); process GPU memory %lld KiB before, %lld KiB after\n",
						( gatherEnd - gatherStart ) * 0.001, ( buildEnd - buildStart ) * 0.001, ( long long )rb.gpuKiBBefore, ( long long )R_RayBakeProcessGpuKiB() );
	}

	return true;
}

/*
==================
R_RayBakeSetLightFilter

Pillar 1 (Carbon Flaws 1 & 5): Fast light-filter update on an already-built ray-bake scene.
Reuses geometry, BLAS, TLAS, materials, stages, alphas, fogs, and the bindless texture table,
re-evaluating only the active filter lights and updating {surface, lightList, light, record} buffers.
Returns false if any referenced light texture is missing from rb.images so the caller can fall back
to a full R_RayBakeBuildScene(..., preloadAllLightImages = true).
==================
*/
bool R_RayBakeSetLightFilter( idRenderWorldLocal* world, const renderView_t& view, const rayBakeLightFilter_t* filter )
{
	if( !rb.built || world == NULL || filter == NULL || filter->lightDefs == NULL || rb.cachedSurfs.Num() == 0 )
	{
		return false;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();
	const int numAreas = world->NumAreas();

	// Sort requested lightDef indices ascending and deduplicate so output ordering matches R_RayBakeGather exactly.
	idList<int, TAG_RENDER> sortedDefs;
	sortedDefs.SetGranularity( 16 );
	for( int i = 0; i < filter->lightDefs->Num(); i++ )
	{
		const int l = ( *filter->lightDefs )[i];
		if( l < 0 || l >= world->lightDefs.Num() )
		{
			continue;
		}
		const idRenderLightLocal* light = world->lightDefs[l];
		if( light == NULL || light->lightShader == NULL || light->parms.allowLightInViewID != 0 )
		{
			continue;
		}
		if( light->lightShader->IsFogLight() || light->lightShader->IsBlendLight() )
		{
			continue;	// fog & blend lights are already in rb.cachedModLights
		}
		sortedDefs.AddUnique( l );
	}
	sortedDefs.SortWithTemplate( idSort_QuickDefault<int>() );

	struct rbActiveLight_t
	{
		int				lightDefIndex;
		rbLight_t		light;
		recordLight_t	record;
		idBounds		bounds;
		int				spectrum;
		bool			isFogOrBlend;
		bool			isAmbient;
		int				areaOffset;
		int				areaCount;
	};
	idList<rbActiveLight_t, TAG_RENDER> dynamicLights;
	idList<int, TAG_RENDER> dynamicAreas;
	idList<float, TAG_RENDER> regs;

	for( int di = 0; di < sortedDefs.Num(); di++ )
	{
		const int l = sortedDefs[di];
		const idRenderLightLocal* light = world->lightDefs[l];
		const idMaterial* lightShader = light->lightShader;
		regs.SetNum( Max( 1, lightShader->GetNumRegisters() ) );
		viewLight_t vLight;
		viewEmitter_t vEmitter;
		if( !R_BakeViewLight( light, view, regs.Ptr(), &vEmitter, &vLight, filter->reference ) )
		{
			continue;
		}
		recordLight_t base;
		R_LightListBakeRecord( &vLight, LIGHTGRID_BAKE_LIGHT_SCALE, base );
		const bool shadows = light->LightCastsShadows();
		base.shadowRow = shadows ? 0 : -1;

		int flags = 0;
		if( shadows )
		{
			flags |= RB_LIGHT_SHADOWS;
		}
		if( light->parms.parallel )
		{
			flags |= RB_LIGHT_PARALLEL;
		}
		const bool isAmbient = lightShader->IsAmbientLight();
		if( isAmbient )
		{
			flags |= RB_LIGHT_AMBIENT;
		}

		const idBounds& b = light->globalLightBounds;
		float radius = ( b[1] - b[0] ).Length() * 0.5f;
		if( light->parms.parallel )
		{
			radius = 1e30f;
		}
		else if( light->parms.pointLight )
		{
			radius = Max( light->parms.lightRadius.x, Max( light->parms.lightRadius.y, light->parms.lightRadius.z ) );
		}

		const int lightAreaStart = dynamicAreas.Num();
		for( const areaReference_t* ref = light->references; ref != NULL; ref = ref->ownerNext )
		{
			if( ref->area != NULL && ref->area->areaNum >= 0 && ref->area->areaNum < numAreas )
			{
				if( R_RayBakeLightAreaCutOff( world, light, ref->area->areaNum ) )
				{
					continue;
				}
				const int aNum = ref->area->areaNum;
				bool dup = false;
				for( int k = lightAreaStart; k < dynamicAreas.Num(); k++ )
				{
					if( dynamicAreas[k] == aNum )
					{
						dup = true;
						break;
					}
				}
				if( !dup )
				{
					dynamicAreas.Append( aNum );
				}
			}
		}
		const int lightAreaCount = dynamicAreas.Num() - lightAreaStart;

		const bool emitter = R_LightUsesEmitterPath( &vLight );
		for( int st = 0; st < lightShader->GetNumStages(); st++ )
		{
			const shaderStage_t* stage = lightShader->GetStage( st );
			if( !regs[stage->conditionRegister] )
			{
				continue;
			}
			const int* reg = stage->color.registers;
			if( emitter && light->parms.emitter.textureMode == EMT_COLOR && regs[reg[0]] <= 0.0f && regs[reg[1]] <= 0.0f && regs[reg[2]] <= 0.0f )
			{
				continue;
			}
			recordLight_t rec = base;
			int stageFlags = flags;
			if( R_IsEmissiveProxyLight( light ) )
			{
				// WP-EMISSIVE-LIGHTS (SFX-D13, F1 P0-1, F1 P1-12): WP-J29 light-set pass keeps proxy lights
				// with exact panelBake * regs[GetEmissiveBakeReg()] * r_bakeEmissiveScale scaling.
				const emissiveProxyLight_t* proxy = world->FindEmissiveProxyByLightHandle( l );
				if( proxy == NULL || !world->AreEmissiveProxiesActive() )
				{
					continue;
				}
				const idVec3 bakeL = world->EvaluateEmissiveProxyRadiance( *proxy, &view, true, filter->reference );
				if( bakeL.x <= 0.0f && bakeL.y <= 0.0f && bakeL.z <= 0.0f )
				{
					continue;
				}
				rec.color.Set( bakeL.x, bakeL.y, bakeL.z, base.color.w );
			}
			else
			{
				rec.color.Set( LIGHTGRID_BAKE_LIGHT_SCALE * regs[reg[0]], LIGHTGRID_BAKE_LIGHT_SCALE * regs[reg[1]], LIGHTGRID_BAKE_LIGHT_SCALE * regs[reg[2]], base.color.w );
			}
			if( stage->texture.hasMatrix && !emitter )
			{
				float matrix[16];
				RB_GetShaderTextureMatrix( regs.Ptr(), &stage->texture, matrix );
				idPlane planes[3];
				for( int p = 0; p < 3; p++ )
				{
					planes[p] = idPlane( rec.lightProject[p].x, rec.lightProject[p].y, rec.lightProject[p].z, rec.lightProject[p].w );
				}
				RB_BakeTextureMatrixIntoTexgen( planes, matrix );
				for( int p = 0; p < 2; p++ )
				{
					rec.lightProject[p] = planes[p].ToVec4();
				}
				stageFlags |= RB_LIGHT_MATRIX;
			}

			uint32 projIdx = 0;
			uint32 fallIdx = 0;
			if( !R_RayBakeLookupImage( emitter ? globalImages->whiteImage : stage->texture.image, globalImages->whiteImage, projIdx ) ||
					!R_RayBakeLookupImage( emitter ? globalImages->whiteImage : vLight.falloffImage, globalImages->whiteImage, fallIdx ) )
			{
				return false;
			}

			rbLight_t gl;
			memset( &gl, 0, sizeof( gl ) );
			gl.originFlags = idVec4( light->globalLightOrigin.x, light->globalLightOrigin.y, light->globalLightOrigin.z, 0.0f );
			memcpy( &gl.originFlags.w, &stageFlags, sizeof( stageFlags ) );
			gl.volumeS = base.lightProject[0];
			gl.volumeT = base.lightProject[1];
			gl.boundsMin = idVec4( b[0].x, b[0].y, b[0].z, radius );
			gl.boundsMax = idVec4( b[1].x, b[1].y, b[1].z, 0.0f );
			gl.color = idVec4( rec.color.x, rec.color.y, rec.color.z, 0.0f );
			gl.ext[0] = projIdx;
			gl.ext[1] = fallIdx;
			gl.ext[2] = ( uint32 )light->parms.lightId;
			gl.ext[3] = 0;

			rbActiveLight_t al;
			al.lightDefIndex = l;
			al.light = gl;
			al.record = rec;
			al.bounds = b;
			al.spectrum = lightShader->Spectrum();
			al.isFogOrBlend = false;
			al.isAmbient = isAmbient;
			al.areaOffset = lightAreaStart;
			al.areaCount = lightAreaCount;
			dynamicLights.Append( al );
		}
	}

	// Merge dynamicLights and rb.cachedModLights in ascending lightDefIndex order (exact R_RayBakeGather order).
	const int totalRecs = dynamicLights.Num() + rb.cachedModLights.Num();
	idList<rbLight_t, TAG_RENDER> lights;
	idList<recordLight_t, TAG_RENDER> records;
	idList<idBounds, TAG_RENDER> lightBounds;
	idList<int, TAG_RENDER> lightSpectrums;
	idList<byte, TAG_RENDER> lightIsFogOrBlend;
	idList<byte, TAG_RENDER> lightIsAmbient;
	idList<byte, TAG_RENDER> lightAreaBits;
	lights.Resize( Max( 1, totalRecs ) );
	records.Resize( Max( 1, totalRecs ) );
	lightBounds.Resize( Max( 1, totalRecs ) );
	lightSpectrums.Resize( Max( 1, totalRecs ) );
	lightIsFogOrBlend.Resize( Max( 1, totalRecs ) );
	lightIsAmbient.Resize( Max( 1, totalRecs ) );
	lightAreaBits.SetNum( Max( 1, totalRecs * numAreas ) );
	memset( lightAreaBits.Ptr(), 0, lightAreaBits.Num() );

	int iDyn = 0, iMod = 0;
	while( iDyn < dynamicLights.Num() || iMod < rb.cachedModLights.Num() )
	{
		const bool takeDyn = ( iMod >= rb.cachedModLights.Num() ) ||
							 ( iDyn < dynamicLights.Num() && dynamicLights[iDyn].lightDefIndex < rb.cachedModLights[iMod].lightDefIndex );
		const int rIdx = lights.Num();
		if( takeDyn )
		{
			const rbActiveLight_t& al = dynamicLights[iDyn++];
			lights.Append( al.light );
			records.Append( al.record );
			lightBounds.Append( al.bounds );
			lightSpectrums.Append( al.spectrum );
			lightIsFogOrBlend.Append( 0 );
			lightIsAmbient.Append( al.isAmbient ? 1 : 0 );
			for( int k = 0; k < al.areaCount; k++ )
			{
				lightAreaBits[rIdx * numAreas + dynamicAreas[al.areaOffset + k]] = 1;
			}
		}
		else
		{
			const rbCachedModLight_t& ml = rb.cachedModLights[iMod++];
			lights.Append( ml.light );
			records.Append( ml.record );
			lightBounds.Append( ml.bounds );
			lightSpectrums.Append( ml.spectrum );
			lightIsFogOrBlend.Append( 1 );
			lightIsAmbient.Append( 0 );
			for( int k = 0; k < ml.areaCount; k++ )
			{
				lightAreaBits[rIdx * numAreas + rb.cachedModLightAreas[ml.areaOffset + k]] = 1;
			}
		}
	}

	const int numSurfs = rb.cachedSurfs.Num();
	idList<rbSurface_t, TAG_RENDER> surfaces;
	surfaces.SetNum( numSurfs );
	idList<uint32, TAG_RENDER> lightList;
	lightList.SetGranularity( 256 );

	const int numRecs = lights.Num();
	for( int s = 0; s < numSurfs; s++ )
	{
		const rbCachedSurf_t& cs = rb.cachedSurfs[s];
		rbSurface_t rs = cs.baseSurf;
		rs.firstLight = ( uint32 )lightList.Num();
		rs.numLights = 0;
		if( cs.canReceiveLight && numRecs > 0 )
		{
			const int refFirst = rb.surfaceRefFirst[s];
			const int refCount = rb.surfaceRefCount[s];
			uint32 extraFlags = 0;
			for( int r = 0; r < numRecs; r++ )
			{
				if( lightSpectrums[r] != cs.spectrum || !lightBounds[r].IntersectsBounds( cs.bounds ) )
				{
					continue;
				}
				bool shared = false;
				const byte* row = lightAreaBits.Ptr() + r * numAreas;
				for( int a = 0; a < refCount; a++ )
				{
					if( row[rb.surfaceRefAreas[refFirst + a]] != 0 )
					{
						shared = true;
						break;
					}
				}
				if( !shared )
				{
					continue;
				}
				lightList.Append( ( uint32 )r );
				rs.numLights++;
				extraFlags |= lightIsFogOrBlend[r] ? RB_SURF_BLEND_LIGHT : ( lightIsAmbient[r] ? RB_SURF_AMBIENT_LIGHT : 0 );
			}
			rs.numInter |= extraFlags;
		}
		surfaces[s] = rs;
	}

	// Grow-only buffer reuse: invalidate sceneSet/shadeSet ONLY if a buffer had to grow (Carbon Flaw 1).
	bool grew = false;
	if( lightList.Num() > rb.lightListCapacity )
	{
		rb.lightListCapacity = Max( lightList.Num(), rb.lightListCapacity * 2 );
		rb.lightListBuffer = R_RayBakeBuffer( device, "RayBake/LightList", ( uint64 )rb.lightListCapacity * sizeof( uint32 ), sizeof( uint32 ), false, false, nvrhi::ResourceStates::ShaderResource );
		grew = true;
	}
	if( lights.Num() > rb.lightCapacity )
	{
		rb.lightCapacity = Max( lights.Num(), rb.lightCapacity * 2 );
		rb.lightBuffer = R_RayBakeBuffer( device, "RayBake/Lights", ( uint64 )rb.lightCapacity * sizeof( rbLight_t ), sizeof( rbLight_t ), false, false, nvrhi::ResourceStates::ShaderResource );
		grew = true;
	}
	if( records.Num() > rb.recordCapacity )
	{
		rb.recordCapacity = Max( records.Num(), rb.recordCapacity * 2 );
		rb.recordBuffer = R_RayBakeBuffer( device, "RayBake/LightRecords", ( uint64 )rb.recordCapacity * sizeof( recordLight_t ), sizeof( recordLight_t ), false, false, nvrhi::ResourceStates::ShaderResource );
		grew = true;
	}
	if( grew )
	{
		if( rb.lightListBuffer == NULL || rb.lightBuffer == NULL || rb.recordBuffer == NULL )
		{
			return false;
		}
		rb.sceneSet = nullptr;
		rb.shadeSet = nullptr;
	}

	rb.cmd->open();
	rb.cmdOpen = true;
	R_RayBakeWrite( rb.cmd, rb.surfaceBuffer, surfaces.Ptr(), ( uint64 )surfaces.Num() * sizeof( rbSurface_t ) );
	R_RayBakeWrite( rb.cmd, rb.lightListBuffer, lightList.Ptr(), ( uint64 )lightList.Num() * sizeof( uint32 ) );
	R_RayBakeWrite( rb.cmd, rb.lightBuffer, lights.Ptr(), ( uint64 )lights.Num() * sizeof( rbLight_t ) );
	R_RayBakeWrite( rb.cmd, rb.recordBuffer, records.Ptr(), ( uint64 )records.Num() * sizeof( recordLight_t ) );
	rb.cmd->close();
	rb.cmdOpen = false;

	device->executeCommandList( rb.cmd );
	device->waitForIdle();
	device->runGarbageCollection();

	rb.stats.lights = records.Num();
	rb.stats.lightsRecorded = records.Num();
	rb.stats.lightListEntries = lightList.Num();
	rb.lightsOnly = filter->lightsOnly;
	return true;
}
