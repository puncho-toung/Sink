/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013 Robert Beckebans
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
#include "../VertexCache.h"

extern idVertexCache vertexCache;

#include "sys/DeviceManager.h"

#include <stddef.h>

extern idCVar r_showBuffers;

extern DeviceManager* deviceManager;

#if defined( USE_AMD_ALLOCATOR )
#include "vk_mem_alloc.h"

extern VmaAllocator m_VmaAllocator;

idCVar r_vmaAllocateBufferMemory( "r_vmaAllocateBufferMemory", "1", CVAR_BOOL | CVAR_INIT | CVAR_NEW, "Use VMA allocator for buffer memory." );

/*
========================
pickBufferUsage - copied from nvrhi vulkan-buffer.cpp
========================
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
*/
VkBufferUsageFlags pickBufferUsage( const nvrhi::BufferDesc& desc )
{
	VkBufferUsageFlags usageFlags = VkBufferUsageFlagBits::VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
									VkBufferUsageFlagBits::VK_BUFFER_USAGE_TRANSFER_DST_BIT;

	if( desc.isVertexBuffer )
	{
		usageFlags |= VkBufferUsageFlagBits::VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
	}

	if( desc.isIndexBuffer )
	{
		usageFlags |= VkBufferUsageFlagBits::VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
	}

	if( desc.isDrawIndirectArgs )
	{
		usageFlags |= VkBufferUsageFlagBits::VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
	}

	if( desc.isConstantBuffer )
	{
		usageFlags |= VkBufferUsageFlagBits::VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
	}

	if( desc.structStride != 0 || desc.canHaveUAVs || desc.canHaveRawViews )
	{
		usageFlags |= VkBufferUsageFlagBits::VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	}

	if( desc.canHaveTypedViews )
	{
		usageFlags |= VkBufferUsageFlagBits::VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
	}

	if( desc.canHaveTypedViews && desc.canHaveUAVs )
	{
		usageFlags |= VkBufferUsageFlagBits::VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;
	}

	if( desc.isAccelStructBuildInput )
	{
		usageFlags |= VkBufferUsageFlagBits::VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
	}

	if( desc.isAccelStructStorage )
	{
		usageFlags |= VkBufferUsageFlagBits::VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR;
	}

	if( deviceManager->IsBufferDeviceAddressSupported() )
	{
		usageFlags |= VkBufferUsageFlagBits::VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	}

	return usageFlags;
}
#endif

/*
================================================================================================

	Buffer Objects

================================================================================================
*/

/*
========================
UnbindBufferObjects
========================
*/
void UnbindBufferObjects()
{
	//glBindBuffer( GL_ARRAY_BUFFER, 0 );
	//glBindBuffer( GL_ELEMENT_ARRAY_BUFFER, 0 );
}



/*
================================================================================================

idVertexBuffer

================================================================================================
*/

/*
========================
idVertexBuffer::idVertexBuffer
========================
*/
idVertexBuffer::idVertexBuffer()
{
	//SRS - Generic initialization handled by idBufferObject base class
	SetUnmapped();
	SetDebugName( "Vertex Buffer" );
}

/*
========================
idVertexBuffer::AllocBufferObject
========================
*/
bool idVertexBuffer::AllocBufferObject( const void* data, int64 allocSize, bufferUsageType_t _usage, nvrhi::ICommandList* commandList )
{
	assert( !bufferHandle );
	assert_16_byte_aligned( data );

	//puncho start - static index (2R R3.2): the size is an int64, rounded in 64 bits, and it is stored only once the buffer
	// exists, so a refused allocation leaves this object empty. Initial data goes through Update, whose length is an int
	int64 alignedSize = 0;
	int64 numBytes = 0;
	if( allocSize <= 0 || !RoundUpBytes( allocSize, VERTEX_CACHE_ALIGN, alignedSize ) || !RoundUpBytes( alignedSize, 16, numBytes ) || ( data != NULL && allocSize > INT_MAX - 15 ) )
	{
		idLib::Error( "idVertexBuffer::AllocBufferObject: allocSize = %lld", ( long long )allocSize );
	}
	// an object that still holds a buffer or a reference lets go of it first, so that a refused allocation leaves the object
	// empty whoever refuses it. Only the assert above guarded that: in a release build a buffer allocated over a Reference
	// was never freed, and one allocated over a buffer lost the old one
	FreeBufferObject();
	if( TestAllocFail() )
	{
		return false;
	}

	usage = _usage;
	//puncho end

	nvrhi::BufferDesc vertexBufferDesc;
	vertexBufferDesc.byteSize = numBytes;
	vertexBufferDesc.isVertexBuffer = true;
	vertexBufferDesc.initialState = nvrhi::ResourceStates::CopyDest;

	if( usage == BU_DYNAMIC )
	{
		vertexBufferDesc.cpuAccess = nvrhi::CpuAccessMode::Write;
		vertexBufferDesc.debugName = "Mapped idDrawVert vertex buffer";
	}
	else
	{
		vertexBufferDesc.canHaveRawViews = true;	// WP-SK2: allow ByteAddressBuffer SRV in skin_preskin.cs.hlsl
		vertexBufferDesc.keepInitialState = true;
		vertexBufferDesc.debugName = "Static idDrawVert vertex buffer";
	}

#if defined( USE_AMD_ALLOCATOR )
	if( m_VmaAllocator && r_vmaAllocateBufferMemory.GetBool() )
	{
		VkBufferCreateInfo bufferCreateInfo = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
		bufferCreateInfo.size = numBytes;
		bufferCreateInfo.usage = pickBufferUsage( vertexBufferDesc );
		bufferCreateInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

		VmaAllocationCreateInfo allocCreateInfo = {};
		if( usage == BU_DYNAMIC )
		{
			allocCreateInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
			allocCreateInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
		}
		else
		{
			allocCreateInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
		}

		//puncho start - static index (2R R3.2): a refusal is reported, and nothing of a refused buffer stays in this object
		VkResult result = vmaCreateBuffer( m_VmaAllocator, &bufferCreateInfo, &allocCreateInfo, &vkBuffer, &allocation, &allocationInfo );
		if( result != VK_SUCCESS )
		{
			vkBuffer = VK_NULL_HANDLE;
			allocation = NULL;
			allocationInfo = {};
			return false;
		}
		R_NoteVmaAlloc();

		bufferHandle = deviceManager->GetDevice()->createHandleForNativeBuffer( nvrhi::ObjectTypes::VK_Buffer, vkBuffer, vertexBufferDesc );
		if( !bufferHandle )
		{
			vmaDestroyBuffer( m_VmaAllocator, vkBuffer, allocation );
			vkBuffer = VK_NULL_HANDLE;
			allocation = NULL;
			allocationInfo = {};
			return false;
		}
		//puncho end
	}
	else
#endif
	{
		bufferHandle = deviceManager->GetDevice()->createBuffer( vertexBufferDesc );
	}

	if( !bufferHandle )
	{
		return false;
	}
	size = alignedSize;	//puncho - static index (2R R3.2): stored with the buffer

	if( r_showBuffers.GetBool() )
	{
		idLib::Printf( "vertex buffer alloc %p, api %p (%lld bytes)\n", this, bufferHandle.Get(), ( long long )GetSize() );	//puncho - static index (2R R3.2): int64
	}

	// copy the data
	if( data )
	{
		Update( data, ( int )allocSize, 0, true, commandList );	//puncho - static index (2R R3.2): with data at most INT_MAX - 15 bytes (tested above)
	}

	return true;
}

/*
========================
idVertexBuffer::FreeBufferObject
========================
*/
void idVertexBuffer::FreeBufferObject()
{
	if( IsMapped() )
	{
		UnmapBuffer();
	}

	// if this is a sub-allocation inside a larger buffer, don't actually free anything.
	if( OwnsBuffer() == false )
	{
		ClearWithoutFreeing();
		return;
	}

	if( !bufferHandle )
	{
		return;
	}

	if( r_showBuffers.GetBool() )
	{
		idLib::Printf( "vertex buffer free %p, api %p (%lld bytes)\n", this, bufferHandle.Get(), ( long long )GetSize() );	//puncho - static index (2R R3.2): int64
	}

	bufferHandle.Reset();

#if defined( USE_AMD_ALLOCATOR )
	if( m_VmaAllocator && allocation != NULL )	//puncho - static index (2R R3.2): by what this object holds (it was the cvar's value at this moment)
	{
		vmaDestroyBuffer( m_VmaAllocator, vkBuffer, allocation );
	}
#endif

	ClearWithoutFreeing();
}

/*
========================
idVertexBuffer::Update
========================
*/
void idVertexBuffer::Update( const void* data, int updateSize, int64 offset, bool initialUpdate, nvrhi::ICommandList* commandList ) const
{
	assert( bufferHandle );
	assert_16_byte_aligned( data );
	assert( ( GetOffset() & 15 ) == 0 );
	assert( ( offset & VERTEX_CACHE_ALIGN - 1 ) == 0 );

	//puncho start - static index (2R R3.2): the length is rounded and the span tested in 64 bits (idBufferObject::UpdateSpan)
	int64 numBytes = 0;
	if( !UpdateSpan( updateSize, offset, numBytes ) )
	{
		idLib::FatalError( "idVertexBuffer::Update: size overrun, %lld + %lld > %lld\n", ( long long )offset, ( long long )numBytes, ( long long )GetSize() );
	}
	if( numBytes == 0 )
	{
		return;
	}
	//puncho end

	if( usage == BU_DYNAMIC )
	{
		assert( IsMapped() );

		CopyBuffer( ( byte* )buffer + offset, ( const byte* )data, ( int )numBytes );	//puncho - static index (2R R3.2): at most INT_MAX (UpdateSpan)
	}
	else
	{
		if( initialUpdate )
		{
			commandList->beginTrackingBufferState( bufferHandle, nvrhi::ResourceStates::CopyDest );
			commandList->writeBuffer( bufferHandle, data, numBytes, GetOffset() + offset );
			commandList->setPermanentBufferState( bufferHandle, nvrhi::ResourceStates::VertexBuffer );
		}
		else
		{
			commandList->writeBuffer( bufferHandle, data, numBytes, GetOffset() + offset );
		}
	}
}

/*
========================
idVertexBuffer::MapBuffer
========================
*/
void* idVertexBuffer::MapBuffer( bufferMapType_t mapType )
{
	assert( bufferHandle );
	assert( usage == BU_DYNAMIC );
	assert( IsMapped() == false );

#if defined( USE_AMD_ALLOCATOR )
	if( m_VmaAllocator && r_vmaAllocateBufferMemory.GetBool() )
	{
		buffer = ( byte* )allocationInfo.pMappedData + GetOffset();
	}
	else
#endif
	{
		nvrhi::CpuAccessMode accessMode = nvrhi::CpuAccessMode::Write;
		if( mapType == bufferMapType_t::BM_READ )
		{
			accessMode = nvrhi::CpuAccessMode::Read;
		}

		buffer = deviceManager->GetDevice()->mapBuffer( bufferHandle, accessMode, { ( uint64 )GetOffset(), ( uint64 )GetAllocedSize() } );
	}

	SetMapped();

	if( buffer == NULL )
	{
		idLib::FatalError( "idVertexBuffer::MapBuffer: failed" );
	}

	return buffer;
}

/*
========================
idVertexBuffer::UnmapBuffer
========================
*/
void idVertexBuffer::UnmapBuffer()
{
	assert( bufferHandle );
	assert( usage == BU_DYNAMIC );
	assert( IsMapped() );

#if defined( USE_AMD_ALLOCATOR )
	if( !m_VmaAllocator || !r_vmaAllocateBufferMemory.GetBool() )
#endif
	{
		if( deviceManager && deviceManager->GetDevice() )
		{
			deviceManager->GetDevice()->unmapBuffer( bufferHandle );
		}
	}

	SetUnmapped();
}

/*
========================
idVertexBuffer::ClearWithoutFreeing
========================
*/
void idVertexBuffer::ClearWithoutFreeing()
{
	//puncho - static index (2R R3.2): the one definition of the empty state (BufferObject.h). Beside what this function
	// cleared before, it clears the mapped pointer and the native Vulkan handle
	SetEmpty();
}

/*
================================================================================================

idIndexBuffer

================================================================================================
*/

/*
========================
idIndexBuffer::idIndexBuffer
========================
*/
idIndexBuffer::idIndexBuffer()
{
	//SRS - Generic initialization handled by idBufferObject base class
	SetUnmapped();
	SetDebugName( "Index Buffer" );
}

/*
========================
idIndexBuffer::AllocBufferObject
========================
*/
bool idIndexBuffer::AllocBufferObject( const void* data, int64 allocSize, bufferUsageType_t _usage, nvrhi::ICommandList* commandList )
{
	assert( !bufferHandle );
	assert_16_byte_aligned( data );

	//puncho start - static index (2R R3.2): the size is an int64, rounded in 64 bits, and it is stored only once the buffer
	// exists, so a refused allocation leaves this object empty. Initial data goes through Update, whose length is an int
	int64 alignedSize = 0;
	int64 numBytes = 0;
	if( allocSize <= 0 || !RoundUpBytes( allocSize, INDEX_CACHE_ALIGN, alignedSize ) || !RoundUpBytes( alignedSize, 16, numBytes ) || ( data != NULL && allocSize > INT_MAX - 15 ) )
	{
		idLib::Error( "idIndexBuffer::AllocBufferObject: allocSize = %lld", ( long long )allocSize );
	}
	// an object that still holds a buffer or a reference lets go of it first, so that a refused allocation leaves the object
	// empty whoever refuses it. Only the assert above guarded that: in a release build a buffer allocated over a Reference
	// was never freed, and one allocated over a buffer lost the old one
	FreeBufferObject();
	if( TestAllocFail() )
	{
		return false;
	}

	usage = _usage;
	//puncho end

	nvrhi::BufferDesc indexBufferDesc;
	indexBufferDesc.byteSize = numBytes;
	indexBufferDesc.isIndexBuffer = true;
	indexBufferDesc.initialState = nvrhi::ResourceStates::CopyDest;
	indexBufferDesc.canHaveRawViews = true;
	indexBufferDesc.canHaveTypedViews = true;
	indexBufferDesc.format = nvrhi::Format::R16_UINT;

	if( _usage == BU_STATIC )
	{
		indexBufferDesc.keepInitialState = true;
		indexBufferDesc.debugName = "VertexCache Static Index Buffer";
	}
	else if( _usage == BU_DYNAMIC )
	{
		indexBufferDesc.cpuAccess = nvrhi::CpuAccessMode::Write;
		indexBufferDesc.debugName = "VertexCache Mapped Index Buffer";
	}

#if defined( USE_AMD_ALLOCATOR )
	if( m_VmaAllocator && r_vmaAllocateBufferMemory.GetBool() )
	{
		VkBufferCreateInfo bufferCreateInfo = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
		bufferCreateInfo.size = numBytes;
		bufferCreateInfo.usage = pickBufferUsage( indexBufferDesc );
		bufferCreateInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

		VmaAllocationCreateInfo allocCreateInfo = {};
		if( usage == BU_DYNAMIC )
		{
			allocCreateInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
			allocCreateInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
		}
		else
		{
			allocCreateInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
		}

		//puncho start - static index (2R R3.2): a refusal is reported, and nothing of a refused buffer stays in this object
		VkResult result = vmaCreateBuffer( m_VmaAllocator, &bufferCreateInfo, &allocCreateInfo, &vkBuffer, &allocation, &allocationInfo );
		if( result != VK_SUCCESS )
		{
			vkBuffer = VK_NULL_HANDLE;
			allocation = NULL;
			allocationInfo = {};
			return false;
		}
		R_NoteVmaAlloc();

		bufferHandle = deviceManager->GetDevice()->createHandleForNativeBuffer( nvrhi::ObjectTypes::VK_Buffer, vkBuffer, indexBufferDesc );
		if( !bufferHandle )
		{
			vmaDestroyBuffer( m_VmaAllocator, vkBuffer, allocation );
			vkBuffer = VK_NULL_HANDLE;
			allocation = NULL;
			allocationInfo = {};
			return false;
		}
		//puncho end
	}
	else
#endif
	{
		bufferHandle  = deviceManager->GetDevice()->createBuffer( indexBufferDesc );
	}

	if( !bufferHandle )
	{
		return false;
	}
	size = alignedSize;	//puncho - static index (2R R3.2): stored with the buffer

	if( r_showBuffers.GetBool() )
	{
		idLib::Printf( "index buffer alloc %p, api %p (%lld bytes)\n", this, bufferHandle.Get(), ( long long )GetSize() );	//puncho - static index (2R R3.2): int64
	}

	if( data )
	{
		Update( data, ( int )allocSize, 0, true, commandList );	//puncho - static index (2R R3.2): with data at most INT_MAX - 15 bytes (tested above)
	}

	return true;
}

/*
========================
idIndexBuffer::FreeBufferObject
========================
*/
void idIndexBuffer::FreeBufferObject()
{
	if( IsMapped() )
	{
		UnmapBuffer();
	}

	// if this is a sub-allocation inside a larger buffer, don't actually free anything.
	if( OwnsBuffer() == false )
	{
		ClearWithoutFreeing();
		return;
	}

	if( !bufferHandle )
	{
		return;
	}

	if( r_showBuffers.GetBool() )
	{
		idLib::Printf( "index buffer free %p, api %p (%lld bytes)\n", this, bufferHandle.Get(), ( long long )GetSize() );	//puncho - static index (2R R3.2): int64
	}

	bufferHandle.Reset();

#if defined( USE_AMD_ALLOCATOR )
	if( m_VmaAllocator && allocation != NULL )	//puncho - static index (2R R3.2): by what this object holds (it was the cvar's value at this moment)
	{
		vmaDestroyBuffer( m_VmaAllocator, vkBuffer, allocation );
	}
#endif

	ClearWithoutFreeing();
}

/*
========================
idIndexBuffer::Update
========================
*/
void idIndexBuffer::Update( const void* data, int updateSize, int64 offset, bool initialUpdate, nvrhi::ICommandList* commandList ) const
{
	assert( bufferHandle );
	assert_16_byte_aligned( data );
	assert( ( GetOffset() & 15 ) == 0 );
	assert( ( offset & INDEX_CACHE_ALIGN - 1 ) == 0 );

	//puncho start - static index (2R R3.2): the length is rounded and the span tested in 64 bits (idBufferObject::UpdateSpan)
	int64 numBytes = 0;
	if( !UpdateSpan( updateSize, offset, numBytes ) )
	{
		idLib::FatalError( "idIndexBuffer::Update: size overrun, %lld + %lld > %lld\n", ( long long )offset, ( long long )numBytes, ( long long )GetSize() );
	}
	if( numBytes == 0 )
	{
		return;
	}
	//puncho end

	if( usage == BU_DYNAMIC )
	{
		assert( IsMapped() );

		CopyBuffer( ( byte* )buffer + offset, ( const byte* )data, ( int )numBytes );	//puncho - static index (2R R3.2): at most INT_MAX (UpdateSpan)
	}
	else
	{
		if( initialUpdate )
		{
			commandList->beginTrackingBufferState( bufferHandle, nvrhi::ResourceStates::CopyDest );
			commandList->writeBuffer( bufferHandle, data, numBytes, GetOffset() + offset );
			commandList->setPermanentBufferState( bufferHandle, nvrhi::ResourceStates::IndexBuffer );
			commandList->commitBarriers();
		}
		else
		{
			commandList->writeBuffer( bufferHandle, data, numBytes, GetOffset() + offset );
		}
	}
}

/*
========================
idIndexBuffer::MapBuffer
========================
*/
void* idIndexBuffer::MapBuffer( bufferMapType_t mapType )
{
	assert( bufferHandle );
	assert( usage == BU_DYNAMIC );
	assert( IsMapped() == false );

#if defined( USE_AMD_ALLOCATOR )
	if( m_VmaAllocator && r_vmaAllocateBufferMemory.GetBool() )
	{
		buffer = ( byte* )allocationInfo.pMappedData + GetOffset();
	}
	else
#endif
	{
		nvrhi::CpuAccessMode accessMode = nvrhi::CpuAccessMode::Write;
		if( mapType == bufferMapType_t::BM_READ )
		{
			accessMode = nvrhi::CpuAccessMode::Read;
		}

		buffer = deviceManager->GetDevice()->mapBuffer( bufferHandle, accessMode, { ( uint64 )GetOffset(), ( uint64 )GetAllocedSize() } );
	}

	SetMapped();

	if( buffer == nullptr )
	{
		idLib::FatalError( "idVertexBuffer::MapBuffer: failed" );
	}

	return buffer;
}

/*
========================
idIndexBuffer::UnmapBuffer
========================
*/
void idIndexBuffer::UnmapBuffer()
{
	assert( bufferHandle );
	assert( usage == BU_DYNAMIC );
	assert( IsMapped() );

#if defined( USE_AMD_ALLOCATOR )
	if( !m_VmaAllocator || !r_vmaAllocateBufferMemory.GetBool() )
#endif
	{
		if( deviceManager && deviceManager->GetDevice() )
		{
			deviceManager->GetDevice()->unmapBuffer( bufferHandle );
		}
	}

	SetUnmapped();
}

/*
========================
idIndexBuffer::ClearWithoutFreeing
========================
*/
void idIndexBuffer::ClearWithoutFreeing()
{
	//puncho - static index (2R R3.2): the one definition of the empty state (BufferObject.h). Beside what this function
	// cleared before, it clears the mapped pointer and the native Vulkan handle
	SetEmpty();
}

/*
================================================================================================

idUniformBuffer

================================================================================================
*/

/*
========================
idUniformBuffer::idUniformBuffer
========================
*/
idUniformBuffer::idUniformBuffer()
{
	//SRS - Generic initialization handled by idBufferObject base class
	SetUnmapped();
	SetDebugName( "Uniform Buffer" );
}

/*
========================
idUniformBuffer::AllocBufferObject
========================
*/
bool idUniformBuffer::AllocBufferObject( const void* data, int64 allocSize, bufferUsageType_t allocatedUsage, nvrhi::ICommandList* commandList )
{
	assert( !bufferHandle );
	assert_16_byte_aligned( data );

	//puncho start - static index (2R R3.2): the size is an int64, rounded in 64 bits, and it is stored only once the buffer
	// exists, so a refused allocation leaves this object empty. Initial data goes through Update, whose length is an int
	int64 alignedSize = 0;
	int64 numBytes = 0;
	if( allocSize <= 0 || !RoundUpBytes( allocSize, idVertexCache::JOINT_CACHE_ALIGN, alignedSize ) || !RoundUpBytes( alignedSize, 16, numBytes ) || ( data != NULL && allocSize > INT_MAX - 15 ) )
	{
		idLib::Error( "idUniformBuffer::AllocBufferObject: allocSize = %lld", ( long long )allocSize );
	}
	// an object that still holds a buffer or a reference lets go of it first, so that a refused allocation leaves the object
	// empty whoever refuses it. Only the assert above guarded that: in a release build a buffer allocated over a Reference
	// was never freed, and one allocated over a buffer lost the old one
	FreeBufferObject();
	if( TestAllocFail() )
	{
		return false;
	}

	usage = allocatedUsage;
	//puncho end

	// F9 / WP-SK1-delta: StructuredBuffer<float4> bound via nvrhi::EntireBuffer on t11; per-draw vec4 base
	// offsets travel in RENDERPARM_JOINT_OFFSET, so 16-byte JOINT_CACHE_ALIGN suffices (no 256-byte CB alignment).
	nvrhi::BufferDesc bufferDesc;
	bufferDesc.byteSize = numBytes;
	bufferDesc.structStride = sizeof( idVec4 );						// SRS - this defines a structured storage buffer vs. a constant buffer
	bufferDesc.initialState = nvrhi::ResourceStates::Common;

	if( usage == BU_DYNAMIC )
	{
		bufferDesc.debugName = "VertexCache Mapped Joint Buffer";
		bufferDesc.cpuAccess = nvrhi::CpuAccessMode::Write;
	}
	else
	{
		bufferDesc.debugName = "Static Uniform Buffer";
		bufferDesc.keepInitialState = true;
	}

#if defined( USE_AMD_ALLOCATOR )
	if( m_VmaAllocator && r_vmaAllocateBufferMemory.GetBool() )
	{
		VkBufferCreateInfo bufferCreateInfo = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
		bufferCreateInfo.size = numBytes;
		bufferCreateInfo.usage = pickBufferUsage( bufferDesc );
		bufferCreateInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

		VmaAllocationCreateInfo allocCreateInfo = {};
		if( usage == BU_DYNAMIC )
		{
			allocCreateInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
			allocCreateInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
		}
		else
		{
			allocCreateInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
		}

		//puncho start - static index (2R R3.2): a refusal is reported, and nothing of a refused buffer stays in this object
		VkResult result = vmaCreateBuffer( m_VmaAllocator, &bufferCreateInfo, &allocCreateInfo, &vkBuffer, &allocation, &allocationInfo );
		if( result != VK_SUCCESS )
		{
			vkBuffer = VK_NULL_HANDLE;
			allocation = NULL;
			allocationInfo = {};
			return false;
		}
		R_NoteVmaAlloc();

		bufferHandle = deviceManager->GetDevice()->createHandleForNativeBuffer( nvrhi::ObjectTypes::VK_Buffer, vkBuffer, bufferDesc );
		if( !bufferHandle )
		{
			vmaDestroyBuffer( m_VmaAllocator, vkBuffer, allocation );
			vkBuffer = VK_NULL_HANDLE;
			allocation = NULL;
			allocationInfo = {};
			return false;
		}
		//puncho end
	}
	else
#endif
	{
		bufferHandle  = deviceManager->GetDevice()->createBuffer( bufferDesc );
	}

	if( !bufferHandle )
	{
		return false;
	}
	size = alignedSize;	//puncho - static index (2R R3.2): stored with the buffer

	if( r_showBuffers.GetBool() )
	{
		idLib::Printf( "uniform buffer alloc %p, api %p (%lld bytes)\n", this, bufferHandle.Get(), ( long long )GetSize() );	//puncho - static index (2R R3.2): int64
	}

	// copy the data
	if( data )
	{
		Update( data, ( int )allocSize, 0, true, commandList );	//puncho - static index (2R R3.2): with data at most INT_MAX - 15 bytes (tested above)
	}

	return true;
}

/*
========================
idUniformBuffer::FreeBufferObject
========================
*/
void idUniformBuffer::FreeBufferObject()
{
	if( IsMapped() )
	{
		UnmapBuffer();
	}

	// if this is a sub-allocation inside a larger buffer, don't actually free anything.
	if( OwnsBuffer() == false )
	{
		ClearWithoutFreeing();
		return;
	}

	if( !bufferHandle )
	{
		return;
	}

	if( r_showBuffers.GetBool() )
	{
		idLib::Printf( "uniform buffer free %p, api %p (%lld bytes)\n", this, bufferHandle.Get(), ( long long )GetSize() );	//puncho - static index (2R R3.2): int64
	}

	bufferHandle.Reset();

#if defined( USE_AMD_ALLOCATOR )
	if( m_VmaAllocator && allocation != NULL )	//puncho - static index (2R R3.2): by what this object holds (it was the cvar's value at this moment)
	{
		vmaDestroyBuffer( m_VmaAllocator, vkBuffer, allocation );
	}
#endif

	ClearWithoutFreeing();
}

/*
========================
idUniformBuffer::Update
========================
*/
void idUniformBuffer::Update( const void* data, int updateSize, int64 offset, bool initialUpdate, nvrhi::ICommandList* commandList ) const
{
	assert( bufferHandle );
	assert_16_byte_aligned( data );
	assert( ( GetOffset() & 15 ) == 0 );
	assert( ( offset & ( idVertexCache::JOINT_CACHE_ALIGN - 1 ) ) == 0 );

	//puncho start - static index (2R R3.2): the length is rounded and the span tested in 64 bits (idBufferObject::UpdateSpan)
	int64 numBytes = 0;
	if( !UpdateSpan( updateSize, offset, numBytes ) )
	{
		idLib::FatalError( "idUniformBuffer::Update: size overrun, %lld + %lld > %lld\n", ( long long )offset, ( long long )numBytes, ( long long )GetSize() );
	}
	if( numBytes == 0 )
	{
		return;
	}
	//puncho end

	if( usage == BU_DYNAMIC )
	{
		assert( IsMapped() );

		CopyBuffer( ( byte* )buffer + offset, ( const byte* )data, ( int )numBytes );	//puncho - static index (2R R3.2): at most INT_MAX (UpdateSpan)
	}
	else
	{
		if( initialUpdate )
		{
			commandList->beginTrackingBufferState( bufferHandle, nvrhi::ResourceStates::Common );
			commandList->writeBuffer( bufferHandle, data, numBytes, GetOffset() + offset );
			commandList->setPermanentBufferState( bufferHandle, nvrhi::ResourceStates::Common | nvrhi::ResourceStates::ShaderResource );
		}
		else
		{
			commandList->writeBuffer( bufferHandle, data, numBytes, GetOffset() + offset );
		}
	}
}

/*
========================
idUniformBuffer::MapBuffer
========================
*/
void* idUniformBuffer::MapBuffer( bufferMapType_t mapType )
{
	assert( bufferHandle );
	assert( usage == BU_DYNAMIC );
	assert( IsMapped() == false );

#if defined( USE_AMD_ALLOCATOR )
	if( m_VmaAllocator && r_vmaAllocateBufferMemory.GetBool() )
	{
		buffer = ( byte* )allocationInfo.pMappedData + GetOffset();
	}
	else
#endif
	{
		nvrhi::CpuAccessMode accessMode = nvrhi::CpuAccessMode::Write;
		if( mapType == bufferMapType_t::BM_READ )
		{
			accessMode = nvrhi::CpuAccessMode::Read;
		}

		buffer = deviceManager->GetDevice()->mapBuffer( bufferHandle, accessMode, { ( uint64 )GetOffset(), ( uint64 )GetAllocedSize() } );
	}

	SetMapped();

	if( buffer == NULL )
	{
		idLib::FatalError( "idUniformBuffer::MapBuffer: failed" );
	}

	return buffer;
}

/*
========================
idUniformBuffer::UnmapBuffer
========================
*/
void idUniformBuffer::UnmapBuffer()
{
	assert( bufferHandle );
	assert( usage == BU_DYNAMIC );
	assert( IsMapped() );

#if defined( USE_AMD_ALLOCATOR )
	if( !m_VmaAllocator || !r_vmaAllocateBufferMemory.GetBool() )
#endif
	{
		if( deviceManager && deviceManager->GetDevice() )
		{
			deviceManager->GetDevice()->unmapBuffer( bufferHandle );
		}
	}

	SetUnmapped();
}

/*
========================
idUniformBuffer::ClearWithoutFreeing
========================
*/
void idUniformBuffer::ClearWithoutFreeing()
{
	//puncho - static index (2R R3.2): the one definition of the empty state (BufferObject.h). Beside what this function
	// cleared before, it clears the mapped pointer and the native Vulkan handle
	SetEmpty();
}
