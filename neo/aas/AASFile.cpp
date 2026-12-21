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
#include "../framework/Prefetch.h"

extern idCVar aas_runtimeFixes;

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
===============================================================================

	WP-AD7: Binary .baas helpers, normalization, content hashing & text IO

===============================================================================
*/

compile_time_assert( sizeof( idPlane ) == 16 );
compile_time_assert( sizeof( aasVertex_t ) == 12 );
compile_time_assert( sizeof( aasEdge_t ) == 8 );
compile_time_assert( sizeof( aasIndex_t ) == 4 );
compile_time_assert( sizeof( aasNode_t ) == 12 );
compile_time_assert( sizeof( aasCluster_t ) == 16 );
compile_time_assert( sizeof( uint32 ) == 4 );

struct baasDiskFace_t
{
	int32	planeNum;
	uint16	flags;
	uint16	pad0;
	int32	numEdges;
	int32	firstEdge;
	int32	areas[2];
};
compile_time_assert( sizeof( baasDiskFace_t ) == 24 );

struct baasDiskArea_t
{
	int32	numFaces;
	int32	firstFace;
	float	boundsMins[3];
	float	boundsMaxs[3];
	float	center[3];
	uint16	flags;
	uint16	contents;
	int32	cluster;
	int32	clusterAreaNum;
};
compile_time_assert( sizeof( baasDiskArea_t ) == 56 );

struct baasDiskPortal_t
{
	int32	areaNum;
	int32	clusters[2];
	int32	clusterAreaNum[2];
};
compile_time_assert( sizeof( baasDiskPortal_t ) == 20 );

static const uint32 BAAS_REQUIRED_SECTION_COUNT = 16u;
static const uint32 BAAS_MAX_SECTIONS = 64u;
static const uint64 BAAS_MAX_SETT_BYTES = 65536ull;
static const uint32 BAAS_MAX_EXT_LEN = 1024u;
static const int    BAAS_IO_CHUNK_BYTES = 65536;

/*
================
RoundFloatLikeASCIIText

Rounds a float exactly like idFile::WriteFloatString ("%1.10f" + strip trailing '0'/'.')
followed by idLexer::ParseFloat / idToken::NumberValue, with zero heap allocations.
================
*/
static float RoundFloatLikeASCIIText( float v )
{
	if( IEEE_FLT_IS_INF_NAN( v ) )
	{
		return v;
	}
	char buf[128];
	const double dv = ( double )v;
	const int written = idStr::snPrintf( buf, sizeof( buf ), "%1.10f", dv );
	if( written < 0 || written >= ( int )sizeof( buf ) )
	{
		return v;
	}
	if( strchr( buf, '.' ) != NULL )
	{
		size_t len = strlen( buf );
		while( len > 0 && buf[len - 1] == '0' )
		{
			len--;
		}
		if( len > 0 && buf[len - 1] == '.' )
		{
			len--;
		}
		buf[len] = '\0';
	}
	const char* p = buf;
	bool neg = false;
	if( *p == '-' )
	{
		neg = true;
		p++;
	}
	else if( *p == '+' )
	{
		p++;
	}
	double floatvalue = 0.0;
	while( *p && *p != '.' && *p != 'e' && *p != 'E' )
	{
		floatvalue = floatvalue * 10.0 + ( double )( *p - '0' );
		p++;
	}
	if( *p == '.' )
	{
		p++;
		double m = 0.1;
		for( ; *p && *p != 'e' && *p != 'E'; p++ )
		{
			floatvalue = floatvalue + ( double )( *p - '0' ) * m;
			m *= 0.1;
		}
	}
	const float out = ( float )floatvalue;
	return neg ? -out : out;
}

static bool IsValidBinaryFloat( float v )
{
	return !IEEE_FLT_IS_INF_NAN( v ) && idMath::Fabs( v ) < 4294967296.0f;
}

static void RoundVec3LikeASCIIText( idVec3& v )
{
	v.x = RoundFloatLikeASCIIText( v.x );
	v.y = RoundFloatLikeASCIIText( v.y );
	v.z = RoundFloatLikeASCIIText( v.z );
}

static void AppendBytes( idList<byte, TAG_AAS>& buf, const void* data, int len )
{
	if( len <= 0 || data == NULL )
	{
		return;
	}
	const int offset = buf.Num();
	buf.SetNum( offset + len );
	memcpy( buf.Ptr() + offset, data, ( size_t )len );
}

static void AppendU8( idList<byte, TAG_AAS>& buf, uint8 v )
{
	buf.Append( ( byte )v );
}

static void AppendU32( idList<byte, TAG_AAS>& buf, uint32 v )
{
	const byte b[4] =
	{
		( byte )( v & 0xFFu ),
		( byte )( ( v >> 8 ) & 0xFFu ),
		( byte )( ( v >> 16 ) & 0xFFu ),
		( byte )( ( v >> 24 ) & 0xFFu )
	};
	AppendBytes( buf, b, sizeof( b ) );
}

static void AppendI32( idList<byte, TAG_AAS>& buf, int32 v )
{
	AppendU32( buf, ( uint32 )v );
}

static void AppendFloat( idList<byte, TAG_AAS>& buf, float v )
{
	uint32 bits = 0;
	memcpy( &bits, &v, sizeof( bits ) );
	AppendU32( buf, bits );
}

static bool ReadU8( const byte*& p, const byte* end, uint8& out )
{
	if( p >= end )
	{
		return false;
	}
	out = ( uint8 )( *p++ );
	return true;
}

static bool ReadU32( const byte*& p, const byte* end, uint32& out )
{
	if( ( size_t )( end - p ) < 4 )
	{
		return false;
	}
	out = ( uint32 )p[0]
		  | ( ( uint32 )p[1] << 8 )
		  | ( ( uint32 )p[2] << 16 )
		  | ( ( uint32 )p[3] << 24 );
	p += 4;
	return true;
}

static bool ReadI32( const byte*& p, const byte* end, int32& out )
{
	uint32 u = 0;
	if( !ReadU32( p, end, u ) )
	{
		return false;
	}
	out = ( int32 )u;
	return true;
}

static bool ReadFloat( const byte*& p, const byte* end, float& out )
{
	uint32 bits = 0;
	if( !ReadU32( p, end, bits ) )
	{
		return false;
	}
	memcpy( &out, &bits, sizeof( out ) );
	return true;
}

static bool ReadStrLen32( const byte*& p, const byte* end, uint32 maxLen, idStr& out )
{
	uint32 len = 0;
	if( !ReadU32( p, end, len ) )
	{
		return false;
	}
	if( len > maxLen || ( uint64 )( end - p ) < ( uint64 )len )
	{
		return false;
	}
	if( len > 0 && memchr( p, '\0', ( size_t )len ) != NULL )
	{
		return false;
	}
	out.Empty();
	if( len > 0 )
	{
		out.Append( ( const char* )p, ( int )len );
		p += len;
	}
	return true;
}

static void PackDiskFace( const aasFace_t& src, baasDiskFace_t& dst )
{
	dst.planeNum = ( int32 )src.planeNum;
	dst.flags = ( uint16 )src.flags;
	dst.pad0 = 0;
	dst.numEdges = ( int32 )src.numEdges;
	dst.firstEdge = ( int32 )src.firstEdge;
	dst.areas[0] = ( int32 )src.areas[0];
	dst.areas[1] = ( int32 )src.areas[1];
}

static void UnpackDiskFace( const baasDiskFace_t& src, aasFace_t& dst )
{
	memset( &dst, 0, sizeof( dst ) );
	dst.planeNum = ( int )src.planeNum;
	dst.flags = ( unsigned short )src.flags;
	dst.numEdges = ( int )src.numEdges;
	dst.firstEdge = ( int )src.firstEdge;
	dst.areas[0] = ( int )src.areas[0];
	dst.areas[1] = ( int )src.areas[1];
}

static void PackDiskArea( const aasArea_t& src, baasDiskArea_t& dst )
{
	dst.numFaces = ( int32 )src.numFaces;
	dst.firstFace = ( int32 )src.firstFace;
	dst.boundsMins[0] = src.bounds[0].x;
	dst.boundsMins[1] = src.bounds[0].y;
	dst.boundsMins[2] = src.bounds[0].z;
	dst.boundsMaxs[0] = src.bounds[1].x;
	dst.boundsMaxs[1] = src.bounds[1].y;
	dst.boundsMaxs[2] = src.bounds[1].z;
	dst.center[0] = src.center.x;
	dst.center[1] = src.center.y;
	dst.center[2] = src.center.z;
	dst.flags = ( uint16 )src.flags;
	dst.contents = ( uint16 )src.contents;
	dst.cluster = ( int32 )src.cluster;
	dst.clusterAreaNum = ( int32 )src.clusterAreaNum;
}

static void UnpackDiskArea( const baasDiskArea_t& src, aasArea_t& dst )
{
	memset( static_cast<void*>( &dst ), 0, sizeof( dst ) );
	dst.numFaces = ( int )src.numFaces;
	dst.firstFace = ( int )src.firstFace;
	dst.bounds[0].Set( src.boundsMins[0], src.boundsMins[1], src.boundsMins[2] );
	dst.bounds[1].Set( src.boundsMaxs[0], src.boundsMaxs[1], src.boundsMaxs[2] );
	dst.center.Set( src.center[0], src.center[1], src.center[2] );
	dst.flags = ( unsigned short )src.flags;
	dst.contents = ( unsigned short )src.contents;
	dst.cluster = ( int )src.cluster;
	dst.clusterAreaNum = ( int )src.clusterAreaNum;
}

static void PackDiskPortal( const aasPortal_t& src, baasDiskPortal_t& dst )
{
	dst.areaNum = ( int32 )src.areaNum;
	dst.clusters[0] = ( int32 )src.clusters[0];
	dst.clusters[1] = ( int32 )src.clusters[1];
	dst.clusterAreaNum[0] = ( int32 )src.clusterAreaNum[0];
	dst.clusterAreaNum[1] = ( int32 )src.clusterAreaNum[1];
}

static void UnpackDiskPortal( const baasDiskPortal_t& src, aasPortal_t& dst )
{
	memset( &dst, 0, sizeof( dst ) );
	dst.areaNum = ( int )src.areaNum;
	dst.clusters[0] = ( int )src.clusters[0];
	dst.clusters[1] = ( int )src.clusters[1];
	dst.clusterAreaNum[0] = ( int )src.clusterAreaNum[0];
	dst.clusterAreaNum[1] = ( int )src.clusterAreaNum[1];
	dst.maxAreaTravelTime = 0;
}

static bool WriteAllBytes( idFile* file, const void* data, uint64 sizeBytes )
{
	const byte* p = ( const byte* )data;
	uint64 remaining = sizeBytes;
	while( remaining > 0 )
	{
		const int chunk = ( remaining > ( uint64 )INT_MAX ) ? INT_MAX : ( int )remaining;
		if( file->Write( p, chunk ) != chunk )
		{
			return false;
		}
		p += chunk;
		remaining -= ( uint64 )chunk;
	}
	return true;
}

static bool ReadAllBytes( idFile* file, void* data, uint64 sizeBytes )
{
	byte* p = ( byte* )data;
	uint64 remaining = sizeBytes;
	while( remaining > 0 )
	{
		const int chunk = ( remaining > ( uint64 )INT_MAX ) ? INT_MAX : ( int )remaining;
		if( file->Read( p, chunk ) != chunk )
		{
			return false;
		}
		p += chunk;
		remaining -= ( uint64 )chunk;
	}
	return true;
}

static uint32 ComputeSectionPad( uint64 size )
{
	return ( uint32 )( ( 16ull - ( size & 15ull ) ) & 15ull );
}

static bool WriteZeroPad( idFile* file, uint32 padBytes )
{
	if( padBytes == 0 )
	{
		return true;
	}
	static const byte zeros[16] = {};
	return file->Write( zeros, ( int )padBytes ) == ( int )padBytes;
}

static uint64 HashDict64( uint64 h, const idDict* dict )
{
	const uint32 kvCount = ( dict != NULL ) ? ( uint32 )dict->GetNumKeyVals() : 0u;
	h = FNV64_UpdateU32( h, kvCount );
	for( uint32 k = 0; k < kvCount; k++ )
	{
		const idKeyValue* kv = dict->GetKeyVal( ( int )k );
		const uint32 kLen = ( uint32 )kv->GetKey().Length();
		const uint32 vLen = ( uint32 )kv->GetValue().Length();
		const char* keyStr = kv->GetKey().c_str();
		h = FNV64_UpdateU32( h, kLen );
		for( uint32 j = 0; j < kLen; j++ )
		{
			unsigned char ch = ( unsigned char )keyStr[j];
			if( ch >= 'A' && ch <= 'Z' )
			{
				ch = ( unsigned char )( ch + ( 'a' - 'A' ) );
			}
			h = FNV64_Update( h, &ch, 1 );
		}
		h = FNV64_UpdateU32( h, vLen );
		h = FNV64_Update( h, kv->GetValue().c_str(), ( size_t )vLen );
	}
	return h;
}

static bool DictsEqual( const idDict* da, const idDict* db, idStr& outDiff, int areaNum, uint32 ord )
{
	const int nA = ( da != NULL ) ? da->GetNumKeyVals() : 0;
	const int nB = ( db != NULL ) ? db->GetNumKeyVals() : 0;
	if( nA != nB )
	{
		outDiff.Format( "area %d reach %u special dict count %d != %d", areaNum, ord, nA, nB );
		return false;
	}
	for( int k = 0; k < nA; k++ )
	{
		const idKeyValue* kva = da->GetKeyVal( k );
		const idKeyValue* kvb = db->GetKeyVal( k );
		if( idStr::Icmp( kva->GetKey().c_str(), kvb->GetKey().c_str() ) != 0 ||
				idStr::Cmp( kva->GetValue().c_str(), kvb->GetValue().c_str() ) != 0 )
		{
			outDiff.Format( "area %d reach %u special dict[%d] ('%s'='%s' vs '%s'='%s')",
							areaNum, ord, k,
							kva->GetKey().c_str(), kva->GetValue().c_str(),
							kvb->GetKey().c_str(), kvb->GetValue().c_str() );
			return false;
		}
	}
	return true;
}

static bool Vec3BitEqual( const idVec3& a, const idVec3& b )
{
	return memcmp( a.ToFloatPtr(), b.ToFloatPtr(), 3 * sizeof( float ) ) == 0;
}

static bool FloatBitEqual( float a, float b )
{
	return memcmp( &a, &b, sizeof( float ) ) == 0;
}

static bool ComputeSafeTreeDepth( const idList<aasNode_t, TAG_AAS>& nodes, int numAreas, int& outMaxDepth )
{
	outMaxDepth = 0;
	const int numNodes = nodes.Num();
	for( int i = 0; i < numNodes; i++ )
	{
		for( int c = 0; c < 2; c++ )
		{
			const int child = nodes[i].children[c];
			if( child == 0 )
			{
				continue;
			}
			if( child > 0 )
			{
				if( child >= numNodes )
				{
					return false;
				}
			}
			else
			{
				if( child == INT_MIN || -child >= numAreas )
				{
					return false;
				}
			}
		}
	}

	if( numNodes <= 1 )
	{
		outMaxDepth = 0;
		return true;
	}

	struct dfsFrame_t
	{
		int nodeNum;
		byte nextChild;
	};
	idList<byte, TAG_AAS> state;
	idList<int, TAG_AAS> subDepth;
	state.SetNum( numNodes );
	subDepth.SetNum( numNodes );
	memset( state.Ptr(), 0, ( size_t )numNodes );
	memset( subDepth.Ptr(), 0, ( size_t )numNodes * sizeof( int ) );

	idList<dfsFrame_t, TAG_AAS> stack;
	stack.Resize( Min( numNodes, MAX_AAS_TREE_DEPTH + 4 ) );
	state[1] = 1;
	dfsFrame_t rootFrame = { 1, 0 };
	stack.Append( rootFrame );

	while( stack.Num() > 0 )
	{
		dfsFrame_t& top = stack[stack.Num() - 1];
		const int n = top.nodeNum;
		if( top.nextChild < 2 )
		{
			const int c = nodes[n].children[top.nextChild++];
			if( c > 0 )
			{
				if( state[c] != 0 )
				{
					return false; // cycle or shared subtree (DAG) detected
				}
				if( stack.Num() >= MAX_AAS_TREE_DEPTH )
				{
					outMaxDepth = stack.Num() + 1;
					return false;
				}
				state[c] = 1;
				dfsFrame_t childFrame = { c, 0 };
				stack.Append( childFrame );
			}
		}
		else
		{
			const int c0 = nodes[n].children[0];
			const int c1 = nodes[n].children[1];
			const int d0 = ( c0 > 0 ) ? subDepth[c0] : 0;
			const int d1 = ( c1 > 0 ) ? subDepth[c1] : 0;
			const int depth = 1 + Max( d0, d1 );
			if( depth > MAX_AAS_TREE_DEPTH )
			{
				outMaxDepth = depth;
				return false;
			}
			subDepth[n] = depth;
			state[n] = 2;
			stack.RemoveIndexFast( stack.Num() - 1 );
		}
	}

	outMaxDepth = subDepth[1];
	return outMaxDepth <= MAX_AAS_TREE_DEPTH;
}

static void SerializeSettingsBinary( const idAASSettings& settings, idList<byte, TAG_AAS>& out )
{
	out.SetNum( 0 );
	const int32 numBoxes = Min( Max( settings.numBoundingBoxes, 0 ), MAX_AAS_BOUNDING_BOXES );
	AppendI32( out, numBoxes );
	for( int32 i = 0; i < numBoxes; i++ )
	{
		for( int b = 0; b < 2; b++ )
		{
			AppendFloat( out, settings.boundingBoxes[i][b].x );
			AppendFloat( out, settings.boundingBoxes[i][b].y );
			AppendFloat( out, settings.boundingBoxes[i][b].z );
		}
	}
	AppendU8( out, settings.usePatches ? 1u : 0u );
	AppendU8( out, settings.writeBrushMap ? 1u : 0u );
	AppendU8( out, settings.playerFlood ? 1u : 0u );
	AppendU8( out, 0u ); // noOptimize is always false on reload
	AppendU8( out, settings.allowSwimReachabilities ? 1u : 0u );
	AppendU8( out, settings.allowFlyReachabilities ? 1u : 0u );

	const int32 extLen = settings.fileExtension.Length();
	AppendI32( out, extLen );
	AppendBytes( out, settings.fileExtension.c_str(), extLen );

	AppendFloat( out, settings.gravity.x );
	AppendFloat( out, settings.gravity.y );
	AppendFloat( out, settings.gravity.z );
	AppendFloat( out, settings.maxStepHeight );
	AppendFloat( out, settings.maxBarrierHeight );
	AppendFloat( out, settings.maxWaterJumpHeight );
	AppendFloat( out, settings.maxFallHeight );
	AppendFloat( out, settings.minFloorCos );
	AppendI32( out, ( int32 )settings.tt_barrierJump );
	AppendI32( out, ( int32 )settings.tt_startCrouching );
	AppendI32( out, ( int32 )settings.tt_waterJump );
	AppendI32( out, ( int32 )settings.tt_startWalkOffLedge );
}

static bool DeserializeSettingsBinary( const byte* data, int size, idAASSettings& settings )
{
	const byte* p = data;
	const byte* end = data + size;

	int32 numBoxes = 0;
	if( !ReadI32( p, end, numBoxes ) || numBoxes < 0 || numBoxes > MAX_AAS_BOUNDING_BOXES )
	{
		return false;
	}
	settings.numBoundingBoxes = ( int )numBoxes;
	for( int32 i = 0; i < numBoxes; i++ )
	{
		for( int b = 0; b < 2; b++ )
		{
			if( !ReadFloat( p, end, settings.boundingBoxes[i][b].x ) ||
					!ReadFloat( p, end, settings.boundingBoxes[i][b].y ) ||
					!ReadFloat( p, end, settings.boundingBoxes[i][b].z ) )
			{
				return false;
			}
		}
	}
	for( int i = ( int )numBoxes; i < MAX_AAS_BOUNDING_BOXES; i++ )
	{
		settings.boundingBoxes[i].Zero();
	}

	uint8 bUsePatches = 0, bWriteBrushMap = 0, bPlayerFlood = 0, bNoOpt = 0, bSwim = 0, bFly = 0;
	if( !ReadU8( p, end, bUsePatches ) ||
			!ReadU8( p, end, bWriteBrushMap ) ||
			!ReadU8( p, end, bPlayerFlood ) ||
			!ReadU8( p, end, bNoOpt ) ||
			!ReadU8( p, end, bSwim ) ||
			!ReadU8( p, end, bFly ) )
	{
		return false;
	}
	if( bUsePatches > 1u || bWriteBrushMap > 1u || bPlayerFlood > 1u || bNoOpt > 1u || bSwim > 1u || bFly > 1u )
	{
		return false;
	}
	settings.usePatches = ( bUsePatches != 0 );
	settings.writeBrushMap = ( bWriteBrushMap != 0 );
	settings.playerFlood = ( bPlayerFlood != 0 );
	settings.noOptimize = false;
	settings.allowSwimReachabilities = ( bSwim != 0 );
	settings.allowFlyReachabilities = ( bFly != 0 );

	if( !ReadStrLen32( p, end, BAAS_MAX_EXT_LEN, settings.fileExtension ) )
	{
		return false;
	}
	if( !ReadFloat( p, end, settings.gravity.x ) ||
			!ReadFloat( p, end, settings.gravity.y ) ||
			!ReadFloat( p, end, settings.gravity.z ) ||
			!ReadFloat( p, end, settings.maxStepHeight ) ||
			!ReadFloat( p, end, settings.maxBarrierHeight ) ||
			!ReadFloat( p, end, settings.maxWaterJumpHeight ) ||
			!ReadFloat( p, end, settings.maxFallHeight ) ||
			!ReadFloat( p, end, settings.minFloorCos ) ||
			!ReadI32( p, end, settings.tt_barrierJump ) ||
			!ReadI32( p, end, settings.tt_startCrouching ) ||
			!ReadI32( p, end, settings.tt_waterJump ) ||
			!ReadI32( p, end, settings.tt_startWalkOffLedge ) )
	{
		return false;
	}
	if( p != end )
	{
		return false;
	}
	settings.gravityDir = settings.gravity;
	settings.gravityValue = settings.gravityDir.Normalize();
	settings.invGravityDir = -settings.gravityDir;
	return true;
}

static void SerializeSpecialBinary( const aasReachSpecial_t* specs, int count, idList<byte, TAG_AAS>& out )
{
	out.SetNum( 0 );
	AppendU32( out, ( uint32 )count );
	for( int i = 0; i < count; i++ )
	{
		AppendU32( out, specs[i].reachId );
		const uint32 kvCount = ( uint32 )specs[i].dict.GetNumKeyVals();
		AppendU32( out, kvCount );
		for( uint32 k = 0; k < kvCount; k++ )
		{
			const idKeyValue* kv = specs[i].dict.GetKeyVal( ( int )k );
			const uint32 kLen = ( uint32 )kv->GetKey().Length();
			const uint32 vLen = ( uint32 )kv->GetValue().Length();
			AppendU32( out, kLen );
			AppendBytes( out, kv->GetKey().c_str(), ( int )kLen );
			AppendU32( out, vLen );
			AppendBytes( out, kv->GetValue().c_str(), ( int )vLen );
		}
	}
}

static bool DeserializeSpecialBinary( const byte* data, int size, uint32 expectedCount, uint32 numReach, idList<aasReachSpecial_t, TAG_AAS>& outSpecs )
{
	const byte* p = data;
	const byte* end = data + size;

	uint32 count = 0;
	if( !ReadU32( p, end, count ) || count != expectedCount )
	{
		return false;
	}
	if( ( uint64 )count * 8ull > ( uint64 )( end - p ) )
	{
		return false;
	}
	outSpecs.Clear();
	outSpecs.Resize( ( int )count );

	idStr key, val;
	for( uint32 i = 0; i < count; i++ )
	{
		uint32 reachId = 0;
		uint32 kvCount = 0;
		if( !ReadU32( p, end, reachId ) || !ReadU32( p, end, kvCount ) )
		{
			return false;
		}
		if( reachId >= numReach )
		{
			return false;
		}
		if( i > 0 && outSpecs[( int )i - 1].reachId >= reachId )
		{
			return false;
		}
		if( kvCount > 4096u || ( uint64 )kvCount * 8ull > ( uint64 )( end - p ) )
		{
			return false;
		}
		aasReachSpecial_t& sp = outSpecs.Alloc();
		sp.reachId = reachId;
		for( uint32 k = 0; k < kvCount; k++ )
		{
			if( !ReadStrLen32( p, end, 65536u, key ) || !ReadStrLen32( p, end, 65536u, val ) )
			{
				return false;
			}
			sp.dict.Set( key.c_str(), val.c_str() );
		}
	}
	return ( p == end );
}

static int FindSectionIndex( const baasSectionDirEntry_t* dir, uint32 numSections, const char fourCC[4] )
{
	for( uint32 i = 0; i < numSections; i++ )
	{
		if( memcmp( dir[i].fourCC, fourCC, 4 ) == 0 )
		{
			return ( int )i;
		}
	}
	return -1;
}

static uint64 ComputeContentHash64Internal(
	unsigned int crc,
	const idAASSettings& settings,
	const idPlaneSet& planeList,
	const idList<aasVertex_t, TAG_AAS>& vertices,
	const idList<aasEdge_t, TAG_AAS>& edges,
	const idList<aasIndex_t, TAG_AAS>& edgeIndex,
	const idList<aasFace_t, TAG_AAS>& faces,
	const idList<aasIndex_t, TAG_AAS>& faceIndex,
	const idList<aasArea_t, TAG_AAS>& areas,
	const idList<aasNode_t, TAG_AAS>& nodes,
	const idList<aasPortal_t, TAG_AAS>& portals,
	const idList<aasIndex_t, TAG_AAS>& portalIndex,
	const idList<aasCluster_t, TAG_AAS>& clusters,
	bool hasFlatReach,
	const idList<uint32, TAG_AAS>& areaReachOffset,
	const idList<aasReachHot_t, TAG_AAS>& reachHot,
	const idList<aasReachCold_t, TAG_AAS>& reachCold,
	const idAASFileLocal* self )
{
	uint64_t h = FNV64_Init();

	h = FNV64_UpdateU32( h, ( uint32 )crc );
	h = FNV64_UpdateU32( h, settings.ComputeHash32() );

	const int32 numBoxes = Min( Max( settings.numBoundingBoxes, 0 ), MAX_AAS_BOUNDING_BOXES );
	h = FNV64_UpdateI32( h, numBoxes );
	for( int32 i = 0; i < numBoxes; i++ )
	{
		for( int b = 0; b < 2; b++ )
		{
			h = FNV64_UpdateFloat( h, settings.boundingBoxes[i][b].x );
			h = FNV64_UpdateFloat( h, settings.boundingBoxes[i][b].y );
			h = FNV64_UpdateFloat( h, settings.boundingBoxes[i][b].z );
		}
	}
	h = FNV64_UpdateU8( h, settings.usePatches ? 1u : 0u );
	h = FNV64_UpdateU8( h, settings.writeBrushMap ? 1u : 0u );
	h = FNV64_UpdateU8( h, settings.playerFlood ? 1u : 0u );
	h = FNV64_UpdateU8( h, settings.allowSwimReachabilities ? 1u : 0u );
	h = FNV64_UpdateU8( h, settings.allowFlyReachabilities ? 1u : 0u );

	const int32 extLen = settings.fileExtension.Length();
	h = FNV64_UpdateI32( h, extLen );
	h = FNV64_Update( h, settings.fileExtension.c_str(), ( size_t )extLen );

	h = FNV64_UpdateFloat( h, settings.gravity.x );
	h = FNV64_UpdateFloat( h, settings.gravity.y );
	h = FNV64_UpdateFloat( h, settings.gravity.z );
	h = FNV64_UpdateFloat( h, settings.maxStepHeight );
	h = FNV64_UpdateFloat( h, settings.maxBarrierHeight );
	h = FNV64_UpdateFloat( h, settings.maxWaterJumpHeight );
	h = FNV64_UpdateFloat( h, settings.maxFallHeight );
	h = FNV64_UpdateFloat( h, settings.minFloorCos );
	h = FNV64_UpdateI32( h, ( int32 )settings.tt_barrierJump );
	h = FNV64_UpdateI32( h, ( int32 )settings.tt_startCrouching );
	h = FNV64_UpdateI32( h, ( int32 )settings.tt_waterJump );
	h = FNV64_UpdateI32( h, ( int32 )settings.tt_startWalkOffLedge );

	h = FNV64_UpdateI32( h, planeList.Num() );
	for( int i = 0; i < planeList.Num(); i++ )
	{
		h = FNV64_UpdateFloat( h, planeList[i].Normal().x );
		h = FNV64_UpdateFloat( h, planeList[i].Normal().y );
		h = FNV64_UpdateFloat( h, planeList[i].Normal().z );
		h = FNV64_UpdateFloat( h, planeList[i].Dist() );
	}

	h = FNV64_UpdateI32( h, vertices.Num() );
	for( int i = 0; i < vertices.Num(); i++ )
	{
		h = FNV64_UpdateFloat( h, vertices[i].x );
		h = FNV64_UpdateFloat( h, vertices[i].y );
		h = FNV64_UpdateFloat( h, vertices[i].z );
	}

	h = FNV64_UpdateI32( h, edges.Num() );
	for( int i = 0; i < edges.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, edges[i].vertexNum[0] );
		h = FNV64_UpdateI32( h, edges[i].vertexNum[1] );
	}

	h = FNV64_UpdateI32( h, edgeIndex.Num() );
	for( int i = 0; i < edgeIndex.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, edgeIndex[i] );
	}

	h = FNV64_UpdateI32( h, faces.Num() );
	for( int i = 0; i < faces.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, faces[i].planeNum );
		h = FNV64_UpdateI32( h, ( int32 )faces[i].flags );
		h = FNV64_UpdateI32( h, faces[i].areas[0] );
		h = FNV64_UpdateI32( h, faces[i].areas[1] );
		h = FNV64_UpdateI32( h, faces[i].firstEdge );
		h = FNV64_UpdateI32( h, faces[i].numEdges );
	}

	h = FNV64_UpdateI32( h, faceIndex.Num() );
	for( int i = 0; i < faceIndex.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, faceIndex[i] );
	}

	h = FNV64_UpdateI32( h, areas.Num() );
	for( int a = 0; a < areas.Num(); a++ )
	{
		h = FNV64_UpdateI32( h, ( int32 )areas[a].flags );
		h = FNV64_UpdateI32( h, ( int32 )areas[a].contents );
		h = FNV64_UpdateI32( h, areas[a].firstFace );
		h = FNV64_UpdateI32( h, areas[a].numFaces );
		h = FNV64_UpdateI32( h, areas[a].cluster );
		h = FNV64_UpdateI32( h, areas[a].clusterAreaNum );

		if( hasFlatReach && areaReachOffset.Num() == areas.Num() + 1 )
		{
			const uint32 begin = areaReachOffset[a];
			const uint32 end = areaReachOffset[a + 1];
			const uint32 count = end - begin;
			h = FNV64_UpdateU32( h, count );
			for( uint32 r = begin; r < end; r++ )
			{
				const aasReachHot_t& hot = reachHot[( int )r];
				const aasReachCold_t& cold = reachCold[( int )r];
				h = FNV64_UpdateI32( h, hot.travelType );
				h = FNV64_UpdateI32( h, hot.toAreaNum );
				h = FNV64_UpdateI32( h, a );
				h = FNV64_UpdateU16( h, hot.travelTime );
				h = FNV64_UpdateU16( h, ( uint16 )( r - begin ) );
				h = FNV64_UpdateFloat( h, cold.start.x );
				h = FNV64_UpdateFloat( h, cold.start.y );
				h = FNV64_UpdateFloat( h, cold.start.z );
				h = FNV64_UpdateFloat( h, cold.end.x );
				h = FNV64_UpdateFloat( h, cold.end.y );
				h = FNV64_UpdateFloat( h, cold.end.z );
				h = FNV64_UpdateI32( h, cold.edgeNum );
				if( hot.travelType == TFL_SPECIAL )
				{
					h = HashDict64( h, self->GetReachSpecialDict( r ) );
				}
			}
		}
		else
		{
			uint32 count = 0;
			for( const idReachability* reach = areas[a].legacyReach; reach != NULL; reach = reach->next )
			{
				count++;
			}
			h = FNV64_UpdateU32( h, count );
			uint32 ord = 0;
			for( const idReachability* reach = areas[a].legacyReach; reach != NULL; reach = reach->next, ord++ )
			{
				h = FNV64_UpdateI32( h, reach->travelType );
				h = FNV64_UpdateI32( h, reach->toAreaNum );
				h = FNV64_UpdateI32( h, a );
				h = FNV64_UpdateU16( h, ( uint16 )reach->travelTime );
				h = FNV64_UpdateU16( h, ( uint16 )ord );
				h = FNV64_UpdateFloat( h, reach->start.x );
				h = FNV64_UpdateFloat( h, reach->start.y );
				h = FNV64_UpdateFloat( h, reach->start.z );
				h = FNV64_UpdateFloat( h, reach->end.x );
				h = FNV64_UpdateFloat( h, reach->end.y );
				h = FNV64_UpdateFloat( h, reach->end.z );
				h = FNV64_UpdateI32( h, reach->edgeNum );
				if( reach->travelType == TFL_SPECIAL )
				{
					h = HashDict64( h, &static_cast<const idReachability_Special*>( reach )->dict );
				}
			}
		}
	}

	h = FNV64_UpdateI32( h, nodes.Num() );
	for( int i = 0; i < nodes.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, nodes[i].planeNum );
		h = FNV64_UpdateI32( h, nodes[i].children[0] );
		h = FNV64_UpdateI32( h, nodes[i].children[1] );
	}

	h = FNV64_UpdateI32( h, portals.Num() );
	for( int i = 0; i < portals.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, portals[i].areaNum );
		h = FNV64_UpdateI32( h, portals[i].clusters[0] );
		h = FNV64_UpdateI32( h, portals[i].clusters[1] );
		h = FNV64_UpdateI32( h, portals[i].clusterAreaNum[0] );
		h = FNV64_UpdateI32( h, portals[i].clusterAreaNum[1] );
	}

	h = FNV64_UpdateI32( h, portalIndex.Num() );
	for( int i = 0; i < portalIndex.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, portalIndex[i] );
	}

	h = FNV64_UpdateI32( h, clusters.Num() );
	for( int i = 0; i < clusters.Num(); i++ )
	{
		h = FNV64_UpdateI32( h, clusters[i].numAreas );
		h = FNV64_UpdateI32( h, clusters[i].numReachableAreas );
		h = FNV64_UpdateI32( h, clusters[i].firstPortal );
		h = FNV64_UpdateI32( h, clusters[i].numPortals );
	}

	return ( uint64 )h;
}

/*
================
idAASFileLocal::WriteTextInternal
================
*/
bool idAASFileLocal::WriteTextInternal( const idStr& outFileName, unsigned int outCRC, bool reverseReachOrder, const char* basePath ) const
{
	int i, num;
	idFile* aasFile;
	idReachability* reach;

	common->Printf( "writing %s\n", outFileName.c_str() );

	aasFile = fileSystem->OpenFileWrite( outFileName, basePath );
	if( !aasFile )
	{
		common->Warning( "Error opening %s", outFileName.c_str() ); //puncho - TC1: let the builder clean up
		return false;
	}

	//puncho - TC1: checked completion, including abort on unwind.
	idFile_WriteBuffer bufferedFile;
	bufferedFile.Init( aasFile );
	aasFile = &bufferedFile;

	aasFile->WriteFloatString( "%s \"%s\"\n\n", AAS_FILEID, AAS_FILEVERSION );
	aasFile->WriteFloatString( "%u\n\n", outCRC );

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
	idList<idReachability*, TAG_AAS> revTemp;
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
			if( reverseReachOrder )
			{
				for( uint32 k = ( uint32 )num; k > 0; k-- )
				{
					const uint32 r = begin + k - 1;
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
		}
		else if( reverseReachOrder )
		{
			revTemp.SetNum( 0 );
			for( reach = areas[i].legacyReach; reach; reach = reach->next )
			{
				revTemp.Append( reach );
			}
			num = revTemp.Num();
			aasFile->WriteFloatString( "\t%d ( %d %d %d %d %d %d ) %d {\n", i, areas[i].flags, areas[i].contents,
									   areas[i].firstFace, areas[i].numFaces, areas[i].cluster, areas[i].clusterAreaNum, num );
			for( int k = num - 1; k >= 0; k-- )
			{
				reach = revTemp[k];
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
		common->Warning( "Error writing %s", outFileName.c_str() );
		return false;
	}

	common->Printf( "done.\n" );

	return true;
}

/*
================
idAASFileLocal::DumpText
================
*/
bool idAASFileLocal::DumpText( const idStr& outFileName ) const
{
	return WriteTextInternal( outFileName, crc, reachesNormalized, "fs_savepath" );
}

/*
================
idAASFileLocal::Write
================
*/
bool idAASFileLocal::Write( const idStr& fileName, unsigned int mapFileCRC )
{
	common->Printf( "[Write AAS]\n" );

	name = fileName;
	crc = mapFileCRC;

	return WriteTextInternal( fileName, mapFileCRC, reachesNormalized );
}

/*
================
idAASFileLocal::ComputeContentHash64
================
*/
uint64 idAASFileLocal::ComputeContentHash64() const
{
	return ComputeContentHash64Internal(
			   crc,
			   settings,
			   planeList,
			   vertices,
			   edges,
			   edgeIndex,
			   faces,
			   faceIndex,
			   areas,
			   nodes,
			   portals,
			   portalIndex,
			   clusters,
			   HasFlatReach(),
			   areaReachOffset,
			   reachHot,
			   reachCold,
			   this );
}

/*
================
idAASFileLocal::NormalizeToReloadedState
================
*/
void idAASFileLocal::NormalizeToReloadedState( const idStr& canonicalName, unsigned int mapFileCRC )
{
	name = canonicalName;
	crc = mapFileCRC;
	settings.noOptimize = false;

	const int numBoxes = Min( Max( settings.numBoundingBoxes, 0 ), MAX_AAS_BOUNDING_BOXES );
	settings.numBoundingBoxes = numBoxes;
	for( int k = 0; k < numBoxes; k++ )
	{
		RoundVec3LikeASCIIText( settings.boundingBoxes[k][0] );
		RoundVec3LikeASCIIText( settings.boundingBoxes[k][1] );
	}
	for( int k = numBoxes; k < MAX_AAS_BOUNDING_BOXES; k++ )
	{
		settings.boundingBoxes[k].Zero();
	}

	RoundVec3LikeASCIIText( settings.gravity );
	settings.gravityDir = settings.gravity;
	settings.gravityValue = settings.gravityDir.Normalize();
	settings.invGravityDir = -settings.gravityDir;

	settings.maxStepHeight = RoundFloatLikeASCIIText( settings.maxStepHeight );
	settings.maxBarrierHeight = RoundFloatLikeASCIIText( settings.maxBarrierHeight );
	settings.maxWaterJumpHeight = RoundFloatLikeASCIIText( settings.maxWaterJumpHeight );
	settings.maxFallHeight = RoundFloatLikeASCIIText( settings.maxFallHeight );
	settings.minFloorCos = RoundFloatLikeASCIIText( settings.minFloorCos );

	for( int i = 0; i < planeList.Num(); i++ )
	{
		idVec3 n = planeList[i].Normal();
		RoundVec3LikeASCIIText( n );
		const float dist = RoundFloatLikeASCIIText( planeList[i].Dist() );
		planeList[i].SetNormal( n );
		planeList[i].SetDist( dist );
	}

	for( int i = 0; i < vertices.Num(); i++ )
	{
		if( !IsValidBinaryFloat( vertices[i].x ) || !IsValidBinaryFloat( vertices[i].y ) || !IsValidBinaryFloat( vertices[i].z ) )
		{
			common->Warning( "NormalizeToReloadedState '%s': vertex %d has non-finite or extreme value", canonicalName.c_str(), i );
		}
		RoundVec3LikeASCIIText( vertices[i] );
	}

	for( int i = 0; i < portals.Num(); i++ )
	{
		portals[i].maxAreaTravelTime = 0;
	}

	if( !reachesNormalized )
	{
		bool hasAnyLegacy = legacyReachBuilt;
		for( int a = 0; !hasAnyLegacy && a < areas.Num(); a++ )
		{
			if( areas[a].legacyReach != NULL )
			{
				hasAnyLegacy = true;
			}
		}

		if( hasAnyLegacy )
		{
			for( int a = 0; a < areas.Num(); a++ )
			{
				areas[a].travelFlags = AreaContentsTravelFlags( a );
				areas[a].legacyRevReach = NULL;

				idReachability* prev = NULL;
				idReachability* cur = areas[a].legacyReach;
				while( cur != NULL )
				{
					idReachability* next = cur->next;
					cur->next = prev;
					cur->rev_next = NULL;
					cur->fromAreaNum = a;
					RoundVec3LikeASCIIText( cur->start );
					RoundVec3LikeASCIIText( cur->end );
					prev = cur;
					cur = next;
				}
				areas[a].legacyReach = prev;
			}
			legacyReachBuilt = true;
			LinkReversedReachability();
			FlattenReachabilities();
		}
		else if( HasFlatReach() && areaReachOffset.Num() == areas.Num() + 1 )
		{
			for( int a = 0; a < areas.Num(); a++ )
			{
				areas[a].travelFlags = AreaContentsTravelFlags( a );
				areas[a].legacyRevReach = NULL;

				const uint32 begin = areaReachOffset[a];
				const uint32 end = areaReachOffset[a + 1];
				for( uint32 lo = begin, hi = ( end > begin ) ? ( end - 1 ) : begin; lo < hi; lo++, hi-- )
				{
					const aasReachHot_t tmpHot = reachHot[( int )lo];
					reachHot[( int )lo] = reachHot[( int )hi];
					reachHot[( int )hi] = tmpHot;

					const aasReachCold_t tmpCold = reachCold[( int )lo];
					reachCold[( int )lo] = reachCold[( int )hi];
					reachCold[( int )hi] = tmpCold;
				}
				for( uint32 r = begin; r < end; r++ )
				{
					reachHot[( int )r].fromAreaNum = a;
					reachHot[( int )r].number = ( uint16 )( ( ( r - begin ) > 0xFFFFu ) ? 0xFFFFu : ( r - begin ) );
					RoundVec3LikeASCIIText( reachCold[( int )r].start );
					RoundVec3LikeASCIIText( reachCold[( int )r].end );
				}

				if( end > begin && specialReaches.Num() > 0 )
				{
					int spLo = 0;
					int spHi = specialReaches.Num();
					while( spLo < spHi )
					{
						const int mid = spLo + ( ( spHi - spLo ) >> 1 );
						if( specialReaches[mid].reachId < begin )
						{
							spLo = mid + 1;
						}
						else
						{
							spHi = mid;
						}
					}
					int spEnd = spLo;
					while( spEnd < specialReaches.Num() && specialReaches[spEnd].reachId < end )
					{
						const uint32 oldId = specialReaches[spEnd].reachId;
						specialReaches[spEnd].reachId = begin + ( end - 1 - oldId );
						spEnd++;
					}
					for( int i = spLo, j = spEnd - 1; i < j; i++, j-- )
					{
						const uint32 tmpId = specialReaches[i].reachId;
						specialReaches[i].reachId = specialReaches[j].reachId;
						specialReaches[j].reachId = tmpId;

						idDict tmpDict;
						tmpDict.TransferKeyValues( specialReaches[i].dict );
						specialReaches[i].dict.TransferKeyValues( specialReaches[j].dict );
						specialReaches[j].dict.TransferKeyValues( tmpDict );
					}
				}
			}
			BuildReverseReachCSR();
			flatReachBuilt = true;
		}
		else
		{
			for( int a = 0; a < areas.Num(); a++ )
			{
				areas[a].travelFlags = AreaContentsTravelFlags( a );
				areas[a].legacyRevReach = NULL;
			}
			FlattenReachabilities();
		}

		reachesNormalized = true;
	}
	else
	{
		for( int a = 0; a < areas.Num(); a++ )
		{
			areas[a].travelFlags = AreaContentsTravelFlags( a );
		}
		if( HasFlatReach() )
		{
			for( int r = 0; r < reachCold.Num(); r++ )
			{
				RoundVec3LikeASCIIText( reachCold[r].start );
				RoundVec3LikeASCIIText( reachCold[r].end );
			}
		}
		for( int a = 0; a < areas.Num(); a++ )
		{
			for( idReachability* reach = areas[a].legacyReach; reach != NULL; reach = reach->next )
			{
				RoundVec3LikeASCIIText( reach->start );
				RoundVec3LikeASCIIText( reach->end );
			}
		}
	}

	FinishAreas();

	bakedRuntimeFixes = aas_runtimeFixes.GetBool();
	sectionsCRC32 = 0;
	contentHash64 = ComputeContentHash64();
}

/*
================
idAASFileLocal::WriteBinary
================
*/
bool idAASFileLocal::WriteBinary( const idStr& baasFileName, unsigned int mapFileCRC ) const
{
	int treeDepth = 0;
	if( !ComputeSafeTreeDepth( nodes, areas.Num(), treeDepth ) )
	{
		common->Warning( "WriteBinary '%s': node tree invalid or depth %d exceeds %d", baasFileName.c_str(), treeDepth, MAX_AAS_TREE_DEPTH );
		return false;
	}
	for( int i = 0; i < planeList.Num(); i++ )
	{
		if( !IsValidBinaryFloat( planeList[i][0] ) || !IsValidBinaryFloat( planeList[i][1] ) ||
				!IsValidBinaryFloat( planeList[i][2] ) || !IsValidBinaryFloat( planeList[i][3] ) )
		{
			common->Warning( "WriteBinary '%s': plane %d has non-finite or extreme float", baasFileName.c_str(), i );
			return false;
		}
	}
	for( int i = 0; i < vertices.Num(); i++ )
	{
		if( !IsValidBinaryFloat( vertices[i].x ) || !IsValidBinaryFloat( vertices[i].y ) || !IsValidBinaryFloat( vertices[i].z ) )
		{
			common->Warning( "WriteBinary '%s': vertex %d has non-finite or extreme float", baasFileName.c_str(), i );
			return false;
		}
	}
	const int checkBoxes = Min( Max( settings.numBoundingBoxes, 0 ), MAX_AAS_BOUNDING_BOXES );
	for( int i = 0; i < checkBoxes; i++ )
	{
		for( int b = 0; b < 2; b++ )
		{
			const idVec3& v = settings.boundingBoxes[i][b];
			if( !IsValidBinaryFloat( v.x ) || !IsValidBinaryFloat( v.y ) || !IsValidBinaryFloat( v.z ) )
			{
				common->Warning( "WriteBinary '%s': settings bbox %d has non-finite or extreme float", baasFileName.c_str(), i );
				return false;
			}
		}
	}
	if( !IsValidBinaryFloat( settings.gravity.x ) || !IsValidBinaryFloat( settings.gravity.y ) || !IsValidBinaryFloat( settings.gravity.z ) ||
			!IsValidBinaryFloat( settings.maxStepHeight ) || !IsValidBinaryFloat( settings.maxBarrierHeight ) ||
			!IsValidBinaryFloat( settings.maxWaterJumpHeight ) || !IsValidBinaryFloat( settings.maxFallHeight ) ||
			!IsValidBinaryFloat( settings.minFloorCos ) )
	{
		common->Warning( "WriteBinary '%s': settings float parameter is non-finite or extreme", baasFileName.c_str() );
		return false;
	}

	// Support legacy-only in-memory files gracefully via local temporary CSR tables
	idList<uint32, TAG_AAS> tmpOffset;
	idList<aasReachHot_t, TAG_AAS> tmpHot;
	idList<aasReachCold_t, TAG_AAS> tmpCold;
	idList<aasReachSpecial_t, TAG_AAS> tmpSpec;

	const uint32* roffPtr = areaReachOffset.Ptr();
	int roffCount = areaReachOffset.Num();
	const aasReachHot_t* rhotPtr = reachHot.Ptr();
	const aasReachCold_t* rcldPtr = reachCold.Ptr();
	const aasReachSpecial_t* specPtr = specialReaches.Ptr();
	int numReach = reachHot.Num();
	int numSpec = specialReaches.Num();

	if( !HasFlatReach() )
	{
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
			common->Warning( "WriteBinary '%s': reachability count exceeds INT_MAX", baasFileName.c_str() );
			return false;
		}
		tmpOffset.SetNum( numAreas + 1 );
		tmpHot.SetNum( ( int )total );
		tmpCold.SetNum( ( int )total );
		uint32 cursor = 0;
		for( int a = 0; a < numAreas; a++ )
		{
			tmpOffset[a] = cursor;
			uint32 ord = 0;
			for( const idReachability* reach = areas[a].legacyReach; reach != NULL; reach = reach->next, ord++ )
			{
				if( reach->toAreaNum < 0 || reach->toAreaNum >= numAreas )
				{
					common->Warning( "WriteBinary '%s': reachability target %d out of range [0, %d)",
									 baasFileName.c_str(), reach->toAreaNum, numAreas );
					return false;
				}
				aasReachHot_t& hot = tmpHot[( int )cursor];
				hot.travelType = reach->travelType;
				hot.toAreaNum = reach->toAreaNum;
				hot.fromAreaNum = a;
				hot.travelTime = reach->travelTime;
				hot.number = ( uint16 )( ( ord > 0xFFFFu ) ? 0xFFFFu : ord );

				aasReachCold_t& cold = tmpCold[( int )cursor];
				cold.start = reach->start;
				cold.end = reach->end;
				cold.edgeNum = reach->edgeNum;

				if( reach->travelType == TFL_SPECIAL )
				{
					aasReachSpecial_t& sp = tmpSpec.Alloc();
					sp.reachId = cursor;
					sp.dict = static_cast<const idReachability_Special*>( reach )->dict;
				}
				cursor++;
			}
		}
		tmpOffset[numAreas] = cursor;
		roffPtr = tmpOffset.Ptr();
		roffCount = tmpOffset.Num();
		rhotPtr = tmpHot.Ptr();
		rcldPtr = tmpCold.Ptr();
		specPtr = tmpSpec.Ptr();
		numReach = tmpHot.Num();
		numSpec = tmpSpec.Num();
	}

	idList<byte, TAG_AAS> settBuf;
	SerializeSettingsBinary( settings, settBuf );

	idList<byte, TAG_AAS> specBuf;
	SerializeSpecialBinary( specPtr, numSpec, specBuf );

	// Compute packed section CRCs before opening / streaming header
	idList<byte, TAG_AAS> chunkBuf;
	chunkBuf.SetNum( BAAS_IO_CHUNK_BYTES );

	unsigned int faceCRC = 0;
	CRC32_InitChecksum( faceCRC );
	for( int base = 0; base < faces.Num(); )
	{
		const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskFace_t );
		const int rows = Min( faces.Num() - base, maxRows );
		baasDiskFace_t* dst = ( baasDiskFace_t* )chunkBuf.Ptr();
		for( int i = 0; i < rows; i++ )
		{
			PackDiskFace( faces[base + i], dst[i] );
		}
		CRC32_UpdateChecksum( faceCRC, dst, rows * ( int )sizeof( baasDiskFace_t ) );
		base += rows;
	}
	CRC32_FinishChecksum( faceCRC );

	unsigned int areaCRC = 0;
	CRC32_InitChecksum( areaCRC );
	for( int base = 0; base < areas.Num(); )
	{
		const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskArea_t );
		const int rows = Min( areas.Num() - base, maxRows );
		baasDiskArea_t* dst = ( baasDiskArea_t* )chunkBuf.Ptr();
		for( int i = 0; i < rows; i++ )
		{
			PackDiskArea( areas[base + i], dst[i] );
		}
		CRC32_UpdateChecksum( areaCRC, dst, rows * ( int )sizeof( baasDiskArea_t ) );
		base += rows;
	}
	CRC32_FinishChecksum( areaCRC );

	unsigned int portCRC = 0;
	CRC32_InitChecksum( portCRC );
	for( int base = 0; base < portals.Num(); )
	{
		const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskPortal_t );
		const int rows = Min( portals.Num() - base, maxRows );
		baasDiskPortal_t* dst = ( baasDiskPortal_t* )chunkBuf.Ptr();
		for( int i = 0; i < rows; i++ )
		{
			PackDiskPortal( portals[base + i], dst[i] );
		}
		CRC32_UpdateChecksum( portCRC, dst, rows * ( int )sizeof( baasDiskPortal_t ) );
		base += rows;
	}
	CRC32_FinishChecksum( portCRC );

	static const char sectionNames[BAAS_REQUIRED_SECTION_COUNT][4] =
	{
		{ 'S', 'E', 'T', 'T' },
		{ 'P', 'L', 'A', 'N' },
		{ 'V', 'E', 'R', 'T' },
		{ 'E', 'D', 'G', 'E' },
		{ 'E', 'I', 'D', 'X' },
		{ 'F', 'A', 'C', 'E' },
		{ 'F', 'I', 'D', 'X' },
		{ 'A', 'R', 'E', 'A' },
		{ 'N', 'O', 'D', 'E' },
		{ 'P', 'O', 'R', 'T' },
		{ 'P', 'I', 'D', 'X' },
		{ 'C', 'L', 'U', 'S' },
		{ 'R', 'O', 'F', 'F' },
		{ 'R', 'H', 'O', 'T' },
		{ 'R', 'C', 'L', 'D' },
		{ 'S', 'P', 'E', 'C' }
	};

	for( int r = 0; r < numReach; r++ )
	{
		const idVec3& st = rcldPtr[r].start;
		const idVec3& en = rcldPtr[r].end;
		if( !IsValidBinaryFloat( st.x ) || !IsValidBinaryFloat( st.y ) || !IsValidBinaryFloat( st.z ) ||
				!IsValidBinaryFloat( en.x ) || !IsValidBinaryFloat( en.y ) || !IsValidBinaryFloat( en.z ) )
		{
			common->Warning( "WriteBinary '%s': reach %d endpoint has non-finite or extreme float", baasFileName.c_str(), r );
			return false;
		}
	}

	const bool hasPropSection = ( propRecords.Num() > 0 );
	baasPropSectionHeader_t hdrProp;
	memset( &hdrProp, 0, sizeof( hdrProp ) );
	uint64 propRecordsBytes = 0;
	uint64 propHullBytes = 0;
	uint64 propOffsetBytes = 0;
	uint64 propIdsBytes = 0;
	uint64 propSectionSize = 0;
	unsigned int propCRC = 0;

	if( hasPropSection )
	{
		if( propRecords.Num() > INT_MAX / 2 ||
				areaPropOffset.Num() != areas.Num() + 1 ||
				areaPropOffset[0] != 0u ||
				areaPropOffset[areas.Num()] != ( uint32 )areaPropIds.Num() )
		{
			common->Warning( "WriteBinary '%s': invalid PROP CSR table sizes", baasFileName.c_str() );
			return false;
		}
		for( int v = 0; v < propHullVerts.Num(); v++ )
		{
			if( !IsValidBinaryFloat( propHullVerts[v].x ) || !IsValidBinaryFloat( propHullVerts[v].y ) )
			{
				common->Warning( "WriteBinary '%s': PROP hull vertex %d has invalid float", baasFileName.c_str(), v );
				return false;
			}
		}
		for( int p = 0; p < propRecords.Num(); p++ )
		{
			const baasPropRecord_t& rec = propRecords[p];
			if( rec.reserved != 0u ||
					rec.mapEntityIndex < 1 || rec.mapEntityIndex >= INT_MAX ||
					( rec.flags & ~( BAAS_PROP_FLAG_SOLID | BAAS_PROP_FLAG_FORCE_OBSTACLE ) ) != 0u ||
					!IsValidBinaryFloat( rec.boundsMin.x ) || !IsValidBinaryFloat( rec.boundsMin.y ) ||
					!IsValidBinaryFloat( rec.boundsMax.x ) || !IsValidBinaryFloat( rec.boundsMax.y ) ||
					!IsValidBinaryFloat( rec.minZ ) || !IsValidBinaryFloat( rec.maxZ ) ||
					rec.boundsMin.x > rec.boundsMax.x || rec.boundsMin.y > rec.boundsMax.y || rec.minZ > rec.maxZ ||
					rec.numHullVerts < 3 || rec.numHullVerts > BAAS_PROP_MAX_HULL_VERTS ||
					( uint64 )rec.firstHullVert + ( uint64 )rec.numHullVerts > ( uint64 )propHullVerts.Num() ||
					!AAS_IsStrictlyConvexCCWHull2D( &propHullVerts[( int )rec.firstHullVert], ( int )rec.numHullVerts ) )
			{
				common->Warning( "WriteBinary '%s': PROP record %d failed validation", baasFileName.c_str(), p );
				return false;
			}
		}
		for( int a = 0; a < areas.Num(); a++ )
		{
			if( areaPropOffset[a] > areaPropOffset[a + 1] )
			{
				common->Warning( "WriteBinary '%s': PROP areaPropOffset not monotonic at area %d", baasFileName.c_str(), a );
				return false;
			}
		}
		for( int k = 0; k < areaPropIds.Num(); k++ )
		{
			if( areaPropIds[k] >= ( uint32 )propRecords.Num() )
			{
				common->Warning( "WriteBinary '%s': PROP areaPropIds[%d] out of range", baasFileName.c_str(), k );
				return false;
			}
		}

		hdrProp.version = BAAS_PROP_VERSION;
		hdrProp.numProps = ( uint32 )propRecords.Num();
		hdrProp.numHullVerts = ( uint32 )propHullVerts.Num();
		hdrProp.numAreaPropIds = ( uint32 )areaPropIds.Num();

		propRecordsBytes = ( uint64 )propRecords.Num() * ( uint64 )sizeof( baasPropRecord_t );
		propHullBytes = ( uint64 )propHullVerts.Num() * ( uint64 )sizeof( idVec2 );
		propOffsetBytes = ( uint64 )areaPropOffset.Num() * ( uint64 )sizeof( uint32 );
		propIdsBytes = ( uint64 )areaPropIds.Num() * ( uint64 )sizeof( uint32 );
		propSectionSize = ( uint64 )sizeof( baasPropSectionHeader_t ) + propRecordsBytes + propHullBytes + propOffsetBytes + propIdsBytes;
		if( propSectionSize > ( uint64 )INT_MAX )
		{
			common->Warning( "WriteBinary '%s': PROP section exceeds 2 GiB limit", baasFileName.c_str() );
			return false;
		}

		CRC32_InitChecksum( propCRC );
		CRC32_UpdateChecksum( propCRC, &hdrProp, ( int )sizeof( hdrProp ) );
		if( propRecordsBytes > 0 )
		{
			CRC32_UpdateChecksum( propCRC, propRecords.Ptr(), ( int )propRecordsBytes );
		}
		if( propHullBytes > 0 )
		{
			CRC32_UpdateChecksum( propCRC, propHullVerts.Ptr(), ( int )propHullBytes );
		}
		if( propOffsetBytes > 0 )
		{
			CRC32_UpdateChecksum( propCRC, areaPropOffset.Ptr(), ( int )propOffsetBytes );
		}
		if( propIdsBytes > 0 )
		{
			CRC32_UpdateChecksum( propCRC, areaPropIds.Ptr(), ( int )propIdsBytes );
		}
		CRC32_FinishChecksum( propCRC );
	}

	const uint32 numSections = hasPropSection ? ( BAAS_REQUIRED_SECTION_COUNT + 1u ) : BAAS_REQUIRED_SECTION_COUNT;
	const uint64 sectionSizes[BAAS_REQUIRED_SECTION_COUNT + 1] =
	{
		( uint64 )settBuf.Num(),
		( uint64 )planeList.Num() * sizeof( idPlane ),
		( uint64 )vertices.Num() * sizeof( aasVertex_t ),
		( uint64 )edges.Num() * sizeof( aasEdge_t ),
		( uint64 )edgeIndex.Num() * sizeof( aasIndex_t ),
		( uint64 )faces.Num() * sizeof( baasDiskFace_t ),
		( uint64 )faceIndex.Num() * sizeof( aasIndex_t ),
		( uint64 )areas.Num() * sizeof( baasDiskArea_t ),
		( uint64 )nodes.Num() * sizeof( aasNode_t ),
		( uint64 )portals.Num() * sizeof( baasDiskPortal_t ),
		( uint64 )portalIndex.Num() * sizeof( aasIndex_t ),
		( uint64 )clusters.Num() * sizeof( aasCluster_t ),
		( uint64 )roffCount * sizeof( uint32 ),
		( uint64 )numReach * sizeof( aasReachHot_t ),
		( uint64 )numReach * sizeof( aasReachCold_t ),
		( uint64 )specBuf.Num(),
		propSectionSize
	};

	static const char propFourCC[4] = { 'P', 'R', 'O', 'P' };
	baasSectionDirEntry_t dirEntries[BAAS_REQUIRED_SECTION_COUNT + 1];
	uint64 curOffset = sizeof( baasHeader_t );
	for( uint32 s = 0; s < numSections; s++ )
	{
		const uint64 sz = sectionSizes[s];
		const uint64 pad = ( uint64 )ComputeSectionPad( sz );
		if( sz > ( uint64 )INT_MAX || curOffset > ( uint64 )INT_MAX - sz - pad )
		{
			common->Warning( "WriteBinary '%s': file size exceeds 2 GiB limit", baasFileName.c_str() );
			return false;
		}
		memset( &dirEntries[s], 0, sizeof( dirEntries[s] ) );
		memcpy( dirEntries[s].fourCC, ( s < BAAS_REQUIRED_SECTION_COUNT ) ? sectionNames[s] : propFourCC, 4 );
		dirEntries[s].flags = 0;
		dirEntries[s].offset = curOffset;
		dirEntries[s].size = sz;
		dirEntries[s].reserved = 0;
		curOffset += sz + pad;
	}

	const uint64 dirBytes = ( uint64 )numSections * ( uint64 )sizeof( baasSectionDirEntry_t );
	if( curOffset > ( uint64 )INT_MAX - dirBytes )
	{
		common->Warning( "WriteBinary '%s': file size exceeds 2 GiB limit", baasFileName.c_str() );
		return false;
	}

	const uint32 sectionCRCs[BAAS_REQUIRED_SECTION_COUNT + 1] =
	{
		CRC32_BlockChecksum( settBuf.Ptr(), settBuf.Num() ),
		CRC32_BlockChecksum( planeList.Ptr(), ( int )sectionSizes[1] ),
		CRC32_BlockChecksum( vertices.Ptr(), ( int )sectionSizes[2] ),
		CRC32_BlockChecksum( edges.Ptr(), ( int )sectionSizes[3] ),
		CRC32_BlockChecksum( edgeIndex.Ptr(), ( int )sectionSizes[4] ),
		faceCRC,
		CRC32_BlockChecksum( faceIndex.Ptr(), ( int )sectionSizes[6] ),
		areaCRC,
		CRC32_BlockChecksum( nodes.Ptr(), ( int )sectionSizes[8] ),
		portCRC,
		CRC32_BlockChecksum( portalIndex.Ptr(), ( int )sectionSizes[10] ),
		CRC32_BlockChecksum( clusters.Ptr(), ( int )sectionSizes[11] ),
		CRC32_BlockChecksum( roffPtr, ( int )sectionSizes[12] ),
		CRC32_BlockChecksum( rhotPtr, ( int )sectionSizes[13] ),
		CRC32_BlockChecksum( rcldPtr, ( int )sectionSizes[14] ),
		CRC32_BlockChecksum( specBuf.Ptr(), specBuf.Num() ),
		( uint32 )propCRC
	};
	for( uint32 s = 0; s < numSections; s++ )
	{
		dirEntries[s].crc32 = sectionCRCs[s];
	}
	const uint64 sectionDirOffset = curOffset;
	const uint32 sectionsCRC = CRC32_BlockChecksum( dirEntries, ( int )dirBytes );

	const uint64 computedHash64 = ( reachesNormalized && crc == mapFileCRC && contentHash64 != 0 )
								  ? contentHash64
								  : ComputeContentHash64Internal(
									  mapFileCRC, settings, planeList, vertices, edges, edgeIndex,
									  faces, faceIndex, areas, nodes, portals, portalIndex, clusters,
									  HasFlatReach(), areaReachOffset, reachHot, reachCold, this );

	baasHeader_t hdr;
	memset( &hdr, 0, sizeof( hdr ) );
	memcpy( hdr.magic, BAAS_MAGIC, sizeof( hdr.magic ) );
	hdr.formatVersion = BAAS_FORMAT_VERSION;
	hdr.flags = BAAS_FLAG_CENTERS_BOUNDS | BAAS_FLAG_HAS_SECTIONS |
				( aas_runtimeFixes.GetBool() ? BAAS_FLAG_RUNTIME_FIXES_F5 : 0u );
	hdr.geometryCRC = ( uint32 )mapFileCRC;
	hdr.contentHash64 = computedHash64;
	hdr.buildNumber = ( uint32 )BUILD_NUMBER;
	hdr.settingsHash32 = settings.ComputeHash32();
	hdr.numPlanes = ( uint32 )planeList.Num();
	hdr.numVertices = ( uint32 )vertices.Num();
	hdr.numEdges = ( uint32 )edges.Num();
	hdr.numEdgeIndex = ( uint32 )edgeIndex.Num();
	hdr.numFaces = ( uint32 )faces.Num();
	hdr.numFaceIndex = ( uint32 )faceIndex.Num();
	hdr.numAreas = ( uint32 )areas.Num();
	hdr.numNodes = ( uint32 )nodes.Num();
	hdr.numPortals = ( uint32 )portals.Num();
	hdr.numPortalIndex = ( uint32 )portalIndex.Num();
	hdr.numClusters = ( uint32 )clusters.Num();
	hdr.numReach = ( uint32 )numReach;
	hdr.numSpecialReach = ( uint32 )numSpec;
	hdr.numSections = numSections;
	hdr.sectionDirOffset = sectionDirOffset;
	hdr.maxTreeDepth = ( uint32 )treeDepth;
	hdr.sectionsCRC32 = sectionsCRC;
	hdr.propBakeCRC = propBakeCRC;
	hdr.headerCRC32 = CRC32_BlockChecksum( &hdr, ( int )offsetof( baasHeader_t, headerCRC32 ) );

	common->Printf( "writing %s\n", baasFileName.c_str() );

	idFile* rawFile = fileSystem->OpenFileWrite( baasFileName, "fs_basepath" );
	if( rawFile == NULL )
	{
		common->Warning( "Error opening %s", baasFileName.c_str() );
		return false;
	}

	idFile_WriteBuffer bufferedFile;
	bufferedFile.Init( rawFile );

	if( !WriteAllBytes( &bufferedFile, &hdr, sizeof( hdr ) ) )
	{
		common->Warning( "Error writing %s header", baasFileName.c_str() );
		return false;
	}

	const void* rawPtrs[BAAS_REQUIRED_SECTION_COUNT] =
	{
		settBuf.Ptr(),
		planeList.Ptr(),
		vertices.Ptr(),
		edges.Ptr(),
		edgeIndex.Ptr(),
		NULL, // FACE packed
		faceIndex.Ptr(),
		NULL, // AREA packed
		nodes.Ptr(),
		NULL, // PORT packed
		portalIndex.Ptr(),
		clusters.Ptr(),
		roffPtr,
		rhotPtr,
		rcldPtr,
		specBuf.Ptr()
	};

	bool ok = true;
	for( uint32 s = 0; ok && s < BAAS_REQUIRED_SECTION_COUNT; s++ )
	{
		if( s == 5 )
		{
			for( int base = 0; base < faces.Num(); )
			{
				const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskFace_t );
				const int rows = Min( faces.Num() - base, maxRows );
				baasDiskFace_t* dst = ( baasDiskFace_t* )chunkBuf.Ptr();
				for( int i = 0; i < rows; i++ )
				{
					PackDiskFace( faces[base + i], dst[i] );
				}
				if( !WriteAllBytes( &bufferedFile, dst, ( uint64 )rows * sizeof( baasDiskFace_t ) ) )
				{
					ok = false;
					break;
				}
				base += rows;
			}
		}
		else if( s == 7 )
		{
			for( int base = 0; base < areas.Num(); )
			{
				const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskArea_t );
				const int rows = Min( areas.Num() - base, maxRows );
				baasDiskArea_t* dst = ( baasDiskArea_t* )chunkBuf.Ptr();
				for( int i = 0; i < rows; i++ )
				{
					PackDiskArea( areas[base + i], dst[i] );
				}
				if( !WriteAllBytes( &bufferedFile, dst, ( uint64 )rows * sizeof( baasDiskArea_t ) ) )
				{
					ok = false;
					break;
				}
				base += rows;
			}
		}
		else if( s == 9 )
		{
			for( int base = 0; base < portals.Num(); )
			{
				const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskPortal_t );
				const int rows = Min( portals.Num() - base, maxRows );
				baasDiskPortal_t* dst = ( baasDiskPortal_t* )chunkBuf.Ptr();
				for( int i = 0; i < rows; i++ )
				{
					PackDiskPortal( portals[base + i], dst[i] );
				}
				if( !WriteAllBytes( &bufferedFile, dst, ( uint64 )rows * sizeof( baasDiskPortal_t ) ) )
				{
					ok = false;
					break;
				}
				base += rows;
			}
		}
		else
		{
			ok = WriteAllBytes( &bufferedFile, rawPtrs[s], sectionSizes[s] );
		}

		if( ok )
		{
			ok = WriteZeroPad( &bufferedFile, ComputeSectionPad( sectionSizes[s] ) );
		}
	}

	if( ok && hasPropSection )
	{
		ok = WriteAllBytes( &bufferedFile, &hdrProp, sizeof( hdrProp ) );
		if( ok && propRecordsBytes > 0 )
		{
			ok = WriteAllBytes( &bufferedFile, propRecords.Ptr(), propRecordsBytes );
		}
		if( ok && propHullBytes > 0 )
		{
			ok = WriteAllBytes( &bufferedFile, propHullVerts.Ptr(), propHullBytes );
		}
		if( ok && propOffsetBytes > 0 )
		{
			ok = WriteAllBytes( &bufferedFile, areaPropOffset.Ptr(), propOffsetBytes );
		}
		if( ok && propIdsBytes > 0 )
		{
			ok = WriteAllBytes( &bufferedFile, areaPropIds.Ptr(), propIdsBytes );
		}
		if( ok )
		{
			ok = WriteZeroPad( &bufferedFile, ComputeSectionPad( propSectionSize ) );
		}
	}

	if( ok )
	{
		ok = WriteAllBytes( &bufferedFile, dirEntries, dirBytes );
	}

	if( !ok || !bufferedFile.Close() )
	{
		common->Warning( "Error writing %s", baasFileName.c_str() );
		return false;
	}

	common->Printf( "done.\n" );
	return true;
}

/*
================
idAASFileLocal::LoadBinary
================
*/
bool idAASFileLocal::LoadBinary( const idStr& baasFileName, unsigned int mapFileCRC )
{
	const bool census = unlikely( aasLoadCensus.GetBool() );
	const uint64 loadStartUs = census ? Sys_Microseconds() : 0;

	resolvedFile_t loc;
	const bool located = fileSystem->LocateFile( baasFileName.c_str(), loc, FSFLAG_SEARCH_DIRS );
	idFile* fp = ( located && loc.kind == 2 )
				 ? fileSystem->OpenFileReadMemory( baasFileName )
				 : fileSystem->OpenFileRead( baasFileName );
	if( fp == NULL )
	{
		return false;
	}

	struct fileCloser_t
	{
		idFile* f;
		~fileCloser_t()
		{
			if( f != NULL )
			{
				fileSystem->CloseFile( f );
			}
		}
	} closer = { fp };

	const int fileLenInt = fp->Length();
	if( fileLenInt < ( int )sizeof( baasHeader_t ) )
	{
		common->Warning( "LoadBinary '%s': truncated header (%d bytes)", baasFileName.c_str(), fileLenInt );
		return false;
	}
	const uint64 fileLen = ( uint64 )fileLenInt;

	baasHeader_t hdr;
	if( fp->Read( &hdr, sizeof( hdr ) ) != ( int )sizeof( hdr ) )
	{
		common->Warning( "LoadBinary '%s': failed to read header", baasFileName.c_str() );
		return false;
	}

	static constexpr uint32 knownFlags = BAAS_FLAG_CENTERS_BOUNDS | BAAS_FLAG_RUNTIME_FIXES_F5 | BAAS_FLAG_HAS_SECTIONS;
	if( memcmp( hdr.magic, BAAS_MAGIC, sizeof( hdr.magic ) ) != 0 ||
			hdr.formatVersion != BAAS_FORMAT_VERSION ||
			( hdr.flags & BAAS_FLAG_HAS_SECTIONS ) == 0 ||
			( hdr.flags & ~knownFlags ) != 0 ||
			hdr.reserved[0] != 0 || hdr.reserved[1] != 0 || hdr.reserved[2] != 0 || hdr.reserved[3] != 0 )
	{
		common->Warning( "LoadBinary '%s': invalid header magic/version/flags", baasFileName.c_str() );
		return false;
	}

	const uint32 expectedHeaderCRC = CRC32_BlockChecksum( &hdr, ( int )offsetof( baasHeader_t, headerCRC32 ) );
	if( hdr.headerCRC32 != expectedHeaderCRC )
	{
		common->Warning( "LoadBinary '%s': header CRC mismatch (0x%08x != 0x%08x)",
						 baasFileName.c_str(), hdr.headerCRC32, expectedHeaderCRC );
		return false;
	}

	if( hdr.maxTreeDepth > MAX_AAS_TREE_DEPTH )
	{
		common->Warning( "LoadBinary '%s': maxTreeDepth %u exceeds %d",
						 baasFileName.c_str(), hdr.maxTreeDepth, MAX_AAS_TREE_DEPTH );
		return false;
	}

	if( hdr.numSections < BAAS_REQUIRED_SECTION_COUNT || hdr.numSections > BAAS_MAX_SECTIONS )
	{
		common->Warning( "LoadBinary '%s': invalid section count %u", baasFileName.c_str(), hdr.numSections );
		return false;
	}

	if( hdr.sectionDirOffset < sizeof( baasHeader_t ) ||
			( hdr.sectionDirOffset & 15ull ) != 0ull ||
			hdr.sectionDirOffset > ( uint64 )INT_MAX )
	{
		common->Warning( "LoadBinary '%s': invalid sectionDirOffset %llu",
						 baasFileName.c_str(), ( unsigned long long )hdr.sectionDirOffset );
		return false;
	}

	const uint64 dirBytes = ( uint64 )hdr.numSections * ( uint64 )sizeof( baasSectionDirEntry_t );
	if( hdr.sectionDirOffset > fileLen || dirBytes > fileLen - hdr.sectionDirOffset )
	{
		common->Warning( "LoadBinary '%s': section directory out of file bounds", baasFileName.c_str() );
		return false;
	}

	if( hdr.numPlanes > ( uint32 )INT_MAX ||
			hdr.numVertices > ( uint32 )INT_MAX ||
			hdr.numEdges > ( uint32 )INT_MAX ||
			hdr.numEdgeIndex > ( uint32 )INT_MAX ||
			hdr.numFaces > ( uint32 )INT_MAX ||
			hdr.numFaceIndex > ( uint32 )INT_MAX ||
			hdr.numAreas > ( uint32 )INT_MAX ||
			hdr.numNodes > ( uint32 )INT_MAX ||
			hdr.numPortals > ( uint32 )INT_MAX ||
			hdr.numPortalIndex > ( uint32 )INT_MAX ||
			hdr.numClusters > ( uint32 )INT_MAX ||
			hdr.numReach > ( uint32 )INT_MAX ||
			hdr.numSpecialReach > ( uint32 )INT_MAX ||
			hdr.numAreas >= ( uint32 )INT_MAX )
	{
		common->Warning( "LoadBinary '%s': header element count exceeds INT_MAX", baasFileName.c_str() );
		return false;
	}

	if( mapFileCRC != 0 && hdr.geometryCRC != ( uint32 )mapFileCRC )
	{
		common->Warning( "AAS binary '%s' is out of date", baasFileName.c_str() );
		return false;
	}

	baasSectionDirEntry_t dirEntries[BAAS_MAX_SECTIONS];
	if( fp->Seek( ( long )hdr.sectionDirOffset, FS_SEEK_SET ) != 0 ||
			!ReadAllBytes( fp, dirEntries, dirBytes ) )
	{
		common->Warning( "LoadBinary '%s': failed to read section directory", baasFileName.c_str() );
		return false;
	}

	const uint32 actualSectionsCRC = CRC32_BlockChecksum( dirEntries, ( int )dirBytes );
	if( actualSectionsCRC != hdr.sectionsCRC32 )
	{
		common->Warning( "LoadBinary '%s': section directory CRC mismatch (0x%08x != 0x%08x)",
						 baasFileName.c_str(), actualSectionsCRC, hdr.sectionsCRC32 );
		return false;
	}

	for( uint32 i = 0; i < hdr.numSections; i++ )
	{
		const baasSectionDirEntry_t& e = dirEntries[i];
		if( e.flags != 0 ||
				e.reserved != 0 ||
				e.offset < sizeof( baasHeader_t ) ||
				( e.offset & 15ull ) != 0ull ||
				e.size > hdr.sectionDirOffset ||
				e.offset > hdr.sectionDirOffset - e.size ||
				e.size > ( uint64 )INT_MAX )
		{
			common->Warning( "LoadBinary '%s': invalid section[%u] bounds", baasFileName.c_str(), i );
			return false;
		}
		for( uint32 j = i + 1; j < hdr.numSections; j++ )
		{
			if( memcmp( e.fourCC, dirEntries[j].fourCC, 4 ) == 0 )
			{
				common->Warning( "LoadBinary '%s': duplicate section fourCC", baasFileName.c_str() );
				return false;
			}
		}
	}

	uint32 readOrder[BAAS_MAX_SECTIONS];
	for( uint32 i = 0; i < hdr.numSections; i++ )
	{
		readOrder[i] = i;
	}
	for( uint32 i = 1; i < hdr.numSections; i++ )
	{
		const uint32 key = readOrder[i];
		uint32 j = i;
		while( j > 0 && dirEntries[readOrder[j - 1]].offset > dirEntries[key].offset )
		{
			readOrder[j] = readOrder[j - 1];
			j--;
		}
		readOrder[j] = key;
	}
	for( uint32 k = 1; k < hdr.numSections; k++ )
	{
		const baasSectionDirEntry_t& prev = dirEntries[readOrder[k - 1]];
		const baasSectionDirEntry_t& curr = dirEntries[readOrder[k]];
		if( prev.offset + prev.size > curr.offset )
		{
			common->Warning( "LoadBinary '%s': overlapping section spans", baasFileName.c_str() );
			return false;
		}
	}

	static const char reqNames[BAAS_REQUIRED_SECTION_COUNT][4] =
	{
		{ 'S', 'E', 'T', 'T' },
		{ 'P', 'L', 'A', 'N' },
		{ 'V', 'E', 'R', 'T' },
		{ 'E', 'D', 'G', 'E' },
		{ 'E', 'I', 'D', 'X' },
		{ 'F', 'A', 'C', 'E' },
		{ 'F', 'I', 'D', 'X' },
		{ 'A', 'R', 'E', 'A' },
		{ 'N', 'O', 'D', 'E' },
		{ 'P', 'O', 'R', 'T' },
		{ 'P', 'I', 'D', 'X' },
		{ 'C', 'L', 'U', 'S' },
		{ 'R', 'O', 'F', 'F' },
		{ 'R', 'H', 'O', 'T' },
		{ 'R', 'C', 'L', 'D' },
		{ 'S', 'P', 'E', 'C' }
	};
	const uint64 expectedFixedSizes[BAAS_REQUIRED_SECTION_COUNT] =
	{
		0ull, // SETT checked via range
		( uint64 )hdr.numPlanes * sizeof( idPlane ),
		( uint64 )hdr.numVertices * sizeof( aasVertex_t ),
		( uint64 )hdr.numEdges * sizeof( aasEdge_t ),
		( uint64 )hdr.numEdgeIndex * sizeof( aasIndex_t ),
		( uint64 )hdr.numFaces * sizeof( baasDiskFace_t ),
		( uint64 )hdr.numFaceIndex * sizeof( aasIndex_t ),
		( uint64 )hdr.numAreas * sizeof( baasDiskArea_t ),
		( uint64 )hdr.numNodes * sizeof( aasNode_t ),
		( uint64 )hdr.numPortals * sizeof( baasDiskPortal_t ),
		( uint64 )hdr.numPortalIndex * sizeof( aasIndex_t ),
		( uint64 )hdr.numClusters * sizeof( aasCluster_t ),
		( ( uint64 )hdr.numAreas + 1ull ) * sizeof( uint32 ),
		( uint64 )hdr.numReach * sizeof( aasReachHot_t ),
		( uint64 )hdr.numReach * sizeof( aasReachCold_t ),
		0ull // SPEC checked >= 4
	};

	int secRole[BAAS_MAX_SECTIONS];
	for( uint32 i = 0; i < hdr.numSections; i++ )
	{
		secRole[i] = -1;
	}
	for( uint32 r = 0; r < BAAS_REQUIRED_SECTION_COUNT; r++ )
	{
		const int idx = FindSectionIndex( dirEntries, hdr.numSections, reqNames[r] );
		if( idx < 0 )
		{
			common->Warning( "LoadBinary '%s': missing required section %.4s", baasFileName.c_str(), reqNames[r] );
			return false;
		}
		const uint64 sz = dirEntries[idx].size;
		if( r == 0 )
		{
			if( sz < 56ull || sz > BAAS_MAX_SETT_BYTES )
			{
				common->Warning( "LoadBinary '%s': invalid SETT size %llu", baasFileName.c_str(), ( unsigned long long )sz );
				return false;
			}
		}
		else if( r == 15 )
		{
			if( sz < 4ull )
			{
				common->Warning( "LoadBinary '%s': invalid SPEC size %llu", baasFileName.c_str(), ( unsigned long long )sz );
				return false;
			}
		}
		else if( sz != expectedFixedSizes[r] )
		{
			common->Warning( "LoadBinary '%s': section %.4s size mismatch (%llu != %llu)",
							 baasFileName.c_str(), reqNames[r], ( unsigned long long )sz, ( unsigned long long )expectedFixedSizes[r] );
			return false;
		}
		secRole[idx] = ( int )r;
	}

	static const char propFourCC[4] = { 'P', 'R', 'O', 'P' };
	const int propSecIdx = FindSectionIndex( dirEntries, hdr.numSections, propFourCC );
	if( propSecIdx >= 0 )
	{
		if( dirEntries[propSecIdx].size < sizeof( baasPropSectionHeader_t ) )
		{
			common->Warning( "LoadBinary '%s': PROP section too small (%llu bytes)",
							 baasFileName.c_str(), ( unsigned long long )dirEntries[propSecIdx].size );
			return false;
		}
		secRole[propSecIdx] = 16;
	}

	idStr canonical = baasFileName;
	canonical.IStripTrailingOnce( ".tmp" );
	canonical.IStripTrailingOnce( ".baas" );
	name = canonical;
	crc = hdr.geometryCRC;
	fileTime = fp->Timestamp();

	common->Printf( "[Load AAS]\n" );
	common->Printf( "loading %s\n", baasFileName.c_str() );

	Clear();
	if( census )
	{
		g_aasLoadCensus = {};
	}

	idList<byte, TAG_AAS> scratch;
	scratch.SetNum( BAAS_IO_CHUNK_BYTES );

	auto failClean = [&]() -> bool
	{
		Clear();
		name.Empty();
		settings = idAASSettings();
		crc = 0;
		fileTime = 0;
		loadedPath.Empty();
		loadedBinary = false;
		return false;
	};

	uint64 curFilePos = hdr.sectionDirOffset + dirBytes;
	for( uint32 k = 0; k < hdr.numSections; k++ )
	{
		const uint32 secIdx = readOrder[k];
		const baasSectionDirEntry_t& entry = dirEntries[secIdx];
		if( entry.offset > curFilePos && entry.offset - curFilePos <= ( uint64 )scratch.Num() )
		{
			if( !ReadAllBytes( fp, scratch.Ptr(), entry.offset - curFilePos ) )
			{
				common->Warning( "LoadBinary '%s': read failed skipping gap to %.4s", baasFileName.c_str(), entry.fourCC );
				return failClean();
			}
		}
		else if( curFilePos != entry.offset )
		{
			if( fp->Seek( ( long )entry.offset, FS_SEEK_SET ) != 0 )
			{
				common->Warning( "LoadBinary '%s': seek failed to section %.4s", baasFileName.c_str(), entry.fourCC );
				return failClean();
			}
		}

		const int role = secRole[secIdx];
		const uint64 sz = entry.size;
		uint32 actualCRC = 0;

		if( role == 0 ) // SETT
		{
			idList<byte, TAG_AAS> buf;
			buf.SetNum( ( int )sz );
			if( !ReadAllBytes( fp, buf.Ptr(), sz ) )
			{
				common->Warning( "LoadBinary '%s': read failed on SETT", baasFileName.c_str() );
				return failClean();
			}
			actualCRC = CRC32_BlockChecksum( buf.Ptr(), ( int )sz );
			if( actualCRC != entry.crc32 ||
					!DeserializeSettingsBinary( buf.Ptr(), buf.Num(), settings ) ||
					settings.ComputeHash32() != hdr.settingsHash32 )
			{
				common->Warning( "LoadBinary '%s': invalid SETT payload or hash mismatch", baasFileName.c_str() );
				return failClean();
			}
		}
		else if( role == 5 ) // FACE
		{
			faces.SetNum( ( int )hdr.numFaces );
			unsigned int crcAcc = 0;
			CRC32_InitChecksum( crcAcc );
			for( int base = 0; base < faces.Num(); )
			{
				const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskFace_t );
				const int rows = Min( faces.Num() - base, maxRows );
				const uint64 chunkBytes = ( uint64 )rows * sizeof( baasDiskFace_t );
				if( !ReadAllBytes( fp, scratch.Ptr(), chunkBytes ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, scratch.Ptr(), ( int )chunkBytes );
				const baasDiskFace_t* src = ( const baasDiskFace_t* )scratch.Ptr();
				for( int i = 0; i < rows; i++ )
				{
					if( src[i].pad0 != 0 )
					{
						common->Warning( "LoadBinary '%s': nonzero FACE pad0 at face %d", baasFileName.c_str(), base + i );
						return failClean();
					}
					UnpackDiskFace( src[i], faces[base + i] );
				}
				base += rows;
			}
			CRC32_FinishChecksum( crcAcc );
			actualCRC = crcAcc;
			if( actualCRC != entry.crc32 )
			{
				common->Warning( "LoadBinary '%s': FACE CRC mismatch", baasFileName.c_str() );
				return failClean();
			}
		}
		else if( role == 7 ) // AREA
		{
			areas.SetNum( ( int )hdr.numAreas );
			for( int i = 0; i < areas.Num(); i++ )
			{
				areas[i].legacyReach = NULL;
				areas[i].legacyRevReach = NULL;
			}
			unsigned int crcAcc = 0;
			CRC32_InitChecksum( crcAcc );
			for( int base = 0; base < areas.Num(); )
			{
				const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskArea_t );
				const int rows = Min( areas.Num() - base, maxRows );
				const uint64 chunkBytes = ( uint64 )rows * sizeof( baasDiskArea_t );
				if( !ReadAllBytes( fp, scratch.Ptr(), chunkBytes ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, scratch.Ptr(), ( int )chunkBytes );
				const baasDiskArea_t* src = ( const baasDiskArea_t* )scratch.Ptr();
				for( int i = 0; i < rows; i++ )
				{
					UnpackDiskArea( src[i], areas[base + i] );
					areas[base + i].travelFlags = AreaContentsTravelFlags( base + i );
				}
				base += rows;
			}
			CRC32_FinishChecksum( crcAcc );
			actualCRC = crcAcc;
			if( actualCRC != entry.crc32 )
			{
				common->Warning( "LoadBinary '%s': AREA CRC mismatch", baasFileName.c_str() );
				return failClean();
			}
		}
		else if( role == 9 ) // PORT
		{
			portals.SetNum( ( int )hdr.numPortals );
			unsigned int crcAcc = 0;
			CRC32_InitChecksum( crcAcc );
			for( int base = 0; base < portals.Num(); )
			{
				const int maxRows = BAAS_IO_CHUNK_BYTES / ( int )sizeof( baasDiskPortal_t );
				const int rows = Min( portals.Num() - base, maxRows );
				const uint64 chunkBytes = ( uint64 )rows * sizeof( baasDiskPortal_t );
				if( !ReadAllBytes( fp, scratch.Ptr(), chunkBytes ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, scratch.Ptr(), ( int )chunkBytes );
				const baasDiskPortal_t* src = ( const baasDiskPortal_t* )scratch.Ptr();
				for( int i = 0; i < rows; i++ )
				{
					UnpackDiskPortal( src[i], portals[base + i] );
				}
				base += rows;
			}
			CRC32_FinishChecksum( crcAcc );
			actualCRC = crcAcc;
			if( actualCRC != entry.crc32 )
			{
				common->Warning( "LoadBinary '%s': PORT CRC mismatch", baasFileName.c_str() );
				return failClean();
			}
		}
		else if( role == 15 ) // SPEC
		{
			idList<byte, TAG_AAS> buf;
			buf.SetNum( ( int )sz );
			if( !ReadAllBytes( fp, buf.Ptr(), sz ) )
			{
				common->Warning( "LoadBinary '%s': read failed on SPEC", baasFileName.c_str() );
				return failClean();
			}
			actualCRC = CRC32_BlockChecksum( buf.Ptr(), ( int )sz );
			if( actualCRC != entry.crc32 ||
					!DeserializeSpecialBinary( buf.Ptr(), buf.Num(), hdr.numSpecialReach, hdr.numReach, specialReaches ) )
			{
				common->Warning( "LoadBinary '%s': invalid SPEC payload", baasFileName.c_str() );
				return failClean();
			}
		}
		else if( role == 16 ) // PROP (WP-AD8)
		{
			baasPropSectionHeader_t hdrProp;
			if( !ReadAllBytes( fp, &hdrProp, sizeof( hdrProp ) ) )
			{
				common->Warning( "LoadBinary '%s': read failed on PROP header", baasFileName.c_str() );
				return failClean();
			}
			if( hdrProp.version != BAAS_PROP_VERSION ||
					hdrProp.numProps > ( uint32 )( INT_MAX / 2 ) ||
					hdrProp.numHullVerts > ( uint32 )( INT_MAX / ( int )sizeof( idVec2 ) ) ||
					hdrProp.numAreaPropIds > ( uint32 )( INT_MAX / ( int )sizeof( uint32 ) ) )
			{
				common->Warning( "LoadBinary '%s': invalid PROP header (version=%u props=%u verts=%u ids=%u)",
								 baasFileName.c_str(), hdrProp.version, hdrProp.numProps, hdrProp.numHullVerts, hdrProp.numAreaPropIds );
				return failClean();
			}
			const uint64 propRecordsBytes = ( uint64 )hdrProp.numProps * ( uint64 )sizeof( baasPropRecord_t );
			const uint64 propHullBytes = ( uint64 )hdrProp.numHullVerts * ( uint64 )sizeof( idVec2 );
			const uint64 propOffsetBytes = ( ( uint64 )hdr.numAreas + 1ull ) * ( uint64 )sizeof( uint32 );
			const uint64 propIdsBytes = ( uint64 )hdrProp.numAreaPropIds * ( uint64 )sizeof( uint32 );
			const uint64 expectedPropBytes = ( uint64 )sizeof( baasPropSectionHeader_t ) + propRecordsBytes + propHullBytes + propOffsetBytes + propIdsBytes;
			if( expectedPropBytes != sz )
			{
				common->Warning( "LoadBinary '%s': PROP section size mismatch (%llu != %llu)",
								 baasFileName.c_str(), ( unsigned long long )sz, ( unsigned long long )expectedPropBytes );
				return failClean();
			}

			propRecords.SetNum( ( int )hdrProp.numProps );
			propHullVerts.SetNum( ( int )hdrProp.numHullVerts );
			areaPropOffset.SetNum( ( int )hdr.numAreas + 1 );
			areaPropIds.SetNum( ( int )hdrProp.numAreaPropIds );

			unsigned int crcAcc = 0;
			CRC32_InitChecksum( crcAcc );
			CRC32_UpdateChecksum( crcAcc, &hdrProp, ( int )sizeof( hdrProp ) );
			if( propRecordsBytes > 0 )
			{
				if( !ReadAllBytes( fp, propRecords.Ptr(), propRecordsBytes ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, propRecords.Ptr(), ( int )propRecordsBytes );
			}
			if( propHullBytes > 0 )
			{
				if( !ReadAllBytes( fp, propHullVerts.Ptr(), propHullBytes ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, propHullVerts.Ptr(), ( int )propHullBytes );
			}
			if( propOffsetBytes > 0 )
			{
				if( !ReadAllBytes( fp, areaPropOffset.Ptr(), propOffsetBytes ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, areaPropOffset.Ptr(), ( int )propOffsetBytes );
			}
			if( propIdsBytes > 0 )
			{
				if( !ReadAllBytes( fp, areaPropIds.Ptr(), propIdsBytes ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, areaPropIds.Ptr(), ( int )propIdsBytes );
			}
			CRC32_FinishChecksum( crcAcc );
			if( crcAcc != entry.crc32 )
			{
				common->Warning( "LoadBinary '%s': PROP CRC mismatch", baasFileName.c_str() );
				return failClean();
			}

			for( uint32 v = 0; v < hdrProp.numHullVerts; v++ )
			{
				if( !IsValidBinaryFloat( propHullVerts[( int )v].x ) || !IsValidBinaryFloat( propHullVerts[( int )v].y ) )
				{
					common->Warning( "LoadBinary '%s': PROP hull vertex %u has non-finite float", baasFileName.c_str(), v );
					return failClean();
				}
			}
			for( uint32 p = 0; p < hdrProp.numProps; p++ )
			{
				const baasPropRecord_t& rec = propRecords[( int )p];
				if( rec.reserved != 0u ||
						rec.mapEntityIndex < 1 || rec.mapEntityIndex >= INT_MAX ||
						( rec.flags & ~( BAAS_PROP_FLAG_SOLID | BAAS_PROP_FLAG_FORCE_OBSTACLE ) ) != 0u ||
						!IsValidBinaryFloat( rec.boundsMin.x ) || !IsValidBinaryFloat( rec.boundsMin.y ) ||
						!IsValidBinaryFloat( rec.boundsMax.x ) || !IsValidBinaryFloat( rec.boundsMax.y ) ||
						!IsValidBinaryFloat( rec.minZ ) || !IsValidBinaryFloat( rec.maxZ ) ||
						rec.boundsMin.x > rec.boundsMax.x || rec.boundsMin.y > rec.boundsMax.y || rec.minZ > rec.maxZ ||
						rec.numHullVerts < 3 || rec.numHullVerts > BAAS_PROP_MAX_HULL_VERTS ||
						( uint64 )rec.firstHullVert + ( uint64 )rec.numHullVerts > ( uint64 )hdrProp.numHullVerts ||
						!AAS_IsStrictlyConvexCCWHull2D( &propHullVerts[( int )rec.firstHullVert], ( int )rec.numHullVerts ) )
				{
					common->Warning( "LoadBinary '%s': PROP record %u invalid", baasFileName.c_str(), p );
					return failClean();
				}
			}
			if( areaPropOffset[0] != 0u || areaPropOffset[( int )hdr.numAreas] != hdrProp.numAreaPropIds )
			{
				common->Warning( "LoadBinary '%s': PROP areaPropOffset sentinel mismatch", baasFileName.c_str() );
				return failClean();
			}
			for( uint32 a = 0; a < hdr.numAreas; a++ )
			{
				if( areaPropOffset[( int )a] > areaPropOffset[( int )a + 1] )
				{
					common->Warning( "LoadBinary '%s': PROP areaPropOffset not monotonic at area %u", baasFileName.c_str(), a );
					return failClean();
				}
			}
			for( uint32 k = 0; k < hdrProp.numAreaPropIds; k++ )
			{
				if( areaPropIds[( int )k] >= hdrProp.numProps )
				{
					common->Warning( "LoadBinary '%s': PROP areaPropIds[%u] = %u out of range", baasFileName.c_str(), k, areaPropIds[( int )k] );
					return failClean();
				}
			}
			if( hdrProp.numProps == 0 )
			{
				areaPropOffset.Clear();
			}
		}
		else if( role >= 0 )
		{
			void* dst = NULL;
			switch( role )
			{
				case 1:
					planeList.SetNum( ( int )hdr.numPlanes );
					dst = planeList.Ptr();
					break;
				case 2:
					vertices.SetNum( ( int )hdr.numVertices );
					dst = vertices.Ptr();
					break;
				case 3:
					edges.SetNum( ( int )hdr.numEdges );
					dst = edges.Ptr();
					break;
				case 4:
					edgeIndex.SetNum( ( int )hdr.numEdgeIndex );
					dst = edgeIndex.Ptr();
					break;
				case 6:
					faceIndex.SetNum( ( int )hdr.numFaceIndex );
					dst = faceIndex.Ptr();
					break;
				case 8:
					nodes.SetNum( ( int )hdr.numNodes );
					dst = nodes.Ptr();
					break;
				case 10:
					portalIndex.SetNum( ( int )hdr.numPortalIndex );
					dst = portalIndex.Ptr();
					break;
				case 11:
					clusters.SetNum( ( int )hdr.numClusters );
					dst = clusters.Ptr();
					break;
				case 12:
					areaReachOffset.SetNum( ( int )hdr.numAreas + 1 );
					dst = areaReachOffset.Ptr();
					break;
				case 13:
					reachHot.SetNum( ( int )hdr.numReach );
					dst = reachHot.Ptr();
					break;
				case 14:
					reachCold.SetNum( ( int )hdr.numReach );
					dst = reachCold.Ptr();
					break;
			}
			if( sz > 0 && !ReadAllBytes( fp, dst, sz ) )
			{
				common->Warning( "LoadBinary '%s': read failed on %.4s", baasFileName.c_str(), entry.fourCC );
				return failClean();
			}
			actualCRC = CRC32_BlockChecksum( dst, ( int )sz );
			if( actualCRC != entry.crc32 )
			{
				common->Warning( "LoadBinary '%s': %.4s CRC mismatch", baasFileName.c_str(), entry.fourCC );
				return failClean();
			}
		}
		else
		{
			// Unknown trailing section (e.g. future extension): verify CRC32
			unsigned int crcAcc = 0;
			CRC32_InitChecksum( crcAcc );
			uint64 rem = sz;
			while( rem > 0 )
			{
				const int chunk = ( rem > ( uint64 )BAAS_IO_CHUNK_BYTES ) ? BAAS_IO_CHUNK_BYTES : ( int )rem;
				if( !ReadAllBytes( fp, scratch.Ptr(), ( uint64 )chunk ) )
				{
					return failClean();
				}
				CRC32_UpdateChecksum( crcAcc, scratch.Ptr(), chunk );
				rem -= ( uint64 )chunk;
			}
			CRC32_FinishChecksum( crcAcc );
			if( crcAcc != entry.crc32 )
			{
				common->Warning( "LoadBinary '%s': extension section %.4s CRC mismatch", baasFileName.c_str(), entry.fourCC );
				return failClean();
			}
		}

		curFilePos = entry.offset + sz;
	}

	// Full structural index bounds validation
	if( ( areas.Num() > 1 && nodes.Num() < 2 ) ||
			( ( faces.Num() > 1 || nodes.Num() > 1 ) && planeList.Num() < 2 ) )
	{
		common->Warning( "LoadBinary '%s': missing BSP tree nodes or planes", baasFileName.c_str() );
		return failClean();
	}
	if( areas.Num() > 1 && clusters.Num() == 0 )
	{
		common->Warning( "LoadBinary '%s': missing cluster table", baasFileName.c_str() );
		return failClean();
	}

	if( vertices.Num() == 0 && ( edgeIndex.Num() > 0 || reachHot.Num() > 0 ) )
	{
		common->Warning( "LoadBinary '%s': non-empty edgeIndex/reach with 0 vertices", baasFileName.c_str() );
		return failClean();
	}
	if( edges.Num() == 0 && ( edgeIndex.Num() > 0 || reachHot.Num() > 0 ) )
	{
		common->Warning( "LoadBinary '%s': non-empty edgeIndex/reach with 0 edges", baasFileName.c_str() );
		return failClean();
	}

	for( int e = 0; e < edges.Num(); e++ )
	{
		if( e == 0 && vertices.Num() == 0 && edges[0].vertexNum[0] == 0 && edges[0].vertexNum[1] == 0 )
		{
			continue;
		}
		if( edges[e].vertexNum[0] < 0 || edges[e].vertexNum[0] >= vertices.Num() ||
				edges[e].vertexNum[1] < 0 || edges[e].vertexNum[1] >= vertices.Num() )
		{
			common->Warning( "LoadBinary '%s': edge %d vertex index out of range", baasFileName.c_str(), e );
			return failClean();
		}
	}

	for( int i = 0; i < edgeIndex.Num(); i++ )
	{
		if( edgeIndex[i] <= -edges.Num() || edgeIndex[i] >= edges.Num() )
		{
			common->Warning( "LoadBinary '%s': edgeIndex[%d] = %d out of range", baasFileName.c_str(), i, edgeIndex[i] );
			return failClean();
		}
	}

	for( int f = 0; f < faces.Num(); f++ )
	{
		const aasFace_t& face = faces[f];
		if( f == 0 )
		{
			if( planeList.Num() > 0 && ( face.planeNum < 0 || face.planeNum >= planeList.Num() ) )
			{
				common->Warning( "LoadBinary '%s': dummy face planeNum out of range", baasFileName.c_str() );
				return failClean();
			}
		}
		else
		{
			if( face.planeNum < 0 || face.planeNum >= planeList.Num() || ( face.planeNum ^ 1 ) >= planeList.Num() )
			{
				common->Warning( "LoadBinary '%s': face %d planeNum %d out of range", baasFileName.c_str(), f, face.planeNum );
				return failClean();
			}
		}
		if( face.firstEdge < 0 || face.numEdges < 0 ||
				( uint64 )face.firstEdge + ( uint64 )face.numEdges > ( uint64 )edgeIndex.Num() )
		{
			common->Warning( "LoadBinary '%s': face %d edge slice out of range", baasFileName.c_str(), f );
			return failClean();
		}
		if( areas.Num() == 0 )
		{
			if( face.areas[0] != 0 || face.areas[1] != 0 )
			{
				return failClean();
			}
		}
		else if( face.areas[0] < 0 || face.areas[0] >= areas.Num() ||
				 face.areas[1] < 0 || face.areas[1] >= areas.Num() )
		{
			common->Warning( "LoadBinary '%s': face %d area index out of range", baasFileName.c_str(), f );
			return failClean();
		}
	}

	for( int i = 0; i < faceIndex.Num(); i++ )
	{
		if( faceIndex[i] <= -faces.Num() || faceIndex[i] >= faces.Num() )
		{
			common->Warning( "LoadBinary '%s': faceIndex[%d] = %d out of range", baasFileName.c_str(), i, faceIndex[i] );
			return failClean();
		}
	}

	uint64 sumClusterReachable = 0;
	for( int c = 0; c < clusters.Num(); c++ )
	{
		const aasCluster_t& cl = clusters[c];
		if( cl.numAreas < 0 || cl.numReachableAreas < 0 || cl.numReachableAreas > cl.numAreas ||
				cl.numAreas > areas.Num() || cl.numReachableAreas > areas.Num() ||
				cl.firstPortal < 0 || cl.numPortals < 0 ||
				( uint64 )cl.firstPortal + ( uint64 )cl.numPortals > ( uint64 )portalIndex.Num() )
		{
			common->Warning( "LoadBinary '%s': cluster %d bounds invalid", baasFileName.c_str(), c );
			return failClean();
		}
		if( c == 0 && ( cl.numReachableAreas != 0 || cl.numPortals != 0 ) )
		{
			common->Warning( "LoadBinary '%s': dummy cluster 0 must have zero reachable areas and portals", baasFileName.c_str() );
			return failClean();
		}
		sumClusterReachable += ( uint64 )cl.numReachableAreas;
	}
	if( sumClusterReachable > ( uint64 )areas.Num() + 2ull * ( uint64 )portals.Num() ||
			sumClusterReachable > ( uint64 )INT_MAX ||
			( uint64 )clusters.Num() * ( uint64 )sizeof( void* ) + sumClusterReachable * ( uint64 )sizeof( void* ) > ( uint64 )INT_MAX )
	{
		common->Warning( "LoadBinary '%s': cluster reachable area total %llu overflows cache index",
						 baasFileName.c_str(), ( unsigned long long )sumClusterReachable );
		return failClean();
	}

	for( int i = 0; i < portalIndex.Num(); i++ )
	{
		if( portalIndex[i] < 0 || portalIndex[i] >= portals.Num() )
		{
			common->Warning( "LoadBinary '%s': portalIndex[%d] out of range", baasFileName.c_str(), i );
			return failClean();
		}
	}

	for( int p = 0; p < portals.Num(); p++ )
	{
		const aasPortal_t& pt = portals[p];
		if( ( areas.Num() == 0 && pt.areaNum != 0 ) ||
				( areas.Num() > 0 && ( pt.areaNum < 0 || pt.areaNum >= areas.Num() ) ) ||
				( clusters.Num() == 0 && ( pt.clusters[0] != 0 || pt.clusters[1] != 0 ) ) ||
				( clusters.Num() > 0 && ( pt.clusters[0] < 0 || pt.clusters[0] >= clusters.Num() ||
										 pt.clusters[1] < 0 || pt.clusters[1] >= clusters.Num() ) ) )
		{
			common->Warning( "LoadBinary '%s': portal %d index out of range", baasFileName.c_str(), p );
			return failClean();
		}
		if( p > 0 && ( pt.areaNum <= 0 || areas[pt.areaNum].cluster != -p ||
					   ( clusters.Num() > 0 && ( pt.clusters[0] == 0 || pt.clusters[1] == 0 ) ) ) )
		{
			common->Warning( "LoadBinary '%s': portal %d backlink or cluster invalid", baasFileName.c_str(), p );
			return failClean();
		}
		for( int s = 0; s < 2; s++ )
		{
			const int clIdx = pt.clusters[s];
			if( clIdx == 0 )
			{
				if( pt.clusterAreaNum[s] != 0 )
				{
					common->Warning( "LoadBinary '%s': portal %d clusterAreaNum[%d] nonzero for cluster 0", baasFileName.c_str(), p, s );
					return failClean();
				}
			}
			else if( pt.clusterAreaNum[s] < 0 || pt.clusterAreaNum[s] >= clusters[clIdx].numReachableAreas )
			{
				common->Warning( "LoadBinary '%s': portal %d clusterAreaNum[%d] out of range", baasFileName.c_str(), p, s );
				return failClean();
			}
		}
	}

	for( int a = 0; a < areas.Num(); a++ )
	{
		const aasArea_t& area = areas[a];
		if( area.firstFace < 0 || area.numFaces < 0 ||
				( uint64 )area.firstFace + ( uint64 )area.numFaces > ( uint64 )faceIndex.Num() )
		{
			common->Warning( "LoadBinary '%s': area %d face slice out of range", baasFileName.c_str(), a );
			return failClean();
		}
		if( area.cluster >= clusters.Num() ||
				( area.cluster == INT_MIN ) ||
				( area.cluster < 0 && -area.cluster >= portals.Num() ) ||
				( a > 0 && area.cluster == 0 && portals.Num() == 0 ) )
		{
			common->Warning( "LoadBinary '%s': area %d cluster %d out of range", baasFileName.c_str(), a, area.cluster );
			return failClean();
		}
		if( a > 0 && area.cluster > 0 )
		{
			const int clusterLim = ( ( area.flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) != 0 )
									   ? clusters[area.cluster].numReachableAreas
									   : clusters[area.cluster].numAreas;
			if( area.clusterAreaNum < 0 || area.clusterAreaNum >= clusterLim )
			{
				common->Warning( "LoadBinary '%s': area %d clusterAreaNum %d out of range", baasFileName.c_str(), a, area.clusterAreaNum );
				return failClean();
			}
		}
	}

	for( int n = 1; n < nodes.Num(); n++ )
	{
		if( nodes[n].planeNum < 0 || nodes[n].planeNum >= planeList.Num() || ( nodes[n].planeNum ^ 1 ) >= planeList.Num() )
		{
			common->Warning( "LoadBinary '%s': node %d planeNum %d out of range", baasFileName.c_str(), n, nodes[n].planeNum );
			return failClean();
		}
	}

	int verifiedDepth = 0;
	if( !ComputeSafeTreeDepth( nodes, areas.Num(), verifiedDepth ) )
	{
		common->Warning( "LoadBinary '%s': node tree invalid or depth %d exceeds %d", baasFileName.c_str(), verifiedDepth, MAX_AAS_TREE_DEPTH );
		return failClean();
	}

	if( areaReachOffset.Num() != areas.Num() + 1 ||
			areaReachOffset[0] != 0u ||
			areaReachOffset[areas.Num()] != ( uint32 )reachHot.Num() )
	{
		common->Warning( "LoadBinary '%s': areaReachOffset bounds invalid", baasFileName.c_str() );
		return failClean();
	}

	int specialSeen = 0;
	for( int a = 0; a < areas.Num(); a++ )
	{
		const uint32 begin = areaReachOffset[a];
		const uint32 end = areaReachOffset[a + 1];
		if( begin > end || end > ( uint32 )reachHot.Num() || ( end - begin ) > 0xFFFFu )
		{
			common->Warning( "LoadBinary '%s': area %d reach offset range invalid", baasFileName.c_str(), a );
			return failClean();
		}
		for( uint32 r = begin; r < end; r++ )
		{
			const aasReachHot_t& hot = reachHot[( int )r];
			const aasReachCold_t& cold = reachCold[( int )r];
			if( hot.fromAreaNum != a ||
					hot.toAreaNum < 0 || hot.toAreaNum >= areas.Num() ||
					hot.number != ( uint16 )( r - begin ) ||
					( edges.Num() == 0 && cold.edgeNum != 0 ) ||
					( edges.Num() > 0 && ( cold.edgeNum <= -edges.Num() || cold.edgeNum >= edges.Num() ) ) )
			{
				common->Warning( "LoadBinary '%s': reach %u index/field out of range", baasFileName.c_str(), r );
				return failClean();
			}
			if( hot.travelType == TFL_SPECIAL )
			{
				if( specialSeen >= specialReaches.Num() || specialReaches[specialSeen].reachId != r )
				{
					common->Warning( "LoadBinary '%s': missing/misordered special dict for reach %u", baasFileName.c_str(), r );
					return failClean();
				}
				specialSeen++;
			}
		}
	}
	if( specialSeen != specialReaches.Num() )
	{
		common->Warning( "LoadBinary '%s': unused special dict entries (%d != %d)",
						 baasFileName.c_str(), specialSeen, specialReaches.Num() );
		return failClean();
	}

	BuildReverseReachCSR();
	flatReachBuilt = true;
	reachesNormalized = true;

	const bool useFlat = aas_flatReach.GetBool();
	const bool verifyFlat = useFlat && AAS_FlatReachVerifyEnabled();
	if( !useFlat || verifyFlat )
	{
		for( int a = 0; a < areas.Num(); a++ )
		{
			const uint32 begin = areaReachOffset[a];
			const uint32 end = areaReachOffset[a + 1];
			const uint32 num = end - begin;
			for( uint32 k = num; k > 0; k-- )
			{
				const uint32 r = begin + k - 1;
				const aasReachHot_t& hot = reachHot[( int )r];
				const aasReachCold_t& cold = reachCold[( int )r];
				idReachability* newReach = NULL;
				if( ( hot.travelType & TFL_SPECIAL ) != 0 )
				{
					idReachability_Special* sp = new( TAG_AAS ) idReachability_Special();
					if( hot.travelType == TFL_SPECIAL )
					{
						const idDict* d = GetReachSpecialDict( r );
						if( d != NULL )
						{
							sp->dict = *d;
						}
					}
					newReach = sp;
				}
				else
				{
					newReach = new( TAG_AAS ) idReachability();
				}
				newReach->travelType = hot.travelType;
				newReach->toAreaNum = hot.toAreaNum;
				newReach->fromAreaNum = a;
				newReach->start = cold.start;
				newReach->end = cold.end;
				newReach->edgeNum = cold.edgeNum;
				newReach->travelTime = hot.travelTime;
				newReach->number = hot.number;
				newReach->disableCount = 0;
				newReach->areaTravelTimes = NULL;
				newReach->rev_next = NULL;
				newReach->next = areas[a].legacyReach;
				areas[a].legacyReach = newReach;
			}
		}
		const uint64 savedLinkUs = g_aasLoadCensus.linkRevReachUs;
		LinkReversedReachability();
		if( useFlat )
		{
			g_aasLoadCensus.linkRevReachUs = savedLinkUs;
		}
		legacyReachBuilt = true;
#if !defined( ID_RETAIL )
		if( verifyFlat )
		{
			VerifyFlatReachAgainstLegacy();
		}
#endif
		if( !useFlat )
		{
			ClearFlatReachabilities();
		}
	}

	const bool hasPrebaked = ( hdr.flags & BAAS_FLAG_CENTERS_BOUNDS ) != 0;
	const bool fileF5 = ( hdr.flags & BAAS_FLAG_RUNTIME_FIXES_F5 ) != 0;
	const bool recomputeAreas = ( !hasPrebaked || fileF5 != aas_runtimeFixes.GetBool() );
	if( recomputeAreas )
	{
		FinishAreas();
	}

	crc = hdr.geometryCRC;
	loadedPath = baasFileName;
	loadedBinary = true;
	bakedRuntimeFixes = recomputeAreas ? aas_runtimeFixes.GetBool() : fileF5;
	contentHash64 = hdr.contentHash64;
	sectionsCRC32 = hdr.sectionsCRC32;
	propBakeCRC = hdr.propBakeCRC;

	const uint64 computed = ComputeContentHash64();
	if( computed != hdr.contentHash64 )
	{
		common->Warning( "LoadBinary '%s': contentHash64 mismatch (header=0x%016llx computed=0x%016llx)",
						 baasFileName.c_str(), ( unsigned long long )hdr.contentHash64, ( unsigned long long )computed );
		return failClean();
	}

	common->UpdateLevelLoadPacifier();
	common->Printf( "done.\n" );

	if( census )
	{
		g_aasLoadCensus.numReach = ( uint64 )hdr.numReach;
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
		common->Printf( "aasLoadCensus [load-baas]: %s parseTotalUs=%llu linkRevReachUs=%llu finishAreasUs=%llu numAreas=%llu numReach=%llu reachHeapBytesEst=%llu (%.2f MB)\n",
						baasFileName.c_str(),
						( unsigned long long )g_aasLoadCensus.parseTotalUs,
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
idAASFileLocal::CompareFiles
================
*/
bool idAASFileLocal::CompareFiles( const idAASFileLocal& a, const idAASFileLocal& b, idStr& outDiff, bool comparePropSection )
{
	if( a.crc != b.crc )
	{
		outDiff.Format( "crc 0x%08x != 0x%08x", a.crc, b.crc );
		return false;
	}
	const uint64 hashA = a.ComputeContentHash64();
	const uint64 hashB = b.ComputeContentHash64();
	if( hashA != hashB )
	{
		outDiff.Format( "contentHash64 0x%016llx != 0x%016llx", ( unsigned long long )hashA, ( unsigned long long )hashB );
		return false;
	}

	// Settings
	if( a.settings.numBoundingBoxes != b.settings.numBoundingBoxes )
	{
		outDiff.Format( "settings.numBoundingBoxes %d != %d", a.settings.numBoundingBoxes, b.settings.numBoundingBoxes );
		return false;
	}
	for( int i = 0; i < a.settings.numBoundingBoxes; i++ )
	{
		if( !Vec3BitEqual( a.settings.boundingBoxes[i][0], b.settings.boundingBoxes[i][0] ) ||
				!Vec3BitEqual( a.settings.boundingBoxes[i][1], b.settings.boundingBoxes[i][1] ) )
		{
			outDiff.Format( "settings.boundingBoxes[%d] mismatch", i );
			return false;
		}
	}
	if( a.settings.usePatches != b.settings.usePatches ||
			a.settings.writeBrushMap != b.settings.writeBrushMap ||
			a.settings.playerFlood != b.settings.playerFlood ||
			a.settings.allowSwimReachabilities != b.settings.allowSwimReachabilities ||
			a.settings.allowFlyReachabilities != b.settings.allowFlyReachabilities ||
			a.settings.fileExtension.Cmp( b.settings.fileExtension.c_str() ) != 0 ||
			!Vec3BitEqual( a.settings.gravity, b.settings.gravity ) ||
			!Vec3BitEqual( a.settings.gravityDir, b.settings.gravityDir ) ||
			!Vec3BitEqual( a.settings.invGravityDir, b.settings.invGravityDir ) ||
			!FloatBitEqual( a.settings.gravityValue, b.settings.gravityValue ) ||
			!FloatBitEqual( a.settings.maxStepHeight, b.settings.maxStepHeight ) ||
			!FloatBitEqual( a.settings.maxBarrierHeight, b.settings.maxBarrierHeight ) ||
			!FloatBitEqual( a.settings.maxWaterJumpHeight, b.settings.maxWaterJumpHeight ) ||
			!FloatBitEqual( a.settings.maxFallHeight, b.settings.maxFallHeight ) ||
			!FloatBitEqual( a.settings.minFloorCos, b.settings.minFloorCos ) ||
			a.settings.tt_barrierJump != b.settings.tt_barrierJump ||
			a.settings.tt_startCrouching != b.settings.tt_startCrouching ||
			a.settings.tt_waterJump != b.settings.tt_waterJump ||
			a.settings.tt_startWalkOffLedge != b.settings.tt_startWalkOffLedge )
	{
		outDiff = "settings mismatch";
		return false;
	}

	if( a.planeList.Num() != b.planeList.Num() )
	{
		outDiff.Format( "planeList count %d != %d", a.planeList.Num(), b.planeList.Num() );
		return false;
	}
	for( int i = 0; i < a.planeList.Num(); i++ )
	{
		if( memcmp( &a.planeList[i], &b.planeList[i], sizeof( idPlane ) ) != 0 )
		{
			outDiff.Format( "planeList[%d] mismatch", i );
			return false;
		}
	}

	if( a.vertices.Num() != b.vertices.Num() )
	{
		outDiff.Format( "vertices count %d != %d", a.vertices.Num(), b.vertices.Num() );
		return false;
	}
	for( int i = 0; i < a.vertices.Num(); i++ )
	{
		if( !Vec3BitEqual( a.vertices[i], b.vertices[i] ) )
		{
			outDiff.Format( "vertices[%d] mismatch", i );
			return false;
		}
	}

	if( a.edges.Num() != b.edges.Num() )
	{
		outDiff.Format( "edges count %d != %d", a.edges.Num(), b.edges.Num() );
		return false;
	}
	for( int i = 0; i < a.edges.Num(); i++ )
	{
		if( a.edges[i].vertexNum[0] != b.edges[i].vertexNum[0] || a.edges[i].vertexNum[1] != b.edges[i].vertexNum[1] )
		{
			outDiff.Format( "edges[%d] mismatch", i );
			return false;
		}
	}

	if( a.edgeIndex.Num() != b.edgeIndex.Num() )
	{
		outDiff.Format( "edgeIndex count %d != %d", a.edgeIndex.Num(), b.edgeIndex.Num() );
		return false;
	}
	for( int i = 0; i < a.edgeIndex.Num(); i++ )
	{
		if( a.edgeIndex[i] != b.edgeIndex[i] )
		{
			outDiff.Format( "edgeIndex[%d] %d != %d", i, a.edgeIndex[i], b.edgeIndex[i] );
			return false;
		}
	}

	if( a.faces.Num() != b.faces.Num() )
	{
		outDiff.Format( "faces count %d != %d", a.faces.Num(), b.faces.Num() );
		return false;
	}
	for( int i = 0; i < a.faces.Num(); i++ )
	{
		if( a.faces[i].planeNum != b.faces[i].planeNum ||
				a.faces[i].flags != b.faces[i].flags ||
				a.faces[i].numEdges != b.faces[i].numEdges ||
				a.faces[i].firstEdge != b.faces[i].firstEdge ||
				a.faces[i].areas[0] != b.faces[i].areas[0] ||
				a.faces[i].areas[1] != b.faces[i].areas[1] )
		{
			outDiff.Format( "faces[%d] mismatch", i );
			return false;
		}
	}

	if( a.faceIndex.Num() != b.faceIndex.Num() )
	{
		outDiff.Format( "faceIndex count %d != %d", a.faceIndex.Num(), b.faceIndex.Num() );
		return false;
	}
	for( int i = 0; i < a.faceIndex.Num(); i++ )
	{
		if( a.faceIndex[i] != b.faceIndex[i] )
		{
			outDiff.Format( "faceIndex[%d] %d != %d", i, a.faceIndex[i], b.faceIndex[i] );
			return false;
		}
	}

	if( a.areas.Num() != b.areas.Num() )
	{
		outDiff.Format( "areas count %d != %d", a.areas.Num(), b.areas.Num() );
		return false;
	}
	for( int i = 0; i < a.areas.Num(); i++ )
	{
		const aasArea_t& aa = a.areas[i];
		const aasArea_t& ab = b.areas[i];
		if( aa.numFaces != ab.numFaces ||
				aa.firstFace != ab.firstFace ||
				aa.flags != ab.flags ||
				aa.contents != ab.contents ||
				aa.cluster != ab.cluster ||
				aa.clusterAreaNum != ab.clusterAreaNum ||
				aa.travelFlags != ab.travelFlags ||
				!Vec3BitEqual( aa.bounds[0], ab.bounds[0] ) ||
				!Vec3BitEqual( aa.bounds[1], ab.bounds[1] ) ||
				!Vec3BitEqual( aa.center, ab.center ) )
		{
			outDiff.Format( "areas[%d] mismatch", i );
			return false;
		}
	}

	if( a.nodes.Num() != b.nodes.Num() )
	{
		outDiff.Format( "nodes count %d != %d", a.nodes.Num(), b.nodes.Num() );
		return false;
	}
	for( int i = 0; i < a.nodes.Num(); i++ )
	{
		if( a.nodes[i].planeNum != b.nodes[i].planeNum ||
				a.nodes[i].children[0] != b.nodes[i].children[0] ||
				a.nodes[i].children[1] != b.nodes[i].children[1] )
		{
			outDiff.Format( "nodes[%d] mismatch", i );
			return false;
		}
	}

	if( a.portals.Num() != b.portals.Num() )
	{
		outDiff.Format( "portals count %d != %d", a.portals.Num(), b.portals.Num() );
		return false;
	}
	for( int i = 0; i < a.portals.Num(); i++ )
	{
		if( a.portals[i].areaNum != b.portals[i].areaNum ||
				a.portals[i].clusters[0] != b.portals[i].clusters[0] ||
				a.portals[i].clusters[1] != b.portals[i].clusters[1] ||
				a.portals[i].clusterAreaNum[0] != b.portals[i].clusterAreaNum[0] ||
				a.portals[i].clusterAreaNum[1] != b.portals[i].clusterAreaNum[1] )
		{
			outDiff.Format( "portals[%d] mismatch", i );
			return false;
		}
	}

	if( a.portalIndex.Num() != b.portalIndex.Num() )
	{
		outDiff.Format( "portalIndex count %d != %d", a.portalIndex.Num(), b.portalIndex.Num() );
		return false;
	}
	for( int i = 0; i < a.portalIndex.Num(); i++ )
	{
		if( a.portalIndex[i] != b.portalIndex[i] )
		{
			outDiff.Format( "portalIndex[%d] %d != %d", i, a.portalIndex[i], b.portalIndex[i] );
			return false;
		}
	}

	if( a.clusters.Num() != b.clusters.Num() )
	{
		outDiff.Format( "clusters count %d != %d", a.clusters.Num(), b.clusters.Num() );
		return false;
	}
	for( int i = 0; i < a.clusters.Num(); i++ )
	{
		if( a.clusters[i].numAreas != b.clusters[i].numAreas ||
				a.clusters[i].numReachableAreas != b.clusters[i].numReachableAreas ||
				a.clusters[i].numPortals != b.clusters[i].numPortals ||
				a.clusters[i].firstPortal != b.clusters[i].firstPortal )
		{
			outDiff.Format( "clusters[%d] mismatch", i );
			return false;
		}
	}

	// Forward reachabilities across both flat and legacy representations
	for( int areaIdx = 0; areaIdx < a.areas.Num(); areaIdx++ )
	{
		uint32 countA = 0, countB = 0;
		const bool flatA = a.HasFlatReach();
		const bool flatB = b.HasFlatReach();
		if( flatA )
		{
			countA = a.areaReachOffset[areaIdx + 1] - a.areaReachOffset[areaIdx];
		}
		else
		{
			for( const idReachability* r = a.areas[areaIdx].legacyReach; r != NULL; r = r->next )
			{
				countA++;
			}
		}
		if( flatB )
		{
			countB = b.areaReachOffset[areaIdx + 1] - b.areaReachOffset[areaIdx];
		}
		else
		{
			for( const idReachability* r = b.areas[areaIdx].legacyReach; r != NULL; r = r->next )
			{
				countB++;
			}
		}
		if( countA != countB )
		{
			outDiff.Format( "area %d reach count %u != %u", areaIdx, countA, countB );
			return false;
		}

		const idReachability* legA = flatA ? NULL : a.areas[areaIdx].legacyReach;
		const idReachability* legB = flatB ? NULL : b.areas[areaIdx].legacyReach;
		for( uint32 ord = 0; ord < countA; ord++ )
		{
			int32 tA, toA, edgeA;
			uint16 ttA;
			idVec3 sA, eA;
			const idDict* dictA = NULL;
			if( flatA )
			{
				const uint32 rid = a.areaReachOffset[areaIdx] + ord;
				tA = a.reachHot[( int )rid].travelType;
				toA = a.reachHot[( int )rid].toAreaNum;
				ttA = a.reachHot[( int )rid].travelTime;
				sA = a.reachCold[( int )rid].start;
				eA = a.reachCold[( int )rid].end;
				edgeA = a.reachCold[( int )rid].edgeNum;
				if( tA == TFL_SPECIAL )
				{
					dictA = a.GetReachSpecialDict( rid );
				}
			}
			else
			{
				tA = legA->travelType;
				toA = legA->toAreaNum;
				ttA = legA->travelTime;
				sA = legA->start;
				eA = legA->end;
				edgeA = legA->edgeNum;
				if( tA == TFL_SPECIAL )
				{
					dictA = &static_cast<const idReachability_Special*>( legA )->dict;
				}
				legA = legA->next;
			}

			int32 tB, toB, edgeB;
			uint16 ttB;
			idVec3 sB, eB;
			const idDict* dictB = NULL;
			if( flatB )
			{
				const uint32 rid = b.areaReachOffset[areaIdx] + ord;
				tB = b.reachHot[( int )rid].travelType;
				toB = b.reachHot[( int )rid].toAreaNum;
				ttB = b.reachHot[( int )rid].travelTime;
				sB = b.reachCold[( int )rid].start;
				eB = b.reachCold[( int )rid].end;
				edgeB = b.reachCold[( int )rid].edgeNum;
				if( tB == TFL_SPECIAL )
				{
					dictB = b.GetReachSpecialDict( rid );
				}
			}
			else
			{
				tB = legB->travelType;
				toB = legB->toAreaNum;
				ttB = legB->travelTime;
				sB = legB->start;
				eB = legB->end;
				edgeB = legB->edgeNum;
				if( tB == TFL_SPECIAL )
				{
					dictB = &static_cast<const idReachability_Special*>( legB )->dict;
				}
				legB = legB->next;
			}

			if( tA != tB || toA != toB || ttA != ttB || edgeA != edgeB ||
					!Vec3BitEqual( sA, sB ) || !Vec3BitEqual( eA, eB ) )
			{
				outDiff.Format( "area %d reach %u field mismatch", areaIdx, ord );
				return false;
			}
			if( tA == TFL_SPECIAL && !DictsEqual( dictA, dictB, outDiff, areaIdx, ord ) )
			{
				return false;
			}
		}
	}

	if( a.HasFlatReach() && b.HasFlatReach() )
	{
		if( a.revReachOffset.Num() != b.revReachOffset.Num() || a.revReachHot.Num() != b.revReachHot.Num() )
		{
			outDiff = "reverse reachability CSR size mismatch";
			return false;
		}
		for( int i = 0; i < a.revReachOffset.Num(); i++ )
		{
			if( a.revReachOffset[i] != b.revReachOffset[i] )
			{
				outDiff.Format( "revReachOffset[%d] %u != %u", i, a.revReachOffset[i], b.revReachOffset[i] );
				return false;
			}
		}
		for( int i = 0; i < a.revReachHot.Num(); i++ )
		{
			const aasRevReachHot_t& ra = a.revReachHot[i];
			const aasRevReachHot_t& rb = b.revReachHot[i];
			if( ra.fromAreaNum != rb.fromAreaNum ||
					ra.travelType != rb.travelType ||
					ra.reachId != rb.reachId ||
					ra.travelTime != rb.travelTime ||
					ra.number != rb.number )
			{
				outDiff.Format( "revReachHot[%d] mismatch", i );
				return false;
			}
		}
	}

	if( comparePropSection )
	{
		if( a.propBakeCRC != b.propBakeCRC )
		{
			outDiff.Format( "propBakeCRC 0x%08x != 0x%08x", a.propBakeCRC, b.propBakeCRC );
			return false;
		}
		if( a.propRecords.Num() != b.propRecords.Num() )
		{
			outDiff.Format( "propRecords count %d != %d", a.propRecords.Num(), b.propRecords.Num() );
			return false;
		}
		for( int i = 0; i < a.propRecords.Num(); i++ )
		{
			const baasPropRecord_t& pa = a.propRecords[i];
			const baasPropRecord_t& pb = b.propRecords[i];
			if( pa.mapEntityIndex != pb.mapEntityIndex ||
					!FloatBitEqual( pa.boundsMin.x, pb.boundsMin.x ) ||
					!FloatBitEqual( pa.boundsMin.y, pb.boundsMin.y ) ||
					!FloatBitEqual( pa.boundsMax.x, pb.boundsMax.x ) ||
					!FloatBitEqual( pa.boundsMax.y, pb.boundsMax.y ) ||
					!FloatBitEqual( pa.minZ, pb.minZ ) ||
					!FloatBitEqual( pa.maxZ, pb.maxZ ) ||
					pa.firstHullVert != pb.firstHullVert ||
					pa.numHullVerts != pb.numHullVerts ||
					pa.flags != pb.flags ||
					pa.reserved != pb.reserved )
			{
				outDiff.Format( "propRecords[%d] mismatch", i );
				return false;
			}
		}
		if( a.propHullVerts.Num() != b.propHullVerts.Num() )
		{
			outDiff.Format( "propHullVerts count %d != %d", a.propHullVerts.Num(), b.propHullVerts.Num() );
			return false;
		}
		for( int i = 0; i < a.propHullVerts.Num(); i++ )
		{
			if( !FloatBitEqual( a.propHullVerts[i].x, b.propHullVerts[i].x ) ||
					!FloatBitEqual( a.propHullVerts[i].y, b.propHullVerts[i].y ) )
			{
				outDiff.Format( "propHullVerts[%d] mismatch", i );
				return false;
			}
		}
		if( a.areaPropOffset.Num() != b.areaPropOffset.Num() )
		{
			outDiff.Format( "areaPropOffset count %d != %d", a.areaPropOffset.Num(), b.areaPropOffset.Num() );
			return false;
		}
		for( int i = 0; i < a.areaPropOffset.Num(); i++ )
		{
			if( a.areaPropOffset[i] != b.areaPropOffset[i] )
			{
				outDiff.Format( "areaPropOffset[%d] %u != %u", i, a.areaPropOffset[i], b.areaPropOffset[i] );
				return false;
			}
		}
		if( a.areaPropIds.Num() != b.areaPropIds.Num() )
		{
			outDiff.Format( "areaPropIds count %d != %d", a.areaPropIds.Num(), b.areaPropIds.Num() );
			return false;
		}
		for( int i = 0; i < a.areaPropIds.Num(); i++ )
		{
			if( a.areaPropIds[i] != b.areaPropIds[i] )
			{
				outDiff.Format( "areaPropIds[%d] %u != %u", i, a.areaPropIds[i], b.areaPropIds[i] );
				return false;
			}
		}
	}

	outDiff.Clear();
	return true;
}

/*
================
idAASFile::ReadBinaryHeader
================
*/
bool idAASFile::ReadBinaryHeader( const char* baasPath, baasHeader_t& outHeader )
{
	if( baasPath == NULL || baasPath[0] == '\0' )
	{
		return false;
	}
	const int layer = fileSystem->GetFileLayer( baasPath );
	idFile* fp = ( layer >= 0 ) ? fileSystem->OpenFileReadFromLayer( baasPath, layer ) : fileSystem->OpenFileRead( baasPath );
	if( fp == NULL )
	{
		return false;
	}
	baasHeader_t hdr;
	const int bytesRead = fp->Read( &hdr, sizeof( hdr ) );
	fileSystem->CloseFile( fp );
	if( bytesRead != ( int )sizeof( hdr ) )
	{
		return false;
	}
	static constexpr uint32 knownFlags = BAAS_FLAG_CENTERS_BOUNDS | BAAS_FLAG_RUNTIME_FIXES_F5 | BAAS_FLAG_HAS_SECTIONS;
	if( memcmp( hdr.magic, BAAS_MAGIC, sizeof( hdr.magic ) ) != 0 ||
			hdr.formatVersion != BAAS_FORMAT_VERSION ||
			( hdr.flags & BAAS_FLAG_HAS_SECTIONS ) == 0 ||
			( hdr.flags & ~knownFlags ) != 0 ||
			hdr.reserved[0] != 0 || hdr.reserved[1] != 0 || hdr.reserved[2] != 0 || hdr.reserved[3] != 0 )
	{
		return false;
	}
	const uint32 expectedCRC = CRC32_BlockChecksum( &hdr, ( int )offsetof( baasHeader_t, headerCRC32 ) );
	if( hdr.headerCRC32 != expectedCRC )
	{
		return false;
	}
	outHeader = hdr;
	return true;
}

/*
================
idAASFile::ShouldPreferBinary
================
*/
bool idAASFile::ShouldPreferBinary( const char* aasCanonicalPath, unsigned int expectedGeometryCRC, bool warnIfShadowed, baasHeader_t* outHeader, ID_TIME_T* outBinaryTime )
{
	if( outBinaryTime != NULL )
	{
		*outBinaryTime = FILE_NOT_FOUND_TIMESTAMP;
	}
	if( !aas_loadBinary.GetBool() || aasCanonicalPath == NULL || aasCanonicalPath[0] == '\0' )
	{
		return false;
	}

	idStr canonical = aasCanonicalPath;
	canonical.IStripTrailingOnce( ".baas" );
	const idStr baasPath = canonical + ".baas";

	resolvedFile_t binLoc;
	if( !fileSystem->LocateFile( baasPath.c_str(), binLoc, FSFLAG_SEARCH_DIRS ) )
	{
		return false;
	}
	if( outBinaryTime != NULL )
	{
		*outBinaryTime = binLoc.timestamp;
	}

	resolvedFile_t txtLoc;
	if( fileSystem->LocateFile( canonical.c_str(), txtLoc, FSFLAG_SEARCH_DIRS ) )
	{
		const bool multiLayer = ( fileSystem->GetNumLayers() > 1 );
		const int binLayer = multiLayer ? fileSystem->GetFileLayer( baasPath.c_str() ) : 0;
		const int txtLayer = multiLayer ? fileSystem->GetFileLayer( canonical.c_str() ) : 0;
		if( multiLayer && binLayer >= 0 && txtLayer > binLayer )
		{
			if( warnIfShadowed )
			{
				common->Warning( "AAS '%s' is in higher layer (%d > %d) than '%s'; loading ASCII .aas",
								 canonical.c_str(), txtLayer, binLayer, baasPath.c_str() );
			}
			return false;
		}
		if( ( !multiLayer || ( binLayer >= 0 && txtLayer == binLayer ) ) &&
				binLoc.timestamp > 0 && txtLoc.timestamp > 0 && txtLoc.timestamp > binLoc.timestamp )
		{
			if( warnIfShadowed )
			{
				common->Warning( "AAS '%s' is newer than '%s'; loading ASCII .aas",
								 canonical.c_str(), baasPath.c_str() );
			}
			return false;
		}
	}

	baasHeader_t hdr;
	if( !ReadBinaryHeader( baasPath.c_str(), hdr ) )
	{
		return false;
	}
	if( expectedGeometryCRC != 0 && hdr.geometryCRC != expectedGeometryCRC )
	{
		return false;
	}
	if( outHeader != NULL )
	{
		*outHeader = hdr;
	}
	return true;
}

/*
================
idAASFile::VerifyBinaryFile
================
*/
bool idAASFile::VerifyBinaryFile( const char* aasPath, idStr& outReport )
{
	if( aasPath == NULL || aasPath[0] == '\0' )
	{
		outReport = "empty path";
		return false;
	}
	idStr canonical = aasPath;
	canonical.IStripTrailingOnce( ".baas" );
	const idStr baasPath = canonical + ".baas";

	baasHeader_t hdr;
	if( !ReadBinaryHeader( baasPath.c_str(), hdr ) )
	{
		outReport.Format( "ReadBinaryHeader failed for '%s'", baasPath.c_str() );
		return false;
	}

	idAASFileLocal binFile;
	if( !binFile.LoadBinary( baasPath, 0 ) )
	{
		outReport.Format( "LoadBinary failed for '%s'", baasPath.c_str() );
		return false;
	}

	idAASFileLocal textFile;
	if( !textFile.LoadText( canonical, 0 ) )
	{
		if( fileSystem->GetFileLength( canonical.c_str() ) >= 0 )
		{
			outReport.Format( "LoadText failed for '%s'", canonical.c_str() );
			return false;
		}
		if( hdr.geometryCRC != binFile.GetCRC() || hdr.contentHash64 != binFile.ComputeContentHash64() )
		{
			outReport.Format( "self-verify CRC/hash mismatch for binary-only '%s'", baasPath.c_str() );
			return false;
		}
		outReport.Format( "OK %s (binary self-verify; no ASCII .aas; crc=0x%08x contentHash64=0x%016llx areas=%d reach=%d)",
						  canonical.c_str(),
						  binFile.GetCRC(),
						  ( unsigned long long )binFile.GetContentHash64(),
						  binFile.GetNumAreas(),
						  binFile.GetNumReachabilities() );
		return true;
	}

	if( binFile.GetCRC() != textFile.GetCRC() )
	{
		outReport.Format( "CRC mismatch for '%s': bin=0x%08x text=0x%08x",
						  canonical.c_str(), binFile.GetCRC(), textFile.GetCRC() );
		return false;
	}

	if( hdr.contentHash64 != textFile.GetContentHash64() )
	{
		outReport.Format( "contentHash64 mismatch for '%s': hdr=0x%016llx text=0x%016llx",
						  canonical.c_str(),
						  ( unsigned long long )hdr.contentHash64,
						  ( unsigned long long )textFile.GetContentHash64() );
		return false;
	}

	idStr diff;
	if( !idAASFileLocal::CompareFiles( binFile, textFile, diff, false ) )
	{
		outReport.Format( "CompareFiles mismatch (%s vs %s): %s", baasPath.c_str(), canonical.c_str(), diff.c_str() );
		return false;
	}

	outReport.Format( "OK %s (crc=0x%08x contentHash64=0x%016llx areas=%d reach=%d)",
					  canonical.c_str(),
					  binFile.GetCRC(),
					  ( unsigned long long )binFile.GetContentHash64(),
					  binFile.GetNumAreas(),
					  binFile.GetNumReachabilities() );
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
	if( numIndexes < 0 )
	{
		return false;
	}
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
	if( numPlanes < 0 )
	{
		return false;
	}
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
	if( numVertices < 0 )
	{
		return false;
	}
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
	if( numEdges < 0 )
	{
		return false;
	}
	edges.Resize( numEdges );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numEdges; i++ )
	{
		memset( &edge, 0, sizeof( edge ) );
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
	if( numFaces < 0 )
	{
		return false;
	}
	faces.Resize( numFaces );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numFaces; i++ )
	{
		memset( &face, 0, sizeof( face ) );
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
			memset( static_cast<void*>( &reach ), 0, sizeof( reach ) );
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
			memset( static_cast<void*>( &reach ), 0, sizeof( reach ) );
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
		memset( static_cast<void*>( &area ), 0, sizeof( area ) );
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
	if( numNodes < 0 )
	{
		return false;
	}
	nodes.Resize( numNodes );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numNodes; i++ )
	{
		memset( &node, 0, sizeof( node ) );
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
	if( numPortals < 0 )
	{
		return false;
	}
	portals.Resize( numPortals );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numPortals; i++ )
	{
		memset( &portal, 0, sizeof( portal ) );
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
	if( numClusters < 0 )
	{
		return false;
	}
	clusters.Resize( numClusters );
	if( !src.ExpectTokenString( "{" ) )
	{
		return false;
	}
	for( i = 0; i < numClusters; i++ )
	{
		memset( &cluster, 0, sizeof( cluster ) );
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
idAASFileLocal::LoadText
================
*/
bool idAASFileLocal::LoadText( const idStr& fileName, unsigned int mapFileCRC )
{
	idLexer src( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGESCAPECHARS | LEXFL_NOSTRINGCONCAT | LEXFL_ALLOWPATHNAMES );
	idToken token;
	int depth;
	unsigned int c;
	const bool census = unlikely( aasLoadCensus.GetBool() );
	const uint64 loadStartUs = census ? Sys_Microseconds() : 0;

	idStr canonical = fileName;
	canonical.IStripTrailingOnce( ".baas" );
	name = canonical;
	crc = mapFileCRC;
	loadedPath.Empty();
	loadedBinary = false;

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
	crc = c;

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

	depth = ( nodes.Num() > 1 ) ? MaxTreeDepth() : 0;
	if( depth > MAX_AAS_TREE_DEPTH )
	{
		src.Error( "idAASFileLocal::Load: tree depth = %d", depth );
	}

	loadedPath = canonical;
	loadedBinary = false;
	bakedRuntimeFixes = aas_runtimeFixes.GetBool();
	reachesNormalized = true;
	sectionsCRC32 = 0;
	propBakeCRC = 0;
	contentHash64 = ComputeContentHash64();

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
