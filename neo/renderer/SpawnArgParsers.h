/*
===========================================================================
Sink Canonical SpawnArg Parsers (Shared between d3xp and Sink Render Bridge)
Single source of truth for parsing Doom 3 / Sink idDict spawnargs into
renderLight_t, renderEntity_t, renderEnvironmentProbe_t, renderFxVolume_t,
and renderMedia_t.
===========================================================================
*/
#ifndef RENDERER_SPAWNARG_PARSERS_H
#define RENDERER_SPAWNARG_PARSERS_H

#include "RenderWorld.h"
#include "FxVolume.h"
#include "MediaVolume.h"

class idDict;
class idDeclEntityDef;

void R_ParseBloomStyleFromDict( const idDict* args, renderBloomStyle_t& style );

void R_ParseSpawnArgsToRenderLight(
	const idDict*   args,
	renderLight_t*  renderLight,
	int             currentTimeMs,
	float           distanceScale = 1.0f,
	float           pixelScale = 1.0f,
	const idVec3*   optTargetOrigin = NULL );

void R_ParseSpawnArgsToRenderEntity(
	const idDict*          args,
	renderEntity_t*        renderEntity,
	const idDeclEntityDef* def,
	float                  distanceScale = 1.0f,
	float                  pixelScale = 1.0f,
	bool                   forceDynamicInteractions = false );

void R_ParseSpawnArgsToRenderEnvprobe(
	const idDict*             args,
	renderEnvironmentProbe_t* renderEnvprobe,
	int                       currentTimeMs );

void R_ParseSpawnArgsToFxVolume(
	const idDict*     args,
	renderFxVolume_t* outFx,
	const idBounds*   optLocalBounds,
	int               currentTimeMs,
	idVec3*           outLocalBoundsOffset = NULL );

void R_ParseSpawnArgsToMediaVolume(
	const idDict*   args,
	renderMedia_t*  outMedia,
	const idBounds* optLocalBounds,
	float*          outBottom = NULL,
	float*          outRestTop = NULL );

// Shared dynamic FX omni emitter upgrade (matches d3xp/Game_local_world.cpp)
bool R_ConfigureDynamicOmniEmitter( renderLight_t& rl, float sizeFraction = 0.08f, bool castShadows = true );

#endif /* RENDERER_SPAWNARG_PARSERS_H */
