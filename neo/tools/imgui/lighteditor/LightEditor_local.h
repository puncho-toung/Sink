/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015 Daniel Gibson
Copyright (C) 2020-2023 Robert Beckebans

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

#ifndef __LIGHTEDITOR_LOCAL_H__
#define __LIGHTEDITOR_LOCAL_H__

#include "LightEditor.h"

// plan 3.7: easy mode tunables (defined in LightEditor.cpp)
extern idCVar le_traceDist;
extern idCVar le_showLegend;
extern idCVar le_startEasy;
extern idCVar le_logInput;
extern idCVar le_scaleSens;
extern idCVar le_wheelSens;
extern idCVar le_rotSens;
extern idCVar le_rotWheelSens;
extern idCVar le_hueSens;
extern idCVar le_intSens;
extern idCVar le_maxIntensity;

namespace ImGuiTools
{

// ---- Shared constants (inline constexpr: zero mutable statics, zero ODR issues) ----
inline constexpr float SUN_AIM_DEFAULT_AZIMUTH = 0.0f;		// what a missing one of the two keys reads
inline constexpr float SUN_AIM_DEFAULT_ELEVATION = 45.0f;
inline constexpr float SUN_AIM_DEFAULT_LENGTH = 64.0f;		// light_center's length where the light has none
inline constexpr float FOG_DENSITY_FAR = 8192.0f;		// D at density 0
inline constexpr float FOG_DENSITY_NEAR = 32.0f;		// D at density 100
inline constexpr float EMITTER_MIN_RANGE = 24.0f;
inline constexpr const char* const LIGHT_EMIT_GLOW_KEY = "emit_glow";
inline constexpr const char* const LIGHT_FRUSTUM_KEYS[] = { "light_target", "light_right", "light_up", "light_start", "light_end" };
// the keys a light's rotation is read from ( ParseSpawnArgsToRenderLight, FromDict ): a frustum's vectors are in that frame
inline constexpr const char* const LIGHT_ROTATION_KEYS[] = { "light_rotation", "rotation", "light_angles", "angles", "angle" };

extern const idVec3 LE_WorldUp;

// ---- Shared internal types ----

// one top-level entity block of the map text
class LightMapBlock
{
public:
	int			start;			// offset of the opening '{'
	int			end;			// offset one past the matching '}'
	int			ordinal;		// entity number in file order
	int			commit;			// the committed light spliced into this block, -1 for none
	bool		nested;			// holds brushes or patches
	bool		broken;			// a key without its value on the same line
	bool		hasName;
	idStr		classname;
	idStr		name;
	idVec3		origin;			// ( 0, 0, 0 ) without an "origin" key, as the engine reads it
};

class LightSpliceResult
{
public:
	bool		spliced;
	idVec3		origin;			// the block's "origin" as written
};

// the LightInfo fields easy mode changes, as plain bytes, for the panel's apply-on-change rule
class LightPose
{
public:
	idVec3			origin;
	idAngles		angles;
	idVec3			lightRadius;
	idVec3			lightTarget;
	idVec3			lightRight;
	idVec3			lightUp;
	idVec3			lightStart;
	idVec3			lightEnd;
	idVec3			lightCenter;
	idVec3			color;
	emitterData_t	emitter;
	int				flags;

	void			Capture( const LightInfo& light )
	{
		memset( this, 0, sizeof( *this ) );
		origin = light.origin;
		angles = light.angles;
		lightRadius = light.lightRadius;
		lightTarget = light.lightTarget;
		lightRight = light.lightRight;
		lightUp = light.lightUp;
		lightStart = light.lightStart;
		lightEnd = light.lightEnd;
		lightCenter = light.lightCenter;
		color = light.color;
		memcpy( &emitter, &light.emitter, sizeof( emitter ) );
		flags = ( light.equalRadius ? 1 : 0 ) | ( light.explicitStartEnd ? 2 : 0 ) | ( light.hasCenter ? 4 : 0 ) | ( light.autoRange ? 8 : 0 ) | ( light.pictureEmitter ? 16 : 0 );	// TRACK J ( WP-J26 )
	}
};

#if !defined( ID_RETAIL )
class LightSelfTest
{
public:
	int			run = 0;
	int			failed = 0;

	void		Check( bool ok, const char* what )
	{
		run++;
		if( !ok )
		{
			failed++;
		}
		common->Printf( "%s %s\n", ok ? "PASS" : "FAIL", what );
	}
};
#endif // !ID_RETAIL

// ---- Cross-TU helpers defined in LightEditor.cpp ----
void		CopyPrefixKeys( const idDict& from, idDict& to, const char* prefix );
bool		HasEmitterBlockKey( const idDict& d, const char* prefix );
void		ApplyPrefixKeys( idDict& to, const idDict& d, const char* prefix );
void		RestorePrefixKeys( const idDict& original, const idDict& current, idDict& d, const char* prefix );
void		CheckpointKeys( const idDict& live, const LightInfo& undo, idDict& emitKeys );
void		CheckpointUndoDict( const LightInfo& undo, const idDict& live, const idDict& emitKeys, idDict& d );
void		LightCommitDict( LightInfo& light, const idDict* live, idDict& d );
float		LightIntensity( const LightInfo& light );
void		SetEmitterCone( emitterData_t& e, float coneH, float coneV );
void		SetEmitterConeFromTan( emitterData_t& e, float tanHalfH, float tanHalfV );
void		SetEmitterRange( LightInfo& light, float range );
bool		EmitterAutoRangeInForce( const LightInfo& light );
void		EmitterReachChanged( LightInfo& light );
void		EmitterSetFalloff( LightInfo& light, int falloff );
void		EmitterRangeSet( LightInfo& light );
void		EmitterRangeEdited( LightInfo& light, float rangeBefore );
float		DragSpeedFor( float value );
void		PanelSetColor( LightInfo& light, const idVec3& hue, float intensity );
void		PanelTintSplit( const idVec3& color, idVec3& tint, float& intensity );
void		PanelTintSync( const idVec3& color, bool& valid, idVec3& shown, idVec3& tint, float& intensity );
void		PanelTintSet( LightInfo& light, const idVec3& tint, float intensity, idVec3& shown );
bool		PanelFloatBad( float f );
void		PanelGuardEdits( LightInfo& light, const LightInfo& was );
idVec3		LightGizmoOrigin( const LightInfo& light );
idVec3		LightOriginFromGizmo( const LightInfo& light, const idVec3& gizmoOrigin );
void		EquilateralForSession( LightInfo& light, bool unticked );
void		SeedEmitter( emitterData_t& e, ELightType type );
bool		LightTextureRefused( const LightInfo& light );
bool		TexturePickRefused( const LightInfo& light, const char* name );
void		CopyFrustumKeys( const idDict& from, idDict& to );
void		SwitchToEmitter( LightInfo& light, const idDict& spawnArgs );
void		SwitchToTexture( LightInfo& light );
int			SetEmitTexture( LightInfo& light, int mode, const idDict& spawnArgs );
void		SourceToEmitter( LightInfo& light, const idDict& spawnArgs );
bool		LightFogFaint( float parm3 );
void		LightMakeFogLight( LightInfo& light );
bool		LightIsFogLight( const LightInfo& light );
float		SunAimLength( const idVec3& center );
idVec3		SunAimCenter( float azimuth, float elevation, float length );
void		SunAimFromCenter( const idVec3& center, float& azimuth, float& elevation );
idVec3		SunAimStoredCenter( const LightInfo& light );
float		SunAimWrapAzimuth( float azimuth );
idStr		SunAimKeyText( float degrees );
void		PanelSunAimSync( const LightInfo& light, bool& valid, idVec3& shown, float& azimuth, float& elevation );
void		PanelSunAimSet( LightInfo& light, float& azimuth, float& elevation, idVec3& shown );

// ---- Cross-TU helpers defined in LightEditor_session.cpp ----
void		AddKeptFrustum( idDict& keys, const idDict& keptFrustum );
int			LightMapSplice( const idStr& text, const idList<LightCommit>& commits, idStr& out, idList<LightSpliceResult>& results, const char* onlyEntity = NULL );

// ---- Cross-TU helpers defined in LightEditor_easymode.cpp ----
void		AutoCaptureBase( const LightInfo& light, LightAutoBase& base );
bool		AutoAimSpot( LightInfo& light, LightAutoBase& base, const idVec3& aimPoint );
void		AutoAimSun( LightInfo& light, const LightAutoBase& base, const idVec3& viewForward );
bool		AutoAimLight( LightInfo& light, LightAutoBase& base, const idVec3& aimPoint, const idVec3* viewForward );
bool		AutoAimEmitterSpot( LightInfo& light, LightAutoBase& base, const idVec3& aimPoint );
bool		ModalAlignSphere( LightInfo& light, LightAutoBase& base, const idVec3& aimPoint );
bool		ModalLevelSpotRoll( LightInfo& light, const LightStoredFrame& frame );
bool		ModalPrepareEntry( LightInfo& light, LightInfo& entry, LightAutoBase& base, bool aimHit, const idVec3& aimPoint, const LightStoredFrame* spotFrame );
idVec3		SpotBoundsCenter( const idMat3& axis, const idVec3& target, const idVec3& right, const idVec3& up, float zNear, float zFar );
void		ModalScale( LightInfo& light, const LightInfo& base, float mouseX, float scaleSens );
void		ModalStretch( LightInfo& light, const LightInfo& base, float mouseX, float mouseY, float wheel, float scaleSens, float wheelSens );
void		ModalRotate( LightInfo& light, const LightInfo& base, float mouseX, float mouseY, float wheel, float rotSens, float rotWheelSens );
void		ModalColor( LightInfo& light, const LightInfo& base, float mouseX, float mouseY, float hueSens, float intSens, float maxIntensity );
void		LightStoredFrameFromDict( const idDict& args, const idVec3& nowOrigin, const idMat3& nowAxis, LightStoredFrame& frame );

// ---- Unified 4-in-1 3D gizmo (LightEditor_gizmo.cpp) ----
struct LightGizmoView
{
	float		m[16];
	float		p[16];
	idVec3		cameraPos;
	float		displayW;
	float		displayH;
};

bool			LightGizmoProjectPoint( const LightGizmoView& view, const idVec3& worldPos, idVec2& outScreen, float& outDepth );
void			LightGizmoScreenToRay( const LightGizmoView& view, const idVec2& screenPos, idVec3& outOrigin, idVec3& outDir );
float			LightGizmoWorldRadius( const LightGizmoView& view, const idVec3& center );
ELightGizmoPart	LightGizmoHitTest( const LightGizmoView& view, const idVec3& center, const idMat3& frameAxes, float worldRadius, const idVec2& mousePos );
float			LightGizmoStepRotate( LightGizmoState& state, const LightGizmoView& view, const idVec2& mousePos, bool fineMode );
void			LightGizmoApplyTranslate( LightInfo& cur, const LightInfo& base, const idVec3& startGizmoOrigin, const idVec3& axisDir, float deltaT, bool useSnap, float gridSnap );
void			LightGizmoApplyRotate( LightInfo& cur, const LightInfo& base, const idVec3& startGizmoOrigin, const idMat3& startLightAxis, const idVec3& ringAxis, float deltaDeg, bool useSnap, float angleSnap );
void			LightGizmoApplyUniformScale( LightInfo& cur, const LightInfo& base, float scaleFactor, bool useSnap, float scaleSnap );
float			LightGizmoApplyIntensity( LightInfo& cur, const idVec3& startTint, float startIntensity, float signedPx, bool fineMode, bool useSnap, float intensitySnap, float maxIntensity, idVec3& panelColorShown );
bool			DrawUnifiedLightGizmo( const LightGizmoView& view, LightGizmoState& state, LightInfo& cur, const LightInfo& curNotMoving,
									   bool localMode, bool useSnap, const float gridSnap[3], float angleSnap, float scaleSnap, float intensitySnap,
									   bool& panelTintValid, idVec3& panelTint, float& panelIntensity, idVec3& panelColorShown );

#if !defined( ID_RETAIL )
// ---- Cross-TU self-test helpers & entry points defined in LightEditor_selftest_core.cpp ----
bool		SelfTestNear( float a, float b, float epsilon );
void		SelfTestMerge( idDict& light, const idDict& d );
bool		SelfTestDeletes( const idDict& written, const char* key );
bool		SelfTestRoundTrip( const idDict& spawnArgs, LightInfo& first, LightInfo& second, idDict& written );

void		SelfTestSplice( LightSelfTest& test );
void		SelfTestGeometry( LightSelfTest& test );
void		SelfTestColor( LightSelfTest& test );
void		SelfTestEmitterKeys( LightSelfTest& test );
void		SelfTestEmitterGestures( LightSelfTest& test );
void		SelfTestKindSwitch( LightSelfTest& test );
void		SelfTestFixBatchB( LightSelfTest& test );
void		SelfTestChoicesC( LightSelfTest& test );
void		SelfTestAimStart( LightSelfTest& test );
void		SelfTestReviewFixesD( LightSelfTest& test );
void		SelfTestEmitterCosts( LightSelfTest& test );
void		SelfTestOpenMode( LightSelfTest& test );
#endif // !ID_RETAIL

} //namespace ImGuiTools

#endif // __LIGHTEDITOR_LOCAL_H__
