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

#include "LightEditor_local.h"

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
idCVar le_maxIntensity( "le_maxIntensity", "64.0", CVAR_TOOL | CVAR_FLOAT | CVAR_ARCHIVE, "light editor: upper clamp of max( r, g, b ) in the panel, T modal, and 3D gizmo", 0.01f, 1000.0f );

namespace ImGuiTools
{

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
void CopyPrefixKeys( const idDict& from, idDict& to, const char* prefix )
{
	for( const idKeyValue* kv = from.MatchPrefix( prefix ); kv != NULL; kv = from.MatchPrefix( prefix, kv ) )
	{
		to.Set( kv->GetKey(), kv->GetValue() );
	}
}

// ---- WP-J21: emit_glow is every light's key ( read as the fog keys are ), not one of the emitter block's, though it shares
// the block's prefix: a light that has it carries no emitter block for it, and the Emitter tab does not take it for a kept
// block. Cancel and the checkpoints copy it with the prefix keys, which puts back exactly what the light had ----

// true when d has a key that starts with prefix other than emit_glow
bool HasEmitterBlockKey( const idDict& d, const char* prefix )
{
	for( const idKeyValue* kv = d.MatchPrefix( prefix ); kv != NULL; kv = d.MatchPrefix( prefix, kv ) )
	{
		if( kv->GetKey().Icmp( LIGHT_EMIT_GLOW_KEY ) != 0 )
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
void ApplyPrefixKeys( idDict& to, const idDict& d, const char* prefix )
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
void RestorePrefixKeys( const idDict& original, const idDict& current, idDict& d, const char* prefix )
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
void CheckpointKeys( const idDict& live, const LightInfo& undo, idDict& emitKeys )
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
void CheckpointUndoDict( const LightInfo& undo, const idDict& live, const idDict& emitKeys, idDict& d )
{
	LightInfo copy = undo;
	copy.ToDict( &d );
	RestorePrefixKeys( emitKeys, live, d, "emit" );
}

// TRACK J ( J-d editor, C4 ): the dict a commit takes to the .map and the in-memory map. ToDict writes only emitter "0" for
// a block a Texture switch kept ( the emit_* keys stay on the entity, so switching back is free ), which was right for the
// live entity and wrong for the map: emit keys edited before the switch never reached the file. The light's live emit keys
// go in first, then ToDict over them
void LightCommitDict( LightInfo& light, const idDict* live, idDict& d )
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
float LightIntensity( const LightInfo& light )
{
	return Max3( light.color.x, light.color.y, light.color.z );
}

// both full angles clamped to 1..120 degrees, with the half-angle tangents kept in step
void SetEmitterCone( emitterData_t& e, float coneH, float coneV )
{
	e.coneH = idMath::ClampFloat( 1.0f, 120.0f, coneH );
	e.coneV = idMath::ClampFloat( 1.0f, 120.0f, coneV );
	e.tanHalfH = idMath::Tan( DEG2RAD( e.coneH * 0.5f ) );
	e.tanHalfV = idMath::Tan( DEG2RAD( e.coneV * 0.5f ) );
}

void SetEmitterConeFromTan( emitterData_t& e, float tanHalfH, float tanHalfV )
{
	SetEmitterCone( e, RAD2DEG( 2.0f * idMath::ATan( tanHalfH ) ), RAD2DEG( 2.0f * idMath::ATan( tanHalfV ) ) );
}


// a spot's range is written R R R; an omni or sun box is scaled as a whole so that its largest
// component is the range, and no component goes below 1
void SetEmitterRange( LightInfo& light, float range )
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
bool EmitterAutoRangeInForce( const LightInfo& light )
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
void EmitterReachChanged( LightInfo& light )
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
void EmitterSetFalloff( LightInfo& light, int falloff )
{
	light.emitter.falloff = falloff;
	EmitterReachChanged( light );
}

// the range was set (a radius or range drag, Q, the wheel, the gizmo, the aim under auto range):
// the limits apply, and under auto range the size follows so the reach stays the one asked for
void EmitterRangeSet( LightInfo& light )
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
void EmitterRangeEdited( LightInfo& light, float rangeBefore )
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
float DragSpeedFor( float value )
{
	return Max( idMath::Fabs( value ) * 0.01f, 0.25f );
}

// either control writes _color = hue * intensity. A changed intensity is a reach edit: under auto
// range an emitter's range follows it. A texture light only gets the colour
void PanelSetColor( LightInfo& light, const idVec3& hue, float intensity )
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
void PanelTintSplit( const idVec3& color, idVec3& tint, float& intensity )
{
	intensity = Max( 1.0f, Max3( color.x, color.y, color.z ) );
	tint.Set( color.x / intensity, color.y / intensity, color.z / intensity );		// a division, so the brightest channel of a blown-out colour is exactly 1
}

// called every frame before the two controls: the pair is split again only when the light's colour is no longer the one the
// pair stands for ( 'shown' ), which is a change from outside the two controls: a selection ( 'valid' cleared by Reset ), an
// undo or redo, Cancel, the T modal, Easy Mode, a reload. A type switch keeps the colour, and so the pair
void PanelTintSync( const idVec3& color, bool& valid, idVec3& shown, idVec3& tint, float& intensity )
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
void PanelTintSet( LightInfo& light, const idVec3& tint, float intensity, idVec3& shown )
{
	PanelSetColor( light, tint, intensity );
	shown = light.color;
}
// ---- END TRACK J ----

// ---- TRACK J ( J-d editor, C8 and C10 ): what no panel or gizmo edit may leave on the light ----

bool PanelFloatBad( float f )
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
void PanelGuardEdits( LightInfo& light, const LightInfo& was )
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

// an emitter omni's lamp is at origin + axis * light_center (the bulb), so its gizmo is drawn there;
// every other light's at its origin
idVec3 LightGizmoOrigin( const LightInfo& light )
{
	if( light.emitter.enabled && light.lightType == LIGHT_POINT && light.hasCenter )
	{
		return light.origin + light.angles.ToMat3() * light.lightCenter;
	}
	return light.origin;
}

// the origin a gizmo at 'gizmoOrigin' gives, with the light's angles already updated: the gizmo turns
// an emitter omni about its bulb
idVec3 LightOriginFromGizmo( const LightInfo& light, const idVec3& gizmoOrigin )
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
void EquilateralForSession( LightInfo& light, bool unticked )
{
	if( unticked && light.emitter.enabled && light.lightType == LIGHT_POINT )
	{
		light.equalRadius = false;
	}
}

// the block a light gets when it first becomes an emitter: every field set, pads cleared
void SeedEmitter( emitterData_t& e, ELightType type )
{
	memset( &e, 0, sizeof( e ) );
	e.enabled = true;
	e.shape = ShapeForLightType( type );
	e.falloff = EMF_INVSQUARE;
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
	e.energyClamp = false;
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
bool LightTextureRefused( const LightInfo& light )
{
	return light.strTexture.Length() > 0 && EM_TextureMaterialRefused( declManager->FindMaterial( light.strTexture, false ) );
}

// ---- TRACK J ( WP-J26, Carbon's review 2 and 3 ) ----
// the Texture combo's pick refused: a fog, blend or ambient material on an emitter at emit_texture 1 or 2, which the game would draw
// at 0 ( EM_ResolveTextureMaterial ) while the editor held 1 or 2
bool TexturePickRefused( const LightInfo& light, const char* name )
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


// a texture light's shape as 'from' has it: its frustum keys and the rotation keys whose frame they are in, in 'to' ( cleared first;
// nothing without light_right, light_target and light_up; an empty value, a deletion in a ToDict output, is not copied )
void CopyFrustumKeys( const idDict& from, idDict& to )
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
void SwitchToEmitter( LightInfo& light, const idDict& spawnArgs )
{
	idDict block;
	CopyPrefixKeys( spawnArgs, block, "emit" );
	block.Delete( "emitter" );
	block.Delete( LIGHT_EMIT_GLOW_KEY );		// WP-J21: not the block's; the light keeps it as it is ( LightInfo::emitGlow )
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
void SwitchToTexture( LightInfo& light )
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
int SetEmitTexture( LightInfo& light, int mode, const idDict& spawnArgs )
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
void SourceToEmitter( LightInfo& light, const idDict& spawnArgs )
{
	if( EM_ParseTextureMode( spawnArgs.GetString( "emit_texture", "" ), NULL ) == EMT_PICTURE && !LightTextureRefused( light ) )		// Carbon's review 5: as the game reads it
	{
		idDict block;
		CopyPrefixKeys( spawnArgs, block, "emit" );
		block.Delete( LIGHT_EMIT_GLOW_KEY );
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

// ---- TRACK V ( V7 ): the Fog tab's helpers ( package plan section 3.3 ). A fog light's density is its fog distance D,
// the key shaderParm3 above 1: Density 0 to 100 is logarithmic over D 8,192 to 32 ( 50 is D 512, next to the engine's
// 500; every 12.5 halve D ). Written without a light in their arguments so that track M's panel can call them ----

float LightFogDensityToDistance( float density )
{
	return FOG_DENSITY_FAR * idMath::Pow( FOG_DENSITY_NEAR / FOG_DENSITY_FAR, idMath::ClampFloat( 0.0f, 100.0f, density ) / 100.0f );
}

float LightFogDistanceToDensity( float distance )
{
	return idMath::ClampFloat( 0.0f, 100.0f, 100.0f * idMath::Log( Max( distance, 1.0f ) / FOG_DENSITY_FAR ) / idMath::Log( FOG_DENSITY_NEAR / FOG_DENSITY_FAR ) );
}

// the faint form: a shaderParm3 of at most 1 that is not 1 is no distance but a strength, at the engine's 500 units
bool LightFogFaint( float parm3 )
{
	return parm3 <= 1.0f && parm3 != 1.0f;
}

// "Make it a fog light": the stock fog material on a texture light ( an emitter switched as the Texture tab switches it )
void LightMakeFogLight( LightInfo& light )
{
	if( light.emitter.enabled )
	{
		SwitchToTexture( light );
	}
	light.pictureEmitter = false;		// TRACK J ( WP-J26 ): a fog material is refused at emit_texture 2: the light becomes a texture light
	light.strTexture = "fogs/basicFog";
}

// the light's material is a fog light ( the renderer's own test, idMaterial::IsFogLight: fogs/pitFog is a blend light )
bool LightIsFogLight( const LightInfo& light )
{
	if( light.emitter.enabled || light.pictureEmitter || light.strTexture.Length() == 0 )		// TRACK J ( WP-J26 ): a picture emitter is an emitter
	{
		return false;
	}
	const idMaterial* material = declManager->FindMaterial( light.strTexture, false );
	return material != NULL && material->IsFogLight();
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

// the length an aim keeps: light_center's own, or the default for none; never under a unit ( V6: as ParseSunAimKeys, so a
// very short centre cannot round the aim away when it is written )
float SunAimLength( const idVec3& center )
{
	const float length = center.Length();
	return ( !( length > 0.0f ) || IEEE_FLT_IS_INF( length ) ) ? SUN_AIM_DEFAULT_LENGTH : Max( length, 1.0f );
}

// light_center for an aim, in degrees
idVec3 SunAimCenter( float azimuth, float elevation, float length )
{
	const float a = DEG2RAD( azimuth );
	const float e = DEG2RAD( elevation );
	const float horizontal = idMath::Cos( e );
	return idVec3( horizontal * idMath::Cos( a ) * length, horizontal * idMath::Sin( a ) * length, idMath::Sin( e ) * length );
}

// the aim of a light_center: the elevation always, and the azimuth ( 0 up to 360 ) unless the direction is straight up or
// down, where it has none and 'azimuth' keeps what it held. No centre is straight up, as the renderer takes it
void SunAimFromCenter( const idVec3& center, float& azimuth, float& elevation )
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
idVec3 SunAimStoredCenter( const LightInfo& light )
{
	return light.hasCenter ? light.lightCenter : vec3_zero;
}

// an azimuth from a control: 0 to 360 as it is ( both ends, so a slider held at 360 does not jump to 0 ), anything else wrapped
float SunAimWrapAzimuth( float azimuth )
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
idStr SunAimKeyText( float degrees )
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
void PanelSunAimSync( const LightInfo& light, bool& valid, idVec3& shown, float& azimuth, float& elevation )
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
void PanelSunAimSet( LightInfo& light, float& azimuth, float& elevation, idVec3& shown )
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


} //namespace ImGuiTools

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
