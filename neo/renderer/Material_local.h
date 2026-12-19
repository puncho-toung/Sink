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

#ifndef __MATERIAL_LOCAL_H__
#define __MATERIAL_LOCAL_H__

#include <atomic>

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

extern std::atomic<int> g_loadedFractalMaterials;
extern idCVar r_heatHazeUpgrade;
extern const float R_MaterialRefractDefaults[4][4];

void R_ClassifyHeatHazeProgram( const idToken& token, bool& isSimple, bool& isMask, bool& isVertex, bool& isOther );

#if !defined( DMAP )
void R_CompileLegacyPostProgram( const char* matName, const char* vertProg, const char* fragProg, const char* usePushConstants, const char* usePushConstantsSkinned, newShaderStage_t& stage );
#endif

bool R_EvaluateCanForwardList( const shaderStage_t* stageArray, int stageCount, const expOp_t* opArray, int opCount, const float* regArray, int regCount );

#endif // __MATERIAL_LOCAL_H__
