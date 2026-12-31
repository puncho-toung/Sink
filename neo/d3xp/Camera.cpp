/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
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

#include "Game_local.h"
#include "Camera_local.h"
#include "../framework/AtomicFileStage.h"
#include "../framework/Prefetch.h"

extern idCVar r_preferGltf;
extern idCVar binaryLoadAnim;
extern idCVar binaryLoadRenderModels;

/*
===============================================================================

  idCamera

  Base class for cameras

===============================================================================
*/

ABSTRACT_DECLARATION( idEntity, idCamera )
END_CLASS

/*
=====================
idCamera::Spawn
=====================
*/
void idCamera::Spawn()
{
}

/*
=====================
idCamera::GetRenderView
=====================
*/
renderView_t* idCamera::GetRenderView()
{
	renderView_t* rv = idEntity::GetRenderView();
	GetViewParms( rv );
	return rv;
}

/***********************************************************************

  idCameraView

***********************************************************************/
const idEventDef EV_Camera_SetAttachments( "<getattachments>", NULL );

CLASS_DECLARATION( idCamera, idCameraView )
EVENT( EV_Activate,				idCameraView::Event_Activate )
EVENT( EV_Camera_SetAttachments, idCameraView::Event_SetAttachments )
END_CLASS


/*
===============
idCameraView::idCameraView
================
*/
idCameraView::idCameraView()
{
	fov = 90.0f;
	attachedTo = NULL;
	attachedView = NULL;
}

/*
===============
idCameraView::Save
================
*/
void idCameraView::Save( idSaveGame* savefile ) const
{
	savefile->WriteFloat( fov );
	savefile->WriteObject( attachedTo );
	savefile->WriteObject( attachedView );
}

/*
===============
idCameraView::Restore
================
*/
void idCameraView::Restore( idRestoreGame* savefile )
{
	savefile->ReadFloat( fov );
	savefile->ReadObject( reinterpret_cast<idClass*&>( attachedTo ) );
	savefile->ReadObject( reinterpret_cast<idClass*&>( attachedView ) );
}

/*
===============
idCameraView::Event_SetAttachments
================
*/
void idCameraView::Event_SetAttachments()
{
	SetAttachment( &attachedTo, "attachedTo" );
	SetAttachment( &attachedView, "attachedView" );
}

/*
===============
idCameraView::Event_Activate
================
*/
void idCameraView::Event_Activate( idEntity* activator )
{
	if( spawnArgs.GetBool( "trigger" ) )
	{
		if( gameLocal.GetCamera() != this )
		{
			if( g_debugCinematic.GetBool() )
			{
				gameLocal.Printf( "%d: '%s' start\n", gameLocal.framenum, GetName() );
			}

			gameLocal.SetCamera( this );
		}
		else
		{
			if( g_debugCinematic.GetBool() )
			{
				gameLocal.Printf( "%d: '%s' stop\n", gameLocal.framenum, GetName() );
			}
			gameLocal.SetCamera( NULL );
		}
	}
}

/*
=====================
idCameraView::Stop
=====================
*/
void idCameraView::Stop()
{
	if( g_debugCinematic.GetBool() )
	{
		gameLocal.Printf( "%d: '%s' stop\n", gameLocal.framenum, GetName() );
	}
	gameLocal.SetCamera( NULL );
	ActivateTargets( gameLocal.GetLocalPlayer() );
}


/*
=====================
idCameraView::Spawn
=====================
*/
void idCameraView::SetAttachment( idEntity** e, const char* p )
{
	const char* cam = spawnArgs.GetString( p );
	if( strlen( cam ) )
	{
		*e = gameLocal.FindEntity( cam );
	}
}


/*
=====================
idCameraView::Spawn
=====================
*/
void idCameraView::Spawn()
{
	// if no target specified use ourself
	const char* cam = spawnArgs.GetString( "cameraTarget" );
	if( strlen( cam ) == 0 )
	{
		spawnArgs.Set( "cameraTarget", spawnArgs.GetString( "name" ) );
	}
	fov = spawnArgs.GetFloat( "fov", "90" );

	PostEventMS( &EV_Camera_SetAttachments, 0 );

	UpdateChangeableSpawnArgs( NULL );
}

/*
=====================
idCameraView::GetViewParms
=====================
*/
void idCameraView::GetViewParms( renderView_t* view )
{
	assert( view );

	if( view == NULL )
	{
		return;
	}

	idVec3 dir;
	idEntity* ent;

	if( attachedTo )
	{
		ent = attachedTo;
	}
	else
	{
		ent = this;
	}

	view->vieworg = ent->GetPhysics()->GetOrigin();
	if( attachedView )
	{
		dir = attachedView->GetPhysics()->GetOrigin() - view->vieworg;
		dir.Normalize();
		view->viewaxis = dir.ToMat3();
	}
	else
	{
		view->viewaxis = ent->GetPhysics()->GetAxis();
	}

	gameLocal.CalcFov( fov, view->fov_x, view->fov_y );
}

/*
===============================================================================

  idCameraAnim

===============================================================================
*/

const idEventDef EV_Camera_Start( "start", NULL );
const idEventDef EV_Camera_Stop( "stop", NULL );

CLASS_DECLARATION( idCamera, idCameraAnim )
EVENT( EV_Thread_SetCallback,	idCameraAnim::Event_SetCallback )
EVENT( EV_Camera_Stop,			idCameraAnim::Event_Stop )
EVENT( EV_Camera_Start,			idCameraAnim::Event_Start )
EVENT( EV_Activate,				idCameraAnim::Event_Activate )
END_CLASS


/*
=====================
idCameraAnim::idCameraAnim
=====================
*/
idCameraAnim::idCameraAnim()
{
	threadNum = 0;
	offset.Zero();
	frameRate = 0;
	cycle = 1;
	starttime = 0;
	activator = NULL;
	soundCut = -1;		//puncho - R-E6-7

}

/*
=====================
idCameraAnim::~idCameraAnim
=====================
*/
idCameraAnim::~idCameraAnim()
{
	if( gameLocal.GetCamera() == this )
	{
		gameLocal.SetCamera( NULL );
	}
}

/*
===============
idCameraAnim::Save
================
*/
void idCameraAnim::Save( idSaveGame* savefile ) const
{
	savefile->WriteInt( threadNum );
	savefile->WriteVec3( offset );
	savefile->WriteInt( frameRate );
	savefile->WriteInt( starttime );
	savefile->WriteInt( cycle );
	activator.Save( savefile );
}

/*
===============
idCameraAnim::Restore
================
*/
void idCameraAnim::Restore( idRestoreGame* savefile )
{
	savefile->ReadInt( threadNum );
	savefile->ReadVec3( offset );
	savefile->ReadInt( frameRate );
	savefile->ReadInt( starttime );
	savefile->ReadInt( cycle );
	activator.Restore( savefile );

	LoadAnim();
}

/*
=====================
idCameraAnim::Spawn
=====================
*/
void idCameraAnim::Spawn()
{
	if( spawnArgs.GetVector( "old_origin", "0 0 0", offset ) )
	{
		offset = GetPhysics()->GetOrigin() - offset;
	}
	else
	{
		offset.Zero();
	}

	// always think during cinematics
	SetCinematic( true );	//puncho - P2b.2.1a

	LoadAnim();
}

/*
================
idCameraAnim::Load
================
*/
void idCameraAnim::LoadAnim()
{
	int			version;
	idLexer		parser( LEXFL_ALLOWPATHNAMES | LEXFL_NOSTRINGESCAPECHARS | LEXFL_NOSTRINGCONCAT );
	idToken		token;
	int			numFrames;
	int			numCuts;
	int			i;
	idStr		filename;
	const char*	key;
	idStr		gltfFileName;
	idStr		animName;
	idStr		cameraNodeName;
	bool		isGLTF = false;

	key = spawnArgs.GetString( "anim" );
	if( !key || !key[ 0 ] )
	{
		gameLocal.Error( "Missing 'anim' key on '%s'", name.c_str() );
	}

	filename = spawnArgs.GetString( va( "anim %s", key ) );
	if( !filename.Length() )
	{
		// RB: TrenchBroom interop uses anim.<name> so we can build this up using FGD files
		filename = spawnArgs.GetString( va( "anim.%s", key ) );
	}

	if( filename.Length() )
	{
		if( Camera_SplitGltfCameraSpec( filename.c_str(), gltfFileName, animName, cameraNodeName ) )
		{
			isGLTF = true;
		}
	}
	else
	{
		// Bare "anim" key pointing directly to a glTF/GLB (with or without #clip / @node) or legacy camera file
		if( Camera_SplitGltfCameraSpec( key, gltfFileName, animName, cameraNodeName ) )
		{
			isGLTF = true;
		}
		else
		{
			idStr keyStr( key );
			Camera_CanonicalizeVfsRelPath( keyStr );
			idStr keyExt;
			keyStr.ExtractFileExtension( keyExt );
			if( Camera_IsLegacyCameraExtension( keyExt ) )
			{
				filename = keyStr;
			}
			else
			{
				gameLocal.Error( "Missing 'anim.%s' key on '%s'", key, name.c_str() );
			}
		}
	}

	// Legacy-to-glTF redirection when r_preferGltf is enabled
	bool redirectedFromLegacy = false;
	bool sourcelessGltfCacheFallback = false;
	if( !isGLTF )
	{
		Camera_CanonicalizeVfsRelPath( filename );
		idStr ext;
		filename.ExtractFileExtension( ext );
		if( r_preferGltf.GetBool() && ( Camera_IsLegacyCameraExtension( ext ) || ext.IsEmpty() ) )
		{
			idStr stem = filename;
			if( !ext.IsEmpty() )
			{
				stem.StripFileExtension();
			}
			idStr glbPath = stem + ".glb";
			if( fileSystem->ReadFile( glbPath.c_str(), NULL ) >= 0 )
			{
				gltfFileName = glbPath;
				animName.Clear();
				isGLTF = true;
				redirectedFromLegacy = true;
			}
			else
			{
				idStr gltfPath = stem + ".gltf";
				if( fileSystem->ReadFile( gltfPath.c_str(), NULL ) >= 0 )
				{
					gltfFileName = gltfPath;
					animName.Clear();
					isGLTF = true;
					redirectedFromLegacy = true;
				}
				else
				{
					// Sourceless release pack support: if raw .md5camera is also absent,
					// check if a cooked glTF .bcanim exists at generated/cameraanim/<stem>.bcanim.
					idStr legacyCheck = filename;
					legacyCheck.SetFileExtension( MD5_CAMERA_EXT );
					if( fileSystem->ReadFile( legacyCheck.c_str(), NULL ) < 0 )
					{
						idStr candidateNode( spawnArgs.GetString( "camera_node", "" ) );
						candidateNode.StripLeading( ' ' );
						candidateNode.StripTrailing( ' ' );
						idStr candidateCache;
						Camera_BuildGltfCameraCachePath( glbPath.c_str(), "", candidateNode.c_str(), candidateCache );
						resolvedFile_t candLoc;
						memset( &candLoc, 0, sizeof( candLoc ) );
						if( fileSystem->LocateFile( candidateCache.c_str(), candLoc, FSFLAG_SEARCH_DIRS ) && candLoc.layer >= 0 )
						{
							gltfFileName = glbPath;
							animName.Clear();
							cameraNodeName = candidateNode;
							isGLTF = true;
							sourcelessGltfCacheFallback = true;
						}
					}
				}
			}
		}
	}

	if( isGLTF && cameraNodeName.IsEmpty() )
	{
		cameraNodeName = spawnArgs.GetString( "camera_node", "" );
		cameraNodeName.StripLeading( ' ' );
		cameraNodeName.StripTrailing( ' ' );
	}

	// Build generated .bcanim cache path (smfpack --release compatible for glTF!)
	idStr generatedFileName;
	idStr sourceFileName;
	if( isGLTF )
	{
		Camera_BuildGltfCameraCachePath( gltfFileName.c_str(), animName.c_str(), cameraNodeName.c_str(), generatedFileName );
		sourceFileName = gltfFileName;
	}
	else
	{
		generatedFileName = "generated/cameraanim/";
		generatedFileName.AppendPath( key );
		generatedFileName.SetFileExtension( CAMERA_ANIM_BINARYFILE_EXT );
		filename.SetFileExtension( MD5_CAMERA_EXT );
		sourceFileName = filename;
	}

	idStr srcExt;
	idStr( sourceFileName.c_str() ).ExtractFileExtension( srcExt );
	const bool isGltfJson = isGLTF && ( srcExt.Icmp( "gltf" ) == 0 );

	bcCacheFreshness_t fresh;
	bool evaluatedFresh = false;
	bool loadedFromCache = false;
	if( binaryLoadAnim.GetBool() || isGLTF || fileSystem->InProductionMode() || sourcelessGltfCacheFallback )
	{
		resolvedFile_t cacheLoc;
		memset( &cacheLoc, 0, sizeof( cacheLoc ) );
		if( fileSystem->LocateFile( generatedFileName.c_str(), cacheLoc, FSFLAG_SEARCH_DIRS ) && cacheLoc.layer >= 0 )
		{
			const bool cachedFromPack = ( cacheLoc.kind != 0 );
			const int cacheLayer = cacheLoc.layer;
			const char* cachedLooseOSPath = ( !cachedFromPack && cacheLoc.osPath[ 0 ] != '\0' ) ? cacheLoc.osPath : NULL;

			idFileLocal file( fileSystem->OpenFileReadMemory( generatedFileName.c_str() ) );
			if( file != NULL )
			{
				evaluatedFresh = true;
				if( LoadBinaryCamAnim( file, generatedFileName.c_str(), sourceFileName.c_str(),
									   cachedFromPack, cacheLayer, cachedLooseOSPath, fresh ) )
				{
					loadedFromCache = true;
					// For text .gltf files with external .bin buffers, invalidate cache if any external .bin is newer.
					if( isGltfJson && fresh.hasSource && !fresh.useLegacyOrPackedFallback && !fileSystem->InProductionMode() )
					{
						const ID_TIME_T extMaxTs = Camera_ComputeGltfExternalBinMaxTimestamp( sourceFileName.c_str() );
						if( extMaxTs > 0 && extMaxTs != FILE_NOT_FOUND_TIMESTAMP &&
							extMaxTs > fresh.sourceTimestamp && cacheLoc.timestamp > 0 && extMaxTs > cacheLoc.timestamp )
						{
							loadedFromCache = false;
							cameraCuts.Clear();
							camera.Clear();
							frameRate = 0;
						}
					}
				}
			}

			if( !loadedFromCache )
			{
				if( !evaluatedFresh )
				{
					BC_EvaluateCacheFreshness( generatedFileName.c_str(), sourceFileName.c_str(),
											   NULL, cachedFromPack, cacheLayer, cachedLooseOSPath, fresh );
					evaluatedFresh = true;
				}
				// Delete stale/corrupt write-layer loose .bcanim by exact OS path ONLY when hasSource is true and not already deleted.
				if( !fresh.deletedStaleLoose && fresh.hasSource && !fresh.useLegacyOrPackedFallback &&
					!cachedFromPack && cacheLayer == fileSystem->GetWriteLayer() && cachedLooseOSPath != NULL )
				{
					FS_RemoveExplicitOSFile( cachedLooseOSPath );
				}
			}
		}
	}

	if( !loadedFromCache )
	{
		if( isGLTF )
		{
			if( redirectedFromLegacy && !sourcelessGltfCacheFallback )
			{
				idStr err;
				if( !Camera_LoadCameraAnimFromGltfData( gltfFileName.c_str(), animName.c_str(), frameRate, cameraCuts, camera, &err, cameraNodeName.c_str() ) )
				{
					idStr legacyFallback = filename;
					legacyFallback.SetFileExtension( MD5_CAMERA_EXT );
					if( fileSystem->ReadFile( legacyFallback.c_str(), NULL ) >= 0 )
					{
						gameLocal.Warning( "idCameraAnim '%s': r_preferGltf candidate '%s' failed (%s); falling back to '%s'",
										   name.c_str(), gltfFileName.c_str(), err.c_str(), legacyFallback.c_str() );
						isGLTF = false;
						generatedFileName = "generated/cameraanim/";
						generatedFileName.AppendPath( key );
						generatedFileName.SetFileExtension( CAMERA_ANIM_BINARYFILE_EXT );
						filename = legacyFallback;
						sourceFileName = filename;
						evaluatedFresh = false;
					}
					else
					{
						gameLocal.Error( "idCameraAnim '%s': %s", name.c_str(), err.IsEmpty() ? "failed loading glTF camera" : err.c_str() );
					}
				}
			}
			else
			{
				gltfLoadAnim( gltfFileName, animName, cameraNodeName );
			}
		}
		if( !isGLTF )
		{
			if( !parser.LoadFile( filename ) )
			{
				gameLocal.Error( "Unable to load '%s' on '%s'", filename.c_str(), name.c_str() );
			}

			cameraCuts.Clear();
			cameraCuts.SetGranularity( 1 );
			camera.Clear();
			camera.SetGranularity( 1 );

			parser.ExpectTokenString( MD5_VERSION_STRING );
			version = parser.ParseInt();
			if( version != MD5_VERSION )
			{
				parser.Error( "Invalid version %d.  Should be version %d\n", version, MD5_VERSION );
			}

			// skip the commandline
			parser.ExpectTokenString( "commandline" );
			parser.ReadToken( &token );

			// parse num frames
			parser.ExpectTokenString( "numFrames" );
			numFrames = parser.ParseInt();
			if( numFrames <= 0 )
			{
				parser.Error( "Invalid number of frames: %d", numFrames );
			}

			// parse framerate
			parser.ExpectTokenString( "frameRate" );
			frameRate = parser.ParseInt();
			if( frameRate <= 0 )
			{
				parser.Error( "Invalid framerate: %d", frameRate );
			}

			// parse num cuts
			parser.ExpectTokenString( "numCuts" );
			numCuts = parser.ParseInt();
			if( ( numCuts < 0 ) || ( numCuts > numFrames ) )
			{
				parser.Error( "Invalid number of camera cuts: %d", numCuts );
			}

			// parse the camera cuts
			parser.ExpectTokenString( "cuts" );
			parser.ExpectTokenString( "{" );
			cameraCuts.SetNum( numCuts );
			for( i = 0; i < numCuts; i++ )
			{
				cameraCuts[ i ] = parser.ParseInt();
				if( ( cameraCuts[ i ] < 1 ) || ( cameraCuts[ i ] >= numFrames ) )
				{
					parser.Error( "Invalid camera cut" );
				}
			}
			parser.ExpectTokenString( "}" );

			// parse the camera frames
			parser.ExpectTokenString( "camera" );
			parser.ExpectTokenString( "{" );
			camera.SetNum( numFrames );
			for( i = 0; i < numFrames; i++ )
			{
				parser.Parse1DMatrix( 3, camera[ i ].t.ToFloatPtr() );
				parser.Parse1DMatrix( 3, camera[ i ].q.ToFloatPtr() );
				camera[ i ].fov = parser.ParseFloat();
			}
			parser.ExpectTokenString( "}" );
		}

		if( !evaluatedFresh )
		{
			BC_EvaluateCacheFreshness( generatedFileName.c_str(), sourceFileName.c_str(), NULL, false, -1, NULL, fresh );
			evaluatedFresh = true;
		}

		const bool suppressWrite = !binaryLoadAnim.GetBool() || fileSystem->InProductionMode() || fresh.suppressLooseWrite;
		if( !suppressWrite )
		{
			idAtomicFileStage stage;
			if( stage.BeginRelative( generatedFileName.c_str(), "fs_basepath", false ) )
			{
				const bool writeOk = WriteBinaryCamAnim( stage.GetFile(), fresh.sourceTimestamp, ( uint64 )fresh.sourceLength );
				if( !writeOk || !stage.Commit() )
				{
					stage.Abort();
					common->Warning( "idCameraAnim::LoadAnim: failed writing binary camera anim %s", generatedFileName.c_str() );
				}
			}
			else
			{
				common->Warning( "idCameraAnim::LoadAnim: failed staging binary camera anim %s", generatedFileName.c_str() );
			}
		}
	}
}

/*
===============
idCameraAnim::Start
================
*/
void idCameraAnim::Start()
{
	cycle = spawnArgs.GetInt( "cycle" );
	if( !cycle )
	{
		cycle = 1;
	}

	if( g_debugCinematic.GetBool() )
	{
		gameLocal.Printf( "%d: '%s' start\n", gameLocal.framenum, GetName() );
	}

	starttime = gameLocal.time;
	soundCut = -1;		//puncho - R-E6-7
	gameLocal.SetCamera( this );
	BecomeActive( TH_THINK );

	// if the player has already created the renderview for this frame, have him update it again so that the camera starts this frame
	if( gameLocal.GetLocalPlayer()->GetRenderView()->time[TIME_GROUP2] == gameLocal.fast.time )
	{
		gameLocal.GetLocalPlayer()->CalculateRenderView();
	}
}

/*
=====================
idCameraAnim::Stop
=====================
*/
void idCameraAnim::Stop()
{
	if( gameLocal.GetCamera() == this )
	{
		if( g_debugCinematic.GetBool() )
		{
			gameLocal.Printf( "%d: '%s' stop\n", gameLocal.framenum, GetName() );
		}

		BecomeInactive( TH_THINK );
		gameLocal.SetCamera( NULL );
		if( threadNum )
		{
			idThread::ObjectMoveDone( threadNum, this );
			threadNum = 0;
		}
		ActivateTargets( activator.GetEntity() );
	}
}

/*
=====================
idCameraAnim::Think
=====================
*/
void idCameraAnim::Think()
{
}

/*
=====================
idCameraAnim::GetViewParms
=====================
*/
void idCameraAnim::GetViewParms( renderView_t* view )
{
	int64			realFrame64;
	int64			frame64;
	int64			frameTime64;
	float			lerp;
	float			invlerp;
	cameraFrame_t*	camFrame;
	int				i;
	int				cut;
	idQuat			q1, q2, q3;

	assert( view );
	if( !view )
	{
		return;
	}

	if( camera.Num() == 0 || frameRate <= 0 )
	{
		// we most likely are in the middle of a restore
		// FIXME: it would be better to fix it so this doesn't get called during a restore
		return;
	}

	SetTimeState ts( GetTimeGroup() );

	frameTime64	= ( int64 )( gameLocal.time - starttime ) * ( int64 )frameRate;
	frame64		= frameTime64 / 1000LL;
	lerp		= ( float )( frameTime64 % 1000LL ) * 0.001f;

	// skip any frames where camera cuts occur
	realFrame64 = frame64;
	cut = 0;
	for( i = 0; i < cameraCuts.Num(); i++ )
	{
		if( frame64 < ( int64 )cameraCuts[ i ] )
		{
			break;
		}
		frame64++;
		cut++;
	}

	//puncho - R-E6-7: a camera cut (or the anim's first frame, or its wrap) jumps the listener; this runs inside the
	// view build, so it calls the sound world directly. Only as the active camera or the local player's private camera
	// view; not as a monitor's camera target (idCamera::GetRenderView).
	if( cut != soundCut )
	{
		const idPlayer* local = gameLocal.GetLocalPlayer();
		if( gameLocal.GetCamera() == this || ( local != NULL && local->GetPrivateCameraView() == this ) )
		{
			soundCut = cut;
			gameSoundWorld->ListenerCut( LCUT_CAMERA );
		}
	}

	if( g_debugCinematic.GetBool() )
	{
		const int64 prevFrameTime64 = ( int64 )( gameLocal.previousTime - starttime ) * ( int64 )frameRate;
		int64 prevFrame64 = prevFrameTime64 / 1000LL;
		int prevCut = 0;

		for( i = 0; i < cameraCuts.Num(); i++ )
		{
			if( prevFrame64 < ( int64 )cameraCuts[ i ] )
			{
				break;
			}
			prevFrame64++;
			prevCut++;
		}

		if( prevCut != cut )
		{
			gameLocal.Printf( "%d: '%s' cut %d\n", gameLocal.framenum, GetName(), cut );
		}
	}

	// clamp to the first frame.  also check if this is a one frame anim.  one frame anims would end immediately,
	// but since they're mainly used for static cams anyway, just stay on it infinitely.
	if( ( frame64 < 0 ) || ( camera.Num() < 2 ) )
	{
		view->viewaxis = camera[ 0 ].q.ToQuat().ToMat3();
		view->vieworg = camera[ 0 ].t + offset;
		view->fov_x = camera[ 0 ].fov;
	}
	else if( frame64 > ( int64 )( camera.Num() - 2 ) )
	{
		if( cycle > 0 )
		{
			cycle--;
		}

		if( cycle != 0 )
		{
			// advance start time so that we loop
			const int64 cycleDurationMs = ( ( int64 )( camera.Num() - cameraCuts.Num() ) * 1000LL ) / ( int64 )frameRate;
			if( cycleDurationMs <= 0 )
			{
				starttime = gameLocal.time;
			}
			else
			{
				starttime += ( int )Min( cycleDurationMs, ( int64 )INT_MAX );
			}
			soundCut = -1;		//puncho - R-E6-7: the wrap is a cut even when the anim has none
			GetViewParms( view );
			return;
		}

		Stop();
		if( gameLocal.GetCamera() != NULL )
		{
			// we activated another camera when we stopped, so get it's viewparms instead
			gameLocal.GetCamera()->GetViewParms( view );
			return;
		}
		else
		{
			// just use our last frame
			camFrame = &camera[ camera.Num() - 1 ];
			view->viewaxis = camFrame->q.ToQuat().ToMat3();
			view->vieworg = camFrame->t + offset;
			view->fov_x = camFrame->fov;
		}
	}
	else if( lerp == 0.0f )
	{
		camFrame = &camera[ ( int )frame64 ];
		view->viewaxis = camFrame[ 0 ].q.ToMat3();
		view->vieworg = camFrame[ 0 ].t + offset;
		view->fov_x = camFrame[ 0 ].fov;
	}
	else
	{
		camFrame = &camera[ ( int )frame64 ];
		invlerp = 1.0f - lerp;
		q1 = camFrame[ 0 ].q.ToQuat();
		q2 = camFrame[ 1 ].q.ToQuat();
		q3.Slerp( q1, q2, lerp );
		view->viewaxis = q3.ToMat3();
		view->vieworg = camFrame[ 0 ].t * invlerp + camFrame[ 1 ].t * lerp + offset;
		view->fov_x = camFrame[ 0 ].fov * invlerp + camFrame[ 1 ].fov * lerp;
	}

	gameLocal.CalcFov( view->fov_x, view->fov_x, view->fov_y );

	// setup the pvs for this frame
	UpdatePVSAreas( view->vieworg );

#if 0
	static int lastFrame = 0;
	static idVec3 lastFrameVec( 0.0f, 0.0f, 0.0f );
	if( gameLocal.time != lastFrame )
	{
		gameRenderWorld->DebugBounds( colorCyan, idBounds( view->vieworg ).Expand( 16.0f ), vec3_origin, 1 );
		gameRenderWorld->DebugLine( colorRed, view->vieworg, view->vieworg + idVec3( 0.0f, 0.0f, 2.0f ), 10000, false );
		gameRenderWorld->DebugLine( colorCyan, lastFrameVec, view->vieworg, 10000, false );
		gameRenderWorld->DebugLine( colorYellow, view->vieworg + view->viewaxis[ 0 ] * 64.0f, view->vieworg + view->viewaxis[ 0 ] * 66.0f, 10000, false );
		gameRenderWorld->DebugLine( colorOrange, view->vieworg + view->viewaxis[ 0 ] * 64.0f, view->vieworg + view->viewaxis[ 0 ] * 64.0f + idVec3( 0.0f, 0.0f, 2.0f ), 10000, false );
		lastFrameVec = view->vieworg;
		lastFrame = gameLocal.time;
	}
#endif

	if( g_showcamerainfo.GetBool() )
	{
		gameLocal.Printf( "^5Frame: ^7%lld/%d\n\n\n", ( long long )( realFrame64 + 1 ), camera.Num() - cameraCuts.Num() );
	}
}

/*
===============
idCameraAnim::Event_Activate
================
*/
void idCameraAnim::Event_Activate( idEntity* _activator )
{
	activator = _activator;
	if( GetThinkFlags() & TH_THINK )
	{
		Stop();
	}
	else
	{
		Start();
	}
}

void idCameraAnim::gltfLoadAnim( const idStr& gltfFileName, const idStr& animName, const idStr& cameraNodeName )
{
	idStr err;
	if( !Camera_LoadCameraAnimFromGltfData( gltfFileName.c_str(), animName.c_str(), frameRate, cameraCuts, camera, &err, cameraNodeName.c_str() ) )
	{
		gameLocal.Error( "idCameraAnim '%s': %s", name.c_str(), err.IsEmpty() ? "failed loading glTF camera" : err.c_str() );
	}
}

bool idCameraAnim::CookBinaryFromGltf( const char* gltfSpec, bool force, idStr* outErr )
{
	auto setErr = [&]( const char* msg ) -> bool
	{
		if( outErr != NULL )
		{
			*outErr = msg;
		}
		return false;
	};

	if( fileSystem == NULL )
	{
		return setErr( "fileSystem is not initialized" );
	}

	idStr gltfPath;
	idStr clipName;
	idStr nodeName;
	if( !Camera_SplitGltfCameraSpec( gltfSpec, gltfPath, clipName, nodeName ) )
	{
		return setErr( va( "Invalid glTF camera spec '%s'", gltfSpec != NULL ? gltfSpec : "" ) );
	}

	idStr generatedFileName;
	Camera_BuildGltfCameraCachePath( gltfPath.c_str(), clipName.c_str(), nodeName.c_str(), generatedFileName );

	idStr srcExt;
	gltfPath.ExtractFileExtension( srcExt );
	const bool isGltfJson = ( srcExt.Icmp( "gltf" ) == 0 );

	bcCacheFreshness_t fresh;
	bool evaluatedFresh = false;

	if( !force )
	{
		resolvedFile_t cacheLoc;
		memset( &cacheLoc, 0, sizeof( cacheLoc ) );
		if( fileSystem->LocateFile( generatedFileName.c_str(), cacheLoc, FSFLAG_SEARCH_DIRS ) && cacheLoc.layer >= 0 )
		{
			const bool cachedFromPack = ( cacheLoc.kind != 0 );
			const int cacheLayer = cacheLoc.layer;
			const char* cachedLooseOSPath = ( !cachedFromPack && cacheLoc.osPath[ 0 ] != '\0' ) ? cacheLoc.osPath : NULL;

			idFileLocal file( fileSystem->OpenFileReadMemory( generatedFileName.c_str() ) );
			if( file != NULL )
			{
				int tmpFrameRate = 0;
				idList<int> tmpCuts;
				idList<cameraFrame_t> tmpFrames;
				evaluatedFresh = true;
				if( Camera_LoadBinaryCamAnimData( file, generatedFileName.c_str(), gltfPath.c_str(),
										   cachedFromPack, cacheLayer, cachedLooseOSPath, fresh,
										   tmpFrameRate, tmpCuts, tmpFrames ) )
				{
					bool externalBinNewer = false;
					if( isGltfJson && fresh.hasSource && !fresh.useLegacyOrPackedFallback && !fileSystem->InProductionMode() )
					{
						const ID_TIME_T extMaxTs = Camera_ComputeGltfExternalBinMaxTimestamp( gltfPath.c_str() );
						if( extMaxTs > 0 && extMaxTs != FILE_NOT_FOUND_TIMESTAMP &&
							extMaxTs > fresh.sourceTimestamp && cacheLoc.timestamp > 0 && extMaxTs > cacheLoc.timestamp )
						{
							externalBinNewer = true;
						}
					}
					if( !externalBinNewer )
					{
						return true;
					}
				}
			}
		}
	}

	if( !evaluatedFresh )
	{
		BC_EvaluateCacheFreshness( generatedFileName.c_str(), gltfPath.c_str(), NULL, false, -1, NULL, fresh );
		evaluatedFresh = true;
	}

	if( !fresh.hasSource )
	{
		return setErr( va( "glTF camera source not found in VFS: '%s'", gltfPath.c_str() ) );
	}

	if( fileSystem->InProductionMode() )
	{
		return setErr( va( "Cannot write binary camera anim '%s' in production mode", generatedFileName.c_str() ) );
	}
	if( !force && fresh.suppressLooseWrite )
	{
		return true;
	}

	int cookedFrameRate = 0;
	idList<int> cookedCuts;
	idList<cameraFrame_t> cookedFrames;
	if( !Camera_LoadCameraAnimFromGltfData( gltfPath.c_str(), clipName.c_str(), cookedFrameRate, cookedCuts, cookedFrames, outErr, nodeName.c_str() ) )
	{
		return false;
	}

	idAtomicFileStage stage;
	if( !stage.BeginRelative( generatedFileName.c_str(), "fs_basepath", false ) )
	{
		return setErr( va( "Failed staging binary camera anim '%s'", generatedFileName.c_str() ) );
	}

	const bool writeOk = Camera_WriteBinaryCamAnimData( stage.GetFile(), cookedFrameRate, cookedCuts, cookedFrames,
												 fresh.sourceTimestamp, ( uint64 )fresh.sourceLength );
	if( !writeOk || !stage.Commit() )
	{
		stage.Abort();
		return setErr( va( "Failed writing binary camera anim '%s'", generatedFileName.c_str() ) );
	}

	common->Printf( "Writing %s\n", generatedFileName.c_str() );
	return true;
}

bool idCameraAnim::WriteBinaryCamAnim( idFile* file, ID_TIME_T sourceTimeStamp, uint64 sourceLength ) const
{
	return Camera_WriteBinaryCamAnimData( file, frameRate, cameraCuts, camera, sourceTimeStamp, sourceLength );
}

bool idCameraAnim::LoadBinaryCamAnim( idFile* file,
									  const char* generatedRelPath,
									  const char* sourceRelPath,
									  bool cachedFromPack,
									  int cacheLayer,
									  const char* cachedLooseOSPath,
									  bcCacheFreshness_t& outFresh )
{
	return Camera_LoadBinaryCamAnimData( file, generatedRelPath, sourceRelPath, cachedFromPack, cacheLayer, cachedLooseOSPath,
								  outFresh, frameRate, cameraCuts, camera );
}

/*
===============================================================================

  Batch glTF Asset Cooking & Camera Self-Test Console Commands

===============================================================================
*/

namespace
{

struct FileListGuard
{
	idFileList* list;

	explicit FileListGuard( idFileList* inList ) : list( inList ) {}
	~FileListGuard()
	{
		if( list != NULL && fileSystem != NULL )
		{
			fileSystem->FreeFileList( list );
			list = NULL;
		}
	}

	FileListGuard( const FileListGuard& ) = delete;
	FileListGuard& operator=( const FileListGuard& ) = delete;
};

static bool ExtractModelDefMeshName( const char* text, int textLen, const char* fileName, int lineNum, idStr& outMeshName )
{
	outMeshName.Clear();
	if( text == NULL || textLen <= 0 )
	{
		return false;
	}

	idLexer src;
	src.LoadMemory( text, textLen, fileName != NULL ? fileName : "", lineNum );
	src.SetFlags( DECL_LEXER_FLAGS | LEXFL_NOERRORS | LEXFL_NOWARNINGS );
	if( !src.SkipUntilString( "{" ) )
	{
		return false;
	}

	idToken token;
	int braceDepth = 0;
	while( src.ReadToken( &token ) )
	{
		if( token == "{" )
		{
			braceDepth++;
			continue;
		}
		if( token == "}" )
		{
			if( braceDepth == 0 )
			{
				break;
			}
			braceDepth--;
			continue;
		}
		if( braceDepth == 0 && token == "mesh" )
		{
			idToken tok2;
			if( src.PeekTokenString( "[" ) )
			{
				while( src.ReadToken( &tok2 ) )
				{
					if( tok2 == "]" )
					{
						break;
					}
				}
			}
			if( src.ReadToken( &tok2 ) )
			{
				outMeshName = tok2;
				return !outMeshName.IsEmpty();
			}
			return false;
		}
	}

	return false;
}

static bool ExtractEntityDefDictNoMedia( const idDecl* rawDecl,
										 const idHashIndex& entityDefHash,
										 const idStrList& entityDefNames,
										 idDict& outDict,
										 int depth = 0 )
{
	outDict.Clear();
	if( rawDecl == NULL || declManager == NULL || depth > 16 )
	{
		return false;
	}

	const int textLen = rawDecl->GetTextLength();
	if( textLen <= 0 )
	{
		return false;
	}

	idTempArray<char> textBuf( ( unsigned int )textLen + 1 );
	rawDecl->GetText( textBuf.Ptr() );
	textBuf[ ( unsigned int )textLen ] = '\0';

	idLexer src;
	src.LoadMemory( textBuf.Ptr(), textLen, rawDecl->GetFileName(), rawDecl->GetLineNum() );
	src.SetFlags( DECL_LEXER_FLAGS | LEXFL_NOERRORS | LEXFL_NOWARNINGS );
	if( !src.SkipUntilString( "{" ) )
	{
		return false;
	}

	idToken token, token2;
	while( src.ReadToken( &token ) )
	{
		if( !token.Icmp( "}" ) )
		{
			break;
		}
		if( token.type != TT_STRING )
		{
			return false;
		}
		if( !src.ReadToken( &token2 ) )
		{
			return false;
		}
		outDict.Set( token, token2 );
	}

	outDict.Set( "classname", rawDecl->GetName() );

	idList<idStr> inheritNames;
	while( 1 )
	{
		const idKeyValue* kv = outDict.MatchPrefix( "inherit", NULL );
		if( kv == NULL )
		{
			break;
		}
		inheritNames.Append( kv->GetValue() );
		outDict.Delete( kv->GetKey() );
	}

	for( int i = 0; i < inheritNames.Num(); i++ )
	{
		idStr parentLower = inheritNames[ i ];
		parentLower.ToLower();
		const int hashKey = entityDefHash.GenerateKey( parentLower.c_str(), false );
		int parentIdx = -1;
		for( int idx = entityDefHash.First( hashKey ); idx != -1; idx = entityDefHash.Next( idx ) )
		{
			if( entityDefNames[ idx ] == parentLower )
			{
				parentIdx = idx;
				break;
			}
		}
		if( parentIdx >= 0 )
		{
			const idDecl* parentDecl = declManager->DeclByIndex( DECL_ENTITYDEF, parentIdx, false );
			if( parentDecl != NULL )
			{
				idDict parentDict;
				if( ExtractEntityDefDictNoMedia( parentDecl, entityDefHash, entityDefNames, parentDict, depth + 1 ) )
				{
					outDict.SetDefaults( &parentDict );
				}
			}
		}
	}

	return true;
}

struct CookSessionCleanupGuard
{
	idList<bool>			modelDefWasUnparsed;
	idList<idRenderModel*>	newlyLoadedModels;

	void TrackModel( idRenderModel* mdl )
	{
		if( mdl == NULL || mdl->IsDefaultModel() )
		{
			return;
		}
		for( int i = 0; i < newlyLoadedModels.Num(); i++ )
		{
			if( newlyLoadedModels[ i ] == mdl )
			{
				return;
			}
		}
		newlyLoadedModels.Append( mdl );
	}

	~CookSessionCleanupGuard()
	{
		if( declManager != NULL )
		{
			for( int i = modelDefWasUnparsed.Num() - 1; i >= 0; i-- )
			{
				if( !modelDefWasUnparsed[ i ] )
				{
					continue;
				}
				const idDecl* decl = declManager->DeclByIndex( DECL_MODELDEF, i, false );
				if( decl != NULL && decl->GetState() != DS_UNPARSED )
				{
					const_cast<idDecl*>( decl )->MakeDefault();
					const_cast<idDecl*>( decl )->Invalidate();
				}
			}
		}
		animationLib.FlushUnusedAnims();
		for( int k = newlyLoadedModels.Num() - 1; k >= 0; k-- )
		{
			if( newlyLoadedModels[ k ] != NULL && !newlyLoadedModels[ k ]->IsDefaultModel() )
			{
				newlyLoadedModels[ k ]->PurgeModel();
			}
		}
	}
};

} // anonymous namespace

CONSOLE_COMMAND( cacheGltfAssets, "Pre-cook all glTF/GLB render models, animations, and camera animations to binary caches", 0 )
{
	if( declManager == NULL || fileSystem == NULL || renderModelManager == NULL )
	{
		common->Warning( "cacheGltfAssets: engine subsystems not initialized" );
		return;
	}

	if( gameLocal.GameState() != GAMESTATE_NOMAP )
	{
		common->Warning( "cacheGltfAssets: cannot run while a map is loaded; disconnect first or run dedicated (+cacheGltfAssets +quit)" );
		return;
	}

	if( fileSystem->InProductionMode() )
	{
		common->Warning( "cacheGltfAssets: running in production mode; loose cache writes are disabled" );
		return;
	}

	bool force = false;
	for( int a = 1; a < args.Argc(); a++ )
	{
		if( idStr::Icmp( args.Argv( a ), "force" ) == 0 ||
			idStr::Icmp( args.Argv( a ), "-force" ) == 0 ||
			idStr::Icmp( args.Argv( a ), "1" ) == 0 )
		{
			force = true;
		}
	}

	if( force )
	{
		common->Printf( "cacheGltfAssets: force=1 (re-cooking glTF camera .bcanim caches)\n" );
	}
	if( !binaryLoadRenderModels.GetBool() )
	{
		common->Warning( "cacheGltfAssets: binaryLoadRenderModels is 0; .bglb caches will not be written" );
	}
	if( !binaryLoadAnim.GetBool() )
	{
		common->Warning( "cacheGltfAssets: binaryLoadAnim is 0; .bMD5anim/.bcanim caches will not be written" );
	}

	int modelDefsProcessed = 0;
	int modelDefsFailed = 0;
	int standaloneModelsProcessed = 0;
	int camerasCooked = 0;
	int cameraErrors = 0;

	CookSessionCleanupGuard cleanupGuard;

	// Snapshot pre-existing DECL_MODELDEF parse states and pre-resident models so we release all newly-loaded session state on exit
	const int numModelDefs = declManager->GetNumDecls( DECL_MODELDEF );
	cleanupGuard.modelDefWasUnparsed.SetNum( numModelDefs );
	idList<idRenderModel*> preResidentPtrs;
	idStrList preResidentMeshNames;
	idHashIndex preResidentMeshHash;

	auto addPreResidentMeshName = [&]( const char* rawName )
	{
		if( rawName == NULL || rawName[ 0 ] == '\0' )
		{
			return;
		}
		idStr lower( rawName );
		Camera_CanonicalizeVfsRelPath( lower );
		lower.ToLower();
		const int hk = preResidentMeshHash.GenerateKey( lower.c_str(), false );
		for( int idx = preResidentMeshHash.First( hk ); idx != -1; idx = preResidentMeshHash.Next( idx ) )
		{
			if( preResidentMeshNames[ idx ] == lower )
			{
				return;
			}
		}
		const int newIdx = preResidentMeshNames.Append( lower );
		preResidentMeshHash.Add( hk, newIdx );
	};

	auto isPreResidentModel = [&]( idRenderModel* mdl ) -> bool
	{
		if( mdl == NULL || mdl->IsDefaultModel() )
		{
			return true;
		}
		for( int i = 0; i < preResidentPtrs.Num(); i++ )
		{
			if( preResidentPtrs[ i ] == mdl )
			{
				return true;
			}
		}
		const char* mdlName = mdl->Name();
		if( mdlName != NULL && mdlName[ 0 ] != '\0' )
		{
			idStr lower( mdlName );
			Camera_CanonicalizeVfsRelPath( lower );
			lower.ToLower();
			const int hk = preResidentMeshHash.GenerateKey( lower.c_str(), false );
			for( int idx = preResidentMeshHash.First( hk ); idx != -1; idx = preResidentMeshHash.Next( idx ) )
			{
				if( preResidentMeshNames[ idx ] == lower )
				{
					return true;
				}
			}
			idStr stem = lower;
			stem.StripFileExtension();
			const int stemHk = preResidentMeshHash.GenerateKey( stem.c_str(), false );
			for( int idx = preResidentMeshHash.First( stemHk ); idx != -1; idx = preResidentMeshHash.Next( idx ) )
			{
				if( preResidentMeshNames[ idx ] == stem )
				{
					return true;
				}
			}
		}
		return false;
	};

	for( int i = 0; i < numModelDefs; i++ )
	{
		const idDecl* decl = declManager->DeclByIndex( DECL_MODELDEF, i, false );
		const bool wasUnparsed = ( decl != NULL && decl->GetState() == DS_UNPARSED );
		cleanupGuard.modelDefWasUnparsed[ i ] = wasUnparsed;
		if( decl == NULL )
		{
			continue;
		}
		if( !wasUnparsed && decl->GetState() == DS_PARSED )
		{
			const idDeclModelDef* parsedDef = static_cast<const idDeclModelDef*>( decl );
			if( parsedDef->ModelHandle() != NULL )
			{
				preResidentPtrs.Append( parsedDef->ModelHandle() );
			}
		}
		else if( wasUnparsed )
		{
			const int textLen = decl->GetTextLength();
			if( textLen > 0 )
			{
				idTempArray<char> textBuf( ( unsigned int )textLen + 1 );
				decl->GetText( textBuf.Ptr() );
				textBuf[ ( unsigned int )textLen ] = '\0';
				if( idStr::FindText( textBuf.Ptr(), "mesh", false ) >= 0 )
				{
					idStr meshName;
					if( ExtractModelDefMeshName( textBuf.Ptr(), textLen, decl->GetFileName(), decl->GetLineNum(), meshName ) &&
						renderModelManager->IsResident( meshName.c_str() ) )
					{
						addPreResidentMeshName( meshName.c_str() );
						idStr stem( meshName );
						Camera_CanonicalizeVfsRelPath( stem );
						stem.StripFileExtension();
						addPreResidentMeshName( stem.c_str() );
					}
				}
			}
		}
	}

	// Track canonicalized lowercased mesh paths already cooked via DECL_MODELDEF
	idStrList modelDefMeshes;
	idHashIndex modelDefMeshHash;
	auto recordModelDefMeshLower = [&]( const idStr& canonPath )
	{
		idStr lower = canonPath;
		lower.ToLower();
		const int hashKey = modelDefMeshHash.GenerateKey( lower.c_str(), false );
		for( int idx = modelDefMeshHash.First( hashKey ); idx != -1; idx = modelDefMeshHash.Next( idx ) )
		{
			if( modelDefMeshes[ idx ] == lower )
			{
				return;
			}
		}
		const int newIdx = modelDefMeshes.Append( lower );
		modelDefMeshHash.Add( hashKey, newIdx );
	};
	auto addModelDefMesh = [&]( const char* rawMeshName )
	{
		if( rawMeshName == NULL || rawMeshName[ 0 ] == '\0' )
		{
			return;
		}
		idStr path;
		idStr clip;
		idStr node;
		if( Camera_SplitGltfCameraSpec( rawMeshName, path, clip, node ) )
		{
			recordModelDefMeshLower( path );
		}
		else if( r_preferGltf.GetBool() )
		{
			idStr legacyPath( rawMeshName );
			Camera_CanonicalizeVfsRelPath( legacyPath );
			idStr ext;
			legacyPath.ExtractFileExtension( ext );
			if( ext.Icmp( "md5mesh" ) == 0 )
			{
				idStr stem = legacyPath;
				stem.StripFileExtension();
				recordModelDefMeshLower( stem + ".glb" );
				recordModelDefMeshLower( stem + ".gltf" );
				recordModelDefMeshLower( stem + ".md5mesh.glb" );
				recordModelDefMeshLower( stem + ".md5mesh.gltf" );
			}
		}
	};
	auto hasModelDefMesh = [&]( const char* canonPath ) -> bool
	{
		idStr lower( canonPath );
		lower.ToLower();
		const int hashKey = modelDefMeshHash.GenerateKey( lower.c_str(), false );
		for( int idx = modelDefMeshHash.First( hashKey ); idx != -1; idx = modelDefMeshHash.Next( idx ) )
		{
			if( modelDefMeshes[ idx ] == lower )
			{
				return true;
			}
		}
		return false;
	};

	// Phase 1: Skinned models & anims via DECL_MODELDEF
	const bool preferGltf = r_preferGltf.GetBool();
	for( int i = 0; i < numModelDefs; i++ )
	{
		const idDecl* decl = declManager->DeclByIndex( DECL_MODELDEF, i, false );
		if( decl == NULL )
		{
			continue;
		}

		const int textLen = decl->GetTextLength();
		if( textLen <= 0 )
		{
			continue;
		}

		idTempArray<char> textBuf( ( unsigned int )textLen + 1 );
		decl->GetText( textBuf.Ptr() );
		textBuf[ ( unsigned int )textLen ] = '\0';

		const bool hasGltfText =
			idStr::FindText( textBuf.Ptr(), ".glb", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), ".gltf", false ) >= 0;
		const bool hasRedirectableMd5 = preferGltf && (
			idStr::FindText( textBuf.Ptr(), ".md5mesh", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), ".md5anim", false ) >= 0 );

		if( !hasGltfText && !hasRedirectableMd5 )
		{
			continue;
		}

		try
		{
			const idDeclModelDef* modelDef = static_cast<const idDeclModelDef*>(
				declManager->FindType( DECL_MODELDEF, decl->GetName(), false ) );
			if( modelDef != NULL && modelDef->GetState() != DS_DEFAULTED )
			{
				modelDefsProcessed++;
				addModelDefMesh( modelDef->GetModelName() );
				idRenderModel* mdl = modelDef->ModelHandle();
				if( mdl != NULL )
				{
					addModelDefMesh( mdl->Name() );
					if( !isPreResidentModel( mdl ) )
					{
						cleanupGuard.TrackModel( mdl );
					}
				}
			}
			else
			{
				modelDefsFailed++;
			}
		}
		catch( idException& ex )
		{
			modelDefsFailed++;
			const idDeclModelDef* partialModelDef = static_cast<const idDeclModelDef*>( decl );
			if( partialModelDef->ModelHandle() != NULL && !isPreResidentModel( partialModelDef->ModelHandle() ) )
			{
				cleanupGuard.TrackModel( partialModelDef->ModelHandle() );
			}
			const_cast<idDecl*>( decl )->MakeDefault();
			const_cast<idDecl*>( decl )->Invalidate();
			common->Warning( "cacheGltfAssets: modelDef '%s' threw exception (%s); aborting batch", decl->GetName(), ex.GetError() );
			return;
		}
	}

	// Phase 2: Collect deduplicated glTF camera specs from DECL_ENTITYDEF + VFS scan
	idStrList cameraSpecs;
	idHashIndex cameraSpecHash;

	auto addCameraSpec = [&]( const char* canonPath, const char* clipName, const char* nodeName )
	{
		if( canonPath == NULL || canonPath[ 0 ] == '\0' )
		{
			return;
		}
		idStr fullSpec( canonPath );
		const bool hasClip = ( clipName != NULL && clipName[ 0 ] != '\0' );
		const bool hasNode = ( nodeName != NULL && nodeName[ 0 ] != '\0' );
		if( hasClip )
		{
			fullSpec += "#";
			fullSpec += clipName;
		}
		if( hasNode )
		{
			fullSpec += "@";
			fullSpec += nodeName;
		}
		else if( hasClip && strchr( clipName, '@' ) != NULL )
		{
			// Disambiguate a clip name containing '@' when nodeName is empty
			fullSpec += "@";
		}

		idStr lower = fullSpec;
		lower.ToLower();
		const int key = cameraSpecHash.GenerateKey( lower.c_str(), false );
		for( int idx = cameraSpecHash.First( key ); idx != -1; idx = cameraSpecHash.Next( idx ) )
		{
			if( cameraSpecs[ idx ].Icmp( fullSpec ) == 0 )
			{
				return;
			}
		}
		const int newIdx = cameraSpecs.Append( fullSpec );
		cameraSpecHash.Add( key, newIdx );
	};

	// Phase 2a: Non-parsing scan of DECL_ENTITYDEF for idCameraAnim entities (zero CacheDictionaryMedia)
	const int numEntityDefs = declManager->GetNumDecls( DECL_ENTITYDEF );
	idStrList entityDefNames;
	idHashIndex entityDefHash;
	entityDefNames.SetNum( numEntityDefs );
	for( int i = 0; i < numEntityDefs; i++ )
	{
		const idDecl* rawDecl = declManager->DeclByIndex( DECL_ENTITYDEF, i, false );
		if( rawDecl != NULL && rawDecl->GetName() != NULL && rawDecl->GetName()[ 0 ] != '\0' )
		{
			idStr lower( rawDecl->GetName() );
			lower.ToLower();
			entityDefNames[ i ] = lower;
			entityDefHash.Add( entityDefHash.GenerateKey( lower.c_str(), false ), i );
		}
	}

	for( int i = 0; i < numEntityDefs; i++ )
	{
		const idDecl* rawDecl = declManager->DeclByIndex( DECL_ENTITYDEF, i, false );
		if( rawDecl == NULL )
		{
			continue;
		}

		const int textLen = rawDecl->GetTextLength();
		if( textLen <= 0 )
		{
			continue;
		}

		idTempArray<char> textBuf( ( unsigned int )textLen + 1 );
		rawDecl->GetText( textBuf.Ptr() );
		textBuf[ ( unsigned int )textLen ] = '\0';

		const bool hasCameraHint =
			idStr::FindText( textBuf.Ptr(), "idCameraAnim", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), "func_camera_anim", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), "inherit", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), ".md5camera", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), ".camera", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), ".glb", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), ".gltf", false ) >= 0;

		if( !hasCameraHint )
		{
			continue;
		}

		idDict entDict;
		if( !ExtractEntityDefDictNoMedia( rawDecl, entityDefHash, entityDefNames, entDict ) )
		{
			continue;
		}

		if( idStr::Icmp( entDict.GetString( "spawnclass" ), "idCameraAnim" ) != 0 )
		{
			continue;
		}

		idStr entCamNode( entDict.GetString( "camera_node", "" ) );
		entCamNode.StripLeading( ' ' );
		entCamNode.StripTrailing( ' ' );

		const int numKV = entDict.GetNumKeyVals();
		for( int kvIdx = 0; kvIdx < numKV; kvIdx++ )
		{
			const idKeyValue* kv = entDict.GetKeyVal( kvIdx );
			if( kv == NULL )
			{
				continue;
			}
			const idStr& k = kv->GetKey();
			const idStr& v = kv->GetValue();
			if( v.IsEmpty() )
			{
				continue;
			}

			const bool isAnimKey = ( k.Icmp( "anim" ) == 0 ) ||
								   ( idStr::Icmpn( k.c_str(), "anim ", 5 ) == 0 ) ||
								   ( idStr::Icmpn( k.c_str(), "anim.", 5 ) == 0 );
			if( !isAnimKey )
			{
				continue;
			}

			idStr gltfPath;
			idStr clipName;
			idStr nodeName;
			if( Camera_SplitGltfCameraSpec( v.c_str(), gltfPath, clipName, nodeName ) )
			{
				addCameraSpec( gltfPath.c_str(), clipName.c_str(), nodeName.IsEmpty() ? entCamNode.c_str() : nodeName.c_str() );
			}
			else if( preferGltf )
			{
				idStr valPath( v.c_str() );
				Camera_CanonicalizeVfsRelPath( valPath );
				idStr valExt;
				valPath.ExtractFileExtension( valExt );
				if( Camera_IsLegacyCameraExtension( valExt ) || ( k.Icmp( "anim" ) != 0 && valExt.IsEmpty() && valPath.Find( '/' ) >= 0 ) )
				{
					idStr stem = valPath;
					if( !valExt.IsEmpty() )
					{
						stem.StripFileExtension();
					}
					idStr glbPath = stem + ".glb";
					if( fileSystem->ReadFile( glbPath.c_str(), NULL ) >= 0 )
					{
						addCameraSpec( glbPath.c_str(), "", entCamNode.c_str() );
					}
					else
					{
						idStr gltfAlt = stem + ".gltf";
						if( fileSystem->ReadFile( gltfAlt.c_str(), NULL ) >= 0 )
						{
							addCameraSpec( gltfAlt.c_str(), "", entCamNode.c_str() );
						}
					}
				}
			}
		}
	}

	// Phase 2b: Single-pass VFS scan of models/**/*.{glb,gltf} (skipping models/animlibs/)
	idStrList visitedVfsPaths;
	idHashIndex visitedVfsHash;
	{
		FileListGuard files( fileSystem->ListFilesTree( "models", ".glb|.gltf", true ) );
		if( files.list != NULL )
		{
			const int numFiles = files.list->GetNumFiles();
			for( int f = 0; f < numFiles; f++ )
			{
				idStr path( files.list->GetFile( f ) );
				Camera_CanonicalizeVfsRelPath( path );
				if( path.IsEmpty() )
				{
					continue;
				}
				if( idStr::Icmpn( path.c_str(), "models/animlibs/", 16 ) == 0 )
				{
					continue;
				}

				idStr lowerPath = path;
				lowerPath.ToLower();
				const int visitKey = visitedVfsHash.GenerateKey( lowerPath.c_str(), false );
				bool alreadyVisited = false;
				for( int idx = visitedVfsHash.First( visitKey ); idx != -1; idx = visitedVfsHash.Next( idx ) )
				{
					if( visitedVfsPaths[ idx ] == lowerPath )
					{
						alreadyVisited = true;
						break;
					}
				}
				if( alreadyVisited )
				{
					continue;
				}
				const int visitIdx = visitedVfsPaths.Append( lowerPath );
				visitedVfsHash.Add( visitKey, visitIdx );

				cgltf_size numMeshes = 0;
				cgltf_size numCameras = 0;
				idStrList camClips;
				idStrList camNodes;
				if( !Camera_QuickInspectGltfHeader( path.c_str(), numMeshes, numCameras, &camClips, &camNodes ) )
				{
					continue;
				}

				if( numCameras > 0 )
				{
					if( numCameras == 1 || camNodes.Num() == 0 )
					{
						addCameraSpec( path.c_str(), "", "" );
					}
					for( int c = 0; c < camClips.Num(); c++ )
					{
						addCameraSpec( path.c_str(), camClips[ c ].c_str(), "" );
					}
					if( numCameras > 1 )
					{
						for( int n = 0; n < camNodes.Num(); n++ )
						{
							addCameraSpec( path.c_str(), "", camNodes[ n ].c_str() );
							for( int c = 0; c < camClips.Num(); c++ )
							{
								addCameraSpec( path.c_str(), camClips[ c ].c_str(), camNodes[ n ].c_str() );
							}
						}
					}
				}

				if( numMeshes > 0 && !hasModelDefMesh( path.c_str() ) )
				{
					const bool wasResident = renderModelManager->IsResident( path.c_str() );
					try
					{
						idRenderModel* mdl = renderModelManager->FindModel( path.c_str() );
						if( mdl != NULL && !mdl->IsDefaultModel() )
						{
							standaloneModelsProcessed++;
							if( !wasResident )
							{
								cleanupGuard.TrackModel( mdl );
							}
						}
					}
					catch( idException& ex )
					{
						common->Warning( "cacheGltfAssets: standalone model '%s' threw exception (%s); aborting batch", path.c_str(), ex.GetError() );
						return;
					}
				}
			}
		}
	}

	// Phase 2c: Cook all collected camera specs
	for( int i = 0; i < cameraSpecs.Num(); i++ )
	{
		idStr err;
		if( idCameraAnim::CookBinaryFromGltf( cameraSpecs[ i ].c_str(), force, &err ) )
		{
			camerasCooked++;
		}
		else
		{
			cameraErrors++;
			common->Warning( "cacheGltfAssets: camera '%s' failed: %s", cameraSpecs[ i ].c_str(), err.c_str() );
		}
	}

	common->Printf( "cacheGltfAssets: modelDefs=%d standaloneModels=%d cameras=%d cameraErrors=%d\n",
					modelDefsProcessed, standaloneModelsProcessed, camerasCooked, cameraErrors );
	if( modelDefsFailed > 0 )
	{
		common->Warning( "cacheGltfAssets: %d modelDef(s) defaulted or failed to parse", modelDefsFailed );
	}
}

CONSOLE_COMMAND( cameraSelfTest, "Run idCameraAnim glTF math, basis, and binary cache self-tests", 0 )
{
	int failures = 0;
	auto check = [&]( bool cond, const char* msg )
	{
		if( !cond )
		{
			failures++;
			common->Warning( "cameraSelfTest: FAIL: %s", msg );
		}
	};

	// Test 1: Synthetic Doom <-> glTF 2.0 Basis & TRS Round-Trip
	{
		struct BasisCase_t
		{
			const char*	label;
			idQuat		q;
			idVec3		t;
		};

		idQuat arb1( 0.37f, -0.52f, 0.61f, 0.46968f );
		arb1.Normalize();
		idQuat arb2( -0.60f, 0.20f, -0.40f, -0.66332f );
		arb2.Normalize();

		const BasisCase_t cases[] =
		{
			{ "identity",        idAngles( 0.0f,    0.0f,   0.0f ).ToQuat(),   idVec3( 0.0f,    0.0f,    0.0f ) },
			{ "+90 yaw",         idAngles( 0.0f,   90.0f,   0.0f ).ToQuat(),   idVec3( 100.0f, -250.0f,  42.5f ) },
			{ "-90 yaw",         idAngles( 0.0f,  -90.0f,   0.0f ).ToQuat(),   idVec3( -12.5f,   33.25f, -80.0f ) },
			{ "+45 pitch",       idAngles( 45.0f,   0.0f,   0.0f ).ToQuat(),   idVec3( 1.0f,     2.0f,    3.0f ) },
			{ "-45 pitch",       idAngles( -45.0f,  0.0f,   0.0f ).ToQuat(),   idVec3( -500.0f, 1234.0f, 67.0f ) },
			{ "yaw+pitch+roll",  idAngles( 23.5f, -137.0f, 31.25f ).ToQuat(),  idVec3( 88.1f,  -99.2f,  110.3f ) },
			{ "roll=180",        idAngles( 0.0f,    0.0f, 180.0f ).ToQuat(),   idVec3( 0.0f,     0.0f,   64.0f ) },
			{ "arbitrary quat1", arb1,                                         idVec3( 7.7f,    -8.8f,    9.9f ) },
			{ "arbitrary quat2", arb2,                                         idVec3( -1.0f,   -2.0f,   -3.0f ) }
		};

		const int numCases = ( int )( sizeof( cases ) / sizeof( cases[ 0 ] ) );
		for( int i = 0; i < numCases; i++ )
		{
			idQuat qIn = cases[ i ].q;
			qIn.Normalize();
			const idMat3 viewAxisIn = qIn.ToMat3();
			const idVec3 tIn = cases[ i ].t;

			float mGltf[ 16 ];
			Camera_DoomCameraFrameToGltfMatrix( viewAxisIn, tIn, mGltf );

			// Direct matrix -> Doom round-trip
			idCQuat cqOut;
			idVec3 tOut;
			Camera_GltfMatrixToDoomCameraFrame( mGltf, cqOut, tOut );
			const idQuat qOut = cqOut.ToQuat();
			const idMat3 viewAxisOut = qOut.ToMat3();

			const float qDot = idMath::Fabs( qIn.x * qOut.x + qIn.y * qOut.y + qIn.z * qOut.z + qIn.w * qOut.w );
			const float tErr = ( tIn - tOut ).Length();
			const float fErr = ( viewAxisIn[ 0 ] - viewAxisOut[ 0 ] ).Length();
			const float lErr = ( viewAxisIn[ 1 ] - viewAxisOut[ 1 ] ).Length();
			const float uErr = ( viewAxisIn[ 2 ] - viewAxisOut[ 2 ] ).Length();

			check( qDot > 0.99999f, va( "Test1 [%s] |dot(qIn,qOut)|=%.7f", cases[ i ].label, qDot ) );
			check( tErr < 1e-5f,    va( "Test1 [%s] tErr=%.7f", cases[ i ].label, tErr ) );
			check( fErr < 1e-5f,    va( "Test1 [%s] forwardErr=%.7f", cases[ i ].label, fErr ) );
			check( lErr < 1e-5f,    va( "Test1 [%s] leftErr=%.7f", cases[ i ].label, lErr ) );
			check( uErr < 1e-5f,    va( "Test1 [%s] upErr=%.7f", cases[ i ].label, uErr ) );

			// Also verify TRS Decompose -> Compose round-trip on the glTF matrix
			float trsT[ 3 ], trsR[ 4 ], trsS[ 3 ], mRecomposed[ 16 ];
			Camera_DecomposeColumnMajorTRS( mGltf, trsT, trsR, trsS );
			Camera_ComposeColumnMajorTRS( trsT, trsR, trsS, mRecomposed );
			idCQuat cqTrs;
			idVec3 tTrs;
			Camera_GltfMatrixToDoomCameraFrame( mRecomposed, cqTrs, tTrs );
			const idQuat qTrs = cqTrs.ToQuat();
			const float qTrsDot = idMath::Fabs( qIn.x * qTrs.x + qIn.y * qTrs.y + qIn.z * qTrs.z + qIn.w * qTrs.w );
			check( qTrsDot > 0.99999f, va( "Test1 [%s] TRS round-trip |dot|=%.7f", cases[ i ].label, qTrsDot ) );
		}

		// Degenerate zero matrix safety check
		float zeroM[ 16 ];
		memset( zeroM, 0, sizeof( zeroM ) );
		idCQuat cqDeg;
		idVec3 tDeg;
		Camera_GltfMatrixToDoomCameraFrame( zeroM, cqDeg, tDeg );
		const idQuat qDeg = cqDeg.ToQuat();
		check( std::isfinite( qDeg.x ) && std::isfinite( qDeg.y ) && std::isfinite( qDeg.z ) && std::isfinite( qDeg.w ) &&
			   Camera_IsFiniteVec3( tDeg ), "Test1 degenerate zero matrix produced non-finite output" );
	}

	// Test 2: .bcanim v101 Round-Trip via idFile_Memory
	{
		const int srcFrameRate = 30;
		idList<int> srcCuts;
		srcCuts.Append( 2 );
		srcCuts.Append( 5 );

		idList<cameraFrame_t> srcFrames;
		srcFrames.SetNum( 8 );
		for( int i = 0; i < srcFrames.Num(); i++ )
		{
			idQuat q = idAngles( ( float )i * 7.5f - 20.0f, ( float )i * 42.0f, ( float )i * 11.0f ).ToQuat();
			q.Normalize();
			srcFrames[ i ].q = q.ToCQuat();
			srcFrames[ i ].t.Set( ( float )i * 12.25f, -( float )i * 6.5f, 32.0f + ( float )i );
			srcFrames[ i ].fov = 60.0f + ( float )i * 4.5f;
		}

		const ID_TIME_T srcTs = 1700000123LL;
		const uint64 srcLen = 98765ULL;

		idFile_Memory mem( "cameraSelfTest.bcanim" );
		const bool wrote = Camera_WriteBinaryCamAnimData( &mem, srcFrameRate, srcCuts, srcFrames, srcTs, srcLen );
		check( wrote && mem.Length() > 20, "Test2 WriteBinaryCamAnimData failed" );

		if( wrote )
		{
			mem.MakeReadOnly();
			mem.Seek( 0, FS_SEEK_SET );

			// Verify exact v101 big-endian header fields (magic, sourceTimestamp, sourceLength)
			uint32 hdrMagic = 0;
			int64 hdrTs = 0;
			uint64 hdrLen = 0;
			check( mem.ReadBig( hdrMagic ) == sizeof( hdrMagic ) && hdrMagic == BCANIM_MAGIC, "Test2 v101 magic mismatch" );
			check( mem.ReadBig( hdrTs ) == sizeof( hdrTs ) && hdrTs == ( int64 )srcTs, "Test2 v101 timestamp mismatch" );
			check( mem.ReadBig( hdrLen ) == sizeof( hdrLen ) && hdrLen == srcLen, "Test2 v101 sourceLength mismatch" );

			mem.Seek( 0, FS_SEEK_SET );
			bcCacheFreshness_t fresh;
			int dstFrameRate = 0;
			idList<int> dstCuts;
			idList<cameraFrame_t> dstFrames;
			const bool loaded = Camera_LoadBinaryCamAnimData( &mem,
													   "generated/cameraanim/__camera_selftest__.bcanim",
													   "__camera_selftest_nonexistent__.glb",
													   false, -1, NULL, fresh,
													   dstFrameRate, dstCuts, dstFrames );
			check( loaded, "Test2 LoadBinaryCamAnimData failed" );
			check( dstFrameRate == srcFrameRate, "Test2 frameRate mismatch" );
			check( dstCuts.Num() == srcCuts.Num(), "Test2 cuts count mismatch" );
			for( int i = 0; i < Min( dstCuts.Num(), srcCuts.Num() ); i++ )
			{
				check( dstCuts[ i ] == srcCuts[ i ], va( "Test2 cut[%d] mismatch", i ) );
			}
			check( dstFrames.Num() == srcFrames.Num(), "Test2 frames count mismatch" );
			for( int i = 0; i < Min( dstFrames.Num(), srcFrames.Num() ); i++ )
			{
				check( dstFrames[ i ].fov == srcFrames[ i ].fov, va( "Test2 frame[%d].fov mismatch", i ) );
				check( dstFrames[ i ].q == srcFrames[ i ].q,     va( "Test2 frame[%d].q mismatch", i ) );
				check( dstFrames[ i ].t == srcFrames[ i ].t,     va( "Test2 frame[%d].t mismatch", i ) );
			}
		}
	}

	// Test 3: Live VFS Camera GLB Test
	int skipped = 0;
	{
		const bool explicitArg = ( args.Argc() > 1 && args.Argv( 1 )[ 0 ] != '\0' );
		const idStr testSpec = explicitArg ? args.Argv( 1 ) : "models/md5/cinematics/marscity/betrugercin1_cam_a.glb";
		idStr testPath;
		idStr testClip;
		idStr testNode;
		if( !Camera_SplitGltfCameraSpec( testSpec.c_str(), testPath, testClip, testNode ) )
		{
			check( false, va( "Test3 invalid glTF camera spec '%s'", testSpec.c_str() ) );
		}
		else if( fileSystem != NULL && fileSystem->ReadFile( testPath.c_str(), NULL ) >= 0 )
		{
			int liveFps = 0;
			idList<int> liveCuts;
			idList<cameraFrame_t> liveFrames;
			idStr liveErr;
			const bool ok = Camera_LoadCameraAnimFromGltfData( testPath.c_str(), testClip.c_str(),
														liveFps, liveCuts, liveFrames, &liveErr, testNode.c_str() );
			check( ok, va( "Test3 failed loading '%s': %s", testSpec.c_str(), liveErr.c_str() ) );
			if( ok )
			{
				check( liveFps > 0 && liveFps <= BCANIM_MAX_FRAMERATE, va( "Test3 invalid fps %d", liveFps ) );
				check( liveFrames.Num() > 0 && liveFrames.Num() <= BCANIM_MAX_FRAMES, va( "Test3 invalid frames %d", liveFrames.Num() ) );
				bool allFinite = true;
				for( int f = 0; f < liveFrames.Num(); f++ )
				{
					const cameraFrame_t& cf = liveFrames[ f ];
					const float qSq = cf.q.x * cf.q.x + cf.q.y * cf.q.y + cf.q.z * cf.q.z;
					if( !std::isfinite( cf.fov ) || cf.fov < 1.0f || cf.fov > 179.0f ||
						!Camera_IsFiniteVec3( cf.t ) ||
						!std::isfinite( cf.q.x ) || !std::isfinite( cf.q.y ) || !std::isfinite( cf.q.z ) ||
						qSq > 1.0001f )
					{
						allFinite = false;
						break;
					}
				}
				check( allFinite, va( "Test3 non-finite or invalid frame data in '%s'", testSpec.c_str() ) );
				for( int c = 0; c < liveCuts.Num(); c++ )
				{
					check( liveCuts[ c ] >= 1 && liveCuts[ c ] < liveFrames.Num() &&
						   ( c == 0 || liveCuts[ c ] > liveCuts[ c - 1 ] ),
						   va( "Test3 invalid cut[%d]=%d", c, liveCuts[ c ] ) );
				}
				common->Printf( "cameraSelfTest: live GLB '%s' ok (fps=%d frames=%d cuts=%d)\n",
								testSpec.c_str(), liveFps, liveFrames.Num(), liveCuts.Num() );
			}
		}
		else if( explicitArg )
		{
			check( false, va( "Test3 requested glTF camera not found in VFS: '%s'", testPath.c_str() ) );
		}
		else
		{
			skipped++;
			common->Printf( "cameraSelfTest: live GLB '%s' not present in VFS (skipped)\n", testPath.c_str() );
		}
	}

	if( failures == 0 )
	{
		if( skipped > 0 )
		{
			common->Printf( "cameraSelfTest: PASS (%d skipped)\n", skipped );
		}
		else
		{
			common->Printf( "cameraSelfTest: PASS\n" );
		}
	}
	else
	{
		common->Warning( "cameraSelfTest: FAIL (%d failure(s))\n", failures );
	}
}

/*
===============
idCameraAnim::Event_Start
================
*/
void idCameraAnim::Event_Start()
{
	Start();
}

/*
===============
idCameraAnim::Event_Stop
================
*/
void idCameraAnim::Event_Stop()
{
	Stop();
}

/*
================
idCameraAnim::Event_SetCallback
================
*/
void idCameraAnim::Event_SetCallback()
{
	if( ( gameLocal.GetCamera() == this ) && !threadNum )
	{
		threadNum = idThread::CurrentThreadNum();
		idThread::ReturnInt( true );
	}
	else
	{
		idThread::ReturnInt( false );
	}
}
