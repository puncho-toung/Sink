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

#include "RenderCommon.h"
#include "Framebuffer.h"
#include "RenderPass.h"
#include <sys/DeviceManager.h>
#include <nvrhi/utils.h>

#include "Passes/PprPass.h"
#include "NormalVariance.h"
#include "RenderBackend_local.h"

#if defined( _MSC_VER )
#pragma warning( error : 4668 )
#endif

static ID_INLINE bool R_LightListParmsMatch( const lightListSurface_t* a, const lightListSurface_t* b )
{
	if( a == b )
	{
		return true;
	}
	if( a == NULL || b == NULL )
	{
		return false;
	}
	if( a->run == NULL && b->run == NULL )
	{
		return true;
	}
	if( ( a->run != NULL ) != ( b->run != NULL ) )
	{
		return false;
	}
	if( a->path != b->path || a->count != b->count || a->featureMask != b->featureMask )
	{
		return false;
	}
	if( a->path == LLP_LIST && a->count == 0 )
	{
		return true;
	}
	return a->first == b->first;
}

/*
=========================================================================================

DEPTH BUFFER RENDERING

=========================================================================================
*/

/*
==================
idRenderBackend::FillDepthBufferGeneric
==================
*/
void idRenderBackend::FillDepthBufferGeneric( const drawSurf_t* const* drawSurfs, int numDrawSurfs )
{
	for( int i = 0; i < numDrawSurfs; i++ )
	{
		const drawSurf_t* drawSurf = drawSurfs[i];
		const idMaterial* shader = drawSurf->material;

		// translucent surfaces don't put anything in the depth buffer and don't
		// test against it, which makes them fail the mirror clip plane operation
		if( shader->Coverage() == MC_TRANSLUCENT )
		{
			continue;
		}

		// get the expressions for conditionals / color / texcoords
		const float* regs = drawSurf->shaderRegisters;

		// if all stages of a material have been conditioned off, don't do anything
		int stage = 0;
		for( ; stage < shader->GetNumStages(); stage++ )
		{
			const shaderStage_t* pStage = shader->GetStage( stage );
			// check the stage enable condition
			if( regs[ pStage->conditionRegister ] != 0 )
			{
				break;
			}
		}

		if( stage == shader->GetNumStages() )
		{
			continue;
		}

		// change the matrix if needed
		if( drawSurf->space != currentSpace )
		{
			RB_SetMVP( drawSurf->space->mvp );

			currentSpace = drawSurf->space;
		}

		uint64 surfGLState = depthFillMask;		// TRACK J ( WP-J17 ): 0 but in a multisampled main view's single-sampled prepass

		// set polygon offset if necessary
		if( shader->TestMaterialFlag( MF_POLYGONOFFSET ) )
		{
			surfGLState |= GLS_POLYGON_OFFSET;
			GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * shader->GetPolygonOffset() );
		}

		// subviews will just down-modulate the color buffer
		idVec4 color;
		if( shader->GetSort() == SS_SUBVIEW )
		{
			surfGLState |= GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ZERO | GLS_DEPTHFUNC_LESS;
			color[0] = 1.0f;
			color[1] = 1.0f;
			color[2] = 1.0f;
			color[3] = 1.0f;
		}
		else
		{
			// others just draw black
			color[0] = 0.0f;
			color[1] = 0.0f;
			color[2] = 0.0f;
			color[3] = 1.0f;
		}

		renderLog.OpenBlock( shader->GetName(), colorMdGrey );

		const bool woundedSurf = R_SurfaceIsWounded( drawSurf );
		bool drawSolid = false;
		if( shader->Coverage() == MC_OPAQUE )
		{
			drawSolid = true;
		}
		else if( shader->Coverage() == MC_PERFORATED )
		{
			// we may have multiple alpha tested stages
			// if the only alpha tested stages are condition register omitted,
			// draw a normal opaque surface
			bool didDraw = false;

			// perforated surfaces may have multiple alpha tested stages
			for( stage = 0; stage < shader->GetNumStages(); stage++ )
			{
				const shaderStage_t* pStage = shader->GetStage( stage );

				if( !pStage->hasAlphaTest )
				{
					continue;
				}

				// check the stage enable condition
				if( regs[ pStage->conditionRegister ] == 0 )
				{
					continue;
				}

				// if we at least tried to draw an alpha tested stage,
				// we won't draw the opaque surface
				didDraw = true;

				// set the alpha modulate
				color[3] = regs[ pStage->color.registers[3] ];

				// skip the entire stage if alpha would be black
				if( color[3] <= 0.0f )
				{
					continue;
				}

				uint64 stageGLState = surfGLState;

				// set privatePolygonOffset if necessary
				if( pStage->privatePolygonOffset )
				{
					GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * pStage->privatePolygonOffset );
					stageGLState |= GLS_POLYGON_OFFSET;
				}

				GL_Color( color );

				idVec4 alphaTestValue( regs[ pStage->alphaTestRegister ] );
				// ---- TRACK J ( WP-J17 ): in a multisampled main view's prepass the alpha test becomes alpha to coverage ( a program
				// variant that sharpens the alpha to the edge, and the pipeline's coverage from it ), so the cut-out edges of grates
				// and foliage take MSAA's samples, and every later pass draws them depth-equal ----
				const bool alphaToCoverage = msaaActive && r_msaaAlphaToCoverage.GetBool() && shader->GetSort() != SS_SUBVIEW && alphaTestValue.x > 0.0f;
				if( alphaToCoverage )
				{
					stageGLState |= GLS_ALPHA_TO_COVERAGE;
				}
				// ---- END TRACK J ----
				GL_State( stageGLState );
				SetFragmentParm( RENDERPARM_ALPHA_TEST, alphaTestValue.ToFloatPtr() );

				const bool useWind = !woundedSurf && !drawSurf->jointCache && r_windSway.GetBool() && shader->HasWindSway();
				RB_SetWindSwayParms( drawSurf, useWind ? shader : NULL );
				if( woundedSurf )
				{
					renderProgManager.BindShader_TextureVertexColorWound( drawSurf->jointCache != 0, alphaToCoverage );
				}
				else if( alphaToCoverage )
				{
					// TRACK J ( WP-J17 ) + WP-RR9
					if( drawSurf->jointCache )
					{
						renderProgManager.BindShader_TextureVertexColorSkinnedA2C();
					}
					else if( useWind )
					{
						renderProgManager.BindShader_TextureVertexColorA2CWindSway();
					}
					else
					{
						renderProgManager.BindShader_TextureVertexColorA2C();
					}
				}
				else if( drawSurf->jointCache )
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

				RB_SetVertexColorParms( SVC_IGNORE );

				// bind the texture
				GL_SelectTexture( 0 );
				pStage->texture.image->Bind();

				// set texture matrix and texGens
				PrepareStageTexturing( pStage, drawSurf );

				// must render with less-equal for Z-Cull to work properly
				assert( ( GL_GetCurrentState() & GLS_DEPTHFUNC_BITS ) == GLS_DEPTHFUNC_LESS );

				// draw it
				DrawElementsWithCounters( drawSurf );

				// clean up
				FinishStageTexturing( pStage, drawSurf );

				// unset privatePolygonOffset if necessary
				if( pStage->privatePolygonOffset )
				{
					GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * shader->GetPolygonOffset() );
				}
			}

			if( !didDraw )
			{
				drawSolid = true;
			}
		}

		// draw the entire surface solid
		if( drawSolid )
		{
			if( shader->GetSort() == SS_SUBVIEW )
			{
				if( drawSurf->jointCache )
				{
					renderProgManager.BindShader_ColorSkinned();
				}
				else
				{
					renderProgManager.BindShader_Color();
				}
				GL_Color( color );
				GL_State( surfGLState );
			}
			else
			{
				const bool useWind = !woundedSurf && !drawSurf->jointCache && r_windSway.GetBool() && shader->HasWindSway();
				RB_SetWindSwayParms( drawSurf, useWind ? shader : NULL );
				if( woundedSurf )
				{
					renderProgManager.BindShader_DepthWound( drawSurf->jointCache != 0 );
				}
				else if( drawSurf->jointCache )
				{
					renderProgManager.BindShader_DepthSkinned();
				}
				else if( useWind )
				{
					renderProgManager.BindShader_DepthWindSway();
				}
				else
				{
					renderProgManager.BindShader_Depth();
				}
				GL_State( surfGLState | GLS_ALPHAMASK );
			}

			// must render with less-equal for Z-Cull to work properly
			assert( ( GL_GetCurrentState() & GLS_DEPTHFUNC_BITS ) == GLS_DEPTHFUNC_LESS );

			// draw it
			DrawElementsWithCounters( drawSurf );
		}

		renderLog.CloseBlock();
	}

	SetFragmentParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );
}

/*
=====================
idRenderBackend::FillDepthBufferFast

Optimized fast path code.

If there are subview surfaces, they must be guarded in the depth buffer to allow
the mirror / subview to show through underneath the current view rendering.

Surfaces with perforated shaders need the full shader setup done, but should be
drawn after the opaque surfaces.

The bulk of the surfaces should be simple opaque geometry that can be drawn very rapidly.

If there are no subview surfaces, we could clear to black and use fast-Z rendering
on the 360.
=====================
*/
void idRenderBackend::FillDepthBufferFast( drawSurf_t** drawSurfs, int numDrawSurfs, bool reuseInstBatches )
{
	if( numDrawSurfs == 0 )
	{
		return;
	}

	// if we are just doing 2D rendering, no need to fill the depth buffer
	if( viewDef->viewEntitys == NULL )
	{
		return;
	}

	//OPTICK_EVENT( "Render_FillDepthBufferFast" );

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "Render_FillDepthBufferFast" );

	// TRACK J ( WP-J17 ): a multisampled main view's prepass is timed as a block of its own
	const renderLogMainBlock_t depthBlock = msaaActive ? MRB_MSAA_DEPTH : MRB_FILL_DEPTH_BUFFER;
	renderLog.OpenMainBlock( depthBlock );
	renderLog.OpenBlock( "Render_FillDepthBufferFast", colorBlue );

	// force MVP change on first surface
	currentSpace = NULL;

	// draw all the subview surfaces, which will already be at the start of the sorted list,
	// with the general purpose path
	GL_State( GLS_DEFAULT | depthFillMask );		// TRACK J ( WP-J17 ): the mask is 0 but in a multisampled main view's single-sampled prepass

	int	surfNum;
	for( surfNum = 0; surfNum < numDrawSurfs; surfNum++ )
	{
		if( drawSurfs[surfNum]->material->GetSort() != SS_SUBVIEW )
		{
			break;
		}

		FillDepthBufferGeneric( &drawSurfs[surfNum], 1 );
	}

	//puncho - stack (2R R4.3): one pointer for every surface of the view, from the back end's own list. It was taken
	// from the main thread's stack: half of its 1 MiB for a view of 65,536 surfaces. The list grows by doubling
	if( numDrawSurfs > perforatedScratch.Num() )
	{
		perforatedScratch.SetNum( idMath::CeilPowerOfTwo( Max( numDrawSurfs, 1024 ) ) );
	}
	const drawSurf_t** perforatedSurfaces = perforatedScratch.Ptr();
	int numPerforatedSurfaces = 0;

	// draw all the opaque surfaces and build up a list of perforated surfaces that
	// we will defer drawing until all opaque surfaces are done
	GL_State( GLS_DEFAULT | depthFillMask );		// TRACK J ( WP-J17 )

	const bool weaponFirst = r_depthOnlyPrepass.GetBool();
	const bool depthOnlyOpaque = weaponFirst
		&& ( ( msaaActive && msaaDepthOnlyEligible && globalFramebuffers.msaaDepthFBO != NULL )
			 || ( !msaaActive && ( depthFillMask == ( GLS_COLORMASK | GLS_ALPHAMASK ) || hdrDepthOnlyEligible ) && globalFramebuffers.hdrDepthFBO != NULL ) );
	Framebuffer* restoreFBO = Framebuffer::GetActiveFramebuffer();
	Framebuffer* depthOnlyFBO = msaaActive ? globalFramebuffers.msaaDepthFBO : globalFramebuffers.hdrDepthFBO;
	bool depthOnlyBound = false;

	// WP-RR9 + OA-05: O(N) cross-entity opaque depth instancing scan + persistent mapped ring upload.
	// Keeps single-instance entities and worldSpace unmarked so RB_JoinTouching remains 100% intact.
	// When reuseInstBatches is true (MSAA Pass-2), reuse Pass-1's depthInstMarked/depthInstBatches directly.
	const bool useWindSway = r_windSway.GetBool();
	const bool canReuseBatches = reuseInstBatches && ( depthInstMarked.Num() >= numDrawSurfs )
								 && ( depthInstBatches.Num() == 0 || currentDepthInstanceBuffer != nullptr );
	if( !canReuseBatches )
	{
		depthInstBatches.SetNum( 0 );
		depthInstanceStaging.SetNum( 0 );
		if( numDrawSurfs > depthInstMarked.Num() )
		{
			depthInstMarked.SetNum( idMath::CeilPowerOfTwo( Max( numDrawSurfs, 1024 ) ) );
		}
		if( surfNum < numDrawSurfs )
		{
			memset( depthInstMarked.Ptr() + surfNum, 0, ( size_t )( numDrawSurfs - surfNum ) );
		}
	}

	if( !canReuseBatches && r_depthShadowInstancing.GetBool() && ( numDrawSurfs - surfNum ) >= 8 && depthInstanceFrameOffset < MAX_DEPTH_INSTANCES )
	{
		const int remSurfs = numDrawSurfs - surfNum;
		if( numDrawSurfs > depthInstNext.Num() )
		{
			depthInstNext.SetNum( idMath::CeilPowerOfTwo( Max( numDrawSurfs, 1024 ) ) );
		}
		const int tableSize = idMath::CeilPowerOfTwo( Max( 256, remSurfs * 2 ) );
		depthInstHashHeads.SetNum( tableSize );
		memset( depthInstHashHeads.Ptr(), -1, ( size_t )tableSize * sizeof( int ) );
		depthInstBucketRep.SetNum( 0 );
		depthInstBucketCount.SetNum( 0 );

		auto keysMatch = [&]( const drawSurf_t* a, const drawSurf_t* b ) -> bool
		{
			if( a->ambientCache != b->ambientCache || a->indexCache != b->indexCache || a->numIndexes != b->numIndexes )
			{
				return false;
			}
			const idMaterial* ma = a->material;
			const idMaterial* mb = b->material;
			if( useWindSway )
			{
				const bool wa = ma->HasWindSway();
				const bool wb = mb->HasWindSway();
				if( wa != wb )
				{
					return false;
				}
				if( wa && ( ma->GetWindSwayMode() != mb->GetWindSwayMode()
						|| memcmp( ma->GetWindSwayParms().ToFloatPtr(), mb->GetWindSwayParms().ToFloatPtr(), sizeof( idVec4 ) ) != 0 ) )
				{
					return false;
				}
			}
			return true;
		};

		const int tableMask = tableSize - 1;
		for( int i = surfNum; i < numDrawSurfs; i++ )
		{
			const drawSurf_t* s = drawSurfs[i];
			if( s == NULL || s->numIndexes <= 0 || s->material == NULL || s->space == NULL
					|| R_IsWorldBrushSpace( viewDef, s->space )
					|| s->jointCache != 0 || s->gxBufferHandle != 0
					|| s->space->weaponDepthHack || s->space->modelDepthHack != 0.0f
					|| s->extraGLState != 0
					|| s->ambientCache == 0 || s->indexCache == 0 )
			{
				continue;
			}
			const idMaterial* mat = s->material;
			if( mat->Coverage() != MC_OPAQUE || mat->TestMaterialFlag( MF_POLYGONOFFSET ) || mat->GetSort() == SS_SUBVIEW || R_SurfaceIsWounded( s ) )
			{
				continue;
			}

			const uint64 windKey = useWindSway ? mat->GetWindSwayKey() : 0ull;
			uint64 h = 14695981039346656037ull;
			h = ( h ^ ( uint64 )s->ambientCache ) * 1099511628211ull;
			h = ( h ^ ( uint64 )s->indexCache ) * 1099511628211ull;
			h = ( h ^ ( uint64 )( uint32 )s->numIndexes ) * 1099511628211ull;
			h = ( h ^ windKey ) * 1099511628211ull;
			h ^= ( h >> 33 );

			int slot = ( int )( h & ( uint64 )tableMask );
			int foundBucket = -1;
			while( depthInstHashHeads[slot] != -1 )
			{
				const int b = depthInstHashHeads[slot];
				if( keysMatch( drawSurfs[depthInstBucketRep[b]], s ) )
				{
					foundBucket = b;
					break;
				}
				slot = ( slot + 1 ) & tableMask;
			}
			if( foundBucket >= 0 )
			{
				depthInstNext[i] = depthInstBucketRep[foundBucket];
				depthInstBucketRep[foundBucket] = i;
				depthInstBucketCount[foundBucket]++;
			}
			else
			{
				const int b = depthInstBucketCount.Num();
				depthInstHashHeads[slot] = b;
				depthInstBucketRep.Append( i );
				depthInstBucketCount.Append( 1 );
				depthInstNext[i] = -1;
			}
		}

		for( int b = 0; b < depthInstBucketCount.Num(); b++ )
		{
			const uint32_t cnt = ( uint32_t )depthInstBucketCount[b];
			if( cnt < 8u )
			{
				continue;
			}
			if( depthInstanceFrameOffset + ( uint32_t )depthInstanceStaging.Num() + cnt > MAX_DEPTH_INSTANCES )
			{
				continue;
			}

			const int headIdx = depthInstBucketRep[b];
			const drawSurf_t* repSurf = drawSurfs[headIdx];
			depthInstBatch_t batch;
			batch.repSurf = repSurf;
			batch.baseInstance = depthInstanceFrameOffset + ( uint32_t )depthInstanceStaging.Num();
			batch.count = cnt;
			batch.hasWindSway = useWindSway && repSurf->material->HasWindSway();

			for( int idx = headIdx; idx != -1; idx = depthInstNext[idx] )
			{
				depthInstMarked[idx] = 1;
				const drawSurf_t* instSurf = drawSurfs[idx];
				const idRenderMatrix& mvp = instSurf->space->mvp;
				depthInstance_t inst;
				inst.mvpX.Set( mvp[0][0], mvp[0][1], mvp[0][2], mvp[0][3] );
				inst.mvpY.Set( mvp[1][0], mvp[1][1], mvp[1][2], mvp[1][3] );
				inst.mvpZ.Set( mvp[2][0], mvp[2][1], mvp[2][2], mvp[2][3] );
				inst.mvpW.Set( mvp[3][0], mvp[3][1], mvp[3][2], mvp[3][3] );
				if( batch.hasWindSway )
				{
					RB_ComputeWindDirPhaseOS( viewDef, instSurf->space, inst.windDirPhaseOS );
				}
				else
				{
					inst.windDirPhaseOS.Zero();
				}
				depthInstanceStaging.Append( inst );
			}
			depthInstBatches.Append( batch );
		}

		if( depthInstanceStaging.Num() > 0 )
		{
			if( EnsureDepthInstanceBuffer() )
			{
				UploadDepthInstances( depthInstanceFrameOffset, depthInstanceStaging.Ptr(), ( uint32_t )depthInstanceStaging.Num() );
				depthInstanceFrameOffset += ( uint32_t )depthInstanceStaging.Num();
			}
			else
			{
				// Allocation failed: unmark so surfaces draw normally
				memset( depthInstMarked.Ptr() + surfNum, 0, ( size_t )( numDrawSurfs - surfNum ) );
				depthInstBatches.SetNum( 0 );
			}
		}
	}

	auto drawOpaqueRun = [&]( int& idx, const drawSurf_t* surf, bool onlyWeapon )
	{
		if( depthOnlyOpaque && !depthOnlyBound )
		{
			depthOnlyFBO->Bind();
			ResetGraphicsStateCache();
			GL_State( GLS_DEFAULT );
			depthOnlyBound = true;
			currentSpace = NULL;
		}

		// set mvp matrix
		if( surf->space != currentSpace )
		{
			RB_SetMVP( surf->space->mvp );
			currentSpace = surf->space;
		}

		renderLog.OpenBlock( surf->material->GetName(), colorMdGrey );

		const bool surfWind = !surf->jointCache && useWindSway && surf->material->HasWindSway();
		const bool surfWorldBrushMode1 = ( surfWind && surf->material->GetWindSwayMode() == 1 && R_IsWorldBrushSpace( viewDef, surf->space ) );
		const float surfWorldBaseZ = surfWorldBrushMode1 ? RB_ComputeWindWorldBaseZ( surf ) : 0.0f;
		RB_SetWindSwayParms( surf, surfWind ? surf->material : NULL );
		if( depthOnlyOpaque )
		{
			if( surf->jointCache )
			{
				renderProgManager.BindShader_DepthOnlySkinned();
			}
			else if( surfWind )
			{
				renderProgManager.BindShader_DepthOnlyWindSway();
			}
			else
			{
				renderProgManager.BindShader_DepthOnly();
			}
		}
		else
		{
			if( surf->jointCache )
			{
				renderProgManager.BindShader_DepthSkinned();
			}
			else if( surfWind )
			{
				renderProgManager.BindShader_DepthWindSway();
			}
			else
			{
				renderProgManager.BindShader_Depth();
			}
		}

		// must render with less-equal for Z-Cull to work properly
		assert( ( GL_GetCurrentState() & GLS_DEPTHFUNC_BITS ) == GLS_DEPTHFUNC_LESS );

		// track F ( F7k ): with the next opaque surfaces of its static vertex block whose indexes touch, as one draw;
		// WP-RR9: break on instanced members or differing wind-sway parms so single-entity RB_JoinTouching stays exact.
		const uint64 surfWindKey = surfWind ? surf->material->GetWindSwayKey() : 0ull;
		vertCacheHandle_t runIndexCache = surf->indexCache;
		int runNumIndexes = surf->numIndexes;
		while( idx + 1 < numDrawSurfs )
		{
			const drawSurf_t* next = drawSurfs[ idx + 1 ];
			const materialCoverage_t nextCoverage = next->material->Coverage();
			if( depthInstMarked[ idx + 1 ] != 0
					|| nextCoverage == MC_TRANSLUCENT || nextCoverage == MC_PERFORATED || R_SurfaceIsWounded( next )
					|| ( weaponFirst && ( ( bool )next->space->weaponDepthHack != onlyWeapon ) )
					|| ( useWindSway && ( next->material->GetWindSwayKey() != surfWindKey ) )
					|| ( surfWorldBrushMode1 && RB_ComputeWindWorldBaseZ( next ) != surfWorldBaseZ )
					|| !RB_JoinTouching( surf, runIndexCache, runNumIndexes, next ) )
			{
				break;
			}
			idx++;
		}

		// draw it solid
		if( runNumIndexes != surf->numIndexes )
		{
			drawSurf_t joined = *surf;
			joined.indexCache = runIndexCache;
			joined.numIndexes = runNumIndexes;
			DrawElementsWithCounters( &joined );
		}
		else
		{
			DrawElementsWithCounters( surf );
		}

		renderLog.CloseBlock();
	};

	// M2: draw weaponDepthHack opaque surfaces first for early-Z occlusion of background world
	if( weaponFirst )
	{
		for( int wNum = surfNum; wNum < numDrawSurfs; wNum++ )
		{
			const drawSurf_t* surf = drawSurfs[ wNum ];
			const materialCoverage_t cov = surf->material->Coverage();
			if( !surf->space->weaponDepthHack || cov == MC_TRANSLUCENT || cov == MC_PERFORATED || R_SurfaceIsWounded( surf ) )
			{
				continue;
			}
			drawOpaqueRun( wNum, surf, true );
		}
	}

	// continue checking past the subview surfaces
	for( ; surfNum < numDrawSurfs; surfNum++ )
	{
		const drawSurf_t* surf = drawSurfs[ surfNum ];
		const idMaterial* shader = surf->material;

		// translucent surfaces don't put anything in the depth buffer
		if( shader->Coverage() == MC_TRANSLUCENT )
		{
			continue;
		}
		if( shader->Coverage() == MC_PERFORATED || R_SurfaceIsWounded( surf ) )
		{
			// save for later drawing
			perforatedSurfaces[ numPerforatedSurfaces ] = surf;
			numPerforatedSurfaces++;
			continue;
		}
		if( weaponFirst && surf->space->weaponDepthHack )
		{
			continue;
		}
		if( depthInstMarked[ surfNum ] != 0 )
		{
			continue;
		}

		drawOpaqueRun( surfNum, surf, false );
	}

	// WP-RR9: draw cross-entity instanced opaque depth batches
	if( depthInstBatches.Num() > 0 )
	{
		if( depthOnlyOpaque && !depthOnlyBound )
		{
			depthOnlyFBO->Bind();
			ResetGraphicsStateCache();
			GL_State( GLS_DEFAULT );
			depthOnlyBound = true;
		}
		for( int b = 0; b < depthInstBatches.Num(); b++ )
		{
			const depthInstBatch_t& batch = depthInstBatches[b];
			renderLog.OpenBlock( batch.repSurf->material->GetName(), colorMdGrey );
			if( batch.hasWindSway )
			{
				RB_SetWindSwayParms( batch.repSurf, batch.repSurf->material );
				if( depthOnlyOpaque )
				{
					renderProgManager.BindShader_DepthOnlyInstancedWindSway();
				}
				else
				{
					renderProgManager.BindShader_DepthInstancedWindSway();
				}
			}
			else
			{
				if( depthOnlyOpaque )
				{
					renderProgManager.BindShader_DepthOnlyInstanced();
				}
				else
				{
					renderProgManager.BindShader_DepthInstanced();
				}
			}
			DrawElementsWithCountersInstanced( batch.repSurf, batch.baseInstance, batch.count, false );
			renderLog.CloseBlock();
		}
		currentSpace = NULL;
	}

	if( depthOnlyBound )
	{
		restoreFBO->Bind();
		ResetGraphicsStateCache();
		currentSpace = NULL;
		GL_State( GLS_DEFAULT | depthFillMask );
	}

	// draw all perforated surfaces with the general code path
	if( numPerforatedSurfaces > 0 )
	{
		const uint64 savedDepthFillMask = depthFillMask;
		if( depthOnlyOpaque && msaaActive )
		{
			// MSAA color was cleared to (0,0,0,1); mask color/alpha writes so A2C retains attachment 0 without color overwrite
			depthFillMask = GLS_COLORMASK | GLS_ALPHAMASK;
		}
		FillDepthBufferGeneric( perforatedSurfaces, numPerforatedSurfaces );
		depthFillMask = savedDepthFillMask;
	}

	renderLog.CloseBlock();
	renderLog.CloseMainBlock( depthBlock );
}

// ---- TRACK K ( WP-K4 ): a material the keyword "ssr" may take ( Material.cpp drops it otherwise ): one bump stage, one
// interaction. ssrCensus counts only such materials, as if each had the word ----
static bool R_SsrOneInteraction( const idMaterial* material )
{
	int counts[3] = { 0, 0, 0 };
	for( int i = 0; i < material->GetNumStages(); i++ )
	{
		const stageLighting_t lighting = material->GetStage( i )->lighting;
		counts[0] += ( lighting == SL_BUMP ) ? 1 : 0;
		counts[1] += ( lighting == SL_DIFFUSE ) ? 1 : 0;
		counts[2] += ( lighting == SL_SPECULAR ) ? 1 : 0;
	}
	return counts[0] <= 1 && counts[1] <= 1 && counts[2] <= 1;
}
// ---- TRACK K end ----

// ---- WP-R0 ( Wave 1A ): keep G-buffer normal blending and skipped-draw counting uniform across the stage loop ----
static bool RB_InteractionWillDraw( const drawInteraction_t* din )
{
	if( din->bumpImage == NULL )
	{
		return false;
	}
	const idImage* diffImg = din->diffuseImage;
	const idImage* specImg = din->specularImage;
	idVec4 specCol = din->specularColor;
	if( r_skipDiffuse.GetInteger() == 3 )
	{
		diffImg = globalImages->redClayImage;
		specImg = globalImages->plasticSpecImage;
		specCol = colorWhite;
	}
	else if( r_skipDiffuse.GetInteger() == 2 )
	{
		diffImg = globalImages->whiteImage;
	}
	else if( diffImg == NULL || r_skipDiffuse.GetInteger() > 0 )
	{
		diffImg = globalImages->blackDiffuseImage;
	}
	if( R_IsFallbackSpecular( specImg ) || r_skipSpecular.GetBool() || ( din->vLight && din->vLight->lightShader->IsAmbientLight() ) )
	{
		specImg = globalImages->defaultRmaoImage;
		specCol.Zero();
	}
	const bool diffuseIsBlack = ( diffImg == globalImages->blackImage )
								|| ( ( din->diffuseColor[0] <= 0 ) && ( din->diffuseColor[1] <= 0 ) && ( din->diffuseColor[2] <= 0 ) );
	const bool specularIsBlack = R_IsFallbackSpecular( specImg )
								 || ( ( specCol[0] <= 0 ) && ( specCol[1] <= 0 ) && ( specCol[2] <= 0 ) );
	return !( diffuseIsBlack && specularIsBlack );
}

bool idRenderBackend::IsComplementVertexBlend( const idMaterial* mat, const float* regs, const idVec4& diffuseColor, const idVec4& specularColor )
{
	// Fast pre-check: only SL_DIFFUSE / SL_SPECULAR stages set sim.vertexColor, and returning true requires
	// both an SVC_MODULATE and an SVC_INVERSE_MODULATE stage. Skip the full stage simulation for ordinary materials.
	const int numStages = mat->GetNumStages();
	bool hasModulate = false;
	bool hasInverse = false;
	for( int s = 0; s < numStages; s++ )
	{
		const shaderStage_t* st = mat->GetStage( s );
		if( st->lighting != SL_DIFFUSE && st->lighting != SL_SPECULAR )
		{
			continue;
		}
		if( st->vertexColor == SVC_MODULATE )
		{
			hasModulate = true;
		}
		else if( st->vertexColor == SVC_INVERSE_MODULATE )
		{
			hasInverse = true;
		}
		if( hasModulate && hasInverse )
		{
			break;
		}
	}
	if( !hasModulate || !hasInverse )
	{
		return false;
	}

	drawInteraction_t sim = {};
	sim.diffuseColor.Set( 1.0f, 1.0f, 1.0f, 1.0f );
	sim.specularColor.Set( 0.0f, 0.0f, 0.0f, 0.0f );
	sim.vertexColor = SVC_IGNORE;

	int drawnCount = 0;
	bool sawModulate = false;
	bool sawInverse = false;
	bool allComplement = true;

	auto flushSim = [&]()
	{
		if( !RB_InteractionWillDraw( &sim ) )
		{
			return;
		}
		drawnCount++;
		if( sim.vertexColor == SVC_MODULATE )
		{
			sawModulate = true;
		}
		else if( sim.vertexColor == SVC_INVERSE_MODULATE )
		{
			sawInverse = true;
		}
		else
		{
			allComplement = false;
		}
	};

	for( int s = 0; s < mat->GetNumStages(); s++ )
	{
		const shaderStage_t* st = mat->GetStage( s );
		if( !regs[ st->conditionRegister ] )
		{
			continue;
		}
		switch( st->lighting )
		{
			case SL_BUMP:
				if( sim.bumpImage != NULL )
				{
					flushSim();
				}
				sim.bumpImage = st->texture.image;
				sim.diffuseImage = NULL;
				sim.specularImage = NULL;
				sim.specularColor.Zero();
				break;
			case SL_DIFFUSE:
				if( sim.diffuseImage != NULL )
				{
					flushSim();
				}
				sim.diffuseImage = st->texture.image;
				sim.vertexColor = st->vertexColor;
				SetupInteractionStage( st, regs, diffuseColor.ToFloatPtr(), sim.diffuseMatrix, sim.diffuseColor.ToFloatPtr() );
				break;
			case SL_SPECULAR:
				if( sim.specularImage != NULL )
				{
					flushSim();
				}
				sim.specularImage = st->texture.image;
				sim.vertexColor = st->vertexColor;
				SetupInteractionStage( st, regs, specularColor.ToFloatPtr(), sim.specularMatrix, sim.specularColor.ToFloatPtr() );
				break;
			default:
				break;
		}
	}
	flushSim();
	return drawnCount == 2 && allComplement && sawModulate && sawInverse;
}

void idRenderBackend::SetGBufferInteractionState( const drawInteraction_t& din, bool gbufNormalFix, bool hasComplementBlend, int& gbufInteractionNum, bool mergeDepthWrite, bool dualLayerSurf )
{
	const bool willDraw = dualLayerSurf || RB_InteractionWillDraw( &din );
	if( gbufNormalFix )
	{
		if( willDraw )
		{
			if( mergeDepthWrite && gbufInteractionNum == 0 )
			{
				// WP-RR5 5C: primary interaction writes single-sampled _currentDepth and overwrites _currentNormals
				GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHFUNC_LESS );
			}
			else if( gbufInteractionNum == 0 || !hasComplementBlend )
			{
				// interaction 0 always overwrites the G-buffer clear; only a complementary
				// vertex-blend surface adds its later interactions ( the shader weights them )
				GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );
			}
			else
			{
				GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );
			}
		}
	}
	else if( din.vertexColor == SVC_IGNORE )
	{
		GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );
	}
	else
	{
		// RB: this is a bit hacky: use additive blending to blend the normals
		GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );
	}
	if( !gbufNormalFix || willDraw )
	{
		gbufInteractionNum++;
	}
}

/*
==================
idRenderBackend::GbufferOpaqueWillDraw

WP-RR5 5C: exact classification matching AmbientPass(fillGbuffer=true) + DrawSingleInteraction
(when !ssrCensusView && !forwardTranslucent). Returns true iff AmbientPass will emit at least
one draw call for this surface into _currentNormals/_currentDepth.
==================
*/
bool idRenderBackend::GbufferOpaqueWillDraw( const drawSurf_t* surf, const idVec4& diffuseColor, const idVec4& specularColor )
{
	const idMaterial* mat = surf->material;
	const float* regs = surf->shaderRegisters;
	const int numStages = mat->GetNumStages();

	// if all stages are conditioned off (or 0 stages), AmbientPass skips this surface
	int stage = 0;
	for( ; stage < numStages; stage++ )
	{
		const shaderStage_t* pStage = mat->GetStage( stage );
		if( regs[ pStage->conditionRegister ] != 0 )
		{
			break;
		}
	}
	if( stage == numStages )
	{
		return false;
	}

	// dual-layer & opaque flowmap surfaces always draw in DrawSingleInteraction (substituting flatNormalMap if needed)
	bool dlDecalTmp = false;
	const decalProjRuntime_t* dlRtTmp = NULL;
	if( R_DualLayerDrawActive( viewDef, surf, dlDecalTmp, dlRtTmp ) || R_FlowMapDrawActive( viewDef, surf ) )
	{
		return true;
	}

	// fast-path eligible surfaces always draw in DrawSingleInteraction
	if( mat->GetFastPathBumpImage() && !r_skipInteractionFastPath.GetBool() && mat->GetAnisotropy() == 0.0f
		&& !r_pbrDebug.GetBool()
		&& !( shadingRetroView && mat->TestMaterialFlag( MF_RETROREFLECTIVE ) && mat->GetRetroWeight() > 0.0f )
		&& !mat->HasRetroEyeGlow()
		&& !R_SurfaceIsWounded( surf )
		&& !( r_slotMode.GetInteger() > 0 && mat->HasActiveSlotFamily() )
		&& !( ( r_sss.GetBool() || r_transmission.GetBool() ) && mat->TestMaterialFlag( MF_SSS ) )
		&& !mat->HasMaterialSlots() )
	{
		return true;
	}

	// fast-reject materials with 0 active SL_BUMP stages (sky, emissive, GUI, unlit walls)
	bool hasBumpStage = false;
	for( int s = 0; s < numStages; s++ )
	{
		const shaderStage_t* st = mat->GetStage( s );
		if( st->lighting == SL_BUMP && regs[ st->conditionRegister ] != 0 )
		{
			hasBumpStage = true;
			break;
		}
	}
	if( !hasBumpStage )
	{
		return false;
	}

	// simulate the slow-path stage loop identically to AmbientPass
	drawInteraction_t sim = {};
	sim.diffuseColor.Set( 1.0f, 1.0f, 1.0f, 1.0f );
	sim.specularColor.Set( 0.0f, 0.0f, 0.0f, 0.0f );
	sim.vertexColor = SVC_IGNORE;

	for( int s = 0; s < numStages; s++ )
	{
		const shaderStage_t* st = mat->GetStage( s );
		if( !regs[ st->conditionRegister ] )
		{
			continue;
		}
		switch( st->lighting )
		{
			case SL_BUMP:
				if( sim.bumpImage != NULL && RB_InteractionWillDraw( &sim ) )
				{
					return true;
				}
				sim.bumpImage = st->texture.image;
				sim.diffuseImage = NULL;
				sim.specularImage = NULL;
				sim.specularColor.Zero();
				break;
			case SL_DIFFUSE:
				if( sim.diffuseImage != NULL && RB_InteractionWillDraw( &sim ) )
				{
					return true;
				}
				sim.diffuseImage = st->texture.image;
				sim.vertexColor = st->vertexColor;
				SetupInteractionStage( st, regs, diffuseColor.ToFloatPtr(), sim.diffuseMatrix, sim.diffuseColor.ToFloatPtr() );
				break;
			case SL_SPECULAR:
				if( sim.specularImage != NULL && RB_InteractionWillDraw( &sim ) )
				{
					return true;
				}
				sim.specularImage = st->texture.image;
				sim.vertexColor = st->vertexColor;
				SetupInteractionStage( st, regs, specularColor.ToFloatPtr(), sim.specularMatrix, sim.specularColor.ToFloatPtr() );
				break;
			default:
				break;
		}
	}

	return RB_InteractionWillDraw( &sim );
}

/*
==================
idRenderBackend::FillDepthAndGbufferMerged

WP-RR5 5C (RR-D2): 4-subpass hole-free merge of MSAA single-sampled Pass-2 depth prepass
and G-buffer normals fill:
  Pass A (MRB_FILL_DEPTH_BUFFER, if needed): SS_SUBVIEW + non-G-buffer opaque & perforated depth.
  Pass B (MRB_FILL_GEOMETRY_BUFFER): clear _currentNormals + merged depth/normal fill for G-buffer opaque.
  Pass C (inside MRB_FILL_GEOMETRY_BUFFER, if perforated): alpha-tested depth fill on hdrFBO.
  Pass D (inside MRB_FILL_GEOMETRY_BUFFER, if perforated): EQUAL G-buffer fill for perforated (no clear).
Caller must have hdrFBO bound and msaaActive == false. Restores hdrFBO and depthFillMask = 0 on exit.
==================
*/
void idRenderBackend::FillDepthAndGbufferMerged( drawSurf_t** drawSurfs, int numDrawSurfs )
{
	if( numDrawSurfs == 0 || viewDef->viewEntitys == NULL )
	{
		return;
	}

	const float lightScale = R_LightScaleForView( viewDef );
	const idVec4 diffuseColor = colorWhite * lightScale;
	const idVec4 specularColor = diffuseColor;
	const bool weaponFirst = r_depthOnlyPrepass.GetBool();

	int subviewEnd = 0;
	for( ; subviewEnd < numDrawSurfs; subviewEnd++ )
	{
		if( drawSurfs[subviewEnd]->material->GetSort() != SS_SUBVIEW )
		{
			break;
		}
	}

	if( numDrawSurfs > perforatedScratch.Num() )
	{
		perforatedScratch.SetNum( idMath::CeilPowerOfTwo( Max( numDrawSurfs, 1024 ) ) );
	}
	if( numDrawSurfs > gbufOpaqueScratch.Num() )
	{
		gbufOpaqueScratch.SetNum( idMath::CeilPowerOfTwo( Max( numDrawSurfs, 1024 ) ) );
	}
	const drawSurf_t** litPerforated = perforatedScratch.Ptr();
	int numLitPerforated = 0;
	const drawSurf_t** gbufOpaque = gbufOpaqueScratch.Ptr();
	int numGbufOpaque = 0;
	nonGbufOpaqueScratch.SetNum( 0 );
	nonGbufPerforatedScratch.SetNum( 0 );

	auto classifySurf = [&]( const drawSurf_t* surf )
	{
		const materialCoverage_t cov = surf->material->Coverage();
		if( cov == MC_TRANSLUCENT )
		{
			return;
		}
		const bool willDrawGbuf = GbufferOpaqueWillDraw( surf, diffuseColor, specularColor );
		if( cov == MC_PERFORATED || R_SurfaceIsWounded( surf ) )
		{
			if( willDrawGbuf )
			{
				litPerforated[ numLitPerforated++ ] = surf;
			}
			else
			{
				nonGbufPerforatedScratch.Append( surf );
			}
		}
		else
		{
			if( willDrawGbuf )
			{
				gbufOpaque[ numGbufOpaque++ ] = surf;
			}
			else
			{
				nonGbufOpaqueScratch.Append( surf );
			}
		}
	};

	// M2: weaponDepthHack surfaces first for early-Z occlusion of background world in both Pass A and Pass B
	if( weaponFirst )
	{
		for( int i = subviewEnd; i < numDrawSurfs; i++ )
		{
			const drawSurf_t* surf = drawSurfs[i];
			if( surf->space->weaponDepthHack )
			{
				classifySurf( surf );
			}
		}
	}
	for( int i = subviewEnd; i < numDrawSurfs; i++ )
	{
		const drawSurf_t* surf = drawSurfs[i];
		if( weaponFirst && surf->space->weaponDepthHack )
		{
			continue;
		}
		classifySurf( surf );
	}
	// If any SS_SUBVIEW surface has bump/interaction stages, draw it depth-EQUAL in Pass B against Pass A's depth
	for( int i = 0; i < subviewEnd; i++ )
	{
		const drawSurf_t* surf = drawSurfs[i];
		if( surf->material->Coverage() != MC_TRANSLUCENT && GbufferOpaqueWillDraw( surf, diffuseColor, specularColor ) )
		{
			gbufOpaque[ numGbufOpaque++ ] = surf;
		}
	}

	const int numNonGbufOpaque = nonGbufOpaqueScratch.Num();
	const int numNonGbufPerforated = nonGbufPerforatedScratch.Num();

	// ------------------------------------------------------------------
	// Pass A: SS_SUBVIEW + non-G-buffer opaque & perforated depth writers
	// Drawn BEFORE Pass B so _currentDepth has zero holes and lit walls behind
	// sky/emissive/monitors fail LESS in Pass B, preserving _currentNormals=(0,0,0,1).
	// ------------------------------------------------------------------
	if( subviewEnd > 0 || numNonGbufOpaque > 0 || numNonGbufPerforated > 0 )
	{
		OPTICK_GPU_EVENT( "Render_FillDepthNonGbuffer" );
		renderLog.OpenMainBlock( MRB_FILL_DEPTH_BUFFER );
		renderLog.OpenBlock( "Render_FillDepthNonGbuffer", colorBlue );

		depthFillMask = GLS_COLORMASK | GLS_ALPHAMASK;
		currentSpace = NULL;
		GL_State( GLS_DEFAULT | depthFillMask );

		if( subviewEnd > 0 )
		{
			FillDepthBufferGeneric( drawSurfs, subviewEnd );
		}

		if( numNonGbufOpaque > 0 )
		{
			const bool hasHdrDepthFBO = ( globalFramebuffers.hdrDepthFBO != NULL );
			if( hasHdrDepthFBO )
			{
				globalFramebuffers.hdrDepthFBO->Bind();
				ResetGraphicsStateCache();
				GL_State( GLS_DEFAULT );
			}
			else
			{
				GL_State( GLS_DEFAULT | depthFillMask );
			}
			currentSpace = NULL;

			const bool useWindSwayA = r_windSway.GetBool();
			const drawSurf_t* const* nonGbufPtr = nonGbufOpaqueScratch.Ptr();
			for( int idx = 0; idx < numNonGbufOpaque; idx++ )
			{
				const drawSurf_t* surf = nonGbufPtr[idx];
				if( surf->space != currentSpace )
				{
					RB_SetMVP( surf->space->mvp );
					currentSpace = surf->space;
				}

				renderLog.OpenBlock( surf->material->GetName(), colorMdGrey );

				const bool surfWind = !R_SurfaceIsWounded( surf ) && !surf->jointCache && useWindSwayA && surf->material->HasWindSway();
				const bool surfWorldBrushMode1 = ( surfWind && surf->material->GetWindSwayMode() == 1 && R_IsWorldBrushSpace( viewDef, surf->space ) );
				const float surfWorldBaseZ = surfWorldBrushMode1 ? RB_ComputeWindWorldBaseZ( surf ) : 0.0f;
				RB_SetWindSwayParms( surf, surfWind ? surf->material : NULL );
				if( hasHdrDepthFBO )
				{
					if( surf->jointCache )
					{
						renderProgManager.BindShader_DepthOnlySkinned();
					}
					else if( surfWind )
					{
						renderProgManager.BindShader_DepthOnlyWindSway();
					}
					else
					{
						renderProgManager.BindShader_DepthOnly();
					}
				}
				else
				{
					if( surf->jointCache )
					{
						renderProgManager.BindShader_DepthSkinned();
					}
					else if( surfWind )
					{
						renderProgManager.BindShader_DepthWindSway();
					}
					else
					{
						renderProgManager.BindShader_Depth();
					}
				}

				assert( ( GL_GetCurrentState() & GLS_DEPTHFUNC_BITS ) == GLS_DEPTHFUNC_LESS );

				const uint64 surfWindKey = surfWind ? surf->material->GetWindSwayKey() : 0ull;
				vertCacheHandle_t runIndexCache = surf->indexCache;
				int runNumIndexes = surf->numIndexes;
				while( idx + 1 < numNonGbufOpaque )
				{
					const drawSurf_t* next = nonGbufPtr[ idx + 1 ];
					if( R_SurfaceIsWounded( next )
							|| ( useWindSwayA && next->material->GetWindSwayKey() != surfWindKey )
							|| ( surfWorldBrushMode1 && RB_ComputeWindWorldBaseZ( next ) != surfWorldBaseZ )
							|| !RB_JoinTouching( surf, runIndexCache, runNumIndexes, next ) )
					{
						break;
					}
					idx++;
				}

				if( runNumIndexes != surf->numIndexes )
				{
					drawSurf_t joined = *surf;
					joined.indexCache = runIndexCache;
					joined.numIndexes = runNumIndexes;
					DrawElementsWithCounters( &joined );
				}
				else
				{
					DrawElementsWithCounters( surf );
				}

				renderLog.CloseBlock();
			}

			if( hasHdrDepthFBO )
			{
				globalFramebuffers.hdrFBO->Bind();
				ResetGraphicsStateCache();
				currentSpace = NULL;
			}
			GL_State( GLS_DEFAULT | depthFillMask );
		}

		if( numNonGbufPerforated > 0 )
		{
			FillDepthBufferGeneric( nonGbufPerforatedScratch.Ptr(), numNonGbufPerforated );
		}

		depthFillMask = 0;
		renderLog.CloseBlock();
		renderLog.CloseMainBlock( MRB_FILL_DEPTH_BUFFER );
	}

	// ------------------------------------------------------------------
	// Pass B (+ Pass C & Pass D for lit MC_PERFORATED) under one MRB_FILL_GEOMETRY_BUFFER
	// block so GPU timers accurately capture 100% of merged depth+gbuffer work without
	// nesting or double-opening RenderLog main blocks.
	// ------------------------------------------------------------------
	if( concurrencyStats )
	{
		MarkBackendPass( BP_GBUFFER );
	}
	OPTICK_GPU_EVENT( "Render_GeometryBufferMerged" );
	renderLog.OpenMainBlock( MRB_FILL_GEOMETRY_BUFFER );

	// Pass B: clear _currentNormals + merged LESS depth write & normal fill for opaque G-buffer surfaces
	AmbientPass( gbufOpaque, numGbufOpaque, true, 0, REFRACT_FILTER_NONE, false, true, true );
	ssrRoughSurf = false;

	// Pass C & Pass D: deferred lit MC_PERFORATED surfaces (early-Z occluded by Pass A + Pass B)
	if( numLitPerforated > 0 )
	{
		// Pass C: alpha-tested depth write into _currentDepth on hdrFBO
		renderLog.OpenBlock( "Render_PerforatedDepth", colorBlue );
		ResetGraphicsStateCache();
		currentSpace = NULL;
		depthFillMask = GLS_COLORMASK | GLS_ALPHAMASK;
		GL_State( GLS_DEFAULT | depthFillMask );
		FillDepthBufferGeneric( litPerforated, numLitPerforated );
		depthFillMask = 0;
		renderLog.CloseBlock();

		// Pass D: EQUAL G-buffer normal fill for lit perforated surfaces (keep cleared/filled normals!)
		AmbientPass( litPerforated, numLitPerforated, true, 0, REFRACT_FILTER_NONE, false, false, false );
		ssrRoughSurf = false;
	}

	renderLog.CloseMainBlock( MRB_FILL_GEOMETRY_BUFFER );
	ResetGraphicsStateCache();
}
// ---- END WP-R0 ----

static void RB_SetupForFastPathGBuffer( int& prevFillGbufferSvc )
{
	const idVec4 sMatrix( 1, 0, 0, 0 );
	const idVec4 tMatrix( 0, 1, 0, 0 );
	SetVertexParm( RENDERPARM_BUMPMATRIX_S, sMatrix.ToFloatPtr() );
	SetVertexParm( RENDERPARM_BUMPMATRIX_T, tMatrix.ToFloatPtr() );
	if( prevFillGbufferSvc != SVC_IGNORE )
	{
		RB_SetVertexColorParms( SVC_IGNORE );
		prevFillGbufferSvc = SVC_IGNORE;
	}
}

// RB begin

/*
=========================================================================================

AMBIENT PASS RENDERING

=========================================================================================
*/

// ---- TRACK F ( F4 ): the surfaces ForwardPass( translucent ) draws ----
/*
==================
R_ForwardTranslucentSurf

A view surface that ForwardPass( translucent ) draws: translucent, of sort SS_FAR or above, and listing lights ( the
frontend lists a translucent surface's lights only then, R_LightListTakePair ). The same test of the list as
DrawSingleInteraction's, after the material's, whose fields the loop reads anyway
==================
*/
static bool R_ForwardTranslucentSurf( const drawSurf_t* surf, bool listsActive, bool pprTransActive )
{
	if( surf == NULL || surf->material == NULL || surf->material->Coverage() != MC_TRANSLUCENT || surf->material->GetSort() < SS_FAR )
	{
		return false;
	}
	if( R_SurfaceUsesGlassPbr( surf ) && surf->material->GetGlassPbrParms().dirtMode == GLASS_DIRT_DIFFUSE )
	{
		return false;
	}
	if( listsActive && surf->lightList != NULL && surf->lightList->run != NULL )
	{
		return true;
	}
	return R_PprTranslucentSurf( surf, pprTransActive );
}
// ---- END TRACK F ----

/*
==================
idRenderBackend::AmbientPass
==================
*/
void idRenderBackend::AmbientPass( const drawSurf_t* const* drawSurfs, int numDrawSurfs, bool fillGbuffer,
								   const int stereoEye, const refractFilter_t refractFilter, const bool openMainBlock,
								   const bool mergeDepthWrite, const bool clearNormals )
{
	Framebuffer* previousFramebuffer = Framebuffer::GetActiveFramebuffer();

	if( numDrawSurfs == 0 && !( fillGbuffer && mergeDepthWrite && clearNormals ) )
	{
		return;
	}

	if( numDrawSurfs > 0 && !drawSurfs )
	{
		return;
	}

	// if we are just doing 2D rendering, no need to fill the depth buffer
	if( viewDef->viewEntitys == NULL )
	{
		return;
	}

	if( viewDef->renderView.rdflags & RDF_NOAMBIENT )
	{
		return;
	}

	// ---- TRACK J ( WP-J34 ): a probe capture fills no G-buffer ( nothing in it reads one ), as RDF_NOAMBIENT skipped it ----
	if( fillGbuffer && ( viewDef->renderView.rdflags & RDF_PROBECAPTURE ) )
	{
		return;
	}
	// ---- END TRACK J ----
	if( fillGbuffer && clearNormals )
	{
		R_BakeCountScreenPass( viewDef, BAKE_PASS_GBUFFER );		// TRACK J ( bake prep, step 5; Neon's review B3: a grid capture after bounce 1 fills it )
	}

	// track F ( F2 ): in a view with light lists this pass is the forward pass ( the lit surfaces' ambient term and
	// their listed lights in one draw ), timed as such: the HUD's Forward row
	// F4: and when ForwardPass( translucent ) draws the listed glass through this loop, a block of its own ( D70 )
	const renderLogMainBlock_t litBlock = forwardTranslucent ? MRB_FORWARD_TRANSLUCENT : ( ( viewDef->listsBuilt && ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) == 0 ) ? MRB_FORWARD_PASS : MRB_AMBIENT_PASS );
	if( openMainBlock )
	{
		renderLog.OpenMainBlock( fillGbuffer ? MRB_FILL_GEOMETRY_BUFFER : litBlock );
	}
	renderLog.OpenBlock( fillGbuffer ? ( mergeDepthWrite ? "Fill_GeometryBufferDepthMerged" : ( clearNormals ? "Fill_GeometryBuffer" : "Fill_GeometryBufferPerforated" ) ) : ( forwardTranslucent ? "Render_ForwardTranslucent" : "Render_AmbientPass" ), colorBlue );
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
	renderProgManager.SetUniformValue( RENDERPARM_WINDOWCOORD, windowCoordParm ); // rpWindowCoord

	if( fillGbuffer && clearNormals )
	{
		nvrhi::ITexture* normalsTex = globalImages->gbufferNormalsRoughnessImage->GetTextureHandle();
		const nvrhi::TextureDesc& nDesc = normalsTex->getDesc();
		if( x > 0 || y > 0 || ( x + w ) < ( int )nDesc.width || ( y + h ) < ( int )nDesc.height )
		{
			commandList->clearTextureFloat( normalsTex, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
			ResetGraphicsStateCache();
		}
	}

	// RB: TODO remove this
	// ---- TRACK J ( WP-J28 ) ----
	// the SSAO debug quad never draws in a bake capture: it would draw over the atlas the bake is writing
	if( !fillGbuffer && r_useSSAO.GetBool() && r_ssaoDebug.GetBool() && !forwardTranslucent && !( viewDef->renderView.rdflags & RDF_IRRADIANCE ) )		// F4: the glass's call draws no debug quad
	// ---- END TRACK J ----
	{
		GL_State( GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS | GLS_CULL_TWOSIDED );

		// We just want to do a quad pass - so make sure we disable any texgen and
		// set the texture matrix to the identity so we don't get anomalies from
		// any stale uniform data being present from a previous draw call
		const float texS[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
		const float texT[4] = { 0.0f, 1.0f, 0.0f, 0.0f };
		renderProgManager.SetRenderParm( RENDERPARM_TEXTUREMATRIX_S, texS );
		renderProgManager.SetRenderParm( RENDERPARM_TEXTUREMATRIX_T, texT );

		// disable any texgen
		const float texGenEnabled[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		renderProgManager.SetRenderParm( RENDERPARM_TEXGEN_0_ENABLED, texGenEnabled );

		currentSpace = NULL;
		RB_SetMVP( renderMatrix_fullscreen );

		renderProgManager.BindShader_Texture();
		GL_Color( 1, 1, 1, 1 );

		GL_SelectTexture( 0 );
		globalImages->ambientOcclusionImage[0]->Bind();

		//commonPasses.BlitTexture( commandList, (nvrhi::IFramebuffer*)globalFramebuffers.hdrFBO->GetApiObject(), globalImages->ambientOcclusionImage[0]->GetTextureHandle().Get(), &bindingCache );

		DrawElementsWithCounters( &unitSquareSurface );

		renderProgManager.Unbind();
		GL_State( GLS_DEFAULT );

		SetFragmentParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );

		renderLog.CloseBlock();
		if( openMainBlock )
		{
			renderLog.CloseMainBlock( fillGbuffer ? MRB_FILL_GEOMETRY_BUFFER : litBlock );
		}
		return;
	}

	if( fillGbuffer )
	{
		globalFramebuffers.geometryBufferFBO->Bind();

		if( clearNormals )
		{
			GL_Clear( true, false, false, 0, 0.0f, 0.0f, 0.0f, 1.0f );
		}
	}

	// RB: not needed
	// GL_StartDepthPass( backEnd.viewDef->scissor );

	// force MVP change on first surface
	currentSpace = NULL;

	// draw all the subview surfaces, which will already be at the start of the sorted list,
	// with the general purpose path
	GL_State( GLS_DEFAULT );

	// RB: even use additive blending to blend the normals
	//GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );

	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );

	GL_Color( colorWhite );

	idVec4 diffuseColor;
	idVec4 specularColor;
	idVec4 ambientColor;

	if( viewDef->renderView.rdflags & RDF_IRRADIANCE )
	{
		// ---- TRACK J ( WP-J28 ) ----
		const float bounceGain = ( tr.bake != NULL ) ? tr.bake->bounceGain : 1.0f;
		diffuseColor = colorWhite;
		specularColor = vec4_zero;
		ambientColor.Set( bounceGain, bounceGain, bounceGain, 1.0f );
		// ---- END TRACK J ----
		// ---- TRACK J ( WP-J34 ): PB-3 ( a ): a probe capture's bounce, 1.5 for the reflection, 1 for the harmonics ----
		if( viewDef->renderView.rdflags & RDF_PROBECAPTURE )
		{
			const float probeAmbient = ( viewDef->renderView.rdflags & RDF_PROBEHARMONICS ) ? ENVPROBE_BOUNCE_AMBIENT_HARMONICS : ENVPROBE_BOUNCE_AMBIENT_REFLECTION;
			ambientColor.Set( probeAmbient, probeAmbient, probeAmbient, 1.0f );
		}
		// ---- END TRACK J ----
	}
	else
	{
		const float lightScale = R_LightScaleForView( viewDef );	// TRACK J ( WP-J33 ): RB-4, 3 in a grid capture's subview
		const idVec4 lightColor = colorWhite * lightScale;

		// apply the world-global overbright and global PBR specular scale
		const float specScale = Max( 0.0f, r_specularScale.GetFloat() );
		diffuseColor = lightColor;
		specularColor = lightColor * specScale;

		float ambientBoost = 1.0f;

		ambientColor.x = r_forceAmbient.GetFloat() * ambientBoost;
		ambientColor.y = r_forceAmbient.GetFloat() * ambientBoost;
		ambientColor.z = r_forceAmbient.GetFloat() * ambientBoost;
		ambientColor.w = Max( 0.0f, r_iblSpecularScale.GetFloat() );
	}

	renderProgManager.SetRenderParm( RENDERPARM_AMBIENT_COLOR, ambientColor.ToFloatPtr() );

	// WP-RR1 (R-03 / RR-D1): guarantee valid pc.rpForwardView.z = 1 / lightScale in legacy non-Forward+ AmbientPass (r_useLightLists 0)
	if( !fillGbuffer && !( viewDef->listsBuilt && viewDef->lightListView != NULL ) && !( forwardTranslucent && pprTranslucentReady ) )
	{
		const float ambLightScale = ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) ? 1.0f : R_LightScaleForView( viewDef );
		const float forwardView[4] = { ( float )viewDef->viewport.x1, ( float )viewDef->viewport.y1, 1.0f / Max( ambLightScale, 0.001f ), 1.0f };
		renderProgManager.SetUniformValue( RENDERPARM_FORWARDVIEW, forwardView );
	}

	bool useIBL = !fillGbuffer;

	// setup renderparms assuming we will be drawing trivial surfaces first
	RB_SetupForFastPathInteractions( diffuseColor, specularColor );
	prevFillGbufferSvc = SVC_IGNORE;

	// ---- WP-R0 ( Wave 1A ): the G-buffer fill's normal fix. rpPSXDistortions.w is the fill's mode for
	// gbuffer.ps.hlsl and ssr_gbuffer.ps.hlsl: -1 a plain surface, -2 a complementary vertex-blend one whose later
	// interactions add weighted ( SetVertexParm writes the lane both stages read ). The lane holds
	// r_aoMicroShadows for the lit passes: save it here, put it back before returning ----
	// WP-RR7 (R-11): save rpLocalLightOrigin once across the G-buffer pass instead of per-draw ping-pong
	float savedGbufLocalLightOrigin[4];
	if( fillGbuffer )
	{
		memcpy( savedGbufLocalLightOrigin, renderProgManager.GetUniformValue( RENDERPARM_LOCALLIGHTORIGIN ), sizeof( savedGbufLocalLightOrigin ) );
	}
	const bool gbufNormalFix = fillGbuffer && r_gbufferNormalFix.GetBool();
	float savedPsx[4];
	float psxParms[4];
	if( gbufNormalFix )
	{
		memcpy( savedPsx, renderProgManager.GetUniformValue( RENDERPARM_PSX_DISTORTIONS ), sizeof( savedPsx ) );
		psxParms[0] = savedPsx[0];
		psxParms[1] = savedPsx[1];
		psxParms[2] = savedPsx[2];
		psxParms[3] = -1.0f;
		SetVertexParm( RENDERPARM_PSX_DISTORTIONS, psxParms );
	}
	// ---- END WP-R0 ----

	const bool listsActive = viewDef->listsBuilt && viewDef->lightListView != NULL && !r_skipInteractions.GetBool();
	const bool pprTransActive = pprTranslucentReady;
	for( int i = 0; i < numDrawSurfs; i++ )
	{
		const drawSurf_t* drawSurf = drawSurfs[i];
		const idMaterial* surfaceMaterial = drawSurf->material;

		// ---- TRACK F ( F4 ): ForwardPass( translucent ) draws the listed glass + translucent PPR planes ----
		const bool transPprSurf = forwardTranslucent && R_PprTranslucentSurf( drawSurf, pprTransActive );
		if( forwardTranslucent && !R_ForwardTranslucentSurf( drawSurf, listsActive, pprTransActive ) )
		{
			continue;
		}
		if( forwardTranslucent && refractFilter != REFRACT_FILTER_NONE )
		{
			const bool isActiveRefract = RB_IsActiveRefractSurface( viewDef, drawSurf, stereoEye );
			if( ( refractFilter == REFRACT_FILTER_SKIP_ACTIVE && isActiveRefract )
				|| ( refractFilter == REFRACT_FILTER_ONLY_ACTIVE && !isActiveRefract ) )
			{
				continue;
			}
		}
		// ---- END TRACK F ----

		bool dlAmbientDecalTmp = false;
		const decalProjRuntime_t* dlAmbientRtTmp = NULL;
		const bool dualLayerSurf = !forwardTranslucent && R_DualLayerDrawActive( viewDef, drawSurf, dlAmbientDecalTmp, dlAmbientRtTmp );
		const bool flowMapSurf = !forwardTranslucent && !dualLayerSurf && R_FlowMapDrawActive( viewDef, drawSurf );
		const bool woundedSurf = R_SurfaceIsWounded( drawSurf );

		// translucent surfaces don't put anything in the depth buffer and don't
		// test against it, which makes them fail the mirror clip plane operation
		if( surfaceMaterial->Coverage() == MC_TRANSLUCENT && !forwardTranslucent )
		{
			continue;
		}

		// get the expressions for conditionals / color / texcoords
		const float* surfaceRegs = drawSurf->shaderRegisters;

		// if all stages of a material have been conditioned off, don't do anything
		int stage = 0;
		for( ; stage < surfaceMaterial->GetNumStages(); stage++ )
		{
			const shaderStage_t* pStage = surfaceMaterial->GetStage( stage );
			// check the stage enable condition
			if( surfaceRegs[ pStage->conditionRegister ] != 0 )
			{
				break;
			}
		}
		if( stage == surfaceMaterial->GetNumStages() && !( surfaceMaterial->GetNumStages() == 0 && transPprSurf ) )
		{
			continue;
		}

		//bool isWorldModel = ( drawSurf->space->entityDef->parms.origin == vec3_origin );

		//if( isWorldModel )
		//{
		//	renderProgManager.BindShader_VertexLighting();
		//}
		//else
		{
			if( fillGbuffer )
			{
				// TODO support PBR textures and store roughness in the alpha channel
				const bool drawSurfSplat = worldSplatActiveView && ( ( drawSurf->surfFlags & SURF_FLAG_HAS_SPLATS ) != 0 )
										   && drawSurf->space != NULL && !drawSurf->space->isGuiSurface
										   && !drawSurf->space->weaponDepthHack && drawSurf->space->modelDepthHack == 0.0f;

				// fill geometry buffer with normal/roughness information (OA-07: use lean base PS on clean surfaces)
				if( drawSurf->jointCache )
				{
					if( drawSurfSplat )
					{
						renderProgManager.BindShader_SmallGeometryBufferSkinnedSplat();
					}
					else
					{
						renderProgManager.BindShader_SmallGeometryBufferSkinned();
					}
				}
				else if( r_windSway.GetBool() && surfaceMaterial->HasWindSway() && !woundedSurf )
				{
					if( drawSurfSplat )
					{
						renderProgManager.BindShader_SmallGeometryBufferWindSwaySplat();
					}
					else
					{
						renderProgManager.BindShader_SmallGeometryBufferWindSway();
					}
				}
				else
				{
					if( drawSurfSplat )
					{
						renderProgManager.BindShader_SmallGeometryBufferSplat();
					}
					else
					{
						renderProgManager.BindShader_SmallGeometryBuffer();
					}
				}
				// ---- TRACK K ( WP-K4 ): DrawSingleInteraction binds the ROUGHNESS program for it ----
				// the view weapon, drawn with a depth hack, never writes a roughness: it reflects nothing and is never a mirror
				// ( the proposal's 7: WP-K5 keeps it out of the trace )
				// TRACK K ( WP-K5 ): nor a depth-hacked model ( Neon's design read, D ); WP-PPR1: planar MF_PPR or curved 0xFF fallback
				const bool depthEligible = !drawSurf->space->weaponDepthHack && drawSurf->space->modelDepthHack == 0.0f;
				const bool isPprOpaqueSurf = depthEligible && pprOpaqueView && surfaceMaterial->TestMaterialFlag( MF_PPR )
											 && drawSurf->pprPanelId >= 1 && drawSurf->pprPanelId <= PPR_MAX_PLANES;
				const bool isSsrSurf = depthEligible && ssrView
									   && ( surfaceMaterial->TestMaterialFlag( MF_SSR )
											|| ( surfaceMaterial->TestMaterialFlag( MF_PPR ) && drawSurf->pprPanelId == 0xFF ) );
				ssrRoughSurf = isPprOpaqueSurf || isSsrSurf || ( depthEligible && ssrCensusView && R_SsrOneInteraction( surfaceMaterial ) ) || ( !ssrCensusView && woundedSurf );
				// ---- TRACK K end ----
			}
		}

		// change the matrix if needed
		if( drawSurf->space != currentSpace )
		{
			currentSpace = drawSurf->space;

			RB_SetMVP( drawSurf->space->mvp );

			// tranform the view origin into model local space
			idVec4 localViewOrigin( 1.0f );
			localViewOrigin.ToVec3() = drawSurf->space->localViewOrigin;
			SetVertexParm( RENDERPARM_LOCALVIEWORIGIN, localViewOrigin.ToFloatPtr() );

			// RB: if we want to store the normals in world space so we need the model -> world matrix
			idRenderMatrix modelMatrix;
			idRenderMatrix::Transpose( *( idRenderMatrix* )drawSurf->space->modelMatrixRel, modelMatrix );

			SetVertexParms( RENDERPARM_MODELMATRIX_X, modelMatrix[0], 4 );

			if( !fillGbuffer || !r_stagePassOptimize.GetBool() )
			{
				// RB: if we want to store the normals in camera space so we need the model -> camera matrix
				float modelViewMatrixTranspose[16];
				R_MatrixTranspose( drawSurf->space->modelViewMatrix, modelViewMatrixTranspose );
				SetVertexParms( RENDERPARM_MODELVIEWMATRIX_X, modelViewMatrixTranspose, 4 );
			}
		}

		// WP-RR9 + OB-12 + A-P2-18 + R1-F1: set per-surface GPU wind sway parms (disabled on skinned & wounded surfaces to match unswayed depth prepass)
		const bool allowGbufWind = !drawSurf->jointCache && !woundedSurf;
		RB_SetWindSwayParms( drawSurf, allowGbufWind ? surfaceMaterial : NULL );

		/*
		uint64 surfGLState = 0;

		// set polygon offset if necessary
		if( surfaceMaterial->TestMaterialFlag( MF_POLYGONOFFSET ) )
		{
			surfGLState |= GLS_POLYGON_OFFSET;
			GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * surfaceMaterial->GetPolygonOffset() );
		}

		// subviews will just down-modulate the color buffer
		idVec4 color;
		if( surfaceMaterial->GetSort() == SS_SUBVIEW )
		{
			surfGLState |= GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ZERO | GLS_DEPTHFUNC_LESS;
			color[0] = 1.0f;
			color[1] = 1.0f;
			color[2] = 1.0f;
			color[3] = 1.0f;
		}
		else
		{
			// others just draw black
		#if 0
			color[0] = 0.0f;
			color[1] = 0.0f;
			color[2] = 0.0f;
			color[3] = 1.0f;
		#else
			color = colorWhite;
		#endif
		}
		*/

		drawInteraction_t inter = {};
		inter.surf = drawSurf;

		// track F ( F7l ): in the G-buffer fill, the next surfaces of the same material and registers whose indexes touch
		// in one static vertex block with this one draw with it, through either path ( r_skipInteractionFastPath is 1 by
		// default: the slow path ); the fill reads no light list ( review SD3 )
		// WP-G2 ( Track G-Core ): extend RB_JoinTouching into ForwardPass / AmbientPass(..., false) opaque surfaces
		// when r_staticModelBlocks is enabled and area + lightList parms also match
		drawSurf_t joined;
		const bool canJoin = r_joinDraws.GetBool() && ( fillGbuffer || ( !forwardTranslucent && r_staticModelBlocks.GetBool() && surfaceMaterial->Coverage() == MC_OPAQUE ) );
		if( canJoin )		// F7m: no lookahead when joining is off
		{
			const bool drawSurfSplat = worldSplatActiveView && drawSurf->space != NULL && !drawSurf->space->isGuiSurface
									   && !drawSurf->space->weaponDepthHack && drawSurf->space->modelDepthHack == 0.0f
									   && ( ( drawSurf->surfFlags & SURF_FLAG_HAS_SPLATS ) != 0 );
			const bool drawSurfWorldWindMode1 = allowGbufWind && r_windSway.GetBool() && surfaceMaterial->HasWindSway()
												&& surfaceMaterial->GetWindSwayMode() == 1 && R_IsWorldBrushSpace( viewDef, drawSurf->space );
			const float drawSurfWorldBaseZ = drawSurfWorldWindMode1 ? RB_ComputeWindWorldBaseZ( drawSurf ) : 0.0f;
			vertCacheHandle_t runIndexCache = drawSurf->indexCache;
			int runNumIndexes = drawSurf->numIndexes;
			while( i + 1 < numDrawSurfs )
			{
				const drawSurf_t* next = drawSurfs[ i + 1 ];
				const bool nextSurfSplat = worldSplatActiveView && next->space != NULL && !next->space->isGuiSurface
										   && !next->space->weaponDepthHack && next->space->modelDepthHack == 0.0f
										   && ( ( next->surfFlags & SURF_FLAG_HAS_SPLATS ) != 0 );
				if( next->material != surfaceMaterial || next->shaderRegisters != surfaceRegs ||
						next->extraGLState != drawSurf->extraGLState ||
						next->surfFlags != drawSurf->surfFlags ||
						next->decalProjId != drawSurf->decalProjId ||
						next->pprPanelId != drawSurf->pprPanelId ||
						next->gxBufferHandle != drawSurf->gxBufferHandle ||
						next->gxBufferHandle != 0 ||
						nextSurfSplat != drawSurfSplat ||
						( drawSurfWorldWindMode1 && RB_ComputeWindWorldBaseZ( next ) != drawSurfWorldBaseZ ) ||
						( fillGbuffer && ssrRoughSurf && ( ( next->area == NULL ) != ( drawSurf->area == NULL ) ) ) ||
						( !fillGbuffer && ( next->area != drawSurf->area || !R_LightListParmsMatch( next->lightList, drawSurf->lightList ) ) ) ||
						!RB_JoinTouching( drawSurf, runIndexCache, runNumIndexes, next ) )
				{
					break;
				}
				i++;
			}
			if( runNumIndexes != drawSurf->numIndexes )
			{
				joined = *drawSurf;
				joined.indexCache = runIndexCache;
				joined.numIndexes = runNumIndexes;
				inter.surf = &joined;
			}
		}

		inter.diffuseColor[0] = inter.diffuseColor[1] = inter.diffuseColor[2] = inter.diffuseColor[3] = 1;
		inter.specularColor[0] = inter.specularColor[1] = inter.specularColor[2] = inter.specularColor[3] = 0;

		const bool surfMergeDepth = fillGbuffer && mergeDepthWrite && ( surfaceMaterial->GetSort() != SS_SUBVIEW );
		const bool dualLayerGbuf = ( dualLayerSurf || flowMapSurf ) && !( fillGbuffer && ssrCensusView );

		// check for the fast path ( MS A2: not for an anisotropic material, whose anisotropy the fast path cannot carry;
		// WP-RETRO ( Wave 1A ): nor for a retroreflective one in a retro view, whose packed parms it cannot carry either;
		// WP-PPR2 ( Wave 3C ): translucent PPR planes run slow path to default missing stages cleanly;
		// WP-DL0/1 ( Wave 3D ): dual-layer Form (c) & func_decal brush blending run slow path to upload Layer B cleanly;
		// WP-RR10: opaque flowMap, wounded entities, and retroEyeGlow run slow path cleanly )
		if( surfaceMaterial->GetFastPathBumpImage() && !r_skipInteractionFastPath.GetBool() && surfaceMaterial->GetAnisotropy() == 0.0f
			&& !r_pbrDebug.GetBool()
			&& !transPprSurf && !dualLayerSurf && !flowMapSurf && !woundedSurf
			&& !( shadingRetroView && surfaceMaterial->TestMaterialFlag( MF_RETROREFLECTIVE ) && surfaceMaterial->GetRetroWeight() > 0.0f )
			&& !surfaceMaterial->HasRetroEyeGlow()
			&& !( r_slotMode.GetInteger() > 0 && surfaceMaterial->HasActiveSlotFamily() )
			&& !( ( r_sss.GetBool() || r_transmission.GetBool() ) && surfaceMaterial->TestMaterialFlag( MF_SSS ) )
			&& !surfaceMaterial->HasMaterialSlots() )	// WP-BC7-SLOTS: whatever r_materialSlots, a repurposed RMAO.g needs _ext
		{
			renderLog.OpenBlock( surfaceMaterial->GetName(), colorMdGrey );

			inter.bumpImage = surfaceMaterial->GetFastPathBumpImage();
			inter.specularImage = surfaceMaterial->GetFastPathSpecularImage();
			inter.diffuseImage = surfaceMaterial->GetFastPathDiffuseImage();

			// track F ( F2 ): the surfaces come in sort order here, not fast path first as in RenderInteractions, so
			// a surface of the slow path drawn before this one left ITS texture matrices, vertex colour and modifiers
			// behind. The forward loop multiplies its lights by those modifiers. ( r_skipInteractionFastPath 0 only )
			if( fillGbuffer && !ssrRoughSurf && r_stagePassOptimize.GetBool() )
			{
				RB_SetupForFastPathGBuffer( prevFillGbufferSvc );
			}
			else
			{
				RB_SetupForFastPathInteractions( diffuseColor, specularColor );
				prevFillGbufferSvc = SVC_IGNORE;
			}
			GL_State( surfMergeDepth
				? ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHFUNC_LESS )
				: ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL ) );	// and the state: a vertex-coloured surface of the slow path leaves the additive one
			// ---- WP-R0: a fast-path draw is one interaction: the plain mode, whatever the last slow-path surface left ----
			if( gbufNormalFix && psxParms[3] != -1.0f )
			{
				psxParms[3] = -1.0f;
				SetVertexParm( RENDERPARM_PSX_DISTORTIONS, psxParms );
			}
			// ---- END WP-R0 ----
			DrawSingleInteraction( &inter, true, useIBL, false );

			renderLog.CloseBlock();
			continue;
		}

		renderLog.OpenBlock( surfaceMaterial->GetName(), colorMdGrey );

		//bool drawSolid = false;

		inter.bumpImage = NULL;
		inter.specularImage = NULL;
		inter.diffuseImage = NULL;

		// we may have multiple alpha tested stages
		// if the only alpha tested stages are condition register omitted,
		// draw a normal opaque surface
		bool didDraw = false;

		// ---- WP-R0 ( Wave 1A ): a complementary vertex-blend surface ( active matching modulate & inverse-modulate
		// diffuse or specular stages ) has its G-buffer interactions weighted and added; every other surface's first
		// interaction overwrites the clear ( the shaders' rpPSXDistortions.w ) ----
		const bool hasComplementBlend = gbufNormalFix && IsComplementVertexBlend( surfaceMaterial, surfaceRegs, diffuseColor, specularColor );
		if( gbufNormalFix )
		{
			const float wantW = hasComplementBlend ? -2.0f : -1.0f;
			if( psxParms[3] != wantW )
			{
				psxParms[3] = wantW;
				SetVertexParm( RENDERPARM_PSX_DISTORTIONS, psxParms );
			}
		}
		int gbufInteractionNum = 0;
		// ---- END WP-R0 ----

		// perforated surfaces may have multiple alpha tested stages
		for( stage = 0; stage < surfaceMaterial->GetNumStages(); stage++ )
		{
			const shaderStage_t* surfaceStage = surfaceMaterial->GetStage( stage );

			switch( surfaceStage->lighting )
			{
				case SL_COVERAGE:
				{
					// ignore any coverage stages since they should only be used for the depth fill pass
					// for diffuse stages that use alpha test.
					break;
				}

				case SL_AMBIENT:
				{
					// ignore ambient stages while drawing interactions
					break;
				}

				case SL_BUMP:
				{
					// ignore stage that fails the condition
					if( !surfaceRegs[ surfaceStage->conditionRegister ] )
					{
						break;
					}
					// draw any previous interaction
					if( inter.bumpImage != NULL )
					{
						SetGBufferInteractionState( inter, gbufNormalFix, hasComplementBlend, gbufInteractionNum, surfMergeDepth, dualLayerGbuf );
						DrawSingleInteraction( &inter, false, useIBL, false );
					}
					inter.bumpImage = surfaceStage->texture.image;
					inter.diffuseImage = NULL;
					inter.specularImage = NULL;
					inter.specularColor.Zero();
					SetupInteractionStage( surfaceStage, surfaceRegs, NULL,
										   inter.bumpMatrix, NULL );
					break;
				}

				case SL_DIFFUSE:
				{
					// ignore stage that fails the condition
					if( !surfaceRegs[ surfaceStage->conditionRegister ] )
					{
						break;
					}

					// draw any previous interaction
					if( inter.diffuseImage != NULL )
					{
						SetGBufferInteractionState( inter, gbufNormalFix, hasComplementBlend, gbufInteractionNum, surfMergeDepth, dualLayerGbuf );
						DrawSingleInteraction( &inter, false, useIBL, false );
					}

					inter.diffuseImage = surfaceStage->texture.image;
					inter.vertexColor = surfaceStage->vertexColor;
					SetupInteractionStage( surfaceStage, surfaceRegs, diffuseColor.ToFloatPtr(),
										   inter.diffuseMatrix, inter.diffuseColor.ToFloatPtr() );
					break;
				}

				case SL_SPECULAR:
				{
					// ignore stage that fails the condition
					if( !surfaceRegs[ surfaceStage->conditionRegister ] )
					{
						break;
					}
					// draw any previous interaction
					if( inter.specularImage != NULL )
					{
						SetGBufferInteractionState( inter, gbufNormalFix, hasComplementBlend, gbufInteractionNum, surfMergeDepth, dualLayerGbuf );
						DrawSingleInteraction( &inter, false, useIBL, false );
					}
					inter.specularImage = surfaceStage->texture.image;
					inter.vertexColor = surfaceStage->vertexColor;
					SetupInteractionStage( surfaceStage, surfaceRegs, specularColor.ToFloatPtr(),
										   inter.specularMatrix, inter.specularColor.ToFloatPtr() );
					break;
				}
			}
		}

		// draw the final interaction
		SetGBufferInteractionState( inter, gbufNormalFix, hasComplementBlend, gbufInteractionNum, surfMergeDepth, dualLayerGbuf );
		DrawSingleInteraction( &inter, false, useIBL, false );

		renderLog.CloseBlock();
	}

	// ---- WP-R0: put the lit passes' rpPSXDistortions.w ( r_aoMicroShadows ) back before they read it ----
	if( gbufNormalFix )
	{
		SetVertexParm( RENDERPARM_PSX_DISTORTIONS, savedPsx );
	}
	if( fillGbuffer )
	{
		renderProgManager.SetUniformValue( RENDERPARM_LOCALLIGHTORIGIN, savedGbufLocalLightOrigin );
	}
	// ---- END WP-R0 ----

	// disable blending
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );
	SetFragmentParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );

	GL_SelectTexture( 0 );

	if( fillGbuffer )
	{
		// go back to main render target
		if( previousFramebuffer != NULL )
		{
			previousFramebuffer->Bind();
		}
		else
		{
			Framebuffer::Unbind();
		}
	}

	renderProgManager.Unbind();

	renderLog.CloseBlock();
	if( openMainBlock )
	{
		renderLog.CloseMainBlock( fillGbuffer ? MRB_FILL_GEOMETRY_BUFFER : litBlock );
	}
}

/*
==================
idRenderBackend::RB_StampDecalNormals

WP-DEC1 ( Wave 3A / H5 ): draws normal-only (GLS_ALPHAMASK) and optional roughness-RMW (decalNormalsScratch)
MF_DECAL_NORMALS surfaces into _currentNormals + _currentDepth between AmbientPass and GTAO / SSR.
==================
*/
void idRenderBackend::RB_StampDecalNormals( const drawSurf_t* const* drawSurfs, int numDrawSurfs )
{
	if( !r_decalNormals.GetBool() || !viewDef->hasDecalNormals || r_decalNormalsStrength.GetFloat() <= 0.0f )
	{
		return;
	}
	if( !drawSurfs || numDrawSurfs <= 0 || !viewDef->viewEntitys || ( viewDef->renderView.rdflags & ( RDF_NOAMBIENT | RDF_PROBECAPTURE ) ) )
	{
		return;
	}

	const float strength = Max( 0.0f, r_decalNormalsStrength.GetFloat() );
	Framebuffer* previousFramebuffer = Framebuffer::GetActiveFramebuffer();
	bool fboBound = false;
	auto ensureFboBound = [&]()
	{
		if( !fboBound )
		{
			globalFramebuffers.geometryBufferFBO->Bind();
			ResetViewportAndScissorToDefaultCamera( viewDef );
			fboBound = true;
		}
	};

	struct texBox_t
	{
		int x0;
		int y0;
		int x1;
		int y1;
	};
	const bool useScissor = r_useScissor.GetBool();
	auto surfToTexBox = [&]( const drawSurf_t* ds, const nvrhi::TextureDesc& desc, texBox_t& outBox ) -> bool
	{
		idScreenRect rect = useScissor ? ds->scissorRect : viewDef->scissor;
		if( useScissor )
		{
			rect.Intersect( viewDef->scissor );
		}
		if( rect.IsEmpty() )
		{
			return false;
		}
		// Convert viewport-relative GL Y-up inclusive scissor to texture top-left exclusive [x0, x1) x [y0, y1)
		// matching GL_Scissor / ResetViewportAndScissorToDefaultCamera, clamped strictly within desc.width/desc.height.
		outBox.x0 = Max( 0, ( int )viewDef->viewport.x1 + ( int )rect.x1 );
		outBox.x1 = Min( ( int )desc.width, ( int )viewDef->viewport.x1 + ( int )rect.x2 + 1 );
		outBox.y0 = Max( 0, ( int )viewDef->viewport.y2 - ( int )rect.y2 );
		outBox.y1 = Min( ( int )desc.height, ( int )viewDef->viewport.y2 - ( int )rect.y1 + 1 );
		return ( outBox.x1 > outBox.x0 ) && ( outBox.y1 > outBox.y0 );
	};

	auto drawPass = [&]( bool rmwPass ) -> bool
	{
		bool drewAny = false;
		texBox_t rmwBoxes[64];
		int numRmwBoxes = 0;
		bool copiedRmwScratch = false;
		texBox_t activeScissorBox = { 0, 0, 0, 0 };
		bool activeScissorValid = false;
		const uint64 baseState = rmwPass
			? ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK | GLS_POLYGON_OFFSET )
			: ( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_ALPHAMASK | GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK | GLS_POLYGON_OFFSET );

		currentSpace = NULL;
		for( int i = 0; i < numDrawSurfs; i++ )
		{
			const drawSurf_t* drawSurf = drawSurfs[i];
			const idMaterial* surfaceMaterial = drawSurf->material;
			if( surfaceMaterial == NULL || !surfaceMaterial->TestMaterialFlag( MF_DECAL_NORMALS ) )
			{
				continue;
			}
			if( drawSurf->space == NULL || drawSurf->space->isGuiSurface || drawSurf->space->weaponDepthHack || drawSurf->space->modelDepthHack != 0.0f || drawSurf->numIndexes <= 0 )
			{
				continue;
			}

			const float roughness = surfaceMaterial->GetDecalRoughness();
			if( rmwPass ? ( roughness < 0.0f ) : ( roughness >= 0.0f ) )
			{
				continue;
			}

			const float* surfaceRegs = drawSurf->shaderRegisters;
			bool anyActiveStage = false;
			bool hasAnyBumpStage = false;
			bool hasAnyMaskStage = false;
			const shaderStage_t* bumpStage = NULL;
			const shaderStage_t* coverageStage = NULL;
			const shaderStage_t* ambientStage = NULL;
			for( int st = 0; st < surfaceMaterial->GetNumStages(); st++ )
			{
				const shaderStage_t* pStage = surfaceMaterial->GetStage( st );
				if( pStage->texture.image != NULL )
				{
					if( pStage->lighting == SL_BUMP )
					{
						hasAnyBumpStage = true;
					}
					else if( pStage->lighting == SL_COVERAGE || pStage->lighting == SL_AMBIENT )
					{
						hasAnyMaskStage = true;
					}
				}
				if( surfaceRegs[pStage->conditionRegister] == 0.0f )
				{
					continue;
				}
				anyActiveStage = true;
				if( bumpStage == NULL && pStage->lighting == SL_BUMP && pStage->texture.image != NULL )
				{
					bumpStage = pStage;
				}
				else if( coverageStage == NULL && pStage->lighting == SL_COVERAGE && pStage->texture.image != NULL )
				{
					coverageStage = pStage;
				}
				else if( ambientStage == NULL && pStage->lighting == SL_AMBIENT && pStage->texture.image != NULL )
				{
					ambientStage = pStage;
				}
			}
			const shaderStage_t* maskStage = ( coverageStage != NULL ) ? coverageStage : ambientStage;
			if( !anyActiveStage || ( hasAnyMaskStage && maskStage == NULL ) )
			{
				continue;
			}

			idImage* normalImg = ( bumpStage != NULL ) ? bumpStage->texture.image : ( !hasAnyBumpStage ? surfaceMaterial->GetDecalNormalImage() : NULL );
			idImage* maskImg = ( maskStage != NULL ) ? maskStage->texture.image : ( !hasAnyMaskStage ? surfaceMaterial->GetDecalMaskImage() : NULL );
			if( !rmwPass && normalImg == NULL )
			{
				continue;
			}

			texBox_t curBox = { 0, 0, 0, 0 };
			if( rmwPass )
			{
				nvrhi::ITexture* curNormalsTex = globalImages->gbufferNormalsRoughnessImage->GetTextureHandle();
				if( curNormalsTex == NULL )
				{
					return false;
				}
				const nvrhi::TextureDesc& normDesc = curNormalsTex->getDesc();
				if( !surfToTexBox( drawSurf, normDesc, curBox ) )
				{
					continue;
				}
				const bool needAlloc = ( decalNormalsScratch == nullptr )
					|| ( decalNormalsScratch->getDesc().width != normDesc.width )
					|| ( decalNormalsScratch->getDesc().height != normDesc.height )
					|| ( decalNormalsScratch->getDesc().format != normDesc.format );
				if( needAlloc )
				{
					const bool replacing = ( decalNormalsScratch != nullptr );
					nvrhi::TextureDesc sDesc;
					sDesc.dimension = nvrhi::TextureDimension::Texture2D;
					sDesc.width = normDesc.width;
					sDesc.height = normDesc.height;
					sDesc.mipLevels = 1;
					sDesc.format = normDesc.format;
					sDesc.debugName = "_decalNormalsScratch";
					sDesc.initialState = nvrhi::ResourceStates::ShaderResource;
					sDesc.keepInitialState = true;
					sDesc.isRenderTarget = false;
					decalNormalsScratch = deviceManager->GetDevice()->createTexture( sDesc );
					if( replacing )
					{
						DropBindingSets();
					}
				}
				if( decalNormalsScratch == nullptr )
				{
					return false;
				}

				texBox_t syncBox = { 0, 0, 0, 0 };
				bool needCopy = false;
				if( !copiedRmwScratch )
				{
					// Initial sync: copy the clamped union of all RMW decal boxes in this view so disjoint
					// decals later in the loop never read stale previous-frame scratch pixels.
					syncBox = curBox;
					for( int j = i + 1; j < numDrawSurfs; j++ )
					{
						const drawSurf_t* other = drawSurfs[j];
						const idMaterial* otherMat = other->material;
						if( otherMat == NULL || !otherMat->TestMaterialFlag( MF_DECAL_NORMALS ) || otherMat->GetDecalRoughness() < 0.0f )
						{
							continue;
						}
						if( other->space == NULL || other->space->isGuiSurface || other->space->weaponDepthHack || other->space->modelDepthHack != 0.0f || other->numIndexes <= 0 )
						{
							continue;
						}
						texBox_t otherBox;
						if( surfToTexBox( other, normDesc, otherBox ) )
						{
							syncBox.x0 = Min( syncBox.x0, otherBox.x0 );
							syncBox.y0 = Min( syncBox.y0, otherBox.y0 );
							syncBox.x1 = Max( syncBox.x1, otherBox.x1 );
							syncBox.y1 = Max( syncBox.y1, otherBox.y1 );
						}
					}
					needCopy = true;
					numRmwBoxes = 0;
				}
				else if( numRmwBoxes >= 64 )
				{
					syncBox = rmwBoxes[0];
					for( int ri = 1; ri < numRmwBoxes; ri++ )
					{
						syncBox.x0 = Min( syncBox.x0, rmwBoxes[ri].x0 );
						syncBox.y0 = Min( syncBox.y0, rmwBoxes[ri].y0 );
						syncBox.x1 = Max( syncBox.x1, rmwBoxes[ri].x1 );
						syncBox.y1 = Max( syncBox.y1, rmwBoxes[ri].y1 );
					}
					needCopy = true;
					numRmwBoxes = 0;
				}
				else
				{
					int kept = 0;
					for( int ri = 0; ri < numRmwBoxes; ri++ )
					{
						const texBox_t& prevBox = rmwBoxes[ri];
						if( curBox.x0 < prevBox.x1 && curBox.x1 > prevBox.x0 && curBox.y0 < prevBox.y1 && curBox.y1 > prevBox.y0 )
						{
							if( !needCopy )
							{
								syncBox = prevBox;
								needCopy = true;
							}
							else
							{
								syncBox.x0 = Min( syncBox.x0, prevBox.x0 );
								syncBox.y0 = Min( syncBox.y0, prevBox.y0 );
								syncBox.x1 = Max( syncBox.x1, prevBox.x1 );
								syncBox.y1 = Max( syncBox.y1, prevBox.y1 );
							}
						}
						else
						{
							rmwBoxes[kept++] = prevBox;
						}
					}
					if( needCopy )
					{
						numRmwBoxes = kept;
					}
				}

				if( needCopy )
				{
					const int copyX0 = Max( 0, Min( syncBox.x0, ( int )normDesc.width ) );
					const int copyY0 = Max( 0, Min( syncBox.y0, ( int )normDesc.height ) );
					const int copyX1 = Max( copyX0, Min( syncBox.x1, ( int )normDesc.width ) );
					const int copyY1 = Max( copyY0, Min( syncBox.y1, ( int )normDesc.height ) );
					const int copyW = copyX1 - copyX0;
					const int copyH = copyY1 - copyY0;
					if( copyW > 0 && copyH > 0 )
					{
						const nvrhi::TextureSlice copySlice = nvrhi::TextureSlice()
							.setOrigin( ( uint32_t )copyX0, ( uint32_t )copyY0, 0 )
							.setSize( ( uint32_t )copyW, ( uint32_t )copyH, 1 );
						commandList->copyTexture( decalNormalsScratch, copySlice, curNormalsTex, copySlice );
						commandList->setTextureState( decalNormalsScratch, nvrhi::AllSubresources, nvrhi::ResourceStates::ShaderResource );
						fboBound = false;
						activeScissorValid = false;
						ResetGraphicsStateCache();
						currentSpace = NULL;
					}
					copiedRmwScratch = true;
				}
				if( numRmwBoxes < 64 )
				{
					rmwBoxes[numRmwBoxes++] = curBox;
				}
			}
			ensureFboBound();
			if( rmwPass )
			{
				if( !activeScissorValid || activeScissorBox.x0 != curBox.x0 || activeScissorBox.y0 != curBox.y0
					|| activeScissorBox.x1 != curBox.x1 || activeScissorBox.y1 != curBox.y1 )
				{
					GL_Scissor( curBox.x0, curBox.y0, curBox.x1 - curBox.x0, curBox.y1 - curBox.y0 );
					activeScissorBox = curBox;
					activeScissorValid = true;
				}
			}
			drewAny = true;

			if( drawSurf->space != currentSpace )
			{
				currentSpace = drawSurf->space;
				RB_SetMVP( drawSurf->space->mvp );
				idVec4 localViewOrigin( 1.0f );
				localViewOrigin.ToVec3() = drawSurf->space->localViewOrigin;
				SetVertexParm( RENDERPARM_LOCALVIEWORIGIN, localViewOrigin.ToFloatPtr() );

				idRenderMatrix modelMatrix;
				idRenderMatrix::Transpose( *( idRenderMatrix* )drawSurf->space->modelMatrixRel, modelMatrix );
				SetVertexParms( RENDERPARM_MODELMATRIX_X, modelMatrix[0], 4 );
			}

			const shaderStage_t* txStage = ( bumpStage != NULL && bumpStage->texture.hasMatrix ) ? bumpStage : maskStage;
			idVec4 texMat[2];
			if( txStage != NULL )
			{
				SetupInteractionStage( txStage, surfaceRegs, NULL, texMat, NULL );
			}
			else
			{
				texMat[0].Set( 1.0f, 0.0f, 0.0f, 0.0f );
				texMat[1].Set( 0.0f, 1.0f, 0.0f, 0.0f );
			}
			SetVertexParm( RENDERPARM_BUMPMATRIX_S, texMat[0].ToFloatPtr() );
			SetVertexParm( RENDERPARM_BUMPMATRIX_T, texMat[1].ToFloatPtr() );

			RB_SetVertexColorParms( maskStage != NULL ? maskStage->vertexColor : SVC_IGNORE );

			const float stageAlpha = ( maskStage != NULL ) ? idMath::ClampFloat( 0.0f, 1.0f, surfaceRegs[maskStage->color.registers[3]] ) : 1.0f;
			const float decalParms[4] = {
				strength * stageAlpha,
				rmwPass ? roughness : 0.0f,
				( normalImg != NULL ) ? 1.0f : 0.0f,
				0.002f
			};
			SetFragmentParm( RENDERPARM_SPECULARMATRIX_S, decalParms );
			// WP-RR1 (C-03): pass two-sided & mirror-view flags for SV_IsFrontFace normal-axis orientation
			const float decalCullParms[4] = {
				( surfaceMaterial->GetCullType() == CT_TWO_SIDED ) ? 1.0f : 0.0f,
				viewDef->isMirror ? 1.0f : 0.0f,
				0.0f,
				0.0f
			};
			SetFragmentParm( RENDERPARM_SPECULARMATRIX_T, decalCullParms );

			const float polyScale = surfaceMaterial->TestMaterialFlag( MF_POLYGONOFFSET ) ? surfaceMaterial->GetPolygonOffset() : 1.0f;
			GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * polyScale );
			GL_State( baseState | R_MaterialCullBits( surfaceMaterial ) );

			GL_SelectTexture( 0 );
			( normalImg != NULL ? normalImg : globalImages->flatNormalMap )->Bind();
			GL_SelectTexture( 1 );
			( maskImg != NULL ? maskImg : globalImages->whiteImage )->Bind();

			if( rmwPass )
			{
				if( drawSurf->jointCache )
				{
					renderProgManager.BindShader_DecalNormalsRMWSkinned();
				}
				else
				{
					renderProgManager.BindShader_DecalNormalsRMW();
				}
			}
			else
			{
				if( drawSurf->jointCache )
				{
					renderProgManager.BindShader_DecalNormalsSkinned();
				}
				else
				{
					renderProgManager.BindShader_DecalNormals();
				}
			}

			DrawElementsWithCounters( drawSurf );
		}
		return drewAny;
	};

	renderLog.OpenBlock( "Stamp_DecalNormals", colorBlue );
	ResetGraphicsStateCache();

	drawPass( false );
	if( viewDef->hasDecalRoughness )
	{
		drawPass( true );
	}

	if( fboBound )
	{
		ResetViewportAndScissorToDefaultCamera( viewDef );
		GL_PolygonOffset( 0.0f, 0.0f );
		GL_State( GLS_DEFAULT );
		GL_SelectTexture( 0 );
		renderProgManager.Unbind();
		if( previousFramebuffer != NULL )
		{
			previousFramebuffer->Bind();
		}
		else
		{
			Framebuffer::Unbind();
		}
		ResetGraphicsStateCache();
	}
	renderLog.CloseBlock();
}

void idRenderBackend::RB_RunH5GbufferStamps( const viewDef_t* _viewDef )
{
	// H5 G-buffer stamp socket for future dynamic wet/char decal passes; zero idle cost when unused.
}

void idRenderBackend::RB_RunH5PostForwardStamps( const viewDef_t* _viewDef )
{
	// H5 post-forward stain/multiply socket before volumetric fog apply; zero idle cost when unused.
}

/*
==================
idRenderBackend::ForwardPass

X0 seam ( H1, D37 ): the lit opaque pass and, from F4 on, the lit translucent pass. It opens no main block: the
ambient pass's loop does.

F2: the opaque call is the ambient pass's loop, in which a surface that lists lights is drawn by the forward
program instead of the ambient program ( DrawSingleInteraction ). Here, once per view, what that program needs
beyond the ambient pass's own parms and images: the view's lanes and the two image units the ambient pass
never binds. A view without lists ( viewDef->listsBuilt false ) is the ambient pass as it was.

F4 ( D50, D83, C6 ): the translucent call, after the fog apply and the legacy pass's translucent chains, is the same
loop in a mode of its own ( forwardTranslucent ): it draws only the view surfaces that are translucent, of sort
SS_FAR or above, and list lights, with the translucent program, in the second state and in the block
MRB_FORWARD_TRANSLUCENT. A view that lists no such surface returns before any of it and opens no block. An
RDF_NOAMBIENT view lists nothing ( C5 ), so its glass keeps the legacy pass's light.
==================
*/
bool idRenderBackend::ForwardPass( const drawSurf_t* const* drawSurfs, int numDrawSurfs, bool translucent,
								   const int stereoEye, const refractFilter_t refractFilter,
								   bool* skippedActiveRefractOut, const bool openMainBlock )
{
	if( skippedActiveRefractOut != NULL )
	{
		*skippedActiveRefractOut = false;
	}
	// ---- TRACK F ( F2 ): the forward program's lanes and images of this view ----
	const lightListView_t* llv = viewDef->lightListView;
	const bool listsActive = viewDef->listsBuilt && llv != NULL && !r_skipInteractions.GetBool();
	int glassFirst = 0;
	if( translucent )
	{
		// F4 + WP-PPR2: draw listed translucent glass and/or active translucent planar PPR surfaces
		const bool pprTransActive = pprTranslucentReady;
		if( r_skipTranslucent.GetBool() || ( !listsActive && !pprTransActive ) )
		{
			return false;
		}
		// the glass sorts last: R_SortDrawSurfs orders the view's surfaces by drawSurf_t::sort, the material's sort for
		// every 3D surface, so only the tail of sort SS_FAR and above is scanned, and only it goes to the loop
		glassFirst = numDrawSurfs;
		while( glassFirst > 0 && drawSurfs[glassFirst - 1]->sort >= SS_FAR )
		{
			glassFirst--;
		}
		bool anyGlass = false;
		for( int i = glassFirst; i < numDrawSurfs; i++ )
		{
			if( !R_ForwardTranslucentSurf( drawSurfs[i], listsActive, pprTransActive ) )
			{
				continue;
			}
			if( refractFilter != REFRACT_FILTER_NONE )
			{
				const bool isActiveRefract = RB_IsActiveRefractSurface( viewDef, drawSurfs[i], stereoEye );
				if( refractFilter == REFRACT_FILTER_SKIP_ACTIVE && isActiveRefract )
				{
					if( skippedActiveRefractOut != NULL )
					{
						*skippedActiveRefractOut = true;
					}
					continue;
				}
				if( refractFilter == REFRACT_FILTER_ONLY_ACTIVE && !isActiveRefract )
				{
					continue;
				}
			}
			anyGlass = true;
			if( refractFilter != REFRACT_FILTER_SKIP_ACTIVE || skippedActiveRefractOut == NULL || *skippedActiveRefractOut )
			{
				break;
			}
		}
		if( !anyGlass )
		{
			return false;
		}
		// the legacy pass's translucent chains, drawn just before, left their last light's scissor behind
		ResetViewportAndScissorToDefaultCamera( viewDef );
	}
	if( viewDef->listsBuilt && llv != NULL )
	{
		float zbinParms[4];
		float zbinScale[4];
		R_LightListViewParms( llv, zbinParms, zbinScale );
		renderProgManager.SetUniformValue( RENDERPARM_ZBINPARMS, zbinParms );
		renderProgManager.SetUniformValue( RENDERPARM_ZBINSCALE, zbinScale );
		// the tiles count from the view's own corner; the surface's stage colours reach the loop times r_lightScale
		// ( the ambient pass's modifiers ), which a record's colour already holds; in the twin mode the legacy pass
		// lights the listed pairs and the loop adds nothing. F5 ( review O1-6 of F4 ): with r_skipInteractions the loop
		// adds nothing either, as the legacy pass and the glass draw nothing, and the ambient term stays
		const bool addNoLight = ( llv->twin && !lightDiffPassA ) || r_skipInteractions.GetBool();
		const float forwardView[4] = { ( float )viewDef->viewport.x1, ( float )viewDef->viewport.y1, 1.0f / Max( llv->lightScale, 0.001f ), addNoLight ? 1.0f : 0.0f };
		renderProgManager.SetUniformValue( RENDERPARM_FORWARDVIEW, forwardView );
		// the shadow lookup's constants, each as RenderInteractions sets its own for an atlas light: the bias scales
		// ( rpScreenCorrectionFactor.w there ), the sample count ( rpJitterTexScale.w ), the texel step ( 1 / atlas
		// size times the jitter scale: rpScreenCorrectionFactor.z x rpJitterTexScale.x ), the noise scale and the
		// frame index ( rpJitterTexOffset.x and .w ). F4: then the sun's rows, as many as the frontend gave record 0
		// ( its cascades: frame data, not r_shadowMapSplits, which may have changed since ), and the sun's fade to
		// unshadowed on its last shadow LOD ( rpJitterTexScale.z there ), which its rows cannot carry: a sun's row holds
		// its cascade's far end in w ( C2 )
		float sunFade = 0.0f;
		int sunHalvings = 0;		// TRACK J ( WP-J10 ): record 0's softness halvings, for its bias ( R_SoftShadowBiasScale; a local light's shifts in its rows, R_BuildShadowRows )
		for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
		{
			if( vLight->recordNumber == 0 )
			{
				sunFade = vLight->shadowFadeOut;
				sunHalvings = vLight->parallel ? vLight->shadowSoftHalvings : 0;
				break;
			}
		}
		const float sunRows = ( llv->tables.numRecords > 0 ) ? ( float )llv->rowsOfRecord[0] : 0.0f;
		const float shadowBias[4] = { R_SoftShadowBiasScale( r_shadowMapSunDepthBiasScale.GetFloat(), sunHalvings ), R_LocalShadowBiasScale(), sunRows, sunFade };
		renderProgManager.SetUniformValue( RENDERPARM_SHADOWBIAS, shadowBias );
		const float shadowFilter[4] = { ( float )r_shadowMapSamples.GetInteger(), ( 1.0f / r_shadowMapAtlasSize.GetInteger() ) * r_shadowMapJitterScale.GetFloat(),
										1.0f / globalImages->blueNoiseImage256->GetUploadWidth(), R_ShadowFilterRotates( viewDef ) ? ( float )( tr.frameCount % 64 ) : 0.0f		// TRACK J ( WP-J17 )
									  };
		renderProgManager.SetUniformValue( RENDERPARM_SHADOWFILTER, shadowFilter );
		const int atlasSz = r_shadowMapAtlasSize.GetInteger();
		nvrhi::ITexture* cacheTex = R_ShadowCacheAtlasTexture();
		const int cacheSz = ( cacheTex != NULL && cacheTex->getDesc().width > 0 ) ? ( int )cacheTex->getDesc().width : atlasSz;
		const float invAtlas = 1.0f / ( float )atlasSz;
		const float invCache = 1.0f / ( float )cacheSz;
		const bool tileClamp = r_shadowTileClamp.GetBool();
		const float recordCounts[4] =
		{
			( float )atlasSz * invCache,
			tileClamp ? ( 0.55f * invAtlas ) : 0.0f,
			tileClamp ? ( 0.55f * invCache ) : 0.0f,
			tileClamp ? 1.0f : 0.0f
		};
		renderProgManager.SetUniformValue( RENDERPARM_RECORDCOUNTS, recordCounts );
		// the forward layout reads units 5 and 6 at every draw
		GL_SelectTexture( INTERACTION_TEXUNIT_SHADOWMAPS );
		globalImages->shadowAtlasImage->Bind();
		GL_SelectTexture( INTERACTION_TEXUNIT_JITTER );
		globalImages->blueNoiseImage256->Bind();
	}
	else if( translucent && pprTranslucentReady )
	{
		// WP-PPR2: forward_translucent_ppr in a view without light lists ( r_useLightLists 0 / unlit ) still binds
		// forwardLayout set 2 and reads rpForwardView.xy / .z
		const float zbinZero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		renderProgManager.SetUniformValue( RENDERPARM_ZBINPARMS, zbinZero );
		renderProgManager.SetUniformValue( RENDERPARM_ZBINSCALE, zbinZero );
		const float lightScale = R_LightScaleForView( viewDef );
		const float forwardView[4] = { ( float )viewDef->viewport.x1, ( float )viewDef->viewport.y1, 1.0f / Max( lightScale, 0.001f ), 1.0f };
		renderProgManager.SetUniformValue( RENDERPARM_FORWARDVIEW, forwardView );
		renderProgManager.SetUniformValue( RENDERPARM_SHADOWBIAS, zbinZero );
		renderProgManager.SetUniformValue( RENDERPARM_SHADOWFILTER, zbinZero );
		renderProgManager.SetUniformValue( RENDERPARM_RECORDCOUNTS, zbinZero );
		GL_SelectTexture( INTERACTION_TEXUNIT_SHADOWMAPS );
		globalImages->shadowAtlasImage->Bind();
		GL_SelectTexture( INTERACTION_TEXUNIT_JITTER );
		globalImages->blueNoiseImage256->Bind();
	}
	// ---- END TRACK F ----

	const float forwardCausticParms[4] =
	{
		idMath::ClampFloat( 0.0f, 0.5f, r_shadowCascadeBlend.GetFloat() ),
		idMath::ClampFloat( 0.0f, 4.0f, r_shadowReceiverPlaneBias.GetFloat() ),
		r_caustics.GetBool() ? r_causticsScale.GetFloat() : 0.0f,
		r_shadowPcfEarlyOut.GetBool() ? 1.0f : 0.0f
	};
	renderProgManager.SetUniformValue( RENDERPARM_LIGHTFROXEL_PARMS, forwardCausticParms );

	forwardTranslucent = translucent;			// F4: the glass's call takes only the listed glass ( AmbientPass, DrawSingleInteraction )
	AmbientPass( drawSurfs + glassFirst, numDrawSurfs - glassFirst, false, stereoEye, refractFilter, openMainBlock );
	forwardTranslucent = false;
	renderProgManager.SetUniformValue( RENDERPARM_LIGHTFROXEL_PARMS, vec4_zero.ToFloatPtr() );
	return true;
}

// RB end

bool R_ViewHasForwardTranslucent( const viewDef_t* viewDef, const drawSurf_t* const* drawSurfs, int numDrawSurfs, bool pprTransActive )
{
	if( r_skipTranslucent.GetBool() )
	{
		return false;
	}
	const bool listsActive = viewDef->listsBuilt && viewDef->lightListView != NULL && !r_skipInteractions.GetBool();
	if( !listsActive && !pprTransActive )
	{
		return false;
	}
	int i = numDrawSurfs;
	while( i > 0 && drawSurfs[i - 1]->sort >= SS_FAR )
	{
		i--;
		if( R_ForwardTranslucentSurf( drawSurfs[i], listsActive, pprTransActive ) )
		{
			return true;
		}
	}
	return false;
}

