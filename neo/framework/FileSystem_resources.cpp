/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2012-2024 Robert Beckebans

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

#include "FileSystem_local.h"

#if ENABLE_LEGACY_RESOURCES
bool FileExistsInAllManifests( const char* filename, idList< idFileManifest >& manifests )
{
	for( int i = 0; i < manifests.Num(); i++ )
	{
		if( strstr( manifests[ i ].GetManifestName(), "_startup" ) != NULL )
		{
			continue;
		}
		if( strstr( manifests[ i ].GetManifestName(), "_pc" ) != NULL )
		{
			continue;
		}
		if( manifests[ i ].FindFile( filename ) == -1 )
		{
			return false;
		}
	}
	return true;
}

bool FileExistsInAllPreloadManifests( const char* filename, idList< idPreloadManifest >& manifests )
{
	for( int i = 0; i < manifests.Num(); i++ )
	{
		if( strstr( manifests[ i ].GetManifestName(), "_startup" ) != NULL )
		{
			continue;
		}
		if( manifests[ i ].FindResource( filename ) == -1 )
		{
			return false;
		}
	}
	return true;
}

void RemoveFileFromAllManifests( const char* filename, idList< idFileManifest >& manifests )
{
	for( int i = 0; i < manifests.Num(); i++ )
	{
		if( strstr( manifests[ i ].GetManifestName(), "_startup" ) != NULL )
		{
			continue;
		}
		if( strstr( manifests[ i ].GetManifestName(), "_pc" ) != NULL )
		{
			continue;
		}
		manifests[ i ].RemoveAll( filename );
	}
}


/*
================
idFileSystemLocal::AddPerPlatformResources
================
*/
void idFileSystemLocal::AddRenderProgs( idStrList& files )
{
	idStrList work;

	// grab all the renderprogs
	idStr path = RelativePathToOSPath( "renderprogs/cgb", "fs_savepath" );
	ListOSFiles( path, "*.cgb", work );
	for( int i = 0; i < work.Num(); i++ )
	{
		files.Append( idStr( "renderprogs/cgb/" ) + work[i] );
	}

	path = RelativePathToOSPath( "renderprogs/hlsl", "fs_savepath" );
	ListOSFiles( path, "*.v360", work );
	for( int i = 0; i < work.Num(); i++ )
	{
		files.Append( idStr( "renderprogs/hlsl/" ) + work[i] );
	}
	ListOSFiles( path, "*.p360", work );
	for( int i = 0; i < work.Num(); i++ )
	{
		files.Append( idStr( "renderprogs/hlsl/" ) + work[i] );
	}

	path = RelativePathToOSPath( "renderprogs/gl", "fs_savepath" );
	ListOSFiles( path, "*.*", work );
	for( int i = 0; i < work.Num(); i++ )
	{
		files.Append( idStr( "renderprogs/gl/" ) + work[i] );
	}

}

/*
================
idFileSystemLocal::AddSoundResources
================
*/
void idFileSystemLocal::AddFonts( idStrList& files )
{
	// temp fix for getting idaudio files in
	idFileList* fl = ListFilesTree( "generated/images/newfonts", "*.bimage", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		files.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "newfonts", "*.dat", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		files.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );
}


const char* excludeExtensions[] =
{
	".idxma", ".idmsf", ".idwav", ".xma", ".msf", ".wav", ".resource"
};
const int numExcludeExtensions = sizeof( excludeExtensions ) / sizeof( excludeExtensions[ 0 ] );

bool IsExcludedFile( const idStr& resName )
{
	for( int k = 0; k < numExcludeExtensions; k++ )
	{
		if( resName.Find( excludeExtensions[ k ], false ) >= 0 )
		{
			return true;
		}
	}
	return false;
}
#endif

/*
================
idFileSystemLocal::IsBinaryModel
================
*/
bool idFileSystemLocal::IsBinaryModel( const idStr& resName ) const
{
	idStrStatic< 32 > ext;
	resName.ExtractFileExtension( ext );
	if( ( ext.Icmp( "base" ) == 0 ) || ( ext.Icmp( "blwo" ) == 0 ) || ( ext.Icmp( "bflt" ) == 0 ) || ( ext.Icmp( "bma" ) == 0 ) )
	{
		return true;
	}
	return false;
}

/*
================
idFileSystemLocal::IsSoundSample
================
*/
bool idFileSystemLocal::IsSoundSample( const idStr& resName ) const
{
	idStrStatic< 32 > ext;
	resName.ExtractFileExtension( ext );
	if( ( ext.Icmp( "idxma" ) == 0 ) || ( ext.Icmp( "idwav" ) == 0 ) || ( ext.Icmp( "idmsf" ) == 0 ) || ( ext.Icmp( "xma" ) == 0 ) || ( ext.Icmp( "wav" ) == 0 ) || ( ext.Icmp( "msf" ) == 0 ) || ( ext.Icmp( "msadpcm" ) == 0 ) )
	{
		return true;
	}
	return false;
}


#if ENABLE_LEGACY_RESOURCES
void idFileSystemLocal::BuildOrderedStartupContainer()
{
	idStrList orderedFiles( 1024 );

	idFileList* fl = ListFilesTree( "materials", "*.mtr", true );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "renderprogs", "*.v360", true );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "renderprogs", "*.p360", true );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "renderprogs", "*.cgb", true );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "renderprogs/gl", "*.*", true );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "skins", "*.skin", true );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "sound", "*.sndshd", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "def", "*.def", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "fx", "*.fx", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "particles", "*.prt", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "af", "*.af", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );
	fl = ListFilesTree( "newpdas", "*.pda", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	orderedFiles.Append( "script/doom_main.script" );
	orderedFiles.Append( "script/doom_defs.script" );
	orderedFiles.Append( "script/doom_defs.script" );
	orderedFiles.Append( "script/doom_events.script" );
	orderedFiles.Append( "script/doom_util.script" );
	orderedFiles.Append( "script/weapon_base.script" );
	orderedFiles.Append( "script/ai_base.script" );
	orderedFiles.Append( "script/weapon_fists.script" );
	orderedFiles.Append( "script/weapon_pistol.script" );
	orderedFiles.Append( "script/weapon_shotgun.script" );
	orderedFiles.Append( "script/weapon_machinegun.script" );
	orderedFiles.Append( "script/weapon_chaingun.script" );
	orderedFiles.Append( "script/weapon_handgrenade.script" );
	orderedFiles.Append( "script/weapon_plasmagun.script" );
	orderedFiles.Append( "script/weapon_rocketlauncher.script" );
	orderedFiles.Append( "script/weapon_bfg.script" );
	orderedFiles.Append( "script/weapon_soulcube.script" );
	orderedFiles.Append( "script/weapon_chainsaw.script" );
	orderedFiles.Append( "script/weapon_flashlight.script" );
	orderedFiles.Append( "script/weapon_pda.script" );
	orderedFiles.Append( "script/ai_monster_base.script" );
	orderedFiles.Append( "script/ai_monster_zombie_base.script" );
	orderedFiles.Append( "script/ai_monster_demon_archvile.script" );
	orderedFiles.Append( "script/ai_monster_demon_cherub.script" );
	orderedFiles.Append( "script/ai_monster_demon_hellknight.script" );
	orderedFiles.Append( "script/ai_monster_demon_imp.script" );
	orderedFiles.Append( "script/ai_monster_demon_maggot.script" );
	orderedFiles.Append( "script/ai_monster_demon_mancubus.script" );
	orderedFiles.Append( "script/ai_monster_demon_pinky.script" );
	orderedFiles.Append( "script/ai_monster_demon_revenant.script" );
	orderedFiles.Append( "script/ai_monster_demon_trite.script" );
	orderedFiles.Append( "script/ai_monster_demon_wraith.script" );
	orderedFiles.Append( "script/ai_monster_flying_lostsoul.script" );
	orderedFiles.Append( "script/ai_monster_flying_cacodemon.script" );
	orderedFiles.Append( "script/ai_monster_zombie.script" );
	orderedFiles.Append( "script/ai_monster_zombie_morgue.script" );
	orderedFiles.Append( "script/ai_monster_zombie_sawyer.script" );
	orderedFiles.Append( "script/ai_monster_zombie_bernie.script" );
	orderedFiles.Append( "script/ai_monster_zombie_commando_cgun.script" );
	orderedFiles.Append( "script/ai_monster_zombie_commando_tentacle.script" );
	orderedFiles.Append( "script/ai_monster_zombie_security_pistol.script" );
	orderedFiles.Append( "script/ai_monster_turret.script" );
	orderedFiles.Append( "script/ai_monster_boss_vagary.script" );
	orderedFiles.Append( "script/ai_monster_boss_cyberdemon.script" );
	orderedFiles.Append( "script/ai_monster_boss_guardian.script" );
	orderedFiles.Append( "script/ai_monster_boss_guardian_seeker.script" );
	orderedFiles.Append( "script/ai_monster_boss_sabaoth.script" );
	orderedFiles.Append( "script/ai_character.script" );
	orderedFiles.Append( "script/ai_character_prone.script" );
	orderedFiles.Append( "script/ai_character_sentry.script" );
	orderedFiles.Append( "script/ai_player.script" );
	orderedFiles.Append( "script/ai_alphalabs2_scientist1.script" );
	orderedFiles.Append( "script/ai_cinematic_le.script" );
	orderedFiles.Append( "script/map_admin1.script" );
	orderedFiles.Append( "script/map_alphalabs1.script" );
	orderedFiles.Append( "script/map_alphalabs2.script" );
	orderedFiles.Append( "script/map_alphalabs3.script" );
	orderedFiles.Append( "script/map_alphalabs3_crane.script" );
	orderedFiles.Append( "script/map_alphalabs4.script" );
	orderedFiles.Append( "script/map_caves.script" );
	orderedFiles.Append( "script/map_caves2.script" );
	orderedFiles.Append( "script/map_comm1.script" );
	orderedFiles.Append( "script/map_commoutside_lift.script" );
	orderedFiles.Append( "script/map_commoutside.script" );
	orderedFiles.Append( "script/map_cpu.script" );
	orderedFiles.Append( "script/map_cpuboss.script" );
	orderedFiles.Append( "script/map_delta1.script" );
	orderedFiles.Append( "script/map_delta2a.script" );
	orderedFiles.Append( "script/map_delta2b.script" );
	orderedFiles.Append( "script/map_delta3.script" );
	orderedFiles.Append( "script/map_delta5.script" );
	orderedFiles.Append( "script/map_enpro.script" );
	orderedFiles.Append( "script/map_hell1.script" );
	orderedFiles.Append( "script/map_hellhole.script" );
	orderedFiles.Append( "script/map_recycling1.script" );
	orderedFiles.Append( "script/map_recycling2.script" );
	orderedFiles.Append( "script/map_site3.script" );
	orderedFiles.Append( "script/map_marscity1.script" );
	orderedFiles.Append( "script/map_marscity2.script" );
	orderedFiles.Append( "script/map_mc_underground.script" );
	orderedFiles.Append( "script/map_monorail.script" );
	orderedFiles.Append( "script/d3xp_events.script" );
	orderedFiles.Append( "script/weapon_bloodstone_passive.script" );
	orderedFiles.Append( "script/weapon_bloodstone_active1.script" );
	orderedFiles.Append( "script/weapon_bloodstone_active2.script" );
	orderedFiles.Append( "script/weapon_bloodstone_active3.script" );
	orderedFiles.Append( "script/weapon_shotgun_double.script" );
	orderedFiles.Append( "script/weapon_grabber.script" );
	orderedFiles.Append( "script/ai_monster_hunter_helltime.script" );
	orderedFiles.Append( "script/ai_monster_hunter_berserk.script" );
	orderedFiles.Append( "script/ai_monster_hunter_invul.script" );
	orderedFiles.Append( "script/ai_monster_boss_maledict.script" );
	orderedFiles.Append( "script/ai_monster_demon_vulgar.script" );
	orderedFiles.Append( "script/ai_monster_demon_d3xp_bruiser.script" );
	orderedFiles.Append( "script/ai_monster_dummy_target.script" );
	orderedFiles.Append( "script/ai_monster_dummy.script" );
	orderedFiles.Append( "script/ai_monster_demon_sentry.script" );
	orderedFiles.Append( "script/ai_monster_demon_trite_jump.script" );
	orderedFiles.Append( "script/ai_monster_turret_ancient.script" );
	orderedFiles.Append( "script/ai_monster_flying_forgotten.script" );
	orderedFiles.Append( "script/ai_character_erebus3.script" );
	orderedFiles.Append( "script/d3xp_airlock.script" );
	orderedFiles.Append( "script/d3xp_bloodstone.script" );
	orderedFiles.Append( "script/map_erebus1.script" );
	orderedFiles.Append( "script/map_erebus2_helltime.script" );
	orderedFiles.Append( "script/map_erebus2.script" );
	orderedFiles.Append( "script/map_erebus3.script" );
	orderedFiles.Append( "script/map_erebus4.script" );
	orderedFiles.Append( "script/map_erebus5.script" );
	orderedFiles.Append( "script/map_erebus5_cloud.script" );
	orderedFiles.Append( "script/map_erebus6.script" );
	orderedFiles.Append( "script/map_erebus6_berzerk.script" );
	orderedFiles.Append( "script/map_phobos1.script" );
	orderedFiles.Append( "script/map_phobos2.script" );
	orderedFiles.Append( "script/map_phobos2_invul.script" );
	orderedFiles.Append( "script/map_phobos3.script" );
	orderedFiles.Append( "script/map_phobos4.script" );
	orderedFiles.Append( "script/map_deltax.script" );
	orderedFiles.Append( "script/map_hell.script" );
	orderedFiles.Append( "script/map_maledict.script" );
	orderedFiles.Append( "script/d3le-ai_monster_boss_guardian2.script" );
	orderedFiles.Append( "script/ai_follower.script" );
	orderedFiles.Append( "generated/swf/shell.bswf" );
	fl = ListFilesTree( "newfonts", "*.dat", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	idResourceContainer::WriteResourceFile( "_ordered.resources", orderedFiles, false );
}

/*
================
idFileSystemLocal::WriteResourcePacks
================
*/
void idFileSystemLocal::WriteResourcePacks()
{
	idStrList filesNotCommonToAllMaps( 16384 );		// files that are not shared by all maps, used to trim the common list
	idStrList filesCommonToAllMaps( 16384 );		// files that are shared by all maps, will include startup files, renderprogs etc..
	idPreloadManifest commonPreloads;				// preload entries that exist in all map preload files

	idStr path = RelativePathToOSPath( "maps/", "fs_savepath" );

	idStrList manifestFiles;
	ListOSFiles( path, ".manifest", manifestFiles );
	idStrList preloadFiles;
	ListOSFiles( path, ".preload", preloadFiles );

	idList< idFileManifest > manifests;				// list of all manifest files
	// load all file manifests
	for( int i = 0; i < manifestFiles.Num(); i++ )
	{
		idStr path = "maps/";
		path += manifestFiles[ i ];
		idFileManifest manifest;
		if( manifest.LoadManifest( path ) )
		{
			//manifest.Print();
			manifest.RemoveAll( va( "strings/%s", ID_LANG_ENGLISH ) );	// remove all .lang files
			manifest.RemoveAll( va( "strings/%s", ID_LANG_FRENCH ) );
			manifest.RemoveAll( va( "strings/%s", ID_LANG_ITALIAN ) );
			manifest.RemoveAll( va( "strings/%s", ID_LANG_GERMAN ) );
			manifest.RemoveAll( va( "strings/%s", ID_LANG_SPANISH ) );
			manifest.RemoveAll( va( "strings/%s", ID_LANG_JAPANESE ) );
			manifests.Append( manifest );
		}
	}

	idList< idPreloadManifest > preloadManifests;	// list of all preload manifest files
	// load all preload manifests
	for( int i = 0; i < preloadFiles.Num(); i++ )
	{
		idStr path = "maps/";
		path += preloadFiles[ i ];
		if( path.Find( "_startup", false ) >= 0 )
		{
			continue;
		}
		idPreloadManifest preload;
		if( preload.LoadManifest( path ) )
		{
			preloadManifests.Append( preload );
			//preload.Print();
		}
	}

	// build common list of files
	for( int i = 0; i < manifests.Num(); i++ )
	{
		idFileManifest& manifest = manifests[ i ];
		for( int j = 0; j < manifest.NumFiles(); j++ )
		{
			idStr name = manifest.GetFileNameByIndex( j );
			if( name.CheckExtension( ".cfg" ) || ( name.Find( ".lang", false ) >= 0 ) )
			{
				continue;
			}
			if( FileExistsInAllManifests( name, manifests ) )
			{
				filesCommonToAllMaps.AddUnique( name );
			}
			else
			{
				filesNotCommonToAllMaps.AddUnique( name );
			}
		}
	}
	// common list of preload reosurces, image, sample or models
	for( int i = 0; i < preloadManifests.Num(); i++ )
	{
		idPreloadManifest& preload = preloadManifests[ i ];
		for( int j = 0; j < preload.NumResources(); j++ )
		{
			idStr name = preload.GetResourceNameByIndex( j );
			if( FileExistsInAllPreloadManifests( name, preloadManifests ) )
			{
				commonPreloads.Add( preload.GetPreloadByIndex( j ) );
				idLib::Printf( "Common preload added %s\n", name.c_str() );
			}
			else
			{
				idLib::Printf( "preload missed %s\n", name.c_str() );
			}
		}
	}

	AddRenderProgs( filesCommonToAllMaps );
	AddFonts( filesCommonToAllMaps );

	idStrList work;

	// remove all common files from each map manifest
	for( int i = 0; i < manifests.Num(); i++ )
	{
		if( ( strstr( manifests[ i ].GetManifestName(), "_startup" ) != NULL ) || ( strstr( manifests[ i ].GetManifestName(), "_pc" ) != NULL ) )
		{
			continue;
		}
		//idLib::Printf( "%04d referenced files for %s\n", manifests[ i ].GetReferencedFileCount(), manifests[ i ].GetManifestName() );

		for( int j = 0; j < filesCommonToAllMaps.Num(); j++ )
		{
			manifests[ i ].RemoveAll( filesCommonToAllMaps[ j ] );
		}
		//idLib::Printf( "%04d referenced files for %s\n", manifests[ i ].GetReferencedFileCount(), manifests[ i ].GetManifestName() );
	}

	idStrList commonImages( 2048 );
	idStrList commonModels( 2048 );
	idStrList commonAnims( 2048 );
	idStrList commonCollision( 2048 );
	idStrList soundFiles( 2048 );		// don't write these per map so we fit on disc

	for( int i = 0; i < manifests.Num(); i++ )
	{
		idStr resourceFileName = manifests[ i ].GetManifestName();
		if( resourceFileName.Find( "_startup.manifest", false ) >= 0 )
		{
			// add all the startup manifest files to the common list
			for( int j = 0; j < manifests[ i ].NumFiles(); j++ )
			{
				idStr check = manifests[i].GetFileNameByIndex( j );
				if( check.CheckExtension( ".cfg" ) == false )
				{
					filesCommonToAllMaps.AddUnique( check.c_str() );
				}
			}
			continue;
		}

		idStaticList< idStr, 16384 > mapFiles;		// map files from the manifest, these are static for easy debugging
		idStaticList< idStr, 16384 > mapFilesTwo;	// accumulates non bimage, bmodel and sample files
		commonImages.Clear();	// collect images and models separately so they can be added in linear preload order
		commonModels.Clear();
		commonAnims.Clear();
		commonCollision.Clear();

		manifests[ i ].PopulateList( mapFiles );

		for( int j = 0; j < mapFiles.Num(); j++ )
		{
			idStr& resName = mapFiles[ j ];
			if( resName.Find( ".bimage", false ) >= 0 )
			{
				commonImages.AddUnique( resName );
				continue;
			}
			if( IsBinaryModel( resName ) )
			{
				commonModels.AddUnique( resName );
				continue;
			}
			if( IsSoundSample( resName ) )
			{
				soundFiles.AddUnique( resName );
				continue;
			}
			if( resName.Find( ".bik", false ) >= 0 )
			{
				// don't add bik files
				continue;
			}
			if( resName.Find( ".bmd5anim", false ) >= 0 )
			{
				commonAnims.AddUnique( resName );
				continue;
			}
			if( resName.Find( ".bcmodel", false ) >= 0 )
			{
				commonCollision.AddUnique( resName );
				continue;
			}
			if( resName.Find( ".lang", false ) >= 0 )
			{
				continue;
			}
			mapFilesTwo.AddUnique( resName );
		}

		for( int j = 0; j < commonImages.Num(); j++ )
		{
			mapFilesTwo.AddUnique( commonImages[ j ] );
		}
		for( int j = 0; j < commonModels.Num(); j++ )
		{
			mapFilesTwo.AddUnique( commonModels[ j ] );
		}
		for( int j = 0; j < commonAnims.Num(); j++ )
		{
			mapFilesTwo.AddUnique( commonAnims[ j ] );
		}
		for( int j = 0; j < commonCollision.Num(); j++ )
		{
			mapFilesTwo.AddUnique( commonCollision[ j ] );
		}
		// write map resources
		idStrList mapFilesToWrite;
		for( int j = 0; j < mapFilesTwo.Num(); j++ )
		{
			mapFilesToWrite.Append( mapFilesTwo[ j ] );
		}
		idResourceContainer::WriteResourceFile( resourceFileName, mapFilesToWrite, false );
	}

	// add  the new manifests just written
	path = RelativePathToOSPath( "maps", "fs_savepath" );
	ListOSFiles( path, "*.preload", work );
	for( int i = 0; i < work.Num(); i++ )
	{
		filesCommonToAllMaps.Append( idStr( "maps/" ) + work[ i ] );
	}

	filesCommonToAllMaps.Append( "_common.preload" );

	// write out common models, images and sounds to separate containers
	//idStrList commonSounds( 2048 );
	commonImages.Clear();
	commonModels.Clear();

	idStrList commonFiles;
	for( int i = 0; i < filesCommonToAllMaps.Num(); i++ )
	{
		idStr& resName = filesCommonToAllMaps[ i ];
		if( resName.Find( ".bimage", false ) >= 0 )
		{
			commonImages.AddUnique( resName );
			continue;
		}
		if( IsBinaryModel( resName ) )
		{
			commonModels.AddUnique( resName );
			continue;
		}
		if( IsSoundSample( resName ) )
		{
			soundFiles.AddUnique( resName );
			continue;
		}
		if( resName.Find( ".bik", false ) >= 0 )
		{
			// no bik files in the .resource
			continue;
		}
		if( resName.Find( ".lang", false ) >= 0 )
		{
			// no bik files in the .resource
			continue;
		}
		commonFiles.AddUnique( resName );
	}

	for( int j = 0; j < commonImages.Num(); j++ )
	{
		commonFiles.AddUnique( commonImages[ j ] );
	}
	for( int j = 0; j < commonModels.Num(); j++ )
	{
		commonFiles.AddUnique( commonModels[ j ] );
	}

	//idResourceContainer::WriteResourceFile( "_common_images", commonImages );
	//idResourceContainer::WriteResourceFile( "_common_models", commonModels );

	commonPreloads.WriteManifest( "_common.preload" );
	idResourceContainer::WriteResourceFile( "_common", commonFiles, false );


	idList< idStrList > soundOutputFiles;
	soundOutputFiles.SetNum( 16 );

	struct soundVOInfo_t
	{
		const char* filename;
		const char* voqualifier;
		idStrList* samples;
	};
	const soundVOInfo_t soundFileInfo[] =
	{
		{ "fr", "sound/vo/french/", &soundOutputFiles[ 0 ] },
		{ "it", "sound/vo/italian/", &soundOutputFiles[ 1 ] },
		{ "gr", "sound/vo/german/", &soundOutputFiles[ 2 ] },
		{ "sp", "sound/vo/spanish/", &soundOutputFiles[ 3 ] },
		{ "jp", "sound/vo/japanese/", &soundOutputFiles[ 4 ] },
		{ "en", "sound/vo/", &soundOutputFiles[ 5 ] }	// english last so the other langs are culled first
	};
	const int numSoundFiles = sizeof( soundFileInfo ) / sizeof( soundVOInfo_t );

	for( int k = soundFiles.Num() - 1; k > 0; k-- )
	{
		for( int l = 0; l < numSoundFiles; l++ )
		{
			if( soundFiles[ k ].Find( soundFileInfo[ l ].voqualifier, false ) >= 0 )
			{
				soundFileInfo[ l ].samples->AddUnique( soundFiles[ k ] );
				soundFiles.RemoveIndex( k );
			}
		}
	}

	for( int k = 0; k < numSoundFiles; k++ )
	{
		idStrList& sampleList = *soundFileInfo[ k ].samples;

		// write pc
		idResourceContainer::WriteResourceFile( va( "_sound_pc_%s", soundFileInfo[ k ].filename ), sampleList, false );
		for( int l = 0; l < sampleList.Num(); l++ )
		{
			sampleList[ l ].Replace( ".idwav", ".idxma" );
		}
	}

	idResourceContainer::WriteResourceFile( "_sound_pc", soundFiles, false );
	for( int k = 0; k < soundFiles.Num(); k++ )
	{
		soundFiles[ k ].Replace( ".idwav", ".idxma" );
	}

	for( int k = 0; k < soundFiles.Num(); k++ )
	{
		soundFiles[ k ].Replace( ".idxma", ".idmsf" );
	}

	BuildOrderedStartupContainer();

	ClearResourcePacks();
}
#endif

/*
===============
idFileSystemLocal::AddUnique
===============
*/
int idFileSystemLocal::AddUnique( const char* name, idStrList& list, idHashIndex& hashIndex ) const
{
	int i, hashKey;

	hashKey = hashIndex.GenerateKey( name, false );
	for( i = hashIndex.First( hashKey ); i >= 0; i = hashIndex.Next( i ) )
	{
		if( list[i].Icmp( name ) == 0 )
		{
			return i;
		}
	}
	i = list.Append( name );
	hashIndex.Add( hashKey, i );
	return i;
}

static void FS_NormalizeListDir( const char* relativePath, idStrStatic< MAX_OSPATH >& out )
{
	out.Empty();
	if( relativePath == NULL )
	{
		return;
	}
	const char* s = relativePath;
	while( *s == '/' || *s == '\\' )
	{
		++s;
	}
	int len = ( int )strlen( s );
	while( len > 0 && ( s[ len - 1 ] == '/' || s[ len - 1 ] == '\\' ) )
	{
		--len;
	}
	if( len == 1 && s[ 0 ] == '.' )
	{
		return;
	}
	if( len > 0 )
	{
		out.CopyRange( s, 0, Min( len, MAX_OSPATH - 1 ) );
		out.BackSlashesToSlashes();
	}
}

/*
===============
idFileSystemLocal::GetExtensionList
===============
*/
void idFileSystemLocal::GetExtensionList( const char* extension, idStrList& extensionList ) const
{
	int s, e, l;

	l = idStr::Length( extension );
	s = 0;
	while( 1 )
	{
		e = idStr::FindChar( extension, '|', s, l );
		if( e != -1 )
		{
			extensionList.Append( idStr( extension, s, e ) );
			s = e + 1;
		}
		else
		{
			extensionList.Append( idStr( extension, s, l ) );
			break;
		}
	}
}

/*
===============
idFileSystemLocal::GetFileList

Does not clear the list first so this can be used to progressively build a file list.
When 'sort' is true only the new files added to the list are sorted.
===============
*/
int idFileSystemLocal::GetFileList( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool fullRelativePath, bool allowSubdirsForResourcePaks, const char* gamedir )
{
	return GetFileListInternal( relativePath, extensions, list, hashIndex, fullRelativePath, allowSubdirsForResourcePaks, gamedir, true );
}

int idFileSystemLocal::GetFileListInternal( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool fullRelativePath, bool allowSubdirsForResourcePaks, const char* gamedir, bool includeSmf )
{
	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
	}

	if( !extensions.Num() )
	{
		return 0;
	}

	if( !relativePath )
	{
		return 0;
	}

	//puncho start - MP-A5 (K21a): layer by layer, top down; inside a layer .resources, then .smf, then loose files
	for( int layer = layerNames.Num() - 1; layer >= 0; layer-- )
	{
		GetLayerFileListInternal( relativePath, extensions, list, hashIndex, fullRelativePath, allowSubdirsForResourcePaks, gamedir, layer, includeSmf );
	}

	return list.Num();
}

/*
===============
idFileSystemLocal::GetLayerFileList

One layer's part of GetFileList
===============
*/
void idFileSystemLocal::GetLayerFileList( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool fullRelativePath, bool allowSubdirsForResourcePaks, const char* gamedir, int layer )
{
	GetLayerFileListInternal( relativePath, extensions, list, hashIndex, fullRelativePath, allowSubdirsForResourcePaks, gamedir, layer, true );
}

void idFileSystemLocal::GetLayerFileListInternal( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool fullRelativePath, bool allowSubdirsForResourcePaks, const char* gamedir, int layer, bool includeSmf )
{
	//puncho end
	idStrStatic< MAX_OSPATH > normPath;
	FS_NormalizeListDir( relativePath, normPath );
	const char* normDir = normPath.c_str();
#if ENABLE_LEGACY_RESOURCES
	int pathLength = normPath.Length();
	if( pathLength )
	{
		pathLength++;	// for the trailing '/'
	}

	idStrStatic< MAX_OSPATH > strippedName;
	if( UsingResourceFiles() )
	{
		for( int sp = fileSystemLocal.searchPaths.Num() - 1; sp >= 0; sp-- )
		{
			const searchpath_t& searchpath = fileSystemLocal.searchPaths[sp];
			if( searchpath.layer != layer )	//puncho - MP-A5 (K21a)
			{
				continue;
			}
			if( gamedir != NULL && gamedir[0] != 0 && searchpath.gamedir.Icmp( gamedir ) != 0 )
			{
				continue;
			}
			int idx = searchpath.resourceFiles.Num() - 1;
			while( idx >= 0 )
			{
				for( int i = 0; i < searchpath.resourceFiles[ idx ]->cacheTable.Num(); i++ )
				{
					idResourceCacheEntry& rt = searchpath.resourceFiles[ idx ]->cacheTable[ i ];
					// if the name is not long anough to at least contain the path

					if( rt.filename.Length() <= pathLength )
					{
						continue;
					}

					// check for a path match without the trailing '/'
					if( pathLength && idStr::Icmpn( rt.filename, normDir, pathLength - 1 ) != 0 )
					{
						continue;
					}

					// ensure we have a path, and not just a filename containing the path
					if( rt.filename[ pathLength ] == '\0' || ( pathLength && rt.filename[pathLength - 1] != '/' ) )
					{
						continue;
					}

					// make sure the file is not in a subdirectory
					int j = pathLength;

					// RB: expose this to an option for exportModelsToTrenchBroom
					// so it doesn't break loading of sounds
					if( !allowSubdirsForResourcePaks )
					{
						for( ; rt.filename[j + 1] != '\0'; j++ )
						{
							if( rt.filename[ j ] == '/' )
							{
								break;
							}
						}
						if( rt.filename[ j + 1 ] )
						{
							continue;
						}
					}

					// check for extension match
					for( j = 0; j < extensions.Num(); j++ )
					{
						if( rt.filename.Length() >= extensions[j].Length() && extensions[j].Icmp( rt.filename.c_str() +   rt.filename.Length() - extensions[j].Length() ) == 0 )
						{
							break;
						}
					}
					if( j >= extensions.Num() )
					{
						continue;
					}

					// unique the match
					if( fullRelativePath && !normPath.IsEmpty() )
					{
						idStr work = normDir;
						work += "/";
						work += rt.filename.c_str() + pathLength;
						work.StripTrailing( '/' );
						AddUnique( work, list, hashIndex );
					}
					else
					{
						idStr work = rt.filename.c_str() + pathLength;
						work.StripTrailing( '/' );
						AddUnique( work, list, hashIndex );
					}
				}
				idx--;
			}
		}
	}
#endif

	// WP-SMF1: sorted-TOC O(log N + K) listing for mounted .smf packs
	if( includeSmf && UsingSmfFiles() )
	{
		struct smfEmitCtx_t
		{
			const idFileSystemLocal*	fs;
			idStrList*					list;
			idHashIndex*				hashIndex;
		};
		smfEmitCtx_t emitCtx = { this, &list, &hashIndex };
		auto emitFn = []( const char* path, void* user )
		{
			smfEmitCtx_t* ctx = static_cast<smfEmitCtx_t*>( user );
			ctx->fs->AddUnique( path, *ctx->list, *ctx->hashIndex );
		};

		for( int sp = fileSystemLocal.searchPaths.Num() - 1; sp >= 0; sp-- )
		{
			const searchpath_t& searchpath = fileSystemLocal.searchPaths[sp];
			if( searchpath.layer != layer )
			{
				continue;
			}
			if( gamedir != NULL && gamedir[0] != 0 && searchpath.gamedir.Icmp( gamedir ) != 0 )
			{
				continue;
			}
			for( int idx = searchpath.smfFiles.Num() - 1; idx >= 0; idx-- )
			{
				searchpath.smfFiles[ idx ]->ListFiles( normDir, extensions, fullRelativePath, allowSubdirsForResourcePaks, emitFn, &emitCtx );
			}
		}
	}

	// search through the path, one element at a time, adding to list
	for( int sp = searchPaths.Num() - 1; sp >= 0; sp-- )
	{
		if( searchPaths[sp].layer != layer )	//puncho - MP-A5 (K21a)
		{
			continue;
		}
		if( gamedir != NULL && gamedir[0] != 0 )
		{
			if( searchPaths[sp].gamedir != gamedir )
			{
				continue;
			}
		}

		idStr netpath = BuildOSPath( searchPaths[sp].path, searchPaths[sp].gamedir, normDir );
		if( normPath.IsEmpty() )
		{
			netpath.StripTrailing( PATHSEPARATOR_CHAR );
		}

		for( int i = 0; i < extensions.Num(); i++ )
		{

			// scan for files in the filesystem
			idStrList sysFiles;
			ListOSFiles( netpath, extensions[i], sysFiles );

			// if we are searching for directories, remove . and ..
			if( extensions[i][0] == '/' && extensions[i][1] == 0 )
			{
				sysFiles.Remove( "." );
				sysFiles.Remove( ".." );
			}

			for( int j = 0; j < sysFiles.Num(); j++ )
			{
				// unique the match
				if( fullRelativePath && !normPath.IsEmpty() )
				{
					idStr work = normDir;
					work += "/";
					work += sysFiles[j];
					AddUnique( work, list, hashIndex );
				}
				else
				{
					AddUnique( sysFiles[j], list, hashIndex );
				}
			}
		}
	}
}

/*
===============
idFileSystemLocal::ListFiles
===============
*/
idFileList* idFileSystemLocal::ListFiles( const char* relativePath, const char* extension, bool sort, bool fullRelativePath, const char* gamedir )
{
	idHashIndex hashIndex( 4096, 4096 );
	idStrList extensionList;

	idFileList* fileList = new( TAG_IDFILE ) idFileList;
	fileList->basePath = relativePath;

	GetExtensionList( extension, extensionList );

	GetFileList( relativePath, extensionList, fileList->list, hashIndex, fullRelativePath, false, gamedir );

	if( sort )
	{
		fileList->list.SortWithTemplate( idSort_PathStr() );
	}

	return fileList;
}

/*
===============
idFileSystemLocal::GetFileListTree_r

Recursive folder walk for loose, .pk4, and .resources (skips .smf, which is swept once O(log N + K) by GetFileListTree).
===============
*/
int idFileSystemLocal::GetFileListTree_r( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool allowSubdirsForResourcePaks, const char* gamedir )
{
	int i;
	idStrList slash, folders( 128 );
	idHashIndex folderHashIndex( 1024, 128 );

	// recurse through the subdirectories (skip .smf inside per-folder recursion)
	slash.Append( "/" );
	GetFileListInternal( relativePath, slash, folders, folderHashIndex, true, allowSubdirsForResourcePaks, gamedir, false );
	for( i = 0; i < folders.Num(); i++ )
	{
		if( folders[i][0] == '.' )
		{
			continue;
		}
		if( folders[i].Icmp( relativePath ) == 0 )
		{
			continue;
		}
		GetFileListTree_r( folders[i], extensions, list, hashIndex, allowSubdirsForResourcePaks, gamedir );
	}

	// list files in the current directory (skip .smf inside per-folder recursion)
	GetFileListInternal( relativePath, extensions, list, hashIndex, true, allowSubdirsForResourcePaks, gamedir, false );

	return list.Num();
}

/*
===============
idFileSystemLocal::GetFileListTree
===============
*/
int idFileSystemLocal::GetFileListTree( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool allowSubdirsForResourcePaks, const char* gamedir )
{
	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
	}
	if( !extensions.Num() || !relativePath )
	{
		return 0;
	}

	idStrStatic< MAX_OSPATH > normPath;
	FS_NormalizeListDir( relativePath, normPath );

	// Run loose / .pk4 / .resources tree walk FIRST so exact loose mod casing on Linux is preserved
	// before case-insensitive AddUnique absorbs lowercased .smf entries.
	GetFileListTree_r( normPath.c_str(), extensions, list, hashIndex, allowSubdirsForResourcePaks, gamedir );

	// Run idSmfContainer::ListFilesTree ONCE per layer (O(log N + K) sorted sweep)
	if( UsingSmfFiles() )
	{
		struct smfEmitCtx_t
		{
			const idFileSystemLocal*	fs;
			idStrList*					list;
			idHashIndex*				hashIndex;
		};
		smfEmitCtx_t emitCtx = { this, &list, &hashIndex };
		auto emitFn = []( const char* path, void* user )
		{
			smfEmitCtx_t* ctx = static_cast<smfEmitCtx_t*>( user );
			ctx->fs->AddUnique( path, *ctx->list, *ctx->hashIndex );
		};

		for( int layer = layerNames.Num() - 1; layer >= 0; layer-- )
		{
			for( int sp = searchPaths.Num() - 1; sp >= 0; sp-- )
			{
				const searchpath_t& searchpath = searchPaths[sp];
				if( searchpath.layer != layer )
				{
					continue;
				}
				if( gamedir != NULL && gamedir[0] != 0 && searchpath.gamedir.Icmp( gamedir ) != 0 )
				{
					continue;
				}
				for( int idx = searchpath.smfFiles.Num() - 1; idx >= 0; idx-- )
				{
					searchpath.smfFiles[ idx ]->ListFilesTree( normPath.c_str(), extensions, emitFn, &emitCtx );
				}
			}
		}
	}

	return list.Num();
}

/*
===============
idFileSystemLocal::ListFilesTree
===============
*/
idFileList* idFileSystemLocal::ListFilesTree( const char* relativePath, const char* extension, bool sort,  bool allowSubdirsForResourcePaks, const char* gamedir )
{
	idHashIndex hashIndex( 4096, 4096 );
	idStrList extensionList;

	idFileList* fileList = new( TAG_IDFILE ) idFileList();
	fileList->basePath = relativePath;
	fileList->list.SetGranularity( 4096 );

	GetExtensionList( extension, extensionList );

	GetFileListTree( relativePath, extensionList, fileList->list, hashIndex, allowSubdirsForResourcePaks, gamedir );

	if( sort )
	{
		fileList->list.SortWithTemplate( idSort_PathStr() );
	}

	return fileList;
}

/*
===============
idFileSystemLocal::FreeFileList
===============
*/
void idFileSystemLocal::FreeFileList( idFileList* fileList )
{
	delete fileList;
}

/*
===============
idFileSystemLocal::ListOSFiles

 call to the OS for a listing of files in an OS directory
===============
*/
int	idFileSystemLocal::ListOSFiles( const char* directory, const char* extension, idStrList& list )
{
	if( !extension )
	{
		extension = "";
	}

	return Sys_ListFiles( directory, extension, list );
}

/*
================
idFileSystemLocal::Dir_f
================
*/
void idFileSystemLocal::Dir_f( const idCmdArgs& args )
{
	idStr		relativePath;
	idStr		extension;
	idFileList* fileList;
	int			i;

	if( args.Argc() < 2 || args.Argc() > 3 )
	{
		common->Printf( "usage: dir <directory> [extension]\n" );
		return;
	}

	if( args.Argc() == 2 )
	{
		relativePath = args.Argv( 1 );
		extension = "";
	}
	else
	{
		relativePath = args.Argv( 1 );
		extension = args.Argv( 2 );
		if( extension[0] != '.' )
		{
			common->Warning( "extension should have a leading dot" );
		}
	}
	relativePath.BackSlashesToSlashes();
	relativePath.StripTrailing( '/' );

	common->Printf( "Listing of %s/*%s\n", relativePath.c_str(), extension.c_str() );
	common->Printf( "---------------\n" );

	fileList = fileSystemLocal.ListFiles( relativePath, extension );

	for( i = 0; i < fileList->GetNumFiles(); i++ )
	{
		common->Printf( "%s\n", fileList->GetFile( i ) );
	}
	common->Printf( "%d files\n", fileList->list.Num() );

	fileSystemLocal.FreeFileList( fileList );
}

/*
================
idFileSystemLocal::DirTree_f
================
*/
void idFileSystemLocal::DirTree_f( const idCmdArgs& args )
{
	idStr		relativePath;
	idStr		extension;
	idFileList* fileList;
	int			i;

	if( args.Argc() < 2 || args.Argc() > 3 )
	{
		common->Printf( "usage: dirtree <directory> [extension]\n" );
		return;
	}

	if( args.Argc() == 2 )
	{
		relativePath = args.Argv( 1 );
		extension = "";
	}
	else
	{
		relativePath = args.Argv( 1 );
		extension = args.Argv( 2 );
		if( extension[0] != '.' )
		{
			common->Warning( "extension should have a leading dot" );
		}
	}
	relativePath.BackSlashesToSlashes();
	relativePath.StripTrailing( '/' );

	common->Printf( "Listing of %s/*%s /s\n", relativePath.c_str(), extension.c_str() );
	common->Printf( "---------------\n" );

	fileList = fileSystemLocal.ListFilesTree( relativePath, extension );

	for( i = 0; i < fileList->GetNumFiles(); i++ )
	{
		common->Printf( "%s\n", fileList->GetFile( i ) );
	}
	common->Printf( "%d files\n", fileList->list.Num() );

	fileSystemLocal.FreeFileList( fileList );
}

#if ENABLE_LEGACY_RESOURCES
/*
================
idFileSystemLocal::ClearResourcePacks
================
*/
void idFileSystemLocal::ClearResourcePacks()
{
}

/*
================
idFileSystemLocal::BuildGame_f
================
*/
void idFileSystemLocal::BuildGame_f( const idCmdArgs& args )
{
	fileSystemLocal.WriteResourcePacks();
}

/*
================
idFileSystemLocal::WriteResourceFile_f
================
*/
void idFileSystemLocal::WriteResourceFile_f( const idCmdArgs& args )
{
	if( args.Argc() != 2 )
	{
		common->Printf( "Usage: writeResourceFile <manifest file>\n" );
		return;
	}

	idStrList manifest;
	idResourceContainer::ReadManifestFile( args.Argv( 1 ), manifest );
	idResourceContainer::WriteResourceFile( args.Argv( 1 ), manifest, false );
}


/*
================
idFileSystemLocal::UpdateResourceFile_f
================
*/
void idFileSystemLocal::UpdateResourceFile_f( const idCmdArgs& args )
{
	if( args.Argc() < 3 )
	{
		common->Printf( "Usage: updateResourceFile <resource file> <files>\n" );
		return;
	}

	idStr filename =  args.Argv( 1 );
	idStrList filesToAdd;
	for( int i = 2; i < args.Argc(); i++ )
	{
		filesToAdd.Append( args.Argv( i ) );
	}
	idResourceContainer::UpdateResourceFile( filename, filesToAdd );
}

/*
================
idFileSystemLocal::ExtractResourceFile_f
================
*/
void idFileSystemLocal::ExtractResourceFile_f( const idCmdArgs& args )
{
	if( args.Argc() < 3 )
	{
		common->Printf( "Usage: extractResourceFile <resource file> <outpath> <copysound> <all>\n" );
		return;
	}

	idStr filename =  args.Argv( 1 );
	idStr outPath = args.Argv( 2 );
	bool copyWaves = false;
	bool allFileTypes = false;

	for( int i = 1; i < args.Argc(); i++ )
	{
		idStr option = args.Argv( i );
		option.StripLeading( '-' );

		if( option.Icmp( "copysound" ) == 0 )
		{
			copyWaves = true;
		}
		else if( option.Icmp( "all" ) == 0 )
		{
			allFileTypes = true;
		}
	}

	idResourceContainer::ExtractResourceFile( filename, outPath, copyWaves, allFileTypes );
}
#endif

/*
============
idFileSystemLocal::Path_f
============
*/
void idFileSystemLocal::Path_f( const idCmdArgs& args )
{
	common->Printf( "Current search path:\n" );
	for( int sp = fileSystemLocal.searchPaths.Num() - 1; sp >= 0; sp-- )
	{
		const searchpath_t& search = fileSystemLocal.searchPaths[sp];

		common->Printf( "%s/%s (layer %d)\n", search.path.c_str(), search.gamedir.c_str(), search.layer );	//puncho - MP-A5 (K40)

		int idx = search.smfFiles.Num() - 1;
		while( idx >= 0 )
		{
			common->Printf( "%s/%s/%s (%u files)\n", search.path.c_str(), search.gamedir.c_str(), search.smfFiles[idx]->GetFileName(), search.smfFiles[idx]->GetNumEntries() );
			idx--;
		}

#if ENABLE_LEGACY_RESOURCES
		idx = search.resourceFiles.Num() - 1;
		while( idx >= 0 )
		{
			common->Printf( "%s/%s/%s (%i files)\n", search.path.c_str(), search.gamedir.c_str(), search.resourceFiles[idx]->GetFileName(), search.resourceFiles[idx]->GetNumFileResources() );
			idx--;
		}
#endif
	}
}

//puncho start - MP-A5 (K21, K43)
/*
============
idFileSystemLocal::AddLayerPath_Locked

Caller MUST hold layerSetMutex (non-recursive on Linux PTHREAD_MUTEX_ERRORCHECK).
One loose file of a layer, matched ignoring case as the containers' entries are
============
*/
void idFileSystemLocal::AddLayerPath_Locked( int layer, const char* relativePath )
{
	if( layer < 0 || layer > MAX_MOD_LAYERS || relativePath == NULL || relativePath[ 0 ] == '\0' )
	{
		return;
	}
	idStrStatic< MAX_OSPATH > norm = relativePath;
	norm.BackSlashesToSlashes();
	idStrList& paths = layerPaths[layer];
	idHashIndex& hash = layerPathHash[layer];
	const int key = hash.GenerateKey( norm, false );
	for( int i = hash.First( key ); i >= 0; i = hash.Next( i ) )
	{
		if( paths[i].Icmp( norm ) == 0 )
		{
			return;
		}
	}
	hash.Add( key, paths.Append( norm ) );
}

/*
============
idFileSystemLocal::AddLayerPath
============
*/
void idFileSystemLocal::AddLayerPath( int layer, const char* relativePath )
{
	idScopedCriticalSection lock( layerSetMutex );
	AddLayerPath_Locked( layer, relativePath );
}

/*
============
idFileSystemLocal::ListLayerDir_Locked

Caller MUST hold layerSetMutex (NEVER calls AddLayerPath; zero lock recursion).
Lists one directory of a layer, in each of its search paths, once; later queries into it are hash probes
============
*/
void idFileSystemLocal::ListLayerDir_Locked( int layer, const char* relativeDir )
{
	const int key = layerDirHash[layer].GenerateKey( relativeDir, true );
	for( int i = layerDirHash[layer].First( key ); i >= 0; i = layerDirHash[layer].Next( i ) )
	{
		if( layerDirs[layer][i].Cmp( relativeDir ) == 0 )
		{
			return;
		}
	}
	layerDirHash[layer].Add( key, layerDirs[layer].Append( relativeDir ) );

	idStrList files;
	for( int sp = 0; sp < searchPaths.Num(); sp++ )
	{
		if( searchPaths[sp].layer != layer )
		{
			continue;
		}
		idStr osPath = BuildOSPath( searchPaths[sp].path, searchPaths[sp].gamedir, relativeDir );
		osPath.StripTrailing( PATHSEPARATOR_CHAR );
		ListOSFiles( osPath, "", files );
		for( int i = 0; i < files.Num(); i++ )
		{
			AddLayerPath_Locked( layer, ( relativeDir[0] != '\0' ) ? va( "%s/%s", relativeDir, files[i].c_str() ) : files[i].c_str() );
		}
	}
}

/*
============
idFileSystemLocal::ListLayerFiles_r

Every loose file under one search path's game dir, as relative paths, for the shadow report
============
*/
void idFileSystemLocal::ListLayerFiles_r( const char* osPath, const char* relativePath, idStrList& list, idHashIndex& hashIndex )
{
	idStrList files;
	ListOSFiles( osPath, "", files );
	for( int i = 0; i < files.Num(); i++ )
	{
		AddUnique( ( relativePath[0] != '\0' ) ? va( "%s/%s", relativePath, files[i].c_str() ) : files[i].c_str(), list, hashIndex );
	}

	idStrList dirs;
	ListOSFiles( osPath, "/", dirs );
	for( int i = 0; i < dirs.Num(); i++ )
	{
		if( dirs[i] == "." || dirs[i] == ".." )
		{
			continue;
		}
		// copies, since va's ring of buffers turns over inside the recursion
		idStr subRelative = ( relativePath[0] != '\0' ) ? va( "%s/%s", relativePath, dirs[i].c_str() ) : dirs[i].c_str();
		idStr subPath = osPath;
		subPath += "/";
		subPath += dirs[i];
		ListLayerFiles_r( subPath, subRelative, list, hashIndex );
	}
}

/*
============
IsMergedLayerPath

Map patches (<map>_extra_ents.map or .json, K41) and script/mod_main.script (K42) apply from every layer
============
*/
static bool IsMergedLayerPath( const char* path )
{
	idStr name = path;
	name.StripFileExtension();
	return ( name.IStripTrailingOnce( "_extra_ents" ) || idStr::Icmp( path, "script/mod_main.script" ) == 0 );
}

/*
============
idFileSystemLocal::FindLayerShadows

Fills paths with every relative path that more than one layer holds, sorted, the shadowed ones first, and returns how
many at the end are merged rather than shadowed (IsMergedLayerPath); a merged path is listed even when one layer holds
it. pathLayers holds a bit per layer that holds each path. Only the layers above base are read, since a path two layers
hold is held by one of them, and the .pk4 and .resources containers, mounted rather than served, are left out.
============
*/
int idFileSystemLocal::FindLayerShadows( idStrList& paths, idList<int>& pathLayers )
{
	idStrList files;
	idHashIndex hashIndex( 4096, 4096 );
	for( int sp = 0; sp < searchPaths.Num(); sp++ )
	{
		const searchpath_t& search = searchPaths[sp];
		if( search.layer < 1 )
		{
			continue;
		}
		idStr osPath = BuildOSPath( search.path, search.gamedir, "" );
		osPath.StripTrailing( PATHSEPARATOR_CHAR );
		ListLayerFiles_r( osPath, "", files, hashIndex );
		for( int i = 0; i < search.smfFiles.Num(); i++ )
		{
			const idSmfContainer* smf = search.smfFiles[i];
			const uint32_t count = smf->GetNumEntries();
			for( uint32_t j = 0; j < count; j++ )
			{
				AddUnique( smf->GetEntryName( ( int )j ), files, hashIndex );
			}
		}
#if ENABLE_LEGACY_RESOURCES
		for( int i = 0; i < search.resourceFiles.Num(); i++ )
		{
			for( int j = 0; j < search.resourceFiles[i]->cacheTable.Num(); j++ )
			{
				AddUnique( search.resourceFiles[i]->cacheTable[j].filename, files, hashIndex );
			}
		}
#endif
	}
	files.SortWithTemplate( idSort_PathStr() );

	idStrList merged;
	idList<int> mergedLayers;
	idList<int> layers;
	paths.Clear();
	pathLayers.Clear();
	for( int i = 0; i < files.Num(); i++ )
	{
		idStr ext;
		files[i].ExtractFileExtension( ext );
		if( ext.Icmp( "pk4" ) == 0 || ext.Icmp( "smf" ) == 0 || ext.Icmp( "resources" ) == 0 )
		{
			continue;
		}
		GetFileLayers( files[i], layers );
		int bits = 0;
		for( int j = 0; j < layers.Num(); j++ )
		{
			bits |= 1 << layers[j];
		}
		if( IsMergedLayerPath( files[i] ) )
		{
			merged.Append( files[i] );
			mergedLayers.Append( bits );
		}
		else if( layers.Num() > 1 )
		{
			paths.Append( files[i] );
			pathLayers.Append( bits );
		}
	}
	paths.Append( merged );
	pathLayers.Append( mergedLayers );
	return merged.Num();
}

/*
============
idFileSystemLocal::ListModConflicts_f

The shadow report: every relative path that more than one content layer holds, with the layer that serves it
first, then the map patches and mod scripts, which merge across the layers instead (K43). listDeclConflicts is the
per-decl view.

Limits of the layers, reported rather than solved (K24):
- a file of the same relative path in two layers shadows whole; this report lists every such shadow;
- an implicit decl created before its folder registers still wins over every layer's definition;
- when a reload of the winning file drops a decl, the decl defaults rather than restoring the loser.
============
*/
void idFileSystemLocal::ListModConflicts_f( const idCmdArgs& args )
{
	fileSystemLocal.ClearLayerSets();	//puncho - P1-M2: the report reads the layers as they are now
	idStrList paths;
	idList<int> pathLayers;
	const int numMerged = fileSystemLocal.FindLayerShadows( paths, pathLayers );
	const int numShadowed = paths.Num() - numMerged;

	common->Printf( "%d content layers:", fileSystemLocal.layerNames.Num() );
	for( int i = 0; i < fileSystemLocal.layerNames.Num(); i++ )
	{
		common->Printf( " %d %s%s", i, fileSystemLocal.layerNames[i].c_str(), ( i == fileSystemLocal.writeLayer ) ? " (write target)" : "" );
	}
	common->Printf( "\n%d paths shadowed whole (served by the first layer named, over the others):\n", numShadowed );
	for( int i = 0; i < paths.Num(); i++ )
	{
		if( i == numShadowed )
		{
			common->Printf( "%d paths merged across the layers (map patches apply from the layer that serves the map up; each mod_main.script compiles):\n", numMerged );
		}
		idStr line;
		for( int layer = fileSystemLocal.layerNames.Num() - 1; layer >= 0; layer-- )
		{
			if( pathLayers[i] & ( 1 << layer ) )
			{
				line += line.IsEmpty() ? "" : ", ";
				line += fileSystemLocal.layerNames[layer];
			}
		}
		common->Printf( "  %s: %s\n", paths[i].c_str(), line.c_str() );
	}
	if( numMerged > 0 )
	{
		common->Printf( "A map patch that changes lights, doors, movers or brush models needs the map recompiled and rebaked; one that\n"
						"changes only spawn keys needs neither, unless it brings in a monster whose use_aas size the map lacks (runAAS).\n" );
	}
	// P1-m3: the merge log is the loaded map's own, read through the game without a parse
#if defined( DMAP )
	const idMapFile* loadedMap = NULL;
#else
	const idMapFile* loadedMap = ( gameEdit != NULL ) ? gameEdit->MapGetLoadedFile() : NULL;
#endif
	if( loadedMap == NULL )
	{
		common->Printf( "No map is loaded, so there is no map merge to list.\n" );
	}
	else if( loadedMap->GetPatchLog().Num() > 0 )
	{
		const idStrList& mergeLog = loadedMap->GetPatchLog();
		common->Printf( "The merge of the loaded map, %s:\n", loadedMap->GetName() );
		for( int i = 0; i < mergeLog.Num(); i++ )
		{
			common->Printf( "  %s\n", mergeLog[i].c_str() );
		}
	}
	common->Printf( "Limits: a same-path file shadows whole; an implicit decl made before its folder registers wins over every layer;\n"
					"a reload that drops a winning decl defaults it rather than restoring the loser.\n" );
}
//puncho end

/*
============
idFileSystemLocal::TouchFile_f

The only purpose of this function is to allow game script files to copy
arbitrary files furing an "fs_copyfiles 1" run.
============
*/
void idFileSystemLocal::TouchFile_f( const idCmdArgs& args )
{
	idFile* f;

	if( args.Argc() != 2 )
	{
		common->Printf( "Usage: touchFile <file>\n" );
		return;
	}

	f = fileSystemLocal.OpenFileRead( args.Argv( 1 ) );
	if( f )
	{
		fileSystemLocal.CloseFile( f );
	}
}

/*
============
idFileSystemLocal::TouchFileList_f

Takes a text file and touches every file in it, use one file per line.
============
*/
void idFileSystemLocal::TouchFileList_f( const idCmdArgs& args )
{

	if( args.Argc() != 2 )
	{
		common->Printf( "Usage: touchFileList <filename>\n" );
		return;
	}

	const char* buffer = NULL;
	idParser src( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGCONCAT | LEXFL_ALLOWMULTICHARLITERALS | LEXFL_ALLOWBACKSLASHSTRINGCONCAT );
	const int len = fileSystem->ReadFile( args.Argv( 1 ), ( void** )&buffer, NULL );
	if( len > 0 && buffer != NULL )
	{
		src.LoadMemory( buffer, len, args.Argv( 1 ) );
		if( src.IsLoaded() )
		{
			idToken token;
			while( src.ReadToken( &token ) )
			{
				common->Printf( "%s\n", token.c_str() );
				const bool captureToImage = false;
				common->UpdateScreen( captureToImage );
				idFile* f = fileSystemLocal.OpenFileRead( token );
				if( f )
				{
					fileSystemLocal.CloseFile( f );
				}
			}
		}
	}
	if( buffer != NULL )
	{
		fileSystem->FreeFile( const_cast<char*>( buffer ) );
	}
}

#if ENABLE_LEGACY_RESOURCES
/*
============
idFileSystemLocal::GenerateResourceCRCs_f

Generates a CRC checksum file for each .resources file.
============
*/
void idFileSystemLocal::GenerateResourceCRCs_f( const idCmdArgs& args )
{
	idLib::Printf( "Generating CRCs for resource files...\n" );

	std::unique_ptr<idFileList> baseResourceFileList( fileSystem->ListFiles( ".", ".resources" ) );
	if( baseResourceFileList.get() != NULL )
	{
		CreateCRCsForResourceFileList( *baseResourceFileList );
	}

	std::unique_ptr<idFileList> mapResourceFileList( fileSystem->ListFilesTree( "maps", ".resources" ) );
	if( mapResourceFileList.get() != NULL )
	{
		CreateCRCsForResourceFileList( *mapResourceFileList );
	}

	idLib::Printf( "Done generating CRCs for resource files.\n" );
}

/*
================
idFileSystemLocal::CreateCRCsForResourceFileList
================
*/
void idFileSystemLocal::CreateCRCsForResourceFileList( const idFileList& list )
{
	for( int fileIndex = 0; fileIndex < list.GetNumFiles(); ++fileIndex )
	{
		idLib::Printf( " Processing %s.\n", list.GetFile( fileIndex ) );

		std::unique_ptr<idFile_Memory> currentFile( static_cast<idFile_Memory*>( fileSystem->OpenFileReadMemory( list.GetFile( fileIndex ) ) ) );

		if( currentFile.get() == NULL )
		{
			idLib::Printf( " Error reading %s.\n", list.GetFile( fileIndex ) );
			continue;
		}

		const int64 fileLen64 = currentFile->Length64();
		uint32 resourceMagic = 0;
		int tableOffset = 0;
		int tableLength = 0;
		int maxEntries = 0;
		if( fileLen64 < 12 ||
			currentFile->ReadBig( resourceMagic ) != sizeof( resourceMagic ) ||
			currentFile->ReadBig( tableOffset ) != sizeof( tableOffset ) ||
			currentFile->ReadBig( tableLength ) != sizeof( tableLength ) ||
			!ResourceContainer_ValidateHeader( ( uint64 )fileLen64, resourceMagic, tableOffset, tableLength, maxEntries ) )
		{
			idLib::Printf( "Invalid resource file header, skipping %s.\n", list.GetFile( fileIndex ) );
			continue;
		}

		// Read in the table
		if( currentFile->Seek64( ( int64 )tableOffset, FS_SEEK_SET ) != 0 )
		{
			idLib::Printf( "Failed seeking resource table, skipping %s.\n", list.GetFile( fileIndex ) );
			continue;
		}

		int numFileResources = 0;
		if( currentFile->ReadBig( numFileResources ) != sizeof( numFileResources ) ||
			numFileResources < 0 || numFileResources > maxEntries )
		{
			idLib::Printf( "Invalid resource entry count %d, skipping %s.\n", numFileResources, list.GetFile( fileIndex ) );
			continue;
		}

		idList< idResourceCacheEntry > cacheEntries;
		cacheEntries.SetNum( numFileResources );

		bool entriesValid = true;
		for( int innerFileIndex = 0; innerFileIndex < numFileResources; ++innerFileIndex )
		{
			if( !cacheEntries[innerFileIndex].ReadValidated( currentFile.get(), ( uint64 )fileLen64 ) )
			{
				entriesValid = false;
				break;
			}
		}
		if( !entriesValid )
		{
			idLib::Printf( "Corrupt resource entry table, skipping %s.\n", list.GetFile( fileIndex ) );
			continue;
		}

		// All tables read and bounds-checked, now calculate each entry CRC.
		idTempArray< unsigned int > innerFileCRCs( numFileResources ); // DG: use int instead of long for 64bit compatibility
		const char* basePtr = currentFile->GetDataPtr();
		for( int innerFileIndex = 0; innerFileIndex < numFileResources; ++innerFileIndex )
		{
			const int entryLen = cacheEntries[innerFileIndex].length;
			if( entryLen == 0 )
			{
				innerFileCRCs[innerFileIndex] = CRC32_BlockChecksum( NULL, 0 );
			}
			else if( basePtr != NULL )
			{
				const char* innerFileDataBegin = basePtr + cacheEntries[innerFileIndex].offset;
				innerFileCRCs[innerFileIndex] = CRC32_BlockChecksum( innerFileDataBegin, ( size_t )entryLen );
			}
			else
			{
				innerFileCRCs[innerFileIndex] = 0;
			}
		}

		// Get the CRC for all the CRCs.
		const unsigned int totalCRC = CRC32_BlockChecksum( innerFileCRCs.Ptr(), innerFileCRCs.Size() ); // DG: use int instead of long for 64bit compatibility

		// Write the .crc file corresponding to the .resources file.
		idStr crcFilename = list.GetFile( fileIndex );
		crcFilename.SetFileExtension( ".crc" );
		std::unique_ptr<idFile> crcOutputFile( fileSystem->OpenFileWrite( crcFilename, "fs_basepath" ) );
		if( crcOutputFile.get() == NULL )
		{
			// RB: fixed potential crash because of "cannot pass objects of non-trivially-copyable type 'class idStr' through '...'"
			idLib::Printf( "Error writing CRC file %s.\n", crcFilename.c_str() );
			// RB end
			continue;
		}

		const uint32 CRC_FILE_MAGIC = 0xCC00CC00; // I just made this up, it has no meaning.
		const uint32 CRC_FILE_VERSION = 1;
		crcOutputFile->WriteBig( CRC_FILE_MAGIC );
		crcOutputFile->WriteBig( CRC_FILE_VERSION );
		crcOutputFile->WriteBig( totalCRC );
		crcOutputFile->WriteBig( numFileResources );
		crcOutputFile->WriteBigArray( innerFileCRCs.Ptr(), numFileResources );
	}
}
#endif

//puncho start - MP-A5 (K21)
/*
===========
idFileSystemLocal::ClearLayerSets

P1-M2: a directory's loose set is listed once and then kept up only by the engine's own writers (WriteFile,
OpenFileWrite, RenameFile), so a file added or removed outside the engine, or by RemoveFile, leaves a layer query
wrong until this runs: a top-level map parse, a decl reload, the in-engine map writers and the shadow report call it
first
===========
*/
void idFileSystemLocal::ClearLayerSets()
{
	idScopedCriticalSection lock( layerSetMutex );
	for( int i = 0; i <= MAX_MOD_LAYERS; i++ )
	{
		layerPaths[i].Clear();
		layerPathHash[i].Clear();
		layerDirs[i].Clear();
		layerDirHash[i].Clear();
	}
	BumpSearchPathGeneration();
}

/*
===========
idFileSystemLocal::FreeLayerSets
===========
*/
void idFileSystemLocal::FreeLayerSets()
{
	idScopedCriticalSection lock( layerSetMutex );
	for( int i = 0; i <= MAX_MOD_LAYERS; i++ )
	{
		layerPaths[i].Clear();
		layerPathHash[i].Free();
		layerDirs[i].Clear();
		layerDirHash[i].Free();
	}
	BumpSearchPathGeneration();
}

/*
===========
idFileSystemLocal::GetModList
===========
*/
void idFileSystemLocal::GetModList( idStrList& mods ) const
{
	mods.Clear();
	for( int layer = 1; layer < layerNames.Num(); layer++ )
	{
		mods.Append( layerNames[layer] );
	}
}

/*
===========
idFileSystem::SplitModList

fs_mods, a save's mod list and a joiner's all split here
===========
*/
void idFileSystem::SplitModList( const char* list, idStrList& mods )
{
	mods.Clear();
	while( list != NULL && *list != '\0' )
	{
		const char* comma = strchr( list, ',' );
		const int length = ( comma != NULL ) ? ( int )( comma - list ) : idStr::Length( list );
		idStr mod( list, 0, length );
		mod.Strip( ' ' );
		if( !mod.IsEmpty() )
		{
			mods.Append( mod );
		}
		list += ( comma != NULL ) ? length + 1 : length;
	}
}

/*
===========
idFileSystem::DiffModLists

The save check and the connect check name a mod list's difference the same way
===========
*/
void idFileSystem::DiffModLists( const idStrList& want, const idStrList& have, idStr& missing, idStr& extra )
{
	missing.Clear();
	extra.Clear();
	for( int pass = 0; pass < 2; pass++ )
	{
		const idStrList& from = ( pass == 0 ) ? want : have;
		const idStrList& other = ( pass == 0 ) ? have : want;
		idStr& out = ( pass == 0 ) ? missing : extra;
		for( int i = 0; i < from.Num(); i++ )
		{
			int j = 0;
			while( j < other.Num() && other[j].Icmp( from[i] ) != 0 )
			{
				j++;
			}
			if( j == other.Num() )
			{
				out += out.IsEmpty() ? "" : ",";
				out += from[i];
			}
		}
	}
}
//puncho end
