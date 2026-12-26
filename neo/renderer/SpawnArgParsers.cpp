/*
===========================================================================
Sink Canonical SpawnArg Parsers (Shared between d3xp and Sink Render Bridge)
===========================================================================
*/
#include "precompiled.h"
#pragma hdrstop

#include <cmath>
#include "../cm/CollisionModel.h"
#include "SpawnArgParsers.h"
#include "Emitter.h"
#include "MediaLayers.h"
#include "RenderCommon.h"
#include "../framework/DeclEntityDef.h"
#include "../framework/DeclElement.h"
#if !defined( DMAP )
#include "../d3xp/anim/Anim.h"
#endif

static bool R_LightShapeKeyFloat( const idDict* args, const char* key, float& value )
{
	const idKeyValue* kv = args->FindKey( key );
	if( kv == NULL || kv->GetValue().IsEmpty() )
	{
		return false;
	}
	const char* text = kv->GetValue().c_str();
	char* end = NULL;
	const float read = strtof( text, &end );
	if( end == text || IEEE_FLT_IS_NAN( read ) || IEEE_FLT_IS_INF( read ) )
	{
		return false;
	}
	value = read;
	return true;
}

static void R_ParseLightShapeKeys( const idDict* args, renderLight_t* renderLight )
{
	float radius = 0.0f;
	renderLight->lampRadius = R_LightShapeKeyFloat( args, "lamp_radius", radius ) ? idMath::ClampFloat( 0.0f, 256.0f, radius ) : 0.0f;
	float softness = 0.0f;
	renderLight->shadowSoftness = ( R_LightShapeKeyFloat( args, "shadow_softness", softness ) && softness > 0.0f ) ? idMath::ClampFloat( 0.4f, 4.0f, softness ) : 0.0f;
	float sunAngle = 0.0f;
	renderLight->sunAngle = R_LightShapeKeyFloat( args, "sun_angle", sunAngle ) ? idMath::ClampFloat( 0.0f, 30.0f, sunAngle ) : 0.0f;
}

static void R_ParseSunAimKeys( const idDict* args, renderLight_t* renderLight )
{
	if( !renderLight->parallel || !renderLight->pointLight )
	{
		return;
	}
	float azimuth = 0.0f;
	float elevation = 45.0f;
	const bool gotAzimuth = R_LightShapeKeyFloat( args, "sun_azimuth", azimuth );
	const bool gotElevation = R_LightShapeKeyFloat( args, "sun_elevation", elevation );
	if( !gotAzimuth && !gotElevation )
	{
		return;
	}
	float length = renderLight->lightCenter.Length();
	if( !( length > 0.0f ) || IEEE_FLT_IS_INF( length ) )
	{
		length = 64.0f;
	}
	elevation = idMath::ClampFloat( -90.0f, 90.0f, elevation );
	length = Max( length, 1.0f );
	const float a = DEG2RAD( azimuth );
	const float e = DEG2RAD( elevation );
	const float horizontal = idMath::Cos( e );
	renderLight->lightCenter.Set( horizontal * idMath::Cos( a ) * length, horizontal * idMath::Sin( a ) * length, idMath::Sin( e ) * length );
}

static void R_ParseLightCausticsKeys( const idDict* args, renderLight_t* renderLight )
{
	renderLight->noSpecularDiffuseOnly = false;
	renderLight->bouncePad[0] = 0;
	if( !args->GetBool( "emit_caustics", "1" ) )
	{
		renderLight->causticMode = 2;
		renderLight->causticAmp8 = 0;
	}
	else if( args->FindKey( "caustics" ) != NULL )
	{
		const float amp = idMath::ClampFloat( 0.0f, 3.98f, args->GetFloat( "caustics", "0" ) );
		if( amp > 0.0f )
		{
			renderLight->causticMode = 1;
			renderLight->causticAmp8 = ( byte )idMath::ClampInt( 1, 255, idMath::Ftoi( amp * 64.0f + 0.5f ) );
		}
		else
		{
			renderLight->causticMode = 0;
			renderLight->causticAmp8 = 0;
		}
	}
	else
	{
		renderLight->causticMode = 0;
		renderLight->causticAmp8 = 0;
	}
}

static bool R_BloomKeyFloat( const idDict* args, const char* key, float minValue, float maxValue, float& value )
{
	const idKeyValue* kv = args->FindKey( key );
	if( kv == NULL )
	{
		return false;
	}
	const float read = ( float )atof( kv->GetValue() );
	if( IEEE_FLT_IS_NAN( read ) )
	{
		return false;
	}
	value = ( read < minValue ) ? minValue : ( ( read > maxValue ) ? maxValue : read );
	return true;
}

void R_ParseBloomStyleFromDict( const idDict* args, renderBloomStyle_t& style )
{
	int shape = args->GetInt( BLOOM_KEY_SHAPE, "0" );
	if( shape != BLOOM_STYLE_STAR && shape != BLOOM_STYLE_GLOW )
	{
		shape = BLOOM_STYLE_VIEW;
	}
	R_BloomStyleDefaults( style, shape );

	if( shape == BLOOM_STYLE_STAR )
	{
		const idKeyValue* spikes = args->FindKey( BLOOM_KEY_SPIKES );
		if( spikes != NULL )
		{
			style.spikes = ( byte )idMath::ClampInt( 1, 7, atoi( spikes->GetValue() ) );
		}
		R_BloomKeyFloat( args, BLOOM_KEY_SPIKE_ROTATION, 0.0f, 1.0f, style.spikeRotation );
		R_BloomKeyFloat( args, BLOOM_KEY_SPIKE_RADIUS, 0.0f, 1.0f, style.spikeRadius );
		R_BloomKeyFloat( args, BLOOM_KEY_SPIKE_BLUR, 0.0f, 1.0f, style.spikeBlur );
		R_BloomKeyFloat( args, BLOOM_KEY_SPIKE_SPREAD, 0.0f, 1.0f, style.spikeSpread );
		R_BloomKeyFloat( args, BLOOM_KEY_SPIKE_RATIO, -1.0f, 1.0f, style.spikeRatio );
		R_BloomKeyFloat( args, BLOOM_KEY_SPIKE_RINGING, 0.0f, 1.0f, style.spikeRinging );
		R_BloomKeyFloat( args, BLOOM_KEY_SPIKE_SHIFT, 0.0f, 1.0f, style.spikeShift );
		R_BloomKeyFloat( args, BLOOM_KEY_SPIKE_FALLOFF, 0.0f, 1.0f, style.spikeFalloff );
	}
	else if( shape == BLOOM_STYLE_GLOW )
	{
		R_BloomKeyFloat( args, BLOOM_KEY_GLOW_RADIUS, 0.0f, 1.0f, style.glowRadius );
		R_BloomKeyFloat( args, BLOOM_KEY_GLARE, 0.0f, 1.0f, style.glare );
	}

	float intensity = 1.0f;
	R_BloomKeyFloat( args, BLOOM_KEY_INTENSITY, 0.0f, 4.0f, intensity );
	style.intensityBias = intensity - 1.0f;

	float hotBoost = 0.0f;
	if( R_BloomKeyFloat( args, BLOOM_KEY_HOT_BOOST, 0.0f, 8.0f, hotBoost ) )
	{
		style.hotBoostOwn = 1;
		style.hotBoost = hotBoost;
	}
}

static idMat3 R_ParseEntityAxisFromDict( const idDict* args, bool allowLightKeys )
{
	idAngles angles;
	idMat3 mat;
	bool gotMat = false;
	if( allowLightKeys )
	{
		gotMat = args->GetMatrix( "light_rotation", "1 0 0 0 1 0 0 0 1", mat );
	}
	if( !gotMat )
	{
		gotMat = args->GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", mat );
	}
	if( !gotMat )
	{
		if( allowLightKeys && args->GetAngles( "light_angles", "0 0 0", angles ) )
		{
			angles[0] = idMath::AngleNormalize360( angles[0] );
			angles[1] = idMath::AngleNormalize360( angles[1] );
			angles[2] = idMath::AngleNormalize360( angles[2] );
			mat = angles.ToMat3();
		}
		else if( args->GetAngles( "angles", "0 0 0", angles ) )
		{
			angles[0] = idMath::AngleNormalize360( angles[0] );
			angles[1] = idMath::AngleNormalize360( angles[1] );
			angles[2] = idMath::AngleNormalize360( angles[2] );
			mat = angles.ToMat3();
		}
		else
		{
			args->GetFloat( "angle", "0", angles[1] );
			angles[0] = 0.0f;
			angles[1] = idMath::AngleNormalize360( angles[1] );
			angles[2] = 0.0f;
			mat = angles.ToMat3();
		}
	}
	mat[0].FixDegenerateNormal();
	mat[1].FixDegenerateNormal();
	mat[2].FixDegenerateNormal();
	return mat;
}

void R_ParseSpawnArgsToRenderLight(
	const idDict*   args,
	renderLight_t*  renderLight,
	int             currentTimeMs,
	float           distanceScale,
	float           pixelScale,
	const idVec3*   optTargetOrigin )
{
	bool gotTarget = false, gotUp = false, gotRight = false;
	const char* texture = NULL;
	idVec3 color;

	memset( renderLight, 0, sizeof( *renderLight ) );
	renderLight->maxVisDist = Max( 0.0f, args->GetFloat( "maxVisDist", "0" ) * distanceScale );
	renderLight->minVisPixels = Max( 0.0f, args->GetFloat( "minVisPixels", "0" ) * pixelScale );

	if( !args->GetVector( "light_origin", "", renderLight->origin ) )
	{
		args->GetVector( "origin", "", renderLight->origin );
	}

	EM_ParseFromDict( args, &renderLight->emitter );
	const idMaterial* emitterTexture = EM_ResolveTextureMaterial( args, &renderLight->emitter );
	const bool isEmitter = EM_ShadesAsEmitter( renderLight->emitter );

	if( !isEmitter )
	{
		gotTarget = args->GetVector( "light_target", "", renderLight->target );
		gotUp = args->GetVector( "light_up", "", renderLight->up );
		gotRight = args->GetVector( "light_right", "", renderLight->right );
		args->GetVector( "light_start", "0 0 0", renderLight->start );
		if( !args->GetVector( "light_end", "", renderLight->end ) )
		{
			renderLight->end = renderLight->target;
		}
		if( !gotTarget && !gotUp && !gotRight && optTargetOrigin != NULL )
		{
			// Aimed spotlight via "target" entity link
			idVec3 dir = *optTargetOrigin - renderLight->origin;
			const float dist = dir.Normalize();
			if( dist > 1.0f )
			{
				idVec3 upAxis( 0.0f, 0.0f, 1.0f );
				if( idMath::Fabs( dir * upAxis ) > 0.99f )
				{
					upAxis.Set( 0.0f, 1.0f, 0.0f );
				}
				idVec3 rightAxis = dir.Cross( upAxis );
				rightAxis.Normalize();
				upAxis = rightAxis.Cross( dir );
				upAxis.Normalize();
				const float halfExtent = dist * 0.5f;
				renderLight->target = dir * dist;
				renderLight->right = rightAxis * halfExtent;
				renderLight->up = upAxis * halfExtent;
				renderLight->end = renderLight->target;
				gotTarget = gotUp = gotRight = true;
			}
		}
	}

	R_ParseLightShapeKeys( args, renderLight );

	if( ( gotTarget || gotUp || gotRight ) != ( gotTarget && gotUp && gotRight ) )
	{
		common->Warning( "Light at (%f,%f,%f) has bad target info\n",
			renderLight->origin[0], renderLight->origin[1], renderLight->origin[2] );
		return;
	}

	if( !gotTarget )
	{
		renderLight->pointLight = true;
		if( !isEmitter )
		{
			args->GetVector( "light_center", "0 0 0", renderLight->lightCenter );
			if( !args->GetVector( "light_radius", "300 300 300", renderLight->lightRadius ) )
			{
				float radius = 300.0f;
				args->GetFloat( "light", "300", radius );
				renderLight->lightRadius[0] = renderLight->lightRadius[1] = renderLight->lightRadius[2] = radius;
			}
		}
	}

	renderLight->axis = R_ParseEntityAxisFromDict( args, true );

	args->GetVector( "_color", "1 1 1", color );
	renderLight->shaderParms[SHADERPARM_RED]       = color[0];
	renderLight->shaderParms[SHADERPARM_GREEN]     = color[1];
	renderLight->shaderParms[SHADERPARM_BLUE]      = color[2];
	args->GetFloat( "shaderParm3", "1", renderLight->shaderParms[SHADERPARM_TIMESCALE] );
	if( !args->GetFloat( "shaderParm4", "0", renderLight->shaderParms[SHADERPARM_TIMEOFFSET] ) )
	{
		renderLight->shaderParms[SHADERPARM_TIMEOFFSET] = -MS2SEC( currentTimeMs );
	}
	args->GetFloat( "shaderParm5", "0", renderLight->shaderParms[5] );
	args->GetFloat( "shaderParm6", "0", renderLight->shaderParms[6] );
	args->GetFloat( "shaderParm7", "0", renderLight->shaderParms[SHADERPARM_MODE] );
	args->GetBool( "noshadows", "0", renderLight->noShadows );
	args->GetBool( "nospecular", "0", renderLight->noSpecular );
	args->GetBool( "primarySun", "0", renderLight->primarySun );
	renderLight->forwardMode = ( byte )idMath::ClampInt( 0, 2, args->GetInt( "forward", "0" ) );
	renderLight->volumetricMode = ( byte )idMath::ClampInt( 0, 2, args->GetInt( "volumetric", "0" ) );
	renderLight->fogAlbedo = idMath::ClampFloat( 0.0f, 1.0f, args->GetFloat( "fog_albedo", "0" ) );
	float fogAlbedoKey = 0.0f;
	renderLight->fogAlbedoOwn = R_LightShapeKeyFloat( args, "fog_albedo", fogAlbedoKey ) ? 1 : 0;
	renderLight->fogEmissionBias = idMath::ClampFloat( 0.0f, 8.0f, args->GetFloat( "fog_emission", "1" ) ) - 1.0f;
	renderLight->fogEdge = idMath::ClampFloat( 0.0f, 4096.0f, args->GetFloat( "fog_edge", "0" ) );
	renderLight->mediaShadows = args->GetBool( "mediaShadows", "0" ) ? 1 : 0;
	renderLight->noGlow = !args->GetBool( "emit_glow", "1" );
	R_ParseLightCausticsKeys( args, renderLight );

	if( !isEmitter )
	{
		args->GetBool( "parallel", "0", renderLight->parallel );
		if( EM_TakesLightTexture( renderLight->emitter ) )
		{
			renderLight->shader = ( emitterTexture != NULL ) ? emitterTexture : declManager->FindMaterial( renderLight->pointLight ? "lights/defaultPointLight" : "lights/defaultProjectedLight" );
		}
		else
		{
			args->GetString( "texture", "lights/squarelight1", &texture );
			renderLight->shader = declManager->FindMaterial( texture, false );
		}
	}

	if( isEmitter )
	{
		renderLight->shader = ( emitterTexture != NULL ) ? emitterTexture : declManager->FindMaterial( "lights/defaultPointLight", false );
		idVec3 radius;
		args->GetVector( "light_radius", "300 300 300", radius );
		radius.x = Max( radius.x, 1.0f );
		radius.y = Max( radius.y, 1.0f );
		radius.z = Max( radius.z, 1.0f );

		if( renderLight->emitter.shape == EM_SPOT )
		{
			const float range = EM_Range( radius );
			renderLight->pointLight = false;
			renderLight->parallel = false;
			renderLight->lightRadius.Set( range, range, range );
			renderLight->lightCenter.Zero();
		}
		else
		{
			renderLight->pointLight = true;
			renderLight->parallel = ( renderLight->emitter.shape == EM_SUN );
			renderLight->lightRadius = radius;
			args->GetVector( "light_center", "0 0 0", renderLight->lightCenter );
		}
	}

	R_ParseSunAimKeys( args, renderLight );
}

static void R_ParseSpawnTransform( const idDict& args, idMat3& outPhysAxis, idVec3& outModelScale, const char* entityName, bool warnOnInvalid = true )
{
	outPhysAxis.Identity();
	outModelScale.Set( 1.0f, 1.0f, 1.0f );

	idMat3 rot;
	if( args.GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", rot ) )
	{
		float s[3];
		bool allFinite = true;
		bool positiveScale = true;
		for( int k = 0; k < 3; k++ )
		{
			if( !std::isfinite( rot[k].x ) || !std::isfinite( rot[k].y ) || !std::isfinite( rot[k].z ) )
			{
				allFinite = false;
				positiveScale = false;
				break;
			}
			s[k] = rot[k].Length();
			if( !std::isfinite( s[k] ) || s[k] <= idCollisionModelManager::CM_SCALE_MIN || s[k] > idCollisionModelManager::CM_SCALE_MAX )
			{
				positiveScale = false;
			}
		}

		if( allFinite && positiveScale )
		{
			idMat3 u;
			u[0] = rot[0] / s[0];
			u[1] = rot[1] / s[1];
			u[2] = rot[2] / s[2];
			const bool orthogonal =
				idMath::Fabs( u[0] * u[1] ) <= 1e-3f &&
				idMath::Fabs( u[0] * u[2] ) <= 1e-3f &&
				idMath::Fabs( u[1] * u[2] ) <= 1e-3f;
			const float det = u.Determinant();
			if( orthogonal && det > 0.99f )
			{
				const idVec3 scaleVec( s[0], s[1], s[2] );
				if( !idCollisionModelManager::IsUnitModelScale( scaleVec ) )
				{
					outModelScale = scaleVec;
					outPhysAxis = u;
					outPhysAxis.OrthoNormalizeSelf();
				}
				else
				{
					outPhysAxis = rot;
					const bool needsOrtho =
						idMath::Fabs( rot[0].LengthSqr() - 1.0f ) > 1e-4f ||
						idMath::Fabs( rot[1].LengthSqr() - 1.0f ) > 1e-4f ||
						idMath::Fabs( rot[2].LengthSqr() - 1.0f ) > 1e-4f ||
						idMath::Fabs( rot[0] * rot[1] ) > 1e-4f ||
						idMath::Fabs( rot[0] * rot[2] ) > 1e-4f ||
						idMath::Fabs( rot[1] * rot[2] ) > 1e-4f;
					if( needsOrtho )
					{
						outPhysAxis.OrthoNormalizeSelf();
					}
				}
				return;
			}
		}

		if( warnOnInvalid )
		{
			common->Warning( "Entity '%s': non-orthogonal or mirrored 'rotation' matrix cannot be factored into positive scale; falling back to legacy transform",
							 ( entityName != NULL && entityName[0] != '\0' ) ? entityName : "<unknown>" );
		}
		// Never propagate NaN/Inf or singular/zero matrices into physics or clip sectors
		if( allFinite && idMath::Fabs( rot.Determinant() ) > 1e-6f )
		{
			outPhysAxis = rot;
		}
		else
		{
			outPhysAxis.Identity();
		}
		return;
	}

	idAngles angles;
	if( args.GetAngles( "angles", "0 0 0", angles ) )
	{
		if( angles.pitch != 0.0f || angles.yaw != 0.0f || angles.roll != 0.0f )
		{
			outPhysAxis = angles.ToMat3();
		}
	}
	else
	{
		const float angle = args.GetFloat( "angle" );
		if( angle != 0.0f )
		{
			outPhysAxis = idAngles( 0.0f, angle, 0.0f ).ToMat3();
		}
	}

	idVec3 scaleVec;
	if( args.GetVector( "modelscale_vec", "1 1 1", scaleVec ) )
	{
		if( idCollisionModelManager::IsValidModelScale( scaleVec ) && !idCollisionModelManager::IsUnitModelScale( scaleVec ) )
		{
			outModelScale = scaleVec;
		}
	}
	else
	{
		const float scale = args.GetFloat( "modelscale", 1.0f );
		const idVec3 uniformScale( scale, scale, scale );
		if( idCollisionModelManager::IsValidModelScale( uniformScale ) && !idCollisionModelManager::IsUnitModelScale( uniformScale ) )
		{
			outModelScale = uniformScale;
		}
	}
}

void R_ParseSpawnArgsToRenderEntity(
	const idDict*          args,
	renderEntity_t*        renderEntity,
	const idDeclEntityDef* def,
	float                  distanceScale,
	float                  pixelScale,
	bool                   forceDynamicInteractions )
{
	idStr temp;
	idVec3 color;

	idDict mergedArgs;
	const idDict* effectiveArgs = args;
	if( def != NULL )
	{
		mergedArgs = *args;
		mergedArgs.SetDefaults( &def->dict );
		effectiveArgs = &mergedArgs;
	}

	memset( renderEntity, 0, sizeof( *renderEntity ) );
	renderEntity->maxVisDist = Max( 0.0f, effectiveArgs->GetFloat( "maxVisDist", "0" ) * distanceScale );
	renderEntity->minVisPixels = Max( 0.0f, effectiveArgs->GetFloat( "minVisPixels", "0" ) * pixelScale );
	renderEntity->cullShadow = effectiveArgs->GetBool( "cullShadow", "0" ) ? 1 : 0;
	renderEntity->lodScale = effectiveArgs->GetFloat( "lodScale", "1" );

	const idDeclSkin* modelDefSkin = NULL;
	idVec3 modelDefOffset( vec3_origin );

	temp = effectiveArgs->GetString( "model" );
	if( temp.Length() > 0 && temp[0] != '*' )
	{
		const idDecl* modelDeclBase = NULL;
#if !defined( DMAP )
		const idDeclModelDef* modelDef = static_cast<const idDeclModelDef*>( declManager->FindType( DECL_MODELDEF, temp, false ) );
		modelDeclBase = modelDef;
		if( modelDef != NULL && modelDef->ModelHandle() != NULL )
		{
			renderEntity->hModel = modelDef->ModelHandle();
			modelDefSkin = modelDef->GetDefaultSkin();
			modelDefOffset = modelDef->GetVisualOffset();
		}
#endif
		if( !renderEntity->hModel )
		{
			// Skip stale inline brush-model references ("model" == "name" with no file extension)
			idStr ext;
			temp.ExtractFileExtension( ext );
			const char* entName = effectiveArgs->GetString( "name", "" );
			const bool isStaleInlineRef = ( modelDeclBase == NULL && ext.IsEmpty() && temp[0] != '_' && entName[0] != '\0' && temp.Icmp( entName ) == 0 );
			if( !isStaleInlineRef )
			{
				renderEntity->hModel = renderModelManager->FindModel( temp );
			}
		}
	}

	if( !renderEntity->hModel )
	{
		const char* prtArg = effectiveArgs->GetString( "smoke", "" );
		if( prtArg[0] == '\0' )
		{
			prtArg = effectiveArgs->GetString( "particle", "" );
		}
		if( prtArg[0] != '\0' && declManager->FindType( DECL_PARTICLE, prtArg, false ) != NULL )
		{
			idStr prtModelName = prtArg;
			idStr ext;
			prtModelName.ExtractFileExtension( ext );
			if( ext.Icmp( "prt" ) != 0 )
			{
				prtModelName += ".prt";
			}
			renderEntity->hModel = renderModelManager->FindModel( prtModelName.c_str() );
		}
		else
		{
			const char* cn = effectiveArgs->GetString( "classname", "" );
			const char* sc = effectiveArgs->GetString( "spawnclass", "" );
			if( ( idStr::Icmp( cn, "func_beam" ) == 0 || idStr::Icmp( sc, "idBeam" ) == 0 )
				&& effectiveArgs->FindKey( "beam_target" ) != NULL )
			{
				renderEntity->hModel = renderModelManager->FindModel( "_BEAM" );
			}
			else if( idStr::Icmp( cn, "func_sprite" ) == 0 || idStr::Icmp( sc, "idFuncSprite" ) == 0 )
			{
				renderEntity->hModel = renderModelManager->FindModel( "_SPRITE" );
			}
		}
	}

	renderEntity->customSkin = modelDefSkin;
	temp = effectiveArgs->GetString( "skin" );
	if( temp.Length() > 0 )
	{
		const idDeclSkin* explicitSkin = declManager->FindSkin( temp, false );
		if( explicitSkin != NULL )
		{
			renderEntity->customSkin = explicitSkin;
		}
	}

	temp = effectiveArgs->GetString( "shader" );
	if( temp.Length() > 0 )
	{
		renderEntity->customShader = declManager->FindMaterial( temp );
	}
	if( renderEntity->hModel != NULL && idStr::Icmp( renderEntity->hModel->Name(), "_BEAM" ) == 0 && renderEntity->customShader == NULL )
	{
		const char* beamMat = effectiveArgs->GetString( "mtr_beam", "" );
		if( beamMat[0] == '\0' )
		{
			beamMat = effectiveArgs->GetString( "skin", "" );
		}
		if( beamMat[0] != '\0' )
		{
			renderEntity->customShader = declManager->FindMaterial( beamMat, false );
		}
	}
	if( renderEntity->hModel != NULL && idStr::Icmp( renderEntity->hModel->Name(), "_SPRITE" ) == 0 && renderEntity->customShader == NULL )
	{
		const char* spriteMat = effectiveArgs->GetString( "material", "" );
		if( spriteMat[0] == '\0' )
		{
			spriteMat = effectiveArgs->GetString( "mtr_sprite", "" );
		}
		if( spriteMat[0] == '\0' )
		{
			spriteMat = effectiveArgs->GetString( "skin", "" );
		}
		if( spriteMat[0] != '\0' )
		{
			renderEntity->customShader = declManager->FindMaterial( spriteMat, false );
		}
	}

	effectiveArgs->GetVector( "origin", "0 0 0", renderEntity->origin );

	idMat3 physAxis;
	idVec3 scaleVec;
	R_ParseSpawnTransform( *effectiveArgs, physAxis, scaleVec, effectiveArgs->GetString( "name" ) );
	renderEntity->axis = physAxis;
	if( !idCollisionModelManager::IsUnitModelScale( scaleVec ) )
	{
		renderEntity->axis[0] *= scaleVec.x;
		renderEntity->axis[1] *= scaleVec.y;
		renderEntity->axis[2] *= scaleVec.z;
	}

	if( modelDefOffset != vec3_zero )
	{
		renderEntity->origin += modelDefOffset * renderEntity->axis;
	}

	renderEntity->referenceSound = NULL;
	effectiveArgs->GetVector( "_color", "1 1 1", color );
	renderEntity->shaderParms[SHADERPARM_RED]   = color[0];
	renderEntity->shaderParms[SHADERPARM_GREEN] = color[1];
	renderEntity->shaderParms[SHADERPARM_BLUE]  = color[2];
	renderEntity->shaderParms[3]  = effectiveArgs->GetFloat( "shaderParm3", "1" );
	renderEntity->shaderParms[4]  = effectiveArgs->GetFloat( "shaderParm4", "0" );
	renderEntity->shaderParms[5]  = effectiveArgs->GetFloat( "shaderParm5", "0" );
	renderEntity->shaderParms[6]  = effectiveArgs->GetFloat( "shaderParm6", "0" );
	renderEntity->shaderParms[7]  = effectiveArgs->GetFloat( "shaderParm7", "0" );
	renderEntity->shaderParms[8]  = effectiveArgs->GetFloat( "shaderParm8", "0" );
	renderEntity->shaderParms[9]  = effectiveArgs->GetFloat( "shaderParm9", "0" );
	renderEntity->shaderParms[10] = effectiveArgs->GetFloat( "shaderParm10", "0" );
	renderEntity->shaderParms[11] = effectiveArgs->GetFloat( "shaderParm11", "0" );

	if( renderEntity->hModel != NULL )
	{
		idStr mdlExt;
		idStr( renderEntity->hModel->Name() ).ExtractFileExtension( mdlExt );
		if( mdlExt.Icmp( "prt" ) == 0 )
		{
			if( effectiveArgs->FindKey( "shaderParm5" ) == NULL && renderEntity->shaderParms[SHADERPARM_DIVERSITY] == 0.0f )
			{
				const uint32 hx = ( uint32 )( int )renderEntity->origin.x * 73856093u;
				const uint32 hy = ( uint32 )( int )renderEntity->origin.y * 19349663u;
				const uint32 hz = ( uint32 )( int )renderEntity->origin.z * 83492791u;
				const uint32 h = hx ^ hy ^ hz ^ 0x9e3779b9u;
				renderEntity->shaderParms[SHADERPARM_DIVERSITY] = 0.05f + 0.9f * ( float )( h & 0xFFFFu ) / 65535.0f;
			}
			if( effectiveArgs->FindKey( "shaderParm6" ) == NULL )
			{
				renderEntity->shaderParms[SHADERPARM_PARTICLE_STOPTIME] = 0.0f;
			}
		}
		else if( idStr::Icmp( renderEntity->hModel->Name(), "_BEAM" ) == 0 )
		{
			renderEntity->shaderParms[SHADERPARM_BEAM_WIDTH] = effectiveArgs->GetFloat( "width", "4" );
			idVec3 beamEnd( vec3_origin );
			if( effectiveArgs->GetVector( "beam_target", "0 0 0", beamEnd ) )
			{
				renderEntity->shaderParms[SHADERPARM_BEAM_END_X] = beamEnd.x;
				renderEntity->shaderParms[SHADERPARM_BEAM_END_Y] = beamEnd.y;
				renderEntity->shaderParms[SHADERPARM_BEAM_END_Z] = beamEnd.z;
			}
		}
		else if( idStr::Icmp( renderEntity->hModel->Name(), "_SPRITE" ) == 0 )
		{
			if( renderEntity->shaderParms[SHADERPARM_SPRITE_WIDTH] == 0.0f )
			{
				renderEntity->shaderParms[SHADERPARM_SPRITE_WIDTH] = effectiveArgs->GetFloat( "width", "32" );
			}
			if( renderEntity->shaderParms[SHADERPARM_SPRITE_HEIGHT] == 0.0f )
			{
				renderEntity->shaderParms[SHADERPARM_SPRITE_HEIGHT] = effectiveArgs->GetFloat( "height", "32" );
			}
		}

		if( renderEntity->hModel->IsDynamicModel() == DM_STATIC || renderEntity->hModel->NumJoints() > 0 )
		{
			renderEntity->bounds = renderEntity->hModel->Bounds( NULL );
		}
		else
		{
			renderEntity->bounds = renderEntity->hModel->Bounds( renderEntity );
		}
	}
	else
	{
		renderEntity->bounds.Zero();
	}

	renderEntity->noDynamicInteractions = forceDynamicInteractions ? false : effectiveArgs->GetBool( "noDynamicInteractions" );
	renderEntity->noShadow = effectiveArgs->GetBool( "noshadows" );
	renderEntity->noSelfShadow = effectiveArgs->GetBool( "noselfshadows" );
	renderEntity->noGlow = !effectiveArgs->GetBool( "emit_glow", "1" );
	R_ParseBloomStyleFromDict( effectiveArgs, renderEntity->bloomStyle );
}

void R_ParseSpawnArgsToRenderEnvprobe(
	const idDict*             args,
	renderEnvironmentProbe_t* renderEnvprobe,
	int                       currentTimeMs )
{
	idVec3 color;
	memset( renderEnvprobe, 0, sizeof( *renderEnvprobe ) );
	args->GetVector( "origin", "", renderEnvprobe->origin );
	args->GetVector( "_color", "1 1 1", color );
	renderEnvprobe->shaderParms[SHADERPARM_RED]       = color[0];
	renderEnvprobe->shaderParms[SHADERPARM_GREEN]     = color[1];
	renderEnvprobe->shaderParms[SHADERPARM_BLUE]      = color[2];
	args->GetFloat( "shaderParm3", "1", renderEnvprobe->shaderParms[SHADERPARM_TIMESCALE] );
	if( !args->GetFloat( "shaderParm4", "0", renderEnvprobe->shaderParms[SHADERPARM_TIMEOFFSET] ) )
	{
		renderEnvprobe->shaderParms[SHADERPARM_TIMEOFFSET] = -MS2SEC( currentTimeMs );
	}
	args->GetFloat( "shaderParm5", "0", renderEnvprobe->shaderParms[5] );
	args->GetFloat( "shaderParm6", "0", renderEnvprobe->shaderParms[6] );
	args->GetFloat( "shaderParm7", "0", renderEnvprobe->shaderParms[SHADERPARM_MODE] );
}

static idVec2 R_ParsePositiveVec2Arg( const idDict& dict, const char* key )
{
	idVec2 v = dict.GetVec2( key, "1 1" );
	v.x = Max( 0.01f, v.x );
	v.y = Max( 0.01f, v.y );
	return v;
}

void R_ParseSpawnArgsToFxVolume(
	const idDict*     args,
	renderFxVolume_t* outFx,
	const idBounds*   optLocalBounds,
	int               currentTimeMs,
	idVec3*           outLocalBoundsOffset )
{
	R_InitDefaultRenderFxVolume( *outFx );
	args->GetVector( "origin", "0 0 0", outFx->origin );
	outFx->axis = R_ParseEntityAxisFromDict( args, false );

	idVec3 localOffset = vec3_zero;
	idVec3 r;
	if( args->GetVector( "fx_radius", "0 0 0", r ) && ( r.x > 0.0f || r.y > 0.0f || r.z > 0.0f ) )
	{
		outFx->radius.Set( Max( 1.0f, r.x ), Max( 1.0f, r.y ), Max( 1.0f, r.z ) );
	}
	else if( optLocalBounds != NULL && !optLocalBounds->IsCleared() && optLocalBounds->GetVolume() > 0.0f )
	{
		const idBounds& b = *optLocalBounds;
		const idVec3 half = 0.5f * ( b[1] - b[0] );
		localOffset = 0.5f * ( b[0] + b[1] );
		outFx->origin += outFx->axis * localOffset;
		outFx->radius.Set( Max( 1.0f, half.x ), Max( 1.0f, half.y ), Max( 1.0f, half.z ) );
	}
	else
	{
		outFx->radius.Set( 64.0f, 64.0f, 64.0f );
	}
	if( outLocalBoundsOffset != NULL )
	{
		*outLocalBoundsOffset = localOffset;
	}

	const char* matName = args->GetString( "material", "" );
	if( matName[0] != '\0' )
	{
		outFx->material = declManager->FindMaterial( matName, false );
	}

	idVec3 color( 1.0f, 1.0f, 1.0f );
	args->GetVector( "_color", "1 1 1", color );
	outFx->shaderParms[0] = color.x;
	outFx->shaderParms[1] = color.y;
	outFx->shaderParms[2] = color.z;
	outFx->shaderParms[3] = 1.0f;
	for( int i = 0; i < 8; i++ )
	{
		const idKeyValue* kv = args->FindKey( va( "shaderParm%d", i ) );
		if( kv != NULL )
		{
			outFx->shaderParms[i] = ( float )atof( kv->GetValue().c_str() );
		}
	}

	outFx->spriteSizeScale = R_ParsePositiveVec2Arg( *args, "sprite_size" );
	outFx->bottomSizeScale = R_ParsePositiveVec2Arg( *args, "bottom_size" );
	outFx->topSizeScale = R_ParsePositiveVec2Arg( *args, "top_size" );
	outFx->opacityScale = Max( 0.0f, args->GetFloat( "fx_opacity", "1" ) );

	const char* blendStr = args->GetString( "fx_blend", "" );
	if( blendStr[0] != '\0' )
	{
		if( !idStr::Icmp( blendStr, "add" ) )           outFx->blendOverride = FX_BLEND_ADD;
		else if( !idStr::Icmp( blendStr, "subtract" ) ) outFx->blendOverride = FX_BLEND_SUBTRACT;
		else if( !idStr::Icmp( blendStr, "overlay" ) )  outFx->blendOverride = FX_BLEND_OVERLAY;
		else if( !idStr::Icmp( blendStr, "addsub" ) )   outFx->blendOverride = FX_BLEND_ADDSUB;
		else if( !idStr::Icmp( blendStr, "alpha" ) )    outFx->blendOverride = FX_BLEND_ALPHA;
	}

	if( args->FindKey( "fx_top_warps_bottom" ) != NULL )
	{
		outFx->topWarpsBottomOverride = Max( 0.0f, args->GetFloat( "fx_top_warps_bottom", "0" ) );
	}
	if( args->FindKey( "fx_depth_feather" ) != NULL )
	{
		outFx->depthFeatherOverride = Max( 0.0f, args->GetFloat( "fx_depth_feather", "16" ) );
	}
	if( args->FindKey( "fx_edge_feather" ) != NULL )
	{
		outFx->edgeFeatherOverride = idMath::ClampFloat( 0.0f, 0.5f, args->GetFloat( "fx_edge_feather", "0.1" ) );
	}
	if( args->FindKey( "fx_billboard" ) != NULL )
	{
		outFx->billboardOverride = args->GetBool( "fx_billboard", "0" ) ? 1 : 0;
	}

	outFx->hidden = args->GetBool( "start_off", "0" );
	outFx->startTimeSec = args->GetBool( "fx_world_clock", "0" ) ? 0.0f : ( ( float )currentTimeMs * 0.001f );
	idStr::Copynz( outFx->debugName, args->GetString( "name", "fx_volume" ), sizeof( outFx->debugName ) );
}

void R_ParseSpawnArgsToMediaVolume(
	const idDict*   args,
	renderMedia_t*  outMedia,
	const idBounds* optLocalBounds,
	float*          outBottom,
	float*          outRestTop )
{
	memset( outMedia, 0, sizeof( *outMedia ) );

	idBounds local;
	idVec3 size;
	const bool hasSize = args->GetVector( "size", "0 0 0", size ) && size.x > 0.0f && size.y > 0.0f && size.z > 0.0f;
	if( hasSize )
	{
		local = idBounds( -0.5f * size, 0.5f * size );
	}
	else if( optLocalBounds != NULL && !optLocalBounds->IsCleared() && optLocalBounds->GetVolume() > 0.0f )
	{
		local = *optLocalBounds;
	}
	else
	{
		local = idBounds( idVec3( -128.0f, -128.0f, -32.0f ), idVec3( 128.0f, 128.0f, 32.0f ) );
	}

	idVec3 origin = vec3_zero;
	args->GetVector( "origin", "0 0 0", origin );
	const idMat3 axis = R_ParseEntityAxisFromDict( args, false );

	const idStr shapeStr = args->GetString( "shape", "box" );
	int shape = MEDIA_SHAPE_BOX;
	if( shapeStr.Icmp( "ellipsoid" ) == 0 || shapeStr.Icmp( "sphere" ) == 0 ) shape = MEDIA_SHAPE_ELLIPSOID;
	else if( shapeStr.Icmp( "capsule_x" ) == 0 || shapeStr.Icmp( "capx" ) == 0 ) shape = MEDIA_SHAPE_CAPSULE_X;
	else if( shapeStr.Icmp( "capsule_z" ) == 0 || shapeStr.Icmp( "capz" ) == 0 || shapeStr.Icmp( "capsule" ) == 0 ) shape = MEDIA_SHAPE_CAPSULE_Z;

	const float radius = args->GetFloat( "radius", "0" );
	const float halfLen = args->GetFloat( "half_length", "0" );
	if( shape == MEDIA_SHAPE_CAPSULE_X && ( radius > 0.0f || halfLen > 0.0f ) )
	{
		const float r = ( radius > 0.0f ) ? radius : Max( 0.5f * ( local[1].y - local[0].y ), 1.0f );
		const float hx = Max( ( halfLen > 0.0f ) ? halfLen : 0.5f * ( local[1].x - local[0].x ), r );
		local = idBounds( idVec3( -hx, -r, -r ), idVec3( hx, r, r ) );
	}
	else if( shape == MEDIA_SHAPE_CAPSULE_Z && ( radius > 0.0f || halfLen > 0.0f ) )
	{
		const float r = ( radius > 0.0f ) ? radius : Max( 0.5f * ( local[1].x - local[0].x ), 1.0f );
		const float hz = Max( ( halfLen > 0.0f ) ? halfLen : 0.5f * ( local[1].z - local[0].z ), r );
		local = idBounds( idVec3( -r, -r, -hz ), idVec3( r, r, hz ) );
	}
	else if( shape == MEDIA_SHAPE_ELLIPSOID && radius > 0.0f && !hasSize )
	{
		local = idBounds( idVec3( -radius, -radius, -radius ), idVec3( radius, radius, radius ) );
	}

	const float top = args->GetFloat( "top", va( "%f", ( origin * axis[2] ) + local[1].z ) );
	const bool placement = args->GetBool( "placement", ( shape == MEDIA_SHAPE_CAPSULE_X || shape == MEDIA_SHAPE_CAPSULE_Z ) ? "0" : "1" );
	const float albedo = args->GetFloat( "albedo", "0.9" );
	float softness = args->GetFloat( "softness", "12" );

	const idDeclElement* elemDecl = NULL;
	int element = -1;
	const char* elemStr = args->GetString( "element", "" );
	if( elemStr[0] != '\0' )
	{
		char* endPtr = NULL;
		const long parsedIdx = strtol( elemStr, &endPtr, 10 );
		if( endPtr != elemStr && *endPtr == '\0' )
		{
			element = ( int )parsedIdx;
			if( cvarSystem->GetCVarBool( "r_mediaElements" ) && element >= 0 && element < MAX_MEDIA_ELEMENTS && element < declManager->GetNumDecls( DECL_ELEMENT ) )
			{
				elemDecl = static_cast<const idDeclElement*>( declManager->DeclByIndex( DECL_ELEMENT, element, true ) );
			}
		}
		else if( cvarSystem->GetCVarBool( "r_mediaElements" ) )
		{
			elemDecl = declManager->FindElement( elemStr, false );
			if( elemDecl != NULL && elemDecl->Index() >= 0 && elemDecl->Index() < MAX_MEDIA_ELEMENTS )
			{
				element = elemDecl->Index();
			}
		}
	}

	const bool highAnchor = args->GetBool( "anchor", ( elemDecl != NULL && elemDecl->GetAnchor() > 0.5f ) ? "1" : "0" );
	idVec2 pen( 0.0f, 0.0f );
	const int numPen = sscanf( args->GetString( "fog_penumbra", "0.3" ), "%f %f", &pen.x, &pen.y );
	const float pen0 = pen.x;
	const float pen1 = ( numPen >= 2 ) ? pen.y : pen.x;
	const idStr falloffStr = args->GetString( "fog_falloff", "smooth" );
	const int falloff = ( falloffStr.Icmp( "smooth" ) == 0 ) ? 1 : ( ( falloffStr.Icmp( "exponential" ) == 0 ) ? 2 : 0 );
	const float edge = Max( 0.0f, args->GetFloat( "edge_noise", "0" ) );
	float edgeScale = args->GetFloat( "edge_scale", "48" );
	const idStr typeStr = args->GetString( "edge_type", "fbm" );
	int edgeType = ( typeStr.Icmp( "worley" ) == 0 || typeStr.Icmp( "2" ) == 0 ) ? MEDIA_NOISE_WORLEY
				 : ( ( typeStr.Icmp( "perlinworley" ) == 0 || typeStr.Icmp( "3" ) == 0 ) ? MEDIA_NOISE_PERLINWORLEY
				 : ( ( typeStr.Icmp( "steerable" ) == 0 || typeStr.Icmp( "6" ) == 0 ) ? MEDIA_NOISE_STEERABLE : MEDIA_NOISE_FBM ) );
	int edgeOctaves = args->GetInt( "edge_octaves", "3" );
	const float outline = args->GetFloat( "outline_noise", "40" );
	const float outlineScale = args->GetFloat( "outline_scale", "48" );
	const bool rimNoise = args->GetBool( "rim_noise", "1" );
	float topNoise = args->GetFloat( "top_noise", "4" );
	float topNoiseScale = args->GetFloat( "top_noise_scale", "96" );
	int topNoiseOctaves = args->GetInt( "top_noise_octaves", "3" );
	float topDrift = args->GetFloat( "top_noise_drift", "0" );

	if( elemDecl != NULL )
	{
		if( !args->FindKey( "softness" ) && elemDecl->HasSoftness() )               softness = elemDecl->GetSoftness();
		if( !args->FindKey( "edge_type" ) && elemDecl->HasEdgeType() )              edgeType = elemDecl->GetEdgeType();
		if( !args->FindKey( "edge_scale" ) && elemDecl->HasEdgeScale() )            edgeScale = elemDecl->GetEdgeScale();
		if( !args->FindKey( "edge_octaves" ) && elemDecl->HasEdgeOctaves() )        edgeOctaves = elemDecl->GetEdgeOctaves();
		if( !args->FindKey( "top_noise" ) && elemDecl->HasTopNoise() )              topNoise = elemDecl->GetTopNoise();
		if( !args->FindKey( "top_noise_scale" ) && elemDecl->HasTopNoiseScale() )   topNoiseScale = elemDecl->GetTopNoiseScale();
		if( !args->FindKey( "top_noise_octaves" ) && elemDecl->HasTopNoiseOctaves() ) topNoiseOctaves = elemDecl->GetTopNoiseOctaves();
		if( !args->FindKey( "top_noise_drift" ) && elemDecl->HasTopNoiseDrift() )   topDrift = elemDecl->GetTopNoiseDrift();
	}

	const idVec3 centre = local.GetCenter();
	outMedia->axis = axis;
	outMedia->origin = origin + centre.x * axis[0] + centre.y * axis[1];
	outMedia->extents.Set( 0.5f * ( local[1].x - local[0].x ), 0.5f * ( local[1].y - local[0].y ), 0.5f * ( local[1].z - local[0].z ) );
	outMedia->origin += ( top - outMedia->extents.z - ( outMedia->origin * axis[2] ) ) * axis[2];

	if( outBottom != NULL )  *outBottom = local[0].z;
	if( outRestTop != NULL ) *outRestTop = top;

	outMedia->shape = idMath::ClampInt( MEDIA_SHAPE_BOX, MEDIA_SHAPE_CAPSULE_Z, shape );
	outMedia->albedo = idMath::ClampFloat( 0.0f, 1.0f, albedo );
	outMedia->placement = placement ? MEDIA_PLACEMENT_PLACED : MEDIA_PLACEMENT_NONE;
	outMedia->numLayers = 1;
	renderMediaLayer_t& l = outMedia->layers[0];
	l.bottom = 0.0f;
	l.top = 1.0f;
	l.density = 1.0f;
	l.softness = Max( 0.0f, softness );
	l.element = element;
	l.anchor = highAnchor ? 1.0f : 0.0f;
	l.edgeGain = 0.5f;
	for( int s = 0; s < 2; s++ )
	{
		l.slots[s].octaves = 3;
		l.slots[s].gain = 0.5f;
		l.slots[s].strength = 1.0f;
	}
	l.penumbra[0] = pen0;
	l.penumbra[1] = pen1;
	l.falloff = falloff;

	const float cell = Max( 1.0f, edgeScale );
	l.edgeType = edgeType;
	l.edgeOctaves = idMath::ClampInt( 1, 8, edgeOctaves );
	l.edgeTop = edge;
	l.edgeBottom = edge;
	l.noiseFreq = 1.0f / cell;
	l.outline = ( edge > 0.0f ) ? edge : Max( 0.0f, outline );
	l.outlineCell = ( edge > 0.0f ) ? cell : Max( 1.0f, outlineScale );
	l.rimNoise = rimNoise ? 1 : 0;
	l.rimForm = ( shape == MEDIA_SHAPE_CAPSULE_Z ) ? 0 : 1;

	const float topNoiseClamped = Max( 0.0f, topNoise );
	if( edge <= 0.0f && topNoiseClamped > 0.0f )
	{
		l.topNoise = 1;
		l.edgeTop = 2.0f * topNoiseClamped;
		l.edgeBottom = 0.0f;
		l.noiseFreq = 1.0f / Max( 1.0f, topNoiseScale );
		l.noiseBias = 0.0f;
		l.edgeType = ( edgeType == MEDIA_NOISE_STEERABLE ) ? MEDIA_NOISE_STEERABLE : MEDIA_NOISE_FBM;
		l.edgeOctaves = idMath::ClampInt( 1, 8, topNoiseOctaves );
		l.edgeGain = 0.5f;
		l.topDrift = topDrift;
	}
}

bool R_ConfigureDynamicOmniEmitter( renderLight_t& rl, float sizeFraction, bool castShadows )
{
	if( !cvarSystem->GetCVarBool( "g_dynamicEmitterLights" ) || EM_TextureMaterialRefused( rl.shader ) )
	{
		memset( &rl.emitter, 0, sizeof( rl.emitter ) );
		return false;
	}
	const float range = EM_Range( rl.lightRadius );
	if( !( range > 0.0f ) )
	{
		memset( &rl.emitter, 0, sizeof( rl.emitter ) );
		return false;
	}
	const bool spectrum = ( rl.shader != NULL && rl.shader->Spectrum() );
	rl.pointLight = true;
	rl.noShadows = !castShadows || spectrum;
	rl.forceShadows = castShadows && !spectrum;
	rl.volumetricMode = 0;

	memset( &rl.emitter, 0, sizeof( rl.emitter ) );
	rl.emitter.enabled = true;
	rl.emitter.shape = EM_OMNI;
	rl.emitter.falloff = EMF_INVSQUARE;
	rl.emitter.size = Max( range * sizeFraction, 1.0f );
	rl.emitter.start = 0.0f;
	rl.emitter.coneH = 60.0f;
	rl.emitter.coneV = 60.0f;
	rl.emitter.tanHalfH = 0.577350259f;
	rl.emitter.tanHalfV = 0.577350259f;
	rl.emitter.penumbra = 0.2f;
	rl.emitter.squareness = 2.0f;
	rl.emitter.patternScale = 1.0f;
	rl.emitter.effectSpeed = 1.0f;
	rl.emitter.effectAmount = 1.0f;
	rl.emitter.energyClamp = false;
	rl.emitter.textureMode = ( rl.shader != NULL ) ? EMT_COLOR : EMT_OWN;
	return true;
}
