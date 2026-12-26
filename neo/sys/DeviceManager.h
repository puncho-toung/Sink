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

#ifndef SYS_DEVICE_MANAGER_H_
#define SYS_DEVICE_MANAGER_H_

#include <atomic>

#if ( defined( USE_DX11 ) && USE_DX11 ) || ( defined( USE_DX12 ) && USE_DX12 )
	#include <DXGI.h>
	#include <dxgi1_6.h>
#endif

#if defined( USE_DX11 ) && USE_DX11
	#include <d3d11.h>
#endif

#if defined( USE_DX12 ) && USE_DX12
	#include <d3d12.h>
#endif

#if defined( USE_VK ) && USE_VK
	#include <nvrhi/vulkan.h>
#endif

struct DeviceCreationParameters
{
	bool startMaximized = false;
	bool startFullscreen = false;
	bool allowModeSwitch = false;
	int windowPosX = -1;            // -1 means use default placement
	int windowPosY = -1;
	uint32_t backBufferWidth = 1280;
	uint32_t backBufferHeight = 720;
	uint32_t backBufferSampleCount = 1;  // optional HDR Framebuffer MSAA
	uint32_t refreshRate = 0;
	uint32_t refreshRateNumerator = 0;		// WP-RR8 (T1.4): exact rational refresh rate numerator
	uint32_t refreshRateDenominator = 1;	// WP-RR8 (T1.4): exact rational refresh rate denominator
	uint32_t swapChainBufferCount = NUM_FRAME_DATA;	// SRS - default matches GPU frames, can be overridden by renderer
	nvrhi::Format swapChainFormat = nvrhi::Format::RGBA8_UNORM; // RB: don't do the sRGB gamma ramp with the swapchain
	uint32_t swapChainSampleCount = 1;
	uint32_t swapChainSampleQuality = 0;
	bool enableDebugRuntime = false;
	bool enableNvrhiValidationLayer = false;
	int vsyncEnabled = 0;
	bool enableRayTracingExtensions = false; // for vulkan
	bool enableComputeQueue = false;
	bool enableCopyQueue = false;
	bool headless = false; // Sink Render Bridge: no HWND / VkSurfaceKHR / VkSwapchainKHR

#if defined( _WIN32 )
	HINSTANCE	hInstance;
	HWND		hWnd;
#endif

#if ( defined( USE_DX11 ) && USE_DX11 ) || ( defined( USE_DX12 ) && USE_DX12 )
	// Adapter to create the device on. Setting this to non-null overrides adapterNameSubstring.
	// If device creation fails on the specified adapter, it will *not* try any other adapters.
	IDXGIAdapter* adapter = nullptr;
#endif

	// For use in the case of multiple adapters; only effective if 'adapter' is null. If this is non-null, device creation will try to match
	// the given string against an adapter name.  If the specified string exists as a sub-string of the
	// adapter name, the device and window will be created on that adapter.  Case sensitive.
	std::wstring adapterNameSubstring = L"";

	// set to true to enable DPI scale factors to be computed per monitor
	// this will keep the on-screen window size in pixels constant
	//
	// if set to false, the DPI scale factors will be constant but the system
	// may scale the contents of the window based on DPI
	//
	// note that the backbuffer size is never updated automatically; if the app
	// wishes to scale up rendering based on DPI, then it must set this to true
	// and respond to DPI scale factor changes by resizing the backbuffer explicitly
	bool enablePerMonitorDPI = false;

#if ( defined( USE_DX11 ) && USE_DX11 ) || ( defined( USE_DX12 ) && USE_DX12 )
	DXGI_USAGE swapChainUsage = DXGI_USAGE_SHADER_INPUT | DXGI_USAGE_RENDER_TARGET_OUTPUT;
	D3D_FEATURE_LEVEL featureLevel = D3D_FEATURE_LEVEL_11_1;
#endif

#if defined( USE_VK ) && USE_VK
	std::vector<std::string> requiredVulkanInstanceExtensions;
	std::vector<std::string> requiredVulkanDeviceExtensions;
	std::vector<std::string> requiredVulkanLayers;
	std::vector<std::string> optionalVulkanInstanceExtensions;
	std::vector<std::string> optionalVulkanDeviceExtensions;
	std::vector<std::string> optionalVulkanLayers;
	std::vector<size_t> ignoredVulkanValidationMessageLocations;
#endif

	// SRS - Used by idImage::AllocImage() to determine if format D24S8 is supported by device (default = true)
	// ( ignored by the reversed-Z build, ID_REVERSED_Z, which always uses D32S8 )
	bool enableImageFormatD24S8 = true;

	// SRS - Used by RenderProgs to determine maximum push constant size (default = off, override during device init)
	uint32_t maxPushConstantSize = 0;

	// F3 ( D51 ): the device runs wave intrinsics in a pixel shader ( default = off, decided during device init ).
	// RenderProgs picks the forward programs' USE_WAVE_OPS row by it
	bool waveOps = false;
	// WP-R3: the device runs wave intrinsics in a compute shader ( the subgroup stages are queried per stage: a
	// device may offer them in the fragment stage but not the compute stage, or vice versa ). The froxel inject's
	// wave cull ( r_volumetricFogWaveCull ) picks its USE_WAVE_OPS row by this
	bool computeWaveOps = false;
	//puncho start - R1.2: used by RenderProgs to size and preflight volatile render-parm buffers
	// Vulkan uses nvrhi's createBuffer alignment: max of minUniformBufferOffsetAlignment and nonCoherentAtomSize.
	// Zero on APIs that keep no versioned storage.
	uint32_t volatileConstantBufferAlignment = 0;
	//puncho end

	// WP-J21: pipelines may give each colour target its own blend state and write mask ( Vulkan's independentBlend
	// feature, enabled during device init where the device has it; always so in D3D12 ). The bloom's glow mask, a
	// second target with its own state, is made only when this is true
	bool independentBlend = true;

	// Wave 4D ( AVBOIT ): fragment/pixel shader stores and R32_UINT storage image / typed UAV atomics
	bool fragmentStoresAndAtomics = false;

	// Per-sample MSAA shading ( SV_SampleIndex )
	bool sampleRateShading = false;

	// Hardware depthBiasClamp support (always true on D3D12; queried/enabled on Vulkan)
	bool depthBiasClamp = false;

	// ---- TRACK J ( WP-J17 ): the MSAA sample counts the device makes for every format of the main view's multisampled
	// targets ( colour RGBA16F, depth D32S8 or D24S8, glow mask RG16F ) as render target and shader resource: bit N for N
	// samples ( 1 always ). Queried during device init ( Vulkan's image format properties, D3D12's quality levels ) ----
	uint32_t msaaSampleMask = 1;
	// ---- END TRACK J ----

	// WP-RTSSR (R1-18): Vulkan non-UPDATE_AFTER_BIND sampled image limit (min of per-stage and per-set limits; 0 = unknown)
	uint32_t maxNonUabSampledImages = 0;

	// Largest device-local GPU memory heap in MiB (diagnostics / fallback for bake batch sizing; 0 = unknown)
	uint64_t deviceLocalMemoryMB = 0;
};

struct DefaultMessageCallback : public nvrhi::IMessageCallback
{
	static DefaultMessageCallback& GetInstance();

	void message( nvrhi::MessageSeverity severity, const char* messageText ) override;

	//puncho start - static index (2R R3.3) + WP-RR7 (T1.3):
	// Thread-local soft-error scope + atomic total counter so parallel PipelineCache::WarmUp() workers
	// safely absorb driver-refused stale PSOs without calling common->FatalError.
	struct ScopedSoftErrors
	{
		ScopedSoftErrors()
		{
			DefaultMessageCallback::GetInstance().BeginSoftErrors();
		}
		~ScopedSoftErrors()
		{
			DefaultMessageCallback::GetInstance().EndSoftErrors();
		}
		ScopedSoftErrors( const ScopedSoftErrors& ) = delete;
		ScopedSoftErrors& operator=( const ScopedSoftErrors& ) = delete;
	};

	void BeginSoftErrors();
	int  EndSoftErrors();
	int  GetTotalSoftErrors() const
	{
		return totalSoftErrors.load( std::memory_order_relaxed );
	}
	void ResetTotalSoftErrors()
	{
		totalSoftErrors.store( 0, std::memory_order_relaxed );
	}

	std::atomic<int> totalSoftErrors{ 0 };
	//puncho end
};


class idRenderBackend;

/// Initialize the window and graphics device.
class DeviceManager
{
public:
	static DeviceManager* Create( nvrhi::GraphicsAPI api );

#if defined( USE_VK ) && USE_VK && defined( VULKAN_USE_PLATFORM_SDL )
	// SRS - Helper method for creating SDL Vulkan surface within DeviceManager_VK()
	VkResult CreateSDLWindowSurface( VkInstance instance, VkSurfaceKHR* surface );
#endif

	bool CreateWindowDeviceAndSwapChain( const glimpParms_t& params, const char* windowTitle );

	// returns the size of the window in screen coordinates
	void GetWindowDimensions( int& width, int& height );

	// returns the screen coordinate to pixel coordinate scale factor
	void GetDPIScaleInfo( float& x, float& y ) const
	{
		x = m_DPIScaleFactorX;
		y = m_DPIScaleFactorY;
	}

	void UpdateWindowSize( const glimpParms_t& params );

	// RB: for OpenVR to submit native Vulkan images
	virtual int GetGraphicsFamilyIndex() const
	{
		return -1;
	}

protected:
	friend class idRenderBackend;
	friend class idImage;

	void* windowInstance;
	void* windowHandle;
	bool m_windowVisible = false;

	DeviceCreationParameters m_DeviceParams;

	float m_DPIScaleFactorX = 1.f;
	float m_DPIScaleFactorY = 1.f;
	int m_RequestedVSync = 0;

	uint32_t m_FrameIndex = 0;

	DeviceManager() = default;

	graphicsVendor_t getGPUVendor( uint32_t vendorID ) const;

	void BackBufferResizing();
	void BackBufferResized();

	// device-specific methods
	virtual bool CreateDeviceAndSwapChain() = 0;
	virtual void DestroyDeviceAndSwapChain() = 0;
	virtual void ResizeSwapChain() = 0;
	virtual void BeginFrame() = 0;
	virtual void EndFrame() = 0; // RB: added for BFG edition
	virtual void Present() = 0;

public:
	[[nodiscard]] virtual nvrhi::IDevice* GetDevice() const = 0;
	[[nodiscard]] virtual const char* GetRendererString() const = 0;
	[[nodiscard]] virtual nvrhi::GraphicsAPI GetGraphicsAPI() const = 0;

	const DeviceCreationParameters& GetDeviceParams();
	virtual void SetVsyncEnabled( int vsyncMode )
	{
		m_RequestedVSync = vsyncMode; /* will be processed later */
	}
	virtual bool NeedsSwapChainRecreate() const
	{
		return false;
	}
	virtual bool CanResizeSwapChain() const
	{
		return true;
	}
	virtual bool IsHeadless() const
	{
		return m_DeviceParams.headless;
	}
	virtual bool HasAcquiredSwapChainImage() const
	{
		return !m_DeviceParams.headless;
	}
	virtual void ReportLiveObjects() {}
	virtual void SaveDriverPipelineCache() {}
	virtual uint32_t GetVulkanDeviceApiVersion() const
	{
		return 0;
	}

	[[nodiscard]] uint32_t GetFrameIndex() const
	{
		return m_FrameIndex;
	}

	uint32_t GetMaxPushConstantSize() const
	{
		return m_DeviceParams.maxPushConstantSize;
	}

	// Live available GPU memory in MiB (VK_EXT_memory_budget / DXGI QueryVideoMemoryInfo); -1 if unavailable, >= 0 (including 0 when exhausted)
	virtual int64_t QueryAvailableDeviceMemoryMB() const
	{
		return -1;
	}

	// F3 ( D51 ): wave intrinsics in a pixel shader ( shader model 6.0 wave operations; Vulkan subgroup operations )
	bool GetWaveOpsSupported() const
	{
		return m_DeviceParams.waveOps;
	}

	// WP-R3: wave intrinsics in a compute shader ( the froxel inject's wave cull )
	bool GetComputeWaveOpsSupported() const
	{
		return m_DeviceParams.computeWaveOps;
	}

	//puncho start - R1.2: expose the backend's volatile-buffer stride alignment for preflight
	uint32_t GetVolatileConstantBufferAlignment() const
	{
		return m_DeviceParams.volatileConstantBufferAlignment;
	}
	//puncho end
	// WP-J21: each colour target may have its own blend state and write mask
	bool GetIndependentBlendSupported() const
	{
		return m_DeviceParams.independentBlend;
	}
	// Wave 4D ( AVBOIT ): fragment stores and R32_UINT storage image / typed UAV atomics
	bool GetFragmentStoresAndAtomicsSupported() const
	{
		return m_DeviceParams.fragmentStoresAndAtomics;
	}
	bool GetSampleRateShadingSupported() const
	{
		return m_DeviceParams.sampleRateShading;
	}
	// TRACK J ( WP-J17 ): bit N set where the device makes N-sample targets of all of MSAA's formats
	uint32_t GetMsaaSampleMask() const
	{
		return m_DeviceParams.msaaSampleMask | 1u;
	}

	virtual nvrhi::ITexture* GetCurrentBackBuffer() = 0;
	virtual nvrhi::ITexture* GetBackBuffer( uint32_t index ) = 0;
	virtual uint32_t GetCurrentBackBufferIndex() = 0;
	virtual uint32_t GetBackBufferCount() = 0;

	nvrhi::IFramebuffer* GetCurrentFramebuffer();
	nvrhi::IFramebuffer* GetFramebuffer( uint32_t index );

	void Shutdown();
	virtual ~DeviceManager() = default;

	void SetWindowTitle( const char* title );

	virtual bool IsVulkanInstanceExtensionEnabled( const char* extensionName ) const
	{
		return false;
	}
	virtual bool IsVulkanDeviceExtensionEnabled( const char* extensionName ) const
	{
		return false;
	}
	virtual bool IsBufferDeviceAddressSupported() const
	{
		return false;
	}
	virtual bool IsVulkanLayerEnabled( const char* layerName ) const
	{
		return false;
	}
	virtual void GetEnabledVulkanInstanceExtensions( std::vector<std::string>& extensions ) const { }
	virtual void GetEnabledVulkanDeviceExtensions( std::vector<std::string>& extensions ) const { }
	virtual void GetEnabledVulkanLayers( std::vector<std::string>& layers ) const { }

private:
	static DeviceManager* CreateD3D11();
	static DeviceManager* CreateD3D12();
	static DeviceManager* CreateVK();

	std::string m_WindowTitle;
};

extern idCVar r_vrrPacing;

#endif
