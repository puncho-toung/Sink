/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2022 Robert Beckebans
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

#include "../RenderCommon.h"
#include <ShaderMake/ShaderBlob.h>
#include <sys/DeviceManager.h>

extern idCVar r_skinCompute;


/*
========================
idRenderProgManager::StartFrame
========================
*/
void idRenderProgManager::StartFrame()
{
	// WP-RR7 Stage 2 (R-11 / RR-D3): NVRHI clears m_VolatileBufferStates on commandList->open()/executed(),
	// so every volatile view/light CB and draw CB ring must be re-written before its first use on this command list.
	for( int v = 0; v < VIEW_PARM_COUNT; v++ )
	{
		viewUniformsChanged[v] = true;
		viewWrittenThisFrame[v] = false;
	}
	memset( drawWrittenThisFrame, 0, sizeof( drawWrittenThisFrame ) );
	lastCommitCommandList = nullptr;
}

/*
================================================================================================
idRenderProgManager::BindProgram
================================================================================================
*/
void idRenderProgManager::BindProgram( int index )
{
	if( currentIndex == index )
	{
		return;
	}

	currentIndex = index;
}

/*
================================================================================================
idRenderProgManager::Unbind
================================================================================================
*/
void idRenderProgManager::Unbind()
{
	currentIndex = -1;
}

/*
================================================================================================
idRenderProgManager::LoadShader
================================================================================================
*/
void idRenderProgManager::LoadShader( int index, rpStage_t stage )
{
	if( shaders[index].handle )
	{
		return; // Already loaded
	}

	LoadShader( shaders[index] );
}

extern DeviceManager* deviceManager;

/*
================================================================================================
 createShaderPermutation

 * Copyright (c) 2014-2021, NVIDIA CORPORATION. All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
================================================================================================
*/
nvrhi::ShaderHandle createShaderPermutation( nvrhi::IDevice* device, const nvrhi::ShaderDesc& d, const void* blob, size_t blobSize,
		const ShaderMake::ShaderConstant* constants, uint32_t numConstants, bool errorIfNotFound = true )
{
	const void* binary = nullptr;
	size_t binarySize = 0;

	if( ShaderMake::FindPermutationInBlob( blob, blobSize, constants, numConstants, &binary, &binarySize ) )
	{
		return device->createShader( d, binary, binarySize );
	}

	if( errorIfNotFound )
	{
		std::string message = ShaderMake::FormatShaderNotFoundMessage( blob, blobSize, constants, numConstants );
		device->getMessageCallback()->message( nvrhi::MessageSeverity::Error, message.c_str() );
	}

	return nullptr;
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

	ShaderBlob shaderBlob = GetBytecode( adjustedName, cacheSlot, shader.optional );

	if( !shaderBlob.data )
	{
		return;
	}

	idList<ShaderMake::ShaderConstant> constants;
#ifdef _DEBUG
	idStr constantsDebugString;
#endif

	for( int i = 0; i < shader.macros.Num(); i++ )
	{
		constants.Append( ShaderMake::ShaderConstant
		{
			shader.macros[i].name.c_str(),
			shader.macros[i].definition.c_str()
		} );

#ifdef _DEBUG
		constantsDebugString += shader.macros[i].name + "=" + shader.macros[i].definition + "; ";
#endif
	}

	nvrhi::ShaderDesc desc = nvrhi::ShaderDesc( shaderType );
	desc.debugName = ( idStr( shader.name ) + idStr( shader.nameOutSuffix ) ).c_str();

	nvrhi::ShaderDesc descCopy = desc;
	// TODO(Stephen): Might not want to hard-code this.
	descCopy.entryName = "main";

	ShaderMake::ShaderConstant* shaderConstant( nullptr );

	nvrhi::ShaderHandle shaderHandle = createShaderPermutation( device, descCopy, shaderBlob.data, shaderBlob.size,
									   ( constants.Num() > 0 ) ? &constants[0] : shaderConstant, uint32_t( constants.Num() ), !shader.optional );

	shader.handle = shaderHandle;

	// SRS - Free the shader blob data, otherwise a leak will occur
	ReleaseBytecode( shaderBlob );		// TRACK V ( V6 ): unless the load pass keeps it
}

/*
================================================================================================
ReadBridgeShaderFile
In headless --render-bridge mode, shaders are binary-coupled to the engine executable rather
than the target game folder's potentially older base/renderprogs2.
================================================================================================
*/
static int ReadBridgeShaderFile( const char* fullPath, void** outData )
{
	if( fullPath == NULL || fullPath[0] == '\0' || outData == NULL )
	{
		return -1;
	}
	FILE* fp = fopen( fullPath, "rb" );
	if( fp == NULL )
	{
		return -1;
	}
	if( fseek( fp, 0, SEEK_END ) != 0 )
	{
		fclose( fp );
		return -1;
	}
	long len = ftell( fp );
	if( len <= 0 || fseek( fp, 0, SEEK_SET ) != 0 )
	{
		fclose( fp );
		return -1;
	}
	void* buf = Mem_Alloc( ( size_t )len, TAG_TEMP );
	if( buf == NULL )
	{
		fclose( fp );
		return -1;
	}
	if( fread( buf, 1, ( size_t )len, fp ) != ( size_t )len )
	{
		Mem_Free( buf );
		fclose( fp );
		return -1;
	}
	fclose( fp );
	*outData = buf;
	return ( int )len;
}

/*
================================================================================================
idRenderProgManager::GetBytecode
================================================================================================
*/
ShaderBlob idRenderProgManager::GetBytecode( const char* fileName, int cacheSlot, bool optional )
{
	// ---- TRACK V ( V6, row 179 ): in a load pass, on its thread, the kept blob of this stage when it is this file ----
	const bool cached = cacheSlot >= 0 && cacheSlot < 3 && blobCacheThread != 0 && blobCacheThread == Sys_GetCurrentThreadID();
	if( cached )
	{
		if( blobCacheBlob[cacheSlot].data != NULL && blobCacheName[cacheSlot].Cmp( fileName ) == 0 )
		{
			blobCacheHits[cacheSlot]++;
			return blobCacheBlob[cacheSlot];
		}
		if( blobCacheBlob[cacheSlot].data != NULL )
		{
			Mem_Free( blobCacheBlob[cacheSlot].data );     // another file of this stage: the kept blob goes
			blobCacheBlob[cacheSlot] = ShaderBlob();
			blobCacheName[cacheSlot].Clear();
		}
	}
	// ---- END TRACK V ----

	ShaderBlob blob;

	if( common != NULL && common->IsRenderBridge() )
	{
		// 1. Prefer shaders deployed alongside the running engine executable (<exeDir>/base/<fileName>)
		const char* exePath = Sys_EXEPath();
		if( exePath != NULL && exePath[0] != '\0' )
		{
			idStr exeDir( exePath );
			exeDir.StripFilename();
			if( !exeDir.IsEmpty() )
			{
				idStr candidate = exeDir;
				candidate.AppendPath( "base" );
				candidate.AppendPath( fileName );
				int sz = ReadBridgeShaderFile( candidate.c_str(), &blob.data );
				if( sz > 0 && blob.data != NULL )
				{
					blob.size = ( size_t )sz;
				}
			}
		}
#if !defined(ID_RETAIL) && defined(SINK_SOURCE_BASE_DIR)
		// 2. Dev build fallback: shaders from the engine source tree's base/ folder
		if( !blob.data )
		{
			idStr srcCandidate( SINK_SOURCE_BASE_DIR );
			srcCandidate.AppendPath( fileName );
			int sz = ReadBridgeShaderFile( srcCandidate.c_str(), &blob.data );
			if( sz > 0 && blob.data != NULL )
			{
				blob.size = ( size_t )sz;
			}
		}
#endif
	}

	if( !blob.data )
	{
		blob.size = fileSystem->ReadFile( fileName, &blob.data );
	}

	if( !blob.data )
	{
		if( optional )
		{
			common->Warning( "Optional shader binary %s not found; effect will fall back", fileName );
			blob.size = 0;
			return blob;
		}
		common->FatalError( "Couldn't read the binary file for shader %s", fileName );
	}

	// ---- TRACK V ( V6 ): the load pass keeps it ----
	if( cached )
	{
		blobCacheName[cacheSlot] = fileName;
		blobCacheBlob[cacheSlot] = blob;
		blobCacheReads++;
		blobCacheBytes += ( int64 )blob.size;
	}
	// ---- END TRACK V ----

	return blob;
}

/*
================================================================================================
idRenderProgManager::ReleaseBytecode, BlobCacheBegin, BlobCacheEnd

TRACK V ( V6, row 179 ): the load pass's blob cache. A pass ( Init's loop over the builtins, LoadAllShaders ) keeps, for
each stage, the last blob it read, so that the shaders of one file that follow each other ( a builtin's rows differ only in
their macros, which pick a permutation out of the same blob ) read the file once. It holds at most three blobs and only for
the length of the pass, so nothing stays resident and a blob changed on disk is read by the next reloadShaders. It is the
pass's thread's alone: a shader loaded on another thread, or outside a pass ( a material's program at a map load, a pass's
first use ), reads and frees its blob as before.
================================================================================================
*/
void idRenderProgManager::ReleaseBytecode( const ShaderBlob& blob )
{
	if( blobCacheThread != 0 && blobCacheThread == Sys_GetCurrentThreadID() )
	{
		for( int s = 0; s < 3; s++ )
		{
			if( blob.data == blobCacheBlob[s].data )
			{
				return;     // the pass keeps it
			}
		}
	}
	Mem_Free( blob.data );
}

void idRenderProgManager::BlobCacheBegin()
{
	assert( blobCacheThread == 0 );
	blobCacheThread = Sys_GetCurrentThreadID();
	blobCacheReads = 0;
	memset( blobCacheHits, 0, sizeof( blobCacheHits ) );
	blobCacheBytes = 0;
}

void idRenderProgManager::BlobCacheEnd( const char* pass )
{
	int64 kept = 0;
	for( int s = 0; s < 3; s++ )
	{
		kept += ( int64 )blobCacheBlob[s].size;		// reviews QR4-1, O1-4: what the pass held at its end, before it goes
		if( blobCacheBlob[s].data != NULL )
		{
			Mem_Free( blobCacheBlob[s].data );
		}
		blobCacheBlob[s] = ShaderBlob();
		blobCacheName[s].Clear();
	}
	blobCacheThread = 0;
	common->Printf( "shader blobs ( %s ): %d files read, reads saved by the pass's cache: vertex %d, pixel %d, compute %d; %lld bytes read; %lld bytes held at its end, freed\n",
					pass, blobCacheReads, blobCacheHits[0], blobCacheHits[1], blobCacheHits[2], ( long long )blobCacheBytes, ( long long )kept );
}

/*
================================================================================================
idRenderProgManager::LoadGLSLProgram
================================================================================================
*/
void idRenderProgManager::LoadProgram( const int programIndex, const int vertexShaderIndex, const int fragmentShaderIndex )
{
	renderProg_t& prog = renderProgs[programIndex];
	prog.fragmentShaderIndex = fragmentShaderIndex;
	prog.vertexShaderIndex = vertexShaderIndex;
	if( prog.vertexLayout != LAYOUT_UNKNOWN )
	{
		prog.inputLayout = device->createInputLayout(
							   &vertexLayoutDescs[prog.vertexLayout][0],
							   vertexLayoutDescs[prog.vertexLayout].Num(),
							   shaders[prog.vertexShaderIndex].handle );
	}
	prog.bindingLayouts = bindingLayouts[prog.bindingLayoutType];
	// 2B-P1-1: Attach Set 3 worldSplatBindingLayout only to G-buffer permutations compiled with USE_WORLD_SPLATS=1.
	if( worldSplatBindingLayout != nullptr
			&& ( programIndex == BUILTIN_SMALL_GEOMETRY_BUFFER_SPLAT
				 || programIndex == BUILTIN_SMALL_GEOMETRY_BUFFER_SKINNED_SPLAT
				 || programIndex == BUILTIN_SMALL_GEOMETRY_BUFFER_WINDSWAY_SPLAT ) )
	{
		prog.bindingLayouts.Append( worldSplatBindingLayout );
	}

	// WP-SK2 (O2-5): defer optional USE_PRESKINNED=1 VS variant + 32-B input layout until r_skinCompute is enabled
	prog.preSkinnedVertexShaderIndex = -1;
	prog.preSkinnedInputLayout = nullptr;
	prog.preSkinnedResolved = false;
}

bool idRenderProgManager::EnsurePreSkinnedVariant( int progIndex )
{
	if( progIndex < 0 || progIndex >= renderProgs.Num() )
	{
		return false;
	}
	renderProg_t& prog = renderProgs[progIndex];
	if( prog.preSkinnedResolved )
	{
		return ( prog.preSkinnedVertexShaderIndex >= 0 &&
				 prog.preSkinnedVertexShaderIndex < shaders.Num() &&
				 shaders[prog.preSkinnedVertexShaderIndex].handle != nullptr &&
				 prog.preSkinnedInputLayout != nullptr );
	}
	if( !r_skinCompute.GetBool() )
	{
		return false;
	}
	prog.preSkinnedResolved = true;
	prog.preSkinnedVertexShaderIndex = -1;
	prog.preSkinnedInputLayout = nullptr;

	const int vertexShaderIndex = prog.vertexShaderIndex;
	if( device != nullptr &&
		R_IsSkinnedBindingLayout( prog.bindingLayoutType ) &&
		vertexShaderIndex >= 0 && vertexShaderIndex < shaders.Num() &&
		shaders[vertexShaderIndex].handle != nullptr )
	{
		const idStr vsName = shaders[vertexShaderIndex].name;
		const idStr preSkinSuffix = shaders[vertexShaderIndex].nameOutSuffix + "_preskinned";
		const bool isBuiltin = prog.builtin;
		idList<shaderMacro_t> preSkinMacros;
		const idList<shaderMacro_t>& srcMacros = shaders[vertexShaderIndex].macros;
		for( int m = 0; m < srcMacros.Num(); m++ )
		{
			if( srcMacros[m].name.Cmp( "USE_SKIN_VS_OPT" ) != 0 && srcMacros[m].name.Cmp( "USE_PRESKINNED" ) != 0 )
			{
				preSkinMacros.Append( srcMacros[m] );
			}
		}
		preSkinMacros.Append( shaderMacro_t( "USE_PRESKINNED", "1" ) );

		const int preSkinVsIdx = FindOptionalShader( vsName.c_str(), SHADER_STAGE_VERTEX, preSkinSuffix.c_str(), preSkinMacros, isBuiltin, LAYOUT_DRAW_VERT_PRESKINNED );
		if( preSkinVsIdx >= 0 && preSkinVsIdx < shaders.Num() && shaders[preSkinVsIdx].handle != nullptr )
		{
			renderProg_t& progOut = renderProgs[progIndex];
			progOut.preSkinnedVertexShaderIndex = preSkinVsIdx;
			progOut.preSkinnedInputLayout = device->createInputLayout(
												&vertexLayoutDescs[LAYOUT_DRAW_VERT_PRESKINNED][0],
												vertexLayoutDescs[LAYOUT_DRAW_VERT_PRESKINNED].Num(),
												shaders[preSkinVsIdx].handle );
		}
	}

	const renderProg_t& progCheck = renderProgs[progIndex];
	return ( progCheck.preSkinnedVertexShaderIndex >= 0 &&
			 progCheck.preSkinnedVertexShaderIndex < shaders.Num() &&
			 shaders[progCheck.preSkinnedVertexShaderIndex].handle != nullptr &&
			 progCheck.preSkinnedInputLayout != nullptr );
}

/*
================================================================================================
idRenderProgManager::LoadComputeProgram
================================================================================================
*/
void idRenderProgManager::LoadComputeProgram( const int programIndex, const int computeShaderIndex )
{
	renderProg_t& prog = renderProgs[programIndex];
	prog.computeShaderIndex = computeShaderIndex;
	if( prog.vertexLayout != LAYOUT_UNKNOWN )
	{
		prog.inputLayout = device->createInputLayout(
							   &vertexLayoutDescs[prog.vertexLayout][0],
							   vertexLayoutDescs[prog.vertexLayout].Num(),
							   shaders[prog.vertexShaderIndex].handle );
	}
	prog.bindingLayouts = bindingLayouts[prog.bindingLayoutType];
}


/*
================================================================================================
idRenderProgManager::FindProgram
================================================================================================
*/
int	 idRenderProgManager::FindProgram( const char* name, int vIndex, int fIndex, bindingLayoutType_t bindingType )
{
	for( int i = 0; i < renderProgs.Num(); ++i )
	{
		if( ( renderProgs[i].vertexShaderIndex == vIndex ) && ( renderProgs[i].fragmentShaderIndex == fIndex ) && ( renderProgs[i].bindingLayoutType == bindingType ) )
		{
			return i;
		}
	}

	const bool isSkinned = R_IsSkinnedBindingLayout( bindingType );
	renderProg_t program;
	program.name = name;
	program.vertexLayout = ( isSkinned && r_skinVsOpt.GetBool() ) ? LAYOUT_DRAW_VERT_SKINNED : LAYOUT_DRAW_VERT;
	program.bindingLayoutType = bindingType;
	program.usesJoints = isSkinned;
	int index = renderProgs.Append( program );
	LoadProgram( index, vIndex, fIndex );
	return index;
}

int idRenderProgManager::UniformSize()
{
	return uniforms.Allocated();
}

/*
================================================================================================
idRenderProgManager::CommitUnforms
================================================================================================
*/
void idRenderProgManager::CommitUniforms( uint64 stateBits )
{
}

/*
================================================================================================
idRenderProgManager::KillAllShaders()
================================================================================================
*/
void idRenderProgManager::KillAllShaders()
{
	Unbind();

	backEnd.ResetPipelineCache();

	for( int i = 0; i < shaders.Num(); i++ )
	{
		if( shaders[i].handle )
		{
			shaders[i].handle.Reset();
		}
	}
	for( int i = 0; i < renderProgs.Num(); i++ )
	{
		renderProgs[i].preSkinnedInputLayout.Reset();
		renderProgs[i].preSkinnedVertexShaderIndex = -1;
		renderProgs[i].preSkinnedResolved = false;
	}
}

/*
================================================================================================
idRenderProgManager::SetUniformValue
================================================================================================
*/
void idRenderProgManager::SetUniformValue( const renderParm_t rp, const float value[4] )
{
	bool rpChanged = false;

	for( int i = 0; i < 4; i++ )
	{
		if( uniforms[rp][i] != value[i] )
		{
			uniforms[rp][i] = value[i];
			rpChanged = true;
		}
	}

	if( rpChanged )
	{
		for( int i = 0; i < renderParmLayoutTypes[rp].Num(); i++ )
		{
			// SRS - set flag if uniforms changed for associated binding layout types
			uniformsChanged[renderParmLayoutTypes[rp][i]] = true;
		}
		const uint8 viewMask = renderParmViewMask[rp];
		if( viewMask & 1u )
		{
			viewUniformsChanged[VIEW_PARM_SET9] = true;
		}
		if( viewMask & 2u )
		{
			viewUniformsChanged[VIEW_PARM_SET11] = true;
		}
	}
}

/*
================================================================================================
idRenderProgManager::ZeroUniforms
================================================================================================
*/
void idRenderProgManager::ZeroUniforms()
{
	memset( uniforms.Ptr(), 0, uniforms.Allocated() );

	for( int i = 0; i < NUM_BINDING_LAYOUTS; i++ )
	{
		uniformsChanged[i] = true;
	}
	for( int v = 0; v < VIEW_PARM_COUNT; v++ )
	{
		viewUniformsChanged[v] = true;
	}
}

/*
================================================================================================
idRenderProgManager::SelectUniforms
================================================================================================
*/
void idRenderProgManager::SelectUniforms( renderParmSet_t* renderParmSet, int bindingLayoutType )
{
	switch( layoutTypeAttributes[bindingLayoutType].rpSubSet )
	{
		case renderParmSet0:
		{
			const int count = Min( rpMinimalSet0.Num(), ( int )( layoutTypeAttributes[bindingLayoutType].rpBufSize / sizeof( idVec4 ) ) );
			for( int i = 0; i < count; i++ )
			{
				memcpy( &renderParmSet->nominalSet[i], &uniforms[rpMinimalSet0[i]], sizeof( idVec4 ) );
			}
			break;
		}

		case renderParmSet1:
		{
			for( int i = 0; i < rpMinimalSet1.Num(); i++ )
			{
				memcpy( &renderParmSet->minimalSet[i], &uniforms[rpMinimalSet1[i]], sizeof( idVec4 ) );
			}
			break;
		}

		case renderParmSet2:
		{
			for( int i = 0; i < rpMinimalSet2.Num(); i++ )
			{
				memcpy( &renderParmSet->minimalSet[i], &uniforms[rpMinimalSet2[i]], sizeof( idVec4 ) );
			}
			break;
		}

		case renderParmSet3:
		{
			if( bindingLayoutType == BINDING_LAYOUT_GBUFFER_WINDSWAY )
			{
				const int baseCount = rpNominalSet3.Num() - 1;
				for( int i = 0; i < baseCount; i++ )
				{
					memcpy( &renderParmSet->maximalSet[i], &uniforms[rpNominalSet3[i]], sizeof( idVec4 ) );
				}
				memcpy( &renderParmSet->maximalSet[baseCount + 0], &uniforms[RENDERPARM_WIND_DIR_PHASE_OS], sizeof( idVec4 ) );
				memcpy( &renderParmSet->maximalSet[baseCount + 1], &uniforms[RENDERPARM_WIND_AMPS_TIME], sizeof( idVec4 ) );
			}
			else
			{
				const int count = Min( rpNominalSet3.Num(), ( int )( layoutTypeAttributes[bindingLayoutType].rpBufSize / sizeof( idVec4 ) ) );
				for( int i = 0; i < count; i++ )
				{
					memcpy( &renderParmSet->maximalSet[i], &uniforms[rpNominalSet3[i]], sizeof( idVec4 ) );
				}
			}
			break;
		}

		case renderParmSet4:
		{
			if( bindingLayoutType == BINDING_LAYOUT_TEXTURE_WINDSWAY || bindingLayoutType == BINDING_LAYOUT_TEXTURE_WINDSWAY_FOG )
			{
				const int baseCount = rpNominalSet4.Num() - 1;
				for( int i = 0; i < baseCount; i++ )
				{
					memcpy( &renderParmSet->maximalSet[i], &uniforms[rpNominalSet4[i]], sizeof( idVec4 ) );
				}
				memcpy( &renderParmSet->maximalSet[baseCount + 0], &uniforms[RENDERPARM_WIND_DIR_PHASE_OS], sizeof( idVec4 ) );
				memcpy( &renderParmSet->maximalSet[baseCount + 1], &uniforms[RENDERPARM_WIND_AMPS_TIME], sizeof( idVec4 ) );
			}
			else
			{
				const int count = Min( rpNominalSet4.Num(), ( int )( layoutTypeAttributes[bindingLayoutType].rpBufSize / sizeof( idVec4 ) ) );
				for( int i = 0; i < count; i++ )
				{
					memcpy( &renderParmSet->maximalSet[i], &uniforms[rpNominalSet4[i]], sizeof( idVec4 ) );
				}
			}
			break;
		}

		case renderParmSet5:
		{
			const int count = Min( rpNominalSet5.Num(), ( int )( layoutTypeAttributes[bindingLayoutType].rpBufSize / sizeof( idVec4 ) ) );
			for( int i = 0; i < count; i++ )
			{
				memcpy( &renderParmSet->maximalSet[i], &uniforms[rpNominalSet5[i]], sizeof( idVec4 ) );
			}
			break;
		}

		case renderParmSet6:
		{
			for( int i = 0; i < rpNominalSet6.Num(); i++ )
			{
				memcpy( &renderParmSet->nominalSet[i], &uniforms[rpNominalSet6[i]], sizeof( idVec4 ) );
			}
			break;
		}

		case renderParmSet7:
		{
			for( int i = 0; i < rpNominalSet7.Num(); i++ )
			{
				memcpy( &renderParmSet->nominalSet[i], &uniforms[rpNominalSet7[i]], sizeof( idVec4 ) );
			}
			break;
		}

		case renderParmSet8:
		{
			for( int i = 0; i < rpNominalSet8.Num(); i++ )
			{
				memcpy( &renderParmSet->nominalSet[i], &uniforms[rpNominalSet8[i]], sizeof( idVec4 ) );
			}
			break;
		}

		case renderParmSet9:
		{
			for( int i = 0; i < rpMaximalSet9.Num(); i++ )
			{
				memcpy( &renderParmSet->maximalSet[i], &uniforms[rpMaximalSet9[i]], sizeof( idVec4 ) );
			}
			break;
		}

		case renderParmSet10:
		{
			for( int i = 0; i < rpMaximalSet10.Num(); i++ )
			{
				memcpy( &renderParmSet->maximalSet[i], &uniforms[rpMaximalSet10[i]], sizeof( idVec4 ) );
			}
			break;
		}

		case renderParmSet11:
		{
			for( int i = 0; i < rpMaximalSet11.Num(); i++ )
			{
				memcpy( &renderParmSet->maximalSet[i], &uniforms[rpMaximalSet11[i]], sizeof( idVec4 ) );
			}
			break;
		}

		case renderParmSet12:
		{
			for( int i = 0; i < rpNominalSet12.Num(); i++ )
			{
				memcpy( &renderParmSet->nominalSet[i], &uniforms[rpNominalSet12[i]], sizeof( idVec4 ) );
			}
			break;
		}

		case renderParmSet13:
		{
			for( int i = 0; i < rpNominalSet13.Num(); i++ )
			{
				memcpy( &renderParmSet->nominalSet[i], &uniforms[rpNominalSet13[i]], sizeof( idVec4 ) );
			}
			break;
		}

		case renderParmSet14:
		{
			for( int i = 0; i < rpMaximalSet14.Num(); i++ )
			{
				memcpy( &renderParmSet->maximalSet[i], &uniforms[rpMaximalSet14[i]], sizeof( idVec4 ) );
			}
			break;
		}

		case renderParmNullSet:
		default:
		{
			common->FatalError( "No renderparm subset found for binding layout type %d\n", bindingLayoutType );
		}
	}

	return;
}

/*
================================================================================================
idRenderProgManager::SelectViewUniforms
================================================================================================
*/
void idRenderProgManager::SelectViewUniforms( renderParmSet_t* renderParmSet, int viewParmSet )
{
	if( viewParmSet == VIEW_PARM_SET9 )
	{
		for( int i = 0; i < rpViewSet9.Num(); i++ )
		{
			memcpy( &renderParmSet->maximalSet[i], &uniforms[rpViewSet9[i]], sizeof( idVec4 ) );
		}
	}
	else if( viewParmSet == VIEW_PARM_SET11 )
	{
		for( int i = 0; i < rpViewSet11.Num(); i++ )
		{
			memcpy( &renderParmSet->maximalSet[i], &uniforms[rpViewSet11[i]], sizeof( idVec4 ) );
		}
	}
	else
	{
		common->FatalError( "Invalid view renderparm subset %d\n", viewParmSet );
	}
}

idCVar r_decouplePushConstants( "r_decouplePushConstants", "1", CVAR_RENDERER | CVAR_BOOL, "push constants on uniform changes without forcing full graphics state rebind" );
idCVar r_parmViewSplit( "r_parmViewSplit", "1", CVAR_RENDERER | CVAR_BOOL, "WP-RR7 Stage 2: skip redundant per-draw uploads of Set 9 / Set 11 view & light CB (b3); 0 = upload view CB on every draw for parity verification" );
idCVar r_showRenderParmStats( "r_showRenderParmStats", "0", CVAR_RENDERER | CVAR_INTEGER, "WP-RR7 Stage 2: log per-frame volatile render-parm CB upload stats (0 = off, 1 = every 60 frames, 2 = every frame)" );

// A-P2-02: Non-blocking Vulkan GC first; escalate to waitForIdle() only when frame N-1 is still in flight.
void idRenderProgManager::DrainVulkanParmRingIfNeeded( bool isViewRing, int ringIdx, int currCommits, int prevCommits, uint32 maxVersions )
{
	device->runGarbageCollection();
	if( prevFrameEventQuerySet && prevFrameEventQuery != nullptr && device->pollEventQuery( prevFrameEventQuery ) )
	{
		device->runGarbageCollection();
		prevFrameEventQuerySet = false;
		memset( prevFrameCommits, 0, sizeof( prevFrameCommits ) );
		memset( prevViewFrameCommits, 0, sizeof( prevViewFrameCommits ) );
		return;
	}

	if( ( statsFrameCounter - emergencyGcLastWarnFrame ) >= 120 )
	{
		common->Warning( "render parms: emergency Vulkan GC drain on %s ring %d (frame=%d, prev=%d, maxVersions=%u, suppressed=%d)",
						 isViewRing ? "view" : "draw", ringIdx, currCommits, prevCommits, maxVersions, emergencyGcSuppressedWarns );
		emergencyGcLastWarnFrame = statsFrameCounter;
		emergencyGcSuppressedWarns = 0;
	}
	else
	{
		emergencyGcSuppressedWarns++;
	}
	device->waitForIdle();
	device->runGarbageCollection();
	prevFrameEventQuerySet = false;
	memset( prevFrameCommits, 0, sizeof( prevFrameCommits ) );
	memset( prevViewFrameCommits, 0, sizeof( prevViewFrameCommits ) );
	for( int v = 0; v < VIEW_PARM_COUNT; v++ )
	{
		viewUniformsChanged[v] = true;
	}
}

// Only updates the constant buffer if it was updated at all
bool idRenderProgManager::CommitConstantBuffer( nvrhi::ICommandList* commandList, bool bindingLayoutTypeChanged )
{
	const int bindingLayoutType = BindingLayoutType();
	const layoutTypeAttributes_t& attrs = layoutTypeAttributes[bindingLayoutType];

	// WP-RR7 Stage 2: if a different/reopened command list begins committing, force all volatile CBs to write
	if( commandList != lastCommitCommandList )
	{
		for( int v = 0; v < VIEW_PARM_COUNT; v++ )
		{
			viewUniformsChanged[v] = true;
			viewWrittenThisFrame[v] = false;
		}
		memset( drawWrittenThisFrame, 0, sizeof( drawWrittenThisFrame ) );
		lastCommitCommandList = commandList;
	}

	const int viewSet = attrs.viewParmSet;
	const bool viewWasDirty = ( viewSet >= 0 && viewSet < VIEW_PARM_COUNT ) && ( viewUniformsChanged[viewSet] || !viewWrittenThisFrame[viewSet] );
	if( viewSet == VIEW_PARM_SET9 )
	{
		frameSet9Draws++;
	}
	else if( viewSet == VIEW_PARM_SET11 )
	{
		frameSet11Draws++;
	}

	bool stateChanged = false;
	bool didDrawCommit = false;

	// SRS - If push constants enabled, skip writing the draw constant buffer but record state change indicator
	if( attrs.pcEnabled )
	{
		//puncho - a push is not a pipeline change, so only the layout switch needs the full state rebind
		stateChanged = r_decouplePushConstants.GetBool() ? bindingLayoutTypeChanged : ( uniformsChanged[bindingLayoutType] || bindingLayoutTypeChanged );
	}
	else
	{
		const int parmRing = FroxelFogParmRing( bindingLayoutType );
		if( uniformsChanged[bindingLayoutType] || bindingLayoutTypeChanged || !drawWrittenThisFrame[parmRing] )
		{
			renderParmSet_t renderParmSet;

			SelectUniforms( &renderParmSet, bindingLayoutType );

			bool allowWrite = true;
			if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN && constantBuffer[bindingLayoutType] != nullptr )
			{
				const uint32 maxVersions = constantBuffer[bindingLayoutType]->getDesc().maxVersions;
				if( maxVersions > 32u )
				{
					const int priorInFlight = prevFrameCommits[parmRing];
					if( priorInFlight > 0 && frameCommits[parmRing] + priorInFlight >= ( int )maxVersions - 32 )
					{
						DrainVulkanParmRingIfNeeded( false, parmRing, frameCommits[parmRing], priorInFlight, maxVersions );
					}
					if( frameCommits[parmRing] >= ( int )maxVersions - 16 )
					{
						if( !ringCapWarned[parmRing] )
						{
							ringCapWarned[parmRing] = true;
							common->Warning( "render parms: ring %d reached single-frame cap (%d / %u maxVersions); clamping writeBuffer to prevent Vulkan maxVersions overflow",
											 parmRing, frameCommits[parmRing], maxVersions );
						}
						if( drawWrittenThisFrame[parmRing] )
						{
							allowWrite = false;
						}
					}
				}
			}

			if( allowWrite )
			{
				commandList->writeBuffer( constantBuffer[bindingLayoutType], &renderParmSet, attrs.rpBufSize );
				frameCommits[parmRing]++;		// F3: one version of the layout's ring ( CheckFrameCommits ); V5e: a fog twin's is its base's ( O2-1 )
				drawWrittenThisFrame[parmRing] = true;
				didDrawCommit = true;

				frameAllVolCommits++;
				frameAllVolBytes += attrs.rpBufSize;
				if( viewSet == VIEW_PARM_SET9 )
				{
					frameSet9DrawCommits++;
					frameSet9DrawBytes += attrs.rpBufSize;
				}
				else if( viewSet == VIEW_PARM_SET11 )
				{
					frameSet11DrawCommits++;
					frameSet11DrawBytes += attrs.rpBufSize;
				}
			}
			uniformsChanged[bindingLayoutType] = false;

			// SRS - Writing to a volatile constant buffer no longer ends the renderpass, so indicate state change only if binding layout type has changed
			//     - for nvrhi Vulkan see related commit https://github.com/NVIDIA-RTX/NVRHI/commit/dafbd407f6fb8b91078da72ca1712dbbd6ac2496
			//     - for nvrhi DX12 a state change has never been required or activated when writing uniforms to volatile constant buffers
			stateChanged = bindingLayoutTypeChanged;
		}
	}

	if( didDrawCommit || viewWasDirty )
	{
		if( viewSet == VIEW_PARM_SET9 )
		{
			frameSet9MonoCommits++;
		}
		else if( viewSet == VIEW_PARM_SET11 )
		{
			frameSet11MonoCommits++;
		}
	}

	// WP-RR7 Stage 2 (R-11 / RR-D3): commit Set 9 / Set 11 view & light volatile CB (b3).
	// When r_parmViewSplit is 1, only upload when a view/light parm changed or on first use after commandList->open().
	// When r_parmViewSplit is 0, upload on every Set 9 / Set 11 draw to verify exact dirty-tracking parity.
	if( viewSet >= 0 && viewSet < VIEW_PARM_COUNT && viewConstantBuffer[viewSet] != nullptr )
	{
		if( !r_parmViewSplit.GetBool() || viewUniformsChanged[viewSet] || !viewWrittenThisFrame[viewSet] )
		{
			renderParmSet_t viewParmSet;
			SelectViewUniforms( &viewParmSet, viewSet );

			bool allowViewWrite = true;
			if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
			{
				const uint32 maxVersions = viewConstantBuffer[viewSet]->getDesc().maxVersions;
				if( maxVersions > 32u )
				{
					const int priorInFlight = prevViewFrameCommits[viewSet];
					if( priorInFlight > 0 && viewFrameCommits[viewSet] + priorInFlight >= ( int )maxVersions - 32 )
					{
						DrainVulkanParmRingIfNeeded( true, viewSet, viewFrameCommits[viewSet], priorInFlight, maxVersions );
					}
					if( viewFrameCommits[viewSet] >= ( int )maxVersions - 16 )
					{
						if( !viewRingCapWarned[viewSet] )
						{
							viewRingCapWarned[viewSet] = true;
							common->Warning( "render parms: view ring %d reached single-frame cap (%d / %u maxVersions); clamping writeBuffer to prevent Vulkan maxVersions overflow",
											 viewSet, viewFrameCommits[viewSet], maxVersions );
						}
						if( viewWrittenThisFrame[viewSet] )
						{
							allowViewWrite = false;
						}
					}
				}
			}

			if( allowViewWrite )
			{
				commandList->writeBuffer( viewConstantBuffer[viewSet], &viewParmSet, viewBufSize[viewSet] );
				viewFrameCommits[viewSet]++;
				viewWrittenThisFrame[viewSet] = true;

				frameAllVolCommits++;
				frameAllVolBytes += viewBufSize[viewSet];
				if( viewSet == VIEW_PARM_SET9 )
				{
					frameSet9ViewCommits++;
					frameSet9ViewBytes += viewBufSize[viewSet];
				}
				else
				{
					frameSet11ViewCommits++;
					frameSet11ViewBytes += viewBufSize[viewSet];
				}
			}
			viewUniformsChanged[viewSet] = false;
		}
	}

	return stateChanged;
}

void idRenderProgManager::CommitPushConstants( nvrhi::ICommandList* commandList, int bindingLayoutType )
{
	if( layoutTypeAttributes[bindingLayoutType].pcEnabled )
	{
		renderParmSet_t renderParmSet;

		SelectUniforms( &renderParmSet, bindingLayoutType );

		commandList->setPushConstants( &renderParmSet, layoutTypeAttributes[bindingLayoutType].rpBufSize );

		uniformsChanged[bindingLayoutType] = false;
	}
}

//puncho - whether this layout's uniforms are waiting to be pushed ( CommitPushConstants clears the flag ).
bool idRenderProgManager::PushConstantsDirty( int bindingLayoutType ) const
{
	return layoutTypeAttributes[bindingLayoutType].pcEnabled && uniformsChanged[bindingLayoutType];
}

/*
================================================================================================
idRenderProgManager::CheckFrameCommits

F3. Called once a frame by the backend, after the frame's draws. The render parms of a layout whose parm set is
not pushed are a ring of RP_PARM_VERSIONS versions of a volatile constant buffer, and CommitConstantBuffer takes one
whenever a value of the layout's parm set has changed since the layout's last commit ( a model space, a stage
colour ) or the draw before had another layout. On Vulkan a version comes back only when the command list that used it has finished
on the GPU, so the ring has to hold about two frames' commits, and past it NVRHI's "maxVersions" error stops the
engine. A frame of very many model spaces can come near, and so can one that switches between two layouts draw
by draw, as the ambient pass does between the ambient and the forward program when the light lists are on.
One warning per layout and run, at RP_FRAME_COMMITS_LOUD, three quarters of what a frame may take. It is an early
notice: it changes nothing that is drawn. D3D12 has no such ring.
================================================================================================
*/
void idRenderProgManager::CheckFrameCommits()
{
	const bool ring = ( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN );
	for( int i = 0; i < NUM_BINDING_LAYOUTS; i++ )
	{
		if( ring && constantBuffer[i] != nullptr && !layoutTypeAttributes[i].pcEnabled && !layoutTypeAttributes[i].cbStatic )
		{
			// A-P2-02: Present() waits on N-2 and GL_BlockingSwapBuffers immediately runs GC, so true steady-state
			// Vulkan ring capacity is maxVersions / 2 (2 frames in flight); warn once at 3/4 of per-frame budget.
			const uint32 maxVersions = constantBuffer[i]->getDesc().maxVersions;
			const int steadyBudget = ( int )( maxVersions / 2u );
			const int loudThreshold = ( steadyBudget * 3 ) / 4;
			if( loudThreshold > 0 && frameCommits[i] > loudThreshold && !frameCommitsWarned[i] )
			{
				frameCommitsWarned[i] = true;
				common->Warning( "render parms: notice only, nothing has failed. Binding layout %d committed its constants %d times in one frame. This notice is printed once per layout, past %d commits, three quarters of the %d per-frame budget across 2 frames in flight (%d maxVersions)", i, frameCommits[i], loudThreshold, steadyBudget, ( int )maxVersions );
			}
		}
		prevFrameCommits[i] = frameCommits[i];
		frameCommits[i] = 0;
	}
	for( int v = 0; v < VIEW_PARM_COUNT; v++ )
	{
		if( ring && viewConstantBuffer[v] != nullptr )
		{
			const uint32 maxVersions = viewConstantBuffer[v]->getDesc().maxVersions;
			const int steadyBudget = ( int )( maxVersions / 2u );
			const int loudThreshold = ( steadyBudget * 3 ) / 4;
			if( loudThreshold > 0 && viewFrameCommits[v] > loudThreshold && !viewFrameCommitsWarned[v] )
			{
				viewFrameCommitsWarned[v] = true;
				common->Warning( "render parms: notice only, nothing has failed. View CB ring %d committed %d times in one frame (threshold %d of %d 2-frame budget, %d maxVersions)",
								 v, viewFrameCommits[v], loudThreshold, steadyBudget, ( int )maxVersions );
			}
		}
		prevViewFrameCommits[v] = viewFrameCommits[v];
		viewFrameCommits[v] = 0;
	}
	if( ring && prevFrameEventQuery != nullptr )
	{
		device->resetEventQuery( prevFrameEventQuery );
		device->setEventQuery( prevFrameEventQuery, nvrhi::CommandQueue::Graphics );
		prevFrameEventQuerySet = true;
	}

	const int statsMode = r_showRenderParmStats.GetInteger();
	statsFrameCounter++;
	if( statsMode > 0 && ( statsMode >= 2 || ( statsFrameCounter % 60 ) == 0 ) )
	{
		const uint64 monoSet9Bytes = frameSet9MonoCommits * ( uint64 )( ( rpMaximalSet9.Num() + rpViewSet9.Num() ) * sizeof( idVec4 ) );
		const uint64 monoSet11Bytes = frameSet11MonoCommits * ( uint64 )( ( rpMaximalSet11.Num() + rpViewSet11.Num() ) * sizeof( idVec4 ) );
		const uint64 splitSet9Bytes = frameSet9DrawBytes + frameSet9ViewBytes;
		const uint64 splitSet11Bytes = frameSet11DrawBytes + frameSet11ViewBytes;
		common->Printf( "rpStats[split=%d]: allVol=%llu commits (%llu B) | Set9 draws=%llu drawCB=%llu(%llu B) viewCB=%llu(%llu B) total=%llu B (mono=%llu/%llu B) | Set11 draws=%llu drawCB=%llu(%llu B) viewCB=%llu(%llu B) total=%llu B (mono=%llu/%llu B)\n",
						r_parmViewSplit.GetBool() ? 1 : 0,
						( unsigned long long )frameAllVolCommits, ( unsigned long long )frameAllVolBytes,
						( unsigned long long )frameSet9Draws, ( unsigned long long )frameSet9DrawCommits, ( unsigned long long )frameSet9DrawBytes,
						( unsigned long long )frameSet9ViewCommits, ( unsigned long long )frameSet9ViewBytes,
						( unsigned long long )splitSet9Bytes, ( unsigned long long )frameSet9MonoCommits, ( unsigned long long )monoSet9Bytes,
						( unsigned long long )frameSet11Draws, ( unsigned long long )frameSet11DrawCommits, ( unsigned long long )frameSet11DrawBytes,
						( unsigned long long )frameSet11ViewCommits, ( unsigned long long )frameSet11ViewBytes,
						( unsigned long long )splitSet11Bytes, ( unsigned long long )frameSet11MonoCommits, ( unsigned long long )monoSet11Bytes );
	}
	frameAllVolCommits = 0;
	frameAllVolBytes = 0;
	frameSet9Draws = 0;
	frameSet9MonoCommits = 0;
	frameSet9DrawCommits = 0;
	frameSet9DrawBytes = 0;
	frameSet9ViewCommits = 0;
	frameSet9ViewBytes = 0;
	frameSet11Draws = 0;
	frameSet11MonoCommits = 0;
	frameSet11DrawCommits = 0;
	frameSet11DrawBytes = 0;
	frameSet11ViewCommits = 0;
	frameSet11ViewBytes = 0;
}
