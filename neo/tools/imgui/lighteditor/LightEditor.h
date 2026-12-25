/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015 Daniel Gibson
Copyright (C) 2016-2023 Robert Beckebans

This file is part of the Doom 3 GPL Source Code ("Doom 3 Source Code").

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

// a GUI light editor, based loosely on the one from original Doom3 (neo/tools/radiant/LightDlg.*)
// LightInfo was CLightInfo, the LightEditor itself was written from scratch.

#ifndef NEO_TOOLS_EDITORS_LIGHTEDITOR_H_
#define NEO_TOOLS_EDITORS_LIGHTEDITOR_H_

#include <idlib/Dict.h>
#include "../../edit_public.h"

#include "../imgui/BFGimgui.h"
#include "../imgui/ImGuizmo.h"

#include "../../renderer/Emitter.h"

struct viewDef_t;

namespace ImGuiTools
{

enum ELightType
{
	LIGHT_POINT,
	LIGHT_SPOT,
	LIGHT_SUN
};

// WP-J27: a light's own bloom, the bloom_* keys ( the Bloom tab, every light; RenderWorld.h's BLOOM_KEY_* ). Every shape's
// values are held, read and written whatever the shape, so the keys of the shape not chosen stay on the light and come back
// when it is chosen again; the game reads only the chosen shape's ( idLight::ParseBloomStyle, whose defaults and clamps these
// follow )
class LightBloom
{
public:
	int			shape;			// bloom_shape: BLOOM_STYLE_VIEW, BLOOM_STYLE_STAR or BLOOM_STYLE_GLOW
	float		intensity;		// bloom_intensity, 0 to 4, 1 by default
	bool		hotBoostOwn;	// bloom_hot_boost is on the light; without it the light takes the view's hot boost
	float		hotBoost;		// bloom_hot_boost in stops, 0 to 8; written only where hotBoostOwn
	int			spikes;			// star: bloom_spikes, the arms through the lamp, 1 to 7 ( n arms are 2n points ), 3 by default
	float		spikeRotation;	// star: bloom_spike_rotation, 0 to 1, 0.5
	float		spikeRadius;	// star: bloom_spike_radius, the arms' length, 0 to 1, 0
	float		spikeBlur;		// star: bloom_spike_blur, the arms' width, 0 to 1, 0
	float		spikeSpread;	// star: bloom_spike_spread, 0 to 1, 0
	float		spikeRatio;		// star: bloom_spike_ratio, -1 to 1, 0
	float		spikeRinging;	// star: bloom_spike_ringing, 0 to 1, 0.75
	float		spikeShift;		// star: bloom_spike_shift, 0 to 1, 0.1
	float		spikeFalloff;	// star: bloom_spike_falloff, 0 to 1, 0
	float		glowRadius;		// glow: bloom_glow_radius, 0 to 1, 1
	float		glare;			// glow: bloom_glare, 0 to 1, 0

	void		Defaults();
	void		FromDict( const idDict* e );
	void		ToDict( idDict* e ) const;			// a key only where it is not its default, else "" ( deleted )
	bool		Same( const LightBloom& other ) const;
};

class LightInfo
{
public:
	ELightType	lightType;

	idStr		strTexture;
	bool		equalRadius;
	bool		explicitStartEnd;
	idVec3		lightStart;
	idVec3		lightEnd;
	idVec3		lightUp;
	idVec3		lightRight;
	idVec3		lightTarget;
	idVec3		lightCenter;
	idVec3		color;

	bool		hasLightOrigin;
	bool		hasEntityRotation;	// TRACK J ( J-d editor, C5 ): a light_origin light whose dict has "rotation", the fixture's own axis: ToDict leaves that key and writes the light's as light_rotation
	idVec3		origin;
	idAngles	angles;			// RBDOOM specific, saved to map as "angles"
	idVec3		scale;			// not saved to .map

	idVec3		lightRadius;
	bool		castShadows;
	bool		skipSpecular;
	bool		hasCenter;
	int			lightStyle;		// RBDOOM specific, saved to map as "style"
	bool		primarySun;		// spawnarg "primarySun": this sun is the map's primary sun ( D42, D73 )
	int			forwardMode;	// spawnarg "forward": 0 = auto, 1 = forward list, 2 = legacy
	// V7: the fog keys ( the Fog tab; volumetric also in the Misc options ). shaderParm3 is a fog light's distance ( above 1 )
	// or its faint strength ( 0 to 1 ), 1 when absent; ToDict writes the tab's value for a fog light the tab edited
	// ( fogParm3Edited ), else the key's text as read ( fogParm3Read ): on another light it is the material's to read
	float		fogParm3;
	idStr		fogParm3Read;	// the key's text as read, empty when the light had none: ToDict writes it back unless the tab edited a fog light's density
	bool		fogParm3Edited;
	bool		fogAlbedoOwn;	// TRACK J ( WP-J23 ): spawnarg "fog_albedo" is on the light ( 0 included ); without it the fog scatters r_volumetricFogLightAlbedo
	float		fogAlbedo;		// spawnarg "fog_albedo", 0 to 1; written only where fogAlbedoOwn
	float		fogEmission;	// spawnarg "fog_emission", the glow, 0 to 8, 1 by default
	float		fogEdge;		// spawnarg "fog_edge", soft sides in units, 0 = hard
	int			volumetricMode;	// spawnarg "volumetric": 0 = automatic, 1 = always, 2 = never
	bool		mediaShadows;	// WP-L1: spawnarg "mediaShadows", 0 by default: 1 = cast volumetric media shadows onto surfaces and fog
	bool		emitGlow;		// WP-J21: spawnarg "emit_glow", 1 by default: 0 = the light's fog and its visual model give no bloom glow ( the Bloom tab, every light )
	LightBloom	bloom;			// WP-J27: the bloom_* keys ( the Bloom tab, every light )
	// ---- TRACK J ( WP-J10 ): the lamp's size and the shadow's softness ----
	float		lampRadius;			// spawnarg "lamp_radius", 0 to 256 units, 0 = a point ( deleted when 0 )
	bool		shadowSoftnessOwn;	// spawnarg "shadow_softness" is on the light; without it the softness follows lamp_radius
	float		shadowSoftness;		// spawnarg "shadow_softness", 0.4 to 4, 1 = today's edge; written only where shadowSoftnessOwn
	float		sunAngle;			// spawnarg "sun_angle", a sun only: its angular diameter in degrees, 0 to 30, 0 = a point ( deleted when 0 )
	float		sunAzimuth;			// TRACK J ( J-d editor, V6 ): a sun's azimuth as read or set, in degrees: what ToDict and the panel show where the direction holds none ( straight up or down )
	bool		hasSunAngles;		// TRACK J ( J-d editor ): the light's dict has "sun_azimuth" or "sun_elevation" ( a number ); a sun then writes both, from lightCenter
	// ---- END TRACK J ----
	char		bounceSet[32];		// TRACK J ( WP-J29 ): spawnarg "bounce_set" as written, "" = absent ( deleted when empty ); zero-filled for the memcmp of the whole struct

	emitterData_t	emitter;			// the emitter and emit_* keys; disabled on a texture light
	bool		autoRange;			// emit_auto_range, read by the editors only
	bool		hasEmitterBlock;	// the light carries emit keys, kept while it is a texture light
	// TRACK J ( WP-J26 ): an emitter at emit_texture 2, held as the texture light it is drawn as: emitter.enabled is false here, so
	// every texture branch of the editor shapes it, and ToDict writes the block back enabled at 2 with the texture light's keys
	bool		pictureEmitter;
	// TRACK J ( WP-J26, Carbon's review 3 ): a light read at emit_texture 2 without a curve key of its own ( only emitter, emit_texture,
	// emit_glow and the effect's ): its block holds the parse's defaults, and the preview writes them onto the light, so a switch to
	// 0 or 1 seeds the curve as for a light that never had one. Cleared when it becomes an emitter on the curve
	bool		noCurveKeys;

	LightInfo();

	void		SetLightType( ELightType type );	// also sets emitter.shape
	void		RestoreKept( const LightInfo& kept );	// what a type switch keeps
	void		Defaults();
	void		DefaultPoint();
	void		DefaultProjected();
	void		DefaultSun();
	void		FromDict( const idDict* e );
	void		ToDict( idDict* e );
};

// V7: the Fog tab's controls without a light in their arguments, for track M's panel too ( WP-M1 ): Density ( 0 to 100,
// logarithmic over a fog distance of 8,192 to 32 units ) and Distance, bound to one distance, with a line that says what is
// left of the light behind the fog at the medium's rate; and the scattering albedo. Each returns true on a change
float		LightFogDensityToDistance( float density );
float		LightFogDistanceToDensity( float distance );
bool		DrawFogDensityControls( float& distance, float rate );
bool		DrawFogAlbedoControl( float& albedo );

// D24 / plan 3.5: one light committed in this session, keyed by entityName. The locator part
// (isNew .. indexHint) is resolved once, at the light's first commit.
class LightCommit
{
public:
	idStr		entityName;
	bool		isNew;			// created in this session (Ctrl+D): in the in-memory map, nowhere on disk
	bool		writeName;		// the name was given to an unnamed map light and must reach the file
	bool		pending;		// dict not yet spliced into the .map
	idStr		name;			// the light's name key; may exist only in memory
	idStr		classname;
	idVec3		onDiskOrigin;	// meaningless while isNew
	int			indexHint;		// in-memory map index at resolution, -1 if unknown; never the file order

	idDict		dict;			// ToDict's dict of the last commit ("" = delete the key)
};

/*
The frame between the pose the editor stores (the spawn dict's) and the world. idLight keeps the
render light at the dict's pose relative to the entity frame E the same dict gives, and moves it with
the entity's physics P: world axis = stored axis * E^T * P. For an unbound light P is E and this is
the identity.
*/
class LightStoredFrame
{
public:
	idVec3		storedOrigin;	// E's origin
	idVec3		worldOrigin;	// P's origin
	idMat3		axis;			// E^T * P

	void		Identity()
	{
		storedOrigin.Zero();
		worldOrigin.Zero();
		axis.Identity();
	}

	idVec3		ToWorldPoint( const idVec3& stored ) const
	{
		return worldOrigin + axis * ( stored - storedOrigin );
	}

	idMat3		ToStoredAxis( const idMat3& worldAxis ) const
	{
		return worldAxis * axis.Transpose();
	}
};

// plan 3.3: what AUTO keeps from the moment it was (re)entered ("autoBase")
class LightAutoBase
{
public:
	float		farHalfWidth;		// spot W0: half width of the far plane
	float		farHalfHeight;		// spot H0
	float		handedness;			// spot h0 = sign( ( right0 x up0 ) . target0 ), 0 counts as -1
	float		zNear;				// spot zNear0, used with explicit start/end
	float		centerLength;		// sun: max( |lightCenter0|, 1 )
	float		emitterStart;		// emitter spot: emit_start at entry; an aim under auto range clamps this, never the last frame's (DP-E4-01)
	bool		haveStoredFrame;	// storedFrame was taken for this entry (on its first emitter-spot AUTO frame)
	LightStoredFrame	storedFrame;	// emitter spot: stored pose to world, fixed for the whole entry
	bool		haveFallback;		// 'fallback' holds the previous frame's horizontal vector
	idVec3		fallback;			// spot: the previous r (light-local)
};

// plan 3.1: easy mode's states
enum EEasyState
{
	EASY_NONE,			// E0: editLights on, no light selected
	EASY_AUTO,			// E1: the selected light tracks the reticle
	EASY_CHECKPOINT,	// E2: frozen at cur while the player roams
	EASY_MODAL			// E3: Q, E, R or T toggled on; camera and movement locked
};

// Unified 4-in-1 3D light gizmo handles (Translate arrows, Rotate rings, Uniform Scale corners, Intensity faces)
enum ELightGizmoPart
{
	GIZMO_NONE = 0,
	GIZMO_TRANSLATE_X,
	GIZMO_TRANSLATE_Y,
	GIZMO_TRANSLATE_Z,
	GIZMO_ROTATE_X,
	GIZMO_ROTATE_Y,
	GIZMO_ROTATE_Z,
	GIZMO_SCALE_CORNER_0,
	GIZMO_SCALE_CORNER_1,
	GIZMO_SCALE_CORNER_2,
	GIZMO_SCALE_CORNER_3,
	GIZMO_SCALE_CORNER_4,
	GIZMO_SCALE_CORNER_5,
	GIZMO_SCALE_CORNER_6,
	GIZMO_SCALE_CORNER_7,
	GIZMO_INTENSITY_FACE_PX,
	GIZMO_INTENSITY_FACE_NX,
	GIZMO_INTENSITY_FACE_PY,
	GIZMO_INTENSITY_FACE_NY,
	GIZMO_INTENSITY_FACE_PZ,
	GIZMO_INTENSITY_FACE_NZ
};

class LightGizmoState
{
public:
	ELightGizmoPart	hoveredPart;
	ELightGizmoPart	activePart;

	idVec3			startGizmoOrigin;
	idMat3			startLightAxis;
	idMat3			startFrameAxes;
	idVec2			startMouse;
	idVec2			startCenterScreen;
	idVec2			startHandleScreen;
	idVec2			startNormalDir2D;
	float			startAxisT;
	idVec3			startPlaneVec;
	float			accumAngleDeg;
	float			prevPlaneAngleRad;
	bool			planarRotate;
	bool			needReseedPlaneAngle;
	idVec2			prevMouse;
	float			startCornerDistPx;
	idVec3			startTint;
	float			startIntensity;
	float			currentDeltaValue;
	float			startWorldRadius;

	LightGizmoState()
	{
		Reset();
	}

	bool			IsUsing() const
	{
		return activePart != GIZMO_NONE;
	}

	bool			IsOver() const
	{
		return hoveredPart != GIZMO_NONE || activePart != GIZMO_NONE;
	}

	void			Reset()
	{
		hoveredPart = GIZMO_NONE;
		activePart = GIZMO_NONE;
		startGizmoOrigin.Zero();
		startLightAxis.Identity();
		startFrameAxes.Identity();
		startMouse.Zero();
		startCenterScreen.Zero();
		startHandleScreen.Zero();
		startNormalDir2D.Zero();
		startAxisT = 0.0f;
		startPlaneVec.Zero();
		accumAngleDeg = 0.0f;
		prevPlaneAngleRad = 0.0f;
		planarRotate = false;
		needReseedPlaneAngle = false;
		prevMouse.Zero();
		startCornerDistPx = 0.0f;
		startTint.Set( 1.0f, 1.0f, 1.0f );
		startIntensity = 1.0f;
		currentDeltaValue = 0.0f;
		startWorldRadius = 1.0f;
	}
};

class LightEditor
{
public:
	static const int	NUM_EASY_KEYS = 12;		// Q E R T F H, MOUSE1, MOUSE2, MWHEELUP, MWHEELDOWN, ENTER, KP_ENTER

private:
	bool				isShown;

	idStr				title;
	idStr				entityName;
	idVec3				entityPos;

	LightInfo			original;
	idDict				originalEmit;	// the light's emitter and emit_* keys at selection or its last commit; Cancel puts back exactly these
	// TRACK J ( WP-J26, Carbon's review 3 ): a light's texture light shape, the frustum keys with the rotation keys they are in
	// ( CopyFrustumKeys ): originalFrustum at selection or its last commit, which Cancel puts back where original's ToDict deletes it
	// ( a converted light's kept keys ); keptFrustum the shape the light had when it last stopped being drawn as a texture light ( its
	// selection, or the switch from 2 or from Source: Texture to the curve ), which the switch to 2 reads ( SwitchKeys ): the preview
	// deletes the frustum at the first edit at 0 or 1, and a spot at 1 turns to its beam
	idDict				originalFrustum;
	idDict				keptFrustum;
	idStr				textureRefused;	// TRACK J ( WP-J26, Carbon's review 2 ): the material last refused in the Texture combo at 1 or 2
	LightInfo			cur; // current status of the light
	LightInfo			curNotMoving;

	idEntity*			lightEntity;

	idList<idStr>		textureNames;
	idList<idStr>		fogMaterialNames;	// V7: the fog light materials the Fog tab lists
	int					currentTextureIndex;
	idImage*			currentTexture;
	const idMaterial*	currentTextureMaterial;

	// RB: light style support
	idList<idStr>		styleNames;
	int					currentStyleIndex;

	// TRACK J ( J-d editor, the layout ): the panel's Fog & Volumetrics section opens itself for a fog light when it is
	// selected ( Init raises this, the panel's next frame takes it ). The Emitter and Texture tabs, and the flag that
	// mirrored them, are gone: the source is a selector in the panel's header
	bool				panelOpenFog;

	// TRACK J ( J-d editor ): the panel's tint ( a colour with its own brightness, channels 0 to 1 ) and intensity ( a
	// multiplier, 0 to 8 ); _color = tint * intensity. Each control changes only its own half. The pair is split again from
	// _color ( PanelTintSync ) only when cur.color is no longer the colour the pair last wrote or was split from
	// ( panelColorShown ): a selection ( Reset clears panelTintValid ), an undo, Cancel, the T modal, a reload
	bool				panelTintValid;
	idVec3				panelTint;
	float				panelIntensity;
	idVec3				panelColorShown;

	// TRACK J ( J-d editor ): a sun's aim as the panel shows it, in degrees, kept the same way against the light_center it
	// stands for, so the azimuth survives a sun aimed straight up or down, where the direction no longer holds it
	bool				panelSunAimValid;
	float				panelSunAzimuth;
	float				panelSunElevation;
	idVec3				panelSunCenterShown;

	// G0 9: the mapper unticked Equilateral on an emitter omni; it stays unticked until ticked again or the
	// editor closes, whatever a re-read of a light with equal radii says (RV-C-ET-08). Cleared by Open
	bool				equilateralUnticked;

	LightGizmoState		gizmoState;
	ImGuizmo::MODE		mCurrentGizmoMode = ImGuizmo::WORLD;

	bool				useSnap = false;
	float				gridSnap[3] = { 4.0f, 4.0f, 4.0f };
	float				angleSnap = 15.0f;
	float				scaleSnap = 0.1f;
	float				intensitySnap = 0.1f;

	bool				shortcutSaveMapEnabled;
	bool				shortcutDuplicateLightEnabled;

	// D24: the locator inputs of the selected light, set by Init
	idVec3				spawnOrigin;			// the spawn dict's "origin"
	bool				entityNameFromDict;		// entityName is the light's own name key, not invented by Init
	bool				lightIsNew;				// the selected light was created by DuplicateLight
	bool				duplicateIsNew;			// set by DuplicateLight, read and cleared by Init

	// plan 3.5: survives Reset() and re-selection; cleared by closing the editor. D48: a pending entry
	// is a panel Apply not yet saved (Ctrl+S / Save Map); nothing writes it on its own
	idList<LightCommit>	committed;
	idStr				lastWarning;

	// plan 3.1 easy mode; outside Reset() because a selection re-enters Init -> Reset from RunFrame,
	// and Init resets only the per-light part (D31)
	bool				editorOpen;				// between LightEditorOpen and LightEditorClose
	bool				easyMode;				// S6: easy, or advanced (the panel)
	EEasyState			easyState;				// kept while advanced, restored by F
	int					modalKey;				// K_Q, K_E, K_R or K_T in EASY_MODAL
	idStaticList<int, 16>	pressQueue;			// plan 3.2: tool presses in arrival order
	bool				keyLatched[ NUM_EASY_KEYS ];	// down seen, up not yet: filters WM_KEYDOWN auto-repeat
	bool				keySwallowed[ NUM_EASY_KEYS ];	// the down was taken, so its up is taken too
	int					lastMouseX;				// usercmdGen->MouseState() reference for the deltas
	int					lastMouseY;
	int					modalX;					// raw mouse counts since modal entry (y > 0 = moved down)
	int					modalY;
	int					modalWheel;				// wheel clicks since modal entry, up positive
	int					lastRunFrame;			// idLib::frameNumber of the last RunFrame
	LightInfo			checkpointUndo;			// E2: what RMB restores
	idDict				checkpointEmit;			// E2: the emitter and emit_* keys the light has with checkpointUndo applied (RV-C-ET-01)
	LightInfo			modalBase;				// E3: modal results are functions of this and the counts (D17)
	LightInfo			modalEntry;				// E3: the light as the gesture found it, before entry aligned or levelled it; Cancel restores it (DP-E3-02)
	LightAutoBase		autoBase;				// captured at every E1 entry
	idVec3				lastAim;				// the aim point P of the last AUTO frame, for the reticle
	bool				lastAimHit;
	bool				applyPending;			// ST-3: cur was written this frame and is not yet on the entity
	// TRACK J ( J-d editor ), the Carbon review's fixes
	bool				entityTouched;			// C5: a preview or an undo wrote the selected entity since its selection or last commit; Cancel on an untouched light writes nothing
	bool				panelWantsText;			// C9: the panel had a text field active in its last frame ( WantsViewLock: no walking while typing )
	bool				panelPopupOpen;			// V8: the panel had a popup open in its last frame ( KeyEvent: Escape closes it, not the light )
	bool				escapePressed;			// V8: Escape came for the panel ( KeyEvent ); its next frame cancels the light
	idStr				hintText;				// UI-5 / D48: a transient note on the state line ("saved <name>")
	int					hintUntilFrame;			// ... shown until this frame

	bool				HandlePress( int key );
	void				TakeCheckpoint( const LightInfo& undo );
	void				UndoCheckpoint();
	void				SwitchMode();
	void				EnterModal( int key );
	void				DrawEasyOverlay();

	void				LoadLightStyles();
	static bool			StyleItemsGetter( void* data, int idx, const char** out_text );

	void				Init( const idDict* dict, idEntity* light );
	void				Reset();

	void				LoadLightTextures();
	static bool			TextureItemsGetter( void* data, int idx, const char** out_text );
	void				LoadCurrentTexture();
	void				SelectCurrentTexture();	// V7: the Texture tab's combo index of cur.strTexture, and its image
	bool				DrawFogTab();
	bool				DrawBloomTab();		// WP-J27
	bool				DrawTextureChoice();	// TRACK J ( WP-J26 ): the Texture combo and its image, a texture light's and an emitter's at emit_texture 1
	void				SwitchKeys( idDict& keys ) const;	// TRACK J ( WP-J26, Carbon's review 3 ): the keys the "Light from" switch reads
	void				KeepTextureShape();					// TRACK J ( WP-J26 ): keptFrustum from cur, before it leaves the texture light's shape
	static bool			FogMaterialItemsGetter( void* data, int idx, const char** out_text );

	void				TempApplyChanges();
	bool				SaveChanges( bool flushNow, bool onlyThisLight );
	int					Flush( const char* onlyEntity );		// D48: only SaveChanges writes the .map
	int					PendingApplies() const;
	void				WarnUnsavedApplies() const;
	void				CancelChanges();

	void				DuplicateLight();

	int					FindCommit( const char* name ) const;
	idStr				InventLightName() const;
	int					ResolveLocator( LightCommit& commit, idDict& dict );
	bool				SetupToolView( viewDef_t& vd ) const;

	LightEditor()
	{
		isShown = false;

		spawnOrigin.Zero();
		entityNameFromDict = false;
		lightIsNew = false;
		duplicateIsNew = false;

		editorOpen = false;
		easyMode = true;
		easyState = EASY_NONE;
		modalKey = 0;
		for( int i = 0; i < NUM_EASY_KEYS; i++ )
		{
			keyLatched[i] = false;
			keySwallowed[i] = false;
		}
		lastMouseX = 0;
		lastMouseY = 0;
		modalX = 0;
		modalY = 0;
		modalWheel = 0;
		lastRunFrame = -2;
		memset( &autoBase, 0, sizeof( autoBase ) );
		lastAim.Zero();
		lastAimHit = false;
		applyPending = false;
		entityTouched = false;
		panelWantsText = false;
		panelPopupOpen = false;
		escapePressed = false;
		hintUntilFrame = 0;
		panelOpenFog = false;
		equilateralUnticked = false;

		Reset();
	}

public:

	static LightEditor&	Instance();
	static void			ReInit( const idDict* dict, idEntity* light );

	inline void			ShowIt( bool show )
	{
		isShown = show;
	}

	inline bool			IsShown() const
	{
		return isShown;
	}

	void				Draw();

	inline bool			IsOpen() const
	{
		return editorOpen;
	}

	inline bool			EasyModeActive() const
	{
		return editorOpen && easyMode;
	}

	// a modal gesture, or ( TRACK J, J-d editor, C9 ) a text field of the panel being typed in: the usercmd keys are polled
	// apart from the events ImGui takes, so without this "1e2" typed into a field walks the player
	bool				WantsViewLock() const;

	bool				KeyEvent( int keyNum, bool down );
	void				ShowPanel();			// TRACK J ( J-d editor, V1 ): out of easy mode, for le_panel
	// TRACK J ( WP-J26 ): le_emitTexture and le_save, the capture rig's hands on the panel: the emit_texture choice on the selected
	// light, applied, and the panel's save ( Ctrl+S ). False, said, without a selected light or ( the first ) on a texture light
	bool				CommandEmitTexture( int mode );
	bool				CommandSave();
	void				RunFrame();
	void				Open();
	void				Close();
	bool				Deselect( bool commit );
	void				EntityRemoved( idEntity* ent );
};

} //namespace ImGuiTools

#endif
