# one-off: hooks the pipeline keeper into the render program manager, the device managers, the level load and the shutdown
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

edit(r"\renderer\RenderProgs.h", [
('''	void	LoadShader( shader_t& shader );

	struct layoutTypeAttributes_t''', '''	void	LoadShader( shader_t& shader );

public:
	// the pipeline keeper's ( PipelineCache.h ): the shaders its list names are made, where their files still give them
	void	LoadShadersByIdentity( const idStrList& identities );

private:
	struct layoutTypeAttributes_t'''),
])

edit(r"\renderer\NVRHI\RenderProgs_NVRHI.cpp", [
('''/*
================================================================================================
idRenderProgManager::LoadGLSLShader
================================================================================================
*/
void idRenderProgManager::LoadShader( shader_t& shader )
{
	idStr stage;
	nvrhi::ShaderType shaderType{};
	int cacheSlot = -1;		// TRACK V ( V6 ): the stage's slot in a load pass's blob cache

	if( shader.stage == SHADER_STAGE_VERTEX )
	{
		stage = "vs";
		shaderType = nvrhi::ShaderType::Vertex;
		cacheSlot = 0;
	}
	else if( shader.stage == SHADER_STAGE_FRAGMENT )
	{
		stage = "ps";
		shaderType = nvrhi::ShaderType::Pixel;
		cacheSlot = 1;
	}
	else if( shader.stage == SHADER_STAGE_COMPUTE )
	{
		stage = "cs";
		shaderType = nvrhi::ShaderType::Compute;
		cacheSlot = 2;
	}

	idStr adjustedName = shader.name;
	adjustedName.StripFileExtension();
#if ID_REVERSED_Z
	// the reversed-Z blobs have their own directories ( compileshaders.cmake ), so a reversed build
	// given forward blobs stops at GetBytecode's missing-file FatalError instead of rendering wrong
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::D3D12 )
	{
		adjustedName = idStr( "renderprogs2/dxil_rz/" ) + adjustedName + "." + stage + ".bin";
	}
	else if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		adjustedName = idStr( "renderprogs2/spirv_rz/" ) + adjustedName + "." + stage + ".bin";
	}
#else
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::D3D12 )
	{
		adjustedName = idStr( "renderprogs2/dxil/" ) + adjustedName + "." + stage + ".bin";
	}
	else if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		adjustedName = idStr( "renderprogs2/spirv/" ) + adjustedName + "." + stage + ".bin";
	}
#endif
	else
	{
		common->FatalError( "Unsupported graphics api" );
	}

	ShaderBlob shaderBlob = GetBytecode( adjustedName, cacheSlot );
''', '''/*
================================================================================================
R_ShaderBlobName

the file of a shader's blob for this build and API; empty for an API that has none
================================================================================================
*/
static idStr R_ShaderBlobName( const char* name, const char* stage )
{
	idStr adjustedName = name;
	adjustedName.StripFileExtension();
#if ID_REVERSED_Z
	// the reversed-Z blobs have their own directories ( compileshaders.cmake ), so a reversed build
	// given forward blobs stops at GetBytecode's missing-file FatalError instead of rendering wrong
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::D3D12 )
	{
		return idStr( "renderprogs2/dxil_rz/" ) + adjustedName + "." + stage + ".bin";
	}
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		return idStr( "renderprogs2/spirv_rz/" ) + adjustedName + "." + stage + ".bin";
	}
#else
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::D3D12 )
	{
		return idStr( "renderprogs2/dxil/" ) + adjustedName + "." + stage + ".bin";
	}
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		return idStr( "renderprogs2/spirv/" ) + adjustedName + "." + stage + ".bin";
	}
#endif
	return idStr();
}

/*
================================================================================================
idRenderProgManager::LoadGLSLShader
================================================================================================
*/
void idRenderProgManager::LoadShader( shader_t& shader )
{
	idStr stage;
	nvrhi::ShaderType shaderType{};
	int cacheSlot = -1;		// TRACK V ( V6 ): the stage's slot in a load pass's blob cache

	if( shader.stage == SHADER_STAGE_VERTEX )
	{
		stage = "vs";
		shaderType = nvrhi::ShaderType::Vertex;
		cacheSlot = 0;
	}
	else if( shader.stage == SHADER_STAGE_FRAGMENT )
	{
		stage = "ps";
		shaderType = nvrhi::ShaderType::Pixel;
		cacheSlot = 1;
	}
	else if( shader.stage == SHADER_STAGE_COMPUTE )
	{
		stage = "cs";
		shaderType = nvrhi::ShaderType::Compute;
		cacheSlot = 2;
	}

	const idStr adjustedName = R_ShaderBlobName( shader.name, stage );
	if( adjustedName.IsEmpty() )
	{
		common->FatalError( "Unsupported graphics api" );
	}

	ShaderBlob shaderBlob = GetBytecode( adjustedName, cacheSlot );
'''),
('''	shader.handle = shaderHandle;

	// SRS - Free the shader blob data, otherwise a leak will occur
	ReleaseBytecode( shaderBlob );		// TRACK V ( V6 ): unless the load pass keeps it
}
''', '''	shader.handle = shaderHandle;

	// the pipeline keeper writes its list by this name: the stage, the file, the suffix and the macros that pick the
	// permutation, which is all LoadShadersByIdentity needs to make the same shader in another run
	if( shaderHandle )
	{
		idStr identity = stage + "|" + shader.name + "|" + shader.nameOutSuffix + "|";
		for( int i = 0; i < shader.macros.Num(); i++ )
		{
			identity += shader.macros[i].name + "=" + shader.macros[i].definition + ";";
		}
		pipelineKeeper.NoteShader( shaderHandle, identity );
	}

	// SRS - Free the shader blob data, otherwise a leak will occur
	ReleaseBytecode( shaderBlob );		// TRACK V ( V6 ): unless the load pass keeps it
}

/*
================================================================================================
idRenderProgManager::LoadShadersByIdentity

The pipeline keeper's list names its shaders as LoadShader does above. The ones no pass has asked for yet in this run
are made here, at a level load, straight through the device and not into this manager's table: the keeper holds them,
and the pass that asks later gets the same object, as the bytes are the same. A name whose file or permutation is gone
makes nothing, and neither ends the game: the list is a cache
================================================================================================
*/
void idRenderProgManager::LoadShadersByIdentity( const idStrList& identities )
{
	// by name, so that the permutations of one file follow each other and read it once
	idStrList sorted = identities;
	sorted.Sort();
	idStr blobName;
	void* blob = NULL;
	int blobSize = 0;
	for( int n = 0; n < sorted.Num(); n++ )
	{
		// stage|name|suffix|macro=definition;...
		const idStr& identity = sorted[n];
		const int bar1 = identity.Find( '|' );
		const int bar2 = ( bar1 >= 0 ) ? identity.Find( '|', bar1 + 1 ) : -1;
		const int bar3 = ( bar2 >= 0 ) ? identity.Find( '|', bar2 + 1 ) : -1;
		if( bar3 < 0 )
		{
			continue;
		}
		const idStr stage = identity.Left( bar1 );
		const idStr name = identity.Mid( bar1 + 1, bar2 - bar1 - 1 );
		const idStr suffix = identity.Mid( bar2 + 1, bar3 - bar2 - 1 );
		nvrhi::ShaderType shaderType;
		if( stage == "vs" )
		{
			shaderType = nvrhi::ShaderType::Vertex;
		}
		else if( stage == "ps" )
		{
			shaderType = nvrhi::ShaderType::Pixel;
		}
		else if( stage == "cs" )
		{
			shaderType = nvrhi::ShaderType::Compute;
		}
		else
		{
			continue;
		}

		idList<shaderMacro_t> macros;
		bool good = true;
		for( int at = bar3 + 1; good && at < identity.Length(); )
		{
			const int equals = identity.Find( '=', at );
			const int end = ( equals >= 0 ) ? identity.Find( ';', equals + 1 ) : -1;
			good = ( end >= 0 );
			if( good )
			{
				macros.Append( shaderMacro_t( identity.Mid( at, equals - at ), identity.Mid( equals + 1, end - equals - 1 ) ) );
				at = end + 1;
			}
		}
		if( !good )
		{
			continue;
		}

		const idStr fileName = R_ShaderBlobName( name, stage );
		if( fileName.IsEmpty() )
		{
			continue;
		}
		if( fileName != blobName )
		{
			if( blob != NULL )
			{
				fileSystem->FreeFile( blob );
				blob = NULL;
			}
			blobName = fileName;
			blobSize = fileSystem->ReadFile( fileName, &blob );
		}
		if( blob == NULL || blobSize <= 0 )
		{
			continue;
		}

		idList<ShaderMake::ShaderConstant> constants;
		for( int i = 0; i < macros.Num(); i++ )
		{
			constants.Append( ShaderMake::ShaderConstant { macros[i].name.c_str(), macros[i].definition.c_str() } );
		}
		// as LoadShader describes it, so that the keeper takes the two for one
		nvrhi::ShaderDesc desc = nvrhi::ShaderDesc( shaderType );
		desc.debugName = ( name + suffix ).c_str();
		desc.entryName = "main";
		nvrhi::ShaderHandle shaderHandle = createShaderPermutation( device, desc, blob, blobSize, ( constants.Num() > 0 ) ? &constants[0] : NULL, uint32_t( constants.Num() ), false );
		if( shaderHandle )
		{
			pipelineKeeper.NoteShader( shaderHandle, identity );
		}
	}
	if( blob != NULL )
	{
		fileSystem->FreeFile( blob );
	}
}
'''),
])

edit(r"\renderer\RenderSystem_init.cpp", [
('''		if( !worlds[i]->mapName.IsEmpty() )
		{
			backEnd.WarmUpPipelines();
			break;
		}''', '''		if( !worlds[i]->mapName.IsEmpty() )
		{
			pipelineKeeper.WarmUp();		// first: what it makes, the render programs' own warm-up below is handed
			backEnd.WarmUpPipelines();
			break;
		}'''),
])

edit(r"\renderer\NVRHI\Framebuffer_NVRHI.cpp", [
('''	if( tr.levelReadyFrame < INT_MAX - 2 )
	{
		backEnd.WarmUpPipelines();
	}''', '''	if( tr.levelReadyFrame < INT_MAX - 2 )
	{
		pipelineKeeper.WarmUp();		// nothing to make unless a level load ran out of its time
		backEnd.WarmUpPipelines();
	}'''),
])

edit(r"\renderer\NVRHI\RenderBackend_NVRHI.cpp", [
('''	pipelineCache.WriteList( true );

	// Clear all cached pipeline data
	backEnd.ClearCaches();''', '''	pipelineCache.WriteList( true );
	pipelineKeeper.WriteList( true );

	// Clear all cached pipeline data
	backEnd.ClearCaches();'''),
('''	SsrRtPass::SetDeviceSupported( false );
	pipelineCache.Shutdown();
''', '''	SsrRtPass::SetDeviceSupported( false );
	pipelineCache.Shutdown();
'''),
('''	if( keepPipelines )
	{
		pipelineCache.WriteList( false );
	}''', '''	if( keepPipelines )
	{
		pipelineCache.WriteList( false );
		pipelineKeeper.WriteList( false );
	}'''),
('''	// Delete command list
	commandList.Reset();

	// Delete immediate mode buffer objects
	fhImmediateMode::Shutdown();
''', '''	// Delete command list
	commandList.Reset();

	// Delete immediate mode buffer objects
	fhImmediateMode::Shutdown();

	// the shaders, layouts and pipelines the device's keeper holds, now that nothing draws with them
	pipelineKeeper.Shutdown();
'''),
])

edit(r"\sys\DeviceManager_DX12.cpp", [
('''	m_DeviceParams.enableNvrhiValidationLayer = r_useValidationLayers.GetInteger() > 0;
	if( m_DeviceParams.enableNvrhiValidationLayer )
	{
		m_NvrhiDevice = nvrhi::validation::createValidationLayer( m_NvrhiDevice );
	}
''', '''	m_DeviceParams.enableNvrhiValidationLayer = r_useValidationLayers.GetInteger() > 0;
	if( m_DeviceParams.enableNvrhiValidationLayer )
	{
		m_NvrhiDevice = nvrhi::validation::createValidationLayer( m_NvrhiDevice );
	}

	// the device every pass makes its shaders, layouts and pipelines through: each is made once ( PipelineCache.h ). The
	// same on Vulkan
	m_NvrhiDevice = pipelineKeeper.WrapDevice( m_NvrhiDevice );
'''),
])

edit(r"\sys\DeviceManager_VK.cpp", [
('''		if( m_ValidationLayer )
		{
			return m_ValidationLayer;
		}
''', '''		if( m_KeeperDevice )
		{
			return m_KeeperDevice;
		}
		if( m_ValidationLayer )
		{
			return m_ValidationLayer;
		}
'''),
('''	nvrhi::DeviceHandle m_ValidationLayer;
''', '''	nvrhi::DeviceHandle m_ValidationLayer;
	nvrhi::DeviceHandle m_KeeperDevice;		// the device the engine draws through: makes each shader, layout and pipeline once ( PipelineCache.h )
'''),
('''	m_NvrhiDevice = nullptr;
	m_ValidationLayer = nullptr;
''', '''	m_KeeperDevice = nullptr;
	m_NvrhiDevice = nullptr;
	m_ValidationLayer = nullptr;
'''),
])
print("ok")
