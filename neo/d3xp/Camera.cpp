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
#include "gltfParser.h"
#include "gltfExtras.h"
#include "../framework/AtomicFileStage.h"
#include "../framework/BinaryContainer.h"
#include "../framework/PositionedIO.h"
#include "../framework/Prefetch.h"


static const byte BCANIM_VERSION_V100 = 100;
static const uint32 BCANIM_MAGIC_V100 = ( 'A' << 24 ) | ( 'C' << 16 ) | ( 'B' << 8 ) | BCANIM_VERSION_V100; // 0x41434264 BE
static const byte BCANIM_VERSION = 101;
static const uint32 BCANIM_MAGIC = ( 'A' << 24 ) | ( 'C' << 16 ) | ( 'B' << 8 ) | BCANIM_VERSION; // 0x41434265 BE
#define CAMERA_ANIM_BINARYFILE_EXT	"bcanim"
static const idMat4 blenderToDoomTransform( idAngles( 0.0f, 0.0f, 90 ).ToMat3(), vec3_origin );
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
	int			animID = -1;
	idStr		animName;
	bool		isGLTF = false;

	key = spawnArgs.GetString( "anim" );
	if( !key )
	{
		gameLocal.Error( "Missing 'anim' key on '%s'", name.c_str() );
	}

	filename = spawnArgs.GetString( va( "anim %s", key ) );
	if( !filename.Length() )
	{
		gltfFileName = key;
		gltfManager::ExtractIdentifier( gltfFileName, animID, animName );
		if( animName.Length() )
		{
			isGLTF = true;
		}
		else
		{
			// RB: TrenchBroom interop use anim.<name> instead so we can build this up using the FGD files
			filename = spawnArgs.GetString( va( "anim.%s", key ) );
			if( !filename.Length() )
			{
				gameLocal.Error( "Missing 'anim.%s' key on '%s'", key, name.c_str() );
			}
			// RB end
		}
	}


	// check for generated file
	idStrStatic< MAX_OSPATH > generatedFileName = "generated/cameraanim/";
	generatedFileName.AppendPath( key );
	generatedFileName.SetFileExtension( CAMERA_ANIM_BINARYFILE_EXT );

	idStrStatic< MAX_OSPATH > sourceFileName;
	if( isGLTF )
	{
		sourceFileName = gltfFileName;
	}
	else
	{
		filename.SetFileExtension( MD5_CAMERA_EXT );
		sourceFileName = filename;
	}

	bcCacheFreshness_t fresh;
	bool evaluatedFresh = false;
	bool loadedFromCache = false;
	{
		resolvedFile_t cacheLoc;
		memset( &cacheLoc, 0, sizeof( cacheLoc ) );
		if( fileSystem->LocateFile( generatedFileName, cacheLoc, FSFLAG_SEARCH_DIRS ) && cacheLoc.layer >= 0 )
		{
			const bool cachedFromPack = ( cacheLoc.kind != 0 );
			const int cacheLayer = cacheLoc.layer;
			const char* cachedLooseOSPath = ( !cachedFromPack && cacheLoc.osPath[ 0 ] != '\0' ) ? cacheLoc.osPath : NULL;

			idFileLocal file( fileSystem->OpenFileReadMemory( generatedFileName ) );
			if( file != NULL )
			{
				evaluatedFresh = true;
				if( LoadBinaryCamAnim( file, generatedFileName.c_str(), sourceFileName.c_str(),
									   cachedFromPack, cacheLayer, cachedLooseOSPath, fresh ) )
				{
					loadedFromCache = true;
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
			gltfLoadAnim( gltfFileName, animName );
		}
		else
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

		const bool suppressWrite = fileSystem->InProductionMode() || fresh.suppressLooseWrite;
		if( !suppressWrite )
		{
			idAtomicFileStage stage;
			if( stage.BeginRelative( generatedFileName, "fs_basepath", false ) )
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
	int				realFrame;
	int				frame;
	int				frameTime;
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

	if( camera.Num() == 0 )
	{
		// we most likely are in the middle of a restore
		// FIXME: it would be better to fix it so this doesn't get called during a restore
		return;
	}

	SetTimeState ts( GetTimeGroup() );

	frameTime	= ( gameLocal.time - starttime ) * frameRate;
	frame		= frameTime / 1000;
	lerp		= ( frameTime % 1000 ) * 0.001f;

	// skip any frames where camera cuts occur
	realFrame = frame;
	cut = 0;
	for( i = 0; i < cameraCuts.Num(); i++ )
	{
		if( frame < cameraCuts[ i ] )
		{
			break;
		}
		frame++;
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
		int prevFrameTime	= ( gameLocal.previousTime - starttime ) * frameRate;
		int prevFrame		= prevFrameTime / 1000;
		int prevCut;

		prevCut = 0;
		for( i = 0; i < cameraCuts.Num(); i++ )
		{
			if( prevFrame < cameraCuts[ i ] )
			{
				break;
			}
			prevFrame++;
			prevCut++;
		}

		if( prevCut != cut )
		{
			gameLocal.Printf( "%d: '%s' cut %d\n", gameLocal.framenum, GetName(), cut );
		}
	}

	// clamp to the first frame.  also check if this is a one frame anim.  one frame anims would end immediately,
	// but since they're mainly used for static cams anyway, just stay on it infinitely.
	if( ( frame < 0 ) || ( camera.Num() < 2 ) )
	{
		view->viewaxis = camera[ 0 ].q.ToQuat().ToMat3();
		view->vieworg = camera[ 0 ].t + offset;
		view->fov_x = camera[ 0 ].fov;
	}
	else if( frame > camera.Num() - 2 )
	{
		if( cycle > 0 )
		{
			cycle--;
		}

		if( cycle != 0 )
		{
			// advance start time so that we loop
			starttime += ( ( camera.Num() - cameraCuts.Num() ) * 1000 ) / frameRate;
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
		camFrame = &camera[ frame ];
		view->viewaxis = camFrame[ 0 ].q.ToMat3();
		view->vieworg = camFrame[ 0 ].t + offset;
		view->fov_x = camFrame[ 0 ].fov;
	}
	else
	{
		camFrame = &camera[ frame ];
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
		gameLocal.Printf( "^5Frame: ^7%d/%d\n\n\n", realFrame + 1, camera.Num() - cameraCuts.Num() );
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

// HarrievG begin
void idCameraAnim::gltfLoadAnim( idStr gltfFileName, idStr animName )
{
	GLTF_Parser gltf;
	if( gltf.Load( gltfFileName ) )
	{
		gltfData* data = gltf.currentAsset;
		auto& accessors = data->AccessorList();
		auto& nodes = data->NodeList();

		gltfNode* cameraNode = data->GetNode( name );
		assert( cameraNode );

		gltfAnimation* anim = data->GetAnimation( animName, data->GetNodeIndex( cameraNode ) );

		if( anim == nullptr )
		{
			gameLocal.Error( "Missing 'anim.%s' on '%s'", animName.c_str(), gltfFileName.c_str() );
		}
		//check for
		cameraCuts.Clear();
		cameraCuts.SetGranularity( 1 );
		camera.Clear();
		camera.SetGranularity( 1 );
		frameRate = 24;
		for( auto channel : anim->channels )
		{
			auto* sampler = anim->samplers[channel->sampler];
			auto* input = accessors[sampler->input];
			auto* output = accessors[sampler->output];
			auto* target = nodes[channel->target.node];

			idList<float>& timeStamps = data->GetAccessorView( input );
			int frames = timeStamps.Num();
			if( !camera.Num() )
			{
				cameraFrame_t t;
				t.fov = data->CameraList()[target->camera]->perspective.yfov * 100.0f;
				t.q = mat3_identity.ToCQuat();
				t.t = vec3_origin;
				for( int i = 0; i < frames; i++ )
				{
					camera.Alloc() = t;
				}
			}
			//This has to be replaced for correct interpolation between frames
			// but, if exported with frame sampling set to 1, were all good :D
			for( int i = 0; i < frames; i++ )
			{
				cameraFrame_t& cameraFrame = camera[i];

				cameraFrame.fov = data->CameraList()[target->camera]->perspective.yfov * 100.0f;
				switch( channel->target.TRS )
				{
					default:
						break;
					case gltfAnimation_Channel_Target::none:
						break;
					case gltfAnimation_Channel_Target::rotation:
					{
						idList<idQuat*>& values = data->GetAccessorView<idQuat>( output );
						if( values.Num() > i )
						{
							idQuat q = ( *values[i] );
							q = idAngles( 90.0f, 0.0, -90.0f ).ToQuat()
								* q.Inverse()
								* blenderToDoomTransform.ToMat3().ToQuat();
							cameraFrame.q = q.ToCQuat();

							//This has to be replaced with correct interpolation between frames.
							if( ( ( i + 1 ) == frames ) && ( frames < camera.Num() ) )
							{
								while( i++ < camera.Num() - 1 )
								{
									camera[i].q = cameraFrame.q;
								}
							}
						}

					}
					break;
					case gltfAnimation_Channel_Target::translation:
					{
						idList<idVec3*>& values = data->GetAccessorView<idVec3>( output );
						if( values.Num() > i )
						{
							idVec3 val = *values[i];
							cameraFrame.t = blenderToDoomTransform * val;

							//This has to be replaced with correct interpolation between frames.
							if( ( ( i + 1 ) == frames ) && ( frames < camera.Num() ) )
							{
								while( i++ < camera.Num() - 1 )
								{
									camera[i].t = cameraFrame.t;
								}
							}
						}
					}
					break;
					case gltfAnimation_Channel_Target::scale:
					{
						idList<idVec3*>& values = data->GetAccessorView<idVec3>( output );
						if( values.Num() > i )
						{
							gameLocal.Printf( "^5Frame: ^7%i ignored scale on /%s \n\n\n", i, anim->name.c_str() );
						}
					}
					break;
				}
			}
		}

		//check for extra anim data
		if( anim->extras.json.Length() )
		{
			gltfItemArray animExtras;
			GLTFARRAYITEM( animExtras, CameraLensFrames, gltfExtra_CameraLensFrames );
			idLexer lexer( LEXFL_ALLOWPATHNAMES | LEXFL_ALLOWMULTICHARLITERALS | LEXFL_NOSTRINGESCAPECHARS );
			lexer.LoadMemory( anim->extras.json, anim->extras.json.Size(), "idCameraAnim_gltfExtra", 0 );
			animExtras.Parse( &lexer , true );

			if( CameraLensFrames->item )
			{
				auto* lensFrameValues = ( idList<double, TAG_IDLIB_LIST>* )CameraLensFrames->item;

				if( lensFrameValues )
				{
					assert( lensFrameValues->Num() == camera.Num() );
					for( int i = 0; i < lensFrameValues->Num(); i++ )
					{
						camera[i].fov = ( float )( *lensFrameValues )[i];
					}
				}

				//Dont forget to free! normally a gltfPropertyArray destructor frees the itemdata
				delete CameraLensFrames->item;
			}
		}
	}
	else
	{
		gameLocal.Error( "Missing 'anim' key on '%s'", name.c_str() );
	}
}

bool idCameraAnim::WriteBinaryCamAnim( idFile* file, ID_TIME_T sourceTimeStamp, uint64 sourceLength ) const
{
	if( file == NULL )
	{
		return false;
	}

	if( frameRate <= 0 || camera.Num() <= 0 || cameraCuts.Num() < 0 || cameraCuts.Num() > camera.Num() )
	{
		return false;
	}

	const int64 diskTimeStamp = ( int64 )sourceTimeStamp;
	const uint64 diskSourceLength = sourceLength;

	// .bcanim v101 wire layout (must match neo/tools/smfpack/SmfWriter.cpp):
	//   [0..3]   uint32 magic = 0x41434265 BE
	//   [4..11]  int64  sourceTimeStamp BE
	//   [12..19] uint64 sourceLength BE
	//   then: frameRate, numFrames, numCuts, cameraCuts[], camera[]
	bool ok =
		file->WriteBig( BCANIM_MAGIC ) == sizeof( BCANIM_MAGIC ) &&
		file->WriteBig( diskTimeStamp ) == sizeof( diskTimeStamp ) &&
		file->WriteBig( diskSourceLength ) == sizeof( diskSourceLength ) &&
		file->WriteInt( frameRate ) == ( int )sizeof( frameRate ) &&
		file->WriteInt( camera.Num() ) == ( int )sizeof( int ) &&
		file->WriteInt( cameraCuts.Num() ) == ( int )sizeof( int );

	for( int i = 0; ok && i < cameraCuts.Num(); i++ )
	{
		ok = ( file->WriteInt( cameraCuts[ i ] ) == ( int )sizeof( int ) );
	}

	for( int i = 0; ok && i < camera.Num(); i++ )
	{
		const cameraFrame_t& cam = camera[ i ];
		ok =
			file->WriteBig( cam.fov ) == sizeof( cam.fov ) &&
			file->WriteBigArray( cam.q.ToFloatPtr(), 3 ) == 3 * sizeof( float ) &&
			file->WriteVec3( cam.t ) == ( int )sizeof( cam.t );
	}

	return ok;
}

bool idCameraAnim::LoadBinaryCamAnim( idFile* file,
									  const char* generatedRelPath,
									  const char* sourceRelPath,
									  bool cachedFromPack,
									  int cacheLayer,
									  const char* cachedLooseOSPath,
									  bcCacheFreshness_t& outFresh )
{
	outFresh = bcCacheFreshness_t{};
	if( file == NULL )
	{
		return false;
	}

	auto fail = [ this ]() -> bool
	{
		cameraCuts.Clear();
		camera.Clear();
		frameRate = 0;
		return false;
	};

	static constexpr int BCANIM_MAX_FRAMERATE = 10000;
	static constexpr int BCANIM_MAX_FRAMES = 1000000;
	static constexpr int64 BCANIM_FRAME_DISK_BYTES = ( int64 )( sizeof( float ) + 3 * sizeof( float ) + sizeof( idVec3 ) );

	uint32 magic = 0;
	if( CacheFile_BytesLeft( file ) < ( int64 )sizeof( magic ) ||
		file->ReadBig( magic ) != sizeof( magic ) )
	{
		BC_EvaluateCacheFreshness( generatedRelPath, sourceRelPath, NULL, cachedFromPack, cacheLayer, cachedLooseOSPath, outFresh );
		return false;
	}

	if( magic == BCANIM_MAGIC )
	{
		int64 diskTimeStamp = 0;
		uint64 diskSourceLength = 0;
		if( CacheFile_BytesLeft( file ) < ( int64 )( sizeof( diskTimeStamp ) + sizeof( diskSourceLength ) + 3 * sizeof( int ) ) ||
			file->ReadBig( diskTimeStamp ) != sizeof( diskTimeStamp ) ||
			file->ReadBig( diskSourceLength ) != sizeof( diskSourceLength ) )
		{
			BC_EvaluateCacheFreshness( generatedRelPath, sourceRelPath, NULL, cachedFromPack, cacheLayer, cachedLooseOSPath, outFresh );
			return false;
		}

		ubcHeader_t synthHdr;
		memset( &synthHdr, 0, sizeof( synthHdr ) );
		synthHdr.containerFlags = UBC_FLAG_FROM_SOURCE_CACHE;
		synthHdr.sourceTimestamp = ( int64_t )diskTimeStamp;
		synthHdr.sourceLength = ( uint64_t )diskSourceLength;
		BC_EvaluateCacheFreshness( generatedRelPath, sourceRelPath, &synthHdr,
								   cachedFromPack, cacheLayer, cachedLooseOSPath, outFresh );
		if( !outFresh.useCached )
		{
			return false;
		}

		int inFrameRate = 0;
		int numFrames = 0;
		int numCuts = 0;
		if( file->ReadInt( inFrameRate ) != ( int )sizeof( inFrameRate ) ||
			file->ReadInt( numFrames ) != ( int )sizeof( numFrames ) ||
			file->ReadInt( numCuts ) != ( int )sizeof( numCuts ) )
		{
			return fail();
		}

		if( inFrameRate <= 0 || inFrameRate > BCANIM_MAX_FRAMERATE ||
			numFrames <= 0 || numFrames > BCANIM_MAX_FRAMES ||
			numCuts < 0 || numCuts > numFrames )
		{
			return fail();
		}

		const int64 neededBytes = ( int64 )numCuts * ( int64 )sizeof( int ) + ( int64 )numFrames * BCANIM_FRAME_DISK_BYTES;
		if( CacheFile_BytesLeft( file ) < neededBytes )
		{
			return fail();
		}

		cameraCuts.Clear();
		cameraCuts.SetGranularity( 1 );
		camera.Clear();
		camera.SetGranularity( 1 );
		frameRate = inFrameRate;

		cameraCuts.SetNum( numCuts );
		for( int i = 0; i < numCuts; i++ )
		{
			int cut = 0;
			if( file->ReadInt( cut ) != ( int )sizeof( cut ) || cut < 1 || cut >= numFrames )
			{
				return fail();
			}
			cameraCuts[ i ] = cut;
		}

		camera.SetNum( numFrames );
		for( int i = 0; i < numFrames; i++ )
		{
			cameraFrame_t& cam = camera[ i ];
			if( file->ReadBig( cam.fov ) != sizeof( cam.fov ) ||
				file->ReadBigArray( cam.q.ToFloatPtr(), 3 ) != 3 * sizeof( float ) ||
				file->ReadVec3( cam.t ) != ( int )sizeof( cam.t ) )
			{
				return fail();
			}
		}

		return true;
	}

	if( magic == BCANIM_MAGIC_V100 )
	{
		// Read-only fallback for the 227 legacy v100 (0x41434264) .bcanim caches shipped in _rbdoom_core.pk4.
		// Accepted ONLY when sourceless, InProductionMode(), or packed under fs_resourceLoadPriority 1 (sourceLayer <= cacheLayer).
		BC_EvaluateCacheFreshness( generatedRelPath, sourceRelPath, NULL,
								   cachedFromPack, cacheLayer, cachedLooseOSPath, outFresh );
		if( !outFresh.useLegacyOrPackedFallback )
		{
			return false;
		}

		// Legacy v100 wire layout: [frameRate, numCuts, cuts[numCuts], numFrames, camera[numFrames]]
		int inFrameRate = 0;
		int numCuts = 0;
		if( CacheFile_BytesLeft( file ) < ( int64 )( 2 * sizeof( int ) ) ||
			file->ReadInt( inFrameRate ) != ( int )sizeof( inFrameRate ) ||
			file->ReadInt( numCuts ) != ( int )sizeof( numCuts ) )
		{
			return fail();
		}

		if( inFrameRate <= 0 || inFrameRate > BCANIM_MAX_FRAMERATE ||
			numCuts < 0 || numCuts > BCANIM_MAX_FRAMES )
		{
			return fail();
		}

		const int64 cutsAndCountBytes = ( int64 )numCuts * ( int64 )sizeof( int ) + ( int64 )sizeof( int );
		if( CacheFile_BytesLeft( file ) < cutsAndCountBytes )
		{
			return fail();
		}

		cameraCuts.Clear();
		cameraCuts.SetGranularity( 1 );
		camera.Clear();
		camera.SetGranularity( 1 );

		cameraCuts.SetNum( numCuts );
		for( int i = 0; i < numCuts; i++ )
		{
			int cut = 0;
			if( file->ReadInt( cut ) != ( int )sizeof( cut ) || cut < 1 )
			{
				return fail();
			}
			cameraCuts[ i ] = cut;
		}

		int numFrames = 0;
		if( file->ReadInt( numFrames ) != ( int )sizeof( numFrames ) ||
			numFrames <= 0 || numFrames > BCANIM_MAX_FRAMES ||
			numCuts > numFrames )
		{
			return fail();
		}

		for( int i = 0; i < numCuts; i++ )
		{
			if( cameraCuts[ i ] < 1 || cameraCuts[ i ] >= numFrames )
			{
				return fail();
			}
		}

		const int64 framesBytes = ( int64 )numFrames * BCANIM_FRAME_DISK_BYTES;
		if( CacheFile_BytesLeft( file ) < framesBytes )
		{
			return fail();
		}

		frameRate = inFrameRate;
		camera.SetNum( numFrames );
		for( int i = 0; i < numFrames; i++ )
		{
			cameraFrame_t& cam = camera[ i ];
			if( file->ReadBig( cam.fov ) != sizeof( cam.fov ) ||
				file->ReadBigArray( cam.q.ToFloatPtr(), 3 ) != 3 * sizeof( float ) ||
				file->ReadVec3( cam.t ) != ( int )sizeof( cam.t ) )
			{
				return fail();
			}
		}

		return true;
	}

	BC_EvaluateCacheFreshness( generatedRelPath, sourceRelPath, NULL, cachedFromPack, cacheLayer, cachedLooseOSPath, outFresh );
	return false;
}
// HarrievG end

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
