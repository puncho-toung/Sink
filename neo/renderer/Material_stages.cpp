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

void R_ClassifyHeatHazeProgram( const idToken& token, bool& isSimple, bool& isMask, bool& isVertex, bool& isOther )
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

const float R_MaterialRefractDefaults[4][4] =
{
	{ 1.5f, 0.0f, 0.5f, 1.0f },
	{ 0.0f, 0.0f, 0.0f, 0.0f },
	{ 0.0f, 0.0f, 0.0f, 0.0f },
	{ 0.0f, 0.0f, 0.0f, 0.0f }
};

#if !defined( DMAP )
static const char* ResolveLegacyHeatHazeShader( const char* name )
{
	if( !idStr::Icmp( name, "heatHaze_smf.vfp" ) || !idStr::Icmp( name, "heatHaze_smf" ) )
	{
		return "heatHaze.vfp";
	}
	return name;
}

void R_CompileLegacyPostProgram( const char* matName, const char* vertProg, const char* fragProg, const char* usePushConstants, const char* usePushConstantsSkinned, newShaderStage_t& stage )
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

	const bool skinVsOpt = r_skinVsOpt.GetBool();
	const idList<shaderMacro_t> skinnedVsMacros = { { "USE_GPU_SKINNING", "1" }, { "USE_PUSH_CONSTANTS", usePushConstantsSkinned }, { "USE_SKIN_VS_OPT", skinVsOpt ? "1" : "0" } };
	const idList<shaderMacro_t> skinnedFsMacros = { { "USE_GPU_SKINNING", "1" }, { "USE_PUSH_CONSTANTS", usePushConstantsSkinned } };
	const vertexLayoutType_t skinnedLayout = skinVsOpt ? LAYOUT_DRAW_VERT_SKINNED : LAYOUT_DRAW_VERT;
	int skinnedVS = -1;
	int skinnedFS = -1;
	if( vertProg != NULL && vertProg[0] != '\0' )
	{
		skinnedVS = renderProgManager.FindShader( ResolveLegacyHeatHazeShader( vertProg ), SHADER_STAGE_VERTEX, "_skinned", skinnedVsMacros, false, skinnedLayout );
	}
	if( fragProg != NULL && fragProg[0] != '\0' )
	{
		skinnedFS = renderProgManager.FindShader( ResolveLegacyHeatHazeShader( fragProg ), SHADER_STAGE_FRAGMENT, "_skinned", skinnedFsMacros, false );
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
					R_ClassifyHeatHazeProgram( token, isHeatHazeSimple, isHeatHazeMask, isHeatHazeVertex, isOtherProgram );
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
				R_ClassifyHeatHazeProgram( token, isHeatHazeSimple, isHeatHazeMask, isHeatHazeVertex, isOtherProgram );
				fragmentProgName = token;
			}
			continue;
		}
		if( !token.Icmp( "vertexProgram" ) )
		{
			if( src.ReadTokenOnLine( &token ) )
			{
				R_ClassifyHeatHazeProgram( token, isHeatHazeSimple, isHeatHazeMask, isHeatHazeVertex, isOtherProgram );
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
					newStage.vertexParms[p][k] = GetExpressionConstant( R_MaterialRefractDefaults[p][k] );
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
			R_CompileLegacyPostProgram( GetName(), vertexProgName.c_str(), fragmentProgName.c_str(), usePushConstants, usePushConstantsSkinned, newStage );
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
