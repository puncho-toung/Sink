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

#ifndef __SYSTEMOPTIONSPANEL_LOCAL_H__
#define __SYSTEMOPTIONSPANEL_LOCAL_H__

/*
===============================================================================

	The table

	One row is one control. Its kind says how it is drawn; a slider's range is the bar's, and a value typed into
	its box may go beyond it to the cvar's own bounds, which the cvar system keeps. A special row drives more than
	one cvar, or maps its value, the way the SWF screen did ( brightness, view distance, volume, display mode ).

===============================================================================
*/

enum optionKind_t
{
	OPTION_FLOAT,		// a slider and a box for a typed value
	OPTION_INT,			// the same, in whole numbers
	OPTION_TOGGLE,		// a switch
	OPTION_CHOICE,		// a dropdown
	OPTION_SPECIAL		// hand-coded below
};

enum optionFlags_t
{
	OPTF_LOG			= BIT( 0 ),		// the slider's scale is logarithmic
	OPTF_RESTART		= BIT( 1 ),		// takes effect when the game starts again
	OPTF_MAP_RELOAD		= BIT( 3 ),		// takes effect at the next map load
	OPTF_SUMMARY		= BIT( 4 ),		// the value is shown in its section's header
	OPTF_NO_REVERT		= BIT( 5 ),		// Revert and Defaults leave it alone ( the display mode, which has its own confirmation )
	OPTF_INVERT			= BIT( 6 ),		// a float shown as 1 - value ( TAA's strength is its new frame's weight turned round )
	OPTF_ADVANCED		= BIT( 7 ),		// shown only while the header's Advanced switch is on
	OPTF_NO_VIEW		= BIT( 8 ),		// nothing to see in the game: a change does not fade the panel ( sound )
	OPTF_QUARTERS		= BIT( 9 ),		// TRACK J ( WP-J32 ): a choice row on a float cvar, its values in quarters ( 6 = 1.5: r_supersample )
	OPTF_SUMMARY_LIVE	= BIT( 10 )		// TRACK J ( WP-J32 ): in the header only while its parents hold ( the factor: Yes and SSAA, not TAA )
};

// a parent condition's mask: one bit for each value the parent may hold, from -1 up ( a fog quality of -1 is Custom )
inline constexpr int V( const int value )
{
	return 1 << ( value + 1 );
}
inline constexpr int MAX_PARENTS = 4;		// WP-J24: a spike's row has four ( its shape, the transform, the bloom, the render mode )

enum specialOption_t
{
	SPECIAL_NONE,
	SPECIAL_DISPLAY_MODE,	// r_fullscreen and r_vidMode, from the Resolution screen's list
	SPECIAL_RENDER_API,		// r_graphicsAPI, a string ( Windows )
	SPECIAL_BRIGHTNESS,		// r_exposure 0 to 2 with r_lightScale 2 to 4, as a percentage ( 50% = default 1.0 / 3.0 )
	SPECIAL_VIEW_DISTANCE,	// r_viewDistance in units, the cull kept on ( R7.2; an archived r_distanceCull 0 shows at the top of the bar )
	SPECIAL_VOLUME			// s_volume_dB as a percentage of loudness
};

struct optionChoice_t
{
	int				value;
	const char*		label;
};

struct optionRow_t
{
	const char*				label;
	const char*				cvarName;
	const char*				cvarName2;		// the second cvar of a special row, or NULL
	optionKind_t			kind;
	specialOption_t			special;
	float					minValue;		// the bar's range
	float					maxValue;
	float					step;			// one press of Left or Right
	const char*				format;			// printf, for the value as shown
	int						flags;
	const optionChoice_t*	choices;
	int						numChoices;
	// ---- TRACK J ( WP-J32 ): labels for values a choice row shows but does not offer ( r_antiAliasing 0, set from the console ) ----
	const optionChoice_t*	shownChoices;
	int						numShownChoices;
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J17 ): a choice the machine cannot take is greyed out in the list, with the reason this returns for it
	// under the pointer, and never stepped to ( Samples' 8x on a graphics card without it, or where the memory cap halves it );
	// it returns NULL for a choice that is available. NULL: every choice is available ----
	const char*				( *choiceUnavailable )( int value );
	// ---- END TRACK J ----
	const char*				parentCvar[MAX_PARENTS];	// the row is greyed out unless each parent's integer value is in its mask
	int						parentMask[MAX_PARENTS];	// V( value ) bits
	const char*				parentHint[MAX_PARENTS];	// why it is greyed out
	const char*				description;
	const char*				summaryLabel;	// the row's name in its section's header ( "" = the value alone )

	// the table below is written in these; each returns the row, so that they chain
	optionRow_t&	Desc( const char* text )
	{
		description = text;
		return *this;
	}
	optionRow_t&	Flags( const int f )
	{
		flags |= f;
		return *this;
	}
	// ---- TRACK J ( WP-J32 ) ----
	template< int N >
	optionRow_t&	Shown( const optionChoice_t ( &labels )[N] )
	{
		shownChoices = labels;
		numShownChoices = N;
		return *this;
	}
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J17 ) ----
	optionRow_t&	Available( const char* ( *unavailable )( int value ) )
	{
		choiceUnavailable = unavailable;
		return *this;
	}
	bool			ChoiceAvailable( const int value ) const
	{
		return choiceUnavailable == NULL || choiceUnavailable( value ) == NULL;
	}
	// ---- END TRACK J ----
	optionRow_t&	Summary( const char* shortLabel )
	{
		flags |= OPTF_SUMMARY;
		summaryLabel = shortLabel;
		return *this;
	}
	optionRow_t&	Parent( const char* cvar, const int mask, const char* hint )
	{
		for( int i = 0; i < MAX_PARENTS; i++ )
		{
			if( parentCvar[i] == NULL )
			{
				parentCvar[i] = cvar;
				parentMask[i] = mask;
				parentHint[i] = hint;
				return *this;
			}
		}
		assert( false );	// a third parent: raise MAX_PARENTS
		return *this;
	}
};

struct optionSection_t
{
	const char*		name;
	int				column;
	int				firstRow;
	int				numRows;
};

// what the panel keeps of a row while it runs
struct optionState_t
{
	idCVar*			cvar;			// NULL hides the row ( a cvar this build does not have )
	idCVar*			cvar2;
	idStr			openValue;		// when the panel opened: Revert, and whether anything changed
	idStr			openValue2;
	bool			saved;			// a non-archived row the player set in the panel: kept in the config
	idStr			savedValue;
	bool			openSaved;
	idStr			openSavedValue;
	char			editText[32];	// the box's text while it is not being typed into
};

inline constexpr int MAX_SECTIONS = 16;

struct displayMode_t
{
	int				fullscreen;		// r_fullscreen
	int				vidMode;		// r_vidMode
	idStr			label;
};

struct systemOptionsPanel_t
{
	bool						isOpen;
	bool						firstFrame;		// the frame after Open: the default focus
	bool						closeRequested;
	bool						revertRequested;
	bool						defaultsRequested;
	int							defaultsSection;	// -1 = every section
	int							focusRequest;		// a header to give the keyboard focus to, -1 = none
	int							focusedSection;		// the section that held the focus in the last frame
	bool						resetFocused;		// Delete or pad X: the focused row goes back to its default
	bool						previewHeld;		// pad Y held
	bool						previewButtonHeld;	// the Preview button held
	bool						padInUse;			// the last key came from a pad: the hints show its buttons
	bool						mouseSeen;			// the mouse moved since the panel opened: ImGui draws its pointer
	int							swallowRelease;		// the key whose release still belongs to the panel after it closed
	bool						navWasOn;			// ImGui's keyboard navigation before the panel opened
	float						mouseX;
	float						mouseY;
	char						filter[64];
	bool						initialized;		// openSection has its first value
	int							openSection;		// the one section that is open ( -1 = none ): opening another closes it
	int							scrollToSection;	// a section just opened, to scroll into view once its rows are drawn
	int							viewSection;		// in a game, the open section being adjusted: the rest of the panel fades
	bool						viewSectionDrawn;	// it was drawn this frame ( a search can hide it )
	float						viewFade;			// 0 = the whole panel, 1 = the rest at a tenth, eased over 0.15 s
	float						viewPlateHeight;	// the adjusted section's height last frame, for the plate behind it
	bool						sectionDrawn[MAX_SECTIONS];	// last frame: a search can leave a section with nothing to show
	bool						windowFocused;		// last frame: the panel's window had the focus
	int							contextGeneration;	// the ImGui context the panel last drew in: a renderer restart makes a new one
	int							scrollFrame;		// ImGui's frame after which scrollToSection may scroll ( the old section closes first )
	bool						viewFocusSeen;		// this frame, the keyboard focus was in the adjusted section
	int							heldAtOpen[8];		// keys down when the panel opened: their repeats and releases are not the panel's
	int							numHeldAtOpen;
	idList<displayMode_t>		displayModes;
};

namespace SystemOptionsInternal
{

extern idList<optionRow_t>		rows;
extern idList<optionState_t>	states;
extern idList<optionSection_t>	sections;
extern systemOptionsPanel_t		panel;
extern idCVar					ui_systemOptionsAdvanced;

bool		RowParentsHold( const optionRow_t& row, const char** hint );
bool		RowEnabled( const optionRow_t& row, const idCVar* cvar, const char** hint );
bool		RowShown( const optionRow_t& row, const optionState_t& state );
float		RowGetFloat( const optionRow_t& row, const optionState_t& state );
void		RowSetFloat( const optionRow_t& row, optionState_t& state, float value );
void		RowSetInteger( const optionRow_t& row, optionState_t& state, int value );
int			QuartersOf( const float value );
int			ChoiceGet( const optionRow_t& row, const optionState_t& state );
void		ChoiceSet( const optionRow_t& row, optionState_t& state, const int value );
float		SpecialGet( const optionRow_t& row, const optionState_t& state );
void		SpecialSet( const optionRow_t& row, optionState_t& state, float value );
const char*	PanelText( const char* format, ... );
const char*	SpecialFormat( const optionRow_t& row, const float value );
bool		RowIsDefault( const optionRow_t& row, const optionState_t& state );
bool		RowIsChanged( const optionState_t& state );
void		RowChanged();
void		RowNoteSet( const optionRow_t& row, optionState_t& state );
void		RowSetDefault( const optionRow_t& row, optionState_t& state );
bool		RowStep( const optionRow_t& row, optionState_t& state, const int direction );
int			CurrentDisplayMode();
void		ApplyDisplayMode( const int index );
void		JumpSection( const int direction );
void		Revert();
void		SetDefaults( const int sectionIndex );

} // namespace SystemOptionsInternal

#endif // __SYSTEMOPTIONSPANEL_LOCAL_H__
