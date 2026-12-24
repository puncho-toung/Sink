/*
* Copyright (c) 2014-2021, NVIDIA CORPORATION. All rights reserved.
* Copyright (C) 2022 Stephen Pridham (id Tech 4x integration)
* Copyright (C) 2023 Stephen Saunders (id Tech 4x integration)
* Copyright (C) 2023 Robert Beckebans (id Tech 4x integration)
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

#include "precompiled.h"
#pragma hdrstop

#include <mutex>
#include "DeviceManager.h"

// Either move RenderPass to sys or move window resizing logic
#include "renderer/RenderPass.h"

// ---- TRACK J ( WP-J33 ) & WP-RTSSR ----
// read once, when the window's device is made ( sdl_vkimp.cpp, win_glimp.cpp ): 0 leaves the Vulkan device without RT extensions
idCVar r_rayTracing( "r_rayTracing", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_INIT | CVAR_NEW, "Vulkan: enable ray queries and acceleration structures on the device at startup ( for hybrid SSR+RT reflections and ray bakes )" );
idCVar r_bakeRayTracing( "r_bakeRayTracing", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_INIT | CVAR_NEW, "Vulkan: enable ray queries and acceleration structures on the device for bakeLightGrids rays ( enabled by default alongside r_rayTracing; startup only )" );
// ---- END TRACK J ----

// WP-RR8 (T1.4): Auto fixed-vs-VRR detection & sub-millisecond high-res frame pacer
idCVar r_vrrPacing( "r_vrrPacing", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "0 = legacy 1ms limiter, 1 = auto fixed/VRR detection + high-res waitable timer, 2 = force VRR pacing, 3 = force fixed-refresh pacing", 0, 3 );

DeviceManager* DeviceManager::Create( nvrhi::GraphicsAPI api )
{
	switch( api )
	{
#if defined( USE_DX11 ) && USE_DX11
		case nvrhi::GraphicsAPI::D3D11:
			return CreateD3D11();
#endif
#if defined( USE_DX12 ) && USE_DX12
		case nvrhi::GraphicsAPI::D3D12:
			return CreateD3D12();
#endif
#if defined( USE_VK ) && USE_VK
		case nvrhi::GraphicsAPI::VULKAN:
			return CreateVK();
#endif
		default:
			common->Error( "DeviceManager::Create: Unsupported Graphics API (%u)", ( unsigned int )api );
			return nullptr;
	}
}

void DeviceManager::GetWindowDimensions( int& width, int& height )
{
	width = m_DeviceParams.backBufferWidth;
	height = m_DeviceParams.backBufferHeight;
}

graphicsVendor_t DeviceManager::getGPUVendor( uint32_t vendorID ) const
{
	switch( vendorID )
	{
		case 0x10DE:
			return VENDOR_NVIDIA;
		case 0x1002:
			return VENDOR_AMD;
		case 0x8086:
			return VENDOR_INTEL;
		case 0x106B:
			return VENDOR_APPLE;
		default:
			return VENDOR_OTHER;
	}
}

void DeviceManager::BackBufferResizing()
{
	Framebuffer::Shutdown();
}

void DeviceManager::BackBufferResized()
{
	if( tr.IsInitialized() )
	{
		Framebuffer::ResizeFramebuffers();
	}
}

const DeviceCreationParameters& DeviceManager::GetDeviceParams()
{
	return m_DeviceParams;
}

nvrhi::IFramebuffer* DeviceManager::GetCurrentFramebuffer()
{
	return GetFramebuffer( GetCurrentBackBufferIndex() );
}

nvrhi::IFramebuffer* DeviceManager::GetFramebuffer( uint32_t index )
{
	if( index < ( uint32_t )globalFramebuffers.swapFramebuffers.Num() )
	{
		return globalFramebuffers.swapFramebuffers[index]->GetApiObject();
	}

	return nullptr;
}

DeviceManager* DeviceManager::CreateD3D11()
{
	return nullptr;
}

DefaultMessageCallback& DefaultMessageCallback::GetInstance()
{
	static DefaultMessageCallback instance;
	return instance;
}

static thread_local int tlsSoftErrorDepth = 0;
static thread_local int tlsSoftErrors = 0;
static std::recursive_mutex g_nvrhiMessagePrintMutex;

void DefaultMessageCallback::BeginSoftErrors()
{
	if( tlsSoftErrorDepth == 0 )
	{
		tlsSoftErrors = 0;
	}
	tlsSoftErrorDepth++;
}

int DefaultMessageCallback::EndSoftErrors()
{
	if( tlsSoftErrorDepth > 0 )
	{
		tlsSoftErrorDepth--;
	}
	return tlsSoftErrors;
}

void DefaultMessageCallback::message( nvrhi::MessageSeverity severity, const char* messageText )
{
	const char* text = ( messageText != nullptr ) ? messageText : "";
	const bool mainThread = idLib::IsMainThread();
	switch( severity )
	{
		case nvrhi::MessageSeverity::Info:
		{
			std::lock_guard<std::recursive_mutex> lock( g_nvrhiMessagePrintMutex );
			common->Printf( "%s", text );
			break;
		}
		case nvrhi::MessageSeverity::Warning:
		{
			std::lock_guard<std::recursive_mutex> lock( g_nvrhiMessagePrintMutex );
			common->Warning( "%s", text );
			break;
		}
		case nvrhi::MessageSeverity::Error:
			//puncho start - static index (2R R3.3) + WP-RR7 (T1.3):
			// Thread-local soft error suppression (safe on both main thread and parallel PSO warmup workers).
			if( tlsSoftErrorDepth > 0 )
			{
				tlsSoftErrors++;
				totalSoftErrors.fetch_add( 1, std::memory_order_relaxed );
				std::lock_guard<std::recursive_mutex> lock( g_nvrhiMessagePrintMutex );
				common->Warning( "%s", text );
				break;
			}
			//puncho end
			if( !mainThread )
			{
				totalSoftErrors.fetch_add( 1, std::memory_order_relaxed );
				std::lock_guard<std::recursive_mutex> lock( g_nvrhiMessagePrintMutex );
				common->Warning( "[NVRHI worker error] %s", text );
				break;
			}
			common->FatalError( "%s", text );
			break;
		case nvrhi::MessageSeverity::Fatal:
			if( !mainThread )
			{
				totalSoftErrors.fetch_add( 1, std::memory_order_relaxed );
				std::lock_guard<std::recursive_mutex> lock( g_nvrhiMessagePrintMutex );
				common->Warning( "[NVRHI worker fatal] %s", text );
				break;
			}
			common->FatalError( "%s", text );
			break;
	}
}
