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

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "Game_local.h"
#include "FluidEntities.h"
#include "FluidContainer.h"

namespace
{
idList<sjFluidSeedBrush_t>	g_capturedFluidBrushes;
sjFluidMapConfig_t			g_capturedMapConfig;
unsigned int				g_capturedMapGeometryCRC = 0u;
idStr						g_capturedMapName;
bool						g_hasCapturedMapCRC = false;

void EnsureImplicitFluidEntityDef( const char* name, const char* spawnclass, const char* declText )
{
	if( declManager == NULL || name == NULL || declText == NULL )
	{
		return;
	}

	const idDeclEntityDef* existing = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, name, false ) );
	if( existing == NULL )
	{
		const idDecl* decl = declManager->FindDeclWithoutParsing( DECL_ENTITYDEF, name, true );
		if( decl == NULL )
		{
			const int count = declManager->GetNumDecls( DECL_ENTITYDEF );
			if( count > 0 )
			{
				decl = declManager->DeclByIndex( DECL_ENTITYDEF, count - 1, false );
			}
		}
		if( decl != NULL && idStr::Icmp( decl->GetName(), name ) == 0 )
		{
			const_cast<idDecl*>( decl )->SetText( declText );
		}
		existing = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, name, false ) );
	}

	if( existing != NULL && existing->IsImplicit() )
	{
		const char* curSpawnClass = existing->dict.GetString( "spawnclass", "" );
		const bool spawnClassMismatch = ( spawnclass != NULL && spawnclass[0] != '\0' && idStr::Icmp( curSpawnClass, spawnclass ) != 0 );
		if( existing->GetState() == DS_DEFAULTED || spawnClassMismatch )
		{
			idDeclEntityDef* mutableDecl = const_cast<idDeclEntityDef*>( existing );
			mutableDecl->SetText( declText );
			mutableDecl->Invalidate();
			mutableDecl->EnsureNotPurged();
		}
	}
}

bool IsOriginBrush( const idMapBrush* brush )
{
	if( brush == NULL )
	{
		return false;
	}
	for( int s = 0; s < brush->GetNumSides(); ++s )
	{
		const idMapBrushSide* side = brush->GetSide( s );
		if( side == NULL )
		{
			continue;
		}
		const char* matName = side->GetMaterial();
		if( matName == NULL || matName[0] == '\0' )
		{
			continue;
		}
		if( idStr::Icmp( matName, "textures/common/origin" ) == 0 ||
			idStr::Icmp( matName, "common/origin" ) == 0 ||
			idStr::Icmp( matName, "textures/origin" ) == 0 ||
			idStr::FindText( matName, "common/origin", false ) >= 0 )
		{
			return true;
		}
		if( declManager != NULL )
		{
			const idMaterial* mat = declManager->FindMaterial( matName, false );
			if( mat != NULL && ( mat->GetContentFlags() & CONTENTS_ORIGIN ) != 0 )
			{
				return true;
			}
		}
	}
	return false;
}

float ParseRateQPerSec( const idDict& dict, float defaultU3PerSec )
{
	if( dict.FindKey( "rate_q_s" ) != NULL )
	{
		return Max( 0.0f, dict.GetFloat( "rate_q_s", "0" ) );
	}
	if( dict.FindKey( "rate_gpm" ) != NULL )
	{
		const float gpm = Max( 0.0f, dict.GetFloat( "rate_gpm", "0" ) );
		return gpm * ( float( SJ_FLUID_Q_PER_GALLON ) / 60.0f );
	}
	const float u3s = Max( 0.0f, dict.GetFloat( "rate_u3_s", va( "%f", defaultU3PerSec ) ) );
	return u3s * float( SJ_FLUID_Q_PER_U3 );
}

void WriteInt64Save( idSaveGame* savefile, int64_t val )
{
	const uint64_t u = static_cast<uint64_t>( val );
	savefile->WriteInt( static_cast<int>( u & 0xFFFFFFFFull ) );
	savefile->WriteInt( static_cast<int>( ( u >> 32 ) & 0xFFFFFFFFull ) );
}

void ReadInt64Restore( idRestoreGame* savefile, int64_t& val )
{
	int lo = 0;
	int hi = 0;
	savefile->ReadInt( lo );
	savefile->ReadInt( hi );
	const uint64_t u = static_cast<uint64_t>( static_cast<uint32_t>( lo ) ) |
					   ( static_cast<uint64_t>( static_cast<uint32_t>( hi ) ) << 32 );
	val = static_cast<int64_t>( u );
}
} // namespace

// ---------------------------------------------------------------------------
// Implicit EntityDef Registration & Map Brush Capture
// ---------------------------------------------------------------------------

void SJ_FluidRegisterImplicitEntityDefs()
{
	static const char* const funcFluidText =
		"entityDef func_fluid\n"
		"{\n"
		"\t\"spawnclass\"\t\t\t\"idFuncFluid\"\n"
		"\t\"element\"\t\t\t\"water\"\n"
		"\t\"fill\"\t\t\t\t\"brush\"\n"
		"\t\"temperature\"\t\t\"20\"\n"
		"\t\"burning\"\t\t\t\"0\"\n"
		"}\n";

	static const char* const funcFluidSourceText =
		"entityDef func_fluid_source\n"
		"{\n"
		"\t\"spawnclass\"\t\t\t\"idFuncFluidSource\"\n"
		"\t\"element\"\t\t\t\"water\"\n"
		"\t\"rate_u3_s\"\t\t\t\"4096\"\n"
		"\t\"velocity\"\t\t\t\"0 0 0\"\n"
		"\t\"start_on\"\t\t\t\"1\"\n"
		"\t\"max_volume_u3\"\t\t\"0\"\n"
		"}\n";

	static const char* const funcFluidDrainText =
		"entityDef func_fluid_drain\n"
		"{\n"
		"\t\"spawnclass\"\t\t\t\"idFuncFluidDrain\"\n"
		"\t\"element\"\t\t\t\"any\"\n"
		"\t\"rate_u3_s\"\t\t\t\"8192\"\n"
		"\t\"drain_radius\"\t\t\"64\"\n"
		"\t\"start_on\"\t\t\t\"1\"\n"
		"}\n";

	static const char* const infoFluidText =
		"entityDef info_fluid\n"
		"{\n"
		"\t\"spawnclass\"\t\t\t\"idInfoFluid\"\n"
		"\t\"reach\"\t\t\t\t\"8\"\n"
		"\t\"max_active_cells\"\t\"64000\"\n"
		"\t\"film_drying\"\t\t\"1\"\n"
		"}\n";

	static const char* const damageFluidHazardText =
		"entityDef damage_fluidHazard\n"
		"{\n"
		"\t\"damage\"\t\t\"1\"\n"
		"\t\"knockback\"\t\t\"0\"\n"
		"\t\"kick_time\"\t\t\"0\"\n"
		"\t\"kick_amplitude\"\t\"0\"\n"
		"\t\"dv_time\"\t\t\"100\"\n"
		"\t\"noGod\"\t\t\t\"0\"\n"
		"}\n";

	EnsureImplicitFluidEntityDef( "func_fluid", "idFuncFluid", funcFluidText );
	EnsureImplicitFluidEntityDef( "func_fluid_source", "idFuncFluidSource", funcFluidSourceText );
	EnsureImplicitFluidEntityDef( "func_fluid_drain", "idFuncFluidDrain", funcFluidDrainText );
	EnsureImplicitFluidEntityDef( "info_fluid", "idInfoFluid", infoFluidText );
	EnsureImplicitFluidEntityDef( "damage_fluidHazard", "", damageFluidHazardText );
}

void SJ_FluidCaptureMapBrushes( idMapFile* mapFile )
{
	SJ_FluidRegisterImplicitEntityDefs();

	if( mapFile == NULL )
	{
		return;
	}

	auto isClassOrSpawnclass = []( const idMapEntity* ent, const char* clsName, const char* spawnClassName ) -> bool
	{
		const char* cls = ent->epairs.GetString( "classname", "" );
		if( idStr::Icmp( cls, clsName ) == 0 )
		{
			return true;
		}
		if( declManager != NULL )
		{
			const idDeclEntityDef* edef = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, cls, false ) );
			if( edef != NULL && idStr::Icmp( edef->dict.GetString( "spawnclass" ), spawnClassName ) == 0 )
			{
				return true;
			}
		}
		return false;
	};

	bool anyFluidEntity = false;
	bool anyFluidPrimitives = false;
	for( int i = 1; i < mapFile->GetNumEntities(); ++i )
	{
		const idMapEntity* ent = mapFile->GetEntity( i );
		if( ent != NULL && isClassOrSpawnclass( ent, "func_fluid", "idFuncFluid" ) )
		{
			anyFluidEntity = true;
			if( ent->GetNumPrimitives() > 0 )
			{
				anyFluidPrimitives = true;
				break;
			}
		}
	}

	const unsigned int mapCRC = mapFile->GetGeometryCRC();
	const char* mapName = mapFile->GetName();
	const bool sameMapName = ( mapName != NULL && g_capturedMapName.Length() > 0 && idStr::Icmp( g_capturedMapName.c_str(), mapName ) == 0 );
	const bool preserveSameMap = !anyFluidPrimitives && anyFluidEntity && g_hasCapturedMapCRC && g_capturedMapGeometryCRC == mapCRC && sameMapName && g_capturedFluidBrushes.Num() > 0;

	g_capturedMapConfig = sjFluidMapConfig_t{};
	if( !preserveSameMap )
	{
		g_capturedFluidBrushes.Clear();
		g_capturedMapGeometryCRC = mapCRC;
		g_capturedMapName = ( mapName != NULL ) ? mapName : "";
		g_hasCapturedMapCRC = true;
	}

	for( int i = 1; i < mapFile->GetNumEntities(); ++i )
	{
		idMapEntity* mapEnt = mapFile->GetEntity( i );
		if( mapEnt == NULL )
		{
			continue;
		}

		if( isClassOrSpawnclass( mapEnt, "info_fluid", "idInfoFluid" ) )
		{
			g_capturedMapConfig.bloodWaterReach = Max( 0, mapEnt->epairs.GetInt( "reach", "8" ) );
			g_capturedMapConfig.maxActiveCells = Max( 1, mapEnt->epairs.GetInt( "max_active_cells", va( "%d", SJ_FLUID_MAX_ACTIVE_CELLS ) ) );
			g_capturedMapConfig.enableFilmDrying = mapEnt->epairs.GetBool( "film_drying", "1" );
			continue;
		}

		if( !isClassOrSpawnclass( mapEnt, "func_fluid", "idFuncFluid" ) )
		{
			continue;
		}

		if( preserveSameMap )
		{
			if( mapEnt->epairs.FindKey( "_sj_fluid_seed_idx" ) == NULL )
			{
				for( int sIdx = 0; sIdx < g_capturedFluidBrushes.Num(); ++sIdx )
				{
					if( g_capturedFluidBrushes[sIdx].mapOrdinal == i )
					{
						mapEnt->epairs.SetInt( "_sj_fluid_seed_idx", sIdx );
						break;
					}
				}
			}
			mapEnt->RemovePrimitiveData();
			continue;
		}

		sjFluidSeedBrush_t seed;
		seed.name = mapEnt->epairs.GetString( "name", "" );
		seed.mapOrdinal = i;
		seed.element = SJ_FluidFindElementByName( mapEnt->epairs.GetString( "element", "water" ) );
		if( seed.element == SJ_ELEM_NONE )
		{
			seed.element = SJ_ELEM_WATER;
		}
		const char* fillMode = mapEnt->epairs.GetString( "fill", "brush" );
		seed.useFillLevel = ( idStr::Icmp( fillMode, "level" ) == 0 );
		seed.fillLevelZ = mapEnt->epairs.GetFloat( "level", "0" );
		seed.temperature = mapEnt->epairs.GetFloat( "temperature", "20" );
		seed.startBurning = mapEnt->epairs.GetBool( "burning", "0" );
		seed.worldBounds.Clear();

		for( int p = 0; p < mapEnt->GetNumPrimitives(); ++p )
		{
			const idMapPrimitive* prim = mapEnt->GetPrimitive( p );
			if( prim == NULL || prim->GetType() != idMapPrimitive::TYPE_BRUSH )
			{
				continue;
			}
			const idMapBrush* brush = static_cast<const idMapBrush*>( prim );
			if( IsOriginBrush( brush ) )
			{
				continue;
			}
			const int nSides = brush->GetNumSides();
			if( nSides < 4 )
			{
				continue;
			}

			idList<idPlane> worldPlanes;
			worldPlanes.SetNum( nSides );
			bool validBrush = true;
			for( int s = 0; s < nSides; ++s )
			{
				const idMapBrushSide* side = brush->GetSide( s );
				if( side == NULL )
				{
					validBrush = false;
					break;
				}
				idPlane plane = side->GetPlane();
				if( plane.Normalize() == 0.0f )
				{
					validBrush = false;
					break;
				}
				const idVec3 sideOrigin = side->GetOrigin();
				if( sideOrigin != vec3_origin )
				{
					plane.TranslateSelf( sideOrigin );
				}
				worldPlanes[s] = plane;
			}
			if( !validBrush )
			{
				continue;
			}

			idBounds brushBounds;
			brushBounds.Clear();
			bool anyVert = false;
			for( int s = 0; s < nSides; ++s )
			{
				idFixedWinding w;
				w.BaseForPlane( worldPlanes[s] );
				bool clippedOut = false;
				for( int j = 0; j < nSides; ++j )
				{
					if( j != s )
					{
						if( !w.ClipInPlace( -worldPlanes[j], 0.01f, true ) )
						{
							clippedOut = true;
							break;
						}
					}
				}
				if( clippedOut || w.GetNumPoints() < 3 )
				{
					continue;
				}
				for( int k = 0; k < w.GetNumPoints(); ++k )
				{
					brushBounds.AddPoint( w[k].ToVec3() );
					anyVert = true;
				}
			}

			if( anyVert && !brushBounds.IsCleared() )
			{
				seed.worldBounds.AddBounds( brushBounds );
				for( int s = 0; s < nSides; ++s )
				{
					seed.brushPlanes.Append( worldPlanes[s] );
				}
				seed.brushPlaneCounts.Append( nSides );
			}
		}

		if( !seed.worldBounds.IsCleared() && seed.brushPlaneCounts.Num() > 0 )
		{
			const int seedIdx = g_capturedFluidBrushes.Append( seed );
			mapEnt->epairs.SetInt( "_sj_fluid_seed_idx", seedIdx );
		}

		mapEnt->RemovePrimitiveData();
	}
}

const idList<sjFluidSeedBrush_t>& SJ_FluidGetCapturedSeedBrushes()
{
	return g_capturedFluidBrushes;
}

const sjFluidMapConfig_t& SJ_FluidGetCapturedMapConfig()
{
	return g_capturedMapConfig;
}

void SJ_FluidClearCapturedBrushes()
{
	g_capturedFluidBrushes.Clear();
	g_capturedMapConfig = sjFluidMapConfig_t{};
	g_capturedMapGeometryCRC = 0u;
	g_capturedMapName.Clear();
	g_hasCapturedMapCRC = false;
}

// ---------------------------------------------------------------------------
// Script Events
// ---------------------------------------------------------------------------

const idEventDef EV_Fluid_GetVolume( "getFluidVolume", NULL, 'f' );
const idEventDef EV_Fluid_GetBodyId( "getFluidBodyId", NULL, 'f' );
const idEventDef EV_Fluid_GetDrainedVolume( "getDrainedVolume", NULL, 'f' );
const idEventDef EV_InfoFluid_GetVolumeFor( "getFluidVolumeFor", "s", 'f' );
const idEventDef EV_InfoFluid_GetVolumeInBounds( "getFluidVolumeInBounds", "vv", 'f' );
const idEventDef EV_InfoFluid_GetNextBody( "getNextFluidBody", "ff", 'f' );
const idEventDef EV_InfoFluid_GetBodyTotal( "getFluidBodyTotal", "f", 'f' );

// ---------------------------------------------------------------------------
// idFuncFluid
// ---------------------------------------------------------------------------

CLASS_DECLARATION( idEntity, idFuncFluid )
	EVENT( EV_Activate,			idFuncFluid::Event_Activate )
	EVENT( EV_Fluid_GetVolume,	idFuncFluid::Event_GetFluidVolume )
	EVENT( EV_Fluid_GetBodyId,	idFuncFluid::Event_GetFluidBodyId )
END_CLASS

idFuncFluid::idFuncFluid() :
	element( SJ_ELEM_WATER ),
	igniteOnActivate( false ),
	activateInjectU3( 0.0f ),
	dominantBodyId( 0u )
{
	worldBounds.Clear();
}

void idFuncFluid::Spawn()
{
	GetPhysics()->SetContents( 0 );
	Hide();
	BecomeInactive( TH_THINK | TH_PHYSICS | TH_UPDATEVISUALS );

	element = SJ_FluidFindElementByName( spawnArgs.GetString( "element", "water" ) );
	if( element == SJ_ELEM_NONE )
	{
		element = SJ_ELEM_WATER;
	}
	igniteOnActivate = spawnArgs.GetBool( "ignite_on_activate", ( element == SJ_ELEM_OIL ) ? "1" : "0" );
	activateInjectU3 = Max( 0.0f, spawnArgs.GetFloat( "activate_inject_u3", "0" ) );

	worldBounds.Clear();
	const int seedIdx = spawnArgs.GetInt( "_sj_fluid_seed_idx", "-1" );
	if( seedIdx >= 0 && seedIdx < g_capturedFluidBrushes.Num() )
	{
		worldBounds = g_capturedFluidBrushes[seedIdx].worldBounds;
	}
	if( worldBounds.IsCleared() )
	{
		const char* myName = GetName();
		for( int i = 0; i < g_capturedFluidBrushes.Num(); ++i )
		{
			if( myName[0] != '\0' && idStr::Icmp( g_capturedFluidBrushes[i].name.c_str(), myName ) == 0 )
			{
				worldBounds = g_capturedFluidBrushes[i].worldBounds;
				break;
			}
		}
	}

	if( worldBounds.IsCleared() )
	{
		idVec3 size;
		if( spawnArgs.GetVector( "size", "0 0 0", size ) && size.x > 0.0f && size.y > 0.0f && size.z > 0.0f )
		{
			const idVec3 org = GetPhysics()->GetOrigin();
			worldBounds = idBounds( org - 0.5f * size, org + 0.5f * size );
		}
		else
		{
			const idBounds absB = GetPhysics()->GetAbsBounds();
			if( !absB.IsCleared() && absB.GetVolume() > 0.0f )
			{
				worldBounds = absB;
			}
			else
			{
				const idVec3 org = GetPhysics()->GetOrigin();
				worldBounds = idBounds( org - idVec3( 32.0f, 32.0f, 32.0f ), org + idVec3( 32.0f, 32.0f, 32.0f ) );
			}
		}
	}
}

void idFuncFluid::Save( idSaveGame* savefile ) const
{
	savefile->WriteBounds( worldBounds );
	savefile->WriteInt( static_cast<int>( element ) );
	savefile->WriteBool( igniteOnActivate );
	savefile->WriteFloat( activateInjectU3 );
	savefile->WriteInt( static_cast<int>( dominantBodyId ) );
}

void idFuncFluid::Restore( idRestoreGame* savefile )
{
	int elemInt = 0;
	int bodyInt = 0;
	savefile->ReadBounds( worldBounds );
	savefile->ReadInt( elemInt );
	savefile->ReadBool( igniteOnActivate );
	savefile->ReadFloat( activateInjectU3 );
	savefile->ReadInt( bodyInt );
	element = static_cast<sjFluidElement_t>( elemInt );
	dominantBodyId = static_cast<uint32_t>( bodyInt );
}

void idFuncFluid::Event_Activate( idEntity* activator )
{
	( void )activator;
	if( worldBounds.IsCleared() )
	{
		return;
	}
	if( activateInjectU3 > 0.0f )
	{
		const int64_t q = static_cast<int64_t>( activateInjectU3 * float( SJ_FLUID_Q_PER_U3 ) + 0.5f );
		SJ_FluidInjectVolume( worldBounds.GetCenter(), element, q, vec3_origin, dominantBodyId );
	}
	if( igniteOnActivate )
	{
		const float rad = Max( 32.0f, worldBounds.GetRadius() );
		SJ_FluidTriggerStimulus( worldBounds.GetCenter(), rad, SJ_STIM_FIRE );
	}
}

void idFuncFluid::Event_GetFluidVolume()
{
	if( worldBounds.IsCleared() )
	{
		idThread::ReturnFloat( 0.0f );
		return;
	}
	uint32_t bodyId = 0u;
	const int64_t volQ = SJ_FluidGetVolumeInBounds( worldBounds, -1, &bodyId );
	if( bodyId != 0u )
	{
		dominantBodyId = bodyId;
	}
	idThread::ReturnFloat( float( volQ ) / float( SJ_FLUID_Q_PER_U3 ) );
}

void idFuncFluid::Event_GetFluidBodyId()
{
	if( worldBounds.IsCleared() )
	{
		idThread::ReturnFloat( 0.0f );
		return;
	}
	uint32_t bodyId = 0u;
	SJ_FluidGetVolumeInBounds( worldBounds, -1, &bodyId );
	if( bodyId != 0u )
	{
		dominantBodyId = bodyId;
	}
	idThread::ReturnFloat( float( bodyId ) );
}

// ---------------------------------------------------------------------------
// idFuncFluidSource
// ---------------------------------------------------------------------------

CLASS_DECLARATION( idEntity, idFuncFluidSource )
	EVENT( EV_Activate,		idFuncFluidSource::Event_Activate )
END_CLASS

idFuncFluidSource::idFuncFluidSource() :
	element( SJ_ELEM_WATER ),
	rateQPerSec( 4096.0f * float( SJ_FLUID_Q_PER_U3 ) ),
	velocity( vec3_origin ),
	active( true ),
	maxVolumeQ( 0 ),
	emittedQ( 0 ),
	accumFracQ( 0.0f ),
	preferredBodyId( 0u ),
	lastThinkTimeMs( 0 )
{
}

void idFuncFluidSource::Spawn()
{
	GetPhysics()->SetContents( 0 );
	Hide();

	element = SJ_FluidFindElementByName( spawnArgs.GetString( "element", "water" ) );
	if( element == SJ_ELEM_NONE )
	{
		element = SJ_ELEM_WATER;
	}
	rateQPerSec = ParseRateQPerSec( spawnArgs, 4096.0f );
	velocity = spawnArgs.GetVector( "velocity", "0 0 0" );
	active = spawnArgs.GetBool( "start_on", "1" );
	const float maxU3 = Max( 0.0f, spawnArgs.GetFloat( "max_volume_u3", "0" ) );
	maxVolumeQ = ( maxU3 > 0.0f ) ? static_cast<int64_t>( maxU3 * float( SJ_FLUID_Q_PER_U3 ) + 0.5f ) : 0;
	emittedQ = 0;
	accumFracQ = 0.0f;
	const int rawBodyId = spawnArgs.GetInt( "body_id", "0" );
	if( rawBodyId > 65535 )
	{
		gameLocal.Warning( "func_fluid_source '%s': body_id %d exceeds mapper range [1..65535], clamping to 65535", GetName(), rawBodyId );
	}
	preferredBodyId = static_cast<uint32_t>( idMath::ClampInt( 0, 65535, rawBodyId ) );
	lastThinkTimeMs = gameLocal.time;

	if( active )
	{
		BecomeActive( TH_THINK );
	}
	else
	{
		BecomeInactive( TH_THINK );
	}
}

void idFuncFluidSource::Think()
{
	if( !active )
	{
		BecomeInactive( TH_THINK );
		return;
	}

	int dtMs = gameLocal.time - lastThinkTimeMs;
	lastThinkTimeMs = gameLocal.time;
	if( dtMs <= 0 )
	{
		dtMs = gameLocal.time - gameLocal.previousTime;
		if( dtMs <= 0 )
		{
			return;
		}
	}
	dtMs = idMath::ClampInt( 1, 100, dtMs );

	const float addQ = rateQPerSec * ( float( dtMs ) * 0.001f ) + accumFracQ;
	int64_t injectQ = static_cast<int64_t>( addQ );
	accumFracQ = addQ - float( injectQ );

	if( maxVolumeQ > 0 )
	{
		const int64_t remaining = Max( int64_t( 0 ), maxVolumeQ - emittedQ );
		injectQ = Min( injectQ, remaining );
	}

	if( injectQ > 0 )
	{
		const idVec3 srcOrigin = GetPhysics()->GetOrigin();
		const idVec3 probeEnd = srcOrigin + ( ( velocity.LengthSqr() > 1.0f ) ? ( velocity * 0.15f ) : idVec3( 0.0f, 0.0f, -48.0f ) );
		const int64_t caughtQ = SJ_ContainerInterceptOverheadFluid( srcOrigin + idVec3( 0.0f, 0.0f, 8.0f ), probeEnd, element, injectQ, false, entityNumber );
		if( caughtQ > 0 )
		{
			emittedQ += caughtQ;
			injectQ -= caughtQ;
		}
		if( injectQ > 0 )
		{
			const int64_t accepted = SJ_FluidInjectVolume( srcOrigin, element, injectQ, velocity, preferredBodyId );
			emittedQ += accepted;
		}
	}

	if( maxVolumeQ > 0 && emittedQ >= maxVolumeQ )
	{
		active = false;
		BecomeInactive( TH_THINK );
	}
}

void idFuncFluidSource::Event_Activate( idEntity* activator )
{
	( void )activator;
	active = !active;
	if( active )
	{
		lastThinkTimeMs = gameLocal.time;
		BecomeActive( TH_THINK );
	}
	else
	{
		BecomeInactive( TH_THINK );
	}
}

void idFuncFluidSource::Save( idSaveGame* savefile ) const
{
	savefile->WriteInt( static_cast<int>( element ) );
	savefile->WriteFloat( rateQPerSec );
	savefile->WriteVec3( velocity );
	savefile->WriteBool( active );
	WriteInt64Save( savefile, maxVolumeQ );
	WriteInt64Save( savefile, emittedQ );
	savefile->WriteFloat( accumFracQ );
	savefile->WriteInt( static_cast<int>( preferredBodyId ) );
	savefile->WriteInt( lastThinkTimeMs );
}

void idFuncFluidSource::Restore( idRestoreGame* savefile )
{
	int elemInt = 0;
	int bodyInt = 0;
	savefile->ReadInt( elemInt );
	savefile->ReadFloat( rateQPerSec );
	savefile->ReadVec3( velocity );
	savefile->ReadBool( active );
	ReadInt64Restore( savefile, maxVolumeQ );
	ReadInt64Restore( savefile, emittedQ );
	savefile->ReadFloat( accumFracQ );
	savefile->ReadInt( bodyInt );
	savefile->ReadInt( lastThinkTimeMs );
	element = static_cast<sjFluidElement_t>( elemInt );
	preferredBodyId = static_cast<uint32_t>( bodyInt );
}

// ---------------------------------------------------------------------------
// idFuncFluidDrain
// ---------------------------------------------------------------------------

CLASS_DECLARATION( idEntity, idFuncFluidDrain )
	EVENT( EV_Activate,					idFuncFluidDrain::Event_Activate )
	EVENT( EV_Fluid_GetDrainedVolume,	idFuncFluidDrain::Event_GetDrainedVolume )
END_CLASS

idFuncFluidDrain::idFuncFluidDrain() :
	elemMask( -1 ),
	rateQPerSec( 8192.0f * float( SJ_FLUID_Q_PER_U3 ) ),
	drainRadius( 64.0f ),
	active( true ),
	drainedVolumeQ( 0 ),
	accumFracQ( 0.0f ),
	lastThinkTimeMs( 0 ),
	lastNoDrainSimStamp( 0xFFFFFFFFu ),
	lastNoDrainOrigin( vec3_origin )
{
	localDrainBounds.Clear();
}

void idFuncFluidDrain::Spawn()
{
	GetPhysics()->SetContents( 0 );
	Hide();

	const char* elemStr = spawnArgs.GetString( "element", "any" );
	if( elemStr[0] == '\0' || idStr::Icmp( elemStr, "any" ) == 0 || idStr::Icmp( elemStr, "all" ) == 0 )
	{
		elemMask = -1;
	}
	else
	{
		const sjFluidElement_t e = SJ_FluidFindElementByName( elemStr );
		elemMask = ( e != SJ_ELEM_NONE ) ? BIT( static_cast<int>( e ) ) : -1;
	}

	rateQPerSec = ParseRateQPerSec( spawnArgs, 8192.0f );
	drainRadius = Max( 8.0f, spawnArgs.GetFloat( "drain_radius", "64" ) );

	idVec3 size;
	if( spawnArgs.GetVector( "size", "0 0 0", size ) && size.x > 0.0f && size.y > 0.0f && size.z > 0.0f )
	{
		localDrainBounds = idBounds( -0.5f * size, 0.5f * size );
	}
	else
	{
		const idBounds b = GetPhysics()->GetBounds();
		if( !b.IsCleared() && b.GetVolume() > 0.0f )
		{
			localDrainBounds = b;
		}
		else
		{
			localDrainBounds = idBounds( idVec3( -drainRadius, -drainRadius, -drainRadius ),
										 idVec3( drainRadius, drainRadius, drainRadius ) );
		}
	}

	active = spawnArgs.GetBool( "start_on", "1" );
	drainedVolumeQ = 0;
	accumFracQ = 0.0f;
	lastThinkTimeMs = gameLocal.time;
	lastNoDrainSimStamp = 0xFFFFFFFFu;
	lastNoDrainOrigin = GetPhysics()->GetOrigin();

	if( active )
	{
		BecomeActive( TH_THINK );
	}
	else
	{
		BecomeInactive( TH_THINK );
	}
}

void idFuncFluidDrain::Think()
{
	if( !active )
	{
		BecomeInactive( TH_THINK );
		return;
	}

	if( !SJ_FluidHasAnyActiveOrWetState() )
	{
		lastThinkTimeMs = gameLocal.time;
		return;
	}

	const uint32_t simStamp = SJ_FluidGetSimChangeStamp();
	const idVec3 curOrigin = GetPhysics()->GetOrigin();
	if( lastNoDrainSimStamp == simStamp && curOrigin.Compare( lastNoDrainOrigin, 1.0e-3f ) )
	{
		lastThinkTimeMs = gameLocal.time;
		return;
	}

	int dtMs = gameLocal.time - lastThinkTimeMs;
	lastThinkTimeMs = gameLocal.time;
	if( dtMs <= 0 )
	{
		dtMs = gameLocal.time - gameLocal.previousTime;
		if( dtMs <= 0 )
		{
			return;
		}
	}
	dtMs = idMath::ClampInt( 1, 100, dtMs );

	const float drainF = rateQPerSec * ( float( dtMs ) * 0.001f ) + accumFracQ;
	const int64_t maxDrainQ = static_cast<int64_t>( drainF );
	accumFracQ = drainF - float( maxDrainQ );

	if( maxDrainQ > 0 )
	{
		const idBounds worldDrain( curOrigin + localDrainBounds[0],
								   curOrigin + localDrainBounds[1] );
		const int64_t drained = SJ_FluidDrainVolume( worldDrain, elemMask, maxDrainQ, NULL );
		drainedVolumeQ += drained;
		if( drained == 0 )
		{
			lastNoDrainSimStamp = SJ_FluidGetSimChangeStamp();
			lastNoDrainOrigin = curOrigin;
		}
		else
		{
			lastNoDrainSimStamp = 0xFFFFFFFFu;
		}
	}
}

void idFuncFluidDrain::Event_Activate( idEntity* activator )
{
	( void )activator;
	active = !active;
	lastNoDrainSimStamp = 0xFFFFFFFFu;
	if( active )
	{
		lastThinkTimeMs = gameLocal.time;
		BecomeActive( TH_THINK );
	}
	else
	{
		BecomeInactive( TH_THINK );
	}
}

void idFuncFluidDrain::Event_GetDrainedVolume()
{
	idThread::ReturnFloat( float( drainedVolumeQ ) / float( SJ_FLUID_Q_PER_U3 ) );
}

void idFuncFluidDrain::Save( idSaveGame* savefile ) const
{
	savefile->WriteBounds( localDrainBounds );
	savefile->WriteInt( elemMask );
	savefile->WriteFloat( rateQPerSec );
	savefile->WriteFloat( drainRadius );
	savefile->WriteBool( active );
	WriteInt64Save( savefile, drainedVolumeQ );
	savefile->WriteFloat( accumFracQ );
	savefile->WriteInt( lastThinkTimeMs );
}

void idFuncFluidDrain::Restore( idRestoreGame* savefile )
{
	savefile->ReadBounds( localDrainBounds );
	savefile->ReadInt( elemMask );
	savefile->ReadFloat( rateQPerSec );
	savefile->ReadFloat( drainRadius );
	savefile->ReadBool( active );
	ReadInt64Restore( savefile, drainedVolumeQ );
	savefile->ReadFloat( accumFracQ );
	savefile->ReadInt( lastThinkTimeMs );
	lastNoDrainSimStamp = 0xFFFFFFFFu;
	lastNoDrainOrigin = GetPhysics()->GetOrigin();
}

// ---------------------------------------------------------------------------
// idInfoFluid
// ---------------------------------------------------------------------------

CLASS_DECLARATION( idEntity, idInfoFluid )
	EVENT( EV_Fluid_GetVolume,				idInfoFluid::Event_GetFluidVolume )
	EVENT( EV_InfoFluid_GetVolumeFor,		idInfoFluid::Event_GetFluidVolumeFor )
	EVENT( EV_InfoFluid_GetVolumeInBounds,	idInfoFluid::Event_GetFluidVolumeInBounds )
	EVENT( EV_Fluid_GetBodyId,				idInfoFluid::Event_GetFluidBodyId )
	EVENT( EV_InfoFluid_GetNextBody,		idInfoFluid::Event_GetNextFluidBody )
	EVENT( EV_InfoFluid_GetBodyTotal,		idInfoFluid::Event_GetFluidBodyTotal )
END_CLASS

idInfoFluid::idInfoFluid()
{
}

void idInfoFluid::Spawn()
{
	GetPhysics()->SetContents( 0 );
	Hide();
	BecomeInactive( TH_THINK | TH_PHYSICS | TH_UPDATEVISUALS );
}

void idInfoFluid::Save( idSaveGame* savefile ) const
{
	( void )savefile;
}

void idInfoFluid::Restore( idRestoreGame* savefile )
{
	( void )savefile;
}

static bool ResolveBoundsForFluidQuery( const idEntity* ent, idBounds& outBounds )
{
	if( ent == NULL )
	{
		return false;
	}
	if( ent->IsType( idFuncFluid::Type ) )
	{
		outBounds = static_cast<const idFuncFluid*>( ent )->GetFluidWorldBounds();
		return !outBounds.IsCleared();
	}
	const char* name = ent->GetName();
	if( name[0] != '\0' )
	{
		for( int i = 0; i < g_capturedFluidBrushes.Num(); ++i )
		{
			if( idStr::Icmp( g_capturedFluidBrushes[i].name.c_str(), name ) == 0 )
			{
				outBounds = g_capturedFluidBrushes[i].worldBounds;
				return !outBounds.IsCleared();
			}
		}
	}
	outBounds = ent->GetPhysics()->GetAbsBounds();
	return !outBounds.IsCleared();
}

void idInfoFluid::Event_GetFluidVolume()
{
	idBounds queryBounds;
	queryBounds.Clear();
	for( int i = 0; i < targets.Num(); ++i )
	{
		idEntity* targetEnt = targets[i].GetEntity();
		idBounds tb;
		if( ResolveBoundsForFluidQuery( targetEnt, tb ) )
		{
			queryBounds.AddBounds( tb );
		}
	}
	if( queryBounds.IsCleared() )
	{
		const char* targetName = spawnArgs.GetString( "target", "" );
		if( targetName[0] != '\0' )
		{
			ResolveBoundsForFluidQuery( gameLocal.FindEntity( targetName ), queryBounds );
		}
	}
	if( queryBounds.IsCleared() )
	{
		queryBounds = GetPhysics()->GetAbsBounds();
	}
	if( queryBounds.IsCleared() )
	{
		idThread::ReturnFloat( 0.0f );
		return;
	}
	const int64_t volQ = SJ_FluidGetVolumeInBounds( queryBounds, -1, NULL );
	idThread::ReturnFloat( float( volQ ) / float( SJ_FLUID_Q_PER_U3 ) );
}

void idInfoFluid::Event_GetFluidVolumeFor( const char* entName )
{
	if( entName == NULL || entName[0] == '\0' )
	{
		idThread::ReturnFloat( 0.0f );
		return;
	}

	idBounds queryBounds;
	queryBounds.Clear();
	idEntity* ent = gameLocal.FindEntity( entName );
	if( !ResolveBoundsForFluidQuery( ent, queryBounds ) )
	{
		for( int i = 0; i < g_capturedFluidBrushes.Num(); ++i )
		{
			if( idStr::Icmp( g_capturedFluidBrushes[i].name.c_str(), entName ) == 0 )
			{
				queryBounds = g_capturedFluidBrushes[i].worldBounds;
				break;
			}
		}
	}
	if( queryBounds.IsCleared() )
	{
		idThread::ReturnFloat( 0.0f );
		return;
	}
	const int64_t volQ = SJ_FluidGetVolumeInBounds( queryBounds, -1, NULL );
	idThread::ReturnFloat( float( volQ ) / float( SJ_FLUID_Q_PER_U3 ) );
}

void idInfoFluid::Event_GetFluidVolumeInBounds( const idVec3& mins, const idVec3& maxs )
{
	idBounds b( mins, maxs );
	const int64_t volQ = SJ_FluidGetVolumeInBounds( b, -1, NULL );
	idThread::ReturnFloat( float( volQ ) / float( SJ_FLUID_Q_PER_U3 ) );
}

void idInfoFluid::Event_GetFluidBodyId()
{
	idBounds queryBounds;
	queryBounds.Clear();
	for( int i = 0; i < targets.Num(); ++i )
	{
		idBounds tb;
		if( ResolveBoundsForFluidQuery( targets[i].GetEntity(), tb ) )
		{
			queryBounds.AddBounds( tb );
		}
	}
	if( queryBounds.IsCleared() )
	{
		queryBounds = GetPhysics()->GetAbsBounds();
	}
	if( queryBounds.IsCleared() )
	{
		idThread::ReturnFloat( 0.0f );
		return;
	}
	uint32_t bodyId = 0u;
	SJ_FluidGetVolumeInBounds( queryBounds, -1, &bodyId );
	idThread::ReturnFloat( float( bodyId ) );
}

void idInfoFluid::Event_GetNextFluidBody( float afterBodyId, float elemFilter )
{
	const uint32_t afterId = ( afterBodyId > 0.0f ) ? static_cast<uint32_t>( afterBodyId ) : 0u;
	const int filter = static_cast<int>( elemFilter );
	const uint32_t nextId = SJ_FluidGetNextBodyId( afterId, filter );
	idThread::ReturnFloat( float( nextId ) );
}

void idInfoFluid::Event_GetFluidBodyTotal( float bodyId )
{
	if( bodyId <= 0.0f )
	{
		idThread::ReturnFloat( 0.0f );
		return;
	}
	sjFluidBodyInfo_t info;
	if( !SJ_FluidGetBodyInfo( static_cast<uint32_t>( bodyId ), info ) )
	{
		idThread::ReturnFloat( 0.0f );
		return;
	}
	idThread::ReturnFloat( float( info.totalVolumeQ ) / float( SJ_FLUID_Q_PER_U3 ) );
}
