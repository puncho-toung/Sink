/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015-2023 Robert Beckebans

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

#if !defined( DMAP )

#include "DeclManager_local.h"
#include "../renderer/CmdlineProgressbar.h"
#include "../d3xp/anim/Anim.h"

// RB begin
void idDeclManagerLocal::ExportEntityDefsToBlender_f( const idCmdArgs& args )
{
	idStr jsonStringsFileName = "_bl/entities.json";
	idFileLocal file( fileSystem->OpenFileWrite( jsonStringsFileName, "fs_basepath" ) );

	if( file == NULL )
	{
		idLib::Printf( "Failed to entity declarations data to JSON.\n" );
	}

	int totalEntitiesCount = 0;
	int totalModelsCount = 0;

	// avoid media cache
	com_editors |= EDITOR_EXPORTDEFS;

	file->Printf( "{\n\t\"entities\": {" );

	int count = declManagerLocal.linearLists[ DECL_ENTITYDEF ].Num();
	for( int i = 0; i < count; i++ )
	{
		const idDeclEntityDef* decl = static_cast< const idDeclEntityDef* >( declManagerLocal.FindType( DECL_ENTITYDEF, declManagerLocal.linearLists[ DECL_ENTITYDEF ][ i ]->GetName(), false ) );

		totalEntitiesCount++;

		file->Printf( "\n\t\t\"%s\": {\n", decl->GetName() );
		decl->dict.WriteJSON( file, "\t\t" );

		if( i == ( count - 1 ) )
		{
			file->Printf( "\t\t}\n" );
		}
		else
		{
			file->Printf( "\t\t},\n" );
		}
	}

	file->Printf( "\t}\n" );
	file->Printf( "}\n" );

	file->Flush();

	com_editors &= ~EDITOR_EXPORTDEFS;

	idLib::Printf( "\nData written to %s\n", jsonStringsFileName.c_str() );
	idLib::Printf( "----------------------------\n" );
	idLib::Printf( "Wrote %d Entities.\n", totalEntitiesCount );
	idLib::Printf( "Wrote %d Models.\n", totalModelsCount );
}

void idDeclManagerLocal::ExportMaterialsToBlender_f( const idCmdArgs& args )
{
	idStr jsonStringsFileName = "_bl/materials.json";
	idFileLocal file( fileSystem->OpenFileWrite( jsonStringsFileName, "fs_basepath" ) );

	if( file == NULL )
	{
		idLib::Printf( "Failed to entity declarations data to JSON.\n" );
	}

	int totalMaterialsCount = 0;

	// avoid media cache
	com_editors |= EDITOR_EXPORTDEFS;

	file->Printf( "{\n\t\"materials\": {" );

	int count = declManagerLocal.linearLists[ DECL_MATERIAL ].Num();

	CommandlineProgressBar progressBar( count, renderSystem->GetWidth(), renderSystem->GetHeight() );
	progressBar.Start();

	for( int i = 0; i < count; i++ )
	{
		const idMaterial* material = static_cast< const idMaterial* >( declManagerLocal.FindType( DECL_MATERIAL, declManagerLocal.linearLists[ DECL_MATERIAL ][ i ]->GetName(), false ) );

#if 0
		const char* matName = material->GetName();
		if( idStr::FindText( matName, "textures/base_floor/ghotile3", false ) != -1 )
		{
			totalMaterialsCount++;
		}
#endif

		material->ExportJSON( file, i == ( count - 1 ) );

		totalMaterialsCount++;
		progressBar.Increment( true );
	}

	file->Printf( "\t}\n" );
	file->Printf( "}\n" );

	file->Flush();

	com_editors &= ~EDITOR_EXPORTDEFS;

	idLib::Printf( "\nData written to %s\n", jsonStringsFileName.c_str() );
	idLib::Printf( "----------------------------\n" );
	idLib::Printf( "Wrote %d Materials.\n", totalMaterialsCount );
}

class idSort_CompareEntityDefEntity : public idSort_Quick< const idDeclEntityDef*, idSort_CompareEntityDefEntity >
{
public:
	int Compare( const idDeclEntityDef* const& a, const idDeclEntityDef* const& b ) const
	{
		return idStr::Icmp( a->GetName(), b->GetName() );
	}
};

enum EVAR_TYPES
{
	EVAR_STRING,
	EVAR_INT,
	EVAR_FLOAT,
	EVAR_BOOL,
	EVAR_COLOR,
	EVAR_MATERIAL,
	EVAR_MODEL,
	EVAR_GUI,
	EVAR_SOUND
};

struct evarPrefix_t
{
	int type;
	const char* prefix;
};

static const evarPrefix_t EvarPrefixes[] =
{
	{ EVAR_STRING,  "editor_var " },
	{ EVAR_INT,		"editor_int " },
	{ EVAR_FLOAT,	"editor_float " },
	{ EVAR_BOOL,	"editor_bool " },
	{ EVAR_COLOR,	"editor_color " },
	{ EVAR_MATERIAL, "editor_material " },	// the light's texture and mat_demonic
	{ EVAR_MATERIAL, "editor_mat " },
	{ EVAR_MODEL,	"editor_model " },
	{ EVAR_GUI,		"editor_gui " },
	{ EVAR_SOUND,	"editor_snd "}
};

static const int NumEvarPrefixes = sizeof( EvarPrefixes ) / sizeof( evarPrefix_t );

struct LocalEvar_t
{
	int	type;
	idStr fullname;
	idStr name;
	idStr desc;
};

// Doom 3 links entities through "name" and "target", "target1" .. "targetN", but TrenchBroom only
// draws links between keys typed target_source and target_destination
static const char* const FGD_NAME_DESC		= "Entity name; other entities target this";
static const char* const FGD_TARGET_DESC	= "Entity to trigger; target1..targetN also link";
static const char* const FGD_LINK_DESC		= "Name of another entity";

// keys besides target and targetN whose value is the name of another entity
static const char* const FGD_LINK_KEYS[] =
{
	"cameraTarget",
	"guiTarget",
	"modelTarget",
	"triggerOpened",
	"triggerClosed",
	"triggerBlocked",
	"buddy",
	"camShot",
	"switchToView",
	"bind",
	"sealed_by"		//puncho - P2.4b review: the func_door that keeps a map graph doorway shut
};

static const int FGD_NUM_LINK_KEYS = sizeof( FGD_LINK_KEYS ) / sizeof( FGD_LINK_KEYS[ 0 ] );

// TrenchBroom has no boolean property type, so booleans become a No/Yes combo box
const char* const FGD_BOOL_CHOICES	= " =\n\t[\n\t\t0 : \"No\"\n\t\t1 : \"Yes\"\n\t]\n";

// the names EM_ParseFromDict accepts, captioned as in the light editor; an unknown name falls back to
// invsquare_clamped and none
static const char* const FGD_FALLOFF_CHOICES	= " =\n\t[\n"
		"\t\t\"invsquare\" : \"Inverse square (unbounded)\"\n"
		"\t\t\"linear\" : \"Linear\"\n"
		"\t\t\"smooth\" : \"Smooth\"\n"
		"\t\t\"exponential\" : \"Exponential\"\n"
		"\t\t\"invsquare_clamped\" : \"Inverse square (clamped), PBR safe\"\n"
		"\t]\n";

static const char* const FGD_PATTERN_CHOICES	= " =\n\t[\n"
		"\t\t\"none\" : \"None\"\n"
		"\t\t\"subsurface\" : \"Subsurface (warm halo)\"\n"
		"\t\t\"ice\" : \"Ice (cool noise)\"\n"
		"\t\t\"caustic\" : \"Caustic (sharp noise)\"\n"
		"\t\t\"banded\" : \"Banded (sine rings)\"\n"
		"\t\t\"granular\" : \"Granular (stippled)\"\n"
		"\t]\n";

// TRACK J ( WP-J26 ): emit_texture's three values ( emitterTextureMode_t )
static const char* const FGD_EMIT_TEXTURE_CHOICES	= " =\n\t[\n"
		"\t\t0 : \"Its own colour\"\n"
		"\t\t1 : \"The texture's colour\"\n"
		"\t\t2 : \"The texture light's picture\"\n"
		"\t]\n";

//puncho start - emit_shape and emit_effect, the names EM_ParseFromDict accepts
static const char* const FGD_EMIT_SHAPE_CHOICES	= " =\n\t[\n"
		"\t\t\"omni\" : \"Omni\"\n"
		"\t\t\"spot\" : \"Spot\"\n"
		"\t\t\"sun\" : \"Sun\"\n"
		"\t]\n";

// captioned as predef_lightstylesinfo captions the styles
static const char* const FGD_EMIT_EFFECT_CHOICES	= " =\n\t[\n"
		"\t\t\"none\" : \"None\"\n"
		"\t\t\"flicker_a\" : \"Flicker A\"\n"
		"\t\t\"slow_strong_pulse\" : \"Slow Strong Pulse\"\n"
		"\t\t\"candle_a\" : \"Candle A\"\n"
		"\t\t\"fast_strobe\" : \"Fast Strobe\"\n"
		"\t\t\"gentle_pulse\" : \"Gentle Pulse\"\n"
		"\t\t\"flicker_b\" : \"Flicker B\"\n"
		"\t\t\"candle_b\" : \"Candle B\"\n"
		"\t\t\"candle_c\" : \"Candle C\"\n"
		"\t\t\"slow_strobe\" : \"Slow Strobe\"\n"
		"\t\t\"fluorescent\" : \"Fluorescent Flicker\"\n"
		"\t\t\"slow_pulse\" : \"Slow Pulse (no black)\"\n"
		"\t\t\"strobe\" : \"Strobe\"\n"
		"\t\t\"pulse\" : \"Pulse\"\n"
		"\t\t\"flicker\" : \"Flicker\"\n"
		"\t]\n";
//puncho end

// V7 ( row 51 ): the key volumetric ( renderLight_t::volumetricMode ), worded as the light editor's combo words it
static const char* const FGD_VOLUMETRIC_CHOICES	= " =\n\t[\n"
		"\t\t0 : \"Automatic\"\n"
		"\t\t1 : \"Always\"\n"
		"\t\t2 : \"Never\"\n"
		"\t]\n";

// WP-J27: the key bloom_shape ( renderBloomStyle_t::shape ), worded as the light editor's Bloom tab words it
static const char* const FGD_BLOOM_SHAPE_CHOICES	= " =\n\t[\n"
		"\t\t0 : \"As the view\"\n"
		"\t\t1 : \"Star\"\n"
		"\t\t2 : \"Glow\"\n"
		"\t]\n";

struct fgdLightKey_t
{
	const char*		key;
	const char*		type;			// FGD property type
	const char*		defaultValue;	// the engine's; NULL for the spot vectors, light_origin and light_angles, whose absence is the default
	const char*		desc;
	const char*		choices;		// the " = [ ... ]" block of a choices key, else NULL
};

// The light keys idGameEdit::ParseSpawnArgsToRenderLight and EM_ParseFromDict read, none of which the
// light entityDef declares, and emit_auto_range, which only the editors read.
static const fgdLightKey_t FGD_LIGHT_KEYS[] =
{
	{ "light_radius",			"string",	"300 300 300",			"Point light half extents x y z; without it the single light value is used. For an emitter its reach, each at least 1: an omni's or a sun's box, a spot's range three times",	NULL },
	{ "light_center",			"string",	"0 0 0",				"Light and shadow centre offset inside the volume; for a parallel light the direction to the light",	NULL },
	{ "light_target",			"string",	NULL,					"Spot frustum target in light space; with light_right and light_up it makes a spot light",	NULL },
	{ "light_right",			"string",	NULL,					"Spot frustum right vector in light space; needs light_target and light_up",			NULL },
	{ "light_up",				"string",	NULL,					"Spot frustum up vector in light space; needs light_target and light_right",			NULL },
	{ "light_start",			"string",	NULL,					"Optional spot near plane point in light space",										NULL },
	{ "light_end",				"string",	NULL,					"Optional spot far plane point in light space; defaults to light_target",				NULL },
	{ "light_origin",			"string",	NULL,					"Shine from this world point instead of the entity origin, for a light with a fixture model",	NULL },
	{ "light_angles",			"string",	NULL,					"Pitch yaw roll of such a light; rotation and light_rotation override it",				NULL },
	{ "parallel",				"choices",	"0",					"Sun light: parallel rays from the light_center direction",								FGD_BOOL_CHOICES },
	{ "primarySun",				"choices",	"0",					"Marks this parallel light as the map's sun for cascaded shadows and the forward light list",	FGD_BOOL_CHOICES },
	{ "forward",				"integer",	"0",					"Lighting path: 0 = automatic, 1 = force the forward light list, 2 = force the legacy interaction path",	NULL },
	{ "volumetric",				"choices",	"0",					"Froxel fog: Automatic = the fog takes the light where its shadow is known ( a shadow map with a place, or no shadow caster at all ), Always = also where it has no shadow map ( a light without shadows opts in; its fog shines through walls ), Never = the light adds no fog. A fog light: Automatic, or Never for the classic fog pass only",	FGD_VOLUMETRIC_CHOICES },
	{ "fog_albedo",				"float",	NULL,					"Froxel fog, a fog light only: the share of its fog that scatters the lights and the ambient, 0 to 1 ( 0 = it scatters nothing, as the fog pass draws it; its glow is fog_emission ). Without the key the fog light takes the default for fog lights, r_volumetricFogLightAlbedo",	NULL },	// TRACK J ( WP-J23 ): no default value: the cvar's
	{ "fog_emission",			"float",	"1",					"Froxel fog, a fog light only: how strongly its fog glows with the light's colour, 0 to 8 ( 1 = as the fog pass draws it; 0 = it only darkens and scatters )",	NULL },
	{ "fog_edge",				"float",	"0",					"Froxel fog, a fog light only: soft sides: over this many units inside its volume's faces the fog thins to nothing, all but the fog plane's face ( an unrotated box's top, a projected light's far face ), which keeps its ramp, 0 to 4,096 ( 0 = hard sides )",	NULL },
	{ "mediaShadows",			"choices",	"0",					"Cast volumetric media shadow from froxel fog/smoke onto surfaces and fog",				FGD_BOOL_CHOICES },
	{ "emit_glow",				"choices",	"1",					"Glow ( WP-J21 ): 0 = this light's fog and its visual model give no bloom glow",		FGD_BOOL_CHOICES },
	{ "caustics",				"float",	"0",					"Analytical water caustics ( WP-J16 ): > 0 forces this shadowed light to project analytical caustics onto diffuse surfaces even without a caustics water surface (amplitude multiplier 0..3.98)",	NULL },
	{ "emit_caustics",			"choices",	"1",					"Analytical water caustics ( WP-J16 ): 0 = this light never projects water caustics even when intersecting a caustics surface",	FGD_BOOL_CHOICES },
	// WP-J27: the light's own bloom ( idLight::ParseBloomStyle ), on its visual model and on its modelTarget fixture. A shape
	// reads only its own keys; the editor keeps the other shape's keys on the light
	{ "bloom_shape",			"choices",	"0",					"Bloom shape ( WP-J27 ): As the view = the System Options bloom shape and values; Star = diffraction spikes with this light's bloom_spike keys; Glow = the unpointed inverse-square glow with this light's bloom_glow_radius and bloom_glare. Needs Fourier Bloom on in System Options; any other value is As the view",	FGD_BLOOM_SHAPE_CHOICES },
	{ "bloom_intensity",		"float",	"1",					"Bloom strength of this light, every shape: its light enters the bloom this many times, 0 to 4 ( 1 = as the view's ). Needs Bloom From set to Emitters and Fog",	NULL },
	{ "bloom_hot_boost",		"float",	NULL,					"Bloom hot boost in stops, 0 to 8, every shape: brightens this light's hottest pixels for the Fourier bloom only, so its star or glow carries further. Without the key the light takes the view's hot boost; 0 is this light's own 0",	NULL },
	{ "bloom_spikes",			"integer",	"3",					"Star: the arms through the lamp, 1 to 7; n arms are 2n points ( 3 = six points )",	NULL },
	{ "bloom_spike_rotation",	"float",	"0.5",					"Star: turns the star, 0 to 1; 0 and 1 are the same",									NULL },
	{ "bloom_spike_radius",		"float",	"0",					"Star: the arms' length, 0 to 1 ( 0 short and tight to the light, 1 the whole reach )",	NULL },
	{ "bloom_spike_blur",		"float",	"0",					"Star: the arms' width, softening their edges, 0 to 1",									NULL },
	{ "bloom_spike_spread",		"float",	"0",					"Star: fans each arm out along its length, 0 to 1 ( 0 = thin lines )",					NULL },
	{ "bloom_spike_ratio",		"float",	"0",					"Star: stretches the star across ( above 0 ) or up and down ( below 0 ), -1 to 1",		NULL },
	{ "bloom_spike_ringing",	"float",	"0.75",					"Star: the bright and dark bands along each arm, 0 to 1",								NULL },
	{ "bloom_spike_shift",		"float",	"0.1",					"Star: spectral shift, a rainbow along the arms, 0 to 1",								NULL },
	{ "bloom_spike_falloff",	"float",	"0",					"Star: the fall along the arms, 0 to 1 ( 0 = the plan's short fall; more carries the light further along the arms )",	NULL },
	{ "bloom_glow_radius",		"float",	"1",					"Glow: how far the glow spreads round the light, a share of the reach, 0 to 1",			NULL },
	{ "bloom_glare",			"float",	"0",					"Glow: a tight bright core within the glow, 0 to 1",									NULL },
	// TRACK J ( WP-J10 ): the lamp's size and the shadow's softness ( Light.cpp ParseLightShapeKeys )
	{ "lamp_radius",			"float",	"0",					"Lamp radius in units, 0 to 256 ( 0 = a point, as before ): widens the highlight, and unless shadow_softness is set softens the shadow by the lamp's width where the light falls. Keep it below the distance to the nearest surface: a surface inside the radius takes a broad sheen ( never sharper than a point; past a few units of radius only the highlight keeps widening, the shadow's softness having run out as shadow_softness's does ). A lamp costs a little GPU time where the light is drawn per light ( about a sixth of that pass with every light a lamp ). Not on a sun ( see sun_angle ), an ambient, fog or blend light",	NULL },
	{ "shadow_softness",		"float",	NULL,					"Shadow softness, 0.4 to 4 ( 1 = the usual edge, 2 = twice the edge the light has at that distance ). Without the key the softness follows lamp_radius ( on a sun, sun_angle ), or is 1 when that is 0. Above 1 the light's shadow map is drawn smaller, so thin casters lose detail; on a local light the softness runs out with distance ( up to 4 times near the light, 2 times at a middle distance, none far away ), on a sun every cascade is drawn smaller alike. Not on an ambient, fog or blend light",	NULL },
	{ "sun_angle",				"float",	"0",					"A sun only: the sun's angular diameter in degrees, 0 to 30 ( 0 = a point, as before; the real sun is about 0.53 ). Widens the sun's highlight ( at 0.53 visible only on near-mirror surfaces ) and, unless shadow_softness is set, softens its shadow ( about twice at 1.5 degrees, 4 times, the most, from about 3; above that only the highlight widens; the real sun's 0.53 leaves the shadow as it is )",	NULL },
	// TRACK J ( WP-J29 ): light sets ( Light.cpp LightBounceSetKey )
	{ "bounce_set",				"string",	NULL,					"The light's bounce in the baked light grid, for lights that change: 0 = baked in with the still lights, 1 = baked apart and added back at its strength of the moment ( it fades, flickers or goes out with the light ), any other word = baked apart with every light that has the same word ( a bank one switch turns off ). Without the key a light that flickers, pulses with a sound, starts off, can be broken or is the target of another entity is baked apart by itself, lamps that flicker alike together; a light bound to a moving or rotating entity, or one under 96 units of radius or 0.1 of effective colour, stays baked in (hanging swinglights and static-bound fixtures stay dynamic). Takes effect at the next light-grid bake",	NULL },
	// TRACK J ( J-d editor ): a sun aimed by angle
	{ "sun_azimuth",			"float",	NULL,					"A parallel light ( a sun ) only: the compass direction to the sun in degrees, turning from +X ( 0 ) towards +Y ( 90 ), as a yaw; -X is 180 and -Y is 270. With sun_elevation it gives the direction to the sun and wins over light_center. If only sun_elevation is set the azimuth is 0. Leave both keys off to aim the sun with light_center. Ignored on a light that is not parallel",	NULL },
	{ "sun_elevation",			"float",	NULL,					"A parallel light ( a sun ) only: the height of the sun above the horizon in degrees, -90 to 90: 0 = on the horizon in the sun_azimuth direction, 90 = straight overhead ( +Z ), below 0 = shining up from beneath. With sun_azimuth it gives the direction to the sun and wins over light_center. If only sun_azimuth is set the elevation is 45. Ignored on a light that is not parallel",	NULL },
	{ "noshadows",				"choices",	"0",					"The light casts no shadows",															FGD_BOOL_CHOICES },
	{ "nospecular",				"choices",	"0",					"The light adds no specular highlights, diffuse only",									FGD_BOOL_CHOICES },
	//puncho start - the emitter block ( G0 section 2 ); EM_ParseAllFromDict reads each of these keys
	{ "emitter",				"choices",	"0",					"Shade from the lamp with a falloff curve instead of the light textures; texture, style and the spot vectors are then ignored, except as emit_texture says",	FGD_BOOL_CHOICES },
	{ "emit_shape",				"choices",	NULL,					"Emitter shape; without it a sun when parallel is 1, else an omni. A spot points along its rotation",	FGD_EMIT_SHAPE_CHOICES },
	{ "emit_auto_range",		"choices",	"1",					"Editors only: the range follows intensity, size, start and falloff",					FGD_BOOL_CHOICES },
	{ "emit_falloff",			"choices",	"invsquare",			"Emitter falloff curve from the bulb out to the range; a sun has none",					FGD_FALLOFF_CHOICES },
	{ "emit_size",				"float",	"96",					"World units, at least 1: the distance over which the curve falls",						NULL },
	{ "emit_start",				"float",	"0",					"World units, at least 0: full strength up to this distance from the bulb; at most the range minus 1",	NULL },
	{ "emit_clamp",				"choices",	"0",					"Clamp the falloff to 0..1 like a light texture; off lets it reach 64 near the bulb",	FGD_BOOL_CHOICES },
	{ "emit_cone",				"string",	"60",					"Spot only: full cone angle in degrees, 1 to 120; two numbers h v for an elliptical beam",	NULL },
	{ "emit_penumbra",			"float",	"0.2",					"Spot only: soft edge width of the beam, 0 to 1",										NULL },
	{ "emit_square",			"float",	"2",					"Spot only: beam shape exponent 1.5 to 32; 2 is an ellipse, 16 nearly a rectangle",		NULL },
	{ "emit_pattern",			"choices",	"none",					"Pattern that modulates the falloff",													FGD_PATTERN_CHOICES },
	{ "emit_pattern_strength",	"float",	"0",					"Pattern strength, 0 to 1",																NULL },
	{ "emit_pattern_scale",		"float",	"1",					"Pattern scale in world units round the bulb; larger is finer, 1 the size a light of radius 256 shows",	NULL },
	{ "emit_pattern_phase",		"float",	"0",					"Pattern phase; shifts the pattern",														NULL },
	{ "emit_effect",			"choices",	"none",					"Brightness effect: a predefined light style or a waveform",							FGD_EMIT_EFFECT_CHOICES },
	{ "emit_effect_speed",		"float",	"1",					"Effect speed, 0 to 100",																NULL },
	{ "emit_effect_amount",		"float",	"1",					"Effect amount, 0 to 1; 0 is a steady light",											NULL },
	{ "emit_effect_phase",		"float",	"0",					"Effect phase, used modulo 1",															NULL },
	// TRACK J ( WP-J26 )
	{ "emit_texture",			"choices",	"0",					"What the emitter takes from its texture: 0 = nothing ( its own colour ), 1 = the texture's colour ( flicker tables, sound, a broken stage, setShader ) through the falloff curve, 2 = drawn exactly as the texture light it is ( picture, frustum, turning matrix ): then the spot vectors, light_center and parallel are read and the curve, shape and pattern keys are not. A fog, blend or ambient texture is refused. Ignored without emitter 1",	FGD_EMIT_TEXTURE_CHOICES }
	//puncho end
};

static const int FGD_NUM_LIGHT_KEYS = sizeof( FGD_LIGHT_KEYS ) / sizeof( FGD_LIGHT_KEYS[ 0 ] );

//puncho - P2b.2.4: the FGD property type of a schema row, by schemaKeyType_t (Game.h); a keyed row is never SCHEMA_KEY_NONE
static const char* const FGD_SCHEMA_TYPES[] = { NULL, "integer", "float", "choices", "string" };
compile_time_assert( sizeof( FGD_SCHEMA_TYPES ) / sizeof( FGD_SCHEMA_TYPES[ 0 ] ) == SCHEMA_KEY_STRING + 1 );

// every inherit walk stops here, so a cyclic chain cannot hang the export
static const int FGD_MAX_INHERIT_DEPTH = 32;

/*
================
FGD_CleanString

FGD strings have no escape sequences: a '"' inside a value ends the string early. A '\' becomes '/'
so that no reader that does treat it as an escape can swallow the closing '"'.
================
*/
idStr FGD_CleanString( const char* text )
{
	idStr clean = text;
	clean.ReplaceChar( '"', '\'' );
	clean.ReplaceChar( '\\', '/' );
	return clean;
}

/*
================
FGD_IsNumber

idStr::IsNumeric also accepts "", "-" and ".", which TrenchBroom reads as a broken number or a word
================
*/
static bool FGD_IsNumber( const char* text )
{
	if( !idStr::IsNumeric( text ) )
	{
		return false;
	}

	for( ; *text != '\0'; text++ )
	{
		if( idStr::CharIsNumeric( *text ) )
		{
			return true;
		}
	}
	return false;
}

/*
================
FGD_LinkType

The FGD type of a key whose value names an entity, or NULL: "name" is what other entities point at
(target_source); "target", "target1" .. "targetN" and FGD_LINK_KEYS point at it (target_destination)
================
*/
static const char* FGD_LinkType( const char* key )
{
	if( idStr::Cmp( key, "name" ) == 0 )
	{
		return "target_source";
	}

	// "target" followed by digits only
	const int targetLen = 6;
	if( idStr::Cmpn( key, "target", targetLen ) == 0 )
	{
		const char* c = key + targetLen;
		while( idStr::CharIsNumeric( *c ) )
		{
			c++;
		}

		if( *c == '\0' )
		{
			return "target_destination";
		}
	}

	for( int i = 0; i < FGD_NUM_LINK_KEYS; i++ )
	{
		if( idStr::Icmp( key, FGD_LINK_KEYS[ i ] ) == 0 )
		{
			return "target_destination";
		}
	}

	return NULL;
}

/*
================
FGD_WriteLinkProperties

Every class but worldspawn can be named and can target others; writes whichever of the two link
properties the class has not declared itself
================
*/
void FGD_WriteLinkProperties( idFile* file, const bool wroteName, const bool wroteTarget )
{
	if( !wroteName )
	{
		file->Printf( "\tname(target_source) : \"%s\"\n", FGD_NAME_DESC );
	}

	if( !wroteTarget )
	{
		file->Printf( "\ttarget(target_destination) : \"%s\"\n", FGD_TARGET_DESC );
	}
}

/*
================
FGD_FindParent

The entityDef decl inherits from, or NULL when it inherits nothing or names an entityDef that does
not exist. EDITOR_EXPORTDEFS leaves the "inherit" key in the dict. FindType without makeDefault
creates no decl, but a name that another lookup created implicitly comes back defaulted.
================
*/
static const idDeclEntityDef* FGD_FindParent( const idDeclEntityDef* decl )
{
	const idKeyValue* kv = decl->dict.MatchPrefix( "inherit", NULL );
	if( kv == NULL )
	{
		return NULL;
	}

	const idDeclEntityDef* parent = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, kv->GetValue(), false ) );
	if( parent == NULL || parent->GetState() == DS_DEFAULTED || parent->IsImplicit() )
	{
		return NULL;
	}

	return parent;
}

//puncho start - P2b.2.4: the schema keys (K9)
/*
================
FGD_FindInheritedKey

The key's pair in decl or, failing that, in its nearest ancestor that sets it: the value the merged def holds at run
time, which EDITOR_EXPORTDEFS leaves unmerged. Keys compare as idDict::FindKey does, case-insensitively.
================
*/
static const idKeyValue* FGD_FindInheritedKey( const idDeclEntityDef* decl, const char* key )
{
	for( int depth = 0; decl != NULL && depth < FGD_MAX_INHERIT_DEPTH; depth++ )
	{
		const idKeyValue* kv = decl->dict.FindKey( key );
		if( kv != NULL )
		{
			return kv;
		}

		decl = FGD_FindParent( decl );
	}
	return NULL;
}

/*
================
FGD_IsSameDefault

Two schema rows have the same DEFAULT: both NODEF (NULL), or the same text
================
*/
static bool FGD_IsSameDefault( const char* a, const char* b )
{
	if( a == NULL || b == NULL )
	{
		return ( a == b );
	}
	return ( idStr::Cmp( a, b ) == 0 );
}

// one key of K( decl ): the row that stands for it and, for the drift's override line, whether its rows disagree
struct fgdSchemaKey_t
{
	const schemaKey_t*	row;			// the most derived row of the key
	bool				overridden;		// two of the key's rows differ in type or DEFAULT
	bool				hidesEdited;	// the standing row is NOEDIT over an ancestor's row with FGD text
	idStr				defaults;		// every row's DEFAULT in chain order: " \"D\"", or " NODEF"
};

/*
================
FGD_CollectSchemaKeys

K( decl ): one entry per key of decl's spawnclass chain (idGame::GetSchemaKeys, the root class first), NOEDIT rows
included. A key listed again further down the chain keeps its slot and takes the more derived row, so a NOEDIT row
there drops the ancestor's FGD line from the class; the walk marks it, and the drift pass, which visits each decl once,
warns. The schema block and the drift both read this walk.
================
*/
static void FGD_CollectSchemaKeys( const idDeclEntityDef* decl, idList<fgdSchemaKey_t>& keys )
{
	keys.SetNum( 0 );

	const idKeyValue* spawnclass = FGD_FindInheritedKey( decl, "spawnclass" );
	idList<const schemaKey_t*> chain;
	if( spawnclass == NULL || !game->GetSchemaKeys( spawnclass->GetValue(), chain ) )
	{
		return;
	}

	for( int i = 0; i < chain.Num(); i++ )
	{
		const schemaKey_t* row = chain[ i ];
		if( row->key == NULL )
		{
			continue;
		}
		assert( row->type > SCHEMA_KEY_NONE && row->type <= SCHEMA_KEY_STRING );

		const char* rowDefault = ( row->defaultValue != NULL ) ? va( " \"%s\"", row->defaultValue ) : " NODEF";

		int slot = 0;
		while( slot < keys.Num() && idStr::Icmp( keys[ slot ].row->key, row->key ) != 0 )
		{
			slot++;
		}

		if( slot < keys.Num() )
		{
			fgdSchemaKey_t& key = keys[ slot ];
			key.overridden |= ( row->type != key.row->type || !FGD_IsSameDefault( row->defaultValue, key.row->defaultValue ) );
			key.hidesEdited = ( row->editor == NULL && ( key.row->editor != NULL || key.hidesEdited ) );
			key.defaults += rowDefault;
			key.row = row;
		}
		else
		{
			fgdSchemaKey_t& key = keys.Alloc();
			key.row = row;
			key.overridden = false;
			key.hidesEdited = false;
			key.defaults = rowDefault;
		}
	}
}

/*
================
FGD_WriteDefault

The " : default" of a property line by its value type, a schemaKeyType_t: an integer or a bool unquoted and whole (a
quoted integer default does not parse, and a decimal one warns "Found float default value for integer property" before
TrenchBroom truncates it to the int atoi gives, FgdParser.cpp parseDefaultIntegerValue), a float unquoted when whole and
quoted when not (FGD convention; TrenchBroom warns only on an unquoted decimal), a string quoted. An empty value, or a
number type whose value is no number, prints none.
================
*/
static void FGD_WriteDefault( idFile* file, int valueType, const char* value )
{
	if( valueType == SCHEMA_KEY_STRING )
	{
		if( value[ 0 ] != '\0' )
		{
			file->Printf( " : \"%s\"", value );
		}
	}
	else if( FGD_IsNumber( value ) )
	{
		if( valueType != SCHEMA_KEY_FLOAT )
		{
			file->Printf( " : %d", atoi( value ) );
		}
		else if( idStr::FindChar( value, '.' ) == -1 )
		{
			file->Printf( " : %s", value );
		}
		else
		{
			file->Printf( " : \"%s\"", value );
		}
	}
}
//puncho end

/*
================
FGD_CollectEvars

Appends the editor_* declarations of dict in key order. With the child's keys first, the child's
declaration of a name comes first, and the lookups take the first match.
================
*/
static void FGD_CollectEvars( const idDict& dict, idList<LocalEvar_t>& evars )
{
	for( int k = 0; k < dict.GetNumKeyVals(); k++ )
	{
		const idKeyValue* kv = dict.GetKeyVal( k );

		for( int i = 0; i < NumEvarPrefixes; i++ )
		{
			const int prefixLen = idStr::Length( EvarPrefixes[i].prefix );
			if( kv->GetKey().Icmpn( EvarPrefixes[i].prefix, prefixLen ) == 0 )
			{
				LocalEvar_t ev;
				ev.fullname = kv->GetKey();
				kv->GetKey().Right( kv->GetKey().Length() - prefixLen, ev.name );
				ev.desc = kv->GetValue();
				ev.type = EvarPrefixes[i].type;
				evars.Append( ev );
				break;
			}
		}
	}
}

/*
================
FGD_IsExported

Decides whether an entityDef is written to FGD file fileIndex (0 all, 1 all-and-models, 2 slim,
3 slim-and-models, 4 multiplayer); both passes in ExportEntityDefsToTrenchBroom_f call it, so the
pass that resolves base() classes and the pass that writes them cannot disagree.
================
*/
static bool FGD_IsExported( const idDeclEntityDef* decl, const int fileIndex, const idStrList& ignoreList )
{
	// only include entityDefs with "editor_" values in them
	if( !decl->dict.MatchPrefix( "editor_" ) )
	{
		bool parentHasEditorKeys = false;

		// a decl whose chain ends at the depth cap counts as not exported
		const idDeclEntityDef* parent = FGD_FindParent( decl );
		for( int depth = 0; parent != NULL && depth < FGD_MAX_INHERIT_DEPTH; depth++ )
		{
			if( parent->dict.MatchPrefix( "editor_" ) )
			{
				parentHasEditorKeys = true;
				break;
			}

			parent = FGD_FindParent( parent );
		}

		if( !parentHasEditorKeys )
		{
			return false;
		}
	}

	if( fileIndex > 1 )
	{
		// ignore entities that begin with those prefices
		for( int i = 0; i < ignoreList.Num(); i++ )
		{
			const char* ignoreStr = ignoreList[ i ].c_str();
			if( idStr::Icmpn( decl->GetName(), ignoreStr, ( int )strlen( ignoreStr ) ) == 0 )
			{
				return false;
			}
		}
	}

	// ignore autogenerated model definitions for slim FGD
	bool genmodel = false;
	if( idStr::Icmpn( decl->GetName(), "genmodel_", 9 ) == 0 )
	{
		genmodel = true;
	}

	// filter multiplayer entities
	bool multiplayer = ( idStr::FindText( decl->GetName(), "_mp", false ) != -1 ||
						 idStr::FindText( decl->GetName(), "team_ctf", false ) != -1 ||
						 idStr::FindText( decl->GetName(), "_coop", false ) != -1 );

	if( fileIndex == 4 )
	{
		return ( multiplayer && !genmodel );
	}

	if( multiplayer )
	{
		return false;
	}

	if( ( fileIndex % 2 ) == 0 && genmodel )
	{
		return false;
	}

	return true;
}

/*
================
idDeclManagerLocal::ExportEntityDefsToTrenchBroom_f

Writes the entityDefs with editor_* keys, their own or an ancestor's, to _tb/fgd/DOOM-3-*.fgd.
A class whose spawnclass is idLight also gets FGD_LIGHT_KEYS, the light keys the engine reads.
Every class gets its spawnclass's schema keys (K9), and _tb/fgd/schema-drift.txt lists each def
value that differs from its schema row's DEFAULT (schema lines) and each key whose rows differ
inside one class chain (override lines).
================
*/
void idDeclManagerLocal::ExportEntityDefsToTrenchBroom_f( const idCmdArgs& args )
{
	extern idCVar postLoadExportModels;

	// avoid media cache
	com_editors |= EDITOR_EXPORTDEFS;

	// reload entities and skip "inherit" parsing because EDITOR_EXPORTDEFS is set
	declManagerLocal.Reload( true );

	int count = declManagerLocal.linearLists[ DECL_ENTITYDEF ].Num();

	static idList< const idDeclEntityDef*, TAG_IDLIB_LIST_DECL > defsSorted;//( count );
	defsSorted.AssureSize( count );

	for( int i = 0; i < count; i++ )
	{
		const idDeclEntityDef* decl = static_cast< const idDeclEntityDef* >( declManagerLocal.FindType( DECL_ENTITYDEF, declManagerLocal.linearLists[ DECL_ENTITYDEF ][ i ]->GetName(), false ) );

		defsSorted[ i ] = decl;
	}

	defsSorted.SortWithTemplate( idSort_CompareEntityDefEntity() );

	// the inherit walks below stop quietly at a missing or defaulted parent, so name each one once here
	for( int i = 0; i < count; i++ )
	{
		const idKeyValue* kv = defsSorted[ i ]->dict.MatchPrefix( "inherit", NULL );
		if( kv != NULL && FGD_FindParent( defsSorted[ i ] ) == NULL )
		{
			common->Warning( "entityDef '%s' inherits unknown '%s'", defsSorted[ i ]->GetName(), kv->GetValue().c_str() );
		}
	}

	bool exportModels = false;

	if( !idStr::Icmp( args.Argv( 1 ), "nomodels" ) )
	{
		exportModels = false;
		common->Printf( "exporting entity decls to FGDs without models:\n" );
	}
	else
	{
		exportModels = true;
		common->Printf( "exporting entity decls to FGDs with models:\n" );
	}

	if( exportModels )
	{
		postLoadExportModels.SetBool( true );
	}

	idStrList filenames;
	filenames.AddUnique( "all" );
	filenames.AddUnique( "all-and-models" );
	filenames.AddUnique( "slim" );
	filenames.AddUnique( "slim-and-models" );
	filenames.AddUnique( "multiplayer" );

	idStrList ignoreList;

	// maps
	ignoreList.AddUnique( "admin" );
	ignoreList.AddUnique( "alphalabs1" );
	ignoreList.AddUnique( "alphalabs2" );
	ignoreList.AddUnique( "alphalabs3" );
	ignoreList.AddUnique( "caverns" );
	ignoreList.AddUnique( "cin" );
	ignoreList.AddUnique( "comm1" );
	ignoreList.AddUnique( "commoutside" );
	ignoreList.AddUnique( "cpu1" );
	ignoreList.AddUnique( "cpuboss" );
	ignoreList.AddUnique( "delta" );
	ignoreList.AddUnique( "ending" );
	ignoreList.AddUnique( "enpro" );
	ignoreList.AddUnique( "erebus" );
	ignoreList.AddUnique( "hell" );
	ignoreList.AddUnique( "maledict" );
	ignoreList.AddUnique( "marscity" );
	ignoreList.AddUnique( "monorail" );
	ignoreList.AddUnique( "phobos2" );
	ignoreList.AddUnique( "recycling" );
	ignoreList.AddUnique( "ronn" );
	ignoreList.AddUnique( "seeker" );
	ignoreList.AddUnique( "site3" );
	ignoreList.AddUnique( "ss" );
	ignoreList.AddUnique( "test" );
	ignoreList.AddUnique( "underground" );
	ignoreList.AddUnique( "lm_" );

	// xbox
	ignoreList.AddUnique( "xbox" );
	ignoreList.AddUnique( "xmarscity" );
	ignoreList.AddUnique( "xsp" );

	// misc
	ignoreList.AddUnique( "blooper" );
	ignoreList.AddUnique( "npc" );
	ignoreList.AddUnique( "zombie" );
	ignoreList.AddUnique( "space" );
	ignoreList.AddUnique( "static" );

	idStrList solidClassNames;
	solidClassNames.AddUnique( "worldspawn" );

	solidClassNames.AddUnique( "func_aas_obstacle" );
	solidClassNames.AddUnique( "func_aas_portal" );
	solidClassNames.AddUnique( "func_aas_solid" );	//puncho - Phase 2C H12: the per-type no-navigation brush entity (func.def)

	solidClassNames.AddUnique( "func_clipmodel" );
	solidClassNames.AddUnique( "func_damagable" );
	solidClassNames.AddUnique( "func_forcefield" );
	solidClassNames.AddUnique( "func_fracture" );
	solidClassNames.AddUnique( "func_liquid" );
	solidClassNames.AddUnique( "func_destruct" );
	solidClassNames.AddUnique( "func_fluid" );
	solidClassNames.AddUnique( "func_splinemover" );
	solidClassNames.AddUnique( "func_pendulum" );
	solidClassNames.AddUnique( "func_plat" );

	solidClassNames.AddUnique( "moveable_base_brick" );
	solidClassNames.AddUnique( "moveable_guardian_brick" );

	solidClassNames.AddUnique( "trigger_" );

	// mixed classes that need extra _model pendants
	solidClassNames.AddUnique( "func_door" );
	solidClassNames.AddUnique( "func_bobbing" );
	solidClassNames.AddUnique( "func_mover" );
	solidClassNames.AddUnique( "func_rotating" );
	solidClassNames.AddUnique( "func_elevator" );

	solidClassNames.AddUnique( "func_static" ); // misc_model
	solidClassNames.AddUnique( "func_group" );
	solidClassNames.AddUnique( "func_emissive" );
	solidClassNames.AddUnique( "func_cloth" );
	solidClassNames.AddUnique( "func_riser" );

	//puncho - P2.4b review: procedural node maps need the brush form (MapGraphCheck K3), which a point class
	// cannot hold in TrenchBroom; persistent maps may still write the point form by hand
	solidClassNames.AddUnique( "info_landmark" );

	for( int f = 0; f < filenames.Num(); f++ )
	{
		// the classes written to this file
		int totalEntitiesCount = 0;
		int totalModelsCount = 0;
		int totalSchemaKeysCount = 0;	//puncho - P2b.2.4: the schema block's lines

		idStr fgdFileName;
		fgdFileName.Format( "_tb/fgd/DOOM-3-%s.fgd", filenames[ f ].c_str() );
		idFileLocal file( fileSystem->OpenFileWrite( fgdFileName, "fs_basepath" ) );

		if( file == NULL )
		{
			common->Warning( "Failed to write entity declarations to %s", fgdFileName.c_str() );
			continue;
		}

		file->Printf( "// DOOM 3 BFG game definition file (.fgd) generated by %s\n\n", ENGINE_VERSION );

		// the multiplayer classes inherit from slim ones, so that file pulls slim in instead of standing alone
		const int includeIndex = ( f == filenames.FindIndex( "multiplayer" ) ) ? filenames.FindIndex( "slim" ) : -1;
		if( includeIndex != -1 )
		{
			file->Printf( "@include \"DOOM-3-%s.fgd\"\n\n", filenames[ includeIndex ].c_str() );
		}

		// first pass: every class this file defines or includes, so base() only names classes TrenchBroom can find
		idList< const idDeclEntityDef* > exportedDecls;
		idHashIndex exportedHash;
		for( int d = 0; d < count; d++ )
		{
			const idDeclEntityDef* decl = defsSorted[ d ];
			if( FGD_IsExported( decl, f, ignoreList ) || ( includeIndex != -1 && FGD_IsExported( decl, includeIndex, ignoreList ) ) )
			{
				exportedHash.Add( exportedHash.GenerateKey( decl->GetName(), false ), exportedDecls.Append( decl ) );
			}
		}

		for( int d = 0; d < count; d++ )
		{
			const idDeclEntityDef* decl = defsSorted[ d ];

			if( !FGD_IsExported( decl, f, ignoreList ) )
			{
				continue;
			}

			totalEntitiesCount++;

			// EDITOR_EXPORTDEFS skips inherit resolution, so decl->dict holds only the decl's own keys.
			// Fold every ancestor this file does not define into the child (the child wins), and name
			// the nearest ancestor it does define as base() so TrenchBroom inherits the rest from there.
			const idDeclEntityDef* baseDecl = NULL;
			idList< const idDeclEntityDef* > foldedDecls;
			idDict mergedDict = decl->dict;

			// the decl and foldedDecls checks stop circular inheritance
			const idDeclEntityDef* ancestor = FGD_FindParent( decl );
			while( ancestor != NULL && ancestor != decl && foldedDecls.FindIndex( ancestor ) == -1 )
			{
				const int key = exportedHash.GenerateKey( ancestor->GetName(), false );
				for( int i = exportedHash.First( key ); i != -1; i = exportedHash.Next( i ) )
				{
					if( exportedDecls[ i ] == ancestor )
					{
						baseDecl = ancestor;
						break;
					}
				}

				if( baseDecl != NULL )
				{
					break;
				}

				foldedDecls.Append( ancestor );
				mergedDict.SetDefaults( &ancestor->dict );
				ancestor = FGD_FindParent( ancestor );
			}

			// The editor_* declarations of baseDecl and its ancestors, used only to type a key this class
			// sets itself: TrenchBroom lets the child's property hide the base's, so an untyped child key
			// would lose the base's type and description. They never add keys.
			idList<LocalEvar_t> baseEvars;
			const idDeclEntityDef* baseAncestor = baseDecl;
			for( int depth = 0; baseAncestor != NULL && depth < FGD_MAX_INHERIT_DEPTH; depth++ )
			{
				FGD_CollectEvars( baseAncestor->dict, baseEvars );
				baseAncestor = FGD_FindParent( baseAncestor );
			}

			// A concrete editor_mins vector marks a point entity. "?" only says the bounds come from the
			// model or the brushes (env_chain and moveable_base are point entities with "?"), so then,
			// as without editor_mins, the name decides.
			bool solidClass = false;
			const idKeyValue* minsKv = mergedDict.FindKey( "editor_mins" );
			if( minsKv == NULL || minsKv->GetValue().Cmp( "?" ) == 0 )
			{
				for( int i = 0; i < solidClassNames.Num(); i++ )
				{
					const char* solidStr = solidClassNames[ i ].c_str();
					if( idStr::Icmpn( decl->GetName(), solidStr, ( int )strlen( solidStr ) ) == 0 )
					{
						solidClass = true;
						break;
					}
				}
			}

			// trigger_relay, and the _model/_amodel classes that carry a model() below, stay point entities
			// although their names match the prefixes above (func_mover_amodel's editor_mins is "?")
			if( idStr::Icmp( decl->GetName(), "trigger_relay" ) == 0 ||
					idStr::FindText( decl->GetName(), "_model", false ) != -1 || idStr::FindText( decl->GetName(), "_amodel", false ) != -1 )
			{
				solidClass = false;
			}

			//
			// build header
			//
			if( solidClass )
			{
				file->Printf( "@SolidClass " );
			}
			//else if( baseclass )
			//{
			//	file->Printf( "@BaseClass " );
			//}
			else
			{
				file->Printf( "@PointClass " );
			}

			if( baseDecl != NULL )
			{
				// the canonical name: the raw inherit value may differ in case, and TrenchBroom compares exactly
				file->Printf( "base(%s) ", baseDecl->GetName() );
			}

			// take the description from the decl or, failing that, the nearest folded ancestor that has one;
			// the walk covers the decl and the folded ancestors, never baseDecl
			const idDict* usageDict = &decl->dict;
			for( int i = 0; i < foldedDecls.Num() && !usageDict->MatchPrefix( "editor_usage" ); i++ )
			{
				usageDict = &foldedDecls[ i ]->dict;
			}

			idStr text = "";
			const idKeyValue* kv = usageDict->MatchPrefix( "editor_usage" );
			while( kv != NULL )
			{
				text += kv->GetValue();
				if( !kv->GetValue().Length() || ( text[ text.Length() - 1 ] != '\n' ) )
				{
					text += "\n";
				}
				kv = usageDict->MatchPrefix( "editor_usage", kv );
			}

			// The loop above ends every line with '\n', so the trailing whitespace goes, and a class whose
			// editor_usage is empty ends up with no text. An empty result is left to TrenchBroom's
			// inheritance: it copies the base() description only into a class that has none at all, so
			// with a base() the class prints no description, and "No description" is only for classes
			// without a base().
			text.StripTrailingWhitespace();
			if( text.IsEmpty() && baseDecl == NULL )
			{
				text = "No description";
			}

			idVec3 color;
			if( mergedDict.GetVector( "editor_color", "0 0 1", color ) )
			{
				int rgb[ 3 ] = { int( color.x * 255 ) & 0xFF, int( color.y * 255 ) & 0xFF, int( color.z * 255 ) & 0xFF };

				// TrenchBroom reads a color whose components are all <= 1 as 0..1 floats
				if( rgb[ 0 ] <= 1 && rgb[ 1 ] <= 1 && rgb[ 2 ] <= 1 )
				{
					for( int i = 0; i < 3; i++ )
					{
						if( rgb[ i ] != 0 )
						{
							rgb[ i ] = 2;
						}
					}
				}

				file->Printf( "color(%i %i %i) ", rgb[ 0 ], rgb[ 1 ], rgb[ 2 ] );
			}

#if 0
			//if( idStr::Icmp( decl->GetName(), "monster_zombie_maint_bald" ) == 0 )
			if( idStr::Icmp( decl->GetName(), "monster_demon_imp" ) == 0 )
			{
				text += " ";
			}
#endif

			// write size of entity

			idVec3 size;
			idBounds bounds;
			bool writeSize = false;

			if( mergedDict.GetVector( "mins", NULL, bounds[0] ) && mergedDict.GetVector( "maxs", NULL, bounds[1] ) )
			{
				if( bounds[0][0] > bounds[1][0] || bounds[0][1] > bounds[1][1] || bounds[0][2] > bounds[1][2] )
				{
					//gameLocal.Error( "Invalid bounds '%s'-'%s' on entity '%s'", bounds[0].ToString(), bounds[1].ToString(), name.c_str() );
				}
				else
				{
					writeSize = true;
				}
			}
			else if( mergedDict.GetVector( "size", NULL, size ) )
			{
				if( ( size.x < 0.0f ) || ( size.y < 0.0f ) || ( size.z < 0.0f ) )
				{
					//gameLocal.Error( "Invalid size '%s' on entity '%s'", size.ToString(), name.c_str() );
				}
				else
				{
					bounds[0].Set( size.x * -0.5f, size.y * -0.5f, 0.0f );
					bounds[1].Set( size.x * 0.5f, size.y * 0.5f, size.z );

					writeSize = true;
				}
			}
			else
			{
				idStr str;
				mergedDict.GetString( "editor_mins", "", str );
				if( str != "?" )
				{
					if( mergedDict.GetVector( "editor_mins", "0 0 0", bounds[0] ) && mergedDict.GetVector( "editor_maxs", "0 0 0", bounds[1] ) )
					{
						writeSize = true;
					}
				}
			}

			// a brush entity's size comes from its brushes, TrenchBroom warns on a size() for it; a box that
			// is flat on any axis cannot be clicked, TrenchBroom's default box serves better
			if( writeSize && !solidClass )
			{
				const int mins[ 3 ] = { int( bounds[0].x ), int( bounds[0].y ), int( bounds[0].z ) };
				const int maxs[ 3 ] = { int( bounds[1].x ), int( bounds[1].y ), int( bounds[1].z ) };
				if( maxs[ 0 ] > mins[ 0 ] && maxs[ 1 ] > mins[ 1 ] && maxs[ 2 ] > mins[ 2 ] )
				{
					file->Printf( "size(%i %i %i, %i %i %i) ", mins[ 0 ], mins[ 1 ], mins[ 2 ], maxs[ 0 ], maxs[ 1 ], maxs[ 2 ] );
				}
			}

			// collect editor specific spawn flags, the child's first
			idList<LocalEvar_t> evars;
			FGD_CollectEvars( mergedDict, evars );

			idDict dictToWrite;

			if( idStr::Icmp( decl->GetName(), "light" ) == 0 )
			{
				// entityDef light

				// add missing property to control the radius

				LocalEvar_t ev;
				ev.fullname = "editor_int light";
				ev.name = "light";
				ev.desc = "light radius";
				ev.type = EVAR_INT;
				evars.Append( ev );

				dictToWrite.Set( "light", "300" );
			}

			if( idStr::Icmp( decl->GetName(), "light" ) == 0 ||
					idStr::Icmp( decl->GetName(), "misc_model" ) == 0 ||
					idStr::Icmp( decl->GetName(), "func_bobbing_model" ) == 0 ||
					idStr::Icmp( decl->GetName(), "func_door_model" ) == 0 ||
					idStr::Icmp( decl->GetName(), "func_mover_model" ) == 0 ||
					idStr::Icmp( decl->GetName(), "func_mover_amodel" ) == 0 ||
					idStr::Icmp( decl->GetName(), "func_plat_model" ) == 0 ||
					idStr::Icmp( decl->GetName(), "func_rotating_model" ) == 0 )
			{
				// entities with dynamic models

				LocalEvar_t ev;
				ev.fullname = "editor_model model";
				ev.name = "model";
				ev.desc = "Model Selection (ex mapobjects/model.obj)";
				ev.type = EVAR_MODEL;
				evars.Append( ev );

				ev.fullname = "editor_model proxymodel";
				ev.name = "proxymodel";
				ev.desc = "A proxy model in OBJ file format automatically set by RBDoom so it can be displayed in TrenchBroom";
				ev.type = EVAR_MODEL;
				evars.Append( ev );
			}

			for( int i = 0; i < mergedDict.GetNumKeyVals(); i++ )
			{
				kv = mergedDict.GetKeyVal( i );

				if( kv->GetKey().IcmpPrefix( "editor_" ) == 0 )
				{
					continue;
				}

				if( kv->GetKey().Icmp( "classname" ) == 0 )
				{
					continue;
				}

				if( kv->GetKey().Icmp( "inherit" ) == 0 )
				{
					continue;
				}

				// TODO FIXME cinematic md5camera animations
				//if( kv->GetKey().IcmpPrefix( "anim" ) == 0 )
				//{
				//	continue;
				//}

				// is it an editor var or a regular spawn argument?
				LocalEvar_t* ev = nullptr;
				int vc = evars.Num();
				for( int j = 0; j < vc; j++ )
				{
					if( evars[ j ].fullname.Icmp( kv->GetKey() ) == 0 )
					{
						ev = &evars[ j ];
						break;
					}
				}

				// don't print the descriptive editor var itself yet
				if( !ev )
				{
					//file->Printf( "\t%s(string)\n", kv->GetKey().c_str() );

					const idKeyValue* kv2 = dictToWrite.FindKey( kv->GetKey() );
					if( !kv2 )
					{
						dictToWrite.Set( kv->GetKey(), kv->GetValue() );
					}
				}
			}

			// add editor_vars that aren't already covered by the default vars
			for( int i = 0; i < evars.Num(); i++ )
			{
				const LocalEvar_t* ev = &evars[ i ];

				const idKeyValue* kv2 = dictToWrite.FindKey( ev->name );
				if( !kv2 )
				{
					dictToWrite.Set( ev->name, ev->desc );
				}
			}

			// export models as OBJ
			bool writeModel = false;
			idStrStatic< MAX_OSPATH > exportedModelFileName;

			if( idStr::Icmp( decl->GetName(), "light" ) != 0 &&
					idStr::Icmp( decl->GetName(), "misc_model" ) != 0 &&
					idStr::Icmp( decl->GetName(), "func_bobbing_model" ) != 0 &&
					idStr::Icmp( decl->GetName(), "func_door_model" ) != 0 &&
					idStr::Icmp( decl->GetName(), "func_elevator_model" ) != 0 &&
					idStr::Icmp( decl->GetName(), "func_mover_model" ) != 0 &&
					idStr::Icmp( decl->GetName(), "func_mover_amodel" ) != 0 &&
					idStr::Icmp( decl->GetName(), "func_plat_model" ) != 0 &&
					idStr::Icmp( decl->GetName(), "func_rotating_model" ) != 0 )
			{
				// the real spawnarg: dictToWrite holds an editor var's description as the value of a key
				// the decl does not set, and a model the decl does not set is inherited from base()
				const idKeyValue* kv = mergedDict.FindKey( "model" );
				if( kv )
				{
					if( kv->GetValue().Length() )
					{
						declManager->MediaPrint( "Precaching model %s\n", kv->GetValue().c_str() );

						// HACK
						writeModel = true;

						// precache model/animations; a model that fails to load gets no proxy path
						const idDeclModelDef* modelDef = static_cast<const idDeclModelDef*>( declManager->FindType( DECL_MODELDEF, kv->GetValue(), false ) );
						if( modelDef != NULL )
						{
							idRenderModel* renderModel = modelDef->ModelHandle();
							if( renderModel != NULL && !renderModel->IsDefaultModel() )
							{
								exportedModelFileName = "_tb/";
								exportedModelFileName.AppendPath( renderModel->Name() );
								exportedModelFileName.SetFileExtension( ".obj" );
							}
						}
						else
						{
							// there is no modelDef so use direct path
							idRenderModel* renderModel = renderModelManager->FindModel( kv->GetValue() );
							if( renderModel != NULL && !renderModel->IsDefaultModel() )
							{
								exportedModelFileName = "_tb/";
								exportedModelFileName.AppendPath( kv->GetValue() );
								exportedModelFileName.SetFileExtension( ".obj" );
							}
						}
					}
				}
			}

			// TrenchBroom warns on a model() for a brush entity, as it does for size()
			if( writeModel && !exportedModelFileName.IsEmpty() && !solidClass )
			{
				file->Printf( "model({ \"path\": \"%s\" }) ", FGD_CleanString( exportedModelFileName ).c_str() );
			}
			else if( idStr::Icmp( decl->GetName(), "misc_model" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_animate" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_bobbing_model" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_door_model" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_elevator_model" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_mover_model" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_mover_amodel" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_plat_model" ) == 0 ||
					 idStr::Icmp( decl->GetName(), "func_rotating_model" ) == 0 )
			{
				// dynamic model that prefers a TB specific proxymodel
				file->Printf( "model({{\n\tproxymodel -> { \"path\": proxymodel },\n\t{ \"path\": model }\n}})" );
			}
			else if( idStr::Icmp( decl->GetName(), "light" ) == 0 )
			{
				// default light sprite for TB editor sprites branch
				//file->Printf( "model({ \"path\": \"sprites/light-bulb.png\", \"scale\": 0.03125 }) " );

				file->Printf( "model({{\n\tproxymodel -> { \"path\": proxymodel },\n\t{ \"path\": \"sprites/light-bulb.png\", \"scale\": 0.03125 }\n}})" );
			}
			else if( idStr::Icmp( decl->GetName(), "speaker" ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/speaker.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmp( decl->GetName(), "env_probe" ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/360-degree.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmpn( decl->GetName(), "ai_", 3 ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/ai.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmpn( decl->GetName(), "info_vacuum", 11 ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/air-conditioning.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmpn( decl->GetName(), "info_location", 13 ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/information.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmpn( decl->GetName(), "item_objective", 14 ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/objective.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmpn( decl->GetName(), "path_", 5 ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/waypoint.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmp( decl->GetName(), "func_emitter" ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/bonfire.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmp( decl->GetName(), "func_fx" ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/fx.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmp( decl->GetName(), "target_null" ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/info_notnull.png\", \"scale\": 0.25 }) " );
			}
			else if( idStr::Icmp( decl->GetName(), "target_checkpoint" ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/security-gate.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmpn( decl->GetName(), "target_", 7 ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/gamepad.png\", \"scale\": 0.03125 }) " );
			}
			else if( idStr::Icmp( decl->GetName(), "trigger_relay" ) == 0 )
			{
				file->Printf( "model({ \"path\": \"sprites/joystick.png\", \"scale\": 0.03125 }) " );
			}
			else
			{
				const idKeyValue* kv = dictToWrite.FindKey( "spawnclass" );
				if( kv && kv->GetValue().Length() && idStr::Icmp( kv->GetValue(), "idCameraAnim" ) == 0 )
				{
					file->Printf( "model({ \"path\": \"sprites/camera.png\", \"scale\": 0.03125 }) " );
				}
			}

			if( text.IsEmpty() )
			{
				file->Printf( "= %s\n", decl->GetName() );
			}
			else
			{
				file->Printf( "= %s : \"%s\"\n", decl->GetName(), FGD_CleanString( text ).c_str() );
			}
			file->Printf( "[\n" );

			//puncho - P2b.2.4: every key this class has printed (K9, the one emitted-key set), tested before each line below so
			// that no key prints twice. idDict::FindKey compares keys ignoring case, stricter than TrenchBroom's exact match:
			// two spellings of one key print once
			idDict emitted;

			const bool lightClass = ( idStr::Icmp( decl->GetName(), "light" ) == 0 );
			if( lightClass )
			{
				// RB: hardcode for now to have proper light styles combobox names
				// -1 is the engine's own default for "style", no light style at all
				file->Printf(
					"\tstyle(Choices) : \"Appearance\" : -1 =\n"
					"\t[\n"
					"\t\t-1 : \"None (engine default)\"\n"
					"\t\t0 : \"Normal\"\n"
					"\t\t10: \"Fluorescent flicker\"\n"
					"\t\t2 : \"Slow, strong pulse\"\n"
					"\t\t11: \"Slow pulse, noblack\"\n"
					"\t\t5 : \"Gentle pulse\"\n"
					"\t\t1 : \"Flicker A\"\n"
					"\t\t6 : \"Flicker B\"\n"
					"\t\t3 : \"Candle A\"\n"
					"\t\t7 : \"Candle B\"\n"
					"\t\t8 : \"Candle C\"\n"
					"\t\t4 : \"Fast strobe\"\n"
					"\t\t9 : \"Slow strobe\"\n"
					"\t]\n" );
				emitted.Set( "style", "" );
			}

			// every class but worldspawn can be named and can target others
			const bool linkClass = ( idStr::Icmp( decl->GetName(), "worldspawn" ) != 0 );
			const bool isLightClass = ( idStr::Icmp( mergedDict.GetString( "spawnclass" ), "idLight" ) == 0 );

			for( int i = 0; i < dictToWrite.GetNumKeyVals(); i++ )
			{
				kv = dictToWrite.GetKeyVal( i );

				idStr cleanKey = kv->GetKey();
				if( cleanKey.Icmp( "color" ) == 0 )
				{
					cleanKey = "_color";
				}

				// Keys TrenchBroom must not offer: an FGD key cannot hold whitespace, and a substitute
				// would not be the engine's key; origin belongs to TrenchBroom, and a default there would
				// move the entity; a key printed already, as the light's style in the Choices block above.
				if( kv->GetKey().Find( ' ' ) != -1 || kv->GetKey().Find( '\t' ) != -1 ||
						kv->GetKey().Icmp( "origin" ) == 0 ||
						emitted.FindKey( cleanKey ) != NULL )
				{
					continue;
				}

				// is it an editor var or a regular spawn argument? A key that only the base declares
				// keeps the base's type and description
				const LocalEvar_t* ev = NULL;
				for( int j = 0; j < evars.Num() && ev == NULL; j++ )
				{
					if( evars[ j ].name.Icmp( kv->GetKey() ) == 0 )
					{
						ev = &evars[ j ];
					}
				}

				for( int j = 0; j < baseEvars.Num() && ev == NULL; j++ )
				{
					if( baseEvars[ j ].name.Icmp( kv->GetKey() ) == 0 )
					{
						ev = &baseEvars[ j ];
					}
				}

				// regular spawn arguments are plain strings without a description
				int evarType = ( ev != NULL ) ? ev->type : EVAR_STRING;
				idStr desc = FGD_CleanString( ( ev != NULL ) ? ev->desc.c_str() : "" );
				const idStr value = FGD_CleanString( kv->GetValue() );

				// a value equal to the description was filled in from the editor var itself, it is no default
				const bool hasDefault = ( !value.IsEmpty() && desc.Icmp( value ) != 0 );

				const char* typeName;
				int valueType;	//puncho - P2b.2.4 (review): the default's schemaKeyType_t, for FGD_WriteDefault
				switch( evarType )
				{
					case EVAR_INT :
						typeName = "integer";
						valueType = SCHEMA_KEY_INTEGER;
						break;

					case EVAR_FLOAT :
						typeName = "float";
						valueType = SCHEMA_KEY_FLOAT;
						break;

					case EVAR_BOOL :
						typeName = "choices";
						valueType = SCHEMA_KEY_BOOL;
						break;

					case EVAR_COLOR :
						typeName = "color1";
						valueType = SCHEMA_KEY_STRING;
						break;

					case EVAR_MATERIAL :
					case EVAR_MODEL :
					case EVAR_GUI :
					case EVAR_SOUND :
					case EVAR_STRING :
					default:
						typeName = "string";
						valueType = SCHEMA_KEY_STRING;
						break;
				}

				const char* linkType = linkClass ? FGD_LinkType( cleanKey ) : NULL;
				if( linkType != NULL )
				{
					const bool nameKey = ( cleanKey.Cmp( "name" ) == 0 );

					evarType = EVAR_STRING;
					typeName = linkType;
					valueType = SCHEMA_KEY_STRING;
					if( desc.IsEmpty() )
					{
						if( nameKey )
						{
							desc = FGD_NAME_DESC;
						}
						else if( cleanKey.CmpPrefix( "target" ) == 0 )
						{
							desc = FGD_TARGET_DESC;
						}
						else
						{
							desc = FGD_LINK_DESC;
						}
					}
				}

				// the spawnclass comes from the entityDef and must not be edited; so do dmapOnly and mapOnlyKind,
				// whose map values are never read (idDeclEntityDef::IsMapOnlyClass and idMapLandmarks::MapOnlyKind
				// read the def)
				const char* readOnly = ( cleanKey.Icmp( "spawnclass" ) == 0 || cleanKey.Icmp( "dmapOnly" ) == 0 || cleanKey.Icmp( "mapOnlyKind" ) == 0 ) ? " readonly" : "";

				file->Printf( "\t%s(%s)%s : \"%s\"", cleanKey.c_str(), typeName, readOnly, desc.c_str() );

				if( hasDefault )
				{
					FGD_WriteDefault( file, valueType, value.c_str() );	//puncho - P2b.2.4 (review): the schema block's rule too
				}
				else if( isLightClass && cleanKey.Icmp( "_color" ) == 0 )
				{
					file->Printf( " : \"6 6 6\"" );
				}

				file->Printf( "%s", ( evarType == EVAR_BOOL ) ? FGD_BOOL_CHOICES : "\n" );
				emitted.Set( cleanKey, "" );
			}

			if( linkClass )
			{
				FGD_WriteLinkProperties( file, emitted.FindKey( "name" ) != NULL, emitted.FindKey( "target" ) != NULL );
				emitted.Set( "name", "" );
				emitted.Set( "target", "" );
			}

			//puncho start - P2b.2.4: the schema keys (K9): K( class ) less the standing rows with no FGD text, the keys dictToWrite
			// holds, the keys printed above, the keys base()'s chain prints already as a def value or an editor var, and the
			// (key, default) pairs of K( baseDecl ), which TrenchBroom inherits through base(); a key whose default changes
			// below the base is written again. Keys compare ignoring case, as FindKey does.
			idList<fgdSchemaKey_t> schemaKeys;
			idList<fgdSchemaKey_t> baseSchemaKeys;
			FGD_CollectSchemaKeys( decl, schemaKeys );
			if( baseDecl != NULL )
			{
				FGD_CollectSchemaKeys( baseDecl, baseSchemaKeys );
			}
			for( int i = 0; i < schemaKeys.Num(); i++ )
			{
				const schemaKey_t* row = schemaKeys[ i ].row;
				if( row->editor == NULL || dictToWrite.FindKey( row->key ) != NULL || emitted.FindKey( row->key ) != NULL )
				{
					continue;
				}

				bool inherited = ( FGD_FindInheritedKey( baseDecl, row->key ) != NULL );
				for( int j = 0; j < baseEvars.Num() && !inherited; j++ )
				{
					inherited = ( baseEvars[ j ].name.Icmp( row->key ) == 0 );
				}

				for( int j = 0; j < baseSchemaKeys.Num() && !inherited; j++ )
				{
					const schemaKey_t* baseRow = baseSchemaKeys[ j ].row;
					if( idStr::Icmp( baseRow->key, row->key ) == 0 )
					{
						inherited = ( baseRow->editor != NULL && FGD_IsSameDefault( baseRow->defaultValue, row->defaultValue ) );
						break;
					}
				}

				if( inherited )
				{
					continue;
				}

				// the row's DEFAULT, none for NODEF: a key the def chain sets never reaches here, since dictToWrite (the decl
				// and the ancestors folded into it) or base()'s chain prints it with the def's value (Q14)
				const char* value = ( row->defaultValue != NULL ) ? row->defaultValue : "";
				file->Printf( "\t%s(%s) : \"%s\"", row->key, FGD_SCHEMA_TYPES[ row->type ], FGD_CleanString( row->editor ).c_str() );
				FGD_WriteDefault( file, row->type, FGD_CleanString( value ).c_str() );
				file->Printf( "%s", ( row->type == SCHEMA_KEY_BOOL ) ? FGD_BOOL_CHOICES : "\n" );
				emitted.Set( row->key, "" );
				totalSchemaKeysCount++;
			}
			//puncho end

			// the keys the engine reads for a light, each unless a line above printed it, so a key the class declares
			// keeps that declaration
			if( isLightClass )
			{
				for( int i = 0; i < FGD_NUM_LIGHT_KEYS; i++ )
				{
					const fgdLightKey_t& lightKey = FGD_LIGHT_KEYS[ i ];
					if( emitted.FindKey( lightKey.key ) != NULL )
					{
						continue;
					}

					file->Printf( "\t%s(%s) : \"%s\"", lightKey.key, lightKey.type, lightKey.desc );

					if( lightKey.defaultValue != NULL )
					{
						// as for the editor vars: a whole number unquoted, a decimal or a word quoted. Not FGD_WriteDefault:
						// emit_falloff and emit_pattern are choices keys whose defaults are words, which it prints for a
						// string only, and the table carries the FGD type name, not a value type
						if( idStr::Icmp( lightKey.type, "string" ) != 0 && FGD_IsNumber( lightKey.defaultValue ) && idStr::FindChar( lightKey.defaultValue, '.' ) == -1 )
						{
							file->Printf( " : %s", lightKey.defaultValue );
						}
						else
						{
							file->Printf( " : \"%s\"", lightKey.defaultValue );
						}
					}

					file->Printf( "%s", ( lightKey.choices != NULL ) ? lightKey.choices : "\n" );
					emitted.Set( lightKey.key, "" );
				}
			}

			file->Printf( "]\n\n" );


		}

		file->Flush();

		common->Printf( "\nData written to %s\n", fgdFileName.c_str() );
		common->Printf( "----------------------------\n" );
		common->Printf( "Wrote %d Entities.\n", totalEntitiesCount );
		common->Printf( "Wrote %d Models.\n", totalModelsCount );
		common->Printf( "Wrote %d Schema Keys.\n", totalSchemaKeysCount );	//puncho - P2b.2.4

	}

	//puncho start - P2b.2.4: the schema drift (K9, Q14), never an error. Per decl exported to any file, over K( decl ):
	// "decl<TAB>key<TAB>override "D1" "D2" ..." for a key whose rows differ in type or DEFAULT inside the spawnclass's chain,
	// every row's DEFAULT in chain order (NODEF unquoted), and "decl<TAB>key<TAB>schema "D" def "V"" when the def sets the
	// key to a value other than the standing row's DEFAULT (the def's value is the one spawned); numbers compare as
	// numbers, anything else as text. A standing NOEDIT row over an ancestor's row with FGD text is a warning here, once
	// per decl: the walk drops that line from the class's FGD block
	{
		idStrList driftLines;
		idList<fgdSchemaKey_t> schemaKeys;
		for( int d = 0; d < count; d++ )
		{
			const idDeclEntityDef* decl = defsSorted[ d ];

			bool exported = false;
			for( int f = 0; f < filenames.Num() && !exported; f++ )
			{
				exported = FGD_IsExported( decl, f, ignoreList );
			}

			if( !exported )
			{
				continue;
			}

			FGD_CollectSchemaKeys( decl, schemaKeys );
			for( int i = 0; i < schemaKeys.Num(); i++ )
			{
				const fgdSchemaKey_t& key = schemaKeys[ i ];
				if( key.overridden )
				{
					driftLines.Append( va( "%s\t%s\toverride%s", decl->GetName(), key.row->key, key.defaults.c_str() ) );
				}

				if( key.hidesEdited )
				{
					common->Warning( "entityDef '%s': a NOEDIT row of '%s' hides the FGD line of an ancestor class's row", decl->GetName(), key.row->key );
				}

				const idKeyValue* defKv = FGD_FindInheritedKey( decl, key.row->key );
				if( key.row->defaultValue == NULL || defKv == NULL )
				{
					continue;
				}

				const char* defValue = defKv->GetValue().c_str();
				const char* rowDefault = key.row->defaultValue;
				const bool differ = ( FGD_IsNumber( defValue ) && FGD_IsNumber( rowDefault ) ) ?
									( atof( defValue ) != atof( rowDefault ) ) : ( idStr::Cmp( defValue, rowDefault ) != 0 );
				if( differ )
				{
					driftLines.Append( va( "%s\t%s\tschema \"%s\" def \"%s\"", decl->GetName(), key.row->key, rowDefault, defValue ) );
				}
			}
		}

		// by decl, then key: the tab sorts below every character of a name
		driftLines.SortWithTemplate( idSort_Str() );

		const char* driftFileName = "_tb/fgd/schema-drift.txt";
		idFileLocal driftFile( fileSystem->OpenFileWrite( driftFileName, "fs_basepath" ) );
		if( driftFile == NULL )
		{
			common->Warning( "Failed to write the schema drift to %s", driftFileName );
		}
		else
		{
			for( int i = 0; i < driftLines.Num(); i++ )
			{
				driftFile->Printf( "%s\n", driftLines[ i ].c_str() );
			}
			common->Printf( "Wrote %d Schema Drift Lines to %s.\n", driftLines.Num(), driftFileName );
		}
	}
	//puncho end

	com_editors &= ~EDITOR_EXPORTDEFS;

	if( exportModels )
	{
		postLoadExportModels.SetBool( false );
	}

	// Export parsing omits inheritance, so do not return to a running map.
	common->Printf( "FGD export complete; shutting down for a clean restart.\n" );
	cmdSystem->BufferCommandText( CMD_EXEC_INSERT, "quit\n" );
}
// RB end

#endif // #if !defined( DMAP )
