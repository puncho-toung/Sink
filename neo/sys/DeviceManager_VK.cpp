/*
* Copyright (c) 2014-2021, NVIDIA CORPORATION. All rights reserved.
* Copyright (C) 2022 Stephen Pridham (id Tech 4x integration)
* Copyright (C) 2023-2024 Stephen Saunders (id Tech 4x integration)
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

// SRS - Can now enable PCH here due to updated nvrhi CMakeLists.txt that makes Vulkan-Headers private
#include <precompiled.h>
#pragma hdrstop

#include <string>
#include <queue>
#include <unordered_set>
#include <utility>
#include <vector>
#include <cstdio>
#if !defined( _WIN32 )
	#include <dirent.h>
#endif

#include "renderer/RenderCommon.h"
#include "framework/Common_local.h"
#include <sys/DeviceManager.h>

#include <nvrhi/vulkan.h>
#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#include <vulkan/vulkan.hpp>

#if defined(__APPLE__)
	#if defined( USE_MoltenVK )
		// SRS - Needed for using MoltenVK's advanced performance statistics
		#include <MoltenVK/mvk_private_api.h>
	#endif

	// SRS - Disable MoltenVK's Synchronous Queue Submits for better performance, and Metal Argument Buffers to avoid HiZ compute shader issues on Apple Silicon
	idCVar r_mvkSynchronousQueueSubmits( "r_mvkSynchronousQueueSubmits", "0", CVAR_BOOL | CVAR_INIT | CVAR_NEW, "Use MoltenVK's synchronous queue submits option." );
	idCVar r_mvkUseMetalArgumentBuffers( "r_mvkUseMetalArgumentBuffers", "0", CVAR_BOOL | CVAR_INIT | CVAR_NEW, "Use MoltenVK's Metal argument buffers option." );
	idCVar r_mvkUseMTLHeap( "r_mvkUseMTLHeap", "0", CVAR_INTEGER | CVAR_INIT | CVAR_NEW, "Use MoltenVK's MTLHeap option (may cause issues on AMD GPUs).", 0, 2 );
#endif
#include <nvrhi/validation.h>
#include <libs/optick/optick.h>

#if defined( USE_AMD_ALLOCATOR )
	#define VMA_IMPLEMENTATION
	#define VMA_STATIC_VULKAN_FUNCTIONS 0
	#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
	#include "vk_mem_alloc.h"

	VmaAllocator m_VmaAllocator = nullptr;

	idCVar r_vmaDeviceLocalMemoryMB( "r_vmaDeviceLocalMemoryMB", "256", CVAR_INTEGER | CVAR_INIT | CVAR_NEW, "Size of VMA allocation block for gpu memory." );
#endif

idCVar r_vkPreferFastSync( "r_vkPreferFastSync", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "Prefer Fast Sync/no-tearing in place of VSync off/tearing" );
idCVar r_vkUsePushConstants( "r_vkUsePushConstants", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_INIT | CVAR_NEW, "Use push constants for Vulkan renderer" );
idCVar r_vkEmulateVendor( "r_vkEmulateVendor", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_INIT, "WP-RR7: 0 = native, 1 = emulate AMD Vulkan constraints (VENDOR_AMD, no D24S8, 256B CB align)", 0, 1 );

extern idCVar com_noSleep;
extern idCVar com_fixedTic;
extern bool R_IsTakingEnvprobe();
extern bool R_IsBaking();

// Define the Vulkan dynamic dispatcher - this needs to occur in exactly one cpp file in the program.
VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

#if defined(__APPLE__) && defined( USE_MoltenVK )
#if MVK_VERSION >= MVK_MAKE_VERSION( 1, 2, 9 ) && USE_OPTICK
static bool optickCapturing = false;

// SRS - Optick callback function for notification of state changes
static bool optickStateChangedCallback( Optick::State::Type state )
{
	switch( state )
	{
		case Optick::State::START_CAPTURE:
			optickCapturing = true;
			break;

		case Optick::State::STOP_CAPTURE:
		case Optick::State::CANCEL_CAPTURE:
			optickCapturing = false;
			break;

		default:
			break;
	}

	return true;
}
#endif
#endif

class DeviceManager_VK : public DeviceManager
{
public:
	[[nodiscard]] nvrhi::IDevice* GetDevice() const override
	{
		if( m_ValidationLayer )
		{
			return m_ValidationLayer;
		}

		return m_NvrhiDevice;
	}

	int64_t QueryAvailableDeviceMemoryMB() const override
	{
		if( !m_VulkanPhysicalDevice )
		{
			return -1;
		}
		const vk::PhysicalDeviceProperties props = m_VulkanPhysicalDevice.getProperties();
		const bool hasBudget = IsVulkanDeviceExtensionEnabled( VK_EXT_MEMORY_BUDGET_EXTENSION_NAME );
		vk::PhysicalDeviceMemoryProperties2 memProps2;
		vk::PhysicalDeviceMemoryBudgetPropertiesEXT memBudget = {};
		if( hasBudget )
		{
			memProps2.pNext = &memBudget;
		}
		m_VulkanPhysicalDevice.getMemoryProperties2( &memProps2 );

		const auto& memProps = memProps2.memoryProperties;
		const bool isIntegrated = ( props.deviceType == vk::PhysicalDeviceType::eIntegratedGpu );
		uint64_t bestAvail = 0;
		bool anyBudgetValid = false;
		for( uint32_t i = 0; i < memProps.memoryHeapCount; i++ )
		{
			const auto& heap = memProps.memoryHeaps[i];
			const bool isDevLocal = ( heap.flags & vk::MemoryHeapFlagBits::eDeviceLocal ) == vk::MemoryHeapFlagBits::eDeviceLocal;
			// Match NVRHI VulkanAllocator's eDeviceLocal requirement for CpuAccessMode::None buffers;
			// ignore small <=512 MiB PCIe BAR heaps on discrete GPUs when larger device-local heaps exist.
			if( !isDevLocal )
			{
				continue;
			}
			if( !isIntegrated && heap.size <= ( 512ull * 1024ull * 1024ull ) && memProps.memoryHeapCount > 1 )
			{
				continue;
			}
			if( hasBudget && memBudget.heapBudget[i] > 0 )
			{
				anyBudgetValid = true;
				const uint64_t avail = ( memBudget.heapBudget[i] > memBudget.heapUsage[i] ) ? ( memBudget.heapBudget[i] - memBudget.heapUsage[i] ) : 0;
				if( avail > bestAvail )
				{
					bestAvail = avail;
				}
			}
		}
		if( !anyBudgetValid )
		{
			return -1;
		}
		return ( int64_t )( bestAvail >> 20 );
	}

	[[nodiscard]] nvrhi::GraphicsAPI GetGraphicsAPI() const override
	{
		return nvrhi::GraphicsAPI::VULKAN;
	}

	int GetGraphicsFamilyIndex() const override
	{
		return m_GraphicsQueueFamily;
	}

	uint32_t GetVulkanDeviceApiVersion() const override
	{
		return m_DeviceApiVersion;
	}

	void SaveDriverPipelineCache() override;

	bool CanResizeSwapChain() const override
	{
		if( m_DeviceParams.headless )
		{
			return m_VulkanDevice != nullptr;
		}
		if( !m_VulkanPhysicalDevice || !m_WindowSurface )
		{
			return false;
		}
		vk::SurfaceCapabilitiesKHR caps = {};
		return m_VulkanPhysicalDevice.getSurfaceCapabilitiesKHR( m_WindowSurface, &caps ) == vk::Result::eSuccess
			   && caps.maxImageExtent.width > 0 && caps.maxImageExtent.height > 0;
	}

	bool HasAcquiredSwapChainImage() const override
	{
		return !m_DeviceParams.headless && m_AcquiredThisFrame;
	}

protected:
	bool CreateDeviceAndSwapChain() override;
	void DestroyDeviceAndSwapChain() override;

	void ResizeSwapChain() override
	{
		if( m_DeviceParams.headless )
		{
			return;
		}
		if( !CanResizeSwapChain() )
		{
			m_SwapChainSuboptimalOrOutOfDate = true;
			return;
		}
		if( m_VulkanDevice )
		{
			destroySwapChain();
			createSwapChain();
		}
	}

	nvrhi::ITexture* GetCurrentBackBuffer() override
	{
		if( m_SwapChainIndex < m_SwapChainImages.size() )
		{
			return m_SwapChainImages[m_SwapChainIndex].rhiHandle;
		}
		return nullptr;
	}
	nvrhi::ITexture* GetBackBuffer( uint32_t index ) override
	{
		if( index < m_SwapChainImages.size() )
		{
			return m_SwapChainImages[index].rhiHandle;
		}
		return nullptr;
	}
	uint32_t GetCurrentBackBufferIndex() override
	{
		if( m_DeviceParams.headless || m_SwapChainImages.empty() )
		{
			return 0;
		}
		return m_SwapChainIndex;
	}
	uint32_t GetBackBufferCount() override
	{
		return uint32_t( m_SwapChainImages.size() );
	}

	void BeginFrame() override;
	void EndFrame() override;
	void Present() override;

	const char* GetRendererString() const override
	{
		return m_RendererString.c_str();
	}

	bool IsVulkanInstanceExtensionEnabled( const char* extensionName ) const override
	{
		return enabledExtensions.instance.find( extensionName ) != enabledExtensions.instance.end();
	}

	bool IsVulkanDeviceExtensionEnabled( const char* extensionName ) const override
	{
		return enabledExtensions.device.find( extensionName ) != enabledExtensions.device.end();
	}

	bool IsBufferDeviceAddressSupported() const override
	{
		return m_RayBufferDeviceAddress || IsVulkanDeviceExtensionEnabled( VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME );
	}

	bool IsVulkanLayerEnabled( const char* layerName ) const override
	{
		return enabledExtensions.layers.find( layerName ) != enabledExtensions.layers.end();
	}

	void GetEnabledVulkanInstanceExtensions( std::vector<std::string>& extensions ) const override
	{
		for( const auto& ext : enabledExtensions.instance )
		{
			extensions.push_back( ext );
		}
	}

	void GetEnabledVulkanDeviceExtensions( std::vector<std::string>& extensions ) const override
	{
		for( const auto& ext : enabledExtensions.device )
		{
			extensions.push_back( ext );
		}
	}

	void GetEnabledVulkanLayers( std::vector<std::string>& layers ) const override
	{
		for( const auto& ext : enabledExtensions.layers )
		{
			layers.push_back( ext );
		}
	}

private:
	bool createInstance();
	bool createWindowSurface();
	void installDebugCallback();
	bool pickPhysicalDevice();
	bool findQueueFamilies( vk::PhysicalDevice physicalDevice, vk::SurfaceKHR surface );
	bool createDevice();
	bool createSwapChain();
	void destroySwapChain();

	struct VulkanExtensionSet
	{
		std::unordered_set<std::string> instance;
		std::unordered_set<std::string> layers;
		std::unordered_set<std::string> device;
	};

	// minimal set of required extensions
	VulkanExtensionSet enabledExtensions =
	{
		// instance
		{
			VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME
		},
		// layers
		{ },
		// device
		{
			VK_KHR_SWAPCHAIN_EXTENSION_NAME,
			VK_KHR_MAINTENANCE1_EXTENSION_NAME,
		},
	};

	// optional extensions
	VulkanExtensionSet optionalExtensions =
	{
		// instance
		{
#if defined(__APPLE__)
#if defined( VK_KHR_portability_enumeration )
			// SRS - This is needed for enumerating the MoltenVK portability implementation on macOS
			VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME,
#endif
			VK_EXT_LAYER_SETTINGS_EXTENSION_NAME,
#endif
			VK_EXT_SAMPLER_FILTER_MINMAX_EXTENSION_NAME,
			VK_EXT_DEBUG_REPORT_EXTENSION_NAME
		},
		// layers
		{ },
		// device
		{
#if defined(__APPLE__) && defined( VK_KHR_portability_subset )
			// SRS - This is required for using the MoltenVK portability subset implementation on macOS
			VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME,
#endif
			VK_EXT_DEBUG_MARKER_EXTENSION_NAME,
			VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME,
			VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME,
			VK_NV_MESH_SHADER_EXTENSION_NAME,
			VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME,
#if USE_OPTICK
			VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME,
#endif
#if defined( VK_KHR_format_feature_flags2 )
			VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME,
#endif
#if defined( VK_KHR_image_format_list )
			VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME,
#endif
			VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME,
			VK_EXT_MEMORY_BUDGET_EXTENSION_NAME
		},
	};

	std::unordered_set<std::string> m_RayTracingExtensions =
	{
		VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
		VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
		VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME,
		VK_KHR_RAY_QUERY_EXTENSION_NAME,
		VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME
	};

	std::string m_RendererString;

	vk::Instance m_VulkanInstance;
	vk::DebugReportCallbackEXT m_DebugReportCallback;

	vk::PhysicalDevice m_VulkanPhysicalDevice;
	bool m_RayBufferDeviceAddress = false;	// TRACK J ( WP-J33 ) + WP-RTSSR: the ray-query set is on ( r_rayTracing / r_bakeRayTracing, checked by createDevice ): NVRHI's bufferDeviceAddressSupported
	int m_GraphicsQueueFamily = -1;
	int m_ComputeQueueFamily = -1;
	int m_TransferQueueFamily = -1;
	int m_PresentQueueFamily = -1;

	vk::Device m_VulkanDevice;
	vk::Queue m_GraphicsQueue;
	vk::Queue m_ComputeQueue;
	vk::Queue m_TransferQueue;
	vk::Queue m_PresentQueue;

	vk::SurfaceKHR m_WindowSurface;

	vk::SurfaceFormatKHR m_SwapChainFormat;
	vk::SwapchainKHR m_SwapChain;

	struct SwapChainImage
	{
		vk::Image image;
		nvrhi::TextureHandle rhiHandle;
	};

	std::vector<SwapChainImage> m_SwapChainImages;
	uint32_t m_SwapChainIndex = uint32_t( -1 );

	nvrhi::vulkan::DeviceHandle m_NvrhiDevice;
	nvrhi::DeviceHandle m_ValidationLayer;

	// P1-VK-SWAPCHAIN: Separate acquire semaphore ring and per-swapchain-image render-finished semaphores
	// eliminate VUID-vkQueueSubmit-pSignalSemaphores-00067 and rebuild cleanly on ResizeSwapChain().
	std::vector<vk::Semaphore> m_AcquireSemaphores;
	std::vector<vk::Semaphore> m_RenderFinishedSemaphores;
	size_t m_AcquireSemaphoreIndex = 0;
	bool m_SwapChainSuboptimalOrOutOfDate = false;
	bool m_AcquiredThisFrame = false;

	nvrhi::EventQueryHandle m_FrameWaitQuery;

	// SRS - flags indicating support for various Vulkan surface presentation modes
	bool enablePModeMailbox = false;		// r_swapInterval = 0 (defaults to eImmediate if not available)
	bool enablePModeImmediate = false;		// r_swapInterval = 0 (defaults to eFifo if not available)
	bool enablePModeFifoRelaxed = false;	// r_swapInterval = 1 (defaults to eFifo if not available)
	vk::PresentModeKHR m_ActivePresentMode = vk::PresentModeKHR::eFifo;

	vk::PresentModeKHR ChoosePresentMode( int vsyncMode ) const
	{
		switch( vsyncMode )
		{
			case 0:
			{
				bool preferMailbox = enablePModeMailbox && r_vkPreferFastSync.GetBool();
				const int vrrMode = r_vrrPacing.GetInteger();
				if( vrrMode > 0 )
				{
					// WP-RR8 (T1.4): eImmediate for uncapped, probe-baking & VRR-paced modes; honor r_vkPreferFastSync for fixed-refresh paced modes
					const bool isVrr = ( vrrMode == 2 ) || ( vrrMode == 1 && glConfig.displayIsVRR );
					const bool isUncapped = com_noSleep.GetBool() || ( com_fixedTic.GetInteger() > 0 ) || R_IsTakingEnvprobe() || R_IsBaking();
					if( isVrr || isUncapped )
					{
						preferMailbox = false;
					}
				}
				return preferMailbox ? vk::PresentModeKHR::eMailbox :
					   ( enablePModeImmediate ? vk::PresentModeKHR::eImmediate :
						 ( enablePModeMailbox ? vk::PresentModeKHR::eMailbox : vk::PresentModeKHR::eFifo ) );
			}
			case 1:
				return enablePModeFifoRelaxed ? vk::PresentModeKHR::eFifoRelaxed : vk::PresentModeKHR::eFifo;
			case 2:
			default:
				return vk::PresentModeKHR::eFifo;	// eFifo always supported according to Vulkan spec
		}
	}

	bool NeedsSwapChainRecreate() const override
	{
		if( !m_SwapChain )
		{
			return m_SwapChainSuboptimalOrOutOfDate;
		}
		return m_SwapChainSuboptimalOrOutOfDate || ( ChoosePresentMode( m_RequestedVSync ) != m_ActivePresentMode );
	}

	// SRS - flag indicating support for presentation timing via VK_GOOGLE_display_timing extension
	bool displayTimingEnabled = false;

	// SRS - slot for Vulkan device API version at runtime (initialize to Vulkan build version)
	uint32_t m_DeviceApiVersion = VK_HEADER_VERSION_COMPLETE;

	// WP-RR7 (T1.3): Persistent native VkPipelineCache captured via scoped dispatcher trampoline (zero NVRHI submodule edits)
	VkPipelineCache m_NvrhiPipelineCache = VK_NULL_HANDLE;
	idStr           m_PipelineCachePath;
	uint32_t        m_PipelineCacheVendorID = 0;
	uint32_t        m_PipelineCacheDeviceID = 0;
	uint32_t        m_PipelineCacheDriverVersion = 0;
	uint32_t        m_PipelineCacheApiVersion = 0;
	uint8_t         m_PipelineCacheUUID[VK_UUID_SIZE] = {};
	size_t          m_LastSavedPipelineCacheSize = 0;
	uint32_t        m_LastSavedPipelineCacheCrc = 0;

	// SRS - function pointer for initing Vulkan DynamicLoader, VMA, Optick, and MoltenVK functions
	PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;

#if defined(__APPLE__) && defined( USE_MoltenVK )
	// SRS - function pointer for retrieving MoltenVK advanced performance statistics
	PFN_vkGetPerformanceStatisticsMVK vkGetPerformanceStatisticsMVK = nullptr;

#if MVK_VERSION >= MVK_MAKE_VERSION( 1, 2, 9 ) && USE_OPTICK
	// SRS - Optick event storage for MoltenVK's Vulkan-to-Metal encoding thread
	Optick::EventStorage* mvkAcquireEventStorage;
	Optick::EventStorage* mvkSubmitEventStorage;
	Optick::EventStorage* mvkEncodeEventStorage;
	Optick::EventDescription* mvkAcquireEventDesc;
	Optick::EventDescription* mvkSubmitEventDesc;
	Optick::EventDescription* mvkEncodeEventDesc;
	int64_t mvkLatestSubmitTime = 0;
	int64_t mvkPreviousSubmitTime = 0;
	int64_t mvkPreviousSubmitWaitTime = 0;
	double mvkPreviousAcquireHash = 0.0;
#endif
#endif

private:
	static VKAPI_ATTR vk::Bool32 VKAPI_CALL vulkanDebugCallback(
		vk::DebugReportFlagsEXT flags,
		vk::DebugReportObjectTypeEXT objType,
		uint64_t obj,
		size_t location,
		int32_t code,
		const char* layerPrefix,
		const char* msg,
		void* userData )
	{
		const DeviceManager_VK* manager = ( const DeviceManager_VK* )userData;

		if( manager )
		{
			const auto& ignored = manager->m_DeviceParams.ignoredVulkanValidationMessageLocations;
			const auto found = std::find( ignored.begin(), ignored.end(), location );
			if( found != ignored.end() )
			{
				return VK_FALSE;
			}
		}

		if( flags & vk::DebugReportFlagBitsEXT::eError )
		{
			idLib::Printf( "[Vulkan] ERROR location=0x%zx code=%d, layerPrefix='%s'] %s\n", location, code, layerPrefix, msg );
		}
		else if( flags & vk::DebugReportFlagBitsEXT::eWarning )
		{
			idLib::Printf( "[Vulkan] WARNING location=0x%zx code=%d, layerPrefix='%s'] %s\n", location, code, layerPrefix, msg );
		}
		else if( flags & vk::DebugReportFlagBitsEXT::ePerformanceWarning )
		{
			idLib::Printf( "[Vulkan] PERFORMANCE WARNING location=0x%zx code=%d, layerPrefix='%s'] %s\n", location, code, layerPrefix, msg );
		}
		else if( flags & vk::DebugReportFlagBitsEXT::eInformation )
		{
			idLib::Printf( "[Vulkan] INFO location=0x%zx code=%d, layerPrefix='%s'] %s\n", location, code, layerPrefix, msg );
		}
		else if( flags & vk::DebugReportFlagBitsEXT::eDebug )
		{
			idLib::Printf( "[Vulkan] DEBUG location=0x%zx code=%d, layerPrefix='%s'] %s\n", location, code, layerPrefix, msg );
		}

		return VK_FALSE;
	}
};

static std::vector<const char*> stringSetToVector( const std::unordered_set<std::string>& set )
{
	std::vector<const char*> ret;
	for( const auto& s : set )
	{
		ret.push_back( s.c_str() );
	}

	return ret;
}

namespace
{
	static constexpr uint32_t VK_DRIVER_CACHE_MAGIC = 0x43504B56u; // "VKPC"
	static constexpr uint32_t VK_DRIVER_CACHE_VERSION = 1u;

	struct vkDriverCacheHeader_t
	{
		uint32_t magic;
		uint32_t version;
		uint32_t vendorID;
		uint32_t deviceID;
		uint32_t driverVersion;
		uint32_t apiVersion;
		uint32_t buildTag;
		uint32_t dataSize;
		uint32_t dataCrc;
		uint8_t  pipelineCacheUUID[VK_UUID_SIZE];
	};

	static uint32_t ComputeVkCacheCrc32( const uint8_t* bytes, size_t len )
	{
		static const struct Crc32Table
		{
			uint32_t entries[256];
			Crc32Table()
			{
				for( uint32_t i = 0; i < 256u; i++ )
				{
					uint32_t c = i;
					for( int b = 0; b < 8; b++ )
					{
						c = ( c >> 1u ) ^ ( 0xEDB88320u & ( 0u - ( c & 1u ) ) );
					}
					entries[i] = c;
				}
			}
		} s_crcTable;

		uint32_t crc = 0xFFFFFFFFu;
		for( size_t i = 0; i < len; i++ )
		{
			crc = s_crcTable.entries[( crc ^ bytes[i] ) & 0xFFu] ^ ( crc >> 8u );
		}
		return ~crc;
	}

	static uint32_t ComputeVkCacheBuildTag()
	{
		uint32_t tag = 0x52523701u;
#if ID_REVERSED_Z
		tag ^= 0x10000001u;
#endif
		tag ^= static_cast<uint32_t>( sizeof( void* ) << 16u );
		return tag;
	}

	struct ScopedVkPipelineCacheHook
	{
		static PFN_vkCreatePipelineCache s_origFn;
		static const void*               s_initialData;
		static size_t                    s_initialSize;
		static VkDevice                  s_targetDevice;
		static VkPipelineCache           s_capturedCache;
		static bool                      s_usedInitialData;

		PFN_vkCreatePipelineCache savedFn = nullptr;

		static VKAPI_ATTR VkResult VKAPI_CALL HookFn( VkDevice dev, const VkPipelineCacheCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkPipelineCache* pPipelineCache )
		{
			if( dev == s_targetDevice && pCreateInfo != nullptr && pCreateInfo->initialDataSize == 0 && s_initialData != nullptr && s_initialSize > 0 )
			{
				VkPipelineCacheCreateInfo patched = *pCreateInfo;
				patched.initialDataSize = s_initialSize;
				patched.pInitialData = s_initialData;
				const VkResult res = s_origFn( dev, &patched, pAllocator, pPipelineCache );
				if( res == VK_SUCCESS && pPipelineCache != nullptr && *pPipelineCache != VK_NULL_HANDLE )
				{
					s_capturedCache = *pPipelineCache;
					s_usedInitialData = true;
					return res;
				}
			}
			const VkResult res = s_origFn( dev, pCreateInfo, pAllocator, pPipelineCache );
			if( res == VK_SUCCESS && dev == s_targetDevice && pPipelineCache != nullptr && s_capturedCache == VK_NULL_HANDLE )
			{
				s_capturedCache = *pPipelineCache;
			}
			return res;
		}

		ScopedVkPipelineCacheHook( VkDevice dev, const void* data, size_t size )
		{
			savedFn = VULKAN_HPP_DEFAULT_DISPATCHER.vkCreatePipelineCache;
			s_origFn = savedFn;
			s_initialData = data;
			s_initialSize = size;
			s_targetDevice = dev;
			s_capturedCache = VK_NULL_HANDLE;
			s_usedInitialData = false;
			if( savedFn != nullptr )
			{
				VULKAN_HPP_DEFAULT_DISPATCHER.vkCreatePipelineCache = &HookFn;
			}
		}

		~ScopedVkPipelineCacheHook()
		{
			if( savedFn != nullptr )
			{
				VULKAN_HPP_DEFAULT_DISPATCHER.vkCreatePipelineCache = savedFn;
			}
			s_origFn = nullptr;
			s_initialData = nullptr;
			s_initialSize = 0;
			s_targetDevice = VK_NULL_HANDLE;
		}
	};

	PFN_vkCreatePipelineCache ScopedVkPipelineCacheHook::s_origFn = nullptr;
	const void*               ScopedVkPipelineCacheHook::s_initialData = nullptr;
	size_t                    ScopedVkPipelineCacheHook::s_initialSize = 0;
	VkDevice                  ScopedVkPipelineCacheHook::s_targetDevice = VK_NULL_HANDLE;
	VkPipelineCache           ScopedVkPipelineCacheHook::s_capturedCache = VK_NULL_HANDLE;
	bool                      ScopedVkPipelineCacheHook::s_usedInitialData = false;

#if defined( _WIN32 )
	static std::wstring NarrowToWidePath( const char* path )
	{
		if( path == nullptr || path[0] == '\0' )
		{
			return std::wstring();
		}
		int len = MultiByteToWideChar( CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, nullptr, 0 );
		UINT cp = CP_UTF8;
		if( len <= 0 )
		{
			cp = CP_ACP;
			len = MultiByteToWideChar( cp, 0, path, -1, nullptr, 0 );
		}
		if( len <= 0 )
		{
			return std::wstring();
		}
		std::wstring out( static_cast<size_t>( len ), L'\0' );
		MultiByteToWideChar( cp, 0, path, -1, &out[0], len );
		if( !out.empty() && out.back() == L'\0' )
		{
			out.pop_back();
		}
		return out;
	}
#endif

	static FILE* OpenVkCacheFile( const char* path, const char* mode )
	{
		if( path == nullptr || path[0] == '\0' || mode == nullptr )
		{
			return nullptr;
		}
#if defined( _WIN32 )
		const std::wstring wPath = NarrowToWidePath( path );
		const std::wstring wMode = NarrowToWidePath( mode );
		if( wPath.empty() || wMode.empty() )
		{
			return nullptr;
		}
		return _wfopen( wPath.c_str(), wMode.c_str() );
#else
		return fopen( path, mode );
#endif
	}

	static void RemoveVkCacheFile( const char* path )
	{
		if( path == nullptr || path[0] == '\0' )
		{
			return;
		}
#if defined( _WIN32 )
		const std::wstring wPath = NarrowToWidePath( path );
		if( !wPath.empty() )
		{
			_wremove( wPath.c_str() );
		}
#else
		remove( path );
#endif
	}

	static void PruneStaleVkDriverCaches( const idStr& activePath, uint32_t vendorID, uint32_t deviceID )
	{
		if( activePath.IsEmpty() )
		{
			return;
		}
		const char* raw = activePath.c_str();
		const char* lastSlash = strrchr( raw, '/' );
		const char* lastBack = strrchr( raw, '\\' );
		const char* sep = ( lastSlash > lastBack ) ? lastSlash : lastBack;
		if( sep == nullptr )
		{
			return;
		}
		idStr dirPath;
		dirPath.CopyRange( raw, 0, static_cast<int>( sep - raw ) );
		const idStr activeName( sep + 1 );
		const idStr prefix = va( "vk_driver_cache_%04x_%04x_", vendorID, deviceID );
		const int prefixLen = prefix.Length();

#if defined( _WIN32 )
		const idStr pattern = dirPath + "\\" + prefix + "*.bin";
		const std::wstring wPattern = NarrowToWidePath( pattern.c_str() );
		const std::wstring wActive = NarrowToWidePath( activeName.c_str() );
		if( wPattern.empty() )
		{
			return;
		}
		WIN32_FIND_DATAW fd = {};
		HANDLE hFind = FindFirstFileW( wPattern.c_str(), &fd );
		if( hFind != INVALID_HANDLE_VALUE )
		{
			const std::wstring wDir = NarrowToWidePath( dirPath.c_str() );
			do
			{
				if( ( fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) != 0 )
				{
					continue;
				}
				if( _wcsicmp( fd.cFileName, wActive.c_str() ) != 0 )
				{
					const std::wstring wFull = wDir + L"\\" + fd.cFileName;
					DeleteFileW( wFull.c_str() );
				}
			}
			while( FindNextFileW( hFind, &fd ) );
			FindClose( hFind );
		}
#else
		DIR* dir = opendir( dirPath.c_str() );
		if( dir != nullptr )
		{
			while( struct dirent* ent = readdir( dir ) )
			{
				const idStr name( ent->d_name );
				if( idStr::Icmpn( name.c_str(), prefix.c_str(), prefixLen ) == 0
						&& name.Length() > prefixLen + 4
						&& idStr::Icmp( name.c_str() + name.Length() - 4, ".bin" ) == 0
						&& name.Icmp( activeName.c_str() ) != 0 )
				{
					const idStr full = dirPath + "/" + name;
					remove( full.c_str() );
				}
			}
			closedir( dir );
		}
#endif
	}
}

template <typename T>
static std::vector<T> setToVector( const std::unordered_set<T>& set )
{
	std::vector<T> ret;
	for( const auto& s : set )
	{
		ret.push_back( s );
	}

	return ret;
}

bool DeviceManager_VK::createInstance()
{
	if( !m_DeviceParams.headless )
	{
#if defined( VULKAN_USE_PLATFORM_SDL )
		// SRS - Populate enabledExtensions with required SDL instance extensions
		auto sdl_instanceExtensions = get_required_extensions();
		for( auto instanceExtension : sdl_instanceExtensions )
		{
			enabledExtensions.instance.insert( instanceExtension );
		}
#elif defined( VK_USE_PLATFORM_WIN32_KHR )
		enabledExtensions.instance.insert( VK_KHR_SURFACE_EXTENSION_NAME );
		enabledExtensions.instance.insert( VK_KHR_WIN32_SURFACE_EXTENSION_NAME );
#endif
	}

	// add instance extensions requested by the user
	for( const std::string& name : m_DeviceParams.requiredVulkanInstanceExtensions )
	{
		enabledExtensions.instance.insert( name );
	}
	for( const std::string& name : m_DeviceParams.optionalVulkanInstanceExtensions )
	{
		optionalExtensions.instance.insert( name );
	}

	// add layers requested by the user
	for( const std::string& name : m_DeviceParams.requiredVulkanLayers )
	{
		enabledExtensions.layers.insert( name );
	}
	for( const std::string& name : m_DeviceParams.optionalVulkanLayers )
	{
		optionalExtensions.layers.insert( name );
	}

	std::unordered_set<std::string> requiredExtensions = enabledExtensions.instance;

	// figure out which optional extensions are supported
	for( const auto& instanceExt : vk::enumerateInstanceExtensionProperties() )
	{
		const std::string name = instanceExt.extensionName;
		if( optionalExtensions.instance.find( name ) != optionalExtensions.instance.end() )
		{
			enabledExtensions.instance.insert( name );
		}

		requiredExtensions.erase( name );
	}

	if( !requiredExtensions.empty() )
	{
		std::stringstream ss;
		ss << "Cannot create a Vulkan instance because the following required extension(s) are not supported:";
		for( const auto& ext : requiredExtensions )
		{
			ss << std::endl << "  - " << ext;
		}

		common->FatalError( "%s", ss.str().c_str() );
		return false;
	}

	common->Printf( "Enabled Vulkan instance extensions:\n" );
	for( const auto& ext : enabledExtensions.instance )
	{
		common->Printf( "    %s\n", ext.c_str() );
	}

	std::unordered_set<std::string> requiredLayers = enabledExtensions.layers;

	auto instanceVersion = vk::enumerateInstanceVersion();
	for( const auto& layer : vk::enumerateInstanceLayerProperties() )
	{
		const std::string name = layer.layerName;
		if( optionalExtensions.layers.find( name ) != optionalExtensions.layers.end() )
		{
			enabledExtensions.layers.insert( name );
		}

		requiredLayers.erase( name );
	}

	if( !requiredLayers.empty() )
	{
		std::stringstream ss;
		ss << "Cannot create a Vulkan instance because the following required layer(s) are not supported:";
		for( const auto& ext : requiredLayers )
		{
			ss << std::endl << "  - " << ext;
		}

		common->FatalError( "%s", ss.str().c_str() );
		return false;
	}

	common->Printf( "Enabled Vulkan layers:\n" );
	for( const auto& layer : enabledExtensions.layers )
	{
		common->Printf( "    %s\n", layer.c_str() );
	}

	auto instanceExtVec = stringSetToVector( enabledExtensions.instance );
	auto layerVec = stringSetToVector( enabledExtensions.layers );

	auto applicationInfo = vk::ApplicationInfo()
						   .setApiVersion( VK_MAKE_VERSION( 1, 2, 0 ) );

	// create the vulkan instance
	vk::InstanceCreateInfo info = vk::InstanceCreateInfo()
								  .setEnabledLayerCount( uint32_t( layerVec.size() ) )
								  .setPpEnabledLayerNames( layerVec.data() )
								  .setEnabledExtensionCount( uint32_t( instanceExtVec.size() ) )
								  .setPpEnabledExtensionNames( instanceExtVec.data() )
								  .setPApplicationInfo( &applicationInfo );

#if defined(__APPLE__)
#if defined( VK_KHR_portability_enumeration )
	if( IsVulkanInstanceExtensionEnabled( VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME ) )
	{
		info.setFlags( vk::InstanceCreateFlagBits( VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR ) );
	}
#endif

	std::vector<vk::LayerSettingEXT> layerSettings;
	vk::LayerSettingsCreateInfoEXT layerSettingsCreateInfo;

	const vk::Bool32 valueTrue = vk::True, valueFalse = vk::False;
	const int32_t useMTLHeap = r_mvkUseMTLHeap.GetInteger();
	const float timestampPeriodLowPassAlpha = 1.0;
	const int32_t logLevelErrorsOnly = 1; // MVK_CONFIG_LOG_LEVEL_ERROR

	if( IsVulkanInstanceExtensionEnabled( VK_EXT_LAYER_SETTINGS_EXTENSION_NAME ) )
	{
		// SRS - Use MoltenVK layer for configuration via standardized VK_EXT_layer_settings extension
		vk::LayerSettingEXT layerSetting = { "MoltenVK", "", vk::LayerSettingTypeEXT( 0 ), 1, nullptr };

		// SRS - Set MoltenVK's synchronous queue submit option for vkQueueSubmit() & vkQueuePresentKHR()
		layerSetting.pSettingName = "MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS";
		layerSetting.type = vk::LayerSettingTypeEXT::eBool32;
		layerSetting.pValues = r_mvkSynchronousQueueSubmits.GetBool() ? &valueTrue : &valueFalse;
		layerSettings.push_back( layerSetting );

		// SRS - Enable MoltenVK's image view swizzle feature in case we don't have native image view swizzle
		layerSetting.pSettingName = "MVK_CONFIG_FULL_IMAGE_VIEW_SWIZZLE";
		layerSetting.type = vk::LayerSettingTypeEXT::eBool32;
		layerSetting.pValues = &valueTrue;
		layerSettings.push_back( layerSetting );

		// SRS - Set MoltenVK's Metal argument buffer option for controlling descriptor resource scaling
		layerSetting.pSettingName = "MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS";
		layerSetting.type = vk::LayerSettingTypeEXT::eBool32;
		layerSetting.pValues = r_mvkUseMetalArgumentBuffers.GetBool() ? &valueTrue : &valueFalse;
		layerSettings.push_back( layerSetting );

		// SRS - Set MoltenVK's MTLHeap option for GPU memory suballocations (may cause issues on AMD GPUs)
		layerSetting.pSettingName = "MVK_CONFIG_USE_MTLHEAP";
		layerSetting.type = vk::LayerSettingTypeEXT::eInt32;
		layerSetting.pValues = &useMTLHeap;
		layerSettings.push_back( layerSetting );

		// SRS - Disable MoltenVK's timestampPeriod filter for HUD / Optick profiler timing calibration
		layerSetting.pSettingName = "MVK_CONFIG_TIMESTAMP_PERIOD_LOWPASS_ALPHA";
		layerSetting.type = vk::LayerSettingTypeEXT::eFloat32;
		layerSetting.pValues = &timestampPeriodLowPassAlpha;
		layerSettings.push_back( layerSetting );

#if defined( USE_MoltenVK )
		// SRS - Enable MoltenVK's performance tracking for display of Metal encoding timer on macOS
		layerSetting.pSettingName = "MVK_CONFIG_PERFORMANCE_TRACKING";
		layerSetting.type = vk::LayerSettingTypeEXT::eBool32;
		layerSetting.pValues = &valueTrue;
		layerSettings.push_back( layerSetting );

#if !defined( _DEBUG )
		// SRS - Set MoltenVK's log level to "errors only" for release builds to avoid verbose messages
		layerSetting.pSettingName = "MVK_CONFIG_LOG_LEVEL";
		layerSetting.type = vk::LayerSettingTypeEXT::eInt32;
		layerSetting.pValues = &logLevelErrorsOnly;
		layerSettings.push_back( layerSetting );
#endif
#endif

		layerSettingsCreateInfo.settingCount = uint32_t( layerSettings.size() );
		layerSettingsCreateInfo.pSettings = layerSettings.data();

		info.setPNext( &layerSettingsCreateInfo );
	}
#endif

	const vk::Result res = vk::createInstance( &info, nullptr, &m_VulkanInstance );
	if( res != vk::Result::eSuccess )
	{
		common->FatalError( "Failed to create a Vulkan instance, error code = %s", nvrhi::vulkan::resultToString( ( VkResult )res ) );
		return false;
	}

	VULKAN_HPP_DEFAULT_DISPATCHER.init( m_VulkanInstance );

	return true;
}

void DeviceManager_VK::installDebugCallback()
{
	auto info = vk::DebugReportCallbackCreateInfoEXT()
				.setFlags( vk::DebugReportFlagBitsEXT::eError |
						   vk::DebugReportFlagBitsEXT::eWarning |
						   //   vk::DebugReportFlagBitsEXT::eInformation |
						   vk::DebugReportFlagBitsEXT::ePerformanceWarning )
#if VK_HEADER_VERSION >= 304
				.setPfnCallback( vulkanDebugCallback )
#else
				.setPfnCallback( reinterpret_cast<PFN_vkDebugReportCallbackEXT>( vulkanDebugCallback ) )
#endif
				.setPUserData( this );

	const vk::Result res = m_VulkanInstance.createDebugReportCallbackEXT( &info, nullptr, &m_DebugReportCallback );
	assert( res == vk::Result::eSuccess );
}

bool DeviceManager_VK::pickPhysicalDevice()
{
	vk::Format requestedFormat = vk::Format( nvrhi::vulkan::convertFormat( m_DeviceParams.swapChainFormat ) );
	vk::Extent2D requestedExtent( m_DeviceParams.backBufferWidth, m_DeviceParams.backBufferHeight );

	auto devices = m_VulkanInstance.enumeratePhysicalDevices();

	// Start building an error message in case we cannot find a device.
	std::stringstream errorStream;
	errorStream << "Cannot find a Vulkan device that supports all the required extensions and properties.";

	// build a list of GPUs
	std::vector<vk::PhysicalDevice> discreteGPUs;
	std::vector<vk::PhysicalDevice> otherGPUs;
	for( const auto& dev : devices )
	{
		auto prop = dev.getProperties();

		errorStream << std::endl << prop.deviceName.data() << ":";

		// check that all required device extensions are present
		std::unordered_set<std::string> requiredExtensions = enabledExtensions.device;
		auto deviceExtensions = dev.enumerateDeviceExtensionProperties();
		for( const auto& ext : deviceExtensions )
		{
			requiredExtensions.erase( std::string( ext.extensionName.data() ) );
		}

		bool deviceIsGood = true;

		if( !requiredExtensions.empty() )
		{
			// device is missing one or more required extensions
			for( const auto& ext : requiredExtensions )
			{
				errorStream << std::endl << "  - missing " << ext;
			}
			deviceIsGood = false;
		}

		auto deviceFeatures = dev.getFeatures();
		if( !deviceFeatures.samplerAnisotropy )
		{
			// device is a toaster oven
			errorStream << std::endl << "  - does not support samplerAnisotropy";
			deviceIsGood = false;
		}
		if( !deviceFeatures.textureCompressionBC )
		{
			errorStream << std::endl << "  - does not support textureCompressionBC";
			deviceIsGood = false;
		}

		if( !m_DeviceParams.headless )
		{
			// check that this device supports our intended swap chain creation parameters
			auto surfaceCaps = dev.getSurfaceCapabilitiesKHR( m_WindowSurface );
			auto surfaceFmts = dev.getSurfaceFormatsKHR( m_WindowSurface );
			auto surfacePModes = dev.getSurfacePresentModesKHR( m_WindowSurface );

			// SRS/Ricardo Garcia rg3 - clamp swapChainBufferCount to the min/max capabilities of the surface
			m_DeviceParams.swapChainBufferCount = Max( surfaceCaps.minImageCount, m_DeviceParams.swapChainBufferCount );
			m_DeviceParams.swapChainBufferCount = surfaceCaps.maxImageCount > 0 ? Min( m_DeviceParams.swapChainBufferCount, surfaceCaps.maxImageCount ) : m_DeviceParams.swapChainBufferCount;

			bool surfaceFormatPresent = false;
			for( const vk::SurfaceFormatKHR& surfaceFmt : surfaceFmts )
			{
				if( surfaceFmt.format == requestedFormat )
				{
					surfaceFormatPresent = true;
					break;
				}
			}

			if( !surfaceFormatPresent )
			{
				// can't create a swap chain using the format requested
				errorStream << std::endl << "  - does not support the requested swap chain format";
				deviceIsGood = false;
			}

			if( find( surfacePModes.begin(), surfacePModes.end(), vk::PresentModeKHR::eFifo ) == surfacePModes.end() )
			{
				// this should never happen since eFifo is mandatory according to the Vulkan spec
				errorStream << std::endl << "  - does not support the required surface present modes";
				deviceIsGood = false;
			}

			if( !findQueueFamilies( dev, m_WindowSurface ) )
			{
				// device doesn't have all the queue families we need
				errorStream << std::endl << "  - does not support the necessary queue types";
				deviceIsGood = false;
			}

			// check that we can present from the graphics queue
			uint32_t canPresent = dev.getSurfaceSupportKHR( m_GraphicsQueueFamily, m_WindowSurface );
			if( !canPresent )
			{
				errorStream << std::endl << "  - cannot present";
				deviceIsGood = false;
			}
		}
		else
		{
			if( !findQueueFamilies( dev, nullptr ) )
			{
				errorStream << std::endl << "  - does not support the necessary queue types";
				deviceIsGood = false;
			}
		}

		if( !deviceIsGood )
		{
			continue;
		}

		if( prop.deviceType == vk::PhysicalDeviceType::eDiscreteGpu )
		{
			discreteGPUs.push_back( dev );
		}
		else
		{
			otherGPUs.push_back( dev );
		}
	}

	// pick the first discrete GPU if it exists, otherwise the first integrated GPU
	if( !discreteGPUs.empty() )
	{
		glConfig.vendor = getGPUVendor( discreteGPUs[0].getProperties().vendorID );
		if( r_vkEmulateVendor.GetInteger() == 1 )
		{
			glConfig.vendor = VENDOR_AMD;
		}
		glConfig.gpuType = GPU_TYPE_DISCRETE;
		m_VulkanPhysicalDevice = discreteGPUs[0];
		return true;
	}

	if( !otherGPUs.empty() )
	{
		glConfig.vendor = getGPUVendor( otherGPUs[0].getProperties().vendorID );
		if( r_vkEmulateVendor.GetInteger() == 1 )
		{
			glConfig.vendor = VENDOR_AMD;
		}
		glConfig.gpuType = GPU_TYPE_OTHER;
		m_VulkanPhysicalDevice = otherGPUs[0];
		return true;
	}

	common->FatalError( "%s", errorStream.str().c_str() );

	return false;
}

bool DeviceManager_VK::findQueueFamilies( vk::PhysicalDevice physicalDevice, vk::SurfaceKHR surface )
{
	auto props = physicalDevice.getQueueFamilyProperties();

	for( int i = 0; i < int( props.size() ); i++ )
	{
		const auto& queueFamily = props[i];

		if( m_GraphicsQueueFamily == -1 )
		{
			if( queueFamily.queueCount > 0 &&
					( queueFamily.queueFlags & vk::QueueFlagBits::eGraphics ) )
			{
				m_GraphicsQueueFamily = i;
			}
		}

		if( m_ComputeQueueFamily == -1 )
		{
			if( queueFamily.queueCount > 0 &&
					( queueFamily.queueFlags & vk::QueueFlagBits::eCompute ) &&
					!( queueFamily.queueFlags & vk::QueueFlagBits::eGraphics ) )
			{
				m_ComputeQueueFamily = i;
			}
		}

		if( m_TransferQueueFamily == -1 )
		{
			if( queueFamily.queueCount > 0 &&
					( queueFamily.queueFlags & vk::QueueFlagBits::eTransfer ) &&
					!( queueFamily.queueFlags & vk::QueueFlagBits::eCompute ) &&
					!( queueFamily.queueFlags & vk::QueueFlagBits::eGraphics ) )
			{
				m_TransferQueueFamily = i;
			}
		}

		if( !m_DeviceParams.headless && surface && m_PresentQueueFamily == -1 )
		{
			vk::Bool32 presentSupported;
			// SRS - Use portable implmentation for detecting presentation support vs. Windows-specific Vulkan call
			if( queueFamily.queueCount > 0 &&
					physicalDevice.getSurfaceSupportKHR( i, surface, &presentSupported ) == vk::Result::eSuccess )
			{
				if( presentSupported )
				{
					m_PresentQueueFamily = i;
				}
			}
		}
	}

	if( m_DeviceParams.headless || !surface )
	{
		m_PresentQueueFamily = m_GraphicsQueueFamily;
	}

	if( m_GraphicsQueueFamily == -1 ||
			( !m_DeviceParams.headless && m_PresentQueueFamily == -1 ) ||
			( m_ComputeQueueFamily == -1 && m_DeviceParams.enableComputeQueue ) ||
			( m_TransferQueueFamily == -1 && m_DeviceParams.enableCopyQueue ) )
	{
		return false;
	}

	return true;
}

bool DeviceManager_VK::createDevice()
{
	// figure out which optional extensions are supported
	auto deviceExtensions = m_VulkanPhysicalDevice.enumerateDeviceExtensionProperties();

	// ---- TRACK J ( WP-J33 ) + WP-RTSSR ----
	// r_rayTracing / r_bakeRayTracing ask for the ray-query set all-or-nothing: acceleration structures, deferred host
	// operations, ray query, and ray-tracing pipeline, each extension present AND its feature reported, with Vulkan 1.2's
	// bufferDeviceAddress ( acceleration structures need it ). VK_KHR_ray_tracing_pipeline ( rayTracingPipeline = true,
	// rayTraversalPrimitiveCulling = false ) is required alongside ray queries because upstream NVRHI maps
	// ResourceStates::AccelStructRead barriers to eRayTracingShaderKHR ( VUID 07946 ) and SBT buffer usages; a device
	// that lacks any of them ( including ray-query-only GPUs without rayTracingPipeline ) disables the whole RT set.
	// VK_KHR_pipeline_library stays off ( not required by Vulkan spec for VK_KHR_ray_tracing_pipeline and unused here ).
	bool rayQuerySet = false;
	if( m_DeviceParams.enableRayTracingExtensions )
	{
		bool hasAccelStructExt = false;
		bool hasDeferredHostOpsExt = false;
		bool hasRayQueryExt = false;
		bool hasRayPipelineExt = false;
		for( const auto& ext : deviceExtensions )
		{
			const std::string name = ext.extensionName;
			if( name == VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME )
			{
				hasAccelStructExt = true;
			}
			else if( name == VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME )
			{
				hasDeferredHostOpsExt = true;
			}
			else if( name == VK_KHR_RAY_QUERY_EXTENSION_NAME )
			{
				hasRayQueryExt = true;
			}
			else if( name == VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME )
			{
				hasRayPipelineExt = true;
			}
		}
		bool hasRayQueryFeatures = false;
		bool hasRayPipelineFeatures = false;
		if( hasAccelStructExt && hasDeferredHostOpsExt && hasRayQueryExt )
		{
			// the feature structs may be chained only once their extensions are known to be there
			vk::PhysicalDeviceRayQueryFeaturesKHR queriedRayQuery;
			vk::PhysicalDeviceAccelerationStructureFeaturesKHR queriedAccelStruct;
			vk::PhysicalDeviceRayTracingPipelineFeaturesKHR queriedRayPipeline;
			vk::PhysicalDeviceVulkan12Features queried12;
			if( hasRayPipelineExt )
			{
				queriedRayQuery.pNext = &queriedRayPipeline;
			}
			queriedAccelStruct.pNext = &queriedRayQuery;
			queried12.pNext = &queriedAccelStruct;
			vk::PhysicalDeviceFeatures2 queried;
			queried.pNext = &queried12;
			m_VulkanPhysicalDevice.getFeatures2( &queried );
			hasRayQueryFeatures = queriedAccelStruct.accelerationStructure && queriedRayQuery.rayQuery && queried12.bufferDeviceAddress;
			hasRayPipelineFeatures = hasRayPipelineExt && queriedRayPipeline.rayTracingPipeline;
			rayQuerySet = hasRayQueryFeatures && hasRayPipelineFeatures;
		}
		if( !rayQuerySet )
		{
			if( hasRayQueryFeatures && !hasRayPipelineFeatures )
			{
				common->Warning( "r_rayTracing / r_bakeRayTracing: the device has ray queries without VK_KHR_ray_tracing_pipeline (required by NVRHI acceleration-structure barriers); the device is made without ray tracing" );
			}
			else
			{
				common->Warning( "r_rayTracing / r_bakeRayTracing: the device lacks ray queries, acceleration structures, ray-tracing pipeline or buffer device addresses; the device is made without them" );
			}
		}
	}
	// ---- END TRACK J ----

	for( const auto& ext : deviceExtensions )
	{
		const std::string name = ext.extensionName;
		if( optionalExtensions.device.find( name ) != optionalExtensions.device.end() )
		{
			enabledExtensions.device.insert( name );
		}

		// TRACK J ( WP-J33 ) + WP-RTSSR: rayQuerySet above already verified VK_KHR_ray_tracing_pipeline so
		// NVRHI's AccelStructRead stage barriers (VUID 07946) and SBT usages satisfy Vulkan validation
		if( rayQuerySet && m_RayTracingExtensions.find( name ) != m_RayTracingExtensions.end() &&
				name != VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME )
		{
			enabledExtensions.device.insert( name );
		}
	}

	bool accelStructSupported = false;
	bool bufferAddressSupported = false;
	bool rayPipelineSupported = false;
	bool rayQuerySupported = false;
	bool meshletsSupported = false;
	bool vrsSupported = false;
	bool sync2Supported = false;

	common->Printf( "Enabled Vulkan device extensions:\n" );
	for( const auto& ext : enabledExtensions.device )
	{
		common->Printf( "    %s\n", ext.c_str() );

		if( ext == VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME )
		{
			accelStructSupported = true;
		}
		else if( ext == VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME )
		{
			// RB: only makes problems at the moment
			bufferAddressSupported = true;
		}
		else if( ext == VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME )
		{
			rayPipelineSupported = true;
		}
		else if( ext == VK_KHR_RAY_QUERY_EXTENSION_NAME )
		{
			rayQuerySupported = true;
		}
		else if( ext == VK_NV_MESH_SHADER_EXTENSION_NAME )
		{
			meshletsSupported = true;
		}
		else if( ext == VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME )
		{
			vrsSupported = true;
		}
		else if( ext == VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME )
		{
			sync2Supported = true;
		}
		else if( ext == VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME )
		{
			displayTimingEnabled = true;
		}
	}

	// TRACK J ( WP-J33 ): the ray-query set was checked against Vulkan 1.2's core bufferDeviceAddress, which a driver may
	// report without the KHR extension's name; the feature is then enabled below all the same
	if( rayQuerySet )
	{
		bufferAddressSupported = true;
	}

	std::unordered_set<int> uniqueQueueFamilies =
	{
		m_GraphicsQueueFamily,
		m_PresentQueueFamily
	};

	if( m_DeviceParams.enableComputeQueue )
	{
		uniqueQueueFamilies.insert( m_ComputeQueueFamily );
	}

	if( m_DeviceParams.enableCopyQueue )
	{
		uniqueQueueFamilies.insert( m_TransferQueueFamily );
	}

	float priority = 1.f;
	std::vector<vk::DeviceQueueCreateInfo> queueDesc;
	for( int queueFamily : uniqueQueueFamilies )
	{
		queueDesc.push_back( vk::DeviceQueueCreateInfo()
							 .setQueueFamilyIndex( queueFamily )
							 .setQueueCount( 1 )
							 .setPQueuePriorities( &priority ) );
	}

	auto accelStructFeatures = vk::PhysicalDeviceAccelerationStructureFeaturesKHR()
							   .setAccelerationStructure( true );
	auto rayPipelineFeatures = vk::PhysicalDeviceRayTracingPipelineFeaturesKHR()
							   .setRayTracingPipeline( true )
							   .setRayTraversalPrimitiveCulling( false );
	auto rayQueryFeatures = vk::PhysicalDeviceRayQueryFeaturesKHR()
							.setRayQuery( true );
	auto meshletFeatures = vk::PhysicalDeviceMeshShaderFeaturesNV()
						   .setTaskShader( true )
						   .setMeshShader( true );

	// SRS - get/set shading rate features which are detected individually by nvrhi (not just at extension level)
	vk::PhysicalDeviceFeatures2 actualDeviceFeatures2;
	vk::PhysicalDeviceFragmentShadingRateFeaturesKHR fragmentShadingRateFeatures;
	actualDeviceFeatures2.pNext = &fragmentShadingRateFeatures;
	m_VulkanPhysicalDevice.getFeatures2( &actualDeviceFeatures2 );

	auto vrsFeatures = vk::PhysicalDeviceFragmentShadingRateFeaturesKHR()
					   .setPipelineFragmentShadingRate( fragmentShadingRateFeatures.pipelineFragmentShadingRate )
					   .setPrimitiveFragmentShadingRate( fragmentShadingRateFeatures.primitiveFragmentShadingRate )
					   .setAttachmentFragmentShadingRate( fragmentShadingRateFeatures.attachmentFragmentShadingRate );

	auto sync2Features = vk::PhysicalDeviceSynchronization2FeaturesKHR()
						 .setSynchronization2( true );

	void* pNext = nullptr;

#define APPEND_EXTENSION(condition, desc) if (condition) { (desc).pNext = pNext; pNext = &(desc); }  // NOLINT(cppcoreguidelines-macro-usage)
#if defined(__APPLE__) && defined( VK_KHR_portability_subset )
	auto portabilityFeatures = vk::PhysicalDevicePortabilitySubsetFeaturesKHR()
#if USE_OPTICK
							   .setEvents( true )
#endif
							   .setImageViewFormatSwizzle( true );

	APPEND_EXTENSION( IsVulkanDeviceExtensionEnabled( VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME ), portabilityFeatures )
#endif
	APPEND_EXTENSION( accelStructSupported, accelStructFeatures )
	APPEND_EXTENSION( rayPipelineSupported, rayPipelineFeatures )
	APPEND_EXTENSION( rayQuerySupported, rayQueryFeatures )
	APPEND_EXTENSION( meshletsSupported, meshletFeatures )
	APPEND_EXTENSION( vrsSupported, vrsFeatures )
	APPEND_EXTENSION( sync2Supported, sync2Features )
#undef APPEND_EXTENSION

	auto deviceFeatures = vk::PhysicalDeviceFeatures()
						  .setShaderImageGatherExtended( true )
						  .setShaderStorageImageReadWithoutFormat( actualDeviceFeatures2.features.shaderStorageImageReadWithoutFormat )
						  .setSamplerAnisotropy( true )
						  .setTessellationShader( actualDeviceFeatures2.features.tessellationShader )
						  .setTextureCompressionBC( true )
						  .setGeometryShader( actualDeviceFeatures2.features.geometryShader )
						  .setFillModeNonSolid( actualDeviceFeatures2.features.fillModeNonSolid )
						  .setImageCubeArray( true )
						  .setDualSrcBlend( true )
						  // WP-J21: the _hdrGlow pipelines give the glow mask its own blend and write mask
						  .setIndependentBlend( actualDeviceFeatures2.features.independentBlend )
						  // Wave 4D ( AVBOIT ): fragment shader UAV stores and image atomics
						  .setFragmentStoresAndAtomics( actualDeviceFeatures2.features.fragmentStoresAndAtomics )
						  .setSampleRateShading( actualDeviceFeatures2.features.sampleRateShading )
						  .setDepthBiasClamp( actualDeviceFeatures2.features.depthBiasClamp );
	m_DeviceParams.independentBlend = ( actualDeviceFeatures2.features.independentBlend != VK_FALSE );
	m_DeviceParams.sampleRateShading = ( actualDeviceFeatures2.features.sampleRateShading != VK_FALSE );
	m_DeviceParams.depthBiasClamp = ( actualDeviceFeatures2.features.depthBiasClamp != VK_FALSE );

	auto vulkan12features = vk::PhysicalDeviceVulkan12Features()
							.setDescriptorIndexing( true )
							.setRuntimeDescriptorArray( true )
							.setDescriptorBindingPartiallyBound( true )
							.setDescriptorBindingVariableDescriptorCount( true )
							.setTimelineSemaphore( true )
							.setShaderSampledImageArrayNonUniformIndexing( true )
							.setBufferDeviceAddress( bufferAddressSupported )
#if USE_OPTICK
							.setHostQueryReset( true )
#endif
							.setPNext( pNext );

	auto extVec = stringSetToVector( enabledExtensions.device );

	auto deviceDesc = vk::DeviceCreateInfo()
					  .setPQueueCreateInfos( queueDesc.data() )
					  .setQueueCreateInfoCount( uint32_t( queueDesc.size() ) )
					  .setPEnabledFeatures( &deviceFeatures )
					  .setEnabledExtensionCount( uint32_t( extVec.size() ) )
					  .setPpEnabledExtensionNames( extVec.data() )
					  .setPNext( &vulkan12features );

	const vk::Result res = m_VulkanPhysicalDevice.createDevice( &deviceDesc, nullptr, &m_VulkanDevice );
	if( res != vk::Result::eSuccess )
	{
		common->FatalError( "Failed to create a Vulkan physical device, error code = %s", nvrhi::vulkan::resultToString( ( VkResult )res ) );
		return false;
	}

	// TRACK J ( WP-J33 ): NVRHI learns of buffer device addresses from the KHR extension's name when the driver lists it;
	// the ray bake's device also tells it of Vulkan 1.2's core feature, which a driver may report without that name
	m_RayBufferDeviceAddress = rayQuerySet;

	m_VulkanDevice.getQueue( m_GraphicsQueueFamily, 0, &m_GraphicsQueue );
	if( m_DeviceParams.enableComputeQueue )
	{
		m_VulkanDevice.getQueue( m_ComputeQueueFamily, 0, &m_ComputeQueue );
	}
	if( m_DeviceParams.enableCopyQueue )
	{
		m_VulkanDevice.getQueue( m_TransferQueueFamily, 0, &m_TransferQueue );
	}
	if( !m_DeviceParams.headless )
	{
		m_VulkanDevice.getQueue( m_PresentQueueFamily, 0, &m_PresentQueue );
	}
	else
	{
		m_PresentQueue = m_GraphicsQueue;
	}

	VULKAN_HPP_DEFAULT_DISPATCHER.init( m_VulkanDevice );

	// SRS - Determine if preferred image depth/stencil format D24S8 is supported (issue with Vulkan on AMD GPUs)
	vk::ImageFormatProperties imageFormatProperties;
	const vk::Result ret = m_VulkanPhysicalDevice.getImageFormatProperties( vk::Format::eD24UnormS8Uint,
						   vk::ImageType::e2D,
						   vk::ImageTiling::eOptimal,
						   vk::ImageUsageFlags( vk::ImageUsageFlagBits::eDepthStencilAttachment ),
						   vk::ImageCreateFlags( 0 ),
						   &imageFormatProperties );
	m_DeviceParams.enableImageFormatD24S8 = ( ret == vk::Result::eSuccess );
	if( r_vkEmulateVendor.GetInteger() == 1 )
	{
		m_DeviceParams.enableImageFormatD24S8 = false;
	}

	// ---- TRACK J ( WP-J17 ): the MSAA counts of the main view's multisampled targets: the device's framebuffer and sampled
	// limits, then each format with the usage NVRHI gives a render target ( attachment, sampled, transfer ). The depth is the
	// format the scene's depth image takes: D32S8 under reversed depth, D24S8 otherwise where the device has it ----
	{
		const vk::PhysicalDeviceLimits limits = m_VulkanPhysicalDevice.getProperties().limits;
		uint32_t counts = ( uint32_t )( limits.framebufferColorSampleCounts & limits.framebufferDepthSampleCounts & limits.framebufferStencilSampleCounts
										& limits.sampledImageColorSampleCounts & limits.sampledImageDepthSampleCounts );
		const vk::ImageUsageFlags colorUsage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst;
		const vk::ImageUsageFlags depthUsage = vk::ImageUsageFlagBits::eDepthStencilAttachment | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst;
#if ID_REVERSED_Z
		const vk::Format depthFormat = vk::Format::eD32SfloatS8Uint;
#else
		const vk::Format depthFormat = m_DeviceParams.enableImageFormatD24S8 ? vk::Format::eD24UnormS8Uint : vk::Format::eD32SfloatS8Uint;
#endif
		const struct
		{
			vk::Format				format;
			vk::ImageUsageFlags		usage;
		} formats[] =
		{
			{ vk::Format::eR16G16B16A16Sfloat, colorUsage },	// colour
			{ depthFormat, depthUsage },
			{ vk::Format::eR16G16Sfloat, colorUsage },			// the glow mask ( phase B: the normals and the fog's sky mask are single-sampled )
		};
		for( int i = 0; i < ( int )( sizeof( formats ) / sizeof( formats[0] ) ); i++ )
		{
			vk::ImageFormatProperties formatProperties;
			if( m_VulkanPhysicalDevice.getImageFormatProperties( formats[i].format, vk::ImageType::e2D, vk::ImageTiling::eOptimal, formats[i].usage,
					vk::ImageCreateFlags( 0 ), &formatProperties ) != vk::Result::eSuccess )
			{
				counts = 1;
				break;
			}
			counts &= ( uint32_t )formatProperties.sampleCounts;
		}
		m_DeviceParams.msaaSampleMask = ( counts & ( 2 | 4 | 8 ) ) | 1;
		common->Printf( "MSAA: the device makes %s%s%s%s samples for the scene's targets\n", ( counts & 2 ) ? "2 " : "", ( counts & 4 ) ? "4 " : "", ( counts & 8 ) ? "8 " : "", ( ( counts & ( 2 | 4 | 8 ) ) == 0 ) ? "( none above 1 ) " : "" );
	}
	// ---- END TRACK J ----

	// Wave 4D ( AVBOIT ): fragmentStoresAndAtomics + optimal-tiling R32_UINT atomic storage image support
	{
		const vk::FormatProperties r32uiProps = m_VulkanPhysicalDevice.getFormatProperties( vk::Format::eR32Uint );
		const bool r32uiAtomic = ( r32uiProps.optimalTilingFeatures & vk::FormatFeatureFlagBits::eStorageImageAtomic ) != vk::FormatFeatureFlags();
		m_DeviceParams.fragmentStoresAndAtomics = ( actualDeviceFeatures2.features.fragmentStoresAndAtomics != VK_FALSE ) && r32uiAtomic;
		common->Printf( "Fragment stores/atomics: %s (fragmentStoresAndAtomics=%d, R32_UINT storageImageAtomic=%d)\n",
						m_DeviceParams.fragmentStoresAndAtomics ? "supported" : "unsupported",
						( int )( actualDeviceFeatures2.features.fragmentStoresAndAtomics != VK_FALSE ),
						( int )r32uiAtomic );
	}

	if( !m_DeviceParams.headless && m_WindowSurface )
	{
		// SRS/rg3 - Determine which Vulkan surface present modes are supported by device and surface
		auto surfacePModes = m_VulkanPhysicalDevice.getSurfacePresentModesKHR( m_WindowSurface );
		enablePModeMailbox = find( surfacePModes.begin(), surfacePModes.end(), vk::PresentModeKHR::eMailbox ) != surfacePModes.end();
		enablePModeImmediate = find( surfacePModes.begin(), surfacePModes.end(), vk::PresentModeKHR::eImmediate ) != surfacePModes.end();
		enablePModeFifoRelaxed = find( surfacePModes.begin(), surfacePModes.end(), vk::PresentModeKHR::eFifoRelaxed ) != surfacePModes.end();
	}

	// stash the device renderer string and api version
	auto prop = m_VulkanPhysicalDevice.getProperties();
	m_RendererString = std::string( prop.deviceName.data() );
	m_DeviceApiVersion = prop.apiVersion;

	// SRS - Check if timestamp queries are available on the Vulkan device and graphics queue
	auto queueProp = m_VulkanPhysicalDevice.getQueueFamilyProperties();
	glConfig.timerQueryAvailable = ( prop.limits.timestampPeriod > 0.0 ) &&
								   ( prop.limits.timestampComputeAndGraphics || queueProp[ m_GraphicsQueueFamily ].timestampValidBits > 0 );

#if defined( USE_AMD_ALLOCATOR )
	// SRS - initialize the vma allocator
	VmaVulkanFunctions vulkanFunctions = {};
	vulkanFunctions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
	vulkanFunctions.vkGetDeviceProcAddr = ( PFN_vkGetDeviceProcAddr )vkGetInstanceProcAddr( m_VulkanInstance, "vkGetDeviceProcAddr" );

	VmaAllocatorCreateInfo allocatorCreateInfo = {};
	allocatorCreateInfo.vulkanApiVersion = VK_API_VERSION_1_2;
	allocatorCreateInfo.physicalDevice = m_VulkanPhysicalDevice;
	allocatorCreateInfo.device = m_VulkanDevice;
	allocatorCreateInfo.instance = m_VulkanInstance;
	allocatorCreateInfo.pVulkanFunctions = &vulkanFunctions;
	allocatorCreateInfo.flags = bufferAddressSupported ? VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT : 0;
	allocatorCreateInfo.preferredLargeHeapBlockSize = ( VkDeviceSize )r_vmaDeviceLocalMemoryMB.GetInteger() * 1024 * 1024;
	vmaCreateAllocator( &allocatorCreateInfo, &m_VmaAllocator );
#endif

	common->Printf( "Created Vulkan device: %s\n", m_RendererString.c_str() );

	return true;
}

/*
* Vulkan Example base class
*
* Copyright (C) by Sascha Willems - www.saschawillems.de
*
* This code is licensed under the MIT license (MIT) (http://opensource.org/licenses/MIT)
*/
bool DeviceManager_VK::createWindowSurface()
{
	// Create the platform-specific surface
#if defined( VULKAN_USE_PLATFORM_SDL )
	// SRS - Support generic SDL platform for linux and macOS
	auto res = vk::Result( CreateSDLWindowSurface( ( VkInstance )m_VulkanInstance, ( VkSurfaceKHR* )&m_WindowSurface ) );

#elif defined( VK_USE_PLATFORM_WIN32_KHR )
	auto surfaceCreateInfo = vk::Win32SurfaceCreateInfoKHR()
							 .setHinstance( ( HINSTANCE )windowInstance )
							 .setHwnd( ( HWND )windowHandle );

	auto res = m_VulkanInstance.createWin32SurfaceKHR( &surfaceCreateInfo, nullptr, &m_WindowSurface );
#endif

	if( res != vk::Result::eSuccess )
	{
		common->FatalError( "Failed to create a Vulkan window surface, error code = %s", nvrhi::vulkan::resultToString( ( VkResult )res ) );
		return false;
	}

	return true;
}

void DeviceManager_VK::destroySwapChain()
{
	if( m_VulkanDevice )
	{
		m_VulkanDevice.waitIdle();
	}

	for( vk::Semaphore sem : m_AcquireSemaphores )
	{
		if( sem )
		{
			m_VulkanDevice.destroySemaphore( sem );
		}
	}
	m_AcquireSemaphores.clear();
	m_AcquireSemaphoreIndex = 0;

	for( vk::Semaphore sem : m_RenderFinishedSemaphores )
	{
		if( sem )
		{
			m_VulkanDevice.destroySemaphore( sem );
		}
	}
	m_RenderFinishedSemaphores.clear();

	while( !m_SwapChainImages.empty() )
	{
		auto sci = m_SwapChainImages.back();
		m_SwapChainImages.pop_back();
		sci.rhiHandle = nullptr;
	}

	m_AcquiredThisFrame = false;

	if( m_SwapChain )
	{
		m_VulkanDevice.destroySwapchainKHR( m_SwapChain );
		m_SwapChain = nullptr;
	}
}

bool DeviceManager_VK::createSwapChain()
{
	m_SwapChainFormat =
	{
		vk::Format( nvrhi::vulkan::convertFormat( m_DeviceParams.swapChainFormat ) ),
		vk::ColorSpaceKHR::eSrgbNonlinear
	};

	// SRS - Clamp swap chain extent within the range supported by the device / window surface
	vk::SurfaceCapabilitiesKHR surfaceCaps = {};
	if( m_VulkanPhysicalDevice.getSurfaceCapabilitiesKHR( m_WindowSurface, &surfaceCaps ) != vk::Result::eSuccess )
	{
		m_SwapChainSuboptimalOrOutOfDate = true;
		return false;
	}
	const uint32_t clampedWidth = std::min<uint32_t>( surfaceCaps.maxImageExtent.width, std::max<uint32_t>( surfaceCaps.minImageExtent.width, m_DeviceParams.backBufferWidth ) );
	const uint32_t clampedHeight = std::min<uint32_t>( surfaceCaps.maxImageExtent.height, std::max<uint32_t>( surfaceCaps.minImageExtent.height, m_DeviceParams.backBufferHeight ) );
	if( clampedWidth == 0 || clampedHeight == 0 )
	{
		m_SwapChainSuboptimalOrOutOfDate = true;
		return false;
	}
	m_DeviceParams.backBufferWidth = clampedWidth;
	m_DeviceParams.backBufferHeight = clampedHeight;

	vk::Extent2D extent = vk::Extent2D( m_DeviceParams.backBufferWidth, m_DeviceParams.backBufferHeight );

	std::unordered_set<uint32_t> uniqueQueues =
	{
		uint32_t( m_GraphicsQueueFamily ),
		uint32_t( m_PresentQueueFamily )
	};

	std::vector<uint32_t> queues = setToVector( uniqueQueues );

	const bool enableSwapChainSharing = queues.size() > 1;

	// SRS/rg3 + WP-RR8 (T1.4): set up Vulkan present mode based on vsync setting, VRR state, and surface features
	const vk::PresentModeKHR presentMode = ChoosePresentMode( m_DeviceParams.vsyncEnabled );
	m_ActivePresentMode = presentMode;

	auto desc = vk::SwapchainCreateInfoKHR()
				.setSurface( m_WindowSurface )
				.setMinImageCount( m_DeviceParams.swapChainBufferCount )
				.setImageFormat( m_SwapChainFormat.format )
				.setImageColorSpace( m_SwapChainFormat.colorSpace )
				.setImageExtent( extent )
				.setImageArrayLayers( 1 )
				.setImageUsage( vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled )
				.setImageSharingMode( enableSwapChainSharing ? vk::SharingMode::eConcurrent : vk::SharingMode::eExclusive )
				.setQueueFamilyIndexCount( enableSwapChainSharing ? uint32_t( queues.size() ) : 0 )
				.setPQueueFamilyIndices( enableSwapChainSharing ? queues.data() : nullptr )
				.setPreTransform( vk::SurfaceTransformFlagBitsKHR::eIdentity )
				.setCompositeAlpha( vk::CompositeAlphaFlagBitsKHR::eOpaque )
				.setPresentMode( presentMode )
				.setClipped( true )
				.setOldSwapchain( nullptr );

	const vk::Result res = m_VulkanDevice.createSwapchainKHR( &desc, nullptr, &m_SwapChain );
	if( res != vk::Result::eSuccess )
	{
		common->FatalError( "Failed to create a Vulkan swap chain, error code = %s", nvrhi::vulkan::resultToString( ( VkResult )res ) );
		return false;
	}

	// retrieve swap chain images
	auto images = m_VulkanDevice.getSwapchainImagesKHR( m_SwapChain );
	for( auto image : images )
	{
		SwapChainImage sci;
		sci.image = image;

		nvrhi::TextureDesc textureDesc;
		textureDesc.width = m_DeviceParams.backBufferWidth;
		textureDesc.height = m_DeviceParams.backBufferHeight;
		textureDesc.format = m_DeviceParams.swapChainFormat;
		textureDesc.debugName = "Swap chain image";
		textureDesc.initialState = nvrhi::ResourceStates::Present;
		textureDesc.keepInitialState = true;
		textureDesc.isRenderTarget = true;

		sci.rhiHandle = m_NvrhiDevice->createHandleForNativeTexture( nvrhi::ObjectTypes::VK_Image, nvrhi::Object( sci.image ), textureDesc );
		m_SwapChainImages.push_back( sci );
	}

	// P1-VK-SWAPCHAIN: Build acquire semaphore ring and per-swapchain-image render-finished semaphore pool.
	const size_t acquireCount = std::max<size_t>( NUM_FRAME_DATA + 1, m_SwapChainImages.size() + 1 );
	m_AcquireSemaphores.reserve( acquireCount );
	for( size_t i = 0; i < acquireCount; i++ )
	{
		m_AcquireSemaphores.push_back( m_VulkanDevice.createSemaphore( vk::SemaphoreCreateInfo() ) );
	}
	m_AcquireSemaphoreIndex = 0;

	m_RenderFinishedSemaphores.reserve( m_SwapChainImages.size() );
	for( size_t i = 0; i < m_SwapChainImages.size(); i++ )
	{
		m_RenderFinishedSemaphores.push_back( m_VulkanDevice.createSemaphore( vk::SemaphoreCreateInfo() ) );
	}

	m_SwapChainIndex = 0;
	m_SwapChainSuboptimalOrOutOfDate = false;
	m_AcquiredThisFrame = false;

	return true;
}

bool DeviceManager_VK::CreateDeviceAndSwapChain()
{
	// RB: control these through the cmdline
	m_DeviceParams.enableNvrhiValidationLayer = r_useValidationLayers.GetInteger() > 0;
	m_DeviceParams.enableDebugRuntime = r_useValidationLayers.GetInteger() > 1;

	// SRS - DynamicLoader is in a separate namespace in newer versions of Vulkan-Hpp
#if VK_HEADER_VERSION >= 301
	using VulkanDynamicLoader = vk::detail::DynamicLoader;
#else
	using VulkanDynamicLoader = vk::DynamicLoader;
#endif

	if( m_DeviceParams.enableDebugRuntime )
	{
#if defined(__APPLE__) && defined( USE_MoltenVK )
	}

	// SRS - when USE_MoltenVK defined, load libMoltenVK vs. the default libvulkan
	static const VulkanDynamicLoader dl( "libMoltenVK.dylib" );
#else
		enabledExtensions.layers.insert( "VK_LAYER_KHRONOS_validation" );

		// SRS - Suppress specific [ WARNING-Shader-OutputNotConsumed ] validation warnings which are by design:
		// 0xc81ad50e: vkCreateGraphicsPipelines(): pCreateInfos[0].pVertexInputState Vertex attribute at location X not consumed by vertex shader.
		// 0x9805298c: vkCreateGraphicsPipelines(): pCreateInfos[0] fragment shader writes to output location X with no matching attachment.
		// SRS - Suppress similar [ UNASSIGNED-CoreValidation-Shader-OutputNotConsumed ] warnings for older Vulkan SDKs:
		// 0x609a13b: vertex shader writes to output location X.0 which is not consumed by fragment shader...
		// 0x609a13b: Vertex attribute at location X not consumed by vertex shader.
		// 0x609a13b: fragment shader writes to output location X with no matching attachment.

		// SRS - Suppress false-positive descriptor count and no update warnings for MipMapGen pass which is by design:
		// 0x3af3126a: vkCreateComputePipelines(): stage uses descriptor [... "u_output"] with descriptorCount of 1, but requires at least 4 in the SPIR-V.
		// 0x30b6e267: vkCmdDispatch(): descriptor [... "u_output"] used in dispatch has never been updated via vkUpdateDescriptorSets() or a similar call.

#ifdef _WIN32
		SetEnvironmentVariable( "VK_LAYER_MESSAGE_ID_FILTER", "0xc81ad50e;0x9805298c;0x609a13b;0x3af3126a;0x30b6e267" );
#else
		setenv( "VK_LAYER_MESSAGE_ID_FILTER", "0xc81ad50e:0x9805298c:0x609a13b:0x3af3126a:0x30b6e267", 1 );
#endif
	}

	// SRS - make static so ~DynamicLoader() does not prematurely unload vulkan dynamic lib
	static const VulkanDynamicLoader dl;
#endif
	vkGetInstanceProcAddr = dl.getProcAddress<PFN_vkGetInstanceProcAddr>( "vkGetInstanceProcAddr" );
	VULKAN_HPP_DEFAULT_DISPATCHER.init( vkGetInstanceProcAddr );

#define CHECK(a) if (!(a)) { return false; }

	CHECK( createInstance() );

	if( m_DeviceParams.enableDebugRuntime )
	{
		installDebugCallback();
	}

	if( m_DeviceParams.swapChainFormat == nvrhi::Format::SRGBA8_UNORM )
	{
		m_DeviceParams.swapChainFormat = nvrhi::Format::SBGRA8_UNORM;
	}
	else if( m_DeviceParams.swapChainFormat == nvrhi::Format::RGBA8_UNORM )
	{
		m_DeviceParams.swapChainFormat = nvrhi::Format::BGRA8_UNORM;
	}

	if( m_DeviceParams.headless )
	{
		enabledExtensions.device.erase( VK_KHR_SWAPCHAIN_EXTENSION_NAME );
	}

	// add device extensions requested by the user
	for( const std::string& name : m_DeviceParams.requiredVulkanDeviceExtensions )
	{
		enabledExtensions.device.insert( name );
	}
	for( const std::string& name : m_DeviceParams.optionalVulkanDeviceExtensions )
	{
		optionalExtensions.device.insert( name );
	}

	if( !m_DeviceParams.headless )
	{
		CHECK( createWindowSurface() );
	}
	CHECK( pickPhysicalDevice() );
	CHECK( findQueueFamilies( m_VulkanPhysicalDevice, m_DeviceParams.headless ? nullptr : m_WindowSurface ) );

#if defined(__APPLE__) && defined( USE_MoltenVK )
	// SRS - Get function pointer for retrieving MoltenVK advanced performance statistics in DeviceManager_VK::BeginFrame()
	vkGetPerformanceStatisticsMVK = ( PFN_vkGetPerformanceStatisticsMVK )vkGetInstanceProcAddr( m_VulkanInstance, "vkGetPerformanceStatisticsMVK" );

	#if MVK_VERSION >= MVK_MAKE_VERSION( 1, 2, 9 ) && USE_OPTICK
		// SRS - Initialize Optick event storage and descriptions for MoltenVK events
		mvkAcquireEventStorage = Optick::RegisterStorage( "Mvk_ImageAcquire", uint64_t( -1 ), Optick::ThreadMask::Main );
		mvkSubmitEventStorage = Optick::RegisterStorage( "Mvk_CmdBufSubmit", uint64_t( -1 ), Optick::ThreadMask::Main );
		mvkEncodeEventStorage = Optick::RegisterStorage( "Mvk_EncodeThread", uint64_t( -1 ), Optick::ThreadMask::GPU );
		mvkAcquireEventDesc = Optick::EventDescription::CreateShared( "Acquire_Wait" );
		mvkSubmitEventDesc = Optick::EventDescription::CreateShared( "Submit_Wait" );
		mvkEncodeEventDesc = Optick::EventDescription::CreateShared( "Metal_Encode" );
		Optick::SetStateChangedCallback( ( Optick::StateCallback )optickStateChangedCallback );
	#endif
#endif

	CHECK( createDevice() );

	auto vecInstanceExt = stringSetToVector( enabledExtensions.instance );
	auto vecLayers = stringSetToVector( enabledExtensions.layers );
	auto vecDeviceExt = stringSetToVector( enabledExtensions.device );

	nvrhi::vulkan::DeviceDesc deviceDesc {};
	deviceDesc.errorCB = &DefaultMessageCallback::GetInstance();
	deviceDesc.instance = m_VulkanInstance;
	deviceDesc.physicalDevice = m_VulkanPhysicalDevice;
	deviceDesc.device = m_VulkanDevice;
	deviceDesc.graphicsQueue = m_GraphicsQueue;
	deviceDesc.graphicsQueueIndex = m_GraphicsQueueFamily;
	if( m_DeviceParams.enableComputeQueue )
	{
		deviceDesc.computeQueue = m_ComputeQueue;
		deviceDesc.computeQueueIndex = m_ComputeQueueFamily;
	}
	if( m_DeviceParams.enableCopyQueue )
	{
		deviceDesc.transferQueue = m_TransferQueue;
		deviceDesc.transferQueueIndex = m_TransferQueueFamily;
	}
	deviceDesc.instanceExtensions = vecInstanceExt.data();
	deviceDesc.numInstanceExtensions = vecInstanceExt.size();
	deviceDesc.deviceExtensions = vecDeviceExt.data();
	deviceDesc.numDeviceExtensions = vecDeviceExt.size();
	deviceDesc.bufferDeviceAddressSupported = m_RayBufferDeviceAddress;	// TRACK J ( WP-J33 ) + WP-RTSSR: true when the ray-query set is active ( r_rayTracing / r_bakeRayTracing ); the KHR name still informs NVRHI

	// WP-RR7 (T1.3): Load persistent native VkPipelineCache and inject via scoped dispatcher trampoline around createDevice()
	std::vector<uint8_t> initialPipelineCacheData;
	{
		const auto cacheProps = m_VulkanPhysicalDevice.getProperties();
		m_PipelineCacheVendorID = cacheProps.vendorID;
		m_PipelineCacheDeviceID = cacheProps.deviceID;
		m_PipelineCacheDriverVersion = cacheProps.driverVersion;
		m_PipelineCacheApiVersion = cacheProps.apiVersion;
		memcpy( m_PipelineCacheUUID, cacheProps.pipelineCacheUUID.data(), VK_UUID_SIZE );

		char uuidHex[VK_UUID_SIZE * 2 + 1];
		for( int u = 0; u < VK_UUID_SIZE; u++ )
		{
			idStr::snPrintf( uuidHex + u * 2, 3, "%02x", m_PipelineCacheUUID[u] );
		}
		uuidHex[VK_UUID_SIZE * 2] = '\0';

		const idStr relCacheName = va( "generated/vk_driver_cache_%04x_%04x_%s.bin", m_PipelineCacheVendorID, m_PipelineCacheDeviceID, uuidHex );
		if( fileSystem != nullptr && fileSystem->IsInitialized() )
		{
			m_PipelineCachePath = fileSystem->RelativePathToOSPath( relCacheName.c_str(), "fs_savepath" );
			fileSystem->CreateOSPath( m_PipelineCachePath.c_str() );
			PruneStaleVkDriverCaches( m_PipelineCachePath, m_PipelineCacheVendorID, m_PipelineCacheDeviceID );

			FILE* fp = OpenVkCacheFile( m_PipelineCachePath.c_str(), "rb" );
			if( fp != nullptr )
			{
				vkDriverCacheHeader_t hdr = {};
				if( fread( &hdr, sizeof( hdr ), 1, fp ) == 1
						&& hdr.magic == VK_DRIVER_CACHE_MAGIC
						&& hdr.version == VK_DRIVER_CACHE_VERSION
						&& hdr.vendorID == m_PipelineCacheVendorID
						&& hdr.deviceID == m_PipelineCacheDeviceID
						&& hdr.driverVersion == m_PipelineCacheDriverVersion
						&& hdr.apiVersion == m_PipelineCacheApiVersion
						&& hdr.buildTag == ComputeVkCacheBuildTag()
						&& memcmp( hdr.pipelineCacheUUID, m_PipelineCacheUUID, VK_UUID_SIZE ) == 0
						&& hdr.dataSize > 0u
						&& hdr.dataSize <= ( 256u * 1024u * 1024u ) )
				{
					std::vector<uint8_t> blob( hdr.dataSize );
					if( fread( blob.data(), 1, hdr.dataSize, fp ) == hdr.dataSize
							&& fgetc( fp ) == EOF
							&& ComputeVkCacheCrc32( blob.data(), blob.size() ) == hdr.dataCrc )
					{
						initialPipelineCacheData = std::move( blob );
						m_LastSavedPipelineCacheSize = initialPipelineCacheData.size();
						m_LastSavedPipelineCacheCrc = hdr.dataCrc;
					}
				}
				fclose( fp );
			}
		}
	}

	{
		ScopedVkPipelineCacheHook cacheHook( ( VkDevice )m_VulkanDevice,
											 initialPipelineCacheData.empty() ? nullptr : initialPipelineCacheData.data(),
											 initialPipelineCacheData.size() );
		m_NvrhiDevice = nvrhi::vulkan::createDevice( deviceDesc );
		if( m_NvrhiDevice != nullptr )
		{
			m_NvrhiPipelineCache = ScopedVkPipelineCacheHook::s_capturedCache;
			if( ScopedVkPipelineCacheHook::s_usedInitialData )
			{
				common->Printf( "Vulkan pipeline cache: loaded %zu bytes from %s\n", initialPipelineCacheData.size(), m_PipelineCachePath.c_str() );
			}
			else if( m_NvrhiPipelineCache != VK_NULL_HANDLE )
			{
				common->Printf( "Vulkan pipeline cache: created fresh cache (%s)\n", m_PipelineCachePath.c_str() );
			}
		}
		else
		{
			m_NvrhiPipelineCache = VK_NULL_HANDLE;
		}
	}

	// ---- TRACK J ( WP-J33 ) + WP-RTSSR ----
	if( m_DeviceParams.enableRayTracingExtensions && m_NvrhiDevice )
	{
		common->Printf( "r_rayTracing: ray query %s, acceleration structures %s, ray pipeline %s, buffer device address %s\n",
						m_NvrhiDevice->queryFeatureSupport( nvrhi::Feature::RayQuery ) ? "yes" : "NO",
						m_NvrhiDevice->queryFeatureSupport( nvrhi::Feature::RayTracingAccelStruct ) ? "yes" : "NO",
						IsVulkanDeviceExtensionEnabled( VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME ) ? "yes" : "NO",
						m_RayBufferDeviceAddress ? "yes" : "NO" );
	}
	// ---- END TRACK J ----

	if( m_DeviceParams.enableNvrhiValidationLayer )
	{
		m_ValidationLayer = nvrhi::validation::createValidationLayer( m_NvrhiDevice );
	}

	//puncho - R1 close: one property query serves the push-constant limit and the volatile-buffer alignment
	const auto deviceProperties = m_VulkanPhysicalDevice.getProperties();

	// ---- TRACK J ( WP-J32 ): the largest 2D texture side, which caps supersampling's render size ----
	glConfig.maxTextureSize2D = ( int )deviceProperties.limits.maxImageDimension2D;
	// ---- END TRACK J ----

	// SRS - Determine maxPushConstantSize for Vulkan device
	if( r_vkUsePushConstants.GetBool() )
	{
		m_DeviceParams.maxPushConstantSize = Min( deviceProperties.limits.maxPushConstantsSize, nvrhi::c_MaxPushConstantSize );
	}

	// ---- TRACK F ( F3, D51 ): wave intrinsics in a pixel shader ----
	// The forward pass's Z-bin loop uses WaveActiveMin, WaveActiveMax, WaveActiveBitOr and WaveReadLaneFirst, which
	// compile to subgroup operations of the arithmetic and the ballot set. Subgroups are core since Vulkan 1.1 and
	// need no feature bit, but which sets a device has, and in which stages, is a property of the device
	{
		vk::PhysicalDeviceSubgroupProperties subgroupProperties;
		vk::PhysicalDeviceProperties2 deviceProperties2;
		deviceProperties2.pNext = &subgroupProperties;
		m_VulkanPhysicalDevice.getProperties2( &deviceProperties2 );

		const vk::SubgroupFeatureFlags neededOperations = vk::SubgroupFeatureFlagBits::eBasic | vk::SubgroupFeatureFlagBits::eArithmetic | vk::SubgroupFeatureFlagBits::eBallot;
		const vk::SubgroupFeatureFlags fragmentOperations = neededOperations | vk::SubgroupFeatureFlagBits::eQuad;
		const bool hasNeededOps = ( subgroupProperties.supportedOperations & neededOperations ) == neededOperations;
		const bool hasFragmentOps = ( subgroupProperties.supportedOperations & fragmentOperations ) == fragmentOperations;
		m_DeviceParams.waveOps = hasFragmentOps
								 && ( subgroupProperties.supportedStages & vk::ShaderStageFlagBits::eFragment ) == vk::ShaderStageFlagBits::eFragment;
		// WP-R3: the froxel inject's wave cull runs these intrinsics in a compute shader, so the same sets must be
		// supported in the compute stage; a device may offer them in one stage and not the other
		m_DeviceParams.computeWaveOps = hasNeededOps
										&& ( subgroupProperties.supportedStages & vk::ShaderStageFlagBits::eCompute ) == vk::ShaderStageFlagBits::eCompute;
	}
	// ---- END TRACK F ----

	//puncho start - R1.2 + WP-RR7 (T1.7): match nvrhi's volatile-buffer alignment even when push constants are disabled
	const auto& limits = deviceProperties.limits;
	m_DeviceParams.volatileConstantBufferAlignment = Max( ( uint32_t )limits.minUniformBufferOffsetAlignment, ( uint32_t )limits.nonCoherentAtomSize );
	if( r_vkEmulateVendor.GetInteger() == 1 )
	{
		m_DeviceParams.volatileConstantBufferAlignment = Max( m_DeviceParams.volatileConstantBufferAlignment, 256u );
		common->Printf( "r_vkEmulateVendor 1: emulating AMD Vulkan constraints (VENDOR_AMD, D24S8=off, volatileCBAlign=%u B)\n",
						m_DeviceParams.volatileConstantBufferAlignment );
	}
	//puncho end
	m_DeviceParams.maxNonUabSampledImages = Min( ( uint32_t )limits.maxPerStageDescriptorSampledImages, ( uint32_t )limits.maxDescriptorSetSampledImages );
	{
		const vk::PhysicalDeviceMemoryProperties memProps = m_VulkanPhysicalDevice.getMemoryProperties();
		uint64_t bestDevHeap = 0;
		for( uint32_t i = 0; i < memProps.memoryHeapCount; i++ )
		{
			if( ( memProps.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal ) == vk::MemoryHeapFlagBits::eDeviceLocal )
			{
				if( memProps.memoryHeaps[i].size > bestDevHeap )
				{
					bestDevHeap = memProps.memoryHeaps[i].size;
				}
			}
		}
		m_DeviceParams.deviceLocalMemoryMB = bestDevHeap >> 20;
	}

	if( !m_DeviceParams.headless )
	{
		CHECK( createSwapChain() );
	}
	else
	{
		m_SwapChainIndex = 0;
		m_AcquiredThisFrame = false;
	}

	m_FrameWaitQuery = m_NvrhiDevice->createEventQuery();
	m_NvrhiDevice->setEventQuery( m_FrameWaitQuery, nvrhi::CommandQueue::Graphics );

#undef CHECK

#if USE_OPTICK
	const Optick::VulkanFunctions optickVulkanFunctions = { ( PFN_vkGetInstanceProcAddr_ )vkGetInstanceProcAddr };
#endif

	OPTICK_GPU_INIT_VULKAN( ( VkInstance )m_VulkanInstance, ( VkDevice* )&m_VulkanDevice, ( VkPhysicalDevice* )&m_VulkanPhysicalDevice, ( VkQueue* )&m_GraphicsQueue, ( uint32_t* )&m_GraphicsQueueFamily, 1, &optickVulkanFunctions );

	return true;
}

void DeviceManager_VK::DestroyDeviceAndSwapChain()
{
	OPTICK_SHUTDOWN();

	if( m_VulkanDevice )
	{
		m_VulkanDevice.waitIdle();
	}

	m_FrameWaitQuery = nullptr;

	destroySwapChain();

	// WP-RR7 (T1.3): persist native VkPipelineCache before destroying m_NvrhiDevice (which destroys m_Context.pipelineCache)
	SaveDriverPipelineCache();

	m_NvrhiDevice = nullptr;
	m_NvrhiPipelineCache = VK_NULL_HANDLE;
	m_ValidationLayer = nullptr;
	m_RendererString.clear();

	if( m_DebugReportCallback )
	{
		m_VulkanInstance.destroyDebugReportCallbackEXT( m_DebugReportCallback );
	}

#if defined( USE_AMD_ALLOCATOR )
	if( m_VmaAllocator )
	{
		// SRS - make sure image allocation garbage is emptied for all frames
		for( int i = 0; i < NUM_FRAME_DATA; i++ )
		{
			idImage::EmptyGarbage();
		}
		vmaDestroyAllocator( m_VmaAllocator );
		m_VmaAllocator = nullptr;
	}
#endif

	if( m_VulkanDevice )
	{
		m_VulkanDevice.destroy();
		m_VulkanDevice = nullptr;
	}

	if( m_WindowSurface )
	{
		assert( m_VulkanInstance );
		m_VulkanInstance.destroySurfaceKHR( m_WindowSurface );
		m_WindowSurface = nullptr;
	}

	if( m_VulkanInstance )
	{
		m_VulkanInstance.destroy();
		m_VulkanInstance = nullptr;
	}
}

void DeviceManager_VK::BeginFrame()
{
	OPTICK_CATEGORY( "Vulkan_BeginFrame", Optick::Category::Wait );

	// SRS - get Vulkan GPU memory usage for display in statistics overlay HUD
	vk::PhysicalDeviceMemoryProperties2 memoryProperties2;
	vk::PhysicalDeviceMemoryBudgetPropertiesEXT memoryBudget;
	memoryProperties2.pNext = &memoryBudget;
	m_VulkanPhysicalDevice.getMemoryProperties2( &memoryProperties2 );

	VkDeviceSize gpuMemoryAllocated = 0;
	for( uint32_t i = 0; i < memoryProperties2.memoryProperties.memoryHeapCount; i++ )
	{
		gpuMemoryAllocated += memoryBudget.heapUsage[i];
	}
	commonLocal.SetRendererGpuMemoryMB( gpuMemoryAllocated / 1024 / 1024 );

	m_AcquiredThisFrame = false;

	if( m_DeviceParams.headless )
	{
		m_SwapChainIndex = 0;
		return;
	}

	if( !m_SwapChain || m_SwapChainImages.empty() || m_AcquireSemaphores.empty() )
	{
		m_SwapChainSuboptimalOrOutOfDate = true;
		return;
	}

	vk::Semaphore acquireSem = m_AcquireSemaphores[m_AcquireSemaphoreIndex];
	m_AcquireSemaphoreIndex = ( m_AcquireSemaphoreIndex + 1 ) % m_AcquireSemaphores.size();

	const uint64 acqStartUs = Sys_Microseconds();
	vk::Result res = m_VulkanDevice.acquireNextImageKHR( m_SwapChain,
					 std::numeric_limits<uint64_t>::max(), // timeout
					 acquireSem,
					 vk::Fence(),
					 &m_SwapChainIndex );
	const uint64 acqEndUs = Sys_Microseconds();
	if( acqEndUs > acqStartUs )
	{
		R_NoteSwapAcquireUs( acqEndUs - acqStartUs );
	}

	if( res == vk::Result::eErrorOutOfDateKHR )
	{
		m_SwapChainSuboptimalOrOutOfDate = true;
		vk::SurfaceCapabilitiesKHR surfaceCaps = {};
		if( m_VulkanPhysicalDevice.getSurfaceCapabilitiesKHR( m_WindowSurface, &surfaceCaps ) == vk::Result::eSuccess
				&& surfaceCaps.maxImageExtent.width > 0 && surfaceCaps.maxImageExtent.height > 0 )
		{
			if( surfaceCaps.currentExtent.width != std::numeric_limits<uint32_t>::max()
					&& surfaceCaps.currentExtent.width > 0 && surfaceCaps.currentExtent.height > 0 )
			{
				m_DeviceParams.backBufferWidth = surfaceCaps.currentExtent.width;
				m_DeviceParams.backBufferHeight = surfaceCaps.currentExtent.height;
			}
			BackBufferResizing();
			ResizeSwapChain();
			GetWindowDimensions( glConfig.nativeScreenWidth, glConfig.nativeScreenHeight );
			BackBufferResized();

			if( m_SwapChain && !m_SwapChainImages.empty() && !m_AcquireSemaphores.empty() )
			{
				acquireSem = m_AcquireSemaphores[m_AcquireSemaphoreIndex];
				m_AcquireSemaphoreIndex = ( m_AcquireSemaphoreIndex + 1 ) % m_AcquireSemaphores.size();
				const uint64 retryAcqStartUs = Sys_Microseconds();
				res = m_VulkanDevice.acquireNextImageKHR( m_SwapChain,
					  std::numeric_limits<uint64_t>::max(), // timeout
					  acquireSem,
					  vk::Fence(),
					  &m_SwapChainIndex );
				const uint64 retryAcqEndUs = Sys_Microseconds();
				if( retryAcqEndUs > retryAcqStartUs )
				{
					R_NoteSwapAcquireUs( retryAcqEndUs - retryAcqStartUs );
				}
			}
		}
	}

	if( res == vk::Result::eSuccess || res == vk::Result::eSuboptimalKHR )
	{
		m_AcquiredThisFrame = true;
		if( res == vk::Result::eSuboptimalKHR )
		{
			m_SwapChainSuboptimalOrOutOfDate = true;
		}
		m_NvrhiDevice->queueWaitForSemaphore( nvrhi::CommandQueue::Graphics, acquireSem, 0 );
	}
	else
	{
		m_SwapChainSuboptimalOrOutOfDate = true;
		if( !m_SwapChainImages.empty() && m_SwapChainIndex >= m_SwapChainImages.size() )
		{
			m_SwapChainIndex = 0;
		}
	}
}

void DeviceManager_VK::EndFrame()
{
	OPTICK_CATEGORY( "Vulkan_EndFrame", Optick::Category::Wait );

	if( m_AcquiredThisFrame && m_SwapChainIndex < m_RenderFinishedSemaphores.size() )
	{
		m_NvrhiDevice->queueSignalSemaphore( nvrhi::CommandQueue::Graphics, m_RenderFinishedSemaphores[m_SwapChainIndex], 0 );
	}

	// SRS - Don't need barrier commandlist if EndFrame() is called before executeCommandList() in idRenderBackend::GL_EndFrame()
	//m_BarrierCommandList->open(); // umm...
	//m_BarrierCommandList->close();
	//m_NvrhiDevice->executeCommandList( m_BarrierCommandList );

#if defined(__APPLE__) && defined( USE_MoltenVK )
#if MVK_VERSION >= MVK_MAKE_VERSION( 1, 2, 9 ) && USE_OPTICK
	// SRS - Capture MoltenVK command buffer submit time just before executeCommandList() in idRenderBackend::GL_EndFrame()
	mvkPreviousSubmitTime = mvkLatestSubmitTime;
	mvkLatestSubmitTime = Optick::GetHighPrecisionTime();
#endif
#endif
}

void DeviceManager_VK::Present()
{
	OPTICK_GPU_FLIP( m_SwapChain );
	OPTICK_CATEGORY( "Vulkan_Present", Optick::Category::Wait );
	OPTICK_TAG( "Frame", idLib::frameNumber - 1 );

	if( m_AcquiredThisFrame && m_SwapChain && m_SwapChainIndex < m_RenderFinishedSemaphores.size() )
	{
		void* pNext = nullptr;
#if USE_OPTICK
		// SRS - if display timing enabled, define the presentID for labeling the Optick GPU VSync / Present queue
		vk::PresentTimeGOOGLE presentTime = vk::PresentTimeGOOGLE()
											.setPresentID( idLib::frameNumber - 1 );
		vk::PresentTimesInfoGOOGLE presentTimesInfo = vk::PresentTimesInfoGOOGLE()
				.setSwapchainCount( 1 )
				.setPTimes( &presentTime );
		if( displayTimingEnabled )
		{
			pNext = &presentTimesInfo;
		}
#endif

		vk::Semaphore renderFinishedSem = m_RenderFinishedSemaphores[m_SwapChainIndex];
		vk::PresentInfoKHR info = vk::PresentInfoKHR()
								  .setWaitSemaphoreCount( 1 )
								  .setPWaitSemaphores( &renderFinishedSem )
								  .setSwapchainCount( 1 )
								  .setPSwapchains( &m_SwapChain )
								  .setPImageIndices( &m_SwapChainIndex )
								  .setPNext( pNext );

		const vk::Result res = m_PresentQueue.presentKHR( &info );
		if( res == vk::Result::eErrorOutOfDateKHR || res == vk::Result::eSuboptimalKHR )
		{
			m_SwapChainSuboptimalOrOutOfDate = true;
		}
		assert( res == vk::Result::eSuccess || res == vk::Result::eErrorOutOfDateKHR || res == vk::Result::eSuboptimalKHR );
	}
	m_AcquiredThisFrame = false;

	// SRS - The following event queries provide explicit CPU/GPU synchronization (supports validation layer if enabled)
	if constexpr( NUM_FRAME_DATA > 2 )
	{
		OPTICK_CATEGORY( "Vulkan_Sync3", Optick::Category::Wait );

		// SRS - For triple buffering, sync on previous frame's command queue completion
		m_NvrhiDevice->waitEventQuery( m_FrameWaitQuery );
	}

	m_NvrhiDevice->resetEventQuery( m_FrameWaitQuery );
	m_NvrhiDevice->setEventQuery( m_FrameWaitQuery, nvrhi::CommandQueue::Graphics );

	if( NUM_FRAME_DATA < 3 || m_DeviceParams.headless )
	{
		OPTICK_CATEGORY( "Vulkan_Sync2", Optick::Category::Wait );

		// SRS - For double buffering or synchronous headless bridge rendering, sync on current frame's command queue completion
		m_NvrhiDevice->waitEventQuery( m_FrameWaitQuery );
	}

#if defined(__APPLE__) && defined( USE_MoltenVK )
	if( vkGetPerformanceStatisticsMVK )
	{
		// SRS - get MoltenVK's Metal encoding time for display in statistics overlay HUD
		MVKPerformanceStatistics mvkPerfStats;
		size_t mvkPerfStatsSize = sizeof( mvkPerfStats );
		if( vkGetPerformanceStatisticsMVK( m_VulkanDevice, &mvkPerfStats, &mvkPerfStatsSize ) == VK_SUCCESS )
		{
			uint64 mvkEncodeTime = Max( 0.0, mvkPerfStats.queue.commandBufferEncoding.latest - mvkPerfStats.queue.retrieveCAMetalDrawable.latest ) * 1000000.0;

#if MVK_VERSION >= MVK_MAKE_VERSION( 1, 2, 9 ) && USE_OPTICK
			if( optickCapturing )
			{
				// SRS - create custom Optick event that displays MoltenVK's command buffer submit waiting time
				OPTICK_STORAGE_EVENT( mvkSubmitEventStorage, mvkSubmitEventDesc, mvkPreviousSubmitTime, mvkPreviousSubmitTime + mvkPreviousSubmitWaitTime );
				OPTICK_STORAGE_TAG( mvkSubmitEventStorage, mvkPreviousSubmitTime + mvkPreviousSubmitWaitTime / 2, "Frame", idLib::frameNumber - 2 );

				// SRS - select latest acquire time if hashes match and we didn't retrieve a new image, or vsync is on, or other high-load conditions
				double mvkLatestAcquireHash = mvkPerfStats.queue.retrieveCAMetalDrawable.latest + mvkPerfStats.queue.retrieveCAMetalDrawable.previous;
				bool useLatestAcquire = ( mvkLatestAcquireHash != mvkPreviousAcquireHash ) && ( mvkPerfStats.queue.waitSubmitCommandBuffers.latest > mvkPerfStats.queue.waitSubmitCommandBuffers.previous || mvkPerfStats.queue.commandBufferEncoding.latest > mvkPerfStats.queue.commandBufferEncoding.previous ) && ( mvkPerfStats.queue.retrieveCAMetalDrawable.latest > mvkPerfStats.queue.retrieveCAMetalDrawable.previous );
				int64_t mvkAcquireWaitTime = mvkLatestAcquireHash == mvkPreviousAcquireHash || r_swapInterval.GetInteger() > 0 || useLatestAcquire ? mvkPerfStats.queue.retrieveCAMetalDrawable.latest * 1000000.0 : mvkPerfStats.queue.retrieveCAMetalDrawable.previous * 1000000.0;

				// SRS - select latest presented frame if we are running synchronous, otherwise select previous presented frame as reference
				int64_t mvkAcquireStartTime = mvkPreviousSubmitTime + mvkPreviousSubmitWaitTime;
				int32_t frameNumberTag = idLib::frameNumber - 2;
				if( r_mvkSynchronousQueueSubmits.GetBool() )
				{
					mvkAcquireStartTime = mvkLatestSubmitTime + int64_t( mvkPerfStats.queue.waitSubmitCommandBuffers.latest * 1000000.0 );
					mvkAcquireWaitTime = mvkPerfStats.queue.retrieveCAMetalDrawable.latest * 1000000.0;
					frameNumberTag = idLib::frameNumber - 1;
				}

				// SRS - create custom Optick event that displays MoltenVK's image acquire waiting time
				OPTICK_STORAGE_EVENT( mvkAcquireEventStorage, mvkAcquireEventDesc, mvkAcquireStartTime, mvkAcquireStartTime + mvkAcquireWaitTime );
				OPTICK_STORAGE_TAG( mvkAcquireEventStorage, mvkAcquireStartTime + mvkAcquireWaitTime / 2, "Frame", frameNumberTag );

				// SRS - when Optick is active, use max of MoltenVK's latest/previous encoding time to select game command buffer vs. Optick's command buffer
				int64_t mvkEncodeStartTime = mvkAcquireStartTime + mvkAcquireWaitTime;
				mvkEncodeTime = Max( mvkPerfStats.queue.commandBufferEncoding.latest, mvkPerfStats.queue.commandBufferEncoding.previous ) * 1000000.0;
				mvkEncodeTime = ( mvkEncodeTime > mvkAcquireWaitTime ) && ( ( mvkPerfStats.queue.commandBufferEncoding.previous > mvkPerfStats.queue.commandBufferEncoding.latest && Max( mvkPreviousSubmitWaitTime, int64_t( mvkPerfStats.queue.waitSubmitCommandBuffers.previous * 1000000.0 ) ) > int64_t( mvkPerfStats.queue.waitSubmitCommandBuffers.latest * 1000000.0 ) ) || useLatestAcquire ) ? mvkEncodeTime - mvkAcquireWaitTime : mvkEncodeTime;

				// SRS - create custom Optick event that displays MoltenVK's Vulkan-to-Metal encoding time
				OPTICK_STORAGE_EVENT( mvkEncodeEventStorage, mvkEncodeEventDesc, mvkEncodeStartTime, mvkEncodeStartTime + mvkEncodeTime );
				OPTICK_STORAGE_TAG( mvkEncodeEventStorage, mvkEncodeStartTime + mvkEncodeTime / 2, "Frame", frameNumberTag );

				mvkPreviousSubmitWaitTime = Min( mvkPerfStats.queue.waitSubmitCommandBuffers.latest, mvkPerfStats.queue.waitSubmitCommandBuffers.previous ) * 1000000.0;
				mvkPreviousAcquireHash = mvkLatestAcquireHash;
			}
#endif
			commonLocal.SetRendererMvkEncodeMicroseconds( mvkEncodeTime / 1000 );
		}
	}
#endif
}

void DeviceManager_VK::SaveDriverPipelineCache()
{
	if( !m_VulkanDevice || m_NvrhiPipelineCache == VK_NULL_HANDLE || m_PipelineCachePath.IsEmpty() )
	{
		return;
	}

	size_t dataSize = 0;
	vk::Result res = m_VulkanDevice.getPipelineCacheData( vk::PipelineCache( m_NvrhiPipelineCache ), &dataSize, nullptr );
	if( res != vk::Result::eSuccess || dataSize == 0 || dataSize > ( 256u * 1024u * 1024u ) )
	{
		return;
	}

	std::vector<uint8_t> data( dataSize );
	res = m_VulkanDevice.getPipelineCacheData( vk::PipelineCache( m_NvrhiPipelineCache ), &dataSize, data.data() );
	if( res == vk::Result::eIncomplete )
	{
		// Cache grew between size query and readback; retry once with updated size.
		size_t retrySize = 0;
		res = m_VulkanDevice.getPipelineCacheData( vk::PipelineCache( m_NvrhiPipelineCache ), &retrySize, nullptr );
		if( res != vk::Result::eSuccess || retrySize == 0 || retrySize > ( 256u * 1024u * 1024u ) )
		{
			return;
		}
		data.resize( retrySize );
		dataSize = retrySize;
		res = m_VulkanDevice.getPipelineCacheData( vk::PipelineCache( m_NvrhiPipelineCache ), &dataSize, data.data() );
	}
	if( res != vk::Result::eSuccess || dataSize == 0 )
	{
		return;
	}
	data.resize( dataSize );

	const uint32_t crc = ComputeVkCacheCrc32( data.data(), data.size() );
	if( data.size() == m_LastSavedPipelineCacheSize && crc == m_LastSavedPipelineCacheCrc )
	{
		return;
	}

	vkDriverCacheHeader_t hdr = {};
	hdr.magic = VK_DRIVER_CACHE_MAGIC;
	hdr.version = VK_DRIVER_CACHE_VERSION;
	hdr.vendorID = m_PipelineCacheVendorID;
	hdr.deviceID = m_PipelineCacheDeviceID;
	hdr.driverVersion = m_PipelineCacheDriverVersion;
	hdr.apiVersion = m_PipelineCacheApiVersion;
	hdr.buildTag = ComputeVkCacheBuildTag();
	hdr.dataSize = static_cast<uint32_t>( data.size() );
	hdr.dataCrc = crc;
	memcpy( hdr.pipelineCacheUUID, m_PipelineCacheUUID, VK_UUID_SIZE );

	const idStr tmpPath = m_PipelineCachePath + ".tmp";
	if( fileSystem != nullptr && fileSystem->IsInitialized() )
	{
		fileSystem->CreateOSPath( tmpPath.c_str() );
	}

	FILE* fp = OpenVkCacheFile( tmpPath.c_str(), "wb" );
	if( fp == nullptr )
	{
		return;
	}

	const bool wroteHeader = ( fwrite( &hdr, sizeof( hdr ), 1, fp ) == 1 );
	const bool wroteData = wroteHeader && ( fwrite( data.data(), 1, data.size(), fp ) == data.size() );
	const bool flushed = wroteData && ( fflush( fp ) == 0 );
	const bool closed = ( fclose( fp ) == 0 ) && flushed;
	if( !closed )
	{
		RemoveVkCacheFile( tmpPath.c_str() );
		return;
	}

	bool moved = false;
#if defined( _WIN32 )
	const std::wstring wTmp = NarrowToWidePath( tmpPath.c_str() );
	const std::wstring wDst = NarrowToWidePath( m_PipelineCachePath.c_str() );
	if( !wTmp.empty() && !wDst.empty() )
	{
		moved = ( MoveFileExW( wTmp.c_str(), wDst.c_str(), MOVEFILE_REPLACE_EXISTING ) != 0 );
	}
#else
	moved = ( rename( tmpPath.c_str(), m_PipelineCachePath.c_str() ) == 0 );
#endif
	if( moved )
	{
		m_LastSavedPipelineCacheSize = data.size();
		m_LastSavedPipelineCacheCrc = crc;
		common->Printf( "Vulkan pipeline cache: saved %zu bytes to %s\n", data.size(), m_PipelineCachePath.c_str() );
	}
	else
	{
		RemoveVkCacheFile( tmpPath.c_str() );
	}
}

DeviceManager* DeviceManager::CreateVK()
{
	return new DeviceManager_VK();
}
