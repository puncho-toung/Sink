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
#include "../idlib/hashing/FNV64.h"
#include "../idlib/MapInline.h"
#include "../cm/CollisionModel.h"
#include "../framework/DeclEntityDef.h"

// WP-AD0: Defined here (not SysCvar.cpp) so both game and rbdmap link cleanly.
idCVar aasLoadCensus( "aasLoadCensus", "0", CVAR_SYSTEM | CVAR_BOOL, "WP-AD0: log AAS load/parse/link/traveltime/router/free timers and memory" );
aasLoadCensus_t g_aasLoadCensus = {};

// WP-AD3: Defined here so both game and rbdmap link cleanly.
idCVar aas_flatReach( "aas_flatReach", "1", CVAR_SYSTEM | CVAR_BOOL | CVAR_INIT | CVAR_NOCHEAT, "WP-AD3: store AAS reachabilities in flat CSR hot/cold arrays (0 = legacy linked lists)" );
idCVar aas_flatReachVerify( "aas_flatReachVerify", "0", CVAR_SYSTEM | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD3: verify flat CSR reachability structures against legacy linked lists at load and runtime (non-retail only)" );

// WP-AD4 (OD-1): Defined here so both game and rbdmap link cleanly.
idCVar aas_strictSettings( "aas_strictSettings", "0", CVAR_SYSTEM | CVAR_BOOL, "WP-AD4 (OD-1): 0 = developer warning on AAS settings hash mismatch vs aas.def; 1 = hard error" );

// WP-AD7: Flat binary .baas container toggles.
idCVar aas_writeBinary( "aas_writeBinary", "1", CVAR_SYSTEM | CVAR_BOOL, "WP-AD7: write flat binary .baas container on AAS compile" );
idCVar aas_writeText( "aas_writeText", "1", CVAR_SYSTEM | CVAR_BOOL, "WP-AD7: write ASCII .aas text file on AAS compile (0 = binary .baas only)" );
idCVar aas_loadBinary( "aas_loadBinary", "1", CVAR_SYSTEM | CVAR_BOOL, "WP-AD7: prefer flat binary .baas container when loading AAS" );
idCVar aas_baasVerify( "aas_baasVerify", "0", CVAR_SYSTEM | CVAR_BOOL, "WP-AD7: verify normalized .baas outputs and parsed contentHash64 against ASCII reload" );

// WP-AD8: Defined here (not SysCvar.cpp) so both game and rbdmap link cleanly.
idCVar aas_propBakeMinRadius( "aas_propBakeMinRadius", "48.0", CVAR_SYSTEM | CVAR_FLOAT, "WP-AD8: minimum XY bounding radius (units) for static props carved into AAS BSP vs runtime PROP section", 0.0f, 4096.0f );

/*
===============================================================================

	WP-AD8: Shared Static Prop Eligibility, Transform & propBakeCRC Helpers

===============================================================================
*/

/*
================
AAS_BuildMapStaticRefs
================
*/
void AAS_BuildMapStaticRefs( const idMapFile* mapFile, idHashIndex& hash, idList<aasMapStaticRef_t>& refs )
{
	refs.Clear();
	if( mapFile == NULL )
	{
		hash.Clear();
		return;
	}
	int count = 0;
	for( int e = 0; e < mapFile->GetNumEntities(); e++ )
	{
		count += mapFile->GetEntity( e )->epairs.GetNumKeyVals();
	}
	refs.SetNum( count );
	const int hashBuckets = Min( 1 << 20, Max( 1024, idMath::CeilPowerOfTwo( Max( count, 1 ) ) ) );
	hash.Clear( hashBuckets, Max( count, 1 ) );
	int index = 0;
	for( int e = 0; e < mapFile->GetNumEntities(); e++ )
	{
		const idDict& args = mapFile->GetEntity( e )->epairs;
		for( int k = 0; k < args.GetNumKeyVals(); k++ )
		{
			refs[index].value = args.GetKeyVal( k );
			refs[index].entity = e;
			hash.Add( hash.GenerateKey( refs[index].value->GetValue(), false ), index );
			index++;
		}
	}
}

/*
================
AAS_ExtractMapEntityTransform
================
*/
bool AAS_ExtractMapEntityTransform( const idDict& args, idVec3& origin, idMat3& axis, bool& hasNonUnitScale, bool& hasNonOrthonormalRot, idVec3& outScaleVec )
{
	origin = vec3_origin;
	axis.Identity();
	hasNonUnitScale = false;
	hasNonOrthonormalRot = false;
	outScaleVec.Set( 1.0f, 1.0f, 1.0f );

	args.GetVector( "origin", "0 0 0", origin );

	const bool hasExplicitRotation = ( args.FindKey( "rotation" ) != NULL );
	if( !args.GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", axis ) )
	{
		axis.Identity();
		idAngles angles;
		if( args.GetAngles( "angles", "0 0 0", angles ) )
		{
			if( angles.pitch != 0.0f || angles.yaw != 0.0f || angles.roll != 0.0f )
			{
				axis = angles.ToMat3();
			}
		}
		else
		{
			const float angle = args.GetFloat( "angle" );
			if( angle != 0.0f )
			{
				axis = idAngles( 0.0f, angle, 0.0f ).ToMat3();
			}
		}
	}

	if( args.FindKey( "modelscale_vec" ) != NULL )
	{
		idVec3 rawScale( 1.0f, 1.0f, 1.0f );
		args.GetVector( "modelscale_vec", "1 1 1", rawScale );
		const bool badFloat = IEEE_FLT_IS_INF_NAN( rawScale.x ) || IEEE_FLT_IS_INF_NAN( rawScale.y ) || IEEE_FLT_IS_INF_NAN( rawScale.z );
		if( badFloat ||
				idMath::Fabs( rawScale.x - 1.0f ) > 1e-4f ||
				idMath::Fabs( rawScale.y - 1.0f ) > 1e-4f ||
				idMath::Fabs( rawScale.z - 1.0f ) > 1e-4f )
		{
			hasNonUnitScale = true;
		}
		if( !hasExplicitRotation && !badFloat && rawScale.x > 0.01f && rawScale.y > 0.01f && rawScale.z > 0.01f )
		{
			outScaleVec = rawScale;
		}
	}
	else if( args.FindKey( "modelscale" ) != NULL )
	{
		const float rawScale = args.GetFloat( "modelscale", 1.0f );
		const bool badFloat = IEEE_FLT_IS_INF_NAN( rawScale );
		if( badFloat || idMath::Fabs( rawScale - 1.0f ) > 1e-4f )
		{
			hasNonUnitScale = true;
		}
		if( !hasExplicitRotation && !badFloat && rawScale > 0.01f )
		{
			outScaleVec.Set( rawScale, rawScale, rawScale );
		}
	}

	if( hasExplicitRotation )
	{
		bool nonOrtho = false;
		for( int r = 0; r < 3; r++ )
		{
			for( int c = 0; c < 3; c++ )
			{
				if( IEEE_FLT_IS_INF_NAN( axis[r][c] ) )
				{
					nonOrtho = true;
				}
			}
			if( idMath::Fabs( axis[r].LengthSqr() - 1.0f ) > 1e-3f )
			{
				nonOrtho = true;
			}
		}
		if( idMath::Fabs( axis[0] * axis[1] ) > 1e-3f ||
				idMath::Fabs( axis[0] * axis[2] ) > 1e-3f ||
				idMath::Fabs( axis[1] * axis[2] ) > 1e-3f )
		{
			nonOrtho = true;
		}
		const float det = axis.Determinant();
		if( IEEE_FLT_IS_INF_NAN( det ) || det < 0.99f )
		{
			nonOrtho = true;
		}
		hasNonOrthonormalRot = nonOrtho;
	}

	return true;
}

/*
================
AAS_IsMapEntityMeshProp

  Primitive-count-invariant predicate (evaluates identically before and after
  idMapFile::RemovePrimitiveData) identifying static mesh prop entities eligible
  for staticPropRows or aas_solid baking.
================
*/
bool AAS_IsMapEntityMeshProp( const idMapEntity* mapEnt, const idDict& args )
{
	if( mapEnt == NULL || mapEnt->GetNumPrimitives() > 0 )
	{
		return false;
	}
	const char* classname = args.GetString( "classname" );
	if( idStr::Icmp( classname, "func_static" ) != 0 && idStr::Icmp( classname, "misc_model" ) != 0 )
	{
		return false;
	}
	const char* model = args.GetString( "model" );
	if( model == NULL || model[0] == '\0' )
	{
		return false;
	}
	const char* name = args.GetString( "name" );
	if( name != NULL && name[0] != '\0' && idStr::Icmp( model, name ) == 0 )
	{
		return false;
	}
	return true;
}

/*
================
AAS_TypeListContains
================
*/
bool AAS_TypeListContains( const char* aasTypesStr, const char* typeExt )
{
	if( aasTypesStr == NULL || aasTypesStr[0] == '\0' || typeExt == NULL || typeExt[0] == '\0' )
	{
		return false;
	}
	idStr list = aasTypesStr;
	list.Replace( ",", " " );
	list.Replace( "+", " " );
	list.Replace( "\"", " " );
	list.Replace( "'", " " );
	list.Replace( "/", " " );
	idLexer src( list, list.Length(), "aas_types", LEXFL_ONLYSTRINGS | LEXFL_NOERRORS );
	idToken tok;
	while( src.ReadToken( &tok ) )
	{
		if( tok.Icmp( typeExt ) == 0 )
		{
			return true;
		}
	}
	return false;
}

/*
================
AAS_IsStrictlyConvexCCWHull2D
================
*/
bool AAS_IsStrictlyConvexCCWHull2D( const idVec2* verts, int numVerts )
{
	if( verts == NULL || numVerts < 3 || numVerts > ( int )BAAS_PROP_MAX_HULL_VERTS )
	{
		return false;
	}
	float signedArea2 = 0.0f;
	for( int i = 0; i < numVerts; i++ )
	{
		const idVec2& a = verts[i];
		const idVec2& b = verts[( i + 1 ) % numVerts];
		const idVec2& c = verts[( i + 2 ) % numVerts];
		if( ( b - a ).LengthSqr() < 0.02f )
		{
			return false;
		}
		const float cross = ( b.x - a.x ) * ( c.y - b.y ) - ( b.y - a.y ) * ( c.x - b.x );
		if( cross <= 0.0f )
		{
			return false;
		}
		signedArea2 += ( a.x * b.y - b.x * a.y );
	}
	return ( signedArea2 >= 0.25f );
}

/*
================
AAS_MapStaticPropRowEligible
================
*/
bool AAS_MapStaticPropRowEligible( const idMapFile* mapFile, int entityIdx, const idHashIndex& refHash, const idList<aasMapStaticRef_t>& refs, const idDict* entityDefDict, idStr& outReason )
{
	if( mapFile == NULL || entityIdx < 1 || entityIdx >= mapFile->GetNumEntities() )
	{
		outReason = "invalid entity";
		return false;
	}

	const idMapEntity* mapEnt = mapFile->GetEntity( entityIdx );
	const idDict& args = mapEnt->epairs;
	const char* classname = args.GetString( "classname" );
	if( idStr::Icmp( classname, "func_static" ) != 0 && idStr::Icmp( classname, "misc_model" ) != 0 )
	{
		outReason = "not static";
		return false;
	}

	if( args.GetBool( "noStaticRow" ) )
	{
		outReason = "noStaticRow";
		return false;
	}

	static const char* const allowedKeys[] =
	{
		"classname", "name", "origin", "angle", "angles", "rotation", "model", "inline",
		"solid", "noclipmodel", "modelscale", "modelscale_vec",
		"aas_solid", "aas_types", "aas_obstacle", "ai_obstacle_tier", "noStaticRow"
	};
	const int numAllowedKeys = ( int )( sizeof( allowedKeys ) / sizeof( allowedKeys[0] ) );
	for( int k = 0; k < args.GetNumKeyVals(); k++ )
	{
		const idStr& key = args.GetKeyVal( k )->GetKey();
		bool allowed = ( key.Icmpn( "_tb_", 4 ) == 0 );
		for( int i = 0; !allowed && i < numAllowedKeys; i++ )
		{
			allowed = ( key.Icmp( allowedKeys[i] ) == 0 );
		}
		if( !allowed )
		{
			outReason.Format( "key %s", key.c_str() );
			return false;
		}
	}

	if( !AAS_IsMapEntityMeshProp( mapEnt, args ) )
	{
		outReason = "brush static (retained)";
		return false;
	}
	const idStr name = args.GetString( "name" );

	const char* inlineReason = NULL;
	if( !MapInlineEligible( mapFile->GetEntity( 0 )->epairs, args, inlineReason ) )
	{
		outReason = ( inlineReason != NULL ) ? inlineReason : "not inlined";
		return false;
	}

	const bool isSolid = args.GetBool( "solid", entityDefDict ? entityDefDict->GetString( "solid", "1" ) : "1" );
	const bool noClip = args.GetBool( "noclipmodel", entityDefDict ? entityDefDict->GetString( "noclipmodel", "0" ) : "0" );
	if( !isSolid || noClip )
	{
		outReason = "non-solid";
		return false;
	}

	if( !name.IsEmpty() )
	{
		for( int r = refHash.First( refHash.GenerateKey( name, false ) ); r != -1; r = refHash.Next( r ) )
		{
			if( refs[r].entity != entityIdx && refs[r].value->GetValue().Icmp( name ) == 0 )
			{
				outReason.Format( "referenced by map entity %i", refs[r].entity );
				return false;
			}
		}
		const int prefix = idStr::Length( classname );
		const char* suffix = name.c_str() + Min( prefix, name.Length() );
		if( *suffix == '_' )
		{
			suffix++;
		}
		bool generated = ( name.Icmpn( classname, prefix ) == 0 ) && ( *suffix != '\0' );
		for( ; *suffix != '\0'; suffix++ )
		{
			generated &= ( *suffix >= '0' && *suffix <= '9' );
		}
		if( !generated )
		{
			outReason = "named";
			return false;
		}
	}

	idVec3 origin;
	idMat3 axis;
	idVec3 scaleVec;
	bool hasNonUnitScale = false;
	bool hasNonOrthonormalRot = false;
	AAS_ExtractMapEntityTransform( args, origin, axis, hasNonUnitScale, hasNonOrthonormalRot, scaleVec );
	if( hasNonUnitScale )
	{
		outReason = "non-unit modelscale";
		return false;
	}
	if( hasNonOrthonormalRot )
	{
		outReason = "non-orthonormal rotation";
		return false;
	}

	outReason = "eligible staticPropRow";
	return true;
}

static void PropBakeCRC_FeedU32( unsigned int& crc, uint32 v )
{
	const uint32 le = ( uint32 )LittleLong( ( int32 )v );
	CRC32_UpdateChecksum( crc, &le, ( int )sizeof( le ) );
}

static void PropBakeCRC_FeedI32( unsigned int& crc, int32 v )
{
	const int32 le = ( int32 )LittleLong( v );
	CRC32_UpdateChecksum( crc, &le, ( int )sizeof( le ) );
}

static void PropBakeCRC_FeedU8( unsigned int& crc, uint8 v )
{
	CRC32_UpdateChecksum( crc, &v, ( int )sizeof( v ) );
}

static void PropBakeCRC_FeedFloat( unsigned int& crc, float v )
{
	if( v == 0.0f )
	{
		v = 0.0f;
	}
	uint32 bits = 0;
	memcpy( &bits, &v, sizeof( bits ) );
	PropBakeCRC_FeedU32( crc, bits );
}

static void PropBakeCRC_FeedQuantized( unsigned int& crc, float v, double scale )
{
	if( IEEE_FLT_IS_INF_NAN( v ) )
	{
		PropBakeCRC_FeedI32( crc, INT32_MIN );
		return;
	}
	const int64 q = ( int64 )llround( ( double )v * scale );
	PropBakeCRC_FeedU32( crc, ( uint32 )( ( uint64 )q & 0xFFFFFFFFull ) );
	PropBakeCRC_FeedU32( crc, ( uint32 )( ( ( uint64 )q >> 32 ) & 0xFFFFFFFFull ) );
}

static void PropBakeCRC_FeedVec3( unsigned int& crc, const idVec3& v )
{
	PropBakeCRC_FeedFloat( crc, v.x );
	PropBakeCRC_FeedFloat( crc, v.y );
	PropBakeCRC_FeedFloat( crc, v.z );
}

static void PropBakeCRC_FeedQuantizedVec3( unsigned int& crc, const idVec3& v, double scale )
{
	PropBakeCRC_FeedQuantized( crc, v.x, scale );
	PropBakeCRC_FeedQuantized( crc, v.y, scale );
	PropBakeCRC_FeedQuantized( crc, v.z, scale );
}

static void PropBakeCRC_FeedLowerStr( unsigned int& crc, const char* s )
{
	if( s == NULL )
	{
		PropBakeCRC_FeedU32( crc, 0u );
		return;
	}
	const uint32 len = ( uint32 )strlen( s );
	PropBakeCRC_FeedU32( crc, len );
	for( uint32 i = 0; i < len; i++ )
	{
		const uint8 ch = ( uint8 )idStr::ToLower( s[i] );
		CRC32_UpdateChecksum( crc, &ch, 1 );
	}
}

/*
================
AAS_ComputeStaticPropBaseCRC
================
*/
uint32 AAS_ComputeStaticPropBaseCRC(
	const idMapFile* mapFile,
	idCollisionModelManager* cmMgr,
	int overrideStaticPropRows,
	const idHashIndex* prebuiltRefHash,
	const idList<aasMapStaticRef_t>* prebuiltRefs )
{
	if( mapFile == NULL || mapFile->GetNumEntities() <= 0 )
	{
		return 0u;
	}

	const bool mapHasRows = ( overrideStaticPropRows >= 0 )
		? ( overrideStaticPropRows != 0 )
		: mapFile->GetEntity( 0 )->epairs.GetBool( "staticPropRows" );

	idHashIndex localRefHash;
	idList<aasMapStaticRef_t> localRefs;
	if( mapHasRows && ( prebuiltRefHash == NULL || prebuiltRefs == NULL ) )
	{
		AAS_BuildMapStaticRefs( mapFile, localRefHash, localRefs );
		prebuiltRefHash = &localRefHash;
		prebuiltRefs = &localRefs;
	}

	struct cachedModelCRC_t
	{
		idStr	name;
		uint32	cmCRC;
	};
	idList<cachedModelCRC_t, TAG_AAS> modelCache;
	idHashIndex modelCacheHash;

	auto getModelCMCRC = [&]( const char* modelName ) -> uint32
	{
		if( modelName == NULL || modelName[0] == '\0' )
		{
			return 0u;
		}
		const int hashKey = modelCacheHash.GenerateKey( modelName, false );
		for( int idx = modelCacheHash.First( hashKey ); idx != -1; idx = modelCacheHash.Next( idx ) )
		{
			if( modelCache[idx].name.Icmp( modelName ) == 0 )
			{
				return modelCache[idx].cmCRC;
			}
		}

		unsigned int mCRC = 0;
		CRC32_InitChecksum( mCRC );
		cmHandle_t cmHandle = -1;
		if( cmMgr != NULL && cmMgr->LoadModel( modelName, false, cmHandle ) )
		{
			PropBakeCRC_FeedU8( mCRC, 1u );
			idBounds cmBounds;
			cmBounds.Zero();
			if( cmMgr->GetModelBounds( cmHandle, cmBounds ) )
			{
				PropBakeCRC_FeedVec3( mCRC, cmBounds[0] );
				PropBakeCRC_FeedVec3( mCRC, cmBounds[1] );
			}
			int contents = 0;
			cmMgr->GetModelContents( cmHandle, contents );
			PropBakeCRC_FeedI32( mCRC, ( int32 )contents );

			const int numVerts = cmMgr->GetModelNumVertices( cmHandle );
			const int numPolys = cmMgr->GetModelNumPolygons( cmHandle );
			PropBakeCRC_FeedI32( mCRC, ( int32 )numVerts );
			PropBakeCRC_FeedI32( mCRC, ( int32 )numPolys );

			for( int v = 0; v < numVerts; v++ )
			{
				idVec3 vert;
				if( cmMgr->GetModelVertex( cmHandle, v, vert ) )
				{
					PropBakeCRC_FeedVec3( mCRC, vert );
				}
			}
		}
		else
		{
			PropBakeCRC_FeedU8( mCRC, 0u );
		}
		CRC32_FinishChecksum( mCRC );

		const int newIdx = modelCache.Num();
		cachedModelCRC_t& entry = modelCache.Alloc();
		entry.name = modelName;
		entry.cmCRC = ( uint32 )mCRC;
		modelCacheHash.Add( hashKey, newIdx );
		return ( uint32 )mCRC;
	};

	const idDict* funcStaticDef = NULL;
	const idDict* miscModelDef = NULL;
	if( declManager != NULL )
	{
		const idDeclEntityDef* d1 = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, "func_static", false ) );
		if( d1 != NULL )
		{
			funcStaticDef = &d1->dict;
		}
		const idDeclEntityDef* d2 = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, "misc_model", false ) );
		if( d2 != NULL )
		{
			miscModelDef = &d2->dict;
		}
	}

	unsigned int crc = 0;
	CRC32_InitChecksum( crc );
	PropBakeCRC_FeedU32( crc, 2u ); // propBakeCRC schema version 2 (shared base + extension mix)
	PropBakeCRC_FeedU32( crc, mapHasRows ? 1u : 0u );
	const int32 minRadiusQ = ( int32 )idMath::Floor( aas_propBakeMinRadius.GetFloat() * 100.0f + 0.5f );
	PropBakeCRC_FeedI32( crc, minRadiusQ );

	int matchedCount = 0;
	idStr dummyReason;
	const int numEntities = mapFile->GetNumEntities();
	for( int e = 1; e < numEntities; e++ )
	{
		const idMapEntity* mapEnt = mapFile->GetEntity( e );
		const idDict& args = mapEnt->epairs;
		if( !AAS_IsMapEntityMeshProp( mapEnt, args ) )
		{
			continue;
		}
		const bool isAASSolid = args.GetBool( "aas_solid" );
		bool include = isAASSolid;

		if( !include && mapHasRows )
		{
			const char* classname = args.GetString( "classname" );
			const idDict* entityDefDict = ( idStr::Icmp( classname, "func_static" ) == 0 ) ? funcStaticDef : miscModelDef;
			include = AAS_MapStaticPropRowEligible( mapFile, e, *prebuiltRefHash, *prebuiltRefs, entityDefDict, dummyReason );
		}

		if( !include )
		{
			continue;
		}

		matchedCount++;

		idVec3 origin;
		idMat3 axis;
		idVec3 scaleVec;
		bool hasNonUnitScale = false;
		bool hasNonOrthonormalRot = false;
		AAS_ExtractMapEntityTransform( args, origin, axis, hasNonUnitScale, hasNonOrthonormalRot, scaleVec );

		const char* modelName = args.GetString( "model" );
		const uint32 modelCRC = getModelCMCRC( modelName );

		PropBakeCRC_FeedI32( crc, ( int32 )e );
		PropBakeCRC_FeedLowerStr( crc, modelName );
		PropBakeCRC_FeedQuantizedVec3( crc, origin, 1000.0 );
		PropBakeCRC_FeedQuantizedVec3( crc, axis[0], 100000.0 );
		PropBakeCRC_FeedQuantizedVec3( crc, axis[1], 100000.0 );
		PropBakeCRC_FeedQuantizedVec3( crc, axis[2], 100000.0 );
		PropBakeCRC_FeedQuantizedVec3( crc, scaleVec, 10000.0 );
		PropBakeCRC_FeedU8( crc, isAASSolid ? 1u : 0u );
		PropBakeCRC_FeedU8( crc, args.GetBool( "aas_obstacle" ) ? 1u : 0u );
		PropBakeCRC_FeedLowerStr( crc, args.GetString( "ai_obstacle_tier" ) );
		PropBakeCRC_FeedLowerStr( crc, args.GetString( "aas_types" ) );
		PropBakeCRC_FeedU32( crc, modelCRC );
	}

	if( matchedCount == 0 && !mapHasRows )
	{
		return 0u;
	}

	CRC32_FinishChecksum( crc );
	return ( crc == 0u ) ? 1u : ( uint32 )crc;
}

/*
================
AAS_FinalizeStaticPropBakeCRC
================
*/
uint32 AAS_FinalizeStaticPropBakeCRC( uint32 baseCRC, const char* aasFileExtension )
{
	if( baseCRC == 0u )
	{
		return 0u;
	}
	unsigned int crc = 0;
	CRC32_InitChecksum( crc );
	PropBakeCRC_FeedU32( crc, baseCRC );
	PropBakeCRC_FeedLowerStr( crc, ( aasFileExtension != NULL ) ? aasFileExtension : "" );
	CRC32_FinishChecksum( crc );
	return ( crc == 0u ) ? 1u : ( uint32 )crc;
}

/*
================
AAS_ComputeStaticPropBakeCRC
================
*/
uint32 AAS_ComputeStaticPropBakeCRC( const idMapFile* mapFile, idCollisionModelManager* cmMgr, const char* aasFileExtension, int overrideStaticPropRows )
{
	const uint32 baseCRC = AAS_ComputeStaticPropBaseCRC( mapFile, cmMgr, overrideStaticPropRows, NULL, NULL );
	return AAS_FinalizeStaticPropBakeCRC( baseCRC, aasFileExtension );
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

		if( numBoundingBoxes >= MAX_AAS_BOUNDING_BOXES )
		{
			return false;
		}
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
idAASFileLocal::idAASFileLocal() : reachesNormalized( false )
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
	reachesNormalized = false;
	contentHash64 = 0;
	sectionsCRC32 = 0;
	propBakeCRC = 0;
	bakedRuntimeFixes = false;
	propRecords.Clear();
	propHullVerts.Clear();
	areaPropOffset.Clear();
	areaPropIds.Clear();
}

/*
================
idAASFileLocal::SetPropSectionData
================
*/
void idAASFileLocal::SetPropSectionData(
	const idList<baasPropRecord_t, TAG_AAS>& inRecords,
	const idList<idVec2, TAG_AAS>& inHullVerts,
	const idList<uint32, TAG_AAS>& inAreaPropOffset,
	const idList<uint32, TAG_AAS>& inAreaPropIds )
{
	if( inRecords.Num() == 0 )
	{
		propRecords.Clear();
		propHullVerts.Clear();
		areaPropOffset.Clear();
		areaPropIds.Clear();
		return;
	}
	propRecords = inRecords;
	propHullVerts = inHullVerts;
	areaPropOffset = inAreaPropOffset;
	areaPropIds = inAreaPropIds;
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
idAASFileLocal::FinishAreas

WP-AD7 NOTE: Bump BAAS_FORMAT_VERSION whenever FinishAreas(), AreaReachableGoal(), Trace(), or F5 changes
prebaked center/bounds computation so existing .baas files are not trusted across algorithm changes.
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
	idStr canonical = fileName;
	const bool explicitBinary = canonical.IStripTrailingOnce( ".baas" );
	if( explicitBinary || idAASFile::ShouldPreferBinary( canonical.c_str(), mapFileCRC, true ) )
	{
		const idStr baasPath = explicitBinary ? fileName : ( canonical + ".baas" );
		if( LoadBinary( baasPath, mapFileCRC ) )
		{
			name = canonical;
			return true;
		}
	}
	return LoadText( canonical, mapFileCRC );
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

	size += ( int )( propRecords.Allocated()
				   + propHullVerts.Allocated()
				   + areaPropOffset.Allocated()
				   + areaPropIds.Allocated() );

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
	reachesNormalized = false;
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
