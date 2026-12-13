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

#ifndef __GAME_LIGHT_H__
#define __GAME_LIGHT_H__

/*
===============================================================================

  Generic light.

===============================================================================
*/

extern const idEventDef EV_Light_GetLightParm;
extern const idEventDef EV_Light_SetLightParm;
extern const idEventDef EV_Light_SetLightParms;

// jmarshall
struct iceLightStyleState_t
{
	iceLightStyleState_t();

	int				dl_frame;
	float			dl_framef;
	int				dl_oldframe;
	int				dl_time;
	float			dl_backlerp;

	void			Reset();
};

ID_INLINE iceLightStyleState_t::iceLightStyleState_t()
{
	Reset();
}

ID_INLINE void iceLightStyleState_t::Reset()
{
	dl_frame = 0;
	dl_framef = 0;
	dl_oldframe = 0;
	dl_time = 0;
	dl_backlerp = 0;
}
// jmarshall end


//class idStaticEntity;

//puncho start - P2b.2.5b: idLight's list (K2). Save and Restore expand the S rows; the render light, the prelight model
// flag (written false, read and dropped) and the fade colours have no schema type, HAND rows (K8, Save<n> and Restore<n>
// in Light.cpp); modelTarget and emitterBroken (the last S row, as the emitters wrote it) restore only from saves that have them. Spawn reads the keyed rows through one SCHEMA_SPAWN,
// health again over idEntity's read; style's getter took the int -1, the same value, and has no FGD line (the exporter
// writes the light's style choices itself). The KEYONLY rows are the keys Spawn reads by hand (into locals, tested in
// place) and the keys BecomeBroken and FadeIn read late, named for the key unless the key's member is a row already
// (modelTargetKey); color drops the key's underscore. The rows after color are the keys
// idGameEdit::ParseSpawnArgsToRenderLight reads that idEntity's list does not hold, KEYONLY with each read's default
#define LIGHT_SCHEMA( X, s ) \
	X( s, RenderLight,			HAND,		S,		RAW,	0,	SCHEMA_STOCK,	NOKEY,			NODEF,	NOEDIT,	OBJ ) \
	X( s, PrelightModel,		HAND,		S,		RAW,	0,	SCHEMA_STOCK,	NOKEY,			NODEF,	NOEDIT,	OBJ ) \
	X( s, localLightOrigin,		VEC3,		S,		RAW,	0,	SCHEMA_STOCK,	NOKEY,			NODEF,	NOEDIT,	OBJ ) \
	X( s, localLightAxis,		MAT3,		S,		RAW,	0,	SCHEMA_STOCK,	NOKEY,			NODEF,	NOEDIT,	OBJ ) \
	X( s, brokenModel,			STRING,		S,		RAW,	0,	SCHEMA_STOCK,	"broken",		"",		"Model to use when the light is broken (defaults to model name with '_broken' appended to name).",	OBJ ) \
	X( s, levels,				INT,		S,		RAW,	0,	SCHEMA_STOCK,	"levels",		"1",	"The number of times a light must be triggered until it turns off. Each time it's triggered, it's dimmed to a lower level.",	OBJ ) \
	X( s, currentLevel,			INT,		S,		RAW,	0,	SCHEMA_STOCK,	NOKEY,			NODEF,	NOEDIT,	OBJ ) \
	X( s, baseColor,			VEC3,		S,		RAW,	0,	SCHEMA_STOCK,	NOKEY,			NODEF,	NOEDIT,	OBJ ) \
	X( s, breakOnTrigger,		BOOL,		S,		RAW,	0,	SCHEMA_STOCK,	"break",		"0",	"Break when triggered.",	OBJ ) \
	X( s, count,				INT,		S,		RAW,	0,	SCHEMA_STOCK,	"count",		"1",	"How many times light must be triggered to toggle.",	OBJ ) \
	X( s, triggercount,			INT,		S,		RAW,	0,	SCHEMA_STOCK,	NOKEY,			NODEF,	NOEDIT,	OBJ ) \
	X( s, lightParent,			OBJECT,		S,		RAW,	0,	SCHEMA_STOCK,	NOKEY,			NODEF,	NOEDIT,	OBJ ) \
	X( s, FadeFrom,				HAND,		S,		RAW,	0,	SCHEMA_STOCK,	NOKEY,			NODEF,	NOEDIT,	OBJ ) \
	X( s, FadeTo,				HAND,		S,		RAW,	0,	SCHEMA_STOCK,	NOKEY,			NODEF,	NOEDIT,	OBJ ) \
	X( s, fadeStart,			INT,		S,		RAW,	0,	SCHEMA_STOCK,	NOKEY,			NODEF,	NOEDIT,	OBJ ) \
	X( s, fadeEnd,				INT,		S,		RAW,	0,	SCHEMA_STOCK,	NOKEY,			NODEF,	NOEDIT,	OBJ ) \
	X( s, soundWasPlaying,		BOOL,		S,		RAW,	0,	SCHEMA_STOCK,	NOKEY,			NODEF,	NOEDIT,	OBJ ) \
	X( s, modelTarget,			STRUCT,		S,		RAW,	0,	BUILD_NUMBER_SAVE_VERSION_LIGHT_MODELTARGET_CHANGE,	NOKEY,	NODEF,	NOEDIT,	OBJ ) \
	X( s, emitterBroken,		BOOL,		S,		RAW,	0,	BUILD_NUMBER_SAVE_VERSION_EMITTERS,	NOKEY,	NODEF,	NOEDIT,	OBJ ) \
	X( s, health,				INT,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"health",		"0",	"Amount of damage to receive before becoming broken. 0 is nonbreakable.",	OBJ ) \
	X( s, lightStyleFrameTime,	INT,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"ls_frametime",	"100",	"Milliseconds each letter of the light style lasts.",	OBJ ) \
	X( s, lightStyle,			INT,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"style",		"-1",	NOEDIT,	OBJ ) \
	X( s, mat_demonic,			STRING,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"mat_demonic",	NODEF,	"Demonic shader to use if in demonic mode.",	KEYONLY ) \
	X( s, start_off,			BOOL,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"start_off",	"0",	"Causes the light to be off when the level starts.",	KEYONLY ) \
	X( s, midnight_override,	BOOL,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"midnight_override",	"0",	"The light stays on in a Midnight CTF game.",	KEYONLY ) \
	X( s, num_styles,			INT,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"num_styles",	"0",	"Number of light_style0.. keys; 0 uses the twelve predefined Quake styles.",	KEYONLY ) \
	X( s, model,				STRING,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"model",		NODEF,	"Visual model; a breakable light's broken model is named after it.",	KEYONLY ) \
	X( s, modelTargetKey,		STRING,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"modelTarget",	NODEF,	"Name of the func_static that shows the light's model.",	KEYONLY ) \
	X( s, nonsolid,				BOOL,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"nonsolid",		"0",	"A breakable light, and its broken model, are not solid.",	KEYONLY ) \
	X( s, hideModelOnBreak,		BOOL,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"hideModelOnBreak",	"0",	"Hides the model when broken.",	KEYONLY ) \
	X( s, def_damage,			STRING,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"def_damage",	NODEF,	"Radius damage def to apply when the light breaks.",	KEYONLY ) \
	X( s, snd_broken,			STRING,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"snd_broken",	"",		"Sound shader to use when broken.",	KEYONLY ) \
	X( s, mtr_broken,			STRING,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"mtr_broken",	"",		"Material to use when broken.",	KEYONLY ) \
	X( s, color,				VEC3,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"_color",		"1 1 1",	"Color the light fades in to.",	KEYONLY ) \
	X( s, light_origin,			VEC3,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"light_origin",	"",		NOEDIT,	KEYONLY ) \
	X( s, light_target,			VEC3,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"light_target",	"",		NOEDIT,	KEYONLY ) \
	X( s, light_up,				VEC3,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"light_up",		"",		NOEDIT,	KEYONLY ) \
	X( s, light_right,			VEC3,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"light_right",	"",		NOEDIT,	KEYONLY ) \
	X( s, light_start,			VEC3,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"light_start",	"0 0 0",	NOEDIT,	KEYONLY ) \
	X( s, light_end,			VEC3,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"light_end",	"",		NOEDIT,	KEYONLY ) \
	X( s, light_center,			VEC3,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"light_center",	"0 0 0",	NOEDIT,	KEYONLY ) \
	X( s, light_radius,			VEC3,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"light_radius",	"300 300 300",	NOEDIT,	KEYONLY ) \
	X( s, light,				FLOAT,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"light",		"300",	NOEDIT,	KEYONLY ) \
	X( s, light_rotation,		STRING,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"light_rotation",	"1 0 0 0 1 0 0 0 1",	NOEDIT,	KEYONLY ) \
	X( s, light_angles,			VEC3,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"light_angles",	"0 0 0",	NOEDIT,	KEYONLY ) \
	X( s, nospecular,			BOOL,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"nospecular",	"0",	NOEDIT,	KEYONLY ) \
	X( s, parallel,				BOOL,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"parallel",		"0",	NOEDIT,	KEYONLY ) \
	X( s, texture,				STRING,		NOCH,	RAW,	0,	SCHEMA_STOCK,	"texture",		"lights/squarelight1",	NOEDIT,	KEYONLY )
//puncho end

class idLight : public idEntity
{
public:
	CLASS_PROTOTYPE( idLight );

	idLight();
	~idLight();

	void			Spawn();

	void			Save( idSaveGame* savefile ) const;					// archives object for save game file
	void			Restore( idRestoreGame* savefile );					// unarchives object from save game file

	virtual void	UpdateChangeableSpawnArgs( const idDict* source );
	virtual void	Think();
	virtual void	ClientThink( const int curTime, const float fraction, const bool predict );
	virtual void	FreeLightDef();
	virtual bool	GetPhysicsToSoundTransform( idVec3& origin, idMat3& axis );
	void			Present();
// jmarshall
	virtual void	SharedThink();
// jmarshall end
	void			SaveState( idDict* args );
	virtual void	SetColor( float red, float green, float blue );
	virtual void	SetColor( const idVec4& color );
	void			SetColor( const idVec3& color );
	virtual void	GetColor( idVec3& out ) const;
	virtual void	GetColor( idVec4& out ) const;
	const idVec3& 	GetBaseColor() const
	{
		return baseColor;
	}
	virtual idVec3	GetEditOrigin() const;
	void			SetShader( const char* shadername );
	void			SetLightParm( int parmnum, float value );
	void			SetLightParms( float parm0, float parm1, float parm2, float parm3 );
	void			SetRadiusXYZ( float x, float y, float z );
	void			SetRadius( float radius );
	void			On();
	void			Off();
	void			Fade( const idVec4& to, float fadeTime );
	void			FadeOut( float time );
	void			FadeIn( float time );
	void			Killed( idEntity* inflictor, idEntity* attacker, int damage, const idVec3& dir, int location );
	void			BecomeBroken( idEntity* activator );
	qhandle_t		GetLightDefHandle() const
	{
		return lightDefHandle;
	}
	bool			IsDynamicWelderLight() const;
	void			SetLightParent( idEntity* lparent )
	{
		lightParent = lparent;
	}
	void			SetLightLevel();

	virtual void	ShowEditingDialog();

	const renderLight_t& GetRenderLight() const
	{
		return renderLight;
	}
	//puncho start - P2b.2.5b: testSpawnRead's rows
	int				LightStyle() const
	{
		return lightStyle;
	}
	int				LightStyleFrameTime() const
	{
		return lightStyleFrameTime;
	}
	//puncho end

	// WP-J27: a light's own bloom from its bloom_* keys ( RenderWorld.h's BLOOM_KEY_* ); the light sets it on its visual model and
	// on its modelTarget
	static void		ParseBloomStyle( const idDict* args, renderBloomStyle_t& style );

	enum
	{
		EVENT_BECOMEBROKEN = idEntity::EVENT_MAXEVENTS,
		EVENT_MAXEVENTS
	};

	virtual void	ClientPredictionThink();
	virtual void	WriteToSnapshot( idBitMsg& msg ) const;
	virtual void	ReadFromSnapshot( const idBitMsg& msg );
	virtual bool	ClientReceiveEvent( int event, int time, const idBitMsg& msg );

private:
	renderLight_t	renderLight;				// light presented to the renderer
	idVec3			localLightOrigin;			// light origin relative to the physics origin
	idMat3			localLightAxis;				// light axis relative to physics axis
	qhandle_t		lightDefHandle;				// handle to renderer light def
	idStr			brokenModel;
	int				levels;
	int				currentLevel;
	idVec3			baseColor;

	// Colors used for client-side interpolation.
	idVec3			previousBaseColor;
	idVec3			nextBaseColor;

	bool			breakOnTrigger;
	int				count;
// jmarshall
	int				lightStyle;
	int				lightStyleFrameTime;
	idVec3			lightStyleBase;
// jmarshall end
	idVec3			effectBaseColor;			// D62: the colour emit_effect multiplies, set where the light's colour is
	int				triggercount;
	idEntity* 		lightParent;
	idVec4			fadeFrom;
	idVec4			fadeTo;
	int				fadeStart;
	int				fadeEnd;
	bool			soundWasPlaying;
	//puncho start - set when an emitter breaks: it is off for good ( G0 section 4 ). Saved from
	// BUILD_NUMBER_SAVE_VERSION_EMITTERS; tested with renderLight.emitter.enabled by EmitterIsBroken
	bool			emitterBroken;
	//puncho end

	// RB: pointing to static model because this light entity was split into 2 entities by convertMapToValve220
	idEntityPtr<idStaticEntity> modelTarget;

private:
	void			PresentLightDefChange();
	void			PresentModelDefChange();
	//puncho start - a broken emitter: nothing relights it. A light that is no longer an emitter ( an editor
	// switched it to Texture ) behaves as a texture light again; so does one at emit_texture 1 or 2 ( TRACK J, WP-J26 )
	bool			EmitterIsBroken() const
	{
		return emitterBroken && renderLight.emitter.enabled && !EM_TakesLightTexture( renderLight.emitter );
	}
	//puncho end
	//puncho start - P2b.2.5b: LIGHT_SCHEMA's HAND rows (K8)
	void			SaveRenderLight( idSaveGame* savefile ) const;
	void			RestoreRenderLight( idRestoreGame* savefile );
	void			SavePrelightModel( idSaveGame* savefile ) const;
	void			RestorePrelightModel( idRestoreGame* savefile );
	void			SaveFadeFrom( idSaveGame* savefile ) const;
	void			RestoreFadeFrom( idRestoreGame* savefile );
	void			SaveFadeTo( idSaveGame* savefile ) const;
	void			RestoreFadeTo( idRestoreGame* savefile );
	//puncho end

	void			Event_SetShader( const char* shadername );
	void			Event_GetLightParm( int parmnum );
	void			Event_SetLightParm( int parmnum, float value );
	void			Event_SetLightParms( float parm0, float parm1, float parm2, float parm3 );
	void			Event_SetRadiusXYZ( float x, float y, float z );
	void			Event_SetRadius( float radius );
	void			Event_Hide();
	void			Event_Show();
	void			Event_On();
	void			Event_Off();
	void			Event_ToggleOnOff( idEntity* activator );
	void			Event_SetSoundHandles();
	void			Event_FadeOut( float time );
	void			Event_FadeIn( float time );
	void			Event_UpdateModelTarget();
	void			Event_SetName( const char* newname );		// TRACK J ( WP-J29 )

// jmarshall
	idList<idStr>	light_styles;
	iceLightStyleState_t lightStyleState;
// jmarshall end
};

#endif /* !__GAME_LIGHT_H__ */
