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

namespace ImGuiTools
{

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
			ImGui::TextColored( ImVec4( 1.0f, 0.75f, 0.2f, 1.0f ), "%s", lastWarning.c_str() );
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


} //namespace ImGuiTools
