/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2023 Robert Beckebans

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
#include "../Game_local.h"

const static int NUM_SYSTEM_OPTIONS_OPTIONS = 8;

extern idCVar r_graphicsAPI;
extern idCVar r_antiAliasing;
extern idCVar r_filmGrain;		// WP-J3: the grain's bar in place of r_useFilmicPostFX's toggle
extern idCVar r_useFilmicPostFX;	// WP-J3: at 0 the grain's bar is greyed out
extern idCVar r_swapInterval;
extern idCVar s_volume_dB;
extern idCVar r_exposure; // RB: use this to control HDR exposure or brightness in LDR mode
extern idCVar r_lightScale;
extern idCVar r_useSSR;
extern idCVar r_viewDistance;
extern idCVar r_distanceCull;

// The bloom's two bars ( track G, 2026-11-25; the glow's since WP-G3, and since WP-G4 there is no other bloom ):
// r_bloomGlow and r_bloomGlowTail in whole notches, like the view distance, so that a step always moves the value.
// A notch is a round number of hundredths, divided by 100 last, which puts each default exactly on a notch ( the
// glow 0.24 = notch 24, the tail 0.34 = notch 12 ): a step right and a step left give the default's own float back,
// and leaving the screen then does not count as a change. The strength's bar ends at a glow of 1; the console still
// takes values up to 4, and the bar shows them full. The round trip also rests on idStr( float ) keeping six
// decimals, which a notch's four need
static const float BLOOM_TAIL_AT_NOTCH_0 = 25.0f;		// in hundredths: 0.25, the cvar's lower bound
static const float BLOOM_TAIL_PER_NOTCH = 0.75f;		// in hundredths: notch 100 = 1.0
static const float BLOOM_GLOW_PER_NOTCH = 1.0f;			// in hundredths: notch 100 = r_bloomGlow 1 ( the default 0.24 is notch 24; the console takes up to 4 )
extern idCVar r_bloomGlow;
extern idCVar r_bloomGlowTail;

/*
========================
BloomStrengthNotch
========================
*/
static int BloomStrengthNotch()
{
	// the bar is the glow's brightness, 0 to 1
	return idMath::ClampInt( 0, 100, idMath::Ftoi( r_bloomGlow.GetFloat() * 100.0f / BLOOM_GLOW_PER_NOTCH + 0.5f ) );
}

/*
========================
BloomTailNotch
========================
*/
static int BloomTailNotch()
{
	return idMath::ClampInt( 0, 100, idMath::Ftoi( ( r_bloomGlowTail.GetFloat() * 100.0f - BLOOM_TAIL_AT_NOTCH_0 ) / BLOOM_TAIL_PER_NOTCH + 0.5f ) );
}

/*
========================
FilmGrainNotch

WP-J3: the grain's bar, r_filmGrain 0 to 0.1 in thousandths, divided by 1000 last as the bloom's notches are, so the
default 0.03 is notch 30 and a step there and back gives its own float
========================
*/
static int FilmGrainNotch()
{
	return idMath::ClampInt( 0, 100, idMath::Ftoi( r_filmGrain.GetFloat() * 1000.0f + 0.5f ) );
}

// WP-J3: the grain bar's help line, and the one it shows while r_useFilmicPostFX is 0 ( ShowScreen )
static const char* FILM_GRAIN_HELP = "A fine grain over the picture, as on film: strongest in the mid-tones, none in pure black or white. The lowest notch shows none.";
static const char* FILM_GRAIN_OFF_HELP = "Off while r_useFilmicPostFX is 0: set it to 1 in the console.";

/*
========================
idMenuScreen_Shell_SystemOptions::Initialize
========================
*/
void idMenuScreen_Shell_SystemOptions::Initialize( idMenuHandler* data )
{
	idMenuScreen::Initialize( data );

	if( data != NULL )
	{
		menuGUI = data->GetGUI();
	}

	SetSpritePath( "menuSystemOptions" );

	options = new( TAG_SWF ) idMenuWidget_SystemOptionsList(); // RB: allow more options than defined in the SWF
	options->SetNumVisibleOptions( NUM_SYSTEM_OPTIONS_OPTIONS );
	options->SetSpritePath( GetSpritePath(), "info", "options" );
	options->SetWrappingAllowed( true );
	options->SetControlList( true );
	options->Initialize( data );

	btnBack = new( TAG_SWF ) idMenuWidget_Button();
	btnBack->Initialize( data );
	btnBack->SetLabel( "#str_swf_settings" );
	btnBack->SetSpritePath( GetSpritePath(), "info", "btnBack" );
	btnBack->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_GO_BACK );

	AddChild( options );
	AddChild( btnBack );

	idMenuWidget_ControlButton* control;

#ifdef _WIN32
	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_TEXT );
	control->SetLabel( "Render API" );
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_RENDERAPI );
	control->SetupEvents( DEFAULT_REPEAT_TIME, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_RENDERAPI );
	options->AddChild( control );
#endif

	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_TEXT );
	control->SetLabel( "#str_02154" );
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_FULLSCREEN );
	control->SetupEvents( DEFAULT_REPEAT_TIME, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_FULLSCREEN );
	options->AddChild( control );

	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_TEXT );
	control->SetLabel( "#str_swf_framerate" );
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_FRAMERATE );
	control->SetupEvents( DEFAULT_REPEAT_TIME, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_FRAMERATE );
	options->AddChild( control );

	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_TEXT );
	control->SetLabel( "#str_04126" );
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_VSYNC );
	control->SetupEvents( DEFAULT_REPEAT_TIME, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_VSYNC );
	options->AddChild( control );

	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_TEXT );
	control->SetLabel( "#str_04128" );
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_ANTIALIASING );
	control->SetupEvents( DEFAULT_REPEAT_TIME, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_ANTIALIASING );
	options->AddChild( control );

	// RB begin
	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_TEXT );
	control->SetLabel( "Render Mode" );
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_RENDERMODE );
	control->SetupEvents( DEFAULT_REPEAT_TIME, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_RENDERMODE );
	options->AddChild( control );

	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_BAR );
	control->SetLabel( "Ambient Lighting" );
	control->SetDescription( "Sets the amount of indirect lighting. Needed for modern PBR reflections" );
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_AMBIENT_BRIGHTNESS );
	control->SetupEvents( 2, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_AMBIENT_BRIGHTNESS );
	options->AddChild( control );

	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_TEXT );
	control->SetLabel( "SSAO" );
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_SSAO );
	control->SetupEvents( DEFAULT_REPEAT_TIME, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_SSAO );
	options->AddChild( control );

	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_TEXT );
	control->SetLabel( "Blood Reflections" );
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_BLOOD_REFLECTIONS );
	control->SetupEvents( DEFAULT_REPEAT_TIME, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_BLOOD_REFLECTIONS );
	options->AddChild( control );

	/*control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_BAR );
	control->SetLabel( "#str_swf_lodbias" );
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_LODBIAS );
	control->SetupEvents( DEFAULT_REPEAT_TIME, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_LODBIAS );
	options->AddChild( control );*/

	// ---- WP-J3: the grain's bar in place of the "Filmic Post FX" toggle, as in the System Options panel ( this
	// screen is the fallback where ImGui is not up ) ----
	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_BAR );
	control->SetLabel( "Film Grain" );
	control->SetDescription( FILM_GRAIN_HELP );
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_FILM_GRAIN );
	control->SetupEvents( 2, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_FILM_GRAIN );
	options->AddChild( control );
	// ---- END WP-J3 ----

	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_TEXT );
	control->SetLabel( "CRT Filter" );
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_CRT_POSTFX );
	control->SetupEvents( DEFAULT_REPEAT_TIME, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_CRT_POSTFX );
	options->AddChild( control );
	// RB end

	// track G: the bloom's strength and tail. A row's place here is its field's place in systemSettingFields_t
	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_BAR );
	control->SetLabel( "Bloom Strength" );
	control->SetDescription( "How much of the picture is the glow around bright things. The lowest notch shows none." );
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_BLOOM_STRENGTH );
	control->SetupEvents( 2, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_BLOOM_STRENGTH );
	options->AddChild( control );

	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_BAR );
	control->SetLabel( "Bloom Tail" );
	control->SetDescription( "How far the glow reaches: low is a tight glow, high is a wide halo." );
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_BLOOM_TAIL );
	control->SetupEvents( 2, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_BLOOM_TAIL );
	options->AddChild( control );

	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_BAR );
	control->SetLabel( "#str_02155" );	// Brightness
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_BRIGHTNESS );
	control->SetupEvents( 2, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_BRIGHTNESS );
	options->AddChild( control );

	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_BAR );
	control->SetLabel( "View Distance" );
	control->SetDescription( "Radius of full detail, 1024 to 65536 units. Beyond it lights fade out and objects vanish 15 percent farther." );
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_VIEWDISTANCE );
	control->SetupEvents( 2, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_VIEWDISTANCE );
	options->AddChild( control );

	control = new( TAG_SWF ) idMenuWidget_ControlButton();
	control->SetOptionType( OPTION_SLIDER_BAR );
	control->SetLabel( "#str_02163" );	// Volume
	control->SetDataSource( &systemData, idMenuDataSource_SystemSettings::SYSTEM_FIELD_VOLUME );
	control->SetupEvents( 2, options->GetChildren().Num() );
	control->AddEventAction( WIDGET_EVENT_PRESS ).Set( WIDGET_ACTION_COMMAND, idMenuDataSource_SystemSettings::SYSTEM_FIELD_VOLUME );
	options->AddChild( control );

	options->AddEventAction( WIDGET_EVENT_SCROLL_DOWN ).Set( new( TAG_SWF ) idWidgetActionHandler( options, WIDGET_ACTION_EVENT_SCROLL_DOWN_START_REPEATER, WIDGET_EVENT_SCROLL_DOWN ) );
	options->AddEventAction( WIDGET_EVENT_SCROLL_UP ).Set( new( TAG_SWF ) idWidgetActionHandler( options, WIDGET_ACTION_EVENT_SCROLL_UP_START_REPEATER, WIDGET_EVENT_SCROLL_UP ) );
	options->AddEventAction( WIDGET_EVENT_SCROLL_DOWN_RELEASE ).Set( new( TAG_SWF ) idWidgetActionHandler( options, WIDGET_ACTION_EVENT_STOP_REPEATER, WIDGET_EVENT_SCROLL_DOWN_RELEASE ) );
	options->AddEventAction( WIDGET_EVENT_SCROLL_UP_RELEASE ).Set( new( TAG_SWF ) idWidgetActionHandler( options, WIDGET_ACTION_EVENT_STOP_REPEATER, WIDGET_EVENT_SCROLL_UP_RELEASE ) );
	options->AddEventAction( WIDGET_EVENT_SCROLL_DOWN_LSTICK ).Set( new( TAG_SWF ) idWidgetActionHandler( options, WIDGET_ACTION_EVENT_SCROLL_DOWN_START_REPEATER, WIDGET_EVENT_SCROLL_DOWN_LSTICK ) );
	options->AddEventAction( WIDGET_EVENT_SCROLL_UP_LSTICK ).Set( new( TAG_SWF ) idWidgetActionHandler( options, WIDGET_ACTION_EVENT_SCROLL_UP_START_REPEATER, WIDGET_EVENT_SCROLL_UP_LSTICK ) );
	options->AddEventAction( WIDGET_EVENT_SCROLL_DOWN_LSTICK_RELEASE ).Set( new( TAG_SWF ) idWidgetActionHandler( options, WIDGET_ACTION_EVENT_STOP_REPEATER, WIDGET_EVENT_SCROLL_DOWN_LSTICK_RELEASE ) );
	options->AddEventAction( WIDGET_EVENT_SCROLL_UP_LSTICK_RELEASE ).Set( new( TAG_SWF ) idWidgetActionHandler( options, WIDGET_ACTION_EVENT_STOP_REPEATER, WIDGET_EVENT_SCROLL_UP_LSTICK_RELEASE ) );
}

/*
========================
idMenuScreen_Shell_SystemOptions::Update
========================
*/
void idMenuScreen_Shell_SystemOptions::Update()
{

	if( menuData != NULL )
	{
		idMenuWidget_CommandBar* cmdBar = menuData->GetCmdBar();
		if( cmdBar != NULL )
		{
			cmdBar->ClearAllButtons();
			idMenuWidget_CommandBar::buttonInfo_t* buttonInfo;
			buttonInfo = cmdBar->GetButton( idMenuWidget_CommandBar::BUTTON_JOY2 );
			if( menuData->GetPlatform() != 2 )
			{
				buttonInfo->label = "#str_00395";
			}
			buttonInfo->action.Set( WIDGET_ACTION_GO_BACK );

			buttonInfo = cmdBar->GetButton( idMenuWidget_CommandBar::BUTTON_JOY1 );
			buttonInfo->action.Set( WIDGET_ACTION_PRESS_FOCUSED );
		}
	}

	idSWFScriptObject& root = GetSWFObject()->GetRootObject();
	if( BindSprite( root ) )
	{
		idSWFTextInstance* heading = GetSprite()->GetScriptObject()->GetNestedText( "info", "txtHeading" );
		if( heading != NULL )
		{
			heading->SetText( "#str_00183" );	// FULLSCREEN
			heading->SetStrokeInfo( true, 0.75f, 1.75f );
		}

		idSWFSpriteInstance* gradient = GetSprite()->GetScriptObject()->GetNestedSprite( "info", "gradient" );
		if( gradient != NULL && heading != NULL )
		{
			gradient->SetXPos( heading->GetTextLength() );
		}
	}

	if( btnBack != NULL )
	{
		btnBack->BindSprite( root );
	}

	idMenuScreen::Update();
}

/*
========================
idMenuScreen_Shell_SystemOptions::ShowScreen
========================
*/
void idMenuScreen_Shell_SystemOptions::ShowScreen( const mainMenuTransition_t transitionType )
{

	systemData.LoadData();

	// ---- WP-J3: the grain's bar greyed out while r_useFilmicPostFX is 0, as the System Options panel's is: its arrows
	// hidden ( SetDisabled ), its help line saying why, and its steps ignored in AdjustField ( a button's disabled state
	// would not stop the field's adjust actions, which the widget runs in every state ) ----
	if( options != NULL )
	{
		for( int i = 0; i < options->GetChildren().Num(); i++ )
		{
			idMenuWidget& child = options->GetChildByIndex( i );
			if( child.GetDataSourceFieldIndex() == idMenuDataSource_SystemSettings::SYSTEM_FIELD_FILM_GRAIN )
			{
				idMenuWidget_ControlButton& grain = static_cast< idMenuWidget_ControlButton& >( child );	// made as one in Initialize
				grain.SetDisabled( !r_useFilmicPostFX.GetBool() );
				grain.SetDescription( r_useFilmicPostFX.GetBool() ? FILM_GRAIN_HELP : FILM_GRAIN_OFF_HELP );
			}
		}
	}
	// ---- END WP-J3 ----

	idMenuScreen::ShowScreen( transitionType );
}

/*
========================
idMenuScreen_Shell_SystemOptions::HideScreen
========================
*/
void idMenuScreen_Shell_SystemOptions::HideScreen( const mainMenuTransition_t transitionType )
{

	if( systemData.IsRestartRequired() )
	{
		class idSWFScriptFunction_Restart : public idSWFScriptFunction_RefCounted
		{
		public:
			idSWFScriptFunction_Restart( gameDialogMessages_t _msg, bool _restart )
			{
				msg = _msg;
				restart = _restart;
			}
			idSWFScriptVar Call( idSWFScriptObject* thisObject, const idSWFParmList& parms )
			{
				common->Dialog().ClearDialog( msg );
				if( restart )
				{
					// DG: Sys_ReLaunch() doesn't need any options anymore
					//     (the old way would have been unnecessarily painful on POSIX systems)
					Sys_ReLaunch();
					// DG end
				}
				return idSWFScriptVar();
			}
		private:
			gameDialogMessages_t msg;
			bool restart;
		};
		idStaticList<idSWFScriptFunction*, 4> callbacks;
		idStaticList<idStrId, 4> optionText;
		callbacks.Append( new idSWFScriptFunction_Restart( GDM_GAME_RESTART_REQUIRED, false ) );
		callbacks.Append( new idSWFScriptFunction_Restart( GDM_GAME_RESTART_REQUIRED, true ) );
		optionText.Append( idStrId( "#str_00100113" ) ); // Continue
		optionText.Append( idStrId( "#str_02487" ) ); // Restart Now
		common->Dialog().AddDynamicDialog( GDM_GAME_RESTART_REQUIRED, callbacks, optionText, true, idStr() );
	}

	if( systemData.IsDataChanged() )
	{
		systemData.CommitData();
	}

	idMenuScreen::HideScreen( transitionType );
}

/*
========================
idMenuScreen_Shell_SystemOptions::HandleAction h
========================
*/
bool idMenuScreen_Shell_SystemOptions::HandleAction( idWidgetAction& action, const idWidgetEvent& event, idMenuWidget* widget, bool forceHandled )
{

	if( menuData == NULL )
	{
		return true;
	}

	if( menuData->ActiveScreen() != SHELL_AREA_SYSTEM_OPTIONS )
	{
		return false;
	}

	widgetAction_t actionType = action.GetType();
	const idSWFParmList& parms = action.GetParms();

	switch( actionType )
	{
		case WIDGET_ACTION_GO_BACK:
		{
			if( menuData != NULL )
			{
				menuData->SetNextScreen( SHELL_AREA_SETTINGS, MENU_TRANSITION_SIMPLE );
			}
			return true;
		}
		case WIDGET_ACTION_ADJUST_FIELD:
			if( widget->GetDataSourceFieldIndex() == idMenuDataSource_SystemSettings::SYSTEM_FIELD_FULLSCREEN )
			{
				menuData->SetNextScreen( SHELL_AREA_RESOLUTION, MENU_TRANSITION_SIMPLE );
				return true;
			}
			break;
		case WIDGET_ACTION_COMMAND:
		{

			if( options == NULL )
			{
				return true;
			}

			int selectionIndex = options->GetFocusIndex();
			if( parms.Num() > 0 )
			{
				selectionIndex = parms[0].ToInteger();
			}

			if( options && selectionIndex != options->GetFocusIndex() )
			{
				options->SetViewIndex( options->GetViewOffset() + selectionIndex );
				options->SetFocusIndex( selectionIndex );
			}

			switch( parms[0].ToInteger() )
			{
				case idMenuDataSource_SystemSettings::SYSTEM_FIELD_FULLSCREEN:
				{
					menuData->SetNextScreen( SHELL_AREA_RESOLUTION, MENU_TRANSITION_SIMPLE );
					return true;
				}
				default:
				{
					systemData.AdjustField( parms[0].ToInteger(), 1 );
					options->Update();
				}
			}

			return true;
		}
		case WIDGET_ACTION_START_REPEATER:
		{

			if( options == NULL )
			{
				return true;
			}

			if( parms.Num() == 4 )
			{
				int selectionIndex = parms[3].ToInteger();
				if( selectionIndex != options->GetFocusIndex() )
				{
					options->SetViewIndex( options->GetViewOffset() + selectionIndex );
					options->SetFocusIndex( selectionIndex );
				}
			}
			break;
		}
	}

	return idMenuWidget::HandleAction( action, event, widget, forceHandled );
}

/////////////////////////////////
// SCREEN SETTINGS
/////////////////////////////////

/*
========================
idMenuScreen_Shell_SystemOptions::idMenuDataSource_SystemSettings::idMenuDataSource_SystemSettings
========================
*/
idMenuScreen_Shell_SystemOptions::idMenuDataSource_SystemSettings::idMenuDataSource_SystemSettings()
{
}

/*
========================
idMenuScreen_Shell_SystemOptions::idMenuDataSource_SystemSettings::LoadData
========================
*/
void idMenuScreen_Shell_SystemOptions::idMenuDataSource_SystemSettings::LoadData()
{
	originalRenderAPI = r_graphicsAPI.GetString();
	originalFramerate = com_engineHz.GetInteger();
	originalAntialias = r_antiAliasing.GetInteger();
	originalVsync = r_swapInterval.GetInteger();
	originalBrightness = r_exposure.GetFloat();
	originalVolume = s_volume_dB.GetFloat();
	originalViewDistance = r_viewDistance.GetFloat();
	originalDistanceCull = r_distanceCull.GetBool();
	// RB begin
	originalRenderMode = r_renderMode.GetInteger();
	originalAmbientBrightness = r_forceAmbient.GetFloat();
	originalSSAO = r_useSSAO.GetInteger();
	originalBloodReflections = r_useSSR.GetInteger();
	originalFilmGrain = r_filmGrain.GetFloat();		// WP-J3
	originalCRTPostFX = r_useCRTPostFX.GetInteger();
	// RB end
	originalBloomGlow = r_bloomGlow.GetFloat();
	originalBloomGlowTail = r_bloomGlowTail.GetFloat();

	const int fullscreen = r_fullscreen.GetInteger();
	if( fullscreen > 0 )
	{
		R_GetModeListForDisplay( fullscreen - 1, modeList );
	}
	else
	{
		modeList.Clear();
	}
}

/*
========================
idMenuScreen_Shell_SystemOptions::idMenuDataSource_SystemSettings::IsRestartRequired
========================
*/
bool idMenuScreen_Shell_SystemOptions::idMenuDataSource_SystemSettings::IsRestartRequired() const
{
	/*
	if( originalAntialias != r_antiAliasing.GetInteger() )
	{
		return true;
	}
	*/

	if( idStr::Icmp( r_graphicsAPI.GetString(), originalRenderAPI ) != 0 )
	{
		return true;
	}

	if( originalFramerate != com_engineHz.GetInteger() )
	{
		return true;
	}

	return false;
}

/*
========================
idMenuScreen_Shell_SystemOptions::idMenuDataSource_SystemSettings::CommitData
========================
*/
void idMenuScreen_Shell_SystemOptions::idMenuDataSource_SystemSettings::CommitData()
{
	cvarSystem->SetModifiedFlags( CVAR_ARCHIVE );
}

/*
========================
AdjustOption
Given a current value in an array of possible values, returns the next n value
========================
*/
int AdjustOption( int currentValue, const int values[], int numValues, int adjustment )
{
	int index = 0;
	for( int i = 0; i < numValues; i++ )
	{
		if( currentValue == values[i] )
		{
			index = i;
			break;
		}
	}
	index += adjustment;
	while( index < 0 )
	{
		index += numValues;
	}
	index %= numValues;
	return values[index];
}

/*
========================
LinearAdjust
Linearly converts a float from one scale to another
========================
*/
float LinearAdjust( float input, float currentMin, float currentMax, float desiredMin, float desiredMax )
{
	return ( ( input - currentMin ) / ( currentMax - currentMin ) ) * ( desiredMax - desiredMin ) + desiredMin;
}

/*
========================
idMenuScreen_Shell_SystemOptions::idMenuDataSource_SystemSettings::AdjustField
========================
*/
void idMenuScreen_Shell_SystemOptions::idMenuDataSource_SystemSettings::AdjustField( const int fieldIndex, const int adjustAmount )
{
	switch( fieldIndex )
	{
#ifdef _WIN32
		case SYSTEM_FIELD_RENDERAPI:
		{
			static const int numValues = 2;
			static const int values[numValues] = { 0, 1 };
			int option = 0;

			if( !idStr::Icmp( r_graphicsAPI.GetString(), "vulkan" ) )
			{
				option = 1;
			}
			else
			{
				option = 0;
			}

			option = AdjustOption( option, values, numValues, adjustAmount );

			if( option == 1 )
			{
				r_graphicsAPI.SetString( "vulkan" );
			}
			else
			{
				r_graphicsAPI.SetString( "dx12" );
			}
			break;
		}
#endif

		case SYSTEM_FIELD_FRAMERATE:
		{
			static const int numValues = 2;
			static const int values[numValues] = { 60, 120 };
			com_engineHz.SetInteger( AdjustOption( com_engineHz.GetInteger(), values, numValues, adjustAmount ) );
			break;
		}
		case SYSTEM_FIELD_VSYNC:
		{
			static const int numValues = 3;
			static const int values[numValues] = { 0, 1, 2 };
			r_swapInterval.SetInteger( AdjustOption( r_swapInterval.GetInteger(), values, numValues, adjustAmount ) );
			break;
		}
		case SYSTEM_FIELD_ANTIALIASING:
		{
			// ---- TRACK J ( WP-J32 ): SMAA removed ( the owner's word, plan row 367 ). The list is what works now: TAA. Off
			// stays the value 0, set from the console, as in the System Options panel. When supersampling is built, the
			// owner's list goes here in his order: ANTI_ALIASING_SSAA_TAA ( "Yes" ), ANTI_ALIASING_SSAA, ANTI_ALIASING_TAA ----
#if ID_MSAA
			static const int numValues = 3;
			static const int values[numValues] =
			{
				ANTI_ALIASING_TAA,
				ANTI_ALIASING_MSAA_2X,
				ANTI_ALIASING_MSAA_4X,
			};
#else
			static const int numValues = 1;
			static const int values[numValues] =
			{
				ANTI_ALIASING_TAA,
			};
#endif
			// ---- END TRACK J ----

			r_antiAliasing.SetInteger( AdjustOption( r_antiAliasing.GetInteger(), values, numValues, adjustAmount ) );
			break;
		}
		// RB begin
		case SYSTEM_FIELD_RENDERMODE:
		{
			static const int numValues = 10;
			static const int values[numValues] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
			r_renderMode.SetInteger( AdjustOption( r_renderMode.GetInteger(), values, numValues, adjustAmount ) );
			break;
		}
		case SYSTEM_FIELD_FILM_GRAIN:
		{
			// WP-J3: whole notches of 0.001, as FilmGrainNotch reads them; none while the bar is greyed out ( ShowScreen )
			if( !r_useFilmicPostFX.GetBool() )
			{
				break;
			}
			const int adjusted = idMath::ClampInt( 0, 100, FilmGrainNotch() + adjustAmount );
			r_filmGrain.SetFloat( ( float )adjusted / 1000.0f );
			break;
		}
		case SYSTEM_FIELD_CRT_POSTFX:
		{
			static const int numValues = 4;
			static const int values[numValues] = { 0, 1, 2, 3 };
			r_useCRTPostFX.SetInteger( AdjustOption( r_useCRTPostFX.GetInteger(), values, numValues, adjustAmount ) );
			break;
		}
		/*
		RB: this should be the texture quality field
		case SYSTEM_FIELD_LODBIAS:
		{
			const float percent = LinearAdjust( r_lodBias.GetFloat(), -1.0f, 1.0f, 0.0f, 100.0f );
			const float adjusted = percent + ( float )adjustAmount * 5.0f;
			const float clamped = idMath::ClampFloat( 0.0f, 100.0f, adjusted );
			r_lodBias.SetFloat( LinearAdjust( clamped, 0.0f, 100.0f, -1.0f, 1.0f ) );
			break;
		}*/
		case SYSTEM_FIELD_SSAO:
		{
			static const int numValues = 2;
			static const int values[numValues] = { 0, 1 };
			r_useSSAO.SetInteger( AdjustOption( r_useSSAO.GetInteger(), values, numValues, adjustAmount ) );
			break;
		}
		case SYSTEM_FIELD_BLOOD_REFLECTIONS:
		{
			static const int numValues = 2;
			static const int values[numValues] = { 0, 1 };
			r_useSSR.SetInteger( AdjustOption( r_useSSR.GetInteger(), values, numValues, adjustAmount ) );
			break;
		}
		case SYSTEM_FIELD_AMBIENT_BRIGHTNESS:
		{
			const float percent = LinearAdjust( r_forceAmbient.GetFloat(), 0.0f, 1.0f, 0.0f, 100.0f );
			const float adjusted = percent + ( float )adjustAmount;
			const float clamped = idMath::ClampFloat( 0.0f, 100.0f, adjusted );

			r_forceAmbient.SetFloat( LinearAdjust( clamped, 0.0f, 100.0f, 0.0f, 1.0f ) );
			break;
		}
		// RB end
		case SYSTEM_FIELD_BLOOM_STRENGTH:
		{
			const int adjusted = idMath::ClampInt( 0, 100, BloomStrengthNotch() + adjustAmount );
			// archived: the bar's place is saved on leaving the screen
			r_bloomGlow.SetFloat( ( BLOOM_GLOW_PER_NOTCH * ( float )adjusted ) / 100.0f );
			break;
		}
		case SYSTEM_FIELD_BLOOM_TAIL:
		{
			const int adjusted = idMath::ClampInt( 0, 100, BloomTailNotch() + adjustAmount );
			r_bloomGlowTail.SetFloat( ( BLOOM_TAIL_AT_NOTCH_0 + BLOOM_TAIL_PER_NOTCH * ( float )adjusted ) / 100.0f );
			break;
		}
		case SYSTEM_FIELD_BRIGHTNESS:
		{
			const float percent = LinearAdjust( r_exposure.GetFloat(), 0.0f, 1.0f, 0.0f, 100.0f );
			const float adjusted = percent + ( float )adjustAmount;
			const float clamped = idMath::ClampFloat( 0.0f, 100.0f, adjusted );

			r_exposure.SetFloat( LinearAdjust( clamped, 0.0f, 100.0f, 0.0f, 1.0f ) ); // RB
			r_lightScale.SetFloat( LinearAdjust( clamped, 0.0f, 100.0f, 2.0f, 4.0f ) );
			break;
		}
		case SYSTEM_FIELD_VIEWDISTANCE:
		{
			//puncho - view distance ( P2 review, R7.2 ): whole notches of 645.12 units, 1024 at notch 0 to 65536 at notch 100.
			// A step always leaves the distance cull on, the top notch too ( it cuts at 65536, and authored cull keys keep
			// working ); an archived r_distanceCull 0 is the stock image and shows as the top notch until the slider is stepped
			const int notch = r_distanceCull.GetBool() ? idMath::Ftoi( LinearAdjust( r_viewDistance.GetFloat(), 1024.0f, 65536.0f, 0.0f, 100.0f ) + 0.5f ) : 100;
			const int adjusted = idMath::ClampInt( 0, 100, notch + adjustAmount );
			r_viewDistance.SetFloat( LinearAdjust( ( float )adjusted, 0.0f, 100.0f, 1024.0f, 65536.0f ) );
			r_distanceCull.SetBool( true );
			break;
		}
		case SYSTEM_FIELD_VOLUME:
		{
			const float percent = 100.0f * Square( 1.0f - ( s_volume_dB.GetFloat() / DB_SILENCE ) );
			const float adjusted = percent + ( float )adjustAmount;
			const float clamped = idMath::ClampFloat( 0.0f, 100.0f, adjusted );
			s_volume_dB.SetFloat( DB_SILENCE - ( idMath::Sqrt( clamped / 100.0f ) * DB_SILENCE ) );
			break;
		}
	}
	cvarSystem->ClearModifiedFlags( CVAR_ARCHIVE );
}

/*
========================
idMenuScreen_Shell_SystemOptions::idMenuDataSource_SystemSettings::GetField
========================
*/
idSWFScriptVar idMenuScreen_Shell_SystemOptions::idMenuDataSource_SystemSettings::GetField( const int fieldIndex ) const
{
	switch( fieldIndex )
	{
#ifdef _WIN32
		case SYSTEM_FIELD_RENDERAPI:
		{
			if( !idStr::Icmp( r_graphicsAPI.GetString(), "vulkan" ) )
			{
				return "Vulkan";
			}
			else
			{
				return "DirectX 12";
			}
		}
#endif

		case SYSTEM_FIELD_FULLSCREEN:
		{
			const int fullscreen = r_fullscreen.GetInteger();
			const int vidmode = r_vidMode.GetInteger();
			if( fullscreen == 0 )
			{
				return "#str_swf_disabled";
			}
			// SRS - Added support for displaying borderless modes
			else if( fullscreen == -1 )
			{
				return "Borderless Window";
			}
			else if( fullscreen == -2 )
			{
				return "Borderless Fullscreen";
			}
			// SRS end
			if( fullscreen < 0 || vidmode < 0 || vidmode >= modeList.Num() )
			{
				return "???";
			}
			if( modeList[vidmode].displayHz == 60 )
			{
				return va( "%4i x %4i", modeList[vidmode].width, modeList[vidmode].height );
			}
			else
			{
				return va( "%4i x %4i @ %dhz", modeList[vidmode].width, modeList[vidmode].height, modeList[vidmode].displayHz );
			}
		}

		case SYSTEM_FIELD_FRAMERATE:
			return va( "%d FPS", com_engineHz.GetInteger() );

		case SYSTEM_FIELD_VSYNC:
			if( r_swapInterval.GetInteger() == 1 )
			{
				return "#str_swf_smart";
			}
			else if( r_swapInterval.GetInteger() == 2 )
			{
				return "#str_swf_enabled";
			}
			else
			{
				return "#str_swf_disabled";
			}

		case SYSTEM_FIELD_ANTIALIASING:
		{
			// ---- TRACK J ( WP-J32 ): SMAA removed ( plan row 367 ). 0 is set from the console; 1 ( SSAA ) and 3 ( Yes ) are
			// not built yet and run as 0 and 2. When supersampling is built, 1 reads "SSAA" and 3 "Yes" ----
#if ID_MSAA
			static const int numValues = 6;
			static const char* values[numValues] =
			{
				"Off ( console )",
				"Off ( SSAA not built )",
				"TAA",
				"TAA ( SSAA not built )",
				"MSAA 2X",
				"MSAA 4X",
			};

			compile_time_assert( numValues == ( ANTI_ALIASING_MSAA_4X + 1 ) );
#else
			static const int numValues = 4;
			static const char* values[numValues] =
			{
				"Off ( console )",
				"Off ( SSAA not built )",
				"TAA",
				"TAA ( SSAA not built )",
			};

			compile_time_assert( numValues == ( ANTI_ALIASING_SSAA_TAA + 1 ) );
#endif
			// ---- END TRACK J ----

			return values[ r_antiAliasing.GetInteger() ];
		}
		case SYSTEM_FIELD_RENDERMODE:
		{
			static const int numValues = 10;
			static const char* values[numValues] =
			{
				"Doom 3",
				"2-bit",
				"2-bit Hi",
				"Commodore 64",
				"Commodore 64 Hi",
				"Amstrad CPC 6128",
				"Amstrad CPC 6128 Hi",
				"Sega Genesis",
				"Sega Genesis Highres",
				"Sony PSX",
			};

			compile_time_assert( numValues == ( RENDERMODE_PSX + 1 ) );

			return values[ r_renderMode.GetInteger() ];
		}
		case SYSTEM_FIELD_FILM_GRAIN:
			return ( float )FilmGrainNotch();		// WP-J3

		case SYSTEM_FIELD_CRT_POSTFX:
		{
			static const int numValues = 4;
			static const char* values[numValues] =
			{
				"#str_swf_disabled",
				"Mattias",
				"Newpixie",
				"Advanced",
			};

			return values[ r_useCRTPostFX.GetInteger() ];
		}

		//case SYSTEM_FIELD_LODBIAS:
		//	return LinearAdjust( r_lodBias.GetFloat(), -1.0f, 1.0f, 0.0f, 100.0f );

		case SYSTEM_FIELD_SSAO:
			if( r_useSSAO.GetInteger() == 1 )
			{
				return "#str_swf_enabled";
			}
			else
			{
				return "#str_swf_disabled";
			}

		case SYSTEM_FIELD_BLOOD_REFLECTIONS:
			if( r_useSSR.GetInteger() == 1 )
			{
				return "Dynamic (SSR)";
			}
			else
			{
				return "Static";
			}

		case SYSTEM_FIELD_AMBIENT_BRIGHTNESS:
			return LinearAdjust( r_forceAmbient.GetFloat(), 0.0f, 1.0f, 0.0f, 100.0f );

		case SYSTEM_FIELD_BLOOM_STRENGTH:
			return ( float )BloomStrengthNotch();

		case SYSTEM_FIELD_BLOOM_TAIL:
			return ( float )BloomTailNotch();

		case SYSTEM_FIELD_BRIGHTNESS:
			return LinearAdjust( r_exposure.GetFloat(), 0.0f, 1.0f, 0.0f, 100.0f );

		case SYSTEM_FIELD_VIEWDISTANCE:
			// R7.2: 1024 to 65536 over the notches; an archived r_distanceCull 0 shows as the top notch, whatever r_viewDistance holds
			return r_distanceCull.GetBool() ? LinearAdjust( r_viewDistance.GetFloat(), 1024.0f, 65536.0f, 0.0f, 100.0f ) : 100.0f;

		case SYSTEM_FIELD_VOLUME:
		{
			return 100.0f * Square( 1.0f - ( s_volume_dB.GetFloat() / DB_SILENCE ) );
		}
	}
	return false;
}

/*
========================
idMenuScreen_Shell_SystemOptions::idMenuDataSource_SystemSettings::IsDataChanged
========================
*/
bool idMenuScreen_Shell_SystemOptions::idMenuDataSource_SystemSettings::IsDataChanged() const
{
	if( originalViewDistance != r_viewDistance.GetFloat() || originalDistanceCull != r_distanceCull.GetBool() )
	{
		return true;
	}
	if( idStr::Icmp( r_graphicsAPI.GetString(), originalRenderAPI ) != 0 )
	{
		return true;
	}

	if( originalFramerate != com_engineHz.GetInteger() )
	{
		return true;
	}

	if( originalAntialias != r_antiAliasing.GetInteger() )
	{
		return true;
	}

	if( originalVsync != r_swapInterval.GetInteger() )
	{
		return true;
	}

	if( originalRenderMode != r_renderMode.GetInteger() )
	{
		return true;
	}

	if( originalAmbientBrightness != r_forceAmbient.GetFloat() )
	{
		return true;
	}

	if( originalSSAO != r_useSSAO.GetInteger() )
	{
		return true;
	}

	if( originalBloodReflections != r_useSSR.GetInteger() )
	{
		return true;
	}

	if( originalFilmGrain != r_filmGrain.GetFloat() )	// WP-J3
	{
		return true;
	}

	if( originalCRTPostFX != r_useCRTPostFX.GetInteger() )
	{
		return true;
	}

	if( originalBloomGlow != r_bloomGlow.GetFloat() || originalBloomGlowTail != r_bloomGlowTail.GetFloat() )
	{
		return true;
	}

	if( originalBrightness != r_exposure.GetFloat() )
	{
		return true;
	}

	if( originalVolume != s_volume_dB.GetFloat() )
	{
		return true;
	}

	return false;
}

// RB begin
void idMenuWidget_SystemOptionsList::Update()
{
	if( GetSWFObject() == NULL )
	{
		return;
	}

	idSWFScriptObject& root = GetSWFObject()->GetRootObject();

	if( !BindSprite( root ) )
	{
		return;
	}

	//idLib::Printf( "SystemOptionsList::Update( offset = %i )\n", GetViewOffset() );

	// clear old sprites and rebuild the options
	for( int childIndex = 0; childIndex < GetTotalNumberOfOptions(); ++childIndex )
	{
		idMenuWidget& child = GetChildByIndex( childIndex );

		child.ClearSprite();
	}

	for( int optionIndex = 0; optionIndex < GetNumVisibleOptions(); ++optionIndex )
	{
		if( optionIndex >= children.Num() )
		{
			// not enough children
			idSWFSpriteInstance* item = GetSprite()->GetScriptObject()->GetNestedSprite( va( "item%d", optionIndex ) );
			if( item != NULL )
			{
				item->SetVisible( false );
				continue;
			}
		}

		// account view offset and total number of options
		const int childIndex = ( GetViewOffset() + optionIndex ) % GetTotalNumberOfOptions();
		idMenuWidget& child = GetChildByIndex( childIndex );

		child.SetSpritePath( GetSpritePath(), va( "item%d", optionIndex ) );
		if( child.BindSprite( root ) )
		{
			if( optionIndex >= GetTotalNumberOfOptions() )
			{
				child.ClearSprite();
				continue;
			}

			child.Update();

			if( optionIndex == focusIndex )
			{
				child.SetState( WIDGET_STATE_SELECTING );
			}
			else
			{
				child.SetState( WIDGET_STATE_NORMAL );
			}
		}
	}

	idSWFSpriteInstance* const upSprite = GetSprite()->GetScriptObject()->GetSprite( "upIndicator" );
	if( upSprite != NULL )
	{
		upSprite->SetVisible( GetViewOffset() > 0 );
	}

	idSWFSpriteInstance* const downSprite = GetSprite()->GetScriptObject()->GetSprite( "downIndicator" );
	if( downSprite != NULL )
	{
		downSprite->SetVisible( GetViewOffset() + GetNumVisibleOptions() < GetTotalNumberOfOptions() );
	}
}

void idMenuWidget_SystemOptionsList::Scroll( const int scrollAmount, const bool wrapAround )
{
	if( GetTotalNumberOfOptions() == 0 )
	{
		return;
	}

	int newIndex, newOffset;

	// RB: always wrap around
	CalculatePositionFromIndexDelta( newIndex, newOffset, GetViewIndex(), GetViewOffset(), GetNumVisibleOptions(), GetTotalNumberOfOptions(), scrollAmount, IsWrappingAllowed(), true ); //wrapAround );

	//int oldViewIndex = GetViewIndex();
	//int oldViewOffset = GetViewOffset();
	int oldFocusIndex = GetFocusIndex();

	if( newOffset != GetViewOffset() )
	{
		SetViewOffset( newOffset );
		if( menuData != NULL )
		{
			menuData->PlaySound( GUI_SOUND_FOCUS );
		}

		// RB: HACK and I don't like it.
		// focusIndex is used here for the visible state and not for event handling.
		focusIndex = newIndex;
		Update();
		focusIndex = oldFocusIndex;
	}

	if( newIndex != GetViewIndex() )
	{
		SetViewIndex( newIndex );

		// trigger focus/unfocus sprite actions
		SetFocusIndex( newIndex );// - newOffset );
	}

	//idLib::Printf( "scroll = %i, index = %i -> %i, offset = %i -> %i, focus = %i -> %i\n", scrollAmount, oldViewIndex, newIndex, oldViewOffset, newOffset, oldFocusIndex, GetFocusIndex() );
}
// RB end

