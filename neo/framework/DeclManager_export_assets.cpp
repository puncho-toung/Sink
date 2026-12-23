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

#if !defined( DMAP )

#include "DeclManager_local.h"
#include "../renderer/Image.h"
#include "../renderer/DXT/DXTCodec.h"
#include "../renderer/Color/ColorSpace.h"
#include "../renderer/CmdlineProgressbar.h"
#include "../renderer/NormalVariance.h"		// TRACK J ( WP-J12c ): R_NormalVarianceClearRedBlue

// RB begin
void idDeclManagerLocal::ExportImagesToTrenchBroom_f( const idCmdArgs& args )
{
	int totalImagesCount = 0;

	idFileList* files = fileSystem->ListFilesTree( "generated", ".bimage", true, true );

	CommandlineProgressBar progressBar( files->GetList().Num(), renderSystem->GetWidth(), renderSystem->GetHeight() );
	progressBar.Start();

	int	totalStart = Sys_Milliseconds();

	// ---- TRACK J ( the reviews of 2026-12-01, Neon 3 ): one picture a texture ----
	// a picture with a source has a mode-0 file ( foo#__0200 ) and, since image_mipFilter 1, a mode-1 one ( foo#__0200_m1;
	// a coverage map one at each threshold, foo#__1000_m1_cXX ), and all of them write the same _tb/foo.png. Their level 0,
	// the only one exported, is the same source picture encoded alike ( mode 1 changes the smaller levels: the farm's
	// exports in both modes agree byte for byte on every picture whose two files are of one use ), but only the file of
	// the current image_mipFilter is kept up to date with its source by the loads, so that one is exported: the current
	// mode's files first, then the others, each picture name written once. A file the format test below refuses writes
	// nothing and leaves its name to a sibling
	const bool exportMode1 = ( image_mipFilter.GetInteger() != 0 );
	idList<int> exportOrder;
	for( int pass = 0; pass < 2; pass++ )
	{
		for( int f = 0; f < files->GetList().Num(); f++ )
		{
			const char* hash = strchr( files->GetList()[ f ].c_str(), '#' );
			const bool fileMode1 = ( hash != NULL && idStr::FindText( hash, "_m1", false ) != -1 );
			if( ( fileMode1 == exportMode1 ) == ( pass == 0 ) )
			{
				exportOrder.Append( f );
			}
		}
	}
	idStrList exportedNames;
	idHashIndex exportedHash;
	int otherModeSkipped = 0;		// another mode's copy of a picture written
	int sameModeSkipped = 0;		// another file of a picture written in this mode: another use, or another coverage threshold
	// ---- END TRACK J ----

	for( int o = 0; o < exportOrder.Num(); o++ )
	{
		const int f = exportOrder[ o ];		// TRACK J ( Neon 3 )
		idStr imageName = files->GetList()[ f ];

		progressBar.Increment( true );

		if( idStr::Icmpn( imageName, "generated/images/env/maps/game/", 31 ) == 0 )
		{
			// skip HDR cache data
			continue;
		}

		if( idStr::FindText( imageName, "addnormals", false ) != -1 )
		{
			continue;
		}

		if( idStr::FindText( imageName, "heightmap", false ) != -1 )
		{
			continue;
		}

		if( idStr::FindText( imageName, "makealpha", false ) != -1 )
		{
			continue;
		}

		if( idStr::FindText( imageName, "makeintensity", false ) != -1 )
		{
			continue;
		}

		// ---- TRACK J ( WP-J12 ) ----
		// a normal map's _nv side file ( foo#__0300_nv ) is derived from its base, which is exported: both would write
		// the same _tb picture, the side file's through the plain DXT5 branch. WP-J12b's _nv2 files ( foo#__0300_nv2 ) too:
		// the search below is for "_nv" anywhere after the '#', not for the whole suffix
		const int generatedSuffix = imageName.Find( '#' );
		if( generatedSuffix >= 0 && idStr::FindText( imageName.c_str() + generatedSuffix, "_nv", false ) != -1 )
		{
			continue;
		}
		// the reviews of 2026-12-01 ( Neon 3 ): the picture's name, written once
		idStr exportStem = imageName;
		exportStem.StripLeadingOnce( "generated/images/" );
		const int exportStemEnd = exportStem.Find( '#' );
		if( exportStemEnd >= 0 )
		{
			exportStem.CapLength( exportStemEnd );
		}
		const int exportStemHash = idStr::IHash( exportStem.c_str() );
		bool exportedAlready = false;
		for( int e = exportedHash.First( exportStemHash ); e != -1 && !exportedAlready; e = exportedHash.Next( e ) )
		{
			exportedAlready = ( exportedNames[ e ].Icmp( exportStem ) == 0 );
		}
		if( exportedAlready )
		{
			const bool fileMode1 = ( generatedSuffix >= 0 && idStr::FindText( imageName.c_str() + generatedSuffix, "_m1", false ) != -1 );
			if( fileMode1 == exportMode1 )
			{
				sameModeSkipped++;
			}
			else
			{
				otherModeSkipped++;
			}
			continue;
		}
		// ---- END TRACK J ----

#if 0
		// only export decals for testing
		if( idStr::Icmpn( imageName, "generated/images/textures/decals/", 33 ) != 0 )
		{
			continue;
		}

		if( idStr::FindText( imageName, "a_pipecap2a_d", false ) != -1 )
		{
			totalImagesCount++;
		}
#endif


		idFileLocal bFile = fileSystem->OpenFileRead( imageName );
		if( bFile == NULL )
		{
			continue;
		}

		idBinaryImage im( imageName );
		const bool loaded = im.LoadFromGeneratedFile( bFile, FILE_NOT_FOUND_TIMESTAMP );

		if( loaded && im.NumImages() > 0 )
		{
			const bimageFile_t& imgHeader = im.GetFileHeader();
			const bimageImage_t& img = im.GetImageHeader( 0 );

			const byte* data = im.GetImageData( 0 );
			if( data == NULL || img.width <= 0 || img.height <= 0 || img.width > 32768 || img.height > 32768 )
			{
				continue;
			}

			if( ( imgHeader.format == FMT_DXT5 || imgHeader.format == FMT_DXT1 || imgHeader.format == FMT_BC7 || imgHeader.format == FMT_BC7_SRGB ) && ( imgHeader.colorFormat != CFM_GREEN_ALPHA ) )
			{
				//idLib::Printf( "Exporting image '%s'\n", imageName.c_str() );

				// RB: Images that are were DXT compressed and aren't multiples of 4 were padded out before compressing
				// however the idBinaryImageData stores the original input width and height.
				// We need multiples of 4 for the decompression routines

				int	dxtWidth = 0;
				int	dxtHeight = 0;
				if( imgHeader.format == FMT_DXT5 || imgHeader.format == FMT_DXT1 || imgHeader.format == FMT_BC7 || imgHeader.format == FMT_BC7_SRGB )
				{
					if( ( img.width & 3 ) || ( img.height & 3 ) )
					{
						dxtWidth = ( img.width + 3 ) & ~3;
						dxtHeight = ( img.height + 3 ) & ~3;
					}
					else
					{
						dxtWidth = img.width;
						dxtHeight = img.height;
					}
				}

				const int64 pixelCount = ( int64 )dxtWidth * ( int64 )dxtHeight;
				const int64 rgbaBytes64 = pixelCount * 4;
				const int64 blockBytes64 = ( int64 )( dxtWidth / 4 ) * ( int64 )( dxtHeight / 4 ) * 16;
				const int64 minDiskBytes64 = ( imgHeader.format == FMT_DXT1 ) ? ( blockBytes64 / 2 ) : blockBytes64;
				if( dxtWidth <= 0 || dxtHeight <= 0 || pixelCount <= 0 || rgbaBytes64 <= 0 || rgbaBytes64 > ( 256LL * 1024LL * 1024LL )
					|| blockBytes64 <= 0 || blockBytes64 > ( 256LL * 1024LL * 1024LL ) || ( int64 )img.dataSize < minDiskBytes64 )
				{
					continue;
				}

				idTempArray<byte> rgba( ( int )rgbaBytes64 );
				memset( rgba.Ptr(), 255, rgba.Size() );

				if( imgHeader.format == FMT_DXT1 )
				{
					idDxtDecoder dxt;
					dxt.DecompressImageDXT1( data, rgba.Ptr(), dxtWidth, dxtHeight );

					for( int i = 0; i < ( dxtWidth * dxtHeight ); i++ )
					{
						rgba[i * 4 + 3] = 255;
					}
				}
				else if( imgHeader.format == FMT_DXT5 )
				{
					idDxtDecoder dxt;

					if( imgHeader.colorFormat == CFM_NORMAL_DXT5 )
					{
						// ---- TRACK J ( WP-J12c ) ----
						// DecompressNormalMapDXT5 reads red as a rotation and blue as a scale, and a packed base's level 0
						// holds red 0 and blue 15 ( a scale of 16 ): a copy of its blocks with red and blue cleared in both
						// endpoints, as the encoders leave them, so a packed and a plain base export alike and a plain one
						// exports the same bytes as before
						const int blockBytes = ( dxtWidth / 4 ) * ( dxtHeight / 4 ) * 16;
						idTempArray<byte> plain( blockBytes );
						memcpy( plain.Ptr(), data, blockBytes );
						R_NormalVarianceClearRedBlue( plain.Ptr(), blockBytes );
						dxt.DecompressNormalMapDXT5( plain.Ptr(), rgba.Ptr(), dxtWidth, dxtHeight );
						// ---- END TRACK J ----

						for( int i = 0; i < ( dxtWidth * dxtHeight ); i++ )
						{
							rgba[i * 4 + 3] = 255;
						}
					}
					else if( imgHeader.colorFormat == CFM_YCOCG_DXT5 )
					{
						dxt.DecompressYCoCgDXT5( data, rgba.Ptr(), dxtWidth, dxtHeight );
						idColorSpace::ConvertCoCg_YToRGB( rgba.Ptr(), rgba.Ptr(), dxtWidth, dxtHeight );

						for( int i = 0; i < ( dxtWidth * dxtHeight ); i++ )
						{
							rgba[i * 4 + 3] = 255;
						}
					}
					else
					{
						dxt.DecompressImageDXT5( data, rgba.Ptr(), dxtWidth, dxtHeight );

						for( int i = 0; i < ( dxtWidth * dxtHeight ); i++ )
						{
							rgba[i * 4 + 3] = 255;
						}
					}
				}
				else if( imgHeader.format == FMT_BC7 || imgHeader.format == FMT_BC7_SRGB )
				{
					idDxtDecoder dxt;
					dxt.DecompressImageBC7( data, rgba.Ptr(), dxtWidth, dxtHeight );

					if( imgHeader.colorFormat == CFM_NORMAL_DXT5 )
					{
						for( int i = 0; i < ( dxtWidth * dxtHeight ); i++ )
						{
							const float nx = rgba[i * 4 + 3] / 255.0f * 2.0f - 1.0f;
							const float ny = rgba[i * 4 + 1] / 255.0f * 2.0f - 1.0f;
							float z = 1.0f - nx * nx - ny * ny;
							if( z < 0.0f )
							{
								z = 0.0f;
							}
							const float nz = idMath::Sqrt( z );
							rgba[i * 4 + 0] = idMath::Ftob( ( nx + 1.0f ) / 2.0f * 255.0f );
							rgba[i * 4 + 1] = idMath::Ftob( ( ny + 1.0f ) / 2.0f * 255.0f );
							rgba[i * 4 + 2] = idMath::Ftob( ( nz + 1.0f ) / 2.0f * 255.0f );
							rgba[i * 4 + 3] = 255;
						}
					}
					else
					{
						for( int i = 0; i < ( dxtWidth * dxtHeight ); i++ )
						{
							rgba[i * 4 + 3] = 255;
						}
					}
				}


				imageName.StripLeadingOnce( "generated/images/" );

				idStrStatic< MAX_OSPATH > exportName = "_tb/";
				exportName += imageName;
				int idx = exportName.Find( '#' );
				exportName.CapLength( idx );

				exportName.SetFileExtension( ".png" );

				if( dxtWidth != img.width || dxtHeight != img.height )
				{
					// scale DXT sized images back to the original size
					byte* scaled = R_Dropsample( rgba.Ptr(), dxtWidth, dxtHeight, img.width, img.height );

					if( img.width > 16 && img.height > 16 )
					{
						R_WritePNG( exportName, scaled, 4, img.width, img.height, "fs_basepath" );
					}
					else
					{
						exportName.SetFileExtension( ".tga" );
						R_WriteTGA( exportName, scaled, img.width, img.height, false, "fs_basepath" );
					}

					Mem_Free( scaled );
				}
				else
				{
					if( img.width > 16 && img.height > 16 )
					{
						R_WritePNG( exportName, rgba.Ptr(), 4, img.width, img.height, "fs_basepath" );
					}
					else
					{
						exportName.SetFileExtension( ".tga" );
						R_WriteTGA( exportName, rgba.Ptr(), img.width, img.height, false, "fs_basepath" );
					}
				}
				exportedHash.Add( exportStemHash, exportedNames.Append( exportStem ) );		// TRACK J ( Neon 3 )
			}
		}

		totalImagesCount++;
	}
	fileSystem->FreeFileList( files );

	int	totalEnd = Sys_Milliseconds();

	common->Printf( "----------------------------\n" );
	common->Printf( "Exported and decompressed %d images in %5.1f minutes.\n", totalImagesCount, ( totalEnd - totalStart ) / ( 1000.0f * 60 ) );
	// TRACK J ( the reviews of 2026-12-01, Neon 3 )
	common->Printf( "%d pictures written ( image_mipFilter %d's files first ); skipped as a picture written already: %d files of the other mode, %d of the same mode ( another use or coverage threshold )\n", exportedNames.Num(), exportMode1 ? 1 : 0, otherModeSkipped, sameModeSkipped );
}



void idDeclManagerLocal::ExportModelsToTrenchBroom_f( const idCmdArgs& args )
{
	extern idCVar postLoadExportModels;
	postLoadExportModels.SetBool( true );

	// avoid media cache
	com_editors |= EDITOR_EXPORTDEFS;

	int totalModelsCount = 0;
	int totalEntitiesCount = 0;

	idFileList* files = fileSystem->ListFilesTree( "generated", ".blwo|.base|.bmd5mesh", true, true );

	// the models FGD and the entityDefs it describes are written together, so both must open
	idStr fgdFileName;
	fgdFileName.Format( "_tb/fgd/DOOM-3-models.fgd" );
	idFileLocal fgdFile( fileSystem->OpenFileWrite( fgdFileName, "fs_basepath" ) );

	idStr defFileName;
	defFileName.Format( "def/_tb_models.def" );
	idFileLocal defFile( fileSystem->OpenFileWrite( defFileName, "fs_basepath" ) );

	if( fgdFile == NULL || defFile == NULL )
	{
		common->Warning( "Failed to write %s or %s", fgdFileName.c_str(), defFileName.c_str() );

		fileSystem->FreeFileList( files );
		com_editors &= ~EDITOR_EXPORTDEFS;
		postLoadExportModels.SetBool( false );
		return;
	}

	// FGD header
	fgdFile->Printf( "// DOOM 3 BFG models definition file (.fgd) generated by %s\n\n", ENGINE_VERSION );

	fgdFile->Printf( "@SolidClass color(0 0 0) = worldspawn : \"Every map should have exactly one worldspawn.\"\n[\n" );
	fgdFile->Printf( "\tspawnclass(string) readonly : \"\" : \"idWorldspawn\"\n" );
	fgdFile->Printf( "]\n\n" );

	fgdFile->Printf( "@SolidClass color(0 127 204) = func_static : \"A brush model that just sits there, doing nothing.  Can be used for conditional walls and models. When triggered, toggles between visible and hidden (see hide). Entity is non-solid when hidden.\"\n[\n" );
	FGD_WriteLinkProperties( fgdFile, false, false );
	fgdFile->Printf( "\tspawnclass(string) readonly : \"\" : \"idStaticEntity\"\n" );
	fgdFile->Printf( "\tsolid(choices) : \"whether the object should be solid or not.\" : 1%s", FGD_BOOL_CHOICES );
	fgdFile->Printf( "\tnoclipmodel(choices) : \"0 by default. Sets whether or not to generate a collision model for an ASE/LWO func_static at level load. (Set to 1 for stuff the player can't interact with. This will save memory.)\" : 0%s", FGD_BOOL_CHOICES );
	fgdFile->Printf( "\thide(choices) : \"whether the object should be visible when spawned. you need to set a value for triggering on/off to work\"%s", FGD_BOOL_CHOICES );
	fgdFile->Printf( "\tgui_noninteractive(choices) : \"any gui attached will not be interactive\"%s", FGD_BOOL_CHOICES );
	fgdFile->Printf( "\tinline(choices) : \"If true, turn the model into map geometry at dmap time\"%s", FGD_BOOL_CHOICES );
	fgdFile->Printf( "\tangles(string) : \"\" : \"0 0 0\"\n" );
	fgdFile->Printf( "\tgui(string) : \"gui attached to this static, gui2 and gui3 also work\"\n" );
	fgdFile->Printf( "\tgui_demonic(string) : \"demonic gui attached to this statit, gui_demonic2 and gui_demonic3 also work\"\n]\n\n" );

	// the size matches misc_model's editor_mins/maxs in def/_tb_helpers.def
	fgdFile->Printf( "@PointClass base(func_static) color(0 127 204) size(-8 -8 0, 8 8 16) model({{\n\tproxymodel -> { \"path\": proxymodel },\n\t{ \"path\": model }\n}}) = misc_model : \"Just a model\"\n[\n" );
	FGD_WriteLinkProperties( fgdFile, false, false );
	fgdFile->Printf( "\tangles(string) : \"\" : \"0 0 0\"\n" );
	fgdFile->Printf( "\tmodel(string) : \"Model Selection (ex mapobjects/model.obj)\"\n" );
	fgdFile->Printf( "\tproxymodel(string) : \"A proxy model in OBJ file format automatically set by RBDoom so it can be displayed in TrenchBroom\"\n" );
	fgdFile->Printf( "]\n\n" );

	fgdFile->Printf( "@PointClass base(misc_model) = auto_generated_model : \"Entity definition for a specific model\" []\n\n" );

	// DEF header
	defFile->Printf( "// DOOM 3 BFG models definition file (.def) generated by %s\n\n", ENGINE_VERSION );

	idStrList emittedNames;
	idHashIndex emittedHash;

	for( int f = 0; f < files->GetList().Num(); f++ )
	{
		totalModelsCount++;

		idStr modelName = files->GetList()[ f ];
		modelName.StripLeadingOnce( "generated/rendermodels/" );

		idStr ext;
		modelName.ExtractFileExtension( ext );

		bool dynamicModel = false;

		if( ext.Icmp( "blwo" ) == 0 )
		{
			modelName.SetFileExtension( "lwo" );
		}

		if( ext.Icmp( "base" ) == 0 )
		{
			modelName.SetFileExtension( "ase" );
		}

		if( ext.Icmp( "bdae" ) == 0 )
		{
			modelName.SetFileExtension( "dae" );
		}

		if( ext.Icmp( "bmd5mesh" ) == 0 )
		{
			modelName.SetFileExtension( "md5mesh" );
			dynamicModel = true;
		}

		// skip TB specific helper models
		if( idStr::Icmpn( modelName, "_tb", 3 ) == 0 )
		{
			continue;
		}

		idStrStatic< MAX_OSPATH > entityName;
		{
			idStr entityPath = modelName;
			/*
			if( idStr::Icmpn( entityPath, "models/mapobjects", 17 ) == 0 )
			{
				entityPath.StripLeadingOnce( "models/mapobjects" );

				entityName = "mob";
				entityName.AppendPath( entityPath );
			}
			else
			*/
			{
				entityPath.StripLeadingOnce( "models" );

				entityName = "genmodel";
				entityName.AppendPath( entityPath );
			}

			entityName.BackSlashesToSlashes();
			entityName.ReplaceChar( '/', '_' );
			entityName.ReplaceChar( '(', '_' );
			entityName.ReplaceChar( ')', '_' );
			entityName.StripFileExtension();

			// MakeNameCanonical cuts a decl name at its last '.', so a dotted directory would alias two entityDefs
			entityName.ReplaceChar( '.', '_' );
		}

		// two source models can flatten to the same name; keep the first: the decl manager ignores a second
		// entityDef of a name, TrenchBroom would keep the last and warn. Checked before FindModel, so the
		// skipped model is not loaded and cannot overwrite the kept one's _tb/*.obj of the same stem.
		const int nameKey = emittedHash.GenerateKey( entityName.c_str(), false );
		bool duplicate = false;
		for( int i = emittedHash.First( nameKey ); i != -1; i = emittedHash.Next( i ) )
		{
			if( emittedNames[ i ].Icmp( entityName ) == 0 )
			{
				duplicate = true;
				break;
			}
		}

		if( duplicate )
		{
			idLib::Printf( "Skipping model '%s', entity '%s' was already written\n", modelName.c_str(), entityName.c_str() );
			continue;
		}

		idLib::Printf( "Exporting model '%s'\n", modelName.c_str() );

		// make an OBJ version of the model for TrenchBroom
		idRenderModel* renderModel = renderModelManager->FindModel( modelName );

#if 0
		if( idStr::Icmpn( modelName, "models/mapobjects", 17 ) != 0 )
		{
			continue;
		}
#endif

		if( idStr::Icmpn( modelName, "models/items", 12 ) == 0 )
		{
			continue;
		}

		if( idStr::Icmpn( modelName, "models/particles", 16 ) == 0 )
		{
			continue;
		}

		if( idStr::Icmpn( modelName, "models/weapons", 14 ) == 0 )
		{
			continue;
		}

		idBounds bounds = renderModel->Bounds();
		bounds[0].Snap();
		bounds[1].Snap();

		// put model as mapobject into the models FGD
		if( !renderModel->IsDefaultModel() && bounds.GetVolume() > 0 && bounds.GetRadius() < 1400 )
		{
			idStrStatic< MAX_OSPATH > originalModelFileName;
			originalModelFileName = modelName;

			idStrStatic< MAX_OSPATH > exportedModelFileName;
			exportedModelFileName = "_tb/";
			exportedModelFileName.AppendPath( modelName );
			exportedModelFileName.SetFileExtension( ".obj" );

			const idStr fgdModelFileName = FGD_CleanString( exportedModelFileName );

			fgdFile->Printf( "@PointClass " );

#if 0
			if( bounds.GetVolume() > 0 )
			{
				fgdFile->Printf( "size(%i %i %i, %i %i %i) ",
								 int( bounds[0].x ), int( bounds[0].y ), int( bounds[0].z ),
								 int( bounds[1].x ), int( bounds[1].y ), int( bounds[1].z ) );
			}
//#else
			//fgdFile->Printf( "size(-8 -8 0, 8 8 16) " );
#endif

			fgdFile->Printf( "base(auto_generated_model) model({ \"path\": \"%s\" }) = %s : \"Display entity\"\n[\n", fgdModelFileName.c_str(), entityName.c_str() );
			//fgdFile->Printf( "[\n\t angles(string) : \"\" : \"0 0 0\"\n]\n\n");
			fgdFile->Printf( "\tproxymodel(string) : \"\" : \"%s\"\n", fgdModelFileName.c_str() );
			fgdFile->Printf( "\tmodel(string) : \"\" : \"%s\"\n", FGD_CleanString( originalModelFileName ).c_str() );
			fgdFile->Printf( "]\n\n", exportedModelFileName.c_str() );


			// write .def file for Doom
			//defFile->Printf( "base(auto_generated_model) model({ \"path\": \"%s\" }) = %s : \"Display entity\"\n[\n", exportedModelFileName.c_str(), entityName.c_str() );

			defFile->Printf( "entityDef %s\n{\n", entityName.c_str() );
			defFile->Printf( "\t \"inherit\"        \"misc_model\"\n" );
			defFile->Printf( "\t \"proxymodel\"     \"%s\"\n", exportedModelFileName.c_str() );
			defFile->Printf( "\t \"model\"          \"%s\"\n", originalModelFileName.c_str() );
#if 0
			if( bounds.GetVolume() > 0 )
			{
				defFile->Printf( "\t \"editor_mins\"     \"%i %i %i\"\n", int( bounds[0].x ), int( bounds[0].y ), int( bounds[0].z ) );
				defFile->Printf( "\t \"editor_maxs\"     \"%i %i %i\"\n", int( bounds[1].x ), int( bounds[1].y ), int( bounds[1].z ) );
			}
#endif
			defFile->Printf( "}\n\n", exportedModelFileName.c_str() );

			// only a written entity claims its name
			emittedHash.Add( nameKey, emittedNames.Append( entityName ) );
			totalEntitiesCount++;
		}


	}
	fileSystem->FreeFileList( files );

	com_editors &= ~EDITOR_EXPORTDEFS;
	postLoadExportModels.SetBool( false );

	fgdFile->Flush();

	common->Printf( "\nFGD written to %s\n", fgdFileName.c_str() );
	common->Printf( "----------------------------\n" );
	common->Printf( "Wrote %d Entities.\n", totalEntitiesCount );
	common->Printf( "Wrote %d Models.\n", totalModelsCount );

	common->FatalError( "Exporting successful, need to restart manually" );
}


static idMapBrush* MakeUnitBrush( const idVec3& origin, const idVec3& scale, bool border )
{
	/*
	TrenchBroom

	// brush 0
	{
	( -1 -64 -16 ) ( -1 -63 -16 ) ( -1 -64 -15 ) rock/lfwall15_lanrock1 [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
	( -64 -1 -16 ) ( -64 -1 -15 ) ( -63 -1 -16 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
	( -64 -64 -1 ) ( -63 -64 -1 ) ( -64 -63 -1 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
	( 64 64 1 ) ( 64 65 1 ) ( 65 64 1 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
	( 64 1 16 ) ( 65 1 16 ) ( 64 1 17 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
	( 1 64 16 ) ( 1 64 17 ) ( 1 65 16 ) rock/lfwall15_lanrock1 [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
	}
	*/

	const char* tbUnitBrush = R"(
( -1 -64 -16 ) ( -1 -63 -16 ) ( -1 -64 -15 ) rock/lfwall15_lanrock1 [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
( -64 -1 -16 ) ( -64 -1 -15 ) ( -63 -1 -16 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
( -64 -64 -1 ) ( -63 -64 -1 ) ( -64 -63 -1 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
( 64 64 1 ) ( 64 65 1 ) ( 65 64 1 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
( 64 1 16 ) ( 65 1 16 ) ( 64 1 17 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
( 1 64 16 ) ( 1 64 17 ) ( 1 65 16 ) rock/lfwall15_lanrock1 [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
}
}
)";

	idLexer src( LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );

	src.LoadMemory( tbUnitBrush, strlen( tbUnitBrush), "DoomEdit Brush" );
	idMapBrush* brush = idMapBrush::ParseValve220( src, origin );

	idMat3 axis;
	axis.Identity();

	// unit brush is not really a unit brush but 2, 2, 2
	axis[0][0] = scale.x * 0.5f;
	axis[1][1] = scale.y * 0.5f;
	axis[2][2] = scale.z * 0.5f;

	idMat4 transform( axis, origin );

	for( int i = 0; i < brush->GetNumSides(); i++ )
	{
		auto side = brush->GetSide( i );

		if( border )
		{
			side->SetMaterial( "textures/decals/achtung" );
		}

		side->planepts[0] *= transform;
		side->planepts[1] *= transform;
		side->planepts[2] *= transform;
		side->ClearPlanePointsDouble();	//puncho - Phase 2C P2.4: the transformed float points are the side's points
	}

	return brush;
}

static idMapBrush* MakeCharBrush( const idVec3& brushOrigin, const idVec3& uvOrigin, int ch )
{

	const char* tbLetterBrush = R"(
( 0 -1 7 ) ( 0 0 7 ) ( 0 -1 8 ) common/nodraw [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
( 0 -1 7 ) ( 0 -1 8 ) ( 1 -1 7 ) decals/alphabet6 [ 1 0 0 64 ] [ 0 0 -1 -224 ] 0 0.25 0.25
( 0 -1 0 ) ( 1 -1 0 ) ( 0 0 0 ) common/nodraw [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
( 11 0 8 ) ( 11 1 8 ) ( 12 0 8 ) common/nodraw [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
( 11 0 8 ) ( 12 0 8 ) ( 11 0 9 ) common/nodraw [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
( 8 0 8 ) ( 8 0 9 ) ( 8 1 8 ) common/nodraw [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
}
}
)";

	idLexer src( LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );

	src.LoadMemory( tbLetterBrush, strlen( tbLetterBrush), "DoomEdit Brush" );
	idMapBrush* brush = idMapBrush::ParseValve220( src, brushOrigin );

	for( int i = 0; i < brush->GetNumSides(); i++ )
	{
		auto side = brush->GetSide( i );

		side->planepts[0] += brushOrigin;
		side->planepts[1] += brushOrigin;
		side->planepts[2] += brushOrigin;
		side->ClearPlanePointsDouble();	//puncho - Phase 2C P2.4: the moved float points are the side's points
	}

	// letter coordinates in the texture
	int row = 0;
	int col = 0;

	ch &= 255;

	if( ch >= 'A' && ch <= 'Z' )
	{
		ch -= 'A';

		col = ch & 7;
		row = ch / 8;
	}
	else if( ch >= 'a' && ch <= 'z' )
	{
		ch = ch - 'a' + 3;

		col = ch & 7;
		row = ch & 7;
	}

	// base offset moves from world to local coords
	// brush is 8x1x8 but due to scaling texcoords are shifted by 32
	idVec2i baseOffset;
	baseOffset.x = -uvOrigin.x * 4;
	baseOffset.y = -uvOrigin.z * 4 + 32;

	auto side = brush->GetSide( 1 );
	side->texValve[ 0 ][ 3 ] = baseOffset.x + col * 32;
	side->texValve[ 1 ][ 3 ] = baseOffset.y + row * 32;

	return brush;
}


idMapEntity*  MakeNamePlateFuncStatic( idMapFile* mapFile, float x, float y, float topHeight, const idStr& origTitle )
{
	idMapEntity* mapEnt = new( TAG_SYSTEM ) idMapEntity();
	mapFile->AddEntity( mapEnt );

	idStrStatic< MAX_OSPATH > entityName;
	entityName.Format( "info_board_%d", mapFile->GetNumEntities() );

	mapEnt->epairs.Set( "classname", "func_static" );
	mapEnt->epairs.Set( "name", entityName );
	mapEnt->epairs.Set( "model", entityName );


#if 1
	// add folder name as brushes
	idStr title = origTitle;
	title.ToUpper();

	int numSlashes = 0;
	int wordLen = 0;
	for( int i = 0; i < title.Length(); i++ )
	{
		//float x = categoryPositions[ c ].x + category->modelGroupPositions[ g ].x;
		//float y = -categoryPositions[ c ].y - category->modelGroupPositions[ g ].y;// - group->totalSize.y;

		idVec3 brushOrigin;
		brushOrigin.x = x + wordLen * 8;
		brushOrigin.y = y;
		brushOrigin.z = topHeight - numSlashes * 8;

		idVec3 uvOrigin;
		uvOrigin.x = x + wordLen * 8;
		uvOrigin.y = y;
		uvOrigin.z = topHeight + numSlashes * 8;

		wordLen++;
		if( title[ i ] == '/' )
		{
			numSlashes++;
			wordLen = 0;
			continue;
		}

		idMapBrush* ch = MakeCharBrush( brushOrigin, uvOrigin, title[ i ] );
		mapEnt->AddPrimitive( ch );
	}
#else
	idVec3 origin;
	origin.x = outputPositions[ g ].x + group->totalSize.x * 0.5;
	origin.y = outputPositions[ g ].y;
	origin.z = 128;

	mapEnt->epairs.Set( "classname", "misc_model" );
	mapEnt->epairs.Set( "model", "_tb/models/mapobjects/signs/ceilingsign/ceilingsign.obj" );
	mapEnt->epairs.Set( "gui", "guis/signs/directional.gui" );
	mapEnt->epairs.Set( "gui_parm1", group->folder );
#endif

	return mapEnt;
}


struct EntityInfo_t
{
	idBounds		bounds;
	idMapEntity*	entity;
	idVec2i			packedPos;
};

// leaf node that actually contains model files
struct ModelsGroup_t
{
	idStrStatic< MAX_OSPATH >			path;			// e.g. models/mapobjects/doors/jumbodoor/
	idList<EntityInfo_t*, TAG_SYSTEM>	entityList;		// model files in that folder
	idVec2i								totalSize;
};

// higher level folder node
struct Category_t
{
	Category_t( const char* name )
	{
		tagNames.AddUnique( name );
		totalSize.x = 0;
		totalSize.y = 0;
	}

	// data
	idStrList							tagNames;		// e.g. hell, delta, cpu
	idList<ModelsGroup_t*, TAG_SYSTEM>	modelGroups;
	idList<idVec2i>						modelGroupPositions;
	idVec2i								totalSize;

	// tree
	//idList<Category_t*, TAG_SYSTEM>		subFolders;
};

void RectAllocator( const idList<idVec2i>& inputSizes, idList<idVec2i>& outputPositions, idVec2i& totalSize, const int START_MAX = 16384, const int imageMax = -1 );
float RectPackingFraction( const idList<idVec2i>& inputSizes, const idVec2i totalSize );

void RectAllocatorBinPack2D( const idList<idVec2i>& inputSizes, const idStrList& inputNames, idList<idVec2i>& outputPositions, idVec2i& totalSize, const int START_MAX );


// uses BFG Rectangle Atlas packer to pack models in 3D
void idDeclManagerLocal::MakeZooMapForModels_f( const idCmdArgs& args )
{
	int totalModelsCount = 0;
	int totalEntitiesCount = 0;

	idFileList* files = fileSystem->ListFilesTree( "generated", ".blwo|.base|.bglb|.bobj|.bmd5mesh", true, true );

	idStr mapName( "maps/zoomaps/zoo_models.map" );
	idMapFile mapFile;

	idMapEntity* worldspawn = new( TAG_SYSTEM ) idMapEntity();
	mapFile.AddEntity( worldspawn );
	worldspawn->epairs.Set( "classname", "worldspawn" );

	idStrList ignoreList;

	// non modular models, should probably a .cfg or .ini defined by an artist
	ignoreList.AddUnique( "models/mapobjects/alphalabs3/vagary/vagary_webs" );
	ignoreList.AddUnique( "models/mapobjects/caves/caves1_1" );
	ignoreList.AddUnique( "models/mapobjects/caves/caves1_2a" );
	ignoreList.AddUnique( "models/mapobjects/caves/caves1_6" );
	ignoreList.AddUnique( "models/mapobjects/caves/caves1_7" );
	ignoreList.AddUnique( "models/mapobjects/caves/caves2_" );
	ignoreList.AddUnique( "models/mapobjects/caves/cav_corns" );
	ignoreList.AddUnique( "models/mapobjects/com/com_underground1" );
	ignoreList.AddUnique( "models/mapobjects/cpu/cpu_hell2" );
	ignoreList.AddUnique( "models/mapobjects/cpu/cpu_hell3" );
	ignoreList.AddUnique( "models/mapobjects/cpu/cpu_hell4" );
	ignoreList.AddUnique( "models/mapobjects/cpu/sab_lightning1" );
	ignoreList.AddUnique( "_clip" );
	ignoreList.AddUnique( "models/mapobjects/delta3/hellgoo_door1/hellgoo_door1" );
	ignoreList.AddUnique( "models/mapobjects/delta3/hellgoo_elev2/hellgoo_elev2" );
	ignoreList.AddUnique( "models/mapobjects/deltax/hall_hellgrowth" );
	ignoreList.AddUnique( "models/mapobjects/deltax/room1_hellgrowth" );
	ignoreList.AddUnique( "models/mapobjects/erebus/berzerker_hellgoo_2" );
	ignoreList.AddUnique( "models/mapobjects/erebus/erebus2_puzzle_cavea_lo" );
	ignoreList.AddUnique( "models/mapobjects/erebus/erebus4_cave" );
	ignoreList.AddUnique( "models/mapobjects/erebus/erebus_cave2_puzzle_cave2" );
	ignoreList.AddUnique( "models/mapobjects/erebus/erebus_cave2_room1" );
	ignoreList.AddUnique( "models/mapobjects/erebus/erebus_cave2_room2" );
	ignoreList.AddUnique( "models/mapobjects/erebus/erebus_lounge_ceiling" );
	ignoreList.AddUnique( "models/mapobjects/erebus/mp_hellshaft" );
	ignoreList.AddUnique( "models/mapobjects/exis/exis_terrain" );
	ignoreList.AddUnique( "models/mapobjects/exis/existel_railing" );
	ignoreList.AddUnique( "models/mapobjects/hangar/hangar1tower" );
	ignoreList.AddUnique( "models/mapobjects/hangar/pillar1" );
	ignoreList.AddUnique( "models/mapobjects/hell/delta5/doora/eyeskin_b" );
	ignoreList.AddUnique( "models/mapobjects/hell/delta5/doorb/hornskin" );
	ignoreList.AddUnique( "models/mapobjects/hell/doom3ex/phobos/d3ex_goo_1a" );
	ignoreList.AddUnique( "models/mapobjects/hell/maggotroom/worm" );
	ignoreList.AddUnique( "models/mapobjects/hell/site3/fleshtube1/fleshtube_01" );
	ignoreList.AddUnique( "models/mapobjects/hell/site3/landscapesradar/canyona" );
	ignoreList.AddUnique( "models/mapobjects/hell/site3/birthhole" );
	ignoreList.AddUnique( "models/mapobjects/hell/guardian_lightning2" );
	ignoreList.AddUnique( "models/mapobjects/hell/hellhalldown3" );
	ignoreList.AddUnique( "models/mapobjects/hell/mancroomfloor" );
	ignoreList.AddUnique( "models/mapobjects/hell/vagarycave" );
	ignoreList.AddUnique( "models/mapobjects/hell/vagarycavehall" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/d3xp_brokensteps" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/d3xp_brokenwall" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/d3xp_hallcorner" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/d3xp_rock" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/d3xp_staircave2" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/d3xp_temple_rubble" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/hellhole_cave" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/hellhole_coffinbricks2" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/hellhole_crushstairs" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/hellhole_firstroom" );
	ignoreList.AddUnique( "models/mapobjects/hellhole/hellhole_secondroom" );
	ignoreList.AddUnique( "models/mapobjects/mc_underground/outside/mc_ug_out3" );
	ignoreList.AddUnique( "models/mapobjects/phobos/berg_lightning_fx" );
	ignoreList.AddUnique( "models/mapobjects/phobos/phobos1_brockerybeef" );
	ignoreList.AddUnique( "models/mapobjects/phobos/phobos_cave" );
	ignoreList.AddUnique( "models/mapobjects/recycle/skybridge/skybridge_clip" );
	ignoreList.AddUnique( "models/mapobjects/recycle/mancubusroom" );
	ignoreList.AddUnique( "models/mapobjects/recycle/rec1bigfloor" );
	ignoreList.AddUnique( "models/mapobjects/recycle/rec1cave1" );
	ignoreList.AddUnique( "models/mapobjects/recycle/rec1sfloor" );
	ignoreList.AddUnique( "models/mapobjects/recycle/rec1sfloorgoop" );
	ignoreList.AddUnique( "models/mapobjects/recycle/rec1tunnel1" );
	ignoreList.AddUnique( "models/mapobjects/ruins/ruin_wire" );
	ignoreList.AddUnique( "models/mapobjects/site/site3_exitpit" );
	ignoreList.AddUnique( "models/mapobjects/site/site3_tunnel" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hell1ceiling1" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hell1floor" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hell1hall1" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hell1hall1ceiling" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hell1hall" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hell1lasthall" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hellcaves_1ahall" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hellcaves_" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hellcaveshole1" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hellhalldown2" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/hornramp2" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/map10_hell1" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/map10_hell2" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/map10_hell3" );
	ignoreList.AddUnique( "models/mapobjects/hell/pillar/pillar_hellrock_a" );
	ignoreList.AddUnique( "models/mapobjects/hell/pillar/pillar_hellrock_b" );
	ignoreList.AddUnique( "models/mapobjects/hell/pillar/pillar_hellrock_c" );
	ignoreList.AddUnique( "models/mapobjects/ruins/pillarbroke" );
	ignoreList.AddUnique( "models/mapobjects/delta3/teleporter_warpfx/betrugger_lightning" );
	ignoreList.AddUnique( "models/mapobjects/steve_temp/map10_hell_smoke" );
	ignoreList.AddUnique( "models/mapobjects/phobos/bridge/bridge_roof_1" );
	ignoreList.AddUnique( "models/mapobjects/phobos/bridge/bridge_wall_1" );
	ignoreList.AddUnique( "models/mapobjects/phobos/bridge/bridge_wall_2" );

	// TODO generate these procedurally
	idList<Category_t*> categories;
	categories.Append( new Category_t( "nocategory" ) ); // collect here that doesn't fit
	categories.Append( new Category_t( "delta" ) );
	categories.Append( new Category_t( "erebus" ) );
	categories.Append( new Category_t( "phobos" ) );
	categories.Append( new Category_t( "cpu" ) );

	auto hellCat = new Category_t( "hell" );
	hellCat->tagNames.AddUnique( "goo" );
	hellCat->tagNames.AddUnique( "steve_temp" );
	categories.Append( hellCat );
	categories.Append( new Category_t( "caves" ) );
	categories.Append( new Category_t( "ruins" ) );

	categories.Append( new Category_t( "door" ) );
	categories.Append( new Category_t( "outside" ) );
	
	auto teleCat = new Category_t( "teleporter" );
	teleCat->tagNames.AddUnique( "tele" );
	categories.Append( teleCat );

	auto liftCat = new Category_t( "elevator" );
	liftCat->tagNames.AddUnique( "lift" );
	categories.Append( liftCat );

	categories.Append( new Category_t( "railing" ) );
	categories.Append( new Category_t( "pipe" ) );
	categories.Append( new Category_t( "ladder" ) );
	


	// collect all folders that actually contain models and sort them into categories

	idHashTable<ModelsGroup_t*> entitiesPerFolder;

	for( int f = 0; f < files->GetList().Num() /*&& totalEntitiesCount < 100*/; f++ )
	{
		totalModelsCount++;

		idStr modelName = files->GetList()[ f ];
		modelName.StripLeadingOnce( "generated/rendermodels/" );

		idStr ext;
		modelName.ExtractFileExtension( ext );

		bool dynamicModel = false;

		if( ext.Icmp( "blwo" ) == 0 )
		{
			modelName.SetFileExtension( "lwo" );
		}

		if( ext.Icmp( "base" ) == 0 )
		{
			modelName.SetFileExtension( "ase" );
		}

		if( ext.Icmp( "bglb" ) == 0 )
		{
			modelName.SetFileExtension( "glb" );
		}

		if( ext.Icmp( "bobj" ) == 0 )
		{
			modelName.SetFileExtension( "obj" );
		}

		if( ext.Icmp( "bmd5mesh" ) == 0 )
		{
			modelName.SetFileExtension( "md5mesh" );
			dynamicModel = true;
		}

		// skip TB specific helper models
		if( idStr::Icmpn( modelName, "_tb", 3 ) == 0 )
		{
			continue;
		}

		idRenderModel* renderModel = renderModelManager->FindModel( modelName );

		// skip non modular models
		bool ignore = false;
		for( int i = 0; i < ignoreList.Num(); i++ )
		{
			const char* ignoreStr = ignoreList[ i ].c_str();
			if( modelName.Find( ignoreStr ) != -1 )
			{
				ignore = true;
				break;
			}
		}

		if( ignore )
		{
			continue;
		}

#if 1
		// discard everything that is not a mapobjects model
		if( idStr::Icmpn( modelName, "models/mapobjects", 17 ) != 0 )
		{
			continue;
		}
#endif
	
		/*
		if( idStr::Icmpn( modelName, "models/mapobjects/caves", 23 ) == 0 )
		{
			continue;
		}
		*/

		if( idStr::Icmpn( modelName, "models/items", 12 ) == 0 )
		{
			continue;
		}

		if( idStr::Icmpn( modelName, "models/particles", 16 ) == 0 )
		{
			continue;
		}

		if( idStr::Icmpn( modelName, "models/weapons", 14 ) == 0 )
		{
			continue;
		}

		idStr directory = modelName;
		directory.StripFilename();

		// find models group or create it
		ModelsGroup_t** groupptrptr = nullptr;
		ModelsGroup_t* group = nullptr;
		if( !entitiesPerFolder.Get( directory, &groupptrptr ) )
		{
			group = new( TAG_SYSTEM ) ModelsGroup_t;
			group->path = directory;

			entitiesPerFolder.Set( directory, group );
		}
		else
		{
			group = *groupptrptr;
		}

		idBounds bounds = renderModel->Bounds();

		// put model as mapobject into the models FGD
		if( !renderModel->IsDefaultModel() && bounds.GetVolume() > 0 && bounds.GetRadius() < 1400 )
		{
			idMapEntity* mapEnt = new( TAG_SYSTEM ) idMapEntity();
			mapFile.AddEntity( mapEnt );

			idStrStatic< MAX_OSPATH > entityName;
			entityName.Format( "misc_model_%d", mapFile.GetNumEntities() );

			mapEnt->epairs.Set( "classname", "misc_model" );
			mapEnt->epairs.Set( "name", entityName );
			
			// .glb models are the fastest to load into TrenchBroom so skip proxymodel
			if( ext.Icmp( "bglb" ) != 0 )
			{
				// build TB compatible model name
				idStrStatic< MAX_OSPATH > exportedModelFileName;
				exportedModelFileName = "_tb/";
				exportedModelFileName.AppendPath( modelName );
				exportedModelFileName.SetFileExtension( ".obj" );

				mapEnt->epairs.Set( "proxymodel", exportedModelFileName );
			}
			
			mapEnt->epairs.Set( "model", modelName );

			EntityInfo_t* entInfo = new( TAG_SYSTEM ) EntityInfo_t;
			entInfo->bounds = bounds;
			entInfo->entity = mapEnt;

			group->entityList.Append( entInfo );

			totalEntitiesCount++;
		}
	}
	fileSystem->FreeFileList( files );


	// BinPack2D is better, more efficient and can with all really big models but looks worse than the simple rectangle packer
	const bool useBinpack2D = false;

	// pack models by 2D AABB inside of a folder
	for( int g = 0; g < entitiesPerFolder.Num(); g++ )
	{
		ModelsGroup_t* group = *entitiesPerFolder.GetIndex( g );

		idList<idVec2i>	inputSizes;
		idStrList		inputNames;
		inputSizes.SetNum( group->entityList.Num() );
		for( int e = 0; e < group->entityList.Num(); e++ )
		{
			EntityInfo_t* entInfo = group->entityList[ e ];

			idBounds& b = entInfo->bounds;
			const int offset = 64;
			idVec2i allocSize( ( b[1][0] - b[0][0] ) + offset, ( b[1][1] - b[0][1] ) + offset );

			//idLib::Printf( "model size %ix%i in '%s'\n", allocSize.x, allocSize.y, group->folder.c_str() );

			inputSizes[ e ] = allocSize;
			inputNames.Append( entInfo->entity->epairs.GetString( "model" ) );
		}

		idList<idVec2i>	outputPositions;
		idVec2i	totalSize;

		if( useBinpack2D )
		{
			RectAllocatorBinPack2D( inputSizes, inputNames, outputPositions, totalSize, 1 << 17 );
		}
		else
		{
			RectAllocator( inputSizes, outputPositions, totalSize, 1 << 14 );
		}

		group->totalSize = totalSize;

		for( int e = 0; e < group->entityList.Num(); e++ )
		{
			EntityInfo_t* entInfo = group->entityList[ e ];

			entInfo->packedPos = outputPositions[ e ];
		}
	}

	// assign model folders to categories
	for( int g = 0; g < entitiesPerFolder.Num(); g++ )
	{
		ModelsGroup_t* group = *entitiesPerFolder.GetIndex( g );

		bool inserted = false;
		for( int i = 1; i < categories.Num(); i++ )
		{
			Category_t* category = categories[ i ];

			for( int j = 0; j < category->tagNames.Num(); j++ )
			{
				if( group->path.Find( category->tagNames[ j ], false ) != -1 )
				{
					category->modelGroups.Append( group );
					inserted = true;
					break;
				}
			}
		}

		if( !inserted )
		{
			categories[ 0 ]->modelGroups.Append( group );
		}
	}

	// pack folders in categories
	for( int i = 0; i < categories.Num(); i++ )
	{
		Category_t* category = categories[ i ];
		
		idList<idVec2i>	inputSizes;
		inputSizes.SetNum( category->modelGroups.Num() );
		idStrList		inputNames;

		for( int g = 0; g < category->modelGroups.Num(); g++ )
		{
			ModelsGroup_t* group = category->modelGroups[ g ];

			const int offset = 256;
			idVec2i allocSize( group->totalSize.x + offset, group->totalSize.y + offset );

			//idLib::Printf( "folder '%s' size %ix%i\n", group->path.c_str(), allocSize.x, allocSize.y );

			inputSizes[ g ] = allocSize;
			inputNames.Append( group->path );
		}
		
		idVec2i	totalSize;

		if( useBinpack2D )
		{
			RectAllocatorBinPack2D( inputSizes, inputNames, category->modelGroupPositions, totalSize, 1 << 17 );
		}
		else
		{
			RectAllocator( inputSizes, category->modelGroupPositions, totalSize, 1 << 14 );
		}

		category->totalSize = totalSize;
	}

	// pack categories
	idList<idVec2i>	inputSizes;
	inputSizes.SetNum( categories.Num() );
	idStrList		inputNames;

	for( int i = 0; i < categories.Num(); i++ )
	{
		inputNames.Append( categories[ i ]->tagNames[ 0 ] );
	}

	idList<idVec2i> categoryPositions;
	idVec2i	totalSize;

	for( int i = 0; i < categories.Num(); i++ )
	{
		Category_t* category = categories[ i ];
		
		const int offset = 256;
		idVec2i allocSize( category->totalSize.x + offset, category->totalSize.y + offset );

		idLib::Printf( "category '%s' size %ix%i\n", category->tagNames[ 0 ].c_str(), allocSize.x, allocSize.y );

		inputSizes[ i ] = allocSize;

		// smart allocator
		if( useBinpack2D )
		{
			RectAllocatorBinPack2D( inputSizes, inputNames, categoryPositions, totalSize, 1 << 17 );
		}
		else
		{
			RectAllocator( inputSizes, categoryPositions, totalSize, 1 << 14 );
		}
	}

	// place entities inside packed folders
	for( int c = 0; c < categories.Num(); c++ )
	{
		Category_t* category = categories[ c ];
		
		const int fontGridHeight = 128;

		float catHeight = 0;

		for( int g = 0; g < category->modelGroups.Num(); g++ )
		{
			ModelsGroup_t* group = category->modelGroups[ g ];

			// calculate top height of the entities in this group
			// so we can place a name plate above the group
			float topHeight = 0;

			for( int e = 0; e < group->entityList.Num(); e++ )
			{
				EntityInfo_t* entInfo = group->entityList[ e ];

				if( entInfo->bounds[1].z > topHeight )
				{
					topHeight = entInfo->bounds[1].z;
				}
			}

			topHeight += 128;
			topHeight = idMath::Floor( topHeight / fontGridHeight ) * fontGridHeight;

			if( topHeight > catHeight )
			{
				catHeight = topHeight;
			}

			float x = categoryPositions[ c ].x + category->modelGroupPositions[ g ].x + group->totalSize.x * 0.5f;
			float y = -categoryPositions[ c ].y - category->modelGroupPositions[ g ].y - group->totalSize.y;

			//idMapEntity* plateEnt = 
			MakeNamePlateFuncStatic( &mapFile, x, y, topHeight, group->path );

			// move entities along with the upper packed categories
			for( int e = 0; e < group->entityList.Num(); e++ )
			{
				EntityInfo_t* entInfo = group->entityList[ e ];

				idVec3 origin;
				origin.x = categoryPositions[ c ].x + category->modelGroupPositions[ g ].x + entInfo->packedPos.x -entInfo->bounds[0][0];
				origin.y = -categoryPositions[ c ].y - category->modelGroupPositions[ g ].y - entInfo->packedPos.y -entInfo->bounds[1][1];

				// place entity above 0 if it goes below
				origin.z = -entInfo->bounds[0].z + 1;

				entInfo->entity->epairs.SetVector( "origin", origin );
			}
		}

		// put a name plate above the category with its main tag
		float x = categoryPositions[ c ].x + category->totalSize.x * 0.5f;
		float y = -categoryPositions[ c ].y - category->totalSize.y * 0.5f;

		catHeight += 128;
		catHeight = idMath::Floor( catHeight / fontGridHeight ) * fontGridHeight;

		idMapEntity* plateEnt = MakeNamePlateFuncStatic( &mapFile, x, y, catHeight, category->tagNames[ 0 ] );

#if 0
		// place bottom place below
		idVec3 origin( x, y, -32 );
		idVec3 scale( category->totalSize.x, category->totalSize.y, 16 );
			
		idMapBrush* bottomPlate = MakeUnitBrush( origin, scale );
		plateEnt->AddPrimitive( bottomPlate );
#else
		// place border brushes

		// back
		float xx = x;
		float yy = y + category->totalSize.y * 0.5f;

		idVec3 origin( xx, yy, -40 );
		idVec3 scale( category->totalSize.x, 4, 16 );
			
		idMapBrush* bottomPlate = MakeUnitBrush( origin, scale, true );
		worldspawn->AddPrimitive( bottomPlate );

		// front
		xx = x;
		yy = y - category->totalSize.y * 0.5f;

		origin.Set( xx, yy, -40 );
		scale.Set( category->totalSize.x, 4, 16 );
			
		bottomPlate = MakeUnitBrush( origin, scale, true );
		worldspawn->AddPrimitive( bottomPlate );

		// left
		xx = x - category->totalSize.x * 0.5f;
		yy = y;

		origin.Set( xx, yy, -40 );
		scale.Set( 4, category->totalSize.y, 16 );

		bottomPlate = MakeUnitBrush( origin, scale, true );
		worldspawn->AddPrimitive( bottomPlate );

		// right
		xx = x + category->totalSize.x * 0.5f;
		yy = y;

		origin.Set( xx, yy, -40 );
		scale.Set( 4, category->totalSize.y, 16 );
			
		bottomPlate = MakeUnitBrush( origin, scale, true );
		worldspawn->AddPrimitive( bottomPlate );
#endif
	}

	mapFile.ConvertToValve220Format( false );

	worldspawn->epairs.Set( "_tb_textures", "textures/common;textures/editor;textures/decals;textures/rock" );
	worldspawn->epairs.Set( "_tb_def", "external:base/_tb/fgd/DOOM-3-slim.fgd" );

	// TODO add fs_game if it is set like "_tb_mod" "mod_unittests"

	mapFile.Write( mapName, ".map" );

	common->Printf( "\nZoo map written to %s\n", mapName.c_str() );
	common->Printf( "----------------------------\n" );
	common->Printf( "Found %d Models.\n", totalModelsCount );
	common->Printf( "Wrote %d Entities in %d Groups and %d Cateogories\n", totalEntitiesCount, entitiesPerFolder.Num(), categories.Num() );
}
// RB  end

#endif // #if !defined( DMAP )
