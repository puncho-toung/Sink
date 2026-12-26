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
	// WP-E1 / Sprite-Emissive: an explicit `emissive' stage is the author saying the surface emits, so neither the
	// additive blend-mode gate (e.g. gl_src_alpha, gl_one or unlit blend blend) nor the name's doubt shuts it;
	// "noGlow" and R_GlowStageNever above still keep it out.
	if( stage->isEmissive != 0 )
	{
		return lit ? GLOW_MARK_SELFLIT : GLOW_MARK_UNLIT_ADD;
	}
	if( ( src != GLS_SRCBLEND_ONE && src != GLS_SRCBLEND_SRC_ALPHA ) || dst != GLS_DSTBLEND_ONE )
	{
		return GLOW_MARK_NONE;
	}
	if( lit )
	{
		return GLOW_MARK_SELFLIT;
	}
	if( doubtName || ( image != NULL && R_GlowDoubtName( image->GetName() ) ) )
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

bool R_EvaluateCanForwardList( const shaderStage_t* stageArray, int stageCount, const expOp_t* opArray, int opCount, const float* regArray, int regCount )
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
				R_ClassifyHeatHazeProgram( progTok, hhSimple, hhMask, hhVert, hhOther );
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
						ns->vertexParms[p][k] = GetExpressionConstant( R_MaterialRefractDefaults[p][k] );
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
			R_CompileLegacyPostProgram( GetName(), pd->heatHazeVertProg, pd->heatHazeFragProg, usePushConstants, usePushConstantsSkinned, *ns );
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

	// ---- WP-RR10: retroEyeGlow shares rpDiffuseModifier.w sign with retroreflective ----
	if( TestMaterialFlag( MF_RETRO_EYE_GLOW ) && retroEyeGlow > 0.0f && TestMaterialFlag( MF_RETROREFLECTIVE ) && retroWeight > 0.0f )
	{
		common->Warning( "material '%s': 'retroEyeGlow' is mutually exclusive with 'retroreflective'; 'retroEyeGlow' ignored", GetName() );
		ClearMaterialFlag( MF_RETRO_EYE_GLOW );
		retroEyeGlow = 0.0f;
	}
	// ---- END WP-RR10 ----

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

	// ---- WP-RR10: Dual-Phase FLOWMAP & Sludge validation ----
	if( TestMaterialFlag( MF_SLUDGE ) && ( !TestMaterialFlag( MF_FLOWMAP ) || flowMapImage == NULL ) )
	{
		common->Warning( "material '%s': 'sludgeMap' requires 'flowMap'; ignored", GetName() );
		ClearMaterialFlag( MF_SLUDGE );
		sludgeMapImage = NULL;
	}
	if( TestMaterialFlag( MF_FLOWMAP ) )
	{
		if( flowMapImage == NULL )
		{
			ClearMaterialFlag( MF_FLOWMAP );
			ClearMaterialFlag( MF_SLUDGE );
			flowNoiseImage = NULL;
			sludgeMapImage = NULL;
		}
		else if( TestMaterialFlag( MF_REFRACT ) )
		{
			// Translucent refractive water/sludge surface: valid!
			flowParams.y = Max( flowParams.y, 0.05f );
#if !defined( DMAP )
			if( flowNoiseImage == NULL )
			{
				flowNoiseImage = globalImages->blueNoiseImage256;
			}
#endif
		}
		else if( coverage != MC_TRANSLUCENT )
		{
			bool flowOk = true;
			const bool retroActive = TestMaterialFlag( MF_RETROREFLECTIVE ) && retroWeight > 0.0f;
			if( TestMaterialFlag( MF_DUAL_LAYER ) || TestMaterialFlag( MF_UNLIT ) || TestMaterialFlag( MF_DECAL_NORMALS )
				|| TestMaterialFlag( MF_PPR ) || TestMaterialFlag( MF_SSS ) || HasActiveSlotFamily() || retroActive )
			{
				common->Warning( "material '%s': opaque 'flowMap' is mutually exclusive with 'dualHeightBlend', 'unlit', 'decalNormals', 'ppr', 'subsurface'/'transmission', 'slot', and 'retroreflective'; ignored", GetName() );
				flowOk = false;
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
					common->Warning( "material '%s': opaque 'flowMap' needs one lit interaction ( %i bump, %i diffuse, %i specular ); ignored", GetName(), counts[0], counts[1], counts[2] );
					flowOk = false;
				}
				else if( deform != DFRM_NONE || !R_EvaluateCanForwardList( pd->parseStages, numStages, pd->shaderOps, numOps, pd->shaderRegisters, numRegisters ) )
				{
					common->Warning( "material '%s': opaque 'flowMap' requires Forward+-eligible single-interaction base stages without deform or vertexColor/texmatrix; ignored", GetName() );
					flowOk = false;
				}
			}
			if( !flowOk )
			{
				ClearMaterialFlag( MF_FLOWMAP );
				ClearMaterialFlag( MF_SLUDGE );
				flowMapImage = NULL;
				flowNoiseImage = NULL;
				sludgeMapImage = NULL;
			}
			else
			{
				flowParams.y = Max( flowParams.y, 0.05f );
				SetMaterialFlag( MF_FORWARD );
#if !defined( DMAP )
				if( flowNoiseImage == NULL )
				{
					flowNoiseImage = globalImages->blueNoiseImage256;
				}
#endif
			}
		}
		else
		{
			common->Warning( "material '%s': translucent 'flowMap' requires 'program refract'; ignored", GetName() );
			ClearMaterialFlag( MF_FLOWMAP );
			ClearMaterialFlag( MF_SLUDGE );
			flowMapImage = NULL;
			flowNoiseImage = NULL;
			sludgeMapImage = NULL;
		}
	}
	// ---- END WP-RR10 ----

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
								|| TestMaterialFlag( MF_FLOWMAP ) || TestMaterialFlag( MF_DECAL_NORMALS ) || TestMaterialFlag( MF_REFRACT ) ) )
		{
			common->Warning( "material '%s': 'metallic' / 'diffuseSlot' / 'specSlot' require an opaque/perforated lit PBR material without 'unlit', 'dualHeightBlend', 'flowMap', 'decalNormals', or 'program refract'; ignored", GetName() );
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

	// ---- WP-SFX4 (Lane A): Synthesize canonical SL_AMBIENT stage for pure-sprite fxVolumeSpec materials ----
	// Runs BEFORE WP-E1 emissive finalization, BEFORE WP-EMISSIVE colorUsesEntityParms DAG walk, and BEFORE R_GlowStageMark.
	if( fxVolumeSpec != NULL && numStages == 0 && fxVolumeSpec->spriteImage != NULL
			&& fxVolumeSpec->bottom.type == FX_LAYER_NONE && fxVolumeSpec->top.type == FX_LAYER_NONE
			&& ( fxVolumeSpec->blendMode == FX_BLEND_ADD || fxVolumeSpec->blendMode == FX_BLEND_ALPHA ) )
	{
		shaderStage_t& st = pd->parseStages[0];
		ClearStage( &st );
		st.lighting = SL_AMBIENT;
		st.vertexColor = SVC_MODULATE;
		st.texture.texgen = TG_EXPLICIT;
		st.texture.dynamic = DI_STATIC;
		st.texture.image = fxVolumeSpec->spriteImage;
		const bool isAdd = ( fxVolumeSpec->blendMode == FX_BLEND_ADD );
		st.drawStateBits = GLS_DEPTHMASK | ( isAdd
				? ( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE )
				: ( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA ) );
		st.color.registers[0] = EXP_REG_PARM0;
		st.color.registers[1] = EXP_REG_PARM1;
		st.color.registers[2] = EXP_REG_PARM2;
		st.color.registers[3] = EXP_REG_PARM3;
		pd->stageColorExplicit[0] = true;
		pd->registersAreConstant = false;

		numStages = 1;
		numAmbientStages = 1;
		cullType = CT_TWO_SIDED;
		coverage = MC_TRANSLUCENT;
		sort = SS_MEDIUM;
		softParticleDistance = fxVolumeSpec->depthFeather;
		isFxSpriteLaneA = true;

		// F2 P0-7: enable bloom gate for Lane A additive or explicit-emissive fxSprite unless explicitly opted out via noGlow
		if( ( isAdd || pd->hasEmissive ) && glowKey == GLOW_KEY_NONE )
		{
			glowKey = GLOW_KEY_GLOW;
		}

		if( spriteSheetSpec == NULL )
		{
			spriteSheetSpec = ( spriteSheetSpec_t* )Mem_Alloc( sizeof( spriteSheetSpec_t ), TAG_MATERIAL );
		}
		spriteSheetSpec->cols = ( uint16 )idMath::ClampInt( 1, 64, fxVolumeSpec->cols );
		spriteSheetSpec->rows = ( uint16 )idMath::ClampInt( 1, 64, fxVolumeSpec->rows );
		spriteSheetSpec->frameCount = ( uint16 )idMath::ClampInt( 1, ( int )spriteSheetSpec->cols * ( int )spriteSheetSpec->rows, fxVolumeSpec->frameCount );
		switch( fxVolumeSpec->playMode )
		{
			case FX_PLAY_ONCE:		spriteSheetSpec->playMode = SPRITE_PLAY_ONCE;		break;
			case FX_PLAY_PINGPONG:	spriteSheetSpec->playMode = SPRITE_PLAY_PINGPONG;	break;
			case FX_PLAY_SHADERVAR:	spriteSheetSpec->playMode = SPRITE_PLAY_SCRUB;		break;
			case FX_PLAY_LOOP:
			default:				spriteSheetSpec->playMode = SPRITE_PLAY_LOOP;		break;
		}
		spriteSheetSpec->crossFade = fxVolumeSpec->crossFade ? 1 : 0;
		spriteSheetSpec->fps = fxVolumeSpec->fps;
		spriteSheetSpec->phase = fxVolumeSpec->phase;
		spriteSheetSpec->scrubParm = ( uint8 )idMath::ClampInt( 0, MAX_ENTITY_SHADER_PARMS - 1, fxVolumeSpec->scrubParm );
	}
	// ---- END WP-SFX4 (Lane A) ----

	// ---- WP-E1 ( Wave 2C ): the `emissive' keyword's finalization. It runs here, after the whole material is parsed,
	// because the mask needs the specular stage the material may declare after the keyword, and a stage's colour can only
	// be defaulted once the author's own colour words are known. It emits its registers before the ops and registers are
	// copied out of the parse data below, and before CheckForConstantRegisters folds them ----
	if( pd->hasEmissive )
	{
		const shaderStage_t*	specStage = NULL;
		int						emissiveStageCount = 0;
		bool					hasLitStage = false;

		// Pass 1: additive ambient stages (ONE, ONE or SRC_ALPHA, ONE)
		for( int e = 0 ; e < numStages ; e++ )
		{
			shaderStage_t* s = &pd->parseStages[e];
			if( s->lighting == SL_DIFFUSE || s->lighting == SL_BUMP || s->lighting == SL_SPECULAR )
			{
				hasLitStage = true;
			}
			if( specStage == NULL && s->lighting == SL_SPECULAR )
			{
				specStage = s;
			}
			const uint64 src = s->drawStateBits & GLS_SRCBLEND_BITS;
			const uint64 dst = s->drawStateBits & GLS_DSTBLEND_BITS;
			const uint64 op = s->drawStateBits & GLS_BLENDOP_BITS;
			if( s->lighting == SL_AMBIENT && s->newStage == NULL && s->texture.cinematic == NULL
					&& s->texture.texgen == TG_EXPLICIT
					&& ( src == GLS_SRCBLEND_ONE || src == GLS_SRCBLEND_SRC_ALPHA )
					&& dst == GLS_DSTBLEND_ONE
					&& op == GLS_BLENDOP_ADD )
			{
				s->isEmissive = 1;
				emissiveStageCount++;
			}
		}

		// Pass 2: fallback for unlit alpha-blended emissive sprites (e.g. blend blend particles/explosions or Lane A fxBlend alpha)
		if( emissiveStageCount == 0 && !hasLitStage )
		{
			for( int e = 0 ; e < numStages ; e++ )
			{
				shaderStage_t* s = &pd->parseStages[e];
				const uint64 src = s->drawStateBits & GLS_SRCBLEND_BITS;
				const uint64 dst = s->drawStateBits & GLS_DSTBLEND_BITS;
				const uint64 op = s->drawStateBits & GLS_BLENDOP_BITS;
				if( s->lighting == SL_AMBIENT && s->newStage == NULL && s->texture.cinematic == NULL
						&& s->texture.texgen == TG_EXPLICIT
						&& ( src == GLS_SRCBLEND_SRC_ALPHA || src == GLS_SRCBLEND_ONE )
						&& dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA
						&& op == GLS_BLENDOP_ADD )
				{
					s->isEmissive = 1;
					emissiveStageCount++;
				}
			}
		}

		emissiveSpecImage = ( specStage != NULL ) ? specStage->texture.image : NULL;
		if( pd->hasEmissiveMask && pd->emissiveMaskMode != EMISSIVE_MASK_NONE && specStage != NULL && specStage->texture.hasMatrix )
		{
			common->Warning( "material '%s': emissiveMask reads specular map at glow stage coordinates; specular stage texture matrix ignored", GetName() );
		}

		if( emissiveStageCount == 0 && fxVolumeSpec != NULL && !isFxSpriteLaneA )
		{
			// Lane B FxVolume emissive support: emit registers directly without warning
			emissiveBaseReg = pd->emissiveExprReg;
			const int scaleFactor = EmitOp( GetExpressionConstant( 1.0f ), EXP_REG_PARM6, OP_TYPE_ADD );
			emissiveScaleReg = EmitOp( pd->emissiveExprReg, scaleFactor, OP_TYPE_MULTIPLY );
			emissiveBakeReg = EmitOp( GetExpressionConstant( 1.0f ), EXP_REG_PARM10, OP_TYPE_ADD );
			pd->registersAreConstant = false;
			emissiveMaskMode = EMISSIVE_MASK_NONE;
			emissiveMaskStrength = 0.0f;
			if( glowKey == GLOW_KEY_NONE )
			{
				glowKey = GLOW_KEY_GLOW;
			}
		}
		else if( emissiveStageCount == 0 )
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
			// WP-EMISSIVE (SFX-D1): omitted emissiveMask defaults to EMISSIVE_MASK_NONE (0.0 strength); explicit declarations keep their mode/strength
			emissiveMaskMode = ( byte )( pd->hasEmissiveMask ? pd->emissiveMaskMode : EMISSIVE_MASK_NONE );
			emissiveMaskStrength = pd->hasEmissiveMask ? pd->emissiveMaskStrength : 0.0f;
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

#if !defined( DMAP )
	// ---- WP-SFX1 (P1-7 / R2 P1-4): ensure spriteSheet stage textures use TR_CLAMP (preserving filter & usage, keeping retail TD_DEFAULT) ----
	if( spriteSheetSpec != NULL )
	{
		for( i = 0; i < numStages; i++ )
		{
			shaderStage_t& ss = pd->parseStages[i];
			idImage* img = ss.texture.image;
			if( ss.lighting != SL_AMBIENT || img == NULL || ss.texture.cinematic != NULL
					|| ss.texture.dynamic != DI_STATIC || ss.texture.texgen != TG_EXPLICIT )
			{
				continue;
			}
			const char* imgName = img->GetName();
			if( imgName == NULL || imgName[0] == '\0' || imgName[0] == '_' || img->GetCubeFiles() != CF_2D )
			{
				continue;
			}
			if( img->GetRepeat() != TR_CLAMP )
			{
				idImage* clamped = globalImages->ImageFromFile( imgName, img->GetFilter(), TR_CLAMP, img->GetUsage(), CF_2D );
				if( clamped != NULL )
				{
					ss.texture.image = clamped;
				}
			}
		}
	}
	// ---- END WP-SFX1 ----
#endif

	// ---- WP-EMISSIVE (SFX-D2): classify whether each stage's RGB color expression depends on entity _color (EXP_REG_PARM0..2) ----
	// Computed AFTER implicit emissive EXP_REG_PARM0..2 assignment and BEFORE R_GlowStageMark.
	{
		bool regUsesEntityColor[MAX_EXPRESSION_REGISTERS];
		const int regCount = Min( numRegisters, MAX_EXPRESSION_REGISTERS );
		memset( regUsesEntityColor, 0, regCount * sizeof( regUsesEntityColor[0] ) );
		if( EXP_REG_PARM0 < regCount )
		{
			regUsesEntityColor[EXP_REG_PARM0] = true;
		}
		if( EXP_REG_PARM1 < regCount )
		{
			regUsesEntityColor[EXP_REG_PARM1] = true;
		}
		if( EXP_REG_PARM2 < regCount )
		{
			regUsesEntityColor[EXP_REG_PARM2] = true;
		}
		for( int opIdx = 0; opIdx < numOps; opIdx++ )
		{
			const expOp_t& op = pd->shaderOps[opIdx];
			if( op.c < 0 || op.c >= regCount )
			{
				continue;
			}
			bool uses = false;
			if( op.opType == OP_TYPE_TABLE )
			{
				if( op.b >= 0 && op.b < regCount )
				{
					uses = regUsesEntityColor[op.b];
				}
			}
			else if( op.opType != OP_TYPE_SOUND )
			{
				if( op.a >= 0 && op.a < regCount && regUsesEntityColor[op.a] )
				{
					uses = true;
				}
				if( op.b >= 0 && op.b < regCount && regUsesEntityColor[op.b] )
				{
					uses = true;
				}
			}
			regUsesEntityColor[op.c] = uses;
		}
		for( i = 0; i < numStages; i++ )
		{
			const int r0 = pd->parseStages[i].color.registers[0];
			const int r1 = pd->parseStages[i].color.registers[1];
			const int r2 = pd->parseStages[i].color.registers[2];
			pd->parseStages[i].colorUsesEntityParms =
				( r0 >= 0 && r0 < regCount && regUsesEntityColor[r0] ) ||
				( r1 >= 0 && r1 < regCount && regUsesEntityColor[r1] ) ||
				( r2 >= 0 && r2 < regCount && regUsesEntityColor[r2] );
		}
	}
	// ---- END WP-EMISSIVE ----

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
				g_loadedFractalMaterials.fetch_add( 1, std::memory_order_relaxed );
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
