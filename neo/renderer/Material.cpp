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
#include <atomic>

static std::atomic<int> s_LoadedFractalMaterials( 0 );

int idMaterial::GetLoadedFractalMaterialCount()
{
	return s_LoadedFractalMaterials.load( std::memory_order_relaxed );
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

// keep all of these on the stack, when they are static it makes material parsing non-reentrant
typedef struct mtrParsingData_s
{
	bool			registerIsTemporary[MAX_EXPRESSION_REGISTERS];
	float			shaderRegisters[MAX_EXPRESSION_REGISTERS];
	expOp_t			shaderOps[MAX_EXPRESSION_OPS];
	shaderStage_t	parseStages[MAX_SHADER_STAGES];

	bool			registersAreConstant;
	bool			forceOverlays;

	// ---- WP-E1 ( Wave 2C ): the `emissive' keywords' parse state. Stack-only: Parse() memsets the whole struct, so
	// these start at 0 / false without a line of their own ----
	bool			hasEmissive;
	int				emissiveExprReg;
	bool			hasEmissiveMask;
	byte			emissiveMaskMode;
	float			emissiveMaskStrength;
	bool			stageColorExplicit[MAX_SHADER_STAGES];	// the stage's own colour was written by hand
	bool			referencedParm6;						// the material reads parm6, which `emissive' also claims
	bool			referencedParm10;
	// ---- END WP-E1 ----
	bool			hasSlot;								// WP-SLOT: reject duplicate "slot" lines per material
	bool			hasDecalInfo;							// WP-SLOT: decalInfo was parsed (decalInfo.stayTime defaults to 10000 in CommonInit!)
	bool			preScanDiffuseSlot;						// WP-BC7-SLOTS: token pre-scan saw active diffuseSlot without alphaTest/incompatible flags
	int				heatHazeCandidateStage;					// -1 = none; >= 0 = first candidate stage index deferred until post-parse
	bool			heatHazeDisqualified;					// true if multiple heatHaze stages or explicit refract seen
	int				heatHazeOrigScrollU;
	int				heatHazeOrigScrollV;
	int				heatHazeOrigMagReg;
	bool			heatHazeStageUsesFrost;
	bool			heatHazeWasVertex;
	char			heatHazeVertProg[64];
	char			heatHazeFragProg[64];
} mtrParsingData_t;

idCVar r_forceSoundOpAmplitude( "r_forceSoundOpAmplitude", "0", CVAR_FLOAT, "Don't call into the sound system for amplitudes" );
idCVar r_heatHazeUpgrade( "r_heatHazeUpgrade", "1", CVAR_RENDERER | CVAR_BOOL, "Auto-upgrade unmasked legacy heatHaze glass/water/ice stages to unified program refract (requires reloadDecls)" );

static void ClassifyHeatHazeProgram( const idToken& token, bool& isSimple, bool& isMask, bool& isVertex, bool& isOther )
{
	if( !token.Icmp( "heatHaze.vfp" ) || !token.Icmp( "heatHaze" )
			|| !token.Icmp( "heatHaze_smf.vfp" ) || !token.Icmp( "heatHaze_smf" ) )
	{
		isSimple = true;
	}
	else if( !token.Icmp( "heatHazeWithMask.vfp" ) || !token.Icmp( "heatHazeWithMask" ) )
	{
		isMask = true;
	}
	else if( !token.Icmp( "heatHazeWithMaskAndVertex.vfp" ) || !token.Icmp( "heatHazeWithMaskAndVertex" ) )
	{
		isVertex = true;
	}
	else
	{
		isOther = true;
	}
}

static const char* ResolveLegacyHeatHazeShader( const char* name )
{
	if( !idStr::Icmp( name, "heatHaze_smf.vfp" ) || !idStr::Icmp( name, "heatHaze_smf" ) )
	{
		return "heatHaze.vfp";
	}
	return name;
}

static const float s_refractDefaults[4][4] =
{
	{ 1.5f, 0.0f, 0.5f, 1.0f },
	{ 0.0f, 0.0f, 0.0f, 0.0f },
	{ 0.0f, 0.0f, 0.0f, 0.0f },
	{ 0.0f, 0.0f, 0.0f, 0.0f }
};

#if !defined( DMAP )
static void CompileLegacyPostProgram( const char* matName, const char* vertProg, const char* fragProg, const char* usePushConstants, const char* usePushConstantsSkinned, newShaderStage_t& stage )
{
	const idList<shaderMacro_t> macros = { { "USE_GPU_SKINNING", "0" }, { "USE_PUSH_CONSTANTS", usePushConstants } };
	if( vertProg != NULL && vertProg[0] != '\0' )
	{
		stage.vertexProgram = renderProgManager.FindShader( ResolveLegacyHeatHazeShader( vertProg ), SHADER_STAGE_VERTEX, "", macros, false );
	}
	if( fragProg != NULL && fragProg[0] != '\0' )
	{
		stage.fragmentProgram = renderProgManager.FindShader( ResolveLegacyHeatHazeShader( fragProg ), SHADER_STAGE_FRAGMENT, "", macros, false );
	}
	stage.glslProgram = renderProgManager.FindProgram( matName, stage.vertexProgram, stage.fragmentProgram, BINDING_LAYOUT_POST_PROCESS_INGAME );

	const idList<shaderMacro_t> skinnedMacros = { { "USE_GPU_SKINNING", "1" }, { "USE_PUSH_CONSTANTS", usePushConstantsSkinned } };
	int skinnedVS = -1;
	int skinnedFS = -1;
	if( vertProg != NULL && vertProg[0] != '\0' )
	{
		skinnedVS = renderProgManager.FindShader( ResolveLegacyHeatHazeShader( vertProg ), SHADER_STAGE_VERTEX, "_skinned", skinnedMacros, false );
	}
	if( fragProg != NULL && fragProg[0] != '\0' )
	{
		skinnedFS = renderProgManager.FindShader( ResolveLegacyHeatHazeShader( fragProg ), SHADER_STAGE_FRAGMENT, "_skinned", skinnedMacros, false );
	}
	if( skinnedVS >= 0 && skinnedFS >= 0 )
	{
		stage.glslProgramSkinned = renderProgManager.FindProgram( va( "%s_skinned", matName ), skinnedVS, skinnedFS, BINDING_LAYOUT_POST_PROCESS_INGAME_SKINNED );
	}
	else
	{
		stage.glslProgramSkinned = -1;
	}
}
#endif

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
	// ---- WP-E1 ( Wave 2C ) ----
	emissiveScaleReg = -1;
	emissiveBakeReg = -1;
	emissiveBaseReg = -1;
	emissiveMaskStrength = 1.0f;
	emissiveMaskMode = EMISSIVE_MASK_AUTO;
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
	// ---- WP-SPRITE-FX ( Stage 4 ) ----
	fxVolumeSpec = NULL;
	// ---- END WP-SPRITE-FX ----
	// ---- GX6: GPU fractal material ----
	fractalDecl = NULL;
	// ---- END GX6 ----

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
	if( fractalDecl != NULL )
	{
		if( fractalDecl->zero == 0 && fractalDecl->stageIndex != 0xFFFF )
		{
			s_LoadedFractalMaterials.fetch_sub( 1, std::memory_order_relaxed );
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
===============
idMaterial::MatchToken

Sets defaultShader and returns false if the next token doesn't match
===============
*/
bool idMaterial::MatchToken( idLexer& src, const char* match )
{
	if( !src.ExpectTokenString( match ) )
	{
		SetMaterialFlag( MF_DEFAULTED );
		return false;
	}
	return true;
}

/*
=================
idMaterial::ParseSort
=================
*/
void idMaterial::ParseSort( idLexer& src )
{
	idToken token;

	if( !src.ReadTokenOnLine( &token ) )
	{
		src.Warning( "missing sort parameter" );
		SetMaterialFlag( MF_DEFAULTED );
		return;
	}

	if( !token.Icmp( "subview" ) )
	{
		sort = SS_SUBVIEW;
	}
	else if( !token.Icmp( "opaque" ) )
	{
		sort = SS_OPAQUE;
	}
	else if( !token.Icmp( "decal" ) )
	{
		sort = SS_DECAL;
	}
	else if( !token.Icmp( "far" ) )
	{
		sort = SS_FAR;
	}
	else if( !token.Icmp( "medium" ) )
	{
		sort = SS_MEDIUM;
	}
	else if( !token.Icmp( "close" ) )
	{
		sort = SS_CLOSE;
	}
	else if( !token.Icmp( "almostNearest" ) )
	{
		sort = SS_ALMOST_NEAREST;
	}
	else if( !token.Icmp( "nearest" ) )
	{
		sort = SS_NEAREST;
	}
	else if( !token.Icmp( "postProcess" ) )
	{
		sort = SS_POST_PROCESS;
	}
	else if( !token.Icmp( "portalSky" ) )
	{
		sort = SS_PORTAL_SKY;
	}
	else
	{
		sort = atof( token );
	}
}

/*
=================
idMaterial::ParseStereoEye
=================
*/
void idMaterial::ParseStereoEye( idLexer& src )
{
	idToken token;

	if( !src.ReadTokenOnLine( &token ) )
	{
		src.Warning( "missing eye parameter" );
		SetMaterialFlag( MF_DEFAULTED );
		return;
	}

	if( !token.Icmp( "left" ) )
	{
		stereoEye = -1;
	}
	else if( !token.Icmp( "right" ) )
	{
		stereoEye = 1;
	}
	else
	{
		stereoEye = 0;
	}
}

/*
=================
idMaterial::ParseDecalInfo
=================
*/
void idMaterial::ParseDecalInfo( idLexer& src )
{
	idToken token;

	decalInfo.stayTime = src.ParseFloat() * 1000;
	decalInfo.fadeTime = src.ParseFloat() * 1000;
	float	start[4], end[4];
	src.Parse1DMatrix( 4, start );
	src.Parse1DMatrix( 4, end );
	for( int i = 0 ; i < 4 ; i++ )
	{
		decalInfo.start[i] = start[i];
		decalInfo.end[i] = end[i];
	}
}

/*
=============
idMaterial::GetExpressionConstant
=============
*/
int idMaterial::GetExpressionConstant( float f )
{
	int		i;

	for( i = EXP_REG_NUM_PREDEFINED ; i < numRegisters ; i++ )
	{
		if( !pd->registerIsTemporary[i] && pd->shaderRegisters[i] == f )
		{
			return i;
		}
	}
	if( numRegisters == MAX_EXPRESSION_REGISTERS )
	{
		common->Warning( "GetExpressionConstant: material '%s' hit MAX_EXPRESSION_REGISTERS", GetName() );
		SetMaterialFlag( MF_DEFAULTED );
		return 0;
	}
	pd->registerIsTemporary[i] = false;
	pd->shaderRegisters[i] = f;
	numRegisters++;

	return i;
}

/*
=============
idMaterial::GetExpressionTemporary
=============
*/
int idMaterial::GetExpressionTemporary()
{
	if( numRegisters >= MAX_EXPRESSION_REGISTERS )
	{
		common->Warning( "GetExpressionTemporary: material '%s' hit MAX_EXPRESSION_REGISTERS", GetName() );
		SetMaterialFlag( MF_DEFAULTED );
		return 0;
	}
	pd->registerIsTemporary[numRegisters] = true;
	numRegisters++;
	return numRegisters - 1;
}

/*
=============
idMaterial::GetExpressionOp
=============
*/
expOp_t*	idMaterial::GetExpressionOp()
{
	if( numOps == MAX_EXPRESSION_OPS )
	{
		common->Warning( "GetExpressionOp: material '%s' hit MAX_EXPRESSION_OPS", GetName() );
		SetMaterialFlag( MF_DEFAULTED );
		return &pd->shaderOps[0];
	}

	return &pd->shaderOps[numOps++];
}

/*
=================
idMaterial::EmitOp
=================
*/
int idMaterial::EmitOp( int a, int b, expOpType_t opType )
{
	expOp_t*	op;

	// optimize away identity operations
	if( opType == OP_TYPE_ADD )
	{
		if( !pd->registerIsTemporary[a] && pd->shaderRegisters[a] == 0 )
		{
			return b;
		}
		if( !pd->registerIsTemporary[b] && pd->shaderRegisters[b] == 0 )
		{
			return a;
		}
		if( !pd->registerIsTemporary[a] && !pd->registerIsTemporary[b] )
		{
			return GetExpressionConstant( pd->shaderRegisters[a] + pd->shaderRegisters[b] );
		}
	}
	if( opType == OP_TYPE_MULTIPLY )
	{
		if( !pd->registerIsTemporary[a] && pd->shaderRegisters[a] == 1 )
		{
			return b;
		}
		if( !pd->registerIsTemporary[a] && pd->shaderRegisters[a] == 0 )
		{
			return a;
		}
		if( !pd->registerIsTemporary[b] && pd->shaderRegisters[b] == 1 )
		{
			return a;
		}
		if( !pd->registerIsTemporary[b] && pd->shaderRegisters[b] == 0 )
		{
			return b;
		}
		if( !pd->registerIsTemporary[a] && !pd->registerIsTemporary[b] )
		{
			return GetExpressionConstant( pd->shaderRegisters[a] * pd->shaderRegisters[b] );
		}
	}

	op = GetExpressionOp();
	op->opType = opType;
	op->a = a;
	op->b = b;
	op->c = GetExpressionTemporary();

	return op->c;
}

/*
=================
idMaterial::ParseEmitOp
=================
*/
int idMaterial::ParseEmitOp( idLexer& src, int a, expOpType_t opType, int priority )
{
	int		b;

	b = ParseExpressionPriority( src, priority );
	return EmitOp( a, b, opType );
}

/*
=================
idMaterial::ParseTerm

Returns a register index
=================
*/
int idMaterial::ParseTerm( idLexer& src )
{
	idToken token;
	int		a, b;

	src.ReadToken( &token );

	if( token == "(" )
	{
		a = ParseExpression( src );
		MatchToken( src, ")" );
		return a;
	}

	if( !token.Icmp( "time" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_TIME;
	}
	if( !token.Icmp( "parm0" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_PARM0;
	}
	if( !token.Icmp( "parm1" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_PARM1;
	}
	if( !token.Icmp( "parm2" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_PARM2;
	}
	if( !token.Icmp( "parm3" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_PARM3;
	}
	if( !token.Icmp( "parm4" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_PARM4;
	}
	if( !token.Icmp( "parm5" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_PARM5;
	}
	if( !token.Icmp( "parm6" ) )
	{
		pd->registersAreConstant = false;
		pd->referencedParm6 = true;		// WP-E1: `emissive' scales itself by 1 + parm6, so note the clash
		return EXP_REG_PARM6;
	}
	if( !token.Icmp( "parm7" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_PARM7;
	}
	if( !token.Icmp( "parm8" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_PARM8;
	}
	if( !token.Icmp( "parm9" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_PARM9;
	}
	if( !token.Icmp( "parm10" ) )
	{
		pd->registersAreConstant = false;
		pd->referencedParm10 = true;	// WP-E1: `emissive' scales a bake by 1 + parm10, so note the clash
		return EXP_REG_PARM10;
	}
	if( !token.Icmp( "parm11" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_PARM11;
	}
	if( !token.Icmp( "global0" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_GLOBAL0;
	}
	if( !token.Icmp( "global1" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_GLOBAL1;
	}
	if( !token.Icmp( "global2" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_GLOBAL2;
	}
	if( !token.Icmp( "global3" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_GLOBAL3;
	}
	if( !token.Icmp( "global4" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_GLOBAL4;
	}
	if( !token.Icmp( "global5" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_GLOBAL5;
	}
	if( !token.Icmp( "global6" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_GLOBAL6;
	}
	if( !token.Icmp( "global7" ) )
	{
		pd->registersAreConstant = false;
		return EXP_REG_GLOBAL7;
	}
	if( !token.Icmp( "fragmentPrograms" ) )
	{
		return 1.0f;
	}

	if( !token.Icmp( "sound" ) )
	{
		pd->registersAreConstant = false;
		return EmitOp( 0, 0, OP_TYPE_SOUND );
	}

	// parse negative numbers
	if( token == "-" )
	{
		src.ReadToken( &token );
		if( token.type == TT_NUMBER || token == "." )
		{
			return GetExpressionConstant( -( float ) token.GetFloatValue() );
		}
		src.Warning( "Bad negative number '%s'", token.c_str() );
		SetMaterialFlag( MF_DEFAULTED );
		return 0;
	}

	if( token.type == TT_NUMBER || token == "." || token == "-" )
	{
		return GetExpressionConstant( ( float ) token.GetFloatValue() );
	}

	// see if it is a table name
	const idDeclTable* table = static_cast<const idDeclTable*>( declManager->FindType( DECL_TABLE, token.c_str(), false ) );
	if( !table )
	{
		src.Warning( "Bad term '%s'", token.c_str() );
		SetMaterialFlag( MF_DEFAULTED );
		return 0;
	}

	// parse a table expression
	MatchToken( src, "[" );

	b = ParseExpression( src );

	MatchToken( src, "]" );

	return EmitOp( table->Index(), b, OP_TYPE_TABLE );
}

/*
=================
idMaterial::ParseExpressionPriority

Returns a register index
=================
*/
#define	TOP_PRIORITY 4
int idMaterial::ParseExpressionPriority( idLexer& src, int priority )
{
	idToken token;
	int		a;

	if( priority == 0 )
	{
		return ParseTerm( src );
	}

	a = ParseExpressionPriority( src, priority - 1 );

	if( TestMaterialFlag( MF_DEFAULTED ) )  	// we have a parse error
	{
		return 0;
	}

	if( !src.ReadToken( &token ) )
	{
		// we won't get EOF in a real file, but we can
		// when parsing from generated strings
		return a;
	}

	if( priority == 1 && token == "*" )
	{
		return ParseEmitOp( src, a, OP_TYPE_MULTIPLY, priority );
	}
	if( priority == 1 && token == "/" )
	{
		return ParseEmitOp( src, a, OP_TYPE_DIVIDE, priority );
	}
	if( priority == 1 && token == "%" )  	// implied truncate both to integer
	{
		return ParseEmitOp( src, a, OP_TYPE_MOD, priority );
	}
	if( priority == 2 && token == "+" )
	{
		return ParseEmitOp( src, a, OP_TYPE_ADD, priority );
	}
	if( priority == 2 && token == "-" )
	{
		return ParseEmitOp( src, a, OP_TYPE_SUBTRACT, priority );
	}
	if( priority == 3 && token == ">" )
	{
		return ParseEmitOp( src, a, OP_TYPE_GT, priority );
	}
	if( priority == 3 && token == ">=" )
	{
		return ParseEmitOp( src, a, OP_TYPE_GE, priority );
	}
	if( priority == 3 && token == "<" )
	{
		return ParseEmitOp( src, a, OP_TYPE_LT, priority );
	}
	if( priority == 3 && token == "<=" )
	{
		return ParseEmitOp( src, a, OP_TYPE_LE, priority );
	}
	if( priority == 3 && token == "==" )
	{
		return ParseEmitOp( src, a, OP_TYPE_EQ, priority );
	}
	if( priority == 3 && token == "!=" )
	{
		return ParseEmitOp( src, a, OP_TYPE_NE, priority );
	}
	if( priority == 4 && token == "&&" )
	{
		return ParseEmitOp( src, a, OP_TYPE_AND, priority );
	}
	if( priority == 4 && token == "||" )
	{
		return ParseEmitOp( src, a, OP_TYPE_OR, priority );
	}

	// assume that anything else terminates the expression
	// not too robust error checking...

	src.UnreadToken( &token );

	return a;
}

/*
=================
idMaterial::ParseExpression

Returns a register index
=================
*/
int idMaterial::ParseExpression( idLexer& src )
{
	return ParseExpressionPriority( src, TOP_PRIORITY );
}


/*
===============
idMaterial::ClearStage
===============
*/
void idMaterial::ClearStage( shaderStage_t* ss )
{
	ss->drawStateBits = 0;
	ss->conditionRegister = GetExpressionConstant( 1 );
	ss->color.registers[0] =
		ss->color.registers[1] =
			ss->color.registers[2] =
				ss->color.registers[3] = GetExpressionConstant( 1 );
}

/*
===============
idMaterial::NameToSrcBlendMode
===============
*/
int idMaterial::NameToSrcBlendMode( const idStr& name )
{
	if( !name.Icmp( "GL_ONE" ) )
	{
		return GLS_SRCBLEND_ONE;
	}
	else if( !name.Icmp( "GL_ZERO" ) )
	{
		return GLS_SRCBLEND_ZERO;
	}
	else if( !name.Icmp( "GL_DST_COLOR" ) )
	{
		return GLS_SRCBLEND_DST_COLOR;
	}
	else if( !name.Icmp( "GL_ONE_MINUS_DST_COLOR" ) )
	{
		return GLS_SRCBLEND_ONE_MINUS_DST_COLOR;
	}
	else if( !name.Icmp( "GL_SRC_ALPHA" ) )
	{
		return GLS_SRCBLEND_SRC_ALPHA;
	}
	else if( !name.Icmp( "GL_ONE_MINUS_SRC_ALPHA" ) )
	{
		return GLS_SRCBLEND_ONE_MINUS_SRC_ALPHA;
	}
	else if( !name.Icmp( "GL_DST_ALPHA" ) )
	{
		return GLS_SRCBLEND_DST_ALPHA;
	}
	else if( !name.Icmp( "GL_ONE_MINUS_DST_ALPHA" ) )
	{
		return GLS_SRCBLEND_ONE_MINUS_DST_ALPHA;
	}
	else if( !name.Icmp( "GL_SRC_ALPHA_SATURATE" ) )
	{
		assert( 0 ); // FIX ME
		return GLS_SRCBLEND_SRC_ALPHA;
	}

	common->Warning( "unknown blend mode '%s' in material '%s'", name.c_str(), GetName() );
	SetMaterialFlag( MF_DEFAULTED );

	return GLS_SRCBLEND_ONE;
}

/*
===============
idMaterial::NameToDstBlendMode
===============
*/
int idMaterial::NameToDstBlendMode( const idStr& name )
{
	if( !name.Icmp( "GL_ONE" ) )
	{
		return GLS_DSTBLEND_ONE;
	}
	else if( !name.Icmp( "GL_ZERO" ) )
	{
		return GLS_DSTBLEND_ZERO;
	}
	else if( !name.Icmp( "GL_SRC_ALPHA" ) )
	{
		return GLS_DSTBLEND_SRC_ALPHA;
	}
	else if( !name.Icmp( "GL_ONE_MINUS_SRC_ALPHA" ) )
	{
		return GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA;
	}
	else if( !name.Icmp( "GL_DST_ALPHA" ) )
	{
		return GLS_DSTBLEND_DST_ALPHA;
	}
	else if( !name.Icmp( "GL_ONE_MINUS_DST_ALPHA" ) )
	{
		return GLS_DSTBLEND_ONE_MINUS_DST_ALPHA;
	}
	else if( !name.Icmp( "GL_SRC_COLOR" ) )
	{
		return GLS_DSTBLEND_SRC_COLOR;
	}
	else if( !name.Icmp( "GL_ONE_MINUS_SRC_COLOR" ) )
	{
		return GLS_DSTBLEND_ONE_MINUS_SRC_COLOR;
	}

	common->Warning( "unknown blend mode '%s' in material '%s'", name.c_str(), GetName() );
	SetMaterialFlag( MF_DEFAULTED );

	return GLS_DSTBLEND_ONE;
}

/*
================
idMaterial::ParseBlend
================
*/
void idMaterial::ParseBlend( idLexer& src, shaderStage_t* stage, bool* explicitRmao )
{
	idToken token;
	int		srcBlend, dstBlend;

	if( !src.ReadToken( &token ) )
	{
		return;
	}

	const uint64 nonBlendBits = stage->drawStateBits & ~( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS );

	// blending combinations
	if( !token.Icmp( "blend" ) )
	{
		stage->drawStateBits = nonBlendBits | GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA;
		return;
	}
	if( !token.Icmp( "add" ) )
	{
		stage->drawStateBits = nonBlendBits | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE;
		return;
	}
	if( !token.Icmp( "filter" ) || !token.Icmp( "modulate" ) )
	{
		stage->drawStateBits = nonBlendBits | GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ZERO;
		return;
	}
	if( !token.Icmp( "none" ) )
	{
		// none is used when defining an alpha mask that doesn't draw
		stage->drawStateBits = nonBlendBits | GLS_SRCBLEND_ZERO | GLS_DSTBLEND_ONE;
		return;
	}
	if( !token.Icmp( "bumpmap" ) || !token.Icmp( "normalmap" ) )
	{
		stage->lighting = SL_BUMP;
		return;
	}
	if( !token.Icmp( "diffusemap" ) || !token.Icmp( "basecolormap" ) )
	{
		stage->lighting = SL_DIFFUSE;
		return;
	}
	if( !token.Icmp( "specularmap" ) ||  !token.Icmp( "rmaomap" ) )
	{
		stage->lighting = SL_SPECULAR;
		if( explicitRmao != NULL && !token.Icmp( "rmaomap" ) )
		{
			*explicitRmao = true;
		}
		return;
	}

	srcBlend = NameToSrcBlendMode( token );

	MatchToken( src, "," );
	if( !src.ReadToken( &token ) )
	{
		return;
	}
	dstBlend = NameToDstBlendMode( token );

	stage->drawStateBits = nonBlendBits | srcBlend | dstBlend;
}

/*
================
idMaterial::ParseVertexParm

If there is a single value, it will be repeated across all elements
If there are two values, 3 = 0.0, 4 = 1.0
if there are three values, 4 = 1.0
================
*/
void idMaterial::ParseVertexParm( idLexer& src, newShaderStage_t* newStage )
{
	idToken				token;

	src.ReadTokenOnLine( &token );
	int	parm = token.GetIntValue();
	if( !token.IsNumeric() || parm < 0 || parm >= MAX_VERTEX_PARMS )
	{
		common->Warning( "bad vertexParm number\n" );
		SetMaterialFlag( MF_DEFAULTED );
		return;
	}
	if( parm >= newStage->numVertexParms )
	{
		newStage->numVertexParms = parm + 1;
	}

	newStage->vertexParms[parm][0] = ParseExpression( src );

	src.ReadTokenOnLine( &token );
	if( !token[0] || token.Icmp( "," ) )
	{
		newStage->vertexParms[parm][1] =
			newStage->vertexParms[parm][2] =
				newStage->vertexParms[parm][3] = newStage->vertexParms[parm][0];
		return;
	}

	newStage->vertexParms[parm][1] = ParseExpression( src );

	src.ReadTokenOnLine( &token );
	if( !token[0] || token.Icmp( "," ) )
	{
		newStage->vertexParms[parm][2] = GetExpressionConstant( 0 );
		newStage->vertexParms[parm][3] = GetExpressionConstant( 1 );
		return;
	}

	newStage->vertexParms[parm][2] = ParseExpression( src );

	src.ReadTokenOnLine( &token );
	if( !token[0] || token.Icmp( "," ) )
	{
		newStage->vertexParms[parm][3] = GetExpressionConstant( 1 );
		return;
	}

	newStage->vertexParms[parm][3] = ParseExpression( src );
}

/*
================
idMaterial::ParseVertexParm2
================
*/
void idMaterial::ParseVertexParm2( idLexer& src, newShaderStage_t* newStage )
{
	idToken	token;
	src.ReadTokenOnLine( &token );
	int	parm = token.GetIntValue();
	if( !token.IsNumeric() || parm < 0 || parm >= MAX_VERTEX_PARMS )
	{
		common->Warning( "bad vertexParm number\n" );
		SetMaterialFlag( MF_DEFAULTED );
		return;
	}

	if( parm >= newStage->numVertexParms )
	{
		newStage->numVertexParms = parm + 1;
	}

	newStage->vertexParms[parm][0] = ParseExpression( src );
	MatchToken( src, "," );
	newStage->vertexParms[parm][1] = ParseExpression( src );
	MatchToken( src, "," );
	newStage->vertexParms[parm][2] = ParseExpression( src );
	MatchToken( src, "," );
	newStage->vertexParms[parm][3] = ParseExpression( src );
}


/*
================
idMaterial::ParseFragmentMap
================
*/
bool idMaterial::ParseFragmentMap( idLexer& src, newShaderStage_t* newStage )
{
	const char*			str;
	textureFilter_t		tf;
	textureRepeat_t		trp;
	textureUsage_t		td;
	cubeFiles_t			cubeMap;
	idToken				token;

	tf = TF_DEFAULT;
	trp = TR_REPEAT;
	td = TD_DEFAULT;
	cubeMap = CF_2D;

	src.ReadTokenOnLine( &token );
	int	unit = token.GetIntValue();
	if( !token.IsNumeric() || unit < 0 || unit >= MAX_FRAGMENT_IMAGES )
	{
		common->Warning( "bad fragmentMap number\n" );
		SetMaterialFlag( MF_DEFAULTED );
		return false;
	}

	// unit 1 is the normal map.. make sure it gets flagged as the proper depth
	if( unit == 1 )
	{
		td = TD_BUMP;
	}

	if( unit >= newStage->numFragmentProgramImages )
	{
		newStage->numFragmentProgramImages = unit + 1;
	}

	while( 1 )
	{
		src.ReadTokenOnLine( &token );

		if( !token.Icmp( "normalMap" ) )
		{
			td = TD_BUMP;
			continue;
		}
		if( !token.Icmp( "cubeMap" ) )
		{
			cubeMap = CF_NATIVE;
			continue;
		}
		if( !token.Icmp( "cameraCubeMap" ) )
		{
			cubeMap = CF_CAMERA;
			continue;
		}
		if( !token.Icmp( "quakeCubeMap" ) )
		{
			cubeMap = CF_QUAKE1;
			continue;
		}
		if( !token.Icmp( "cubeMapSingle" ) )
		{
			cubeMap = CF_SINGLE;
			continue;
		}
		if( !token.Icmp( "panoramaMap" ) )
		{
			cubeMap = CF_PANORAMA;
			continue;
		}
		if( !token.Icmp( "hdriMap" ) )
		{
			cubeMap = CF_PANORAMA;
			td = TD_HDRI;
			continue;
		}
		if( !token.Icmp( "nearest" ) )
		{
			tf = TF_NEAREST;
			continue;
		}
		if( !token.Icmp( "linear" ) )
		{
			tf = TF_LINEAR;
			continue;
		}
		if( !token.Icmp( "clamp" ) )
		{
			trp = TR_CLAMP;
			continue;
		}
		if( !token.Icmp( "noclamp" ) )
		{
			trp = TR_REPEAT;
			continue;
		}
		if( !token.Icmp( "zeroclamp" ) )
		{
			trp = TR_CLAMP_TO_ZERO;
			continue;
		}
		if( !token.Icmp( "alphazeroclamp" ) )
		{
			trp = TR_CLAMP_TO_ZERO_ALPHA;
			continue;
		}
		if( !token.Icmp( "forceHighQuality" ) )
		{
			continue;
		}
		if( !token.Icmp( "highquality" ) )
		{
			continue;
		}
		if( !token.Icmp( "uncompressed" ) )
		{
			continue;
		}
		if( !token.Icmp( "nopicmip" ) )
		{
			continue;
		}

		// assume anything else is the image name
		src.UnreadToken( &token );
		break;
	}
	str = R_ParsePastImageProgram( src );

	// WP-J15 ( Wave 4C ): _currentRenderFrost is allocated lazily per-frame by FrostPass; skip file lookup
	if( !idStr::Icmp( str, "_currentRenderFrost" ) )
	{
		newStage->fragmentProgramImages[unit] = NULL;
		return true;
	}

	newStage->fragmentProgramImages[unit] =
		globalImages->ImageFromFile( str, tf, trp, td, cubeMap );
	if( !newStage->fragmentProgramImages[unit] )
	{
		newStage->fragmentProgramImages[unit] = globalImages->defaultImage;
	}
	return false;
}

/*
===============
idMaterial::ParseStencilCompare
===============
*/
void idMaterial::ParseStencilCompare( const idToken& token, stencilComp_t* stencilComp )
{
	if( !token.Icmp( "Greater" ) )
	{
		*stencilComp = STENCIL_COMP_GREATER;
		return;
	}

	if( !token.Icmp( "GEqual" ) )
	{
		*stencilComp = STENCIL_COMP_GEQUAL;
		return;
	}

	if( !token.Icmp( "Less" ) )
	{
		*stencilComp = STENCIL_COMP_LESS;
		return;
	}

	if( !token.Icmp( "LEqual" ) )
	{
		*stencilComp = STENCIL_COMP_LEQUAL;
		return;
	}

	if( !token.Icmp( "Equal" ) )
	{
		*stencilComp = STENCIL_COMP_EQUAL;
		return;
	}

	if( !token.Icmp( "NotEqual" ) )
	{
		*stencilComp = STENCIL_COMP_NOTEQUAL;
		return;
	}

	if( !token.Icmp( "Always" ) )
	{
		*stencilComp = STENCIL_COMP_ALWAYS;
		return;
	}

	if( !token.Icmp( "Never" ) )
	{
		*stencilComp = STENCIL_COMP_NEVER;
		return;
	}

	common->Warning( "Material %s expected a valid stencil comparison function. Got %s", GetName(), token.c_str() );
}

/*
===============
idMaterial::ParseStencilOperation
===============
*/
void idMaterial::ParseStencilOperation( const idToken& token, stencilOperation_t* stencilOp )
{
	if( !token.Icmp( "Keep" ) )
	{
		*stencilOp = STENCIL_OP_KEEP;
		return;
	}

	if( !token.Icmp( "Zero" ) )
	{
		*stencilOp = STENCIL_OP_ZERO;
		return;
	}

	if( !token.Icmp( "Replace" ) )
	{
		*stencilOp = STENCIL_OP_REPLACE;
		return;
	}

	if( !token.Icmp( "IncrSat" ) )
	{
		*stencilOp = STENCIL_OP_INCRSAT;
		return;
	}

	if( !token.Icmp( "DecrSat" ) )
	{
		*stencilOp = STENCIL_OP_DECRSAT;
		return;
	}

	if( !token.Icmp( "Invert" ) )
	{
		*stencilOp = STENCIL_OP_INVERT;
		return;
	}

	if( !token.Icmp( "IncrWrap" ) )
	{
		*stencilOp = STENCIL_OP_INCRWRAP;
		return;
	}

	if( !token.Icmp( "DecrWrap" ) )
	{
		*stencilOp = STENCIL_OP_DECRWRAP;
		return;
	}

	common->Warning( "Material %s expected a valid stencil operation function. Got %s", GetName(), token.c_str() );
}

/*
===============
idMaterial::ParseStencil
===============
*/
void idMaterial::ParseStencil( idLexer& src, stencilStage_t* stencilStage )
{
	idToken	token;
	src.ReadToken( &token );
	if( token.Icmp( "{" ) )
	{
		common->Warning( "Material %s Missing { after stencil", GetName() );
		return;
	}

	while( 1 )
	{
		if( TestMaterialFlag( MF_DEFAULTED ) )  	// we have a parse error
		{
			return;
		}

		if( !src.ExpectAnyToken( &token ) )
		{
			SetMaterialFlag( MF_DEFAULTED );
			return;
		}

		if( !token.Icmp( "}" ) )
		{
			break;
		}

		if( !token.Icmp( "Ref" ) )
		{
			src.ReadTokenOnLine( &token );

			if( !token.IsNumeric() )
			{
				common->Warning( "Material %s expected number for stencil ref value. Got %s", GetName(), token.c_str() );
				continue;
			}

			if( token.GetIntValue() > 255 || token.GetIntValue() < 0 )
			{
				common->Warning( "Material %s expected stencil ref value between 0 and 255. Got %s", GetName(), token.c_str() );
				continue;
			}

			stencilStage->ref = token.GetIntValue();
			continue;
		}

		if( !token.Icmp( "Comp" ) )
		{
			src.ReadTokenOnLine( &token );
			ParseStencilCompare( token, &stencilStage->comp );
			continue;
		}

		if( !token.Icmp( "Pass" ) )
		{
			src.ReadTokenOnLine( &token );
			ParseStencilOperation( token, &stencilStage->pass );
			continue;
		}

		if( !token.Icmp( "Fail" ) )
		{
			src.ReadTokenOnLine( &token );
			ParseStencilOperation( token, &stencilStage->fail );
			continue;
		}

		if( !token.Icmp( "ZFail" ) )
		{
			src.ReadTokenOnLine( &token );
			ParseStencilOperation( token, &stencilStage->zFail );
			continue;
		}

		common->Warning( "Material %s expected a valid stencil keyword. Got %s.", GetName(), token.c_str() );
	}
}

/*
===============
idMaterial::MultiplyTextureMatrix
===============
*/
void idMaterial::MultiplyTextureMatrix( textureStage_t* ts, int registers[2][3] )
{
	int		old[2][3];

	if( !ts->hasMatrix )
	{
		ts->hasMatrix = true;
		memcpy( ts->matrix, registers, sizeof( ts->matrix ) );
		return;
	}

	memcpy( old, ts->matrix, sizeof( old ) );

	// multiply the two maticies
	ts->matrix[0][0] = EmitOp(
						   EmitOp( old[0][0], registers[0][0], OP_TYPE_MULTIPLY ),
						   EmitOp( old[0][1], registers[1][0], OP_TYPE_MULTIPLY ), OP_TYPE_ADD );
	ts->matrix[0][1] = EmitOp(
						   EmitOp( old[0][0], registers[0][1], OP_TYPE_MULTIPLY ),
						   EmitOp( old[0][1], registers[1][1], OP_TYPE_MULTIPLY ), OP_TYPE_ADD );
	ts->matrix[0][2] = EmitOp(
						   EmitOp(
							   EmitOp( old[0][0], registers[0][2], OP_TYPE_MULTIPLY ),
							   EmitOp( old[0][1], registers[1][2], OP_TYPE_MULTIPLY ), OP_TYPE_ADD ),
						   old[0][2], OP_TYPE_ADD );

	ts->matrix[1][0] = EmitOp(
						   EmitOp( old[1][0], registers[0][0], OP_TYPE_MULTIPLY ),
						   EmitOp( old[1][1], registers[1][0], OP_TYPE_MULTIPLY ), OP_TYPE_ADD );
	ts->matrix[1][1] = EmitOp(
						   EmitOp( old[1][0], registers[0][1], OP_TYPE_MULTIPLY ),
						   EmitOp( old[1][1], registers[1][1], OP_TYPE_MULTIPLY ), OP_TYPE_ADD );
	ts->matrix[1][2] = EmitOp(
						   EmitOp(
							   EmitOp( old[1][0], registers[0][2], OP_TYPE_MULTIPLY ),
							   EmitOp( old[1][1], registers[1][2], OP_TYPE_MULTIPLY ), OP_TYPE_ADD ),
						   old[1][2], OP_TYPE_ADD );

}

/*
=================
idMaterial::ParseStage

An open brace has been parsed


{
	if <expression>
	map <imageprogram>
	"nearest" "linear" "clamp" "zeroclamp" "uncompressed" "highquality" "nopicmip"
	scroll, scale, rotate
}

=================
*/
void idMaterial::ParseStage( idLexer& src, const textureRepeat_t trpDefault )
{
	idToken				token;
	const char*			str;
	shaderStage_t*		ss;
	textureStage_t*		ts;
	textureFilter_t		tf;
	textureRepeat_t		trp;
	textureUsage_t		td;
	cubeFiles_t			cubeMap;
	int                 cubeMapSize = 0; // SP: The size of the cubemap for subimage uploading to the cubemap targets.
	char				imageName[MAX_IMAGE_NAME];
	int					a, b;
	int					matrix[2][3];
	newShaderStage_t	newStage;
	stencilStage_t      stencilStage; // SP

	if( numStages >= MAX_SHADER_STAGES )
	{
		SetMaterialFlag( MF_DEFAULTED );
		common->Warning( "material '%s' exceeded %i stages", GetName(), MAX_SHADER_STAGES );
	}

	tf = TF_DEFAULT;
	trp = trpDefault;
	td = TD_DEFAULT;
	cubeMap = CF_2D;

	imageName[0] = 0;

	memset( &newStage, 0, sizeof( newStage ) );
	newStage.glslProgram = -1;
	newStage.glslProgramSkinned = -1;
	for( int p = 0; p < MAX_VERTEX_PARMS; p++ )
	{
		for( int k = 0; k < 4; k++ )
		{
			newStage.vertexParms[p][k] = -1;
		}
	}
	bool isRefractProgram = false;
	bool isHeatHazeSimple = false;
	bool isHeatHazeMask = false;
	bool isHeatHazeVertex = false;
	bool isOtherProgram = false;
	idStr vertexProgName;
	idStr fragmentProgName;
	bool stageUsesFrost = false;
	bool stageExplicitRmao = false;

	ss = &pd->parseStages[numStages];
	ts = &ss->texture;

	ClearStage( ss );

	while( 1 )
	{
		if( TestMaterialFlag( MF_DEFAULTED ) )  	// we have a parse error
		{
			return;
		}
		if( !src.ExpectAnyToken( &token ) )
		{
			SetMaterialFlag( MF_DEFAULTED );
			return;
		}

		// the close brace for the entire material ends the draw block
		if( token == "}" )
		{
			break;
		}

		//BSM Nerve: Added for stage naming in the material editor
		if( !token.Icmp( "name" ) )
		{
			src.SkipRestOfLine();
			continue;
		}

		// image options
		if( !token.Icmp( "blend" ) )
		{
			ParseBlend( src, ss, &stageExplicitRmao );
			continue;
		}

		if( !token.Icmp( "map" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::Copynz( imageName, str, sizeof( imageName ) );
			continue;
		}

		if( !token.Icmp( "remoteRenderMap" ) )
		{
			ts->dynamic = DI_REMOTE_RENDER;
			ts->width = src.ParseInt();
			ts->height = src.ParseInt();
			continue;
		}

		if( !token.Icmp( "mirrorRenderMap" ) )
		{
			ts->dynamic = DI_MIRROR_RENDER;
			ts->width = src.ParseInt();
			ts->height = src.ParseInt();
			ts->texgen = TG_SCREEN;
			continue;
		}

		if( !token.Icmp( "xrayRenderMap" ) )
		{
			ts->dynamic = DI_XRAY_RENDER;
			ts->width = src.ParseInt();
			ts->height = src.ParseInt();
			ts->texgen = TG_SCREEN;
			continue;
		}

		if( !token.Icmp( "guiRenderMap" ) )
		{
			// Emit fullscreen view of the gui to this dynamically generated texture
			ts->dynamic = DI_GUI_RENDER;
			ts->width = src.ParseInt();
			ts->height = src.ParseInt();
			continue;
		}

#if 0
		if( !token.Icmp( "renderTargetMap" ) )
		{
			// Emit fullscreen view of the gui to this dynamically generated texture
			idToken otherMaterialToken;
			ts->dynamic = DI_RENDER_TARGET;
			src.ReadToken( &otherMaterialToken );
			ts->renderTargetMaterial = declManager->FindMaterial( otherMaterialToken.c_str() );
			ts->width = src.ParseInt();
			ts->height = src.ParseInt();
			continue;
		}
#endif

		if( !token.Icmp( "screen" ) )
		{
			ts->texgen = TG_SCREEN;
			continue;
		}
		if( !token.Icmp( "screen2" ) )
		{
			ts->texgen = TG_SCREEN2;
			continue;
		}
		if( !token.Icmp( "glassWarp" ) )
		{
			ts->texgen = TG_GLASSWARP;
			continue;
		}

		if( !token.Icmp( "videomap" ) )
		{
			// note that videomaps will always be in clamp mode, so texture
			// coordinates had better be in the 0 to 1 range
			if( !src.ReadToken( &token ) )
			{
				common->Warning( "missing parameter for 'videoMap' keyword in material '%s'", GetName() );
				continue;
			}
			bool loop = false;
			if( !token.Icmp( "loop" ) )
			{
				loop = true;
				if( !src.ReadToken( &token ) )
				{
					common->Warning( "missing parameter for 'videoMap' keyword in material '%s'", GetName() );
					continue;
				}
			}
#if !defined( DMAP )
			ts->cinematic = idCinematic::Alloc();
			ts->cinematic->InitFromFile( token.c_str(), loop, NULL );
#endif
			continue;
		}

		if( !token.Icmp( "soundmap" ) )
		{
			if( !src.ReadToken( &token ) )
			{
				common->Warning( "missing parameter for 'soundmap' keyword in material '%s'", GetName() );
				continue;
			}
#if !defined( DMAP )
			ts->cinematic = new( TAG_MATERIAL ) idSndWindow();
			ts->cinematic->InitFromFile( token.c_str(), true, NULL );
#endif
			continue;
		}

		if( !token.Icmp( "cubeMap" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::Copynz( imageName, str, sizeof( imageName ) );
			cubeMap = CF_NATIVE;
			continue;
		}

		if( !token.Icmp( "cubeMapSingle" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::Copynz( imageName, str, sizeof( imageName ) );
			cubeMap = CF_SINGLE;
			td = TD_HIGHQUALITY_CUBE;
			continue;
		}

		if( !token.Icmp( "panoramaMap" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::Copynz( imageName, str, sizeof( imageName ) );
			cubeMap = CF_PANORAMA;
			td = TD_HIGHQUALITY_CUBE;
			continue;
		}

		if( !token.Icmp( "hdriMap" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::Copynz( imageName, str, sizeof( imageName ) );
			cubeMap = CF_PANORAMA;
			td = TD_HDRI;
			continue;
		}

		if( !token.Icmp( "cubeMapSize" ) )
		{
			cubeMapSize = src.ParseInt();
			continue;
		}

		if( !token.Icmp( "cameraCubeMap" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::Copynz( imageName, str, sizeof( imageName ) );
			cubeMap = CF_CAMERA;
			continue;
		}

		if( !token.Icmp( "quakeCubeMap" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::Copynz( imageName, str, sizeof( imageName ) );
			cubeMap = CF_QUAKE1;
			continue;
		}

		if( !token.Icmp( "ignoreAlphaTest" ) )
		{
			ss->ignoreAlphaTest = true;
			continue;
		}
		if( !token.Icmp( "nearest" ) )
		{
			tf = TF_NEAREST;
			continue;
		}
		if( !token.Icmp( "linear" ) )
		{
			tf = TF_LINEAR;
			continue;
		}
		if( !token.Icmp( "clamp" ) )
		{
			trp = TR_CLAMP;
			continue;
		}
		if( !token.Icmp( "noclamp" ) )
		{
			trp = TR_REPEAT;
			continue;
		}
		if( !token.Icmp( "zeroclamp" ) )
		{
			trp = TR_CLAMP_TO_ZERO;
			continue;
		}
		if( !token.Icmp( "alphazeroclamp" ) )
		{
			trp = TR_CLAMP_TO_ZERO_ALPHA;
			continue;
		}
		if( !token.Icmp( "forceHighQuality" ) )
		{
			continue;
		}
		if( !token.Icmp( "highquality" ) )
		{
			continue;
		}
		if( !token.Icmp( "uncompressedCubeMap" ) )
		{
			td = TD_HIGHQUALITY_CUBE;	// motorsep 05-17-2015; token to mark cubemap/skybox to be uncompressed texture
			continue;
		}
		if( !token.Icmp( "nopicmip" ) )
		{
			continue;
		}
		if( !token.Icmp( "vertexColor" ) )
		{
			ss->vertexColor = SVC_MODULATE;
			continue;
		}
		if( !token.Icmp( "inverseVertexColor" ) )
		{
			ss->vertexColor = SVC_INVERSE_MODULATE;
			continue;
		}

		// privatePolygonOffset
		else if( !token.Icmp( "privatePolygonOffset" ) )
		{
			if( !src.ReadTokenOnLine( &token ) )
			{
				ss->privatePolygonOffset = 1;
				continue;
			}
			// explict larger (or negative) offset
			src.UnreadToken( &token );
			ss->privatePolygonOffset = src.ParseFloat();
			continue;
		}

		// texture coordinate generation
		if( !token.Icmp( "texGen" ) )
		{
			src.ExpectAnyToken( &token );
			if( !token.Icmp( "normal" ) )
			{
				ts->texgen = TG_DIFFUSE_CUBE;
			}
			else if( !token.Icmp( "reflect" ) )
			{
				ts->texgen = TG_REFLECT_CUBE;
			}
			else if( !token.Icmp( "reflect2" ) )
			{
				ts->texgen = TG_REFLECT_CUBE2;
			}
			else if( !token.Icmp( "skybox" ) )
			{
				ts->texgen = TG_SKYBOX_CUBE;
			}
			else if( !token.Icmp( "wobbleSky" ) )
			{
				ts->texgen = TG_WOBBLESKY_CUBE;
				texGenRegisters[0] = ParseExpression( src );
				texGenRegisters[1] = ParseExpression( src );
				texGenRegisters[2] = ParseExpression( src );
			}
			else
			{
				common->Warning( "bad texGen '%s' in material %s", token.c_str(), GetName() );
				SetMaterialFlag( MF_DEFAULTED );
			}
			continue;
		}
		if( !token.Icmp( "scroll" ) || !token.Icmp( "translate" ) )
		{
			a = ParseExpression( src );
			MatchToken( src, "," );
			b = ParseExpression( src );
			matrix[0][0] = GetExpressionConstant( 1 );
			matrix[0][1] = GetExpressionConstant( 0 );
			matrix[0][2] = a;
			matrix[1][0] = GetExpressionConstant( 0 );
			matrix[1][1] = GetExpressionConstant( 1 );
			matrix[1][2] = b;

			MultiplyTextureMatrix( ts, matrix );
			continue;
		}
		if( !token.Icmp( "scale" ) )
		{
			a = ParseExpression( src );
			MatchToken( src, "," );
			b = ParseExpression( src );
			// this just scales without a centering
			matrix[0][0] = a;
			matrix[0][1] = GetExpressionConstant( 0 );
			matrix[0][2] = GetExpressionConstant( 0 );
			matrix[1][0] = GetExpressionConstant( 0 );
			matrix[1][1] = b;
			matrix[1][2] = GetExpressionConstant( 0 );

			MultiplyTextureMatrix( ts, matrix );
			continue;
		}
		if( !token.Icmp( "centerScale" ) )
		{
			a = ParseExpression( src );
			MatchToken( src, "," );
			b = ParseExpression( src );
			// this subtracts 0.5, then scales, then adds 0.5
			matrix[0][0] = a;
			matrix[0][1] = GetExpressionConstant( 0 );
			matrix[0][2] = EmitOp( GetExpressionConstant( 0.5 ), EmitOp( GetExpressionConstant( 0.5 ), a, OP_TYPE_MULTIPLY ), OP_TYPE_SUBTRACT );
			matrix[1][0] = GetExpressionConstant( 0 );
			matrix[1][1] = b;
			matrix[1][2] = EmitOp( GetExpressionConstant( 0.5 ), EmitOp( GetExpressionConstant( 0.5 ), b, OP_TYPE_MULTIPLY ), OP_TYPE_SUBTRACT );

			MultiplyTextureMatrix( ts, matrix );
			continue;
		}
		if( !token.Icmp( "shear" ) )
		{
			a = ParseExpression( src );
			MatchToken( src, "," );
			b = ParseExpression( src );
			// this subtracts 0.5, then shears, then adds 0.5
			matrix[0][0] = GetExpressionConstant( 1 );
			matrix[0][1] = a;
			matrix[0][2] = EmitOp( GetExpressionConstant( -0.5 ), a, OP_TYPE_MULTIPLY );
			matrix[1][0] = b;
			matrix[1][1] = GetExpressionConstant( 1 );
			matrix[1][2] = EmitOp( GetExpressionConstant( -0.5 ), b, OP_TYPE_MULTIPLY );

			MultiplyTextureMatrix( ts, matrix );
			continue;
		}
		if( !token.Icmp( "rotate" ) )
		{
			const idDeclTable* table;
			int		sinReg, cosReg;

			// in cycles
			a = ParseExpression( src );

			table = static_cast<const idDeclTable*>( declManager->FindType( DECL_TABLE, "sinTable", false ) );
			if( !table )
			{
				common->Warning( "no sinTable for rotate defined" );
				SetMaterialFlag( MF_DEFAULTED );
				return;
			}
			sinReg = EmitOp( table->Index(), a, OP_TYPE_TABLE );

			table = static_cast<const idDeclTable*>( declManager->FindType( DECL_TABLE, "cosTable", false ) );
			if( !table )
			{
				common->Warning( "no cosTable for rotate defined" );
				SetMaterialFlag( MF_DEFAULTED );
				return;
			}
			cosReg = EmitOp( table->Index(), a, OP_TYPE_TABLE );

			// this subtracts 0.5, then rotates, then adds 0.5
			matrix[0][0] = cosReg;
			matrix[0][1] = EmitOp( GetExpressionConstant( 0 ), sinReg, OP_TYPE_SUBTRACT );
			matrix[0][2] = EmitOp( EmitOp( EmitOp( GetExpressionConstant( -0.5 ), cosReg, OP_TYPE_MULTIPLY ),
										   EmitOp( GetExpressionConstant( 0.5 ), sinReg, OP_TYPE_MULTIPLY ), OP_TYPE_ADD ),
								   GetExpressionConstant( 0.5 ), OP_TYPE_ADD );

			matrix[1][0] = sinReg;
			matrix[1][1] = cosReg;
			matrix[1][2] = EmitOp( EmitOp( EmitOp( GetExpressionConstant( -0.5 ), sinReg, OP_TYPE_MULTIPLY ),
										   EmitOp( GetExpressionConstant( -0.5 ), cosReg, OP_TYPE_MULTIPLY ), OP_TYPE_ADD ),
								   GetExpressionConstant( 0.5 ), OP_TYPE_ADD );

			MultiplyTextureMatrix( ts, matrix );
			continue;
		}

		// color mask options
		if( !token.Icmp( "maskRed" ) )
		{
			ss->drawStateBits |= GLS_REDMASK;
			continue;
		}
		if( !token.Icmp( "maskGreen" ) )
		{
			ss->drawStateBits |= GLS_GREENMASK;
			continue;
		}
		if( !token.Icmp( "maskBlue" ) )
		{
			ss->drawStateBits |= GLS_BLUEMASK;
			continue;
		}
		if( !token.Icmp( "maskAlpha" ) )
		{
			ss->drawStateBits |= GLS_ALPHAMASK;
			continue;
		}
		if( !token.Icmp( "maskColor" ) )
		{
			ss->drawStateBits |= GLS_COLORMASK;
			continue;
		}
		if( !token.Icmp( "maskDepth" ) )
		{
			ss->drawStateBits |= GLS_DEPTHMASK;
			continue;
		}
		// ---- WP-J21: the bloom's gate, a stage word: "glow" opens this stage, "noGlow" shuts it ----
		if( !token.Icmp( "glow" ) )
		{
			if( ss->glowKey != GLOW_KEY_NOGLOW )
			{
				ss->glowKey = GLOW_KEY_GLOW;
			}
			continue;
		}
		if( !token.Icmp( "noGlow" ) )
		{
			ss->glowKey = GLOW_KEY_NOGLOW;
			continue;
		}
		// ---- END WP-J21 ----
		if( !token.Icmp( "alphaTest" ) )
		{
			ss->hasAlphaTest = true;
			ss->alphaTestRegister = ParseExpression( src );
			coverage = MC_PERFORATED;
			continue;
		}

		// shorthand for 2D modulated
		if( !token.Icmp( "colored" ) )
		{
			ss->color.registers[0] = EXP_REG_PARM0;
			ss->color.registers[1] = EXP_REG_PARM1;
			ss->color.registers[2] = EXP_REG_PARM2;
			ss->color.registers[3] = EXP_REG_PARM3;
			pd->registersAreConstant = false;
			pd->stageColorExplicit[( int )( ss - pd->parseStages )] = true;		// WP-E1
			continue;
		}

		if( !token.Icmp( "color" ) )
		{
			ss->color.registers[0] = ParseExpression( src );
			MatchToken( src, "," );
			ss->color.registers[1] = ParseExpression( src );
			MatchToken( src, "," );
			ss->color.registers[2] = ParseExpression( src );
			MatchToken( src, "," );
			ss->color.registers[3] = ParseExpression( src );
			pd->stageColorExplicit[( int )( ss - pd->parseStages )] = true;		// WP-E1
			continue;
		}
		if( !token.Icmp( "red" ) )
		{
			ss->color.registers[0] = ParseExpression( src );
			pd->stageColorExplicit[( int )( ss - pd->parseStages )] = true;		// WP-E1
			continue;
		}
		if( !token.Icmp( "green" ) )
		{
			ss->color.registers[1] = ParseExpression( src );
			pd->stageColorExplicit[( int )( ss - pd->parseStages )] = true;		// WP-E1
			continue;
		}
		if( !token.Icmp( "blue" ) )
		{
			ss->color.registers[2] = ParseExpression( src );
			pd->stageColorExplicit[( int )( ss - pd->parseStages )] = true;		// WP-E1
			continue;
		}
		// WP-E1: "alpha" only touches channel 3, so it does not make the stage's colour explicit
		if( !token.Icmp( "alpha" ) )
		{
			ss->color.registers[3] = ParseExpression( src );
			continue;
		}
		if( !token.Icmp( "rgb" ) )
		{
			ss->color.registers[0] = ss->color.registers[1] =
										 ss->color.registers[2] = ParseExpression( src );
			pd->stageColorExplicit[( int )( ss - pd->parseStages )] = true;		// WP-E1
			continue;
		}
		if( !token.Icmp( "rgba" ) )
		{
			ss->color.registers[0] = ss->color.registers[1] =
										 ss->color.registers[2] = ss->color.registers[3] = ParseExpression( src );
			pd->stageColorExplicit[( int )( ss - pd->parseStages )] = true;		// WP-E1
			continue;
		}

		if( !token.Icmp( "if" ) )
		{
			ss->conditionRegister = ParseExpression( src );
			continue;
		}

		if( !token.Icmp( "program" ) )
		{
			if( src.ReadTokenOnLine( &token ) )
			{
				if( !token.Icmp( "refract" ) )
				{
					isRefractProgram = true;
				}
				else
				{
					ClassifyHeatHazeProgram( token, isHeatHazeSimple, isHeatHazeMask, isHeatHazeVertex, isOtherProgram );
					vertexProgName = token;
					fragmentProgName = token;
				}
			}
			continue;
		}
		if( !token.Icmp( "fragmentProgram" ) )
		{
			if( src.ReadTokenOnLine( &token ) )
			{
				ClassifyHeatHazeProgram( token, isHeatHazeSimple, isHeatHazeMask, isHeatHazeVertex, isOtherProgram );
				fragmentProgName = token;
			}
			continue;
		}
		if( !token.Icmp( "vertexProgram" ) )
		{
			if( src.ReadTokenOnLine( &token ) )
			{
				ClassifyHeatHazeProgram( token, isHeatHazeSimple, isHeatHazeMask, isHeatHazeVertex, isOtherProgram );
				vertexProgName = token;
			}
			continue;
		}

		if( !token.Icmp( "vertexParm2" ) )
		{
			ParseVertexParm2( src, &newStage );
			continue;
		}

		if( !token.Icmp( "vertexParm" ) )
		{
			ParseVertexParm( src, &newStage );
			continue;
		}

		if( !token.Icmp( "fragmentMap" ) )
		{
			stageUsesFrost |= ParseFragmentMap( src, &newStage );
			continue;
		}

		// SP Begin
		if( !token.Icmp( "stencil" ) )
		{
			ParseStencil( src, &stencilStage );
			ss->stencilStage = ( stencilStage_t* )Mem_Alloc( sizeof( stencilStage_t ), TAG_MATERIAL );
			*ss->stencilStage = stencilStage;
			continue;
		}
		// SP End


		common->Warning( "unknown token '%s' in material '%s'", token.c_str(), GetName() );
		SetMaterialFlag( MF_DEFAULTED );
		return;
	}


	// if we are using newStage, allocate a copy of it
	if( isRefractProgram )
	{
		pd->heatHazeDisqualified = true;
		if( refractStageIndex >= 0 )
		{
			common->Warning( "material '%s': duplicate 'program refract' stage ignored", GetName() );
			if( ss->stencilStage != NULL )
			{
				Mem_Free( ss->stencilStage );
				ss->stencilStage = NULL;
			}
			if( ts->cinematic != NULL )
			{
#if !defined( DMAP )
				delete ts->cinematic;
#endif
				ts->cinematic = NULL;
			}
			memset( ss, 0, sizeof( *ss ) );
			if( numStages < MAX_SHADER_STAGES )
			{
				pd->stageColorExplicit[numStages] = false;
			}
			return;
		}
		for( int p = 0; p < 4; p++ )
		{
			for( int k = 0; k < 4; k++ )
			{
				if( newStage.vertexParms[p][k] < 0 )
				{
					newStage.vertexParms[p][k] = GetExpressionConstant( s_refractDefaults[p][k] );
				}
			}
		}
		newStage.numVertexParms = Max( newStage.numVertexParms, 4 );
		newStage.vertexProgram = -1;
		newStage.fragmentProgram = -1;
		newStage.glslProgram = -1;
		newStage.glslProgramSkinned = -1;

		refractStageIndex = ( short )numStages;
		SetMaterialFlag( MF_REFRACT );
		SetMaterialFlag( MF_NOSHADOWS );
		if( ts->dynamic == DI_MIRROR_RENDER )
		{
			refractHasMirror = true;
			refractMirrorWidth = ( short )Max( 16, ts->width );
			refractMirrorHeight = ( short )Max( 16, ts->height );
			ts->dynamic = DI_STATIC;
			ts->texgen = TG_EXPLICIT;
			ts->width = 0;
			ts->height = 0;
		}
		const int fReg = newStage.vertexParms[1][3];
		const bool dynamicOrPosFrost = ( fReg < EXP_REG_NUM_PREDEFINED )
									   || ( fReg < MAX_EXPRESSION_REGISTERS && ( pd->registerIsTemporary[fReg] || pd->shaderRegisters[fReg] > 0.0f ) );
		if( stageUsesFrost || dynamicOrPosFrost )
		{
			refractUsesFrost = true;
		}
		ss->newStage = ( newShaderStage_t* )Mem_Alloc( sizeof( newStage ), TAG_MATERIAL );
		*( ss->newStage ) = newStage;
	}
	else if( !vertexProgName.IsEmpty() || !fragmentProgName.IsEmpty() )
	{
		const int origScrollU = newStage.vertexParms[0][0];
		const int origScrollV = newStage.vertexParms[0][1];
		const int origMagReg = newStage.vertexParms[1][0];
		for( int p = 0; p < newStage.numVertexParms; p++ )
		{
			for( int k = 0; k < 4; k++ )
			{
				if( newStage.vertexParms[p][k] < 0 )
				{
					newStage.vertexParms[p][k] = 0;
				}
			}
		}

		const bool isGlassStageCandidate = ( GetSurfaceType() == SURFTYPE_GLASS ) || ( idStr::FindText( GetName(), "glass", false ) != -1 );
		const bool hasNoMask = ( MAX_FRAGMENT_IMAGES > 2 && newStage.fragmentProgramImages[2] == NULL );
		const bool deferHeatHaze = ( ( ( isHeatHazeSimple || isHeatHazeMask ) && !isHeatHazeVertex && hasNoMask )
									 || ( ( isHeatHazeSimple || isHeatHazeMask || isHeatHazeVertex ) && isGlassStageCandidate ) )
								   && !isOtherProgram
								   && ss->lighting == SL_AMBIENT && !ss->hasAlphaTest && ss->stencilStage == NULL;
		if( deferHeatHaze && !pd->heatHazeDisqualified && pd->heatHazeCandidateStage < 0 && refractStageIndex < 0 )
		{
			// Defer heatHaze -> refract decision until idMaterial::Parse finishes parsing all top-level keywords
			// and stage sorting, avoiding eager FindShader loads and supporting clean !R_UseHiZ()/r_refract 0 fallback.
			pd->heatHazeCandidateStage = numStages;
			pd->heatHazeOrigScrollU = origScrollU;
			pd->heatHazeOrigScrollV = origScrollV;
			pd->heatHazeOrigMagReg = origMagReg;
			pd->heatHazeStageUsesFrost = stageUsesFrost;
			pd->heatHazeWasVertex = isHeatHazeVertex;
			idStr::Copynz( pd->heatHazeVertProg, vertexProgName.c_str(), sizeof( pd->heatHazeVertProg ) );
			idStr::Copynz( pd->heatHazeFragProg, fragmentProgName.c_str(), sizeof( pd->heatHazeFragProg ) );
			newStage.vertexProgram = -1;
			newStage.fragmentProgram = -1;
			newStage.glslProgram = -1;
			newStage.glslProgramSkinned = -1;
		}
		else
		{
			if( isHeatHazeSimple || isHeatHazeMask || isHeatHazeVertex )
			{
				pd->heatHazeDisqualified = true;
			}
#if !defined( DMAP )
			const char* usePushConstants = renderProgManager.layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_INGAME].pcEnabled ? "1" : "0";
			const char* usePushConstantsSkinned = renderProgManager.layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_INGAME_SKINNED].pcEnabled ? "1" : "0";
			CompileLegacyPostProgram( GetName(), vertexProgName.c_str(), fragmentProgName.c_str(), usePushConstants, usePushConstantsSkinned, newStage );
#endif
		}
		ss->newStage = ( newShaderStage_t* )Mem_Alloc( sizeof( newStage ), TAG_MATERIAL );
		*( ss->newStage ) = newStage;
	}

	// successfully parsed a stage
	numStages++;

	// select a compressed depth based on what the stage is
	if( td == TD_DEFAULT )
	{
		switch( ss->lighting )
		{
			case SL_BUMP:
				td = TD_BUMP;
				break;
			case SL_DIFFUSE:
				td = TD_DIFFUSE;
				break;
			case SL_SPECULAR:
				if( idStr::FindText( imageName, "_rmaod", false ) != -1 )
				{
					td = TD_SPECULAR_PBR_RMAOD;
				}
				else if( stageExplicitRmao || idStr::FindText( imageName, "_rmao", false ) != -1 )
				{
					td = TD_SPECULAR_PBR_RMAO;
				}
				else
				{
					td = TD_SPECULAR;
				}
				break;
			default:
				break;
		}
	}

	// ---- WP-BC7-SLOTS ( Stage 2 ): a lit diffuse stage of a diffuseSlot material keeps its linear .a mask in 4-channel
	// BC7 under its own usage. alphaTest stages never do ( TD_COVERAGE owns their cutout and Parse rejects the slot when any
	// stage carries alphaTest ); preScanDiffuseSlot handles post-stage `diffuseSlot` lines on first load, and Parse keeps
	// the post-parse fixup for rejection edge cases ----
	if( td == TD_DIFFUSE && ( diffuseSlotMode != DIFFUSE_SLOT_NONE || pd->preScanDiffuseSlot ) && !ss->hasAlphaTest )
	{
		td = TD_DIFFUSE_SLOT;
	}
	// ---- END WP-BC7-SLOTS ----

	// create a new coverage stage on the fly - copy all data from the current stage
	if( ( td == TD_DIFFUSE ) && ss->hasAlphaTest )
	{
		// create new coverage stage
		shaderStage_t* newCoverageStage = &pd->parseStages[numStages];
		numStages++;

		// copy it
		*newCoverageStage = *ss;
		newCoverageStage->newStage = NULL;
		newCoverageStage->stencilStage = NULL;
		newCoverageStage->texture.cinematic = NULL;

		// toggle alphatest off for the current stage so it doesn't get called during the depth fill pass
		ss->hasAlphaTest = false;

		// toggle alpha test on for the coverage stage
		newCoverageStage->hasAlphaTest = true;
		newCoverageStage->lighting = SL_COVERAGE;
		textureStage_t* coverageTS = &newCoverageStage->texture;

		// now load the image with all the parms we parsed for the coverage stage
		if( imageName[0] )
		{
			// ---- MS ( M3 ) ----
			byte coverageThreshold = 0;
			const int alphaReg = newCoverageStage->alphaTestRegister;
			if( alphaReg >= EXP_REG_NUM_PREDEFINED && alphaReg < numRegisters && !pd->registerIsTemporary[ alphaReg ] )
			{
				const float threshVal = pd->shaderRegisters[ alphaReg ];
				if( threshVal > 0.0f )
				{
					coverageThreshold = ( byte )idMath::ClampInt( 1, 255, idMath::Ftoi( threshVal * 255.0f + 0.5f ) );
				}
			}
			coverageTS->image = globalImages->ImageFromFile( imageName, tf, trp, TD_COVERAGE, cubeMap, cubeMapSize, coverageThreshold );
			// ---- END MS ----
			if( !coverageTS->image )
			{
				coverageTS->image = globalImages->defaultImage;
			}
		}
		else if( !coverageTS->cinematic && !coverageTS->dynamic && !ss->newStage )
		{
			common->Warning( "material '%s' had stage with no image", GetName() );
			coverageTS->image = globalImages->defaultImage;
		}
	}

	// now load the image with all the parms we parsed
	if( imageName[0] )
	{
		ts->image = globalImages->ImageFromFile( imageName, tf, trp, td, cubeMap, cubeMapSize );
		if( !ts->image )
		{
			ts->image = globalImages->defaultImage;
		}
	}
	else if( ts->texgen == TG_REFLECT_CUBE2 )
	{
		ts->image = globalImages->whiteImage;
	}
	else if( !ts->cinematic && !ts->dynamic && !ss->newStage )
	{
		common->Warning( "material '%s' had stage with no image", GetName() );
		ts->image = globalImages->defaultImage;
	}
}

/*
===============
idMaterial::ParseDeform
===============
*/
void idMaterial::ParseDeform( idLexer& src )
{
	idToken token;

	if( !src.ExpectAnyToken( &token ) )
	{
		return;
	}

	if( !token.Icmp( "sprite" ) )
	{
		deform = DFRM_SPRITE;
		cullType = CT_TWO_SIDED;
		SetMaterialFlag( MF_NOSHADOWS );
		return;
	}
	if( !token.Icmp( "tube" ) )
	{
		deform = DFRM_TUBE;
		cullType = CT_TWO_SIDED;
		SetMaterialFlag( MF_NOSHADOWS );
		return;
	}
	if( !token.Icmp( "flare" ) )
	{
		deform = DFRM_FLARE;
		cullType = CT_TWO_SIDED;
		deformRegisters[0] = ParseExpression( src );
		SetMaterialFlag( MF_NOSHADOWS );
		return;
	}
	if( !token.Icmp( "expand" ) )
	{
		deform = DFRM_EXPAND;
		deformRegisters[0] = ParseExpression( src );
		return;
	}
	if( !token.Icmp( "move" ) )
	{
		deform = DFRM_MOVE;
		deformRegisters[0] = ParseExpression( src );
		return;
	}
	if( !token.Icmp( "turbulent" ) )
	{
		deform = DFRM_TURB;

		if( !src.ExpectAnyToken( &token ) )
		{
			src.Warning( "deform particle missing particle name" );
			SetMaterialFlag( MF_DEFAULTED );
			return;
		}
		deformDecl = declManager->FindType( DECL_TABLE, token.c_str(), true );

		deformRegisters[0] = ParseExpression( src );
		deformRegisters[1] = ParseExpression( src );
		deformRegisters[2] = ParseExpression( src );
		return;
	}
	if( !token.Icmp( "eyeBall" ) )
	{
		deform = DFRM_EYEBALL;
		return;
	}
	if( !token.Icmp( "particle" ) )
	{
		deform = DFRM_PARTICLE;
		if( !src.ExpectAnyToken( &token ) )
		{
			src.Warning( "deform particle missing particle name" );
			SetMaterialFlag( MF_DEFAULTED );
			return;
		}
		deformDecl = declManager->FindType( DECL_PARTICLE, token.c_str(), true );
		return;
	}
	if( !token.Icmp( "particle2" ) )
	{
		deform = DFRM_PARTICLE2;
		if( !src.ExpectAnyToken( &token ) )
		{
			src.Warning( "deform particle missing particle name" );
			SetMaterialFlag( MF_DEFAULTED );
			return;
		}
		deformDecl = declManager->FindType( DECL_PARTICLE, token.c_str(), true );
		return;
	}
	src.Warning( "Bad deform type '%s'", token.c_str() );
	SetMaterialFlag( MF_DEFAULTED );
}


/*
==============
idMaterial::AddImplicitStages

If a material has diffuse or specular stages without any
bump stage, add an implicit _flat bumpmap stage.

If a material has a bump stage but no diffuse or specular
stage, add a _white diffuse stage.

It is valid to have either a diffuse or specular without the other.

It is valid to have a reflection map and a bump map for bumpy reflection
==============
*/
void idMaterial::AddImplicitStages( const textureRepeat_t trpDefault /* = TR_REPEAT  */ )
{
	char	buffer[1024];
	idLexer		newSrc;
	bool hasDiffuse = false;
	bool hasSpecular = false;
	bool hasBump = false;
	bool hasReflection = false;

	for( int i = 0 ; i < numStages ; i++ )
	{
		if( pd->parseStages[i].lighting == SL_BUMP )
		{
			hasBump = true;
		}
		if( pd->parseStages[i].lighting == SL_DIFFUSE )
		{
			hasDiffuse = true;
		}
		if( pd->parseStages[i].lighting == SL_SPECULAR )
		{
			hasSpecular = true;
		}
		if( pd->parseStages[i].texture.texgen == TG_REFLECT_CUBE || pd->parseStages[i].texture.texgen == TG_REFLECT_CUBE2 )
		{
			hasReflection = true;
		}
	}

	// if it doesn't have an interaction at all, don't add anything
	if( !hasBump && !hasDiffuse && !hasSpecular )
	{
		return;
	}

	if( numStages == MAX_SHADER_STAGES )
	{
		return;
	}

	if( !hasBump )
	{
		idStr::snPrintf( buffer, sizeof( buffer ), "blend bumpmap\nmap _flat\n}\n" );
		newSrc.LoadMemory( buffer, strlen( buffer ), "bumpmap" );
		newSrc.SetFlags( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );
		ParseStage( newSrc, trpDefault );
		newSrc.FreeSource();
	}

	if( !hasDiffuse && !hasSpecular && !hasReflection )
	{
		idStr::snPrintf( buffer, sizeof( buffer ), "blend diffusemap\nmap _white\n}\n" );
		newSrc.LoadMemory( buffer, strlen( buffer ), "diffusemap" );
		newSrc.SetFlags( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );
		ParseStage( newSrc, trpDefault );
		newSrc.FreeSource();
	}

}

/*
===============
idMaterial::SortInteractionStages

The renderer expects bump, then diffuse, then specular
There can be multiple bump maps, followed by additional
diffuse and specular stages, which allows cross-faded bump mapping.

Ambient stages can be interspersed anywhere, but they are
ignored during interactions, and all the interaction
stages are ignored during ambient drawing.
===============
*/
void idMaterial::SortInteractionStages()
{
	int		j;

	for( int i = 0 ; i < numStages ; i = j )
	{
		// find the next bump map
		for( j = i + 1 ; j < numStages ; j++ )
		{
			if( pd->parseStages[j].lighting == SL_BUMP )
			{
				// if the very first stage wasn't a bumpmap,
				// this bumpmap is part of the first group
				if( pd->parseStages[i].lighting != SL_BUMP )
				{
					continue;
				}
				break;
			}
		}

		// bubble sort everything bump / diffuse / specular
		for( int l = 1 ; l < j - i ; l++ )
		{
			for( int k = i ; k < j - l ; k++ )
			{
				if( pd->parseStages[k].lighting > pd->parseStages[k + 1].lighting )
				{
					shaderStage_t	temp;

					temp = pd->parseStages[k];
					pd->parseStages[k] = pd->parseStages[k + 1];
					pd->parseStages[k + 1] = temp;

					const bool tempExplicit = pd->stageColorExplicit[k];
					pd->stageColorExplicit[k] = pd->stageColorExplicit[k + 1];
					pd->stageColorExplicit[k + 1] = tempExplicit;

					if( refractStageIndex == k )
					{
						refractStageIndex = ( short )( k + 1 );
					}
					else if( refractStageIndex == k + 1 )
					{
						refractStageIndex = ( short )k;
					}

					if( pd->heatHazeCandidateStage == k )
					{
						pd->heatHazeCandidateStage = k + 1;
					}
					else if( pd->heatHazeCandidateStage == k + 1 )
					{
						pd->heatHazeCandidateStage = k;
					}
				}
			}
		}
	}
}

// ---- WP-SLOT & WP-J16 ( Wave 4A ): line-scoped optional float parser & clean remainder drain ----
static void DrainMaterialLine( idLexer& src )
{
	idToken tok;
	while( src.ReadTokenOnLine( &tok ) )
	{
		if( tok == "{" || tok == "}" )
		{
			src.UnreadToken( &tok );
			break;
		}
	}
}

static bool ReadOptionalClampedFloatOnLine( idLexer& src, const char* matName, const char* keyName, const char* parmName, float minVal, float maxVal, float& outVal )
{
	idToken tok;
	if( !src.ReadTokenOnLine( &tok ) )
	{
		return false;
	}
	float sign = 1.0f;
	if( tok.type == TT_PUNCTUATION && ( tok == "-" || tok == "+" ) )
	{
		const idStr signTok = tok;
		sign = ( tok == "-" ) ? -1.0f : 1.0f;
		if( !src.ReadTokenOnLine( &tok ) )
		{
			common->Warning( "material '%s': trailing '%s' in %s %s", matName, signTok.c_str(), keyName, parmName );
			return false;
		}
		if( tok.type != TT_NUMBER )
		{
			common->Warning( "material '%s': unexpected '%s %s' in %s %s", matName, signTok.c_str(), tok.c_str(), keyName, parmName );
			src.UnreadToken( &tok );
			return false;
		}
	}
	else if( tok.type != TT_NUMBER )
	{
		src.UnreadToken( &tok );
		return false;
	}
	const float val = sign * tok.GetFloatValue();
	float clamped = minVal;
	if( val == val )
	{
		clamped = idMath::ClampFloat( minVal, maxVal, val );
	}
	if( !( val >= minVal && val <= maxVal ) )
	{
		common->Warning( "material '%s': %s %s %g clamped to %g .. %g", matName, keyName, parmName, val, minVal, maxVal );
	}
	outVal = clamped;
	return true;
}
// ---- END WP-SLOT & WP-J16 ----

// ---- WP-BC7-SLOTS ( Stage 2 ): .mtr colours are authored in sRGB ( like a colour picker's 0 .. 1 ) and turned into the
// linear RGB the shaders blend with once, here, at parse time: the exact sRGB EOTF on [0, 1] ----
static float R_MaterialColorSRGBToLinear( float c )
{
	c = idMath::ClampFloat( 0.0f, 1.0f, c );
	return ( c <= 0.04045f ) ? ( c * ( 1.0f / 12.92f ) ) : idMath::Pow( ( c + 0.055f ) * ( 1.0f / 1.055f ), 2.4f );
}

// the mandatory sRGB "r g b" of diffuseSlot tint / wear and specSlot sheen, as linear RGB; false ( nothing written ) when
// one is missing or not a number
static bool ReadMaterialColorSRGBOnLine( idLexer& src, const char* matName, const char* keyName, idVec3& outLinear )
{
	float rgb[3] = { 0.0f, 0.0f, 0.0f };
	const char* names[3] = { "r", "g", "b" };
	for( int k = 0; k < 3; k++ )
	{
		if( !ReadOptionalClampedFloatOnLine( src, matName, keyName, names[k], 0.0f, 1.0f, rgb[k] ) )
		{
			return false;
		}
	}
	outLinear.Set( R_MaterialColorSRGBToLinear( rgb[0] ), R_MaterialColorSRGBToLinear( rgb[1] ), R_MaterialColorSRGBToLinear( rgb[2] ) );
	return true;
}

// a keyword line read in full: anything left on it ( a misspelt parm, a word where a number goes ) is reported and dropped,
// so it never reads as the next keyword
static void DrainMaterialLineWarnTrailing( idLexer& src, const char* matName, const char* keyName )
{
	idToken tok;
	if( !src.ReadTokenOnLine( &tok ) )
	{
		return;
	}
	if( tok == "{" || tok == "}" )
	{
		src.UnreadToken( &tok );
		return;
	}
	common->Warning( "material '%s': unexpected '%s' after %s; rest of line ignored", matName, tok.c_str(), keyName );
	DrainMaterialLine( src );
}

// 12-bit unsigned quantisation of a 0 .. 1 value, for the exact-in-float pairs of rpDiffuseSlotParms.w / rpSpecGParms.xy
static uint32 R_MaterialSlotQuant12( float v, float maxQ )
{
	return ( uint32 )idMath::Ftoi( idMath::ClampFloat( 0.0f, 1.0f, v ) * maxQ + 0.5f );
}
// ---- END WP-BC7-SLOTS ----

// ---- WP-SPRITE-FX ( Stage 4 ): material decl parsing for fxSprite / fxBottom / fxTop / fxBlend ----
static fxVolumeSpec_t* R_EnsureFxVolumeSpec( fxVolumeSpec_t*& spec )
{
	if( spec == NULL )
	{
		spec = ( fxVolumeSpec_t* )Mem_Alloc( sizeof( fxVolumeSpec_t ), TAG_MATERIAL );
		R_InitDefaultFxVolumeSpec( *spec );
	}
	return spec;
}

static bool R_ParseFxSpriteLine( idLexer& src, const char* matName, fxVolumeSpec_t& spec )
{
	idToken tok;
	if( !src.ReadTokenOnLine( &tok ) )
	{
		common->Warning( "material '%s': 'fxSprite' missing image path; ignored", matName );
		return false;
	}
	if( tok == "{" || tok == "}" )
	{
		src.UnreadToken( &tok );
		common->Warning( "material '%s': 'fxSprite' missing image path; ignored", matName );
		return false;
	}
	src.UnreadToken( &tok );
	const idStr imgName = R_ParsePastImageProgram( src );
	spec.spriteImage = globalImages->ImageFromFile( imgName.c_str(), TF_DEFAULT, TR_CLAMP, TD_DIFFUSE_SLOT );

	bool hasExplicitFrames = false;
	while( src.ReadTokenOnLine( &tok ) )
	{
		if( tok == "{" || tok == "}" )
		{
			src.UnreadToken( &tok );
			break;
		}
		if( !tok.Icmp( "cols" ) )
		{
			float v = ( float )spec.cols;
			if( ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "cols", 1.0f, 64.0f, v ) )
			{
				spec.cols = idMath::ClampInt( 1, 64, idMath::Ftoi( v + 0.5f ) );
			}
		}
		else if( !tok.Icmp( "rows" ) )
		{
			float v = ( float )spec.rows;
			if( ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "rows", 1.0f, 64.0f, v ) )
			{
				spec.rows = idMath::ClampInt( 1, 64, idMath::Ftoi( v + 0.5f ) );
			}
		}
		else if( !tok.Icmp( "frames" ) )
		{
			float v = ( float )spec.frameCount;
			if( ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "frames", 1.0f, 4096.0f, v ) )
			{
				spec.frameCount = Max( 1, idMath::Ftoi( v + 0.5f ) );
				hasExplicitFrames = true;
			}
		}
		else if( !tok.Icmp( "fps" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "fps", -240.0f, 240.0f, spec.fps );
		}
		else if( !tok.Icmp( "phase" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "phase", -4096.0f, 4096.0f, spec.phase );
		}
		else if( !tok.Icmp( "mode" ) )
		{
			idToken modeTok;
			if( !src.ReadTokenOnLine( &modeTok ) )
			{
				common->Warning( "material '%s': fxSprite 'mode' missing argument", matName );
			}
			else if( !modeTok.Icmp( "loop" ) )
			{
				spec.playMode = FX_PLAY_LOOP;
			}
			else if( !modeTok.Icmp( "pingpong" ) )
			{
				spec.playMode = FX_PLAY_PINGPONG;
			}
			else if( !modeTok.Icmp( "once" ) )
			{
				spec.playMode = FX_PLAY_ONCE;
			}
			else if( !modeTok.Icmp( "shaderParm" ) )
			{
				spec.playMode = FX_PLAY_SHADERVAR;
			}
			else
			{
				common->Warning( "material '%s': unknown fxSprite mode '%s'", matName, modeTok.c_str() );
			}
		}
		else if( !tok.Icmp( "parm" ) )
		{
			float v = ( float )spec.scrubParm;
			if( ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "parm", 0.0f, 7.0f, v ) )
			{
				spec.scrubParm = idMath::ClampInt( 0, 7, idMath::Ftoi( v + 0.5f ) );
			}
		}
		else if( !tok.Icmp( "crossfade" ) )
		{
			float v = spec.crossFade ? 1.0f : 0.0f;
			if( ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "crossfade", 0.0f, 1.0f, v ) )
			{
				spec.crossFade = ( v >= 0.5f );
			}
			else
			{
				spec.crossFade = true;
			}
		}
		else if( !tok.Icmp( "size" ) || !tok.Icmp( "spriteSize" ) )
		{
			float sx = spec.spriteSize.x, sy = spec.spriteSize.y;
			if( ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "size x", 0.01f, 64.0f, sx )
					&& ReadOptionalClampedFloatOnLine( src, matName, "fxSprite", "size y", 0.01f, 64.0f, sy ) )
			{
				spec.spriteSize.Set( sx, sy );
			}
		}
		else
		{
			common->Warning( "material '%s': unknown fxSprite option '%s'; ignored", matName, tok.c_str() );
		}
	}

	const int maxFrames = spec.cols * spec.rows;
	spec.frameCount = hasExplicitFrames ? idMath::ClampInt( 1, maxFrames, spec.frameCount ) : maxFrames;
	return true;
}

static bool R_ParseFxLayerLine( idLexer& src, const char* matName, const char* keyName, fxLayerSpec_t& layer )
{
	idToken tok;
	if( !src.ReadTokenOnLine( &tok ) )
	{
		common->Warning( "material '%s': '%s' missing type (none | grade | heatHaze | refraction); ignored", matName, keyName );
		return false;
	}
	if( tok == "{" || tok == "}" )
	{
		src.UnreadToken( &tok );
		common->Warning( "material '%s': '%s' missing type; ignored", matName, keyName );
		return false;
	}

	fxLayerType_t parsedType = FX_LAYER_NONE;
	if( !tok.Icmp( "none" ) )
	{
		parsedType = FX_LAYER_NONE;
	}
	else if( !tok.Icmp( "grade" ) )
	{
		parsedType = FX_LAYER_GRADE;
	}
	else if( !tok.Icmp( "heatHaze" ) )
	{
		parsedType = FX_LAYER_HEATHAZE;
	}
	else if( !tok.Icmp( "refraction" ) )
	{
		parsedType = FX_LAYER_REFRACTION;
	}
	else
	{
		common->Warning( "material '%s': unknown %s type '%s'; ignored", matName, keyName, tok.c_str() );
		DrainMaterialLine( src );
		return false;
	}

	R_InitDefaultFxLayerSpec( layer );
	layer.type = parsedType;
	idStr mapName;

	while( src.ReadTokenOnLine( &tok ) )
	{
		if( tok == "{" || tok == "}" )
		{
			src.UnreadToken( &tok );
			break;
		}
		if( !tok.Icmp( "map" ) )
		{
			idToken pathTok;
			if( !src.ReadTokenOnLine( &pathTok ) || pathTok == "{" || pathTok == "}" )
			{
				if( pathTok == "{" || pathTok == "}" )
				{
					src.UnreadToken( &pathTok );
				}
				common->Warning( "material '%s': %s 'map' missing image path", matName, keyName );
			}
			else
			{
				src.UnreadToken( &pathTok );
				mapName = R_ParsePastImageProgram( src );
			}
		}
		else if( !tok.Icmp( "feed" ) )
		{
			idToken feedTok;
			if( !src.ReadTokenOnLine( &feedTok ) )
			{
				common->Warning( "material '%s': %s 'feed' missing channel", matName, keyName );
			}
			else if( !feedTok.Icmp( "rgba" ) )
			{
				layer.feed = FX_FEED_RGBA;
			}
			else if( !feedTok.Icmp( "basecolor" ) || !feedTok.Icmp( "basecolor_rgb" ) )
			{
				layer.feed = FX_FEED_BASECOLOR_RGB;
			}
			else if( !feedTok.Icmp( "basecolor_a" ) )
			{
				layer.feed = FX_FEED_BASECOLOR_A;
			}
			else if( !feedTok.Icmp( "normal" ) )
			{
				layer.feed = FX_FEED_NORMAL;
			}
			else if( !feedTok.Icmp( "roughness" ) )
			{
				layer.feed = FX_FEED_ROUGHNESS;
			}
			else if( !feedTok.Icmp( "metallic" ) )
			{
				layer.feed = FX_FEED_METALLIC;
			}
			else if( !feedTok.Icmp( "ao" ) )
			{
				layer.feed = FX_FEED_AO;
			}
			else if( !feedTok.Icmp( "slot_a" ) )
			{
				layer.feed = FX_FEED_SLOT_A;
			}
			else if( !feedTok.Icmp( "emissive" ) )
			{
				layer.feed = FX_FEED_EMISSIVE;
			}
			else
			{
				common->Warning( "material '%s': unknown %s feed '%s'", matName, keyName, feedTok.c_str() );
			}
		}
		else if( !tok.Icmp( "size" ) || !tok.Icmp( "spriteSize" ) )
		{
			float sx = layer.size.x, sy = layer.size.y;
			if( ReadOptionalClampedFloatOnLine( src, matName, keyName, "size x", 0.01f, 64.0f, sx )
					&& ReadOptionalClampedFloatOnLine( src, matName, keyName, "size y", 0.01f, 64.0f, sy ) )
			{
				layer.size.Set( sx, sy );
			}
		}
		else if( !tok.Icmp( "scroll" ) )
		{
			float su = layer.scroll.x, sv = layer.scroll.y;
			if( ReadOptionalClampedFloatOnLine( src, matName, keyName, "scroll u", -64.0f, 64.0f, su )
					&& ReadOptionalClampedFloatOnLine( src, matName, keyName, "scroll v", -64.0f, 64.0f, sv ) )
			{
				layer.scroll.Set( su, sv );
			}
		}
		else if( !tok.Icmp( "distort" ) )
		{
			if( ReadOptionalClampedFloatOnLine( src, matName, keyName, "distort strength", -16.0f, 16.0f, layer.distortStrength ) )
			{
				ReadOptionalClampedFloatOnLine( src, matName, keyName, "distort freq", 0.01f, 64.0f, layer.distortFreq );
			}
		}
		else if( !tok.Icmp( "exposure" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, keyName, "exposure", -8.0f, 8.0f, layer.exposure );
		}
		else if( !tok.Icmp( "contrast" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, keyName, "contrast", 0.0f, 4.0f, layer.contrast );
		}
		else if( !tok.Icmp( "saturation" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, keyName, "saturation", 0.0f, 4.0f, layer.saturation );
		}
		else if( !tok.Icmp( "hue" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, keyName, "hue", -360.0f, 360.0f, layer.hue );
		}
		else if( !tok.Icmp( "curves" ) )
		{
			float lift = layer.curve.x, gamma = layer.curve.y, gain = layer.curve.z;
			if( ReadOptionalClampedFloatOnLine( src, matName, keyName, "curves lift", -1.0f, 1.0f, lift )
					&& ReadOptionalClampedFloatOnLine( src, matName, keyName, "curves gamma", 0.1f, 4.0f, gamma )
					&& ReadOptionalClampedFloatOnLine( src, matName, keyName, "curves gain", 0.0f, 4.0f, gain ) )
			{
				layer.curve.Set( lift, gamma, gain );
			}
		}
		else
		{
			common->Warning( "material '%s': unknown %s option '%s'; ignored", matName, keyName, tok.c_str() );
		}
	}

	if( !mapName.IsEmpty() )
	{
		textureUsage_t usage = TD_DIFFUSE_SLOT;
		switch( layer.feed )
		{
			case FX_FEED_NORMAL:
				usage = TD_BUMP;
				break;
			case FX_FEED_ROUGHNESS:
			case FX_FEED_METALLIC:
			case FX_FEED_AO:
				usage = TD_SPECULAR_PBR_RMAO;
				break;
			case FX_FEED_SLOT_A:
				usage = TD_SPECULAR_PBR_RMAOD;
				break;
			case FX_FEED_BASECOLOR_RGB:
				usage = TD_DIFFUSE;
				break;
			case FX_FEED_BASECOLOR_A:
			case FX_FEED_RGBA:
			case FX_FEED_EMISSIVE:
			default:
				usage = TD_DIFFUSE_SLOT;
				break;
		}
		layer.image = globalImages->ImageFromFile( mapName.c_str(), TF_DEFAULT, TR_REPEAT, usage );
	}
	return true;
}

static bool R_ParseFxBlendLine( idLexer& src, const char* matName, fxVolumeSpec_t& spec )
{
	idToken tok;
	if( !src.ReadTokenOnLine( &tok ) )
	{
		common->Warning( "material '%s': 'fxBlend' missing mode (add | subtract | overlay | addsub); ignored", matName );
		return false;
	}
	if( tok == "{" || tok == "}" )
	{
		src.UnreadToken( &tok );
		common->Warning( "material '%s': 'fxBlend' missing mode; ignored", matName );
		return false;
	}
	if( !tok.Icmp( "add" ) )
	{
		spec.blendMode = FX_BLEND_ADD;
	}
	else if( !tok.Icmp( "subtract" ) )
	{
		spec.blendMode = FX_BLEND_SUBTRACT;
	}
	else if( !tok.Icmp( "overlay" ) )
	{
		spec.blendMode = FX_BLEND_OVERLAY;
	}
	else if( !tok.Icmp( "addsub" ) )
	{
		spec.blendMode = FX_BLEND_ADDSUB;
	}
	else
	{
		common->Warning( "material '%s': unknown fxBlend mode '%s'; ignored", matName, tok.c_str() );
		DrainMaterialLine( src );
		return false;
	}

	while( src.ReadTokenOnLine( &tok ) )
	{
		if( tok == "{" || tok == "}" )
		{
			src.UnreadToken( &tok );
			break;
		}
		if( !tok.Icmp( "opacity" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, "fxBlend", "opacity", 0.0f, 1.0f, spec.opacity );
		}
		else if( !tok.Icmp( "topWarpsBottom" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, "fxBlend", "topWarpsBottom", 0.0f, 2.0f, spec.topWarpsBottom );
		}
		else if( !tok.Icmp( "depthFeather" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, "fxBlend", "depthFeather", 0.0f, 1024.0f, spec.depthFeather );
		}
		else if( !tok.Icmp( "edgeFeather" ) )
		{
			ReadOptionalClampedFloatOnLine( src, matName, "fxBlend", "edgeFeather", 0.0f, 0.5f, spec.edgeFeather );
		}
		else if( !tok.Icmp( "billboard" ) )
		{
			float v = spec.billboard ? 1.0f : 0.0f;
			if( ReadOptionalClampedFloatOnLine( src, matName, "fxBlend", "billboard", 0.0f, 1.0f, v ) )
			{
				spec.billboard = ( v >= 0.5f );
			}
			else
			{
				spec.billboard = true;
			}
		}
		else
		{
			common->Warning( "material '%s': unknown fxBlend option '%s'; ignored", matName, tok.c_str() );
		}
	}
	return true;
}

// ---- GX6: GPU procedural fractal material declaration parser ----
static bool R_ReadStrictLiteralFloatOnLine( idLexer& src, float& outVal )
{
	idToken tok;
	if( !src.ReadTokenOnLine( &tok ) )
	{
		return false;
	}
	if( tok == "{" || tok == "}" )
	{
		src.UnreadToken( &tok );
		return false;
	}
	float sign = 1.0f;
	if( tok.type == TT_PUNCTUATION && ( tok == "-" || tok == "+" ) )
	{
		sign = ( tok == "-" ) ? -1.0f : 1.0f;
		if( !src.ReadTokenOnLine( &tok ) )
		{
			return false;
		}
		if( tok == "{" || tok == "}" )
		{
			src.UnreadToken( &tok );
			return false;
		}
	}
	if( tok.type != TT_NUMBER )
	{
		return false;
	}
	const float v = sign * tok.GetFloatValue();
	if( !( v == v ) || v > 1e9f || v < -1e9f )
	{
		return false;
	}
	outVal = v;
	return true;
}

static bool R_ReadStrictLiteralIntOnLine( idLexer& src, int& outVal )
{
	float f = 0.0f;
	if( !R_ReadStrictLiteralFloatOnLine( src, f ) )
	{
		return false;
	}
	const float r = floorf( f + 0.5f );
	if( fabsf( f - r ) > 1e-5f )
	{
		return false;
	}
	outVal = ( int )r;
	return true;
}

static int R_QuantizeQ12RoundEven( double v )
{
	const double scaled = v * 4096.0;
	const double f = floor( scaled );
	const double frac = scaled - f;
	int64 q = ( int64 )f;
	if( frac > 0.5 || ( frac == 0.5 && ( q & 1LL ) != 0 ) )
	{
		q++;
	}
	if( q < -32768LL )
	{
		q = -32768LL;
	}
	if( q > 32767LL )
	{
		q = 32767LL;
	}
	return ( int )q;
}

static void R_ParseFractalMapLine( idLexer& src, const char* matName, fractalDecl_t*& decl )
{
	if( decl != NULL )
	{
		if( decl->zero == 0 )
		{
			common->Warning( "material '%s': duplicate 'fractalMap' ignored", matName );
			decl->zero = 1;
		}
		DrainMaterialLine( src );
		return;
	}

	auto rejectLine = [&]( const char* reason )
	{
		common->Warning( "material '%s': invalid 'fractalMap' (%s); ignored", matName, reason );
		DrainMaterialLine( src );
		decl = ( fractalDecl_t* )Mem_Alloc( sizeof( fractalDecl_t ), TAG_MATERIAL );
		memset( decl, 0, sizeof( fractalDecl_t ) );
		decl->stageIndex = 0xFFFF;
		decl->zero = 1;
	};

	idToken modeTok;
	if( !src.ReadTokenOnLine( &modeTok ) || modeTok == "{" || modeTok == "}" )
	{
		if( modeTok == "{" || modeTok == "}" )
		{
			src.UnreadToken( &modeTok );
		}
		rejectLine( "missing mode (julia | mandelbrot)" );
		return;
	}

	fractalDecl_t parsed = {};
	parsed.stageIndex = 0xFFFF;
	parsed.zero = 0;

	if( !modeTok.Icmp( "julia" ) )
	{
		parsed.mode = FRACTAL_MODE_JULIA;
		float ax = 0.0f, ay = 0.0f, bx = 0.0f, by = 0.0f;
		int periodMs = 0;
		if( !R_ReadStrictLiteralFloatOnLine( src, ax ) ||
				!R_ReadStrictLiteralFloatOnLine( src, ay ) ||
				!R_ReadStrictLiteralFloatOnLine( src, bx ) ||
				!R_ReadStrictLiteralFloatOnLine( src, by ) ||
				!R_ReadStrictLiteralIntOnLine( src, periodMs ) )
		{
			rejectLine( "expected: julia Ax Ay Bx By periodMs iterations palette [centerX centerY halfSpan]" );
			return;
		}
		const int qax = R_QuantizeQ12RoundEven( ( double )ax );
		const int qay = R_QuantizeQ12RoundEven( ( double )ay );
		const int qbx = R_QuantizeQ12RoundEven( ( double )bx );
		const int qby = R_QuantizeQ12RoundEven( ( double )by );
		if( qax < -4096 || qax > 4096 || qay < -4096 || qay > 4096 ||
				qbx < -4096 || qbx > 4096 || qby < -4096 || qby > 4096 )
		{
			rejectLine( "Julia endpoints must be in [-1, 1]" );
			return;
		}
		if( periodMs != 0 && ( periodMs < 200 || periodMs > 60000 || ( periodMs % 200 ) != 0 ) )
		{
			rejectLine( "periodMs must be 0 or a multiple of 200 in [200, 60000]" );
			return;
		}
		parsed.a[0] = ( int16 )qax;
		parsed.a[1] = ( int16 )qay;
		if( periodMs == 0 )
		{
			parsed.b[0] = parsed.a[0];
			parsed.b[1] = parsed.a[1];
			parsed.periodMs = 0;
		}
		else if( qbx == qax && qby == qay )
		{
			parsed.b[0] = parsed.a[0];
			parsed.b[1] = parsed.a[1];
			parsed.periodMs = 0;
		}
		else
		{
			parsed.b[0] = ( int16 )qbx;
			parsed.b[1] = ( int16 )qby;
			parsed.periodMs = ( uint16 )periodMs;
		}
	}
	else if( !modeTok.Icmp( "mandelbrot" ) )
	{
		parsed.mode = FRACTAL_MODE_MANDELBROT;
		parsed.a[0] = 0;
		parsed.a[1] = 0;
		parsed.b[0] = 0;
		parsed.b[1] = 0;
		parsed.periodMs = 0;
	}
	else
	{
		rejectLine( "unknown mode (expected julia or mandelbrot)" );
		return;
	}

	int iterations = 0;
	if( !R_ReadStrictLiteralIntOnLine( src, iterations ) || iterations < 1 || iterations > 32 )
	{
		rejectLine( "iterations must be an integer in [1, 32]" );
		return;
	}
	parsed.iterations = ( byte )iterations;

	idToken palTok;
	if( !src.ReadTokenOnLine( &palTok ) || palTok == "{" || palTok == "}" )
	{
		if( palTok == "{" || palTok == "}" )
		{
			src.UnreadToken( &palTok );
		}
		rejectLine( "missing palette (ember | mono)" );
		return;
	}
	if( !palTok.Icmp( "ember" ) )
	{
		parsed.palette = FRACTAL_PALETTE_EMBER;
	}
	else if( !palTok.Icmp( "mono" ) )
	{
		parsed.palette = FRACTAL_PALETTE_MONO;
	}
	else
	{
		rejectLine( "unknown palette (expected ember or mono)" );
		return;
	}

	// Default complex viewport
	int qcx = ( parsed.mode == FRACTAL_MODE_MANDELBROT ) ? -2048 : 0;
	int qcy = 0;
	int qhs = 6144; // 1.5 in Q12

	idToken optTok;
	if( src.ReadTokenOnLine( &optTok ) )
	{
		if( optTok == "{" || optTok == "}" )
		{
			src.UnreadToken( &optTok );
		}
		else
		{
			src.UnreadToken( &optTok );
			float cx = 0.0f, cy = 0.0f, hs = 0.0f;
			if( !R_ReadStrictLiteralFloatOnLine( src, cx ) ||
					!R_ReadStrictLiteralFloatOnLine( src, cy ) ||
					!R_ReadStrictLiteralFloatOnLine( src, hs ) )
			{
				rejectLine( "optional view triple requires centerX centerY halfSpan" );
				return;
			}
			qcx = R_QuantizeQ12RoundEven( ( double )cx );
			qcy = R_QuantizeQ12RoundEven( ( double )cy );
			qhs = R_QuantizeQ12RoundEven( ( double )hs );
			if( qcx < -8192 || qcx > 8192 || qcy < -8192 || qcy > 8192 )
			{
				rejectLine( "center components must be in [-2, 2]" );
				return;
			}
			if( qhs < 16 || qhs > 8192 )
			{
				rejectLine( "halfSpan must quantize to [16, 8192] Q12 ([1/256, 2.0])" );
				return;
			}
		}
	}

	// Reject trailing tokens on the same line
	idToken extraTok;
	if( src.ReadTokenOnLine( &extraTok ) )
	{
		if( extraTok == "{" || extraTok == "}" )
		{
			src.UnreadToken( &extraTok );
		}
		else
		{
			rejectLine( "unexpected trailing token" );
			return;
		}
	}

	parsed.center[0] = ( int16 )qcx;
	parsed.center[1] = ( int16 )qcy;
	parsed.halfSpan = ( uint16 )qhs;

	decl = ( fractalDecl_t* )Mem_Alloc( sizeof( fractalDecl_t ), TAG_MATERIAL );
	*decl = parsed;
}
// ---- END GX6 ----
// ---- END WP-SPRITE-FX ----

/*
=================
idMaterial::ParseMaterial

The current text pointer is at the explicit text definition of the
Parse it into the global material variable. Later functions will optimize it.

If there is any error during parsing, defaultShader will be set.
=================
*/
void idMaterial::ParseMaterial( idLexer& src )
{
	idToken		token;
	int			s;
	char		buffer[1024];
	const char*	str;
	idLexer		newSrc;
	int			i;

	s = 0;

	numOps = 0;
	numRegisters = EXP_REG_NUM_PREDEFINED;	// leave space for the parms to be copied in
	for( i = 0 ; i < numRegisters ; i++ )
	{
		pd->registerIsTemporary[i] = true;		// they aren't constants that can be folded
	}

	numStages = 0;
	pd->registersAreConstant = true;			// until shown otherwise
	textureRepeat_t	trpDefault = TR_REPEAT;		// allow a global setting for repeat
	bool			warnedForeignKeyword = false;	// qer_* / q3map_* skips warn once per material

	while( 1 )
	{
		if( TestMaterialFlag( MF_DEFAULTED ) )  	// we have a parse error
		{
			return;
		}
		if( !src.ExpectAnyToken( &token ) )
		{
			SetMaterialFlag( MF_DEFAULTED );
			return;
		}

		// end of material definition
		if( token == "}" )
		{
			break;
		}
		else if( !token.Icmp( "qer_editorimage" ) )
		{
			src.ReadTokenOnLine( &token );
			editorImageName = token.c_str();
			src.SkipRestOfLine();
			continue;
		}
		// description
		else if( !token.Icmp( "description" ) )
		{
			src.ReadTokenOnLine( &token );
			desc = token.c_str();
			continue;
		}
		// check for the surface / content bit flags
		else if( CheckSurfaceParm( &token ) )
		{
			continue;
		}

		// polygonOffset
		else if( !token.Icmp( "polygonOffset" ) )
		{
			SetMaterialFlag( MF_POLYGONOFFSET );
			if( !src.ReadTokenOnLine( &token ) )
			{
				polygonOffset = 1;
				continue;
			}
			// explict larger (or negative) offset
			polygonOffset = token.GetFloatValue();
			continue;
		}
		// noshadow
		else if( !token.Icmp( "noShadows" ) )
		{
			SetMaterialFlag( MF_NOSHADOWS );
			continue;
		}
		// ---- TRACK K ( WP-K4 ): the opt-in to screen-space reflections, a word on its own ( plan row 322 ) ----
		else if( !token.Icmp( "ssr" ) )
		{
			SetMaterialFlag( MF_SSR );
			continue;
		}
		// ---- TRACK K end ----
		// ---- WP-PPR0 ( Wave 3C ): the opt-in to pixel-projected planar reflections ----
		else if( !token.Icmp( "ppr" ) )
		{
			SetMaterialFlag( MF_PPR );
			continue;
		}
		// ---- END WP-PPR0 ----
		// ---- GTAO ( 2026-12-03 ): a material's surfaces left out of GTAO, as receivers or as occluders; words on their own ----
		else if( !token.Icmp( "aoNoReceive" ) )
		{
			SetMaterialFlag( MF_AO_NORECEIVE );
			continue;
		}
		else if( !token.Icmp( "aoNoCast" ) )
		{
			SetMaterialFlag( MF_AO_NOCAST );
			continue;
		}
		// ---- GTAO end ----
		else if( !token.Icmp( "suppressInSubview" ) )
		{
			suppressInSubview = true;
			continue;
		}
		else if( !token.Icmp( "portalSky" ) )
		{
			portalSky = true;
			continue;
		}
		// ---- WP-J21: the bloom's gate, a material word: "glow" opens every ambient stage the rule does not shut for
		// good, "noGlow" shuts them all ( it wins over any "glow" ) ----
		else if( !token.Icmp( "glow" ) )
		{
			if( glowKey != GLOW_KEY_NOGLOW )
			{
				glowKey = GLOW_KEY_GLOW;
			}
			continue;
		}
		else if( !token.Icmp( "noGlow" ) )
		{
			glowKey = GLOW_KEY_NOGLOW;
			continue;
		}
		// ---- END WP-J21 ----
		// ---- TRACK T ( WP-T2 ) ----
		else if( !token.Icmp( "noSoftParticle" ) )
		{
			noSoftParticle = true;
			continue;
		}
		else if( !token.Icmp( "softParticle" ) )
		{
			if( src.ReadTokenOnLine( &token ) )
			{
				if( token.type == TT_NUMBER )
				{
					const float d = token.GetFloatValue();
					if( d > 0.0f )
					{
						// at least 1, the cvar's own minimum: the shader divides by the distance, so a tiny one
						// would make 1 / D overflow
						softParticleDistance = Max( d, 1.0f );
					}
					else
					{
						src.Warning( "softParticle expects a positive distance" );
					}
				}
				else if( token.type == TT_PUNCTUATION && token == "-" )
				{
					// the lexer hands the sign back as punctuation: read the number after it and drop it too, so
					// the outer loop does not warn twice more, once for the "-" and once for the digits
					src.ReadTokenOnLine( &token );
					src.Warning( "softParticle expects a positive distance" );
				}
				else
				{
					src.UnreadToken( &token );
					src.Warning( "softParticle expects a positive distance" );
				}
			}
			else
			{
				src.Warning( "softParticle expects a positive distance" );
			}
			continue;
		}
		// ---- END TRACK T ----
		// noSelfShadow
		else if( !token.Icmp( "noSelfShadow" ) )
		{
			SetMaterialFlag( MF_NOSELFSHADOW );
			continue;
		}
		// noPortalFog
		else if( !token.Icmp( "noPortalFog" ) )
		{
			SetMaterialFlag( MF_NOPORTALFOG );
			continue;
		}
		// forceShadows allows nodraw surfaces to cast shadows
		else if( !token.Icmp( "forceShadows" ) )
		{
			SetMaterialFlag( MF_FORCESHADOWS );
			continue;
		}
		// overlay / decal suppression
		else if( !token.Icmp( "noOverlays" ) )
		{
			allowOverlays = false;
			continue;
		}
		// moster blood overlay forcing for alpha tested or translucent surfaces
		else if( !token.Icmp( "forceOverlays" ) )
		{
			pd->forceOverlays = true;
			continue;
		}
		// translucent
		else if( !token.Icmp( "translucent" ) )
		{
			coverage = MC_TRANSLUCENT;
			continue;
		}
		// global zero clamp
		else if( !token.Icmp( "zeroclamp" ) )
		{
			trpDefault = TR_CLAMP_TO_ZERO;
			continue;
		}
		// global clamp
		else if( !token.Icmp( "clamp" ) )
		{
			trpDefault = TR_CLAMP;
			continue;
		}
		// global clamp
		else if( !token.Icmp( "alphazeroclamp" ) )
		{
			trpDefault = TR_CLAMP_TO_ZERO;
			continue;
		}
		// forceOpaque is used for skies-behind-windows
		else if( !token.Icmp( "forceOpaque" ) )
		{
			coverage = MC_OPAQUE;
			continue;
		}
		// twoSided
		else if( !token.Icmp( "twoSided" ) )
		{
			cullType = CT_TWO_SIDED;
		}
		// backSided
		else if( !token.Icmp( "backSided" ) )
		{
			cullType = CT_BACK_SIDED;
			// the shadow code doesn't handle this, so just disable shadows.
			// We could fix this in the future if there was a need.
			SetMaterialFlag( MF_NOSHADOWS );
		}
		// foglight
		else if( !token.Icmp( "fogLight" ) )
		{
			fogLight = true;
			continue;
		}
		// blendlight
		else if( !token.Icmp( "blendLight" ) )
		{
			blendLight = true;
			continue;
		}
		// ambientLight
		else if( !token.Icmp( "ambientLight" ) )
		{
			ambientLight = true;
			continue;
		}
		// mirror
		else if( !token.Icmp( "mirror" ) )
		{
			sort = SS_SUBVIEW;
			coverage = MC_OPAQUE;
			subViewType = SUBVIEW_MIRROR;
			continue;
		}
		// direct portal
		else if( !token.Icmp( "directPortal" ) )
		{
			sort = SS_SUBVIEW;
			coverage = MC_OPAQUE;
			subViewType = SUBVIEW_DIRECT_PORTAL;
			continue;
		}
		// noFog
		else if( !token.Icmp( "noFog" ) )
		{
			noFog = true;
			continue;
		}
		// unsmoothedTangents
		else if( !token.Icmp( "unsmoothedTangents" ) )
		{
			unsmoothedTangents = true;
			continue;
		}
		else if( !token.Icmp( "origin" ) )
		{
			SetMaterialFlag( MF_ORIGIN );
			contentFlags = CONTENTS_ORIGIN;
			continue;
		}
		// RB: mikktspace
		else if( !token.Icmp( "mikktspace" ) )
		{
			mikktspace = true;
			continue;
		}
		else if( !token.Icmp( "unlit" ) )
		{
			SetMaterialFlag( MF_UNLIT );
			continue;
		}
		// forward
		else if( !token.Icmp( "forward" ) )
		{
			SetMaterialFlag( MF_FORWARD );
			// forward [ n ]: the optional tag on the same line routes the surface by hand. The parse stores the number
			// and gives it no meaning ( this file is also in rbdmap ): the light lists' switch reads it, and counts and
			// warns about a value it does not know, so a new tag value never touches this file
			if( src.ReadTokenOnLine( &token ) )
			{
				if( token.type == TT_NUMBER )
				{
					forwardTag = ( byte )idMath::ClampInt( 0, 255, token.GetIntValue() );	// a value past a byte must not wrap onto a tag that exists
				}
				else
				{
					src.UnreadToken( &token );
				}
			}
			continue;
		}
		// ---- MS ( A2 ) ----
		else if( !token.Icmp( "anisotropy" ) )
		{
			float sign = 1.0f;
			bool haveNumber = false;
			if( src.ReadTokenOnLine( &token ) )
			{
				if( token.type == TT_PUNCTUATION && ( token == "-" || token == "+" ) )
				{
					sign = ( token == "-" ) ? -1.0f : 1.0f;
					if( src.ReadTokenOnLine( &token ) )
					{
						if( token.type == TT_NUMBER )
						{
							haveNumber = true;
						}
						else
						{
							src.UnreadToken( &token );
						}
					}
				}
				else if( token.type == TT_NUMBER )
				{
					haveNumber = true;
				}
				else
				{
					src.UnreadToken( &token );
				}
			}
			if( !haveNumber )
			{
				common->Warning( "material '%s': anisotropy expects a number in -1 .. 1", GetName() );
			}
			else
			{
				const float val = sign * token.GetFloatValue();
				float clamped = 0.0f;
				if( val == val )
				{
					clamped = idMath::ClampFloat( -1.0f, 1.0f, val );
				}
				if( !( val >= -1.0f && val <= 1.0f ) )
				{
					common->Warning( "material '%s': anisotropy %g clamped to -1 .. 1", GetName(), val );
				}
				anisotropy = clamped;
			}
			continue;
		}
		// ---- END MS ----
		// ---- WP-RETRO ( Wave 1A ): "retroreflective [weight] [falloff] [dispersion]" ( Portsmouth et al.,
		// JCGT 2026 ): the minimal retroreflective microfacet lobe, drawn when r_retroreflective is on. The three
		// parms are optional and 0 .. 1 ( the lexer splits a leading sign from its number, as for anisotropy ) ----
		else if( !token.Icmp( "retroreflective" ) )
		{
			SetMaterialFlag( MF_RETROREFLECTIVE );
			retroWeight = 1.0f;
			retroFalloff = 1.0f;
			retroDispersion = 0.0f;
			float* parms[3] = { &retroWeight, &retroFalloff, &retroDispersion };
			const char* names[3] = { "weight", "falloff", "dispersion" };
			for( int k = 0; k < 3; k++ )
			{
				if( !src.ReadTokenOnLine( &token ) )
				{
					break;
				}
				float sign = 1.0f;
				if( token.type == TT_PUNCTUATION && ( token == "-" || token == "+" ) )
				{
					const idStr signTok = token;
					sign = ( token == "-" ) ? -1.0f : 1.0f;
					if( !src.ReadTokenOnLine( &token ) )
					{
						common->Warning( "material '%s': trailing '%s' in retroreflective %s", GetName(), signTok.c_str(), names[k] );
						break;
					}
					if( token.type != TT_NUMBER )
					{
						common->Warning( "material '%s': unexpected '%s %s' in retroreflective %s", GetName(), signTok.c_str(), token.c_str(), names[k] );
						src.UnreadToken( &token );
						break;
					}
				}
				if( token.type != TT_NUMBER )
				{
					src.UnreadToken( &token );
					break;
				}
				const float val = sign * token.GetFloatValue();
				float clamped = 0.0f;
				if( val == val )
				{
					clamped = idMath::ClampFloat( 0.0f, 1.0f, val );
				}
				if( !( val >= 0.0f && val <= 1.0f ) )
				{
					common->Warning( "material '%s': retroreflective %s %g clamped to 0 .. 1", GetName(), names[k], val );
				}
				*parms[k] = clamped;
			}
			continue;
		}
		// ---- WP-SLOT ( Wave 4A ): mutually exclusive _rmaod alpha slot usage ----
		else if( !token.Icmp( "slot" ) )
		{
			if( pd->hasSlot )
			{
				common->Warning( "material '%s': duplicate 'slot' declaration; ignored", GetName() );
				slotMode = SLOT_NONE;
				slotParms.Zero();
				DrainMaterialLine( src );
				continue;
			}
			pd->hasSlot = true;
			if( !src.ReadTokenOnLine( &token ) )
			{
				common->Warning( "material '%s': 'slot' missing sub-mode", GetName() );
				continue;
			}
			if( !token.Icmp( "offset" ) )
			{
				float depth = 0.03f;
				ReadOptionalClampedFloatOnLine( src, GetName(), "slot offset", "depth", 0.0f, 0.25f, depth );
				slotMode = SLOT_OFFSET;
				slotParms.Set( depth, 0.0f, 0.0f, 0.0f );
			}
			else if( !token.Icmp( "pom" ) )
			{
				float depth = 0.04f;
				float minSteps = 8.0f;
				float maxSteps = 16.0f;
				float shadowStrength = 1.0f;
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "slot pom", "depth", 0.0f, 0.25f, depth ) )
				{
					if( ReadOptionalClampedFloatOnLine( src, GetName(), "slot pom", "minSteps", 4.0f, 32.0f, minSteps ) )
					{
						maxSteps = Max( minSteps, maxSteps );
						if( ReadOptionalClampedFloatOnLine( src, GetName(), "slot pom", "maxSteps", minSteps, 32.0f, maxSteps ) )
						{
							ReadOptionalClampedFloatOnLine( src, GetName(), "slot pom", "shadowStrength", 0.0f, 1.0f, shadowStrength );
						}
					}
				}
				slotMode = SLOT_POM;
				slotParms.Set( depth, minSteps, maxSteps, shadowStrength );
			}
			else if( !token.Icmp( "curvature" ) )
			{
				float concave = 1.0f;
				float convex = 0.5f;
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "slot curvature", "concave", 0.0f, 4.0f, concave ) )
				{
					ReadOptionalClampedFloatOnLine( src, GetName(), "slot curvature", "convex", 0.0f, 4.0f, convex );
				}
				slotMode = SLOT_CURVATURE;
				slotParms.Set( concave, convex, 0.0f, 0.0f );
			}
			else if( !token.Icmp( "caustics" ) )
			{
				float strength = 1.0f;
				ReadOptionalClampedFloatOnLine( src, GetName(), "slot caustics", "strength", 0.0f, 1.0f, strength );
				slotMode = SLOT_CAUSTICS;
				slotParms.Set( strength, 0.0f, 0.0f, 0.0f );
			}
			else if( !token.Icmp( "sss" ) )
			{
				float strength = 1.0f;
				float bleed = 0.3f;
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "slot sss", "strength", 0.0f, 1.0f, strength ) )
				{
					ReadOptionalClampedFloatOnLine( src, GetName(), "slot sss", "bleed", 0.0f, 1.0f, bleed );
				}
				slotMode = SLOT_SSS;
				slotParms.Set( strength, bleed, 0.0f, 0.0f );
			}
			else if( !token.Icmp( "blend" ) )
			{
				common->Warning( "material '%s': 'slot blend' is superseded by 'dualHeightBlend'; ignored", GetName() );
				slotMode = SLOT_NONE;
				slotParms.Zero();
				DrainMaterialLine( src );
			}
			else
			{
				common->Warning( "material '%s': unknown slot mode '%s'; ignored", GetName(), token.c_str() );
				slotMode = SLOT_NONE;
				slotParms.Zero();
				DrainMaterialLine( src );
			}
			continue;
		}
		// ---- END WP-SLOT ----
		// ---- WP-BC7-SLOTS ( Stage 2 ): blanket metallic, BaseColor.a diffuseSlot & RMAO.g specSlot ( Material.h has the
		// 3-slot channel block ). Colours r g b are sRGB 0 .. 1 ( as a colour picker shows them ) and stored linear;
		// every float is clamped with a warning; a missing mandatory parm warns and ignores the whole line.
		//   metallic <0..1>
		//     Blanket scalar metalness; required when using specSlot sheen|sss|clearcoat on metallic surfaces ( car paint,
		//     dusty cast iron, lacquered brass ). Also overrides .g if used with specSlot metallic.
		//   diffuseSlot <none | tint r g b [str] | wear r g b [roughShift] [str] | retroreflective>
		//     Requires BC7 source diffuse ( !YCoCg ); tint / wear modify albedo ( and wear raw roughness ) before the
		//     metallic F0 split and Specular AA. diffuseSlot retroreflective requires retroreflective on the material.
		//     Defaults: tint str 1.0; wear roughShift +0.35 ( -1 .. 1 ), str 1.0. Rejected on alphaTest materials.
		//   specSlot <metallic | sheen r g b [rough] [str] | sss [str] [bleed] | clearcoat [str] [rough]>
		//     specSlot sss allows combining SSS on .g with POM/offset on .a; conflicts with slot sss ( warn and keep
		//     slot sss, likewise subsurface / body transmission ). Defaults: sheen rough 0.5 ( 0.05 .. 1 ), str 1.0;
		//     sss str 1.0, bleed 0.3; clearcoat str 1.0, rough 0.08 ( 0.045 .. 1 ).
		//     A sheen / sss / clearcoat strength of 0 stays that mode: spec.g is still not metalness.
		// Parse re-checks all three against the final material ( translucent, unlit, dual-layer, decal normals, refract,
		// no diffuse / specular stage ) ----
		else if( !token.Icmp( "metallic" ) )
		{
			float metal = 0.0f;
			if( !ReadOptionalClampedFloatOnLine( src, GetName(), "metallic", "value", 0.0f, 1.0f, metal ) )
			{
				common->Warning( "material '%s': 'metallic' expects a number in 0 .. 1; ignored", GetName() );
				DrainMaterialLine( src );
				continue;
			}
			metallicOverride = metal;
			DrainMaterialLineWarnTrailing( src, GetName(), "metallic" );
			continue;
		}
		else if( !token.Icmp( "diffuseSlot" ) )
		{
			if( !src.ReadTokenOnLine( &token ) )
			{
				common->Warning( "material '%s': 'diffuseSlot' missing mode ( none | tint | wear | retroreflective ); ignored", GetName() );
				continue;
			}
			if( !token.Icmp( "none" ) )
			{
				diffuseSlotMode = DIFFUSE_SLOT_NONE;
				diffuseSlotParms.Zero();
				DrainMaterialLineWarnTrailing( src, GetName(), "diffuseSlot none" );
			}
			else if( !token.Icmp( "tint" ) )
			{
				idVec3 tintLinear;
				if( !ReadMaterialColorSRGBOnLine( src, GetName(), "diffuseSlot tint", tintLinear ) )
				{
					common->Warning( "material '%s': 'diffuseSlot tint' expects r g b ( sRGB 0 .. 1 ) [strength]; ignored", GetName() );
					DrainMaterialLine( src );
					continue;
				}
				float strength = 1.0f;
				ReadOptionalClampedFloatOnLine( src, GetName(), "diffuseSlot tint", "strength", 0.0f, 1.0f, strength );
				diffuseSlotMode = DIFFUSE_SLOT_TINT;
				diffuseSlotParms.Set( tintLinear.x, tintLinear.y, tintLinear.z, strength );
				DrainMaterialLineWarnTrailing( src, GetName(), "diffuseSlot tint" );
			}
			else if( !token.Icmp( "wear" ) )
			{
				idVec3 wearLinear;
				if( !ReadMaterialColorSRGBOnLine( src, GetName(), "diffuseSlot wear", wearLinear ) )
				{
					common->Warning( "material '%s': 'diffuseSlot wear' expects r g b ( sRGB 0 .. 1 ) [roughShift] [strength]; ignored", GetName() );
					DrainMaterialLine( src );
					continue;
				}
				float roughShift = 0.35f;
				float strength = 1.0f;
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "diffuseSlot wear", "roughShift", -1.0f, 1.0f, roughShift ) )
				{
					ReadOptionalClampedFloatOnLine( src, GetName(), "diffuseSlot wear", "strength", 0.0f, 1.0f, strength );
				}
				// w = float( ( strQ << 12 ) | shiftQ ), exact in float ( < 2^24 ). shiftQ maps -1 .. 1 onto 0 .. 4094 so a
				// shift of 0.0 lands on 2047 exactly ( 4095 would put 0.0 between two codes )
				const uint32 strQ = R_MaterialSlotQuant12( strength, 4095.0f );
				const uint32 shiftQ = R_MaterialSlotQuant12( roughShift * 0.5f + 0.5f, 4094.0f );
				diffuseSlotMode = DIFFUSE_SLOT_WEAR;
				diffuseSlotParms.Set( wearLinear.x, wearLinear.y, wearLinear.z, ( float )( ( strQ << 12u ) | shiftQ ) );
				DrainMaterialLineWarnTrailing( src, GetName(), "diffuseSlot wear" );
			}
			else if( !token.Icmp( "retroreflective" ) )
			{
				// weight / falloff / dispersion come from the material's own `retroreflective` line
				diffuseSlotMode = DIFFUSE_SLOT_RETRO;
				diffuseSlotParms.Zero();
				DrainMaterialLineWarnTrailing( src, GetName(), "diffuseSlot retroreflective" );
			}
			else
			{
				common->Warning( "material '%s': unknown diffuseSlot mode '%s'; ignored", GetName(), token.c_str() );
				DrainMaterialLine( src );
			}
			continue;
		}
		else if( !token.Icmp( "specSlot" ) )
		{
			if( !src.ReadTokenOnLine( &token ) )
			{
				common->Warning( "material '%s': 'specSlot' missing mode ( metallic | sheen | sss | clearcoat ); ignored", GetName() );
				continue;
			}
			if( !token.Icmp( "metallic" ) )
			{
				specGSlotMode = SPEC_G_SLOT_METALLIC;
				specGSlotParms.Zero();
				DrainMaterialLineWarnTrailing( src, GetName(), "specSlot metallic" );
			}
			else if( !token.Icmp( "sheen" ) )
			{
				idVec3 sheenLinear;
				if( !ReadMaterialColorSRGBOnLine( src, GetName(), "specSlot sheen", sheenLinear ) )
				{
					common->Warning( "material '%s': 'specSlot sheen' expects r g b ( sRGB 0 .. 1 ) [roughness] [strength]; ignored", GetName() );
					DrainMaterialLine( src );
					continue;
				}
				float rough = 0.5f;
				float strength = 1.0f;
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "specSlot sheen", "roughness", 0.05f, 1.0f, rough ) )
				{
					ReadOptionalClampedFloatOnLine( src, GetName(), "specSlot sheen", "strength", 0.0f, 1.0f, strength );
				}
				// x = float( ( rQ << 12 ) | gQ ), y = float( ( bQ << 12 ) | roughQ ), z = strength, w = scalar metal ( Parse )
				const uint32 rQ = R_MaterialSlotQuant12( sheenLinear.x, 4095.0f );
				const uint32 gQ = R_MaterialSlotQuant12( sheenLinear.y, 4095.0f );
				const uint32 bQ = R_MaterialSlotQuant12( sheenLinear.z, 4095.0f );
				const uint32 roughQ = R_MaterialSlotQuant12( idMath::ClampFloat( 0.05f, 1.0f, rough ), 4095.0f );
				specGSlotMode = SPEC_G_SLOT_SHEEN;
				specGSlotParms.Set( ( float )( ( rQ << 12u ) | gQ ), ( float )( ( bQ << 12u ) | roughQ ), strength, 0.0f );
				DrainMaterialLineWarnTrailing( src, GetName(), "specSlot sheen" );
			}
			else if( !token.Icmp( "sss" ) )
			{
				float strength = 1.0f;
				float bleed = 0.3f;
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "specSlot sss", "strength", 0.0f, 1.0f, strength ) )
				{
					ReadOptionalClampedFloatOnLine( src, GetName(), "specSlot sss", "bleed", 0.0f, 1.0f, bleed );
				}
				specGSlotMode = SPEC_G_SLOT_SSS;
				specGSlotParms.Set( strength, bleed, 0.0f, 0.0f );
				DrainMaterialLineWarnTrailing( src, GetName(), "specSlot sss" );
			}
			else if( !token.Icmp( "clearcoat" ) )
			{
				float strength = 1.0f;
				float rough = 0.08f;
				if( ReadOptionalClampedFloatOnLine( src, GetName(), "specSlot clearcoat", "strength", 0.0f, 1.0f, strength ) )
				{
					ReadOptionalClampedFloatOnLine( src, GetName(), "specSlot clearcoat", "roughness", 0.045f, 1.0f, rough );
				}
				specGSlotMode = SPEC_G_SLOT_CLEARCOAT;
				specGSlotParms.Set( strength, idMath::ClampFloat( 0.045f, 1.0f, rough ), 0.0f, 0.0f );
				DrainMaterialLineWarnTrailing( src, GetName(), "specSlot clearcoat" );
			}
			else
			{
				common->Warning( "material '%s': unknown specSlot mode '%s'; ignored", GetName(), token.c_str() );
				DrainMaterialLine( src );
			}
			continue;
		}
		// ---- END WP-BC7-SLOTS ----
		// ---- WP-SPRITE-FX ( Stage 4 ): 2-slot FX sandwich & animated 2D sprite sheet ----
		else if( !token.Icmp( "fxSprite" ) )
		{
			R_ParseFxSpriteLine( src, GetName(), *R_EnsureFxVolumeSpec( fxVolumeSpec ) );
			continue;
		}
		else if( !token.Icmp( "fxBottom" ) )
		{
			R_ParseFxLayerLine( src, GetName(), "fxBottom", R_EnsureFxVolumeSpec( fxVolumeSpec )->bottom );
			continue;
		}
		else if( !token.Icmp( "fxTop" ) )
		{
			R_ParseFxLayerLine( src, GetName(), "fxTop", R_EnsureFxVolumeSpec( fxVolumeSpec )->top );
			continue;
		}
		else if( !token.Icmp( "fxBlend" ) )
		{
			R_ParseFxBlendLine( src, GetName(), *R_EnsureFxVolumeSpec( fxVolumeSpec ) );
			continue;
		}
		// ---- END WP-SPRITE-FX ----
		// ---- GX6: GPU procedural fractal material directive ----
		else if( !token.Icmp( "fractalMap" ) )
		{
			R_ParseFractalMapLine( src, GetName(), fractalDecl );
			continue;
		}
		// ---- END GX6 ----
		// ---- WP-J16 ( Wave 4A ): top-level water/transmitter surface "caustics [amp]" ----
		else if( !token.Icmp( "caustics" ) )
		{
			float amp = 1.0f;
			ReadOptionalClampedFloatOnLine( src, GetName(), "caustics", "amp", 0.0f, 4.0f, amp );
			if( amp > 0.0f )
			{
				causticSurfaceAmp = amp;
				SetMaterialFlag( MF_CAUSTICS );
				SetMaterialFlag( MF_NOSHADOWS );
			}
			else
			{
				causticSurfaceAmp = 0.0f;
			}
			continue;
		}
		// ---- END WP-J16 ----
		// ---- WP-SSS0 ( Wave 4B ): Kulla-Conty subsurface profile "subsurface <Cr> <Cg> <Cb> <mfp> [g]" ----
		else if( !token.Icmp( "subsurface" ) )
		{
			float cr = 0.5f, cg = 0.5f, cb = 0.5f, mfp = 1.0f, g = 0.0f;
			const bool ok = ReadOptionalClampedFloatOnLine( src, GetName(), "subsurface", "Cr", 0.001f, 0.999f, cr )
							&& ReadOptionalClampedFloatOnLine( src, GetName(), "subsurface", "Cg", 0.001f, 0.999f, cg )
							&& ReadOptionalClampedFloatOnLine( src, GetName(), "subsurface", "Cb", 0.001f, 0.999f, cb )
							&& ReadOptionalClampedFloatOnLine( src, GetName(), "subsurface", "mfp", 0.01f, 64.0f, mfp );
			if( !ok )
			{
				common->Warning( "material '%s': 'subsurface' expects <Cr> <Cg> <Cb> <mfp> [g]; ignored", GetName() );
				DrainMaterialLine( src );
				continue;
			}
			ReadOptionalClampedFloatOnLine( src, GetName(), "subsurface", "g", -0.85f, 0.85f, g );
			DrainMaterialLine( src );

			const float C[3] = { cr, cg, cb };
			idVec3 alphaVec, sigmaTrVec, slabAVec;
			const float sigmaT = 1.0f / Max( mfp, 0.01f );
			for( int c = 0; c < 3; c++ )
			{
				const float cc = C[c];
				const float S = 4.09712f + 4.20863f * cc - idMath::Sqrt( 9.59217f + 41.6808f * cc + 17.7126f * cc * cc );
				const float s2 = S * S;
				const float alpha = idMath::ClampFloat( 0.0f, 0.999f, ( 1.0f - s2 ) / Max( 1.0f - g * s2, 1e-4f ) );
				const float effExt = idMath::Sqrt( Max( 3.0f * ( 1.0f - alpha ) * ( 1.0f - g * alpha ), 1e-4f ) );
				const float sq = idMath::Sqrt( Max( 1.0f - alpha, 0.0f ) );
				alphaVec[c] = alpha;
				sigmaTrVec[c] = sigmaT * effExt;
				slabAVec[c] = ( 1.0f - sq ) / ( 1.554f * sq + 1.0f );
			}
			sssProfile.sigmaTr_g.Set( sigmaTrVec.x, sigmaTrVec.y, sigmaTrVec.z, g );
			sssProfile.alpha_sigmaT.Set( alphaVec.x, alphaVec.y, alphaVec.z, sigmaT );
			sssProfile.slabA_dMin.Set( slabAVec.x, slabAVec.y, slabAVec.z, 0.08f );
			sssProfile.color_mode.Set( cr, cg, cb, 1.0f );
			hasSubsurface = true;
			continue;
		}
		// ---- END WP-SSS0 ----
		// ---- WP-J14 ( Wave 4B ): four-class thin transmission "transmission <skin|leaf|thin|glass> [strength] [thickness]" ----
		else if( !token.Icmp( "transmission" ) )
		{
			if( !src.ReadTokenOnLine( &token ) )
			{
				common->Warning( "material '%s': 'transmission' missing class (skin|leaf|thin|glass); ignored", GetName() );
				continue;
			}
			materialTransClass_t cls = TRANS_NONE;
			if( !token.Icmp( "skin" ) )
			{
				cls = TRANS_SKIN;
			}
			else if( !token.Icmp( "leaf" ) )
			{
				cls = TRANS_LEAF;
			}
			else if( !token.Icmp( "thin" ) )
			{
				cls = TRANS_THIN;
			}
			else if( !token.Icmp( "glass" ) )
			{
				cls = TRANS_GLASS;
			}
			else
			{
				common->Warning( "material '%s': unknown transmission class '%s'; ignored", GetName(), token.c_str() );
				DrainMaterialLine( src );
				continue;
			}

			float strength = 0.75f;
			float thickness = ( cls == TRANS_GLASS ) ? 0.0f : ( ( cls == TRANS_SKIN ) ? 0.6f : 0.25f );
			if( ReadOptionalClampedFloatOnLine( src, GetName(), "transmission", "strength", 0.0f, 1.0f, strength ) && cls != TRANS_GLASS )
			{
				ReadOptionalClampedFloatOnLine( src, GetName(), "transmission", "thickness", 0.05f, 16.0f, thickness );
			}
			DrainMaterialLine( src );
			if( strength <= 0.0f )
			{
				transClass = TRANS_NONE;
				transStrength = 0.0f;
				transThickness = 0.0f;
			}
			else
			{
				transClass = cls;
				transStrength = strength;
				transThickness = ( cls == TRANS_GLASS ) ? 0.0f : thickness;
			}
			continue;
		}
		// ---- END WP-J14 ----
		// ---- WP-DEC1 ( Wave 3A / H5 ): "decalNormals [roughness]" - this material is a decal that stamps the
		// G-buffer's _currentNormals before GTAO and SSR run. The optional roughness is 0 .. 1: with it, the stamp
		// also writes the roughness channel of the normal buffer ( a read-modify-write of the surface's own value ),
		// without it the stamp is normal-only and keeps the surface's roughness ( the lexer splits a leading sign
		// from its number, as for retroreflective ) ----
		else if( !token.Icmp( "decalNormals" ) )
		{
			SetMaterialFlag( MF_DECAL_NORMALS );
			decalRoughness = -1.0f;		// normal-only unless a roughness follows on this line
			if( !src.ReadTokenOnLine( &token ) )
			{
				continue;
			}
			float sign = 1.0f;
			if( token.type == TT_PUNCTUATION && ( token == "-" || token == "+" ) )
			{
				const idStr signTok = token;
				sign = ( token == "-" ) ? -1.0f : 1.0f;
				if( !src.ReadTokenOnLine( &token ) )
				{
					common->Warning( "material '%s': trailing '%s' in decalNormals roughness", GetName(), signTok.c_str() );
					continue;
				}
				if( token.type != TT_NUMBER )
				{
					common->Warning( "material '%s': unexpected '%s %s' in decalNormals roughness", GetName(), signTok.c_str(), token.c_str() );
					src.UnreadToken( &token );
					continue;
				}
			}
			if( token.type != TT_NUMBER )
			{
				src.UnreadToken( &token );
				continue;
			}
			const float val = sign * token.GetFloatValue();
			float clamped = 0.0f;
			if( val == val )
			{
				clamped = idMath::ClampFloat( 0.0f, 1.0f, val );
			}
			if( !( val >= 0.0f && val <= 1.0f ) )
			{
				common->Warning( "material '%s': decalNormals roughness %g clamped to 0 .. 1", GetName(), val );
			}
			decalRoughness = clamped;
			continue;
		}
		// ---- END WP-DEC1 ----
		// ---- WP-E1 ( Wave 2C ): "emissive <expression>" - how much light this surface gives off when it is baked.
		// The expression is evaluated per-surface like any other. The finalization in Parse() multiplies it by
		// ( 1 + parm6 ) for the draw and ( 1 + parm10 ) for the bake, so a func_emissive panel can dial a lamp without
		// touching the material ----
		else if( !token.Icmp( "emissive" ) )
		{
			pd->hasEmissive = true;
			pd->emissiveExprReg = ParseExpression( src );
			continue;
		}
		// "emissiveMask <none|gloss|rough|spec> [strength]": which channel of the material's own specular map to modulate
		// the emission by, and how hard. The map is read at the glow stage's coordinates, and its meaning is resolved at
		// draw and bake time ( idMaterial::ResolveEmissiveMask ), because a _s map can be upgraded to RMAO on load ----
		else if( !token.Icmp( "emissiveMask" ) )
		{
			idStr modeName;
			if( src.ReadTokenOnLine( &token ) )
			{
				modeName = token.c_str();
			}
			int mode = EMISSIVE_MASK_AUTO;
			if( !modeName.Icmp( "none" ) )
			{
				mode = EMISSIVE_MASK_NONE;
			}
			else if( !modeName.Icmp( "gloss" ) )
			{
				mode = EMISSIVE_MASK_GLOSS;
			}
			else if( !modeName.Icmp( "rough" ) )
			{
				mode = EMISSIVE_MASK_ROUGH;
			}
			else if( !modeName.Icmp( "spec" ) )
			{
				mode = EMISSIVE_MASK_SPEC;
			}
			if( mode == EMISSIVE_MASK_AUTO )
			{
				common->Warning( "material '%s': unknown emissiveMask mode '%s'", GetName(), modeName.c_str() );
				src.SkipRestOfLine();
				continue;
			}
			// the optional strength is 0 .. 1 ( the lexer splits a leading sign from its number, as for retroreflective )
			float strength = ( mode == EMISSIVE_MASK_NONE ) ? 0.0f : 1.0f;
			if( src.ReadTokenOnLine( &token ) )
			{
				do
				{
					float sign = 1.0f;
					if( token.type == TT_PUNCTUATION && ( token == "-" || token == "+" ) )
					{
						const idStr signTok = token;
						sign = ( token == "-" ) ? -1.0f : 1.0f;
						if( !src.ReadTokenOnLine( &token ) )
						{
							common->Warning( "material '%s': trailing '%s' in emissiveMask strength", GetName(), signTok.c_str() );
							break;
						}
						if( token.type != TT_NUMBER )
						{
							common->Warning( "material '%s': unexpected '%s %s' in emissiveMask strength", GetName(), signTok.c_str(), token.c_str() );
							src.UnreadToken( &token );
							break;
						}
					}
					if( token.type != TT_NUMBER )
					{
						src.UnreadToken( &token );
						break;
					}
					const float val = sign * token.GetFloatValue();
					if( !( val >= 0.0f && val <= 1.0f ) )
					{
						common->Warning( "material '%s': emissiveMask strength %g clamped to 0 .. 1", GetName(), val );
					}
					strength = ( val == val ) ? idMath::ClampFloat( 0.0f, 1.0f, val ) : 0.0f;
				}
				while( false );
			}
			pd->hasEmissiveMask = true;
			pd->emissiveMaskMode = ( byte )mode;
			pd->emissiveMaskStrength = strength;
			continue;
		}
		// ---- END WP-E1 ----
		// lightFallofImage <imageprogram>
		// specifies the image to use for the third axis of projected
		// light volumes
		else if( !token.Icmp( "lightFalloffImage" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr	copy;

			copy = str;	// so other things don't step on it
			lightFalloffImage = globalImages->ImageFromFile( copy, TF_DEFAULT, TR_CLAMP /* TR_CLAMP_TO_ZERO */, TD_DEFAULT );
			continue;
		}
		// guisurf <guifile> | guisurf entity
		// an entity guisurf must have an idUserInterface
		// specified in the renderEntity
		else if( !token.Icmp( "guisurf" ) )
		{
			src.ReadTokenOnLine( &token );
			if( !token.Icmp( "entity" ) )
			{
				entityGui = 1;
			}
			else if( !token.Icmp( "entity2" ) )
			{
				entityGui = 2;
			}
			else if( !token.Icmp( "entity3" ) )
			{
				entityGui = 3;
			}
			else
			{
#if !defined( DMAP )
				gui = uiManager->FindGui( token.c_str(), true );
#endif
			}
			continue;
		}
		// sort
		else if( !token.Icmp( "sort" ) )
		{
			ParseSort( src );
			continue;
		}
		else if( !token.Icmp( "stereoeye" ) )
		{
			ParseStereoEye( src );
			continue;
		}
		// spectrum <integer>
		else if( !token.Icmp( "spectrum" ) )
		{
			src.ReadTokenOnLine( &token );
			spectrum = atoi( token.c_str() );
			continue;
		}
		// deform < sprite | tube | flare >
		else if( !token.Icmp( "deform" ) )
		{
			ParseDeform( src );
			continue;
		}
		// decalInfo <staySeconds> <fadeSeconds> ( <start rgb> ) ( <end rgb> )
		else if( !token.Icmp( "decalInfo" ) )
		{
			pd->hasDecalInfo = true;
			ParseDecalInfo( src );
			continue;
		}
		// renderbump <args...>
		else if( !token.Icmp( "renderbump" ) )
		{
			src.ParseRestOfLine( renderBump );
			continue;
		}
		// diffusemap for stage shortcut
		else if( !token.Icmp( "diffusemap" ) || !token.Icmp( "basecolormap" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::snPrintf( buffer, sizeof( buffer ), "blend diffusemap\nmap %s\n}\n", str );
			newSrc.LoadMemory( buffer, strlen( buffer ), "diffusemap" );
			newSrc.SetFlags( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );
			ParseStage( newSrc, trpDefault );
			newSrc.FreeSource();
			continue;
		}
		// specularmap for stage shortcut
		else if( !token.Icmp( "specularmap" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::snPrintf( buffer, sizeof( buffer ), "blend specularmap\nmap %s\n}\n", str );
			newSrc.LoadMemory( buffer, strlen( buffer ), "specularmap" );
			newSrc.SetFlags( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );
			ParseStage( newSrc, trpDefault );
			newSrc.FreeSource();
			continue;
		}
		// RB: rmaomap for stage shortcut
		else if( !token.Icmp( "rmaomap" ) || !token.Icmp( "reflectionmap" )  || !token.Icmp( "pbrmap" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::snPrintf( buffer, sizeof( buffer ), "blend rmaomap\nmap %s\n}\n", str );
			newSrc.LoadMemory( buffer, strlen( buffer ), "rmaomap" );
			newSrc.SetFlags( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );
			ParseStage( newSrc, trpDefault );
			newSrc.FreeSource();
			continue;
		}
		// normalmap for stage shortcut
		else if( !token.Icmp( "bumpmap" ) || !token.Icmp( "normalmap" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::snPrintf( buffer, sizeof( buffer ), "blend bumpmap\nmap %s\n}\n", str );
			newSrc.LoadMemory( buffer, strlen( buffer ), "bumpmap" );
			newSrc.SetFlags( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );
			ParseStage( newSrc, trpDefault );
			newSrc.FreeSource();
			continue;
		}
		// ---- WP-E1 ( Wave 2C ): emissivemap for stage shortcut: the additive ambient stage `emissive' scales ----
		else if( !token.Icmp( "emissivemap" ) )
		{
			str = R_ParsePastImageProgram( src );
			idStr::snPrintf( buffer, sizeof( buffer ), "blend add\nmap %s\n}\n", str );
			newSrc.LoadMemory( buffer, strlen( buffer ), "emissivemap" );
			newSrc.SetFlags( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );
			ParseStage( newSrc, trpDefault );
			newSrc.FreeSource();
			continue;
		}
		// ---- END WP-E1 ----
		// ---- WP-DL0 ( Wave 3D ): One-pass Forward+ Dual-Layer Form (c) keywords ----
		else if( !token.Icmp( "bumpmap2" ) || !token.Icmp( "normalmap2" ) )
		{
			const idStr imgName = R_ParsePastImageProgram( src );
			dualLayer.bumpImage = globalImages->ImageFromFile( imgName, TF_DEFAULT, TR_REPEAT, TD_BUMP );
			SetMaterialFlag( MF_DUAL_LAYER );
			continue;
		}
		else if( !token.Icmp( "diffusemap2" ) || !token.Icmp( "basecolormap2" ) )
		{
			const idStr imgName = R_ParsePastImageProgram( src );
			dualLayer.diffuseImage = globalImages->ImageFromFile( imgName, TF_DEFAULT, TR_REPEAT, TD_DIFFUSE );
			SetMaterialFlag( MF_DUAL_LAYER );
			continue;
		}
		else if( !token.Icmp( "specularmap2" ) || !token.Icmp( "rmaomap2" ) || !token.Icmp( "pbrmap2" ) )
		{
			const bool isRmaoKeyword = ( !token.Icmp( "rmaomap2" ) || !token.Icmp( "pbrmap2" ) );
			const idStr imgName = R_ParsePastImageProgram( src );
			textureUsage_t td2 = TD_SPECULAR;
			if( idStr::FindText( imgName, "_rmaod", false ) != -1 )
			{
				td2 = TD_SPECULAR_PBR_RMAOD;
				dualLayer.hasRmaodB = true;
			}
			else if( isRmaoKeyword || idStr::FindText( imgName, "_rmao", false ) != -1 )
			{
				td2 = TD_SPECULAR_PBR_RMAO;
				dualLayer.hasRmaodB = false;
			}
			else
			{
				dualLayer.hasRmaodB = false;
			}
			dualLayer.specularImage = globalImages->ImageFromFile( imgName, TF_DEFAULT, TR_REPEAT, td2 );
			SetMaterialFlag( MF_DUAL_LAYER );
			continue;
		}
		else if( !token.Icmp( "dualHeightBlend" ) )
		{
			SetMaterialFlag( MF_DUAL_LAYER );
			int numParsed = 0;
			while( src.ReadTokenOnLine( &token ) )
			{
				if( !token.Icmp( "red" ) )
				{
					dualLayer.blendFromRed = true;
					continue;
				}
				if( !token.Icmp( "alpha" ) )
				{
					dualLayer.blendFromRed = false;
					continue;
				}
				float sign = 1.0f;
				if( token.type == TT_PUNCTUATION && ( token == "-" || token == "+" ) )
				{
					sign = ( token == "-" ) ? -1.0f : 1.0f;
					if( !src.ReadTokenOnLine( &token ) || token.type != TT_NUMBER )
					{
						break;
					}
				}
				if( token.type != TT_NUMBER )
				{
					src.UnreadToken( &token );
					break;
				}
				const float val = sign * token.GetFloatValue();
				if( numParsed == 0 )
				{
					dualLayer.heightSharpness = ( val == val ) ? idMath::ClampFloat( 0.01f, 0.45f, val ) : 0.15f;
				}
				else if( numParsed == 1 )
				{
					dualLayer.heightBias = ( val == val ) ? idMath::ClampFloat( -1.0f, 1.0f, val ) : 0.0f;
				}
				numParsed++;
			}
			continue;
		}
		else if( !token.Icmp( "dualLayerScale" ) )
		{
			auto readFloatOnLine = [&]( float defaultVal, bool& ok ) -> float
			{
				ok = false;
				idToken t;
				if( !src.ReadTokenOnLine( &t ) )
				{
					return defaultVal;
				}
				float sign = 1.0f;
				if( t.type == TT_PUNCTUATION && ( t == "-" || t == "+" ) )
				{
					idToken signTok = t;
					sign = ( t == "-" ) ? -1.0f : 1.0f;
					if( !src.ReadTokenOnLine( &t ) )
					{
						src.Warning( "dualLayerScale: expected number after '%s'", signTok.c_str() );
						return defaultVal;
					}
					if( t.type != TT_NUMBER )
					{
						src.Warning( "dualLayerScale: expected number after '%s'", signTok.c_str() );
						src.UnreadToken( &t );
						return defaultVal;
					}
				}
				if( t.type != TT_NUMBER )
				{
					src.UnreadToken( &t );
					return defaultVal;
				}
				const float v = sign * t.GetFloatValue();
				ok = true;
				return ( v == v && v <= 1e6f && v >= -1e6f ) ? v : defaultVal;
			};
			bool okS = false, okT = false;
			const float sx = readFloatOnLine( 1.0f, okS );
			const float sy = okS ? readFloatOnLine( sx, okT ) : 1.0f;
			if( okS )
			{
				dualLayer.bumpMatrix[0].Set( sx, 0.0f, 0.0f, 0.0f );
				dualLayer.bumpMatrix[1].Set( 0.0f, sy, 0.0f, 0.0f );
				dualLayer.diffuseMatrix[0].Set( sx, 0.0f, 0.0f, 0.0f );
				dualLayer.diffuseMatrix[1].Set( 0.0f, sy, 0.0f, 0.0f );
			}
			SetMaterialFlag( MF_DUAL_LAYER );
			continue;
		}
		else if( !token.Icmp( "dualLayerDiffuseColor" ) || !token.Icmp( "dualLayerSpecularColor" ) )
		{
			const bool isSpec = ( token.Icmp( "dualLayerSpecularColor" ) == 0 );
			idVec3 col( 1.0f, 1.0f, 1.0f );
			for( int c = 0; c < 3; c++ )
			{
				if( !src.ReadTokenOnLine( &token ) )
				{
					break;
				}
				if( token.type == TT_NUMBER )
				{
					const float v = token.GetFloatValue();
					col[c] = ( v == v && v <= 1e6f && v >= -1e6f ) ? Max( 0.0f, v ) : 1.0f;
				}
				else
				{
					src.UnreadToken( &token );
					break;
				}
			}
			if( isSpec )
			{
				dualLayer.specularColor = col;
			}
			else
			{
				dualLayer.diffuseColor = col;
			}
			SetMaterialFlag( MF_DUAL_LAYER );
			continue;
		}
		// ---- END WP-DL0 ----
		// DECAL_MACRO for backwards compatibility with the preprocessor macros
		else if( !token.Icmp( "DECAL_MACRO" ) )
		{
			// polygonOffset
			SetMaterialFlag( MF_POLYGONOFFSET );
			polygonOffset = 1;

			// discrete
			surfaceFlags |= SURF_DISCRETE;
			contentFlags &= ~CONTENTS_SOLID;

			// sort decal
			sort = SS_DECAL;

			// noShadows
			SetMaterialFlag( MF_NOSHADOWS );
			continue;
		}

		// motorsep 11-23-2014; material LOD keys that define what LOD iteration the surface falls into
		else if( !token.Icmp( "lod1" ) )
		{
			SetMaterialFlag( MF_LOD1 );
			continue;
		}
		else if( !token.Icmp( "lod2" ) )
		{
			SetMaterialFlag( MF_LOD2 );
			continue;
		}
		else if( !token.Icmp( "lod3" ) )
		{
			SetMaterialFlag( MF_LOD3 );
			continue;
		}
		else if( !token.Icmp( "lod4" ) )
		{
			SetMaterialFlag( MF_LOD4 );
			continue;
		}
		else if( !token.Icmp( "persistentLOD" ) )
		{
			SetMaterialFlag( MF_LOD_PERSISTENT );
			continue;
		}
		else if( token == "{" )
		{
			// create the new stage
			ParseStage( src, trpDefault );
			continue;
		}
		// dmap_<keyword> <args...>: compile-only, dmap parses the arguments, the material keeps the text.
		// These two branches must stay after every explicit keyword, so qer_editorimage and the
		// qer_nocarve infoParm above still win over the prefix skips
		else if( !token.Icmpn( "dmap_", 5 ) )
		{
			dmapKeyword_t& dmapKeyword = dmapArgs.Alloc();
			dmapKeyword.keyword = token;
			src.ParseRestOfLine( dmapKeyword.args );
			continue;
		}
		// editor and Quake 3 compiler keywords from foreign material sources: skipping them instead of
		// defaulting keeps the rest of the material
		else if( !token.Icmpn( "qer_", 4 ) || !token.Icmpn( "q3map_", 6 ) )
		{
			if( !warnedForeignKeyword )
			{
				common->Warning( "material '%s': skipping foreign keyword '%s'", GetName(), token.c_str() );
				warnedForeignKeyword = true;
			}
			src.SkipRestOfLine();
			continue;
		}
		else
		{
			common->Warning( "unknown general material parameter '%s' in '%s'", token.c_str(), GetName() );
			SetMaterialFlag( MF_DEFAULTED );
			return;
		}
	}

	// add _flat or _white stages if needed
	AddImplicitStages();

	// order the diffuse / bump / specular stages properly
	SortInteractionStages();

	// if we need to do anything with normals (lighting or environment mapping)
	// and two sided lighting was asked for, flag
	// shouldCreateBackSides() and change culling back to single sided,
	// so we get proper tangent vectors on both sides

	// we can't just call ReceivesLighting(), because the stages are still
	// in temporary form
	if( cullType == CT_TWO_SIDED )
	{
		for( i = 0 ; i < numStages ; i++ )
		{
			if( pd->parseStages[i].lighting != SL_AMBIENT || pd->parseStages[i].texture.texgen != TG_EXPLICIT || pd->parseStages[i].newStage != NULL )
			{
				if( cullType == CT_TWO_SIDED )
				{
					cullType = CT_FRONT_SIDED;
					shouldCreateBackSides = true;
				}
				break;
			}
		}
	}

	// currently a surface can only have one unique texgen for all the stages on old hardware
	texgen_t firstGen = TG_EXPLICIT;
	for( i = 0; i < numStages; i++ )
	{
		if( pd->parseStages[i].texture.texgen != TG_EXPLICIT )
		{
			if( firstGen == TG_EXPLICIT )
			{
				firstGen = pd->parseStages[i].texture.texgen;
			}
			else if( firstGen != pd->parseStages[i].texture.texgen )
			{
				common->Warning( "material '%s' has multiple stages with a texgen", GetName() );
				break;
			}
		}
	}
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
=========================
idMaterial::Parse

Parses the current material definition and finds all necessary images.
=========================
*/
/*
================================================================================================

WP-J21: the bloom's gate in the material. The owner, 2026-11-27: "I told you to lock bloom behind a material
key/emissive materials and fog so it doesn't automatically make the game glowing and blurry. It can keep the same shape
it has, it just needs to be gated and not applied automatically to every bright surface." A stage passes the gate when
its material or the stage carries the word "glow", or when it is emissive by this rule, made conservative because the
owner's complaint is a game that glows by itself: where the rule is in doubt the stage does not pass, and "glow" lets
it in; "noGlow", on the material or the stage, shuts it. Some stages never pass, key or not: they show light that was
reflected or already drawn ( plan section 07, "The lock" ). An in-world gui surface passes in the stage loop, which
knows the surface is a gui's.

================================================================================================
*/

/*
========================
R_GlowDoubtName

A name that speaks of smoke, dust, steam, fog, mist, haze, cloud or beams: an additive stage so named is in doubt
( a puff of smoke is not a lamp ) and does not pass without the key
========================
*/
static bool R_GlowDoubtName( const char* name )
{
	static const char* const words[] = { "smoke", "dust", "steam", "fog", "mist", "haze", "cloud", "beam" };
	if( name == NULL )
	{
		return false;
	}
	idStr lower( name );
	lower.ToLower();
	for( int i = 0; i < ( int )( sizeof( words ) / sizeof( words[0] ) ); i++ )
	{
		if( lower.Find( words[i] ) >= 0 )
		{
			return true;
		}
	}
	return false;
}

/*
========================
R_GlowStageNever

True where a stage never passes the bloom's gate, key or not: a program of its own; a masked colour channel ( glass1's
maskcolor stage ); a reflection or the screen as texgen; a blend that reads the destination's alpha; the picture
already drawn, the depth, or a dynamic render ( mirrors, xray, remote cameras ). drawStateBits: the state the stage
draws with ( the parse's, or the in-world gui path's, review R1-7 )
========================
*/
bool R_GlowStageNever( const shaderStage_t* stage, uint64 drawStateBits )
{
	if( stage->newStage != NULL )
	{
		return true;
	}
	if( drawStateBits & ( GLS_REDMASK | GLS_GREENMASK | GLS_BLUEMASK ) )
	{
		return true;
	}
	switch( stage->texture.texgen )
	{
		case TG_REFLECT_CUBE:
		case TG_REFLECT_CUBE2:
		case TG_SCREEN:
		case TG_SCREEN2:
		case TG_GLASSWARP:
			return true;
		default:
			break;
	}
	const uint64 src = drawStateBits & GLS_SRCBLEND_BITS;
	const uint64 dst = drawStateBits & GLS_DSTBLEND_BITS;
	if( src == GLS_SRCBLEND_DST_ALPHA || src == GLS_SRCBLEND_ONE_MINUS_DST_ALPHA
			|| dst == GLS_DSTBLEND_DST_ALPHA || dst == GLS_DSTBLEND_ONE_MINUS_DST_ALPHA )
	{
		return true;
	}
	const idImage* image = stage->texture.image;
	if( stage->texture.dynamic != DI_STATIC
			|| ( image != NULL && ( image == globalImages->originalCurrentRenderImage || image == globalImages->currentRenderImage
									|| image == globalImages->currentDepthImage ) ) )
	{
		return true;
	}
	return false;
}

/*
========================
R_GlowStageMark

The glow mark of one parsed stage ( glowMark_t ). lit: the material has a lighting stage; doubtName: the material's name
is in doubt ( R_GlowDoubtName ); materialKey: the material's own word
========================
*/
static int R_GlowStageMark( const shaderStage_t* stage, bool lit, bool doubtName, int materialKey )
{
	// only the stage loop's stages write the mask
	if( stage->lighting != SL_AMBIENT )
	{
		return GLOW_MARK_NONE;
	}
	if( R_GlowStageNever( stage, stage->drawStateBits ) )
	{
		return GLOW_MARK_NONE;
	}
	const uint64 src = stage->drawStateBits & GLS_SRCBLEND_BITS;
	const uint64 dst = stage->drawStateBits & GLS_DSTBLEND_BITS;
	const idImage* image = stage->texture.image;

	// the words: "noGlow" wins over "glow"
	if( stage->glowKey == GLOW_KEY_NOGLOW || materialKey == GLOW_KEY_NOGLOW )
	{
		return GLOW_MARK_NONE;
	}
	if( stage->glowKey == GLOW_KEY_GLOW || materialKey == GLOW_KEY_GLOW )
	{
		return GLOW_MARK_KEY;
	}

	// the rule: a video, an additive stage of a lit material, an additive stage of an unlit one not named for smoke or the
	// like. In doubt and shut: an opaque unlit stage ( fullbright faces, but also cards and black fills ), a sky, a blend.
	// A sky passes with the word only ( review R1-11: the section puts it "in doubt", not "never" )
	if( stage->texture.texgen == TG_SKYBOX_CUBE || stage->texture.texgen == TG_WOBBLESKY_CUBE )
	{
		return GLOW_MARK_NONE;
	}
	if( stage->texture.cinematic )
	{
		return GLOW_MARK_VIDEO;
	}
	if( src != GLS_SRCBLEND_ONE || dst != GLS_DSTBLEND_ONE )
	{
		return GLOW_MARK_NONE;
	}
	if( lit )
	{
		return GLOW_MARK_SELFLIT;
	}
	// WP-E1: an explicit `emissive' stage is the author saying the surface emits, so the name's doubt does not shut it:
	// it reaches the glow mask on the same terms as any other unlit additive stage. "noGlow" above still keeps it out
	if( stage->isEmissive == 0 && ( doubtName || ( image != NULL && R_GlowDoubtName( image->GetName() ) ) ) )
	{
		return GLOW_MARK_NONE;
	}
	return GLOW_MARK_UNLIT_ADD;
}

/*
========================
listGlowSources

Every material that passes the bloom's gate, with each passing stage and the line of the rule it passes by, into
glow_sources.txt ( the save path's base folder ) and a count to the console. Without an argument the materials parsed
so far ( those the map uses ); "all" parses every material first, which loads its images
========================
*/
CONSOLE_COMMAND( listGlowSources, "writes glow_sources.txt: each material that passes the bloom's gate and why ( \"all\" parses every material first )", NULL )
{
	static const char* const reasons[] = { "none", "key", "self-lit additive", "unlit additive", "video" };
	const bool all = ( args.Argc() > 1 && !idStr::Icmp( args.Argv( 1 ), "all" ) );
	idFile* file = fileSystem->OpenFileWrite( "glow_sources.txt" );
	int counts[5] = { 0, 0, 0, 0, 0 };
	int materials = 0;
	int parsed = 0;
	const int num = declManager->GetNumDecls( DECL_MATERIAL );
	for( int i = 0; i < num; i++ )
	{
		const idDecl* decl = declManager->DeclByIndex( DECL_MATERIAL, i, all );
		if( decl == NULL || decl->GetState() != DS_PARSED )
		{
			continue;
		}
		parsed++;
		const idMaterial* material = static_cast<const idMaterial*>( decl );
		bool any = false;
		for( int s = 0; s < material->GetNumStages(); s++ )
		{
			const shaderStage_t* stage = material->GetStage( s );
			if( stage->glowMark == GLOW_MARK_NONE || stage->glowMark > GLOW_MARK_VIDEO )
			{
				continue;
			}
			counts[ stage->glowMark ]++;
			if( !any )
			{
				any = true;
				materials++;
				if( file != NULL )
				{
					file->Printf( "%s\n", material->GetName() );
				}
			}
			if( file != NULL )
			{
				file->Printf( "\tstage %d: %s ( %s )\n", s, reasons[ stage->glowMark ], ( stage->texture.image != NULL ) ? stage->texture.image->GetName() : "no image" );
			}
		}
	}
	if( file != NULL )
	{
		file->Printf( "\n%d of %d parsed materials pass; stages: key %d, self-lit additive %d, unlit additive %d, video %d\n",
					  materials, parsed, counts[1], counts[2], counts[3], counts[4] );
		fileSystem->CloseFile( file );
	}
	common->Printf( "listGlowSources: %d of %d parsed materials pass; stages: key %d, self-lit additive %d, unlit additive %d, video %d; written to glow_sources.txt\n",
					materials, parsed, counts[1], counts[2], counts[3], counts[4] );
}

static bool R_EvaluateCanForwardList( const shaderStage_t* stageArray, int stageCount, const expOp_t* opArray, int opCount, const float* regArray, int regCount )
{
	if( stageCount <= 0 || stageArray == NULL || regCount <= 0 || regArray == NULL )
	{
		return false;
	}

	// Side-effect-free constant propagation matching EvaluateRegistersMode without reading
	// dynamic tables, sounds, entity parms, global parms, or time.
	idTempArray<byte> regConst( regCount );
	idTempArray<float> regVal( regCount );
	const int predefCount = Min( ( int )EXP_REG_NUM_PREDEFINED, regCount );
	for( int r = 0; r < predefCount; r++ )
	{
		regConst[r] = 0;
		regVal[r] = 0.0f;
	}
	for( int r = predefCount; r < regCount; r++ )
	{
		regConst[r] = 1;
		regVal[r] = regArray[r];
	}

	if( opArray != NULL )
	{
		for( int i = 0; i < opCount; i++ )
		{
			const expOp_t& op = opArray[i];
			if( op.c < 0 || op.c >= regCount )
			{
				continue;
			}
			if( op.opType == OP_TYPE_SOUND || op.opType == OP_TYPE_TABLE )
			{
				regConst[op.c] = 0;
				continue;
			}
			if( op.a < 0 || op.a >= regCount || op.b < 0 || op.b >= regCount
					|| !regConst[op.a] || !regConst[op.b] )
			{
				regConst[op.c] = 0;
				continue;
			}
			const float va = regVal[op.a];
			const float vb = regVal[op.b];
			float res = 0.0f;
			switch( op.opType )
			{
				case OP_TYPE_ADD:
					res = va + vb;
					break;
				case OP_TYPE_SUBTRACT:
					res = va - vb;
					break;
				case OP_TYPE_MULTIPLY:
					res = va * vb;
					break;
				case OP_TYPE_DIVIDE:
					if( vb == 0.0f )
					{
						regConst[op.c] = 0;
						continue;
					}
					res = va / vb;
					break;
				case OP_TYPE_MOD:
				{
					if( !( idMath::Fabs( va ) < 2147483520.0f && idMath::Fabs( vb ) < 2147483520.0f ) )
					{
						regConst[op.c] = 0;
						continue;
					}
					int b = ( int )vb;
					b = ( b != 0 ) ? b : 1;
					res = ( float )( ( int )va % b );
					break;
				}
				case OP_TYPE_GT:
					res = ( va > vb ) ? 1.0f : 0.0f;
					break;
				case OP_TYPE_GE:
					res = ( va >= vb ) ? 1.0f : 0.0f;
					break;
				case OP_TYPE_LT:
					res = ( va < vb ) ? 1.0f : 0.0f;
					break;
				case OP_TYPE_LE:
					res = ( va <= vb ) ? 1.0f : 0.0f;
					break;
				case OP_TYPE_EQ:
					res = ( va == vb ) ? 1.0f : 0.0f;
					break;
				case OP_TYPE_NE:
					res = ( va != vb ) ? 1.0f : 0.0f;
					break;
				case OP_TYPE_AND:
					res = ( va && vb ) ? 1.0f : 0.0f;
					break;
				case OP_TYPE_OR:
					res = ( va || vb ) ? 1.0f : 0.0f;
					break;
				default:
					regConst[op.c] = 0;
					continue;
			}
			regConst[op.c] = 1;
			regVal[op.c] = res;
		}
	}

	int bumpCount = 0;
	int diffuseCount = 0;
	int specCount = 0;
	for( int stageIdx = 0; stageIdx < stageCount; stageIdx++ )
	{
		const shaderStage_t* s = &stageArray[stageIdx];
		if( s->lighting == SL_AMBIENT || s->lighting == SL_COVERAGE )
		{
			continue;
		}
		if( s->newStage != NULL || s->texture.image == NULL || s->texture.cinematic != NULL
				|| s->texture.dynamic != DI_STATIC || s->texture.texgen != TG_EXPLICIT
				|| s->texture.hasMatrix || s->vertexColor != SVC_IGNORE )
		{
			return false;
		}
		if( s->conditionRegister < 0 || s->conditionRegister >= regCount
				|| !regConst[s->conditionRegister]
				|| !( regVal[s->conditionRegister] == regVal[s->conditionRegister] && regVal[s->conditionRegister] != 0.0f ) )
		{
			return false;
		}
		for( int c = 0; c < 4; c++ )
		{
			const int reg = s->color.registers[c];
			if( reg < 0 || reg >= regCount || !regConst[reg]
					|| !( idMath::Fabs( regVal[reg] - 1.0f ) <= 0.1f ) )
			{
				return false;
			}
		}
		switch( s->lighting )
		{
			case SL_BUMP:
				if( bumpCount != 0 || diffuseCount != 0 || specCount != 0 )
				{
					return false;
				}
				bumpCount++;
				break;
			case SL_DIFFUSE:
				if( bumpCount != 1 || diffuseCount != 0 )
				{
					return false;
				}
				diffuseCount++;
				break;
			case SL_SPECULAR:
				if( bumpCount != 1 || specCount != 0 )
				{
					return false;
				}
				specCount++;
				break;
			default:
				return false;
		}
	}
	return ( bumpCount == 1 && diffuseCount == 1 && specCount <= 1 );
}

static bool R_PreScanHasActiveDiffuseSlot( const char* text, const int textLength, const char* fileName, int lineNum )
{
	if( text == NULL || textLength <= 0 || idStr::FindText( text, "diffuseSlot", false, 0, textLength ) == -1 )
	{
		return false;
	}
	idLexer scan;
	scan.LoadMemory( text, textLength, fileName, lineNum );
	scan.SetFlags( DECL_LEXER_FLAGS );
	if( !scan.SkipUntilString( "{" ) )
	{
		return false;
	}
	idToken tok;
	int depth = 0;
	bool sawDiffuseSlot = false;
	bool rejected = false;
	while( scan.ReadToken( &tok ) )
	{
		if( tok == "{" )
		{
			depth++;
			continue;
		}
		if( tok == "}" )
		{
			depth--;
			if( depth < 0 )
			{
				break;
			}
			continue;
		}
		if( depth == 0 )
		{
			if( !tok.Icmp( "diffuseSlot" ) )
			{
				idToken modeTok;
				if( scan.ReadTokenOnLine( &modeTok ) )
				{
					if( !modeTok.Icmp( "tint" ) || !modeTok.Icmp( "wear" ) || !modeTok.Icmp( "retroreflective" ) )
					{
						sawDiffuseSlot = true;
					}
					else if( !modeTok.Icmp( "none" ) )
					{
						sawDiffuseSlot = false;
					}
					if( modeTok == "{" || modeTok == "}" )
					{
						scan.UnreadToken( &modeTok );
					}
				}
			}
			else if( !tok.Icmp( "translucent" ) || !tok.Icmp( "unlit" ) || !tok.Icmp( "dualHeightBlend" ) || !tok.Icmp( "decalNormals" ) )
			{
				rejected = true;
			}
		}
		else if( depth == 1 && ( !tok.Icmp( "alphaTest" ) || !tok.Icmp( "_currentRender" ) ) )
		{
			rejected = true;
		}
		if( ( depth == 0 || depth == 1 ) && ( !tok.Icmp( "program" ) || !tok.Icmp( "vertexProgram" ) || !tok.Icmp( "fragmentProgram" ) ) )
		{
			idToken progTok;
			if( scan.ReadTokenOnLine( &progTok ) )
			{
				bool hhSimple = false, hhMask = false, hhVert = false, hhOther = false;
				ClassifyHeatHazeProgram( progTok, hhSimple, hhMask, hhVert, hhOther );
				if( !progTok.Icmp( "refract" ) || hhSimple || hhMask || hhVert )
				{
					rejected = true;
				}
				if( progTok == "{" || progTok == "}" )
				{
					scan.UnreadToken( &progTok );
				}
			}
		}
	}
	return sawDiffuseSlot && !rejected;
}

bool idMaterial::Parse( const char* text, const int textLength, bool allowBinaryVersion )
{
	idLexer	src;
	idToken	token;
	mtrParsingData_t parsingData;

	src.LoadMemory( text, textLength, GetFileName(), GetLineNum() );
	src.SetFlags( DECL_LEXER_FLAGS );
	src.SkipUntilString( "{" );

	// reset to the unparsed state
	CommonInit();

	memset( &parsingData, 0, sizeof( parsingData ) );
	parsingData.preScanDiffuseSlot = R_PreScanHasActiveDiffuseSlot( text, textLength, GetFileName(), GetLineNum() );
	parsingData.heatHazeCandidateStage = -1;
	parsingData.heatHazeOrigScrollU = -1;
	parsingData.heatHazeOrigScrollV = -1;
	parsingData.heatHazeOrigMagReg = -1;

	pd = &parsingData;	// this is only valid during parse

	// parse it
	ParseMaterial( src );

	// if we are doing an fs_copyfiles, also reference the editorImage
	if( cvarSystem->GetCVarInteger( "fs_copyFiles" ) )
	{
		GetEditorImage();
	}

	//
	// count non-lit stages
	numAmbientStages = 0;
	int i;
	for( i = 0 ; i < numStages ; i++ )
	{
		if( pd->parseStages[i].lighting == SL_AMBIENT )
		{
			numAmbientStages++;
		}
	}

	// Resolve deferred legacy heatHaze -> WP-J15 refract upgrade after all top-level keywords and stage sorting complete.
	if( pd->heatHazeCandidateStage >= 0 && pd->heatHazeCandidateStage < numStages
			&& pd->parseStages[pd->heatHazeCandidateStage].newStage != NULL )
	{
		const int candIdx = pd->heatHazeCandidateStage;
		newShaderStage_t* ns = pd->parseStages[candIdx].newStage;
#if !defined( DMAP )
		const bool refractAvailable = r_refract.GetBool() && R_UseHiZ();
#else
		const bool refractAvailable = false;
#endif
		const bool isCandidateSurface = ( GetSurfaceType() == SURFTYPE_GLASS )
										|| ( GetSurfaceType() == SURFTYPE_LIQUID )
										|| ( idStr::FindText( GetName(), "glass", false ) != -1 )
										|| ( idStr::FindText( GetName(), "water", false ) != -1 )
										|| ( idStr::FindText( GetName(), "vpice", false ) != -1 );
		const bool upgradeNow = r_heatHazeUpgrade.GetBool()
								&& refractAvailable
								&& !pd->heatHazeDisqualified
								&& !TestMaterialFlag( MF_REFRACT )
								&& refractStageIndex < 0
								&& deform == DFRM_NONE
								&& coverage == MC_TRANSLUCENT
								&& isCandidateSurface;
		if( upgradeNow )
		{
			const int origMagReg = pd->heatHazeOrigMagReg;
			float origMag = 0.5f;
			const bool dynamicMag = ( origMagReg >= 0 ) && ( origMagReg < EXP_REG_NUM_PREDEFINED || ( origMagReg < numRegisters && pd->registerIsTemporary[origMagReg] ) );
			if( !dynamicMag && origMagReg >= EXP_REG_NUM_PREDEFINED && origMagReg < numRegisters )
			{
				origMag = Max( 0.0f, pd->shaderRegisters[origMagReg] );
			}

			for( int p = 0; p < MAX_VERTEX_PARMS; p++ )
			{
				for( int k = 0; k < 4; k++ )
				{
					ns->vertexParms[p][k] = -1;
				}
			}

			const bool isWater = ( GetSurfaceType() == SURFTYPE_LIQUID ) || ( idStr::FindText( GetName(), "water", false ) != -1 );
			const bool isIce = ( idStr::FindText( GetName(), "vpice", false ) != -1 );
			const bool isFrosted = isIce || ( idStr::FindText( GetName(), "fridge", false ) != -1 );

			if( isWater )
			{
				ns->vertexParms[0][0] = GetExpressionConstant( 1.333f );
				ns->vertexParms[0][1] = GetExpressionConstant( 0.015f );
				ns->vertexParms[0][2] = GetExpressionConstant( 0.0f );
				ns->vertexParms[0][3] = dynamicMag
										? EmitOp( origMagReg, GetExpressionConstant( 0.45f ), OP_TYPE_MULTIPLY )
										: GetExpressionConstant( idMath::ClampFloat( 0.35f, 1.0f, origMag * 0.45f ) );
				ns->vertexParms[1][0] = GetExpressionConstant( 0.008f );
				ns->vertexParms[1][1] = GetExpressionConstant( 0.002f );
				ns->vertexParms[1][2] = GetExpressionConstant( 0.001f );
				ns->vertexParms[1][3] = GetExpressionConstant( 0.0f );
				ns->vertexParms[2][0] = GetExpressionConstant( 12.0f );
				ns->vertexParms[2][1] = GetExpressionConstant( 32.0f );
				ns->vertexParms[2][2] = GetExpressionConstant( 1.0f );
			}
			else if( isIce )
			{
				ns->vertexParms[0][0] = GetExpressionConstant( 1.309f );
				ns->vertexParms[0][1] = GetExpressionConstant( 0.025f );
				ns->vertexParms[0][2] = GetExpressionConstant( 8.0f );
				ns->vertexParms[0][3] = dynamicMag
										? EmitOp( origMagReg, GetExpressionConstant( 0.9f ), OP_TYPE_MULTIPLY )
										: GetExpressionConstant( idMath::ClampFloat( 0.45f, 1.1f, origMag * 0.9f ) );
				ns->vertexParms[1][0] = GetExpressionConstant( 0.015f );
				ns->vertexParms[1][1] = GetExpressionConstant( 0.005f );
				ns->vertexParms[1][2] = GetExpressionConstant( 0.0f );
				ns->vertexParms[1][3] = GetExpressionConstant( 0.05f );
			}
			else
			{
				ns->vertexParms[0][0] = GetExpressionConstant( 1.5f );
				ns->vertexParms[0][1] = GetExpressionConstant( 0.02f );
				ns->vertexParms[0][2] = GetExpressionConstant( dynamicMag ? 6.0f : idMath::ClampFloat( 5.0f, 12.0f, origMag * 12.0f ) );
				ns->vertexParms[0][3] = dynamicMag
										? EmitOp( origMagReg, GetExpressionConstant( 1.5f ), OP_TYPE_MULTIPLY )
										: GetExpressionConstant( idMath::ClampFloat( 0.60f, 1.15f, origMag * 1.5f ) );
				ns->vertexParms[1][3] = GetExpressionConstant( isFrosted ? 0.08f : 0.0f );
			}

			if( pd->heatHazeOrigScrollU >= 0 )
			{
				ns->vertexParms[3][0] = pd->heatHazeOrigScrollU;
			}
			if( pd->heatHazeOrigScrollV >= 0 )
			{
				ns->vertexParms[3][1] = pd->heatHazeOrigScrollV;
			}

			for( int p = 0; p < 4; p++ )
			{
				for( int k = 0; k < 4; k++ )
				{
					if( ns->vertexParms[p][k] < 0 )
					{
						ns->vertexParms[p][k] = GetExpressionConstant( s_refractDefaults[p][k] );
					}
				}
			}
			ns->numVertexParms = Max( ns->numVertexParms, 4 );
			ns->vertexProgram = -1;
			ns->fragmentProgram = -1;
			ns->glslProgram = -1;
			ns->glslProgramSkinned = -1;

			refractStageIndex = ( short )candIdx;
			SetMaterialFlag( MF_REFRACT );
			SetMaterialFlag( MF_NOSHADOWS );

			const int fReg = ns->vertexParms[1][3];
			const bool dynamicOrPosFrost = ( fReg < EXP_REG_NUM_PREDEFINED )
										   || ( fReg < MAX_EXPRESSION_REGISTERS && ( pd->registerIsTemporary[fReg] || pd->shaderRegisters[fReg] > 0.0f ) );
			if( pd->heatHazeStageUsesFrost || dynamicOrPosFrost )
			{
				refractUsesFrost = true;
			}
		}
		else
		{
			ns->vertexProgram = 0;
			ns->fragmentProgram = 0;
			ns->glslProgram = -1;
			ns->glslProgramSkinned = -1;
#if !defined( DMAP )
			const char* usePushConstants = renderProgManager.layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_INGAME].pcEnabled ? "1" : "0";
			const char* usePushConstantsSkinned = renderProgManager.layoutTypeAttributes[BINDING_LAYOUT_POST_PROCESS_INGAME_SKINNED].pcEnabled ? "1" : "0";
			CompileLegacyPostProgram( GetName(), pd->heatHazeVertProg, pd->heatHazeFragProg, usePushConstants, usePushConstantsSkinned, *ns );
#endif
		}
	}

	// WP-J15 ( Wave 4C ): derive liquid refraction mode from SURFTYPE_LIQUID (parsed by CheckSurfaceParm)
	// so retail non-refract materials using 'liquid' keep SURFTYPE_LIQUID untouched, and validate exclusions.
	if( TestMaterialFlag( MF_REFRACT ) )
	{
		if( ( surfaceFlags & SURF_TYPE_MASK ) == SURFTYPE_LIQUID )
		{
			refractIsLiquid = true;
		}
		if( sort == SS_SUBVIEW )
		{
			sort = SS_MEDIUM;
		}
		if( TestMaterialFlag( MF_PPR ) )
		{
			common->Warning( "material '%s': 'program refract' is mutually exclusive with 'ppr'%s; ignored", GetName(), ( GetSurfaceType() != SURFTYPE_GLASS && TestMaterialFlag( MF_SSR ) ) ? "/'ssr'" : "" );
			ClearMaterialFlag( MF_PPR );
			if( GetSurfaceType() != SURFTYPE_GLASS )
			{
				ClearMaterialFlag( MF_SSR );
			}
		}
		else if( TestMaterialFlag( MF_SSR ) && GetSurfaceType() != SURFTYPE_GLASS )
		{
			common->Warning( "material '%s': 'program refract' is mutually exclusive with 'ssr'; 'ssr' ignored", GetName() );
			ClearMaterialFlag( MF_SSR );
		}
		if( TestMaterialFlag( MF_DUAL_LAYER ) || TestMaterialFlag( MF_DECAL_NORMALS ) )
		{
			common->Warning( "material '%s': 'program refract' is mutually exclusive with 'dualHeightBlend'/'decalNormals'; ignored", GetName() );
			ClearMaterialFlag( MF_DUAL_LAYER );
			ClearMaterialFlag( MF_DECAL_NORMALS );
		}
	}

	// see if there is a subview stage
	if( sort == SS_SUBVIEW )
	{
		hasSubview = true;
	}
	else
	{
		hasSubview = false;
		for( i = 0 ; i < numStages ; i++ )
		{
			if( pd->parseStages[i].texture.dynamic )
			{
				hasSubview = true;
			}
		}
	}

	// automatically determine coverage if not explicitly set
	if( coverage == MC_BAD )
	{
		// automatically set MC_TRANSLUCENT if we don't have any interaction stages and
		// the first stage is blended and not an alpha test mask or a subview
		if( !numStages )
		{
			// non-visible; shadowProxy still participates in shadow casting
			coverage = IsShadowProxy() ? MC_OPAQUE : MC_TRANSLUCENT;
		}
		else if( numStages != numAmbientStages )
		{
			// we have an interaction draw
			coverage = MC_OPAQUE;
		}
		else if(
			( pd->parseStages[0].drawStateBits & GLS_DSTBLEND_BITS ) != GLS_DSTBLEND_ZERO ||
			( pd->parseStages[0].drawStateBits & GLS_SRCBLEND_BITS ) == GLS_SRCBLEND_DST_COLOR ||
			( pd->parseStages[0].drawStateBits & GLS_SRCBLEND_BITS ) == GLS_SRCBLEND_ONE_MINUS_DST_COLOR ||
			( pd->parseStages[0].drawStateBits & GLS_SRCBLEND_BITS ) == GLS_SRCBLEND_DST_ALPHA ||
			( pd->parseStages[0].drawStateBits & GLS_SRCBLEND_BITS ) == GLS_SRCBLEND_ONE_MINUS_DST_ALPHA
		)
		{
			// blended with the destination
			coverage = MC_TRANSLUCENT;
		}
		else
		{
			coverage = MC_OPAQUE;
		}
	}

	if( TestMaterialFlag( MF_REFRACT ) )
	{
		coverage = MC_TRANSLUCENT;
	}

	// Unified Source-caliber + 3D volumetric architectural glass classifier.
	// Unconditional metadata classification enables live r_glassPbr 0/1 toggling without reloadDecls.
	if( !refractIsLiquid
			&& !refractHasMirror
			&& !TestMaterialFlag( MF_PPR )
			&& coverage == MC_TRANSLUCENT
			&& deform == DFRM_NONE
			&& numStages <= 32
			&& GetSurfaceType() != SURFTYPE_LIQUID
			&& idStr::FindText( GetName(), "vpice", false ) == -1 )
	{
		int maskStage = -1;
		int reflectStage = -1;
		int filterStage = -1;
		int diffuseStage = -1;
		idImage* rmaoSpecImg = NULL;
		for( i = 0; i < numStages; i++ )
		{
			const shaderStage_t& st = pd->parseStages[i];
			if( st.lighting == SL_AMBIENT && st.newStage == NULL )
			{
				if( maskStage < 0 && ( st.drawStateBits & GLS_COLORMASK ) == GLS_COLORMASK && st.texture.image != NULL )
				{
					maskStage = i;
				}
				if( reflectStage < 0
						&& ( st.texture.texgen == TG_REFLECT_CUBE || st.texture.texgen == TG_REFLECT_CUBE2 )
						&& ( st.drawStateBits & GLS_SRCBLEND_BITS ) == GLS_SRCBLEND_DST_ALPHA )
				{
					reflectStage = i;
				}
				if( filterStage < 0
						&& st.texture.texgen == TG_EXPLICIT
						&& ( st.drawStateBits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ZERO )
						&& st.texture.image != NULL )
				{
					filterStage = i;
				}
			}
			else if( st.lighting == SL_DIFFUSE && st.newStage == NULL && diffuseStage < 0 && st.texture.image != NULL )
			{
				diffuseStage = i;
			}
			else if( st.lighting == SL_SPECULAR && st.newStage == NULL && rmaoSpecImg == NULL && st.texture.image != NULL
					 && idStr::FindText( st.texture.image->GetName(), "_rmao", false ) != -1 )
			{
				rmaoSpecImg = st.texture.image;
			}
		}

		const bool isPatternA = TestMaterialFlag( MF_REFRACT ) && refractStageIndex >= 0 && refractStageIndex < numStages
								&& pd->parseStages[refractStageIndex].newStage != NULL;
		const bool isPatternB = !TestMaterialFlag( MF_REFRACT )
								&& ( GetSurfaceType() == SURFTYPE_GLASS || idStr::FindText( GetName(), "glass", false ) != -1 );

		if( maskStage >= 0 && reflectStage >= 0 && ( isPatternA || isPatternB ) )
		{
			SetMaterialFlag( MF_GLASS_PBR );
			glassPbrParms.hasRefractStage = isPatternA;
			glassPbrParms.primaryStage = ( int8 )( isPatternA ? refractStageIndex : reflectStage );
			glassPbrParms.collapsedStageMask = ( 1u << ( uint32 )maskStage ) | ( 1u << ( uint32 )reflectStage );
			if( !isPatternA && pd->heatHazeCandidateStage >= 0 && pd->heatHazeCandidateStage < numStages && pd->heatHazeCandidateStage < 32 )
			{
				glassPbrParms.collapsedStageMask |= ( 1u << ( uint32 )pd->heatHazeCandidateStage );
			}
			if( filterStage >= 0 )
			{
				glassPbrParms.collapsedStageMask |= ( 1u << ( uint32 )filterStage );
				glassPbrParms.dirtMode = GLASS_DIRT_FILTER;
				glassPbrParms.dirtImage = pd->parseStages[filterStage].texture.image;
				glassPbrParms.dirtStageIndex = ( int8 )filterStage;
			}
			else if( diffuseStage >= 0 )
			{
				glassPbrParms.collapsedStageMask |= ( 1u << ( uint32 )diffuseStage );
				glassPbrParms.dirtMode = GLASS_DIRT_DIFFUSE;
				glassPbrParms.dirtImage = pd->parseStages[diffuseStage].texture.image;
				glassPbrParms.dirtStageIndex = ( int8 )diffuseStage;
			}
			glassPbrParms.tintStageIndex = ( int8 )reflectStage;
			glassPbrParms.useVertexColor = ( pd->parseStages[reflectStage].vertexColor != SVC_IGNORE ) || pd->heatHazeWasVertex;

			idImage* reflectImg = pd->parseStages[reflectStage].texture.image;
			if( reflectImg != NULL )
			{
				const char* cubeName = reflectImg->GetName();
				if( idStr::FindText( cubeName, "env/gen", false ) == -1
						&& idStr::FindText( cubeName, "env/bland", false ) == -1
						&& !TestMaterialFlag( MF_SSR ) )
				{
					glassPbrParms.useCustomCube = true;
					glassPbrParms.customCubeImage = reflectImg;
				}
			}

			const newShaderStage_t* refrNs = isPatternA ? pd->parseStages[refractStageIndex].newStage : NULL;
			auto ReadConstReg = [&]( int reg, float fallback ) -> float
			{
				if( reg >= EXP_REG_NUM_PREDEFINED && reg < numRegisters && !pd->registerIsTemporary[reg] )
				{
					return pd->shaderRegisters[reg];
				}
				return fallback;
			};
			const float authThick = ( refrNs != NULL && refrNs->numVertexParms >= 1 ) ? Max( 0.0f, ReadConstReg( refrNs->vertexParms[0][2], 6.0f ) ) : 0.0f;
			const float authNormScale = ( refrNs != NULL && refrNs->numVertexParms >= 1 ) ? idMath::ClampFloat( 0.25f, 1.25f, ReadConstReg( refrNs->vertexParms[0][3], 0.75f ) ) : 0.0f;
			idImage* refrNorm = ( refrNs != NULL ) ? refrNs->fragmentProgramImages[1] : NULL;
			const char* normName = ( refrNorm != NULL ) ? refrNorm->GetName() : "";
			if( !isPatternA )
			{
				glassPbrParms.normalRegime = GLASS_NORM_NONE;
				glassPbrParms.normalImage = NULL;
				glassPbrParms.slabThickness = 0.28f;
				glassPbrParms.refractThickness = 0.0f;
				glassPbrParms.ior = 1.515f;
				glassPbrParms.dispersion = 0.0f;
				glassPbrParms.normalScale = 0.0f;
			}
			else if( idStr::Icmp( normName, "textures/sfx/vp1" ) == 0 || !idStr::Icmpn( normName, "textures/sfx/vp1.", 17 ) )
			{
				glassPbrParms.normalRegime = GLASS_NORM_VP1_ARCH;
				glassPbrParms.normalImage = refrNorm;
				glassPbrParms.normalStageIndex = ( int8 )refractStageIndex;
				glassPbrParms.slabThickness = 0.28f;
				glassPbrParms.refractThickness = idMath::ClampFloat( 5.0f, 10.0f, authThick );
				glassPbrParms.ior = 1.515f;
				glassPbrParms.dispersion = 0.004f;
				glassPbrParms.normalScale = idMath::ClampFloat( 0.58f, 0.85f, authNormScale );
			}
			else if( idStr::FindText( normName, "breakyglass", false ) != -1 || idStr::FindText( GetName(), "breakyglass", false ) != -1 )
			{
				glassPbrParms.normalRegime = GLASS_NORM_CRACK_SHARD;
				glassPbrParms.normalImage = refrNorm;
				glassPbrParms.normalStageIndex = ( int8 )refractStageIndex;
				glassPbrParms.slabThickness = 0.65f;
				glassPbrParms.refractThickness = idMath::ClampFloat( 4.0f, 12.0f, authThick );
				glassPbrParms.ior = 1.52f;
				glassPbrParms.dispersion = 0.022f;
				glassPbrParms.normalScale = Max( 0.72f, authNormScale );
			}
			else
			{
				glassPbrParms.normalRegime = GLASS_NORM_CUSTOM_WARP;
				glassPbrParms.normalImage = refrNorm;
				glassPbrParms.normalStageIndex = ( int8 )refractStageIndex;
				glassPbrParms.slabThickness = 0.50f;
				glassPbrParms.refractThickness = idMath::ClampFloat( 4.0f, 12.0f, authThick );
				glassPbrParms.ior = 1.515f;
				glassPbrParms.dispersion = 0.012f;
				glassPbrParms.normalScale = Max( 0.45f, authNormScale );
			}

			glassPbrParms.maskImage = pd->parseStages[maskStage].texture.image;
			glassPbrParms.maskStageIndex = ( int8 )maskStage;
			if( rmaoSpecImg != NULL )
			{
				glassPbrParms.maskEncoding = GLASS_MASK_RMAO;
				glassPbrParms.maskImage = rmaoSpecImg;
			}
			else if( glassPbrParms.normalRegime == GLASS_NORM_CRACK_SHARD
					 || ( glassPbrParms.maskImage != NULL && idStr::FindText( glassPbrParms.maskImage->GetName(), "breakyglass", false ) != -1 )
					 || idStr::FindText( GetName(), "breakyglass", false ) != -1 )
			{
				glassPbrParms.maskEncoding = GLASS_MASK_CRACK_ALPHA;
			}
			else
			{
				glassPbrParms.maskEncoding = GLASS_MASK_MAKEALPHA;
			}

			if( isPatternA && MAX_FRAGMENT_IMAGES > 2 && pd->parseStages[refractStageIndex].newStage->fragmentProgramImages[2] != NULL )
			{
				glassPbrParms.vertexMaskImage = pd->parseStages[refractStageIndex].newStage->fragmentProgramImages[2];
			}

			if( isPatternA )
			{
				// A-P1: only enable FrostPass when the Pattern-A glass actually has a frost/mask/dirt/roughness source (skip plain clear glass).
				const bool hasNonTrivialMask = ( glassPbrParms.maskImage != NULL )
											   && ( glassPbrParms.maskImage != globalImages->blackImage )
											   && ( glassPbrParms.maskImage != globalImages->whiteImage )
											   && ( glassPbrParms.maskImage != globalImages->flatNormalMap )
											   && ( glassPbrParms.maskImage != globalImages->defaultImage );
				const bool hasFrostSource = ( glassPbrParms.maskEncoding == GLASS_MASK_RMAO )
											|| ( glassPbrParms.maskEncoding == GLASS_MASK_CRACK_ALPHA )
											|| ( glassPbrParms.dirtMode != GLASS_DIRT_NONE && glassPbrParms.dirtImage != NULL )
											|| ( glassPbrParms.maskEncoding == GLASS_MASK_MAKEALPHA && hasNonTrivialMask )
											|| ( glassPbrParms.baseRoughness > 0.15f );
				if( hasFrostSource )
				{
					refractUsesFrost = true;
				}
			}
		}
	}

	if( TestMaterialFlag( MF_REFRACT ) && !TestMaterialFlag( MF_GLASS_PBR )
			&& refractStageIndex >= 0 && refractStageIndex < numStages && pd->parseStages[refractStageIndex].newStage != NULL && !refractIsLiquid )
	{
		const newShaderStage_t* ns = pd->parseStages[refractStageIndex].newStage;
		const int thickReg = ns->vertexParms[0][2];
		const int waveReg = ns->vertexParms[2][0];
		const bool constZeroWave = ( waveReg >= EXP_REG_NUM_PREDEFINED && waveReg < numRegisters && !pd->registerIsTemporary[waveReg] && pd->shaderRegisters[waveReg] <= 0.0f );
		const bool constZeroThick = ( thickReg >= EXP_REG_NUM_PREDEFINED && thickReg < numRegisters && !pd->registerIsTemporary[thickReg] && pd->shaderRegisters[thickReg] <= 0.0f );
		if( constZeroWave && constZeroThick )
		{
			common->Warning( "material '%s': refract thickness 0 without 'liquid' or waves; clamping thickness to 0.5", GetName() );
		}
	}

	// translucent automatically implies noshadows
	if( coverage == MC_TRANSLUCENT )
	{
		SetMaterialFlag( MF_NOSHADOWS );
	}
	else if( !IsShadowProxy() )
	{
		// mark the contents as opaque
		contentFlags |= CONTENTS_OPAQUE;
	}

	// if we are translucent, draw with an alpha in the editor
	if( coverage == MC_TRANSLUCENT )
	{
		editorAlpha = 0.5;
	}
	else
	{
		editorAlpha = 1.0;
	}

	// the sorts can make reasonable defaults
	if( sort == SS_BAD )
	{
		if( TestMaterialFlag( MF_POLYGONOFFSET ) )
		{
			sort = SS_DECAL;
		}
		else if( coverage == MC_TRANSLUCENT )
		{
			sort = SS_MEDIUM;
		}
		else
		{
			sort = SS_OPAQUE;
		}
	}

	// anything that references _currentRender will automatically get sort = SS_POST_PROCESS
	// and coverage = MC_TRANSLUCENT

	for( i = 0 ; i < numStages ; i++ )
	{
		if( i == refractStageIndex )
		{
			continue;
		}
		shaderStage_t*	pStage = &pd->parseStages[i];
		if( pStage->texture.image == globalImages->originalCurrentRenderImage )
		{
			if( sort != SS_PORTAL_SKY )
			{
				sort = SS_POST_PROCESS;
				coverage = MC_TRANSLUCENT;
			}
			break;
		}
		if( pStage->newStage )
		{
			for( int j = 0 ; j < pStage->newStage->numFragmentProgramImages ; j++ )
			{
				if( pStage->newStage->fragmentProgramImages[j] == globalImages->originalCurrentRenderImage )
				{
					if( sort != SS_PORTAL_SKY )
					{
						sort = SS_POST_PROCESS;
						coverage = MC_TRANSLUCENT;
					}
					i = numStages;
					break;
				}
			}
		}
	}

	if( ( TestMaterialFlag( MF_REFRACT ) || TestMaterialFlag( MF_GLASS_PBR ) ) && ( sort < SS_FAR || sort >= SS_POST_PROCESS ) )
	{
		sort = SS_MEDIUM;
	}

	// set the drawStateBits depth flags
	for( i = 0 ; i < numStages ; i++ )
	{
		shaderStage_t*	pStage = &pd->parseStages[i];
		if( sort == SS_POST_PROCESS )
		{
			// post-process effects fill the depth buffer as they draw, so only the
			// topmost post-process effect is rendered
			pStage->drawStateBits |= GLS_DEPTHFUNC_LESS;
		}
		else if( coverage == MC_TRANSLUCENT || pStage->ignoreAlphaTest )
		{
			// translucent surfaces can extend past the exactly marked depth buffer
			pStage->drawStateBits |= GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK;
		}
		else
		{
			// opaque and perforated surfaces must exactly match the depth buffer,
			// which gets alpha test correct
			pStage->drawStateBits |= GLS_DEPTHFUNC_EQUAL | GLS_DEPTHMASK;
		}
	}

	// ---- TRACK J ( WP-J32 ): the mark on the first copy's two kinds of reader ( ReadsSceneCopy ): a portal sky with a
	// stage that reads _currentRender, which keeps its sort above and so is drawn before the copy for the post process;
	// and a reflect2 stage over a bump stage, the one stage the back end binds _currentRender for itself
	// ( PrepareStageTexturing ) ----
	{
		bool readsCurrent = false;
		for( i = 0 ; i < numStages ; i++ )
		{
			const shaderStage_t* pStage = &pd->parseStages[i];
			if( i == refractStageIndex )
			{
				continue;
			}
			readsCurrent |= ( pStage->texture.image == globalImages->originalCurrentRenderImage
							  || pStage->texture.image == globalImages->currentRenderImage );
			if( pStage->newStage )
			{
				for( int j = 0 ; j < pStage->newStage->numFragmentProgramImages ; j++ )
				{
					readsCurrent |= ( pStage->newStage->fragmentProgramImages[j] == globalImages->originalCurrentRenderImage
									  || pStage->newStage->fragmentProgramImages[j] == globalImages->currentRenderImage );
				}
			}
		}
		// ---- TRACK K ( WP-K6 ): the reflect2 stage reads WP-K5's chain now, not the copy. Review K-b ( Neon's K6 review, 1 ):
		// nor is a portal sky a reader of the first copy: it reads the sky room's view, which PlayerView captures into
		// _currentRender before the main view, and the first copy overwrote that capture with the main view's half-drawn frame.
		// No material reads the first copy any more; r_supersampleCopyAlways still makes it ( a test switch ) ----
		// ssrBloodStage / ssrGlassStage are computed below after all MF_SSR / MF_PPR flag clears.
		readsSceneCopy = false;
		readsCurrentRender = readsCurrent;
		// ---- TRACK K end ----
	}
	// ---- END TRACK J ----

	// ---- WP-PPR0 ( Wave 3C ): ppr takes precedence over ssr; opaque ppr needs 1 interaction, translucent allows 0 or 1 ----
	if( TestMaterialFlag( MF_PPR ) && TestMaterialFlag( MF_SSR ) )
	{
		common->Warning( "material '%s': the keyword 'ppr' replaces 'ssr'; 'ssr' ignored", GetName() );
		ClearMaterialFlag( MF_SSR );
	}
	if( TestMaterialFlag( MF_PPR ) )
	{
		int counts[3] = { 0, 0, 0 };
		for( i = 0 ; i < numStages ; i++ )
		{
			counts[0] += ( pd->parseStages[i].lighting == SL_BUMP ) ? 1 : 0;
			counts[1] += ( pd->parseStages[i].lighting == SL_DIFFUSE ) ? 1 : 0;
			counts[2] += ( pd->parseStages[i].lighting == SL_SPECULAR ) ? 1 : 0;
		}
		if( counts[0] > 1 || counts[1] > 1 || counts[2] > 1 )
		{
			common->Warning( "material '%s': the keyword 'ppr' needs at most one interaction ( %i bump, %i diffuse, %i specular stages ); ignored", GetName(), counts[0], counts[1], counts[2] );
			ClearMaterialFlag( MF_PPR );
		}
		else if( coverage != MC_TRANSLUCENT && counts[0] + counts[1] + counts[2] == 0 )
		{
			common->Warning( "material '%s': the keyword 'ppr' on an opaque surface needs at least one lit stage; ignored", GetName() );
			ClearMaterialFlag( MF_PPR );
		}
	}
	// ---- END WP-PPR0 ----

	// ---- TRACK K ( WP-K4 ): a translucent surface is not in the G-buffer, so the word does nothing there
	// ( R_LinkDrawSurfToView never flags a view for it ). A material of several interactions has a roughness each, which
	// one G-buffer value cannot hold ( and the forward lists take only materials of one interaction ): the word is
	// dropped there, with a warning ----
	if( TestMaterialFlag( MF_SSR ) && coverage == MC_TRANSLUCENT )
	{
		if( GetSurfaceType() != SURFTYPE_GLASS )
		{
			common->Warning( "material '%s': the keyword 'ssr' does nothing on a translucent material", GetName() );
		}
	}
	else if( TestMaterialFlag( MF_SSR ) )
	{
		// a second bump, diffuse or specular stage starts a second interaction ( AmbientPass ), and a material without any
		// is not lit: neither has one roughness the G-buffer can hold ( Neon's review, 1 )
		int counts[3] = { 0, 0, 0 };
		for( i = 0 ; i < numStages ; i++ )
		{
			counts[0] += ( pd->parseStages[i].lighting == SL_BUMP ) ? 1 : 0;
			counts[1] += ( pd->parseStages[i].lighting == SL_DIFFUSE ) ? 1 : 0;
			counts[2] += ( pd->parseStages[i].lighting == SL_SPECULAR ) ? 1 : 0;
		}
		if( counts[0] > 1 || counts[1] > 1 || counts[2] > 1 )
		{
			common->Warning( "material '%s': the keyword 'ssr' needs one interaction ( %i bump, %i diffuse, %i specular stages ); ignored", GetName(), counts[0], counts[1], counts[2] );
			ClearMaterialFlag( MF_SSR );
		}
		else if( counts[0] + counts[1] + counts[2] == 0 )
		{
			common->Warning( "material '%s': the keyword 'ssr' does nothing on a material with no lit stage; ignored", GetName() );
			ClearMaterialFlag( MF_SSR );
		}
	}
	// ---- TRACK K end ----

	// ---- WP-RETRO ( Wave 1A ): the retro lobe and the screen-space reflections both claim the specular: a retro
	// material keeps its lobe and loses "ssr" / "ppr" ----
	if( TestMaterialFlag( MF_RETROREFLECTIVE ) && retroWeight > 0.0f && ( TestMaterialFlag( MF_SSR ) || TestMaterialFlag( MF_PPR ) ) )
	{
		common->Warning( "material '%s': the keyword 'retroreflective' replaces the specular the keywords 'ssr'/'ppr' reflect; 'ssr'/'ppr' ignored", GetName() );
		ClearMaterialFlag( MF_SSR );
		ClearMaterialFlag( MF_PPR );
	}
	// ---- END WP-RETRO ----

	// ---- WP-DL0 ( Wave 3D ): dual-layer Form (c) validation ( opaque/perforated 1-interaction Forward+ only; SSR allowed ) ----
	if( TestMaterialFlag( MF_DUAL_LAYER ) )
	{
		bool dualLayerOk = true;
		const bool retroActive = TestMaterialFlag( MF_RETROREFLECTIVE ) && retroWeight > 0.0f;
		if( coverage == MC_TRANSLUCENT || TestMaterialFlag( MF_UNLIT ) || TestMaterialFlag( MF_DECAL_NORMALS ) || TestMaterialFlag( MF_PPR ) || retroActive )
		{
			common->Warning( "material '%s': dual-layer PBR requires an opaque/perforated lit material without 'ppr', 'decalNormals', or 'retroreflective'; ignored", GetName() );
			dualLayerOk = false;
		}
		else
		{
			int counts[3] = { 0, 0, 0 };
			for( i = 0; i < numStages; i++ )
			{
				counts[0] += ( pd->parseStages[i].lighting == SL_BUMP ) ? 1 : 0;
				counts[1] += ( pd->parseStages[i].lighting == SL_DIFFUSE ) ? 1 : 0;
				counts[2] += ( pd->parseStages[i].lighting == SL_SPECULAR ) ? 1 : 0;
			}
			if( counts[0] > 1 || counts[1] > 1 || counts[2] > 1 || ( counts[0] + counts[1] + counts[2] == 0 ) )
			{
				common->Warning( "material '%s': dual-layer PBR needs one Layer-A interaction ( %i bump, %i diffuse, %i specular ); ignored", GetName(), counts[0], counts[1], counts[2] );
				dualLayerOk = false;
			}
			else if( deform != DFRM_NONE || !R_EvaluateCanForwardList( pd->parseStages, numStages, pd->shaderOps, numOps, pd->shaderRegisters, numRegisters ) )
			{
				common->Warning( "material '%s': dual-layer PBR requires Forward+-eligible single-interaction Layer A without deform or Layer-A vertexColor/texmatrix; ignored", GetName() );
				dualLayerOk = false;
			}
		}
		if( !dualLayerOk )
		{
			ClearMaterialFlag( MF_DUAL_LAYER );
			dualLayer.bumpImage = NULL;
			dualLayer.diffuseImage = NULL;
			dualLayer.specularImage = NULL;
		}
		else
		{
			SetMaterialFlag( MF_FORWARD );
#if !defined( DMAP )
			if( dualLayer.bumpImage == NULL )
			{
				dualLayer.bumpImage = globalImages->flatNormalMap;
			}
			if( dualLayer.diffuseImage == NULL )
			{
				dualLayer.diffuseImage = globalImages->whiteImage;
			}
			if( dualLayer.specularImage == NULL || dualLayer.specularImage == globalImages->blackImage )
			{
				dualLayer.specularImage = globalImages->defaultRmaoImage;
				dualLayer.specularColor.Zero();
			}
#endif
		}
	}
	// ---- END WP-DL0 ----

	// ---- WP-SLOT ( Wave 4A ): validate parsed "slot <offset|pom|curvature|caustics|sss>" usage ----
	if( slotMode != SLOT_NONE )
	{
		if( coverage == MC_TRANSLUCENT || TestMaterialFlag( MF_UNLIT ) || TestMaterialFlag( MF_DUAL_LAYER ) || TestMaterialFlag( MF_DECAL_NORMALS ) )
		{
			common->Warning( "material '%s': 'slot' requires an opaque/perforated lit PBR material without 'unlit', 'dualHeightBlend', or 'decalNormals'; ignored", GetName() );
			slotMode = SLOT_NONE;
			slotParms.Zero();
		}
		else if( ( ( slotMode == SLOT_OFFSET || slotMode == SLOT_POM || slotMode == SLOT_CAUSTICS || slotMode == SLOT_SSS ) && slotParms.x <= 0.0f ) ||
			( slotMode == SLOT_CURVATURE && slotParms.x <= 0.0f && slotParms.y <= 0.0f ) )
		{
			slotMode = SLOT_NONE;
			slotParms.Zero();
		}
		else
		{
			bool anyAlphaTest = false;
			bool anyPbrMatrix = false;
#if !defined( DMAP )
			bool hasRmaodSpec = false;
#endif
			for( i = 0; i < numStages; i++ )
			{
				const shaderStage_t& ss = pd->parseStages[i];
				if( ss.hasAlphaTest )
				{
					anyAlphaTest = true;
				}
				if( ( ss.lighting == SL_BUMP || ss.lighting == SL_DIFFUSE || ss.lighting == SL_SPECULAR ) && ss.texture.hasMatrix )
				{
					anyPbrMatrix = true;
				}
#if !defined( DMAP )
				if( ss.lighting == SL_SPECULAR && ss.texture.image != NULL && ss.texture.image->GetUsage() == TD_SPECULAR_PBR_RMAOD )
				{
					hasRmaodSpec = true;
				}
#endif
			}
#if !defined( DMAP )
			if( !hasRmaodSpec )
			{
				common->Warning( "material '%s': 'slot' requires a TD_SPECULAR_PBR_RMAOD specularMap/rmaodmap stage; ignored", GetName() );
				slotMode = SLOT_NONE;
				slotParms.Zero();
			}
#endif
			if( ( slotMode == SLOT_POM || slotMode == SLOT_OFFSET ) &&
				( anyAlphaTest || anyPbrMatrix || sort == SS_DECAL || TestMaterialFlag( MF_POLYGONOFFSET ) || pd->hasDecalInfo ) )
			{
				common->Warning( "material '%s': 'slot %s' cannot be used on alphaTested surfaces, decals, or textured stages with stage transforms; ignored",
					GetName(), ( slotMode == SLOT_POM ) ? "pom" : "offset" );
				slotMode = SLOT_NONE;
				slotParms.Zero();
			}
			if( slotMode != SLOT_NONE )
			{
				if( slotMode >= SLOT_OFFSET && slotMode <= SLOT_CAUSTICS )
				{
					SetMaterialFlag( MF_SLOT );
				}
				if( slotMode == SLOT_CAUSTICS )
				{
					SetMaterialFlag( MF_CAUSTICS );
				}
			}
		}
	}
	// ---- END WP-SLOT ----

	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): validate subsurface / transmission / slot sss usage ----
	if( TestMaterialFlag( MF_REFRACT ) && ( hasSubsurface || ( transClass >= TRANS_SKIN && transClass <= TRANS_THIN ) || slotMode == SLOT_SSS ) )
	{
		common->Warning( "material '%s': 'program refract' is mutually exclusive with 'subsurface', body transmission, and 'slot sss'; ignored", GetName() );
		hasSubsurface = false;
		memset( &sssProfile, 0, sizeof( sssProfile ) );
		if( transClass != TRANS_GLASS )
		{
			transClass = TRANS_NONE;
			transStrength = 0.0f;
			transThickness = 0.0f;
		}
		if( slotMode == SLOT_SSS )
		{
			slotMode = SLOT_NONE;
			slotParms.Zero();
		}
		ClearMaterialFlag( MF_SSS );
	}
	if( hasSubsurface || transClass != TRANS_NONE || slotMode == SLOT_SSS )
	{
		bool refractGlassUnlitOnly = false;
		if( hasSubsurface || transClass != TRANS_NONE )
		{
			int sssCounts[3] = { 0, 0, 0 };
			for( i = 0; i < numStages; i++ )
			{
				sssCounts[0] += ( pd->parseStages[i].lighting == SL_BUMP ) ? 1 : 0;
				sssCounts[1] += ( pd->parseStages[i].lighting == SL_DIFFUSE ) ? 1 : 0;
				sssCounts[2] += ( pd->parseStages[i].lighting == SL_SPECULAR ) ? 1 : 0;
			}
			const int litCount = sssCounts[0] + sssCounts[1] + sssCounts[2];
			const bool allowRefractUnlitGlass = TestMaterialFlag( MF_REFRACT ) && transClass == TRANS_GLASS && !hasSubsurface && litCount == 0
												&& !TestMaterialFlag( MF_DUAL_LAYER ) && !TestMaterialFlag( MF_DECAL_NORMALS );
			if( allowRefractUnlitGlass )
			{
				refractGlassUnlitOnly = true;
			}
			const bool invalidLitLayout = TestMaterialFlag( MF_UNLIT ) || TestMaterialFlag( MF_DUAL_LAYER ) || TestMaterialFlag( MF_DECAL_NORMALS )
										  || sssCounts[0] > 1 || sssCounts[1] > 1 || sssCounts[2] > 1
										  || ( litCount == 0 && !allowRefractUnlitGlass );
			if( invalidLitLayout )
			{
				common->Warning( "material '%s': subsurface/transmission requires a single-interaction lit material without 'unlit', 'dualHeightBlend', or 'decalNormals'; ignored", GetName() );
				hasSubsurface = false;
				memset( &sssProfile, 0, sizeof( sssProfile ) );
				transClass = TRANS_NONE;
				transStrength = 0.0f;
				transThickness = 0.0f;
			}
			else
			{
				if( ( hasSubsurface || ( transClass >= TRANS_SKIN && transClass <= TRANS_THIN ) )
						&& ( coverage == MC_TRANSLUCENT || !SurfaceCastsShadow() ) )
				{
					common->Warning( "material '%s': body subsurface/transmission requires an opaque/perforated shadow-casting material; ignored", GetName() );
					hasSubsurface = false;
					memset( &sssProfile, 0, sizeof( sssProfile ) );
					if( transClass != TRANS_GLASS )
					{
						transClass = TRANS_NONE;
						transStrength = 0.0f;
						transThickness = 0.0f;
					}
				}
				if( transClass == TRANS_GLASS && SurfaceCastsShadow() )
				{
					common->Warning( "material '%s': 'transmission glass' requires 'noshadows'; ignored", GetName() );
					transClass = TRANS_NONE;
					transStrength = 0.0f;
					transThickness = 0.0f;
				}
			}
		}

		if( ( hasSubsurface || transClass != TRANS_NONE || slotMode == SLOT_SSS ) && !refractGlassUnlitOnly )
		{
			if( slotMode >= SLOT_OFFSET && slotMode <= SLOT_CAUSTICS )
			{
				common->Warning( "material '%s': 'slot' mode conflicts with subsurface/transmission; non-sss slot ignored", GetName() );
				if( slotMode == SLOT_CAUSTICS && causticSurfaceAmp <= 0.0f )
				{
					ClearMaterialFlag( MF_CAUSTICS );
				}
				slotMode = SLOT_NONE;
				slotParms.Zero();
				ClearMaterialFlag( MF_SLOT );
			}
			if( TestMaterialFlag( MF_SSR ) || TestMaterialFlag( MF_PPR ) )
			{
				common->Warning( "material '%s': subsurface/transmission is mutually exclusive with 'ssr'/'ppr'; 'ssr'/'ppr' ignored", GetName() );
				ClearMaterialFlag( MF_SSR );
				ClearMaterialFlag( MF_PPR );
			}
			SetMaterialFlag( MF_SSS );
			SetMaterialFlag( MF_FORWARD );
		}
		else
		{
			ClearMaterialFlag( MF_SSS );
		}
	}
	// ---- END WP-SSS0/1 + WP-J14 ----

	// ---- TRACK K ( WP-K6 ): compute ssrBloodStage and ssrGlassStage AFTER all MF_SSR / MF_PPR clears
	// ( ppr precedence, retroreflective, subsurface/transmission ) so cleared flags never mismatch IsGlassSsr() ----
	{
		bool hasBump = false;
		bool hasReflect = false;
		bool hasReflect2 = false;
		for( i = 0; i < numStages; i++ )
		{
			const shaderStage_t* pStage = &pd->parseStages[i];
			hasBump |= ( pStage->lighting == SL_BUMP );
			hasReflect |= ( pStage->lighting == SL_AMBIENT && pStage->texture.texgen == TG_REFLECT_CUBE );
			hasReflect2 |= ( pStage->lighting == SL_AMBIENT && pStage->texture.texgen == TG_REFLECT_CUBE2 );
		}
		const bool glassSsr = IsGlassSsr() && !TestMaterialFlag( MF_PPR );
		ssrBloodStage = !glassSsr && hasReflect2 && hasBump;
		ssrGlassStage = glassSsr && ( hasReflect || hasReflect2 );
	}
	// ---- TRACK K end ----

	// ---- WP-BC7-SLOTS ( Stage 2 ): validate metallic / diffuseSlot / specSlot against the final material ----
	{
		bool anyAlphaTest = false;
		bool hasDiffuseStage = false;
		bool hasSpecStage = false;
		for( i = 0; i < numStages; i++ )
		{
			const shaderStage_t& ss = pd->parseStages[i];
			// ParseStage moves an alphaTest diffuse's test onto a synthetic SL_COVERAGE copy ( hasAlphaTest false on the
			// diffuse stage itself ), so the coverage stage is what marks the cutout
			if( ss.hasAlphaTest || ss.lighting == SL_COVERAGE )
			{
				anyAlphaTest = true;
			}
			if( ss.lighting == SL_DIFFUSE )
			{
				hasDiffuseStage = true;
			}
			if( ss.lighting == SL_SPECULAR )
			{
				hasSpecStage = true;
			}
		}
		const bool anySlotKeyword = diffuseSlotMode != DIFFUSE_SLOT_NONE || specGSlotMode != SPEC_G_SLOT_METALLIC || metallicOverride >= 0.0f;
		if( anySlotKeyword && ( coverage == MC_TRANSLUCENT || TestMaterialFlag( MF_UNLIT ) || TestMaterialFlag( MF_DUAL_LAYER )
								|| TestMaterialFlag( MF_DECAL_NORMALS ) || TestMaterialFlag( MF_REFRACT ) ) )
		{
			common->Warning( "material '%s': 'metallic' / 'diffuseSlot' / 'specSlot' require an opaque/perforated lit PBR material without 'unlit', 'dualHeightBlend', 'decalNormals', or 'program refract'; ignored", GetName() );
			diffuseSlotMode = DIFFUSE_SLOT_NONE;
			specGSlotMode = SPEC_G_SLOT_METALLIC;
			metallicOverride = -1.0f;
			diffuseSlotParms.Zero();
			specGSlotParms.Zero();
		}
		if( diffuseSlotMode != DIFFUSE_SLOT_NONE )
		{
			if( anyAlphaTest || !hasDiffuseStage )
			{
				common->Warning( "material '%s': 'diffuseSlot' needs a diffuse stage and no alphaTest ( TD_COVERAGE owns the cutout, BaseColor.a the slot ); ignored", GetName() );
				diffuseSlotMode = DIFFUSE_SLOT_NONE;
				diffuseSlotParms.Zero();
			}
			else if( diffuseSlotMode == DIFFUSE_SLOT_RETRO && !( TestMaterialFlag( MF_RETROREFLECTIVE ) && retroWeight > 0.0f ) )
			{
				common->Warning( "material '%s': 'diffuseSlot retroreflective' requires 'retroreflective' with a weight above 0; ignored", GetName() );
				diffuseSlotMode = DIFFUSE_SLOT_NONE;
				diffuseSlotParms.Zero();
			}
		}
		// without a specular stage the backend binds the fallback RMAO ( R_IsFallbackSpecular ), whose .g is neither a mask nor
		// the material's metal: no slot and no scalar there
		if( ( specGSlotMode != SPEC_G_SLOT_METALLIC || metallicOverride >= 0.0f ) && !hasSpecStage )
		{
			common->Warning( "material '%s': 'metallic' / 'specSlot' need a specularmap / rmaomap stage; ignored", GetName() );
			specGSlotMode = SPEC_G_SLOT_METALLIC;
			specGSlotParms.Zero();
			metallicOverride = -1.0f;
		}
		// one subsurface scatter per surface: slot sss, subsurface or body transmission win over specSlot sss
		if( specGSlotMode == SPEC_G_SLOT_SSS && ( slotMode == SLOT_SSS || hasSubsurface || ( transClass >= TRANS_SKIN && transClass <= TRANS_THIN ) ) )
		{
			common->Warning( "material '%s': 'specSlot sss' conflicts with 'slot sss' / 'subsurface' / body 'transmission'; specSlot sss ignored", GetName() );
			specGSlotMode = SPEC_G_SLOT_METALLIC;
			specGSlotParms.Zero();
		}
		// NOTE: a sheen / sss / clearcoat strength of 0 deliberately stays in its mode ( .g is still not metalness )

#if !defined( DMAP )
		// order-independent usage fixup: a `diffuseSlot` line read after the diffuse stage, or one rejected above, leaves
		// stages whose picture was loaded under the other usage; re-request the same picture under the right one
		const textureUsage_t wantDiffuseUsage = ( diffuseSlotMode != DIFFUSE_SLOT_NONE ) ? TD_DIFFUSE_SLOT : TD_DIFFUSE;
		for( i = 0; i < numStages; i++ )
		{
			shaderStage_t& ss = pd->parseStages[i];
			idImage* img = ss.texture.image;
			if( ss.lighting != SL_DIFFUSE || img == NULL || ss.texture.cinematic != NULL || ss.texture.dynamic != DI_STATIC )
			{
				continue;
			}
			const textureUsage_t haveUsage = img->GetUsage();
			if( ( haveUsage != TD_DIFFUSE && haveUsage != TD_DIFFUSE_SLOT ) || haveUsage == wantDiffuseUsage )
			{
				continue;
			}
			// built-ins ( _default, _white, ... ) match any usage, and only 2D pictures take TD_DIFFUSE_SLOT
			const char* imgName = img->GetName();
			if( imgName == NULL || imgName[0] == '\0' || imgName[0] == '_' || img->GetCubeFiles() != CF_2D )
			{
				continue;
			}
			idImage* fixed = globalImages->ImageFromFile( imgName, img->GetFilter(), img->GetRepeat(), wantDiffuseUsage, CF_2D );
			if( fixed != NULL )
			{
				ss.texture.image = fixed;
			}
		}
#endif

		// the scalar bit 14 hands the shader ( 0.0 dielectric unless `metallic` was set )
		specGSlotParms.w = GetResolvedScalarMetallic();
	}
	// ---- END WP-BC7-SLOTS ----

	// determine if this surface will accept overlays / decals

	if( pd->forceOverlays )
	{
		// explicitly flaged in material definition
		allowOverlays = true;
	}
	else
	{
		if( !IsDrawn() || IsShadowProxy() )
		{
			allowOverlays = false;
		}
		if( Coverage() != MC_OPAQUE )
		{
			allowOverlays = false;
		}
		if( GetSurfaceFlags() & SURF_NOIMPACT )
		{
			allowOverlays = false;
		}
	}

	// add a tiny offset to the sort orders, so that different materials
	// that have the same sort value will at least sort consistantly, instead
	// of flickering back and forth
	/* this messed up in-game guis
		if ( sort != SS_SUBVIEW ) {
			int	hash, l;

			l = name.Length();
			hash = 0;
			for ( int i = 0 ; i < l ; i++ ) {
				hash ^= name[i];
			}
			sort += hash * 0.01;
		}
	*/

	// ---- WP-E1 ( Wave 2C ): the `emissive' keyword's finalization. It runs here, after the whole material is parsed,
	// because the mask needs the specular stage the material may declare after the keyword, and a stage's colour can only
	// be defaulted once the author's own colour words are known. It emits its registers before the ops and registers are
	// copied out of the parse data below, and before CheckForConstantRegisters folds them ----
	if( pd->hasEmissive )
	{
		const shaderStage_t*	specStage = NULL;
		int						emissiveStageCount = 0;

		for( int e = 0 ; e < numStages ; e++ )
		{
			shaderStage_t* s = &pd->parseStages[e];
			if( specStage == NULL && s->lighting == SL_SPECULAR )
			{
				specStage = s;
			}
			// an emissive stage is a plain additive ambient one: nothing lit, no program, no movie, surface coordinates
			if( s->lighting == SL_AMBIENT && s->newStage == NULL && s->texture.cinematic == NULL
					&& s->texture.texgen == TG_EXPLICIT
					&& ( s->drawStateBits & GLS_SRCBLEND_BITS ) == GLS_SRCBLEND_ONE
					&& ( s->drawStateBits & GLS_DSTBLEND_BITS ) == GLS_DSTBLEND_ONE
					&& ( s->drawStateBits & GLS_BLENDOP_BITS ) == GLS_BLENDOP_ADD )
			{
				s->isEmissive = 1;
				emissiveStageCount++;
			}
		}

		emissiveSpecImage = ( specStage != NULL ) ? specStage->texture.image : NULL;
		if( specStage != NULL && specStage->texture.hasMatrix )
		{
			common->Warning( "material '%s': emissiveMask reads specular map at glow stage coordinates; specular stage texture matrix ignored", GetName() );
		}

		if( emissiveStageCount == 0 )
		{
			// nothing to scale: leave the three registers at -1, so IsEmissive() stays false
			common->Warning( "material '%s': 'emissive' has no additive ambient stage", GetName() );
		}
		else
		{
			if( pd->referencedParm6 || pd->referencedParm10 )
			{
				common->Warning( "material '%s': 'emissive' uses parm6/parm10 for per-entity/panel dials; material also references %s",
								 GetName(), ( pd->referencedParm6 && pd->referencedParm10 ) ? "parm6 and parm10" : ( pd->referencedParm6 ? "parm6" : "parm10" ) );
			}
			// an emissive stage with no colour of its own takes the entity's colour, so a lamp keeps its light's tint
			for( int e = 0 ; e < numStages ; e++ )
			{
				if( pd->parseStages[e].isEmissive != 0 && !pd->stageColorExplicit[e] )
				{
					pd->parseStages[e].color.registers[0] = EXP_REG_PARM0;
					pd->parseStages[e].color.registers[1] = EXP_REG_PARM1;
					pd->parseStages[e].color.registers[2] = EXP_REG_PARM2;
				}
			}
			emissiveBaseReg = pd->emissiveExprReg;
			const int scaleFactor = EmitOp( GetExpressionConstant( 1.0f ), EXP_REG_PARM6, OP_TYPE_ADD );
			emissiveScaleReg = EmitOp( pd->emissiveExprReg, scaleFactor, OP_TYPE_MULTIPLY );
			emissiveBakeReg = EmitOp( GetExpressionConstant( 1.0f ), EXP_REG_PARM10, OP_TYPE_ADD );
			pd->registersAreConstant = false;
			emissiveMaskMode = ( byte )( pd->hasEmissiveMask ? pd->emissiveMaskMode : EMISSIVE_MASK_AUTO );
			emissiveMaskStrength = pd->hasEmissiveMask ? pd->emissiveMaskStrength : 1.0f;
		}
	}
	// ---- END WP-E1 ----

	// ---- WP-DEC1 ( Wave 3A / H5 ): resolve normal & alpha-mask textures for decalNormals materials ----
	if( TestMaterialFlag( MF_DECAL_NORMALS ) )
	{
		if( coverage != MC_TRANSLUCENT )
		{
			common->Warning( "material '%s': 'decalNormals' is intended for translucent decals (material is not translucent)", GetName() );
		}
		const shaderStage_t* bumpStage = NULL;
		const shaderStage_t* coverageStage = NULL;
		const shaderStage_t* ambientStage = NULL;
		for( int d = 0; d < numStages; d++ )
		{
			const shaderStage_t* s = &pd->parseStages[d];
			if( bumpStage == NULL && s->lighting == SL_BUMP && s->texture.image != NULL )
			{
				bumpStage = s;
			}
			else if( coverageStage == NULL && s->lighting == SL_COVERAGE && s->texture.image != NULL )
			{
				coverageStage = s;
			}
			else if( ambientStage == NULL && s->lighting == SL_AMBIENT && s->texture.image != NULL )
			{
				ambientStage = s;
			}
		}
		decalNormalImage = ( bumpStage != NULL ) ? bumpStage->texture.image : NULL;
		// Do not resolve from SL_DIFFUSE: TD_DIFFUSE uses CFM_YCOCG_DXT5, storing luminance Y in .a rather than alpha
		decalMaskImage = ( coverageStage != NULL ) ? coverageStage->texture.image : ( ( ambientStage != NULL ) ? ambientStage->texture.image : NULL );
		if( decalNormalImage == NULL && decalRoughness < 0.0f )
		{
			common->Warning( "material '%s': 'decalNormals' has no bumpmap stage and no roughness parameter", GetName() );
		}
	}
	// ---- END WP-DEC1 ----

	// ---- WP-J21: each stage's glow mark, by the conservative rule ( R_GlowStageMark ) ----
	for( i = 0 ; i < numStages ; i++ )
	{
		pd->parseStages[i].glowMark = ( byte )R_GlowStageMark( &pd->parseStages[i], numStages != numAmbientStages, R_GlowDoubtName( GetName() ), glowKey );
	}
	// ---- END WP-J21 ----

	// ---- GX6: post-stage validation & unique ambient stage resolution ----
	if( fractalDecl != NULL )
	{
		if( fractalDecl->zero != 0 )
		{
			Mem_Free( fractalDecl );
			fractalDecl = NULL;
		}
		else
		{
			int targetIdx = -1;
			int eligibleAmbientCount = 0;
			const bool materialEligible = !hasSubview && !portalSky &&
										  sort != SS_SUBVIEW && sort != SS_PORTAL_SKY && sort < SS_POST_PROCESS &&
										  !TestMaterialFlag( MF_REFRACT ) && !TestMaterialFlag( MF_DUAL_LAYER ) && !TestMaterialFlag( MF_DECAL_NORMALS ) &&
										  numStages > 0 && numStages <= 255 && numAmbientStages == 1;
			if( materialEligible )
			{
				for( i = 0; i < numStages; i++ )
				{
					const shaderStage_t& ss = pd->parseStages[i];
					if( ss.lighting != SL_AMBIENT )
					{
						continue;
					}
					const uint64 src = ss.drawStateBits & GLS_SRCBLEND_BITS;
					const uint64 dst = ss.drawStateBits & GLS_DSTBLEND_BITS;
					const uint64 bop = ss.drawStateBits & GLS_BLENDOP_BITS;
					const bool blendOk = ( bop == GLS_BLENDOP_ADD ) &&
										 ( ( src == GLS_SRCBLEND_ONE && dst == GLS_DSTBLEND_ZERO ) ||
										   ( dst == GLS_DSTBLEND_ONE && ( src == GLS_SRCBLEND_ONE || src == GLS_SRCBLEND_SRC_ALPHA ) ) );
					const bool stageOk = !ss.hasAlphaTest && ss.stencilStage == NULL && ss.newStage == NULL &&
										 ss.texture.texgen == TG_EXPLICIT && ss.texture.dynamic == DI_STATIC &&
										 ss.texture.cinematic == NULL && blendOk
#if !defined( DMAP )
										 && ss.texture.image != NULL
#endif
										 ;
					if( stageOk )
					{
						targetIdx = i;
						eligibleAmbientCount++;
					}
				}
			}
			if( !materialEligible || eligibleAmbientCount != 1 || targetIdx < 0 )
			{
				common->Warning( "material '%s': 'fractalMap' requires a unique ordinary static ambient stage (no alphaTest/stencil/custom program/texgen/subview/portalSky); ignored", GetName() );
				Mem_Free( fractalDecl );
				fractalDecl = NULL;
			}
			else
			{
				fractalDecl->stageIndex = ( uint16 )targetIdx;
				s_LoadedFractalMaterials.fetch_add( 1, std::memory_order_relaxed );
			}
		}
	}
	// ---- END GX6 ----

	if( numStages )
	{
		stages = ( shaderStage_t* )R_StaticAlloc( numStages * sizeof( stages[0] ), TAG_MATERIAL );
		memcpy( stages, pd->parseStages, numStages * sizeof( stages[0] ) );
	}

	if( numOps )
	{
		ops = ( expOp_t* )R_StaticAlloc( numOps * sizeof( ops[0] ), TAG_MATERIAL );
		memcpy( ops, pd->shaderOps, numOps * sizeof( ops[0] ) );
	}

	if( numRegisters )
	{
		expressionRegisters = ( float* )R_StaticAlloc( numRegisters * sizeof( expressionRegisters[0] ), TAG_MATERIAL );
		memcpy( expressionRegisters, pd->shaderRegisters, numRegisters * sizeof( expressionRegisters[0] ) );
	}

	// see if the registers are completely constant, and don't need to be evaluated
	// per-surface
	CheckForConstantRegisters();

	// See if the material is trivial for the fast path
	SetFastPathImages();
	SetCanForwardList();

	pd = NULL;	// the pointer will be invalid after exiting this function

	// finish things up
	if( TestMaterialFlag( MF_DEFAULTED ) )
	{
		MakeDefault();
		return false;
	}
	return true;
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
	// AUTO: an RMAO map's red is roughness, so it masks by gloss; any other map's red is the specular strength
	if( emissiveSpecImage->GetUsage() == TD_SPECULAR || emissiveSpecImage->GetUsage() == TD_SPECULAR_PBR_RMAO || emissiveSpecImage->GetUsage() == TD_SPECULAR_PBR_RMAOD )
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
					int width, height;
					R_LoadImage( imageName, &pic, &width, &height, &testStamp, true, NULL );

					byte* pic2 = NULL;
					int width2, height2;
					R_LoadImage( testName, &pic2, &width2, &height2, &testStamp, true, NULL );

					if( width == width2 || height == height2 )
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
				if( roughWidth == metalWidth || roughHeight == metalHeight )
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

					if( roughWidth == aoWidth || roughHeight == aoHeight )
					{
						for( int i = 0 ; i < c ; i += 4 )
						{
							// put AO into blue channel
							roughPic[i + 2] = aoPic[i + 0];
						}
					}
					else
					{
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
	if( gui != NULL )
	{
		gui = uiManager->FindGui( gui->Name(), true, false, true );
	}
#endif
}
