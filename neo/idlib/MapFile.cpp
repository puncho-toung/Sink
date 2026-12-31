/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015-2025 Robert Beckebans
Copyright (C) 2020 Admer (id Tech Fox)
Copyright (C) 2022 Harrie van Ginneken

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

#include "MapFile_local.h"
#include <algorithm>
#include <climits>
#include <cstdlib>

idCVar gltf_MapSceneName( "gltf_MapSceneName", "Scene", CVAR_SYSTEM , "Scene to use when d-mapping a gltf/glb" );

static bool LayerHoldsPatch( const char* mapName, int layer );	//puncho - MP-A5 (K41)

/*
===============
idMapFile::Parse
===============
*/
bool idMapFile::Parse( const char* filename, bool ignoreRegion, bool osPath, bool ignoreExtraEnts, int patchLayerLimit, bool layerEntitiesCRCs )
{
	idList<char> layerText;		//puncho - MP-A5 (K41): a patch's text read from one layer; outlives src
	// no string concatenation for epairs and allow path names for materials
	idLexer src( LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );
	idToken token;
	idStr fullName;
	idMapEntity* mapEnt;
	int i, j, k;

	idStr extension;
	name = filename;
	name.StripFileExtension();
	name.StripFileExtension(); // RB: there might be .map.map
	fullName = name;
	hasPrimitiveData = false;
	//puncho start - Phase 2C 2C-2 (WP2.3): a parse forgets the last one's fold
	delete terrain;
	terrain = NULL;
	numTerrainEntities = 0;
	//puncho end
	// WP-SL2: clear prior sharelocked data before parsing
	ClearShareData();
	shareVersion = 0;
	fileEntityCount = 0;
	valve220Format = false;
	gltfFormat = false;

	//puncho start - MP-A5 (K21a): with layers the form served from the highest layer is read, so a mod's .map replaces
	// a lower layer's .json or glTF; the json > glb > gltf > map order breaks ties inside one layer only
	const char* servedForm = NULL;
	if( readLayer < 0 && !osPath && idLib::fileSystem->GetNumLayers() > 1 )
	{
		// P1-M2: a top-level merging parse lists the layers afresh, so a map file or a patch added to or removed from a
		// layer since the last query serves, and merges, as a fresh process would
		if( !ignoreExtraEnts )
		{
			idLib::fileSystem->ClearLayerSets();
		}
		static const char* forms[] = { "json", "glb", "gltf", "map" };
		int servedLayer = -1;
		for( int form = ignoreRegion ? 1 : 0; form < 4; form++ )
		{
			fullName.SetFileExtension( forms[form] );
			const int layer = idLib::fileSystem->GetFileLayer( fullName );
			if( layer > servedLayer )
			{
				servedLayer = layer;
				servedForm = forms[form];
			}
		}
	}
	//puncho end

	bool isJSON = false;
	if( !ignoreRegion && ( servedForm == NULL || idStr::Cmp( servedForm, "json" ) == 0 ) )	//puncho - MP-A5 (K21a)
	{
		// RB: try loading a .json file first
		fullName.SetFileExtension( "json" );
		if( readLayer >= 0 )	//puncho - MP-A5 (K41): a patch reads its own layer's copy, never the served one
		{
			LoadLayerSource( src, fullName, layerText );
		}
		else
		{
			src.LoadFile( fullName, osPath );
		}

		if( src.IsLoaded() )
		{
			isJSON = true;
		}
	}

	bool isGTLF = false;
	if( !src.IsLoaded() && readLayer < 0 )	//puncho - MP-A5 (K41): a patch is a .map or a .json
	{
		// HVG: try loading a .gltf/glb second
		fullName.SetFileExtension( "glb" );
		isGTLF = ( servedForm == NULL || idStr::Cmp( servedForm, "glb" ) == 0 ) && src.LoadFile( fullName, osPath );	//puncho - MP-A5 (K21a)
		if( !isGTLF )
		{
			fullName.SetFileExtension( "gltf" );
			isGTLF = ( servedForm == NULL || idStr::Cmp( servedForm, "gltf" ) == 0 ) && src.LoadFile( fullName, osPath );	//puncho - MP-A5 (K21a)
		}
	}

	if( !src.IsLoaded() && ( servedForm == NULL || idStr::Cmp( servedForm, "map" ) == 0 ) )	//puncho - MP-A5 (K21a)
	{
		// now try a .map file
		fullName.SetFileExtension( "map" );
		if( readLayer >= 0 )	//puncho - MP-A5 (K41)
		{
			LoadLayerSource( src, fullName, layerText );
		}
		else
		{
			src.LoadFile( fullName, osPath );
		}
		if( !src.IsLoaded() )
		{
			// didn't get anything at all
			return false;
		}
	}
	if( !src.IsLoaded() )	//puncho - MP-A5 (K21a): the served form could not be read after all
	{
		return false;
	}
	sourceName = fullName;	//puncho - MP-A5 (K41a)
	entityLines.Clear();
	layerEntitiesCRC.Clear();	//puncho - content check (P1-A3b, K38): filled only by a merge through the layers
	relightMerged = -1;		// TRACK J ( WP-J22 )
	relightSkipped = 0;

	version = OLD_MAP_VERSION;
	fileTime = src.GetFileTime();
	entities.DeleteContents( true );

	if( !isGTLF && !src.ReadToken( &token ) )
	{
		return false;
	}

	if( isJSON )
	{
		while( true )
		{
			if( !src.ReadToken( &token ) )
			{
				break;
			}

			if( token == "entities" )
			{
				if( !src.ReadToken( &token ) )
				{
					return false;
				}

				if( token != ":" )
				{
					src.Error( "idMapFile::Parse: : not found, found %s", token.c_str() );
					return false;
				}

				if( !src.ReadToken( &token ) )
				{
					return false;
				}

				if( token != "[" )
				{
					src.Error( "idMapFile::Parse: [ not found, found %s", token.c_str() );
					return false;
				}

				while( true )
				{
					//puncho start - MP-A5 (K41b): a patch keeps each entity's line for the merge log
					int line = 0;
					if( readLayer >= 0 && src.ReadToken( &token ) )
					{
						line = src.GetLineNum();
						src.UnreadToken( &token );
					}
					//puncho end
					mapEnt = idMapEntity::ParseJSON( src );
					if( !mapEnt )
					{
						break;
					}
					entities.Append( mapEnt );
					entityLines.Append( line );	//puncho - MP-A5 (K41b)
				}
			}
		}

		// move world spawn to first place if it was written by Python's JSON serializer
		if( entities.Num() > 0 && ( idStr::Icmp( entities[0]->epairs.GetString( "classname" ), "worldspawn" ) != 0 ) )
		{
			for( int i = 1; i < entities.Num(); i++ )
			{
				if( idStr::Icmp( entities[i]->epairs.GetString( "classname" ), "worldspawn" ) == 0 )
				{
					idMapEntity* tmp = entities[0];
					entities[0] = entities[i];
					entities[i] = tmp;
					break;
				}
			}
		}
	}
	else if( isGTLF )
	{
		gltfFormat = true;

		GLTF_Parser gltf;
		gltf.Load( fullName );
		idMapEntity::GetEntities( gltf.currentAsset, entities, gltf.currentAsset->GetSceneId( gltf_MapSceneName.GetString() ) );
	}
	else
	{
		if( token == "Version" )
		{
			src.ReadTokenOnLine( &token );
			version = token.GetIntValue();
		}
		else
		{
			// Valve 220 format and idMapEntity::Parse will expect {
			src.UnreadToken( &token );
			valve220Format = true;
			version = 220;
		}

		while( 1 )
		{
			//puncho start - MP-A5 (K41b): a patch keeps each entity's line for the merge log
			int line = 0;
			if( readLayer >= 0 && src.ReadToken( &token ) )
			{
				line = src.GetLineNum();
				src.UnreadToken( &token );
			}
			//puncho end
			mapEnt = idMapEntity::Parse( src, ( entities.Num() == 0 ), version );
			if( !mapEnt )
			{
				break;
			}
			entities.Append( mapEnt );
			entityLines.Append( line );	//puncho - MP-A5 (K41b)
		}
	}

	//puncho start - Phase 2C H3: each entity and primitive keeps its place in the file as the editor numbers it
	// (sinkbroom's "// entity N" / "// brush M"), before removeEntities, the func_group move and the terrain fold change
	// the lists
	for( i = 0; i < entities.Num(); i++ )
	{
		entities[i]->fileNumber = i;
		for( j = 0; j < entities[i]->GetNumPrimitives(); j++ )
		{
			entities[i]->GetPrimitive( j )->SetFileNumbers( i, j );
		}
	}
	//puncho end
	fileEntityCount = entities.Num();

	// WP-SL2 (C-13): move func_sharechunk and info_shareplace out of entities[] before SetGeometryCRC(),
	// removeEntities, overrideMaterial, FixDuplicatedNamesInGroupInstances, and the spawn / ordinal loops.
	ExtractAndValidateShareEntities();

	SetGeometryCRC();

	// if the map has a worldspawn
	if( entities.Num() )
	{
		// "removeEntities" "classname" can be set in the worldspawn to remove all entities with the given classname
		const idKeyValue* removeEntities = entities[0]->epairs.MatchPrefix( "removeEntities", NULL );
		while( removeEntities )
		{
			RemoveEntities( removeEntities->GetValue() );
			removeEntities = entities[0]->epairs.MatchPrefix( "removeEntities", removeEntities );
		}

		// "overrideMaterial" "material" can be set in the worldspawn to reset all materials
		idStr material;
		if( entities[0]->epairs.GetString( "overrideMaterial", "", material ) )
		{
			for( i = 0; i < entities.Num(); i++ )
			{
				mapEnt = entities[i];
				for( j = 0; j < mapEnt->GetNumPrimitives(); j++ )
				{
					idMapPrimitive* mapPrimitive = mapEnt->GetPrimitive( j );
					switch( mapPrimitive->GetType() )
					{
						case idMapPrimitive::TYPE_BRUSH:
						{
							idMapBrush* mapBrush = static_cast<idMapBrush*>( mapPrimitive );
							for( k = 0; k < mapBrush->GetNumSides(); k++ )
							{
								mapBrush->GetSide( k )->SetMaterial( material );
							}
							break;
						}
						case idMapPrimitive::TYPE_PATCH:
						{
							static_cast<idMapPatch*>( mapPrimitive )->SetMaterial( material );
							break;
						}
					}
				}
			}
			// WP-SL2 (A-27): overrideMaterial reaches sharechunk brush sides too so expanded copies match all-unique
			for( i = 0; i < shareChunks.Num(); i++ )
			{
				mapEnt = shareChunks[i].entity;
				if( mapEnt == NULL )
				{
					continue;
				}
				for( j = 0; j < mapEnt->GetNumPrimitives(); j++ )
				{
					idMapPrimitive* mapPrimitive = mapEnt->GetPrimitive( j );
					if( mapPrimitive->GetType() == idMapPrimitive::TYPE_BRUSH )
					{
						idMapBrush* mapBrush = static_cast<idMapBrush*>( mapPrimitive );
						for( k = 0; k < mapBrush->GetNumSides(); k++ )
						{
							mapBrush->GetSide( k )->SetMaterial( material );
						}
					}
				}
			}
		}

		// force all entities to have a name key/value pair
		if( entities[0]->epairs.GetBool( "forceEntityNames" ) )
		{
			for( i = 1; i < entities.Num(); i++ )
			{
				mapEnt = entities[i];
				if( !mapEnt->epairs.FindKey( "name" ) )
				{
					mapEnt->epairs.Set( "name", va( "%s%d", mapEnt->epairs.GetString( "classname", "forcedName" ), i ) );
				}
			}
		}

		// move the primitives of any func_group entities to the worldspawn

		// RB: TrenchBroom interop - especially those created by TrenchBroom and
		// they also won't be spawned by the gamecode
		if( entities[0]->epairs.GetBool( "moveFuncGroups" ) || valve220Format )
		{
			for( i = 1; i < entities.Num(); i++ )
			{
				mapEnt = entities[i];
				if( idStr::Icmp( mapEnt->epairs.GetString( "classname" ), "func_group" ) == 0 )
				{
					entities[0]->primitives.Append( mapEnt->primitives );
					mapEnt->primitives.Clear();
				}
			}
		}
	}

	if( valve220Format )
	{
		// it might be possible that the level designer missed to set the name/model keys to be protected
		// so the game code would fail to load the map because entities have then the same name
		FixDuplicatedNamesInGroupInstances();
	}

	// RB: <name>_extra_ents.map allows to add and override existing entities
	if( !ignoreExtraEnts )
	{
		//puncho start - MP-A5 (K41): every layer's patch applies, lowest layer first, so a later layer's keys override
		// and its unmatched entities append. Each patch is parsed with ignoreExtraEnts. An os path keeps the old single
		// file. The game, dmap and the AAS compiler all get the merged map, since all three parse through here.
		fullName = name;
		fullName += "_extra_ents";
		patchLog.Clear();
		patchEntities.Clear();	// P1-m3
		if( osPath )
		{
			idMapFile extrasMap;
			if( extrasMap.Parse( fullName, ignoreRegion, osPath, true ) )
			{
				MergePatch( extrasMap, -1 );
			}
		}
		else
		{
			const int numLayers = idLib::fileSystem->GetNumLayers();
			const int lastLayer = ( patchLayerLimit >= 0 && patchLayerLimit < numLayers ) ? patchLayerLimit : numLayers;
			// patches apply from the layer that serves the map file up: a lower layer's patch was written against a map
			// that a higher layer replaces whole, so it is skipped and logged
			const int mapLayer = ( numLayers > 1 ) ? Max( idLib::fileSystem->GetFileLayer( sourceName ), 0 ) : 0;

			// content check (P1-A3b, K38): each layer's part, taken before the merge: the served map file's entities
			// count for the layer that serves it, and each patch for its own layer. A shadowed copy is never read.
			// Only multiplayer's content check reads them, so only a load that asks pays for the walk
			if( layerEntitiesCRCs )
			{
				const unsigned int mapEntitiesCRC = GetEntitiesCRC();
				layerEntitiesCRC.SetNum( numLayers );
				for( int layer = 0; layer < numLayers; layer++ )
				{
					CRC32_InitChecksum( layerEntitiesCRC[layer] );
					if( layer == mapLayer )
					{
						const unsigned int crc = LittleLong( mapEntitiesCRC );
						CRC32_UpdateChecksum( layerEntitiesCRC[layer], &crc, sizeof( crc ) );
					}
				}
			}

			// TRACK J ( WP-J22 ): with g_relight 1 the relight patch of the layer that serves the map merges first, so every layer's
			// _extra_ents ( hand edits, mods ) wins over it; merge-only, so a light it names that the map lacks is skipped, never
			// appended. A mod that serves the map whole serves no relight patch of base's. It is below a writer's patch limit
			// whenever the serving layer is ( WriteLevelEdits diffs the edits over it ), and it is part of the serving layer's digest
			if( ( patchLayerLimit < 0 || mapLayer <= patchLayerLimit ) && RelightWanted() && RelightPatchExists( name, mapLayer ) )
			{
				idMapFile relightMap;
				relightMap.readLayer = mapLayer;
				// the .map only ( ignoreRegion: no .reg or .json form is looked for )
				if( relightMap.Parse( name + "_relight", true, false, true ) )
				{
					if( layerEntitiesCRCs )
					{
						const unsigned int crc = LittleLong( relightMap.GetEntitiesCRC() );
						CRC32_UpdateChecksum( layerEntitiesCRC[mapLayer], &crc, sizeof( crc ) );
					}
					MergePatch( relightMap, mapLayer, true );
					relightFileTime = relightMap.GetFileTime();
				}
			}
			// TRACK J end

			for( int layer = 0; layer < lastLayer; layer++ )
			{
				if( layer < mapLayer )
				{
					if( LayerHoldsPatch( name, layer ) )
					{
						patchLog.Append( va( "%s %s_extra_ents: skipped; %s serves %s whole above it", idLib::fileSystem->GetLayerName( layer ), name.c_str(), idLib::fileSystem->GetLayerName( mapLayer ), sourceName.c_str() ) );
						idLib::Printf( "map patch: %s\n", patchLog[ patchLog.Num() - 1 ].c_str() );
					}
					continue;
				}
				idMapFile extrasMap;
				extrasMap.readLayer = layer;
				if( extrasMap.Parse( fullName, ignoreRegion, false, true ) )
				{
					if( layerEntitiesCRCs )
					{
						const unsigned int crc = LittleLong( extrasMap.GetEntitiesCRC() );
						CRC32_UpdateChecksum( layerEntitiesCRC[layer], &crc, sizeof( crc ) );
					}
					MergePatch( extrasMap, layer );
				}
			}

			if( layerEntitiesCRCs )
			{
				for( int layer = 0; layer < numLayers; layer++ )
				{
					CRC32_FinishChecksum( layerEntitiesCRC[layer] );
				}
			}
		}
		//puncho end
	}

	//puncho start - Phase 2C 2C-2 (WP2.3, TC7): the fold, for a compiler that asked for it, after every merge, so its brushes come
	// after every authored and func_group primitive (stock primitive numbers never move). Refused or not, the result stays in
	// terrain for the caller to report; a refused fold adds nothing. The overrideMaterial pass above does not touch it (SC2.7)
	if( foldTerrain && numTerrainEntities > 0 )
	{
		terrain = new( TAG_IDLIB ) idMapTerrain;
		terrain->Fold( this, foldSettings );
	}
	//puncho end

	// WP-SL2: expand sharelocked placements into worldspawn brushes for compilers that opted in
	if( expandShare && sharePlaces.Num() > 0 && !HasShareErrors() && entities.Num() > 0 )
	{
		ExpandSharePlaces();
	}

	hasPrimitiveData = true;
	return true;
}

//puncho start - MP-A5 (K41, K41a, K41b)
/*
===============
idMapFile::LoadLayerSource

Loads readLayer's own copy of fileName into src; text holds it for as long as src reads it
===============
*/
bool idMapFile::LoadLayerSource( idLexer& src, const char* fileName, idList<char>& text )
{
	idFile* f = idLib::fileSystem->OpenFileReadFromLayer( fileName, readLayer );
	if( f == NULL )
	{
		return false;
	}
	const int length = f->Length();
	//puncho start - P2b.3.1b: never parse an incomplete byte stream
	if( length < 0 )
	{
		idLib::fileSystem->CloseFile( f );
		idLib::Error( "idMapFile::LoadLayerSource: length failed for %s", fileName );
		return false;
	}
	text.SetNum( length + 1 );
	const int bytesRead = f->Read( text.Ptr(), length );
	if( bytesRead != length )
	{
		idLib::fileSystem->CloseFile( f );
		idLib::Error( "idMapFile::LoadLayerSource: read failed for %s", fileName );
		return false;
	}
	//puncho end - P2b.3.1b
	text[length] = '\0';
	fileTime = f->Timestamp();
	idLib::fileSystem->CloseFile( f );
	return src.LoadMemory( text.Ptr(), length, fileName ) != 0;
}

/*
===============
idMapFile::MergePatch

Applies one layer's patch: a named entity overrides keys on the map entity of that name (an empty value deletes the
key), anything else appends, and a worldspawn patch is skipped. The merge log keeps each appended or skipped entity
with its file:line, since a misspelled name appends a second entity silently. Mechanism only (P1-m3): every patch
entity is recorded with what it did (GetPatchEntities), and policy over the records, such as the use_aas advice of
idGameLocal::SpawnMapEntities, is the caller's.
TRACK J ( WP-J22 ): mergeOnly ( the relight patch ) appends nothing: an entity the map has no entity of its name for is
skipped and warned, and the counts are kept for GetRelightMerged and GetRelightSkipped.
===============
*/
void idMapFile::MergePatch( const idMapFile& patch, int layer, bool mergeOnly )
{
	const char* layerName = ( layer >= 0 ) ? idLib::fileSystem->GetLayerName( layer ) : "os path";
	const int firstLogLine = patchLog.Num();
	// base's own patches (the retail env probes) merge silently unless developer is set; a mod's are logged entity by
	// entity
	const bool developer = idLib::cvarSystem->GetCVarBool( "developer" );
	const bool logEntities = ( layer > 0 || developer );
	int numMerged = 0;
	int numAppended = 0;
	int numSkipped = 0;
	// WP-SL2 (§2.7): a layer patch may never introduce or modify func_sharechunk / info_shareplace
	for( int sc = 0; sc < patch.shareChunks.Num(); sc++ )
	{
		mapPatchEntity_t relightRecord;
		mapPatchEntity_t& record = mergeOnly ? relightRecord : patchEntities.Alloc();
		record.layer = layer;
		record.file = patch.sourceName;
		record.line = 0;
		record.entity = -1;
		record.result = MAP_PATCH_SKIPPED;
		numSkipped++;
		patchLog.Append( va( "%s %s: skipped a patch of a func_sharechunk ('%s'): sharelocked chunks are geometry",
							 layerName, patch.sourceName.c_str(), patch.shareChunks[sc].name.c_str() ) );
	}
	for( int sp = 0; sp < patch.sharePlaces.Num(); sp++ )
	{
		mapPatchEntity_t relightRecord;
		mapPatchEntity_t& record = mergeOnly ? relightRecord : patchEntities.Alloc();
		record.layer = layer;
		record.file = patch.sourceName;
		record.line = 0;
		record.entity = -1;
		record.result = MAP_PATCH_SKIPPED;
		numSkipped++;
		const char* cname = ( sp < patch.sharePlaceRawChunkNames.Num() ) ? patch.sharePlaceRawChunkNames[sp].c_str() : "";
		patchLog.Append( va( "%s %s: skipped a patch of an info_shareplace (chunk '%s'): sharelocked placements are geometry",
							 layerName, patch.sourceName.c_str(), cname ) );
	}
	for( int i = 0; i < patch.entities.Num(); i++ )
	{
		const idMapEntity* extraEnt = patch.entities[i];
		const int line = ( i < patch.entityLines.Num() ) ? patch.entityLines[i] : 0;
		const char* classname = extraEnt->epairs.GetString( "classname", "no classname" );
		idMapEntity* mapEnt = NULL;
		// TRACK J ( WP-J22 ): a relight patch's entities are not merge records ( dmap's acoustic test and the use_aas advice read
		// those as the patches' ); its counts are GetRelightMerged and GetRelightSkipped
		mapPatchEntity_t relightRecord;
		mapPatchEntity_t& record = mergeOnly ? relightRecord : patchEntities.Alloc();	// P1-m3
		// TRACK J end
		record.layer = layer;
		record.file = patch.sourceName;
		record.line = line;

		const idKeyValue* kv = extraEnt->epairs.FindKey( "name" );
		if( idStr::Icmp( classname, "func_sharechunk" ) == 0 || idStr::Icmp( classname, "info_shareplace" ) == 0 )
		{
			numSkipped++;
			record.entity = -1;
			record.result = MAP_PATCH_SKIPPED;
			patchLog.Append( va( "%s %s:%d: skipped a patch of %s (%s): sharelocked entities are geometry", layerName, patch.sourceName.c_str(), line,
								 classname, kv ? kv->GetValue().c_str() : classname ) );
			continue;
		}
		//puncho start - Phase 2C 2C-2 (WP2.4, TC5): a patch may neither create nor address a func_terrain, nor set a terrain_*
		// key: the geometry CRC was taken before the merge, without it
		if( idStr::Icmp( classname, idMapTerrain::CLASSNAME ) == 0 ||
				( kv && kv->GetValue().Length() && idMapTerrain::IsTerrainEntity( FindEntity( kv->GetValue().c_str() ) ) ) )
		{
			numSkipped++;
			record.entity = -1;
			record.result = MAP_PATCH_SKIPPED;
			patchLog.Append( va( "%s %s:%d: skipped a patch of a func_terrain (%s): terrain rows are geometry", layerName, patch.sourceName.c_str(), line,
								 kv ? kv->GetValue().c_str() : classname ) );
			continue;
		}
		//puncho end
		if( kv && kv->GetValue().Length() )
		{
			mapEnt = FindEntity( kv->GetValue().c_str() );
			if( mapEnt )
			{
				// allow override old settings
				for( int j = 0; j < extraEnt->epairs.GetNumKeyVals(); j++ )
				{
					const idKeyValue* kv2 = extraEnt->epairs.GetKeyVal( j );
					const char* key = kv2->GetKey();
					const char* val = kv2->GetValue();

					//puncho start - Phase 2C 2C-2 (WP2.4)
					if( idStr::Icmpn( key, "terrain_", 8 ) == 0 )
					{
						patchLog.Append( va( "%s %s:%d: skipped key '%s' of '%s': terrain_* keys are not patched", layerName, patch.sourceName.c_str(), line, key, kv->GetValue().c_str() ) );
						continue;
					}
					//puncho end

					if( idStr::Icmp( key, "name" ) != 0 )
					{
						// DG: if val is "", delete key from the entity
						//     => same behavior as EntityChangeSpawnArgs()
						if( val[0] == '\0' )
						{
							mapEnt->epairs.Delete( key );
						}
						else
						{
							mapEnt->epairs.Set( key, val );
						}
					}
				}
				numMerged++;
				record.entity = entities.FindIndex( mapEnt );
				record.result = MAP_PATCH_MERGED;
			}
		}

		// TRACK J ( WP-J22 ): the relight patch only changes keys of the map's own entities; a name the map lacks ( misspelled,
		// or a light deleted from the map ) is skipped and warned, every time, whatever the layer
		if( mapEnt == NULL && mergeOnly )
		{
			numSkipped++;
			record.entity = -1;
			record.result = MAP_PATCH_SKIPPED;
			patchLog.Append( va( "%s %s:%d: skipped '%s' (%s): %s has no entity of that name, and a relight patch appends nothing", layerName, patch.sourceName.c_str(), line,
								 ( kv != NULL ) ? kv->GetValue().c_str() : "", classname, name.c_str() ) );
			idLib::Warning( "relight: %s", patchLog[ patchLog.Num() - 1 ].c_str() );
			continue;
		}
		// TRACK J end

		if( mapEnt == NULL )
		{
			// entity wasn't found so add new one
			if( idStr::Icmp( classname, "worldspawn" ) != 0 )
			{
				mapEnt = new( TAG_SYSTEM ) idMapEntity();
				entities.Append( mapEnt );

				// don't grab brushes or polys
				mapEnt->epairs.Copy( extraEnt->epairs );
				//puncho start - Phase 2C 2C-2 (WP2.4)
				for( const idKeyValue* tk = mapEnt->epairs.MatchPrefix( "terrain_" ); tk != NULL; tk = mapEnt->epairs.MatchPrefix( "terrain_" ) )
				{
					const idStr key = tk->GetKey();
					patchLog.Append( va( "%s %s:%d: skipped key '%s' of an appended %s: terrain_* keys are not patched", layerName, patch.sourceName.c_str(), line, key.c_str(), classname ) );
					mapEnt->epairs.Delete( key );
				}
				//puncho end
				numAppended++;
				record.entity = entities.Num() - 1;
				record.result = MAP_PATCH_APPENDED;
				if( logEntities && kv && kv->GetValue().Length() )
				{
					patchLog.Append( va( "%s %s:%d: appended '%s' (%s): %s has no entity of that name", layerName, patch.sourceName.c_str(), line, kv->GetValue().c_str(), classname, name.c_str() ) );
				}
				else if( logEntities )
				{
					patchLog.Append( va( "%s %s:%d: appended an unnamed %s", layerName, patch.sourceName.c_str(), line, classname ) );
				}
			}
			else
			{
				numSkipped++;
				record.entity = -1;
				record.result = MAP_PATCH_SKIPPED;
				if( logEntities )
				{
					patchLog.Append( va( "%s %s:%d: skipped a worldspawn patch; a patch cannot address worldspawn", layerName, patch.sourceName.c_str(), line ) );
				}
			}
		}
	}

	// TRACK J ( WP-J22 ): a relight merge always prints its counts ( gate 1 reads them ), and its skips were warned above
	if( mergeOnly )
	{
		relightMerged = numMerged;
		relightSkipped = numSkipped;
		idLib::Printf( "relight patch %s from %s: %d merged, %d skipped\n", patch.sourceName.c_str(), layerName, numMerged, numSkipped );
		return;
	}
	// TRACK J end
	if( idLib::fileSystem->GetNumLayers() > 1 || developer )
	{
		idLib::Printf( "map patch %s from %s: %d merged, %d appended, %d skipped\n", patch.sourceName.c_str(), layerName, numMerged, numAppended, numSkipped );
	}
	for( int i = firstLogLine; i < patchLog.Num(); i++ )
	{
		idLib::Printf( "  %s\n", patchLog[i].c_str() );
	}
}

/*
===============
LayerHoldsPatch
===============
*/
static bool LayerHoldsPatch( const char* mapName, int layer )
{
	idFile* f = idLib::fileSystem->OpenFileReadFromLayer( va( "%s_extra_ents.map", mapName ), layer );
	if( f == NULL )
	{
		f = idLib::fileSystem->OpenFileReadFromLayer( va( "%s_extra_ents.json", mapName ), layer );
	}
	if( f == NULL )
	{
		return false;
	}
	idLib::fileSystem->CloseFile( f );
	return true;
}

// ---- TRACK J ( WP-J22 ) ----
/*
===============
idMapFile::RelightWanted

relightMode, else g_relight: a game cvar, absent in rbdmap, which then never merges a relight patch
===============
*/
bool idMapFile::RelightWanted() const
{
#if defined( DMAP )
	return false;
#else
	return ( relightMode >= 0 ) ? ( relightMode != 0 ) : idLib::cvarSystem->GetCVarBool( "g_relight" );
#endif
}

/*
===============
idMapFile::RelightPatchExists
===============
*/
bool idMapFile::RelightPatchExists( const char* mapName, int mapLayer )
{
	idFile* f = idLib::fileSystem->OpenFileReadFromLayer( va( "%s_relight.map", mapName ), Max( mapLayer, 0 ) );
	if( f == NULL )
	{
		return false;
	}
	idLib::fileSystem->CloseFile( f );
	return true;
}
// ---- END TRACK J ----

/*
===============
idMapFile::RefuseWholeMapWrite
===============
*/
bool idMapFile::RefuseWholeMapWrite( const char* mapName, int exceptLayer )
{
	idStr patchName = mapName;
	patchName.StripFileExtension();
	patchName.StripFileExtension();
	idStr layers;
	for( int layer = 0; layer < idLib::fileSystem->GetNumLayers(); layer++ )
	{
		if( layer != exceptLayer && LayerHoldsPatch( patchName, layer ) )
		{
			layers += layers.IsEmpty() ? "" : ", ";
			layers += idLib::fileSystem->GetLayerName( layer );
		}
	}
	if( layers.IsEmpty() )
	{
		return false;
	}
	idLib::common->Warning( "%s is not written whole: it would bake in the map patches (%s_extra_ents) that %s hold, which then apply twice", patchName.c_str(), patchName.c_str(), layers.c_str() );
	return true;
}
//puncho end

/*
============
idMapFile::Write
============
*/
bool idMapFile::Write( const char* fileName, const char* ext, bool fromBasePath )
{
	int i;
	idStr qpath;
	idFile* fp;

	// TRACK J ( WP-J22 ): a map parsed with its relight patch is never written whole: the converted lights would stay in it at
	// g_relight 0 ( the level editors' save diffs them into _extra_ents.map instead, WriteLevelEdits )
	if( relightMerged >= 0 )
	{
		idLib::common->Warning( "%s is not written whole: it holds the lights of its relight patch ( %s_relight.map ); set g_relight 0 and load it again to write it", fileName, name.c_str() );
		return false;
	}
	// TRACK J end

	qpath = fileName;
	qpath.SetFileExtension( ext );

	idLib::common->Printf( "writing %s...\n", qpath.c_str() );

	if( fromBasePath )
	{
		fp = idLib::fileSystem->OpenFileWrite( qpath, "fs_basepath" );
	}
	else
	{
		fp = idLib::fileSystem->OpenExplicitFileWrite( qpath );
	}

	if( !fp )
	{
		idLib::common->Warning( "Couldn't open %s\n", qpath.c_str() );
		return false;
	}

	if( valve220Format )
	{
		fp->WriteFloatString( "// Game: Doom 3 BFG\n// Format: Doom3 (Valve)\n" );
	}
	else
	{
		fp->WriteFloatString( "Version %d\n", CURRENT_MAP_VERSION );
	}

	idList<idMapPrimitive*> heldShare;
	idList<idMapPrimitive*> held;	//puncho - Phase 2C 2C-2 (E8)
	HoldSharePrimitives( heldShare );
	HoldTerrainPrimitives( held );

	const bool writingOwnFile = ( !name.IsEmpty() && idStr::Icmp( qpath.c_str(), name.c_str() ) == 0 );

	if( shareChunks.Num() == 0 && sharePlaces.Num() == 0 )
	{
		for( i = 0; i < entities.Num(); i++ )
		{
			entities[i]->Write( fp, i, valve220Format );
			if( writingOwnFile )
			{
				entities[i]->fileNumber = i;
			}
		}
		if( writingOwnFile )
		{
			fileEntityCount = entities.Num();
		}
	}
	else
	{
		// WP-SL2 (A-28, C-10): write entities, shareChunks and sharePlaces in ascending fileNumber order
		struct writeOrderItem_t
		{
			int sortKey;
			int kind; // 0 = entity, 1 = shareChunk, 2 = sharePlace
			int index;
		};
		idList<writeOrderItem_t> order;
		order.Resize( entities.Num() + shareChunks.Num() + sharePlaces.Num() );
		const int tailBase = INT_MAX / 2;
		for( i = 0; i < entities.Num(); i++ )
		{
			writeOrderItem_t item;
			item.sortKey = ( entities[i]->fileNumber >= 0 ) ? entities[i]->fileNumber : ( tailBase + i );
			item.kind = 0;
			item.index = i;
			order.Append( item );
		}
		for( i = 0; i < shareChunks.Num(); i++ )
		{
			writeOrderItem_t item;
			item.sortKey = ( shareChunks[i].fileNumber >= 0 ) ? shareChunks[i].fileNumber : ( tailBase + entities.Num() + i );
			item.kind = 1;
			item.index = i;
			order.Append( item );
		}
		for( i = 0; i < sharePlaces.Num(); i++ )
		{
			writeOrderItem_t item;
			item.sortKey = ( sharePlaces[i].fileNumber >= 0 ) ? sharePlaces[i].fileNumber : ( tailBase + entities.Num() + shareChunks.Num() + i );
			item.kind = 2;
			item.index = i;
			order.Append( item );
		}
		std::stable_sort( order.Ptr(), order.Ptr() + order.Num(), []( const writeOrderItem_t& a, const writeOrderItem_t& b )
		{
			return a.sortKey < b.sortKey;
		} );

		auto findExtraEpairs = [&]( int placeIdx ) -> const idDict*
		{
			int lo = 0;
			int hi = sharePlaceExtraEpairs.Num();
			while( lo < hi )
			{
				const int mid = lo + ( hi - lo ) / 2;
				if( sharePlaceExtraEpairs[mid].placeIndex < placeIdx )
				{
					lo = mid + 1;
				}
				else
				{
					hi = mid;
				}
			}
			if( lo < sharePlaceExtraEpairs.Num() && sharePlaceExtraEpairs[lo].placeIndex == placeIdx )
			{
				return &sharePlaceExtraEpairs[lo].epairs;
			}
			return NULL;
		};

		for( int outIdx = 0; outIdx < order.Num(); outIdx++ )
		{
			const writeOrderItem_t& item = order[outIdx];
			if( item.kind == 0 )
			{
				entities[item.index]->Write( fp, outIdx, valve220Format );
				if( writingOwnFile )
				{
					entities[item.index]->fileNumber = outIdx;
				}
			}
			else if( item.kind == 1 )
			{
				idMapEntity* chunkEnt = shareChunks[item.index].entity;
				if( chunkEnt != NULL )
				{
					if( valve220Format )
					{
						// WP-SL2 (Fable m6a): write chunk brushes with WriteValve220Precise so kept double points survive Write()
						fp->WriteFloatString( "// entity %d\n{\n", outIdx );
						for( int kv = 0; kv < chunkEnt->epairs.GetNumKeyVals(); kv++ )
						{
							fp->WriteFloatString( "\"%s\" \"%s\"\n",
												  chunkEnt->epairs.GetKeyVal( kv )->GetKey().c_str(),
												  chunkEnt->epairs.GetKeyVal( kv )->GetValue().c_str() );
						}
						for( int p = 0; p < chunkEnt->GetNumPrimitives(); p++ )
						{
							idMapPrimitive* mp = chunkEnt->GetPrimitive( p );
							if( mp->GetType() == idMapPrimitive::TYPE_BRUSH )
							{
								static_cast<idMapBrush*>( mp )->WriteValve220Precise( fp, p );
							}
						}
						fp->WriteFloatString( "}\n" );
					}
					else
					{
						chunkEnt->Write( fp, outIdx, valve220Format );
					}
					if( writingOwnFile )
					{
						chunkEnt->fileNumber = outIdx;
					}
				}
				if( writingOwnFile )
				{
					shareChunks[item.index].fileNumber = outIdx;
				}
			}
			else
			{
				const idMapSharePlace& rec = sharePlaces[item.index];
				idMapEntity placeEnt;
				const idDict* extras = findExtraEpairs( item.index );
				if( extras != NULL )
				{
					placeEnt.epairs.Copy( *extras );
				}
				placeEnt.epairs.Set( "classname", "info_shareplace" );
				const char* cname = ( rec.chunkIndex >= 0 && rec.chunkIndex < shareChunks.Num() )
									? shareChunks[rec.chunkIndex].name.c_str()
									: ( ( item.index < sharePlaceRawChunkNames.Num() ) ? sharePlaceRawChunkNames[item.index].c_str() : "" );
				if( cname[0] != '\0' )
				{
					placeEnt.epairs.Set( "chunk", cname );
				}
				// WP-SL2 (Fable m6b): for flagged invalid records, preserve raw unparsed origin/rotation if saved in extras
				if( ( rec.flags & 1u ) == 0u || placeEnt.epairs.FindKey( "origin" ) == NULL )
				{
					idStr orgStr;
					orgStr.Format( "%.17g %.17g %.17g", rec.origin[0], rec.origin[1], rec.origin[2] );
					placeEnt.epairs.Set( "origin", orgStr.c_str() );
				}
				if( ( rec.flags & 1u ) == 0u || placeEnt.epairs.FindKey( "rotation" ) == NULL )
				{
					const bool isIdentity = ( rec.rotation[0] == 1.0 && rec.rotation[1] == 0.0 && rec.rotation[2] == 0.0
											  && rec.rotation[3] == 0.0 && rec.rotation[4] == 1.0 && rec.rotation[5] == 0.0
											  && rec.rotation[6] == 0.0 && rec.rotation[7] == 0.0 && rec.rotation[8] == 1.0 );
					if( !isIdentity )
					{
						idStr rotStr;
						rotStr.Format( "%.17g %.17g %.17g %.17g %.17g %.17g %.17g %.17g %.17g",
									   rec.rotation[0], rec.rotation[1], rec.rotation[2],
									   rec.rotation[3], rec.rotation[4], rec.rotation[5],
									   rec.rotation[6], rec.rotation[7], rec.rotation[8] );
						placeEnt.epairs.Set( "rotation", rotStr.c_str() );
					}
				}
				placeEnt.Write( fp, outIdx, valve220Format );
				if( writingOwnFile )
				{
					sharePlaces[item.index].fileNumber = outIdx;
				}
			}
		}
		if( writingOwnFile )
		{
			fileEntityCount = order.Num();
		}
	}

	RestoreTerrainPrimitives( held );
	RestoreSharePrimitives( heldShare );

	idLib::fileSystem->CloseFile( fp );

	return true;
}

// RB begin
bool idMapFile::WriteJSON( const char* fileName, const char* ext, bool fromBasePath )
{
	int i;
	idStr qpath;
	idFile* fp;

	// TRACK J ( WP-J22 ): as Write
	if( relightMerged >= 0 )
	{
		idLib::common->Warning( "%s is not written whole: it holds the lights of its relight patch ( %s_relight.map ); set g_relight 0 and load it again to write it", fileName, name.c_str() );
		return false;
	}
	// TRACK J end

	qpath = fileName;
	qpath.SetFileExtension( ext );

	idLib::common->Printf( "writing %s...\n", qpath.c_str() );

	if( fromBasePath )
	{
		fp = idLib::fileSystem->OpenFileWrite( qpath, "fs_basepath" );
	}
	else
	{
		fp = idLib::fileSystem->OpenExplicitFileWrite( qpath );
	}

	if( !fp )
	{
		idLib::common->Warning( "Couldn't open %s\n", qpath.c_str() );
		return false;
	}

	fp->Printf( "{\n" );
	fp->WriteFloatString( "\t\"version\": \"%d\",\n", CURRENT_MAP_VERSION );
	fp->Printf( "\t\"entities\": \n\t[\n" );

	idList<idMapPrimitive*> heldShare;
	idList<idMapPrimitive*> held;	//puncho - Phase 2C 2C-2 (E8)
	HoldSharePrimitives( heldShare );
	HoldTerrainPrimitives( held );

	if( shareChunks.Num() == 0 && sharePlaces.Num() == 0 )
	{
		for( i = 0; i < entities.Num(); i++ )
		{
			entities[i]->WriteJSON( fp, i, entities.Num() );
		}
	}
	else
	{
		struct writeOrderItem_t
		{
			int sortKey;
			int kind;
			int index;
		};
		idList<writeOrderItem_t> order;
		order.Resize( entities.Num() + shareChunks.Num() + sharePlaces.Num() );
		const int tailBase = INT_MAX / 2;
		for( i = 0; i < entities.Num(); i++ )
		{
			writeOrderItem_t item;
			item.sortKey = ( entities[i]->fileNumber >= 0 ) ? entities[i]->fileNumber : ( tailBase + i );
			item.kind = 0;
			item.index = i;
			order.Append( item );
		}
		for( i = 0; i < shareChunks.Num(); i++ )
		{
			if( shareChunks[i].entity == NULL )
			{
				continue;
			}
			writeOrderItem_t item;
			item.sortKey = ( shareChunks[i].fileNumber >= 0 ) ? shareChunks[i].fileNumber : ( tailBase + entities.Num() + i );
			item.kind = 1;
			item.index = i;
			order.Append( item );
		}
		for( i = 0; i < sharePlaces.Num(); i++ )
		{
			writeOrderItem_t item;
			item.sortKey = ( sharePlaces[i].fileNumber >= 0 ) ? sharePlaces[i].fileNumber : ( tailBase + entities.Num() + shareChunks.Num() + i );
			item.kind = 2;
			item.index = i;
			order.Append( item );
		}
		std::stable_sort( order.Ptr(), order.Ptr() + order.Num(), []( const writeOrderItem_t& a, const writeOrderItem_t& b )
		{
			return a.sortKey < b.sortKey;
		} );

		for( int outIdx = 0; outIdx < order.Num(); outIdx++ )
		{
			const writeOrderItem_t& item = order[outIdx];
			if( item.kind == 0 )
			{
				entities[item.index]->WriteJSON( fp, outIdx, order.Num() );
			}
			else if( item.kind == 1 )
			{
				shareChunks[item.index].entity->WriteJSON( fp, outIdx, order.Num() );
			}
			else
			{
				const idMapSharePlace& rec = sharePlaces[item.index];
				idMapEntity placeEnt;
				{
					int lo = 0;
					int hi = sharePlaceExtraEpairs.Num();
					while( lo < hi )
					{
						const int mid = lo + ( hi - lo ) / 2;
						if( sharePlaceExtraEpairs[mid].placeIndex < item.index ) { lo = mid + 1; }
						else { hi = mid; }
					}
					if( lo < sharePlaceExtraEpairs.Num() && sharePlaceExtraEpairs[lo].placeIndex == item.index )
					{
						placeEnt.epairs.Copy( sharePlaceExtraEpairs[lo].epairs );
					}
				}
				placeEnt.epairs.Set( "classname", "info_shareplace" );
				const char* cname = ( rec.chunkIndex >= 0 && rec.chunkIndex < shareChunks.Num() )
									? shareChunks[rec.chunkIndex].name.c_str()
									: ( ( item.index < sharePlaceRawChunkNames.Num() ) ? sharePlaceRawChunkNames[item.index].c_str() : "" );
				if( cname[0] != '\0' )
				{
					placeEnt.epairs.Set( "chunk", cname );
				}
				if( ( rec.flags & 1u ) == 0u || placeEnt.epairs.FindKey( "origin" ) == NULL )
				{
					idStr orgStr;
					orgStr.Format( "%.17g %.17g %.17g", rec.origin[0], rec.origin[1], rec.origin[2] );
					placeEnt.epairs.Set( "origin", orgStr.c_str() );
				}
				if( ( rec.flags & 1u ) == 0u || placeEnt.epairs.FindKey( "rotation" ) == NULL )
				{
					const bool isIdentity = ( rec.rotation[0] == 1.0 && rec.rotation[1] == 0.0 && rec.rotation[2] == 0.0
											  && rec.rotation[3] == 0.0 && rec.rotation[4] == 1.0 && rec.rotation[5] == 0.0
											  && rec.rotation[6] == 0.0 && rec.rotation[7] == 0.0 && rec.rotation[8] == 1.0 );
					if( !isIdentity )
					{
						idStr rotStr;
						rotStr.Format( "%.17g %.17g %.17g %.17g %.17g %.17g %.17g %.17g %.17g",
									   rec.rotation[0], rec.rotation[1], rec.rotation[2],
									   rec.rotation[3], rec.rotation[4], rec.rotation[5],
									   rec.rotation[6], rec.rotation[7], rec.rotation[8] );
						placeEnt.epairs.Set( "rotation", rotStr.c_str() );
					}
				}
				placeEnt.WriteJSON( fp, outIdx, order.Num() );
			}
		}
	}

	RestoreTerrainPrimitives( held );
	RestoreSharePrimitives( heldShare );

	fp->Printf( "\t]\n" );
	fp->Printf( "}\n" );

	idLib::fileSystem->CloseFile( fp );

	return true;
}

bool idMapFile::WriteDiff( const idMapFile* otherMap, const char* fileName, const char* ext, bool fromBasePath )
{
	int i;
	idStr qpath;
	idFile* fp;

	qpath = fileName;
	qpath.SetFileExtension( ext );

	idLib::common->Printf( "writing %s...\n", qpath.c_str() );

	if( fromBasePath )
	{
		fp = idLib::fileSystem->OpenFileWrite( qpath, "fs_basepath" );
	}
	else
	{
		fp = idLib::fileSystem->OpenExplicitFileWrite( qpath );
	}

	if( !fp )
	{
		idLib::common->Warning( "Couldn't open %s\n", qpath.c_str() );
		return false;
	}

	if( valve220Format )
	{
		fp->WriteFloatString( "// Game: Doom 3 BFG\n// Format: Doom3 (Valve)\n" );
	}
	else
	{
		fp->WriteFloatString( "Version %d\n", CURRENT_MAP_VERSION );
	}

	static const char* DELETE_VAL = "";

	//puncho start - MP-A5 (K41a): with layers, the edited map holds every unnamed entity of this one, which a patch can
	// neither address nor append again without a second copy at every load. They are matched by their key/values, each
	// once, so a removed entity cannot pair one of them with another. With one layer every unnamed entity is written.
	idList<unsigned int> unnamedChecksums;
	if( idLib::fileSystem->GetNumLayers() > 1 || relightMerged >= 0 )	// TRACK J ( WP-J22 ): a relight base is a patch's base too
	{
		for( i = 1; i < entities.Num(); i++ )
		{
			if( entities[i]->epairs.GetString( "name" )[0] == '\0' )
			{
				unnamedChecksums.Append( entities[i]->epairs.Checksum() );
			}
		}
	}
	//puncho end

	for( i = 1; i < otherMap->entities.Num(); i++ )
	{
		idMapEntity* otherEnt = otherMap->entities[i];
		// WP-SL2 (C-10): never write func_sharechunk or info_shareplace into _extra_ents.map
		const char* otherClass = otherEnt->epairs.GetString( "classname" );
		if( idStr::Icmp( otherClass, "func_sharechunk" ) == 0 || idStr::Icmp( otherClass, "info_shareplace" ) == 0 )
		{
			continue;
		}

		idDict epairs;

		// TODO build epairs diff and only write different entities
		const idKeyValue* kv = otherEnt->epairs.FindKey( "name" );
		if( kv && kv->GetValue().Length() )
		{
			idMapEntity* origEnt = FindEntity( kv->GetValue().c_str() );
			if( origEnt )
			{
				// delete all entries that have been deleted
				for( int d = 0; d < origEnt->epairs.GetNumKeyVals(); d++ )
				{
					const idKeyValue* kv = origEnt->epairs.GetKeyVal( d );
					const char* key = kv->GetKey();

					if( !otherEnt->epairs.FindKey( key ) )
					{
						epairs.Set( key, DELETE_VAL );
					}
				}

				// update new entries
#if 1
				// more compact
				bool haveEpairsChanged = epairs.GetNumKeyVals() > 0;

				// scan for changes
				for( int d = 0; d < otherEnt->epairs.GetNumKeyVals(); d++ )
				{
					const idKeyValue* kv = otherEnt->epairs.GetKeyVal( d );
					const char* key = kv->GetKey();
					const char* val = kv->GetValue();

					const idKeyValue* kv2 = origEnt->epairs.FindKey( key );
					if( kv2 )
					{
						const char* val2 = kv2->GetValue();

						if( idStr::Cmp( val, val2 ) != 0 )
						{
							haveEpairsChanged = true;
							break;
						}
					}
					else
					{
						haveEpairsChanged = true;
						break;
					}
				}

				// apply changes
				if( haveEpairsChanged )
				{
					for( int d = 0; d < otherEnt->epairs.GetNumKeyVals(); d++ )
					{
						const idKeyValue* kv = otherEnt->epairs.GetKeyVal( d );
						const char* key = kv->GetKey();
						const char* val = kv->GetValue();

						if( idStr::Icmp( key, "name" ) == 0 )
						{
							epairs.Set( key, val );
						}
						else
						{
							const idKeyValue* kv2 = origEnt->epairs.FindKey( key );
							if( kv2 )
							{
								const char* val2 = kv2->GetValue();

								if( idStr::Cmp( val, val2 ) != 0 )
								{
									epairs.Set( key, val );
								}
							}
							else
							{
								// new key
								epairs.Set( key, val );
							}
						}
					}
				}
#else
				// better if you want to read the values in TrenchBroom
				if( origEnt->epairs.GetNumKeyVals() != otherEnt->epairs.GetNumKeyVals() )
				{
					epairs.Copy( otherEnt->epairs );
				}
#endif
			}
			else
			{
				// it is a new entity
				epairs.Copy( otherEnt->epairs );
			}
		}
		//puncho - MP-A5 (K41a): an unnamed entity this map already holds
		else if( unnamedChecksums.Remove( otherEnt->epairs.Checksum() ) )
		{
			continue;
		}
		else
		{
			// it is a new entity
			epairs.Copy( otherEnt->epairs );
		}

		if( epairs.GetNumKeyVals() )
		{
			fp->WriteFloatString( "// entity %d\n{\n", i );

			for( int j = 0; j < epairs.GetNumKeyVals(); j++ )
			{
				fp->WriteFloatString( "\"%s\" \"%s\"\n", epairs.GetKeyVal( j )->GetKey().c_str(), epairs.GetKeyVal( j )->GetValue().c_str() );
			}

			fp->WriteFloatString( "}\n" );
		}
	}

	idLib::fileSystem->CloseFile( fp );

	return true;
}
// RB end

//puncho start - MP-A5 (K41a)
/*
===============
idMapFile::WriteLevelEdits

The level map is the map file merged with every layer's patch, so writing it whole would bake the patches into the
write target, and they would apply again at the next load. With one layer the map is written whole, and a glTF map,
which cannot be written, gets the edits as a patch diffed against the map file alone: the editors (TrenchBroom) read
the .map, and a removal (popLight) has no patch form. With layers, while a patch is in play the edits go into the write
target's own <map>_extra_ents.map as a diff against the map merged with the patches of the layers below the write
target, which carries that patch's earlier edits over: for a map served below the write target (a base or mod map
under fs_game), a glTF map, and the write target's own map while a patch at or below it applies. A patch above the
write target (a mod over base with fs_game empty) applies after it, so its keys cannot be told apart from the edits:
refused. With no patch the map is written whole; a new map name is too, refused while that name has a patch.
===============
*/
bool idMapFile::WriteLevelEdits( const char* fileName )
{
	idStr target = fileName;
	target.StripFileExtension();
	target.StripFileExtension();
	// TRACK J ( WP-J22 ): whether this map was parsed with its relight patch, whatever g_relight says now ( Neon's design read B2 )
	const bool relit = ( relightMerged >= 0 );
	// TRACK J end
	if( idLib::fileSystem->GetNumLayers() == 1 )
	{
		// TRACK J ( WP-J22 ): a map parsed with its relight patch is not written whole ( Write refuses it ), a glTF map's neither:
		// the edits, with the _extra_ents.map they were merged with, go into _extra_ents.map as a diff over the map and its relight
		// patch ( Parse with the patch limit 0 and the relight forced on merges the relight patch and no _extra_ents )
		if( relit && target.Icmp( name ) == 0 )
		{
			idMapFile below;
			below.SetRelightMode( 1 );
			if( !below.Parse( name, false, false, false, 0 ) )
			{
				idLib::common->Warning( "%s: couldn't parse %s to diff the edits against", fileName, sourceName.c_str() );
				return false;
			}
			return below.WriteDiff( this, va( "%s_extra_ents", name.c_str() ), ".map" );
		}
		// TRACK J end
		if( gltfFormat )
		{
			idMapFile origFile;
			if( !origFile.Parse( name, true, false, true ) )
			{
				return false;
			}
			return origFile.WriteDiff( this, va( "%s_extra_ents", name.c_str() ), ".map" );
		}
		return Write( target, ".map" );
	}
	if( target.Icmp( name ) != 0 )
	{
		if( RefuseWholeMapWrite( target ) )
		{
			return false;
		}
		return Write( target, ".map" );
	}

	idLib::fileSystem->ClearLayerSets();	//puncho - P1-M2: the serving layer as it is now, not as first listed
	const int numLayers = idLib::fileSystem->GetNumLayers();
	const int writeLayer = idLib::fileSystem->GetWriteLayer();
	const int mapLayer = idLib::fileSystem->GetFileLayer( sourceName );
	if( mapLayer > writeLayer )
	{
		idLib::common->Warning( "%s is served by %s, above the write target %s: set fs_game to keep the edits as a patch", sourceName.c_str(), idLib::fileSystem->GetLayerName( mapLayer ), idLib::fileSystem->GetLayerName( writeLayer ) );
		return false;
	}
	for( int layer = writeLayer + 1; layer < numLayers; layer++ )
	{
		if( LayerHoldsPatch( name, layer ) )
		{
			idLib::common->Warning( "%s: %s, above the write target %s, patches it too: set fs_game to keep the edits as a patch", name.c_str(), idLib::fileSystem->GetLayerName( layer ), idLib::fileSystem->GetLayerName( writeLayer ) );
			return false;
		}
	}

	bool patched = gltfFormat || mapLayer < writeLayer;
	for( int layer = Max( mapLayer, 0 ); layer <= writeLayer && !patched; layer++ )
	{
		patched = LayerHoldsPatch( name, layer );
	}
	// TRACK J ( WP-J22 ): a map parsed with its relight patch keeps it in the base below ( the same relight state as this map's,
	// whatever g_relight says now ), so the edits go into _extra_ents.map as a diff over the converted lights
	patched = patched || relit;
	// TRACK J end
	if( !patched )
	{
		return Write( target, ".map" );
	}

	idMapFile below;
	below.SetRelightMode( relit ? 1 : 0 );	// TRACK J ( WP-J22 )
	if( !below.Parse( name, false, false, false, writeLayer ) )
	{
		idLib::common->Warning( "%s: couldn't parse %s to diff the edits against", fileName, sourceName.c_str() );
		return false;
	}
	return below.WriteDiff( this, va( "%s_extra_ents", name.c_str() ), ".map" );
}
//puncho end

/*
===============
idMapFile::SetGeometryCRC
===============
*/
void idMapFile::SetGeometryCRC()
{
	int i;

	geometryCRC = 0;
	numTerrainEntities = 0;	//puncho - Phase 2C 2C-2
	for( i = 0; i < entities.Num(); i++ )
	{
		geometryCRC ^= entities[i]->GetGeometryCRC();
		//puncho - Phase 2C 2C-2
		if( idMapTerrain::IsTerrainEntity( entities[i] ) )
		{
			numTerrainEntities++;
		}
	}

	// WP-SL2: hash sharechunk brushes identically to entity brushes
	for( i = 0; i < shareChunks.Num(); i++ )
	{
		geometryCRC ^= shareChunks[i].geometryCRC;
	}

	// WP-SL2 (§2.6, C-9, Fable m5): order-sensitive CRC32 over share recipe version, chunk (name, geometryCRC) pairs,
	// and all placement records. Maps with zero shareChunks and zero sharePlaces keep their exact bit-identical geometryCRC.
	if( shareChunks.Num() > 0 || sharePlaces.Num() > 0 )
	{
		unsigned int shareCrc;
		CRC32_InitChecksum( shareCrc );
		const int ver = LittleLong( MAP_SHARE_VERSION );
		CRC32_UpdateChecksum( shareCrc, &ver, sizeof( ver ) );
		const int numChunks = LittleLong( shareChunks.Num() );
		CRC32_UpdateChecksum( shareCrc, &numChunks, sizeof( numChunks ) );
		for( i = 0; i < shareChunks.Num(); i++ )
		{
			const char* chName = shareChunks[i].name.c_str();
			CRC32_UpdateChecksum( shareCrc, chName, ( int )strlen( chName ) + 1 );
			const unsigned int chCrc = LittleLong( static_cast<int>( shareChunks[i].geometryCRC ) );
			CRC32_UpdateChecksum( shareCrc, &chCrc, sizeof( chCrc ) );
		}
		const int numPlaces = LittleLong( sharePlaces.Num() );
		CRC32_UpdateChecksum( shareCrc, &numPlaces, sizeof( numPlaces ) );
		auto updateCanonDouble = [&]( double d )
		{
			if( d == 0.0 )
			{
				d = 0.0;
			}
			uint64 bits = 0;
			memcpy( &bits, &d, sizeof( bits ) );
			const unsigned int lo = LittleLong( static_cast<unsigned int>( bits & 0xFFFFFFFFULL ) );
			const unsigned int hi = LittleLong( static_cast<unsigned int>( ( bits >> 32 ) & 0xFFFFFFFFULL ) );
			CRC32_UpdateChecksum( shareCrc, &lo, sizeof( lo ) );
			CRC32_UpdateChecksum( shareCrc, &hi, sizeof( hi ) );
		};
		for( i = 0; i < sharePlaces.Num(); i++ )
		{
			const idMapSharePlace& rec = sharePlaces[i];
			const char* cname = ( rec.chunkIndex >= 0 && rec.chunkIndex < shareChunks.Num() )
								? shareChunks[rec.chunkIndex].name.c_str()
								: ( ( i < sharePlaceRawChunkNames.Num() ) ? sharePlaceRawChunkNames[i].c_str() : "" );
			CRC32_UpdateChecksum( shareCrc, cname, ( int )strlen( cname ) + 1 );
			for( int k = 0; k < 3; k++ )
			{
				updateCanonDouble( rec.origin[k] );
			}
			for( int k = 0; k < 9; k++ )
			{
				updateCanonDouble( rec.rotation[k] );
			}
		}
		CRC32_FinishChecksum( shareCrc );
		geometryCRC ^= shareCrc;
	}

	//puncho start - Phase 2C 2C-2 (2C README section 3): the cache identity of a map with terrain takes TERRAIN_FOLD_VERSION
	// and terrain_xsplit, so a .cm or .aas folded under another rule is refused. Once per map: a map without func_terrain
	// keeps its CRC
	if( numTerrainEntities > 0 )
	{
		geometryCRC ^= idMapTerrain::FoldIdentityCrc( idMapTerrain::XSplit( this ) );
	}
	//puncho end
}

//puncho start - Phase 2C 2C-2 (WP2.3)
/*
===============
idMapFile::~idMapFile
===============
*/
idMapFile::~idMapFile()
{
	ClearShareData();
	entities.DeleteContents( true );
	delete terrain;
}

/*
===============
idMapFile::SetFoldTerrain
===============
*/
void idMapFile::SetFoldTerrain( bool fold, const terrainFoldSettings_t* settings )
{
	foldTerrain = fold;
	foldSettings.materialTest = settings ? settings->materialTest : NULL;
	foldSettings.selfTest = settings ? settings->selfTest : false;
	foldSettings.numWorkers = settings ? settings->numWorkers : 0;
}

/*
===============
idMapFile terrain provenance (TC7)
===============
*/
int idMapFile::GetNumTerrainTiles() const
{
	return terrain ? terrain->GetNumTiles() : 0;
}

const exact::terrain::Tile* idMapFile::GetTerrainTile( int i ) const
{
	return terrain ? terrain->GetTile( i ) : NULL;
}

int idMapFile::GetFirstTerrainPrimitive() const
{
	return terrain ? terrain->GetFirstPrimitive() : -1;
}

const terrainProvenance_t* idMapFile::GetTerrainProvenance( int worldPrimitive ) const
{
	return terrain ? terrain->GetProvenance( worldPrimitive ) : NULL;
}

bool idMapFile::GetTerrainSideRole( int worldPrimitive, int side, int& role, int& flags ) const
{
	return terrain ? terrain->GetSideRole( worldPrimitive, side, role, flags ) : false;
}

/*
===============
idMapFile::HoldTerrainPrimitives

E8: the generated brushes are never written into a map. Write and WriteJSON take them out of worldspawn's list for the
write and put the list back after it
===============
*/
void idMapFile::HoldTerrainPrimitives( idList<idMapPrimitive*>& held )
{
	held.Clear();
	if( terrain == NULL || terrain->GetNumPrimitives() == 0 || entities.Num() == 0 )
	{
		return;
	}
	idList<idMapPrimitive*, TAG_IDLIB_LIST_MAP>& list = entities[0]->primitives;
	const int first = terrain->GetFirstPrimitive();
	const int end = first + terrain->GetNumPrimitives();
	if( first < 0 || end > list.Num() )
	{
		return;
	}
	held.SetNum( list.Num() );
	for( int i = 0; i < list.Num(); i++ )
	{
		held[i] = list[i];
	}
	int kept = 0;
	for( int i = 0; i < held.Num(); i++ )
	{
		if( i < first || i >= end )
		{
			list[kept++] = held[i];
		}
	}
	list.SetNum( kept );
}

void idMapFile::RestoreTerrainPrimitives( idList<idMapPrimitive*>& held )
{
	if( held.Num() == 0 )
	{
		return;
	}
	idList<idMapPrimitive*, TAG_IDLIB_LIST_MAP>& list = entities[0]->primitives;
	list.SetNum( held.Num() );
	for( int i = 0; i < held.Num(); i++ )
	{
		list[i] = held[i];
	}
	held.Clear();
}
//puncho end

/*
===============
WP-SL2: idMapFile sharelocked prefabs methods & helpers
===============
*/
void idMapFile::SetExpandShare( bool expand )
{
	expandShare = expand;
}

bool idMapFile::GetExpandShare() const
{
	return expandShare;
}

int idMapFile::GetNumShareChunks() const
{
	return shareChunks.Num();
}

const idMapShareChunk& idMapFile::GetShareChunk( int i ) const
{
	return shareChunks[i];
}

int idMapFile::FindShareChunk( const char* chunkName ) const
{
	if( chunkName == NULL || chunkName[0] == '\0' )
	{
		return -1;
	}
	const int hashKey = shareChunkHash.GenerateKey( chunkName, false );
	for( int i = shareChunkHash.First( hashKey ); i != -1; i = shareChunkHash.Next( i ) )
	{
		if( shareChunks[i].name.Icmp( chunkName ) == 0 )
		{
			return i;
		}
	}
	return -1;
}

int idMapFile::GetNumSharePlaces() const
{
	return sharePlaces.Num();
}

const idMapSharePlace& idMapFile::GetSharePlace( int i ) const
{
	return sharePlaces[i];
}

bool idMapFile::HasShareErrors() const
{
	return shareErrors.Num() > 0;
}

const idStrList& idMapFile::GetShareErrors() const
{
	return shareErrors;
}

int idMapFile::GetShareVersion() const
{
	return shareVersion;
}

int idMapFile::FindSharePlaceByFileNumber( int fileNum ) const
{
	if( fileNum < 0 || sharePlaces.Num() == 0 )
	{
		return -1;
	}
	// sharePlaces are populated in strictly ascending fileNumber order
	int lo = 0;
	int hi = sharePlaces.Num() - 1;
	while( lo <= hi )
	{
		const int mid = lo + ( hi - lo ) / 2;
		const int cur = sharePlaces[mid].fileNumber;
		if( cur == fileNum )
		{
			return mid;
		}
		if( cur < fileNum )
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid - 1;
		}
	}
	return -1;
}

int idMapFile::FindShareChunkByFileNumber( int fileNum ) const
{
	if( fileNum < 0 )
	{
		return -1;
	}
	for( int i = 0; i < shareChunks.Num(); i++ )
	{
		if( shareChunks[i].fileNumber == fileNum )
		{
			return i;
		}
	}
	return -1;
}

int idMapFile::GetFileEntityCount() const
{
	return ( fileEntityCount >= entities.Num() ) ? fileEntityCount : entities.Num();
}

void idMapFile::ClearShareData()
{
	for( int i = 0; i < shareChunks.Num(); i++ )
	{
		delete shareChunks[i].entity;
		shareChunks[i].entity = NULL;
	}
	shareChunks.Clear();
	shareChunkHash.Clear();
	sharePlaces.Clear();
	sharePlaceRawChunkNames.Clear();
	sharePlaceExtraEpairs.Clear();
	shareErrors.Clear();
}

void idMapFile::ExtractAndValidateShareEntities()
{
	if( entities.Num() == 0 )
	{
		return;
	}

	// Check worldspawn "share_version" key
	const idKeyValue* svKv = entities[0]->epairs.FindKey( "share_version" );
	if( svKv != NULL )
	{
		const char* s = svKv->GetValue().c_str();
		char* end = NULL;
		const long parsed = std::strtol( s, &end, 10 );
		bool ok = ( end != s );
		while( ok && *end != '\0' )
		{
			if( !isspace( static_cast<unsigned char>( *end ) ) )
			{
				ok = false;
			}
			end++;
		}
		if( !ok || parsed < 1 || parsed > MAP_SHARE_VERSION )
		{
			shareVersion = ok ? static_cast<int>( parsed ) : -1;
			idStr err;
			err.Format( "worldspawn: unsupported share_version '%s' (supported: 1..%d)", s, MAP_SHARE_VERSION );
			shareErrors.Append( err );
			idLib::Warning( "map share: %s", err.c_str() );
		}
		else
		{
			shareVersion = static_cast<int>( parsed );
		}
	}

	const bool hasEntityLines = ( entityLines.Num() == entities.Num() );
	idList<idMapEntity*> placeEntities;

	// Pass 1: separate func_sharechunk and info_shareplace out of entities[]
	int kept = 0;
	for( int i = 0; i < entities.Num(); i++ )
	{
		idMapEntity* ent = entities[i];
		const char* cls = ( i > 0 ) ? ent->epairs.GetString( "classname" ) : "";

		if( i > 0 && idStr::Icmp( cls, "func_sharechunk" ) == 0 )
		{
			const int chunkIdx = shareChunks.Num();
			idMapShareChunk& chunk = shareChunks.Alloc();
			chunk.fileNumber = ent->fileNumber;
			chunk.entity = ent;
			chunk.name = ent->epairs.GetString( "name" );
			chunk.geometryCRC = 0;

			if( chunk.name.IsEmpty() )
			{
				idStr err;
				err.Format( "entity %d (func_sharechunk): missing or empty 'name' key", chunk.fileNumber );
				shareErrors.Append( err );
				idLib::Warning( "map share: %s", err.c_str() );
			}
			else if( FindShareChunk( chunk.name.c_str() ) >= 0 )
			{
				idStr err;
				err.Format( "entity %d (func_sharechunk): duplicate chunk name '%s'", chunk.fileNumber, chunk.name.c_str() );
				shareErrors.Append( err );
				idLib::Warning( "map share: %s", err.c_str() );
			}
			else
			{
				const int hashKey = shareChunkHash.GenerateKey( chunk.name.c_str(), false );
				shareChunkHash.Add( hashKey, chunkIdx );
			}

			// Validate that chunk holds only Valve 220 brushes, and normalize any non-zero entity origin
			// to vec3_origin so dmap, MapShare_ExpandBrush, CM, and AASBuild share identical raw chunk coordinates.
			for( int p = 0; p < ent->GetNumPrimitives(); p++ )
			{
				idMapPrimitive* prim = ent->GetPrimitive( p );
				if( prim->GetType() != idMapPrimitive::TYPE_BRUSH )
				{
					idStr err;
					err.Format( "entity %d (func_sharechunk '%s') primitive %d: only brush primitives are supported (found type %d)",
								chunk.fileNumber, chunk.name.c_str(), p, prim->GetType() );
					shareErrors.Append( err );
					idLib::Warning( "map share: %s", err.c_str() );
					continue;
				}
				idMapBrush* brush = static_cast<idMapBrush*>( prim );
				for( int s = 0; s < brush->GetNumSides(); s++ )
				{
					idMapBrushSide* side = brush->GetSide( s );
					if( side->GetProjectionType() != idMapBrushSide::PROJECTION_VALVE220 )
					{
						idStr err;
						err.Format( "entity %d (func_sharechunk '%s') brush %d side %d: non-Valve220 brush side not supported",
									chunk.fileNumber, chunk.name.c_str(), p, s );
						shareErrors.Append( err );
						idLib::Warning( "map share: %s", err.c_str() );
						break;
					}
					if( side->GetOrigin() != vec3_origin )
					{
						double ptsDbl[3][3];
						side->GetPlanePoints( ptsDbl, true );
						idVec3 ptsFloat[3] = { side->planepts[0], side->planepts[1], side->planepts[2] };
						float valve[2][4];
						for( int axis = 0; axis < 2; axis++ )
						{
							for( int comp = 0; comp < 4; comp++ )
							{
								valve[axis][comp] = side->texValve[axis][comp];
							}
						}
						float scale[2] = { side->texScale[0], side->texScale[1] };
						idStr matCopy = side->GetMaterial();
						side->ClearPlanePointsDouble();
						side->SetValve220( ptsFloat, ptsDbl, vec3_origin, matCopy.c_str(), valve, scale );
					}
				}
			}
			chunk.geometryCRC = ent->GetGeometryCRC();
			continue;
		}

		if( i > 0 && idStr::Icmp( cls, "info_shareplace" ) == 0 )
		{
			placeEntities.Append( ent );
			continue;
		}

		entities[kept] = ent;
		if( hasEntityLines )
		{
			entityLines[kept] = entityLines[i];
		}
		kept++;
	}

	entities.SetNum( kept );
	if( hasEntityLines )
	{
		entityLines.SetNum( kept );
	}

	// Pass 2: validate and convert info_shareplace entities into compact idMapSharePlace records
	if( placeEntities.Num() > 0 )
	{
		sharePlaces.SetGranularity( 1024 );
		sharePlaceRawChunkNames.SetGranularity( 1024 );
	}

	for( int i = 0; i < placeEntities.Num(); i++ )
	{
		idMapEntity* ent = placeEntities[i];
		idMapSharePlace& place = sharePlaces.Alloc();
		place.fileNumber = ent->fileNumber;

		idStr& rawChunk = sharePlaceRawChunkNames.Alloc();
		rawChunk = ent->epairs.GetString( "chunk" );

		if( rawChunk.IsEmpty() )
		{
			place.chunkIndex = -1;
			place.flags |= 1u;
			idStr err;
			err.Format( "entity %d (info_shareplace): missing 'chunk' key", place.fileNumber );
			shareErrors.Append( err );
			idLib::Warning( "map share: %s", err.c_str() );
		}
		else
		{
			place.chunkIndex = FindShareChunk( rawChunk.c_str() );
			if( place.chunkIndex < 0 )
			{
				place.flags |= 1u;
				idStr err;
				err.Format( "entity %d (info_shareplace): unknown chunk '%s'", place.fileNumber, rawChunk.c_str() );
				shareErrors.Append( err );
				idLib::Warning( "map share: %s", err.c_str() );
			}
		}

		static constexpr double kMaxShareOriginCoord = ( double )MAX_WORLD_COORD * 4.0;
		bool originInvalid = false;
		bool rotationInvalid = false;

		const idKeyValue* orgKv = ent->epairs.FindKey( "origin" );
		if( orgKv != NULL )
		{
			if( !MapShare_ParseDoubles( orgKv->GetValue().c_str(), place.origin, 3 ) )
			{
				place.flags |= 1u;
				originInvalid = true;
				idStr err;
				err.Format( "entity %d (info_shareplace): invalid origin '%s'", place.fileNumber, orgKv->GetValue().c_str() );
				shareErrors.Append( err );
				idLib::Warning( "map share: %s", err.c_str() );
			}
			else
			{
				for( int k = 0; k < 3; k++ )
				{
					if( place.origin[k] == 0.0 )
					{
						place.origin[k] = 0.0;
					}
					if( std::fabs( place.origin[k] ) > kMaxShareOriginCoord )
					{
						place.flags |= 1u;
						originInvalid = true;
						idStr err;
						err.Format( "entity %d (info_shareplace): origin[%d]=%g exceeds world coordinate bound (%.0f)",
									place.fileNumber, k, place.origin[k], kMaxShareOriginCoord );
						shareErrors.Append( err );
						idLib::Warning( "map share: %s", err.c_str() );
					}
				}
			}
		}

		const idKeyValue* rotKv = ent->epairs.FindKey( "rotation" );
		if( rotKv != NULL )
		{
			if( !MapShare_ParseDoubles( rotKv->GetValue().c_str(), place.rotation, 9 ) )
			{
				place.flags |= 1u;
				rotationInvalid = true;
				idStr err;
				err.Format( "entity %d (info_shareplace): invalid rotation '%s'", place.fileNumber, rotKv->GetValue().c_str() );
				shareErrors.Append( err );
				idLib::Warning( "map share: %s", err.c_str() );
			}
			else
			{
				for( int k = 0; k < 9; k++ )
				{
					if( place.rotation[k] == 0.0 )
					{
						place.rotation[k] = 0.0;
					}
				}
				double maxErr = 0.0;
				double det = 0.0;
				if( !MapShare_CheckRigid( place.rotation, &maxErr, &det ) )
				{
					place.flags |= 1u;
					rotationInvalid = true;
					idStr err;
					err.Format( "entity %d (info_shareplace): non-rigid rotation (maxErr=%g, det=%g)", place.fileNumber, maxErr, det );
					shareErrors.Append( err );
					idLib::Warning( "map share: %s", err.c_str() );
				}
			}
		}

		// Preserve non-canonical editor epairs (e.g. _tb_group, _tb_layer, name) for lossless Write()/WriteJSON(),
		// plus raw origin/rotation strings on flagged invalid records (Fable m6b).
		const int numKv = ent->epairs.GetNumKeyVals();
		sharePlaceExtraEpairs_t* extra = NULL;
		for( int kvIdx = 0; kvIdx < numKv; kvIdx++ )
		{
			const idKeyValue* kv = ent->epairs.GetKeyVal( kvIdx );
			const char* key = kv->GetKey().c_str();
			if( idStr::Icmp( key, "classname" ) == 0 ||
				idStr::Icmp( key, "chunk" ) == 0 ||
				( idStr::Icmp( key, "origin" ) == 0 && !originInvalid ) ||
				( idStr::Icmp( key, "rotation" ) == 0 && !rotationInvalid ) )
			{
				continue;
			}
			if( extra == NULL )
			{
				extra = &sharePlaceExtraEpairs.Alloc();
				extra->placeIndex = i;
			}
			extra->epairs.Set( key, kv->GetValue().c_str() );
		}

		delete ent;
	}
}

void idMapFile::ExpandSharePlaces()
{
	if( entities.Num() == 0 || sharePlaces.Num() == 0 )
	{
		return;
	}

	int totalExpanded = 0;
	for( int r = 0; r < sharePlaces.Num(); r++ )
	{
		const idMapSharePlace& rec = sharePlaces[r];
		if( ( rec.flags & 1u ) != 0 || rec.chunkIndex < 0 || rec.chunkIndex >= shareChunks.Num() )
		{
			continue;
		}
		const idMapEntity* chunkEnt = shareChunks[rec.chunkIndex].entity;
		if( chunkEnt != NULL )
		{
			totalExpanded += chunkEnt->GetNumPrimitives();
		}
	}

	if( totalExpanded <= 0 )
	{
		return;
	}

	idList<idMapPrimitive*, TAG_IDLIB_LIST_MAP>& worldPrims = entities[0]->primitives;
	worldPrims.Resize( worldPrims.Num() + totalExpanded );

	for( int r = 0; r < sharePlaces.Num(); r++ )
	{
		const idMapSharePlace& rec = sharePlaces[r];
		if( ( rec.flags & 1u ) != 0 || rec.chunkIndex < 0 || rec.chunkIndex >= shareChunks.Num() )
		{
			continue;
		}
		const idMapEntity* chunkEnt = shareChunks[rec.chunkIndex].entity;
		if( chunkEnt == NULL )
		{
			continue;
		}
		for( int p = 0; p < chunkEnt->GetNumPrimitives(); p++ )
		{
			const idMapPrimitive* srcPrim = chunkEnt->GetPrimitive( p );
			if( srcPrim->GetType() != idMapPrimitive::TYPE_BRUSH )
			{
				continue;
			}
			idMapBrush* expanded = new( TAG_IDLIB ) idMapBrush();
			if( MapShare_ExpandBrush( *static_cast<const idMapBrush*>( srcPrim ), rec, *expanded, r, p ) )
			{
				worldPrims.Append( expanded );
			}
			else
			{
				delete expanded;
			}
		}
	}
}

void idMapFile::HoldSharePrimitives( idList<idMapPrimitive*>& held )
{
	held.Clear();
	if( entities.Num() == 0 )
	{
		return;
	}
	idList<idMapPrimitive*, TAG_IDLIB_LIST_MAP>& list = entities[0]->primitives;
	bool hasAny = false;
	for( int i = 0; i < list.Num(); i++ )
	{
		if( list[i]->GetShareRecord() >= 0 )
		{
			hasAny = true;
			break;
		}
	}
	if( !hasAny )
	{
		return;
	}
	held.SetNum( list.Num() );
	for( int i = 0; i < list.Num(); i++ )
	{
		held[i] = list[i];
	}
	int kept = 0;
	for( int i = 0; i < held.Num(); i++ )
	{
		if( held[i]->GetShareRecord() < 0 )
		{
			list[kept++] = held[i];
		}
	}
	list.SetNum( kept );
}

void idMapFile::RestoreSharePrimitives( idList<idMapPrimitive*>& held )
{
	if( held.Num() == 0 || entities.Num() == 0 )
	{
		return;
	}
	idList<idMapPrimitive*, TAG_IDLIB_LIST_MAP>& list = entities[0]->primitives;
	list.SetNum( held.Num() );
	for( int i = 0; i < held.Num(); i++ )
	{
		list[i] = held[i];
	}
	held.Clear();
}

//puncho start - content check (P1-A3a, K37)
/*
===============
UpdateEpairsCRC

Adds one entity's key/values to a running CRC32: the pair count, then each key and value with its terminator, which
keeps the boundaries unambiguous. GetEntitiesCRC and GetEntityCRC share it, so the content check and the world
store's per-entity identity hash an entity the same way.
===============
*/
static void UpdateEpairsCRC( unsigned int& crc, const idDict& epairs )
{
	const int numPairs = LittleLong( epairs.GetNumKeyVals() );
	CRC32_UpdateChecksum( crc, &numPairs, sizeof( numPairs ) );
	for( int i = 0; i < epairs.GetNumKeyVals(); i++ )
	{
		const idKeyValue* kv = epairs.GetKeyVal( i );
		CRC32_UpdateChecksumNoCR( crc, kv->GetKey().c_str(), kv->GetKey().Length() + 1 );
		CRC32_UpdateChecksumNoCR( crc, kv->GetValue().c_str(), kv->GetValue().Length() + 1 );
	}
}

/*
===============
idMapFile::GetEntitiesCRC

CRC32 of every entity's key/values, entities in map order and pairs in dict order, as they stand after Parse has
merged <map>_extra_ents.map. GetGeometryCRC hashes brushes, patches and meshes only, so this is what proves two peers
spawned the same entities with the same spawn args. Computed on demand: it walks every pair.
===============
*/
unsigned int idMapFile::GetEntitiesCRC() const
{
	unsigned int crc;
	CRC32_InitChecksum( crc );
	for( int i = 0; i < entities.Num(); i++ )
	{
		UpdateEpairsCRC( crc, entities[i]->epairs );
	}
	CRC32_FinishChecksum( crc );
	return crc;
}

/*
===============
idMapFile::GetEntityCRC

CRC32 of one entity's key/values, hashed as GetEntitiesCRC hashes each entity; 0 for an ordinal out of range. The
world store matches a record to its map entity by it. Computed on demand: it walks the entity's pairs.
===============
*/
unsigned int idMapFile::GetEntityCRC( int ordinal ) const
{
	if( ordinal < 0 || ordinal >= entities.Num() )
	{
		return 0;
	}
	unsigned int crc;
	CRC32_InitChecksum( crc );
	UpdateEpairsCRC( crc, entities[ordinal]->epairs );
	CRC32_FinishChecksum( crc );
	return crc;
}
//puncho end

//puncho start - content check (P1-A3b, K38)
/*
===============
idMapFile::GetLayerEntitiesCRC
===============
*/
unsigned int idMapFile::GetLayerEntitiesCRC( int layer ) const
{
	return ( layer >= 0 && layer < layerEntitiesCRC.Num() ) ? layerEntitiesCRC[layer] : 0;
}
//puncho end

/*
===============
idMapFile::AddEntity
===============
*/
int idMapFile::AddEntity( idMapEntity* mapEnt )
{
	if( fileEntityCount < entities.Num() )
	{
		fileEntityCount = entities.Num();
	}
	if( mapEnt->fileNumber < 0 )
	{
		mapEnt->fileNumber = fileEntityCount++;
	}
	else if( mapEnt->fileNumber >= fileEntityCount )
	{
		fileEntityCount = mapEnt->fileNumber + 1;
	}
	int ret = entities.Append( mapEnt );
	return ret;
}

/*
===============
idMapFile::FindEntity
===============
*/
idMapEntity* idMapFile::FindEntity( const char* name ) const
{
	for( int i = 0; i < entities.Num(); i++ )
	{
		idMapEntity* ent = entities[i];
		if( idStr::Icmp( ent->epairs.GetString( "name" ), name ) == 0 )
		{
			return ent;
		}
	}
	return NULL;
}

/*
===============
RB idMapFile::FindEntityAtOrigin
===============
*/
idMapEntity* idMapFile::FindEntityAtOrigin( const idVec3& org ) const
{
	idBounds bo( org );
	bo.ExpandSelf( 0.125f );

	for( int i = 0; i < entities.Num(); i++ )
	{
		idMapEntity* ent = entities[i];

		idVec3 entPos;
		ent->epairs.GetVector( "origin", "", entPos );

		if( bo.ContainsPoint( entPos ) )
		{
			return ent;
		}
	}
	return NULL;
}

/*
=============
RB from idGameEdit::GetUniqueEntityName

generates a unique name for a given classname
=============
*/
const char* idMapFile::GetUniqueEntityName( const char* classname ) const
{
	int			id;
	static char	name[1024];

	// can only have MAX_GENTITIES, so if we have a spot available, we're guaranteed to find one
	for( id = 0; id < 99999; id++ )
	{
		idStr::snPrintf( name, sizeof( name ), "%s_%d", classname, id );
		if( FindEntity( name ) == NULL )
		{
			return name;
		}
	}

	// id == MAX_GENTITIES + 1, which can't be in use if we get here
	idStr::snPrintf( name, sizeof( name ), "%s_%d", classname, id );
	return name;
}

/*
===============
idMapFile::RemoveEntity
===============
*/
void idMapFile::RemoveEntity( idMapEntity* mapEnt )
{
	entities.Remove( mapEnt );
	delete mapEnt;
}

/*
===============
idMapFile::RemoveEntity
===============
*/
void idMapFile::RemoveEntities( const char* classname )
{
	for( int i = 0; i < entities.Num(); i++ )
	{
		idMapEntity* ent = entities[i];
		if( idStr::Icmp( ent->epairs.GetString( "classname" ), classname ) == 0 )
		{
			delete entities[i];
			entities.RemoveIndex( i );
			if( i < entityLines.Num() )
			{
				entityLines.RemoveIndex( i );
			}
			for( int j = 0; j < patchEntities.Num(); j++ )
			{
				if( patchEntities[j].entity == i )
				{
					patchEntities[j].entity = -1;
				}
				else if( patchEntities[j].entity > i )
				{
					patchEntities[j].entity--;
				}
			}
			i--;
		}
	}
}

/*
===============
idMapFile::RemoveAllEntities
===============
*/
void idMapFile::RemoveAllEntities()
{
	ClearShareData();
	entities.DeleteContents( true );
	fileEntityCount = 0;
	hasPrimitiveData = false;
}

/*
===============
idMapFile::RemovePrimitiveData
===============
*/
void idMapFile::RemovePrimitiveData()
{
	for( int i = 0; i < entities.Num(); i++ )
	{
		idMapEntity* ent = entities[i];
		ent->RemovePrimitiveData();
	}
	for( int i = 0; i < shareChunks.Num(); i++ )
	{
		if( shareChunks[i].entity != NULL )
		{
			shareChunks[i].entity->RemovePrimitiveData();
		}
	}
	hasPrimitiveData = false;
}

/*
===============
idMapFile::NeedsReload
===============
*/
bool idMapFile::NeedsReload()
{
	// TRACK J ( WP-J22 ): a flip of g_relight, a relight patch come or gone, or a newer one since the last Parse reloads the map,
	// so the same map loaded again after the switch takes its lights from the new state
	if( name.Length() && sourceName.Length() )
	{
		const int mapLayer = ( idLib::fileSystem->GetNumLayers() > 1 ) ? Max( idLib::fileSystem->GetFileLayer( sourceName ), 0 ) : 0;
		const bool inPlay = RelightWanted() && RelightPatchExists( name, mapLayer );
		if( ( relightMerged >= 0 ) != inPlay )
		{
			return true;
		}
		if( inPlay )
		{
			ID_TIME_T time = FILE_NOT_FOUND_TIMESTAMP;
			idFile* f = idLib::fileSystem->OpenFileReadFromLayer( va( "%s_relight.map", name.c_str() ), mapLayer );
			if( f != NULL )
			{
				time = f->Timestamp();
				idLib::fileSystem->CloseFile( f );
			}
			if( time > relightFileTime )
			{
				return true;
			}
		}
	}
	// TRACK J end
	if( name.Length() )
	{
		ID_TIME_T time = FILE_NOT_FOUND_TIMESTAMP;
		if( idLib::fileSystem->ReadFile( name, NULL, &time ) > 0 )
		{
			return ( time > fileTime );
		}
	}
	return true;
}

