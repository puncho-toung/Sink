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
#include "../../../d3xp/Game_local.h"	//puncho - DLE3c (R-DLE-3): SelectSpeaker reads the speaker's name through the full idEntity

#if defined( USE_SOUND_MIXER )

#include "../imgui/BFGimgui.h"	//puncho - DLE2d (R-DLE-2): the panel draws through the same ImGui as the light editor
#include "ImGuizmo.h"
#include "../../../sound/snd_energyOverrides.h"	//puncho - DLE6 (R-DLE-9): the reach and dB keys' text
#include "../../../sound/snd_audiorecord.h"

extern idCVar com_activeApp;	//puncho - DLE r2 (AXDLEB-15, -17): the focus loss the panel watches

namespace ImGuiTools
{

//puncho - DLE3c (R-DLE-3): the editable keys the baseline captures, one static table; its count is the
// header's NUM_SELECTED_KEYS
static const char* const dleEditableKeys[ 11 ] =
{
	"s_shader", "s_volume", "s_energy", "s_mindistance", "s_maxdistance",
	"s_looping", "s_omni", "s_occlusion", "s_waitfortrigger", "wait", "random"
};

// PlayShaderDirectly's channel for the audition: its own, so that neither a preview nor its stop ends the map's music,
// which a script plays on the default one ( -1 )
static const int DLE_PREVIEW_CHANNEL = -2;

static int DleEditableKeyIndex( const char* key )
{
	for( int i = 0; i < 11; i++ )
	{
		if( idStr::Icmp( dleEditableKeys[ i ], key ) == 0 )
		{
			return i;
		}
	}
	return -1;
}

static bool DleHasHandle( const dleSpeakerHandle_t& h )
{
	return h.worldEpoch != 0 || h.spawnId != 0;
}

static bool DleSameHandle( const dleSpeakerHandle_t& a, const dleSpeakerHandle_t& b )
{
	return a.worldEpoch == b.worldEpoch && a.spawnId == b.spawnId;
}

//puncho - DLE6 (R-DLE-8): no inputs: no world, no emitter, every figure 0
static void DleClearDistance( dleSpeakerDistance_t& d )
{
	d.world = NULL;
	d.emitter = NULL;
	d.legacyMinM = d.legacyMaxM = d.speakerM = d.shaderM = d.volumeDb = d.shaderDb = 0.0f;
	d.bypass = false;
	d.origin = vec3_origin;
	d.definition.Clear();
}

//puncho - DLE6 (R-DLE-9): the distance keys edited live via RefreshDistance (no voice restart);
// includes stock s_mindistance and s_maxdistance so scaling works smoothly under both Energy and Stock laws
static bool DleIsDistanceKey( const char* key )
{
	return idStr::Icmp( key, SND_ENERGY_KEY_REACH ) == 0 || idStr::Icmp( key, SND_ENERGY_KEY_DB ) == 0
		   || idStr::Icmp( key, "s_mindistance" ) == 0 || idStr::Icmp( key, "s_maxdistance" ) == 0;
}

//puncho - DLE6r2 (AXDLE6-1): DL reads a non-positive reach exactly as an absent one (SndDistance_RawValid skips it),
// and an s_volume of 0 or absent is Inherit, so a captured reach or dB the law refuses is sent back as "" (CLEAR);
// it plays the same, and the caller then puts the literal text back on the speaker's spawnArgs so a save keeps it
static const char* DleDistanceRestoreValue( const char* key, const char* value )
{
	const float v = ( float )atof( value );
	if( idStr::Icmp( key, SND_ENERGY_KEY_REACH ) == 0 && value[ 0 ] != '\0' && !( v > 0.0f && v <= FLT_MAX ) )
	{
		return "";
	}
	if( idStr::Icmp( key, SND_ENERGY_KEY_DB ) == 0 && value[ 0 ] != '\0' && !( v >= -FLT_MAX && v <= FLT_MAX ) )
	{
		return "";
	}
	if( ( idStr::Icmp( key, "s_mindistance" ) == 0 || idStr::Icmp( key, "s_maxdistance" ) == 0 ) && value[ 0 ] != '\0' )
	{
		char* endPtr = NULL;
		const float sv = strtof( value, &endPtr );
		if( endPtr == value || !( sv >= 0.0f && sv <= FLT_MAX ) )
		{
			return "";
		}
	}
	return value;
}

static int DleSoundHotkeySlot( int keyNum )
{
	static const int hotkeys[ 9 ] =
	{
		K_F, K_G, K_R, K_S, K_MOUSE1, K_LEFTARROW, K_RIGHTARROW, K_UPARROW, K_DOWNARROW
	};
	for( int i = 0; i < 9; i++ )
	{
		if( hotkeys[ i ] == keyNum )
		{
			return i;
		}
	}
	return -1;
}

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

//puncho - DLE r3 (AXDLEBR-4): the prompt's own answers, the last four actions
//puncho - DLE5 (R-DLE-7): and the prompt's Save Definition right after them
//puncho - DLE r5 (AXDLE5-4): and its Reload of an unverified table, the last action
static bool DleIsPromptAnswer( int action )
{
	return ( action >= DLE_ACTION_PROMPT_SAVE && action <= DLE_ACTION_PROMPT_SAVE_DEF ) || action == DLE_ACTION_PROMPT_RELOAD_DEF;
}

//puncho - DLE r5 (AXDLEBR3-4): the speaker this editor placed is marked on the entity itself, so the world store never
// takes it into its CREATED stream, whatever persist_lifetime or dropped it inherits; a reload or a restart spawns the
// saved block as an ordinary map entity, a new entity without the mark
static void DleMarkPlaced( idEntity* ent )
{
	if( ent->IsType( idSound::Type ) )
	{
		static_cast<idSound*>( ent )->DleMarkEditorPlaced();
	}
}

SoundEditor& SoundEditor::Instance()
{
	static SoundEditor instance;
	return instance;
}

SoundEditor::SoundEditor()
{
	sessionOpen = false;
	sessionToken = 0;
	worldEpoch = -1;
	worldGeneration = 1;	//puncho - DLE2e (R-DLE-4): the first world is generation 1, so 0 is never a world
	mapDirty = false;
	defDirty = false;
	closePending = false;
	prevCursorReleased = false;
	prevNoclip = false;
	queued.action = 0;
	queued.token = 0;
	queued.generation = 0;
	queued.target.worldEpoch = 0;
	queued.target.spawnId = 0;
	queued.arg = 0;
	queued.prompt = 0;
	queued.request = DLE_REQUEST_NONE;
	queued.requestTarget.worldEpoch = 0;
	queued.requestTarget.spawnId = 0;
	queued.value = 0.0f;	//puncho - DLE5 (R-DLE-6)
	queued.vec = vec3_origin;
	queued.vec2 = vec3_origin;
	defReachInput = 20.0f;	//puncho - DLE5 (R-DLE-6): the reach box starts at the footstep preset's metres
	//puncho - DLE6 (R-DLE-8, R-DLE-9): no readout and no allocation until an open session's tic takes them
	DleClearDistance( speakerInputs );
	memset( &speakerResult, 0, sizeof( speakerResult ) );
	memset( &definitionResult, 0, sizeof( definitionResult ) );
	speakerReadout = false;
	speakerReadoutChannel = false;
	definitionReadout = false;
	definitionDb = 0.0f;
	readoutMode = 1;
	readoutDistanceM = 0.0;
	channelHeld = false;
	channelWorld = NULL;
	channelEmitter = NULL;
	channelId = 0;
	speakerReachInput = 20.0f;
	speakerDbInput = 0.0f;
	dispatchFrame = -1;
	hadAppFocus = true;
	holds.Clear();
	browserSelected = -1;
	memset( browserFilter, 0, sizeof( browserFilter ) );
	placeLoop = true;
	selected.worldEpoch = 0;
	selected.spawnId = 0;
	selectedReadOnly = false;
	selectedProvisional = false;
	selectedOrigin = vec3_origin;
	selectedWasPlaying = false;
	selectedWasTimerOn = false;
	selectedShaderFlags = 0;
	selectedDraftOrigin = vec3_origin;
	locatorValid = false;
	locatorOrdinal = -1;
	locatorMap = NULL;
	locatorDiskOrigin = vec3_origin;
	locatorBaseValid = false;
	locatorBaseLength = 0;
	locatorBaseCRC = 0;
	locatorEntityCount = 0;
	reconcilePending = false;
	commit.append = false;
	commit.ordinal = -1;
	commit.fromOrigin = vec3_origin;
	commitSpeaker.worldEpoch = 0;
	commitSpeaker.spawnId = 0;
	commitGeneration = 0;
	commitUnverified = false;
	commitLeftPending = false;
	commitShaderPresent = false;
	commitLoopPresent = false;
	mapEdited = false;	//puncho - DLE r4 (DR-611)
	commitWrittenLength = 0;
	commitWrittenCRC = 0;
	sourceValid = false;	//puncho - DLE r4 (AXDLEB-4): LoadMap's RecordLevelSource sets the identity
	sourceWritten = false;
	sourceReparsed = false;
	sourceLength = 0;
	sourceCRC = 0;
	closePrompt = false;
	request = DLE_REQUEST_NONE;
	requestTarget.worldEpoch = 0;
	requestTarget.spawnId = 0;
	promptSerial = 0;
	speakerListCount = 0;
	speakerListTotal = 0;
	memset( speakerFilter, 0, sizeof( speakerFilter ) );
	speakerListAutoPending = false;
	selectedIsPlaying = false;
	selectedIsTimerOn = false;
	syncedSpeaker.worldEpoch = 0;
	syncedSpeaker.spawnId = 0;
	forceInputSync = true;
	speakerOriginInput = vec3_origin;
	speakerMinDistInput = 0.0f;
	speakerMaxDistInput = 0.0f;
	speakerWaitInput = 0.0f;
	speakerRandomInput = 0.0f;
	curveCacheValid = false;
	curveCacheMode = -1;
	curveCacheBypass = false;
	curveCacheMaxRangeM = 0.0f;
	curveCacheNearM = 0.0;
	curveCacheReachM = 0.0;
	curveCacheLegacyMinM = 0.0;
	curveCacheLegacyMaxM = 0.0;
	memset( curveCacheActiveDb, 0, sizeof( curveCacheActiveDb ) );
	memset( curveCacheOtherDb, 0, sizeof( curveCacheOtherDb ) );
	showWorldDebug = true;
	showRangeSpheres = true;
	memset( recordTag, 0, sizeof( recordTag ) );
	recordApplyMaster = true;
	recordPending = 0;
	selectedBound = false;
	gizmoOp = 0;
	gizmoTranslateSnap = 0.0f;
	gizmoDragging = false;
	gizmoWasUsing = false;
	gizmoMovedDuringDrag = false;
	gizmoStartOrigin = vec3_origin;
	gizmoDragOrigin = vec3_origin;
	gizmoBaseScaleM = 20.0f;
	gizmoDragPreviewM = 20.0f;
	gizmoLastSentScaleM = -1.0f;
	flyGrabMode = false;
	dragOriginPending = false;
	dragOriginValue = vec3_origin;
	dragScalePending = false;
	dragScaleValue = 0.0f;
	dragScaleQuiet = true;
	dragToken = 0;
	dragGeneration = 0;
	dragTarget.worldEpoch = 0;
	dragTarget.spawnId = 0;
	memset( hotkeyLatched, 0, sizeof( hotkeyLatched ) );
	memset( hotkeySwallowed, 0, sizeof( hotkeySwallowed ) );
}

void SoundEditor::ClearDragState()
{
	gizmoDragging = false;
	gizmoWasUsing = false;
	gizmoMovedDuringDrag = false;
	gizmoLastSentScaleM = -1.0f;
	dragOriginPending = false;
	dragScalePending = false;
	dragScaleKey.Clear();
	// Clear ImGuizmo's internal mbUsing flag so interrupting a drag never locks out LightEditor (ID 0)
	if( ImGuiHook::IsInitialized() )
	{
		ImGuizmo::Enable( false );
		ImGuizmo::Enable( true );
	}
}

//puncho - DLE2a (R-DLE-2): the guarded open and the close, normal or forced; 2b's toggle, 2c's switch,
// the window X and the 2e/2f/2g forced exits all come through here
ESoundCloseResult SoundEditor::SetSessionOpen( bool open, bool forced, int closeRequest )
{
	if( open )
	{
		//puncho - DLE2a (R-DLE-2): guarded open; a live session is never reset, so a stray toggle-on or a
		// double open cannot drop a draft
		if( sessionOpen )
		{
			return SOUND_CLOSED;
		}

		// a clean session: a new identity, the epoch it was opened in, no selection, no dirty scope,
		// no pending close, no queued command, no cache of an earlier world
		//puncho - DLE r3 (AXDLEB-9): but a record an earlier session left pending is the map's, not the session's: it is
		// kept, so the panel offers its Retry, and Abandon must be asked again before this session closes over it
		sessionOpen = true;
		sessionToken++;
		worldEpoch = worldGeneration;
		mapDirty = false;
		defDirty = false;
		closePending = false;
		saveMessage.Clear();
		if( !reconcilePending )
		{
			lastSavePath.Clear();
		}
		commitLeftPending = false;
		closePrompt = false;
		request = DLE_REQUEST_NONE;
		promptSerial++;
		dispatchFrame = -1;
		hadAppFocus = true;
		ClearSessionCaches();
		flyGrabMode = false;
		recordPending = 0;
		ClearDragState();
		memset( hotkeyLatched, 0, sizeof( hotkeyLatched ) );
		memset( hotkeySwallowed, 0, sizeof( hotkeySwallowed ) );
		speakerListAutoPending = true;
		forceInputSync = true;

		//puncho - DLE r2 (AXDLEB-17): the cursor release found, restored on close; the panel takes the cursor on
		// entry (AXDLES4-1), so the first click reaches ImGui
		prevCursorReleased = ReleaseToolMouseState();
		SetReleaseToolMouse( true );

		//puncho - DLE3a (R-DLE-1): the one name snapshot on panel open, after the clean session is set up
		BrowserOpen();
		return SOUND_CLOSED;
	}

	if( !sessionOpen )
	{
		return SOUND_CLOSED;	// idempotent: closing a closed session changes nothing
	}

	//puncho - DLE r2 (AXDLEB-16): an ordinary close with an unsaved draft remembers what it was for and asks; the
	// session, the drafts, the tool and the latches stay exactly as they were until the prompt resolves or cancels
	//puncho - DLE r3 (AXDLEB-9): a pending record Abandon left pending no longer asks (SessionDirty)
	if( SessionDirty() && !forced )
	{
		closePrompt = true;
		promptSerial++;
		ClearDragState();
		if( flyGrabMode || ImGuiHook::RightMouseActive() )
		{
			flyGrabMode = false;
			SetReleaseToolMouse( true );
			ImGuiHook::ResetInputLatches();
		}
		if( closeRequest != DLE_REQUEST_NONE )
		{
			request = closeRequest;
			requestTarget.worldEpoch = 0;
			requestTarget.spawnId = 0;
			requestName.Clear();
		}
		return SOUND_CANCELLED;
	}

	//puncho - DLE r2 (AXDLEB-6): a forced close rolls the draft back while the world's epoch still resolves its
	// speaker (its callers retire the world after it), gives up a pending in-memory reconcile (the file keeps the
	// speaker) and drops every held save: their world is ending
	//puncho - DLE r3 (AXDLEB-9): it no longer gives the record up: the record gets one reconcile in this world, and if
	// that fails it stays, holding gameplay saves until a reconcile succeeds or the map reloads
	const bool discarded = mapDirty || defDirty;
	if( forced )
	{
		//puncho - DLE6r2 (AXDLE6-1): the forced close's discard goes on although a refused reach or dB stays where it is
		DiscardDraft( true );
		SettlePendingCommit();
		//puncho - DLE5 (R-DLE-4): the definition draft too: DL's rows take the committed table again
		idStr defWhy;
		DiscardDefinitionDraft( true, defWhy );
		const int dropped = holds.Invalidate();
		if( dropped > 0 )
		{
			common->Printf( "SoundEditor: %d held save(s) dropped by the forced close; their slots are untouched\n", dropped );
		}
	}
	else
	{
		//puncho - DLE r2 (AXDLEB-7): an ordinary clean close releases this world's held saves
		PostResolvedSaves();
	}

	sessionOpen = false;
	mapDirty = false;
	defDirty = false;
	closePending = false;
	closePrompt = false;
	request = DLE_REQUEST_NONE;
	promptSerial++;
	flyGrabMode = false;
	recordPending = 0;
	ClearDragState();
	memset( hotkeyLatched, 0, sizeof( hotkeyLatched ) );
	memset( hotkeySwallowed, 0, sizeof( hotkeySwallowed ) );
	ClearSessionCaches();

	// Stop any active shader audition preview on editor close
	if( soundSystem != NULL )
	{
		idSoundWorld* sw = soundSystem->GetPlayingSoundWorld();
		if( sw != NULL )
		{
			sw->PlayShaderDirectly( NULL, DLE_PREVIEW_CHANNEL );
		}
		soundSystem->SetUserMute( false );	// its box is in this editor alone
	}
	sndAudioRecordStatus_t recording;
	SndAudioRecord_GetStatus( recording );
	if( recording.active )
	{
		common->Printf( "SoundEditor: the recording to %s goes on; s_recordAudio stop ends it\n", recording.path );
	}

	//puncho - DLE r2 (AXDLEB-17): the cursor the session found, and no held button or key left behind
	SetReleaseToolMouse( prevCursorReleased );
	prevCursorReleased = false;
	ImGuiHook::ResetInputLatches();

	return discarded ? SOUND_FORCED : SOUND_CLOSED;
}

bool SoundEditor::IsSessionOpen() const
{
	return sessionOpen;
}

bool SoundEditor::WantsViewLock() const
{
	if( !sessionOpen )
	{
		return false;
	}
	if( closePrompt || gizmoDragging )
	{
		return true;
	}
	return !flyGrabMode && ImGuiHook::IsInitialized() && ImGui::GetIO().WantTextInput;
}

bool SoundEditor::AllowsMoveWhileReleased() const
{
	if( !sessionOpen || closePrompt || gizmoDragging )
	{
		return false;
	}
	return !( ImGuiHook::IsInitialized() && ImGui::GetIO().WantTextInput );
}

bool SoundEditor::ShouldSuppressUsercmdKey( int keyNum, bool ctrlDown ) const
{
	if( !sessionOpen || closePrompt || flyGrabMode )
	{
		return false;
	}
	if( game != NULL && game->Shell_IsActive() )
	{
		return false;
	}
	const bool textInput = ImGuiHook::IsInitialized() && ImGui::GetIO().WantTextInput;
	if( textInput )
	{
		return false;
	}
	if( keyNum == K_S && ctrlDown )
	{
		return true;
	}
	const bool isArrow = ( keyNum == K_LEFTARROW || keyNum == K_RIGHTARROW || keyNum == K_UPARROW || keyNum == K_DOWNARROW );
	if( isArrow && !ImGuiHook::RightMouseActive() && !gizmoDragging && !reconcilePending
			&& DleHasHandle( selected ) && !selectedReadOnly && !selectedBound )
	{
		const bool anyItemActive = ImGuiHook::IsInitialized() && ImGui::IsAnyItemActive();
		if( !anyItemActive )
		{
			return true;
		}
	}
	return false;
}

bool SoundEditor::KeyEvent( int keyNum, bool down )
{
	const int slot = DleSoundHotkeySlot( keyNum );
	if( slot < 0 )
	{
		return false;
	}
	if( !down )
	{
		const bool swallow = hotkeySwallowed[ slot ];
		hotkeyLatched[ slot ] = false;
		hotkeySwallowed[ slot ] = false;
		return swallow;
	}

	const bool isArrow = ( keyNum == K_LEFTARROW || keyNum == K_RIGHTARROW || keyNum == K_UPARROW || keyNum == K_DOWNARROW );
	if( hotkeyLatched[ slot ] )
	{
		if( !isArrow || !hotkeySwallowed[ slot ] )
		{
			return hotkeySwallowed[ slot ];
		}
	}
	hotkeyLatched[ slot ] = true;

	if( !sessionOpen || closePrompt || ( game != NULL && game->Shell_IsActive() ) )
	{
		hotkeySwallowed[ slot ] = false;
		return false;
	}

	const bool textInput = !flyGrabMode && ImGuiHook::IsInitialized() && ImGui::GetIO().WantTextInput;
	const bool ctrlDown = idKeyInput::IsDown( K_LCTRL ) || idKeyInput::IsDown( K_RCTRL );
	const bool altDown = idKeyInput::IsDown( K_LALT ) || idKeyInput::IsDown( K_RALT );
	const bool rmbLook = ImGuiHook::RightMouseActive();

	if( keyNum == K_F )
	{
		if( textInput || ctrlDown || altDown )
		{
			hotkeySwallowed[ slot ] = false;
			return false;
		}
		flyGrabMode = !flyGrabMode;
		if( flyGrabMode )
		{
			ClearDragState();
		}
		SetReleaseToolMouse( !flyGrabMode );
		ImGuiHook::ResetInputLatches();
		hotkeySwallowed[ slot ] = true;
		return true;
	}

	if( keyNum == K_G || keyNum == K_R )
	{
		if( textInput || ctrlDown || altDown || rmbLook || gizmoDragging )
		{
			hotkeySwallowed[ slot ] = false;
			return false;
		}
		gizmoOp = ( keyNum == K_G ) ? 0 : 1;
		hotkeySwallowed[ slot ] = true;
		return true;
	}

	if( keyNum == K_S )
	{
		// Only handle Ctrl+S so bare S always passes straight through to backward WASD flight
		if( !ctrlDown || altDown || textInput )
		{
			hotkeySwallowed[ slot ] = false;
			return false;
		}
		if( !reconcilePending && mapDirty && !selectedReadOnly )
		{
			QueueAction( DLE_ACTION_SAVE_MAP, 0, NULL, NULL );
		}
		else if( !reconcilePending && ( defDirty || DefinitionUnverified() ) )
		{
			QueueDefinition( DLE_ACTION_DEF_SAVE, "", 0.0f );	// with both unsaved, a second Ctrl+S
		}
		hotkeySwallowed[ slot ] = true;
		return true;
	}

	if( keyNum == K_MOUSE1 )
	{
		// Crosshair speaker pick in grabbed Fly Mode or while holding RMB viewport look (like LightEditor)
		if( flyGrabMode || rmbLook )
		{
			QueueAction( DLE_ACTION_PICK, 0, NULL, NULL );
			hotkeySwallowed[ slot ] = true;
			return true;
		}
		hotkeySwallowed[ slot ] = false;
		return false;
	}

	if( isArrow )
	{
		const bool anyItemActive = ImGuiHook::IsInitialized() && ImGui::IsAnyItemActive();
		if( flyGrabMode || textInput || rmbLook || gizmoDragging || reconcilePending
				|| !DleHasHandle( selected ) || selectedReadOnly || selectedBound || anyItemActive )
		{
			hotkeySwallowed[ slot ] = false;
			return false;
		}
		const float step = ( gizmoTranslateSnap > 0.0f ) ? gizmoTranslateSnap : 1.0f;
		idVec3 baseOrg = dragOriginPending ? dragOriginValue : selectedDraftOrigin;
		if( altDown )
		{
			if( keyNum == K_UPARROW ) { baseOrg.z += step; }
			else if( keyNum == K_DOWNARROW ) { baseOrg.z -= step; }
		}
		else
		{
			if( keyNum == K_RIGHTARROW ) { baseOrg.x += step; }
			else if( keyNum == K_LEFTARROW ) { baseOrg.x -= step; }
			else if( keyNum == K_UPARROW ) { baseOrg.y += step; }
			else if( keyNum == K_DOWNARROW ) { baseOrg.y -= step; }
		}
		dragOriginPending = true;
		dragOriginValue = baseOrg;
		dragToken = sessionToken;
		dragGeneration = worldGeneration;
		dragTarget = selected;
		hotkeySwallowed[ slot ] = true;
		return true;
	}

	hotkeySwallowed[ slot ] = false;
	return false;
}

//puncho - DLE r2 (AXDLEB-17): the editSounds command records the local player's noclip right after the open
void SoundEditor::RecordInputLatches( bool noclip )
{
	prevNoclip = noclip;
}

bool SoundEditor::PrevNoclip() const
{
	return prevNoclip;
}

int SoundEditor::SessionToken() const
{
	return sessionToken;
}

int SoundEditor::SessionEpoch() const
{
	return worldEpoch;
}

int SoundEditor::WorldGeneration() const
{
	return worldGeneration;
}

//puncho - DLE r2 (AXDLEB-6, -7): the world's retirement, after any forced close: its held saves and queued command go,
// then the generation advances, so no handle, replay or command of the old world resolves in the new one
//puncho - DLE r3 (AXDLEB-9, AXDLEBR-1): a pending record (a closed session's too) gets its reconcile while this world
// still resolves its speaker; one still pending is dropped only by a teardown, whose next load reads the file, and a
// restart keeps it with the stale in-memory map it repopulates from
//puncho - DLE r4 (DR-611): a teardown ends the refusal of gameplay saves, a restart (the same map load) keeps it; the
// source identity stays for LoadMap to replace or keep
void SoundEditor::AdvanceWorldGeneration( bool mapReleased )
{
	SettlePendingCommit();
	if( mapReleased )
	{
		if( reconcilePending )
		{
			common->Warning( "SoundEditor: %s holds the saved speaker; the map reloads from it", lastSavePath.c_str() );
			reconcilePending = false;
			commitLeftPending = false;
			commitUnverified = false;
		}
		mapEdited = false;
	}
	else if( reconcilePending )
	{
		common->Warning( "SoundEditor: %s holds the saved speaker, but the restart repopulates the in-memory map without it: "
						 "gameplay saves are refused until the map reloads", lastSavePath.c_str() );
	}
	const int dropped = holds.Invalidate();
	if( dropped > 0 )
	{
		common->Printf( "SoundEditor: %d held save(s) dropped: the world they were asked in ended\n", dropped );
	}
	queued.action = 0;
	ClearDragState();
	worldGeneration++;
}

//puncho - DLE r4 (DR-611): the drafts only: a gameplay save after a Save Map is refused (MapEdited), not held
//puncho - DLE r5 (AXDLE5-4): and a published definition table that has not verified: until a read verifies it or a Reload
// takes the file as it is, the table playing may not be the one on disk, so the held saves wait for that too
bool SoundEditor::IsDirty() const
{
	return mapDirty || defDirty || DefinitionUnverified();
}

//puncho - DLE r4 (DR-611): SaveGame's refusal: a speaker published since the map loaded
bool SoundEditor::MapEdited() const
{
	return mapEdited;
}

//puncho - DLE r3 (AXDLEB-9, -16): the session's own close gate: Abandon leaves a record pending without blocking it
//puncho - DLE r5 (AXDLE5-4): an unverified definition table keeps the ordinary close asking too
bool SoundEditor::SessionDirty() const
{
	return mapDirty || defDirty || DefinitionUnverified() || ( reconcilePending && !commitLeftPending );
}

//puncho - DLE r3 (AXDLEB-9): the save entry's message for a held save
//puncho - DLE r4 (DR-611): only a draft holds a save now
//puncho - DLE r5 (AXDLE5-4): or a published definition table that has not verified
const char* SoundEditor::DirtyReason() const
{
	if( !mapDirty && !defDirty && DefinitionUnverified() )
	{
		return "the sound editor's published definition table to verify (Save Definition reads it again, Reload takes the file)";
	}
	return "the sound editor's unsaved draft";
}

//puncho - DLE r3 (AXDLEB-9): one reconcile of a pending record in the world it was saved in, with no baseline to advance
// (the session is closing or the world retiring); a failure keeps the record and says why
void SoundEditor::SettlePendingCommit()
{
	if( !reconcilePending || commitGeneration != worldGeneration )
	{
		return;
	}
	idStr why;
	if( CommitSavedSpeaker( why, false ) )
	{
		common->Printf( "SoundEditor: the saved speaker of %s reached the in-memory map\n", lastSavePath.c_str() );
	}
	else
	{
		common->Warning( "SoundEditor: %s", why.c_str() );
	}
}

//puncho - DLE r3 (AXDLEBR-8): the first posted hold of this world, which the frame boundary runs
int SoundEditor::FirstPostedSave() const
{
	return holds.FirstPosted( worldGeneration );
}

bool SoundEditor::IsClosePending() const
{
	return closePending;
}

//puncho - DLE r2 (AXDLEB-7): one hold per scrubbed slot and world
bool SoundEditor::DeferSave( const char* slot )
{
	return holds.Hold( slot, worldGeneration );
}

//puncho - DLE r2 (AXDLEB-7): the replay's exactly-once consumption
int SoundEditor::ConsumeHeldSave( int id, idStr& slot )
{
	return holds.Consume( id, worldGeneration, IsDirty(), slot );
}

//puncho - DLE r2 (AXDLEB-7): a replay that met a save in progress, posted again
int SoundEditor::RepostHeldSave( const char* slot )
{
	return holds.HoldPosted( slot, worldGeneration );
}

//puncho - DLE r2 (AXDLEB-7): every waiting hold of this world posted under its bounded id, once no scope is dirty;
// the replay runs it through the normal save entry outside the game tick
//puncho - DLE r3 (AXDLEBR-8): posting only marks the hold: the frame boundary after the next events and console
// commands (common_frame.cpp, DleRunPostedSaves) runs it, never the command buffer, which can be full or hold a cfg's
// later lines and its quit ahead of it
void SoundEditor::PostResolvedSaves()
{
	if( IsDirty() )
	{
		return;
	}
	int ids[ DLE_MAX_HELD_SAVES ];
	const int count = holds.Post( worldGeneration, ids, DLE_MAX_HELD_SAVES );
	for( int i = 0; i < count; i++ )
	{
		common->Printf( "SoundEditor: the held save %d is posted\n", ids[ i ] );
	}
}

//puncho - DLE r2 (AXDLEB-6): marks the open session for a forced close the next tic runs; the selection stays, so
// that close can still roll the draft back against the speaker's handle
void SoundEditor::InvalidateSession( const char* reason )
{
	if( !sessionOpen )
	{
		return;	// idempotent: already closed, or never opened
	}

	closePending = true;
	common->Warning( "SoundEditor: session invalidated, a forced close is pending: %s", reason );
}

//puncho - DLE r2 (AXDLEB-15): the queue; one command under the current session, world and selection (or the target
// given); a later queue in the same frame replaces it
void SoundEditor::QueueAction( int action, int arg, const char* text, const dleSpeakerHandle_t* target )
{
	if( !sessionOpen )
	{
		return;
	}
	queued.action = action;
	queued.token = sessionToken;
	queued.generation = worldGeneration;
	queued.target = ( target != NULL ) ? *target : selected;
	queued.arg = arg;
	queued.text = ( text != NULL ) ? text : "";
	queued.value = 0.0f;	//puncho - DLE5 (R-DLE-6): QueueDefinition sets it
	//puncho - DLE r3 (AXDLEBR-4): the prompt it is queued under, which a prompt answer must still find at dispatch
	queued.prompt = closePrompt ? promptSerial : -1;
	queued.request = request;
	queued.requestTarget = requestTarget;
}

//puncho - DLE r3 (AXDLEBR-4): Cancel forgets the request and closes the prompt under a new serial, and drops an answer
// already queued to it: a Discard or Save clicked before the Cancel never runs after it
void SoundEditor::CancelPrompt()
{
	closePrompt = false;
	request = DLE_REQUEST_NONE;
	requestTarget.worldEpoch = 0;
	requestTarget.spawnId = 0;
	requestName.Clear();
	promptSerial++;
	if( DleIsPromptAnswer( queued.action ) )
	{
		queued.action = 0;
		queued.text.Clear();
	}
}

//puncho - DLE r3 (AXDLEBR-5): a focus loss, seen at the frame boundary, the tic or the draw, whichever comes first: the
// queued command and every held button and key go, and the panel cursor comes back (the right button held for looking
// grabbed it, its release is lost with the focus, and ImGui's gate would then refuse every later click and release)
//puncho - DLE r4 (AXDLEBR-5): the platform's activation handler sets com_activeApp on each loss and regain, and Windows
// can deliver both in one event pump, which leaves it true by the time anything samples it; the cvar's change flag is the
// latch of that event (no other code reads or clears it): the first look consumes it, and a change since the last look
// counts as a loss even with the focus back (a regain alone does what the platform's own regain does: no held input)
void SoundEditor::ObserveFocus( bool focus )
{
	const bool changed = com_activeApp.IsModified();
	com_activeApp.ClearModified();
	if( !sessionOpen )
	{
		hadAppFocus = true;
		return;
	}
	if( ( hadAppFocus && !focus ) || changed )
	{
		queued.action = 0;
		queued.text.Clear();
		ClearDragState();
		flyGrabMode = false;
		memset( hotkeyLatched, 0, sizeof( hotkeyLatched ) );
		memset( hotkeySwallowed, 0, sizeof( hotkeySwallowed ) );
		ImGuiHook::ResetInputLatches();
		SetReleaseToolMouse( true );
	}
	hadAppFocus = focus;
}

//puncho - DLE3a (R-DLE-1): the chosen name the next Place or assignment uses; "" while none is chosen
const char* SoundEditor::ChosenShader() const
{
	return chosenShader.c_str();
}

//puncho - DLE r2 (AXDLEB-19): a name chosen by dle_do; FindSound( name, false ) checks it when a command uses it
void SoundEditor::ChooseShader( const char* name )
{
	chosenShader = name;
	browserSelected = browserNames.FindIndex( chosenShader );
}

//puncho - DLE3c (R-DLE-3): drop the selection: the handle 0/0, the name gone, the baseline and the draft emptied;
// DLE r2 (AXDLEB-9): a pending reconcile is not the selection's, so it stays
void SoundEditor::ClearSelection()
{
	selected.worldEpoch = 0;
	selected.spawnId = 0;
	selectedName.Clear();
	selectedReadOnly = false;
	selectedReadOnlyWhy.Clear();
	selectedProvisional = false;
	selectedBound = false;
	ClearDragState();
	for( int i = 0; i < NUM_SELECTED_KEYS; i++ )
	{
		selectedKeys[ i ].authored = false;
		selectedKeys[ i ].authoredValue.Clear();
		selectedKeys[ i ].live = false;
		selectedKeys[ i ].liveValue.Clear();
	}
	selectedOrigin = vec3_origin;
	selectedWasPlaying = false;
	selectedWasTimerOn = false;
	selectedShader.Clear();
	selectedShaderFlags = 0;
	selectedDraftOrigin = vec3_origin;
	draftKeys.Clear();
	locatorValid = false;
	locatorOrdinal = -1;
	locatorMap = NULL;
	locatorClassname.Clear();
	locatorName.Clear();
	locatorDiskOrigin = vec3_origin;
	locatorBaseValid = false;
	locatorBaseLength = 0;
	locatorBaseCRC = 0;
	locatorEntityCount = 0;
	locatorBaseWhy.Clear();
	locatorPhysical.Clear();	//puncho - DLE r5 (AXDLEBR3-2)
	//puncho - DLE6 (R-DLE-8, R-DLE-9): the readouts and the acquired allocation are the selection's
	DleClearDistance( speakerInputs );
	speakerReadout = false;
	speakerReadoutChannel = false;
	curveCacheValid = false;
	channelHeld = false;
	channelWorld = NULL;
	channelEmitter = NULL;
	channelId = 0;
	speakerMessage.Clear();
}

//puncho - DLE r2 (AXDLEB-22): the session-owned caches: the selection, the speaker rows, the browser snapshot and
// choice, the queued command; the held saves are not the session's and outlive it until their replay
void SoundEditor::ClearSessionCaches()
{
	ClearSelection();
	for( int i = 0; i < speakerListCount; i++ )
	{
		speakerListNames[ i ].Clear();
	}
	speakerListCount = 0;
	speakerListTotal = 0;
	memset( speakerFilter, 0, sizeof( speakerFilter ) );
	speakerListAutoPending = false;
	selectedIsPlaying = false;
	selectedIsTimerOn = false;
	syncedSpeaker.worldEpoch = 0;
	syncedSpeaker.spawnId = 0;
	syncedDefTarget.Clear();
	forceInputSync = true;
	speakerOriginInput = vec3_origin;
	browserNames.Clear();
	browserRows.Clear();
	browserFilterApplied.Clear();
	memset( browserFilter, 0, sizeof( browserFilter ) );
	browserSelected = -1;
	chosenShader.Clear();
	queued.action = 0;
	queued.text.Clear();
	requestTarget.worldEpoch = 0;
	requestTarget.spawnId = 0;
	requestName.Clear();
	definitionReadout = false;	//puncho - DLE6 (R-DLE-8): an old world's readout is never shown again
	readoutDefinition.Clear();
}

//puncho - DLE3c (R-DLE-3): select the handle's speaker: a dirty draft or a pending reconcile refuses, the handle must
// still resolve, and the baseline is the shared capture
bool SoundEditor::SelectSpeaker( const dleSpeakerHandle_t& h )
{
	if( mapDirty || reconcilePending )
	{
		common->Printf( "SoundEditor: an unsaved draft keeps the selection on its speaker\n" );
		return false;
	}

	idEntity* ent = gameEdit->ResolveSpeaker( h );
	if( !ent )
	{
		common->Printf( "SoundEditor: the speaker to select no longer resolves\n" );
		return false;
	}

	ClearSelection();
	selected = h;
	selectedName = ent->GetName();
	selectedProvisional = false;
	CaptureBaseline( ent, NULL );
	forceInputSync = true;
	return true;
}

//puncho - DLE r2 (AXDLEB-16): another speaker asked for while a scope is unsaved goes to the prompt, which selects it
// once every scope resolved; Cancel forgets it and keeps the current one
void SoundEditor::RequestSelect( const dleSpeakerHandle_t& h )
{
	if( DleSameHandle( h, selected ) )
	{
		return;
	}
	idEntity* ent = gameEdit->ResolveSpeaker( h );
	if( !ent )
	{
		common->Printf( "SoundEditor: the speaker to select no longer resolves\n" );
		return;
	}
	if( IsDirty() || reconcilePending )	//puncho - DLE r4 (DR-611): SelectSpeaker refuses while a record is pending
	{
		closePrompt = true;
		request = DLE_REQUEST_SELECT;
		requestTarget = h;
		requestName = ent->GetName();
		promptSerial++;	//puncho - DLE r3 (AXDLEBR-4): a new request is a new prompt
		ClearDragState();
		if( flyGrabMode || ImGuiHook::RightMouseActive() )
		{
			flyGrabMode = false;
			SetReleaseToolMouse( true );
			ImGuiHook::ResetInputLatches();
		}
		common->Printf( "SoundEditor: %s waits for the unsaved draft to be saved or discarded\n", requestName.c_str() );
		return;
	}
	SelectSpeaker( h );
}

//puncho - DLE r2 (AXDLEB-16): the request completes only once every scope is clean: a close or a switch closes the
// session through the game's close (and opens the tool asked for), a selection selects
//puncho - DLE r3 (AXDLEB-9): a record Abandon left pending no longer blocks a close or a switch (SessionDirty); a
// selection still waits for it (SelectSpeaker refuses while any record is pending)
void SoundEditor::CompleteRequest()
{
	if( SessionDirty() )
	{
		return;
	}
	const int done = request;
	const dleSpeakerHandle_t target = requestTarget;
	request = DLE_REQUEST_NONE;
	closePrompt = false;
	promptSerial++;
	requestTarget.worldEpoch = 0;
	requestTarget.spawnId = 0;
	requestName.Clear();
	if( done == DLE_REQUEST_SELECT )
	{
		SelectSpeaker( target );
	}
	else if( done != DLE_REQUEST_NONE )
	{
		SoundEditorCompleteRequest( done );
	}
}

//puncho - DLE r2 (AXDLEB-10, -13, -20): the selection's capture. The authored identity is the live speaker's own:
// its authored name (absent from the spawn keys of an unnamed block), its class and the origin it spawned from
// (the spawn keys keep it; a move changes only the physics); the loaded map, never parsed, must hold exactly one
// block of that identity (name, class and origin within 0.125, or unnamed, class and origin), else the selection
// is read-only; a placement passes its spawn dictionary as 'authored'. Then each editable key's authored and live
// state, the pose, the playback, the shader's own flags and the served base's fingerprint
void SoundEditor::CaptureBaseline( idEntity* ent, const idDict* authored )
{
	const idDict* args = gameEdit->EntityGetSpawnArgs( ent );
	const idMapFile* loaded = gameEdit->MapGetLoadedFile();
	//puncho - DLE6 (AXDLEB-10): an explicitly empty name is no name, as a block's empty or absent one is: unnamed before
	// any count (an empty name compared by name counted every unnamed block)
	const idKeyValue* nameKey = args->FindKey( "name" );
	if( nameKey != NULL && nameKey->GetValue().IsEmpty() )
	{
		nameKey = NULL;
	}
	const char* classname = args->GetString( "classname" );
	const idVec3 spawnOrigin = args->GetVector( "origin", "0 0 0" );

	const idDict* keys = authored;
	int ordinal = -1;
	selectedReadOnly = false;
	selectedReadOnlyWhy.Clear();
	if( !authored )
	{
		idBounds nearBounds( spawnOrigin );
		nearBounds.ExpandSelf( 0.125f );
		int matches = 0;
		int named = 0;
		for( int i = 0; loaded != NULL && i < loaded->GetNumEntities(); i++ )
		{
			const idDict& epairs = loaded->GetEntity( i )->epairs;
			const char* blockName = epairs.GetString( "name" );
			if( nameKey != NULL )
			{
				if( idStr::Icmp( blockName, nameKey->GetValue() ) != 0 )
				{
					continue;
				}
				named++;
			}
			else if( blockName[ 0 ] != '\0' )
			{
				continue;
			}
			if( idStr::Icmp( epairs.GetString( "classname" ), classname ) != 0
					|| !nearBounds.ContainsPoint( epairs.GetVector( "origin", "0 0 0" ) ) )
			{
				continue;
			}
			matches++;
			ordinal = i;
		}
		if( loaded == NULL )
		{
			selectedReadOnlyWhy = "no map is loaded";
		}
		else if( named > 1 )
		{
			selectedReadOnlyWhy.Format( "its name names %d blocks in the loaded map", named );
		}
		else if( matches != 1 )
		{
			selectedReadOnlyWhy.Format( "%d blocks of its %s, class and spawn origin in the loaded map", matches,
										( nameKey != NULL ) ? "name" : "unnamed identity" );
		}
		selectedReadOnly = !selectedReadOnlyWhy.IsEmpty();
		if( selectedReadOnly )
		{
			ordinal = -1;
		}
		else
		{
			keys = &loaded->GetEntity( ordinal )->epairs;
		}
	}

	// per editable key: the authored presence and value from that block, the live ones from the spawn keys
	for( int i = 0; i < NUM_SELECTED_KEYS; i++ )
	{
		const char* key = dleEditableKeys[ i ];
		dleKeyBaseline_t& base = selectedKeys[ i ];
		const idKeyValue* liveKey = args->FindKey( key );
		base.live = ( liveKey != NULL );
		base.liveValue = ( liveKey != NULL ) ? liveKey->GetValue().c_str() : "";
		const char* value = ( keys != NULL ) ? keys->GetString( key, NULL ) : NULL;
		base.authored = ( value != NULL );
		base.authoredValue = ( value != NULL ) ? value : "";
	}

	// the pose and the playback: the baseline keeps them as captured, and the draft starts there
	selectedBound = ( ent->GetBindMaster() != NULL );
	gameEdit->EntityGetOrigin( ent, selectedOrigin );
	selectedDraftOrigin = selectedOrigin;
	draftKeys.Clear();
	gameEdit->GetSpeakerPlayback( selected, selectedWasPlaying, selectedWasTimerOn );

	// the shader every use of the definition inherits flags from; the speaker's own, already resolved at its spawn
	selectedShader = args->GetString( "s_shader" );
	const idSoundShader* shader = selectedShader.IsEmpty() ? NULL : declManager->FindSound( selectedShader, false );
	selectedShaderFlags = ( shader != NULL ) ? shader->GetParms()->soundShaderFlags : 0;

	// the save's locator, and the served base's fingerprint for every capture, a provisional's included
	locatorValid = ( ordinal >= 0 );
	locatorOrdinal = ordinal;
	locatorMap = loaded;
	locatorEntityCount = ( loaded != NULL ) ? loaded->GetNumEntities() : 0;
	if( locatorValid )
	{
		const idDict& epairs = loaded->GetEntity( ordinal )->epairs;
		locatorClassname = epairs.GetString( "classname" );
		locatorName = epairs.GetString( "name" );
		locatorDiskOrigin = epairs.GetVector( "origin", "0 0 0" );
	}
	else
	{
		locatorClassname.Clear();
		locatorName.Clear();
		locatorDiskOrigin = vec3_origin;
	}
	locatorBaseValid = false;
	locatorBaseLength = 0;
	locatorBaseCRC = 0;
	locatorBaseWhy.Clear();
	locatorPhysical.Clear();
	idStr basePath;
	idStr baseOSPath;
	idStr baseText;
	idStr basePhysical;	//puncho - DLE r5 (AXDLEBR3-2): the file read, as the file system names it
	//puncho - DLE r3 (AXDLEB-4): the fingerprint is taken only from a file that is still what the level loaded or what
	// this editor last wrote; a file changed since, or one no identity can verify, leaves Save Map unavailable instead of
	// becoming the baseline
	//puncho - DLE r4 (AXDLEB-4): the same physical file with the same content as the gameplay parse, never the time of
	// the map object an editor's reparse made
	//puncho - DLE r5 (AXDLEBR3-2): that file, as the file system names it, is frozen with the fingerprint
	if( ReadServedMap( basePath, baseOSPath, baseText, locatorBaseWhy, &basePhysical )
			&& VerifySource( basePhysical, baseText, locatorBaseWhy ) )
	{
		locatorBaseValid = true;
		locatorBaseLength = sourceLength;
		locatorBaseCRC = sourceCRC;
		locatorPhysical = basePhysical;
	}
}

//puncho - DLE r2 (AXDLEB-12): the unregister hook, before the slot is cleared; the base destructor no longer knows
// the type, so the selection is compared by generation and packed spawn id alone. The vanished selection's draft
// has nothing left to restore and resolves; a request naming it is forgotten; a pending reconcile stays (its
// record needs no live speaker); an unrelated removal changes nothing
void SoundEditor::OnSpeakerRemoved( int generation, int spawnId )
{
	if( !sessionOpen )
	{
		return;
	}
	if( request == DLE_REQUEST_SELECT && ( int )requestTarget.worldEpoch == generation && requestTarget.spawnId == spawnId )
	{
		common->Printf( "SoundEditor: %s was removed; the prompt no longer selects it\n", requestName.c_str() );
		request = DLE_REQUEST_NONE;
		requestTarget.worldEpoch = 0;
		requestTarget.spawnId = 0;
		requestName.Clear();
	}
	if( !DleHasHandle( selected ) || ( int )selected.worldEpoch != generation || selected.spawnId != spawnId )
	{
		return;
	}
	if( mapDirty )
	{
		common->Printf( "SoundEditor: %s was removed; its unsaved draft is gone\n", selectedName.c_str() );
		mapDirty = false;
	}
	ClearSelection();
	if( closePrompt && !SessionDirty() )
	{
		CancelPrompt();	// the draft it asked about is gone, and its Save and Discard with it; nothing closes by itself
	}
}

//puncho - DLE r2 (AXDLEB-20): an editable key as the draft authors it
bool SoundEditor::DraftAuthored( const char* key, idStr& value ) const
{
	const idKeyValue* edit = draftKeys.FindKey( key );
	if( edit != NULL )
	{
		value = edit->GetValue();
		return !value.IsEmpty();
	}
	const int index = DleEditableKeyIndex( key );
	if( index < 0 || !selectedKeys[ index ].authored )
	{
		value.Clear();
		return false;
	}
	value = selectedKeys[ index ].authoredValue;
	return true;
}

//puncho - DLE r2 (AXDLEB-20): one authored key edit on the selected speaker: 'value' "" clears the authored key, so
// the class default (or nothing) applies again. It goes live through the validated bridge, which keeps unrelated
// keys and the wait/trigger configuration and restarts a voice it stopped; the draft records only a key whose
// authored state now differs from the baseline, and only such keys are later spliced or put back
void SoundEditor::EditSelectedKey( const char* key, const char* value )
{
	idEntity* ent = gameEdit->ResolveSpeaker( selected );
	const int index = DleEditableKeyIndex( key );
	if( !ent || index < 0 )
	{
		common->Printf( "SoundEditor: the selected speaker no longer resolves\n" );
		return;
	}

	const dleKeyBaseline_t& base = selectedKeys[ index ];
	const bool backToBase = ( value[ 0 ] == '\0' ) ? !base.authored : ( base.authored && base.authoredValue.Cmp( value ) == 0 );
	if( backToBase )
	{
		//puncho - DLE r3 (AXDLEBR-7): the authored state is the baseline's again, so the live key is too: a key never
		// changed stays exactly as it is (an authored A over a live B leaves B). This runs before the diff clears, so a
		// held save cannot be released over a live state no draft records
		//puncho - DLE r4 (AXDLEBR2-2, AXDLEBR-7): only an editor edit of this key is undone: its captured presence, value
		// and playback come back (a key captured present and empty stays present); with no edit to undo nothing is touched,
		// so a gameplay change made since the selection survives an assignment that makes no diff
		if( draftKeys.FindKey( key ) != NULL && !RestoreCapturedKeys( ent, &index, 1 ) )
		{
			common->Printf( "SoundEditor: the selected speaker refused the edit\n" );
			return;
		}
		draftKeys.Delete( key );
	}
	else
	{
		idStr live = value;
		if( live.IsEmpty() )
		{
			const idDict* def = gameEdit->FindEntityDefDict( gameEdit->EntityGetSpawnArgs( ent )->GetString( "classname" ), false );
			live = ( def != NULL ) ? def->GetString( key ) : "";
		}
		idDict diff;
		diff.Set( key, live );
		if( !gameEdit->EditSpeakerPlayback( selected, &diff, idSound::DLE_SPEAKER_RECONCILE ) )
		{
			common->Printf( "SoundEditor: the selected speaker refused the edit\n" );
			return;
		}
		draftKeys.Set( key, value );
	}
	mapDirty = selectedProvisional || draftKeys.GetNumKeyVals() > 0 || selectedDraftOrigin != selectedOrigin;

	selectedShader = gameEdit->EntityGetSpawnArgs( ent )->GetString( "s_shader" );
	const idSoundShader* shader = selectedShader.IsEmpty() ? NULL : declManager->FindSound( selectedShader, false );
	selectedShaderFlags = ( shader != NULL ) ? shader->GetParms()->soundShaderFlags : 0;
}

//puncho - DLE6 (R-DLE-9): a reach or dB key edit, as EditSelectedKey's but live through the distance bridge: the loop is
// never stopped or reparsed. The live key is the value asked for, the class default where the authored key goes, or (a
// key back at its authored baseline) the captured live presence and value; the bridge installs it only on DL's true
void SoundEditor::EditSelectedDistance( const char* key, const char* value, bool quiet )
{
	const int index = DleEditableKeyIndex( key );
	idEntity* ent = ( DleHasHandle( selected ) && !selectedReadOnly && !reconcilePending ) ? gameEdit->ResolveSpeaker( selected ) : NULL;
	if( ent == NULL || index < 0 )
	{
		speakerMessage = "the edit needs a selected, writable speaker and no pending reconcile";
		common->Printf( "SoundEditor: %s\n", speakerMessage.c_str() );
		return;
	}
	const dleKeyBaseline_t& base = selectedKeys[ index ];
	const bool backToBase = ( value[ 0 ] == '\0' ) ? !base.authored : ( base.authored && base.authoredValue.Cmp( value ) == 0 );
	idStr live = value;
	if( backToBase )
	{
		live = base.live ? base.liveValue.c_str() : "";
	}
	else if( live.IsEmpty() )
	{
		const idDict* def = gameEdit->FindEntityDefDict( gameEdit->EntityGetSpawnArgs( ent )->GetString( "classname" ), false );
		live = ( def != NULL ) ? def->GetString( key ) : "";
	}
	//puncho - DLE6r2 (AXDLE6-1): the helper only touches a restored value (a Revert back at the captured live, or an Inherit
	// taking the class default), never a value the user asked for (a user's 0 must still be refused by the law)
	const bool restoring = backToBase || value[ 0 ] == '\0';
	const char* sent = restoring ? DleDistanceRestoreValue( key, live.c_str() ) : live.c_str();
	idDict diff;
	diff.Set( key, sent );
	idStr why;
	if( !gameEdit->EditSpeakerDistance( selected, diff, why ) )
	{
		speakerMessage.Format( "%s: %s", key, why.c_str() );
		common->Printf( "SoundEditor: %s\n", speakerMessage.c_str() );
		return;
	}
	if( restoring && sent != live.c_str() )
	{
		ent->spawnArgs.Set( key, live.c_str() );	//puncho - DLE6r2 (AXDLE6-1): the bridge cleared the refused text; the literal goes back
	}
	if( backToBase )
	{
		if( base.live && base.liveValue.IsEmpty() )
		{
			ent->spawnArgs.Set( key, "" );	// captured present and empty: the bridge removed it; GetFloat reads 0 either way
		}
		draftKeys.Delete( key );
		speakerMessage.Format( "%s: %s back to the saved value (no draft)", selectedName.c_str(), key );
	}
	else
	{
		draftKeys.Set( key, value );
		speakerMessage.Format( "%s: %s %s (draft: Save Map writes it)", selectedName.c_str(), key, value[ 0 ] ? value : "removed" );
	}
	if( idStr::Icmp( key, SND_ENERGY_KEY_REACH ) == 0 && value[ 0 ] != '\0' )
	{
		const float v = ( float )atof( value );
		if( v > 0.0f && v <= FLT_MAX )
		{
			speakerReachInput = v;
		}
	}
	else if( idStr::Icmp( key, SND_ENERGY_KEY_DB ) == 0 )
	{
		speakerDbInput = ( value[ 0 ] != '\0' ) ? ( float )atof( value ) : 0.0f;
	}
	mapDirty = selectedProvisional || draftKeys.GetNumKeyVals() > 0 || selectedDraftOrigin != selectedOrigin;
	if( !quiet )
	{
		common->Printf( "SoundEditor: %s\n", speakerMessage.c_str() );
	}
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

void SoundEditor::ApplyPendingDrag()
{
	if( !dragOriginPending && !dragScalePending )
	{
		return;
	}
	const bool valid = sessionOpen && !reconcilePending && !closePrompt
					   && dragToken == sessionToken && dragGeneration == worldGeneration
					   && DleHasHandle( selected ) && DleSameHandle( dragTarget, selected );
	if( !valid )
	{
		dragOriginPending = false;
		dragScalePending = false;
		dragScaleKey.Clear();
		return;
	}
	if( dragOriginPending )
	{
		const idVec3 targetOrg = dragOriginValue;
		dragOriginPending = false;
		if( !selectedReadOnly )
		{
			idEntity* ent = gameEdit->ResolveSpeaker( selected );
			if( ent != NULL && ent->GetBindMaster() == NULL )
			{
				gameEdit->EntitySetOrigin( ent, targetOrg );
				ent->UpdateSound();
				gameEdit->EntityGetOrigin( ent, selectedDraftOrigin );
				speakerOriginInput = selectedDraftOrigin;
				mapDirty = selectedProvisional || draftKeys.GetNumKeyVals() > 0 || selectedDraftOrigin != selectedOrigin;
			}
		}
	}
	if( dragScalePending )
	{
		const idStr key = dragScaleKey;
		const float val = dragScaleValue;
		const bool quiet = dragScaleQuiet;
		dragScalePending = false;
		dragScaleKey.Clear();
		if( !selectedReadOnly && !key.IsEmpty() )
		{
			idStr valText;
			if( SndEnergy_FormatKey( val, valText ) && !valText.IsEmpty() )
			{
				EditSelectedDistance( key.c_str(), valText.c_str(), quiet );
			}
		}
	}
}

//puncho - DLE r2 (AXDLEB-1): the dispatch, called on every game tic while the sound bit is set; the first tic of a
// rendered frame runs a pending forced close or the one queued command (dropped if another session, world or
// selection asked it), then posts the held saves once the draft resolved; the transition's departure check is
// not in here: CommitMapTransition runs it on every tic
void SoundEditor::RunTic()
{
	if( !sessionOpen || !DleTakeFrame( dispatchFrame, idLib::frameNumber ) )
	{
		return;
	}
	//puncho - DLE r3 (AXDLEBR-5): a focus lost since the frame boundary looked drops the command before it can run
	ObserveFocus( com_activeApp.GetBool() );
	if( closePending )
	{
		SoundEditorCloseSession( true );
		return;
	}
	if( recordPending != 0 )
	{
		const int recAct = recordPending;
		recordPending = 0;
		if( recAct == 2 )
		{
			SndAudioRecord_Stop();
		}
		else if( recAct == 1 )
		{
			SndAudioRecord_Start( recordTag, recordApplyMaster );
		}
	}
	ApplyPendingDrag();	// before the command: a Save writes the drag's last step, a Discard takes it back
	if( queued.action != 0 )
	{
		const dleCommand_t c = queued;
		queued.action = 0;
		queued.text.Clear();
		//puncho - DLE6 (R-DLE-9): the speaker's reach, dB and acquire act on the selection too
		const bool onSelection = ( c.action == DLE_ACTION_MOVE || c.action == DLE_ACTION_PLAY || c.action == DLE_ACTION_STOP
								   || c.action == DLE_ACTION_DISCARD || c.action == DLE_ACTION_SAVE_MAP || c.action == DLE_ACTION_ASSIGN
								   || c.action == DLE_ACTION_LOOP || c.action == DLE_ACTION_PROMPT_DISCARD_MAP
								   || c.action == DLE_ACTION_SPEAKER_REACH || c.action == DLE_ACTION_SPEAKER_DB || c.action == DLE_ACTION_ACQUIRE
								   || c.action == DLE_ACTION_EDIT_KEY || c.action == DLE_ACTION_SET_ORIGIN || c.action == DLE_ACTION_TELEPORT );
		const char* stale = DleCommandStale( c, sessionToken, worldGeneration, selected, onSelection );
		//puncho - DLE r3 (AXDLEBR-4): a prompt answer also needs the same prompt, request and target still outstanding
		if( stale == NULL && DleIsPromptAnswer( c.action ) )
		{
			stale = DlePromptAnswerStale( c, closePrompt, promptSerial, request, requestTarget );
		}
		if( stale != NULL )
		{
			common->Printf( "SoundEditor: a queued command was dropped: %s\n", stale );
		}
		else
		{
			DoAction( c );
		}
		if( !sessionOpen )
		{
			return;
		}
	}
	if( DleHasHandle( selected ) )
	{
		idEntity* selEnt = gameEdit->ResolveSpeaker( selected );
		selectedBound = ( selEnt != NULL && selEnt->GetBindMaster() != NULL );
	}
	else
	{
		selectedBound = false;
	}
	if( speakerListAutoPending )
	{
		speakerListAutoPending = false;
		speakerListTotal = gameEdit->ListSpeakers( speakerList, speakerListNames, MAX_LISTED_SPEAKERS );
		speakerListCount = Min( speakerListTotal, MAX_LISTED_SPEAKERS );
	}
	PostResolvedSaves();
	RefreshReadouts();	//puncho - DLE6 (R-DLE-8): once a rendered frame, after the command, never in the draw
}

//puncho - DLE r2 (AXDLEB-15): the queued command's execution, in the game tic on the main thread before sound Render
void SoundEditor::DoAction( const dleCommand_t& c )
{
	idStr why;
	switch( c.action )
	{
		case DLE_ACTION_PICK:
		{
			dleSpeakerHandle_t	h;
			if( !gameEdit->PickSpeakerFromView( h ) )
			{
				common->Printf( "SoundEditor: pick missed, the selection is unchanged\n" );
				break;
			}
			RequestSelect( h );
			break;
		}
		case DLE_ACTION_PICK_RAY:
		{
			dleSpeakerHandle_t	h;
			if( gameEdit->PickSpeakerFromRay( c.vec, c.vec2, h ) )
			{
				RequestSelect( h );
			}
			break;
		}
		case DLE_ACTION_SELECT:
		{
			dleSpeakerHandle_t	h = c.target;
			if( !DleHasHandle( h ) && !c.text.IsEmpty() )
			{
				// dle_do select <name>: the runtime name, resolved here
				if( !gameEdit->MakeSpeakerHandle( gameEdit->FindEntity( c.text ), h ) )
				{
					common->Printf( "SoundEditor: no speaker is named %s\n", c.text.c_str() );
					break;
				}
			}
			RequestSelect( h );
			break;
		}
		case DLE_ACTION_LIST:
		{
			speakerListTotal = gameEdit->ListSpeakers( speakerList, speakerListNames, MAX_LISTED_SPEAKERS );
			speakerListCount = Min( speakerListTotal, MAX_LISTED_SPEAKERS );
			common->Printf( "SoundEditor: %d speaker(s), %d listed\n", speakerListTotal, speakerListCount );
			for( int i = 0; i < speakerListCount; i++ )
			{
				common->Printf( "SoundEditor: list %d %s\n", i, speakerListNames[ i ].c_str() );
			}
			break;
		}
		case DLE_ACTION_PLACE:
		{
			//puncho - DLE r2 (AXDLEB-19): a placement needs a clean draft, a mounted shader resolved without a default,
			// and a speaker class that spawns an idSound; a failed creation is removed at once
			if( mapDirty || reconcilePending )
			{
				common->Printf( "SoundEditor: save or revert the draft before placing another speaker\n" );
				break;
			}
			//puncho - DLE6 (AXDLEB-19): and not defaulted (a retired shader keeps its index and a default wrapper)
			if( DleUsableSound( c.text, why ) == NULL )
			{
				common->Printf( "SoundEditor: %s; nothing was placed\n", why.c_str() );
				break;
			}
			const idDict* def = gameEdit->FindEntityDefDict( "speaker", false );
			if( def == NULL || idStr::Icmp( def->GetString( "spawnclass" ), "idSound" ) != 0 )
			{
				common->Printf( "SoundEditor: the 'speaker' class does not spawn an idSound; nothing was placed\n" );
				break;
			}

			idVec3 hit;
			idVec3 normal;
			idEntity* ignore = DleHasHandle( selected ) ? gameEdit->ResolveSpeaker( selected ) : NULL;
			if( !gameEdit->PlayerTraceFromEye( 4096.0f, ignore, hit, normal ) )
			{
				common->Printf( "SoundEditor: place missed, nothing was placed\n" );
				break;
			}

			//puncho - DLE r2 (AXDLEB-2, -19): a name neither a live entity nor the loaded map holds, searched until free;
			// the loaded map is read without a parse (the splice also refuses a name the file holds)
			const idMapFile* loaded = gameEdit->MapGetLoadedFile();
			idStr name;
			for( int n = 0; n < 100000; n++ )
			{
				name.Format( "speaker_%d", n );
				if( gameEdit->FindEntity( name ) == NULL && ( loaded == NULL || loaded->FindEntity( name ) == NULL ) )
				{
					break;
				}
			}
			if( gameEdit->FindEntity( name ) != NULL || ( loaded != NULL && loaded->FindEntity( name ) != NULL ) )
			{
				common->Printf( "SoundEditor: no free speaker name was found; nothing was placed\n" );
				break;
			}

			idStr origin;
			DleFormatOrigin( hit + normal, origin );
			idDict dict;
			dict.Set( "classname", "speaker" );
			dict.Set( "name", name );
			dict.Set( "origin", origin );
			dict.Set( "s_shader", c.text );
			if( c.arg != 0 )
			{
				dict.Set( "s_looping", "1" );
			}

			idEntity* ent = NULL;
			gameEdit->SpawnEntityDef( dict, &ent );
			if( ent != NULL )
			{
				DleMarkPlaced( ent );	//puncho - DLE r5 (AXDLEBR3-4): never a world-store created entity
			}
			dleSpeakerHandle_t h;
			if( !ent || !gameEdit->MakeSpeakerHandle( ent, h ) )
			{
				if( ent != NULL )
				{
					gameEdit->EntityDelete( ent );
				}
				common->Printf( "SoundEditor: the placed speaker did not spawn as a sound; nothing was placed\n" );
				break;
			}

			ClearSelection();
			selected = h;
			selectedName = ent->GetName();
			selectedProvisional = true;
			CaptureBaseline( ent, &dict );
			mapDirty = true;
			forceInputSync = true;
			speakerListAutoPending = true;
			common->Printf( "SoundEditor: placed %s at %s\n", selectedName.c_str(), origin.c_str() );
			break;
		}
		case DLE_ACTION_MOVE:
		{
			if( reconcilePending || !DleHasHandle( selected ) || selectedReadOnly )
			{
				common->Printf( "SoundEditor: move needs a selected, writable speaker and no pending reconcile\n" );
				break;
			}
			idEntity* ent = gameEdit->ResolveSpeaker( selected );
			if( !ent )
			{
				common->Printf( "SoundEditor: the selected speaker no longer resolves\n" );
				break;
			}
			//puncho - DLE3d (R-DLE-3): a bound speaker moves with its master, not by itself
			if( ent->GetBindMaster() )
			{
				common->Printf( "SoundEditor: the selected speaker is bound and cannot be moved\n" );
				break;
			}
			idVec3 hit;
			idVec3 normal;
			if( !gameEdit->PlayerTraceFromEye( 4096.0f, ent, hit, normal ) )
			{
				common->Printf( "SoundEditor: move missed, the speaker stays where it is\n" );
				break;
			}
			// physics and sound together; the draft pose records the new origin
			gameEdit->EntitySetOrigin( ent, hit + normal );
			ent->UpdateSound();
			gameEdit->EntityGetOrigin( ent, selectedDraftOrigin );
			speakerOriginInput = selectedDraftOrigin;
			mapDirty = selectedProvisional || draftKeys.GetNumKeyVals() > 0 || selectedDraftOrigin != selectedOrigin;
			break;
		}
		case DLE_ACTION_SET_ORIGIN:
		{
			if( reconcilePending || !DleHasHandle( selected ) || selectedReadOnly )
			{
				break;
			}
			idEntity* ent = gameEdit->ResolveSpeaker( selected );
			if( !ent || ent->GetBindMaster() )
			{
				common->Printf( "SoundEditor: selected speaker cannot be moved\n" );
				break;
			}
			if( !( c.vec.x == c.vec.x && c.vec.y == c.vec.y && c.vec.z == c.vec.z
					&& fabsf( c.vec.x ) <= 131072.0f && fabsf( c.vec.y ) <= 131072.0f && fabsf( c.vec.z ) <= 131072.0f ) )
			{
				common->Printf( "SoundEditor: origin coordinates must be finite\n" );
				break;
			}
			const idVec3 clampedOrg(
				idMath::ClampFloat( -65536.0f, 65536.0f, c.vec.x ),
				idMath::ClampFloat( -65536.0f, 65536.0f, c.vec.y ),
				idMath::ClampFloat( -65536.0f, 65536.0f, c.vec.z ) );
			gameEdit->EntitySetOrigin( ent, clampedOrg );
			ent->UpdateSound();
			gameEdit->EntityGetOrigin( ent, selectedDraftOrigin );
			speakerOriginInput = selectedDraftOrigin;
			mapDirty = selectedProvisional || draftKeys.GetNumKeyVals() > 0 || selectedDraftOrigin != selectedOrigin;
			break;
		}
		case DLE_ACTION_EDIT_KEY:
		{
			if( reconcilePending || !DleHasHandle( selected ) || selectedReadOnly )
			{
				break;
			}
			const int eq = c.text.Find( '=' );
			if( eq <= 0 )
			{
				break;
			}
			const idStr key = c.text.Left( eq );
			const idStr val = c.text.Right( c.text.Length() - eq - 1 );
			if( DleIsDistanceKey( key.c_str() ) )
			{
				EditSelectedDistance( key.c_str(), val.c_str(), false );
			}
			else
			{
				EditSelectedKey( key.c_str(), val.c_str() );
			}
			break;
		}
		case DLE_ACTION_PREVIEW_PLAY:
		{
			idSoundWorld* sw = ( soundSystem != NULL ) ? soundSystem->GetPlayingSoundWorld() : NULL;
			if( sw != NULL && !c.text.IsEmpty() )
			{
				if( DleUsableSound( c.text.c_str(), why ) != NULL )
				{
					cmdSystem->BufferCommandText( CMD_EXEC_NOW, va( "reloadSounds \"%s\"\n", c.text.c_str() ) );	// the files as they are now
					sw->PlayShaderDirectly( c.text.c_str(), DLE_PREVIEW_CHANNEL );
				}
				else
				{
					common->Printf( "SoundEditor: preview failed: %s\n", why.c_str() );
				}
			}
			break;
		}
		case DLE_ACTION_PREVIEW_STOP:
		{
			idSoundWorld* sw = ( soundSystem != NULL ) ? soundSystem->GetPlayingSoundWorld() : NULL;
			if( sw != NULL )
			{
				sw->PlayShaderDirectly( NULL, DLE_PREVIEW_CHANNEL );
			}
			break;
		}
		case DLE_ACTION_TELEPORT:
		{
			idEntity* ent = gameEdit->ResolveSpeaker( selected );
			if( ent != NULL )
			{
				idVec3 spkOrg;
				gameEdit->EntityGetOrigin( ent, spkOrg );
				idVec3 dir( -1.0f, 0.0f, 0.0f );
				if( gameEdit->PlayerIsValid() )
				{
					idVec3 eye;
					gameEdit->PlayerGetEyePosition( eye );
					idVec3 delta = eye - spkOrg;
					delta.z = 0.0f;
					if( delta.LengthSqr() > 16.0f )
					{
						delta.Normalize();
						dir = delta;
					}
				}
				const idVec3 dst = spkOrg + dir * 96.0f;
				const float yaw = RAD2DEG( atan2f( -dir.y, -dir.x ) );
				cmdSystem->BufferCommandText( CMD_EXEC_APPEND, va_str( "setviewpos %.1f %.1f %.1f %.1f\n", dst.x, dst.y, dst.z, yaw ).c_str() );
			}
			break;
		}
		case DLE_ACTION_PLAY:
		case DLE_ACTION_STOP:
		{
			//puncho - DLE3g (R-DLE-4): playback never dirties a scope, and a pending reconcile allows it
			if( !gameEdit->EditSpeakerPlayback( selected, NULL,
												c.action == DLE_ACTION_PLAY ? idSound::DLE_SPEAKER_PLAY : idSound::DLE_SPEAKER_STOP ) )
			{
				common->Printf( "SoundEditor: the selected speaker no longer resolves\n" );
			}
			break;
		}
		case DLE_ACTION_ASSIGN:
		case DLE_ACTION_LOOP:
		{
			//puncho - DLE r2 (AXDLEB-19, -20): the edits on an existing or placed speaker; a shader is resolved without
			// a default before it is assigned
			if( reconcilePending || !DleHasHandle( selected ) || selectedReadOnly )
			{
				common->Printf( "SoundEditor: the edit needs a selected, writable speaker and no pending reconcile\n" );
				break;
			}
			if( c.action == DLE_ACTION_ASSIGN )
			{
				if( DleUsableSound( c.text, why ) == NULL )	//puncho - DLE6 (AXDLEB-19): not a defaulted one either
				{
					common->Printf( "SoundEditor: %s; nothing was assigned\n", why.c_str() );
					break;
				}
				EditSelectedKey( "s_shader", c.text );
			}
			else
			{
				EditSelectedKey( "s_looping", ( c.arg != 0 ) ? "1" : "" );
			}
			break;
		}
		case DLE_ACTION_DISCARD:
		{
			if( reconcilePending )
			{
				common->Printf( "SoundEditor: the saved speaker is committed; nothing is rolled back across the save\n" );
				break;
			}
			DiscardDraft();
			break;
		}
		case DLE_ACTION_SAVE_MAP:
		case DLE_ACTION_RETRY_RECONCILE:
		{
			//puncho - DLE4d (R-DLE-5): the save, or with a reconcile pending the reconcile alone (no disk write)
			if( c.action == DLE_ACTION_RETRY_RECONCILE && !reconcilePending )
			{
				break;
			}
			if( !SaveAndReconcile( why ) )
			{
				saveMessage = why;
				common->Printf( "SoundEditor: %s\n", why.c_str() );
				break;
			}
			saveMessage.Format( "saved to %s", why.c_str() );
			common->Printf( "SoundEditor: speaker saved to %s\n", why.c_str() );
			break;
		}
		case DLE_ACTION_CLOSE:
		{
			SoundEditorCloseSession( false );
			break;
		}
		case DLE_ACTION_PROMPT_SAVE:
		{
			if( !SaveAndReconcile( why ) )
			{
				saveMessage = why;
				common->Printf( "SoundEditor: %s\n", why.c_str() );
				break;
			}
			saveMessage.Format( "saved to %s", why.c_str() );
			CompleteRequest();
			break;
		}
		case DLE_ACTION_PROMPT_DISCARD_MAP:
		{
			if( reconcilePending )
			{
				break;
			}
			DiscardDraft();
			CompleteRequest();
			break;
		}
		case DLE_ACTION_PROMPT_DISCARD_DEF:
		{
			//puncho - DLE5 (R-DLE-7): the discard puts the committed table back in DL's rows; a refused one keeps the prompt
			DiscardDefinitionDraft( false, why );
			defMessage = why;
			common->Printf( "SoundEditor: %s\n", why.c_str() );
			if( !defDirty )
			{
				CompleteRequest();
			}
			break;
		}
		case DLE_ACTION_PROMPT_RELOAD_DEF:
		{
			//puncho - DLE r5 (AXDLE5-4): the explicit resolution of an unverified table: the file as it is, then the request
			const bool reloaded = ReloadDefinitions( why );
			defMessage.Format( "%s%s", reloaded ? "table reloaded: " : "table not reloaded: ", why.c_str() );
			common->Printf( "SoundEditor: %s\n", defMessage.c_str() );
			CompleteRequest();
			break;
		}
		case DLE_ACTION_PROMPT_SAVE_DEF:
		{
			//puncho - DLE5 (R-DLE-7): the request goes on once the draft is written (an unverified publish clears it too)
			//puncho - DLE r5 (AXDLE5-4): no longer: an unverified publish keeps the request waiting (CompleteRequest)
			SaveDefinition( why );
			defMessage = why;
			common->Printf( "SoundEditor: %s\n", why.c_str() );
			if( !defDirty )
			{
				CompleteRequest();
			}
			break;
		}
		case DLE_ACTION_DEF_SET:
		case DLE_ACTION_DEF_CLEAR:
		{
			//puncho - DLE5 (R-DLE-6): one definition draft edit, playing at once
			EditDefinition( c.text, c.action == DLE_ACTION_DEF_CLEAR, c.value, why );
			defMessage = why;
			common->Printf( "SoundEditor: %s\n", why.c_str() );
			break;
		}
		case DLE_ACTION_DEF_SAVE:
		{
			SaveDefinition( why );
			defMessage = why;
			common->Printf( "SoundEditor: %s\n", why.c_str() );
			break;
		}
		case DLE_ACTION_DEF_DISCARD:
		{
			DiscardDefinitionDraft( false, why );
			defMessage = why;
			common->Printf( "SoundEditor: %s\n", why.c_str() );
			break;
		}
		case DLE_ACTION_DEF_RELOAD:
		{
			const bool reloaded = ReloadDefinitions( why );
			defMessage.Format( "%s%s", reloaded ? "table reloaded: " : "table not reloaded: ", why.c_str() );
			common->Printf( "SoundEditor: %s\n", defMessage.c_str() );
			break;
		}
		case DLE_ACTION_PROMPT_ABANDON:
		{
			//puncho - DLE r3 (AXDLEB-9): Abandon lets the request go on without the reconcile, never forgets the record:
			// it stays pending (a reopened panel offers Retry) and gameplay saves wait until a reconcile or a reload
			if( reconcilePending )
			{
				common->Warning( "SoundEditor: %s holds the saved speaker; the record stays pending and gameplay saves wait until "
								 "Retry reconciles it or the map reloads", lastSavePath.c_str() );
				commitLeftPending = true;
				saveMessage.Format( "saved to %s; reconcile left pending: Retry, or reload the map", lastSavePath.c_str() );
			}
			CompleteRequest();
			break;
		}
		case DLE_ACTION_SPEAKER_REACH:
		case DLE_ACTION_SPEAKER_DB:
		{
			//puncho - DLE6 (R-DLE-9): the key text the map will hold ("" for Inherit, and for a dB of 0), then the live edit
			const bool reach = ( c.action == DLE_ACTION_SPEAKER_REACH );
			idStr text;
			if( c.arg != 0 && ( !SndEnergy_FormatKey( c.value, text ) || ( reach && !( c.value > 0.0f ) ) ) )
			{
				speakerMessage.Format( "%g is not a %s: nothing changed", c.value, reach ? "reach (a finite number of metres above 0)" : "dB value" );
				common->Printf( "SoundEditor: %s\n", speakerMessage.c_str() );
				break;
			}
			EditSelectedDistance( reach ? SND_ENERGY_KEY_REACH : SND_ENERGY_KEY_DB, text );
			break;
		}
		case DLE_ACTION_ACQUIRE:
		{
			//puncho - DLE6 (R-DLE-9): the speaker's live channel at an ordinal, by DL's ACQUIRE on its own world and
			// emitter; the three are kept together and validated on every use; -1 goes back to RAW
			channelHeld = false;
			dleSpeakerDistance_t in;
			DleClearDistance( in );
			const bool bound = ( c.arg >= 0 && gameEdit->GetSpeakerDistance( selected, in ) && in.emitter != NULL );
			sndDistanceQuery_t q;
			memset( &q, 0, sizeof( q ) );
			q.kind = SND_DISTANCE_QUERY_ACQUIRE;
			q.mode = 1;
			q.distanceM = 1.0;
			q.ordinal = c.arg;
			q.world = in.world;
			q.emitter = in.emitter;
			sndDistanceResult_t r;
			if( c.arg < 0 )
			{
				speakerMessage = "the readout is RAW";
			}
			else if( !bound )
			{
				speakerMessage = "the speaker has no emitter: the readout stays RAW";
			}
			else if( !soundSystem->QueryDistance( q, r ) )
			{
				speakerMessage.Format( "no live channel at ordinal %d: the readout stays RAW", c.arg );
			}
			else
			{
				channelHeld = true;
				channelWorld = in.world;
				channelEmitter = in.emitter;
				channelId = r.channelId;
				speakerMessage.Format( "acquired allocation %llu (logical channel %d, started at %d): CHANNEL while it answers",
									   ( unsigned long long )r.channelId, r.logicalChannel, r.startTime );
			}
			common->Printf( "SoundEditor: %s\n", speakerMessage.c_str() );
			break;
		}
		default:
			break;
	}
}

//puncho - DLE r2 (AXDLEB-9, -13): the map scope's discard. A provisional speaker is stopped and deleted; an existing
// one gets back only what changed: its pose (origin and axis), its edited keys (re-read only then) and the playback
// captured at selection, explicitly restored; the listener identity is kept. A selection that is gone has nothing
// to restore. A save that replaced the map file committed the draft: nothing rolls back across it
//puncho - DLE r3 (AXDLEBR-9): the pose is the moved origin alone; the axis is never the draft's
//puncho - DLE6r2 (AXDLE6-1): 'forced' is the forced close's discard: a refused reach or dB no longer keeps the whole draft,
// it goes on with the origin, the other keys and the playback rollback
void SoundEditor::DiscardDraft( bool forced )
{
	if( !mapDirty )
	{
		return;
	}
	if( !DleHasHandle( selected ) )
	{
		mapDirty = false;
		forceInputSync = true;
		speakerListAutoPending = true;
		return;
	}

	// a provisional speaker: the selection and the scope clear first, so the removal hook finds nothing selected
	if( selectedProvisional )
	{
		idEntity* ent = gameEdit->ResolveSpeaker( selected );
		ClearSelection();
		mapDirty = false;
		if( ent )
		{
			gameEdit->EntityStopSound( ent );
			gameEdit->EntityDelete( ent );
		}
		forceInputSync = true;
		speakerListAutoPending = true;
		return;
	}

	idEntity* ent = gameEdit->ResolveSpeaker( selected );
	if( !ent )
	{
		ClearSelection();
		mapDirty = false;
		return;
	}

	//puncho - DLE6 (R-DLE-9): the reach and dB keys first, live through the distance edit with their captured presence and
	// value (the loop plays on); a refused edit keeps the whole draft, both sides unchanged
	//puncho - DLE6r2 (AXDLE6-1): a captured reach or dB the law refuses is sent back as "" (CLEAR): it plays the same, and the
	// literal goes back on the speaker's spawnArgs below
	idDict distance;
	for( int i = 0; i < draftKeys.GetNumKeyVals(); i++ )
	{
		const char* key = draftKeys.GetKeyVal( i )->GetKey();
		const int index = DleEditableKeyIndex( key );
		if( index >= 0 && DleIsDistanceKey( key ) )
		{
			const char* captured = selectedKeys[ index ].live ? selectedKeys[ index ].liveValue.c_str() : "";
			distance.Set( key, DleDistanceRestoreValue( key, captured ) );
		}
	}
	idStr distanceWhy;
	//puncho - DLE6r2 (AXR2M-4): whether the distance edit went through; a refused forced close keeps the speaker's
	// spawnArgs as the emitter has them (the captured literal goes back on them only when the edit ran)
	const bool distanceOk = ( distance.GetNumKeyVals() == 0 ) || gameEdit->EditSpeakerDistance( selected, distance, distanceWhy );
	if( !distanceOk )
	{
		if( forced )
		{
			//puncho - DLE6r2 (AXDLE6-1): the forced close goes on; the reach and dB stay where they are
			common->Printf( "SoundEditor: the forced close goes on although the reach and dB were refused: %s\n", distanceWhy.c_str() );
		}
		else
		{
			common->Printf( "SoundEditor: the discard was refused: %s; the draft stays\n", distanceWhy.c_str() );
			return;
		}
	}
	if( distanceOk )
	{
		for( int i = 0; i < distance.GetNumKeyVals(); i++ )
		{
			const int index = DleEditableKeyIndex( distance.GetKeyVal( i )->GetKey() );
			const dleKeyBaseline_t& base = selectedKeys[ index ];
			//puncho - DLE6r2 (AXDLE6-1): captured present and empty: the bridge removed it; captured present but sent back as ""
			// (a non-positive reach or an out-of-range dB): the literal goes back on the speaker's spawnArgs
			if( base.live && ( base.liveValue.IsEmpty() || DleDistanceRestoreValue( dleEditableKeys[ index ], base.liveValue.c_str() ) != base.liveValue.c_str() ) )
			{
				ent->spawnArgs.Set( dleEditableKeys[ index ], base.liveValue.c_str() );
			}
		}
	}

	//puncho - DLE r3 (AXDLEBR-9): only what the draft changed comes back, in the frame it was captured in: the draft's
	// one transform is a Move's origin, captured in world coordinates (Move refuses a bound speaker), so a speaker bound
	// since gets it in its master's local coordinates; the axis the draft never edits is left alone (a bound speaker's
	// world axis written into its local axis would turn it with its master twice, and a gameplay save would keep that)
	if( selectedDraftOrigin != selectedOrigin )
	{
		gameEdit->EntitySetOrigin( ent, ent->GetLocalCoordinates( selectedOrigin ) );
		ent->UpdateSound();
	}

	//puncho - DLE r4 (AXDLEBR-7): the edited keys back with their captured presence (present and empty included)
	//puncho - DLE6 (R-DLE-9): all but the reach and dB, which came back live above
	int keys[ NUM_SELECTED_KEYS ];
	int numKeys = 0;
	for( int i = 0; i < draftKeys.GetNumKeyVals() && numKeys < NUM_SELECTED_KEYS; i++ )
	{
		const int index = DleEditableKeyIndex( draftKeys.GetKeyVal( i )->GetKey() );
		if( index >= 0 && !DleIsDistanceKey( dleEditableKeys[ index ] ) )
		{
			keys[ numKeys++ ] = index;
		}
	}
	RestoreCapturedKeys( ent, keys, numKeys );

	draftKeys.Clear();
	selectedDraftOrigin = selectedOrigin;
	mapDirty = false;
	forceInputSync = true;
	speakerListAutoPending = true;
	selectedShader = gameEdit->EntityGetSpawnArgs( ent )->GetString( "s_shader" );
	const idSoundShader* shader = selectedShader.IsEmpty() ? NULL : declManager->FindSound( selectedShader, false );
	selectedShaderFlags = ( shader != NULL ) ? shader->GetParms()->soundShaderFlags : 0;
}

//puncho - DLE r4 (AXDLEBR-7, AXDLEBR2-2): the captured keys back on the selected speaker with their presence, then the
// captured playback. The bridge's EntityChangeSpawnArgs deletes a key given "", so a key captured present and empty is
// set on the speaker itself before the bridge re-reads its keys (an authored Loop absent over a live Loop present and
// empty came back deleted, and the clean draft released a held save over it); no keys restores the playback alone
bool SoundEditor::RestoreCapturedKeys( idEntity* ent, const int* keys, int numKeys )
{
	idDict restore;
	for( int i = 0; i < numKeys; i++ )
	{
		const dleKeyBaseline_t& base = selectedKeys[ keys[ i ] ];
		if( base.live && base.liveValue.IsEmpty() )
		{
			ent->spawnArgs.Set( dleEditableKeys[ keys[ i ] ], "" );
		}
		else
		{
			restore.Set( dleEditableKeys[ keys[ i ] ], base.live ? base.liveValue.c_str() : "" );
		}
	}
	return gameEdit->RestoreSpeakerPlayback( selected, ( numKeys > 0 ) ? &restore : NULL, selectedWasPlaying, selectedWasTimerOn );
}

//puncho - DLE r2 (AXDLEB-15): the session as the editor holds it, for a cfg's log
void SoundEditor::PrintStatus() const
{
	common->Printf( "dle_status: open %d token %d world %d epoch %d map %s def %s reconcile %d prompt %d request %d\n",
					sessionOpen ? 1 : 0, sessionToken, worldGeneration, worldEpoch, mapDirty ? "dirty" : "clean",
					defDirty ? "dirty" : "clean", reconcilePending ? 1 : 0, closePrompt ? 1 : 0, request );
	common->Printf( "dle_status: selected '%s' handle %u/%d read-only %d provisional %d draft keys %d origin %s -> %s\n",
					selectedName.c_str(), selected.worldEpoch, selected.spawnId, selectedReadOnly ? 1 : 0, selectedProvisional ? 1 : 0,
					draftKeys.GetNumKeyVals(), selectedOrigin.ToString(), selectedDraftOrigin.ToString() );
	common->Printf( "dle_status: locator %d ordinal %d base %d (%d bytes, crc %08x) %s\n", locatorValid ? 1 : 0, locatorOrdinal,
					locatorBaseValid ? 1 : 0, locatorBaseLength, locatorBaseCRC, locatorBaseWhy.c_str() );
	bool playing = false;
	bool timerOn = false;
	const bool resolves = sessionOpen && DleHasHandle( selected ) && gameEdit->GetSpeakerPlayback( selected, playing, timerOn );
	common->Printf( "dle_status: playback resolves %d playing %d repeat %d (baseline %d %d)\n", resolves ? 1 : 0, playing ? 1 : 0,
					timerOn ? 1 : 0, selectedWasPlaying ? 1 : 0, selectedWasTimerOn ? 1 : 0 );
	common->Printf( "dle_status: queued %d held saves %d listed %d of %d chosen '%s' message '%s'\n", queued.action, holds.Count(),
					speakerListCount, speakerListTotal, chosenShader.c_str(), saveMessage.c_str() );
	//puncho - DLE r3 (AXDLEB-4, -9, AXDLEBR-1, -2): the record and the source identity
	//puncho - DLE r4 (DR-611, AXDLEB-4): no reserved slots; 'edited' is the refusal of gameplay saves
	common->Printf( "dle_status: record pending %d unverified %d left %d world %d (%d bytes, crc %08x) source %s edited %d gate %d\n",
					reconcilePending ? 1 : 0, commitUnverified ? 1 : 0, commitLeftPending ? 1 : 0, commitGeneration,
					commitWrittenLength, commitWrittenCRC, !sourceValid ? "none" : ( sourceWritten ? "written" : "load time" ),
					mapEdited ? 1 : 0, IsDirty() ? 1 : 0 );
	if( !sourceValid )
	{
		common->Printf( "dle_status: source none: %s\n", sourceWhy.c_str() );
	}
	//puncho - DLE r5 (AXDLEB-4, AXDLEBR3-2): the physical files of the identity and of the selection's fingerprint
	common->Printf( "dle_status: source file '%s' (%d bytes, crc %08x) selected file '%s'\n", sourcePath.c_str(), sourceLength,
					sourceCRC, locatorPhysical.c_str() );
	for( int i = 0; i < DLE_MAX_HELD_SAVES; i++ )
	{
		if( holds.entries[ i ].state != DLE_HOLD_FREE )
		{
			common->Printf( "dle_status: hold %d '%s' world %d %s\n", holds.entries[ i ].id, holds.entries[ i ].slot.c_str(),
							holds.entries[ i ].generation, ( holds.entries[ i ].state == DLE_HOLD_POSTED ) ? "posted" : "waiting" );
		}
	}
	PrintDefinitionStatus();	//puncho - DLE5 (R-DLE-7)
	PrintReadouts();	//puncho - DLE6 (R-DLE-8)
}

//puncho - DLE r2 (AXDLEB-15): dle_do's body: the panel's commands by name, queued exactly as the buttons queue them
void SoundEditor::ConsoleCommand( const idCmdArgs& args )
{
	if( !sessionOpen )
	{
		common->Printf( "dle_do: the sound editor is not open (editSounds)\n" );
		return;
	}
	const char* what = args.Argv( 1 );
	const char* arg = args.Argv( 2 );
	static const struct
	{
		const char*	name;
		int			action;
	} simple[] =
	{
		{ "pick", DLE_ACTION_PICK }, { "move", DLE_ACTION_MOVE }, { "play", DLE_ACTION_PLAY }, { "stop", DLE_ACTION_STOP },
		{ "revert", DLE_ACTION_DISCARD }, { "save", DLE_ACTION_SAVE_MAP }, { "retry", DLE_ACTION_RETRY_RECONCILE },
		{ "list", DLE_ACTION_LIST }, { "close", DLE_ACTION_CLOSE }
	};
	for( int i = 0; i < ( int )( sizeof( simple ) / sizeof( simple[ 0 ] ) ); i++ )
	{
		if( idStr::Icmp( what, simple[ i ].name ) == 0 )
		{
			QueueAction( simple[ i ].action, 0, NULL, NULL );
			return;
		}
	}
	if( idStr::Icmp( what, "place" ) == 0 )
	{
		QueueAction( DLE_ACTION_PLACE, placeLoop ? 1 : 0, chosenShader.c_str(), NULL );
	}
	else if( idStr::Icmp( what, "assign" ) == 0 )
	{
		QueueAction( DLE_ACTION_ASSIGN, 0, chosenShader.c_str(), NULL );
	}
	else if( idStr::Icmp( what, "shader" ) == 0 )
	{
		ChooseShader( arg );
	}
	else if( idStr::Icmp( what, "placeloop" ) == 0 )
	{
		placeLoop = ( atoi( arg ) != 0 );
	}
	else if( idStr::Icmp( what, "loop" ) == 0 )
	{
		QueueAction( DLE_ACTION_LOOP, atoi( arg ), NULL, NULL );
	}
	else if( idStr::Icmp( what, "select" ) == 0 )
	{
		const dleSpeakerHandle_t none = { 0, 0 };
		QueueAction( DLE_ACTION_SELECT, 0, arg, &none );
	}
	else if( idStr::Icmp( what, "prompt" ) == 0 )
	{
		if( idStr::Icmp( arg, "save" ) == 0 )
		{
			QueueAction( DLE_ACTION_PROMPT_SAVE, 0, NULL, NULL );
		}
		else if( idStr::Icmp( arg, "discard" ) == 0 )
		{
			QueueAction( DLE_ACTION_PROMPT_DISCARD_MAP, 0, NULL, NULL );
		}
		else if( idStr::Icmp( arg, "discarddef" ) == 0 )
		{
			QueueAction( DLE_ACTION_PROMPT_DISCARD_DEF, 0, NULL, NULL );
		}
		else if( idStr::Icmp( arg, "abandon" ) == 0 )
		{
			QueueAction( DLE_ACTION_PROMPT_ABANDON, 0, NULL, NULL );
		}
		else if( idStr::Icmp( arg, "savedef" ) == 0 )
		{
			QueueAction( DLE_ACTION_PROMPT_SAVE_DEF, 0, NULL, NULL );	//puncho - DLE5 (R-DLE-7)
		}
		else if( idStr::Icmp( arg, "reloaddef" ) == 0 )
		{
			QueueAction( DLE_ACTION_PROMPT_RELOAD_DEF, 0, NULL, NULL );	//puncho - DLE r5 (AXDLE5-4)
		}
		else if( idStr::Icmp( arg, "cancel" ) == 0 )
		{
			CancelPrompt();	//puncho - DLE r3 (AXDLEBR-4): as the button cancels
		}
	}
	//puncho - DLE5 (R-DLE-6, R-DLE-7): the definition scope: def set <name> <metres> | clear <name> | save | discard
	// | reload
	else if( idStr::Icmp( what, "def" ) == 0 )
	{
		const char* name = args.Argv( 3 );
		if( idStr::Icmp( arg, "set" ) == 0 )
		{
			QueueDefinition( DLE_ACTION_DEF_SET, name, ( float )atof( args.Argv( 4 ) ) );
		}
		else if( idStr::Icmp( arg, "clear" ) == 0 )
		{
			QueueDefinition( DLE_ACTION_DEF_CLEAR, name, 0.0f );
		}
		else if( idStr::Icmp( arg, "save" ) == 0 )
		{
			QueueDefinition( DLE_ACTION_DEF_SAVE, "", 0.0f );
		}
		else if( idStr::Icmp( arg, "discard" ) == 0 )
		{
			QueueDefinition( DLE_ACTION_DEF_DISCARD, "", 0.0f );
		}
		else if( idStr::Icmp( arg, "reload" ) == 0 )
		{
			QueueDefinition( DLE_ACTION_DEF_RELOAD, "", 0.0f );
		}
		else
		{
			common->Printf( "dle_do def set <name> <metres> | clear <name> | save | discard | reload\n" );
		}
	}
	//puncho - DLE6 (R-DLE-9): the selected speaker's reach and dB: speaker reach <metres>|inherit, speaker db <dB>|inherit;
	// acquire [ordinal] takes its live channel for CHANNEL readouts, raw goes back to RAW
	else if( idStr::Icmp( what, "speaker" ) == 0 )
	{
		const char* value = args.Argv( 3 );
		const int set = ( idStr::Icmp( value, "inherit" ) == 0 ) ? 0 : 1;
		if( idStr::Icmp( arg, "reach" ) == 0 || idStr::Icmp( arg, "db" ) == 0 )
		{
			QueueSpeakerValue( ( idStr::Icmp( arg, "reach" ) == 0 ) ? DLE_ACTION_SPEAKER_REACH : DLE_ACTION_SPEAKER_DB, set, ( float )atof( value ) );
		}
		else
		{
			common->Printf( "dle_do speaker reach <metres>|inherit | db <dB>|inherit\n" );
		}
	}
	else if( idStr::Icmp( what, "acquire" ) == 0 || idStr::Icmp( what, "raw" ) == 0 )
	{
		QueueAction( DLE_ACTION_ACQUIRE, ( idStr::Icmp( what, "raw" ) == 0 ) ? -1 : atoi( arg ), NULL, NULL );
	}
	else if( idStr::Icmp( what, "gizmo" ) == 0 )
	{
		if( idStr::Icmp( arg, "scale" ) == 0 )
		{
			gizmoOp = 1;
		}
		else if( idStr::Icmp( arg, "move" ) == 0 || idStr::Icmp( arg, "translate" ) == 0 )
		{
			gizmoOp = 0;
		}
		else
		{
			common->Printf( "dle_do gizmo move|scale\n" );
		}
	}
	else if( idStr::Icmp( what, "fly" ) == 0 )
	{
		if( closePrompt )
		{
			return;
		}
		const bool wantFly = ( atoi( arg ) != 0 );
		if( flyGrabMode != wantFly )
		{
			flyGrabMode = wantFly;
			if( flyGrabMode )
			{
				ClearDragState();
			}
			SetReleaseToolMouse( !flyGrabMode );
			ImGuiHook::ResetInputLatches();
		}
	}
	else if( idStr::Icmp( what, "origin" ) == 0 && args.Argc() >= 5 )
	{
		QueueAction( DLE_ACTION_SET_ORIGIN, 0, NULL, NULL );
		if( sessionOpen && queued.action == DLE_ACTION_SET_ORIGIN )
		{
			queued.vec.Set( ( float )atof( args.Argv( 2 ) ), ( float )atof( args.Argv( 3 ) ), ( float )atof( args.Argv( 4 ) ) );
		}
	}
	else
	{
		//puncho - DLE5 (R-DLE-7): the usage names savedef and def
		//puncho - DLE6 (R-DLE-9): and speaker, acquire and raw
		common->Printf( "dle_do: pick|place|move|play|stop|revert|save|retry|list|close|assign|shader <name>|placeloop <0|1>|"
						"loop <0|1>|select <name>|prompt save|discard|discarddef|savedef|reloaddef|abandon|cancel|def ...|"
						"speaker reach|db ...|acquire [ordinal]|raw|gizmo move|scale|fly <0|1>|origin <x> <y> <z>\n" );
	}
}

// Keep UI numeric inputs synced when selection, shader target, or discard changes
void SoundEditor::SyncEditorInputs()
{
	if( forceInputSync || !DleSameHandle( syncedSpeaker, selected ) )
	{
		syncedSpeaker = selected;
		if( DleHasHandle( selected ) )
		{
			speakerReachInput = ( speakerInputs.speakerM > 0.0f )
				? speakerInputs.speakerM
				: ( ( speakerReadout && speakerResult.reachM > 0.0f ) ? ( float )speakerResult.reachM : 20.0f );
			speakerDbInput = speakerInputs.volumeDb;
			speakerOriginInput = selectedDraftOrigin;
		}
	}
	const char* target = DefinitionTarget();
	if( forceInputSync || syncedDefTarget.Icmp( target ) != 0 )
	{
		syncedDefTarget = target;
		if( target[ 0 ] != '\0' )
		{
			bool found = false;
			for( int i = 0; i < defDraft.Num(); i++ )
			{
				if( defDraft[ i ].name.Icmp( target ) == 0 && !defDraft[ i ].clear )
				{
					defReachInput = defDraft[ i ].metres;
					found = true;
					break;
				}
			}
			if( !found )
			{
				const idList<sndEnergyRow_t>& committed = SndEnergy_Committed();
				for( int i = 0; i < committed.Num(); i++ )
				{
					if( committed[ i ].name.Icmp( target ) == 0 )
					{
						defReachInput = committed[ i ].metres;
						found = true;
						break;
					}
				}
			}
			if( !found )
			{
				defReachInput = ( definitionReadout && definitionResult.reachM > 0.0f ) ? ( float )definitionResult.reachM : 20.0f;
			}
		}
	}
	forceInputSync = false;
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
	if( ImGui::SliderFloat( "Volume (dB)", &volDb, DB_SILENCE, 0.0f, "%.1f dB" ) )
	{
		cvarSystem->SetCVarFloat( "s_volume_dB", volDb );
	}
	ImGui::SameLine();
	bool muted = ( soundSystem != NULL ) && soundSystem->IsUserMuted();
	if( ImGui::Checkbox( "Mute", &muted ) && soundSystem != NULL )
	{
		soundSystem->SetUserMute( muted );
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
	ImGui::BeginDisabled( !acousticsOn );
	bool earlyEchoes = cvarSystem->GetCVarBool( "s_acousticEarlyEchoes" );
	if( ImGui::Checkbox( "Early Echoes", &earlyEchoes ) )
	{
		cvarSystem->SetCVarBool( "s_acousticEarlyEchoes", earlyEchoes );
	}
	if( !acousticsOn && ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
	{
		ImGui::SetTooltip( "Needs Baked Acoustics (s_acoustics) on." );
	}
	ImGui::SameLine();
	ImGui::BeginDisabled( !earlyEchoes );
	bool srcEchoes = cvarSystem->GetCVarBool( "s_acousticSourceEchoes" );
	if( ImGui::Checkbox( "Source Echoes", &srcEchoes ) )
	{
		cvarSystem->SetCVarBool( "s_acousticSourceEchoes", srcEchoes );
	}
	ImGui::EndDisabled();
	if( ( !acousticsOn || !earlyEchoes ) && ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
	{
		ImGui::SetTooltip( "%s", !acousticsOn ? "Needs Baked Acoustics (s_acoustics) on." : "Needs Early Echoes on." );
	}

	float revSend = cvarSystem->GetCVarFloat( "s_acousticReverbSend" );
	ImGui::SetNextItemWidth( 190.0f );
	if( ImGui::SliderFloat( "Reverb Send", &revSend, 0.0f, 2.0f, "%.2f" ) )
	{
		cvarSystem->SetCVarFloat( "s_acousticReverbSend", revSend );
	}
	if( !acousticsOn && ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
	{
		ImGui::SetTooltip( "Needs Baked Acoustics (s_acoustics) on." );
	}
	ImGui::EndDisabled();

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
	ImGui::BeginDisabled( !acousticsOn );
	auto ShowBit = [&]( const char* label, int bit, bool sameLine )
	{
		if( sameLine ) { ImGui::SameLine(); }
		bool on = ( showBits & bit ) != 0;
		if( ImGui::Checkbox( label, &on ) )
		{
			showBits = on ? ( showBits | bit ) : ( showBits & ~bit );
			cvarSystem->SetCVarInteger( "s_acousticsShow", showBits );
		}
		if( !acousticsOn && ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
		{
			ImGui::SetTooltip( "Needs Baked Acoustics (s_acoustics) on." );
		}
	};
	ShowBit( "Probes", 1, false );
	ShowBit( "Cells", 2, true );
	ShowBit( "Zones", 4, true );
	ShowBit( "Doors", 8, true );
	ShowBit( "Plugs", 16, false );
	ShowBit( "Rooms", 32, true );
	ShowBit( "Echoes", 64, true );
	ImGui::EndDisabled();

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
		ImGui::BeginDisabled( !eq );
		float lowDb = cvarSystem->GetCVarFloat( "s_mixLowDb" );
		ImGui::SetNextItemWidth( 190.0f );
		if( ImGui::SliderFloat( "Bass Gain (s_mixLowDb)", &lowDb, -12.0f, 12.0f, "%+.1f dB" ) )
		{
			cvarSystem->SetCVarFloat( "s_mixLowDb", lowDb );
		}
		if( !eq && ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
		{
			ImGui::SetTooltip( "Needs Master Tone EQ on." );
		}
		float highDb = cvarSystem->GetCVarFloat( "s_mixHighDb" );
		ImGui::SetNextItemWidth( 190.0f );
		if( ImGui::SliderFloat( "Treble Gain (s_mixHighDb)", &highDb, -12.0f, 12.0f, "%+.1f dB" ) )
		{
			cvarSystem->SetCVarFloat( "s_mixHighDb", highDb );
		}
		if( !eq && ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
		{
			ImGui::SetTooltip( "Needs Master Tone EQ on." );
		}
		ImGui::EndDisabled();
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

//puncho - DLE3a (R-DLE-1): BrowserOpen, BrowserRefresh, ApplyBrowserFilter and DrawSoundBrowser live in Browser.cpp

} //namespace ImGuiTools

#if !defined( ID_RETAIL )
//puncho - DLE r2 (AXDLEB-15): the cfg-driven checks' entry points: one queued panel command, and the session state
CONSOLE_COMMAND( dle_do, "queues one sound-editor panel command as its button would; dle_do with no argument lists them", NULL )
{
	ImGuiTools::SoundEditor::Instance().ConsoleCommand( args );
}

CONSOLE_COMMAND( dle_status, "prints the sound editor's session, selection, locator, queue and held saves", NULL )
{
	ImGuiTools::SoundEditor::Instance().PrintStatus();
}
#endif // !ID_RETAIL

#endif // USE_SOUND_MIXER
