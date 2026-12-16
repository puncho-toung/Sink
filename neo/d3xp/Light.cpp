/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2021 Justin Marshall
Copyright (C) 2021-2024 Robert Beckebans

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

#include "Game_local.h"

/*
===============================================================================

  idLight

===============================================================================
*/

const idEventDef EV_Light_SetShader( "setShader", "s" );
const idEventDef EV_Light_GetLightParm( "getLightParm", "d", 'f' );
const idEventDef EV_Light_SetLightParm( "setLightParm", "df" );
const idEventDef EV_Light_SetLightParms( "setLightParms", "ffff" );
const idEventDef EV_Light_SetRadiusXYZ( "setRadiusXYZ", "fff" );
const idEventDef EV_Light_SetRadius( "setRadius", "f" );
const idEventDef EV_Light_On( "On", NULL );
const idEventDef EV_Light_Off( "Off", NULL );
const idEventDef EV_Light_FadeOut( "fadeOutLight", "f" );
const idEventDef EV_Light_FadeIn( "fadeInLight", "f" );
const idEventDef EV_Light_UpdateModelTarget( "<updateModelTarget>", NULL ); // RB
// TRACK J ( WP-J29 ): idEntity's setName ( Entity.cpp's EV_SetName has no header: an event of the same name and format is one
// event, idEventDef gives it the same number ), taken by idLight::Event_SetName
const idEventDef EV_Light_SetName( "setName", "s" );

CLASS_DECLARATION( idEntity, idLight )
EVENT( EV_Light_SetShader,		idLight::Event_SetShader )
EVENT( EV_Light_GetLightParm,	idLight::Event_GetLightParm )
EVENT( EV_Light_SetLightParm,	idLight::Event_SetLightParm )
EVENT( EV_Light_SetLightParms,	idLight::Event_SetLightParms )
EVENT( EV_Light_SetRadiusXYZ,	idLight::Event_SetRadiusXYZ )
EVENT( EV_Light_SetRadius,		idLight::Event_SetRadius )
EVENT( EV_Hide,					idLight::Event_Hide )
EVENT( EV_Show,					idLight::Event_Show )
EVENT( EV_Light_On,				idLight::Event_On )
EVENT( EV_Light_Off,			idLight::Event_Off )
EVENT( EV_Activate,				idLight::Event_ToggleOnOff )
EVENT( EV_PostSpawn,			idLight::Event_SetSoundHandles )
EVENT( EV_Light_FadeOut,		idLight::Event_FadeOut )
EVENT( EV_Light_FadeIn,			idLight::Event_FadeIn )
EVENT( EV_Light_UpdateModelTarget, idLight::Event_UpdateModelTarget )
EVENT( EV_Light_SetName,		idLight::Event_SetName )		// TRACK J ( WP-J29 )
END_CLASS

CLASS_SCHEMA_KEYS( idLight, LIGHT_SCHEMA )	//puncho - P2b.2.5b: the FGD's rows and the row checks (Schema.h)


// ---- TRACK J ( WP-J10, Session J-d ): the lamp's size and the shadow's softness ----

// a light-shape key as a float, or false where it is absent, empty ( a script's setKey writes "" rather than deleting ), not a
// number or a NaN ( atof reads "nan" as one, and idMath::ClampFloat passes it through ). Read by ParseSpawnArgsToRenderLight
// and idLight::RestoreRenderLight alike
static bool LightShapeKeyFloat( const idDict* args, const char* key, float& value )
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

// lamp_radius: 0 to 256 units, 0 = a point ( absent or not a number reads 0 ). shadow_softness: 0.4 to 4, 1 = today's edge;
// 0 = absent ( from lamp_radius, or 1 when that is 0 ), also for a value of 0 or less or not a number. 0.4 is the softest
// step the renderer takes below 1 ( one texel of the light's map ), so the key has no dead band. sun_angle: 0 to 30 degrees,
// 0 = a point ( absent or not a number reads 0 ): a sun's angular diameter, which the renderer takes only on a parallel light
static void ParseLightShapeKeys( const idDict* args, renderLight_t* renderLight )
{
	float radius = 0.0f;
	renderLight->lampRadius = LightShapeKeyFloat( args, "lamp_radius", radius ) ? idMath::ClampFloat( 0.0f, 256.0f, radius ) : 0.0f;
	float softness = 0.0f;
	renderLight->shadowSoftness = ( LightShapeKeyFloat( args, "shadow_softness", softness ) && softness > 0.0f ) ? idMath::ClampFloat( 0.4f, 4.0f, softness ) : 0.0f;
	float sunAngle = 0.0f;
	renderLight->sunAngle = LightShapeKeyFloat( args, "sun_angle", sunAngle ) ? idMath::ClampFloat( 0.0f, 30.0f, sunAngle ) : 0.0f;
}

// TRACK J ( J-d editor ): a sun aimed by angle, for TrenchBroom. sun_azimuth ( degrees, 0 = +X, 90 = +Y, as a yaw ) and
// sun_elevation ( degrees, the direction to the sun above the horizon, 90 = straight up ) on a parallel point light: where the
// light has either key the direction from them replaces light_center's, at light_center's length ( 64 where it has none; the
// renderer ignores the length ). A missing one of the pair reads azimuth 0 or elevation 45; an empty value, text, a NaN or
// an inf reads as absent. A light without the keys, a spot and a light that is not parallel are untouched. Called after
// parallel, pointLight and lightCenter are read; applying it twice gives the same vector, so RestoreRenderLight may call it
// over the saved one. The editor's copy is LightInfo::FromDict ( tools/imgui/lighteditor/LightEditor.cpp, le_selfTest LS-08 )
static void ParseSunAimKeys( const idDict* args, renderLight_t* renderLight )
{
	if( !renderLight->parallel || !renderLight->pointLight )
	{
		return;
	}
	float azimuth = 0.0f;
	float elevation = 45.0f;
	const bool gotAzimuth = LightShapeKeyFloat( args, "sun_azimuth", azimuth );
	const bool gotElevation = LightShapeKeyFloat( args, "sun_elevation", elevation );
	if( !gotAzimuth && !gotElevation )
	{
		return;
	}
	float length = renderLight->lightCenter.Length();
	if( !( length > 0.0f ) || IEEE_FLT_IS_INF( length ) )
	{
		length = 64.0f;
	}
	// TRACK J ( J-d editor, V6 ): an elevation is -90 to 90 and is held there ( 120 turned the sun to the other side of the
	// sky, azimuth + 180 at 60 ); the vector is at least a unit long, so a short light_center cannot round the aim away
	elevation = idMath::ClampFloat( -90.0f, 90.0f, elevation );
	length = Max( length, 1.0f );
	const float a = DEG2RAD( azimuth );
	const float e = DEG2RAD( elevation );
	const float horizontal = idMath::Cos( e );
	renderLight->lightCenter.Set( horizontal * idMath::Cos( a ) * length, horizontal * idMath::Sin( a ) * length, idMath::Sin( e ) * length );
}
// ---- END TRACK J ----

// ---- TRACK J ( WP-J29 ): light sets ( the owner's rulings 2026-11-27: "automatic flicker bounce" and "the rest as
// recommended" ) ----
// The key of a light's set ( renderLight_t::bounceSet ), from its spawn arguments and the map, the same at a spawn and at a
// load ( RestoreRenderLight: the key is not in the save stream ). 0 = the light's bounce stays in the baked base.
//   bounce_set "0": the base. "1": a set of its own. Any other value: a bank: one set for its lights of one material,
//   colour and parms ( a bank of lamps of two colours makes two sets, J29 review A2: one weight is exact only for lights whose
//   strength now against their reference strength is the same ).
//   Without the key: a light bound to a mover stays in the base ( BL-7 ); so does a faint one ( a radius under 96 units, or its
//   colour's brightest channel under 0.1, BL-4 ); a switched light ( start_off, breakable, or the target of another entity of
//   the map ) and a sound-driven one get a set of their own; a light whose material's colour or condition reads the time, a
//   global parm or a table of them shares a set with the lights of the same material and the same parms ( lamps that
//   flicker in step ). Fog and blend lights never: they add no light.
static unsigned int LightSetHash( unsigned int h, const char* s )
{
	for( ; s != NULL && *s != '\0'; s++ )
	{
		h = ( h ^ ( unsigned char )*s ) * 16777619u;		// FNV-1a
	}
	return h;
}

static unsigned int LightSetHashFloats( unsigned int h, const float* f, int n )
{
	for( int i = 0; i < n; i++ )
	{
		unsigned int bits;
		const float v = ( f[i] == 0.0f ) ? 0.0f : f[i];		// -0 as 0
		memcpy( &bits, &v, sizeof( bits ) );
		for( int b = 0; b < 4; b++ )
		{
			h = ( h ^ ( ( bits >> ( b * 8 ) ) & 0xff ) ) * 16777619u;
		}
	}
	return h;
}

// cached target and bind-master lookup for the loaded map file: its address, name, file time, geometry and entity count ( J29
// review 5: a map loaded again, or another one at the same address, builds the lists again )
struct lightSetMapCache_t
{
	const idMapFile*	map = NULL;
	int					numEntities = -1;
	idStr				name;
	ID_TIME_T			fileTime = 0;
	unsigned int		geometryCRC = 0;
	idStrList			targetNames;
	idHashIndex			targetHash;
	idStrList			entNames;
	idStrList			entClassnames;
	idStrList			entBinds;
	idHashIndex			entHash;

	void Ensure( const idMapFile* loadedMap )
	{
		if( loadedMap == map && loadedMap->GetNumEntities() == numEntities && loadedMap->GetFileTime() == fileTime
				&& loadedMap->GetGeometryCRC() == geometryCRC && name.Cmp( loadedMap->GetName() ) == 0 )
		{
			return;
		}
		map = loadedMap;
		numEntities = loadedMap->GetNumEntities();
		fileTime = loadedMap->GetFileTime();
		geometryCRC = loadedMap->GetGeometryCRC();
		name = loadedMap->GetName();
		targetNames.Clear();
		targetHash.Clear();
		entNames.Clear();
		entClassnames.Clear();
		entBinds.Clear();
		entHash.Clear();
		for( int e = 0; e < numEntities; e++ )
		{
			const idMapEntity* ent = loadedMap->GetEntity( e );
			for( const idKeyValue* kv = ent->epairs.MatchPrefix( "target", NULL ); kv != NULL; kv = ent->epairs.MatchPrefix( "target", kv ) )
			{
				const idStr& value = kv->GetValue();
				if( value.Length() > 0 )
				{
					targetHash.Add( targetHash.GenerateKey( value.c_str(), true ), targetNames.Append( value ) );
				}
			}
			const char* entName = ent->epairs.GetString( "name", "" );
			if( entName[0] != '\0' )
			{
				const int idx = entNames.Append( entName );
				entClassnames.Append( ent->epairs.GetString( "classname", "" ) );
				entBinds.Append( ent->epairs.GetString( "bind", "" ) );
				entHash.Add( entHash.GenerateKey( entName, false ), idx );
			}
		}
	}

	int FindEntityIndex( const char* entName ) const
	{
		if( entName == NULL || entName[0] == '\0' )
		{
			return -1;
		}
		for( int i = entHash.First( entHash.GenerateKey( entName, false ) ); i != -1; i = entHash.Next( i ) )
		{
			if( entNames[i].Icmp( entName ) == 0 )
			{
				return i;
			}
		}
		return -1;
	}
};

static lightSetMapCache_t& LightSetGetMapCache( const idMapFile* map )
{
	static lightSetMapCache_t cache;
	cache.Ensure( map );
	return cache;
}

static bool LightSetIsTargeted( const char* name )
{
	const idMapFile* map = gameLocal.GetLoadedMap();
	if( map == NULL || name == NULL || name[0] == '\0' )
	{
		return false;
	}
	const lightSetMapCache_t& cache = LightSetGetMapCache( map );
	for( int i = cache.targetHash.First( cache.targetHash.GenerateKey( name, true ) ); i != -1; i = cache.targetHash.Next( i ) )
	{
		if( cache.targetNames[i] == name )
		{
			return true;
		}
	}
	return false;
}

// returns true if a bound light's master fixture stays in place closely enough that a fixed-position bounce set holds:
// dangling bind targets (never bound at runtime), hanging env_swinglight* fixtures, or purely static ancestor chains.
// Translating movers/elevators and rotating spotlight mounts remain excluded.
static bool LightSetBindAllowsBounce( const char* bindName )
{
	if( bindName == NULL || bindName[0] == '\0' )
	{
		return true;
	}
	if( idStr::Icmp( bindName, "worldspawn" ) == 0 || idStr::Icmp( bindName, "world" ) == 0 )
	{
		return true;
	}
	const idMapFile* map = gameLocal.GetLoadedMap();
	if( map == NULL )
	{
		return false;
	}
	const lightSetMapCache_t& cache = LightSetGetMapCache( map );
	int idx = cache.FindEntityIndex( bindName );
	if( idx < 0 )
	{
		return true;		// dangling bind: Event_SpawnBind never attaches this light
	}
	const idStr& masterClass = cache.entClassnames[idx];
	if( idStr::Icmpn( masterClass.c_str(), "env_swinglight", 14 ) == 0 )
	{
		return true;		// hanging swinglight fixture (including sway-only anchors)
	}
	// walk bind ancestors to ensure every entity in the chain is purely static
	const int maxHops = 16;
	idStr curName = bindName;
	for( int hop = 0; hop < maxHops; hop++ )
	{
		idx = cache.FindEntityIndex( curName.c_str() );
		if( idx < 0 )
		{
			return true;	// broken ancestor chain stays unattached
		}
		const idStr& cls = cache.entClassnames[idx];
		bool isStatic = ( cls.Icmp( "func_static" ) == 0 || cls.Icmp( "worldspawn" ) == 0 || cls.Icmp( "world" ) == 0 );
		if( !isStatic )
		{
			const idDeclEntityDef* def = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, cls.c_str(), false ) );
			isStatic = ( def != NULL && idStr::Icmp( def->dict.GetString( "spawnclass" ), "idStaticEntity" ) == 0 );
		}
		if( !isStatic )
		{
			return false;
		}
		const idStr& parentBind = cache.entBinds[idx];
		if( parentBind.Length() == 0 || parentBind.Icmp( "worldspawn" ) == 0 || parentBind.Icmp( "world" ) == 0 )
		{
			return true;
		}
		curName = parentBind;
	}
	return false;
}

// emitter-normalized effective color max matching emitter.inc.hlsl's spherical volume-mean attenuation relative
// to centered lights/squarelight1 (0.1306), compensating relightMap's offset radius-growth & curve-factor scaling
static float LightSetEffectiveColorMax( const idVec3& onColor, const renderLight_t& rl )
{
	const float cMax = Max( onColor.x, Max( onColor.y, onColor.z ) );
	if( cMax <= 0.0f || !EM_ShadesAsEmitter( rl.emitter ) || rl.emitter.shape == EM_SUN )
	{
		return cMax;
	}
	const float range = Max( EM_Range( rl.lightRadius ), 1.0f );
	const float start = idMath::ClampFloat( 0.0f, range - 1.0f, rl.emitter.start );
	const float inner = start / range;
	const float k = ( range - start ) / Max( rl.emitter.size, 1.0f );
	const float denom = Max( 1.0f - inner, 1e-3f );
	const int N = 32;
	float sum = 0.0f;
	for( int i = 0; i < N; i++ )
	{
		const float t = ( i + 0.5f ) / ( float )N;
		const float u = idMath::ClampFloat( 0.0f, 1.0f, ( t - inner ) / denom );
		float f = 0.0f;
		if( rl.emitter.falloff == EMF_LINEAR )
		{
			f = 1.0f - u;
		}
		else if( rl.emitter.falloff == EMF_SMOOTH )
		{
			f = 1.0f - ( u * u * ( 3.0f - 2.0f * u ) );
		}
		else if( rl.emitter.falloff == EMF_EXPONENTIAL )
		{
			const float w = idMath::ClampFloat( 0.0f, 1.0f, 1.0f - u * u * u * u );
			f = ( w * w ) * idMath::Exp( -k * u );
		}
		else if( rl.emitter.falloff == EMF_INVSQUARE_CLAMPED )
		{
			const float w = idMath::ClampFloat( 0.0f, 1.0f, 1.0f - u * u * u * u );
			const float d = u * k + 1e-3f;
			f = ( w * w ) / ( d * d + 1.0f );
		}
		else
		{
			const float w = idMath::ClampFloat( 0.0f, 1.0f, 1.0f - u * u * u * u );
			const float d = u * k + 1e-3f;
			f = ( w * w ) / ( d * d );
		}
		if( rl.emitter.energyClamp )
		{
			f = idMath::ClampFloat( 0.0f, 1.0f, f );
		}
		else
		{
			f = Min( f, 64.0f );
		}
		sum += f * t * t;
	}
	const float meanAtten = 3.0f * sum / ( float )N;
	float g = 1.0f;
	if( rl.emitter.shape == EM_OMNI )
	{
		float maxFrac = 0.0f;
		for( int i = 0; i < 3; i++ )
		{
			const float rAxis = Max( rl.lightRadius[i], 1.0f );
			maxFrac = Max( maxFrac, Min( idMath::Fabs( rl.lightCenter[i] ) / rAxis, 0.75f ) );
		}
		g = Min( 1.0f / ( 1.0f - maxFrac ), 1.75f );
	}
	return cMax * ( meanAtten / 0.1306f ) * g * g;
}

// what sets a light's strength now against its reference strength: its material, its colour and its parms ( 3, 5, 6 and 7
// as parsed, so that an absent key and its default written out are one set, J29 review 8; 4 and 8 to 11 as written:
// shaderParm4's absent default is the spawn time, the parse leaves 8 to 11 ). Lights equal in these, switched together,
// keep one ratio of colour now to colour at reference, which is what one weight a set needs to be exact
static unsigned int LightSetHashLook( unsigned int key, const idDict& args, const renderLight_t& rl )
{
	const idVec3 onColor( rl.shaderParms[SHADERPARM_RED], rl.shaderParms[SHADERPARM_GREEN], rl.shaderParms[SHADERPARM_BLUE] );
	key = LightSetHash( key, ( rl.shader != NULL ) ? rl.shader->GetName() : "" );
	key = LightSetHashFloats( key, &onColor.x, 3 );
	for( int p = 3; p < MAX_ENTITY_SHADER_PARMS; p++ )
	{
		if( p == 3 || ( p >= 5 && p <= 7 ) )
		{
			key = LightSetHashFloats( LightSetHash( key, "|" ), &rl.shaderParms[p], 1 );
		}
		else
		{
			key = LightSetHash( LightSetHash( key, "|" ), args.GetString( va( "shaderParm%d", p ), "" ) );
		}
	}
	// an emitter's effect scales its colour each tic on its own curve, speed, amount and phase ( Neon's third read, bite 13
	// item 1 ); a light without the emitter block hashes as before
	if( rl.emitter.enabled )
	{
		const float effect[4] = { ( float )rl.emitter.effect, rl.emitter.effectSpeed, rl.emitter.effectAmount, rl.emitter.effectPhase };
		key = LightSetHashFloats( LightSetHash( key, "|emit" ), effect, 4 );
	}
	return key;
}

// a set of its own: the light's map name, and for a light named "" its origin too, so two unnamed lights are two sets
// ( Neon's read of the fixes 7 )
static unsigned int LightSetHashOwn( unsigned int key, const char* entityName, const renderLight_t& rl )
{
	key = LightSetHash( LightSetHash( key, "own:" ), entityName );
	return ( entityName == NULL || entityName[0] == '\0' ) ? LightSetHashFloats( key, &rl.origin.x, 3 ) : key;
}

// from the spawn arguments alone ( rl: ParseSpawnArgsToRenderLight's result of the same args ), so that a load, after fades,
// colour changes, damage or a break, gives the key the spawn gave; entityName is the map's name of the light ( the spawn
// arguments' "name", which a script's setName leaves: Carbon's review of the fixes 3 ), the name the map's targets name
static int LightBounceSetKey( const idDict& args, const renderLight_t& rl, const char* entityName )
{
	const idVec3 onColor( rl.shaderParms[SHADERPARM_RED], rl.shaderParms[SHADERPARM_GREEN], rl.shaderParms[SHADERPARM_BLUE] );
	const bool breakable = args.GetInt( "health", "0" ) != 0;
	const idMaterial* shader = rl.shader;
	if( shader != NULL && ( shader->IsFogLight() || shader->IsBlendLight() ) )
	{
		return 0;
	}
	unsigned int key = 2166136261u;
	const char* hand = args.GetString( "bounce_set", "" );
	if( hand[0] != '\0' )
	{
		if( idStr::Cmp( hand, "0" ) == 0 )
		{
			return 0;
		}
		// a named bank ( J29 review, Qwen A2 ): one set a look within it ( material, colour, parms ), so that a bank of lamps of
		// different colours gets one exact set a colour, not one weight averaged over all its lamps
		key = ( idStr::Cmp( hand, "1" ) == 0 ) ? LightSetHashOwn( key, entityName, rl ) : LightSetHashLook( LightSetHash( LightSetHash( LightSetHash( key, "name:" ), hand ), "|" ), args, rl );	// "|": no word and material run together ( Neon's third read )
		return ( key != 0 ) ? ( int )key : 1;
	}
	const char* bindName = args.GetString( "bind", "" );
	if( bindName[0] != '\0' && !LightSetBindAllowsBounce( bindName ) )
	{
		return 0;		// BL-7: moving/rotating bound light stays baked where it spawns
	}
	if( args.GetInt( "style", "-1" ) >= 0 && !EM_ShadesAsEmitter( rl.emitter ) )		// TRACK J ( WP-J26 ): at emit_texture 2 a style applies, as SharedThink
	{
		return 0;		// a light style animates the radius: no one bake of its bounce holds ( Neon's design read 6 )
	}
	// faint: its bounce would not show ( BL-4 )
	float radius;
	if( rl.parallel )
	{
		radius = idMath::INFINITUM;
	}
	else if( rl.pointLight || EM_ShadesAsEmitter( rl.emitter ) )
	{
		// an emitter spot is neither a point nor a parallel light and reads no light_target, light_start or light_end: its
		// range is in lightRadius ( ParseSpawnArgsToRenderLight; J29 review, Qwen K1 ). TRACK J ( WP-J26 ): at emit_texture 2 a
		// projected light has its frustum, as a texture light
		radius = Max( rl.lightRadius.x, Max( rl.lightRadius.y, rl.lightRadius.z ) );
	}
	else
	{
		radius = Max( rl.target.Length(), ( rl.end - rl.start ).Length() );
	}
	if( radius < 96.0f || LightSetEffectiveColorMax( onColor, rl ) < 0.1f )
	{
		return 0;
	}
	const int varies = ( shader != NULL ) ? shader->LightStrengthVaries() : 0;
	// switched: starts off or hidden, breaks ( by damage or by a trigger ), or another entity of the map targets it; an
	// emitter's effect ( emit_effect ) scales its colour each tic, as a flicker does, but on its own phase
	const bool switched = args.GetBool( "start_off", "0" ) || args.GetBool( "hide", "0" ) || args.GetBool( "break", "0" ) || breakable || LightSetIsTargeted( entityName );
	const bool effect = rl.emitter.enabled && rl.emitter.effect != 0;
	if( switched || effect || ( varies & idMaterial::LIGHT_STRENGTH_SOUND ) != 0 )
	{
		key = LightSetHashOwn( key, entityName, rl );
	}
	else if( ( varies & idMaterial::LIGHT_STRENGTH_ANIMATED ) != 0 )
	{
		// the same material, colour and parms ( LightSetHashLook: lamps that flicker in step )
		key = LightSetHashLook( LightSetHash( key, "anim:" ), args, rl );
	}
	else
	{
		return 0;
	}
	return ( key != 0 ) ? ( int )key : 1;
}

static int LightBounceSetKey( const idDict& args, const char* entityName )
{
	renderLight_t rl;
	gameEdit->ParseSpawnArgsToRenderLight( &args, &rl );
	return LightBounceSetKey( args, rl, entityName );
}

// the light's identity in its set ( renderLight_t::bounceId; J29 review, Opus 1 ): its entity's name alone, so that an edit of
// its colour or its keys after the bake leaves it in the set the bake put it in ( a rename is caught by its origin, the
// renderer's second test ); 0 = none, for an empty name ( a map's "name" "": no two lights share an identity by it, Carbon's
// review of the fixes 3 ), else never 0
static int LightBounceId( const char* entityName )
{
	if( entityName == NULL || entityName[0] == '\0' )
	{
		return 0;
	}
	const unsigned int id = LightSetHash( LightSetHash( 2166136261u, "id:" ), entityName );
	return ( id != 0 ) ? ( int )id : 1;
}
// ---- END TRACK J ----

// WP-J16 ( Wave 4A ): parse per-light analytical caustics override keys without changing the save stream
static void ParseLightCausticsKeys( const idDict* args, renderLight_t* renderLight )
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

/*
================
idGameEdit::ParseSpawnArgsToRenderLight

parse the light parameters
this is the canonical renderLight parm parsing,
which should be used by dmap and the editor
================
*/
void idGameEdit::ParseSpawnArgsToRenderLight( const idDict* args, renderLight_t* renderLight )
{
	bool	gotTarget, gotUp, gotRight;
	const char*	texture;
	idVec3	color;

	memset( renderLight, 0, sizeof( *renderLight ) );
	const float distanceScale = gameLocal.world != NULL ? gameLocal.world->spawnArgs.GetFloat( "maxVisDistScale", "1" ) : 1.0f;
	const float pixelScale = gameLocal.world != NULL ? gameLocal.world->spawnArgs.GetFloat( "minVisPixelsScale", "1" ) : 1.0f;
	renderLight->maxVisDist = Max( 0.0f, args->GetFloat( "maxVisDist", "0" ) * distanceScale );
	renderLight->minVisPixels = Max( 0.0f, args->GetFloat( "minVisPixels", "0" ) * pixelScale );

	if( !args->GetVector( "light_origin", "", renderLight->origin ) )
	{
		args->GetVector( "origin", "", renderLight->origin );
	}

	//puncho start - the emitter block is parsed here, once, before the frustum vectors ( G0 section 4 ): an
	// emitter reads none of the five ( EC-01: each GetVector runs a sscanf, absent key or not ), so a stale
	// partial set neither rejects it nor costs it anything, and they stay zero. Its material is fixed
	// below. A light without the key pays one lookup and then reads what it always read, in that order
	EM_ParseFromDict( args, &renderLight->emitter );
	// TRACK J ( WP-J26 ): at emit_texture 1 and 2 the material is the "texture" key's ( a fog, blend or ambient one is refused: the
	// block goes back to 0 ); at 2 the light reads every key a texture light reads, so isEmitter is the curve's test, not the flag's
	const idMaterial* emitterTexture = EM_ResolveTextureMaterial( args, &renderLight->emitter );
	const bool isEmitter = EM_ShadesAsEmitter( renderLight->emitter );
	// TRACK J end

	gotTarget = gotUp = gotRight = false;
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
	}

	// TRACK J ( WP-J10 ): the lamp's keys before the return below, so a light with bad target info reads them at its spawn as
	// RestoreRenderLight does after a load ( review B-3 ); they read no frustum data. Emitter and texture lights alike
	ParseLightShapeKeys( args, renderLight );

	// we should have all of the target/right/up or none of them; an emitter has none
	if( ( gotTarget || gotUp || gotRight ) != ( gotTarget && gotUp && gotRight ) )
	{
		gameLocal.Printf( "Light at (%f,%f,%f) has bad target info\n",
						  renderLight->origin[0], renderLight->origin[1], renderLight->origin[2] );
		return;
	}
	//puncho end

	if( !gotTarget )
	{
		renderLight->pointLight = true;

		//puncho - an emitter reads light_radius once and light_center only where it uses it, in its branch below, and never "light" ( EC-01 )
		if( !isEmitter )
		{
			// allow an optional relative center of light and shadow offset
			args->GetVector( "light_center", "0 0 0", renderLight->lightCenter );

			// create a point light
			if( !args->GetVector( "light_radius", "300 300 300", renderLight->lightRadius ) )
			{
				float radius;

				args->GetFloat( "light", "300", radius );
				renderLight->lightRadius[0] = renderLight->lightRadius[1] = renderLight->lightRadius[2] = radius;
			}
		}
	}

	// get the rotation matrix in either full form, or single angle form
	idAngles angles;
	idMat3 mat;
	if( !args->GetMatrix( "light_rotation", "1 0 0 0 1 0 0 0 1", mat ) )
	{
		if( !args->GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", mat ) )
		{
			// RB: light_angles is specific for lights that have been modified by the editLights command
			// these lights have a static model and are not proper grouped using func_group
			if( args->GetAngles( "light_angles", "0 0 0", angles ) )
			{
				angles[ 0 ] = idMath::AngleNormalize360( angles[ 0 ] );
				angles[ 1 ] = idMath::AngleNormalize360( angles[ 1 ] );
				angles[ 2 ] = idMath::AngleNormalize360( angles[ 2 ] );

				mat = angles.ToMat3();
			}
			// RB: TrenchBroom interop
			// support "angles" like in Quake 3
			else if( args->GetAngles( "angles", "0 0 0", angles ) )
			{
				angles[ 0 ] = idMath::AngleNormalize360( angles[ 0 ] );
				angles[ 1 ] = idMath::AngleNormalize360( angles[ 1 ] );
				angles[ 2 ] = idMath::AngleNormalize360( angles[ 2 ] );

				mat = angles.ToMat3();
			}
			else
			{
				args->GetFloat( "angle", "0", angles[ 1 ] );
				angles[ 0 ] = 0;
				angles[ 1 ] = idMath::AngleNormalize360( angles[ 1 ] );
				angles[ 2 ] = 0;
				mat = angles.ToMat3();
			}
		}
	}

	// fix degenerate identity matrices
	mat[0].FixDegenerateNormal();
	mat[1].FixDegenerateNormal();
	mat[2].FixDegenerateNormal();

	renderLight->axis = mat;

	// check for other attributes
	args->GetVector( "_color", "1 1 1", color );
	renderLight->shaderParms[ SHADERPARM_RED ]		= color[0];
	renderLight->shaderParms[ SHADERPARM_GREEN ]	= color[1];
	renderLight->shaderParms[ SHADERPARM_BLUE ]		= color[2];
	args->GetFloat( "shaderParm3", "1", renderLight->shaderParms[ SHADERPARM_TIMESCALE ] );
	if( !args->GetFloat( "shaderParm4", "0", renderLight->shaderParms[ SHADERPARM_TIMEOFFSET ] ) )
	{
		// offset the start time of the shader to sync it to the game time
		renderLight->shaderParms[ SHADERPARM_TIMEOFFSET ] = -MS2SEC( gameLocal.time );
	}

	args->GetFloat( "shaderParm5", "0", renderLight->shaderParms[5] );
	args->GetFloat( "shaderParm6", "0", renderLight->shaderParms[6] );
	args->GetFloat( "shaderParm7", "0", renderLight->shaderParms[ SHADERPARM_MODE ] );
	args->GetBool( "noshadows", "0", renderLight->noShadows );
	args->GetBool( "nospecular", "0", renderLight->noSpecular );
	//puncho - reconcile: read the upgrade keys for emitter and texture lights alike
	args->GetBool( "primarySun", "0", renderLight->primarySun );
	renderLight->forwardMode = ( byte )idMath::ClampInt( 0, 2, args->GetInt( "forward", "0" ) );
	renderLight->volumetricMode = ( byte )idMath::ClampInt( 0, 2, args->GetInt( "volumetric", "0" ) );
	renderLight->fogAlbedo = idMath::ClampFloat( 0.0f, 1.0f, args->GetFloat( "fog_albedo", "0" ) );
	float fogAlbedoKey = 0.0f;			// TRACK J ( WP-J23 ): without a key that reads as a number, r_volumetricFogLightAlbedo ( Neon's review 1 )
	renderLight->fogAlbedoOwn = LightShapeKeyFloat( args, "fog_albedo", fogAlbedoKey ) ? 1 : 0;
	renderLight->fogEmissionBias = idMath::ClampFloat( 0.0f, 8.0f, args->GetFloat( "fog_emission", "1" ) ) - 1.0f;
	renderLight->fogEdge = idMath::ClampFloat( 0.0f, 4096.0f, args->GetFloat( "fog_edge", "0" ) );
	renderLight->mediaShadows = args->GetBool( "mediaShadows", "0" ) ? 1 : 0;	// WP-L1: volumetric media shadow casting
	renderLight->noGlow = !args->GetBool( "emit_glow", "1" );		// WP-J21: the emitter's switch ( packed alongside mediaShadows, fogAlbedoOwn, and dynamicShadowFlags )
	ParseLightCausticsKeys( args, renderLight );					// WP-J16: "caustics" / "emit_caustics"
	//puncho start - an emitter reads neither parallel ( the emitter branch sets it from the shape, and the
	// emitter parse reads the key when it needs it ) nor texture, whose material is fixed below: a light
	// that kept its texture key would otherwise load that material and its images for nothing ( G0
	// section 4, EC-01, DP-EC-03 )
	if( !isEmitter )
	{
		args->GetBool( "parallel", "0", renderLight->parallel );

		// TRACK J ( WP-J26, Carbon's review 4 and 6 ): at emit_texture 2 the material EM_ResolveTextureMaterial found, and where the name
		// does not resolve the default R_DeriveLightData gives the light's kind: a NULL shader never equals the derived one, so
		// UpdateLightDef's test failed on every update and an emit_effect or a fade derived the light anew each frame
		if( EM_TakesLightTexture( renderLight->emitter ) )
		{
			renderLight->shader = ( emitterTexture != NULL ) ? emitterTexture : declManager->FindMaterial( renderLight->pointLight ? "lights/defaultPointLight" : "lights/defaultProjectedLight" );
		}
		else
		{
			args->GetString( "texture", "lights/squarelight1", &texture );

			// allow this to be NULL
			renderLight->shader = declManager->FindMaterial( texture, false );
		}
		// TRACK J end
	}
	//puncho end

	//puncho start - emitter lights ignore texture, style and the five frustum vectors
	if( isEmitter )
	{
		// one colour stage, no condition, no texture matrix; chosen here and not in the renderer, so
		// the redundant-update test compares the same shader on every update
		// TRACK J ( WP-J26 ): at emit_texture 1 the light's own material gives the colour ( its images are never sampled ); a name
		// that does not resolve takes the default, never NULL
		renderLight->shader = ( emitterTexture != NULL ) ? emitterTexture : declManager->FindMaterial( "lights/defaultPointLight", false );

		// target, right, up, start and end were never read ( EC-01 ), so they are still the memset's
		// zero; light_radius and light_center are read here and only here ( a spot reads no centre )
		idVec3 radius;
		args->GetVector( "light_radius", "300 300 300", radius );
		radius.x = Max( radius.x, 1.0f );
		radius.y = Max( radius.y, 1.0f );
		radius.z = Max( radius.z, 1.0f );

		if( renderLight->emitter.shape == EM_SPOT )
		{
			// the renderer builds the cone from the range and the emitter block, every time it derives
			const float range = EM_Range( radius );
			renderLight->pointLight = false;
			renderLight->parallel = false;
			renderLight->lightRadius.Set( range, range, range );
			renderLight->lightCenter.Zero();
		}
		else
		{
			// omni: a point box, light_center moves the bulb; sun: a parallel box, light_center is
			// the direction toward the sun, as a texture sun has
			renderLight->pointLight = true;
			renderLight->parallel = ( renderLight->emitter.shape == EM_SUN );
			renderLight->lightRadius = radius;
			args->GetVector( "light_center", "0 0 0", renderLight->lightCenter );
		}
	}
	//puncho end

	ParseSunAimKeys( args, renderLight );		// TRACK J ( J-d editor ): sun_azimuth and sun_elevation win over light_center on a sun
}

// ---- WP-J27: the light's own bloom ----

// the float of a bloom key clamped to [ minValue, maxValue ]; false, and value left as it was, where the key is absent or not a
// number. atof reads "nan" as a NaN, and idMath::ClampFloat would pass one through ( both its tests are false ), so a NaN takes
// the key's default here
static bool BloomKeyFloat( const idDict* args, const char* key, float minValue, float maxValue, float& value )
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

// sets a fixture's glow switch and bloom style and presents the change; a fixture that has them already is left alone, so a
// map whose lights keep the view's bloom presents nothing more than before
static void SetFixtureBloom( idStaticEntity* fixture, bool noGlow, const renderBloomStyle_t& style )
{
	if( fixture == NULL )
	{
		return;
	}
	renderEntity_t* rent = fixture->GetRenderEntity();
	if( rent->noGlow == noGlow && memcmp( &rent->bloomStyle, &style, sizeof( style ) ) == 0 )
	{
		return;
	}
	rent->noGlow = noGlow;
	rent->bloomStyle = style;
	fixture->BecomeActive( TH_UPDATEVISUALS );
	fixture->Present();
}

/*
================
idLight::ParseBloomStyle

WP-J27 ( the owner, 2026-11-27: lights have their own bloom settings, the regular unpointed glow or the stars with configurable
points and widths ): a light's bloom from its bloom_* keys ( RenderWorld.h's BLOOM_KEY_* ), the light editor's Bloom tab and the
FGD write them. bloom_shape 1 is a star, 2 a glow, anything else 0, the view's. A star or a glow starts from its System Options
defaults and reads its own keys; the view's shape reads none of them, so every star and glow field stays 0 and two view styles
compare equal byte for byte ( the stage loop finds a style's slot by memcmp ). The strength and the hot boost are read for every
shape: bloom_intensity 0 to 4 ( 1 ), stored less 1; bloom_hot_boost 0 to 8 stops where the key is on the light, else the view's
hot boost. Every value is clamped to its range; a NaN ( "nan" ) takes the key's default, and other text reads as 0, as atof
reads it ( review R2-N10 )
================
*/
void idLight::ParseBloomStyle( const idDict* args, renderBloomStyle_t& style )
{
	int shape = args->GetInt( BLOOM_KEY_SHAPE, "0" );
	if( shape != BLOOM_STYLE_STAR && shape != BLOOM_STYLE_GLOW )
	{
		shape = BLOOM_STYLE_VIEW;
	}
	R_BloomStyleDefaults( style, shape );		// pad and the other shapes' fields 0

	if( shape == BLOOM_STYLE_STAR )
	{
		const idKeyValue* spikes = args->FindKey( BLOOM_KEY_SPIKES );
		if( spikes != NULL )
		{
			style.spikes = ( byte )idMath::ClampInt( 1, 7, atoi( spikes->GetValue() ) );
		}
		BloomKeyFloat( args, BLOOM_KEY_SPIKE_ROTATION, 0.0f, 1.0f, style.spikeRotation );
		BloomKeyFloat( args, BLOOM_KEY_SPIKE_RADIUS, 0.0f, 1.0f, style.spikeRadius );
		BloomKeyFloat( args, BLOOM_KEY_SPIKE_BLUR, 0.0f, 1.0f, style.spikeBlur );
		BloomKeyFloat( args, BLOOM_KEY_SPIKE_SPREAD, 0.0f, 1.0f, style.spikeSpread );
		BloomKeyFloat( args, BLOOM_KEY_SPIKE_RATIO, -1.0f, 1.0f, style.spikeRatio );
		BloomKeyFloat( args, BLOOM_KEY_SPIKE_RINGING, 0.0f, 1.0f, style.spikeRinging );
		BloomKeyFloat( args, BLOOM_KEY_SPIKE_SHIFT, 0.0f, 1.0f, style.spikeShift );
		BloomKeyFloat( args, BLOOM_KEY_SPIKE_FALLOFF, 0.0f, 1.0f, style.spikeFalloff );
	}
	else if( shape == BLOOM_STYLE_GLOW )
	{
		BloomKeyFloat( args, BLOOM_KEY_GLOW_RADIUS, 0.0f, 1.0f, style.glowRadius );
		BloomKeyFloat( args, BLOOM_KEY_GLARE, 0.0f, 1.0f, style.glare );
	}

	float intensity = 1.0f;
	BloomKeyFloat( args, BLOOM_KEY_INTENSITY, 0.0f, 4.0f, intensity );
	style.intensityBias = intensity - 1.0f;		// exactly 0 at 1, so the default stays the view's

	// a hot boost of 0 on the light is its own 0, not the view's; a key that is not a number is as no key
	float hotBoost = 0.0f;
	if( BloomKeyFloat( args, BLOOM_KEY_HOT_BOOST, 0.0f, 8.0f, hotBoost ) )
	{
		style.hotBoostOwn = 1;
		style.hotBoost = hotBoost;
	}
}
// ---- END WP-J27 ----

/*
================
idLight::UpdateChangeableSpawnArgs
================
*/
void idLight::UpdateChangeableSpawnArgs( const idDict* source )
{
// jmarshall
	//puncho - P2b.2.5b: these repeat LIGHT_SCHEMA's lightStyleFrameTime and lightStyle defaults (Light.h) and must stay
	// equal to them, as must RestoreRenderLight's ls_frametime read
	lightStyleFrameTime = spawnArgs.GetInt( "ls_frametime", "100" );
	lightStyle = spawnArgs.GetInt( "style", -1 );

	lightStyleState.Reset();
// jmarshall end

	idEntity::UpdateChangeableSpawnArgs( source );

	if( source )
	{
		source->Print();
	}
	FreeSoundEmitter( true );
	gameEdit->ParseSpawnArgsToRefSound( source ? source : &spawnArgs, &refSound );
	if( refSound.shader && !refSound.waitfortrigger )
	{
		StartSoundShader( refSound.shader, SND_CHANNEL_ANY, 0, false, NULL );
	}

	//puncho start - the fixture's flare reads the light's material (Spawn sets it); a kind switch in an
	// editor changes that material, so it follows here. A texture light that stays one keeps today's
	// behaviour: its reference shader is the spawn material
	const bool wasEmitter = renderLight.emitter.enabled;
	//puncho end

	gameEdit->ParseSpawnArgsToRenderLight( source ? source : &spawnArgs, &renderLight );
	renderLight.bounceSet = LightBounceSetKey( source ? *source : spawnArgs, renderLight, ( source ? *source : spawnArgs ).GetString( "name", name.c_str() ) );		// TRACK J ( WP-J29 ): an edit's key, from the parse just made
	renderLight.bounceId = LightBounceId( name.c_str() );		// TRACK J ( WP-J29 ): its identity ( J29 review, Opus 1 )

	//puncho start
	if( wasEmitter || renderLight.emitter.enabled )
	{
		renderEntity.referenceShader = renderLight.shader;
	}
	//puncho end

	// WP-J21: an edited emit_glow reaches the visual model too ( UpdateVisuals below presents it )
	renderEntity.noGlow = renderLight.noGlow;
	// WP-J27: and the edited bloom keys; the fixture takes both when it is linked again below
	ParseBloomStyle( source ? source : &spawnArgs, renderEntity.bloomStyle );

	// D62: an edited radius and colour are what style and emit_effect scale from now on (a radius base
	// left at the spawn radius made SharedThink undo a styled light's radius edit)
	lightStyleBase = renderLight.lightRadius;
	effectBaseColor.Set( renderLight.shaderParms[ SHADERPARM_RED ], renderLight.shaderParms[ SHADERPARM_GREEN ], renderLight.shaderParms[ SHADERPARM_BLUE ] );

	// RB: allow the ingame light editor to move the light
	// D36 / RV-3: the entity pose comes from the same dict, exactly as idEntity::Spawn derives it,
	// and the light's offsets from it exactly as Spawn; putting the physics at the render light's
	// pose moved a fixture onto its light and applied a light_origin offset twice in Present
	const idDict* args = source ? source : &spawnArgs;
	idVec3 entOrigin;
	idMat3 entAxis;

	args->GetVector( "origin", "0 0 0", entOrigin );
	if( args->GetString( "model" )[0] != '\0' )
	{
		// only entities with a model have origin brushes
		entOrigin += args->GetVector( BRUSH_ORIGIN_KEY, "0 0 0" );
	}

	if( !args->GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", entAxis ) )
	{
		idAngles entAngles;

		entAxis.Identity();
		if( args->GetAngles( "angles", "0 0 0", entAngles ) )
		{
			if( entAngles.pitch != 0.0f || entAngles.yaw != 0.0f || entAngles.roll != 0.0f )
			{
				entAxis = entAngles.ToMat3();
			}
		}
		else
		{
			const float angle = args->GetFloat( "angle" );
			if( angle != 0.0f )
			{
				entAxis = idAngles( 0.0f, angle, 0.0f ).ToMat3();
			}
		}
	}

	// a bound static physics holds a master-relative pose
	if( !GetBindMaster() )
	{
		GetPhysics()->SetOrigin( entOrigin );
		GetPhysics()->SetAxis( entAxis );
	}

	localLightOrigin = ( renderLight.origin - entOrigin ) * entAxis.Transpose();
	localLightAxis = renderLight.axis * entAxis.Transpose();

	// link func_static modelTarget
	idStaticEntity* oldFixture = modelTarget.GetEntity();		// WP-J27
	modelTarget = NULL;
	const char* target = NULL;
	if( source )
	{
		target = source->GetString( "modelTarget" );
	}
	else
	{
		target = spawnArgs.GetString( "modelTarget" );
	}

	if( target != NULL && target[0] != '\0' )
	{
		PostEventMS( &EV_Light_UpdateModelTarget, 0 );		// WP-J27: which gives the fixture the light's glow switch and bloom style
	}

	// WP-J27: a fixture the light no longer names gives back the light's glow switch and bloom style ( a func_static has no keys
	// for either, so it goes back to how it spawned: it glows, with the view's bloom ); the same fixture keeps them until the
	// event above sets them again. Names compare as gameLocal.FindEntity compares them
	if( oldFixture != NULL && ( target == NULL || idStr::Icmp( oldFixture->GetName(), target ) != 0 ) )
	{
		renderBloomStyle_t viewStyle;
		R_BloomStyleDefaults( viewStyle, BLOOM_STYLE_VIEW );
		SetFixtureBloom( oldFixture, false, viewStyle );
	}
	// RB end

	UpdateVisuals();
}

/*
================
idLight::idLight
================
*/
idLight::idLight():
	previousBaseColor( vec3_zero ) ,
	nextBaseColor( vec3_zero )
{
	memset( &renderLight, 0, sizeof( renderLight ) );
	localLightOrigin	= vec3_zero;
	localLightAxis		= mat3_identity;
	lightDefHandle		= -1;
	levels				= 0;
	currentLevel		= 0;
	baseColor			= vec3_zero;
	breakOnTrigger		= false;
	count				= 0;
	triggercount		= 0;
	lightParent			= NULL;
	fadeFrom.Set( 1, 1, 1, 1 );
	fadeTo.Set( 1, 1, 1, 1 );
	fadeStart			= 0;
	fadeEnd				= 0;
	soundWasPlaying		= false;
	//puncho start
	emitterBroken		= false;
	//puncho end

// RB begin
	lightStyle			= -1;
	lightStyleFrameTime = 100;
	lightStyleBase.Set( 300, 300, 300 );
	effectBaseColor.Set( 1, 1, 1 );

	lightStyleState.Reset();

	modelTarget			= NULL;
// RB end
}

/*
================
idLight::~idLight
================
*/
idLight::~idLight()
{
	if( lightDefHandle != -1 )
	{
		gameRenderWorld->FreeLightDef( lightDefHandle );
	}
}

/*
================
idLight::Save

archives object for save game file
================
*/
void idLight::Save( idSaveGame* savefile ) const
{
	// RB: TODO light styles
	LIGHT_SCHEMA( SCHEMA_SAVE, ( *this ) )	//puncho - P2b.2.5b: the list is in Light.h
}

static bool Light_IsWelderLightName( const char* entName )
{
	return entName != NULL && idStr::Icmpn( entName, "weld", 4 ) == 0 && idStr::FindText( entName, "_light", false ) >= 0;
}

static void Light_ApplyWelderEmitterConfig( idLight* self, const idDict& spawnArgs, const idStr& name, renderLight_t& renderLight, idVec3& lightStyleBase, bool isRestore )
{
	if( !Light_IsWelderLightName( name.c_str() ) )
	{
		return;
	}
	gameLocal.dynamicBounce.RegisterExtraSource( self );
	if( g_dynamicEmitterLights.GetBool() )
	{
		renderLight.lightRadius.x = Max( renderLight.lightRadius.x, 192.0f );
		renderLight.lightRadius.y = Max( renderLight.lightRadius.y, 192.0f );
		renderLight.lightRadius.z = Max( renderLight.lightRadius.z, 192.0f );
		lightStyleBase = renderLight.lightRadius;
		Game_ConfigureDynamicOmniEmitter( renderLight, 0.22f, true );
	}
	else if( isRestore )
	{
		idVec3 origRad;
		spawnArgs.GetVector( "light_radius", "64 64 64", origRad );
		renderLight.lightRadius = origRad;
		lightStyleBase = origRad;
		Game_ConfigureDynamicOmniEmitter( renderLight, 0.22f, true );
		renderLight.noShadows = spawnArgs.GetBool( "noshadows", "0" );
	}
}

bool idLight::IsDynamicWelderLight() const
{
	return g_dynamicEmitterLights.GetBool() && lightDefHandle != -1 && renderLight.emitter.enabled && Light_IsWelderLightName( name.c_str() );
}

/*
================
idLight::Restore

unarchives object from save game file
================
*/
void idLight::Restore( idRestoreGame* savefile )
{
	LIGHT_SCHEMA( SCHEMA_RESTORE, ( *this ) )	//puncho - P2b.2.5b: the list is in Light.h

	// WP-J27: the fixture's own Restore reads its render entity from the stream, with a cleared style and noGlow 0, and it
	// may come after this one; so the light gives it both once every object is restored, by the event that links it at
	// spawn ( posted here as idMover::Restore posts EV_PostRestore; it links the same entity by its name ). A light whose
	// save holds no link stays without one, as before
	//puncho - renderer join v0001.3w: moved here from the stock reads, which LIGHT_SCHEMA replaced; modelTarget's row
	// reads it only from BUILD_NUMBER_SAVE_VERSION_LIGHT_MODELTARGET_CHANGE on, and an older save leaves it NULL ( spawn id 0 )
	if( modelTarget.GetSpawnId() != 0 )
	{
		//puncho - renderer join v0001.3w: idEvent::Restore ran before the objects' Restores, so a copy of this event the save held
		// (a save made before the first frame after a load, as testSaveRoundTrip makes) is dropped; the event is idempotent
		CancelEvents( &EV_Light_UpdateModelTarget );
		PostEventMS( &EV_Light_UpdateModelTarget, 0 );
	}

	lightDefHandle = -1;

	Light_ApplyWelderEmitterConfig( this, spawnArgs, name, renderLight, lightStyleBase, true );

	SetLightLevel();
}

//puncho start - P2b.2.5b: LIGHT_SCHEMA's HAND rows, hand-written at their place in the list (K8)
/*
================
idLight::SaveRenderLight
================
*/
void idLight::SaveRenderLight( idSaveGame* savefile ) const
{
	savefile->WriteRenderLight( renderLight );
}

/*
================
idLight::RestoreRenderLight
================
*/
void idLight::RestoreRenderLight( idRestoreGame* savefile )
{
	savefile->ReadRenderLight( renderLight );
	// from the map's worldspawn: gameLocal.world is restored after every other entity, and its spawnArgs are still empty here
	const idMapFile* loadedMap = gameLocal.GetLoadedMap();
	const idDict* worldArgs = ( loadedMap != NULL && loadedMap->GetNumEntities() > 0 ) ? &loadedMap->GetEntity( 0 )->epairs : NULL;
	const float distanceScale = worldArgs != NULL ? worldArgs->GetFloat( "maxVisDistScale", "1" ) : 1.0f;
	const float pixelScale = worldArgs != NULL ? worldArgs->GetFloat( "minVisPixelsScale", "1" ) : 1.0f;
	renderLight.maxVisDist = Max( 0.0f, spawnArgs.GetFloat( "maxVisDist", "0" ) * distanceScale );
	renderLight.minVisPixels = Max( 0.0f, spawnArgs.GetFloat( "minVisPixels", "0" ) * pixelScale );
	// the save stream holds none of these keys; the entity's saved dict does (no format change)
	renderLight.primarySun = spawnArgs.GetBool( "primarySun", "0" );
	renderLight.forwardMode = ( byte )idMath::ClampInt( 0, 2, spawnArgs.GetInt( "forward", "0" ) );
	renderLight.volumetricMode = ( byte )idMath::ClampInt( 0, 2, spawnArgs.GetInt( "volumetric", "0" ) );
	renderLight.fogAlbedo = idMath::ClampFloat( 0.0f, 1.0f, spawnArgs.GetFloat( "fog_albedo", "0" ) );
	float fogAlbedoKey = 0.0f;			// TRACK J ( WP-J23 ): as at the spawn
	renderLight.fogAlbedoOwn = LightShapeKeyFloat( &spawnArgs, "fog_albedo", fogAlbedoKey ) ? 1 : 0;
	renderLight.fogEmissionBias = idMath::ClampFloat( 0.0f, 8.0f, spawnArgs.GetFloat( "fog_emission", "1" ) ) - 1.0f;
	renderLight.fogEdge = idMath::ClampFloat( 0.0f, 4096.0f, spawnArgs.GetFloat( "fog_edge", "0" ) );
	ParseLightShapeKeys( &spawnArgs, &renderLight );		// TRACK J ( WP-J10 ): the same for lamp_radius, sun_angle and shadow_softness
	ParseSunAimKeys( &spawnArgs, &renderLight );			// TRACK J ( J-d editor ): the stream holds the lightCenter the spawn made of them; the same again
	// WP-L1: restore mediaShadows from saved entity spawnArgs (save stream format unchanged)
	renderLight.mediaShadows = spawnArgs.GetBool( "mediaShadows", "0" ) ? 1 : 0;
	// WP-J21: the same for emit_glow, on the light and its visual model ( idEntity::Restore read the model's entity without it;
	// SetLightLevel below presents both )
	renderLight.noGlow = !spawnArgs.GetBool( "emit_glow", "1" );
	renderEntity.noGlow = renderLight.noGlow;
	ParseLightCausticsKeys( &spawnArgs, &renderLight );
	// WP-J27: the bloom keys alike ( ReadRenderEntity left the style cleared ); the fixture takes both below
	ParseBloomStyle( &spawnArgs, renderEntity.bloomStyle );

	//puncho start - emit_effect plays from the saved emitter block and needs no light_styles; its frame
	// time is spawn data, so it comes back from the restored spawnArgs instead of the constructor's 100
	lightStyleFrameTime = spawnArgs.GetInt( "ls_frametime", "100" );
	//puncho end
	// the radius style is spawn data too and no row saves it: without these a styled light stood still after every load, at
	// whatever radius the save caught. The table as Spawn fills it; the base radius as Spawn's parse of the same arguments gave it
	lightStyle = spawnArgs.GetInt( "style", "-1" );
	light_styles.Clear();
	const int numStyles = spawnArgs.GetInt( "num_styles", "0" );
	for( int i = 0; i < ( ( numStyles > 0 ) ? numStyles : 12 ); i++ )
	{
		light_styles.Append( spawnArgs.GetString( va( "light_style%d", i ), ( numStyles > 0 ) ? "" : predef_lightstyles[ i ] ) );
	}
	if( lightStyle >= 0 )
	{
		renderLight_t parsed;
		gameEdit->ParseSpawnArgsToRenderLight( &spawnArgs, &parsed );
		lightStyleBase = parsed.lightRadius;
	}
	renderLight.bounceSet = LightBounceSetKey( spawnArgs, spawnArgs.GetString( "name", name.c_str() ) );		// TRACK J ( WP-J29 ): the spawn's key again
	renderLight.bounceId = LightBounceId( name.c_str() );		// TRACK J ( WP-J29 ): and its identity ( J29 review, Opus 1 )
}

/*
================
idLight::SavePrelightModel
================
*/
void idLight::SavePrelightModel( idSaveGame* savefile ) const
{
	// RB keep it for savegame compatibility but we have no support for dmap generated shadow models
	savefile->WriteBool( false );
}

/*
================
idLight::RestorePrelightModel
================
*/
void idLight::RestorePrelightModel( idRestoreGame* savefile )
{
	bool hadPrelightModel;
	savefile->ReadBool( hadPrelightModel );
}

/*
================
idLight::SaveFadeFrom
================
*/
void idLight::SaveFadeFrom( idSaveGame* savefile ) const
{
	savefile->WriteVec4( fadeFrom );
}

/*
================
idLight::RestoreFadeFrom
================
*/
void idLight::RestoreFadeFrom( idRestoreGame* savefile )
{
	savefile->ReadVec4( fadeFrom );
}

/*
================
idLight::SaveFadeTo
================
*/
void idLight::SaveFadeTo( idSaveGame* savefile ) const
{
	savefile->WriteVec4( fadeTo );
}

/*
================
idLight::RestoreFadeTo
================
*/
void idLight::RestoreFadeTo( idRestoreGame* savefile )
{
	savefile->ReadVec4( fadeTo );
}
//puncho end

/*
================
idLight::Spawn
================
*/
void idLight::Spawn()
{
	bool start_off;
	bool needBroken;
	const char* demonic_shader;

	// do the parsing the same way dmap and the editor do
	gameEdit->ParseSpawnArgsToRenderLight( &spawnArgs, &renderLight );
	renderLight.bounceSet = LightBounceSetKey( spawnArgs, renderLight, spawnArgs.GetString( "name", name.c_str() ) );		// TRACK J ( WP-J29 ): from the parse just made
	renderLight.bounceId = LightBounceId( name.c_str() );		// TRACK J ( WP-J29 ): its identity ( J29 review, Opus 1 )
// jmarshall: Store the original light radius for the light style.
	lightStyleBase = renderLight.lightRadius;
// jmarshall end

	Light_ApplyWelderEmitterConfig( this, spawnArgs, name, renderLight, lightStyleBase, false );

	// we need the origin and axis relative to the physics origin/axis
	localLightOrigin = ( renderLight.origin - GetPhysics()->GetOrigin() ) * GetPhysics()->GetAxis().Transpose();
	localLightAxis = renderLight.axis * GetPhysics()->GetAxis().Transpose();

	// set the base color from the shader parms
	baseColor.Set( renderLight.shaderParms[ SHADERPARM_RED ], renderLight.shaderParms[ SHADERPARM_GREEN ], renderLight.shaderParms[ SHADERPARM_BLUE ] );
	effectBaseColor = baseColor;
	previousBaseColor.Set( renderLight.shaderParms[ SHADERPARM_RED ], renderLight.shaderParms[ SHADERPARM_GREEN ], renderLight.shaderParms[ SHADERPARM_BLUE ] );
	nextBaseColor.Set( renderLight.shaderParms[ SHADERPARM_RED ], renderLight.shaderParms[ SHADERPARM_GREEN ], renderLight.shaderParms[ SHADERPARM_BLUE ] );

	// set the number of light levels
	//puncho - P2b.2.5b: LIGHT_SCHEMA's keyed rows (Light.h), read where levels was
	LIGHT_SCHEMA( SCHEMA_SPAWN, ( *this ) )
	currentLevel = levels;
	if( levels <= 0 )
	{
		gameLocal.Error( "Invalid light level set on entity #%d(%s)", entityNumber, name.c_str() );
	}

	// make sure the demonic shader is cached
	if( spawnArgs.GetString( "mat_demonic", NULL, &demonic_shader ) )	// HAND: a pointer, applied only when present
	{
		declManager->FindType( DECL_MATERIAL, demonic_shader );
	}

	// game specific functionality, not mirrored in
	// editor or dmap light parsing

	// also put the light texture on the model, so light flares
	// can get the current intensity of the light
	renderEntity.referenceShader = renderLight.shader;

	// WP-J21: the light's visual model ( its "model", breakable or not ) follows the light's emit_glow: at 0 it writes no glow mask
	renderEntity.noGlow = renderLight.noGlow;
	// WP-J27: and it carries the light's own bloom ( idEntity::Spawn's parse left the style cleared, the view's ); a fixture
	// takes both in Event_UpdateModelTarget
	ParseBloomStyle( &spawnArgs, renderEntity.bloomStyle );

	lightDefHandle = -1;		// no static version yet

	spawnArgs.GetBool( "start_off", "0", start_off );	// HAND: a local
	if( start_off )
	{
		Off();
	}

	// Midnight CTF
	if( gameLocal.mpGame.IsGametypeFlagBased() && gameLocal.serverInfo.GetBool( "si_midnight" ) && !spawnArgs.GetBool( "midnight_override" ) )	// HAND: tested in place
	{
		Off();
	}

// jmarshall
	//puncho start - an emitter builds this table too, although nothing reads it for an emitter today:
	// emit_effect plays predef_lightstyles directly, and "style" is not applied to an emitter. It is kept
	// on purpose, because effects in the light's volume may be attached to it later. Revisit it when
	// refraction and heat haze in an emitter's volume are built
	//puncho end
	int numStyles = spawnArgs.GetInt( "num_styles", "0" );	// HAND: a local
	if( numStyles > 0 )
	{
		for( int i = 0; i < numStyles; i++ )
		{
			idStr style = spawnArgs.GetString( va( "light_style%d", i ) );	// HAND: a computed key
			light_styles.Append( style );
		}
	}
	else
	{
		// RB: it's not defined in entityDef light so use predefined Quake 1 table
		for( int i = 0; i < 12; i++ )
		{
			idStr style = spawnArgs.GetString( va( "light_style%d", i ), predef_lightstyles[ i ] );	// HAND: a computed key
			light_styles.Append( style );
		}
	}
// jmarshall end

	triggercount = 0;

	fadeFrom.Set( 1, 1, 1, 1 );
	fadeTo.Set( 1, 1, 1, 1 );
	fadeStart			= 0;
	fadeEnd				= 0;

	// if we have a health make light breakable
	if( health )
	{
		idStr model = spawnArgs.GetString( "model" );		// HAND: a local, the visual model
		if( !model.Length() )
		{
			model = spawnArgs.GetString( "modelTarget" );	// HAND: a local
			if( !model.Length() )
			{
				gameLocal.Error( "Breakable light without a model set on entity #%d(%s)", entityNumber, name.c_str() );
			}
		}

		fl.takedamage	= true;

		// see if we need to create a broken model name
		needBroken = true;
		if( model.Length() && !brokenModel.Length() )
		{
			int	pos;

			needBroken = false;

			pos = model.Find( "." );
			if( pos < 0 )
			{
				pos = model.Length();
			}
			if( pos > 0 )
			{
				model.Left( pos, brokenModel );
			}
			brokenModel += "_broken";
			if( pos > 0 )
			{
				brokenModel += &model[ pos ];
			}
		}

		// make sure the model gets cached
		if( !renderModelManager->CheckModel( brokenModel ) )
		{
			if( needBroken )
			{
				gameLocal.Error( "Model '%s' not found for entity %d(%s)", brokenModel.c_str(), entityNumber, name.c_str() );
			}
			else
			{
				brokenModel = "";
			}
		}

		GetPhysics()->SetContents( spawnArgs.GetBool( "nonsolid" ) ? 0 : CONTENTS_SOLID );	// HAND: tested in place

		// make sure the collision model gets cached
		idClipModel::CheckModel( brokenModel );
	}

	// RB: link func_static modelTarget
	//modelTarget = NULL;
	const char* target = spawnArgs.GetString( "modelTarget" );	// HAND: a local
	if( target != NULL && target[0] != '\0' )
	{
		PostEventMS( &EV_Light_UpdateModelTarget, 0 );
	}
	// RB end

	PostEventMS( &EV_PostSpawn, 0 );

	UpdateVisuals();
}

/*
================
idLight::SetLightLevel
================
*/
void idLight::SetLightLevel()
{
	idVec3	color;
	float	intensity;

	intensity = ( float )currentLevel / ( float )levels;
	color = baseColor * intensity;
	renderLight.shaderParms[ SHADERPARM_RED ]	= color[ 0 ];
	renderLight.shaderParms[ SHADERPARM_GREEN ]	= color[ 1 ];
	renderLight.shaderParms[ SHADERPARM_BLUE ]	= color[ 2 ];

	// D62: On, Off, levels and fades change the colour emit_effect multiplies
	effectBaseColor = color;

	if( modelTarget )
	{
		renderEntity_t* rent = modelTarget->GetRenderEntity();

		rent->shaderParms[ SHADERPARM_RED ]	= color[ 0 ];
		rent->shaderParms[ SHADERPARM_GREEN ] = color[ 1 ];
		rent->shaderParms[ SHADERPARM_BLUE ]	= color[ 2 ];
	}
	else
	{
		renderEntity.shaderParms[ SHADERPARM_RED ]	= color[ 0 ];
		renderEntity.shaderParms[ SHADERPARM_GREEN ] = color[ 1 ];
		renderEntity.shaderParms[ SHADERPARM_BLUE ]	= color[ 2 ];
	}

	PresentLightDefChange();
	PresentModelDefChange();
}

/*
================
idLight::GetColor
================
*/
void idLight::GetColor( idVec3& out ) const
{
	out[ 0 ] = renderLight.shaderParms[ SHADERPARM_RED ];
	out[ 1 ] = renderLight.shaderParms[ SHADERPARM_GREEN ];
	out[ 2 ] = renderLight.shaderParms[ SHADERPARM_BLUE ];
}

/*
================
idLight::GetColor
================
*/
void idLight::GetColor( idVec4& out ) const
{
	out[ 0 ] = renderLight.shaderParms[ SHADERPARM_RED ];
	out[ 1 ] = renderLight.shaderParms[ SHADERPARM_GREEN ];
	out[ 2 ] = renderLight.shaderParms[ SHADERPARM_BLUE ];
	out[ 3 ] = renderLight.shaderParms[ SHADERPARM_ALPHA ];
}

/*
================
idLight::SetColor
================
*/
void idLight::SetColor( float red, float green, float blue )
{
	baseColor.Set( red, green, blue );
	SetLightLevel();
}

/*
================
idLight::SetColor
================
*/
void idLight::SetColor( const idVec4& color )
{
	baseColor = color.ToVec3();
	renderLight.shaderParms[ SHADERPARM_ALPHA ]		= color[ 3 ];
	renderEntity.shaderParms[ SHADERPARM_ALPHA ]	= color[ 3 ];
	SetLightLevel();
}

/*
================
idLight::SetColor
================
*/
void idLight::SetColor( const idVec3& color )
{
	baseColor = color;
	SetLightLevel();
}

/*
================
idLight::SetShader
================
*/
void idLight::SetShader( const char* shadername )
{
	// ---- TRACK J ( WP-J26 ): at emit_texture 1 and 2 the material is the light's own, so a swap works as on a texture light
	// ( setShader, mat_demonic, mtr_broken ). A fog, blend or ambient material is refused, warned, and the light keeps its own,
	// since the light's mode cannot follow a swap ( a save holds both ); a name that does not resolve takes the parse's default ( at 2
	// the light kind's, as R_DeriveLightData's: Carbon's review 4 )
	if( EM_TakesLightTexture( renderLight.emitter ) )
	{
		const idMaterial* material = declManager->FindMaterial( shadername, false );
		if( EM_TextureMaterialRefused( material ) )
		{
			gameLocal.Warning( "light '%s': setShader( \"%s\" ) refused: a fog, blend or ambient material on an emitter at emit_texture %d",
							   name.c_str(), shadername != NULL ? shadername : "", renderLight.emitter.textureMode );
			return;
		}
		if( material == NULL && renderLight.emitter.textureMode == EMT_COLOR )
		{
			material = declManager->FindMaterial( "lights/defaultPointLight", false );
		}
		else if( material == NULL )
		{
			material = declManager->FindMaterial( renderLight.pointLight ? "lights/defaultPointLight" : "lights/defaultProjectedLight" );
		}
		renderLight.shader = material;
		PresentLightDefChange();
		return;
	}
	// ---- END TRACK J ----

	//puncho start - an emitter keeps lights/defaultPointLight: the renderer relies on its one colour
	// stage, and a texture is never sampled
	if( renderLight.emitter.enabled )
	{
		// a script that darkens lights by swapping materials stops working on a converted light; say
		// so once a session under developer, for the first light it happens to, so a busy script does not
		// flood the console
		static bool warnedEmitterSetShader = false;
		if( !warnedEmitterSetShader && developer.GetBool() )
		{
			warnedEmitterSetShader = true;
			gameLocal.DWarning( "light '%s': setShader( \"%s\" ) does nothing on an emitter, whose material is fixed (further cases not reported)",
								name.c_str(), shadername != NULL ? shadername : "" );
		}
		return;
	}
	//puncho end

	// allow this to be NULL
	renderLight.shader = declManager->FindMaterial( shadername, false );
	PresentLightDefChange();
}

/*
================
idLight::SetLightParm
================
*/
void idLight::SetLightParm( int parmnum, float value )
{
	if( ( parmnum < 0 ) || ( parmnum >= MAX_ENTITY_SHADER_PARMS ) )
	{
		gameLocal.Error( "shader parm index (%d) out of range", parmnum );
		return;
	}

	renderLight.shaderParms[ parmnum ] = value;
	PresentLightDefChange();
}

/*
================
idLight::SetLightParms
================
*/
void idLight::SetLightParms( float parm0, float parm1, float parm2, float parm3 )
{
	renderLight.shaderParms[ SHADERPARM_RED ]		= parm0;
	renderLight.shaderParms[ SHADERPARM_GREEN ]		= parm1;
	renderLight.shaderParms[ SHADERPARM_BLUE ]		= parm2;
	renderLight.shaderParms[ SHADERPARM_ALPHA ]		= parm3;

	if( modelTarget )
	{
		renderEntity_t* rent = modelTarget->GetRenderEntity();

		rent->shaderParms[ SHADERPARM_RED ]		= parm0;
		rent->shaderParms[ SHADERPARM_GREEN ]	= parm1;
		rent->shaderParms[ SHADERPARM_BLUE ]	= parm2;
		rent->shaderParms[ SHADERPARM_ALPHA ]	= parm3;
	}
	else
	{
		renderEntity.shaderParms[ SHADERPARM_RED ]		= parm0;
		renderEntity.shaderParms[ SHADERPARM_GREEN ]	= parm1;
		renderEntity.shaderParms[ SHADERPARM_BLUE ]		= parm2;
		renderEntity.shaderParms[ SHADERPARM_ALPHA ]	= parm3;
	}
	PresentLightDefChange();
	PresentModelDefChange();
}

/*
================
idLight::SetRadiusXYZ
================
*/
void idLight::SetRadiusXYZ( float x, float y, float z )
{
	renderLight.lightRadius[0] = x;
	renderLight.lightRadius[1] = y;
	renderLight.lightRadius[2] = z;
	PresentLightDefChange();
}

/*
================
idLight::SetRadius
================
*/
void idLight::SetRadius( float radius )
{
	renderLight.lightRadius[0] = renderLight.lightRadius[1] = renderLight.lightRadius[2] = radius;
	PresentLightDefChange();
}

/*
================
idLight::On
================
*/
void idLight::On()
{
	//puncho start - a broken emitter stays off: this covers the "On" event, Show, the trigger toggle, an
	// actor's light and a client's snapshot
	if( EmitterIsBroken() )
	{
		return;
	}
	//puncho end

	currentLevel = levels;

	// offset the start time of the shader to sync it to the game time
	renderLight.shaderParms[ SHADERPARM_TIMEOFFSET ] = -MS2SEC( gameLocal.time );
	if( ( soundWasPlaying || refSound.waitfortrigger ) && refSound.shader )
	{
		StartSoundShader( refSound.shader, SND_CHANNEL_ANY, 0, false, NULL );
		soundWasPlaying = false;
	}
	SetLightLevel();
	BecomeActive( TH_UPDATEVISUALS );
}

/*
================
idLight::Off
================
*/
void idLight::Off()
{
	currentLevel = 0;

	// kill any sound it was making
	if( refSound.referenceSound && refSound.referenceSound->CurrentlyPlaying() )
	{
		StopSound( SND_CHANNEL_ANY, false );
		soundWasPlaying = true;
	}
	SetLightLevel();
	BecomeActive( TH_UPDATEVISUALS );
}

/*
================
idLight::Fade
================
*/
void idLight::Fade( const idVec4& to, float fadeTime )
{
	GetColor( fadeFrom );
	fadeTo = to;
	fadeStart = gameLocal.time;
	fadeEnd = gameLocal.time + SEC2MS( fadeTime );
	BecomeActive( TH_THINK );
}

/*
================
idLight::FadeOut
================
*/
void idLight::FadeOut( float time )
{
	Fade( colorBlack, time );
}

/*
================
idLight::FadeIn
================
*/
void idLight::FadeIn( float time )
{
	idVec3 color;
	idVec4 color4;

	//puncho start - a broken emitter stays off: fadeInLight and target_lightfadein would raise its level
	if( EmitterIsBroken() )
	{
		return;
	}
	//puncho end

	currentLevel = levels;
	spawnArgs.GetVector( "_color", "1 1 1", color );
	color4.Set( color.x, color.y, color.z, 1.0f );
	Fade( color4, time );
}

/*
================
idLight::Killed
================
*/
void idLight::Killed( idEntity* inflictor, idEntity* attacker, int damage, const idVec3& dir, int location )
{
	BecomeBroken( attacker );
}

/*
================
idLight::BecomeBroken
================
*/
void idLight::BecomeBroken( idEntity* activator )
{
	const char* damageDefName;

	fl.takedamage = false;

	if( brokenModel.Length() )
	{
		SetModel( brokenModel );

		if( !spawnArgs.GetBool( "nonsolid" ) )
		{
			GetPhysics()->SetClipModel( new( TAG_PHYSICS_CLIP_ENTITY ) idClipModel( brokenModel.c_str() ), 1.0f );
			GetPhysics()->SetContents( CONTENTS_SOLID );
		}
	}
	else if( spawnArgs.GetBool( "hideModelOnBreak" ) )
	{
		SetModel( "" );
		GetPhysics()->SetContents( 0 );
	}

	if( common->IsServer() )
	{
		ServerSendEvent( EVENT_BECOMEBROKEN, NULL, true );

		if( spawnArgs.GetString( "def_damage", "", &damageDefName ) )
		{
			idVec3 origin = renderEntity.origin + renderEntity.bounds.GetCenter() * renderEntity.axis;
			gameLocal.RadiusDamage( origin, activator, activator, this, this, damageDefName );
		}
	}

	ActivateTargets( activator );

	// offset the start time of the shader to sync it to the game time
	renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] = -MS2SEC( gameLocal.time );
	renderLight.shaderParms[ SHADERPARM_TIMEOFFSET ] = -MS2SEC( gameLocal.time );

	// set the state parm
	renderEntity.shaderParms[ SHADERPARM_MODE ] = 1;
	renderLight.shaderParms[ SHADERPARM_MODE ] = 1;

	// if the light has a sound, either start the alternate (broken) sound, or stop the sound
	const char* parm = spawnArgs.GetString( "snd_broken" );
	if( refSound.shader || ( parm != NULL && *parm != '\0' ) )
	{
		StopSound( SND_CHANNEL_ANY, false );
		const idSoundShader* alternate = refSound.shader ? refSound.shader->GetAltSound() : declManager->FindSound( parm );
		if( alternate )
		{
			// a light that never made a sound ( no s_shader, or one still waiting for its trigger ) has no emitter yet
			if( refSound.referenceSound == NULL )
			{
				refSound.referenceSound = gameSoundWorld->AllocSoundEmitter();
				renderEntity.referenceSound = refSound.referenceSound;
				UpdateSound();
			}
			// start it with no diversity, so the leadin break sound plays
			refSound.referenceSound->StartSound( alternate, SND_CHANNEL_ANY, 0.0, 0 );
		}
	}

	//puncho start - an emitter ignores mtr_broken, so it goes dark by being switched off, for good ( G0
	// section 4 ): the flag stops every path that would relight it. Not Off(): Off() stops whatever sound
	// is playing, which here is the broken sound started just above. TRACK J ( WP-J26 ): at emit_texture 1 and 2 the light breaks as a
	// texture light does: SHADERPARM_MODE 1 above picks its material's broken stage, and mtr_broken swaps the material
	if( renderLight.emitter.enabled && !EM_TakesLightTexture( renderLight.emitter ) )
	{
		emitterBroken = true;
		currentLevel = 0;
		SetLightLevel();
	}
	else
	{
		parm = spawnArgs.GetString( "mtr_broken" );
		if( parm != NULL && *parm != '\0' )
		{
			SetShader( parm );
		}
	}
	//puncho end

	UpdateVisuals();
}

/*
================
idLight::PresentLightDefChange
================
*/
void idLight::PresentLightDefChange()
{
	//puncho start - every change of the render light passes here, so a broken emitter is held dark here
	// against the paths that write its colour without its level: setLightParm, setLightParms, an editor's
	// re-parse of _color. On and FadeIn return before they raise the level; SetColor and the fades scale
	// by the level, which stays 0
	if( EmitterIsBroken() )
	{
		renderLight.shaderParms[ SHADERPARM_RED ]	= 0.0f;
		renderLight.shaderParms[ SHADERPARM_GREEN ]	= 0.0f;
		renderLight.shaderParms[ SHADERPARM_BLUE ]	= 0.0f;
	}
	//puncho end

	// let the renderer apply it to the world
	if( ( lightDefHandle != -1 ) )
	{
		gameRenderWorld->UpdateLightDef( lightDefHandle, &renderLight );
	}
	else
	{
		lightDefHandle = gameRenderWorld->AddLightDef( &renderLight );
	}
}

/*
================
idLight::PresentModelDefChange
================
*/
void idLight::PresentModelDefChange()
{
	if( modelTarget )
	{
		modelTarget->BecomeActive( TH_UPDATEVISUALS );
		modelTarget->Present();

		return;
	}

	if( !renderEntity.hModel || IsHidden() )
	{
		return;
	}

	// add to refresh list
	if( modelDefHandle == -1 )
	{
		modelDefHandle = gameRenderWorld->AddEntityDef( &renderEntity );
	}
	else
	{
		gameRenderWorld->UpdateEntityDef( modelDefHandle, &renderEntity );
	}
}

/*
================
idLight::Present
================
*/
void idLight::Present()
{
	// don't present to the renderer if the entity hasn't changed
	if( !( GetThinkFlags() & TH_UPDATEVISUALS ) )
	{
		return;
	}

	// add the model
	idEntity::Present();

	// current transformation
	renderLight.axis	= localLightAxis * GetPhysics()->GetAxis();
	renderLight.origin  = GetPhysics()->GetOrigin() + GetPhysics()->GetAxis() * localLightOrigin;

	// reference the sound for shader synced effects
	if( lightParent )
	{
		renderLight.referenceSound = lightParent->GetSoundEmitter();

		if( modelTarget )
		{
			renderEntity_t* rent = modelTarget->GetRenderEntity();
			rent->referenceSound = lightParent->GetSoundEmitter();
		}
		else
		{
			renderEntity.referenceSound = lightParent->GetSoundEmitter();
		}
	}
	else
	{
		renderLight.referenceSound = refSound.referenceSound;

		if( modelTarget )
		{
			renderEntity_t* rent = modelTarget->GetRenderEntity();
			rent->referenceSound = refSound.referenceSound;
		}
		else
		{
			renderEntity.referenceSound = refSound.referenceSound;
		}
	}

	// update the renderLight and renderEntity to render the light and flare
	PresentLightDefChange();
	PresentModelDefChange();
}

/*
================
idLight::Think
================
*/
void idLight::Think()
{
	idVec4 color;

	if( GetThinkFlags() & TH_THINK )
	{
		if( fadeEnd > 0 )
		{
			if( gameLocal.time < fadeEnd )
			{
				color.Lerp( fadeFrom, fadeTo, ( float )( gameLocal.time - fadeStart ) / ( float )( fadeEnd - fadeStart ) );
			}
			else
			{
				color = fadeTo;
				fadeEnd = 0;
				BecomeInactive( TH_THINK );
			}
			SetColor( color );
		}
	}

	RunPhysics();
	Present();
}

/*
================
idLight::SharedThink
================
*/
// jmarshall
void idLight::SharedThink()
{
	float lightval;
	int stringlength;
	float offset;
	int offsetwhole;
	int otime;
	int lastch, nextch;

	//puncho start - D62: emit_effect plays a style or a waveform as a brightness multiplier on the light's
	// colour, never on its radius
	const bool emitterEffect = ( renderLight.emitter.enabled && renderLight.emitter.effect != EME_NONE );
	if( emitterEffect )
	{
		const float brightness = EM_EffectMultiplier( renderLight.emitter, gameLocal.time, lightStyleFrameTime );
		renderLight.shaderParms[ SHADERPARM_RED ]	= effectBaseColor.x * brightness;
		renderLight.shaderParms[ SHADERPARM_GREEN ]	= effectBaseColor.y * brightness;
		renderLight.shaderParms[ SHADERPARM_BLUE ]	= effectBaseColor.z * brightness;
	}

	// "style" animates light_radius, which on an emitter is its range. TRACK J ( WP-J26 ): at emit_texture 2 the radius is a texture
	// light's, and the style plays as on one
	const bool radiusStyled = ( !EM_ShadesAsEmitter( renderLight.emitter ) && lightStyle >= 0 && lightStyle < light_styles.Num() );
	//puncho end

	// no radius style (or an index past the table): a light with an effect still keeps thinking and is
	// presented, as the radius style does below
	if( !radiusStyled )
	{
		if( emitterEffect )
		{
			if( !common->IsClient() )
			{
				BecomeActive( TH_THINK );
			}

			PresentLightDefChange();
		}
		return;
	}

	idStr dl_stylestring = light_styles[lightStyle];

	otime = gameLocal.time - lightStyleState.dl_time;
	stringlength = dl_stylestring.Length();

	// it's been a long time since you were updated, lets assume a reset
	if( otime > 2 * lightStyleFrameTime )
	{
		otime = 0;
		lightStyleState.dl_frame = lightStyleState.dl_oldframe = 0;
		lightStyleState.dl_backlerp = 0;
	}

	lightStyleState.dl_time = gameLocal.time;

	offset = ( ( float )otime ) / lightStyleFrameTime;
	offsetwhole = ( int )offset;

	lightStyleState.dl_backlerp += offset;


	if( lightStyleState.dl_backlerp > 1 )                      // we're moving on to the next frame
	{
		lightStyleState.dl_oldframe = lightStyleState.dl_oldframe + ( int )lightStyleState.dl_backlerp;
		lightStyleState.dl_frame = lightStyleState.dl_oldframe + 1;
		if( lightStyleState.dl_oldframe >= stringlength )
		{
			lightStyleState.dl_oldframe = ( lightStyleState.dl_oldframe ) % stringlength;
			//if (cent->dl_oldframe < 3 && cent->dl_sound) { // < 3 so if an alarm comes back into the pvs it will only start a sound if it's going to be closely synced with the light, otherwise wait till the next cycle
			//	engine->S_StartSound(NULL, cent->currentState.number, CHAN_AUTO, cgs.gameSounds[cent->dl_sound]);
			//}
		}

		if( lightStyleState.dl_frame >= stringlength )
		{
			lightStyleState.dl_frame = ( lightStyleState.dl_frame ) % stringlength;
		}

		lightStyleState.dl_backlerp = lightStyleState.dl_backlerp - ( int )lightStyleState.dl_backlerp;
	}


	lastch = dl_stylestring[lightStyleState.dl_oldframe] - 'a';
	nextch = dl_stylestring[lightStyleState.dl_frame] - 'a';

	lightval = ( lastch * ( 1.0 - lightStyleState.dl_backlerp ) ) + ( nextch * lightStyleState.dl_backlerp );

	// ydnar: dlight values go from 0-1.5ish
#if 0
	lightval = ( lightval * ( 1000.0f / 24.0f ) ) - 200.0f; // they want 'm' as the "middle" value as 300
	lightval = max( 0.0f, lightval );
	lightval = min( 1000.0f, lightval );
#else
	lightval *= 0.071429f;
	lightval = Max( 0.0f, lightval );
	lightval = Min( 20.0f, lightval );
#endif

	renderLight.lightRadius.x = lightval * lightStyleBase.x;
	renderLight.lightRadius.y = lightval * lightStyleBase.y;
	renderLight.lightRadius.z = lightval * lightStyleBase.z;


	if( !common->IsClient() )
	{
		BecomeActive( TH_THINK );
	}

	PresentLightDefChange();
}
// jmarshall end

/*
================
idLight::ClientThink
================
*/
void idLight::ClientThink( const int curTime, const float fraction, const bool predict )
{
	InterpolatePhysics( fraction );

	if( baseColor != nextBaseColor )
	{
		baseColor = Lerp( previousBaseColor, nextBaseColor, fraction );
		SetColor( baseColor );
		BecomeActive( TH_UPDATEVISUALS );
	}

	Present();
}

/*
================
idLight::GetPhysicsToSoundTransform
================
*/
bool idLight::GetPhysicsToSoundTransform( idVec3& origin, idMat3& axis )
{
	origin = localLightOrigin + localLightAxis * renderLight.lightCenter;
	axis = localLightAxis * GetPhysics()->GetAxis();
	return true;
}

// RB
idVec3 idLight::GetEditOrigin() const
{
	return ( GetPhysics()->GetOrigin() + GetPhysics()->GetAxis() * localLightOrigin );
}

/*
================
idLight::FreeLightDef
================
*/
void idLight::FreeLightDef()
{
	if( lightDefHandle != -1 )
	{
		gameRenderWorld->FreeLightDef( lightDefHandle );
		lightDefHandle = -1;
	}
}

/*
================
idLight::SaveState
================
*/
void idLight::SaveState( idDict* args )
{
	int i, c = spawnArgs.GetNumKeyVals();
	for( i = 0; i < c; i++ )
	{
		const idKeyValue* pv = spawnArgs.GetKeyVal( i );
		if( pv->GetKey().Find( "editor_", false ) >= 0 || pv->GetKey().Find( "parse_", false ) >= 0 )
		{
			continue;
		}
		args->Set( pv->GetKey(), pv->GetValue() );
	}
}

/*
===============
idLight::ShowEditingDialog
===============
*/
void idLight::ShowEditingDialog()
{
	if( g_editEntityMode.GetInteger() == 1 )
	{
		common->InitTool( EDITOR_LIGHT, &spawnArgs , this );
	}
	else
	{
		common->InitTool( EDITOR_SOUND, &spawnArgs, this );
	}
}

/*
================
idLight::Event_SetShader
================
*/
void idLight::Event_SetShader( const char* shadername )
{
	SetShader( shadername );
}

/*
================
idLight::Event_GetLightParm
================
*/
void idLight::Event_GetLightParm( int parmnum )
{
	if( ( parmnum < 0 ) || ( parmnum >= MAX_ENTITY_SHADER_PARMS ) )
	{
		gameLocal.Error( "shader parm index (%d) out of range", parmnum );
		return;
	}

	idThread::ReturnFloat( renderLight.shaderParms[ parmnum ] );
}

/*
================
idLight::Event_SetLightParm
================
*/
void idLight::Event_SetLightParm( int parmnum, float value )
{
	SetLightParm( parmnum, value );
}

/*
================
idLight::Event_SetLightParms
================
*/
void idLight::Event_SetLightParms( float parm0, float parm1, float parm2, float parm3 )
{
	SetLightParms( parm0, parm1, parm2, parm3 );
}

/*
================
idLight::Event_SetRadiusXYZ
================
*/
void idLight::Event_SetRadiusXYZ( float x, float y, float z )
{
	SetRadiusXYZ( x, y, z );
}

/*
================
idLight::Event_SetRadius
================
*/
void idLight::Event_SetRadius( float radius )
{
	SetRadius( radius );
}

/*
================
idLight::Event_Hide
================
*/
void idLight::Event_Hide()
{
	if( modelTarget )
	{
		modelTarget->Hide();
	}
	else
	{
		Hide();
	}
	PresentModelDefChange();
	Off();
}

/*
================
idLight::Event_Show
================
*/
void idLight::Event_Show()
{
	if( modelTarget )
	{
		modelTarget->Show();
	}
	else
	{
		Show();
	}
	PresentModelDefChange();
	On();
}

/*
================
idLight::Event_On
================
*/
void idLight::Event_On()
{
	On();
}

/*
================
idLight::Event_Off
================
*/
void idLight::Event_Off()
{
	Off();
}

/*
================
idLight::Event_ToggleOnOff
================
*/
void idLight::Event_ToggleOnOff( idEntity* activator )
{
	triggercount++;
	if( triggercount < count )
	{
		return;
	}

	// reset trigger count
	triggercount = 0;

	if( breakOnTrigger )
	{
		BecomeBroken( activator );
		breakOnTrigger = false;
		return;
	}

	if( !currentLevel )
	{
		On();
	}
	else
	{
		currentLevel--;
		if( !currentLevel )
		{
			Off();
		}
		else
		{
			SetLightLevel();
		}
	}
}

/*
================
idLight::Event_SetSoundHandles

  set the same sound def handle on all targeted lights
================
*/
void idLight::Event_SetSoundHandles()
{
	int i;
	idEntity* targetEnt;

	if( !refSound.referenceSound )
	{
		return;
	}

	for( i = 0; i < targets.Num(); i++ )
	{
		targetEnt = targets[ i ].GetEntity();
		if( targetEnt != NULL && targetEnt->IsType( idLight::Type ) )
		{
			idLight*	light = static_cast<idLight*>( targetEnt );
			light->lightParent = this;

			// explicitly delete any sounds on the entity
			light->FreeSoundEmitter( true );

			// manually set the refSound to this light's refSound
			light->renderEntity.referenceSound = renderEntity.referenceSound;

			// update the renderEntity to the renderer
			light->UpdateVisuals();
		}
	}
}

/*
================
idLight::Event_FadeOut
================
*/
void idLight::Event_FadeOut( float time )
{
	FadeOut( time );
}

/*
================
idLight::Event_FadeIn
================
*/
void idLight::Event_FadeIn( float time )
{
	FadeIn( time );
}

/*
================
idLight::ClientPredictionThink
================
*/
void idLight::ClientPredictionThink()
{
	Think();
}

/*
================
idLight::WriteToSnapshot
================
*/
void idLight::WriteToSnapshot( idBitMsg& msg ) const
{
	GetPhysics()->WriteToSnapshot( msg );
	WriteBindToSnapshot( msg );

	msg.WriteByte( currentLevel );
	msg.WriteLong( PackColor( baseColor ) );
	// msg.WriteBits( lightParent.GetEntityNum(), GENTITYNUM_BITS );

	/*	// only helps prediction
		msg.WriteLong( PackColor( fadeFrom ) );
		msg.WriteLong( PackColor( fadeTo ) );
		msg.WriteLong( fadeStart );
		msg.WriteLong( fadeEnd );
	*/

	// FIXME: send renderLight.shader
	msg.WriteFloat( renderLight.lightRadius[0], 5, 10 );
	msg.WriteFloat( renderLight.lightRadius[1], 5, 10 );
	msg.WriteFloat( renderLight.lightRadius[2], 5, 10 );

	msg.WriteLong( PackColor( idVec4( renderLight.shaderParms[SHADERPARM_RED],
									  renderLight.shaderParms[SHADERPARM_GREEN],
									  renderLight.shaderParms[SHADERPARM_BLUE],
									  renderLight.shaderParms[SHADERPARM_ALPHA] ) ) );

	msg.WriteFloat( renderLight.shaderParms[SHADERPARM_TIMESCALE], 5, 10 );
	msg.WriteLong( renderLight.shaderParms[SHADERPARM_TIMEOFFSET] );
	//msg.WriteByte( renderLight.shaderParms[SHADERPARM_DIVERSITY] );
	msg.WriteShort( renderLight.shaderParms[SHADERPARM_MODE] );

	WriteColorToSnapshot( msg );
}

/*
================
idLight::ReadFromSnapshot
================
*/
void idLight::ReadFromSnapshot( const idBitMsg& msg )
{
	idVec4	shaderColor;
	int		oldCurrentLevel = currentLevel;
	idVec3	oldBaseColor = baseColor;

	previousBaseColor = nextBaseColor;

	GetPhysics()->ReadFromSnapshot( msg );
	ReadBindFromSnapshot( msg );

	currentLevel = msg.ReadByte();
	if( currentLevel != oldCurrentLevel )
	{
		// need to call On/Off for flickering lights to start/stop the sound
		// while doing it this way rather than through events, the flickering is out of sync between clients
		// but at least there is no question about saving the event and having them happening globally in the world
		if( currentLevel )
		{
			On();
		}
		else
		{
			Off();
		}
	}

	UnpackColor( msg.ReadLong(), nextBaseColor );

	// lightParentEntityNum = msg.ReadBits( GENTITYNUM_BITS );

	/*	// only helps prediction
		UnpackColor( msg.ReadLong(), fadeFrom );
		UnpackColor( msg.ReadLong(), fadeTo );
		fadeStart = msg.ReadLong();
		fadeEnd = msg.ReadLong();
	*/

	// FIXME: read renderLight.shader
	renderLight.lightRadius[0] = msg.ReadFloat( 5, 10 );
	renderLight.lightRadius[1] = msg.ReadFloat( 5, 10 );
	renderLight.lightRadius[2] = msg.ReadFloat( 5, 10 );

	UnpackColor( msg.ReadLong(), shaderColor );
	renderLight.shaderParms[SHADERPARM_RED] = shaderColor[0];
	renderLight.shaderParms[SHADERPARM_GREEN] = shaderColor[1];
	renderLight.shaderParms[SHADERPARM_BLUE] = shaderColor[2];
	renderLight.shaderParms[SHADERPARM_ALPHA] = shaderColor[3];

	renderLight.shaderParms[SHADERPARM_TIMESCALE] = msg.ReadFloat( 5, 10 );
	renderLight.shaderParms[SHADERPARM_TIMEOFFSET] = msg.ReadLong();
	//renderLight.shaderParms[SHADERPARM_DIVERSITY] = msg.ReadFloat();
	renderLight.shaderParms[SHADERPARM_MODE] = msg.ReadShort();

	ReadColorFromSnapshot( msg );

	if( msg.HasChanged() )
	{
		if( ( currentLevel != oldCurrentLevel ) || ( previousBaseColor != nextBaseColor ) )
		{
			SetLightLevel();
		}
		else
		{
			PresentLightDefChange();
			PresentModelDefChange();
		}
	}
}

/*
================
idLight::ClientReceiveEvent
================
*/
bool idLight::ClientReceiveEvent( int event, int time, const idBitMsg& msg )
{
	switch( event )
	{
		case EVENT_BECOMEBROKEN:
		{
			BecomeBroken( NULL );
			return true;
		}
		default:
		{
			return idEntity::ClientReceiveEvent( event, time, msg );
		}
	}
}

/*
================
RB idLight::Event_UpdateModelTarget

connects this light to its original and separate brush/patch model

WP-J27: the fixture is the light's visual model, so it takes the light's glow switch ( emit_glow ) and its bloom style as the
light's own "model" does; a func_static has no keys of its own for either. This event makes the link at spawn, after a live
edit of the light's keys and after a restore, each time once every entity exists ( and, at a restore, once the fixture's own
Restore has read its render entity )
================
*/
void idLight::Event_UpdateModelTarget()
{
	const char* target = spawnArgs.GetString( "modelTarget" );

	idEntity* ent = gameLocal.FindEntity( target );
	if( ent != NULL && ent->IsType( idStaticEntity::Type ) )		// WP-J27: a name that finds no entity links nothing
	{
		modelTarget = static_cast<idStaticEntity*>( ent );

		//ent->UpdateVisuals();

		SetFixtureBloom( modelTarget.GetEntity(), renderLight.noGlow, renderEntity.bloomStyle );		// WP-J27
	}
}

/*
================
idLight::Event_SetName

TRACK J ( WP-J29, Carbon's review of the fixes 3 ): a script's rename gives the light its light-set identity from the new
name, as a load of a save would ( RestoreRenderLight ), so a new light given the old name later does not share an identity
with this one. Its key stays: a key reads the map's name ( the spawn arguments' ), so the light is found in its set by its
place with its own key, and the load's warning does not take a map script's rename for an edit after the bake
================
*/
void idLight::Event_SetName( const char* newname )
{
	SetName( newname );
	renderLight.bounceId = LightBounceId( name.c_str() );
	if( lightDefHandle != -1 )
	{
		PresentLightDefChange();		// a hidden light ( no light def ) takes them when it is shown
	}
}
