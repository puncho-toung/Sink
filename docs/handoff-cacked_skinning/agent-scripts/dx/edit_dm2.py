# one-off edit script for DeviceManager_DX12.cpp ( pacing: the refresh count in Present, the test cvar, a failed present )
p = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo\sys\DeviceManager_DX12.cpp"
s = open(p, encoding="utf-8", newline="").read()
nl = "\r\n"
def rep(old, new, count=1):
    global s
    old = old.replace("\n", nl); new = new.replace("\n", nl)
    assert s.count(old) == count, (s.count(old), old[:80])
    s = s.replace(old, new)

rep('''	const HRESULT presented = m_SwapChain->Present( syncInterval, presentFlags );

	uint64 waited = 0;
''', '''	HRESULT presented = m_SwapChain->Present( syncInterval, presentFlags );
	if( r_dxPaceTest.GetInteger() == 2 && asked != FRAME_PACING_OFF )
	{
		// DX12 pacing ( r_dxPaceTest ): the present was made and will be shown; the pacing is told it was refused
		presented = DXGI_STATUS_OCCLUDED;
		r_dxPaceTest.SetInteger( 0 );
	}
	if( FAILED( presented ) )
	{
		PresentFailed( presented );
	}

	uint64 waited = 0;
''')

rep('''				last = Sys_Microseconds();
				answered = WaitFrameLatency( most, spin );
				m_LatencySignals -= answered ? 1 : 0;
			}
			if( answered )
			{
				if( Sys_Microseconds() - last >= 1000 )
				{
					m_PaceDid = FRAME_PACING_REFRESH;
				}
''', '''				last = Sys_Microseconds();
				if( r_dxPaceTest.GetInteger() == 1 )
				{
					// DX12 pacing ( r_dxPaceTest ): this wait counts as run out; its signal comes all the same
					answered = false;
					r_dxPaceTest.SetInteger( 0 );
					break;
				}
				answered = WaitFrameLatency( most, spin );
				m_LatencySignals -= answered ? 1 : 0;
			}
			if( answered )
			{
				if( Sys_Microseconds() - last >= 1000 )
				{
					m_PaceDid = FRAME_PACING_REFRESH;

					// DX12 pacing: how many refreshes this wait ended after the last locked one: the frame loop's clock. A
					// wait ends at a refresh or some time after it ( the thread is woken late about once a second, by up to
					// 10 ms: measured ), never before. So the refreshes are counted on a grid that follows the earliest ends,
					// one refresh being the tic's time through the sync interval, and an end up to three quarters of a
					// refresh late still counts for its own refresh. Counted from the end before, as it was first, an end
					// more than half a tic late made two tics of one refresh and none was ever taken back; and the tics
					// were rounded frame by frame, so that at 3 or 4 refreshes a tic every late frame lost a part of one
					// ( 12.3 tics a second where 15 were due: measured with com_engineHz 15 on the 60 Hz monitor )
					const double wake = ( double )Sys_Microseconds();
					const double refreshTime = 1000000.0 / ( ( double )com_engineHz_latched * syncInterval );
					int refreshes = ( int )syncInterval;
					if( m_PaceGridValid )
					{
						refreshes = ( int )idMath::Floor( ( float )Min( ( wake - m_PaceGrid ) / refreshTime + 0.25, 1048576.0 ) );
					}
					else
					{
						m_PaceGrid = wake - refreshes * refreshTime;
					}
					m_PaceGrid += refreshes * refreshTime;
					// an end before the grid's refresh: the grid was late. One after it: this end was late, or the monitor's
					// refresh is a little longer than the tic's share ( 59.94 Hz ): the grid follows slowly
					const double late = wake - m_PaceGrid;
					m_PaceGrid += ( late < 0.0 ) ? late : late * 0.125;
					m_PaceGridValid = true;
					m_PaceRefreshes = refreshes;
					m_PaceRefreshesPerTic = ( int )syncInterval;
				}
''')

rep('''		if( !answered )
		{
			// DX12 pacing: the count starts again at the next present
			m_LatencyLost = true;
		}
		waited = Sys_Microseconds() - start;
	}
''', '''		if( !answered )
		{
			// DX12 pacing: the count starts again at the next present
			m_LatencyLost = true;
		}
		waited = Sys_Microseconds() - start;
	}
	if( asked == FRAME_PACING_OFF || m_PaceDid != FRAME_PACING_REFRESH )
	{
		// DX12 pacing: no locked wait ended at a refresh here: the count of refreshes starts again at the next that does
		m_PaceGridValid = false;
	}
''')

rep('''refresh %u shown %u at %u last %u gameFrame %d us %llu fse %d\\n",''', '''refresh %u shown %u at %u last %u gameFrame %d us %llu fse %d n %d\\n",''')
rep('''statistics.PresentCount, statistics.PresentRefreshCount, last, commonLocal.GetGameFrame(), ( unsigned long long )now, ( int )fullScreenState );''',
    '''statistics.PresentCount, statistics.PresentRefreshCount, last, commonLocal.GetGameFrame(), ( unsigned long long )now, ( int )fullScreenState,
							( m_PaceDid == FRAME_PACING_REFRESH && asked != FRAME_PACING_OFF ) ? m_PaceRefreshes : -1 );''')

rep('''	bool WaitFrameLatency( const DWORD milliseconds, const bool spin );	// DX12 pacing
''', '''	bool WaitFrameLatency( const DWORD milliseconds, const bool spin );	// DX12 pacing
	void PresentFailed( const HRESULT presented );						// DX12
''')

rep('''/*
=============
DeviceManager_DX12::Present

DX12 pacing ( 2026-12-16 ).''', '''/*
=============
DeviceManager_DX12::PresentFailed

DX12: a present that failed. Its result was thrown away: a removed device ended the game a frame later with NVRHI's
"Device Removed!" and no reason, and any other failure showed a still picture with nothing in the log.

A removed or reset device ( a driver update while the game runs, a GPU that hung, an adapter taken away ) cannot be drawn
with again, and nothing in the engine makes a device a second time: every image, buffer and pipeline would have to be
made again on the new one. So the game ends here, with the reason Windows gives. Any other failure is named once a
second, and the frame loop keeps its own clock ( Present )
=============
*/
void DeviceManager_DX12::PresentFailed( const HRESULT presented )
{
	const HRESULT reason = m_Device12->GetDeviceRemovedReason();
	if( reason != S_OK || presented == DXGI_ERROR_DEVICE_REMOVED || presented == DXGI_ERROR_DEVICE_RESET || presented == DXGI_ERROR_DEVICE_HUNG || presented == DXGI_ERROR_DRIVER_INTERNAL_ERROR )
	{
		const char* text = "no reason given";
		switch( reason )
		{
			case DXGI_ERROR_DEVICE_HUNG:
				text = "DXGI_ERROR_DEVICE_HUNG: the device took too long over the commands it was sent";
				break;
			case DXGI_ERROR_DEVICE_REMOVED:
				text = "DXGI_ERROR_DEVICE_REMOVED: the adapter was taken away, or its driver was updated or stopped";
				break;
			case DXGI_ERROR_DEVICE_RESET:
				text = "DXGI_ERROR_DEVICE_RESET: the device was reset, by a fault of this or of another program";
				break;
			case DXGI_ERROR_DRIVER_INTERNAL_ERROR:
				text = "DXGI_ERROR_DRIVER_INTERNAL_ERROR: the driver failed";
				break;
			case DXGI_ERROR_INVALID_CALL:
				text = "DXGI_ERROR_INVALID_CALL: the device was sent a call it refuses";
				break;
			case E_OUTOFMEMORY:
				text = "E_OUTOFMEMORY: the device ran out of memory";
				break;
		}
		common->FatalError( "The graphics device was removed ( Present 0x%08x, reason 0x%08x, %s ). The game cannot draw any more and must be started again.",
							( unsigned int )presented, ( unsigned int )reason, text );
	}

	static uint64 lastWarning = 0;
	const uint64 now = Sys_Microseconds();
	if( lastWarning == 0 || now - lastWarning >= 1000000 )
	{
		lastWarning = now;
		common->Warning( "DX12: Present failed with 0x%08x ( frame %d ): the picture is not shown", ( unsigned int )presented, idLib::frameNumber );
	}
}

/*
=============
DeviceManager_DX12::Present

DX12 pacing ( 2026-12-16 ).''')
open(p, "w", encoding="utf-8", newline="").write(s)
print("ok")
