/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Robert Beckebans

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "../imgui/BFGimgui.h"
#include "../../renderer/RenderCommon.h"
#include "FxVolumeEditor.h"

idCVar r_fxVolumeEditor( "r_fxVolumeEditor", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW,
						 "WP-SPRITE-FX: show in-engine ImGui live-tweaker for active fx_volume instances" );
extern idCVar g_editEntityMode;

namespace ImGuiTools
{

FxVolumeEditor& FxVolumeEditor::Instance()
{
	static FxVolumeEditor instance;
	return instance;
}

FxVolumeEditor::FxVolumeEditor()
	: selectedHandle( 0 )
{
}

bool FxVolumeEditor::IsShown() const
{
	return r_fxVolumeEditor.GetBool();
}

void FxVolumeEditor::ShowIt( bool show )
{
	r_fxVolumeEditor.SetBool( show );
	if( show )
	{
		SetReleaseToolMouse( true );
	}
	else if( com_editors == 0 && g_editEntityMode.GetInteger() == 0 )
	{
		SetReleaseToolMouse( false );
	}
}

void FxVolumeEditor::Close()
{
	r_fxVolumeEditor.SetBool( false );
	selectedHandle = 0;
	if( com_editors == 0 && g_editEntityMode.GetInteger() == 0 )
	{
		SetReleaseToolMouse( false );
	}
}

bool FxVolumeEditor::DrawLayerControls( const char* label, fxLayerSpec_t& layer )
{
	bool changed = false;
	if( !ImGui::CollapsingHeader( label, ImGuiTreeNodeFlags_DefaultOpen ) )
	{
		return false;
	}

	ImGui::PushID( label );

	static const char* kLayerTypes[] = { "none", "grade", "heatHaze", "refraction" };
	int typeIdx = idMath::ClampInt( 0, 3, ( int )layer.type );
	if( ImGui::Combo( "Type", &typeIdx, kLayerTypes, 4 ) )
	{
		layer.type = ( fxLayerType_t )typeIdx;
		changed = true;
	}

	static const char* kFeedNames[] =
	{
		"rgba", "basecolor_rgb", "basecolor_a (.rrr)", "normal (0..1)",
		"roughness (.rrr)", "metallic (.rrr)", "ao (.rrr)", "slot_a (.rrr)", "emissive"
	};
	int feedIdx = idMath::ClampInt( 0, 8, ( int )layer.feed );
	if( ImGui::Combo( "PBR / Map Feed", &feedIdx, kFeedNames, 9 ) )
	{
		layer.feed = ( fxChannelFeed_t )feedIdx;
		changed = true;
	}

	changed |= ImGui::DragFloat2( "Layer Size", &layer.size.x, 0.02f, 0.01f, 64.0f );
	changed |= ImGui::DragFloat2( "Scroll UV/s", &layer.scroll.x, 0.02f, -64.0f, 64.0f );
	changed |= ImGui::SliderFloat( "Distort Strength", &layer.distortStrength, -4.0f, 4.0f );
	changed |= ImGui::SliderFloat( "Distort Freq", &layer.distortFreq, 0.05f, 32.0f );
	changed |= ImGui::SliderFloat( "Exposure (EV)", &layer.exposure, -6.0f, 6.0f );
	changed |= ImGui::SliderFloat( "Contrast", &layer.contrast, 0.0f, 4.0f );
	changed |= ImGui::SliderFloat( "Saturation", &layer.saturation, 0.0f, 4.0f );
	changed |= ImGui::SliderFloat( "Hue (deg)", &layer.hue, -180.0f, 180.0f );
	changed |= ImGui::SliderFloat( "Curve Lift", &layer.curve.x, -0.5f, 0.5f );
	changed |= ImGui::SliderFloat( "Curve Gamma", &layer.curve.y, 0.2f, 3.0f );
	changed |= ImGui::SliderFloat( "Curve Gain", &layer.curve.z, 0.0f, 4.0f );

	ImGui::PopID();
	return changed;
}

void FxVolumeEditor::Draw()
{
	if( !IsShown() )
	{
		return;
	}
	if( com_editors == 0 && g_editEntityMode.GetInteger() == 0 && !ImGuiHook::RightMouseActive() )
	{
		SetReleaseToolMouse( true );
	}

	bool open = true;
	ImGui::SetNextWindowSize( ImVec2( 460.0f, 700.0f ), ImGuiCond_FirstUseEver );
	if( !ImGui::Begin( "WP-SPRITE-FX Volume Live Tweaker", &open ) )
	{
		ImGui::End();
		if( !open )
		{
			ShowIt( false );
		}
		return;
	}
	if( !open )
	{
		ShowIt( false );
		ImGui::End();
		return;
	}

	idRenderWorldLocal* world = tr.primaryWorld;
	if( world == NULL )
	{
		ImGui::TextUnformatted( "No active primaryWorld." );
		ImGui::End();
		return;
	}

	const int numSlots = world->GetNumFxVolumeDefs();
	idList<int> validHandles;
	for( int i = 0; i < numSlots; i++ )
	{
		if( world->GetRenderFxVolume( i ) != NULL )
		{
			validHandles.Append( i );
		}
	}

	if( validHandles.Num() == 0 )
	{
		ImGui::TextUnformatted( "No fx_volume instances in current map." );
		ImGui::End();
		return;
	}

	int listIdx = 0;
	for( int i = 0; i < validHandles.Num(); i++ )
	{
		if( validHandles[i] == selectedHandle )
		{
			listIdx = i;
			break;
		}
	}
	selectedHandle = validHandles[listIdx];

	const renderFxVolume_t* currentPtr = world->GetRenderFxVolume( selectedHandle );
	if( currentPtr == NULL )
	{
		ImGui::End();
		return;
	}

	const char* previewName = currentPtr->debugName[0] ? currentPtr->debugName : "<unnamed>";
	if( ImGui::BeginCombo( "Active FX Volume", va( "[%d] %s", selectedHandle, previewName ) ) )
	{
		for( int i = 0; i < validHandles.Num(); i++ )
		{
			const int h = validHandles[i];
			const renderFxVolume_t* item = world->GetRenderFxVolume( h );
			const char* nm = ( item != NULL && item->debugName[0] ) ? item->debugName : "<unnamed>";
			const bool isSel = ( h == selectedHandle );
			if( ImGui::Selectable( va( "[%d] %s", h, nm ), isSel ) )
			{
				selectedHandle = h;
			}
			if( isSel )
			{
				ImGui::SetItemDefaultFocus();
			}
		}
		ImGui::EndCombo();
	}

	currentPtr = world->GetRenderFxVolume( selectedHandle );
	if( currentPtr == NULL )
	{
		ImGui::End();
		return;
	}

	renderFxVolume_t edited = *currentPtr;
	fxVolumeSpec_t workingSpec;
	R_ResolveEffectiveFxVolumeSpec( edited, workingSpec );

	bool changed = false;
	bool specChanged = false;

	if( ImGui::Button( "Reset to Material" ) )
	{
		edited.hasLiveOverride = false;
		world->UpdateFxVolumeDef( selectedHandle, &edited );
		ImGui::End();
		return;
	}
	ImGui::SameLine();
	if( ImGui::Checkbox( "Hidden", &edited.hidden ) )
	{
		changed = true;
	}

	if( ImGui::CollapsingHeader( "Volume Extents & Framing", ImGuiTreeNodeFlags_DefaultOpen ) )
	{
		changed |= ImGui::DragFloat3( "fx_radius", &edited.radius.x, 1.0f, 1.0f, 4096.0f );
		specChanged |= ImGui::Checkbox( "Billboard Facing", &workingSpec.billboard );
		specChanged |= ImGui::SliderFloat( "Depth Feather", &workingSpec.depthFeather, 0.0f, 128.0f );
		specChanged |= ImGui::SliderFloat( "Edge Feather", &workingSpec.edgeFeather, 0.0f, 0.5f );
		changed |= ImGui::ColorEdit4( "Entity Tint (RGBA)", edited.shaderParms );
	}

	if( ImGui::CollapsingHeader( "Middle 2D Sprite Sheet", ImGuiTreeNodeFlags_DefaultOpen ) )
	{
		specChanged |= ImGui::SliderInt( "Cols", &workingSpec.cols, 1, 16 );
		specChanged |= ImGui::SliderInt( "Rows", &workingSpec.rows, 1, 16 );
		specChanged |= ImGui::SliderInt( "Frame Count", &workingSpec.frameCount, 1, Max( 1, workingSpec.cols * workingSpec.rows ) );
		specChanged |= ImGui::DragFloat( "FPS", &workingSpec.fps, 0.25f, -120.0f, 120.0f );
		specChanged |= ImGui::DragFloat( "Phase", &workingSpec.phase, 0.05f, -64.0f, 64.0f );

		static const char* kPlayModes[] = { "loop", "pingpong", "once", "shaderParm" };
		int modeIdx = idMath::ClampInt( 0, 3, ( int )workingSpec.playMode );
		if( ImGui::Combo( "Play Mode", &modeIdx, kPlayModes, 4 ) )
		{
			workingSpec.playMode = ( fxSpritePlayMode_t )modeIdx;
			specChanged = true;
		}
		if( workingSpec.playMode == FX_PLAY_SHADERVAR )
		{
			const int scrubIdx = idMath::ClampInt( 0, MAX_FX_SHADER_PARMS - 1, workingSpec.scrubParm );
			const bool scrubChanged = ImGui::SliderFloat( va( "Scrub (parm%d)", scrubIdx ), &edited.shaderParms[scrubIdx], 0.0f, 1.0f );
			changed |= scrubChanged;
		}
		specChanged |= ImGui::Checkbox( "Frame Cross-Fade", &workingSpec.crossFade );
		specChanged |= ImGui::DragFloat2( "Sprite Size", &workingSpec.spriteSize.x, 0.02f, 0.01f, 16.0f );
	}

	if( ImGui::CollapsingHeader( "2-Slot Blend & Distortion Coupling", ImGuiTreeNodeFlags_DefaultOpen ) )
	{
		static const char* kBlendModes[] = { "add", "subtract", "overlay", "addsub" };
		int blendIdx = idMath::ClampInt( 0, 3, ( int )workingSpec.blendMode );
		if( ImGui::Combo( "Blend Mode", &blendIdx, kBlendModes, 4 ) )
		{
			workingSpec.blendMode = ( fxBlendMode_t )blendIdx;
			specChanged = true;
		}
		specChanged |= ImGui::SliderFloat( "Opacity", &workingSpec.opacity, 0.0f, 1.0f );
		specChanged |= ImGui::SliderFloat( "Top Warps Bottom", &workingSpec.topWarpsBottom, 0.0f, 2.0f );
	}

	specChanged |= DrawLayerControls( "Bottom FX Layer", workingSpec.bottom );
	specChanged |= DrawLayerControls( "Top FX Layer", workingSpec.top );

	if( specChanged )
	{
		edited.liveOverride = workingSpec;
		edited.hasLiveOverride = true;
		changed = true;
	}
	if( changed )
	{
		world->UpdateFxVolumeDef( selectedHandle, &edited );
	}

	ImGui::End();
}

} // namespace ImGuiTools
