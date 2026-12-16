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

#include "precompiled.h"
#pragma hdrstop

#include "LightEditor.h"

#include "../imgui/BFGimgui.h"

#include "renderer/Material.h"
#include "renderer/Image.h"

#include "../../renderer/Emitter.h"

//puncho - DLE4a (R-DLE-5): the speaker splice API this file's scan and rewrite machinery now backs
#if defined( USE_SOUND_MIXER )
#include "../util/PointEntitySplice.h"
#include "../soundeditor/SoundEditor.h"	// WroteMapText
#endif // USE_SOUND_MIXER

// plan 3.7: easy mode tunables (tool-only: not networked, not saved in savegames)
idCVar le_traceDist( "le_traceDist", "8192", CVAR_TOOL | CVAR_FLOAT, "light editor: aim trace length in units", 64.0f, 131072.0f );
idCVar le_showLegend( "le_showLegend", "1", CVAR_TOOL | CVAR_BOOL | CVAR_ARCHIVE, "light editor: show the easy mode legend (H toggles)" );
idCVar le_startEasy( "le_startEasy", "0", CVAR_TOOL | CVAR_BOOL | CVAR_ARCHIVE, "light editor: editLights opens the easy overlay; 0 shows nothing until a light is picked, then the advanced panel (F switches either way)" );
idCVar le_logInput( "le_logInput", "0", CVAR_TOOL | CVAR_BOOL, "light editor: print every mouse button and wheel key event while the editor is open (WP-LE1 input check)" );
idCVar le_scaleSens( "le_scaleSens", "0.004", CVAR_TOOL | CVAR_FLOAT, "light editor: log-scale per mouse count in the Q and E modals (250 counts ~ x2.7)" );
idCVar le_wheelSens( "le_wheelSens", "0.10", CVAR_TOOL | CVAR_FLOAT, "light editor: log-scale per wheel click in the E modal" );
idCVar le_rotSens( "le_rotSens", "0.25", CVAR_TOOL | CVAR_FLOAT, "light editor: degrees per mouse count in the R modal" );
idCVar le_rotWheelSens( "le_rotWheelSens", "5.0", CVAR_TOOL | CVAR_FLOAT, "light editor: degrees per wheel click in the R modal" );
idCVar le_hueSens( "le_hueSens", "0.0015", CVAR_TOOL | CVAR_FLOAT, "light editor: hue turns per mouse count in the T modal (one wrap ~ 670 counts)" );
idCVar le_intSens( "le_intSens", "0.004", CVAR_TOOL | CVAR_FLOAT, "light editor: log-intensity per mouse count in the T modal" );
idCVar le_maxIntensity( "le_maxIntensity", "8.0", CVAR_TOOL | CVAR_FLOAT, "light editor: upper clamp of max( r, g, b ) in the T modal", 0.01f, 1000.0f );

namespace ImGuiTools
{

// plan 3.2: the keys the tool owns; easy mode queues and swallows all of them, advanced mode F and H
static const int easyKeys[ LightEditor::NUM_EASY_KEYS ] = { K_Q, K_E, K_R, K_T, K_F, K_H, K_MOUSE1, K_MOUSE2, K_MWHEELUP, K_MWHEELDOWN, K_ENTER, K_KP_ENTER };

static void AutoCaptureBase( const LightInfo& light, LightAutoBase& base );

// an emitter's shape is the light's type, never chosen on its own
static int ShapeForLightType( ELightType type )
{
	if( type == LIGHT_SPOT )
	{
		return EM_SPOT;
	}
	return ( type == LIGHT_SUN ) ? EM_SUN : EM_OMNI;
}

static ELightType LightTypeForShape( int shape )
{
	if( shape == EM_SPOT )
	{
		return LIGHT_SPOT;
	}
	return ( shape == EM_SUN ) ? LIGHT_SUN : LIGHT_POINT;
}

// adds the keys of from that start with prefix to to
static void CopyPrefixKeys( const idDict& from, idDict& to, const char* prefix )
{
	for( const idKeyValue* kv = from.MatchPrefix( prefix ); kv != NULL; kv = from.MatchPrefix( prefix, kv ) )
	{
		to.Set( kv->GetKey(), kv->GetValue() );
	}
}

// ---- WP-J21: emit_glow is every light's key ( read as the fog keys are ), not one of the emitter block's, though it shares
// the block's prefix: a light that has it carries no emitter block for it, and the Emitter tab does not take it for a kept
// block. Cancel and the checkpoints copy it with the prefix keys, which puts back exactly what the light had ----
static const char* const LIGHT_EMIT_GLOW_KEY = "emit_glow";
static const char* const LIGHT_EMIT_CAUSTICS_KEY = "emit_caustics";		// the same: idLight reads it of every light

// true when d has a key that starts with prefix other than these two
static bool HasEmitterBlockKey( const idDict& d, const char* prefix )
{
	for( const idKeyValue* kv = d.MatchPrefix( prefix ); kv != NULL; kv = d.MatchPrefix( prefix, kv ) )
	{
		if( kv->GetKey().Icmp( LIGHT_EMIT_GLOW_KEY ) != 0 && kv->GetKey().Icmp( LIGHT_EMIT_CAUSTICS_KEY ) != 0 )
		{
			return true;
		}
	}
	return false;
}
// ---- END WP-J21 ----

// ---- WP-J27: the light's own bloom, the bloom_* keys ( LightBloom ). They start with bloom_, so none is an emitter block key,
// and Cancel and the checkpoints need nothing beyond ToDict for them: it writes or deletes every one of them ----

// the float of a bloom key clamped to [ minValue, maxValue ], as idLight::ParseBloomStyle reads it; false, and value left as it
// was, where the key is absent or not a number ( idMath::ClampFloat would pass a NaN through )
static bool LightBloomKeyFloat( const idDict* d, const char* key, float minValue, float maxValue, float& value )
{
	const idKeyValue* kv = d->FindKey( key );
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

// a float bloom key written where it is not its default, else deleted
static void LightBloomSetFloat( idDict* d, const char* key, float value, float defaultValue )
{
	if( value != defaultValue )
	{
		d->Set( key, idStr( value ) );
	}
	else
	{
		d->Set( key, "" );
	}
}

// the keys' defaults: the view's shape, strength 1, the view's hot boost, and the System Options rows' defaults for the star's
// and the glow's values ( R_BloomStyleDefaults )
void LightBloom::Defaults()
{
	renderBloomStyle_t star;
	renderBloomStyle_t glow;
	R_BloomStyleDefaults( star, BLOOM_STYLE_STAR );
	R_BloomStyleDefaults( glow, BLOOM_STYLE_GLOW );

	shape = BLOOM_STYLE_VIEW;
	intensity = 1.0f;
	hotBoostOwn = false;
	hotBoost = 0.0f;
	spikes = star.spikes;
	spikeRotation = star.spikeRotation;
	spikeRadius = star.spikeRadius;
	spikeBlur = star.spikeBlur;
	spikeSpread = star.spikeSpread;
	spikeRatio = star.spikeRatio;
	spikeRinging = star.spikeRinging;
	spikeShift = star.spikeShift;
	spikeFalloff = star.spikeFalloff;
	glowRadius = glow.glowRadius;
	glare = glow.glare;
}

// every shape's keys, with idLight::ParseBloomStyle's defaults and clamps: a shape other than 1 or 2 is the view's, a value
// that is not a number its key's default, and a hot boost that is not a number as no key
void LightBloom::FromDict( const idDict* e )
{
	Defaults();

	const int shapeRead = e->GetInt( BLOOM_KEY_SHAPE, "0" );
	shape = ( shapeRead == BLOOM_STYLE_STAR || shapeRead == BLOOM_STYLE_GLOW ) ? shapeRead : BLOOM_STYLE_VIEW;
	LightBloomKeyFloat( e, BLOOM_KEY_INTENSITY, 0.0f, 4.0f, intensity );
	hotBoostOwn = LightBloomKeyFloat( e, BLOOM_KEY_HOT_BOOST, 0.0f, 8.0f, hotBoost );

	const idKeyValue* spikesKey = e->FindKey( BLOOM_KEY_SPIKES );
	if( spikesKey != NULL )
	{
		spikes = idMath::ClampInt( 1, 7, atoi( spikesKey->GetValue() ) );
	}
	LightBloomKeyFloat( e, BLOOM_KEY_SPIKE_ROTATION, 0.0f, 1.0f, spikeRotation );
	LightBloomKeyFloat( e, BLOOM_KEY_SPIKE_RADIUS, 0.0f, 1.0f, spikeRadius );
	LightBloomKeyFloat( e, BLOOM_KEY_SPIKE_BLUR, 0.0f, 1.0f, spikeBlur );
	LightBloomKeyFloat( e, BLOOM_KEY_SPIKE_SPREAD, 0.0f, 1.0f, spikeSpread );
	LightBloomKeyFloat( e, BLOOM_KEY_SPIKE_RATIO, -1.0f, 1.0f, spikeRatio );
	LightBloomKeyFloat( e, BLOOM_KEY_SPIKE_RINGING, 0.0f, 1.0f, spikeRinging );
	LightBloomKeyFloat( e, BLOOM_KEY_SPIKE_SHIFT, 0.0f, 1.0f, spikeShift );
	LightBloomKeyFloat( e, BLOOM_KEY_SPIKE_FALLOFF, 0.0f, 1.0f, spikeFalloff );
	LightBloomKeyFloat( e, BLOOM_KEY_GLOW_RADIUS, 0.0f, 1.0f, glowRadius );
	LightBloomKeyFloat( e, BLOOM_KEY_GLARE, 0.0f, 1.0f, glare );
}

// a key only where it is not its default, deleted where it is ( as the fog keys ), every shape's; bloom_hot_boost only where
// the light has its own, where 0 is written too
void LightBloom::ToDict( idDict* e ) const
{
	LightBloom defaults;
	defaults.Defaults();

	e->Set( BLOOM_KEY_SHAPE, ( shape != BLOOM_STYLE_VIEW ) ? idStr( shape ).c_str() : "" );
	LightBloomSetFloat( e, BLOOM_KEY_INTENSITY, intensity, defaults.intensity );
	e->Set( BLOOM_KEY_HOT_BOOST, hotBoostOwn ? idStr( hotBoost ).c_str() : "" );
	e->Set( BLOOM_KEY_SPIKES, ( spikes != defaults.spikes ) ? idStr( spikes ).c_str() : "" );
	LightBloomSetFloat( e, BLOOM_KEY_SPIKE_ROTATION, spikeRotation, defaults.spikeRotation );
	LightBloomSetFloat( e, BLOOM_KEY_SPIKE_RADIUS, spikeRadius, defaults.spikeRadius );
	LightBloomSetFloat( e, BLOOM_KEY_SPIKE_BLUR, spikeBlur, defaults.spikeBlur );
	LightBloomSetFloat( e, BLOOM_KEY_SPIKE_SPREAD, spikeSpread, defaults.spikeSpread );
	LightBloomSetFloat( e, BLOOM_KEY_SPIKE_RATIO, spikeRatio, defaults.spikeRatio );
	LightBloomSetFloat( e, BLOOM_KEY_SPIKE_RINGING, spikeRinging, defaults.spikeRinging );
	LightBloomSetFloat( e, BLOOM_KEY_SPIKE_SHIFT, spikeShift, defaults.spikeShift );
	LightBloomSetFloat( e, BLOOM_KEY_SPIKE_FALLOFF, spikeFalloff, defaults.spikeFalloff );
	LightBloomSetFloat( e, BLOOM_KEY_GLOW_RADIUS, glowRadius, defaults.glowRadius );
	LightBloomSetFloat( e, BLOOM_KEY_GLARE, glare, defaults.glare );
}

// field by field: hotBoost counts only where the light has its own
bool LightBloom::Same( const LightBloom& other ) const
{
	return shape == other.shape && intensity == other.intensity && hotBoostOwn == other.hotBoostOwn
		   && ( !hotBoostOwn || hotBoost == other.hotBoost ) && spikes == other.spikes && spikeRotation == other.spikeRotation
		   && spikeRadius == other.spikeRadius && spikeBlur == other.spikeBlur && spikeSpread == other.spikeSpread
		   && spikeRatio == other.spikeRatio && spikeRinging == other.spikeRinging && spikeShift == other.spikeShift
		   && spikeFalloff == other.spikeFalloff && glowRadius == other.glowRadius && glare == other.glare;
}
// ---- END WP-J27 ----

// applies the prefix keys of d to to, as idGameEdit::EntityChangeSpawnArgs applies them ("" deletes)
static void ApplyPrefixKeys( idDict& to, const idDict& d, const char* prefix )
{
	for( const idKeyValue* kv = d.MatchPrefix( prefix ); kv != NULL; kv = d.MatchPrefix( prefix, kv ) )
	{
		if( kv->GetValue().IsEmpty() )
		{
			to.Delete( kv->GetKey() );
		}
		else
		{
			to.Set( kv->GetKey(), kv->GetValue() );
		}
	}
}

// Cancel means no change. The emit keys stay on a light switched to Texture, so the original's
// ToDict cannot undo a switch: this rewrites the prefix part of d (that ToDict output, bound for a
// light whose keys are current) so the light ends with exactly original's keys
static void RestorePrefixKeys( const idDict& original, const idDict& current, idDict& d, const char* prefix )
{
	idDict touched;
	CopyPrefixKeys( d, touched, prefix );
	CopyPrefixKeys( current, touched, prefix );
	for( int i = 0; i < touched.GetNumKeyVals(); i++ )
	{
		const idKeyValue* kv = touched.GetKeyVal( i );
		d.Set( kv->GetKey(), original.GetString( kv->GetKey(), "" ) );
	}

	// a key the original had that neither ToDict nor the light has now
	for( int i = 0; i < original.GetNumKeyVals(); i++ )
	{
		const idKeyValue* kv = original.GetKeyVal( i );
		d.Set( kv->GetKey(), kv->GetValue() );
	}
}

// RV-C-ET-01: an easy-mode checkpoint is a LightInfo, and its ToDict cannot undo the keys it does not write
// (the emitter "1" an Emitter tab wrote). So a checkpoint also keeps the emit keys the light has once 'undo'
// is applied to it: the live keys with undo's ToDict on top (a gesture between the snapshot and now changes
// only keys that ToDict writes)
static void CheckpointKeys( const idDict& live, const LightInfo& undo, idDict& emitKeys )
{
	LightInfo copy = undo;
	idDict d;
	copy.ToDict( &d );

	emitKeys.Clear();
	CopyPrefixKeys( live, emitKeys, "emit" );
	ApplyPrefixKeys( emitKeys, d, "emit" );
}

// the dict that undoes a checkpoint on a light whose keys are 'live' now: undo's ToDict, its emit keys set
// back to the checkpoint's, as Cancel sets them back to the selection's
static void CheckpointUndoDict( const LightInfo& undo, const idDict& live, const idDict& emitKeys, idDict& d )
{
	LightInfo copy = undo;
	copy.ToDict( &d );
	RestorePrefixKeys( emitKeys, live, d, "emit" );
}

// TRACK J ( J-d editor, C4 ): the dict a commit takes to the .map and the in-memory map. ToDict writes only emitter "0" for
// a block a Texture switch kept ( the emit_* keys stay on the entity, so switching back is free ), which was right for the
// live entity and wrong for the map: emit keys edited before the switch never reached the file. The light's live emit keys
// go in first, then ToDict over them
static void LightCommitDict( LightInfo& light, const idDict* live, idDict& d )
{
	if( live != NULL )
	{
		CopyPrefixKeys( *live, d, "emit" );
	}
	light.ToDict( &d );
	// TRACK J ( J-d editor, V9 ): a kept block's values go to the map as they are on the light, but its shape is the light's
	// type now: left as it was, an omni's block on a light since made a spot came back as an omni when "emitter" was set to
	// 1 in TrenchBroom. ToDict itself still writes only emitter "0" for a kept block. The names are EM_OMNI, EM_SPOT and
	// EM_SUN's ( renderer/Emitter.cpp ), in ELightType's order
	if( light.hasEmitterBlock && !light.emitter.enabled )
	{
		static const char* const shapeNames[] = { "omni", "spot", "sun" };
		d.Set( "emit_shape", shapeNames[ idMath::ClampInt( 0, 2, ( int )light.lightType ) ] );
	}
}

// the intensity auto range reads: the brightest channel of _color
static float LightIntensity( const LightInfo& light )
{
	return Max3( light.color.x, light.color.y, light.color.z );
}

// both full angles clamped to 1..120 degrees, with the half-angle tangents kept in step
static void SetEmitterCone( emitterData_t& e, float coneH, float coneV )
{
	e.coneH = idMath::ClampFloat( 1.0f, 120.0f, coneH );
	e.coneV = idMath::ClampFloat( 1.0f, 120.0f, coneV );
	e.tanHalfH = idMath::Tan( DEG2RAD( e.coneH * 0.5f ) );
	e.tanHalfV = idMath::Tan( DEG2RAD( e.coneV * 0.5f ) );
}

static void SetEmitterConeFromTan( emitterData_t& e, float tanHalfH, float tanHalfV )
{
	SetEmitterCone( e, RAD2DEG( 2.0f * idMath::ATan( tanHalfH ) ), RAD2DEG( 2.0f * idMath::ATan( tanHalfV ) ) );
}

static const float EMITTER_MIN_RANGE = 24.0f;

// a spot's range is written R R R; an omni or sun box is scaled as a whole so that its largest
// component is the range, and no component goes below 1
static void SetEmitterRange( LightInfo& light, float range )
{
	range = Max( range, EMITTER_MIN_RANGE );
	if( light.lightType == LIGHT_SPOT )
	{
		light.lightRadius.Set( range, range, range );
		light.equalRadius = true;
		return;
	}

	const float largest = EM_Range( light.lightRadius );
	if( largest < 1.0f )
	{
		light.lightRadius.Set( range, range, range );
	}
	else
	{
		light.lightRadius *= range / largest;
	}
	for( int i = 0; i < 3; i++ )
	{
		light.lightRadius[ i ] = Max( light.lightRadius[ i ], 1.0f );
	}
}

static void ClampEmitterStart( LightInfo& light )
{
	light.emitter.start = idMath::ClampFloat( 0.0f, Max( EM_Range( light.lightRadius ) - 1.0f, 0.0f ), light.emitter.start );
}

// G0 5, "auto range in force", as the editor holds it: an emitter omni or spot whose autoRange is on
// and whose curve has a reach factor. The last condition, a range in step, is tested when the light
// is read and when a kept block comes back (EmitterAutoRangeOnRead); a light that fails it is held with
// autoRange off, so it is not tested again on every edit, and a falloff edit applies the flag as it
// stands (G0 5)
static bool EmitterAutoRangeInForce( const LightInfo& light )
{
	if( !light.emitter.enabled || light.lightType == LIGHT_SUN || !light.autoRange )
	{
		return false;
	}
	return EM_ReachFactor( light.emitter.falloff, LightIntensity( light ) ) > 0.0f;
}

// G0 5, "a hand-set range wins": the auto range flag as read from the keys ('stored'), turned off when
// the light is an emitter omni or spot whose curve has a reach factor and whose range is out of step
// with it. ToDict then writes emit_auto_range "0". A curve without a reach keeps the stored flag
static void EmitterAutoRangeOnRead( LightInfo& light, bool stored )
{
	light.autoRange = stored;
	if( !stored || !light.emitter.enabled || light.lightType == LIGHT_SUN )
	{
		return;
	}

	const float intensity = LightIntensity( light );
	if( EM_ReachFactor( light.emitter.falloff, intensity ) > 0.0f && !EM_RangeInStep( light.emitter, intensity, EM_Range( light.lightRadius ) ) )
	{
		light.autoRange = false;
	}
}

// an intensity, size, start or falloff edit: under auto range the range follows the reach. A sun
// is not attenuated and keeps its box
static void EmitterReachChanged( LightInfo& light )
{
	if( !light.emitter.enabled || light.lightType == LIGHT_SUN )
	{
		return;
	}

	light.emitter.size = Max( light.emitter.size, 1.0f );
	if( EmitterAutoRangeInForce( light ) )
	{
		SetEmitterRange( light, EM_AutoRange( light.emitter, LightIntensity( light ) ) );
	}
	ClampEmitterStart( light );
}

// the Falloff control: a reach edit like any other. A curve that gains a reach factor (from linear or
// smooth) applies the flag as it stands: on, the range becomes the auto range; off, the range is kept.
// No in-step test here (G0 5, corrected 01:00, F-C-01 / DP-T5-01): a round trip through linear changes
// nothing, and a range set by hand under linear turned the flag off when it was set
static void EmitterSetFalloff( LightInfo& light, int falloff )
{
	light.emitter.falloff = falloff;
	EmitterReachChanged( light );
}

// the range was set (a radius or range drag, Q, the wheel, the gizmo, the aim under auto range):
// the limits apply, and under auto range the size follows so the reach stays the one asked for
static void EmitterRangeSet( LightInfo& light )
{
	if( !light.emitter.enabled || light.lightType == LIGHT_SUN )
	{
		return;
	}

	SetEmitterRange( light, EM_Range( light.lightRadius ) );
	ClampEmitterStart( light );
	if( EmitterAutoRangeInForce( light ) )
	{
		light.emitter.size = EM_AutoSize( light.emitter, LightIntensity( light ), EM_Range( light.lightRadius ) );
	}
}

// a range edit by the mapper (a range or radius field, Q, E's wheel, the gizmo; not the aim, which never
// sets the range of a curve without a reach), 'rangeBefore' being the range the edit started from:
// EmitterRangeSet, and on an emitter omni or spot whose curve has no reach factor (linear, smooth) a
// changed range turns auto range off, because the mapper took it in hand (G0 5, F-C-01)
static void EmitterRangeEdited( LightInfo& light, float rangeBefore )
{
	EmitterRangeSet( light );
	if( !light.emitter.enabled || light.lightType == LIGHT_SUN )
	{
		return;
	}
	if( EM_ReachFactor( light.emitter.falloff, LightIntensity( light ) ) == 0.0f && EM_Range( light.lightRadius ) != rangeBefore )
	{
		light.autoRange = false;
	}
}

// Range, Radius and Size drag at 1 % of their value per pixel, so a long throw is as quick to set as a
// short one; never slower than a quarter unit
static float DragSpeedFor( float value )
{
	return Max( idMath::Fabs( value ) * 0.01f, 0.25f );
}

// either control writes _color = hue * intensity. A changed intensity is a reach edit: under auto
// range an emitter's range follows it. A texture light only gets the colour
static void PanelSetColor( LightInfo& light, const idVec3& hue, float intensity )
{
	const float before = LightIntensity( light );
	light.color = hue * Max( intensity, 0.0f );
	if( LightIntensity( light ) != before )
	{
		EmitterReachChanged( light );
	}
}

// ---- TRACK J ( J-d editor ): the panel's tint and intensity ----
// ( the owner, 2026-12-02: "When I adjust the tint of the light, it automatically drops the intensity down, and it stays down,
// even though I try adjusting the tint back up; fix that so they move together in a sensible way, but if I want the light blown
// out, I can ramp up the intensity outside the tint." ) The panel used to split _color again every frame into its brightest
// channel and the colour over it, so a tint darkened in the picker became a lower intensity under a full-bright hue. Now the
// panel keeps the pair: a tint ( a colour with its own brightness, channels 0 to 1 ) and an intensity ( a multiplier ), and
// writes _color = tint * intensity. _color stays the only stored key

// a stored _color as the pair: the intensity is what the brightest channel has above white, never below 1, and the tint is
// the colour over it. A light at or below white shows intensity 1 and its own colour; a brighter one shows the excess as intensity
static void PanelTintSplit( const idVec3& color, idVec3& tint, float& intensity )
{
	intensity = Max( 1.0f, Max3( color.x, color.y, color.z ) );
	tint.Set( color.x / intensity, color.y / intensity, color.z / intensity );		// a division, so the brightest channel of a blown-out colour is exactly 1
}

// called every frame before the two controls: the pair is split again only when the light's colour is no longer the one the
// pair stands for ( 'shown' ), which is a change from outside the two controls: a selection ( 'valid' cleared by Reset ), an
// undo or redo, Cancel, the T modal, Easy Mode, a reload. A type switch keeps the colour, and so the pair
static void PanelTintSync( const idVec3& color, bool& valid, idVec3& shown, idVec3& tint, float& intensity )
{
	if( valid && color == shown )
	{
		return;
	}
	PanelTintSplit( color, tint, intensity );
	shown = color;
	valid = true;
}

// either control writes _color = tint * intensity and notes it as the colour the pair stands for
static void PanelTintSet( LightInfo& light, const idVec3& tint, float intensity, idVec3& shown )
{
	PanelSetColor( light, tint, intensity );
	shown = light.color;
}
// ---- END TRACK J ----

// ---- TRACK J ( J-d editor, C8 and C10 ): what no panel or gizmo edit may leave on the light ----

static bool PanelFloatBad( float f )
{
	return IEEE_FLT_IS_NAN( f ) || IEEE_FLT_IS_INF( f );
}

// a value typed as "nan" or "inf" passes every clamp ( both of a clamp's tests are false for a NaN ) and would reach the
// renderer and the .map: such a float goes back to what it was before the frame
static void PanelGuardFloats( float* now, const float* was, int count )
{
	for( int i = 0; i < count; i++ )
	{
		if( PanelFloatBad( now[ i ] ) )
		{
			now[ i ] = PanelFloatBad( was[ i ] ) ? 0.0f : was[ i ];
		}
	}
}

// run over 'light' after a frame of the panel that changed it, 'was' being the light before that frame. Floats that are
// not numbers go back. A texture point light's or a sun's radius stays at 1 or more where the frame changed it ( the
// renderer divides by each radius: R_ComputePointLightProjectionMatrix, R_ComputeParallelLightProjectionMatrix ), and a
// texture spot's target, right or up that the frame made ( next to ) zero goes back ( R_ComputeSpotLightProjectionMatrix
// divides by their lengths ). A light that came with such values is not touched until it is edited
static void PanelGuardEdits( LightInfo& light, const LightInfo& was )
{
	PanelGuardFloats( light.origin.ToFloatPtr(), was.origin.ToFloatPtr(), 3 );
	PanelGuardFloats( light.angles.ToFloatPtr(), was.angles.ToFloatPtr(), 3 );
	PanelGuardFloats( light.lightRadius.ToFloatPtr(), was.lightRadius.ToFloatPtr(), 3 );
	PanelGuardFloats( light.lightCenter.ToFloatPtr(), was.lightCenter.ToFloatPtr(), 3 );
	PanelGuardFloats( light.lightTarget.ToFloatPtr(), was.lightTarget.ToFloatPtr(), 3 );
	PanelGuardFloats( light.lightRight.ToFloatPtr(), was.lightRight.ToFloatPtr(), 3 );
	PanelGuardFloats( light.lightUp.ToFloatPtr(), was.lightUp.ToFloatPtr(), 3 );
	PanelGuardFloats( light.lightStart.ToFloatPtr(), was.lightStart.ToFloatPtr(), 3 );
	PanelGuardFloats( light.lightEnd.ToFloatPtr(), was.lightEnd.ToFloatPtr(), 3 );
	PanelGuardFloats( light.color.ToFloatPtr(), was.color.ToFloatPtr(), 3 );
	PanelGuardFloats( &light.fogParm3, &was.fogParm3, 1 );
	PanelGuardFloats( &light.fogAlbedo, &was.fogAlbedo, 1 );
	PanelGuardFloats( &light.fogEmission, &was.fogEmission, 1 );
	PanelGuardFloats( &light.fogEdge, &was.fogEdge, 1 );
	PanelGuardFloats( &light.lampRadius, &was.lampRadius, 1 );
	PanelGuardFloats( &light.shadowSoftness, &was.shadowSoftness, 1 );
	PanelGuardFloats( &light.sunAngle, &was.sunAngle, 1 );
	// the emitter block's floats are one run, size to effectPhase ( emitterData_t has no padding, renderer/Emitter.h )
	PanelGuardFloats( &light.emitter.size, &was.emitter.size, ( int )( ( offsetof( emitterData_t, enabled ) - offsetof( emitterData_t, size ) ) / sizeof( float ) ) );

	if( light.emitter.enabled )
	{
		return;		// an emitter's range and cone have their own limits ( SetEmitterRange, SetEmitterCone )
	}
	if( light.lightType == LIGHT_SPOT )
	{
		if( light.lightTarget != was.lightTarget && light.lightTarget.LengthSqr() < 1e-3f )
		{
			light.lightTarget = was.lightTarget;
		}
		if( light.lightRight != was.lightRight && light.lightRight.LengthSqr() < 1e-3f )
		{
			light.lightRight = was.lightRight;
		}
		if( light.lightUp != was.lightUp && light.lightUp.LengthSqr() < 1e-3f )
		{
			light.lightUp = was.lightUp;
		}
	}
	else if( light.lightRadius != was.lightRadius )
	{
		for( int i = 0; i < 3; i++ )
		{
			light.lightRadius[ i ] = Max( light.lightRadius[ i ], 1.0f );
		}
	}
}

// TRACK J ( J-d editor, V7 ): a DragFloat that does not take a typed "nan" or "inf". PanelGuardEdits is too late for the
// fields whose edit runs a limit at once: Max( nan, 24 ) is 24, so a nan typed into Start or Range collapsed the range
// before the guard saw anything wrong
static bool PanelDragFloat( const char* label, float* value, float speed, float minValue, float maxValue, const char* format, ImGuiSliderFlags flags )
{
	const float was = *value;
	if( !ImGui::DragFloat( label, value, speed, minValue, maxValue, format, flags ) )
	{
		return false;
	}
	if( PanelFloatBad( *value ) )
	{
		*value = was;
		return false;
	}
	return true;
}

// three radii, each dragged at its own speed ( one speed from the largest made a 32-unit z on a 2048 box jump 20 units a
// pixel ) and held at 1 or more, typed values too
static bool PanelDragRadii( const char* id, idVec3& radii )
{
	bool changed = false;
	ImGui::PushID( id );
	const float width = ( ImGui::CalcItemWidth() - 2.0f * ImGui::GetStyle().ItemInnerSpacing.x ) * ( 1.0f / 3.0f );
	ImGui::PushItemWidth( width );
	for( int i = 0; i < 3; i++ )
	{
		static const char* const formats[] = { "X: %.1f", "Y: %.1f", "Z: %.1f" };
		ImGui::PushID( i );
		changed |= PanelDragFloat( "##v", &radii[ i ], DragSpeedFor( radii[ i ] ), 1.0f, 131072.0f, formats[ i ], ImGuiSliderFlags_AlwaysClamp );
		ImGui::PopID();
		if( i < 2 )
		{
			ImGui::SameLine( 0.0f, ImGui::GetStyle().ItemInnerSpacing.x );
		}
	}
	ImGui::PopItemWidth();
	ImGui::PopID();
	return changed;
}
// ---- END TRACK J ----

// an emitter omni's lamp is at origin + axis * light_center (the bulb), so its gizmo is drawn there;
// every other light's at its origin
static idVec3 LightGizmoOrigin( const LightInfo& light )
{
	if( light.emitter.enabled && light.lightType == LIGHT_POINT && light.hasCenter )
	{
		return light.origin + light.angles.ToMat3() * light.lightCenter;
	}
	return light.origin;
}

// the origin a gizmo at 'gizmoOrigin' gives, with the light's angles already updated: the gizmo turns
// an emitter omni about its bulb
static idVec3 LightOriginFromGizmo( const LightInfo& light, const idVec3& gizmoOrigin )
{
	if( light.emitter.enabled && light.lightType == LIGHT_POINT && light.hasCenter )
	{
		return gizmoOrigin - light.angles.ToMat3() * light.lightCenter;
	}
	return gizmoOrigin;
}

// G0 9 (RV-C-ET-08): FromDict ticks Equilateral for any light with equal radii; on an emitter omni the
// mapper's untick lasts the session ('unticked'), so the panel shows three radii again after a re-read.
// equalRadius only picks the panel's rows and how ToDict writes equal radii, so the keys do not change
static void EquilateralForSession( LightInfo& light, bool unticked )
{
	if( unticked && light.emitter.enabled && light.lightType == LIGHT_POINT )
	{
		light.equalRadius = false;
	}
}

// the block a light gets when it first becomes an emitter: every field set, pads cleared
static void SeedEmitter( emitterData_t& e, ELightType type )
{
	memset( &e, 0, sizeof( e ) );
	e.enabled = true;
	e.shape = ShapeForLightType( type );
	e.falloff = EMF_INVSQUARE_CLAMPED;
	e.pattern = EMP_NONE;
	e.effect = EME_NONE;
	e.size = 96.0f;
	e.start = 0.0f;
	SetEmitterCone( e, 60.0f, 60.0f );
	e.penumbra = 0.2f;
	e.squareness = 2.0f;
	e.patternStrength = 0.0f;
	e.patternScale = 1.0f;
	e.patternPhase = 0.0f;
	e.effectSpeed = 1.0f;
	e.effectAmount = 1.0f;
	e.effectPhase = 0.0f;
	e.energyClamp = true;
}

// what the type radio gives an emitter, 'before' being the light before the switch (G0 9, shape
// switch). The rotation is the lamp's and stays, except that a light with none becoming a spot points
// down. With auto range in force the range is the auto range; otherwise an omni and a spot keep it (a
// spot's range is the omni's largest radius and the reverse), a linear or smooth curve and a hand-set
// range included. Coming from a sun, whose radius is a box: the auto range when the flag is on and the
// curve has a reach, else 300. A sun keeps today's sun box
static void ApplyEmitterShapeDefaults( LightInfo& light, const LightInfo& before )
{
	if( !light.emitter.enabled )
	{
		return;
	}

	light.emitter.shape = ShapeForLightType( light.lightType );
	light.angles = before.angles;
	if( light.lightType == LIGHT_SUN )
	{
		return;
	}

	if( light.lightType == LIGHT_SPOT && before.angles.pitch == 0.0f && before.angles.yaw == 0.0f && before.angles.roll == 0.0f )
	{
		light.angles.Set( 90.0f, 0.0f, 0.0f );
	}

	// autoRange and the curve came over with the block, so in force here is in force before the switch
	const float intensity = LightIntensity( light );
	const bool hasReach = ( EM_ReachFactor( light.emitter.falloff, intensity ) > 0.0f );
	if( before.lightType == LIGHT_SUN )
	{
		SetEmitterRange( light, ( light.autoRange && hasReach ) ? EM_AutoRange( light.emitter, intensity ) : 300.0f );
	}
	else if( EmitterAutoRangeInForce( light ) )
	{
		SetEmitterRange( light, EM_AutoRange( light.emitter, intensity ) );
	}
	else
	{
		SetEmitterRange( light, EM_Range( before.lightRadius ) );
	}
	ClampEmitterStart( light );
}

// a texture spot's frustum read as an emitter: the beam is the target, the left axis minus the right
// vector made perpendicular to it, both turned by the light's rotation; the cone from the frustum's
// slopes, the range out to the far plane
static void TextureSpotToEmitter( LightInfo& light )
{
	// TRACK J ( WP-J22 ): the reading itself is EM_FromTextureLight's ( Emitter.cpp ), shared with the retail maps' converter
	emitterFrustumSpot_t spot;
	if( !EM_FromTextureLight( light.lightTarget, light.lightRight, light.lightUp, light.lightStart, light.lightEnd, light.explicitStartEnd, spot ) )
	{
		// no beam to read: the rotation stays and the seed's cone does
		SetEmitterRange( light, 256.0f );
	}
	else
	{
		light.angles = ( spot.beamFrame * light.angles.ToMat3() ).ToAngles();

		SetEmitterCone( light.emitter, spot.coneH, spot.coneV );
		SetEmitterRange( light, spot.range );

		// an explicit light_start was a lit gap in front of the lamp: the emitter starts at the near
		// plane. Without one the start is what the block had (0 for a new block), so a spot switched
		// to Texture and back keeps it; the caller clamps it to the range
		if( light.explicitStartEnd )
		{
			light.emitter.start = spot.zNear;
		}
	}
	// TRACK J end

	// never read on an emitter, and deleted by ToDict
	light.lightTarget.Zero();
	light.lightRight.Zero();
	light.lightUp.Zero();
	light.lightStart.Zero();
	light.lightEnd.Zero();
	light.explicitStartEnd = false;
}

// TRACK J ( WP-J26 ): the light's material is one the game refuses at emit_texture 1 and 2 ( EM_TextureMaterialRefused ); none
// named is lights/squarelight1, which is not
static bool LightTextureRefused( const LightInfo& light )
{
	return light.strTexture.Length() > 0 && EM_TextureMaterialRefused( declManager->FindMaterial( light.strTexture, false ) );
}

// ---- TRACK J ( WP-J26, Carbon's review 2 and 3 ) ----
// the Texture combo's pick refused: a fog, blend or ambient material on an emitter at emit_texture 1 or 2, which the game would draw
// at 0 ( EM_ResolveTextureMaterial ) while the editor held 1 or 2
static bool TexturePickRefused( const LightInfo& light, const char* name )
{
	const bool takesTexture = light.pictureEmitter || ( light.emitter.enabled && light.emitter.textureMode == EMT_COLOR );
	return takesTexture && name[0] != '\0' && EM_TextureMaterialRefused( declManager->FindMaterial( name, false ) );
}

// the emit keys that shape the curve: not the switch, emit_texture, emit_glow ( WP-J21 ) or the effect's, which apply at 2 too
static const char* const LIGHT_CURVE_KEYS[] = { "emit_shape", "emit_auto_range", "emit_falloff", "emit_size", "emit_start", "emit_clamp", "emit_cone",
												"emit_penumbra", "emit_square", "emit_pattern", "emit_pattern_strength", "emit_pattern_scale", "emit_pattern_phase"
											  };

static bool HasCurveKey( const idDict& d )
{
	for( int i = 0; i < ( int )( sizeof( LIGHT_CURVE_KEYS ) / sizeof( LIGHT_CURVE_KEYS[0] ) ); i++ )
	{
		if( d.GetString( LIGHT_CURVE_KEYS[i] )[0] != '\0' )
		{
			return true;
		}
	}
	return false;
}

static const char* const LIGHT_FRUSTUM_KEYS[] = { "light_target", "light_right", "light_up", "light_start", "light_end" };
// the keys a light's rotation is read from ( ParseSpawnArgsToRenderLight, FromDict ): a frustum's vectors are in that frame
static const char* const LIGHT_ROTATION_KEYS[] = { "light_rotation", "rotation", "light_angles", "angles", "angle" };

// a texture light's shape as 'from' has it: its frustum keys and the rotation keys whose frame they are in, in 'to' ( cleared first;
// nothing without light_right, light_target and light_up; an empty value, a deletion in a ToDict output, is not copied )
static void CopyFrustumKeys( const idDict& from, idDict& to )
{
	to.Clear();
	if( from.GetString( "light_right" )[0] == '\0' || from.GetString( "light_target" )[0] == '\0' || from.GetString( "light_up" )[0] == '\0' )
	{
		return;
	}
	for( int i = 0; i < ( int )( sizeof( LIGHT_FRUSTUM_KEYS ) / sizeof( LIGHT_FRUSTUM_KEYS[0] ) ); i++ )
	{
		const char* value = from.GetString( LIGHT_FRUSTUM_KEYS[i] );
		if( value[0] != '\0' )
		{
			to.Set( LIGHT_FRUSTUM_KEYS[i], value );
		}
	}
	for( int i = 0; i < ( int )( sizeof( LIGHT_ROTATION_KEYS ) / sizeof( LIGHT_ROTATION_KEYS[0] ) ); i++ )
	{
		const char* value = from.GetString( LIGHT_ROTATION_KEYS[i] );
		if( value[0] != '\0' )
		{
			to.Set( LIGHT_ROTATION_KEYS[i], value );
		}
	}
}
// ---- END TRACK J ----

// the Emitter tab: the emit keys the light kept come back (emitter forced on), a light without them
// gets the seed; a spot's frustum becomes its direction, cone and range
static void SwitchToEmitter( LightInfo& light, const idDict& spawnArgs )
{
	idDict block;
	CopyPrefixKeys( spawnArgs, block, "emit" );
	block.Delete( "emitter" );
	block.Delete( LIGHT_EMIT_GLOW_KEY );		// WP-J21: not the block's; the light keeps it as it is ( LightInfo::emitGlow )
	block.Delete( LIGHT_EMIT_CAUSTICS_KEY );
	// TRACK J ( WP-J26, Carbon's review 3 ): emit_texture is no curve key, so a light that kept only it ( a converted light at 2 ) is
	// seeded; its mode comes back below. A light read at 2 without curve keys is seeded too, although the preview has written its
	// whole block onto the light since ( ToDict at 2 ); its effect, which plays at 2, stays
	const int keptTextureMode = EM_ParseTextureMode( spawnArgs.GetString( "emit_texture", "" ), NULL );
	block.Delete( "emit_texture" );
	// Carbon's review of the fixes 3: only a curve key makes a kept curve; effect keys alone are seeded around, the effect kept
	const bool keptBlock = HasCurveKey( block ) && !light.noCurveKeys;
	emitterData_t held = light.emitter;
	if( !keptBlock && !light.noCurveKeys && block.GetNumKeyVals() > 0 )
	{
		block.Set( "emitter", "1" );
		EM_ParseAllFromDict( &block, &held );
	}
	// TRACK J end

	bool keptAutoRange = false;
	if( keptBlock )
	{
		block.Set( "emitter", "1" );
		// every kept key, as FromDict reads them ( DP-EC-01 )
		EM_ParseAllFromDict( &block, &light.emitter );
		keptAutoRange = block.GetBool( "emit_auto_range", "1" );
		light.autoRange = keptAutoRange;
	}
	else
	{
		SeedEmitter( light.emitter, light.lightType );
		light.autoRange = true;
		if( light.noCurveKeys || block.GetNumKeyVals() > 0 )		// TRACK J ( WP-J26 ): the effect a light at 2 plays, or its kept effect keys
		{
			light.emitter.effect = held.effect;
			light.emitter.effectSpeed = held.effectSpeed;
			light.emitter.effectAmount = held.effectAmount;
			light.emitter.effectPhase = held.effectPhase;
		}
	}

	// the light's first emitter block (no emit_effect yet) plays the flicker its style key gave it as a
	// texture light; style stays on the light, so the Texture tab plays it again. TRACK J ( WP-J26 ): a light read at 2 without curve
	// keys has its effect in hand ( an emit_effect on the light may be the preview's )
	if( light.noCurveKeys ? ( light.emitter.effect == EME_NONE ) : ( spawnArgs.FindKey( "emit_effect" ) == NULL ) )
	{
		light.emitter.effect = ( light.lightStyle >= 1 && light.lightStyle <= EME_STYLE_LAST ) ? light.lightStyle : EME_NONE;
	}

	light.emitter.shape = ShapeForLightType( light.lightType );
	light.hasEmitterBlock = true;
	// TRACK J ( WP-J26 ): an emitter on the curve: kept keys at emit_texture 2 come back as 1, the material's colour ( the panel's
	// Source radio brings a picture emitter back whole before it gets here; SetEmitTexture sets the mode it was asked for )
	light.emitter.textureMode = ( byte )( ( keptTextureMode == EMT_PICTURE ) ? EMT_COLOR : keptTextureMode );
	if( light.emitter.textureMode != EMT_OWN && LightTextureRefused( light ) )
	{
		light.emitter.textureMode = EMT_OWN;		// as the game reads it
	}
	light.pictureEmitter = false;
	light.noCurveKeys = false;

	if( light.lightType == LIGHT_SPOT )
	{
		TextureSpotToEmitter( light );
	}

	// a kept block is read as FromDict reads one (G0 5, "a hand-set range wins"): against the range the
	// light has now, so a range set while it was a texture light is kept and the size does not move.
	// A seeded block has no stored flag; the size fits the range it finds
	if( keptBlock )
	{
		EmitterAutoRangeOnRead( light, keptAutoRange );
	}
	EmitterRangeSet( light );
}

// the Texture tab: a spot gets the pyramid round its cone back, in the rotation it has. The engine puts
// its near plane at 8 and its far plane at 8 + T, so it ends at the range and the Emitter tab reads the
// same range back. ToDict then writes emitter "0" and leaves the emit_* keys on the light
static void SwitchToTexture( LightInfo& light )
{
	if( light.lightType == LIGHT_SPOT )
	{
		const float targetLength = Max( EM_Range( light.lightRadius ) - 8.0f, 16.0f );
		light.lightTarget.Set( targetLength, 0.0f, 0.0f );
		light.lightRight.Set( 0.0f, -targetLength * light.emitter.tanHalfH, 0.0f );
		light.lightUp.Set( 0.0f, 0.0f, targetLength * light.emitter.tanHalfV );
		light.explicitStartEnd = false;

		// as FromDict holds an implicit start and end
		light.lightStart = light.lightTarget * 0.25f;
		light.lightEnd = light.lightTarget;
	}

	light.emitter.enabled = false;
	light.hasEmitterBlock = true;
}

// ---- TRACK J ( WP-J26 ): the emit_texture choice on an emitter. 0 and 1 differ only in the material that gives the colour, so the
// shape stays; to 2 the light takes the texture light it will be drawn as ( the frustum in spawnArgs where it still fits the light,
// else SwitchToTexture: a spot gets the pyramid round its cone ), from 2 the curve's shape back ( SwitchToEmitter: the kept emit
// keys, a spot's cone from its frustum ). spawnArgs are LightEditor::SwitchKeys' in the panel and le_emitTexture. The renderer then
// derives the light again ( RenderWorld.cpp's update test compares the mode ), so its box changes in r_showLights
// returns the mode the light is at afterwards: 0 where the light's material is one the game refuses at 1 and 2 ( Neon's review 2 )
static int SetEmitTexture( LightInfo& light, int mode, const idDict& spawnArgs )
{
	mode = idMath::ClampInt( EMT_OWN, EMT_COUNT - 1, mode );
	if( mode != EMT_OWN && LightTextureRefused( light ) )
	{
		mode = EMT_OWN;
	}
	if( mode == EMT_PICTURE )
	{
		if( !light.pictureEmitter )
		{
			// the texture light's keys still on the light ( a converted light keeps its frustum, WP-J22 ) are the light it was, and win
			// over a shape made from the emitter's: read as FromDict reads a texture light, the emitter block and its editor flags kept
			const idKeyValue* right = spawnArgs.FindKey( "light_right" );
			const bool keptKeys = right != NULL && right->GetValue().Length() > 0 && spawnArgs.FindKey( "light_target" ) != NULL && spawnArgs.FindKey( "light_up" ) != NULL;
			LightInfo shaped;
			bool fits = false;
			bool frustumRotation = false;
			if( keptKeys )
			{
				idDict asTexture = spawnArgs;
				asTexture.Set( "emitter", "0" );
				shaped.FromDict( &asTexture );
				// Carbon's review 3: the frustum's vectors are in the frame of the rotation keys beside them ( LightEditor::SwitchKeys gives
				// the ones the light was selected with ). A light that is no spot aims nothing, so it takes the frustum in the rotation it
				// has now; a spot that is still the frustum's own cone ( its rotation the frustum's, or the beam TextureSpotToEmitter made
				// of that frustum ) takes the frustum with its rotation; a spot turned since keeps its aim and gets the pyramid round its cone
				if( light.lightType != LIGHT_SPOT )
				{
					fits = true;
				}
				else if( light.angles.Compare( shaped.angles, 1e-2f ) )
				{
					fits = true;
					frustumRotation = true;
				}
				else
				{
					LightInfo cone = shaped;
					TextureSpotToEmitter( cone );
					fits = frustumRotation = light.angles.Compare( cone.angles, 1e-2f );
				}
			}
			if( fits )
			{
				light.SetLightType( shaped.lightType );		// Carbon's review 3: the block's shape with the type
				light.lightTarget = shaped.lightTarget;
				light.lightRight = shaped.lightRight;
				light.lightUp = shaped.lightUp;
				light.lightStart = shaped.lightStart;
				light.lightEnd = shaped.lightEnd;
				light.explicitStartEnd = shaped.explicitStartEnd;
				if( frustumRotation )
				{
					light.angles = shaped.angles;		// with the fixture's flag, read from the same keys
					light.hasEntityRotation = shaped.hasEntityRotation;
				}
				// an omni's centre is no spot's ( a type switch would bring a stale one back )
				light.hasCenter = false;
				light.lightCenter.Zero();
				light.emitter.enabled = false;
				light.hasEmitterBlock = true;
			}
			else
			{
				SwitchToTexture( light );
			}
			light.pictureEmitter = true;
		}
		light.emitter.textureMode = EMT_PICTURE;
		return EMT_PICTURE;
	}
	if( light.pictureEmitter )
	{
		light.pictureEmitter = false;
		SwitchToEmitter( light, spawnArgs );
	}
	light.emitter.enabled = true;
	light.emitter.textureMode = ( byte )mode;
	return mode;
}

// the Source radio's Emitter on a texture light: kept keys at emit_texture 2 bring the picture emitter back as they are, with the
// texture light's shape as it is ( no cone from the frustum, no auto range: SwitchToEmitter would rewrite the kept block, Neon's
// review 1 ); a material the game refuses at 2 brings back today's emitter instead ( review 2 ); else the Emitter switch
static void SourceToEmitter( LightInfo& light, const idDict& spawnArgs )
{
	if( EM_ParseTextureMode( spawnArgs.GetString( "emit_texture", "" ), NULL ) == EMT_PICTURE && !LightTextureRefused( light ) )		// Carbon's review 5: as the game reads it
	{
		idDict block;
		CopyPrefixKeys( spawnArgs, block, "emit" );
		block.Delete( LIGHT_EMIT_GLOW_KEY );
		block.Delete( LIGHT_EMIT_CAUSTICS_KEY );
		block.Set( "emitter", "1" );
		EM_ParseAllFromDict( &block, &light.emitter );
		light.autoRange = block.GetBool( "emit_auto_range", "1" );
		light.emitter.enabled = false;
		light.emitter.textureMode = EMT_PICTURE;
		light.hasEmitterBlock = true;
		light.pictureEmitter = true;
		light.noCurveKeys = light.noCurveKeys || !HasCurveKey( block );		// Carbon's review 3: read at 2 without them, or kept without them
		return;
	}
	SwitchToEmitter( light, spawnArgs );
}
// ---- END TRACK J ----

static bool EffectItemsGetter( void* /*data*/, int idx, const char** outText )
{
	static const char* waveNames[] = { "Strobe", "Pulse", "Flicker" };

	if( idx == EME_NONE )
	{
		*outText = "<No Effect>";
		return true;
	}
	if( idx > EME_NONE && idx <= EME_STYLE_LAST )
	{
		*outText = predef_lightstylesinfo[ idx ];
		return true;
	}
	if( idx >= EME_STROBE && idx < EME_NUM_EFFECTS )
	{
		*outText = waveNames[ idx - EME_STROBE ];
		return true;
	}

	*outText = "<Invalid Index!>";
	return false;
}

// ---- TRACK V ( V7 ): the Fog tab's helpers ( package plan section 3.3 ). A fog light's density is its fog distance D,
// the key shaderParm3 above 1: Density 0 to 100 is logarithmic over D 8,192 to 32 ( 50 is D 512, next to the engine's
// 500; every 12.5 halve D ). Written without a light in their arguments so that track M's panel can call them ----
static const float FOG_DENSITY_FAR = 8192.0f;		// D at density 0
static const float FOG_DENSITY_NEAR = 32.0f;		// D at density 100

float LightFogDensityToDistance( float density )
{
	return FOG_DENSITY_FAR * idMath::Pow( FOG_DENSITY_NEAR / FOG_DENSITY_FAR, idMath::ClampFloat( 0.0f, 100.0f, density ) / 100.0f );
}

float LightFogDistanceToDensity( float distance )
{
	return idMath::ClampFloat( 0.0f, 100.0f, 100.0f * idMath::Log( Max( distance, 1.0f ) / FOG_DENSITY_FAR ) / idMath::Log( FOG_DENSITY_NEAR / FOG_DENSITY_FAR ) );
}

// the faint form: a shaderParm3 of at most 1 that is not 1 is no distance but a strength, at the engine's 500 units
static bool LightFogFaint( float parm3 )
{
	return parm3 <= 1.0f && parm3 != 1.0f;
}

// "Make it a fog light": the stock fog material on a texture light ( an emitter switched as the Texture tab switches it )
static void LightMakeFogLight( LightInfo& light )
{
	if( light.emitter.enabled )
	{
		SwitchToTexture( light );
	}
	light.pictureEmitter = false;		// TRACK J ( WP-J26 ): a fog material is refused at emit_texture 2: the light becomes a texture light
	light.strTexture = "fogs/basicFog";
}

// the light's material is a fog light ( the renderer's own test, idMaterial::IsFogLight: fogs/pitFog is a blend light )
static bool LightIsFogLight( const LightInfo& light )
{
	if( light.emitter.enabled || light.pictureEmitter || light.strTexture.Length() == 0 )		// TRACK J ( WP-J26 ): a picture emitter is an emitter
	{
		return false;
	}
	const idMaterial* material = declManager->FindMaterial( light.strTexture, false );
	return material != NULL && material->IsFogLight();
}

bool DrawFogDensityControls( float& distance, float rate )
{
	bool changed = false;
	float density = LightFogDistanceToDensity( distance );
	if( ImGui::SliderFloat( "Density", &density, 0.0f, 100.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp ) )
	{
		distance = idMath::Rint( LightFogDensityToDistance( density ) );	// review O2-7: whole units in the map
		changed = true;
	}
	float typed = distance;
	if( ImGui::InputFloat( "Distance", &typed, 0.0f, 0.0f, "%.0f units", ImGuiInputTextFlags_EnterReturnsTrue ) )		// review CN3-9: on Enter, not per keystroke
	{
		// TRACK J ( J-d editor, C10 ): a typed "nan" or "inf" passes the clamp, so it is not taken
		if( !IEEE_FLT_IS_NAN( typed ) && !IEEE_FLT_IS_INF( typed ) )
		{
			distance = idMath::ClampFloat( 2.0f, 30000.0f, typed );
			changed = true;
		}
	}
	ImGui::SetItemTooltip( "%s", "The distance at which the classic fog is opaque, 2 to 30000 units. Press Enter to apply a typed value" );
	// what the froxel fog leaves of the light behind it, at the rate the inject uses ( r_volumetricFogLightRate )
	const float left = 100.0f * idMath::Exp( -rate );
	ImGui::TextWrapped( "Classic fog: opaque at %.0f units. Volumetric fog: %.1f %% of the light is left after %.0f units, %.2f %% after %.0f.",
						distance, left, distance, left * left / 100.0f, 2.0f * distance );
	return changed;
}

bool DrawFogAlbedoControl( float& albedo )
{
	return ImGui::SliderFloat( "Albedo", &albedo, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp );
}
// ---- END TRACK V ----

// TRACK J ( J-d editor, the layout ): an emitter spot's cone, in the panel's shape section with its range; returns true when
// a row changed the light
static bool DrawEmitterConeRows( LightInfo& light )
{
	emitterData_t& em = light.emitter;
	bool changed = false;

	float cone[2] = { em.coneH, em.coneV };
	if( ImGui::DragFloat2( "Cone (h, v)", cone, 0.25f, 1.0f, 120.0f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp )
			&& !IEEE_FLT_IS_NAN( cone[0] ) && !IEEE_FLT_IS_INF( cone[0] ) && !IEEE_FLT_IS_NAN( cone[1] ) && !IEEE_FLT_IS_INF( cone[1] ) )		// V7
	{
		SetEmitterCone( em, cone[0], cone[1] );
		changed = true;
	}
	ImGui::SetItemTooltip( "%s", "The cone's full angles across and up, 1 to 120 degrees each" );
	// AlwaysClamp: a CTRL+click typed value stays within G0 2's clamps, as the engine parses them (RV-C-ET-12)
	changed |= ImGui::SliderFloat( "Penumbra", &em.penumbra, 0.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp );
	ImGui::SetItemTooltip( "%s", "How wide the soft edge of the cone is: 0 = a hard edge, 1 = soft from the middle out" );
	// TRACK J ( J-d editor, the sliders ): logarithmic, the shaping is all between 1.5 and 6; the hint moved to the tooltip
	changed |= ImGui::SliderFloat( "Squareness", &em.squareness, 1.5f, 32.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic );
	ImGui::SetItemTooltip( "%s", "The cone's cross-section: 2 = an ellipse, 32 = a rectangle" );
	return changed;
}

// TRACK J ( WP-J26 ): the effect's rows of DrawEmitterControls, apart, so an emitter at emit_texture 2 ( whose curve controls do
// not apply ) shows them too: the effect scales its colour at every value
static bool DrawEmitterEffectRows( emitterData_t& em )
{
	bool changed = false;
	int effectIdx = idMath::ClampInt( 0, EME_NUM_EFFECTS - 1, em.effect );
	if( ImGui::Combo( "Effect", &effectIdx, EffectItemsGetter, NULL, EME_NUM_EFFECTS ) )
	{
		em.effect = effectIdx;
		changed = true;
	}
	if( em.effect != EME_NONE )
	{
		// TRACK J ( J-d editor, the sliders ): logarithmic, the usual speeds are 0.25 to 4 of 100
		changed |= ImGui::SliderFloat( "Effect Speed", &em.effectSpeed, 0.0f, 100.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic );
		changed |= ImGui::SliderFloat( "Effect Amount", &em.effectAmount, 0.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp );
		// the engine takes the phase modulo 1 ( EM_EffectMultiplier ), so the control is one turn
		changed |= ImGui::SliderFloat( "Effect Phase", &em.effectPhase, 0.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp );
		ImGui::SetItemTooltip( "%s", "Where in its cycle the effect starts, 0 to 1: lights with the same effect and different phases do not flicker together" );
	}
	return changed;
}

// the emitter's own controls ( the panel's "Source: Emitter" section ); returns true when they changed the light
static bool DrawEmitterControls( LightInfo& light )
{
	emitterData_t& em = light.emitter;
	bool changed = false;

	// a sun is not attenuated: it has no curve and no reach. Range, Auto range, Size and Start sit
	// together in the Light Volume section (DrawEmitterExtentRows); the curve's shape stays here
	if( light.lightType != LIGHT_SUN )
	{
		static const char* falloffOptions[] =
		{
			"Inverse Square (unbounded)",
			"Linear",
			"Smooth",
			"Exponential",
			"Inverse Square (clamped) - PBR safe"
		};
		int falloffIdx = idMath::ClampInt( 0, IM_ARRAYSIZE( falloffOptions ) - 1, em.falloff );
		if( ImGui::Combo( "Falloff", &falloffIdx, falloffOptions, IM_ARRAYSIZE( falloffOptions ) ) )
		{
			EmitterSetFalloff( light, falloffIdx );
			changed = true;
		}
		ImGui::SetItemTooltip( "%s", "How the light fades with distance. Linear and Smooth end at the range and use no Size; the others take their reach from Intensity and Size" );
	}

	ImGui::Spacing();
	static const char* patternOptions[] =
	{
		"None",
		"Subsurface (warm halo)",
		"Ice (cool noise)",
		"Caustic (sharp noise)",
		"Banded (sine rings)",
		"Granular (stippled)",
		"Optical (lens rings)"
	};
	int patternIdx = idMath::ClampInt( 0, IM_ARRAYSIZE( patternOptions ) - 1, em.pattern );
	if( ImGui::Combo( "Pattern", &patternIdx, patternOptions, IM_ARRAYSIZE( patternOptions ) ) )
	{
		em.pattern = patternIdx;
		changed = true;
	}
	if( em.pattern != EMP_NONE )
	{
		changed |= ImGui::SliderFloat( "Pattern Strength", &em.patternStrength, 0.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp );
		// in world units (G0 5, "Pattern position"): the scale does not follow the range or the box
		// TRACK J ( J-d editor, the sliders ): a slider over the engine's range, typed values clamped ( a typed 0 or -5 reached the shader )
		changed |= ImGui::SliderFloat( "Pattern Scale", &em.patternScale, 0.01f, 64.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic );
		ImGui::SetItemTooltip( "1 is the reference size, fixed in the world: an ice cell is about 32 units across,\na caustic cell 43, a granular cell 8, a banded ring repeats every 80, optical scales lens ring density. 2 halves them." );
		// a drag without ends: 100 units of slider were some sixteen turns of a ring, half a unit a pixel
		changed |= ImGui::DragFloat( "Pattern Phase", &em.patternPhase, 0.05f, 0.0f, 0.0f, "%.2f" );
		ImGui::SetItemTooltip( "%s", "Shifts the pattern: drag for a fine shift, it has no end" );
	}

	ImGui::Spacing();
	// TRACK J ( J-d editor, rough edges ): the clamp works on the falloff curve and the pattern; an emitter sun without a
	// pattern has neither ( the shader clamps 1 ), so the box is off there and says why
	const bool clampIdle = ( light.lightType == LIGHT_SUN && em.pattern == EMP_NONE );
	ImGui::BeginDisabled( clampIdle );
	changed |= ImGui::Checkbox( "Energy clamp (PBR safe)", &em.energyClamp );
	ImGui::EndDisabled();
	if( clampIdle )
	{
		ImGui::SameLine();
		ImGui::TextDisabled( "(a sun without a pattern has nothing to clamp)" );
	}
	else if( !em.energyClamp )
	{
		ImGui::SameLine();
		ImGui::TextDisabled( "(may blow out specular)" );
	}

	ImGui::Spacing();
	changed |= DrawEmitterEffectRows( em );		// TRACK J ( WP-J26 ): moved, so a picture emitter shows them too

	return changed;
}

/*
G0 9, "Range and reach in the panel": an emitter omni's or spot's extent, in this order: Range, Auto
range, Size, Start, and one line that says what follows what. Range is the largest radius; on an omni an
edit scales the box as a whole. A range edit only sets 'rangeEdited' (the caller runs EmitterRangeEdited
after the volume rows, as for a radius drag); a reach edit runs EmitterReachChanged here. Returns true
when a reach edit or the Auto range box changed the light. Never called for a sun or a texture light.
*/
static bool DrawEmitterExtentRows( LightInfo& light, bool& rangeEdited )
{
	emitterData_t& em = light.emitter;
	bool reachEdited = false;
	bool changed = false;

	// the label changes, the id after ### does not, so the drag is not dropped while auto range flips
	const bool inForce = EmitterAutoRangeInForce( light );
	float range = EM_Range( light.lightRadius );
	// TRACK J ( J-d editor, the sliders ): typed values stay in range on Range, Size and Start; Start drags at its own value's speed
	if( PanelDragFloat( inForce ? "Range (auto)###emRange" : "Range###emRange", &range, DragSpeedFor( range ), EMITTER_MIN_RANGE, 131072.0f, "%.1f units", ImGuiSliderFlags_AlwaysClamp ) )
	{
		SetEmitterRange( light, range );
		rangeEdited = true;
	}

	// linear and smooth reach zero at the range: they have no size and no reach to follow
	const bool curveHasSize = ( em.falloff != EMF_LINEAR && em.falloff != EMF_SMOOTH );
	ImGui::BeginDisabled( !curveHasSize );
	if( ImGui::Checkbox( "Auto range", &light.autoRange ) )
	{
		// ticking sets the range to the auto range and keeps the size; unticking changes only the flag
		changed = true;
		reachEdited = light.autoRange;
	}
	ImGui::SetItemTooltip( "%s", "On: the range follows the light's reach, from Intensity, Size, Start and Falloff. Off: the range stays as set" );
	reachEdited |= PanelDragFloat( "Size", &em.size, DragSpeedFor( em.size ), 1.0f, 65536.0f, "%.1f units", ImGuiSliderFlags_AlwaysClamp );
	ImGui::EndDisabled();
	if( !curveHasSize )
	{
		ImGui::SameLine();
		ImGui::TextDisabled( "(unused by this curve)" );
	}

	reachEdited |= PanelDragFloat( "Start", &em.start, DragSpeedFor( em.start ), 0.0f, Max( range - 1.0f, 0.0f ), "%.1f units", ImGuiSliderFlags_AlwaysClamp );

	if( !curveHasSize )
	{
		ImGui::TextDisabled( "This curve ends at the range: Range and Start set it." );
	}
	else if( inForce )
	{
		ImGui::TextDisabled( "Auto range: Range follows Intensity, Size, Start and Falloff; editing Range sets Size." );
	}
	else
	{
		ImGui::TextDisabled( "Auto range off: Range, Size and Start are each kept as set." );
	}

	if( reachEdited )
	{
		EmitterReachChanged( light );
		changed = true;
	}
	return changed;
}

// the one way the light's type changes, so the emitter's shape follows it
void LightInfo::SetLightType( ELightType type )
{
	lightType = type;
	emitter.shape = ShapeForLightType( type );
}

void LightInfo::Defaults()
{
	strTexture = "";
	equalRadius = true;
	explicitStartEnd = false;
	lightStart.Zero();
	lightEnd.Zero();
	lightUp.Zero();
	lightRight.Zero();
	lightTarget.Zero();
	lightCenter.Zero();
	color[0] = color[1] = color[2] = 1.0f;

	lightRadius.Zero();
	castShadows = true;
	skipSpecular = false;
	hasCenter = false;
	lightStyle = -1;
	primarySun = false;
	forwardMode = 0;
	fogParm3 = 1.0f;
	fogParm3Read = "";
	fogParm3Edited = false;
	fogAlbedoOwn = false;		// TRACK J ( WP-J23 )
	fogAlbedo = 0.0f;
	fogEmission = 1.0f;
	fogEdge = 0.0f;
	memset( bounceSet, 0, sizeof( bounceSet ) );		// WP-J29: no bounce_set key
	lampRadius = 0.0f;			// WP-J10: the lamp's size and the shadow's softness
	shadowSoftnessOwn = false;
	shadowSoftness = 1.0f;
	sunAngle = 0.0f;			// WP-J10: and the sun's own angular diameter
	hasSunAngles = false;		// TRACK J ( J-d editor )
	sunAzimuth = 0.0f;
	volumetricMode = 0;
	mediaShadows = false;		// WP-L1
	emitGlow = true;			// WP-J21
	bloom.Defaults();			// WP-J27

	hasLightOrigin = false;
	hasEntityRotation = false;
	angles.Zero();
	scale.Set( 1, 1, 1 );

	memset( &emitter, 0, sizeof( emitter ) );
	autoRange = true;
	hasEmitterBlock = false;
	pictureEmitter = false;		// TRACK J ( WP-J26 )
	noCurveKeys = false;

	SetLightType( LIGHT_POINT );
}


// a type switch keeps the colour, light_origin and the emitter block with its editor flags
void LightInfo::RestoreKept( const LightInfo& kept )
{
	color = kept.color;
	hasLightOrigin = kept.hasLightOrigin;
	hasEntityRotation = kept.hasEntityRotation;
	// TRACK J ( J-d editor, C6 ): the light's material and style too. Without them a type switch deleted "texture" and
	// "style" while the combos still showed them, and a fog light stopped being one ( its distance went with it ). ToDict
	// still writes no style on a sun
	strTexture = kept.strTexture;
	lightStyle = kept.lightStyle;
	emitter = kept.emitter;
	autoRange = kept.autoRange;
	hasEmitterBlock = kept.hasEmitterBlock;
	pictureEmitter = kept.pictureEmitter;		// TRACK J ( WP-J26 ): a picture emitter's type switch is a texture light's, and it stays one
	noCurveKeys = kept.noCurveKeys;
	// V7: the fog keys too, as the editor kept them before it knew them
	fogParm3 = kept.fogParm3;
	fogParm3Read = kept.fogParm3Read;
	fogParm3Edited = kept.fogParm3Edited;
	fogAlbedoOwn = kept.fogAlbedoOwn;			// TRACK J ( WP-J23 )
	fogAlbedo = kept.fogAlbedo;
	fogEmission = kept.fogEmission;
	fogEdge = kept.fogEdge;
	memcpy( bounceSet, kept.bounceSet, sizeof( bounceSet ) );		// WP-J29: and the light's set
	lampRadius = kept.lampRadius;				// WP-J10: and the lamp's size and the shadow's softness
	shadowSoftnessOwn = kept.shadowSoftnessOwn;
	shadowSoftness = kept.shadowSoftness;
	sunAngle = kept.sunAngle;					// WP-J10: and the sun's own angular diameter
	sunAzimuth = kept.sunAzimuth;
	hasSunAngles = kept.hasSunAngles;			// TRACK J ( J-d editor ): a light aimed by sun_azimuth and sun_elevation stays one when it is a sun again
	volumetricMode = kept.volumetricMode;
	mediaShadows = kept.mediaShadows;		// WP-L1
	emitGlow = kept.emitGlow;	// WP-J21: and the emitter's switch with them
	bloom = kept.bloom;			// WP-J27: and the light's own bloom

	// G0 9 (DP-E3-05): an emitter's shape switch keeps its shadow and specular switches; a texture
	// light's type switch resets them, as it always has
	if( kept.emitter.enabled )
	{
		castShadows = kept.castShadows;
		skipSpecular = kept.skipSpecular;
	}
}

void LightInfo::DefaultPoint()
{
	const LightInfo kept = *this;
	Defaults();
	RestoreKept( kept );

	SetLightType( LIGHT_POINT );
	lightRadius[0] = lightRadius[1] = lightRadius[2] = 300;
	equalRadius = true;
	ApplyEmitterShapeDefaults( *this, kept );
}

void LightInfo::DefaultProjected()
{
	const LightInfo kept = *this;
	Defaults();
	RestoreKept( kept );

	SetLightType( LIGHT_SPOT );
	lightTarget[2] = -256;
	lightUp[1] = -128;
	lightRight[0] = -128;
	ApplyEmitterShapeDefaults( *this, kept );
}

void LightInfo::DefaultSun()
{
	const LightInfo kept = *this;
	Defaults();
	RestoreKept( kept );

	SetLightType( LIGHT_SUN );
	lightCenter.Set( 4, 4, 32 );
	hasCenter = true;			// TRACK J ( J-d editor ): otherwise ToDict deletes the key and the new sun shines straight down
	lightRadius[0] = lightRadius[1] = 2048;
	lightRadius[2] = 1024;
	equalRadius = false;
	ApplyEmitterShapeDefaults( *this, kept );
}

// ---- TRACK J ( WP-J10 ): a light-shape key as a float, or false where it is absent, empty ( a script's setKey writes ""
// rather than deleting ), not a number, NaN or infinite ( strtof reads "nan" and "inf" as those, and idMath::ClampFloat
// passes a NaN through ).
// The editor's own copy of the reader idLight::ParseLightShapeKeys uses ( d3xp/Light.cpp ), so a light reads the same here as in the game
static bool LightShapeKeyFloat( const idDict* d, const char* key, float& value )
{
	const idKeyValue* kv = d->FindKey( key );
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
// ---- END TRACK J ----

// ---- TRACK J ( J-d editor ): a sun aimed by angle ----
// ( the owner, 2026-12-02: "Aim the sun by angle in the editor ( azimuth and elevation sliders that write light_center; fix the
// negative-value bug ), adding the trenchbroom keys." ) A sun's light_center is the world-space direction to the sun, its
// length ignored. The azimuth is in degrees, 0 = +X, 90 = +Y, as the engine's yaw; the elevation is the angle of that
// direction above the horizon, -90 to 90. The spawn keys sun_azimuth and sun_elevation give the same pair to TrenchBroom,
// and win over light_center where a parallel light has either: ParseSunAimKeys ( d3xp/Light.cpp ) is the game's reader, and
// SunAimCenter and SunAimLength below are the editor's copy of it ( le_selfTest LS-08 holds the two together )
static const float SUN_AIM_DEFAULT_AZIMUTH = 0.0f;		// what a missing one of the two keys reads
static const float SUN_AIM_DEFAULT_ELEVATION = 45.0f;
static const float SUN_AIM_DEFAULT_LENGTH = 64.0f;		// light_center's length where the light has none

// the length an aim keeps: light_center's own, or the default for none; never under a unit ( V6: as ParseSunAimKeys, so a
// very short centre cannot round the aim away when it is written )
static float SunAimLength( const idVec3& center )
{
	const float length = center.Length();
	return ( !( length > 0.0f ) || IEEE_FLT_IS_INF( length ) ) ? SUN_AIM_DEFAULT_LENGTH : Max( length, 1.0f );
}

// light_center for an aim, in degrees
static idVec3 SunAimCenter( float azimuth, float elevation, float length )
{
	const float a = DEG2RAD( azimuth );
	const float e = DEG2RAD( elevation );
	const float horizontal = idMath::Cos( e );
	return idVec3( horizontal * idMath::Cos( a ) * length, horizontal * idMath::Sin( a ) * length, idMath::Sin( e ) * length );
}

// the aim of a light_center: the elevation always, and the azimuth ( 0 up to 360 ) unless the direction is straight up or
// down, where it has none and 'azimuth' keeps what it held. No centre is straight up, as the renderer takes it
static void SunAimFromCenter( const idVec3& center, float& azimuth, float& elevation )
{
	const float length = center.Length();
	if( !( length > 0.0f ) || IEEE_FLT_IS_INF( length ) )
	{
		elevation = 90.0f;
		return;
	}
	const float horizontal = idMath::Sqrt( center.x * center.x + center.y * center.y );
	elevation = RAD2DEG( idMath::ATan( center.z, horizontal ) );
	if( horizontal > length * 1e-6f )
	{
		azimuth = RAD2DEG( idMath::ATan( center.y, center.x ) );
		if( azimuth < 0.0f )
		{
			azimuth += 360.0f;
		}
		if( azimuth >= 360.0f )
		{
			azimuth -= 360.0f;
		}
	}
}

// the centre a sun shines from: without the key the renderer reads none
static idVec3 SunAimStoredCenter( const LightInfo& light )
{
	return light.hasCenter ? light.lightCenter : vec3_zero;
}

// an azimuth from a control: 0 to 360 as it is ( both ends, so a slider held at 360 does not jump to 0 ), anything else wrapped
static float SunAimWrapAzimuth( float azimuth )
{
	if( IEEE_FLT_IS_NAN( azimuth ) || IEEE_FLT_IS_INF( azimuth ) )
	{
		return 0.0f;
	}
	if( azimuth >= 0.0f && azimuth <= 360.0f )
	{
		return azimuth;
	}
	azimuth = fmodf( azimuth, 360.0f );
	return ( azimuth < 0.0f ) ? azimuth + 360.0f : azimuth;
}

// a key's text for an angle: thousandths of a degree, so the float error of reading the direction back does not turn a
// mapper's 30 into 29.999998, without trailing zeros, and never "-0" or "360"
static idStr SunAimKeyText( float degrees )
{
	char text[ 32 ];
	int length = idStr::snPrintf( text, sizeof( text ), "%.3f", degrees );
	while( length > 0 && text[ length - 1 ] == '0' )
	{
		text[ --length ] = '\0';
	}
	if( length > 0 && text[ length - 1 ] == '.' )
	{
		text[ --length ] = '\0';
	}
	if( idStr::Cmp( text, "-0" ) == 0 || idStr::Cmp( text, "360" ) == 0 || length == 0 )
	{
		return idStr( "0" );
	}
	return idStr( text );
}

// V6: a sun's light_center as its key's text, four decimals. A centre shorter than a hundredth of a unit would round to
// "0 0 0", which the renderer reads as straight overhead: it is written a unit long instead ( the length means nothing on a sun )
static idStr SunCenterText( const idVec3& center )
{
	const float length = center.Length();
	if( length > 0.0f && length < 0.01f )
	{
		return idStr( ( center * ( 1.0f / length ) ).ToString( 4 ) );
	}
	return idStr( center.ToString( 4 ) );
}

// the panel's pair, kept as the tint's: read again from the light only when its centre is no longer the one the pair stands
// for ( the Center drag, AUTO's aim, an undo, Cancel, a selection ), so the azimuth outlives a sun aimed straight up
static void PanelSunAimSync( const LightInfo& light, bool& valid, idVec3& shown, float& azimuth, float& elevation )
{
	const idVec3 center = SunAimStoredCenter( light );
	if( valid && center == shown )
	{
		return;
	}
	if( !valid )
	{
		// V6: the light's own azimuth, so a sun that came aimed straight up shows the azimuth its keys gave
		azimuth = light.sunAzimuth;
	}
	SunAimFromCenter( center, azimuth, elevation );
	shown = center;
	valid = true;
}

// either control writes light_center at the length it had; the light then has a centre, or ToDict would delete the key
static void PanelSunAimSet( LightInfo& light, float& azimuth, float& elevation, idVec3& shown )
{
	azimuth = SunAimWrapAzimuth( azimuth );
	elevation = IEEE_FLT_IS_NAN( elevation ) ? SUN_AIM_DEFAULT_ELEVATION : idMath::ClampFloat( -90.0f, 90.0f, elevation );
	light.lightCenter = SunAimCenter( azimuth, elevation, SunAimLength( SunAimStoredCenter( light ) ) );
	light.hasCenter = true;
	light.sunAzimuth = azimuth;		// V6: ToDict writes it where the direction holds none
	shown = light.lightCenter;
}
// ---- END TRACK J ----

void LightInfo::FromDict( const idDict* e )
{
	if( e->GetVector( "light_origin", "", origin ) )
	{
		hasLightOrigin = true;
	}
	else
	{
		hasLightOrigin = false;		// TRACK J ( J-d editor ): a LightInfo read a second time kept the first dict's flag
		e->GetVector( "origin", "", origin );
	}
	// TRACK J ( J-d editor, C5 ): on a light_origin light "rotation" is the fixture entity's axis ( idLight::
	// UpdateChangeableSpawnArgs and LightStoredFrameFromDict read rotation, angles, angle for it ), which ToDict must not delete
	hasEntityRotation = e->FindKey( "light_origin" ) != NULL && e->GetString( "rotation" )[ 0 ] != '\0';

	lightRadius.Zero();
	lightTarget.Zero();
	lightRight.Zero();
	lightUp.Zero();
	lightStart.Zero();
	lightEnd.Zero();
	lightCenter.Zero();
	hasCenter = false;				// TRACK J ( J-d editor ): as hasLightOrigin above; the branches below set it where the dict has a centre
	explicitStartEnd = false;

	castShadows = !e->GetBool( "noshadows" );
	skipSpecular = e->GetBool( "nospecular" );

	strTexture = e->GetString( "texture" );

	bool isParallel = e->GetBool( "parallel" );
	primarySun = e->GetBool( "primarySun" );
	forwardMode = idMath::ClampInt( 0, 2, e->GetInt( "forward", 0 ) );
	fogParm3 = e->GetFloat( "shaderParm3", "1" );
	fogParm3Read = e->GetString( "shaderParm3", "" );
	fogParm3Edited = false;
	// TRACK J ( WP-J23 ): own where the key reads as a number, as idLight reads it ( d3xp/Light.cpp; Neon's review 1 ): an empty,
	// non-numeric or NaN key is no key ( the cvar's albedo ), so it is deleted at the next write
	float fogAlbedoRead = 0.0f;
	fogAlbedoOwn = LightShapeKeyFloat( e, "fog_albedo", fogAlbedoRead );
	fogAlbedo = fogAlbedoOwn ? idMath::ClampFloat( 0.0f, 1.0f, fogAlbedoRead ) : 0.0f;
	fogEmission = idMath::ClampFloat( 0.0f, 8.0f, e->GetFloat( "fog_emission", "1" ) );
	fogEdge = idMath::ClampFloat( 0.0f, 4096.0f, e->GetFloat( "fog_edge", "0" ) );
	// ---- TRACK J ( WP-J10 ): read as idLight::ParseLightShapeKeys reads them ( d3xp/Light.cpp ): a lamp_radius that is not a
	// number reads 0; a shadow_softness of 0 or less, empty or not a number is no key at all, which is a state of its own,
	// because without the key the softness follows the lamp's radius ( 1 when that is 0 )
	float lampRead = 0.0f;
	memset( bounceSet, 0, sizeof( bounceSet ) );		// TRACK J ( WP-J29 ): the key as written
	idStr::Copynz( bounceSet, e->GetString( "bounce_set", "" ), sizeof( bounceSet ) );
	lampRadius = LightShapeKeyFloat( e, "lamp_radius", lampRead ) ? idMath::ClampFloat( 0.0f, 256.0f, lampRead ) : 0.0f;
	float softnessRead = 1.0f;
	shadowSoftnessOwn = LightShapeKeyFloat( e, "shadow_softness", softnessRead ) && softnessRead > 0.0f;
	shadowSoftness = shadowSoftnessOwn ? idMath::ClampFloat( 0.4f, 4.0f, softnessRead ) : 1.0f;
	// sun_angle is read the same way on every light, as the game's parser reads it, though the renderer takes it only on a sun
	float sunAngleRead = 0.0f;
	sunAngle = LightShapeKeyFloat( e, "sun_angle", sunAngleRead ) ? idMath::ClampFloat( 0.0f, 30.0f, sunAngleRead ) : 0.0f;
	// ---- END TRACK J ----
	volumetricMode = idMath::ClampInt( 0, 2, e->GetInt( "volumetric", 0 ) );
	mediaShadows = e->GetBool( "mediaShadows", "0" );		// WP-L1: as idGameEdit::ParseSpawnArgsToRenderLight reads it
	emitGlow = e->GetBool( LIGHT_EMIT_GLOW_KEY, "1" );		// WP-J21: as idGameEdit::ParseSpawnArgsToRenderLight reads it
	bloom.FromDict( e );									// WP-J27: as idLight::ParseBloomStyle reads them, every shape's keys

	if( !e->GetVector( "_color", "", color ) )
	{
		// NOTE: like the game, imgui uses color values between 0.0 and 1.0
		//       even though it displays them as 0 to 255
		color[0] = color[1] = color[2] = 1.0f;
	}

	if( e->GetVector( "light_right", "", lightRight ) )
	{
		// projected light
		lightType = LIGHT_SPOT;
		e->GetVector( "light_target", "", lightTarget );
		e->GetVector( "light_up", "", lightUp );
		if( e->GetVector( "light_start", "", lightStart ) )
		{
			// explicit start and end points
			explicitStartEnd = true;
			if( !e->GetVector( "light_end", "", lightEnd ) )
			{
				// no end, use target
				lightEnd = lightTarget;
			}
		}
		else
		{
			explicitStartEnd = false;

			// create a start a quarter of the way to the target
			lightStart = lightTarget * 0.25;
			lightEnd = lightTarget;
		}
	}
	else
	{
		lightType = isParallel ? LIGHT_SUN : LIGHT_POINT;

		if( e->GetVector( "light_radius", "", lightRadius ) )
		{
			equalRadius = ( lightRadius.x == lightRadius.y && lightRadius.x == lightRadius.z );
		}
		else
		{
			float radius = e->GetFloat( "light" );
			if( radius == 0 )
			{
				radius = 300;
			}
			lightRadius[0] = lightRadius[1] = lightRadius[2] = radius;
			equalRadius = true;
		}

		if( e->GetVector( "light_center", "", lightCenter ) )
		{
			hasCenter = true;
		}
	}

	// RB: Quake 1 light styles
	lightStyle = e->GetInt( "style", -1 );

	// the emitter block. Every key is read, the ones the shape, pattern or effect does not use too: ToDict
	// writes them all back ( DP-EC-01 )
	EM_ParseAllFromDict( e, &emitter );
	autoRange = e->GetBool( "emit_auto_range", "1" );
	hasEmitterBlock = HasEmitterBlockKey( *e, "emit" );		// WP-J21: emit_glow alone is no block
	// TRACK J ( WP-J26 ): the game's refusal of a fog, blend or ambient material at emit_texture 1 and 2, so the editor shows what
	// the game draws; at 2 the light is held as its texture light ( the frustum branch above has read its shape )
	EM_ResolveTextureMaterial( e, &emitter );
	pictureEmitter = emitter.enabled && emitter.textureMode == EMT_PICTURE;
	noCurveKeys = pictureEmitter && !HasCurveKey( *e );		// Carbon's review 3
	if( pictureEmitter )
	{
		emitter.enabled = false;
	}

	if( emitter.enabled )
	{
		// the shape is the light's type; radius and centre are read again because the frustum branch
		// above skips them while stale spot vectors are present, which an emitter never reads
		lightType = LightTypeForShape( emitter.shape );
		lightTarget.Zero();
		lightRight.Zero();
		lightUp.Zero();
		lightStart.Zero();
		lightEnd.Zero();
		explicitStartEnd = false;

		if( !e->GetVector( "light_radius", "", lightRadius ) )
		{
			lightRadius.Set( 300.0f, 300.0f, 300.0f );
		}
		for( int i = 0; i < 3; i++ )
		{
			lightRadius[ i ] = Max( lightRadius[ i ], 1.0f );
		}

		if( lightType == LIGHT_SPOT )
		{
			const float range = EM_Range( lightRadius );
			lightRadius.Set( range, range, range );
			lightCenter.Zero();
			hasCenter = false;
		}
		else
		{
			hasCenter = e->GetVector( "light_center", "", lightCenter );
			if( !hasCenter )
			{
				lightCenter.Zero();
			}
		}
		equalRadius = ( lightRadius.x == lightRadius.y && lightRadius.x == lightRadius.z );

		// G0 5: a range out of step with the auto range was set by hand, and wins
		EmitterAutoRangeOnRead( *this, autoRange );
	}

	// TRACK J ( J-d editor ): sun_azimuth and sun_elevation, read as ParseSunAimKeys reads them ( d3xp/Light.cpp ): on a sun
	// that has either, the direction from them replaces light_center's at its length. The keys are noted on every light, so
	// ToDict knows a sun that came with them; on a light that is no sun they change nothing, as in the game
	float sunAzimuthRead = SUN_AIM_DEFAULT_AZIMUTH;
	float sunElevationRead = SUN_AIM_DEFAULT_ELEVATION;
	const bool gotSunAzimuth = LightShapeKeyFloat( e, "sun_azimuth", sunAzimuthRead );
	const bool gotSunElevation = LightShapeKeyFloat( e, "sun_elevation", sunElevationRead );
	hasSunAngles = gotSunAzimuth || gotSunElevation;
	sunAzimuth = SUN_AIM_DEFAULT_AZIMUTH;
	if( hasSunAngles && lightType == LIGHT_SUN )
	{
		// V6: the elevation held to -90 to 90, as the game holds it; the azimuth kept on the light for the poles
		sunElevationRead = idMath::ClampFloat( -90.0f, 90.0f, sunElevationRead );
		lightCenter = SunAimCenter( sunAzimuthRead, sunElevationRead, SunAimLength( lightCenter ) );
		hasCenter = true;
		sunAzimuth = SunAimWrapAzimuth( sunAzimuthRead );
	}
	else if( lightType == LIGHT_SUN )
	{
		float unusedElevation = 0.0f;
		SunAimFromCenter( SunAimStoredCenter( *this ), sunAzimuth, unusedElevation );
	}

	// get the rotation matrix in either full form, or single angle form
	idMat3 axis;

	if( !e->GetMatrix( "light_rotation", "1 0 0 0 1 0 0 0 1", axis ) )
	{
		if( !e->GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", axis ) )
		{
			// RV-17: read light_angles in the engine's position (d3xp/Light.cpp), so the
			// rotation ToDict writes for a light_origin light round-trips
			if( e->GetAngles( "light_angles", "0 0 0", angles ) )
			{
				angles[ 0 ] = idMath::AngleNormalize360( angles[ 0 ] );
				angles[ 1 ] = idMath::AngleNormalize360( angles[ 1 ] );
				angles[ 2 ] = idMath::AngleNormalize360( angles[ 2 ] );

				axis = angles.ToMat3();
			}
			// RB: TrenchBroom interop
			// support "angles" like in Quake 3
			else if( e->GetAngles( "angles", "0 0 0", angles ) )
			{
				angles[ 0 ] = idMath::AngleNormalize360( angles[ 0 ] );
				angles[ 1 ] = idMath::AngleNormalize360( angles[ 1 ] );
				angles[ 2 ] = idMath::AngleNormalize360( angles[ 2 ] );

				axis = angles.ToMat3();
			}
			else
			{
				e->GetFloat( "angle", "0", angles[ 1 ] );

				angles[ 0 ] = 0;
				angles[ 1 ] = idMath::AngleNormalize360( angles[ 1 ] );
				angles[ 2 ] = 0;

				axis = angles.ToMat3();
			}
		}
	}

	// fix degenerate identity matrices
	axis[0].FixDegenerateNormal();
	axis[1].FixDegenerateNormal();
	axis[2].FixDegenerateNormal();

	angles = axis.ToAngles();
	scale.Set( 1, 1, 1 );
}

// the returned idDict is supposed to be used by idGameEdit::EntityChangeSpawnArgs()
// and thus will contain pairs with value "" if the key should be removed from entity
void LightInfo::ToDict( idDict* e )
{
	if( hasLightOrigin )
	{
		e->SetVector( "light_origin", origin );
	}
	else
	{
		e->SetVector( "origin", origin );
	}

	// idGameEdit::EntityChangeSpawnArgs() will delete key/value from entity,
	// if value is "" => use DELETE_VAL for readability
	static const char* DELETE_VAL = "";

	e->Set( "light", DELETE_VAL ); // we always use "light_radius" instead

	e->Set( "noshadows", ( !castShadows ) ? "1" : "0" );
	e->Set( "nospecular", ( skipSpecular ) ? "1" : "0" );

	if( strTexture.Length() > 0 )
	{
		e->Set( "texture", strTexture );
	}
	else
	{
		e->Set( "texture", DELETE_VAL );
	}

	// NOTE: e->SetVector() uses precision of 2, not enough for color
	e->Set( "_color", color.ToString( 4 ) );

	if( emitter.enabled )
	{
		// an emitter's volume is its range: an omni or sun keeps its box, a spot writes R R R; the
		// frustum vectors are never read on an emitter
		if( lightType == LIGHT_SPOT )
		{
			const float range = EM_Range( lightRadius );
			e->SetVector( "light_radius", idVec3( range, range, range ) );
			e->Set( "light_center", DELETE_VAL );
		}
		else
		{
			if( !equalRadius )
			{
				e->SetVector( "light_radius", lightRadius );
			}
			else
			{
				idVec3 tmp( lightRadius[0] ); // x, y and z have the same value
				e->SetVector( "light_radius", tmp );
			}

			if( hasCenter )
			{
				// TRACK J ( J-d editor ): a sun's centre is a direction, and SetVector's two decimals turn a unit one by up
				// to 0.4 degrees; four keep it. Whole numbers print as before ( "4 4 32" )
				e->Set( "light_center", ( lightType == LIGHT_SUN ) ? SunCenterText( lightCenter ).c_str() : lightCenter.ToString( 2 ) );
			}
			else
			{
				e->Set( "light_center", DELETE_VAL );
			}
		}

		e->Set( "parallel", ( lightType == LIGHT_SUN ) ? "1" : DELETE_VAL );

		e->Set( "light_target", DELETE_VAL );
		e->Set( "light_up", DELETE_VAL );
		e->Set( "light_right", DELETE_VAL );
		e->Set( "light_start", DELETE_VAL );
		e->Set( "light_end", DELETE_VAL );
	}
	else if( lightType == LIGHT_POINT || lightType == LIGHT_SUN )
	{
		if( !equalRadius )
		{
			e->SetVector( "light_radius", lightRadius );
		}
		else
		{
			idVec3 tmp( lightRadius[0] ); // x, y and z have the same value
			e->SetVector( "light_radius", tmp );
		}

		if( hasCenter )
		{
			e->Set( "light_center", ( lightType == LIGHT_SUN ) ? SunCenterText( lightCenter ).c_str() : lightCenter.ToString( 2 ) );		// TRACK J ( J-d editor ): as the emitter sun's above
		}
		else
		{
			e->Set( "light_center", DELETE_VAL );
		}

		e->Set( "parallel", ( lightType == LIGHT_SUN ) ? "1" : DELETE_VAL );

		// get rid of all the projected light specific stuff
		e->Set( "light_target", DELETE_VAL );
		e->Set( "light_up", DELETE_VAL );
		e->Set( "light_right", DELETE_VAL );
		e->Set( "light_start", DELETE_VAL );
		e->Set( "light_end", DELETE_VAL );
	}
	else
	{
		e->SetVector( "light_target", lightTarget );
		e->SetVector( "light_up", lightUp );
		e->SetVector( "light_right", lightRight );
		if( explicitStartEnd )
		{
			e->SetVector( "light_start", lightStart );
			e->SetVector( "light_end", lightEnd );
		}
		else
		{
			e->Set( "light_start", DELETE_VAL );
			e->Set( "light_end", DELETE_VAL );
		}

		// get rid of the pointlight specific stuff
		e->Set( "light_radius", DELETE_VAL );
		e->Set( "light_center", DELETE_VAL );
		e->Set( "parallel", DELETE_VAL );
	}

	// RB: Quake 1 light styles
	if( lightStyle != -1 && lightType != LIGHT_SUN )
	{
		e->SetInt( "style", lightStyle );
	}
	else
	{
		e->Set( "style", DELETE_VAL );
	}

	// X0: primarySun only means something on a sun; forward 0 is the default, so it needs no key
	if( primarySun && lightType == LIGHT_SUN )
	{
		e->Set( "primarySun", "1" );
	}
	else
	{
		e->Set( "primarySun", DELETE_VAL );
	}

	if( forwardMode == 1 || forwardMode == 2 )
	{
		e->SetInt( "forward", forwardMode );
	}
	else
	{
		e->Set( "forward", DELETE_VAL );
	}

	// V7: a fog key only where it is not its default, deleted where it is, as forward; shaderParm3 is the density the Fog tab
	// set on a fog light, else its text as read ( on another light the material's, often a time scale; none stays none ), so a
	// Cancel, a revert to a checkpoint or a material change puts back what the light had ( reviews O2-1 to O2-3 )
	// TRACK J ( WP-J23 ): fog_albedo where the light has its own, 0 included ( without it the cvar's albedo applies, not 0 )
	e->Set( "fog_albedo", fogAlbedoOwn ? idStr( fogAlbedo ).c_str() : DELETE_VAL );
	e->Set( "fog_emission", ( fogEmission != 1.0f ) ? idStr( fogEmission ).c_str() : DELETE_VAL );
	e->Set( "fog_edge", ( fogEdge > 0.0f ) ? idStr( fogEdge ).c_str() : DELETE_VAL );
	e->Set( "lamp_radius", ( lampRadius > 0.0f ) ? idStr( lampRadius ).c_str() : DELETE_VAL );		// WP-J10
	e->Set( "bounce_set", ( bounceSet[0] != '\0' ) ? bounceSet : DELETE_VAL );		// WP-J29
	e->Set( "shadow_softness", shadowSoftnessOwn ? idStr( shadowSoftness ).c_str() : DELETE_VAL );
	e->Set( "sun_angle", ( sunAngle > 0.0f ) ? idStr( sunAngle ).c_str() : DELETE_VAL );
	// TRACK J ( J-d editor ): a sun whose dict had sun_azimuth or sun_elevation gets both, from the direction the editor holds
	// ( light_center, written above, or straight up without one ), so the pair and light_center agree and the game, which reads
	// the pair first, shows what the editor shows. A sun without them gets light_center only, as before. On any other light the
	// keys are deleted: they do nothing there, and left behind they would take the aim from the editor once it is a sun again
	if( lightType == LIGHT_SUN && hasSunAngles )
	{
		float azimuth = sunAzimuth;		// V6: kept where the direction is straight up or down ( it wrote 0 there )
		float elevation = SUN_AIM_DEFAULT_ELEVATION;
		SunAimFromCenter( SunAimStoredCenter( *this ), azimuth, elevation );
		e->Set( "sun_azimuth", SunAimKeyText( azimuth ).c_str() );
		e->Set( "sun_elevation", SunAimKeyText( elevation ).c_str() );
	}
	else
	{
		e->Set( "sun_azimuth", DELETE_VAL );
		e->Set( "sun_elevation", DELETE_VAL );
	}
	if( volumetricMode == 1 || volumetricMode == 2 )
	{
		e->SetInt( "volumetric", volumetricMode );
	}
	else
	{
		e->Set( "volumetric", DELETE_VAL );
	}
	e->Set( "mediaShadows", mediaShadows ? "1" : DELETE_VAL );	// WP-L1: 0 default deletes key
	e->Set( LIGHT_EMIT_GLOW_KEY, emitGlow ? DELETE_VAL : "0" );		// WP-J21: as the fog keys, on every light
	bloom.ToDict( e );											// WP-J27: alike, every shape's keys
	if( fogParm3Edited && LightIsFogLight( *this ) )
	{
		e->Set( "shaderParm3", idStr( fogParm3 ) );
	}
	else
	{
		e->Set( "shaderParm3", fogParm3Read.c_str() );
	}

	if( hasLightOrigin && hasEntityRotation )
	{
		// TRACK J ( J-d editor, C5 ): the fixture keeps its "rotation" ( deleting it snapped the model to no rotation, on a
		// Cancel too ). The light reads light_rotation before rotation, so its own axis goes there, at six decimals
		e->Set( "light_rotation", angles.ToMat3().ToString( 6 ) );
	}
	else
	{
		e->Set( "rotation", DELETE_VAL );
		e->Set( "light_rotation", DELETE_VAL );
	}

	if( hasLightOrigin )
	{
		// "angle" stays: on a light_origin light it orients the fixture, and both the light and
		// FromDict read light_angles before it
		e->SetAngles( "light_angles", angles );
	}
	else
	{
		// V-B13: FromDict has folded a legacy yaw into the angles, so a kept "angle" would
		// resurrect it whenever the rotation is zeroed
		e->Set( "angle", DELETE_VAL );

		// the engine reads light_angles before angles, so a stale one would hide every edit
		e->Set( "light_angles", DELETE_VAL );

		if( angles.yaw != 0.0f || angles.pitch != 0.0f || angles.roll != 0.0f )
		{
			e->SetAngles( "angles", angles );
		}
		else
		{
			e->Set( "angles", DELETE_VAL );
		}
	}
	// only an emitter, or a light that carries an emitter block, writes emit keys: a disabled block
	// writes emitter "0" and leaves its emit_* keys on the light, so the Emitter tab brings them back.
	if( emitter.enabled || hasEmitterBlock || pictureEmitter )
	{
		emitterData_t block = emitter;
		block.shape = ShapeForLightType( lightType );
		// TRACK J ( WP-J26 ): held as a texture light, written as the emitter it is; the texture light's keys are written above
		if( pictureEmitter )
		{
			block.enabled = true;
			block.textureMode = EMT_PICTURE;
		}
		EM_WriteToDict( e, block, /*deleteWhenDisabled=*/ false );
		if( emitter.enabled )
		{
			e->Set( "emit_auto_range", autoRange ? "1" : "0" );
		}
		// TRACK J ( WP-J26, Carbon's review of the fixes 1 ): a light read at 2 without curve keys is written without them, as it was read:
		// the parse's defaults written here became a curve of its own on the next read, and a switch to 0 or 1 kept them
		if( pictureEmitter && noCurveKeys )
		{
			for( int i = 0; i < ( int )( sizeof( LIGHT_CURVE_KEYS ) / sizeof( LIGHT_CURVE_KEYS[0] ) ); i++ )
			{
				e->Set( LIGHT_CURVE_KEYS[i], DELETE_VAL );
			}
		}
	}
}

LightInfo::LightInfo()
{
	Defaults();
}


// ########### LightEditor #############

LightEditor& LightEditor::Instance()
{
	static LightEditor instance;
	return instance;
}


// static
void LightEditor::ReInit( const idDict* dict, idEntity* light )
{
	Instance().Init( dict, light );
}

void LightEditor::Init( const idDict* dict, idEntity* light )
{
	// D31 / RV-6: every selection (E0 LMB, the panel's FireWeapon pick, Ctrl+D) starts in AUTO with
	// no checkpoint and no modal; mode, the press queue, the key
	// latches, the delta reference and the committed list survive
	easyState = EASY_AUTO;
	modalKey = 0;
	modalX = 0;
	modalY = 0;
	modalWheel = 0;
	checkpointUndo.Defaults();
	checkpointEmit.Clear();
	modalBase.Defaults();
	modalEntry.Defaults();
	lastAimHit = false;

	// MA-8: the selected light picked again (a panel pick held past SelectEntity's 300 ms debounce,
	// or F out of AUTO and a re-pick) keeps its original and is not seeded again: its spawnArgs now
	// hold the preview, and a fresh FromDict would make Cancel restore the preview
	if( light != NULL && light == lightEntity )
	{
		AutoCaptureBase( cur, autoBase );
		return;
	}

	// TRACK J ( J-d editor, V2 ): another light is picked while this one has a preview nobody applied ( le_select, a pick
	// in the panel's fly mode ): the preview is taken back, as Cancel takes it. Left on the light it became the "original"
	// of its next selection, and an Apply there committed edits the mapper had walked away from. Nothing happens after an
	// Apply, a Cancel or Ctrl+D's commit ( entityTouched is off, or no light is selected )
	CancelChanges();

	Reset();

	if( textureNames.Num() == 0 )
	{
		LoadLightTextures();
	}

	if( styleNames.Num() == 0 )
	{
		LoadLightStyles();
	}

	if( dict )
	{
		original.FromDict( dict );
		cur.FromDict( dict );
		CopyPrefixKeys( *dict, originalEmit, "emit" );
		// TRACK J ( WP-J26, Carbon's review 3 ): the light's texture light shape ( a converted light's kept frustum keys, a picture
		// emitter's or a texture spot's own ), before the preview deletes it at 0 or 1
		CopyFrustumKeys( *dict, originalFrustum );
		keptFrustum = originalFrustum;

		gameEdit->EntityGetOrigin( light, entityPos );

		// D24: the locator matches an unnamed map light by the "origin" it was spawned with
		dict->GetVector( "origin", "", spawnOrigin );

		// EA-2 / EB-2: a bound light keeps its master-relative pose, so the preview cannot show it
		// moving (only a map "bind" key is seen here; a script bind is not)
		if( dict->GetString( "bind" )[0] != '\0' )
		{
			common->Warning( "LightEditor: this light is bound to '%s': origin and rotation edits are committed but not previewed", dict->GetString( "bind" ) );
		}

		const char* name = dict->GetString( "name", NULL );
		entityNameFromDict = ( name != NULL );
		if( name )
		{
			entityName = name;
			//title.Format( "Light Editor: %s at (%s)", name, entityPos.ToString() );
		}
		else
		{
			//idassert( 0 && "LightEditor::Init(): Given entity has no 'name' property?!" );
			entityName = gameEdit->GetUniqueEntityName( "light" );

			//title.Format( "Light Editor: <unnamed> light at (%s)", entityPos.ToString() );
		}

		// D6: one ImGui window id with and without a light, so deselecting does not move the panel
		title = "Light Editor###LightEditor";

		// TRACK J ( J-d editor, C6 ): the list holds lower-case names, so the lookup ignores case ( "fogs/basicFog", which
		// "Make it a fog light" writes, showed as <No Texture> ); the style index is set either way
		SelectCurrentTexture();

		// RB: light styles
		currentStyleIndex = ( cur.lightStyle >= 0 && cur.lightStyle < styleNames.Num() ) ? cur.lightStyle + 1 : 0;

		panelOpenFog = LightIsFogLight( cur );		// TRACK J ( J-d editor, the layout )
	}
	else
	{
		// no previous light's locator inputs may survive into a commit (D30)
		entityName.Clear();
		entityNameFromDict = false;
		spawnOrigin.Zero();
	}

	// D24: DuplicateLight raises the flag right before calling Init for its copy
	lightIsNew = duplicateIsNew;
	duplicateIsNew = false;

	this->lightEntity = light;

	// plan 3.3: AUTO keeps the endpoint dimensions the light has when it is entered
	AutoCaptureBase( cur, autoBase );
}

// a modal gesture, or ( TRACK J, J-d editor, C9 ) a text field of the panel being typed in: the usercmd keys are polled apart
// from the events ImGui takes, so without this "1e2" typed into a field walks the player. V5: under the conditions the
// panel is drawn under ( shown, not easy mode; the editor need not be open, g_editEntityMode 1 shows the panel too ), and
// never during a right-mouse flight: ImGui gets no click then to end the field, and the lock froze the flight
bool LightEditor::WantsViewLock() const
{
	if( EasyModeActive() )
	{
		return easyState == EASY_MODAL;
	}
	return isShown && panelWantsText && !ImGuiHook::RightMouseActive();
}

// TRACK J ( J-d editor, V1 ): the open editor leaves easy mode for the panel ( the le_panel command, which le_select runs )
void LightEditor::ShowPanel()
{
	if( EasyModeActive() )
	{
		SwitchMode();
		pressQueue.Clear();
	}
}

// TRACK J ( WP-J26, Carbon's review 3 ): the light's live keys with the texture light's shape it had at selection ( CopyFrustumKeys: the
// frustum and the rotation it is in ): the preview's ToDict deletes the frustum from an emitter at 0 or 1, and a spot emitter's
// rotation is its beam's, so the switch to 2 must find the texture light it was. SetEmitTexture decides whether that shape still fits
static void AddKeptFrustum( idDict& keys, const idDict& keptFrustum )
{
	if( keptFrustum.GetNumKeyVals() == 0 )
	{
		return;
	}
	for( int i = 0; i < ( int )( sizeof( LIGHT_ROTATION_KEYS ) / sizeof( LIGHT_ROTATION_KEYS[0] ) ); i++ )
	{
		keys.Delete( LIGHT_ROTATION_KEYS[i] );
	}
	for( int i = 0; i < keptFrustum.GetNumKeyVals(); i++ )
	{
		keys.Set( keptFrustum.GetKeyVal( i )->GetKey(), keptFrustum.GetKeyVal( i )->GetValue() );
	}
}

void LightEditor::SwitchKeys( idDict& keys ) const
{
	keys = *gameEdit->EntityGetSpawnArgs( lightEntity );
	AddKeptFrustum( keys, keptFrustum );
}

// Carbon's review of the fixes 2: the shape cur has as a texture light ( a picture emitter, or Source: Texture ), as ToDict writes it,
// before a switch takes it to the curve: edits made at 2 since the selection are kept, and a point or sun leaves no frustum to bring back
void LightEditor::KeepTextureShape()
{
	if( cur.emitter.enabled )
	{
		return;
	}
	idDict shape;
	cur.ToDict( &shape );
	CopyFrustumKeys( shape, keptFrustum );
}

// TRACK J ( WP-J26 ): le_emitTexture, the panel's "Light from" choice on the light le_select picked, applied as the panel applies an
// edit ( the renderer derives the light again )
bool LightEditor::CommandEmitTexture( int mode )
{
	if( lightEntity == NULL )
	{
		common->Printf( "le_emitTexture: no light selected ( le_select )\n" );
		return false;
	}
	if( !cur.emitter.enabled && !cur.pictureEmitter )
	{
		common->Printf( "le_emitTexture: '%s' is a texture light, not an emitter\n", entityName.c_str() );
		return false;
	}
	ShowPanel();		// the panel's state, as the choice is made there ( an easy mode's AUTO base would keep the shape before )
	KeepTextureShape();
	idDict keys;
	SwitchKeys( keys );
	const int applied = SetEmitTexture( cur, mode, keys );
	TempApplyChanges();
	common->Printf( "le_emitTexture: '%s' at emit_texture %d%s\n", entityName.c_str(), applied, ( applied != mode ) ? " ( its material is refused at 1 and 2 )" : "" );
	return applied == mode;
}

// TRACK J ( WP-J26 ): le_save, the panel's save ( Ctrl+S ): the selected light first, then every pending Apply
bool LightEditor::CommandSave()
{
	if( lightEntity == NULL )
	{
		common->Printf( "le_save: no light selected ( le_select )\n" );
		return false;
	}
	const bool saved = SaveChanges( true, false );
	common->Printf( "le_save: '%s' %s%s\n", entityName.c_str(), saved ? "saved" : "not saved: ", saved ? "" : lastWarning.c_str() );
	return saved;
}

void LightEditor::Reset()
{
	title = "Light Editor: no Light selected!###LightEditor";
	entityPos.x = idMath::INFINITUM;
	entityPos.y = idMath::INFINITUM;
	entityPos.z = idMath::INFINITUM;

	original.Defaults();
	originalEmit.Clear();
	originalFrustum.Clear();		// TRACK J ( WP-J26 )
	keptFrustum.Clear();
	textureRefused.Clear();
	cur.Defaults();

	lightEntity = NULL;
	currentTextureIndex = 0;
	currentTexture = NULL;
	currentTextureMaterial = NULL;
	currentStyleIndex = 0;

	mCurrentGizmoOperation = ImGuizmo::TRANSLATE;
	mCurrentGizmoMode = ImGuizmo::WORLD;

	useSnap = false;
	//snap = { 1.f, 1.f, 1.f };
	//bounds[] = { -0.5f, -0.5f, -0.5f, 0.5f, 0.5f, 0.5f };
	//boundsSnap[] = { 0.1f, 0.1f, 0.1f };
	boundSizing = false;
	boundSizingSnap = false;

	shortcutSaveMapEnabled = true;
	shortcutDuplicateLightEnabled = true;
	entityTouched = false;		// TRACK J ( J-d editor, C5 )
	panelWantsText = false;		// TRACK J ( J-d editor, C9 )
	panelPopupOpen = false;		// TRACK J ( J-d editor, V8 )
	escapePressed = false;

	// TRACK J ( J-d editor ): the next panel frame splits the selected light's colour and reads its sun aim afresh
	panelTintValid = false;
	panelTint.Set( 1.0f, 1.0f, 1.0f );
	panelIntensity = 1.0f;
	panelColorShown.Set( 1.0f, 1.0f, 1.0f );
	panelSunAimValid = false;
	panelSunAzimuth = SUN_AIM_DEFAULT_AZIMUTH;
	panelSunElevation = SUN_AIM_DEFAULT_ELEVATION;
	panelSunCenterShown.Zero();
}

namespace
{
class idSort_textureNames : public idSort_Quick< idStr, idSort_textureNames >
{
public:
	int Compare( const idStr& a, const idStr& b ) const
	{
		return a.Icmp( b );
	}
};
} //anon. namespace

void LightEditor::LoadLightTextures()
{
	textureNames.Clear();
	fogMaterialNames.Clear();

	int count = declManager->GetNumDecls( DECL_MATERIAL );

	for( int i = 0; i < count; i++ )
	{
		// just get the name of the light material
		const idMaterial* mat = declManager->MaterialByIndex( i, false );

		idStr matName = mat->GetName();
		matName.ToLower();

		if( matName.Icmpn( "lights/", strlen( "lights/" ) ) == 0 || matName.Icmpn( "fogs/", strlen( "fogs/" ) ) == 0 )
		{
			// actually load the material
			const idMaterial* material = declManager->FindMaterial( matName, false );
			if( material != NULL && material->IsFogLight() )
			{
				fogMaterialNames.Append( matName );	// V7: every fog light under lights/ and fogs/, whatever its editor image
			}
			if( material != NULL )
			{
				// check if the material has textures or is just a leftover from the development
				idImage* editorImage = mat->GetLightEditorImage();
				if( !editorImage->IsLoaded() )
				{
					editorImage->DeferredLoadImage();
				}

				if( !editorImage->IsDefaulted() )
				{
					textureNames.Append( matName );
				}
			}
		}
	}

	textureNames.SortWithTemplate( idSort_textureNames() );
	fogMaterialNames.SortWithTemplate( idSort_textureNames() );
}

// static
bool LightEditor::TextureItemsGetter( void* data, int idx, const char** outText )
{
	LightEditor* self = static_cast<LightEditor*>( data );
	if( idx == 0 )
	{
		*outText = "<No Texture>";
		return true;
	}

	// as index 0 has special purpose, the "real" index is one less
	--idx;

	if( idx < 0 || idx >= self->textureNames.Num() )
	{
		*outText = "<Invalid Index!>";
		return false;
	}

	*outText = self->textureNames[idx].c_str();

	return true;
}

void LightEditor::LoadCurrentTexture()
{
	currentTexture = NULL;

	if( currentTextureIndex > 0 && cur.strTexture.Length() > 0 )
	{
		const idMaterial* mat = declManager->FindMaterial( cur.strTexture, false );
		if( mat != NULL )
		{
			currentTexture = mat->GetLightEditorImage();
			if( currentTexture )
			{
				// RB: create extra 2D material of the image for UI rendering

				// HACK that deserves being called a hack
				idStr uiName( "lighteditor/" );
				uiName += currentTexture->GetName();

				currentTextureMaterial = declManager->FindMaterial( uiName, true );
			}
		}
	}
}

// V7: the Texture tab's combo index of cur.strTexture ( 0 is "<No Texture>" ), and its image
void LightEditor::SelectCurrentTexture()
{
	currentTextureIndex = 0;
	for( int i = 0; i < textureNames.Num(); i++ )
	{
		if( textureNames[i].Icmp( cur.strTexture ) == 0 )
		{
			currentTextureIndex = i + 1;
			break;
		}
	}
	LoadCurrentTexture();
}

// TRACK J ( WP-J26 ): the Texture combo and its image, as the texture light's branch of the Source section drew them; an emitter at
// emit_texture 1 shows it too. True on a change
bool LightEditor::DrawTextureChoice()
{
	bool changes = false;
	if( ImGui::Combo( "Texture##texCombo", &currentTextureIndex, TextureItemsGetter, this, textureNames.Num() + 1 ) )
	{
		// -1 because 0 is "<No Texture>"
		const idStr picked = ( currentTextureIndex > 0 ) ? textureNames[currentTextureIndex - 1] : "";
		// Carbon's review 2: an emitter at emit_texture 1 or 2 refuses a fog, blend or ambient material ( EM_ResolveTextureMaterial ), and
		// the game would then draw it at 0 while the editor held 1 or 2: the pick is not taken, the light keeps its material
		if( TexturePickRefused( cur, picked.c_str() ) )
		{
			textureRefused = picked;
			SelectCurrentTexture();
		}
		else
		{
			changes = true;
			textureRefused.Clear();
			cur.strTexture = picked;
			LoadCurrentTexture();
		}
	}
	if( currentTextureIndex == 0 && cur.strTexture.Length() > 0 )
	{
		// a material the list does not hold ( no editor image ): said, so <No Texture> is not read as none
		ImGui::TextDisabled( "The light's material is %s ( not in the list ).", cur.strTexture.c_str() );
	}
	if( textureRefused.Length() > 0 && TexturePickRefused( cur, textureRefused.c_str() ) )
	{
		ImGui::TextDisabled( "%s is a fog, blend or ambient material, which Light from 1 and 2 refuse: the light keeps its own.", textureRefused.c_str() );
	}

	if( currentTextureMaterial != nullptr && currentTexture != nullptr )
	{
		// rough edges: fitted into 192 x 192 ( it was drawn at its upload size, up to 1024 across )
		const float imageWidth = ( float )currentTexture->GetUploadWidth();
		const float imageHeight = ( float )currentTexture->GetUploadHeight();
		const float fit = Min( 1.0f, 192.0f / Max( Max( imageWidth, imageHeight ), 1.0f ) );
		ImVec2 size( imageWidth * fit, imageHeight * fit );

		ImGui::Image( ( void* )currentTextureMaterial, size, ImVec2( 0, 0 ), ImVec2( 1, 1 ),
					  ImColor( 255, 255, 255, 255 ), ImColor( 255, 255, 255, 128 ) );
		ImGui::TextDisabled( "%d x %d", ( int )imageWidth, ( int )imageHeight );
	}
	return changes;
}

// static
bool LightEditor::FogMaterialItemsGetter( void* data, int idx, const char** outText )
{
	LightEditor* self = static_cast<LightEditor*>( data );
	if( idx < 0 || idx >= self->fogMaterialNames.Num() )
	{
		*outText = "<Invalid Index!>";
		return false;
	}
	*outText = self->fogMaterialNames[idx].c_str();
	return true;
}

/*
================
LightEditor::DrawFogTab

V7 ( rows 155, 175, 156, 241, 211 ): the Fog tab, since TRACK J ( J-d editor ) the panel's Fog & Volumetrics section. Not a
kind: opening it changes nothing on the light. On a fog light: which fog draws it
and why ( track V's R_VolumetricFogLightStatus, worded here ), a session switch on r_volumetricFog, the fog material, the
density, the albedo, the glow, soft sides and "Drawn by"; on any other light a button that makes it one. ( WP-J27: the
emitter's switch "Bloom glow", emit_glow, moved to the Bloom tab. ) Returns true when a control changed the light.
================
*/
bool LightEditor::DrawFogTab()
{
	bool changed = false;

	if( !LightIsFogLight( cur ) )
	{
		// TRACK J ( J-d editor, the layout ): the light's own place in the froxel fog ( the key volumetric ) sits here now,
		// with the rest of the fog, and no longer under Misc Options
		static const char* volumetricOptions[] = { "Automatic", "Always", "Never" };
		changed |= ImGui::Combo( "Light in the fog", &cur.volumetricMode, volumetricOptions, IM_ARRAYSIZE( volumetricOptions ) );
		ImGui::SetItemTooltip( "%s", "The key volumetric: whether this light lights the volumetric fog. Automatic leaves it to the renderer, Always puts it in, Never keeps it out" );

		changed |= ImGui::Checkbox( "Media shadows", &cur.mediaShadows );
		ImGui::SetItemTooltip( "%s", "mediaShadows: cast volumetric media shadows through froxel fog/smoke onto surfaces and fog when r_lightFroxels is active" );

		ImGui::Spacing();
		ImGui::TextWrapped( "This light is not a fog light." );
		if( ImGui::Button( "Make it a fog light" ) )
		{
			LightMakeFogLight( cur );		// an emitter becomes a texture light: the header's Source then shows Texture
			SelectCurrentTexture();
			changed = true;
		}
		ImGui::SetItemTooltip( "%s", "Gives the light the material fogs/basicFog. An emitter becomes a texture light for it ( Source: Texture ); its emit keys are kept" );
		return changed;
	}

	// which fog draws the light
	const bool fogOn = cvarSystem->GetCVarBool( "r_volumetricFog" );
	if( !fogOn )
	{
		ImGui::TextWrapped( "The volumetric fog is off. This light is drawn by the classic fog pass: only Colour and Density show. Albedo, Glow and Soft sides show with the volumetric fog on." );
	}
	else
	{
		const char* why = NULL;
		switch( R_VolumetricFogLightStatus( gameEdit->EntityGetLightDefHandle( lightEntity ) ) )
		{
			case FOGLIGHT_STATUS_FROXEL:		why = NULL; break;
			case FOGLIGHT_STATUS_UNKNOWN:		why = "-"; break;
			case FOGLIGHT_STATUS_NOT_FOGLIGHT:	why = "!"; break;	// reviews QR2 F-1, QR3-4, O2-6, CN4-1: worded below, no fog draws it
			case FOGLIGHT_STATUS_LIGHTS_OFF:	why = "the volumetric fog takes no fog lights ( r_volumetricFogLights, r_volumetricFogMedia or r_volumetricFogTranslucent off, or the furnace on )"; break;	// reviews O2-10, O1-11
			case FOGLIGHT_STATUS_NO_STAGE:		why = "its material has no stage"; break;
			case FOGLIGHT_STATUS_SPECTRUM:		why = "its material is of another colour spectrum"; break;
			case FOGLIGHT_STATUS_MATRIX:		why = "its material moves its texture"; break;
			case FOGLIGHT_STATUS_PARALLEL:		why = "it is a parallel light"; break;
			case FOGLIGHT_STATUS_NEVER:			why = "this light says \"Classic fog pass only\""; break;
			case FOGLIGHT_STATUS_STRENGTH:		why = "its strength is 0"; break;
			case FOGLIGHT_STATUS_REACH:			why = "it is farther than the fog's reach from the eye"; break;
			default:							why = ""; break;
		}
		if( why == NULL )
		{
			ImGui::TextWrapped( "Drawn by the volumetric fog." );
		}
		else if( why[0] == '\0' )
		{
			ImGui::TextWrapped( "Not in the last view: no fog draws it now." );
		}
		else if( why[0] == '!' )
		{
			ImGui::TextWrapped( "No fog draws it: its material in the game is not a fog light now ( a script set another, or a new material shows next frame )." );
		}
		else if( why[0] == '-' )
		{
			ImGui::TextWrapped( "The light has no render light now ( switched off? ): no fog draws it." );	// review CN3-8
		}
		else
		{
			ImGui::TextWrapped( "Drawn by the classic fog pass, because %s.", why );
		}
	}
	// TRACK J ( J-d editor, rough edges ): the label says it is the session's switch, not a key of this light
	bool preview = fogOn;
	if( ImGui::Checkbox( "Preview volumetric fog ( whole session )", &preview ) )
	{
		cvarSystem->SetCVarBool( "r_volumetricFog", preview );	// for the session: the cvar is not archived
	}
	ImGui::SetItemTooltip( "%s", "Switches r_volumetricFog for every light until the game is closed. It is not saved with this light or with the map" );

	// the fog material: fog lights only
	int fogIndex = -1;
	for( int i = 0; i < fogMaterialNames.Num(); i++ )
	{
		if( fogMaterialNames[i].Icmp( cur.strTexture ) == 0 )
		{
			fogIndex = i;
			break;
		}
	}
	if( ImGui::Combo( "Fog material", &fogIndex, FogMaterialItemsGetter, this, fogMaterialNames.Num() ) && fogIndex >= 0 )
	{
		cur.strTexture = fogMaterialNames[fogIndex];
		SelectCurrentTexture();
		changed = true;
	}

	// the density: the key shaderParm3, where the material's first stage takes its alpha from it
	const idMaterial* material = declManager->FindMaterial( cur.strTexture, false );
	const shaderStage_t* stage = ( material != NULL && material->GetNumStages() > 0 ) ? material->GetStage( 0 ) : NULL;
	ImGui::SeparatorText( "Density" );
	if( stage == NULL || stage->color.registers[3] != EXP_REG_PARM3 )
	{
		ImGui::TextWrapped( "This material sets its own fog distance: the light's density does not change it." );
	}
	else
	{
		static const char* forms[] = { "Distance", "Faint ( fixed 500 units )" };
		int form = LightFogFaint( cur.fogParm3 ) ? 1 : 0;
		if( ImGui::Combo( "Form", &form, forms, IM_ARRAYSIZE( forms ) ) )
		{
			cur.fogParm3 = ( form == 0 ) ? 500.0f : 0.5f;
			cur.fogParm3Edited = true;
			changed = true;
		}
		if( form == 0 )
		{
			float distance = ( cur.fogParm3 > 1.0f ) ? cur.fogParm3 : 500.0f;		// DEFAULT_FOG_DISTANCE: an alpha of at most 1
			if( DrawFogDensityControls( distance, cvarSystem->GetCVarFloat( "r_volumetricFogLightRate" ) ) )
			{
				cur.fogParm3 = distance;
				cur.fogParm3Edited = true;
				changed = true;
			}
		}
		else
		{
			float strength = Max( cur.fogParm3, 0.0f );
			if( ImGui::SliderFloat( "Strength##fogStrength", &strength, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp ) )
			{
				cur.fogParm3 = strength;
				cur.fogParm3Edited = true;
				changed = true;
			}
		}
	}

	// the medium in the volumetric fog
	ImGui::SeparatorText( "In the volumetric fog" );
	// TRACK J ( WP-J23 ): a light without the key scatters the fog lights' default ( r_volumetricFogLightAlbedo ); its own albedo
	// starts at that value, so ticking the box changes nothing until the slider moves
	{
		const float cvarAlbedo = cvarSystem->GetCVarFloat( "r_volumetricFogLightAlbedo" );
		const float defaultAlbedo = IEEE_FLT_IS_NAN( cvarAlbedo ) ? 0.0f : idMath::ClampFloat( 0.0f, 1.0f, cvarAlbedo );		// as the record reads it
		if( ImGui::Checkbox( "Own albedo", &cur.fogAlbedoOwn ) )
		{
			if( cur.fogAlbedoOwn )
			{
				cur.fogAlbedo = defaultAlbedo;
			}
			changed = true;
		}
		ImGui::SetItemTooltip( "%s", "fog_albedo on this light, 0 to 1: the share of its fog that scatters the lamps inside it and the ambient. Without it the light takes the default for fog lights ( r_volumetricFogLightAlbedo )" );
		if( cur.fogAlbedoOwn )
		{
			changed |= DrawFogAlbedoControl( cur.fogAlbedo );
		}
		else
		{
			ImGui::TextWrapped( "Albedo: %.2f, the default for fog lights ( r_volumetricFogLightAlbedo ).", defaultAlbedo );
		}
	}
	// TRACK J ( J-d editor, the sliders ): the whole range of each key on a logarithmic track ( the top quarter of Glow and
	// fifteen sixteenths of Soft sides could only be typed ), typed values clamped; PanelGuardEdits takes a nan back
	changed |= ImGui::SliderFloat( "Glow", &cur.fogEmission, 0.0f, 8.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic );
	ImGui::SetItemTooltip( "%s", "fog_emission, 0 to 8: how strongly the fog glows in the light's colour. 1 is the usual glow, 0 none" );
	changed |= ImGui::SliderFloat( "Soft sides", &cur.fogEdge, 0.0f, 4096.0f, "%.0f units", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic );
	ImGui::SetItemTooltip( "%s", "fog_edge, 0 to 4096 units: the fog thins out over this distance inside each side of its box. 0 = hard sides" );
	const bool colourIsParms = stage != NULL && stage->color.registers[0] == EXP_REG_PARM0 && stage->color.registers[1] == EXP_REG_PARM1
							   && stage->color.registers[2] == EXP_REG_PARM2;
	ImGui::TextWrapped( colourIsParms ? "The colour tints the glow only. Set it under Color above." : "This material ignores the light's colour." );

	// row 51 for a fog light: its two meaningful values; a light that says "volumetric" 1 shows it as a third entry, kept until
	// another is chosen ( review CN3-6 )
	static const char* drawnBy[] = { "Automatic", "Classic fog pass only", "Always ( as Automatic for a fog light )" };
	int drawn = ( cur.volumetricMode == 2 ) ? 1 : ( cur.volumetricMode == 1 ) ? 2 : 0;
	if( ImGui::Combo( "Drawn by", &drawn, drawnBy, ( cur.volumetricMode == 1 ) ? 3 : 2 ) )
	{
		cur.volumetricMode = ( drawn == 1 ) ? 2 : ( drawn == 2 ) ? 1 : 0;
		changed = true;
	}
	return changed;
}

// WP-J27: a Bloom tab slider with its tooltip. AlwaysClamp keeps a typed value in its range, as the editor's other sliders; a
// value typed as "nan" takes the key's default ( a clamp passes a NaN through )
// TRACK J ( J-d editor, the sliders ): 'logarithmic' for a value whose useful part is the low end of its range; an inf is
// taken back as a nan is
static bool LightBloomSlider( const char* label, float& value, float minValue, float maxValue, float defaultValue, const char* format, const char* tooltip, bool logarithmic = false )
{
	const bool changed = ImGui::SliderFloat( label, &value, minValue, maxValue, format, logarithmic ? ( ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic ) : ImGuiSliderFlags_AlwaysClamp );
	ImGui::SetItemTooltip( "%s", tooltip );
	if( changed && ( IEEE_FLT_IS_NAN( value ) || IEEE_FLT_IS_INF( value ) ) )
	{
		value = defaultValue;
	}
	return changed;
}

/*
================
LightEditor::DrawBloomTab

WP-J27 ( the owner, 2026-11-27: "make lights have their own bloom settings under a tab in the light editor, so that bloom per
emissive source is configurable, because I sometimes want the regular unpointed glow, and sometimes I want the stars with
configurable points/widths" ): the Bloom tab, on every light. Not a kind, as the Fog tab: opening it changes nothing on the
light, since TRACK J ( J-d editor ) the panel's Bloom section. A line on where each value shows, the emitter's switch "Bloom glow"
( emit_glow, moved here from the Fog tab ), the shape ( As the view, Star, Glow ), the strength, the light's own hot boost, then
the chosen shape's values; the other shape's values stay on the light ( LightBloom ). Every label carries a "##bloom" id, so
none shares an ImGui id with another tab's control of the same name. Returns true when a control changed the light.
================
*/
bool LightEditor::DrawBloomTab()
{
	bool changed = false;
	LightBloom& bloom = cur.bloom;
	LightBloom defaults;
	defaults.Defaults();

	ImGui::TextWrapped( "Shape and hot boost show under Fourier Bloom ( System Options, Bloom ); Strength with Bloom From set to Emitters and Fog." );

	changed |= ImGui::Checkbox( "Bloom glow##bloomEmitGlow", &cur.emitGlow );
	ImGui::SetItemTooltip( "Off ( emit_glow 0 ): this light's fog and its visual model give no bloom glow." );

	static const char* shapes[] = { "As the view", "Star", "Glow" };		// BLOOM_STYLE_VIEW, BLOOM_STYLE_STAR, BLOOM_STYLE_GLOW
	int shape = idMath::ClampInt( BLOOM_STYLE_VIEW, BLOOM_STYLE_GLOW, bloom.shape );
	if( ImGui::Combo( "Shape##bloomShape", &shape, shapes, IM_ARRAYSIZE( shapes ) ) )
	{
		bloom.shape = idMath::ClampInt( BLOOM_STYLE_VIEW, BLOOM_STYLE_GLOW, shape );
		changed = true;
	}
	ImGui::SetItemTooltip( "bloom_shape. As the view: the System Options bloom shape and values. Star: diffraction spikes with this light's own points and widths. Glow: the regular unpointed glow with this light's own radius and glare. The values of the shape not chosen stay on the light." );

	changed |= LightBloomSlider( "Strength##bloomStrength", bloom.intensity, 0.0f, 4.0f, defaults.intensity, "%.2f",
								 "bloom_intensity: this light enters the bloom this many times, 0 to 4; 1 is as the view's.", true );

	changed |= ImGui::Checkbox( "Own hot boost##bloomHotBoostOwn", &bloom.hotBoostOwn );
	ImGui::SetItemTooltip( "Off: no bloom_hot_boost, the light takes the view's hot boost. On: the light's own, 0 included." );
	if( bloom.hotBoostOwn )
	{
		changed |= LightBloomSlider( "Hot boost##bloomHotBoost", bloom.hotBoost, 0.0f, 8.0f, defaults.hotBoost, "%.2f stops",
									 "bloom_hot_boost: brightens the light's hottest pixels for the Fourier bloom only, so its star or glow carries further; it replaces the view's hot boost ( System Options, Hot Boost ) for this light." );
	}

	if( bloom.shape == BLOOM_STYLE_STAR )
	{
		ImGui::SeparatorText( "Star" );

		// the key is the arms through the lamp; each arm is two points of the star
		static const char* points[] = { "2 points", "4 points", "6 points", "8 points", "10 points", "12 points", "14 points" };
		int arms = idMath::ClampInt( 1, 7, bloom.spikes ) - 1;
		if( ImGui::Combo( "Points##bloomSpikes", &arms, points, IM_ARRAYSIZE( points ) ) )
		{
			bloom.spikes = idMath::ClampInt( 0, 6, arms ) + 1;
			changed = true;
		}
		ImGui::SetItemTooltip( "bloom_spikes: the arms through the lamp, 1 to 7; each arm is two points ( 3 arms, 6 points, by default )." );

		changed |= LightBloomSlider( "Rotation##bloomSpikeRotation", bloom.spikeRotation, 0.0f, 1.0f, defaults.spikeRotation, "%.2f",
									 "bloom_spike_rotation: turns the star; 0 and 1 are the same." );
		changed |= LightBloomSlider( "Length##bloomSpikeRadius", bloom.spikeRadius, 0.0f, 1.0f, defaults.spikeRadius, "%.2f",
									 "bloom_spike_radius: how far the arms reach: 0 short and tight to the light, 1 the whole reach." );
		changed |= LightBloomSlider( "Width##bloomSpikeBlur", bloom.spikeBlur, 0.0f, 1.0f, defaults.spikeBlur, "%.2f",
									 "bloom_spike_blur: the arms' width, softening their edges." );
		changed |= LightBloomSlider( "Spread##bloomSpikeSpread", bloom.spikeSpread, 0.0f, 1.0f, defaults.spikeSpread, "%.2f",
									 "bloom_spike_spread: fans each arm out along its length; 0 is thin lines." );
		changed |= LightBloomSlider( "Ratio##bloomSpikeRatio", bloom.spikeRatio, -1.0f, 1.0f, defaults.spikeRatio, "%+.2f",
									 "bloom_spike_ratio: stretches the star across ( above 0 ) or up and down ( below 0 )." );
		changed |= LightBloomSlider( "Ringing##bloomSpikeRinging", bloom.spikeRinging, 0.0f, 1.0f, defaults.spikeRinging, "%.2f",
									 "bloom_spike_ringing: the bright and dark bands along each arm." );
		changed |= LightBloomSlider( "Spectral shift##bloomSpikeShift", bloom.spikeShift, 0.0f, 1.0f, defaults.spikeShift, "%.2f",
									 "bloom_spike_shift: a rainbow along the arms, each colour's spikes a little longer or shorter." );
		changed |= LightBloomSlider( "Fall-off##bloomSpikeFalloff", bloom.spikeFalloff, 0.0f, 1.0f, defaults.spikeFalloff, "%.2f",
									 "bloom_spike_falloff: 0 is the plan's short fall; more carries the light further along the arms." );
	}
	else if( bloom.shape == BLOOM_STYLE_GLOW )
	{
		ImGui::SeparatorText( "Glow" );
		changed |= LightBloomSlider( "Radius##bloomGlowRadius", bloom.glowRadius, 0.0f, 1.0f, defaults.glowRadius, "%.2f",
									 "bloom_glow_radius: how far the glow spreads round the light, a share of the reach." );
		changed |= LightBloomSlider( "Glare##bloomGlare", bloom.glare, 0.0f, 1.0f, defaults.glare, "%.2f",
									 "bloom_glare: a tight bright core within the glow." );
	}
	else
	{
		ImGui::TextWrapped( "This light takes the System Options bloom shape and values." );
	}
	return changed;
}

void LightEditor::LoadLightStyles()
{
	styleNames.Clear();

	const idDeclEntityDef* decl = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, "light", false ) );
	if( decl == NULL )
	{
		return;
	}

	int numStyles = decl->dict.GetInt( "num_styles", "0" );
	if( numStyles > 0 )
	{
		for( int i = 0; i < numStyles; i++ )
		{
			idStr style = decl->dict.GetString( va( "light_style%d", i ) );
			styleNames.Append( style );
		}
	}
	else
	{
		// RB: it's not defined in entityDef light so use predefined Quake 1 table
		for( int i = 0; i < 12; i++ )
		{
			idStr style( predef_lightstylesinfo[ i ] );
			styleNames.Append( style );
		}
	}
}

// static
bool LightEditor::StyleItemsGetter( void* data, int idx, const char** outText )
{
	LightEditor* self = static_cast<LightEditor*>( data );
	if( idx == 0 )
	{
		*outText = "<No Lightstyle>";
		return true;
	}

	// as index 0 has special purpose, the "real" index is one less
	--idx;

	if( idx < 0 || idx >= self->styleNames.Num() )
	{
		*outText = "<Invalid Index!>";
		return false;
	}

	*outText = self->styleNames[idx].c_str();

	return true;
}

void LightEditor::TempApplyChanges()
{
	applyPending = false;

	if( lightEntity != NULL )
	{
		idDict d;
		cur.ToDict( &d );

		gameEdit->EntityChangeSpawnArgs( lightEntity, &d );
		gameEdit->EntityUpdateChangeableSpawnArgs( lightEntity, NULL );
		entityTouched = true;
	}
}

int LightEditor::FindCommit( const char* name ) const
{
	for( int i = 0; i < committed.Num(); i++ )
	{
		if( committed[i].entityName.Icmp( name ) == 0 )
		{
			return i;
		}
	}
	return -1;
}

// D24: a name no spawned entity, no in-memory map entity and no committed light uses yet;
// GetUniqueEntityName only looks at spawned entities and is deterministic, so it would hand
// out a name already given to an unnamed map light in this session
idStr LightEditor::InventLightName() const
{
	// MAX_GENTITIES is game-private; the bound is far above any map's entity count
	idStr name;
	for( int id = 0; id < ( 1 << 16 ); id++ )
	{
		name.Format( "light_%d", id );
		if( gameEdit->FindEntity( name ) == NULL && gameEdit->MapGetEntityDict( name ) == NULL && FindCommit( name ) < 0 )
		{
			break;
		}
	}
	return name;
}

// D24: resolves once, at the light's first commit, where it lives in the in-memory map. An
// unnamed map light is matched by its spawn origin and given a name, which goes into 'dict' only:
// R6-1, SaveChanges makes it real (live spawnArgs, in-memory map, entityName) once the commit
// stands, so a failed write leaves no half-given name another light could be handed. Returns the
// in-memory index to copy into (-1: copy by name), or -2 when the light cannot be found.
int LightEditor::ResolveLocator( LightCommit& commit, idDict& dict )
{
	const idDict* spawnArgs = gameEdit->EntityGetSpawnArgs( lightEntity );

	commit.entityName = entityName;
	commit.isNew = lightIsNew;
	commit.writeName = false;
	commit.pending = false;
	commit.name = entityName;
	commit.classname = ( spawnArgs != NULL ) ? spawnArgs->GetString( "classname", "light" ) : "light";
	commit.onDiskOrigin.Zero();
	commit.indexHint = -1;

	if( lightIsNew )
	{
		// Ctrl+D put it into the in-memory map under its invented name (MapAddEntity)
		return ( gameEdit->MapGetEntityDict( entityName ) != NULL ) ? -1 : -2;
	}

	// a name Init invented is not the light's own and may belong to another map entity
	if( entityNameFromDict )
	{
		const idDict* mapDict = gameEdit->MapGetEntityDict( entityName );
		if( mapDict != NULL )
		{
			// no index accessor by name exists; indexHint is only a tie-breaker
			mapDict->GetVector( "origin", "", commit.onDiskOrigin );
			return -1;
		}
	}

	// unnamed on disk (or named only at runtime): the unique unnamed map light at the spawn origin
	const int index = gameEdit->MapFindEntityAtOrigin( spawnOrigin, commit.classname );
	if( index < 0 )
	{
		return -2;
	}

	// a runtime name is free in the map (the lookup above failed); otherwise invent one
	const idStr name = entityNameFromDict ? entityName : InventLightName();

	commit.entityName = name;
	commit.name = name;
	commit.writeName = true;
	commit.onDiskOrigin = spawnOrigin;
	commit.indexHint = index;

	dict.Set( "name", name );

	return index;
}

/*
D48 / D49: exactly two things write the .map. Enter in easy mode writes this one light at once
(flushNow, onlyThisLight). The panel's save (Ctrl+S, File > Save Map: flushNow alone) commits
the selected light and writes every pending panel Apply. Apply and Ctrl+D commit in memory only (the
original editor's behaviour), pending until that save. Returns false when nothing was committed.
*/
bool LightEditor::SaveChanges( bool flushNow, bool onlyThisLight )
{
	closeAsked = false;
	if( flushNow )
	{
		lastWarning.Clear();	// this save's are shown until the next one
	}

	// D30: a commit needs a light; a stale entityName would overwrite another light's entry
	if( lightEntity == NULL )
	{
		// the panel's save with nothing selected still writes what was applied
		if( flushNow && !onlyThisLight )
		{
			Flush( NULL );
		}
		return false;
	}

	idDict d;
	LightCommitDict( cur, gameEdit->EntityGetSpawnArgs( lightEntity ), d );		// TRACK J ( J-d editor, C4 )

	// only a light with its own name key can already be in the committed list
	int commitNum = entityNameFromDict ? FindCommit( entityName ) : -1;
	int mapIndex = -1;
	bool resolvedNow = false;
	if( commitNum < 0 )
	{
		LightCommit resolved;
		mapIndex = ResolveLocator( resolved, d );
		if( mapIndex < -1 )
		{
			// D24: never a silent no-op; original stays, nothing is pending
			lastWarning.Format( "light at ( %s ) not found in the map: not committed", cur.origin.ToString() );
			common->Warning( "LightEditor: %s", lastWarning.c_str() );

			// R6-4: the panel's save still writes the other pending Applies
			if( flushNow && !onlyThisLight )
			{
				const idStr failure = lastWarning;
				Flush( NULL );
				lastWarning = failure;
			}
			return false;
		}
		commitNum = committed.Append( resolved );
		resolvedNow = true;
	}

	if( committed[ commitNum ].writeName )
	{
		d.Set( "name", committed[ commitNum ].name );
	}

	if( flushNow )
	{
		// D48: stage this light and write it alone first; on any failure its entry goes back to what
		// it was (or away), so no later save writes it and the light is left as it was (R6-1: an
		// invented name is made real only below, once written)
		const idDict previousDict = committed[ commitNum ].dict;
		const bool previousPending = committed[ commitNum ].pending;
		committed[ commitNum ].dict = d;
		committed[ commitNum ].pending = true;

		const idStr stagedName = committed[ commitNum ].entityName;
		const bool written = ( Flush( stagedName ) == 0 );
		if( !written )
		{
			if( resolvedNow )
			{
				committed.RemoveIndex( commitNum );
			}
			else
			{
				committed[ commitNum ].dict = previousDict;
				committed[ commitNum ].pending = previousPending;
			}
		}

		if( !onlyThisLight )
		{
			// R6-4: the panel's save writes every other pending Apply whatever became of this light;
			// what this light's own write had to say stays the warning shown
			const idStr failure = lastWarning;
			Flush( NULL );
			if( !failure.IsEmpty() )
			{
				lastWarning = failure;
			}
		}

		if( !written )
		{
			return false;
		}
	}

	LightCommit& commit = committed[ commitNum ];

	// R6-1: the commit stands (written, or an in-memory Apply), so an invented name becomes real now
	// and only now: live spawnArgs, entityName and (by the copy below) the in-memory map
	if( resolvedNow && commit.writeName )
	{
		idDict nameArgs;
		nameArgs.Set( "name", commit.name );
		gameEdit->EntityChangeSpawnArgs( lightEntity, &nameArgs );
		entityName = commit.name;
		entityNameFromDict = true;
	}

	// U-1: into the in-memory map as before; by index only right after an origin resolution
	if( mapIndex >= 0 )
	{
		gameEdit->MapCopyDictToEntityByIndex( mapIndex, &d );
	}
	else
	{
		gameEdit->MapCopyDictToEntity( commit.name, &d );
	}

	original = cur;
	entityTouched = false;		// TRACK J ( J-d editor, C5 ): the commit is what Cancel goes back to, and the entity has it

	// Cancel now goes back to this commit: the light's emit keys once d is on it
	originalEmit.Clear();
	CopyPrefixKeys( *gameEdit->EntityGetSpawnArgs( lightEntity ), originalEmit, "emit" );
	ApplyPrefixKeys( originalEmit, d, "emit" );
	// TRACK J ( WP-J26 ): the commit wrote the light's shape as ToDict has it ( none on an emitter at 0 or 1 ); a switch to 2 still finds
	// the shape the light had as a texture light
	idDict committed = *gameEdit->EntityGetSpawnArgs( lightEntity );
	ApplyPrefixKeys( committed, d, "" );
	CopyFrustumKeys( committed, originalFrustum );
	if( !cur.emitter.enabled )
	{
		keptFrustum = originalFrustum;
	}

	if( flushNow )
	{
		// written above (D34 / U-5: the splice is the light editor's only .map writer)
		hintText.Format( "saved %s", entityName.c_str() );
		hintUntilFrame = idLib::frameNumber + 90;
		return true;
	}

	// an in-memory commit (Apply, Ctrl+D): pending until the panel's save
	commit.dict = d;
	commit.pending = true;
	lastWarning.Clear();
	return true;
}

// D48: panel Applies not yet saved
int LightEditor::PendingApplies() const
{
	int pending = 0;
	for( int i = 0; i < committed.Num(); i++ )
	{
		if( committed[ i ].pending )
		{
			pending++;
		}
	}
	return pending;
}

// D48: closing never writes; it says what it drops (one console line, no other engine or ImGui call)
void LightEditor::WarnUnsavedApplies() const
{
	const int pending = PendingApplies();
	if( pending > 0 )
	{
		common->Warning( "LightEditor: %d light(s) applied in the panel were never saved (Ctrl+S); the .map keeps them as they were", pending );
	}
}

// editLights asks this before it closes the editor ( its own command, the panel's X, the opening of another editor ): false the
// first time while Applies are unsaved, and the panel or the easy overlay says so. A close right after it drops them
bool LightEditor::ConfirmClose()
{
	const int pending = PendingApplies();
	if( pending == 0 || closeAsked )
	{
		return true;
	}
	closeAsked = true;
	lastWarning.Format( "%d light(s) applied but not saved: Ctrl+S ( in the panel ) writes them to the .map, closing again drops them", pending );
	common->Warning( "LightEditor: %s", lastWarning.c_str() );
	if( !easyMode )
	{
		// with no light selected the panel was hidden
		isShown = true;
		SetReleaseToolMouse( true );
	}
	return false;
}

void LightEditor::CancelChanges()
{
	// TRACK J ( J-d editor, C5 ): nothing was previewed, so there is nothing to take back. ToDict is not the dict the light
	// came with ( it drops legacy keys and writes defaults ), so a Cancel that always wrote changed a light nobody edited
	if( lightEntity != NULL && entityTouched )
	{
		idDict d;
		original.ToDict( &d );
		RestorePrefixKeys( originalEmit, *gameEdit->EntityGetSpawnArgs( lightEntity ), d, "emit" );
		// TRACK J ( WP-J26, Carbon's review 3 ): a converted light's kept frustum keys, which original's ToDict deletes on an emitter
		// at 0 or 1; the rotation is original's own
		for( int i = 0; i < ( int )( sizeof( LIGHT_FRUSTUM_KEYS ) / sizeof( LIGHT_FRUSTUM_KEYS[0] ) ); i++ )
		{
			const char* kept = originalFrustum.GetString( LIGHT_FRUSTUM_KEYS[i] );
			if( kept[0] != '\0' && d.GetString( LIGHT_FRUSTUM_KEYS[i] )[0] == '\0' )
			{
				d.Set( LIGHT_FRUSTUM_KEYS[i], kept );
			}
		}

		gameEdit->EntityChangeSpawnArgs( lightEntity, &d );
		gameEdit->EntityUpdateChangeableSpawnArgs( lightEntity, NULL );
	}
}

void LightEditor::DuplicateLight()
{
	if( lightEntity != NULL )
	{
		// store current light properties to game idMapFile (D48: an in-memory commit like Apply,
		// written by the panel's save)
		SaveChanges( false, false );

		// spawn the new light; it keeps the emit block a Texture tab left on the source (ToDict does not
		// write a kept block's values; DeleteEmptyKeys drops the keys ToDict clears)
		// TRACK J ( J-d editor, C3 ): the copy starts from the source's map entity, which the commit above has just brought
		// up to date, so it keeps the source's classname ( a light subclass ), its "origin" ( a light_origin copy spawned at
		// 0 0 0 ) and the keys the editor does not know ( model, skin, sounds, shaderParms ). Not from the live spawnArgs:
		// those hold every default of the entityDef. A source the map does not hold gets the editor's keys, as before
		const idDict* liveArgs = gameEdit->EntityGetSpawnArgs( lightEntity );
		const idDict* mapDict = entityNameFromDict ? gameEdit->MapGetEntityDict( entityName ) : NULL;
		idDict d;
		if( mapDict != NULL )
		{
			d = *mapDict;
		}
		else
		{
			d.Set( "classname", liveArgs->GetString( "classname", "light" ) );
			if( cur.hasLightOrigin )
			{
				d.Set( "origin", liveArgs->GetString( "origin", "0 0 0" ) );
			}
		}
		LightCommitDict( cur, liveArgs, d );		// V9: as a commit's dict, a kept emitter block's shape included
		d.DeleteEmptyKeys();

		// D24: the splice appends a new light only under a name no map entity carries; the source
		// light keeps its own name until the copy exists (Init takes the new one from 'd')
		const idStr newName = InventLightName();
		d.Set( "name", newName );

		idEntity* light = NULL;
		gameEdit->SpawnEntityDef( d, &light );

		if( light )
		{
			gameEdit->MapAddEntity( &d );
			gameEdit->ClearEntitySelection();
			gameEdit->AddSelectedEntity( light );

			// TRACK J ( J-d editor, C3 ): the copy is in the in-memory map from here on, so it is committed here as a new
			// light, pending as an Apply is. Before, only lightIsNew said so, and a Cancel or another pick lost it: the copy
			// stayed in the level and no save could write it ( "no matching block in the map file" )
			LightCommit added;
			added.entityName = newName;
			added.isNew = true;
			added.writeName = false;
			added.pending = true;
			added.name = newName;
			added.classname = d.GetString( "classname", "light" );
			added.onDiskOrigin.Zero();
			added.indexHint = -1;
			added.dict = d;
			committed.Append( added );
			lastWarning.Clear();		// TRACK J ( J-d editor, V9 ): a warning about the source ( "not found in the map" ) is not the copy's

			duplicateIsNew = true;
			Init( &d, light );
		}
	}
}

// ########### map splice (U-5, D34, plan 3.5) #############

namespace
{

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

} //anon. namespace

// FindEntityAtOrigin's tolerance, so the splice agrees with the in-memory match
static bool LightMapOriginNear( const idVec3& a, const idVec3& b )
{
	idBounds bo( a );
	bo.ExpandSelf( 0.125f );
	return bo.ContainsPoint( b );
}

/*
plan 3.5 step 2: records every top-level entity block. Accepts exactly: '{' '}' nesting; double-quoted
strings with no escape characters that never cross a line; '//' comments to the end of the line
(no C block comments, which TrenchBroom never writes); an entity's key and value on one line. A block with a
nested '{' (brushes, patches) or a key whose value is not on its line is recorded but marked, and
the splice refuses it. No primitive is parsed. Returns false on unbalanced braces or a broken
string. A file with no blocks scans fine and has nothing to locate.
*/
static bool LightMapScan( const idStr& text, idList<LightMapBlock>& blocks )
{
	const char* s = text.c_str();
	const int len = text.Length();

	// one record per entity; a large granularity keeps a big map from re-copying the list
	blocks.Clear();
	blocks.SetGranularity( 256 );

	LightMapBlock* block = NULL;
	int depth = 0;
	int keyStart = -1;
	int keyEnd = -1;
	idStr value;

	for( int i = 0; i < len; i++ )
	{
		const char c = s[ i ];

		if( c == '/' && i + 1 < len && s[ i + 1 ] == '/' )
		{
			while( i + 1 < len && s[ i + 1 ] != '\n' )
			{
				i++;
			}
			continue;
		}

		if( c == '\n' && depth == 1 && keyStart >= 0 )
		{
			// the engine would read this key's value from the next line (MapFile.cpp ReadTokenOnLine)
			block->broken = true;
			continue;
		}

		if( c == '"' )
		{
			int j = i + 1;
			while( j < len && s[ j ] != '"' && s[ j ] != '\n' )
			{
				j++;
			}
			if( j >= len || s[ j ] != '"' )
			{
				return false;
			}

			// only an entity's own key/value pairs matter, never a primitive's strings
			if( depth == 1 )
			{
				if( keyStart < 0 )
				{
					keyStart = i + 1;
					keyEnd = j;
				}
				else
				{
					// only the three keys the locator reads are copied
					const int keyLen = keyEnd - keyStart;
					if( keyLen == 9 && idStr::Icmpn( s + keyStart, "classname", 9 ) == 0 )
					{
						block->classname.CopyRange( s, i + 1, j );
					}
					else if( keyLen == 4 && idStr::Icmpn( s + keyStart, "name", 4 ) == 0 )
					{
						block->name.CopyRange( s, i + 1, j );
						block->hasName = ( j > i + 1 );
					}
					else if( keyLen == 6 && idStr::Icmpn( s + keyStart, "origin", 6 ) == 0 )
					{
						value.CopyRange( s, i + 1, j );
						block->origin.Zero();
						sscanf( value.c_str(), "%f %f %f", &block->origin.x, &block->origin.y, &block->origin.z );
					}
					keyStart = -1;
				}
			}
			i = j;
			continue;
		}

		if( c == '{' )
		{
			if( depth == 0 )
			{
				block = &blocks.Alloc();
				block->start = i;
				block->end = -1;
				block->ordinal = blocks.Num() - 1;
				block->commit = -1;
				block->nested = false;
				block->broken = false;
				block->hasName = false;
				block->classname.Empty();
				block->name.Empty();
				block->origin.Zero();
			}
			else
			{
				block->nested = true;
			}
			keyStart = -1;
			depth++;
			continue;
		}

		if( c == '}' )
		{
			if( depth == 0 )
			{
				return false;
			}
			if( depth == 1 && keyStart >= 0 )
			{
				// a key with no value before the closing brace
				block->broken = true;
			}
			depth--;
			if( depth == 0 )
			{
				block->end = i + 1;
			}
			keyStart = -1;
		}
	}

	return ( depth == 0 );
}

/*
plan 3.5 step 3: the block a committed light lives in; -1 = append it (a new light), -2 = skip (warned).
Never splices by an invented name alone and never appends an existing light.
*/
static int LightMapLocate( const idList<LightMapBlock>& blocks, const LightCommit& commit )
{
	int named = -1;
	int namedCount = 0;
	for( int b = 0; b < blocks.Num(); b++ )
	{
		if( blocks[ b ].hasName && blocks[ b ].name.Icmp( commit.name ) == 0 )
		{
			named = b;
			namedCount++;
		}
	}

	if( namedCount > 1 )
	{
		common->Warning( "LightEditor: '%s' names %d blocks in the map file; not written", commit.name.c_str(), namedCount );
		return -2;
	}

	if( namedCount == 1 )
	{
		const LightMapBlock& block = blocks[ named ];
		if( commit.isNew )
		{
			// the name was invented in this session, so the block is someone else's
			common->Warning( "LightEditor: the map file already has an entity named '%s'; the new light is not written", commit.name.c_str() );
			return -2;
		}
		if( block.classname.Icmp( commit.classname ) != 0 || !LightMapOriginNear( commit.onDiskOrigin, block.origin ) )
		{
			// TrenchBroom moved or replaced it since the map was loaded
			common->Warning( "LightEditor: '%s' was changed in the map file since it was loaded; not written", commit.name.c_str() );
			return -2;
		}
		return named;
	}

	if( commit.isNew )
	{
		return -1;
	}

	// an existing light whose name is in no block: the unique unnamed block of its class at its
	// on-disk origin; the in-memory index only breaks a tie
	int found = -1;
	int hinted = -1;
	int count = 0;
	for( int b = 0; b < blocks.Num(); b++ )
	{
		const LightMapBlock& block = blocks[ b ];
		if( !block.hasName && block.classname.Icmp( commit.classname ) == 0 && LightMapOriginNear( commit.onDiskOrigin, block.origin ) )
		{
			found = b;
			count++;
			if( block.ordinal == commit.indexHint )
			{
				hinted = b;
			}
		}
	}

	if( count == 1 )
	{
		return found;
	}
	if( count > 1 && hinted >= 0 )
	{
		return hinted;
	}

	common->Warning( "LightEditor: '%s' at ( %s ): %s in the map file; not written", commit.name.c_str(), commit.onDiskOrigin.ToString(),
					 ( count == 0 ) ? "no matching block" : "several matching blocks" );
	return -2;
}

/*
plan 3.5 step 4: appends 'block' rewritten with 'dict' to 'out'. A value is replaced in place only when
its string differs, a "" value removes its line, a key the block lacks goes in before the closing
'}'; every other line, comment and the order are kept.
*/
static void LightMapRewriteBlock( const idStr& text, const LightMapBlock& block, const idDict& dict, const char* eol, idStr& key, idList<bool>& found, idStr& out )
{
	const char* s = text.c_str();
	const int closing = block.end - 1;
	int copyFrom = block.start;
	int lineStart = block.start + 1;
	int keyStart = -1;
	int keyEnd = -1;

	// 'key' and 'found' are the caller's scratch, reused for every block of one splice
	found.SetNum( dict.GetNumKeyVals() );
	for( int k = 0; k < found.Num(); k++ )
	{
		found[ k ] = false;
	}

	for( int i = block.start + 1; i < closing; i++ )
	{
		const char c = s[ i ];

		if( c == '\n' )
		{
			lineStart = i + 1;
			continue;
		}

		if( c == '/' && s[ i + 1 ] == '/' )
		{
			while( i + 1 < closing && s[ i + 1 ] != '\n' )
			{
				i++;
			}
			continue;
		}

		if( c != '"' )
		{
			continue;
		}

		// LightMapScan has validated every string
		int j = i + 1;
		while( s[ j ] != '"' )
		{
			j++;
		}

		if( keyStart < 0 )
		{
			keyStart = i + 1;
			keyEnd = j;
			i = j;
			continue;
		}

		const int pairStart = keyStart - 1;
		const int pairEnd = j + 1;
		const int valueStart = i + 1;
		const int valueEnd = j;
		key.CopyRange( s, keyStart, keyEnd );
		keyStart = -1;
		i = j;

		const int k = dict.FindKeyIndex( key );
		if( k < 0 )
		{
			continue;
		}
		found[ k ] = true;

		const idStr& newValue = dict.GetKeyVal( k )->GetValue();
		if( newValue.IsEmpty() )
		{
			// the whole line goes when it holds nothing but this pair
			int lineEnd = pairEnd;
			while( lineEnd < closing && ( s[ lineEnd ] == ' ' || s[ lineEnd ] == '\t' || s[ lineEnd ] == '\r' ) )
			{
				lineEnd++;
			}
			bool onlyPair = ( lineEnd < closing && s[ lineEnd ] == '\n' );
			for( int p = lineStart; p < pairStart && onlyPair; p++ )
			{
				onlyPair = ( s[ p ] == ' ' || s[ p ] == '\t' );
			}

			if( onlyPair )
			{
				out.Append( s + copyFrom, lineStart - copyFrom );
				copyFrom = lineEnd + 1;
				i = lineEnd;
				lineStart = lineEnd + 1;
			}
			else
			{
				out.Append( s + copyFrom, pairStart - copyFrom );
				copyFrom = pairEnd;
			}
		}
		else if( newValue.Length() != valueEnd - valueStart || idStr::Cmpn( s + valueStart, newValue.c_str(), valueEnd - valueStart ) != 0 )
		{
			out.Append( s + copyFrom, valueStart - copyFrom );
			out.Append( newValue );
			copyFrom = valueEnd;
		}
	}

	// missing keys go on lines of their own right before the closing brace
	int insertAt = closing;
	while( insertAt > copyFrom && ( s[ insertAt - 1 ] == ' ' || s[ insertAt - 1 ] == '\t' ) )
	{
		insertAt--;
	}
	const bool closingOwnsLine = ( s[ insertAt - 1 ] == '\n' );
	if( !closingOwnsLine )
	{
		insertAt = closing;
	}

	out.Append( s + copyFrom, insertAt - copyFrom );

	bool first = true;
	for( int k = 0; k < dict.GetNumKeyVals(); k++ )
	{
		const idKeyValue* kv = dict.GetKeyVal( k );
		if( found[ k ] || kv->GetValue().IsEmpty() )
		{
			continue;
		}
		if( first && !closingOwnsLine )
		{
			out += eol;
		}
		first = false;

		out += "\"";
		out += kv->GetKey();
		out += "\" \"";
		out += kv->GetValue();
		out += "\"";
		out += eol;
	}

	out.Append( s + insertAt, block.end - insertAt );
}

// plan 3.5 step 3c: a light created in this session, as a new block
static void LightMapAppendBlock( const LightCommit& commit, const char* eol, idStr& out )
{
	out += "{";
	out += eol;
	out += "\"classname\" \"";
	out += commit.classname;
	out += "\"";
	out += eol;
	if( !commit.name.IsEmpty() )
	{
		out += "\"name\" \"";
		out += commit.name;
		out += "\"";
		out += eol;
	}

	for( int k = 0; k < commit.dict.GetNumKeyVals(); k++ )
	{
		const idKeyValue* kv = commit.dict.GetKeyVal( k );
		if( kv->GetValue().IsEmpty() || kv->GetKey().Icmp( "classname" ) == 0 || kv->GetKey().Icmp( "name" ) == 0 )
		{
			continue;
		}
		out += "\"";
		out += kv->GetKey();
		out += "\" \"";
		out += kv->GetValue();
		out += "\"";
		out += eol;
	}

	out += "}";
	out += eol;
}

// the "origin" a spliced block ends up with
static idVec3 LightMapWrittenOrigin( const idDict& dict, const idVec3& blockOrigin )
{
	if( dict.FindKey( "origin" ) == NULL )
	{
		return blockOrigin;
	}
	// a "" value deleted the key, which the engine then reads as ( 0, 0, 0 )
	return dict.GetVector( "origin", "0 0 0" );
}

// LevelChangedOnDisk for the map alone
static bool LevelSourceChanged()
{
	const ID_TIME_T now = fileSystem->GetTimestamp( loadedLevel.source );
	if( now == loadedLevel.sourceTime )
	{
		return false;
	}
#if defined( USE_SOUND_MIXER )
	// the sound editor's Save Map writes what it has put into the level in memory too ( idGameEdit::MapCommitSpeaker )
	static ID_TIME_T readTime = FILE_NOT_FOUND_TIMESTAMP;	// the last changed file's, which is not read again
	char* buffer = NULL;
	if( now != readTime && fileSystem->ReadFile( loadedLevel.source, ( void** )&buffer ) >= 0 && buffer != NULL )
	{
		readTime = now;
		const bool ours = SoundEditor::Instance().WroteMapText( buffer );
		fileSystem->FreeFile( buffer );
		if( ours )
		{
			loadedLevel.sourceTime = now;
			return false;
		}
	}
#endif
	return true;
}

bool LevelChangedOnDisk( idStr& file )
{
	if( loadedLevel.source.IsEmpty() )
	{
		return false;
	}
	file = loadedLevel.name + "_extra_ents.map";
	if( fileSystem->GetTimestamp( file ) != loadedLevel.patchTime )
	{
		return true;
	}
	file = loadedLevel.name + "_relight.map";
	if( fileSystem->GetTimestamp( file ) != loadedLevel.relightTime )
	{
		return true;
	}
	file = loadedLevel.source;
	return LevelSourceChanged();
}

// to a temporary file that takes the map's name only once every byte is in it (RenameFile replaces an existing target:
// MoveFileEx with MOVEFILE_REPLACE_EXISTING, rename() elsewhere), so a short write never leaves a cut .map
static bool WriteMapText( const char* qpath, const idStr& out )
{
	idStrStatic< MAX_OSPATH > tmpPath = qpath;
	tmpPath += ".tmp";

	// EA-8: flushed to disk before the rename (idFile::Flush returns nothing, so only the write
	// count can fail the step)
	bool written = false;
	idFile* dst = fileSystem->OpenFileWrite( tmpPath, "fs_basepath" );
	if( dst != NULL )
	{
		written = ( dst->Write( out.c_str(), out.Length() ) == out.Length() );
		dst->Flush();
		fileSystem->CloseFile( dst );
	}
	if( !written || !fileSystem->RenameFile( tmpPath, qpath, "fs_basepath" ) )
	{
		fileSystem->RemoveFile( tmpPath );
		return false;
	}
	return true;
}

// how many of the lights a save writes the patch beside the map holds too
static int LightsInPatch( const char* patchText, const idList<LightCommit>& commits, const char* onlyEntity )
{
	idList<LightMapBlock> blocks;
	if( !LightMapScan( patchText, blocks ) )
	{
		return 0;
	}
	int held = 0;
	for( int i = 0; i < commits.Num(); i++ )
	{
		if( !commits[ i ].pending || ( onlyEntity != NULL && commits[ i ].entityName.Icmp( onlyEntity ) != 0 ) )
		{
			continue;
		}
		for( int b = 0; b < blocks.Num(); b++ )
		{
			if( blocks[ b ].hasName && blocks[ b ].name.Icmp( commits[ i ].name ) == 0 )
			{
				held++;
				break;
			}
		}
	}
	return held;
}

/*
plan 3.5 steps 2-4 on map text already in memory (no file access, so le_selfTest can run it). Fills
'out' with the new text and 'results' with what happened to each commit. With 'onlyEntity' set
only that committed light is considered (D49: Enter in easy mode writes one light). Returns the number
of lights spliced, or -1 when the text cannot be scanned (then 'out' is undefined).
*/
static int LightMapSplice( const idStr& text, const idList<LightCommit>& commits, idStr& out, idList<LightSpliceResult>& results, const char* onlyEntity = NULL )
{
	results.SetNum( commits.Num() );
	for( int i = 0; i < results.Num(); i++ )
	{
		results[ i ].spliced = false;
		results[ i ].origin.Zero();
	}

	idList<LightMapBlock> blocks;
	if( !LightMapScan( text, blocks ) )
	{
		common->Warning( "LightEditor: the map file has unbalanced braces or a broken string; nothing written" );
		return -1;
	}

	if( blocks.Num() == 0 )
	{
		// nothing to locate, and a new light must not become the whole file
		for( int i = 0; i < commits.Num(); i++ )
		{
			if( commits[ i ].pending && ( onlyEntity == NULL || commits[ i ].entityName.Icmp( onlyEntity ) == 0 ) )
			{
				common->Warning( "LightEditor: the map file has no entities; '%s' not written", commits[ i ].name.c_str() );
			}
		}
		out = text;
		return 0;
	}

	const char* eol = ( text.Find( "\r\n" ) >= 0 ) ? "\r\n" : "\n";

	// step 3: one block per light, each block taken once
	idList<int> appended;
	for( int i = 0; i < commits.Num(); i++ )
	{
		const LightCommit& commit = commits[ i ];
		if( !commit.pending || ( onlyEntity != NULL && commit.entityName.Icmp( onlyEntity ) != 0 ) )
		{
			continue;
		}

		const int b = LightMapLocate( blocks, commit );
		if( b == -1 )
		{
			appended.Append( i );
			continue;
		}
		if( b < 0 )
		{
			continue;
		}
		if( blocks[ b ].nested )
		{
			common->Warning( "LightEditor: '%s' is a brush entity in the map file; not written", commit.name.c_str() );
			continue;
		}
		if( blocks[ b ].broken )
		{
			common->Warning( "LightEditor: '%s': its block has a key without a value on its line; not written", commit.name.c_str() );
			continue;
		}
		if( blocks[ b ].commit != -1 )
		{
			common->Warning( "LightEditor: '%s' and '%s' resolve to the same block; '%s' not written", commits[ blocks[ b ].commit ].name.c_str(), commit.name.c_str(), commit.name.c_str() );
			continue;
		}
		blocks[ b ].commit = i;
	}

	// step 4: everything outside the touched blocks is copied byte for byte; the output is
	// reserved once (the input plus the spliced keys)
	out.Fill( ' ', text.Length() + 4096 );
	out.Empty();

	idStr key;
	idList<bool> found;
	int copyFrom = 0;
	int spliced = 0;
	for( int b = 0; b < blocks.Num(); b++ )
	{
		const int i = blocks[ b ].commit;
		if( i < 0 )
		{
			continue;
		}

		out.Append( text.c_str() + copyFrom, blocks[ b ].start - copyFrom );
		LightMapRewriteBlock( text, blocks[ b ], commits[ i ].dict, eol, key, found, out );
		copyFrom = blocks[ b ].end;

		results[ i ].spliced = true;
		results[ i ].origin = LightMapWrittenOrigin( commits[ i ].dict, blocks[ b ].origin );
		spliced++;
	}
	out.Append( text.c_str() + copyFrom, text.Length() - copyFrom );

	for( int a = 0; a < appended.Num(); a++ )
	{
		const int i = appended[ a ];
		if( out.Length() > 0 && out[ out.Length() - 1 ] != '\n' )
		{
			out += eol;
		}
		LightMapAppendBlock( commits[ i ], eol, out );

		results[ i ].spliced = true;
		results[ i ].origin = LightMapWrittenOrigin( commits[ i ].dict, vec3_zero );
		spliced++;
	}

	return spliced;
}

bool SaveMapEdits( const idMapFile& edited, const char* target )
{
	idStr sourcePath = edited.GetSourceName();
	idStr targetPath = target;
	targetPath.SetFileExtension( "map" );
	if( !sourcePath.CheckExtension( ".map" ) )
	{
		common->Warning( "%s is not written: the level was read from %s, and only a .map can be edited", targetPath.c_str(), sourcePath.c_str() );
		return false;
	}

	idStr text;
	char* buffer = NULL;
	if( fileSystem->ReadFile( sourcePath, ( void** )&buffer ) >= 0 && buffer != NULL )
	{
		text = buffer;
		fileSystem->FreeFile( buffer );
	}
	// a new map has no _extra_ents.map beside it, so what that patch brought into the level is written into it
	const bool copy = ( idStr::Icmp( target, edited.GetName() ) != 0 );
	idMapFile before;
	before.SetRelightMode( 0 );
	idList<LightMapBlock> blocks;
	if( text.IsEmpty() || !before.Parse( edited.GetName(), false, false, copy ) || !LightMapScan( text, blocks ) || blocks.Num() == 0 )
	{
		common->Warning( "%s is not written: %s could not be read again", targetPath.c_str(), sourcePath.c_str() );
		return false;
	}

	// what changed, by block: the keys to set ( "" deletes one ), or the whole block
	idList<idDict> changes;
	idList<int> removed;
	int skipped = 0;
	int unnamed = 0;
	for( int e = 1; e < before.GetNumEntities(); e++ )
	{
		const idDict& was = before.GetEntity( e )->epairs;
		const char* name = was.GetString( "name" );
		if( name[ 0 ] == '\0' )
		{
			unnamed++;
			continue;	// the commands find an entity by its name
		}
		const idMapEntity* ent = edited.FindEntity( name );
		idDict change;
		if( ent != NULL )
		{
			for( int k = 0; k < ent->epairs.GetNumKeyVals(); k++ )
			{
				const idKeyValue* kv = ent->epairs.GetKeyVal( k );
				const idKeyValue* old = was.FindKey( kv->GetKey() );
				if( old == NULL || old->GetValue().Cmp( kv->GetValue() ) != 0 )
				{
					change.Set( kv->GetKey(), kv->GetValue() );
				}
			}
			for( int k = 0; k < was.GetNumKeyVals(); k++ )
			{
				if( ent->epairs.FindKey( was.GetKeyVal( k )->GetKey() ) == NULL )
				{
					change.Set( was.GetKeyVal( k )->GetKey(), "" );
				}
			}
			if( change.GetNumKeyVals() == 0 )
			{
				continue;
			}
		}

		int found = -1;
		int count = 0;
		for( int b = 0; b < blocks.Num(); b++ )
		{
			if( blocks[ b ].hasName && blocks[ b ].name.Icmp( name ) == 0 )
			{
				found = b;
				count++;
			}
		}
		if( count != 1 || blocks[ found ].nested || blocks[ found ].broken || blocks[ found ].commit != -1 )
		{
			common->Warning( "'%s' is not written: %s", name, ( count == 0 ) ? va( "it is in a patch, not in %s", sourcePath.c_str() ) : ( count > 1 ) ? "several entities have its name" : blocks[ found ].nested ? "it has brushes" : "its block cannot be read" );
			skipped++;
			continue;
		}
		blocks[ found ].commit = changes.Append( change );
		removed.Append( ( ent == NULL ) ? 1 : 0 );
	}

	const char* eol = ( text.Find( "\r\n" ) >= 0 ) ? "\r\n" : "\n";
	idStr out;
	out.Fill( ' ', text.Length() + 4096 );
	out.Empty();
	idStr key;
	idList<bool> foundKeys;
	int copyFrom = 0;
	for( int b = 0; b < blocks.Num(); b++ )
	{
		const int c = blocks[ b ].commit;
		if( c < 0 )
		{
			continue;
		}
		out.Append( text.c_str() + copyFrom, blocks[ b ].start - copyFrom );
		if( !removed[ c ] )
		{
			LightMapRewriteBlock( text, blocks[ b ], changes[ c ], eol, key, foundKeys, out );
		}
		copyFrom = blocks[ b ].end;
	}
	out.Append( text.c_str() + copyFrom, text.Length() - copyFrom );

	int added = 0;
	for( int e = 1; e < edited.GetNumEntities(); e++ )
	{
		const idDict& args = edited.GetEntity( e )->epairs;
		const char* name = args.GetString( "name" );
		// a patch's entities follow the map's own, so the unnamed ones past the map's number came from it
		if( name[ 0 ] == '\0' ? unnamed-- > 0 : before.FindEntity( name ) != NULL )
		{
			continue;
		}
		if( out.Length() > 0 && out[ out.Length() - 1 ] != '\n' )
		{
			out += eol;
		}
		LightCommit commit;
		commit.classname = args.GetString( "classname" );
		commit.name = name;
		commit.dict = args;
		LightMapAppendBlock( commit, eol, out );
		added++;
	}

	if( !WriteMapText( targetPath, out ) )
	{
		common->Warning( "could not write %s: the file before was left as it was", targetPath.c_str() );
		return false;
	}
	if( loadedLevel.name.Icmp( target ) == 0 )
	{
		loadedLevel.edited = true;
		loadedLevel.sourceTime = fileSystem->GetTimestamp( targetPath );
	}
	common->Printf( "wrote %s: %d entities changed, %d added%s\n", targetPath.c_str(), changes.Num(), added, skipped > 0 ? va( ", %d not written ( see above )", skipped ) : "" );
	return true;
}

/*
plan 3.5 flush: splices every pending commit into the .map file the game loaded, read fresh from the
fs_basepath copy idMapFile::Write would replace. Never goes through idMapFile::Write (U-5).
With 'onlyEntity' set only that committed light is written (D49: Enter in easy mode); NULL writes
every pending one (the panel's save). Returns how many of those pending lights it did not write (a
refused or unwritable file counts all of them, a skipped block one); 0 when everything was written
or nothing was pending. D48: only SaveChanges( true, ... ) calls it.
*/
int LightEditor::Flush( const char* onlyEntity )
{
	int pending = 0;
	for( int i = 0; i < committed.Num(); i++ )
	{
		if( committed[ i ].pending && ( onlyEntity == NULL || committed[ i ].entityName.Icmp( onlyEntity ) == 0 ) )
		{
			pending++;
		}
	}
	if( pending == 0 )
	{
		return 0;
	}

	// step 1
	idStrStatic< MAX_OSPATH > qpath = gameEdit->MapGetFileName();
	if( qpath.IsEmpty() )
	{
		lastWarning = "no map is loaded: the .map was not written";
		common->Warning( "LightEditor: %s", lastWarning.c_str() );
		return pending;
	}

	if( gameEdit->MapIsGLTF() )
	{
		lastWarning.Format( "%s is a glTF map: the light editor writes only .map files", qpath.c_str() );
		common->Warning( "LightEditor: %s", lastWarning.c_str() );
		return pending;
	}

	// idMapFile::Parse loads a .json beside the .map instead of it, so the .map is not the level
	idStrStatic< MAX_OSPATH > jsonPath = qpath;
	jsonPath.SetFileExtension( "json" );
	if( fileSystem->ReadFile( jsonPath, NULL ) >= 0 )
	{
		lastWarning.Format( "%s exists and is loaded instead of the .map: the .map was not written", jsonPath.c_str() );
		common->Warning( "LightEditor: %s", lastWarning.c_str() );
		return pending;
	}

	qpath.SetFileExtension( "map" );

	// EA-3 / EB-4: write only the file the level was read from. The search path tries fs_savepath
	// before fs_basepath (and .resources first under fs_resourceLoadPriority 1), so a shadowing copy
	// would take the edits away from the file the engine loads
	idStrStatic< MAX_OSPATH > basePath = fileSystem->RelativePathToOSPath( qpath, "fs_basepath" );
	idStrStatic< MAX_OSPATH > loadedPath;
	idFile* loaded = fileSystem->OpenFileRead( qpath );
	if( loaded != NULL )
	{
		loadedPath = loaded->GetFullPath();
		fileSystem->CloseFile( loaded );
	}
	basePath.BackSlashesToSlashes();
	loadedPath.BackSlashesToSlashes();
	if( loadedPath.Icmp( basePath ) != 0 )
	{
		lastWarning.Format( "the level is loaded from '%s', not from '%s': the .map was not written", loadedPath.c_str(), basePath.c_str() );
		common->Warning( "LightEditor: %s", lastWarning.c_str() );
		return pending;
	}

	// a <map>_extra_ents.map overrides keys again at load; written all the same, and the panel keeps saying so
	idStr overridden;
	idStrStatic< MAX_OSPATH > extraPath = gameEdit->MapGetFileName();
	extraPath += "_extra_ents.map";
	char* extraText = NULL;
	if( fileSystem->ReadFile( extraPath, ( void** )&extraText ) >= 0 && extraText != NULL )
	{
		const int held = LightsInPatch( extraText, committed, onlyEntity );
		if( held > 0 )
		{
			overridden.Format( "saved, but %s holds %d of these lights too, and the keys it sets win at every load: edit them there", extraPath.c_str(), held );
		}
		fileSystem->FreeFile( extraText );
	}
	// TRACK J ( WP-J22 ): so does a relight patch while g_relight is 1
	idStrStatic< MAX_OSPATH > relightPath = gameEdit->MapGetFileName();
	relightPath += "_relight.map";
	char* relightText = NULL;
	if( fileSystem->ReadFile( relightPath, ( void** )&relightText ) >= 0 && relightText != NULL )
	{
		// a patch that keeps each light's source leaves one edited since as the map has it ( idMapFile::MergePatch )
		const int held = ( strstr( relightText, RELIGHT_SOURCE_KEY ) == NULL ) ? LightsInPatch( relightText, committed, onlyEntity ) : 0;
		if( held > 0 )
		{
			overridden += va( "%s%s holds %d of these lights too, and at g_relight 1 the keys it sets win at every load: run relightMap %s", overridden.IsEmpty() ? "saved, but " : "; ", relightPath.c_str(), held, gameEdit->MapGetFileName() );
		}
		fileSystem->FreeFile( relightText );
	}
	// TRACK J end

	idFile* src = fileSystem->OpenExplicitFileRead( fileSystem->RelativePathToOSPath( qpath, "fs_basepath" ) );
	if( src == NULL )
	{
		lastWarning.Format( "%s not found under fs_basepath: the .map was not written", qpath.c_str() );
		common->Warning( "LightEditor: %s", lastWarning.c_str() );
		return pending;
	}

	idStr text;
	const int length = src->Length();
	text.Fill( ' ', length );
	const int read = ( length > 0 ) ? src->Read( &text[ 0 ], length ) : 0;
	fileSystem->CloseFile( src );
	if( read != length )
	{
		lastWarning.Format( "could not read %s: the .map was not written", qpath.c_str() );
		common->Warning( "LightEditor: %s", lastWarning.c_str() );
		return pending;
	}

	// the splice touches only the lights' own blocks in the file as it is now, but a light edited there too would lose that
	// edit. So the first save after the file changed is refused ( both its writes: the selected light's, then the others' )
	static ID_TIME_T refusedTime = FILE_NOT_FOUND_TIMESTAMP;
	static int refusedFrame = 0;
	static ID_TIME_T splicedTime = FILE_NOT_FOUND_TIMESTAMP;	// the changed file's, once the lights were written into it
	const bool changed = LevelSourceChanged();
	if( changed )
	{
		const ID_TIME_T now = fileSystem->GetTimestamp( qpath );
		if( now != splicedTime && ( now != refusedTime || refusedFrame == idLib::frameNumber ) )
		{
			refusedTime = now;
			refusedFrame = idLib::frameNumber;
			lastWarning.Format( "%s changed on disk since the level was loaded: nothing was written. Load the map again to see the change, or save once more: that writes only your lights' keys into the new file", qpath.c_str() );
			common->Warning( "LightEditor: %s", lastWarning.c_str() );
			return pending;
		}
	}

	// steps 2-4
	idStr out;
	idList<LightSpliceResult> results;
	const int spliced = LightMapSplice( text, committed, out, results, onlyEntity );
	if( spliced < 0 )
	{
		lastWarning.Format( "%s could not be scanned: the .map was not written", qpath.c_str() );
		return pending;
	}

	// step 5: an unchanged file is not touched; on failure every light stays pending, so the caller can retry or roll its
	// entry back
	if( out.Length() != text.Length() || memcmp( out.c_str(), text.c_str(), out.Length() ) != 0 )
	{
		if( !WriteMapText( qpath, out ) )
		{
			lastWarning.Format( "could not write %s: the .map was left as it was", qpath.c_str() );
			common->Warning( "LightEditor: %s", lastWarning.c_str() );
			return pending;
		}
		loadedLevel.edited = true;
		// the level in memory still lacks what the other program changed: only the next save of the lights may go on
		( changed ? splicedTime : loadedLevel.sourceTime ) = fileSystem->GetTimestamp( qpath );
	}

	// step 6: a light that is now in the file is located there by name and origin from now on; a skipped one stays pending
	int skipped = 0;
	for( int i = 0; i < committed.Num(); i++ )
	{
		LightCommit& commit = committed[ i ];
		if( !commit.pending || ( onlyEntity != NULL && commit.entityName.Icmp( onlyEntity ) != 0 ) )
		{
			continue;
		}
		if( results[ i ].spliced )
		{
			commit.isNew = false;
			commit.onDiskOrigin = results[ i ].origin;
			commit.pending = false;
		}
		else
		{
			skipped++;
		}
	}

	common->Printf( "LightEditor: %d light(s) written to %s\n", spliced, qpath.c_str() );
	if( skipped > 0 )
	{
		lastWarning.Format( "%d light(s) not written to %s, see the console", skipped, qpath.c_str() );
	}
	else if( !overridden.IsEmpty() )
	{
		lastWarning = overridden;
		common->Warning( "LightEditor: %s", lastWarning.c_str() );
	}

	return skipped;
}

// a kinda ugly hack to get a float* (as used by imgui) from idVec3
static float* vecToArr( idVec3& v )
{
	return &v.x;
}

// V-B20: the player's camera matrices for the gizmo and the reticle. The view must be cleared
// (the renderer's own way) and needs a viewport, which the projection divides by.
bool LightEditor::SetupToolView( viewDef_t& vd ) const
{
	memset( &vd, 0, sizeof( vd ) );

	// PlayerGetRenderView dereferences the local player unchecked
	if( !gameEdit->PlayerIsValid() || !gameEdit->PlayerGetRenderView( vd.renderView ) )
	{
		return false;
	}

	vd.viewport.x1 = 0;
	vd.viewport.y1 = 0;
	vd.viewport.x2 = renderSystem->GetWidth() - 1;
	vd.viewport.y2 = renderSystem->GetHeight() - 1;

	// absolute ( a zero origin ): the gizmo and the reticle pair this view with absolute points
	R_SetupViewMatrix( &vd, idVec3d() );
	R_SetupProjectionMatrix( &vd, false );

	return true;
}


void LightEditor::Draw()
{
	// S1: easy mode replaces the panel with the overlay and the reticle, which stay off the Esc menu
	// (ImGui still renders under the shell, while RunFrame does not run)
	if( EasyModeActive() )
	{
		if( game == NULL || !game->Shell_IsActive() )
		{
			DrawEasyOverlay();
		}
		return;
	}

	if( editorOpen )
	{
		// plan 3.6: advanced mode keeps one line of easy-mode state, naming the remembered state
		const char* remembered = "no light";
		if( lightEntity != NULL )
		{
			if( easyState == EASY_CHECKPOINT )
			{
				remembered = "CHECKPOINT paused: advanced";
			}
			else
			{
				// D46: a point light holds instead of following the aim
				remembered = ( cur.lightType == LIGHT_POINT ) ? "HOLD paused: advanced" : "AUTO paused: advanced";
			}
		}
		ImGui::SetNextWindowPos( ImVec2( 10.0f, ImGui::GetIO().DisplaySize.y - 10.0f ), ImGuiCond_Always, ImVec2( 0.0f, 1.0f ) );
		ImGui::Begin( "##lightEditorState", NULL, ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings );
		ImGui::Text( "%s%s", remembered, le_showLegend.GetBool() ? "" : "  H: legend" );
		// TRACK J ( J-d editor, rough edges ): what a close would drop, in advanced mode too
		const int unsaved = PendingApplies();
		if( unsaved > 0 )
		{
			ImGui::Text( "%d applied in the panel, not saved to the .map ( Ctrl+S )", unsaved );
		}
		ImGui::End();
	}

	bool changes = false;
	bool showTool = isShown;
	bool isOpen = true;		// TRACK J ( J-d editor, C9 ): was read uninitialised by Begin, and never looked at after it

	// TRACK J ( J-d editor, C8 and C10 ): the light before this frame's edits, for PanelGuardEdits
	const LightInfo frameStart = cur;
	// TRACK J ( J-d editor, C9 ): no walking while a field is typed in ( WantsViewLock )
	panelWantsText = ImGui::GetIO().WantTextInput;

	// TRACK J ( J-d editor, the layout ): the sections scroll between a header and a footer that stay, so the window needs a
	// height of its own the first time ( a size the user gave it is kept )
	ImGui::SetNextWindowSize( ImVec2( 440.0f, 780.0f ), ImGuiCond_FirstUseEver );
	if( ImGui::Begin( title, &isOpen ) )
	{
		// RB: handle arrow key inputs like in TrenchBroom
		ImGuiIO& io = ImGui::GetIO();

		// TRACK J ( J-d editor, C9 ): the panel's keys act on the light only when no field is being typed in and no
		// popup ( a combo's list, the colour picker ) is open: an arrow that moved the caret also moved the light
		panelPopupOpen = ImGui::IsPopupOpen( "", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel );
		const bool lightKeys = lightEntity != NULL && !io.WantTextInput && !panelPopupOpen;

		// Esc cancels as the Cancel button does. V8: the press comes through KeyEvent ( idCommonLocal::ProcessEvent sends
		// Escape there while the panel has a light and the cursor; before, the pause menu took every Escape )
		if( escapePressed && lightKeys )
		{
			Deselect( false );
			showTool = false;
		}
		escapePressed = false;

		// TODO use view direction like just global values
		if( io.KeyCtrl )
		{
			if( io.KeysDown[K_S] && shortcutSaveMapEnabled )
			{
				SaveChanges( true, false );
				shortcutSaveMapEnabled = false;
			}
			else if( io.KeysDown[K_D] && shortcutDuplicateLightEnabled )
			{
				DuplicateLight();
				shortcutDuplicateLightEnabled = false;
			}
		}
		else if( !lightKeys )
		{
			// TRACK J ( J-d editor, C9 ): a field is being typed in, a popup is open or no light is selected
		}
		else if( io.KeyAlt )
		{
			if( io.KeysDown[K_R] )
			{
				// reset rotation like in Blender
				cur.angles.Zero();
				changes = true;
			}
			else if( io.KeysDown[K_UPARROW] )
			{
				cur.origin.z += 1;
				changes = true;
			}
			else if( io.KeysDown[K_DOWNARROW] )
			{
				cur.origin.z -= 1;
				changes = true;
			}
		}
		else if( io.KeysDown[K_RIGHTARROW] )
		{
			cur.origin.x += 1;
			changes = true;
		}
		else if( io.KeysDown[K_LEFTARROW] )
		{
			cur.origin.x -= 1;
			changes = true;
		}
		else if( io.KeysDown[K_UPARROW] )
		{
			cur.origin.y += 1;
			changes = true;
		}
		else if( io.KeysDown[K_DOWNARROW] )
		{
			cur.origin.y -= 1;
			changes = true;
		}

		// reenable commands if keys were released
		if( ( !io.KeyCtrl || !io.KeysDown[K_S] ) && !shortcutSaveMapEnabled )
		{
			shortcutSaveMapEnabled = true;
		}

		if( ( !io.KeyCtrl || !io.KeysDown[K_D] ) && !shortcutDuplicateLightEnabled )
		{
			shortcutDuplicateLightEnabled = true;
		}

		// TRACK J ( J-d editor, C9 ): G, R and S pick the gizmo only as plain keys: Ctrl+S ( save ) switched it to Scale
		// and Alt+R ( reset the rotation ) to Rotate, and typing did too
		const bool gizmoKeys = lightKeys && !io.KeyCtrl && !io.KeyAlt;
		if( gizmoKeys && io.KeysDown[K_G] )
		{
			mCurrentGizmoOperation = ImGuizmo::TRANSLATE;
		}
		if( gizmoKeys && io.KeysDown[K_R] )
		{
			mCurrentGizmoOperation = ImGuizmo::ROTATE;
		}
		if( gizmoKeys && io.KeysDown[K_S] )
		{
			mCurrentGizmoOperation = ImGuizmo::SCALE;
		}

		/*
		TRACK J ( J-d editor, the layout; the owner, 2026-12-02: "the layout of the options seems a little scattered" ). The
		panel by purpose, after the Neon review's section 4: a header that stays ( the warning, the light's name, the Applies
		not yet saved, the Type and the Source ), then sections that open and close and scroll together, in this order:
		Color & Intensity, Shape, Aim & Extent ( by type and source ), Source: Emitter or Texture, Shadows & Lamp Size, Fog &
		Volumetrics, Bloom, Transform & Gizmo, Advanced; then a footer that stays ( Apply, Cancel ). Every control the panel
		had is in it. The Emitter and Texture tabs, which changed the light when they were opened, are the Source selector;
		Fog and Bloom, which were tabs beside them and changed nothing, are sections. A section's id ( after ### ) does not
		change with its title, so "Source: ..." stays open across a switch
		*/

		// UI-3: a refused commit or save says so here too, not only in easy mode
		if( !lastWarning.IsEmpty() )
		{
			ImGui::PushStyleColor( ImGuiCol_Text, ImVec4( 1.0f, 0.75f, 0.2f, 1.0f ) );
			ImGui::TextWrapped( "%s", lastWarning.c_str() );
			ImGui::PopStyleColor();
		}

		// UI-4 / D6: with no light the controls do nothing, so they look disabled and say how to pick one
		const bool noLight = ( lightEntity == NULL );
		if( noLight )
		{
			ImGui::TextUnformatted( "No light selected. Pick one: RMB fly + LMB, or F for easy mode." );
		}

		// ---- the header
		ImGui::BeginDisabled( noLight );

		if( !entityName.IsEmpty() )
		{
			ImGui::SeparatorText( entityName.c_str() );
		}

		// rough edges: Apply hides the panel, so what is applied and not yet in the .map is said here too
		const int pendingApplies = PendingApplies();
		if( pendingApplies > 0 )
		{
			ImGui::Text( "%d applied, not saved to the .map ( Ctrl+S )", pendingApplies );
		}

		int typeChoice = cur.lightType;
		ImGui::RadioButton( "Point Light", &typeChoice, LIGHT_POINT );
		ImGui::SameLine();
		ImGui::RadioButton( "Spot Light", &typeChoice, LIGHT_SPOT );
		ImGui::SameLine();
		ImGui::RadioButton( "Sun Light", &typeChoice, LIGHT_SUN );
		if( typeChoice != cur.lightType )
		{
			switch( typeChoice )
			{
				case LIGHT_SPOT:
					cur.DefaultProjected();
					break;
				case LIGHT_SUN:
					cur.DefaultSun();
					break;
				default:
					cur.DefaultPoint();
					break;
			}
			// the one type choice; the emitter's shape follows it
			cur.SetLightType( ELightType( typeChoice ) );
			changes = true;
		}

		// the source: an emitter ( the emit keys ) or a texture light ( a light material ). The choice is the switch, as
		// the two tabs were; the labels carry ids of their own, apart from the Texture combo's below
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted( "Source:" );
		ImGui::SameLine();
		// TRACK J ( WP-J26 ): an emitter at emit_texture 2 is held as a texture light ( cur.pictureEmitter ) and is an emitter all the same
		const bool emitterByKeys = cur.emitter.enabled || cur.pictureEmitter;
		if( ImGui::RadioButton( "Emitter##srcEmitter", emitterByKeys ) && !emitterByKeys && lightEntity != NULL )
		{
			// the emit keys a switch to Texture left on the light come back; a light without them is seeded
			KeepTextureShape();		// TRACK J ( WP-J26, Carbon's review of the fixes 2 ): a later switch to 2 finds the texture light it was
			SourceToEmitter( cur, *gameEdit->EntityGetSpawnArgs( lightEntity ) );		// TRACK J ( WP-J26 ): kept keys at 2 come back as the picture
			changes = true;
		}
		ImGui::SetItemTooltip( "%s", "The light is computed: a falloff curve, a cone, a pattern, an effect ( the emit keys ). Coming back from Texture brings its emit keys back as they were" );
		ImGui::SameLine();
		if( ImGui::RadioButton( "Texture##srcTexture", !emitterByKeys ) && emitterByKeys )
		{
			// ToDict writes emitter "0" and leaves the emit_* keys on the light
			if( cur.pictureEmitter )
			{
				cur.pictureEmitter = false;		// TRACK J ( WP-J26 ): already shaped as the texture light it was drawn as
			}
			else
			{
				SwitchToTexture( cur );
			}
			changes = true;
		}
		ImGui::SetItemTooltip( "%s", "The light takes its shape and falloff from a light material. The emit keys stay on the light, switched off, so Emitter brings them back" );

		// ---- TRACK J ( WP-J26 ): emit_texture, on an emitter
		if( emitterByKeys && lightEntity != NULL )
		{
			static const char* const emitTextureNames[] = { "Its own colour", "Its material's colour", "Its material's picture" };
			int emitTexture = cur.pictureEmitter ? EMT_PICTURE : idMath::ClampInt( EMT_OWN, EMT_COUNT - 1, cur.emitter.textureMode );
			if( ImGui::Combo( "Light from##emitTexture", &emitTexture, emitTextureNames, EMT_COUNT ) )
			{
				KeepTextureShape();		// Carbon's review 3 and of the fixes 2
				idDict keys;
				SwitchKeys( keys );
				SetEmitTexture( cur, emitTexture, keys );
				changes = true;
			}
			ImGui::SetItemTooltip( "%s", "emit_texture. Its own colour ( 0 ): the emitter's colour through its curve. Its material's colour ( 1 ): the colour of the light's "
								   "material ( flicker tables, sound, a broken stage, setShader ) through the curve; no image is drawn. Its material's picture ( 2 ): "
								   "drawn exactly as the texture light it was ( its picture, frustum and turning matrix ); the curve, shape and pattern keys do not apply" );
			// Carbon's review 2: at 0 with a material 1 and 2 refuse, the choice snaps back to 0; said here, and the Texture choice shows
			// under Source so a light material can be picked
			if( cur.emitter.enabled && cur.emitter.textureMode == EMT_OWN && LightTextureRefused( cur ) )
			{
				ImGui::TextDisabled( "Its material %s is a fog, blend or ambient one, which 1 and 2 refuse: pick a light material under Source first.", cur.strTexture.c_str() );
			}
		}
		// ---- END TRACK J ----

		ImGui::EndDisabled();

		// ---- the sections, scrolling between the header and the footer
		const float footerHeight = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y + 2.0f;
		if( ImGui::BeginChild( "##lightEditorSections", ImVec2( 0.0f, -footerHeight ) ) )
		{
			ImGui::PushTextWrapPos( 0.0f );		// TRACK J ( J-d editor ): the notes and hints wrap at the panel's edge instead of running past it
			ImGui::BeginDisabled( noLight );

			// ---- 1. Color & Intensity
			if( ImGui::CollapsingHeader( "Color & Intensity###secColor", ImGuiTreeNodeFlags_DefaultOpen ) )
			{
				// TRACK J ( J-d editor ): the tint and the intensity are the panel's own pair, and _color = tint * intensity. A tint
				// edit changes only the tint, so the light dims when the tint darkens and comes back when it brightens; an intensity
				// edit changes only the intensity, and above 1 it blows the light out past the tint. The pair is split from _color
				// again only when the colour changed from outside these two controls ( PanelTintSync )
				PanelTintSync( cur.color, panelTintValid, panelColorShown, panelTint, panelIntensity );
				idVec3 tint = panelTint;
				if( ImGui::ColorEdit3( "Color", vecToArr( tint ) ) )
				{
					panelTint = tint;
					// a reach edit where it changes the brightest channel: under auto range an emitter's range follows it
					PanelTintSet( cur, panelTint, panelIntensity, panelColorShown );
					changes = true;
				}
				// AlwaysClamp: a typed intensity stays in range (G0 9, RV-C-ET-12). The top is le_maxIntensity, as the T
				// modal's, and the speed follows the value ( fine near 0, quick towards the top )
				const float intensityTop = Max( le_maxIntensity.GetFloat(), 1.0f );
				float intensity = panelIntensity;
				if( PanelDragFloat( "Intensity", &intensity, Max( intensity * 0.015f, 0.005f ), 0.0f, intensityTop, "%.3f", ImGuiSliderFlags_AlwaysClamp ) )		// V7: a typed nan leaves the intensity as it was
				{
					// a reach edit: under auto range an emitter's range follows it
					panelIntensity = intensity;
					PanelTintSet( cur, panelTint, panelIntensity, panelColorShown );
					changes = true;
				}
				ImGui::SetItemTooltip( "Multiplies the tint: 1 = the tint as picked, above 1 blows the light out, 0 = off. The tint is kept. 0 to %.0f ( le_maxIntensity )", intensityTop );
				if( Max3( panelTint.x, panelTint.y, panelTint.z ) <= 0.0f )
				{
					ImGui::TextDisabled( "The tint is black: the light is off at any intensity." );
				}
				else if( panelIntensity > 1.0f )
				{
					ImGui::TextDisabled( "Blown out: %.2f times the tint.", panelIntensity );
				}
				else if( panelIntensity <= 0.0f )
				{
					ImGui::TextDisabled( "Intensity 0: the light is off; the tint is kept." );
				}
			}

			// ---- 2. Shape, Aim & Extent: by type and source
			if( ImGui::CollapsingHeader( "Shape, Aim & Extent###secShape", ImGuiTreeNodeFlags_DefaultOpen ) )
			{
				bool rangeEdited = false;
				const float panelRangeBefore = EM_Range( cur.lightRadius );

				if( cur.lightType == LIGHT_SPOT )
				{
					if( cur.emitter.enabled )
					{
						// an emitter spot has no frustum: its direction is the rotation ( Transform & Gizmo ), its extent
						// and its cone are here together
						changes |= DrawEmitterExtentRows( cur, rangeEdited );
						ImGui::Spacing();
						changes |= DrawEmitterConeRows( cur );
					}
					else
					{
						// each vector drags at 1 % of its length a pixel
						changes |= ImGui::DragVec3( "Target", cur.lightTarget, DragSpeedFor( cur.lightTarget.Length() ), 0.0f, 0.0f, "%.1f" );
						changes |= ImGui::DragVec3( "Right", cur.lightRight, DragSpeedFor( cur.lightRight.Length() ), 0.0f, 0.0f, "%.1f" );
						changes |= ImGui::DragVec3( "Up", cur.lightUp, DragSpeedFor( cur.lightUp.Length() ), 0.0f, 0.0f, "%.1f" );

						ImGui::Spacing();

						changes |= ImGui::Checkbox( "Explicit start/end points", &cur.explicitStartEnd );
						ImGui::SetItemTooltip( "%s", "Off: the spot starts near its origin and ends at Target. On: Start and End set its near and far planes" );

						if( cur.explicitStartEnd )
						{
							changes |= ImGui::DragVec3( "Start", cur.lightStart, DragSpeedFor( cur.lightStart.Length() ), 0.0f, 0.0f, "%.1f" );
							changes |= ImGui::DragVec3( "End", cur.lightEnd, DragSpeedFor( cur.lightEnd.Length() ), 0.0f, 0.0f, "%.1f" );
						}
					}
				}
				else
				{
					const bool isSun = ( cur.lightType == LIGHT_SUN );
					// on an emitter omni light_center is where the bulb sits relative to the origin (the lamp),
					// either way along each axis; elsewhere it is today's light centre
					const bool bulbOffset = ( cur.emitter.enabled && !isSun );

					if( isSun )
					{
						// the sun aimed by angle. Both sliders write light_center ( the Center row below shows the same
						// direction as a vector ) at the length it has; the item width is -1 here, so the format carries the name
						ImGui::PushItemWidth( -1.0f );
						PanelSunAimSync( cur, panelSunAimValid, panelSunCenterShown, panelSunAzimuth, panelSunElevation );
						ImGui::Text( "Direction to the sun:" );
						ImGui::Indent();
						bool sunAimed = ImGui::SliderFloat( "##sunAzimuth", &panelSunAzimuth, 0.0f, 360.0f, "Azimuth %.1f deg" );
						ImGui::SetItemTooltip( "%s", "The compass direction to the sun: 0 = +X, 90 = +Y, 180 = -X, 270 = -Y. Shadows fall the opposite way. A typed value outside 0 to 360 wraps" );
						sunAimed |= ImGui::SliderFloat( "##sunElevation", &panelSunElevation, -90.0f, 90.0f, "Elevation %.1f deg", ImGuiSliderFlags_AlwaysClamp );
						ImGui::SetItemTooltip( "%s", "The height of the sun above the horizon: 90 = straight overhead, 0 = on the horizon, below 0 = shining up from beneath" );
						ImGui::Unindent();
						ImGui::PopItemWidth();
						if( sunAimed )
						{
							PanelSunAimSet( cur, panelSunAzimuth, panelSunElevation, panelSunCenterShown );
							changes = true;
						}
						if( cur.hasSunAngles )
						{
							ImGui::TextDisabled( "Saved as sun_azimuth and sun_elevation too ( the light has the keys )." );
						}

						//puncho - reconcile: the primary sun control also applies to an emitter sun
						changes |= ImGui::Checkbox( "Primary sun", &cur.primarySun );
						ImGui::SetItemTooltip( "%s", "Marks this sun as the map's sun: its shadows are the cascaded ones, and a texture sun is taken by the forward light list. An emitter sun is lit by the legacy pass either way" );
						ImGui::Spacing();
					}

					if( bulbOffset )
					{
						// G0 9: an emitter omni shows one Range field; its three radii are behind Equilateral,
						// and ticking it makes the box a sphere of the range. Once unticked it stays so for the
						// session, so a re-read light with equal radii can still be given unequal ones
						changes |= DrawEmitterExtentRows( cur, rangeEdited );
						EquilateralForSession( cur, equilateralUnticked );
						if( ImGui::Checkbox( "Equilateral", &cur.equalRadius ) )
						{
							equilateralUnticked = !cur.equalRadius;
							if( cur.equalRadius )
							{
								const float range = EM_Range( cur.lightRadius );
								cur.lightRadius.Set( range, range, range );
								rangeEdited = true;
							}
							changes = true;
						}
						ImGui::SetItemTooltip( "%s", "On: the lit box is a cube of the range. Off: three radii, the largest of them the range" );
						if( !cur.equalRadius )
						{
							ImGui::PushItemWidth( -1.0f );
							ImGui::Text( "Radii:" );
							ImGui::Indent();
							rangeEdited |= PanelDragRadii( "##radXYZ", cur.lightRadius );
							ImGui::Unindent();
							ImGui::PopItemWidth();
						}
					}
					else
					{
						ImGui::PushItemWidth( -1.0f ); // align end of Drag* with right window border
						if( ImGui::Checkbox( "Equilateral Radius", &cur.equalRadius ) )
						{
							// C11: ticked, the box is the x radius on every side at once. ToDict wrote it so, while y and
							// z stayed as they were in the editor until the field was dragged
							if( cur.equalRadius )
							{
								cur.lightRadius.z = cur.lightRadius.y = cur.lightRadius.x;
								rangeEdited = true;
							}
							changes = true;
						}
						ImGui::TextUnformatted( isSun ? "Radius ( the box the sun lights ):" : "Radius:" );
						ImGui::Indent();
						if( cur.equalRadius )
						{
							// C8: 1 or more, typed values too; up to an emitter's largest range
							if( PanelDragFloat( "##radEquil", &cur.lightRadius.x, DragSpeedFor( cur.lightRadius.x ), 1.0f, 131072.0f, "%.1f units", ImGuiSliderFlags_AlwaysClamp ) )
							{
								cur.lightRadius.z = cur.lightRadius.y = cur.lightRadius.x;
								rangeEdited = true;
							}
						}
						else
						{
							rangeEdited |= PanelDragRadii( "##radXYZ", cur.lightRadius );
						}
						ImGui::Unindent();
						ImGui::PopItemWidth();
					}

					ImGui::Spacing();

					ImGui::PushItemWidth( -1.0f );
					changes |= ImGui::Checkbox( bulbOffset ? "Bulb offset" : isSun ? "Center ( the direction to the sun as a vector )" : "Center", &cur.hasCenter );
					ImGui::SetItemTooltip( "%s", bulbOffset ? "light_center on an emitter omni: where the bulb sits from the light's origin, in the light's own axes. The lit box is centred on the bulb"
										   : isSun ? "light_center on a sun: the direction to the sun in the world; its length does not matter. Azimuth and Elevation above set the same vector. Off: the sun is straight overhead"
										   : "light_center: moves the point the light and its shadows come from, inside the box" );
					if( cur.hasCenter )
					{
						ImGui::Indent();
						if( bulbOffset )
						{
							changes |= ImGui::DragVec3( "##bulbXYZ", cur.lightCenter, DragSpeedFor( cur.lightCenter.Length() ), 0.0f, 0.0f, "%.1f" );
						}
						else
						{
							// either way along each axis, without ends as the bulb's; a lower limit of 0 stopped every drag
							// below 0. The speed follows the vector's length, so a unit direction drags finely
							changes |= ImGui::DragVec3( "##centerXYZ", cur.lightCenter, DragSpeedFor( cur.lightCenter.Length() ), 0.0f, 0.0f, ( cur.lightCenter.Length() < 8.0f ) ? "%.3f" : "%.1f" );
						}
						ImGui::Unindent();
					}
					ImGui::PopItemWidth();

					// a texture point light with a centre had its lit box on the origin; as an emitter the box is
					// centred on the bulb, so the light lights a different place than it did
					if( bulbOffset && cur.hasCenter && !original.emitter.enabled && original.lightType == LIGHT_POINT && original.hasCenter
							&& original.lightCenter != vec3_zero )
					{
						ImGui::TextDisabled( "As an emitter the lit box is centred on the bulb: it moved by the offset." );
					}
				}

				// a radius or range drag sets an emitter's range; on a texture light this is only the change
				if( rangeEdited )
				{
					EmitterRangeEdited( cur, panelRangeBefore );
					changes = true;
				}
			}

			// ---- 3. Source: the emitter's own controls, or the texture light's
			// TRACK J ( WP-J26 ): an emitter at emit_texture 2 shows the texture light's controls, under its own title
			const char* sourceTitle = cur.emitter.enabled ? "Source: Emitter###secSource" : ( cur.pictureEmitter ? "Source: Emitter, drawn as its texture light###secSource" : "Source: Texture###secSource" );
			if( ImGui::CollapsingHeader( sourceTitle, ImGuiTreeNodeFlags_DefaultOpen ) )
			{
				if( cur.emitter.enabled )
				{
					changes |= DrawEmitterControls( cur );
					// TRACK J ( WP-J26 ): at emit_texture 1 the material gives the colour; its image is not drawn
					if( cur.emitter.textureMode == EMT_COLOR )
					{
						ImGui::SeparatorText( "Colour from the material" );
						changes |= DrawTextureChoice();
					}
					else if( LightTextureRefused( cur ) )		// Carbon's review 2: the way to a material 1 and 2 take
					{
						ImGui::SeparatorText( "Material for Light from 1 and 2" );
						changes |= DrawTextureChoice();
					}
				}
				else
				{
					if( cur.pictureEmitter )
					{
						ImGui::TextDisabled( "emit_texture 2: drawn exactly as this texture light. The curve, shape and pattern keys do not apply; the effect, glow and the other emitter keys do." );
						changes |= DrawEmitterEffectRows( cur.emitter );
					}
					changes |= DrawTextureChoice();		// TRACK J ( WP-J26 ): the combo and its image, moved

					ImGui::SeparatorText( "Flicker Style" );

					// C13: ToDict writes no style on a sun, so the combo is off there and says so
					ImGui::BeginDisabled( cur.lightType == LIGHT_SUN );
					if( ImGui::Combo( "Style", &currentStyleIndex, StyleItemsGetter, this, styleNames.Num() + 1 ) )
					{
						changes = true;

						// -1 because 0 is "<No Lightstyle>"
						cur.lightStyle = ( currentStyleIndex > 0 ) ? currentStyleIndex - 1 : -1;
					}
					ImGui::EndDisabled();
					if( cur.lightType == LIGHT_SUN )
					{
						ImGui::TextDisabled( "A sun does not flicker: its style is kept for a point light or a spot, and not written." );
					}
				}
			}

			// ---- 4. Shadows & Lamp Size
			if( ImGui::CollapsingHeader( "Shadows & Lamp Size###secShadows", ImGuiTreeNodeFlags_DefaultOpen ) )
			{
				changes |= ImGui::Checkbox( "Cast Shadows", &cur.castShadows );
				ImGui::SetItemTooltip( "%s", "Off ( noshadows 1 ): the light casts no shadows, and costs less" );
				changes |= ImGui::Checkbox( "Skip Specular", &cur.skipSpecular );
				ImGui::SetItemTooltip( "%s", "On ( nospecular 1 ): the light adds no highlights, diffuse light only" );

				// ---- TRACK J ( WP-J10 ): the lamp's size and the shadow's softness, on every light but an ambient, a fog and a blend
				// light, where the renderer ignores the keys ( R_LightTakesKeys, tr_frontend_addlights.cpp ). A sun takes them too: its
				// size is its angular diameter ( sun_angle ), which stands in for the lamp's radius here and in the game's parser
				const idMaterial* shapeMaterial = ( cur.emitter.enabled || cur.pictureEmitter || cur.strTexture.Length() == 0 ) ? NULL : declManager->FindMaterial( cur.strTexture, false );	// as LightIsFogLight: an emitter has no light material ( TRACK J, WP-J26: a picture emitter refuses one that ignores the keys )
				const bool shapeKeysIgnored = shapeMaterial != NULL && ( shapeMaterial->IsAmbientLight() || shapeMaterial->IsFogLight() || shapeMaterial->IsBlendLight() );
				if( shapeKeysIgnored )
				{
					ImGui::TextDisabled( "An ambient, a fog or a blend light takes no lamp size and no shadow softness." );
				}
				else
				{
					ImGui::SeparatorText( "Shape of the light" );

					if( cur.lightType == LIGHT_SUN )
					{
						// logarithmic, as the lamp's radius and the softness below: the real sun's 0.53 was at 1.7 % of a
						// linear track, the usual lamp sizes ( 2 to 32 ) in its first eighth
						changes |= LightBloomSlider( "Sun angle", cur.sunAngle, 0.0f, 30.0f, 0.0f, "%.2f deg",
													 "The sun's angular diameter: widens the highlight and, unless the light has its own shadow softness, softens the shadow. 0 = a point; the real sun is about 0.53 degrees ( its highlight shows only on near-mirror surfaces, its shadow is today's ). The shadow is at its softest from about 3 degrees; above that only the highlight widens", true );
					}
					else
					{
						changes |= LightBloomSlider( "Lamp radius", cur.lampRadius, 0.0f, 256.0f, 0.0f, "%.1f units",
													 "The lamp's size: widens the highlight and, unless the light has its own shadow softness, softens the shadow ( never sharper than a point ). 0 = a point. Keep it below the distance to the nearest surface: a surface inside the radius takes a broad sheen. Costs a little GPU time where the light is drawn per light", true );
					}

					// TRACK J ( WP-J29 ): the light's set in the baked light grid ( the key as written; Light.cpp LightBounceSetKey )
					changes |= ImGui::InputText( "Bounce set", cur.bounceSet, sizeof( cur.bounceSet ) );
					ImGui::SetItemTooltip( "%s", "Empty: automatic ( a light that flickers, pulses with a sound, starts off, can be broken or is the target of another entity bakes its bounce apart, added back at its strength of the moment; hanging swinglights and static-bound lights are included, with emitter intensity normalized to 0.1 ). 0: baked in with the still lights. 1: baked apart on its own. Any other word: baked apart with every light of that word, as one bank. Takes effect at the next light-grid bake" );

					// rough edges: without shadows the softness has nothing to soften; the rows are off and say why
					ImGui::BeginDisabled( !cur.castShadows );
					changes |= ImGui::Checkbox( "Own shadow softness", &cur.shadowSoftnessOwn );
					ImGui::SetItemTooltip( "%s", "Off: the softness follows the lamp's size ( a sun's angle ). On: the light has its own shadow_softness key" );
					if( cur.shadowSoftnessOwn )
					{
						changes |= LightBloomSlider( "Shadow softness", cur.shadowSoftness, 0.4f, 4.0f, 1.0f, "%.2f",
													 ( cur.lightType == LIGHT_SUN )
													 ? "1 = the usual edge, 2 = twice as soft. Above 1 the sun's cascades are drawn smaller ( down to 256 texels ), so thin casters lose detail; every cascade alike"
													 : "1 = the usual edge, 2 = twice the edge the light has at that distance. Above 1 the light's shadow map is drawn smaller, so thin casters lose detail, and the softness runs out with distance: up to 4 times near the light, 2 times at a middle distance, none far away", true );
					}
					else if( cur.lightType == LIGHT_SUN )
					{
						ImGui::TextDisabled( "Softness follows the sun angle" );
					}
					else
					{
						ImGui::TextDisabled( "Softness follows the lamp radius" );
					}
					ImGui::EndDisabled();
					if( !cur.castShadows )
					{
						ImGui::TextDisabled( "( Cast Shadows is off: there is no shadow to soften )" );
					}
				}
				// ---- END TRACK J ----
			}

			// ---- 5. Fog & Volumetrics ( DrawFogTab ): closed, and opened once for a fog light when it is selected
			if( panelOpenFog )
			{
				ImGui::SetNextItemOpen( true );
				panelOpenFog = false;
			}
			if( ImGui::CollapsingHeader( "Fog & Volumetrics###secFog" ) )
			{
				changes |= DrawFogTab();
			}

			// ---- 6. Bloom ( DrawBloomTab )
			if( ImGui::CollapsingHeader( "Bloom###secBloom" ) )
			{
				changes |= DrawBloomTab();
			}

			// ---- 7. Transform & Gizmo
			if( ImGui::CollapsingHeader( "Transform & Gizmo###secTransform" ) )
			{
				changes |= ImGui::DragVec3( "Origin", cur.origin, 1.0f, 0.0f, 0.0f, "%.1f" );
				// a drag, in degrees, saying which is which
				changes |= ImGui::DragFloat3( "Angles (pitch, yaw, roll)###Angles", cur.angles.ToFloatPtr(), 0.5f, 0.0f, 0.0f, "%.1f deg" );
				if( cur.lightType == LIGHT_SUN )
				{
					// rough edges: on a sun the rotation turns the lit box only
					ImGui::TextDisabled( "On a sun the angles turn its box, not its rays: aim it with Azimuth and Elevation." );
				}

				ImGui::SeparatorText( "Gizmo ( G, R, S )" );

				if( ImGui::RadioButton( "Translate", mCurrentGizmoOperation == ImGuizmo::TRANSLATE ) )
				{
					mCurrentGizmoOperation = ImGuizmo::TRANSLATE;
				}
				ImGui::SameLine();
				if( ImGui::RadioButton( "Rotate", mCurrentGizmoOperation == ImGuizmo::ROTATE ) )
				{
					mCurrentGizmoOperation = ImGuizmo::ROTATE;
				}
				ImGui::SameLine();
				if( ImGui::RadioButton( "Scale", mCurrentGizmoOperation == ImGuizmo::SCALE ) )
				{
					mCurrentGizmoOperation = ImGuizmo::SCALE;
				}

				// C9: Scale works in the light's own axes, which Manipulate is told below; the chosen mode is no longer
				// overwritten with Local, so World is still chosen after a scale
				ImGui::BeginDisabled( mCurrentGizmoOperation == ImGuizmo::SCALE );
				if( ImGui::RadioButton( "Local", mCurrentGizmoMode == ImGuizmo::LOCAL ) )
				{
					mCurrentGizmoMode = ImGuizmo::LOCAL;
				}
				ImGui::SameLine();
				if( ImGui::RadioButton( "World", mCurrentGizmoMode == ImGuizmo::WORLD ) )
				{
					mCurrentGizmoMode = ImGuizmo::WORLD;
				}
				ImGui::EndDisabled();
				if( mCurrentGizmoOperation == ImGuizmo::SCALE )
				{
					ImGui::SameLine();
					ImGui::TextDisabled( "( Scale is always in the light's own axes )" );
				}

				ImGui::Checkbox( "Use Snapping", &useSnap );

				if( useSnap )
				{
					switch( mCurrentGizmoOperation )
					{
						// drags held to ranges the gizmo can take ( a snap of 0 or less, or a nan, reached ImGuizmo )
						case ImGuizmo::TRANSLATE:
							ImGui::DragFloat3( "Grid Snap", &gridSnap[0], 0.125f, 0.125f, 1024.0f, "%.3f units", ImGuiSliderFlags_AlwaysClamp );
							break;
						case ImGuizmo::ROTATE:
							ImGui::DragFloat( "Angle Snap", &angleSnap, 0.5f, 0.5f, 90.0f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp );
							break;
						case ImGuizmo::SCALE:
							ImGui::DragFloat( "Scale Snap", &scaleSnap, 0.01f, 0.01f, 10.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp );
							break;
						default:
							break;
					}
					for( int i = 0; i < 3; i++ )
					{
						gridSnap[ i ] = PanelFloatBad( gridSnap[ i ] ) ? 4.0f : gridSnap[ i ];
					}
					angleSnap = PanelFloatBad( angleSnap ) ? 15.0f : angleSnap;
					scaleSnap = PanelFloatBad( scaleSnap ) ? 0.1f : scaleSnap;
				}
			}

			// ---- 8. Advanced
			if( ImGui::CollapsingHeader( "Advanced###secAdvanced" ) )
			{
				// X0: the mapper's override of the lighting path ( track F ); Auto writes no key
				static const char* forwardPathOptions[] = { "Auto", "Forward list", "Legacy" };
				changes |= ImGui::Combo( "Lighting path", &cur.forwardMode, forwardPathOptions, IM_ARRAYSIZE( forwardPathOptions ) );
				ImGui::SetItemTooltip( "%s", "The key forward. Auto: the renderer chooses ( no key ). Forward list: forces the forward light list. Legacy: forces the legacy interaction path" );
			}

			ImGui::EndDisabled();
			ImGui::PopTextWrapPos();
		}
		ImGui::EndChild();

		// TODO: allow multiple lights selected at the same time + "apply different" button?
		//       then only the changed attribute (e.g. color) would be set to all lights,
		//       but they'd keep their other individual properties (eg radius)

		// ---- the footer
		ImGui::Separator();
		ImGui::BeginDisabled( noLight );

		// D6 / D30: Apply and Cancel deselect through the one routine, and the panel then hides and
		// the game takes the mouse back, as before easy mode; the editor stays open for the next pick,
		// F, or the editLights command. A refused commit keeps the light and the panel
		if( ImGui::Button( "Apply" ) )
		{
			if( Deselect( true ) )
			{
				showTool = false;
			}
		}
		else if( ImGui::SameLine(), ImGui::Button( "Cancel" ) )
		{
			Deselect( false );
			showTool = false;
		}

		ImGui::EndDisabled();

		viewDef_t viewDef;
		const bool haveView = SetupToolView( viewDef );
		// TRACK J ( J-d editor, rough edges ): the ImGuizmo demo's lines ( the mouse position, "Over gizmo" ) are gone from
		// under the buttons, and the gizmo's full-screen window has a name of its own

		static bool use_work_area = true;
		static ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
										| ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;// | ImGuiWindowFlags_MenuBar;

		// We demonstrate using the full viewport area or the work area (without menu-bars, task-bars etc.)
		// Based on your use case you may want one or the other.
		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos( use_work_area ? viewport->WorkPos : viewport->Pos );
		ImGui::SetNextWindowSize( use_work_area ? viewport->WorkSize : viewport->Size );

		if( ImGui::Begin( "##LightEditorGizmoOverlay", &showTool, flags ) )
		{
			if( ImGui::BeginMainMenuBar() )
			{
				if( ImGui::BeginMenu( "File" ) )
				{
					//ShowExampleMenuFile();
					if( ImGui::MenuItem( "Save Map", "Ctrl+S" ) )
					{
						SaveChanges( true, false );
					}
					ImGui::EndMenu();
				}
				if( ImGui::BeginMenu( "Edit" ) )
				{
					//if( ImGui::MenuItem( "Undo", "CTRL+Z" ) ) {}
					//if( ImGui::MenuItem( "Redo", "CTRL+Y", false, false ) ) {} // Disabled item

					//ImGui::Separator();

					//if( ImGui::MenuItem( "Cut", "CTRL+X" ) ) {}
					//if( ImGui::MenuItem( "Copy", "CTRL+C" ) ) {}
					//if( ImGui::MenuItem( "Paste", "CTRL+V" ) ) {}

					if( ImGui::MenuItem( "Duplicate", "CTRL+D" ) )
					{
						DuplicateLight();
					}

					//if( ImGui::MenuItem( "Delete", "Backspace" ) )
					//{
					// TODO
					//	goto exitLightEditor;
					//}
					ImGui::EndMenu();
				}
				ImGui::EndMainMenuBar();
			}

			// backup state before moving the light
			if( !ImGuizmo::IsUsing() )
			{
				curNotMoving = cur;
			}

			//
			// GIZMO
			//

			//ImGuiIO& io = ImGui::GetIO();
			ImGuizmo::SetRect( 0, 0, io.DisplaySize.x, io.DisplaySize.y );
			ImGuizmo::SetOrthographic( false );
			ImGuizmo::SetDrawlist();

			ImGuizmo::SetID( 0 );


			// UI-4: no gizmo and no cube at the world origin without a light
			if( haveView && lightEntity != NULL )
			{
				float* cameraView = viewDef.worldSpace.modelViewMatrix;
				float* cameraProjection = viewDef.unjitteredProjectionMatrix;
#if ID_REVERSED_Z
				// ImGuizmo unprojects ndc z = 0 for one end of its mouse ray ( ComputeCameraRay ), which
				// is w = 0 with the exactly infinite reversed projection. The gizmo gets a reversed
				// projection with a finite far plane instead; only the z row differs, so it draws where
				// it did, and its ray runs from the far plane to the near plane
				float gizmoProjection[16];
				memcpy( gizmoProjection, viewDef.unjitteredProjectionMatrix, sizeof( gizmoProjection ) );
				const float gizmoNear = gizmoProjection[3 * 4 + 2];
				const float gizmoFar = 65536.0f;
				gizmoProjection[2 * 4 + 2] = gizmoNear / ( gizmoFar - gizmoNear );
				gizmoProjection[3 * 4 + 2] = gizmoFar * gizmoNear / ( gizmoFar - gizmoNear );
				cameraProjection = gizmoProjection;
#endif

				idMat3 rotateMatrix = cur.angles.ToMat3();
				idMat3 scaleMatrix = mat3_identity;
				scaleMatrix[0][0] = 16;
				scaleMatrix[1][1] = 16;
				scaleMatrix[2][2] = 16;

				// an emitter omni's gizmo sits on its bulb, which may be off the origin
				const idVec3 gizmoOrigin = LightGizmoOrigin( cur );
				idMat4 objectMatrix( scaleMatrix * rotateMatrix,  gizmoOrigin );
				ImGuizmo::DrawCubes( cameraView, cameraProjection, objectMatrix.Transpose().ToFloatPtr(), 1 );

				scaleMatrix[0][0] = 1;
				scaleMatrix[1][1] = 1;
				scaleMatrix[2][2] = 1;

				idMat4 gizmoMatrix( scaleMatrix * rotateMatrix,  gizmoOrigin );
				idMat4 manipMatrix = gizmoMatrix.Transpose();

				const float* snap = NULL;
				if( useSnap )
				{
					switch( mCurrentGizmoOperation )
					{
						case ImGuizmo::TRANSLATE:
							snap = &gridSnap[0];
							break;
						case ImGuizmo::ROTATE:
							snap = &angleSnap;
							break;
						case ImGuizmo::SCALE:
							snap = &scaleSnap;
							break;
					}
				}

				const ImGuizmo::MODE gizmoMode = ( mCurrentGizmoOperation == ImGuizmo::SCALE ) ? ImGuizmo::LOCAL : mCurrentGizmoMode;		// TRACK J ( J-d editor, C9 )
				ImGuizmo::Manipulate( cameraView, cameraProjection, mCurrentGizmoOperation, gizmoMode, manipMatrix.ToFloatPtr(), NULL, useSnap ? snap : NULL, boundSizing ? bounds : NULL, boundSizingSnap ? boundsSnap : NULL );

				if( ImGuizmo::IsUsing() )
				{
					//if( mCurrentGizmoOperation == ImGuizmo::TRANSLATE )
					{
						gizmoMatrix = manipMatrix.Transpose();
						changes = true;
					}

					if( ( mCurrentGizmoOperation & ImGuizmo::SCALE ) == 0 )
					{
						idMat3 axis = gizmoMatrix.ToMat3();
						cur.angles = axis.ToAngles();

						changes = true;
					}

					// with the new angles: an emitter omni turns about its bulb
					cur.origin = LightOriginFromGizmo( cur, gizmoMatrix.GetTranslation() );

					if( mCurrentGizmoOperation == ImGuizmo::SCALE )
					{
						// Use DecomposeMatrixToComponents just for the scaling
						float matrixTranslation[3], matrixRotation[3], matrixScale[3];
						ImGuizmo::DecomposeMatrixToComponents( &manipMatrix[0][0], matrixTranslation, matrixRotation, matrixScale );

						cur.scale.x = matrixScale[0];
						cur.scale.y = matrixScale[1];
						cur.scale.z = matrixScale[2];

						if( matrixScale[0] != 1.0f || matrixScale[1] != 1.0f || matrixScale[2] != 1.0f )
						{
							if( cur.lightType == LIGHT_SPOT && cur.emitter.enabled )
							{
								// local x is the beam: it scales the range; y and z scale the two cone tangents
								SetEmitterConeFromTan( cur.emitter, curNotMoving.emitter.tanHalfH * matrixScale[1], curNotMoving.emitter.tanHalfV * matrixScale[2] );
								cur.emitter.size = curNotMoving.emitter.size;
								SetEmitterRange( cur, EM_Range( curNotMoving.lightRadius ) * matrixScale[0] );
								EmitterRangeEdited( cur, EM_Range( curNotMoving.lightRadius ) );
							}
							else if( cur.lightType == LIGHT_SPOT )
							{
								// TRACK J ( J-d editor, C12 ): each vector scaled by component in the light's axes, the
								// gizmo's. Right * x, Up * y, Target * z was right only for a spot aimed down its z: one
								// switched from an emitter aims down x, and its beam handle widened the cone. The start and
								// the end follow, explicit or not ( as FromDict holds an implicit pair )
								const idVec3 spotScale( matrixScale[0], matrixScale[1], matrixScale[2] );
								idVec3* const spotNow[] = { &cur.lightRight, &cur.lightUp, &cur.lightTarget, &cur.lightStart, &cur.lightEnd };
								const idVec3* const spotWas[] = { &curNotMoving.lightRight, &curNotMoving.lightUp, &curNotMoving.lightTarget, &curNotMoving.lightStart, &curNotMoving.lightEnd };
								for( int v = 0; v < 5; v++ )
								{
									// PanelGuardEdits takes back a target, right or up scaled to nothing
									spotNow[ v ]->Set( spotWas[ v ]->x * spotScale.x, spotWas[ v ]->y * spotScale.y, spotWas[ v ]->z * spotScale.z );
								}
							}
							else //if( cur.lightType == LIGHT_POINT )
							{
								// TRACK J ( J-d editor, C8 ): never below 1, a handle dragged through the origin too
								cur.lightRadius.x = Max( curNotMoving.lightRadius.x * matrixScale[0], 1.0f );
								cur.lightRadius.y = Max( curNotMoving.lightRadius.y * matrixScale[1], 1.0f );
								cur.lightRadius.z = Max( curNotMoving.lightRadius.z * matrixScale[2], 1.0f );

								if( matrixScale[0] != matrixScale[1] || matrixScale[1] != matrixScale[2] )
								{
									cur.equalRadius = false;
								}

								// an emitter's radius is its range
								EmitterRangeEdited( cur, EM_Range( curNotMoving.lightRadius ) );
							}

							changes = true;
						}
					}
				}
			}
		}
		ImGui::End();
	}
	ImGui::End();

	if( changes )
	{
		PanelGuardEdits( cur, frameStart );		// TRACK J ( J-d editor, C8 and C10 )
		TempApplyChanges();
	}

	// TRACK J ( J-d editor, C9 ): the window's X closes the editor, as the editLights command does ( it cancels the
	// selected light's unapplied edits, deselects, warns of Applies never saved and gives the mouse back )
	if( !isOpen )
	{
		cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "editLights\n" );
	}

//exitLightEditor:

	if( isShown && !showTool )
	{
		isShown = showTool;
		SetReleaseToolMouse( false );
	}
}

// ########### easy mode geometry (plan 3.3, frozen) #############
//
// Free functions on LightInfo and plain inputs, so le_selfTest can check them with no map loaded.
// idMat3 rows are the light's basis vectors: local -> world is axis * v, world -> local is
// axis.Transpose() * v (v * axis is the SAME product as axis * v). idRotation turns the other way
// from the textbook: rotation( n, a ) * v = cos( a ) v - sin( a ) ( n x v ) for v perpendicular to n.

static const idVec3 worldUp( 0.0f, 0.0f, 1.0f );

// EB-10: the range of every Q and E factor
static const float MODAL_SCALE_MIN = 0.01f;
static const float MODAL_SCALE_MAX = 100.0f;

// the light's horizontal vector when the aim has none: the previous frame's, else 'first', both
// made perpendicular to n again (V-B F8); any perpendicular as the last resort
static idVec3 AutoFallbackVector( const LightAutoBase& base, const idVec3& first, const idVec3& n )
{
	idVec3 v = base.haveFallback ? base.fallback : first;
	v -= n * ( v * n );
	if( v.LengthSqr() < 1e-6f )
	{
		idVec3 up;
		n.OrthogonalBasis( v, up );
	}
	v.Normalize();
	return v;
}

// plan 3.3 autoBase, at every E1 entry
static void AutoCaptureBase( const LightInfo& light, LightAutoBase& base )
{
	// the stored-to-world frame is taken once for this entry, by RunFrame on its first emitter-spot
	// AUTO frame (this function has no entity); until then, and in le_selfTest, it is the identity
	base.storedFrame.Identity();
	base.haveStoredFrame = false;
	base.farHalfWidth = 0.0f;
	base.farHalfHeight = 0.0f;
	base.handedness = -1.0f;
	base.zNear = 8.0f;
	base.centerLength = Max( light.lightCenter.Length(), 1.0f );
	base.emitterStart = light.emitter.start;
	base.haveFallback = false;
	base.fallback.Zero();

	const float targetLength = light.lightTarget.Length();
	if( light.lightType != LIGHT_SPOT || targetLength < 1e-3f )
	{
		return;
	}

	const idVec3 n = light.lightTarget / targetLength;

	// V-B F7: the far plane sits at max( end . n, 16 ) with explicit start/end, else at the target
	const float zFar = light.explicitStartEnd ? Max( light.lightEnd * n, 16.0f ) : targetLength;
	base.farHalfWidth = light.lightRight.Length() * zFar / targetLength;
	base.farHalfHeight = light.lightUp.Length() * zFar / targetLength;

	// V-B7: 0 counts as -1
	base.handedness = ( light.lightRight.Cross( light.lightUp ) * light.lightTarget > 0.0f ) ? 1.0f : -1.0f;

	if( light.explicitStartEnd )
	{
		base.zNear = light.lightStart * n;
	}
}

// S3 spot: the far plane lands on the reticle with its original size; the apex never moves.
// Returns false when the frame is skipped (aim closer than 16).
static bool AutoAimSpot( LightInfo& light, LightAutoBase& base, const idVec3& aimPoint )
{
	const idVec3 d = aimPoint - light.origin;
	const float length = d.Length();
	if( length < 16.0f )
	{
		return false;
	}

	const idMat3 axis = light.angles.ToMat3();
	const idVec3 t = axis.Transpose() * d;
	idVec3 n = t;
	n.Normalize();

	// r is the viewer's right; straight up or down it has none
	idVec3 r = n.Cross( axis.Transpose() * worldUp );
	if( r.Length() < 0.01f )
	{
		r = AutoFallbackVector( base, axis.Transpose() * idVec3( 1.0f, 0.0f, 0.0f ), n );
	}
	r.Normalize();
	base.fallback = r;
	base.haveFallback = true;

	idVec3 u = r.Cross( n );
	u.Normalize();
	const float side = ( r.Cross( u ) * n > 0.0f ) ? 1.0f : -1.0f;
	if( side != base.handedness )
	{
		u = -u;
	}

	light.lightTarget = t;
	light.lightRight = r * base.farHalfWidth;
	light.lightUp = u * base.farHalfHeight;
	if( light.explicitStartEnd )
	{
		light.lightStart = n * Min( base.zNear, 0.5f * length );
		light.lightEnd = light.lightTarget;
	}
	return true;
}

// D10 sun: only the direction follows, in world space (the renderer does not rotate a parallel
// light's lightCenter); the box stays
static void AutoAimSun( LightInfo& light, const LightAutoBase& base, const idVec3& viewForward )
{
	light.lightCenter = -viewForward * base.centerLength;
	light.hasCenter = true;		// otherwise ToDict deletes the key
}

/*
S3 / D46: what AUTO does to the selected light for the aim point (and the view direction, NULL when
unknown). A spot re-aims its far plane, a sun takes the view direction, and a point light holds where
it is (D46 withdrew D25/D37: it no longer follows the player). Returns true when it wrote the light.
*/
static bool AutoAimLight( LightInfo& light, LightAutoBase& base, const idVec3& aimPoint, const idVec3* viewForward )
{
	switch( light.lightType )
	{
		case LIGHT_SPOT:
			return AutoAimSpot( light, base, aimPoint );
		case LIGHT_SUN:
			if( viewForward != NULL )
			{
				AutoAimSun( light, base, *viewForward );
				return true;
			}
			return false;
		default:
			return false;
	}
}

/*
AUTO for an emitter spot: the beam (axis[0]) through the aim point, computed in the world and stored in
the dict's space through the frame taken at entry (base.storedFrame). Under auto range the range is
max( 24, distance / 0.6 ) every frame, both ways (G0 9, choice 2), so it follows the aim and never
ratchets; otherwise the range, size and start stay. Returns false when the frame is skipped (aim
closer than 16).
*/
static bool AutoAimEmitterSpot( LightInfo& light, LightAutoBase& base, const idVec3& aimPoint )
{
	const LightStoredFrame& frame = base.storedFrame;
	const idVec3 d = aimPoint - frame.ToWorldPoint( light.origin );
	const float distance = d.Length();
	if( distance < 16.0f )
	{
		return false;
	}

	idMat3 worldAxis;
	worldAxis[0] = d / distance;
	worldAxis[1] = worldUp.Cross( worldAxis[0] );
	if( worldAxis[1].Length() < 0.01f )
	{
		// straight up or down: the previous frame's left, else the light's own
		const idMat3 current = light.angles.ToMat3() * frame.axis;
		worldAxis[1] = AutoFallbackVector( base, current[1], worldAxis[0] );
	}
	worldAxis[1].Normalize();
	worldAxis[2] = worldAxis[0].Cross( worldAxis[1] );

	// a world vector here, where a texture spot keeps a light-local one; AutoCaptureBase clears it
	base.fallback = worldAxis[1];
	base.haveFallback = true;

	// at pitch 90 ToAngles folds roll into yaw; the rotation is kept, the three numbers may change
	light.angles = frame.ToStoredAxis( worldAxis ).ToAngles();

	// G0 9: under auto range the aimed surface sits at 0.6 of the range, nearer or further, and the
	// size follows as for any range edit. Otherwise the aim turns the lamp and nothing else. The start
	// is clamped from its value at entry each frame (EmitterRangeSet clamps it to range - 1), so a near
	// aim does not eat it for the rest of the aim (DP-E4-01)
	if( EmitterAutoRangeInForce( light ) )
	{
		light.emitter.start = base.emitterStart;
		SetEmitterRange( light, distance / 0.6f );
		EmitterRangeSet( light );
	}
	return true;
}

/*
R4-3: a held point light that is still a sphere shows no orientation, so at modal entry its frame is
turned to the aim: axis[2] on the aim point, axis[0] horizontal (the viewer's left, the old point
AUTO's fallback when aiming straight up or down), right-handed. R and E are then screen-relative. A
point light with unequal radii (shaped already) keeps its frame. Returns true when it set the angles.
*/
static bool ModalAlignSphere( LightInfo& light, LightAutoBase& base, const idVec3& aimPoint )
{
	if( light.lightType != LIGHT_POINT || light.lightRadius.x != light.lightRadius.y || light.lightRadius.y != light.lightRadius.z )
	{
		return false;
	}

	const idVec3 d = aimPoint - light.origin;
	const float length = d.Length();
	if( length < 1.0f )
	{
		return false;
	}
	const idVec3 n = d / length;

	idMat3 axis;
	axis[2] = n;
	axis[0] = worldUp.Cross( n );
	if( axis[0].Length() < 0.01f )
	{
		axis[0] = AutoFallbackVector( base, idVec3( 1.0f, 0.0f, 0.0f ), n );
	}
	axis[0].Normalize();
	axis[1] = axis[2].Cross( axis[0] );
	base.fallback = axis[0];
	base.haveFallback = true;

	// U-4: stored as angles; axis[0] is horizontal, so ToAngles never takes its gimbal branch. An emitter
	// omni with a bulb offset turns about its bulb, as the gizmo turns it (G0 9, RV-C-ET-02): the lamp
	// and its lit volume stay where they are
	const idVec3 bulb = LightGizmoOrigin( light );
	light.angles = axis.ToAngles();
	light.origin = LightOriginFromGizmo( light, bulb );
	return true;
}

/*
R on an emitter spot is screen-relative from its first frame: at entry the roll follows AUTO's world-up
rule, axis[1] = normalize( worldUp x axis[0] ) in the world, through the stored-to-world frame. A beam
within 0.01 of vertical has no level roll and keeps its own, as AUTO keeps the previous one; a roll
already level is left alone, so a light AUTO has just aimed is not touched. The beam does not move.
Returns true when it set the angles.
*/
static bool ModalLevelSpotRoll( LightInfo& light, const LightStoredFrame& frame )
{
	if( !light.emitter.enabled || light.lightType != LIGHT_SPOT )
	{
		return false;
	}

	idMat3 worldAxis = light.angles.ToMat3() * frame.axis;
	idVec3 left = worldUp.Cross( worldAxis[0] );
	if( left.Length() < 0.01f )
	{
		return false;
	}
	left.Normalize();
	if( left * worldAxis[1] > 1.0f - 1e-5f )
	{
		return false;
	}

	worldAxis[1] = left;
	worldAxis[2] = worldAxis[0].Cross( left );
	light.angles = frame.ToStoredAxis( worldAxis ).ToAngles();
	return true;
}

/*
A gesture's entry (EnterModal). 'entry' takes the light as the gesture found it; then a held sphere
turns its frame to the last aim (R4-3) and, when 'spotFrame' is given (R on an emitter spot), the roll
is levelled (F-E-09). Cancel restores 'entry', so the authored roll and frame come back (G0 9, DP-E3-02);
the gesture itself runs from the prepared light. Returns true when it changed the light.
*/
static bool ModalPrepareEntry( LightInfo& light, LightInfo& entry, LightAutoBase& base, bool aimHit, const idVec3& aimPoint, const LightStoredFrame* spotFrame )
{
	entry = light;

	bool changed = false;
	if( aimHit && ModalAlignSphere( light, base, aimPoint ) )
	{
		changed = true;
	}
	if( spotFrame != NULL && ModalLevelSpotRoll( light, *spotFrame ) )
	{
		changed = true;
	}
	return changed;
}

// centre of a spot frustum's bounds in world orientation, relative to the light origin: the near
// rectangle at zNear and the far one at zFar, half extents right * z / |target| and up * z / |target|
static idVec3 SpotBoundsCenter( const idMat3& axis, const idVec3& target, const idVec3& right, const idVec3& up, float zNear, float zFar )
{
	const float targetLength = target.Length();
	const idVec3 n = target / targetLength;

	idBounds bounds;
	bounds.Clear();
	for( int i = 0; i < 8; i++ )
	{
		const float z = ( i & 1 ) ? zFar : zNear;
		const float sideRight = ( i & 2 ) ? 1.0f : -1.0f;
		const float sideUp = ( i & 4 ) ? 1.0f : -1.0f;
		const idVec3 corner = n * z + right * ( sideRight * z / targetLength ) + up * ( sideUp * z / targetLength );
		bounds.AddPoint( axis * corner );
	}
	return bounds.GetCenter();
}

// S8 Q: uniform scale about the centre of the light's bounds
static void ModalScale( LightInfo& light, const LightInfo& base, float mouseX, float scaleSens )
{
	// EB-10: bounded, so no inf (exp overflows near 22000 counts) can reach cur or the dict
	float s = idMath::ClampFloat( MODAL_SCALE_MIN, MODAL_SCALE_MAX, idMath::Exp( mouseX * scaleSens ) );

	if( base.emitter.enabled && base.lightType != LIGHT_SUN )
	{
		// the lamp scales as a whole: range, size and start together; the cone and the bulb stay
		light.origin = base.origin;
		light.lightRadius = base.lightRadius * s;
		light.emitter.size = Max( base.emitter.size * s, 1.0f );
		light.emitter.start = base.emitter.start * s;
		EmitterRangeEdited( light, EM_Range( base.lightRadius ) );
		return;
	}

	if( base.lightType != LIGHT_SPOT )
	{
		// the box is centred on the origin, which stays
		light.lightRadius = base.lightRadius * s;
		light.origin = base.origin;
		return;
	}

	const float targetLength = base.lightTarget.Length();
	if( targetLength < 1e-3f )
	{
		return;
	}
	const idVec3 n = base.lightTarget / targetLength;

	// D26 / V-B F6: implicit start/end made explicit as the renderer was already clamping them (start
	// at 8 along the aim, end at the target), so the near plane scales too; derived from the base
	// every frame, so a cancel restores the implicit form exactly
	const idVec3 start = base.explicitStartEnd ? base.lightStart : n * 8.0f;
	const idVec3 end = base.explicitStartEnd ? base.lightEnd : base.lightTarget;
	const float zNear = base.explicitStartEnd ? start * n : 8.0f;
	const float zFar = base.explicitStartEnd ? end * n : targetLength;
	if( zFar < 1e-3f )
	{
		return;
	}

	// MA-1: only the far plane's minimum (16) limits the scale; the near plane is pinned at the
	// renderer's 8 rather than stopping it, so Q-left shrinks every spot and nothing jumps at entry.
	// VF-1: a far plane the renderer already holds at 16 never forces s above 1
	s = Max( s, Min( 16.0f / zFar, 1.0f ) );
	const float zNearScaled = Max( zNear * s, 8.0f );

	// both centres with the depths the renderer uses and in world orientation, so the bounds the
	// renderer culls with keep their centre exactly for every s and every axis
	const idMat3 axis = base.angles.ToMat3();
	const idVec3 centerBefore = SpotBoundsCenter( axis, base.lightTarget, base.lightRight, base.lightUp, Max( zNear, 8.0f ), Max( zFar, 16.0f ) );
	const idVec3 centerAfter = SpotBoundsCenter( axis, base.lightTarget * s, base.lightRight * s, base.lightUp * s, zNearScaled, Max( zFar * s, 16.0f ) );

	light.origin = base.origin + centerBefore - centerAfter;
	light.lightTarget = base.lightTarget * s;
	light.lightRight = base.lightRight * s;
	light.lightUp = base.lightUp * s;
	light.lightStart = n * zNearScaled;
	light.lightEnd = end * s;
	light.explicitStartEnd = true;
}

// S9 E: per-axis scale; mouse x widens, mouse up heightens, the wheel stretches along the aim
static void ModalStretch( LightInfo& light, const LightInfo& base, float mouseX, float mouseY, float wheel, float scaleSens, float wheelSens )
{
	// EB-10: bounded like Q
	const float sx = idMath::ClampFloat( MODAL_SCALE_MIN, MODAL_SCALE_MAX, idMath::Exp( mouseX * scaleSens ) );
	const float sy = idMath::ClampFloat( MODAL_SCALE_MIN, MODAL_SCALE_MAX, idMath::Exp( -mouseY * scaleSens ) );
	float sz = idMath::ClampFloat( MODAL_SCALE_MIN, MODAL_SCALE_MAX, idMath::Exp( wheel * wheelSens ) );

	if( base.emitter.enabled && base.lightType == LIGHT_SPOT )
	{
		// mouse x widens cone h, mouse y cone v, the wheel moves the range; the bulb stays
		SetEmitterConeFromTan( light.emitter, base.emitter.tanHalfH * sx, base.emitter.tanHalfV * sy );
		light.emitter.size = base.emitter.size;
		light.origin = base.origin;
		SetEmitterRange( light, EM_Range( base.lightRadius ) * sz );
		EmitterRangeEdited( light, EM_Range( base.lightRadius ) );
		return;
	}

	if( base.lightType == LIGHT_SPOT )
	{
		const float targetLength = base.lightTarget.Length();
		if( base.explicitStartEnd && targetLength > 1e-3f )
		{
			// MA-4: wheel down must not pull the far plane inside the near one (zFar < zNear inverts
			// the falloff); end stays at least one unit beyond max( start . n, 8 ). VF-1: an end that
			// is already closer is left where it was authored, never pushed out at entry
			const idVec3 n = base.lightTarget / targetLength;
			const float startDepth = base.lightStart * n;
			const float endDepth = base.lightEnd * n;
			if( endDepth > 1e-3f )
			{
				sz = Max( sz, Min( ( Max( startDepth, 8.0f ) + 1.0f ) / endDepth, 1.0f ) );
			}
		}

		// the far plane moves through the reticle; start and the apex stay
		light.lightRight = base.lightRight * sx;
		light.lightUp = base.lightUp * sy;
		light.lightTarget = base.lightTarget * sz;
		if( base.explicitStartEnd )
		{
			light.lightEnd = base.lightEnd * sz;
		}
		light.origin = base.origin;
		return;
	}

	light.lightRadius.Set( base.lightRadius.x * sx, base.lightRadius.y * sy, base.lightRadius.z * sz );
	light.equalRadius = ( light.lightRadius.x == light.lightRadius.y && light.lightRadius.y == light.lightRadius.z );

	if( base.emitter.enabled && base.lightType == LIGHT_POINT )
	{
		// an emitter's origin is the lamp: the radii scale about the bulb, which stays in its fixture
		light.origin = base.origin;
	}
	else
	{
		// D11 / Q5: the near (-Z) face stays put, so the origin travels half the stretch along the aim
		const idMat3 axis = base.angles.ToMat3();
		light.origin = base.origin + axis[2] * ( base.lightRadius.z * sz - base.lightRadius.z );
	}

	// an emitter's radius is its range
	light.emitter.size = base.emitter.size;
	EmitterRangeEdited( light, EM_Range( base.lightRadius ) );
}

// S10 R / D12: roll about the aim, pitch about the viewer's right, yaw about the frame's up, by
// on-screen effect (mouse right = clockwise seen from behind, mouse up = aim up, wheel up = aim
// left); the signs are the ones that make le_selfTest's three exact checks pass. The axes are the
// frame at modal entry, which AUTO has aligned with the view.
static void ModalRotate( LightInfo& light, const LightInfo& base, float mouseX, float mouseY, float wheel, float rotSens, float rotWheelSens )
{
	const float rollAngle = -mouseX * rotSens;
	const float pitchAngle = mouseY * rotSens;
	const float yawAngle = -wheel * rotWheelSens;

	if( base.lightType != LIGHT_SPOT || base.emitter.enabled )
	{
		// right-handed frames. A point light aims along axis[2], with axis[0] the viewer's left and
		// axis[1] up; an emitter spot's beam is axis[0], with axis[1] left and axis[2] up
		const bool beamIsX = ( base.lightType == LIGHT_SPOT );
		const int aim = beamIsX ? 0 : 2;
		const int left = beamIsX ? 1 : 0;
		const int up = beamIsX ? 2 : 1;

		const idMat3 axis = base.angles.ToMat3();
		const idRotation roll( vec3_origin, axis[aim], rollAngle );
		const idRotation pitch( vec3_origin, -axis[left], pitchAngle );
		const idRotation yaw( vec3_origin, axis[up], yawAngle );

		idMat3 rotated;
		for( int i = 0; i < 3; i++ )
		{
			rotated[i] = yaw * ( pitch * ( roll * axis[i] ) );
		}
		light.angles = rotated.ToAngles();		// U-4
		return;
	}

	// spot: rotate the five vectors inside light space, apex fixed; angles stay
	const float targetLength = base.lightTarget.Length();
	if( targetLength < 1e-3f )
	{
		return;
	}
	const idVec3 n = base.lightTarget / targetLength;
	idVec3 right = base.lightRight - n * ( base.lightRight * n );
	if( right.LengthSqr() < 1e-6f )
	{
		// MA-6: no right vector (zero, or along the target) gives no frame; Normalize would make NaNs
		return;
	}
	right.Normalize();

	// right x n is the frame's up whatever the spot's handedness (it equals up for Doom's default)
	idVec3 up = right.Cross( n );
	up.Normalize();

	const idRotation roll( vec3_origin, n, rollAngle );
	const idRotation pitch( vec3_origin, right, pitchAngle );
	const idRotation yaw( vec3_origin, up, yawAngle );

	light.lightTarget = yaw * ( pitch * ( roll * base.lightTarget ) );
	light.lightRight = yaw * ( pitch * ( roll * base.lightRight ) );
	light.lightUp = yaw * ( pitch * ( roll * base.lightUp ) );
	light.lightStart = yaw * ( pitch * ( roll * base.lightStart ) );
	light.lightEnd = yaw * ( pitch * ( roll * base.lightEnd ) );
}

// S11 T / D13 / Q7: mouse x walks the hue forever, mouse y the intensity, the saturation stays. A white
// or grey light has no hue to walk, so it starts as gold at 25 % saturation: entering T shows the gold
// at once and a cancel restores the white. The two ImGui converters are pure (no context).
static void ModalColor( LightInfo& light, const LightInfo& base, float mouseX, float mouseY, float hueSens, float intSens, float maxIntensity )
{
	float intensity = Max3( base.color.x, base.color.y, base.color.z );
	if( intensity <= 0.0f )
	{
		intensity = 1.0f;
	}

	float h, s, v;
	ImGui::ColorConvertRGBtoHSV( base.color.x / intensity, base.color.y / intensity, base.color.z / intensity, h, s, v );
	if( s < 0.001f )
	{
		h = 0.125f;		// 45 degrees
		s = 0.25f;
	}

	// wrap before ImGui, whose ImFmod keeps the sign of a negative hue
	h = idMath::Frac( h + mouseX * hueSens );
	intensity = idMath::ClampFloat( 0.01f, maxIntensity, intensity * idMath::Exp( -mouseY * intSens ) );

	float r, g, b;
	ImGui::ColorConvertHSVtoRGB( h, s, 1.0f, r, g, b );
	light.color.Set( r * intensity, g * intensity, b * intensity );
}

// ########### easy mode (plan 3.1, plan 3.2, plan 3.6, plan 3.8, plan 3.9) #############

namespace
{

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

} //anon. namespace

static int EasyKeySlot( int keyNum )
{
	for( int i = 0; i < LightEditor::NUM_EASY_KEYS; i++ )
	{
		if( easyKeys[ i ] == keyNum )
		{
			return i;
		}
	}
	return -1;
}

static bool IsModalKey( int keyNum )
{
	return ( keyNum == K_Q || keyNum == K_E || keyNum == K_R || keyNum == K_T );
}

/*
plan 3.2: every SE_KEY, before ImGuiHook::InjectSysEvent's gate. One edge source in both modes: a down
with the latch clear is one press, a down with the latch set is WM_KEYDOWN auto-repeat, an up clears
the latch. The latch is kept whatever the mode; only the queuing depends on it. Returns true to
swallow the event (no binding fires, ImGui never sees it).
*/
bool LightEditor::KeyEvent( int keyNum, bool down )
{
	// TRACK J ( J-d editor, V8 ): Escape, sent here by idCommonLocal::ProcessEvent in place of the pause menu while the
	// panel has a light and the cursor. With a text field or a popup active it is ImGui's ( it ends the field, closes the
	// popup ); otherwise the down is taken and the panel's next frame cancels the light. Its up is never taken: ImGui
	// did not see that down, and an up without one changes nothing there
	if( keyNum == K_ESCAPE )
	{
		if( down && !EasyModeActive() && isShown && !panelWantsText && !panelPopupOpen )
		{
			if( lightEntity != NULL )
			{
				escapePressed = true;
			}
			else
			{
				// no light to cancel ( ConfirmClose showed the panel, or the light was removed ): the mouse goes back to the game
				isShown = false;
				SetReleaseToolMouse( false );
			}
			return true;
		}
		return false;
	}

	const int slot = EasyKeySlot( keyNum );
	if( slot < 0 )
	{
		return false;
	}

	// WP-LE1 runtime check: do mouse buttons or the wheel reach SE_KEY twice under DirectInput?
	if( le_logInput.GetBool() && editorOpen && ( keyNum == K_MOUSE1 || keyNum == K_MOUSE2 || keyNum == K_MWHEELUP || keyNum == K_MWHEELDOWN ) )
	{
		common->Printf( "le_logInput: frame %d %s %s\n", idLib::frameNumber, idKeyInput::KeyNumToString( ( keyNum_t )keyNum ), down ? "down" : "up" );
	}

	if( !down )
	{
		// an up is taken exactly when its down was, so ImGui never sees half a press
		const bool swallow = keySwallowed[ slot ];
		keyLatched[ slot ] = false;
		keySwallowed[ slot ] = false;
		return swallow;
	}

	if( keyLatched[ slot ] )
	{
		return keySwallowed[ slot ];
	}
	keyLatched[ slot ] = true;

	// D39: F and H belong to the tool in both modes, the rest only in easy mode
	bool own = editorOpen && ( easyMode || keyNum == K_F || keyNum == K_H );
	if( own && !easyMode && ImGuiHook::IsInitialized() && ImGui::GetIO().WantTextInput )
	{
		// silent while typing: in a focused text field F and H are letters
		own = false;
	}
	keySwallowed[ slot ] = own;

	// a full queue drops the newest press (idStaticList::Append asserts when full, so test first)
	if( own && pressQueue.Num() < pressQueue.Max() )
	{
		pressQueue.Append( keyNum );
	}
	return own;
}

/*
the frame between the light's spawn dict pose and the world, read as idLight::UpdateChangeableSpawnArgs
derives the entity frame from the same dict; nowOrigin and nowAxis are the entity's physics pose.
A light without light_origin gets the identity: its entity frame comes from "angles", the key the
editor writes the light's own rotation to, so E would follow every edit (RV-G4-04). Unbound it is the
identity anyway; bound, the light is aimed in its stored space, which is right while the bind master
is at its spawn pose. Pure, so le_selfTest can call it with no entity
*/
static void LightStoredFrameFromDict( const idDict& args, const idVec3& nowOrigin, const idMat3& nowAxis, LightStoredFrame& frame )
{
	frame.Identity();

	if( args.FindKey( "light_origin" ) == NULL )
	{
		return;
	}

	idVec3 entOrigin;
	idMat3 entAxis;
	args.GetVector( "origin", "0 0 0", entOrigin );
	if( args.GetString( "model" )[0] != '\0' )
	{
		// only entities with a model have origin brushes (BRUSH_ORIGIN_KEY of the game)
		entOrigin += args.GetVector( "__brushOrigin", "0 0 0" );
	}

	if( !args.GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", entAxis ) )
	{
		idAngles entAngles;

		entAxis.Identity();
		if( args.GetAngles( "angles", "0 0 0", entAngles ) )
		{
			if( entAngles.pitch != 0.0f || entAngles.yaw != 0.0f || entAngles.roll != 0.0f )
			{
				entAxis = entAngles.ToMat3();
			}
		}
		else
		{
			const float angle = args.GetFloat( "angle" );
			if( angle != 0.0f )
			{
				entAxis = idAngles( 0.0f, angle, 0.0f ).ToMat3();
			}
		}
	}

	frame.storedOrigin = entOrigin;
	frame.worldOrigin = nowOrigin;
	frame.axis = entAxis.Transpose() * nowAxis;
}

// the same for a live light entity: its spawn args and its physics pose now
static void LightStoredFrameOf( idEntity* light, LightStoredFrame& frame )
{
	frame.Identity();

	const idDict* args = gameEdit->EntityGetSpawnArgs( light );
	if( args == NULL )
	{
		return;
	}

	idVec3 nowOrigin;
	idMat3 nowAxis;
	gameEdit->EntityGetOrigin( light, nowOrigin );
	gameEdit->EntityGetAxis( light, nowAxis );
	LightStoredFrameFromDict( *args, nowOrigin, nowAxis, frame );
}

/*
plan 3.9: once per frame from the top of idCommonLocal::Draw's map-spawned branch, before the scene is
drawn. Consumes the presses in order, runs the state machine and applies the preview through the
panel's own TempApplyChanges when cur changed. No ImGui frame or draw call.
*/
void LightEditor::RunFrame()
{
	// Draw() also runs from UpdateScreen and StartWipe
	if( !editorOpen || idLib::frameNumber == lastRunFrame )
	{
		return;
	}

	// D27: a skipped frame (the Esc shell, a wipe, a load) drops what piled up meanwhile
	const bool resumed = ( idLib::frameNumber != lastRunFrame + 1 );
	lastRunFrame = idLib::frameNumber;

	// the engine's key table sees every SE_KEY, also those the console or a menu ate
	for( int i = 0; i < NUM_EASY_KEYS; i++ )
	{
		if( keyLatched[ i ] && !idKeyInput::IsDown( easyKeys[ i ] ) )
		{
			keyLatched[ i ] = false;
		}
	}

	int mouseX, mouseY, mouseButton;
	bool mouseDown;
	usercmdGen->MouseState( &mouseX, &mouseY, &mouseButton, &mouseDown );
	if( resumed )
	{
		pressQueue.Clear();
		lastMouseX = mouseX;
		lastMouseY = mouseY;
	}
	if( easyMode && easyState == EASY_MODAL && !console->Active() && !common->Dialog().IsDialogActive() )
	{
		modalX += mouseX - lastMouseX;
		modalY += mouseY - lastMouseY;
	}
	lastMouseX = mouseX;
	lastMouseY = mouseY;

	// presses that write cur (undo, cancel) raise applyPending themselves
	for( int i = 0; i < pressQueue.Num(); i++ )
	{
		if( !HandlePress( pressQueue[ i ] ) )
		{
			break;
		}
	}
	pressQueue.Clear();

	lastAimHit = false;
	if( easyMode && lightEntity != NULL )
	{
		// AUTO and the modals recompute the pose every frame; only a frame whose result differs has
		// written anything, so a still view applies nothing (no sound restart while you look)
		LightPose before;
		before.Capture( cur );
		const LightInfo frameStart = cur;		// TRACK J ( J-d editor, V4 ): for PanelGuardEdits below

		if( easyState == EASY_AUTO )
		{
			// D8: the light's own clip model is out of this one trace, so a fixture never catches the aim
			idVec3 hitNormal;
			lastAimHit = gameEdit->PlayerTraceFromEye( le_traceDist.GetFloat(), lightEntity, lastAim, hitNormal );

			// S3: on a miss nothing moves this frame; a point light holds anyway (D46), the trace only
			// feeds the reticle. TRACK J ( J-d editor ): a sun takes the view direction and never the aim point, so it
			// follows on a miss too: looking at the open sky, where a sun is aimed from, no longer freezes it
			if( cur.lightType == LIGHT_SUN || ( lastAimHit && cur.lightType != LIGHT_POINT ) )
			{
				if( cur.emitter.enabled && cur.lightType == LIGHT_SPOT )
				{
					// the aim is a world point; a light_origin light on a moved entity stores its pose in the
					// dict's space. The frame is taken once per AUTO entry, before AUTO writes anything, and
					// kept: read back every frame it would follow the rotation AUTO writes (RV-G4-04)
					if( !autoBase.haveStoredFrame )
					{
						LightStoredFrameOf( lightEntity, autoBase.storedFrame );
						autoBase.haveStoredFrame = true;
					}
					AutoAimEmitterSpot( cur, autoBase, lastAim );
				}
				else
				{
					// PlayerGetRenderView dereferences the local player unchecked
					renderView_t view;
					const bool haveView = ( cur.lightType == LIGHT_SUN && gameEdit->PlayerIsValid() && gameEdit->PlayerGetRenderView( view ) );
					AutoAimLight( cur, autoBase, lastAim, haveView ? &view.viewaxis[0] : NULL );
				}
			}
		}
		else if( easyState == EASY_MODAL )
		{
			// D17: a pure function of modalBase and the counts since modal entry, no integration
			const float mouseX = ( float )modalX;
			const float mouseY = ( float )modalY;
			const float wheel = ( float )modalWheel;
			switch( modalKey )
			{
				case K_Q:
					ModalScale( cur, modalBase, mouseX, le_scaleSens.GetFloat() );
					break;
				case K_E:
					ModalStretch( cur, modalBase, mouseX, mouseY, wheel, le_scaleSens.GetFloat(), le_wheelSens.GetFloat() );
					break;
				case K_R:
					ModalRotate( cur, modalBase, mouseX, mouseY, wheel, le_rotSens.GetFloat(), le_rotWheelSens.GetFloat() );
					break;
				case K_T:
					ModalColor( cur, modalBase, mouseX, mouseY, le_hueSens.GetFloat(), le_intSens.GetFloat(), le_maxIntensity.GetFloat() );
					// under auto range an emitter's range follows its intensity
					EmitterReachChanged( cur );
					break;
				default:
					break;
			}
		}

		// TRACK J ( J-d editor, V4 ): what the panel's edits may not leave on a light, a gesture may not either: Q and E
		// scaled a texture light's radius below 1 ( written "0 0 0" ) and a spot's vectors to nothing
		PanelGuardEdits( cur, frameStart );

		LightPose after;
		after.Capture( cur );
		if( memcmp( &before, &after, sizeof( before ) ) != 0 )
		{
			applyPending = true;
		}
	}

	// ST-3: the panel's rule, apply only what was written; TempApplyChanges clears the flag
	if( applyPending )
	{
		TempApplyChanges();
	}
}

/*
plan 3.1: one counted press. Returns false when the rest of this frame's presses must be dropped
(a mode switch: F, or RMB out of easy mode).
*/
bool LightEditor::HandlePress( int key )
{
	// UI-5: any press ends the "nothing selected" hint
	hintUntilFrame = 0;

	if( key == K_H )
	{
		le_showLegend.SetBool( !le_showLegend.GetBool() );
		return true;
	}

	if( key == K_F )
	{
		SwitchMode();
		return false;
	}

	// advanced mode queues only F and H
	if( !easyMode )
	{
		return true;
	}

	// D49: Enter saves the light to the .map (with the panel's own save, the only writers). A modal
	// ends first, keeping its result as a checkpoint as LMB does. On success the saved shape gives
	// AUTO its new endpoint dimensions and AUTO resumes; on any failure (no locator, refused file,
	// skipped block, short write) the state stays, a checkpoint keeps its undo, the warning shows,
	// and Enter again retries
	if( key == K_ENTER || key == K_KP_ENTER )
	{
		if( easyState == EASY_MODAL )
		{
			TakeCheckpoint( modalEntry );
			easyState = EASY_CHECKPOINT;
		}
		if( easyState != EASY_NONE && SaveChanges( true, true ) )
		{
			checkpointUndo.Defaults();
			checkpointEmit.Clear();
			AutoCaptureBase( cur, autoBase );
			easyState = EASY_AUTO;
		}
		return true;
	}

	switch( easyState )
	{
		case EASY_NONE:
			if( key == K_MOUSE1 )
			{
				// D30 / D4: AUTO only if LightEditorInit ran during the call; its return value only says
				// the click was consumed (it is true inside SelectEntity's 300 ms debounce)
				gameEdit->EditEntitySelectFromView();
				if( lightEntity != NULL )
				{
					easyState = EASY_AUTO;
				}
				else
				{
					// UI-5: a miss, a non-light or the debounce: say so instead of staying silent
					hintText = "nothing selected: aim at a light's volume (r_showLights 3) and press LMB";
					hintUntilFrame = idLib::frameNumber + 90;
				}
			}
			else if( key == K_MOUSE2 )
			{
				// S4: back out of easy mode to the state editLights opened in (nothing shown, the
				// game's mouse, lights pickable); the editor stays open, only the command closes it
				SwitchMode();
				return false;
			}
			break;

		case EASY_AUTO:
			if( key == K_MOUSE1 )
			{
				// S5: freeze; nothing is applied, cur stays
				TakeCheckpoint( cur );
				easyState = EASY_CHECKPOINT;
			}
			else if( key == K_MOUSE2 )
			{
				// S4 / D7: revert, deselect, and back out of easy mode as from NONE
				Deselect( false );
				SwitchMode();
				return false;
			}
			else if( IsModalKey( key ) )
			{
				EnterModal( key );
			}
			break;

		case EASY_CHECKPOINT:
			if( key == K_MOUSE1 )
			{
				// D49: LMB releases the checkpoint (Enter saves): cur kept, and its shape gives AUTO
				// its new endpoint dimensions
				checkpointUndo.Defaults();
				checkpointEmit.Clear();
				AutoCaptureBase( cur, autoBase );
				easyState = EASY_AUTO;
			}
			else if( key == K_MOUSE2 )
			{
				// D7: undo the checkpoint; AUTO resumes from the state the checkpoint was made from
				UndoCheckpoint();
				checkpointEmit.Clear();
				easyState = EASY_AUTO;
			}
			// S8: Q, E, R and T do nothing here
			break;

		case EASY_MODAL:
			if( key == K_MOUSE1 )
			{
				TakeCheckpoint( modalEntry );
				easyState = EASY_CHECKPOINT;
			}
			else if( key == K_MOUSE2 || key == modalKey )
			{
				// U-2: the same key again, or RMB, cancels exactly (D17), to the light as the gesture found
				// it: before ModalAlignSphere or ModalLevelSpotRoll touched it (G0 9, DP-E3-02)
				cur = modalEntry;
				applyPending = true;
				easyState = EASY_AUTO;
			}
			else if( key == K_MWHEELUP || key == K_MWHEELDOWN )
			{
				modalWheel += ( key == K_MWHEELUP ) ? 1 : -1;
			}
			// another modal key is ignored: one modalBase at a time keeps the undo exact
			break;
	}

	return true;
}

// E2's entry (LMB in AUTO or in a gesture, Enter in a gesture): the light to come back to, with the emit
// keys it has then (RV-C-ET-01), because F may open the panel and its tabs while the checkpoint stands
void LightEditor::TakeCheckpoint( const LightInfo& undo )
{
	checkpointUndo = undo;
	checkpointEmit.Clear();
	if( lightEntity != NULL )
	{
		CheckpointKeys( *gameEdit->EntityGetSpawnArgs( lightEntity ), undo, checkpointEmit );
	}
}

// RMB on a checkpoint: the light as it was, its kind included. Applied here as Cancel applies, since
// TempApplyChanges writes only what ToDict writes and would leave an emitter "1"
void LightEditor::UndoCheckpoint()
{
	cur = checkpointUndo;
	applyPending = false;
	if( lightEntity != NULL )
	{
		idDict d;
		CheckpointUndoDict( cur, *gameEdit->EntityGetSpawnArgs( lightEntity ), checkpointEmit, d );
		gameEdit->EntityChangeSpawnArgs( lightEntity, &d );
		gameEdit->EntityUpdateChangeableSpawnArgs( lightEntity, NULL );
		entityTouched = true;
	}
	// TRACK J ( J-d editor, C6 ): the panel's combos follow the light that came back
	SelectCurrentTexture();
	currentStyleIndex = ( cur.lightStyle >= 0 && cur.lightStyle < styleNames.Num() ) ? cur.lightStyle + 1 : 0;
}

// S6: F in both directions, and RMB out of easy mode (NONE, or AUTO after its deselect)
void LightEditor::SwitchMode()
{
	if( easyMode )
	{
		if( easyState == EASY_MODAL )
		{
			cur = modalEntry;
			applyPending = true;
			easyState = EASY_AUTO;
		}
		easyMode = false;
	}
	else
	{
		easyMode = true;
		if( lightEntity == NULL )
		{
			easyState = EASY_NONE;
		}
		else if( easyState == EASY_AUTO )
		{
			// panel edits become AUTO's new endpoint dimensions
			AutoCaptureBase( cur, autoBase );
		}
	}

	// easy mode draws its overlay; advanced mode draws the panel only with a light, else it waits for
	// a pick with the game's mouse, as the editor did before easy mode
	isShown = easyMode || lightEntity != NULL;
	// the panel gets the cursor; easy mode, and advanced mode with no light, keep the grabbed mouse
	SetReleaseToolMouse( !easyMode && lightEntity != NULL );

	// D5: never usercmdGen->Clear() (the grab change runs it already); the key latches stay, the
	// keys are still down. The caller drops the rest of this frame's presses.
	ImGuiHook::ResetInputLatches();

	int mouseButton;
	bool mouseDown;
	usercmdGen->MouseState( &lastMouseX, &lastMouseY, &mouseButton, &mouseDown );
}

// U-2: Q, E, R or T pressed in AUTO
void LightEditor::EnterModal( int key )
{
	// an emitter spot's R works in the light's frame, so its roll is levelled first (in the world, through
	// the frame AUTO took for this entry, else the light's own now)
	LightStoredFrame frame;
	const LightStoredFrame* spotFrame = NULL;
	if( key == K_R && cur.emitter.enabled && cur.lightType == LIGHT_SPOT && lightEntity != NULL )
	{
		if( autoBase.haveStoredFrame )
		{
			frame = autoBase.storedFrame;
		}
		else
		{
			LightStoredFrameOf( lightEntity, frame );
		}
		spotFrame = &frame;
	}

	if( ModalPrepareEntry( cur, modalEntry, autoBase, lastAimHit, lastAim, spotFrame ) )
	{
		applyPending = true;
	}

	modalKey = key;
	modalBase = cur;
	modalX = 0;
	modalY = 0;
	modalWheel = 0;
	easyState = EASY_MODAL;

	// the mouse reference was re-based before this frame's presses ran
}

// D30: the one deselect routine of Apply, Cancel, RMB in AUTO and the editLights off path
bool LightEditor::Deselect( bool commit )
{
	if( commit )
	{
		// D48: Apply is the original editor's in-memory commit, written by the panel's save; a commit
		// that cannot be located keeps the light selected and the warning says why
		if( !SaveChanges( false, false ) )
		{
			return false;
		}
	}
	else
	{
		CancelChanges();
	}

	gameEdit->ClearEntitySelection();
	Reset();
	entityName.Clear();
	easyState = EASY_NONE;
	checkpointEmit.Clear();
	return true;
}

// plan 3.8: editLights on
void LightEditor::Open()
{
	// D48: opened again while open never writes; it says what it drops
	if( editorOpen )
	{
		WarnUnsavedApplies();
	}

	editorOpen = true;
	hintUntilFrame = 0;
	// le_startEasy picks the opening mode; F switches either way (S6). Advanced mode starts as the
	// editor did before easy mode: nothing shown and the game's mouse, until a pick (LightEditorInit)
	// shows the panel and releases the cursor
	easyMode = le_startEasy.GetBool();
	isShown = easyMode;
	easyState = EASY_NONE;

	Reset();
	entityName.Clear();

	// TRACK J ( J-d editor, C2 and V3 ): the list of what was applied on this map is kept from the last editLights, without
	// its pending flags; a map shutdown has cleared it ( Close )
	for( int i = 0; i < committed.Num(); i++ )
	{
		committed[ i ].pending = false;
	}
	lastWarning.Clear();
	closeAsked = false;

	// G0 9: a new session; Equilateral shows ticked again for an emitter omni with equal radii
	equilateralUnticked = false;

	// required: the off path never cleared releaseMouse
	SetReleaseToolMouse( false );
	ImGuiHook::ResetInputLatches();

	pressQueue.Clear();
	int mouseButton;
	bool mouseDown;
	usercmdGen->MouseState( &lastMouseX, &lastMouseY, &mouseButton, &mouseDown );
	lastRunFrame = -2;
}

/*
plan 3.8 / D16 / D48: editLights off and map shutdown. Never saves and is idempotent. Pending panel
Applies are dropped after one console warning; that printf is its only engine call (on a quit the
first MapShutdown has already emptied the list, so the second one, after ImGui and the renderer
are gone, prints nothing).
*/
void LightEditor::Close()
{
	WarnUnsavedApplies();

	Reset();
	entityName.Clear();

	// TRACK J ( J-d editor, C2 and V3 ): the pending Applies are dropped, as the warning says. Where each committed light
	// sits in the file ( its origin on disk, a name given in memory only, a new light ) describes the loaded map's
	// in-memory copy, which holds the applied edits, so it lives as long as that copy is in use and no longer:
	// - the mapper's close ( the editLights command, the window's X ) keeps the list for the next editLights. Cmd_EditLights_f
	//   clears EDITOR_LIGHT from com_editors before it calls this, which is how the two closes are told apart;
	// - a map shutdown ( idGameLocal::MapShutdown: EDITOR_LIGHT still set, or the editor not open at all ) clears it. The
	//   .map's time, which phase 2 went by, was wrong both ways: a save from TrenchBroom without a reload dropped a list
	//   that still held, and a reload could keep one that did not.
	// Known limit: a reload of the same, unchanged map keeps the in-memory copy ( idGameLocal::LoadMap parses again only
	// where the file changed ), so a light applied but never saved before that reload is again refused by the save, with
	// its warning, as before phase 2. No engine call here
	const bool mappersClose = editorOpen && ( com_editors & EDITOR_LIGHT ) == 0;
	if( !mappersClose )
	{
		committed.Clear();
	}
	for( int i = 0; i < committed.Num(); i++ )
	{
		committed[ i ].pending = false;
	}
	lastWarning.Clear();

	easyState = EASY_NONE;
	checkpointEmit.Clear();
	easyMode = true;
	isShown = false;
	editorOpen = false;
	pressQueue.Clear();

	SetReleaseToolMouse( false );
}

/*
D32: from idGameLocal::UnregisterEntity, after ~idLight has run. Compares and assigns only; it also
fires during the second MapShutdown of a quit and for MP predicted entities.
*/
void LightEditor::EntityRemoved( idEntity* ent )
{
	if( ent == NULL || ent != lightEntity )
	{
		return;
	}

	// a light created in this session and removed again is not appended to the file (its pending
	// Apply, if any, goes with it)
	const int commitNum = entityNameFromDict ? FindCommit( entityName ) : -1;
	if( commitNum >= 0 && committed[ commitNum ].isNew )
	{
		committed.RemoveIndex( commitNum );
	}

	Reset();
	entityName.Clear();
	easyState = EASY_NONE;

	// the checkpoint and the modal snapshot belonged to the removed light
	checkpointUndo.Defaults();
	checkpointEmit.Clear();
	modalBase.Defaults();
	modalEntry.Defaults();
	modalKey = 0;
	modalX = 0;
	modalY = 0;
	modalWheel = 0;
}

// plan 3.6: drawn in Draw() (the ImGui pass), never in RunFrame
void LightEditor::DrawEasyOverlay()
{
	ImGuiIO& io = ImGui::GetIO();

	const char* stateText = "NONE";
	ImU32 reticleColor = IM_COL32( 255, 255, 255, 255 );
	switch( easyState )
	{
		case EASY_NONE:
			break;
		case EASY_AUTO:
			// D46: a point light holds where it is; spots and suns follow the aim
			stateText = ( cur.lightType == LIGHT_POINT ) ? "HOLD (LMB checkpoints, ENTER saves)" : "AUTO (LMB checkpoints, ENTER saves)";
			reticleColor = lastAimHit ? IM_COL32( 64, 255, 64, 255 ) : IM_COL32( 128, 128, 128, 255 );
			break;
		case EASY_CHECKPOINT:
			stateText = "CHECKPOINT (ENTER saves, LMB releases, RMB undoes)";
			reticleColor = IM_COL32( 64, 255, 255, 255 );
			break;
		case EASY_MODAL:
			reticleColor = IM_COL32( 255, 160, 0, 255 );
			switch( modalKey )
			{
				case K_Q:
					stateText = "Q: scaling (Q again or RMB cancels, LMB checkpoints, ENTER saves)";
					break;
				case K_E:
					stateText = "E: stretching (E again or RMB cancels, LMB checkpoints, ENTER saves)";
					break;
				case K_R:
					stateText = "R: rotating (R again or RMB cancels, LMB checkpoints, ENTER saves)";
					break;
				default:
					stateText = "T: colour (T again or RMB cancels, LMB checkpoints, ENTER saves)";
					break;
			}
			break;
	}

	// NoInputs is load-bearing: io.MouseDown is fed from the key state even without ImGui input
	ImGui::SetNextWindowPos( ImVec2( 10.0f, 10.0f ) );
	ImGui::Begin( "##lightEditorEasy", NULL, ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings );

	// UI-5 / D48: a transient note ("saved <name>", "nothing selected ...") replaces the subject
	const char* subject = "aim at a light and press LMB";
	if( idLib::frameNumber < hintUntilFrame )
	{
		subject = hintText.c_str();
	}
	else if( lightEntity != NULL )
	{
		subject = entityName.c_str();
	}
	ImGui::Text( "Light editor - EASY | %s | %s%s", stateText, subject, le_showLegend.GetBool() ? "" : "  H: legend" );

	if( lightEntity != NULL )
	{
		static const char* falloffNames[] = { "inverse square", "linear", "smooth", "exponential", "inverse square clamped" };
		const int falloff = idMath::ClampInt( 0, IM_ARRAYSIZE( falloffNames ) - 1, cur.emitter.falloff );
		const char* autoText = cur.autoRange ? ", auto range" : "";
		if( cur.emitter.enabled && cur.lightType == LIGHT_SPOT )
		{
			ImGui::Text( "emitter spot: range %.0f, cone %.0f x %.0f, %s, size %.0f%s", EM_Range( cur.lightRadius ), cur.emitter.coneH, cur.emitter.coneV, falloffNames[ falloff ], cur.emitter.size, autoText );
		}
		else if( cur.emitter.enabled && cur.lightType == LIGHT_POINT )
		{
			ImGui::Text( "emitter omni: range %.0f, %s, size %.0f%s", EM_Range( cur.lightRadius ), falloffNames[ falloff ], cur.emitter.size, autoText );
		}
		else if( cur.emitter.enabled )
		{
			ImGui::TextUnformatted( "emitter sun" );
		}
		else if( cur.pictureEmitter )
		{
			// TRACK J ( WP-J26 ): an emitter drawn as its texture light
			ImGui::TextUnformatted( ( cur.lightType == LIGHT_SPOT ) ? "emitter spot ( picture )" : ( cur.lightType == LIGHT_SUN ) ? "emitter sun ( picture )" : "emitter point ( picture )" );
		}
		else
		{
			// TRACK J ( J-d editor, rough edges ): which of the three it is
			ImGui::TextUnformatted( ( cur.lightType == LIGHT_SPOT ) ? "texture spot" : ( cur.lightType == LIGHT_SUN ) ? "texture sun" : "texture point" );
		}
		// TRACK J ( J-d editor ): where the sun stands, as the panel's sliders show it; in AUTO it follows the view
		if( cur.lightType == LIGHT_SUN )
		{
			float sunAzimuth = SUN_AIM_DEFAULT_AZIMUTH;
			float sunElevation = SUN_AIM_DEFAULT_ELEVATION;
			SunAimFromCenter( SunAimStoredCenter( cur ), sunAzimuth, sunElevation );
			ImGui::Text( "sun aim: azimuth %.1f, elevation %.1f", sunAzimuth, sunElevation );
		}
	}

	if( !lastWarning.IsEmpty() )
	{
		ImGui::TextColored( ImVec4( 1.0f, 0.75f, 0.2f, 1.0f ), "%s", lastWarning.c_str() );
	}

	// D48: only the panel's save writes panel Applies; leaving drops them
	const int pendingApplies = PendingApplies();
	if( pendingApplies > 0 )
	{
		ImGui::Text( "%d applied in the panel, not saved (F, then Ctrl+S)", pendingApplies );
	}

	if( le_showLegend.GetBool() )
	{
		ImGui::Separator();
		ImGui::TextUnformatted( "LMB  select / checkpoint / release checkpoint" );
		ImGui::TextUnformatted( "ENTER  save the light to the map" );
		ImGui::TextUnformatted( "RMB  back: cancel modal / undo checkpoint / leave easy mode" );
		ImGui::TextUnformatted( "Q    scale (mouse x)                 E    scale X/Y (mouse), Z (wheel)" );
		ImGui::TextUnformatted( "R    rotate Z (mouse x) X (mouse y) Y (wheel)        modal keys toggle; same key or RMB cancels" );
		ImGui::TextUnformatted( "T    hue (mouse x), brightness (mouse y)" );
		ImGui::TextUnformatted( "F    advanced panel                  H    hide this legend" );
	}

	ImGui::End();

	// the reticle: a cross at the screen centre, a circle where AUTO aims
	ImDrawList* drawList = ImGui::GetForegroundDrawList();
	const ImVec2 center( io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f );
	drawList->AddLine( ImVec2( center.x - 6.0f, center.y ), ImVec2( center.x + 6.0f, center.y ), reticleColor, 2.0f );
	drawList->AddLine( ImVec2( center.x, center.y - 6.0f ), ImVec2( center.x, center.y + 6.0f ), reticleColor, 2.0f );

	viewDef_t viewDef;
	if( easyState == EASY_AUTO && lastAimHit && SetupToolView( viewDef ) )
	{
		// V-B20: idLib row-vector matrices, translation at 12..14
		const float* m = viewDef.worldSpace.modelViewMatrix;
		const float* p = viewDef.unjitteredProjectionMatrix;

		float eye[4];
		for( int j = 0; j < 4; j++ )
		{
			eye[ j ] = lastAim.x * m[ j ] + lastAim.y * m[ 4 + j ] + lastAim.z * m[ 8 + j ] + m[ 12 + j ];
		}

		float clip[4];
		for( int j = 0; j < 4; j++ )
		{
			clip[ j ] = eye[ 0 ] * p[ j ] + eye[ 1 ] * p[ 4 + j ] + eye[ 2 ] * p[ 8 + j ] + eye[ 3 ] * p[ 12 + j ];
		}

		if( clip[ 3 ] > 0.0f )
		{
			const float sx = ( 0.5f + 0.5f * clip[ 0 ] / clip[ 3 ] ) * io.DisplaySize.x;
			const float sy = ( 0.5f - 0.5f * clip[ 1 ] / clip[ 3 ] ) * io.DisplaySize.y;
			drawList->AddCircle( ImVec2( sx, sy ), 8.0f, reticleColor, 0, 2.0f );
		}
	}
}

// ########### le_selfTest (D22, D38) #############

//puncho - dev guard (RV2-EA-06, RV2-ET-05): test scaffolding stays out of retail builds, as cm_selfTest's
#if !defined( ID_RETAIL )

namespace
{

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

} //anon. namespace

static LightCommit SelfTestCommit( const char* name, bool isNew, bool writeName, const idVec3& onDiskOrigin, int indexHint )
{
	LightCommit commit;
	commit.entityName = name;
	commit.isNew = isNew;
	commit.writeName = writeName;
	commit.pending = true;
	commit.name = name;
	commit.classname = "light";
	commit.onDiskOrigin = onDiskOrigin;
	commit.indexHint = indexHint;
	return commit;
}

// prints where two texts part, so a FAIL can be read without a debugger
static void SelfTestShowMismatch( const idStr& got, const idStr& want )
{
	int i = 0;
	while( i < got.Length() && i < want.Length() && got[ i ] == want[ i ] )
	{
		i++;
	}
	common->Printf( "     first difference at byte %d: got \"%s\" want \"%s\"\n", i, got.Mid( i, 40 ).c_str(), want.Mid( i, 40 ).c_str() );
}

// WP-LE0b: the splice on a Valve 220 sample in memory
static void SelfTestSplice( LightSelfTest& test )
{
	const char* header = "// Game: Doom 3 BFG\r\n// Format: Doom3 (Valve)\r\n";
	const char* world = "// entity 0\r\n{\r\n\"mapversion\" \"220\"\r\n\"classname\" \"worldspawn\"\r\n// brush 0\r\n{\r\n"
						"( -64 64 0 ) ( -64 -64 0 ) ( -64 -64 -16 ) tb_test/wall [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5 0 0 0\r\n"
						"( 64 -64 0 ) ( 64 64 0 ) ( 64 64 -16 ) tb_test/wall [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5 0 0 0\r\n}\r\n}\r\n";
	const char* group = "// entity 1\r\n{\r\n\"classname\" \"func_group\"\r\n\"_tb_type\" \"_tb_layer\"\r\n\"_tb_name\" \"lights\"\r\n\"_tb_id\" \"2\"\r\n"
						"// brush 0\r\n{\r\n( 0 0 0 ) ( 0 1 0 ) ( 1 0 0 ) tb_test/wall [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5 0 0 0\r\n}\r\n}\r\n";
	const char* named = "// entity 2\r\n{\r\n\"classname\" \"light\"\r\n\"name\" \"light_named\"\r\n\"origin\" \"10 20 30\"\r\n\"_color\" \"1 1 1\"\r\n"
						"\"light_radius\" \"300 300 300\"\r\n\"_tb_layer\" \"2\"\r\n}\r\n";
	const char* namedOut = "// entity 2\r\n{\r\n\"classname\" \"light\"\r\n\"name\" \"light_named\"\r\n\"origin\" \"10 20 30\"\r\n\"_color\" \"0.25 0.5 1\"\r\n"
						   "\"_tb_layer\" \"2\"\r\n\"light_center\" \"0 0 8\"\r\n}\r\n";
	const char* unnamed = "// entity 3\r\n{\r\n\"classname\" \"light\"\r\n\"origin\" \"-100 50 64\"\r\n\"_color\" \"0.5 0.5 0.5\"\r\n\"light_radius\" \"200 200 200\"\r\n}\r\n";
	const char* unnamedOut = "// entity 3\r\n{\r\n\"classname\" \"light\"\r\n\"origin\" \"-100 50 64\"\r\n\"_color\" \"0.1 0.2 0.3\"\r\n\"name\" \"light_7\"\r\n}\r\n";
	const char* commented = "// entity 4\r\n{\r\n\"classname\" \"light\"\r\n\"name\" \"light_commented\"\r\n// a comment inside the block\r\n"
							"// a \"quoted\" { comment\r\n\"origin\" \"256 0 128\"\r\n\"noshadows\" \"0\"\r\n\"_color\" \"1 0 0\"\r\n}\r\n";
	const char* commentedOut = "// entity 4\r\n{\r\n\"classname\" \"light\"\r\n\"name\" \"light_commented\"\r\n// a comment inside the block\r\n"
							   "// a \"quoted\" { comment\r\n\"origin\" \"256 0 128\"\r\n\"_color\" \"0 1 0\"\r\n\"nospecular\" \"1\"\r\n}\r\n";
	const char* memOnly = "// entity 5\r\n{\r\n\"classname\" \"light\"\r\n\"origin\" \"300 300 300\"\r\n\"light_radius\" \"100 100 100\"\r\n\"_color\" \"1 1 1\"\r\n}\r\n";
	const char* memOnlyOut = "// entity 5\r\n{\r\n\"classname\" \"light\"\r\n\"origin\" \"300 300 300\"\r\n\"_color\" \"0.5 0.5 1\"\r\n\"light_center\" \"0 0 16\"\r\n}\r\n";
	const char* moved = "// entity 6\r\n{\r\n\"classname\" \"light\"\r\n\"name\" \"light_moved\"\r\n\"origin\" \"512 512 0\"\r\n}\r\n";
	const char* brushLight = "// entity 7\r\n{\r\n\"classname\" \"light\"\r\n\"name\" \"light_brush\"\r\n\"origin\" \"0 0 0\"\r\n// brush 0\r\n{\r\n"
							 "( 0 0 0 ) ( 0 1 0 ) ( 1 0 0 ) tb_test/wall [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5 0 0 0\r\n}\r\n}\r\n";
	const char* tieA = "// entity 8\r\n{\r\n\"classname\" \"light\"\r\n\"origin\" \"700 0 0\"\r\n\"_color\" \"1 1 1\"\r\n}\r\n";
	const char* tieB = "// entity 9\r\n{\r\n\"classname\" \"light\"\r\n\"origin\" \"700 0 0\"\r\n\"_color\" \"1 1 1\"\r\n}\r\n";
	const char* tieBOut = "// entity 9\r\n{\r\n\"classname\" \"light\"\r\n\"origin\" \"700 0 0\"\r\n\"_color\" \"0 0 1\"\r\n}\r\n";
	const char* player = "// entity 10\r\n{\r\n\"classname\" \"info_player_start\"\r\n\"name\" \"info_player_start_0\"\r\n\"origin\" \"0 0 16\"\r\n}\r\n";
	const char* appended = "{\r\n\"classname\" \"light\"\r\n\"name\" \"light_new\"\r\n\"origin\" \"1 2 3\"\r\n\"_color\" \"1 1 0\"\r\n\"light_radius\" \"64 64 64\"\r\n}\r\n";

	idStr text;
	text += header;
	text += world;
	text += group;
	text += named;
	text += unnamed;
	text += commented;
	text += memOnly;
	text += moved;
	text += brushLight;
	text += tieA;
	text += tieB;
	text += player;

	idStr want;
	want += header;
	want += world;
	want += group;
	want += namedOut;
	want += unnamedOut;
	want += commentedOut;
	want += memOnlyOut;
	want += moved;
	want += brushLight;
	want += tieA;
	want += tieBOut;
	want += player;
	want += appended;

	// one changed key, one new key and one deleted key per light, plus keys that already match
	idList<LightCommit> commits;
	LightCommit& cNamed = commits.Alloc();
	cNamed = SelfTestCommit( "light_named", false, false, idVec3( 10, 20, 30 ), -1 );
	cNamed.dict.Set( "origin", "10 20 30" );
	cNamed.dict.Set( "_color", "0.25 0.5 1" );
	cNamed.dict.Set( "light_radius", "" );
	cNamed.dict.Set( "light_center", "0 0 8" );

	LightCommit& cUnnamed = commits.Alloc();
	cUnnamed = SelfTestCommit( "light_7", false, true, idVec3( -100, 50, 64 ), 3 );
	cUnnamed.dict.Set( "name", "light_7" );
	cUnnamed.dict.Set( "origin", "-100 50 64" );
	cUnnamed.dict.Set( "_color", "0.1 0.2 0.3" );
	cUnnamed.dict.Set( "light_radius", "" );

	LightCommit& cCommented = commits.Alloc();
	cCommented = SelfTestCommit( "light_commented", false, false, idVec3( 256, 0, 128 ), -1 );
	cCommented.dict.Set( "origin", "256 0 128" );
	cCommented.dict.Set( "_color", "0 1 0" );
	cCommented.dict.Set( "noshadows", "" );
	cCommented.dict.Set( "nospecular", "1" );

	LightCommit& cMemOnly = commits.Alloc();
	cMemOnly = SelfTestCommit( "light_mem", false, false, idVec3( 300, 300, 300 ), -1 );
	cMemOnly.dict.Set( "_color", "0.5 0.5 1" );
	cMemOnly.dict.Set( "light_radius", "" );
	cMemOnly.dict.Set( "light_center", "0 0 16" );

	LightCommit& cMoved = commits.Alloc();
	cMoved = SelfTestCommit( "light_moved", false, false, idVec3( 0, 0, 0 ), -1 );
	cMoved.dict.Set( "_color", "0 1 1" );

	LightCommit& cBrush = commits.Alloc();
	cBrush = SelfTestCommit( "light_brush", false, false, idVec3( 0, 0, 0 ), -1 );
	cBrush.dict.Set( "_color", "0 1 1" );

	LightCommit& cTie = commits.Alloc();
	cTie = SelfTestCommit( "light_tie", false, false, idVec3( 700, 0, 0 ), 9 );
	cTie.dict.Set( "_color", "0 0 1" );

	LightCommit& cNew = commits.Alloc();
	cNew = SelfTestCommit( "light_new", true, false, vec3_zero, -1 );
	cNew.dict.Set( "origin", "1 2 3" );
	cNew.dict.Set( "_color", "1 1 0" );
	cNew.dict.Set( "light_radius", "64 64 64" );
	cNew.dict.Set( "light_center", "" );

	idStr out;
	idList<LightSpliceResult> results;
	const int spliced = LightMapSplice( text, commits, out, results );

	const bool same = ( out.Length() == want.Length() && memcmp( out.c_str(), want.c_str(), out.Length() ) == 0 );
	test.Check( same, "splice: byte-identical outside the touched blocks; values replaced in place, \"\" lines removed, new keys before '}', comment and other lines kept in order" );
	if( !same )
	{
		SelfTestShowMismatch( out, want );
	}
	test.Check( spliced == 6, "splice: six of the eight committed lights written" );
	test.Check( results[ 0 ].spliced, "splice: named light located by name and origin" );
	test.Check( results[ 1 ].spliced && results[ 1 ].origin.Compare( idVec3( -100, 50, 64 ) ), "splice: unnamed light found by classname and origin, name written" );
	test.Check( results[ 2 ].spliced && out.Find( "\"origin\" \"256 0 128\"\r\n\"_color\" \"0 1 0\"" ) >= 0, "splice: comment lines kept (one with a quote and a brace), matching-value line untouched" );
	test.Check( results[ 3 ].spliced, "splice: a name in no block with an existing locator falls to the origin match" );
	test.Check( !results[ 4 ].spliced, "splice: named light whose origin moved in the file is skipped with a warning" );
	test.Check( !results[ 5 ].spliced, "splice: block with a nested '{' (brush entity) refused" );
	test.Check( results[ 6 ].spliced, "splice: two candidate blocks, the in-memory index breaks the tie" );
	test.Check( results[ 7 ].spliced && out.Find( appended ) == out.Length() - idStr::Length( appended ), "splice: new light appended as one block at the end" );

	// a second flush of the same commits after step 6 changes nothing
	for( int i = 0; i < commits.Num(); i++ )
	{
		if( results[ i ].spliced )
		{
			commits[ i ].isNew = false;
			commits[ i ].onDiskOrigin = results[ i ].origin;
		}
	}
	idStr again;
	idList<LightSpliceResult> resultsAgain;
	LightMapSplice( out, commits, again, resultsAgain );
	test.Check( again.Length() == out.Length() && memcmp( again.c_str(), out.c_str(), out.Length() ) == 0, "splice: second flush with no change is byte-identical" );

	// D49: Enter writes one light; every other pending light in the list stays as it is
	idStr filteredWant = text;
	filteredWant.Replace( named, namedOut );
	idStr filtered;
	idList<LightSpliceResult> filteredResults;
	const int filteredCount = LightMapSplice( text, commits, filtered, filteredResults, "light_named" );
	bool othersUntouched = true;
	for( int i = 1; i < filteredResults.Num(); i++ )
	{
		if( filteredResults[ i ].spliced )
		{
			othersUntouched = false;
		}
	}
	test.Check( filteredCount == 1 && filteredResults[ 0 ].spliced && othersUntouched && filtered.Cmp( filteredWant ) == 0,
				"splice: a filter on one of several pending lights changes exactly that block" );

	// LF files get LF lines
	idList<LightCommit> lfCommits;
	LightCommit& cLf = lfCommits.Alloc();
	cLf = SelfTestCommit( "a", false, false, vec3_zero, -1 );
	cLf.dict.Set( "k", "v" );
	idStr lfOut;
	LightMapSplice( "{\n\"classname\" \"light\"\n\"name\" \"a\"\n}\n", lfCommits, lfOut, results );
	test.Check( lfOut.Cmp( "{\n\"classname\" \"light\"\n\"name\" \"a\"\n\"k\" \"v\"\n}\n" ) == 0, "splice: inserted lines use the file's line ending" );

	test.Check( LightMapSplice( "{\r\n\"classname\" \"light\"\r\n", lfCommits, lfOut, results ) == -1, "splice: unbalanced text refused" );

	// MA-7 / ST-6: a key whose value is on the next line marks the block, which is refused
	const idStr brokenText = "{\n\"classname\" \"light\"\n\"name\" \"a\"\n\"k\"\n\"old\"\n}\n";
	test.Check( LightMapSplice( brokenText, lfCommits, lfOut, results ) == 0 && !results[ 0 ].spliced && lfOut.Cmp( brokenText ) == 0,
				"splice: a block with a key whose value is not on its line is refused" );

	// an empty file has nothing to locate: a new light is warned about, never made the whole file
	idList<LightCommit> newCommits;
	LightCommit& cNewOnly = newCommits.Alloc();
	cNewOnly = SelfTestCommit( "light_new", true, false, vec3_zero, -1 );
	cNewOnly.dict.Set( "origin", "1 2 3" );
	test.Check( LightMapSplice( "", newCommits, lfOut, results ) == 0 && !results[ 0 ].spliced && lfOut.IsEmpty(), "splice: an empty file gets nothing, the new light is warned about" );
}

static bool SelfTestFinite( const idVec3& v )
{
	for( int i = 0; i < 3; i++ )
	{
		if( v[ i ] != v[ i ] || idMath::Fabs( v[ i ] ) > 1e30f )
		{
			return false;
		}
	}
	return true;
}

static bool SelfTestNear( float a, float b, float epsilon )
{
	return idMath::Fabs( a - b ) <= epsilon;
}

// finite and inside the world bounds
static bool SelfTestInWorld( const idVec3& v )
{
	const float limit = ( float )MAX_WORLD_COORD;
	return SelfTestFinite( v ) && idMath::Fabs( v.x ) < limit && idMath::Fabs( v.y ) < limit && idMath::Fabs( v.z ) < limit;
}

// world centre of a spot's bounds with the renderer's depth rules (absent start = ( 0, 0, 0 ),
// absent end = the target, zNear >= 8, zFar >= 16)
static idVec3 SelfTestSpotCenter( const LightInfo& light, float* zNearOut, float* zFarOut )
{
	const idVec3 n = light.lightTarget / light.lightTarget.Length();
	const idVec3 start = light.explicitStartEnd ? light.lightStart : vec3_zero;
	const idVec3 end = light.explicitStartEnd ? light.lightEnd : light.lightTarget;
	const float zNear = Max( start * n, 8.0f );
	const float zFar = Max( end * n, 16.0f );
	if( zNearOut )
	{
		*zNearOut = zNear;
	}
	if( zFarOut )
	{
		*zFarOut = zFar;
	}
	return light.origin + SpotBoundsCenter( light.angles.ToMat3(), light.lightTarget, light.lightRight, light.lightUp, zNear, zFar );
}

static bool SelfTestSamePose( const LightInfo& a, const LightInfo& b )
{
	LightPose pa;
	LightPose pb;
	pa.Capture( a );
	pb.Capture( b );
	return memcmp( &pa, &pb, sizeof( pa ) ) == 0;
}

// WP-LE2: AUTO and the Q, E, R modals on synthetic lights (the cvar defaults as sensitivities)
static void SelfTestGeometry( LightSelfTest& test )
{
	const float scaleSens = 0.004f;
	const float wheelSens = 0.10f;
	const float rotSens = 0.25f;
	const float rotWheelSens = 5.0f;

	// ---- spot AUTO: Doom's default spot (left-handed), turned 30 degrees
	LightInfo spot;
	spot.DefaultProjected();
	spot.origin.Set( 100.0f, 200.0f, 50.0f );
	spot.angles.Set( 0.0f, 30.0f, 0.0f );
	const idMat3 spotAxis = spot.angles.ToMat3();

	LightAutoBase spotBase;
	AutoCaptureBase( spot, spotBase );

	LightInfo spotAuto = spot;
	const idVec3 spotAim = spot.origin + idVec3( 300.0f, 100.0f, -50.0f );
	const float spotL = ( spotAim - spot.origin ).Length();
	const bool spotMoved = AutoAimSpot( spotAuto, spotBase, spotAim );
	const idVec3 sn = spotAuto.lightTarget / spotAuto.lightTarget.Length();

	test.Check( spotMoved && SelfTestNear( spotAuto.lightTarget.Length(), spotL, 1e-2f ), "spot AUTO: |target| = L" );
	test.Check( ( spot.origin + spotAxis * spotAuto.lightTarget ).Compare( spotAim, 1e-2f ), "spot AUTO: the far plane centre is the aim point" );
	test.Check( SelfTestNear( spotAuto.lightRight.Length(), spotBase.farHalfWidth, 1e-3f ) && SelfTestNear( spotAuto.lightUp.Length(), spotBase.farHalfHeight, 1e-3f )
				&& SelfTestNear( spotBase.farHalfWidth, 128.0f, 1e-3f ), "spot AUTO: far half sizes W0 / H0 kept" );
	test.Check( idMath::Fabs( spotAuto.lightRight * sn ) < 1e-3f && idMath::Fabs( spotAuto.lightUp * sn ) < 1e-3f, "spot AUTO: r and u perpendicular to n" );
	const float spotSide = ( spotAuto.lightRight.Cross( spotAuto.lightUp ) * spotAuto.lightTarget > 0.0f ) ? 1.0f : -1.0f;
	test.Check( spotBase.handedness == -1.0f && spotSide == spotBase.handedness, "spot AUTO: handedness preserved" );

	// MA-2 (a): r x n is always left-handed, so a right-handed spot must have its up flipped back
	LightInfo spotRightHanded = spot;
	spotRightHanded.lightUp = -spot.lightUp;
	LightAutoBase spotRightHandedBase;
	AutoCaptureBase( spotRightHanded, spotRightHandedBase );
	AutoAimSpot( spotRightHanded, spotRightHandedBase, spotAim );
	const float rightHandedSide = ( spotRightHanded.lightRight.Cross( spotRightHanded.lightUp ) * spotRightHanded.lightTarget > 0.0f ) ? 1.0f : -1.0f;
	test.Check( spotRightHandedBase.handedness == 1.0f && rightHandedSide == 1.0f, "spot AUTO: a right-handed spot (up negated) keeps h0 = +1" );
	test.Check( spotAuto.origin == spot.origin && spotAuto.angles == spot.angles, "spot AUTO: apex and axis unchanged" );

	LightInfo spotUp = spot;
	LightAutoBase spotUpBase;
	AutoCaptureBase( spot, spotUpBase );
	AutoAimSpot( spotUp, spotUpBase, spot.origin + idVec3( 0.0f, 0.0f, 500.0f ) );
	LightInfo spotDown = spot;
	AutoAimSpot( spotDown, spotUpBase, spot.origin + idVec3( 0.0f, 0.0f, -500.0f ) );
	test.Check( SelfTestFinite( spotUp.lightRight ) && SelfTestFinite( spotUp.lightUp ) && SelfTestFinite( spotDown.lightRight ) && SelfTestFinite( spotDown.lightUp )
				&& SelfTestNear( spotUp.lightRight.Length(), 128.0f, 1e-2f ) && SelfTestNear( spotDown.lightRight.Length(), 128.0f, 1e-2f ),
				"spot AUTO: straight up and straight down give no NaN" );

	LightInfo spotExplicit = spot;
	spotExplicit.explicitStartEnd = true;
	spotExplicit.lightStart.Set( 0.0f, 0.0f, -32.0f );
	spotExplicit.lightEnd = spotExplicit.lightTarget;
	LightAutoBase spotExplicitBase;
	AutoCaptureBase( spotExplicit, spotExplicitBase );
	AutoAimSpot( spotExplicit, spotExplicitBase, spotAim );
	const idVec3 sen = spotExplicit.lightTarget / spotExplicit.lightTarget.Length();
	test.Check( spotExplicit.lightStart.Compare( sen * 32.0f, 1e-3f ) && spotExplicit.lightEnd == spotExplicit.lightTarget, "spot AUTO: explicit start = n * min( zNear0, L / 2 ), end = target" );

	// ---- point lights hold in AUTO (D46): the dispatch RunFrame uses writes nothing for them
	LightInfo point;
	point.DefaultPoint();
	point.origin.Set( -50.0f, 20.0f, 100.0f );
	LightAutoBase pointBase;
	AutoCaptureBase( point, pointBase );

	LightInfo pointHeld = point;
	const idVec3 pointAim = point.origin + idVec3( 200.0f, -300.0f, 120.0f );
	const idVec3 someView( 0.0f, 1.0f, 0.0f );
	const bool pointWritten = AutoAimLight( pointHeld, pointBase, pointAim, &someView );
	LightInfo spotDispatched = spot;
	LightAutoBase spotDispatchedBase;
	AutoCaptureBase( spot, spotDispatchedBase );
	const bool spotWritten = AutoAimLight( spotDispatched, spotDispatchedBase, spotAim, &someView );
	test.Check( !pointWritten && SelfTestSamePose( pointHeld, point ) && spotWritten && SelfTestSamePose( spotDispatched, spotAuto ),
				"AUTO: a point light holds (D46), a spot still re-aims" );

	// R expects a frame the user has aimed: A[2] on the aim, A[0] horizontal to the viewer's left,
	// right-handed; built here, since AUTO no longer aims point lights
	LightInfo pointAimed = point;
	idVec3 pn = pointAim - point.origin;
	pn.Normalize();
	idMat3 aimFrame;
	aimFrame[2] = pn;
	aimFrame[0] = worldUp.Cross( pn );
	aimFrame[0].Normalize();
	aimFrame[1] = aimFrame[2].Cross( aimFrame[0] );
	pointAimed.angles = aimFrame.ToAngles();
	const idMat3 pa = pointAimed.angles.ToMat3();

	// R4-3: at modal entry a sphere turns its frame to the aim, a shaped point light keeps its own
	LightInfo sphereEntry = point;
	LightAutoBase sphereBase;
	AutoCaptureBase( point, sphereBase );
	const bool sphereAligned = ModalAlignSphere( sphereEntry, sphereBase, pointAim );
	const idMat3 sa = sphereEntry.angles.ToMat3();
	test.Check( sphereAligned && sa[2].Compare( pn, 1e-3f ) && idMath::Fabs( sa[0].z ) < 1e-3f && sa[0].Cross( sa[1] ) * sa[2] > 0.999f,
				"modal entry: a point-light sphere gets axis[2] on the aim, A[0] horizontal, right-handed" );

	LightInfo hotdog = point;
	hotdog.lightRadius.Set( 300.0f, 300.0f, 600.0f );
	hotdog.equalRadius = false;
	hotdog.angles.Set( 10.0f, 40.0f, 0.0f );
	LightInfo hotdogEntry = hotdog;
	const bool hotdogAligned = ModalAlignSphere( hotdogEntry, sphereBase, pointAim );
	test.Check( !hotdogAligned && hotdogEntry.angles == hotdog.angles, "modal entry: a shaped point light (unequal radii) keeps its angles" );

	// ---- sun AUTO
	LightInfo sun;
	sun.DefaultSun();
	LightAutoBase sunBase;
	AutoCaptureBase( sun, sunBase );
	LightInfo sunAuto = sun;
	idVec3 view( 1.0f, 2.0f, -0.5f );
	view.Normalize();
	AutoAimSun( sunAuto, sunBase, view );
	test.Check( sunAuto.lightCenter.Compare( -view * sun.lightCenter.Length(), 1e-3f ) && sunAuto.hasCenter && sunAuto.lightRadius == sun.lightRadius,
				"sun AUTO: lightCenter = -view * |lc0| in world space, box unchanged" );

	// MA-2 (b): a sun without light_center still gets a direction
	LightInfo sunNoCenter = sun;
	sunNoCenter.lightCenter.Zero();
	sunNoCenter.hasCenter = false;
	LightAutoBase sunNoCenterBase;
	AutoCaptureBase( sunNoCenter, sunNoCenterBase );
	AutoAimSun( sunNoCenter, sunNoCenterBase, view );
	test.Check( sunNoCenter.lightCenter.Compare( -view, 1e-4f ) && sunNoCenter.hasCenter, "sun AUTO: a sun without light_center gets |lightCenter| = 1 along -view" );

	// ---- Q
	float zNearBefore, zFarBefore, zNearNeutral, zFarNeutral;
	const idVec3 centerBefore = SelfTestSpotCenter( spot, &zNearBefore, &zFarBefore );

	LightInfo spotNeutral = spot;
	ModalScale( spotNeutral, spot, 0.0f, scaleSens );
	const idVec3 centerNeutral = SelfTestSpotCenter( spotNeutral, &zNearNeutral, &zFarNeutral );
	test.Check( spotNeutral.explicitStartEnd && centerNeutral.Compare( centerBefore, 1e-3f ) && SelfTestNear( zNearNeutral, zNearBefore, 1e-3f ) && SelfTestNear( zFarNeutral, zFarBefore, 1e-3f ),
				"Q spot: implicit start/end made explicit render-neutrally" );

	LightInfo spotScaled = spot;
	const float s = idMath::Exp( 100.0f * scaleSens );
	ModalScale( spotScaled, spot, 100.0f, scaleSens );
	const idVec3 n0 = spot.lightTarget / spot.lightTarget.Length();
	test.Check( ( SelfTestSpotCenter( spotScaled, NULL, NULL ) - centerBefore ).Length() < 0.01f, "Q spot: world bounds centre invariant to 0.01" );

	// a frustum not aligned with its light's axes, on a pitched and rolled light: a local-space
	// bounds centre would drift here, the world one does not
	LightInfo spotTilted = spotAuto;
	spotTilted.angles.Set( 20.0f, 30.0f, 10.0f );
	const idVec3 tiltedBefore = SelfTestSpotCenter( spotTilted, NULL, NULL );
	LightInfo tiltedScaled = spotTilted;
	ModalScale( tiltedScaled, spotTilted, 150.0f, scaleSens );
	test.Check( ( SelfTestSpotCenter( tiltedScaled, NULL, NULL ) - tiltedBefore ).Length() < 0.01f, "Q spot: centre invariant for a skewed frustum on a pitched and rolled light" );
	test.Check( spotScaled.lightTarget.Compare( spot.lightTarget * s, 1e-3f ) && spotScaled.lightRight.Compare( spot.lightRight * s, 1e-3f ) && spotScaled.lightUp.Compare( spot.lightUp * s, 1e-3f )
				&& spotScaled.lightStart.Compare( n0 * 8.0f * s, 1e-3f ) && spotScaled.lightEnd.Compare( spot.lightTarget * s, 1e-3f ), "Q spot: the five vectors scaled by s" );

	LightInfo pointScaled = point;
	ModalScale( pointScaled, point, 100.0f, scaleSens );
	test.Check( pointScaled.lightRadius.Compare( point.lightRadius * s, 1e-3f ) && pointScaled.origin == point.origin, "Q point: radius r0 * s, origin fixed" );

	// MA-1: mouse left shrinks an implicit-start spot; the near plane stays pinned at the renderer's 8
	LightInfo spotShrunk = spot;
	const float sLeft = idMath::Exp( -100.0f * scaleSens );
	ModalScale( spotShrunk, spot, -100.0f, scaleSens );
	test.Check( spotShrunk.lightTarget.Compare( spot.lightTarget * sLeft, 1e-3f ) && spotShrunk.lightStart.Compare( n0 * 8.0f, 1e-3f )
				&& ( SelfTestSpotCenter( spotShrunk, NULL, NULL ) - centerBefore ).Length() < 0.01f, "Q spot: mouse left (s < 1) shrinks an implicit-start spot, near plane at 8, centre kept" );

	// an explicit start at depth 2 (the renderer reads 8) on the skewed, tilted spot: entering Q
	// renders the identical light, and scaling down keeps the world centre
	LightInfo spotShallow = spotTilted;
	const idVec3 nt = spotTilted.lightTarget / spotTilted.lightTarget.Length();
	spotShallow.explicitStartEnd = true;
	spotShallow.lightStart = nt * 2.0f;
	spotShallow.lightEnd = spotShallow.lightTarget;
	float zNearShallow, zFarShallow, zNearEntry, zFarEntry;
	const idVec3 shallowBefore = SelfTestSpotCenter( spotShallow, &zNearShallow, &zFarShallow );
	LightInfo shallowEntry = spotShallow;
	ModalScale( shallowEntry, spotShallow, 0.0f, scaleSens );
	const idVec3 shallowAtEntry = SelfTestSpotCenter( shallowEntry, &zNearEntry, &zFarEntry );
	test.Check( shallowEntry.origin.Compare( spotShallow.origin, 1e-4f ) && shallowEntry.lightTarget.Compare( spotShallow.lightTarget, 1e-4f )
				&& shallowEntry.lightRight.Compare( spotShallow.lightRight, 1e-4f ) && shallowEntry.lightUp.Compare( spotShallow.lightUp, 1e-4f )
				&& SelfTestNear( zNearEntry, zNearShallow, 1e-3f ) && SelfTestNear( zFarEntry, zFarShallow, 1e-3f ) && shallowAtEntry.Compare( shallowBefore, 1e-3f ),
				"Q spot: explicit start at depth 2, entering Q (s = 1) renders the identical light" );
	LightInfo shallowScaled = spotShallow;
	ModalScale( shallowScaled, spotShallow, -80.0f, scaleSens );
	test.Check( ( SelfTestSpotCenter( shallowScaled, NULL, NULL ) - shallowBefore ).Length() < 0.01f && shallowScaled.lightTarget.Length() < spotShallow.lightTarget.Length(),
				"Q spot: explicit start at depth 2, scaling down keeps the world centre" );

	// VF-1: a far plane the renderer already holds at 16 (end depth 10, start depth 9.5): entering
	// Q (s = 1) or E (no counts) renders the identical light
	LightInfo spotShort = spot;
	spotShort.explicitStartEnd = true;
	spotShort.lightStart = n0 * 9.5f;
	spotShort.lightEnd = n0 * 10.0f;
	float zNearShort, zFarShort, zNearQ, zFarQ;
	const idVec3 shortBefore = SelfTestSpotCenter( spotShort, &zNearShort, &zFarShort );
	LightInfo shortQ = spotShort;
	ModalScale( shortQ, spotShort, 0.0f, scaleSens );
	const idVec3 shortAfterQ = SelfTestSpotCenter( shortQ, &zNearQ, &zFarQ );
	LightInfo shortE = spotShort;
	ModalStretch( shortE, spotShort, 0.0f, 0.0f, 0.0f, scaleSens, wheelSens );
	test.Check( shortQ.origin.Compare( spotShort.origin, 1e-4f ) && shortQ.lightTarget.Compare( spotShort.lightTarget, 1e-4f ) && shortQ.lightEnd.Compare( spotShort.lightEnd, 1e-4f )
				&& shortQ.lightStart.Compare( spotShort.lightStart, 1e-4f ) && shortAfterQ.Compare( shortBefore, 1e-3f ) && SelfTestNear( zNearQ, zNearShort, 1e-3f )
				&& SelfTestNear( zFarQ, zFarShort, 1e-3f ) && SelfTestSamePose( shortE, spotShort ), "Q and E: an explicit spot with end depth 10 renders the identical light on entry" );

	// ---- E
	const float sx = idMath::Exp( 50.0f * scaleSens );
	const float sy = idMath::Exp( 30.0f * scaleSens );
	const float sz = idMath::Exp( 3.0f * wheelSens );

	LightInfo spotStretched = spot;
	ModalStretch( spotStretched, spot, 50.0f, -30.0f, 3.0f, scaleSens, wheelSens );
	test.Check( spotStretched.lightRight.Compare( spot.lightRight * sx, 1e-3f ) && spotStretched.lightUp.Compare( spot.lightUp * sy, 1e-3f )
				&& spotStretched.lightTarget.Compare( spot.lightTarget * sz, 1e-3f ) && spotStretched.origin == spot.origin, "E spot: per-axis factors, apex fixed" );

	LightInfo pointTurned = point;
	pointTurned.angles.Set( 10.0f, 40.0f, 0.0f );
	const idMat3 pointTurnedAxis = pointTurned.angles.ToMat3();
	LightInfo pointStretched = pointTurned;
	ModalStretch( pointStretched, pointTurned, 50.0f, -30.0f, 3.0f, scaleSens, wheelSens );
	const idVec3 nearFaceBefore = pointTurned.origin - pointTurnedAxis[2] * pointTurned.lightRadius.z;
	const idVec3 nearFaceAfter = pointStretched.origin - pointTurnedAxis[2] * pointStretched.lightRadius.z;
	test.Check( pointStretched.lightRadius.Compare( idVec3( 300.0f * sx, 300.0f * sy, 300.0f * sz ), 1e-2f ) && !pointStretched.equalRadius
				&& pointStretched.origin.Compare( pointTurned.origin + pointTurnedAxis[2] * ( 300.0f * ( sz - 1.0f ) ), 1e-2f ) && nearFaceAfter.Compare( nearFaceBefore, 1e-2f ),
				"E point: per-axis factors, origin moved r0.z * ( sz - 1 ) along the aim, -Z face fixed" );

	LightInfo sunStretched = sun;
	ModalStretch( sunStretched, sun, 0.0f, 0.0f, 3.0f, scaleSens, wheelSens );
	test.Check( sunStretched.origin.Compare( sun.origin + sun.angles.ToMat3()[2] * ( sun.lightRadius.z * ( sz - 1.0f ) ), 1e-2f ), "E sun: origin moved along the aim like a point light" );

	// MA-2 (c): an explicit spot (start = n * 32, end = target after AUTO)
	LightInfo explicitStretched = spotExplicit;
	ModalStretch( explicitStretched, spotExplicit, 0.0f, 0.0f, 3.0f, scaleSens, wheelSens );
	test.Check( explicitStretched.lightStart == spotExplicit.lightStart && explicitStretched.lightEnd.Compare( spotExplicit.lightEnd * sz, 1e-3f ), "E explicit spot: start kept, end = end0 * sz" );

	// MA-4: wheel far down stops the far plane one unit beyond the near one
	LightInfo explicitSquashed = spotExplicit;
	ModalStretch( explicitSquashed, spotExplicit, 0.0f, 0.0f, -50.0f, scaleSens, wheelSens );
	const idVec3 explicitN = spotExplicit.lightTarget / spotExplicit.lightTarget.Length();
	test.Check( SelfTestNear( explicitSquashed.lightEnd * explicitN, Max( spotExplicit.lightStart * explicitN, 8.0f ) + 1.0f, 1e-2f ), "E explicit spot: wheel down keeps end one unit beyond max( start, 8 )" );

	LightInfo explicitRotated = spotExplicit;
	ModalRotate( explicitRotated, spotExplicit, 60.0f, -40.0f, 1.0f, rotSens, rotWheelSens );
	idVec3 rotatedAim = explicitRotated.lightTarget;
	rotatedAim.Normalize();
	test.Check( explicitRotated.lightStart.Compare( rotatedAim * spotExplicit.lightStart.Length(), 1e-2f ) && explicitRotated.lightEnd.Compare( explicitRotated.lightTarget, 1e-2f )
				&& !explicitRotated.lightTarget.Compare( spotExplicit.lightTarget, 1.0f ), "R explicit spot: start and end turn with the target" );

	// EB-10: a runaway mouse saturates at the clamp, finite and inside the world
	LightInfo pointHuge = point;
	ModalScale( pointHuge, point, 1e6f, scaleSens );
	LightInfo spotHuge = spot;
	ModalScale( spotHuge, spot, 1e6f, scaleSens );
	LightInfo stretchHuge = pointTurned;
	ModalStretch( stretchHuge, pointTurned, 1e6f, -1e6f, 1e6f, scaleSens, wheelSens );
	test.Check( SelfTestInWorld( pointHuge.lightRadius ) && SelfTestInWorld( spotHuge.origin ) && SelfTestInWorld( spotHuge.lightTarget ) && SelfTestInWorld( spotHuge.lightRight )
				&& SelfTestInWorld( spotHuge.lightUp ) && SelfTestInWorld( spotHuge.lightStart ) && SelfTestInWorld( spotHuge.lightEnd )
				&& SelfTestInWorld( stretchHuge.lightRadius ) && SelfTestInWorld( stretchHuge.origin )
				&& pointHuge.lightRadius.Compare( point.lightRadius * 100.0f, 1e-2f ) && spotHuge.lightTarget.Compare( spot.lightTarget * 100.0f, 1e-2f )
				&& stretchHuge.lightRadius.Compare( pointTurned.lightRadius * 100.0f, 1e-2f ), "Q and E: a million counts give finite values inside the world, factor = the clamp (100)" );

	// ---- R, on the aimed point and the AUTO-aligned spot from above
	LightInfo pointRolled = pointAimed;
	ModalRotate( pointRolled, pointAimed, 90.0f / rotSens, 0.0f, 0.0f, rotSens, rotWheelSens );
	test.Check( pointRolled.angles.ToMat3()[0].Compare( pa[1], 1e-3f ), "R point: 90 degree mouse-right roll gives A[0]' = +A[1] (clockwise seen from behind)" );

	LightInfo spotRolled = spotAuto;
	ModalRotate( spotRolled, spotAuto, 90.0f / rotSens, 0.0f, 0.0f, rotSens, rotWheelSens );
	idVec3 rolledRight = spotRolled.lightRight;
	rolledRight.Normalize();
	idVec3 baseUp = spotAuto.lightUp;
	baseUp.Normalize();
	test.Check( rolledRight.Compare( -baseUp, 1e-3f ), "R spot: 90 degree mouse-right roll gives r' = -u" );

	LightInfo pointPitched = pointAimed;
	ModalRotate( pointPitched, pointAimed, 0.0f, -10.0f / rotSens, 0.0f, rotSens, rotWheelSens );
	const idVec3 spotUpLocal = spotAxis.Transpose() * worldUp;
	LightInfo spotPitched = spotAuto;
	ModalRotate( spotPitched, spotAuto, 0.0f, -10.0f / rotSens, 0.0f, rotSens, rotWheelSens );
	idVec3 pitchedAim = spotPitched.lightTarget;
	pitchedAim.Normalize();
	test.Check( pointPitched.angles.ToMat3()[2] * worldUp > pa[2] * worldUp && pitchedAim * spotUpLocal > sn * spotUpLocal, "R: 10 degree mouse-up pitch raises the aim (point and spot)" );

	LightInfo pointYawed = pointAimed;
	ModalRotate( pointYawed, pointAimed, 0.0f, 0.0f, 10.0f / rotWheelSens, rotSens, rotWheelSens );
	LightInfo spotYawed = spotAuto;
	ModalRotate( spotYawed, spotAuto, 0.0f, 0.0f, 10.0f / rotWheelSens, rotSens, rotWheelSens );
	idVec3 yawedAim = spotYawed.lightTarget;
	yawedAim.Normalize();
	idVec3 spotRight = spotAuto.lightRight;
	spotRight.Normalize();
	test.Check( pointYawed.angles.ToMat3()[2] * -pa[0] < pa[2] * -pa[0] && yawedAim * spotRight < sn * spotRight, "R: 10 degree wheel-up yaw turns the aim to the viewer's left (point and spot)" );

	// ---- D17: results depend only on modalBase and the counts (an earlier frame's counts leave no
	// trace); cancel is the assignment cur = modalBase, exact by construction
	LightInfo twice = spot;
	ModalScale( twice, spot, 40.0f, scaleSens );
	ModalScale( twice, spot, 100.0f, scaleSens );
	LightInfo pointTwice = pointAimed;
	ModalRotate( pointTwice, pointAimed, 30.0f, 20.0f, 0.0f, rotSens, rotWheelSens );
	ModalRotate( pointTwice, pointAimed, 120.0f, -60.0f, 1.0f, rotSens, rotWheelSens );
	LightInfo pointOnce = pointAimed;
	ModalRotate( pointOnce, pointAimed, 120.0f, -60.0f, 1.0f, rotSens, rotWheelSens );
	test.Check( SelfTestSamePose( twice, spotScaled ) && SelfTestSamePose( pointTwice, pointOnce ), "modals: Q and R, no per-frame integration" );

	LightInfo stretchTwice = pointTurned;
	ModalStretch( stretchTwice, pointTurned, 20.0f, 10.0f, 1.0f, scaleSens, wheelSens );
	ModalStretch( stretchTwice, pointTurned, 50.0f, -30.0f, 3.0f, scaleSens, wheelSens );
	LightInfo spotStretchTwice = spotExplicit;
	ModalStretch( spotStretchTwice, spotExplicit, -20.0f, 15.0f, -2.0f, scaleSens, wheelSens );
	ModalStretch( spotStretchTwice, spotExplicit, 0.0f, 0.0f, 3.0f, scaleSens, wheelSens );
	test.Check( SelfTestSamePose( stretchTwice, pointStretched ) && SelfTestSamePose( spotStretchTwice, explicitStretched ), "modals: E, no per-frame integration (point and explicit spot)" );
}

// hue, saturation and max( r, g, b ) of a colour, through the same pure ImGui converter
static void SelfTestHsv( const idVec3& color, float& h, float& s, float& intensity )
{
	intensity = Max3( color.x, color.y, color.z );
	float v;
	ImGui::ColorConvertRGBtoHSV( color.x / intensity, color.y / intensity, color.z / intensity, h, s, v );
}

// WP-LE3: the T modal
static void SelfTestColor( LightSelfTest& test )
{
	const float hueSens = 0.0015f;
	const float intSens = 0.004f;
	const float maxIntensity = 8.0f;
	float h, s, intensity;

	LightInfo red;
	red.color.Set( 1.0f, 0.0f, 0.0f );

	LightInfo forward = red;
	ModalColor( forward, red, 1.25f / hueSens, 0.0f, hueSens, intSens, maxIntensity );
	SelfTestHsv( forward.color, h, s, intensity );
	test.Check( SelfTestNear( h, 0.25f, 1e-3f ) && SelfTestNear( s, 1.0f, 1e-3f ), "T: hue wraps forward through 1.0" );

	LightInfo backward = red;
	ModalColor( backward, red, -0.25f / hueSens, 0.0f, hueSens, intSens, maxIntensity );
	SelfTestHsv( backward.color, h, s, intensity );
	test.Check( SelfTestNear( h, 0.75f, 1e-3f ), "T: hue wraps backward through 0" );

	LightInfo bright = red;
	ModalColor( bright, red, 0.0f, -100000.0f, hueSens, intSens, maxIntensity );
	LightInfo dim = red;
	ModalColor( dim, red, 0.0f, 100000.0f, hueSens, intSens, maxIntensity );
	LightInfo up = red;
	ModalColor( up, red, 0.0f, -100.0f, hueSens, intSens, maxIntensity );
	test.Check( SelfTestNear( Max3( bright.color.x, bright.color.y, bright.color.z ), maxIntensity, 1e-3f ) && SelfTestNear( Max3( dim.color.x, dim.color.y, dim.color.z ), 0.01f, 1e-5f )
				&& SelfTestNear( up.color.x, idMath::Exp( 100.0f * intSens ), 1e-3f ), "T: mouse up brightens, intensity clamps to [ 0.01, le_maxIntensity ]" );

	LightInfo white;
	white.color.Set( 1.0f, 1.0f, 1.0f );
	LightInfo gold = white;
	ModalColor( gold, white, 0.0f, 0.0f, hueSens, intSens, maxIntensity );
	SelfTestHsv( gold.color, h, s, intensity );
	test.Check( SelfTestNear( h, 0.125f, 1e-3f ) && SelfTestNear( s, 0.25f, 1e-3f ) && SelfTestNear( intensity, 1.0f, 1e-4f ), "T: a white light starts as gold, hue 0.125 / saturation 0.25" );

	LightInfo goldWalked = white;
	ModalColor( goldWalked, white, 300.0f, 0.0f, hueSens, intSens, maxIntensity );
	SelfTestHsv( goldWalked.color, h, s, intensity );
	test.Check( SelfTestNear( h, 0.125f + 300.0f * hueSens, 1e-3f ) && SelfTestNear( s, 0.25f, 1e-3f ), "T: the white light keeps saturation 0.25 while the hue walks" );

	LightInfo colored;
	colored.color.Set( 2.0f, 1.0f, 0.5f );
	float h0, s0, i0;
	SelfTestHsv( colored.color, h0, s0, i0 );
	LightInfo coloredWalked = colored;
	ModalColor( coloredWalked, colored, 200.0f, 0.0f, hueSens, intSens, maxIntensity );
	SelfTestHsv( coloredWalked.color, h, s, intensity );
	test.Check( SelfTestNear( s, s0, 1e-3f ) && SelfTestNear( intensity, i0, 1e-3f ) && SelfTestNear( h, idMath::Frac( h0 + 200.0f * hueSens ), 1e-3f ),
				"T: a coloured light keeps its own saturation and intensity" );

	// MA-2 (d): the intensity is the largest channel, whichever it is
	LightInfo blue;
	blue.color.Set( 0.2f, 0.2f, 1.0f );
	LightInfo blueEntry = blue;
	ModalColor( blueEntry, blue, 0.0f, 0.0f, hueSens, intSens, maxIntensity );
	test.Check( SelfTestNear( Max3( blueEntry.color.x, blueEntry.color.y, blueEntry.color.z ), 1.0f, 1e-4f ) && blueEntry.color.Compare( blue.color, 1e-3f ),
				"T: a light whose largest channel is blue keeps max = 1 at entry" );

	// D17: an earlier frame's counts leave no trace
	LightInfo colorTwice = colored;
	ModalColor( colorTwice, colored, 80.0f, 20.0f, hueSens, intSens, maxIntensity );
	ModalColor( colorTwice, colored, 200.0f, 0.0f, hueSens, intSens, maxIntensity );
	test.Check( colorTwice.color == coloredWalked.color, "T: no per-frame integration" );
}

// a ToDict dict merged onto a light as idGameEdit::EntityChangeSpawnArgs merges it ("" deletes the key)
static void SelfTestMerge( idDict& light, const idDict& d )
{
	for( int i = 0; i < d.GetNumKeyVals(); i++ )
	{
		const idKeyValue* kv = d.GetKeyVal( i );
		if( kv->GetValue().IsEmpty() )
		{
			light.Delete( kv->GetKey() );
		}
		else
		{
			light.Set( kv->GetKey(), kv->GetValue() );
		}
	}
}

static bool SelfTestDeletes( const idDict& written, const char* key )
{
	return written.FindKey( key ) != NULL && written.GetString( key )[ 0 ] == '\0';
}

// parse, write, merge and parse again: the second parse gives the first; rotations compared as matrices
static bool SelfTestRoundTrip( const idDict& spawnArgs, LightInfo& first, LightInfo& second, idDict& written )
{
	first.FromDict( &spawnArgs );
	written.Clear();
	first.ToDict( &written );
	idDict merged = spawnArgs;
	SelfTestMerge( merged, written );
	second.FromDict( &merged );

	return memcmp( &first.emitter, &second.emitter, sizeof( first.emitter ) ) == 0 && first.lightType == second.lightType
		   && first.autoRange == second.autoRange && first.lightRadius.Compare( second.lightRadius, 1e-2f )
		   && first.angles.ToMat3().Compare( second.angles.ToMat3(), 1e-4f );
}

// the emitter keys of each shape, a texture light and the Texture tab
static void SelfTestEmitterKeys( LightSelfTest& test )
{
	LightInfo first;
	LightInfo second;
	idDict written;

	idDict omni;
	omni.Set( "classname", "light" );
	omni.Set( "emitter", "1" );
	omni.Set( "emit_shape", "omni" );
	omni.Set( "light_radius", "288 144 288" );
	omni.Set( "light_center", "0 0 16" );
	omni.Set( "emit_falloff", "exponential" );
	omni.Set( "emit_size", "64" );
	omni.Set( "emit_start", "8" );
	omni.Set( "emit_effect", "candle_a" );
	omni.Set( "emit_auto_range", "0" );
	omni.Set( "angles", "0 45 0" );
	const bool omniSame = SelfTestRoundTrip( omni, first, second, written );
	test.Check( omniSame && first.lightType == LIGHT_POINT && first.emitter.enabled && first.emitter.effect == 3 && !first.autoRange
				&& second.hasCenter && second.lightCenter.Compare( idVec3( 0.0f, 0.0f, 16.0f ), 1e-3f )
				&& SelfTestDeletes( written, "parallel" ) && SelfTestDeletes( written, "light_target" ),
				"emitter omni: parse, write, parse again; parallel and the frustum deleted" );

	idDict spot;
	spot.Set( "classname", "light" );
	spot.Set( "emitter", "1" );
	spot.Set( "emit_shape", "spot" );
	spot.Set( "light_radius", "400 100 50" );
	spot.Set( "emit_cone", "40 20" );
	spot.Set( "angles", "90 0 0" );
	spot.Set( "light_target", "0 0 -256" );
	spot.Set( "light_right", "-128 0 0" );
	spot.Set( "light_up", "0 -128 0" );
	const bool spotSame = SelfTestRoundTrip( spot, first, second, written );
	test.Check( spotSame && first.lightType == LIGHT_SPOT && first.lightRadius.Compare( idVec3( 400.0f, 400.0f, 400.0f ), 1e-3f )
				&& written.GetVector( "light_radius" ).Compare( idVec3( 400.0f, 400.0f, 400.0f ), 1e-3f ) && SelfTestNear( first.emitter.coneV, 20.0f, 1e-3f )
				&& SelfTestDeletes( written, "light_target" ) && SelfTestDeletes( written, "light_right" ) && SelfTestDeletes( written, "light_up" )
				&& SelfTestDeletes( written, "parallel" ) && SelfTestDeletes( written, "light_center" ),
				"emitter spot: stale frustum keys ignored and deleted, light_radius written R R R, the cone kept" );
	test.Check( first.angles.ToMat3()[ 0 ].Compare( idVec3( 0.0f, 0.0f, -1.0f ), 1e-4f ), "emitter spot: angles \"90 0 0\" points axis[0] straight down" );

	idDict sun;
	sun.Set( "classname", "light" );
	sun.Set( "emitter", "1" );
	sun.Set( "emit_shape", "sun" );
	sun.Set( "parallel", "1" );
	sun.Set( "light_radius", "2048 2048 1024" );
	sun.Set( "light_center", "4 4 32" );
	sun.Set( "emit_effect", "pulse" );
	const bool sunSame = SelfTestRoundTrip( sun, first, second, written );
	test.Check( sunSame && first.lightType == LIGHT_SUN && idStr::Cmp( written.GetString( "parallel" ), "1" ) == 0
				&& written.GetVector( "light_center" ).Compare( idVec3( 4.0f, 4.0f, 32.0f ), 1e-3f ) && first.emitter.effect == EME_PULSE,
				"emitter sun: parallel 1, its box and light_center written as a sun writes them today" );

	idDict texture;
	texture.Set( "classname", "light" );
	texture.Set( "light_radius", "300 300 300" );
	texture.Set( "texture", "lights/squarelight1" );
	LightInfo textureLight;
	textureLight.FromDict( &texture );
	idDict textureWritten;
	textureLight.ToDict( &textureWritten );
	test.Check( !textureLight.emitter.enabled && !HasEmitterBlockKey( textureWritten, "emit" ),		// WP-J21: emit_glow is no emitter key
				"texture light: no emitter key is written for a light that has none" );

	// the Texture tab on an emitter: emitter "0", every emit_* key left in place
	LightInfo switched;
	switched.FromDict( &omni );
	SwitchToTexture( switched );
	idDict switchedWritten;
	switched.ToDict( &switchedWritten );
	test.Check( idStr::Cmp( switchedWritten.GetString( "emitter" ), "0" ) == 0 && !HasEmitterBlockKey( switchedWritten, "emit_" ),		// WP-J21: as above
				"Texture tab: an emitter writes emitter 0 and leaves its emit_* keys on the light" );

	// RV-C-ET-14: a phase that rounds to zero is written "0", never "-0"
	emitterData_t tinyPhase;
	EM_ParseAllFromDict( &omni, &tinyPhase );
	tinyPhase.effectPhase = -0.00001f;
	tinyPhase.patternPhase = -0.00004f;
	idDict tinyDict;
	EM_WriteToDict( &tinyDict, tinyPhase, false );
	test.Check( idStr::Cmp( tinyDict.GetString( "emit_effect_phase" ), "0" ) == 0 && idStr::Cmp( tinyDict.GetString( "emit_pattern_phase" ), "0" ) == 0,
				"RV-C-ET-14: EM_WriteToDict writes a phase of -0.00001 \"0\", never \"-0\"" );
}

// a spot emitter at a known pose; auto range off, so the gestures alone are measured
static LightInfo SelfTestEmitterSpot()
{
	LightInfo spot;
	spot.DefaultProjected();
	SeedEmitter( spot.emitter, LIGHT_SPOT );
	spot.hasEmitterBlock = true;
	spot.autoRange = false;
	spot.origin.Set( 100.0f, 200.0f, 50.0f );
	spot.angles.Set( 0.0f, 30.0f, 0.0f );
	spot.emitter.start = 16.0f;
	SetEmitterRange( spot, 512.0f );
	return spot;
}

// AUTO, Q, E, R and auto range on emitters (the cvar defaults as sensitivities)
static void SelfTestEmitterGestures( LightSelfTest& test )
{
	const float scaleSens = 0.004f;
	const float wheelSens = 0.10f;
	const float rotSens = 0.25f;
	const float rotWheelSens = 5.0f;

	// ---- AUTO (AutoCaptureBase leaves the identity frame in the base, as for an unbound light): the beam through the aim.
	// Auto range is off on this spot, so since choice 2 (G0 9) no aim changes its range: before it, a far
	// aim set the range to farDistance / 0.6 here, and this check expected that
	const LightInfo spot = SelfTestEmitterSpot();
	LightAutoBase base;
	AutoCaptureBase( spot, base );
	LightInfo aimed = spot;
	const idVec3 farAim = spot.origin + idVec3( 900.0f, 300.0f, -200.0f );
	const float farDistance = ( farAim - spot.origin ).Length();
	const bool farMoved = AutoAimEmitterSpot( aimed, base, farAim );
	test.Check( farMoved && aimed.angles.ToMat3()[ 0 ].Compare( ( farAim - spot.origin ) / farDistance, 1e-4f )
				&& SelfTestNear( EM_Range( aimed.lightRadius ), 512.0f, 1e-3f ),
				"emitter AUTO: axis[0] runs through the aim; auto range off, a far aim keeps the range" );

	AutoAimEmitterSpot( aimed, base, spot.origin + idVec3( 100.0f, 0.0f, -50.0f ) );
	test.Check( SelfTestNear( EM_Range( aimed.lightRadius ), 512.0f, 1e-3f ) && SelfTestNear( aimed.emitter.size, spot.emitter.size, 1e-4f )
				&& SelfTestNear( aimed.emitter.start, spot.emitter.start, 1e-4f ),
				"emitter AUTO: auto range off, a near aim keeps the range, the size and the start" );

	LightInfo down = spot;
	down.angles.Zero();
	LightAutoBase downBase;
	AutoCaptureBase( down, downBase );
	AutoAimEmitterSpot( down, downBase, down.origin + idVec3( 0.0f, 0.0f, -300.0f ) );
	const idMat3 downAxis = down.angles.ToMat3();
	test.Check( downAxis[ 0 ].Compare( idVec3( 0.0f, 0.0f, -1.0f ), 1e-4f ) && SelfTestFinite( downAxis[ 1 ] ) && SelfTestFinite( downAxis[ 2 ] )
				&& downAxis[ 0 ].Cross( downAxis[ 1 ] ) * downAxis[ 2 ] > 0.999f,
				"emitter AUTO: aimed straight down, the frame stays finite and right-handed" );

	// an entity turned 90 degrees and moved since its dict pose: aimed in the world, stored in the dict's space
	LightStoredFrame turned;
	turned.storedOrigin.Zero();
	turned.worldOrigin.Set( 1000.0f, 0.0f, 0.0f );
	turned.axis = idAngles( 0.0f, 90.0f, 0.0f ).ToMat3();
	LightInfo bound = spot;
	bound.origin.Set( 100.0f, 0.0f, 0.0f );
	LightAutoBase boundBase;
	AutoCaptureBase( bound, boundBase );
	boundBase.storedFrame = turned;		// what RunFrame takes once for the entry
	boundBase.haveStoredFrame = true;
	const idVec3 boundBulb = turned.ToWorldPoint( bound.origin );
	const idVec3 boundAim = boundBulb + idVec3( 0.0f, 400.0f, -300.0f );
	AutoAimEmitterSpot( bound, boundBase, boundAim );
	test.Check( boundBulb.Compare( idVec3( 1000.0f, 100.0f, 0.0f ), 1e-2f ) && ( bound.angles.ToMat3() * turned.axis )[ 0 ].Compare( idVec3( 0.0f, 0.8f, -0.6f ), 1e-4f ),
				"emitter AUTO: a moved entity's light is aimed in the world and stored in its dict's space" );

	// RV-G4-04: the frame is the entry's, so a second frame at the same aim stores the same rotation
	const idMat3 boundFirst = bound.angles.ToMat3();
	AutoAimEmitterSpot( bound, boundBase, boundAim );
	test.Check( bound.angles.ToMat3().Compare( boundFirst, 1e-4f ), "emitter AUTO: two frames at the same aim store the same rotation (no feedback)" );

	// RV-G4-04: a light without light_origin is aimed in its stored space whatever its physics pose;
	// a light_origin light gets E^T * P (here E is the identity, P the turned and moved pose)
	idDict plainArgs;
	plainArgs.Set( "origin", "100 0 0" );
	plainArgs.Set( "angles", "0 30 0" );
	LightStoredFrame plainFrame;
	LightStoredFrameFromDict( plainArgs, turned.worldOrigin, turned.axis, plainFrame );
	idDict fixtureArgs;
	fixtureArgs.Set( "origin", "0 0 0" );
	fixtureArgs.Set( "light_origin", "100 0 0" );
	LightStoredFrame fixtureFrame;
	LightStoredFrameFromDict( fixtureArgs, turned.worldOrigin, turned.axis, fixtureFrame );
	test.Check( plainFrame.axis.Compare( mat3_identity, 1e-6f ) && plainFrame.ToWorldPoint( idVec3( 100.0f, 0.0f, 0.0f ) ).Compare( idVec3( 100.0f, 0.0f, 0.0f ), 1e-4f )
				&& fixtureFrame.axis.Compare( turned.axis, 1e-6f ) && fixtureFrame.worldOrigin.Compare( turned.worldOrigin, 1e-4f ),
				"stored frame: identity without light_origin (bound or not); E-transpose * P with light_origin" );

	// ---- Q
	const float s = idMath::Exp( 250.0f * scaleSens );
	LightInfo scaled = spot;
	ModalScale( scaled, spot, 250.0f, scaleSens );
	test.Check( SelfTestNear( EM_Range( scaled.lightRadius ), 512.0f * s, 1e-1f ) && SelfTestNear( scaled.emitter.size, spot.emitter.size * s, 1e-2f )
				&& SelfTestNear( scaled.emitter.start, 16.0f * s, 1e-2f ) && SelfTestNear( scaled.emitter.coneH, spot.emitter.coneH, 1e-4f )
				&& scaled.origin == spot.origin && scaled.angles == spot.angles,
				"emitter Q: range, size and start times s; the cone, the bulb and the rotation stay" );

	// ---- E
	LightInfo widened = spot;
	ModalStretch( widened, spot, 250.0f, 0.0f, 0.0f, scaleSens, wheelSens );
	test.Check( SelfTestNear( widened.emitter.tanHalfH, spot.emitter.tanHalfH * idMath::Exp( 1.0f ), 1e-3f ) && SelfTestNear( widened.emitter.coneV, spot.emitter.coneV, 1e-3f )
				&& SelfTestNear( EM_Range( widened.lightRadius ), 512.0f, 1e-3f ),
				"emitter E: mouse x widens cone h only" );

	LightInfo longer = spot;
	ModalStretch( longer, spot, 0.0f, 0.0f, 5.0f, scaleSens, wheelSens );
	test.Check( SelfTestNear( EM_Range( longer.lightRadius ), 512.0f * idMath::Exp( 0.5f ), 1e-1f )
				&& SelfTestNear( longer.emitter.coneH, spot.emitter.coneH, 1e-3f ) && SelfTestNear( longer.emitter.coneV, spot.emitter.coneV, 1e-3f ),
				"emitter E: the wheel changes the range only" );

	// ---- R
	const idMat3 spotAxis = spot.angles.ToMat3();
	LightInfo rolled = spot;
	ModalRotate( rolled, spot, 360.0f, 0.0f, 0.0f, rotSens, rotWheelSens );
	const idMat3 rolledAxis = rolled.angles.ToMat3();
	test.Check( rolledAxis[ 0 ].Compare( spotAxis[ 0 ], 1e-4f ) && idMath::Fabs( rolledAxis[ 1 ] * spotAxis[ 1 ] ) < 1e-3f,
				"emitter R: mouse x rolls 90 degrees about the beam; axis[0] stays" );

	LightInfo pitched = spot;
	ModalRotate( pitched, spot, 0.0f, -40.0f, 0.0f, rotSens, rotWheelSens );
	test.Check( pitched.angles.ToMat3()[ 0 ].z > spotAxis[ 0 ].z, "emitter R: mouse up raises the beam" );

	// ---- auto range
	LightInfo omni;
	omni.DefaultPoint();
	SeedEmitter( omni.emitter, LIGHT_POINT );
	omni.autoRange = true;
	omni.color.Set( 1.0f, 1.0f, 1.0f );
	EmitterReachChanged( omni );
	test.Check( omni.lightRadius.Compare( idVec3( 288.0f, 288.0f, 288.0f ), 1e-2f ), "auto range: intensity 1, size 96, start 0 gives 288" );

	LightInfo shaped = omni;
	shaped.lightRadius.Set( 300.0f, 150.0f, 300.0f );
	shaped.equalRadius = false;
	EmitterReachChanged( shaped );
	test.Check( shaped.lightRadius.Compare( idVec3( 288.0f, 144.0f, 288.0f ), 1e-2f ), "auto range: an omni with unequal radii is scaled as a whole" );

	LightInfo ranged = omni;
	SetEmitterRange( ranged, 576.0f );
	EmitterRangeSet( ranged );
	test.Check( SelfTestNear( ranged.emitter.size, 192.0f, 1e-2f ), "auto range: setting the range to 576 sets the size to 192" );

	LightInfo linear = omni;
	linear.emitter.falloff = EMF_LINEAR;
	linear.lightRadius.Set( 500.0f, 500.0f, 500.0f );
	EmitterReachChanged( linear );
	test.Check( linear.lightRadius.Compare( idVec3( 500.0f, 500.0f, 500.0f ), 1e-3f ), "auto range: a linear curve has no reach, the range stays" );

	LightInfo newSpot = omni;
	newSpot.DefaultProjected();
	test.Check( newSpot.emitter.enabled && newSpot.lightType == LIGHT_SPOT && newSpot.emitter.shape == EM_SPOT
				&& newSpot.angles.ToMat3()[ 0 ].Compare( idVec3( 0.0f, 0.0f, -1.0f ), 1e-4f ) && newSpot.lightRadius.Compare( idVec3( 288.0f, 288.0f, 288.0f ), 1e-2f ),
				"new emitter spot from the type radio: pitch 90, range from auto range" );
}

// the kind switch both ways, compared as rotations, and Cancel after it
static void SelfTestKindSwitch( LightSelfTest& test )
{
	LightInfo texture;
	texture.DefaultProjected();
	texture.angles.Set( 0.0f, 30.0f, 20.0f );
	const idVec3 beam = texture.angles.ToMat3() * ( texture.lightTarget / texture.lightTarget.Length() );

	const idDict noKeys;
	LightInfo asEmitter = texture;
	SwitchToEmitter( asEmitter, noKeys );
	const float expectedCone = RAD2DEG( 2.0f * idMath::ATan( 0.5f ) );
	test.Check( asEmitter.emitter.enabled && asEmitter.angles.ToMat3()[ 0 ].Compare( beam, 1e-4f ) && SelfTestNear( asEmitter.emitter.coneH, expectedCone, 1e-2f )
				&& SelfTestNear( asEmitter.emitter.coneV, expectedCone, 1e-2f ) && SelfTestNear( EM_Range( asEmitter.lightRadius ), 264.0f, 1e-2f )
				&& asEmitter.origin == texture.origin,
				"kind switch: texture spot to emitter keeps the beam; cone 2 atan( |right| / |target| ); range zNear + zFar" );

	LightInfo back = asEmitter;
	SwitchToTexture( back );
	// RV-C-ET-13: read back from the keys the panel writes, so the rotation is tested where it can be lost
	idDict backDict;
	back.ToDict( &backDict );
	backDict.DeleteEmptyKeys();		// ToDict's "" means delete, as on a light
	LightInfo backRead;
	backRead.FromDict( &backDict );
	const float backCone = RAD2DEG( 2.0f * idMath::ATan( backRead.lightRight.Length() / backRead.lightTarget.Length() ) );
	// 1e-3: the keys hold angles and vectors with two decimals
	test.Check( !backRead.emitter.enabled && backRead.lightType == LIGHT_SPOT && backRead.angles.ToMat3().Compare( asEmitter.angles.ToMat3(), 1e-3f )
				&& ( backRead.angles.ToMat3() * ( backRead.lightTarget / backRead.lightTarget.Length() ) ).Compare( beam, 1e-3f ) && SelfTestNear( backCone, asEmitter.emitter.coneH, 1e-2f ),
				"kind switch: emitter spot to texture keeps the rotation, the beam and the cone, as written and read back" );

	idDict keptKeys;
	asEmitter.ToDict( &keptKeys );
	LightInfo again = back;
	SwitchToEmitter( again, keptKeys );
	const idMat3 a = asEmitter.angles.ToMat3();
	const idMat3 b = again.angles.ToMat3();
	test.Check( b.Compare( a, 1e-4f ) && again.emitter.falloff == asEmitter.emitter.falloff,
				"kind switch: emitter to texture to emitter gives the same rotation and keeps the kept block" );
	test.Check( SelfTestNear( again.emitter.coneH, asEmitter.emitter.coneH, 1e-2f ) && SelfTestNear( again.emitter.coneV, asEmitter.emitter.coneV, 1e-2f )
				&& SelfTestNear( EM_Range( again.lightRadius ), EM_Range( asEmitter.lightRadius ), 1e-2f ),
				"kind switch: the round trip gives both cone angles and the range back unchanged" );

	// Cancel after the Emitter tab: the light ends with exactly the emit keys it had (none)
	idDict live;
	live.Set( "classname", "light" );
	live.Set( "light_radius", "300 300 300" );
	idDict originalEmit;
	CopyPrefixKeys( live, originalEmit, "emit" );
	LightInfo original;
	original.FromDict( &live );
	LightInfo edited = original;
	SwitchToEmitter( edited, live );
	idDict editedDict;
	edited.ToDict( &editedDict );
	SelfTestMerge( live, editedDict );
	const bool becameEmitter = ( idStr::Cmp( live.GetString( "emitter" ), "1" ) == 0 );
	idDict cancelDict;
	original.ToDict( &cancelDict );
	RestorePrefixKeys( originalEmit, live, cancelDict, "emit" );
	SelfTestMerge( live, cancelDict );
	test.Check( becameEmitter && live.MatchPrefix( "emit" ) == NULL, "Cancel: a texture light switched to Emitter is left with no emit key" );
}

// fix batch B (impl/B-FIXES.md): intensity, E on an omni, the bulb gizmo, the shape switch, drag speed,
// R's roll, the effect seeded from style and the start of a texture spot
static void SelfTestFixBatchB( LightSelfTest& test )
{
	const float scaleSens = 0.004f;
	const float wheelSens = 0.10f;
	const idDict noKeys;

	// ---- F-E-04 intensity beside the colour
	LightInfo tinted;
	tinted.DefaultPoint();
	tinted.color.Set( 2.0f, 1.0f, 0.5f );
	// TRACK J ( J-d editor ): on the panel's kept pair ( PanelTintSync, PanelTintSet ); LE-TI-01 to 04 hold the rest
	bool pairValid = false;
	idVec3 pairShown( 1.0f, 1.0f, 1.0f );
	idVec3 hue( 1.0f, 1.0f, 1.0f );
	float tintedIntensity = 0.0f;
	PanelTintSync( tinted.color, pairValid, pairShown, hue, tintedIntensity );
	const bool splitOk = SelfTestNear( tintedIntensity, 2.0f, 1e-6f ) && hue.Compare( idVec3( 1.0f, 0.5f, 0.25f ), 1e-6f );
	PanelTintSet( tinted, hue, 0.0f, pairShown );
	float blackIntensity = 0.0f;
	PanelTintSync( tinted.color, pairValid, pairShown, hue, blackIntensity );
	const bool blackOk = tinted.color == vec3_zero && blackIntensity == 0.0f && hue.Compare( idVec3( 1.0f, 0.5f, 0.25f ), 1e-6f );
	PanelTintSet( tinted, hue, 3.0f, pairShown );
	test.Check( splitOk && blackOk && tinted.color.Compare( idVec3( 3.0f, 1.5f, 0.75f ), 1e-5f ),
				"intensity: the largest channel, the colour over it; intensity 0 keeps the colour shown; _color = colour * intensity" );

	LightInfo textureA;
	textureA.DefaultPoint();
	textureA.color.Set( 2.0f, 1.0f, 0.5f );
	LightInfo textureB;
	textureB.DefaultPoint();
	PanelSetColor( textureB, idVec3( 1.0f, 0.5f, 0.25f ), 2.0f );
	idDict keysA;
	idDict keysB;
	textureA.ToDict( &keysA );
	textureB.ToDict( &keysB );
	test.Check( idStr::Cmp( keysA.GetString( "_color" ), keysB.GetString( "_color" ) ) == 0 && keysA.GetVector( "light_radius" ) == keysB.GetVector( "light_radius" ),
				"intensity: a texture light set through colour and intensity writes the keys of the same colour" );

	LightInfo reach;
	reach.DefaultPoint();
	SeedEmitter( reach.emitter, LIGHT_POINT );
	reach.autoRange = true;
	reach.color.Set( 1.0f, 1.0f, 1.0f );
	EmitterReachChanged( reach );
	PanelSetColor( reach, idVec3( 1.0f, 1.0f, 1.0f ), 4.0f );
	test.Check( SelfTestNear( EM_Range( reach.lightRadius ), EM_AutoRange( reach.emitter, 4.0f ), 1e-2f ) && EM_Range( reach.lightRadius ) > 288.0f,
				"intensity: an edit on an auto-range emitter is a reach edit" );

	// ---- F-E-05 E on an emitter omni keeps the lamp
	LightInfo bulbOmni;
	bulbOmni.DefaultPoint();
	SeedEmitter( bulbOmni.emitter, LIGHT_POINT );
	bulbOmni.hasEmitterBlock = true;
	bulbOmni.autoRange = false;
	bulbOmni.origin.Set( 10.0f, 20.0f, 30.0f );
	bulbOmni.angles.Set( 30.0f, 45.0f, 0.0f );
	bulbOmni.hasCenter = true;
	bulbOmni.lightCenter.Set( 0.0f, 0.0f, 16.0f );
	bulbOmni.lightRadius.Set( 200.0f, 200.0f, 200.0f );
	const idVec3 bulb = bulbOmni.origin + bulbOmni.angles.ToMat3() * bulbOmni.lightCenter;
	LightInfo stretched = bulbOmni;
	ModalStretch( stretched, bulbOmni, 0.0f, 0.0f, 5.0f, scaleSens, wheelSens );
	test.Check( stretched.origin == bulbOmni.origin && SelfTestNear( stretched.lightRadius.z, 200.0f * idMath::Exp( 0.5f ), 1e-2f )
				&& SelfTestNear( stretched.lightRadius.x, 200.0f, 1e-3f ) && LightGizmoOrigin( stretched ).Compare( bulb, 1e-3f ),
				"emitter E: an omni's radii scale about the bulb; the origin stays" );

	LightInfo texturePoint;
	texturePoint.DefaultPoint();
	texturePoint.origin = bulbOmni.origin;
	texturePoint.angles = bulbOmni.angles;
	LightInfo textureStretched = texturePoint;
	ModalStretch( textureStretched, texturePoint, 0.0f, 0.0f, 5.0f, scaleSens, wheelSens );
	const float sz = idMath::Exp( 0.5f );
	test.Check( textureStretched.origin.Compare( texturePoint.origin + texturePoint.angles.ToMat3()[ 2 ] * ( 300.0f * sz - 300.0f ), 1e-2f ),
				"E: a texture point light keeps its near face, as before" );

	// ---- F-E-06 the gizmo of an emitter omni sits on the bulb and turns about it
	LightInfo turnedOmni = bulbOmni;
	turnedOmni.angles.Set( 0.0f, 90.0f, 60.0f );
	const idVec3 turnedOrigin = LightOriginFromGizmo( turnedOmni, bulb );
	turnedOmni.origin = turnedOrigin;
	test.Check( LightGizmoOrigin( bulbOmni ).Compare( bulb, 1e-4f ) && LightOriginFromGizmo( bulbOmni, bulb ).Compare( bulbOmni.origin, 1e-3f )
				&& LightGizmoOrigin( turnedOmni ).Compare( bulb, 1e-3f ) && LightGizmoOrigin( texturePoint ) == texturePoint.origin
				&& LightOriginFromGizmo( texturePoint, bulb ) == bulb,
				"bulb gizmo: an emitter omni's gizmo is at origin + axis * light_center and turns about it; other lights' at the origin" );

	// ---- F-E-07 the type radio on an emitter keeps the rotation, and the range with auto range off
	LightInfo shapeOmni = bulbOmni;
	shapeOmni.hasCenter = false;
	shapeOmni.lightCenter.Zero();
	shapeOmni.angles.Set( 10.0f, 45.0f, 5.0f );
	shapeOmni.lightRadius.Set( 400.0f, 200.0f, 300.0f );
	shapeOmni.equalRadius = false;
	LightInfo shapeSpot = shapeOmni;
	shapeSpot.DefaultProjected();
	test.Check( shapeSpot.emitter.shape == EM_SPOT && shapeSpot.angles.ToMat3().Compare( shapeOmni.angles.ToMat3(), 1e-5f )
				&& shapeSpot.lightRadius.Compare( idVec3( 400.0f, 400.0f, 400.0f ), 1e-3f ),
				"shape switch: omni to spot keeps the rotation; auto range off, the range is the largest radius" );

	LightInfo shapeBack = shapeSpot;
	shapeBack.DefaultPoint();
	test.Check( shapeBack.emitter.shape == EM_OMNI && shapeBack.angles.ToMat3().Compare( shapeOmni.angles.ToMat3(), 1e-5f )
				&& shapeBack.lightRadius.Compare( idVec3( 400.0f, 400.0f, 400.0f ), 1e-3f ),
				"shape switch: spot to omni keeps the rotation; auto range off, the radii are the range" );

	LightInfo shapeAuto = shapeOmni;
	shapeAuto.autoRange = true;
	shapeAuto.color.Set( 1.0f, 1.0f, 1.0f );
	shapeAuto.DefaultProjected();
	test.Check( shapeAuto.angles.ToMat3().Compare( shapeOmni.angles.ToMat3(), 1e-5f ) && shapeAuto.lightRadius.Compare( idVec3( 288.0f, 288.0f, 288.0f ), 1e-2f ),
				"shape switch: auto range on, the spot's range is the auto range; the rotation stays" );

	LightInfo shapeSun = shapeOmni;
	shapeSun.DefaultSun();
	LightInfo textureSpot;
	textureSpot.DefaultPoint();
	textureSpot.angles.Set( 10.0f, 45.0f, 5.0f );
	textureSpot.DefaultProjected();
	test.Check( shapeSun.emitter.shape == EM_SUN && shapeSun.angles.ToMat3().Compare( shapeOmni.angles.ToMat3(), 1e-5f )
				&& shapeSun.lightRadius.Compare( idVec3( 2048.0f, 2048.0f, 1024.0f ), 1e-3f ) && textureSpot.angles == ang_zero,
				"shape switch: to sun keeps the rotation and gets the sun box; a texture light resets as before" );

	// ---- F-E-08 drag speed
	test.Check( DragSpeedFor( 10.0f ) == 0.25f && SelfTestNear( DragSpeedFor( 1000.0f ), 10.0f, 1e-5f ) && SelfTestNear( DragSpeedFor( -2000.0f ), 20.0f, 1e-5f ),
				"drag speed: 1 % of the value per pixel, at least 0.25" );

	// ---- F-E-09 R's roll levelled at entry, the beam kept
	LightInfo tilted = SelfTestEmitterSpot();
	tilted.angles.Set( -30.0f, 40.0f, 25.0f );
	const idMat3 tiltedBefore = tilted.angles.ToMat3();
	LightStoredFrame identityFrame;
	identityFrame.Identity();
	const bool levelled = ModalLevelSpotRoll( tilted, identityFrame );
	const idMat3 tiltedAfter = tilted.angles.ToMat3();
	idVec3 levelLeft = worldUp.Cross( tiltedAfter[ 0 ] );
	levelLeft.Normalize();
	const bool levelledAgain = ModalLevelSpotRoll( tilted, identityFrame );
	test.Check( levelled && !levelledAgain && tiltedAfter[ 0 ].Compare( tiltedBefore[ 0 ], 1e-4f ) && tiltedAfter[ 1 ].Compare( levelLeft, 1e-4f )
				&& tiltedAfter[ 0 ].Cross( tiltedAfter[ 1 ] ) * tiltedAfter[ 2 ] > 0.999f,
				"emitter R entry: the roll is levelled (axis[1] = worldUp x axis[0]), the beam kept; a level roll is left alone" );

	LightInfo vertical = SelfTestEmitterSpot();
	vertical.angles.Set( 90.0f, 0.0f, 0.0f );
	const idAngles verticalAngles = vertical.angles;
	LightStoredFrame turnedFrame;
	turnedFrame.Identity();
	turnedFrame.axis = idAngles( 0.0f, 90.0f, 0.0f ).ToMat3();
	LightInfo turnedTilted = SelfTestEmitterSpot();
	turnedTilted.angles.Set( -30.0f, 40.0f, 25.0f );
	const idVec3 turnedBeam = ( turnedTilted.angles.ToMat3() * turnedFrame.axis )[ 0 ];
	ModalLevelSpotRoll( turnedTilted, turnedFrame );
	const idMat3 turnedWorld = turnedTilted.angles.ToMat3() * turnedFrame.axis;
	test.Check( !ModalLevelSpotRoll( vertical, identityFrame ) && vertical.angles == verticalAngles
				&& turnedWorld[ 0 ].Compare( turnedBeam, 1e-4f ) && idMath::Fabs( turnedWorld[ 1 ].z ) < 1e-4f,
				"emitter R entry: a vertical beam keeps its roll; a moved entity's roll is levelled in the world" );

	// ---- F-E-10 the first emitter block plays the light's style
	LightInfo styled;
	styled.DefaultPoint();
	styled.lightStyle = 3;
	SwitchToEmitter( styled, noKeys );
	idDict styledKeys;
	styled.ToDict( &styledKeys );
	LightInfo unstyled;
	unstyled.DefaultPoint();
	unstyled.lightStyle = 0;
	SwitchToEmitter( unstyled, noKeys );
	idDict partialKeys;
	partialKeys.Set( "emit_size", "64" );
	LightInfo partial;
	partial.DefaultPoint();
	partial.lightStyle = 10;
	SwitchToEmitter( partial, partialKeys );
	test.Check( styled.emitter.effect == 3 && idStr::Cmp( styledKeys.GetString( "emit_effect" ), "candle_a" ) == 0 && styledKeys.GetInt( "style", "-1" ) == 3
				&& unstyled.emitter.effect == EME_NONE && partial.emitter.effect == 10,
				"first emitter block: style 1..11 seeds emit_effect with its name, style 0 seeds none; style stays" );

	idDict effectKeys;
	effectKeys.Set( "emit_effect", "pulse" );
	LightInfo effected;
	effected.DefaultPoint();
	effected.lightStyle = 3;
	SwitchToEmitter( effected, effectKeys );
	test.Check( effected.emitter.effect == EME_PULSE, "first emitter block: a light that has emit_effect keeps it" );

	// ---- F-E-11 a texture spot's explicit light_start becomes the emitter's start
	LightInfo startSpot;
	startSpot.DefaultProjected();
	startSpot.explicitStartEnd = true;
	startSpot.lightStart.Set( 0.0f, 0.0f, -32.0f );
	startSpot.lightEnd = startSpot.lightTarget;
	SwitchToEmitter( startSpot, noKeys );
	LightInfo nearSpot;
	nearSpot.DefaultProjected();
	nearSpot.explicitStartEnd = true;
	nearSpot.lightStart.Set( 0.0f, 0.0f, -2.0f );
	nearSpot.lightEnd = nearSpot.lightTarget;
	SwitchToEmitter( nearSpot, noKeys );
	test.Check( SelfTestNear( startSpot.emitter.start, 32.0f, 1e-3f ) && SelfTestNear( EM_Range( startSpot.lightRadius ), 288.0f, 1e-2f )
				&& SelfTestNear( nearSpot.emitter.start, 8.0f, 1e-3f ),
				"kind switch: a texture spot with light_start starts at its near plane, max( start . n, 8 )" );

	LightInfo implicitSpot;
	implicitSpot.DefaultProjected();
	SwitchToEmitter( implicitSpot, noKeys );
	test.Check( implicitSpot.emitter.start == 0.0f, "kind switch: a texture spot without light_start starts at 0" );
}

// batch C (impl/C-CHOICES.md, engine part 1): the aim under auto range, a hand-set range, the panel's
// in-force test, the entry of a gesture and the shape switch's shadow switches
static void SelfTestChoicesC( LightSelfTest& test )
{
	// ---- C-E-01 the aim sets the range both ways under auto range, through a re-captured base
	LightInfo autoSpot = SelfTestEmitterSpot();
	autoSpot.autoRange = true;
	EmitterReachChanged( autoSpot );
	const bool autoSpotInStep = SelfTestNear( EM_Range( autoSpot.lightRadius ), 16.0f + 96.0f * 3.0f, 1e-2f );

	LightAutoBase autoBase;
	AutoCaptureBase( autoSpot, autoBase );
	const idVec3 farAim = autoSpot.origin + idVec3( 900.0f, 300.0f, -200.0f );
	const float farDistance = ( farAim - autoSpot.origin ).Length();
	AutoAimEmitterSpot( autoSpot, autoBase, farAim );
	const float farRange = EM_Range( autoSpot.lightRadius );
	const bool farOk = SelfTestNear( farRange, farDistance / 0.6f, 1e-1f ) && SelfTestNear( autoSpot.emitter.size, ( farRange - 16.0f ) / 3.0f, 1e-2f );

	// a checkpoint, Enter or a re-pick captures the base again
	AutoCaptureBase( autoSpot, autoBase );
	const idVec3 nearAim = autoSpot.origin + idVec3( 100.0f, 0.0f, -50.0f );
	const float nearDistance = ( nearAim - autoSpot.origin ).Length();
	AutoAimEmitterSpot( autoSpot, autoBase, nearAim );
	const float nearRange = EM_Range( autoSpot.lightRadius );
	test.Check( autoSpotInStep && farOk && SelfTestNear( nearRange, nearDistance / 0.6f, 1e-2f )
				&& SelfTestNear( autoSpot.emitter.size, ( nearRange - 16.0f ) / 3.0f, 1e-2f )
				&& EM_RangeInStep( autoSpot.emitter, 1.0f, nearRange ) && autoSpot.autoRange,
				"C-E-01: under auto range a far aim then a near aim, base captured between, ends at the near aim's range and size" );

	// ---- C-E-02 EM_RangeInStep: max( 1, 5 % ) about the auto range, false without a reach
	emitterData_t stepBlock;
	SeedEmitter( stepBlock, LIGHT_POINT );
	emitterData_t tinyBlock = stepBlock;
	tinyBlock.size = 2.0f;
	emitterData_t linearBlock = stepBlock;
	linearBlock.falloff = EMF_LINEAR;
	test.Check( EM_RangeInStep( stepBlock, 1.0f, 288.0f ) && EM_RangeInStep( stepBlock, 1.0f, 302.0f ) && !EM_RangeInStep( stepBlock, 1.0f, 303.0f )
				&& EM_RangeInStep( tinyBlock, 1.0f, 25.0f ) && !EM_RangeInStep( tinyBlock, 1.0f, 25.5f ) && !EM_RangeInStep( linearBlock, 1.0f, 288.0f ),
				"C-E-02: EM_RangeInStep holds within max( 1, 5 % ) of the auto range, never for a curve without reach" );

	// a hand-set range wins: no emit_auto_range, range 500 where the auto range is 288
	idDict handSet;
	handSet.Set( "classname", "light" );
	handSet.Set( "emitter", "1" );
	handSet.Set( "emit_shape", "omni" );
	handSet.Set( "light_radius", "500 500 500" );
	handSet.Set( "_color", "1 1 1" );
	LightInfo handLight;
	handLight.FromDict( &handSet );
	const bool readOff = !handLight.autoRange;
	PanelSetColor( handLight, idVec3( 1.0f, 1.0f, 1.0f ), 2.0f );
	idDict handWritten;
	handLight.ToDict( &handWritten );
	test.Check( readOff && SelfTestNear( EM_Range( handLight.lightRadius ), 500.0f, 1e-3f ) && SelfTestNear( handLight.emitter.size, 96.0f, 1e-4f )
				&& idStr::Cmp( handWritten.GetString( "emit_auto_range" ), "0" ) == 0,
				"C-E-02: a range of 500 against an auto range of 288 reads with auto range off; an intensity edit keeps 500; emit_auto_range \"0\" is written" );

	idDict inStepKeys = handSet;
	inStepKeys.Set( "light_radius", "288 288 288" );
	LightInfo inStepLight;
	inStepLight.FromDict( &inStepKeys );
	test.Check( inStepLight.autoRange && EmitterAutoRangeInForce( inStepLight ), "C-E-02: the same light at its auto range reads in force" );

	// a dim lamp written under auto range reads back in force, at the editor's precision and at two decimals
	LightInfo dim;
	dim.DefaultPoint();
	SeedEmitter( dim.emitter, LIGHT_POINT );
	dim.hasEmitterBlock = true;
	dim.autoRange = true;
	PanelSetColor( dim, idVec3( 1.0f, 0.8f, 0.6f ), 0.234f );
	idDict dimKeys;
	dim.ToDict( &dimKeys );
	LightInfo dimRead;
	dimRead.FromDict( &dimKeys );
	idDict dimTwo = dimKeys;
	dimTwo.Set( "_color", "0.23 0.19 0.14" );
	LightInfo dimTwoRead;
	dimTwoRead.FromDict( &dimTwo );
	test.Check( dimRead.autoRange && dimTwoRead.autoRange && idStr::Cmp( dimKeys.GetString( "emit_auto_range" ), "1" ) == 0,
				"C-E-02: a dim lamp (intensity 0.234, size 96) written under auto range reads back in force, _color at 4 and at 2 decimals" );

	// a falloff edit that gives the curve a reach applies the flag as it stands (G0 5, corrected 01:00,
	// F-C-01): with the flag on the range becomes the auto range, in step or not; no in-step test here
	LightInfo linearIn;
	linearIn.DefaultPoint();
	SeedEmitter( linearIn.emitter, LIGHT_POINT );
	linearIn.hasEmitterBlock = true;
	linearIn.emitter.falloff = EMF_LINEAR;
	linearIn.autoRange = true;
	SetEmitterRange( linearIn, 288.0f );
	LightInfo linearOut = linearIn;
	SetEmitterRange( linearOut, 500.0f );
	EmitterSetFalloff( linearIn, EMF_INVSQUARE_CLAMPED );
	EmitterSetFalloff( linearOut, EMF_INVSQUARE_CLAMPED );
	test.Check( linearIn.autoRange && SelfTestNear( EM_Range( linearIn.lightRadius ), 288.0f, 1e-2f )
				&& linearOut.autoRange && SelfTestNear( EM_Range( linearOut.lightRadius ), 288.0f, 1e-2f ) && SelfTestNear( linearOut.emitter.size, 96.0f, 1e-4f ),
				"F-C-01: linear to inverse square with the flag on: the range becomes the auto range, in step before or not; auto range stays on" );

	// a range the mapper sets under linear turns the flag off; the curve's later reach keeps that range
	LightInfo linearHand = linearIn;
	EmitterSetFalloff( linearHand, EMF_LINEAR );
	const bool handStillOn = linearHand.autoRange;
	SetEmitterRange( linearHand, 500.0f );
	EmitterRangeEdited( linearHand, 288.0f );
	const bool handOff = !linearHand.autoRange;
	EmitterSetFalloff( linearHand, EMF_INVSQUARE_CLAMPED );
	idDict handKeys;
	linearHand.ToDict( &handKeys );
	test.Check( handStillOn && handOff && !linearHand.autoRange && SelfTestNear( EM_Range( linearHand.lightRadius ), 500.0f, 1e-3f )
				&& SelfTestNear( linearHand.emitter.size, 96.0f, 1e-4f ) && idStr::Cmp( handKeys.GetString( "emit_auto_range" ), "0" ) == 0,
				"F-C-01: a range set under linear turns auto range off; inverse square clamped then keeps 500 with auto range off" );

	// a round trip through every curve changes nothing
	LightInfo roundTrip;
	roundTrip.DefaultPoint();
	SeedEmitter( roundTrip.emitter, LIGHT_POINT );
	roundTrip.hasEmitterBlock = true;
	roundTrip.autoRange = true;
	EmitterReachChanged( roundTrip );
	const float roundStart = EM_Range( roundTrip.lightRadius );
	EmitterSetFalloff( roundTrip, EMF_EXPONENTIAL );
	const bool expMoved = !SelfTestNear( EM_Range( roundTrip.lightRadius ), roundStart, 1.0f );
	EmitterSetFalloff( roundTrip, EMF_LINEAR );
	EmitterSetFalloff( roundTrip, EMF_SMOOTH );
	EmitterSetFalloff( roundTrip, EMF_INVSQUARE_CLAMPED );
	test.Check( SelfTestNear( roundStart, 288.0f, 1e-2f ) && expMoved && roundTrip.autoRange && SelfTestNear( EM_Range( roundTrip.lightRadius ), roundStart, 1e-2f )
				&& SelfTestNear( roundTrip.emitter.size, 96.0f, 1e-4f ),
				"F-C-01: inverse square clamped, exponential, linear, smooth, inverse square clamped ends at the starting range with auto range on" );

	// ticking Auto range sets the range to the auto range and keeps the size (the box's own path)
	LightInfo ticked = linearHand;
	ticked.autoRange = true;
	EmitterReachChanged( ticked );
	test.Check( SelfTestNear( EM_Range( ticked.lightRadius ), 288.0f, 1e-2f ) && SelfTestNear( ticked.emitter.size, 96.0f, 1e-4f ),
				"C-E-02: ticking Auto range sets the range to the auto range; the size is kept" );

	// the shape switch: a linear light keeps its range though its flag is on; from a sun, the flag decides
	LightInfo linearOmni;
	linearOmni.DefaultPoint();
	SeedEmitter( linearOmni.emitter, LIGHT_POINT );
	linearOmni.hasEmitterBlock = true;
	linearOmni.emitter.falloff = EMF_LINEAR;
	linearOmni.autoRange = true;
	SetEmitterRange( linearOmni, 800.0f );
	LightInfo linearSpot = linearOmni;
	linearSpot.DefaultProjected();
	LightInfo sunAuto = inStepLight;
	sunAuto.DefaultSun();
	LightInfo sunOff = sunAuto;
	sunOff.autoRange = false;
	sunAuto.DefaultPoint();
	sunOff.DefaultPoint();
	test.Check( SelfTestNear( EM_Range( linearSpot.lightRadius ), 800.0f, 1e-3f ) && SelfTestNear( EM_Range( sunAuto.lightRadius ), 288.0f, 1e-2f )
				&& SelfTestNear( EM_Range( sunOff.lightRadius ), 300.0f, 1e-3f ),
				"C-E-02: shape switch: a linear light keeps its range; from a sun, the auto range with the flag on, else 300" );

	// ---- C-E-03 the panel's "Range (auto)" label and its line follow EmitterAutoRangeInForce
	LightInfo sunLight = inStepLight;
	sunLight.DefaultSun();
	test.Check( EmitterAutoRangeInForce( inStepLight ) && !EmitterAutoRangeInForce( handLight ) && !EmitterAutoRangeInForce( linearOmni )
				&& !EmitterAutoRangeInForce( sunLight ),
				"C-E-03: in force for an omni at its auto range; not for a hand-set range, a linear curve or a sun" );

	// ---- C-E-05 a gesture's entry keeps the authored roll for Cancel; the gesture runs on the levelled one
	LightInfo tilted = SelfTestEmitterSpot();
	tilted.angles.Set( -30.0f, 40.0f, 25.0f );
	const idMat3 authored = tilted.angles.ToMat3();
	LightStoredFrame identityFrame;
	identityFrame.Identity();
	LightAutoBase entryBase;
	AutoCaptureBase( tilted, entryBase );
	LightInfo entry;
	const bool prepared = ModalPrepareEntry( tilted, entry, entryBase, false, vec3_zero, &identityFrame );
	const bool levelledNow = !tilted.angles.ToMat3().Compare( authored, 1e-3f );
	// RV-C-ET-13: the gesture runs from the levelled light and moves it; the entry Cancel restores (HandlePress
	// sets cur = modalEntry, which needs an editor and a light, so it is not run here) keeps the authored roll
	LightInfo gestured = tilted;
	ModalRotate( gestured, tilted, 40.0f, 0.0f, 0.0f, 0.25f, 5.0f );
	const idMat3 gesturedAxis = gestured.angles.ToMat3();
	test.Check( prepared && levelledNow && !gesturedAxis.Compare( tilted.angles.ToMat3(), 1e-3f ) && !gesturedAxis.Compare( authored, 1e-3f )
				&& entry.angles.ToMat3().Compare( authored, 1e-5f ),
				"C-E-05: R entry levels the roll for the gesture, which turns the levelled light; the entry Cancel restores keeps the authored roll" );

	// ---- C-E-06 a shape switch keeps an emitter's noshadows and nospecular; a texture light resets as before
	LightInfo quiet = inStepLight;
	quiet.castShadows = false;
	quiet.skipSpecular = true;
	quiet.DefaultProjected();
	LightInfo quietSun = quiet;
	quietSun.DefaultSun();
	LightInfo quietTexture;
	quietTexture.DefaultPoint();
	quietTexture.castShadows = false;
	quietTexture.skipSpecular = true;
	quietTexture.DefaultProjected();
	idDict quietKeys;
	quiet.ToDict( &quietKeys );
	test.Check( !quiet.castShadows && quiet.skipSpecular && !quietSun.castShadows && quietSun.skipSpecular
				&& quietTexture.castShadows && !quietTexture.skipSpecular
				&& idStr::Cmp( quietKeys.GetString( "noshadows" ), "1" ) == 0 && idStr::Cmp( quietKeys.GetString( "nospecular" ), "1" ) == 0,
				"C-E-06: an emitter's shape switch keeps noshadows and nospecular; a texture light's resets them as before" );
}

//puncho start - batch C, engine part 2 (impl/C-CHOICES.md, C-E-10 to C-E-12, F-E4-01)
// F-E4-01: within one aim the start clamps to the range and comes back
static void SelfTestAimStart( LightSelfTest& test )
{
	// ---- F-E4-01: within one aim under auto range a near aim clamps the start and a far aim gives it back
	LightInfo aimSpot = SelfTestEmitterSpot();
	aimSpot.emitter.start = 100.0f;
	aimSpot.autoRange = true;
	EmitterReachChanged( aimSpot );
	LightAutoBase aimBase;
	AutoCaptureBase( aimSpot, aimBase );
	const idVec3 aimDir( 0.6f, 0.0f, -0.8f );
	AutoAimEmitterSpot( aimSpot, aimBase, aimSpot.origin + aimDir * 40.0f );
	const float nearStart = aimSpot.emitter.start;
	const float nearAimRange = EM_Range( aimSpot.lightRadius );
	AutoAimEmitterSpot( aimSpot, aimBase, aimSpot.origin + aimDir * 600.0f );
	test.Check( SelfTestNear( nearAimRange, 40.0f / 0.6f, 1e-2f ) && SelfTestNear( nearStart, nearAimRange - 1.0f, 1e-3f ) && aimSpot.emitter.start == 100.0f
				&& SelfTestNear( EM_Range( aimSpot.lightRadius ), 1000.0f, 1e-1f ) && SelfTestNear( aimSpot.emitter.size, 300.0f, 1e-1f ),
				"F-E4-01: under auto range a near aim clamps the start to range - 1; a far aim in the same entry gives the entry start back" );
}

// batch D (impl/D-REVIEW-FIXES.md), the editor's findings: the checkpoint undo across a kind switch, the
// bulb at a gesture's entry, the session's Equilateral
static void SelfTestReviewFixesD( LightSelfTest& test )
{
	const idDict noKeys;

	// ---- RV-C-ET-01, a texture light: (1) LMB in AUTO takes a checkpoint, (2) F opens the panel, (3) the
	// Emitter tab writes the emitter to the light, (4) F back and RMB: the light is the texture light again
	idDict live;
	live.Set( "classname", "light" );
	live.Set( "name", "et01_texture" );
	live.Set( "origin", "0 0 0" );
	live.Set( "light_radius", "300 300 300" );
	live.Set( "texture", "lights/squarelight1" );
	LightInfo cur;
	cur.FromDict( &live );
	const LightInfo undo = cur;
	idDict checkpointEmit;
	CheckpointKeys( live, undo, checkpointEmit );
	SwitchToEmitter( cur, live );
	idDict tabDict;
	cur.ToDict( &tabDict );
	SelfTestMerge( live, tabDict );
	const bool tabMadeEmitter = ( idStr::Cmp( live.GetString( "emitter" ), "1" ) == 0 );
	// what the undo wrote before the fix: the snapshot's ToDict alone, which has no emitter key
	idDict unfixed = live;
	idDict snapshotDict;
	LightInfo snapshot = undo;
	snapshot.ToDict( &snapshotDict );
	SelfTestMerge( unfixed, snapshotDict );
	idDict undoDict;
	CheckpointUndoDict( undo, live, checkpointEmit, undoDict );
	SelfTestMerge( live, undoDict );
	LightInfo back;
	back.FromDict( &live );
	test.Check( tabMadeEmitter && idStr::Cmp( unfixed.GetString( "emitter" ), "1" ) == 0 && live.MatchPrefix( "emit" ) == NULL && !back.emitter.enabled
				&& idStr::Cmp( live.GetString( "texture" ), "lights/squarelight1" ) == 0,
				"RV-C-ET-01: a checkpoint, the Emitter tab on a texture light, RMB: the light is a texture light again with no emit key (the snapshot alone left emitter 1)" );

	// ---- RV-C-ET-02: a gesture's entry turns a held emitter omni about its bulb
	LightInfo bulbOmni;
	bulbOmni.DefaultPoint();
	SwitchToEmitter( bulbOmni, noKeys );
	bulbOmni.origin.Set( 100.0f, 0.0f, 0.0f );
	bulbOmni.hasCenter = true;
	bulbOmni.lightCenter.Set( 16.0f, 0.0f, 32.0f );
	const idVec3 bulbBefore = LightGizmoOrigin( bulbOmni );
	LightAutoBase bulbBase;
	AutoCaptureBase( bulbOmni, bulbBase );
	LightInfo bulbAligned = bulbOmni;
	const bool bulbTurned = ModalAlignSphere( bulbAligned, bulbBase, idVec3( 300.0f, 120.0f, 80.0f ) );
	LightInfo plainPoint;
	plainPoint.DefaultPoint();
	plainPoint.origin.Set( 100.0f, 0.0f, 0.0f );
	plainPoint.hasCenter = true;
	plainPoint.lightCenter.Set( 16.0f, 0.0f, 32.0f );
	const bool plainTurned = ModalAlignSphere( plainPoint, bulbBase, idVec3( 300.0f, 120.0f, 80.0f ) );
	test.Check( bulbOmni.emitter.enabled && bulbTurned && LightGizmoOrigin( bulbAligned ).Compare( bulbBefore, 1e-3f ) && !bulbAligned.origin.Compare( bulbOmni.origin, 1e-1f )
				&& plainTurned && plainPoint.origin.Compare( idVec3( 100.0f, 0.0f, 0.0f ), 1e-6f ),
				"RV-C-ET-02: entering a gesture turns an emitter omni with a bulb offset about its bulb; a texture point light keeps its origin" );

	// ---- RV-C-ET-08: Equilateral once unticked stays so for a re-read emitter omni; the keys do not change
	idDict equalKeys;
	bulbOmni.ToDict( &equalKeys );
	equalKeys.DeleteEmptyKeys();
	LightInfo reread;
	reread.FromDict( &equalKeys );
	const bool tickedOnRead = reread.equalRadius;
	EquilateralForSession( reread, false );
	const bool tickedWithoutUntick = reread.equalRadius;
	EquilateralForSession( reread, true );
	idDict untickedKeys;
	reread.ToDict( &untickedKeys );
	LightInfo textureRead;
	textureRead.DefaultPoint();
	EquilateralForSession( textureRead, true );
	test.Check( tickedOnRead && tickedWithoutUntick && !reread.equalRadius && idStr::Cmp( untickedKeys.GetString( "light_radius" ), equalKeys.GetString( "light_radius" ) ) == 0
				&& textureRead.equalRadius,
				"RV-C-ET-08: after an untick a re-read emitter omni with equal radii shows three radii and writes the same light_radius; a texture light is not touched" );
}

// batch E ( impl/E-EMITTER-COSTS.md ): EC-01, the keys an emitter reads at spawn, and EC-02, a spot's
// shadow projection from the culling apex's inverse frame. EC-03 draws nothing headless and is not here
static void SelfTestEmitterCosts( LightSelfTest& test )
{
	// ---- EC-01, EM_ParseFromDict: a key the shape, pattern or effect does not use holds its default
	idDict coneKeys;
	coneKeys.Set( "emitter", "1" );
	coneKeys.Set( "emit_shape", "omni" );
	coneKeys.Set( "emit_cone", "30" );
	coneKeys.Set( "emit_penumbra", "0.9" );
	coneKeys.Set( "emit_square", "8" );
	emitterData_t omniCone;
	EM_ParseFromDict( &coneKeys, &omniCone );
	coneKeys.Set( "emit_shape", "spot" );
	emitterData_t spotCone;
	EM_ParseFromDict( &coneKeys, &spotCone );
	test.Check( omniCone.coneH == 60.0f && omniCone.coneV == 60.0f && omniCone.penumbra == 0.2f && omniCone.squareness == 2.0f
				&& spotCone.coneH == 30.0f && spotCone.coneV == 30.0f && spotCone.penumbra == 0.9f && spotCone.squareness == 8.0f,
				"EC-01: an omni reads no emit_cone, emit_penumbra, emit_square (defaults); the same keys on a spot are read" );

	// the default tangents are a constant: the bits the parse computes for emit_cone "60"
	idDict sixty;
	sixty.Set( "emitter", "1" );
	sixty.Set( "emit_shape", "spot" );
	sixty.Set( "emit_cone", "60" );
	emitterData_t spotSixty;
	EM_ParseFromDict( &sixty, &spotSixty );
	test.Check( memcmp( &omniCone.tanHalfH, &spotSixty.tanHalfH, sizeof( float ) ) == 0 && memcmp( &omniCone.tanHalfV, &spotSixty.tanHalfV, sizeof( float ) ) == 0,
				"EC-01: the default half-cone tangent constant has the bits the parse computes for emit_cone \"60\"" );

	idDict patternKeys;
	patternKeys.Set( "emitter", "1" );
	patternKeys.Set( "emit_pattern", "none" );
	patternKeys.Set( "emit_pattern_strength", "0.6" );
	patternKeys.Set( "emit_pattern_scale", "3" );
	patternKeys.Set( "emit_pattern_phase", "0.25" );
	patternKeys.Set( "emit_effect", "none" );
	patternKeys.Set( "emit_effect_speed", "4" );
	patternKeys.Set( "emit_effect_amount", "0.5" );
	patternKeys.Set( "emit_effect_phase", "0.75" );
	emitterData_t plain;
	EM_ParseFromDict( &patternKeys, &plain );
	patternKeys.Set( "emit_pattern", "ice" );
	patternKeys.Set( "emit_effect", "pulse" );
	emitterData_t patterned;
	EM_ParseFromDict( &patternKeys, &patterned );
	test.Check( plain.patternStrength == 0.0f && plain.patternScale == 1.0f && plain.patternPhase == 0.0f
				&& plain.effectSpeed == 1.0f && plain.effectAmount == 1.0f && plain.effectPhase == 0.0f
				&& patterned.pattern == EMP_ICE && patterned.patternStrength == 0.6f && patterned.patternScale == 3.0f && patterned.patternPhase == 0.25f
				&& patterned.effect == EME_PULSE && patterned.effectSpeed == 4.0f && patterned.effectAmount == 0.5f && patterned.effectPhase == 0.75f,
				"EC-01: pattern none and effect none read none of their three keys (defaults); ice and pulse read them" );

	idDict sunKeys;
	sunKeys.Set( "emitter", "1" );
	sunKeys.Set( "emit_shape", "sun" );
	sunKeys.Set( "emit_falloff", "linear" );
	sunKeys.Set( "emit_size", "40" );
	sunKeys.Set( "emit_start", "12" );
	emitterData_t sun;
	EM_ParseFromDict( &sunKeys, &sun );
	test.Check( sun.shape == EM_SUN && sun.falloff == EMF_INVSQUARE_CLAMPED && sun.size == 96.0f && sun.start == 0.0f,
				"EC-01: a sun reads no emit_falloff, emit_size, emit_start (defaults)" );

	idDict parallelKeys;
	parallelKeys.Set( "emitter", "1" );
	parallelKeys.Set( "parallel", "1" );
	emitterData_t inferred;
	EM_ParseFromDict( &parallelKeys, &inferred );
	parallelKeys.Set( "emit_shape", "omni" );
	emitterData_t named;
	EM_ParseFromDict( &parallelKeys, &named );
	test.Check( inferred.shape == EM_SUN && named.shape == EM_OMNI,
				"EC-01: emit_shape absent with parallel \"1\" is a sun; emit_shape \"omni\" with parallel \"1\" is an omni" );

	// ---- EC-01, ParseSpawnArgsToRenderLight: an emitter reads none of the five vectors, nor texture or
	// light, light_radius once and light_center only on an omni or a sun
	idDict stale;
	stale.Set( "classname", "light" );
	stale.Set( "origin", "10 20 30" );
	stale.Set( "emitter", "1" );
	stale.Set( "emit_shape", "omni" );
	stale.Set( "light_radius", "200 100 50" );
	stale.Set( "light_center", "4 5 6" );
	stale.Set( "light_target", "0 0 -256" );
	stale.Set( "light_up", "0 128 0" );
	stale.Set( "light_right", "128 0 0" );
	stale.Set( "light_start", "0 0 -8" );
	stale.Set( "light_end", "0 0 -300" );
	stale.Set( "texture", "lights/squarelight1" );
	renderLight_t omniLight;
	gameEdit->ParseSpawnArgsToRenderLight( &stale, &omniLight );
	stale.Set( "emit_shape", "spot" );
	renderLight_t spotLight;
	gameEdit->ParseSpawnArgsToRenderLight( &stale, &spotLight );
	const bool vectorsZero = omniLight.target == vec3_zero && omniLight.up == vec3_zero && omniLight.right == vec3_zero
							 && omniLight.start == vec3_zero && omniLight.end == vec3_zero && spotLight.target == vec3_zero && spotLight.end == vec3_zero;
	test.Check( vectorsZero && omniLight.pointLight && !omniLight.parallel && omniLight.lightRadius == idVec3( 200.0f, 100.0f, 50.0f )
				&& omniLight.lightCenter == idVec3( 4.0f, 5.0f, 6.0f ) && !spotLight.pointLight && spotLight.lightRadius == idVec3( 200.0f, 200.0f, 200.0f )
				&& spotLight.lightCenter == vec3_zero && omniLight.shader == spotLight.shader && omniLight.shader != NULL
				&& omniLight.shader == declManager->FindMaterial( "lights/defaultPointLight", false ),
				"EC-01: an emitter with stale light_target, light_up, light_right spawns with the five vectors zero; a spot has ( R, R, R ) and no centre, an omni keeps light_center" );

	// G0 section 4: a sun spawns as a parallel point light, whether emit_shape names it or parallel "1"
	// stands for an absent shape ( DP-G1E-04: no other check asserted it )
	idDict spawnSunKeys;
	spawnSunKeys.Set( "classname", "light" );
	spawnSunKeys.Set( "emitter", "1" );
	spawnSunKeys.Set( "emit_shape", "sun" );
	spawnSunKeys.Set( "light_radius", "512 512 1024" );
	spawnSunKeys.Set( "light_center", "0 0 2000" );
	renderLight_t namedSun;
	gameEdit->ParseSpawnArgsToRenderLight( &spawnSunKeys, &namedSun );
	spawnSunKeys.Delete( "emit_shape" );
	spawnSunKeys.Set( "parallel", "1" );
	renderLight_t inferredSun;
	gameEdit->ParseSpawnArgsToRenderLight( &spawnSunKeys, &inferredSun );
	test.Check( namedSun.emitter.enabled && namedSun.emitter.shape == EM_SUN && namedSun.parallel && namedSun.pointLight
				&& inferredSun.emitter.enabled && inferredSun.emitter.shape == EM_SUN && inferredSun.parallel && inferredSun.pointLight
				&& namedSun.lightRadius == idVec3( 512.0f, 512.0f, 1024.0f ) && namedSun.lightCenter == idVec3( 0.0f, 0.0f, 2000.0f )
				&& inferredSun.lightRadius == namedSun.lightRadius && inferredSun.lightCenter == namedSun.lightCenter,
				"G0 section 4: an emitter sun ( emit_shape \"sun\", or no shape and parallel \"1\" ) spawns with parallel and pointLight both set, light_radius its box and light_center its direction" );

	idDict lightKey;
	lightKey.Set( "classname", "light" );
	lightKey.Set( "emitter", "1" );
	lightKey.Set( "light", "200" );
	renderLight_t lightKeyLight;
	gameEdit->ParseSpawnArgsToRenderLight( &lightKey, &lightKeyLight );
	lightKey.Delete( "emitter" );
	renderLight_t texturePoint;
	gameEdit->ParseSpawnArgsToRenderLight( &lightKey, &texturePoint );
	test.Check( lightKeyLight.lightRadius == idVec3( 300.0f, 300.0f, 300.0f ) && texturePoint.lightRadius == idVec3( 200.0f, 200.0f, 200.0f ) && !texturePoint.emitter.enabled,
				"EC-01: an emitter with no light_radius and light \"200\" gets 300 300 300; the same light as a texture light still reads light \"200\"" );

	// a texture spot still reads its frustum
	stale.Delete( "emitter" );
	renderLight_t textureSpot;
	gameEdit->ParseSpawnArgsToRenderLight( &stale, &textureSpot );
	test.Check( !textureSpot.emitter.enabled && !textureSpot.pointLight && textureSpot.target == idVec3( 0.0f, 0.0f, -256.0f ) && textureSpot.up == idVec3( 0.0f, 128.0f, 0.0f )
				&& textureSpot.right == idVec3( 128.0f, 0.0f, 0.0f ) && textureSpot.start == idVec3( 0.0f, 0.0f, -8.0f ) && textureSpot.end == idVec3( 0.0f, 0.0f, -300.0f ),
				"EC-01: a texture spot reads its five vectors as before" );

	// DP-EC-01: the editor writes every emit_* key back from the block it parsed ( G0 section 2, "Writers" ), so it
	// reads them all ( EM_ParseAllFromDict ): editing a light leaves a key its shape, pattern or effect does not
	// use exactly as it was, so switching back brings the authored value
	static const char* const keptOmniKeys[][ 2 ] =
	{
		{ "emit_cone", "30" }, { "emit_penumbra", "0.9" }, { "emit_square", "8" },
		{ "emit_pattern_strength", "0.6" }, { "emit_pattern_scale", "3" }, { "emit_pattern_phase", "0.25" },
		{ "emit_effect_speed", "4" }, { "emit_effect_amount", "0.5" }, { "emit_effect_phase", "0.75" },
	};
	static const char* const keptSunKeys[][ 2 ] =
	{
		{ "emit_falloff", "linear" }, { "emit_size", "40" }, { "emit_start", "12" },
	};
	const int numKeptOmni = sizeof( keptOmniKeys ) / sizeof( keptOmniKeys[ 0 ] );
	const int numKeptSun = sizeof( keptSunKeys ) / sizeof( keptSunKeys[ 0 ] );
	idDict keptOmni;
	keptOmni.Set( "classname", "light" );
	keptOmni.Set( "origin", "0 0 0" );
	keptOmni.Set( "emitter", "1" );
	keptOmni.Set( "emit_shape", "omni" );
	keptOmni.Set( "light_radius", "300 300 300" );
	keptOmni.Set( "emit_pattern", "none" );
	keptOmni.Set( "emit_effect", "none" );
	for( int i = 0; i < numKeptOmni; i++ )
	{
		keptOmni.Set( keptOmniKeys[ i ][ 0 ], keptOmniKeys[ i ][ 1 ] );
	}
	idDict keptSun;
	keptSun.Set( "classname", "light" );
	keptSun.Set( "origin", "0 0 0" );
	keptSun.Set( "emitter", "1" );
	keptSun.Set( "emit_shape", "sun" );
	keptSun.Set( "parallel", "1" );
	keptSun.Set( "light_radius", "2048 2048 1024" );
	keptSun.Set( "light_center", "4 4 32" );
	for( int i = 0; i < numKeptSun; i++ )
	{
		keptSun.Set( keptSunKeys[ i ][ 0 ], keptSunKeys[ i ][ 1 ] );
	}

	// the edit: a colour change, then the editor's write
	LightInfo keptOmniLight;
	keptOmniLight.FromDict( &keptOmni );
	keptOmniLight.color.Set( 0.5f, 0.25f, 1.0f );
	idDict keptOmniWritten;
	keptOmniLight.ToDict( &keptOmniWritten );
	LightInfo keptSunLight;
	keptSunLight.FromDict( &keptSun );
	keptSunLight.color.Set( 0.5f, 0.25f, 1.0f );
	idDict keptSunWritten;
	keptSunLight.ToDict( &keptSunWritten );

	bool keptAll = true;
	for( int i = 0; i < numKeptOmni; i++ )
	{
		const char* written = keptOmniWritten.GetString( keptOmniKeys[ i ][ 0 ], keptOmniKeys[ i ][ 1 ] );
		if( idStr::Cmp( written, keptOmniKeys[ i ][ 1 ] ) != 0 )
		{
			common->Printf( "le_selfTest DP-EC-01 omni: %s written \"%s\", was \"%s\"\n", keptOmniKeys[ i ][ 0 ], written, keptOmniKeys[ i ][ 1 ] );
			keptAll = false;
		}
	}
	for( int i = 0; i < numKeptSun; i++ )
	{
		const char* written = keptSunWritten.GetString( keptSunKeys[ i ][ 0 ], keptSunKeys[ i ][ 1 ] );
		if( idStr::Cmp( written, keptSunKeys[ i ][ 1 ] ) != 0 )
		{
			common->Printf( "le_selfTest DP-EC-01 sun: %s written \"%s\", was \"%s\"\n", keptSunKeys[ i ][ 0 ], written, keptSunKeys[ i ][ 1 ] );
			keptAll = false;
		}
	}
	test.Check( keptAll, "DP-EC-01: editing an omni leaves its cone keys and a none pattern's and a none effect's three keys as they were; editing a sun leaves its falloff, size and start" );

	// the two entries agree in every field the light uses ( G0 section 3, "Two entries" ): an omni, a spot with a
	// pattern and an effect, a sun; the dicts carry every key, so the full read has something to differ on
	idDict both;
	both.Set( "emitter", "1" );
	both.Set( "emit_falloff", "exponential" );
	both.Set( "emit_size", "40" );
	both.Set( "emit_start", "12" );
	both.Set( "emit_clamp", "0" );
	both.Set( "emit_cone", "50 30" );
	both.Set( "emit_penumbra", "0.4" );
	both.Set( "emit_square", "6" );
	both.Set( "emit_pattern_strength", "0.6" );
	both.Set( "emit_pattern_scale", "3" );
	both.Set( "emit_pattern_phase", "0.25" );
	both.Set( "emit_effect_speed", "4" );
	both.Set( "emit_effect_amount", "0.5" );
	both.Set( "emit_effect_phase", "0.75" );
	bool entriesAgree = true;
	for( int c = 0; c < 3; c++ )
	{
		both.Set( "emit_shape", ( c == 0 ) ? "omni" : ( c == 1 ) ? "spot" : "sun" );
		both.Set( "emit_pattern", ( c == 1 ) ? "caustic" : "none" );
		both.Set( "emit_effect", ( c == 1 ) ? "pulse" : "none" );
		emitterData_t game;
		emitterData_t all;
		EM_ParseFromDict( &both, &game );
		EM_ParseAllFromDict( &both, &all );
		bool same = game.enabled == all.enabled && game.shape == all.shape && game.pattern == all.pattern && game.effect == all.effect
					&& game.energyClamp == all.energyClamp;
		if( game.shape != EM_SUN )
		{
			same = same && game.falloff == all.falloff && game.size == all.size && game.start == all.start;
		}
		if( game.shape == EM_SPOT )
		{
			same = same && game.coneH == all.coneH && game.coneV == all.coneV && game.tanHalfH == all.tanHalfH && game.tanHalfV == all.tanHalfV
				   && game.penumbra == all.penumbra && game.squareness == all.squareness;
		}
		if( game.pattern != EMP_NONE )
		{
			same = same && game.patternStrength == all.patternStrength && game.patternScale == all.patternScale && game.patternPhase == all.patternPhase;
		}
		if( game.effect != EME_NONE )
		{
			same = same && game.effectSpeed == all.effectSpeed && game.effectAmount == all.effectAmount && game.effectPhase == all.effectPhase;
		}
		entriesAgree = entriesAgree && same && ( c != 1 || ( game.pattern == EMP_CAUSTIC && game.effect == EME_PULSE && game.coneH == 50.0f ) );
	}
	test.Check( entriesAgree, "DP-EC-01: EM_ParseFromDict and EM_ParseAllFromDict give the same block in every field an omni, a spot with a pattern and an effect, and a sun use" );

	// ---- EC-02: the shadow projection from the apex's inverse against one built with a general inverse of
	// the bulb's frame ( what the derive did before ), relative to the largest element
	struct ec02Spot_t
	{
		idVec3		origin;
		idAngles	angles;
		float		range;
	};
	const ec02Spot_t spots[] =
	{
		{ idVec3( 0.0f, 0.0f, 0.0f ), idAngles( 0.0f, 0.0f, 0.0f ), 256.0f },
		{ idVec3( 120.0f, -64.0f, 32.0f ), idAngles( 90.0f, 0.0f, 0.0f ), 512.0f },
		{ idVec3( 300.0f, 200.0f, -100.0f ), idAngles( 33.0f, 127.0f, -41.0f ), 300.0f },
		{ idVec3( 100000.0f, 0.0f, 0.0f ), idAngles( 0.0f, 0.0f, 0.0f ), 256.0f },
		{ idVec3( 100000.0f, -70000.0f, 2000.0f ), idAngles( 17.0f, 211.0f, 63.0f ), 1024.0f },
	};
	idDict ec02Keys;
	ec02Keys.Set( "emitter", "1" );
	ec02Keys.Set( "emit_shape", "spot" );
	ec02Keys.Set( "emit_cone", "50 30" );
	emitterData_t ec02Spot;
	EM_ParseFromDict( &ec02Keys, &ec02Spot );
	float worstRelative = 0.0f;
	const int numSpots = sizeof( spots ) / sizeof( spots[ 0 ] );
	for( int s = 0; s < numSpots; s++ )
	{
		const idMat3 axis = spots[ s ].angles.ToMat3();
		const float pullBack = Max( 8.0f, spots[ s ].range / 512.0f );

		idRenderMatrix apexMatrix;
		idRenderMatrix::CreateFromOriginAxis( spots[ s ].origin - axis[0] * pullBack, axis, apexMatrix );
		idRenderMatrix inverseApex;
		idRenderMatrix::Inverse( apexMatrix, inverseApex );
		idRenderMatrix got;
		R_EmitterSpotShadowProject( ec02Spot, spots[ s ].range, pullBack, inverseApex, got );

		idRenderMatrix bulbMatrix;
		idRenderMatrix::CreateFromOriginAxis( spots[ s ].origin, axis, bulbMatrix );
		idRenderMatrix inverseBulb;
		idRenderMatrix::Inverse( bulbMatrix, inverseBulb );
		idRenderMatrix want;
		R_EmitterSpotShadowProject( ec02Spot, spots[ s ].range, 0.0f, inverseBulb, want );

		float largest = 0.0f;
		float difference = 0.0f;
		for( int i = 0; i < 4; i++ )
		{
			for( int j = 0; j < 4; j++ )
			{
				largest = Max( largest, idMath::Fabs( want[ i ][ j ] ) );
				difference = Max( difference, idMath::Fabs( got[ i ][ j ] - want[ i ][ j ] ) );
			}
		}
		const float relative = ( largest > 0.0f ) ? difference / largest : difference;
		common->Printf( "le_selfTest EC-02 spot %d: origin %s, largest element %g, largest difference %g, relative %g\n", s,
						spots[ s ].origin.ToString( 0 ), largest, difference, relative );
		worstRelative = Max( worstRelative, relative );
	}
	common->Printf( "le_selfTest EC-02: largest shadow-projection difference relative to the largest element: %g\n", worstRelative );
	test.Check( worstRelative < 1e-5f, "EC-02: a spot's shadow projection from the apex's inverse matches a general inverse of the bulb's frame" );
}
//puncho end

// the opening mode follows le_startEasy; runs Open and Close on the tool, so only while it is closed
static void SelfTestOpenMode( LightSelfTest& test )
{
	LightEditor& editor = LightEditor::Instance();
	if( editor.IsOpen() )
	{
		common->Printf( "SKIP Open: the editor is open, le_startEasy not checked\n" );
		return;
	}

	const bool startEasy = le_startEasy.GetBool();

	le_startEasy.SetBool( false );
	editor.Open();
	const bool opensHidden = editor.IsOpen() && !editor.EasyModeActive() && !editor.IsShown();
	editor.Close();

	le_startEasy.SetBool( true );
	editor.Open();
	const bool opensEasy = editor.EasyModeActive() && editor.IsShown();
	editor.Close();

	le_startEasy.SetBool( startEasy );
	test.Check( opensHidden && opensEasy && !editor.IsOpen(), "Open: le_startEasy 0 shows nothing until a pick, 1 opens easy mode" );
}

// V7: the Fog tab's keys ( round trips, defaults, another light's shaderParm3 ), its density mapping, its material list,
// and a type switch that keeps the keys
static void SelfTestFogKeys( LightSelfTest& test )
{
	LightInfo first;
	LightInfo second;
	idDict written;

	idDict fog;
	fog.Set( "classname", "light" );
	fog.Set( "light_radius", "128 128 128" );
	fog.Set( "texture", "fogs/basicFog" );
	fog.Set( "_color", "0.3 0.35 0.4" );
	fog.Set( "shaderParm3", "600" );
	fog.Set( "fog_albedo", "0.6" );
	fog.Set( "fog_emission", "0.5" );
	fog.Set( "fog_edge", "64" );
	fog.Set( "volumetric", "2" );
	const bool fogSame = SelfTestRoundTrip( fog, first, second, written );
	test.Check( fogSame && idStr::Cmp( written.GetString( "fog_albedo" ), "0.6" ) == 0 && idStr::Cmp( written.GetString( "fog_emission" ), "0.5" ) == 0
				&& idStr::Cmp( written.GetString( "fog_edge" ), "64" ) == 0 && idStr::Cmp( written.GetString( "volumetric" ), "2" ) == 0
				&& first.fogParm3 == 600.0f && first.fogAlbedo == 0.6f && first.fogEmission == 0.5f && first.fogEdge == 64.0f && first.volumetricMode == 2
				&& second.fogAlbedo == first.fogAlbedo && second.fogEmission == first.fogEmission && second.fogEdge == first.fogEdge
				&& second.volumetricMode == first.volumetricMode && idStr::Cmp( written.GetString( "shaderParm3" ), "600" ) == 0,
				"V7 FK-01: each fog key round trips; shaderParm3 is written back as read when the Fog tab did not change it" );

	idDict plain;
	plain.Set( "classname", "light" );
	plain.Set( "light_radius", "128 128 128" );
	plain.Set( "texture", "fogs/basicFog" );
	plain.Set( "fog_emission", "1" );
	plain.Set( "fog_edge", "0" );
	plain.Set( "volumetric", "0" );
	SelfTestRoundTrip( plain, first, second, written );
	test.Check( SelfTestDeletes( written, "fog_albedo" ) && SelfTestDeletes( written, "fog_emission" ) && SelfTestDeletes( written, "fog_edge" )
				&& SelfTestDeletes( written, "volumetric" ) && !first.fogAlbedoOwn && !second.fogAlbedoOwn,
				"V7 FK-02: a default writes no key and deletes a stale one ( WP-J23: a light without fog_albedo has none of its own )" );

	// TRACK J ( WP-J23 ): fog_albedo 0 is the light's own ( no longer the default: that is r_volumetricFogLightAlbedo ) and
	// round trips as 0
	plain.Set( "fog_albedo", "0" );
	const bool zeroSame = SelfTestRoundTrip( plain, first, second, written );
	test.Check( zeroSame && first.fogAlbedoOwn && second.fogAlbedoOwn && first.fogAlbedo == 0.0f && idStr::Cmp( written.GetString( "fog_albedo" ), "0" ) == 0,
				"WP-J23 FK-02b: fog_albedo 0 is kept as the light's own and written back as 0" );
	// Neon's review 2: the own box unticked deletes the key; the editor and the game's parse agree on what is a key of the
	// light's own ( absent, empty, not a number and NaN are none: the cvar's albedo ), and on its value where it is
	first.fogAlbedoOwn = false;
	written.Clear();
	first.ToDict( &written );
	const bool untickDeletes = SelfTestDeletes( written, "fog_albedo" );
	plain.Delete( "fog_albedo" );
	static const char* albedoTexts[] = { NULL, "", "0", "0.6", "1.5", "-2", "nan", "abc", "0.25abc" };
	static const bool albedoOwn[] = { false, false, true, true, true, true, false, false, true };
	bool parity = true;
	for( int i = 0; i < 9; i++ )
	{
		idDict d = plain;
		if( albedoTexts[i] != NULL )
		{
			d.Set( "fog_albedo", albedoTexts[i] );
		}
		LightInfo read;
		read.FromDict( &d );
		renderLight_t parsed;
		memset( &parsed, 0, sizeof( parsed ) );
		gameEdit->ParseSpawnArgsToRenderLight( &d, &parsed );
		parity &= read.fogAlbedoOwn == albedoOwn[i] && ( parsed.fogAlbedoOwn != 0 ) == albedoOwn[i]
				  && ( !albedoOwn[i] || read.fogAlbedo == parsed.fogAlbedo );
	}
	test.Check( untickDeletes && parity, "WP-J23 FK-02c: unticking Own albedo deletes fog_albedo; the editor and the game read the same keys as the light's own, with the same value" );

	idDict texture;
	texture.Set( "classname", "light" );
	texture.Set( "light_radius", "128 128 128" );
	texture.Set( "texture", "lights/squarelight1" );
	texture.Set( "shaderParm3", "0.25" );
	SelfTestRoundTrip( texture, first, second, written );
	bool textureKept = idStr::Cmp( written.GetString( "shaderParm3" ), "0.25" ) == 0;
	// review CN4-3: a density edit flagged on a light that is no fog light writes nothing new ( QR3-1 )
	first.fogParm3 = 300.0f;
	first.fogParm3Edited = true;
	written.Clear();
	first.ToDict( &written );
	textureKept &= idStr::Cmp( written.GetString( "shaderParm3" ), "0.25" ) == 0;
	idDict emitter;
	emitter.Set( "classname", "light" );
	emitter.Set( "emitter", "1" );
	emitter.Set( "emit_shape", "omni" );
	emitter.Set( "light_radius", "200 200 200" );
	emitter.Set( "shaderParm3", "7" );
	SelfTestRoundTrip( emitter, first, second, written );
	test.Check( textureKept && idStr::Cmp( written.GetString( "shaderParm3" ), "7" ) == 0, "V7 FK-03: a texture light's and an emitter's shaderParm3 is written back as read, never changed" );

	first.FromDict( &fog );
	first.fogParm3 = 250.0f;
	first.fogParm3Edited = true;
	written.Clear();
	first.ToDict( &written );
	test.Check( idStr::Cmp( written.GetString( "shaderParm3" ), "250" ) == 0, "V7 FK-04: a density changed in the Fog tab writes shaderParm3" );

	idDict faint = fog;
	faint.Set( "shaderParm3", "0.5" );
	SelfTestRoundTrip( faint, first, second, written );
	first.fogParm3Edited = true;
	written.Clear();
	first.ToDict( &written );
	test.Check( first.fogParm3 == 0.5f && LightFogFaint( first.fogParm3 ) && !LightFogFaint( 1.0f ) && !LightFogFaint( 600.0f )
				&& idStr::Cmp( written.GetString( "shaderParm3" ), "0.5" ) == 0, "V7 FK-05: a shaderParm3 of 0.5 opens in the Faint form and comes back as 0.5" );

	test.Check( idMath::Fabs( LightFogDensityToDistance( 0.0f ) - 8192.0f ) < 0.05f && idMath::Fabs( LightFogDensityToDistance( 50.0f ) - 512.0f ) < 0.05f
				&& idMath::Fabs( LightFogDensityToDistance( 100.0f ) - 32.0f ) < 0.05f && idMath::Fabs( LightFogDistanceToDensity( 8192.0f ) ) < 0.01f
				&& idMath::Fabs( LightFogDistanceToDensity( 512.0f ) - 50.0f ) < 0.01f && idMath::Fabs( LightFogDistanceToDensity( 32.0f ) - 100.0f ) < 0.01f,
				"V7 FK-06: the density slider and the distance are inverses at 0, 50 and 100 ( 8,192, 512, 32 )" );

	const idMaterial* basicFog = declManager->FindMaterial( "fogs/basicFog", false );
	const idMaterial* pitFog = declManager->FindMaterial( "fogs/pitFog", false );
	test.Check( basicFog != NULL && basicFog->IsFogLight() && pitFog != NULL && !pitFog->IsFogLight(),
				"V7 FK-07: the fog material test ( IsFogLight, which LoadLightTextures' fog list uses ) takes fogs/basicFog and not fogs/pitFog" );

	first.FromDict( &fog );
	first.DefaultProjected();
	// WP-J23 ( Neon's review 2 ): and the albedo's own flag, also for an own 0
	idDict fogZero = fog;
	fogZero.Set( "fog_albedo", "0" );
	second.FromDict( &fogZero );
	second.DefaultProjected();
	test.Check( first.fogParm3 == 600.0f && first.fogAlbedo == 0.6f && first.fogEmission == 0.5f && first.fogEdge == 64.0f && first.volumetricMode == 2
				&& first.fogAlbedoOwn && second.fogAlbedoOwn && second.fogAlbedo == 0.0f,
				"V7 FK-08: a type switch keeps the fog keys ( WP-J23: an own albedo, 0 included )" );

	// review CN3-4: "Make it a fog light" writes the texture ( and an emitter's kind ) and no fog key, no shaderParm3
	// review O2-5: the whole written dict before and after; only the texture may differ
	texture.Set( "fog_albedo", "0.3" );
	first.FromDict( &texture );
	idDict before;
	first.ToDict( &before );
	LightMakeFogLight( first );
	written.Clear();
	first.ToDict( &written );
	bool onlyTexture = written.GetNumKeyVals() == before.GetNumKeyVals();
	for( int i = 0; i < written.GetNumKeyVals(); i++ )
	{
		const idKeyValue* kv = written.GetKeyVal( i );
		onlyTexture &= kv->GetKey().Icmp( "texture" ) == 0 || idStr::Cmp( before.GetString( kv->GetKey() ), kv->GetValue() ) == 0;
	}
	const bool textureMade = idStr::Cmp( written.GetString( "texture" ), "fogs/basicFog" ) == 0 && onlyTexture;
	first.FromDict( &emitter );
	LightMakeFogLight( first );
	written.Clear();
	first.ToDict( &written );
	test.Check( textureMade && !first.emitter.enabled && idStr::Cmp( written.GetString( "texture" ), "fogs/basicFog" ) == 0
				&& idStr::Cmp( written.GetString( "shaderParm3" ), "7" ) == 0 && LightIsFogLight( first ),
				"V7 FK-09: Make it a fog light changes a texture light's texture alone, makes an emitter a texture light with the fog material, shaderParm3 as read" );

	// reviews CN3-1, O2-1: Cancel writes original.ToDict: a light without shaderParm3 that the tab edits gets the key removed
	// again; after a save ( original = cur ) the saved density stays
	idDict bare = fog;
	bare.Delete( "shaderParm3" );
	LightInfo original;
	original.FromDict( &bare );
	first = original;
	first.fogParm3 = 300.0f;
	first.fogParm3Edited = true;
	written.Clear();
	original.ToDict( &written );
	const bool cancelRemoves = SelfTestDeletes( written, "shaderParm3" );
	original = first;
	written.Clear();
	original.ToDict( &written );
	test.Check( cancelRemoves && idStr::Cmp( written.GetString( "shaderParm3" ), "300" ) == 0,
				"V7 FK-10: Cancel removes a density the light did not have, and keeps one saved before it" );

	// review O2-5: volumetric 1 round trips
	idDict always = fog;
	always.Set( "volumetric", "1" );
	test.Check( SelfTestRoundTrip( always, first, second, written ) && first.volumetricMode == 1 && idStr::Cmp( written.GetString( "volumetric" ), "1" ) == 0,
				"V7 FK-11: volumetric 1 is read and written back" );

	// ---- WP-J21: the emitter's switch, emit_glow, round trips on a fog light and on a texture light, where it makes no
	// emitter block; its default writes no key; a type switch keeps it ----
	idDict noGlowFog = fog;
	noGlowFog.Set( "emit_glow", "0" );
	const bool noGlowFogSame = SelfTestRoundTrip( noGlowFog, first, second, written );
	test.Check( noGlowFogSame && !first.emitGlow && !second.emitGlow && idStr::Cmp( written.GetString( "emit_glow" ), "0" ) == 0,
				"WP-J21 FK-12: emit_glow 0 is read and written back on a fog light" );

	idDict noGlowTexture = texture;
	noGlowTexture.Set( "emit_glow", "0" );
	const bool noGlowTextureSame = SelfTestRoundTrip( noGlowTexture, first, second, written );
	const bool noBlock = !first.hasEmitterBlock && !first.emitter.enabled && !second.emitGlow && !HasEmitterBlockKey( written, "emit" );
	LightInfo seeded;
	seeded.FromDict( &noGlowTexture );
	SwitchToEmitter( seeded, noGlowTexture );
	LightInfo seededPlain;
	seededPlain.FromDict( &texture );
	SwitchToEmitter( seededPlain, texture );
	test.Check( noGlowTextureSame && noBlock && idStr::Cmp( written.GetString( "emit_glow" ), "0" ) == 0 && !seeded.emitGlow
				&& memcmp( &seeded.emitter, &seededPlain.emitter, sizeof( seeded.emitter ) ) == 0,
				"WP-J21 FK-13: on a texture light emit_glow 0 round trips and is no emitter block; the Emitter tab seeds the light as without it" );

	idDict noCausticsTexture = texture;
	noCausticsTexture.Set( "emit_caustics", "0" );
	LightInfo noCaustics;
	noCaustics.FromDict( &noCausticsTexture );
	idDict noCausticsCommit;
	LightCommitDict( noCaustics, &noCausticsTexture, noCausticsCommit );
	test.Check( !noCaustics.hasEmitterBlock && !HasEmitterBlockKey( noCausticsCommit, "emit" ) && idStr::Cmp( noCausticsCommit.GetString( "emit_caustics" ), "0" ) == 0,
				"emit_caustics 0 on a texture light is kept and is no emitter block" );

	idDict glowing = fog;
	glowing.Set( "emit_glow", "1" );
	SelfTestRoundTrip( glowing, first, second, written );
	test.Check( first.emitGlow && second.emitGlow && SelfTestDeletes( written, "emit_glow" ),
				"WP-J21 FK-14: emit_glow 1, the default, writes no key and deletes a stale one" );

	first.FromDict( &noGlowFog );
	first.DefaultProjected();
	test.Check( !first.emitGlow, "WP-J21 FK-15: a type switch keeps emit_glow" );
	// ---- END WP-J21 ----

	// ---- WP-L1: mediaShadows spawnarg round trips, default 0 deletes key, kept on type switch, and matches ParseSpawnArgsToRenderLight ----
	idDict mediaShadowTex = texture;
	mediaShadowTex.Set( "mediaShadows", "1" );
	renderLight_t parsedMediaShadow = {};
	gameEdit->ParseSpawnArgsToRenderLight( &mediaShadowTex, &parsedMediaShadow );
	const bool msOnSame = SelfTestRoundTrip( mediaShadowTex, first, second, written );
	test.Check( msOnSame && first.mediaShadows && second.mediaShadows && parsedMediaShadow.mediaShadows == 1
				&& idStr::Cmp( written.GetString( "mediaShadows" ), "1" ) == 0,
				"WP-L1 FK-16: mediaShadows 1 round trips and matches ParseSpawnArgsToRenderLight" );
	idDict mediaShadowOff = texture;
	mediaShadowOff.Set( "mediaShadows", "0" );
	renderLight_t parsedMediaOff = {};
	gameEdit->ParseSpawnArgsToRenderLight( &mediaShadowOff, &parsedMediaOff );
	SelfTestRoundTrip( mediaShadowOff, first, second, written );
	test.Check( !first.mediaShadows && !second.mediaShadows && parsedMediaOff.mediaShadows == 0
				&& SelfTestDeletes( written, "mediaShadows" ),
				"WP-L1 FK-17: mediaShadows 0, the default, writes no key and deletes a stale one" );
	first.FromDict( &mediaShadowTex );
	first.DefaultProjected();
	test.Check( first.mediaShadows, "WP-L1 FK-18: a type switch keeps mediaShadows" );
	// ---- END WP-L1 ----

	// ---- WP-J27: the light's own bloom, the bloom_* keys ( LightBloom ): defaults write no key and delete stale ones; a star and
	// a glow round trip and keep the other shape's keys; the hot boost is the light's own only with its key; clamps and values
	// that are not numbers read as idLight::ParseBloomStyle reads them; a type switch and the kind tabs keep the keys; they are
	// no emitter block; Cancel takes them off a light that had none; a shape switch keeps the other shape's values ----
	static const char* const bloomKeys[] =
	{
		BLOOM_KEY_SHAPE, BLOOM_KEY_INTENSITY, BLOOM_KEY_HOT_BOOST, BLOOM_KEY_SPIKES, BLOOM_KEY_SPIKE_ROTATION, BLOOM_KEY_SPIKE_RADIUS,
		BLOOM_KEY_SPIKE_BLUR, BLOOM_KEY_SPIKE_SPREAD, BLOOM_KEY_SPIKE_RATIO, BLOOM_KEY_SPIKE_RINGING, BLOOM_KEY_SPIKE_SHIFT,
		BLOOM_KEY_SPIKE_FALLOFF, BLOOM_KEY_GLOW_RADIUS, BLOOM_KEY_GLARE
	};
	static const int numBloomKeys = sizeof( bloomKeys ) / sizeof( bloomKeys[ 0 ] );

	idDict bloomDefaults = texture;
	bloomDefaults.Set( BLOOM_KEY_SHAPE, "0" );
	bloomDefaults.Set( BLOOM_KEY_INTENSITY, "1" );
	bloomDefaults.Set( BLOOM_KEY_SPIKES, "3" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_ROTATION, "0.5" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_RADIUS, "0" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_BLUR, "0" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_SPREAD, "0" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_RATIO, "0" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_RINGING, "0.75" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_SHIFT, "0.1" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_FALLOFF, "0" );
	bloomDefaults.Set( BLOOM_KEY_GLOW_RADIUS, "1" );
	bloomDefaults.Set( BLOOM_KEY_GLARE, "0" );
	SelfTestRoundTrip( bloomDefaults, first, second, written );
	bool bloomAllDeleted = true;
	for( int i = 0; i < numBloomKeys; i++ )
	{
		bloomAllDeleted &= SelfTestDeletes( written, bloomKeys[ i ] );
	}
	LightBloom viewBloom;
	viewBloom.Defaults();
	test.Check( bloomAllDeleted && first.bloom.Same( viewBloom ) && second.bloom.Same( viewBloom ),
				"WP-J27 FK-16: every bloom key at its default writes no key and deletes a stale one" );

	idDict bloomStar = texture;
	bloomStar.Set( BLOOM_KEY_SHAPE, "1" );
	bloomStar.Set( BLOOM_KEY_INTENSITY, "2.5" );
	bloomStar.Set( BLOOM_KEY_SPIKES, "5" );
	bloomStar.Set( BLOOM_KEY_SPIKE_ROTATION, "0.25" );
	bloomStar.Set( BLOOM_KEY_SPIKE_RADIUS, "0.6" );
	bloomStar.Set( BLOOM_KEY_SPIKE_BLUR, "0.3" );
	bloomStar.Set( BLOOM_KEY_SPIKE_SPREAD, "0.2" );
	bloomStar.Set( BLOOM_KEY_SPIKE_RATIO, "-0.4" );
	bloomStar.Set( BLOOM_KEY_SPIKE_RINGING, "0.5" );
	bloomStar.Set( BLOOM_KEY_SPIKE_SHIFT, "0.3" );
	bloomStar.Set( BLOOM_KEY_SPIKE_FALLOFF, "0.7" );
	bloomStar.Set( BLOOM_KEY_GLOW_RADIUS, "0.4" );		// the glow's: it stays on a star
	const bool starSame = SelfTestRoundTrip( bloomStar, first, second, written );
	const LightBloom& star = first.bloom;
	test.Check( starSame && star.Same( second.bloom ) && star.shape == BLOOM_STYLE_STAR && star.intensity == 2.5f && star.spikes == 5
				&& star.spikeRotation == 0.25f && star.spikeRadius == 0.6f && star.spikeBlur == 0.3f && star.spikeSpread == 0.2f
				&& star.spikeRatio == -0.4f && star.spikeRinging == 0.5f && star.spikeShift == 0.3f && star.spikeFalloff == 0.7f
				&& star.glowRadius == 0.4f && idStr::Cmp( written.GetString( BLOOM_KEY_SHAPE ), "1" ) == 0
				&& idStr::Cmp( written.GetString( BLOOM_KEY_SPIKES ), "5" ) == 0 && idStr::Cmp( written.GetString( BLOOM_KEY_SPIKE_RATIO ), "-0.4" ) == 0
				&& idStr::Cmp( written.GetString( BLOOM_KEY_GLOW_RADIUS ), "0.4" ) == 0,
				"WP-J27 FK-17: a star with every value set round trips; the glow's key stays on it" );
	LightBloom starBloom = first.bloom;

	idDict bloomGlow = texture;
	bloomGlow.Set( BLOOM_KEY_SHAPE, "2" );
	bloomGlow.Set( BLOOM_KEY_INTENSITY, "0.5" );
	bloomGlow.Set( BLOOM_KEY_GLOW_RADIUS, "0.5" );
	bloomGlow.Set( BLOOM_KEY_GLARE, "0.25" );
	bloomGlow.Set( BLOOM_KEY_SPIKES, "6" );		// the star's: it stays on a glow
	const bool glowSame = SelfTestRoundTrip( bloomGlow, first, second, written );
	test.Check( glowSame && first.bloom.Same( second.bloom ) && first.bloom.shape == BLOOM_STYLE_GLOW && first.bloom.intensity == 0.5f
				&& first.bloom.glowRadius == 0.5f && first.bloom.glare == 0.25f && first.bloom.spikes == 6
				&& idStr::Cmp( written.GetString( BLOOM_KEY_SHAPE ), "2" ) == 0 && idStr::Cmp( written.GetString( BLOOM_KEY_GLARE ), "0.25" ) == 0
				&& idStr::Cmp( written.GetString( BLOOM_KEY_SPIKES ), "6" ) == 0,
				"WP-J27 FK-18: a glow round trips; the star's key stays on it" );

	SelfTestRoundTrip( texture, first, second, written );
	const bool hotAbsent = !first.bloom.hotBoostOwn && !second.bloom.hotBoostOwn && SelfTestDeletes( written, BLOOM_KEY_HOT_BOOST );
	idDict hotZero = texture;
	hotZero.Set( BLOOM_KEY_HOT_BOOST, "0" );
	SelfTestRoundTrip( hotZero, first, second, written );
	bool hotOwn = first.bloom.hotBoostOwn && first.bloom.hotBoost == 0.0f && second.bloom.hotBoostOwn && second.bloom.hotBoost == 0.0f
				  && idStr::Cmp( written.GetString( BLOOM_KEY_HOT_BOOST ), "0" ) == 0;
	first.bloom.hotBoostOwn = false;		// the tab's "Own hot boost" unticked
	written.Clear();
	first.ToDict( &written );
	hotOwn &= SelfTestDeletes( written, BLOOM_KEY_HOT_BOOST );
	idDict hotHigh = texture;
	hotHigh.Set( BLOOM_KEY_HOT_BOOST, "12" );
	SelfTestRoundTrip( hotHigh, first, second, written );
	const bool hotClamped = first.bloom.hotBoostOwn && first.bloom.hotBoost == 8.0f && idStr::Cmp( written.GetString( BLOOM_KEY_HOT_BOOST ), "8" ) == 0;
	idDict hotNan = texture;
	hotNan.Set( BLOOM_KEY_HOT_BOOST, "nan" );
	SelfTestRoundTrip( hotNan, first, second, written );
	const bool hotNanView = !first.bloom.hotBoostOwn && SelfTestDeletes( written, BLOOM_KEY_HOT_BOOST );
	test.Check( hotAbsent && hotOwn && hotClamped && hotNanView,
				"WP-J27 FK-19: without bloom_hot_boost the light takes the view's; 0 present is its own 0; unticking deletes it; 12 is 8; nan is as no key" );

	idDict bloomWild = texture;
	bloomWild.Set( BLOOM_KEY_SHAPE, "5" );
	bloomWild.Set( BLOOM_KEY_INTENSITY, "nan" );
	bloomWild.Set( BLOOM_KEY_SPIKES, "9" );
	bloomWild.Set( BLOOM_KEY_SPIKE_ROTATION, "nan" );
	bloomWild.Set( BLOOM_KEY_SPIKE_RATIO, "-3" );
	bloomWild.Set( BLOOM_KEY_GLARE, "2" );
	first.FromDict( &bloomWild );
	bool wildRead = first.bloom.shape == BLOOM_STYLE_VIEW && first.bloom.intensity == 1.0f && first.bloom.spikes == 7
					&& first.bloom.spikeRotation == 0.5f && first.bloom.spikeRatio == -1.0f && first.bloom.glare == 1.0f;
	bloomWild.Set( BLOOM_KEY_SHAPE, "-1" );
	bloomWild.Set( BLOOM_KEY_INTENSITY, "6" );
	bloomWild.Set( BLOOM_KEY_SPIKES, "0" );
	first.FromDict( &bloomWild );
	wildRead &= first.bloom.shape == BLOOM_STYLE_VIEW && first.bloom.intensity == 4.0f && first.bloom.spikes == 1;
	test.Check( wildRead, "WP-J27 FK-20: a shape other than 1 or 2 is the view's, a value out of range is clamped, one that is not a number takes its default" );

	first.FromDict( &bloomStar );
	first.DefaultProjected();
	const bool typeKept = first.bloom.Same( starBloom );
	LightInfo kind;
	kind.FromDict( &bloomStar );
	SwitchToEmitter( kind, bloomStar );
	idDict kindWritten;
	kind.ToDict( &kindWritten );
	const bool toEmitterKept = kind.emitter.enabled && kind.bloom.Same( starBloom ) && idStr::Cmp( kindWritten.GetString( BLOOM_KEY_SHAPE ), "1" ) == 0
							   && idStr::Cmp( kindWritten.GetString( BLOOM_KEY_SPIKES ), "5" ) == 0;
	SwitchToTexture( kind );
	kindWritten.Clear();
	kind.ToDict( &kindWritten );
	const bool toTextureKept = !kind.emitter.enabled && kind.bloom.Same( starBloom ) && idStr::Cmp( kindWritten.GetString( BLOOM_KEY_SHAPE ), "1" ) == 0
							   && idStr::Cmp( kindWritten.GetString( BLOOM_KEY_SPIKES ), "5" ) == 0;
	test.Check( typeKept && toEmitterKept && toTextureKept, "WP-J27 FK-21: a type switch, the Emitter tab and the Texture tab keep the bloom keys" );

	first.FromDict( &bloomStar );
	written.Clear();
	first.ToDict( &written );
	LightInfo seededStar;
	seededStar.FromDict( &bloomStar );
	SwitchToEmitter( seededStar, bloomStar );
	LightInfo seededBare;
	seededBare.FromDict( &texture );
	SwitchToEmitter( seededBare, texture );
	test.Check( !first.hasEmitterBlock && !first.emitter.enabled && !HasEmitterBlockKey( bloomStar, "emit" ) && !HasEmitterBlockKey( written, "emit" )
				&& memcmp( &seededStar.emitter, &seededBare.emitter, sizeof( seededStar.emitter ) ) == 0,
				"WP-J27 FK-22: the bloom keys are no emitter block; the Emitter tab seeds a light as without them" );

	LightInfo bareOriginal;
	bareOriginal.FromDict( &texture );
	first = bareOriginal;
	first.bloom = starBloom;
	first.bloom.hotBoostOwn = true;
	first.bloom.hotBoost = 2.0f;
	idDict edited = texture;
	written.Clear();
	first.ToDict( &written );
	SelfTestMerge( edited, written );		// the live preview
	const bool editApplied = edited.FindKey( BLOOM_KEY_SHAPE ) != NULL && edited.FindKey( BLOOM_KEY_HOT_BOOST ) != NULL;
	written.Clear();
	bareOriginal.ToDict( &written );
	SelfTestMerge( edited, written );		// Cancel
	test.Check( editApplied && edited.MatchPrefix( "bloom_" ) == NULL, "WP-J27 FK-23: Cancel takes every bloom key off a light that had none" );

	first.FromDict( &bloomStar );
	first.bloom.shape = BLOOM_STYLE_GLOW;		// the tab's Shape combo
	written.Clear();
	first.ToDict( &written );
	idDict switched = bloomStar;
	SelfTestMerge( switched, written );
	second.FromDict( &switched );
	const bool glowChosen = second.bloom.shape == BLOOM_STYLE_GLOW && idStr::Cmp( written.GetString( BLOOM_KEY_SHAPE ), "2" ) == 0;
	second.bloom.shape = BLOOM_STYLE_STAR;
	test.Check( glowChosen && second.bloom.Same( starBloom ), "WP-J27 FK-24: a shape switch keeps the other shape's values on the light; switching back restores them" );
	// ---- END WP-J27 ----
}

// ---- TRACK J ( WP-J10 ): the lamp's size and the shadow's softness ( lamp_radius and shadow_softness ): round trips, a
// default that writes no key, an explicit 1 that is a key of its own, the clamps and values that are not numbers, and a
// type switch that keeps them, all as idLight::ParseLightShapeKeys reads them ( d3xp/Light.cpp )
static void SelfTestLightShapeKeys( LightSelfTest& test )
{
	LightInfo first;
	LightInfo second;
	idDict written;

	idDict lamp;
	lamp.Set( "classname", "light" );
	lamp.Set( "light_radius", "128 128 128" );
	lamp.Set( "texture", "lights/squarelight1" );
	lamp.Set( "lamp_radius", "24" );
	lamp.Set( "shadow_softness", "2" );
	const bool lampSame = SelfTestRoundTrip( lamp, first, second, written );
	test.Check( lampSame && first.lampRadius == 24.0f && first.shadowSoftnessOwn && first.shadowSoftness == 2.0f
				&& idStr::Cmp( written.GetString( "lamp_radius" ), "24" ) == 0 && idStr::Cmp( written.GetString( "shadow_softness" ), "2" ) == 0
				&& second.lampRadius == first.lampRadius && second.shadowSoftnessOwn == first.shadowSoftnessOwn
				&& second.shadowSoftness == first.shadowSoftness,
				"WP-J10 LS-01: lamp_radius and shadow_softness round trip: parse, write, parse again gives the same fields" );

	idDict point = lamp;
	point.Set( "lamp_radius", "0" );
	point.Delete( "shadow_softness" );
	const bool pointSame = SelfTestRoundTrip( point, first, second, written );
	test.Check( pointSame && first.lampRadius == 0.0f && !first.shadowSoftnessOwn && SelfTestDeletes( written, "lamp_radius" )
				&& SelfTestDeletes( written, "shadow_softness" ),
				"WP-J10 LS-02: a 0 lamp and no shadow_softness write no key and delete a stale one" );

	idDict explicitOne = lamp;
	explicitOne.Set( "lamp_radius", "32" );
	explicitOne.Set( "shadow_softness", "1" );
	const bool explicitSame = SelfTestRoundTrip( explicitOne, first, second, written );
	test.Check( explicitSame && first.lampRadius == 32.0f && first.shadowSoftnessOwn && first.shadowSoftness == 1.0f
				&& idStr::Cmp( written.GetString( "lamp_radius" ), "32" ) == 0 && idStr::Cmp( written.GetString( "shadow_softness" ), "1" ) == 0,
				"WP-J10 LS-03: an explicit shadow_softness 1 is a key of its own, unlike no key at all" );

	// a value above the range clamps, and a negative, a nan or an empty value reads as no key: 0
	static const char* const radiusValues[] = { "500", "-4", "nan", "", "inf" };
	static const float radiusRead[] = { 256.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	// a value outside 0.4 to 4 clamps, and 0, a nan, an empty value or text is no key at all, which leaves the softness at 1
	static const char* const softnessValues[] = { "0.1", "16", "0", "nan", "", "abc" };
	static const bool softnessOwn[] = { true, true, false, false, false, false };
	static const float softnessRead[] = { 0.4f, 4.0f, 1.0f, 1.0f, 1.0f, 1.0f };
	static const int numRadiusValues = sizeof( radiusValues ) / sizeof( radiusValues[ 0 ] );
	static const int numSoftnessValues = sizeof( softnessValues ) / sizeof( softnessValues[ 0 ] );
	bool junkOK = true;
	for( int i = 0; i < numRadiusValues; i++ )
	{
		idDict junk = lamp;
		junk.Set( "lamp_radius", radiusValues[ i ] );
		junk.Delete( "shadow_softness" );
		first.FromDict( &junk );
		junkOK &= first.lampRadius == radiusRead[ i ];
	}
	for( int i = 0; i < numSoftnessValues; i++ )
	{
		idDict junk = lamp;
		junk.Delete( "lamp_radius" );
		junk.Set( "shadow_softness", softnessValues[ i ] );
		first.FromDict( &junk );
		junkOK &= first.shadowSoftnessOwn == softnessOwn[ i ] && first.shadowSoftness == softnessRead[ i ];
	}
	test.Check( junkOK, "WP-J10 LS-04: lamp_radius clamps to 256 and reads 0 for a negative, a nan, an inf or an empty value; shadow_softness clamps to 0.4 and 4 and is no key for 0, a nan, an empty value or text" );

	first.FromDict( &lamp );
	first.DefaultProjected();
	test.Check( first.lampRadius == 24.0f && first.shadowSoftnessOwn && first.shadowSoftness == 2.0f,
				"WP-J10 LS-05: a type switch keeps the lamp's radius and the shadow's softness" );

	// the game's own reader ( idGameEdit::ParseSpawnArgsToRenderLight -> ParseLightShapeKeys, d3xp/Light.cpp ), which the
	// renderer takes, over the same values: it must agree with the editor's on every one ( review G-1 of the Qwen pass )
	bool gameOK = true;
	for( int i = 0; i < numRadiusValues; i++ )
	{
		idDict junk = lamp;
		junk.Set( "lamp_radius", radiusValues[ i ] );
		junk.Delete( "shadow_softness" );
		renderLight_t parsed;
		gameEdit->ParseSpawnArgsToRenderLight( &junk, &parsed );
		first.FromDict( &junk );
		gameOK &= parsed.lampRadius == radiusRead[ i ] && parsed.lampRadius == first.lampRadius && parsed.shadowSoftness == 0.0f;
	}
	for( int i = 0; i < numSoftnessValues; i++ )
	{
		idDict junk = lamp;
		junk.Delete( "lamp_radius" );
		junk.Set( "shadow_softness", softnessValues[ i ] );
		renderLight_t parsed;
		gameEdit->ParseSpawnArgsToRenderLight( &junk, &parsed );
		first.FromDict( &junk );
		gameOK &= ( parsed.shadowSoftness > 0.0f ) == softnessOwn[ i ] && ( !softnessOwn[ i ] || parsed.shadowSoftness == softnessRead[ i ] )
				  && ( parsed.shadowSoftness > 0.0f ) == first.shadowSoftnessOwn && parsed.lampRadius == 0.0f;
	}
	{
		renderLight_t parsed;
		gameEdit->ParseSpawnArgsToRenderLight( &lamp, &parsed );
		gameOK &= parsed.lampRadius == 24.0f && parsed.shadowSoftness == 2.0f;
	}
	// the sun's angular diameter over the same two readers: it is read on every light, though the renderer takes it only on a sun
	static const char* const sunAngleValues[] = { "0.53", "45", "-1", "nan", "inf", "" };
	static const float sunAngleRead[] = { 0.53f, 30.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	static const int numSunAngleValues = sizeof( sunAngleValues ) / sizeof( sunAngleValues[ 0 ] );
	for( int i = 0; i < numSunAngleValues; i++ )
	{
		idDict junk = lamp;
		junk.Delete( "lamp_radius" );
		junk.Delete( "shadow_softness" );
		junk.Set( "sun_angle", sunAngleValues[ i ] );
		renderLight_t parsed;
		gameEdit->ParseSpawnArgsToRenderLight( &junk, &parsed );
		first.FromDict( &junk );
		gameOK &= parsed.sunAngle == sunAngleRead[ i ] && parsed.sunAngle == first.sunAngle;
	}
	test.Check( gameOK, "WP-J10 LS-06: the game's parser ( ParseLightShapeKeys ) reads every LS-04 value and every sun_angle as the editor does, and 24 / 2 as written" );

	// a sun's own angular diameter: the round trip, a 0 that writes no key, and the same clamps and values that are not numbers
	idDict sun;
	sun.Set( "classname", "light" );
	sun.Set( "parallel", "1" );
	sun.Set( "light_radius", "2048 2048 1024" );
	sun.Set( "light_center", "4 4 32" );
	sun.Set( "sun_angle", "0.53" );
	const bool sunSame = SelfTestRoundTrip( sun, first, second, written );
	const bool sunAngleSame = sunSame && first.lightType == LIGHT_SUN && first.sunAngle == 0.53f && second.sunAngle == 0.53f
				&& idStr::Cmp( written.GetString( "sun_angle" ), "0.53" ) == 0;

	idDict sunPoint = sun;
	sunPoint.Set( "sun_angle", "0" );
	const bool sunPointSame = SelfTestRoundTrip( sunPoint, first, second, written );
	const bool sunAngleNoKey = sunPointSame && first.sunAngle == 0.0f && SelfTestDeletes( written, "sun_angle" );

	// a value above the range clamps to 30, and a negative, a nan, an inf, an empty value or text reads as no key: 0
	static const char* const sunAngleJunkValues[] = { "45", "-1", "nan", "inf", "", "abc" };
	static const float sunAngleJunkRead[] = { 30.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	static const int numSunAngleJunkValues = sizeof( sunAngleJunkValues ) / sizeof( sunAngleJunkValues[ 0 ] );
	bool sunAngleOK = true;
	for( int i = 0; i < numSunAngleJunkValues; i++ )
	{
		idDict junk = sun;
		junk.Set( "sun_angle", sunAngleJunkValues[ i ] );
		first.FromDict( &junk );
		sunAngleOK &= first.sunAngle == sunAngleJunkRead[ i ];
	}
	test.Check( sunAngleSame && sunAngleNoKey && sunAngleOK,
				"WP-J10 LS-07: a sun's sun_angle round trips, a 0 writes no key and deletes a stale one, and it clamps to 30 and reads 0 for a negative, a nan, an inf, an empty value or text" );
}
// ---- END TRACK J ----

// ---- TRACK J ( J-d editor ): the panel's tint and intensity ( LE-TI-01 to 04 ) and a sun aimed by angle, in the panel and by
// the TrenchBroom keys sun_azimuth and sun_elevation ( LS-08 to LS-13 ), the keys as idLight's ParseSunAimKeys reads them
// ( d3xp/Light.cpp )
static void SelfTestTintAndSunAim( LightSelfTest& test )
{
	// ---- the tint and the intensity: the panel's frame is PanelTintSync, then an edit's PanelTintSet
	bool valid = false;
	idVec3 shown( 1.0f, 1.0f, 1.0f );
	idVec3 tint( 1.0f, 1.0f, 1.0f );
	float intensity = 1.0f;

	LightInfo warm;
	warm.DefaultPoint();
	warm.color.Set( 0.8f, 0.6f, 0.4f );
	const idVec3 warmColor = warm.color;
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	const bool readOK = valid && intensity == 1.0f && tint == warmColor;
	// the owner's case: the tint dragged down, a frame, and dragged back up
	tint = warmColor * 0.25f;
	PanelTintSet( warm, tint, intensity, shown );
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	const bool darkOK = intensity == 1.0f && warm.color.Compare( idVec3( 0.2f, 0.15f, 0.1f ), 1e-6f ) && tint.Compare( idVec3( 0.2f, 0.15f, 0.1f ), 1e-6f );
	tint = warmColor;
	PanelTintSet( warm, tint, intensity, shown );
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	test.Check( readOK && darkOK && intensity == 1.0f && warm.color == warmColor && tint == warmColor,
				"J-d editor LE-TI-01: a tint darkened and then restored leaves the intensity at 1 and gives the same _color back" );

	// blown out: the intensity above 1 over the same tint, a tint edit under it, and the intensity back down
	PanelTintSet( warm, tint, 3.0f, shown );
	intensity = 3.0f;
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	const bool blownOK = intensity == 3.0f && tint == warmColor && warm.color.Compare( idVec3( 2.4f, 1.8f, 1.2f ), 1e-5f );
	tint.Set( 0.5f, 0.5f, 1.0f );
	PanelTintSet( warm, tint, intensity, shown );
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	const bool blownTintOK = intensity == 3.0f && tint == idVec3( 0.5f, 0.5f, 1.0f ) && warm.color.Compare( idVec3( 1.5f, 1.5f, 3.0f ), 1e-5f );
	// off and on again: the tint is kept through an intensity of 0
	PanelTintSet( warm, tint, 0.0f, shown );
	intensity = 0.0f;
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	const bool offOK = warm.color == vec3_zero && intensity == 0.0f && tint == idVec3( 0.5f, 0.5f, 1.0f );
	PanelTintSet( warm, tint, 1.0f, shown );
	test.Check( blownOK && blownTintOK && offOK && warm.color == idVec3( 0.5f, 0.5f, 1.0f ),
				"J-d editor LE-TI-02: an intensity above 1 blows the light out past the tint, a tint edit keeps it, and an intensity of 0 keeps the tint" );

	// a stored _color below, at and above white splits into a tint of channels 0 to 1 and an intensity of 1 or more, and back
	static const idVec3 storedColors[] = { idVec3( 0.25f, 0.5f, 0.125f ), idVec3( 1.0f, 1.0f, 1.0f ), idVec3( 1.0f, 0.5f, 0.25f ),
										   idVec3( 2.0f, 1.0f, 0.5f ), idVec3( 0.3f, 6.0f, 1.5f ), idVec3( 0.0f, 0.0f, 0.0f )
										 };
	static const float storedIntensity[] = { 1.0f, 1.0f, 1.0f, 2.0f, 6.0f, 1.0f };
	static const int numStoredColors = sizeof( storedColors ) / sizeof( storedColors[ 0 ] );
	bool splitOK = true;
	for( int i = 0; i < numStoredColors; i++ )
	{
		idVec3 splitTint;
		float splitIntensity = 0.0f;
		PanelTintSplit( storedColors[ i ], splitTint, splitIntensity );
		LightInfo back;
		back.DefaultPoint();
		idVec3 backShown;
		PanelTintSet( back, splitTint, splitIntensity, backShown );
		splitOK &= splitIntensity == storedIntensity[ i ] && Max3( splitTint.x, splitTint.y, splitTint.z ) <= 1.0f
				   && back.color.Compare( storedColors[ i ], 1e-6f ) && backShown == back.color;
		// below and at white the tint is the colour itself, so the picker shows what the map holds
		splitOK &= ( storedIntensity[ i ] > 1.0f ) || splitTint == storedColors[ i ];
	}
	test.Check( splitOK, "J-d editor LE-TI-03: _color below, at and above white splits into its tint and an intensity of 1 or its excess, and tint * intensity gives it back" );

	// a colour changed from outside the two controls ( an undo, Cancel, the T modal ) is split afresh; an untouched one is not
	PanelTintSet( warm, idVec3( 0.2f, 0.2f, 0.2f ), 4.0f, shown );
	tint.Set( 0.2f, 0.2f, 0.2f );
	intensity = 4.0f;
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	const bool keptOK = intensity == 4.0f && tint == idVec3( 0.2f, 0.2f, 0.2f );
	warm.color.Set( 3.0f, 1.5f, 0.75f );
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	const bool outsideOK = intensity == 3.0f && tint.Compare( idVec3( 1.0f, 0.5f, 0.25f ), 1e-6f ) && shown == warm.color;
	valid = false;		// a selection ( Reset ) of a light with the colour the pair last stood for
	tint.Set( 0.75f, 0.375f, 0.1875f );
	intensity = 4.0f;
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	test.Check( keptOK && outsideOK && valid && intensity == 3.0f && tint.Compare( idVec3( 1.0f, 0.5f, 0.25f ), 1e-6f ),
				"J-d editor LE-TI-04: the pair is kept while _color is its own, and split again after a change from outside or a selection" );

	// ---- the sun's aim. The angles and the directions they stand for, negative components and both poles among them
	static const float aims[][ 2 ] = { { 0.0f, 45.0f }, { 90.0f, 0.0f }, { 180.0f, 30.0f }, { 225.0f, 60.0f }, { 315.0f, -30.0f },
									   { 135.0f, -75.0f }, { 30.0f, 90.0f }, { 200.0f, -90.0f }, { 359.5f, 0.5f }, { 45.0f, 35.2644f }
									 };
	static const int numAims = sizeof( aims ) / sizeof( aims[ 0 ] );
	const float root2 = idMath::Sqrt( 2.0f );
	bool aimOK = SunAimCenter( 0.0f, 45.0f, 2.0f ).Compare( idVec3( root2, 0.0f, root2 ), 1e-5f )
				 && SunAimCenter( 90.0f, 0.0f, 3.0f ).Compare( idVec3( 0.0f, 3.0f, 0.0f ), 1e-5f )
				 && SunAimCenter( 180.0f, 0.0f, 1.0f ).Compare( idVec3( -1.0f, 0.0f, 0.0f ), 1e-5f )
				 && SunAimCenter( 270.0f, 0.0f, 1.0f ).Compare( idVec3( 0.0f, -1.0f, 0.0f ), 1e-5f )
				 && SunAimCenter( 123.0f, 90.0f, 5.0f ).Compare( idVec3( 0.0f, 0.0f, 5.0f ), 1e-5f )
				 && SunAimCenter( 45.0f, -90.0f, 5.0f ).Compare( idVec3( 0.0f, 0.0f, -5.0f ), 1e-5f )
				 && SunAimCenter( 225.0f, -45.0f, 2.0f ).Compare( idVec3( -1.0f, -1.0f, -root2 ), 1e-5f );
	for( int i = 0; i < numAims; i++ )
	{
		float azimuth = 77.0f;
		float elevation = 0.0f;
		SunAimFromCenter( SunAimCenter( aims[ i ][ 0 ], aims[ i ][ 1 ], 48.0f ), azimuth, elevation );
		const bool pole = idMath::Fabs( aims[ i ][ 1 ] ) == 90.0f;
		// at a pole the direction holds no azimuth, and the one passed in is kept
		aimOK &= SelfTestNear( elevation, aims[ i ][ 1 ], 1e-3f ) && SelfTestNear( azimuth, pole ? 77.0f : aims[ i ][ 0 ], 1e-3f );
	}
	{
		float azimuth = 77.0f;
		float elevation = 0.0f;
		SunAimFromCenter( vec3_zero, azimuth, elevation );
		aimOK &= elevation == 90.0f && azimuth == 77.0f && SunAimLength( vec3_zero ) == SUN_AIM_DEFAULT_LENGTH
				 && SelfTestNear( SunAimLength( idVec3( 3.0f, 4.0f, 12.0f ) ), 13.0f, 1e-4f );
		aimOK &= SunAimWrapAzimuth( 360.0f ) == 360.0f && SunAimWrapAzimuth( 0.0f ) == 0.0f && SelfTestNear( SunAimWrapAzimuth( -90.0f ), 270.0f, 1e-4f )
				 && SelfTestNear( SunAimWrapAzimuth( 765.0f ), 45.0f, 1e-4f );
		aimOK &= idStr::Cmp( SunAimKeyText( 29.999998f ), "30" ) == 0 && idStr::Cmp( SunAimKeyText( 359.99997f ), "0" ) == 0
				 && idStr::Cmp( SunAimKeyText( -0.0001f ), "0" ) == 0 && idStr::Cmp( SunAimKeyText( -37.5f ), "-37.5" ) == 0
				 && idStr::Cmp( SunAimKeyText( 100.0f ), "100" ) == 0 && idStr::Cmp( SunAimKeyText( 0.125f ), "0.125" ) == 0;
	}
	test.Check( aimOK, "J-d editor LS-08: azimuth 0 = +X and 90 = +Y, the elevation above the horizon; a direction gives its angles back, negative components and the poles too, where the azimuth is kept; the wrap and the key text" );

	// the game's reader ( idGameEdit::ParseSpawnArgsToRenderLight -> ParseSunAimKeys ) against the editor's over every aim, on a
	// texture sun with a light_center ( its length kept ), on one without ( length 64 ) and on an emitter sun
	idDict sun;
	sun.Set( "classname", "light" );
	sun.Set( "parallel", "1" );
	sun.Set( "light_radius", "2048 2048 1024" );
	sun.Set( "light_center", "-3 4 -12" );
	sun.Set( "texture", "lights/squarelight1" );
	idDict bareSun = sun;
	bareSun.Delete( "light_center" );
	idDict emitterSun = bareSun;
	emitterSun.Delete( "parallel" );
	emitterSun.Delete( "texture" );
	emitterSun.Set( "emitter", "1" );
	emitterSun.Set( "emit_shape", "sun" );
	const idDict* const sunDicts[] = { &sun, &bareSun, &emitterSun };
	static const float sunLengths[] = { 13.0f, SUN_AIM_DEFAULT_LENGTH, SUN_AIM_DEFAULT_LENGTH };
	bool parityOK = true;
	for( int d = 0; d < 3; d++ )
	{
		for( int i = 0; i < numAims; i++ )
		{
			idDict aimed = *sunDicts[ d ];
			aimed.Set( "sun_azimuth", idStr( aims[ i ][ 0 ] ).c_str() );
			aimed.Set( "sun_elevation", idStr( aims[ i ][ 1 ] ).c_str() );
			renderLight_t parsed;
			gameEdit->ParseSpawnArgsToRenderLight( &aimed, &parsed );
			LightInfo read;
			read.FromDict( &aimed );
			const idVec3 expected = SunAimCenter( aims[ i ][ 0 ], aims[ i ][ 1 ], sunLengths[ d ] );
			parityOK &= parsed.parallel && read.lightType == LIGHT_SUN && read.hasSunAngles && read.hasCenter
						&& parsed.lightCenter.Compare( expected, 1e-3f ) && read.lightCenter.Compare( parsed.lightCenter, 1e-4f );
		}
	}
	test.Check( parityOK, "J-d editor LS-09: the game's parser ( ParseSunAimKeys ) and the editor read sun_azimuth and sun_elevation alike on a texture sun, a sun without light_center and an emitter sun, over light_center and at its length" );

	// one key of the pair, values that are not numbers, and lights the keys do not belong to
	static const char* const azimuthValues[] = { "120", NULL, "", "nan", "inf", "abc", "-90", "30" };
	static const char* const elevationValues[] = { NULL, "10", "20", "-20", "", "nan", "abc", "inf" };
	static const float pairAzimuth[] = { 120.0f, 0.0f, 0.0f, 0.0f, -1.0f, -1.0f, -90.0f, 30.0f };		// -1: neither key is a number, the light is as without them
	static const float pairElevation[] = { 45.0f, 10.0f, 20.0f, -20.0f, 0.0f, 0.0f, 45.0f, 45.0f };
	static const int numPairs = sizeof( azimuthValues ) / sizeof( azimuthValues[ 0 ] );
	bool pairOK = true;
	for( int i = 0; i < numPairs; i++ )
	{
		idDict aimed = sun;
		if( azimuthValues[ i ] != NULL )
		{
			aimed.Set( "sun_azimuth", azimuthValues[ i ] );
		}
		if( elevationValues[ i ] != NULL )
		{
			aimed.Set( "sun_elevation", elevationValues[ i ] );
		}
		renderLight_t parsed;
		gameEdit->ParseSpawnArgsToRenderLight( &aimed, &parsed );
		LightInfo read;
		read.FromDict( &aimed );
		const bool absent = pairAzimuth[ i ] == -1.0f;
		const idVec3 expected = absent ? idVec3( -3.0f, 4.0f, -12.0f ) : SunAimCenter( pairAzimuth[ i ], pairElevation[ i ], 13.0f );
		pairOK &= parsed.lightCenter.Compare( expected, 1e-3f ) && read.lightCenter.Compare( parsed.lightCenter, 1e-4f ) && read.hasSunAngles == !absent;
		if( absent )
		{
			// keys that are not numbers are deleted on a write, and the sun keeps its light_center
			idDict written;
			read.ToDict( &written );
			pairOK &= SelfTestDeletes( written, "sun_azimuth" ) && SelfTestDeletes( written, "sun_elevation" )
					  && idStr::Cmp( written.GetString( "light_center" ), "-3 4 -12" ) == 0;
		}
	}
	{
		// a point light and a spot with the keys: the game leaves light_center alone, and so does the editor
		idDict point = sun;
		point.Delete( "parallel" );
		point.Set( "sun_azimuth", "120" );
		point.Set( "sun_elevation", "10" );
		renderLight_t parsed;
		gameEdit->ParseSpawnArgsToRenderLight( &point, &parsed );
		LightInfo read;
		read.FromDict( &point );
		idDict written;
		read.ToDict( &written );
		pairOK &= !parsed.parallel && parsed.lightCenter == idVec3( -3.0f, 4.0f, -12.0f ) && read.lightType == LIGHT_POINT
				  && read.lightCenter == parsed.lightCenter && read.hasSunAngles
				  && SelfTestDeletes( written, "sun_azimuth" ) && SelfTestDeletes( written, "sun_elevation" );

		idDict spot = sun;
		spot.Delete( "light_center" );
		spot.Delete( "light_radius" );
		spot.Set( "light_target", "0 0 -256" );
		spot.Set( "light_up", "0 -128 0" );
		spot.Set( "light_right", "-128 0 0" );
		spot.Set( "sun_azimuth", "120" );
		gameEdit->ParseSpawnArgsToRenderLight( &spot, &parsed );
		LightInfo spotRead;
		spotRead.FromDict( &spot );
		pairOK &= !parsed.pointLight && parsed.lightCenter == vec3_zero && spotRead.lightType == LIGHT_SPOT && spotRead.lightCenter == vec3_zero;
	}
	test.Check( pairOK, "J-d editor LS-10: a missing sun_azimuth reads 0 and a missing sun_elevation 45; an empty value, text, a nan or an inf is absent, in the game as in the editor; a point light and a spot ignore the keys, and a write deletes them there" );

	// the round trip: a sun with the keys writes both and a light_center that agrees with them; a sun without writes neither
	LightInfo first;
	LightInfo second;
	idDict written;
	idDict keyed = sun;
	keyed.Set( "sun_azimuth", "30" );
	keyed.Set( "sun_elevation", "60" );
	const bool keyedSame = SelfTestRoundTrip( keyed, first, second, written );
	idVec3 writtenCenter;
	written.GetVector( "light_center", "0 0 0", writtenCenter );
	const bool keyedOK = keyedSame && first.hasSunAngles && second.hasSunAngles
						 && idStr::Cmp( written.GetString( "sun_azimuth" ), "30" ) == 0 && idStr::Cmp( written.GetString( "sun_elevation" ), "60" ) == 0
						 && writtenCenter.Compare( SunAimCenter( 30.0f, 60.0f, 13.0f ), 1e-2f )
						 && second.lightCenter.Compare( first.lightCenter, 2e-2f ) && second.hasCenter;
	// one key of the pair comes back as both, and an aim changed in the panel is what the keys then say
	idDict half = sun;
	half.Set( "sun_elevation", "20" );
	const bool halfSame = SelfTestRoundTrip( half, first, second, written );
	const bool halfOK = halfSame && idStr::Cmp( written.GetString( "sun_azimuth" ), "0" ) == 0 && idStr::Cmp( written.GetString( "sun_elevation" ), "20" ) == 0;
	bool aimValid = false;
	idVec3 aimShown;
	float panelAzimuth = 0.0f;
	float panelElevation = 0.0f;
	PanelSunAimSync( first, aimValid, aimShown, panelAzimuth, panelElevation );
	const bool panelReadOK = SelfTestNear( panelAzimuth, 0.0f, 1e-3f ) && SelfTestNear( panelElevation, 20.0f, 1e-3f );
	panelAzimuth = -135.0f;
	panelElevation = -15.0f;
	PanelSunAimSet( first, panelAzimuth, panelElevation, aimShown );
	written.Clear();
	first.ToDict( &written );
	const bool panelWriteOK = panelAzimuth == 225.0f && SelfTestNear( first.lightCenter.Length(), 13.0f, 1e-3f ) && first.lightCenter.x < 0.0f
							  && first.lightCenter.y < 0.0f && first.lightCenter.z < 0.0f
							  && idStr::Cmp( written.GetString( "sun_azimuth" ), "225" ) == 0 && idStr::Cmp( written.GetString( "sun_elevation" ), "-15" ) == 0;
	// without the keys: light_center only, as before
	const bool plainSame = SelfTestRoundTrip( sun, first, second, written );
	const bool plainOK = plainSame && !first.hasSunAngles && first.lightCenter == idVec3( -3.0f, 4.0f, -12.0f ) && second.lightCenter == first.lightCenter
						 && SelfTestDeletes( written, "sun_azimuth" ) && SelfTestDeletes( written, "sun_elevation" )
						 && idStr::Cmp( written.GetString( "light_center" ), "-3 4 -12" ) == 0;
	test.Check( keyedOK && halfOK && panelReadOK && panelWriteOK && plainOK,
				"J-d editor LS-11: a sun with sun_azimuth or sun_elevation round trips and writes both with a light_center that agrees; a panel aim becomes the keys; a sun without them writes light_center only" );

	// the panel's sliders: they keep light_center's length, wrap the azimuth, hold it through a pole, give a sun without a
	// centre one, and follow a centre changed from outside ( the Center drag, AUTO )
	LightInfo panelSun;
	panelSun.DefaultSun();
	const float defaultLength = panelSun.lightCenter.Length();
	aimValid = false;
	PanelSunAimSync( panelSun, aimValid, aimShown, panelAzimuth, panelElevation );
	const bool defaultOK = panelSun.hasCenter && SelfTestNear( panelAzimuth, 45.0f, 1e-3f ) && SelfTestNear( panelElevation, RAD2DEG( idMath::ATan( 32.0f, idMath::Sqrt( 32.0f ) ) ), 1e-3f );
	panelAzimuth = 250.0f;
	panelElevation = 90.0f;
	PanelSunAimSet( panelSun, panelAzimuth, panelElevation, aimShown );
	PanelSunAimSync( panelSun, aimValid, aimShown, panelAzimuth, panelElevation );
	const bool poleOK = panelAzimuth == 250.0f && panelElevation == 90.0f && panelSun.lightCenter.Compare( idVec3( 0.0f, 0.0f, defaultLength ), 1e-3f );
	panelElevation = 10.0f;
	PanelSunAimSet( panelSun, panelAzimuth, panelElevation, aimShown );
	const bool backOK = panelSun.lightCenter.Compare( SunAimCenter( 250.0f, 10.0f, defaultLength ), 1e-3f ) && panelSun.lightCenter.x < 0.0f && panelSun.lightCenter.y < 0.0f;
	panelSun.lightCenter.Set( 0.0f, -8.0f, 0.0f );		// the Center drag, below 0
	PanelSunAimSync( panelSun, aimValid, aimShown, panelAzimuth, panelElevation );
	const bool outsideAimOK = SelfTestNear( panelAzimuth, 270.0f, 1e-3f ) && SelfTestNear( panelElevation, 0.0f, 1e-3f );
	panelSun.hasCenter = false;							// Center unticked: straight up, as the renderer reads no key
	PanelSunAimSync( panelSun, aimValid, aimShown, panelAzimuth, panelElevation );
	const bool noCenterOK = panelElevation == 90.0f && SelfTestNear( panelAzimuth, 270.0f, 1e-3f );
	panelElevation = 30.0f;
	PanelSunAimSet( panelSun, panelAzimuth, panelElevation, aimShown );
	test.Check( defaultOK && poleOK && backOK && outsideAimOK && noCenterOK && panelSun.hasCenter
				&& panelSun.lightCenter.Compare( SunAimCenter( 270.0f, 30.0f, SUN_AIM_DEFAULT_LENGTH ), 1e-3f ),
				"J-d editor LS-12: the sliders keep light_center's length, hold the azimuth through straight up, follow a centre changed elsewhere and give a sun without a centre one" );

	// a new sun has its centre and writes it ( DefaultSun used to leave hasCenter off, so ToDict deleted the key ), and a light
	// that came with the keys keeps them through a type switch and back
	LightInfo newSun;
	newSun.DefaultPoint();
	newSun.DefaultSun();
	written.Clear();
	newSun.ToDict( &written );
	const bool newSunOK = newSun.hasCenter && idStr::Cmp( written.GetString( "light_center" ), "4 4 32" ) == 0 && SelfTestDeletes( written, "sun_azimuth" );
	LightInfo switched;
	switched.FromDict( &keyed );
	switched.DefaultPoint();
	written.Clear();
	switched.ToDict( &written );
	const bool asPointOK = switched.hasSunAngles && SelfTestDeletes( written, "sun_azimuth" ) && SelfTestDeletes( written, "sun_elevation" );
	switched.DefaultSun();
	written.Clear();
	switched.ToDict( &written );
	test.Check( newSunOK && asPointOK && idStr::Cmp( written.GetString( "sun_azimuth" ), "45" ) == 0 && written.GetString( "sun_elevation" )[ 0 ] != '\0'
				&& idStr::Cmp( written.GetString( "light_center" ), "4 4 32" ) == 0,
				"J-d editor LS-13: a new sun has its light_center and writes it; a light with the sun keys loses them as a point light and writes them again as a sun" );
}
// ---- END TRACK J ----

// ---- TRACK J ( J-d editor, phase 2 ): the Carbon review's fixes that a check without an entity can hold ( LE-RF-01.. )
static void SelfTestReviewFixesJ( LightSelfTest& test )
{
	LightInfo first;
	LightInfo second;
	idDict written;

	// C5: a light_origin fixture keeps its "rotation"; the light's own axis goes to light_rotation and reads back
	idDict fixture;
	fixture.Set( "classname", "light" );
	fixture.Set( "origin", "64 0 32" );
	fixture.Set( "light_origin", "64 0 96" );
	fixture.Set( "model", "models/mapobjects/lights/fixture.lwo" );
	fixture.Set( "rotation", "0 1 0 -1 0 0 0 0 1" );
	fixture.Set( "light_radius", "200 200 200" );
	fixture.Set( "texture", "lights/squarelight1" );
	const bool fixtureSame = SelfTestRoundTrip( fixture, first, second, written );
	idMat3 writtenAxis;
	const bool fixtureOK = fixtureSame && first.hasLightOrigin && first.hasEntityRotation && written.FindKey( "rotation" ) == NULL
						   && written.GetMatrix( "light_rotation", "1 0 0 0 1 0 0 0 1", writtenAxis ) && writtenAxis.Compare( first.angles.ToMat3(), 1e-5f )
						   && first.angles.ToMat3().Compare( idMat3( 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f ), 1e-5f );
	// turned in the editor: the fixture's key is still not written, the light's axis is
	first.angles.yaw += 30.0f;
	written.Clear();
	first.ToDict( &written );
	idDict turned = fixture;
	SelfTestMerge( turned, written );
	second.FromDict( &turned );
	const bool turnedOK = idStr::Cmp( turned.GetString( "rotation" ), "0 1 0 -1 0 0 0 0 1" ) == 0 && second.angles.ToMat3().Compare( first.angles.ToMat3(), 1e-4f );
	// a light without light_origin still loses a matrix rotation to "angles", as before
	idDict plain = fixture;
	plain.Delete( "light_origin" );
	plain.Delete( "model" );
	const bool plainSame = SelfTestRoundTrip( plain, first, second, written );
	test.Check( fixtureOK && turnedOK && plainSame && !first.hasEntityRotation && SelfTestDeletes( written, "rotation" ) && SelfTestDeletes( written, "light_rotation" ),
				"J-d editor LE-RF-01 ( C5 ): a light_origin fixture keeps its rotation key and the light's axis round trips through light_rotation; another light writes angles as before" );

	// C6: a fog light is still one after a type switch, with its material, its edited distance and its style
	idDict fog;
	fog.Set( "classname", "light" );
	fog.Set( "light_radius", "256 256 256" );
	fog.Set( "texture", "fogs/basicFog" );
	fog.Set( "shaderParm3", "600" );
	fog.Set( "style", "3" );
	LightInfo fogLight;
	fogLight.FromDict( &fog );
	const bool fogRead = LightIsFogLight( fogLight ) && fogLight.lightStyle == 3;
	fogLight.fogParm3 = 900.0f;
	fogLight.fogParm3Edited = true;
	fogLight.DefaultProjected();
	written.Clear();
	fogLight.ToDict( &written );
	const bool fogSpotOK = LightIsFogLight( fogLight ) && fogLight.strTexture.Icmp( "fogs/basicFog" ) == 0 && fogLight.lightStyle == 3
						   && idStr::Icmp( written.GetString( "texture" ), "fogs/basicFog" ) == 0 && written.GetFloat( "shaderParm3" ) == 900.0f
						   && written.GetInt( "style", "-1" ) == 3;
	fogLight.DefaultSun();
	written.Clear();
	fogLight.ToDict( &written );
	const bool fogSunOK = fogLight.lightStyle == 3 && SelfTestDeletes( written, "style" ) && idStr::Icmp( written.GetString( "texture" ), "fogs/basicFog" ) == 0;
	fogLight.DefaultPoint();
	written.Clear();
	fogLight.ToDict( &written );
	test.Check( fogRead && fogSpotOK && fogSunOK && written.GetInt( "style", "-1" ) == 3 && LightIsFogLight( fogLight ),
				"J-d editor LE-RF-02 ( C6 ): a type switch keeps the light's material and style: a fog light stays one with its edited distance; a sun writes no style and gives it back" );

	// C4: emit keys edited as an emitter and kept by a switch to Texture reach the dict of a commit
	idDict live;
	live.Set( "classname", "light" );
	live.Set( "light_radius", "300 300 300" );
	live.Set( "emitter", "1" );
	live.Set( "emit_shape", "omni" );
	live.Set( "emit_size", "40" );
	LightInfo emitterLight;
	emitterLight.FromDict( &live );
	emitterLight.emitter.size = 77.0f;
	emitterLight.emitter.pattern = EMP_NONE + 1;
	emitterLight.autoRange = false;
	written.Clear();
	emitterLight.ToDict( &written );		// the preview, as TempApplyChanges puts it on the entity
	SelfTestMerge( live, written );
	const idStr sizeKey = live.GetString( "emit_size" );
	const idStr patternKey = live.GetString( "emit_pattern" );
	SwitchToTexture( emitterLight );
	written.Clear();
	emitterLight.ToDict( &written );
	SelfTestMerge( live, written );
	idDict bare;
	emitterLight.ToDict( &bare );
	idDict commitDict;
	LightCommitDict( emitterLight, &live, commitDict );
	test.Check( !emitterLight.emitter.enabled && emitterLight.hasEmitterBlock && sizeKey.Length() > 0 && patternKey.Length() > 0
				&& bare.FindKey( "emit_size" ) == NULL
				&& idStr::Cmp( commitDict.GetString( "emitter" ), "0" ) == 0 && sizeKey.Cmp( commitDict.GetString( "emit_size" ) ) == 0
				&& patternKey.Cmp( commitDict.GetString( "emit_pattern" ) ) == 0 && commitDict.GetFloat( "emit_size" ) == 77.0f,
				"J-d editor LE-RF-03 ( C4 ): a commit after Emitter -> Texture carries the kept emit keys with their edited values and emitter 0" );

	// C8, C10: what a frame's edits may not leave on the light
	LightInfo guarded;
	guarded.DefaultPoint();
	guarded.origin.Set( 10.0f, 20.0f, 30.0f );
	LightInfo was = guarded;
	const float nanValue = strtof( "nan", NULL );		// as a field takes a typed "nan" or "inf"
	const float infValue = strtof( "inf", NULL );
	guarded.origin.y = nanValue;
	guarded.color.x = infValue;
	guarded.fogEdge = nanValue;
	guarded.lightRadius.Set( 0.0f, -5.0f, 80.0f );
	PanelGuardEdits( guarded, was );
	const bool floatsOK = guarded.origin == was.origin && guarded.color == was.color && guarded.fogEdge == was.fogEdge
						  && guarded.lightRadius == idVec3( 1.0f, 1.0f, 80.0f );
	// a light that came with a zero radius is left alone until its radius is edited
	LightInfo zeroRadius = was;
	zeroRadius.lightRadius.Zero();
	LightInfo zeroWas = zeroRadius;
	zeroRadius.origin.x += 1.0f;
	PanelGuardEdits( zeroRadius, zeroWas );
	LightInfo spot;
	spot.DefaultProjected();
	const LightInfo spotWas = spot;
	spot.lightTarget.Zero();
	spot.lightRight *= 2.0f;
	spot.lightUp.Set( 0.0f, 1e-3f, 0.0f );
	PanelGuardEdits( spot, spotWas );
	LightInfo emitterGuard;
	emitterGuard.FromDict( &live );
	SwitchToEmitter( emitterGuard, live );
	const LightInfo emitterWas = emitterGuard;
	emitterGuard.emitter.size = nanValue;
	emitterGuard.emitter.effectPhase = infValue;
	PanelGuardEdits( emitterGuard, emitterWas );
	test.Check( PanelFloatBad( nanValue ) && PanelFloatBad( infValue ) && floatsOK && zeroRadius.lightRadius == vec3_zero && spot.lightTarget == spotWas.lightTarget && spot.lightRight == spotWas.lightRight * 2.0f
				&& spot.lightUp == spotWas.lightUp && emitterGuard.emitter.size == emitterWas.emitter.size && emitterGuard.emitter.effectPhase == emitterWas.emitter.effectPhase,
				"J-d editor LE-RF-04 ( C8, C10 ): a nan or an inf goes back to the value before the frame, an edited radius stays at 1 or more, a spot vector edited to zero goes back" );

	// Neon 2.4: a sun's light_center keeps four decimals, so a unit direction is not turned by the write; a point light's keeps two
	idDict unitSun;
	unitSun.Set( "classname", "light" );
	unitSun.Set( "parallel", "1" );
	unitSun.Set( "light_radius", "2048 2048 1024" );
	unitSun.Set( "light_center", "0.2673 -0.5345 0.8018" );
	const bool unitSame = SelfTestRoundTrip( unitSun, first, second, written );
	const bool unitOK = unitSame && idStr::Cmp( written.GetString( "light_center" ), "0.2673 -0.5345 0.8018" ) == 0 && second.lightCenter.Compare( first.lightCenter, 1e-6f );
	LightInfo aimedSun = first;
	bool aimValid = false;
	idVec3 aimShown;
	float azimuth = 0.0f;
	float elevation = 0.0f;
	PanelSunAimSync( aimedSun, aimValid, aimShown, azimuth, elevation );
	azimuth = 33.3f;
	elevation = 41.7f;
	PanelSunAimSet( aimedSun, azimuth, elevation, aimShown );
	written.Clear();
	aimedSun.ToDict( &written );
	idVec3 aimedWritten;
	written.GetVector( "light_center", "0 0 0", aimedWritten );
	float writtenAzimuth = 0.0f;
	float writtenElevation = 0.0f;
	SunAimFromCenter( aimedWritten, writtenAzimuth, writtenElevation );
	unitSun.Delete( "parallel" );
	unitSun.Set( "light_center", "0.2673 -0.5345 0.8018" );
	first.FromDict( &unitSun );
	written.Clear();
	first.ToDict( &written );
	test.Check( unitOK && SelfTestNear( writtenAzimuth, 33.3f, 0.01f ) && SelfTestNear( writtenElevation, 41.7f, 0.01f )
				&& idStr::Cmp( written.GetString( "light_center" ), "0.27 -0.53 0.8" ) == 0,
				"J-d editor LE-RF-05 ( Neon 2.4 ): a sun's unit light_center is written at four decimals and an aim comes back within 0.01 degree; a point light's centre keeps two" );

	// ---- phase 3, the Carbon check of phases 1 and 2 ( V6, V9, V4 )
	// V6: the azimuth outlives the poles, in the keys as in the panel
	idDict poleSun;
	poleSun.Set( "classname", "light" );
	poleSun.Set( "parallel", "1" );
	poleSun.Set( "light_radius", "2048 2048 1024" );
	poleSun.Set( "sun_azimuth", "215" );
	poleSun.Set( "sun_elevation", "90" );
	const bool poleSame = SelfTestRoundTrip( poleSun, first, second, written );
	const bool poleKeysOK = poleSame && first.sunAzimuth == 215.0f && idStr::Cmp( written.GetString( "sun_azimuth" ), "215" ) == 0
							&& idStr::Cmp( written.GetString( "sun_elevation" ), "90" ) == 0 && second.sunAzimuth == 215.0f;
	aimValid = false;
	PanelSunAimSync( first, aimValid, aimShown, azimuth, elevation );
	const bool polePanelOK = azimuth == 215.0f && SelfTestNear( elevation, 90.0f, 1e-3f );
	// a sun at 45 taken to straight down in the panel, and its Center unticked: the keys keep its azimuth
	poleSun.Set( "sun_elevation", "45" );
	first.FromDict( &poleSun );
	aimValid = false;
	PanelSunAimSync( first, aimValid, aimShown, azimuth, elevation );
	elevation = -90.0f;
	PanelSunAimSet( first, azimuth, elevation, aimShown );
	written.Clear();
	first.ToDict( &written );
	const bool nadirOK = idStr::Cmp( written.GetString( "sun_azimuth" ), "215" ) == 0 && idStr::Cmp( written.GetString( "sun_elevation" ), "-90" ) == 0;
	first.hasCenter = false;
	written.Clear();
	first.ToDict( &written );
	const bool uncentredOK = idStr::Cmp( written.GetString( "sun_azimuth" ), "215" ) == 0 && idStr::Cmp( written.GetString( "sun_elevation" ), "90" ) == 0;
	// an elevation outside -90 to 90 is held at the pole, in the game as in the editor, and does not turn the azimuth
	poleSun.Set( "sun_azimuth", "30" );
	poleSun.Set( "sun_elevation", "120" );
	poleSun.Set( "light_center", "0 0 0.25" );
	renderLight_t parsed;
	gameEdit->ParseSpawnArgsToRenderLight( &poleSun, &parsed );
	first.FromDict( &poleSun );
	written.Clear();
	first.ToDict( &written );
	const bool clampOK = parsed.lightCenter.Compare( idVec3( 0.0f, 0.0f, 1.0f ), 1e-5f ) && first.lightCenter.Compare( parsed.lightCenter, 1e-6f )
						 && idStr::Cmp( written.GetString( "sun_azimuth" ), "30" ) == 0 && idStr::Cmp( written.GetString( "sun_elevation" ), "90" ) == 0;
	// a centre too short for four decimals is written a unit long, never as 0 0 0
	LightInfo tinySun;
	tinySun.DefaultSun();
	tinySun.lightCenter.Set( 0.00003f, 0.0f, -0.00004f );
	written.Clear();
	tinySun.ToDict( &written );
	test.Check( poleKeysOK && polePanelOK && nadirOK && uncentredOK && clampOK && idStr::Cmp( written.GetString( "light_center" ), "0.6 0 -0.8" ) == 0,
				"J-d editor LE-RF-06 ( V6 ): sun_azimuth is kept through straight up and down, sun_elevation is held to -90 to 90 by both parsers, and a tiny light_center is written a unit long" );

	// V9: a kept emitter block's emit_shape follows a type switch made as a texture light
	idDict omni;
	omni.Set( "classname", "light" );
	omni.Set( "light_radius", "300 300 300" );
	omni.Set( "emitter", "1" );
	omni.Set( "emit_shape", "omni" );
	omni.Set( "emit_size", "40" );
	LightInfo keptBlock;
	keptBlock.FromDict( &omni );
	SwitchToTexture( keptBlock );
	keptBlock.DefaultProjected();
	idDict keptCommit;
	LightCommitDict( keptBlock, &omni, keptCommit );
	const bool spotShapeOK = !keptBlock.emitter.enabled && keptBlock.hasEmitterBlock && idStr::Cmp( keptCommit.GetString( "emitter" ), "0" ) == 0
							 && idStr::Cmp( keptCommit.GetString( "emit_shape" ), "spot" ) == 0 && idStr::Cmp( keptCommit.GetString( "emit_size" ), "40" ) == 0;
	keptBlock.DefaultSun();
	keptCommit.Clear();
	LightCommitDict( keptBlock, &omni, keptCommit );
	// read back with the block switched on, as TrenchBroom would switch it
	idDict revived = omni;
	SelfTestMerge( revived, keptCommit );
	revived.Set( "emitter", "1" );
	LightInfo revivedLight;
	revivedLight.FromDict( &revived );
	test.Check( spotShapeOK && idStr::Cmp( keptCommit.GetString( "emit_shape" ), "sun" ) == 0 && revivedLight.emitter.enabled && revivedLight.lightType == LIGHT_SUN,
				"J-d editor LE-RF-07 ( V9 ): a texture light's kept emitter block is written with the emit_shape of the light's type, so it comes back as that shape" );

	// V4: an easy-mode gesture that scales a light to nothing is held by the same guard as the panel's edits
	LightInfo scaled;
	scaled.DefaultPoint();
	scaled.lightRadius.Set( 1.0f, 1.0f, 1.0f );
	const LightInfo scaledWas = scaled;
	ModalScale( scaled, scaledWas, -100000.0f, 0.004f );
	const bool scaledSmall = scaled.lightRadius.x < 1.0f;
	PanelGuardEdits( scaled, scaledWas );
	test.Check( scaledSmall && scaled.lightRadius == idVec3( 1.0f, 1.0f, 1.0f ),
				"J-d editor LE-RF-08 ( V4 ): Q on a texture light of radius 1 goes below 1 by itself and is held at 1 by the guard RunFrame now runs" );
}
// ---- END TRACK J ----

// ---- TRACK J ( WP-J26 ): emit_texture in the game's parse and the editor ----
// the game's render light of a light's keys; the time offset is the same for both parses of a check ( no map: time 0 )
static void SelfTestParse( const idDict& args, renderLight_t& rl )
{
	gameEdit->ParseSpawnArgsToRenderLight( &args, &rl );
}

// the render light of the texture light and of the same light at emit_texture 2 are equal but for the emitter block
static bool SelfTestPictureSame( const idDict& textureLight )
{
	idDict picture = textureLight;
	picture.Set( "emitter", "1" );
	picture.Set( "emit_texture", "2" );
	renderLight_t a;
	renderLight_t b;
	SelfTestParse( textureLight, a );
	SelfTestParse( picture, b );
	const bool blockOK = b.emitter.enabled && b.emitter.textureMode == EMT_PICTURE;
	b.emitter = a.emitter;
	return blockOK && memcmp( &a, &b, sizeof( a ) ) == 0;
}

// the editor reads a light at 2, writes it, and the game parses the merged keys to the same render light; the frustum keys stay
static bool SelfTestPictureRoundTrip( const idDict& picture, idDict& merged )
{
	LightInfo info;
	info.FromDict( &picture );
	idDict written;
	info.ToDict( &written );
	merged = picture;
	SelfTestMerge( merged, written );
	renderLight_t a;
	renderLight_t b;
	SelfTestParse( picture, a );
	SelfTestParse( merged, b );
	// the block's other fields follow the editor's light type ( emit_shape "spot" on a projected light ) and shape nothing at 2
	const bool blockOK = b.emitter.enabled && b.emitter.textureMode == EMT_PICTURE;
	b.emitter = a.emitter;
	const bool same = memcmp( &a, &b, sizeof( a ) ) == 0;
	const bool keys = idStr::Cmp( merged.GetString( "emitter" ), "1" ) == 0 && idStr::Cmp( merged.GetString( "emit_texture" ), "2" ) == 0;
	if( !( info.pictureEmitter && !info.emitter.enabled && blockOK && same && keys ) )
	{
		common->Printf( "le_selfTest WP-J26 round trip of '%s': held as picture %d, block %d, same render light %d, keys %d\n", picture.GetString( "name" ),
						info.pictureEmitter ? 1 : 0, blockOK ? 1 : 0, same ? 1 : 0, keys ? 1 : 0 );
		return false;
	}
	return true;
}

static void SelfTestEmitTexture( LightSelfTest& test )
{
	idDict projected;
	projected.Set( "classname", "light" );
	projected.Set( "name", "j26_projected" );
	projected.Set( "origin", "136 136 192" );
	projected.Set( "light_target", "0 0 -184" );
	projected.Set( "light_right", "140 0 0" );
	projected.Set( "light_up", "0 140 0" );
	projected.Set( "light_start", "0 0 24" );
	projected.Set( "light_end", "0 0 -184" );
	projected.Set( "texture", "lights/grate8" );
	idDict point;
	point.Set( "classname", "light" );
	point.Set( "name", "j26_point" );
	point.Set( "origin", "136 136 160" );
	point.Set( "light_radius", "300 300 260" );
	point.Set( "light_center", "0 0 24" );
	point.Set( "texture", "lights/fanlightgrate" );
	idDict parallel;
	parallel.Set( "classname", "light" );
	parallel.Set( "name", "j26_parallel" );
	parallel.Set( "origin", "136 136 160" );
	parallel.Set( "parallel", "1" );
	parallel.Set( "light_center", "30 20 200" );
	parallel.Set( "light_radius", "200 200 150" );
	parallel.Set( "texture", "lights/cloudscroll" );
	test.Check( SelfTestPictureSame( projected ) && SelfTestPictureSame( point ) && SelfTestPictureSame( parallel ),
				"WP-J26: at emit_texture 2 the game parses a projected, a point and a parallel light to the texture light's render light ( the block aside )" );

	idDict projectedPicture = projected;
	projectedPicture.Set( "emitter", "1" );
	projectedPicture.Set( "emit_texture", "2" );
	idDict pointPicture = point;
	pointPicture.Set( "emitter", "1" );
	pointPicture.Set( "emit_texture", "2" );
	idDict parallelPicture = parallel;
	parallelPicture.Set( "emitter", "1" );
	parallelPicture.Set( "emit_texture", "2" );
	idDict merged;
	const bool projectedKept = SelfTestPictureRoundTrip( projectedPicture, merged )
							   && idStr::Cmp( merged.GetString( "light_target" ), "" ) != 0 && idStr::Cmp( merged.GetString( "light_start" ), "" ) != 0;
	const bool pointKept = SelfTestPictureRoundTrip( pointPicture, merged ) && idStr::Cmp( merged.GetString( "light_center" ), "" ) != 0;
	const bool parallelKept = SelfTestPictureRoundTrip( parallelPicture, merged ) && merged.GetBool( "parallel" );
	test.Check( projectedKept && pointKept && parallelKept,
				"WP-J26: the editor reads a light at emit_texture 2 as its texture light and writes it back: the frustum keys, the centre and parallel kept, the same render light" );

	// 2 to 1 takes the curve's shape ( a spot: no frustum keys, R R R ), 1 to 2 the texture light's again: both derive anew
	LightInfo info;
	info.FromDict( &projectedPicture );
	SetEmitTexture( info, EMT_COLOR, projectedPicture );
	idDict atOne;
	info.ToDict( &atOne );
	idDict mergedOne = projectedPicture;
	SelfTestMerge( mergedOne, atOne );
	renderLight_t one;
	SelfTestParse( mergedOne, one );
	SetEmitTexture( info, EMT_PICTURE, mergedOne );
	idDict atTwo;
	info.ToDict( &atTwo );
	idDict mergedTwo = mergedOne;
	SelfTestMerge( mergedTwo, atTwo );
	renderLight_t two;
	SelfTestParse( mergedTwo, two );
	test.Check( one.emitter.enabled && one.emitter.textureMode == EMT_COLOR && one.emitter.shape == EM_SPOT && mergedOne.FindKey( "light_target" ) == NULL
				&& one.shader == declManager->FindMaterial( "lights/grate8", false )
				&& two.emitter.enabled && two.emitter.textureMode == EMT_PICTURE && !two.pointLight && mergedTwo.FindKey( "light_target" ) != NULL && two.target.Length() > 0.0f,
				"WP-J26: the editor's switch from 2 to 1 gives a spot emitter on the curve with the material's colour, and back to 2 a texture spot again" );

	// a light at 1 that kept its texture light's frustum keys ( WP-J22's converted light ): the switch to 2 takes those keys, and the game
	// then parses the texture light it was
	idDict colorKept = projected;
	colorKept.Set( "emitter", "1" );
	colorKept.Set( "emit_texture", "1" );
	LightInfo kept;
	kept.FromDict( &colorKept );
	const bool keptWasOmni = kept.emitter.enabled && kept.lightType == LIGHT_POINT;
	SetEmitTexture( kept, EMT_PICTURE, colorKept );
	idDict keptWritten;
	kept.ToDict( &keptWritten );
	idDict keptMerged = colorKept;
	SelfTestMerge( keptMerged, keptWritten );
	renderLight_t keptLight;
	renderLight_t textureLight;
	SelfTestParse( keptMerged, keptLight );
	SelfTestParse( projected, textureLight );
	const bool keptBlock = keptLight.emitter.enabled && keptLight.emitter.textureMode == EMT_PICTURE;
	keptLight.emitter = textureLight.emitter;
	test.Check( keptWasOmni && keptBlock && memcmp( &keptLight, &textureLight, sizeof( keptLight ) ) == 0,
				"WP-J26: the editor's switch from 1 to 2 on a light that kept its frustum keys gives the texture light it was" );

	// Neon's review 1: a picture spot with its own emit keys, to Texture and back by the Source radio, comes back with the keys and the
	// frustum it had ( SwitchToEmitter would have made a cone of the frustum and an auto range )
	idDict keyed = projectedPicture;
	keyed.Set( "emit_cone", "45" );
	keyed.Set( "emit_size", "200" );
	keyed.Set( "emit_auto_range", "0" );
	LightInfo radio;
	radio.FromDict( &keyed );
	const idVec3 targetBefore = radio.lightTarget;
	radio.pictureEmitter = false;		// the radio's Texture on a picture emitter
	idDict radioTexture;
	radio.ToDict( &radioTexture );
	idDict radioLive = keyed;
	SelfTestMerge( radioLive, radioTexture );
	const bool radioWasTexture = idStr::Cmp( radioLive.GetString( "emitter" ), "0" ) == 0 && radioLive.GetInt( "emit_texture" ) == EMT_PICTURE;
	SourceToEmitter( radio, radioLive );
	test.Check( radioWasTexture && radio.pictureEmitter && !radio.emitter.enabled && SelfTestNear( radio.emitter.coneH, 45.0f, 1e-4f ) && SelfTestNear( radio.emitter.size, 200.0f, 1e-4f )
				&& !radio.autoRange && radio.lightTarget.Compare( targetBefore, 1e-4f ) && radio.lightType == LIGHT_SPOT,
				"WP-J26 ( Neon's review 1 ): a picture emitter to Texture and back by the Source radio keeps its emit keys and its frustum" );

	// Neon's review 2: a material the game refuses at 1 and 2 never makes a picture or colour emitter in the editor
	idDict refusedKeys = projected;
	refusedKeys.Set( "texture", "fogs/basicFog" );
	refusedKeys.Set( "emitter", "0" );
	refusedKeys.Set( "emit_texture", "2" );
	LightInfo refusedRadio;
	refusedRadio.FromDict( &refusedKeys );
	SourceToEmitter( refusedRadio, refusedKeys );
	LightInfo refusedChoice;
	refusedChoice.FromDict( &refusedKeys );
	SwitchToEmitter( refusedChoice, refusedKeys );
	refusedChoice.emitter.textureMode = EMT_OWN;
	const int refusedApplied = SetEmitTexture( refusedChoice, EMT_PICTURE, refusedKeys );
	test.Check( !refusedRadio.pictureEmitter && refusedRadio.emitter.enabled && refusedRadio.emitter.textureMode == EMT_OWN
				&& refusedApplied == EMT_OWN && !refusedChoice.pictureEmitter && refusedChoice.emitter.enabled && refusedChoice.emitter.textureMode == EMT_OWN,
				"WP-J26 ( Neon's review 2 ): a fog material is refused by the Source radio's way back and by the Light from choice: the light stays at 0" );

	// 0 writes no emit_texture, so an emitter saved today writes the text it wrote; 1 and 2 write theirs
	idDict omni;
	omni.Set( "classname", "light" );
	omni.Set( "origin", "0 0 0" );
	omni.Set( "light_radius", "200 200 200" );
	omni.Set( "emitter", "1" );
	LightInfo own;
	own.FromDict( &omni );
	idDict ownWritten;
	own.ToDict( &ownWritten );
	test.Check( SelfTestDeletes( ownWritten, "emit_texture" ) && !own.pictureEmitter && own.emitter.textureMode == EMT_OWN,
				"WP-J26: an emitter at emit_texture 0 writes the key as deleted ( absent )" );

	// a fog, blend or ambient material is refused at 1 and 2: the light is today's emitter, in the game and in the editor
	idDict fogPicture = omni;
	fogPicture.Set( "texture", "fogs/basicFog" );
	fogPicture.Set( "emit_texture", "2" );
	renderLight_t refused;
	SelfTestParse( fogPicture, refused );
	LightInfo refusedInfo;
	refusedInfo.FromDict( &fogPicture );
	test.Check( refused.emitter.enabled && refused.emitter.textureMode == EMT_OWN && refused.shader == declManager->FindMaterial( "lights/defaultPointLight", false )
				&& refusedInfo.emitter.enabled && !refusedInfo.pictureEmitter && refusedInfo.emitter.textureMode == EMT_OWN,
				"WP-J26: a fog material at emit_texture 2 is refused: the game and the editor read today's emitter" );

	// Carbon's review 3, first case: a light read at 2 with no curve key ( emitter and emit_texture alone ) switched to 0 is seeded, its size
	// fitted to its range, also after a preview ( which writes no curve keys for it: Carbon's review of the fixes 1, and the light read
	// again has none ) or with curve keys on the light that were not read
	idDict bare;
	bare.Set( "classname", "light" );
	bare.Set( "name", "j26_bare" );
	bare.Set( "origin", "0 0 0" );
	bare.Set( "light_radius", "500 500 500" );
	bare.Set( "texture", "lights/fanlightgrate" );
	bare.Set( "emitter", "1" );
	bare.Set( "emit_texture", "2" );
	LightInfo fresh;
	fresh.FromDict( &bare );
	const bool freshFlag = fresh.noCurveKeys;
	SetEmitTexture( fresh, EMT_OWN, bare );
	LightInfo previewed;
	previewed.FromDict( &bare );
	idDict previewWritten;
	previewed.ToDict( &previewWritten );
	idDict previewLive = bare;
	SelfTestMerge( previewLive, previewWritten );
	const bool previewNoCurve = SelfTestDeletes( previewWritten, "emit_size" ) && previewLive.FindKey( "emit_size" ) == NULL && previewLive.FindKey( "emit_shape" ) == NULL;
	LightInfo reread;
	reread.FromDict( &previewLive );
	idDict polluted = previewLive;
	polluted.Set( "emit_size", "96" );
	polluted.Set( "emit_falloff", "invsquare_clamped" );
	SetEmitTexture( previewed, EMT_OWN, polluted );
	const float freshRange = EM_Range( fresh.lightRadius );
	test.Check( freshFlag && previewNoCurve && reread.noCurveKeys && fresh.emitter.enabled && fresh.emitter.textureMode == EMT_OWN && fresh.autoRange
				&& EM_RangeInStep( fresh.emitter, LightIntensity( fresh ), freshRange ) && SelfTestNear( freshRange, 500.0f, 1e-3f )
				&& previewed.autoRange && memcmp( &previewed.emitter, &fresh.emitter, sizeof( fresh.emitter ) ) == 0 && previewed.lightRadius == fresh.lightRadius,
				"WP-J26 ( Carbon's review 3, of the fixes 1 ): a light read at 2 without curve keys is written without them and comes to 0 seeded, auto range on" );

	// Carbon's review of the fixes 3: effect keys alone are no kept curve: the light is seeded, its effect kept
	idDict effectOnly;
	effectOnly.Set( "classname", "light" );
	effectOnly.Set( "origin", "0 0 0" );
	effectOnly.Set( "light_radius", "500 500 500" );
	effectOnly.Set( "emitter", "0" );
	effectOnly.Set( "emit_effect", "pulse" );
	LightInfo effectLight;
	effectLight.FromDict( &effectOnly );
	SwitchToEmitter( effectLight, effectOnly );
	test.Check( effectLight.emitter.enabled && effectLight.emitter.effect == EME_PULSE && effectLight.autoRange
				&& EM_RangeInStep( effectLight.emitter, LightIntensity( effectLight ), EM_Range( effectLight.lightRadius ) ),
				"WP-J26 ( Carbon's review of the fixes 3 ): a light with effect keys alone comes to the curve seeded, its effect kept" );

	// Carbon's review 3, second case: a converted light at 1 that kept its frustum keys, edited first ( the preview's ToDict deletes them
	// from the light ), then switched to 2: the kept keys give the texture light it was, a spot with no centre
	idDict keptCentre = colorKept;
	keptCentre.Set( "light_center", "0 0 16" );
	LightInfo edited;
	edited.FromDict( &keptCentre );
	idDict keptFrustum;
	CopyFrustumKeys( keptCentre, keptFrustum );
	idDict editWritten;
	edited.ToDict( &editWritten );
	idDict editLive = keptCentre;
	SelfTestMerge( editLive, editWritten );
	const bool editDeleted = editLive.FindKey( "light_target" ) == NULL && edited.hasCenter;
	idDict switchKeys = editLive;
	AddKeptFrustum( switchKeys, keptFrustum );
	SetEmitTexture( edited, EMT_PICTURE, switchKeys );
	idDict pictureWritten;
	edited.ToDict( &pictureWritten );
	idDict pictureLive = editLive;
	SelfTestMerge( pictureLive, pictureWritten );
	renderLight_t editedLight;
	SelfTestParse( pictureLive, editedLight );
	const bool editedBlock = editedLight.emitter.enabled && editedLight.emitter.textureMode == EMT_PICTURE;
	editedLight.emitter = textureLight.emitter;
	test.Check( editDeleted && editedBlock && edited.pictureEmitter && edited.lightType == LIGHT_SPOT && edited.emitter.shape == EM_SPOT && !edited.hasCenter
				&& memcmp( &editedLight, &textureLight, sizeof( editedLight ) ) == 0,
				"WP-J26 ( Carbon's review 3 ): a converted light edited at 1 and switched to 2 takes its kept frustum keys: the texture light it was" );

	// the switch 2, 1, 2 on a light read at 2 ( a spot at 1 turns to its beam ): back at 2 the frustum it was read with, in its own
	// rotation; a spot turned while at 1 keeps its aim and gets the pyramid round its cone
	LightInfo toggled;
	toggled.FromDict( &projectedPicture );
	idDict toggledShape;
	CopyFrustumKeys( projectedPicture, toggledShape );
	SetEmitTexture( toggled, EMT_COLOR, projectedPicture );
	idDict toggledWritten;
	toggled.ToDict( &toggledWritten );
	idDict toggledLive = projectedPicture;
	SelfTestMerge( toggledLive, toggledWritten );
	const bool toggledTurned = toggled.lightType == LIGHT_SPOT && !toggled.angles.Compare( ang_zero, 1e-2f );
	LightInfo turned = toggled;
	turned.angles.yaw += 30.0f;
	const idAngles turnedAim = turned.angles;
	idDict toggledKeys = toggledLive;
	AddKeptFrustum( toggledKeys, toggledShape );
	SetEmitTexture( toggled, EMT_PICTURE, toggledKeys );
	SetEmitTexture( turned, EMT_PICTURE, toggledKeys );
	idDict backWritten;
	toggled.ToDict( &backWritten );
	idDict backLive = toggledLive;
	SelfTestMerge( backLive, backWritten );
	renderLight_t backLight;
	SelfTestParse( backLive, backLight );
	const bool backBlock = backLight.emitter.enabled && backLight.emitter.textureMode == EMT_PICTURE;
	backLight.emitter = textureLight.emitter;
	test.Check( toggledTurned && toggledLive.FindKey( "light_target" ) == NULL && backBlock && memcmp( &backLight, &textureLight, sizeof( backLight ) ) == 0
				&& turned.pictureEmitter && turned.angles.Compare( turnedAim ) && turned.lightTarget.x > 0.0f && turned.lightTarget.y == 0.0f && turned.lightTarget.z == 0.0f,
				"WP-J26 ( Carbon's review 3 ): the switch 2, 1, 2 gives the texture light read at 2 back, in its rotation; a spot turned at 1 keeps its aim" );

	// Carbon's review 2: the Texture combo refuses a fog material at 1 and 2, not at 0 or on a texture light
	LightInfo pickPicture;
	pickPicture.FromDict( &projectedPicture );
	LightInfo pickColor;
	pickColor.FromDict( &colorKept );
	LightInfo pickOwn;
	pickOwn.FromDict( &omni );
	LightInfo pickTexture;
	pickTexture.FromDict( &projected );
	test.Check( TexturePickRefused( pickPicture, "fogs/basicFog" ) && !TexturePickRefused( pickPicture, "lights/grate8" ) && !TexturePickRefused( pickPicture, "" )
				&& TexturePickRefused( pickColor, "fogs/basicFog" ) && !TexturePickRefused( pickOwn, "fogs/basicFog" ) && !TexturePickRefused( pickTexture, "fogs/basicFog" ),
				"WP-J26 ( Carbon's review 2 ): the Texture combo refuses a fog material at emit_texture 1 and 2 only" );

	// Carbon's review 5: emit_texture is exactly 0, 1 or 2
	static const char* const badModes[] = { "1.5", "2.9", "+0", "-", ".", "3", "01", "-1", "1 " };
	bool badZero = true;
	for( int i = 0; i < ( int )( sizeof( badModes ) / sizeof( badModes[0] ) ); i++ )
	{
		badZero &= EM_ParseTextureMode( badModes[i], NULL ) == EMT_OWN;
	}
	test.Check( badZero && EM_ParseTextureMode( "0", NULL ) == EMT_OWN && EM_ParseTextureMode( "1", NULL ) == EMT_COLOR && EM_ParseTextureMode( "2", NULL ) == EMT_PICTURE
				&& EM_ParseTextureMode( "", NULL ) == EMT_OWN,
				"WP-J26 ( Carbon's review 5 ): emit_texture reads 0, 1 and 2 and nothing else" );

	// Carbon's review 4: at 2 a texture that does not resolve gives the light kind's default material, the one R_DeriveLightData gives.
	// An empty name is the decl manager's "_emptyName", a default material once anything has asked for it with makeDefault: then the
	// texture light's own, never NULL
	idDict noTexturePoint = pointPicture;
	noTexturePoint.Set( "texture", "lights/jklj26_no_such_point" );
	idDict noTextureSpot = projectedPicture;
	noTextureSpot.Set( "texture", "lights/jklj26_no_such_material" );
	idDict emptyPicture = pointPicture;
	emptyPicture.Set( "texture", "" );
	idDict emptyTexture = point;
	emptyTexture.Set( "texture", "" );
	renderLight_t noPoint;
	renderLight_t noSpot;
	renderLight_t emptyAtTwo;
	renderLight_t emptyLight;
	SelfTestParse( noTexturePoint, noPoint );
	SelfTestParse( noTextureSpot, noSpot );
	SelfTestParse( emptyPicture, emptyAtTwo );
	SelfTestParse( emptyTexture, emptyLight );
	const idMaterial* emptyWant = ( emptyLight.shader != NULL ) ? emptyLight.shader : declManager->FindMaterial( "lights/defaultPointLight" );
	test.Check( noPoint.emitter.textureMode == EMT_PICTURE && noPoint.pointLight && noPoint.shader == declManager->FindMaterial( "lights/defaultPointLight" )
				&& noSpot.emitter.textureMode == EMT_PICTURE && !noSpot.pointLight && noSpot.shader == declManager->FindMaterial( "lights/defaultProjectedLight" )
				&& emptyAtTwo.emitter.textureMode == EMT_PICTURE && emptyAtTwo.shader == emptyWant,
				"WP-J26 ( Carbon's review 4 ): at emit_texture 2 a texture that does not resolve is the light kind's default material, an empty one the texture light's" );
}
// ---- END TRACK J ----

#endif // !ID_RETAIL

} //namespace ImGuiTools

//puncho - DLE4a (R-DLE-5): the strict one-point splice for speakers; defined at global scope as the header
// declares it, reusing the light editor's scan, rewrite and append by qualified name; its locator never
// uses LightMapLocate, whose ordinal tie policy the speaker locator must not inherit
#if defined( USE_SOUND_MIXER )

//puncho - DLE r2 (AXDLEB-5): the largest map text the splice takes; every length below, the output's included, stays
// far inside an int, so no sum or growth can wrap before idStr's Fill
static const int SPEAKER_SPLICE_MAX_TEXT = 1 << 28;

//puncho - DLE r2 (AXDLEB-5): a key or value the splice can write so the engine reads back exactly it: no quote, line
// break or control byte (the format has no escapes) and no trailing blank (idMapEntity::Parse strips it)
static bool SpeakerSpliceValueOk( const idStr& s, bool emptyOk )
{
	const int len = s.Length();
	if( len == 0 )
	{
		return emptyOk;
	}
	if( len > MAX_STRING_CHARS || ( unsigned char )s[ len - 1 ] <= ' ' )
	{
		return false;
	}
	for( int i = 0; i < len; i++ )
	{
		const unsigned char c = ( unsigned char )s[ i ];
		if( c == '"' || ( c < ' ' && c != '\t' ) )
		{
			return false;
		}
	}
	return true;
}

//puncho - DLE r2 (AXDLEB-5): the whole text read the way idLexer reads it, refusing what the quote-only scan cannot
// follow: a NUL, a block comment (the scan would rewrite a pair inside it), an unquoted token at entity level (an
// unquoted name the scan cannot see), a string that does not close on its line, and a text with no entity at all;
// primitive data inside a nested block and the leading "Version <n>" header are the only unquoted tokens
static bool SpeakerSpliceCheckText( const idStr& text, idStr& why )
{
	const int len = text.Length();
	if( len < 0 || len > SPEAKER_SPLICE_MAX_TEXT )
	{
		why.Format( "the map text is %d bytes, beyond the splice's %d", len, SPEAKER_SPLICE_MAX_TEXT );
		return false;
	}
	const char* s = text.c_str();
	if( memchr( s, 0, len ) != NULL )
	{
		why = "the map text holds a NUL byte";
		return false;
	}

	int depth = 0;
	int line = 1;
	int blocks = 0;
	int headerTokens = 0;
	//puncho - DLE r3 (AXDLEB-5): an entity's strings in the engine's pairing: a key, then its value on the same line
	bool valueNext = false;
	bool identityKey = false;
	for( int i = 0; i < len; i++ )
	{
		const char c = s[ i ];
		if( c == '\n' )
		{
			line++;
			valueNext = false;	// a pair never spans lines: the engine reads the next line's string as a key
			continue;
		}
		if( ( unsigned char )c <= ' ' )
		{
			continue;
		}
		if( c == '/' && i + 1 < len && s[ i + 1 ] == '/' )
		{
			while( i + 1 < len && s[ i + 1 ] != '\n' )
			{
				i++;
			}
			continue;
		}
		if( c == '/' && i + 1 < len && s[ i + 1 ] == '*' )
		{
			why.Format( "line %d: a block comment, which the splice does not read", line );
			return false;
		}
		if( c == '"' )
		{
			int j = i + 1;
			while( j < len && s[ j ] != '"' && s[ j ] != '\n' )
			{
				j++;
			}
			if( j >= len || s[ j ] != '"' )
			{
				why.Format( "line %d: a string that does not close on its line", line );
				return false;
			}
			//puncho - DLE r3 (AXDLEB-5): idMapEntity::Parse strips an entity key's and value's trailing blanks, the
			// scan, the duplicate check and the rewrite compare them as written; so a padded key, or a padded class, name
			// or origin value (the locator's and the name check's), is refused before any of them reads the text
			if( depth == 1 )
			{
				const bool padded = ( j > i + 1 && ( unsigned char )s[ j - 1 ] <= ' ' );
				if( !valueNext )
				{
					if( padded )
					{
						why.Format( "line %d: an entity key with trailing blanks, which the engine strips", line );
						return false;
					}
					const int keyLen = j - i - 1;
					identityKey = ( keyLen == 9 && idStr::Icmpn( s + i + 1, "classname", 9 ) == 0 )
								  || ( keyLen == 4 && idStr::Icmpn( s + i + 1, "name", 4 ) == 0 )
								  || ( keyLen == 6 && idStr::Icmpn( s + i + 1, "origin", 6 ) == 0 );
				}
				else if( padded && identityKey )
				{
					why.Format( "line %d: a class, name or origin value with trailing blanks, which the engine strips", line );
					return false;
				}
				valueNext = !valueNext;
			}
			i = j;
			continue;
		}
		if( c == '{' )
		{
			blocks += ( depth == 0 ) ? 1 : 0;
			depth++;
			valueNext = false;
			continue;
		}
		if( c == '}' )
		{
			if( depth == 0 )
			{
				why.Format( "line %d: a '}' with no '{'", line );
				return false;
			}
			depth--;
			valueNext = false;
			continue;
		}

		// an unquoted token runs to a blank, a quote, a brace or a comment
		int j = i;
		while( j < len && ( unsigned char )s[ j ] > ' ' && s[ j ] != '"' && s[ j ] != '{' && s[ j ] != '}'
				&& !( s[ j ] == '/' && j + 1 < len && ( s[ j + 1 ] == '/' || s[ j + 1 ] == '*' ) ) )
		{
			j++;
		}
		if( depth >= 2 )
		{
			i = j - 1;
			continue;
		}
		if( depth == 0 && blocks == 0 && headerTokens < 2 )
		{
			const bool versionWord = ( headerTokens == 0 && j - i == 7 && idStr::Icmpn( s + i, "Version", 7 ) == 0 );
			bool number = ( headerTokens == 1 );
			for( int k = i; number && k < j; k++ )
			{
				number = ( ( s[ k ] >= '0' && s[ k ] <= '9' ) || s[ k ] == '.' );
			}
			if( versionWord || number )
			{
				headerTokens++;
				i = j - 1;
				continue;
			}
		}
		idStr token;
		token.CopyRange( s, i, Min( j, i + 32 ) );
		why.Format( "line %d: an unquoted token '%s' %s", line, token.c_str(), ( depth == 0 ) ? "between entities" : "in an entity" );
		return false;
	}
	if( depth != 0 )
	{
		why = "the map text ends inside a block";
		return false;
	}
	if( blocks == 0 )
	{
		why = "the map text holds no entity, not even worldspawn";
		return false;
	}
	return true;
}

//puncho - DLE r2 (AXDLEB-5): a key the request touches, or an identity key, that the block holds twice: the engine
// reads the last, the rewrite would change both, so the block is refused; 'key' receives the first such key
static bool SpeakerBlockDuplicates( const idStr& text, const ImGuiTools::LightMapBlock& block, const pointSpliceRequest_t& req, idStr& key )
{
	static const char* const identity[ 3 ] = { "classname", "name", "origin" };
	const char* s = text.c_str();
	idStrList seen;
	idStr current;
	int depth = 0;
	bool isKey = true;
	for( int i = block.start + 1; i < block.end - 1; i++ )
	{
		const char c = s[ i ];
		if( c == '/' && s[ i + 1 ] == '/' )
		{
			while( i + 1 < block.end - 1 && s[ i + 1 ] != '\n' )
			{
				i++;
			}
			continue;
		}
		if( c == '{' || c == '}' )
		{
			depth += ( c == '{' ) ? 1 : -1;
			continue;
		}
		if( c != '"' )
		{
			continue;
		}
		int j = i + 1;
		while( s[ j ] != '"' )
		{
			j++;
		}
		if( depth == 0 )
		{
			if( isKey )
			{
				current.CopyRange( s, i + 1, j );
				bool touched = ( req.keys.FindKey( current ) != NULL );
				for( int k = 0; k < 3 && !touched; k++ )
				{
					touched = ( current.Icmp( identity[ k ] ) == 0 );
				}
				if( touched )
				{
					for( int k = 0; k < seen.Num(); k++ )
					{
						if( seen[ k ].Icmp( current ) == 0 )
						{
							key = current;
							return true;
						}
					}
					seen.Append( current );
				}
			}
			isKey = !isKey;
		}
		i = j;
	}
	return false;
}

//puncho - DLE r3 (AXDLEB-4): every key the update touches against the loaded level's ('req.before': present with its
// value, or absent): the block must agree, its values read as the engine reads them (trailing blanks stripped), else
// the file changed since the load and the update would overwrite a change nobody saw; 'key' receives the first that
// differs. The block holds no touched key twice (SpeakerBlockDuplicates ran first)
static bool SpeakerBlockMatchesBefore( const idStr& text, const ImGuiTools::LightMapBlock& block, const pointSpliceRequest_t& req, idStr& key )
{
	const char* s = text.c_str();
	idList<bool> seen;
	seen.SetNum( req.keys.GetNumKeyVals() );
	for( int k = 0; k < seen.Num(); k++ )
	{
		seen[ k ] = false;
	}
	idStr current;
	idStr value;
	int touched = -1;
	int depth = 0;
	bool isKey = true;
	for( int i = block.start + 1; i < block.end - 1; i++ )
	{
		const char c = s[ i ];
		if( c == '/' && s[ i + 1 ] == '/' )
		{
			while( i + 1 < block.end - 1 && s[ i + 1 ] != '\n' )
			{
				i++;
			}
			continue;
		}
		if( c == '{' || c == '}' )
		{
			depth += ( c == '{' ) ? 1 : -1;
			continue;
		}
		if( c != '"' )
		{
			continue;
		}
		int j = i + 1;
		while( s[ j ] != '"' )
		{
			j++;
		}
		if( depth == 0 )
		{
			if( isKey )
			{
				current.CopyRange( s, i + 1, j );
				touched = req.keys.FindKeyIndex( current );
			}
			else if( touched >= 0 )
			{
				value.CopyRange( s, i + 1, j );
				value.StripTrailingWhitespace();
				seen[ touched ] = true;
				const idKeyValue* loaded = req.before.FindKey( current );
				if( loaded == NULL || loaded->GetValue().Cmp( value ) != 0 )
				{
					key = current;
					return false;
				}
			}
			isKey = !isKey;
		}
		i = j;
	}
	for( int k = 0; k < seen.Num(); k++ )
	{
		if( !seen[ k ] && req.before.FindKey( req.keys.GetKeyVal( k )->GetKey() ) != NULL )
		{
			key = req.keys.GetKeyVal( k )->GetKey();
			return false;
		}
	}
	return true;
}

pointSpliceStatus_t SpliceSpeakerPoint( const idStr& text, const pointSpliceRequest_t& req, idStr& out, int& ordinal, idStr& why )
{
	ordinal = -1;
	why.Clear();

	//puncho - DLE r2 (AXDLEB-5): the request first: every written key and value must read back exactly, an update
	// never rewrites the identity keys, an append writes exactly its class and name
	if( !SpeakerSpliceValueOk( req.classname, false ) || !SpeakerSpliceValueOk( req.name, !req.append ) )
	{
		why = "the speaker's class or name cannot be written as the map reads it";
		return POINT_SPLICE_UNSUPPORTED;
	}
	for( int k = 0; k < req.keys.GetNumKeyVals(); k++ )
	{
		const idKeyValue* kv = req.keys.GetKeyVal( k );
		if( !SpeakerSpliceValueOk( kv->GetKey(), false ) || !SpeakerSpliceValueOk( kv->GetValue(), !req.append ) )
		{
			why.Format( "the key '%s' cannot be written as the map reads it", kv->GetKey().c_str() );
			return POINT_SPLICE_UNSUPPORTED;
		}
		const bool identityKey = ( kv->GetKey().Icmp( "classname" ) == 0 || kv->GetKey().Icmp( "name" ) == 0 );
		if( identityKey && ( !req.append || kv->GetValue().Icmp( ( kv->GetKey().Icmp( "name" ) == 0 ) ? req.name : req.classname ) != 0 ) )
		{
			why.Format( "the request changes the block's '%s'", kv->GetKey().c_str() );
			return POINT_SPLICE_UNSUPPORTED;
		}
	}

	//puncho - DLE r2 (AXDLEB-5): then the text, read the way the engine reads it
	if( !SpeakerSpliceCheckText( text, why ) )
	{
		return POINT_SPLICE_UNSUPPORTED;
	}

	idList<ImGuiTools::LightMapBlock> blocks;
	if( !ImGuiTools::LightMapScan( text, blocks ) )
	{
		// unbalanced braces or a broken string
		why = "the map text could not be scanned";
		return POINT_SPLICE_MALFORMED;
	}

	// the file's own line endings, as the light's rewrite takes them
	const char* eol = ( text.Find( "\r\n" ) >= 0 ) ? "\r\n" : "\n";

	// the strict locator: a named update and an append count the name's blocks, an unnamed update the
	// blocks of the class at the origin; the first is remembered, the rest only counted
	int found = -1;
	int count = 0;
	for( int b = 0; b < blocks.Num(); b++ )
	{
		const ImGuiTools::LightMapBlock& block = blocks[ b ];
		bool match;
		if( req.append || !req.name.IsEmpty() )
		{
			// the name case: the update locates by it, the append refuses to take it while a block has it
			match = ( block.hasName && block.name.Icmp( req.name ) == 0 );
		}
		else
		{
			// the unnamed case: class and on-disk origin; a tie is refused, never broken by an ordinal
			const bool sameClass = ( block.classname.Icmp( req.classname ) == 0 );
			const bool nearOrigin = ImGuiTools::LightMapOriginNear( req.diskOrigin, block.origin );
			match = ( !block.hasName && sameClass && nearOrigin );
		}
		if( !match )
		{
			continue;
		}
		count++;
		if( count == 1 )
		{
			found = b;
		}
	}

	if( req.append )
	{
		if( count > 0 )
		{
			// some block already has the name
			why.Format( "the map already has an entity named '%s'", req.name.c_str() );
			return POINT_SPLICE_AMBIGUOUS;
		}

		// a new block of the class with the name and the keys, the rest of the text byte for byte
		ImGuiTools::LightCommit commit;
		commit.classname = req.classname;
		commit.name = req.name;
		commit.dict = req.keys;
		idStr result = text;
		if( result.Length() > 0 && result[ result.Length() - 1 ] != '\n' )
		{
			result += eol;
		}
		ImGuiTools::LightMapAppendBlock( commit, eol, result );
		out = result;
		ordinal = blocks.Num();
		return POINT_SPLICE_APPENDED;
	}

	if( count == 0 )
	{
		why = "no block of the speaker's name, or of its class at its origin, is in the map";
		return POINT_SPLICE_NOT_FOUND;
	}
	if( count > 1 )
	{
		why.Format( "%d blocks match the speaker", count );
		return POINT_SPLICE_AMBIGUOUS;
	}

	const ImGuiTools::LightMapBlock& block = blocks[ found ];
	if( !req.name.IsEmpty() && block.classname.Icmp( req.classname ) != 0 )
	{
		// the name sits on a block of another class
		why.Format( "the name '%s' sits on a '%s' block", req.name.c_str(), block.classname.c_str() );
		return POINT_SPLICE_AMBIGUOUS;
	}
	//puncho - DLE r2 (AXDLEB-10): a named block is the speaker only at the origin it spawned from
	if( !req.name.IsEmpty() && !ImGuiTools::LightMapOriginNear( req.diskOrigin, block.origin ) )
	{
		why.Format( "'%s' moved in the map file since it was loaded", req.name.c_str() );
		return POINT_SPLICE_NOT_FOUND;
	}
	if( block.nested || block.broken )
	{
		// brushes or patches inside, or a key without its value on its line
		why = "the block holds primitives or a key without its value on its line";
		return POINT_SPLICE_REFUSED;
	}
	idStr dupKey;
	if( SpeakerBlockDuplicates( text, block, req, dupKey ) )
	{
		why.Format( "the block holds '%s' twice", dupKey.c_str() );
		return POINT_SPLICE_UNSUPPORTED;
	}
	//puncho - DLE r3 (AXDLEB-4): the touched keys must still be what the level loaded, absence included
	if( req.checkBefore && !SpeakerBlockMatchesBefore( text, block, req, dupKey ) )
	{
		why.Format( "the file's '%s' is not what the level loaded: the map changed on disk since the load", dupKey.c_str() );
		return POINT_SPLICE_REFUSED;
	}

	//puncho - DLE r2 (AXDLEB-10): an unnamed block moved onto another unnamed block of its class would tie on reload
	const idKeyValue* moved = req.keys.FindKey( "origin" );
	if( req.name.IsEmpty() && moved != NULL && !moved->GetValue().IsEmpty() )
	{
		idVec3 destination;
		destination.Zero();
		sscanf( moved->GetValue().c_str(), "%f %f %f", &destination.x, &destination.y, &destination.z );
		for( int b = 0; b < blocks.Num(); b++ )
		{
			if( b != found && !blocks[ b ].hasName && blocks[ b ].classname.Icmp( req.classname ) == 0
					&& ImGuiTools::LightMapOriginNear( destination, blocks[ b ].origin ) )
			{
				why.Format( "another unnamed %s sits at the destination", req.classname.c_str() );
				return POINT_SPLICE_AMBIGUOUS;
			}
		}
	}

	// everything outside the one block is copied byte for byte
	idStr result;
	result.Fill( ' ', text.Length() + 4096 );
	result.Empty();
	idStr key;
	idList<bool> foundKeys;
	result.Append( text.c_str(), block.start );
	ImGuiTools::LightMapRewriteBlock( text, block, req.keys, eol, key, foundKeys, result );
	result.Append( text.c_str() + block.end, text.Length() - block.end );
	out = result;
	ordinal = block.ordinal;
	return POINT_SPLICE_UPDATED;
}
#endif // USE_SOUND_MIXER

// TRACK J ( J-d editor, V1 ): le_select runs this first, so a light picked by name opens in the panel
CONSOLE_COMMAND( le_panel, "the open light editor leaves easy mode for its panel", NULL )
{
	ImGuiTools::LightEditor::Instance().ShowPanel();
}

// TRACK J ( WP-J26 ): the capture rig's hands on the panel ( it cannot click ), after le_select
CONSOLE_COMMAND( le_emitTexture, "sets the light selected in the open light editor to emit_texture 0, 1 or 2, as the panel's Light from choice does, and applies it", NULL )
{
	const char* mode = ( args.Argc() == 2 ) ? args.Argv( 1 ) : "";
	if( idStr::Cmp( mode, "0" ) != 0 && idStr::Cmp( mode, "1" ) != 0 && idStr::Cmp( mode, "2" ) != 0 )
	{
		common->Printf( "usage: le_emitTexture <0|1|2>   ( after editLights and le_select )\n" );
		return;
	}
	ImGuiTools::LightEditor::Instance().CommandEmitTexture( mode[0] - '0' );
}

CONSOLE_COMMAND( le_save, "saves the light selected in the open light editor and every pending Apply to the .map, as the panel's Ctrl+S does", NULL )
{
	ImGuiTools::LightEditor::Instance().CommandSave();
}

#if !defined( ID_RETAIL )
CONSOLE_COMMAND( le_selfTest, "checks the easy-mode light geometry contracts and the map splice", NULL )
{
	ImGuiTools::LightSelfTest test;

	ImGuiTools::SelfTestSplice( test );
	ImGuiTools::SelfTestGeometry( test );
	ImGuiTools::SelfTestColor( test );
	ImGuiTools::SelfTestEmitterKeys( test );
	ImGuiTools::SelfTestEmitterGestures( test );
	ImGuiTools::SelfTestKindSwitch( test );
	ImGuiTools::SelfTestFixBatchB( test );
	ImGuiTools::SelfTestChoicesC( test );
	//puncho start
	ImGuiTools::SelfTestAimStart( test );
	ImGuiTools::SelfTestReviewFixesD( test );
	ImGuiTools::SelfTestEmitterCosts( test );
	//puncho end
	ImGuiTools::SelfTestOpenMode( test );
	ImGuiTools::SelfTestFogKeys( test );		// V7
	ImGuiTools::SelfTestLightShapeKeys( test );		// WP-J10: lamp_radius and shadow_softness
	ImGuiTools::SelfTestTintAndSunAim( test );		// TRACK J ( J-d editor ): tint and intensity, the sun's aim and its keys
	ImGuiTools::SelfTestReviewFixesJ( test );		// TRACK J ( J-d editor ): the Carbon and Neon reviews' fixes
	ImGuiTools::SelfTestEmitTexture( test );		// TRACK J ( WP-J26 ): emit_texture in the game's parse and the editor

	common->Printf( "le_selfTest: %d checks, %d passed, %d failed\n", test.run, test.run - test.failed, test.failed );
}
#endif // !ID_RETAIL
