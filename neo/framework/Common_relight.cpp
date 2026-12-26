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

// TRACK J ( WP-J22 ): the retail maps' lights as emitters. relightMap writes maps/<map>_relight.map, a merge-only patch that
// g_relight 1 merges at load ( idMapFile::Parse ), from the map merged with its _extra_ents and the table
// maps/relight_images.txt. Every light of the map ends as one of these forms ( picture-2026-11-25/sections/08-retail-maps.md,
// design 2, and the owner's rows 341, 345 ):
//   fog       a fog light: no key ( WP-J23 draws it )
//   picture   a pattern or soft image, two stages with different images or unconditioned, a parallel frame: emitter 1, emit_texture 2,
//             drawn as the texture light it was ( WP-J26 )
//   omni      a plain point light: unshadowed, the bulb at the box's centre and the box kept; shadowed, the bulb kept at the lamp,
//             each radius grown by the bulb's offset on its axis, the reach fit at the nearest tabled offset ( row 345 ( d ) )
//   spot      a plain projected light: the light editor's spot ( EM_FromTextureLight ), a smooth fade from a share of its range
//   glare     a blend light ( fogs/glare ): an unshadowed omni without specular, the box kept, its image's centred curve
//   ambient   an ambient light: the same
// A plain, glare or ambient light takes emit_texture 1 ( the old material's colour through the curve ) when its material's colour
// can change or it can be swapped or broken, else 0. A glare or ambient material that animates is refused at 1 ( WP-J26 ), so it
// takes its colour-only copy relight/<name> from materials/relight.mtr.

#include "precompiled.h"
#pragma hdrstop

static const char* const RELIGHT_TABLE = "maps/relight_images.txt";

enum relightImageClass_t
{
	RIC_PLAIN,
	RIC_SOFT,
	RIC_PATTERN,
	RIC_NOTFOUND
};

enum relightForm_t
{
	RF_FOG,
	RF_ALREADY,
	RF_PICTURE,
	RF_OMNI,
	RF_SPOT,
	RF_GLARE,
	RF_AMBIENT,
	RF_LEFT,		// left a texture light, warned: incomplete frustum keys, or a projected glare or ambient light
	RF_COUNT
};

static const char* const relightFormNames[ RF_COUNT ] = { "fog", "already", "picture", "omni", "spot", "glare", "ambient", "left" };

static const int RELIGHT_OFFSETS = 3;
static const float relightOffsets[ RELIGHT_OFFSETS ] = { 0.0f, 0.375f, 0.75f };

struct relightCurve_t
{
	idStr	falloff;		// an emit_falloff name
	float	k;				// the curve's sharpness over the range: emit_size = range / k
	float	factor;			// folded into _color
	bool	valid;
};

struct relightImage_t
{
	idStr			name;
	int				imageClass;	// relightImageClass_t
	relightCurve_t	centred;
	relightCurve_t	offset[ RELIGHT_OFFSETS ];
};

struct relightMaterialFactor_t
{
	idStr	name;
	float	factor;
};

struct relightTable_t
{
	idList<relightImage_t>			images;
	idList<relightMaterialFactor_t>	materials;
	float							spotFactor;
	float							spotStart;
};

/*
================
RL_ImageName

The image a stage projects, named as the table names it: the innermost path of the image's name ( "makeintensity( lights/x )" ),
lower case, without an image extension. The same rule as the inventory's image_of
================
*/
static idStr RL_ImageName( const char* imageName )
{
	idStr name = imageName;
	name.ToLower();
	name.BackSlashesToSlashes();
	idStrList tokens;
	idStr current;
	for( int i = 0; i <= name.Length(); i++ )
	{
		const char c = ( i < name.Length() ) ? name[i] : '\0';
		if( ( c >= 'a' && c <= 'z' ) || ( c >= '0' && c <= '9' ) || c == '_' || c == '/' || c == '.' || c == '-' )
		{
			current.Append( c );
		}
		else if( current.Length() )
		{
			tokens.Append( current );
			current.Clear();
		}
	}
	idStr pick;
	for( int i = 0; i < tokens.Num() && pick.IsEmpty(); i++ )
	{
		if( tokens[i].Find( '/' ) >= 0 || tokens[i][0] == '_' )
		{
			pick = tokens[i];
		}
	}
	if( pick.IsEmpty() && tokens.Num() )
	{
		pick = tokens[ tokens.Num() - 1 ];
	}
	const char* exts[] = { ".tga", ".png", ".jpg", ".dds" };
	for( int i = 0; i < 4; i++ )
	{
		if( pick.Length() > 4 && idStr::Icmp( pick.c_str() + pick.Length() - 4, exts[i] ) == 0 )
		{
			pick.CapLength( pick.Length() - 4 );
			break;
		}
	}
	return pick;
}

/*
================
RL_ParseCurve
================
*/
static bool RL_ParseCurve( idLexer& src, relightCurve_t& curve )
{
	idToken token;
	if( !src.ReadToken( &token ) )
	{
		return false;
	}
	curve.falloff = token;
	if( curve.falloff != "linear" && curve.falloff != "smooth" && curve.falloff != "exponential" && curve.falloff != "invsquare_clamped" && curve.falloff != "invsquare" )
	{
		src.Warning( "relight table: curve '%s' is not linear, smooth, exponential, invsquare_clamped or invsquare", token.c_str() );
		return false;
	}
	curve.k = src.ParseFloat();
	curve.factor = src.ParseFloat();
	curve.valid = true;
	return true;
}

/*
================
RL_LoadTable
================
*/
static bool RL_LoadTable( relightTable_t& table )
{
	table.images.Clear();
	table.materials.Clear();
	table.spotFactor = 1.0f;
	table.spotStart = 0.75f;

	idLexer src( LEXFL_NOSTRINGCONCAT | LEXFL_ALLOWPATHNAMES | LEXFL_NOSTRINGESCAPECHARS );
	if( !src.LoadFile( RELIGHT_TABLE ) )
	{
		common->Warning( "relightMap: no %s", RELIGHT_TABLE );
		return false;
	}
	idToken token;
	relightImage_t* image = NULL;
	while( src.ReadToken( &token ) )
	{
		if( token == "image" )
		{
			relightImage_t& entry = table.images.Alloc();
			entry.centred.k = 0.0f;
			entry.centred.factor = 1.0f;
			entry.centred.valid = false;
			for( int i = 0; i < RELIGHT_OFFSETS; i++ )
			{
				entry.offset[i].k = 0.0f;
				entry.offset[i].factor = 1.0f;
				entry.offset[i].valid = false;
			}
			src.ReadToken( &token );
			entry.name = token;
			entry.name.ToLower();
			src.ReadToken( &token );
			entry.imageClass = ( token == "plain" ) ? RIC_PLAIN : ( token == "soft" ) ? RIC_SOFT : ( token == "notfound" ) ? RIC_NOTFOUND : RIC_PATTERN;
			src.ParseFloat();	// the measure
			image = &entry;
		}
		else if( token == "centred" && image != NULL )
		{
			if( !RL_ParseCurve( src, image->centred ) )
			{
				return false;
			}
		}
		else if( token == "offset" && image != NULL )
		{
			const float offset = src.ParseFloat();
			int bin = -1;
			for( int i = 0; i < RELIGHT_OFFSETS; i++ )
			{
				if( idMath::Fabs( offset - relightOffsets[i] ) < 0.001f )
				{
					bin = i;
				}
			}
			if( bin < 0 )
			{
				src.Warning( "relight table: offset %g is not 0, 0.375 or 0.75", offset );
				return false;
			}
			if( !RL_ParseCurve( src, image->offset[ bin ] ) )
			{
				return false;
			}
		}
		else if( token == "material" )
		{
			image = NULL;
			relightMaterialFactor_t& entry = table.materials.Alloc();
			src.ReadToken( &token );
			entry.name = token;
			entry.name.ToLower();
			src.ExpectTokenString( "factor" );
			entry.factor = src.ParseFloat();
		}
		else if( token == "spot" )
		{
			image = NULL;
			src.ExpectTokenString( "factor" );
			table.spotFactor = src.ParseFloat();
			src.ExpectTokenString( "start" );
			table.spotStart = idMath::ClampFloat( 0.0f, 0.99f, src.ParseFloat() );
		}
		else
		{
			src.Warning( "relight table: unexpected '%s'", token.c_str() );
			return false;
		}
	}
	return true;
}

static const relightImage_t* RL_FindImage( const relightTable_t& table, const char* name )
{
	for( int i = 0; i < table.images.Num(); i++ )
	{
		if( table.images[i].name.Icmp( name ) == 0 )
		{
			return &table.images[i];
		}
	}
	return NULL;
}

// an image's class by the table; an image the table does not hold is a pattern ( the design: drawn as it was )
static int RL_ImageClass( const relightTable_t& table, const char* name )
{
	const relightImage_t* image = RL_FindImage( table, name );
	return ( image != NULL ) ? image->imageClass : RIC_PATTERN;
}

// the curve a plain image gives, or lights/squarelight1's ( the parse's default image ) when it has none
static const relightCurve_t& RL_Curve( const relightTable_t& table, const char* name, int bin )
{
	static relightCurve_t none = { "smooth", 0.0f, 1.0f, true };
	const relightImage_t* image = RL_FindImage( table, name );
	const relightCurve_t* curve = ( image == NULL ) ? NULL : ( bin < 0 ) ? &image->centred : &image->offset[ bin ];
	if( curve == NULL || !curve->valid )
	{
		image = RL_FindImage( table, "lights/squarelight1" );
		curve = ( image == NULL ) ? NULL : ( bin < 0 ) ? &image->centred : &image->offset[ bin ];
	}
	return ( curve != NULL && curve->valid ) ? *curve : none;
}

static float RL_MaterialFactor( const relightTable_t& table, const char* name )
{
	for( int i = 0; i < table.materials.Num(); i++ )
	{
		if( table.materials[i].name.Icmp( name ) == 0 )
		{
			return table.materials[i].factor;
		}
	}
	return 1.0f;
}

/*
================
RL_Number

A float as short text: four decimals at most ( six for a rotation's entries ), trailing zeros dropped
================
*/
static idStr RL_Number( float v, int decimals = 4 )
{
	idStr s = va( "%.*f", decimals, v );
	while( s.Length() > 1 && s[ s.Length() - 1 ] == '0' )
	{
		s.CapLength( s.Length() - 1 );
	}
	if( s.Length() > 1 && s[ s.Length() - 1 ] == '.' )
	{
		s.CapLength( s.Length() - 1 );
	}
	if( s == "-0" )
	{
		s = "0";
	}
	return s;
}

static idStr RL_Vector( const idVec3& v )
{
	return idStr( RL_Number( v.x ) ) + " " + RL_Number( v.y ) + " " + RL_Number( v.z );
}

/*
================
RL_StripComments
================
*/
static void RL_StripComments( idStr& text )
{
	idStr out;
	for( int i = 0; i < text.Length(); i++ )
	{
		if( text[i] == '/' && i + 1 < text.Length() && text[i + 1] == '/' )
		{
			while( i < text.Length() && text[i] != '\n' )
			{
				i++;
			}
		}
		else if( text[i] == '/' && i + 1 < text.Length() && text[i + 1] == '*' )
		{
			i += 2;
			while( i + 1 < text.Length() && !( text[i] == '*' && text[i + 1] == '/' ) )
			{
				i++;
			}
			i++;
			out.Append( ' ' );	// a block comment parts two tokens
			continue;
		}
		else if( text[i] == '"' )
		{
			// a quoted string is copied whole: a "//" inside it is no comment
			out.Append( text[i++] );
			while( i < text.Length() && text[i] != '"' && text[i] != '\n' )
			{
				out.Append( text[i++] );
			}
		}
		if( i < text.Length() )
		{
			out.Append( text[i] );
		}
	}
	text = out;
}

static bool RL_AppendFile( const char* path, idStr& text )
{
	void* buffer = NULL;
	const int length = fileSystem->ReadFile( path, &buffer );
	if( length <= 0 || buffer == NULL )
	{
		if( buffer != NULL )
		{
			fileSystem->FreeFile( buffer );	// an empty file still holds a buffer
		}
		return false;
	}
	idStr part( ( const char* )buffer );
	fileSystem->FreeFile( buffer );
	RL_StripComments( part );
	text += part;
	text += "\n";
	return true;
}

/*
================
RL_SetShaderNames

The lights a map's scripts call setShader on: "$name.setShader" in the map's own script and in each script under script/ whose
namespace the worldspawn's "call" names ( the inventory's reading ). At emit_texture 0 setShader does nothing, so such a light
takes 1
================
*/
static void RL_SetShaderNames( const char* mapPath, const idMapFile& map, idStrList& names )
{
	idStr text;
	idStr scriptPath = mapPath;
	scriptPath.SetFileExtension( ".script" );
	RL_AppendFile( scriptPath, text );

	const idDict& world = map.GetEntity( 0 )->epairs;
	idStr call = world.GetString( "call" );
	const int colons = call.Find( "::" );
	if( colons > 0 )
	{
		idStr nameSpace = call.Left( colons );
		idFileList* files = fileSystem->ListFiles( "script", ".script", true );
		for( int i = 0; i < files->GetNumFiles(); i++ )
		{
			idStr path = va( "script/%s", files->GetFile( i ) );
			idStr part;
			if( !RL_AppendFile( path, part ) )
			{
				continue;
			}
			// "namespace <ns>" as a whole word
			for( int at = part.Find( "namespace" ); at >= 0; at = part.Find( "namespace", true, at + 9 ) )
			{
				int p = at + 9;
				while( p < part.Length() && ( part[p] == ' ' || part[p] == '\t' || part[p] == '\r' || part[p] == '\n' ) )
				{
					p++;
				}
				if( idStr::Cmpn( part.c_str() + p, nameSpace.c_str(), nameSpace.Length() ) == 0 )
				{
					const char after = part[ p + nameSpace.Length() ];
					if( !( ( after >= 'a' && after <= 'z' ) || ( after >= 'A' && after <= 'Z' ) || ( after >= '0' && after <= '9' ) || after == '_' ) )
					{
						text += part;
						break;
					}
				}
			}
		}
		fileSystem->FreeFileList( files );
	}

	// "$name . method"
	for( int i = 0; i < text.Length(); i++ )
	{
		if( text[i] != '$' )
		{
			continue;
		}
		int p = i + 1;
		idStr name;
		while( p < text.Length() && ( idStr::CharIsAlpha( text[p] ) || idStr::CharIsNumeric( text[p] ) || text[p] == '_' ) )
		{
			name.Append( text[p++] );
		}
		while( p < text.Length() && ( text[p] == ' ' || text[p] == '\t' || text[p] == '\r' || text[p] == '\n' ) )
		{
			p++;
		}
		if( name.IsEmpty() || p >= text.Length() || text[p] != '.' )
		{
			continue;
		}
		p++;
		while( p < text.Length() && ( text[p] == ' ' || text[p] == '\t' || text[p] == '\r' || text[p] == '\n' ) )
		{
			p++;
		}
		if( idStr::Cmpn( text.c_str() + p, "setShader", 9 ) == 0 && !( idStr::CharIsAlpha( text[p + 9] ) || idStr::CharIsNumeric( text[p + 9] ) || text[p + 9] == '_' ) )
		{
			name.ToLower();		// entity names match without case ( idMapFile::FindEntity )
			names.AddUnique( name );
		}
	}
}

/*
================
RL_ColourMode

emit_texture 1 when the old material's colour is not the light's _color alone: it changes with time, a sound or a global parm
( LightStrengthVaries ), a stage has a condition, there is more than one stage, a stage's colour is not plain "colored"; or the
light can be swapped ( mat_demonic, mtr_broken, a script's setShader ) or broken ( health, break ), which at 0 would leave it dark
or unchanged where the texture light took its broken or swapped material
================
*/
static int RL_ColourMode( const idMaterial* material, const idDict& args, const idStrList& setShaderNames )
{
	if( material->LightStrengthVaries() != 0 || material->GetNumStages() > 1 )
	{
		return 1;
	}
	for( int i = 0; i < material->GetNumStages(); i++ )
	{
		const shaderStage_t* stage = material->GetStage( i );
		if( material->StageHasCondition( i ) )
		{
			return 1;
		}
		for( int c = 0; c < 3; c++ )
		{
			if( stage->color.registers[c] != EXP_REG_PARM0 + c )
			{
				return 1;
			}
		}
	}
	if( args.GetString( "mat_demonic" )[0] != '\0' || args.GetString( "mtr_broken" )[0] != '\0' )
	{
		return 1;
	}
	if( args.GetInt( "health" ) > 0 || args.GetBool( "break" ) )
	{
		return 1;
	}
	idStr lowerName = args.GetString( "name" );
	lowerName.ToLower();
	if( setShaderNames.FindIndex( lowerName ) >= 0 )
	{
		return 1;
	}
	// a spectrum light at 0 would lose its spectrum with its material ( Neon's design read B6 )
	if( material->Spectrum() != 0 )
	{
		return 1;
	}
	return 0;
}

// the curve and the box's range written as emitter keys
static void RL_WriteCurve( idDict& out, const relightCurve_t& curve, float range )
{
	out.Set( "emit_falloff", curve.falloff );
	out.Set( "emit_clamp", ( curve.falloff == "invsquare" ) ? "0" : "1" );
	out.Set( "emit_size", RL_Number( ( curve.k > 0.0f ) ? Max( range / curve.k, 1.0f ) : Max( range, 1.0f ) ) );
	out.Set( "emit_start", "0" );
	out.Set( "emit_auto_range", "0" );
}

static void RL_WriteColour( idDict& out, const idDict& args, const renderLight_t& light, float factor )
{
	const idVec3 colour( light.shaderParms[ SHADERPARM_RED ], light.shaderParms[ SHADERPARM_GREEN ], light.shaderParms[ SHADERPARM_BLUE ] );
	out.Set( "_color", RL_Vector( colour * factor ) );
	idVec3 demonic;
	if( args.GetVector( "color_demonic", "", demonic ) )
	{
		out.Set( "color_demonic", RL_Vector( demonic * factor ) );
	}
}

/*
================
RL_ConvertLight

One light's form, mode and patch keys ( out: no "name", which the caller writes first )
================
*/
static int RL_ConvertLight( const relightTable_t& table, const idDict& args, const idStrList& setShaderNames, idDict& out, int& mode, idStr& note )
{
	out.Clear();
	mode = 0;
	if( args.GetBool( "emitter" ) )
	{
		return RF_ALREADY;
	}
	// a light with some of the three frustum vectors returns from the game's parse before its material ( "bad target info" )
	const int frustumKeys = ( args.FindKey( "light_target" ) != NULL ) + ( args.FindKey( "light_up" ) != NULL ) + ( args.FindKey( "light_right" ) != NULL );
	if( frustumKeys != 0 && frustumKeys != 3 )
	{
		note = "incomplete frustum keys ( bad target info ): left a texture light";
		return RF_LEFT;
	}
	if( args.GetInt( "style", "-1" ) >= 0 )
	{
		note = "a style key, which an emitter at 0 or 1 does not play";
	}

	renderLight_t light;
	gameEdit->ParseSpawnArgsToRenderLight( &args, &light );
	// a texture that does not resolve is drawn today with its kind's default ( R_DeriveLightData )
	const idMaterial* material = light.shader;
	if( material == NULL )
	{
		material = declManager->FindMaterial( light.pointLight ? "lights/defaultPointLight" : "lights/defaultProjectedLight" );
		note = "default material";
	}

	if( material->IsFogLight() )
	{
		return RF_FOG;
	}

	idStr firstImage;
	if( material->GetNumStages() > 0 && material->GetStage( 0 )->texture.image != NULL )
	{
		firstImage = RL_ImageName( material->GetStage( 0 )->texture.image->GetName() );
	}

	if( material->IsBlendLight() || material->IsAmbientLight() )
	{
		const int form = material->IsBlendLight() ? RF_GLARE : RF_AMBIENT;
		if( !light.pointLight )
		{
			// at 2 the blend or ambient material is refused ( WP-J26 ), and no omni form fits a frustum
			note = "a projected glare or ambient light: left a texture light";
			return RF_LEFT;
		}
		// what an emitter at 0 cannot carry for such a light ( its material is refused at 1 ): said, not converted
		idStr lowerName = args.GetString( "name" );
		lowerName.ToLower();
		if( args.GetString( "mat_demonic" )[0] != '\0' || args.GetString( "mtr_broken" )[0] != '\0' || args.GetInt( "health" ) > 0 || args.GetBool( "break" ) ||
				setShaderNames.FindIndex( lowerName ) >= 0 )
		{
			common->Warning( "relightMap: light '%s': a glare or ambient light that a material swap or a break changes; as an emitter the swap or the break's material is lost", args.GetString( "name" ) );
		}
		if( material->LightStrengthVaries() != 0 )
		{
			// WP-J26 refuses a blend or ambient material at 1: its colour-only copy
			idStr copy = material->GetName();
			copy.StripPath();
			copy = idStr( "relight/" ) + copy;
			if( declManager->FindType( DECL_MATERIAL, copy, false ) != NULL )
			{
				mode = 1;
				out.Set( "texture", copy );
			}
			else
			{
				common->Warning( "relightMap: light '%s': %s animates but has no copy %s in materials/relight.mtr; its colour stays steady", args.GetString( "name" ), material->GetName(), copy.c_str() );
			}
		}
		out.Set( "emitter", "1" );
		out.Set( "emit_shape", "omni" );
		if( mode != 0 )
		{
			out.Set( "emit_texture", "1" );
		}
		const idVec3 glareRadius( Max( light.lightRadius.x, 1.0f ), Max( light.lightRadius.y, 1.0f ), Max( light.lightRadius.z, 1.0f ) );
		out.Set( "light_center", "0 0 0" );
		out.Set( "light_radius", RL_Vector( glareRadius ) );
		// Keep glare/ambient fill boxes soft and clamped so walking through their center never explodes viewmodels to 64x.
		out.Set( "emit_falloff", "invsquare_clamped" );
		out.Set( "emit_clamp", "1" );
		out.Set( "emit_size", RL_Number( Max( EM_Range( glareRadius ), 1.0f ) ) );
		out.Set( "emit_start", "0" );
		out.Set( "emit_auto_range", "0" );
		out.Set( "noshadows", "1" );
		out.Set( "nospecular", "1" );
		RL_WriteColour( out, args, light, RL_MaterialFactor( table, material->GetName() ) );
		return form;
	}

	// the picture test: every stage's image, the worst class among them
	idStrList images;
	int worst = RIC_PLAIN;
	bool anyCondition = false;
	for( int i = 0; i < material->GetNumStages(); i++ )
	{
		const shaderStage_t* stage = material->GetStage( i );
		anyCondition = anyCondition || material->StageHasCondition( i );
		if( stage->texture.cinematic != NULL )
		{
			// a video is a picture whatever its frames look like
			images.Append( "( cinematic )" );
			continue;
		}
		if( stage->texture.image == NULL )
		{
			continue;
		}
		images.Append( RL_ImageName( stage->texture.image->GetName() ) );
	}
	if( images.Num() == 0 )
	{
		worst = RIC_NOTFOUND;
	}
	bool picture = false, soft = false, notFound = false;
	for( int i = 0; i < images.Num(); i++ )
	{
		const int c = RL_ImageClass( table, images[i] );
		picture = picture || ( c == RIC_PATTERN );
		soft = soft || ( c == RIC_SOFT );
		notFound = notFound || ( c == RIC_NOTFOUND );
	}
	worst = picture ? RIC_PATTERN : soft ? RIC_SOFT : ( notFound || worst == RIC_NOTFOUND ) ? RIC_NOTFOUND : RIC_PLAIN;
	const bool pictureImage = ( worst == RIC_PATTERN || worst == RIC_SOFT );

	bool isPicture = false;
	if( light.parallel )
	{
		isPicture = true;
		note = "parallel";
	}
	else if( material->GetNumStages() > 1 )
	{
		bool sameImage = images.Num() > 0;
		for( int i = 1; i < images.Num(); i++ )
		{
			sameImage = sameImage && ( images[i].Icmp( images[0] ) == 0 );
		}
		const bool conditionedOne = sameImage && anyCondition;
		isPicture = !conditionedOne || pictureImage;
		note = conditionedOne ? "conditioned" : "stages";
	}
	else
	{
		isPicture = pictureImage;
	}
	if( isPicture )
	{
		out.Set( "emitter", "1" );
		out.Set( "emit_texture", "2" );
		mode = 2;
		return RF_PICTURE;
	}

	mode = RL_ColourMode( material, args, setShaderNames );
	// a material's own noShadows ( LightCastsShadows ) is lost at emit_texture 0, where the material is lights/defaultPointLight:
	// the key carries it
	const bool unshadowed = light.noShadows || !material->LightCastsShadows() || material->Spectrum() != 0;	// a spectrum light never shadows ( RenderWorld.cpp )
	if( mode == 0 && unshadowed && !light.noShadows )
	{
		out.Set( "noshadows", "1" );
		note += note.Length() ? ", " : "";
		note += "the material's noShadows as a key";
	}
	const bool projected = !light.pointLight;
	if( projected )
	{
		const bool explicitStartEnd = ( args.FindKey( "light_start" ) != NULL || args.FindKey( "light_end" ) != NULL );
		emitterFrustumSpot_t spot;
		if( EM_FromTextureLight( light.target, light.right, light.up, light.start, light.end, explicitStartEnd, spot ) )
		{
			const idMat3 axis = spot.beamFrame * light.axis;
			const float range = Max( spot.range, 24.0f );
			out.Set( "emitter", "1" );
			out.Set( "emit_shape", "spot" );
			if( mode != 0 )
			{
				out.Set( "emit_texture", "1" );
			}
			idStr rotation;
			for( int i = 0; i < 9; i++ )
			{
				rotation += ( i > 0 ) ? " " : "";
				rotation += RL_Number( axis[ i / 3 ][ i % 3 ], 6 );
			}
			out.Set( "light_rotation", rotation );
			out.Set( "light_radius", RL_Vector( idVec3( range, range, range ) ) );
			out.Set( "emit_cone", idStr( RL_Number( idMath::ClampFloat( 1.0f, 120.0f, spot.coneH ) ) ) + " " + RL_Number( idMath::ClampFloat( 1.0f, 120.0f, spot.coneV ) ) );
			out.Set( "emit_falloff", "invsquare" );
			out.Set( "emit_clamp", "0" );
			out.Set( "emit_size", RL_Number( Max( range * 0.25f, 1.0f ) ) );
			out.Set( "emit_start", "0" );
			out.Set( "emit_auto_range", "0" );
			RL_WriteColour( out, args, light, table.spotFactor );
			return RF_SPOT;
		}
		note = "projected without a beam: an omni";
	}

	// a plain point light ( row 345 ( d ) )
	out.Set( "emitter", "1" );
	out.Set( "emit_shape", "omni" );
	if( mode != 0 )
	{
		out.Set( "emit_texture", "1" );
	}
	const idVec3 radius( Max( light.lightRadius.x, 1.0f ), Max( light.lightRadius.y, 1.0f ), Max( light.lightRadius.z, 1.0f ) );
	idVec3 centre = light.lightCenter;
	const bool attached = ( args.GetString( "model" )[0] != '\0' ) || ( args.GetString( "bind" )[0] != '\0' );
	bool snapped = false;
	if( !projected && args.GetString( "bindToJoint" )[0] != '\0'
			&& args.GetString( "model" )[0] != '\0'
			&& idStr::Icmp( args.GetString( "model" ), args.GetString( "name" ) ) == 0 )
	{
		idVec3 entOrigin;
		args.GetVector( "origin", "0 0 0", entOrigin );
		const idVec3 bulb = light.origin + light.axis * centre;
		if( ( light.origin - entOrigin ).Length() > 128.0f && ( bulb - entOrigin ).Length() > 32.0f )
		{
			idVec3 snapTarget = entOrigin;
			snapTarget.z = idMath::ClampFloat( entOrigin.z - 32.0f, entOrigin.z, bulb.z );
			centre = ( snapTarget - light.origin ) * light.axis.Transpose();
			snapped = true;
			note += note.Length() ? ", " : "";
			note += "snapped light_center to bindToJoint flare origin";
		}
	}
	float offset = 0.0f;
	for( int i = 0; i < 3; i++ )
	{
		offset = Max( offset, idMath::Fabs( centre[i] ) / radius[i] );
	}
	const bool preserveCentre = ( !projected ) && ( !unshadowed || snapped || ( attached && centre.LengthSqr() > 0.25f && offset < 1.0f ) );
	if( !preserveCentre )
	{
		// ( c ): the bulb at the box's centre, the box kept, the centred curve
		const relightCurve_t& curve = RL_Curve( table, firstImage, -1 );
		out.Set( "light_center", "0 0 0" );
		out.Set( "light_radius", RL_Vector( radius ) );
		RL_WriteCurve( out, curve, EM_Range( radius ) );
		RL_WriteColour( out, args, light, curve.factor );
		return RF_OMNI;
	}
	// ( b ): the bulb at the lamp, today's box inside the emitter's, the reach fit at the nearest tabled offset
	idVec3 grown;
	for( int i = 0; i < 3; i++ )
	{
		grown[i] = radius[i] + idMath::Fabs( centre[i] );
	}
	int bin = 0;
	for( int i = 1; i < RELIGHT_OFFSETS; i++ )
	{
		if( offset >= 0.5f * ( relightOffsets[i - 1] + relightOffsets[i] ) )
		{
			bin = i;
		}
	}
	const relightCurve_t& curve = RL_Curve( table, firstImage, bin );
	out.Set( "light_center", RL_Vector( centre ) );
	out.Set( "light_radius", RL_Vector( grown ) );
	RL_WriteCurve( out, curve, EM_Range( grown ) );
	RL_WriteColour( out, args, light, curve.factor );
	return RF_OMNI;
}

/*
================
RL_IsLight
================
*/
static bool RL_IsLight( const idDict& epairs )
{
	const char* classname = epairs.GetString( "classname" );
	if( idStr::Icmp( classname, "light" ) == 0 )
	{
		return true;
	}
	const idDeclEntityDef* def = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, classname, false ) );
	return def != NULL && idStr::Icmp( def->dict.GetString( "spawnclass" ), "idLight" ) == 0;
}

/*
================
relightMap
================
*/
CONSOLE_COMMAND( relightMap, "relightMap <map> [list]: writes maps/<map>_relight.map, the map's lights as emitters ( WP-J22 ), merged at load when g_relight is 1", idCmdSystem::ArgCompletion_MapNameNoJson )
{
	if( args.Argc() < 2 )
	{
		common->Printf( "usage: relightMap <map> [list]\n" );
		return;
	}
	const bool list = ( args.Argc() > 2 && idStr::Icmp( args.Argv( 2 ), "list" ) == 0 );

	relightTable_t table;
	if( !RL_LoadTable( table ) )
	{
		return;
	}

	idStr mapName = args.Argv( 1 );
	mapName.StripFileExtension();
	mapName.BackSlashesToSlashes();
	idStr mapPath = mapName;
	if( mapPath.IcmpPrefix( "maps/" ) != 0 )
	{
		mapPath = idStr( "maps/" ) + mapName;
	}
	else
	{
		mapName = mapPath.c_str() + 5;
	}

	// the map as the game merges it with its _extra_ents, but never with a relight patch, whatever g_relight says; and the map
	// alone, to find each light an _extra_ents patch appends or sets a key the relight patch writes: such a patch merges after the
	// relight patch and wins ( Neon's design read B1; the retail patches append no light and set only parallel, fog and sun keys )
	idMapFile map;
	map.SetRelightMode( 0 );
	idMapFile bare;
	bare.SetRelightMode( 0 );
	if( !map.Parse( mapPath + ".map", false, false, false ) || map.GetNumEntities() == 0 || !bare.Parse( mapPath + ".map", false, false, true ) )
	{
		common->Warning( "relightMap: couldn't parse %s.map", mapPath.c_str() );
		return;
	}
	int overridden = 0;

	idStrList setShaderNames;
	RL_SetShaderNames( mapPath, map, setShaderNames );

	int counts[ RF_COUNT ] = { 0 };
	int modes[ 3 ] = { 0 };
	int lights = 0;
	int unnamed = 0;
	idStr text = "Version 3\n";
	text += va( "// %s_relight.map: written by relightMap ( WP-J22 ) from %s.map, its _extra_ents and %s; merged at load when g_relight is 1, before the _extra_ents patches. Do not edit: run relightMap again\n", mapPath.c_str(), mapPath.c_str(), RELIGHT_TABLE );
	int written = 0;
	for( int e = 0; e < map.GetNumEntities(); e++ )
	{
		const idMapEntity* ent = map.GetEntity( e );
		if( !RL_IsLight( ent->epairs ) )
		{
			continue;
		}
		lights++;
		idDict args = ent->epairs;
		const idDeclEntityDef* def = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, args.GetString( "classname" ), false ) );
		if( def != NULL )
		{
			args.SetDefaults( &def->dict );
		}
		const char* name = args.GetString( "name" );
		idDict out;
		int mode = 0;
		idStr note;
		const int form = RL_ConvertLight( table, args, setShaderNames, out, mode, note );
		counts[ form ]++;
		if( form != RF_FOG && form != RF_ALREADY && form != RF_LEFT )
		{
			modes[ mode ]++;
		}
		if( form == RF_LEFT )
		{
			common->Warning( "relightMap: %s: light '%s': %s", mapPath.c_str(), name, note.c_str() );
		}
		if( list )
		{
			common->Printf( "relight light %s: %s mode %d%s%s\n", name, relightFormNames[ form ], mode, note.Length() ? "; " : "", note.c_str() );
		}
		if( out.GetNumKeyVals() == 0 )
		{
			continue;
		}
		if( name[0] == '\0' )
		{
			// a patch addresses an entity by name only
			unnamed++;
			modes[ mode ]--;
			common->Warning( "relightMap: %s: an unnamed light at %s is left as it is", mapPath.c_str(), args.GetString( "origin" ) );
			continue;
		}
		const idMapEntity* bareEnt = bare.FindEntity( name );
		if( bareEnt == NULL )
		{
			unnamed++;
			modes[ mode ]--;
			common->Warning( "relightMap: %s: light '%s' is appended by an _extra_ents patch, which a relight patch cannot address: left as it is", mapPath.c_str(), name );
			continue;
		}
		for( int i = 0; i < out.GetNumKeyVals(); i++ )
		{
			const idKeyValue* kv = out.GetKeyVal( i );
			const char* merged = ent->epairs.GetString( kv->GetKey() );
			if( idStr::Cmp( merged, bareEnt->epairs.GetString( kv->GetKey() ) ) != 0 && idStr::Cmp( merged, kv->GetValue() ) != 0 )
			{
				overridden++;
				common->Warning( "relightMap: %s: an _extra_ents patch sets '%s' \"%s\" on light '%s', which wins over the relight patch's \"%s\"", mapPath.c_str(), kv->GetKey().c_str(), merged, name, kv->GetValue().c_str() );
			}
		}
		text += va( "// entity %d ( %s )\n{\n\"name\" \"%s\"\n", written, relightFormNames[ form ], name );
		for( int i = 0; i < out.GetNumKeyVals(); i++ )
		{
			const idKeyValue* kv = out.GetKeyVal( i );
			text += va( "\"%s\" \"%s\"\n", kv->GetKey().c_str(), kv->GetValue().c_str() );
		}
		text += "}\n";
		written++;
	}

	const idStr patchPath = mapPath + "_relight.map";
	idFile* f = fileSystem->OpenFileWrite( patchPath );
	if( f == NULL )
	{
		common->Warning( "relightMap: couldn't write %s", patchPath.c_str() );
		return;
	}
	f->Write( text.c_str(), text.Length() );
	idStr fullPath = f->GetFullPath();
	fileSystem->CloseFile( f );

	const int texture = unnamed + counts[ RF_LEFT ];
	common->Printf( "relight map: map %s lights %d emit0 %d emit1 %d emit2 %d fog %d texture %d spot %d glare %d ambient %d already %d setShader %d overridden %d\n",
					mapName.c_str(), lights, modes[0], modes[1], modes[2], counts[ RF_FOG ], texture, counts[ RF_SPOT ], counts[ RF_GLARE ], counts[ RF_AMBIENT ],
					counts[ RF_ALREADY ], setShaderNames.Num(), overridden );
	common->Printf( "relight map: wrote %d entities to %s\n", written, fullPath.c_str() );
}
// TRACK J end
