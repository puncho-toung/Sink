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
#include "SoundEditor_local.h"

extern idCVar com_activeApp;	//puncho - DLE r2 (AXDLEB-15, -17): the focus loss the panel watches

namespace ImGuiTools
{

//puncho - DLE3c (R-DLE-3): the editable keys the baseline captures, one static table; its count is the
// header's NUM_SELECTED_KEYS
const char* const dleEditableKeys[ 11 ] =
{
	"s_shader", "s_volume", "s_energy", "s_mindistance", "s_maxdistance",
	"s_looping", "s_omni", "s_occlusion", "s_waitfortrigger", "wait", "random"
};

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
			sw->PlayShaderDirectly( NULL );
		}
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
	ApplyPendingDrag();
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
					sw->PlayShaderDirectly( c.text.c_str() );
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
				sw->PlayShaderDirectly( NULL );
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
