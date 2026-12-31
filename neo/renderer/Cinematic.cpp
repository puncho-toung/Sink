/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2014 Robert Beckebans
Copyright (C) 2014 Carl Kenner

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

#include "Cinematic_local.h"

// SRS - Add cvar to control whether cinematic audio is played: default is ON
idCVar s_playCinematicAudio( "s_playCinematicAudio", "1", CVAR_BOOL | CVAR_NEW, "Play audio if available in cinematic video files" );

// Carl: ROQ files from original Doom 3
const int DEFAULT_CIN_WIDTH		= 512;
const int DEFAULT_CIN_HEIGHT	= 512;
const int ROQ_FILE				= 0x1084;

cinRoqGlobals_t cinRoq = {};

//===========================================

/*
==============
idCinematic::InitCinematic
==============
*/
// RB: 64 bit fixes, changed long to int
void idCinematic::InitCinematic()
{
	// Carl: Doom 3 ROQ:
	float t_ub, t_vr, t_ug, t_vg;
	int i;

	// generate YUV tables
	t_ub = ( 1.77200f / 2.0f ) * ( float )( 1 << 6 ) + 0.5f;
	t_vr = ( 1.40200f / 2.0f ) * ( float )( 1 << 6 ) + 0.5f;
	t_ug = ( 0.34414f / 2.0f ) * ( float )( 1 << 6 ) + 0.5f;
	t_vg = ( 0.71414f / 2.0f ) * ( float )( 1 << 6 ) + 0.5f;
	for( i = 0; i < 256; i++ )
	{
		float x = ( float )( 2 * i - 255 );

		cinRoq.ubTab[i] = ( int )( ( t_ub * x ) + ( 1 << 5 ) );
		cinRoq.vrTab[i] = ( int )( ( t_vr * x ) + ( 1 << 5 ) );
		cinRoq.ugTab[i] = ( int )( ( -t_ug * x ) );
		cinRoq.vgTab[i] = ( int )( ( -t_vg * x ) + ( 1 << 5 ) );
		cinRoq.yyTab[i] = ( int )( ( i << 6 ) | ( i >> 2 ) );
	}

	cinRoq.file = ( byte* )Mem_Alloc( 65536, TAG_CINEMATIC );
	cinRoq.vq2 = ( word* )Mem_Alloc( 256 * 16 * 4 * sizeof( word ), TAG_CINEMATIC );
	cinRoq.vq4 = ( word* )Mem_Alloc( 256 * 64 * 4 * sizeof( word ), TAG_CINEMATIC );
	cinRoq.vq8 = ( word* )Mem_Alloc( 256 * 256 * 4 * sizeof( word ), TAG_CINEMATIC );

#if !defined( ID_RETAIL ) && defined( USE_BINKDEC )
	extern void R_BinkSelfTest_f( const idCmdArgs& args );
	cmdSystem->AddCommand( "binkSelfTest", R_BinkSelfTest_f, CMD_FL_RENDERER, "verifies libbinkdec hardening, streaming VFS read-ahead, and non-16-aligned decode" );
#endif
}

/*
==============
idCinematic::ShutdownCinematic
==============
*/
void idCinematic::ShutdownCinematic()
{
	// Carl: Original Doom 3 RoQ files:
	Mem_Free( cinRoq.file );
	cinRoq.file = NULL;
	Mem_Free( cinRoq.vq2 );
	cinRoq.vq2 = NULL;
	Mem_Free( cinRoq.vq4 );
	cinRoq.vq4 = NULL;
	Mem_Free( cinRoq.vq8 );
	cinRoq.vq8 = NULL;
}

/*
==============
idCinematic::Alloc
==============
*/
idCinematic* idCinematic::Alloc()
{
	return new idCinematicLocal; //Carl: Use the proper class like in Doom 3, not just the unimplemented abstract one.
}

/*
==============
idCinematic::~idCinematic
==============
*/
idCinematic::~idCinematic()
{
	Close();
}

/*
==============
idCinematic::InitFromFile
==============
*/
bool idCinematic::InitFromFile( const char* qpath, bool looping, nvrhi::ICommandList* commandList )
{
	return false; //Carl: this is just the abstract virtual method
}

/*
==============
idCinematic::AnimationLength
==============
*/
int idCinematic::AnimationLength()
{
	return 0;
}

/*
==============
idCinematic::GetStartTime
==============
*/
int idCinematic::GetStartTime()
{
	return -1;  // SRS - this is just the abstract virtual method
}

/*
==============
idCinematic::ResetTime
==============
*/
void idCinematic::ResetTime( int milliseconds )
{
}

/*
==============
idCinematic::ImageForTime
==============
*/
cinData_t idCinematic::ImageForTime( int milliseconds, nvrhi::ICommandList* commandList )
{
	cinData_t c;
	memset( &c, 0, sizeof( c ) );
	declManager->FindMaterial( "doom64.tga" );
	c.image = globalImages->GetImage( "doom64.tga" );
	return c;
}

/*
==============
idCinematic::ExportToTGA
==============
*/
void idCinematic::ExportToTGA( bool skipExisting )
{
}

/*
==============
idCinematic::GetFrameRate
==============
*/
float idCinematic::GetFrameRate() const
{
	return 30.0f;
}

/*
==============
idCinematic::Close
==============
*/
void idCinematic::Close()
{
}

// RB begin
/*
==============
idCinematic::IsPlaying
==============
*/
bool idCinematic::IsPlaying() const
{
	return false;
}
// RB end

// SRS begin
/*
==============
CinematicAudio::~CinematicAudio
==============
*/
CinematicAudio::~CinematicAudio()
{
}
// SRS end

//===========================================

/*
==============
idCinematicLocal::idCinematicLocal
==============
*/
idCinematicLocal::idCinematicLocal()
{
	qStatus[0] = ( byte** )Mem_Alloc( 32768 * sizeof( byte* ), TAG_CINEMATIC );
	qStatus[1] = ( byte** )Mem_Alloc( 32768 * sizeof( byte* ), TAG_CINEMATIC );

	isRoQ = false;      // SRS - Initialize isRoQ for all cases, not just FFMPEG
#if defined(USE_FFMPEG)
	// Carl: ffmpeg stuff, for bink and normal video files:
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(55,28,1)
	frame = av_frame_alloc();
	frame2 = av_frame_alloc();
	frame3 = av_frame_alloc();
#else
	frame = avcodec_alloc_frame();
	frame2 = avcodec_alloc_frame();
	frame3 = avcodec_alloc_frame();
#endif // LIBAVCODEC_VERSION_INT
	dec_ctx = NULL;
	dec_ctx2 = NULL;
	fmt_ctx = NULL;
	avio_ctx = NULL;
	ffmpegFile = NULL;
	video_stream_index = -1;
	audio_stream_index = -1;
	hasplanar = false;
	swr_ctx = NULL;
	img_convert_ctx = NULL;
	hasFrame = false;
	framePos = -1;
	skipLag = false;
	ffmpegSyncLost = false;
#endif

#ifdef USE_BINKDEC
	binkHandle.isValid = false;
	binkHandle.instanceIndex = -1; // whatever this is, it now has a deterministic value
	hasFrame = false;
	framePos = -1;
	numFrames = 0;
	audioTracks = 0;
	trackIndex = -1;
	binkInfo = {};

	imgY = globalImages->AllocStandaloneImage( "_cinematicY" );
	imgCr = globalImages->AllocStandaloneImage( "_cinematicCr" );
	imgCb = globalImages->AllocStandaloneImage( "_cinematicCb" );
	{
		idImageOpts opts;
		opts.format = FMT_LUM8;
		opts.colorFormat = CFM_DEFAULT;
		opts.width = 32;
		opts.height = 32;
		opts.numLevels = 1;
		if( imgY != NULL )
		{
			imgY->AllocImage( opts, TF_LINEAR, TR_REPEAT );
		}
		if( imgCr != NULL )
		{
			imgCr->AllocImage( opts, TF_LINEAR, TR_REPEAT );
		}
		if( imgCb != NULL )
		{
			imgCb->AllocImage( opts, TF_LINEAR, TR_REPEAT );
		}
	}

#endif

	// Carl: Original Doom 3 RoQ files:
	lastCatchupFrameCount = -1;
	image = NULL;
	status = FMV_EOF;
	buf = NULL;
	iFile = NULL;
	img = globalImages->AllocStandaloneImage( "_cinematic" );
	if( img != NULL )
	{
		idImageOpts opts;
		opts.format = FMT_RGBA8;
		opts.colorFormat = CFM_DEFAULT;
		opts.width = 32;
		opts.height = 32;
		opts.numLevels = 1;
		img->AllocImage( opts, TF_LINEAR, TR_REPEAT );
	}
}

/*
==============
idCinematicLocal::~idCinematicLocal
==============
*/
idCinematicLocal::~idCinematicLocal()
{
	Close();

	// Carl: Original Doom 3 RoQ files:
	Mem_Free( qStatus[0] );
	qStatus[0] = NULL;
	Mem_Free( qStatus[1] );
	qStatus[1] = NULL;

#if defined(USE_FFMPEG)
	// Carl: ffmpeg for bink and other video files:

	// RB: TODO double check this. It seems we have different versions of ffmpeg on Kubuntu 13.10 and the win32 development files
//#if defined(_WIN32) || defined(_WIN64)
	// SRS - Should use the same version criteria as when the frames are allocated in idCinematicLocal() above
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(55,28,1)
	av_frame_free( &frame );
	av_frame_free( &frame2 );
	av_frame_free( &frame3 );
#else
	av_freep( &frame );
	av_freep( &frame2 );
	av_freep( &frame3 );
#endif
#endif

#ifdef USE_BINKDEC
	delete imgY;
	imgY = NULL;
	delete imgCr;
	imgCr = NULL;
	delete imgCb;
	imgCb = NULL;
#endif

	delete img;
	img = NULL;

	// GK/SRS - Properly close and delete XAudio2 or OpenAL voice if instantiated
	if( cinematicAudio )
	{
		cinematicAudio->ShutdownAudio();
		delete cinematicAudio;
		cinematicAudio = NULL;
	}
}

#if defined(USE_FFMPEG)
/*
==============
GetSampleFormat
==============
*/
const char* GetSampleFormat( AVSampleFormat sample_fmt )
{
	switch( sample_fmt )
	{
		case AV_SAMPLE_FMT_U8:
		case AV_SAMPLE_FMT_U8P:
		{
			return "8-bit";
		}
		case AV_SAMPLE_FMT_S16:
		case AV_SAMPLE_FMT_S16P:
		{
			return "16-bit";
		}
		case AV_SAMPLE_FMT_S32:
		case AV_SAMPLE_FMT_S32P:
		{
			return "32-bit";
		}
		case AV_SAMPLE_FMT_FLT:
		case AV_SAMPLE_FMT_FLTP:
		{
			return "Float";
		}
		case AV_SAMPLE_FMT_DBL:
		case AV_SAMPLE_FMT_DBLP:
		{
			return "Double";
		}
		default:
		{
			return "Unknown";
		}
	}
}

static const int FFMPEG_AVIO_BUFFER_SIZE = 32768;

static int FFmpegVfsReadPacket( void* opaque, uint8_t* buf, int buf_size )
{
	idFile* f = static_cast<idFile*>( opaque );
	if( f == NULL || buf == NULL || buf_size <= 0 )
	{
		return AVERROR_EOF;
	}
	const int got = f->Read( buf, buf_size );
	return ( got > 0 ) ? got : AVERROR_EOF;
}

static int64_t FFmpegVfsSeek( void* opaque, int64_t offset, int whence )
{
	idFile* f = static_cast<idFile*>( opaque );
	if( f == NULL )
	{
		return -1;
	}
	const int baseWhence = whence & ~AVSEEK_FORCE;
	if( baseWhence == AVSEEK_SIZE )
	{
		return f->Length64();
	}
	int res = -1;
	if( baseWhence == SEEK_SET )
	{
		res = f->Seek64( offset, FS_SEEK_SET );
	}
	else if( baseWhence == SEEK_CUR )
	{
		res = f->Seek64( offset, FS_SEEK_CUR );
	}
	else if( baseWhence == SEEK_END )
	{
		const int64 len = f->Length64();
		if( len < 0 || offset > 0 || offset < -len )
		{
			return -1;
		}
		res = f->Seek64( len + offset, FS_SEEK_SET );
	}
	else
	{
		return -1;
	}
	return ( res == 0 ) ? f->Tell64() : -1;
}

/*
==============
idCinematicLocal::CleanupFFMPEG
==============
*/
void idCinematicLocal::CleanupFFMPEG()
{
	if( cinematicAudio != NULL )
	{
		cinematicAudio->ShutdownAudio();
		delete cinematicAudio;
		cinematicAudio = NULL;
	}
	if( image != NULL )
	{
		Mem_Free( ( void* )image );
		image = NULL;
		buf = NULL;
	}
	if( img_convert_ctx )
	{
		sws_freeContext( img_convert_ctx );
		img_convert_ctx = NULL;
	}
	if( dec_ctx2 )
	{
		avcodec_free_context( &dec_ctx2 );
	}
	if( swr_ctx )
	{
		swr_free( &swr_ctx );
	}
	while( !lagBuffer.empty() )
	{
		av_freep( &lagBuffer.front() );
		lagBuffer.pop();
		lagBufSize.pop();
	}
	if( dec_ctx )
	{
		avcodec_free_context( &dec_ctx );
	}
	if( fmt_ctx )
	{
		avformat_close_input( &fmt_ctx );
	}
	if( avio_ctx )
	{
		av_freep( &avio_ctx->buffer );
		avio_context_free( &avio_ctx );
	}
	if( ffmpegFile )
	{
		fileSystem->CloseFile( ffmpegFile );
		ffmpegFile = NULL;
	}
	video_stream_index = -1;
	audio_stream_index = -1;
	ffmpegSyncLost = false;
	lastCatchupFrameCount = -1;
}

/*
==============
idCinematicLocal::InitFromFFMPEGFile
==============
*/
bool idCinematicLocal::InitFromFFMPEGFile( const char* qpath, bool amilooping, nvrhi::ICommandList* commandList )
{
	int ret;
	int ret2;
	int64 file_size = 0;
	char error[64];
	CleanupFFMPEG();
	looping = amilooping;
	startTime = 0;
	isRoQ = false;
	CIN_HEIGHT = DEFAULT_CIN_HEIGHT;
	CIN_WIDTH  =  DEFAULT_CIN_WIDTH;

	idFile* testFile = fileSystem->OpenFileRead( qpath );
	// RB: case sensitivity HACK for Linux
	if( testFile == NULL && idStr::Cmpn( qpath, "sound/vo", 8 ) == 0 )
	{
		idStr newPath( qpath );
		newPath.Replace( "sound/vo", "sound/VO" );
		testFile = fileSystem->OpenFileRead( newPath );
	}
	// SRS: case sensitivity HACK for Linux .RoQ extension
	if( testFile == NULL )
	{
		idStr roqPath( qpath );
		idStr ext;
		roqPath.ExtractFileExtension( ext );
		if( idStr::Cmp( ext.c_str(), "roq" ) == 0 )
		{
			roqPath.Replace( ".roq", ".RoQ" );
			testFile = fileSystem->OpenFileRead( roqPath );
		}
	}
	if( testFile == NULL )
	{
		common->Warning( "idCinematic: Cannot open FFMPEG video file: '%s', %d\n", qpath, looping );
		return false;
	}

	ffmpegFile = testFile;
	file_size = ffmpegFile->Length64();

	uint8_t* avioBuffer = static_cast<uint8_t*>( av_malloc( FFMPEG_AVIO_BUFFER_SIZE ) );
	if( avioBuffer == NULL )
	{
		common->Warning( "idCinematic: Out of memory allocating AVIO buffer for '%s'\n", qpath );
		CleanupFFMPEG();
		return false;
	}
	avio_ctx = avio_alloc_context( avioBuffer, FFMPEG_AVIO_BUFFER_SIZE, 0, ffmpegFile, &FFmpegVfsReadPacket, NULL, &FFmpegVfsSeek );
	if( avio_ctx == NULL )
	{
		av_free( avioBuffer );
		common->Warning( "idCinematic: Cannot allocate AVIOContext for '%s'\n", qpath );
		CleanupFFMPEG();
		return false;
	}

	fmt_ctx = avformat_alloc_context();
	if( fmt_ctx == NULL )
	{
		common->Warning( "idCinematic: Cannot allocate AVFormatContext for '%s'\n", qpath );
		CleanupFFMPEG();
		return false;
	}
	fmt_ctx->pb = avio_ctx;
	fmt_ctx->flags |= AVFMT_FLAG_CUSTOM_IO;

	if( ( ret = avformat_open_input( &fmt_ctx, qpath, NULL, NULL ) ) < 0 )
	{
		common->Warning( "idCinematic: Cannot open FFMPEG video file: '%s', %d\n", qpath, looping );
		CleanupFFMPEG();
		return false;
	}
	if( ( ret = avformat_find_stream_info( fmt_ctx, NULL ) ) < 0 )
	{
		common->Warning( "idCinematic: Cannot find stream info: '%s', %d\n", qpath, looping );
		CleanupFFMPEG();
		return false;
	}
	/* select the video stream */
	ret = av_find_best_stream( fmt_ctx, AVMEDIA_TYPE_VIDEO, -1, -1, &dec, 0 );
	if( ret < 0 )
	{
		common->Warning( "idCinematic: Cannot find a video stream in: '%s', %d\n", qpath, looping );
		CleanupFFMPEG();
		return false;
	}
	video_stream_index = ret;
	dec_ctx = avcodec_alloc_context3( dec );
	if( ( ret = avcodec_parameters_to_context( dec_ctx, fmt_ctx->streams[video_stream_index]->codecpar ) ) < 0 )
	{
		av_strerror( ret, error, sizeof( error ) );
		common->Warning( "idCinematic: Failed to create video codec context from codec parameters with error: %s\n", error );
	}
	//dec_ctx->time_base = fmt_ctx->streams[video_stream_index]->time_base;			// SRS - decoder timebase is set by avcodec_open2()
	dec_ctx->framerate = fmt_ctx->streams[video_stream_index]->avg_frame_rate;
	dec_ctx->pkt_timebase = fmt_ctx->streams[video_stream_index]->time_base;		// SRS - packet timebase for frame->pts timestamps
	/* init the video decoder */
	if( ( ret = avcodec_open2( dec_ctx, dec, NULL ) ) < 0 )
	{
		av_strerror( ret, error, sizeof( error ) );
		common->Warning( "idCinematic: Cannot open video decoder for: '%s', %d, with error: %s\n", qpath, looping, error );
		CleanupFFMPEG();
		return false;
	}
	//GK:Begin
	//After the video decoder is open then try to open audio decoder
	ret2 = av_find_best_stream( fmt_ctx, AVMEDIA_TYPE_AUDIO, -1, -1, &dec2, 0 );
	if( ret2 >= 0 && s_playCinematicAudio.GetBool() )  //Make audio optional (only intro video has audio no other)
	{
		audio_stream_index = ret2;
		dec_ctx2 = avcodec_alloc_context3( dec2 );
		if( ( ret2 = avcodec_parameters_to_context( dec_ctx2, fmt_ctx->streams[audio_stream_index]->codecpar ) ) < 0 )
		{
			av_strerror( ret2, error, sizeof( error ) );
			common->Warning( "idCinematic: Failed to create audio codec context from codec parameters with error: %s\n", error );
		}
		//dec_ctx2->time_base = fmt_ctx->streams[audio_stream_index]->time_base;	// SRS - decoder timebase is set by avcodec_open2()
		dec_ctx2->framerate = fmt_ctx->streams[audio_stream_index]->avg_frame_rate;
		dec_ctx2->pkt_timebase = fmt_ctx->streams[audio_stream_index]->time_base;	// SRS - packet timebase for frame3->pts timestamps
		if( ( ret2 = avcodec_open2( dec_ctx2, dec2, NULL ) ) < 0 )
		{
			common->Warning( "idCinematic: Cannot open audio decoder for: '%s', %d\n", qpath, looping );
			//return false;
		}
		if( dec_ctx2->sample_fmt >= AV_SAMPLE_FMT_U8P )											// SRS - Planar formats start at AV_SAMPLE_FMT_U8P
		{
			dst_smp = static_cast<AVSampleFormat>( dec_ctx2->sample_fmt - AV_SAMPLE_FMT_U8P );	// SRS - Setup context to convert from planar to packed
#if	LIBSWRESAMPLE_VERSION_INT >= AV_VERSION_INT(4,7,100)
			if( ( ret2 = swr_alloc_set_opts2( &swr_ctx, &dec_ctx2->ch_layout, dst_smp, dec_ctx2->sample_rate, &dec_ctx2->ch_layout, dec_ctx2->sample_fmt, dec_ctx2->sample_rate, 0, NULL ) ) < 0 )
			{
				av_strerror( ret2, error, sizeof( error ) );
				common->Warning( "idCinematic: Failed to create audio resample context with error: %s\n", error );
			}
#else
			swr_ctx = swr_alloc_set_opts( NULL, dec_ctx2->channel_layout, dst_smp, dec_ctx2->sample_rate, dec_ctx2->channel_layout, dec_ctx2->sample_fmt, dec_ctx2->sample_rate, 0, NULL );
#endif
			ret2 = swr_init( swr_ctx );
			hasplanar = true;
		}
		else
		{
			dst_smp = dec_ctx2->sample_fmt;														// SRS - Must always define the destination format
			hasplanar = false;
		}
		common->Printf( "Cinematic audio stream found: Sample Rate=%d Hz, Channels=%d, Format=%s, Planar=%d\n", dec_ctx2->sample_rate,
#if	LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(59,37,100)
						dec_ctx2->ch_layout.nb_channels,
#else
						dec_ctx2->channels,
#endif
						GetSampleFormat( dec_ctx2->sample_fmt ), hasplanar );

#if defined( USE_SOUND_MIXER )
		cinematicAudio = new( TAG_AUDIO ) CinematicAudio_Mixer;
#elif defined(_MSC_VER) && !defined(USE_OPENAL)
		cinematicAudio = new( TAG_AUDIO ) CinematicAudio_XAudio2;
#else
		cinematicAudio = new( TAG_AUDIO ) CinematicAudio_OpenAL;
#endif
		cinematicAudio->InitAudio( dec_ctx2 );
	}
	//GK:End
	CIN_WIDTH = dec_ctx->width;
	CIN_HEIGHT = dec_ctx->height;
	/** Calculate Duration in seconds
	  * This is the fundamental unit of time (in seconds) in terms
	  * of which frame timestamps are represented. For fixed-fps content,
	  * timebase should be 1/framerate and timestamp increments should be
	  * identically 1.
	  * - encoding: MUST be set by user.
	  * - decoding: Set by libavcodec.
	  */
	// SRS - Must use consistent duration and timebase parameters in the durationSec calculation (don't mix fmt_ctx duration with dec_ctx timebase)
	float durationSec = static_cast<double>( fmt_ctx->streams[video_stream_index]->duration ) * av_q2d( fmt_ctx->streams[video_stream_index]->time_base );
	//GK: No duration is given. Check if we get at least bitrate to calculate the length, otherwise set it to a fixed 100 seconds (should it be lower ?)
	if( durationSec < 0 )
	{
		// SRS - First check the file context bit rate and estimate duration using file size and overall bit rate
		if( fmt_ctx->bit_rate > 0 )
		{
			durationSec = file_size * 8.0 / fmt_ctx->bit_rate;
		}
		// SRS - Likely an RoQ file, so use the video bit rate tolerance plus audio bit rate to estimate duration, then add 10% to correct for variable bit rate
		else if( dec_ctx->bit_rate_tolerance > 0 )
		{
			durationSec = file_size * 8.0 / ( dec_ctx->bit_rate_tolerance + ( dec_ctx2 ? dec_ctx2->bit_rate : 0 ) ) * 1.1;
		}
		// SRS - Otherwise just set a large max duration
		else
		{
			durationSec = 100.0;
		}
	}
	animationLength = durationSec * 1000;
	frameRate = av_q2d( fmt_ctx->streams[video_stream_index]->avg_frame_rate );
	common->Printf( "Loaded FFMPEG file: '%s', looping=%d, %dx%d, %3.2f FPS, %4.1f sec\n", qpath, looping, CIN_WIDTH, CIN_HEIGHT, frameRate, durationSec );

	// SRS - Get image buffer size (dimensions mod 32 for bik & webm codecs, subsumes mod 16 for mp4 codec), then allocate image and fill with correct parameters
	int bufWidth = ( CIN_WIDTH + 31 ) & ~31;
	int bufHeight = ( CIN_HEIGHT + 31 ) & ~31;
	int img_bytes = av_image_get_buffer_size( AV_PIX_FMT_BGR32, bufWidth, bufHeight, 1 );
	image = ( byte* )Mem_Alloc( img_bytes, TAG_CINEMATIC );
	av_image_fill_arrays( frame2->data, frame2->linesize, image, AV_PIX_FMT_BGR32, CIN_WIDTH, CIN_HEIGHT, 1 ); //GK: Straight out of the FFMPEG source code
	img_convert_ctx = sws_getContext( dec_ctx->width, dec_ctx->height, dec_ctx->pix_fmt, CIN_WIDTH, CIN_HEIGHT, AV_PIX_FMT_BGR32, SWS_BICUBIC, NULL, NULL, NULL );

	status = FMV_PLAY;
	hasFrame = false;
	framePos = -1;
	ImageForTime( 0, commandList );
	status = ( looping ) ? FMV_PLAY : FMV_IDLE;

	return true;
}
#endif

/*
==============
idCinematicLocal::FFMPEGReset
==============
*/
#if defined(USE_FFMPEG)
void idCinematicLocal::FFMPEGReset()
{
	// RB: don't reset startTime here because that breaks video replays in the PDAs
	//startTime = 0;

	framePos = -1;
	ffmpegSyncLost = false;
	lastCatchupFrameCount = -1;

	// SRS - If we have cinematic audio, reset audio to release any stale buffers and avoid AV drift if looping
	if( cinematicAudio )
	{
		cinematicAudio->ResetAudio();

		while( !lagBuffer.empty() )
		{
			av_freep( &lagBuffer.front() );
			lagBuffer.pop();
			lagBufSize.pop();
		}
	}

	// SRS - For non-RoQ (i.e. bik, mp4, webm, etc) files, use standard frame seek to rewind the stream
	if( dec_ctx->codec_id != AV_CODEC_ID_ROQ && av_seek_frame( fmt_ctx, video_stream_index, 0, 0 ) >= 0 )
	{
		status = FMV_LOOPED;
	}
	// SRS - Special handling for RoQ files: only byte seek works and ffmpeg RoQ decoder needs reset
	else if( dec_ctx->codec_id == AV_CODEC_ID_ROQ && av_seek_frame( fmt_ctx, video_stream_index, 0, AVSEEK_FLAG_BYTE ) >= 0 )
	{
#if LIBAVCODEC_VERSION_MAJOR <= 61
		// Close and reopen the ffmpeg RoQ codec without clearing the context - this seems to reset the decoder properly
		// Note avcodec_close( dec_ctx ) is deprecated and removed as of ffmpeg version 8 or LIBAVCODEC_VERSION_MAJOR 62
		avcodec_close( dec_ctx );
		avcodec_open2( dec_ctx, dec, NULL );
#endif

		status = FMV_LOOPED;
	}
	// SRS - Can't rewind the stream so we really are at EOF
	else
	{
		status = FMV_EOF;
	}
}
#endif

/*
==============
idCinematicLocal::InitFromBinkDecFile
==============
*/
#ifdef USE_BINKDEC
static int32_t BinkVfsRead( void* user, uint8_t* dst, uint32_t bytes )
{
	idFile* f = static_cast<idFile*>( user );
	if( f == NULL || dst == NULL || bytes == 0u )
	{
		return 0;
	}
	const int want = ( bytes > static_cast<uint32_t>( INT_MAX ) ) ? INT_MAX : static_cast<int>( bytes );
	const int r = f->Read( dst, want );
	return ( r > 0 ) ? r : 0;
}

static int64_t BinkVfsSeek( void* user, int64_t offset, int origin )
{
	idFile* f = static_cast<idFile*>( user );
	if( f == NULL )
	{
		return -1;
	}
	int res = -1;
	if( origin == 1 ) // BinkCommon::FileStream::kSeekStart
	{
		res = f->Seek64( offset, FS_SEEK_SET );
	}
	else if( origin == 0 ) // BinkCommon::FileStream::kSeekCurrent
	{
		res = f->Seek64( offset, FS_SEEK_CUR );
	}
	else if( origin == 2 ) // BinkCommon::FileStream::kSeekEnd
	{
		const int64 len = f->Length64();
		if( len < 0 || offset > 0 || offset < -len )
		{
			return -1;
		}
		res = f->Seek64( len + offset, FS_SEEK_SET );
	}
	else
	{
		return -1;
	}
	return ( res == 0 ) ? f->Tell64() : -1;
}

static int64_t BinkVfsTell( void* user )
{
	idFile* f = static_cast<idFile*>( user );
	return ( f != NULL ) ? f->Tell64() : -1;
}

static int64_t BinkVfsLength( void* user )
{
	idFile* f = static_cast<idFile*>( user );
	return ( f != NULL ) ? f->Length64() : -1;
}

static void BinkVfsClose( void* user )
{
	if( user != NULL )
	{
		fileSystem->CloseFile( static_cast<idFile*>( user ) );
	}
}

bool idCinematicLocal::InitFromBinkDecFile( const char* qpath, bool amilooping, nvrhi::ICommandList* commandList )
{
	if( binkHandle.isValid )
	{
		memset( yuvBuffer, 0, sizeof( yuvBuffer ) );
		Bink_Close( binkHandle );
	}
	if( cinematicAudio != NULL )
	{
		cinematicAudio->ShutdownAudio();
		delete cinematicAudio;
		cinematicAudio = NULL;
	}

	looping = amilooping;
	startTime = 0;
	isRoQ = false;
	CIN_HEIGHT = DEFAULT_CIN_HEIGHT;
	CIN_WIDTH  =  DEFAULT_CIN_WIDTH;

	idFile* binkFile = fileSystem->OpenFileRead( qpath );
	// RB: case sensitivity HACK for Linux
	if( binkFile == NULL && idStr::Cmpn( qpath, "sound/vo", 8 ) == 0 )
	{
		idStr newPath( qpath );
		newPath.Replace( "sound/vo", "sound/VO" );
		binkFile = fileSystem->OpenFileRead( newPath );
	}
	if( binkFile == NULL )
	{
		common->Warning( "idCinematic: Cannot open Bink video file: '%s', %d\n", qpath, looping );
		return false;
	}

	BinkStreamCallbacks callbacks = {};
	callbacks.user   = binkFile;
	callbacks.read   = &BinkVfsRead;
	callbacks.seek   = &BinkVfsSeek;
	callbacks.tell   = &BinkVfsTell;
	callbacks.length = &BinkVfsLength;
	callbacks.close  = &BinkVfsClose;

	// Ownership of binkFile transfers to Bink_OpenStream; callbacks.close invokes
	// fileSystem->CloseFile exactly once on open failure or later in Bink_Close().
	binkHandle = Bink_OpenStream( callbacks );
	if( !binkHandle.isValid )
	{
		common->Warning( "idCinematic: Cannot open Bink video file: '%s', %d\n", qpath, looping );
		return false;
	}

	{
		uint32_t w = 0, h = 0;
		Bink_GetFrameSize( binkHandle, w, h );
		CIN_WIDTH = w;
		CIN_HEIGHT = h;
	}

	// SRS - Support Bink Audio for cinematic playback
	audioTracks = Bink_GetNumAudioTracks( binkHandle );
	if( audioTracks > 0 && s_playCinematicAudio.GetBool() )
	{
		trackIndex = 0;														// SRS - Use the first audio track - is this reasonable?
		binkInfo = Bink_GetAudioTrackDetails( binkHandle, trackIndex );
		common->Printf( "Cinematic audio stream found: Sample Rate=%d Hz, Channels=%d, Format=16-bit\n", binkInfo.sampleRate, binkInfo.nChannels );
#if defined( USE_SOUND_MIXER )
		cinematicAudio = new( TAG_AUDIO ) CinematicAudio_Mixer;
#elif defined(_MSC_VER) && !defined(USE_OPENAL)
		cinematicAudio = new( TAG_AUDIO ) CinematicAudio_XAudio2;
#else
		cinematicAudio = new( TAG_AUDIO ) CinematicAudio_OpenAL;
#endif
		cinematicAudio->InitAudio( &binkInfo );
	}

	frameRate = Bink_GetFrameRate( binkHandle );
	numFrames = Bink_GetNumFrames( binkHandle );
	float durationSec = numFrames / frameRate;      // SRS - fixed Bink durationSec calculation
	animationLength = durationSec * 1000;           // SRS - animationLength is in milliseconds
	common->Printf( "Loaded Bink file: '%s', looping=%d, %dx%d, %3.2f FPS, %4.1f sec\n", qpath, looping, CIN_WIDTH, CIN_HEIGHT, frameRate, durationSec );

	memset( yuvBuffer, 0, sizeof( yuvBuffer ) );

	status = FMV_PLAY;
	hasFrame = false;                               // SRS - Implemented hasFrame for BinkDec behaviour consistency with FFMPEG
	framePos = -1;
	ImageForTime( 0, commandList );                 // SRS - Was missing initial call to ImageForTime() - fixes validation errors when using Vulkan renderer
	status = ( looping ) ? FMV_PLAY : FMV_IDLE;     // SRS - Update status based on looping flag

	return true;
}

/*
==============
idCinematicLocal::BinkDecReset
==============
*/
void idCinematicLocal::BinkDecReset()
{
	framePos = -1;
	lastCatchupFrameCount = -1;

	// SRS - If we have cinematic audio, reset audio to release any stale buffers (even if looping)
	if( cinematicAudio )
	{
		cinematicAudio->ResetAudio();
	}

	Bink_GotoFrame( binkHandle, 0 );
	status = FMV_LOOPED;
}

#if !defined( ID_RETAIL )
struct binkMemStream_t
{
	const uint8_t*	data;
	int64_t			len;
	int64_t			pos;
	int				closeCount;
};

static int32_t BinkMemRead( void* user, uint8_t* dst, uint32_t bytes )
{
	binkMemStream_t* s = static_cast<binkMemStream_t*>( user );
	if( s == NULL || dst == NULL || bytes == 0u || s->pos >= s->len )
	{
		return 0;
	}
	const int64_t avail = s->len - s->pos;
	const uint32_t take = ( static_cast<int64_t>( bytes ) < avail ) ? bytes : static_cast<uint32_t>( avail );
	memcpy( dst, s->data + s->pos, take );
	s->pos += static_cast<int64_t>( take );
	return static_cast<int32_t>( take );
}

static int64_t BinkMemSeek( void* user, int64_t offset, int origin )
{
	binkMemStream_t* s = static_cast<binkMemStream_t*>( user );
	if( s == NULL )
	{
		return -1;
	}
	int64_t target = 0;
	if( origin == 1 )
	{
		target = offset;
	}
	else if( origin == 0 )
	{
		target = s->pos + offset;
	}
	else if( origin == 2 )
	{
		target = s->len + offset;
	}
	else
	{
		return -1;
	}
	if( target < 0 || target > s->len )
	{
		return -1;
	}
	s->pos = target;
	return s->pos;
}

static int64_t BinkMemTell( void* user )
{
	binkMemStream_t* s = static_cast<binkMemStream_t*>( user );
	return ( s != NULL ) ? s->pos : -1;
}

static int64_t BinkMemLength( void* user )
{
	binkMemStream_t* s = static_cast<binkMemStream_t*>( user );
	return ( s != NULL ) ? s->len : -1;
}

static void BinkMemClose( void* user )
{
	binkMemStream_t* s = static_cast<binkMemStream_t*>( user );
	if( s != NULL )
	{
		s->closeCount++;
	}
}

static BinkStreamCallbacks BinkMakeMemCallbacks( binkMemStream_t& s )
{
	BinkStreamCallbacks cb = {};
	cb.user   = &s;
	cb.read   = &BinkMemRead;
	cb.seek   = &BinkMemSeek;
	cb.tell   = &BinkMemTell;
	cb.length = &BinkMemLength;
	cb.close  = &BinkMemClose;
	return cb;
}

static void BinkPutU32LE( uint8_t* dst, uint32_t v )
{
	dst[0] = static_cast<uint8_t>( v & 0xFFu );
	dst[1] = static_cast<uint8_t>( ( v >> 8 ) & 0xFFu );
	dst[2] = static_cast<uint8_t>( ( v >> 16 ) & 0xFFu );
	dst[3] = static_cast<uint8_t>( ( v >> 24 ) & 0xFFu );
}

static void BinkPutU16LE( uint8_t* dst, uint16_t v )
{
	dst[0] = static_cast<uint8_t>( v & 0xFFu );
	dst[1] = static_cast<uint8_t>( ( v >> 8 ) & 0xFFu );
}

static void BinkWriteHeader( uint8_t* buf, uint32_t fileSize, uint32_t nFrames, uint32_t largestFrame,
							 uint32_t w, uint32_t h, uint32_t fpsNum, uint32_t fpsDen, uint32_t flags, uint32_t nAudio )
{
	buf[0] = 'B';
	buf[1] = 'I';
	buf[2] = 'K';
	buf[3] = 'i';
	BinkPutU32LE( buf + 4, ( fileSize >= 8u ) ? ( fileSize - 8u ) : 0u );
	BinkPutU32LE( buf + 8, nFrames );
	BinkPutU32LE( buf + 12, largestFrame );
	BinkPutU32LE( buf + 16, 0u );
	BinkPutU32LE( buf + 20, w );
	BinkPutU32LE( buf + 24, h );
	BinkPutU32LE( buf + 28, fpsNum );
	BinkPutU32LE( buf + 32, fpsDen );
	BinkPutU32LE( buf + 36, flags );
	BinkPutU32LE( buf + 40, nAudio );
}

struct binkCountStream_t
{
	idFile*		file;
	uint64_t	readCalls;
	uint64_t	bytesRead;
	uint64_t	seekCalls;
	int			closeCount;
};

static int32_t BinkCountRead( void* user, uint8_t* dst, uint32_t bytes )
{
	binkCountStream_t* s = static_cast<binkCountStream_t*>( user );
	if( s == NULL || s->file == NULL || dst == NULL || bytes == 0u )
	{
		return 0;
	}
	s->readCalls++;
	const int32_t r = BinkVfsRead( s->file, dst, bytes );
	if( r > 0 )
	{
		s->bytesRead += static_cast<uint64_t>( r );
	}
	return r;
}

static int64_t BinkCountSeek( void* user, int64_t offset, int origin )
{
	binkCountStream_t* s = static_cast<binkCountStream_t*>( user );
	if( s == NULL || s->file == NULL )
	{
		return -1;
	}
	s->seekCalls++;
	return BinkVfsSeek( s->file, offset, origin );
}

static int64_t BinkCountTell( void* user )
{
	binkCountStream_t* s = static_cast<binkCountStream_t*>( user );
	return ( s != NULL && s->file != NULL ) ? BinkVfsTell( s->file ) : -1;
}

static int64_t BinkCountLength( void* user )
{
	binkCountStream_t* s = static_cast<binkCountStream_t*>( user );
	return ( s != NULL && s->file != NULL ) ? BinkVfsLength( s->file ) : -1;
}

static void BinkCountClose( void* user )
{
	binkCountStream_t* s = static_cast<binkCountStream_t*>( user );
	if( s != NULL )
	{
		if( s->file != NULL )
		{
			fileSystem->CloseFile( s->file );
			s->file = NULL;
		}
		s->closeCount++;
	}
}

void R_BinkSelfTest_f( const idCmdArgs& args )
{
	( void )args;
	bool subtest1Pass = true;
	bool subtest2Pass = true;
	bool subtest3Pass = true;

	// -------------------------------------------------------------------------
	// Subtest 1: Synthetic malformed/corrupt streams & hasAlpha YUVbuffer[3] canary
	// -------------------------------------------------------------------------
	int synthPassed = 0;
	int synthTotal = 0;
	auto expectReject = [&]( const char* label, const uint8_t* data, int64_t len )
	{
		synthTotal++;
		binkMemStream_t ms = { data, len, 0, 0 };
		BinkHandle h = Bink_OpenStream( BinkMakeMemCallbacks( ms ) );
		const bool ok = ( !h.isValid ) && ( ms.closeCount == 1 );
		if( h.isValid )
		{
			Bink_Close( h );
		}
		if( ok )
		{
			synthPassed++;
		}
		else
		{
			subtest1Pass = false;
			common->Printf( "  Subtest 1 [%s]: FAIL (isValid=%d closeCount=%d)\n", label, h.isValid ? 1 : 0, ms.closeCount );
		}
	};

	{
		// 1a. 0-byte stream
		const uint8_t emptyByte = 0;
		expectReject( "0-byte", &emptyByte, 0 );

		// 1b. bad magic
		uint8_t badMagic[64];
		memset( badMagic, 0, sizeof( badMagic ) );
		badMagic[0] = 'N';
		badMagic[1] = 'O';
		badMagic[2] = 'P';
		badMagic[3] = 'E';
		expectReject( "bad-magic", badMagic, sizeof( badMagic ) );

		// 1c. fpsDividend = 0
		uint8_t hdr[128];
		memset( hdr, 0, sizeof( hdr ) );
		BinkWriteHeader( hdr, 64, 1, 16, 32, 32, 0, 1, 0, 0 );
		BinkPutU32LE( hdr + 44, 48 );
		expectReject( "fpsDividend=0", hdr, 64 );

		// 1d. fpsDivider = 0
		memset( hdr, 0, sizeof( hdr ) );
		BinkWriteHeader( hdr, 64, 1, 16, 32, 32, 30, 0, 0, 0 );
		BinkPutU32LE( hdr + 44, 48 );
		expectReject( "fpsDivider=0", hdr, 64 );

		// 1e. frameWidth = 0
		memset( hdr, 0, sizeof( hdr ) );
		BinkWriteHeader( hdr, 64, 1, 16, 0, 32, 30, 1, 0, 0 );
		BinkPutU32LE( hdr + 44, 48 );
		expectReject( "frameWidth=0", hdr, 64 );

		// 1f. frameWidth = 99999
		memset( hdr, 0, sizeof( hdr ) );
		BinkWriteHeader( hdr, 64, 1, 16, 99999, 32, 30, 1, 0, 0 );
		BinkPutU32LE( hdr + 44, 48 );
		expectReject( "frameWidth=99999", hdr, 64 );

		// 1g. nAudioTracks = 999
		memset( hdr, 0, sizeof( hdr ) );
		BinkWriteHeader( hdr, 64, 1, 16, 32, 32, 30, 1, 0, 999 );
		expectReject( "nAudioTracks=999", hdr, 64 );

		// 1h. negative / wrap frame size (offset[1] < offset[0])
		memset( hdr, 0, sizeof( hdr ) );
		BinkWriteHeader( hdr, 80, 2, 16, 32, 32, 30, 1, 0, 0 );
		BinkPutU32LE( hdr + 44, 64 );
		BinkPutU32LE( hdr + 48, 52 );
		expectReject( "wrap-frame-size", hdr, 80 );

		// 1i. truncated frame table
		memset( hdr, 0, sizeof( hdr ) );
		BinkWriteHeader( hdr, 1024, 100, 16, 32, 32, 30, 1, 0, 0 );
		expectReject( "truncated-frame-table", hdr, 60 );

		// 1j. frame-0 audio reportedSize = 0xFFFFFFFF
		memset( hdr, 0, sizeof( hdr ) );
		BinkWriteHeader( hdr, 72, 1, 12, 32, 32, 30, 1, 0, 1 );
		BinkPutU16LE( hdr + 48, 44100 ); // sampleRate
		BinkPutU16LE( hdr + 50, 0 );     // flags
		BinkPutU32LE( hdr + 56, 60 );    // frame[0].offset
		BinkPutU32LE( hdr + 60, 8 );     // audioPacketSize
		BinkPutU32LE( hdr + 64, 0xFFFFFFFFu ); // reportedSize
		expectReject( "audio-reportedSize-4GiB", hdr, 72 );

		// 1k. audioPacketSize > frameSize underflow + out-of-range GotoFrame guard
		synthTotal++;
		memset( hdr, 0, sizeof( hdr ) );
		BinkWriteHeader( hdr, 80, 2, 8, 32, 32, 30, 1, 0, 1 );
		BinkPutU16LE( hdr + 48, 44100 ); // sampleRate
		BinkPutU16LE( hdr + 50, 0 );     // flags
		BinkPutU32LE( hdr + 56, 64 );    // frame[0].offset (size = 8: 4 pktSize + 4 reportedSize, 0 video bytes)
		BinkPutU32LE( hdr + 60, 72 );    // frame[1].offset (size = 8)
		BinkPutU32LE( hdr + 64, 4 );     // frame 0 audioPacketSize = 4
		BinkPutU32LE( hdr + 68, 64 );    // frame 0 reportedSize = 64
		BinkPutU32LE( hdr + 72, 0x00010000u ); // frame 1 audioPacketSize > frameSize - 4 (would underflow)
		binkMemStream_t msAudio = { hdr, 80, 0, 0 };
		BinkHandle hAudio = Bink_OpenStream( BinkMakeMemCallbacks( msAudio ) );
		bool audioOk = hAudio.isValid;
		if( audioOk )
		{
			YUVbuffer yuv;
			memset( yuv, 0, sizeof( yuv ) );
			Bink_GotoFrame( hAudio, 1 );
			Bink_GetNextFrame( hAudio, yuv );
			audioOk = ( yuv[0].data != NULL && yuv[0].width == 32 && yuv[0].height == 32 );
			// Also verify GotoFrame clamp + currentFrame >= nFrames guard
			Bink_GotoFrame( hAudio, 9999 );
			Bink_GetNextFrame( hAudio, yuv );
			Bink_Close( hAudio );
		}
		audioOk = audioOk && ( msAudio.closeCount == 1 );
		if( audioOk )
		{
			synthPassed++;
		}
		else
		{
			subtest1Pass = false;
			common->Printf( "  Subtest 1 [audio-underflow-guard]: FAIL (closeCount=%d)\n", msAudio.closeCount );
		}

		// 1l. valid-header hasAlpha stream + odd non-16-aligned dimensions + YUVbuffer[3] canary
		synthTotal++;
		memset( hdr, 0, sizeof( hdr ) );
		BinkWriteHeader( hdr, 48, 1, 0, 19, 17, 30, 1, kFlagAlpha, 0 );
		BinkPutU32LE( hdr + 44, 48 ); // frame[0].offset = 48, size = 0
		binkMemStream_t msAlpha = { hdr, 48, 0, 0 };
		BinkHandle hAlpha = Bink_OpenStream( BinkMakeMemCallbacks( msAlpha ) );
		bool alphaOk = hAlpha.isValid;
		if( alphaOk )
		{
			struct yuvCanary_t
			{
				YUVbuffer	yuv;
				ImagePlane	canary;
			} guarded;
			memset( &guarded, 0, sizeof( guarded ) );
			uint8_t* const canaryPtr = reinterpret_cast<uint8_t*>( static_cast<uintptr_t>( 0x55AA55AAu ) );
			guarded.canary.width  = 0xCAFEBABEu;
			guarded.canary.height = 0xDEADBEEFu;
			guarded.canary.pitch  = 0x12345678u;
			guarded.canary.data   = canaryPtr;

			Bink_GetNextFrame( hAlpha, guarded.yuv );
			const bool lumaOk = ( guarded.yuv[0].width == 32u && guarded.yuv[0].height == 32u &&
								  guarded.yuv[0].pitch == 32u && guarded.yuv[0].data != NULL );
			const bool chromaOk = ( guarded.yuv[1].width == 16u && guarded.yuv[1].height == 16u &&
									guarded.yuv[1].pitch == 16u && guarded.yuv[1].data != NULL &&
									guarded.yuv[2].width == 16u && guarded.yuv[2].height == 16u &&
									guarded.yuv[2].pitch == 16u && guarded.yuv[2].data != NULL );
			const bool canaryIntact = ( guarded.canary.width == 0xCAFEBABEu &&
										guarded.canary.height == 0xDEADBEEFu &&
										guarded.canary.pitch == 0x12345678u &&
										guarded.canary.data == canaryPtr );
			alphaOk = lumaOk && chromaOk && canaryIntact;
			Bink_Close( hAlpha );
		}
		alphaOk = alphaOk && ( msAlpha.closeCount == 1 );
		if( alphaOk )
		{
			synthPassed++;
		}
		else
		{
			subtest1Pass = false;
			common->Printf( "  Subtest 1 [hasAlpha-canary-odd-align]: FAIL (closeCount=%d)\n", msAlpha.closeCount );
		}
	}
	common->Printf( "  Subtest 1 (Synthetic Malformed & Alpha Canary): %d/%d passed: %s\n",
					synthPassed, synthTotal, subtest1Pass ? "PASS" : "FAIL" );

	// -------------------------------------------------------------------------
	// Subtest 2: video/loadvideo.bik (< 8 MiB) streaming idFile_InSmf + 32 KiB read-ahead
	// -------------------------------------------------------------------------
	idFile* loadVid = fileSystem->OpenFileRead( "video/loadvideo.bik" );
	if( loadVid == NULL )
	{
		common->Printf( "  Subtest 2 (video/loadvideo.bik streaming): SKIPPED (not present in VFS)\n" );
	}
	else
	{
		const bool isStreaming = ( loadVid->GetMemoryBuffer( NULL ) == NULL );
		binkCountStream_t cs = { loadVid, 0, 0, 0, 0 };
		BinkStreamCallbacks cb = {};
		cb.user   = &cs;
		cb.read   = &BinkCountRead;
		cb.seek   = &BinkCountSeek;
		cb.tell   = &BinkCountTell;
		cb.length = &BinkCountLength;
		cb.close  = &BinkCountClose;

		BinkHandle h = Bink_OpenStream( cb );
		uint32_t decoded = 0;
		bool planesOk = true;
		if( h.isValid )
		{
			const uint32_t targetFrames = Min( Bink_GetNumFrames( h ), 10u );
			for( uint32_t f = 0; f < targetFrames; f++ )
			{
				YUVbuffer yuv;
				memset( yuv, 0, sizeof( yuv ) );
				Bink_GetNextFrame( h, yuv );
				for( int p = 0; p < 3; p++ )
				{
					if( yuv[p].data == NULL || yuv[p].width == 0 || yuv[p].height == 0 || yuv[p].pitch != yuv[p].width )
					{
						planesOk = false;
					}
				}
				decoded++;
			}
			Bink_Close( h );
		}
		else
		{
			planesOk = false;
		}
		const uint64_t maxAllowedReads = ( cs.bytesRead + 32767ull ) / 32768ull + 6ull;
		const bool readAheadOk = ( cs.bytesRead > 0ull ) && ( cs.readCalls <= maxAllowedReads );
		subtest2Pass = isStreaming && planesOk && ( decoded > 0u ) && readAheadOk && ( cs.closeCount == 1 );
		common->Printf( "  Subtest 2 (video/loadvideo.bik streaming): streaming=%s frames=%u bytesRead=%llu readCalls=%llu (limit=%llu) seeks=%llu close=%d: %s\n",
						isStreaming ? "yes" : "no", decoded,
						static_cast<unsigned long long>( cs.bytesRead ),
						static_cast<unsigned long long>( cs.readCalls ),
						static_cast<unsigned long long>( maxAllowedReads ),
						static_cast<unsigned long long>( cs.seekCalls ),
						cs.closeCount,
						subtest2Pass ? "PASS" : "FAIL" );
	}

	// -------------------------------------------------------------------------
	// Subtest 3: video/mars_rotation.bik (1567x406 non-16-aligned) decode + re-open check
	// -------------------------------------------------------------------------
	{
		idFile* probe = fileSystem->OpenFileRead( "video/mars_rotation.bik" );
		if( probe == NULL )
		{
			common->Printf( "  Subtest 3 (video/mars_rotation.bik non-16-aligned): SKIPPED (not present in VFS)\n" );
		}
		else
		{
			uint32_t vidW = 0, vidH = 0;
			uint32_t lumaW = 0, lumaH = 0, chromaW = 0, chromaH = 0;
			uint32_t passFrames[2] = { 0, 0 };
			uint64_t passUs[2] = { 0, 0 };

			for( int pass = 0; pass < 2; pass++ )
			{
				idFile* f = ( pass == 0 ) ? probe : fileSystem->OpenFileRead( "video/mars_rotation.bik" );
				if( f == NULL )
				{
					subtest3Pass = false;
					break;
				}
				const bool isStreaming = ( f->GetMemoryBuffer( NULL ) == NULL );
				BinkStreamCallbacks cb = {};
				cb.user   = f;
				cb.read   = &BinkVfsRead;
				cb.seek   = &BinkVfsSeek;
				cb.tell   = &BinkVfsTell;
				cb.length = &BinkVfsLength;
				cb.close  = &BinkVfsClose;

				const uint64 t0 = Sys_Microseconds();
				BinkHandle h = Bink_OpenStream( cb );
				if( !h.isValid )
				{
					subtest3Pass = false;
					break;
				}

				uint32_t w = 0, hgt = 0;
				Bink_GetFrameSize( h, w, hgt );
				vidW = w;
				vidH = hgt;
				const uint32_t expectLumaW = ( w + 15u ) & ~15u;
				const uint32_t expectLumaH = ( hgt + 15u ) & ~15u;
				const uint32_t expectChromaW = ( ( ( w + 1u ) / 2u ) + 15u ) & ~15u;
				const uint32_t expectChromaH = ( ( ( hgt + 1u ) / 2u ) + 15u ) & ~15u;

				const uint32_t targetFrames = Min( Bink_GetNumFrames( h ), 12u );
				for( uint32_t i = 0; i < targetFrames; i++ )
				{
					YUVbuffer yuv;
					memset( yuv, 0, sizeof( yuv ) );
					Bink_GetNextFrame( h, yuv );
					lumaW   = yuv[0].width;
					lumaH   = yuv[0].height;
					chromaW = yuv[1].width;
					chromaH = yuv[1].height;
					if( !isStreaming ||
						yuv[0].data == NULL || yuv[1].data == NULL || yuv[2].data == NULL ||
						yuv[0].width != expectLumaW || yuv[0].height != expectLumaH || yuv[0].pitch != expectLumaW ||
						yuv[1].width != expectChromaW || yuv[1].height != expectChromaH || yuv[1].pitch != expectChromaW ||
						yuv[2].width != expectChromaW || yuv[2].height != expectChromaH || yuv[2].pitch != expectChromaW )
					{
						subtest3Pass = false;
					}
					passFrames[pass]++;
				}
				Bink_Close( h );
				passUs[pass] = Sys_Microseconds() - t0;
				if( passFrames[pass] < 10u )
				{
					subtest3Pass = false;
				}
			}

			common->Printf( "  Subtest 3 (video/mars_rotation.bik %ux%u -> luma=%ux%u chroma=%ux%u): pass0=%u frames (%llu us) pass1=%u frames (%llu us): %s\n",
							vidW, vidH, lumaW, lumaH, chromaW, chromaH,
							passFrames[0], static_cast<unsigned long long>( passUs[0] ),
							passFrames[1], static_cast<unsigned long long>( passUs[1] ),
							subtest3Pass ? "PASS" : "FAIL" );
		}
	}

	const bool overallPass = subtest1Pass && subtest2Pass && subtest3Pass;
	common->Printf( "binkSelfTest: OVERALL %s\n", overallPass ? "PASS" : "FAIL" );
}
#endif // !ID_RETAIL
#endif // USE_BINKDEC

/*
==============
idCinematicLocal::InitFromFile
==============
*/
bool idCinematicLocal::InitFromFile( const char* qpath, bool amilooping, nvrhi::ICommandList* commandList )
{
	unsigned short RoQID;

	// SRS - Don't need to call Close() here, all initialization is handled by constructor
	//Close();

	inMemory = 0;
	animationLength = 100000;

	// Carl: if no folder is specified, look in the video folder
	if( strstr( qpath, "/" ) == NULL && strstr( qpath, "\\" ) == NULL )
	{
		sprintf( fileName, "video/%s", qpath );
	}
	else
	{
		sprintf( fileName, "%s", qpath );
	}
	// Carl: Look for original Doom 3 RoQ files first:
	idStr temp, ext;
	// SRS - Since loadvideo.bik is hardcoded, first check for legacy idlogo then later for mp4/webm mods
	// If neither idlogo.roq nor loadvideo.mp4/.webm are found, then fall back to stock loadvideo.bik
	if( fileName == "video\\loadvideo.bik" )
	{
		temp = "video\\idlogo.roq";							// Check for legacy idlogo.roq video
	}
	else
	{
		temp = fileName;
	}

	temp.ExtractFileExtension( ext );
	ext.ToLower();
#if defined(USE_FFMPEG)
	iFile = NULL;
	bool foundRoq = false;
	if( ext == "roq" )
	{
		idStr stem = temp;
		stem.StripFileExtension();
		temp = stem + ".roq";								// Force lower case .roq extension
		foundRoq = ( fileSystem->FindFile( temp ) == FIND_YES );
		if( !foundRoq )
		{
			const idStr upperRoq = stem + ".RoQ";
			if( fileSystem->FindFile( upperRoq ) == FIND_YES )
			{
				temp = upperRoq;
				foundRoq = true;
			}
		}
	}

	// Carl: If the RoQ file doesn't exist, try using bik file extension instead:
	if( !foundRoq )
	{
		if( fileName == "video\\loadvideo.bik" )
		{
			temp = "video\\loadvideo";						// Check for loadvideo.xxx mod videos
			if( fileSystem->FindFile( temp + ".mp4" ) == FIND_YES )
			{
				temp = temp + ".mp4";
				ext = "mp4";
			}
			else if( fileSystem->FindFile( temp + ".webm" ) == FIND_YES )
			{
				temp = temp + ".webm";
				ext = "webm";
			}
			else
			{
				temp = temp + ".bik";						// Fall back to bik if no mod videos found
				ext = "bik";
			}
		}

		if( ext == "roq" || ext == "bik" )					// Check for stock/legacy cinematic types
		{
			temp = fileName.StripFileExtension() + ".bik";
			skipLag = false;			// SRS - Enable lag buffer for ffmpeg bik decoder AV sync
		}
		else												// Enable mp4/webm cinematic types for mods
		{
			skipLag = true;				// SRS - Disable lag buffer for ffmpeg mp4/webm decoder AV sync
		}
	}
	else
	{
		skipLag = true;					// SRS - Disable lag buffer for ffmpeg RoQ decoder AV sync
	}

	animationLength = 0;
	fileName = temp;
	return InitFromFFMPEGFile( fileName.c_str(), amilooping, commandList );
#else
	if( ext == "roq" )
	{
		temp = temp.StripFileExtension() + ".roq";			// Force lower case .roq extension
		iFile = fileSystem->OpenFileRead( temp );
	}
	else
	{
		iFile = NULL;
	}

	// Carl: If the RoQ file doesn't exist, try using bik file extension instead:
	if( !iFile )
	{
#if defined(USE_BINKDEC)
		temp = fileName.StripFileExtension() + ".bik";
		animationLength = 0;
		fileName = temp;
		//idLib::Warning( "New filename: '%s'\n", fileName.c_str() );
		return InitFromBinkDecFile( fileName.c_str(), amilooping, commandList );
#else
		animationLength = 0;
		return false;
#endif
	}
#endif
	// Carl: The rest of this function is for original Doom 3 RoQ files:
	isRoQ = true;
	fileName = temp;
	ROQSize = iFile->Length();

	looping = amilooping;

	CIN_HEIGHT = DEFAULT_CIN_HEIGHT;
	CIN_WIDTH  =  DEFAULT_CIN_WIDTH;
	samplesPerPixel = 4;
	startTime = 0;	//Sys_Milliseconds();
	buf = NULL;

	iFile->Read( cinRoq.file, 16 );

	RoQID = ( unsigned short )( cinRoq.file[0] ) + ( unsigned short )( cinRoq.file[1] ) * 256;

	frameRate = cinRoq.file[6];
	if( frameRate == 32.0f )
	{
		frameRate = 1000.0f / 32.0f;
	}

	if( RoQID == ROQ_FILE )
	{
		RoQ_init();
		status = FMV_PLAY;
		ImageForTime( 0, commandList );
		common->Printf( "Loaded RoQ file: '%s', looping=%d, %dx%d, %3.2f FPS\n", fileName.c_str(), looping, CIN_WIDTH, CIN_HEIGHT, frameRate );
		status = ( looping ) ? FMV_PLAY : FMV_IDLE;
		return true;
	}

	RoQShutdown();
	return false;
}

/*
==============
idCinematicLocal::Close
==============
*/
void idCinematicLocal::Close()
{
	lastCatchupFrameCount = -1;
	if( image )
	{
		Mem_Free( ( void* )image );
		image = NULL;
		buf = NULL;
		status = FMV_EOF;
	}

	if( isRoQ )
	{
		RoQShutdown();
	}
#if defined(USE_FFMPEG)
	else //if( !isRoQ )
	{
		CleanupFFMPEG();
		status = FMV_EOF;
	}
#elif defined(USE_BINKDEC)
	else //if( !isRoQ )
	{
		if( binkHandle.isValid )
		{
			memset( yuvBuffer, 0 , sizeof( yuvBuffer ) );
			Bink_Close( binkHandle );
		}
		if( cinematicAudio != NULL )
		{
			cinematicAudio->ShutdownAudio();
			delete cinematicAudio;
			cinematicAudio = NULL;
		}
		status = FMV_EOF;
	}
#endif
}

/*
==============
idCinematicLocal::AnimationLength
==============
*/
int idCinematicLocal::AnimationLength()
{
	return animationLength;
}

// RB begin
/*
==============
idCinematicLocal::IsPlaying
==============
*/
bool idCinematicLocal::IsPlaying() const
{
	return ( status == FMV_PLAY );
}
// RB end

// SRS - Implement virtual method to override abstract virtual method
/*
==============
 idCinematicLocal::GetStartTime
==============
*/
int idCinematicLocal::GetStartTime()
{
	return startTime;
}
// SRS end

/*
==============
idCinematicLocal::ResetTime
==============
*/
void idCinematicLocal::ResetTime( int time )
{
	startTime = time; //originally this was: ( backEnd.viewDef ) ? 1000 * backEnd.viewDef->floatTime : -1;
	lastCatchupFrameCount = -1;
	status = FMV_PLAY;
}

/*
==============
idCinematicLocal::ImageForTime
==============
*/
cinData_t idCinematicLocal::ImageForTime( int thisTime, nvrhi::ICommandList* commandList )
{
	cinData_t	cinData;

	if( thisTime <= 0 )
	{
		thisTime = Sys_Milliseconds();
	}

	memset( &cinData, 0, sizeof( cinData ) );
	// SRS - also return if commandList is null, typically when called from within InitFromFile()
	if( r_skipDynamicTextures.GetBool() || status == FMV_EOF || status == FMV_IDLE || !commandList )
	{
		return cinData;
	}

#if defined(USE_FFMPEG)
	// Carl: Handle BFG format BINK videos separately
	if( !isRoQ )
	{
		return ImageForTimeFFMPEG( thisTime, commandList );
	}
#elif defined(USE_BINKDEC) // DG: libbinkdec support
	if( !isRoQ )
	{
		return ImageForTimeBinkDec( thisTime, commandList );
	}
#endif

	if( !iFile )
	{
		// RB: neither .bik or .roq found
		return cinData;
	}

	if( buf == NULL || startTime == -1 )
	{
		if( startTime == -1 )
		{
			RoQReset();
		}
		startTime = thisTime;
	}

	tfps = ( ( thisTime - startTime ) * frameRate ) / 1000;

	if( tfps < 0 )
	{
		tfps = 0;
	}

	// SRS - Need to use numQuads - 1 for frame position (otherwise get into reset loop at start)
	if( tfps < numQuads - 1 )
	{
		RoQReset();
		buf = NULL;
		status = FMV_PLAY;
	}

	if( buf != NULL && tr.frameCount > 0 && lastCatchupFrameCount == tr.frameCount && tfps >= numQuads - 1 )
	{
		cinData.imageWidth = CIN_WIDTH;
		cinData.imageHeight = CIN_HEIGHT;
		cinData.status = status;
		cinData.image = img;
		return cinData;
	}

	if( buf == NULL )
	{
		// SRS - This frame init loop is not really necessary, but leaving in to avoid breakage
		while( buf == NULL && status == FMV_PLAY )
		{
			RoQInterrupt();
		}
	}
	else
	{
		// SRS - This frame loop is really all we need and could handle the above case as well
		// Bound catch-up decoding per render frame so looking back at a culled cinematic never hitches.
		const uint64 catchupStartUs = Sys_Microseconds();
		const int MAX_CATCHUP_FRAMES = 4;
		const uint64 MAX_CATCHUP_US = 2000; // 2.0 ms budget per render frame
		int decodedFrames = 0;
		int chunksWithoutFrame = 0;
		while( ( numQuads - 1 < tfps && status == FMV_PLAY ) )
		{
			const int prevNumQuads = numQuads;
			const int prevRoQPlayed = RoQPlayed;
			RoQInterrupt();
			if( numQuads > prevNumQuads )
			{
				decodedFrames++;
				chunksWithoutFrame = 0;
			}
			else
			{
				chunksWithoutFrame++;
				if( status != FMV_PLAY || ( RoQPlayed == prevRoQPlayed && chunksWithoutFrame > 8 ) || chunksWithoutFrame > 64 )
				{
					break;
				}
			}
			if( decodedFrames >= MAX_CATCHUP_FRAMES || ( Sys_Microseconds() - catchupStartUs ) >= MAX_CATCHUP_US )
			{
				break;
			}
		}
	}

	if( status == FMV_LOOPED || status == FMV_EOF )
	{
		if( looping )
		{
			//RoQReset();		// SRS - RoQReset() already called by RoQInterrupt() when looping
			buf = NULL;
			status = FMV_PLAY;
			while( buf == NULL && status == FMV_PLAY )
			{
				RoQInterrupt();
			}
			startTime = thisTime;
		}
		else
		{
			buf = NULL;
			status = FMV_IDLE;
			//RoQShutdown();	//SRS - RoQShutdown() not needed on EOF, return null data instead
			return cinData;
		}
	}

	cinData.imageWidth = CIN_WIDTH;
	cinData.imageHeight = CIN_HEIGHT;
	cinData.status = status;
	img->UploadScratch( image, CIN_WIDTH, CIN_HEIGHT, commandList );
	lastCatchupFrameCount = tr.frameCount;
	cinData.image = img;

	return cinData;
}

/*
==============
idCinematicLocal::ImageForTimeFFMPEG
==============
*/
#if defined(USE_FFMPEG)
cinData_t idCinematicLocal::ImageForTimeFFMPEG( int thisTime, nvrhi::ICommandList* commandList )
{
	cinData_t	cinData;
	char		error[64];
	uint8_t*	audioBuffer = NULL;
	int			num_bytes = 0;

	memset( &cinData, 0, sizeof( cinData ) );
	if( !fmt_ctx )
	{
		// RB: .bik requested but not found
		return cinData;
	}

	if( ( !hasFrame ) || startTime == -1 )
	{
		if( startTime == -1 )
		{
			FFMPEGReset();
		}
		startTime = thisTime;
	}

	long desiredFrame = ( ( thisTime - startTime ) * frameRate ) / 1000;
	if( desiredFrame < 0 )
	{
		desiredFrame = 0;
	}

	if( desiredFrame < framePos )
	{
		FFMPEGReset();
		hasFrame = false;
		status = FMV_PLAY;
	}

	if( hasFrame && ( desiredFrame == framePos || ( tr.frameCount > 0 && lastCatchupFrameCount == tr.frameCount && desiredFrame >= framePos ) ) )
	{
		lastCatchupFrameCount = tr.frameCount;
		cinData.imageWidth = CIN_WIDTH;
		cinData.imageHeight = CIN_HEIGHT;
		cinData.status = status;
		cinData.image = img;
		return cinData;
	}

	const uint64 catchupStartUs = Sys_Microseconds();
	const int MAX_CATCHUP_FRAMES = 4;
	const uint64 MAX_CATCHUP_US = 2000; // 2.0 ms budget per render frame
	int decodedThisCall = 0;

	AVPacket packet;
	while( framePos < desiredFrame )
	{
		int frameFinished = -1;
		int res = 0;

		// Do a single frame by getting packets until we have a full frame
		while( frameFinished != 0 )
		{
			// if we got to the end or failed
			if( av_read_frame( fmt_ctx, &packet ) < 0 )
			{
				// can't read any more, set to EOF
				status = FMV_EOF;
				if( looping )
				{
					desiredFrame = 0;
					FFMPEGReset();
					hasFrame = false;
					startTime = thisTime;
					if( av_read_frame( fmt_ctx, &packet ) < 0 )
					{
						status = FMV_IDLE;
						return cinData;
					}
					status = FMV_PLAY;
				}
				else
				{
					hasFrame = false;
					status = FMV_IDLE;
					return cinData;
				}
			}
			// Is this a packet from the video stream?
			if( packet.stream_index == video_stream_index )
			{
				// Decode video frame
				if( ( res = avcodec_send_packet( dec_ctx, &packet ) ) != 0 )
				{
					av_strerror( res, error, sizeof( error ) );
					common->Warning( "idCinematic: Failed to send video packet for decoding with error: %s\n", error );
				}
				else
				{
					frameFinished = avcodec_receive_frame( dec_ctx, frame );
					if( frameFinished != 0 && frameFinished != AVERROR( EAGAIN ) )
					{
						av_strerror( frameFinished, error, sizeof( error ) );
						common->Warning( "idCinematic: Failed to receive video frame from decoding with error: %s\n", error );
					}
				}
			}
			//GK:Begin
			else if( cinematicAudio && packet.stream_index == audio_stream_index ) //Check if it found any audio data
			{
				res = avcodec_send_packet( dec_ctx2, &packet );
				if( res != 0 && res != AVERROR( EAGAIN ) )
				{
					av_strerror( res, error, sizeof( error ) );
					common->Warning( "idCinematic: Failed to send audio packet for decoding with error: %s\n", error );
				}
				//SRS - Separate frame finisher for audio since there can be multiple audio frames per video frame (e.g. at bik startup)
				int frameFinished1 = 0;
				while( frameFinished1 == 0 )
				{
					if( ( frameFinished1 = avcodec_receive_frame( dec_ctx2, frame3 ) ) != 0 )
					{
						if( frameFinished1 != AVERROR( EAGAIN ) )
						{
							av_strerror( frameFinished1, error, sizeof( error ) );
							common->Warning( "idCinematic: Failed to receive audio frame from decoding with error: %s\n", error );
						}
					}
					// SRS - Allocate audio buffer, convert to packed format, save in queue, and play synced audio for desired frame
					else
					{
						// SRS - Since destination sample format is packed (non-planar), returned bufflinesize equals num_bytes
#if	LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(59,37,100)
						res = av_samples_alloc( &audioBuffer, &num_bytes, frame3->ch_layout.nb_channels, frame3->nb_samples, dst_smp, 0 );
#else
						res = av_samples_alloc( &audioBuffer, &num_bytes, frame3->channels, frame3->nb_samples, dst_smp, 0 );
#endif
						if( res < 0 || res != num_bytes )
						{
							common->Warning( "idCinematic: Failed to allocate audio buffer with result: %d\n", res );
						}
						if( hasplanar )
						{
							// SRS - Convert from planar to packed format keeping sample count the same
							res = swr_convert( swr_ctx, &audioBuffer, frame3->nb_samples, ( const uint8_t** )frame3->extended_data, frame3->nb_samples );
							if( res < 0 || res != frame3->nb_samples )
							{
								common->Warning( "idCinematic: Failed to convert planar audio data to packed format with result: %d\n", res );
							}
						}
						else
						{
							// SRS - Since audio is already in packed format, just copy into audio buffer
							if( num_bytes > 0 )
							{
								memcpy( audioBuffer, frame3->extended_data[0], num_bytes );
							}
						}

						// SRS - If we have cinematic audio data, save the current frame onto the back of the queue
						if( num_bytes > 0 )
						{
							// SRS - If queue is at max size we have lost a/v sync: drop frame and set ffmpegSyncLost flag
							if( lagBuffer.size() == ( skipLag ? 1 : NUM_LAG_FRAMES ) )
							{
								av_freep( &lagBuffer.front() );
								lagBuffer.pop();
								lagBufSize.pop();

								ffmpegSyncLost = true;
							}

							// SRS - Save the current (new) audio buffer and its size to play during the desired frame
							lagBuffer.push( audioBuffer );
							lagBufSize.push( num_bytes );
						}
						// SRS - Not sure if an audioBuffer can ever be allocated on failure, but check and free just in case
						else if( audioBuffer )
						{
							av_freep( &audioBuffer );
						}
						//common->Printf( "idCinematic: video pts = %7.3f, audio pts = %7.3f, samples = %4d, num_bytes = %5d\n", static_cast<double>( frame->pts ) * av_q2d( dec_ctx->pkt_timebase ), static_cast<double>( frame3->pts ) * av_q2d( dec_ctx2->pkt_timebase ), frame3->nb_samples, num_bytes );
					}
				}
			}
			//GK:End
			// Free the packet that was allocated by av_read_frame
			av_packet_unref( &packet );
		}

		framePos++;
		decodedThisCall++;
		const bool allowTimeBreak = ( cinematicAudio == NULL ) || ( decodedThisCall >= 2 );
		if( decodedThisCall >= MAX_CATCHUP_FRAMES || ( allowTimeBreak && ( Sys_Microseconds() - catchupStartUs ) >= MAX_CATCHUP_US ) )
		{
			break;
		}
	}

	// Drain queued audio outside the packet loop so frames without audio packets still flush synced audio
	if( cinematicAudio != NULL && !lagBuffer.empty() && ( framePos >= desiredFrame || !ffmpegSyncLost ) )
	{
		if( ffmpegSyncLost && framePos >= desiredFrame )
		{
			cinematicAudio->ResetAudio();
			ffmpegSyncLost = false;
		}

		while( !lagBuffer.empty() )
		{
			if( !s_noSound.GetBool() )
			{
				cinematicAudio->PlayAudio( lagBuffer.front(), lagBufSize.front() );
			}
			else
			{
				av_freep( &lagBuffer.front() );
			}

			lagBuffer.pop();
			lagBufSize.pop();
		}
	}

	if( decodedThisCall == 0 )
	{
		if( hasFrame )
		{
			cinData.imageWidth = CIN_WIDTH;
			cinData.imageHeight = CIN_HEIGHT;
			cinData.status = status;
			cinData.image = img;
		}
		return cinData;
	}

	// We have reached the desired frame (or the per-frame catch-up budget)
	// Convert the image from its native format to RGB
	sws_scale( img_convert_ctx, frame->data, frame->linesize, 0, dec_ctx->height, frame2->data, frame2->linesize );
	cinData.imageWidth = CIN_WIDTH;
	cinData.imageHeight = CIN_HEIGHT;
	cinData.status = status;
	img->UploadScratch( image, CIN_WIDTH, CIN_HEIGHT, commandList );
	hasFrame = true;
	lastCatchupFrameCount = tr.frameCount;
	cinData.image = img;

	return cinData;
}
#endif


/*
==============
idCinematicLocal::ImageForTimeBinkDec
==============
*/
#ifdef USE_BINKDEC
cinData_t idCinematicLocal::ImageForTimeBinkDec( int thisTime, nvrhi::ICommandList* commandList )
{
	cinData_t	cinData;
	int16_t*	audioBuffer = NULL;
	uint32_t	num_bytes = 0;

	memset( &cinData, 0, sizeof( cinData ) );
	if( !binkHandle.isValid )
	{
		// RB: .bik requested but not found
		return cinData;
	}

	// SRS - Implement hasFrame so BinkDec startTime is handled the same as with FFMPEG
	if( ( !hasFrame ) || startTime == -1 )
	{
		if( startTime == -1 )
		{
			BinkDecReset();
		}
		startTime = thisTime;
	}

	int desiredFrame = ( ( thisTime - startTime ) * frameRate ) / 1000.0f;
	if( desiredFrame < 0 )
	{
		desiredFrame = 0;
	}

	// SRS - Enable video replay within PDAs
	if( desiredFrame < framePos )
	{
		BinkDecReset();
		hasFrame = false;
		status = FMV_PLAY;
	}
	// SRS end

	if( hasFrame && ( desiredFrame == framePos || ( tr.frameCount > 0 && lastCatchupFrameCount == tr.frameCount && desiredFrame >= framePos ) ) )
	{
		lastCatchupFrameCount = tr.frameCount;
		cinData.imageWidth = CIN_WIDTH;
		cinData.imageHeight = CIN_HEIGHT;
		cinData.status = status;

		cinData.imageY = imgY;
		cinData.imageCr = imgCr;
		cinData.imageCb = imgCb;
		return cinData;
	}

	if( desiredFrame >= numFrames )
	{
		status = FMV_EOF;
		if( looping )
		{
			desiredFrame = 0;
			BinkDecReset();
			hasFrame = false;
			startTime = thisTime;
			status = FMV_PLAY;
		}
		else
		{
			hasFrame = false;
			status = FMV_IDLE;
			return cinData;
		}
	}

	// Seek forward to the nearest keyframe at or before desiredFrame when lagging behind:
	// silent world/GUI monitors seek aggressively (> 1 frame); audio-bearing cinematics only seek on >= ~1 s lag.
	const int seekMinLag = ( cinematicAudio == NULL ) ? 1 : Max( 30, idMath::Ftoi( frameRate ) );
	if( desiredFrame - framePos > seekMinLag )
	{
		const uint32_t nextFrame = Bink_SeekToNearestKeyframe( binkHandle, static_cast<uint32_t>( desiredFrame ) );
		const int seekedPos = static_cast<int>( nextFrame ) - 1;
		if( seekedPos > framePos )
		{
			framePos = seekedPos;
			if( cinematicAudio )
			{
				cinematicAudio->ResetAudio();
			}
		}
	}

	const uint64 catchupStartUs = Sys_Microseconds();
	const int MAX_CATCHUP_FRAMES = 4;
	const uint64 MAX_CATCHUP_US = 2000; // 2.0 ms budget per render frame
	const int audioWindowFrames = Max( 15, idMath::Ftoi( frameRate * 0.75f ) );
	int decodedThisCall = 0;
	while( framePos < desiredFrame )
	{
		const int prevPos = framePos;
		const bool wantAudio = ( cinematicAudio != NULL ) && ( ( desiredFrame - prevPos ) <= audioWindowFrames );
		const int decodedPos = static_cast<int>( Bink_GetNextFrameEx( binkHandle, yuvBuffer, wantAudio ) );
		if( decodedPos <= prevPos || decodedPos >= numFrames )
		{
			// EOF or decoder did not advance -- prevent infinite loop
			break;
		}
		framePos = decodedPos;
		if( wantAudio )
		{
			audioBuffer = ( int16_t* )Mem_Alloc( binkInfo.idealBufferSize, TAG_AUDIO );
			num_bytes = Bink_GetAudioData( binkHandle, trackIndex, audioBuffer );

			// SRS - If we have cinematic audio data, start playing it now
			if( num_bytes > 0 && !s_noSound.GetBool() )
			{
				// SRS - Note that PlayAudio() is responsible for releasing any audio buffers sent to it
				cinematicAudio->PlayAudio( ( uint8_t* )audioBuffer, num_bytes );
			}
			else
			{
				// SRS - Even though we have no audio data to play, still need to free the audio buffer
				Mem_Free( audioBuffer );
			}
			audioBuffer = NULL;
		}
		decodedThisCall++;
		const bool allowTimeBreak = ( cinematicAudio == NULL ) || ( decodedThisCall >= 2 );
		if( decodedThisCall >= MAX_CATCHUP_FRAMES || ( allowTimeBreak && ( Sys_Microseconds() - catchupStartUs ) >= MAX_CATCHUP_US ) )
		{
			break;
		}
	}

	if( decodedThisCall == 0 )
	{
		if( hasFrame )
		{
			cinData.imageWidth = CIN_WIDTH;
			cinData.imageHeight = CIN_HEIGHT;
			cinData.status = status;
			cinData.imageY = imgY;
			cinData.imageCr = imgCr;
			cinData.imageCb = imgCb;
		}
		return cinData;
	}

	cinData.imageWidth = CIN_WIDTH;
	cinData.imageHeight = CIN_HEIGHT;
	cinData.status = status;

	double invAspRat = double( CIN_HEIGHT ) / double( CIN_WIDTH );

	idImage* imgs[ 3 ] = { imgY, imgCb, imgCr }; // that's the order of the channels in yuvBuffer[]
	for( int i = 0; i < 3; ++i )
	{
		// Note: img->UploadScratch() seems to assume 32bit per pixel data, but this is 8bit/pixel
		//       so uploading is a bit more manual here (compared to ffmpeg or RoQ)
		idImage* img = imgs[i];
		int w = yuvBuffer[i].width;
		int h = yuvBuffer[i].height;
		// some videos, including the logo video and the main menu background,
		// seem to have superfluous rows in at least some of the channels,
		// leading to a black or glitchy bar at the bottom of the video.
		// cut that off by reducing the height to the expected height
		if( h > CIN_HEIGHT )
		{
			h = CIN_HEIGHT;
		}
		else if( h < CIN_HEIGHT )
		{
			// the U and V channels have a lower resolution than the Y channel
			// (or the logical video resolution), so use the aspect ratio to
			// calculate the real height
			int hExp = invAspRat * w + 0.5;
			if( h > hExp )
			{
				h = hExp;
			}
		}

#if defined( USE_NVRHI )
		img->UploadScratch( yuvBuffer[i].data, w, h, commandList );
#else
		if( img->GetUploadWidth() != w || img->GetUploadHeight() != h )
		{
			idImageOpts opts = img->GetOpts();
			opts.width = w;
			opts.height = h;
			img->AllocImage( opts, TF_LINEAR, TR_REPEAT );
		}
		img->SubImageUpload( 0, 0, 0, 0, w, h, yuvBuffer[i].data, commandList );
#endif
	}

	hasFrame = true;
	lastCatchupFrameCount = tr.frameCount;
	cinData.imageY = imgY;
	cinData.imageCr = imgCr;
	cinData.imageCb = imgCb;

	return cinData;
}
#endif


//===========================================

/*
==============
idSndWindow::InitFromFile
==============
*/
bool idSndWindow::InitFromFile( const char* qpath, bool looping )
{
	idStr fname = qpath;

	fname.ToLower();
	if( !fname.Icmp( "waveform" ) )
	{
		showWaveform = true;
	}
	else
	{
		showWaveform = false;
	}
	return true;
}

/*
==============
idSndWindow::ImageForTime
==============
*/
cinData_t idSndWindow::ImageForTime( int milliseconds )
{
	return soundSystem->ImageForTime( milliseconds, showWaveform );
}

/*
==============
idSndWindow::AnimationLength
==============
*/
int idSndWindow::AnimationLength()
{
	return -1;
}
