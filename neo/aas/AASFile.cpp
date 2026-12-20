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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "AASFile.h"
#include "AASFile_local.h"

// WP-AD0: Defined here (not SysCvar.cpp) so both game and rbdmap link cleanly.
idCVar aasLoadCensus( "aasLoadCensus", "0", CVAR_SYSTEM | CVAR_BOOL, "WP-AD0: log AAS load/parse/link/traveltime/router/free timers and memory" );
aasLoadCensus_t g_aasLoadCensus = {};

// WP-AD3: Defined here so both game and rbdmap link cleanly.
idCVar aas_flatReach( "aas_flatReach", "1", CVAR_SYSTEM | CVAR_BOOL | CVAR_INIT | CVAR_NOCHEAT, "WP-AD3: store AAS reachabilities in flat CSR hot/cold arrays (0 = legacy linked lists)" );
idCVar aas_flatReachVerify( "aas_flatReachVerify", "0", CVAR_SYSTEM | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD3: verify flat CSR reachability structures against legacy linked lists at load and runtime (non-retail only)" );

// WP-AD4 (OD-1): Defined here so both game and rbdmap link cleanly.
idCVar aas_strictSettings( "aas_strictSettings", "0", CVAR_SYSTEM | CVAR_BOOL, "WP-AD4 (OD-1): 0 = developer warning on AAS settings hash mismatch vs aas.def; 1 = hard error" );

/*
===============================================================================

	idReachability

===============================================================================
*/

/*
================
Reachability_Write
================
*/
bool Reachability_Write( idFile* fp, idReachability* reach )
{
	fp->WriteFloatString( "\t\t%d %d (%f %f %f) (%f %f %f) %d %d",
						  ( int ) reach->travelType, ( int ) reach->toAreaNum, reach->start.x, reach->start.y, reach->start.z,
						  reach->end.x, reach->end.y, reach->end.z, reach->edgeNum, ( int ) reach->travelTime );
	return true;
}

/*
================
Reachability_WriteFlat
================
*/
static bool Reachability_WriteFlat( idFile* fp, const aasReachHot_t& hot, const aasReachCold_t& cold )
{
	fp->WriteFloatString( "\t\t%d %d (%f %f %f) (%f %f %f) %d %d",
						  ( int ) hot.travelType, ( int ) hot.toAreaNum, cold.start.x, cold.start.y, cold.start.z,
						  cold.end.x, cold.end.y, cold.end.z, ( int ) cold.edgeNum, ( int ) hot.travelTime );
	return true;
}

/*
================
Reachability_Read
================
*/
bool Reachability_Read( idLexer& src, idReachability* reach )
{
	reach->travelType = src.ParseInt();
	reach->toAreaNum = src.ParseInt();
	src.Parse1DMatrix( 3, reach->start.ToFloatPtr() );
	src.Parse1DMatrix( 3, reach->end.ToFloatPtr() );
	reach->edgeNum = src.ParseInt();
	reach->travelTime = src.ParseInt();
	return true;
}

/*
================
idReachability::CopyBase
================
*/
void idReachability::CopyBase( idReachability& reach )
{
	travelType = reach.travelType;
	toAreaNum = reach.toAreaNum;
	start = reach.start;
	end = reach.end;
	edgeNum = reach.edgeNum;
	travelTime = reach.travelTime;
}


/*
===============================================================================

	idReachability_Special

===============================================================================
*/

/*
================
Reachability_Special_Write
================
*/
bool Reachability_Special_Write( idFile* fp, idReachability_Special* reach )
{
	int i;
	const idKeyValue* keyValue;

	fp->WriteFloatString( "\n\t\t{\n" );
	for( i = 0; i < reach->dict.GetNumKeyVals(); i++ )
	{
		keyValue = reach->dict.GetKeyVal( i );
		fp->WriteFloatString( "\t\t\t\"%s\" \"%s\"\n", keyValue->GetKey().c_str(), keyValue->GetValue().c_str() );
	}
	fp->WriteFloatString( "\t\t}\n" );

	return true;
}

/*
================
Reachability_Special_Read
================
*/
bool Reachability_Special_Read( idLexer& src, idReachability_Special* reach )
{
	idToken key, value;

	src.ExpectTokenString( "{" );
	while( src.ReadToken( &key ) )
	{
		if( key == "}" )
		{
			return true;
		}
		src.ExpectTokenType( TT_STRING, 0, &value );
		reach->dict.Set( key, value );
	}
	return false;
}

/*
================
Reachability_Special_WriteDict
================
*/
static bool Reachability_Special_WriteDict( idFile* fp, const idDict* dict )
{
	fp->WriteFloatString( "\n\t\t{\n" );
	if( dict != NULL )
	{
		for( int i = 0; i < dict->GetNumKeyVals(); i++ )
		{
			const idKeyValue* keyValue = dict->GetKeyVal( i );
			fp->WriteFloatString( "\t\t\t\"%s\" \"%s\"\n", keyValue->GetKey().c_str(), keyValue->GetValue().c_str() );
		}
	}
	fp->WriteFloatString( "\t\t}\n" );

	return true;
}

/*
================
Reachability_Special_ReadDict
================
*/
static bool Reachability_Special_ReadDict( idLexer& src, idDict& dict )
{
	idToken key, value;

	src.ExpectTokenString( "{" );
	while( src.ReadToken( &key ) )
	{
		if( key == "}" )
		{
			return true;
		}
		src.ExpectTokenType( TT_STRING, 0, &value );
		dict.Set( key, value );
	}
	return false;
}

/*
================
idAASFile::GetReachSpecialDict
================
*/
const idDict* idAASFile::GetReachSpecialDict( uint32 reachId ) const
{
	int lo = 0;
	int hi = specialReaches.Num();
	while( lo < hi )
	{
		const int mid = lo + ( ( hi - lo ) >> 1 );
		const uint32 midId = specialReaches[mid].reachId;
		if( midId < reachId )
		{
			lo = mid + 1;
		}
		else if( midId > reachId )
		{
			hi = mid;
		}
		else
		{
			return &specialReaches[mid].dict;
		}
	}
	return NULL;
}

/*
===============================================================================

	idAASSettings

===============================================================================
*/

/*
============
idAASSettings::idAASSettings
============
*/
idAASSettings::idAASSettings()
{
	numBoundingBoxes = 1;
	boundingBoxes[0] = idBounds( idVec3( -16, -16, 0 ), idVec3( 16, 16, 72 ) );
	usePatches = false;
	writeBrushMap = false;
	playerFlood = false;
	noOptimize = false;
	allowSwimReachabilities = false;
	allowFlyReachabilities = false;
	fileExtension = "aas48";
	// physics settings
	gravity = idVec3( 0, 0, -1066 );
	gravityDir = gravity;
	gravityValue = gravityDir.Normalize();
	invGravityDir = -gravityDir;
	maxStepHeight = 14.0f;
	maxBarrierHeight = 32.0f;
	maxWaterJumpHeight = 20.0f;
	maxFallHeight = 64.0f;
	minFloorCos = 0.7f;
	// fixed travel times
	tt_barrierJump = 100;
	tt_startCrouching = 100;
	tt_waterJump = 100;
	tt_startWalkOffLedge = 100;
}

/*
============
idAASSettings::ParseBool
============
*/
bool idAASSettings::ParseBool( idLexer& src, bool& b )
{
	if( !src.ExpectTokenString( "=" ) )
	{
		return false;
	}
	b = src.ParseBool();
	return true;
}

/*
============
idAASSettings::ParseInt
============
*/
bool idAASSettings::ParseInt( idLexer& src, int& i )
{
	if( !src.ExpectTokenString( "=" ) )
	{
		return false;
	}
	i = src.ParseInt();
	return true;
}

/*
============
idAASSettings::ParseFloat
============
*/
bool idAASSettings::ParseFloat( idLexer& src, float& f )
{
	if( !src.ExpectTokenString( "=" ) )
	{
		return false;
	}
	f = src.ParseFloat();
	return true;
}

/*
============
idAASSettings::ParseVector
============
*/
bool idAASSettings::ParseVector( idLexer& src, idVec3& vec )
{
	if( !src.ExpectTokenString( "=" ) )
	{
		return false;
	}
	return ( src.Parse1DMatrix( 3, vec.ToFloatPtr() ) != 0 );
}

/*
============
idAASSettings::ParseBBoxes
============
*/
bool idAASSettings::ParseBBoxes( idLexer& src )
{
	idToken token;
	idBounds bounds;

	numBoundingBoxes = 0;

	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	while( src.ReadToken( &token ) )
	{
		if( token == "}" )
		{
			return true;
		}
		src.UnreadToken( &token );
		src.Parse1DMatrix( 3, bounds[0].ToFloatPtr() );
		if( !src.ExpectTokenString( "-" ) )
		{
			return false;
		}
		src.Parse1DMatrix( 3, bounds[1].ToFloatPtr() );

		boundingBoxes[numBoundingBoxes++] = bounds;
	}
	return false;
}

/*
============
idAASSettings::FromParser
============
*/
bool idAASSettings::FromParser( idLexer& src )
{
	idToken token;

	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}

	// parse the file
	while( 1 )
	{
		if( !src.ReadToken( &token ) )
		{
			break;
		}

		if( token == "}" )
		{
			break;
		}

		if( token == "bboxes" )
		{
			if( !ParseBBoxes( src ) )
			{
				return false;
			}
		}
		else if( token == "usePatches" )
		{
			if( !ParseBool( src, usePatches ) )
			{
				return false;
			}
		}
		else if( token == "writeBrushMap" )
		{
			if( !ParseBool( src, writeBrushMap ) )
			{
				return false;
			}
		}
		else if( token == "playerFlood" )
		{
			if( !ParseBool( src, playerFlood ) )
			{
				return false;
			}
		}
		else if( token == "allowSwimReachabilities" )
		{
			if( !ParseBool( src, allowSwimReachabilities ) )
			{
				return false;
			}
		}
		else if( token == "allowFlyReachabilities" )
		{
			if( !ParseBool( src, allowFlyReachabilities ) )
			{
				return false;
			}
		}
		else if( token == "fileExtension" )
		{
			src.ExpectTokenString( "=" );
			src.ExpectTokenType( TT_STRING, 0, &token );
			fileExtension = token;
		}
		else if( token == "gravity" )
		{
			ParseVector( src, gravity );
			gravityDir = gravity;
			gravityValue = gravityDir.Normalize();
			invGravityDir = -gravityDir;
		}
		else if( token == "maxStepHeight" )
		{
			if( !ParseFloat( src, maxStepHeight ) )
			{
				return false;
			}
		}
		else if( token == "maxBarrierHeight" )
		{
			if( !ParseFloat( src, maxBarrierHeight ) )
			{
				return false;
			}
		}
		else if( token == "maxWaterJumpHeight" )
		{
			if( !ParseFloat( src, maxWaterJumpHeight ) )
			{
				return false;
			}
		}
		else if( token == "maxFallHeight" )
		{
			if( !ParseFloat( src, maxFallHeight ) )
			{
				return false;
			}
		}
		else if( token == "minFloorCos" )
		{
			if( !ParseFloat( src, minFloorCos ) )
			{
				return false;
			}
		}
		else if( token == "tt_barrierJump" )
		{
			if( !ParseInt( src, tt_barrierJump ) )
			{
				return false;
			}
		}
		else if( token == "tt_startCrouching" )
		{
			if( !ParseInt( src, tt_startCrouching ) )
			{
				return false;
			}
		}
		else if( token == "tt_waterJump" )
		{
			if( !ParseInt( src, tt_waterJump ) )
			{
				return false;
			}
		}
		else if( token == "tt_startWalkOffLedge" )
		{
			if( !ParseInt( src, tt_startWalkOffLedge ) )
			{
				return false;
			}
		}
		else
		{
			src.Error( "invalid token '%s'", token.c_str() );
		}
	}

	if( numBoundingBoxes <= 0 )
	{
		src.Error( "no valid bounding box" );
	}

	return true;
}

/*
============
idAASSettings::FromFile
============
*/
bool idAASSettings::FromFile( const idStr& fileName )
{
	idLexer src( LEXFL_ALLOWPATHNAMES | LEXFL_NOSTRINGESCAPECHARS | LEXFL_NOSTRINGCONCAT );
	idStr name;

	name = fileName;

	common->Printf( "loading %s\n", name.c_str() );

	if( !src.LoadFile( name ) )
	{
		common->Error( "WARNING: couldn't load %s\n", name.c_str() );
		return false;
	}

	if( !src.ExpectTokenString( "settings" ) )
	{
		common->Error( "%s is not a settings file", name.c_str() );
		return false;
	}

	if( !FromParser( src ) )
	{
		common->Error( "failed to parse %s", name.c_str() );
		return false;
	}

	return true;
}

/*
============
idAASSettings::FromDict
============
*/
bool idAASSettings::FromDict( const char* name, const idDict* dict )
{
	idBounds bounds;

	if( !dict->GetVector( "mins", "0 0 0", bounds[ 0 ] ) )
	{
		common->Error( "Missing 'mins' in entityDef '%s'", name );
	}
	if( !dict->GetVector( "maxs", "0 0 0", bounds[ 1 ] ) )
	{
		common->Error( "Missing 'maxs' in entityDef '%s'", name );
	}

	numBoundingBoxes = 1;
	boundingBoxes[0] = bounds;

	if( !dict->GetBool( "usePatches", "0", usePatches ) )
	{
		common->Error( "Missing 'usePatches' in entityDef '%s'", name );
	}

	if( !dict->GetBool( "writeBrushMap", "0", writeBrushMap ) )
	{
		common->Error( "Missing 'writeBrushMap' in entityDef '%s'", name );
	}

	if( !dict->GetBool( "playerFlood", "0", playerFlood ) )
	{
		common->Error( "Missing 'playerFlood' in entityDef '%s'", name );
	}

	if( !dict->GetBool( "allowSwimReachabilities", "0", allowSwimReachabilities ) )
	{
		common->Error( "Missing 'allowSwimReachabilities' in entityDef '%s'", name );
	}

	if( !dict->GetBool( "allowFlyReachabilities", "0", allowFlyReachabilities ) )
	{
		common->Error( "Missing 'allowFlyReachabilities' in entityDef '%s'", name );
	}

	if( !dict->GetString( "fileExtension", "", fileExtension ) )
	{
		common->Error( "Missing 'fileExtension' in entityDef '%s'", name );
	}

	if( !dict->GetVector( "gravity", "0 0 -1066", gravity ) )
	{
		common->Error( "Missing 'gravity' in entityDef '%s'", name );
	}
	gravityDir = gravity;
	gravityValue = gravityDir.Normalize();
	invGravityDir = -gravityDir;

	if( !dict->GetFloat( "maxStepHeight", "0", maxStepHeight ) )
	{
		common->Error( "Missing 'maxStepHeight' in entityDef '%s'", name );
	}

	if( !dict->GetFloat( "maxBarrierHeight", "0", maxBarrierHeight ) )
	{
		common->Error( "Missing 'maxBarrierHeight' in entityDef '%s'", name );
	}

	if( !dict->GetFloat( "maxWaterJumpHeight", "0", maxWaterJumpHeight ) )
	{
		common->Error( "Missing 'maxWaterJumpHeight' in entityDef '%s'", name );
	}

	if( !dict->GetFloat( "maxFallHeight", "0", maxFallHeight ) )
	{
		common->Error( "Missing 'maxFallHeight' in entityDef '%s'", name );
	}

	if( !dict->GetFloat( "minFloorCos", "0", minFloorCos ) )
	{
		common->Error( "Missing 'minFloorCos' in entityDef '%s'", name );
	}

	if( !dict->GetInt( "tt_barrierJump", "0", tt_barrierJump ) )
	{
		common->Error( "Missing 'tt_barrierJump' in entityDef '%s'", name );
	}

	if( !dict->GetInt( "tt_startCrouching", "0", tt_startCrouching ) )
	{
		common->Error( "Missing 'tt_startCrouching' in entityDef '%s'", name );
	}

	if( !dict->GetInt( "tt_waterJump", "0", tt_waterJump ) )
	{
		common->Error( "Missing 'tt_waterJump' in entityDef '%s'", name );
	}

	if( !dict->GetInt( "tt_startWalkOffLedge", "0", tt_startWalkOffLedge ) )
	{
		common->Error( "Missing 'tt_startWalkOffLedge' in entityDef '%s'", name );
	}

	return true;
}


/*
============
idAASSettings::WriteToFile
============
*/
bool idAASSettings::WriteToFile( idFile* fp ) const
{
	int i;

	fp->WriteFloatString( "{\n" );
	fp->WriteFloatString( "\tbboxes\n\t{\n" );
	for( i = 0; i < numBoundingBoxes; i++ )
	{
		fp->WriteFloatString( "\t\t(%f %f %f)-(%f %f %f)\n", boundingBoxes[i][0].x, boundingBoxes[i][0].y,
							  boundingBoxes[i][0].z, boundingBoxes[i][1].x, boundingBoxes[i][1].y, boundingBoxes[i][1].z );
	}
	fp->WriteFloatString( "\t}\n" );
	fp->WriteFloatString( "\tusePatches = %d\n", usePatches );
	fp->WriteFloatString( "\twriteBrushMap = %d\n", writeBrushMap );
	fp->WriteFloatString( "\tplayerFlood = %d\n", playerFlood );
	fp->WriteFloatString( "\tallowSwimReachabilities = %d\n", allowSwimReachabilities );
	fp->WriteFloatString( "\tallowFlyReachabilities = %d\n", allowFlyReachabilities );
	fp->WriteFloatString( "\tfileExtension = \"%s\"\n", fileExtension.c_str() );
	fp->WriteFloatString( "\tgravity = (%f %f %f)\n", gravity.x, gravity.y, gravity.z );
	fp->WriteFloatString( "\tmaxStepHeight = %f\n", maxStepHeight );
	fp->WriteFloatString( "\tmaxBarrierHeight = %f\n", maxBarrierHeight );
	fp->WriteFloatString( "\tmaxWaterJumpHeight = %f\n", maxWaterJumpHeight );
	fp->WriteFloatString( "\tmaxFallHeight = %f\n", maxFallHeight );
	fp->WriteFloatString( "\tminFloorCos = %f\n", minFloorCos );
	fp->WriteFloatString( "\ttt_barrierJump = %d\n", tt_barrierJump );
	fp->WriteFloatString( "\ttt_startCrouching = %d\n", tt_startCrouching );
	fp->WriteFloatString( "\ttt_waterJump = %d\n", tt_waterJump );
	fp->WriteFloatString( "\ttt_startWalkOffLedge = %d\n", tt_startWalkOffLedge );
	fp->WriteFloatString( "}\n" );
	return true;
}

/*
============
idAASSettings::ComputeHash32

WP-AD4 (OD-1): Canonical FNV-1a 32-bit hash over all fields written by WriteToFile.
Normalizes -0.0f to +0.0f and lowercases fileExtension.
============
*/
uint32 idAASSettings::ComputeHash32() const
{
	uint32 h = 2166136261u;
	auto feedBytes = [&]( const void* data, size_t len )
	{
		const byte* p = ( const byte* )data;
		for( size_t i = 0; i < len; i++ )
		{
			h ^= ( uint32 )p[i];
			h *= 16777619u;
		}
	};
	auto feedInt32 = [&]( int32 v )
	{
		feedBytes( &v, sizeof( v ) );
	};
	auto feedBool = [&]( bool b )
	{
		const uint8 v = b ? 1u : 0u;
		feedBytes( &v, sizeof( v ) );
	};
	auto feedFloat = [&]( float v )
	{
		if( v == 0.0f )
		{
			v = 0.0f; // normalize -0.0f to +0.0f
		}
		uint32 bits = 0;
		memcpy( &bits, &v, sizeof( bits ) );
		feedBytes( &bits, sizeof( bits ) );
	};
	auto feedVec3 = [&]( const idVec3& v )
	{
		feedFloat( v.x );
		feedFloat( v.y );
		feedFloat( v.z );
	};

	const int32 numBoxes = Min( Max( numBoundingBoxes, 0 ), MAX_AAS_BOUNDING_BOXES );
	feedInt32( numBoxes );
	for( int32 i = 0; i < numBoxes; i++ )
	{
		feedVec3( boundingBoxes[i][0] );
		feedVec3( boundingBoxes[i][1] );
	}
	feedBool( usePatches );
	// Note: writeBrushMap and playerFlood are per-compile CLI flags (e.g. runAAS -playerFlood),
	// not runtime hull/physics settings, so omit them from settingsHash32 (Fable Minor 7 / OD-1).
	feedBool( allowSwimReachabilities );
	feedBool( allowFlyReachabilities );

	const int32 extLen = fileExtension.Length();
	feedInt32( extLen );
	for( int32 i = 0; i < extLen; i++ )
	{
		const uint8 ch = ( uint8 )idStr::ToLower( fileExtension[i] );
		feedBytes( &ch, sizeof( ch ) );
	}

	feedVec3( gravity );
	feedFloat( maxStepHeight );
	feedFloat( maxBarrierHeight );
	feedFloat( maxWaterJumpHeight );
	feedFloat( maxFallHeight );
	feedFloat( minFloorCos );
	feedInt32( ( int32 )tt_barrierJump );
	feedInt32( ( int32 )tt_startCrouching );
	feedInt32( ( int32 )tt_waterJump );
	feedInt32( ( int32 )tt_startWalkOffLedge );
	return h;
}

/*
============
idAASSettings::ValidForBounds
============
*/
bool idAASSettings::ValidForBounds( const idBounds& bounds ) const
{
	int i;

	for( i = 0; i < 3; i++ )
	{
		if( bounds[0][i] < boundingBoxes[0][0][i] )
		{
			return false;
		}
		if( bounds[1][i] > boundingBoxes[0][1][i] )
		{
			return false;
		}
	}
	return true;
}

/*
============
idAASSettings::ValidEntity
============
*/
bool idAASSettings::ValidEntity( const char* classname ) const
{
	idStr			use_aas;
	idVec3			size;
	idBounds		bounds;

	if( playerFlood )
	{
		if( !strcmp( classname, "info_player_start" ) || !strcmp( classname , "info_player_deathmatch" ) || !strcmp( classname, "func_teleporter" ) )
		{
			return true;
		}
	}

	const idDeclEntityDef* decl = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, classname, false ) );
	if( ( decl != NULL ) && decl->dict.GetString( "use_aas", NULL, use_aas ) && !fileExtension.Icmp( use_aas ) )
	{
		if( decl->dict.GetVector( "mins", NULL, bounds[0] ) )
		{
			decl->dict.GetVector( "maxs", NULL, bounds[1] );
		}
		else if( decl->dict.GetVector( "size", NULL, size ) )
		{
			bounds[ 0 ].Set( size.x * -0.5f, size.y * -0.5f, 0.0f );
			bounds[ 1 ].Set( size.x * 0.5f, size.y * 0.5f, size.z );
		}

		if( !ValidForBounds( bounds ) )
		{
			common->Error( "%s cannot use %s\n", classname, fileExtension.c_str() );
		}

		return true;
	}

	return false;
}


/*
===============================================================================

	idAASFileLocal

===============================================================================
*/

#define AAS_LIST_GRANULARITY	1024
#define AAS_INDEX_GRANULARITY	4096
#define AAS_PLANE_GRANULARITY	4096
#define AAS_VERTEX_GRANULARITY	4096
#define AAS_EDGE_GRANULARITY	4096

/*
================
idAASFileLocal::idAASFileLocal
================
*/
idAASFileLocal::idAASFileLocal()
{
	planeList.SetGranularity( AAS_PLANE_GRANULARITY );
	vertices.SetGranularity( AAS_VERTEX_GRANULARITY );
	edges.SetGranularity( AAS_EDGE_GRANULARITY );
	edgeIndex.SetGranularity( AAS_INDEX_GRANULARITY );
	faces.SetGranularity( AAS_LIST_GRANULARITY );
	faceIndex.SetGranularity( AAS_INDEX_GRANULARITY );
	areas.SetGranularity( AAS_LIST_GRANULARITY );
	nodes.SetGranularity( AAS_LIST_GRANULARITY );
	portals.SetGranularity( AAS_LIST_GRANULARITY );
	portalIndex.SetGranularity( AAS_INDEX_GRANULARITY );
	clusters.SetGranularity( AAS_LIST_GRANULARITY );
	fileTime = 0;	//puncho - R2 router review: no file was read
}

/*
================
idAASFileLocal::~idAASFileLocal
================
*/
idAASFileLocal::~idAASFileLocal()
{
	int i;
	idReachability* reach, *next;
	const bool census = unlikely( aasLoadCensus.GetBool() ) && ( areas.Num() > 0 );
	const uint64 startUs = census ? Sys_Microseconds() : 0;

	for( i = 0; i < areas.Num(); i++ )
	{
		for( reach = areas[i].legacyReach; reach; reach = next )
		{
			next = reach->next;
			//puncho start - R2 router review: a special reachability owns a dictionary and idReachability has
			// no virtual destructor
			if( ( reach->travelType & TFL_SPECIAL ) != 0 )
			{
				delete static_cast<idReachability_Special*>( reach );
			}
			else
			{
				delete reach;
			}
			//puncho end - R2 router review
		}
	}

	ClearFlatReachabilities();

	if( census )
	{
		const uint64 endUs = Sys_Microseconds();
		g_aasLoadCensus.freeAasUs = ( endUs > startUs ) ? ( endUs - startUs ) : 0;
		if( common != NULL )
		{
			common->Printf( "aasLoadCensus [free]: %s freeAasUs=%llu numAreas=%d\n",
							name.c_str(), ( unsigned long long )g_aasLoadCensus.freeAasUs, areas.Num() );
		}
	}
}

/*
================
idAASFileLocal::Clear
================
*/
void idAASFileLocal::Clear()
{
	DeleteReachabilities();
	planeList.Clear();
	vertices.Clear();
	edges.Clear();
	edgeIndex.Clear();
	faces.Clear();
	faceIndex.Clear();
	areas.Clear();
	nodes.Clear();
	portals.Clear();
	portalIndex.Clear();
	clusters.Clear();
}

/*
================
idAASFileLocal::ClearFlatReachabilities
================
*/
void idAASFileLocal::ClearFlatReachabilities()
{
	areaReachOffset.Clear();
	reachHot.Clear();
	revReachOffset.Clear();
	revReachHot.Clear();
	reachCold.Clear();
	specialReaches.Clear();
	flatReachBuilt = false;
}

/*
================
idAASFileLocal::BuildReverseReachCSR
================
*/
void idAASFileLocal::BuildReverseReachCSR()
{
	const bool census = unlikely( aasLoadCensus.GetBool() );
	const uint64 startUs = census ? Sys_Microseconds() : 0;

	const int numAreas = areas.Num();
	const int numReach = reachHot.Num();

	revReachOffset.Resize( numAreas + 1 );
	revReachOffset.SetNum( numAreas + 1 );
	for( int a = 0; a <= numAreas; a++ )
	{
		revReachOffset[a] = 0;
	}

	const aasReachHot_t* hotPtr = reachHot.Ptr();
	for( int r = 0; r < numReach; r++ )
	{
		revReachOffset[hotPtr[r].toAreaNum + 1]++;
	}
	for( int a = 1; a <= numAreas; a++ )
	{
		revReachOffset[a] += revReachOffset[a - 1];
	}

	revReachHot.Resize( numReach );
	revReachHot.SetNum( numReach );

	idList<uint32, TAG_AAS> cursor;
	cursor.Resize( numAreas );
	cursor.SetNum( numAreas );
	for( int a = 0; a < numAreas; a++ )
	{
		cursor[a] = revReachOffset[a + 1];
	}

	// Post-validation I-ORDER-REV: iterating r ascending and decrementing cursor[toAreaNum]
	// places each area's incoming reachabilities in strictly descending reachId order,
	// matching stock LinkReversedReachability() head-prepend order verbatim.
	aasRevReachHot_t* revPtr = revReachHot.Ptr();
	for( int r = 0; r < numReach; r++ )
	{
		const aasReachHot_t& hot = hotPtr[r];
		const uint32 dst = --cursor[hot.toAreaNum];
		aasRevReachHot_t& rev = revPtr[dst];
		rev.fromAreaNum = hot.fromAreaNum;
		rev.travelType = hot.travelType;
		rev.reachId = ( uint32 )r;
		rev.travelTime = hot.travelTime;
		rev.number = hot.number;
	}

	if( census )
	{
		const uint64 endUs = Sys_Microseconds();
		g_aasLoadCensus.linkRevReachUs = ( endUs > startUs ) ? ( endUs - startUs ) : 0;
	}
}

/*
================
idAASFileLocal::FlattenReachabilities

  Note (WP-AD7): Preserves the current areas[a].legacyReach list order (which in the
  compiler is pre-write order, the reverse of post-load I-ORDER-FWD). Write() and
  AASVis_FillData() walk forward and therefore remain byte-identical to stock.
================
*/
void idAASFileLocal::FlattenReachabilities()
{
	ClearFlatReachabilities();

	const int numAreas = areas.Num();
	uint64 total = 0;
	for( int a = 0; a < numAreas; a++ )
	{
		for( const idReachability* reach = areas[a].legacyReach; reach != NULL; reach = reach->next )
		{
			total++;
		}
	}
	if( total > ( uint64 )INT_MAX )
	{
		common->Error( "idAASFileLocal::FlattenReachabilities: total reachability count %llu exceeds INT_MAX", ( unsigned long long )total );
	}

	const int totalInt = ( int )total;
	areaReachOffset.Resize( numAreas + 1 );
	areaReachOffset.SetNum( numAreas + 1 );
	reachHot.Resize( totalInt );
	reachHot.SetNum( totalInt );
	reachCold.Resize( totalInt );
	reachCold.SetNum( totalInt );

	uint32 cursor = 0;
	for( int a = 0; a < numAreas; a++ )
	{
		areaReachOffset[a] = cursor;
		uint32 ord = 0;
		for( const idReachability* reach = areas[a].legacyReach; reach != NULL; reach = reach->next, ord++ )
		{
			if( reach->toAreaNum < 0 || reach->toAreaNum >= numAreas )
			{
				common->Error( "idAASFileLocal::FlattenReachabilities: area %d has a reachability to area %d, the file has %d areas", a, reach->toAreaNum, numAreas );
			}

			aasReachHot_t& hot = reachHot[( int )cursor];
			hot.travelType = reach->travelType;
			hot.toAreaNum = reach->toAreaNum;
			hot.fromAreaNum = a;
			hot.travelTime = reach->travelTime;
			hot.number = ( uint16 )( ( ord > 0xFFFFu ) ? 0xFFFFu : ord );

			aasReachCold_t& cold = reachCold[( int )cursor];
			cold.start = reach->start;
			cold.end = reach->end;
			cold.edgeNum = reach->edgeNum;

			if( reach->travelType == TFL_SPECIAL )
			{
				aasReachSpecial_t& sp = specialReaches.Alloc();
				sp.reachId = cursor;
				sp.dict = static_cast<const idReachability_Special*>( reach )->dict;
			}

			cursor++;
		}
	}
	areaReachOffset[numAreas] = cursor;
	specialReaches.Condense();

	BuildReverseReachCSR();
	flatReachBuilt = true;
}

#if !defined( ID_RETAIL )
/*
================
idAASFileLocal::VerifyFlatReachAgainstLegacy
================
*/
void idAASFileLocal::VerifyFlatReachAgainstLegacy() const
{
	const int numAreas = areas.Num();
	if( !flatReachBuilt )
	{
		common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: flatReachBuilt is false" );
	}
	if( areaReachOffset.Num() != numAreas + 1 || revReachOffset.Num() != numAreas + 1 )
	{
		common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: offset array length mismatch (%d/%d vs %d)",
					   areaReachOffset.Num(), revReachOffset.Num(), numAreas + 1 );
	}
	if( areaReachOffset[0] != 0 || revReachOffset[0] != 0 )
	{
		common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: non-zero base offset" );
	}
	if( reachHot.Num() != reachCold.Num() || revReachHot.Num() != reachHot.Num() ||
			areaReachOffset[numAreas] != ( uint32 )reachHot.Num() ||
			revReachOffset[numAreas] != ( uint32 )revReachHot.Num() )
	{
		common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: total reachability count mismatch" );
	}

	for( int s = 1; s < specialReaches.Num(); s++ )
	{
		if( specialReaches[s - 1].reachId >= specialReaches[s].reachId )
		{
			common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: specialReaches not strictly ascending at %d (%u >= %u)",
						   s, specialReaches[s - 1].reachId, specialReaches[s].reachId );
		}
	}

	int specialSeen = 0;
	for( int a = 0; a < numAreas; a++ )
	{
		const uint32 begin = areaReachOffset[a];
		const uint32 end = areaReachOffset[a + 1];
		const idReachability* leg = areas[a].legacyReach;
		uint32 ord = 0;

		for( uint32 r = begin; r < end; r++, ord++ )
		{
			if( leg == NULL )
			{
				common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: area %d forward count mismatch (legacy shorter at %u)", a, ord );
			}
			const aasReachHot_t& hot = reachHot[( int )r];
			const aasReachCold_t& cold = reachCold[( int )r];

			if( hot.travelType != leg->travelType ||
					hot.toAreaNum != leg->toAreaNum ||
					hot.fromAreaNum != leg->fromAreaNum ||
					hot.fromAreaNum != a ||
					hot.travelTime != leg->travelTime ||
					hot.number != ( uint16 )ord )
			{
				common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: area %d reach %u hot field mismatch", a, r );
			}
			if( memcmp( &cold.start, &leg->start, sizeof( idVec3 ) ) != 0 ||
					memcmp( &cold.end, &leg->end, sizeof( idVec3 ) ) != 0 ||
					cold.edgeNum != leg->edgeNum )
			{
				common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: area %d reach %u cold field mismatch", a, r );
			}

			const idDict* flatDict = GetReachSpecialDict( r );
			if( leg->travelType == TFL_SPECIAL )
			{
				specialSeen++;
				if( flatDict == NULL )
				{
					common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: area %d reach %u missing special dict", a, r );
				}
				const idDict& legDict = static_cast<const idReachability_Special*>( leg )->dict;
				if( flatDict->GetNumKeyVals() != legDict.GetNumKeyVals() )
				{
					common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: area %d reach %u special dict size mismatch (%d vs %d)",
								   a, r, flatDict->GetNumKeyVals(), legDict.GetNumKeyVals() );
				}
				for( int k = 0; k < legDict.GetNumKeyVals(); k++ )
				{
					const idKeyValue* fkv = flatDict->GetKeyVal( k );
					const idKeyValue* lkv = legDict.GetKeyVal( k );
					if( idStr::Cmp( fkv->GetKey().c_str(), lkv->GetKey().c_str() ) != 0 ||
							idStr::Cmp( fkv->GetValue().c_str(), lkv->GetValue().c_str() ) != 0 )
					{
						common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: area %d reach %u special dict entry %d mismatch", a, r, k );
					}
				}
			}
			else if( flatDict != NULL )
			{
				common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: area %d reach %u unexpected special dict", a, r );
			}

			leg = leg->next;
		}
		if( leg != NULL )
		{
			common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: area %d forward count mismatch (legacy longer)", a );
		}
	}
	if( specialSeen != specialReaches.Num() )
	{
		common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: specialReaches count mismatch (%d vs %d)", specialSeen, specialReaches.Num() );
	}

	for( int a = 0; a < numAreas; a++ )
	{
		const uint32 begin = revReachOffset[a];
		const uint32 end = revReachOffset[a + 1];
		const idReachability* leg = areas[a].legacyRevReach;

		for( uint32 ri = begin; ri < end; ri++ )
		{
			if( leg == NULL )
			{
				common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: area %d reverse count mismatch (legacy shorter)", a );
			}
			const aasRevReachHot_t& rev = revReachHot[( int )ri];
			if( rev.reachId >= ( uint32 )reachHot.Num() )
			{
				common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: area %d rev %u out-of-range reachId %u", a, ri, rev.reachId );
			}
			if( ri > begin && revReachHot[( int )( ri - 1 )].reachId <= rev.reachId )
			{
				common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: area %d reverse reachIds not strictly descending at %u", a, ri );
			}

			const aasReachHot_t& hot = reachHot[( int )rev.reachId];
			const aasReachCold_t& cold = reachCold[( int )rev.reachId];
			if( hot.toAreaNum != a ||
					rev.fromAreaNum != hot.fromAreaNum ||
					rev.travelType != hot.travelType ||
					rev.travelTime != hot.travelTime ||
					rev.number != hot.number ||
					rev.fromAreaNum != leg->fromAreaNum ||
					rev.travelType != leg->travelType ||
					rev.travelTime != leg->travelTime ||
					memcmp( &cold.start, &leg->start, sizeof( idVec3 ) ) != 0 ||
					memcmp( &cold.end, &leg->end, sizeof( idVec3 ) ) != 0 ||
					cold.edgeNum != leg->edgeNum )
			{
				common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: area %d rev %u (reachId %u) field mismatch", a, ri, rev.reachId );
			}

			leg = leg->rev_next;
		}
		if( leg != NULL )
		{
			common->Error( "idAASFileLocal::VerifyFlatReachAgainstLegacy: area %d reverse count mismatch (legacy longer)", a );
		}
	}
}
#endif

/*
================
idAASFileLocal::Write
================
*/
bool idAASFileLocal::Write( const idStr& fileName, unsigned int mapFileCRC )
{
	int i, num;
	idFile* aasFile;
	idReachability* reach;

	common->Printf( "[Write AAS]\n" );
	common->Printf( "writing %s\n", fileName.c_str() );

	name = fileName;
	crc = mapFileCRC;

	aasFile = fileSystem->OpenFileWrite( fileName, "fs_basepath" );
	if( !aasFile )
	{
		common->Warning( "Error opening %s", fileName.c_str() ); //puncho - TC1: let the builder clean up
		return false;
	}

	//puncho - TC1: checked completion, including abort on unwind.
	idFile_WriteBuffer bufferedFile;
	bufferedFile.Init( aasFile );
	aasFile = &bufferedFile;

	aasFile->WriteFloatString( "%s \"%s\"\n\n", AAS_FILEID, AAS_FILEVERSION );
	aasFile->WriteFloatString( "%u\n\n", mapFileCRC );

	// write out the settings
	aasFile->WriteFloatString( "settings\n" );
	settings.WriteToFile( aasFile );

	// write out planes
	aasFile->WriteFloatString( "planes %d {\n", planeList.Num() );
	for( i = 0; i < planeList.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %f %f %f %f )\n", i,
								   planeList[i].Normal().x, planeList[i].Normal().y, planeList[i].Normal().z, planeList[i].Dist() );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out vertices
	aasFile->WriteFloatString( "vertices %d {\n", vertices.Num() );
	for( i = 0; i < vertices.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %f %f %f )\n", i, vertices[i].x, vertices[i].y, vertices[i].z );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out edges
	aasFile->WriteFloatString( "edges %d {\n", edges.Num() );
	for( i = 0; i < edges.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d %d )\n", i, edges[i].vertexNum[0], edges[i].vertexNum[1] );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out edgeIndex
	aasFile->WriteFloatString( "edgeIndex %d {\n", edgeIndex.Num() );
	for( i = 0; i < edgeIndex.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d )\n", i, edgeIndex[i] );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out faces
	aasFile->WriteFloatString( "faces %d {\n", faces.Num() );
	for( i = 0; i < faces.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d %d %d %d %d %d )\n", i, faces[i].planeNum, faces[i].flags,
								   faces[i].areas[0], faces[i].areas[1], faces[i].firstEdge, faces[i].numEdges );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out faceIndex
	aasFile->WriteFloatString( "faceIndex %d {\n", faceIndex.Num() );
	for( i = 0; i < faceIndex.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d )\n", i, faceIndex[i] );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out areas
	aasFile->WriteFloatString( "areas %d {\n", areas.Num() );
	for( i = 0; i < areas.Num(); i++ )
	{
		if( HasFlatReach() )
		{
			const uint32 begin = areaReachOffset[i];
			const uint32 end = areaReachOffset[i + 1];
			num = ( int )( end - begin );
			aasFile->WriteFloatString( "\t%d ( %d %d %d %d %d %d ) %d {\n", i, areas[i].flags, areas[i].contents,
									   areas[i].firstFace, areas[i].numFaces, areas[i].cluster, areas[i].clusterAreaNum, num );
			for( uint32 r = begin; r < end; r++ )
			{
				Reachability_WriteFlat( aasFile, reachHot[( int )r], reachCold[( int )r] );
				if( reachHot[( int )r].travelType == TFL_SPECIAL )
				{
					Reachability_Special_WriteDict( aasFile, GetReachSpecialDict( r ) );
				}
				aasFile->WriteFloatString( "\n" );
			}
		}
		else
		{
			for( num = 0, reach = areas[i].legacyReach; reach; reach = reach->next )
			{
				num++;
			}
			aasFile->WriteFloatString( "\t%d ( %d %d %d %d %d %d ) %d {\n", i, areas[i].flags, areas[i].contents,
									   areas[i].firstFace, areas[i].numFaces, areas[i].cluster, areas[i].clusterAreaNum, num );
			for( reach = areas[i].legacyReach; reach; reach = reach->next )
			{
				Reachability_Write( aasFile, reach );
				switch( reach->travelType )
				{
					case TFL_SPECIAL:
						Reachability_Special_Write( aasFile, static_cast<idReachability_Special*>( reach ) );
						break;
				}
				aasFile->WriteFloatString( "\n" );
			}
		}
		aasFile->WriteFloatString( "\t}\n" );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out nodes
	aasFile->WriteFloatString( "nodes %d {\n", nodes.Num() );
	for( i = 0; i < nodes.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d %d %d )\n", i, nodes[i].planeNum, nodes[i].children[0], nodes[i].children[1] );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out portals
	aasFile->WriteFloatString( "portals %d {\n", portals.Num() );
	for( i = 0; i < portals.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d %d %d %d %d )\n", i, portals[i].areaNum, portals[i].clusters[0],
								   portals[i].clusters[1], portals[i].clusterAreaNum[0], portals[i].clusterAreaNum[1] );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out portalIndex
	aasFile->WriteFloatString( "portalIndex %d {\n", portalIndex.Num() );
	for( i = 0; i < portalIndex.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d )\n", i, portalIndex[i] );
	}
	aasFile->WriteFloatString( "}\n" );

	// write out clusters
	aasFile->WriteFloatString( "clusters %d {\n", clusters.Num() );
	for( i = 0; i < clusters.Num(); i++ )
	{
		aasFile->WriteFloatString( "\t%d ( %d %d %d %d )\n", i, clusters[i].numAreas, clusters[i].numReachableAreas,
								   clusters[i].firstPortal, clusters[i].numPortals );
	}
	aasFile->WriteFloatString( "}\n" );

	// close file
	//puncho - TC1
	if( !bufferedFile.Close() )
	{
		common->Warning( "Error writing %s", fileName.c_str() );
		return false;
	}

	common->Printf( "done.\n" );

	return true;
}

/*
================
idAASFileLocal::ParseIndex
================
*/
bool idAASFileLocal::ParseIndex( idLexer& src, idList<aasIndex_t>& indexes )
{
	int numIndexes, i;
	aasIndex_t index;

	numIndexes = src.ParseInt();
	indexes.Resize( numIndexes );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numIndexes; i++ )
	{
		src.ParseInt();
		src.ExpectTokenString( "(" );
		index = src.ParseInt();
		src.ExpectTokenString( ")" );
		indexes.Append( index );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}

/*
================
idAASFileLocal::ParsePlanes
================
*/
bool idAASFileLocal::ParsePlanes( idLexer& src )
{
	int numPlanes, i;
	idPlane plane;
	idVec4 vec;

	numPlanes = src.ParseInt();
	planeList.Resize( numPlanes );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numPlanes; i++ )
	{
		src.ParseInt();
		if( !src.Parse1DMatrix( 4, vec.ToFloatPtr() ) )
		{
			return false;
		}
		plane.SetNormal( vec.ToVec3() );
		plane.SetDist( vec[3] );
		planeList.Append( plane );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}

/*
================
idAASFileLocal::ParseVertices
================
*/
bool idAASFileLocal::ParseVertices( idLexer& src )
{
	int numVertices, i;
	idVec3 vec;

	numVertices = src.ParseInt();
	vertices.Resize( numVertices );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numVertices; i++ )
	{
		src.ParseInt();
		if( !src.Parse1DMatrix( 3, vec.ToFloatPtr() ) )
		{
			return false;
		}
		vertices.Append( vec );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}

/*
================
idAASFileLocal::ParseEdges
================
*/
bool idAASFileLocal::ParseEdges( idLexer& src )
{
	int numEdges, i;
	aasEdge_t edge;

	numEdges = src.ParseInt();
	edges.Resize( numEdges );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numEdges; i++ )
	{
		src.ParseInt();
		src.ExpectTokenString( "(" );
		edge.vertexNum[0] = src.ParseInt();
		edge.vertexNum[1] = src.ParseInt();
		src.ExpectTokenString( ")" );
		edges.Append( edge );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}

/*
================
idAASFileLocal::ParseFaces
================
*/
bool idAASFileLocal::ParseFaces( idLexer& src )
{
	int numFaces, i;
	aasFace_t face;

	numFaces = src.ParseInt();
	faces.Resize( numFaces );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numFaces; i++ )
	{
		src.ParseInt();
		src.ExpectTokenString( "(" );
		face.planeNum = src.ParseInt();
		face.flags = src.ParseInt();
		face.areas[0] = src.ParseInt();
		face.areas[1] = src.ParseInt();
		face.firstEdge = src.ParseInt();
		face.numEdges = src.ParseInt();
		src.ExpectTokenString( ")" );
		faces.Append( face );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}

/*
================
idAASFileLocal::ParseReachabilities
================
*/
bool idAASFileLocal::ParseReachabilities( idLexer& src, int areaNum, bool useFlat, bool buildLegacy )
{
	int num, j;
	aasArea_t* area;
	idReachability reach, *newReach;
	idReachability_Special* special;
	const bool census = unlikely( aasLoadCensus.GetBool() );
	const uint64 startUs = census ? Sys_Microseconds() : 0;
	uint64 heapBytes = 0;

	area = &areas[areaNum];
	area->legacyReach = NULL;
	area->legacyRevReach = NULL;
	area->travelFlags = AreaContentsTravelFlags( areaNum );

	num = src.ParseInt();
	if( num < 0 || num > 0xFFFF )
	{
		src.Error( "idAASFileLocal::ParseReachabilities: area %d has %d reachabilities (max 65535)", areaNum, num );
		return false;
	}
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}

	if( useFlat )
	{
		const uint32 base = areaReachOffset[areaNum];
		if( ( uint64 )base + ( uint64 )num > ( uint64 )INT_MAX )
		{
			src.Error( "idAASFileLocal::ParseReachabilities: total reachability count exceeds INT_MAX at area %d", areaNum );
			return false;
		}
		const int needed = ( int )( base + ( uint32 )num );
		if( needed > reachHot.NumAllocated() )
		{
			int newCap = Max( 1024, reachHot.NumAllocated() );
			while( newCap < needed )
			{
				if( newCap > INT_MAX / 2 )
				{
					newCap = needed;
					break;
				}
				newCap *= 2;
			}
			reachHot.Resize( newCap );
			reachCold.Resize( newCap );
		}
		reachHot.SetNum( needed );
		reachCold.SetNum( needed );

		const int specialStart = specialReaches.Num();

		for( j = 0; j < num; j++ )
		{
			Reachability_Read( src, &reach );

			const uint32 ord = ( uint32 )( num - 1 - j );
			const uint32 reachId = base + ord;

			aasReachHot_t& hot = reachHot[( int )reachId];
			hot.travelType = reach.travelType;
			hot.toAreaNum = reach.toAreaNum;
			hot.fromAreaNum = areaNum;
			hot.travelTime = reach.travelTime;
			hot.number = ( uint16 )ord;

			aasReachCold_t& cold = reachCold[( int )reachId];
			cold.start = reach.start;
			cold.end = reach.end;
			cold.edgeNum = reach.edgeNum;

			int specialIdx = -1;
			if( reach.travelType == TFL_SPECIAL )
			{
				specialIdx = specialReaches.Num();
				aasReachSpecial_t& sp = specialReaches.Alloc();
				sp.reachId = reachId;
				Reachability_Special_ReadDict( src, sp.dict );
			}

			if( buildLegacy )
			{
				if( ( reach.travelType & TFL_SPECIAL ) != 0 )
				{
					newReach = special = new( TAG_AAS ) idReachability_Special();
					if( specialIdx >= 0 )
					{
						special->dict = specialReaches[specialIdx].dict;
					}
				}
				else
				{
					newReach = new( TAG_AAS ) idReachability();
				}
				newReach->CopyBase( reach );
				newReach->fromAreaNum = areaNum;
				newReach->next = area->legacyReach;
				area->legacyReach = newReach;
			}
		}

		// Reverse this area's specialReaches slice in place so specialReaches is globally strictly ascending by reachId
		const int specialEnd = specialReaches.Num();
		for( int lo = specialStart, hi = specialEnd - 1; lo < hi; lo++, hi-- )
		{
			const uint32 tmpId = specialReaches[lo].reachId;
			specialReaches[lo].reachId = specialReaches[hi].reachId;
			specialReaches[hi].reachId = tmpId;

			idDict tmpDict;
			tmpDict.TransferKeyValues( specialReaches[lo].dict );
			specialReaches[lo].dict.TransferKeyValues( specialReaches[hi].dict );
			specialReaches[hi].dict.TransferKeyValues( tmpDict );
		}

		areaReachOffset[areaNum + 1] = base + ( uint32 )num;
	}
	else
	{
		for( j = 0; j < num; j++ )
		{
			Reachability_Read( src, &reach );
			//puncho start - R2 router review: the kind of object follows the special bit, as the two deletes do
			// (the destructor and DeleteReachabilities). The dictionary is read where the writer writes one, for
			// the value TFL_SPECIAL alone, so the file format is as it was.
			if( ( reach.travelType & TFL_SPECIAL ) != 0 )
			{
				newReach = special = new( TAG_AAS ) idReachability_Special();
				if( reach.travelType == TFL_SPECIAL )
				{
					Reachability_Special_Read( src, special );
				}
				if( census )
				{
					heapBytes += ( uint64 )sizeof( idReachability_Special );
				}
			}
			else
			{
				newReach = new( TAG_AAS ) idReachability();
				if( census )
				{
					heapBytes += ( uint64 )sizeof( idReachability );
				}
			}
			//puncho end - R2 router review
			newReach->CopyBase( reach );
			newReach->fromAreaNum = areaNum;
			newReach->next = area->legacyReach;
			area->legacyReach = newReach;
		}
	}

	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}

	if( census )
	{
		const uint64 endUs = Sys_Microseconds();
		g_aasLoadCensus.parseReachUs += ( endUs > startUs ) ? ( endUs - startUs ) : 0;
		g_aasLoadCensus.numReach += ( uint64 )num;
		if( !useFlat )
		{
			g_aasLoadCensus.reachHeapBytesEst += heapBytes;
		}
	}
	return true;
}

/*
================
idAASFileLocal::LinkReversedReachability
================
*/
void idAASFileLocal::LinkReversedReachability()
{
	int i;
	idReachability* reach;
	const bool census = unlikely( aasLoadCensus.GetBool() );
	const uint64 startUs = census ? Sys_Microseconds() : 0;

	// link reversed reachabilities
	for( i = 0; i < areas.Num(); i++ )
	{
		for( reach = areas[i].legacyReach; reach; reach = reach->next )
		{
			reach->rev_next = areas[reach->toAreaNum].legacyRevReach;
			areas[reach->toAreaNum].legacyRevReach = reach;
		}
	}

	if( census )
	{
		const uint64 endUs = Sys_Microseconds();
		g_aasLoadCensus.linkRevReachUs = ( endUs > startUs ) ? ( endUs - startUs ) : 0;
	}
}

/*
================
idAASFileLocal::ParseAreas
================
*/
bool idAASFileLocal::ParseAreas( idLexer& src )
{
	int numAreas, i;
	aasArea_t area;
	const bool useFlat = aas_flatReach.GetBool();
	const bool verify = useFlat && AAS_FlatReachVerifyEnabled();

	ClearFlatReachabilities();

	if( areas.Num() > 0 )
	{
		src.Error( "idAASFileLocal::ParseAreas: duplicate areas block" );
		return false;
	}

	numAreas = src.ParseInt();
	if( numAreas < 0 )
	{
		src.Error( "idAASFileLocal::ParseAreas: negative area count %d", numAreas );
		return false;
	}
	areas.Resize( numAreas );
	if( useFlat )
	{
		areaReachOffset.Resize( numAreas + 1 );
		areaReachOffset.SetNum( numAreas + 1 );
		areaReachOffset[0] = 0;
		const int initialReachCap = Max( 1024, ( numAreas > ( INT_MAX / 4 ) ) ? INT_MAX : ( numAreas * 4 ) );
		reachHot.Resize( initialReachCap );
		reachCold.Resize( initialReachCap );
	}
	if( !src.ExpectTokenString( "{" ) )
	{
		if( useFlat )
		{
			ClearFlatReachabilities();
		}
		return false;
	}
	for( i = 0; i < numAreas; i++ )
	{
		src.ParseInt();
		src.ExpectTokenString( "(" );
		area.flags = src.ParseInt();
		area.contents = src.ParseInt();
		area.firstFace = src.ParseInt();
		area.numFaces = src.ParseInt();
		area.cluster = src.ParseInt();
		area.clusterAreaNum = src.ParseInt();
		area.legacyReach = NULL;
		area.legacyRevReach = NULL;
		src.ExpectTokenString( ")" );
		areas.Append( area );
		if( !ParseReachabilities( src, i, useFlat, !useFlat || verify ) )
		{
			if( useFlat )
			{
				ClearFlatReachabilities();
			}
			return false;
		}
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		if( useFlat )
		{
			ClearFlatReachabilities();
		}
		return false;
	}

	//puncho start - R2 widening: a reachability's target is used as an index by LinkReversedReachability and
	// by the routing; a number outside the file's areas is refused here
	if( useFlat )
	{
		for( int r = 0; r < reachHot.Num(); r++ )
		{
			const aasReachHot_t& hot = reachHot[r];
			if( hot.toAreaNum < 0 || hot.toAreaNum >= areas.Num() )
			{
				src.Error( "idAASFileLocal::ParseAreas: area %d has a reachability to area %d, the file has %d areas", hot.fromAreaNum, hot.toAreaNum, areas.Num() );
				ClearFlatReachabilities();
				return false;
			}
		}
	}
	else
	{
		for( i = 0; i < areas.Num(); i++ )
		{
			for( const idReachability* reach = areas[i].legacyReach; reach; reach = reach->next )
			{
				if( reach->toAreaNum < 0 || reach->toAreaNum >= areas.Num() )
				{
					src.Error( "idAASFileLocal::ParseAreas: area %d has a reachability to area %d, the file has %d areas", i, reach->toAreaNum, areas.Num() );
					return false;
				}
			}
		}
	}
	//puncho end - R2 widening

	if( useFlat )
	{
		reachHot.Condense();
		reachCold.Condense();
		specialReaches.Condense();
		BuildReverseReachCSR();
		flatReachBuilt = true;
#if !defined( ID_RETAIL )
		if( verify )
		{
			const uint64 savedLinkUs = g_aasLoadCensus.linkRevReachUs;
			LinkReversedReachability();
			g_aasLoadCensus.linkRevReachUs = savedLinkUs;
			legacyReachBuilt = true;
			VerifyFlatReachAgainstLegacy();
		}
#endif
	}
	else
	{
		LinkReversedReachability();
		legacyReachBuilt = true;
	}

	return true;
}

/*
================
idAASFileLocal::ParseNodes
================
*/
bool idAASFileLocal::ParseNodes( idLexer& src )
{
	int numNodes, i;
	aasNode_t node;

	numNodes = src.ParseInt();
	nodes.Resize( numNodes );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numNodes; i++ )
	{
		src.ParseInt();
		src.ExpectTokenString( "(" );
		node.planeNum = src.ParseInt();
		node.children[0] = src.ParseInt();
		node.children[1] = src.ParseInt();
		src.ExpectTokenString( ")" );
		nodes.Append( node );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}

/*
================
idAASFileLocal::ParsePortals
================
*/
bool idAASFileLocal::ParsePortals( idLexer& src )
{
	int numPortals, i;
	aasPortal_t portal;

	numPortals = src.ParseInt();
	portals.Resize( numPortals );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numPortals; i++ )
	{
		src.ParseInt();
		src.ExpectTokenString( "(" );
		portal.areaNum = src.ParseInt();
		portal.clusters[0] = src.ParseInt();
		portal.clusters[1] = src.ParseInt();
		portal.clusterAreaNum[0] = src.ParseInt();
		portal.clusterAreaNum[1] = src.ParseInt();
		src.ExpectTokenString( ")" );
		portals.Append( portal );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}

/*
================
idAASFileLocal::ParseClusters
================
*/
bool idAASFileLocal::ParseClusters( idLexer& src )
{
	int numClusters, i;
	aasCluster_t cluster;

	numClusters = src.ParseInt();
	clusters.Resize( numClusters );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numClusters; i++ )
	{
		src.ParseInt();
		src.ExpectTokenString( "(" );
		cluster.numAreas = src.ParseInt();
		cluster.numReachableAreas = src.ParseInt();
		cluster.firstPortal = src.ParseInt();
		cluster.numPortals = src.ParseInt();
		src.ExpectTokenString( ")" );
		clusters.Append( cluster );
	}
	if( !src.ExpectTokenString( "}" ) )
	{
		return false;
	}
	return true;
}

/*
================
idAASFileLocal::FinishAreas
================
*/
void idAASFileLocal::FinishAreas()
{
	int i;
	int airCount[3] = { 0, 0, 0 };	//puncho - 2C-1 F5: the areas without floor faces: kept, mean, nearest
	const bool census = unlikely( aasLoadCensus.GetBool() );
	const uint64 startUs = census ? Sys_Microseconds() : 0;

	for( i = 0; i < areas.Num(); i++ )
	{
		//puncho start - 2C-1 F5
		int airTier = -1;
		areas[i].center = AreaReachableGoal( i, &airTier );
		if( airTier >= 0 )
		{
			airCount[airTier]++;
		}
		//puncho end - 2C-1 F5
		areas[i].bounds = AreaBounds( i );
	}
	//puncho start - 2C-1 F5: only with aas_runtimeFixes 1 and an area without floor faces (never in the compiler's own
	// FinishAreas, which runs before any reachable flag; the router stage after a compile loads the file and prints it)
	const int numAir = airCount[0] + airCount[1] + airCount[2];
	if( numAir > 0 )
	{
		common->Printf( "aas %s: air centres %d mean %d nearest %d kept %d\n", name.c_str(), numAir, airCount[1], airCount[2], airCount[0] );
	}
	//puncho end - 2C-1 F5

	if( census )
	{
		const uint64 endUs = Sys_Microseconds();
		g_aasLoadCensus.finishAreasUs = ( endUs > startUs ) ? ( endUs - startUs ) : 0;
	}
}

/*
================
idAASFileLocal::Load
================
*/
bool idAASFileLocal::Load( const idStr& fileName, unsigned int mapFileCRC )
{
	idLexer src( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGESCAPECHARS | LEXFL_NOSTRINGCONCAT | LEXFL_ALLOWPATHNAMES );
	idToken token;
	int depth;
	unsigned int c;
	const bool census = unlikely( aasLoadCensus.GetBool() );
	const uint64 loadStartUs = census ? Sys_Microseconds() : 0;

	name = fileName;
	crc = mapFileCRC;

	common->Printf( "[Load AAS]\n" );
	common->Printf( "loading %s\n", name.c_str() );

	if( !src.LoadFile( name ) )
	{
		return false;
	}
	fileTime = src.GetFileTime();	//puncho - R2 router review: the time of the file that was read

	if( !src.ExpectTokenString( AAS_FILEID ) )
	{
		common->Warning( "Not an AAS file: '%s'", name.c_str() );
		return false;
	}

	if( !src.ReadToken( &token ) || token != AAS_FILEVERSION )
	{
		common->Warning( "AAS file '%s' has version %s instead of %s", name.c_str(), token.c_str(), AAS_FILEVERSION );
		return false;
	}

	if( !src.ExpectTokenType( TT_NUMBER, TT_INTEGER, &token ) )
	{
		common->Warning( "AAS file '%s' has no map file CRC", name.c_str() );
		return false;
	}

	c = token.GetUnsignedLongValue();
	if( mapFileCRC && c != mapFileCRC )
	{
		common->Warning( "AAS file '%s' is out of date", name.c_str() );
		return false;
	}

	// clear the file in memory
	Clear();
	if( census )
	{
		g_aasLoadCensus = {};
	}

	// parse the file
	while( 1 )
	{
		if( !src.ReadToken( &token ) )
		{
			break;
		}

		if( token == "settings" )
		{
			if( !settings.FromParser( src ) )
			{
				return false;
			}
		}
		else if( token == "planes" )
		{
			if( !ParsePlanes( src ) )
			{
				return false;
			}
		}
		else if( token == "vertices" )
		{
			if( !ParseVertices( src ) )
			{
				return false;
			}
		}
		else if( token == "edges" )
		{
			if( !ParseEdges( src ) )
			{
				return false;
			}
		}
		else if( token == "edgeIndex" )
		{
			if( !ParseIndex( src, edgeIndex ) )
			{
				return false;
			}
		}
		else if( token == "faces" )
		{
			if( !ParseFaces( src ) )
			{
				return false;
			}
		}
		else if( token == "faceIndex" )
		{
			if( !ParseIndex( src, faceIndex ) )
			{
				return false;
			}
		}
		else if( token == "areas" )
		{
			if( !ParseAreas( src ) )
			{
				return false;
			}
		}
		else if( token == "nodes" )
		{
			if( !ParseNodes( src ) )
			{
				return false;
			}
		}
		else if( token == "portals" )
		{
			if( !ParsePortals( src ) )
			{
				return false;
			}
		}
		else if( token == "portalIndex" )
		{
			if( !ParseIndex( src, portalIndex ) )
			{
				return false;
			}
		}
		else if( token == "clusters" )
		{
			if( !ParseClusters( src ) )
			{
				return false;
			}
		}
		else
		{
			src.Error( "idAASFileLocal::Load: bad token \"%s\"", token.c_str() );
			return false;
		}
	}

	FinishAreas();

	depth = MaxTreeDepth();
	if( depth > MAX_AAS_TREE_DEPTH )
	{
		src.Error( "idAASFileLocal::Load: tree depth = %d", depth );
	}

	common->UpdateLevelLoadPacifier();

	common->Printf( "done.\n" );

	if( census )
	{
		if( flatReachBuilt )
		{
			uint64 flatBytes = ( uint64 )areaReachOffset.Allocated()
							 + ( uint64 )reachHot.Allocated()
							 + ( uint64 )revReachOffset.Allocated()
							 + ( uint64 )revReachHot.Allocated()
							 + ( uint64 )reachCold.Allocated()
							 + ( uint64 )specialReaches.Allocated();
			for( int k = 0; k < specialReaches.Num(); k++ )
			{
				flatBytes += ( uint64 )specialReaches[k].dict.Allocated();
			}
			g_aasLoadCensus.reachHeapBytesEst = flatBytes;
		}
		const uint64 loadEndUs = Sys_Microseconds();
		g_aasLoadCensus.parseTotalUs = ( loadEndUs > loadStartUs ) ? ( loadEndUs - loadStartUs ) : 0;
		g_aasLoadCensus.numAreas = ( uint64 )areas.Num();
		common->Printf( "aasLoadCensus [load]: %s parseTotalUs=%llu parseReachUs=%llu linkRevReachUs=%llu finishAreasUs=%llu numAreas=%llu numReach=%llu reachHeapBytesEst=%llu (%.2f MB)\n",
						name.c_str(),
						( unsigned long long )g_aasLoadCensus.parseTotalUs,
						( unsigned long long )g_aasLoadCensus.parseReachUs,
						( unsigned long long )g_aasLoadCensus.linkRevReachUs,
						( unsigned long long )g_aasLoadCensus.finishAreasUs,
						( unsigned long long )g_aasLoadCensus.numAreas,
						( unsigned long long )g_aasLoadCensus.numReach,
						( unsigned long long )g_aasLoadCensus.reachHeapBytesEst,
						( double )g_aasLoadCensus.reachHeapBytesEst / ( 1024.0 * 1024.0 ) );
	}

	return true;
}

/*
================
idAASFileLocal::MemorySize
================
*/
int idAASFileLocal::MemorySize() const
{
	int size;

	size = planeList.Size();
	size += vertices.Size();
	size += edges.Size();
	size += edgeIndex.Size();
	size += faces.Size();
	size += faceIndex.Size();
	size += areas.Size();
	size += nodes.Size();
	size += portals.Size();
	size += portalIndex.Size();
	size += clusters.Size();
	if( flatReachBuilt )
	{
		size_t flatBytes = areaReachOffset.Allocated()
						 + reachHot.Allocated()
						 + revReachOffset.Allocated()
						 + revReachHot.Allocated()
						 + reachCold.Allocated()
						 + specialReaches.Allocated();
		for( int k = 0; k < specialReaches.Num(); k++ )
		{
			flatBytes += specialReaches[k].dict.Allocated();
		}
		size += ( int )flatBytes;
	}
	else
	{
		size += sizeof( idReachability_Walk ) * NumReachabilities();
	}

	return size;
}

/*
================
idAASFileLocal::PrintInfo
================
*/
void idAASFileLocal::PrintInfo() const
{
	common->Printf( "%6d KB file size\n", MemorySize() >> 10 );
	common->Printf( "%6d areas\n", areas.Num() );
	common->Printf( "%6d max tree depth\n", MaxTreeDepth() );
	ReportRoutingEfficiency();
}

/*
================
idAASFileLocal::NumReachabilities
================
*/
int idAASFileLocal::NumReachabilities() const
{
	if( flatReachBuilt )
	{
		return reachHot.Num();
	}

	int i, num;
	idReachability* reach;

	num = 0;
	for( i = 0; i < areas.Num(); i++ )
	{
		for( reach = areas[i].legacyReach; reach; reach = reach->next )
		{
			num++;
		}
	}
	return num;
}

/*
================
idAASFileLocal::ReportRoutingEfficiency
================
*/
void idAASFileLocal::ReportRoutingEfficiency() const
{
	int numReachableAreas, i, n;
	long long total;	//puncho - R2 widening: was int; one cluster of 46,341 areas squares past an int

	numReachableAreas = 0;
	total = 0;
	for( i = 0; i < clusters.Num(); i++ )
	{
		n = clusters[i].numReachableAreas;
		numReachableAreas += n;
		total += ( long long )n * n;
	}
	total += ( long long )numReachableAreas * portals.Num();

	common->Printf( "%6d reachable areas\n", numReachableAreas );
	common->Printf( "%6d reachabilities\n", NumReachabilities() );
	common->Printf( "%6lld KB max routing cache\n", ( total * 4 ) >> 10 );	//puncho - R2 widening: an entry is a 16-bit time and a 16-bit selector (was 3 bytes)
}

/*
================
idAASFileLocal::DeleteReachabilities
================
*/
void idAASFileLocal::DeleteReachabilities()
{
	int i;
	idReachability* reach, *nextReach;

	for( i = 0; i < areas.Num(); i++ )
	{
		for( reach = areas[i].legacyReach; reach; reach = nextReach )
		{
			nextReach = reach->next;
			//puncho start - R2 router review: a special reachability owns a dictionary and idReachability has
			// no virtual destructor
			if( ( reach->travelType & TFL_SPECIAL ) != 0 )
			{
				delete static_cast<idReachability_Special*>( reach );
			}
			else
			{
				delete reach;
			}
			//puncho end - R2 router review
		}
		areas[i].legacyReach = NULL;
		areas[i].legacyRevReach = NULL;
	}

	legacyReachBuilt = false;
	ClearFlatReachabilities();
}

/*
================
idAASFileLocal::DeleteClusters
================
*/
void idAASFileLocal::DeleteClusters()
{
	aasPortal_t portal;
	aasCluster_t cluster;

	portals.Clear();
	portalIndex.Clear();
	clusters.Clear();

	// first portal is a dummy
	memset( &portal, 0, sizeof( portal ) );
	portals.Append( portal );

	// first cluster is a dummy
	memset( &cluster, 0, sizeof( cluster ) );
	clusters.Append( cluster );
}
