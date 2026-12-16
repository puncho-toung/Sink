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

// the in-game speaker and sound-energy editor (WP-DLE, step 5); it follows the light editor's shape:
// a singleton in the tools layer, driven by the editSounds command (2b) and the game's restart,
// transition and unregister paths (2e to 2h). The session state below is the handoff they build on.

#ifndef NEO_TOOLS_EDITORS_SOUNDEDITOR_H_
#define NEO_TOOLS_EDITORS_SOUNDEDITOR_H_

#if defined( USE_SOUND_MIXER )

#include <idlib/Dict.h>
#include "../../edit_public.h"

//puncho - DLE2h (R-DLE-2): the removal hook's parameter; its full class is in the callers, never in this header
class idEntity;

namespace ImGuiTools
{

//puncho - DLE r2 (AXDLEB-17): the cursor release the tools layer holds, so the session restores what it found
// rather than a hardcoded false; the body is in ImGuiTools.cpp
bool		ReleaseToolMouseState();

//puncho - DLE r2 (AXDLEB-4): the strict served-map read: the loaded level's one loose fs_basepath .map, with no
// .json, .glb or .gltf form of the name anywhere, no _extra_ents patch anywhere, and the loaded map neither glTF nor
// patched; every refusal names its file in 'why'; on success 'path' holds the .map name, 'osPath' its fs_basepath
// path and 'text' its bytes; it never parses the level; the body is in SoundMap.cpp
//puncho - DLE r5 (AXDLEBR3-2): 'physical', when given, receives the file the read opened as the file system names it (its
// final path, FileSystem.cpp's exact read): the identity compares that name, never the path string asked with; a read the
// file system cannot name is refused (DLE r3's time stamp is gone: no identity uses a time any more, AXDLEB-4)
bool		ReadServedMap( idStr& path, idStr& osPath, idStr& text, idStr& why, idStr* physical );

//puncho - DLE r5 (AXDLEB-4): what one parse read, from the lexer's own file handle and buffer (Lexer.cpp's record, taken by
// LoadMap and GetLevelMap right after their parse): the handle's path, the length and the CRC32 of the bytes parsed;
// 'valid' false when the parse read no file whole
struct dleParsedSource_t
{
	bool			valid{ false };
	idStr			path;
	int				length{ 0 };
	unsigned int	crc{ 0 };
};

//puncho - DLE6 (AXDLEB-19): a chosen sound a placement, an assignment or a definition edit may take: mounted, found without
// a default, and not defaulted (a shader its file no longer defines keeps its index and a default wrapper; a name with no
// source, or a failed parse, is defaulted too); NULL with the reason otherwise
inline const idSoundShader* DleUsableSound( const char* name, idStr& why )
{
	const idSoundShader* shader = ( name != NULL && name[ 0 ] != '\0' ) ? declManager->FindSound( name, false ) : NULL;
	if( shader == NULL )
	{
		why.Format( "'%s' is not a mounted sound", ( name != NULL ) ? name : "" );
		return NULL;
	}
	if( shader->GetState() == DS_DEFAULTED )
	{
		why.Format( "'%s' is defaulted: its file no longer defines it, it has no source, or it failed to parse", shader->GetName() );
		return NULL;
	}
	return shader;
}

//puncho - DLE r2 (AXDLEB-11): the one origin text the map, the in-memory map and the live spawn keys share: each
// component the shortest decimal the engine's readers turn back into the same float; the body is in SoundMap.cpp
void		DleFormatOrigin( const idVec3& v, idStr& out );

//puncho - DLE2a (R-DLE-2): the outcome of a close request, the result SetSessionOpen( false, ... ) returns
enum ESoundCloseResult : int	//puncho - DLE2e (R-DLE-2): fixed int type; SysCmds.h forward-declares it
{
	SOUND_CLOSED,		//puncho - DLE2a (R-DLE-2): the session closed clean (or the close found nothing to close)
	SOUND_CANCELLED,	//puncho - DLE2a (R-DLE-4): a dirty draft the designer chose to keep; nothing changed
	SOUND_FORCED		//puncho - DLE2a (R-DLE-4): a dirty draft was discarded by a forced close
};

//puncho - DLE r2 (AXDLEB-16): what an ordinary close was asked for; a dirty draft keeps the request until the prompt
// resolves every scope (then it completes) or is cancelled (then it is forgotten and the tool stays)
enum EDLERequest
{
	DLE_REQUEST_NONE = 0,
	DLE_REQUEST_CLOSE,		// editSounds or the window X
	DLE_REQUEST_LIGHT,		// editLights: the light editor opens once the sound session closed
	DLE_REQUEST_AF,			// editAFs: the AF editor opens once the sound session closed
	DLE_REQUEST_SELECT		// a pick or a list row naming another speaker
};

//puncho - DLE3a (R-DLE-1): the panel's button actions; the buttons and dle_do only queue these, and the game tic's
// RunTic sends them (DLE r2, AXDLEB-1, -15)
enum EDLEAction
{
	DLE_ACTION_PICK = 1,
	DLE_ACTION_PLACE,
	DLE_ACTION_MOVE,
	DLE_ACTION_PLAY,
	DLE_ACTION_STOP,
	DLE_ACTION_DISCARD,	//puncho - DLE3g (R-DLE-4): the panel's Revert queues it; DoAction runs DiscardDraft
	DLE_ACTION_SAVE_MAP,	//puncho - DLE4c (R-DLE-5): the panel's Save Map button queues it; DoAction runs the
	// save and the reconcile over it
	DLE_ACTION_RETRY_RECONCILE,	//puncho - DLE4d (R-DLE-5): the panel's Retry queues it after a save that wrote
	// the disk and failed to reconcile; DoAction runs the reconcile alone
	DLE_ACTION_SELECT,		//puncho - DLE r2 (AXDLEB-15): a list row; the command's target is the row's speaker
	DLE_ACTION_LIST,		//puncho - DLE r2 (AXDLEB-15): the List button's refill, out of the ImGui drawing
	DLE_ACTION_CLOSE,		//puncho - DLE r2 (AXDLEB-15): the window X, a versioned close in place of a posted toggle
	DLE_ACTION_ASSIGN,		//puncho - DLE r2 (AXDLEB-20): the chosen shader onto the selected speaker
	DLE_ACTION_LOOP,		//puncho - DLE r2 (AXDLEB-20): arg 1 adds the local s_looping 1, arg 0 clears it
	DLE_ACTION_PROMPT_SAVE,		//puncho - DLE r2 (AXDLEB-16): the prompt's Save Map, then the request
	DLE_ACTION_PROMPT_DISCARD_MAP,	//puncho - DLE r2 (AXDLEB-16): the prompt's map Discard, then the request
	DLE_ACTION_PROMPT_DISCARD_DEF,	//puncho - DLE r2 (AXDLEB-16): the prompt's definition Discard (no writer yet)
	DLE_ACTION_PROMPT_ABANDON,	//puncho - DLE r2 (AXDLEB-9): the prompt gives up a pending in-memory reconcile
	DLE_ACTION_PROMPT_SAVE_DEF,	//puncho - DLE5 (R-DLE-7): the prompt's Save Definition, then the request
	DLE_ACTION_DEF_SET,		//puncho - DLE5 (R-DLE-6): the definition draft's reach of the command's name, 'value' metres
	DLE_ACTION_DEF_CLEAR,	//puncho - DLE5 (R-DLE-6): the definition draft's inherit (no row) for the command's name
	DLE_ACTION_DEF_SAVE,	//puncho - DLE5 (R-DLE-7): Save Definition: the committed table with the draft over it
	DLE_ACTION_DEF_DISCARD,	//puncho - DLE5 (R-DLE-7): the definition draft discarded, the committed table playing again
	DLE_ACTION_DEF_RELOAD,	//puncho - DLE5 (R-DLE-6): the table read again from the selected root (no draft only)
	DLE_ACTION_PROMPT_RELOAD_DEF,	//puncho - DLE r5 (AXDLE5-4): the prompt's Reload of an unverified table and the request
	DLE_ACTION_SPEAKER_REACH,	//puncho - DLE6 (R-DLE-9): arg 1 sets the selected speaker's reach, 'value' m; 0 Inherit
	DLE_ACTION_SPEAKER_DB,		//puncho - DLE6 (R-DLE-9): arg 1 sets its dB to 'value', 0 Inherit (the shader's dB)
	DLE_ACTION_ACQUIRE,			//puncho - DLE6 (R-DLE-9): arg >= 0 acquires its live channel at that ordinal, -1 back to RAW
	DLE_ACTION_PREVIEW_PLAY,	// Explicit user click audition of chosenShader (never triggered by browsing)
	DLE_ACTION_PREVIEW_STOP,	// Stop explicit audition preview
	DLE_ACTION_EDIT_KEY,		// Edit any editable speaker key ("key=value" in text)
	DLE_ACTION_SET_ORIGIN,		// Fine-nudge selected speaker origin to queued.vec
	DLE_ACTION_TELEPORT,		// Teleport player near the selected speaker
	DLE_ACTION_PICK_RAY			// Pick speaker under mouse-cursor world ray (vec = origin, vec2 = dir)
};

//puncho - DLE r2 (AXDLEB-15): one queued panel command, versioned by the session and the world it was asked in and
// naming the speaker it acts on; the game tic runs it or drops it, never the ImGui drawing
struct dleCommand_t
{
	int					action;		// EDLEAction, 0 for none
	int					token;		// the session it was queued in
	int					generation;	// the world it was queued in
	dleSpeakerHandle_t	target;		// the speaker it acts on, 0/0 for none
	int					arg;
	idStr				text;		// a shader or speaker name the command carries
	//puncho - DLE r3 (AXDLEBR-4): the prompt outstanding when it was queued: its serial, request and target; a prompt
	// answer runs only while that same prompt is
	int					prompt;
	int					request;
	dleSpeakerHandle_t	requestTarget;
	//puncho - DLE5 (R-DLE-6): a definition reach the command carries, in metres
	float				value;
	idVec3				vec;		// origin payload for DLE_ACTION_SET_ORIGIN / ray origin for DLE_ACTION_PICK_RAY
	idVec3				vec2;		// ray direction payload for DLE_ACTION_PICK_RAY
};

//puncho - DLE r2 (AXDLEB-15): why a queued command may not run, NULL when it may: another session, another world, or
// (for a command on the selection) a selection that is not the one it was queued for
inline const char* DleCommandStale( const dleCommand_t& c, int token, int generation, const dleSpeakerHandle_t& selected,
									bool onSelection )
{
	if( c.token != token )
	{
		return "it was queued by another session";
	}
	if( c.generation != generation )
	{
		return "it was queued in another world";
	}
	if( onSelection && ( c.target.worldEpoch != selected.worldEpoch || c.target.spawnId != selected.spawnId ) )
	{
		return "the selection changed after it was queued";
	}
	return NULL;
}

//puncho - DLE r3 (AXDLEBR-4): why a queued prompt answer may not run, NULL when it may: the prompt it answered is no
// longer the one outstanding (closed, cancelled, reopened, or asked for another request or target)
inline const char* DlePromptAnswerStale( const dleCommand_t& c, bool promptOpen, int serial, int request,
		const dleSpeakerHandle_t& requestTarget )
{
	if( !promptOpen || c.prompt != serial )
	{
		return "the prompt it answered is no longer open";
	}
	if( c.request != request || c.requestTarget.worldEpoch != requestTarget.worldEpoch
			|| c.requestTarget.spawnId != requestTarget.spawnId )
	{
		return "the prompt now asks for another request";
	}
	return NULL;
}

//puncho - DLE r2 (AXDLEB-1): the rendered-frame latch of the tic dispatch: true for the first tic of a frame number,
// false for the rest of that frame's tics and for a frame that ran none
inline bool DleTakeFrame( int& lastFrame, int frameNumber )
{
	if( lastFrame == frameNumber )
	{
		return false;
	}
	lastFrame = frameNumber;
	return true;
}

//puncho - DLE r2 (AXDLEB-7): the gameplay saves a dirty draft holds: one request per scrubbed slot and world (an empty
// slot is a slot of its own), posted under a bounded id once both scopes resolve, consumed exactly once by the replay,
// kept on a re-dirty or a Cancel and dropped by a forced exit or a retired world
static const int DLE_MAX_HELD_SAVES = 8;
static const int DLE_MAX_HOLD_ID = 999999;	// six digits: the posted command never grows with the slot

enum dleHoldState_t
{
	DLE_HOLD_FREE = 0,
	DLE_HOLD_WAITING,	// held: the draft is dirty
	DLE_HOLD_POSTED		// released: the frame boundary runs it (DLE r3, AXDLEBR-8: never the command buffer)
};

struct dleHeldSave_t
{
	int			state;
	int			id;
	int			generation;
	idStr		slot;
};

class dleSaveHolds_t
{
public:
	dleHeldSave_t	entries[ DLE_MAX_HELD_SAVES ];
	int				lastId;

	void Clear()
	{
		for( int i = 0; i < DLE_MAX_HELD_SAVES; i++ )
		{
			entries[ i ].state = DLE_HOLD_FREE;
			entries[ i ].id = 0;
			entries[ i ].generation = 0;
			entries[ i ].slot.Clear();
		}
		lastId = 0;
	}

	int Count() const
	{
		int count = 0;
		for( int i = 0; i < DLE_MAX_HELD_SAVES; i++ )
		{
			count += ( entries[ i ].state != DLE_HOLD_FREE ) ? 1 : 0;
		}
		return count;
	}

	// holds 'slot' for 'generation': the slot's entry of that world is kept (a posted one waits again), else a free
	// entry takes it; false when all are taken, and nothing changes then
	bool Hold( const char* slot, int generation )
	{
		int freeEntry = -1;
		for( int i = 0; i < DLE_MAX_HELD_SAVES; i++ )
		{
			dleHeldSave_t& e = entries[ i ];
			if( e.state == DLE_HOLD_FREE )
			{
				freeEntry = ( freeEntry < 0 ) ? i : freeEntry;
				continue;
			}
			if( e.generation == generation && e.slot.Icmp( slot ) == 0 )
			{
				e.state = DLE_HOLD_WAITING;
				return true;
			}
		}
		if( freeEntry < 0 )
		{
			return false;
		}
		dleHeldSave_t& e = entries[ freeEntry ];
		e.state = DLE_HOLD_WAITING;
		e.generation = generation;
		e.slot = slot;
		e.id = NextId();
		return true;
	}

	// every waiting entry of 'generation' turns posted; their ids go to 'ids'; returns how many
	int Post( int generation, int* ids, int maxIds )
	{
		int count = 0;
		for( int i = 0; i < DLE_MAX_HELD_SAVES && count < maxIds; i++ )
		{
			dleHeldSave_t& e = entries[ i ];
			if( e.state == DLE_HOLD_WAITING && e.generation == generation )
			{
				e.state = DLE_HOLD_POSTED;
				ids[ count++ ] = e.id;
			}
		}
		return count;
	}

	//puncho - DLE r3 (AXDLEBR-8): the id of the first posted entry of 'generation', the one the frame boundary runs
	// next; 0 when none is posted
	int FirstPosted( int generation ) const
	{
		for( int i = 0; i < DLE_MAX_HELD_SAVES; i++ )
		{
			if( entries[ i ].state == DLE_HOLD_POSTED && entries[ i ].generation == generation )
			{
				return entries[ i ].id;
			}
		}
		return 0;
	}

	// the replay of 'id': -1 no posted entry has it, -2 it was asked in another world (dropped), 0 the draft is dirty
	// again (it waits for the next resolution), 1 consumed: 'slot' holds it and the entry is free
	int Consume( int id, int generation, bool dirty, idStr& slot )
	{
		for( int i = 0; i < DLE_MAX_HELD_SAVES; i++ )
		{
			dleHeldSave_t& e = entries[ i ];
			if( e.state != DLE_HOLD_POSTED || e.id != id )
			{
				continue;
			}
			if( e.generation != generation )
			{
				e.state = DLE_HOLD_FREE;
				e.slot.Clear();
				return -2;
			}
			if( dirty )
			{
				e.state = DLE_HOLD_WAITING;
				return 0;
			}
			slot = e.slot;
			e.state = DLE_HOLD_FREE;
			e.slot.Clear();
			return 1;
		}
		return -1;
	}

	// a replay the save entry refused only for a save in progress: the slot held again and posted at once (an entry of
	// that slot and world already held is the one posted); its id, or -1 when the table is full (DLE r3, AXDLEBR-8: the
	// replay consumed the entry just before, so one is always free)
	int HoldPosted( const char* slot, int generation )
	{
		if( !Hold( slot, generation ) )
		{
			return -1;
		}
		for( int i = 0; i < DLE_MAX_HELD_SAVES; i++ )
		{
			dleHeldSave_t& e = entries[ i ];
			if( e.state != DLE_HOLD_FREE && e.generation == generation && e.slot.Icmp( slot ) == 0 )
			{
				e.state = DLE_HOLD_POSTED;
				return e.id;
			}
		}
		return -1;
	}

	// a forced exit or a retired world: every entry, waiting or posted, is dropped; returns how many
	int Invalidate()
	{
		const int count = Count();
		for( int i = 0; i < DLE_MAX_HELD_SAVES; i++ )
		{
			entries[ i ].state = DLE_HOLD_FREE;
			entries[ i ].slot.Clear();
		}
		return count;
	}

private:
	// the next id no live entry holds, 1 to DLE_MAX_HOLD_ID, wrapping: at most eight are ever in use
	int NextId()
	{
		for( ;; )
		{
			lastId = ( lastId >= DLE_MAX_HOLD_ID ) ? 1 : lastId + 1;
			bool used = false;
			for( int i = 0; i < DLE_MAX_HELD_SAVES; i++ )
			{
				used = used || ( entries[ i ].state != DLE_HOLD_FREE && entries[ i ].id == lastId );
			}
			if( !used )
			{
				return lastId;
			}
		}
	}
};

//puncho - DLE2a (R-DLE-2): the sound editor's session; the light editor's editorOpen state, grown to
// carry the two draft scopes and the world epoch the 2e to 2h paths compare
class SoundEditor
{
private:
	//puncho - DLE2a (R-DLE-2): open or not; SetSessionOpen is the only writer
	bool		sessionOpen;

	//puncho - DLE2a (R-DLE-2): the session identity; it changes on every open so a dispatch can drop input
	// queued by an earlier session (0 = never opened)
	int			sessionToken;

	//puncho - DLE2a (R-DLE-2): the world epoch this session was opened in; -1 while none is valid (never
	// opened, or a forced close invalidated it); a clean open stamps it from 2e's current world generation,
	// so a same-world close and reopen keep the same epoch
	int			worldEpoch;

	//puncho - DLE2e (R-DLE-4): the current world generation; 2e and 2g advance it on every map teardown and
	// local restart, whether or not a session is open
	int			worldGeneration;

	//puncho - DLE2a (R-DLE-4): the map scope is dirty: a speaker's pose, shader or flags changed since capture
	bool		mapDirty;

	//puncho - DLE2a (R-DLE-4): the definition scope is dirty: an energy-overrides row changed since capture
	bool		defDirty;

	//puncho - DLE5 (R-DLE-4, R-DLE-6): the definition draft: one edit per definition name (any case), a reach in metres
	// or inherit, over the committed table; DL's rows play it at once (RefreshDistance), Save Definition writes it,
	// Discard puts the committed table back; 'defDirty' is true exactly while it holds an edit
	struct dleDefinitionEdit_t
	{
		idStr		name;
		bool		clear{ false };
		float		metres{ 0.0f };
	};
	idList<dleDefinitionEdit_t>	defDraft;

	//puncho - DLE5 (R-DLE-7): the last definition command's outcome for the panel, and the reach box's metres
	idStr		defMessage;
	float		defReachInput;

	//puncho - DLE6 (R-DLE-8): the inspector's readouts, taken once a rendered frame in the tic (never in the draw): the
	// selected speaker's inputs and its answer (RAW, or CHANNEL while the acquired allocation answers), the definition's
	// RAW answer and its shader's dB, the law they were evaluated in and the listener's distance from the speaker
	dleSpeakerDistance_t	speakerInputs;
	bool					speakerReadout;
	bool					speakerReadoutChannel;
	sndDistanceResult_t		speakerResult;
	bool					definitionReadout;
	sndDistanceResult_t		definitionResult;
	float					definitionDb;
	idStr					readoutDefinition;	// the canonical name the definition readout answers for
	int						readoutMode;
	double					readoutDistanceM;
	//puncho - DLE6 (R-DLE-9): the allocation acquired for CHANNEL readouts: its world, emitter and id, used together and
	// validated by DL on every use; an expired one goes back to RAW and must be acquired again
	bool					channelHeld;
	const idSoundWorld*		channelWorld;
	const idSoundEmitter*	channelEmitter;
	uint64					channelId;
	idStr					speakerMessage;
	float					speakerReachInput;
	float					speakerDbInput;

	//puncho - DLE2a (R-DLE-2): a forced close was asked by InvalidateSession and not yet run; the next tic runs
	// it, and a second editor cannot take input while it is set
	bool		closePending;

	//puncho - DLE r2 (AXDLEB-17): the cursor release the tools layer held when the session opened
	bool		prevCursorReleased;

	//puncho - DLE2a (R-DLE-2): the noclip latch; the local player's noclip before the session opened; the
	// close path restores it directly (DLE r2, AXDLEB-17: the cheat-gated noclip command can refuse a dead player)
	bool		prevNoclip;

	//puncho - DLE r2 (AXDLEB-15): the one queued command; a later queue replaces it, the tic consumes it
	dleCommand_t	queued;

	//puncho - DLE r2 (AXDLEB-1): the frame number the tic dispatch last ran in
	int			dispatchFrame;

	//puncho - DLE r2 (AXDLEB-15, -17): the application had the focus at the last panel draw
	//puncho - DLE r3 (AXDLEBR-5): or at the last frame boundary or tic, whichever looked last (ObserveFocus)
	bool		hadAppFocus;

	//puncho - DLE r2 (AXDLEB-7): the held gameplay saves, which outlive a clean close until their replay runs
	dleSaveHolds_t	holds;

	//puncho - DLE3a (R-DLE-1): the browser's name snapshot: one pass over the mounted decl names, sorted
	// once on open or refresh; no wrapper allocated, no shader parsed, no sample loaded
	idList<idStr>	browserNames;

	//puncho - DLE3a (R-DLE-1): the rows the current filter keeps; indices into browserNames
	idList<int>		browserRows;

	//puncho - DLE3a (R-DLE-1): the filter box text, and the filter as last applied to the snapshot
	char			browserFilter[ 128 ];
	idStr		browserFilterApplied;

	//puncho - DLE3a (R-DLE-1): the selected row, an index into browserNames, -1 for none
	int			browserSelected;

	//puncho - DLE3a (R-DLE-1): the name the next Place or assignment uses; empty until a row is chosen
	idStr		chosenShader;

	//puncho - DLE r2 (AXDLEB-20): whether the next Place adds the local s_looping 1; the panel's checkbox
	bool		placeLoop;

	//puncho - DLE3c (R-DLE-3): the selected speaker: 0/0 while none; its runtime name; read-only while the
	// loaded map holds no block of its authored identity (DLE r2, AXDLEB-10: name, class and spawn origin)
	dleSpeakerHandle_t	selected;
	idStr		selectedName;
	bool		selectedReadOnly;
	idStr		selectedReadOnlyWhy;

	//puncho - DLE3c (R-DLE-3): true while the selection is a speaker this session placed and no save has
	// written it; clearing such a selection also cleans the map scope its placement dirtied
	bool		selectedProvisional;

	//puncho - DLE r2 (AXDLEB-13): the baseline a discard restores: for each editable key, one static name table in
	// the .cpp, the block's authored presence and value (what a save compares) and the live spawn argument's
	// presence and value (what a discard puts back); the pose; the playback
	static const int	NUM_SELECTED_KEYS = 11;
	struct dleKeyBaseline_t
	{
		bool		authored{ false };
		idStr		authoredValue;
		bool		live{ false };
		idStr		liveValue;
	};
	dleKeyBaseline_t	selectedKeys[ NUM_SELECTED_KEYS ];
	//puncho - DLE r3 (AXDLEBR-9): the pose a discard restores is the origin alone, in world coordinates: the draft
	// never edits the axis, so the axis is neither captured nor put back
	idVec3		selectedOrigin;
	bool		selectedWasPlaying;
	bool		selectedWasTimerOn;

	//puncho - DLE r2 (AXDLEB-20): the selected speaker's current shader and the flags it gives every use
	// (a looping shader loops whatever s_looping says), read in the tic for the panel to show
	idStr		selectedShader;
	int			selectedShaderFlags;

	//puncho - DLE3d (R-DLE-3): the draft pose origin: where the selection's speaker is after a 3d move;
	// it starts at the captured pose, and the baseline pose above stays as captured for 3g's Discard
	idVec3		selectedDraftOrigin;

	//puncho - DLE r2 (AXDLEB-20): the draft's key edits, key to new value ("" deletes): only these and a changed
	// origin are spliced, and only these are put back by a discard
	idDict		draftKeys;

	//puncho - DLE4b (R-DLE-5): the save's locator: the loaded-map block of the speaker's authored identity (DLE r2,
	// AXDLEB-2, -10: found in the loaded map without a parse, by name, class and spawn origin, or for an unnamed
	// speaker by class and origin within 0.125), its ordinal and the map object it was found in; the served base's
	// length and CRC32, the patch state and the loaded map's entity count, so a save can tell a changed disk
	bool			locatorValid;
	int				locatorOrdinal;
	const idMapFile*	locatorMap;
	idStr			locatorClassname;
	idStr			locatorName;
	idVec3			locatorDiskOrigin;
	bool			locatorBaseValid;
	int				locatorBaseLength;
	unsigned int	locatorBaseCRC;
	int				locatorEntityCount;
	idStr			locatorBaseWhy;
	//puncho - DLE r5 (AXDLEBR3-2): the file the fingerprint was verified in, as the file system names it; Save Map writes
	// only while the served name still resolves to it (an identical copy elsewhere or a case-only twin is another file)
	idStr			locatorPhysical;

	//puncho - DLE4d (R-DLE-5): the last save's outcome for the panel's line under the buttons
	idStr		saveMessage;

	//puncho - DLE4d (R-DLE-5): the path the last successful save wrote the speaker to
	idStr		lastSavePath;

	//puncho - DLE r2 (AXDLEB-9): true from the moment a save replaced the map file until the in-memory map holds the
	// frozen record; no edit, discard or second write crosses it, and Retry reconciles 'commit' alone
	bool			reconcilePending;
	dleMapCommit_t	commit;

	//puncho - DLE r3 (AXDLEB-9, AXDLEBR-1, -2): the rest of the record, frozen at the rename with it: the speaker and the
	// world it was saved in, the bytes written (their length and CRC32: the identity the next save and a Retry compare,
	// never a fresh sample of the disk), whether the read after the rename failed (Retry must find those bytes first),
	// and the live shader and loop the speaker had (Retry finds them unchanged before it advances the baseline). The
	// record outlives a forced close and the session: gameplay saves and their replays wait while it is pending, until
	// a reconcile succeeds or the map reloads. 'commitLeftPending' is Abandon's: the session may close, the record stays
	dleSpeakerHandle_t	commitSpeaker;
	int				commitGeneration;
	bool			commitUnverified;
	bool			commitLeftPending;
	bool			commitShaderPresent;
	bool			commitLoopPresent;
	//puncho - DLE r4 (DR-611): a Save Map published a speaker in this map load (reconciled, pending or unverified): the
	// file holds what the world's gameplay state does not, so gameplay saves are refused until the next map load; no
	// editor speaker is bound to a world-store row (round 3's slot reservations are gone with that binding)
	bool			mapEdited;
	int				commitWrittenLength;
	unsigned int	commitWrittenCRC;
	idStr			commitShader;
	idStr			commitLoop;

	//puncho - DLE r3 (AXDLEB-4): the identity of the served file the editor knows for the loaded map; the selection's
	// fingerprint is taken only from a disk that matches it, so a file changed since the load is never adopted
	//puncho - DLE r4 (AXDLEB-4): taken at the gameplay parse (LoadMap's RecordLevelSource), never from the map object or
	// the time an editor's reparse (GetLevelMap) gives the level: the physical file the level was read from ('sourcePath')
	// and its content's length and CRC32, or once this editor saved, the bytes it wrote; with none ('sourceValid' false,
	// 'sourceWhy' says why) Save Map is unavailable. 'sourceReparsed': an editor's reparse replaced the map object since,
	// so a later load that reuses that object takes the identity afresh
	//puncho - DLE r5 (AXDLEB-4, AXDLEBR3-2): the length and CRC32 are the parse's own (the lexer's buffer, not a read after
	// it), and 'sourcePath' is the physical file as the file system names it: the parse's handle path resolved when the
	// identity is recorded, then the file each publication actually reached; 'reparsedSource' is an editor's reparse's
	// record, which a load reusing that map object takes
	bool			sourceValid;
	bool			sourceWritten;
	bool			sourceReparsed;
	idStr			sourcePath;
	int				sourceLength;
	unsigned int	sourceCRC;
	idStr			sourceWhy;
	dleParsedSource_t	reparsedSource;

	//puncho - DLE4e (R-DLE-4): the prompt Draw shows while an ordinary close or switch waits for the dirty
	// scopes; DLE r2 (AXDLEB-16): the request it completes once every scope resolves
	bool		closePrompt;
	int			request;
	dleSpeakerHandle_t	requestTarget;
	idStr		requestName;

	//puncho - DLE r3 (AXDLEBR-4): the prompt's serial: it changes whenever the prompt opens, its request or target
	// changes, or it closes, so a queued answer can tell the prompt it was given in
	int			promptSerial;

	//puncho - DLE3c (R-DLE-3): the small cached list the panel's List button refills through ListSpeakers,
	// at most 256 rows of a handle and the runtime name the list wrote; DLE r2 (AXDLEB-22): with the total
	// the world holds, so a truncated list says so
	static const int	MAX_LISTED_SPEAKERS = 256;
	dleSpeakerHandle_t	speakerList[ MAX_LISTED_SPEAKERS ];
	idStr		speakerListNames[ MAX_LISTED_SPEAKERS ];
	int			speakerListCount;
	int			speakerListTotal;
	char		speakerFilter[ 128 ];
	bool		speakerListAutoPending;

	// Live playback state & UI input sync caches
	bool		selectedIsPlaying;
	bool		selectedIsTimerOn;
	dleSpeakerHandle_t	syncedSpeaker;
	idStr		syncedDefTarget;
	bool		forceInputSync;
	idVec3		speakerOriginInput;
	float		speakerMinDistInput;
	float		speakerMaxDistInput;
	float		speakerWaitInput;
	float		speakerRandomInput;

	// Cached falloff curve points (populated in RefreshReadouts via SND_DISTANCE_QUERY_RESOLVED; zero QueryDistance in Draw)
	static const int	CURVE_STEPS = 48;
	bool		curveCacheValid;
	int			curveCacheMode;
	bool		curveCacheBypass;
	float		curveCacheMaxRangeM;
	double		curveCacheNearM;
	double		curveCacheReachM;
	double		curveCacheLegacyMinM;
	double		curveCacheLegacyMaxM;
	float		curveCacheActiveDb[ CURVE_STEPS + 1 ];
	float		curveCacheOtherDb[ CURVE_STEPS + 1 ];

	// Viewport 3D speaker visualization & Audio Recorder tab UI state
	bool		showWorldDebug;
	bool		showRangeSpheres;
	char		recordTag[ 64 ];
	bool		recordApplyMaster;
	int			recordPending;			// 0 = none, 1 = start, 2 = stop (executed in RunTic, never inside Draw)

	// Viewport ImGuizmo positioning/scaling & free-move interaction state
	bool		selectedBound;
	int			gizmoOp;			// 0 = Translate (G), 1 = Scale/Radius (R)
	float		gizmoTranslateSnap;	// 0 = off, else grid units (1, 4, 8, 16)
	bool		gizmoDragging;
	bool		gizmoWasUsing;
	bool		gizmoMovedDuringDrag;
	idVec3		gizmoStartOrigin;
	idVec3		gizmoDragOrigin;
	float		gizmoBaseScaleM;
	float		gizmoDragPreviewM;
	float		gizmoLastSentScaleM;
	bool		flyGrabMode;		// F toggles grabbed FPS fly+crosshair pick vs visible cursor+gizmo

	// Coalesced continuous drag payload (drained every tic without clobbering discrete queued commands)
	bool				dragOriginPending;
	idVec3				dragOriginValue;
	bool				dragScalePending;
	idStr				dragScaleKey;
	float				dragScaleValue;
	bool				dragScaleQuiet;
	int					dragToken;
	int					dragGeneration;
	dleSpeakerHandle_t	dragTarget;

	// Auto-repeat and balanced down/up swallow latches for SoundEditor::KeyEvent
	static const int	NUM_SOUND_HOTKEYS = 9;
	bool				hotkeyLatched[ NUM_SOUND_HOTKEYS ];
	bool				hotkeySwallowed[ NUM_SOUND_HOTKEYS ];

	//puncho - DLE3a (R-DLE-1): the one refilter; a case-insensitive substring test over the cached names
	void		ApplyBrowserFilter( const idStr& filter );

	//puncho - DLE3a (R-DLE-1): the filter box, the row count and the clipped rows; defined in Browser.cpp
	void		DrawSoundBrowser();
	void		DrawAcousticsMixerTab();
	void		DrawRecordTab();
	void		SyncEditorInputs();
	void		DrawViewportGizmoAndPick( bool busy );
	void		ApplyPendingDrag();
	void		ClearDragState();

	SoundEditor();	//puncho - DLE2a (R-DLE-2): the singleton is reached through Instance()

	//puncho - DLE r2 (AXDLEB-15): the queued command's execution in the game tic
	void		DoAction( const dleCommand_t& c );

	//puncho - DLE r2 (AXDLEB-10, -13): the selection's capture: the authored identity's block in the loaded map,
	// the live keys, the pose, the playback and the served base's fingerprint; 'authored' (a placement's spawn
	// dictionary) stands in for the block a provisional speaker does not have yet
	void		CaptureBaseline( idEntity* ent, const idDict* authored );

	//puncho - DLE r2 (AXDLEB-16): select the handle's speaker, or ask the prompt first when a draft is unsaved
	void		RequestSelect( const dleSpeakerHandle_t& h );

	//puncho - DLE r2 (AXDLEB-16): the prompt's request, run once every scope is clean
	void		CompleteRequest();

	//puncho - DLE r2 (AXDLEB-20): one key edit on the selected speaker, applied live through the playback bridge
	void		EditSelectedKey( const char* key, const char* value );

	//puncho - DLE r2 (AXDLEB-20): an editable key as the draft authors it: the baseline's authored value with the
	// draft's edit over it; false while the key is not authored
	bool		DraftAuthored( const char* key, idStr& value ) const;

	//puncho - DLE r3 (AXDLEB-9, -16): what keeps the session from closing: an unsaved draft in either scope, or a
	// pending record Abandon has not left pending; IsDirty (the gameplay-save gate) counts every pending record
	bool		SessionDirty() const;

	//puncho - DLE r3 (AXDLEBR-4): the prompt's Cancel: the request is forgotten, the prompt's serial changes and a queued
	// answer to it is dropped, so nothing it asked can still run
	void		CancelPrompt();

	//puncho - DLE r3 (AXDLEB-9): a forced close's or a world's last chance for a pending record: one reconcile while
	// the world it was saved in still resolves its speaker; a failure keeps the record
	void		SettlePendingCommit();

	//puncho - DLE r3 (AXDLEB-4): the served file 'text' against the identity the editor knows; false with the reason in
	// 'why' when it does not match or cannot be verified; the body is in SoundMap.cpp
	//puncho - DLE r4 (AXDLEB-4): 'osPath' must be the physical file the level was parsed from, 'text' its content then
	//puncho - DLE r5 (AXDLEBR3-2): 'physical' is the served read's file as the file system names it, compared exactly
	bool		VerifySource( const idStr& physical, const idStr& text, idStr& why ) const;

	//puncho - DLE r4 (AXDLEBR-7, AXDLEBR2-2): the captured presence and value of the editable keys 'keys' put back on the
	// selected speaker 'ent', then the captured playback; a key captured present and empty is set on the speaker itself
	// (the bridge's EntityChangeSpawnArgs deletes a key given ""); false when the speaker refused
	bool		RestoreCapturedKeys( idEntity* ent, const int* keys, int numKeys );

	//puncho - DLE r2 (AXDLEB-22): the session-owned caches emptied, so a reopen shows nothing of an old world
	void		ClearSessionCaches();

	//puncho - DLE3g (R-DLE-4): the map scope's discard; a provisional speaker is stopped and deleted, an
	// existing speaker gets its changed keys, pose and playback restored; DLE r2 (AXDLEB-9): nothing is rolled
	// back across a save that replaced the map file; DLE6r2 (AXDLE6-1): 'forced' is the forced close's discard,
	// which goes on although a refused reach or dB stays where it is
	void		DiscardDraft( bool forced = false );

	//puncho - DLE4c (R-DLE-5): the panel's Save Map; it writes the selected speaker into the served
	// base .map through the strict splice and the verified replace; on refusal 'why' holds the reason and
	// nothing is written, on success the frozen commit record and 'why' the written path; the body is in
	// SoundMap.cpp
	bool		SaveSpeakerMap( idStr& why );

	//puncho - DLE r2 (AXDLEB-9): the reconcile of the frozen commit record into the loaded map, and the baseline
	// advanced over it once one exact result is verified; no disk access; the body is in SoundMap.cpp
	//puncho - DLE r3 (AXDLEB-9, AXDLEBR-2): only in the world it was saved in; an unverified record first reads the
	// file back against the written bytes (the one disk read, never a write); the live speaker must still hold the
	// frozen shader and loop; 'recapture' advances the selection's baseline (a forced close passes false)
	bool		CommitSavedSpeaker( idStr& why, bool recapture );

	//puncho - DLE4d (R-DLE-5): the panel's one save: it writes the speaker and reconciles; while a reconcile
	// is pending it re-runs the reconcile alone, never a second write
	bool		SaveAndReconcile( idStr& why );

	//puncho - DLE5 (R-DLE-6): one definition draft edit, live at once: 'name' must be a mounted sound (its canonical name
	// is the row's), a reach finite and above 0, or 'clear' for inherit; an edit equal to the committed table drops
	// out of the draft; false with the reason and nothing changed when refused; the bodies are in Inspector.cpp
	bool		EditDefinition( const char* name, bool clear, float metres, idStr& why );

	//puncho - DLE5 (R-DLE-4, R-DLE-7): the definition draft discarded: DL's rows take the committed table's reach (or
	// inherit) again for every drafted name; 'forced' (a forced close) drops the draft even if that batch is refused
	bool		DiscardDefinitionDraft( bool forced, idStr& why );

	//puncho - DLE5 (R-DLE-7): Save Definition: the committed table with the draft over it, through the verified replace;
	// a refusal keeps the draft (still playing) and says why; a published file clears it (true only when verified)
	bool		SaveDefinition( idStr& why );

	//puncho - DLE5 (R-DLE-6): the explicit reload of the selected root's table; refused while the draft holds an edit
	bool		ReloadDefinitions( idStr& why );

	//puncho - DLE r5 (AXDLE5-4): a Save Definition published a table that has not read back as written: the candidate is the
	// sound system's (snd_system.cpp), apart from the draft; the close, Discard and the held saves wait until a read
	// verifies it or an explicit Reload takes the file as it is
	bool		DefinitionUnverified() const;

	//puncho - DLE5 (R-DLE-6, R-DLE-7): the definition name the inspector edits: the selected speaker's shader, else the
	// browser's chosen one; "" for none
	const char*	DefinitionTarget() const;

	//puncho - DLE5 (R-DLE-6, R-DLE-7): the inspector's "Sound definition - all uses" section: the target's committed
	// reach and draft, Set/Inherit, Save Definition, Discard, Reload and the table's state; it only queues commands
	void		DrawDefinitionInspector( bool busy );

	//puncho - DLE5 (R-DLE-6): one definition command queued with its name and metres
	void		QueueDefinition( int action, const char* name, float metres );

	//puncho - DLE5 (R-DLE-7): dle_status's definition lines
	void		PrintDefinitionStatus() const;

	//puncho - DLE6 (R-DLE-9): one reach, dB, or stock distance key of the selected speaker ("" removes it), live through
	// the game bridge's distance edit (no restart); quiet suppresses per-frame console spam during 60 Hz gizmo drags
	void		EditSelectedDistance( const char* key, const char* value, bool quiet = false );

	//puncho - DLE6 (R-DLE-8): the readouts' refresh in the tic, the speaker section's draw, its queued values, the readout
	// lines of dle_status; the bodies are in Inspector.cpp
	void		RefreshReadouts();
	void		DrawSpeakerInspector( bool busy );
	void		QueueSpeakerValue( int action, int arg, float value );
	void		PrintReadouts() const;

public:
	static SoundEditor&	Instance();

	//puncho - DLE2a (R-DLE-2): the guarded open and the close, normal or forced. Opening a closed session
	// initialises a clean one; opening a live one is a no-op. Closing dirty and not forced records 'closeRequest'
	// (DLE r2, AXDLEB-16), shows the prompt and returns SOUND_CANCELLED; closing clean or forced restores the
	// cursor and the input latches and returns SOUND_CLOSED or SOUND_FORCED
	ESoundCloseResult	SetSessionOpen( bool open, bool forced, int closeRequest );

	//puncho - DLE2a (R-DLE-2): the owned-session test; 2b's toggle, 2c's arbitration and 2f's gate read it
	bool		IsSessionOpen() const;

	// Viewport interaction & free-flight input hooks wired from ImGuiTools.cpp
	bool		WantsViewLock() const;
	bool		AllowsMoveWhileReleased() const;
	bool		ShouldSuppressUsercmdKey( int keyNum, bool ctrlDown ) const;
	bool		KeyEvent( int keyNum, bool down );

	//puncho - DLE r2 (AXDLEB-17): the editSounds command records the local player's noclip right after the open
	void		RecordInputLatches( bool noclip );

	//puncho - DLE2b (R-DLE-2): the noclip the local player had before the session; the close path restores it
	bool		PrevNoclip() const;

	//puncho - DLE2a (R-DLE-2): the current session identity
	int			SessionToken() const;

	//puncho - DLE2a (R-DLE-2): the world epoch the session was opened in
	int			SessionEpoch() const;

	//puncho - DLE2e (R-DLE-4): the current world generation the handles and the held saves compare
	int			WorldGeneration() const;

	//puncho - DLE2e (R-DLE-4): the world's retirement on every teardown and restart, after any forced close:
	// DLE r2 (AXDLEB-6, -7): the held saves and the queued command of that world are dropped, then the
	// generation advances
	//puncho - DLE r3 (AXDLEB-9, AXDLEBR-1): a pending record gets one reconcile first; 'mapReleased' (a teardown, after
	// which the level reads the file again) then drops one still pending, while a restart keeps it (the in-memory map is
	// still the stale one)
	//puncho - DLE r4 (DR-611): a teardown also ends the refusal of gameplay saves (the next load reads the file); a
	// restart keeps it. The source identity is not dropped: the next LoadMap replaces it, or keeps it with the map
	// object it reuses
	void		AdvanceWorldGeneration( bool mapReleased );

	//puncho - DLE r4 (AXDLEB-4): LoadMap's call once the level's map object is in place: 'parsed' (it parsed the file)
	// takes the identity from the served file now, as does a reuse of an object an editor's reparse made; a reused
	// gameplay object keeps its identity. NoteLevelReparse is GetLevelMap's: it marks the object, never the identity
	//puncho - DLE r5 (AXDLEB-4): 'read' is that parse's record (the lexer's handle and buffer): the identity is it, never a
	// second read of the file; a reparse's record is kept for a load that reuses its object
	void		RecordLevelSource( bool parsed, const dleParsedSource_t& read );
	void		NoteLevelReparse( const dleParsedSource_t& read );

	//puncho - DLE2a (R-DLE-4): true while either scope holds an unsaved draft; the close prompt and the deferred-save
	// gate read it
	//puncho - DLE r4 (DR-611): a pending reconcile no longer counts: a gameplay save after a Save Map is refused outright
	// (MapEdited), so a save held before it waits only for the draft and is refused at its replay
	//puncho - DLE r5 (AXDLE5-4): and a published definition table that has not verified (DefinitionUnverified)
	bool		IsDirty() const;

	//puncho - DLE r3 (AXDLEB-9): what a held save waits for, for the save entry's message
	const char*	DirtyReason() const;

	//puncho - DLE r4 (DR-611): a Save Map published a speaker since the map loaded: SaveGame refuses every gameplay save
	bool		MapEdited() const;

	// whether text is what Save Map wrote into the level's .map last: that write is no change by another program ( LightEditor.cpp )
	bool		WroteMapText( const idStr& text ) const
	{
		return sourceWritten && text.Length() == sourceLength && CRC32_BlockChecksum( text.c_str(), text.Length() ) == sourceCRC;
	}

	//puncho - DLE r2 (AXDLEB-7): holds the scrubbed slot for this world; false when every hold is taken
	bool		DeferSave( const char* slot );

	//puncho - DLE r2 (AXDLEB-7): the replay's consumption of the posted hold 'id', exactly once: 1 consumed ('slot'
	// holds it), 0 dirty again (it waits), -1 no such posted hold, -2 asked in another world (dropped)
	int			ConsumeHeldSave( int id, idStr& slot );

	//puncho - DLE r2 (AXDLEB-7): a consumed replay the save entry refused only because a save is in progress: held and
	// posted again under the id returned (-1 when the table is full), for the replay to run a frame later
	int			RepostHeldSave( const char* slot );

	//puncho - DLE r3 (AXDLEBR-8): the posted hold the frame boundary runs next, 0 for none
	int			FirstPostedSave() const;

	//puncho - DLE r2 (AXDLEB-7): post every held save of this world once no scope is dirty (callable from frame boundary even after forced close)
	void		PostResolvedSaves();

	//puncho - DLE r3 (AXDLEBR-5): the main-thread focus check, at the frame boundary before the game tic and again
	// in the tic and the draw: a loss drops the queued command and every held button and key, and gives the panel
	// its cursor back (a right button held for looking had taken it, and its release never arrives)
	//puncho - DLE r4 (AXDLEBR-5): the loss is the platform's event, latched by com_activeApp's change flag and consumed
	// by the first look, so a loss and regain in one event pump still count
	void		ObserveFocus( bool focus );

	//puncho - DLE2a (R-DLE-2): true while a close is pending; 2c refuses light/AF input then
	bool		IsClosePending() const;

	//puncho - DLE2a (R-DLE-2): marks the open session for a forced close the next tic runs; it keeps the
	// selection, so the forced close can still roll the draft back (DLE r2, AXDLEB-6)
	void		InvalidateSession( const char* reason );

	//puncho - DLE r2 (AXDLEB-15): the queue: one command under the current session, world and selection
	void		QueueAction( int action, int arg, const char* text, const dleSpeakerHandle_t* target );

	//puncho - DLE3a (R-DLE-1): the chosen name the next Place or assignment uses; "" while none is chosen
	const char*	ChosenShader() const;

	//puncho - DLE r2 (AXDLEB-15): the shader name dle_do's 'shader' names; checked when a command uses it
	void		ChooseShader( const char* name );

	//puncho - DLE3c (R-DLE-3): select the handle's speaker; a dirty draft or a pending reconcile refuses,
	// an unresolvable handle is false
	bool		SelectSpeaker( const dleSpeakerHandle_t& h );

	//puncho - DLE3c (R-DLE-3): drop the selection: the handle 0/0, the name gone, the baseline emptied
	void		ClearSelection();

	//puncho - DLE r2 (AXDLEB-12): the unregister hook, before the slot is cleared: the generation and the packed
	// spawn id the selection is compared with directly (the base destructor no longer knows the type); a
	// vanished draft resolves, an unrelated removal changes nothing
	void		OnSpeakerRemoved( int generation, int spawnId );

	//puncho - DLE2a (R-DLE-2): the panel draw; it only reads the editor's own state and queues commands
	void		Draw();

	// 3D viewport debug wireframe markers & range spheres for speakers while the sound editor is open (never calls FindSound)
	void		DrawWorldDebug() const;

	//puncho - DLE r2 (AXDLEB-1): the game tic's dispatch, the first tic of each rendered frame while open: a
	// pending forced close, or the one queued command, then the held saves once the draft resolved
	void		RunTic();

	//puncho - DLE r2 (AXDLEB-15): dle_status's line set: the session as the editor holds it
	void		PrintStatus() const;

	//puncho - DLE r2 (AXDLEB-15): dle_do's body: one panel command queued as its button queues it, so a cfg can drive
	// the session; it never runs the command itself
	void		ConsoleCommand( const idCmdArgs& args );

	//puncho - DLE2a (R-DLE-1): the browser's open; 3a (DLE3) takes the name snapshot on panel open; the
	// body is in Browser.cpp
	void		BrowserOpen();

	//puncho - DLE2a (R-DLE-1): the browser's refresh; 3a (DLE3) retakes the snapshot on an explicit refresh;
	// the body is in Browser.cpp
	void		BrowserRefresh();
};

} //namespace ImGuiTools

#endif // USE_SOUND_MIXER

#endif // NEO_TOOLS_EDITORS_SOUNDEDITOR_H_
