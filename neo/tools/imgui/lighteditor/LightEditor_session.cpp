/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015 Daniel Gibson
Copyright (C) 2020-2023 Robert Beckebans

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

#include "LightEditor.h"

#include "../imgui/BFGimgui.h"

#include "renderer/Material.h"
#include "renderer/Image.h"

#include "../../renderer/Emitter.h"

//puncho - DLE4a (R-DLE-5): the speaker splice API this file's scan and rewrite machinery now backs
#if defined( USE_SOUND_MIXER )
#include "../util/PointEntitySplice.h"
#endif // USE_SOUND_MIXER

#include "LightEditor_local.h"

namespace ImGuiTools
{

// ########### LightEditor #############

LightEditor& LightEditor::Instance()
{
	static LightEditor instance;
	return instance;
}


// static
void LightEditor::ReInit( const idDict* dict, idEntity* light )
{
	Instance().Init( dict, light );
}

void LightEditor::Init( const idDict* dict, idEntity* light )
{
	// D31 / RV-6: every selection (E0 LMB, the panel's FireWeapon pick, Ctrl+D) starts in AUTO with
	// no checkpoint and no modal; mode, the press queue, the key
	// latches, the delta reference and the committed list survive
	easyState = EASY_AUTO;
	modalKey = 0;
	modalX = 0;
	modalY = 0;
	modalWheel = 0;
	checkpointUndo.Defaults();
	checkpointEmit.Clear();
	modalBase.Defaults();
	modalEntry.Defaults();
	lastAimHit = false;

	// MA-8: the selected light picked again (a panel pick held past SelectEntity's 300 ms debounce,
	// or F out of AUTO and a re-pick) keeps its original and is not seeded again: its spawnArgs now
	// hold the preview, and a fresh FromDict would make Cancel restore the preview
	if( light != NULL && light == lightEntity )
	{
		AutoCaptureBase( cur, autoBase );
		return;
	}

	// TRACK J ( J-d editor, V2 ): another light is picked while this one has a preview nobody applied ( le_select, a pick
	// in the panel's fly mode ): the preview is taken back, as Cancel takes it. Left on the light it became the "original"
	// of its next selection, and an Apply there committed edits the mapper had walked away from. Nothing happens after an
	// Apply, a Cancel or Ctrl+D's commit ( entityTouched is off, or no light is selected )
	CancelChanges();

	Reset();

	if( textureNames.Num() == 0 )
	{
		LoadLightTextures();
	}

	if( styleNames.Num() == 0 )
	{
		LoadLightStyles();
	}

	if( dict )
	{
		original.FromDict( dict );
		cur.FromDict( dict );
		CopyPrefixKeys( *dict, originalEmit, "emit" );
		// TRACK J ( WP-J26, Carbon's review 3 ): the light's texture light shape ( a converted light's kept frustum keys, a picture
		// emitter's or a texture spot's own ), before the preview deletes it at 0 or 1
		CopyFrustumKeys( *dict, originalFrustum );
		keptFrustum = originalFrustum;

		gameEdit->EntityGetOrigin( light, entityPos );

		// D24: the locator matches an unnamed map light by the "origin" it was spawned with
		dict->GetVector( "origin", "", spawnOrigin );

		// EA-2 / EB-2: a bound light keeps its master-relative pose, so the preview cannot show it
		// moving (only a map "bind" key is seen here; a script bind is not)
		if( dict->GetString( "bind" )[0] != '\0' )
		{
			common->Warning( "LightEditor: this light is bound to '%s': origin and rotation edits are committed but not previewed", dict->GetString( "bind" ) );
		}

		const char* name = dict->GetString( "name", NULL );
		entityNameFromDict = ( name != NULL );
		if( name )
		{
			entityName = name;
			//title.Format( "Light Editor: %s at (%s)", name, entityPos.ToString() );
		}
		else
		{
			//idassert( 0 && "LightEditor::Init(): Given entity has no 'name' property?!" );
			entityName = gameEdit->GetUniqueEntityName( "light" );

			//title.Format( "Light Editor: <unnamed> light at (%s)", entityPos.ToString() );
		}

		// D6: one ImGui window id with and without a light, so deselecting does not move the panel
		title = "Light Editor###LightEditor";

		// TRACK J ( J-d editor, C6 ): the list holds lower-case names, so the lookup ignores case ( "fogs/basicFog", which
		// "Make it a fog light" writes, showed as <No Texture> ); the style index is set either way
		SelectCurrentTexture();

		// RB: light styles
		currentStyleIndex = ( cur.lightStyle >= 0 && cur.lightStyle < styleNames.Num() ) ? cur.lightStyle + 1 : 0;

		panelOpenFog = LightIsFogLight( cur );		// TRACK J ( J-d editor, the layout )
	}
	else
	{
		// no previous light's locator inputs may survive into a commit (D30)
		entityName.Clear();
		entityNameFromDict = false;
		spawnOrigin.Zero();
	}

	// D24: DuplicateLight raises the flag right before calling Init for its copy
	lightIsNew = duplicateIsNew;
	duplicateIsNew = false;

	this->lightEntity = light;

	// plan 3.3: AUTO keeps the endpoint dimensions the light has when it is entered
	AutoCaptureBase( cur, autoBase );
}

// a modal gesture, or ( TRACK J, J-d editor, C9 ) a text field of the panel being typed in: the usercmd keys are polled apart
// from the events ImGui takes, so without this "1e2" typed into a field walks the player. V5: under the conditions the
// panel is drawn under ( shown, not easy mode; the editor need not be open, g_editEntityMode 1 shows the panel too ), and
// never during a right-mouse flight: ImGui gets no click then to end the field, and the lock froze the flight
bool LightEditor::WantsViewLock() const
{
	if( EasyModeActive() )
	{
		return easyState == EASY_MODAL;
	}
	return isShown && panelWantsText && !ImGuiHook::RightMouseActive();
}

// TRACK J ( J-d editor, V1 ): the open editor leaves easy mode for the panel ( the le_panel command, which le_select runs )
void LightEditor::ShowPanel()
{
	if( EasyModeActive() )
	{
		SwitchMode();
		pressQueue.Clear();
	}
}

// TRACK J ( WP-J26, Carbon's review 3 ): the light's live keys with the texture light's shape it had at selection ( CopyFrustumKeys: the
// frustum and the rotation it is in ): the preview's ToDict deletes the frustum from an emitter at 0 or 1, and a spot emitter's
// rotation is its beam's, so the switch to 2 must find the texture light it was. SetEmitTexture decides whether that shape still fits
void AddKeptFrustum( idDict& keys, const idDict& keptFrustum )
{
	if( keptFrustum.GetNumKeyVals() == 0 )
	{
		return;
	}
	for( int i = 0; i < ( int )( sizeof( LIGHT_ROTATION_KEYS ) / sizeof( LIGHT_ROTATION_KEYS[0] ) ); i++ )
	{
		keys.Delete( LIGHT_ROTATION_KEYS[i] );
	}
	for( int i = 0; i < keptFrustum.GetNumKeyVals(); i++ )
	{
		keys.Set( keptFrustum.GetKeyVal( i )->GetKey(), keptFrustum.GetKeyVal( i )->GetValue() );
	}
}

void LightEditor::SwitchKeys( idDict& keys ) const
{
	keys = *gameEdit->EntityGetSpawnArgs( lightEntity );
	AddKeptFrustum( keys, keptFrustum );
}

// Carbon's review of the fixes 2: the shape cur has as a texture light ( a picture emitter, or Source: Texture ), as ToDict writes it,
// before a switch takes it to the curve: edits made at 2 since the selection are kept, and a point or sun leaves no frustum to bring back
void LightEditor::KeepTextureShape()
{
	if( cur.emitter.enabled )
	{
		return;
	}
	idDict shape;
	cur.ToDict( &shape );
	CopyFrustumKeys( shape, keptFrustum );
}

// TRACK J ( WP-J26 ): le_emitTexture, the panel's "Light from" choice on the light le_select picked, applied as the panel applies an
// edit ( the renderer derives the light again )
bool LightEditor::CommandEmitTexture( int mode )
{
	if( lightEntity == NULL )
	{
		common->Printf( "le_emitTexture: no light selected ( le_select )\n" );
		return false;
	}
	if( !cur.emitter.enabled && !cur.pictureEmitter )
	{
		common->Printf( "le_emitTexture: '%s' is a texture light, not an emitter\n", entityName.c_str() );
		return false;
	}
	ShowPanel();		// the panel's state, as the choice is made there ( an easy mode's AUTO base would keep the shape before )
	KeepTextureShape();
	idDict keys;
	SwitchKeys( keys );
	const int applied = SetEmitTexture( cur, mode, keys );
	TempApplyChanges();
	common->Printf( "le_emitTexture: '%s' at emit_texture %d%s\n", entityName.c_str(), applied, ( applied != mode ) ? " ( its material is refused at 1 and 2 )" : "" );
	return applied == mode;
}

// TRACK J ( WP-J26 ): le_save, the panel's save ( Ctrl+S ): the selected light first, then every pending Apply
bool LightEditor::CommandSave()
{
	if( lightEntity == NULL )
	{
		common->Printf( "le_save: no light selected ( le_select )\n" );
		return false;
	}
	const bool saved = SaveChanges( true, false );
	common->Printf( "le_save: '%s' %s%s\n", entityName.c_str(), saved ? "saved" : "not saved: ", saved ? "" : lastWarning.c_str() );
	return saved;
}

void LightEditor::Reset()
{
	title = "Light Editor: no Light selected!###LightEditor";
	entityPos.x = idMath::INFINITUM;
	entityPos.y = idMath::INFINITUM;
	entityPos.z = idMath::INFINITUM;

	original.Defaults();
	originalEmit.Clear();
	originalFrustum.Clear();		// TRACK J ( WP-J26 )
	keptFrustum.Clear();
	textureRefused.Clear();
	cur.Defaults();

	lightEntity = NULL;
	currentTextureIndex = 0;
	currentTexture = NULL;
	currentTextureMaterial = NULL;
	currentStyleIndex = 0;

	mCurrentGizmoOperation = ImGuizmo::TRANSLATE;
	mCurrentGizmoMode = ImGuizmo::WORLD;

	useSnap = false;
	//snap = { 1.f, 1.f, 1.f };
	//bounds[] = { -0.5f, -0.5f, -0.5f, 0.5f, 0.5f, 0.5f };
	//boundsSnap[] = { 0.1f, 0.1f, 0.1f };
	boundSizing = false;
	boundSizingSnap = false;

	shortcutSaveMapEnabled = true;
	shortcutDuplicateLightEnabled = true;
	entityTouched = false;		// TRACK J ( J-d editor, C5 )
	panelWantsText = false;		// TRACK J ( J-d editor, C9 )
	panelPopupOpen = false;		// TRACK J ( J-d editor, V8 )
	escapePressed = false;

	// TRACK J ( J-d editor ): the next panel frame splits the selected light's colour and reads its sun aim afresh
	panelTintValid = false;
	panelTint.Set( 1.0f, 1.0f, 1.0f );
	panelIntensity = 1.0f;
	panelColorShown.Set( 1.0f, 1.0f, 1.0f );
	panelSunAimValid = false;
	panelSunAzimuth = SUN_AIM_DEFAULT_AZIMUTH;
	panelSunElevation = SUN_AIM_DEFAULT_ELEVATION;
	panelSunCenterShown.Zero();
}

void LightEditor::TempApplyChanges()
{
	applyPending = false;

	if( lightEntity != NULL )
	{
		idDict d;
		cur.ToDict( &d );

		gameEdit->EntityChangeSpawnArgs( lightEntity, &d );
		gameEdit->EntityUpdateChangeableSpawnArgs( lightEntity, NULL );
		entityTouched = true;
	}
}

int LightEditor::FindCommit( const char* name ) const
{
	for( int i = 0; i < committed.Num(); i++ )
	{
		if( committed[i].entityName.Icmp( name ) == 0 )
		{
			return i;
		}
	}
	return -1;
}

// D24: a name no spawned entity, no in-memory map entity and no committed light uses yet;
// GetUniqueEntityName only looks at spawned entities and is deterministic, so it would hand
// out a name already given to an unnamed map light in this session
idStr LightEditor::InventLightName() const
{
	// MAX_GENTITIES is game-private; the bound is far above any map's entity count
	idStr name;
	for( int id = 0; id < ( 1 << 16 ); id++ )
	{
		name.Format( "light_%d", id );
		if( gameEdit->FindEntity( name ) == NULL && gameEdit->MapGetEntityDict( name ) == NULL && FindCommit( name ) < 0 )
		{
			break;
		}
	}
	return name;
}

// D24: resolves once, at the light's first commit, where it lives in the in-memory map. An
// unnamed map light is matched by its spawn origin and given a name, which goes into 'dict' only:
// R6-1, SaveChanges makes it real (live spawnArgs, in-memory map, entityName) once the commit
// stands, so a failed write leaves no half-given name another light could be handed. Returns the
// in-memory index to copy into (-1: copy by name), or -2 when the light cannot be found.
int LightEditor::ResolveLocator( LightCommit& commit, idDict& dict )
{
	const idDict* spawnArgs = gameEdit->EntityGetSpawnArgs( lightEntity );

	commit.entityName = entityName;
	commit.isNew = lightIsNew;
	commit.writeName = false;
	commit.pending = false;
	commit.name = entityName;
	commit.classname = ( spawnArgs != NULL ) ? spawnArgs->GetString( "classname", "light" ) : "light";
	commit.onDiskOrigin.Zero();
	commit.indexHint = -1;

	if( lightIsNew )
	{
		// Ctrl+D put it into the in-memory map under its invented name (MapAddEntity)
		return ( gameEdit->MapGetEntityDict( entityName ) != NULL ) ? -1 : -2;
	}

	// a name Init invented is not the light's own and may belong to another map entity
	if( entityNameFromDict )
	{
		const idDict* mapDict = gameEdit->MapGetEntityDict( entityName );
		if( mapDict != NULL )
		{
			// no index accessor by name exists; indexHint is only a tie-breaker
			mapDict->GetVector( "origin", "", commit.onDiskOrigin );
			return -1;
		}
	}

	// unnamed on disk (or named only at runtime): the unique unnamed map light at the spawn origin
	const int index = gameEdit->MapFindEntityAtOrigin( spawnOrigin, commit.classname );
	if( index < 0 )
	{
		return -2;
	}

	// a runtime name is free in the map (the lookup above failed); otherwise invent one
	const idStr name = entityNameFromDict ? entityName : InventLightName();

	commit.entityName = name;
	commit.name = name;
	commit.writeName = true;
	commit.onDiskOrigin = spawnOrigin;
	commit.indexHint = index;

	dict.Set( "name", name );

	return index;
}

/*
D48 / D49: exactly two things write the .map. Enter in easy mode writes this one light at once
(flushNow, onlyThisLight). The panel's save (Ctrl+S, File > Save Map: flushNow alone) commits
the selected light and writes every pending panel Apply. Apply and Ctrl+D commit in memory only (the
original editor's behaviour), pending until that save. Returns false when nothing was committed.
*/
bool LightEditor::SaveChanges( bool flushNow, bool onlyThisLight )
{
	// D30: a commit needs a light; a stale entityName would overwrite another light's entry
	if( lightEntity == NULL )
	{
		// the panel's save with nothing selected still writes what was applied
		if( flushNow && !onlyThisLight )
		{
			Flush( NULL );
		}
		return false;
	}

	idDict d;
	LightCommitDict( cur, gameEdit->EntityGetSpawnArgs( lightEntity ), d );		// TRACK J ( J-d editor, C4 )

	// only a light with its own name key can already be in the committed list
	int commitNum = entityNameFromDict ? FindCommit( entityName ) : -1;
	int mapIndex = -1;
	bool resolvedNow = false;
	if( commitNum < 0 )
	{
		LightCommit resolved;
		mapIndex = ResolveLocator( resolved, d );
		if( mapIndex < -1 )
		{
			// D24: never a silent no-op; original stays, nothing is pending
			lastWarning.Format( "light at ( %s ) not found in the map: not committed", cur.origin.ToString() );
			common->Warning( "LightEditor: %s", lastWarning.c_str() );

			// R6-4: the panel's save still writes the other pending Applies
			if( flushNow && !onlyThisLight )
			{
				const idStr failure = lastWarning;
				Flush( NULL );
				lastWarning = failure;
			}
			return false;
		}
		commitNum = committed.Append( resolved );
		resolvedNow = true;
	}

	if( committed[ commitNum ].writeName )
	{
		d.Set( "name", committed[ commitNum ].name );
	}

	if( flushNow )
	{
		// D48: stage this light and write it alone first; on any failure its entry goes back to what
		// it was (or away), so no later save writes it and the light is left as it was (R6-1: an
		// invented name is made real only below, once written)
		const idDict previousDict = committed[ commitNum ].dict;
		const bool previousPending = committed[ commitNum ].pending;
		committed[ commitNum ].dict = d;
		committed[ commitNum ].pending = true;

		const idStr stagedName = committed[ commitNum ].entityName;
		const bool written = ( Flush( stagedName ) == 0 );
		if( !written )
		{
			if( resolvedNow )
			{
				committed.RemoveIndex( commitNum );
			}
			else
			{
				committed[ commitNum ].dict = previousDict;
				committed[ commitNum ].pending = previousPending;
			}
		}

		if( !onlyThisLight )
		{
			// R6-4: the panel's save writes every other pending Apply whatever became of this light;
			// this light's failure stays the warning shown
			const idStr failure = lastWarning;
			Flush( NULL );
			if( !written )
			{
				lastWarning = failure;
			}
		}

		if( !written )
		{
			return false;
		}
	}

	LightCommit& commit = committed[ commitNum ];

	// R6-1: the commit stands (written, or an in-memory Apply), so an invented name becomes real now
	// and only now: live spawnArgs, entityName and (by the copy below) the in-memory map
	if( resolvedNow && commit.writeName )
	{
		idDict nameArgs;
		nameArgs.Set( "name", commit.name );
		gameEdit->EntityChangeSpawnArgs( lightEntity, &nameArgs );
		entityName = commit.name;
		entityNameFromDict = true;
	}

	// U-1: into the in-memory map as before; by index only right after an origin resolution
	if( mapIndex >= 0 )
	{
		gameEdit->MapCopyDictToEntityByIndex( mapIndex, &d );
	}
	else
	{
		gameEdit->MapCopyDictToEntity( commit.name, &d );
	}

	original = cur;
	entityTouched = false;		// TRACK J ( J-d editor, C5 ): the commit is what Cancel goes back to, and the entity has it

	// Cancel now goes back to this commit: the light's emit keys once d is on it
	originalEmit.Clear();
	CopyPrefixKeys( *gameEdit->EntityGetSpawnArgs( lightEntity ), originalEmit, "emit" );
	ApplyPrefixKeys( originalEmit, d, "emit" );
	// TRACK J ( WP-J26 ): the commit wrote the light's shape as ToDict has it ( none on an emitter at 0 or 1 ); a switch to 2 still finds
	// the shape the light had as a texture light
	idDict committed = *gameEdit->EntityGetSpawnArgs( lightEntity );
	ApplyPrefixKeys( committed, d, "" );
	CopyFrustumKeys( committed, originalFrustum );
	if( !cur.emitter.enabled )
	{
		keptFrustum = originalFrustum;
	}

	if( flushNow )
	{
		// written above (D34 / U-5: the splice is the light editor's only .map writer)
		if( onlyThisLight )
		{
			lastWarning.Clear();
		}
		hintText.Format( "saved %s", entityName.c_str() );
		hintUntilFrame = idLib::frameNumber + 90;
		return true;
	}

	// an in-memory commit (Apply, Ctrl+D): pending until the panel's save
	commit.dict = d;
	commit.pending = true;
	lastWarning.Clear();
	return true;
}

// D48: panel Applies not yet saved
int LightEditor::PendingApplies() const
{
	int pending = 0;
	for( int i = 0; i < committed.Num(); i++ )
	{
		if( committed[ i ].pending )
		{
			pending++;
		}
	}
	return pending;
}

// D48: closing never writes; it says what it drops (one console line, no other engine or ImGui call)
void LightEditor::WarnUnsavedApplies() const
{
	const int pending = PendingApplies();
	if( pending > 0 )
	{
		common->Warning( "LightEditor: %d light(s) applied in the panel were never saved (Ctrl+S); the .map keeps them as they were", pending );
	}
}

void LightEditor::CancelChanges()
{
	// TRACK J ( J-d editor, C5 ): nothing was previewed, so there is nothing to take back. ToDict is not the dict the light
	// came with ( it drops legacy keys and writes defaults ), so a Cancel that always wrote changed a light nobody edited
	if( lightEntity != NULL && entityTouched )
	{
		idDict d;
		original.ToDict( &d );
		RestorePrefixKeys( originalEmit, *gameEdit->EntityGetSpawnArgs( lightEntity ), d, "emit" );
		// TRACK J ( WP-J26, Carbon's review 3 ): a converted light's kept frustum keys, which original's ToDict deletes on an emitter
		// at 0 or 1; the rotation is original's own
		for( int i = 0; i < ( int )( sizeof( LIGHT_FRUSTUM_KEYS ) / sizeof( LIGHT_FRUSTUM_KEYS[0] ) ); i++ )
		{
			const char* kept = originalFrustum.GetString( LIGHT_FRUSTUM_KEYS[i] );
			if( kept[0] != '\0' && d.GetString( LIGHT_FRUSTUM_KEYS[i] )[0] == '\0' )
			{
				d.Set( LIGHT_FRUSTUM_KEYS[i], kept );
			}
		}

		gameEdit->EntityChangeSpawnArgs( lightEntity, &d );
		gameEdit->EntityUpdateChangeableSpawnArgs( lightEntity, NULL );
	}
}

void LightEditor::DuplicateLight()
{
	if( lightEntity != NULL )
	{
		// store current light properties to game idMapFile (D48: an in-memory commit like Apply,
		// written by the panel's save)
		SaveChanges( false, false );

		// spawn the new light; it keeps the emit block a Texture tab left on the source (ToDict does not
		// write a kept block's values; DeleteEmptyKeys drops the keys ToDict clears)
		// TRACK J ( J-d editor, C3 ): the copy starts from the source's map entity, which the commit above has just brought
		// up to date, so it keeps the source's classname ( a light subclass ), its "origin" ( a light_origin copy spawned at
		// 0 0 0 ) and the keys the editor does not know ( model, skin, sounds, shaderParms ). Not from the live spawnArgs:
		// those hold every default of the entityDef. A source the map does not hold gets the editor's keys, as before
		const idDict* liveArgs = gameEdit->EntityGetSpawnArgs( lightEntity );
		const idDict* mapDict = entityNameFromDict ? gameEdit->MapGetEntityDict( entityName ) : NULL;
		idDict d;
		if( mapDict != NULL )
		{
			d = *mapDict;
		}
		else
		{
			d.Set( "classname", liveArgs->GetString( "classname", "light" ) );
			if( cur.hasLightOrigin )
			{
				d.Set( "origin", liveArgs->GetString( "origin", "0 0 0" ) );
			}
		}
		LightCommitDict( cur, liveArgs, d );		// V9: as a commit's dict, a kept emitter block's shape included
		d.DeleteEmptyKeys();

		// D24: the splice appends a new light only under a name no map entity carries; the source
		// light keeps its own name until the copy exists (Init takes the new one from 'd')
		const idStr newName = InventLightName();
		d.Set( "name", newName );

		idEntity* light = NULL;
		gameEdit->SpawnEntityDef( d, &light );

		if( light )
		{
			gameEdit->MapAddEntity( &d );
			gameEdit->ClearEntitySelection();
			gameEdit->AddSelectedEntity( light );

			// TRACK J ( J-d editor, C3 ): the copy is in the in-memory map from here on, so it is committed here as a new
			// light, pending as an Apply is. Before, only lightIsNew said so, and a Cancel or another pick lost it: the copy
			// stayed in the level and no save could write it ( "no matching block in the map file" )
			LightCommit added;
			added.entityName = newName;
			added.isNew = true;
			added.writeName = false;
			added.pending = true;
			added.name = newName;
			added.classname = d.GetString( "classname", "light" );
			added.onDiskOrigin.Zero();
			added.indexHint = -1;
			added.dict = d;
			committed.Append( added );
			lastWarning.Clear();		// TRACK J ( J-d editor, V9 ): a warning about the source ( "not found in the map" ) is not the copy's

			duplicateIsNew = true;
			Init( &d, light );
		}
	}
}

// ########### map splice (U-5, D34, plan 3.5) #############

// FindEntityAtOrigin's tolerance, so the splice agrees with the in-memory match
static bool LightMapOriginNear( const idVec3& a, const idVec3& b )
{
	idBounds bo( a );
	bo.ExpandSelf( 0.125f );
	return bo.ContainsPoint( b );
}

/*
plan 3.5 step 2: records every top-level entity block. Accepts exactly: '{' '}' nesting; double-quoted
strings with no escape characters that never cross a line; '//' comments to the end of the line
(no C block comments, which TrenchBroom never writes); an entity's key and value on one line. A block with a
nested '{' (brushes, patches) or a key whose value is not on its line is recorded but marked, and
the splice refuses it. No primitive is parsed. Returns false on unbalanced braces or a broken
string. A file with no blocks scans fine and has nothing to locate.
*/
static bool LightMapScan( const idStr& text, idList<LightMapBlock>& blocks )
{
	const char* s = text.c_str();
	const int len = text.Length();

	// one record per entity; a large granularity keeps a big map from re-copying the list
	blocks.Clear();
	blocks.SetGranularity( 256 );

	LightMapBlock* block = NULL;
	int depth = 0;
	int keyStart = -1;
	int keyEnd = -1;
	idStr value;

	for( int i = 0; i < len; i++ )
	{
		const char c = s[ i ];

		if( c == '/' && i + 1 < len && s[ i + 1 ] == '/' )
		{
			while( i + 1 < len && s[ i + 1 ] != '\n' )
			{
				i++;
			}
			continue;
		}

		if( c == '\n' && depth == 1 && keyStart >= 0 )
		{
			// the engine would read this key's value from the next line (MapFile.cpp ReadTokenOnLine)
			block->broken = true;
			continue;
		}

		if( c == '"' )
		{
			int j = i + 1;
			while( j < len && s[ j ] != '"' && s[ j ] != '\n' )
			{
				j++;
			}
			if( j >= len || s[ j ] != '"' )
			{
				return false;
			}

			// only an entity's own key/value pairs matter, never a primitive's strings
			if( depth == 1 )
			{
				if( keyStart < 0 )
				{
					keyStart = i + 1;
					keyEnd = j;
				}
				else
				{
					// only the three keys the locator reads are copied
					const int keyLen = keyEnd - keyStart;
					if( keyLen == 9 && idStr::Icmpn( s + keyStart, "classname", 9 ) == 0 )
					{
						block->classname.CopyRange( s, i + 1, j );
					}
					else if( keyLen == 4 && idStr::Icmpn( s + keyStart, "name", 4 ) == 0 )
					{
						block->name.CopyRange( s, i + 1, j );
						block->hasName = ( j > i + 1 );
					}
					else if( keyLen == 6 && idStr::Icmpn( s + keyStart, "origin", 6 ) == 0 )
					{
						value.CopyRange( s, i + 1, j );
						block->origin.Zero();
						sscanf( value.c_str(), "%f %f %f", &block->origin.x, &block->origin.y, &block->origin.z );
					}
					keyStart = -1;
				}
			}
			i = j;
			continue;
		}

		if( c == '{' )
		{
			if( depth == 0 )
			{
				block = &blocks.Alloc();
				block->start = i;
				block->end = -1;
				block->ordinal = blocks.Num() - 1;
				block->commit = -1;
				block->nested = false;
				block->broken = false;
				block->hasName = false;
				block->classname.Empty();
				block->name.Empty();
				block->origin.Zero();
			}
			else
			{
				block->nested = true;
			}
			keyStart = -1;
			depth++;
			continue;
		}

		if( c == '}' )
		{
			if( depth == 0 )
			{
				return false;
			}
			if( depth == 1 && keyStart >= 0 )
			{
				// a key with no value before the closing brace
				block->broken = true;
			}
			depth--;
			if( depth == 0 )
			{
				block->end = i + 1;
			}
			keyStart = -1;
		}
	}

	return ( depth == 0 );
}

/*
plan 3.5 step 3: the block a committed light lives in; -1 = append it (a new light), -2 = skip (warned).
Never splices by an invented name alone and never appends an existing light.
*/
static int LightMapLocate( const idList<LightMapBlock>& blocks, const LightCommit& commit )
{
	int named = -1;
	int namedCount = 0;
	for( int b = 0; b < blocks.Num(); b++ )
	{
		if( blocks[ b ].hasName && blocks[ b ].name.Icmp( commit.name ) == 0 )
		{
			named = b;
			namedCount++;
		}
	}

	if( namedCount > 1 )
	{
		common->Warning( "LightEditor: '%s' names %d blocks in the map file; not written", commit.name.c_str(), namedCount );
		return -2;
	}

	if( namedCount == 1 )
	{
		const LightMapBlock& block = blocks[ named ];
		if( commit.isNew )
		{
			// the name was invented in this session, so the block is someone else's
			common->Warning( "LightEditor: the map file already has an entity named '%s'; the new light is not written", commit.name.c_str() );
			return -2;
		}
		if( block.classname.Icmp( commit.classname ) != 0 || !LightMapOriginNear( commit.onDiskOrigin, block.origin ) )
		{
			// TrenchBroom moved or replaced it since the map was loaded
			common->Warning( "LightEditor: '%s' was changed in the map file since it was loaded; not written", commit.name.c_str() );
			return -2;
		}
		return named;
	}

	if( commit.isNew )
	{
		return -1;
	}

	// an existing light whose name is in no block: the unique unnamed block of its class at its
	// on-disk origin; the in-memory index only breaks a tie
	int found = -1;
	int hinted = -1;
	int count = 0;
	for( int b = 0; b < blocks.Num(); b++ )
	{
		const LightMapBlock& block = blocks[ b ];
		if( !block.hasName && block.classname.Icmp( commit.classname ) == 0 && LightMapOriginNear( commit.onDiskOrigin, block.origin ) )
		{
			found = b;
			count++;
			if( block.ordinal == commit.indexHint )
			{
				hinted = b;
			}
		}
	}

	if( count == 1 )
	{
		return found;
	}
	if( count > 1 && hinted >= 0 )
	{
		return hinted;
	}

	common->Warning( "LightEditor: '%s' at ( %s ): %s in the map file; not written", commit.name.c_str(), commit.onDiskOrigin.ToString(),
					 ( count == 0 ) ? "no matching block" : "several matching blocks" );
	return -2;
}

/*
plan 3.5 step 4: appends 'block' rewritten with 'dict' to 'out'. A value is replaced in place only when
its string differs, a "" value removes its line, a key the block lacks goes in before the closing
'}'; every other line, comment and the order are kept.
*/
static void LightMapRewriteBlock( const idStr& text, const LightMapBlock& block, const idDict& dict, const char* eol, idStr& key, idList<bool>& found, idStr& out )
{
	const char* s = text.c_str();
	const int closing = block.end - 1;
	int copyFrom = block.start;
	int lineStart = block.start + 1;
	int keyStart = -1;
	int keyEnd = -1;

	// 'key' and 'found' are the caller's scratch, reused for every block of one splice
	found.SetNum( dict.GetNumKeyVals() );
	for( int k = 0; k < found.Num(); k++ )
	{
		found[ k ] = false;
	}

	for( int i = block.start + 1; i < closing; i++ )
	{
		const char c = s[ i ];

		if( c == '\n' )
		{
			lineStart = i + 1;
			continue;
		}

		if( c == '/' && s[ i + 1 ] == '/' )
		{
			while( i + 1 < closing && s[ i + 1 ] != '\n' )
			{
				i++;
			}
			continue;
		}

		if( c != '"' )
		{
			continue;
		}

		// LightMapScan has validated every string
		int j = i + 1;
		while( s[ j ] != '"' )
		{
			j++;
		}

		if( keyStart < 0 )
		{
			keyStart = i + 1;
			keyEnd = j;
			i = j;
			continue;
		}

		const int pairStart = keyStart - 1;
		const int pairEnd = j + 1;
		const int valueStart = i + 1;
		const int valueEnd = j;
		key.CopyRange( s, keyStart, keyEnd );
		keyStart = -1;
		i = j;

		const int k = dict.FindKeyIndex( key );
		if( k < 0 )
		{
			continue;
		}
		found[ k ] = true;

		const idStr& newValue = dict.GetKeyVal( k )->GetValue();
		if( newValue.IsEmpty() )
		{
			// the whole line goes when it holds nothing but this pair
			int lineEnd = pairEnd;
			while( lineEnd < closing && ( s[ lineEnd ] == ' ' || s[ lineEnd ] == '\t' || s[ lineEnd ] == '\r' ) )
			{
				lineEnd++;
			}
			bool onlyPair = ( lineEnd < closing && s[ lineEnd ] == '\n' );
			for( int p = lineStart; p < pairStart && onlyPair; p++ )
			{
				onlyPair = ( s[ p ] == ' ' || s[ p ] == '\t' );
			}

			if( onlyPair )
			{
				out.Append( s + copyFrom, lineStart - copyFrom );
				copyFrom = lineEnd + 1;
				i = lineEnd;
				lineStart = lineEnd + 1;
			}
			else
			{
				out.Append( s + copyFrom, pairStart - copyFrom );
				copyFrom = pairEnd;
			}
		}
		else if( newValue.Length() != valueEnd - valueStart || idStr::Cmpn( s + valueStart, newValue.c_str(), valueEnd - valueStart ) != 0 )
		{
			out.Append( s + copyFrom, valueStart - copyFrom );
			out.Append( newValue );
			copyFrom = valueEnd;
		}
	}

	// missing keys go on lines of their own right before the closing brace
	int insertAt = closing;
	while( insertAt > copyFrom && ( s[ insertAt - 1 ] == ' ' || s[ insertAt - 1 ] == '\t' ) )
	{
		insertAt--;
	}
	const bool closingOwnsLine = ( s[ insertAt - 1 ] == '\n' );
	if( !closingOwnsLine )
	{
		insertAt = closing;
	}

	out.Append( s + copyFrom, insertAt - copyFrom );

	bool first = true;
	for( int k = 0; k < dict.GetNumKeyVals(); k++ )
	{
		const idKeyValue* kv = dict.GetKeyVal( k );
		if( found[ k ] || kv->GetValue().IsEmpty() )
		{
			continue;
		}
		if( first && !closingOwnsLine )
		{
			out += eol;
		}
		first = false;

		out += "\"";
		out += kv->GetKey();
		out += "\" \"";
		out += kv->GetValue();
		out += "\"";
		out += eol;
	}

	out.Append( s + insertAt, block.end - insertAt );
}

// plan 3.5 step 3c: a light created in this session, as a new block
static void LightMapAppendBlock( const LightCommit& commit, const char* eol, idStr& out )
{
	out += "{";
	out += eol;
	out += "\"classname\" \"";
	out += commit.classname;
	out += "\"";
	out += eol;
	out += "\"name\" \"";
	out += commit.name;
	out += "\"";
	out += eol;

	for( int k = 0; k < commit.dict.GetNumKeyVals(); k++ )
	{
		const idKeyValue* kv = commit.dict.GetKeyVal( k );
		if( kv->GetValue().IsEmpty() || kv->GetKey().Icmp( "classname" ) == 0 || kv->GetKey().Icmp( "name" ) == 0 )
		{
			continue;
		}
		out += "\"";
		out += kv->GetKey();
		out += "\" \"";
		out += kv->GetValue();
		out += "\"";
		out += eol;
	}

	out += "}";
	out += eol;
}

// the "origin" a spliced block ends up with
static idVec3 LightMapWrittenOrigin( const idDict& dict, const idVec3& blockOrigin )
{
	if( dict.FindKey( "origin" ) == NULL )
	{
		return blockOrigin;
	}
	// a "" value deleted the key, which the engine then reads as ( 0, 0, 0 )
	return dict.GetVector( "origin", "0 0 0" );
}

/*
plan 3.5 steps 2-4 on map text already in memory (no file access, so le_selfTest can run it). Fills
'out' with the new text and 'results' with what happened to each commit. With 'onlyEntity' set
only that committed light is considered (D49: Enter in easy mode writes one light). Returns the number
of lights spliced, or -1 when the text cannot be scanned (then 'out' is undefined).
*/
int LightMapSplice( const idStr& text, const idList<LightCommit>& commits, idStr& out, idList<LightSpliceResult>& results, const char* onlyEntity )
{
	results.SetNum( commits.Num() );
	for( int i = 0; i < results.Num(); i++ )
	{
		results[ i ].spliced = false;
		results[ i ].origin.Zero();
	}

	idList<LightMapBlock> blocks;
	if( !LightMapScan( text, blocks ) )
	{
		common->Warning( "LightEditor: the map file has unbalanced braces or a broken string; nothing written" );
		return -1;
	}

	if( blocks.Num() == 0 )
	{
		// nothing to locate, and a new light must not become the whole file
		for( int i = 0; i < commits.Num(); i++ )
		{
			if( commits[ i ].pending && ( onlyEntity == NULL || commits[ i ].entityName.Icmp( onlyEntity ) == 0 ) )
			{
				common->Warning( "LightEditor: the map file has no entities; '%s' not written", commits[ i ].name.c_str() );
			}
		}
		out = text;
		return 0;
	}

	const char* eol = ( text.Find( "\r\n" ) >= 0 ) ? "\r\n" : "\n";

	// step 3: one block per light, each block taken once
	idList<int> appended;
	for( int i = 0; i < commits.Num(); i++ )
	{
		const LightCommit& commit = commits[ i ];
		if( !commit.pending || ( onlyEntity != NULL && commit.entityName.Icmp( onlyEntity ) != 0 ) )
		{
			continue;
		}

		const int b = LightMapLocate( blocks, commit );
		if( b == -1 )
		{
			appended.Append( i );
			continue;
		}
		if( b < 0 )
		{
			continue;
		}
		if( blocks[ b ].nested )
		{
			common->Warning( "LightEditor: '%s' is a brush entity in the map file; not written", commit.name.c_str() );
			continue;
		}
		if( blocks[ b ].broken )
		{
			common->Warning( "LightEditor: '%s': its block has a key without a value on its line; not written", commit.name.c_str() );
			continue;
		}
		if( blocks[ b ].commit != -1 )
		{
			common->Warning( "LightEditor: '%s' and '%s' resolve to the same block; '%s' not written", commits[ blocks[ b ].commit ].name.c_str(), commit.name.c_str(), commit.name.c_str() );
			continue;
		}
		blocks[ b ].commit = i;
	}

	// step 4: everything outside the touched blocks is copied byte for byte; the output is
	// reserved once (the input plus the spliced keys)
	out.Fill( ' ', text.Length() + 4096 );
	out.Empty();

	idStr key;
	idList<bool> found;
	int copyFrom = 0;
	int spliced = 0;
	for( int b = 0; b < blocks.Num(); b++ )
	{
		const int i = blocks[ b ].commit;
		if( i < 0 )
		{
			continue;
		}

		out.Append( text.c_str() + copyFrom, blocks[ b ].start - copyFrom );
		LightMapRewriteBlock( text, blocks[ b ], commits[ i ].dict, eol, key, found, out );
		copyFrom = blocks[ b ].end;

		results[ i ].spliced = true;
		results[ i ].origin = LightMapWrittenOrigin( commits[ i ].dict, blocks[ b ].origin );
		spliced++;
	}
	out.Append( text.c_str() + copyFrom, text.Length() - copyFrom );

	for( int a = 0; a < appended.Num(); a++ )
	{
		const int i = appended[ a ];
		if( out.Length() > 0 && out[ out.Length() - 1 ] != '\n' )
		{
			out += eol;
		}
		LightMapAppendBlock( commits[ i ], eol, out );

		results[ i ].spliced = true;
		results[ i ].origin = LightMapWrittenOrigin( commits[ i ].dict, vec3_zero );
		spliced++;
	}

	return spliced;
}

/*
plan 3.5 flush: splices every pending commit into the .map file the game loaded, read fresh from the
fs_basepath copy idMapFile::Write would replace. Never goes through idMapFile::Write (U-5).
With 'onlyEntity' set only that committed light is written (D49: Enter in easy mode); NULL writes
every pending one (the panel's save). Returns how many of those pending lights it did not write (a
refused or unwritable file counts all of them, a skipped block one); 0 when everything was written
or nothing was pending. D48: only SaveChanges( true, ... ) calls it.
*/
int LightEditor::Flush( const char* onlyEntity )
{
	int pending = 0;
	for( int i = 0; i < committed.Num(); i++ )
	{
		if( committed[ i ].pending && ( onlyEntity == NULL || committed[ i ].entityName.Icmp( onlyEntity ) == 0 ) )
		{
			pending++;
		}
	}
	if( pending == 0 )
	{
		return 0;
	}

	// step 1
	idStrStatic< MAX_OSPATH > qpath = gameEdit->MapGetFileName();
	if( qpath.IsEmpty() )
	{
		lastWarning = "no map is loaded: the .map was not written";
		common->Warning( "LightEditor: %s", lastWarning.c_str() );
		return pending;
	}

	if( gameEdit->MapIsGLTF() )
	{
		lastWarning.Format( "%s is a glTF map: the light editor writes only .map files", qpath.c_str() );
		common->Warning( "LightEditor: %s", lastWarning.c_str() );
		return pending;
	}

	// idMapFile::Parse loads a .json beside the .map instead of it, so the .map is not the level
	idStrStatic< MAX_OSPATH > jsonPath = qpath;
	jsonPath.SetFileExtension( "json" );
	if( fileSystem->ReadFile( jsonPath, NULL ) >= 0 )
	{
		lastWarning.Format( "%s exists and is loaded instead of the .map: the .map was not written", jsonPath.c_str() );
		common->Warning( "LightEditor: %s", lastWarning.c_str() );
		return pending;
	}

	qpath.SetFileExtension( "map" );

	// EA-3 / EB-4: write only the file the level was read from. The search path tries fs_savepath
	// before fs_basepath (and .resources first under fs_resourceLoadPriority 1), so a shadowing copy
	// would take the edits away from the file the engine loads
	idStrStatic< MAX_OSPATH > basePath = fileSystem->RelativePathToOSPath( qpath, "fs_basepath" );
	idStrStatic< MAX_OSPATH > loadedPath;
	idFile* loaded = fileSystem->OpenFileRead( qpath );
	if( loaded != NULL )
	{
		loadedPath = loaded->GetFullPath();
		fileSystem->CloseFile( loaded );
	}
	basePath.BackSlashesToSlashes();
	loadedPath.BackSlashesToSlashes();
	if( loadedPath.Icmp( basePath ) != 0 )
	{
		lastWarning.Format( "the level is loaded from '%s', not from '%s': the .map was not written", loadedPath.c_str(), basePath.c_str() );
		common->Warning( "LightEditor: %s", lastWarning.c_str() );
		return pending;
	}

	// a <map>_extra_ents.map overrides keys again at load; written all the same
	idStrStatic< MAX_OSPATH > extraPath = gameEdit->MapGetFileName();
	extraPath += "_extra_ents.map";
	if( fileSystem->ReadFile( extraPath, NULL ) >= 0 )
	{
		common->Warning( "LightEditor: %s exists; keys it sets override the written lights at load", extraPath.c_str() );
	}
	// TRACK J ( WP-J22 ): so does a relight patch while g_relight is 1
	idStrStatic< MAX_OSPATH > relightPath = gameEdit->MapGetFileName();
	relightPath += "_relight.map";
	if( fileSystem->ReadFile( relightPath, NULL ) >= 0 )
	{
		common->Warning( "LightEditor: %s exists; at g_relight 1 the keys it sets override the written lights at load", relightPath.c_str() );
	}
	// TRACK J end

	idFile* src = fileSystem->OpenExplicitFileRead( fileSystem->RelativePathToOSPath( qpath, "fs_basepath" ) );
	if( src == NULL )
	{
		lastWarning.Format( "%s not found under fs_basepath: the .map was not written", qpath.c_str() );
		common->Warning( "LightEditor: %s", lastWarning.c_str() );
		return pending;
	}

	idStr text;
	const int length = src->Length();
	text.Fill( ' ', length );
	const int read = ( length > 0 ) ? src->Read( &text[ 0 ], length ) : 0;
	fileSystem->CloseFile( src );
	if( read != length )
	{
		lastWarning.Format( "could not read %s: the .map was not written", qpath.c_str() );
		common->Warning( "LightEditor: %s", lastWarning.c_str() );
		return pending;
	}

	// steps 2-4
	idStr out;
	idList<LightSpliceResult> results;
	const int spliced = LightMapSplice( text, committed, out, results, onlyEntity );
	if( spliced < 0 )
	{
		lastWarning.Format( "%s could not be scanned: the .map was not written", qpath.c_str() );
		return pending;
	}

	// step 5: an unchanged file is not touched. A changed one goes to a temporary file that replaces
	// the map only once every byte is in it (RenameFile replaces an existing target: MoveFileEx with
	// MOVEFILE_REPLACE_EXISTING, rename() elsewhere), so a short write never leaves a cut .map; on
	// failure every light stays pending, so the caller can retry or roll its entry back
	if( out.Length() != text.Length() || memcmp( out.c_str(), text.c_str(), out.Length() ) != 0 )
	{
		idStrStatic< MAX_OSPATH > tmpPath = qpath;
		tmpPath += ".tmp";

		// EA-8: flushed to disk before the rename (idFile::Flush returns nothing, so only the write
		// count can fail the step)
		bool written = false;
		idFile* dst = fileSystem->OpenFileWrite( tmpPath, "fs_basepath" );
		if( dst != NULL )
		{
			written = ( dst->Write( out.c_str(), out.Length() ) == out.Length() );
			dst->Flush();
			fileSystem->CloseFile( dst );
		}

		if( !written || !fileSystem->RenameFile( tmpPath, qpath, "fs_basepath" ) )
		{
			fileSystem->RemoveFile( tmpPath );
			lastWarning.Format( "could not write %s: the .map was left as it was", qpath.c_str() );
			common->Warning( "LightEditor: %s", lastWarning.c_str() );
			return pending;
		}
	}

	// step 6: a light that is now in the file is located there by name and origin from now on
	int skipped = 0;
	for( int i = 0; i < committed.Num(); i++ )
	{
		LightCommit& commit = committed[ i ];
		if( !commit.pending || ( onlyEntity != NULL && commit.entityName.Icmp( onlyEntity ) != 0 ) )
		{
			continue;
		}
		if( results[ i ].spliced )
		{
			commit.isNew = false;
			commit.onDiskOrigin = results[ i ].origin;
		}
		else
		{
			skipped++;
		}
		commit.pending = false;
	}

	common->Printf( "LightEditor: %d light(s) written to %s\n", spliced, qpath.c_str() );
	if( skipped > 0 )
	{
		lastWarning.Format( "%d light(s) not written to %s, see the console", skipped, qpath.c_str() );
	}
	else
	{
		lastWarning.Clear();
	}

	return skipped;
}


} //namespace ImGuiTools

//puncho - DLE4a (R-DLE-5): the strict one-point splice for speakers; defined at global scope as the header
// declares it, reusing the light editor's scan, rewrite and append by qualified name; its locator never
// uses LightMapLocate, whose ordinal tie policy the speaker locator must not inherit
#if defined( USE_SOUND_MIXER )

//puncho - DLE r2 (AXDLEB-5): the largest map text the splice takes; every length below, the output's included, stays
// far inside an int, so no sum or growth can wrap before idStr's Fill
static const int SPEAKER_SPLICE_MAX_TEXT = 1 << 28;

//puncho - DLE r2 (AXDLEB-5): a key or value the splice can write so the engine reads back exactly it: no quote, line
// break or control byte (the format has no escapes) and no trailing blank (idMapEntity::Parse strips it)
static bool SpeakerSpliceValueOk( const idStr& s, bool emptyOk )
{
	const int len = s.Length();
	if( len == 0 )
	{
		return emptyOk;
	}
	if( len > MAX_STRING_CHARS || ( unsigned char )s[ len - 1 ] <= ' ' )
	{
		return false;
	}
	for( int i = 0; i < len; i++ )
	{
		const unsigned char c = ( unsigned char )s[ i ];
		if( c == '"' || ( c < ' ' && c != '\t' ) )
		{
			return false;
		}
	}
	return true;
}

//puncho - DLE r2 (AXDLEB-5): the whole text read the way idLexer reads it, refusing what the quote-only scan cannot
// follow: a NUL, a block comment (the scan would rewrite a pair inside it), an unquoted token at entity level (an
// unquoted name the scan cannot see), a string that does not close on its line, and a text with no entity at all;
// primitive data inside a nested block and the leading "Version <n>" header are the only unquoted tokens
static bool SpeakerSpliceCheckText( const idStr& text, idStr& why )
{
	const int len = text.Length();
	if( len < 0 || len > SPEAKER_SPLICE_MAX_TEXT )
	{
		why.Format( "the map text is %d bytes, beyond the splice's %d", len, SPEAKER_SPLICE_MAX_TEXT );
		return false;
	}
	const char* s = text.c_str();
	if( memchr( s, 0, len ) != NULL )
	{
		why = "the map text holds a NUL byte";
		return false;
	}

	int depth = 0;
	int line = 1;
	int blocks = 0;
	int headerTokens = 0;
	//puncho - DLE r3 (AXDLEB-5): an entity's strings in the engine's pairing: a key, then its value on the same line
	bool valueNext = false;
	bool identityKey = false;
	for( int i = 0; i < len; i++ )
	{
		const char c = s[ i ];
		if( c == '\n' )
		{
			line++;
			valueNext = false;	// a pair never spans lines: the engine reads the next line's string as a key
			continue;
		}
		if( ( unsigned char )c <= ' ' )
		{
			continue;
		}
		if( c == '/' && i + 1 < len && s[ i + 1 ] == '/' )
		{
			while( i + 1 < len && s[ i + 1 ] != '\n' )
			{
				i++;
			}
			continue;
		}
		if( c == '/' && i + 1 < len && s[ i + 1 ] == '*' )
		{
			why.Format( "line %d: a block comment, which the splice does not read", line );
			return false;
		}
		if( c == '"' )
		{
			int j = i + 1;
			while( j < len && s[ j ] != '"' && s[ j ] != '\n' )
			{
				j++;
			}
			if( j >= len || s[ j ] != '"' )
			{
				why.Format( "line %d: a string that does not close on its line", line );
				return false;
			}
			//puncho - DLE r3 (AXDLEB-5): idMapEntity::Parse strips an entity key's and value's trailing blanks, the
			// scan, the duplicate check and the rewrite compare them as written; so a padded key, or a padded class, name
			// or origin value (the locator's and the name check's), is refused before any of them reads the text
			if( depth == 1 )
			{
				const bool padded = ( j > i + 1 && ( unsigned char )s[ j - 1 ] <= ' ' );
				if( !valueNext )
				{
					if( padded )
					{
						why.Format( "line %d: an entity key with trailing blanks, which the engine strips", line );
						return false;
					}
					const int keyLen = j - i - 1;
					identityKey = ( keyLen == 9 && idStr::Icmpn( s + i + 1, "classname", 9 ) == 0 )
								  || ( keyLen == 4 && idStr::Icmpn( s + i + 1, "name", 4 ) == 0 )
								  || ( keyLen == 6 && idStr::Icmpn( s + i + 1, "origin", 6 ) == 0 );
				}
				else if( padded && identityKey )
				{
					why.Format( "line %d: a class, name or origin value with trailing blanks, which the engine strips", line );
					return false;
				}
				valueNext = !valueNext;
			}
			i = j;
			continue;
		}
		if( c == '{' )
		{
			blocks += ( depth == 0 ) ? 1 : 0;
			depth++;
			valueNext = false;
			continue;
		}
		if( c == '}' )
		{
			if( depth == 0 )
			{
				why.Format( "line %d: a '}' with no '{'", line );
				return false;
			}
			depth--;
			valueNext = false;
			continue;
		}

		// an unquoted token runs to a blank, a quote, a brace or a comment
		int j = i;
		while( j < len && ( unsigned char )s[ j ] > ' ' && s[ j ] != '"' && s[ j ] != '{' && s[ j ] != '}'
				&& !( s[ j ] == '/' && j + 1 < len && ( s[ j + 1 ] == '/' || s[ j + 1 ] == '*' ) ) )
		{
			j++;
		}
		if( depth >= 2 )
		{
			i = j - 1;
			continue;
		}
		if( depth == 0 && blocks == 0 && headerTokens < 2 )
		{
			const bool versionWord = ( headerTokens == 0 && j - i == 7 && idStr::Icmpn( s + i, "Version", 7 ) == 0 );
			bool number = ( headerTokens == 1 );
			for( int k = i; number && k < j; k++ )
			{
				number = ( ( s[ k ] >= '0' && s[ k ] <= '9' ) || s[ k ] == '.' );
			}
			if( versionWord || number )
			{
				headerTokens++;
				i = j - 1;
				continue;
			}
		}
		idStr token;
		token.CopyRange( s, i, Min( j, i + 32 ) );
		why.Format( "line %d: an unquoted token '%s' %s", line, token.c_str(), ( depth == 0 ) ? "between entities" : "in an entity" );
		return false;
	}
	if( depth != 0 )
	{
		why = "the map text ends inside a block";
		return false;
	}
	if( blocks == 0 )
	{
		why = "the map text holds no entity, not even worldspawn";
		return false;
	}
	return true;
}

//puncho - DLE r2 (AXDLEB-5): a key the request touches, or an identity key, that the block holds twice: the engine
// reads the last, the rewrite would change both, so the block is refused; 'key' receives the first such key
static bool SpeakerBlockDuplicates( const idStr& text, const ImGuiTools::LightMapBlock& block, const pointSpliceRequest_t& req, idStr& key )
{
	static const char* const identity[ 3 ] = { "classname", "name", "origin" };
	const char* s = text.c_str();
	idStrList seen;
	idStr current;
	int depth = 0;
	bool isKey = true;
	for( int i = block.start + 1; i < block.end - 1; i++ )
	{
		const char c = s[ i ];
		if( c == '/' && s[ i + 1 ] == '/' )
		{
			while( i + 1 < block.end - 1 && s[ i + 1 ] != '\n' )
			{
				i++;
			}
			continue;
		}
		if( c == '{' || c == '}' )
		{
			depth += ( c == '{' ) ? 1 : -1;
			continue;
		}
		if( c != '"' )
		{
			continue;
		}
		int j = i + 1;
		while( s[ j ] != '"' )
		{
			j++;
		}
		if( depth == 0 )
		{
			if( isKey )
			{
				current.CopyRange( s, i + 1, j );
				bool touched = ( req.keys.FindKey( current ) != NULL );
				for( int k = 0; k < 3 && !touched; k++ )
				{
					touched = ( current.Icmp( identity[ k ] ) == 0 );
				}
				if( touched )
				{
					for( int k = 0; k < seen.Num(); k++ )
					{
						if( seen[ k ].Icmp( current ) == 0 )
						{
							key = current;
							return true;
						}
					}
					seen.Append( current );
				}
			}
			isKey = !isKey;
		}
		i = j;
	}
	return false;
}

//puncho - DLE r3 (AXDLEB-4): every key the update touches against the loaded level's ('req.before': present with its
// value, or absent): the block must agree, its values read as the engine reads them (trailing blanks stripped), else
// the file changed since the load and the update would overwrite a change nobody saw; 'key' receives the first that
// differs. The block holds no touched key twice (SpeakerBlockDuplicates ran first)
static bool SpeakerBlockMatchesBefore( const idStr& text, const ImGuiTools::LightMapBlock& block, const pointSpliceRequest_t& req, idStr& key )
{
	const char* s = text.c_str();
	idList<bool> seen;
	seen.SetNum( req.keys.GetNumKeyVals() );
	for( int k = 0; k < seen.Num(); k++ )
	{
		seen[ k ] = false;
	}
	idStr current;
	idStr value;
	int touched = -1;
	int depth = 0;
	bool isKey = true;
	for( int i = block.start + 1; i < block.end - 1; i++ )
	{
		const char c = s[ i ];
		if( c == '/' && s[ i + 1 ] == '/' )
		{
			while( i + 1 < block.end - 1 && s[ i + 1 ] != '\n' )
			{
				i++;
			}
			continue;
		}
		if( c == '{' || c == '}' )
		{
			depth += ( c == '{' ) ? 1 : -1;
			continue;
		}
		if( c != '"' )
		{
			continue;
		}
		int j = i + 1;
		while( s[ j ] != '"' )
		{
			j++;
		}
		if( depth == 0 )
		{
			if( isKey )
			{
				current.CopyRange( s, i + 1, j );
				touched = req.keys.FindKeyIndex( current );
			}
			else if( touched >= 0 )
			{
				value.CopyRange( s, i + 1, j );
				value.StripTrailingWhitespace();
				seen[ touched ] = true;
				const idKeyValue* loaded = req.before.FindKey( current );
				if( loaded == NULL || loaded->GetValue().Cmp( value ) != 0 )
				{
					key = current;
					return false;
				}
			}
			isKey = !isKey;
		}
		i = j;
	}
	for( int k = 0; k < seen.Num(); k++ )
	{
		if( !seen[ k ] && req.before.FindKey( req.keys.GetKeyVal( k )->GetKey() ) != NULL )
		{
			key = req.keys.GetKeyVal( k )->GetKey();
			return false;
		}
	}
	return true;
}

pointSpliceStatus_t SpliceSpeakerPoint( const idStr& text, const pointSpliceRequest_t& req, idStr& out, int& ordinal, idStr& why )
{
	ordinal = -1;
	why.Clear();

	//puncho - DLE r2 (AXDLEB-5): the request first: every written key and value must read back exactly, an update
	// never rewrites the identity keys, an append writes exactly its class and name
	if( !SpeakerSpliceValueOk( req.classname, false ) || !SpeakerSpliceValueOk( req.name, !req.append ) )
	{
		why = "the speaker's class or name cannot be written as the map reads it";
		return POINT_SPLICE_UNSUPPORTED;
	}
	for( int k = 0; k < req.keys.GetNumKeyVals(); k++ )
	{
		const idKeyValue* kv = req.keys.GetKeyVal( k );
		if( !SpeakerSpliceValueOk( kv->GetKey(), false ) || !SpeakerSpliceValueOk( kv->GetValue(), !req.append ) )
		{
			why.Format( "the key '%s' cannot be written as the map reads it", kv->GetKey().c_str() );
			return POINT_SPLICE_UNSUPPORTED;
		}
		const bool identityKey = ( kv->GetKey().Icmp( "classname" ) == 0 || kv->GetKey().Icmp( "name" ) == 0 );
		if( identityKey && ( !req.append || kv->GetValue().Icmp( ( kv->GetKey().Icmp( "name" ) == 0 ) ? req.name : req.classname ) != 0 ) )
		{
			why.Format( "the request changes the block's '%s'", kv->GetKey().c_str() );
			return POINT_SPLICE_UNSUPPORTED;
		}
	}

	//puncho - DLE r2 (AXDLEB-5): then the text, read the way the engine reads it
	if( !SpeakerSpliceCheckText( text, why ) )
	{
		return POINT_SPLICE_UNSUPPORTED;
	}

	idList<ImGuiTools::LightMapBlock> blocks;
	if( !ImGuiTools::LightMapScan( text, blocks ) )
	{
		// unbalanced braces or a broken string
		why = "the map text could not be scanned";
		return POINT_SPLICE_MALFORMED;
	}

	// the file's own line endings, as the light's rewrite takes them
	const char* eol = ( text.Find( "\r\n" ) >= 0 ) ? "\r\n" : "\n";

	// the strict locator: a named update and an append count the name's blocks, an unnamed update the
	// blocks of the class at the origin; the first is remembered, the rest only counted
	int found = -1;
	int count = 0;
	for( int b = 0; b < blocks.Num(); b++ )
	{
		const ImGuiTools::LightMapBlock& block = blocks[ b ];
		bool match;
		if( req.append || !req.name.IsEmpty() )
		{
			// the name case: the update locates by it, the append refuses to take it while a block has it
			match = ( block.hasName && block.name.Icmp( req.name ) == 0 );
		}
		else
		{
			// the unnamed case: class and on-disk origin; a tie is refused, never broken by an ordinal
			const bool sameClass = ( block.classname.Icmp( req.classname ) == 0 );
			const bool nearOrigin = ImGuiTools::LightMapOriginNear( req.diskOrigin, block.origin );
			match = ( !block.hasName && sameClass && nearOrigin );
		}
		if( !match )
		{
			continue;
		}
		count++;
		if( count == 1 )
		{
			found = b;
		}
	}

	if( req.append )
	{
		if( count > 0 )
		{
			// some block already has the name
			why.Format( "the map already has an entity named '%s'", req.name.c_str() );
			return POINT_SPLICE_AMBIGUOUS;
		}

		// a new block of the class with the name and the keys, the rest of the text byte for byte
		ImGuiTools::LightCommit commit;
		commit.classname = req.classname;
		commit.name = req.name;
		commit.dict = req.keys;
		idStr result = text;
		if( result.Length() > 0 && result[ result.Length() - 1 ] != '\n' )
		{
			result += eol;
		}
		ImGuiTools::LightMapAppendBlock( commit, eol, result );
		out = result;
		ordinal = blocks.Num();
		return POINT_SPLICE_APPENDED;
	}

	if( count == 0 )
	{
		why = "no block of the speaker's name, or of its class at its origin, is in the map";
		return POINT_SPLICE_NOT_FOUND;
	}
	if( count > 1 )
	{
		why.Format( "%d blocks match the speaker", count );
		return POINT_SPLICE_AMBIGUOUS;
	}

	const ImGuiTools::LightMapBlock& block = blocks[ found ];
	if( !req.name.IsEmpty() && block.classname.Icmp( req.classname ) != 0 )
	{
		// the name sits on a block of another class
		why.Format( "the name '%s' sits on a '%s' block", req.name.c_str(), block.classname.c_str() );
		return POINT_SPLICE_AMBIGUOUS;
	}
	//puncho - DLE r2 (AXDLEB-10): a named block is the speaker only at the origin it spawned from
	if( !req.name.IsEmpty() && !ImGuiTools::LightMapOriginNear( req.diskOrigin, block.origin ) )
	{
		why.Format( "'%s' moved in the map file since it was loaded", req.name.c_str() );
		return POINT_SPLICE_NOT_FOUND;
	}
	if( block.nested || block.broken )
	{
		// brushes or patches inside, or a key without its value on its line
		why = "the block holds primitives or a key without its value on its line";
		return POINT_SPLICE_REFUSED;
	}
	idStr dupKey;
	if( SpeakerBlockDuplicates( text, block, req, dupKey ) )
	{
		why.Format( "the block holds '%s' twice", dupKey.c_str() );
		return POINT_SPLICE_UNSUPPORTED;
	}
	//puncho - DLE r3 (AXDLEB-4): the touched keys must still be what the level loaded, absence included
	if( req.checkBefore && !SpeakerBlockMatchesBefore( text, block, req, dupKey ) )
	{
		why.Format( "the file's '%s' is not what the level loaded: the map changed on disk since the load", dupKey.c_str() );
		return POINT_SPLICE_REFUSED;
	}

	//puncho - DLE r2 (AXDLEB-10): an unnamed block moved onto another unnamed block of its class would tie on reload
	const idKeyValue* moved = req.keys.FindKey( "origin" );
	if( req.name.IsEmpty() && moved != NULL && !moved->GetValue().IsEmpty() )
	{
		idVec3 destination;
		destination.Zero();
		sscanf( moved->GetValue().c_str(), "%f %f %f", &destination.x, &destination.y, &destination.z );
		for( int b = 0; b < blocks.Num(); b++ )
		{
			if( b != found && !blocks[ b ].hasName && blocks[ b ].classname.Icmp( req.classname ) == 0
					&& ImGuiTools::LightMapOriginNear( destination, blocks[ b ].origin ) )
			{
				why.Format( "another unnamed %s sits at the destination", req.classname.c_str() );
				return POINT_SPLICE_AMBIGUOUS;
			}
		}
	}

	// everything outside the one block is copied byte for byte
	idStr result;
	result.Fill( ' ', text.Length() + 4096 );
	result.Empty();
	idStr key;
	idList<bool> foundKeys;
	result.Append( text.c_str(), block.start );
	ImGuiTools::LightMapRewriteBlock( text, block, req.keys, eol, key, foundKeys, result );
	result.Append( text.c_str() + block.end, text.Length() - block.end );
	out = result;
	ordinal = block.ordinal;
	return POINT_SPLICE_UPDATED;
}
#endif // USE_SOUND_MIXER
