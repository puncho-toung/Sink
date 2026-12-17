"""edit_small2.py : two faults seen in the second read, outside the pacing fix:
 - sys\\DeviceManager.cpp: NVRHI's message text was the format string of Printf and Warning;
 - sys\\win32\\win_input.cpp: the joystick thread kept the microsecond clock in an int."""
import io
def rd(p): return io.open(p, "r", encoding="latin-1", newline="").read()
def wr(p, s): io.open(p, "w", encoding="latin-1", newline="").write(s)
def sub(s, a, b, n=1):
    a = a.replace("\n", "\r\n"); b = b.replace("\n", "\r\n")
    assert s.count(a) == n, (s.count(a), a[:80])
    return s.replace(a, b)
p = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo\sys\DeviceManager.cpp"; s = rd(p)
s = sub(s, """		case nvrhi::MessageSeverity::Info:
			common->Printf( messageText );
			break;
		case nvrhi::MessageSeverity::Warning:
			common->Warning( messageText );
			break;
""", """		// the text is NVRHI's and holds the names of the game's own resources: never a format string ( a '%' in it read
		// arguments that were not passed )
		case nvrhi::MessageSeverity::Info:
			common->Printf( "%s", messageText );
			break;
		case nvrhi::MessageSeverity::Warning:
			common->Warning( "%s", messageText );
			break;
""")
wr(p, s)
p = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo\sys\win32\win_input.cpp"; s = rd(p)
s = sub(s, """	static int prevTime = 0;
	static uint64 nextCheck[MAX_JOYSTICKS] = { 0 };
	const uint64 waitTime = 5000000; // poll every 5 seconds to see if a controller was connected
	while( 1 )
	{
		// hopefully we see close to 4000 usec each loop
		int	now = Sys_Microseconds();
		int	delta;
		if( prevTime == 0 )
		{
			delta = 4000;
		}
		else
		{
			delta = now - prevTime;
		}
		prevTime = now;
""", """	// the clock counts microseconds since the PC started and is kept whole: as an int it changed sign every 35.8 minutes,
	// and after each change back to positive a slot without a controller was not asked again until the next change ( its
	// nextCheck had been set from a negative time, 2^64 - x as a uint64 ): a controller plugged in then was not seen for
	// up to 35.8 minutes
	static uint64 prevTime = 0;
	static uint64 nextCheck[MAX_JOYSTICKS] = { 0 };
	const uint64 waitTime = 5000000; // poll every 5 seconds to see if a controller was connected
	while( 1 )
	{
		// hopefully we see close to 4000 usec each loop
		const uint64 now = Sys_Microseconds();
		int	delta;
		if( prevTime == 0 )
		{
			delta = 4000;
		}
		else
		{
			delta = ( int )( now - prevTime );
		}
		prevTime = now;
""")
wr(p, s)
print("ok")
