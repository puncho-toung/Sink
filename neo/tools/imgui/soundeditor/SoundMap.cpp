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

//puncho - DLE4b (R-DLE-5): the sound editor's map persistence (WP-DLE 4b/4c): the served-base read the
// locator fingerprints at selection, and the Save Map action that writes one speaker into the served
// base .map through the strict splice, refusing where the light editor would only warn (a patch that
// holds the speaker)

#include "precompiled.h"
#pragma hdrstop

#include "SoundEditor.h"

#if defined( USE_SOUND_MIXER )

//puncho - DLE4a (R-DLE-5): the strict one-point splice the save writes through
#include "../util/PointEntitySplice.h"

namespace ImGuiTools
{

//puncho - DLE r2 (AXDLEB-5): the largest .map the save reads, the splice's own bound
static const int DLE_MAX_MAP_BYTES = 1 << 28;

//puncho - DLE r2 (AXDLEB-4): a bounded read of one exact OS path; 'why' names the file on failure
//puncho - DLE r5 (AXDLEBR3-2): 'physical', when given, receives the opened file as the file system names it (the exact
// read's final path; "" when it could not be had)
static bool DleReadExactNamed( const char* osPath, idStr& bytes, idStr& why, idStr* physical )
{
	bytes.Empty();
	//puncho - DLE5 (AXDLEB-3): the exact-path open that tells the OS's missing file from every other failure, for 'why'
	bool absent = false;
	int osError = 0;
	idFile* src = fileSystem->OpenExplicitFileReadStatus( osPath, absent, osError );
	if( src == NULL )
	{
		why.Format( "%s could not be opened (%s, OS error %d)", osPath, absent ? "no such file" : "the OS refused it", osError );
		return false;
	}
	if( physical != NULL )
	{
		*physical = src->GetFullPath();
	}
	const int length = src->Length();
	if( length < 0 || length > DLE_MAX_MAP_BYTES )
	{
		fileSystem->CloseFile( src );
		why.Format( "%s is %d bytes, beyond the editor's %d", osPath, length, DLE_MAX_MAP_BYTES );
		return false;
	}
	bytes.Fill( ' ', length );
	const int read = ( length > 0 ) ? src->Read( &bytes[ 0 ], length ) : 0;
	fileSystem->CloseFile( src );
	if( read != length )
	{
		bytes.Empty();
		why.Format( "%s could not be read whole", osPath );
		return false;
	}
	return true;
}

//puncho - DLE r5 (AXDLEB-4, AXDLEBR3-2): the parse's recorded handle path as the file system names it now: a name, never the
// bytes (those are the parse's own); false with the reason when the file system cannot open or name it
static bool DlePhysicalName( const char* osPath, idStr& physical, idStr& why )
{
	physical.Clear();
	bool absent = false;
	int osError = 0;
	idFile* src = fileSystem->OpenExplicitFileReadStatus( osPath, absent, osError );
	if( src == NULL )
	{
		why.Format( "%s could not be opened (%s, OS error %d): reload the map", osPath, absent ? "no such file" : "the OS refused it",
					osError );
		return false;
	}
	physical = src->GetFullPath();
	fileSystem->CloseFile( src );
	if( physical.IsEmpty() )
	{
		why.Format( "the file system could not name the file %s: reload the map", osPath );
		return false;
	}
	return true;
}

//puncho - DLE r2 (AXDLEB-2, -4): the served base map, refused unless it is the loaded level's one loose fs_basepath .map:
// the loaded map is read through MapGetLoadedFile (never a GetLevelMap parse), and a .json, .glb or .gltf of the name in
// any search path competes with the .map (the serving form depends on the layers); every look-up is a non-copying read
//puncho - merge review G2 (DR-585 narrowed): a map patch (_relight, _extra_ents) is no longer refused here: it leaves the
// .map's own bytes alone, and whether one touches the speaker being saved is SaveSpeakerMap's question
bool ReadServedMap( idStr& path, idStr& osPath, idStr& text, idStr& why, idStr* physical )
{
	text.Empty();
	osPath.Empty();
	const idStr name = gameEdit->MapGetFileName();
	const idMapFile* loaded = gameEdit->MapGetLoadedFile();
	if( name.IsEmpty() || loaded == NULL )
	{
		why = "no map is loaded: the .map was not written";
		return false;
	}
	if( loaded->IsGLTF() )
	{
		why.Format( "%s is a glTF map: the speaker save writes only .map files", name.c_str() );
		return false;
	}

	static const char* const competing[ 3 ] = { ".json", ".glb", ".gltf" };
	for( int i = 0; i < 3; i++ )
	{
		idStr other = name;
		other += competing[ i ];
		if( fileSystem->ReadFile( other.c_str(), NULL ) >= 0 )
		{
			why.Format( "%s exists beside the .map: the .map was not written", other.c_str() );
			return false;
		}
	}

	path = name;
	path.SetFileExtension( "map" );

	//puncho - DLE4b (R-DLE-5): the served-path check, as Flush decides it: the write may only go to the
	// file the level was read from, which under fs_basepath is the loose file, so a shadowing copy
	// cannot take the edits
	osPath = fileSystem->RelativePathToOSPath( path.c_str(), "fs_basepath" );
	idStr loadedPath;
	idFile* served = fileSystem->OpenFileRead( path.c_str(), false );
	if( served != NULL )
	{
		loadedPath = served->GetFullPath();
		fileSystem->CloseFile( served );
	}
	idStr basePath = osPath;
	basePath.BackSlashesToSlashes();
	loadedPath.BackSlashesToSlashes();
	if( loadedPath.Icmp( basePath.c_str() ) != 0 )
	{
		why.Format( "the level is served from '%s', not from '%s': the .map was not written",
					loadedPath.c_str(), basePath.c_str() );
		return false;
	}

	if( !DleReadExactNamed( osPath.c_str(), text, why, physical ) )
	{
		why += ": the .map was not written";
		return false;
	}
	//puncho - DLE r5 (AXDLEBR3-2): a file the file system cannot name has no identity to compare: refused
	if( physical != NULL && physical->IsEmpty() )
	{
		text.Empty();
		why.Format( "the file system could not name the file %s: the .map was not written", osPath.c_str() );
		return false;
	}
	return true;
}

//puncho - DLE r2 (AXDLEB-11): one origin every representation shares: each component in the shortest decimal both
// of the engine's readers (the map's %lf into a float, the spawn keys' %f) read back to the same float
void DleFormatOrigin( const idVec3& v, idStr& out )
{
	out.Empty();
	for( int c = 0; c < 3; c++ )
	{
		const float f = v[ c ];
		char text[ 64 ];
		if( f == 0.0f )
		{
			idStr::Copynz( text, "0", sizeof( text ) );
		}
		else
		{
			bool exact = false;
			for( int digits = 0; digits <= 9 && !exact; digits++ )
			{
				idStr::snPrintf( text, sizeof( text ), "%.*f", digits, f );
				float scanned = 0.0f;
				sscanf( text, "%f", &scanned );
				exact = ( ( float )atof( text ) == f && scanned == f );
			}
			if( !exact )
			{
				idStr::snPrintf( text, sizeof( text ), "%.9g", f );
			}
		}
		if( c > 0 )
		{
			out += " ";
		}
		out += text;
	}
}

//puncho - DLE r2 (AXDLEB-3): the file operations the verified replace uses: the engine hands in fileSystem's, a host
// probe its own with planted faults; WriteNew answers 0 when it created nothing, 1 when the file it created is not
// whole, 2 when every byte was written, flushed and closed
//puncho - DLE5 (AXDLEB-3): one exact path each: WriteNew creates only where nothing is (a temp name another writer
// holds refuses the save and is never opened or truncated), Remove deletes only that path, never the other root's copy
//puncho - DLE r4 (AXDLE5-1): Replace renames one exact path over another through the file system's wide conversion,
// with the OS's code; the temp's path is the served map's own plus a suffix, so no relative path is rebuilt
//puncho - DLE r5 (AXDLEBR3-2): ReadAll and ReadServed also name the file they read as the file system does (ReadAll when
// 'physical' is given)
struct dleMapIo_t
{
	int			( *WriteNew )( const char* osPath, const idStr& bytes, int& osError );
	bool		( *ReadAll )( const char* osPath, idStr& bytes, idStr& why, idStr* physical );
	bool		( *ReadServed )( idStr& bytes, idStr& physical, idStr& why );
	bool		( *Replace )( const char* osFrom, const char* osTo, int& osError );
	bool		( *Remove )( const char* osPath, int& osError );
};

//puncho - DLE r3 (AXDLEBR-2): the replace's outcome: nothing published (the destination untouched), published and read
// back as written, or published unverified (the rename succeeded, the read after it failed or differed: the old bytes
// are gone, so the caller must treat the speaker as committed, never roll it back)
enum dleReplaceResult_t
{
	DLE_REPLACE_NOT_WRITTEN = 0,
	DLE_REPLACE_VERIFIED = 1,
	DLE_REPLACE_UNVERIFIED = 2
};

//puncho - DLE r2 (AXDLEB-3, -4): the map replace. The temp is this save's own: a name no fixed sibling shares, that
// no file holds when it is created (DLE5: created exclusively); every byte is read back after the close; right before
// the rename the served map is read again (its form, patches and path rechecked) and must still be the bytes the
// splice read; the result is read back after the rename. Any failure before the rename leaves the destination
// untouched and removes only the temp this save created (a temp it never created is never removed)
//puncho - DLE r3 (AXDLEBR-2): returns a dleReplaceResult_t; a failed read after the rename is DLE_REPLACE_UNVERIFIED
//puncho - DLE r4 (AXDLE5-1, -6): the temp is the served file's exact path plus the suffix, checked whole before any use
// (a map near the engine's path limit gets a temp past it), and the rename is the exact wide one
//puncho - DLE r5 (AXDLEBR3-2): 'physicalMap' is the file the selection verified, as the file system names it: right before
// the rename the served map must still be that file, not only those bytes (an identical copy elsewhere, a case-only twin);
// 'published' receives the file the publication reached (the read-back's, else the one checked before the rename)
static int DleReplaceVerified( const dleMapIo_t& io, const char* relMap, const char* osMap, const char* physicalMap,
							   const idStr& before, const idStr& after, unsigned int nonce, idStr& published, idStr& why )
{
	published = physicalMap;
	idStr suffix;
	suffix.Format( ".dle-%08x.tmp", nonce );
	idStr relTmp = relMap;
	relTmp += suffix;
	idStr osTmp = osMap;
	osTmp += suffix;
	if( osTmp.Length() >= MAX_OSPATH )
	{
		why.Format( "the temp beside %s would be %d bytes, beyond the engine's %d: the .map was not written", osMap, osTmp.Length(),
					MAX_OSPATH - 1 );
		return DLE_REPLACE_NOT_WRITTEN;
	}

	//puncho - DLE5 (AXDLEB-3): the exclusive create is the one test of the temp's name: a file already there, or one
	// arriving from another writer, refuses here and is never touched
	int osError = 0;
	const int created = io.WriteNew( osTmp.c_str(), after, osError );
	if( created == 0 )
	{
		why.Format( "%s could not be created (OS error %d): the .map was not written", relTmp.c_str(), osError );
		return DLE_REPLACE_NOT_WRITTEN;
	}
	idStr check;
	idStr readWhy;
	idStr physical;
	if( created != 2 )
	{
		why.Format( "%s could not be written whole: the .map was not written", relTmp.c_str() );
	}
	else if( !io.ReadAll( osTmp.c_str(), check, readWhy, NULL ) || check.Length() != after.Length()
			 || memcmp( check.c_str(), after.c_str(), after.Length() ) != 0 )
	{
		why.Format( "%s does not read back as written: the .map was not written", relTmp.c_str() );
	}
	else if( !io.ReadServed( check, physical, readWhy ) )
	{
		why.Format( "%s at the replace", readWhy.c_str() );
	}
	else if( physical.Cmp( physicalMap ) != 0 )
	{
		why.Format( "%s is now served from %s, not from the file selected (%s): the .map was not written; reload the map", relMap,
					physical.c_str(), physicalMap );
	}
	else if( check.Length() != before.Length() || memcmp( check.c_str(), before.c_str(), before.Length() ) != 0 )
	{
		why.Format( "%s changed on disk while it was being saved: the .map was not written; reload the map", relMap );
	}
	else if( !io.Replace( osTmp.c_str(), osMap, osError ) )
	{
		why.Format( "%s could not replace %s (OS error %d): the map was left as it was", relTmp.c_str(), relMap, osError );
	}
	else
	{
		if( !io.ReadAll( osMap, check, readWhy, &physical ) || check.Length() != after.Length()
				|| memcmp( check.c_str(), after.c_str(), after.Length() ) != 0 )
		{
			why.Format( "%s was replaced but does not read back as written: Retry reads it again, or reload the map", relMap );
			return DLE_REPLACE_UNVERIFIED;
		}
		//puncho - DLE r5 (AXDLEBR3-2): the file that now holds the bytes, as the file system names it
		published = physical.IsEmpty() ? idStr( physicalMap ) : physical;
		return DLE_REPLACE_VERIFIED;
	}

	//puncho - DLE5 (AXDLEB-3): the cleanup deletes the exact temp this save created, in this root only
	int removeError = 0;
	if( !io.Remove( osTmp.c_str(), removeError ) )
	{
		why += va( "; the temp %s could not be removed (OS error %d)", osTmp.c_str(), removeError );
	}
	return DLE_REPLACE_NOT_WRITTEN;
}

//puncho - DLE r2 (AXDLEB-3): the engine's side of the replace: the file system's explicit opens and its rename
//puncho - DLE5 (AXDLEB-3): the temp created exclusively at its exact path (never over a file already there)
static int DleIoWriteNew( const char* osPath, const idStr& bytes, int& osError )
{
	idFile* dst = fileSystem->OpenExplicitFileWriteNew( osPath, osError );
	if( dst == NULL )
	{
		return 0;
	}
	const bool written = ( dst->Write( bytes.c_str(), bytes.Length() ) == bytes.Length() );
	const bool flushed = dst->FlushChecked();
	fileSystem->CloseFile( dst );
	return ( written && flushed ) ? 2 : 1;
}

//puncho - DLE r4 (AXDLE5-1): RenameFile's ANSI MoveFileEx could replace a file in another folder than the temp's
static bool DleIoReplace( const char* osFrom, const char* osTo, int& osError )
{
	return fileSystem->RenameExplicitFile( osFrom, osTo, true, osError );
}

//puncho - DLE5 (AXDLEB-3): the exact temp deleted, never the relative name under both roots (RemoveFile's)
static bool DleIoRemove( const char* osPath, int& osError )
{
	return fileSystem->RemoveExplicitFile( osPath, osError );
}

//puncho - DLE r2 (AXDLEB-4): the served map read again at the replace: the same path, every check rerun
//puncho - DLE r5 (AXDLEBR3-2): and the file it reads, named by the file system, for the replace to compare
static idStr dleServedPath;

static bool DleIoReadServed( idStr& bytes, idStr& physical, idStr& why )
{
	idStr path;
	idStr osPath;
	if( !ReadServedMap( path, osPath, bytes, why, &physical ) )
	{
		return false;
	}
	if( path.Icmp( dleServedPath ) != 0 )
	{
		why.Format( "the served map is now %s", path.c_str() );
		return false;
	}
	return true;
}

//puncho - DLE5 (AXDLEB-3): the exact-path operations: no existence probe, no save-root path
static const dleMapIo_t dleMapFileIo =
{
	DleIoWriteNew, DleReadExactNamed, DleIoReadServed, DleIoReplace, DleIoRemove
};

//puncho - DLE4c (R-DLE-5): the panel's Save Map; it writes the selected speaker into the served base .map through the
// strict splice; DLE r2 (AXDLEB-9): on success the written block is frozen as the commit record and the draft is
// committed (nothing rolls back across it); every refusal writes nothing and says why in 'why', a success leaves the
// written path in 'why'
bool SoundEditor::SaveSpeakerMap( idStr& why )
{
	//puncho - DLE4c (R-DLE-5): the selection must be live and writable; the panel enables the button
	// only then, this is the gate
	if( reconcilePending )
	{
		why = "a saved speaker waits for its in-memory reconcile: use Retry";
		return false;
	}
	if( selected.worldEpoch == 0 && selected.spawnId == 0 )
	{
		why = "no speaker is selected: the .map was not written";
		return false;
	}
	if( selectedReadOnly )
	{
		why.Format( "the selected speaker is read-only (%s): the .map was not written", selectedReadOnlyWhy.c_str() );
		return false;
	}
	if( !selectedProvisional && !locatorValid )
	{
		why = "the selected speaker has no block in the loaded map: the .map was not written";
		return false;
	}
	idEntity* ent = gameEdit->ResolveSpeaker( selected );
	if( !ent )
	{
		why = "the selected speaker no longer resolves: the .map was not written";
		return false;
	}

	//puncho - DLE r3 (AXDLEBR-1): before any byte is written, the limits the commit and every later load must keep
	//puncho - DLE r4 (DR-611): the file's own: an append's ordinal inside the map's 65535 entities (no world-store row
	// or slot: an editor speaker is bound to neither)
	if( !gameEdit->MapPreflightSpeaker( selected, selectedProvisional, why ) )
	{
		return false;
	}

	idStr path;
	idStr osPath;
	idStr text;
	idStr physical;
	if( !ReadServedMap( path, osPath, text, why, &physical ) )
	{
		return false;
	}

	//puncho - DLE4c (R-DLE-5): the served base must still be the file it was at selection, and the loaded map the
	// object the locator was found in
	//puncho - DLE r3 (AXDLEB-4): a selection whose file no source identity verified refuses with that reason
	if( !locatorBaseValid )
	{
		why = locatorBaseWhy.IsEmpty() ? "the served map could not be verified at selection: reload the map first" : locatorBaseWhy.c_str();
		return false;
	}
	//puncho - DLE r5 (AXDLEBR3-2): the file itself, as the file system names it: the same bytes in another file (a copy now
	// served from elsewhere, a case-only twin on a case-sensitive folder) are not the file the selection verified
	if( physical.Cmp( locatorPhysical ) != 0 )
	{
		why.Format( "the served map is now %s, not the file selected (%s): reload the map first", physical.c_str(),
					locatorPhysical.c_str() );
		return false;
	}
	if( text.Length() != locatorBaseLength || CRC32_BlockChecksum( text.c_str(), text.Length() ) != locatorBaseCRC )
	{
		why = "the served map changed on disk since selection: reload the map first";
		return false;
	}
	const idMapFile* loaded = gameEdit->MapGetLoadedFile();
	if( loaded == NULL || loaded != locatorMap || loaded->GetNumEntities() != locatorEntityCount )
	{
		why = "the loaded map changed since selection: select the speaker again";
		return false;
	}

	//puncho start - merge review G2 (DR-585 narrowed): the patches apply over the .map at every load: _relight changes keys of
	// the map's own entities only, _extra_ents changes keys by name or adds entities after the map's own. The save goes into
	// the .map alone, so it holds when no patch, on disk now or merged at the load, has the speaker; a new speaker's entity
	// number in the file must also be the loaded map's, which an entity added by a patch has taken
	const idStr speakerName = selectedProvisional ? gameEdit->EntityGetSpawnArgs( ent )->GetString( "name" ) : locatorName.c_str();
	idStr patchFile;
	if( loaded->FindEntityPatch( speakerName.c_str(), patchFile ) )
	{
		why.Format( "%s holds '%s' too and wins over the .map at every load, so this save would not last: the .map was not written; "
					"edit the speaker in that file, or take it out of there and load the map again", patchFile.c_str(), speakerName.c_str() );
		return false;
	}
	const idList<mapPatchEntity_t>& patched = loaded->GetPatchEntities();
	for( int i = 0; i < patched.Num(); i++ )
	{
		if( selectedProvisional && patched[ i ].result == MAP_PATCH_APPENDED )
		{
			why.Format( "%s line %d adds an entity of its own, so a new speaker would not get the same entity number in the .map and "
						"in the loaded map: the .map was not written; move the entities that file adds into the .map and load the map "
						"again, or place the speaker in the map editor", patched[ i ].file.c_str(), patched[ i ].line );
			return false;
		}
		if( !selectedProvisional && patched[ i ].entity == locatorOrdinal )
		{
			why.Format( "%s line %d changed or added this speaker when the map was loaded: the .map was not written; edit the "
						"speaker there, or load the map again if that entry is gone", patched[ i ].file.c_str(), patched[ i ].line );
			return false;
		}
	}
	//puncho end

	//puncho - DLE r2 (AXDLEB-11, -20): the request: a provisional speaker is appended with its authored keys in a fixed
	// order (class, name, origin, then the editable keys it authors), an existing one is updated with only its changed
	// keys: a moved origin in the one round-trip form, and the draft's key edits
	idStr origin;
	DleFormatOrigin( selectedDraftOrigin, origin );
	pointSpliceRequest_t req;
	req.keys.Clear();
	req.checkBefore = false;
	req.before.Clear();
	if( selectedProvisional )
	{
		const idDict* args = gameEdit->EntityGetSpawnArgs( ent );
		req.append = true;
		req.classname = args->GetString( "classname" );
		req.name = args->GetString( "name" );
		req.diskOrigin = selectedDraftOrigin;
		req.keys.Set( "classname", req.classname );
		req.keys.Set( "name", req.name );
		req.keys.Set( "origin", origin );
		// the placement's own keys with the draft's edits, never the class defaults the spawn merged in
		// Persist every authored editable key (not just the original 4) so provisional edits are never dropped on Save Map
		static const char* const appended[ 11 ] =
		{
			"s_shader", "s_volume", "s_energy", "s_mindistance", "s_maxdistance",
			"s_looping", "s_omni", "s_occlusion", "s_waitfortrigger", "wait", "random"
		};
		for( int i = 0; i < 11; i++ )
		{
			idStr value;
			if( DraftAuthored( appended[ i ], value ) && !value.IsEmpty() )
			{
				req.keys.Set( appended[ i ], value );
			}
		}
	}
	else
	{
		req.append = false;
		req.classname = locatorClassname;
		req.name = locatorName;
		req.diskOrigin = locatorDiskOrigin;
		if( selectedDraftOrigin != selectedOrigin )
		{
			req.keys.Set( "origin", origin );
		}
		for( int i = 0; i < draftKeys.GetNumKeyVals(); i++ )
		{
			req.keys.Set( draftKeys.GetKeyVal( i )->GetKey(), draftKeys.GetKeyVal( i )->GetValue() );
		}
		if( req.keys.GetNumKeyVals() == 0 )
		{
			why = "the draft changes nothing the map holds: nothing was written";
			return false;
		}

		//puncho - DLE r3 (AXDLEB-4): the touched keys as the level loaded them (absence included), which the file's block
		// must still hold, so a change made on disk since the load is refused rather than overwritten
		req.checkBefore = true;
		const idDict& loadedKeys = loaded->GetEntity( locatorOrdinal )->epairs;
		for( int i = 0; i < req.keys.GetNumKeyVals(); i++ )
		{
			const idKeyValue* kv = loadedKeys.FindKey( req.keys.GetKeyVal( i )->GetKey() );
			if( kv != NULL )
			{
				req.before.Set( kv->GetKey(), kv->GetValue() );
			}
		}
	}

	//puncho - DLE6 (AXDLEB-11): a worldspawn "removeEntities*" key naming the speaker's class removes every such block at
	// each load (idMapFile::Parse, MapFile.cpp:1827), so the saved speaker would never spawn: refused, naming the key
	const idMapEntity* worldspawn = ( loaded->GetNumEntities() > 0 ) ? loaded->GetEntity( 0 ) : NULL;
	for( const idKeyValue* kv = ( worldspawn != NULL ) ? worldspawn->epairs.MatchPrefix( "removeEntities", NULL ) : NULL; kv != NULL;
			kv = worldspawn->epairs.MatchPrefix( "removeEntities", kv ) )
	{
		if( kv->GetValue().Icmp( req.classname ) == 0 )
		{
			why.Format( "the worldspawn's \"%s\" \"%s\" removes every %s block when the map loads, this speaker's too: the .map "
						"was not written", kv->GetKey().c_str(), kv->GetValue().c_str(), req.classname.c_str() );
			return false;
		}
	}

	//puncho - DLE r2 (AXDLEB-5, -10): the strict splice, and the block it found must be the loaded map's
	idStr out;
	int ordinal = -1;
	idStr spliceWhy;
	const pointSpliceStatus_t status = SpliceSpeakerPoint( text, req, out, ordinal, spliceWhy );
	if( status != POINT_SPLICE_UPDATED && status != POINT_SPLICE_APPENDED )
	{
		why.Format( "%s: the .map was not written", spliceWhy.c_str() );
		return false;
	}
	const int expected = ( status == POINT_SPLICE_APPENDED ) ? loaded->GetNumEntities() : locatorOrdinal;
	if( ordinal != expected )
	{
		why.Format( "the file's block %d is the loaded map's %d: the .map was not written; reload the map", ordinal, expected );
		return false;
	}

	//puncho - DLE r2 (AXDLEB-3): the verified replace; an unchanged file is not touched
	//puncho - DLE r3 (AXDLEBR-2): only a replace that published nothing is a refusal; a published one, verified or not,
	// commits the draft below
	int replaced = DLE_REPLACE_VERIFIED;
	idStr published = locatorPhysical;	//puncho - DLE r5 (AXDLEBR3-2): the file the publication reaches
	const bool wrote = ( out.Length() != text.Length() || memcmp( out.c_str(), text.c_str(), out.Length() ) != 0 );
	if( wrote )
	{
		static unsigned int saves = 0;
		saves++;
		dleServedPath = path;
		const unsigned int nonce = ( ( unsigned int )Sys_Milliseconds() * 2654435761u ) ^ ( ( unsigned int )sessionToken << 20 ) ^ saves;
		replaced = DleReplaceVerified( dleMapFileIo, path.c_str(), osPath.c_str(), locatorPhysical.c_str(), text, out, nonce, published,
									   why );
		if( replaced == DLE_REPLACE_NOT_WRITTEN )
		{
			return false;
		}
	}

	//puncho - DLE r2 (AXDLEB-9): the file holds the speaker now: the record is frozen, the draft is committed, and only
	// the in-memory reconcile is left; the next save compares against the new file
	commit.append = ( status == POINT_SPLICE_APPENDED );
	commit.ordinal = ordinal;
	commit.classname = req.classname;
	commit.name = req.name;
	commit.fromOrigin = locatorDiskOrigin;
	commit.keys = req.keys;

	//puncho - DLE r3 (AXDLEB-9, AXDLEBR-1, -2): the rest of the record, frozen with it: the speaker and its world, the
	// written bytes' identity (it becomes the source identity: the disk is compared with it, never resampled into it),
	// whether the rename's read-back failed, the live shader and loop
	commitSpeaker = selected;
	commitGeneration = worldGeneration;
	commitUnverified = ( replaced == DLE_REPLACE_UNVERIFIED );
	commitLeftPending = false;
	commitWrittenLength = out.Length();
	commitWrittenCRC = CRC32_BlockChecksum( out.c_str(), out.Length() );
	const idDict* live = gameEdit->EntityGetSpawnArgs( ent );
	const idKeyValue* liveShader = live->FindKey( "s_shader" );
	const idKeyValue* liveLoop = live->FindKey( "s_looping" );
	commitShaderPresent = ( liveShader != NULL );
	commitShader = ( liveShader != NULL ) ? liveShader->GetValue().c_str() : "";
	commitLoopPresent = ( liveLoop != NULL );
	commitLoop = ( liveLoop != NULL ) ? liveLoop->GetValue().c_str() : "";
	if( wrote )
	{
		//puncho - DLE r4 (DR-611): the file now holds what the world's gameplay state does not: gameplay saves are refused
		// until the next map load (MapEdited), verified or not; the identity is the bytes written, at the same path
		//puncho - DLE r5 (AXDLEBR3-2): in the file the publication reached, as the file system names it
		mapEdited = true;
		sourceValid = true;
		sourceWritten = true;
		sourcePath = published;
		sourceLength = commitWrittenLength;
		sourceCRC = commitWrittenCRC;
	}

	reconcilePending = true;
	mapDirty = false;
	locatorBaseLength = commitWrittenLength;
	locatorBaseCRC = commitWrittenCRC;
	locatorPhysical = published;	//puncho - DLE r5 (AXDLEBR3-2)
	lastSavePath = path;
	if( commitUnverified )
	{
		return false;	// 'why' says the file was replaced and how to verify it
	}
	why = path;
	return true;
}

//puncho - DLE r3 (AXDLEB-4): the served file against the identity the editor knows: the bytes it last wrote for this
// map, else what the level read when it loaded the file
//puncho - DLE r4 (AXDLEB-4): both kept from the gameplay parse (RecordLevelSource): the physical file and its content,
// never the time of the map object an editor's reparse made (that adopted a file changed since the load) nor a file
// served from another path with the same time (a copy removed from a higher root exposes another)
//puncho - DLE r5 (AXDLEBR3-2): the served file as the file system names it, compared exactly with the physical file of the
// identity: the file system already decided case, short names and links, so a string fold would only join distinct files
bool SoundEditor::VerifySource( const idStr& physical, const idStr& text, idStr& why ) const
{
	if( !sourceValid )
	{
		why = sourceWhy.IsEmpty() ? "the level's .map has no identity from its load: reload the map" : sourceWhy.c_str();
		return false;
	}
	if( physical.IsEmpty() || physical.Cmp( sourcePath ) != 0 )
	{
		why.Format( "the level was loaded from %s, but %s is served now: reload the map", sourcePath.c_str(),
					physical.IsEmpty() ? "a file the file system cannot name" : physical.c_str() );
		return false;
	}
	if( text.Length() != sourceLength || CRC32_BlockChecksum( text.c_str(), text.Length() ) != sourceCRC )
	{
		why = sourceWritten ? "the .map changed on disk since this editor saved it: reload the map"
			  : "the .map changed on disk since the level loaded it: reload the map";
		return false;
	}
	return true;
}

//puncho - DLE r4 (AXDLEB-4): the gameplay parse's identity, taken by LoadMap once the level's map object is in place;
// a reused gameplay object keeps the identity it has. An editor's reparse takes none (NoteLevelReparse keeps its record)
//puncho - DLE r5 (AXDLEB-4): the identity is the parse's own record (Lexer.cpp: the lexer's file handle and the buffer it
// parsed), never a read after the parse: an export landing between the parse and this call is a different file, and a
// touched time alone changes nothing; a reuse of an object an editor's reparse made takes that reparse's record. Only the
// handle's path is resolved here, to the physical file as the file system names it (a name, no byte of the file)
void SoundEditor::RecordLevelSource( bool parsed, const dleParsedSource_t& read )
{
	if( !parsed && !sourceReparsed )
	{
		return;
	}
	const dleParsedSource_t from = parsed ? read : reparsedSource;
	sourceReparsed = false;
	reparsedSource = dleParsedSource_t();
	sourceValid = false;
	sourceWritten = false;
	sourcePath.Clear();
	sourceLength = 0;
	sourceCRC = 0;
	if( !from.valid )
	{
		sourceWhy = "the level's .map was not read whole from one file by its parse: reload the map";
		return;
	}
	idStr physical;
	if( !DlePhysicalName( from.path.c_str(), physical, sourceWhy ) )
	{
		return;
	}
	sourceValid = true;
	sourcePath = physical;
	sourceLength = from.length;
	sourceCRC = from.crc;
	sourceWhy.Clear();
}

//puncho - DLE r4 (AXDLEB-4): GetLevelMap replaced the map object with a parse of the disk: the identity stays the gameplay
// parse's while this world runs, and a later load that reuses the new object takes it afresh
//puncho - DLE r5 (AXDLEB-4): from this reparse's own record
void SoundEditor::NoteLevelReparse( const dleParsedSource_t& read )
{
	sourceReparsed = true;
	reparsedSource = read;
}

//puncho - DLE r2 (AXDLEB-9): the reconcile of the frozen record into the loaded map, never a disk access, so Retry writes
// nothing; once the block holds exactly the record the baseline advances over it, re-captured from the live speaker
bool SoundEditor::CommitSavedSpeaker( idStr& why, bool recapture )
{
	if( !reconcilePending )
	{
		return true;
	}

	//puncho - DLE r3 (AXDLEB-9): the record belongs to the world it was saved in; a restart since repopulated the level
	// from the stale in-memory map, so only a reload (which reads the file) resolves it
	if( commitGeneration != worldGeneration )
	{
		why.Format( "%s holds the saved speaker, but the world restarted since the save: reload the map", lastSavePath.c_str() );
		return false;
	}

	//puncho - DLE r3 (AXDLEBR-2): a rename whose read-back failed: the file must hold the bytes written before anything
	// builds on them (a read, never a write)
	if( commitUnverified )
	{
		idStr path;
		idStr osPath;
		idStr text;
		idStr readWhy;
		idStr physical;
		if( !ReadServedMap( path, osPath, text, readWhy, &physical ) )
		{
			why.Format( "%s; the saved file is not verified yet: Retry, or reload the map", readWhy.c_str() );
			return false;
		}
		//puncho - DLE r5 (AXDLEBR3-2): the file the save published, as the file system names it: the same bytes in another
		// file (a copy now served from elsewhere) verify nothing about it
		if( physical.Cmp( sourcePath ) != 0 )
		{
			why.Format( "%s is now served from %s, not from the file the save published (%s): reload the map", path.c_str(),
						physical.c_str(), sourcePath.c_str() );
			return false;
		}
		if( text.Length() != commitWrittenLength || CRC32_BlockChecksum( text.c_str(), text.Length() ) != commitWrittenCRC )
		{
			why.Format( "%s does not hold the bytes the save wrote: reload the map", path.c_str() );
			return false;
		}
		commitUnverified = false;
	}

	//puncho - DLE r3 (AXDLEB-9): while the saved speaker lives it must still have the shader and loop it was saved with,
	// or the baseline would advance over a live state the file does not hold
	idEntity* live = gameEdit->ResolveSpeaker( commitSpeaker );
	if( live != NULL )
	{
		const idDict* args = gameEdit->EntityGetSpawnArgs( live );
		const idKeyValue* shader = args->FindKey( "s_shader" );
		const idKeyValue* loop = args->FindKey( "s_looping" );
		if( ( shader != NULL ) != commitShaderPresent || ( shader != NULL && shader->GetValue().Cmp( commitShader ) != 0 )
				|| ( loop != NULL ) != commitLoopPresent || ( loop != NULL && loop->GetValue().Cmp( commitLoop ) != 0 ) )
		{
			why.Format( "the saved speaker's live shader or loop changed since the save; %s holds the speaker: reload the map",
						lastSavePath.c_str() );
			return false;
		}
	}

	idStr commitWhy;
	if( !gameEdit->MapCommitSpeaker( commit, commitSpeaker, commitWhy ) )
	{
		why.Format( "%s; the .map holds the speaker, use Retry", commitWhy.c_str() );
		return false;
	}
	reconcilePending = false;
	commitLeftPending = false;

	//puncho - DLE r3 (AXDLEB-9): the selection advances only while it is the saved speaker; the fingerprint is the
	// written one the record froze (CaptureBaseline compares the disk with it, never adopts the disk)
	if( !recapture || selected.worldEpoch != commitSpeaker.worldEpoch || selected.spawnId != commitSpeaker.spawnId )
	{
		return true;
	}
	draftKeys.Clear();
	idEntity* ent = gameEdit->ResolveSpeaker( selected );
	if( !ent )
	{
		// the speaker left the world after the write; its block is reconciled all the same
		ClearSelection();
		return true;
	}
	selectedProvisional = false;
	CaptureBaseline( ent, NULL );
	if( selectedReadOnly || locatorOrdinal != commit.ordinal )
	{
		common->Warning( "SoundEditor: the saved speaker is not located again at entity %d: %s", commit.ordinal,
						 selectedReadOnlyWhy.c_str() );
	}
	return true;
}

//puncho - DLE4d (R-DLE-5): the panel's one save: it writes the speaker to the served base .map and
// reconciles the in-memory map and the baseline over it; while a reconcile is pending the disk
// already holds the speaker, so it re-runs the reconcile alone, never a second write; on failure
// 'why' holds the reason, on success it holds the written path
bool SoundEditor::SaveAndReconcile( idStr& why )
{
	if( reconcilePending )
	{
		if( !CommitSavedSpeaker( why, true ) )
		{
			return false;
		}
		why = lastSavePath;
		return true;
	}

	if( !SaveSpeakerMap( why ) )
	{
		return false;
	}
	if( !CommitSavedSpeaker( why, true ) )
	{
		return false;
	}
	why = lastSavePath;
	return true;
}

} //namespace ImGuiTools

#endif // USE_SOUND_MIXER
