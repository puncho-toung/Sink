/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Robert Beckebans

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>

static std::atomic<uint32> s_FxVolumesWorldSerial( 0u );

/*
===============================================================================

	WP-SPRITE-FX (Stage 4): Placeable 3D FX volumes with animated 2D sprite
	sheets and a linear-HDR 2-slot FX sandwich (Bottom <-> Middle <-> Top).
	Frustum + portal area culled in frontend for 0 us / 0 B idle cost.

===============================================================================
*/

idCVar r_fxVolumes( "r_fxVolumes", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW,
					"WP-SPRITE-FX: enable placeable 3D FX volumes & post-Forward+ distortion pass; 0 = 0 us / 0 B idle" );
idCVar r_fxVolumesDebug( "r_fxVolumesDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW,
						 "WP-SPRITE-FX: 0 = off, 1 = wireframe/UV tint, 2 = depth/edge feather mask, 3 = sandwich channel split debug",
						 0, 3 );

struct idRenderFxVolumeLocal
{
	renderFxVolume_t	parms;
	idBounds			worldBounds;
	int					changeCount;
};

static ID_INLINE bool R_FxFinite( float v )
{
	return std::isfinite( v );
}

static ID_INLINE float R_FxClampFinite( float lo, float hi, float v, float fallback )
{
	return R_FxFinite( v ) ? idMath::ClampFloat( lo, hi, v ) : fallback;
}

static void R_SanitizeFxLayerSpec( fxLayerSpec_t& l )
{
	l.size.x = R_FxClampFinite( 0.01f, 64.0f, l.size.x, 1.0f );
	l.size.y = R_FxClampFinite( 0.01f, 64.0f, l.size.y, 1.0f );
	l.scroll.x = R_FxClampFinite( -64.0f, 64.0f, l.scroll.x, 0.0f );
	l.scroll.y = R_FxClampFinite( -64.0f, 64.0f, l.scroll.y, 0.0f );
	l.distortStrength = R_FxClampFinite( -16.0f, 16.0f, l.distortStrength, 0.0f );
	l.distortFreq = R_FxClampFinite( 0.01f, 64.0f, l.distortFreq, 1.0f );
	l.exposure = R_FxClampFinite( -12.0f, 12.0f, l.exposure, 0.0f );
	l.contrast = R_FxClampFinite( 0.0f, 4.0f, l.contrast, 1.0f );
	l.saturation = R_FxClampFinite( 0.0f, 4.0f, l.saturation, 1.0f );
	l.hue = R_FxClampFinite( -360.0f, 360.0f, l.hue, 0.0f );
	l.curve.x = R_FxClampFinite( -1.0f, 1.0f, l.curve.x, 0.0f );
	l.curve.y = R_FxClampFinite( 0.1f, 4.0f, l.curve.y, 1.0f );
	l.curve.z = R_FxClampFinite( 0.0f, 4.0f, l.curve.z, 1.0f );
}

static void R_SanitizeFxVolumeSpec( fxVolumeSpec_t& s )
{
	s.cols = idMath::ClampInt( 1, 64, s.cols );
	s.rows = idMath::ClampInt( 1, 64, s.rows );
	const int maxFrames = s.cols * s.rows;
	s.frameCount = idMath::ClampInt( 1, Max( 1, maxFrames ), s.frameCount );
	s.fps = R_FxClampFinite( -240.0f, 240.0f, s.fps, 0.0f );
	s.phase = R_FxClampFinite( -4096.0f, 4096.0f, s.phase, 0.0f );
	s.scrubParm = idMath::ClampInt( 0, MAX_FX_SHADER_PARMS - 1, s.scrubParm );
	s.spriteSize.x = R_FxClampFinite( 0.01f, 64.0f, s.spriteSize.x, 1.0f );
	s.spriteSize.y = R_FxClampFinite( 0.01f, 64.0f, s.spriteSize.y, 1.0f );
	R_SanitizeFxLayerSpec( s.bottom );
	R_SanitizeFxLayerSpec( s.top );
	s.opacity = R_FxClampFinite( 0.0f, 1.0f, s.opacity, 1.0f );
	s.topWarpsBottom = R_FxClampFinite( 0.0f, 4.0f, s.topWarpsBottom, 0.0f );
	s.depthFeather = R_FxClampFinite( 0.0f, 1024.0f, s.depthFeather, 16.0f );
	s.edgeFeather = R_FxClampFinite( 0.0f, 0.5f, s.edgeFeather, 0.1f );
}

static void R_SanitizeRenderFxVolume( renderFxVolume_t& v )
{
	if( !R_FxFinite( v.origin.x ) || !R_FxFinite( v.origin.y ) || !R_FxFinite( v.origin.z ) )
	{
		v.origin.Zero();
	}
	bool axisOk = true;
	for( int i = 0; i < 3 && axisOk; i++ )
	{
		if( !R_FxFinite( v.axis[i].x ) || !R_FxFinite( v.axis[i].y ) || !R_FxFinite( v.axis[i].z ) || v.axis[i].LengthSqr() < 1e-6f )
		{
			axisOk = false;
		}
	}
	if( !axisOk )
	{
		v.axis.Identity();
	}
	// WP-SFX0: clamp radius to 2048 so billboard world AABB span (2*sqrt(3)*2048 = 7094.5) stays below BoundsInAreas's 1e4 cutoff
	v.radius.x = R_FxClampFinite( 0.5f, 2048.0f, idMath::Fabs( v.radius.x ), 64.0f );
	v.radius.y = R_FxClampFinite( 0.5f, 2048.0f, idMath::Fabs( v.radius.y ), 64.0f );
	v.radius.z = R_FxClampFinite( 0.5f, 2048.0f, idMath::Fabs( v.radius.z ), 64.0f );
	for( int i = 0; i < MAX_FX_SHADER_PARMS; i++ )
	{
		v.shaderParms[i] = R_FxFinite( v.shaderParms[i] ) ? v.shaderParms[i] : 0.0f;
	}
	v.spriteSizeScale.x = R_FxClampFinite( 0.01f, 64.0f, v.spriteSizeScale.x, 1.0f );
	v.spriteSizeScale.y = R_FxClampFinite( 0.01f, 64.0f, v.spriteSizeScale.y, 1.0f );
	v.bottomSizeScale.x = R_FxClampFinite( 0.01f, 64.0f, v.bottomSizeScale.x, 1.0f );
	v.bottomSizeScale.y = R_FxClampFinite( 0.01f, 64.0f, v.bottomSizeScale.y, 1.0f );
	v.topSizeScale.x = R_FxClampFinite( 0.01f, 64.0f, v.topSizeScale.x, 1.0f );
	v.topSizeScale.y = R_FxClampFinite( 0.01f, 64.0f, v.topSizeScale.y, 1.0f );
	v.opacityScale = R_FxClampFinite( 0.0f, 4.0f, v.opacityScale, 1.0f );
	if( v.blendOverride > FX_BLEND_ALPHA )
	{
		v.blendOverride = -1;
	}
	if( !R_FxFinite( v.startTimeSec ) )
	{
		v.startTimeSec = 0.0f;
	}
	v.debugName[sizeof( v.debugName ) - 1] = '\0';
	R_SanitizeFxVolumeSpec( v.liveOverride );
}

void R_ResolveEffectiveFxVolumeSpec( const renderFxVolume_t& vol, fxVolumeSpec_t& out )
{
	if( vol.hasLiveOverride )
	{
		out = vol.liveOverride;
		R_SanitizeFxVolumeSpec( out );
		return;
	}

	const fxVolumeSpec_t* matSpec = ( vol.material != NULL ) ? vol.material->GetFxVolumeSpec() : NULL;
	if( matSpec != NULL )
	{
		out = *matSpec;
	}
	else
	{
		R_InitDefaultFxVolumeSpec( out );
	}

	out.spriteSize.x *= vol.spriteSizeScale.x;
	out.spriteSize.y *= vol.spriteSizeScale.y;
	out.bottom.size.x *= vol.bottomSizeScale.x;
	out.bottom.size.y *= vol.bottomSizeScale.y;
	out.top.size.x *= vol.topSizeScale.x;
	out.top.size.y *= vol.topSizeScale.y;
	out.opacity = idMath::ClampFloat( 0.0f, 1.0f, out.opacity * vol.opacityScale );

	if( vol.blendOverride >= 0 && vol.blendOverride <= FX_BLEND_ALPHA )
	{
		out.blendMode = ( fxBlendMode_t )vol.blendOverride;
	}
	if( vol.topWarpsBottomOverride >= 0.0f )
	{
		out.topWarpsBottom = vol.topWarpsBottomOverride;
	}
	if( vol.depthFeatherOverride >= 0.0f )
	{
		out.depthFeather = vol.depthFeatherOverride;
	}
	if( vol.edgeFeatherOverride >= 0.0f )
	{
		out.edgeFeather = vol.edgeFeatherOverride;
	}
	if( vol.billboardOverride >= 0 )
	{
		out.billboard = ( vol.billboardOverride > 0 );
	}
	R_SanitizeFxVolumeSpec( out );
}

static void R_FxVolumeDeriveBounds( idRenderFxVolumeLocal* def )
{
	fxVolumeSpec_t spec;
	R_ResolveEffectiveFxVolumeSpec( def->parms, spec );

	const idVec3& r = def->parms.radius;
	if( spec.billboard )
	{
		// Billboard rotates freely inside sphere of radius |r|, keep conservative world AABB
		const float maxExt = Max( 1.0f, r.Length() );
		const idVec3 ext( maxExt, maxExt, maxExt );
		def->worldBounds[0] = def->parms.origin - ext;
		def->worldBounds[1] = def->parms.origin + ext;
	}
	else
	{
		const idMat3& a = def->parms.axis;
		const idVec3 ext(
			idMath::Fabs( a[0].x ) * r.x + idMath::Fabs( a[1].x ) * r.y + idMath::Fabs( a[2].x ) * r.z,
			idMath::Fabs( a[0].y ) * r.x + idMath::Fabs( a[1].y ) * r.y + idMath::Fabs( a[2].y ) * r.z,
			idMath::Fabs( a[0].z ) * r.x + idMath::Fabs( a[1].z ) * r.y + idMath::Fabs( a[2].z ) * r.z );
		def->worldBounds[0] = def->parms.origin - ext;
		def->worldBounds[1] = def->parms.origin + ext;
	}
}

qhandle_t idRenderWorldLocal::AddFxVolumeDef( const renderFxVolume_t* vol )
{
	if( vol == NULL )
	{
		common->Warning( "idRenderWorld::AddFxVolumeDef: NULL volume" );
		return -1;
	}
	int handle = fxVolumeDefs.FindNull();
	if( handle == -1 )
	{
		if( fxVolumeDefs.Num() >= MAX_FX_VOLUME_DEFS )
		{
			common->Warning( "idRenderWorld::AddFxVolumeDef: MAX_FX_VOLUME_DEFS (%d) exceeded", MAX_FX_VOLUME_DEFS );
			return -1;
		}
		handle = fxVolumeDefs.Append( NULL );
	}
	idRenderFxVolumeLocal* def = new( TAG_RENDER ) idRenderFxVolumeLocal;
	memset( def, 0, sizeof( *def ) );
	fxVolumeDefs[handle] = def;
	UpdateFxVolumeDef( handle, vol );
	return handle;
}

void idRenderWorldLocal::UpdateFxVolumeDef( qhandle_t handle, const renderFxVolume_t* vol )
{
	if( handle < 0 || handle >= fxVolumeDefs.Num() || fxVolumeDefs[handle] == NULL || vol == NULL )
	{
		common->Warning( "idRenderWorld::UpdateFxVolumeDef: invalid handle %i", handle );
		return;
	}
	idRenderFxVolumeLocal* def = fxVolumeDefs[handle];
	def->parms = *vol;
	R_SanitizeRenderFxVolume( def->parms );
	def->changeCount++;
	R_FxVolumeDeriveBounds( def );
}

void idRenderWorldLocal::FreeFxVolumeDef( qhandle_t handle )
{
	if( handle < 0 || handle >= fxVolumeDefs.Num() || fxVolumeDefs[handle] == NULL )
	{
		return;
	}
	delete fxVolumeDefs[handle];
	fxVolumeDefs[handle] = NULL;
}

const renderFxVolume_t* idRenderWorldLocal::GetRenderFxVolume( qhandle_t handle ) const
{
	if( handle < 0 || handle >= fxVolumeDefs.Num() || fxVolumeDefs[handle] == NULL )
	{
		return NULL;
	}
	return &fxVolumeDefs[handle]->parms;
}

int idRenderWorldLocal::GetNumFxVolumeDefs() const
{
	return fxVolumeDefs.Num();
}

void R_FxVolumesWorldFreed( idRenderWorldLocal* world )
{
	( void )world;
	s_FxVolumesWorldSerial.fetch_add( 1u, std::memory_order_release );
}

uint32 R_FxVolumesWorldSerial()
{
	return s_FxVolumesWorldSerial.load( std::memory_order_acquire );
}

// WP-SFX4 (Lane A, F2 P1-11): pure-sprite volumes without sandwich layers, edge feathering, live overrides, or debug mode
// bypass FxVolumePass completely and emit standard frontend quad drawSurfs (0.00 us idle Lane B).
static bool R_FxVolumeUsesLaneA( const idRenderFxVolumeLocal* def, const fxVolumeSpec_t& spec )
{
	if( def == NULL || def->parms.hasLiveOverride || r_fxVolumesDebug.GetInteger() != 0 )
	{
		return false;
	}
	const idMaterial* mat = def->parms.material;
	if( mat == NULL || !mat->HasAmbient() || mat->GetSpriteSheetSpec() == NULL || !mat->IsFxSpriteLaneA() )
	{
		return false;
	}
	if( spec.spriteImage == NULL || spec.bottom.type != FX_LAYER_NONE || spec.top.type != FX_LAYER_NONE || spec.edgeFeather > 1e-4f )
	{
		return false;
	}
	if( spec.spriteSize.x > 1.0f + 1e-4f || spec.spriteSize.y > 1.0f + 1e-4f )
	{
		return false;
	}
	if( spec.spriteImage->GetOpts().colorFormat == CFM_YCOCG_DXT5 )
	{
		return false;
	}
	if( spec.blendMode != FX_BLEND_ADD && spec.blendMode != FX_BLEND_ALPHA )
	{
		return false;
	}
	const fxVolumeSpec_t* matSpec = mat->GetFxVolumeSpec();
	if( matSpec == NULL || spec.blendMode != matSpec->blendMode
			|| idMath::Fabs( spec.depthFeather - matSpec->depthFeather ) > 1e-3f )
	{
		return false;
	}
	return true;
}

void R_FxVolumesCullView( viewDef_t* viewDef )
{
	if( viewDef == NULL )
	{
		return;
	}
	viewDef->fxVolumes = NULL;

	if( !r_fxVolumes.GetBool() || viewDef->renderWorld == NULL || viewDef->isSubview
			|| viewDef->isXraySubview || viewDef->isRefractMirror
			|| ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) != 0 )
	{
		return;
	}

	const idRenderWorldLocal* world = viewDef->renderWorld;
	const int numDefs = world->fxVolumeDefs.Num();
	if( numDefs <= 0 )
	{
		return;
	}

	struct fxCullCand_t
	{
		int		defHandle;
		float	viewDist;
		float	distSqr;
	};
	fxCullCand_t cands[MAX_FX_VOLUME_DEFS];
	int numCands = 0;

	const idVec3 eye = viewDef->renderView.vieworg;
	const idVec3 fwd = viewDef->renderView.viewaxis[0];

	for( int i = 0; i < numDefs && numCands < MAX_FX_VOLUME_DEFS; i++ )
	{
		const idRenderFxVolumeLocal* def = world->fxVolumeDefs[i];
		if( def == NULL || def->parms.hidden )
		{
			continue;
		}
		if( !def->parms.hasLiveOverride && ( def->parms.material == NULL || def->parms.material->GetFxVolumeSpec() == NULL ) )
		{
			continue;
		}

		if( idRenderMatrix::CullBoundsToMVP( viewDef->worldCullUnjitteredMVP, def->worldBounds ) )
		{
			continue;
		}

		// R2 P2-6: resolve spec and reject invisible / Lane A volumes BEFORE the BoundsInAreas BSP walk
		fxVolumeSpec_t spec;
		R_ResolveEffectiveFxVolumeSpec( def->parms, spec );
		if( spec.opacity <= 1e-4f )
		{
			continue;
		}
		if( spec.spriteImage == NULL && spec.bottom.type == FX_LAYER_NONE && spec.top.type == FX_LAYER_NONE && r_fxVolumesDebug.GetInteger() == 0 )
		{
			continue;
		}
		// WP-SFX4 (Lane A): exclude pure-sprite Lane A volumes from viewDef->fxVolumes (0.00 us idle FxVolumePass!)
		if( R_FxVolumeUsesLaneA( def, spec ) )
		{
			continue;
		}

		// Portal area visibility cull matching world geometry traversal
		if( viewDef->areaNum >= 0 && world->numPortalAreas > 0 )
		{
			int areas[32];
			const int numAreas = world->BoundsInAreas( def->worldBounds, areas, 32 );
			if( numAreas == 0 )
			{
				continue;
			}
			bool visibleInArea = ( numAreas == 32 );
			for( int a = 0; a < numAreas && !visibleInArea; a++ )
			{
				const int areaIdx = areas[a];
				if( areaIdx >= 0 && areaIdx < world->numPortalAreas && world->portalAreas[areaIdx].viewCount == tr.viewCount )
				{
					visibleInArea = true;
				}
			}
			if( !visibleInArea )
			{
				continue;
			}
		}

		const idVec3 delta = def->parms.origin - eye;
		fxCullCand_t& cand = cands[numCands++];
		cand.defHandle = i;
		cand.viewDist = delta * fwd;
		cand.distSqr = delta.LengthSqr();
	}

	if( numCands <= 0 )
	{
		return;
	}

	// Keep the nearest MAX_FX_VIEW_VOLUMES volumes when more are visible
	if( numCands > MAX_FX_VIEW_VOLUMES )
	{
		std::nth_element( cands, cands + MAX_FX_VIEW_VOLUMES, cands + numCands, []( const fxCullCand_t& a, const fxCullCand_t& b )
		{
			if( a.distSqr != b.distSqr )
			{
				return a.distSqr < b.distSqr;
			}
			return a.defHandle < b.defHandle;
		} );
		numCands = MAX_FX_VIEW_VOLUMES;
	}

	// Sort back-to-front by view depth so overlapping volumes blend predictably
	if( numCands > 1 )
	{
		std::sort( cands, cands + numCands, []( const fxCullCand_t& a, const fxCullCand_t& b )
		{
			if( a.viewDist != b.viewDist )
			{
				return a.viewDist > b.viewDist;
			}
			return a.defHandle < b.defHandle;
		} );
	}

	const int allocBytes = ( int )( offsetof( fxVolumeView_t, volumes ) + ( size_t )numCands * sizeof( fxVolumeDraw_t ) );
	fxVolumeView_t* out = ( fxVolumeView_t* )R_FrameAlloc( allocBytes, FRAME_ALLOC_VIEW_DEF );
	out->numVolumes = numCands;
	const float timeSec = ( float )viewDef->renderView.time[0] * 0.001f;
	for( int i = 0; i < numCands; i++ )
	{
		const idRenderFxVolumeLocal* def = world->fxVolumeDefs[cands[i].defHandle];
		fxVolumeDraw_t& dst = out->volumes[i];
		dst.origin = def->parms.origin;
		dst.axis = def->parms.axis;
		dst.radius = def->parms.radius;
		dst.viewDist = cands[i].viewDist;
		R_ResolveEffectiveFxVolumeSpec( def->parms, dst.spec );
		dst.entityColor.Set( def->parms.shaderParms[0], def->parms.shaderParms[1], def->parms.shaderParms[2], def->parms.shaderParms[3] );
		dst.scrubValue = def->parms.shaderParms[idMath::ClampInt( 0, MAX_FX_SHADER_PARMS - 1, dst.spec.scrubParm )];
		dst.startTimeSec = def->parms.startTimeSec;
		dst.emissiveScale = 1.0f;
		const idMaterial* mat = def->parms.material;
		if( mat != NULL && mat->IsEmissive() )
		{
			const int numRegs = mat->GetNumRegisters();
			const int scaleReg = mat->GetEmissiveScaleReg();
			if( numRegs > 0 && scaleReg >= 0 && scaleReg < numRegs )
			{
				float* regs = ( float* )R_FrameAlloc( numRegs * sizeof( float ), FRAME_ALLOC_SHADER_REGISTER );
				mat->EvaluateRegisters( regs, def->parms.shaderParms, viewDef->renderView.shaderParms, timeSec, NULL );
				dst.emissiveScale = Max( 0.0f, regs[scaleReg] * r_emissiveScale.GetFloat() );
			}
		}
		dst.defHandle = cands[i].defHandle;
		dst.glowKey = ( mat != NULL ) ? ( byte )mat->GetGlowKey() : ( byte )GLOW_KEY_NONE;
	}
	viewDef->fxVolumes = out;
}

// WP-SFX4 (Lane A, F2 P1-11): Emit standard frontend quad drawSurfs for pure-sprite fx_volume defs.
// Runs right after R_AddInGameGuis() and before R_SortDrawSurfs(), skipping subviews and RDF_IRRADIANCE.
void R_EmitLaneAFxVolumeDrawSurfs( viewDef_t* viewDef )
{
	if( !r_fxVolumes.GetBool() || r_fxVolumesDebug.GetInteger() != 0 || viewDef == NULL || viewDef->renderWorld == NULL
			|| viewDef->isSubview || viewDef->isXraySubview || viewDef->isRefractMirror
			|| ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) != 0 )
	{
		return;
	}

	const idRenderWorldLocal* world = viewDef->renderWorld;
	const int numDefs = world->fxVolumeDefs.Num();
	if( numDefs <= 0 )
	{
		return;
	}

	const int vpW = Max( 1, viewDef->viewport.x2 - viewDef->viewport.x1 + 1 );
	const int vpH = Max( 1, viewDef->viewport.y2 - viewDef->viewport.y1 + 1 );
	const float zNear = Max( idMath::Fabs( viewDef->projectionMatrix[3 * 4 + 2] ), 0.1f );
	const float timeSec = ( float )viewDef->renderView.time[0] * 0.001f;
	const idVec3 camRight = -viewDef->renderView.viewaxis[1];
	const idVec3 camUp = viewDef->renderView.viewaxis[2];

	static const triIndex_t kQuadIndices[6] = { 0, 2, 3, 0, 3, 1 };

	for( int i = 0; i < numDefs; i++ )
	{
		const idRenderFxVolumeLocal* def = world->fxVolumeDefs[i];
		if( def == NULL || def->parms.hidden )
		{
			continue;
		}
		if( def->parms.hasLiveOverride || def->parms.material == NULL
				|| !def->parms.material->IsFxSpriteLaneA()
				|| def->parms.material->GetFxVolumeSpec() == NULL )
		{
			continue;
		}
		if( idRenderMatrix::CullBoundsToMVP( viewDef->worldCullUnjitteredMVP, def->worldBounds ) )
		{
			continue;
		}

		// Portal area visibility cull matching R_FxVolumesCullView
		if( viewDef->areaNum >= 0 && world->numPortalAreas > 0 )
		{
			int areas[32];
			const int numAreas = world->BoundsInAreas( def->worldBounds, areas, 32 );
			if( numAreas == 0 )
			{
				continue;
			}
			bool visibleInArea = ( numAreas == 32 );
			for( int a = 0; a < numAreas && !visibleInArea; a++ )
			{
				const int areaIdx = areas[a];
				if( areaIdx >= 0 && areaIdx < world->numPortalAreas && world->portalAreas[areaIdx].viewCount == tr.viewCount )
				{
					visibleInArea = true;
				}
			}
			if( !visibleInArea )
			{
				continue;
			}
		}

		fxVolumeSpec_t spec;
		R_ResolveEffectiveFxVolumeSpec( def->parms, spec );
		if( spec.opacity <= 1e-4f || !R_FxVolumeUsesLaneA( def, spec ) )
		{
			continue;
		}

		idVec3 rightVec, upVec;
		if( spec.billboard )
		{
			const idVec3& r = def->parms.radius;
			const idVec3 cR( ( camRight * def->parms.axis[0] ) * r.x, ( camRight * def->parms.axis[1] ) * r.y, ( camRight * def->parms.axis[2] ) * r.z );
			const idVec3 cU( ( camUp * def->parms.axis[0] ) * r.x, ( camUp * def->parms.axis[1] ) * r.y, ( camUp * def->parms.axis[2] ) * r.z );
			const float halfW = Max( cR.Length(), 0.01f ) * spec.spriteSize.x;
			const float halfH = Max( cU.Length(), 0.01f ) * spec.spriteSize.y;
			rightVec = camRight * halfW;
			upVec = camUp * halfH;
		}
		else
		{
			rightVec = -def->parms.axis[1] * ( def->parms.radius.y * spec.spriteSize.x );
			upVec = def->parms.axis[2] * ( def->parms.radius.z * spec.spriteSize.y );
		}

		// Compute animated sprite frame matching fx_volume.ps.hlsl:391-428
		const int N = Max( 1, spec.frameCount );
		const float scrubVal = def->parms.shaderParms[idMath::ClampInt( 0, MAX_FX_SHADER_PARMS - 1, spec.scrubParm )];
		float continuousFrame = 0.0f;
		if( spec.playMode == FX_PLAY_SHADERVAR )
		{
			continuousFrame = idMath::ClampFloat( 0.0f, 0.99999f, scrubVal + spec.phase ) * ( float )N;
		}
		else if( spec.playMode == FX_PLAY_ONCE )
		{
			const float elapsed = Max( timeSec - def->parms.startTimeSec, 0.0f );
			continuousFrame = idMath::ClampFloat( 0.0f, ( float )( N - 1 ), elapsed * Max( spec.fps, 0.0f ) + spec.phase );
		}
		else if( spec.playMode == FX_PLAY_PINGPONG )
		{
			const float period = ( float )Max( N - 1, 1 );
			const float rawF = Max( timeSec * idMath::Fabs( spec.fps ) + spec.phase, 0.0f );
			const float cycle = fmodf( rawF, 2.0f * period );
			continuousFrame = ( cycle <= period ) ? cycle : ( 2.0f * period - cycle );
		}
		else // FX_PLAY_LOOP
		{
			const float rawF = timeSec * spec.fps + spec.phase;
			const float modF = fmodf( rawF, ( float )N );
			continuousFrame = ( modF < 0.0f ) ? ( modF + ( float )N ) : modF;
		}

		const int intFrame = idMath::ClampInt( 0, N - 1, ( int )floorf( continuousFrame ) );
		const float frac = idMath::ClampFloat( 0.0f, 1.0f, continuousFrame - ( float )intFrame );
		const uint32 f0 = ( uint32 )intFrame;
		const uint32 f1 = ( spec.playMode == FX_PLAY_LOOP ) ? ( uint32 )( ( intFrame + 1 ) % N ) : ( uint32 )Min( intFrame + 1, N - 1 );
		const uint8 blendFrac = ( spec.crossFade && N > 1 ) ? ( uint8 )idMath::ClampInt( 0, 255, idMath::Ftoi( frac * 255.0f + 0.5f ) ) : 0u;

		byte packedFrame[4];
		R_PackSpriteSheetFrame( packedFrame, f0, f1, blendFrac );
		const byte opacityByte = ( byte )idMath::ClampInt( 0, 255, idMath::Ftoi( idMath::ClampFloat( 0.0f, 1.0f, spec.opacity ) * 255.0f + 0.5f ) );

		idDrawVert verts[4];
		for( int v = 0; v < 4; v++ )
		{
			verts[v].Clear();
			verts[v].color[0] = 255;
			verts[v].color[1] = 255;
			verts[v].color[2] = 255;
			verts[v].color[3] = opacityByte;
			verts[v].color2[0] = packedFrame[0];
			verts[v].color2[1] = packedFrame[1];
			verts[v].color2[2] = packedFrame[2];
			verts[v].color2[3] = packedFrame[3];
		}
		verts[0].xyz = def->parms.origin - rightVec + upVec;
		verts[0].SetTexCoord( 0.0f, 0.0f );
		verts[1].xyz = def->parms.origin + rightVec + upVec;
		verts[1].SetTexCoord( 1.0f, 0.0f );
		verts[2].xyz = def->parms.origin - rightVec - upVec;
		verts[2].SetTexCoord( 0.0f, 1.0f );
		verts[3].xyz = def->parms.origin + rightVec - upVec;
		verts[3].SetTexCoord( 1.0f, 1.0f );

		// Compute bottom-up viewport-local scissorRect from 4 quad corners with near-plane edge clipping
		idVec4 clipPts[4];
		float minNdcX = 1.0f, minNdcY = 1.0f, maxNdcX = -1.0f, maxNdcY = -1.0f;
		bool anyInFront = false;
		auto accumNdc = [&]( float nx, float ny )
		{
			minNdcX = Min( minNdcX, nx );
			minNdcY = Min( minNdcY, ny );
			maxNdcX = Max( maxNdcX, nx );
			maxNdcY = Max( maxNdcY, ny );
			anyInFront = true;
		};
		for( int v = 0; v < 4; v++ )
		{
			viewDef->worldCullMVP.TransformPoint( verts[v].xyz, clipPts[v] );
			if( clipPts[v].w >= zNear )
			{
				const float invW = 1.0f / clipPts[v].w;
				accumNdc( clipPts[v].x * invW, clipPts[v].y * invW );
			}
		}
		static const int kQuadEdges[4][2] = { { 0, 1 }, { 1, 3 }, { 3, 2 }, { 2, 0 } };
		const float invNear = 1.0f / zNear;
		for( int e = 0; e < 4; e++ )
		{
			const idVec4& a = clipPts[kQuadEdges[e][0]];
			const idVec4& b = clipPts[kQuadEdges[e][1]];
			const bool aIn = ( a.w >= zNear );
			const bool bIn = ( b.w >= zNear );
			if( aIn != bIn )
			{
				const float denom = b.w - a.w;
				if( idMath::Fabs( denom ) > 1e-6f )
				{
					const float t = idMath::ClampFloat( 0.0f, 1.0f, ( zNear - a.w ) / denom );
					accumNdc( ( a.x + t * ( b.x - a.x ) ) * invNear, ( a.y + t * ( b.y - a.y ) ) * invNear );
				}
			}
		}
		if( !anyInFront )
		{
			continue;
		}
		minNdcX = idMath::ClampFloat( -1.0f, 1.0f, minNdcX );
		minNdcY = idMath::ClampFloat( -1.0f, 1.0f, minNdcY );
		maxNdcX = idMath::ClampFloat( -1.0f, 1.0f, maxNdcX );
		maxNdcY = idMath::ClampFloat( -1.0f, 1.0f, maxNdcY );

		idScreenRect scissor;
		scissor.Clear();
		scissor.x1 = ( short )idMath::ClampInt( 0, vpW - 1, ( int )floorf( ( minNdcX * 0.5f + 0.5f ) * ( float )vpW ) - 2 );
		scissor.x2 = ( short )idMath::ClampInt( scissor.x1, vpW - 1, ( int )ceilf( ( maxNdcX * 0.5f + 0.5f ) * ( float )vpW ) + 2 );
		scissor.y1 = ( short )idMath::ClampInt( 0, vpH - 1, ( int )floorf( ( minNdcY * 0.5f + 0.5f ) * ( float )vpH ) - 2 );
		scissor.y2 = ( short )idMath::ClampInt( scissor.y1, vpH - 1, ( int )ceilf( ( maxNdcY * 0.5f + 0.5f ) * ( float )vpH ) + 2 );
		if( !viewDef->scissor.IsEmpty() )
		{
			scissor.Intersect( viewDef->scissor );
		}
		if( scissor.IsEmpty() )
		{
			continue;
		}

		// Populate srfTriangles_t with valid bounds (F2 P1-11: required by R_SortDrawSurfs depth sort key)
		srfTriangles_t* tri = ( srfTriangles_t* )R_ClearedFrameAlloc( sizeof( *tri ), FRAME_ALLOC_SURFACE_TRIANGLES );
		tri->bounds.Clear();
		for( int v = 0; v < 4; v++ )
		{
			tri->bounds.AddPoint( verts[v].xyz );
		}
		tri->numVerts = 4;
		tri->numIndexes = 6;
		tri->particleQuads = true;
		tri->ambientCache = vertexCache.AllocVertex( verts, 4, sizeof( idDrawVert ), nullptr );
		tri->indexCache = vertexCache.AllocIndex( kQuadIndices, 6, sizeof( triIndex_t ), nullptr );

		const idMaterial* mat = def->parms.material;
		float* regs = ( float* )R_FrameAlloc( mat->GetNumRegisters() * sizeof( float ), FRAME_ALLOC_SHADER_REGISTER );
		mat->EvaluateRegisters( regs, def->parms.shaderParms, viewDef->renderView.shaderParms, timeSec, NULL );

		drawSurf_t* ds = ( drawSurf_t* )R_FrameAlloc( sizeof( *ds ), FRAME_ALLOC_DRAW_SURFACE );
		ds->frontEndGeo = tri;
		ds->numIndexes = 6;
		ds->ambientCache = tri->ambientCache;
		ds->indexCache = tri->indexCache;
		ds->jointCache = 0;
		ds->space = &viewDef->worldSpace;
		ds->material = mat;
		ds->extraGLState = 0;	// WP-SFX4: NEVER GLS_OVERRIDE
		ds->sort = mat->GetSort();
		ds->softParticle = ( spec.depthFeather > 0.0f ) ? 1 : 0;
		ds->particleStripFrames = 0;
		ds->surfFlags = SURF_FLAG_PARTICLE_QUAD;
		ds->scissorRect = scissor;
		ds->shaderRegisters = regs;

		R_LinkDrawSurfToView( ds, viewDef );
	}
}

static bool R_ParseFxLayerTypeStr( const char* s, fxLayerType_t& out )
{
	if( !idStr::Icmp( s, "none" ) )
	{
		out = FX_LAYER_NONE;
		return true;
	}
	if( !idStr::Icmp( s, "grade" ) )
	{
		out = FX_LAYER_GRADE;
		return true;
	}
	if( !idStr::Icmp( s, "heatHaze" ) )
	{
		out = FX_LAYER_HEATHAZE;
		return true;
	}
	if( !idStr::Icmp( s, "refraction" ) )
	{
		out = FX_LAYER_REFRACTION;
		return true;
	}
	return false;
}

static bool R_ParseFxChannelFeedStr( const char* s, fxChannelFeed_t& out )
{
	if( !idStr::Icmp( s, "rgba" ) )
	{
		out = FX_FEED_RGBA;
		return true;
	}
	if( !idStr::Icmp( s, "basecolor" ) || !idStr::Icmp( s, "basecolor_rgb" ) )
	{
		out = FX_FEED_BASECOLOR_RGB;
		return true;
	}
	if( !idStr::Icmp( s, "basecolor_a" ) )
	{
		out = FX_FEED_BASECOLOR_A;
		return true;
	}
	if( !idStr::Icmp( s, "normal" ) )
	{
		out = FX_FEED_NORMAL;
		return true;
	}
	if( !idStr::Icmp( s, "roughness" ) )
	{
		out = FX_FEED_ROUGHNESS;
		return true;
	}
	if( !idStr::Icmp( s, "metallic" ) )
	{
		out = FX_FEED_METALLIC;
		return true;
	}
	if( !idStr::Icmp( s, "ao" ) )
	{
		out = FX_FEED_AO;
		return true;
	}
	if( !idStr::Icmp( s, "slot_a" ) )
	{
		out = FX_FEED_SLOT_A;
		return true;
	}
	if( !idStr::Icmp( s, "emissive" ) )
	{
		out = FX_FEED_EMISSIVE;
		return true;
	}
	return false;
}

static bool R_ApplyFxLayerCmd( fxLayerSpec_t& layer, const char* subField, const idCmdArgs& args )
{
	if( !idStr::Icmp( subField, "type" ) && args.Argc() >= 4 )
	{
		return R_ParseFxLayerTypeStr( args.Argv( 3 ), layer.type );
	}
	if( !idStr::Icmp( subField, "feed" ) && args.Argc() >= 4 )
	{
		return R_ParseFxChannelFeedStr( args.Argv( 3 ), layer.feed );
	}
	if( !idStr::Icmp( subField, "size" ) && args.Argc() >= 5 )
	{
		layer.size.Set( ( float )atof( args.Argv( 3 ) ), ( float )atof( args.Argv( 4 ) ) );
		return true;
	}
	if( !idStr::Icmp( subField, "scroll" ) && args.Argc() >= 5 )
	{
		layer.scroll.Set( ( float )atof( args.Argv( 3 ) ), ( float )atof( args.Argv( 4 ) ) );
		return true;
	}
	if( !idStr::Icmp( subField, "distort" ) && args.Argc() >= 4 )
	{
		layer.distortStrength = ( float )atof( args.Argv( 3 ) );
		if( args.Argc() >= 5 )
		{
			layer.distortFreq = ( float )atof( args.Argv( 4 ) );
		}
		return true;
	}
	if( !idStr::Icmp( subField, "exposure" ) && args.Argc() >= 4 )
	{
		layer.exposure = ( float )atof( args.Argv( 3 ) );
		return true;
	}
	if( !idStr::Icmp( subField, "contrast" ) && args.Argc() >= 4 )
	{
		layer.contrast = ( float )atof( args.Argv( 3 ) );
		return true;
	}
	if( !idStr::Icmp( subField, "saturation" ) && args.Argc() >= 4 )
	{
		layer.saturation = ( float )atof( args.Argv( 3 ) );
		return true;
	}
	if( !idStr::Icmp( subField, "hue" ) && args.Argc() >= 4 )
	{
		layer.hue = ( float )atof( args.Argv( 3 ) );
		return true;
	}
	if( !idStr::Icmp( subField, "curves" ) && args.Argc() >= 6 )
	{
		layer.curve.Set( ( float )atof( args.Argv( 3 ) ), ( float )atof( args.Argv( 4 ) ), ( float )atof( args.Argv( 5 ) ) );
		return true;
	}
	return false;
}

void R_FxVolumeSet_f( const idCmdArgs& args )
{
	idRenderWorldLocal* world = tr.primaryWorld;
	if( world == NULL )
	{
		common->Printf( "fxVolumeSet: no active primaryWorld\n" );
		return;
	}
	if( args.Argc() < 2 || !idStr::Icmp( args.Argv( 1 ), "list" ) )
	{
		const int n = world->GetNumFxVolumeDefs();
		common->Printf( "FX volume defs (%d slots):\n", n );
		for( int i = 0; i < n; i++ )
		{
			const renderFxVolume_t* v = world->GetRenderFxVolume( i );
			if( v == NULL )
			{
				continue;
			}
			fxVolumeSpec_t eff;
			R_ResolveEffectiveFxVolumeSpec( *v, eff );
			common->Printf( "  [%d] %s origin=(%.1f %.1f %.1f) radius=(%.1f %.1f %.1f) blend=%d op=%.2f hidden=%d override=%d\n",
							i, v->debugName[0] ? v->debugName : "<unnamed>",
							v->origin.x, v->origin.y, v->origin.z,
							v->radius.x, v->radius.y, v->radius.z,
							( int )eff.blendMode, eff.opacity, v->hidden ? 1 : 0, v->hasLiveOverride ? 1 : 0 );
		}
		return;
	}

	const int handle = atoi( args.Argv( 1 ) );
	const renderFxVolume_t* cur = world->GetRenderFxVolume( handle );
	if( cur == NULL )
	{
		common->Warning( "fxVolumeSet: invalid volume handle %d", handle );
		return;
	}
	if( args.Argc() < 3 )
	{
		common->Printf( "usage: fxVolumeSet <handle|list> <reset|radius|sprite_size|bottom_size|top_size|blend|opacity|topWarpsBottom|depthFeather|edgeFeather|billboard|playMode|fps|crossFade|scrubParm|shaderParmN|bottom_<field>|top_<field>> <values...>\n" );
		return;
	}

	renderFxVolume_t edited = *cur;
	const char* field = args.Argv( 2 );
	if( !idStr::Icmp( field, "reset" ) )
	{
		edited.hasLiveOverride = false;
		world->UpdateFxVolumeDef( handle, &edited );
		return;
	}

	if( !edited.hasLiveOverride )
	{
		R_ResolveEffectiveFxVolumeSpec( edited, edited.liveOverride );
		edited.hasLiveOverride = true;
	}

	bool ok = false;
	if( !idStr::Icmp( field, "radius" ) && args.Argc() >= 6 )
	{
		edited.radius.Set( ( float )atof( args.Argv( 3 ) ), ( float )atof( args.Argv( 4 ) ), ( float )atof( args.Argv( 5 ) ) );
		ok = true;
	}
	else if( !idStr::Icmp( field, "sprite_size" ) && args.Argc() >= 5 )
	{
		edited.liveOverride.spriteSize.Set( ( float )atof( args.Argv( 3 ) ), ( float )atof( args.Argv( 4 ) ) );
		ok = true;
	}
	else if( !idStr::Icmp( field, "bottom_size" ) && args.Argc() >= 5 )
	{
		edited.liveOverride.bottom.size.Set( ( float )atof( args.Argv( 3 ) ), ( float )atof( args.Argv( 4 ) ) );
		ok = true;
	}
	else if( !idStr::Icmp( field, "top_size" ) && args.Argc() >= 5 )
	{
		edited.liveOverride.top.size.Set( ( float )atof( args.Argv( 3 ) ), ( float )atof( args.Argv( 4 ) ) );
		ok = true;
	}
	else if( !idStr::Icmp( field, "blend" ) && args.Argc() >= 4 )
	{
		const char* b = args.Argv( 3 );
		if( !idStr::Icmp( b, "add" ) )
		{
			edited.liveOverride.blendMode = FX_BLEND_ADD;
			ok = true;
		}
		else if( !idStr::Icmp( b, "subtract" ) )
		{
			edited.liveOverride.blendMode = FX_BLEND_SUBTRACT;
			ok = true;
		}
		else if( !idStr::Icmp( b, "overlay" ) )
		{
			edited.liveOverride.blendMode = FX_BLEND_OVERLAY;
			ok = true;
		}
		else if( !idStr::Icmp( b, "addsub" ) )
		{
			edited.liveOverride.blendMode = FX_BLEND_ADDSUB;
			ok = true;
		}
		else if( !idStr::Icmp( b, "alpha" ) )
		{
			edited.liveOverride.blendMode = FX_BLEND_ALPHA;
			ok = true;
		}
	}
	else if( !idStr::Icmp( field, "opacity" ) && args.Argc() >= 4 )
	{
		edited.liveOverride.opacity = ( float )atof( args.Argv( 3 ) );
		ok = true;
	}
	else if( !idStr::Icmp( field, "topWarpsBottom" ) && args.Argc() >= 4 )
	{
		edited.liveOverride.topWarpsBottom = ( float )atof( args.Argv( 3 ) );
		ok = true;
	}
	else if( !idStr::Icmp( field, "depthFeather" ) && args.Argc() >= 4 )
	{
		edited.liveOverride.depthFeather = ( float )atof( args.Argv( 3 ) );
		ok = true;
	}
	else if( !idStr::Icmp( field, "edgeFeather" ) && args.Argc() >= 4 )
	{
		edited.liveOverride.edgeFeather = ( float )atof( args.Argv( 3 ) );
		ok = true;
	}
	else if( !idStr::Icmp( field, "billboard" ) && args.Argc() >= 4 )
	{
		edited.liveOverride.billboard = ( atoi( args.Argv( 3 ) ) != 0 );
		ok = true;
	}
	else if( !idStr::Icmp( field, "playMode" ) && args.Argc() >= 4 )
	{
		const char* m = args.Argv( 3 );
		if( !idStr::Icmp( m, "loop" ) )
		{
			edited.liveOverride.playMode = FX_PLAY_LOOP;
			ok = true;
		}
		else if( !idStr::Icmp( m, "pingpong" ) )
		{
			edited.liveOverride.playMode = FX_PLAY_PINGPONG;
			ok = true;
		}
		else if( !idStr::Icmp( m, "once" ) )
		{
			edited.liveOverride.playMode = FX_PLAY_ONCE;
			edited.startTimeSec = ( float )tr.primaryRenderView.time[0] * 0.001f;
			ok = true;
		}
		else if( !idStr::Icmp( m, "shaderParm" ) )
		{
			edited.liveOverride.playMode = FX_PLAY_SHADERVAR;
			ok = true;
		}
	}
	else if( !idStr::Icmp( field, "fps" ) && args.Argc() >= 4 )
	{
		edited.liveOverride.fps = ( float )atof( args.Argv( 3 ) );
		ok = true;
	}
	else if( !idStr::Icmp( field, "crossFade" ) && args.Argc() >= 4 )
	{
		edited.liveOverride.crossFade = ( atoi( args.Argv( 3 ) ) != 0 );
		ok = true;
	}
	else if( !idStr::Icmp( field, "scrubParm" ) && args.Argc() >= 4 )
	{
		edited.liveOverride.scrubParm = atoi( args.Argv( 3 ) );
		ok = true;
	}
	else if( !idStr::Icmp( field, "hidden" ) && args.Argc() >= 4 )
	{
		edited.hidden = ( atoi( args.Argv( 3 ) ) != 0 );
		ok = true;
	}
	else if( !idStr::Icmpn( field, "shaderParm", 10 ) && args.Argc() >= 4 )
	{
		const int idx = atoi( field + 10 );
		if( idx >= 0 && idx < MAX_FX_SHADER_PARMS )
		{
			edited.shaderParms[idx] = ( float )atof( args.Argv( 3 ) );
			ok = true;
		}
	}
	else if( !idStr::Icmpn( field, "bottom_", 7 ) )
	{
		ok = R_ApplyFxLayerCmd( edited.liveOverride.bottom, field + 7, args );
	}
	else if( !idStr::Icmpn( field, "top_", 4 ) )
	{
		ok = R_ApplyFxLayerCmd( edited.liveOverride.top, field + 4, args );
	}

	if( ok )
	{
		world->UpdateFxVolumeDef( handle, &edited );
	}
	else
	{
		common->Warning( "fxVolumeSet: unknown/malformed field '%s'", field );
	}
}
