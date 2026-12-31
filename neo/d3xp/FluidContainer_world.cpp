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

#include <cmath>
#include <cfloat>
#include <algorithm>
#include "Game_local.h"
#include "FluidContainer_local.h"
#include "physics/Physics_SJWorld.h"
#include "physics/Physics_SJLight.h"

namespace
{
struct sjContainerGlassShard_t
{
	bool					active		= false;
	int						spawnTimeMs	= 0;
	idClipModel*			clip		= NULL;
	idPhysics_RigidBody*	phys		= NULL;
	float					halfSize	= 1.5f;
};

sjSpillParcel_t			g_spillParcels[SJ_CONTAINER_MAX_SPILL_PARCELS];
int						g_activeSpillParcelCount = 0;
idList<idFluidContainer*> g_liveContainers;
sjContainerGlassShard_t	g_glassShards[SJ_CONTAINER_MAX_GLASS_SHARDS];
int						g_activeGlassShardCount = 0;
idRenderModel*			g_glassShardModel = NULL;
renderEntity_t			g_glassShardRE = {};
qhandle_t				g_glassShardDefHandle = -1;
const idMaterial*		g_glassShardMat = NULL;

void RetireGlassShard( sjContainerGlassShard_t& shard )
{
	if( shard.active && g_activeGlassShardCount > 0 )
	{
		--g_activeGlassShardCount;
	}
	if( shard.phys != NULL )
	{
		SJ_ReleaseLightRigidBody( shard.phys );
		shard.phys->UnlinkClip();
		shard.phys->ClearSelf();
		delete shard.phys;
		shard.phys = NULL;
		shard.clip = NULL;	// ~idPhysics_RigidBody deletes its clipModel
	}
	else if( shard.clip != NULL )
	{
		shard.clip->Unlink();
		delete shard.clip;
		shard.clip = NULL;
	}
	shard.active = false;
	shard.spawnTimeMs = 0;
}

void FreeGlassShardRenderDef()
{
	if( g_glassShardDefHandle >= 0 && gameRenderWorld != NULL )
	{
		gameRenderWorld->FreeEntityDef( g_glassShardDefHandle );
	}
	g_glassShardDefHandle = -1;

	if( g_glassShardModel != NULL && renderModelManager != NULL )
	{
		renderModelManager->FreeModel( g_glassShardModel );
	}
	g_glassShardModel = NULL;
	memset( &g_glassShardRE, 0, sizeof( g_glassShardRE ) );
}

void SetDrawVertBasis( idDrawVert& dv, const idVec3& normal )
{
	idVec3 n = normal;
	if( !std::isfinite( n.x ) || !std::isfinite( n.y ) || !std::isfinite( n.z ) || n.Normalize() <= 1.0e-6f )
	{
		n.Set( 0.0f, 0.0f, 1.0f );
	}
	dv.SetNormal( n );

	idVec3 tang( 1.0f, 0.0f, 0.0f );
	if( idMath::Fabs( n.x ) <= 0.99f )
	{
		tang -= n * ( n * tang );
	}
	if( idMath::Fabs( n.x ) > 0.99f || tang.Normalize() <= 1.0e-4f )
	{
		tang.Set( 0.0f, 1.0f, 0.0f );
		tang -= n * ( n * tang );
		if( tang.Normalize() <= 1.0e-6f )
		{
			tang.Set( 0.0f, 1.0f, 0.0f );
		}
	}
	idVec3 bitang = n.Cross( tang );
	if( bitang.Normalize() <= 1.0e-6f )
	{
		bitang.Set( 0.0f, 1.0f, 0.0f );
	}
	dv.SetTangent( tang );
	dv.SetBiTangent( bitang );
}
} // namespace

void FC_RegisterLiveContainer( idFluidContainer* container )
{
	if( container != NULL )
	{
		if( g_liveContainers.AddUnique( container ) >= 0 && g_liveContainers.Num() > 1 )
		{
			std::sort( g_liveContainers.Ptr(), g_liveContainers.Ptr() + g_liveContainers.Num(),
				[]( const idFluidContainer* a, const idFluidContainer* b )
				{
					const int ea = ( a != NULL ) ? a->entityNumber : INT_MAX;
					const int eb = ( b != NULL ) ? b->entityNumber : INT_MAX;
					return ea < eb;
				} );
		}
	}
}

void FC_UnregisterLiveContainer( idFluidContainer* container )
{
	if( container != NULL )
	{
		g_liveContainers.Remove( container );
	}
}

int64_t FC_InjectFluidWithFallback( const idVec3& pos, const idVec3& normal, sjFluidElement_t elem, int64_t volumeQ, const idVec3& vel )
{
	if( volumeQ <= 0 )
	{
		return 0;
	}

	int64_t remaining = volumeQ;
	remaining -= SJ_FluidInjectVolume( pos, elem, remaining, vel );

	if( remaining > 0 )
	{
		idVec3 safeNormal = normal;
		if( safeNormal.Normalize() <= 1.0e-4f )
		{
			safeNormal.Set( 0.0f, 0.0f, 1.0f );
		}
		const idVec3 offsetPos = pos + safeNormal * 8.0f + idVec3( 0.0f, 0.0f, 8.0f );
		remaining -= SJ_FluidInjectVolume( offsetPos, elem, remaining, vel );
	}

	if( remaining > 0 )
	{
		const idVec3 upPos = pos + idVec3( 0.0f, 0.0f, 8.0f );
		remaining -= SJ_FluidInjectVolume( upPos, elem, remaining, vel );
	}

	if( remaining > 0 )
	{
		static const float kRingZ[2] = { 8.0f, 24.0f };
		static const float kRingOff[8][2] =
		{
			{  16.0f,   0.0f }, { -16.0f,   0.0f }, {  0.0f,  16.0f }, {   0.0f, -16.0f },
			{  16.0f,  16.0f }, { -16.0f,  16.0f }, { 16.0f, -16.0f }, { -16.0f, -16.0f }
		};
		for( int zIdx = 0; zIdx < 2 && remaining > 0; ++zIdx )
		{
			for( int rIdx = 0; rIdx < 8 && remaining > 0; ++rIdx )
			{
				const idVec3 probePos = pos + idVec3( kRingOff[rIdx][0], kRingOff[rIdx][1], kRingZ[zIdx] );
				remaining -= SJ_FluidInjectVolume( probePos, elem, remaining, vel );
			}
		}
	}

	if( remaining > 0 )
	{
		static const float kWideZ[3] = { 8.0f, 24.0f, 40.0f };
		static const float kWideRadii[2] = { 32.0f, 48.0f };
		static const float kDirs[8][2] =
		{
			{  1.0f,  0.0f }, { -1.0f,  0.0f }, {  0.0f,  1.0f }, {  0.0f, -1.0f },
			{  1.0f,  1.0f }, { -1.0f,  1.0f }, {  1.0f, -1.0f }, { -1.0f, -1.0f }
		};
		for( int radIdx = 0; radIdx < 2 && remaining > 0; ++radIdx )
		{
			const float scale = kWideRadii[radIdx];
			for( int zIdx = 0; zIdx < 3 && remaining > 0; ++zIdx )
			{
				for( int dIdx = 0; dIdx < 8 && remaining > 0; ++dIdx )
				{
					const idVec3 probePos = pos + idVec3( kDirs[dIdx][0] * scale, kDirs[dIdx][1] * scale, kWideZ[zIdx] );
					remaining -= SJ_FluidInjectVolume( probePos, elem, remaining, vel );
				}
			}
		}
	}

	return volumeQ - remaining;
}

static int64_t DepositParcelToFluidGrid( const idVec3& pos, const idVec3& normal, const sjSpillParcel_t& parcel )
{
	return FC_InjectFluidWithFallback( pos, normal, parcel.element, parcel.volumeQ, parcel.vel * 0.25f );
}

void FC_SpawnOrCoalesceSpillParcel(
	sjFluidElement_t elem,
	int64_t volQ,
	const idVec3& pos,
	const idVec3& vel,
	bool burning,
	const idEntity* sourceEnt )
{
	if( volQ <= 0 || elem < 0 || elem >= SJ_NUM_LIQUID_ELEMS )
	{
		return;
	}

	// Coalesce into a freshly emitted nearby parcel of matching element/fire state to stay well under the pool cap.
	for( int i = 0; i < SJ_CONTAINER_MAX_SPILL_PARCELS; ++i )
	{
		sjSpillParcel_t& p = g_spillParcels[i];
		if( p.active && p.element == elem && p.burning == burning && p.ageMs <= 32 )
		{
			if( ( p.pos - pos ).LengthSqr() <= ( 6.0f * 6.0f ) )
			{
				p.volumeQ += volQ;
				return;
			}
		}
	}

	int freeIdx = -1;
	int nearestMatchIdx = -1;
	float nearestMatchDistSqr = FLT_MAX;
	for( int i = 0; i < SJ_CONTAINER_MAX_SPILL_PARCELS; ++i )
	{
		const sjSpillParcel_t& p = g_spillParcels[i];
		if( !p.active )
		{
			if( freeIdx < 0 )
			{
				freeIdx = i;
			}
		}
		else if( p.element == elem )
		{
			const float d2 = ( p.pos - pos ).LengthSqr();
			if( d2 < nearestMatchDistSqr )
			{
				nearestMatchDistSqr = d2;
				nearestMatchIdx = i;
			}
		}
	}

	if( freeIdx >= 0 )
	{
		sjSpillParcel_t& p = g_spillParcels[freeIdx];
		p.active = true;
		++g_activeSpillParcelCount;
		p.burning = burning;
		p.element = elem;
		p.volumeQ = volQ;
		p.pos = pos;
		p.vel = vel;
		p.ageMs = 0;
		p.sourceEntityNum = ( sourceEnt != NULL ) ? sourceEnt->entityNumber : ENTITYNUM_NONE;
		p.sourceSpawnId = ( sourceEnt != NULL && sourceEnt->entityNumber >= 0 && sourceEnt->entityNumber < ENTITYNUM_WORLD )
			? static_cast<uint32_t>( gameLocal.GetSpawnId( sourceEnt ) )
			: 0u;
		return;
	}

	if( nearestMatchIdx >= 0 && nearestMatchDistSqr <= ( 48.0f * 48.0f ) )
	{
		sjSpillParcel_t& p = g_spillParcels[nearestMatchIdx];
		p.volumeQ += volQ;
		p.burning = p.burning || burning;
		return;
	}

	int oldestIdx = 0;
	int oldestAge = -1;
	for( int i = 0; i < SJ_CONTAINER_MAX_SPILL_PARCELS; ++i )
	{
		if( g_spillParcels[i].active && g_spillParcels[i].ageMs > oldestAge )
		{
			oldestAge = g_spillParcels[i].ageMs;
			oldestIdx = i;
		}
	}
	sjSpillParcel_t& evicted = g_spillParcels[oldestIdx];
	if( evicted.active && evicted.volumeQ > 0 )
	{
		DepositParcelToFluidGrid( evicted.pos, idVec3( 0.0f, 0.0f, 1.0f ), evicted );
		if( evicted.burning || evicted.element == SJ_ELEM_LAVA )
		{
			SJ_FluidTriggerStimulus( evicted.pos, 24.0f, SJ_STIM_FIRE );
		}
	}
	evicted.active = true;
	evicted.burning = burning;
	evicted.element = elem;
	evicted.volumeQ = volQ;
	evicted.pos = pos;
	evicted.vel = vel;
	evicted.ageMs = 0;
	evicted.sourceEntityNum = ( sourceEnt != NULL ) ? sourceEnt->entityNumber : ENTITYNUM_NONE;
	evicted.sourceSpawnId = ( sourceEnt != NULL && sourceEnt->entityNumber >= 0 && sourceEnt->entityNumber < ENTITYNUM_WORLD )
		? static_cast<uint32_t>( gameLocal.GetSpawnId( sourceEnt ) )
		: 0u;
	if( g_activeSpillParcelCount < SJ_CONTAINER_MAX_SPILL_PARCELS )
	{
		int cnt = 0;
		for( int i = 0; i < SJ_CONTAINER_MAX_SPILL_PARCELS; ++i )
		{
			if( g_spillParcels[i].active )
			{
				++cnt;
			}
		}
		g_activeSpillParcelCount = cnt;
	}
}

void FC_ApplyFluidSplashHazardToActor(
	idEntity* hitEnt,
	sjFluidElement_t elem,
	bool isBurning,
	int64_t volumeQ,
	const idVec3& dir,
	idEntity* inflictor,
	idEntity* attackerEnt )
{
	if( hitEnt == NULL || !hitEnt->IsType( idActor::Type ) || elem < 0 || elem >= SJ_NUM_LIQUID_ELEMS )
	{
		return;
	}

	sjFluidSample_t sample;
	sample.hasSpan = true;
	sample.topElement = elem;
	sample.dominantElement = elem;
	sample.elementAtPoint = elem;
	sample.submersionDepth = 8.0f;
	sample.wetness = 1.0f;
	sample.isBurning = isBurning;
	SJ_FluidApplyEntityCoat( hitEnt, sample, gameLocal.time );

	const sjFluidElementSpec_t& spec = SJ_FluidGetElementSpec( elem );
	if( ( spec.dpsWaist <= 0.0f && !isBurning ) || common->IsClient() )
	{
		return;
	}

	if( hitEnt->IsType( idPlayer::Type ) )
	{
		const idPlayer* player = static_cast<const idPlayer*>( hitEnt );
		if( player->godmode || player->noclip || player->spectating || player->PowerUpActive( INVULNERABILITY ) )
		{
			return;
		}
	}

	const char* dmgDefName = "damage_fluidHazard";
	const idDict* dmgDef = gameLocal.FindEntityDefDict( dmgDefName, false );
	if( dmgDef == NULL )
	{
		dmgDefName = "damage_noair";
		dmgDef = gameLocal.FindEntityDefDict( dmgDefName, false );
	}
	if( dmgDef == NULL )
	{
		return;
	}

	const float baseDmg = Max( 1.0f, dmgDef->GetFloat( "damage", "1" ) );
	const float splashRatio = idMath::ClampFloat( 0.1f, 1.0f, float( double( volumeQ ) / double( SJ_FLUID_Q_PER_GALLON / 4 ) ) );
	const float dps = spec.dpsWaist + ( isBurning ? 15.0f : 0.0f );
	const float dmgAmount = Max( 1.0f, dps * 0.25f * splashRatio );
	const float dmgScale = dmgAmount / baseDmg;

	idVec3 safeDir = dir;
	if( safeDir.Normalize() <= 1.0e-4f )
	{
		safeDir.Set( 0.0f, 0.0f, -1.0f );
	}
	hitEnt->Damage( inflictor, attackerEnt, safeDir, dmgDefName, dmgScale, INVALID_JOINT );
}

static const idMaterial* GetGlassShardMaterial()
{
	if( g_glassShardMat != NULL && !( g_glassShardMat->IsImplicit() && g_glassShardMat->GetState() == DS_DEFAULTED ) )
	{
		return g_glassShardMat;
	}
	if( declManager == NULL )
	{
		return NULL;
	}

	static const char* const glassShardMatText =
		"material _sj_glass_shard\n"
		"{\n"
		"\ttranslucent\n"
		"\tnonsolid\n"
		"\tnoShadows\n"
		"\tnoSelfShadow\n"
		"\ttwoSided\n"
		"\t{\n"
		"\t\tblend\tblend\n"
		"\t\tmap\t_white\n"
		"\t\tvertexColor\n"
		"\t}\n"
		"\t{\n"
		"\t\tblend\tadd\n"
		"\t\tcubeMap\tenv/gen2\n"
		"\t\ttexgen\treflect\n"
		"\t\trgb\t0.18\n"
		"\t}\n"
		"}\n";

	const char* const name = "_sj_glass_shard";
	const idMaterial* existing = declManager->FindMaterial( name, false );
	if( existing == NULL )
	{
		const idDecl* decl = declManager->FindDeclWithoutParsing( DECL_MATERIAL, name, true );
		if( decl == NULL )
		{
			const int count = declManager->GetNumDecls( DECL_MATERIAL );
			if( count > 0 )
			{
				decl = declManager->DeclByIndex( DECL_MATERIAL, count - 1, false );
			}
		}
		if( decl != NULL && idStr::Icmp( decl->GetName(), name ) == 0 )
		{
			idDecl* mutableDecl = const_cast<idDecl*>( decl );
			mutableDecl->SetText( glassShardMatText );
			mutableDecl->Invalidate();
			existing = static_cast<const idMaterial*>( declManager->FindType( DECL_MATERIAL, name, false ) );
		}
		if( existing == NULL )
		{
			existing = declManager->FindMaterial( name, true );
		}
	}
	if( existing != NULL && existing->IsImplicit() && existing->GetState() == DS_DEFAULTED )
	{
		idDecl* mutableDecl = const_cast<idDecl*>( static_cast<const idDecl*>( existing ) );
		mutableDecl->SetText( glassShardMatText );
		mutableDecl->Invalidate();
		mutableDecl->EnsureNotPurged();
		existing = declManager->FindMaterial( name, true );
	}
	if( existing == NULL )
	{
		existing = declManager->FindMaterial( "_default", true );
	}
	g_glassShardMat = existing;
	return g_glassShardMat;
}

static void UpdateGlassShardRenderModel()
{
	int activeCount = 0;
	for( int i = 0; i < SJ_CONTAINER_MAX_GLASS_SHARDS; ++i )
	{
		if( g_glassShards[i].active && g_glassShards[i].phys != NULL )
		{
			++activeCount;
		}
	}

	if( activeCount <= 0 )
	{
		FreeGlassShardRenderDef();
		return;
	}
	if( gameRenderWorld == NULL || renderModelManager == NULL || declManager == NULL )
	{
		return;
	}

	const idMaterial* mat = GetGlassShardMaterial();
	if( mat == NULL )
	{
		FreeGlassShardRenderDef();
		return;
	}

	if( g_glassShardModel == NULL )
	{
		g_glassShardModel = renderModelManager->AllocModel();
	}
	g_glassShardModel->InitEmpty( "_sj_container_glass_shards" );

	// 6-vertex, 8-triangle octahedron per shard.
	constexpr int kVertsPerShard = 6;
	constexpr int kIdxPerShard = 24;
	srfTriangles_t* tris = g_glassShardModel->AllocSurfaceTriangles( activeCount * kVertsPerShard, activeCount * kIdxPerShard );

	static const idVec3 kUnitVerts[kVertsPerShard] =
	{
		idVec3(  0.0f,  0.0f,  1.0f ),
		idVec3(  1.0f,  0.0f,  0.0f ),
		idVec3(  0.0f,  1.0f,  0.0f ),
		idVec3( -1.0f,  0.0f,  0.0f ),
		idVec3(  0.0f, -1.0f,  0.0f ),
		idVec3(  0.0f,  0.0f, -1.0f )
	};
	// CW front-face winding so (c - a) x (b - a) points strictly outward from octahedron center.
	static const int kOctaTris[8][3] =
	{
		{ 0, 2, 1 }, { 0, 3, 2 }, { 0, 4, 3 }, { 0, 1, 4 },
		{ 5, 1, 2 }, { 5, 2, 3 }, { 5, 3, 4 }, { 5, 4, 1 }
	};

	int vBase = 0;
	int iBase = 0;
	for( int s = 0; s < SJ_CONTAINER_MAX_GLASS_SHARDS; ++s )
	{
		const sjContainerGlassShard_t& shard = g_glassShards[s];
		if( !shard.active || shard.phys == NULL )
		{
			continue;
		}
		const idVec3 org = shard.phys->GetOrigin();
		const idMat3& ax = shard.phys->GetAxis();
		const float r = shard.halfSize;

		for( int v = 0; v < kVertsPerShard; ++v )
		{
			const idVec3 worldN = kUnitVerts[v] * ax;
			idDrawVert& dv = tris->verts[vBase + v];
			dv.Clear();
			dv.xyz = org + worldN * r;
			dv.SetTexCoord( 0.5f + 0.5f * kUnitVerts[v].x, 0.5f + 0.5f * kUnitVerts[v].y );
			SetDrawVertBasis( dv, worldN );
			dv.color[0] = 220;
			dv.color[1] = 240;
			dv.color[2] = 255;
			dv.color[3] = 220;
		}

		for( int t = 0; t < 8; ++t )
		{
			tris->indexes[iBase + t * 3 + 0] = static_cast<triIndex_t>( vBase + kOctaTris[t][0] );
			tris->indexes[iBase + t * 3 + 1] = static_cast<triIndex_t>( vBase + kOctaTris[t][1] );
			tris->indexes[iBase + t * 3 + 2] = static_cast<triIndex_t>( vBase + kOctaTris[t][2] );
		}

		vBase += kVertsPerShard;
		iBase += kIdxPerShard;
	}

	tris->numVerts = vBase;
	tris->numIndexes = iBase;
	tris->tangentsCalculated = true;
	SIMDProcessor->MinMax( tris->bounds[0], tris->bounds[1], tris->verts, tris->numVerts );

	modelSurface_t surf = {};
	surf.id = 0;
	surf.shader = mat;
	surf.geometry = tris;
	g_glassShardModel->AddSurface( surf );
	g_glassShardModel->FinishSurfaces( false );

	memset( &g_glassShardRE, 0, sizeof( g_glassShardRE ) );
	g_glassShardRE.hModel = g_glassShardModel;
	g_glassShardRE.origin = vec3_origin;
	g_glassShardRE.axis = mat3_identity;
	g_glassShardRE.bounds = g_glassShardModel->Bounds();
	g_glassShardRE.noShadow = true;
	g_glassShardRE.noSelfShadow = true;
	g_glassShardRE.entityFlags = RE_FLAG_DEBRIS_PIECE | RE_FLAG_NO_STATIC_SHADOW_CACHE;
	g_glassShardRE.shaderParms[SHADERPARM_RED] = 1.0f;
	g_glassShardRE.shaderParms[SHADERPARM_GREEN] = 1.0f;
	g_glassShardRE.shaderParms[SHADERPARM_BLUE] = 1.0f;
	g_glassShardRE.shaderParms[SHADERPARM_ALPHA] = 1.0f;

	if( g_glassShardDefHandle < 0 )
	{
		g_glassShardRE.forceUpdate = 0;
		g_glassShardDefHandle = gameRenderWorld->AddEntityDef( &g_glassShardRE );
	}
	else
	{
		g_glassShardRE.forceUpdate = 1;
		gameRenderWorld->UpdateEntityDef( g_glassShardDefHandle, &g_glassShardRE );
		g_glassShardRE.forceUpdate = 0;
	}
}

void FC_SpawnGlassShards( const idVec3& impactPos, const idVec3& impactNormal )
{
	if( gameLocal.world == NULL || gameLocal.GameState() != GAMESTATE_ACTIVE )
	{
		return;
	}

	idVec3 safeNormal = impactNormal;
	if( safeNormal.Normalize() <= 1.0e-4f )
	{
		safeNormal.Set( 0.0f, 0.0f, 1.0f );
	}

	constexpr int kSpawnCount = 6;
	constexpr float kHalfSize = 1.5f;
	const idTraceModel shardTrm( idBounds( idVec3( -kHalfSize, -kHalfSize, -kHalfSize ), idVec3( kHalfSize, kHalfSize, kHalfSize ) ) );

	for( int k = 0; k < kSpawnCount; ++k )
	{
		int slot = -1;
		int oldestIdx = 0;
		int oldestTime = INT_MAX;
		for( int i = 0; i < SJ_CONTAINER_MAX_GLASS_SHARDS; ++i )
		{
			if( !g_glassShards[i].active )
			{
				slot = i;
				break;
			}
			if( g_glassShards[i].spawnTimeMs < oldestTime )
			{
				oldestTime = g_glassShards[i].spawnTimeMs;
				oldestIdx = i;
			}
		}
		if( slot < 0 )
		{
			slot = oldestIdx;
			RetireGlassShard( g_glassShards[slot] );
		}

		const float ang = idMath::TWO_PI * ( float( k ) / float( kSpawnCount ) );
		const idVec3 radialDir( std::cos( ang ), std::sin( ang ), 0.0f );
		const idVec3 shardOrigin = impactPos + safeNormal * 2.0f + radialDir * 3.0f + idVec3( 0.0f, 0.0f, 2.0f );
		const idVec3 burstVel = safeNormal * 80.0f + radialDir * 115.0f + idVec3( 0.0f, 0.0f, 75.0f + 20.0f * float( k % 3 ) );

		idPhysics_RigidBody* phys = new idPhysics_RigidBody();
		idClipModel* clip = new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( shardTrm );
		phys->SetSelf( gameLocal.world );
		phys->SetClipModel( clip, 0.25f, 10000 + slot );
		clip->Unlink(); // retire the id=0 sjClips slot created inside SetClipModel
		clip->Link( gameLocal.clip, gameLocal.world, 10000 + slot, shardOrigin, mat3_identity );
		phys->SetMass( 0.25f );
		phys->SetContents( 0 );
		phys->SetClipMask( MASK_SOLID );
		phys->SetGravity( gameLocal.GetGravity() );
		phys->SetOriginAndAxis( shardOrigin, mat3_identity );
		phys->SetLinearVelocity( burstVel );
		phys->SetWorldAngularVelocity( idVec3( 6.0f * radialDir.y, 6.0f * radialDir.x, 4.0f ) );
		phys->Activate();

		sjContainerGlassShard_t& shard = g_glassShards[slot];
		shard.active = true;
		++g_activeGlassShardCount;
		shard.spawnTimeMs = gameLocal.time;
		shard.clip = clip;
		shard.phys = phys;
		shard.halfSize = kHalfSize;
	}

	UpdateGlassShardRenderModel();
}

// ---------------------------------------------------------------------------
// idFuncFluidScale
// ---------------------------------------------------------------------------

const idEventDef EV_Scale_GetMeasuredVolume( "getMeasuredVolume", NULL, 'f' );
const idEventDef EV_Scale_GetMeasuredWeight( "getMeasuredWeight", NULL, 'f' );

CLASS_DECLARATION( idEntity, idFuncFluidScale )
	EVENT( EV_Scale_GetMeasuredVolume,	idFuncFluidScale::Event_GetMeasuredVolume )
	EVENT( EV_Scale_GetMeasuredWeight,	idFuncFluidScale::Event_GetMeasuredWeight )
END_CLASS

idFuncFluidScale::idFuncFluidScale() :
	requiredElement( -1 ),
	minVolumeQ( 0 ),
	minFillFraction( 0.75f ),
	minWeightLb( 0.0f ),
	repeatable( true ),
	fireOnUnsatisfy( false ),
	satisfied( false ),
	hasFiredOnce( false ),
	measuredVolumeQ( 0 ),
	measuredWeightLb( 0.0f ),
	nextEvalTimeMs( 0 )
{
	senseLocalBounds.Clear();
}

idFuncFluidScale::~idFuncFluidScale()
{
}

void idFuncFluidScale::Spawn()
{
	SJ_ContainerRegisterImplicitEntityDefs();

	const char* elemStr = spawnArgs.GetString( "element", "" );
	if( elemStr[0] == '\0' || idStr::Icmp( elemStr, "any" ) == 0 || idStr::Icmp( elemStr, "all" ) == 0 )
	{
		requiredElement = -1;
	}
	else
	{
		const sjFluidElement_t foundElem = SJ_FluidFindElementByName( elemStr );
		if( foundElem == SJ_ELEM_NONE )
		{
			gameLocal.Warning( "func_fluid_scale '%s': unknown fluid element '%s', treating as any", GetName(), elemStr );
			requiredElement = -1;
		}
		else
		{
			requiredElement = static_cast<int>( foundElem );
		}
	}

	minFillFraction = idMath::ClampFloat( 0.0f, 1.0f, spawnArgs.GetFloat( "min_fill_pct", "0.75" ) );
	if( spawnArgs.FindKey( "min_volume_q" ) != NULL )
	{
		minVolumeQ = Max<int64_t>( 0, static_cast<int64_t>( spawnArgs.GetFloat( "min_volume_q", "0" ) + 0.5f ) );
	}
	else if( spawnArgs.FindKey( "min_gal" ) != NULL )
	{
		minVolumeQ = Max<int64_t>( 0, static_cast<int64_t>( spawnArgs.GetFloat( "min_gal", "0" ) * float( SJ_FLUID_Q_PER_GALLON ) + 0.5f ) );
	}
	else
	{
		minVolumeQ = 0;
	}
	minWeightLb = Max( 0.0f, spawnArgs.GetFloat( "min_weight_lb", "0" ) );
	if( requiredElement < 0 && minVolumeQ <= 0 && minWeightLb > 0.0f )
	{
		bool authoredFillPct = false;
		const idMapFile* loadedMap = gameLocal.GetLoadedMap();
		const idMapEntity* mapEnt = ( loadedMap != NULL && GetName()[0] != '\0' ) ? loadedMap->FindEntity( GetName() ) : NULL;
		if( mapEnt != NULL )
		{
			authoredFillPct = ( mapEnt->epairs.FindKey( "min_fill_pct" ) != NULL );
		}
		else
		{
			const idDeclEntityDef* def = gameLocal.FindEntityDef( GetEntityDefName(), false );
			const float defFill = ( def != NULL ) ? def->dict.GetFloat( "min_fill_pct", "0.75" ) : 0.75f;
			authoredFillPct = ( idMath::Fabs( minFillFraction - defFill ) > 1.0e-5f );
		}
		if( !authoredFillPct )
		{
			minFillFraction = 0.0f;
		}
	}
	repeatable = spawnArgs.GetBool( "repeatable", "1" );
	fireOnUnsatisfy = spawnArgs.GetBool( "fire_on_unsatisfy", "0" );

	if( spawnArgs.GetBool( "nonsolid", "0" ) || spawnArgs.GetBool( "trigger", "0" ) )
	{
		GetPhysics()->SetContents( CONTENTS_TRIGGER );
	}

	idVec3 size;
	if( spawnArgs.GetVector( "size", "0 0 0", size ) && size.x > 0.0f && size.y > 0.0f && size.z > 0.0f )
	{
		senseLocalBounds = idBounds( idVec3( -0.5f * size.x, -0.5f * size.y, 0.0f ), idVec3( 0.5f * size.x, 0.5f * size.y, size.z ) );
		if( size.z < 16.0f || ( GetPhysics()->GetContents() & ( CONTENTS_SOLID | CONTENTS_BODY | CONTENTS_MOVEABLECLIP ) ) != 0 )
		{
			senseLocalBounds[1].z += 24.0f;
		}
	}
	else
	{
		const idBounds b = GetPhysics()->GetBounds();
		if( !b.IsCleared() && b.GetVolume() > 0.0f )
		{
			senseLocalBounds = b;
			if( ( senseLocalBounds[1].z - senseLocalBounds[0].z ) < 16.0f || ( GetPhysics()->GetContents() & ( CONTENTS_SOLID | CONTENTS_BODY | CONTENTS_MOVEABLECLIP ) ) != 0 )
			{
				senseLocalBounds[1].z += 24.0f;
			}
		}
		else
		{
			GetPhysics()->SetContents( CONTENTS_TRIGGER );
			senseLocalBounds = idBounds( idVec3( -24.0f, -24.0f, -4.0f ), idVec3( 24.0f, 24.0f, 32.0f ) );
		}
	}

	satisfied = false;
	hasFiredOnce = false;
	measuredVolumeQ = 0;
	measuredWeightLb = 0.0f;
	nextEvalTimeMs = gameLocal.time;

	fl.neverDormant = true;
	BecomeActive( TH_THINK );
}

void idFuncFluidScale::Save( idSaveGame* savefile ) const
{
	savefile->WriteBounds( senseLocalBounds );
	savefile->WriteInt( requiredElement );
	FC_WriteInt64Save( savefile, minVolumeQ );
	savefile->WriteFloat( minFillFraction );
	savefile->WriteFloat( minWeightLb );
	savefile->WriteBool( repeatable );
	savefile->WriteBool( fireOnUnsatisfy );
	savefile->WriteBool( satisfied );
	savefile->WriteBool( hasFiredOnce );
	FC_WriteInt64Save( savefile, measuredVolumeQ );
	savefile->WriteFloat( measuredWeightLb );
	savefile->WriteInt( nextEvalTimeMs );
}

void idFuncFluidScale::Restore( idRestoreGame* savefile )
{
	savefile->ReadBounds( senseLocalBounds );
	savefile->ReadInt( requiredElement );
	FC_ReadInt64Restore( savefile, minVolumeQ );
	savefile->ReadFloat( minFillFraction );
	savefile->ReadFloat( minWeightLb );
	savefile->ReadBool( repeatable );
	savefile->ReadBool( fireOnUnsatisfy );
	savefile->ReadBool( satisfied );
	savefile->ReadBool( hasFiredOnce );
	FC_ReadInt64Restore( savefile, measuredVolumeQ );
	savefile->ReadFloat( measuredWeightLb );
	savefile->ReadInt( nextEvalTimeMs );
}

void idFuncFluidScale::Think()
{
	if( gameLocal.time >= nextEvalTimeMs )
	{
		nextEvalTimeMs = gameLocal.time + 100;
		EvaluateNow();
	}
}

void idFuncFluidScale::WriteRecord( idRecordOut& rec, const recordFrame_t& frame ) const
{
	idEntity::WriteRecord( rec, frame );
	rec.BeginSection( RECORD_SECTION_FLUID_SCALE, RECORD_VERSION_FLUID_SCALE );
	FLUID_SCALE_RECORD_SCHEMA( SCHEMA_RECORD_DIFF, ( *this ) )
	FLUID_SCALE_RECORD_SCHEMA( SCHEMA_RECORD_WRITE, ( *this ) )
	rec.EndSection();
}

recordApply_t idFuncFluidScale::ApplyRecord( idRecordIn& rec, const recordFrame_t& frame )
{
	const recordApply_t res = idEntity::ApplyRecord( rec, frame );
	if( res != RECORD_APPLIED || !rec.BeginSection( RECORD_SECTION_FLUID_SCALE ) )
	{
		return res;
	}
	FLUID_SCALE_RECORD_SCHEMA( SCHEMA_RECORD_READ, ( *this ) )
	rec.EndSection();
	return rec.good ? RECORD_APPLIED : RECORD_INVALID;
}

bool idFuncFluidScale::CheckRecordSection( idRecordIn& rec )
{
	FLUID_SCALE_RECORD_SCHEMA( SCHEMA_RECORD_CHECK, idFuncFluidScale )
	return rec.good;
}

void idFuncFluidScale::WriteRecordPuzzleState( idRecordOut& rec ) const
{
	rec.WriteByte( ( satisfied ? 1 : 0 ) | ( hasFiredOnce ? 2 : 0 ) );
}

bool idFuncFluidScale::ApplyRecordPuzzleState( idRecordIn& rec )
{
	byte flags = 0;
	if( !rec.ReadByte( flags ) || ( flags & ~3 ) != 0 )
	{
		return false;
	}
	satisfied = ( flags & 1 ) != 0;
	hasFiredOnce = ( flags & 2 ) != 0;
	return true;
}

bool idFuncFluidScale::CheckRecordPuzzleState( idRecordIn& rec )
{
	byte flags = 0;
	return rec.ReadByte( flags ) && ( flags & ~3 ) == 0;
}

bool idFuncFluidScale::EvaluateNow()
{
	measuredVolumeQ = 0;
	measuredWeightLb = 0.0f;

	if( gameLocal.GameState() != GAMESTATE_ACTIVE )
	{
		return satisfied;
	}

	idBounds worldSense;
	worldSense.FromTransformedBounds( senseLocalBounds, GetPhysics()->GetOrigin(), GetPhysics()->GetAxis() );

	bool anyMatchingContainer = false;
	bool anyContainerMeetsFill = false;

	{
		idEntity* entList[256];
		const int count = gameLocal.clip.EntitiesTouchingBounds( worldSense, -1, entList, 256 );

		for( int i = 0; i < count; ++i )
		{
			idEntity* ent = entList[i];
			if( ent == NULL || ent == this || ent->IsHidden() )
			{
				continue;
			}
			// NB-21: Exclude carried / grabbed entities so hovering a container midair cannot satisfy the scale.
			if( SJ_IsEntityCarried( ent ) || ent->IsGrabbed() )
			{
				continue;
			}
			if( ent->IsType( idFluidContainer::Type ) )
			{
				const idFluidContainer* container = static_cast<const idFluidContainer*>( ent );
				if( container->IsShattered() || container->IsHidden() )
				{
					continue;
				}
				if( requiredElement < 0 || static_cast<int>( container->GetElement() ) == requiredElement )
				{
					anyMatchingContainer = true;
					measuredWeightLb += container->GetTotalMassLb();
					measuredVolumeQ += container->GetVolumeQ();
					if( container->GetFillFraction() >= minFillFraction )
					{
						anyContainerMeetsFill = true;
					}
				}
			}
			else if( requiredElement < 0 &&
				( ent->IsType( idMoveable::Type ) || ( ent->GetPhysics() != NULL && ent->GetPhysics()->IsType( idPhysics_RigidBody::Type ) ) ) )
			{
				if( ent->GetPhysics() != NULL )
				{
					// NB-21: For idFuncDestruct, ensure the parent vessel body itself overlaps worldSense (not just a tiny detached light shard).
					if( ent->IsType( idFuncDestruct::Type ) && !ent->GetPhysics()->GetAbsBounds().IntersectsBounds( worldSense ) )
					{
						continue;
					}
					measuredWeightLb += Max( 0.0f, ent->GetPhysics()->GetMass() );
				}
			}
		}
	}

	bool nowSatisfied = true;
	if( minWeightLb > 0.0f && measuredWeightLb < minWeightLb )
	{
		nowSatisfied = false;
	}
	if( minVolumeQ > 0 && measuredVolumeQ < minVolumeQ )
	{
		nowSatisfied = false;
	}
	if( minFillFraction > 0.0f )
	{
		if( requiredElement >= 0 || minVolumeQ > 0 || minWeightLb <= 0.0f || !anyMatchingContainer || !anyContainerMeetsFill )
		{
			if( !anyMatchingContainer || !anyContainerMeetsFill )
			{
				nowSatisfied = false;
			}
		}
	}

	if( nowSatisfied && !satisfied )
	{
		satisfied = true;
		if( repeatable || !hasFiredOnce )
		{
			hasFiredOnce = true;
			ActivateTargets( this );
		}
	}
	else if( !nowSatisfied && satisfied )
	{
		satisfied = false;
		if( fireOnUnsatisfy && repeatable )
		{
			ActivateTargets( this );
		}
	}

	return satisfied;
}

void idFuncFluidScale::Event_GetMeasuredVolume()
{
	idThread::ReturnFloat( float( measuredVolumeQ ) );
}

void idFuncFluidScale::Event_GetMeasuredWeight()
{
	idThread::ReturnFloat( measuredWeightLb );
}

// ---------------------------------------------------------------------------
// idInfoFluidGoal
// ---------------------------------------------------------------------------

const idEventDef EV_Goal_GetVolume( "getGoalVolume", NULL, 'f' );
const idEventDef EV_Goal_GetProgress( "getGoalProgress", NULL, 'f' );

CLASS_DECLARATION( idEntity, idInfoFluidGoal )
	EVENT( EV_Goal_GetVolume,	idInfoFluidGoal::Event_GetGoalVolume )
	EVENT( EV_Goal_GetProgress,	idInfoFluidGoal::Event_GetGoalProgress )
END_CLASS

idInfoFluidGoal::idInfoFluidGoal() :
	goalRadiusU( 48.0f ),
	requiredElement( -1 ),
	targetVolumeQ( 2 * SJ_FLUID_Q_PER_GALLON ),
	acceptContainers( true ),
	acceptWorldGrid( true ),
	repeatable( false ),
	satisfied( false ),
	hasFiredOnce( false ),
	currentVolumeQ( 0 ),
	nextEvalTimeMs( 0 )
{
	goalLocalBounds.Clear();
	goalWorldBounds.Clear();
}

idInfoFluidGoal::~idInfoFluidGoal()
{
}

void idInfoFluidGoal::Spawn()
{
	SJ_ContainerRegisterImplicitEntityDefs();

	GetPhysics()->SetContents( 0 );
	Hide();

	goalRadiusU = Max( 8.0f, spawnArgs.GetFloat( "goal_radius", "48.0" ) );
	const idVec3 org = GetPhysics()->GetOrigin();

	idVec3 size;
	if( spawnArgs.GetVector( "size", "0 0 0", size ) && size.x > 0.0f && size.y > 0.0f && size.z > 0.0f )
	{
		goalLocalBounds = idBounds( -0.5f * size, 0.5f * size );
	}
	else
	{
		goalLocalBounds = idBounds( vec3_zero ).Expand( goalRadiusU );
	}
	goalWorldBounds = goalLocalBounds.Translate( org );

	const char* elemStr = spawnArgs.GetString( "element", "" );
	if( elemStr[0] == '\0' || idStr::Icmp( elemStr, "any" ) == 0 || idStr::Icmp( elemStr, "all" ) == 0 )
	{
		requiredElement = -1;
	}
	else
	{
		const sjFluidElement_t foundElem = SJ_FluidFindElementByName( elemStr );
		if( foundElem == SJ_ELEM_NONE )
		{
			gameLocal.Warning( "info_fluid_goal '%s': unknown fluid element '%s', treating as any", GetName(), elemStr );
			requiredElement = -1;
		}
		else
		{
			requiredElement = static_cast<int>( foundElem );
		}
	}

	if( spawnArgs.FindKey( "target_q" ) != NULL )
	{
		targetVolumeQ = Max<int64_t>( 1, static_cast<int64_t>( spawnArgs.GetFloat( "target_q", "7392" ) + 0.5f ) );
	}
	else
	{
		const float targetGal = Max( 0.01f, spawnArgs.GetFloat( "target_gal", "2.0" ) );
		targetVolumeQ = Max<int64_t>( 1, static_cast<int64_t>( targetGal * float( SJ_FLUID_Q_PER_GALLON ) + 0.5f ) );
	}

	acceptContainers = spawnArgs.GetBool( "accept_containers", "1" );
	acceptWorldGrid = spawnArgs.GetBool( "accept_world_grid", "1" );
	repeatable = spawnArgs.GetBool( "repeatable", "0" );
	satisfied = false;
	hasFiredOnce = false;
	currentVolumeQ = 0;
	nextEvalTimeMs = gameLocal.time;

	fl.neverDormant = true;
	BecomeActive( TH_THINK );
}

void idInfoFluidGoal::Save( idSaveGame* savefile ) const
{
	const idBounds curWorldBounds = goalLocalBounds.IsCleared()
		? goalWorldBounds
		: goalLocalBounds.Translate( GetPhysics()->GetOrigin() );
	savefile->WriteFloat( goalRadiusU );
	savefile->WriteBounds( curWorldBounds );
	savefile->WriteInt( requiredElement );
	FC_WriteInt64Save( savefile, targetVolumeQ );
	savefile->WriteBool( acceptContainers );
	savefile->WriteBool( acceptWorldGrid );
	savefile->WriteBool( repeatable );
	savefile->WriteBool( satisfied );
	savefile->WriteBool( hasFiredOnce );
	FC_WriteInt64Save( savefile, currentVolumeQ );
	savefile->WriteInt( nextEvalTimeMs );
}

void idInfoFluidGoal::Restore( idRestoreGame* savefile )
{
	savefile->ReadFloat( goalRadiusU );
	savefile->ReadBounds( goalWorldBounds );
	savefile->ReadInt( requiredElement );
	FC_ReadInt64Restore( savefile, targetVolumeQ );
	savefile->ReadBool( acceptContainers );
	savefile->ReadBool( acceptWorldGrid );
	savefile->ReadBool( repeatable );
	savefile->ReadBool( satisfied );
	savefile->ReadBool( hasFiredOnce );
	FC_ReadInt64Restore( savefile, currentVolumeQ );
	savefile->ReadInt( nextEvalTimeMs );
	if( !goalWorldBounds.IsCleared() )
	{
		goalLocalBounds = goalWorldBounds.Translate( -GetPhysics()->GetOrigin() );
	}
	else
	{
		goalLocalBounds = idBounds( vec3_zero ).Expand( Max( 8.0f, goalRadiusU ) );
	}
}

void idInfoFluidGoal::Think()
{
	if( gameLocal.time >= nextEvalTimeMs )
	{
		nextEvalTimeMs = gameLocal.time + 100;
		EvaluateNow();
	}
}

void idInfoFluidGoal::WriteRecord( idRecordOut& rec, const recordFrame_t& frame ) const
{
	idEntity::WriteRecord( rec, frame );
	rec.BeginSection( RECORD_SECTION_FLUID_GOAL, RECORD_VERSION_FLUID_GOAL );
	FLUID_GOAL_RECORD_SCHEMA( SCHEMA_RECORD_DIFF, ( *this ) )
	FLUID_GOAL_RECORD_SCHEMA( SCHEMA_RECORD_WRITE, ( *this ) )
	rec.EndSection();
}

recordApply_t idInfoFluidGoal::ApplyRecord( idRecordIn& rec, const recordFrame_t& frame )
{
	const recordApply_t res = idEntity::ApplyRecord( rec, frame );
	if( res != RECORD_APPLIED || !rec.BeginSection( RECORD_SECTION_FLUID_GOAL ) )
	{
		return res;
	}
	FLUID_GOAL_RECORD_SCHEMA( SCHEMA_RECORD_READ, ( *this ) )
	rec.EndSection();
	return rec.good ? RECORD_APPLIED : RECORD_INVALID;
}

bool idInfoFluidGoal::CheckRecordSection( idRecordIn& rec )
{
	FLUID_GOAL_RECORD_SCHEMA( SCHEMA_RECORD_CHECK, idInfoFluidGoal )
	return rec.good;
}

void idInfoFluidGoal::WriteRecordPuzzleState( idRecordOut& rec ) const
{
	rec.WriteByte( ( satisfied ? 1 : 0 ) | ( hasFiredOnce ? 2 : 0 ) );
}

bool idInfoFluidGoal::ApplyRecordPuzzleState( idRecordIn& rec )
{
	byte flags = 0;
	if( !rec.ReadByte( flags ) || ( flags & ~3 ) != 0 )
	{
		return false;
	}
	satisfied = ( flags & 1 ) != 0;
	hasFiredOnce = ( flags & 2 ) != 0;
	return true;
}

bool idInfoFluidGoal::CheckRecordPuzzleState( idRecordIn& rec )
{
	byte flags = 0;
	return rec.ReadByte( flags ) && ( flags & ~3 ) == 0;
}

float idInfoFluidGoal::GetProgress() const
{
	if( targetVolumeQ <= 0 )
	{
		return 0.0f;
	}
	return idMath::ClampFloat( 0.0f, 1.0f, float( double( currentVolumeQ ) / double( targetVolumeQ ) ) );
}

bool idInfoFluidGoal::EvaluateNow()
{
	int64_t totalQ = 0;

	const idBounds worldGoal = goalLocalBounds.IsCleared()
		? goalWorldBounds
		: goalLocalBounds.Translate( GetPhysics()->GetOrigin() );
	goalWorldBounds = worldGoal;

	if( acceptContainers && gameLocal.GameState() == GAMESTATE_ACTIVE )
	{
		idEntity* entList[256];
		const int count = gameLocal.clip.EntitiesTouchingBounds( worldGoal, -1, entList, 256 );
		for( int i = 0; i < count; ++i )
		{
			idEntity* ent = entList[i];
			if( ent == NULL || ent == this || ent->IsHidden() || !ent->IsType( idFluidContainer::Type ) )
			{
				continue;
			}
			const idFluidContainer* container = static_cast<const idFluidContainer*>( ent );
			if( container->IsShattered() || container->IsHidden() )
			{
				continue;
			}
			if( requiredElement < 0 || static_cast<int>( container->GetElement() ) == requiredElement )
			{
				totalQ += container->GetVolumeQ();
			}
		}
	}

	if( acceptWorldGrid )
	{
		totalQ += SJ_FluidGetVolumeInBounds( worldGoal, requiredElement, NULL );
	}

	currentVolumeQ = totalQ;
	const bool nowSatisfied = ( currentVolumeQ >= targetVolumeQ );
	if( nowSatisfied && !satisfied )
	{
		satisfied = true;
		if( repeatable || !hasFiredOnce )
		{
			hasFiredOnce = true;
			ActivateTargets( this );
		}
	}
	else if( !nowSatisfied && satisfied )
	{
		satisfied = false;
	}

	return satisfied;
}

void idInfoFluidGoal::Event_GetGoalVolume()
{
	idThread::ReturnFloat( float( currentVolumeQ ) );
}

void idInfoFluidGoal::Event_GetGoalProgress()
{
	idThread::ReturnFloat( GetProgress() );
}

// ---------------------------------------------------------------------------
// Global Ballistic Spill Parcel Simulation, Save/Restore & Gate Tests
// ---------------------------------------------------------------------------

void SJ_ContainerStepSpillParcels( int dtMs )
{
	if( dtMs <= 0 || ( g_activeSpillParcelCount <= 0 && g_activeGlassShardCount <= 0 ) )
	{
		return;
	}

	const float dtSec = idMath::ClampFloat( 0.0f, 0.05f, float( dtMs ) * 0.001f );
	idVec3 grav = gameLocal.GetGravity();
	if( !std::isfinite( grav.x ) || !std::isfinite( grav.y ) || !std::isfinite( grav.z ) || grav.LengthSqr() < 1.0f )
	{
		grav.Set( 0.0f, 0.0f, -1066.0f );
	}

	const bool clipActive = ( gameLocal.GameState() == GAMESTATE_ACTIVE );

	if( g_activeSpillParcelCount > 0 )
	{
		int liveParcels = 0;
		for( int i = 0; i < SJ_CONTAINER_MAX_SPILL_PARCELS; ++i )
		{
			sjSpillParcel_t& p = g_spillParcels[i];
			if( !p.active )
			{
				continue;
			}
			if( p.volumeQ <= 0 )
			{
				p = sjSpillParcel_t{};
				continue;
			}

			p.ageMs += dtMs;

			const idEntity* passEnt = NULL;
			if( p.sourceEntityNum >= 0 && p.sourceEntityNum < ENTITYNUM_WORLD )
			{
				const idEntity* candidate = gameLocal.entities[p.sourceEntityNum];
				if( candidate != NULL && static_cast<uint32_t>( gameLocal.GetSpawnId( candidate ) ) == p.sourceSpawnId )
				{
					passEnt = candidate;
				}
			}

			const idVec3 oldPos = p.pos;
			p.vel += grav * dtSec;
			const idVec3 newPos = oldPos + p.vel * dtSec;

			if( g_liveContainers.Num() > 0 )
			{
				const int64_t interceptedQ = SJ_ContainerInterceptOverheadFluid( oldPos, newPos, p.element, p.volumeQ, p.burning, p.sourceEntityNum );
				if( interceptedQ > 0 )
				{
					p.volumeQ -= interceptedQ;
					if( p.volumeQ <= 0 )
					{
						p = sjSpillParcel_t{};
						continue;
					}
				}
			}

			trace_t tr;
			memset( &tr, 0, sizeof( tr ) );
			tr.fraction = 1.0f;
			tr.endpos = newPos;
			tr.c.normal.Set( 0.0f, 0.0f, 1.0f );

			if( clipActive )
			{
				gameLocal.clip.Translation( tr, oldPos, newPos, NULL, mat3_identity, MASK_SOLID | CONTENTS_BODY | CONTENTS_WATER, passEnt );
			}

			idEntity* hitEnt = ( tr.fraction < 1.0f && tr.c.entityNum >= 0 && tr.c.entityNum < ENTITYNUM_WORLD )
				? gameLocal.entities[tr.c.entityNum]
				: NULL;

			if( hitEnt != NULL && hitEnt->IsType( idActor::Type ) )
			{
				FC_ApplyFluidSplashHazardToActor( hitEnt, p.element, p.burning, p.volumeQ, p.vel, NULL, NULL );
				const int64_t depositedQ = DepositParcelToFluidGrid( tr.endpos, tr.c.normal, p );
				if( p.burning || p.element == SJ_ELEM_LAVA )
				{
					SJ_FluidTriggerStimulus( tr.endpos, 24.0f, SJ_STIM_FIRE );
				}
				if( gameRenderWorld != NULL )
				{
					gameRenderWorld->AddFieldEvent( FIELD_EVENT_WAKE, tr.endpos, 20.0f, 0.8f );
				}
				p.volumeQ -= depositedQ;
				if( p.volumeQ <= 0 || p.ageMs >= SJ_CONTAINER_SPILL_MAX_AGE_MS )
				{
					p = sjSpillParcel_t{};
				}
				else
				{
					p.pos = tr.endpos + tr.c.normal * 4.0f;
					p.vel *= 0.25f;
					++liveParcels;
				}
				continue;
			}

			sjFluidSample_t fluidSample;
			const bool hitFluidSurface = clipActive &&
				SJ_FluidSamplePoint( tr.endpos, fluidSample ) &&
				fluidSample.hasSpan &&
				fluidSample.submersionDepth > 0.5f;

			if( tr.fraction < 1.0f || hitFluidSurface || p.ageMs >= SJ_CONTAINER_SPILL_MAX_AGE_MS )
			{
				const idVec3 hitPos = tr.endpos;
				const idVec3 hitNormal = ( tr.fraction < 1.0f ) ? tr.c.normal : idVec3( 0.0f, 0.0f, 1.0f );
				const int64_t depositedQ = DepositParcelToFluidGrid( hitPos, hitNormal, p );
				if( p.burning || p.element == SJ_ELEM_LAVA )
				{
					SJ_FluidTriggerStimulus( hitPos, 24.0f, SJ_STIM_FIRE );
				}
				if( tr.fraction < 1.0f )
				{
					SJ_FluidNotifyWorldScorchOrWet( hitPos, hitNormal, 18.0f, p.burning || p.element == SJ_ELEM_LAVA, 0.7f );
				}
				if( gameRenderWorld != NULL )
				{
					gameRenderWorld->AddFieldEvent( FIELD_EVENT_WAKE, hitPos, 16.0f, 0.6f );
				}
				p.volumeQ -= depositedQ;
				if( p.volumeQ <= 0 || p.ageMs >= SJ_CONTAINER_SPILL_MAX_AGE_MS )
				{
					p = sjSpillParcel_t{};
				}
				else
				{
					p.pos = hitPos + hitNormal * 4.0f;
					p.vel *= 0.25f;
					++liveParcels;
				}
				continue;
			}

			p.pos = newPos;
			++liveParcels;
		}
		g_activeSpillParcelCount = liveParcels;
	}

	if( g_activeGlassShardCount > 0 )
	{
		bool anyShardActive = false;
		const bool lightDebris = SJ_LightDebrisActive();
		for( int i = 0; i < SJ_CONTAINER_MAX_GLASS_SHARDS; ++i )
		{
			sjContainerGlassShard_t& shard = g_glassShards[i];
			if( !shard.active )
			{
				continue;
			}
			anyShardActive = true;
			if( ( gameLocal.time - shard.spawnTimeMs ) >= SJ_CONTAINER_SHARD_LIFETIME_MS || shard.phys == NULL )
			{
				RetireGlassShard( shard );
				continue;
			}

			if( lightDebris && gameLocal.world != NULL )
			{
				SJ_StepLightRigidBody( gameLocal.world, shard.phys, dtMs, false );
			}
			else if( clipActive )
			{
				const idVec3 pos = shard.phys->GetOrigin();
				const idMat3 axis = shard.phys->GetAxis();
				const idVec3 vel = shard.phys->GetLinearVelocity();
				idVec3 angVel = shard.phys->GetAngularVelocity();
				const idVec3 nextVel = vel + grav * dtSec;
				const idVec3 endPos = pos + vel * dtSec + grav * ( 0.5f * dtSec * dtSec );
				idMat3 nextAxis = axis;
				const float angSpeed = angVel.Length();
				if( angSpeed > 1.0e-4f )
				{
					const idRotation rot( vec3_origin, angVel / angSpeed, RAD2DEG( angSpeed * dtSec ) );
					nextAxis = axis * rot.ToMat3();
					nextAxis.OrthoNormalizeSelf();
				}
				trace_t sTr;
				gameLocal.clip.Translation( sTr, pos, endPos, shard.clip, axis, MASK_SOLID, NULL );
				if( sTr.fraction < 1.0f )
				{
					const float vn = nextVel * sTr.c.normal;
					idVec3 bounced = nextVel;
					if( vn < 0.0f )
					{
						bounced -= 1.4f * vn * sTr.c.normal;
					}
					angVel *= 0.5f;
					shard.phys->SetOriginAndAxis( sTr.endpos, nextAxis );
					shard.phys->SetLinearVelocity( bounced * 0.7f );
					shard.phys->SetWorldAngularVelocity( angVel );
				}
				else
				{
					shard.phys->SetOriginAndAxis( endPos, nextAxis );
					shard.phys->SetLinearVelocity( nextVel );
				}
			}
		}

		if( anyShardActive )
		{
			UpdateGlassShardRenderModel();
		}
	}
}

int64_t SJ_ContainerInterceptOverheadFluid(
	const idVec3& oldPos,
	const idVec3& newPos,
	sjFluidElement_t elem,
	int64_t volumeQ,
	bool isBurning,
	int ignoreEntityNum )
{
	if( volumeQ <= 0 || elem < 0 || elem >= SJ_NUM_LIQUID_ELEMS || g_liveContainers.Num() == 0 )
	{
		return 0;
	}

	idBounds segBounds( oldPos );
	segBounds.AddPoint( newPos );

	int64_t totalInterceptedQ = 0;
	int64_t remainingQ = volumeQ;

	for( int i = 0; i < g_liveContainers.Num() && remainingQ > 0; ++i )
	{
		idFluidContainer* c = g_liveContainers[i];
		if( c == NULL ||
			c->entityNumber == ignoreEntityNum ||
			!c->IsOpenTop() ||
			c->IsShattered() ||
			c->IsHidden() ||
			c->GetVolumeQ() >= c->GetCapacityQ() )
		{
			continue;
		}

		const idPhysics* phys = c->GetPhysics();
		if( phys == NULL )
		{
			continue;
		}
		if( !phys->GetAbsBounds().Expand( 6.0f ).IntersectsBounds( segBounds ) )
		{
			continue;
		}
		const idMat3& cAxis = phys->GetAxis();
		if( cAxis[2].z <= 0.25f )
		{
			continue;
		}

		const idVec3& cOrigin = phys->GetOrigin();
		const idMat3 cAxisT = cAxis.Transpose();
		const idVec3 oldLocal = ( oldPos - cOrigin ) * cAxisT;
		const idVec3 newLocal = ( newPos - cOrigin ) * cAxisT;

		const float botZ = c->GetLocalBottomZ();

		const float wallT = Min( SJ_CONTAINER_WALL_THICKNESS_U, 0.25f * c->GetRimRadiusU() );
		const float innerR = Max( 1.0f, c->GetRimRadiusU() - wallT );
		const float rimZ = botZ + c->GetRimHeightU();
		const idBounds mouthBounds(
			idVec3( -innerR, -innerR, rimZ - 4.0f ),
			idVec3(  innerR,  innerR, rimZ + 6.0f ) );

		bool overlaps = mouthBounds.ContainsPoint( oldLocal ) || mouthBounds.ContainsPoint( newLocal );
		if( !overlaps )
		{
			const idVec3 delta = newLocal - oldLocal;
			float tMin = 0.0f;
			float tMax = 1.0f;
			bool hit = true;
			for( int k = 0; k < 3; ++k )
			{
				if( idMath::Fabs( delta[k] ) <= 1.0e-8f )
				{
					if( oldLocal[k] < mouthBounds[0][k] || oldLocal[k] > mouthBounds[1][k] )
					{
						hit = false;
						break;
					}
				}
				else
				{
					const float invD = 1.0f / delta[k];
					float t1 = ( mouthBounds[0][k] - oldLocal[k] ) * invD;
					float t2 = ( mouthBounds[1][k] - oldLocal[k] ) * invD;
					if( t1 > t2 )
					{
						const float tmp = t1;
						t1 = t2;
						t2 = tmp;
					}
					tMin = Max( tMin, t1 );
					tMax = Min( tMax, t2 );
					if( tMin > tMax )
					{
						hit = false;
						break;
					}
				}
			}
			overlaps = hit && ( tMin <= tMax );
		}

		if( overlaps )
		{
			const int64_t added = c->AddFluidVolume( elem, remainingQ, isBurning );
			if( added > 0 )
			{
				totalInterceptedQ += added;
				remainingQ -= added;
			}
		}
	}

	return totalInterceptedQ;
}

int SJ_ContainerGetActiveGlassShardCount()
{
	int count = 0;
	for( int i = 0; i < SJ_CONTAINER_MAX_GLASS_SHARDS; ++i )
	{
		if( g_glassShards[i].active )
		{
			++count;
		}
	}
	return count;
}

bool SJ_ContainerGetGlassShardZRange( float& outMinZ, float& outMaxZ )
{
	bool any = false;
	float minZ = FLT_MAX;
	float maxZ = -FLT_MAX;
	for( int i = 0; i < SJ_CONTAINER_MAX_GLASS_SHARDS; ++i )
	{
		const sjContainerGlassShard_t& shard = g_glassShards[i];
		if( !shard.active || shard.phys == NULL )
		{
			continue;
		}
		const float z = shard.phys->GetOrigin().z;
		minZ = Min( minZ, z );
		maxZ = Max( maxZ, z );
		any = true;
	}
	outMinZ = any ? minZ : 0.0f;
	outMaxZ = any ? maxZ : 0.0f;
	return any;
}

void SJ_ContainerRegisterLive( idFluidContainer* container )
{
	FC_RegisterLiveContainer( container );
}

void SJ_ContainerWakeRestingForFluid()
{
	for( int i = 0; i < g_liveContainers.Num(); ++i )
	{
		idFluidContainer* c = g_liveContainers[i];
		if( c != NULL && !c->IsShattered() && !c->IsHidden() && c->IsOpenTop() && c->GetVolumeQ() < c->GetCapacityQ() )
		{
			c->BecomeActive( TH_THINK );
		}
	}
}

int64_t SJ_ContainerGetInFlightSpillQ( int elemFilter )
{
	int64_t sumQ = 0;
	for( int i = 0; i < SJ_CONTAINER_MAX_SPILL_PARCELS; ++i )
	{
		const sjSpillParcel_t& p = g_spillParcels[i];
		if( p.active && ( elemFilter < 0 || static_cast<int>( p.element ) == elemFilter ) )
		{
			sumQ += p.volumeQ;
		}
	}
	return sumQ;
}

int SJ_ContainerGetActiveSpillParcelCount()
{
	int count = 0;
	for( int i = 0; i < SJ_CONTAINER_MAX_SPILL_PARCELS; ++i )
	{
		if( g_spillParcels[i].active )
		{
			++count;
		}
	}
	return count;
}

void SJ_ContainerFlushAllSpillParcelsToGrid()
{
	for( int i = 0; i < SJ_CONTAINER_MAX_SPILL_PARCELS; ++i )
	{
		sjSpillParcel_t& p = g_spillParcels[i];
		if( !p.active )
		{
			continue;
		}
		DepositParcelToFluidGrid( p.pos, idVec3( 0.0f, 0.0f, 1.0f ), p );
		if( p.burning || p.element == SJ_ELEM_LAVA )
		{
			SJ_FluidTriggerStimulus( p.pos, 24.0f, SJ_STIM_FIRE );
		}
		p = sjSpillParcel_t{};
	}
	g_activeSpillParcelCount = 0;
}

void SJ_ContainerClearMap()
{
	for( int i = 0; i < SJ_CONTAINER_MAX_SPILL_PARCELS; ++i )
	{
		g_spillParcels[i] = sjSpillParcel_t{};
	}
	g_activeSpillParcelCount = 0;
	for( int i = 0; i < SJ_CONTAINER_MAX_GLASS_SHARDS; ++i )
	{
		RetireGlassShard( g_glassShards[i] );
	}
	g_activeGlassShardCount = 0;
	FC_ClearContainerLiquidMaterials();
	g_glassShardMat = NULL;
	FreeGlassShardRenderDef();
	g_liveContainers.Clear();
}

void SJ_ContainerSave( idSaveGame* savefile )
{
	if( savefile == NULL )
	{
		return;
	}
	const int activeCount = SJ_ContainerGetActiveSpillParcelCount();
	savefile->WriteInt( activeCount );
	for( int i = 0; i < SJ_CONTAINER_MAX_SPILL_PARCELS; ++i )
	{
		const sjSpillParcel_t& p = g_spillParcels[i];
		if( !p.active )
		{
			continue;
		}
		savefile->WriteBool( p.burning );
		savefile->WriteInt( static_cast<int>( p.element ) );
		FC_WriteInt64Save( savefile, p.volumeQ );
		savefile->WriteVec3( p.pos );
		savefile->WriteVec3( p.vel );
		savefile->WriteInt( p.ageMs );
		savefile->WriteInt( p.sourceEntityNum );
		savefile->WriteInt( static_cast<int>( p.sourceSpawnId ) );
	}
}

void SJ_ContainerRestore( idRestoreGame* savefile )
{
	SJ_ContainerClearMap();
	if( savefile == NULL )
	{
		return;
	}

	int activeCount = 0;
	savefile->ReadInt( activeCount );
	if( activeCount < 0 || activeCount > SJ_CONTAINER_MAX_SPILL_PARCELS )
	{
		gameLocal.Error( "SJ_ContainerRestore: invalid active parcel count %d", activeCount );
		return;
	}

	int restoredActive = 0;
	for( int i = 0; i < activeCount; ++i )
	{
		sjSpillParcel_t& p = g_spillParcels[i];
		int elemInt = 0;
		int spawnIdInt = 0;
		savefile->ReadBool( p.burning );
		savefile->ReadInt( elemInt );
		FC_ReadInt64Restore( savefile, p.volumeQ );
		savefile->ReadVec3( p.pos );
		savefile->ReadVec3( p.vel );
		savefile->ReadInt( p.ageMs );
		savefile->ReadInt( p.sourceEntityNum );
		savefile->ReadInt( spawnIdInt );
		p.element = ( elemInt >= 0 && elemInt < SJ_NUM_LIQUID_ELEMS ) ? static_cast<sjFluidElement_t>( elemInt ) : SJ_ELEM_WATER;
		p.sourceSpawnId = static_cast<uint32_t>( spawnIdInt );
		p.active = ( p.volumeQ > 0 );
		if( p.active )
		{
			++restoredActive;
		}
	}
	g_activeSpillParcelCount = restoredActive;
}

bool SJ_ContainerRunGateTests( idStr& outReport )
{
	SJ_FluidInitDecls();
	SJ_ContainerRegisterImplicitEntityDefs();
	outReport.Clear();

	// Preserve live spill parcels and live container registrations across gate tests.
	sjSpillParcel_t savedParcels[SJ_CONTAINER_MAX_SPILL_PARCELS];
	for( int i = 0; i < SJ_CONTAINER_MAX_SPILL_PARCELS; ++i )
	{
		savedParcels[i] = g_spillParcels[i];
	}
	const idList<idFluidContainer*> savedContainers = g_liveContainers;
	SJ_ContainerClearMap();

	int passed = 0;
	int total = 0;
	auto recordGate = [&]( const char* id, bool ok, const char* detail )
	{
		++total;
		if( ok )
		{
			++passed;
		}
		outReport += va( "  %s: %s (%s)\n", id, ok ? "PASS" : "FAIL", detail );
	};

	const idVec3 testGrav( 0.0f, 0.0f, -1066.0f );
	const float dtSec = 0.016f;
	const float maxAllowedRad = DEG2RAD( SJ_CONTAINER_MAX_SLOSH_DEG ) + 1.0e-4f;

	// CG1: Pendulum Stability & Risk #7 Guard
	{
		sjSloshStepParams_t p = {};
		p.element = SJ_ELEM_WATER;
		p.capacityQ = 4 * SJ_FLUID_Q_PER_GALLON;
		p.rimRadiusU = 8.0f;
		p.rimHeightU = 14.0f;
		p.localBottomZ = 0.0f;
		p.sloshNaturalFreqHz = 0.0f;
		p.sloshDampingRatio = 0.18f;
		p.openTop = false;
		p.shattered = false;
		p.atRest = false;

		int64_t volQ = ( p.capacityQ * 3 ) / 4;
		bool burning = false;
		idVec3 prevLin = vec3_zero;
		idVec3 prevAng = vec3_zero;
		bool histValid = false;
		float thetaX = 0.0f, thetaY = 0.0f, omegaX = 0.0f, omegaY = 0.0f;

		sjSloshStepOutput_t out;
		// Seed history at zero velocity, then apply extreme 4000 u/s^2 + 80 rad/s^2 spike.
		FC_StepContainerSloshODE( p, vec3_zero, mat3_identity, vec3_zero, vec3_zero, testGrav, dtSec, prevLin, prevAng, histValid, thetaX, thetaY, omegaX, omegaY, volQ, burning, out );
		const idVec3 spikeLin( 4000.0f * dtSec, 0.0f, 0.0f );
		const idVec3 spikeAng( 0.0f, 80.0f * dtSec, 12.0f );
		FC_StepContainerSloshODE( p, vec3_zero, mat3_identity, spikeLin, spikeAng, testGrav, dtSec, prevLin, prevAng, histValid, thetaX, thetaY, omegaX, omegaY, volQ, burning, out );

		const float peakRad = idMath::Sqrt( thetaX * thetaX + thetaY * thetaY );
		const float torqueSpinPower = out.hasTorque ? ( out.reactionTorqueWorld * spikeAng ) : 0.0f;
		bool allFinite = std::isfinite( thetaX ) && std::isfinite( thetaY ) && std::isfinite( omegaX ) && std::isfinite( omegaY );

		// Decay smoothly toward 0 deg at rest.
		for( int t = 0; t < 200; ++t )
		{
			FC_StepContainerSloshODE( p, vec3_zero, mat3_identity, vec3_zero, vec3_zero, testGrav, dtSec, prevLin, prevAng, histValid, thetaX, thetaY, omegaX, omegaY, volQ, burning, out );
			if( !std::isfinite( thetaX ) || !std::isfinite( thetaY ) || !std::isfinite( omegaX ) || !std::isfinite( omegaY ) )
			{
				allFinite = false;
			}
		}

		const float decayedRad = idMath::Sqrt( thetaX * thetaX + thetaY * thetaY );
		const bool ok = allFinite && ( peakRad <= maxAllowedRad ) && ( torqueSpinPower <= 1.0e-4f ) && ( decayedRad < DEG2RAD( 1.0f ) );
		recordGate( "CG1", ok, va( "finite=%d peakDeg=%.2f spinPower=%.3f decayedDeg=%.3f",
			allFinite ? 1 : 0, RAD2DEG( peakRad ), torqueSpinPower, RAD2DEG( decayedRad ) ) );
	}

	// CG2: Gentle Walk Zero-Spill vs Tilt Exact Spill Conservation
	{
		SJ_ContainerClearMap();
		sjSloshStepParams_t p = {};
		p.element = SJ_ELEM_WATER;
		p.capacityQ = 4 * SJ_FLUID_Q_PER_GALLON;
		p.rimRadiusU = 8.0f;
		p.rimHeightU = 14.0f;
		p.localBottomZ = 0.0f;
		p.sloshNaturalFreqHz = 0.0f;
		p.sloshDampingRatio = 0.18f;
		p.openTop = true;
		p.shattered = false;
		p.atRest = false;

		const int64_t initialQ = ( p.capacityQ * 3 ) / 4; // 75% full = 11088 Q
		int64_t volQ = initialQ;
		bool burning = false;
		idVec3 prevLin = vec3_zero;
		idVec3 prevAng = vec3_zero;
		bool histValid = false;
		float thetaX = 0.0f, thetaY = 0.0f, omegaX = 0.0f, omegaY = 0.0f;
		sjSloshStepOutput_t out;

		// Smoothly ramp from 0 -> 90 u/s over 20 ticks, then walk steadily for 40 ticks.
		for( int t = 0; t < 60; ++t )
		{
			const float frac = Min( 1.0f, float( t + 1 ) / 20.0f );
			const idVec3 walkVel( 90.0f * frac, 0.0f, 0.0f );
			FC_StepContainerSloshODE( p, vec3_zero, mat3_identity, walkVel, vec3_zero, testGrav, dtSec, prevLin, prevAng, histValid, thetaX, thetaY, omegaX, omegaY, volQ, burning, out );
			if( out.spillQ > 0 )
			{
				FC_SpawnOrCoalesceSpillParcel( p.element, out.spillQ, out.spillPos, out.spillVel, burning, NULL );
			}
		}
		const int64_t walkSpilledQ = initialQ - volQ;

		// Tilt bucket 65 deg around local Y and verify exact integer Q conservation in spill parcels.
		const float tiltRad = DEG2RAD( 65.0f );
		const float cT = std::cos( tiltRad );
		const float sT = std::sin( tiltRad );
		idMat3 tiltedAxis;
		tiltedAxis[0].Set( cT, 0.0f, -sT );
		tiltedAxis[1].Set( 0.0f, 1.0f, 0.0f );
		tiltedAxis[2].Set( sT, 0.0f, cT );

		for( int t = 0; t < 30; ++t )
		{
			FC_StepContainerSloshODE( p, idVec3( 0.0f, 0.0f, 64.0f ), tiltedAxis, vec3_zero, vec3_zero, testGrav, dtSec, prevLin, prevAng, histValid, thetaX, thetaY, omegaX, omegaY, volQ, burning, out );
			if( out.spillQ > 0 )
			{
				FC_SpawnOrCoalesceSpillParcel( p.element, out.spillQ, out.spillPos, out.spillVel, burning, NULL );
			}
		}

		const int64_t inFlightQ = SJ_ContainerGetInFlightSpillQ( SJ_ELEM_WATER );
		const int64_t driftQ = ( volQ + inFlightQ ) - initialQ;

		// NM-4: Static 78 deg vs 135 deg vs 180 deg monotonic inversion-pour assertion + downward mouth ejection.
		auto sampleStaticTiltSpill = [&]( float deg, idVec3& outEjectVel ) -> int64_t
		{
			const float rad = DEG2RAD( deg );
			const float cA = std::cos( rad );
			const float sA = std::sin( rad );
			idMat3 ax;
			ax[0].Set( cA, 0.0f, -sA );
			ax[1].Set( 0.0f, 1.0f, 0.0f );
			ax[2].Set( sA, 0.0f, cA );

			float eqX = 0.0f, eqY = 0.0f;
			FC_ComputeHydrostaticEquilibrium( ax, testGrav, eqX, eqY );
			float tX = eqX, tY = eqY, wX = 0.0f, wY = 0.0f;
			int64_t testVol = initialQ;
			bool testBurn = false;
			idVec3 pLin = vec3_zero, pAng = vec3_zero;
			bool hValid = true;
			sjSloshStepOutput_t stepOut;
			FC_StepContainerSloshODE( p, idVec3( 0.0f, 0.0f, 64.0f ), ax, vec3_zero, vec3_zero, testGrav, dtSec, pLin, pAng, hValid, tX, tY, wX, wY, testVol, testBurn, stepOut );
			outEjectVel = stepOut.spillVel;
			return stepOut.spillQ;
		};

		idVec3 vel78 = vec3_zero, vel135 = vec3_zero, vel180 = vec3_zero;
		const int64_t spill78Q = sampleStaticTiltSpill( 78.0f, vel78 );
		const int64_t spill135Q = sampleStaticTiltSpill( 135.0f, vel135 );
		const int64_t spill180Q = sampleStaticTiltSpill( 180.0f, vel180 );
		const bool monotonicInvertOk = ( spill78Q > 0 ) &&
			( spill135Q >= spill78Q ) &&
			( spill180Q >= spill135Q ) &&
			( spill180Q > spill78Q ) &&
			( vel180.z < -20.0f );

		const bool ok = ( walkSpilledQ == 0 ) && ( inFlightQ > 0 ) && ( driftQ == 0 ) && monotonicInvertOk;
		recordGate( "CG2", ok, va( "walkSpill=%lld tiltInFlight=%lld remain=%lld drift=%lld inv78=%lld inv135=%lld inv180=%lld v180z=%.1f",
			( long long )walkSpilledQ, ( long long )inFlightQ, ( long long )volQ, ( long long )driftQ,
			( long long )spill78Q, ( long long )spill135Q, ( long long )spill180Q, vel180.z ) );
	}

	// CG3: Dynamic Mass, Hysteresis & Velocity-Preserving SetMassAndCenterOfMass
	{
		const float emptyLb = 5.0f;
		const int64_t capQ = 4 * SJ_FLUID_Q_PER_GALLON;
		const float emptyTotal = Max( SJ_CONTAINER_MIN_MASS_LB, emptyLb + FC_ComputeFluidMassLb( SJ_ELEM_WATER, 0 ) );
		const float fullTotal = Max( SJ_CONTAINER_MIN_MASS_LB, emptyLb + FC_ComputeFluidMassLb( SJ_ELEM_WATER, capQ ) );

		// Small delta (+32 Q = 2 u^3 ~ 0.072 lb < 0.25 lb hysteresis) must NOT trigger mass update.
		const int64_t baseQ = capQ / 2;
		const float baseTotal = emptyLb + FC_ComputeFluidMassLb( SJ_ELEM_WATER, baseQ );
		const int64_t smallQ = baseQ + 32;
		const float smallTotal = emptyLb + FC_ComputeFluidMassLb( SJ_ELEM_WATER, smallQ );
		const bool smallSkipped = !FC_ShouldUpdateDynamicMass( smallTotal, baseTotal, emptyLb, smallQ, capQ, false );

		// Larger delta (+256 Q = 16 u^3 ~ 0.578 lb >= 0.25 lb hysteresis) MUST trigger mass update.
		const int64_t bigQ = baseQ + 256;
		const float bigTotal = emptyLb + FC_ComputeFluidMassLb( SJ_ELEM_WATER, bigQ );
		const bool bigApplied = FC_ShouldUpdateDynamicMass( bigTotal, baseTotal, emptyLb, bigQ, capQ, false );

		idPhysics_RigidBody testRb;
		testRb.SetMassAndCenterOfMass( 10.0f, idVec3( 0.0f, 0.0f, 4.0f ), false );
		const idVec3 testSpin( 0.5f, -1.25f, 2.0f );
		const idVec3 comShift( 1.0f, 0.0f, 2.0f ); // newCom - oldCom at identity orientation
		const idVec3 expectedLinVel = idVec3( 100.0f, 0.0f, 0.0f ) + testSpin.Cross( comShift );
		testRb.SetLinearVelocity( idVec3( 100.0f, 0.0f, 0.0f ) );
		testRb.SetWorldAngularVelocity( testSpin );
		testRb.SetMassAndCenterOfMass( 25.0f, idVec3( 1.0f, 0.0f, 6.0f ), false );
		const bool velComLegacyOk = testRb.GetLinearVelocity().Compare( expectedLinVel, 1.0e-3f ) &&
			testRb.GetAngularVelocity().Compare( testSpin, 1.0e-3f ) &&
			testRb.GetCenterOfMass().Compare( idVec3( 1.0f, 0.0f, 6.0f ), 1.0e-4f ) &&
			idMath::Fabs( testRb.GetMass() - 25.0f ) < 1.0e-3f;

		idPhysics_RigidBody testRbSJ;
		testRbSJ.sjBody = true;
		testRbSJ.SetMassAndCenterOfMass( 10.0f, idVec3( 0.0f, 0.0f, 4.0f ), false );
		testRbSJ.SetLinearVelocity( idVec3( 100.0f, 0.0f, 0.0f ) );
		testRbSJ.SetWorldAngularVelocity( testSpin );
		testRbSJ.SetMassAndCenterOfMass( 25.0f, idVec3( 1.0f, 0.0f, 6.0f ), false );
		const bool velComSJOk = testRbSJ.GetLinearVelocity().Compare( expectedLinVel, 1.0e-3f ) &&
			testRbSJ.GetAngularVelocity().Compare( testSpin, 1.0e-3f ) &&
			testRbSJ.GetCenterOfMass().Compare( idVec3( 1.0f, 0.0f, 6.0f ), 1.0e-4f ) &&
			idMath::Fabs( testRbSJ.GetMass() - 25.0f ) < 1.0e-3f;
		testRbSJ.sjBody = false;

		const bool velComOk = velComLegacyOk && velComSJOk;

		const bool ok = ( idMath::Fabs( emptyTotal - 5.0f ) < 0.01f ) &&
			( fullTotal >= 38.0f && fullTotal <= 38.8f ) &&
			smallSkipped && bigApplied && velComOk;
		recordGate( "CG3", ok, va( "empty=%.2f full=%.2f smallSkip=%d bigApply=%d velComLegacy=%d velComSJ=%d",
			emptyTotal, fullTotal, smallSkipped ? 1 : 0, bigApplied ? 1 : 0, velComLegacyOk ? 1 : 0, velComSJOk ? 1 : 0 ) );
	}

	// CG4: Hollow 5-Part Compound Ray Consistency
	{
		idBounds boxes[SJ_CONTAINER_HOLLOW_PART_COUNT];
		FC_ComputeHollowPartBoxes( 8.0f, 14.0f, 0.0f, boxes );
		const float expectedFloorZ = Min( SJ_CONTAINER_WALL_THICKNESS_U, 0.25f * 8.0f );

		trace_t topTr;
		const bool hitTop = FC_TraceLocalBoxes(
			boxes, SJ_CONTAINER_HOLLOW_PART_COUNT,
			vec3_zero, mat3_identity, ENTITYNUM_NONE,
			idVec3( 0.0f, 0.0f, 20.0f ), idVec3( 0.0f, 0.0f, -5.0f ),
			CONTENTS_SOLID, topTr );
		const bool topHitBottomPlate = hitTop && ( topTr.c.id == 0 ) && ( idMath::Fabs( topTr.endpos.z - expectedFloorZ ) < 1.0e-3f );

		const idVec3 starts[4] =
		{
			idVec3( -20.0f, 0.0f, 7.0f ),
			idVec3(  20.0f, 0.0f, 7.0f ),
			idVec3( 0.0f, -20.0f, 7.0f ),
			idVec3( 0.0f,  20.0f, 7.0f )
		};
		const idVec3 ends[4] =
		{
			idVec3( 0.0f, 0.0f, 7.0f ),
			idVec3( 0.0f, 0.0f, 7.0f ),
			idVec3( 0.0f, 0.0f, 7.0f ),
			idVec3( 0.0f, 0.0f, 7.0f )
		};
		bool allWallsHit = true;
		for( int w = 0; w < 4; ++w )
		{
			trace_t wTr;
			const bool hit = FC_TraceLocalBoxes(
				boxes, SJ_CONTAINER_HOLLOW_PART_COUNT,
				vec3_zero, mat3_identity, ENTITYNUM_NONE,
				starts[w], ends[w], CONTENTS_SOLID, wTr );
			if( !hit || wTr.c.id != ( w + 1 ) )
			{
				allWallsHit = false;
			}
		}

		const bool ok = topHitBottomPlate && allWallsHit;
		recordGate( "CG4", ok, va( "topPart=%d topHitZ=%.3f wallsOk=%d",
			topTr.c.id, topTr.endpos.z, allWallsHit ? 1 : 0 ) );
	}

	// Restore live spill parcels and live container registrations cleanly.
	int restoredParcelCount = 0;
	for( int i = 0; i < SJ_CONTAINER_MAX_SPILL_PARCELS; ++i )
	{
		g_spillParcels[i] = savedParcels[i];
		if( g_spillParcels[i].active )
		{
			++restoredParcelCount;
		}
	}
	g_activeSpillParcelCount = restoredParcelCount;
	g_liveContainers = savedContainers;

	outReport = va( "SJ_ContainerRunGateTests: %d/%d PASSED\n", passed, total ) + outReport;
	return ( passed == total );
}
