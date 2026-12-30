/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2024 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel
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
#include "Material_local.h"

std::atomic<int> g_loadedFractalMaterials( 0 );

int idMaterial::GetLoadedFractalMaterialCount()
{
	return g_loadedFractalMaterials.load( std::memory_order_relaxed );
}

idCVar r_useConstantMaterials( "r_useConstantMaterials", "1", CVAR_RENDERER | CVAR_BOOL, "use pre-calculated material registers if possible" );

/*

Any errors during parsing just set MF_DEFAULTED and return, rather than throwing
a hard error. This will cause the material to fall back to default material,
but otherwise let things continue.

Each material may have a set of calculations that must be evaluated before
drawing with it.

Every expression that a material uses can be evaluated at one time, which
will allow for perfect common subexpression removal when I get around to
writing it.

Without this, scrolling an entire surface could result in evaluating the
same texture matrix calculations a half dozen times.

  Open question: should I allow arbitrary per-vertex color, texCoord, and vertex
  calculations to be specified in the material code?

  Every stage will definately have a valid image pointer.

  We might want the ability to change the sort value based on conditionals,
  but it could be a hassle to implement,

*/

idCVar r_forceSoundOpAmplitude( "r_forceSoundOpAmplitude", "0", CVAR_FLOAT, "Don't call into the sound system for amplitudes" );
idCVar r_heatHazeUpgrade( "r_heatHazeUpgrade", "1", CVAR_RENDERER | CVAR_BOOL, "Auto-upgrade unmasked legacy heatHaze glass/water/ice stages to unified program refract (requires reloadDecls)" );

// ---- TRACK J ( bake prep, the owner's ruling 12 of 2026-12-03: "Sound-driven lights: bake them at a fixed level" ): the
// value of every `sound` expression that has a sound emitter while a bake draws or traces, set by R_BakeBegin from
// r_bakeSoundLevel and put back to -1 by R_BakeEnd ( and around the bake's moment hash ); below 0, outside a bake, the sound
// system's amplitude as before. An expression with no emitter ( a lamp no sound drives, or one whose sound waits for its
// trigger ) reads 0 in play, and so in a bake too ( review finding 3 ). The game is stopped and its thread idle during a
// bake, so no player's view is drawn while it is set. materialBakeSoundOps counts the `sound` expressions evaluated while it
// is 0 or more: R_BakeMoment sets it round one light's registers ( the main thread, a console command ); -1 otherwise ----
float materialBakeSoundLevel = -1.0f;
int materialBakeSoundOps = -1;
// ---- END TRACK J ----

// ---- TRACK S: counts the materials whose parsed data was thrown away ( a decl reload, a purge ): the
// shadow cache compares it, because a static shadow map may hold what the old material cast ----
int c_materialFrees = 0;
// ---- END TRACK S ----

/*
=============
idMaterial::CommonInit
=============
*/
void idMaterial::CommonInit()
{
	desc = "<none>";
	renderBump = "";
	dmapArgs.Clear();
	contentFlags = CONTENTS_SOLID;
	surfaceFlags = SURFTYPE_NONE;
	surfaceFuelKind = SURF_FUEL_NONE;
	materialFlags = 0;
	forwardTag = 0;
	sort = SS_BAD;
	subViewType = SUBVIEW_NONE;
	stereoEye = 0;
	coverage = MC_BAD;
	cullType = CT_FRONT_SIDED;
	deform = DFRM_NONE;
	numOps = 0;
	ops = NULL;
	numRegisters = 0;
	expressionRegisters = NULL;
	constantRegisters = NULL;
	numStages = 0;
	numAmbientStages = 0;
	stages = NULL;
	editorImage = NULL;
	lightFalloffImage = NULL;
	shouldCreateBackSides = false;
	entityGui = 0;
	fogLight = false;
	blendLight = false;
	ambientLight = false;
	noFog = false;
	hasSubview = false;
	allowOverlays = true;
	unsmoothedTangents = false;
	mikktspace = false; // RB
	gui = NULL;
	memset( deformRegisters, 0, sizeof( deformRegisters ) );
	editorAlpha = 1.0;
	spectrum = 0;
	polygonOffset = 0;
	suppressInSubview = false;
	refCount = 0;
	portalSky = false;
	readsSceneCopy = false;		// TRACK J ( WP-J32 )
	readsCurrentRender = false;
	ssrBloodStage = false;		// TRACK K ( WP-K6 )
	ssrGlassStage = false;		// Dedicated forward glass SSR
	glowKey = GLOW_KEY_NONE;		// WP-J21
	// ---- TRACK T ( WP-T2 ) ----
	softParticleDistance = 0.0f;
	noSoftParticle = false;
	// ---- END TRACK T ----
	// ---- MS ( A2 ) ----
	anisotropy = 0.0f;
	// ---- END MS ----
	// ---- WP-RETRO ( Wave 1A ) ----
	retroWeight = 1.0f;
	retroFalloff = 1.0f;
	retroDispersion = 0.0f;
	// ---- END WP-RETRO ----
	// ---- WP-E1 ( Wave 2C ) + WP-EMISSIVE ( SFX-D1 ) ----
	emissiveScaleReg = -1;
	emissiveBakeReg = -1;
	emissiveBaseReg = -1;
	emissiveMaskStrength = 0.0f;
	emissiveMaskMode = EMISSIVE_MASK_NONE;
	noEmissiveLight = false;
	emissiveSpecImage = NULL;
	// ---- END WP-E1 ----
	// ---- WP-DEC1 ( Wave 3A / H5 ) ----
	decalRoughness = -1.0f;
	decalNormalImage = NULL;
	decalMaskImage = NULL;
	// ---- END WP-DEC1 ----
	// ---- WP-DL0 ( Wave 3D ) ----
	dualLayer.bumpImage = NULL;
	dualLayer.diffuseImage = NULL;
	dualLayer.specularImage = NULL;
	dualLayer.diffuseColor.Set( 1.0f, 1.0f, 1.0f );
	dualLayer.specularColor.Set( 1.0f, 1.0f, 1.0f );
	dualLayer.bumpMatrix[0].Set( 1.0f, 0.0f, 0.0f, 0.0f );
	dualLayer.bumpMatrix[1].Set( 0.0f, 1.0f, 0.0f, 0.0f );
	dualLayer.diffuseMatrix[0].Set( 1.0f, 0.0f, 0.0f, 0.0f );
	dualLayer.diffuseMatrix[1].Set( 0.0f, 1.0f, 0.0f, 0.0f );
	dualLayer.heightSharpness = 0.15f;
	dualLayer.heightBias = 0.0f;
	dualLayer.hasRmaodB = false;
	dualLayer.blendFromRed = false;
	// ---- END WP-DL0 ----
	fastPathBumpImage = NULL;
	fastPathDiffuseImage = NULL;
	fastPathSpecularImage = NULL;
	canForwardList = false;
	deformDecl = NULL;

	// ---- WP-SLOT & WP-J16 ( Wave 4A ) ----
	slotMode = SLOT_NONE;
	slotParms.Zero();
	causticSurfaceAmp = 0.0f;
	// ---- END WP-SLOT & WP-J16 ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ) ----
	hasSubsurface = false;
	memset( &sssProfile, 0, sizeof( sssProfile ) );
	transClass = TRANS_NONE;
	transStrength = 0.0f;
	transThickness = 0.0f;
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- WP-BC7-SLOTS ( Stage 2 ) ----
	diffuseSlotMode = DIFFUSE_SLOT_NONE;
	specGSlotMode = SPEC_G_SLOT_METALLIC;
	metallicOverride = -1.0f;
	diffuseSlotParms.Zero();
	specGSlotParms.Zero();
	// ---- END WP-BC7-SLOTS ----
	// ---- WP-J15 & WP-J25 ( Wave 4C ) ----
	refractIsLiquid = false;
	refractUsesFrost = false;
	refractHasMirror = false;
	refractStageIndex = -1;
	refractMirrorWidth = 0;
	refractMirrorHeight = 0;
	// ---- END WP-J15 & WP-J25 ----
	memset( &glassPbrParms, 0, sizeof( glassPbrParms ) );
	glassPbrParms.primaryStage = -1;
	glassPbrParms.normalStageIndex = -1;
	glassPbrParms.maskStageIndex = -1;
	glassPbrParms.dirtStageIndex = -1;
	glassPbrParms.tintStageIndex = -1;
	glassPbrParms.slabThickness = 0.28f;
	glassPbrParms.ior = 1.515f;
	glassPbrParms.dispersion = 0.0f;
	glassPbrParms.normalScale = 1.0f;
	glassPbrParms.baseRoughness = 0.038f;
	// ---- WP-SPRITE-FX ( Stage 4 ) + WP-SFX1 / WP-SFX4 ----
	fxVolumeSpec = NULL;
	spriteSheetSpec = NULL;
	isFxSpriteLaneA = false;
	// ---- WP-RR9: GPU procedural wind sway ----
	windSwayMode = 0;
	windSwayParms.Zero();
	// ---- END WP-RR9 ----
	// ---- END WP-SPRITE-FX ----
	// ---- GX6: GPU fractal material ----
	fractalDecl = NULL;
	// ---- END GX6 ----
	// ---- WP-RR10: Dual-Phase FLOWMAP + Sludge & Retroreflective Eye Glow ----
	flowMapImage = NULL;
	flowNoiseImage = NULL;
	sludgeMapImage = NULL;
	flowParams.Set( 0.15f, 1.0f, 1.0f, 1.0f );
	sludgeParams.Set( 1.0f, 0.05f, 0.5f, 0.45f );
	retroEyeGlow = 0.0f;
	// ---- END WP-RR10 ----

	decalInfo.stayTime = 10000;
	decalInfo.fadeTime = 4000;
	decalInfo.start[0] = 1;
	decalInfo.start[1] = 1;
	decalInfo.start[2] = 1;
	decalInfo.start[3] = 1;
	decalInfo.end[0] = 0;
	decalInfo.end[1] = 0;
	decalInfo.end[2] = 0;
	decalInfo.end[3] = 0;
}


/*
=============
idMaterial::idMaterial
=============
*/
idMaterial::idMaterial()
{
	CommonInit();

	// we put this here instead of in CommonInit, because
	// we don't want it cleared when a material is purged
	surfaceArea = 0;
}

/*
=============
idMaterial::~idMaterial
=============
*/
idMaterial::~idMaterial()
{
}

/*
===============
idMaterial::FreeData
===============
*/
void idMaterial::FreeData()
{
	int i;

	if( stages )
	{
		c_materialFrees++;		// TRACK S: see the definition
		// delete any idCinematic textures
		for( i = 0; i < numStages; i++ )
		{
			if( stages[i].texture.cinematic != NULL )
			{
#if !defined( DMAP )
				delete stages[i].texture.cinematic;
#endif
				stages[i].texture.cinematic = NULL;
			}
			if( stages[i].newStage != NULL )
			{
				Mem_Free( stages[i].newStage );
				stages[i].newStage = NULL;
			}
			if( stages[i].stencilStage != nullptr )
			{
				Mem_Free( stages[i].stencilStage );
				stages[i].stencilStage = nullptr;
			}
		}
		R_StaticFree( stages );
		stages = NULL;
	}
	if( expressionRegisters != NULL )
	{
		R_StaticFree( expressionRegisters );
		expressionRegisters = NULL;
	}
	if( constantRegisters != NULL )
	{
		R_StaticFree( constantRegisters );
		constantRegisters = NULL;
	}
	if( ops != NULL )
	{
		R_StaticFree( ops );
		ops = NULL;
	}
	if( fxVolumeSpec != NULL )
	{
		Mem_Free( fxVolumeSpec );
		fxVolumeSpec = NULL;
	}
	if( spriteSheetSpec != NULL )
	{
		Mem_Free( spriteSheetSpec );
		spriteSheetSpec = NULL;
	}
	isFxSpriteLaneA = false;
	if( fractalDecl != NULL )
	{
		if( fractalDecl->zero == 0 && fractalDecl->stageIndex != 0xFFFF )
		{
			g_loadedFractalMaterials.fetch_sub( 1, std::memory_order_relaxed );
		}
		Mem_Free( fractalDecl );
		fractalDecl = NULL;
	}
	dmapArgs.Clear();
}

/*
==============
idMaterial::GetEditorImage
==============
*/
idImage* idMaterial::GetEditorImage() const
{
	if( editorImage )
	{
		return editorImage;
	}

	// if we don't have an editorImageName, use the first stage image
	if( !editorImageName.Length() )
	{
		// _D3XP :: First check for a diffuse image, then use the first
		if( numStages && stages )
		{
			int i;
			for( i = 0; i < numStages; i++ )
			{
				if( stages[i].lighting == SL_DIFFUSE )
				{
					editorImage = stages[i].texture.image;
					break;
				}
			}
			if( !editorImage )
			{
				editorImage = stages[0].texture.image;
			}
		}
		else
		{
			editorImage = globalImages->defaultImage;
		}
	}
	else
	{
		// look for an explicit one
		// RB: changed to TD_DIFFUSE because BFG didn't ship the editor images and
		// the qer_editorImage might be the same as the diffusemap
		editorImage = globalImages->ImageFromFile( editorImageName, TF_DEFAULT, TR_REPEAT, TD_DIFFUSE );

		// look for the diffusemap alternative like TrenchBroom does
		// this is required to have the texture dimensions for the convertMapToValve220 cmd
		if( editorImage && /*editorImage->IsLoaded() &&*/ editorImage->IsDefaulted() )
		{
			// _D3XP :: First check for a diffuse image, then use the first
			if( numStages && stages )
			{
				int i;
				for( i = 0; i < numStages; i++ )
				{
					if( stages[i].lighting == SL_DIFFUSE )
					{
						editorImage = stages[i].texture.image;
						break;
					}
				}
				if( !editorImage )
				{
					editorImage = stages[0].texture.image;
				}
			}
		}
	}

	if( !editorImage )
	{
		editorImage = globalImages->defaultImage;
	}

	return editorImage;
}

// RB - just look for first stage and fallback to editor image like D3Radiant does
idImage* idMaterial::GetLightEditorImage() const
{
	if( numStages && stages )
	{
		for( int i = 0; i < numStages; i++ )
		{
			idImage* image = stages[i].texture.image;
			if( image )
			{
				return image;
			}
		}
	}

	return GetEditorImage();
}
// RB end

// info parms
/*
===============================================================================

	Unified Surface Type Table (6-bit surfTypes_t, 0..38 defined of 64)

	Single source of truth for acoustics (400 Hz / 2.5 kHz / 15 kHz),
	footsteps/AI stealth, ballistics/impacts, physics, and Doom 3 legacy
	fallbacks. Shared by RBDoom3BFG (renderer, d3xp, sound) and rbdmap.

	Slots 0..15, BASE (22), and SHEETMETAL (23) keep exact Rev 8.3 acoustic
	floats so existing bakes remain byte-for-byte compatible.
	Valve phonon.h presets (16..21) retain Valve's 400 Hz level loss with
	physically grounded architectural scattering and monotone mass-law M/H
	transmission (fixing flat L/M transmission in raw phonon.h brick/plaster).

===============================================================================
*/
static const surfTypeInfo_t surfTypeTable[] =
{
	// ID                name           absorption[L,M,H]         scat   transmission[L,M,H]        footSuffix    fVol  aiHr  impactFx          decal         penR  rCh   rDeg   fric  rest  dens    drag  legacy
	{ SURFTYPE_NONE,       "none",        { 0.10f, 0.20f, 0.30f }, 0.05f, { 0.100f, 0.050f, 0.030f }, "",           1.00f, 1.00f, SURF_FX_SPARK,    "metal",      0.50f, 0.25f, 15.0f, 0.70f, 0.35f, 1500.0f, 0.00f, SURFTYPE_NONE },
	{ SURFTYPE_METAL,      "metal",       { 0.08f, 0.10f, 0.14f }, 0.20f, { 0.050f, 0.015f, 0.005f }, "metal",      1.10f, 1.15f, SURF_FX_SPARK,    "metal",      0.90f, 0.70f, 30.0f, 0.50f, 0.55f, 7850.0f, 0.00f, SURFTYPE_METAL },
	{ SURFTYPE_STONE,      "stone",       { 0.05f, 0.07f, 0.08f }, 0.05f, { 0.015f, 0.002f, 0.001f }, "stone",      1.00f, 1.00f, SURF_FX_SPARK,    "stone",      0.85f, 0.55f, 22.0f, 0.75f, 0.50f, 2400.0f, 0.00f, SURFTYPE_STONE },
	{ SURFTYPE_FLESH,      "flesh",       { 0.30f, 0.50f, 0.65f }, 0.40f, { 0.050f, 0.020f, 0.010f }, "flesh",      0.60f, 0.55f, SURF_FX_BLOOD,    "flesh",      0.28f, 0.00f,  0.0f, 0.45f, 0.10f, 1050.0f, 0.05f, SURFTYPE_FLESH },
	{ SURFTYPE_WOOD,       "wood",        { 0.11f, 0.07f, 0.06f }, 0.05f, { 0.070f, 0.014f, 0.005f }, "wood",       0.90f, 0.90f, SURF_FX_SPLINTER, "wood",       0.35f, 0.25f, 15.0f, 0.55f, 0.35f,  650.0f, 0.00f, SURFTYPE_WOOD },
	{ SURFTYPE_CARDBOARD,  "cardboard",   { 0.20f, 0.30f, 0.35f }, 0.30f, { 0.300f, 0.150f, 0.080f }, "cardboard",  0.75f, 0.75f, SURF_FX_SMOKE,    "cardboard",  0.08f, 0.00f,  0.0f, 0.55f, 0.15f,  350.0f, 0.00f, SURFTYPE_CARDBOARD },
	{ SURFTYPE_LIQUID,     "liquid",      { 0.01f, 0.01f, 0.02f }, 0.05f, { 0.000f, 0.000f, 0.000f }, "liquid",     1.15f, 1.30f, SURF_FX_SPLASH,   "none",       0.40f, 0.65f, 12.0f, 0.10f, 0.00f, 1000.0f, 0.35f, SURFTYPE_LIQUID },
	{ SURFTYPE_GLASS,      "glass",       { 0.06f, 0.03f, 0.02f }, 0.05f, { 0.060f, 0.044f, 0.011f }, "glass",      1.20f, 1.25f, SURF_FX_SHATTER,  "glass",      0.12f, 0.25f, 12.0f, 0.35f, 0.50f, 2500.0f, 0.00f, SURFTYPE_GLASS },
	{ SURFTYPE_PLASTIC,    "plastic",     { 0.05f, 0.06f, 0.07f }, 0.10f, { 0.080f, 0.040f, 0.020f }, "plastic",    0.85f, 0.80f, SURF_FX_SMOKE,    "plastic",    0.22f, 0.20f, 15.0f, 0.45f, 0.40f, 1150.0f, 0.00f, SURFTYPE_PLASTIC },
	{ SURFTYPE_RICOCHET,   "ricochet",    { 0.08f, 0.10f, 0.14f }, 0.20f, { 0.050f, 0.015f, 0.005f }, "ricochet",   1.10f, 1.15f, SURF_FX_RICOCHET, "metal",      1.00f, 0.95f, 45.0f, 0.50f, 0.65f, 7900.0f, 0.00f, SURFTYPE_METAL },
	{ SURFTYPE_10,         "surftype10",  { 0.10f, 0.20f, 0.30f }, 0.05f, { 0.100f, 0.050f, 0.030f }, "surftype10", 1.00f, 1.00f, SURF_FX_SPARK,    "metal",      0.50f, 0.25f, 15.0f, 0.70f, 0.35f, 1500.0f, 0.00f, SURFTYPE_10 },
	{ SURFTYPE_11,         "surftype11",  { 0.10f, 0.20f, 0.30f }, 0.05f, { 0.100f, 0.050f, 0.030f }, "surftype11", 1.00f, 1.00f, SURF_FX_SPARK,    "metal",      0.50f, 0.25f, 15.0f, 0.70f, 0.35f, 1500.0f, 0.00f, SURFTYPE_11 },
	{ SURFTYPE_12,         "surftype12",  { 0.10f, 0.20f, 0.30f }, 0.05f, { 0.100f, 0.050f, 0.030f }, "surftype12", 1.00f, 1.00f, SURF_FX_SPARK,    "metal",      0.50f, 0.25f, 15.0f, 0.70f, 0.35f, 1500.0f, 0.00f, SURFTYPE_12 },
	{ SURFTYPE_13,         "surftype13",  { 0.10f, 0.20f, 0.30f }, 0.05f, { 0.100f, 0.050f, 0.030f }, "surftype13", 1.00f, 1.00f, SURF_FX_SPARK,    "metal",      0.50f, 0.25f, 15.0f, 0.70f, 0.35f, 1500.0f, 0.00f, SURFTYPE_13 },
	{ SURFTYPE_14,         "surftype14",  { 0.10f, 0.20f, 0.30f }, 0.05f, { 0.100f, 0.050f, 0.030f }, "surftype14", 1.00f, 1.00f, SURF_FX_SPARK,    "metal",      0.50f, 0.25f, 15.0f, 0.70f, 0.35f, 1500.0f, 0.00f, SURFTYPE_14 },
	{ SURFTYPE_15,         "surftype15",  { 0.10f, 0.20f, 0.30f }, 0.05f, { 0.100f, 0.050f, 0.030f }, "surftype15", 1.00f, 1.00f, SURF_FX_SPARK,    "metal",      0.50f, 0.25f, 15.0f, 0.70f, 0.35f, 1500.0f, 0.00f, SURFTYPE_15 },

	// 16..21: Valve Steam Audio presets (raw phonon.h scat=0.05 & flat brick/plaster trans improved for realistic scattering & LPF muffle)
	{ SURFTYPE_BRICK,      "brick",       { 0.03f, 0.04f, 0.07f }, 0.20f, { 0.015f, 0.003f, 0.001f }, "brick",      1.00f, 1.00f, SURF_FX_DUST,     "brick",      0.75f, 0.40f, 18.0f, 0.80f, 0.45f, 1900.0f, 0.00f, SURFTYPE_STONE },
	{ SURFTYPE_CERAMIC,    "ceramic",     { 0.01f, 0.02f, 0.02f }, 0.05f, { 0.060f, 0.025f, 0.008f }, "ceramic",    1.10f, 1.10f, SURF_FX_SHATTER,  "ceramic",    0.38f, 0.35f, 15.0f, 0.45f, 0.50f, 2300.0f, 0.00f, SURFTYPE_STONE },
	{ SURFTYPE_GRAVEL,     "gravel",      { 0.60f, 0.70f, 0.80f }, 0.60f, { 0.031f, 0.012f, 0.008f }, "gravel",     1.25f, 1.35f, SURF_FX_DIRT,     "dirt",       0.55f, 0.25f, 15.0f, 0.65f, 0.15f, 1650.0f, 0.08f, SURFTYPE_STONE },
	{ SURFTYPE_CARPET,     "carpet",      { 0.24f, 0.69f, 0.73f }, 0.30f, { 0.020f, 0.005f, 0.003f }, "carpet",     0.40f, 0.35f, SURF_FX_FABRIC,   "cloth",      0.25f, 0.05f,  8.0f, 0.80f, 0.12f,  300.0f, 0.00f, SURFTYPE_CARDBOARD },
	{ SURFTYPE_PLASTER,    "plaster",     { 0.12f, 0.06f, 0.04f }, 0.10f, { 0.056f, 0.018f, 0.004f }, "plaster",    0.85f, 0.85f, SURF_FX_DUST,     "plaster",    0.32f, 0.15f, 12.0f, 0.60f, 0.25f, 1600.0f, 0.00f, SURFTYPE_STONE },
	{ SURFTYPE_ROCK,       "rock",        { 0.13f, 0.20f, 0.24f }, 0.45f, { 0.015f, 0.002f, 0.001f }, "rock",       1.00f, 1.00f, SURF_FX_DUST,     "stone",      0.95f, 0.60f, 25.0f, 0.80f, 0.50f, 2650.0f, 0.00f, SURFTYPE_STONE },

	// 22..23: D3-Sink architectural panel & thin flexing sheetmetal (LOCKED Rev 8.3 acoustics)
	{ SURFTYPE_BASE,       "base",        { 0.10f, 0.13f, 0.18f }, 0.25f, { 0.100f, 0.050f, 0.030f }, "base",       1.05f, 1.05f, SURF_FX_SPARK,    "metal",      0.60f, 0.50f, 22.0f, 0.55f, 0.45f, 2200.0f, 0.00f, SURFTYPE_METAL },
	{ SURFTYPE_SHEETMETAL, "sheetmetal",  { 0.20f, 0.07f, 0.06f }, 0.05f, { 0.200f, 0.025f, 0.010f }, "sheetmetal", 1.25f, 1.30f, SURF_FX_SPARK,    "metal",      0.22f, 0.45f, 20.0f, 0.50f, 0.28f, 7850.0f, 0.00f, SURFTYPE_METAL },

	// 24..38: Extended physical & acoustic surface classes (non-locked rows satisfy energy conservation 1 - abs + trans <= 1)
	{ SURFTYPE_GRATE,      "grate",       { 0.90f, 0.80f, 0.65f }, 0.55f, { 0.880f, 0.780f, 0.600f }, "grate",      1.25f, 1.30f, SURF_FX_SPARK,    "none",       0.10f, 0.15f, 15.0f, 0.75f, 0.30f, 2500.0f, 0.00f, SURFTYPE_METAL },
	{ SURFTYPE_DIRT,       "dirt",        { 0.25f, 0.45f, 0.60f }, 0.45f, { 0.012f, 0.002f, 0.001f }, "dirt",       0.65f, 0.65f, SURF_FX_DIRT,     "dirt",       0.65f, 0.15f, 12.0f, 0.70f, 0.10f, 1500.0f, 0.03f, SURFTYPE_CARDBOARD },
	{ SURFTYPE_SNOW,       "snow",        { 0.45f, 0.75f, 0.90f }, 0.55f, { 0.060f, 0.015f, 0.004f }, "snow",       0.50f, 0.45f, SURF_FX_SNOW,     "snow",       0.12f, 0.02f,  6.0f, 0.30f, 0.05f,  300.0f, 0.20f, SURFTYPE_CARDBOARD },
	{ SURFTYPE_MUD,        "mud",         { 0.15f, 0.30f, 0.40f }, 0.30f, { 0.015f, 0.003f, 0.001f }, "mud",        0.85f, 0.85f, SURF_FX_MUD,      "mud",        0.50f, 0.05f,  8.0f, 0.25f, 0.02f, 1750.0f, 0.30f, SURFTYPE_LIQUID },
	{ SURFTYPE_ICE,        "ice",         { 0.02f, 0.03f, 0.04f }, 0.08f, { 0.035f, 0.010f, 0.003f }, "ice",        1.05f, 1.05f, SURF_FX_SHATTER,  "ice",        0.42f, 0.55f, 20.0f, 0.06f, 0.45f,  917.0f, 0.00f, SURFTYPE_GLASS },
	{ SURFTYPE_SAND,       "sand",        { 0.40f, 0.60f, 0.72f }, 0.50f, { 0.018f, 0.003f, 0.001f }, "sand",       0.55f, 0.50f, SURF_FX_DIRT,     "dirt",       0.70f, 0.10f, 10.0f, 0.65f, 0.05f, 1600.0f, 0.15f, SURFTYPE_CARDBOARD },
	{ SURFTYPE_FOLIAGE,    "foliage",     { 0.78f, 0.60f, 0.78f }, 0.55f, { 0.750f, 0.450f, 0.200f }, "foliage",    0.85f, 0.95f, SURF_FX_FOLIAGE,  "none",       0.05f, 0.00f,  0.0f, 0.55f, 0.05f,  200.0f, 0.18f, SURFTYPE_CARDBOARD },
	{ SURFTYPE_RUBBER,     "rubber",      { 0.06f, 0.14f, 0.22f }, 0.15f, { 0.050f, 0.012f, 0.004f }, "rubber",     0.45f, 0.40f, SURF_FX_SMOKE,    "rubber",     0.30f, 0.35f, 25.0f, 1.05f, 0.75f, 1150.0f, 0.00f, SURFTYPE_PLASTIC },
	{ SURFTYPE_CLOTH,      "cloth",       { 0.65f, 0.60f, 0.75f }, 0.40f, { 0.650f, 0.250f, 0.040f }, "cloth",      0.40f, 0.35f, SURF_FX_FABRIC,   "cloth",      0.06f, 0.00f,  0.0f, 0.65f, 0.10f,  250.0f, 0.00f, SURFTYPE_CARDBOARD },
	{ SURFTYPE_TILE,       "tile",        { 0.02f, 0.03f, 0.03f }, 0.08f, { 0.025f, 0.008f, 0.003f }, "tile",       1.15f, 1.20f, SURF_FX_SHATTER,  "tile",       0.55f, 0.45f, 20.0f, 0.45f, 0.52f, 2350.0f, 0.00f, SURFTYPE_STONE },
	{ SURFTYPE_ASPHALT,    "asphalt",     { 0.05f, 0.10f, 0.15f }, 0.25f, { 0.015f, 0.002f, 0.001f }, "asphalt",    0.95f, 0.95f, SURF_FX_DUST,     "stone",      0.80f, 0.50f, 20.0f, 0.85f, 0.42f, 2300.0f, 0.00f, SURFTYPE_STONE },
	{ SURFTYPE_DRYWALL,    "drywall",     { 0.18f, 0.08f, 0.07f }, 0.10f, { 0.120f, 0.040f, 0.012f }, "drywall",    0.85f, 0.85f, SURF_FX_DUST,     "drywall",    0.15f, 0.10f, 10.0f, 0.60f, 0.20f,  800.0f, 0.00f, SURFTYPE_WOOD },
	{ SURFTYPE_VENT,       "vent",        { 0.24f, 0.09f, 0.07f }, 0.15f, { 0.160f, 0.045f, 0.015f }, "vent",       1.35f, 1.45f, SURF_FX_SPARK,    "metal",      0.20f, 0.40f, 18.0f, 0.50f, 0.25f, 7850.0f, 0.00f, SURFTYPE_METAL },
	{ SURFTYPE_BONE,       "bone",        { 0.07f, 0.10f, 0.13f }, 0.35f, { 0.045f, 0.015f, 0.006f }, "bone",       1.05f, 1.10f, SURF_FX_BONE,     "bone",       0.45f, 0.35f, 18.0f, 0.45f, 0.45f, 1900.0f, 0.00f, SURFTYPE_PLASTIC },
	{ SURFTYPE_WAX,        "wax",         { 0.06f, 0.16f, 0.28f }, 0.15f, { 0.090f, 0.030f, 0.010f }, "wax",        0.55f, 0.50f, SURF_FX_WAX,      "wax",        0.18f, 0.05f, 10.0f, 0.15f, 0.08f,  930.0f, 0.00f, SURFTYPE_PLASTIC },
};

static_assert( SURFTYPE_15 == 15, "stock Doom 3 surface types must stay at indices 0..15" );
static_assert( sizeof( surfTypeTable ) / sizeof( surfTypeTable[0] ) == SURFTYPE_NUM_DEFINED, "surfTypeTable row count must match SURFTYPE_NUM_DEFINED" );
static_assert( SURFTYPE_NUM_DEFINED <= MAX_SURFACE_TYPES, "defined surface types exceed 6-bit MAX_SURFACE_TYPES" );

/*
===============
idMaterial::GetSurfaceTypeInfo
===============
*/
const surfTypeInfo_t& idMaterial::GetSurfaceTypeInfo( surfTypes_t type )
{
	const int index = static_cast<int>( type );
	if( index < 0 || index >= SURFTYPE_NUM_DEFINED )
	{
		return surfTypeTable[SURFTYPE_NONE];
	}
	return surfTypeTable[index];
}

/*
===============
idMaterial::FindSurfaceTypeByName
===============
*/
int idMaterial::FindSurfaceTypeByName( const char* name, int length )
{
	if( name == NULL )
	{
		return -1;
	}
	const int len = ( length >= 0 ) ? length : idStr::Length( name );
	if( len <= 0 )
	{
		return -1;
	}
	for( int i = 0; i < SURFTYPE_NUM_DEFINED; i++ )
	{
		const char* entry = surfTypeTable[i].name;
		if( idStr::Length( entry ) == len && idStr::Icmpn( name, entry, len ) == 0 )
		{
			return i;
		}
	}
	// Keyword aliases into canonical surface types
	if( len == 7 && idStr::Icmpn( name, "generic", 7 ) == 0 )
	{
		return SURFTYPE_NONE;
	}
	if( len == 8 && idStr::Icmpn( name, "concrete", 8 ) == 0 )
	{
		return SURFTYPE_STONE;
	}
	return -1;
}

typedef struct
{
	const char*	name;
	int		clearSolid, surfaceFlags, contents;
} infoParm_t;

static infoParm_t	infoParms[] =
{
	// game relevant attributes
	{"solid",		0,	0,	CONTENTS_SOLID },		// may need to override a clearSolid
	{"water",		1,	0,	CONTENTS_WATER },		// used for water
	{"playerclip",	0,	0,	CONTENTS_PLAYERCLIP },	// solid to players
	{"monsterclip",	0,	0,	CONTENTS_MONSTERCLIP },	// solid to monsters
	{"moveableclip", 0,	0,	CONTENTS_MOVEABLECLIP }, // solid to moveable entities
	{"ikclip",		0,	0,	CONTENTS_IKCLIP },		// solid to IK
	{"blood",		0,	0,	CONTENTS_BLOOD },		// used to detect blood decals
	{"trigger",		0,	0,	CONTENTS_TRIGGER },		// used for triggers
	{"aassolid",	0,	0,	CONTENTS_AAS_SOLID },	// solid for AAS
	{"aasobstacle",	0,	0,	CONTENTS_AAS_OBSTACLE },// used to compile an obstacle into AAS that can be enabled/disabled
	{"flashlight_trigger",	0,	0,	CONTENTS_FLASHLIGHT_TRIGGER }, // used for triggers that are activated by the flashlight
	{"nonsolid",	1,	0,	0 },					// clears the solid flag
	{"nullNormal",	0,	SURF_NULLNORMAL, 0 },		// renderbump will draw as 0x80 0x80 0x80

	// utility relevant attributes
	{"areaportal",	1,	0,	CONTENTS_AREAPORTAL },	// divides areas
	{"qer_nocarve",	1,	0,	CONTENTS_NOCSG},		// don't cut brushes in editor

	{"discrete",	1,	SURF_DISCRETE,	0 },		// surfaces should not be automatically merged together or
	// clipped to the world,
	// because they represent discrete objects like gui shaders
	// mirrors, or autosprites
	{"noFragment",	0,	SURF_NOFRAGMENT,	0 },
	{"occlusion",	0,	SURF_OCCLUSION,	0 },		// RB: surface becomes vis blocker in software depth buffer
	{"shadowProxy",	1,	SURF_SHADOW_PROXY,	0 },		// WP-G2: shadow-only proxy surface

	{"slick",		0,	SURF_SLICK,		0 },
	{"collision",	0,	SURF_COLLISION,	0 },
	{"noimpact",	0,	SURF_NOIMPACT,	0 },		// don't make impact explosions or marks
	{"nodamage",	0,	SURF_NODAMAGE,	0 },		// no falling damage when hitting
	{"ladder",		0,	SURF_LADDER,	0 },		// climbable
	{"nosteps",		0,	SURF_NOSTEPS,	0 },		// no footsteps

	// Active orthogonal acoustic / ballistic surface flags (bits 16..18)
	{"noacoustic",			0,	SURF_NOACOUSTIC,	0 },	// acoustic transparent: baker & wall rays skip
	{"acousticTransparent",	0,	SURF_NOACOUSTIC,	0 },	// alias for noacoustic
	{"acousticThin",		0,	SURF_ACOUSTIC_THIN,	0 },	// thin single-plane / two-sided acoustic surface
	{"twoSidedAcoustic",	0,	SURF_ACOUSTIC_THIN,	0 },	// alias for acousticThin
	// Reserved orthogonal flag tags for future systems (uncomment when consuming systems land):
	// {"penetrable",		0,	SURF_PENETRABLE,	0 },
	// {"breakable",		0,	SURF_BREAKABLE,		0 },
	// {"nodecal",			0,	SURF_NODECAL,		0 },
	// {"noblood",			0,	SURF_NOBLOOD,		0 },
	// {"aiSeeThrough",		0,	SURF_AI_SEETHROUGH,	0 },
	// {"mantle",			0,	SURF_MANTLE,		0 },
	// {"noclimb",			0,	SURF_NOCLIMB,		0 },
	// {"slow",				0,	SURF_SLOW,			0 },
};

static const int numInfoParms = sizeof( infoParms ) / sizeof( infoParms[0] );


/*
===============
idMaterial::CheckSurfaceParm

See if the current token matches one of the surface parm bit flags or unified surface types
===============
*/
bool idMaterial::CheckSurfaceParm( idToken* token )
{
	// Order-independent ricochet flag: preserves stock ricochet-only materials as SURFTYPE_RICOCHET | SURF_RICOCHET
	// while allowing "stone ricochet" or "ricochet stone" to both yield SURFTYPE_STONE | SURF_RICOCHET.
	if( !token->Icmp( "ricochet" ) )
	{
		surfaceFlags |= SURF_RICOCHET;
		if( ( surfaceFlags & SURF_TYPE_MASK ) == SURFTYPE_NONE )
		{
			surfaceFlags |= SURFTYPE_RICOCHET;
		}
		return true;
	}

	for( int i = 0 ; i < numInfoParms ; i++ )
	{
		if( !token->Icmp( infoParms[i].name ) )
		{
			surfaceFlags |= infoParms[i].surfaceFlags;
			contentFlags |= infoParms[i].contents;
			if( infoParms[i].clearSolid )
			{
				contentFlags &= ~CONTENTS_SOLID;
			}
			return true;
		}
	}

	// Unified 6-bit surface types from surfTypeTable (and aliases like "concrete").
	// Exclude SURFTYPE_NONE ("none"/"generic") so shader keywords like "blend none" are never intercepted.
	const int surfType = FindSurfaceTypeByName( token->c_str() );
	if( surfType > SURFTYPE_NONE )
	{
		surfaceFlags = ( surfaceFlags & ~SURF_TYPE_MASK ) | surfType;
		return true;
	}

	return false;
}

/*
=========================
idMaterial::SetGui
=========================
*/
void idMaterial::SetGui( const char* _gui ) const
{
#if !defined( DMAP )
	gui = uiManager->FindGui( _gui, true, false, true );
#endif
}

/*
=================
idMaterial::ResolveEmissiveMask

What an emissive stage's mask resolves to right now: the material's own specular map, or white at strength 0 when there
is nothing to mask ( no specular stage, the mode is none, or the strength is 0 ), which is the black-panel guard: a mask
that sampled nothing would otherwise multiply the emission by whatever the bound texture happened to hold. Resolved
here, at draw and bake time, and not at parse time, because Image_files.cpp can upgrade a _s map's usage to
TD_SPECULAR_PBR_RMAO when the image is first loaded, which is later than the last material parse. Returns the mode to
sample it by ( emissiveMaskMode_t )
=================
*/
int idMaterial::ResolveEmissiveMask( idImage** outImage, float& outStrength ) const
{
	if( emissiveSpecImage == NULL || emissiveSpecImage->IsDefaulted() || emissiveMaskMode == EMISSIVE_MASK_NONE || emissiveMaskStrength <= 0.0f )
	{
		if( outImage != NULL )
		{
			*outImage = globalImages->whiteImage;
		}
		outStrength = 0.0f;
		return EMISSIVE_MASK_NONE;
	}

	if( outImage != NULL )
	{
		*outImage = emissiveSpecImage;
	}
	outStrength = emissiveMaskStrength;

	if( emissiveMaskMode != EMISSIVE_MASK_AUTO )
	{
		return emissiveMaskMode;
	}
	// AUTO: an RMAO map's red is roughness, so it masks by gloss; any other map's red (including legacy TD_SPECULAR) is the specular strength
	if( emissiveSpecImage->GetUsage() == TD_SPECULAR_PBR_RMAO || emissiveSpecImage->GetUsage() == TD_SPECULAR_PBR_RMAOD )
	{
		return EMISSIVE_MASK_GLOSS;
	}
	return EMISSIVE_MASK_SPEC;
}

/*
===================
idMaterial::Print
===================
*/
const char* opNames[] =
{
	"OP_TYPE_ADD",
	"OP_TYPE_SUBTRACT",
	"OP_TYPE_MULTIPLY",
	"OP_TYPE_DIVIDE",
	"OP_TYPE_MOD",
	"OP_TYPE_TABLE",
	"OP_TYPE_GT",
	"OP_TYPE_GE",
	"OP_TYPE_LT",
	"OP_TYPE_LE",
	"OP_TYPE_EQ",
	"OP_TYPE_NE",
	"OP_TYPE_AND",
	"OP_TYPE_OR"
};

void idMaterial::Print() const
{
	int			i;

	for( i = EXP_REG_NUM_PREDEFINED ; i < GetNumRegisters() ; i++ )
	{
		common->Printf( "register %i: %f\n", i, expressionRegisters[i] );
	}
	common->Printf( "\n" );
	for( i = 0 ; i < numOps ; i++ )
	{
		const expOp_t* op = &ops[i];
		if( op->opType == OP_TYPE_TABLE )
		{
			common->Printf( "%i = %s[ %i ]\n", op->c, declManager->DeclByIndex( DECL_TABLE, op->a )->GetName(), op->b );
		}
		else
		{
			common->Printf( "%i = %i %s %i\n", op->c, op->a, opNames[ op->opType ], op->b );
		}
	}
	for( i = 0 ; i < dmapArgs.Num() ; i++ )
	{
		common->Printf( "dmap keyword: %s %s\n", dmapArgs[i].keyword.c_str(), dmapArgs[i].args.c_str() );
	}

	// ---- WP-E1 ( Wave 2C ): one line for a baked emissive material: its three registers, its mask, the stages it scales ----
	if( IsEmissive() )
	{
		common->Printf( "emissive: base %i scale %i bake %i, mask mode %i strength %g, stages",
						emissiveBaseReg, emissiveScaleReg, emissiveBakeReg, ( int )emissiveMaskMode, emissiveMaskStrength );
		for( i = 0 ; i < numStages ; i++ )
		{
			if( stages[i].isEmissive != 0 )
			{
				common->Printf( " %i", i );
			}
		}
		common->Printf( "\n" );
	}
	// ---- END WP-E1 ----
}

/*
===============
idMaterial::Save
===============
*/
bool idMaterial::Save( const char* fileName )
{
	return ReplaceSourceFileText();
}

/*
===============
idMaterial::AddReference
===============
*/
void idMaterial::AddReference()
{
	refCount++;

	for( int i = 0; i < numStages; i++ )
	{
		shaderStage_t* s = &stages[i];

		if( s->texture.image )
		{
			s->texture.image->AddReference();
		}
	}
}

/*
===============
idMaterial::EvaluateRegisters

Parameters are taken from the localSpace and the renderView,
then all expressions are evaluated, leaving the material registers
set to their apropriate values.
===============
*/
void idMaterial::EvaluateRegisters(
	float* 			registers,
	const float		localShaderParms[MAX_ENTITY_SHADER_PARMS],
	const float		globalShaderParms[MAX_GLOBAL_SHADER_PARMS],
	const float		floatTime,
	idSoundEmitter* soundEmitter ) const
{
	EvaluateRegistersMode( registers, localShaderParms, globalShaderParms, floatTime, soundEmitter, false );		// TRACK J ( WP-J29 )
}

// ---- TRACK J ( WP-J29 ): a light's reference strength ( Material.h ) ----
void idMaterial::EvaluateRegistersReference(
	float* 			registers,
	const float		localShaderParms[MAX_ENTITY_SHADER_PARMS],
	const float		globalShaderParms[MAX_GLOBAL_SHADER_PARMS],
	const float		floatTime ) const
{
	EvaluateRegistersMode( registers, localShaderParms, globalShaderParms, floatTime, NULL, true );
}

/*
===============
idMaterial::LightStrengthVaries

Which of a light's inputs can change the colour or the condition of one of its stages: each register is marked by what it
reads ( the time and the global parms; a sound ), carried through every op in order ( an op's result reads what its inputs
read; a table reads what its index reads ). The parms are not marked: a light's parms change only when the game sets them.
===============
*/
int idMaterial::LightStrengthVaries() const
{
	if( numRegisters <= 0 || numStages <= 0 )
	{
		return 0;
	}
	// room for the predefined registers whatever numRegisters says ( J29 review 8; a parsed material always has them )
	const int numReads = Max( ( int )EXP_REG_NUM_PREDEFINED, numRegisters );
	idTempArray<byte> reads( numReads );
	memset( reads.Ptr(), 0, numReads );
	reads[EXP_REG_TIME] = LIGHT_STRENGTH_ANIMATED;
	for( int g = EXP_REG_GLOBAL0; g <= EXP_REG_GLOBAL7; g++ )
	{
		reads[g] = LIGHT_STRENGTH_ANIMATED;
	}
	for( int i = 0; i < numOps; i++ )
	{
		const expOp_t& op = ops[i];
		if( op.c < 0 || op.c >= numRegisters )
		{
			continue;
		}
		byte r = 0;
		switch( op.opType )
		{
			case OP_TYPE_TABLE:
				r = ( op.b >= 0 && op.b < numRegisters ) ? reads[op.b] : 0;		// a is the table's index, not a register
				break;
			case OP_TYPE_SOUND:
				r = LIGHT_STRENGTH_SOUND;
				break;
			default:
				r = ( ( op.a >= 0 && op.a < numRegisters ) ? reads[op.a] : 0 ) | ( ( op.b >= 0 && op.b < numRegisters ) ? reads[op.b] : 0 );
				break;
		}
		reads[op.c] |= r;
	}
	int varies = 0;
	for( int s = 0; s < numStages; s++ )
	{
		const shaderStage_t& stage = stages[s];
		if( stage.conditionRegister >= 0 && stage.conditionRegister < numRegisters )
		{
			varies |= reads[stage.conditionRegister];
		}
		for( int c = 0; c < 3; c++ )
		{
			const int reg = stage.color.registers[c];
			if( reg >= 0 && reg < numRegisters )
			{
				varies |= reads[reg];
			}
		}
	}
	return varies;
}

// TRACK J ( WP-J22 )
bool idMaterial::StageHasCondition( int stageNum ) const
{
	if( stageNum < 0 || stageNum >= numStages )
	{
		return false;
	}
	const int reg = stages[stageNum].conditionRegister;
	if( reg < EXP_REG_NUM_PREDEFINED )
	{
		return true;
	}
	for( int i = 0; i < numOps; i++ )
	{
		if( ops[i].c == reg )
		{
			return true;
		}
	}
	// a constant: "if 0" ( folded ) is a condition that never passes; the stage without one has the constant 1
	return reg < numRegisters && expressionRegisters != NULL && expressionRegisters[reg] != 1.0f;
}
// TRACK J end

/*
===============
idMaterial::EvaluateRegistersMode

EvaluateRegisters' body; reference: the light's reference strength ( EvaluateRegistersReference )
===============
*/
void idMaterial::EvaluateRegistersMode(
	float* 			registers,
	const float		localShaderParms[MAX_ENTITY_SHADER_PARMS],
	const float		globalShaderParms[MAX_GLOBAL_SHADER_PARMS],
	const float		floatTime,
	idSoundEmitter* soundEmitter,
	const bool		reference ) const
{
// ---- END TRACK J ----

	int		i, b;
	expOp_t*	op;

	// copy the material constants
	for( i = EXP_REG_NUM_PREDEFINED ; i < numRegisters ; i++ )
	{
		registers[i] = expressionRegisters[i];
	}

	// copy the local and global parameters
	registers[EXP_REG_TIME] = floatTime;
	registers[EXP_REG_PARM0] = localShaderParms[0];
	registers[EXP_REG_PARM1] = localShaderParms[1];
	registers[EXP_REG_PARM2] = localShaderParms[2];
	registers[EXP_REG_PARM3] = localShaderParms[3];
	registers[EXP_REG_PARM4] = localShaderParms[4];
	registers[EXP_REG_PARM5] = localShaderParms[5];
	registers[EXP_REG_PARM6] = localShaderParms[6];
	registers[EXP_REG_PARM7] = localShaderParms[7];
	registers[EXP_REG_PARM8] = localShaderParms[8];
	registers[EXP_REG_PARM9] = localShaderParms[9];
	registers[EXP_REG_PARM10] = localShaderParms[10];
	registers[EXP_REG_PARM11] = localShaderParms[11];
	registers[EXP_REG_GLOBAL0] = globalShaderParms[0];
	registers[EXP_REG_GLOBAL1] = globalShaderParms[1];
	registers[EXP_REG_GLOBAL2] = globalShaderParms[2];
	registers[EXP_REG_GLOBAL3] = globalShaderParms[3];
	registers[EXP_REG_GLOBAL4] = globalShaderParms[4];
	registers[EXP_REG_GLOBAL5] = globalShaderParms[5];
	registers[EXP_REG_GLOBAL6] = globalShaderParms[6];
	registers[EXP_REG_GLOBAL7] = globalShaderParms[7];
	// ---- TRACK J ( WP-J29 ): the reference strength: the light's colour and every global parm at 1 ----
	if( reference )
	{
		registers[EXP_REG_PARM0] = 1.0f;
		registers[EXP_REG_PARM1] = 1.0f;
		registers[EXP_REG_PARM2] = 1.0f;
		for( int g = EXP_REG_GLOBAL0; g <= EXP_REG_GLOBAL7; g++ )
		{
			registers[g] = 1.0f;
		}
	}
	// ---- END TRACK J ----

	op = ops;
	for( i = 0 ; i < numOps ; i++, op++ )
	{
		switch( op->opType )
		{
			case OP_TYPE_ADD:
				registers[op->c] = registers[op->a] + registers[op->b];
				break;
			case OP_TYPE_SUBTRACT:
				registers[op->c] = registers[op->a] - registers[op->b];
				break;
			case OP_TYPE_MULTIPLY:
				registers[op->c] = registers[op->a] * registers[op->b];
				break;
			case OP_TYPE_DIVIDE:
				registers[op->c] = registers[op->a] / registers[op->b];
				break;
			case OP_TYPE_MOD:
				b = ( int )registers[op->b];
				b = b != 0 ? b : 1;
				registers[op->c] = ( int )registers[op->a] % b;
				break;
			case OP_TYPE_TABLE:
			{
				if( reference )		// TRACK J ( WP-J29 ): every table at 1
				{
					registers[op->c] = 1.0f;
					break;
				}
				const idDeclTable* table = static_cast<const idDeclTable*>( declManager->DeclByIndex( DECL_TABLE, op->a ) );
				registers[op->c] = table->TableLookup( registers[op->b] );
			}
			break;
			case OP_TYPE_SOUND:
				if( reference )		// TRACK J ( WP-J29 ): every sound at 1
				{
					registers[op->c] = 1.0f;
				}
				else if( materialBakeSoundLevel >= 0.0f )		// TRACK J ( bake prep, ruling 12 ): a bake's fixed level
				{
					// review finding 3: only where a sound can drive it; with no emitter it reads 0, as in play ( below )
					registers[op->c] = ( soundEmitter != NULL ) ? materialBakeSoundLevel : 0.0f;
					if( materialBakeSoundOps >= 0 )
					{
						materialBakeSoundOps++;
					}
				}
				else if( r_forceSoundOpAmplitude.GetFloat() > 0 )
				{
					registers[op->c] = r_forceSoundOpAmplitude.GetFloat();
				}
				else if( soundEmitter )
				{
					registers[op->c] = soundEmitter->CurrentAmplitude();
				}
				else
				{
					registers[op->c] = 0;
				}
				break;
			case OP_TYPE_GT:
				registers[op->c] = registers[ op->a ] > registers[op->b];
				break;
			case OP_TYPE_GE:
				registers[op->c] = registers[ op->a ] >= registers[op->b];
				break;
			case OP_TYPE_LT:
				registers[op->c] = registers[ op->a ] < registers[op->b];
				break;
			case OP_TYPE_LE:
				registers[op->c] = registers[ op->a ] <= registers[op->b];
				break;
			case OP_TYPE_EQ:
				registers[op->c] = registers[ op->a ] == registers[op->b];
				break;
			case OP_TYPE_NE:
				registers[op->c] = registers[ op->a ] != registers[op->b];
				break;
			case OP_TYPE_AND:
				registers[op->c] = registers[ op->a ] && registers[op->b];
				break;
			case OP_TYPE_OR:
				registers[op->c] = registers[ op->a ] || registers[op->b];
				break;
			default:
				common->FatalError( "R_EvaluateExpression: bad opcode" );
		}
	}

}

/*
=============
idMaterial::Texgen
=============
*/
texgen_t idMaterial::Texgen() const
{
	if( stages )
	{
		for( int i = 0; i < numStages; i++ )
		{
			if( stages[ i ].texture.texgen != TG_EXPLICIT )
			{
				return stages[ i ].texture.texgen;
			}
		}
	}

	return TG_EXPLICIT;
}

/*
=============
idMaterial::GetImageWidth
=============
*/
int idMaterial::GetImageWidth() const
{
	assert( GetStage( 0 ) && GetStage( 0 )->texture.image );
	return GetStage( 0 )->texture.image->GetUploadWidth();
}

/*
=============
idMaterial::GetImageHeight
=============
*/
int idMaterial::GetImageHeight() const
{
	assert( GetStage( 0 ) && GetStage( 0 )->texture.image );
	return GetStage( 0 )->texture.image->GetUploadHeight();
}

/*
=============
idMaterial::CinematicLength
=============
*/
int	idMaterial::CinematicLength() const
{
	if( !stages || !stages[0].texture.cinematic )
	{
		return 0;
	}
	return stages[0].texture.cinematic->AnimationLength();
}

/*
=============
idMaterial::UpdateCinematic
=============
*/
void idMaterial::UpdateCinematic( int time ) const
{
}

/*
=============
idMaterial::CloseCinematic
=============
*/
void idMaterial::CloseCinematic() const
{
#if !defined( DMAP )
	for( int i = 0; i < numStages; i++ )
	{
		if( stages[i].texture.cinematic )
		{
			stages[i].texture.cinematic->Close();
			delete stages[i].texture.cinematic;
			stages[i].texture.cinematic = NULL;
		}
	}
#endif
}

/*
=============
idMaterial::ResetCinematicTime
=============
*/
void idMaterial::ResetCinematicTime( int time ) const
{
	for( int i = 0; i < numStages; i++ )
	{
		if( stages[i].texture.cinematic )
		{
			stages[i].texture.cinematic->ResetTime( time );
		}
	}
}

/*
=============
idMaterial::GetCinematicStartTime
=============
*/
int idMaterial::GetCinematicStartTime() const
{
	for( int i = 0; i < numStages; i++ )
	{
		if( stages[i].texture.cinematic )
		{
			return stages[i].texture.cinematic->GetStartTime();
		}
	}
	return -1;
}

// RB: added because we can't rely on the FFmpeg feedback how long a video really is
bool idMaterial::CinematicIsPlaying() const
{
	if( !stages || !stages[0].texture.cinematic )
	{
		return 0;
	}

	return stages[0].texture.cinematic->IsPlaying();
}
// RB end

/*
==================
idMaterial::CheckForConstantRegisters

As of 5/2/03, about half of the unique materials loaded on typical
maps are constant, but 2/3 of the surface references are.
==================
*/
void idMaterial::CheckForConstantRegisters()
{
	assert( constantRegisters == NULL );

	if( !pd->registersAreConstant )
	{
		return;
	}
	if( !r_useConstantMaterials.GetBool() )
	{
		return;
	}

	// evaluate the registers once, and save them
	constantRegisters = ( float* )R_ClearedStaticAlloc( GetNumRegisters() * sizeof( float ) );

	float shaderParms[MAX_ENTITY_SHADER_PARMS];
	memset( shaderParms, 0, sizeof( shaderParms ) );
	viewDef_t	viewDef;
	memset( &viewDef, 0, sizeof( viewDef ) );

	EvaluateRegisters( constantRegisters, shaderParms, viewDef.renderView.shaderParms, 0.0f, 0 );
}

/*
===================
idMaterial::ImageName
===================
*/
const char* idMaterial::ImageName() const
{
	if( numStages == 0 )
	{
		return "_scratch";
	}
	idImage*	image = stages[0].texture.image;
	if( image )
	{
		return image->GetName();
	}
	return "_scratch";
}

/*
=================
idMaterial::Size
=================
*/
size_t idMaterial::Size() const
{
	return sizeof( idMaterial );
}

/*
===================
idMaterial::SetDefaultText
===================
*/
bool idMaterial::SetDefaultText()
{
	// if there exists an image with the same name
	if( 1 )    //fileSystem->ReadFile( GetName(), NULL ) != -1 ) {
	{
		char generated[2048];

		// RB: HACK super hack for light editor 2D rendering
		idStr matName = GetName();
		if( matName.IcmpPrefix( "lighteditor/" ) == 0 )
		{
			idStr imageName = GetName();
			imageName.StripLeading( "lighteditor/" );

			idStr::snPrintf( generated, sizeof( generated ),
							 "material %s // IMPLICITLY GENERATED\n"
							 "{\n"
							 "{\n"
							 "blend blend\n"
							 "colored\n"
							 "map \"%s\"\n"
							 "clamp\n"
							 "}\n"
							 "}\n", matName.c_str(), imageName.c_str() );
		}
		else
		{
			idStr::snPrintf( generated, sizeof( generated ),
							 "material %s // IMPLICITLY GENERATED\n"
							 "{\n"
							 "{\n"
							 "blend blend\n"
							 "colored\n"
							 "map \"%s\"\n"
							 "clamp\n"
							 "}\n"
							 "}\n", GetName(), GetName() );
		}
		SetText( generated );
		return true;
	}
	else
	{
		return false;
	}
}

/*
===================
idMaterial::DefaultDefinition
===================
*/
const char* idMaterial::DefaultDefinition() const
{
	return
		"{\n"
		"\t"	"{\n"
		"\t\t"		"blend\tblend\n"
		"\t\t"		"map\t\t_default\n"
		"\t"	"}\n"
		"}";
}


/*
===================
idMaterial::GetBumpStage
===================
*/
const shaderStage_t* idMaterial::GetBumpStage() const
{
	for( int i = 0 ; i < numStages ; i++ )
	{
		if( stages[i].lighting == SL_BUMP )
		{
			return &stages[i];
		}
	}
	return NULL;
}

/*
===================
idMaterial::GetSpecularStage
===================
*/
const shaderStage_t* idMaterial::GetSpecularStage() const
{
	for( int i = 0 ; i < numStages ; i++ )
	{
		if( stages[i].lighting == SL_SPECULAR )
		{
			return &stages[i];
		}
	}
	return NULL;
}

/*
===================
idMaterial::ReloadImages
===================
*/
#if !defined( DMAP )
void idMaterial::ReloadImages( bool force, nvrhi::ICommandList* commandList ) const
{
	for( int i = 0 ; i < numStages ; i++ )
	{
		if( stages[i].newStage )
		{
			for( int j = 0 ; j < stages[i].newStage->numFragmentProgramImages ; j++ )
			{
				if( stages[i].newStage->fragmentProgramImages[j] )
				{
					stages[i].newStage->fragmentProgramImages[j]->Reload( force, commandList );
				}
			}
		}
		else if( stages[i].texture.image )
		{
			stages[i].texture.image->Reload( force, commandList );
		}
	}
	if( TestMaterialFlag( MF_DUAL_LAYER ) )
	{
		if( dualLayer.bumpImage )
		{
			dualLayer.bumpImage->Reload( force, commandList );
		}
		if( dualLayer.diffuseImage )
		{
			dualLayer.diffuseImage->Reload( force, commandList );
		}
		if( dualLayer.specularImage )
		{
			dualLayer.specularImage->Reload( force, commandList );
		}
	}
	if( fxVolumeSpec != NULL )
	{
		if( fxVolumeSpec->spriteImage != NULL )
		{
			fxVolumeSpec->spriteImage->Reload( force, commandList );
		}
		if( fxVolumeSpec->bottom.image != NULL )
		{
			fxVolumeSpec->bottom.image->Reload( force, commandList );
		}
		if( fxVolumeSpec->top.image != NULL )
		{
			fxVolumeSpec->top.image->Reload( force, commandList );
		}
	}
	// ---- WP-RR10: reload flowmap / sludge textures ----
	if( flowMapImage != NULL )
	{
		flowMapImage->Reload( force, commandList );
	}
	if( flowNoiseImage != NULL )
	{
		flowNoiseImage->Reload( force, commandList );
	}
	if( sludgeMapImage != NULL )
	{
		sludgeMapImage->Reload( force, commandList );
	}
	// ---- END WP-RR10 ----
}
#endif

/*
=============
idMaterial::SetFastPathImages

See if the material is trivial for the fast path
=============
*/
void idMaterial::SetFastPathImages()
{
	fastPathBumpImage = NULL;
	fastPathDiffuseImage = NULL;
	fastPathSpecularImage = NULL;

	if( constantRegisters == NULL )
	{
		return;
	}
	// ---- MS ( A2; review fix ) ----
	// An anisotropic material keeps its fast-path images: the forward pass's light lists take only materials that
	// have them ( R_LightListTakePair ). The legacy fast path, which has no per-draw anisotropy, skips it at its two
	// draw sites in RenderBackend.cpp instead ( Neon review 2 )
	// ---- END MS ----

	// go through the individual surface stages
	//
	// We also have the very rare case of some materials that have conditional interactions
	// for the "hell writing" that can be shined on them.

	for( int surfaceStageNum = 0; surfaceStageNum < GetNumStages(); surfaceStageNum++ )
	{
		const shaderStage_t*	surfaceStage = GetStage( surfaceStageNum );

		if( surfaceStage->texture.hasMatrix )
		{
			goto fail;
		}

		// check for vertex coloring
		if( surfaceStage->vertexColor != SVC_IGNORE )
		{
			goto fail;
		}

		// check for non-identity colors
		for( int i = 0; i < 4; i++ )
		{
			if( idMath::Fabs( constantRegisters[surfaceStage->color.registers[i]] - 1.0f ) > 0.1f )
			{
				goto fail;
			}
		}

		switch( surfaceStage->lighting )
		{
			case SL_COVERAGE:
			case SL_AMBIENT:
				break;
			case SL_BUMP:
			{
				if( fastPathBumpImage )
				{
					goto fail;
				}
				fastPathBumpImage = surfaceStage->texture.image;
				break;
			}
			case SL_DIFFUSE:
			{
				if( fastPathDiffuseImage )
				{
					goto fail;
				}
				fastPathDiffuseImage = surfaceStage->texture.image;
				break;
			}
			case SL_SPECULAR:
			{
				if( fastPathSpecularImage )
				{
					goto fail;
				}
				fastPathSpecularImage = surfaceStage->texture.image;
			}
		}
	}
	// need a bump image, but specular can default
	// we also need a diffuse image, because we can't get a pure black with our YCoCg conversion
	// from 565 DXT.  The general-path code also sets the diffuse color to 0 in the default case,
	// but the fast path can't.
	if( fastPathBumpImage == NULL || fastPathDiffuseImage == NULL )
	{
		goto fail;
	}
	if( fastPathSpecularImage == NULL )
	{
		fastPathSpecularImage = globalImages->defaultRmaoImage;
	}
	return;

fail:
	fastPathBumpImage = NULL;
	fastPathDiffuseImage = NULL;
	fastPathSpecularImage = NULL;
}

bool idMaterial::HasActiveSsrBloodStage( const float* regs ) const
{
	if( !ssrBloodStage )
	{
		return false;
	}
	if( regs == NULL )
	{
		return true;
	}
	for( int i = 0; i < numStages; i++ )
	{
		const shaderStage_t* pStage = &stages[i];
		if( pStage->lighting == SL_AMBIENT
				&& pStage->texture.texgen == TG_REFLECT_CUBE2
				&& regs[pStage->conditionRegister] != 0.0f
				&& ( pStage->drawStateBits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) != ( GLS_SRCBLEND_ZERO | GLS_DSTBLEND_ONE ) )
		{
			return true;
		}
	}
	return false;
}

bool idMaterial::HasActiveSsrGlassStage( const float* regs ) const
{
	if( !ssrGlassStage )
	{
		return false;
	}
	if( regs == NULL )
	{
		return true;
	}
	for( int i = 0; i < numStages; i++ )
	{
		const shaderStage_t* pStage = &stages[i];
		if( pStage->lighting == SL_AMBIENT
				&& ( pStage->texture.texgen == TG_REFLECT_CUBE2 || pStage->texture.texgen == TG_REFLECT_CUBE )
				&& regs[pStage->conditionRegister] != 0.0f
				&& ( pStage->drawStateBits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) != ( GLS_SRCBLEND_ZERO | GLS_DSTBLEND_ONE ) )
		{
			return true;
		}
	}
	return false;
}

/*
=============
idMaterial::SetCanForwardList

F11 Phase 1: determine whether this material draws a single static bump+diffuse(+specular)
interaction that the Forward+ pass can shade identically to legacy DrawInteractions,
ignoring SL_AMBIENT and SL_COVERAGE stages so dynamic ambient stages (e.g. time-scrolling
glows or GUIs) do not force static interaction stages onto the slow path.
SetFastPathImages() is kept unchanged for legacy interaction passes.
=============
*/
void idMaterial::SetCanForwardList()
{
	canForwardList = ( fastPathBumpImage != NULL ) || R_EvaluateCanForwardList( stages, numStages, ops, numOps, expressionRegisters, numRegisters );
}

// RB begin
void idMaterial::ExportJSON( idFile* file, bool lastEntry ) const
{
	idImage* image = GetEditorImage();

	file->Printf( "\n\t\t\"%s\": {\n", GetName() );
	//dict.WriteJSON( file, "\t\t" );

	const char* imageName = image->GetName();
	file->Printf( "\t\t\t\"editorImage\": \"%s\"\n", imageName );

	//file->Printf( "\t\t\t\"editorImage\": \"%s\"%s\n", args[i].GetValue().c_str(), ( i == ( args.Num() - 1 ) ) ? "" : "," );

	if( lastEntry )
	{
		file->Printf( "\t\t}\n" );
	}
	else
	{
		file->Printf( "\t\t},\n" );
	}
}

/*
from Blender 4.1 Node Wrangler addon

# Principled prefs
class NWPrincipledPreferences(bpy.types.PropertyGroup):
    base_color: StringProperty(
        name='Base Color',
        default='diffuse diff albedo base col color basecolor',
        description='Naming Components for Base Color maps')
    metallic: StringProperty(
        name='Metallic',
        default='metallic metalness metal mtl',
        description='Naming Components for metallness maps')
    specular: StringProperty(
        name='Specular',
        default='specularity specular spec spc',
        description='Naming Components for Specular maps')
    normal: StringProperty(
        name='Normal',
        default='normal nor nrm nrml norm',
        description='Naming Components for Normal maps')
    bump: StringProperty(
        name='Bump',
        default='bump bmp',
        description='Naming Components for bump maps')
    rough: StringProperty(
        name='Roughness',
        default='roughness rough rgh',
        description='Naming Components for roughness maps')
    gloss: StringProperty(
        name='Gloss',
        default='gloss glossy glossiness',
        description='Naming Components for glossy maps')
    displacement: StringProperty(
        name='Displacement',
        default='displacement displace disp dsp height heightmap',
        description='Naming Components for displacement maps')
    transmission: StringProperty(
        name='Transmission',
        default='transmission transparency',
        description='Naming Components for transmission maps')
    emission: StringProperty(
        name='Emission',
        default='emission emissive emit',
        description='Naming Components for emission maps')
    alpha: StringProperty(
        name='Alpha',
        default='alpha opacity',
        description='Naming Components for alpha maps')
    ambient_occlusion: StringProperty(
        name='Ambient Occlusion',
        default='ao ambient occlusion',
        description='Naming Components for AO maps')
*/

#if !defined( DMAP )

// RB: completely rewritten from IcedTech1 and adjusted to generate PBR materials for typical asset store conventions
// this also supports file suffices used by Blender's Node Wranger addon
CONSOLE_COMMAND_SHIP( makeMaterials, "Make .mtr file from a models or textures folder using PBR conventions", idCmdSystem::ArgCompletion_ImageName )
{
	if( args.Argc() < 2 )
	{
		common->Printf( "Usage: makeMaterials <folder>\n" );
		return;
	}

	bool ueMode = false;

	idStr option;
	for( int i = 1; i < args.Argc(); i++ )
	{
		option = args.Argv( i );
		option.StripLeading( '-' );

		if( option.IcmpPrefix( "Unreal" ) == 0 )
		{
			ueMode = true;
		}
	}

	idStr folderName = args.Argv( args.Argc() - 1 );
	folderName.StripTrailing( '/' );

	idFileList* files = fileSystem->ListFilesTree( folderName, ".png|.tga|.jpg|.exr" );

	idStr mtrBuffer;
	mtrBuffer += va( "// generated by %s\n", ENGINE_VERSION );
	mtrBuffer += "// NOTE: adjust this file as needed\n\n";

	idStrList list = files->GetList();
	for( int i = 0; i < files->GetNumFiles(); i++ )
	{
		idStr imageName = list[i];

		if( idStr::FindText( imageName, "_orig", false ) != -1 )
		{
			continue;
		}

		if( idStr::FindText( imageName, "_diffuse", false ) != -1 ||
				idStr::FindText( imageName, "_diff", false ) != -1 ||
				idStr::FindText( imageName, "_albedo", false ) != -1 ||
				idStr::FindText( imageName, "_basecolor", false ) != -1 ||
				idStr::FindText( imageName, "_base", false ) != -1 ||
				idStr::FindText( imageName, "_color", false ) != -1 ||
				idStr::FindText( imageName, "_col", false ) != -1 )
		{
			imageName = imageName.StripFileExtension();

			idStr baseName = imageName;
			idStr resName;
			if( baseName.IStripTrailingOnce( "_1k" ) )
			{
				resName = "_1k";
			}
			else if( baseName.IStripTrailingOnce( "_2k" ) )
			{
				resName = "_2k";
			}
			else if( baseName.IStripTrailingOnce( "_4k" ) )
			{
				resName = "_4k";
			}
			else if( baseName.IStripTrailingOnce( "_8k" ) )
			{
				resName = "_8k";
			}

			baseName.IStripTrailingOnce( "_diffuse" );
			baseName.IStripTrailingOnce( "_diff" );
			baseName.IStripTrailingOnce( "_albedo" );
			baseName.IStripTrailingOnce( "_basecolor" );
			baseName.IStripTrailingOnce( "_base" );
			baseName.IStripTrailingOnce( "_color" );
			baseName.IStripTrailingOnce( "_col" );

			if( idStr::FindText( imageName, "FloorTiles2", false ) != -1 )
			{
				mtrBuffer += "\n// FoorTiles found \n";
			}


			idStr materialName = baseName;

			if( idStr::FindText( baseName, "_inst_inst_inst_", false ) != -1 ||
					idStr::FindText( baseName, "_inst_inst_", false ) != -1 ||
					idStr::FindText( baseName, "_inst_", false ) != -1 )
			{
				materialName.CopyRange( baseName.c_str(), 0, baseName.Length() - 2 );
			}

			if( ueMode )
			{
				// strip folder from material name
				idStr matName;
				materialName.ExtractFileName( matName );
				materialName = matName;
			}

			//mtrBuffer += va( "%s/%s\n", folderName, imageName.c_str() );
			mtrBuffer += materialName.c_str();
			mtrBuffer += "\n{\n";

			// TODO qer_editorImage
			//mtrBuffer += va( "\tqer_editorimage %s\n\n", imageName.c_str() );

			// ===============================
			// test opacity / transparency map
			idStrList alphaNames = { "_opacity", "_alpha" };
			bool foundAlpha = false;

			for( auto& name : alphaNames )
			{
				ID_TIME_T testStamp;
				idStr testName = baseName + name + resName;

				R_LoadImage( testName, NULL, NULL, NULL, &testStamp, true, NULL );

				if( testStamp != FILE_NOT_FOUND_TIMESTAMP )
				{
					// load opacity map and store values in the alpha channel of the base color image

					byte* pic = NULL;
					int width = 0, height = 0;
					R_LoadImage( imageName, &pic, &width, &height, &testStamp, true, NULL );

					byte* pic2 = NULL;
					int width2 = 0, height2 = 0;
					R_LoadImage( testName, &pic2, &width2, &height2, &testStamp, true, NULL );

					if( pic != NULL && pic2 != NULL && width == width2 && height == height2 )
					{
						// merge images and save it to disk
						int c = width * height * 4;

						for( int j = 0 ; j < c ; j += 4 )
						{
							// just take the r channel of the alpha map
							pic[j + 3] = pic2[j + 0];
						}

						// don't destroy the original image and save it as new one
						idStr mergedName = baseName + "_rgba.png";
						R_WritePNG( mergedName, static_cast<byte*>( pic ), 4, width, height, "fs_basepath" );

						mtrBuffer += "\t{\n";
						mtrBuffer += "\t\tblend basecolormap\n";
						mtrBuffer += va( "\t\tmap %s\n", mergedName.c_str() );
						mtrBuffer += "\t\talphaTest 0.5\n";
						mtrBuffer += "\t}\n";
					}
					else
					{
						common->Warning( "makeMaterials: mismatched or unreadable opacity dimensions for '%s' (%dx%d) vs '%s' (%dx%d)\n", imageName.c_str(), width, height, testName.c_str(), width2, height2 );
						mtrBuffer += "\t{\n";
						mtrBuffer += "\t\tblend basecolormap\n";
						mtrBuffer += va( "\t\tmap %s\n", imageName.c_str() );
						mtrBuffer += "\t\talphaTest 0.5\n";
						mtrBuffer += "\t}\n";
					}

					if( pic )
					{
						R_StaticFree( pic );
					}
					if( pic2 )
					{
						R_StaticFree( pic2 );
					}

					foundAlpha = true;
					break;
				}
			}

			if( !foundAlpha )
			{
				mtrBuffer += va( "\tbasecolormap %s\n", imageName.c_str() );
			}

			// ===============================
			// test normal map
			idStrList normalNames = { "_normal", "_nor", "_nrm", "_nrml", "_norm", "_nor_dx", "_nor_gl", "_normal_directx", "_normal_opengl" };

			for( auto& name : normalNames )
			{
				ID_TIME_T testStamp;
				idStr testName = baseName + name + resName;

				R_LoadImage( testName, NULL, NULL, NULL, &testStamp, true, NULL );

				if( testStamp != FILE_NOT_FOUND_TIMESTAMP )
				{
					if( name.Cmp( "_nor_dx" ) == 0 || name.Cmp( "_normal_directx" ) == 0 || ueMode )
					{
						mtrBuffer += va( "\tnormalmap invertGreen( %s )\n", testName.c_str() );
					}
					else
					{
						mtrBuffer += va( "\tnormalmap %s\n", testName.c_str() );
					}
					break;
				}
			}

			// ===============================
			// test roughness map
			idStrList roughNames = { "_roughness", "_rough", "_rgh" };
			byte* roughPic = NULL;
			int roughWidth = 0;
			int roughHeight = 0;

			for( auto& name : roughNames )
			{
				ID_TIME_T testStamp;
				idStr testName = baseName + name + resName;

				R_LoadImage( testName, &roughPic, &roughWidth, &roughHeight, &testStamp, true, NULL );
				if( testStamp != FILE_NOT_FOUND_TIMESTAMP )
				{
					break;
				}
			}

			// ===============================
			// test metallic map
			idStrList metalNames = { "_metallic", "_metalness", "_metal", "_mtl" };
			byte* metalPic = NULL;
			int metalWidth = 0;
			int metalHeight = 0;

			for( auto& name : metalNames )
			{
				ID_TIME_T testStamp;
				idStr testName = baseName + name + resName;

				R_LoadImage( testName, &metalPic, &metalWidth, &metalHeight, &testStamp, true, NULL );
				if( testStamp != FILE_NOT_FOUND_TIMESTAMP )
				{
					break;
				}
			}

			// ===============================
			// test ambient occlusion map
			idStrList aoNames = { "_ao", "_ambient", "_occlusion" };
			byte* aoPic = NULL;
			int aoWidth = 0;
			int aoHeight = 0;

			for( auto& name : aoNames )
			{
				ID_TIME_T testStamp;
				idStr testName = baseName + name + resName;

				R_LoadImage( testName, &aoPic, &aoWidth, &aoHeight, &testStamp, true, NULL );
				if( testStamp != FILE_NOT_FOUND_TIMESTAMP )
				{
					break;
				}
			}

			// expect at least roughness and metallic values or we skip the PBR material creation here
			if( roughPic && metalPic )
			{
				if( roughWidth == metalWidth && roughHeight == metalHeight )
				{
					// merge images and save it to disk
					int c = roughWidth * roughHeight * 4;

					for( int j = 0 ; j < c ; j += 4 )
					{
						// put metallic into green channel
						roughPic[j + 1] = metalPic[j + 0];

						// put middle 0.5 value into alpha channel for the case we want to add displacement later
						roughPic[j + 3] = 128;
					}

					if( aoPic != NULL && roughWidth == aoWidth && roughHeight == aoHeight )
					{
						for( int i = 0 ; i < c ; i += 4 )
						{
							// put AO into blue channel
							roughPic[i + 2] = aoPic[i + 0];
						}
					}
					else
					{
						if( aoPic != NULL )
						{
							common->Warning( "makeMaterials: mismatched AO dimensions for '%s' (%dx%d vs %dx%d)\n", baseName.c_str(), roughWidth, roughHeight, aoWidth, aoHeight );
						}
						// reset AO channel to white
						for( int i = 0 ; i < c ; i += 4 )
						{
							roughPic[i + 2] = 255;
						}
					}

					// don't destroy the original image and save it as new one
					idStr mergedName = baseName + "_rmao.png";
					R_WritePNG( mergedName, static_cast<byte*>( roughPic ), 4, roughWidth, roughHeight, "fs_basepath" );

					mergedName.StripFileExtension();
					mtrBuffer += va( "\trmaomap %s\n", mergedName.c_str() );
				}
				else
				{
					common->Warning( "makeMaterials: mismatched roughness/metallic dimensions for '%s' (%dx%d vs %dx%d)\n", baseName.c_str(), roughWidth, roughHeight, metalWidth, metalHeight );
				}
			}

			if( ueMode )
			{
				// ===============================
				// test UE4 specular map
				idStrList specNames = { "_specular" };
				byte* specPic = NULL;
				int specWidth = 0;
				int specHeight = 0;

				for( auto& name : specNames )
				{
					ID_TIME_T testStamp;
					idStr testName = baseName + name + resName;

					R_LoadImage( testName, &specPic, &specWidth, &specHeight, &testStamp, true, NULL );
					if( testStamp != FILE_NOT_FOUND_TIMESTAMP )
					{
						// swap bytes to RMAO order
						int c = specWidth * specHeight * 4;

						for( int j = 0 ; j < c ; j += 4 )
						{
							byte ao = specPic[j + 0];
							byte roughness = specPic[j + 1];
							byte metal = specPic[j + 2];

							specPic[j + 0] = roughness;
							specPic[j + 1] = metal;
							specPic[j + 2] = ao;

							// put middle 0.5 value into alpha channel for the case we want to add displacement later
							specPic[j + 3] = 128;
						}

						idStr mergedName = baseName + "_rmao.png";
						R_WritePNG( mergedName, static_cast<byte*>( specPic ), 4, specWidth, specHeight, "fs_basepath" );

						mergedName.StripFileExtension();
						mtrBuffer += va( "\trmaomap %s\n", mergedName.c_str() );

						R_StaticFree( specPic );
						break;
					}
				}
			}

			if( roughPic )
			{
				R_StaticFree( roughPic );
			}
			if( metalPic )
			{
				R_StaticFree( metalPic );
			}
			if( aoPic )
			{
				R_StaticFree( aoPic );
			}

			// ===============================
			// test emmissive map
			idStrList emmissiveName = { "_emission", "_emissive", "_emit" };

			for( auto& name : emmissiveName )
			{
				ID_TIME_T testStamp;
				idStr testName = baseName + name;

				R_LoadImage( testName, NULL, NULL, NULL, &testStamp, true, NULL );

				if( testStamp != FILE_NOT_FOUND_TIMESTAMP )
				{
					// ---- WP-E1: mark the generated stage as baked emissive, unmasked ( the map is already the emission ) ----
					mtrBuffer += "\temissive 1\n";
					mtrBuffer += "\temissiveMask none\n";
					mtrBuffer += "\t{\n";
					mtrBuffer += "\t\tblend add\n";
					mtrBuffer += va( "\t\tmap %s\n", testName.c_str() );
					mtrBuffer += "\t}\n";
					break;
				}
			}

			mtrBuffer += va( "}\n\n" );
		}
	}

	fileSystem->FreeFileList( files );

	folderName.ReplaceChar( '/', '_' );

	idStr mtrName = "materials/";
	mtrName += folderName;
	mtrName.StripTrailing( '_' );
	mtrName.DefaultFileExtension( ".mtr" );

	fileSystem->WriteFile( mtrName.c_str(), mtrBuffer.c_str(), mtrBuffer.Length(), "fs_basepath" );
}

#endif // #if !defined( DMAP )
// RB end

void idMaterial::TouchMedia()
{
#if !defined( DMAP )
	globalImages->TouchImage( lightFalloffImage );
	for( int i = 0; i < numStages; i++ )
	{
		globalImages->TouchImage( stages[i].texture.image );
		if( stages[i].newStage != NULL )
		{
			for( int j = 0; j < stages[i].newStage->numFragmentProgramImages; j++ )
			{
				globalImages->TouchImage( stages[i].newStage->fragmentProgramImages[j] );
			}
		}
	}
	if( TestMaterialFlag( MF_DUAL_LAYER ) )
	{
		globalImages->TouchImage( dualLayer.bumpImage );
		globalImages->TouchImage( dualLayer.diffuseImage );
		globalImages->TouchImage( dualLayer.specularImage );
	}
	if( fxVolumeSpec != NULL )
	{
		globalImages->TouchImage( fxVolumeSpec->spriteImage );
		globalImages->TouchImage( fxVolumeSpec->bottom.image );
		globalImages->TouchImage( fxVolumeSpec->top.image );
	}
	// ---- WP-RR10: touch flowmap / sludge textures ----
	if( flowMapImage != NULL )
	{
		globalImages->TouchImage( flowMapImage );
	}
	if( flowNoiseImage != NULL )
	{
		globalImages->TouchImage( flowNoiseImage );
	}
	if( sludgeMapImage != NULL )
	{
		globalImages->TouchImage( sludgeMapImage );
	}
	// ---- END WP-RR10 ----
	if( gui != NULL )
	{
		gui = uiManager->FindGui( gui->Name(), true, false, true );
	}
#endif
}
