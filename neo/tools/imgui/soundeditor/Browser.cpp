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

#include "../imgui/BFGimgui.h"

#if defined( USE_SOUND_MIXER )

namespace ImGuiTools
{

//puncho - DLE3a (R-DLE-1): the one refilter; a case-insensitive substring test over the cached names, so a
// filter change scans the snapshot once and never resolves a shader or loads a sample
void SoundEditor::ApplyBrowserFilter( const idStr& filter )
{
	browserRows.Clear();
	for( int i = 0; i < browserNames.Num(); i++ )
	{
		if( idStr::FindText( browserNames[ i ].c_str(), filter.c_str(), false ) >= 0 )
		{
			browserRows.Append( i );
		}
	}
	browserFilterApplied = filter;
}

//puncho - DLE3a (R-DLE-1): the snapshot on open and on an explicit refresh; one pass over the mounted
// names without parsing any, sorted once; the chosen name is kept while it is still mounted; the refilter is forced
void SoundEditor::BrowserRefresh()
{
	//puncho - DLE3a (R-DLE-1): the snapshot: canonical names in index order, no wrapper, no parse, no sample
	browserNames.Clear();
	declManager->CopySoundNames( browserNames );
	browserNames.SortWithTemplate( idSort_Str() );

	//puncho - DLE r2 (AXDLEB-19): a name that left the mounted set is no longer selected nor chosen, so Place and
	// Assign can never use a retired shader
	browserSelected = chosenShader.IsEmpty() ? -1 : browserNames.FindIndex( chosenShader );
	if( browserSelected < 0 )
	{
		chosenShader.Clear();
	}

	//puncho - DLE3a (R-DLE-1): force the refilter against the new snapshot now, so the next draw's
	// applied-filter test sees the rows already rebuilt
	ApplyBrowserFilter( browserFilter );
}

//puncho - DLE3a (R-DLE-1): the panel open takes the one snapshot (R-DLE-1: on open or refresh)
void SoundEditor::BrowserOpen()
{
	BrowserRefresh();
}

//puncho - DLE3a (R-DLE-1): the searchable list: the filter box, the row count and the clipped rows;
// browsing never resolves a shader, never loads a sample and never plays anything (no FindSound here)
void SoundEditor::DrawSoundBrowser()
{
	ImGui::SetNextItemWidth( -118.0f );
	ImGui::InputTextWithHint( "##dleBrowserFilter", "Filter shaders...", browserFilter, sizeof( browserFilter ) );
	ImGui::SameLine();
	if( ImGui::Button( "X##clearBrowser" ) )
	{
		browserFilter[ 0 ] = '\0';
	}
	if( ImGui::IsItemHovered() )
	{
		ImGui::SetTooltip( "Clear shader filter" );
	}
	ImGui::SameLine();
	//puncho - DLE3a (R-DLE-1): the explicit retake of the name snapshot (decl metadata only, no world)
	if( ImGui::Button( "Refresh##browser" ) )
	{
		BrowserRefresh();
	}
	if( ImGui::IsItemHovered() )
	{
		ImGui::SetTooltip( "Refresh mounted sound shader list (metadata only)" );
	}

	idStr	text( browserFilter );
	if( text != browserFilterApplied )
	{
		ApplyBrowserFilter( text );
	}

	// Explicit audition controls (only resolves/plays on explicit user click, keeping browsing zero-load)
	const bool hasChosen = !chosenShader.IsEmpty();
	ImGui::BeginDisabled( !hasChosen || closePrompt );
	if( ImGui::Button( "Preview" ) )
	{
		QueueAction( DLE_ACTION_PREVIEW_PLAY, 0, chosenShader.c_str(), NULL );
	}
	if( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
	{
		ImGui::SetTooltip( hasChosen ? "Audition the selected sound shader directly (double-click any row)" : "Select a shader below to preview" );
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	if( ImGui::Button( "Stop Preview" ) )
	{
		QueueAction( DLE_ACTION_PREVIEW_STOP, 0, NULL, NULL );
	}
	ImGui::SameLine();
	ImGui::Checkbox( "Loop placed", &placeLoop );
	if( ImGui::IsItemHovered() )
	{
		ImGui::SetTooltip( "Set s_looping 1 on newly placed speakers" );
	}

	//puncho - DLE3a (R-DLE-1): <rows> of <total> sounds
	ImGui::TextDisabled( "%d of %d shaders | chosen: %s", browserRows.Num(), browserNames.Num(), hasChosen ? chosenShader.c_str() : "(none)" );

	if( ImGui::BeginChild( "dle browser", ImVec2( 0, 220 ), true ) )
	{
		//puncho - DLE3a (R-DLE-1): only the visible rows are submitted; the clipper measures the first one
		ImGuiListClipper	clipper;

		clipper.Begin( browserRows.Num() );
		while( clipper.Step() )
		{
			for( int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++ )
			{
				const int	nameIndex = browserRows[ row ];

				//puncho - DLE3a (R-DLE-1): a click selects the row and names it for the next Place or
				// assignment; the name is never resolved here
				ImGui::PushID( nameIndex );
				if( ImGui::Selectable( browserNames[ nameIndex ].c_str(), nameIndex == browserSelected, ImGuiSelectableFlags_AllowDoubleClick ) )
				{
					browserSelected = nameIndex;
					chosenShader = browserNames[ nameIndex ];
					if( ImGui::IsMouseDoubleClicked( 0 ) && !closePrompt )
					{
						QueueAction( DLE_ACTION_PREVIEW_PLAY, 0, chosenShader.c_str(), NULL );
					}
				}
				ImGui::PopID();
			}
		}
	}
	ImGui::EndChild();
}

} //namespace ImGuiTools

#endif // USE_SOUND_MIXER
