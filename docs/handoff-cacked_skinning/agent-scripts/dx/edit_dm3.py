# one-off edit script: the device-removal test command and the window procedure print ( DeviceManager_DX12.cpp ),
# the display frequency read again when the monitor or its mode changes ( win_glimp.cpp, win_wndproc.cpp, win_local.h )
import re
nl = "\r\n"
def edit(p, pairs):
    s = open(p, encoding="utf-8", newline="").read()
    for old, new in pairs:
        old = old.replace("\n", nl); new = new.replace("\n", nl)
        assert s.count(old) == 1, (p, s.count(old), old[:80])
        s = s.replace(old, new)
    open(p, "w", encoding="utf-8", newline="").write(s)

N = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo"
edit(N + r"\sys\DeviceManager_DX12.cpp", [
('''	bool WaitFrameLatency( const DWORD milliseconds, const bool spin );	// DX12 pacing
''', '''public:
	void TestRemoveDevice();												// DX12, developer
private:
	bool WaitFrameLatency( const DWORD milliseconds, const bool spin );	// DX12 pacing
'''),
('''std::wstring StrToWS( const std::string& str )
{''', '''/*
=============
DX12_PrintWindowProcedure

DX12, developer: which module the window's procedure is in. DXGI answers Alt+Enter by itself when it watches a window's
messages, and it watches them by putting a procedure of its own before the window's
=============
*/
static void DX12_PrintWindowProcedure( HWND hWnd, const char* when )
{
	const LONG_PTR procedure = GetWindowLongPtr( hWnd, GWLP_WNDPROC );
	HMODULE module = NULL;
	char name[MAX_PATH] = "an unknown module";
	if( GetModuleHandleExA( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, ( LPCSTR )procedure, &module ) )
	{
		GetModuleFileNameA( module, name, sizeof( name ) );
	}
	common->DPrintf( "DX12: the window's procedure %s is at %p in %s\\n", when, ( void* )procedure, name );
}

/*
=============
DeviceManager_DX12::TestRemoveDevice, DX12_TestRemoveDevice_f

DX12, developer: the device is taken away as a driver's reset or update takes it ( ID3D12Device5::RemoveDevice: every
call after it fails, and Present answers DXGI_ERROR_DEVICE_REMOVED ), to see how the engine ends
=============
*/
void DeviceManager_DX12::TestRemoveDevice()
{
	RefCountPtr<ID3D12Device5> device5;
	if( m_Device12 == NULL || FAILED( m_Device12->QueryInterface( IID_PPV_ARGS( &device5 ) ) ) )
	{
		common->Printf( "dxTestRemoveDevice: this Windows has no ID3D12Device5\\n" );
		return;
	}
	common->Printf( "dxTestRemoveDevice: the device is removed at frame %d\\n", idLib::frameNumber );
	device5->RemoveDevice();
}

extern DeviceManager* deviceManager;

static void DX12_TestRemoveDevice_f( const idCmdArgs& args )
{
	if( deviceManager != NULL && deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::D3D12 )
	{
		static_cast<DeviceManager_DX12*>( deviceManager )->TestRemoveDevice();
	}
}

std::wstring StrToWS( const std::string& str )
{'''),
('''	RefCountPtr<IDXGISwapChain1> pSwapChain1;
	hr = pDxgiFactory->CreateSwapChainForHwnd( m_GraphicsQueue, ( HWND )windowHandle, &m_SwapChainDesc, &m_FullScreenDesc, nullptr, &pSwapChain1 );
	HR_RETURN( hr );
''', '''	DX12_PrintWindowProcedure( ( HWND )windowHandle, "before the swap chain is made" );
	RefCountPtr<IDXGISwapChain1> pSwapChain1;
	hr = pDxgiFactory->CreateSwapChainForHwnd( m_GraphicsQueue, ( HWND )windowHandle, &m_SwapChainDesc, &m_FullScreenDesc, nullptr, &pSwapChain1 );
	HR_RETURN( hr );
	DX12_PrintWindowProcedure( ( HWND )windowHandle, "after the swap chain is made" );
	cmdSystem->AddCommand( "dxTestRemoveDevice", DX12_TestRemoveDevice_f, CMD_FL_RENDERER | CMD_FL_CHEAT, "DX12, developer: removes the graphics device as a driver's reset does; the game ends with the reason" );
'''),
])

edit(N + r"\sys\win32\win_glimp.cpp", [
('''/*
===================
GLimp_Init

This is the platform specific OpenGL initialization function.''', '''/*
===================
GLimp_UpdateDisplayFrequency

DX12 pacing: glConfig.displayFrequency was read when the window was made and at vid_restart only. A window dragged to
another monitor, or a monitor whose rate was changed under the game, left the old one in it, and the paced present took its
sync interval from that: on a slower monitor two refreshes a frame where one was due ( half the pictures ), on a faster
one a wait that ends more than once a tic ( which the frame loop's guard bounds ). The window procedure calls this when
the display mode changes and when the window comes to be on another monitor. The number is also what the frame rate
row of the HUD takes for its cap, on Vulkan too
===================
*/
void GLimp_UpdateDisplayFrequency()
{
	if( win32.hWnd == NULL )
	{
		return;
	}
	glimpParms_t parms = {};
	parms.displayHz = glConfig.displayFrequency;		// kept where the monitor does not answer
	const int displayFrequency = GetDisplayFrequency( parms );
	if( displayFrequency != glConfig.displayFrequency )
	{
		common->Printf( "The monitor's refresh rate is %d Hz ( was %d )\\n", displayFrequency, glConfig.displayFrequency );
		glConfig.displayFrequency = displayFrequency;
	}
}

/*
===================
GLimp_Init

This is the platform specific OpenGL initialization function.'''),
])

edit(N + r"\sys\win32\win_wndproc.cpp", [
('''extern DeviceManager* deviceManager;

/*
====================
MainWndProc
''', '''extern DeviceManager* deviceManager;
void GLimp_UpdateDisplayFrequency();		// DX12 pacing ( win_glimp.cpp )

/*
====================
MainWndProc
'''),
('''						// SRS - Inform ImGui that the window size has changed
						ImGuiHook::NotifyDisplaySizeChanged( glConfig.nativeScreenWidth, glConfig.nativeScreenHeight );
					}
				}
			}
			break;
''', '''						// SRS - Inform ImGui that the window size has changed
						ImGuiHook::NotifyDisplaySizeChanged( glConfig.nativeScreenWidth, glConfig.nativeScreenHeight );
					}
				}

				// DX12 pacing: the window is on another monitor now: its refresh rate is the pacing's
				static HMONITOR lastMonitor = NULL;
				const HMONITOR monitor = MonitorFromWindow( hWnd, MONITOR_DEFAULTTOPRIMARY );
				if( monitor != lastMonitor )
				{
					lastMonitor = monitor;
					GLimp_UpdateDisplayFrequency();
				}
			}
			break;
		case WM_DISPLAYCHANGE:
			// DX12 pacing: the monitor's mode changed under the game
			if( renderSystem->IsInitialized() && win32.hDC != NULL )
			{
				GLimp_UpdateDisplayFrequency();
			}
			break;
'''),
])
print("ok")
