"""edit_bindingstats.py : BindingCache keeps what its sets cost to make (count and time, the most in one frame); listBindingSets prints it."""
import io
R = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo\renderer"
def rd(p): return io.open(p, "r", encoding="latin-1", newline="").read()
def wr(p, s): io.open(p, "w", encoding="latin-1", newline="").write(s)
def sub(s, a, b, n=1):
    a = a.replace("\n", "\r\n"); b = b.replace("\n", "\r\n")
    assert s.count(a) == n, (s.count(a), a[:80])
    return s.replace(a, b)

p = R + r"\BindingCache.h"; s = rd(p)
s = sub(s, """	void                    EndFrame();
	void                    GetStats( int& numSets, int& numBuckets, int& made, int& dropped ) const;
""", """	void                    EndFrame();
	void                    GetStats( int& numSets, int& numBuckets, int& made, int& dropped ) const;
	// listBindingSets: what the sets cost to make since the cache was cleared, and the most made in one frame since the last print
	// ( which starts that count again ): the cost of a view that asks for sets the cache has let go
	void                    PrintCost( const char* name );
""")
s = sub(s, """	int								numMade;		// since Clear, for skinCensus
	int								numDropped;
};
""", """	int								numMade;		// since Clear, for skinCensus
	int								numDropped;
	int64							usMade;			// microseconds in the device's createBindingSet, since Clear
	int								frameMade;		// made in the frame that is running, and their microseconds
	int64							frameUs;
	int								mostMade;		// the most made in one frame since the last PrintCost, its microseconds and its frame
	int64							mostUs;
	int								mostFrame;
};
""")
wr(p, s)

p = R + r"\BindingCache.cpp"; s = rd(p)
s = sub(s, """	, numMade( 0 )
	, numDropped( 0 )
{
""", """	, numMade( 0 )
	, numDropped( 0 )
	, usMade( 0 )
	, frameMade( 0 )
	, frameUs( 0 )
	, mostMade( 0 )
	, mostUs( 0 )
	, mostFrame( 0 )
{
""")
s = sub(s, """		nvrhi::BindingSetHandle created = device->createBindingSet( desc, layout );
		if( !created )
		{
			return nullptr;
		}

		mutex.Lock();
""", """		const uint64 createStart = Sys_Microseconds();
		nvrhi::BindingSetHandle created = device->createBindingSet( desc, layout );
		const int64 createUs = ( int64 )( Sys_Microseconds() - createStart );
		if( !created )
		{
			return nullptr;
		}

		mutex.Lock();

		usMade += createUs;
		frameMade++;
		frameUs += createUs;
""")
s = sub(s, """	sweep = 0;
	numMade = 0;
	numDropped = 0;
	mutex.Unlock();
}
""", """	sweep = 0;
	numMade = 0;
	numDropped = 0;
	usMade = 0;
	frameMade = 0;
	frameUs = 0;
	mostMade = 0;
	mostUs = 0;
	mostFrame = 0;
	mutex.Unlock();
}
""")
s = sub(s, """	mutex.Lock();
	frame++;
	for( int i = 0; i < BINDING_SET_SWEEP && bindingSets.Num() > 0; i++ )
""", """	mutex.Lock();
	if( frameMade > mostMade )
	{
		mostMade = frameMade;
		mostUs = frameUs;
		mostFrame = frame;
	}
	frameMade = 0;
	frameUs = 0;
	frame++;
	for( int i = 0; i < BINDING_SET_SWEEP && bindingSets.Num() > 0; i++ )
""")
s = sub(s, """void SamplerCache::Init( nvrhi::IDevice* _device )
{
	device = _device;
}
""", """/*
========================
BindingCache::PrintCost

The frame counted is the cache's own ( one a back-end frame ). The most made in one frame starts again here, so two calls
bracket a stretch of play.
========================
*/
void BindingCache::PrintCost( const char* name )
{
	mutex.Lock();
	const int held = bindingSets.Num();
	const int made = numMade;
	const int dropped = numDropped;
	const int64 us = usMade;
	const int most = mostMade;
	const int64 mostMicroseconds = mostUs;
	const int framesAgo = frame - mostFrame;
	mostMade = 0;
	mostUs = 0;
	mostFrame = frame;
	mutex.Unlock();

	common->Printf( "binding sets ( %s ): %d held, %d made in %.2f ms and %d let go since the cache was cleared ( kept %d frames unused )\\n",
					name, held, made, us * 0.001f, dropped, BINDING_SET_KEEP_FRAMES );
	common->Printf( "binding sets ( %s ): the most made in one frame since the last print: %d in %.2f ms, %d frames ago\\n",
					name, most, mostMicroseconds * 0.001f, framesAgo );
}

void SamplerCache::Init( nvrhi::IDevice* _device )
{
	device = _device;
}
""")
wr(p, s)
print("ok")
