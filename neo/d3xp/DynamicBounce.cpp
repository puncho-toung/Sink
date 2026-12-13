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
#include <math.h>

static const int BOUNCE_TRACE_MASK = MASK_SOLID | CONTENTS_OPAQUE | CONTENTS_BODY | CONTENTS_CORPSE;
static const float BOUNCE_VPL_CONE_DEG = 120.0f;
static const float BOUNCE_VPL_TAN_HALF = 1.7320508f; // tan(60 deg)
static const int BOUNCE_MAX_SOURCES = idDynamicBounceSystem::MAX_SLOTS;

struct bounceSource_t
{
	uint64					sourceKey;
	const renderLight_t*	light;
	const idEntity*			passEntity;
	idVec3					color;
	float					range;
	float					priority;
	bool					isFlashlight;
	bool					isSpot;
};

struct bounceCandidate_t
{
	uint64					sourceKey;
	idVec3					origin;
	idVec3					normal;
	idVec3					aimDir;
	idVec3					color;
	float					range;
	float					lampRadius;
	float					priority;
	bool					isFlashlight;
};

static ID_INLINE float MaxChannel( const idVec3& v )
{
	return Max( v.x, Max( v.y, v.z ) );
}

static ID_INLINE float BounceLuma( const idVec3& v )
{
	return 0.2126f * v.x + 0.7152f * v.y + 0.0722f * v.z;
}

static ID_INLINE bool LightVisibleInView( const renderLight_t& rl, int viewID )
{
	if( rl.suppressLightInViewID != 0 && rl.suppressLightInViewID == viewID )
	{
		return false;
	}
	if( rl.allowLightInViewID != 0 && rl.allowLightInViewID != viewID )
	{
		return false;
	}
	return true;
}

static idVec3 EvaluateDynamicLightColor( const renderLight_t& rl, float timeSec )
{
	idVec3 rgb( 0.0f, 0.0f, 0.0f );
	if( rl.shader != NULL && rl.emitter.textureMode == EMT_COLOR && rl.shader->GetNumStages() > 0 )
	{
		const int numRegs = Max( ( int )EXP_REG_NUM_PREDEFINED, rl.shader->GetNumRegisters() );
		float stackRegs[256];
		idTempArray<float> heapRegs( ( numRegs > 256 ) ? numRegs : 0 );
		float* regs = ( numRegs <= 256 ) ? stackRegs : heapRegs.Ptr();
		rl.shader->EvaluateRegisters( regs, rl.shaderParms, gameLocal.globalShaderParms, timeSec, NULL );
		for( int s = 0; s < rl.shader->GetNumStages(); s++ )
		{
			const shaderStage_t* stage = rl.shader->GetStage( s );
			if( regs[stage->conditionRegister] == 0.0f )
			{
				continue;
			}
			rgb.x += Max( regs[stage->color.registers[0]], 0.0f );
			rgb.y += Max( regs[stage->color.registers[1]], 0.0f );
			rgb.z += Max( regs[stage->color.registers[2]], 0.0f );
		}
		return rgb;
	}
	rgb.x = Max( rl.shaderParms[SHADERPARM_RED], 0.0f );
	rgb.y = Max( rl.shaderParms[SHADERPARM_GREEN], 0.0f );
	rgb.z = Max( rl.shaderParms[SHADERPARM_BLUE], 0.0f );
	return rgb;
}

static float EvalEmitterFalloff( const emitterData_t& em, float range, float dist )
{
	const float r = Max( range, 1.0f );
	const float start = idMath::ClampFloat( 0.0f, r - 1.0f, em.start );
	const float inner = start / r;
	const float k = ( r - start ) / Max( em.size, 1.0f );
	const float t = idMath::ClampFloat( 0.0f, 1.0f, dist / r );
	const float u = idMath::ClampFloat( 0.0f, 1.0f, ( t - inner ) / Max( 1.0f - inner, 1e-3f ) );
	const float u2 = u * u;
	const float w = Max( 0.0f, 1.0f - u2 * u2 );
	const float d = u * k + 1e-3f;
	return ( w * w ) / ( d * d + 1.0f );
}

static bool TraceHitValid( const trace_t& tr )
{
	if( tr.fraction >= 1.0f )
	{
		return false;
	}
	if( tr.c.material != NULL && ( tr.c.material->GetSurfaceFlags() & SURF_NOIMPACT ) != 0 )
	{
		return false;
	}
	return tr.c.normal.LengthSqr() >= 0.25f;
}

static uint64 MakeEntitySourceBaseKey( const idEntity* ent )
{
	const int entNum = ent->entityNumber;
	const uint64 spawnId = ( entNum >= 0 && entNum < MAX_GENTITIES ) ? ( uint64 )( ( uint32 )gameLocal.spawnIds[entNum] ) : 0ULL;
	return ( spawnId << 24 ) | ( ( uint64 )( ( uint32 )entNum ) << 8 );
}

static void LookupHitAlbedo( const trace_t& tr, float timeSec, idVec3& outAlbedo, float& outMetallic )
{
	idEntity* hitEnt = gameLocal.GetTraceEntity( tr );
	const renderEntity_t* re = ( hitEnt != NULL ) ? hitEnt->GetRenderEntity() : NULL;
	const float* entParms = ( hitEnt != NULL && hitEnt != gameLocal.world && re != NULL && re->hModel != NULL ) ? re->shaderParms : NULL;
	if( re != NULL && re->customShader != NULL && R_GetMaterialBounceAlbedo( re->customShader, timeSec, gameLocal.globalShaderParms, outAlbedo, outMetallic, entParms ) )
	{
		return;
	}
	if( tr.c.material != NULL && R_GetMaterialBounceAlbedo( tr.c.material, timeSec, gameLocal.globalShaderParms, outAlbedo, outMetallic, entParms ) )
	{
		return;
	}
	if( re != NULL && re->hModel != NULL && re->hModel->NumSurfaces() > 0 )
	{
		const modelSurface_t* surf = re->hModel->Surface( 0 );
		if( surf != NULL && surf->shader != NULL && R_GetMaterialBounceAlbedo( surf->shader, timeSec, gameLocal.globalShaderParms, outAlbedo, outMetallic, entParms ) )
		{
			return;
		}
	}
	outAlbedo.Set( 0.18f, 0.18f, 0.18f );
	outMetallic = 0.0f;
}

static void TryAddSource( bounceSource_t* sources, int& numSources, uint64 sourceKey, const renderLight_t& rl, int handle, const idEntity* passEntity, bool isFlashlight, const renderView_t* view, float timeSec )
{
	if( handle < 0 || !rl.emitter.enabled || rl.emitter.shape == EM_SUN )
	{
		return;
	}
	if( !LightVisibleInView( rl, view->viewID ) )
	{
		return;
	}
	const float range = EM_Range( rl.lightRadius );
	if( !( range > 1.0f ) )
	{
		return;
	}
	const idVec3 color = EvaluateDynamicLightColor( rl, timeSec );
	const float maxCol = MaxChannel( color );
	if( maxCol <= 0.005f )
	{
		return;
	}

	for( int i = 0; i < numSources; i++ )
	{
		if( sources[i].sourceKey == sourceKey )
		{
			return;
		}
	}

	const float distToEye = Max( ( rl.origin - view->vieworg ).Length(), 64.0f );
	const float prio = isFlashlight ? 1.0e9f : ( maxCol * range / distToEye );

	int dst = numSources;
	if( numSources >= BOUNCE_MAX_SOURCES )
	{
		int minIdx = -1;
		float minPrio = prio;
		for( int i = 0; i < numSources; i++ )
		{
			if( !sources[i].isFlashlight && sources[i].priority < minPrio )
			{
				minPrio = sources[i].priority;
				minIdx = i;
			}
		}
		if( minIdx < 0 )
		{
			return;
		}
		dst = minIdx;
	}
	else
	{
		numSources++;
	}

	sources[dst].sourceKey = sourceKey;
	sources[dst].light = &rl;
	sources[dst].passEntity = passEntity;
	sources[dst].color = color;
	sources[dst].range = range;
	sources[dst].priority = prio;
	sources[dst].isFlashlight = isFlashlight;
	sources[dst].isSpot = ( rl.emitter.shape == EM_SPOT );
}

static bool TraceSpotBounce( const bounceSource_t& src, const renderView_t* view, float timeSec, float gain, bounceCandidate_t& out )
{
	static const float rayOffsets[5][2] =
	{
		{  0.0f,  0.0f },
		{  0.35f, 0.0f },
		{ -0.35f, 0.0f },
		{  0.0f,  0.35f },
		{  0.0f, -0.35f }
	};
	static const float rayWeights[5] = { 0.40f, 0.15f, 0.15f, 0.15f, 0.15f };

	const renderLight_t& rl = *src.light;
	const float traceLen = Min( src.range, 1280.0f );
	const float tanH = Max( rl.emitter.tanHalfH, 0.01f );
	const float tanV = Max( rl.emitter.tanHalfV, 0.01f );

	trace_t tr[5];
	idVec3 dirs[5];
	float dists[5];
	bool valid[5];
	int refIdx = -1;

	for( int i = 0; i < 5; i++ )
	{
		dirs[i] = rl.axis[0] + rl.axis[1] * ( rayOffsets[i][0] * tanH ) + rl.axis[2] * ( rayOffsets[i][1] * tanV );
		dirs[i].Normalize();
		gameLocal.clip.TracePoint( tr[i], rl.origin, rl.origin + dirs[i] * traceLen, BOUNCE_TRACE_MASK, src.passEntity );
		valid[i] = TraceHitValid( tr[i] );
		dists[i] = tr[i].fraction * traceLen;
		if( valid[i] && refIdx < 0 )
		{
			refIdx = i;
		}
	}
	if( refIdx < 0 )
	{
		return false;
	}

	const float refDist = dists[refIdx];
	const float distTol = Max( 96.0f, refDist * 0.45f );

	idVec3 hitPos( 0.0f, 0.0f, 0.0f );
	idVec3 hitNormal( 0.0f, 0.0f, 0.0f );
	idVec3 albedoSum( 0.0f, 0.0f, 0.0f );
	float metallicSum = 0.0f;
	float attenCosSum = 0.0f;
	float distSum = 0.0f;
	float totalWeight = 0.0f;

	for( int i = 0; i < 5; i++ )
	{
		if( !valid[i] )
		{
			continue;
		}
		if( i != refIdx )
		{
			if( idMath::Fabs( dists[i] - refDist ) > distTol || ( tr[i].c.normal * tr[refIdx].c.normal ) < 0.35f )
			{
				continue;
			}
		}

		idVec3 albedo;
		float metallic = 0.0f;
		LookupHitAlbedo( tr[i], timeSec, albedo, metallic );

		const float w = rayWeights[i];
		const float cosTheta = idMath::ClampFloat( 0.15f, 1.0f, -( dirs[i] * tr[i].c.normal ) );
		const float atten = EvalEmitterFalloff( rl.emitter, src.range, dists[i] );

		hitPos += tr[i].endpos * w;
		hitNormal += tr[i].c.normal * w;
		albedoSum += albedo * w;
		metallicSum += metallic * w;
		attenCosSum += atten * cosTheta * w;
		distSum += dists[i] * w;
		totalWeight += w;
	}

	if( totalWeight <= 0.0f || hitNormal.Normalize() < 1e-4f )
	{
		return false;
	}

	const float invW = 1.0f / totalWeight;
	hitPos *= invW;
	albedoSum *= invW;
	metallicSum *= invW;
	const float dAvg = distSum * invW;

	const idVec3 effAlbedo = albedoSum;
	const idVec3 vplColor(
		Min( src.color.x * attenCosSum * effAlbedo.x * gain, 2.5f ),
		Min( src.color.y * attenCosSum * effAlbedo.y * gain, 2.5f ),
		Min( src.color.z * attenCosSum * effAlbedo.z * gain, 2.5f )
	);
	if( MaxChannel( vplColor ) <= 0.004f )
	{
		return false;
	}

	idVec3 aimDir = hitNormal;
	if( metallicSum > 0.1f )
	{
		idVec3 refl = rl.axis[0] - hitNormal * ( 2.0f * ( rl.axis[0] * hitNormal ) );
		if( refl.Normalize() > 1e-4f )
		{
			const float bias = metallicSum * 0.25f;
			aimDir = hitNormal * ( 1.0f - bias ) + refl * bias;
			if( aimDir.Normalize() < 1e-4f )
			{
				aimDir = hitNormal;
			}
			const float nd = aimDir * hitNormal;
			if( nd < 0.95f )
			{
				idVec3 tang = aimDir - hitNormal * nd;
				if( tang.Normalize() > 1e-4f )
				{
					aimDir = hitNormal * 0.95f + tang * 0.3122499f;
				}
				else
				{
					aimDir = hitNormal;
				}
			}
		}
	}

	const float spotRadius = dAvg * 0.5f * ( tanH + tanV );
	const float offset = idMath::ClampFloat( 4.0f, 12.0f, dAvg * 0.35f );

	out.sourceKey = src.sourceKey;
	out.origin = hitPos + hitNormal * offset;
	out.normal = hitNormal;
	out.aimDir = aimDir;
	out.color = vplColor;
	out.range = idMath::ClampFloat( 260.0f, 640.0f, 220.0f + dAvg * 1.50f );
	out.lampRadius = idMath::ClampFloat( 22.0f, 64.0f, 20.0f + spotRadius * 0.35f );
	const float eyeDist = Max( ( out.origin - view->vieworg ).Length(), 64.0f );
	out.priority = src.isFlashlight ? 1.0e9f : ( MaxChannel( out.color ) * out.range / eyeDist );
	out.isFlashlight = src.isFlashlight;
	return true;
}

static bool TraceOmniBounce( const bounceSource_t& src, const renderView_t* view, float timeSec, float gain, const idVec3* prevNormal, bounceCandidate_t& out )
{
	static const idVec3 dirs[6] =
	{
		idVec3(  1.0f,  0.0f,  0.0f ),
		idVec3( -1.0f,  0.0f,  0.0f ),
		idVec3(  0.0f,  1.0f,  0.0f ),
		idVec3(  0.0f, -1.0f,  0.0f ),
		idVec3(  0.0f,  0.0f,  1.0f ),
		idVec3(  0.0f,  0.0f, -1.0f )
	};

	const renderLight_t& rl = *src.light;
	const idVec3 startOrigin = rl.origin + rl.axis * rl.lightCenter;
	const float traceLen = Min( src.range, 320.0f );

	bool found = false;
	float bestScore = -1.0f;
	idVec3 bestHitPos( 0.0f, 0.0f, 0.0f );
	idVec3 bestNormal( 0.0f, 0.0f, 1.0f );
	idVec3 bestColor( 0.0f, 0.0f, 0.0f );
	float bestDist = 0.0f;

	for( int i = 0; i < 6; i++ )
	{
		trace_t tr;
		gameLocal.clip.TracePoint( tr, startOrigin, startOrigin + dirs[i] * traceLen, BOUNCE_TRACE_MASK, src.passEntity );
		if( !TraceHitValid( tr ) )
		{
			continue;
		}
		idVec3 norm = tr.c.normal;
		if( norm.Normalize() < 1e-4f )
		{
			continue;
		}
		const float dist = tr.fraction * traceLen;
		const float atten = EvalEmitterFalloff( rl.emitter, src.range, dist );
		idVec3 albedo;
		float metallic = 0.0f;
		LookupHitAlbedo( tr, timeSec, albedo, metallic );
		const idVec3 effAlbedo = albedo;
		float score = atten * Max( BounceLuma( effAlbedo ), 0.01f );
		if( prevNormal != NULL && ( norm * ( *prevNormal ) ) > 0.5f )
		{
			score *= 1.15f;
		}
		if( !found || score > bestScore )
		{
			const float scale = atten * ( 0.85f * gain );
			const idVec3 candidateColor(
				Min( src.color.x * effAlbedo.x * scale, 2.5f ),
				Min( src.color.y * effAlbedo.y * scale, 2.5f ),
				Min( src.color.z * effAlbedo.z * scale, 2.5f )
			);
			found = true;
			bestScore = score;
			bestHitPos = tr.endpos;
			bestNormal = norm;
			bestColor = candidateColor;
			bestDist = dist;
		}
	}

	if( !found || MaxChannel( bestColor ) <= 0.004f )
	{
		return false;
	}

	const float offset = idMath::ClampFloat( 4.0f, 12.0f, bestDist * 0.35f );
	out.sourceKey = src.sourceKey;
	out.origin = bestHitPos + bestNormal * offset;
	out.normal = bestNormal;
	out.aimDir = bestNormal;
	out.color = bestColor;
	out.range = idMath::ClampFloat( 200.0f, 520.0f, src.range * 1.65f + 100.0f );
	out.lampRadius = idMath::ClampFloat( 20.0f, 56.0f, 18.0f + bestDist * 0.25f );
	const float eyeDist = Max( ( out.origin - view->vieworg ).Length(), 64.0f );
	out.priority = MaxChannel( out.color ) * out.range / eyeDist;
	out.isFlashlight = false;
	return true;
}

void idDynamicBounceSystem::Clear()
{
	memset( slots, 0, sizeof( slots ) );
	for( int i = 0; i < MAX_SLOTS; i++ )
	{
		slots[i].lightDefHandle = -1;
	}
	if( extraSources.Num() > 0 )
	{
		extraSources.Clear();
	}
	lastViewTimeMs = -1;
}

void idDynamicBounceSystem::FreeSlot( bounceSlot_t& slot )
{
	if( slot.lightDefHandle != -1 && gameRenderWorld != NULL )
	{
		gameRenderWorld->FreeLightDef( slot.lightDefHandle );
	}
	memset( &slot, 0, sizeof( slot ) );
	slot.lightDefHandle = -1;
}

void idDynamicBounceSystem::FreeSlots()
{
	for( int i = 0; i < MAX_SLOTS; i++ )
	{
		FreeSlot( slots[i] );
	}
	lastViewTimeMs = -1;
}

void idDynamicBounceSystem::Shutdown()
{
	FreeSlots();
	if( extraSources.Num() > 0 )
	{
		extraSources.Clear();
	}
}

void idDynamicBounceSystem::RegisterExtraSource( idEntity* ent )
{
	if( ent == NULL || ent->entityNumber < 0 || ent->entityNumber >= MAX_GENTITIES )
	{
		return;
	}
	const int entNum = ent->entityNumber;
	const int spawnId = gameLocal.spawnIds[entNum];
	for( int i = 0; i < extraSources.Num(); i++ )
	{
		if( extraSources[i].entNum == entNum && extraSources[i].spawnId == spawnId )
		{
			return;
		}
	}
	extraSource_t src;
	src.entNum = entNum;
	src.spawnId = spawnId;
	extraSources.Append( src );
}

void idDynamicBounceSystem::PushSlotLight( bounceSlot_t& slot )
{
	if( gameRenderWorld == NULL )
	{
		return;
	}

	renderLight_t& rl = slot.renderLight;
	memset( &rl, 0, sizeof( rl ) );
	rl.origin = slot.origin;

	idVec3 fwd = slot.aimDir;
	if( fwd.Normalize() < 1e-4f )
	{
		fwd.Set( 1.0f, 0.0f, 0.0f );
	}
	idVec3 left, up;
	fwd.OrthogonalBasis( left, up );
	left = left - fwd * ( left * fwd );
	if( left.Normalize() < 1e-4f )
	{
		const idVec3 ref = ( idMath::Fabs( fwd.z ) < 0.9f ) ? idVec3( 0.0f, 0.0f, 1.0f ) : idVec3( 1.0f, 0.0f, 0.0f );
		left = ref.Cross( fwd );
		left.Normalize();
	}
	up = fwd.Cross( left );
	up.Normalize();
	rl.axis[0] = fwd;
	rl.axis[1] = left;
	rl.axis[2] = up;

	rl.pointLight = false;
	rl.noSpecularDiffuseOnly = true;
	rl.noShadows = !slot.castsShadow;
	rl.forceShadows = slot.castsShadow;
	rl.volumetricMode = 2;
	rl.noGlow = true;
	rl.lampRadius = slot.lampRadius;
	rl.shadowSoftness = slot.castsShadow ? 3.5f : 0.0f;
	rl.dynamicShadowFlags = RL_DYNSHADOW_LOD256 | RL_DYNSHADOW_FAST_PCF | RL_DYNSHADOW_TRANSIENT;

	rl.lightRadius.Set( slot.range, slot.range, slot.range );
	rl.target.Set( slot.range, 0.0f, 0.0f );
	rl.right.Set( 0.0f, -slot.range * BOUNCE_VPL_TAN_HALF, 0.0f );
	rl.up.Set( 0.0f, 0.0f, slot.range * BOUNCE_VPL_TAN_HALF );
	rl.end = rl.target;
	rl.start.Zero();

	rl.shader = NULL;
	rl.shaderParms[SHADERPARM_RED] = Max( slot.color.x, 0.0f );
	rl.shaderParms[SHADERPARM_GREEN] = Max( slot.color.y, 0.0f );
	rl.shaderParms[SHADERPARM_BLUE] = Max( slot.color.z, 0.0f );
	rl.shaderParms[SHADERPARM_ALPHA] = 1.0f;

	rl.emitter.enabled = true;
	rl.emitter.shape = EM_SPOT;
	rl.emitter.falloff = EMF_INVSQUARE_CLAMPED;
	rl.emitter.size = Max( slot.range * 0.65f, 32.0f );
	rl.emitter.start = 0.0f;
	rl.emitter.coneH = BOUNCE_VPL_CONE_DEG;
	rl.emitter.coneV = BOUNCE_VPL_CONE_DEG;
	rl.emitter.tanHalfH = BOUNCE_VPL_TAN_HALF;
	rl.emitter.tanHalfV = BOUNCE_VPL_TAN_HALF;
	rl.emitter.penumbra = 1.0f;
	rl.emitter.squareness = 2.0f;
	rl.emitter.pattern = EMP_NONE;
	rl.emitter.patternScale = 1.0f;
	rl.emitter.effectSpeed = 1.0f;
	rl.emitter.effectAmount = 1.0f;
	rl.emitter.energyClamp = true;
	rl.emitter.textureMode = EMT_OWN;

	if( slot.lightDefHandle != -1 )
	{
		gameRenderWorld->UpdateLightDef( slot.lightDefHandle, &rl );
	}
	else
	{
		slot.lightDefHandle = gameRenderWorld->AddLightDef( &rl );
	}
}

void idDynamicBounceSystem::Update( const renderView_t* view, idPlayer* player )
{
	const int maxVpls = idMath::ClampInt( 0, MAX_SLOTS, g_bounceVplMax.GetInteger() );
	if( !g_dynamicEmitterLights.GetBool() || !g_dynamicBounceVpls.GetBool() || maxVpls <= 0 || gameRenderWorld == NULL || view == NULL )
	{
		FreeSlots();
		return;
	}

	const int viewTimeMs = view->time[0];
	const float timeSec = ( float )viewTimeMs * 0.001f;
	const float dtSec = ( lastViewTimeMs >= 0 ) ? ( ( float )( viewTimeMs - lastViewTimeMs ) * 0.001f ) : 0.0f;
	const bool snapInstant = ( lastViewTimeMs < 0 || dtSec < 0.0f || dtSec > 0.25f );
	lastViewTimeMs = viewTimeMs;

	bounceSource_t sources[BOUNCE_MAX_SOURCES];
	int numSources = 0;

	const idWeapon* flashEnt = ( player != NULL ) ? player->flashlight.GetEntity() : NULL;
	const idWeapon* weaponEnt = ( player != NULL ) ? player->weapon.GetEntity() : NULL;

	auto gatherWeaponLights = [&]( const idWeapon* weap, bool includeFlash )
	{
		if( weap == NULL )
		{
			return;
		}
		const uint64 baseKey = MakeEntitySourceBaseKey( weap );
		const bool isFlashWeapon = weap->IsFlashlightLight();
		const renderLight_t& mf = weap->GetMuzzleFlashLight();
		const renderLight_t& wmf = weap->GetWorldMuzzleFlashLight();
		if( includeFlash || !isFlashWeapon )
		{
			const uint64 key = isFlashWeapon ? 1ULL : ( baseKey | 1ULL );
			const int prevSources = numSources;
			TryAddSource( sources, numSources, key, mf, weap->GetMuzzleFlashHandle(), player, isFlashWeapon && mf.emitter.shape == EM_SPOT, view, timeSec );
			if( !isFlashWeapon || numSources == prevSources )
			{
				const uint64 wkey = isFlashWeapon ? 1ULL : ( baseKey | 3ULL );
				TryAddSource( sources, numSources, wkey, wmf, weap->GetWorldMuzzleFlashHandle(), player, isFlashWeapon && wmf.emitter.shape == EM_SPOT, view, timeSec );
			}
		}
		if( !isFlashWeapon )
		{
			TryAddSource( sources, numSources, baseKey | 2ULL, weap->GetNozzleGlowLight(), weap->GetNozzleGlowHandle(), player, false, view, timeSec );
			const idHashTable<WeaponLight_t>& wLights = weap->GetWeaponLights();
			for( int i = 0; i < wLights.Num() && i < 220; i++ )
			{
				const WeaponLight_t* wl = wLights.GetIndex( i );
				if( wl != NULL && wl->active )
				{
					TryAddSource( sources, numSources, baseKey | ( uint64 )( 16 + i ), wl->light, wl->lightHandle, player, false, view, timeSec );
				}
			}
		}
	};

	if( flashEnt != NULL )
	{
		gatherWeaponLights( flashEnt, true );
	}
	if( weaponEnt != NULL )
	{
		gatherWeaponLights( weaponEnt, weaponEnt->IsFlashlightLight() );
	}

	for( idEntity* ent = gameLocal.activeEntities.Next(); ent != NULL; ent = ent->activeNode.Next() )
	{
		if( ent == flashEnt || ent == weaponEnt )
		{
			continue;
		}
		const uint64 baseKey = MakeEntitySourceBaseKey( ent );
		if( ent->IsType( idProjectile::Type ) )
		{
			const idProjectile* proj = static_cast<const idProjectile*>( ent );
			TryAddSource( sources, numSources, baseKey | 1ULL, proj->GetRenderLight(), proj->GetLightDefHandle(), ent, false, view, timeSec );
		}
		else if( ent->IsType( idExplodingBarrel::Type ) )
		{
			const idExplodingBarrel* barrel = static_cast<const idExplodingBarrel*>( ent );
			TryAddSource( sources, numSources, baseKey | 1ULL, barrel->GetRenderLight(), barrel->GetLightDefHandle(), ent, false, view, timeSec );
		}
		else if( ent->IsType( idAI::Type ) )
		{
			const idAI* ai = static_cast<const idAI*>( ent );
			TryAddSource( sources, numSources, baseKey | 1ULL, ai->GetWorldMuzzleFlash(), ai->GetWorldMuzzleFlashHandle(), ent, false, view, timeSec );
		}
		else if( ent->IsType( idEntityFx::Type ) )
		{
			const idEntityFx* fx = static_cast<const idEntityFx*>( ent );
			const idList<idFXLocalAction, TAG_FX>& acts = fx->GetActions();
			for( int i = 0; i < acts.Num() && i < 220; i++ )
			{
				TryAddSource( sources, numSources, baseKey | ( uint64 )( 16 + i ), acts[i].renderLight, acts[i].lightDefHandle, ent, false, view, timeSec );
			}
		}
	}

	for( int i = 0; i < extraSources.Num(); i++ )
	{
		const int entNum = extraSources[i].entNum;
		if( entNum < 0 || entNum >= MAX_GENTITIES || gameLocal.spawnIds[entNum] != extraSources[i].spawnId )
		{
			continue;
		}
		idEntity* ent = gameLocal.entities[entNum];
		if( ent == NULL )
		{
			continue;
		}
		const uint64 baseKey = MakeEntitySourceBaseKey( ent );
		if( ent->IsType( idLight::Type ) )
		{
			const idLight* light = static_cast<const idLight*>( ent );
			if( light->IsDynamicWelderLight() )
			{
				TryAddSource( sources, numSources, baseKey | 1ULL, light->GetRenderLight(), light->GetLightDefHandle(), ent, false, view, timeSec );
			}
		}
		else if( ent->IsType( idFuncEmitter::Type ) )
		{
			const idFuncEmitter* fe = static_cast<const idFuncEmitter*>( ent );
			if( fe->HasBounceSparkLight() )
			{
				TryAddSource( sources, numSources, baseKey | 1ULL, fe->GetSparkLight(), fe->GetSparkLightDefHandle(), ent, false, view, timeSec );
			}
		}
	}

	const float gain = Max( g_bounceVplGain.GetFloat(), 0.0f );
	bounceCandidate_t candidates[MAX_SLOTS];
	int numCandidates = 0;
	if( gain > 0.0f )
	{
		for( int i = 0; i < numSources; i++ )
		{
			const idVec3* prevNormal = NULL;
			if( !sources[i].isSpot )
			{
				for( int k = 0; k < MAX_SLOTS; k++ )
				{
					if( slots[k].active && slots[k].sourceKey == sources[i].sourceKey )
					{
						prevNormal = &slots[k].normal;
						break;
					}
				}
			}
			bounceCandidate_t cand;
			const bool ok = sources[i].isSpot
				? TraceSpotBounce( sources[i], view, timeSec, gain, cand )
				: TraceOmniBounce( sources[i], view, timeSec, gain, prevNormal, cand );
			if( ok && numCandidates < MAX_SLOTS )
			{
				candidates[numCandidates++] = cand;
			}
		}
	}

	// Sort candidates descending by priority (flashlight first)
	for( int i = 1; i < numCandidates; i++ )
	{
		bounceCandidate_t key = candidates[i];
		int j = i - 1;
		while( j >= 0 && candidates[j].priority < key.priority )
		{
			candidates[j + 1] = candidates[j];
			j--;
		}
		candidates[j + 1] = key;
	}
	if( numCandidates > maxVpls )
	{
		numCandidates = maxVpls;
	}

	bool slotMatched[MAX_SLOTS];
	memset( slotMatched, 0, sizeof( slotMatched ) );

	const float posAlpha = snapInstant ? 1.0f : ( 1.0f - expf( -dtSec / 0.040f ) );
	const float decayFactor = snapInstant ? 0.0f : expf( -dtSec / 0.090f );

	for( int c = 0; c < numCandidates; c++ )
	{
		const bounceCandidate_t& cand = candidates[c];
		int slotIdx = -1;
		for( int i = 0; i < MAX_SLOTS; i++ )
		{
			if( slots[i].active && slots[i].sourceKey == cand.sourceKey )
			{
				slotIdx = i;
				break;
			}
		}
		if( slotIdx < 0 )
		{
			for( int i = 0; i < MAX_SLOTS; i++ )
			{
				if( !slots[i].active )
				{
					slotIdx = i;
					break;
				}
			}
		}
		if( slotIdx < 0 )
		{
			int evictIdx = -1;
			float minPrio = cand.priority;
			for( int i = 0; i < MAX_SLOTS; i++ )
			{
				if( !slotMatched[i] && slots[i].priority < minPrio )
				{
					minPrio = slots[i].priority;
					evictIdx = i;
				}
			}
			if( evictIdx < 0 )
			{
				continue;
			}
			slotIdx = evictIdx;
		}

		bounceSlot_t& slot = slots[slotIdx];
		const bool newlyActivated = !slot.active || slot.sourceKey != cand.sourceKey;
		const bool jumpSnap = newlyActivated || snapInstant
			|| ( cand.origin - slot.origin ).LengthSqr() > ( 180.0f * 180.0f )
			|| ( cand.normal * slot.normal ) < 0.25f;

		if( jumpSnap )
		{
			slot.origin = cand.origin;
			slot.normal = cand.normal;
			slot.aimDir = cand.aimDir;
			slot.color = cand.color;
			slot.range = cand.range;
			slot.lampRadius = cand.lampRadius;
		}
		else
		{
			slot.origin += ( cand.origin - slot.origin ) * posAlpha;
			slot.normal += ( cand.normal - slot.normal ) * posAlpha;
			if( slot.normal.Normalize() < 1e-4f )
			{
				slot.normal = cand.normal;
			}
			slot.aimDir += ( cand.aimDir - slot.aimDir ) * posAlpha;
			if( slot.aimDir.Normalize() < 1e-4f )
			{
				slot.aimDir = cand.aimDir;
			}
			slot.color += ( cand.color - slot.color ) * posAlpha;
			slot.range += ( cand.range - slot.range ) * posAlpha;
			slot.lampRadius += ( cand.lampRadius - slot.lampRadius ) * posAlpha;
		}

		slot.sourceKey = cand.sourceKey;
		slot.priority = cand.priority;
		slot.isFlashlight = cand.isFlashlight;
		slot.active = true;
		slot.lastSeenTimeMs = viewTimeMs;
		slotMatched[slotIdx] = true;
	}

	for( int i = 0; i < MAX_SLOTS; i++ )
	{
		if( !slots[i].active || slotMatched[i] )
		{
			continue;
		}
		if( snapInstant )
		{
			FreeSlot( slots[i] );
			continue;
		}
		slots[i].color *= decayFactor;
		const float eyeDist = Max( ( slots[i].origin - view->vieworg ).Length(), 64.0f );
		slots[i].priority = ( slots[i].isFlashlight ? 1.0e8f : 0.0f ) + MaxChannel( slots[i].color ) * slots[i].range / eyeDist;
		if( MaxChannel( slots[i].color ) < 0.004f )
		{
			FreeSlot( slots[i] );
		}
	}

	// Assign shadows to the top g_bounceVplMaxShadows active slots
	bool hadShadow[MAX_SLOTS];
	int activeOrder[MAX_SLOTS];
	int numActive = 0;
	for( int i = 0; i < MAX_SLOTS; i++ )
	{
		hadShadow[i] = slots[i].castsShadow;
		if( slots[i].active )
		{
			slots[i].castsShadow = false;
			activeOrder[numActive++] = i;
		}
	}
	for( int i = 1; i < numActive; i++ )
	{
		const int idx = activeOrder[i];
		int j = i - 1;
		while( j >= 0 && slots[activeOrder[j]].priority < slots[idx].priority )
		{
			activeOrder[j + 1] = activeOrder[j];
			j--;
		}
		activeOrder[j + 1] = idx;
	}
	while( numActive > maxVpls )
	{
		FreeSlot( slots[activeOrder[--numActive]] );
	}

	for( int i = 1; i < numActive; i++ )
	{
		const int idx = activeOrder[i];
		const float idxScore = slots[idx].priority * ( hadShadow[idx] ? 1.15f : 1.0f );
		int j = i - 1;
		while( j >= 0 && ( slots[activeOrder[j]].priority * ( hadShadow[activeOrder[j]] ? 1.15f : 1.0f ) ) < idxScore )
		{
			activeOrder[j + 1] = activeOrder[j];
			j--;
		}
		activeOrder[j + 1] = idx;
	}

	const int maxShadows = idMath::ClampInt( 0, MAX_SLOTS, g_bounceVplMaxShadows.GetInteger() );
	for( int rank = 0; rank < numActive; rank++ )
	{
		bounceSlot_t& slot = slots[activeOrder[rank]];
		slot.castsShadow = ( rank < maxShadows );
		PushSlotLight( slot );
	}
}
