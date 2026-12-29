/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2024 Robert Beckebans
Copyright (C) 2022 Stephen Pridham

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


#include "RenderCommon.h"
#include "../framework/Prefetch.h"

#if !defined( DMAP )
	#include <sys/DeviceManager.h>
	extern DeviceManager* deviceManager;
	extern idCVar r_vkUploadBufferSizeMB;
#endif

// do this with a pointer, in case we want to make the actual manager
// a private virtual subclass
idImageManager	imageManager;
idImageManager* globalImages = &imageManager;

idCVar preLoad_Images( "preLoad_Images", "1", CVAR_SYSTEM | CVAR_BOOL, "preload images during beginlevelload" );

/*
===============
R_ReloadImages_f

Regenerate all images that came directly from files that have changed, so
any saved changes will show up in place.

New r_texturesize/r_texturedepth variables will take effect on reload

reloadImages <all>
===============
*/
#if !defined( DMAP )
void R_ReloadImages_f( const idCmdArgs& args )
{
	bool all = false;

	if( args.Argc() == 2 )
	{
		if( !idStr::Icmp( args.Argv( 1 ), "all" ) )
		{
			all = true;
		}
		else
		{
			idLib::Printf( "USAGE: reloadImages <all>\n" );
			return;
		}
	}

	tr.commandList->open();
	globalImages->ReloadImages( all, tr.commandList );
	tr.commandList->close();
	deviceManager->GetDevice()->executeCommandList( tr.commandList );

	// Images (including the framebuffer images) were reloaded, reinitialize the framebuffers.
	Framebuffer::ResizeFramebuffers();
}
#endif

typedef struct
{
	idImage*	image;
	int		size;
	int		index;
} sortedImage_t;

/*
=======================
R_QsortImageSizes
=======================
*/
static int R_QsortImageSizes( const void* a, const void* b )
{
	const sortedImage_t*	ea, *eb;

	ea = ( sortedImage_t* )a;
	eb = ( sortedImage_t* )b;

	if( ea->size > eb->size )
	{
		return -1;
	}
	if( ea->size < eb->size )
	{
		return 1;
	}
	return idStr::Icmp( ea->image->GetName(), eb->image->GetName() );
}

/*
=======================
R_QsortImageName
=======================
*/
static int R_QsortImageName( const void* a, const void* b )
{
	const sortedImage_t*	ea, *eb;

	ea = ( sortedImage_t* )a;
	eb = ( sortedImage_t* )b;

	return idStr::Icmp( ea->image->GetName(), eb->image->GetName() );
}

/*
===============
R_ListImages_f
===============
*/
void idImageManager::R_ListImages_f( const idCmdArgs& args )
{
	int		i, partialSize;
	idImage*	image;
	int		totalSize;
	int		count = 0;
	bool	uncompressedOnly = false;
	bool	unloaded = false;
	bool	failed = false;
	bool	sorted = false;
	bool	duplicated = false;
	bool	overSized = false;
	bool	sortByName = false;
	bool	deferred = false;

	if( args.Argc() == 1 )
	{

	}
	else if( args.Argc() == 2 )
	{
		if( idStr::Icmp( args.Argv( 1 ), "uncompressed" ) == 0 )
		{
			uncompressedOnly = true;
		}
		else if( idStr::Icmp( args.Argv( 1 ), "sorted" ) == 0 )
		{
			sorted = true;
		}
		else if( idStr::Icmp( args.Argv( 1 ), "namesort" ) == 0 )
		{
			sortByName = true;
		}
		else if( idStr::Icmp( args.Argv( 1 ), "unloaded" ) == 0 )
		{
			unloaded = true;
		}
		else if( idStr::Icmp( args.Argv( 1 ), "duplicated" ) == 0 )
		{
			duplicated = true;
		}
		else if( idStr::Icmp( args.Argv( 1 ), "oversized" ) == 0 )
		{
			sorted = true;
			overSized = true;
		}
		else if( idStr::Icmp( args.Argv( 1 ), "deferred" ) == 0 )
		{
			deferred = true;
		}
		else
		{
			failed = true;
		}
	}
	else
	{
		failed = true;
	}

	if( failed )
	{
		common->Printf( "usage: listImages [ sorted | namesort | unloaded | duplicated | showOverSized ]\n" );
		return;
	}

	const char* header = "       -w-- -h-- filt -fmt-- wrap  size --name-------\n";
	common->Printf( "\n%s", header );

	totalSize = 0;

	const idList< idImage*, TAG_IDLIB_LIST_IMAGE >* images;
	if( deferred )
	{
		images = &globalImages->imagesToLoad;
	}
	else
	{
		images = &globalImages->images;
	}

	const int numImages = images->Num();

	sortedImage_t* sortedArray = ( sortedImage_t* )alloca( sizeof( sortedImage_t ) * numImages );

	for( i = 0 ; i < numImages; i++ )
	{
		image = ( *images )[ i ];

		if( uncompressedOnly )
		{
			if( image->IsCompressed() )
			{
				continue;
			}
		}
		if( unloaded == image->IsLoaded() )
		{
			continue;
		}

		// only print duplicates (from mismatched wrap / clamp, etc)
		if( duplicated )
		{
			int j;
			for( j = i + 1 ; j < numImages ; j++ )
			{
				if( idStr::Icmp( image->GetName(), ( *images )[ j ]->GetName() ) == 0 )
				{
					break;
				}
			}
			if( j == numImages )
			{
				continue;
			}
		}

		if( sorted || sortByName )
		{
			sortedArray[count].image = image;
			sortedArray[count].size = image->StorageSize();
			sortedArray[count].index = i;
		}
		else
		{
			common->Printf( "%4i:",	i );
			image->Print();
		}
		totalSize += image->StorageSize();
		count++;
	}

	if( sorted || sortByName )
	{
		if( sortByName )
		{
			qsort( sortedArray, count, sizeof( sortedImage_t ), R_QsortImageName );
		}
		else
		{
			qsort( sortedArray, count, sizeof( sortedImage_t ), R_QsortImageSizes );
		}
		partialSize = 0;
		for( i = 0 ; i < count ; i++ )
		{
			common->Printf( "%4i:",	sortedArray[i].index );
			sortedArray[i].image->Print();
			partialSize += sortedArray[i].image->StorageSize();
			if( ( ( i + 1 ) % 10 ) == 0 )
			{
				common->Printf( "-------- %5.1f of %5.1f megs --------\n",
								partialSize / ( 1024 * 1024.0 ), totalSize / ( 1024 * 1024.0 ) );
			}
		}
	}

	idLib::Printf( "%s", header );
	idLib::Printf( " %i images (%i total)\n", count, numImages );
	idLib::Printf( " %5.1f total megabytes of images\n\n\n", totalSize / ( 1024 * 1024.0 ) );
}

/*
==============
AllocImage

Allocates an idImage, adds it to the list,
copies the name, and adds it to the hash chain.
==============
*/
idImage* idImageManager::AllocImage( const char* name )
{
	if( strlen( name ) >= MAX_IMAGE_NAME )
	{
		common->Error( "idImageManager::AllocImage: \"%s\" is too long\n", name );
	}

	int hash = idStr( name ).FileNameHash();

	idImage* image = new( TAG_IMAGE ) idImage( name );

	imageHash.Add( hash, images.Append( image ) );

	return image;
}

/*
==============
AllocStandaloneImage

Allocates an idImage,does not add it to the list or hash chain

==============
*/
idImage* idImageManager::AllocStandaloneImage( const char* name )
{
	if( strlen( name ) >= MAX_IMAGE_NAME )
	{
		common->Error( "idImageManager::AllocImage: \"%s\" is too long\n", name );
	}

	idImage* image = new( TAG_IMAGE ) idImage( name );
	// Standalone images (e.g. cinematic YUV/RGBA planes, _worldSplatAtlas) are populated
	// programmatically via AllocImage()/SubImageUpload(), never loaded from disk by LoadDeferredImages().
	image->DeferredPurgeImage();

	return image;
}

/*
==================
ImageFromFunction

Images that are procedurally generated are allways specified
with a callback which must work at any time, allowing the OpenGL
system to be completely regenerated if needed.
==================
*/
idImage* idImageManager::ImageFromFunction( const char* _name, ImageGeneratorFunction generatorFunction )
{
	// strip any .tga file extensions from anywhere in the _name
	idStr name = _name;
	idStrList imageFormats = { ".tga", ".jpg", ".png", ".exr", ".hdr" };
	for( auto& ext : imageFormats )
	{
		name.Replace( ext, "" );
	}
	name.BackSlashesToSlashes();

	// see if the image already exists
	int hash = name.FileNameHash();
	for( int i = imageHash.First( hash ); i != -1; i = imageHash.Next( i ) )
	{
		idImage* image = images[i];
		if( name.Icmp( image->GetName() ) == 0 )
		{
			if( image->generatorFunction != generatorFunction )
			{
				common->DPrintf( "WARNING: reused image %s with mixed generators\n", name.c_str() );
			}
			return image;
		}
	}

	// create the image and issue the callback
	idImage*	 image = AllocImage( name );

	image->generatorFunction = generatorFunction;

	// check for precompressed, load is from the front end
	image->referencedOutsideLevelLoad = true;

	return image;
}

/*
===============
ImageFromFile

Finds or loads the given image, always returning a valid image pointer.
Loading of the image may be deferred for dynamic loading.
==============
*/
// ---- MS ( M3 ) ----
idImage*	idImageManager::ImageFromFile( const char* _name, textureFilter_t filter,
		textureRepeat_t repeat, textureUsage_t usage, cubeFiles_t cubeMap, int cubeMapSize, byte coverageThreshold )
// ---- END MS ----
{
	DeclMediaLookup();

	if( !_name || !_name[0] || idStr::Icmp( _name, "default" ) == 0 || idStr::Icmp( _name, "_default" ) == 0 ||
		idStr::Icmp( _name, "_emptyName" ) == 0 || ( _name[0] == '}' && _name[1] == '\0' ) )
	{
		declManager->MediaPrint( "DEFAULTED\n" );
		return globalImages->defaultImage;
	}
	if( idStr::Icmpn( _name, "fonts", 5 ) == 0 || idStr::Icmpn( _name, "newfonts", 8 ) == 0 )
	{
		usage = TD_FONT;
	}
	if( idStr::Icmpn( _name, "lights", 6 ) == 0 )
	{
		usage = TD_LIGHT;
	}

	// strip any image file extensions case-insensitively from anywhere in the _name, including image program parameters
	idStrStatic< MAX_OSPATH > name = _name;
	static const char* const imageFormats[] = { ".tga", ".jpg", ".png", ".exr", ".hdr" };
	for( const char* ext : imageFormats )
	{
		const int extLen = idStr::Length( ext );
		for( int pos = 0; pos + extLen <= name.Length(); )
		{
			if( idStr::Icmpn( name.c_str() + pos, ext, extLen ) == 0 )
			{
				const idStr tail = name.c_str() + pos + extLen;
				name.CapLength( pos );
				name += tail;
			}
			else
			{
				pos++;
			}
		}
	}
	name.BackSlashesToSlashes();

	// Resolve legacy specular -> _rmao upgrade in both production and dev modes before hash lookup/AllocImage
	// so every reference shares one idImage and imgName is never mutated during load.
	int precomputedHash = -1;
	if( cubeMap == CF_2D && usage == TD_SPECULAR && name.Length() > 0 && name[0] != '_' && name.Find( '(' ) < 0 )
	{
		const bool alreadyRmao = ( name.Length() >= 5 && idStr::Icmp( name.c_str() + name.Length() - 5, "_rmao" ) == 0 );
		if( alreadyRmao )
		{
			usage = TD_SPECULAR_PBR_RMAO;
		}
		else
		{
			const bool stripS = ( name.Length() > 2 && name[ name.Length() - 3 ] != '/' && idStr::Icmp( name.c_str() + name.Length() - 2, "_s" ) == 0 );
			const int stemLen = stripS ? ( name.Length() - 2 ) : name.Length();
			if( stemLen + 5 < MAX_IMAGE_NAME )
			{
				idStrStatic< MAX_IMAGE_NAME > rmaoName;
				rmaoName.CopyRange( name.c_str(), 0, stemLen );
				rmaoName += "_rmao";
				bool alreadyTracked = false;
				bool foundRmao = false;
				const int rmaoHash = rmaoName.FileNameHash();
				int origHash = -1;
				for( int i = imageHash.First( rmaoHash ); i != -1; i = imageHash.Next( i ) )
				{
					const idImage* existing = images[i];
					if( rmaoName.Icmp( existing->GetName() ) == 0 && existing->cubeFiles == cubeMap && existing->usage == TD_SPECULAR_PBR_RMAO )
					{
						foundRmao = true;
						alreadyTracked = true;
						break;
					}
				}
				const bool rmaoMipFilter = R_UseMipFilterFor2D( TD_SPECULAR_PBR_RMAO, cubeMap, filter );
				if( !alreadyTracked )
				{
					origHash = name.FileNameHash();
					for( int i = imageHash.First( origHash ); i != -1; i = imageHash.Next( i ) )
					{
						const idImage* existing = images[i];
						if( name.Icmp( existing->GetName() ) == 0 && existing->cubeFiles == cubeMap && existing->usage == TD_SPECULAR
								&& ( !rmaoMipFilter || R_UseMipFilterFor2D( TD_SPECULAR_PBR_RMAO, cubeMap, existing->filter ) ) )
						{
							alreadyTracked = true;
							break;
						}
					}
				}
				if( !alreadyTracked )
				{
					for( int mode = rmaoMipFilter ? 1 : 0; mode >= 0; mode-- )
					{
						idStrStatic< MAX_OSPATH * 2 > probeGen = rmaoName;
						idImage::GetGeneratedName( probeGen, TD_SPECULAR_PBR_RMAO, cubeMap, mode );
						idStrStatic< MAX_OSPATH * 2 > binaryFileName;
						idBinaryImage::GetGeneratedFileName( binaryFileName, probeGen.c_str() );
						resolvedFile_t resolved;
						if( fileSystem->LocateFile( binaryFileName, resolved, FSFLAG_SEARCH_DIRS ) )
						{
							foundRmao = true;
							break;
						}
					}
					if( !foundRmao && com_productionMode.GetInteger() == 0 )
					{
						static const char* const rmaoSourceExts[] = { ".png", ".tga", ".jpg", ".exr", ".hdr" };
						for( const char* ext : rmaoSourceExts )
						{
							idStrStatic< MAX_OSPATH * 2 > probeSrc = rmaoName;
							probeSrc += ext;
							resolvedFile_t resolved;
							if( fileSystem->LocateFile( probeSrc, resolved, FSFLAG_SEARCH_DIRS ) )
							{
								foundRmao = true;
								break;
							}
						}
					}
				}
				if( foundRmao )
				{
					name = rmaoName;
					usage = TD_SPECULAR_PBR_RMAO;
					precomputedHash = rmaoHash;
				}
				else
				{
					precomputedHash = origHash;
				}
			}
		}
	}

	//
	// see if the image is already loaded, unless we
	// are in a reloadImages call
	//
	int hash = ( precomputedHash != -1 ) ? precomputedHash : name.FileNameHash();
	for( int i = imageHash.First( hash ); i != -1; i = imageHash.Next( i ) )
	{
		idImage*	 image = images[i];
		if( name.Icmp( image->GetName() ) == 0 )
		{
			// the built in's, like _white and _flat always match the other options
			if( name[0] == '_' )
			{
				return image;
			}
			if( image->cubeFiles != cubeMap )
			{
				common->Error( "Image '%s' has been referenced with conflicting cube map states", _name );
			}

			if( image->filter != filter || image->repeat != repeat )
			{
				// we might want to have the system reset these parameters on every bind and
				// share the image data
				continue;
			}
			if( image->usage != usage )
			{
				// If an image is used differently then we need 2 copies of it because usage affects the way it's compressed and swizzled
				continue;
			}
			// ---- MS ( M3 ) ----
			// keyed by the threshold in both modes ( review fix, Neon 3 and Opus 3 ): a live flip to mode 1 and
			// reloadImages then rebuild each material's own coverage. Mode 0's file and pictures are unchanged ( its name
			// holds no threshold ); a picture used at two thresholds is loaded twice
			if( usage == TD_COVERAGE && image->opts.coverageThreshold != coverageThreshold )
			{
				continue;
			}
			// ---- END MS ----

			image->usage = usage;
			image->levelLoadReferenced = true;

			if( ( !insideLevelLoad  || preloadingMapImages ) && !image->IsLoaded() )
			{
				image->referencedOutsideLevelLoad = ( !insideLevelLoad && !preloadingMapImages );
				image->ActuallyLoadImage( false, nullptr );	// load is from front end

				declManager->MediaPrint( "%ix%i %s (reload for mixed referneces)\n", image->GetUploadWidth(), image->GetUploadHeight(), image->GetName() );
			}
			return image;
		}
	}

	//
	// create a new image
	//
	idImage* image = AllocImage( name );
	image->cubeFiles = cubeMap;
	image->cubeMapSize = cubeMapSize;
	image->usage = usage;
	image->filter = filter;
	image->repeat = repeat;
	// ---- MS ( M3 ) ----
	image->opts.coverageThreshold = ( usage == TD_COVERAGE ) ? coverageThreshold : 0;
	// ---- END MS ----

	image->levelLoadReferenced = true;

	// load it if we aren't in a level preload
	if( !insideLevelLoad || preloadingMapImages )
	{
		image->referencedOutsideLevelLoad = ( !insideLevelLoad && !preloadingMapImages );
		image->ActuallyLoadImage( false, nullptr );	// load is from front end

		declManager->MediaPrint( "%ix%i %s\n", image->GetUploadWidth(), image->GetUploadHeight(), image->GetName() );
	}
	else
	{
		declManager->MediaPrint( "%s\n", image->GetName() );
	}

	return image;
}

/*
========================
idImageManager::ScratchImage
========================
*/
idImage* idImageManager::ScratchImage( const char* _name, idImageOpts* imgOpts, textureFilter_t filter, textureRepeat_t repeat, textureUsage_t usage )
{
	if( !_name || !_name[0] )
	{
		idLib::FatalError( "idImageManager::ScratchImage called with empty name" );
	}

	if( imgOpts == NULL )
	{
		idLib::FatalError( "idImageManager::ScratchImage called with NULL imgOpts" );
	}

	idStr name = _name;

	//
	// see if the image is already loaded, unless we
	// are in a reloadImages call
	//
	int hash = name.FileNameHash();
	for( int i = imageHash.First( hash ); i != -1; i = imageHash.Next( i ) )
	{
		idImage*	 image = images[i];
		if( name.Icmp( image->GetName() ) == 0 )
		{
			// the built in's, like _white and _flat always match the other options
			if( name[0] == '_' )
			{
				return image;
			}

			if( image->filter != filter || image->repeat != repeat )
			{
				// we might want to have the system reset these parameters on every bind and
				// share the image data
				continue;
			}
			if( image->usage != usage )
			{
				// If an image is used differently then we need 2 copies of it because usage affects the way it's compressed and swizzled
				continue;
			}

			image->usage = usage;
			image->levelLoadReferenced = true;
			image->referencedOutsideLevelLoad = true;
			return image;
		}
	}

	// clamp is the only repeat mode that makes sense for cube maps, but
	// some platforms let them stay in repeat mode and get border seam issues
	if( imgOpts->textureType == DTT_CUBIC && repeat != TR_CLAMP )
	{
		repeat = TR_CLAMP;
	}

	//
	// create a new image
	//
	idImage* newImage = AllocImage( name );
	if( newImage != NULL )
	{
		newImage->AllocImage( *imgOpts, filter, repeat );
	}
	return newImage;
}

/*
===============
idImageManager::ScratchImage
===============
*/
idImage* idImageManager::ScratchImage( const char* name, const idImageOpts& opts )
{
	if( !name || !name[0] )
	{
		idLib::FatalError( "idImageManager::ScratchImage" );
	}

	idImage* image = GetImage( name );
	if( image == NULL )
	{
		image = AllocImage( name );
	}
	else
	{
		image->PurgeImage();
	}

	image->opts = opts;
	image->AllocImage();
	image->referencedOutsideLevelLoad = true;

	return image;
}

/*
===============
idImageManager::GetImage
===============
*/
idImage* idImageManager::GetImageWithParameters( const char* source, textureFilter_t filter, textureRepeat_t repeat, textureUsage_t usage, cubeFiles_t cubeMap ) const
{
	if( source == NULL || source[0] == 0 ) { return NULL; }
	idStr name = source;
	const char* extensions[] = { ".tga", ".jpg", ".png", ".exr", ".hdr" };
	for( int i = 0; i < 5; i++ ) { name.Replace( extensions[i], "" ); }
	name.BackSlashesToSlashes();
	if( idStr::Icmpn( source, "fonts", 5 ) == 0 || idStr::Icmpn( source, "newfonts", 8 ) == 0 ) { usage = TD_FONT; }
	if( idStr::Icmpn( source, "lights", 6 ) == 0 ) { usage = TD_LIGHT; }
	for( int i = imageHash.First( name.FileNameHash() ); i != -1; i = imageHash.Next( i ) )
	{
		idImage* image = images[i];
		if( name.Icmp( image->GetName() ) == 0 && ( name[0] == '_' || ( image->filter == filter && image->repeat == repeat && image->usage == usage && image->cubeFiles == cubeMap ) ) )
		{
			return image;
		}
	}
	return NULL;
}

idImage* idImageManager::GetImage( const char* _name ) const
{
	if( !_name || !_name[0] || idStr::Icmp( _name, "default" ) == 0 || idStr::Icmp( _name, "_default" ) == 0 )
	{
		declManager->MediaPrint( "DEFAULTED\n" );
		return globalImages->defaultImage;
	}

	// strip any .tga file extensions from anywhere in the _name, including image program parameters
	idStr name = _name;
	idStrList imageFormats = { ".tga", ".jpg", ".png", ".exr", ".hdr" };
	for( auto& ext : imageFormats )
	{
		name.Replace( ext, "" );
	}
	name.BackSlashesToSlashes();

	//
	// look in loaded images
	//
	int hash = name.FileNameHash();
	for( int i = imageHash.First( hash ); i != -1; i = imageHash.Next( i ) )
	{
		idImage* image = images[i];
		if( name.Icmp( image->GetName() ) == 0 )
		{
			return image;
		}
	}

	return NULL;
}

/*
===============
PurgeAllImages
===============
*/
void idImageManager::PurgeAllImages()
{
#if !defined( DMAP )
	backEnd.SsrRtInvalidateImages();
#endif
	for( int i = 0; i < images.Num() ; i++ )
	{
		images[ i ]->PurgeImage();
	}
}

/*
===============
ReloadImages
===============
*/
void idImageManager::ReloadImages( bool all, nvrhi::ICommandList* commandList )
{
#if !defined( DMAP )
	backEnd.SsrRtInvalidateImages();
#endif
	for( int i = 0 ; i < images.Num() ; i++ )
	{
		images[ i ]->Reload( all, commandList );
	}

	LoadDeferredImages( commandList );
}

/*
===============
R_CombineCubeImages_f

Used to combine animations of six separate tga files into
a serials of 6x taller tga files, for preparation to roq compress
===============
*/
void R_CombineCubeImages_f( const idCmdArgs& args )
{
	if( args.Argc() != 2 )
	{
		common->Printf( "usage: combineCubeImages <baseName>\n" );
		common->Printf( " combines basename[1-6][0001-9999].tga to basenameCM[0001-9999].tga\n" );
		common->Printf( " 1: forward 2:right 3:back 4:left 5:up 6:down\n" );
		return;
	}

	idStr	baseName = args.Argv( 1 );
	common->SetRefreshOnPrint( true );

	for( int frameNum = 1 ; frameNum < 10000 ; frameNum++ )
	{
		char	filename[MAX_IMAGE_NAME];
		byte*	pics[6];
		int		width = 0, height = 0;
		int		side;
		int		orderRemap[6] = { 1, 3, 4, 2, 5, 6 };
		for( side = 0 ; side < 6 ; side++ )
		{
			idStr::snPrintf( filename, sizeof( filename ), "%s%i%04i.tga", baseName.c_str(), orderRemap[side], frameNum );

			common->Printf( "reading %s\n", filename );
			R_LoadImage( filename, &pics[side], &width, &height, NULL, true, NULL );

			if( !pics[side] )
			{
				common->Printf( "not found.\n" );
				break;
			}

			// convert from "camera" images to native cube map images
			switch( side )
			{
				case 0:	// forward
					R_RotatePic( pics[side], width );
					break;
				case 1:	// back
					R_RotatePic( pics[side], width );
					R_HorizontalFlip( pics[side], width, height );
					R_VerticalFlip( pics[side], width, height );
					break;
				case 2:	// left
					R_VerticalFlip( pics[side], width, height );
					break;
				case 3:	// right
					R_HorizontalFlip( pics[side], width, height );
					break;
				case 4:	// up
					R_RotatePic( pics[side], width );
					break;
				case 5: // down
					R_RotatePic( pics[side], width );
					break;
			}
		}

		if( side != 6 )
		{
			for( int i = 0 ; i < side ; side++ )
			{
				Mem_Free( pics[side] );
			}
			break;
		}

		idTempArray<byte> buf( width * height * 6 * 4 );
		byte*	combined = ( byte* )buf.Ptr();
		for( side = 0 ; side < 6 ; side++ )
		{
			memcpy( combined + width * height * 4 * side, pics[side], width * height * 4 );
			Mem_Free( pics[side] );
		}
		idStr::snPrintf( filename, sizeof( filename ), "%sCM%04i.tga", baseName.c_str(), frameNum );

		common->Printf( "writing %s\n", filename );
		R_WriteTGA( filename, combined, width, height * 6 );
	}
	common->SetRefreshOnPrint( false );
}

/*
===============
Init
===============
*/
void idImageManager::Init()
{
	images.Resize( 1024, 1024 );
	imageHash.ResizeIndex( 1024 );

#if !defined( DMAP )
	CreateIntrinsicImages();

	cmdSystem->AddCommand( "reloadImages", R_ReloadImages_f, CMD_FL_RENDERER, "reloads images" );
	cmdSystem->AddCommand( "cacheGlobalIlluminationData", CacheGlobalIlluminationData_f, CMD_FL_RENDERER, "turn env/maps/*.exr files into .bimage files" );
	cmdSystem->AddCommand( "cacheMaterialImages", CacheMaterialImages_f, CMD_FL_RENDERER, "cache all material texture images into .bimage files" );
#endif
	cmdSystem->AddCommand( "listImages", R_ListImages_f, CMD_FL_RENDERER, "lists images" );
	cmdSystem->AddCommand( "combineCubeImages", R_CombineCubeImages_f, CMD_FL_RENDERER, "combines six images for roq compression" );

	// should forceLoadImages be here?
	LoadDeferredImages();
}

/*
===============
Shutdown
===============
*/
void idImageManager::Shutdown()
{
	images.DeleteContents( true );
	imageHash.Clear();
	commandList.Reset();
}

/*
====================
idImageManager::BeginLevelLoad
Frees all images used by the previous level
====================
*/
static int imageLevelLoadCount;

void idImageManager::BeginLevelLoad()
{
	idScopedLoadSpan freeSpan( SPAN_FREE_IMG );
	imageLevelLoadCount++;
	const int grace = common->LevelKeepGrace();
	insideLevelLoad = true;
	int settingsPurged = 0;		// TRACK J ( WP-J12 )

	for( int i = 0 ; i < images.Num() ; i++ )
	{
		idImage*	image = images[ i ];

		// generator function images are always kept around
		if( image->generatorFunction )
		{
			continue;
		}

		// ---- TRACK J ( WP-J12 ): review fix F2 ----
		// loaded under an image_mipFilter or image_normalVariance since changed, or waiting for its normal-variance side
		// file ( F1 ): purged whatever its grace. An image referenced outside a level load is loaded again by the next
		// LoadLevelImages, on the main thread, where the side file can be made; a level-only one only when the next map
		// references it, in the level load proper ( fix check G1: not the whole previous level, before the loading screen )
		bool purgedForSettings = false;
#if !defined( DMAP )
		if( image->PrepareSettingsReload() )
		{
			image->reloadAtLevelLoad = image->referencedOutsideLevelLoad;
			image->opts.format = FMT_NONE;
			image->opts.numLevels = 0;
			image->PurgeImage();
			purgedForSettings = true;
			settingsPurged++;
		}
#endif
		// ---- END TRACK J ----

		if( !purgedForSettings && grace == 0 && !image->referencedOutsideLevelLoad && image->IsLoaded() )
		{
			image->opts.format = FMT_NONE;
			image->opts.numLevels = 0;
			image->PurgeImage();
			//idLib::Printf( "purging %s\n", image->GetName() );
		}
		else
		{
			//idLib::Printf( "not purging %s\n", image->GetName() );
		}

#if !defined( DMAP )
		// Drop any unconsumed lazy CPU payload from the previous level so unused images never hold RAM across reloads.
		if( !image->IsLoaded() && image->FreePendingUpload() )
		{
			image->opts.format = FMT_NONE;
			image->opts.numLevels = 0;
		}
#endif

		image->levelLoadReferenced = false;
	}

	// ---- TRACK J ( WP-J12 ) ----
	if( settingsPurged > 0 )
	{
		common->Printf( "idImageManager::BeginLevelLoad: %d images loaded under a changed image_mipFilter or image_normalVariance purged\n", settingsPurged );
	}
	// ---- END TRACK J ----
}


/*
====================
idImageManager::ExcludePreloadImage
====================
*/
bool idImageManager::ExcludePreloadImage( const char* name )
{
	if( name == NULL || name[0] == '\0' || name[0] == '_' || ( name[0] == '}' && name[1] == '\0' ) )
	{
		return true;
	}
	if( idStr::FindText( name, "newfonts/", false ) >= 0 )
	{
		return true;
	}
	if( idStr::FindText( name, "generated/swf/", false ) >= 0 )
	{
		return true;
	}
	if( idStr::FindText( name, "/loadscreens/", false ) >= 0 )
	{
		return true;
	}
	return false;
}

/*
====================
idImageManager::Preload
====================
*/
void idImageManager::Preload( const idPreloadManifest& manifest, const bool& mapPreload )
{
	if( preLoad_Images.GetBool() && manifest.NumResources() > 0 )
	{
		// preload this levels images
		common->Printf( "Preloading images...\n" );
		preloadingMapImages = mapPreload && common->LevelKeepGrace() == 0;
		int	start = Sys_Milliseconds();
		int numLoaded = 0;

		//fileSystem->StartPreload( preloadImageFiles );

		// count
		// ---- MS ( M3 ) ----
		// in both modes ( review fix ): a preload carries no threshold, so the material's own request makes the image
		const bool skipCoveragePreload = true;
		// ---- END MS ----
		int numPreload = 0;
		for( int i = 0; i < manifest.NumResources(); i++ )
		{
			const preloadEntry_s& p = manifest.GetPreloadByIndex( i );
			if( p.resType == PRELOAD_IMAGE && !ExcludePreloadImage( p.resourceName )
					&& !( skipCoveragePreload && ( textureUsage_t )p.imgData.usage == TD_COVERAGE ) )
			{
				numPreload++;
			}
		}

		common->LoadPacifierInfo( "Preloading images" );
		common->LoadPacifierProgressTotal( numPreload );

		for( int i = 0; i < manifest.NumResources(); i++ )
		{
			const preloadEntry_s& p = manifest.GetPreloadByIndex( i );
			if( p.resType == PRELOAD_IMAGE && !ExcludePreloadImage( p.resourceName )
					&& !( skipCoveragePreload && ( textureUsage_t )p.imgData.usage == TD_COVERAGE ) )
			{
				globalImages->ImageFromFile( p.resourceName, ( textureFilter_t )p.imgData.filter, ( textureRepeat_t )p.imgData.repeat, ( textureUsage_t )p.imgData.usage, ( cubeFiles_t )p.imgData.cubeMap );
				numLoaded++;

				common->LoadPacifierProgressIncrement( 1 );
			}
		}
		//fileSystem->StopPreload();
		int	end = Sys_Milliseconds();
		common->Printf( "%05d images preloaded ( or were already loaded ) in %5.1f seconds\n", numLoaded, ( end - start ) * 0.001 );
		common->Printf( "----------------------------------------\n" );
		preloadingMapImages = false;
	}
}

/*
===============
idImageManager::LoadLevelImages
===============
*/
#if !defined( DMAP )
int idImageManager::LoadLevelImages( bool pacifier )
{
	if( !commandList )
	{
		nvrhi::CommandListParameters params = {};
		params.enableImmediateExecution = false;
		if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
		{
			// SRS - set upload buffer size to avoid Vulkan staging buffer fragmentation
			size_t maxBufferSize = ( size_t )( r_vkUploadBufferSizeMB.GetInteger() * 1024 * 1024 );
			params.setUploadChunkSize( maxBufferSize );
		}
		commandList = deviceManager->GetDevice()->createCommandList( params );
	}

	//common->UpdateLevelLoadPacifier();

	commandList->open();

	if( pacifier )
	{
		common->LoadPacifierInfo( "Loading level images" );
		common->LoadPacifierProgressTotal( images.Num() );
	}

	int	loadCount = 0;
	int settingsReloads = 0;		// TRACK J ( WP-J12 )
	for( int i = 0 ; i < images.Num() ; i++ )
	{
		idImage* image = images[ i ];

		if( pacifier )
		{
			common->LoadPacifierProgressIncrement( 1 );
		}

		if( image->generatorFunction )
		{
			continue;
		}

		// ---- TRACK J ( WP-J12 ): review fix F2, and the images BeginLevelLoad purged for a setting that it would have kept ----
		if( ( image->levelLoadReferenced || image->reloadAtLevelLoad ) && !image->IsLoaded() )
		{
			loadCount++;
			settingsReloads += image->reloadAtLevelLoad ? 1 : 0;
			image->ActuallyLoadImage( false, commandList );
		}
		image->reloadAtLevelLoad = false;
		// ---- END TRACK J ----
	}

	globalImages->LoadDeferredImages( commandList );

	// ---- TRACK J ( WP-J12 ) ----
	if( settingsReloads > 0 )
	{
		common->Printf( "idImageManager::LoadLevelImages( %s ): %d images purged for a changed image_mipFilter or image_normalVariance loaded again\n", pacifier ? "level" : "loading screen", settingsReloads );
	}
	// ---- END TRACK J ----

	commandList->close();

	deviceManager->GetDevice()->executeCommandList( commandList );

	common->UpdateLevelLoadPacifier();

	return loadCount;
}
#endif

/*
===============
idImageManager::EndLevelLoad
===============
*/
#if !defined( DMAP )
void idImageManager::EndLevelLoad()
{
	const uint64 transitionMetricStart = Sys_Microseconds();
	insideLevelLoad = false;

	common->Printf( "----- idImageManager::EndLevelLoad -----\n" );
	int start = Sys_Milliseconds();
	int	loadCount = LoadLevelImages( true );
	const int grace = common->LevelKeepGrace();
	int kept = 0, purged = 0, pinned = 0;
	int64 bytes = 0;
	for( int i = 0; i < images.Num(); i++ )
	{
		idImage* image = images[i];
		const bool pin = image->IsLoaded() && common->IsLevelAssetPinned( PRELOAD_IMAGE, image->GetName(), image->filter, image->repeat, image->usage, image->cubeFiles );
		if( image->levelLoadReferenced || pin )
		{
			image->lastUseLoad = imageLevelLoadCount;
		}
		pinned += pin ? 1 : 0;
		if( grace > 0 && !image->levelLoadReferenced && !pin && !image->generatorFunction && !image->referencedOutsideLevelLoad && image->IsLoaded() && imageLevelLoadCount - image->lastUseLoad >= grace )
		{
			image->opts.format = FMT_NONE;
			image->opts.numLevels = 0;
			image->PurgeImage();
			purged++;
		}
		kept += image->IsLoaded() ? 1 : 0;
		bytes += image->IsLoaded() ? image->StorageSize() : 0;
	}
	common->ReportLevelCache( 0, loadCount, kept, purged, pinned, bytes );

	int	end = Sys_Milliseconds();
	common->Printf( "%5i images loaded in %5.1f seconds\n", loadCount, ( end - start ) * 0.001 );
	common->Printf( "----------------------------------------\n" );
	//R_ListImages_f( idCmdArgs( "sorted sorted", false ) );
	common->ReportTransitionMetric( TRANSITION_IMAGE_US, Sys_Microseconds() - transitionMetricStart );
}
#endif

/*
===============
idImageManager::PrintMemInfo
===============
*/
void idImageManager::PrintMemInfo( MemInfo_t* mi )
{
	int i, j, total = 0;
	int* sortIndex;
	idFile* f;

	f = fileSystem->OpenFileWrite( mi->filebase + "_images.txt" );
	if( !f )
	{
		return;
	}

	// sort first
	sortIndex = new( TAG_IMAGE ) int[images.Num()];

	for( i = 0; i < images.Num(); i++ )
	{
		sortIndex[i] = i;
	}

	for( i = 0; i < images.Num() - 1; i++ )
	{
		for( j = i + 1; j < images.Num(); j++ )
		{
			if( images[sortIndex[i]]->StorageSize() < images[sortIndex[j]]->StorageSize() )
			{
				int temp = sortIndex[i];
				sortIndex[i] = sortIndex[j];
				sortIndex[j] = temp;
			}
		}
	}

	// print next
	for( i = 0; i < images.Num(); i++ )
	{
		idImage* im = images[sortIndex[i]];
		int size;

		size = im->StorageSize();
		total += size;

		f->Printf( "%s %3i %s\n", idStr::FormatNumber( size ).c_str(), im->refCount, im->GetName() );
	}

	delete [] sortIndex;
	mi->imageAssetsTotal = total;

	f->Printf( "\nTotal image bytes allocated: %s\n", idStr::FormatNumber( total ).c_str() );
	fileSystem->CloseFile( f );
}

void idImageManager::LoadDeferredImages( nvrhi::ICommandList* _commandList )
{
	if( insideLevelLoad )
	{
		return;
	}

#if !defined( DMAP )
	if( !commandList )
	{
		nvrhi::CommandListParameters params = {};
		params.enableImmediateExecution = false;
		if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
		{
			// SRS - set upload buffer size to avoid Vulkan staging buffer fragmentation
			size_t maxBufferSize = ( size_t )( r_vkUploadBufferSizeMB.GetInteger() * 1024 * 1024 );
			params.setUploadChunkSize( maxBufferSize );
		}
		commandList = deviceManager->GetDevice()->createCommandList( params );
	}

	nvrhi::ICommandList* thisCmdList = _commandList;
	if( !_commandList )
	{
		thisCmdList = commandList;
		thisCmdList->open();
	}

	bool preloadPacifier = common->LoadPacifierRunning();
	if( !preloadPacifier && globalImages->imagesToLoad.Num() > 0 )
	{
		common->LoadPacifierInfo( "Loading deferred images" );
		common->LoadPacifierProgressTotal( imagesToLoad.Num() );
	}

	for( int i = 0; i < globalImages->imagesToLoad.Num(); i++ )
	{
		// This is a "deferred" load of textures to the gpu.
		globalImages->imagesToLoad[i]->ActuallyLoadImage( false, thisCmdList );

		if( !preloadPacifier )
		{
			common->LoadPacifierProgressIncrement( 1 );
		}
	}
#else

	// just load the binary image so we have the width and height for dmap
	for( int i = 0; i < globalImages->imagesToLoad.Num(); i++ )
	{
		globalImages->imagesToLoad[i]->ActuallyLoadImage( false, NULL );
	}
#endif



#if !defined( DMAP )
	if( !_commandList )
	{
		thisCmdList->close();
		deviceManager->GetDevice()->executeCommandList( thisCmdList );
	}
#endif

	globalImages->imagesToLoad.Clear();
}

#include "CmdlineProgressbar.h"

#if !defined( DMAP )
void idImageManager::CacheGlobalIlluminationData_f( const idCmdArgs& args )
{
	common->Printf( "Caching images to bimage files...\n" );

	int	start = Sys_Milliseconds();
	globalImages->preloadingMapImages = true;
	globalImages->cacheImages = true;

	idFileList* files = fileSystem->ListFilesTree( "env/maps", "*.exr", true );
	int numFiles = files->GetNumFiles();

	CommandlineProgressBar progressBar( numFiles, renderSystem->GetWidth(), renderSystem->GetHeight() );
	progressBar.Start();

	for( int i = 0; i < files->GetNumFiles(); i++ )
	{
		const char* filename = files->GetFile( i );

		if( idStr::FindText( filename, "envprobe" ) != -1 )
		{
			if( idStr::FindText( filename, "_spec" ) != -1 )
			{
				globalImages->ImageFromFile( filename, TF_DEFAULT, TR_CLAMP, TD_HDR_LIGHTPROBE, CF_NATIVE_HDR );
			}
			else
			{
				globalImages->ImageFromFile( filename, TF_LINEAR, TR_CLAMP, TD_HDR_LIGHTPROBE, CF_2D_PACKED_MIPCHAIN );
			}
		}
		else if( idStr::FindText( filename, "lightgrid" ) != -1 )
		{
			globalImages->ImageFromFile( filename, TF_LINEAR, TR_CLAMP, TD_HDR_LIGHTPROBE, CF_2D );
		}

		progressBar.Increment( true );
	}
	fileSystem->FreeFileList( files );

	int	end = Sys_Milliseconds();
	common->Printf( "%05d images cached in %5.1f seconds\n", numFiles, ( end - start ) * 0.001 );
	common->Printf( "----------------------------------------\n" );
	globalImages->preloadingMapImages = false;
	globalImages->cacheImages = false;
}

extern idCVar image_highQualityCompression;

static void R_CollectMaterialImage( idImage* img, idList<idImage*>& uniqueImages, idHashIndex& seenHash )
{
	if( img == NULL || img->IsGenerated() )
	{
		return;
	}
	const char* name = img->GetName();
	if( name == NULL || name[0] == '\0' )
	{
		return;
	}
	const int key = ( int )( ( ( uintptr_t )img >> 4 ) & 0x7fffffff );
	for( int idx = seenHash.First( key ); idx != -1; idx = seenHash.Next( idx ) )
	{
		if( uniqueImages[idx] == img )
		{
			return;
		}
	}
	const int newIdx = uniqueImages.Append( img );
	seenHash.Add( key, newIdx );
}

void idImageManager::CacheMaterialImages_f( const idCmdArgs& args )
{
	if( com_productionMode.GetInteger() != 0 )
	{
		idLib::Warning( "cacheMaterialImages: cannot run when com_productionMode != 0" );
		return;
	}

	bool onlyLoaded = false;
	bool forceBake = false;
	bool fastBake = false;
	bool hasFilter = false;
	idStr filterSubstr;

	for( int i = 1; i < args.Argc(); i++ )
	{
		const char* arg = args.Argv( i );
		if( idStr::Icmp( arg, "loaded" ) == 0 )
		{
			onlyLoaded = true;
		}
		else if( idStr::Icmp( arg, "force" ) == 0 )
		{
			forceBake = true;
		}
		else if( idStr::Icmp( arg, "fast" ) == 0 )
		{
			fastBake = true;
		}
		else if( idStr::Icmp( arg, "filter" ) == 0 )
		{
			if( i + 1 >= args.Argc() || args.Argv( i + 1 )[0] == '\0' )
			{
				idLib::Warning( "cacheMaterialImages: 'filter' requires a substring argument" );
				return;
			}
			hasFilter = true;
			filterSubstr = args.Argv( ++i );
		}
		else
		{
			idLib::Warning( "cacheMaterialImages: unknown argument '%s' (usage: cacheMaterialImages [loaded] [filter <substr>] [force] [fast])", arg );
			return;
		}
	}

	const bool savedHQ = image_highQualityCompression.GetBool();
	struct cacheMaterialImagesScope_t
	{
		bool* insideLevelLoadPtr;
		bool* preloadingMapImagesPtr;
		bool* cacheImagesPtr;
		bool* cacheImagesForcePtr;
		bool savedHQ;
		bool savedInsideLevelLoad;
		bool savedPreloadingMapImages;
		bool savedCacheImages;
		bool savedCacheImagesForce;

		cacheMaterialImagesScope_t( bool* insidePtr, bool* preloadPtr, bool* cachePtr, bool* forcePtr, bool hqSaved, bool forceBake, bool fastBake )
			: insideLevelLoadPtr( insidePtr )
			, preloadingMapImagesPtr( preloadPtr )
			, cacheImagesPtr( cachePtr )
			, cacheImagesForcePtr( forcePtr )
			, savedHQ( hqSaved )
			, savedInsideLevelLoad( *insidePtr )
			, savedPreloadingMapImages( *preloadPtr )
			, savedCacheImages( *cachePtr )
			, savedCacheImagesForce( *forcePtr )
		{
			image_highQualityCompression.SetBool( !fastBake );
			*insideLevelLoadPtr = true;
			*preloadingMapImagesPtr = false;
			*cacheImagesPtr = true;
			*cacheImagesForcePtr = forceBake;
		}

		~cacheMaterialImagesScope_t()
		{
			*cacheImagesForcePtr = savedCacheImagesForce;
			*cacheImagesPtr = savedCacheImages;
			*preloadingMapImagesPtr = savedPreloadingMapImages;
			*insideLevelLoadPtr = savedInsideLevelLoad;
			image_highQualityCompression.SetBool( savedHQ );
		}
	} cvarScope( &globalImages->insideLevelLoad, &globalImages->preloadingMapImages,
				 &globalImages->cacheImages, &globalImages->cacheImagesForce,
				 savedHQ, forceBake, fastBake );

	const int startMs = Sys_Milliseconds();

	idList<idImage*> uniqueImages;
	idHashIndex seenHash( 4096, 4096 );
	int materialsScanned = 0;

	const int numMaterials = declManager->GetNumDecls( DECL_MATERIAL );
	for( int i = 0; i < numMaterials; i++ )
	{
		const idDecl* decl = declManager->DeclByIndex( DECL_MATERIAL, i, false );
		if( decl == NULL )
		{
			continue;
		}
		if( onlyLoaded && decl->GetState() != DS_PARSED )
		{
			continue;
		}
		if( hasFilter && idStr::FindText( decl->GetName(), filterSubstr.c_str(), false ) == -1 )
		{
			continue;
		}

		const idMaterial* mat = declManager->MaterialByIndex( i, !onlyLoaded );
		if( mat == NULL )
		{
			continue;
		}
		materialsScanned++;

		for( int s = 0; s < mat->GetNumStages(); s++ )
		{
			const shaderStage_t* stage = mat->GetStage( s );
			if( stage == NULL )
			{
				continue;
			}
			if( stage->texture.cinematic == NULL && stage->texture.dynamic == DI_STATIC )
			{
				R_CollectMaterialImage( stage->texture.image, uniqueImages, seenHash );
			}
			if( stage->newStage != NULL )
			{
				const int numFragImages = Min( stage->newStage->numFragmentProgramImages, MAX_FRAGMENT_IMAGES );
				for( int k = 0; k < numFragImages; k++ )
				{
					R_CollectMaterialImage( stage->newStage->fragmentProgramImages[k], uniqueImages, seenHash );
				}
			}
		}

		R_CollectMaterialImage( mat->LightFalloffImage(), uniqueImages, seenHash );
		R_CollectMaterialImage( mat->GetDecalNormalImage(), uniqueImages, seenHash );
		R_CollectMaterialImage( mat->GetDecalMaskImage(), uniqueImages, seenHash );
		R_CollectMaterialImage( mat->GetEmissiveSpecImage(), uniqueImages, seenHash );

		const idMaterial::dualLayer_t* dl = mat->GetDualLayer();
		if( dl != NULL )
		{
			R_CollectMaterialImage( dl->bumpImage, uniqueImages, seenHash );
			R_CollectMaterialImage( dl->diffuseImage, uniqueImages, seenHash );
			R_CollectMaterialImage( dl->specularImage, uniqueImages, seenHash );
		}

		if( const fxVolumeSpec_t* fx = mat->GetFxVolumeSpec() )
		{
			R_CollectMaterialImage( fx->spriteImage, uniqueImages, seenHash );
			R_CollectMaterialImage( fx->bottom.image, uniqueImages, seenHash );
			R_CollectMaterialImage( fx->top.image, uniqueImages, seenHash );
		}
	}

	int upToDateCount = 0;
	int bakedCount = 0;
	int missingCount = 0;
	int failedCount = 0;
	int nvPackedCount = 0;

	if( uniqueImages.Num() > 0 )
	{
		common->Printf( "cacheMaterialImages: checking %d unique images from %d materials (hq=%d, force=%d, loadedOnly=%d)...\n",
						uniqueImages.Num(), materialsScanned, fastBake ? 0 : 1, forceBake ? 1 : 0, onlyLoaded ? 1 : 0 );

		CommandlineProgressBar progressBar( uniqueImages.Num(), renderSystem->GetWidth(), renderSystem->GetHeight() );
		progressBar.Start();

		for( int i = 0; i < uniqueImages.Num(); i++ )
		{
			idImage* image = uniqueImages[i];
			struct cacheImageStateScope_t
			{
				idImage* img;
				bool wasLoaded;
				idImageOpts savedOpts;
				bool savedDefaulted;
				ID_TIME_T savedSourceFileTime;
				ID_TIME_T savedBinaryFileTime;
				textureUsage_t savedUsage;
				textureRepeat_t savedRepeat;
				idStr savedImgName;
				bool savedSlotFallbackBaseColor;
				bool savedSlotWarnedNoAlpha;
				bool savedNormalVariancePackFailed;
				bool savedNormalVariancePackOwed;

				cacheImageStateScope_t( idImage* target )
					: img( target )
					, wasLoaded( target->isLoaded )
					, savedOpts( target->opts )
					, savedDefaulted( target->defaulted )
					, savedSourceFileTime( target->sourceFileTime )
					, savedBinaryFileTime( target->binaryFileTime )
					, savedUsage( target->usage )
					, savedRepeat( target->repeat )
					, savedImgName( target->imgName )
					, savedSlotFallbackBaseColor( target->slotFallbackBaseColor )
					, savedSlotWarnedNoAlpha( target->slotWarnedNoAlpha )
					, savedNormalVariancePackFailed( target->normalVariancePackFailed )
					, savedNormalVariancePackOwed( target->normalVariancePackOwed )
				{
					img->isLoaded = false;
					img->opts.format = FMT_NONE;
					img->opts.numLevels = 0;
				}

				~cacheImageStateScope_t()
				{
					img->isLoaded = wasLoaded;
					img->opts = savedOpts;
					img->defaulted = savedDefaulted;
					img->sourceFileTime = savedSourceFileTime;
					img->binaryFileTime = savedBinaryFileTime;
					img->usage = savedUsage;
					img->repeat = savedRepeat;
					img->imgName = savedImgName;
					img->slotFallbackBaseColor = savedSlotFallbackBaseColor;
					img->slotWarnedNoAlpha = savedSlotWarnedNoAlpha;
					img->normalVariancePackFailed = savedNormalVariancePackFailed;
					img->normalVariancePackOwed = savedNormalVariancePackOwed;
				}
			} imgScope( image );

			image->ActuallyLoadImage( false, NULL );

			switch( globalImages->cacheBakeOutcome )
			{
				case CACHE_BAKE_BAKED:
					bakedCount++;
					break;
				case CACHE_BAKE_MISSING:
					missingCount++;
					break;
				case CACHE_BAKE_FAILED:
					failedCount++;
					break;
				case CACHE_BAKE_UP_TO_DATE:
				default:
					upToDateCount++;
					break;
			}
			if( globalImages->cacheBakeNvPacked )
			{
				nvPackedCount++;
			}

			progressBar.Increment( false );
		}
	}

	const int endMs = Sys_Milliseconds();
	common->Printf( "cacheMaterialImages: materials=%d uniqueImages=%d upToDate=%d baked=%d missing=%d failed=%d nvPacked=%d hq=%d force=%d loadedOnly=%d (%.2fs)\n",
					materialsScanned, uniqueImages.Num(), upToDateCount, bakedCount, missingCount, failedCount, nvPackedCount,
					fastBake ? 0 : 1, forceBake ? 1 : 0, onlyLoaded ? 1 : 0, ( endMs - startMs ) * 0.001f );
}
#endif
void idImageManager::TouchImage( idImage* image )
{
	if( image == NULL )
	{
		return;
	}
	image->levelLoadReferenced = true;
	if( !insideLevelLoad )
	{
		image->referencedOutsideLevelLoad = true;
		if( !image->IsLoaded() )
		{
			image->ActuallyLoadImage( false, nullptr );
		}
	}
}

void idImageManager::PurgeUnusedLevelCache()
{
	idScopedLoadSpan freeSpan( SPAN_FREE_IMG );
	int purged = 0, resident = 0, pins = 0;
	int64 bytes = 0;
	for( int i = 0; i < images.Num(); i++ )
	{
		idImage* image = images[i];
		const bool pinned = image->IsLoaded() && common->IsLevelAssetPinned( PRELOAD_IMAGE, image->GetName(), image->filter, image->repeat, image->usage, image->cubeFiles );
		if( image->IsLoaded() && !image->levelLoadReferenced && !pinned && !image->generatorFunction && !image->referencedOutsideLevelLoad && imageLevelLoadCount - image->lastUseLoad >= 1 )
		{
			image->opts.format = FMT_NONE;
			image->opts.numLevels = 0;
			image->PurgeImage();
			purged++;
		}
		pins += pinned ? 1 : 0;
		if( image->IsLoaded() )
		{
			resident++; bytes += image->StorageSize();
		}
	}
	common->ReportLevelCache( 0, -1, resident, purged, pins, bytes );
}
