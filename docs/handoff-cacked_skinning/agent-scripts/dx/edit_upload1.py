# one-off: the image manager's upload list: big chunks on D3D12 as on Vulkan, executed every 32 MiB, released after each use
nl = "\r\n"
N = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo"
def edit(p, pairs):
    s = open(N + p, encoding="latin-1", newline="").read()
    assert "\r\n" in s, p
    for old, new in pairs:
        old = old.replace("\n", nl); new = new.replace("\n", nl)
        assert s.count(old) == 1, (p, s.count(old), old[:90])
        s = s.replace(old, new)
    open(N + p, "w", encoding="latin-1", newline="").write(s)

edit(r"\renderer\Image.h", [
('''	void				LoadDeferredImages( nvrhi::ICommandList* commandList = nullptr );

	// built-in images''', '''	void				LoadDeferredImages( nvrhi::ICommandList* commandList = nullptr );

	// the manager's own upload list, for the length of one load ( ImageManager.cpp: BeginUploads )
	void				BeginUploads();
	void				CountUpload( const idImage* image );
	void				EndUploads();

	// built-in images'''),
('''	nvrhi::CommandListHandle				commandList;
};

extern idImageManager*	globalImages;		// pointer to global list for the rest of the system''', '''	nvrhi::CommandListHandle				commandList;
	int64									uploadBytes;				// image bytes recorded into commandList since it was executed last
	int										uploadExecutions;			// of the load in hand
};

extern idImageManager*	globalImages;		// pointer to global list for the rest of the system'''),
('''		cacheImages = false;
		commandList = nullptr;
	}''', '''		cacheImages = false;
		commandList = nullptr;
		uploadBytes = 0;
		uploadExecutions = 0;
	}'''),
])

edit(r"\renderer\ImageManager.cpp", [
# reloadImages: the manager's own list
('''	tr.commandList->open();
	globalImages->ReloadImages( all, tr.commandList );
	tr.commandList->close();
	deviceManager->GetDevice()->executeCommandList( tr.commandList );

	// Images (including the framebuffer images) were reloaded, reinitialize the framebuffers.''', '''	// with the image manager's own upload list ( BeginUploads ). It was the front end's command list, whose upload buffers
	// then held every reloaded image's bytes until the game ended
	globalImages->ReloadImages( all, NULL );

	// Images (including the framebuffer images) were reloaded, reinitialize the framebuffers.'''),
('''void idImageManager::ReloadImages( bool all, nvrhi::ICommandList* commandList )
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
''', '''void idImageManager::ReloadImages( bool all, nvrhi::ICommandList* _commandList )
{
#if !defined( DMAP )
	backEnd.SsrRtInvalidateImages();

	// no list given ( reloadImages ): the manager's own, for the length of this call
	const bool ownList = ( _commandList == NULL );
	if( ownList )
	{
		BeginUploads();
		_commandList = commandList;
	}
#endif
	for( int i = 0 ; i < images.Num() ; i++ )
	{
		const bool wasLoaded = images[ i ]->IsLoaded();
		images[ i ]->Reload( all, _commandList );
#if !defined( DMAP )
		if( ownList && ( all || !wasLoaded ) )
		{
			CountUpload( images[ i ] );
		}
#endif
	}

	LoadDeferredImages( _commandList );
#if !defined( DMAP )
	if( ownList )
	{
		EndUploads();
	}
#endif
}

#if !defined( DMAP )
/*
===============
idImageManager::BeginUploads, CountUpload, EndUploads

The manager's own command list, for the uploads of one load ( a level's images, reloadImages, the deferred images ).

NVRHI keeps a command list's upload buffers for as long as the list lives, and can use one again only once the list was
executed and the GPU is done with it. The list lived as long as the game and took a whole level in one recording, so
every byte of every image had an upload buffer of its own that was never used again and never freed: about 275 MB of
system memory after alphalabs4 ( measured: dxMemInfo ). On D3D12 it also had NVRHI's own chunk size of 64 KiB, which
made a buffer for every mip above that, thousands a level.

Now the list is made when a load begins and let go when its last recording was executed ( a recording in flight holds
the buffers it uses by itself ), it is executed each time IMAGE_UPLOAD_FLUSH_MB of images wait in it, as the model
manager's static uploads are ( idVertexCache::FlushStaticUploads ), so that the few buffers it has go round; and on D3D12
its chunks are as large as on Vulkan. The same on both APIs, but for the chunk size, which Vulkan had
===============
*/
static const int IMAGE_UPLOAD_FLUSH_MB = 32;

void idImageManager::BeginUploads()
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
		else
		{
			// DX12: as the model manager's list has it ( ModelManager.cpp )
			params.setUploadChunkSize( ( size_t )idMath::ClampInt( 1, 1024, r_vkUploadBufferSizeMB.GetInteger() ) * 1024 * 1024 );
		}
		commandList = deviceManager->GetDevice()->createCommandList( params );
	}
	uploadBytes = 0;
	uploadExecutions = 0;
	commandList->open();
}

void idImageManager::CountUpload( const idImage* image )
{
	uploadBytes += image->IsLoaded() ? image->StorageSize() : 0;
	if( uploadBytes < ( ( int64 )IMAGE_UPLOAD_FLUSH_MB << 20 ) )
	{
		return;
	}
	// nothing waits here: the GPU copies while the next images are read. The device collects what the GPU has finished,
	// which is what lets the next recording take an upload buffer again
	nvrhi::IDevice* device = deviceManager->GetDevice();
	commandList->close();
	device->executeCommandList( commandList );
	device->runGarbageCollection();
	commandList->open();
	uploadBytes = 0;
	uploadExecutions++;
}

void idImageManager::EndUploads()
{
	commandList->close();
	deviceManager->GetDevice()->executeCommandList( commandList );
	// the list goes, and its upload buffers with it once the GPU has done the copies out of them
	commandList.Reset();
	uploadBytes = 0;
}
#endif
'''),
# LoadLevelImages
('''int idImageManager::LoadLevelImages( bool pacifier )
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
''', '''int idImageManager::LoadLevelImages( bool pacifier )
{
	//common->UpdateLevelLoadPacifier();

	BeginUploads();
'''),
('''			loadCount++;
			settingsReloads += image->reloadAtLevelLoad ? 1 : 0;
			image->ActuallyLoadImage( false, commandList );
		}''', '''			loadCount++;
			settingsReloads += image->reloadAtLevelLoad ? 1 : 0;
			image->ActuallyLoadImage( false, commandList );
			CountUpload( image );
		}'''),
('''	// ---- END TRACK J ----

	commandList->close();

	deviceManager->GetDevice()->executeCommandList( commandList );

	common->UpdateLevelLoadPacifier();

	return loadCount;
}''', '''	// ---- END TRACK J ----

	const int executions = uploadExecutions;
	EndUploads();
	if( loadCount > 0 )
	{
		common->DPrintf( "idImageManager::LoadLevelImages: %d images, the upload list executed %d times before its last\\n", loadCount, executions );
	}

	common->UpdateLevelLoadPacifier();

	return loadCount;
}'''),
# LoadDeferredImages
('''#if !defined( DMAP )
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
''', '''#if !defined( DMAP )
	// no list given: the manager's own, for the length of this call; none at all where nothing waits
	if( !_commandList && imagesToLoad.Num() == 0 )
	{
		return;
	}
	// the caller's list is the manager's own where LoadLevelImages or ReloadImages calls: its uploads are counted then
	const bool countUploads = ( !_commandList || _commandList == commandList.Get() );
	nvrhi::ICommandList* thisCmdList = _commandList;
	if( !_commandList )
	{
		BeginUploads();
		thisCmdList = commandList;
	}
'''),
('''		// This is a "deferred" load of textures to the gpu.
		globalImages->imagesToLoad[i]->ActuallyLoadImage( false, thisCmdList );
''', '''		// This is a "deferred" load of textures to the gpu.
		globalImages->imagesToLoad[i]->ActuallyLoadImage( false, thisCmdList );
		if( countUploads )
		{
			CountUpload( globalImages->imagesToLoad[i] );
		}
'''),
('''#if !defined( DMAP )
	if( !_commandList )
	{
		thisCmdList->close();
		deviceManager->GetDevice()->executeCommandList( thisCmdList );
	}
#endif

	globalImages->imagesToLoad.Clear();''', '''#if !defined( DMAP )
	if( !_commandList )
	{
		EndUploads();
	}
#endif

	globalImages->imagesToLoad.Clear();'''),
])
print("ok")
