# one-off edit script for common_frame.cpp ( pacing: the tic rate before the pacing's word; the refresh clock with its remainder )
p = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo\framework\common_frame.cpp"
s = open(p, encoding="utf-8", newline="").read()
nl = "\r\n"
def rep(old, new, count=1):
    global s
    old = old.replace("\n", nl); new = new.replace("\n", nl)
    assert s.count(old) == count, (s.count(old), old[:80])
    s = s.replace(old, new)

latch = '''		// RB: slow down engine in background so it does not eat up so many resources along other 3D tools
		if( !com_activeApp.GetBool() && !IsServer() /* and not VR */ )
		{
			const float backgroundEngineHz = 15.0f;
			com_engineHz_denominator = 100LL * backgroundEngineHz;
			com_engineHz_latched = backgroundEngineHz;
		}
#if defined(USE_DOOMCLASSIC)
		else if( IsPlayingDoomClassic() )
		{
			com_engineHz_denominator = 100LL * DOOM_CLASSIC_HZ;
			com_engineHz_latched = DOOM_CLASSIC_HZ;
		}
#endif
		else
		{
			// allow com_engineHz to be changed between map loads
			com_engineHz_denominator = 100LL * com_engineHz.GetFloat();
			com_engineHz_latched = com_engineHz.GetFloat();
		}
		// RB end

'''
rep(latch, "")
rep('''		// DX12 pacing: this frame's own present ( the swap below, or com_drawEarly's PresentFrame ) may wait for the monitor's
''', '''		// DX12 pacing: the frame's tic rate is set here, before the pacing's word, and no longer after the swap: the present
		// takes its sync interval from it. Set after the swap, the first frame with the focus back still had the background's
		// 15 Hz, and that present was told to stay up for four refreshes ( in the log of every return of the focus ). Nothing
		// between the two places reads the rate: the game thread is idle, and the back end does not know it
''' + latch + '''		// DX12 pacing: this frame's own present ( the swap below, or com_drawEarly's PresentFrame ) may wait for the monitor's
''')

rep('''			// FRAME_PACING_REFRESH: the present waited for the refresh that showed the last frame. That refresh is the
			// clock: one tic for each tic's time since the last one, which is one unless a frame took more than its
			// refresh, and no wait here. The GPU gets the frame a millisecond or two after a refresh.
''', '''			// FRAME_PACING_REFRESH: the present waited for the refresh that showed the last frame. That refresh is the
			// clock: the present counts the refreshes since the last one, so many of them make a tic, and what does not
			// make a whole tic is kept for the next frame. One tic a frame unless a frame took more than its share, and
			// no wait here. The GPU gets the frame a millisecond or two after a refresh.
''')

rep('''			framePacing = renderSystem->GetFramePacing();
			framePacedLate = false;
			if( framePacing != FRAME_PACING_OFF )
			{
				static double nextTicTime = 0.0;		// microseconds: when the next tic is due on the loop's own clock
				static double ticsPaidTime = 0.0;		// microseconds: the real time that the tics run so far have used up
				static int ticClockFrame = -1;			// the last frame that used it
''', '''			int paceRefreshes = 0;
			int paceRefreshesPerTic = 0;
			framePacing = renderSystem->GetFramePacing( paceRefreshes, paceRefreshesPerTic );
			framePacedLate = false;
			if( framePacing != FRAME_PACING_OFF )
			{
				static double nextTicTime = 0.0;		// microseconds: when the next tic is due on the loop's own clock
				static double ticsPaidTime = 0.0;		// microseconds: the real time that the tics run so far have used up
				static int ticClockFrame = -1;			// the last frame that used it
				static int refreshClockFrame = -1;		// the last frame whose tics the refreshes counted
				static int refreshesOwed = 0;			// refreshes counted that have not made a whole tic yet
''')

rep('''					else if( framePacing == FRAME_PACING_REFRESH )
					{
						numGameFrames = idMath::ClampInt( 1, mostTics, ( int )( ( now - ( nextTicTime - ticTime ) ) / ticTime + 0.5 ) );
						nextTicTime = now + ticTime;
''', '''					else if( framePacing == FRAME_PACING_REFRESH && paceRefreshesPerTic > 0 )
					{
						if( refreshClockFrame == idLib::frameNumber - 1 )
						{
							// the refreshes are the clock. What they leave over is kept: rounded away frame by frame, as it
							// was at first, a monitor of 3 or 4 refreshes a tic lost a part of a tic with every late frame
							// and the game ran slow ( measured: 12.3 tics a second for 15 ), and one of 2 gained half a tic
							refreshesOwed += paceRefreshes;
							numGameFrames = refreshesOwed / paceRefreshesPerTic;
							refreshesOwed -= numGameFrames * paceRefreshesPerTic;
						}
						else
						{
							// the first frame on the refreshes' clock: what the loop's own clock says is due
							numGameFrames = ( int )( ( now - ( nextTicTime - ticTime ) ) / ticTime + 0.5 );
							refreshesOwed = 0;
						}
						refreshClockFrame = idLib::frameNumber;
						if( numGameFrames < 1 )
						{
							// a frame the monitor shows runs a tic. The count fell short: the one before took this refresh
							// already ( a wait that ended most of a refresh late ), or the monitor is faster than the present
							// was told; the guard below bounds what that adds
							numGameFrames = 1;
							refreshesOwed = 0;
						}
						else if( numGameFrames > mostTics )
						{
							// a long frame: the catch-up has an end, and nothing is owed after it
							numGameFrames = mostTics;
							refreshesOwed = 0;
						}
						nextTicTime = now + ticTime;
''')
open(p, "w", encoding="utf-8", newline="").write(s)
print("ok")
