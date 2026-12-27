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
#include "precompiled.h"
#pragma hdrstop

#include "BFGimgui.h"
#include "imgui_internal.h"		// the slider's and the switch's behaviour, NavMoveRequestCancel
#include "ImGui_Hooks.h"
#include "SystemOptionsPanel.h"
#include "SystemOptionsPanel_local.h"

using namespace SystemOptionsInternal;

// SystemOptionsFonts.cpp: Inter regular and semibold, each the base64 text of a whole .ttf file
extern const char* const systemOptionsFontRegular;
extern const char* const systemOptionsFontSemiBold;

/*
===============================================================================

	Look

===============================================================================
*/

// font indices in ImGui's atlas: the default font is 0 ( the tools keep it ), then three sizes of three faces
static const int	FONT_TIERS = 4;
static const float	fontTierSizes[FONT_TIERS] = { 15.0f, 18.0f, 24.0f, 36.0f };	// 900, 1080, 1440 and 2160 lines
static const float	TITLE_FONT_RATIO = 1.5f;
enum panelFont_t
{
	PANEL_FONT_BODY,
	PANEL_FONT_STRONG,
	PANEL_FONT_TITLE,
	PANEL_FONT_FACES
};

static const ImWchar glyphRanges[] =
{
	0x0020, 0x00FF,		// Latin-1
	0x2013, 0x2026,		// dashes, quotes, bullet, ellipsis
	0x2190, 0x2193,		// arrows
	0x21BA, 0x21BB,		// the reset arrow
	0x2212, 0x2212,		// minus
	0x2264, 0x2265,
	0x25B6, 0x25CF,		// triangles, circles
	0x26A0, 0x26A0,		// warning sign
	0x2713, 0x2713,		// check mark
	0
};

static byte* fontRegularData = NULL;
static int fontRegularSize = 0;
static byte* fontSemiBoldData = NULL;
static int fontSemiBoldSize = 0;

/*
========================
DecodeFont
========================
*/
static void DecodeFont( const char* base64, byte*& data, int& size )
{
	if( data != NULL )
	{
		return;	// once: the atlas is built again from the same bytes after every vid_restart
	}
	idBase64 text;
	text = idStr( base64 );
	data = ( byte* )Mem_Alloc( text.DecodeLength(), TAG_IDLIB );
	size = text.Decode( data );
}

namespace SystemOptions
{

/*
========================
SystemOptions::AddFonts

The atlas is the same at every call, so the font image built from the first one stays right after a renderer
restart builds ImGui again ( ImGuiHook::NotifyDisplaySizeChanged keeps that image )
========================
*/
void AddFonts( ImFontAtlas* atlas )
{
	DecodeFont( systemOptionsFontRegular, fontRegularData, fontRegularSize );
	DecodeFont( systemOptionsFontSemiBold, fontSemiBoldData, fontSemiBoldSize );

	atlas->AddFontDefault();	// index 0: the tools' font, as before

	ImFontConfig config;
	config.FontDataOwnedByAtlas = false;
	config.OversampleH = 1;
	config.OversampleV = 1;
	config.PixelSnapH = true;

	for( int tier = 0; tier < FONT_TIERS; tier++ )
	{
		const float size = fontTierSizes[tier];
		atlas->AddFontFromMemoryTTF( fontRegularData, fontRegularSize, size, &config, glyphRanges );
		atlas->AddFontFromMemoryTTF( fontSemiBoldData, fontSemiBoldSize, size, &config, glyphRanges );
		atlas->AddFontFromMemoryTTF( fontSemiBoldData, fontSemiBoldSize, idMath::Rint( size * TITLE_FONT_RATIO ), &config, atlas->GetGlyphRangesDefault() );
	}
}

} // namespace SystemOptions

/*
========================
PanelFont
========================
*/
static ImFont* PanelFont( const int tier, const panelFont_t face, const float scale )
{
	ImFontAtlas* atlas = ImGui::GetIO().Fonts;
	const int index = 1 + tier * PANEL_FONT_FACES + face;
	if( index >= atlas->Fonts.Size )
	{
		return atlas->Fonts[0];
	}
	ImFont* font = atlas->Fonts[index];
	font->Scale = scale;	// only the panel uses these faces, so its scale can live on the font itself, and the popups take it too
	return font;
}

// this frame's size of the panel's faces ( Draw sets them from the screen's height )
static int		panelFontTier = 0;
static float	panelFontScale = 1.0f;

// this frame's opacities: the adjusted section's, and the rest's ( a tenth of it while a section is adjusted in a game )
static float	panelBaseAlpha = 1.0f;
static float	panelRestAlpha = 1.0f;

// colours: a dark slate panel and one amber accent
static const ImVec4 colorPanel( 0.051f, 0.063f, 0.082f, 0.965f );
static const ImVec4 colorHeader( 0.086f, 0.106f, 0.137f, 1.0f );
static const ImVec4 colorHeaderHover( 0.114f, 0.141f, 0.180f, 1.0f );
static const ImVec4 colorHeaderActive( 0.137f, 0.169f, 0.216f, 1.0f );
static const ImVec4 colorFrame( 0.098f, 0.122f, 0.157f, 1.0f );
static const ImVec4 colorFrameHover( 0.133f, 0.161f, 0.204f, 1.0f );
static const ImVec4 colorFrameActive( 0.157f, 0.192f, 0.243f, 1.0f );
static const ImVec4 colorBorder( 0.180f, 0.212f, 0.259f, 1.0f );
static const ImVec4 colorText( 0.910f, 0.925f, 0.945f, 1.0f );
static const ImVec4 colorTextDim( 0.545f, 0.584f, 0.643f, 1.0f );
static const ImVec4 colorAccent( 0.949f, 0.624f, 0.251f, 1.0f );
static const ImVec4 colorAccentDim( 0.949f, 0.624f, 0.251f, 0.55f );
static const ImVec4 colorAccentFaint( 0.949f, 0.624f, 0.251f, 0.16f );
static const ImVec4 colorTrack( 0.200f, 0.235f, 0.290f, 1.0f );
static const ImVec4 colorWarning( 1.0f, 0.780f, 0.400f, 1.0f );

/*
========================
PushTheme
========================
*/
static int PushTheme( const float s )
{
	ImGui::PushStyleVar( ImGuiStyleVar_WindowRounding, 10.0f * s );
	ImGui::PushStyleVar( ImGuiStyleVar_WindowBorderSize, 1.0f );
	ImGui::PushStyleVar( ImGuiStyleVar_WindowPadding, ImVec2( 22.0f * s, 18.0f * s ) );
	ImGui::PushStyleVar( ImGuiStyleVar_FrameRounding, 5.0f * s );
	ImGui::PushStyleVar( ImGuiStyleVar_FramePadding, ImVec2( 9.0f * s, 5.0f * s ) );
	ImGui::PushStyleVar( ImGuiStyleVar_FrameBorderSize, 0.0f );
	ImGui::PushStyleVar( ImGuiStyleVar_ItemSpacing, ImVec2( 10.0f * s, 6.0f * s ) );
	ImGui::PushStyleVar( ImGuiStyleVar_ItemInnerSpacing, ImVec2( 6.0f * s, 4.0f * s ) );
	ImGui::PushStyleVar( ImGuiStyleVar_PopupRounding, 6.0f * s );
	ImGui::PushStyleVar( ImGuiStyleVar_PopupBorderSize, 1.0f );
	ImGui::PushStyleVar( ImGuiStyleVar_ScrollbarSize, 12.0f * s );
	ImGui::PushStyleVar( ImGuiStyleVar_ScrollbarRounding, 6.0f * s );
	ImGui::PushStyleVar( ImGuiStyleVar_GrabRounding, 4.0f * s );
	ImGui::PushStyleVar( ImGuiStyleVar_GrabMinSize, 14.0f * s );
	ImGui::PushStyleVar( ImGuiStyleVar_ChildRounding, 6.0f * s );
	ImGui::PushStyleVar( ImGuiStyleVar_CellPadding, ImVec2( 10.0f * s, 0.0f ) );
	ImGui::PushStyleVar( ImGuiStyleVar_DisabledAlpha, 0.38f );
	const int numVars = 17;

	ImGui::PushStyleColor( ImGuiCol_WindowBg, colorPanel );
	ImGui::PushStyleColor( ImGuiCol_ChildBg, ImVec4( 0, 0, 0, 0 ) );
	ImGui::PushStyleColor( ImGuiCol_PopupBg, ImVec4( 0.067f, 0.082f, 0.106f, 0.985f ) );
	ImGui::PushStyleColor( ImGuiCol_Border, colorBorder );
	ImGui::PushStyleColor( ImGuiCol_Text, colorText );
	ImGui::PushStyleColor( ImGuiCol_TextDisabled, colorTextDim );
	ImGui::PushStyleColor( ImGuiCol_FrameBg, colorFrame );
	ImGui::PushStyleColor( ImGuiCol_FrameBgHovered, colorFrameHover );
	ImGui::PushStyleColor( ImGuiCol_FrameBgActive, colorFrameActive );
	ImGui::PushStyleColor( ImGuiCol_Header, colorHeader );
	ImGui::PushStyleColor( ImGuiCol_HeaderHovered, colorHeaderHover );
	ImGui::PushStyleColor( ImGuiCol_HeaderActive, colorHeaderActive );
	ImGui::PushStyleColor( ImGuiCol_Button, colorFrame );
	ImGui::PushStyleColor( ImGuiCol_ButtonHovered, colorFrameHover );
	ImGui::PushStyleColor( ImGuiCol_ButtonActive, colorFrameActive );
	ImGui::PushStyleColor( ImGuiCol_CheckMark, colorAccent );
	ImGui::PushStyleColor( ImGuiCol_SliderGrab, colorAccent );
	ImGui::PushStyleColor( ImGuiCol_SliderGrabActive, colorAccent );
	ImGui::PushStyleColor( ImGuiCol_ScrollbarBg, ImVec4( 0, 0, 0, 0 ) );
	ImGui::PushStyleColor( ImGuiCol_ScrollbarGrab, colorTrack );
	ImGui::PushStyleColor( ImGuiCol_ScrollbarGrabHovered, colorFrameActive );
	ImGui::PushStyleColor( ImGuiCol_ScrollbarGrabActive, colorAccentDim );
	ImGui::PushStyleColor( ImGuiCol_Separator, colorBorder );
	ImGui::PushStyleColor( ImGuiCol_NavHighlight, colorAccent );
	ImGui::PushStyleColor( ImGuiCol_TextSelectedBg, colorAccentDim );
	ImGui::PushStyleColor( ImGuiCol_TableBorderLight, ImVec4( 0, 0, 0, 0 ) );
	ImGui::PushStyleColor( ImGuiCol_ModalWindowDimBg, ImVec4( 0, 0, 0, 0.5f ) );
	const int numColors = 27;

	return numVars * 1000 + numColors;
}

/*
========================
PopTheme
========================
*/
static void PopTheme( const int pushed )
{
	ImGui::PopStyleColor( pushed % 1000 );
	ImGui::PopStyleVar( pushed / 1000 );
}

/*
===============================================================================

	Widgets

===============================================================================
*/

/*
========================
OptionSlider

A thin track, an amber fill up to a round knob. ImGui's own SliderBehavior does the dragging, the logarithmic
scale and the rounding to the format's decimals; the value text is in the box beside it, not on the bar.
========================
*/
static bool OptionSlider( const char* strId, const ImGuiDataType dataType, void* value, const void* minValue, const void* maxValue, const char* format, const ImGuiSliderFlags flags, const float width )
{
	ImGuiWindow* window = ImGui::GetCurrentWindow();
	if( window->SkipItems )
	{
		return false;
	}

	ImGuiContext& g = *GImGui;
	const ImGuiStyle& style = g.Style;
	const ImGuiID id = window->GetID( strId );
	const ImVec2 pos = window->DC.CursorPos;
	const ImRect frameBB( pos, ImVec2( pos.x + width, pos.y + ImGui::GetFrameHeight() ) );

	ImGui::ItemSize( frameBB, style.FramePadding.y );
	if( !ImGui::ItemAdd( frameBB, id, &frameBB, 0 ) )
	{
		return false;
	}

	const bool hovered = ImGui::ItemHoverable( frameBB, id, g.LastItemData.InFlags );
	const bool clicked = hovered && ImGui::IsMouseClicked( 0, id );
	if( clicked || ( g.NavActivateId == id && ( g.NavActivateFlags & ImGuiActivateFlags_PreferInput ) == 0 ) )
	{
		if( clicked )
		{
			ImGui::SetKeyOwner( ImGuiKey_MouseLeft, id );
		}
		ImGui::SetActiveID( id, window );
		ImGui::SetFocusID( id, window );
		ImGui::FocusWindow( window );
		g.ActiveIdUsingNavDirMask |= ( 1 << ImGuiDir_Left ) | ( 1 << ImGuiDir_Right );
	}

	ImRect grabBB;
	const bool changed = ImGui::SliderBehavior( frameBB, id, dataType, value, minValue, maxValue, format, flags | ImGuiSliderFlags_NoInput, &grabBB );
	if( changed )
	{
		ImGui::MarkItemEdited( id );
	}

	// the track and the fill span what the knob's centre spans
	ImDrawList* draw = window->DrawList;
	const float s = ImGui::GetFontSize() / 17.0f;
	const float trackHalf = 2.5f * s;
	const float midY = ( frameBB.Min.y + frameBB.Max.y ) * 0.5f;
	const float knobX = ( grabBB.Min.x + grabBB.Max.x ) * 0.5f;
	const float left = frameBB.Min.x + style.GrabMinSize * 0.5f + 2.0f;
	const float right = frameBB.Max.x - style.GrabMinSize * 0.5f - 2.0f;
	const bool active = g.ActiveId == id;
	const bool disabled = ( g.CurrentItemFlags & ImGuiItemFlags_Disabled ) != 0;

	ImGui::RenderNavHighlight( frameBB, id );
	if( hovered || active )
	{
		draw->AddRectFilled( frameBB.Min, frameBB.Max, ImGui::GetColorU32( colorAccentFaint ), style.FrameRounding );
	}
	draw->AddRectFilled( ImVec2( left, midY - trackHalf ), ImVec2( right, midY + trackHalf ), ImGui::GetColorU32( colorTrack ), trackHalf );
	if( grabBB.Max.x > grabBB.Min.x )
	{
		draw->AddRectFilled( ImVec2( left, midY - trackHalf ), ImVec2( knobX, midY + trackHalf ), ImGui::GetColorU32( disabled ? colorTextDim : colorAccent ), trackHalf );
		const float knobRadius = ( active ? 8.0f : 7.0f ) * s;
		draw->AddCircleFilled( ImVec2( knobX, midY ), knobRadius + 1.5f * s, ImGui::GetColorU32( ImVec4( 0, 0, 0, 0.45f ) ), 20 );
		draw->AddCircleFilled( ImVec2( knobX, midY ), knobRadius, ImGui::GetColorU32( disabled ? colorTextDim : ( active || hovered ? ImVec4( 1, 0.8f, 0.55f, 1 ) : colorAccent ) ), 20 );
	}
	return changed;
}

/*
========================
OptionSwitch

An on-off switch: a pill with a knob that sits right when on. Accept or a click flips it.
========================
*/
static bool OptionSwitch( const char* strId, bool* on )
{
	ImGuiWindow* window = ImGui::GetCurrentWindow();
	if( window->SkipItems )
	{
		return false;
	}

	const float height = ImGui::GetFrameHeight();
	const float pillHeight = height * 0.72f;
	const float pillWidth = pillHeight * 1.9f;
	const ImVec2 pos = window->DC.CursorPos;

	const bool pressed = ImGui::InvisibleButton( strId, ImVec2( pillWidth + 4.0f, height ) );
	if( pressed )
	{
		*on = !*on;
		ImGui::MarkItemEdited( ImGui::GetItemID() );
	}
	const bool hovered = ImGui::IsItemHovered();
	const bool disabled = ( GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled ) != 0;

	ImDrawList* draw = window->DrawList;
	const ImVec2 pillMin( pos.x + 2.0f, pos.y + ( height - pillHeight ) * 0.5f );
	const ImVec2 pillMax( pillMin.x + pillWidth, pillMin.y + pillHeight );
	const float radius = pillHeight * 0.5f;
	ImVec4 trackColor = *on ? colorAccent : colorTrack;
	if( hovered && !*on && !disabled )
	{
		trackColor = colorFrameActive;
	}
	draw->AddRectFilled( pillMin, pillMax, ImGui::GetColorU32( trackColor ), radius );
	const float knobX = *on ? pillMax.x - radius : pillMin.x + radius;
	draw->AddCircleFilled( ImVec2( knobX, pillMin.y + radius ), radius - 2.5f, ImGui::GetColorU32( *on ? ImVec4( 0.08f, 0.06f, 0.04f, 1 ) : colorText ), 20 );
	return pressed;
}

/*
========================
ResetButton

The round arrow that sets a row back to its default; a gap of the same width where the row is at its default,
so the columns stay straight
========================
*/
static bool ResetButton( const bool show, const char* tip )
{
	const float side = ImGui::GetFrameHeight();
	if( !show )
	{
		ImGui::Dummy( ImVec2( side, side ) );
		return false;
	}
	ImGui::PushStyleColor( ImGuiCol_Button, ImVec4( 0, 0, 0, 0 ) );
	ImGui::PushStyleColor( ImGuiCol_Text, colorAccent );
	ImGui::PushStyleVar( ImGuiStyleVar_FramePadding, ImVec2( 0, 0 ) );
	const bool pressed = ImGui::Button( "\xE2\x86\xBA##reset", ImVec2( side, side ) );	// U+21BA
	ImGui::PopStyleVar();
	ImGui::PopStyleColor( 2 );
	if( ImGui::IsItemHovered( ImGuiHoveredFlags_DelayShort ) )
	{
		ImGui::SetTooltip( "%s", tip );
	}
	return pressed;
}

/*
========================
TakeHorizontalKeys

A focused value control takes Left and Right: they adjust it, as in the shell's lists, and do not move the focus
========================
*/
static int TakeHorizontalKeys()
{
	if( !ImGui::IsItemFocused() || ImGui::IsItemActive() || ImGui::GetIO().WantTextInput )
	{
		return 0;
	}
	int direction = 0;
	if( ImGui::IsKeyPressed( ImGuiKey_LeftArrow, true ) )
	{
		direction = -1;
	}
	else if( ImGui::IsKeyPressed( ImGuiKey_RightArrow, true ) )
	{
		direction = 1;
	}
	if( direction != 0 )
	{
		ImGui::NavMoveRequestCancel();
	}
	return direction;
}

/*
========================
RowTooltip
========================
*/
static void RowTooltip( const optionRow_t& row, const optionState_t& state, const char* disabledHint )
{
	if( !ImGui::BeginTooltip() )
	{
		return;
	}
	ImGui::PushTextWrapPos( ImGui::GetFontSize() * 26.0f );
	if( row.description[0] != '\0' )
	{
		ImGui::TextUnformatted( row.description );
	}
	if( disabledHint != NULL )
	{
		ImGui::TextColored( colorWarning, "%s", disabledHint );
	}
	if( row.flags & OPTF_RESTART )
	{
		ImGui::TextColored( colorWarning, "Takes effect after a restart of the game." );
	}
	if( row.flags & OPTF_MAP_RELOAD )
	{
		ImGui::TextColored( colorWarning, "Takes effect at the next map load." );
	}
	if( row.special != SPECIAL_DISPLAY_MODE )
	{
		ImGui::PushStyleColor( ImGuiCol_Text, colorTextDim );
		if( state.cvar2 != NULL )
		{
			ImGui::Text( "%s %s, %s %s ( defaults %s, %s )", state.cvar->GetName(), state.cvar->GetString(), state.cvar2->GetName(), state.cvar2->GetString(), state.cvar->GetDefaultString(), state.cvar2->GetDefaultString() );
		}
		else
		{
			ImGui::Text( "%s %s ( default %s )", state.cvar->GetName(), state.cvar->GetString(), state.cvar->GetDefaultString() );
		}
		ImGui::PopStyleColor();
	}
	ImGui::PopTextWrapPos();
	ImGui::EndTooltip();
}

/*
========================
ChoiceLabel
========================
*/
static const char* ChoiceLabel( const optionRow_t& row, const int value )
{
	for( int i = 0; i < row.numChoices; i++ )
	{
		if( row.choices[i].value == value )
		{
			return row.choices[i].label;
		}
	}
	// ---- TRACK J ( WP-J32 ): a value the row shows but does not offer ----
	for( int i = 0; i < row.numShownChoices; i++ )
	{
		if( row.shownChoices[i].value == value )
		{
			return row.shownChoices[i].label;
		}
	}
	if( row.flags & OPTF_QUARTERS )
	{
		return PanelText( "Custom ( %g )", value * 0.25f );
	}
	// ---- END TRACK J ----
	return PanelText( "Custom ( %d )", value );
}

/*
========================
RowValueText

The value as the section's header shows it
========================
*/
static const char* RowValueText( const optionRow_t& row, const optionState_t& state )
{
	switch( row.kind )
	{
		case OPTION_FLOAT:
			return PanelText( row.format, RowGetFloat( row, state ) );
		case OPTION_INT:
			return PanelText( row.format, state.cvar->GetInteger() );
		case OPTION_TOGGLE:
			return state.cvar->GetBool() ? "On" : "Off";
		case OPTION_CHOICE:
			return ChoiceLabel( row, ChoiceGet( row, state ) );		// TRACK J ( WP-J32 ): ChoiceGet
		default:
			break;
	}
	if( row.special == SPECIAL_DISPLAY_MODE )
	{
		const int current = CurrentDisplayMode();
		return current >= 0 ? panel.displayModes[current].label.c_str() : "Custom";
	}
	if( row.special == SPECIAL_RENDER_API )
	{
		return idStr::Icmp( state.cvar->GetString(), "vulkan" ) == 0 ? "Vulkan" : "DirectX 12";
	}
	return SpecialFormat( row, SpecialGet( row, state ) );
}

/*
========================
ValueBox

The box beside a slider: shows the value, and takes a typed one, which counts when the box is left ( Enter, Tab,
a click elsewhere ); Esc in the box gives the old text back
========================
*/
static bool ValueBox( optionState_t& state, const char* shown, const float width, float& typed )
{
	ImGuiInputTextFlags flags = ImGuiInputTextFlags_CharsScientific | ImGuiInputTextFlags_AutoSelectAll;
	ImGui::SetNextItemWidth( width );
	const ImGuiID id = ImGui::GetID( "##value" );
	if( ImGui::GetActiveID() != id )
	{
		idStr::Copynz( state.editText, shown, sizeof( state.editText ) );
	}
	ImGui::InputText( "##value", state.editText, sizeof( state.editText ), flags );
	if( ImGui::IsItemDeactivatedAfterEdit() )
	{
		const char* text = state.editText;
		while( *text == ' ' )
		{
			text++;
		}
		if( *text == '\0' )
		{
			return false;
		}
		typed = atof( text );
		return true;
	}
	return false;
}

/*
===============================================================================

	Drawing

===============================================================================
*/

/*
========================
RowMatchesFilter
========================
*/
static bool RowMatchesFilter( const optionSection_t& section, const optionRow_t& row )
{
	if( panel.filter[0] == '\0' )
	{
		return true;
	}
	if( idStr::FindText( section.name, panel.filter, false ) >= 0 || idStr::FindText( row.label, panel.filter, false ) >= 0 )
	{
		return true;
	}
	return row.cvarName != NULL && idStr::FindText( row.cvarName, panel.filter, false ) >= 0;
}

/*
========================
SameLineAt

The next item on this line at a screen x: SameLine's own offset counts from the cell's start less the indent the
cell began with, which differs between the two columns
========================
*/
static void SameLineAt( const float screenX )
{
	ImGui::SameLine();
	ImGui::SetCursorScreenPos( ImVec2( screenX, ImGui::GetCursorScreenPos().y ) );
}

/*
========================
DrawRow
========================
*/
static void DrawRow( const int sectionIndex, const int rowIndex )
{
	const optionRow_t& row = rows[rowIndex];
	optionState_t& state = states[rowIndex];
	if( !RowShown( row, state ) )
	{
		return;
	}

	const char* disabledHint;
	const bool enabled = RowEnabled( row, state.cvar, &disabledHint );
	const ImGuiStyle& style = ImGui::GetStyle();
	const float fontSize = ImGui::GetFontSize();
	const float rowWidth = ImGui::GetContentRegionAvail().x;
	const float frameHeight = ImGui::GetFrameHeight();
	const float labelWidth = Max( fontSize * 8.0f, rowWidth * 0.40f );
	const float resetWidth = frameHeight;
	const float controlWidth = Max( fontSize * 4.0f, rowWidth - labelWidth - resetWidth - style.ItemSpacing.x * 2.0f );
	const float boxWidth = fontSize * 4.4f;
	const float rowX = ImGui::GetCursorScreenPos().x;
	const float controlX = rowX + labelWidth;
	const float resetX = controlX + controlWidth + style.ItemSpacing.x;
	const bool isDefault = RowIsDefault( row, state );

	ImGui::PushID( rowIndex );
	if( !enabled )
	{
		ImGui::BeginDisabled();
	}

	// the label, cut with an ellipsis where a narrow screen leaves it too little room ( clipped glyph by glyph: a
	// clip rectangle would start a draw command a row ), with a mark left of it when the row is off its default
	const ImVec2 rowPos = ImGui::GetCursorScreenPos();
	const float labelRight = controlX - style.ItemSpacing.x;
	const ImVec2 labelSize = ImGui::CalcTextSize( row.label );
	ImGui::Dummy( ImVec2( labelRight - rowPos.x, frameHeight ) );
	bool hovered = ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled );
	const ImVec2 textPos( rowPos.x, rowPos.y + style.FramePadding.y );
	ImGui::RenderTextEllipsis( ImGui::GetWindowDrawList(), textPos, ImVec2( labelRight, textPos.y + labelSize.y ), labelRight, labelRight, row.label, NULL, &labelSize );
	if( !isDefault )
	{
		ImGui::GetWindowDrawList()->AddCircleFilled( ImVec2( rowPos.x - fontSize * 0.6f, textPos.y + fontSize * 0.58f ), fontSize * 0.15f, ImGui::GetColorU32( colorAccent ), 12 );
	}
	SameLineAt( controlX );

	bool changed = false;
	bool interacted = false;	// a control was taken hold of: a press on a bar, a box, a switch, a list opened
	bool rowFocused = false;
	int direction = 0;
	const bool isSlider = row.kind == OPTION_FLOAT || row.kind == OPTION_INT ||
						  ( row.kind == OPTION_SPECIAL && row.special != SPECIAL_DISPLAY_MODE && row.special != SPECIAL_RENDER_API );

	if( isSlider )
	{
		const float sliderWidth = Max( fontSize * 2.0f, controlWidth - boxWidth - style.ItemSpacing.x );
		const ImGuiSliderFlags flags = ( row.flags & OPTF_LOG ) ? ImGuiSliderFlags_Logarithmic : 0;
		if( row.kind == OPTION_INT )
		{
			int value = state.cvar->GetInteger();
			int minValue = idMath::Ftoi( row.minValue );
			int maxValue = idMath::Ftoi( row.maxValue );
			if( OptionSlider( "##slider", ImGuiDataType_S32, &value, &minValue, &maxValue, row.format, flags, sliderWidth ) )
			{
				RowSetInteger( row, state, value );
				changed = true;
			}
		}
		else if( row.kind == OPTION_FLOAT )
		{
			float value = RowGetFloat( row, state );
			if( OptionSlider( "##slider", ImGuiDataType_Float, &value, &row.minValue, &row.maxValue, row.format, flags, sliderWidth ) )
			{
				RowSetFloat( row, state, value );
				changed = true;
			}
		}
		else
		{
			float value = SpecialGet( row, state );
			if( OptionSlider( "##slider", ImGuiDataType_Float, &value, &row.minValue, &row.maxValue, "%.0f", 0, sliderWidth ) )
			{
				SpecialSet( row, state, value );
				changed = true;
			}
		}
		hovered |= ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled );
		interacted |= ImGui::IsItemActivated();
		rowFocused = ImGui::IsItemFocused();
		direction = TakeHorizontalKeys();
		const bool typeRequest = rowFocused && !ImGui::IsItemActive() && ( ImGui::IsKeyPressed( ImGuiKey_Enter, false ) || ImGui::IsKeyPressed( ImGuiKey_KeypadEnter, false ) );

		// the box: the value as text, and a typed value, which may leave the bar's range ( the cvar keeps to its
		// own bounds )
		SameLineAt( controlX + sliderWidth + style.ItemSpacing.x );
		const char* shown;
		if( row.kind == OPTION_INT )
		{
			shown = PanelText( "%d", state.cvar->GetInteger() );
		}
		else if( row.kind == OPTION_FLOAT )
		{
			shown = PanelText( row.format, RowGetFloat( row, state ) );
		}
		else
		{
			shown = SpecialFormat( row, SpecialGet( row, state ) );
		}
		float typed;
		if( typeRequest )
		{
			ImGui::SetKeyboardFocusHere();		// Enter on the bar: type into its box
		}
		const bool boxChanged = ValueBox( state, shown, boxWidth, typed );
		interacted |= ImGui::IsItemActivated();
		if( boxChanged )
		{
			if( row.kind == OPTION_INT )
			{
				RowSetInteger( row, state, idMath::Ftoi( idMath::Rint( typed ) ) );
			}
			else if( row.kind == OPTION_FLOAT )
			{
				RowSetFloat( row, state, typed );
			}
			else
			{
				SpecialSet( row, state, typed );
			}
			changed = true;
		}
		hovered |= ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled );
		if( ImGui::IsItemFocused() )
		{
			panel.focusedSection = sectionIndex;
			panel.viewFocusSeen |= ( sectionIndex == panel.viewSection );
		}
	}
	else if( row.kind == OPTION_TOGGLE )
	{
		bool on = state.cvar->GetBool();
		if( OptionSwitch( "##switch", &on ) )
		{
			state.cvar->SetBool( on );
			changed = true;
		}
		hovered |= ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled );
		interacted |= ImGui::IsItemActivated();
		rowFocused = ImGui::IsItemFocused();
		direction = TakeHorizontalKeys();
		ImGui::SameLine();
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored( state.cvar->GetBool() ? colorText : colorTextDim, "%s", state.cvar->GetBool() ? "On" : "Off" );
	}
	else if( row.kind == OPTION_CHOICE )
	{
		const int value = ChoiceGet( row, state );		// TRACK J ( WP-J32 ): ChoiceGet, ChoiceSet below
		ImGui::SetNextItemWidth( controlWidth );
		const bool listOpen = ImGui::BeginCombo( "##choice", ChoiceLabel( row, value ), ImGuiComboFlags_HeightLarge );
		// the combo's own button is the last item until its list is drawn
		hovered |= ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled );
		interacted |= listOpen;
		rowFocused = ImGui::IsItemFocused();
		direction = TakeHorizontalKeys();
		if( listOpen )
		{
			for( int i = 0; i < row.numChoices; i++ )
			{
				const bool selected = row.choices[i].value == value;
				// TRACK J ( WP-J17 ): a choice the machine cannot take is shown greyed out, with the reason under the pointer
				const char* unavailable = ( row.choiceUnavailable != NULL ) ? row.choiceUnavailable( row.choices[i].value ) : NULL;
				const bool available = unavailable == NULL;
				ImGui::BeginDisabled( !available );
				if( ImGui::Selectable( row.choices[i].label, selected ) && !selected && available )
				{
					ChoiceSet( row, state, row.choices[i].value );
					changed = true;
				}
				ImGui::EndDisabled();
				if( !available && ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
				{
					ImGui::SetTooltip( "%s", unavailable );
				}
				if( selected )
				{
					ImGui::SetItemDefaultFocus();
				}
			}
			ImGui::EndCombo();
		}
	}
	else
	{
		// the display mode and the render API: dropdowns that apply on Accept only, since a step through the display
		// modes would restart the renderer at every press
		ImGui::SetNextItemWidth( controlWidth );
		const bool listOpen = ImGui::BeginCombo( "##choice", RowValueText( row, state ), ImGuiComboFlags_HeightLarge );
		hovered |= ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled );
		rowFocused = ImGui::IsItemFocused();
		TakeHorizontalKeys();
		if( listOpen )
		{
			if( row.special == SPECIAL_DISPLAY_MODE )
			{
				const int current = CurrentDisplayMode();
				for( int i = 0; i < panel.displayModes.Num(); i++ )
				{
					if( ImGui::Selectable( panel.displayModes[i].label.c_str(), i == current ) && i != current )
					{
						ApplyDisplayMode( i );
					}
					if( i == current )
					{
						ImGui::SetItemDefaultFocus();
					}
				}
			}
			else
			{
				static const char* apis[2][2] = { { "vulkan", "Vulkan" }, { "dx12", "DirectX 12" } };
				for( int i = 0; i < 2; i++ )
				{
					const bool selected = idStr::Icmp( state.cvar->GetString(), apis[i][0] ) == 0;
					if( ImGui::Selectable( apis[i][1], selected ) && !selected )
					{
						state.cvar->SetString( apis[i][0] );
						changed = true;
					}
					if( selected )
					{
						ImGui::SetItemDefaultFocus();
					}
				}
			}
			ImGui::EndCombo();
		}
	}

	if( direction != 0 )
	{
		changed |= RowStep( row, state, direction );
	}
	if( rowFocused )
	{
		panel.focusedSection = sectionIndex;
		panel.viewFocusSeen |= ( sectionIndex == panel.viewSection );
		if( panel.resetFocused )
		{
			panel.resetFocused = false;
			RowSetDefault( row, state );
			changed = false;	// a default needs no line in the config
		}
	}

	// the default as the row shows its values
	const char* defaultText = NULL;
	const float defaultValue = atof( state.cvar->GetDefaultString() );
	switch( row.kind )
	{
		case OPTION_FLOAT:
			defaultText = PanelText( row.format, ( row.flags & OPTF_INVERT ) ? 1.0f - defaultValue : defaultValue );
			break;
		case OPTION_INT:
			defaultText = PanelText( row.format, idMath::Ftoi( defaultValue ) );
			break;
		case OPTION_TOGGLE:
			defaultText = ( defaultValue != 0.0f ) ? "On" : "Off";
			break;
		case OPTION_CHOICE:
			defaultText = ChoiceLabel( row, ( row.flags & OPTF_QUARTERS ) ? QuartersOf( defaultValue ) : idMath::Ftoi( defaultValue ) );		// TRACK J ( WP-J32 )
			break;
		case OPTION_SPECIAL:
			if( row.special == SPECIAL_RENDER_API )
			{
				defaultText = idStr::Icmp( state.cvar->GetDefaultString(), "vulkan" ) == 0 ? "Vulkan" : "DirectX 12";
			}
			else if( row.special == SPECIAL_BRIGHTNESS )
			{
				defaultText = SpecialFormat( row, idMath::ClampFloat( 0.0f, 100.0f, defaultValue * 50.0f ) );
			}
			break;
		default:
			break;
	}

	SameLineAt( resetX );
	ImGui::PushItemFlag( ImGuiItemFlags_NoNav, true );		// the keyboard resets with Delete, the pad with X
	if( ResetButton( !isDefault && ( row.flags & OPTF_NO_REVERT ) == 0, defaultText != NULL ? va( "Back to the default: %s", defaultText ) : "Back to the default" ) )
	{
		RowSetDefault( row, state );
		changed = false;
	}
	ImGui::PopItemFlag();

	if( changed )
	{
		RowNoteSet( row, state );
		RowChanged();
	}

	// in a game, the first touch of a setting fades the rest of the panel, so that its effect shows on the game
	if( ( changed || interacted ) && game != NULL && game->IsInGame() && row.special != SPECIAL_DISPLAY_MODE && ( row.flags & ( OPTF_RESTART | OPTF_NO_VIEW ) ) == 0 )
	{
		panel.viewSection = sectionIndex;
		panel.viewSectionDrawn = true;		// it is being drawn, and has the focus: the end of the frame must not take
		panel.viewFocusSeen = true;			// the view back
	}

	if( !enabled )
	{
		ImGui::EndDisabled();
	}
	if( hovered && !ImGui::IsPopupOpen( "", ImGuiPopupFlags_AnyPopupId ) )
	{
		RowTooltip( row, state, disabledHint );
	}
	ImGui::PopID();
}

/*
========================
SectionSummary
========================
*/
static const char* SectionSummary( const optionSection_t& section )
{
	static char summary[256];
	summary[0] = '\0';
	for( int i = section.firstRow; i < section.firstRow + section.numRows; i++ )
	{
		const optionRow_t& row = rows[i];
		const optionState_t& state = states[i];
		if( !( row.flags & OPTF_SUMMARY ) || state.cvar == NULL || ( row.cvarName2 != NULL && state.cvar2 == NULL ) )
		{
			continue;
		}
		// ---- TRACK J ( WP-J32 ): a value that does not act now is left out ( the factor under TAA, Off or a retro mode ) ----
		const char* parentHint;
		if( ( row.flags & OPTF_SUMMARY_LIVE ) && !RowParentsHold( row, &parentHint ) )
		{
			continue;
		}
		// ---- END TRACK J ----
		if( summary[0] != '\0' )
		{
			idStr::Append( summary, sizeof( summary ), "  \xC2\xB7  " );		// U+00B7
		}
		if( row.summaryLabel != NULL && row.summaryLabel[0] != '\0' )
		{
			idStr::Append( summary, sizeof( summary ), va( "%s ", row.summaryLabel ) );
		}
		idStr::Append( summary, sizeof( summary ), RowValueText( row, state ) );
	}
	return summary;
}

/*
========================
DrawSection
========================
*/
static void DrawSection( const int sectionIndex )
{
	const optionSection_t& section = sections[sectionIndex];

	int matching = 0;
	int notDefault = 0;
	for( int i = section.firstRow; i < section.firstRow + section.numRows; i++ )
	{
		if( states[i].cvar == NULL )
		{
			continue;
		}
		if( RowShown( rows[i], states[i] ) && RowMatchesFilter( section, rows[i] ) )
		{
			matching++;
		}
		if( !RowIsDefault( rows[i], states[i] ) )
		{
			notDefault++;
		}
	}
	panel.sectionDrawn[sectionIndex] = matching > 0;
	if( matching == 0 )
	{
		return;
	}

	ImGui::PushID( sectionIndex );
	const float s = ImGui::GetFontSize() / 17.0f;
	const bool filtering = panel.filter[0] != '\0';
	const bool viewing = ( panel.viewSection == sectionIndex );

	// while a section is adjusted in a game, the rest of the panel fades to a tenth so that the game shows; this
	// section stays whole, on a dark plate as tall as it was last frame
	ImGui::PushStyleVar( ImGuiStyleVar_Alpha, viewing ? panelBaseAlpha : panelRestAlpha );
	const ImVec2 sectionTop = ImGui::GetCursorScreenPos();
	if( viewing )
	{
		panel.viewSectionDrawn = true;
		const float width = ImGui::GetContentRegionAvail().x;
		const ImVec4 plate( colorPanel.x, colorPanel.y, colorPanel.z, 0.88f * panel.viewFade );
		ImGui::GetWindowDrawList()->AddRectFilled( ImVec2( sectionTop.x - 4.0f * s, sectionTop.y - 4.0f * s ), ImVec2( sectionTop.x + width + 4.0f * s, sectionTop.y + panel.viewPlateHeight + 4.0f * s ), ImGui::GetColorU32( plate ), 8.0f * s );
	}

	// the header: the name in the strong face, the section's main values right-aligned beside it. One section is
	// open at a time ( a search opens every section that has a match )
	const bool wasOpen = filtering || panel.openSection == sectionIndex;
	ImGui::SetNextItemOpen( wasOpen, ImGuiCond_Always );
	if( panel.focusRequest == sectionIndex )
	{
		ImGui::SetKeyboardFocusHere();
		ImGui::SetScrollHereY( 0.0f );
		panel.focusRequest = -1;
	}
	ImGui::PushStyleVar( ImGuiStyleVar_FramePadding, ImVec2( 12.0f * s, 9.0f * s ) );
	ImGui::PushFont( PanelFont( panelFontTier, PANEL_FONT_STRONG, panelFontScale ) );
	const bool open = ImGui::CollapsingHeader( section.name, ImGuiTreeNodeFlags_SpanAvailWidth );
	ImGui::PopFont();
	ImGui::PopStyleVar();
	if( !filtering && open != wasOpen )
	{
		if( open )
		{
			panel.openSection = sectionIndex;		// the one open before closes next frame
			panel.scrollToSection = sectionIndex;
			panel.scrollFrame = ImGui::GetFrameCount() + 1;
		}
		else
		{
			panel.openSection = -1;
		}
		panel.viewSection = -1;			// a section closed or another opened: the whole panel again
	}
	if( ImGui::IsItemFocused() )
	{
		panel.focusedSection = sectionIndex;
		panel.viewFocusSeen |= viewing;
	}

	const ImVec2 headerMin = ImGui::GetItemRectMin();
	const ImVec2 headerMax = ImGui::GetItemRectMax();
	ImDrawList* draw = ImGui::GetWindowDrawList();
	const char* summary = SectionSummary( section );
	const float summaryRight = headerMax.x - 12.0f * s;
	const ImVec2 summarySize = ImGui::CalcTextSize( summary );
	const float nameRight = headerMin.x + ImGui::GetFontSize() * 2.2f + ImGui::CalcTextSize( section.name ).x * 1.05f;
	float textX = summaryRight - summarySize.x;
	if( textX > nameRight )
	{
		draw->AddText( ImVec2( textX, ( headerMin.y + headerMax.y - summarySize.y ) * 0.5f ), ImGui::GetColorU32( colorTextDim ), summary );
	}
	else
	{
		textX = summaryRight;
	}
	if( notDefault > 0 )
	{
		// an amber bar down the header's left edge: this system has settings off their defaults
		draw->AddRectFilled( ImVec2( headerMin.x, headerMin.y + 3.0f * s ), ImVec2( headerMin.x + 3.0f * s, headerMax.y - 3.0f * s ), ImGui::GetColorU32( colorAccent ), 1.5f * s );
	}

	if( open )
	{
		ImGui::Dummy( ImVec2( 0, 2.0f * s ) );
		ImGui::Indent( 14.0f * s );
		for( int i = section.firstRow; i < section.firstRow + section.numRows; i++ )
		{
			if( RowMatchesFilter( section, rows[i] ) )
			{
				DrawRow( sectionIndex, i );
			}
		}
		if( viewing )
		{
			ImGui::PushStyleColor( ImGuiCol_Text, colorTextDim );
			ImGui::TextUnformatted( panel.padInUse ? "B: the whole panel again" : "Esc: the whole panel again" );
			ImGui::PopStyleColor();
		}
		if( notDefault > 0 && !filtering )
		{
			ImGui::PushItemFlag( ImGuiItemFlags_NoNav, true );
			ImGui::PushStyleColor( ImGuiCol_Button, ImVec4( 0, 0, 0, 0 ) );
			ImGui::PushStyleColor( ImGuiCol_Text, colorTextDim );
			if( ImGui::SmallButton( va( "\xE2\x86\xBA  Reset %s to defaults", section.name ) ) )
			{
				panel.defaultsRequested = true;
				panel.defaultsSection = sectionIndex;
			}
			ImGui::PopStyleColor( 2 );
			ImGui::PopItemFlag();
		}
		ImGui::Unindent( 14.0f * s );
		ImGui::Dummy( ImVec2( 0, 6.0f * s ) );
	}
	else
	{
		ImGui::Dummy( ImVec2( 0, 1.0f * s ) );
	}

	const float sectionBottom = ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y;
	if( viewing )
	{
		panel.viewPlateHeight = sectionBottom - sectionTop.y;
	}
	if( open && panel.scrollToSection == sectionIndex && ImGui::GetFrameCount() > panel.scrollFrame )
	{
		// a section just opened scrolls into view, its header first where all of it does not fit
		ImGui::ScrollToRect( ImGui::GetCurrentWindow(), ImRect( headerMin, ImVec2( headerMax.x, sectionBottom ) ), ImGuiScrollFlags_KeepVisibleEdgeY );
		panel.scrollToSection = -1;
	}
	ImGui::PopStyleVar();
	ImGui::PopID();
}

/*
========================
AnyRowChanged
========================
*/
static bool AnyRowChanged( const int flags )
{
	for( int i = 0; i < rows.Num(); i++ )
	{
		if( ( rows[i].flags & OPTF_NO_REVERT ) == 0 && ( flags == 0 || ( rows[i].flags & flags ) != 0 ) && RowIsChanged( states[i] ) )
		{
			return true;
		}
	}
	return false;
}

/*
========================
RestartNotice

The labels of the changed rows that wait for a restart or a map load, or NULL;
anyRestart says whether one of them waits for a restart ( MS review fix: the
first map-load row, "Sharper Texture Mips", was announced as a restart )
========================
*/
static const char* RestartNotice( bool& anyRestart )
{
	static char notice[256];
	notice[0] = '\0';
	anyRestart = false;
	for( int i = 0; i < rows.Num(); i++ )
	{
		if( ( rows[i].flags & ( OPTF_RESTART | OPTF_MAP_RELOAD ) ) == 0 || !RowIsChanged( states[i] ) )
		{
			continue;
		}
		if( rows[i].flags & OPTF_RESTART )
		{
			anyRestart = true;
		}
		if( notice[0] != '\0' )
		{
			idStr::Append( notice, sizeof( notice ), ", " );
		}
		idStr::Append( notice, sizeof( notice ), rows[i].label );
	}
	return notice[0] != '\0' ? notice : NULL;
}

/*
========================
DrawHeader
========================
*/
static void DrawHeader( const float s )
{
	const ImGuiStyle& style = ImGui::GetStyle();
	const float width = ImGui::GetContentRegionAvail().x;
	const ImVec2 start = ImGui::GetCursorPos();

	ImGui::PushFont( PanelFont( panelFontTier, PANEL_FONT_TITLE, panelFontScale ) );
	ImGui::TextUnformatted( "SYSTEM OPTIONS" );
	const ImVec2 titleMin = ImGui::GetItemRectMin();
	const ImVec2 titleMax = ImGui::GetItemRectMax();
	const float titleHeight = titleMax.y - titleMin.y;
	ImGui::PopFont();
	ImGui::GetWindowDrawList()->AddRectFilled( ImVec2( titleMin.x, titleMax.y + 2.0f * s ), ImVec2( titleMin.x + 46.0f * s, titleMax.y + 5.0f * s ), ImGui::GetColorU32( colorAccent ), 1.5f * s );

	// the search box, right, on the title's line
	const float searchWidth = Min( width * 0.32f, ImGui::GetFontSize() * 20.0f );
	ImGui::SetCursorPos( ImVec2( start.x + width - searchWidth, start.y + ( titleHeight - ImGui::GetFrameHeight() ) * 0.5f ) );
	ImGui::SetNextItemWidth( searchWidth );
	ImGui::InputTextWithHint( "##filter", "Search settings\xE2\x80\xA6", panel.filter, sizeof( panel.filter ) );	// U+2026
	if( ImGui::IsItemHovered( ImGuiHoveredFlags_DelayNormal ) )
	{
		ImGui::SetTooltip( "Shows the settings whose name, section or cvar holds this text" );
	}

	// the Advanced switch, left of the search box
	const char* advancedLabel = "Advanced";
	const float switchWidth = ImGui::GetFrameHeight() * 0.72f * 1.9f + 4.0f;
	const float advancedWidth = switchWidth + style.ItemInnerSpacing.x + ImGui::CalcTextSize( advancedLabel ).x;
	ImGui::SetCursorPos( ImVec2( start.x + width - searchWidth - 24.0f * s - advancedWidth, start.y + ( titleHeight - ImGui::GetFrameHeight() ) * 0.5f ) );
	bool advanced = ui_systemOptionsAdvanced.GetBool();
	if( OptionSwitch( "##advanced", &advanced ) )
	{
		ui_systemOptionsAdvanced.SetBool( advanced );
	}
	const bool advancedHovered = ImGui::IsItemHovered( ImGuiHoveredFlags_DelayShort );
	ImGui::SameLine( 0.0f, style.ItemInnerSpacing.x );
	ImGui::AlignTextToFramePadding();
	ImGui::TextColored( advanced ? colorText : colorTextDim, "%s", advancedLabel );
	if( advancedHovered || ImGui::IsItemHovered( ImGuiHoveredFlags_DelayShort ) )
	{
		ImGui::SetTooltip( "Shows the finer settings too: TAA's clamp and history, the bloom's threshold softness, shadow cascades, fog grid sizes" );
	}

	ImGui::SetCursorPos( ImVec2( start.x, start.y + titleHeight + 10.0f * s ) );
	ImGui::PushStyleColor( ImGuiCol_Text, colorTextDim );
	ImGui::TextUnformatted( "Display, graphics and sound. Changes show at once and are saved when you close the panel." );
	ImGui::PopStyleColor();
	ImGui::Dummy( ImVec2( 0, 4.0f * s ) );
	ImGui::Separator();
	ImGui::Dummy( ImVec2( 0, style.ItemSpacing.y ) );
}

/*
========================
FooterButton
========================
*/
static float FooterButtonWidth( const char* label )
{
	return ImGui::CalcTextSize( label, NULL, true ).x + ImGui::GetStyle().FramePadding.x * 4.0f;
}

/*
========================
DrawFooter
========================
*/
static void DrawFooter( const float s )
{
	const ImGuiStyle& style = ImGui::GetStyle();
	ImGui::Separator();
	ImGui::Dummy( ImVec2( 0, 2.0f * s ) );

	const char* hints = panel.padInUse ?
						"A  select   \xC2\xB7   \xE2\x86\x90 \xE2\x86\x92  adjust   \xC2\xB7   X  default   \xC2\xB7   Y  hold to preview   \xC2\xB7   LB RB  sections   \xC2\xB7   B  close" :
						"\xE2\x86\x91\xE2\x86\x93  move   \xC2\xB7   \xE2\x86\x90\xE2\x86\x92  adjust   \xC2\xB7   Enter  type a value   \xC2\xB7   Del  default   \xC2\xB7   PgUp PgDn  sections   \xC2\xB7   Esc  close";
	bool noticeRestart = false;
	const char* notice = RestartNotice( noticeRestart );

	const char* labels[4] = { "Hold to Preview", "Defaults", "Revert", "Close" };
	float buttonsWidth = 0.0f;
	for( int i = 0; i < 4; i++ )
	{
		buttonsWidth += FooterButtonWidth( labels[i] ) + style.ItemSpacing.x;
	}
	const float width = ImGui::GetContentRegionAvail().x;
	const float lineY = ImGui::GetCursorPosY();
	const float buttonHeight = ImGui::GetFrameHeight() + 6.0f * s;

	// left: the restart notice, else the keys
	ImGui::SetCursorPosY( lineY + ( buttonHeight - ImGui::GetTextLineHeight() ) * 0.5f );
	ImGui::PushTextWrapPos( ImGui::GetWindowContentRegionMax().x - buttonsWidth - 20.0f * s );
	if( notice != NULL )
	{
		ImGui::TextColored( colorWarning, "\xE2\x9A\xA0  Waits for a %s: %s", noticeRestart ? "restart" : "map load", notice );	// U+26A0
	}
	else
	{
		ImGui::TextColored( colorTextDim, "%s", hints );
	}
	ImGui::PopTextWrapPos();

	ImGui::SetCursorPos( ImVec2( ImGui::GetWindowContentRegionMax().x - buttonsWidth + style.ItemSpacing.x, lineY ) );

	ImGui::Button( labels[0], ImVec2( FooterButtonWidth( labels[0] ), buttonHeight ) );
	panel.previewButtonHeld = ImGui::IsItemActive();
	if( ImGui::IsItemHovered( ImGuiHoveredFlags_DelayShort ) && !panel.previewButtonHeld )
	{
		ImGui::SetTooltip( "Hides the panel while held, to see the picture" );
	}
	ImGui::SameLine();

	if( ImGui::Button( labels[1], ImVec2( FooterButtonWidth( labels[1] ), buttonHeight ) ) )
	{
		panel.defaultsRequested = true;
		panel.defaultsSection = -1;
	}
	if( ImGui::IsItemHovered( ImGuiHoveredFlags_DelayShort ) )
	{
		ImGui::SetTooltip( "Every setting here back to its default ( the display mode stays ); Revert undoes it" );
	}
	ImGui::SameLine();

	const bool anyChanged = AnyRowChanged( 0 );
	ImGui::BeginDisabled( !anyChanged );
	if( ImGui::Button( labels[2], ImVec2( FooterButtonWidth( labels[2] ), buttonHeight ) ) )
	{
		panel.revertRequested = true;
	}
	ImGui::EndDisabled();
	if( ImGui::IsItemHovered( ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled ) )
	{
		ImGui::SetTooltip( "Every setting back to what it was when the panel opened" );
	}
	ImGui::SameLine();

	ImGui::PushStyleColor( ImGuiCol_Button, colorAccent );
	ImGui::PushStyleColor( ImGuiCol_ButtonHovered, ImVec4( 1.0f, 0.72f, 0.38f, 1.0f ) );
	ImGui::PushStyleColor( ImGuiCol_ButtonActive, ImVec4( 0.85f, 0.52f, 0.18f, 1.0f ) );
	ImGui::PushStyleColor( ImGuiCol_Text, ImVec4( 0.08f, 0.06f, 0.04f, 1.0f ) );
	if( ImGui::Button( labels[3], ImVec2( FooterButtonWidth( labels[3] ), buttonHeight ) ) )
	{
		panel.closeRequested = true;
	}
	ImGui::PopStyleColor( 4 );
}

namespace SystemOptions
{

/*
========================
SystemOptions::Draw
========================
*/
void Draw()
{
	if( !panel.isOpen )
	{
		return;
	}

	// the panel lives over the shell: when the shell goes away ( a map starts, the game unpauses ), so does it
	if( game == NULL || !game->Shell_IsActive() )
	{
		Close();
		return;
	}

	ImGuiIO& io = ImGui::GetIO();
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;	// again after a vid_restart, which builds ImGui anew
	if( ImGuiHook::ContextGeneration() != panel.contextGeneration )
	{
		// a renderer restart ( a display mode ) built ImGui anew: the focus goes back to the first section
		panel.contextGeneration = ImGuiHook::ContextGeneration();
		panel.firstFrame = true;
		panel.focusRequest = ( panel.focusedSection >= 0 ) ? panel.focusedSection : 0;
	}
	if( common->Dialog().IsDialogActive() || ( console->Active() && !console->WantsImGuiInput() ) )
	{
		// the console or a dialog takes the keys, their releases too: let ImGui forget them, or one would stay down
		ImGuiHook::ResetInputLatches();
	}

	// the text is 18 pixels at 1080 lines and grows with the screen; the nearest of the three baked sizes, scaled
	const float display = Max( 1.0f, io.DisplaySize.y );
	const float target = idMath::ClampFloat( 12.0f, 54.0f, 18.0f * display / 1080.0f );
	int tier = 0;
	for( int i = 1; i < FONT_TIERS; i++ )
	{
		if( idMath::Fabs( idMath::Log( fontTierSizes[i] / target ) ) < idMath::Fabs( idMath::Log( fontTierSizes[tier] / target ) ) )
		{
			tier = i;
		}
	}
	// a baked size within an eighth of the target is drawn as baked, pixel for pixel; a scaled glyph is soft
	panelFontTier = tier;
	panelFontScale = target / fontTierSizes[tier];
	if( idMath::Fabs( panelFontScale - 1.0f ) < 0.125f )
	{
		panelFontScale = 1.0f;
	}
	panelFontScale = idMath::ClampFloat( 0.75f, 1.4f, panelFontScale );
	const float s = fontTierSizes[tier] * panelFontScale / 17.0f;

	const int pushed = PushTheme( s );
	ImGui::PushFont( PanelFont( panelFontTier, PANEL_FONT_BODY, panelFontScale ) );

	// no pointer until the mouse moves: ImGui would draw it in the corner where it never was
	if( !panel.mouseSeen && !console->WantsImGuiInput() )
	{
		ImGui::SetMouseCursor( ImGuiMouseCursor_None );
	}

	// the view: in a game, a section being adjusted keeps its opacity and the rest fades to a tenth, eased
	if( !game->IsInGame() || ( panel.viewSection >= 0 && panel.filter[0] == '\0' && panel.openSection != panel.viewSection ) )
	{
		panel.viewSection = -1;
	}
	const float fadeTarget = ( panel.viewSection >= 0 ) ? 1.0f : 0.0f;
	const float fadeStep = Max( 0.0f, io.DeltaTime ) / 0.15f;
	panel.viewFade = ( fadeTarget > panel.viewFade ) ? Min( fadeTarget, panel.viewFade + fadeStep ) : Max( fadeTarget, panel.viewFade - fadeStep );
	panel.viewSectionDrawn = false;
	panel.viewFocusSeen = false;

	const bool preview = panel.previewHeld || panel.previewButtonHeld;
	const float restShare = 1.0f - 0.9f * panel.viewFade;
	panelBaseAlpha = preview ? 0.06f : 1.0f;
	panelRestAlpha = panelBaseAlpha * restShare;
	if( !preview )
	{
		ImGui::GetBackgroundDrawList()->AddRectFilled( ImVec2( 0, 0 ), io.DisplaySize, IM_COL32( 0, 0, 0, idMath::Ftoi( 120.0f * restShare ) ) );
	}

	const ImVec2 size( idMath::Rint( io.DisplaySize.x * 0.75f ), idMath::Rint( io.DisplaySize.y * 0.75f ) );
	ImGui::SetNextWindowPos( ImVec2( io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f ), ImGuiCond_Always, ImVec2( 0.5f, 0.5f ) );
	ImGui::SetNextWindowSize( size, ImGuiCond_Always );
	if( ( panel.firstFrame || ( !panel.windowFocused && !ImGui::IsPopupOpen( "", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel ) ) ) && !console->WantsImGuiInput() )
	{
		// a click beside the panel would leave no window focused, and the keys and the pad with nothing to move
		ImGui::SetNextWindowFocus();
	}
	ImGui::PushStyleVar( ImGuiStyleVar_Alpha, panelBaseAlpha );
	ImGui::PushStyleColor( ImGuiCol_WindowBg, ImVec4( colorPanel.x, colorPanel.y, colorPanel.z, colorPanel.w * restShare ) );
	ImGui::PushStyleColor( ImGuiCol_Border, ImVec4( colorBorder.x, colorBorder.y, colorBorder.z, colorBorder.w * restShare ) );

	const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
								   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
	if( ImGui::Begin( "System Options##panel", NULL, flags ) )
	{
		panel.windowFocused = ImGui::IsWindowFocused( ImGuiFocusedFlags_RootAndChildWindows );
		ImGui::PushStyleVar( ImGuiStyleVar_Alpha, panelRestAlpha );
		DrawHeader( s );
		ImGui::PopStyleVar();

		const float footerHeight = ImGui::GetFrameHeight() + 6.0f * s + ImGui::GetStyle().ItemSpacing.y * 3.0f + 4.0f * s;
		if( ImGui::BeginChild( "##body", ImVec2( 0, -footerHeight ), false, ImGuiWindowFlags_NavFlattened ) )
		{
			if( ImGui::BeginTable( "##columns", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings ) )
			{
				for( int column = 0; column < 2; column++ )
				{
					ImGui::TableNextColumn();
					ImGui::Indent( 6.0f * s );	// room for a changed row's mark left of its label
					for( int i = 0; i < sections.Num(); i++ )
					{
						if( sections[i].column == column )
						{
							DrawSection( i );
						}
					}
					ImGui::Unindent( 6.0f * s );
				}
				ImGui::EndTable();
			}
			if( panel.filter[0] != '\0' && ImGui::GetCursorPosY() < ImGui::GetFrameHeight() )
			{
				ImGui::TextColored( colorTextDim, "No setting holds \"%s\".", panel.filter );
			}
		}
		ImGui::EndChild();

		ImGui::PushStyleVar( ImGuiStyleVar_Alpha, panelRestAlpha );
		DrawFooter( s );
		ImGui::PopStyleVar();
	}
	ImGui::End();
	ImGui::PopStyleColor( 2 );
	ImGui::PopStyleVar();

	if( panel.viewSection >= 0 && !panel.viewSectionDrawn )
	{
		panel.viewSection = -1;		// a search hid it
	}
	if( panel.viewSection >= 0 && !panel.viewFocusSeen && !ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen( "", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel ) )
	{
		// the focus went to a faded part ( another section, the search box, the buttons ): the whole panel again, so
		// that what has the focus can be seen
		panel.viewSection = -1;
	}

	if( preview )
	{
		const char* text = "Previewing  \xC2\xB7  release to return";
		const ImVec2 textSize = ImGui::CalcTextSize( text );
		const ImVec2 at( ( io.DisplaySize.x - textSize.x ) * 0.5f, io.DisplaySize.y * 0.875f + size.y * 0.0f );
		ImDrawList* draw = ImGui::GetForegroundDrawList();
		draw->AddRectFilled( ImVec2( at.x - 16.0f * s, at.y - 8.0f * s ), ImVec2( at.x + textSize.x + 16.0f * s, at.y + textSize.y + 8.0f * s ), IM_COL32( 0, 0, 0, 170 ), 14.0f * s );
		draw->AddText( at, ImGui::GetColorU32( colorText ), text );
	}

	ImGui::PopFont();
	PopTheme( pushed );

	panel.firstFrame = false;
	panel.resetFocused = false;		// a reset asked for with no row focused does nothing
	panel.focusRequest = -1;		// one asked for a section with nothing to show does nothing

	if( panel.revertRequested )
	{
		panel.revertRequested = false;
		Revert();
	}
	if( panel.defaultsRequested )
	{
		panel.defaultsRequested = false;
		SetDefaults( panel.defaultsSection );
	}
	if( panel.closeRequested )
	{
		panel.closeRequested = false;
		Close();
	}
}

} // namespace SystemOptions
