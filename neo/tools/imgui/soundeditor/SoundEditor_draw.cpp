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

#include "precompiled.h"
#pragma hdrstop

#include "SoundEditor.h"
#include "../../../d3xp/Game_local.h"

#if defined( USE_SOUND_MIXER )

#include "../imgui/BFGimgui.h"
#include "ImGuizmo.h"
#include "../../../sound/snd_energyOverrides.h"
#include "../../../sound/snd_audiorecord.h"
#include "SoundEditor_local.h"

extern idCVar com_activeApp;

namespace ImGuiTools
{

static bool DleSetupSoundToolView( viewDef_t& vd )
{
	memset( &vd, 0, sizeof( vd ) );
	if( !gameEdit->PlayerIsValid() || !gameEdit->PlayerGetRenderView( vd.renderView ) )
	{
		return false;
	}
	vd.viewport.x1 = 0;
	vd.viewport.y1 = 0;
	vd.viewport.x2 = renderSystem->GetWidth() - 1;
	vd.viewport.y2 = renderSystem->GetHeight() - 1;
	R_SetupViewMatrix( &vd, idVec3d() );
	R_SetupProjectionMatrix( &vd, false );
	return true;
}

// Fullscreen 3D viewport ImGuizmo (Translate + Scale) and LMB mouse-cursor speaker picking, drawn behind the Sound Editor panel
void SoundEditor::DrawViewportGizmoAndPick( bool busy )
{
	if( game != NULL && game->Shell_IsActive() )
	{
		ClearDragState();
		return;
	}

	const bool hasSelection = DleHasHandle( selected );
	ImGuiIO& io = ImGui::GetIO();
	const ImGuiViewport* vp = ImGui::GetMainViewport();

	ImGui::SetNextWindowPos( vp->Pos );
	ImGui::SetNextWindowSize( vp->Size );
	const ImGuiWindowFlags gizmoFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
										| ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground
										| ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs
										| ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing;

	if( !ImGui::Begin( "##SoundEditorViewportGizmo", NULL, gizmoFlags ) )
	{
		ImGui::End();
		return;
	}

	if( flyGrabMode )
	{
		// Grabbed FPS Fly Mode: minimal center crosshair reticle + mode badge
		ImDrawList* fg = ImGui::GetForegroundDrawList();
		const float cx = vp->Pos.x + vp->Size.x * 0.5f;
		const float cy = vp->Pos.y + vp->Size.y * 0.5f;
		const ImU32 retCol = IM_COL32( 76, 225, 245, 230 );
		const ImU32 shdCol = IM_COL32( 0, 0, 0, 175 );
		const float gap = 4.0f;
		const float arm = 10.0f;
		fg->AddLine( ImVec2( cx - arm + 1.0f, cy + 1.0f ), ImVec2( cx - gap + 1.0f, cy + 1.0f ), shdCol, 2.0f );
		fg->AddLine( ImVec2( cx + gap + 1.0f, cy + 1.0f ), ImVec2( cx + arm + 1.0f, cy + 1.0f ), shdCol, 2.0f );
		fg->AddLine( ImVec2( cx + 1.0f, cy - arm + 1.0f ), ImVec2( cx + 1.0f, cy - gap + 1.0f ), shdCol, 2.0f );
		fg->AddLine( ImVec2( cx + 1.0f, cy + gap + 1.0f ), ImVec2( cx + 1.0f, cy + arm + 1.0f ), shdCol, 2.0f );
		fg->AddLine( ImVec2( cx - arm, cy ), ImVec2( cx - gap, cy ), retCol, 1.5f );
		fg->AddLine( ImVec2( cx + gap, cy ), ImVec2( cx + arm, cy ), retCol, 1.5f );
		fg->AddLine( ImVec2( cx, cy - arm ), ImVec2( cx, cy - gap ), retCol, 1.5f );
		fg->AddLine( ImVec2( cx, cy + gap ), ImVec2( cx, cy + arm ), retCol, 1.5f );

		const char* hint = "FLY MODE  |  F: cursor  |  LMB: pick  |  WASD: move";
		const ImVec2 hSz = ImGui::CalcTextSize( hint );
		const float px = cx - hSz.x * 0.5f;
		const float py = vp->Pos.y + vp->Size.y - hSz.y - 22.0f;
		fg->AddRectFilled( ImVec2( px - 10.0f, py - 4.0f ), ImVec2( px + hSz.x + 10.0f, py + hSz.y + 4.0f ), IM_COL32( 12, 18, 26, 210 ), 4.0f );
		fg->AddRect( ImVec2( px - 10.0f, py - 4.0f ), ImVec2( px + hSz.x + 10.0f, py + hSz.y + 4.0f ), IM_COL32( 76, 215, 240, 175 ), 4.0f );
		fg->AddText( ImVec2( px, py ), IM_COL32( 220, 244, 255, 245 ), hint );

		gizmoDragging = false;
		gizmoWasUsing = false;
		gizmoMovedDuringDrag = false;
		ImGui::End();
		return;
	}

	viewDef_t vd;
	const bool haveView = DleSetupSoundToolView( vd );

	ImGuizmo::SetRect( 0.0f, 0.0f, io.DisplaySize.x, io.DisplaySize.y );
	ImGuizmo::SetOrthographic( false );
	ImGuizmo::SetDrawlist();
	ImGuizmo::SetID( 1 );

	const bool wasUsing = gizmoWasUsing;
	const idVec3 drawOrigin = ( gizmoOp == 0 && wasUsing ) ? gizmoDragOrigin : selectedDraftOrigin;
	const bool inFrontOfCamera = haveView && ( ( drawOrigin - vd.renderView.vieworg ) * vd.renderView.viewaxis[ 0 ] > 3.0f );
	const bool showGizmo = haveView && hasSelection && !selectedReadOnly && !closePrompt && inFrontOfCamera;
	bool gizmoAllowInteract = false;

	if( showGizmo )
	{
		float* cameraView = vd.worldSpace.modelViewMatrix;
		float* cameraProjection = vd.unjitteredProjectionMatrix;
#if ID_REVERSED_Z
		// Patch infinite reversed-Z far plane to finite 65536u so ImGuizmo::ComputeCameraRay avoids w == 0
		float gizmoProjection[ 16 ];
		memcpy( gizmoProjection, vd.unjitteredProjectionMatrix, sizeof( gizmoProjection ) );
		const float gizmoNear = gizmoProjection[ 3 * 4 + 2 ];
		const float gizmoFar = 65536.0f;
		gizmoProjection[ 2 * 4 + 2 ] = gizmoNear / ( gizmoFar - gizmoNear );
		gizmoProjection[ 3 * 4 + 2 ] = gizmoFar * gizmoNear / ( gizmoFar - gizmoNear );
		cameraProjection = gizmoProjection;
#endif

		const bool opLocked = ( gizmoOp == 0 && selectedBound );
		const bool pointerOverUi = io.WantCaptureMouse || ImGui::IsWindowHovered( ImGuiHoveredFlags_AnyWindow ) || ImGui::IsAnyItemActive();
		const bool allowInteract = !busy && !opLocked && !ImGuiHook::RightMouseActive() && ( wasUsing || !pointerOverUi );
		gizmoAllowInteract = allowInteract;

		if( !wasUsing )
		{
			gizmoStartOrigin = selectedDraftOrigin;
			gizmoDragOrigin = selectedDraftOrigin;
			if( readoutMode != 0 )
			{
				gizmoBaseScaleM = ( speakerInputs.speakerM > 0.0f )
					? speakerInputs.speakerM
					: ( ( speakerReadout && speakerResult.reachM > 0.0 ) ? ( float )speakerResult.reachM : 20.0f );
			}
			else
			{
				gizmoBaseScaleM = ( speakerInputs.legacyMaxM > 0.0f )
					? speakerInputs.legacyMaxM
					: ( ( speakerReadout && speakerResult.legacyMaxM > 0.0 ) ? ( float )speakerResult.legacyMaxM : 20.0f );
			}
			gizmoDragPreviewM = gizmoBaseScaleM;
			gizmoLastSentScaleM = gizmoBaseScaleM;
			gizmoMovedDuringDrag = false;
		}

		// Crisp 3D emitter cube marker at the speaker origin (matching LightEditor)
		idMat3 cubeScale = mat3_identity;
		cubeScale[ 0 ][ 0 ] = 12.0f;
		cubeScale[ 1 ][ 1 ] = 12.0f;
		cubeScale[ 2 ][ 2 ] = 12.0f;
		idMat4 cubeMatrix( cubeScale, drawOrigin );
		ImGuizmo::DrawCubes( cameraView, cameraProjection, cubeMatrix.Transpose().ToFloatPtr(), 1 );

		idMat4 gizmoMatrix( mat3_identity, drawOrigin );
		idMat4 manipMatrix = gizmoMatrix.Transpose();

		const float tSnap[ 3 ] = { gizmoTranslateSnap, gizmoTranslateSnap, gizmoTranslateSnap };
		const float* snapPtr = ( gizmoOp == 0 && gizmoTranslateSnap > 0.0f ) ? tSnap : NULL;

		ImGuizmo::Enable( allowInteract );
		ImGuizmo::Manipulate( cameraView, cameraProjection,
							  ( gizmoOp == 0 ) ? ImGuizmo::TRANSLATE : ImGuizmo::SCALE,
							  ( gizmoOp == 0 ) ? ImGuizmo::WORLD : ImGuizmo::LOCAL,
							  manipMatrix.ToFloatPtr(), NULL, snapPtr );
		const bool isUsing = allowInteract && ImGuizmo::IsUsing() && io.MouseDown[ 0 ];
		ImGuizmo::Enable( true );

		if( isUsing )
		{
			gizmoDragging = true;
			char badge[ 96 ];
			badge[ 0 ] = '\0';

			if( gizmoOp == 0 )
			{
				idVec3 newOrigin = manipMatrix.Transpose().GetTranslation();
				const bool finite = ( newOrigin.x == newOrigin.x && newOrigin.y == newOrigin.y && newOrigin.z == newOrigin.z
									  && fabsf( newOrigin.x ) <= 131072.0f && fabsf( newOrigin.y ) <= 131072.0f && fabsf( newOrigin.z ) <= 131072.0f );
				if( finite )
				{
					newOrigin.x = idMath::ClampFloat( -65536.0f, 65536.0f, newOrigin.x );
					newOrigin.y = idMath::ClampFloat( -65536.0f, 65536.0f, newOrigin.y );
					newOrigin.z = idMath::ClampFloat( -65536.0f, 65536.0f, newOrigin.z );
					if( ( newOrigin - gizmoStartOrigin ).LengthSqr() > 1e-4f )
					{
						gizmoMovedDuringDrag = true;
					}
					gizmoDragOrigin = newOrigin;
					if( gizmoMovedDuringDrag )
					{
						dragOriginPending = true;
						dragOriginValue = newOrigin;
						dragToken = sessionToken;
						dragGeneration = worldGeneration;
						dragTarget = selected;
					}
				}
				idStr::snPrintf( badge, sizeof( badge ), "Origin: %.1f, %.1f, %.1f", gizmoDragOrigin.x, gizmoDragOrigin.y, gizmoDragOrigin.z );
			}
			else
			{
				float mt[ 3 ], mr[ 3 ], ms[ 3 ];
				ImGuizmo::DecomposeMatrixToComponents( &manipMatrix[ 0 ][ 0 ], mt, mr, ms );
				float sf = ms[ 0 ];
				if( fabsf( ms[ 0 ] - ms[ 1 ] ) > 1e-3f || fabsf( ms[ 1 ] - ms[ 2 ] ) > 1e-3f )
				{
					float bestDiff = fabsf( ms[ 0 ] - 1.0f );
					for( int axis = 1; axis < 3; axis++ )
					{
						const float d = fabsf( ms[ axis ] - 1.0f );
						if( d > bestDiff )
						{
							bestDiff = d;
							sf = ms[ axis ];
						}
					}
				}
				if( sf == sf )
				{
					sf = idMath::ClampFloat( 0.02f, 25.0f, sf );
					const float nearFloor = ( speakerReadout && speakerResult.nearM > 0.0 ) ? ( float )speakerResult.nearM : 0.0f;
					const float minM = Max( nearFloor + 0.1f, ( readoutMode != 0 ) ? 0.25f : 0.5f );
					const float maxM = Max( ( readoutMode != 0 ) ? 500.0f : 1000.0f, gizmoBaseScaleM * 4.0f );
					float newM = idMath::ClampFloat( minM, maxM, gizmoBaseScaleM * sf );
					const float quant = ( gizmoTranslateSnap > 0.0f ) ? 0.5f : 0.05f;
					newM = idMath::ClampFloat( minM, maxM, floorf( newM / quant + 0.5f ) * quant );
					if( fabsf( newM - gizmoBaseScaleM ) > 1e-3f )
					{
						gizmoMovedDuringDrag = true;
					}
					gizmoDragPreviewM = newM;
					if( gizmoMovedDuringDrag && fabsf( newM - gizmoLastSentScaleM ) > 1e-4f )
					{
						gizmoLastSentScaleM = newM;
						dragScalePending = true;
						dragScaleKey = ( readoutMode != 0 ) ? SND_ENERGY_KEY_REACH : "s_maxdistance";
						dragScaleValue = newM;
						dragScaleQuiet = true;
						dragToken = sessionToken;
						dragGeneration = worldGeneration;
						dragTarget = selected;
					}
				}
				const float ratio = ( gizmoBaseScaleM > 1e-4f ) ? ( gizmoDragPreviewM / gizmoBaseScaleM ) : 1.0f;
				idStr::snPrintf( badge, sizeof( badge ), "%s: %.2f m (x%.2f)",
								 ( readoutMode != 0 ) ? "Reach (s_energy)" : "Stock Max (s_maxdistance)",
								 gizmoDragPreviewM, ratio );
			}

			if( badge[ 0 ] != '\0' )
			{
				ImDrawList* fg = ImGui::GetForegroundDrawList();
				const ImVec2 bSz = ImGui::CalcTextSize( badge );
				const float bx = idMath::ClampFloat( vp->Pos.x + 8.0f, Max( vp->Pos.x + 8.0f, vp->Pos.x + vp->Size.x - bSz.x - 24.0f ), io.MousePos.x + 18.0f );
				const float by = idMath::ClampFloat( vp->Pos.y + 8.0f, Max( vp->Pos.y + 8.0f, vp->Pos.y + vp->Size.y - bSz.y - 16.0f ), io.MousePos.y + 18.0f );
				fg->AddRectFilled( ImVec2( bx - 8.0f, by - 4.0f ), ImVec2( bx + bSz.x + 8.0f, by + bSz.y + 4.0f ), IM_COL32( 12, 18, 26, 225 ), 4.0f );
				fg->AddRect( ImVec2( bx - 8.0f, by - 4.0f ), ImVec2( bx + bSz.x + 8.0f, by + bSz.y + 4.0f ), IM_COL32( 250, 200, 65, 210 ), 4.0f );
				fg->AddText( ImVec2( bx, by ), IM_COL32( 255, 244, 210, 255 ), badge );
			}
		}
		else if( wasUsing )
		{
			// Drag released: flush one final logged commit for Scale so console records the final reach cleanly
			if( gizmoMovedDuringDrag && gizmoOp == 1 )
			{
				dragScalePending = true;
				dragScaleKey = ( readoutMode != 0 ) ? SND_ENERGY_KEY_REACH : "s_maxdistance";
				dragScaleValue = gizmoDragPreviewM;
				dragScaleQuiet = false;
				dragToken = sessionToken;
				dragGeneration = worldGeneration;
				dragTarget = selected;
			}
			gizmoDragging = false;
			gizmoMovedDuringDrag = false;
		}
		gizmoWasUsing = isUsing;
	}
	else
	{
		if( wasUsing )
		{
			ClearDragState();
		}
		gizmoDragging = false;
		gizmoWasUsing = false;
		gizmoMovedDuringDrag = false;
	}

	// Direct LMB mouse-cursor ray pick on speakers in the 3D viewport
	const bool pointerOverUi = io.WantCaptureMouse || ImGui::IsWindowHovered( ImGuiHoveredFlags_AnyWindow )
							   || ImGui::IsAnyItemHovered() || ImGui::IsAnyItemActive();
	const bool gizmoBusy = wasUsing || gizmoWasUsing || ( showGizmo && gizmoAllowInteract && ImGuizmo::IsOver() );
	if( haveView && !busy && !ImGuiHook::RightMouseActive() && !pointerOverUi && !gizmoBusy
			&& ImGui::IsMouseClicked( ImGuiMouseButton_Left ) && io.DisplaySize.x > 1.0f && io.DisplaySize.y > 1.0f )
	{
		const renderView_t& rv = vd.renderView;
		const float ndcX = ( io.MousePos.x / io.DisplaySize.x ) * 2.0f - 1.0f;
		float ndcY = 1.0f - ( io.MousePos.y / io.DisplaySize.y ) * 2.0f;
		if( rv.flipProjection )
		{
			ndcY = -ndcY;
		}
		const float tanHalfX = idMath::Tan( DEG2RAD( rv.fov_x * 0.5f ) );
		const float tanHalfY = idMath::Tan( DEG2RAD( rv.fov_y * 0.5f ) );
		idVec3 rayDir = rv.viewaxis[ 0 ] - rv.viewaxis[ 1 ] * ( ndcX * tanHalfX ) + rv.viewaxis[ 2 ] * ( ndcY * tanHalfY );
		if( rayDir.Normalize() > 0.0f )
		{
			QueueAction( DLE_ACTION_PICK_RAY, 0, NULL, NULL );
			if( sessionOpen && queued.action == DLE_ACTION_PICK_RAY )
			{
				queued.vec = rv.vieworg;
				queued.vec2 = rayDir;
			}
		}
	}

	ImGui::End();
}

//puncho - DLE r2 (AXDLEB-15, -16, -20): the panel draw; it reads only the editor's own state and queues commands, so
// an UpdateScreen redraw (a save's pacifier, a load) can never inspect or change the world
void SoundEditor::Draw()
{
	if( !sessionOpen )
	{
		return;
	}
	if( game != NULL && game->Shell_IsActive() )
	{
		ClearDragState();
		return;
	}

	//puncho - DLE r2 (AXDLEB-15, -17): a lost focus drops the queued command and every held button and key
	//puncho - DLE r3 (AXDLEBR-5): and gives the panel its cursor back; usually the frame boundary saw it first
	ObserveFocus( com_activeApp.GetBool() );

	const bool hasSelection = DleHasHandle( selected );
	const bool busy = reconcilePending || closePrompt;

	// Draw 3D viewport ImGuizmo & handle cursor speaker pick BEHIND the Sound Editor window
	DrawViewportGizmoAndPick( busy );

	// Position opposite s_showMixer (top-left) so the two panels never overlap on first open
	const ImVec2 disp = ImGui::GetIO().DisplaySize;
	const float initW = 464.0f;
	const float initH = Min( 690.0f, Max( 420.0f, disp.y - 24.0f ) );
	ImGui::SetNextWindowPos( ImVec2( Max( 12.0f, disp.x - initW - 12.0f ), 12.0f ), ImGuiCond_FirstUseEver );
	ImGui::SetNextWindowSize( ImVec2( initW, initH ), ImGuiCond_FirstUseEver );
	ImGui::SetNextWindowBgAlpha( 0.92f );

	bool		open = true;
	if( ImGui::Begin( "Sound Editor", &open ) )
	{
		static const ImVec4 colCyan( 0.30f, 0.85f, 0.94f, 1.00f );
		static const ImVec4 colGreen( 0.35f, 0.90f, 0.50f, 1.00f );
		static const ImVec4 colAmber( 0.96f, 0.78f, 0.24f, 1.00f );
		static const ImVec4 colRed( 0.96f, 0.30f, 0.28f, 1.00f );
		static const ImVec4 colDim( 0.58f, 0.64f, 0.70f, 1.00f );

		// Compact status + quick Record toggle + navigation hint header
		ImGui::TextColored( mapDirty || reconcilePending ? colAmber : colGreen, "Map: %s",
							reconcilePending ? "reconcile" : ( mapDirty ? "unsaved" : "clean" ) );
		ImGui::SameLine();
		ImGui::TextColored( defDirty ? colAmber : colGreen, "| Def: %s", defDirty ? "unsaved" : "clean" );
		ImGui::SameLine();
		ImGui::TextColored( colDim, "| WASD: fly, RMB: look" );

		sndAudioRecordStatus_t recSt;
		SndAudioRecord_GetStatus( recSt );
		char recBtn[32];
		if( recSt.active )
		{
			idStr::snPrintf( recBtn, sizeof( recBtn ), "STOP %02d:%02d###hdrRec", ( int )( recSt.elapsedSec / 60.0f ), ( int )recSt.elapsedSec % 60 );
		}
		else
		{
			idStr::snPrintf( recBtn, sizeof( recBtn ), "REC###hdrRec" );
		}
		const float recBtnW = ImGui::CalcTextSize( recBtn, strstr( recBtn, "###" ) ).x + 14.0f;
		ImGui::SameLine( Max( 240.0f, ImGui::GetWindowContentRegionMax().x - recBtnW ) );
		if( recSt.active )
		{
			ImGui::PushStyleColor( ImGuiCol_Button, ImVec4( 0.78f, 0.16f, 0.16f, 1.0f ) );
			ImGui::PushStyleColor( ImGuiCol_ButtonHovered, ImVec4( 0.92f, 0.24f, 0.24f, 1.0f ) );
		}
		if( ImGui::SmallButton( recBtn ) )
		{
			recordPending = recSt.active ? 2 : 1;
		}
		if( recSt.active )
		{
			ImGui::PopStyleColor( 2 );
		}
		if( ImGui::IsItemHovered() )
		{
			ImGui::SetTooltip( recSt.active ? "Stop recording and finalize WAV in debug/audio/" : "Quick-start stereo WAV recording to debug/audio/" );
		}

		// Primary action toolbar
		ImGui::BeginDisabled( busy );
		if( ImGui::Button( "Pick" ) )
		{
			QueueAction( DLE_ACTION_PICK, 0, NULL, NULL );
		}
		if( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
		{
			ImGui::SetTooltip( "Select the speaker under your crosshair" );
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		const bool placeDisabled = busy || mapDirty || chosenShader.IsEmpty();
		ImGui::BeginDisabled( placeDisabled );
		if( ImGui::Button( "Place" ) )
		{
			QueueAction( DLE_ACTION_PLACE, placeLoop ? 1 : 0, chosenShader.c_str(), NULL );
		}
		if( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
		{
			ImGui::SetTooltip( chosenShader.IsEmpty() ? "Choose a sound shader in Browser & Def first"
							   : ( mapDirty ? "Save or Revert current map draft before placing a new speaker"
								   : "Spawn a new speaker with the chosen shader at your crosshair surface" ) );
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::BeginDisabled( busy || !hasSelection || selectedReadOnly );
		if( ImGui::Button( "Move" ) )
		{
			QueueAction( DLE_ACTION_MOVE, 0, NULL, NULL );
		}
		if( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
		{
			ImGui::SetTooltip( !hasSelection ? "Select a speaker first" : ( selectedReadOnly ? "Selected speaker is read-only" : "Move selected speaker to your crosshair surface" ) );
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::BeginDisabled( busy || !mapDirty || selectedReadOnly );
		if( ImGui::Button( "Save Map" ) )
		{
			QueueAction( DLE_ACTION_SAVE_MAP, 0, NULL, NULL );
		}
		if( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
		{
			ImGui::SetTooltip( !mapDirty ? "No unsaved speaker changes" : "Write speaker edits cleanly into the map file" );
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::BeginDisabled( busy || !mapDirty );
		if( ImGui::Button( "Revert" ) )
		{
			QueueAction( DLE_ACTION_DISCARD, 0, NULL, NULL );
		}
		if( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
		{
			ImGui::SetTooltip( "Discard unsaved speaker changes (deletes provisional placements)" );
		}
		ImGui::EndDisabled();
		if( reconcilePending )
		{
			ImGui::SameLine();
			ImGui::BeginDisabled( closePrompt );
			if( ImGui::Button( "Retry" ) )
			{
				QueueAction( DLE_ACTION_RETRY_RECONCILE, 0, NULL, NULL );
			}
			ImGui::EndDisabled();
		}

		// 3D Viewport Gizmo & Flight Toolbar
		{
			const ImVec4 activeCol( 0.16f, 0.56f, 0.68f, 1.0f );
			const ImVec4 activeHov( 0.22f, 0.68f, 0.80f, 1.0f );
			ImGui::BeginDisabled( closePrompt || gizmoDragging );
			const bool moveActive = ( gizmoOp == 0 );
			if( moveActive )
			{
				ImGui::PushStyleColor( ImGuiCol_Button, activeCol );
				ImGui::PushStyleColor( ImGuiCol_ButtonHovered, activeHov );
			}
			if( ImGui::SmallButton( "Move (G)" ) )
			{
				gizmoOp = 0;
			}
			if( moveActive )
			{
				ImGui::PopStyleColor( 2 );
			}
			if( ImGui::IsItemHovered() )
			{
				ImGui::SetTooltip( "3D Translate widget (G): drag arrows/planes to position selected speaker; Arrows + Alt+Up/Down nudge" );
			}
			ImGui::SameLine();
			const bool scaleActive = ( gizmoOp == 1 );
			if( scaleActive )
			{
				ImGui::PushStyleColor( ImGuiCol_Button, activeCol );
				ImGui::PushStyleColor( ImGuiCol_ButtonHovered, activeHov );
			}
			if( ImGui::SmallButton( "Scale (R)" ) )
			{
				gizmoOp = 1;
			}
			if( scaleActive )
			{
				ImGui::PopStyleColor( 2 );
			}
			if( ImGui::IsItemHovered() )
			{
				ImGui::SetTooltip( "3D Radius/Scale widget (R): drag handle to visually scale speaker reach (s_energy / s_maxdistance)" );
			}
			ImGui::EndDisabled();

			ImGui::SameLine();
			static const float snapVals[ 5 ] = { 0.0f, 1.0f, 4.0f, 8.0f, 16.0f };
			static const char* const snapLabels[ 5 ] = { "Snap: Off", "Snap: 1u", "Snap: 4u", "Snap: 8u", "Snap: 16u" };
			int snapIdx = 0;
			for( int s = 1; s < 5; s++ )
			{
				if( fabsf( gizmoTranslateSnap - snapVals[ s ] ) < 0.01f )
				{
					snapIdx = s;
					break;
				}
			}
			ImGui::SetNextItemWidth( 86.0f );
			if( ImGui::Combo( "##dleSnap", &snapIdx, snapLabels, 5 ) )
			{
				gizmoTranslateSnap = snapVals[ snapIdx ];
			}
			if( ImGui::IsItemHovered() )
			{
				ImGui::SetTooltip( "Grid snap for 3D Move gizmo & Arrow nudge (and 0.5m step for Scale gizmo)" );
			}

			ImGui::SameLine();
			ImGui::BeginDisabled( closePrompt );
			const bool flyActive = flyGrabMode;
			if( flyActive )
			{
				ImGui::PushStyleColor( ImGuiCol_Button, activeCol );
				ImGui::PushStyleColor( ImGuiCol_ButtonHovered, activeHov );
			}
			if( ImGui::SmallButton( flyActive ? "Cursor (F)" : "Fly (F)" ) )
			{
				flyGrabMode = !flyGrabMode;
				if( flyGrabMode )
				{
					ClearDragState();
				}
				SetReleaseToolMouse( !flyGrabMode );
				ImGuiHook::ResetInputLatches();
			}
			if( flyActive )
			{
				ImGui::PopStyleColor( 2 );
			}
			if( ImGui::IsItemHovered() )
			{
				ImGui::SetTooltip( "Toggle grabbed FPS Fly Mode (F): full mouselook + LMB crosshair speaker pick" );
			}
			ImGui::EndDisabled();
		}
		if( hasSelection && selectedBound )
		{
			ImGui::TextColored( colAmber, "Bound speaker: Move locked; Scale (R) active" );
		}

		if( !saveMessage.IsEmpty() )
		{
			ImGui::TextColored( colCyan, "%s", saveMessage.c_str() );
		}
		if( mapEdited )
		{
			ImGui::TextColored( colAmber, "Map edited on disk: reload map before gameplay saves" );
		}

		ImGui::Separator();

		if( ImGui::BeginTabBar( "##SoundEditorTabs" ) )
		{
			// ---------------- TAB 1: SPEAKER ----------------
			if( ImGui::BeginTabItem( "Speaker" ) )
			{
				if( !hasSelection )
				{
					ImGui::TextDisabled( "No speaker selected. Click a speaker in 3D (LMB), press F for Fly Mode, or pick below." );
				}
				else
				{
					// Selected speaker banner + live playback status + controls
					ImGui::TextColored( colCyan, "%s", selectedName.c_str() );
					ImGui::SameLine();
					if( selectedIsPlaying )
					{
						ImGui::TextColored( colGreen, "[PLAYING]" );
					}
					else if( selectedIsTimerOn )
					{
						ImGui::TextColored( colAmber, "[TIMER]" );
					}
					else
					{
						ImGui::TextColored( colDim, "[STOPPED]" );
					}
					if( selectedReadOnly )
					{
						ImGui::SameLine();
						ImGui::TextColored( colRed, "(read-only)" );
					}
					else if( selectedProvisional )
					{
						ImGui::SameLine();
						ImGui::TextColored( colAmber, "(new)" );
					}

					if( selectedReadOnly && !selectedReadOnlyWhy.IsEmpty() )
					{
						ImGui::PushStyleColor( ImGuiCol_Text, colRed );
						ImGui::TextWrapped( "Read-only: %s", selectedReadOnlyWhy.c_str() );
						ImGui::PopStyleColor();
					}
					if( !locatorBaseValid && !locatorBaseWhy.IsEmpty() )
					{
						ImGui::PushStyleColor( ImGuiCol_Text, colAmber );
						ImGui::TextWrapped( "Save Map unavailable: %s", locatorBaseWhy.c_str() );
						ImGui::PopStyleColor();
					}

					// Playback, Teleport, Assign Shader row
					ImGui::BeginDisabled( closePrompt );
					if( ImGui::Button( "Play" ) )
					{
						QueueAction( DLE_ACTION_PLAY, 0, NULL, NULL );
					}
					ImGui::SameLine();
					if( ImGui::Button( "Stop" ) )
					{
						QueueAction( DLE_ACTION_STOP, 0, NULL, NULL );
					}
					ImGui::SameLine();
					if( ImGui::Button( "Go To" ) )
					{
						QueueAction( DLE_ACTION_TELEPORT, 0, NULL, NULL );
					}
					if( ImGui::IsItemHovered() )
					{
						ImGui::SetTooltip( "Teleport near the selected speaker and face it" );
					}
					ImGui::EndDisabled();
					ImGui::SameLine();
					const bool canAssign = !busy && !selectedReadOnly && !chosenShader.IsEmpty() && chosenShader.Icmp( selectedShader ) != 0;
					ImGui::BeginDisabled( !canAssign );
					if( ImGui::Button( "Assign Shader" ) )
					{
						QueueAction( DLE_ACTION_ASSIGN, 0, chosenShader.c_str(), NULL );
					}
					if( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
					{
						if( chosenShader.IsEmpty() )
						{
							ImGui::SetTooltip( "Choose a shader in Browser & Def tab first" );
						}
						else
						{
							ImGui::SetTooltip( "Assign '%s' to this speaker", chosenShader.c_str() );
						}
					}
					ImGui::EndDisabled();

					// Shader line with clean inherited flags (no dangling empty colon)
					idStr inheritedFlags;
					if( selectedShaderFlags & SSF_LOOPING )
					{
						inheritedFlags.Append( "looping " );
					}
					if( selectedShaderFlags & SSF_OMNIDIRECTIONAL )
					{
						inheritedFlags.Append( "omni " );
					}
					if( selectedShaderFlags & SSF_NO_OCCLUSION )
					{
						inheritedFlags.Append( "no-occlusion " );
					}
					if( inheritedFlags.IsEmpty() )
					{
						ImGui::Text( "Shader: %s", selectedShader.IsEmpty() ? "(none)" : selectedShader.c_str() );
					}
					else
					{
						ImGui::Text( "Shader: %s [%s]", selectedShader.IsEmpty() ? "(none)" : selectedShader.c_str(), inheritedFlags.c_str() );
					}

					// Distance, Falloff Curve, Reach & dB Inspector
					ImGui::Separator();
					DrawSpeakerInspector( busy );

					// Collapsible Origin & Full Key Controls (all 11 editable keys!)
					if( ImGui::CollapsingHeader( "Origin & Speaker Properties" ) )
					{
						ImGui::BeginDisabled( busy || selectedReadOnly );
						ImGui::BeginDisabled( selectedBound );
						ImGui::SetNextItemWidth( -64.0f );
						ImGui::DragFloat3( "##dleOrigin", &speakerOriginInput.x, 1.0f, -65536.0f, 65536.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp );
						const bool orgDeactivated = ImGui::IsItemDeactivatedAfterEdit();
						ImGui::SameLine();
						if( ImGui::Button( "Apply##org" ) || orgDeactivated )
						{
							QueueAction( DLE_ACTION_SET_ORIGIN, 0, NULL, NULL );
							if( sessionOpen && queued.action == DLE_ACTION_SET_ORIGIN )
							{
								queued.vec = speakerOriginInput;
							}
						}
						ImGui::EndDisabled();
						ImGui::TextDisabled( "Baseline: %s", selectedOrigin.ToString() );

						// Boolean flags: s_looping, s_omni, s_occlusion (SSF_NO_OCCLUSION), s_waitfortrigger
						auto DrawBoolKey = [&]( const char* label, const char* key, bool sameLine )
						{
							if( sameLine ) { ImGui::SameLine(); }
							idStr val;
							bool on = DraftAuthored( key, val ) && atoi( val ) != 0;
							if( ImGui::Checkbox( label, &on ) )
							{
								if( idStr::Icmp( key, "s_looping" ) == 0 )
								{
									QueueAction( DLE_ACTION_LOOP, on ? 1 : 0, NULL, NULL );
								}
								else
								{
									QueueAction( DLE_ACTION_EDIT_KEY, 0, va_str( "%s=%s", key, on ? "1" : "" ).c_str(), NULL );
								}
							}
						};
						DrawBoolKey( "Loop", "s_looping", false );
						DrawBoolKey( "Omni", "s_omni", true );
						DrawBoolKey( "No occlusion", "s_occlusion", true );
						DrawBoolKey( "WaitTrigger", "s_waitfortrigger", true );

						// Numeric keys: s_mindistance, s_maxdistance, wait, random (persistent values commit on drag release)
						auto DrawFloatKey = [&]( const char* label, const char* key, float& editVal, float speed, float minV, float maxV )
						{
							idStr curStr;
							const bool authored = DraftAuthored( key, curStr );
							ImGui::SetNextItemWidth( 96.0f );
							ImGui::PushID( key );
							ImGui::DragFloat( label, &editVal, speed, minV, maxV, "%.2f", ImGuiSliderFlags_AlwaysClamp );
							const bool deactivated = ImGui::IsItemDeactivatedAfterEdit();
							if( !ImGui::IsItemActive() && !deactivated )
							{
								editVal = authored ? ( float )atof( curStr.c_str() ) : 0.0f;
							}
							if( deactivated )
							{
								QueueAction( DLE_ACTION_EDIT_KEY, 0, va_str( "%s=%g", key, editVal ).c_str(), NULL );
							}
							ImGui::SameLine();
							ImGui::BeginDisabled( !authored );
							if( ImGui::SmallButton( "Clr" ) )
							{
								editVal = 0.0f;
								QueueAction( DLE_ACTION_EDIT_KEY, 0, va_str( "%s=", key ).c_str(), NULL );
							}
							ImGui::EndDisabled();
							ImGui::PopID();
						};
						DrawFloatKey( "s_mindistance", "s_mindistance", speakerMinDistInput, 0.25f, 0.0f, 500.0f );
						DrawFloatKey( "s_maxdistance", "s_maxdistance", speakerMaxDistInput, 0.5f, 0.0f, 1000.0f );
						DrawFloatKey( "wait (sec)", "wait", speakerWaitInput, 0.1f, 0.0f, 300.0f );
						DrawFloatKey( "random (sec)", "random", speakerRandomInput, 0.1f, 0.0f, 300.0f );
						ImGui::EndDisabled();

						// Clean aligned key provenance table
						if( ImGui::BeginTable( "##dleKeyTable", 4, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp ) )
						{
							ImGui::TableSetupColumn( "Key", ImGuiTableColumnFlags_WidthFixed, 108.0f );
							ImGui::TableSetupColumn( "Source", ImGuiTableColumnFlags_WidthFixed, 64.0f );
							ImGui::TableSetupColumn( "Live" );
							ImGui::TableSetupColumn( "Draft" );
							ImGui::TableHeadersRow();
							for( int i = 0; i < NUM_SELECTED_KEYS; i++ )
							{
								const idKeyValue* edit = draftKeys.FindKey( dleEditableKeys[ i ] );
								ImGui::TableNextRow();
								ImGui::TableSetColumnIndex( 0 );
								ImGui::TextUnformatted( dleEditableKeys[ i ] );
								ImGui::TableSetColumnIndex( 1 );
								ImGui::TextColored( selectedKeys[ i ].authored ? colCyan : colDim, "%s",
													selectedKeys[ i ].authored ? "authored" : "inherit" );
								ImGui::TableSetColumnIndex( 2 );
								ImGui::TextUnformatted( selectedKeys[ i ].liveValue.c_str() );
								ImGui::TableSetColumnIndex( 3 );
								if( edit != NULL )
								{
									ImGui::TextColored( colAmber, "%s", edit->GetValue().IsEmpty() ? "(cleared)" : edit->GetValue().c_str() );
								}
							}
							ImGui::EndTable();
						}
					}
				}

				// Map Speakers List (auto-populated on open, filtered)
				ImGui::Separator();
				ImGui::SetNextItemWidth( -118.0f );
				ImGui::InputTextWithHint( "##dleSpkFilter", "Filter map speakers...", speakerFilter, sizeof( speakerFilter ) );
				ImGui::SameLine();
				if( ImGui::Button( "X##clearSpk" ) )
				{
					speakerFilter[ 0 ] = '\0';
				}
				ImGui::SameLine();
				ImGui::BeginDisabled( closePrompt );
				if( ImGui::Button( "Refresh##spkList" ) )
				{
					QueueAction( DLE_ACTION_LIST, 0, NULL, NULL );
				}
				ImGui::EndDisabled();
				if( speakerListTotal > speakerListCount )
				{
					ImGui::TextDisabled( "Showing %d of %d speakers (cap %d)", speakerListCount, speakerListTotal, MAX_LISTED_SPEAKERS );
				}
				else
				{
					ImGui::TextDisabled( "%d map speaker(s)", speakerListCount );
				}
				if( speakerListCount > 0 )
				{
					if( ImGui::BeginChild( "dle speakers", ImVec2( 0, 145 ), true ) )
					{
						for( int i = 0; i < speakerListCount; i++ )
						{
							if( speakerFilter[ 0 ] != '\0' && idStr::FindText( speakerListNames[ i ].c_str(), speakerFilter, false ) < 0 )
							{
								continue;
							}
							ImGui::PushID( i );
							if( ImGui::Selectable( speakerListNames[ i ].c_str(), DleSameHandle( speakerList[ i ], selected ) ) && !closePrompt )
							{
								QueueAction( DLE_ACTION_SELECT, 0, NULL, &speakerList[ i ] );
							}
							ImGui::PopID();
						}
					}
					ImGui::EndChild();
				}
				ImGui::EndTabItem();
			}

			// ---------------- TAB 2: BROWSER & DEFINITION ----------------
			if( ImGui::BeginTabItem( "Browser & Def" ) )
			{
				DrawSoundBrowser();
				ImGui::Separator();
				DrawDefinitionInspector( closePrompt );
				ImGui::EndTabItem();
			}

			// ---------------- TAB 3: ACOUSTICS & MIXER ----------------
			if( ImGui::BeginTabItem( "Acoustics & Mixer" ) )
			{
				DrawAcousticsMixerTab();
				ImGui::EndTabItem();
			}

			// ---------------- TAB 4: RECORD AUDIO ----------------
			if( ImGui::BeginTabItem( "Record" ) )
			{
				DrawRecordTab();
				ImGui::EndTabItem();
			}

			ImGui::EndTabBar();
		}
	}
	ImGui::End();

	//puncho - DLE r2 (AXDLEB-15): the window X queues a versioned close, never a posted toggle
	if( !open )
	{
		QueueAction( DLE_ACTION_CLOSE, 0, NULL, NULL );
	}

	//puncho - DLE r2 (AXDLEB-16): the prompt: each dirty scope offers what it has (the map its Save and Discard, a
	// pending reconcile its Retry and Abandon, the definition its Discard until its writer lands), and Cancel keeps
	// every draft and the tool; the answers are queued, and the tic completes the request once all are clean
	if( closePrompt )
	{
		ImGui::OpenPopup( "DLE unsaved changes" );
	}
	if( ImGui::BeginPopupModal( "DLE unsaved changes", NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove ) )
	{
		static const char* const requestText[ 5 ] = { "(nothing)", "close the sound editor", "switch to the light editor",
													  "switch to the AF editor", "select another speaker"
													};
		ImGui::Text( "Before you %s:", requestText[ ( request >= 0 && request < 5 ) ? request : 0 ] );
		if( request == DLE_REQUEST_SELECT )
		{
			ImGui::Text( "  (%s)", requestName.c_str() );
		}
		if( mapDirty )
		{
			ImGui::Text( "Map: unsaved changes to %s", hasSelection ? selectedName.c_str() : "a removed speaker" );
			ImGui::BeginDisabled( selectedReadOnly || !hasSelection );
			if( ImGui::Button( "Save Map" ) )
			{
				QueueAction( DLE_ACTION_PROMPT_SAVE, 0, NULL, NULL );
			}
			ImGui::EndDisabled();
			ImGui::SameLine();
			if( ImGui::Button( "Discard map draft" ) )
			{
				QueueAction( DLE_ACTION_PROMPT_DISCARD_MAP, 0, NULL, NULL );
			}
		}
		if( reconcilePending && !commitLeftPending )
		{
			ImGui::Text( "Map: %s holds the saved speaker; the in-memory map does not yet", lastSavePath.c_str() );
			if( ImGui::Button( "Retry" ) )
			{
				QueueAction( DLE_ACTION_PROMPT_SAVE, 0, NULL, NULL );
			}
			ImGui::SameLine();
			if( ImGui::Button( "Abandon reconcile" ) )
			{
				QueueAction( DLE_ACTION_PROMPT_ABANDON, 0, NULL, NULL );
			}
		}
		//puncho - DLE r5 (AXDLE5-4): an unverified table is its own line: Save Definition reads it again (no second write),
		// Reload takes the file as it is once no draft is left; Discard drops only the draft
		const bool unverified = DefinitionUnverified();
		if( defDirty || unverified )
		{
			//puncho - DLE5 (R-DLE-7): the definition scope's Save and Discard, now that it has its writer
			if( defDirty )
			{
				ImGui::Text( "Definition: unsaved reach for %d definition(s)", defDraft.Num() );
			}
			if( unverified )
			{
				ImGui::Text( "Definition: the published table has not verified" );
			}
			if( ImGui::Button( "Save Definition" ) )
			{
				QueueAction( DLE_ACTION_PROMPT_SAVE_DEF, 0, NULL, NULL );
			}
			ImGui::SameLine();
			ImGui::BeginDisabled( !defDirty );
			if( ImGui::Button( "Discard definition draft" ) )
			{
				QueueAction( DLE_ACTION_PROMPT_DISCARD_DEF, 0, NULL, NULL );
			}
			ImGui::EndDisabled();
			ImGui::SameLine();
			ImGui::BeginDisabled( !unverified || defDirty );
			if( ImGui::Button( "Reload table" ) )
			{
				QueueAction( DLE_ACTION_PROMPT_RELOAD_DEF, 0, NULL, NULL );
			}
			ImGui::EndDisabled();
			if( !defMessage.IsEmpty() )
			{
				ImGui::TextWrapped( "%s", defMessage.c_str() );
			}
		}
		if( !saveMessage.IsEmpty() )
		{
			ImGui::TextWrapped( "%s", saveMessage.c_str() );
		}
		if( ImGui::Button( "Cancel" ) )
		{
			CancelPrompt();	//puncho - DLE r3 (AXDLEBR-4): an answer queued before it is dropped with the request
		}
		if( !closePrompt )
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
}

void SoundEditor::DrawAcousticsMixerTab()
{
	// Quick HUD & Output controls
	int showMixer = cvarSystem->GetCVarInteger( "s_showMixer" );
	const char* mixerModes[] = { "Off (0)", "HUD + Meters + RTA (1)", "HUD + Sync/Glitches (2)" };
	ImGui::SetNextItemWidth( 190.0f );
	if( ImGui::Combo( "Mixer HUD", &showMixer, mixerModes, 3 ) )
	{
		cvarSystem->SetCVarInteger( "s_showMixer", showMixer );
	}

	float volDb = cvarSystem->GetCVarFloat( "s_volume_dB" );
	ImGui::SetNextItemWidth( 190.0f );
	if( ImGui::SliderFloat( "Volume (dB)", &volDb, -40.0f, 0.0f, "%.1f dB" ) )
	{
		cvarSystem->SetCVarFloat( "s_volume_dB", volDb );
	}
	ImGui::SameLine();
	bool muted = ( soundSystem != NULL ) && soundSystem->IsMuted();
	if( ImGui::Checkbox( "Mute", &muted ) && soundSystem != NULL )
	{
		soundSystem->SetMute( muted );
	}

	bool hrtf = cvarSystem->GetCVarBool( "s_roomHeadphones" );
	if( ImGui::Checkbox( "CIPIC-124 Binaural HRTF (s_roomHeadphones)", &hrtf ) )
	{
		cvarSystem->SetCVarBool( "s_roomHeadphones", hrtf );
	}

	int distLaw = ( cvarSystem->GetCVarInteger( "s_distanceLaw" ) != 0 ) ? 1 : 0;
	const char* lawModes[] = { "Stock Doom 3 (0)", "Energy / Reach Law (1)" };
	ImGui::SetNextItemWidth( 190.0f );
	if( ImGui::Combo( "Distance Law", &distLaw, lawModes, 2 ) )
	{
		cvarSystem->SetCVarInteger( "s_distanceLaw", distLaw );
	}

	int occEdge = idMath::ClampInt( 0, 2, cvarSystem->GetCVarInteger( "s_occlusionEdge" ) );
	const char* occModes[] = { "Legacy 4-Ray (0)", "D1 dB Glide (1)", "D2 Edge Diffraction (2)" };
	ImGui::SetNextItemWidth( 190.0f );
	if( ImGui::Combo( "Wall Occlusion", &occEdge, occModes, 3 ) )
	{
		cvarSystem->SetCVarInteger( "s_occlusionEdge", occEdge );
	}

	ImGui::Separator();
	ImGui::TextDisabled( "Baked Acoustics & Reverb" );

	bool acousticsOn = cvarSystem->GetCVarBool( "s_acoustics" );
	if( ImGui::Checkbox( "Baked Acoustics (s_acoustics)", &acousticsOn ) )
	{
		cvarSystem->SetCVarBool( "s_acoustics", acousticsOn );
	}
	bool earlyEchoes = cvarSystem->GetCVarBool( "s_acousticEarlyEchoes" );
	if( ImGui::Checkbox( "Early Echoes", &earlyEchoes ) )
	{
		cvarSystem->SetCVarBool( "s_acousticEarlyEchoes", earlyEchoes );
	}
	ImGui::SameLine();
	bool srcEchoes = cvarSystem->GetCVarBool( "s_acousticSourceEchoes" );
	if( ImGui::Checkbox( "Source Echoes", &srcEchoes ) )
	{
		cvarSystem->SetCVarBool( "s_acousticSourceEchoes", srcEchoes );
	}

	float revSend = cvarSystem->GetCVarFloat( "s_acousticReverbSend" );
	ImGui::SetNextItemWidth( 190.0f );
	if( ImGui::SliderFloat( "Reverb Send", &revSend, 0.0f, 2.0f, "%.2f" ) )
	{
		cvarSystem->SetCVarFloat( "s_acousticReverbSend", revSend );
	}

	ImGui::Separator();
	ImGui::TextDisabled( "3D Viewport Debug Overlays" );
	ImGui::Checkbox( "3D Speaker Boxes", &showWorldDebug );
	ImGui::SameLine();
	ImGui::BeginDisabled( !showWorldDebug );
	ImGui::Checkbox( "Near/Reach Spheres", &showRangeSpheres );
	ImGui::EndDisabled();

	int drawSounds = idMath::ClampInt( 0, 2, cvarSystem->GetCVarInteger( "s_drawSounds" ) );
	const char* drawSoundModes[] = { "Off (0)", "Playing (1)", "All Emitters (2)" };
	ImGui::SetNextItemWidth( 190.0f );
	if( ImGui::Combo( "s_drawSounds", &drawSounds, drawSoundModes, 3 ) )
	{
		cvarSystem->SetCVarInteger( "s_drawSounds", drawSounds );
	}

	// Bitmask toggles for s_acousticsShow
	int showBits = cvarSystem->GetCVarInteger( "s_acousticsShow" );
	auto ShowBit = [&]( const char* label, int bit, bool sameLine )
	{
		if( sameLine ) { ImGui::SameLine(); }
		bool on = ( showBits & bit ) != 0;
		if( ImGui::Checkbox( label, &on ) )
		{
			showBits = on ? ( showBits | bit ) : ( showBits & ~bit );
			cvarSystem->SetCVarInteger( "s_acousticsShow", showBits );
		}
	};
	ShowBit( "Probes", 1, false );
	ShowBit( "Cells", 2, true );
	ShowBit( "Zones", 4, true );
	ShowBit( "Doors", 8, true );
	ShowBit( "Plugs", 16, false );
	ShowBit( "Rooms", 32, true );
	ShowBit( "Echoes", 64, true );

	if( ImGui::CollapsingHeader( "Master Bus DSP" ) )
	{
		bool hdr = ( cvarSystem->GetCVarFloat( "s_mixHdr" ) != 0.0f );
		if( ImGui::Checkbox( "HDR Loudness Window", &hdr ) )
		{
			cvarSystem->SetCVarFloat( "s_mixHdr", hdr ? 1.0f : 0.0f );
		}
		bool eq = ( cvarSystem->GetCVarFloat( "s_mixEq" ) != 0.0f );
		if( ImGui::Checkbox( "Master Tone EQ", &eq ) )
		{
			cvarSystem->SetCVarFloat( "s_mixEq", eq ? 1.0f : 0.0f );
		}
		bool comp = ( cvarSystem->GetCVarFloat( "s_mixCompress" ) != 0.0f );
		if( ImGui::Checkbox( "Master Compressor", &comp ) )
		{
			cvarSystem->SetCVarFloat( "s_mixCompress", comp ? 1.0f : 0.0f );
		}
		float ceilDb = cvarSystem->GetCVarFloat( "s_mixLimitCeilingDb" );
		ImGui::SetNextItemWidth( 190.0f );
		if( ImGui::SliderFloat( "Limiter Ceiling", &ceilDb, -12.0f, 0.0f, "%.1f dBFS" ) )
		{
			cvarSystem->SetCVarFloat( "s_mixLimitCeilingDb", ceilDb );
		}
	}
}

void SoundEditor::DrawRecordTab()
{
	sndAudioRecordStatus_t st;
	SndAudioRecord_GetStatus( st );

	static const ImVec4 colCyan( 0.30f, 0.85f, 0.94f, 1.00f );
	static const ImVec4 colGreen( 0.35f, 0.90f, 0.50f, 1.00f );
	static const ImVec4 colRed( 0.96f, 0.30f, 0.28f, 1.00f );
	static const ImVec4 colAmber( 0.96f, 0.78f, 0.24f, 1.00f );

	ImGui::TextColored( colCyan, "Stereo WAV Audio Capture (44.1 kHz, 16-bit PCM)" );
	ImGui::TextDisabled( "Output folder: debug/audio/ (timestamped + game version)" );
	ImGui::Separator();

	ImGui::BeginDisabled( st.active );
	ImGui::SetNextItemWidth( 220.0f );
	ImGui::InputTextWithHint( "Optional Tag", "e.g. shotgun_room", recordTag, sizeof( recordTag ) );
	ImGui::Checkbox( "Apply master volume (s_volume_dB)", &recordApplyMaster );
	if( ImGui::IsItemHovered() )
	{
		ImGui::SetTooltip( "Checked: captures at your listening volume. Unchecked: captures full-scale pre-master mix." );
	}
	ImGui::EndDisabled();

	ImGui::Spacing();
	if( st.active )
	{
		ImGui::PushStyleColor( ImGuiCol_Button, ImVec4( 0.78f, 0.16f, 0.16f, 1.0f ) );
		ImGui::PushStyleColor( ImGuiCol_ButtonHovered, ImVec4( 0.92f, 0.24f, 0.24f, 1.0f ) );
		if( ImGui::Button( "Stop Recording & Save WAV", ImVec2( 220.0f, 32.0f ) ) )
		{
			recordPending = 2;
		}
		ImGui::PopStyleColor( 2 );
	}
	else
	{
		ImGui::PushStyleColor( ImGuiCol_Button, ImVec4( 0.16f, 0.52f, 0.28f, 1.0f ) );
		ImGui::PushStyleColor( ImGuiCol_ButtonHovered, ImVec4( 0.22f, 0.66f, 0.36f, 1.0f ) );
		if( ImGui::Button( "Start Recording Audio", ImVec2( 220.0f, 32.0f ) ) )
		{
			recordPending = 1;
		}
		ImGui::PopStyleColor( 2 );
	}

	ImGui::Spacing();
	ImGui::Separator();

	if( st.active )
	{
		const int mins = ( int )( st.elapsedSec / 60.0f );
		const float secs = st.elapsedSec - ( float )( mins * 60 );
		const float sizeMB = ( float )st.bytesWritten / ( 1024.0f * 1024.0f );
		ImGui::TextColored( colRed, "RECORDING   %02d:%04.1f   (%.2f MB)", mins, secs, sizeMB );
		if( st.droppedBlocks > 0 )
		{
			ImGui::TextColored( colAmber, "Warning: %u audio block(s) dropped during hitch", st.droppedBlocks );
		}
		const float peakDb = ( st.peakLevel > 1e-6f ) ? Max( -60.0f, 20.0f * log10f( st.peakLevel ) ) : -60.0f;
		const float frac = idMath::ClampFloat( 0.0f, 1.0f, ( peakDb + 60.0f ) / 60.0f );
		ImGui::ProgressBar( frac, ImVec2( -1.0f, 14.0f ), ( st.peakLevel > 1e-6f ) ? va( "Peak %.1f dBFS", peakDb ) : "Silent" );
		ImGui::TextWrapped( "Writing: %s", st.path );
	}
	else if( st.path[ 0 ] != '\0' )
	{
		ImGui::TextColored( colGreen, "Idle - Last recording saved:" );
		ImGui::TextWrapped( "%s", st.path );
	}
	else
	{
		ImGui::TextDisabled( "Idle. Click Start Recording Audio or run 's_recordAudio' in console." );
	}

	ImGui::Spacing();
	ImGui::TextDisabled( "Console: s_recordAudio [start [tag] [raw] | stop | status]" );
}

// 3D viewport wireframe display for speakers while Sound Editor is open (zero FindSound calls -> R-DLE-1 safe)
void SoundEditor::DrawWorldDebug() const
{
	if( !sessionOpen || !showWorldDebug || gameRenderWorld == NULL )
	{
		return;
	}
	idVec3 eye = vec3_origin;
	idMat3 viewAxis = mat3_identity;
	if( gameEdit->PlayerIsValid() )
	{
		gameEdit->PlayerGetEyePosition( eye );
		gameEdit->PlayerGetAxis( viewAxis );
	}

	auto DrawSelectedSpeaker = [&]( const idVec3& baseOrg )
	{
		const idVec3 org = ( gizmoDragging && gizmoOp == 0 ) ? gizmoDragOrigin : baseOrg;
		const idBounds box( org - idVec3( 8.0f, 8.0f, 8.0f ), org + idVec3( 8.0f, 8.0f, 8.0f ) );
		gameRenderWorld->DebugBounds( colorCyan, box, vec3_origin, 0 );
		gameRenderWorld->DrawText( selectedName.c_str(), org + idVec3( 0.0f, 0.0f, 14.0f ), 0.16f, colorCyan, viewAxis, 1, 0 );
		const bool drawSpheres = showRangeSpheres || ( gizmoOp == 1 && !selectedReadOnly );
		if( drawSpheres && speakerReadout )
		{
			const float nearDoom = ( float )speakerResult.nearM * METERS_TO_DOOM;
			const float activeM = ( gizmoDragging && gizmoOp == 1 )
				? gizmoDragPreviewM
				: ( float )( readoutMode != 0 ? speakerResult.reachM : speakerResult.legacyMaxM );
			const float reachDoom = activeM * METERS_TO_DOOM;
			if( nearDoom > 4.0f )
			{
				gameRenderWorld->DebugSphere( colorGreen, idSphere( org, nearDoom ), 0, true );
			}
			if( reachDoom > nearDoom + 4.0f )
			{
				const idVec4 sphereCol = ( gizmoDragging && gizmoOp == 1 ) ? idVec4( 1.0f, 0.88f, 0.25f, 1.0f ) : colorOrange;
				gameRenderWorld->DebugSphere( sphereCol, idSphere( org, reachDoom ), 0, true );
				// Three orthogonal great-circle rings so visual reach/scale reads crisply from any angle
				gameRenderWorld->DebugCircle( sphereCol, org, idVec3( 0.0f, 0.0f, 1.0f ), reachDoom, 48, 0, true );
				gameRenderWorld->DebugCircle( sphereCol, org, idVec3( 1.0f, 0.0f, 0.0f ), reachDoom, 48, 0, true );
				gameRenderWorld->DebugCircle( sphereCol, org, idVec3( 0.0f, 1.0f, 0.0f ), reachDoom, 48, 0, true );
			}
		}
	};

	bool drewSelected = false;
	for( int i = 0; i < speakerListCount; i++ )
	{
		const bool isSel = DleSameHandle( speakerList[ i ], selected );
		idEntity* ent = gameEdit->ResolveSpeaker( speakerList[ i ] );
		if( ent == NULL )
		{
			continue;
		}
		idVec3 org;
		gameEdit->EntityGetOrigin( ent, org );
		const float distSqr = ( org - eye ).LengthSqr();
		if( !isSel && distSqr > 2048.0f * 2048.0f )
		{
			continue;
		}

		if( isSel )
		{
			drewSelected = true;
			DrawSelectedSpeaker( org );
		}
		else
		{
			const idBounds box( org - idVec3( 8.0f, 8.0f, 8.0f ), org + idVec3( 8.0f, 8.0f, 8.0f ) );
			gameRenderWorld->DebugBounds( idVec4( 0.25f, 0.72f, 0.78f, 0.85f ), box, vec3_origin, 0 );
			if( distSqr < 768.0f * 768.0f )
			{
				gameRenderWorld->DrawText( speakerListNames[ i ].c_str(), org + idVec3( 0.0f, 0.0f, 12.0f ), 0.12f, colorLtGrey, viewAxis, 1, 0 );
			}
		}
	}
	if( !drewSelected && DleHasHandle( selected ) )
	{
		idEntity* ent = gameEdit->ResolveSpeaker( selected );
		if( ent != NULL )
		{
			idVec3 org;
			gameEdit->EntityGetOrigin( ent, org );
			DrawSelectedSpeaker( org );
		}
	}
}

} // namespace ImGuiTools

#endif // USE_SOUND_MIXER
