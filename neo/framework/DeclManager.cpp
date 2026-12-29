/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015-2023 Robert Beckebans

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

#include "DeclManager_local.h"
#include "../d3xp/anim/Anim.h"

/*

GUIs and script remain separately parsed

Following a parse, all referenced media (and other decls) will have been touched.

sinTable and cosTable are required for the rotate material keyword to function

A new FindType on a purged decl will cause it to be reloaded, but a stale pointer to a purged
decl will look like a defaulted decl.

Moving a decl from one file to another will not be handled correctly by a reload, the material
will be defaulted.

NULL or empty decl names will always return NULL
	Should probably make a default decl for this

Decls are initially created without a textSource
A parse without textSource set should always just call MakeDefault()
A parse that has an error should internally call MakeDefault()
A purge does nothing to a defaulted decl

Should we have a "purged" media state separate from the "defaulted" media state?

reloading over a decl name that was defaulted

reloading over a decl name that was valid

missing reload over a previously explicit definition

*/

idCVar idDeclManagerLocal::decl_show( "decl_show", "0", CVAR_SYSTEM, "set to 1 to print parses, 2 to also print references", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );

idDeclManagerLocal	declManagerLocal;
idDeclManager* 		declManager = &declManagerLocal;

void ConvertPDAsToStrings_f( const idCmdArgs& args )
{
	declManagerLocal.ConvertPDAsToStrings( args );
}

/*
====================================================================================

 idDeclManagerLocal

====================================================================================
*/

const char* listDeclStrings[] = { "current", "all", "ever", NULL };

#if !defined( DMAP )
static void PrintElement_f( const idCmdArgs& args )
{
	if( args.Argc() >= 2 )
	{
		declManager->FindElement( args.Argv( 1 ), false );
	}
	declManager->PrintType( args, DECL_ELEMENT );
}

static void PrintReaction_f( const idCmdArgs& args )
{
	if( args.Argc() >= 2 )
	{
		declManager->FindReaction( args.Argv( 1 ), false );
	}
	declManager->PrintType( args, DECL_REACTION );
}
#endif

/*
===================
idDeclManagerLocal::Init
===================
*/
void idDeclManagerLocal::Init()
{
	common->Printf( "----- Initializing Decls -----\n" );

	checksum = 0;

#ifdef USE_COMPRESSED_DECLS
	SetupHuffman();
#endif

#ifdef GET_HUFFMAN_FREQUENCIES
	ClearHuffmanFrequencies();
#endif

	// decls used throughout the engine
	RegisterDeclType( "table",				DECL_TABLE,			idDeclAllocator<idDeclTable> );
	RegisterDeclType( "material",			DECL_MATERIAL,		idDeclAllocator<idMaterial> );
	RegisterDeclType( "skin",				DECL_SKIN,			idDeclAllocator<idDeclSkin> );
	RegisterDeclType( "entityDef",			DECL_ENTITYDEF,		idDeclAllocator<idDeclEntityDef> );

#if !defined( DMAP )
	RegisterDeclType( "sound",				DECL_SOUND,			idDeclAllocator<idSoundShader> );
	RegisterDeclType( "mapDef",				DECL_MAPDEF,		idDeclAllocator<idDeclEntityDef> );
	RegisterDeclType( "fx",					DECL_FX,			idDeclAllocator<idDeclFX> );
	RegisterDeclType( "particle",			DECL_PARTICLE,		idDeclAllocator<idDeclParticle> );
	RegisterDeclType( "articulatedFigure",	DECL_AF,			idDeclAllocator<idDeclAF> );
	RegisterDeclType( "pda",				DECL_PDA,			idDeclAllocator<idDeclPDA> );
	RegisterDeclType( "email",				DECL_EMAIL,			idDeclAllocator<idDeclEmail> );
	RegisterDeclType( "video",				DECL_VIDEO,			idDeclAllocator<idDeclVideo> );
	RegisterDeclType( "audio",				DECL_AUDIO,			idDeclAllocator<idDeclAudio> );
	RegisterDeclType( "element",			DECL_ELEMENT,		idDeclAllocator<idDeclElement> );
	RegisterDeclType( "reaction",			DECL_REACTION,		idDeclAllocator<idDeclReaction> );
#endif

	RegisterDeclFolder( "materials",		".mtr",				DECL_MATERIAL );

#if !defined( DMAP )
	RegisterDeclFolder( "decls",			".decl",			DECL_ELEMENT );
	// add console commands
	cmdSystem->AddCommand( "listDecls", ListDecls_f, CMD_FL_SYSTEM, "lists all decls" );
	cmdSystem->AddCommand( "listDeclConflicts", ListDeclConflicts_f, CMD_FL_SYSTEM, "lists every decl defined in more than one file, with the winner first" );	//puncho - MP-A5 (K23)

	cmdSystem->AddCommand( "reloadDecls", ReloadDecls_f, CMD_FL_SYSTEM, "reloads decls" );
	cmdSystem->AddCommand( "touch", TouchDecl_f, CMD_FL_SYSTEM, "touches a decl" );

	cmdSystem->AddCommand( "listTables", idListDecls_f<DECL_TABLE>, CMD_FL_SYSTEM, "lists tables", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listMaterials", idListDecls_f<DECL_MATERIAL>, CMD_FL_SYSTEM, "lists materials", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listSkins", idListDecls_f<DECL_SKIN>, CMD_FL_SYSTEM, "lists skins", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listSoundShaders", idListDecls_f<DECL_SOUND>, CMD_FL_SYSTEM, "lists sound shaders", idCmdSystem::ArgCompletion_String<listDeclStrings> );
#if defined( USE_SOUND_MIXER )
	cmdSystem->AddCommand( "dle_checkNames", CheckSoundNames_f, CMD_FL_SYSTEM, "checks the sound editor's name copy against the decl registry (dle_checkNames [wrong])" );
#endif

	cmdSystem->AddCommand( "listEntityDefs", idListDecls_f<DECL_ENTITYDEF>, CMD_FL_SYSTEM, "lists entity defs", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listFX", idListDecls_f<DECL_FX>, CMD_FL_SYSTEM, "lists FX systems", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listParticles", idListDecls_f<DECL_PARTICLE>, CMD_FL_SYSTEM, "lists particle systems", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listAF", idListDecls_f<DECL_AF>, CMD_FL_SYSTEM, "lists articulated figures", idCmdSystem::ArgCompletion_String<listDeclStrings> );

	cmdSystem->AddCommand( "listPDAs", idListDecls_f<DECL_PDA>, CMD_FL_SYSTEM, "lists PDAs", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listEmails", idListDecls_f<DECL_EMAIL>, CMD_FL_SYSTEM, "lists Emails", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listVideos", idListDecls_f<DECL_VIDEO>, CMD_FL_SYSTEM, "lists Videos", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listAudios", idListDecls_f<DECL_AUDIO>, CMD_FL_SYSTEM, "lists Audios", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listElements", idListDecls_f<DECL_ELEMENT>, CMD_FL_SYSTEM, "lists media elements", idCmdSystem::ArgCompletion_String<listDeclStrings> );
	cmdSystem->AddCommand( "listReactions", idListDecls_f<DECL_REACTION>, CMD_FL_SYSTEM, "lists element reactions", idCmdSystem::ArgCompletion_String<listDeclStrings> );

	cmdSystem->AddCommand( "printTable", idPrintDecls_f<DECL_TABLE>, CMD_FL_SYSTEM, "prints a table", idCmdSystem::ArgCompletion_Decl<DECL_TABLE> );
	cmdSystem->AddCommand( "printMaterial", idPrintDecls_f<DECL_MATERIAL>, CMD_FL_SYSTEM, "prints a material", idCmdSystem::ArgCompletion_Decl<DECL_MATERIAL> );
	cmdSystem->AddCommand( "printSkin", idPrintDecls_f<DECL_SKIN>, CMD_FL_SYSTEM, "prints a skin", idCmdSystem::ArgCompletion_Decl<DECL_SKIN> );
	cmdSystem->AddCommand( "printSoundShader", idPrintDecls_f<DECL_SOUND>, CMD_FL_SYSTEM, "prints a sound shader", idCmdSystem::ArgCompletion_Decl<DECL_SOUND> );

	cmdSystem->AddCommand( "printEntityDef", idPrintDecls_f<DECL_ENTITYDEF>, CMD_FL_SYSTEM, "prints an entity def", idCmdSystem::ArgCompletion_Decl<DECL_ENTITYDEF> );
	cmdSystem->AddCommand( "printFX", idPrintDecls_f<DECL_FX>, CMD_FL_SYSTEM, "prints an FX system", idCmdSystem::ArgCompletion_Decl<DECL_FX> );
	cmdSystem->AddCommand( "printParticle", idPrintDecls_f<DECL_PARTICLE>, CMD_FL_SYSTEM, "prints a particle system", idCmdSystem::ArgCompletion_Decl<DECL_PARTICLE> );
	cmdSystem->AddCommand( "printAF", idPrintDecls_f<DECL_AF>, CMD_FL_SYSTEM, "prints an articulated figure", idCmdSystem::ArgCompletion_Decl<DECL_AF> );

	cmdSystem->AddCommand( "printPDA", idPrintDecls_f<DECL_PDA>, CMD_FL_SYSTEM, "prints an PDA", idCmdSystem::ArgCompletion_Decl<DECL_PDA> );
	cmdSystem->AddCommand( "printEmail", idPrintDecls_f<DECL_EMAIL>, CMD_FL_SYSTEM, "prints an Email", idCmdSystem::ArgCompletion_Decl<DECL_EMAIL> );
	cmdSystem->AddCommand( "printVideo", idPrintDecls_f<DECL_VIDEO>, CMD_FL_SYSTEM, "prints an Audio", idCmdSystem::ArgCompletion_Decl<DECL_VIDEO> );
	cmdSystem->AddCommand( "printAudio", idPrintDecls_f<DECL_AUDIO>, CMD_FL_SYSTEM, "prints a Video", idCmdSystem::ArgCompletion_Decl<DECL_AUDIO> );
	cmdSystem->AddCommand( "printElement", PrintElement_f, CMD_FL_SYSTEM, "prints a media element", idCmdSystem::ArgCompletion_Decl<DECL_ELEMENT> );
	cmdSystem->AddCommand( "printReaction", PrintReaction_f, CMD_FL_SYSTEM, "prints an element reaction", idCmdSystem::ArgCompletion_Decl<DECL_REACTION> );

	cmdSystem->AddCommand( "listHuffmanFrequencies", ListHuffmanFrequencies_f, CMD_FL_SYSTEM, "lists decl text character frequencies" );

	cmdSystem->AddCommand( "convertPDAsToStrings", ConvertPDAsToStrings_f, CMD_FL_SYSTEM, "Converts *.pda files to text which can be plugged into *.lang files." );

	// RB begin
	cmdSystem->AddCommand( "exportEntitiesToBlender", ExportEntityDefsToBlender_f, CMD_FL_SYSTEM, "exports all entity and model defs to _bl/entities.json" );
	cmdSystem->AddCommand( "exportMaterialsToBlender", ExportMaterialsToBlender_f, CMD_FL_SYSTEM, "exports all materials to _bl/entities.json" );
	cmdSystem->AddCommand( "exportFGD", ExportEntityDefsToTrenchBroom_f, CMD_FL_SYSTEM, "exports all entity and model defs to _tb/fgd/DOOM-3-*.fgd; the light class also declares the engine's light_* and emit_* keys; schema drift goes to _tb/fgd/schema-drift.txt" );
	cmdSystem->AddCommand( "exportModelsToTrenchBroom", ExportModelsToTrenchBroom_f, CMD_FL_SYSTEM, "exports all generated models like blwo, base .. to _tb/*.obj" );
	cmdSystem->AddCommand( "exportImagesToTrenchBroom", ExportImagesToTrenchBroom_f, CMD_FL_SYSTEM, "exports all generated bimages to _tb/*.png" );

	cmdSystem->AddCommand( "makeZooMapForModels", MakeZooMapForModels_f, CMD_FL_SYSTEM, "make a Source engine style zoo map with all generated models like .blwo, .base, .bmd5mesh et cetera" );
#endif
	// RB end

	common->Printf( "------------------------------\n" );
}

void idDeclManagerLocal::Init2()
{
	RegisterDeclFolder( "skins",			".skin",			DECL_SKIN );
	RegisterDeclFolder( "sound",			".sndshd",			DECL_SOUND );
}

/*
===================
idDeclManagerLocal::InitTool

RB: only called by rbdmap
===================
*/
void idDeclManagerLocal::InitTool()
{
	common->Printf( "----- Initializing Decls -----\n" );

	checksum = 0;

#ifdef USE_COMPRESSED_DECLS
	SetupHuffman();
#endif

#ifdef GET_HUFFMAN_FREQUENCIES
	ClearHuffmanFrequencies();
#endif

	// decls used throughout the engine
	RegisterDeclType( "table",				DECL_TABLE,			idDeclAllocator<idDeclTable> );
	RegisterDeclType( "material",			DECL_MATERIAL,		idDeclAllocator<idMaterial> );
	RegisterDeclType( "model",				DECL_MODELDEF,		idDeclAllocator<idDeclModelDef> );
	RegisterDeclType( "export",				DECL_MODELEXPORT,	idDeclAllocator<idDecl> );
	RegisterDeclType( "skin",				DECL_SKIN,			idDeclAllocator<idDeclSkin> );
	RegisterDeclType( "entityDef",			DECL_ENTITYDEF,		idDeclAllocator<idDeclEntityDef> );
	RegisterDeclType( "mapDef",				DECL_MAPDEF,		idDeclAllocator<idDeclEntityDef> );

	RegisterDeclFolder( "materials",		".mtr",				DECL_MATERIAL );
	RegisterDeclFolder( "skins",			".skin",			DECL_SKIN );
	RegisterDeclFolder( "def",				".def",				DECL_ENTITYDEF );

	common->Printf( "------------------------------\n" );
}

/*
===================
idDeclManagerLocal::Shutdown
===================
*/
void idDeclManagerLocal::Shutdown()
{
	int			i, j;
	idDeclLocal* decl;

	// free decls
	for( i = 0; i < DECL_MAX_TYPES; i++ )
	{
		for( j = 0; j < linearLists[i].Num(); j++ )
		{
			decl = linearLists[i][j];
			if( decl->self != NULL )
			{
				decl->self->FreeData();
				delete decl->self;
			}
			if( decl->textSource )
			{
				Mem_Free( decl->textSource );
				decl->textSource = NULL;
			}
			delete decl;
		}
		linearLists[i].Clear();
		hashTables[i].Free();
	}

	// free decl files
	reloadElements.Clear();
	reloadReactions.Clear();
	loadedFiles.DeleteContents( true );
	conflicts.Clear();			//puncho - MP-A5 (K23)
	layerModList.Clear();		//puncho - MP-A5 (K44)
	layerDigests.Clear();

	// free the decl types and folders
	declTypes.DeleteContents( true );
	declFolders.DeleteContents( true );

#ifdef USE_COMPRESSED_DECLS
	ShutdownHuffman();
#endif
}

/*
===================
idDeclManagerLocal::Reload
===================
*/
void idDeclManagerLocal::FlushDeferredDeclReparse()
{
	for( int i = 0; i < reloadElements.Num(); i++ )
	{
		if( reloadElements[i]->declState == DS_UNPARSED )
		{
			reloadElements[i]->ParseLocal();
		}
	}
	reloadElements.Clear();
	for( int i = 0; i < reloadReactions.Num(); i++ )
	{
		if( reloadReactions[i]->declState == DS_UNPARSED )
		{
			reloadReactions[i]->ParseLocal();
		}
	}
	reloadReactions.Clear();
}

void idDeclManagerLocal::Reload( bool force )
{
	fileSystem->ClearLayerSets();	//puncho - P1-M2: a copy added to or removed from a layer since startup decides the takeovers
	for( int i = 0; i < loadedFiles.Num(); i++ )
	{
		loadedFiles[i]->Reload( force );
	}
	FlushDeferredDeclReparse();
}

/*
===================
idDeclManagerLocal::BeginLevelLoad
===================
*/
static idCVar decl_keepInWorld( "decl_keepInWorld", "0", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_INTEGER, "retain parsed decls: 1 game-driven, 2 all except save loads", 0, 2 );
static thread_local int declParsingType = -1;
static int declParsedCount, declTouchMissing;
static int declLevelLoadCount;
static bool declMissingReported[DECL_MAX_TYPES];

int DeclManager_EnterParseLocal( int type )
{
	const int previousParsingType = declParsingType;
	declParsingType = type;
	declParsedCount++;
	return previousParsingType;
}

void DeclManager_LeaveParseLocal( int prevType )
{
	declParsingType = prevType;
}

void DeclMediaLookup()
{
	if( !decl_keepInWorld.GetInteger() || declParsingType < 0 )
	{
		return;
	}
	switch( declParsingType )
	{
		case DECL_MATERIAL: case DECL_SOUND: case DECL_PARTICLE: case DECL_SKIN:
		case DECL_MAPDEF: case DECL_ENTITYDEF: case DECL_MODELDEF: case DECL_FX: case DECL_VIDEO: case DECL_AUDIO: case DECL_PDA:
		case DECL_ELEMENT: case DECL_REACTION:
			return;
	}
	declTouchMissing++;
	if( !declMissingReported[declParsingType] )
	{
		declMissingReported[declParsingType] = true;
		common->Warning( "decl_touch_missing: %s", declManager->GetDeclNameFromType( ( declType_t )declParsingType ) );
	}
}

void idDeclManagerLocal::BeginLevelLoad()
{
	declParsedCount = declTouchMissing = 0;
	memset( declMissingReported, 0, sizeof( declMissingReported ) );
	const bool keep = ( decl_keepInWorld.GetInteger() == 1 && common->IsGameDrivenLoad() ) || ( decl_keepInWorld.GetInteger() == 2 && !common->IsSaveGameLoad() );
	common->Printf( "DECLCACHE keep=%d\n", keep );
	insideLevelLoad = true;
	//puncho - transitions (stage 3 review): a retained decl is purged once unused for the asset grace (at least one load
	// period), as the image, model, sample and GUI managers age theirs; it had no age bound
	declLevelLoadCount++;
	const int keepLoads = Max( 1, common->LevelKeepGrace() );

	// clear all the referencedThisLevel flags and purge all the data
	// so the next reference will cause a reparse
	for( int i = 0; i < DECL_MAX_TYPES; i++ )
	{
		int	num = linearLists[i].Num();
		for( int j = 0 ; j < num ; j++ )
		{
			idDeclLocal* decl = linearLists[i][j];
			if( keep )
			{
				if( decl->referencedThisLevel )
				{
					decl->lastUseLoad = declLevelLoadCount - 1;
				}
				if( declLevelLoadCount - decl->lastUseLoad > keepLoads )
				{
					decl->Purge();
				}
				else
				{
					decl->referencedThisLevel = false;
				}
			}
			else
			{
				decl->Purge();
			}
		}
	}
}

/*
===================
idDeclManagerLocal::EndLevelLoad
===================
*/
void idDeclManagerLocal::EndLevelLoad()
{
	common->ReportTransitionMetric( TRANSITION_DECL_PARSED, declParsedCount );
	common->Printf( "DECLCACHE decl_parsed=%d decl_touch_missing=%d\n", declParsedCount, declTouchMissing );
	insideLevelLoad = false;

	// we don't need to do anything here, but the image manager, model manager,
	// and sound sample manager will need to free media that was not referenced
}

/*
===================
idDeclManagerLocal::RegisterDeclType
===================
*/
void idDeclManagerLocal::RegisterDeclType( const char* typeName, declType_t type, idDecl * ( *allocator )() )
{
	idDeclType* declType;

	if( type < declTypes.Num() && declTypes[( int )type] )
	{
		common->Warning( "idDeclManager::RegisterDeclType: type '%s' already exists", typeName );
		return;
	}

	declType = new( TAG_DECL ) idDeclType;
	declType->typeName = typeName;
	declType->type = type;
	declType->allocator = allocator;

	if( ( int )type + 1 > declTypes.Num() )
	{
		declTypes.AssureSize( ( int )type + 1, NULL );
	}
	declTypes[type] = declType;
}

/*
===================
idDeclManagerLocal::RegisterDeclFolder
===================
*/
void idDeclManagerLocal::RegisterDeclFolder( const char* folder, const char* extension, declType_t defaultType )
{
	int i, j;
	idStr fileName;
	idDeclFolder* declFolder;
	idFileList* fileList;
	idDeclFile* df;

	// check whether this folder / extension combination already exists
	for( i = 0; i < declFolders.Num(); i++ )
	{
		if( declFolders[i]->folder.Icmp( folder ) == 0 && declFolders[i]->extension.Icmp( extension ) == 0 )
		{
			break;
		}
	}
	if( i < declFolders.Num() )
	{
		declFolder = declFolders[i];
	}
	else
	{
		declFolder = new( TAG_DECL ) idDeclFolder;
		declFolder->folder = folder;
		declFolder->extension = extension;
		declFolder->defaultType = defaultType;
		declFolders.Append( declFolder );
	}

	// scan for decl files
	fileList = fileSystem->ListFiles( declFolder->folder, declFolder->extension, true );

	//puncho start - MP-A5 (K22a): an index is the creation order, so the folder loads layer by layer: first the sorted
	// files whose lowest holding layer is base, then those first held by layer 1, and so on. A decl's index then depends
	// only on the layers at or below the one that first defines it, an override always meets the decl it replaces, and
	// a mod's new decls follow every lower layer's. With one layer the order is the sorted list.
	// P1-m5: a file more than one layer holds loads in two passes, the lowest copy's names in the lowest holder's bucket
	// (LoadLowestNames), then the served copy in the serving layer's, which credits its new names to that layer. So a
	// shadow copy that adds a decl renumbers nothing below it. P1-m4: the layers found here are passed down.
	const int numLayers = fileSystem->GetNumLayers();
	idList<int> fileLayers;		// the lowest layer that holds each file
	idList<int> fileServing;	// the layer that serves it
	idList<int> holders;
	fileLayers.SetNum( fileList->GetNumFiles() );
	fileServing.SetNum( fileList->GetNumFiles() );
	for( i = 0; i < fileList->GetNumFiles(); i++ )
	{
		fileLayers[i] = 0;
		fileServing[i] = 0;
		if( numLayers > 1 )
		{
			fileSystem->GetFileLayers( declFolder->folder + "/" + fileList->GetFile( i ), holders );
			if( holders.Num() > 0 )
			{
				fileLayers[i] = holders[0];
				fileServing[i] = holders[ holders.Num() - 1 ];
			}
		}
	}

	// load and parse decl files
	for( int layer = 0; layer < numLayers; layer++ )
	{
		for( i = 0; i < fileList->GetNumFiles(); i++ )
		{
			const bool lowestPass = ( fileLayers[i] == layer && fileServing[i] != layer );
			if( !lowestPass && fileServing[i] != layer )
			{
				continue;
			}
			fileName = declFolder->folder + "/" + fileList->GetFile( i );

			// check whether this file has already been loaded
			for( j = 0; j < loadedFiles.Num(); j++ )
			{
				if( fileName.Icmp( loadedFiles[j]->fileName ) == 0 )
				{
					break;
				}
			}
			if( j < loadedFiles.Num() )
			{
				df = loadedFiles[j];
			}
			else
			{
				df = new( TAG_DECL ) idDeclFile( fileName, defaultType );
				loadedFiles.Append( df );
			}
			if( lowestPass )
			{
				df->LoadLowestNames( fileLayers[i], fileServing[i] );
			}
			else
			{
				df->LoadAndParse( fileLayers[i], fileServing[i] );
			}
		}
	}
	//puncho end

	fileSystem->FreeFileList( fileList );
}

/*
===================
idDeclManagerLocal::GetChecksum
===================
*/
int idDeclManagerLocal::GetChecksum() const
{
	int i, j, total, num;
	int* checksumData;

	// get the total number of decls
	total = 0;
	for( i = 0; i < DECL_MAX_TYPES; i++ )
	{
		total += linearLists[i].Num();
	}

	checksumData = ( int* ) _alloca16( total * 2 * sizeof( int ) );

	total = 0;
	for( i = 0; i < DECL_MAX_TYPES; i++ )
	{
		declType_t type = ( declType_t ) i;

		// FIXME: not particularly pretty but PDAs and associated decls are localized and should not be checksummed
		if( type == DECL_PDA || type == DECL_VIDEO || type == DECL_AUDIO || type == DECL_EMAIL )
		{
			continue;
		}

		num = linearLists[i].Num();
		for( j = 0; j < num; j++ )
		{
			idDeclLocal* decl = linearLists[i][j];

			if( decl->sourceFile == &implicitDecls )
			{
				continue;
			}

			checksumData[total * 2 + 0] = total;
			checksumData[total * 2 + 1] = decl->checksum;
			total++;
		}
	}

	LittleRevBytes( checksumData, sizeof( int ), total * 2 );
	return MD5_BlockChecksum( checksumData, total * 2 * sizeof( int ) );
}

/*
===================
idDeclManagerLocal::GetNumDeclTypes
===================
*/
int idDeclManagerLocal::GetNumDeclTypes() const
{
	return declTypes.Num();
}

/*
===================
idDeclManagerLocal::GetDeclNameFromType
===================
*/
const char* idDeclManagerLocal::GetDeclNameFromType( declType_t type ) const
{
	int typeIndex = ( int )type;

	if( typeIndex < 0 || typeIndex >= declTypes.Num() || declTypes[typeIndex] == NULL )
	{
		common->FatalError( "idDeclManager::GetDeclNameFromType: bad type: %i", typeIndex );
	}
	return declTypes[typeIndex]->typeName;
}

/*
===================
idDeclManagerLocal::GetDeclTypeFromName
===================
*/
declType_t idDeclManagerLocal::GetDeclTypeFromName( const char* typeName ) const
{
	int i;

	for( i = 0; i < declTypes.Num(); i++ )
	{
		if( declTypes[i] && declTypes[i]->typeName.Icmp( typeName ) == 0 )
		{
			return ( declType_t )declTypes[i]->type;
		}
	}
	return DECL_MAX_TYPES;
}

/*
=================
idDeclManagerLocal::FindType

External users will always cause the decl to be parsed before returning
=================
*/
static thread_local int declFindDepth = 0;

const idDecl* idDeclManagerLocal::FindType( declType_t type, const char* name, bool makeDefault )
{
	if( type == DECL_MATERIAL || type == DECL_SOUND || type == DECL_MODELDEF || type == DECL_SKIN || type == DECL_PARTICLE || type == DECL_FX || type == DECL_PDA || type == DECL_VIDEO || type == DECL_AUDIO )
	{
		DeclMediaLookup();
	}
	idDeclLocal* decl;

	// Avoid POSIX PTHREAD_MUTEX_ERRORCHECK EDEADLK / premature unlock on re-entrant lookups (e.g. reaction -> element)
	struct declFindLock_t
	{
		idSysMutex& mtx;
		bool owned;
		declFindLock_t( idSysMutex& m ) : mtx( m ), owned( declFindDepth == 0 )
		{
			if( owned )
			{
				mtx.Lock();
			}
			declFindDepth++;
		}
		~declFindLock_t()
		{
			declFindDepth--;
			if( owned )
			{
				mtx.Unlock();
			}
		}
	} cs( mutex );

	if( !name || !name[0] )
	{
		name = "_emptyName";
		//common->Warning( "idDeclManager::FindType: empty %s name", GetDeclType( (int)type )->typeName.c_str() );
	}

	decl = FindTypeWithoutParsing( type, name, makeDefault );
	if( !decl )
	{
		return NULL;
	}

	decl->AllocateSelf();

	const bool retainedParsed = decl->declState == DS_PARSED;

	// if it hasn't been parsed yet, parse it now
	if( decl->declState == DS_UNPARSED )
	{
		// GK: Let's hope I didn't break anything important with that
		// RB answer: this should be no issue with Vulkan but could remain a problem with OpenGL
#if 0
		if( !idLib::IsMainThread() )
		{
			// we can't load images from a background thread on OpenGL,
			// the renderer on the main thread should parse it if needed
			idLib::Error( "Attempted to load %s decl '%s' from game thread!", GetDeclNameFromType( type ), name );
		}
#endif
		// Recursive media references must not touch a declaration being parsed.
		decl->referencedThisLevel = true;
		decl->ParseLocal();

		// SRS - set non-purgeable flag only after ParseLocal(), don't reset if declState is parsed or defaulted
		decl->parsedOutsideLevelLoad = !insideLevelLoad;
	}

	// Mark before touching: skins, materials and alternate sounds may form cycles.
	if( decl_keepInWorld.GetInteger() && retainedParsed && !decl->referencedThisLevel )
	{
		decl->referencedThisLevel = true;
		decl->self->TouchMedia();
	}
	// mark it as referenced
	decl->referencedThisLevel = true;
	decl->everReferenced = true;

	return decl->self;
}

/*
===============
idDeclManagerLocal::FindDeclWithoutParsing
===============
*/
const idDecl* idDeclManagerLocal::FindDeclWithoutParsing( declType_t type, const char* name, bool makeDefault )
{
	idDeclLocal* decl;
	decl = FindTypeWithoutParsing( type, name, makeDefault );
	if( decl )
	{
		return decl->self;
	}
	return NULL;
}

/*
===============
idDeclManagerLocal::ReloadFile
===============
*/
void idDeclManagerLocal::ReloadFile( const char* filename, bool force )
{
	for( int i = 0; i < loadedFiles.Num(); i++ )
	{
		if( !loadedFiles[i]->fileName.Icmp( filename ) )
		{
			checksum ^= loadedFiles[i]->checksum;
			loadedFiles[i]->Reload( force );
			checksum ^= loadedFiles[i]->checksum;
		}
	}
	FlushDeferredDeclReparse();
}

/*
===================
idDeclManagerLocal::GetNumDecls
===================
*/
int idDeclManagerLocal::GetNumDecls( declType_t type )
{
	int typeIndex = ( int )type;

	if( typeIndex < 0 || typeIndex >= declTypes.Num() || declTypes[typeIndex] == NULL )
	{
		common->FatalError( "idDeclManager::GetNumDecls: bad type: %i", typeIndex );
		return 0;
	}
	return linearLists[ typeIndex ].Num();
}

/*
===================
idDeclManagerLocal::DeclByIndex
===================
*/
const idDecl* idDeclManagerLocal::DeclByIndex( declType_t type, int index, bool forceParse )
{
	int typeIndex = ( int )type;

	if( typeIndex < 0 || typeIndex >= declTypes.Num() || declTypes[typeIndex] == NULL )
	{
		common->FatalError( "idDeclManager::DeclByIndex: bad type: %i", typeIndex );
		return NULL;
	}
	if( index < 0 || index >= linearLists[ typeIndex ].Num() )
	{
		common->Error( "idDeclManager::DeclByIndex: out of range" );
	}
	idDeclLocal* decl = linearLists[ typeIndex ][ index ];

	decl->AllocateSelf();

	if( forceParse && decl->declState == DS_UNPARSED )
	{
		decl->ParseLocal();
	}

	return decl->self;
}

/*
===================
idDeclManagerLocal::GetDeclNameByIndex
===================
*/
const char* idDeclManagerLocal::GetDeclNameByIndex( declType_t type, int index ) const
{
	const int typeIndex = ( int )type;
	if( typeIndex < 0 || typeIndex >= DECL_MAX_TYPES || typeIndex >= declTypes.Num() || declTypes[ typeIndex ] == NULL )
	{
		return NULL;
	}
	if( index < 0 || index >= linearLists[ typeIndex ].Num() )
	{
		return NULL;
	}
	const idDeclLocal* decl = linearLists[ typeIndex ][ index ];
	return ( decl != NULL ) ? decl->name.c_str() : NULL;
}

#if defined( USE_SOUND_MIXER )
/*
===================
idDeclManagerLocal::CopySoundNames
===================
*/
int idDeclManagerLocal::CopySoundNames( idList<idStr>& names )
{
	int count = linearLists[ DECL_SOUND ].Num();

	names.Clear();
	for( int i = 0; i < count; i++ )
	{
		names.Append( linearLists[ DECL_SOUND ][ i ]->name );
	}
	return names.Num();
}

/*
===================
idDeclManagerLocal::CheckSoundNames_f
===================
*/
void idDeclManagerLocal::CheckSoundNames_f( const idCmdArgs& args )
{
	bool wrongMode = ( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "wrong" ) == 0 );
	idList<idStr> names;
	int count = declManagerLocal.GetNumDecls( DECL_SOUND );
	int wrappersBefore = 0;
	int parsedBefore = 0;
	int wrappersAfter = 0;
	int parsedAfter = 0;

	for( int i = 0; i < count; i++ )
	{
		idDeclLocal* decl = declManagerLocal.linearLists[ DECL_SOUND ][ i ];
		if( decl->self != NULL )
		{
			wrappersBefore++;
		}
		if( decl->declState != DS_UNPARSED )
		{
			parsedBefore++;
		}
	}

	if( wrongMode )
	{
		//puncho - DLE1 (R-DLE-1): planted fault - the default forceParse in DeclByIndex parses every entry
		for( int i = 0; i < count; i++ )
		{
			names.Append( declManagerLocal.DeclByIndex( DECL_SOUND, i )->GetName() );
		}
	}
	else
	{
		declManagerLocal.CopySoundNames( names );
	}

	for( int i = 0; i < count; i++ )
	{
		idDeclLocal* decl = declManagerLocal.linearLists[ DECL_SOUND ][ i ];
		if( decl->self != NULL )
		{
			wrappersAfter++;
		}
		if( decl->declState != DS_UNPARSED )
		{
			parsedAfter++;
		}
	}

	int firstMismatch = -1;
	for( int i = 0; i < count; i++ )
	{
		if( i >= names.Num() || idStr::Cmp( declManagerLocal.linearLists[ DECL_SOUND ][ i ]->name.c_str(), names[ i ].c_str() ) != 0 )
		{
			firstMismatch = i;
			break;
		}
	}

	bool pass = ( names.Num() == count ) && ( firstMismatch == -1 ) && ( wrappersBefore == wrappersAfter ) && ( parsedBefore == parsedAfter );
	if( wrongMode )
	{
		common->Printf( "dle_checkNames wrong: %i names of %i; wrappers %i -> %i; parsed %i -> %i; first mismatch %i: %s\n", names.Num(), count, wrappersBefore, wrappersAfter, parsedBefore, parsedAfter, firstMismatch, pass ? "PASS" : "FAIL" );
	}
	else
	{
		common->Printf( "dle_checkNames: %i names of %i; wrappers %i -> %i; parsed %i -> %i; first mismatch %i: %s\n", names.Num(), count, wrappersBefore, wrappersAfter, parsedBefore, parsedAfter, firstMismatch, pass ? "PASS" : "FAIL" );
	}
}
#endif

/*
===================
idDeclManagerLocal::ListType

list*
Lists decls currently referenced

list* ever
Lists decls that have been referenced at least once since app launched

list* all
Lists every decl declared, even if it hasn't been referenced or parsed

FIXME: alphabetized, wildcards?
===================
*/
void idDeclManagerLocal::ListType( const idCmdArgs& args, declType_t type )
{
	bool all, ever;

	if( !idStr::Icmp( args.Argv( 1 ), "all" ) )
	{
		all = true;
	}
	else
	{
		all = false;
	}
	if( !idStr::Icmp( args.Argv( 1 ), "ever" ) )
	{
		ever = true;
	}
	else
	{
		ever = false;
	}

	common->Printf( "--------------------\n" );
	int printed = 0;
	int	count = linearLists[( int )type ].Num();
	for( int i = 0 ; i < count ; i++ )
	{
		idDeclLocal* decl = linearLists[( int )type ][ i ];

		if( !all && decl->declState == DS_UNPARSED )
		{
			continue;
		}

		if( !all && !ever && !decl->referencedThisLevel )
		{
			continue;
		}

		if( decl->parsedOutsideLevelLoad )
		{
			common->Printf( "!" );
		}
		else if( decl->referencedThisLevel )
		{
			common->Printf( "*" );
		}
		else if( decl->everReferenced )
		{
			common->Printf( "." );
		}
		else
		{
			common->Printf( " " );
		}
		if( decl->declState == DS_DEFAULTED )
		{
			common->Printf( "D" );
		}
		else
		{
			common->Printf( " " );
		}
		common->Printf( "%4i: ", decl->index );
		printed++;
		if( decl->declState == DS_UNPARSED )
		{
			// doesn't have any type specific data yet
			common->Printf( "%s\n", decl->GetName() );
		}
		else
		{
			decl->self->List();
		}
	}

	common->Printf( "--------------------\n" );
	common->Printf( "%i of %i %s\n", printed, count, declTypes[type]->typeName.c_str() );
}

/*
===================
idDeclManagerLocal::PrintType
===================
*/
void idDeclManagerLocal::PrintType( const idCmdArgs& args, declType_t type )
{
	// individual decl types may use additional command parameters
	if( args.Argc() < 2 )
	{
		common->Printf( "USAGE: Print<decl type> <decl name> [type specific parms]\n" );
		return;
	}

	// look it up, skipping the public path so it won't parse or reference
	idDeclLocal* decl = FindTypeWithoutParsing( type, args.Argv( 1 ), false );
	if( !decl )
	{
		common->Printf( "%s '%s' not found.\n", declTypes[ type ]->typeName.c_str(), args.Argv( 1 ) );
		return;
	}

	// print information common to all decls
	common->Printf( "%s %s:\n", declTypes[ type ]->typeName.c_str(), decl->name.c_str() );
	common->Printf( "source: %s:%i\n", decl->sourceFile->fileName.c_str(), decl->sourceLine );
	common->Printf( "----------\n" );
	if( decl->textSource != NULL )
	{
		char* declText = ( char* )_alloca( decl->textLength + 1 );
		decl->GetText( declText );
		common->Printf( "%s\n", declText );
	}
	else
	{
		common->Printf( "NO SOURCE\n" );
	}
	common->Printf( "----------\n" );
	switch( decl->declState )
	{
		case DS_UNPARSED:
			common->Printf( "Unparsed.\n" );
			break;
		case DS_DEFAULTED:
			common->Printf( "<DEFAULTED>\n" );
			break;
		case DS_PARSED:
			common->Printf( "Parsed.\n" );
			break;
	}

	if( decl->referencedThisLevel )
	{
		common->Printf( "Currently referenced this level.\n" );
	}
	else if( decl->everReferenced )
	{
		common->Printf( "Referenced in a previous level.\n" );
	}
	else
	{
		common->Printf( "Never referenced.\n" );
	}

	// allow type-specific data to be printed
	if( decl->self != NULL )
	{
		decl->self->Print();
	}
}

/*
===================
idDeclManagerLocal::CreateNewDecl
===================
*/
idDecl* idDeclManagerLocal::CreateNewDecl( declType_t type, const char* name, const char* _fileName )
{
	int typeIndex = ( int )type;
	int i, hash;

	if( typeIndex < 0 || typeIndex >= declTypes.Num() || declTypes[typeIndex] == NULL || typeIndex >= DECL_MAX_TYPES )
	{
		common->FatalError( "idDeclManager::CreateNewDecl: bad type: %i", typeIndex );
		return NULL;
	}

	char  canonicalName[MAX_STRING_CHARS];

	MakeNameCanonical( name, canonicalName, sizeof( canonicalName ) );

	idStr fileName = _fileName;
	fileName.BackSlashesToSlashes();

	// see if it already exists
	hash = hashTables[typeIndex].GenerateKey( canonicalName, false );
	for( i = hashTables[typeIndex].First( hash ); i >= 0; i = hashTables[typeIndex].Next( i ) )
	{
		if( linearLists[typeIndex][i]->name.Icmp( canonicalName ) == 0 )
		{
			linearLists[typeIndex][i]->AllocateSelf();
			return linearLists[typeIndex][i]->self;
		}
	}

	idDeclFile* sourceFile;

	// find existing source file or create a new one
	for( i = 0; i < loadedFiles.Num(); i++ )
	{
		if( loadedFiles[i]->fileName.Icmp( fileName ) == 0 )
		{
			break;
		}
	}
	if( i < loadedFiles.Num() )
	{
		sourceFile = loadedFiles[i];
	}
	else
	{
		sourceFile = new( TAG_DECL ) idDeclFile( fileName, type );
		sourceFile->layer = fileSystem->GetWriteLayer();	//puncho - MP-A5 (K23): a new file is written to gameFolder
		loadedFiles.Append( sourceFile );
	}

	idDeclLocal* decl = new( TAG_DECL ) idDeclLocal;
	decl->name = canonicalName;
	decl->type = type;
	decl->declState = DS_UNPARSED;
	decl->definedLayer = sourceFile->layer;	//puncho - MP-A5 (K44)
	decl->AllocateSelf();
	idStr header = declTypes[typeIndex]->typeName;
	idStr defaultText = decl->self->DefaultDefinition();


	int size = header.Length() + 1 + idStr::Length( canonicalName ) + 1 + defaultText.Length();
	char* declText = ( char* ) _alloca( size + 1 );

	memcpy( declText, header, header.Length() );
	declText[header.Length()] = ' ';
	memcpy( declText + header.Length() + 1, canonicalName, idStr::Length( canonicalName ) );
	declText[header.Length() + 1 + idStr::Length( canonicalName )] = ' ';
	memcpy( declText + header.Length() + 1 + idStr::Length( canonicalName ) + 1, defaultText, defaultText.Length() + 1 );

	decl->SetTextLocal( declText, size );
	decl->sourceFile = sourceFile;
	decl->sourceTextOffset = sourceFile->fileSize;
	decl->sourceTextLength = 0;
	decl->sourceLine = sourceFile->numLines;

	decl->ParseLocal();

	// add this decl to the source file list
	decl->nextInFile = sourceFile->decls;
	sourceFile->decls = decl;

	// add it to the hash table and linear list
	decl->index = linearLists[typeIndex].Num();
	hashTables[typeIndex].Add( hash, linearLists[typeIndex].Append( decl ) );

	return decl->self;
}

/*
===============
idDeclManagerLocal::RenameDecl
===============
*/
bool idDeclManagerLocal::RenameDecl( declType_t type, const char* oldName, const char* newName )
{

	char canonicalOldName[MAX_STRING_CHARS];
	MakeNameCanonical( oldName, canonicalOldName, sizeof( canonicalOldName ) );

	char canonicalNewName[MAX_STRING_CHARS];
	MakeNameCanonical( newName, canonicalNewName, sizeof( canonicalNewName ) );

	idDeclLocal*	decl = NULL;

	// make sure it already exists
	int typeIndex = ( int )type;
	int i, hash;
	hash = hashTables[typeIndex].GenerateKey( canonicalOldName, false );
	for( i = hashTables[typeIndex].First( hash ); i >= 0; i = hashTables[typeIndex].Next( i ) )
	{
		if( linearLists[typeIndex][i]->name.Icmp( canonicalOldName ) == 0 )
		{
			decl = linearLists[typeIndex][i];
			break;
		}
	}
	if( !decl )
	{
		return false;
	}

	//if ( !hashTables[(int)type].Get( canonicalOldName, &declPtr ) )
	//	return false;

	//decl = *declPtr;

	//Change the name
	decl->name = canonicalNewName;


	// add it to the hash table
	//hashTables[(int)decl->type].Set( decl->name, decl );
	int newhash = hashTables[typeIndex].GenerateKey( canonicalNewName, false );
	hashTables[typeIndex].Add( newhash, decl->index );

	//Remove the old hash item
	hashTables[typeIndex].Remove( hash, decl->index );

	return true;
}

/*
===================
idDeclManagerLocal::MediaPrint

This is just used to nicely indent media caching prints
===================
*/
void idDeclManagerLocal::MediaPrint( const char* fmt, ... )
{
	if( !decl_show.GetInteger() )
	{
		return;
	}
	for( int i = 0 ; i < indent ; i++ )
	{
		common->Printf( "    " );
	}
	va_list		argptr;
	char		buffer[1024];
	va_start( argptr, fmt );
	idStr::vsnPrintf( buffer, sizeof( buffer ), fmt, argptr );
	va_end( argptr );
	buffer[sizeof( buffer ) - 1] = '\0';

	common->Printf( "%s", buffer );
}

/*
===================
idDeclManagerLocal::WritePrecacheCommands
===================
*/
void idDeclManagerLocal::WritePrecacheCommands( idFile* f )
{
	for( int i = 0; i < declTypes.Num(); i++ )
	{
		int num;

		if( declTypes[i] == NULL )
		{
			continue;
		}

		num = linearLists[i].Num();

		for( int j = 0 ; j < num ; j++ )
		{
			idDeclLocal* decl = linearLists[i][j];

			if( !decl->referencedThisLevel )
			{
				continue;
			}

			char	str[1024];
			idStr::snPrintf( str, sizeof( str ), "touch %s %s\n", declTypes[i]->typeName.c_str(), decl->GetName() );
			common->Printf( "%s", str );
			f->Printf( "%s", str );
		}
	}
}

/********************************************************************/

const idMaterial* idDeclManagerLocal::FindMaterial( const char* name, bool makeDefault )
{
	return static_cast<const idMaterial*>( FindType( DECL_MATERIAL, name, makeDefault ) );
}

const idMaterial* idDeclManagerLocal::MaterialByIndex( int index, bool forceParse )
{
	return static_cast<const idMaterial*>( DeclByIndex( DECL_MATERIAL, index, forceParse ) );
}

/********************************************************************/

const idDeclSkin* idDeclManagerLocal::FindSkin( const char* name, bool makeDefault )
{
	return static_cast<const idDeclSkin*>( FindType( DECL_SKIN, name, makeDefault ) );
}

const idDeclSkin* idDeclManagerLocal::SkinByIndex( int index, bool forceParse )
{
	return static_cast<const idDeclSkin*>( DeclByIndex( DECL_SKIN, index, forceParse ) );
}

#if !defined( DMAP )

/********************************************************************/

const idSoundShader* idDeclManagerLocal::FindSound( const char* name, bool makeDefault )
{
	return static_cast<const idSoundShader*>( FindType( DECL_SOUND, name, makeDefault ) );
}

const idSoundShader* idDeclManagerLocal::SoundByIndex( int index, bool forceParse )
{
	return static_cast<const idSoundShader*>( DeclByIndex( DECL_SOUND, index, forceParse ) );
}

const idDeclElement* idDeclManagerLocal::FindElement( const char* name, bool makeDefault )
{
	return static_cast<const idDeclElement*>( FindType( DECL_ELEMENT, name, makeDefault ) );
}

const idDeclReaction* idDeclManagerLocal::FindReaction( const char* name, bool makeDefault )
{
	return static_cast<const idDeclReaction*>( FindType( DECL_REACTION, name, makeDefault ) );
}

#endif

/*
===================
idDeclManagerLocal::Touch
===================
*/
void idDeclManagerLocal::Touch( const idDecl* decl )
{

	if( decl->base->GetState() ==  DS_UNPARSED )
	{
		// This should parse the decl as well.
		FindType( decl->GetType(), decl->GetName() );
	}
}

/*
===================
idDeclManagerLocal::MakeNameCanonical
===================
*/
void idDeclManagerLocal::MakeNameCanonical( const char* name, char* result, int maxLength )
{
	int i, lastDot;

	lastDot = -1;
	for( i = 0; i < maxLength && name[i] != '\0'; i++ )
	{
		int c = name[i];
		if( c == '\\' )
		{
			result[i] = '/';
		}
		else if( c == '.' )
		{
			lastDot = i;
			result[i] = c;
		}
		else
		{
			result[i] = idStr::ToLower( c );
		}
	}
	if( lastDot != -1 )
	{
		result[lastDot] = '\0';
	}
	else
	{
		result[i] = '\0';
	}
}

/*
================
idDeclManagerLocal::ListDecls_f
================
*/
void idDeclManagerLocal::ListDecls_f( const idCmdArgs& args )
{
	int		i, j;
	int		totalDecls = 0;
	int		totalText = 0;
	int		totalStructs = 0;

	for( i = 0; i < declManagerLocal.declTypes.Num(); i++ )
	{
		int size, num;

		if( declManagerLocal.declTypes[i] == NULL )
		{
			continue;
		}

		num = declManagerLocal.linearLists[i].Num();
		totalDecls += num;

		size = 0;
		for( j = 0; j < num; j++ )
		{
			size += declManagerLocal.linearLists[i][j]->Size();
			if( declManagerLocal.linearLists[i][j]->self != NULL )
			{
				size += declManagerLocal.linearLists[i][j]->self->Size();
			}
		}
		totalStructs += size;

		common->Printf( "%4ik %4i %s\n", size >> 10, num, declManagerLocal.declTypes[i]->typeName.c_str() );
	}

	for( i = 0 ; i < declManagerLocal.loadedFiles.Num() ; i++ )
	{
		idDeclFile*	df = declManagerLocal.loadedFiles[i];
		totalText += df->fileSize;
	}

	common->Printf( "%i total decls is %i decl files\n", totalDecls, declManagerLocal.loadedFiles.Num() );
	common->Printf( "%iKB in text, %iKB in structures\n", totalText >> 10, totalStructs >> 10 );
}

//puncho start - MP-A5 (K22, K23, K44)
/*
===================
idDeclManagerLocal::AddConflict

One entry per decl and losing file, so a file parsed again replaces its entry instead of appending a second one
===================
*/
void idDeclManagerLocal::AddConflict( const idDeclLocal* decl, const char* loserFile, int loserLine, int loserLayer )
{
	for( int i = 0; i < conflicts.Num(); i++ )
	{
		if( conflicts[i].type == decl->type && conflicts[i].index == decl->index && conflicts[i].loserFile.Icmp( loserFile ) == 0 )
		{
			conflicts.RemoveIndex( i );
			break;
		}
	}
	declConflict_t& conflict = conflicts.Alloc();
	conflict.type = decl->type;
	conflict.index = decl->index;
	conflict.loserFile = loserFile;
	conflict.loserLine = loserLine;
	conflict.loserLayer = loserLayer;
}

/*
===================
idDeclManagerLocal::RemoveConflicts

A file about to be parsed again finds its losing definitions again
===================
*/
void idDeclManagerLocal::RemoveConflicts( const char* loserFile )
{
	for( int i = conflicts.Num() - 1; i >= 0; i-- )
	{
		if( conflicts[i].loserFile.Icmp( loserFile ) == 0 )
		{
			conflicts.RemoveIndex( i );
		}
	}
}

/*
===================
idDeclManagerLocal::PrintConflicts

The decl conflict report: every decl defined in more than one file, the winner first. A higher layer takes a decl over
and keeps its index (K22); inside one layer the first definition wins. listModConflicts is the per-file view and prints
the layers' limits (K24).
===================
*/
void idDeclManagerLocal::PrintConflicts() const
{
	common->Printf( "%d decl conflicts (a decl defined in more than one file; the first file named wins):\n", conflicts.Num() );
	for( int i = 0; i < conflicts.Num(); i++ )
	{
		const declConflict_t& conflict = conflicts[i];
		const idDeclLocal* decl = linearLists[conflict.type][conflict.index];
		const int winnerLayer = decl->sourceFile->layer;
		common->Printf( "  %s '%s': %s %s:%d over %s %s:%d\n", declTypes[conflict.type]->typeName.c_str(), decl->name.c_str(),
						( winnerLayer >= 0 ) ? fileSystem->GetLayerName( winnerLayer ) : "implicit", decl->sourceFile->fileName.c_str(), decl->sourceLine,
						( conflict.loserLayer >= 0 ) ? fileSystem->GetLayerName( conflict.loserLayer ) : "implicit", conflict.loserFile.c_str(), conflict.loserLine );
	}
}

/*
===================
idDeclManagerLocal::ListDeclConflicts_f
===================
*/
void idDeclManagerLocal::ListDeclConflicts_f( const idCmdArgs& args )
{
	declManagerLocal.PrintConflicts();
}

/*
===================
idDeclManagerLocal::FinishDeclRegistration

The save header (K44), computed once the game has registered its folders, over explicit entityDefs only: per layer,
the count and a CRC of the entityDef names that layer first defines, in index order, beside the mod list. An override
defines nothing new and a text edit names nothing new, so both keep a save loading; a new or removed entityDef shifts
the indices that saves store raw (entityDefNumber, lastDamageDef), so it changes the header and the save is refused by
name. No other decl type's index reaches a save (P1-M1), so a new material, sound or skin keeps every save loading.
===================
*/
void idDeclManagerLocal::FinishDeclRegistration()
{
	const int numLayers = fileSystem->GetNumLayers();

	layerModList.Clear();
	layerDigests.Clear();
	idStrList mods;
	fileSystem->GetModList( mods );
	for( int i = 0; i < mods.Num(); i++ )
	{
		layerModList += ( i > 0 ) ? "," : "";
		layerModList += mods[i];
	}

	const declType_t type = DECL_ENTITYDEF;	//puncho - P1-M1: the one type whose indices saves store raw
	int counts[ MAX_MOD_LAYERS + 1 ];
	unsigned int crcs[ MAX_MOD_LAYERS + 1 ];
	for( int layer = 0; layer < numLayers; layer++ )
	{
		counts[layer] = 0;
		CRC32_InitChecksum( crcs[layer] );
	}
	for( int i = 0; i < linearLists[type].Num(); i++ )
	{
		const idDeclLocal* decl = linearLists[type][i];
		if( decl->sourceFile == &implicitDecls || decl->definedLayer < 0 || decl->definedLayer >= numLayers )
		{
			continue;
		}
		counts[decl->definedLayer]++;
		CRC32_UpdateChecksum( crcs[decl->definedLayer], decl->name.c_str(), decl->name.Length() + 1 );
	}
	for( int layer = 0; layer < numLayers; layer++ )
	{
		if( counts[layer] > 0 )
		{
			layerDeclDigest_t& digest = layerDigests.Alloc();
			digest.layer = layer;
			digest.type = type;
			digest.count = counts[layer];
			digest.crc = crcs[layer];
			CRC32_FinishChecksum( digest.crc );
		}
	}

	if( conflicts.Num() > 0 )
	{
		PrintConflicts();
	}
}

/*
===================
idDeclManagerLocal::GetLayerSaveHeader
===================
*/
void idDeclManagerLocal::GetLayerSaveHeader( idDict& header ) const
{
	header.Set( "modList", layerModList );
	for( int i = 0; i < layerDigests.Num(); i++ )
	{
		const layerDeclDigest_t& digest = layerDigests[i];
		header.Set( va( "layerDecls_%d_%s", digest.layer, declTypes[digest.type]->typeName.c_str() ), va( "%d %08x", digest.count, digest.crc ) );
	}
}
//puncho end

/*
===================
idDeclManagerLocal::ReloadDecls_f

Reload will not find any new files created in the directories, it
will only reload existing files.

A reload will never cause anything to be purged.
===================
*/
void idDeclManagerLocal::ReloadDecls_f( const idCmdArgs& args )
{
	bool	force;

	if( !idStr::Icmp( args.Argv( 1 ), "all" ) )
	{
		force = true;
		common->Printf( "reloading all decl files:\n" );
	}
	else
	{
		force = false;
		common->Printf( "reloading changed decl files:\n" );
	}

	declManagerLocal.Reload( force );
}

/*
===================
idDeclManagerLocal::TouchDecl_f
===================
*/
void idDeclManagerLocal::TouchDecl_f( const idCmdArgs& args )
{
	int	i;

	if( args.Argc() != 3 )
	{
		common->Printf( "usage: touch <type> <name>\n" );
		common->Printf( "valid types: " );
		for( int i = 0 ; i < declManagerLocal.declTypes.Num() ; i++ )
		{
			if( declManagerLocal.declTypes[i] )
			{
				common->Printf( "%s ", declManagerLocal.declTypes[i]->typeName.c_str() );
			}
		}
		common->Printf( "\n" );
		return;
	}

	for( i = 0; i < declManagerLocal.declTypes.Num(); i++ )
	{
		if( declManagerLocal.declTypes[i] && declManagerLocal.declTypes[i]->typeName.Icmp( args.Argv( 1 ) ) == 0 )
		{
			break;
		}
	}
	if( i >= declManagerLocal.declTypes.Num() )
	{
		common->Printf( "unknown decl type '%s'\n", args.Argv( 1 ) );
		return;
	}

	const idDecl* decl = declManagerLocal.FindType( ( declType_t )i, args.Argv( 2 ), false );
	if( !decl )
	{
		common->Printf( "%s '%s' not found\n", declManagerLocal.declTypes[i]->typeName.c_str(), args.Argv( 2 ) );
	}
}

/*
===================
idDeclManagerLocal::FindTypeWithoutParsing

This finds or creats the decl, but does not cause a parse.  This is only used internally.
===================
*/
idDeclLocal* idDeclManagerLocal::FindTypeWithoutParsing( declType_t type, const char* name, bool makeDefault )
{
	int typeIndex = ( int )type;
	int i, hash;

	if( typeIndex < 0 || typeIndex >= declTypes.Num() || declTypes[typeIndex] == NULL || typeIndex >= DECL_MAX_TYPES )
	{
		common->FatalError( "idDeclManager::FindTypeWithoutParsing: bad type: %i", typeIndex );
		return NULL;
	}

	char canonicalName[MAX_STRING_CHARS];

	MakeNameCanonical( name, canonicalName, sizeof( canonicalName ) );

	// see if it already exists
	hash = hashTables[typeIndex].GenerateKey( canonicalName, false );
	for( i = hashTables[typeIndex].First( hash ); i >= 0; i = hashTables[typeIndex].Next( i ) )
	{
		if( linearLists[typeIndex][i]->name.Icmp( canonicalName ) == 0 )
		{
			// only print these when decl_show is set to 2, because it can be a lot of clutter
			if( decl_show.GetInteger() > 1 )
			{
				MediaPrint( "referencing %s %s\n", declTypes[ type ]->typeName.c_str(), name );
			}
			return linearLists[typeIndex][i];
		}
	}

	if( !makeDefault )
	{
		return NULL;
	}

	idDeclLocal* decl = new( TAG_DECL ) idDeclLocal;
	decl->self = NULL;
	decl->name = canonicalName;
	decl->type = type;
	decl->declState = DS_UNPARSED;
	decl->textSource = NULL;
	decl->textLength = 0;
	decl->sourceFile = &implicitDecls;
	decl->referencedThisLevel = false;
	decl->everReferenced = false;
	// SRS - initialize to false, otherwise all decls will be set to non-purgeable during Init()
	decl->parsedOutsideLevelLoad = false;	// !insideLevelLoad;

	// add it to the linear list and hash table
	decl->index = linearLists[typeIndex].Num();
	hashTables[typeIndex].Add( hash, linearLists[typeIndex].Append( decl ) );

	return decl;
}

/*
=================
idDeclManagerLocal::ConvertPDAsToStrings
=================
*/
void idDeclManagerLocal::ConvertPDAsToStrings( const idCmdArgs& args )
{

	idStr pdaStringsFileName = "temppdas/pdas.lang";
	idFileLocal file( fileSystem->OpenFileWrite( pdaStringsFileName ) );

	if( file == NULL )
	{
		idLib::Printf( "Failed to Convert PDA data to Strings.\n" );
	}

	int totalEmailCount = 0;
	int totalAudioCount = 0;
	int totalVideoCount = 0;
	idStr headEnd = "\t\"#str_%s_";
	idStr tailEnd = "\"\t\"%s\"\n";
	idStr temp;

	int count = linearLists[ DECL_PDA ].Num();
	for( int i = 0; i < count; i++ )
	{
		const idDeclPDA* decl = static_cast< const idDeclPDA* >( FindType( DECL_PDA, linearLists[ DECL_PDA ][ i ]->GetName(), false ) );

		idStr pdaBaseStrId = va( headEnd.c_str(), decl->GetName() );

		temp = va( "\n\n//////// %s PDA ////////////\n", decl->GetName() );
		file->Write( temp, temp.Length() );

		idStr pdaBase = pdaBaseStrId + "pda_%s" + tailEnd;
		// Pda Name
		temp = va( pdaBase.c_str(), "name", decl->GetPdaName() );
		file->Write( temp, temp.Length() );
		// Full Name
		temp = va( pdaBase.c_str(), "fullname", decl->GetFullName() );
		file->Write( temp, temp.Length() );
		// ID
		temp = va( pdaBase.c_str(), "id", decl->GetID() );
		file->Write( temp, temp.Length() );
		// Post
		temp = va( pdaBase.c_str(), "post", decl->GetPost() );
		file->Write( temp, temp.Length() );
		// Title
		temp = va( pdaBase.c_str(), "title", decl->GetTitle() );
		file->Write( temp, temp.Length() );
		// Security
		temp = va( pdaBase.c_str(), "security", decl->GetSecurity() );
		file->Write( temp, temp.Length() );

		int emailCount = decl->GetNumEmails();
		for( int emailIter = 0; emailIter < emailCount; emailIter++ )
		{
			const idDeclEmail* email = decl->GetEmailByIndex( emailIter );

			idStr emailBaseStrId = va( headEnd.c_str(), email->GetName() );
			idStr emailBase = emailBaseStrId + "email_%s" + tailEnd;

			file->Write( "\t//Email\n", 9 );
			// Date
			temp = va( emailBase, "date", email->GetDate() );
			file->Write( temp, temp.Length() );
			// To
			temp = va( emailBase, "to", email->GetTo() );
			file->Write( temp, temp.Length() );
			// From
			temp = va( emailBase, "from", email->GetFrom() );
			file->Write( temp, temp.Length() );
			// Subject
			temp = va( emailBase, "subject", email->GetSubject() );
			file->Write( temp, temp.Length() );
			// Body
			idStr body = email->GetBody();
			body.Replace( "\n", "\\n" );
			temp = va( emailBase, "text", body.c_str() );
			file->Write( temp, temp.Length() );

			totalEmailCount++;
		}

		int audioCount = decl->GetNumAudios();
		for( int audioIter = 0; audioIter < audioCount; audioIter++ )
		{
			const idDeclAudio* audio = decl->GetAudioByIndex( audioIter );

			idStr audioBaseStrId = va( headEnd.c_str(), audio->GetName() );
			idStr audioBase = audioBaseStrId + "audio_%s" + tailEnd;

			file->Write( "\t//Audio\n", 9 );
			// Name
			temp = va( audioBase, "name", audio->GetAudioName() );
			file->Write( temp, temp.Length() );
			// Info
			idStr info = audio->GetInfo();
			info.Replace( "\n", "\\n" );
			temp = va( audioBase, "info", info.c_str() );
			file->Write( temp, temp.Length() );

			totalAudioCount++;
		}
	}

	int infoEmailCount = linearLists[ DECL_EMAIL ].Num();
	if( infoEmailCount > 0 )
	{
		temp = "\n\n//////// PDA Info Emails ////////////\n";
		file->Write( temp, temp.Length() );
	}
	for( int i = 0; i < infoEmailCount; i++ )
	{
		const idDeclEmail* email = static_cast< const idDeclEmail* >( FindType( DECL_EMAIL, linearLists[ DECL_EMAIL ][ i ]->GetName(), false ) );

		idStr filename = email->base->GetFileName();
		if( filename.Icmp( "newpdas/info_emails.pda" ) != 0 )
		{
			continue;
		}

		idStr emailBaseStrId = va( "\t\"#str_%s_", email->GetName() );
		idStr emailBase = emailBaseStrId + "email_%s" + tailEnd;

		file->Write( "\t//Email\n", 9 );

		// Date
		temp = va( emailBase, "date", email->GetDate() );
		file->Write( temp, temp.Length() );
		// To
		temp = va( emailBase, "to", email->GetTo() );
		file->Write( temp, temp.Length() );
		// From
		temp = va( emailBase, "from", email->GetFrom() );
		file->Write( temp, temp.Length() );
		// Subject
		temp = va( emailBase, "subject", email->GetSubject() );
		file->Write( temp, temp.Length() );
		// Body
		idStr body = email->GetBody();
		body.Replace( "\n", "\\n" );
		temp = va( emailBase, "text", body.c_str() );
		file->Write( temp, temp.Length() );

		totalEmailCount++;
	}

	int videoCount = linearLists[ DECL_VIDEO ].Num();
	if( videoCount > 0 )
	{
		temp = "\n\n//////// PDA Videos ////////////\n";
		file->Write( temp, temp.Length() );
	}
	for( int i = 0; i < videoCount; i++ )
	{
		const idDeclVideo* video = static_cast< const idDeclVideo* >( FindType( DECL_VIDEO, linearLists[ DECL_VIDEO ][ i ]->GetName(), false ) );

		idStr videoBaseStrId = va( "\t\"#str_%s_", video->GetName() );
		idStr videoBase = videoBaseStrId + "video_%s" + tailEnd;

		file->Write( "\t//Video\n", 9 );

		// Name
		temp = va( videoBase, "name", video->GetVideoName() );
		file->Write( temp, temp.Length() );
		// Info
		idStr info = video->GetInfo();
		info.Replace( "\n", "\\n" );
		temp = va( videoBase, "info", info.c_str() );
		file->Write( temp, temp.Length() );

		totalVideoCount++;
	}

	file->Flush();

	idLib::Printf( "\nData written to %s\n", pdaStringsFileName.c_str() );
	idLib::Printf( "----------------------------\n" );
	idLib::Printf( "Wrote %d PDAs.\n", count );
	idLib::Printf( "Wrote %d Emails.\n", totalEmailCount );
	idLib::Printf( "Wrote %d Audio Records.\n", totalAudioCount );
	idLib::Printf( "Wrote %d Video Records.\n", totalVideoCount );
	idLib::Printf( "Please copy the results into the appropriate .lang file.\n" );
}

//puncho start - content check: implicit decls by index
/*
===================
idDeclManagerLocal::GetImplicitDeclBits

The bits grow with the decl list: each decl appended since the last call takes one bit, read from its file, so the
network's test for an implicit decl is one bit, with no AllocateSelf and no virtual call per decl. A decl is appended as
it is created, implicit or about to take its file's text; one implicit when first seen may later be defined by a file,
so a set bit only says "maybe"; a clear bit is final, since no decl is ever moved to the implicit list.
===================
*/
const unsigned int* idDeclManagerLocal::GetImplicitDeclBits( declType_t type, int& numDecls )
{
	const int typeIndex = ( int )type;
	const idList<idDeclLocal*, TAG_IDLIB_LIST_DECL>& decls = linearLists[typeIndex];
	idList<unsigned int, TAG_IDLIB_LIST_DECL>& bits = implicitBits[typeIndex];
	if( implicitBitsDecls[typeIndex] > decls.Num() )
	{
		// the lists were cleared by Shutdown: start over
		implicitBitsDecls[typeIndex] = 0;
		bits.Clear();
	}
	if( implicitBitsDecls[typeIndex] < decls.Num() )
	{
		const int oldWords = bits.Num();
		bits.SetNum( ( decls.Num() + 31 ) >> 5 );
		for( int w = oldWords; w < bits.Num(); w++ )
		{
			bits[w] = 0;
		}
		for( int i = implicitBitsDecls[typeIndex]; i < decls.Num(); i++ )
		{
			if( decls[i]->sourceFile == &implicitDecls )
			{
				bits[i >> 5] |= 1u << ( i & 31 );
			}
		}
		implicitBitsDecls[typeIndex] = decls.Num();
	}
	numDecls = implicitBitsDecls[typeIndex];
	return bits.Ptr();
}

/*
===================
idDeclManagerLocal::GetExplicitDeclRange

Read from each decl's file pointer, so no decl object is allocated (DeclByIndex would AllocateSelf every one)
===================
*/
void idDeclManagerLocal::GetExplicitDeclRange( declType_t type, int& numExplicit, int& explicitBound )
{
	const idList<idDeclLocal*, TAG_IDLIB_LIST_DECL>& decls = linearLists[( int )type];
	numExplicit = 0;
	explicitBound = 0;
	for( int i = 0; i < decls.Num(); i++ )
	{
		if( decls[i]->sourceFile != &implicitDecls )
		{
			numExplicit++;
			explicitBound = i + 1;
		}
	}
}
//puncho end
