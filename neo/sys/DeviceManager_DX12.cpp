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

#include "renderer/RenderCommon.h"
#include "renderer/RenderSystem.h"
#include "framework/Common_local.h"
#include <sys/DeviceManager.h>

#include <Windows.h>
#include <dxgi1_5.h>
#include <dxgidebug.h>

#include <nvrhi/d3d12.h>
#include <nvrhi/validation.h>

#include <sstream>
#include <vector>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

using nvrhi::RefCountPtr;

#define HR_RETURN(hr) if(FAILED(hr)) return false

idCVar r_graphicsAdapter( "r_graphicsAdapter", "", CVAR_RENDERER | CVAR_INIT | CVAR_ARCHIVE | CVAR_NEW, "Substring in the name the DXGI graphics adapter to select a certain GPU" );
idCVar r_dxMaxFrameLatency( "r_dxMaxFrameLatency", "2", CVAR_RENDERER | CVAR_INIT | CVAR_ARCHIVE | CVAR_INTEGER | CVAR_NEW, "Maximum frame latency for DXGI swap chains (DX12 only)", 0, NUM_FRAME_DATA );
idCVar r_dxUsePushConstants( "r_dxUsePushConstants", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_INIT | CVAR_NEW, "Use D3D12 root constants / push constants for DX12 renderer" );
// DX12 pacing: the switch back, read at every present
idCVar r_dxPaceByRefresh( "r_dxPaceByRefresh", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "DX12: 1 = with r_swapInterval 1 or 2 a frame is presented with a real sync interval, and where the refresh rate is 1 to 4 times the tic rate one frame at most is queued and the frame loop runs one tic for each refresh the present waited for; 0 = as before ( r_swapInterval 1 presents unsynchronised, the loop waits on a millisecond clock )" );
idCVar r_dxPaceSpin( "r_dxPaceSpin", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "DX12: how the paced present waits for the refresh: 1 = it polls the swap chain and keeps its core busy, as the frame loop's timed wait always did; 0 = the thread sleeps until the swap chain wakes it, and the processor lowers its clock in the gap ( i9-10900K, measured 2026-12-16: the 99th percentile of the tic rose from 1.7 to 6.4 ms, of the front end from 0.9 to 3.2, of the back end from 1.7 to 7.0, and one frame in 300 was late for its refresh )" );
idCVar r_dxPaceAssumeHz( "r_dxPaceAssumeHz", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "DX12, developer: the refresh rate the pacing takes the monitor to have, 0 = the monitor's own. For testing what a wrong one does: with com_engineHz 30 and this at 30 on a 60 Hz monitor the waits end twice a tic, and the game must still run 30 tics a second" );
idCVar r_dxPaceReport( "r_dxPaceReport", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "DX12: 1 = prints once a second what the pacing did ( presents paced by the refresh, timed, waits that ran out, the longest wait ), 2 = a line for every present", 0, 2 );

class DeviceManager_DX12 : public DeviceManager
{
	RefCountPtr<ID3D12Device>                   m_Device12;
	RefCountPtr<ID3D12CommandQueue>             m_GraphicsQueue;
	RefCountPtr<ID3D12CommandQueue>             m_ComputeQueue;
	RefCountPtr<ID3D12CommandQueue>             m_CopyQueue;
	RefCountPtr<IDXGISwapChain3>                m_SwapChain;
	DXGI_SWAP_CHAIN_DESC1                       m_SwapChainDesc{};
	DXGI_SWAP_CHAIN_FULLSCREEN_DESC             m_FullScreenDesc{};
	RefCountPtr<IDXGIAdapter3>                  m_DxgiAdapter;
	HANDLE										m_frameLatencyWaitableObject = NULL;
	bool                                        m_TearingSupported = false;

	std::vector<RefCountPtr<ID3D12Resource>>    m_SwapChainBuffers;
	std::vector<nvrhi::TextureHandle>           m_RhiSwapChainBuffers;
	nvrhi::EventQueryHandle						m_FrameWaitQuery;

	nvrhi::DeviceHandle                         m_NvrhiDevice;

	std::string                                 m_RendererString;

	// DX12 pacing: see Present
	framePacing_t                               m_PaceMost = FRAME_PACING_OFF;		// what the frame loop can follow at its next present
	framePacing_t                               m_PaceDid = FRAME_PACING_OFF;		// what the loop's last present did
	bool                                        m_PaceLocked = false;				// maximum frame latency 1: a present's wait ends with that present on the screen
	bool                                        m_LatencyLost = false;				// a wait ran out or a present was refused: the count starts again
	int                                         m_PaceHold = 0;						// presents to go before a lock is tried again, after a wait that ran out
	int                                         m_PaceFailed = 0;					// lock waits that ran out in a row
	int                                         m_LatencySignals = 0;				// signals the frame latency object holds or will get: its allowance, plus presents, less answered waits
	struct paceReport_t
	{
		uint64                                  lastPrint;
		uint64                                  longestWait;
		int                                     byRefresh;
		int                                     timed;
		int                                     asBefore;
		int                                     ranOut;
		int                                     notShown;
	}                                           m_PaceReport = {};

public:
	const char* GetRendererString() const override
	{
		return m_RendererString.c_str();
	}

	nvrhi::IDevice* GetDevice() const override
	{
		return m_NvrhiDevice;
	}

	void ReportLiveObjects() override;

	nvrhi::GraphicsAPI GetGraphicsAPI() const override
	{
		return nvrhi::GraphicsAPI::D3D12;
	}

	// DX12 pacing: the frame loop's word before its own present, and the answer after it. Without a present in between
	// ( com_drawEarly's order in a frame that drew nothing ) the loop keeps its microsecond clock
	void SetFramePacing( framePacing_t most ) override
	{
		m_PaceMost = r_dxPaceByRefresh.GetBool() ? most : FRAME_PACING_OFF;
		m_PaceDid = ( m_PaceMost == FRAME_PACING_OFF ) ? FRAME_PACING_OFF : FRAME_PACING_TIMED;
	}
	framePacing_t GetFramePacing() override
	{
		m_PaceMost = FRAME_PACING_OFF;
		return m_PaceDid;
	}

protected:
	bool CreateDeviceAndSwapChain() override;
	void DestroyDeviceAndSwapChain() override;
	void ResizeSwapChain() override;
	nvrhi::ITexture* GetCurrentBackBuffer() override;
	nvrhi::ITexture* GetBackBuffer( uint32_t index ) override;
	uint32_t GetCurrentBackBufferIndex() override;
	uint32_t GetBackBufferCount() override;
	void BeginFrame() override;
	void EndFrame() override;
	void Present() override;

private:
	bool CreateRenderTargets();
	void ReleaseRenderTargets();
	bool WaitFrameLatency( const DWORD milliseconds, const bool spin );	// DX12 pacing
};

// Find an adapter whose name contains the given string.
static RefCountPtr<IDXGIAdapter> FindAdapter( const std::wstring& targetName )
{
	RefCountPtr<IDXGIAdapter> targetAdapter;
	RefCountPtr<IDXGIFactory1> DXGIFactory;
	HRESULT hres = CreateDXGIFactory1( IID_PPV_ARGS( &DXGIFactory ) );
	if( hres != S_OK )
	{
		common->FatalError( "ERROR in CreateDXGIFactory.\n"
							"For more info, get log from debug D3D runtime: (1) Install DX SDK, and enable Debug D3D from DX Control Panel Utility. (2) Install and start DbgView. (3) Try running the program again.\n" );
		return targetAdapter;
	}

	RefCountPtr<IDXGIFactory6> DXGIFactory6;

	unsigned int adapterNo = 0;
	while( SUCCEEDED( hres ) )
	{
		RefCountPtr<IDXGIAdapter> pAdapter;

		// Try to use EnumAdapterByGpuPreference method to get the better performing GPU.
		if( S_OK == DXGIFactory->QueryInterface( IID_PPV_ARGS( &DXGIFactory6 ) ) )
		{
			hres = DXGIFactory6->EnumAdapterByGpuPreference( adapterNo, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS( &pAdapter ) );
		}
		else
		{
			hres = DXGIFactory->EnumAdapters( adapterNo, &pAdapter );
		}

		if( SUCCEEDED( hres ) )
		{
			DXGI_ADAPTER_DESC aDesc;
			pAdapter->GetDesc( &aDesc );

			// If no name is specified, return the first adapater.  This is the same behaviour as the
			// default specified for D3D11CreateDevice when no adapter is specified.
			if( targetName.length() == 0 )
			{
				targetAdapter = pAdapter;
				break;
			}

			std::wstring aName = aDesc.Description;

			if( aName.find( targetName ) != std::string::npos )
			{
				targetAdapter = pAdapter;
				break;
			}
		}

		adapterNo++;
	}

	return targetAdapter;
}
/* SRS - No longer needed, window centering now done in CreateWindowDeviceAndSwapChain() within win_glimp.cpp
// Adjust window rect so that it is centred on the given adapter.  Clamps to fit if it's too big.
static bool MoveWindowOntoAdapter( IDXGIAdapter* targetAdapter, RECT& rect )
{
	assert( targetAdapter != NULL );

	HRESULT hres = S_OK;
	unsigned int outputNo = 0;
	while( SUCCEEDED( hres ) )
	{
		IDXGIOutput* pOutput = nullptr;
		hres = targetAdapter->EnumOutputs( outputNo++, &pOutput );

		if( SUCCEEDED( hres ) && pOutput )
		{
			DXGI_OUTPUT_DESC OutputDesc;
			pOutput->GetDesc( &OutputDesc );
			const RECT desktop = OutputDesc.DesktopCoordinates;
			const int centreX = ( int )desktop.left + ( int )( desktop.right - desktop.left ) / 2;
			const int centreY = ( int )desktop.top + ( int )( desktop.bottom - desktop.top ) / 2;
			const int winW = rect.right - rect.left;
			const int winH = rect.bottom - rect.top;
			const int left = centreX - winW / 2;
			const int right = left + winW;
			const int top = centreY - winH / 2;
			const int bottom = top + winH;
			rect.left = Max( left, ( int )desktop.left );
			rect.right = Min( right, ( int )desktop.right );
			rect.bottom = Min( bottom, ( int )desktop.bottom );
			rect.top = Max( top, ( int )desktop.top );

			// If there is more than one output, go with the first found.  Multi-monitor support could go here.
			return true;
		}
	}

	return false;
}
*/
void DeviceManager_DX12::ReportLiveObjects()
{
	nvrhi::RefCountPtr<IDXGIDebug> pDebug;
	DXGIGetDebugInterface1( 0, IID_PPV_ARGS( &pDebug ) );

	if( pDebug )
	{
		pDebug->ReportLiveObjects( DXGI_DEBUG_ALL, DXGI_DEBUG_RLO_IGNORE_INTERNAL );
	}
}

std::wstring StrToWS( const std::string& str )
{
	int sizeNeeded = MultiByteToWideChar( CP_UTF8, 0, &str[0], ( int )str.size(), NULL, 0 );
	std::wstring wstrTo( sizeNeeded, 0 );
	MultiByteToWideChar( CP_UTF8, 0, &str[0], ( int )str.size(), &wstrTo[0], sizeNeeded );
	return wstrTo;
}

std::wstring StrToWS( const idStr& str )
{
	int sizeNeeded = MultiByteToWideChar( CP_UTF8, 0, str.c_str(), str.Length(), NULL, 0 );
	std::wstring wstrTo( sizeNeeded, 0 );
	MultiByteToWideChar( CP_UTF8, 0, str.c_str(), str.Length(), &wstrTo[0], sizeNeeded );
	return wstrTo;
}

bool DeviceManager_DX12::CreateDeviceAndSwapChain()
{
	RefCountPtr<IDXGIAdapter> targetAdapter;

	if( m_DeviceParams.adapter )
	{
		targetAdapter = m_DeviceParams.adapter;
	}
	else
	{
		idStr adapterName( r_graphicsAdapter.GetString() );
		if( !adapterName.IsEmpty() )
		{
			targetAdapter = FindAdapter( StrToWS( adapterName ) );
		}
		else
		{
			targetAdapter = FindAdapter( m_DeviceParams.adapterNameSubstring );
		}

		if( !targetAdapter )
		{
			std::wstring adapterNameStr( m_DeviceParams.adapterNameSubstring.begin(), m_DeviceParams.adapterNameSubstring.end() );
			common->FatalError( "Could not find an adapter matching %s\n", adapterNameStr.c_str() );
			return false;
		}
	}

	{
		DXGI_ADAPTER_DESC aDesc;
		targetAdapter->GetDesc( &aDesc );

		std::wstring adapterName = aDesc.Description;

		// A stupid but non-deprecated and portable way of converting a wstring to a string
		std::stringstream ss;
		std::wstringstream wss;
		for( auto c : adapterName )
		{
			ss << wss.narrow( c, '?' );
		}
		m_RendererString = ss.str();

		glConfig.vendor = getGPUVendor( aDesc.VendorId );
		// SRS - Intel iGPUs typically allocate 128 MB for Dedicated UMA, set threshold at 512 MB to potentially handle other iGPUs (e.g. AMD APUs)
		glConfig.gpuType = aDesc.DedicatedVideoMemory > 0x20000000 ? GPU_TYPE_DISCRETE : GPU_TYPE_OTHER;

		// SRS - Set timestamp queries as always available on the DX12 device
		glConfig.timerQueryAvailable = true;

		// ---- TRACK J ( WP-J32 ): the largest 2D texture side, which caps supersampling's render size ( feature level 11 on ) ----
		glConfig.maxTextureSize2D = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
		// ---- END TRACK J ----
	}
	/*
		// SRS - Don't center window here for DX12 only, instead use portable initialization in CreateWindowDeviceAndSwapChain() within win_glimp.cpp
		//     - Also, calling SetWindowPos() triggers a window mgr event that overwrites r_windowX / r_windowY, which may be undesirable to the user

		UINT windowStyle = m_DeviceParams.startFullscreen
						   ? ( WS_POPUP | WS_SYSMENU | WS_VISIBLE )
						   : m_DeviceParams.startMaximized
						   ? ( WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_MAXIMIZE )
						   : ( WS_OVERLAPPEDWINDOW | WS_VISIBLE );

		RECT rect = { 0, 0, LONG( m_DeviceParams.backBufferWidth ), LONG( m_DeviceParams.backBufferHeight ) };
		AdjustWindowRect( &rect, windowStyle, FALSE );

		if( MoveWindowOntoAdapter( targetAdapter, rect ) )
		{
			SetWindowPos( ( HWND )windowHandle, m_DeviceParams.startFullscreen ? HWND_TOPMOST : HWND_NOTOPMOST,
						  rect.left, rect.top, 0, 0, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE );
		}
	*/
	HRESULT hr = E_FAIL;

	ZeroMemory( &m_SwapChainDesc, sizeof( m_SwapChainDesc ) );
	m_SwapChainDesc.Width = m_DeviceParams.backBufferWidth;
	m_SwapChainDesc.Height = m_DeviceParams.backBufferHeight;
	m_SwapChainDesc.SampleDesc.Count = m_DeviceParams.swapChainSampleCount;
	m_SwapChainDesc.SampleDesc.Quality = m_DeviceParams.swapChainSampleQuality;
	m_SwapChainDesc.BufferUsage = m_DeviceParams.swapChainUsage;
	m_SwapChainDesc.BufferCount = m_DeviceParams.swapChainBufferCount;
	m_SwapChainDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	m_SwapChainDesc.Flags = ( m_DeviceParams.allowModeSwitch ? DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH : 0 ) |
							( r_dxMaxFrameLatency.GetInteger() > 0 ? DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT : 0 );

	// Special processing for sRGB swap chain formats.
	// DXGI will not create a swap chain with an sRGB format, but its contents will be interpreted as sRGB.
	// So we need to use a non-sRGB format here, but store the true sRGB format for later framebuffer creation.
	switch( m_DeviceParams.swapChainFormat )  // NOLINT(clang-diagnostic-switch-enum)
	{
		case nvrhi::Format::SRGBA8_UNORM:
			m_SwapChainDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			break;
		case nvrhi::Format::SBGRA8_UNORM:
			m_SwapChainDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			break;
		default:
			m_SwapChainDesc.Format = nvrhi::d3d12::convertFormat( m_DeviceParams.swapChainFormat );
			break;
	}

	m_DeviceParams.enableDebugRuntime = r_useValidationLayers.GetInteger() > 1;
	if( m_DeviceParams.enableDebugRuntime )
	{
		RefCountPtr<ID3D12Debug> pDebug;
		hr = D3D12GetDebugInterface( IID_PPV_ARGS( &pDebug ) );
		HR_RETURN( hr );
		pDebug->EnableDebugLayer();
	}

	RefCountPtr<IDXGIFactory2> pDxgiFactory;
	UINT dxgiFactoryFlags = m_DeviceParams.enableDebugRuntime ? DXGI_CREATE_FACTORY_DEBUG : 0;
	hr = CreateDXGIFactory2( dxgiFactoryFlags, IID_PPV_ARGS( &pDxgiFactory ) );
	HR_RETURN( hr );

	RefCountPtr<IDXGIFactory5> pDxgiFactory5;
	if( SUCCEEDED( pDxgiFactory->QueryInterface( IID_PPV_ARGS( &pDxgiFactory5 ) ) ) )
	{
		BOOL supported = 0;
		if( SUCCEEDED( pDxgiFactory5->CheckFeatureSupport( DXGI_FEATURE_PRESENT_ALLOW_TEARING, &supported, sizeof( supported ) ) ) )
		{
			m_TearingSupported = ( supported != 0 );
		}
	}

	if( m_TearingSupported )
	{
		m_SwapChainDesc.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
	}

	hr = D3D12CreateDevice(
			 targetAdapter,
			 m_DeviceParams.featureLevel,
			 IID_PPV_ARGS( &m_Device12 ) );
	HR_RETURN( hr );

	if( m_DeviceParams.enableDebugRuntime )
	{
		RefCountPtr<ID3D12InfoQueue> pInfoQueue;
		m_Device12->QueryInterface( &pInfoQueue );

		if( pInfoQueue )
		{
#ifdef _DEBUG
			pInfoQueue->SetBreakOnSeverity( D3D12_MESSAGE_SEVERITY_CORRUPTION, true );
			pInfoQueue->SetBreakOnSeverity( D3D12_MESSAGE_SEVERITY_ERROR, true );
#endif

			D3D12_MESSAGE_ID disableMessageIDs[] =
			{
				D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE,
				D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE,
				D3D12_MESSAGE_ID_COMMAND_LIST_STATIC_DESCRIPTOR_RESOURCE_DIMENSION_MISMATCH, // descriptor validation doesn't understand acceleration structures
				D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_RENDERTARGETVIEW_NOT_SET, // disable warning when there is no color attachment (e.g. shadow atlas)
				D3D12_MESSAGE_ID_RESOURCE_BARRIER_BEFORE_AFTER_MISMATCH, // barrier validation error caused by cinematics - not sure how to fix, suppress for now
				D3D12_MESSAGE_ID( 1321 ) // D3D12_MESSAGE_ID_COMMAND_LIST_STATIC_DESCRIPTOR_SAMPLER_MODE_MISMATCH - suppress another descriptor validation issue
			};

			D3D12_INFO_QUEUE_FILTER filter = {};
			filter.DenyList.pIDList = disableMessageIDs;
			filter.DenyList.NumIDs = sizeof( disableMessageIDs ) / sizeof( disableMessageIDs[0] );
			pInfoQueue->AddStorageFilterEntries( &filter );
		}
	}

	targetAdapter->QueryInterface( IID_PPV_ARGS( &m_DxgiAdapter ) );

	D3D12_COMMAND_QUEUE_DESC queueDesc;
	ZeroMemory( &queueDesc, sizeof( queueDesc ) );
	queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
	queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
	queueDesc.NodeMask = 1;
	hr = m_Device12->CreateCommandQueue( &queueDesc, IID_PPV_ARGS( &m_GraphicsQueue ) );
	HR_RETURN( hr );
	m_GraphicsQueue->SetName( L"Graphics Queue" );

	if( m_DeviceParams.enableComputeQueue )
	{
		queueDesc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
		hr = m_Device12->CreateCommandQueue( &queueDesc, IID_PPV_ARGS( &m_ComputeQueue ) );
		HR_RETURN( hr );
		m_ComputeQueue->SetName( L"Compute Queue" );
	}

	if( m_DeviceParams.enableCopyQueue )
	{
		queueDesc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
		hr = m_Device12->CreateCommandQueue( &queueDesc, IID_PPV_ARGS( &m_CopyQueue ) );
		HR_RETURN( hr );
		m_CopyQueue->SetName( L"Copy Queue" );
	}

	m_FullScreenDesc = {};
	m_FullScreenDesc.RefreshRate.Numerator = m_DeviceParams.refreshRate;
	m_FullScreenDesc.RefreshRate.Denominator = 1;
	m_FullScreenDesc.ScanlineOrdering = DXGI_MODE_SCANLINE_ORDER_PROGRESSIVE;
	m_FullScreenDesc.Scaling = DXGI_MODE_SCALING_UNSPECIFIED;
	m_FullScreenDesc.Windowed = !m_DeviceParams.startFullscreen;

	RefCountPtr<IDXGISwapChain1> pSwapChain1;
	hr = pDxgiFactory->CreateSwapChainForHwnd( m_GraphicsQueue, ( HWND )windowHandle, &m_SwapChainDesc, &m_FullScreenDesc, nullptr, &pSwapChain1 );
	HR_RETURN( hr );

	hr = pSwapChain1->QueryInterface( IID_PPV_ARGS( &m_SwapChain ) );
	HR_RETURN( hr );

	if( r_dxMaxFrameLatency.GetInteger() > 0 )
	{
		hr = m_SwapChain->SetMaximumFrameLatency( r_dxMaxFrameLatency.GetInteger() );
		HR_RETURN( hr );

		m_frameLatencyWaitableObject = m_SwapChain->GetFrameLatencyWaitableObject();

		// DX12 pacing: the object starts with one signal for each frame of latency ( measured: 2 at latency 2 )
		m_LatencySignals = r_dxMaxFrameLatency.GetInteger();
	}

	nvrhi::d3d12::DeviceDesc deviceDesc;
	deviceDesc.errorCB = &DefaultMessageCallback::GetInstance();
	deviceDesc.pDevice = m_Device12;
	deviceDesc.pGraphicsCommandQueue = m_GraphicsQueue;
	deviceDesc.pComputeCommandQueue = m_ComputeQueue;
	deviceDesc.pCopyCommandQueue = m_CopyQueue;

	m_NvrhiDevice = nvrhi::d3d12::createDevice( deviceDesc );

	m_DeviceParams.enableNvrhiValidationLayer = r_useValidationLayers.GetInteger() > 0;
	if( m_DeviceParams.enableNvrhiValidationLayer )
	{
		m_NvrhiDevice = nvrhi::validation::createValidationLayer( m_NvrhiDevice );
	}

	// SRS - Determine maxPushConstantSize for DX12 device (enabled based on r_dxUsePushConstants cvar setting)
	if( r_dxUsePushConstants.GetBool() )
	{
		// SRS - D3D12 root constant max < 256 bytes due to layout root parameters: reduce by sizeof(DWORD) * 4 layouts max
		m_DeviceParams.maxPushConstantSize = Min( ( uint32_t )( 256 - sizeof( DWORD ) * 4 ), nvrhi::c_MaxPushConstantSize );
	}

	// ---- TRACK F ( F3, D51 ): wave intrinsics in a pixel shader ----
	// shader model 6.0 wave operations, which the forward pass's Z-bin loop uses. ( A DXBC build of the shaders
	// compiles that row without them, see forward.ps.hlsl, so a true answer does no harm there. )
	{
		D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1 = {};
		if( SUCCEEDED( m_Device12->CheckFeatureSupport( D3D12_FEATURE_D3D12_OPTIONS1, &options1, sizeof( options1 ) ) ) )
		{
			m_DeviceParams.waveOps = ( options1.WaveOps != FALSE );
		}
	}
	// ---- END TRACK F ----

	// Wave 4D ( AVBOIT ): R32_UINT typed UAV + atomic add support
	{
		D3D12_FEATURE_DATA_FORMAT_SUPPORT r32uiSupport = {};
		r32uiSupport.Format = DXGI_FORMAT_R32_UINT;
		if( SUCCEEDED( m_Device12->CheckFeatureSupport( D3D12_FEATURE_FORMAT_SUPPORT, &r32uiSupport, sizeof( r32uiSupport ) ) ) )
		{
			m_DeviceParams.fragmentStoresAndAtomics =
				( ( r32uiSupport.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW ) != 0 ) &&
				( ( r32uiSupport.Support2 & D3D12_FORMAT_SUPPORT2_UAV_ATOMIC_ADD ) != 0 );
		}
		else
		{
			m_DeviceParams.fragmentStoresAndAtomics = false;
		}
		common->Printf( "Fragment stores/atomics: %s (DX12 R32_UINT typed UAV + atomic add)\n",
						m_DeviceParams.fragmentStoresAndAtomics ? "supported" : "unsupported" );
	}
	m_DeviceParams.sampleRateShading = true;

	// ---- TRACK J ( WP-J17 ): the MSAA counts of the main view's multisampled targets: a count is in where every format has a
	// quality level at it and takes it as a target and as a shader's read ( the depth's typeless read ). The depth is the format
	// the scene's depth image takes, as Vulkan's probe has it: D32S8 under reversed depth, D24S8 otherwise where the device
	// params ask for it ( phase B: the Neon review's 11; the fog's R8 sky mask is single-sampled since phase B ) ----
	{
#if ID_REVERSED_Z
		const bool depth24 = false;
#else
		const bool depth24 = m_DeviceParams.enableImageFormatD24S8;
#endif
		const DXGI_FORMAT targetFormats[] = { DXGI_FORMAT_R16G16B16A16_FLOAT, depth24 ? DXGI_FORMAT_D24_UNORM_S8_UINT : DXGI_FORMAT_D32_FLOAT_S8X24_UINT, DXGI_FORMAT_R16G16_FLOAT };
		const DXGI_FORMAT readFormats[] = { DXGI_FORMAT_R16G16B16A16_FLOAT, depth24 ? DXGI_FORMAT_R24_UNORM_X8_TYPELESS : DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, DXGI_FORMAT_R16G16_FLOAT };
		uint32_t mask = 1;
		for( UINT samples = 2; samples <= 8; samples *= 2 )
		{
			bool supported = true;
			for( int i = 0; i < 3 && supported; i++ )
			{
				D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels = {};
				levels.Format = targetFormats[i];
				levels.SampleCount = samples;
				supported = SUCCEEDED( m_Device12->CheckFeatureSupport( D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels, sizeof( levels ) ) ) && levels.NumQualityLevels > 0;

				D3D12_FEATURE_DATA_FORMAT_SUPPORT formatSupport = {};
				formatSupport.Format = targetFormats[i];
				const D3D12_FORMAT_SUPPORT1 target = ( i == 1 ) ? D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL : D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RENDERTARGET;
				supported = supported && SUCCEEDED( m_Device12->CheckFeatureSupport( D3D12_FEATURE_FORMAT_SUPPORT, &formatSupport, sizeof( formatSupport ) ) )
							&& ( formatSupport.Support1 & target ) != 0;

				D3D12_FEATURE_DATA_FORMAT_SUPPORT readSupport = {};
				readSupport.Format = readFormats[i];
				supported = supported && SUCCEEDED( m_Device12->CheckFeatureSupport( D3D12_FEATURE_FORMAT_SUPPORT, &readSupport, sizeof( readSupport ) ) )
							&& ( readSupport.Support1 & D3D12_FORMAT_SUPPORT1_MULTISAMPLE_LOAD ) != 0;
			}
			if( supported )
			{
				mask |= samples;
			}
		}
		m_DeviceParams.msaaSampleMask = mask;
		common->Printf( "MSAA: the device makes %s%s%s%s samples for the scene's targets\n", ( mask & 2 ) ? "2 " : "", ( mask & 4 ) ? "4 " : "", ( mask & 8 ) ? "8 " : "", ( ( mask & ( 2 | 4 | 8 ) ) == 0 ) ? "( none above 1 ) " : "" );
	}
	// ---- END TRACK J ----

	if( !CreateRenderTargets() )
	{
		return false;
	}

	m_FrameWaitQuery = m_NvrhiDevice->createEventQuery();
	m_NvrhiDevice->setEventQuery( m_FrameWaitQuery, nvrhi::CommandQueue::Graphics );

	OPTICK_GPU_INIT_D3D12( m_Device12, &m_GraphicsQueue, 1 );

	return true;
}

void DeviceManager_DX12::DestroyDeviceAndSwapChain()
{
	OPTICK_SHUTDOWN();

	m_RhiSwapChainBuffers.clear();
	m_RendererString.clear();

	ReleaseRenderTargets();

	m_NvrhiDevice = nullptr;

	m_FrameWaitQuery = nullptr;

	if( m_frameLatencyWaitableObject )
	{
		CloseHandle( m_frameLatencyWaitableObject );
		m_frameLatencyWaitableObject = NULL;
	}

	if( m_SwapChain )
	{
		m_SwapChain->SetFullscreenState( false, nullptr );
	}

	m_SwapChainBuffers.clear();

	m_SwapChain = nullptr;
	m_GraphicsQueue = nullptr;
	m_ComputeQueue = nullptr;
	m_CopyQueue = nullptr;
	m_Device12 = nullptr;
	m_DxgiAdapter = nullptr;
}

bool DeviceManager_DX12::CreateRenderTargets()
{
	m_SwapChainBuffers.resize( m_SwapChainDesc.BufferCount );
	m_RhiSwapChainBuffers.resize( m_SwapChainDesc.BufferCount );

	for( UINT n = 0; n < m_SwapChainDesc.BufferCount; n++ )
	{
		const HRESULT hr = m_SwapChain->GetBuffer( n, IID_PPV_ARGS( &m_SwapChainBuffers[n] ) );
		HR_RETURN( hr );

		nvrhi::TextureDesc textureDesc;
		textureDesc.width = m_DeviceParams.backBufferWidth;
		textureDesc.height = m_DeviceParams.backBufferHeight;
		textureDesc.sampleCount = m_DeviceParams.swapChainSampleCount;
		textureDesc.sampleQuality = m_DeviceParams.swapChainSampleQuality;
		textureDesc.format = m_DeviceParams.swapChainFormat;
		textureDesc.debugName = "SwapChainBuffer";
		textureDesc.isRenderTarget = true;
		textureDesc.isUAV = false;
		textureDesc.initialState = nvrhi::ResourceStates::Present;
		textureDesc.keepInitialState = true;

		m_RhiSwapChainBuffers[n] = m_NvrhiDevice->createHandleForNativeTexture( nvrhi::ObjectTypes::D3D12_Resource, nvrhi::Object( m_SwapChainBuffers[n] ), textureDesc );
	}

	return true;
}

void DeviceManager_DX12::ReleaseRenderTargets()
{
	if( !m_NvrhiDevice )
	{
		return;
	}

	// Make sure that all frames have finished rendering
	m_NvrhiDevice->waitForIdle();

	// Release all in-flight references to the render targets
	m_NvrhiDevice->runGarbageCollection();

	// Release the old buffers because ResizeBuffers requires that
	m_RhiSwapChainBuffers.clear();
	m_SwapChainBuffers.clear();
}

void DeviceManager_DX12::ResizeSwapChain()
{
	ReleaseRenderTargets();

	if( !m_NvrhiDevice )
	{
		return;
	}

	if( !m_SwapChain )
	{
		return;
	}

	const HRESULT hr = m_SwapChain->ResizeBuffers( m_DeviceParams.swapChainBufferCount,
					   m_DeviceParams.backBufferWidth,
					   m_DeviceParams.backBufferHeight,
					   m_SwapChainDesc.Format,
					   m_SwapChainDesc.Flags );

	if( FAILED( hr ) )
	{
		common->FatalError( "ResizeBuffers failed" );
	}

	bool ret = CreateRenderTargets();
	if( !ret )
	{
		common->FatalError( "CreateRenderTarget failed" );
	}
}

void DeviceManager_DX12::BeginFrame()
{
	OPTICK_CATEGORY( "DX12_BeginFrame", Optick::Category::Wait );

	// SRS - get DXGI GPU memory usage for display in statistics overlay HUD
	// two calls into the kernel for one line of the HUD: every 16th frame is enough
	static int memoryFrame = 0;
	if( ( memoryFrame++ & 15 ) == 0 )
	{
		DXGI_QUERY_VIDEO_MEMORY_INFO memoryInfoLocal = {}, memoryInfoNonLocal = {};
		m_DxgiAdapter->QueryVideoMemoryInfo( 0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &memoryInfoLocal );
		m_DxgiAdapter->QueryVideoMemoryInfo( 0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &memoryInfoNonLocal );
		commonLocal.SetRendererGpuMemoryMB( ( memoryInfoLocal.CurrentUsage + memoryInfoNonLocal.CurrentUsage ) / 1024 / 1024 );
	}
}

nvrhi::ITexture* DeviceManager_DX12::GetCurrentBackBuffer()
{
	return m_RhiSwapChainBuffers[m_SwapChain->GetCurrentBackBufferIndex()];
}

nvrhi::ITexture* DeviceManager_DX12::GetBackBuffer( uint32_t index )
{
	if( index < m_RhiSwapChainBuffers.size() )
	{
		return m_RhiSwapChainBuffers[index];
	}
	return nullptr;
}

uint32_t DeviceManager_DX12::GetCurrentBackBufferIndex()
{
	return m_SwapChain->GetCurrentBackBufferIndex();
}

uint32_t DeviceManager_DX12::GetBackBufferCount()
{
	return m_SwapChainDesc.BufferCount;
}

void DeviceManager_DX12::EndFrame()
{
	OPTICK_CATEGORY( "DX12_EndFrame", Optick::Category::Wait );
}

/*
=============
DeviceManager_DX12::WaitFrameLatency

DX12 pacing: one wait for the swap chain's frame latency object. It has an end and is not alertable ( the wait it
replaces was INFINITE and alertable: an APC ended it early, and its assert was gone from Release builds ). True when
the object answered. spin: the object is polled between Sys_Sleep( 0 ), which burns a core as the frame loop's timed
wait does and for its reason: asleep for 14 ms of every frame, the processor lowers its clock ( r_dxPaceSpin )
=============
*/
bool DeviceManager_DX12::WaitFrameLatency( const DWORD milliseconds, const bool spin )
{
	if( !spin )
	{
		return WaitForSingleObjectEx( m_frameLatencyWaitableObject, milliseconds, FALSE ) == WAIT_OBJECT_0;
	}
	const uint64 end = Sys_Microseconds() + ( uint64 )milliseconds * 1000;
	for( ;; )
	{
		const DWORD result = WaitForSingleObjectEx( m_frameLatencyWaitableObject, 0, FALSE );
		if( result != WAIT_TIMEOUT )
		{
			return result == WAIT_OBJECT_0;
		}
		if( Sys_Microseconds() >= end )
		{
			return false;
		}
		Sys_Sleep( 0 );
	}
}

/*
=============
DeviceManager_DX12::Present

DX12 pacing ( 2026-12-16 ). Before, r_swapInterval 1 presented with sync interval 0 and no tearing flag, and the frame
loop waited on a millisecond clock that knew nothing of the monitor: a frame whose GPU work ended a moment after a
refresh was shown a refresh late and the next one dropped ( about 400 held pictures in 150 s on an RTX 3090 ).

Now the frame loop says before its own present what it can follow ( SetFramePacing ). For that present, with
r_swapInterval 1 or 2 and r_dxPaceByRefresh 1:
- the sync interval is real: one refresh a tic at 60 Hz, 2 at 120, up to 4; 1 where the refresh rate is no whole
  multiple of the tic rate ( 144 Hz, 75 Hz ), and the loop keeps its own clock there;
- where it is a whole multiple and the loop can follow ( FRAME_PACING_REFRESH ), the swap chain is locked: maximum frame
  latency 1, and the wait after the present ends when that present is on the screen. The loop then runs its tic at
  once, and the GPU gets the frame a millisecond or two after a refresh, with the rest of the refresh to draw it.
Every other present ( a load's or a bake's screen update, a wipe, r_swapInterval 0, r_dxPaceByRefresh 0, Vulkan ) is as
it was.

The frame latency object counts: it starts with as many signals as the maximum frame latency and gets one more each
time a present leaves the queue for the screen ( measured, as is all of this, on Windows 10 19044 ). A wait after every
present, as this function always did, therefore ends with an earlier present, and r_dxMaxFrameLatency frames stay in
flight. m_LatencySignals keeps count: the lock takes every signal the object holds or will get, the present's own last,
so that its wait ends with that present on the screen, and only then lowers the latency to 1; and when the lock is let
go, the presents that follow do not wait until r_dxMaxFrameLatency of them are in flight again, which is the state this
function always kept.
=============
*/
void DeviceManager_DX12::Present()
{
	if( !m_windowVisible )
	{
		return;
	}

	// DX12 pacing: one word of the frame loop serves one present, its own
	const framePacing_t asked = m_PaceMost;
	m_PaceMost = FRAME_PACING_OFF;

	UINT presentFlags = 0;

	// SRS - DXGI docs say fullscreen must be disabled for unlocked fps/tear, but this does not seem to be true
	if( m_DeviceParams.vsyncEnabled == 0 && m_TearingSupported ) //&& !glConfig.isFullscreen )
	{
		presentFlags |= DXGI_PRESENT_ALLOW_TEARING;
	}

	// DX12 pacing: the sync interval and whether this present locks the loop to the refresh
	// SRS - Don't change m_DeviceParams.vsyncEnabled here, simply test for vsync mode 2 to set DXGI SyncInterval
	UINT syncInterval = ( m_DeviceParams.vsyncEnabled == 2 ) ? 1 : 0;
	bool lock = false;
	if( asked != FRAME_PACING_OFF && m_DeviceParams.vsyncEnabled != 0 )
	{
		const float refreshesPerTic = ( r_dxPaceAssumeHz.GetInteger() > 0 ? r_dxPaceAssumeHz.GetInteger() : glConfig.displayFrequency ) / com_engineHz_latched;
		const int whole = idMath::Ftoi( refreshesPerTic + 0.5f );
		// within 2%: a 59.94 Hz mode is reported as 59, and the game then runs a thousandth slow
		const bool multiple = ( whole >= 1 && whole <= 4 && idMath::Fabs( refreshesPerTic - whole ) <= 0.02f * whole );
		syncInterval = multiple ? whole : 1;
		lock = multiple && asked == FRAME_PACING_REFRESH && m_frameLatencyWaitableObject != NULL && m_PaceHold == 0;
	}
	if( m_PaceHold > 0 )
	{
		m_PaceHold--;
	}

	// DX12 pacing: the lock is let go: r_dxMaxFrameLatency again. Raising the latency adds the difference to the object's
	// signals ( measured on Windows 10 19044: 1 to 2 added one ). They are taken out again, so that the count is right
	// whatever a Windows does there
	if( !lock && m_PaceLocked )
	{
		m_SwapChain->SetMaximumFrameLatency( r_dxMaxFrameLatency.GetInteger() );
		for( int i = 0; i < 16 && WaitFrameLatency( 0, false ); i++ )
		{
		}
		m_PaceLocked = false;
		if( r_dxPaceReport.GetInteger() != 0 )
		{
			common->Printf( "pace: frame %d, the swap chain is let go ( latency %d )\n", idLib::frameNumber, r_dxMaxFrameLatency.GetInteger() );
		}
	}

	OPTICK_GPU_FLIP( m_SwapChain.Get(), idLib::frameNumber - 1 );
	OPTICK_CATEGORY( "DX12_Present", Optick::Category::Wait );
	OPTICK_TAG( "Frame", idLib::frameNumber - 1 );

	const HRESULT presented = m_SwapChain->Present( syncInterval, presentFlags );

	uint64 waited = 0;
	bool answered = true;
	if( m_frameLatencyWaitableObject )
	{
		OPTICK_CATEGORY( "DX12_Sync1", Optick::Category::Wait );

		const uint64 start = Sys_Microseconds();
		if( m_LatencyLost )
		{
			// DX12 pacing: after a wait that ran out or a present that was refused the count cannot be trusted: what the
			// object holds is taken, and the count starts from none
			for( int i = 0; i < 16 && WaitFrameLatency( 0, false ); i++ )
			{
			}
			m_LatencySignals = 0;
			m_LatencyLost = false;
		}
		if( presented != S_OK )
		{
			// DX12 pacing: anything but S_OK ( DXGI_STATUS_OCCLUDED from a window nobody sees ) is no paced frame, and no
			// signal can be counted on for it. No wait: the frame loop keeps its own clock, and the game does not run fast
			answered = false;
			m_PaceHold = Max( m_PaceHold, 60 );
		}
		else if( !lock )
		{
			// SRS - When m_frameLatencyWaitableObject active, sync first on earlier present
			// DX12 pacing: as it was, but with an end
			m_LatencySignals++;
			if( m_LatencySignals > r_dxMaxFrameLatency.GetInteger() )
			{
				answered = WaitFrameLatency( 1000, false );
				m_LatencySignals--;
			}
		}
		else
		{
			// DX12 pacing, the lock: the last of these waits ends when the present above is on the screen, at a refresh.
			// In a steady run it is the only one; after a change to the lock those before it take what the object held.
			// A wait that the object answers at once was no wait for a refresh, and one that runs out neither: the
			// frame loop keeps its own clock for that frame
			const DWORD most = ( syncInterval + 4 ) * ( 1000 / Max( 30, glConfig.displayFrequency ) + 1 );
			const bool spin = r_dxPaceSpin.GetBool();
			uint64 last = start;
			m_LatencySignals++;
			while( answered && m_LatencySignals > 0 )
			{
				last = Sys_Microseconds();
				answered = WaitFrameLatency( most, spin );
				m_LatencySignals -= answered ? 1 : 0;
			}
			if( answered )
			{
				if( Sys_Microseconds() - last >= 1000 )
				{
					m_PaceDid = FRAME_PACING_REFRESH;
				}
				if( !m_PaceLocked )
				{
					// one frame queued while the refresh is the clock. Lowered only now, with the queue empty and no signal
					// in the object ( lowering it took none on Windows 10 19044; here there is none to take )
					m_SwapChain->SetMaximumFrameLatency( 1 );
					m_PaceLocked = true;
					if( r_dxPaceReport.GetInteger() != 0 )
					{
						common->Printf( "pace: frame %d, the swap chain is locked to the refresh ( latency 1 ) after %.1f ms\n", idLib::frameNumber, ( Sys_Microseconds() - start ) * 0.001f );
					}
				}
				m_PaceFailed = 0;
			}
			else
			{
				// the lock is left alone for a second, then for two, four and so on up to a minute: a display path on
				// which this wait does not work is not asked every second, and the game runs on with synchronised
				// presents and its own clock
				m_PaceHold = 60 << Min( m_PaceFailed, 6 );
				m_PaceFailed++;
			}
		}
		if( !answered )
		{
			// DX12 pacing: the count starts again at the next present
			m_LatencyLost = true;
		}
		waited = Sys_Microseconds() - start;
	}

	// DX12 pacing: r_dxPaceReport
	if( r_dxPaceReport.GetInteger() != 0 )
	{
		paceReport_t& report = m_PaceReport;
		UINT last = 0;
		DXGI_FRAME_STATISTICS statistics = {};
		const bool known = m_SwapChain->GetLastPresentCount( &last ) == S_OK && m_SwapChain->GetFrameStatistics( &statistics ) == S_OK;
		const int notShown = known ? ( int )( last - statistics.PresentCount ) : 0;
		if( asked == FRAME_PACING_OFF )
		{
			report.asBefore++;
		}
		else if( m_PaceDid == FRAME_PACING_REFRESH )
		{
			report.byRefresh++;
		}
		else
		{
			report.timed++;
		}
		report.ranOut += answered ? 0 : 1;
		report.notShown += ( lock && notShown > 0 ) ? 1 : 0;
		report.longestWait = Max( report.longestWait, waited );
		if( r_dxPaceReport.GetInteger() == 2 )
		{
			common->Printf( "pace: frame %d asked %d lock %d interval %u hr 0x%08x signals %d waited %.2f ms did %d notShown %d refresh %u\n",
							idLib::frameNumber, ( int )asked, ( int )lock, syncInterval, ( unsigned int )presented, m_LatencySignals, waited * 0.001f, ( int )m_PaceDid, notShown, statistics.SyncRefreshCount );
		}
		const uint64 now = Sys_Microseconds();
		if( now - report.lastPrint >= 1000000 )
		{
			common->Printf( "pace: in the last second %d presents by refresh, %d timed, %d as before; %d waits ran out or presents refused, %d waits ended before their present was shown; longest wait %.2f ms; interval %u, latency %d\n",
							report.byRefresh, report.timed, report.asBefore, report.ranOut, report.notShown, report.longestWait * 0.001f, syncInterval, m_PaceLocked ? 1 : r_dxMaxFrameLatency.GetInteger() );
			report = {};
			report.lastPrint = now;
		}
	}

	if constexpr( NUM_FRAME_DATA > 2 )
	{
		OPTICK_CATEGORY( "DX12_Sync3", Optick::Category::Wait );

		// SRS - For triple buffering, sync on previous frame's command queue completion
		m_NvrhiDevice->waitEventQuery( m_FrameWaitQuery );
	}

	m_NvrhiDevice->resetEventQuery( m_FrameWaitQuery );
	m_NvrhiDevice->setEventQuery( m_FrameWaitQuery, nvrhi::CommandQueue::Graphics );

	if constexpr( NUM_FRAME_DATA < 3 )
	{
		OPTICK_CATEGORY( "DX12_Sync2", Optick::Category::Wait );

		// SRS - For double buffering, sync on current frame's command queue completion
		m_NvrhiDevice->waitEventQuery( m_FrameWaitQuery );
	}
}

DeviceManager* DeviceManager::CreateD3D12()
{
	return new DeviceManager_DX12();
}
