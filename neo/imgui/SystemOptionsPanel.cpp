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
#include "../renderer/RenderCommon.h"	// vidMode_t, R_GetModeListForDisplay
#include "../sound/sound.h"				// DB_SILENCE
#include "SystemOptionsPanel_local.h"

using namespace SystemOptionsInternal;

namespace SystemOptionsInternal
{

idList<optionRow_t>		rows;
idList<optionState_t>	states;
idList<optionSection_t>	sections;
systemOptionsPanel_t	panel;

} // namespace SystemOptionsInternal

/*
========================
AddSection
========================
*/
static void AddSection( const char* name, const int column )
{
	assert( sections.Num() < MAX_SECTIONS );
	optionSection_t& section = sections.Alloc();
	section.name = name;
	section.column = column;
	section.firstRow = rows.Num();
	section.numRows = 0;
}

/*
========================
AddRow
========================
*/
static optionRow_t& AddRow( const char* label, const char* cvarName, const optionKind_t kind )
{
	assert( sections.Num() > 0 );
	optionRow_t& row = rows.Alloc();
	memset( &row, 0, sizeof( row ) );
	row.label = label;
	row.cvarName = cvarName;
	row.kind = kind;
	row.format = "%.2f";
	row.description = "";
	sections[sections.Num() - 1].numRows++;
	return row;
}

static optionRow_t& Slider( const char* label, const char* cvarName, const float minValue, const float maxValue, const float step, const char* format )
{
	optionRow_t& row = AddRow( label, cvarName, OPTION_FLOAT );
	row.minValue = minValue;
	row.maxValue = maxValue;
	row.step = step;
	row.format = format;
	return row;
}

static optionRow_t& SliderInt( const char* label, const char* cvarName, const int minValue, const int maxValue, const int step, const char* format )
{
	optionRow_t& row = AddRow( label, cvarName, OPTION_INT );
	row.minValue = ( float )minValue;
	row.maxValue = ( float )maxValue;
	row.step = ( float )step;
	row.format = format;
	return row;
}

static optionRow_t& Toggle( const char* label, const char* cvarName )
{
	return AddRow( label, cvarName, OPTION_TOGGLE );
}

template< int N >
static optionRow_t& Choice( const char* label, const char* cvarName, const optionChoice_t ( &choices )[N] )
{
	optionRow_t& row = AddRow( label, cvarName, OPTION_CHOICE );
	row.choices = choices;
	row.numChoices = N;
	return row;
}

static optionRow_t& Special( const char* label, const char* cvarName, const char* cvarName2, const specialOption_t special, const float minValue, const float maxValue, const float step )
{
	optionRow_t& row = AddRow( label, cvarName, OPTION_SPECIAL );
	row.cvarName2 = cvarName2;
	row.special = special;
	row.minValue = minValue;
	row.maxValue = maxValue;
	row.step = step;
	row.format = "%.0f";
	return row;
}

#include "SystemOptionsTable.inl"

/*
===============================================================================

	Values

===============================================================================
*/

/*
========================
RowLocked

A cvar that is not archived is a cheat to the cvar system, which refuses it in multiplayer ( idInternalCVar::Set )
========================
*/
static bool RowLocked( const idCVar* cvar )
{
	return cvar != NULL && ( cvar->GetFlags() & CVAR_CHEAT ) != 0 && common->IsMultiplayer() && !cvarSystem->GetCVarBool( "net_allowCheats" );
}

namespace SystemOptionsInternal
{

/*
========================
RowEnabled
========================
*/
// ---- TRACK J ( WP-J32 ): the parents' test on its own, for the header's summary too ( OPTF_SUMMARY_LIVE ) ----
bool RowParentsHold( const optionRow_t& row, const char** hint )
{
	*hint = NULL;
	for( int i = 0; i < MAX_PARENTS && row.parentCvar[i] != NULL; i++ )
	{
		const int value = cvarSystem->GetCVarInteger( row.parentCvar[i] );
		if( value < -1 || value > 29 || ( row.parentMask[i] & V( value ) ) == 0 )
		{
			*hint = row.parentHint[i];
			return false;
		}
	}
	return true;
}
// ---- END TRACK J ----

bool RowEnabled( const optionRow_t& row, const idCVar* cvar, const char** hint )
{
	if( !RowParentsHold( row, hint ) )		// TRACK J ( WP-J32 ): the loop that stood here, moved
	{
		return false;
	}
	if( RowLocked( cvar ) )
	{
		*hint = "Locked in multiplayer.";
		return false;
	}
	return true;
}

/*
========================
RowShown

The Advanced switch's rows hide while it is off
========================
*/
idCVar ui_systemOptionsAdvanced( "ui_systemOptionsAdvanced", "1", CVAR_GUI | CVAR_BOOL | CVAR_ARCHIVE, "the System Options panel shows its advanced settings too" );

bool RowShown( const optionRow_t& row, const optionState_t& state )
{
	if( state.cvar == NULL || ( row.cvarName2 != NULL && state.cvar2 == NULL ) )
	{
		return false;
	}
	return ( row.flags & OPTF_ADVANCED ) == 0 || ui_systemOptionsAdvanced.GetBool();
}

/*
========================
RowGetFloat

A float row's value as its bar shows it
========================
*/
float RowGetFloat( const optionRow_t& row, const optionState_t& state )
{
	const float value = state.cvar->GetFloat();
	return ( row.flags & OPTF_INVERT ) ? 1.0f - value : value;
}

/*
========================
RowSetFloat

A value from the bar, the keys or the box. A cvar with bounds keeps to them by itself; one without is held to the
bar's range, since some are loop counts on the GPU ( r_ssrMaxDistance is also SSR's step cap )
========================
*/
void RowSetFloat( const optionRow_t& row, optionState_t& state, float value )
{
	if( !( state.cvar->GetMinValue() < state.cvar->GetMaxValue() ) )
	{
		value = idMath::ClampFloat( row.minValue, row.maxValue, value );
	}
	state.cvar->SetFloat( ( row.flags & OPTF_INVERT ) ? 1.0f - value : value );
}

/*
========================
RowSetInteger
========================
*/
void RowSetInteger( const optionRow_t& row, optionState_t& state, int value )
{
	if( !( state.cvar->GetMinValue() < state.cvar->GetMaxValue() ) )
	{
		value = idMath::ClampInt( idMath::Ftoi( row.minValue ), idMath::Ftoi( row.maxValue ), value );
	}
	state.cvar->SetInteger( value );
}

// ---- TRACK J ( WP-J32 ): a choice row's value: the cvar's integer, or its float in quarters ( OPTF_QUARTERS ) ----
int QuartersOf( const float value )
{
	return idMath::Ftoi( idMath::Rint( value * 4.0f ) );
}

int ChoiceGet( const optionRow_t& row, const optionState_t& state )
{
	return ( row.flags & OPTF_QUARTERS ) ? QuartersOf( state.cvar->GetFloat() ) : state.cvar->GetInteger();
}

void ChoiceSet( const optionRow_t& row, optionState_t& state, const int value )
{
	if( row.flags & OPTF_QUARTERS )
	{
		state.cvar->SetFloat( value * 0.25f );
	}
	else
	{
		state.cvar->SetInteger( value );
	}
}
// ---- END TRACK J ----

/*
========================
SpecialGet

The value a special row's bar shows
========================
*/
float SpecialGet( const optionRow_t& row, const optionState_t& state )
{
	switch( row.special )
	{
		case SPECIAL_BRIGHTNESS:
			return idMath::ClampFloat( 0.0f, 100.0f, state.cvar->GetFloat() * 50.0f );
		case SPECIAL_VIEW_DISTANCE:
			// the top of the bar is distance culling off, whatever r_viewDistance holds
			return state.cvar2->GetBool() ? state.cvar->GetFloat() : row.maxValue;
		case SPECIAL_VOLUME:
			return 100.0f * Square( 1.0f - ( state.cvar->GetFloat() / DB_SILENCE ) );
		default:
			return 0.0f;
	}
}

/*
========================
SpecialSet
========================
*/
void SpecialSet( const optionRow_t& row, optionState_t& state, float value )
{
	value = idMath::ClampFloat( row.minValue, row.maxValue, value );
	switch( row.special )
	{
		case SPECIAL_BRIGHTNESS:
		{
			// as the SWF screen: exposure 0 to 2 and the light scale 2 to 4 move together ( 50% = default 1.0 / 3.0 )
			const float percent = idMath::Rint( value );
			state.cvar->SetFloat( percent / 50.0f );
			state.cvar2->SetFloat( 2.0f + percent / 50.0f );
			break;
		}
		case SPECIAL_VIEW_DISTANCE:
		{
			//puncho - renderer join v0001.3w (R7.2): the whole bar keeps the distance cull on, the top too ( it cuts at 65536, and
			// authored cull keys keep working ); an archived r_distanceCull 0 shows as the top until the bar is moved
			state.cvar->SetFloat( idMath::Rint( value ) );
			state.cvar2->SetBool( true );
			break;
		}
		case SPECIAL_VOLUME:
		{
			const float percent = idMath::Rint( value );
			state.cvar->SetFloat( DB_SILENCE - ( idMath::Sqrt( percent / 100.0f ) * DB_SILENCE ) );
			break;
		}
		default:
			break;
	}
}

/*
========================
PanelText

printf into one of eight rotating buffers that outlive the expression: this tree's va() returns a temporary
idStr's text, which a function cannot return
========================
*/
const char* PanelText( const char* format, ... )
{
	static char buffers[8][128];
	static int next = 0;
	char* buffer = buffers[next];
	next = ( next + 1 ) & 7;
	va_list args;
	va_start( args, format );
	idStr::vsnPrintf( buffer, sizeof( buffers[0] ), format, args );
	va_end( args );
	return buffer;
}

/*
========================
SpecialFormat
========================
*/
const char* SpecialFormat( const optionRow_t& row, const float value )
{
	switch( row.special )
	{
		case SPECIAL_VIEW_DISTANCE:
			return ( value >= row.maxValue ) ? "Unlimited" : PanelText( "%.0f", value );
		default:
			return PanelText( "%.0f%%", value );
	}
}

/*
========================
RowIsDefault
========================
*/
bool RowIsDefault( const optionRow_t& row, const optionState_t& state )
{
	if( state.cvar == NULL )
	{
		return true;
	}
	switch( row.kind )
	{
		case OPTION_FLOAT:
			return idMath::Fabs( state.cvar->GetFloat() - atof( state.cvar->GetDefaultString() ) ) < 1e-5f;
		case OPTION_INT:
			return state.cvar->GetInteger() == atoi( state.cvar->GetDefaultString() );
		// ---- TRACK J ( WP-J32 ): a choice in quarters compares its quarters ----
		case OPTION_CHOICE:
			if( row.flags & OPTF_QUARTERS )
			{
				return ChoiceGet( row, state ) == QuartersOf( ( float )atof( state.cvar->GetDefaultString() ) );
			}
			return state.cvar->GetInteger() == atoi( state.cvar->GetDefaultString() );
		// ---- END TRACK J ----
		case OPTION_TOGGLE:
			return state.cvar->GetBool() == ( atoi( state.cvar->GetDefaultString() ) != 0 );
		default:
			break;
	}
	if( row.special == SPECIAL_DISPLAY_MODE )
	{
		return true;	// no default: it is the screen the player has
	}
	if( row.special == SPECIAL_RENDER_API )
	{
		return idStr::Icmp( state.cvar->GetString(), state.cvar->GetDefaultString() ) == 0;
	}
	if( idStr::Icmp( state.cvar->GetString(), state.cvar->GetDefaultString() ) != 0 &&
			idMath::Fabs( state.cvar->GetFloat() - atof( state.cvar->GetDefaultString() ) ) > 1e-5f )
	{
		return false;
	}
	if( state.cvar2 != NULL && idMath::Fabs( state.cvar2->GetFloat() - atof( state.cvar2->GetDefaultString() ) ) > 1e-5f )
	{
		return false;
	}
	return true;
}

/*
========================
RowIsChanged

Since the panel opened
========================
*/
bool RowIsChanged( const optionState_t& state )
{
	if( state.cvar == NULL )
	{
		return false;
	}
	if( idStr::Cmp( state.cvar->GetString(), state.openValue ) != 0 )
	{
		return true;
	}
	return state.cvar2 != NULL && idStr::Cmp( state.cvar2->GetString(), state.openValue2 ) != 0;
}

/*
========================
RowChanged

After every change the panel makes. The SWF screen did the same: the archive flag is cleared, so that a slider's
sweep does not write the config once a frame; Close sets it again when anything changed.
========================
*/
void RowChanged()
{
	cvarSystem->ClearModifiedFlags( CVAR_ARCHIVE );
}

/*
========================
RowNoteSet

After the panel or a setSystemOption line set a row: a non-archived row off its default is kept in the config with
the value it now holds; one at its default needs no line, so that a later change of the default reaches this machine
========================
*/
void RowNoteSet( const optionRow_t& row, optionState_t& state )
{
	if( state.cvar == NULL || ( row.flags & OPTF_NO_REVERT ) != 0 || ( state.cvar->GetFlags() & CVAR_ARCHIVE ) != 0 )
	{
		return;
	}
	if( RowIsDefault( row, state ) )
	{
		state.saved = false;
		state.savedValue.Clear();
	}
	else
	{
		state.saved = true;
		state.savedValue = state.cvar->GetString();
	}
}

/*
========================
RowSetDefault
========================
*/
void RowSetDefault( const optionRow_t& row, optionState_t& state )
{
	if( state.cvar == NULL || ( row.flags & OPTF_NO_REVERT ) != 0 || RowLocked( state.cvar ) )
	{
		return;
	}
	state.cvar->SetString( state.cvar->GetDefaultString() );
	if( state.cvar2 != NULL )
	{
		state.cvar2->SetString( state.cvar2->GetDefaultString() );
	}
	RowNoteSet( row, state );
	RowChanged();
}

} // namespace SystemOptionsInternal

/*
========================
StepValue

The next step of a bar from a value, in whole steps from its low end: a value on a step moves one step; one between
steps ( typed, or a default off the steps ) lands on the next step in that direction. A hundredth of a step counts as
on it, so a float that the cvar's six decimals rounded is not taken for one between steps
========================
*/
static float StepValue( const float value, const float minValue, const float maxValue, const float step, const int direction )
{
	const float position = ( value - minValue ) / step;
	const float nearest = idMath::Rint( position );
	float index;
	if( idMath::Fabs( position - nearest ) < 0.01f )
	{
		index = nearest + direction;
	}
	else
	{
		index = ( direction > 0 ) ? idMath::Ceil( position ) : idMath::Floor( position );
	}
	return idMath::ClampFloat( minValue, maxValue, minValue + index * step );
}

namespace SystemOptionsInternal
{

/*
========================
RowStep

One press of Left or Right on a focused row: true when it moved
========================
*/
bool RowStep( const optionRow_t& row, optionState_t& state, const int direction )
{
	switch( row.kind )
	{
		case OPTION_FLOAT:
		case OPTION_INT:
		{
			const float value = ( row.kind == OPTION_INT ) ? ( float )state.cvar->GetInteger() : RowGetFloat( row, state );
			const float stepped = StepValue( value, row.minValue, row.maxValue, row.step, direction );
			if( idMath::Fabs( stepped - value ) < row.step * 0.01f )
			{
				return false;
			}
			if( row.kind == OPTION_INT )
			{
				RowSetInteger( row, state, idMath::Ftoi( idMath::Rint( stepped ) ) );
			}
			else
			{
				RowSetFloat( row, state, stepped );
			}
			return true;
		}
		case OPTION_TOGGLE:
		{
			const bool on = direction > 0;
			if( state.cvar->GetBool() == on )
			{
				return false;
			}
			state.cvar->SetBool( on );
			return true;
		}
		case OPTION_CHOICE:
		{
			// ---- TRACK J ( WP-J32 ): the value through ChoiceGet / ChoiceSet ( a choice in quarters ), and a value the list
			// does not hold found by value, so a list in any order steps ( the Method row's is the owner's order, 3 1 2 ) ----
			if( row.numChoices <= 0 )
			{
				return false;
			}
			const int value = ChoiceGet( row, state );
			int found = -1;
			for( int i = 0; i < row.numChoices; i++ )
			{
				if( row.choices[i].value == value )
				{
					found = i;
					break;
				}
			}
			int next;
			if( found >= 0 )
			{
				// a list does not wrap here: holding Right stops at the last choice. TRACK J ( WP-J17 ): a choice that is not
				// available is stepped over, and where none lies that way the value stays
				next = found;
				for( int i = found + direction; i >= 0 && i < row.numChoices; i += direction )
				{
					if( row.ChoiceAvailable( row.choices[i].value ) )
					{
						next = i;
						break;
					}
				}
			}
			else
			{
				// a value the list does not hold ( typed in the console ): Right takes the choice of the least value above
				// it, Left the greatest below it, and where there is none the list's last or first value by size. On a
				// list in ascending order that is the step of before. TRACK J ( WP-J17 ): of the available choices only
				// ( the Neon review of phase B, 5: r_msaa 6 and Right took a greyed 8x ); where none is, the value stays
				int above = -1;
				int below = -1;
				int least = -1;
				int greatest = -1;
				for( int i = 0; i < row.numChoices; i++ )
				{
					const int v = row.choices[i].value;
					if( !row.ChoiceAvailable( v ) )
					{
						continue;
					}
					if( v > value && ( above < 0 || v < row.choices[above].value ) )
					{
						above = i;
					}
					if( v < value && ( below < 0 || v > row.choices[below].value ) )
					{
						below = i;
					}
					if( least < 0 || v < row.choices[least].value )
					{
						least = i;
					}
					if( greatest < 0 || v > row.choices[greatest].value )
					{
						greatest = i;
					}
				}
				if( least < 0 )
				{
					return false;
				}
				if( direction > 0 )
				{
					next = ( above >= 0 ) ? above : greatest;
				}
				else
				{
					next = ( below >= 0 ) ? below : least;
				}
			}
			if( row.choices[next].value == value )
			{
				return false;
			}
			ChoiceSet( row, state, row.choices[next].value );
			return true;
			// ---- END TRACK J ----
		}
		case OPTION_SPECIAL:
		{
			if( row.special == SPECIAL_DISPLAY_MODE || row.special == SPECIAL_RENDER_API )
			{
				return false;	// they apply on Accept, through their dropdowns
			}
			const float value = SpecialGet( row, state );
			const float stepped = StepValue( value, row.minValue, row.maxValue, row.step, direction );
			if( idMath::Fabs( stepped - value ) < row.step * 0.01f )
			{
				return false;
			}
			SpecialSet( row, state, stepped );
			return true;
		}
	}
	return false;
}

} // namespace SystemOptionsInternal

/*
===============================================================================

	Display mode

	The same list the SWF Resolution screen offers, applied the way it applied it: a window or the borderless
	fullscreen at once, an exclusive fullscreen mode behind the engine's twenty-second accept-or-revert dialog.

===============================================================================
*/

/*
========================
BuildDisplayModes
========================
*/
static void BuildDisplayModes()
{
	panel.displayModes.Clear();

	displayMode_t& windowed = panel.displayModes.Alloc();
	windowed.fullscreen = 0;
	windowed.vidMode = 0;
	windowed.label = "Windowed";

	displayMode_t& borderless = panel.displayModes.Alloc();
	borderless.fullscreen = -2;
	borderless.vidMode = 0;
	borderless.label = "Borderless Fullscreen";

	idList< idList<vidMode_t> > displays;
	for( int displayNum = 0; ; displayNum++ )
	{
		idList<vidMode_t>& modeList = displays.Alloc();
		if( !R_GetModeListForDisplay( displayNum, modeList ) )
		{
			displays.RemoveIndex( displays.Num() - 1 );
			break;
		}
	}

	for( int displayNum = 0; displayNum < displays.Num(); displayNum++ )
	{
		const idList<vidMode_t>& modeList = displays[displayNum];
		for( int i = 0; i < modeList.Num(); i++ )
		{
			displayMode_t& mode = panel.displayModes.Alloc();
			mode.fullscreen = displayNum + 1;
			mode.vidMode = i;
			mode.label.Clear();
			if( displays.Num() > 1 )
			{
				mode.label += va( "Monitor %d: ", displayNum + 1 );
			}
			mode.label += va( "Fullscreen %d x %d", modeList[i].width, modeList[i].height );
			if( modeList[i].displayHz != 60 )
			{
				mode.label += va( " @ %d Hz", modeList[i].displayHz );
			}
		}
	}
}

namespace SystemOptionsInternal
{

/*
========================
CurrentDisplayMode
========================
*/
int CurrentDisplayMode()
{
	const int fullscreen = cvarSystem->GetCVarInteger( "r_fullscreen" );
	const int vidMode = cvarSystem->GetCVarInteger( "r_vidMode" );
	for( int i = 0; i < panel.displayModes.Num(); i++ )
	{
		const displayMode_t& mode = panel.displayModes[i];
		if( mode.fullscreen == fullscreen && ( fullscreen <= 0 || mode.vidMode == vidMode ) )
		{
			return i;
		}
	}
	return -1;
}

} // namespace SystemOptionsInternal

/*
================================================
idSWFScriptFunction_AcceptDisplayMode

The dialog's two answers: keep the new mode, or go back to the one before ( also when the timer runs out )
================================================
*/
class idSWFScriptFunction_AcceptDisplayMode : public idSWFScriptFunction_RefCounted
{
public:
	idSWFScriptFunction_AcceptDisplayMode( const bool accept_, const int fullscreen_, const int vidMode_ ) :
		accept( accept_ ),
		fullscreen( fullscreen_ ),
		vidMode( vidMode_ )
	{
	}

	idSWFScriptVar Call( idSWFScriptObject* thisObject, const idSWFParmList& parms )
	{
		common->Dialog().ClearDialog( GDM_CONFIRM_VIDEO_CHANGES );
		if( accept )
		{
			cvarSystem->SetModifiedFlags( CVAR_ARCHIVE );
		}
		else
		{
			cvarSystem->SetCVarInteger( "r_fullscreen", fullscreen );
			cvarSystem->SetCVarInteger( "r_vidMode", vidMode );
			cvarSystem->ClearModifiedFlags( CVAR_ARCHIVE );
			cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "vid_restart\n" );
		}
		return idSWFScriptVar();
	}

private:
	bool	accept;
	int		fullscreen;
	int		vidMode;
};

namespace SystemOptionsInternal
{

/*
========================
ApplyDisplayMode
========================
*/
void ApplyDisplayMode( const int index )
{
	if( index < 0 || index >= panel.displayModes.Num() || index == CurrentDisplayMode() )
	{
		return;
	}
	const displayMode_t& mode = panel.displayModes[index];
	const int oldFullscreen = cvarSystem->GetCVarInteger( "r_fullscreen" );
	const int oldVidMode = cvarSystem->GetCVarInteger( "r_vidMode" );

	cvarSystem->SetCVarInteger( "r_fullscreen", mode.fullscreen );
	if( mode.fullscreen > 0 )
	{
		cvarSystem->SetCVarInteger( "r_vidMode", mode.vidMode );
	}
	cvarSystem->ClearModifiedFlags( CVAR_ARCHIVE );
	cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "vid_restart\n" );

	if( mode.fullscreen > 0 )
	{
		// an exclusive mode the screen cannot show would leave the player blind: keep it only when they say so
		common->Dialog().AddDialog( GDM_CONFIRM_VIDEO_CHANGES, DIALOG_TIMER_ACCEPT_REVERT,
									new( TAG_SWF ) idSWFScriptFunction_AcceptDisplayMode( true, mode.fullscreen, mode.vidMode ),
									new( TAG_SWF ) idSWFScriptFunction_AcceptDisplayMode( false, oldFullscreen, oldVidMode ), false );
	}
	else
	{
		cvarSystem->SetModifiedFlags( CVAR_ARCHIVE );
	}
}

} // namespace SystemOptionsInternal

namespace SystemOptionsInternal
{

/*
========================
JumpSection

LB and RB, PgUp and PgDn: the focus to the previous or next section's header, in reading order ( down the left
column, then down the right )
========================
*/
void JumpSection( const int direction )
{
	idStaticList<int, MAX_SECTIONS> order;
	for( int column = 0; column < 2; column++ )
	{
		for( int i = 0; i < sections.Num(); i++ )
		{
			if( sections[i].column == column && panel.sectionDrawn[i] )
			{
				order.Append( i );
			}
		}
	}
	if( order.Num() == 0 )
	{
		return;
	}
	int at = order.FindIndex( panel.focusedSection );
	if( at < 0 )
	{
		at = ( direction > 0 ) ? -1 : order.Num();
	}
	panel.focusRequest = order[idMath::ClampInt( 0, order.Num() - 1, at + direction )];
}

/*
========================
Revert
========================
*/
void Revert()
{
	for( int i = 0; i < rows.Num(); i++ )
	{
		optionState_t& state = states[i];
		if( state.cvar == NULL || ( rows[i].flags & OPTF_NO_REVERT ) != 0 || RowLocked( state.cvar ) )
		{
			continue;
		}
		state.cvar->SetString( state.openValue );
		if( state.cvar2 != NULL )
		{
			state.cvar2->SetString( state.openValue2 );
		}
		state.saved = state.openSaved;
		state.savedValue = state.openSavedValue;
	}
	RowChanged();
}

/*
========================
SetDefaults
========================
*/
void SetDefaults( const int sectionIndex )
{
	for( int s = 0; s < sections.Num(); s++ )
	{
		if( sectionIndex >= 0 && s != sectionIndex )
		{
			continue;
		}
		for( int i = sections[s].firstRow; i < sections[s].firstRow + sections[s].numRows; i++ )
		{
			RowSetDefault( rows[i], states[i] );
		}
	}
}

} // namespace SystemOptionsInternal

/*
========================
ResolveCVars

The table names its cvars; a name this build does not have hides its row
========================
*/
static void ResolveCVars()
{
	BuildTable();
	static bool reported = false;
	for( int i = 0; i < rows.Num(); i++ )
	{
		states[i].cvar = cvarSystem->Find( rows[i].cvarName );
		states[i].cvar2 = ( rows[i].cvarName2 != NULL ) ? cvarSystem->Find( rows[i].cvarName2 ) : NULL;
		if( !reported && ( states[i].cvar == NULL || ( rows[i].cvarName2 != NULL && states[i].cvar2 == NULL ) ) )
		{
			common->Warning( "System Options: no cvar %s, its row \"%s\" is hidden", states[i].cvar == NULL ? rows[i].cvarName : rows[i].cvarName2, rows[i].label );
		}
	}
	reported = true;
}

/*
========================
FindRow
========================
*/
static int FindRow( const char* cvarName )
{
	BuildTable();
	for( int i = 0; i < rows.Num(); i++ )
	{
		if( rows[i].kind != OPTION_SPECIAL && idStr::Icmp( rows[i].cvarName, cvarName ) == 0 )
		{
			return i;
		}
	}
	return -1;
}

/*
========================
InjectKey

A key as another key to ImGui: a pad's buttons and directions become the keys ImGui's keyboard navigation knows
========================
*/
static void InjectKey( const sysEvent_t& event, const int key )
{
	sysEvent_t translated = event;
	translated.evValue = key;
	ImGuiHook::InjectSysEvent( &translated );
}

/*
========================
HandleKey
========================
*/
static void HandleKey( const sysEvent_t& event )
{
	const int key = event.evValue;
	const bool down = event.evValue2 != 0;
	const bool typing = ImGui::GetIO().WantTextInput;

	if( down )
	{
		panel.padInUse = ( key >= K_JOY1 && key < K_MOUSE1 );
	}

	// Back: one level a press, as everywhere in the menus: an open dropdown or a value being typed first, then
	// the panel itself. Start always closes it. Backspace is Back only when no text is being typed
	if( key == K_ESCAPE || key == K_JOY2 || key == K_JOY9 || ( key == K_BACKSPACE && !typing ) )
	{
		if( down )
		{
			const bool inner = typing || ImGui::IsPopupOpen( "", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel ) || ImGui::IsAnyItemActive();
			if( inner && key != K_JOY9 )
			{
				InjectKey( event, K_ESCAPE );
			}
			else if( panel.viewSection >= 0 && key != K_JOY9 )
			{
				// out of the view: the whole panel comes back, the section stays open and the focus where it was
				panel.viewSection = -1;
			}
			else
			{
				panel.swallowRelease = key;
				SystemOptions::Close();
			}
		}
		else
		{
			InjectKey( event, K_ESCAPE );
		}
		return;
	}

	if( typing && key < K_JOY1 )
	{
		// a text box has every key: Backspace, the arrows, Enter
		ImGuiHook::InjectSysEvent( &event );
		return;
	}

	switch( key )
	{
		case K_JOY_DPAD_UP:
		case K_JOY_STICK1_UP:
			InjectKey( event, K_UPARROW );
			return;
		case K_JOY_DPAD_DOWN:
		case K_JOY_STICK1_DOWN:
			InjectKey( event, K_DOWNARROW );
			return;
		case K_JOY_DPAD_LEFT:
		case K_JOY_STICK1_LEFT:
			InjectKey( event, K_LEFTARROW );
			return;
		case K_JOY_DPAD_RIGHT:
		case K_JOY_STICK1_RIGHT:
			InjectKey( event, K_RIGHTARROW );
			return;
		case K_JOY1:
			InjectKey( event, K_SPACE );		// accept: ImGui's activate
			return;
		case K_JOY3:
		case K_DEL:
			if( down )
			{
				panel.resetFocused = true;
			}
			return;
		case K_JOY4:
			panel.previewHeld = down;
			return;
		case K_JOY5:
		case K_PGUP:
			if( down )
			{
				JumpSection( -1 );
			}
			return;
		case K_JOY6:
		case K_PGDN:
			if( down )
			{
				JumpSection( 1 );
			}
			return;
		case K_MWHEELUP:
			if( down )
			{
				ImGuiHook::InjectMouseWheel( 1 );
			}
			return;
		case K_MWHEELDOWN:
			if( down )
			{
				ImGuiHook::InjectMouseWheel( -1 );
			}
			return;
		default:
			if( key < K_JOY1 || ( key >= K_MOUSE1 && key <= K_MOUSE5 ) )
			{
				ImGuiHook::InjectSysEvent( &event );
			}
			return;
	}
}

/*
================================================
idSWFScriptFunction_SystemOptionsRestart

The two answers of the restart dialog, as the SWF screen had them
================================================
*/
class idSWFScriptFunction_SystemOptionsRestart : public idSWFScriptFunction_RefCounted
{
public:
	idSWFScriptFunction_SystemOptionsRestart( const bool restart_ ) :
		restart( restart_ )
	{
	}

	idSWFScriptVar Call( idSWFScriptObject* thisObject, const idSWFParmList& parms )
	{
		common->Dialog().ClearDialog( GDM_GAME_RESTART_REQUIRED );
		if( restart )
		{
			Sys_ReLaunch();
		}
		return idSWFScriptVar();
	}

private:
	bool	restart;
};

namespace SystemOptions
{

/*
========================
SystemOptions::IsOpen
========================
*/
bool IsOpen()
{
	return panel.isOpen;
}

/*
========================
SystemOptions::HidesShell
========================
*/
bool HidesShell()
{
	return panel.isOpen && ( panel.previewHeld || panel.previewButtonHeld || panel.viewFade > 0.5f );
}

/*
========================
SystemOptions::Open
========================
*/
bool Open()
{
	if( !ImGuiHook::IsInitialized() )
	{
		return false;
	}
	if( panel.isOpen )
	{
		return true;
	}

	ResolveCVars();
	for( int i = 0; i < rows.Num(); i++ )
	{
		optionState_t& state = states[i];
		if( state.cvar != NULL )
		{
			state.openValue = state.cvar->GetString();
		}
		if( state.cvar2 != NULL )
		{
			state.openValue2 = state.cvar2->GetString();
		}
		state.openSaved = state.saved;
		state.openSavedValue = state.savedValue;
		state.editText[0] = '\0';
	}
	BuildDisplayModes();

	panel.isOpen = true;
	panel.firstFrame = true;
	panel.closeRequested = false;
	panel.revertRequested = false;
	panel.defaultsRequested = false;
	panel.defaultsSection = -1;
	panel.focusRequest = -1;
	panel.focusedSection = -1;
	panel.resetFocused = false;
	panel.previewHeld = false;
	panel.previewButtonHeld = false;
	panel.mouseSeen = false;
	if( !panel.initialized )
	{
		panel.openSection = -1;		// the first time, every section closed: the overview
		panel.initialized = true;
	}
	panel.scrollToSection = -1;
	panel.viewSection = -1;
	panel.viewSectionDrawn = false;
	panel.viewFade = 0.0f;
	panel.viewPlateHeight = 0.0f;
	panel.swallowRelease = 0;
	panel.filter[0] = '\0';

	// the default focus: the first section of the left column
	for( int i = 0; i < sections.Num(); i++ )
	{
		if( sections[i].column == 0 )
		{
			panel.focusRequest = i;
			break;
		}
	}

	ImGuiIO& io = ImGui::GetIO();
	panel.navWasOn = ( io.ConfigFlags & ImGuiConfigFlags_NavEnableKeyboard ) != 0;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
	panel.mouseX = io.DisplaySize.x * 0.5f;
	panel.mouseY = io.DisplaySize.y * 0.5f;
	panel.windowFocused = false;
	panel.contextGeneration = ImGuiHook::ContextGeneration();
	panel.scrollFrame = 0;
	// E: the key that opened the panel is still down; its repeats and its release belong to the shell's press
	panel.numHeldAtOpen = 0;
	for( int key = 0; key < K_LAST_KEY && panel.numHeldAtOpen < 8; key++ )
	{
		if( idKeyInput::IsDown( key ) && key != K_LSHIFT && key != K_RSHIFT && key != K_LCTRL && key != K_RCTRL && key != K_LALT && key != K_RALT )
		{
			panel.heldAtOpen[panel.numHeldAtOpen++] = key;
		}
	}
	for( int i = 0; i < MAX_SECTIONS; i++ )
	{
		panel.sectionDrawn[i] = true;
	}
	ImGuiHook::ResetInputLatches();
	ImGuiHook::ForgetMouse();
	return true;
}

/*
========================
SystemOptions::Close
========================
*/
void Close( bool offerRestart )
{
	if( !panel.isOpen )
	{
		return;
	}
	panel.isOpen = false;

	bool changed = false;
	bool restart = false;
	for( int i = 0; i < rows.Num(); i++ )
	{
		const optionRow_t& row = rows[i];
		optionState_t& state = states[i];
		if( RowIsChanged( state ) )
		{
			changed = true;
			if( row.flags & OPTF_RESTART )
			{
				restart = true;
			}
		}
		if( state.saved != state.openSaved || idStr::Cmp( state.savedValue, state.openSavedValue ) != 0 )
		{
			changed = true;		// a setSystemOption line to add or to drop
		}
	}
	if( changed )
	{
		cvarSystem->SetModifiedFlags( CVAR_ARCHIVE );
	}

	ImGuiIO& io = ImGui::GetIO();
	if( !panel.navWasOn )
	{
		io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
	}
	// no ImGui frame runs while the panel is closed: a value being typed or an open list would come back with it
	ImGui::ClearActiveID();
	if( GImGui->OpenPopupStack.Size > 0 )
	{
		ImGui::ClosePopupToLevel( 0, false );
	}
	ImGuiHook::ResetInputLatches();

	if( offerRestart && restart )
	{
		idStaticList<idSWFScriptFunction*, 4> callbacks;
		idStaticList<idStrId, 4> optionText;
		callbacks.Append( new( TAG_SWF ) idSWFScriptFunction_SystemOptionsRestart( false ) );
		callbacks.Append( new( TAG_SWF ) idSWFScriptFunction_SystemOptionsRestart( true ) );
		optionText.Append( idStrId( "#str_00100113" ) );	// Continue
		optionText.Append( idStrId( "#str_02487" ) );		// Restart Now
		common->Dialog().AddDynamicDialog( GDM_GAME_RESTART_REQUIRED, callbacks, optionText, true, idStr() );
	}
}

/*
========================
SystemOptions::HandleEvent
========================
*/
bool HandleEvent( const sysEvent_t* event )
{
	if( event == NULL )
	{
		return false;
	}

	if( !panel.isOpen )
	{
		// the key that closed the panel has its repeats and its release still to come: they are the panel's, not the
		// shell's, which would back out of its screens at each repeat
		if( panel.swallowRelease != 0 && event->evType == SE_KEY && event->evValue == panel.swallowRelease )
		{
			if( event->evValue2 == 0 )
			{
				panel.swallowRelease = 0;
			}
			return true;
		}
		return false;
	}

	if( event->evType == SE_KEY )
	{
		// a key held when the panel opened ( the press that opened it ): its repeats would act once more inside the panel
		for( int i = 0; i < panel.numHeldAtOpen; i++ )
		{
			if( panel.heldAtOpen[i] == event->evValue )
			{
				if( event->evValue2 == 0 )
				{
					panel.heldAtOpen[i] = panel.heldAtOpen[--panel.numHeldAtOpen];
				}
				return true;
			}
		}
	}

	switch( event->evType )
	{
		case SE_KEY:
			HandleKey( *event );
			break;

		case SE_MOUSE_ABSOLUTE:
			panel.mouseSeen = true;
			panel.mouseX = ( float )event->evValue;
			panel.mouseY = ( float )event->evValue2;
			ImGuiHook::InjectSysEvent( event );
			break;

		case SE_MOUSE:
		{
			// a grabbed mouse sends motion, not a place: follow it in window pixels
			panel.mouseSeen = true;
			const ImVec2 display = ImGui::GetIO().DisplaySize;
			panel.mouseX = idMath::ClampFloat( 0.0f, Max( 0.0f, display.x - 1.0f ), panel.mouseX + event->evValue );
			panel.mouseY = idMath::ClampFloat( 0.0f, Max( 0.0f, display.y - 1.0f ), panel.mouseY + event->evValue2 );
			sysEvent_t absolute = *event;
			absolute.evType = SE_MOUSE_ABSOLUTE;
			absolute.evValue = idMath::Ftoi( panel.mouseX );
			absolute.evValue2 = idMath::Ftoi( panel.mouseY );
			ImGuiHook::InjectSysEvent( &absolute );
			break;
		}

		case SE_CHAR:
		case SE_MOUSE_LEAVE:
			ImGuiHook::InjectSysEvent( event );
			break;

		default:
			break;	// a stick's axes, touch: nothing reaches the shell while the panel is open
	}
	return true;
}

/*
========================
SystemOptions::WriteConfig
========================
*/
void WriteConfig( idFile* f )
{
	if( rows.Num() == 0 )
	{
		return;	// neither the panel nor a setSystemOption line ran: nothing of the panel's to keep
	}
	ResolveCVars();
	for( int i = 0; i < rows.Num(); i++ )
	{
		const optionState_t& state = states[i];
		if( state.saved && state.cvar != NULL && ( state.cvar->GetFlags() & CVAR_ARCHIVE ) == 0 && !state.savedValue.IsEmpty() )
		{
			f->Printf( "setSystemOption %s \"%s\"\n", state.cvar->GetName(), state.savedValue.c_str() );
		}
	}
}

} // namespace SystemOptions

/*
========================
systemOptions_f
========================
*/
CONSOLE_COMMAND_SHIP( systemOptions, "opens the System Options panel ( Settings > System in the menus ); again closes it", NULL )
{
	if( SystemOptions::IsOpen() )
	{
		SystemOptions::Close();
		return;
	}
	if( game == NULL )
	{
		return;
	}
	if( !game->Shell_IsActive() )
	{
		// in a game: the pause menu first, so that the game stops and the mouse is free, as from Esc
		game->Shell_Show( true );
		game->Shell_SyncWithSession();
	}
	console->Close();
	if( !SystemOptions::Open() )
	{
		common->Printf( "The System Options panel needs ImGui, which is not up.\n" );
	}
}

/*
========================
setSystemOption_f

The config's lines for the panel's settings that are not archived: the cvar takes the value, and the panel keeps
it, so that the next write of the config has it again
========================
*/
CONSOLE_COMMAND_SHIP( setSystemOption, "sets a System Options setting that is not archived and keeps it in the config: setSystemOption <cvar> <value>", NULL )
{
	if( args.Argc() != 3 )
	{
		common->Printf( "usage: setSystemOption <cvar> <value>\n" );
		return;
	}
	const int index = FindRow( args.Argv( 1 ) );
	if( index < 0 )
	{
		common->Warning( "setSystemOption: %s is not a System Options setting", args.Argv( 1 ) );
		return;
	}
	ResolveCVars();
	optionState_t& state = states[index];
	if( state.cvar == NULL )
	{
		return;
	}
	state.cvar->SetString( args.Argv( 2 ) );
	RowNoteSet( rows[index], state );
}
