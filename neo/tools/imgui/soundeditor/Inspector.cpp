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

//puncho - DLE5 (R-DLE-6, R-DLE-7): the sound editor's inspector, its definition scope first: a definition's reach for
// all its uses (the committed table's row, or inherit), the live draft over it, Save Definition through the sidecar's
// verified replace, Discard and Reload. The draw reads only the editor's state and queues; the game tic runs the edits

#include "precompiled.h"
#pragma hdrstop

#include "SoundEditor.h"

#if defined( USE_SOUND_MIXER )

#include "../imgui/BFGimgui.h"
#include "../../../sound/snd_energyOverrides.h"

namespace ImGuiTools
{

//puncho - DLE5 (R-DLE-6): one definition draft edit, live at once through DL's refresh; only a true refresh installs the
// draft row (the contract's model: stage, refresh, install in the same serial turn)
bool SoundEditor::EditDefinition( const char* name, bool clear, float metres, idStr& why )
{
	//puncho - DLE r4 (AXDLE5-4): the draft is frozen while its publication waits for a verifying read
	if( SndEnergy_Pending() )
	{
		why = "the saved table waits for its verification: Save Definition reads it again, or Discard drops the draft";
		return false;
	}
	//puncho - DLE6 (AXDLEB-19): a mounted sound that is not defaulted (a retired shader keeps its index and default wrapper)
	const idSoundShader* shader = DleUsableSound( name, why );
	if( shader == NULL )
	{
		why += ": the definition draft is unchanged";
		return false;
	}
	const idStr canonical = shader->GetName();
	if( !clear && !( metres > 0.0f && metres <= FLT_MAX ) )
	{
		why.Format( "%g is not a reach (a finite number of metres above 0): the definition draft is unchanged", metres );
		return false;
	}

	sndDistanceEdit_t e;
	memset( &e, 0, sizeof( e ) );
	e.target = SND_DISTANCE_EDIT_DEFINITION;
	e.energy.op = clear ? SND_ENERGY_CLEAR : SND_ENERGY_SET;
	e.energy.metres = clear ? 0.0f : metres;
	e.definitionName = canonical.c_str();
	if( !soundSystem->RefreshDistance( &e, 1 ) )
	{
		why.Format( "the distance law refused the reach of %s: the definition draft is unchanged", canonical.c_str() );
		return false;
	}

	// the draft row, dropped again where it equals the committed table (the same reach, or inherit where it has no row)
	const idList<sndEnergyRow_t>& committed = SndEnergy_Committed();
	const int row = SndEnergy_Find( committed, canonical );
	const bool same = clear ? ( row < 0 ) : ( row >= 0 && committed[ row ].metres == metres );
	int index = -1;
	for( int i = 0; i < defDraft.Num() && index < 0; i++ )
	{
		index = ( defDraft[ i ].name.Icmp( canonical ) == 0 ) ? i : -1;
	}
	if( same )
	{
		if( index >= 0 )
		{
			defDraft.RemoveIndex( index );
		}
	}
	else
	{
		if( index < 0 )
		{
			index = defDraft.Append( dleDefinitionEdit_t() );
		}
		defDraft[ index ].name = canonical;
		defDraft[ index ].clear = clear;
		defDraft[ index ].metres = clear ? 0.0f : metres;
	}
	defDirty = ( defDraft.Num() > 0 );
	SndEnergy_HoldDraft( defDirty );

	idStr reach;
	if( !clear )
	{
		SndEnergy_FormatMetres( metres, reach );
		reach += " m";
	}
	why.Format( "%s: %s for all uses%s", canonical.c_str(), clear ? "Inherit" : reach.c_str(),
				same ? " (the saved table's, no draft)" : " (draft: Save Definition writes it)" );
	return true;
}

//puncho - DLE5 (R-DLE-4, R-DLE-7): the committed table back in DL's rows for every drafted name, in one refresh; a
// refused refresh keeps the draft, unless the close is forced (the session ends: the draft goes, with a warning)
bool SoundEditor::DiscardDefinitionDraft( bool forced, idStr& why )
{
	if( defDraft.Num() == 0 )
	{
		defDirty = false;
		SndEnergy_HoldDraft( false );
		why = "the definition draft is empty";
		return true;
	}
	const idList<sndEnergyRow_t>& committed = SndEnergy_Committed();
	idList<sndDistanceEdit_t> edits;
	edits.SetNum( defDraft.Num() );
	for( int i = 0; i < defDraft.Num(); i++ )
	{
		const int row = SndEnergy_Find( committed, defDraft[ i ].name );
		sndDistanceEdit_t& e = edits[ i ];
		memset( &e, 0, sizeof( e ) );
		e.target = SND_DISTANCE_EDIT_DEFINITION;
		e.energy.op = ( row >= 0 ) ? SND_ENERGY_SET : SND_ENERGY_CLEAR;
		e.energy.metres = ( row >= 0 ) ? committed[ row ].metres : 0.0f;
		e.definitionName = defDraft[ i ].name.c_str();
	}
	if( !soundSystem->RefreshDistance( edits.Ptr(), edits.Num() ) )
	{
		if( !forced )
		{
			why = "the distance law refused the saved table: the definition draft stays";
			return false;
		}
		common->Warning( "SoundEditor: the distance law refused the saved table; the definition draft is dropped" );
	}
	//puncho - DLE r5 (AXDLE5-4): a publication still unverified is not the draft's: it stays (a forced close's too), so the
	// close, the prompt and the held saves keep waiting for its verification or a Reload, and a later level does not take
	// the old table for the file's
	const int count = defDraft.Num();
	defDraft.Clear();
	defDirty = false;
	SndEnergy_HoldDraft( false );
	if( SndEnergy_Pending() )
	{
		why.Format( "the definition draft (%d definition(s)) was discarded: the last verified table plays; the published table "
					"still waits for its verification: Save Definition reads it again, Reload takes the file as it is", count );
		return true;
	}
	why.Format( "the definition draft (%d definition(s)) was discarded: the saved table plays", count );
	return true;
}

//puncho - DLE5 (R-DLE-7): Save Definition. The committed table with the draft over it goes to the sidecar's verified
// replace, which refuses a stale, malformed or unreadable destination; a refusal keeps the draft playing
//puncho - DLE r4 (AXDLE5-4): a publication whose read-back failed or differed keeps the draft too (the close prompt and
// the held saves wait), and the next Save Definition only reads the file again, as Save Map's Retry does (AXDLEBR-2)
//puncho - DLE r5 (AXDLE5-4): an unverified publication is verified first, with or without a draft (Discard left none)
bool SoundEditor::SaveDefinition( idStr& why )
{
	if( SndEnergy_Pending() )
	{
		idStr verified;
		if( SndEnergy_VerifyPending( verified ) != SND_ENERGY_SAVE_VERIFIED )
		{
			why.Format( "Save Definition is not verified yet: %s; the draft stays", verified.c_str() );
			return false;
		}
		const int edits = defDraft.Num();
		defDraft.Clear();
		defDirty = false;
		SndEnergy_HoldDraft( false );
		why.Format( "definition saved and verified: %d edit(s), %d row(s) in %s", edits, SndEnergy_Committed().Num(), verified.c_str() );
		return true;
	}
	if( defDraft.Num() == 0 )
	{
		why = "the definition draft is empty: nothing was written";
		return false;
	}
	idList<sndEnergyRow_t> rows = SndEnergy_Committed();
	for( int i = 0; i < defDraft.Num(); i++ )
	{
		const dleDefinitionEdit_t& d = defDraft[ i ];
		const int row = SndEnergy_Find( rows, d.name );
		if( d.clear )
		{
			if( row >= 0 )
			{
				rows.RemoveIndex( row );
			}
			continue;
		}
		const int index = ( row >= 0 ) ? row : rows.Append( sndEnergyRow_t() );
		rows[ index ].name = d.name;
		rows[ index ].metres = d.metres;
	}
	idStr result;
	const int saved = SndEnergy_Save( rows, result );
	if( saved == SND_ENERGY_SAVE_REFUSED )
	{
		why.Format( "Save Definition refused: %s; the draft stays", result.c_str() );
		return false;
	}
	if( saved != SND_ENERGY_SAVE_VERIFIED )
	{
		why.Format( "Save Definition published but did not verify: %s; the last verified table stays the saved one and the "
					"draft stays: Save Definition reads the file again (no second write), Discard drops it", result.c_str() );
		return false;
	}
	const int count = defDraft.Num();
	defDraft.Clear();
	defDirty = false;
	SndEnergy_HoldDraft( false );
	why.Format( "definition saved: %d edit(s), %d row(s) in %s", count, rows.Num(), result.c_str() );
	return true;
}

//puncho - DLE5 (R-DLE-6): the explicit reload; a draft must be saved or discarded first, so nothing it plays is lost
bool SoundEditor::ReloadDefinitions( idStr& why )
{
	if( defDirty )
	{
		why = "save or discard the definition draft before the table is read again";
		return false;
	}
	return SndEnergy_Reload( "the sound editor's Reload", why );
}

//puncho - DLE r5 (AXDLE5-4): the sound system's unverified candidate, which outlives the draft and the session
bool SoundEditor::DefinitionUnverified() const
{
	return SndEnergy_Pending();
}

//puncho - DLE5 (R-DLE-6): the selected speaker's shader, else the browser's chosen name
const char* SoundEditor::DefinitionTarget() const
{
	if( ( selected.worldEpoch != 0 || selected.spawnId != 0 ) && !selectedShader.IsEmpty() )
	{
		return selectedShader.c_str();
	}
	return chosenShader.c_str();
}

//puncho - DLE5 (R-DLE-6): one definition command, its metres carried in the command
void SoundEditor::QueueDefinition( int action, const char* name, float metres )
{
	QueueAction( action, 0, name, NULL );
	if( sessionOpen && queued.action == action )
	{
		queued.value = metres;
	}
}

//puncho - DLE5 (R-DLE-6, R-DLE-7): the inspector's definition section: it reads the committed table and the draft and
// queues; the Save and Discard of the draft, and Reload only with no draft
void SoundEditor::DrawDefinitionInspector( bool busy )
{
	const char* target = DefinitionTarget();
	ImGui::Text( "Sound definition - all uses: %s", target[ 0 ] ? target : "none (select a speaker or choose a shader)" );
	const idList<sndEnergyRow_t>& committed = SndEnergy_Committed();
	idStr text;
	if( target[ 0 ] )
	{
		const int row = SndEnergy_Find( committed, target );
		idStr saved = "Inherit (no row)";
		if( row >= 0 )
		{
			SndEnergy_FormatMetres( committed[ row ].metres, saved );
			saved += " m";
		}
		const dleDefinitionEdit_t* edit = NULL;
		for( int i = 0; i < defDraft.Num() && edit == NULL; i++ )
		{
			edit = ( defDraft[ i ].name.Icmp( target ) == 0 ) ? &defDraft[ i ] : NULL;
		}
		if( edit != NULL && !edit->clear )
		{
			SndEnergy_FormatMetres( edit->metres, text );
			text += " m";
		}
		ImGui::Text( "saved reach: %s%s%s", saved.c_str(), ( edit != NULL ) ? "  -> draft " : "",
					 ( edit != NULL ) ? ( edit->clear ? "Inherit" : text.c_str() ) : "" );
		//puncho - DLE6 (R-DLE-8): the definition's effective metres for every use that sets none of its own (RAW on its
		// shader alone, the draft playing), under the law that plays, and its dB
		if( definitionReadout )
		{
			idStr range;
			idStr other;
			idStr skipped;
			idStr volume;
			SndEnergy_DescribeDistance( definitionResult, readoutMode, range, other, skipped );
			SndEnergy_DescribeVolume( 0.0f, definitionDb, volume );
			ImGui::TextWrapped( "%s", range.c_str() );
			ImGui::TextWrapped( "%s; dB %s", other.c_str(), volume.c_str() );
			//puncho - DLE6r2 (AXDLE6-2): the definition's law's skipped layers, drawn as the speaker readout does
			if( !skipped.IsEmpty() )
			{
				ImGui::TextWrapped( "%s", skipped.c_str() );
			}
		}
		ImGui::SetNextItemWidth( 130.0f );
		ImGui::DragFloat( "m##dleDefinitionReach", &defReachInput, 0.25f, 0.5f, 500.0f, "%.2f" );
		if( ImGui::IsItemHovered() )
		{
			ImGui::SetTooltip( "Drag or double-click to type reach in metres for all uses of this sound definition" );
		}
		ImGui::SameLine();
		ImGui::BeginDisabled( busy || SndEnergy_Pending() );	//puncho - DLE r4 (AXDLE5-4): frozen while unverified
		if( ImGui::Button( "Set reach" ) )
		{
			QueueDefinition( DLE_ACTION_DEF_SET, target, defReachInput );
		}
		ImGui::SameLine();
		if( ImGui::Button( "Inherit" ) )
		{
			QueueDefinition( DLE_ACTION_DEF_CLEAR, target, 0.0f );
		}
		//puncho - DLE6 (R-DLE-8): DL's five presets, each a reach in metres for all uses (auto-wrap to fit panel width)
		int count = 0;
		const sndEnergyPreset_t* presets = soundSystem->GetEnergyPresets( count );
		const float defWrapRight = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
		for( int i = 0; i < count; i++ )
		{
			const idStr lbl = va_str( "%s %gm##definitionPreset%d", presets[ i ].name, presets[ i ].metres, i );
			const idStr vis = va_str( "%s %gm", presets[ i ].name, presets[ i ].metres );
			const float btnW = ImGui::CalcTextSize( vis.c_str() ).x + ImGui::GetStyle().FramePadding.x * 2.0f;
			if( i > 0 && ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + btnW <= defWrapRight )
			{
				ImGui::SameLine();
			}
			if( ImGui::Button( lbl.c_str() ) )
			{
				defReachInput = presets[ i ].metres;
				QueueDefinition( DLE_ACTION_DEF_SET, target, presets[ i ].metres );
			}
		}
		ImGui::EndDisabled();
	}
	//puncho - DLE r5 (AXDLE5-4): Save Definition also verifies an unverified table with no draft; Discard needs a draft
	const bool unverified = SndEnergy_Pending();
	ImGui::BeginDisabled( busy || ( !defDirty && !unverified ) );
	if( ImGui::Button( "Save Definition" ) )
	{
		QueueDefinition( DLE_ACTION_DEF_SAVE, "", 0.0f );
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	ImGui::BeginDisabled( busy || !defDirty );
	if( ImGui::Button( "Discard definition" ) )
	{
		QueueDefinition( DLE_ACTION_DEF_DISCARD, "", 0.0f );
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	ImGui::BeginDisabled( busy || defDirty );
	if( ImGui::Button( "Reload table" ) )
	{
		QueueDefinition( DLE_ACTION_DEF_RELOAD, "", 0.0f );
	}
	ImGui::EndDisabled();
	SndEnergy_DescribeBaseline( SndEnergy_Baseline(), text );
	ImGui::TextWrapped( "table: %s; %d saved row(s), %d drafted", text.c_str(), committed.Num(), defDraft.Num() );
	if( unverified )
	{
		ImGui::TextWrapped( "the published table has not verified: Save Definition reads it again, Reload takes the file as it is" );
	}
	if( !defMessage.IsEmpty() )
	{
		ImGui::TextWrapped( "%s", defMessage.c_str() );
	}
}

//puncho - DLE5 (R-DLE-7): the definition scope for a cfg's log: the draft, the table's state and the committed rows' count
void SoundEditor::PrintDefinitionStatus() const
{
	idStr text;
	SndEnergy_DescribeBaseline( SndEnergy_Baseline(), text );
	common->Printf( "dle_status: definition %s draft %d committed %d table %s\n", defDirty ? "dirty" : "clean", defDraft.Num(),
					SndEnergy_Committed().Num(), text.c_str() );
	for( int i = 0; i < defDraft.Num(); i++ )
	{
		idStr metres;
		if( !defDraft[ i ].clear )
		{
			SndEnergy_FormatMetres( defDraft[ i ].metres, metres );
		}
		common->Printf( "dle_status: definition draft \"%s\" %s\n", defDraft[ i ].name.c_str(),
						defDraft[ i ].clear ? "inherit" : metres.c_str() );
	}
	common->Printf( "dle_status: definition message '%s'\n", defMessage.c_str() );
	common->Printf( "dle_status: definition pending %d\n", SndEnergy_Pending() ? 1 : 0 );	//puncho - DLE r4 (AXDLE5-4)
}

/*
===============================================================================

	//puncho start - DLE6 (R-DLE-8, R-DLE-9): "This speaker" and the definition's readout under the distance law, through
	DL's frozen QueryDistance, GetEnergyPresets and RefreshDistance (the game bridge sends the speaker's edits)

===============================================================================
*/

static const char* const dleLayerTags[ 5 ] = { "CHANNEL", "SPEAKER", "DEFINITION", "SHADER", "INFERRED" };

//puncho - DLE6 (R-DLE-8): once a rendered frame in the tic while the session is open (closed, nothing runs: C-DLE-1). The
// speaker answers RAW from its own inputs (legacy pair, raws, canonical definition, bypass), playing or not, unless the
// allocation acquired for it still answers CHANNEL on that same world, emitter and id; an expired one goes back to RAW.
// The definition answers RAW from its shader alone. Both under the law that plays, at the listener's distance
void SoundEditor::RefreshReadouts()
{
	readoutMode = ( cvarSystem->GetCVarInteger( "s_distanceLaw" ) == 0 ) ? 0 : 1;
	speakerReadout = false;
	speakerReadoutChannel = false;
	definitionReadout = false;
	readoutDistanceM = 0.0;
	selectedIsPlaying = false;
	selectedIsTimerOn = false;
	if( ( selected.worldEpoch != 0 || selected.spawnId != 0 ) && gameEdit->GetSpeakerDistance( selected, speakerInputs ) )
	{
		gameEdit->GetSpeakerPlayback( selected, selectedIsPlaying, selectedIsTimerOn );
		idVec3 eye;
		if( gameEdit->PlayerIsValid() )
		{
			gameEdit->PlayerGetEyePosition( eye );
			readoutDistanceM = ( double )( speakerInputs.origin - eye ).Length() * ( double )DOOM_TO_METERS;
		}
		if( channelHeld )
		{
			sndDistanceQuery_t q;
			memset( &q, 0, sizeof( q ) );
			q.kind = SND_DISTANCE_QUERY_CHANNEL;
			q.mode = readoutMode;
			q.distanceM = readoutDistanceM;
			q.world = channelWorld;
			q.emitter = channelEmitter;
			q.channelId = channelId;
			speakerReadoutChannel = ( channelEmitter == speakerInputs.emitter && soundSystem->QueryDistance( q, speakerResult ) );
			if( !speakerReadoutChannel )
			{
				channelHeld = false;
				speakerMessage.Format( "allocation %llu no longer answers (stopped, restarted or freed): the readout is RAW; acquire "
									   "again", ( unsigned long long )channelId );
			}
		}
		speakerReadout = speakerReadoutChannel || soundSystem->QueryDistance( SndEnergy_RawQuery( speakerInputs.legacyMinM,
						 speakerInputs.legacyMaxM, speakerInputs.speakerM, speakerInputs.shaderM, speakerInputs.definition,
						 speakerInputs.bypass, readoutMode, readoutDistanceM ), speakerResult );
	}
	// R-DLE-1: never parse/load unparsed sound shaders merely from hovering/selecting a browser row
	// (calling FindSound outside level load permanently pins every browsed sample via SetNeverPurge)
	const char* target = DefinitionTarget();
	const idDecl* rawDecl = ( target[ 0 ] != '\0' ) ? declManager->FindDeclWithoutParsing( DECL_SOUND, target, false ) : NULL;
	const idSoundShader* shader = ( rawDecl != NULL && rawDecl->GetState() == DS_PARSED ) ? static_cast<const idSoundShader*>( rawDecl ) : NULL;
	if( shader != NULL )
	{
		const soundShaderParms_t* p = shader->GetParms();
		readoutDefinition = shader->GetName();
		definitionDb = p->volume;
		definitionReadout = soundSystem->QueryDistance( SndEnergy_RawQuery( p->minDistance, p->maxDistance, 0.0f, p->energy,
							readoutDefinition, ( p->soundShaderFlags & SSF_GLOBAL ) != 0, readoutMode, readoutDistanceM ), definitionResult );
	}
	// Update cached falloff curve in tic via SND_DISTANCE_QUERY_RESOLVED (zero QueryDistance calls in Draw)
	if( speakerReadout )
	{
		const float reachF = ( float )speakerResult.reachM;
		const float legacyMaxF = ( float )speakerResult.legacyMaxM;
		const float maxRangeM = Max( 5.0f, Max( reachF, Max( legacyMaxF, ( float )readoutDistanceM ) ) * 1.15f );
		const bool needRebuild = !curveCacheValid
								 || curveCacheMode != readoutMode
								 || curveCacheBypass != speakerResult.bypass
								 || fabsf( curveCacheMaxRangeM - maxRangeM ) > 0.01f
								 || curveCacheNearM != speakerResult.nearM
								 || curveCacheReachM != speakerResult.reachM
								 || curveCacheLegacyMinM != speakerResult.legacyMinM
								 || curveCacheLegacyMaxM != speakerResult.legacyMaxM;
		if( needRebuild )
		{
			curveCacheMode = readoutMode;
			curveCacheBypass = speakerResult.bypass;
			curveCacheMaxRangeM = maxRangeM;
			curveCacheNearM = speakerResult.nearM;
			curveCacheReachM = speakerResult.reachM;
			curveCacheLegacyMinM = speakerResult.legacyMinM;
			curveCacheLegacyMaxM = speakerResult.legacyMaxM;

			sndDistanceQuery_t rq;
			memset( &rq, 0, sizeof( rq ) );
			rq.kind = SND_DISTANCE_QUERY_RESOLVED;
			rq.bypass = speakerResult.bypass;
			rq.legacyMinM = ( float )speakerResult.legacyMinM;
			rq.legacyMaxM = ( float )speakerResult.legacyMaxM;
			rq.nearM = speakerResult.nearM;
			rq.maxM = speakerResult.maxM;
			rq.reachM = speakerResult.reachM;
			rq.kneeM = speakerResult.kneeM;
			rq.layer = speakerResult.layer;
			memcpy( rq.rawM, speakerResult.rawM, sizeof( rq.rawM ) );
			rq.skippedMask = speakerResult.skippedMask;

			const int otherMode = ( readoutMode == 0 ) ? 1 : 0;
			for( int s = 0; s <= CURVE_STEPS; s++ )
			{
				const double d = ( double )maxRangeM * ( ( double )s / ( double )CURVE_STEPS );
				sndDistanceResult_t sr;
				rq.distanceM = d;
				rq.mode = readoutMode;
				curveCacheActiveDb[ s ] = ( soundSystem->QueryDistance( rq, sr ) && !sr.exactZero )
					? idMath::ClampFloat( -60.0f, 0.0f, ( float )sr.attenuationDb ) : -60.0f;
				rq.mode = otherMode;
				curveCacheOtherDb[ s ] = ( soundSystem->QueryDistance( rq, sr ) && !sr.exactZero )
					? idMath::ClampFloat( -60.0f, 0.0f, ( float )sr.attenuationDb ) : -60.0f;
			}
			curveCacheValid = true;
		}
	}
	else
	{
		curveCacheValid = false;
	}
	SyncEditorInputs();
}

// Helper: draw compact visual Stock vs Energy falloff curve (-60..0 dB) from tic-cached samples (zero QueryDistance in Draw)
static void DleDrawFalloffCurve( const sndDistanceResult_t& r, int activeMode, double listenerM,
								 float maxRangeM, const float* activeDb, const float* otherDb, int steps )
{
	const float availW = ImGui::GetContentRegionAvail().x;
	const float plotW = Max( 220.0f, availW );
	const float plotH = 74.0f;
	const float axisH = ImGui::GetTextLineHeight();
	const ImVec2 p0 = ImGui::GetCursorScreenPos();
	ImGui::Dummy( ImVec2( plotW, plotH + axisH + 2.0f ) );

	ImDrawList* dl = ImGui::GetWindowDrawList();
	const float x0 = p0.x;
	const float y0 = p0.y;
	const float x1 = x0 + plotW;
	const float y1 = y0 + plotH;

	dl->AddRectFilled( ImVec2( x0, y0 ), ImVec2( x1, y1 ), IM_COL32( 16, 20, 27, 235 ), 2.0f );

	// Gridlines at -20, -40 dB
	for( int g = 1; g <= 2; g++ )
	{
		const float gy = floorf( y0 + plotH * ( ( float )g / 3.0f ) ) + 0.5f;
		dl->AddLine( ImVec2( x0 + 1.0f, gy ), ImVec2( x1 - 1.0f, gy ), IM_COL32( 46, 58, 72, 120 ), 1.0f );
	}

	const float reachF = ( float )r.reachM;
	const float legacyMaxF = ( float )r.legacyMaxM;
	const float nearF = ( float )r.nearM;
	if( maxRangeM < 5.0f )
	{
		maxRangeM = 5.0f;
	}

	// Plot both laws: inactive law muted slate, active law bright amber/cyan
	for( int pass = 0; pass < 2; pass++ )
	{
		const float* samples = ( pass == 0 ) ? otherDb : activeDb;
		const ImU32 col = ( pass == 0 ) ? IM_COL32( 110, 125, 145, 130 ) : IM_COL32( 250, 198, 60, 240 );
		const float thick = ( pass == 0 ) ? 1.2f : 2.0f;
		ImVec2 prevPt( x0, y0 );
		for( int s = 0; s <= steps; s++ )
		{
			const float db = samples[ s ];
			const float px = x0 + plotW * ( ( float )s / ( float )steps );
			const float py = y0 + plotH * ( -db / 60.0f );
			const ImVec2 pt( px, idMath::ClampFloat( y0 + 1.0f, y1 - 1.0f, py ) );
			if( s > 0 )
			{
				dl->AddLine( prevPt, pt, col, thick );
			}
			prevPt = pt;
		}
	}

	// Vertical markers: near (green) and reach/stockMax (cyan)
	const float nearX = x0 + plotW * idMath::ClampFloat( 0.0f, 1.0f, nearF / maxRangeM );
	if( nearF > 0.01f && nearF < maxRangeM )
	{
		dl->AddLine( ImVec2( nearX, y0 + 1.0f ), ImVec2( nearX, y1 - 1.0f ), IM_COL32( 70, 210, 120, 150 ), 1.0f );
	}
	const float endM = ( activeMode != 0 ) ? reachF : legacyMaxF;
	if( endM > 0.01f && endM < maxRangeM )
	{
		const float endX = x0 + plotW * idMath::ClampFloat( 0.0f, 1.0f, endM / maxRangeM );
		dl->AddLine( ImVec2( endX, y0 + 1.0f ), ImVec2( endX, y1 - 1.0f ), IM_COL32( 76, 215, 240, 150 ), 1.0f );
	}

	// Live listener dot
	const float lx = x0 + plotW * idMath::ClampFloat( 0.0f, 1.0f, ( float )listenerM / maxRangeM );
	const float lDb = r.exactZero ? -60.0f : idMath::ClampFloat( -60.0f, 0.0f, ( float )r.attenuationDb );
	const float ly = idMath::ClampFloat( y0 + 3.0f, y1 - 3.0f, y0 + plotH * ( -lDb / 60.0f ) );
	dl->AddLine( ImVec2( lx, y0 + 1.0f ), ImVec2( lx, y1 - 1.0f ), IM_COL32( 220, 240, 255, 85 ), 1.0f );
	dl->AddCircleFilled( ImVec2( lx, ly ), 3.5f, IM_COL32( 76, 225, 255, 255 ) );

	dl->AddRect( ImVec2( x0, y0 ), ImVec2( x1, y1 ), IM_COL32( 65, 82, 98, 145 ), 2.0f );

	// Axis labels
	const ImU32 lblCol = IM_COL32( 140, 155, 170, 220 );
	dl->AddText( ImVec2( x0 + 3.0f, y0 + 1.0f ), lblCol, "0dB" );
	dl->AddText( ImVec2( x0 + 3.0f, y1 - axisH ), lblCol, "-60" );
	const char* legend = ( activeMode != 0 ) ? "Energy (gold) vs Stock" : "Stock (gold) vs Energy";
	const float legW = ImGui::CalcTextSize( legend ).x;
	dl->AddText( ImVec2( x1 - legW - 4.0f, y0 + 1.0f ), IM_COL32( 205, 195, 145, 200 ), legend );

	char endLbl[32];
	idStr::snPrintf( endLbl, sizeof( endLbl ), "%.0fm", maxRangeM );
	dl->AddText( ImVec2( x0, y1 + 1.0f ), lblCol, "0m" );
	char midLbl[32];
	idStr::snPrintf( midLbl, sizeof( midLbl ), "%.0fm", maxRangeM * 0.5f );
	dl->AddText( ImVec2( x0 + plotW * 0.5f - ImGui::CalcTextSize( midLbl ).x * 0.5f, y1 + 1.0f ), lblCol, midLbl );
	dl->AddText( ImVec2( x1 - ImGui::CalcTextSize( endLbl ).x, y1 + 1.0f ), lblCol, endLbl );
}

//puncho - DLE6 (R-DLE-9): one speaker command with its value, queued as the buttons queue it
void SoundEditor::QueueSpeakerValue( int action, int arg, float value )
{
	QueueAction( action, arg, NULL, NULL );
	if( sessionOpen && queued.action == action )
	{
		queued.value = value;
	}
}

//puncho - DLE6 (R-DLE-8, R-DLE-9): "This speaker": the source of the readout (RAW, or CHANNEL with its allocation), the
// curve that plays and the other law's figure, skipped raws, the dB or Inherit, the level at the listener; then its reach
// and dB edits (drafts of the map scope), the five presets and the channel's acquire. It only reads and queues
void SoundEditor::DrawSpeakerInspector( bool busy )
{
	ImGui::Text( "This speaker: %s", speakerReadoutChannel ? va( "CHANNEL, allocation %llu", ( unsigned long long )channelId ) :
				 "RAW (no verified channel)" );
	if( speakerReadout )
	{
		idStr range;
		idStr other;
		idStr skipped;
		idStr volume;
		SndEnergy_DescribeDistance( speakerResult, readoutMode, range, other, skipped );
		SndEnergy_DescribeVolume( speakerInputs.volumeDb, speakerInputs.shaderDb, volume );
		ImGui::TextWrapped( "%s", range.c_str() );
		ImGui::TextWrapped( "%s", other.c_str() );
		if( !skipped.IsEmpty() )
		{
			ImGui::TextWrapped( "%s", skipped.c_str() );
		}
		ImGui::TextWrapped( "dB: %s", volume.c_str() );
		if( speakerReadoutChannel && speakerResult.hasPath )
		{
			ImGui::Text( "direct: %.2f m | acoustic path: %.2f m | %s",
						 readoutDistanceM, speakerResult.pathM,
						 speakerResult.exactZero ? "silent" : va( "%.2f dB", speakerResult.attenuationDb ) );
		}
		else
		{
			ImGui::Text( "distance: %.2f m | attenuation: %s",
						 readoutDistanceM, speakerResult.exactZero ? "silent" : va( "%.2f dB", speakerResult.attenuationDb ) );
		}
		if( speakerReadoutChannel && speakerResult.hasAppliedDry )
		{
			ImGui::Text( "live voice dry gain: %.2f dB", speakerResult.appliedDryDb );
		}
		if( curveCacheValid )
		{
			DleDrawFalloffCurve( speakerResult, readoutMode, readoutDistanceM, curveCacheMaxRangeM, curveCacheActiveDb, curveCacheOtherDb, CURVE_STEPS );
		}
	}
	else
	{
		ImGui::TextDisabled( "no readout: the speaker no longer resolves" );
	}
	ImGui::BeginDisabled( closePrompt );
	if( ImGui::Button( "Acquire live channel" ) )
	{
		QueueAction( DLE_ACTION_ACQUIRE, 0, NULL, NULL );
	}
	if( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
	{
		ImGui::SetTooltip( "Attach readout to this speaker's active playing channel to inspect live occluded gain & path" );
	}
	ImGui::SameLine();
	if( ImGui::Button( "RAW" ) )
	{
		QueueAction( DLE_ACTION_ACQUIRE, -1, NULL, NULL );
	}
	ImGui::EndDisabled();

	ImGui::BeginDisabled( busy || selectedReadOnly );
	ImGui::SetNextItemWidth( 130.0f );
	ImGui::DragFloat( "m##dleSpeakerReach", &speakerReachInput, 0.25f, 0.5f, 500.0f, "%.2f" );
	if( ImGui::IsItemHovered() )
	{
		ImGui::SetTooltip( "Drag or double-click to enter speaker s_energy reach in metres" );
	}
	ImGui::SameLine();
	if( ImGui::Button( "Set reach##speaker" ) )
	{
		QueueSpeakerValue( DLE_ACTION_SPEAKER_REACH, 1, speakerReachInput );
	}
	ImGui::SameLine();
	if( ImGui::Button( "Inherit##speakerReach" ) )
	{
		QueueSpeakerValue( DLE_ACTION_SPEAKER_REACH, 0, 0.0f );
	}
	int count = 0;
	const sndEnergyPreset_t* presets = soundSystem->GetEnergyPresets( count );
	const float spkWrapRight = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
	for( int i = 0; i < count; i++ )
	{
		const idStr lbl = va_str( "%s %gm##speakerPreset%d", presets[ i ].name, presets[ i ].metres, i );
		const idStr vis = va_str( "%s %gm", presets[ i ].name, presets[ i ].metres );
		const float btnW = ImGui::CalcTextSize( vis.c_str() ).x + ImGui::GetStyle().FramePadding.x * 2.0f;
		if( i > 0 && ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + btnW <= spkWrapRight )
		{
			ImGui::SameLine();
		}
		if( ImGui::Button( lbl.c_str() ) )
		{
			speakerReachInput = presets[ i ].metres;
			QueueSpeakerValue( DLE_ACTION_SPEAKER_REACH, 1, presets[ i ].metres );
		}
	}
	ImGui::SetNextItemWidth( 130.0f );
	ImGui::DragFloat( "dB##dleSpeakerDb", &speakerDbInput, 0.25f, -60.0f, 24.0f, "%.2f" );
	if( ImGui::IsItemHovered() )
	{
		ImGui::SetTooltip( "Speaker s_volume offset in dB (0 = inherit shader default)" );
	}
	ImGui::SameLine();
	if( ImGui::Button( "Set dB##speaker" ) )
	{
		QueueSpeakerValue( DLE_ACTION_SPEAKER_DB, 1, speakerDbInput );
	}
	ImGui::SameLine();
	if( ImGui::Button( "Inherit##speakerDb" ) )
	{
		speakerDbInput = 0.0f;
		QueueSpeakerValue( DLE_ACTION_SPEAKER_DB, 0, 0.0f );
	}
	ImGui::EndDisabled();
	if( !speakerMessage.IsEmpty() )
	{
		ImGui::TextWrapped( "%s", speakerMessage.c_str() );
	}
}

//puncho - DLE6 (R-DLE-8): dle_status's readout lines, as the tic last took them: the layer tag, the metres, the law
void SoundEditor::PrintReadouts() const
{
	idStr range;
	idStr other;
	idStr skipped;
	idStr volume;
	if( speakerReadout )
	{
		const sndDistanceResult_t& r = speakerResult;
		SndEnergy_DescribeDistance( r, readoutMode, range, other, skipped );
		SndEnergy_DescribeVolume( speakerInputs.volumeDb, speakerInputs.shaderDb, volume );
		common->Printf( "dle_status: speaker readout %s %llu law %d layer %s reach %.9g near %.9g stock max %.9g dB %s\n",
						speakerReadoutChannel ? "CHANNEL" : "RAW", ( unsigned long long )( speakerReadoutChannel ? channelId : 0 ), readoutMode,
						( r.layer >= 0 && r.layer < 5 ) ? dleLayerTags[ r.layer ] : "?", r.reachM, r.nearM, r.legacyMaxM, volume.c_str() );
		common->Printf( "dle_status: speaker %s; %s%s%s\n", range.c_str(), other.c_str(), skipped.IsEmpty() ? "" : "; ", skipped.c_str() );
	}
	else
	{
		common->Printf( "dle_status: speaker readout none\n" );
	}
	if( definitionReadout )
	{
		const sndDistanceResult_t& r = definitionResult;
		SndEnergy_DescribeDistance( r, readoutMode, range, other, skipped );
		SndEnergy_DescribeVolume( 0.0f, definitionDb, volume );
		common->Printf( "dle_status: definition readout '%s' law %d layer %s reach %.9g near %.9g stock max %.9g dB %s\n",
						readoutDefinition.c_str(), readoutMode, ( r.layer >= 0 && r.layer < 5 ) ? dleLayerTags[ r.layer ] : "?", r.reachM,
						r.nearM, r.legacyMaxM, volume.c_str() );
		//puncho - DLE6r2 (AXDLE6-2): the definition's skipped layers, the speaker branch's form
		common->Printf( "dle_status: definition %s; %s%s%s\n", range.c_str(), other.c_str(), skipped.IsEmpty() ? "" : "; ", skipped.c_str() );
	}
	else
	{
		common->Printf( "dle_status: definition readout none\n" );
	}
	common->Printf( "dle_status: speaker message '%s'\n", speakerMessage.c_str() );
}
//puncho end

} //namespace ImGuiTools

#endif // USE_SOUND_MIXER
