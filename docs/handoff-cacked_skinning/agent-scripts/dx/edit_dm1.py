# one-off edit script for DeviceManager_DX12.cpp ( pacing: the refresh count, the developer test cvar )
p = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo\sys\DeviceManager_DX12.cpp"
s = open(p, encoding="utf-8", newline="").read()
nl = "\r\n" if "\r\n" in s else "\n"
def rep(old, new, count=1):
    global s
    old = old.replace("\n", nl); new = new.replace("\n", nl)
    assert s.count(old) == count, (s.count(old), old[:80])
    s = s.replace(old, new)

rep('''idCVar r_dxPaceReport( "r_dxPaceReport", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "DX12: 1 = prints once a second what the pacing did ( presents paced by the refresh, timed, waits that ran out, the longest wait ), 2 = a line for every present", 0, 2 );
''', '''idCVar r_dxPaceReport( "r_dxPaceReport", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "DX12: 1 = prints once a second what the pacing did ( presents paced by the refresh, timed, waits that ran out, the longest wait, the game tics run ), 2 = a line for every present", 0, 2 );
// DX12 pacing: the two branches no monitor here takes by itself, run by hand
idCVar r_dxPaceTest( "r_dxPaceTest", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "DX12, developer: 1 = the next wait of a locked present counts as run out, 2 = the next present of the frame loop counts as refused ( DXGI_STATUS_OCCLUDED ); goes back to 0 by itself. For testing that the pacing gets back in step after either", 0, 2 );
''')

rep('''	int                                         m_LatencySignals = 0;				// signals the frame latency object holds or will get: its allowance, plus presents, less answered waits
''', '''	int                                         m_LatencySignals = 0;				// signals the frame latency object holds or will get: its allowance, plus presents, less answered waits
	bool                                        m_PaceGridValid = false;			// the frame loop's last present ended a locked wait at a refresh: m_PaceGrid is that refresh
	double                                      m_PaceGrid = 0.0;					// microseconds: when the refresh was that ended the last locked wait, as the waits' ends tell it
	int                                         m_PaceRefreshes = 0;				// refreshes from the locked wait before to the last one
	int                                         m_PaceRefreshesPerTic = 0;			// the last locked present's sync interval: so many refreshes make a tic
''')

rep('''	framePacing_t GetFramePacing() override
	{
		m_PaceMost = FRAME_PACING_OFF;
		return m_PaceDid;
	}
''', '''	framePacing_t GetFramePacing( int& refreshes, int& refreshesPerTic ) override
	{
		if( m_PaceMost != FRAME_PACING_OFF )
		{
			// no present took the loop's word ( com_drawEarly's order in a frame that drew nothing ): the count of
			// refreshes starts again at the next one
			m_PaceGridValid = false;
		}
		m_PaceMost = FRAME_PACING_OFF;
		const bool byRefresh = ( m_PaceDid == FRAME_PACING_REFRESH );
		refreshes = byRefresh ? m_PaceRefreshes : 0;
		refreshesPerTic = byRefresh ? m_PaceRefreshesPerTic : 0;
		return m_PaceDid;
	}
''')
open(p, "w", encoding="utf-8", newline="").write(s)
print("ok", "CRLF" if nl == "\r\n" else "LF")
