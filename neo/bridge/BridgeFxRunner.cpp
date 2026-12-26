/*
===========================================================================
Sink Render Bridge (SRB) - Standalone idDeclFX Runner
===========================================================================
*/
#include "precompiled.h"
#pragma hdrstop

#include "BridgeFxRunner.h"
#include "../renderer/SpawnArgParsers.h"
#include "../renderer/ModelManager.h"
#if !defined( DMAP )
#include "../d3xp/anim/Anim.h"
#endif

static bool FxHasValue( const idStr& s )
{
	return s.Length() > 0 && s.Icmp( "<none>" ) != 0;
}

bool SRB_BuildDefaultPoseJoints( const idRenderModel* mdl, idJointMat*& outJoints, int& outNumJoints )
{
	outJoints = NULL;
	outNumJoints = 0;
	if( mdl == NULL )
	{
		return false;
	}
	const int numJoints = mdl->NumJoints();
	const idJointQuat* defaultPose = mdl->GetDefaultPose();
	const idMD5Joint* md5Joints = mdl->GetJoints();
	if( numJoints <= 0 || defaultPose == NULL || md5Joints == NULL )
	{
		return false;
	}
	idJointMat* mats = ( idJointMat* )Mem_ClearedAlloc( SIMD_ROUND_JOINTS( numJoints ) * sizeof( idJointMat ), TAG_JOINTMAT );
	SIMDProcessor->ConvertJointQuatsToJointMats( mats, defaultPose, numJoints );
	for( int i = 0; i < numJoints; ++i )
	{
		const int p = ( md5Joints[i].parent != NULL ) ? ( int )( md5Joints[i].parent - md5Joints ) : -1;
		if( p >= 0 && p < i )
		{
			mats[i] *= mats[p];
		}
	}
	SIMD_INIT_LAST_JOINT( mats, numJoints );
	outJoints = mats;
	outNumJoints = numJoints;
	return true;
}

static float BridgeFx_ResolveDynamicLightRadius( const idFXSingleAction& fxaction )
{
	if( !cvarSystem->GetCVarBool( "g_dynamicEmitterLights" ) || fxaction.lightRadius <= 0.0f )
	{
		return fxaction.lightRadius;
	}
	if( fxaction.data.Icmp( "lights/sparks_sound" ) == 0 )
	{
		return Max( fxaction.lightRadius, 160.0f );
	}
	const float minR = Max( cvarSystem->GetCVarFloat( "g_projectileMinLightRadius" ), 0.0f );
	return Max( fxaction.lightRadius, minR );
}

idBridgeFxInstance::idBridgeFxInstance()
	: renderWorld( NULL )
	, fxEffect( NULL )
	, origin( vec3_origin )
	, axis( mat3_identity )
	, startedTimeMs( -1 )
	, lastTickMs( -1 )
	, prepareModelFn( NULL )
	, prepareModelUser( NULL )
{
	rng.SetSeed( 1337 );
}

void idBridgeFxInstance::SetModelPrepareCallback( srbPrepareModelFn fn, void* userData )
{
	prepareModelFn = fn;
	prepareModelUser = userData;
}

idBridgeFxInstance::~idBridgeFxInstance()
{
	CleanUp();
}

void idBridgeFxInstance::CleanUp()
{
	for( int i = 0; i < actions.Num(); i++ )
	{
		if( renderWorld != NULL )
		{
			if( actions[i].lightDefHandle != -1 )
			{
				renderWorld->FreeLightDef( actions[i].lightDefHandle );
				actions[i].lightDefHandle = -1;
			}
			if( actions[i].modelDefHandle != -1 )
			{
				renderWorld->FreeEntityDef( actions[i].modelDefHandle );
				actions[i].modelDefHandle = -1;
			}
		}
		if( actions[i].defaultJoints != NULL )
		{
			Mem_Free16( actions[i].defaultJoints );
			actions[i].defaultJoints = NULL;
			actions[i].numDefaultJoints = 0;
		}
	}
	actions.Clear();
}

void idBridgeFxInstance::Setup( idRenderWorld* world, const char* fxDeclName, const idVec3& org, const idMat3& ax, int startTimeMs )
{
	CleanUp();
	renderWorld = world;
	origin = org;
	axis = ax;
	fxName = fxDeclName ? fxDeclName : "";
	fxEffect = NULL;
	startedTimeMs = -1;
	lastTickMs = -1;

	if( fxName.IsEmpty() || renderWorld == NULL )
	{
		return;
	}
	fxEffect = static_cast<const idDeclFX*>( declManager->FindType( DECL_FX, fxName.c_str(), false ) );
	if( fxEffect == NULL )
	{
		return;
	}

	actions.SetNum( fxEffect->events.Num() );
	for( int i = 0; i < actions.Num(); i++ )
	{
		LocalAction& la = actions[i];
		memset( &la.renderLight, 0, sizeof( la.renderLight ) );
		memset( &la.renderEntity, 0, sizeof( la.renderEntity ) );
		la.lightDefHandle = -1;
		la.modelDefHandle = -1;
		la.defaultJoints = NULL;
		la.numDefaultJoints = 0;
		la.delay = 0.0f;
		la.start = -1;
		la.decalDropped = false;
	}
	Trigger( startTimeMs );
}

void idBridgeFxInstance::SetTransform( const idVec3& org, const idMat3& ax )
{
	origin = org;
	axis = ax;
	if( fxEffect == NULL || renderWorld == NULL )
	{
		return;
	}
	for( int i = 0; i < actions.Num() && i < fxEffect->events.Num(); i++ )
	{
		const idFXSingleAction& fxaction = fxEffect->events[i];
		LocalAction& la = actions[i];
		if( la.lightDefHandle != -1 && fxaction.sibling == -1 )
		{
			la.renderLight.origin = origin + axis * fxaction.offset;
			la.renderLight.axis = axis;
			renderWorld->UpdateLightDef( la.lightDefHandle, &la.renderLight );
		}
		if( la.modelDefHandle != -1 && fxaction.sibling == -1 )
		{
			la.renderEntity.origin = origin + axis * fxaction.offset;
			la.renderEntity.axis = fxaction.explicitAxis ? fxaction.axis : axis;
			renderWorld->UpdateEntityDef( la.modelDefHandle, &la.renderEntity );
		}
	}
}

void idBridgeFxInstance::Trigger( int timeMs )
{
	if( fxEffect == NULL || renderWorld == NULL )
	{
		return;
	}
	// Clean active handles and re-arm all action slots deterministically
	for( int i = 0; i < actions.Num(); i++ )
	{
		if( actions[i].lightDefHandle != -1 )
		{
			renderWorld->FreeLightDef( actions[i].lightDefHandle );
			actions[i].lightDefHandle = -1;
		}
		if( actions[i].modelDefHandle != -1 )
		{
			renderWorld->FreeEntityDef( actions[i].modelDefHandle );
			actions[i].modelDefHandle = -1;
		}
		if( actions[i].defaultJoints != NULL )
		{
			Mem_Free16( actions[i].defaultJoints );
			actions[i].defaultJoints = NULL;
			actions[i].numDefaultJoints = 0;
		}
	}

	rng.SetSeed( 1337 );
	startedTimeMs = timeMs;
	lastTickMs = timeMs;
	actions.SetNum( fxEffect->events.Num() );

	for( int i = 0; i < fxEffect->events.Num(); i++ )
	{
		const idFXSingleAction& fxaction = fxEffect->events[i];
		LocalAction& la = actions[i];
		memset( &la.renderLight, 0, sizeof( la.renderLight ) );
		memset( &la.renderEntity, 0, sizeof( la.renderEntity ) );
		la.lightDefHandle = -1;
		la.modelDefHandle = -1;
		la.defaultJoints = NULL;
		la.numDefaultJoints = 0;
		la.decalDropped = false;
		la.start = timeMs;
		if( fxaction.delay < 0.0f )
		{
			la.delay = 0.0f;
			la.start = -1; // waits for 'fire' trigger
		}
		else if( fxaction.random1 != 0.0f || fxaction.random2 != 0.0f )
		{
			la.delay = fxaction.random1 + rng.RandomFloat() * ( fxaction.random2 - fxaction.random1 );
		}
		else
		{
			la.delay = fxaction.delay;
		}
	}
}

void idBridgeFxInstance::OnDeclReloaded( const idDeclFX* reloadedDecl, int currentTimeMs )
{
	if( fxName.IsEmpty() )
	{
		return;
	}
	if( reloadedDecl == NULL || reloadedDecl == fxEffect || idStr::Icmp( reloadedDecl->GetName(), fxName.c_str() ) == 0 )
	{
		Setup( renderWorld, fxName.c_str(), origin, axis, currentTimeMs );
	}
}

void idBridgeFxInstance::ApplyFade( const idFXSingleAction& fxaction, LocalAction& laction, int timeMs, int actualStart )
{
	if( fxaction.fadeInTime == 0.0f && fxaction.fadeOutTime == 0.0f )
	{
		return;
	}
	float fadePct = 1.0f;
	if( fxaction.fadeInTime > 0.0f )
	{
		const float elapsed = ( float )( timeMs - actualStart ) * 0.001f;
		if( elapsed < fxaction.fadeInTime )
		{
			fadePct = idMath::ClampFloat( 0.0f, 1.0f, elapsed / fxaction.fadeInTime );
		}
	}
	if( fxaction.fadeOutTime > 0.0f && fxaction.duration > 0.0f )
	{
		const float remaining = fxaction.duration - ( float )( timeMs - actualStart ) * 0.001f;
		if( remaining < fxaction.fadeOutTime )
		{
			fadePct = Min( fadePct, idMath::ClampFloat( 0.0f, 1.0f, remaining / fxaction.fadeOutTime ) );
		}
	}

	if( laction.lightDefHandle != -1 )
	{
		laction.renderLight.shaderParms[SHADERPARM_RED]   = fxaction.lightColor.x * fadePct;
		laction.renderLight.shaderParms[SHADERPARM_GREEN] = fxaction.lightColor.y * fadePct;
		laction.renderLight.shaderParms[SHADERPARM_BLUE]  = fxaction.lightColor.z * fadePct;
		renderWorld->UpdateLightDef( laction.lightDefHandle, &laction.renderLight );
	}
	if( laction.modelDefHandle != -1 )
	{
		laction.renderEntity.shaderParms[SHADERPARM_RED]   = fadePct;
		laction.renderEntity.shaderParms[SHADERPARM_GREEN] = fadePct;
		laction.renderEntity.shaderParms[SHADERPARM_BLUE]  = fadePct;
		laction.renderEntity.shaderParms[SHADERPARM_ALPHA] = fadePct;
		renderWorld->UpdateEntityDef( laction.modelDefHandle, &laction.renderEntity );
	}
}

void idBridgeFxInstance::StepAt( int timeMs )
{
	if( fxEffect == NULL || renderWorld == NULL )
	{
		return;
	}
	const int count = Min( actions.Num(), fxEffect->events.Num() );
	for( int ieff = 0; ieff < count; ieff++ )
	{
		const idFXSingleAction& fxaction = fxEffect->events[ieff];
		LocalAction& laction = actions[ieff];

		if( laction.start == -1 )
		{
			continue;
		}

		const int delayMs = ( laction.delay > 0.0f ) ? ( int )( laction.delay * 1000.0f ) : 0;
		const int actualStart = laction.start + delayMs;
		if( timeMs < actualStart )
		{
			continue;
		}

		// Guard duration == 0.0f (Carbon medium risk #4)
		const float durMs = ( fxaction.duration > 0.0f ) ? ( 1000.0f * fxaction.duration ) : 1.0f;
		const float pct = ( float )( timeMs - actualStart ) / durMs;
		if( fxaction.duration > 0.0f && pct >= 1.0f )
		{
			// Free expired own handles unless a sibling uses them
			if( fxaction.sibling == -1 )
			{
				if( laction.lightDefHandle != -1 )
				{
					renderWorld->FreeLightDef( laction.lightDefHandle );
					laction.lightDefHandle = -1;
				}
				if( laction.modelDefHandle != -1 )
				{
					renderWorld->FreeEntityDef( laction.modelDefHandle );
					laction.modelDefHandle = -1;
				}
				if( laction.defaultJoints != NULL )
				{
					Mem_Free16( laction.defaultJoints );
					laction.defaultJoints = NULL;
					laction.numDefaultJoints = 0;
				}
			}
			laction.start = -1;
			if( fxaction.restart > 0.0f )
			{
				if( fxaction.random1 != 0.0f || fxaction.random2 != 0.0f )
				{
					laction.delay = fxaction.random1 + rng.RandomFloat() * ( fxaction.random2 - fxaction.random1 );
				}
				else
				{
					laction.delay = fxaction.delay;
				}
				laction.start = timeMs;
			}
			continue;
		}

		if( FxHasValue( fxaction.fire ) )
		{
			for( int j = 0; j < count; j++ )
			{
				if( FxHasValue( fxEffect->events[j].name ) && fxEffect->events[j].name.Icmp( fxaction.fire ) == 0 && actions[j].start == -1 )
				{
					actions[j].delay = 0.0f;
					actions[j].start = timeMs;
				}
			}
		}

		LocalAction* useAction = ( fxaction.sibling >= 0 && fxaction.sibling < count ) ? &actions[fxaction.sibling] : &laction;

		switch( fxaction.type )
		{
			case FX_ATTACHLIGHT:
			case FX_LIGHT:
			{
				if( useAction->lightDefHandle == -1 )
				{
					const float radius = Max( 1.0f, BridgeFx_ResolveDynamicLightRadius( fxaction ) );
					memset( &useAction->renderLight, 0, sizeof( renderLight_t ) );
					useAction->renderLight.origin = origin + axis * fxaction.offset;
					useAction->renderLight.axis = axis;
					useAction->renderLight.lightRadius.Set( radius, radius, radius );
					useAction->renderLight.shader = FxHasValue( fxaction.data ) ? declManager->FindMaterial( fxaction.data, false ) : NULL;
					useAction->renderLight.shaderParms[SHADERPARM_RED]        = fxaction.lightColor.x;
					useAction->renderLight.shaderParms[SHADERPARM_GREEN]      = fxaction.lightColor.y;
					useAction->renderLight.shaderParms[SHADERPARM_BLUE]       = fxaction.lightColor.z;
					useAction->renderLight.shaderParms[SHADERPARM_TIMESCALE]  = 1.0f;
					useAction->renderLight.shaderParms[SHADERPARM_TIMEOFFSET] = -MS2SEC( timeMs );
					useAction->renderLight.pointLight = true;
					if( !R_ConfigureDynamicOmniEmitter( useAction->renderLight ) && fxaction.noshadows )
					{
						useAction->renderLight.noShadows = true;
						useAction->renderLight.volumetricMode = 1;
					}
					useAction->renderLight.dynamicShadowFlags |= RL_DYNSHADOW_TRANSIENT;
					useAction->lightDefHandle = renderWorld->AddLightDef( &useAction->renderLight );

					if( fxaction.noshadows )
					{
						for( int j = 0; j < count; j++ )
						{
							if( actions[j].modelDefHandle != -1 )
							{
								actions[j].renderEntity.noShadow = true;
								renderWorld->UpdateEntityDef( actions[j].modelDefHandle, &actions[j].renderEntity );
							}
						}
					}
				}
				ApplyFade( fxaction, *useAction, timeMs, actualStart );
				break;
			}
			case FX_PARTICLE:
			case FX_MODEL:
			case FX_ATTACHENTITY:
			{
				if( useAction->modelDefHandle == -1 && FxHasValue( fxaction.data ) )
				{
					idRenderModel* mdl = NULL;
					const idDeclSkin* defaultSkin = NULL;
					if( fxaction.type == FX_PARTICLE )
					{
						if( declManager->FindType( DECL_PARTICLE, fxaction.data.c_str(), false ) != NULL )
						{
							idStr prtName = fxaction.data;
							idStr ext;
							prtName.ExtractFileExtension( ext );
							if( ext.Icmp( "prt" ) != 0 )
							{
								prtName += ".prt";
							}
							mdl = renderModelManager->FindModel( prtName.c_str() );
						}
					}
					else
					{
#if !defined( DMAP )
						const idDeclModelDef* mdef = static_cast<const idDeclModelDef*>( declManager->FindType( DECL_MODELDEF, fxaction.data.c_str(), false ) );
						if( mdef != NULL && mdef->ModelHandle() != NULL )
						{
							mdl = mdef->ModelHandle();
							defaultSkin = mdef->GetDefaultSkin();
						}
#endif
						if( mdl == NULL )
						{
							mdl = renderModelManager->FindModel( fxaction.data.c_str() );
						}
					}

					if( mdl != NULL )
					{
						if( prepareModelFn != NULL )
						{
							prepareModelFn( mdl, prepareModelUser );
						}
						if( useAction->defaultJoints != NULL )
						{
							Mem_Free16( useAction->defaultJoints );
							useAction->defaultJoints = NULL;
							useAction->numDefaultJoints = 0;
						}
						memset( &useAction->renderEntity, 0, sizeof( renderEntity_t ) );
						useAction->renderEntity.hModel = mdl;
						useAction->renderEntity.customSkin = defaultSkin;
						useAction->renderEntity.origin = origin + axis * fxaction.offset;
						useAction->renderEntity.axis = fxaction.explicitAxis ? fxaction.axis : axis;
						useAction->renderEntity.noShadow = fxaction.noshadows;
						useAction->renderEntity.noDynamicInteractions = false;
						useAction->renderEntity.shaderParms[SHADERPARM_RED]        = 1.0f;
						useAction->renderEntity.shaderParms[SHADERPARM_GREEN]      = 1.0f;
						useAction->renderEntity.shaderParms[SHADERPARM_BLUE]       = 1.0f;
						useAction->renderEntity.shaderParms[SHADERPARM_ALPHA]      = 1.0f;
						useAction->renderEntity.shaderParms[SHADERPARM_TIMEOFFSET] = -MS2SEC( timeMs );
						useAction->renderEntity.shaderParms[SHADERPARM_DIVERSITY]  = 0.05f + 0.9f * rng.RandomFloat();
						useAction->renderEntity.shaderParms[SHADERPARM_PARTICLE_STOPTIME] = 0.0f;
						if( mdl->NumJoints() > 0 && SRB_BuildDefaultPoseJoints( mdl, useAction->defaultJoints, useAction->numDefaultJoints ) )
						{
							useAction->renderEntity.joints = useAction->defaultJoints;
							useAction->renderEntity.numJoints = useAction->numDefaultJoints;
							useAction->renderEntity.bounds = mdl->Bounds( NULL );
						}
						else
						{
							useAction->renderEntity.bounds = ( mdl->IsDynamicModel() == DM_STATIC )
								? mdl->Bounds( NULL )
								: mdl->Bounds( &useAction->renderEntity );
						}
						useAction->modelDefHandle = renderWorld->AddEntityDef( &useAction->renderEntity );
					}
				}
				ApplyFade( fxaction, *useAction, timeMs, actualStart );
				break;
			}
			case FX_DECAL:
			{
				if( !useAction->decalDropped && FxHasValue( fxaction.data ) && fxaction.size > 0.0f )
				{
					useAction->decalDropped = true;
					const idMaterial* mat = declManager->FindMaterial( fxaction.data.c_str(), false );
					if( mat != NULL )
					{
						static const idVec3 decalVerts[4] =
						{
							idVec3(  1.0f,  1.0f, 0.0f ),
							idVec3( -1.0f,  1.0f, 0.0f ),
							idVec3( -1.0f, -1.0f, 0.0f ),
							idVec3(  1.0f, -1.0f, 0.0f )
						};
						const float half = fxaction.size * 0.5f;
						const float depth = Max( 16.0f, fxaction.size * 0.5f );
						const idVec3 pos = origin + axis * fxaction.offset;
						idMat3 dAxis;
						dAxis[2] = ( fxaction.explicitAxis ? fxaction.axis[2] : -axis[2] );
						if( dAxis[2].Normalize() < 1e-4f )
						{
							dAxis[2].Set( 0.0f, 0.0f, -1.0f );
						}
						dAxis[2].NormalVectors( dAxis[0], dAxis[1] );
						const idVec3 windingOrigin = pos + depth * dAxis[2];
						const idVec3 projectionOrigin = pos - depth * dAxis[2];
						idFixedWinding w;
						w.Clear();
						w += idVec5( windingOrigin + ( dAxis * decalVerts[0] ) * half, idVec2( 1.0f, 1.0f ) );
						w += idVec5( windingOrigin + ( dAxis * decalVerts[1] ) * half, idVec2( 0.0f, 1.0f ) );
						w += idVec5( windingOrigin + ( dAxis * decalVerts[2] ) * half, idVec2( 0.0f, 0.0f ) );
						w += idVec5( windingOrigin + ( dAxis * decalVerts[3] ) * half, idVec2( 1.0f, 0.0f ) );
						renderWorld->ProjectDecalOntoWorld( w, projectionOrigin, true, depth * 0.5f, mat, timeMs );
					}
				}
				break;
			}
			case FX_SOUND:
			case FX_SHAKE:
			case FX_LAUNCH:
			case FX_SHOCKWAVE:
			default:
				break;
		}
	}
}

void idBridgeFxInstance::Tick( int timeMs )
{
	if( fxEffect == NULL || renderWorld == NULL )
	{
		return;
	}
	timeMs = Max( 0, timeMs );
	if( startedTimeMs < 0 )
	{
		Trigger( timeMs );
	}
	// Deterministic scrub / rewind support (bounded catch-up so large backward jumps never stall)
	if( timeMs < lastTickMs )
	{
		const int stepMs = 16;
		const int maxSteps = 256;
		const int startT = Max( 0, timeMs - stepMs * maxSteps );
		Trigger( startT );
		for( int t = startT; t < timeMs; t += stepMs )
		{
			StepAt( t );
		}
	}
	StepAt( timeMs );
	lastTickMs = timeMs;
}
