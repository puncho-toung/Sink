/*
===========================================================================
Sink Render Bridge (SRB) - Engine-Side Bridge Host Server
Drives Sink's exact headless unified Vulkan renderer over Named Pipe + SHM.
===========================================================================
*/
#include "precompiled.h"
#pragma hdrstop

#include "BridgeHost.h"
#include "BridgeFxRunner.h"
#include "sink_bridge_protocol.h"

#include "../renderer/RenderCommon.h"
#include "../renderer/Model_local.h"
#include "../renderer/SpawnArgParsers.h"
#include "../renderer/Emitter.h"
#include "../renderer/FxVolume.h"
#include "../renderer/MediaVolume.h"
#include "../sys/DeviceManager.h"
#include "../framework/DeclEntityDef.h"
#if !defined( DMAP )
#include "../d3xp/anim/Anim.h"
#endif

#include <cmath>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <string>

#if defined( _WIN32 )
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

extern DeviceManager* deviceManager;
extern void R_SetNewMode( const bool fullInit );

namespace
{

static bool IsBlockedBridgeCVar( const char* name )
{
	if( name == NULL || name[0] == '\0' )
	{
		return true;
	}
	return idStr::Icmp( name, "r_fullscreen" ) == 0
		|| idStr::Icmp( name, "r_vidMode" ) == 0
		|| idStr::Icmp( name, "r_screenFraction" ) == 0
		|| idStr::Icmp( name, "r_swapInterval" ) == 0
		|| idStr::Icmp( name, "r_windowWidth" ) == 0
		|| idStr::Icmp( name, "r_windowHeight" ) == 0
		|| idStr::Icmp( name, "r_customWidth" ) == 0
		|| idStr::Icmp( name, "r_customHeight" ) == 0;
}

static const char* kBridgePredefLightStyles[12] =
{
	"m",
	"mmnmmommommnonmmonqnmmo",
	"abcdefghijklmnopqrstuvwxyzyxwvutsrqponmlkjihgfedcba",
	"mmmmmaaaaammmmmaaaaaabcdefgabcdefg",
	"mamamamamama",
	"jklmnopqrstuvwxyzyxwvutsrqponmlkj",
	"nmonqnmomnmomomno",
	"mmmaaaabcdefgmmmmaaaammmaamm",
	"mmmaaammmaaammmabcdefaaaammmmabcdefmmmaaaa",
	"aaaaaaaazzzzzzzz",
	"mmamammmmammamamaaamammma",
	"abcdefghijklmnopqrrqponmlkjihgfedcba"
};

static idBounds ComputeWorldBounds( const idBounds& localBounds, const idVec3& origin, const idMat3& axis )
{
	idBounds wb;
	wb.Clear();
	if( !localBounds.IsCleared() )
	{
		wb.FromTransformedBounds( localBounds, origin, axis );
	}
	return wb;
}

static declType_t MapSrbDeclType( uint32_t t )
{
	switch( t )
	{
		case SRB_DECL_MATERIAL:  return DECL_MATERIAL;
		case SRB_DECL_FX:        return DECL_FX;
		case SRB_DECL_PARTICLE:  return DECL_PARTICLE;
		case SRB_DECL_SKIN:      return DECL_SKIN;
		case SRB_DECL_ENTITYDEF: return DECL_ENTITYDEF;
		default:                 return DECL_MAX_TYPES;
	}
}

static idStr StripExtensionLower( const char* name )
{
	idStr s = name ? name : "";
	s.BackSlashesToSlashes();
	static const char* const imageFormats[] = { ".tga", ".jpg", ".png", ".exr", ".hdr" };
	for( const char* ext : imageFormats )
	{
		const int extLen = idStr::Length( ext );
		for( int pos = 0; pos + extLen <= s.Length(); )
		{
			if( idStr::Icmpn( s.c_str() + pos, ext, extLen ) == 0 )
			{
				const idStr tail = s.c_str() + pos + extLen;
				s.CapLength( pos );
				s += tail;
			}
			else
			{
				++pos;
			}
		}
	}
	s.ToLower();
	return s;
}

static idStr GetImageAlias( const idStr& needle )
{
	if( needle == "_white" )
	{
		return "guis/assets/white";
	}
	if( needle == "guis/assets/white" )
	{
		return "_white";
	}
	if( needle == "_black" )
	{
		return "textures/black";
	}
	if( needle == "textures/black" )
	{
		return "_black";
	}
	return "";
}

static bool IsSpecularRmaoUsage( const idImage* img )
{
	if( img == NULL )
	{
		return false;
	}
	const textureUsage_t u = img->GetUsage();
	return u == TD_SPECULAR || u == TD_SPECULAR_PBR_RMAO;
}

static bool GetSpecularRmaoPair( const idStr& needle, idStr& outRmaoKey, idStr& outSKey )
{
	if( needle.Find( '(' ) >= 0 )
	{
		return false;
	}
	idStr stem = needle;
	if( stem.IStripTrailingOnce( "_s" ) && !stem.IsEmpty() && stem[stem.Length() - 1] != '/' )
	{
		outRmaoKey = stem;
		outRmaoKey += "_rmao";
		outSKey = needle;
		return true;
	}
	stem = needle;
	if( stem.IStripTrailingOnce( "_rmao" ) && !stem.IsEmpty() && stem[stem.Length() - 1] != '/' )
	{
		outRmaoKey = needle;
		outSKey = stem;
		outSKey += "_s";
		return true;
	}
	return false;
}

struct LiveImageOverrideEntry
{
	int width = 0;
	int height = 0;
	uint64_t generation = 0;
	uint64_t lruSeq = 0;
	std::vector<byte> rgba8;
};

struct BridgeMeshEntry
{
	idRenderModelStatic* model = NULL;
	qhandle_t            entityHandle = -1;
	renderEntity_t       entityParms;
	idBounds             worldBounds;
	size_t               staticBytes = 0;
};

struct BridgeAttachedEntity
{
	qhandle_t      handle = -1;
	renderEntity_t entityParms;
	idJointMat*    defaultJoints = NULL;
	int            numDefaultJoints = 0;
};

struct BridgeObjectEntry
{
	uint32_t                          kind = 0;
	qhandle_t                         handle = -1; // entity/light/fxVol/media/envprobe
	qhandle_t                         auxEntityHandle = -1; // Lamp fixture model for SRB_OBJ_LIGHT
	renderEntity_t                    entityParms;
	idJointMat*                       defaultJoints = NULL;
	int                               numDefaultJoints = 0;
	std::vector<BridgeAttachedEntity> attachments;
	renderLight_t                     lightParms;
	idVec3                            lightBaseColor = idVec3( 1.0f, 1.0f, 1.0f );
	idVec3                            lightBaseRadius = idVec3( 300.0f, 300.0f, 300.0f );
	int                               lightStyle = -1;
	int                               lightStyleFrameTimeMs = 100;
	idStr                             lightStyleStr;
	renderFxVolume_t                  fxVolParms;
	renderMedia_t                     mediaParms;
	renderEnvironmentProbe_t          envProbeParms;
	idBridgeFxInstance*               fxRunner = NULL;
	idBounds                          worldBounds;
	// Decal / splat parameters for batched RefreshWorldDecals
	bool                              hasDecal = false;
	bool                              isFuncDecal = false;
	idStr                             decalMaterial;
	idVec3                            decalOrigin = vec3_origin;
	idMat3                            decalAxis = mat3_identity;
	idVec3                            decalTarget = vec3_origin;
	bool                              hasDecalTarget = false;
	float                             decalSizeX = 128.0f;
	float                             decalSizeY = 128.0f;
	float                             decalDepth = 128.0f;
	float                             decalFade = 64.0f;
	float                             decalAngle = 0.0f;
	bool                              decalParallel = true;
};

struct RetiredModel
{
	idRenderModelStatic* model = NULL;
	uint64_t             retireFrame = 0;
};

struct DeclBackup
{
	declType_t  type = DECL_MATERIAL;
	idStr       name;
	idStr       originalText;
};

class BridgeServer
{
public:
	BridgeServer()
		: renderWorld( NULL )
		, width( 1280 )
		, height( 720 )
		, frameSeq( 0 )
		, shmGeneration( 0 )
		, shmSlot( 0 )
		, shmTotalBytes( 0 )
		, shmBase( NULL )
		, worldBoundsDirty( true )
		, maxVisDistScale( 1.0f )
		, minVisPixelsScale( 1.0f )
		, lastLightTickMs( -1 )
		, deadStaticBytes( 0 )
	{
#if defined(_WIN32)
		pipe = INVALID_HANDLE_VALUE;
		shmHandle = NULL;
#endif
	}

	~BridgeServer()
	{
		Shutdown();
	}

	void Run( const char* pipeName )
	{
#if !defined(_WIN32)
		( void )pipeName;
		return;
#else
		if( pipeName == NULL || pipeName[0] == '\0' )
		{
			fprintf( stderr, "[SinkRenderBridge] Missing pipe name\n" );
			return;
		}
		if( !ConnectPipe( pipeName ) )
		{
			fprintf( stderr, "[SinkRenderBridge] Failed to connect to pipe: %s\n", pipeName );
			return;
		}

		width  = ( uint32_t )Max( 16, renderSystem->GetWidth() );
		height = ( uint32_t )Max( 16, renderSystem->GetHeight() );
		uploadCmdList = deviceManager->GetDevice()->createCommandList();

		renderWorld = renderSystem->AllocRenderWorld();
		renderWorld->InitForExternalBridge( "default", idBounds() );

		bool running = true;
		while( running )
		{
			srb_msg_header_t hdr;
			if( !PipeReadAll( &hdr, sizeof( hdr ) ) )
			{
				break;
			}
			if( hdr.magic != SRB_WIRE_MAGIC || hdr.version != SRB_WIRE_VERSION || hdr.payload_bytes > SRB_MAX_PAYLOAD_BYTES )
			{
				SendError( hdr.seq, SRB_ERR_VERSION_MISMATCH, "Protocol header mismatch" );
				break;
			}

			payloadBuf.resize( hdr.payload_bytes );
			if( hdr.payload_bytes > 0 && !PipeReadAll( payloadBuf.data(), hdr.payload_bytes ) )
			{
				break;
			}

			try
			{
				switch( hdr.opcode )
				{
					case SRB_OP_HELLO:          HandleHello( hdr ); break;
					case SRB_OP_RESIZE:         HandleResize( hdr ); break;
					case SRB_OP_WORLD_CLEAR:    HandleWorldClear( hdr ); break;
					case SRB_OP_WORLDSPAWN_SET: HandleWorldspawnSet( hdr ); break;
					case SRB_OP_MESH_UPSERT:    HandleMeshUpsert( hdr ); break;
					case SRB_OP_MESH_DESTROY:   HandleMeshDestroy( hdr ); break;
					case SRB_OP_OBJECT_UPSERT:  HandleObjectUpsert( hdr ); break;
					case SRB_OP_OBJECT_DESTROY: HandleObjectDestroy( hdr ); break;
					case SRB_OP_FX_TRIGGER:     HandleFxTrigger( hdr ); break;
					case SRB_OP_FX_VOL_LIVE:    HandleFxVolLive( hdr ); break;
					case SRB_OP_CVAR_SET:       HandleCvarSet( hdr ); break;
					case SRB_OP_CVAR_GET:       HandleCvarGet( hdr ); break;
					case SRB_OP_RELOAD_DECL:    HandleReloadDecl( hdr ); break;
					case SRB_OP_OVERRIDE_DECL:  HandleOverrideDecl( hdr ); break;
					case SRB_OP_RELOAD_IMAGE:   HandleReloadImage( hdr ); break;
					case SRB_OP_OVERRIDE_IMAGE: HandleOverrideImage( hdr ); break;
					case SRB_OP_RENDER_FRAME:   HandleRenderFrame( hdr ); break;
					case SRB_OP_SHUTDOWN:
						SendOk( hdr.seq );
						running = false;
						break;
					default:
						SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Unknown bridge opcode" );
						break;
				}
			}
			catch( idException& ex )
			{
				// Recover cleanly without terminating the bridge process: clear dangling stack capture ptr,
				// cancel any in-flight static load, reset render crop, and replace any potentially open cmdList.
				backEnd.SetBridgeFrameCapture( nullptr );
				vertexCache.CancelStaticLoad();
				tr.currentRenderCrop = 0;
				WaitGpuIdle();
				if( deviceManager != nullptr && deviceManager->GetDevice() != nullptr )
				{
					uploadCmdList = deviceManager->GetDevice()->createCommandList();
				}
				SendError( hdr.seq, SRB_ERR_INTERNAL, ex.GetError() );
			}
			if( payloadBuf.capacity() > ( 16ULL << 20 ) )
			{
				std::vector<uint8_t>().swap( payloadBuf );
			}
		}

		Shutdown();
#endif
	}

private:
#if defined(_WIN32)
	bool ConnectPipe( const char* pipeName )
	{
		wchar_t wname[256];
		if( MultiByteToWideChar( CP_UTF8, 0, pipeName, -1, wname, 256 ) <= 0 )
		{
			return false;
		}
		for( int attempt = 0; attempt < 200; ++attempt )
		{
			pipe = CreateFileW( wname, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL );
			if( pipe != INVALID_HANDLE_VALUE )
			{
				DWORD mode = PIPE_READMODE_BYTE;
				SetNamedPipeHandleState( pipe, &mode, NULL, NULL );
				return true;
			}
			const DWORD err = GetLastError();
			if( err == ERROR_PIPE_BUSY )
			{
				WaitNamedPipeW( wname, 100 );
			}
			else
			{
				Sleep( 25 );
			}
		}
		return false;
	}

	bool PipeReadAll( void* dst, size_t len )
	{
		uint8_t* p = ( uint8_t* )dst;
		size_t rem = len;
		while( rem > 0 )
		{
			DWORD chunk = ( rem > 0x40000000u ) ? 0x40000000u : ( DWORD )rem;
			DWORD nread = 0;
			if( !ReadFile( pipe, p, chunk, &nread, NULL ) || nread == 0 )
			{
				return false;
			}
			p += nread;
			rem -= nread;
		}
		return true;
	}

	bool PipeWriteAll( const void* src, size_t len )
	{
		const uint8_t* p = ( const uint8_t* )src;
		size_t rem = len;
		while( rem > 0 )
		{
			DWORD chunk = ( rem > 0x40000000u ) ? 0x40000000u : ( DWORD )rem;
			DWORD written = 0;
			if( !WriteFile( pipe, p, chunk, &written, NULL ) || written == 0 )
			{
				return false;
			}
			p += written;
			rem -= written;
		}
		return true;
	}

	void SendReply( uint64_t seq, uint32_t opcode, const void* data, uint32_t bytes )
	{
		srb_msg_header_t hdr;
		hdr.magic         = SRB_WIRE_MAGIC;
		hdr.version       = SRB_WIRE_VERSION;
		hdr.opcode        = opcode;
		hdr.payload_bytes = bytes;
		hdr.seq           = seq;
		PipeWriteAll( &hdr, sizeof( hdr ) );
		if( bytes > 0 && data != NULL )
		{
			PipeWriteAll( data, bytes );
		}
	}

	void SendOk( uint64_t seq )
	{
		SendReply( seq, SRB_OP_REPLY_OK, NULL, 0 );
	}

	void SendError( uint64_t seq, int32_t code, const char* msg )
	{
		const char* text = msg ? msg : "Bridge error";
		const uint32_t mlen = ( uint32_t )strlen( text );
		std::vector<uint8_t> buf( sizeof( srb_wire_error_reply_t ) + mlen );
		srb_wire_error_reply_t er;
		er.code = code;
		er.msg_len = mlen;
		memcpy( buf.data(), &er, sizeof( er ) );
		if( mlen )
		{
			memcpy( buf.data() + sizeof( er ), text, mlen );
		}
		SendReply( seq, SRB_OP_REPLY_ERROR, buf.data(), ( uint32_t )buf.size() );
	}

	void DestroyShm()
	{
		if( shmBase )
		{
			UnmapViewOfFile( shmBase );
			shmBase = NULL;
		}
		if( shmHandle )
		{
			CloseHandle( shmHandle );
			shmHandle = NULL;
		}
		shmTotalBytes = 0;
	}

	bool EnsureShmAndStaging( uint32_t w, uint32_t h )
	{
		const uint64_t colorBytes = ( uint64_t )w * ( uint64_t )h * 4ull;
		const uint64_t depthBytes = ( uint64_t )w * ( uint64_t )h * 4ull;
		const uint64_t slotBytes  = colorBytes + depthBytes;
		const uint64_t needed     = slotBytes * SRB_SHM_NUM_SLOTS;

		if( shmBase == NULL || shmTotalBytes < needed || !colorStaging || !depthStaging
			|| colorStaging->getDesc().width != w || colorStaging->getDesc().height != h )
		{
			DestroyShm();
			++shmGeneration;

			const DWORD pid = GetCurrentProcessId();
			idStr::snPrintf( shmName, sizeof( shmName ), "Local\\srb_fb_%lu_%u", ( unsigned long )pid, shmGeneration );
			wchar_t wshm[256];
			MultiByteToWideChar( CP_UTF8, 0, shmName, -1, wshm, 256 );

			const DWORD hi = ( DWORD )( needed >> 32 );
			const DWORD lo = ( DWORD )( needed & 0xFFFFFFFFull );
			shmHandle = CreateFileMappingW( INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, hi, lo, wshm );
			if( !shmHandle )
			{
				return false;
			}
			shmBase = ( uint8_t* )MapViewOfFile( shmHandle, FILE_MAP_ALL_ACCESS, 0, 0, ( SIZE_T )needed );
			if( !shmBase )
			{
				DestroyShm();
				return false;
			}
			shmTotalBytes = needed;

			nvrhi::IDevice* dev = deviceManager->GetDevice();
			nvrhi::TextureDesc cd;
			cd.width = w;
			cd.height = h;
			cd.format = nvrhi::Format::RGBA8_UNORM;
			cd.debugName = "SRB_ColorStaging";
			colorStaging = dev->createStagingTexture( cd, nvrhi::CpuAccessMode::Read );

			nvrhi::TextureDesc dd;
			dd.width = w;
			dd.height = h;
			dd.format = nvrhi::Format::R32_FLOAT;
			dd.debugName = "SRB_DepthStaging";
			depthStaging = dev->createStagingTexture( dd, nvrhi::CpuAccessMode::Read );
		}
		return colorStaging != nullptr && depthStaging != nullptr && shmBase != NULL;
	}
#endif

	void WaitGpuIdle()
	{
		if( deviceManager != nullptr && deviceManager->GetDevice() != nullptr )
		{
			nvrhi::IDevice* dev = deviceManager->GetDevice();
			dev->waitForIdle();
			dev->runGarbageCollection();
		}
	}

	void DrainRetiredModels( bool drainAll )
	{
		size_t writeIdx = 0;
		for( size_t i = 0; i < retiredModels.size(); ++i )
		{
			if( drainAll || frameSeq >= retiredModels[i].retireFrame + NUM_FRAME_DATA )
			{
				if( retiredModels[i].model != NULL )
				{
					retiredModels[i].model->FreeVertexCache();
					delete retiredModels[i].model;
				}
			}
			else
			{
				if( writeIdx != i )
				{
					retiredModels[writeIdx] = retiredModels[i];
				}
				++writeIdx;
			}
		}
		retiredModels.resize( writeIdx );
	}

	void UploadBridgeMeshStaticBuffers( idRenderModelStatic* model )
	{
		if( model == NULL )
		{
			return;
		}
		if( !uploadCmdList )
		{
			uploadCmdList = deviceManager->GetDevice()->createCommandList();
		}
		vertexCache.BeginStaticSlice();
		uploadCmdList->open();
		for( int j = 0; j < model->NumSurfaces(); ++j )
		{
			const modelSurface_t* ms = model->Surface( j );
			if( ms != NULL && ms->geometry != NULL && ms->geometry->numVerts > 0 && ms->geometry->numIndexes > 0 )
			{
				R_CreateStaticBuffersForTri( *ms->geometry, uploadCmdList );
			}
		}
		uploadCmdList->close();
		deviceManager->GetDevice()->executeCommandList( uploadCmdList );
		vertexCache.EndStaticSlice();
	}

	void EnsureSharedModelStaticBuffers( idRenderModel* model )
	{
		if( model == NULL || model->IsDynamicModel() == DM_CONTINUOUS )
		{
			return;
		}
		if( uploadedSharedModels.find( model ) != uploadedSharedModels.end() )
		{
			return;
		}
		if( !uploadCmdList )
		{
			uploadCmdList = deviceManager->GetDevice()->createCommandList();
		}
		vertexCache.BeginStaticSlice();
		uploadCmdList->open();
		model->CreateBuffers( uploadCmdList );
		if( model->IsLoaded() )
		{
			for( int j = 0; j < model->NumSurfaces(); ++j )
			{
				const modelSurface_t* ms = model->Surface( j );
				if( ms != NULL && ms->geometry != NULL && ms->geometry->numVerts > 0 && ms->geometry->numIndexes > 0 )
				{
					R_CreateStaticBuffersForTri( *ms->geometry, uploadCmdList );
				}
			}
		}
		uploadCmdList->close();
		deviceManager->GetDevice()->executeCommandList( uploadCmdList );
		vertexCache.EndStaticSlice();
		uploadedSharedModels.insert( model );
	}

	static void PrepareModelStaticCallback( idRenderModel* model, void* user )
	{
		if( user != NULL )
		{
			static_cast<BridgeServer*>( user )->EnsureSharedModelStaticBuffers( model );
		}
	}

	void MaybeCompactStaticVertexCache()
	{
		const int64 usedV = vertexCache.StaticUsedBytes( CACHE_VERTEX );
		const int64 usedI = vertexCache.StaticUsedBytes( CACHE_INDEX );
		const int64 capV  = vertexCache.StaticCapBytes( CACHE_VERTEX );
		const int64 capI  = vertexCache.StaticCapBytes( CACHE_INDEX );
		const bool nearCap = ( usedV > ( capV * 3 ) / 4 ) || ( usedI > ( capI * 3 ) / 4 );
		const bool overSoftLimit = ( usedV > capV / 2 ) || ( usedI > capI / 2 ) || ( usedV + usedI > ( 192LL << 20 ) );
		const bool needCompact = ( nearCap && deadStaticBytes > 0 ) || ( overSoftLimit && deadStaticBytes >= ( 16ULL << 20 ) );
		if( !needCompact )
		{
			return;
		}

		WaitGpuIdle();
		DrainRetiredModels( true );

		for( auto& kv : meshes )
		{
			if( kv.second.model != NULL )
			{
				kv.second.model->FreeVertexCache();
			}
		}
		for( idRenderModel* m : uploadedSharedModels )
		{
			if( m != NULL )
			{
				m->FreeVertexCache();
			}
		}
		uploadedSharedModels.clear();

		vertexCache.FreeStaticData();
		deadStaticBytes = 0;

		vertexCache.BeginStaticSlice();
		uploadCmdList->open();
		for( auto& kv : meshes )
		{
			if( kv.second.model != NULL )
			{
				for( int j = 0; j < kv.second.model->NumSurfaces(); ++j )
				{
					const modelSurface_t* ms = kv.second.model->Surface( j );
					if( ms != NULL && ms->geometry != NULL && ms->geometry->numVerts > 0 && ms->geometry->numIndexes > 0 )
					{
						R_CreateStaticBuffersForTri( *ms->geometry, uploadCmdList );
					}
				}
			}
		}
		auto uploadModelIfNeeded = [&]( idRenderModel* m )
		{
			if( m != NULL && m->IsDynamicModel() != DM_CONTINUOUS && uploadedSharedModels.find( m ) == uploadedSharedModels.end() )
			{
				m->CreateBuffers( uploadCmdList );
				if( m->IsLoaded() )
				{
					for( int j = 0; j < m->NumSurfaces(); ++j )
					{
						const modelSurface_t* ms = m->Surface( j );
						if( ms != NULL && ms->geometry != NULL && ms->geometry->numVerts > 0 && ms->geometry->numIndexes > 0 )
						{
							R_CreateStaticBuffersForTri( *ms->geometry, uploadCmdList );
						}
					}
				}
				uploadedSharedModels.insert( m );
			}
		};
		for( auto& kv : objects )
		{
			uploadModelIfNeeded( kv.second.entityParms.hModel );
			for( auto& att : kv.second.attachments )
			{
				uploadModelIfNeeded( att.entityParms.hModel );
			}
		}
		uploadCmdList->close();
		deviceManager->GetDevice()->executeCommandList( uploadCmdList );
		vertexCache.EndStaticSlice();

		// Re-arm active FX runners so any FX-owned shared models re-upload static caches via PrepareModelStaticCallback
		const int curTimeMs = ( lastLightTickMs >= 0 ) ? lastLightTickMs : 0;
		for( auto& kv : objects )
		{
			if( kv.second.fxRunner != NULL )
			{
				kv.second.fxRunner->OnDeclReloaded( NULL, curTimeMs );
			}
		}
		if( renderWorld != NULL )
		{
			renderWorld->RegenerateWorld();
		}
		R_SsrRtRequestWorldFlush();
	}

	void ClearSceneObjects()
	{
		WaitGpuIdle();
		for( auto& kv : meshes )
		{
			if( kv.second.entityHandle != -1 && renderWorld != NULL )
			{
				renderWorld->FreeEntityDef( kv.second.entityHandle );
			}
			if( kv.second.model != NULL )
			{
				backEnd.SsrRtInvalidateModel( kv.second.model->ssrRtModelId.load( std::memory_order_relaxed ), kv.second.model->ssrRtGeomGen );
				kv.second.model->ssrRtGeomGen++;
				kv.second.model->FreeVertexCache();
				delete kv.second.model;
			}
		}
		meshes.clear();

		for( auto& kv : objects )
		{
			FreeObjectEntry( kv.second );
		}
		objects.clear();
		DrainRetiredModels( true );
		worldBoundsDirty = true;
	}

	void FreeAttachments( BridgeObjectEntry& entry )
	{
		for( auto& att : entry.attachments )
		{
			if( renderWorld != NULL && att.handle != -1 )
			{
				renderWorld->FreeEntityDef( att.handle );
				att.handle = -1;
			}
			if( att.defaultJoints != NULL )
			{
				Mem_Free16( att.defaultJoints );
				att.defaultJoints = NULL;
				att.numDefaultJoints = 0;
			}
		}
		entry.attachments.clear();
	}

	void FreeObjectEntry( BridgeObjectEntry& entry )
	{
		if( entry.fxRunner != NULL )
		{
			delete entry.fxRunner;
			entry.fxRunner = NULL;
		}
		FreeAttachments( entry );
		if( renderWorld != NULL && entry.auxEntityHandle != -1 )
		{
			renderWorld->FreeEntityDef( entry.auxEntityHandle );
			entry.auxEntityHandle = -1;
		}
		if( renderWorld != NULL && entry.handle != -1 )
		{
			switch( entry.kind )
			{
				case SRB_OBJ_ENTITY:    renderWorld->FreeEntityDef( entry.handle ); break;
				case SRB_OBJ_LIGHT:     renderWorld->FreeLightDef( entry.handle ); break;
				case SRB_OBJ_FX_VOLUME: renderWorld->FreeFxVolumeDef( entry.handle ); break;
				case SRB_OBJ_MEDIA_VOL: renderWorld->FreeMediaDef( entry.handle ); break;
				case SRB_OBJ_ENV_PROBE: renderWorld->FreeEnvprobeDef( entry.handle ); break;
				default: break;
			}
		}
		entry.handle = -1;
		if( entry.defaultJoints != NULL )
		{
			Mem_Free16( entry.defaultJoints );
			entry.defaultJoints = NULL;
			entry.numDefaultJoints = 0;
		}
		if( entry.hasDecal )
		{
			entry.hasDecal = false;
			decalsDirty = true;
		}
		entry.entityParms.hModel = NULL;
	}

	static bool ParseWireDict( const uint8_t* ptr, size_t len, uint32_t numPairs, idDict& outDict )
	{
		outDict.Clear();
		size_t off = 0;
		for( uint32_t i = 0; i < numPairs; ++i )
		{
			if( off + 8 > len ) return false;
			uint32_t klen = 0, vlen = 0;
			memcpy( &klen, ptr + off, 4 ); off += 4;
			memcpy( &vlen, ptr + off, 4 ); off += 4;
			if( off + klen + vlen > len ) return false;
			std::string key( ( const char* )( ptr + off ), klen ); off += klen;
			std::string val( ( const char* )( ptr + off ), vlen ); off += vlen;
			outDict.Set( key.c_str(), val.c_str() );
		}
		return true;
	}

	void HandleHello( const srb_msg_header_t& hdr )
	{
		if( hdr.payload_bytes < sizeof( srb_wire_hello_req_t ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid HELLO payload" );
			return;
		}
		srb_wire_hello_req_t req;
		memcpy( &req, payloadBuf.data(), sizeof( req ) );
		if( req.api_version != SRB_API_VERSION )
		{
			SendError( hdr.seq, SRB_ERR_VERSION_MISMATCH, "SRB API version mismatch" );
			return;
		}
		const uint32_t reqW = Max( 16u, req.width );
		const uint32_t reqH = Max( 16u, req.height );
		if( reqW != width || reqH != height )
		{
			DoResize( reqW, reqH );
		}

		srb_wire_hello_ack_t ack;
		memset( &ack, 0, sizeof( ack ) );
		ack.api_version  = SRB_API_VERSION;
		ack.capabilities = SRB_CAP_SHM_READBACK | SRB_CAP_DEPTH_R32F | SRB_CAP_REVERSED_Z | SRB_CAP_FX_VOLUMES | SRB_CAP_MEDIA_VOLUMES;
		if( deviceManager != nullptr && deviceManager->GetDevice() != nullptr
			&& deviceManager->GetDevice()->queryFeatureSupport( nvrhi::Feature::RayQuery ) )
		{
			ack.capabilities |= SRB_CAP_RT_SSR;
		}
		ack.width      = width;
		ack.height     = height;
		ack.reversed_z = ID_REVERSED_Z ? 1u : 0u;
		ack.top_down   = 1u;
		const char* gpuStr = ( deviceManager != nullptr && deviceManager->GetRendererString() != nullptr )
			? deviceManager->GetRendererString() : "Sink Vulkan";
		idStr::Copynz( ack.gpu_name, gpuStr, sizeof( ack.gpu_name ) );
		SendReply( hdr.seq, SRB_OP_REPLY_HELLO, &ack, sizeof( ack ) );
	}

	void DoResize( uint32_t newW, uint32_t newH )
	{
		const uint32_t maxDim = ( uint32_t )Min( 8192, ( glConfig.maxTextureSize2D > 0 ) ? glConfig.maxTextureSize2D : 8192 );
		newW = idMath::ClampInt( 16, ( int )maxDim, ( int )newW );
		newH = idMath::ClampInt( 16, ( int )maxDim, ( int )newH );
		if( newW == width && newH == height )
		{
			return;
		}
		WaitGpuIdle();
		cvarSystem->SetCVarInteger( "r_windowWidth", ( int )newW );
		cvarSystem->SetCVarInteger( "r_windowHeight", ( int )newH );
		R_SetNewMode( false );
		WaitGpuIdle();
		width  = ( uint32_t )Max( 16, renderSystem->GetWidth() );
		height = ( uint32_t )Max( 16, renderSystem->GetHeight() );
		colorStaging = nullptr;
		depthStaging = nullptr;
	}

	void HandleResize( const srb_msg_header_t& hdr )
	{
		if( hdr.payload_bytes < sizeof( srb_wire_resize_req_t ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid RESIZE payload" );
			return;
		}
		srb_wire_resize_req_t req;
		memcpy( &req, payloadBuf.data(), sizeof( req ) );
		DoResize( req.width, req.height );
		SendOk( hdr.seq );
	}

	void HandleWorldClear( const srb_msg_header_t& hdr )
	{
		std::string name( ( const char* )payloadBuf.data(), payloadBuf.size() );
		ClearSceneObjects();
		decalsDirty = false;
		if( renderWorld != NULL )
		{
			renderWorld->InitForExternalBridge( name.c_str(), idBounds() );
		}
		MaybeCompactStaticVertexCache();
		SendOk( hdr.seq );
	}

	void HandleWorldspawnSet( const srb_msg_header_t& hdr )
	{
		if( hdr.payload_bytes < sizeof( uint32_t ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid WORLDSPAWN payload" );
			return;
		}
		uint32_t numPairs = 0;
		memcpy( &numPairs, payloadBuf.data(), sizeof( numPairs ) );
		idDict dict;
		if( !ParseWireDict( payloadBuf.data() + sizeof( numPairs ), hdr.payload_bytes - sizeof( numPairs ), numPairs, dict ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Malformed WORLDSPAWN dict" );
			return;
		}
		const char* srbMapName = dict.GetString( "_srb_map_name", "" );
		if( srbMapName[0] != '\0' && renderWorld != NULL )
		{
			renderWorld->SetExternalBridgeMapName( srbMapName );
		}
		maxVisDistScale = dict.GetFloat( "maxVisDistScale", "1" );
		minVisPixelsScale = dict.GetFloat( "minVisPixelsScale", "1" );
		R_VolumetricFogMapKeys( dict );
		SendOk( hdr.seq );
	}

	void HandleMeshUpsert( const srb_msg_header_t& hdr )
	{
		if( hdr.payload_bytes < sizeof( srb_wire_mesh_upsert_hdr_t ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid MESH_UPSERT header" );
			return;
		}
		srb_wire_mesh_upsert_hdr_t mh;
		memcpy( &mh, payloadBuf.data(), sizeof( mh ) );
		size_t off = sizeof( mh );

		std::unique_ptr<idRenderModelStatic> newModel( static_cast<idRenderModelStatic*>( renderModelManager->AllocModel() ) );
		newModel->InitEmpty( va( "_srb_mesh_%llu_%llu", ( unsigned long long )mh.handle, ( unsigned long long )frameSeq ) );

		// Open one upload command list if any texel-UV material needs deferred image dimensions
		bool openedTexelCmd = false;
		size_t totalStaticBytes = 0;

		for( uint32_t s = 0; s < mh.num_surfs; ++s )
		{
			if( off + sizeof( srb_wire_surf_hdr_t ) > hdr.payload_bytes )
			{
				if( openedTexelCmd )
				{
					uploadCmdList->close();
					deviceManager->GetDevice()->executeCommandList( uploadCmdList );
					openedTexelCmd = false;
				}
				SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Truncated surface header" );
				return;
			}
			srb_wire_surf_hdr_t sh;
			memcpy( &sh, payloadBuf.data() + off, sizeof( sh ) );
			off += sizeof( sh );

			const size_t vertBytes = ( size_t )sh.num_verts * sizeof( srb_vertex_t );
			const size_t idxBytes  = ( size_t )sh.num_indices * sizeof( uint32_t );
			if( off + sh.material_len + vertBytes + idxBytes > hdr.payload_bytes )
			{
				if( openedTexelCmd )
				{
					uploadCmdList->close();
					deviceManager->GetDevice()->executeCommandList( uploadCmdList );
					openedTexelCmd = false;
				}
				SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Truncated surface data" );
				return;
			}

			std::string matName( ( const char* )( payloadBuf.data() + off ), sh.material_len );
			off += sh.material_len;
			const srb_vertex_t* verts = ( const srb_vertex_t* )( payloadBuf.data() + off );
			off += vertBytes;
			const uint32_t* indices = ( const uint32_t* )( payloadBuf.data() + off );
			off += idxBytes;

			if( sh.num_verts == 0 || sh.num_indices < 3 )
			{
				continue;
			}

			const idMaterial* mat = declManager->FindMaterial( matName.empty() ? "_default" : matName.c_str() );
			if( mat == NULL || !mat->IsDrawn() )
			{
				continue;
			}

			float invTexW = 1.0f, invTexH = 1.0f;
			if( ( sh.vertex_flags & SRB_VFLAG_TEXEL_UV ) != 0 )
			{
				if( !openedTexelCmd )
				{
					uploadCmdList->open();
					openedTexelCmd = true;
				}
				int tw = 64, th = 64;
				ResolveMaterialTexelSize( mat, uploadCmdList, tw, th );
				invTexW = 1.0f / ( float )Max( 1, tw );
				invTexH = 1.0f / ( float )Max( 1, th );
			}

			// Auto-chunk into 16-bit triIndex_t slices (<= 65535 verts per srfTriangles_t)
			const uint32_t triCount = sh.num_indices / 3u;
			uint32_t triCursor = 0;
			std::vector<int32_t> remap( sh.num_verts, -1 );
			std::vector<uint32_t> usedVerts;
			std::vector<triIndex_t> chunkIdx;
			std::vector<srb_vertex_t> chunkVerts;

			while( triCursor < triCount )
			{
				usedVerts.clear();
				chunkIdx.clear();
				chunkVerts.clear();

				while( triCursor < triCount )
				{
					const uint32_t i0 = indices[triCursor * 3u + 0u];
					const uint32_t i1 = indices[triCursor * 3u + 1u];
					const uint32_t i2 = indices[triCursor * 3u + 2u];
					if( i0 >= sh.num_verts || i1 >= sh.num_verts || i2 >= sh.num_verts )
					{
						++triCursor;
						continue;
					}
					uint32_t newNeeded = 0;
					if( remap[i0] < 0 ) ++newNeeded;
					if( remap[i1] < 0 && i1 != i0 ) ++newNeeded;
					if( remap[i2] < 0 && i2 != i0 && i2 != i1 ) ++newNeeded;
					if( chunkVerts.size() + newNeeded > 65535u
						|| ( chunkIdx.size() + 3u ) * sizeof( triIndex_t ) > 0x3F0000u )
					{
						break;
					}

					const uint32_t srcIdx[3] = { i0, i1, i2 };
					for( int k = 0; k < 3; ++k )
					{
						const uint32_t si = srcIdx[k];
						if( remap[si] < 0 )
						{
							remap[si] = ( int32_t )chunkVerts.size();
							chunkVerts.push_back( verts[si] );
							usedVerts.push_back( si );
						}
						chunkIdx.push_back( ( triIndex_t )remap[si] );
					}
					++triCursor;
				}

				for( uint32_t si : usedVerts )
				{
					remap[si] = -1;
				}
				if( chunkVerts.empty() || chunkIdx.empty() )
				{
					break;
				}

				srfTriangles_t* tri = R_AllocStaticTriSurf();
				R_AllocStaticTriSurfVerts( tri, ( int )chunkVerts.size() );
				R_AllocStaticTriSurfIndexes( tri, ( int )chunkIdx.size() );
				tri->numVerts = ( int )chunkVerts.size();
				tri->numIndexes = ( int )chunkIdx.size();

				const bool hasNormal  = ( sh.vertex_flags & SRB_VFLAG_HAS_NORMAL ) != 0;
				const bool hasTangent = ( sh.vertex_flags & SRB_VFLAG_HAS_TANGENT ) != 0;
				const bool hasColor   = ( sh.vertex_flags & SRB_VFLAG_HAS_COLOR ) != 0;

				for( size_t vi = 0; vi < chunkVerts.size(); ++vi )
				{
					const srb_vertex_t& sv = chunkVerts[vi];
					idDrawVert& dv = tri->verts[vi];
					dv.Clear();
					dv.xyz.Set( sv.pos[0], sv.pos[1], sv.pos[2] );
					dv.SetTexCoord( sv.uv[0] * invTexW, sv.uv[1] * invTexH );
					if( hasNormal )
					{
						dv.SetNormal( sv.normal[0], sv.normal[1], sv.normal[2] );
					}
					if( hasTangent )
					{
						dv.SetTangent( sv.tangent[0], sv.tangent[1], sv.tangent[2] );
						dv.SetBiTangentSign( sv.tangent[3] );
					}
					if( hasColor )
					{
						dv.color[0] = sv.color[0];
						dv.color[1] = sv.color[1];
						dv.color[2] = sv.color[2];
						dv.color[3] = sv.color[3];
					}
					else
					{
						dv.color[0] = dv.color[1] = dv.color[2] = dv.color[3] = 255;
					}
				}
				memcpy( tri->indexes, chunkIdx.data(), chunkIdx.size() * sizeof( triIndex_t ) );

				if( hasTangent )
				{
					tri->tangentsCalculated = true;
				}
				else if( !hasNormal )
				{
					R_DeriveTangents( tri );
				}
				R_BoundTriSurf( tri );

				modelSurface_t msurf;
				msurf.id = newModel->NumSurfaces();
				msurf.shader = mat;
				msurf.geometry = tri;
				newModel->AddSurface( msurf );

				totalStaticBytes += ( size_t )tri->numVerts * sizeof( idDrawVert ) + ( size_t )tri->numIndexes * sizeof( triIndex_t );
			}
		}

		if( openedTexelCmd )
		{
			uploadCmdList->close();
			deviceManager->GetDevice()->executeCommandList( uploadCmdList );
		}

		newModel->FinishSurfaces( true );
		if( newModel->NumSurfaces() == 0 || newModel->Bounds( NULL ).IsCleared() )
		{
			newModel.reset();
			auto it = meshes.find( mh.handle );
			if( it != meshes.end() )
			{
				if( it->second.entityHandle != -1 && renderWorld != NULL )
				{
					renderWorld->FreeEntityDef( it->second.entityHandle );
				}
				if( it->second.model != NULL )
				{
					backEnd.SsrRtInvalidateModel( it->second.model->ssrRtModelId.load( std::memory_order_relaxed ), it->second.model->ssrRtGeomGen );
					it->second.model->ssrRtGeomGen++;
					deadStaticBytes += it->second.staticBytes;
					retiredModels.push_back( { it->second.model, frameSeq } );
				}
				meshes.erase( it );
				worldBoundsDirty = true;
				decalsDirty = true;
			}
			SendOk( hdr.seq );
			return;
		}

		MaybeCompactStaticVertexCache();
		UploadBridgeMeshStaticBuffers( newModel.get() );

		auto it = meshes.find( mh.handle );
		if( it != meshes.end() )
		{
			BridgeMeshEntry& entry = it->second;
			if( entry.model != NULL )
			{
				backEnd.SsrRtInvalidateModel( entry.model->ssrRtModelId.load( std::memory_order_relaxed ), entry.model->ssrRtGeomGen );
				entry.model->ssrRtGeomGen++;
				deadStaticBytes += entry.staticBytes;
				retiredModels.push_back( { entry.model, frameSeq } );
			}
			idRenderModelStatic* rawModel = newModel.release();
			entry.model = rawModel;
			entry.staticBytes = totalStaticBytes;
			memset( &entry.entityParms, 0, sizeof( entry.entityParms ) );
			entry.entityParms.hModel = rawModel;
			entry.entityParms.bounds = rawModel->Bounds( NULL );
			entry.entityParms.origin.Set( mh.origin[0], mh.origin[1], mh.origin[2] );
			entry.entityParms.axis[0].Set( mh.axis3x3[0], mh.axis3x3[1], mh.axis3x3[2] );
			entry.entityParms.axis[1].Set( mh.axis3x3[3], mh.axis3x3[4], mh.axis3x3[5] );
			entry.entityParms.axis[2].Set( mh.axis3x3[6], mh.axis3x3[7], mh.axis3x3[8] );
			entry.entityParms.shaderParms[0] = 1.0f;
			entry.entityParms.shaderParms[1] = 1.0f;
			entry.entityParms.shaderParms[2] = 1.0f;
			entry.entityParms.shaderParms[3] = 1.0f;
			entry.entityParms.noDynamicInteractions = false;
			entry.entityParms.forceUpdate = true;
			entry.worldBounds = ComputeWorldBounds( entry.entityParms.bounds, entry.entityParms.origin, entry.entityParms.axis );
			if( entry.entityHandle == -1 )
			{
				entry.entityHandle = renderWorld->AddEntityDef( &entry.entityParms );
			}
			else
			{
				renderWorld->UpdateEntityDef( entry.entityHandle, &entry.entityParms );
			}
		}
		else
		{
			idRenderModelStatic* rawModel = newModel.release();
			BridgeMeshEntry entry;
			entry.model = rawModel;
			entry.staticBytes = totalStaticBytes;
			memset( &entry.entityParms, 0, sizeof( entry.entityParms ) );
			entry.entityParms.hModel = rawModel;
			entry.entityParms.bounds = rawModel->Bounds( NULL );
			entry.entityParms.origin.Set( mh.origin[0], mh.origin[1], mh.origin[2] );
			entry.entityParms.axis[0].Set( mh.axis3x3[0], mh.axis3x3[1], mh.axis3x3[2] );
			entry.entityParms.axis[1].Set( mh.axis3x3[3], mh.axis3x3[4], mh.axis3x3[5] );
			entry.entityParms.axis[2].Set( mh.axis3x3[6], mh.axis3x3[7], mh.axis3x3[8] );
			entry.entityParms.shaderParms[0] = 1.0f;
			entry.entityParms.shaderParms[1] = 1.0f;
			entry.entityParms.shaderParms[2] = 1.0f;
			entry.entityParms.shaderParms[3] = 1.0f;
			entry.entityParms.noDynamicInteractions = false;
			entry.entityParms.forceUpdate = true;
			entry.worldBounds = ComputeWorldBounds( entry.entityParms.bounds, entry.entityParms.origin, entry.entityParms.axis );
			entry.entityHandle = renderWorld->AddEntityDef( &entry.entityParms );
			meshes[mh.handle] = entry;
		}
		worldBoundsDirty = true;
		decalsDirty = true;
		if( !liveImageOverrides.empty() )
		{
			ReapplyLiveImageOverrides();
		}
		SendOk( hdr.seq );
	}

	void HandleMeshDestroy( const srb_msg_header_t& hdr )
	{
		if( hdr.payload_bytes < sizeof( srb_wire_handle_req_t ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid MESH_DESTROY payload" );
			return;
		}
		srb_wire_handle_req_t req;
		memcpy( &req, payloadBuf.data(), sizeof( req ) );
		auto it = meshes.find( req.handle );
		if( it != meshes.end() )
		{
			if( it->second.entityHandle != -1 && renderWorld != NULL )
			{
				renderWorld->FreeEntityDef( it->second.entityHandle );
			}
			if( it->second.model != NULL )
			{
				backEnd.SsrRtInvalidateModel( it->second.model->ssrRtModelId.load( std::memory_order_relaxed ), it->second.model->ssrRtGeomGen );
				it->second.model->ssrRtGeomGen++;
				deadStaticBytes += it->second.staticBytes;
				retiredModels.push_back( { it->second.model, frameSeq } );
			}
			meshes.erase( it );
			worldBoundsDirty = true;
			decalsDirty = true;
		}
		SendOk( hdr.seq );
	}

	static int FindJointIndexByName( const idRenderModel* mdl, const char* jointName )
	{
		if( mdl == NULL || jointName == NULL || jointName[0] == '\0' )
		{
			return -1;
		}
		const int n = mdl->NumJoints();
		const idMD5Joint* joints = mdl->GetJoints();
		if( joints == NULL )
		{
			return -1;
		}
		for( int i = 0; i < n; ++i )
		{
			if( joints[i].name.Icmp( jointName ) == 0 )
			{
				return i;
			}
		}
		return -1;
	}

	void BuildEntityAttachments( BridgeObjectEntry& entry, const idDict& dict )
	{
		FreeAttachments( entry );
		if( renderWorld == NULL || entry.entityParms.hModel == NULL )
		{
			return;
		}

		// 1. def_head + head_joint + offset_head (Actor.cpp:756-811):
		// Head orientation follows parent.entityParms.axis (NOT the Shoulders bone rotation).
		const char* headDefName = dict.GetString( "def_head", "" );
		if( headDefName[0] != '\0' )
		{
			idRenderModel* headMdl = NULL;
			const idDeclSkin* headSkin = NULL;
			idVec3 headVisOffset( vec3_origin );
#if !defined( DMAP )
			const idDeclModelDef* mdef = static_cast<const idDeclModelDef*>( declManager->FindType( DECL_MODELDEF, headDefName, false ) );
			if( mdef != NULL && mdef->ModelHandle() != NULL )
			{
				headMdl = mdef->ModelHandle();
				headSkin = mdef->GetDefaultSkin();
				headVisOffset = mdef->GetVisualOffset();
			}
#endif
			if( headMdl == NULL )
			{
				const idDeclEntityDef* hEntDef = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, headDefName, false ) );
				if( hEntDef != NULL )
				{
					const char* hm = hEntDef->dict.GetString( "model", "" );
					if( hm[0] != '\0' )
					{
#if !defined( DMAP )
						const idDeclModelDef* hmDef = static_cast<const idDeclModelDef*>( declManager->FindType( DECL_MODELDEF, hm, false ) );
						if( hmDef != NULL && hmDef->ModelHandle() != NULL )
						{
							headMdl = hmDef->ModelHandle();
							headSkin = hmDef->GetDefaultSkin();
							headVisOffset = hmDef->GetVisualOffset();
						}
#endif
						if( headMdl == NULL )
						{
							headMdl = renderModelManager->FindModel( hm );
						}
					}
					const char* hsk = hEntDef->dict.GetString( "skin", "" );
					if( hsk[0] != '\0' )
					{
						const idDeclSkin* sk = declManager->FindSkin( hsk, false );
						if( sk != NULL ) headSkin = sk;
					}
				}
			}
			if( headMdl != NULL )
			{
				const char* skinHead = dict.GetString( "skin_head", "" );
				if( skinHead[0] != '\0' )
				{
					const idDeclSkin* sk = declManager->FindSkin( skinHead, false );
					if( sk != NULL ) headSkin = sk;
				}
				EnsureSharedModelStaticBuffers( headMdl );
				BridgeAttachedEntity att;
				memset( &att.entityParms, 0, sizeof( att.entityParms ) );
				att.entityParms.hModel = headMdl;
				att.entityParms.customSkin = headSkin;
				att.entityParms.noShadow = entry.entityParms.noShadow;
				att.entityParms.noSelfShadow = entry.entityParms.noSelfShadow;
				att.entityParms.noDynamicInteractions = false;
				att.entityParms.shaderParms[0] = entry.entityParms.shaderParms[0];
				att.entityParms.shaderParms[1] = entry.entityParms.shaderParms[1];
				att.entityParms.shaderParms[2] = entry.entityParms.shaderParms[2];
				att.entityParms.shaderParms[3] = entry.entityParms.shaderParms[3];

				const char* headJointName = dict.GetString( "head_joint", "Shoulders" );
				const int jIdx = FindJointIndexByName( entry.entityParms.hModel, headJointName );
				idVec3 jointLocalPos( vec3_origin );
				if( jIdx >= 0 && entry.defaultJoints != NULL && jIdx < entry.numDefaultJoints )
				{
					jointLocalPos = entry.defaultJoints[jIdx].ToVec3();
				}
				idVec3 offsetHead( vec3_origin );
				dict.GetVector( "offset_head", "0 0 0", offsetHead );

				att.entityParms.axis = entry.entityParms.axis;
				att.entityParms.origin = entry.entityParms.origin + ( jointLocalPos + offsetHead + headVisOffset ) * entry.entityParms.axis;

				if( headMdl->NumJoints() > 0 && SRB_BuildDefaultPoseJoints( headMdl, att.defaultJoints, att.numDefaultJoints ) )
				{
					att.entityParms.joints = att.defaultJoints;
					att.entityParms.numJoints = att.numDefaultJoints;
				}
				att.entityParms.bounds = headMdl->Bounds( NULL );
				att.entityParms.forceUpdate = true;
				att.handle = renderWorld->AddEntityDef( &att.entityParms );
				entry.worldBounds.AddBounds( ComputeWorldBounds( att.entityParms.bounds, att.entityParms.origin, att.entityParms.axis ) );
				entry.attachments.push_back( att );
			}
		}

		// 2. def_attach* held props / weapons / tools (Actor.cpp:592, 1989-2006)
		for( const idKeyValue* kv = dict.MatchPrefix( "def_attach" ); kv != NULL; kv = dict.MatchPrefix( "def_attach", kv ) )
		{
			const char* attClass = kv->GetValue().c_str();
			if( attClass[0] == '\0' )
			{
				continue;
			}
			const idDeclEntityDef* attDef = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, attClass, false ) );
			if( attDef == NULL )
			{
				continue;
			}
			BridgeAttachedEntity att;
			R_ParseSpawnArgsToRenderEntity( &attDef->dict, &att.entityParms, attDef, maxVisDistScale, minVisPixelsScale, true );
			if( att.entityParms.hModel == NULL )
			{
				continue;
			}
			EnsureSharedModelStaticBuffers( att.entityParms.hModel );

			const char* jointName = attDef->dict.GetString( "joint", "" );
			const int jIdx = FindJointIndexByName( entry.entityParms.hModel, jointName );
			idVec3 jPos( vec3_origin );
			idMat3 jAxis( mat3_identity );
			if( jIdx >= 0 && entry.defaultJoints != NULL && jIdx < entry.numDefaultJoints )
			{
				jPos = entry.defaultJoints[jIdx].ToVec3();
				jAxis = entry.defaultJoints[jIdx].ToMat3();
			}
			idVec3 originOff( vec3_origin );
			attDef->dict.GetVector( "origin", "0 0 0", originOff );
			idAngles angOff( 0.0f, 0.0f, 0.0f );
			attDef->dict.GetAngles( "angles", "0 0 0", angOff );

			const idMat3 jointWorldAxis = jAxis * entry.entityParms.axis;
			const idVec3 jointWorldOrigin = entry.entityParms.origin + jPos * entry.entityParms.axis;
			att.entityParms.axis = angOff.ToMat3() * jointWorldAxis;
			att.entityParms.origin = jointWorldOrigin + originOff * entry.entityParms.axis;

			if( att.entityParms.hModel->NumJoints() > 0
				&& SRB_BuildDefaultPoseJoints( att.entityParms.hModel, att.defaultJoints, att.numDefaultJoints ) )
			{
				att.entityParms.joints = att.defaultJoints;
				att.entityParms.numJoints = att.numDefaultJoints;
				att.entityParms.bounds = att.entityParms.hModel->Bounds( NULL );
			}
			att.entityParms.forceUpdate = true;
			att.handle = renderWorld->AddEntityDef( &att.entityParms );
			entry.worldBounds.AddBounds( ComputeWorldBounds( att.entityParms.bounds, att.entityParms.origin, att.entityParms.axis ) );
			entry.attachments.push_back( att );
		}
	}

	void SyncAttachedFx( BridgeObjectEntry& entry, const char* fxDecl, const idVec3& org, const idMat3& ax, int curTimeMs )
	{
		if( fxDecl != NULL && fxDecl[0] != '\0' )
		{
			if( entry.fxRunner != NULL && entry.fxRunner->GetFxName().Icmp( fxDecl ) == 0 )
			{
				entry.fxRunner->SetTransform( org, ax );
			}
			else
			{
				if( entry.fxRunner == NULL )
				{
					entry.fxRunner = new idBridgeFxInstance();
				}
				entry.fxRunner->SetModelPrepareCallback( PrepareModelStaticCallback, this );
				entry.fxRunner->Setup( renderWorld, fxDecl, org, ax, curTimeMs );
			}
			entry.worldBounds.AddBounds( idBounds( org ).Expand( 128.0f ) );
		}
		else if( entry.fxRunner != NULL )
		{
			delete entry.fxRunner;
			entry.fxRunner = NULL;
		}
	}

	void RefreshWorldDecals( int curTimeMs )
	{
		if( renderWorld == NULL )
		{
			decalsDirty = false;
			return;
		}
		for( const auto& kv : meshes )
		{
			if( kv.second.entityHandle != -1 )
			{
				renderWorld->RemoveDecals( kv.second.entityHandle );
			}
		}

		static const idVec3 decalVerts[4] =
		{
			idVec3(  1.0f,  1.0f, 0.0f ),
			idVec3( -1.0f,  1.0f, 0.0f ),
			idVec3( -1.0f, -1.0f, 0.0f ),
			idVec3(  1.0f, -1.0f, 0.0f )
		};

		for( const auto& kv : objects )
		{
			const BridgeObjectEntry& e = kv.second;
			if( !e.hasDecal || e.decalMaterial.IsEmpty() )
			{
				continue;
			}
			const idMaterial* mat = declManager->FindMaterial( e.decalMaterial.c_str(), false );
			if( mat == NULL )
			{
				continue;
			}
			if( e.isFuncDecal )
			{
				// Match dmap/dress_decal.cpp:240-289 verbatim: axis[0] points OUT of the surface,
				// projecting toward -axis[0], with winding at far cap (origin - halfD * axis[0]).
				idMat3 axis = e.decalAxis;
				if( e.hasDecalTarget )
				{
					idVec3 dir = e.decalTarget - e.decalOrigin;
					if( dir.Normalize() > 1e-4f )
					{
						idVec3 left, down;
						axis[0] = -dir;
						axis[0].NormalVectors( left, down );
						axis[1] = left;
						axis[2] = -down;
					}
				}
				else
				{
					if( axis[0].Normalize() < 1e-4f ) axis[0].Set( 1.0f, 0.0f, 0.0f );
					if( axis[1].Normalize() < 1e-4f )
					{
						idVec3 left, down;
						axis[0].NormalVectors( left, down );
						axis[1] = left;
						axis[2] = -down;
					}
					else if( axis[2].Normalize() < 1e-4f )
					{
						axis[2] = axis[0].Cross( axis[1] );
						axis[2].Normalize();
					}
				}
				const float halfD = Max( 2.0f, e.decalDepth * 0.5f );
				const float capScale = e.decalParallel ? 0.5f : 1.0f;
				const idVec3 farCenter = e.decalOrigin - halfD * axis[0];
				const idVec3 right = ( Max( 1.0f, e.decalSizeX ) * capScale ) * axis[1];
				const idVec3 up = ( Max( 1.0f, e.decalSizeY ) * capScale ) * axis[2];
				const idVec3 projOrigin = e.decalOrigin + halfD * axis[0];
				idFixedWinding w;
				w.Clear();
				w += idVec5( farCenter - right + up, idVec2( 0.0f, 0.0f ) );
				w += idVec5( farCenter + right + up, idVec2( 1.0f, 0.0f ) );
				w += idVec5( farCenter + right - up, idVec2( 1.0f, 1.0f ) );
				w += idVec5( farCenter - right - up, idVec2( 0.0f, 1.0f ) );
				renderWorld->ProjectDecalOntoWorld( w, projOrigin, e.decalParallel, idMath::ClampFloat( 0.0f, halfD, e.decalFade ), mat, curTimeMs );
			}
			else
			{
				// Game_local_world.cpp::ProjectDecal exact math for func_splat
				float s = 0.0f, c = 1.0f;
				idMath::SinCos16( DEG2RAD( e.decalAngle ), s, c );
				idMat3 axis, axistemp;
				axis[2] = e.decalAxis[2];
				if( axis[2].Normalize() < 1e-4f )
				{
					axis[2].Set( 0.0f, 0.0f, 1.0f );
				}
				axis[2].NormalVectors( axistemp[0], axistemp[1] );
				axis[0] = axistemp[0] * c + axistemp[1] * -s;
				axis[1] = axistemp[0] * -s + axistemp[1] * -c;
				const float depth = Max( 4.0f, e.decalDepth );
				const float half = Max( 2.0f, e.decalSizeX * 0.5f );
				const idVec3 windingOrigin = e.decalOrigin + depth * axis[2];
				const idVec3 projectionOrigin = e.decalParallel ? ( e.decalOrigin - depth * axis[2] ) : e.decalOrigin;
				idFixedWinding w;
				w.Clear();
				w += idVec5( windingOrigin + ( axis * decalVerts[0] ) * half, idVec2( 1.0f, 1.0f ) );
				w += idVec5( windingOrigin + ( axis * decalVerts[1] ) * half, idVec2( 0.0f, 1.0f ) );
				w += idVec5( windingOrigin + ( axis * decalVerts[2] ) * half, idVec2( 0.0f, 0.0f ) );
				w += idVec5( windingOrigin + ( axis * decalVerts[3] ) * half, idVec2( 1.0f, 0.0f ) );
				renderWorld->ProjectDecalOntoWorld( w, projectionOrigin, e.decalParallel, depth * 0.5f, mat, curTimeMs );
			}
		}
		decalsDirty = false;
	}

	void HandleObjectUpsert( const srb_msg_header_t& hdr )
	{
		if( hdr.payload_bytes < sizeof( srb_wire_object_upsert_hdr_t ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid OBJECT_UPSERT header" );
			return;
		}
		srb_wire_object_upsert_hdr_t oh;
		memcpy( &oh, payloadBuf.data(), sizeof( oh ) );
		idDict dict;
		if( !ParseWireDict( payloadBuf.data() + sizeof( oh ), hdr.payload_bytes - sizeof( oh ), oh.num_pairs, dict ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Malformed OBJECT_UPSERT dict" );
			return;
		}

		// Compact static vertex cache BEFORE mutating entry.entityParms so live entityDefs stay consistent
		MaybeCompactStaticVertexCache();

		// Merge DECL_ENTITYDEF defaults if classname exists
		const char* classname = dict.GetString( "classname", "" );
		const idDeclEntityDef* entDef = NULL;
		if( classname[0] != '\0' )
		{
			entDef = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, classname, false ) );
			if( entDef != NULL )
			{
				dict.SetDefaults( &entDef->dict );
			}
		}

		idBounds localBounds;
		localBounds.Clear();
		if( oh.has_local_bounds )
		{
			localBounds[0].Set( oh.local_bounds[0], oh.local_bounds[1], oh.local_bounds[2] );
			localBounds[1].Set( oh.local_bounds[3], oh.local_bounds[4], oh.local_bounds[5] );
		}

		uint32_t effectiveKind = oh.kind;
		if( effectiveKind == SRB_OBJ_ENTITY )
		{
			const char* sc = dict.GetString( "spawnclass", "" );
			if( idStr::Icmp( sc, "idFxVolume" ) == 0 )
			{
				effectiveKind = SRB_OBJ_FX_VOLUME;
			}
			else if( idStr::Icmp( sc, "idMediaVolume" ) == 0 )
			{
				effectiveKind = SRB_OBJ_MEDIA_VOL;
			}
			else if( idStr::Icmp( sc, "idEnvironmentProbe" ) == 0 || idStr::Icmp( sc, "idEnvprobe" ) == 0 )
			{
				effectiveKind = SRB_OBJ_ENV_PROBE;
			}
			else if( idStr::Icmp( sc, "idLight" ) == 0 )
			{
				effectiveKind = SRB_OBJ_LIGHT;
			}
			else if( idStr::Icmp( sc, "idEntityFx" ) == 0 )
			{
				effectiveKind = SRB_OBJ_FX;
			}
		}

		BridgeObjectEntry& entry = objects[oh.handle];
		if( dict.GetBool( "hide", "0" ) )
		{
			FreeObjectEntry( entry );
			entry.kind = effectiveKind;
			entry.worldBounds.Clear();
			worldBoundsDirty = true;
			SendOk( hdr.seq );
			return;
		}
		if( entry.kind != 0 && entry.kind != effectiveKind )
		{
			FreeObjectEntry( entry );
		}
		entry.kind = effectiveKind;
		entry.worldBounds.Clear();

		const int curTimeMs = ( lastLightTickMs >= 0 ) ? lastLightTickMs : 0;

		switch( effectiveKind )
		{
			case SRB_OBJ_ENTITY:
			{
				idJointMat* oldJoints = entry.defaultJoints;
				entry.defaultJoints = NULL;
				entry.numDefaultJoints = 0;

				R_ParseSpawnArgsToRenderEntity( &dict, &entry.entityParms, entDef, maxVisDistScale, minVisPixelsScale, true );
				if( entry.entityParms.hModel != NULL )
				{
					EnsureSharedModelStaticBuffers( entry.entityParms.hModel );

					if( entry.entityParms.hModel->NumJoints() > 0
						&& SRB_BuildDefaultPoseJoints( entry.entityParms.hModel, entry.defaultJoints, entry.numDefaultJoints ) )
					{
						entry.entityParms.joints = entry.defaultJoints;
						entry.entityParms.numJoints = entry.numDefaultJoints;
						entry.entityParms.bounds = entry.entityParms.hModel->Bounds( NULL );
					}
					if( entry.entityParms.bounds.IsCleared() )
					{
						entry.entityParms.bounds.Zero();
					}

					entry.entityParms.forceUpdate = true;
					entry.worldBounds = ComputeWorldBounds( entry.entityParms.bounds, entry.entityParms.origin, entry.entityParms.axis );
					if( entry.handle == -1 )
					{
						entry.handle = renderWorld->AddEntityDef( &entry.entityParms );
					}
					else
					{
						renderWorld->UpdateEntityDef( entry.handle, &entry.entityParms );
					}
				}
				else if( entry.handle != -1 )
				{
					renderWorld->FreeEntityDef( entry.handle );
					entry.handle = -1;
				}
				if( oldJoints != NULL )
				{
					Mem_Free16( oldJoints );
				}

				BuildEntityAttachments( entry, dict );

				// Entity-attached FX decl (preserves running FX across move/rotate via SetTransform)
				SyncAttachedFx( entry, dict.GetString( "fx", "" ), entry.entityParms.origin, entry.entityParms.axis, curTimeMs );

				// func_decal & func_splat metadata for batched RefreshWorldDecals
				const bool wasDecal = entry.hasDecal;
				entry.hasDecal = false;
				const char* sc = dict.GetString( "spawnclass", "" );
				if( idStr::Icmp( classname, "func_decal" ) == 0 || idStr::Icmp( sc, "idDressDecal" ) == 0 )
				{
					const char* dMat = dict.GetString( "material", "" );
					if( dMat[0] == '\0' ) dMat = dict.GetString( "mtr_decal", "" );
					if( dMat[0] != '\0' )
					{
						entry.hasDecal = true;
						entry.isFuncDecal = true;
						entry.decalMaterial = dMat;
						entry.decalOrigin = entry.entityParms.origin;
						entry.decalAxis = entry.entityParms.axis;
						entry.hasDecalTarget = dict.GetVector( "decal_target", "0 0 0", entry.decalTarget );
						idVec2 sz2( 0.0f, 0.0f );
						if( dict.GetVec2( "decalSize", "0 0", sz2 ) && sz2.x > 0.0f && sz2.y > 0.0f )
						{
							entry.decalSizeX = sz2.x;
							entry.decalSizeY = sz2.y;
						}
						else
						{
							const float s = Max( 4.0f, dict.GetFloat( "decalSize", dict.GetString( "size", "64" ) ) );
							entry.decalSizeX = s;
							entry.decalSizeY = s;
						}
						entry.decalDepth = Max( 4.0f, dict.GetFloat( "depth", "32" ) );
						entry.decalFade = idMath::ClampFloat( 0.0f, entry.decalDepth * 0.5f, dict.GetFloat( "fade", "8" ) );
						entry.decalParallel = dict.GetBool( "brushBlend", "0" ) ? true : dict.GetBool( "parallel", "0" );
						entry.worldBounds.AddBounds( idBounds( entry.decalOrigin ).Expand( Max( entry.decalSizeX, entry.decalSizeY ) * 0.5f ) );
					}
				}
				else
				{
					const idKeyValue* splatKv = dict.MatchPrefix( "mtr_splat" );
					const char* splatMatName = ( splatKv != NULL ) ? splatKv->GetValue().c_str() : "";
					if( splatMatName[0] != '\0' )
					{
						entry.hasDecal = true;
						entry.isFuncDecal = false;
						entry.decalMaterial = splatMatName;
						entry.decalOrigin = entry.entityParms.origin;
						entry.decalAxis = entry.entityParms.axis;
						entry.decalSizeX = Max( 4.0f, dict.GetFloat( "splatSize", "128" ) );
						entry.decalSizeY = entry.decalSizeX;
						entry.decalDepth = Max( 4.0f, dict.GetFloat( "splatDistance", "128" ) );
						entry.decalFade = entry.decalDepth * 0.5f;
						entry.decalAngle = dict.GetFloat( "splatAngle", "0" );
						entry.decalParallel = true;
						entry.worldBounds.AddBounds( idBounds( entry.decalOrigin ).Expand( entry.decalSizeX * 0.5f ) );
					}
				}
				if( wasDecal || entry.hasDecal )
				{
					decalsDirty = true;
				}
				break;
			}
			case SRB_OBJ_LIGHT:
			{
				R_ParseSpawnArgsToRenderLight( &dict, &entry.lightParms, curTimeMs, maxVisDistScale, minVisPixelsScale, NULL );
				entry.lightBaseColor.Set(
					entry.lightParms.shaderParms[SHADERPARM_RED],
					entry.lightParms.shaderParms[SHADERPARM_GREEN],
					entry.lightParms.shaderParms[SHADERPARM_BLUE] );
				entry.lightBaseRadius = entry.lightParms.lightRadius;
				entry.lightStyle = dict.GetInt( "style", "-1" );
				entry.lightStyleFrameTimeMs = Max( 1, dict.GetInt( "ls_frametime", "100" ) );
				entry.lightStyleStr.Clear();
				if( entry.lightStyle >= 0 )
				{
					const char* customStyle = dict.GetString( va( "light_style%d", entry.lightStyle ), "" );
					if( customStyle[0] != '\0' )
					{
						entry.lightStyleStr = customStyle;
					}
					else if( entry.lightStyle < 12 )
					{
						entry.lightStyleStr = kBridgePredefLightStyles[entry.lightStyle];
					}
				}

				const bool startOff = dict.GetBool( "start_off", "0" );
				if( startOff )
				{
					if( entry.handle != -1 )
					{
						renderWorld->FreeLightDef( entry.handle );
						entry.handle = -1;
					}
				}
				else
				{
					entry.worldBounds = idBounds( entry.lightParms.origin ).Expand( Max( 64.0f, entry.lightParms.lightRadius.Length() ) );
					if( entry.handle == -1 )
					{
						entry.handle = renderWorld->AddLightDef( &entry.lightParms );
					}
					else
					{
						renderWorld->UpdateLightDef( entry.handle, &entry.lightParms );
					}
				}

				// Light fixture "model" rendered via separate auxEntityHandle
				idJointMat* oldJoints = entry.defaultJoints;
				entry.defaultJoints = NULL;
				entry.numDefaultJoints = 0;
				const char* lightModelStr = dict.GetString( "model", "" );
				if( lightModelStr[0] != '\0' && lightModelStr[0] != '*' )
				{
					R_ParseSpawnArgsToRenderEntity( &dict, &entry.entityParms, entDef, maxVisDistScale, minVisPixelsScale, true );
					if( entry.entityParms.hModel != NULL )
					{
						EnsureSharedModelStaticBuffers( entry.entityParms.hModel );
						if( entry.entityParms.hModel->NumJoints() > 0
							&& SRB_BuildDefaultPoseJoints( entry.entityParms.hModel, entry.defaultJoints, entry.numDefaultJoints ) )
						{
							entry.entityParms.joints = entry.defaultJoints;
							entry.entityParms.numJoints = entry.numDefaultJoints;
							entry.entityParms.bounds = entry.entityParms.hModel->Bounds( NULL );
						}
						entry.entityParms.referenceShader = entry.lightParms.shader;
						entry.entityParms.noGlow = entry.lightParms.noGlow;
						if( !startOff )
						{
							entry.entityParms.shaderParms[SHADERPARM_RED]   = entry.lightParms.shaderParms[SHADERPARM_RED];
							entry.entityParms.shaderParms[SHADERPARM_GREEN] = entry.lightParms.shaderParms[SHADERPARM_GREEN];
							entry.entityParms.shaderParms[SHADERPARM_BLUE]  = entry.lightParms.shaderParms[SHADERPARM_BLUE];
						}
						else
						{
							entry.entityParms.shaderParms[SHADERPARM_RED]   = 0.0f;
							entry.entityParms.shaderParms[SHADERPARM_GREEN] = 0.0f;
							entry.entityParms.shaderParms[SHADERPARM_BLUE]  = 0.0f;
						}
						entry.entityParms.forceUpdate = true;
						entry.worldBounds.AddBounds( ComputeWorldBounds( entry.entityParms.bounds, entry.entityParms.origin, entry.entityParms.axis ) );
						if( entry.auxEntityHandle == -1 )
						{
							entry.auxEntityHandle = renderWorld->AddEntityDef( &entry.entityParms );
						}
						else
						{
							renderWorld->UpdateEntityDef( entry.auxEntityHandle, &entry.entityParms );
						}
					}
					else if( entry.auxEntityHandle != -1 )
					{
						renderWorld->FreeEntityDef( entry.auxEntityHandle );
						entry.auxEntityHandle = -1;
					}
				}
				else
				{
					entry.entityParms.hModel = NULL;
					if( entry.auxEntityHandle != -1 )
					{
						renderWorld->FreeEntityDef( entry.auxEntityHandle );
						entry.auxEntityHandle = -1;
					}
				}
				if( oldJoints != NULL )
				{
					Mem_Free16( oldJoints );
				}

				SyncAttachedFx( entry, dict.GetString( "fx", "" ), entry.lightParms.origin, entry.lightParms.axis, curTimeMs );
				break;
			}
			case SRB_OBJ_FX:
			{
				idVec3 org = vec3_origin;
				dict.GetVector( "origin", "0 0 0", org );
				idMat3 ax = mat3_identity;
				if( !dict.GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", ax ) )
				{
					idAngles ang;
					if( dict.GetAngles( "angles", "0 0 0", ang ) )
					{
						ax = ang.ToMat3();
					}
					else
					{
						const float yaw = dict.GetFloat( "angle", "0" );
						ax = idAngles( 0.0f, yaw, 0.0f ).ToMat3();
					}
				}
				SyncAttachedFx( entry, dict.GetString( "fx", "" ), org, ax, curTimeMs );
				break;
			}
			case SRB_OBJ_FX_VOLUME:
			{
				const bool keepOverride = entry.fxVolParms.hasLiveOverride;
				const fxVolumeSpec_t savedOverride = entry.fxVolParms.liveOverride;
				R_ParseSpawnArgsToFxVolume( &dict, &entry.fxVolParms, oh.has_local_bounds ? &localBounds : NULL, curTimeMs );
				if( keepOverride )
				{
					entry.fxVolParms.hasLiveOverride = true;
					entry.fxVolParms.liveOverride = savedOverride;
				}
				entry.worldBounds = idBounds( entry.fxVolParms.origin ).Expand( entry.fxVolParms.radius.Length() );
				if( entry.handle == -1 )
				{
					entry.handle = renderWorld->AddFxVolumeDef( &entry.fxVolParms );
				}
				else
				{
					renderWorld->UpdateFxVolumeDef( entry.handle, &entry.fxVolParms );
				}
				break;
			}
			case SRB_OBJ_MEDIA_VOL:
			{
				R_ParseSpawnArgsToMediaVolume( &dict, &entry.mediaParms, oh.has_local_bounds ? &localBounds : NULL );
				entry.worldBounds = idBounds( entry.mediaParms.origin ).Expand( entry.mediaParms.extents.Length() );
				if( entry.handle == -1 )
				{
					entry.handle = renderWorld->AddMediaDef( &entry.mediaParms );
				}
				else
				{
					renderWorld->UpdateMediaDef( entry.handle, &entry.mediaParms );
				}
				break;
			}
			case SRB_OBJ_ENV_PROBE:
			{
				R_ParseSpawnArgsToRenderEnvprobe( &dict, &entry.envProbeParms, curTimeMs );
				entry.worldBounds = idBounds( entry.envProbeParms.origin ).Expand( 256.0f );
				if( entry.handle == -1 )
				{
					entry.handle = renderWorld->AddEnvprobeDef( &entry.envProbeParms );
				}
				else
				{
					renderWorld->UpdateEnvprobeDef( entry.handle, &entry.envProbeParms );
				}
				break;
			}
			default:
				SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Unknown object kind" );
				return;
		}
		worldBoundsDirty = true;
		if( !liveImageOverrides.empty() )
		{
			ReapplyLiveImageOverrides();
		}
		SendOk( hdr.seq );
	}

	void HandleObjectDestroy( const srb_msg_header_t& hdr )
	{
		if( hdr.payload_bytes < sizeof( srb_wire_handle_req_t ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid OBJECT_DESTROY payload" );
			return;
		}
		srb_wire_handle_req_t req;
		memcpy( &req, payloadBuf.data(), sizeof( req ) );
		auto it = objects.find( req.handle );
		if( it != objects.end() )
		{
			FreeObjectEntry( it->second );
			objects.erase( it );
			worldBoundsDirty = true;
		}
		SendOk( hdr.seq );
	}

	void HandleFxTrigger( const srb_msg_header_t& hdr )
	{
		if( hdr.payload_bytes < sizeof( srb_wire_fx_trigger_req_t ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid FX_TRIGGER payload" );
			return;
		}
		srb_wire_fx_trigger_req_t req;
		memcpy( &req, payloadBuf.data(), sizeof( req ) );
		if( req.handle == 0 )
		{
			// Handle 0 triggers/restarts ALL active FX instances and FX volumes
			for( auto& kv : objects )
			{
				if( kv.second.fxRunner != NULL )
				{
					kv.second.fxRunner->Trigger( ( int )req.time_ms );
				}
				else if( kv.second.kind == SRB_OBJ_FX_VOLUME && kv.second.handle != -1 )
				{
					kv.second.fxVolParms.startTimeSec = ( float )req.time_ms * 0.001f;
					renderWorld->UpdateFxVolumeDef( kv.second.handle, &kv.second.fxVolParms );
				}
				else if( kv.second.kind == SRB_OBJ_ENTITY && kv.second.handle != -1 )
				{
					kv.second.entityParms.shaderParms[SHADERPARM_TIMEOFFSET] = -MS2SEC( ( int )req.time_ms );
					renderWorld->UpdateEntityDef( kv.second.handle, &kv.second.entityParms );
				}
			}
		}
		else
		{
			auto it = objects.find( req.handle );
			if( it != objects.end() && it->second.fxRunner != NULL )
			{
				it->second.fxRunner->Trigger( ( int )req.time_ms );
			}
		}
		SendOk( hdr.seq );
	}

	void HandleFxVolLive( const srb_msg_header_t& hdr )
	{
		if( hdr.payload_bytes < sizeof( srb_wire_fx_vol_live_req_t ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid FX_VOL_LIVE payload" );
			return;
		}
		srb_wire_fx_vol_live_req_t req;
		memcpy( &req, payloadBuf.data(), sizeof( req ) );
		auto it = objects.find( req.handle );
		if( it == objects.end() || it->second.kind != SRB_OBJ_FX_VOLUME || it->second.handle == -1 )
		{
			SendError( hdr.seq, SRB_ERR_NOT_FOUND, "FX volume handle not found" );
			return;
		}
		renderFxVolume_t& fx = it->second.fxVolParms;
		if( !req.has_spec )
		{
			fx.hasLiveOverride = false;
		}
		else
		{
			if( !fx.hasLiveOverride && fx.material != NULL && fx.material->GetFxVolumeSpec() != NULL )
			{
				fx.liveOverride = *fx.material->GetFxVolumeSpec();
			}
			fx.hasLiveOverride = ( req.spec.enabled != 0 );
			fx.opacityScale = Max( 0.0f, req.spec.opacity );
			fx.blendOverride = ( int8 )idMath::ClampInt( -1, 4, req.spec.blend_mode );
			fx.depthFeatherOverride = Max( 0.0f, req.spec.depth_feather );
			fx.edgeFeatherOverride = idMath::ClampFloat( 0.0f, 0.5f, req.spec.edge_feather );
			fx.billboardOverride = req.spec.billboard ? 1 : 0;
			fx.spriteSizeScale.Set( Max( 0.01f, req.spec.sprite_size ), Max( 0.01f, req.spec.sprite_size ) );
			fx.bottomSizeScale.Set( Max( 0.01f, req.spec.bottom_size ), Max( 0.01f, req.spec.bottom_size ) );
			fx.topSizeScale.Set( Max( 0.01f, req.spec.top_size ), Max( 0.01f, req.spec.top_size ) );
			fx.topWarpsBottomOverride = req.spec.top_warps_bottom ? 1.0f : 0.0f;
			fx.shaderParms[0] = req.spec.color[0];
			fx.shaderParms[1] = req.spec.color[1];
			fx.shaderParms[2] = req.spec.color[2];
			fx.shaderParms[3] = req.spec.color[3];
			fx.shaderParms[6] = req.spec.emissive_scale;
		}
		renderWorld->UpdateFxVolumeDef( it->second.handle, &fx );
		SendOk( hdr.seq );
	}

	void HandleCvarSet( const srb_msg_header_t& hdr )
	{
		if( hdr.payload_bytes < 8 )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid CVAR_SET payload" );
			return;
		}
		uint32_t nlen = 0, vlen = 0;
		memcpy( &nlen, payloadBuf.data(), 4 );
		memcpy( &vlen, payloadBuf.data() + 4, 4 );
		if( 8u + nlen + vlen > hdr.payload_bytes )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Truncated CVAR_SET" );
			return;
		}
		std::string name( ( const char* )( payloadBuf.data() + 8 ), nlen );
		std::string val( ( const char* )( payloadBuf.data() + 8 + nlen ), vlen );
		if( IsBlockedBridgeCVar( name.c_str() ) )
		{
			SendOk( hdr.seq );
			return;
		}
		if( idStr::Icmp( name.c_str(), "r_antiAliasing" ) == 0 && atoi( val.c_str() ) == 1 )
		{
			// Clamp SSAA (1.5x depth mismatch) to MSAA 4x in bridge mode
			val = "4";
		}
		cvarSystem->SetCVarString( name.c_str(), val.c_str() );
		SendOk( hdr.seq );
	}

	void HandleCvarGet( const srb_msg_header_t& hdr )
	{
		std::string name( ( const char* )payloadBuf.data(), payloadBuf.size() );
		const char* val = cvarSystem->GetCVarString( name.c_str() );
		if( !val ) val = "";
		SendReply( hdr.seq, SRB_OP_REPLY_CVAR, val, ( uint32_t )strlen( val ) );
	}

	void InvalidateAfterDeclChange( declType_t type, const idDecl* specificDecl )
	{
		backEnd.DropBindingSets();
		if( type == DECL_MATERIAL || type == DECL_SKIN || type == DECL_PARTICLE || type == DECL_MAX_TYPES )
		{
			R_SsrRtRequestWorldFlush();
			if( renderWorld != NULL )
			{
				renderWorld->RegenerateWorld();
			}
		}
		if( type == DECL_FX || type == DECL_MAX_TYPES )
		{
			const int t = ( lastLightTickMs >= 0 ) ? lastLightTickMs : 0;
			const idDeclFX* fxDecl = ( specificDecl != NULL && type == DECL_FX ) ? static_cast<const idDeclFX*>( specificDecl ) : NULL;
			for( auto& kv : objects )
			{
				if( kv.second.fxRunner != NULL )
				{
					kv.second.fxRunner->OnDeclReloaded( fxDecl, t );
				}
			}
		}
	}

	void HandleReloadDecl( const srb_msg_header_t& hdr )
	{
		if( hdr.payload_bytes < sizeof( srb_wire_reload_req_t ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid RELOAD_DECL payload" );
			return;
		}
		srb_wire_reload_req_t req;
		memcpy( &req, payloadBuf.data(), sizeof( req ) );
		if( sizeof( req ) + req.name_len > hdr.payload_bytes )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Truncated RELOAD_DECL" );
			return;
		}
		WaitGpuIdle();
		if( req.all )
		{
			declManager->Reload( req.force != 0 );
		}
		else
		{
			std::string path( ( const char* )( payloadBuf.data() + sizeof( req ) ), req.name_len );
			declManager->ReloadFile( path.c_str(), req.force != 0 );
		}
		if( !liveImageOverrides.empty() )
		{
			ReapplyLiveImageOverrides();
		}
		InvalidateAfterDeclChange( DECL_MAX_TYPES, NULL );
		SendOk( hdr.seq );
	}

	void HandleOverrideDecl( const srb_msg_header_t& hdr )
	{
		if( hdr.payload_bytes < sizeof( srb_wire_override_decl_hdr_t ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid OVERRIDE_DECL payload" );
			return;
		}
		srb_wire_override_decl_hdr_t req;
		memcpy( &req, payloadBuf.data(), sizeof( req ) );
		if( sizeof( req ) + req.name_len + req.text_len > hdr.payload_bytes )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Truncated OVERRIDE_DECL" );
			return;
		}
		const declType_t dtype = MapSrbDeclType( req.decl_type );
		if( dtype == DECL_MAX_TYPES )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Unsupported decl type" );
			return;
		}
		std::string name( ( const char* )( payloadBuf.data() + sizeof( req ) ), req.name_len );
		std::string key = std::to_string( ( int )dtype ) + ":" + name;

		WaitGpuIdle();
		const idDecl* foundDecl = declManager->FindType( dtype, name.c_str(), false );
		if( req.revert )
		{
			auto it = declBackups.find( key );
			if( foundDecl != NULL && it != declBackups.end() )
			{
				idDecl* decl = const_cast<idDecl*>( foundDecl );
				decl->SetText( it->second.originalText.c_str() );
				decl->Invalidate();
				decl->EnsureNotPurged();
				declBackups.erase( it );
				if( dtype == DECL_MATERIAL && !liveImageOverrides.empty() )
				{
					ReapplyLiveImageOverrides();
				}
				InvalidateAfterDeclChange( dtype, foundDecl );
			}
			SendOk( hdr.seq );
			return;
		}

		if( foundDecl == NULL )
		{
			foundDecl = declManager->CreateNewDecl( dtype, name.c_str(), "_srb_virtual" );
		}
		if( foundDecl == NULL )
		{
			SendError( hdr.seq, SRB_ERR_NOT_FOUND, "Unable to find or create decl" );
			return;
		}
		idDecl* decl = const_cast<idDecl*>( foundDecl );
		if( declBackups.find( key ) == declBackups.end() )
		{
			DeclBackup bak;
			bak.type = dtype;
			bak.name = name.c_str();
			const int oldLen = decl->GetTextLength();
			if( oldLen > 0 )
			{
				std::vector<char> tmp( ( size_t )oldLen + 1u );
				decl->GetText( tmp.data() );
				tmp[oldLen] = '\0';
				bak.originalText = tmp.data();
			}
			declBackups[key] = bak;
		}
		std::string newText( ( const char* )( payloadBuf.data() + sizeof( req ) + req.name_len ), req.text_len );
		decl->SetText( newText.c_str() );
		decl->Invalidate();
		decl->EnsureNotPurged();
		if( dtype == DECL_MATERIAL && !liveImageOverrides.empty() )
		{
			ReapplyLiveImageOverrides();
		}
		InvalidateAfterDeclChange( dtype, foundDecl );
		SendOk( hdr.seq );
	}

	void DrainImageGarbageAfterIdle()
	{
#if defined( USE_AMD_ALLOCATOR )
		for( int i = 0; i < NUM_FRAME_DATA; ++i )
		{
			idImage::EmptyGarbage();
		}
#endif
	}

	void FlushImageInvalidationsAndGarbage()
	{
		// Drop all NVRHI binding sets and SSR-RT texture table references while GPU is idle
		// before retiring command buffers and destroying VMA VkImages (VUID-vkDestroyImage-image-01000).
		backEnd.DropBindingSets();
		backEnd.SsrRtFlushImagesNow();
		if( deviceManager != nullptr && deviceManager->GetDevice() != nullptr )
		{
			deviceManager->GetDevice()->runGarbageCollection();
		}
		DrainImageGarbageAfterIdle();
	}

	void ResolveMaterialTexelSize( const idMaterial* mat, nvrhi::ICommandList* uploadCmd, int& outW, int& outH )
	{
		outW = 64;
		outH = 64;
		if( mat == NULL )
		{
			return;
		}
		idImage* img = mat->GetEditorImage();
		if( const LiveImageOverrideEntry* ov = FindOverrideFor( img ) )
		{
			outW = ov->width;
			outH = ov->height;
			return;
		}
		if( img != NULL && img->GetUploadWidth() == 0 && uploadCmd != nullptr )
		{
			img->ActuallyLoadImage( false, uploadCmd );
		}
		if( img == NULL || img->IsDefaulted() || img->GetUploadWidth() <= 0 || img->GetUploadHeight() <= 0 )
		{
			img = NULL;
			const int numStages = mat->GetNumStages();
			for( int i = 0; i < numStages; i++ )
			{
				const shaderStage_t* st = mat->GetStage( i );
				if( st != NULL && st->lighting == SL_DIFFUSE && st->texture.image != NULL )
				{
					img = st->texture.image;
					if( const LiveImageOverrideEntry* ov = FindOverrideFor( img ) )
					{
						outW = ov->width;
						outH = ov->height;
						return;
					}
					if( img->GetUploadWidth() == 0 && uploadCmd != nullptr )
					{
						img->ActuallyLoadImage( false, uploadCmd );
					}
					if( !img->IsDefaulted() && img->GetUploadWidth() > 0 && img->GetUploadHeight() > 0 )
					{
						break;
					}
					img = NULL;
				}
			}
		}
		if( img != NULL && img->GetUploadWidth() > 0 && img->GetUploadHeight() > 0 )
		{
			outW = img->GetUploadWidth();
			outH = img->GetUploadHeight();
		}
	}

	std::unordered_set<const idImage*> BuildReferencedCoverageImageSet() const
	{
		std::unordered_set<const idImage*> referenced;
		if( declManager == NULL )
		{
			return referenced;
		}
		const int numMats = declManager->GetNumDecls( DECL_MATERIAL );
		for( int i = 0; i < numMats; ++i )
		{
			const idDecl* d = declManager->DeclByIndex( DECL_MATERIAL, i, false );
			if( d == NULL || d->GetState() != DS_PARSED )
			{
				continue;
			}
			const idMaterial* mat = static_cast<const idMaterial*>( d );
			const int numStages = mat->GetNumStages();
			for( int s = 0; s < numStages; ++s )
			{
				const shaderStage_t* stage = mat->GetStage( s );
				if( stage != NULL && stage->texture.image != NULL && stage->texture.image->GetUsage() == TD_COVERAGE )
				{
					referenced.insert( stage->texture.image );
				}
			}
		}
		return referenced;
	}

	const LiveImageOverrideEntry* FindOverrideFor( const idImage* img ) const
	{
		if( img == NULL || img->IsGenerated() || img->GetCubeFiles() != CF_2D || liveImageOverrides.empty() )
		{
			return NULL;
		}
		const idStr cur = StripExtensionLower( img->GetName() );
		if( IsSpecularRmaoUsage( img ) )
		{
			idStr rmaoKey, sKey;
			if( GetSpecularRmaoPair( cur, rmaoKey, sKey ) )
			{
				auto itRmao = liveImageOverrides.find( rmaoKey.c_str() );
				if( itRmao != liveImageOverrides.end() && itRmao->second.width > 0 && itRmao->second.height > 0 && !itRmao->second.rgba8.empty() )
				{
					return &itRmao->second;
				}
				auto itS = liveImageOverrides.find( sKey.c_str() );
				if( itS != liveImageOverrides.end() && itS->second.width > 0 && itS->second.height > 0 && !itS->second.rgba8.empty() )
				{
					return &itS->second;
				}
				return NULL;
			}
		}
		auto it = liveImageOverrides.find( cur.c_str() );
		if( it == liveImageOverrides.end() )
		{
			const idStr alias = GetImageAlias( cur );
			if( !alias.IsEmpty() )
			{
				it = liveImageOverrides.find( alias.c_str() );
			}
		}
		if( it != liveImageOverrides.end() && it->second.width > 0 && it->second.height > 0 && !it->second.rgba8.empty() )
		{
			return &it->second;
		}
		return NULL;
	}

	void EraseLiveOverrideKey( const std::string& key )
	{
		auto it = liveImageOverrides.find( key );
		if( it != liveImageOverrides.end() )
		{
			const size_t sz = it->second.rgba8.size();
			liveOverrideBytes = ( liveOverrideBytes >= sz ) ? ( liveOverrideBytes - sz ) : 0u;
			liveImageOverrides.erase( it );
		}
	}

	void EvictLiveOverridesToBudget( const std::string& protectedKey )
	{
		static const size_t kMaxLiveOverrideBytes = 512ULL << 20;
		while( liveOverrideBytes > kMaxLiveOverrideBytes && liveImageOverrides.size() > 1u )
		{
			auto victim = liveImageOverrides.end();
			for( auto it = liveImageOverrides.begin(); it != liveImageOverrides.end(); ++it )
			{
				if( it->first == protectedKey )
				{
					continue;
				}
				if( victim == liveImageOverrides.end() || it->second.lruSeq < victim->second.lruSeq )
				{
					victim = it;
				}
			}
			if( victim == liveImageOverrides.end() )
			{
				break;
			}
			const size_t sz = victim->second.rgba8.size();
			liveOverrideBytes = ( liveOverrideBytes >= sz ) ? ( liveOverrideBytes - sz ) : 0u;
			liveImageOverrides.erase( victim );
		}
	}

	void HandleReloadImage( const srb_msg_header_t& hdr )
	{
		if( hdr.payload_bytes < sizeof( srb_wire_reload_req_t ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid RELOAD_IMAGE payload" );
			return;
		}
		srb_wire_reload_req_t req;
		memcpy( &req, payloadBuf.data(), sizeof( req ) );
		if( sizeof( req ) + req.name_len > hdr.payload_bytes )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Truncated RELOAD_IMAGE" );
			return;
		}
		WaitGpuIdle();
		if( req.all )
		{
			// Evaluate active override state BEFORE clearing cache so force=0 still restores disk content.
			for( int i = 0; i < globalImages->images.Num(); i++ )
			{
				idImage* img = globalImages->images[i];
				if( img == NULL || img->IsGenerated() || img->GetName()[0] == '_' )
				{
					continue;
				}
				const bool hadOverride = ( appliedOverrideGen.erase( img ) > 0 ) || ( FindOverrideFor( img ) != NULL );
				img->Reload( ( req.force != 0 ) || hadOverride, nullptr );
			}
			liveImageOverrides.clear();
			liveOverrideBytes = 0u;
			appliedOverrideGen.clear();
			globalImages->LoadDeferredImages();
			WaitGpuIdle();
			FlushImageInvalidationsAndGarbage();
		}
		else
		{
			std::string rawName( ( const char* )( payloadBuf.data() + sizeof( req ) ), req.name_len );
			const idStr needle = StripExtensionLower( rawName.c_str() );
			const idStr aliasNeedle = GetImageAlias( needle );
			idStr needleRmao, needleS;
			const bool needleIsSpecPair = GetSpecularRmaoPair( needle, needleRmao, needleS );

			// Snapshot which images were driven by overrides before erasing only the requested key (+ _white/_black twin).
			std::vector<std::pair<idImage*, bool>> toReload;
			for( int i = 0; i < globalImages->images.Num(); i++ )
			{
				idImage* img = globalImages->images[i];
				if( img == NULL || img->IsGenerated() ) continue;
				const idStr cur = StripExtensionLower( img->GetName() );
				bool matched = ( cur == needle ) || ( !aliasNeedle.IsEmpty() && cur == aliasNeedle );
				if( !matched && needleIsSpecPair && img->GetCubeFiles() == CF_2D && IsSpecularRmaoUsage( img ) )
				{
					matched = ( cur == needleRmao || cur == needleS );
				}
				if( matched )
				{
					const bool hadOverride = ( appliedOverrideGen.find( img ) != appliedOverrideGen.end() ) || ( FindOverrideFor( img ) != NULL );
					toReload.emplace_back( img, hadOverride );
				}
			}

			EraseLiveOverrideKey( needle.c_str() );
			if( !aliasNeedle.IsEmpty() )
			{
				EraseLiveOverrideKey( aliasNeedle.c_str() );
			}

			uploadCmdList->open();
			for( const auto& item : toReload )
			{
				idImage* img = item.first;
				// If a partner _s/_rmao override still applies to this specular image, reapply it instead of wiping it.
				if( const LiveImageOverrideEntry* remainingOv = FindOverrideFor( img ) )
				{
					img->UploadLiveOverrideRGBA8( remainingOv->rgba8.data(), remainingOv->width, remainingOv->height, uploadCmdList );
					appliedOverrideGen[img] = remainingOv->generation;
				}
				else
				{
					appliedOverrideGen.erase( img );
					img->Reload( ( req.force != 0 ) || item.second, uploadCmdList );
				}
			}
			uploadCmdList->close();
			deviceManager->GetDevice()->executeCommandList( uploadCmdList );
			globalImages->LoadDeferredImages();
			WaitGpuIdle();
			FlushImageInvalidationsAndGarbage();
		}
		SendOk( hdr.seq );
	}

	void ReapplyLiveImageOverrides()
	{
		if( liveImageOverrides.empty() )
		{
			return;
		}
		bool builtCoverageSet = false;
		std::unordered_set<const idImage*> referencedCoverage;
		std::vector<idImage*> orphanCoverage;
		std::vector<std::pair<idImage*, const LiveImageOverrideEntry*>> pending;

		for( int i = 0; i < globalImages->images.Num(); i++ )
		{
			idImage* img = globalImages->images[i];
			const LiveImageOverrideEntry* entry = FindOverrideFor( img );
			if( entry == NULL )
			{
				continue;
			}
			if( img->GetUsage() == TD_COVERAGE )
			{
				if( !builtCoverageSet )
				{
					referencedCoverage = BuildReferencedCoverageImageSet();
					builtCoverageSet = true;
				}
				if( referencedCoverage.find( img ) == referencedCoverage.end() )
				{
					orphanCoverage.push_back( img );
					continue;
				}
			}
			auto genIt = appliedOverrideGen.find( img );
			if( img->IsLoaded() && !img->IsDefaulted() && genIt != appliedOverrideGen.end() && genIt->second == entry->generation )
			{
				continue;
			}
			pending.emplace_back( img, entry );
		}
		if( pending.empty() && orphanCoverage.empty() )
		{
			return;
		}
		WaitGpuIdle();
		for( idImage* img : orphanCoverage )
		{
			img->PurgeForReload();
			appliedOverrideGen.erase( img );
		}
		if( !pending.empty() )
		{
			uploadCmdList->open();
			for( const auto& item : pending )
			{
				item.first->UploadLiveOverrideRGBA8( item.second->rgba8.data(), item.second->width, item.second->height, uploadCmdList );
				appliedOverrideGen[item.first] = item.second->generation;
			}
			uploadCmdList->close();
			deviceManager->GetDevice()->executeCommandList( uploadCmdList );
			WaitGpuIdle();
		}
		FlushImageInvalidationsAndGarbage();
	}

	void HandleOverrideImage( const srb_msg_header_t& hdr )
	{
		if( hdr.payload_bytes < sizeof( srb_wire_override_image_hdr_t ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid OVERRIDE_IMAGE payload" );
			return;
		}
		srb_wire_override_image_hdr_t req;
		memcpy( &req, payloadBuf.data(), sizeof( req ) );
		if( req.revert == 0 )
		{
			const uint32_t maxDim = ( glConfig.maxTextureSize2D > 0 ) ? ( uint32_t )glConfig.maxTextureSize2D : 16384u;
			if( req.width == 0 || req.height == 0 || req.width > maxDim || req.height > maxDim )
			{
				SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid OVERRIDE_IMAGE dimensions" );
				return;
			}
		}
		const size_t pixBytes = req.revert ? 0u : ( size_t )req.width * ( size_t )req.height * 4u;
		if( sizeof( req ) + req.name_len + pixBytes > hdr.payload_bytes )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Truncated OVERRIDE_IMAGE" );
			return;
		}
		std::string rawName( ( const char* )( payloadBuf.data() + sizeof( req ) ), req.name_len );
		const idStr needle = StripExtensionLower( rawName.c_str() );
		const idStr aliasNeedle = GetImageAlias( needle );
		idStr needleRmao, needleS;
		const bool needleIsSpecPair = GetSpecularRmaoPair( needle, needleRmao, needleS );
		const byte* pixels = req.revert ? NULL : ( payloadBuf.data() + sizeof( req ) + req.name_len );

		if( req.revert != 0 )
		{
			EraseLiveOverrideKey( needle.c_str() );
			if( !aliasNeedle.IsEmpty() )
			{
				EraseLiveOverrideKey( aliasNeedle.c_str() );
			}
		}
		else
		{
			// Reuse existing map entry buffer to avoid peak 3x memory spike during overwrite.
			const std::string keyStr( needle.c_str() );
			LiveImageOverrideEntry& entry = liveImageOverrides[keyStr];
			const size_t oldSz = entry.rgba8.size();
			liveOverrideBytes = ( liveOverrideBytes >= oldSz ) ? ( liveOverrideBytes - oldSz ) : 0u;
			entry.rgba8.clear();
			entry.rgba8.resize( pixBytes );
			if( pixBytes > 0 )
			{
				memcpy( entry.rgba8.data(), pixels, pixBytes );
			}
			entry.width = ( int )req.width;
			entry.height = ( int )req.height;
			entry.generation = nextOverrideGen++;
			entry.lruSeq = nextOverrideLru++;
			liveOverrideBytes += pixBytes;
			if( !aliasNeedle.IsEmpty() )
			{
				EraseLiveOverrideKey( aliasNeedle.c_str() );
			}
			EvictLiveOverridesToBudget( keyStr );
		}

		WaitGpuIdle();
		bool builtCoverageSet = false;
		std::unordered_set<const idImage*> referencedCoverage;
		bool purgedOrphanCoverage = false;
		bool reloadedAny = false;
		std::vector<std::pair<idImage*, const LiveImageOverrideEntry*>> matched;

		for( int i = 0; i < globalImages->images.Num(); i++ )
		{
			idImage* img = globalImages->images[i];
			if( img == NULL || img->IsGenerated() || img->GetCubeFiles() != CF_2D ) continue;
			const idStr cur = StripExtensionLower( img->GetName() );
			bool isCandidate = ( cur == needle ) || ( !aliasNeedle.IsEmpty() && cur == aliasNeedle );
			if( !isCandidate && needleIsSpecPair && IsSpecularRmaoUsage( img ) )
			{
				isCandidate = ( cur == needleRmao || cur == needleS );
			}
			if( !isCandidate )
			{
				continue;
			}
			if( img->GetUsage() == TD_COVERAGE )
			{
				if( !builtCoverageSet )
				{
					referencedCoverage = BuildReferencedCoverageImageSet();
					builtCoverageSet = true;
				}
				if( referencedCoverage.find( img ) == referencedCoverage.end() )
				{
					img->PurgeForReload();
					appliedOverrideGen.erase( img );
					purgedOrphanCoverage = true;
					continue;
				}
			}
			const LiveImageOverrideEntry* effectiveOv = FindOverrideFor( img );
			if( effectiveOv != NULL )
			{
				auto genIt = appliedOverrideGen.find( img );
				if( img->IsLoaded() && !img->IsDefaulted() && genIt != appliedOverrideGen.end() && genIt->second == effectiveOv->generation )
				{
					continue;
				}
				matched.emplace_back( img, effectiveOv );
			}
			else if( req.revert != 0 )
			{
				appliedOverrideGen.erase( img );
				if( !img->IsDefaulted() )
				{
					matched.emplace_back( img, ( const LiveImageOverrideEntry* )NULL );
				}
			}
		}

		if( !matched.empty() )
		{
			uploadCmdList->open();
			for( const auto& item : matched )
			{
				idImage* img = item.first;
				if( item.second != NULL )
				{
					img->UploadLiveOverrideRGBA8( item.second->rgba8.data(), item.second->width, item.second->height, uploadCmdList );
					appliedOverrideGen[img] = item.second->generation;
				}
				else
				{
					img->Reload( true, uploadCmdList );
					reloadedAny = true;
				}
			}
			uploadCmdList->close();
			deviceManager->GetDevice()->executeCommandList( uploadCmdList );
			if( reloadedAny )
			{
				globalImages->LoadDeferredImages();
			}
			WaitGpuIdle();
			FlushImageInvalidationsAndGarbage();
		}
		else if( purgedOrphanCoverage )
		{
			FlushImageInvalidationsAndGarbage();
		}
		SendOk( hdr.seq );
	}

	void TickSceneAt( int timeMs )
	{
		const int dtMs = ( lastLightTickMs >= 0 ) ? Max( 0, timeMs - lastLightTickMs ) : 16;
		lastLightTickMs = timeMs;

		for( auto& kv : objects )
		{
			BridgeObjectEntry& e = kv.second;
			if( e.fxRunner != NULL )
			{
				e.fxRunner->Tick( timeMs );
			}
			if( e.kind == SRB_OBJ_LIGHT && e.handle != -1 )
			{
				if( e.lightParms.emitter.enabled && e.lightParms.emitter.effect != EME_NONE )
				{
					const float mult = EM_EffectMultiplier( e.lightParms.emitter, timeMs, dtMs );
					e.lightParms.shaderParms[SHADERPARM_RED]   = e.lightBaseColor.x * mult;
					e.lightParms.shaderParms[SHADERPARM_GREEN] = e.lightBaseColor.y * mult;
					e.lightParms.shaderParms[SHADERPARM_BLUE]  = e.lightBaseColor.z * mult;
					renderWorld->UpdateLightDef( e.handle, &e.lightParms );
					if( e.auxEntityHandle != -1 )
					{
						e.entityParms.shaderParms[SHADERPARM_RED]   = e.lightParms.shaderParms[SHADERPARM_RED];
						e.entityParms.shaderParms[SHADERPARM_GREEN] = e.lightParms.shaderParms[SHADERPARM_GREEN];
						e.entityParms.shaderParms[SHADERPARM_BLUE]  = e.lightParms.shaderParms[SHADERPARM_BLUE];
						renderWorld->UpdateEntityDef( e.auxEntityHandle, &e.entityParms );
					}
				}
				else if( !EM_ShadesAsEmitter( e.lightParms.emitter ) && !e.lightStyleStr.IsEmpty() )
				{
					const int len = e.lightStyleStr.Length();
					const double fpos = ( double )Max( 0, timeMs ) / ( double )Max( 1, e.lightStyleFrameTimeMs );
					const int idx0 = ( ( int )fpos ) % len;
					const int idx1 = ( idx0 + 1 ) % len;
					const float frac = ( float )( fpos - floor( fpos ) );
					const float lastch = ( float )( e.lightStyleStr[idx0] - 'a' );
					const float nextch = ( float )( e.lightStyleStr[idx1] - 'a' );
					const float lightval = idMath::ClampFloat( 0.0f, 20.0f, ( lastch * ( 1.0f - frac ) + nextch * frac ) * 0.071429f );
					e.lightParms.lightRadius = e.lightBaseRadius * lightval;
					renderWorld->UpdateLightDef( e.handle, &e.lightParms );
				}
			}
		}

		if( decalsDirty )
		{
			RefreshWorldDecals( timeMs );
		}

		if( worldBoundsDirty && renderWorld != NULL )
		{
			idBounds wb;
			wb.Clear();
			for( const auto& kv : meshes )
			{
				if( !kv.second.worldBounds.IsCleared() ) wb.AddBounds( kv.second.worldBounds );
			}
			for( const auto& kv : objects )
			{
				if( !kv.second.worldBounds.IsCleared() ) wb.AddBounds( kv.second.worldBounds );
			}
			if( wb.IsCleared() )
			{
				wb = idBounds( idVec3( -16384.0f, -16384.0f, -16384.0f ), idVec3( 16384.0f, 16384.0f, 16384.0f ) );
			}
			else
			{
				wb.ExpandSelf( 2048.0f );
			}
			renderWorld->SetExternalBridgeWorldBounds( wb );
			worldBoundsDirty = false;
		}
	}

	void HandleRenderFrame( const srb_msg_header_t& hdr )
	{
		if( hdr.payload_bytes < sizeof( srb_wire_render_req_t ) )
		{
			SendError( hdr.seq, SRB_ERR_INVALID_ARG, "Invalid RENDER_FRAME payload" );
			return;
		}
		srb_wire_render_req_t req;
		memcpy( &req, payloadBuf.data(), sizeof( req ) );

		if( !EnsureShmAndStaging( width, height ) )
		{
			SendError( hdr.seq, SRB_ERR_GPU_ERROR, "Failed to allocate SHM or staging textures" );
			return;
		}

		const float zNear = ( std::isfinite( req.cam.z_near ) && req.cam.z_near > 0.01f )
			? idMath::ClampFloat( 0.01f, 200.0f, req.cam.z_near )
			: 1.0f;
		cvarSystem->SetCVarFloat( "r_znear", zNear );

		const int safeTimeMs = ( int )Min<uint64_t>( req.cam.time_ms, ( uint64_t )0x7FFFFFFEu );
		TickSceneAt( safeTimeMs );

		auto finiteOr = []( float v, float defVal ) -> float {
			return std::isfinite( v ) ? v : defVal;
		};

		renderView_t rv;
		memset( &rv, 0, sizeof( rv ) );
		rv.viewID = 0;
		rv.fov_x = ( std::isfinite( req.cam.fov_x_deg ) && req.cam.fov_x_deg > 1.0f && req.cam.fov_x_deg < 179.0f ) ? req.cam.fov_x_deg : 90.0f;
		rv.fov_y = ( std::isfinite( req.cam.fov_y_deg ) && req.cam.fov_y_deg > 1.0f && req.cam.fov_y_deg < 179.0f ) ? req.cam.fov_y_deg : 60.0f;
		rv.vieworg.Set(
			finiteOr( req.cam.origin[0], 0.0f ),
			finiteOr( req.cam.origin[1], 0.0f ),
			finiteOr( req.cam.origin[2], 0.0f ) );
		rv.vieworg_weapon = rv.vieworg;

		// Validate & Gram-Schmidt orthonormalize camera basis to guarantee non-singular view/unprojection matrices
		idVec3 fwd(
			finiteOr( req.cam.forward[0], 1.0f ),
			finiteOr( req.cam.forward[1], 0.0f ),
			finiteOr( req.cam.forward[2], 0.0f ) );
		if( fwd.Normalize() < 1e-5f )
		{
			fwd.Set( 1.0f, 0.0f, 0.0f );
		}
		idVec3 upIn(
			finiteOr( req.cam.up[0], 0.0f ),
			finiteOr( req.cam.up[1], 0.0f ),
			finiteOr( req.cam.up[2], 1.0f ) );
		if( upIn.Normalize() < 1e-5f )
		{
			upIn.Set( 0.0f, 0.0f, 1.0f );
		}
		idVec3 left = upIn.Cross( fwd );
		if( left.Normalize() < 1e-5f )
		{
			const idVec3 altUp = ( idMath::Fabs( fwd.z ) < 0.9f ) ? idVec3( 0.0f, 0.0f, 1.0f ) : idVec3( 0.0f, 1.0f, 0.0f );
			left = altUp.Cross( fwd );
			left.Normalize();
		}
		idVec3 up = fwd.Cross( left );
		up.Normalize();

		rv.viewaxis[0] = fwd;
		rv.viewaxis[1] = left;
		rv.viewaxis[2] = up;
		rv.time[0] = safeTimeMs;
		rv.time[1] = safeTimeMs;
		rv.exposureStops = finiteOr( req.cam.exposure_stops, 0.0f );
		for( int i = 0; i < 8; i++ )
		{
			rv.shaderParms[i] = finiteOr( req.cam.global_parms[i], 0.0f );
		}

		// ALWAYS set RDF_MAINVIEW so VolumetricFog, Bloom, MSAA, SSR, RT SSR, ColorLut, FilmFinish stay active!
		rv.rdflags = RDF_MAINVIEW;
		if( ( req.cam.rdflags & SRB_RDF_NOSHADOWS ) != 0 ) rv.rdflags |= RDF_NOSHADOWS;
		if( ( req.cam.rdflags & SRB_RDF_NOAMBIENT ) != 0 ) rv.rdflags |= RDF_NOAMBIENT;
		if( ( req.cam.rdflags & SRB_RDF_NOFOG ) != 0 )     rv.rdflags |= RDF_NOFOG;

		const bool wantDepth = ( req.flags & SRB_FRAME_WANT_DEPTH ) != 0;

		idRenderBackend::BridgeFrameCaptureState cap;
		cap.active            = true;
		cap.wantDepth         = wantDepth;
		cap.capturedThisFrame = false;
		cap.width             = width;
		cap.height            = height;
		cap.effectiveZNear    = r_znear.GetFloat();
		cap.colorStaging      = colorStaging.Get();
		cap.depthStaging      = wantDepth ? depthStaging.Get() : nullptr;

		backEnd.SetBridgeFrameCapture( &cap );
		renderWorld->RenderScene( &rv );
		const emptyCommand_t* cmds = renderSystem->SwapCommandBuffers_FinishCommandBuffers();
		renderSystem->RenderCommandBuffers( cmds );
		uint64 gpuUs = 0;
		renderSystem->SwapCommandBuffers_FinishRendering( NULL, NULL, NULL, &gpuUs, NULL, NULL );
		backEnd.SetBridgeFrameCapture( nullptr );

		++frameSeq;
		DrainRetiredModels( false );

		const uint32_t slot = shmSlot;
		shmSlot = ( shmSlot + 1u ) % SRB_SHM_NUM_SLOTS;

		const uint32_t colorPitch = width * 4u;
		const uint32_t depthPitch = width * 4u;
		const uint64_t slotStride = ( uint64_t )colorPitch * height + ( uint64_t )depthPitch * height;
		const uint64_t colorOff   = ( uint64_t )slot * slotStride;
		const uint64_t depthOff   = colorOff + ( uint64_t )colorPitch * height;

		nvrhi::IDevice* dev = deviceManager->GetDevice();
		if( cap.capturedThisFrame )
		{
			size_t srcPitch = 0;
			const void* mapped = dev->mapStagingTexture( colorStaging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &srcPitch );
			if( mapped != nullptr )
			{
				const uint8_t* src = ( const uint8_t* )mapped;
				uint8_t* dst = shmBase + colorOff;
				for( uint32_t y = 0; y < height; ++y )
				{
					memcpy( dst + ( size_t )y * colorPitch, src + ( size_t )y * srcPitch, colorPitch );
				}
				dev->unmapStagingTexture( colorStaging );
			}
			else
			{
				memset( shmBase + colorOff, 0, ( size_t )colorPitch * height );
			}

			if( wantDepth )
			{
				size_t dPitch = 0;
				const void* dMapped = dev->mapStagingTexture( depthStaging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &dPitch );
				if( dMapped != nullptr )
				{
					const uint8_t* src = ( const uint8_t* )dMapped;
					uint8_t* dst = shmBase + depthOff;
					for( uint32_t y = 0; y < height; ++y )
					{
						memcpy( dst + ( size_t )y * depthPitch, src + ( size_t )y * dPitch, depthPitch );
					}
					dev->unmapStagingTexture( depthStaging );
				}
				else
				{
					memset( shmBase + depthOff, 0, ( size_t )depthPitch * height );
				}
			}
		}
		else
		{
			memset( shmBase + colorOff, 0, ( size_t )colorPitch * height );
			if( wantDepth )
			{
				memset( shmBase + depthOff, 0, ( size_t )depthPitch * height );
			}
		}

		srb_wire_frame_reply_t rep;
		memset( &rep, 0, sizeof( rep ) );
		rep.width            = width;
		rep.height           = height;
		rep.color_pitch      = colorPitch;
		rep.depth_pitch      = depthPitch;
		rep.has_depth        = wantDepth ? 1u : 0u;
		rep.shm_generation   = shmGeneration;
		rep.slot_index       = slot;
		rep.reversed_z       = ID_REVERSED_Z ? 1u : 0u;
		rep.top_down         = 1u;
		rep.effective_z_near = cap.effectiveZNear;
		rep.jitter_px[0]     = cap.jitterPx[0];
		rep.jitter_px[1]     = cap.jitterPx[1];
		rep.frame_seq        = frameSeq;
		rep.gpu_time_us      = ( uint32_t )gpuUs;
		rep.num_lights       = cap.numLights;
		rep.num_draws        = cap.numDraws;
		rep.color_offset     = colorOff;
		rep.depth_offset     = depthOff;
		rep.shm_total_bytes  = shmTotalBytes;
		idStr::Copynz( rep.shm_name, shmName, sizeof( rep.shm_name ) );

		SendReply( hdr.seq, SRB_OP_REPLY_FRAME, &rep, sizeof( rep ) );
	}

	void Shutdown()
	{
		ClearSceneObjects();
		liveImageOverrides.clear();
		appliedOverrideGen.clear();
		liveOverrideBytes = 0u;
		colorStaging = nullptr;
		depthStaging = nullptr;
		uploadCmdList = nullptr;
		if( renderWorld != NULL )
		{
			renderSystem->FreeRenderWorld( renderWorld );
			renderWorld = NULL;
		}
#if defined(_WIN32)
		DestroyShm();
		if( pipe != INVALID_HANDLE_VALUE )
		{
			CloseHandle( pipe );
			pipe = INVALID_HANDLE_VALUE;
		}
#endif
	}

#if defined(_WIN32)
	HANDLE pipe;
	HANDLE shmHandle;
#endif
	idRenderWorld*                                   renderWorld;
	nvrhi::CommandListHandle                         uploadCmdList;
	nvrhi::StagingTextureHandle                      colorStaging;
	nvrhi::StagingTextureHandle                      depthStaging;
	uint32_t                                         width;
	uint32_t                                         height;
	uint64_t                                         frameSeq;
	uint32_t                                         shmGeneration;
	uint32_t                                         shmSlot;
	uint64_t                                         shmTotalBytes;
	uint8_t*                                         shmBase;
	char                                             shmName[128] = {};
	std::vector<uint8_t>                             payloadBuf;
	std::unordered_map<uint64_t, BridgeMeshEntry>    meshes;
	std::unordered_map<uint64_t, BridgeObjectEntry>  objects;
	std::unordered_set<idRenderModel*>               uploadedSharedModels;
	std::vector<RetiredModel>                        retiredModels;
	std::unordered_map<std::string, DeclBackup>              declBackups;
	std::unordered_map<std::string, LiveImageOverrideEntry>  liveImageOverrides;
	std::unordered_map<idImage*, uint64_t>                   appliedOverrideGen;
	uint64_t                                                 nextOverrideGen = 1;
	uint64_t                                                 nextOverrideLru = 1;
	size_t                                                   liveOverrideBytes = 0;
	bool                                             worldBoundsDirty;
	bool                                             decalsDirty = false;
	float                                            maxVisDistScale;
	float                                            minVisPixelsScale;
	int                                              lastLightTickMs;
	size_t                                           deadStaticBytes;
};

} // anonymous namespace

#endif // defined( _WIN32 )

// Capability marker embedded in .rdata so external tools can verify --render-bridge
// support in ~2ms without spawning the binary.
extern "C" const char SRB_ENGINE_CAPABILITY_MARKER[] =
	"SINK_RENDER_BRIDGE_CAPS_V1\0api=1;wire=1;cli=--render-bridge;shaders=renderprogs2/spirv_rz\0";

void SRB_RunBridgeServer( const char* pipeName )
{
	volatile char keepMarker = SRB_ENGINE_CAPABILITY_MARKER[0];
	( void )keepMarker;
#if defined( _WIN32 )
	BridgeServer server;
	server.Run( pipeName );
#else
	( void )pipeName;
	fprintf( stderr, "[SinkRenderBridge] --render-bridge is currently supported on Windows only.\n" );
	fflush( stderr );
#endif
}
