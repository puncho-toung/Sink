"""edit_staticstart.py : the two static sets start small and grow by about their own size (item 6, static buffers).
r_staticArenaSplit 1, where a set cannot grow during a load, keeps the sizes it had."""
import io
R = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo\renderer"
def rd(p): return io.open(p, "r", encoding="latin-1", newline="").read()
def wr(p, s): io.open(p, "w", encoding="latin-1", newline="").write(s)
def sub(s, a, b, n=1):
    a = a.replace("\n", "\r\n"); b = b.replace("\n", "\r\n")
    assert s.count(a) == n, (s.count(a), a[:90])
    return s.replace(a, b)

p = R + r"\VertexCache.h"; s = rd(p)
s = sub(s, """	// used 13 MB there, so their set stays at the 124 MB this fork had
	const int STATIC_INDEX_MEMORY = 256 * 1024 * 1024;
""", """	// used 13 MB there, so their set stays at the 124 MB this fork had
	// Since the sets start small ( STATIC_SET_START_MB, below ) these two are the least a set is given at r_staticArenaSplit 1,
	// where a set cannot grow while a level loads ( BeginStaticLoad ); at split 0, the default, they are not used
	const int STATIC_INDEX_MEMORY = 256 * 1024 * 1024;
""")
s = sub(s, """	//puncho start - static index (2R R3.3): a static set starts at STATIC_INDEX_MEMORY or STATIC_VERTEX_MEMORY (at its cap when that
	// is smaller) and grows by copy in steps of STATIC_GROW_QUANTUM_MB up to its cap, the cvars r_staticIndexMB and
	// r_staticVertexMB. The largest cap leaves 1 MiB under 4 GiB: a set's byte size then fits the handle's 28 bits of
	// 16-byte units and the 32-bit buffer view sizes of D3D12
	const int STATIC_SET_MIN_MB = 8;
	const int STATIC_SET_MAX_MB = 4095;
	const int STATIC_GROW_QUANTUM_MB = 256;
""", """	//puncho start - static index (2R R3.3): a static set starts at STATIC_SET_START_MB (at its cap when that is smaller) and
	// grows by copy up to its cap, the cvars r_staticIndexMB and r_staticVertexMB. The largest cap leaves 1 MiB under
	// 4 GiB: a set's byte size then fits the handle's 28 bits of 16-byte units and the 32-bit buffer view sizes of D3D12.
	// The start was 256 MiB of indexes and 124 MiB of vertices, video memory held from the first frame for the 2.5 and
	// 6.1 MB a stock level puts there. A set now grows to what its level needs, by a step of about its own size
	// ( idVertexCache::StaticGrowTarget: the largest power of two the set holds, from STATIC_GROW_MIN_MB to
	// STATIC_GROW_QUANTUM_MB ), so a large level reaches its size in a few growths, each a copy on the GPU while the level
	// loads, and from 256 MiB on a set grows as it always did
	const int STATIC_SET_MIN_MB = 8;
	const int STATIC_SET_MAX_MB = 4095;
	const int STATIC_SET_START_MB = 16;
	const int STATIC_GROW_MIN_MB = 16;
	const int STATIC_GROW_QUANTUM_MB = 256;
""")
s = sub(s, """	compile_time_assert( ( STATIC_INDEX_MEMORY >> 20 ) >= STATIC_SET_MIN_MB && ( STATIC_VERTEX_MEMORY >> 20 ) >= STATIC_SET_MIN_MB );
	//puncho end
""", """	compile_time_assert( ( STATIC_INDEX_MEMORY >> 20 ) >= STATIC_SET_MIN_MB && ( STATIC_VERTEX_MEMORY >> 20 ) >= STATIC_SET_MIN_MB );
	compile_time_assert( STATIC_SET_START_MB >= STATIC_SET_MIN_MB && STATIC_SET_START_MB <= ( STATIC_INDEX_MEMORY >> 20 ) && STATIC_SET_START_MB <= ( STATIC_VERTEX_MEMORY >> 20 ) );
	compile_time_assert( STATIC_GROW_MIN_MB >= 1 && STATIC_GROW_MIN_MB <= STATIC_GROW_QUANTUM_MB );
	//puncho end
""")
s = sub(s, """	void			EnsureStaticRoom( cacheType_t type, int64 need, int bytes, int alignedBytes, nvrhi::ICommandList* commandList );
	bool			GrowStaticSet( cacheType_t type, int64 newBytes, nvrhi::ICommandList* callerList, bool demanded );
""", """	void			EnsureStaticRoom( cacheType_t type, int64 need, int bytes, int alignedBytes, nvrhi::ICommandList* commandList );
	int64			StaticGrowTarget( cacheType_t type, int64 need ) const;		// the size a set that must hold need bytes grows to
	bool			GrowStaticSet( cacheType_t type, int64 newBytes, nvrhi::ICommandList* callerList, bool demanded );
""")
wr(p, s)

p = R + r"\VertexCache.cpp"; s = rd(p)
s = sub(s, """//puncho start - static index (2R R3.3): the caps of the two static sets. A set starts at its old fixed size and grows by copy when a
// level needs more, up to its cap; it never shrinks while the process runs.""", """//puncho start - static index (2R R3.3): the caps of the two static sets. A set starts at STATIC_SET_START_MB and grows by copy when a
// level needs more, up to its cap; it never shrinks while the process runs.""")
s = sub(s, """	//puncho - static index (2R R3.3): a static set starts at its old fixed size, or at its cap when that is smaller, and grows from
	// there (GrowStaticSet). The sets are BU_STATIC only: a mapped set could not grow, its mapped base pointers would have
	// to move with the buffer (the BU_DYNAMIC variant that stood here under #else was dead code)
	const int64 staticVertexBytes = Min( ( int64 )StaticCapCvarMB( CACHE_VERTEX ) << 20, ( int64 )STATIC_VERTEX_MEMORY );
	const int64 staticIndexBytes = Min( ( int64 )StaticCapCvarMB( CACHE_INDEX ) << 20, ( int64 )STATIC_INDEX_MEMORY );
""", """	//puncho - static index (2R R3.3): a static set starts at STATIC_SET_START_MB, or at its cap when that is smaller, and grows from
	// there (GrowStaticSet). The sets are BU_STATIC only: a mapped set could not grow, its mapped base pointers would have
	// to move with the buffer (the BU_DYNAMIC variant that stood here under #else was dead code)
	const int64 staticVertexBytes = Min( ( int64 )StaticCapCvarMB( CACHE_VERTEX ) << 20, ( int64 )STATIC_SET_START_MB << 20 );
	const int64 staticIndexBytes = Min( ( int64 )StaticCapCvarMB( CACHE_INDEX ) << 20, ( int64 )STATIC_SET_START_MB << 20 );
""")
s = sub(s, """	staticPhase = "top-up";
	const int64 quantum = ( int64 )STATIC_GROW_QUANTUM_MB << 20;
	for( int type = CACHE_VERTEX; type <= CACHE_INDEX; type++ )
""", """	staticPhase = "top-up";
	for( int type = CACHE_VERTEX; type <= CACHE_INDEX; type++ )
""")
s = sub(s, """		GrowStaticSet( ( cacheType_t )type, Min( cap, ( need + quantum - 1 ) / quantum * quantum ), NULL, false );
""", """		GrowStaticSet( ( cacheType_t )type, StaticGrowTarget( ( cacheType_t )type, need ), NULL, false );
""")
s = sub(s, """shows; the line printed before it has every figure. Otherwise the set grows to the next multiple of 256 MiB that holds
the block, at most to its cap, and the caller goes on.""", """shows; the line printed before it has every figure. Otherwise the set grows to the next multiple of its step that holds
the block (StaticGrowTarget), at most to its cap, and the caller goes on.""")
s = sub(s, """	const int64 quantum = ( int64 )STATIC_GROW_QUANTUM_MB << 20;
	const int64 newBytes = Min( cap, ( need + quantum - 1 ) / quantum * quantum );
	if( !GrowStaticSet( type, newBytes, commandList, true ) )
""", """	const int64 newBytes = StaticGrowTarget( type, need );
	if( !GrowStaticSet( type, newBytes, commandList, true ) )
""")
s = sub(s, """/*
==============
idVertexCache::CountStaleHandle
""", """/*
==============
idVertexCache::StaticGrowTarget

The size a set grows to when it must hold need bytes: the next multiple of its step, at most its cap ( the callers have
refused a need over the cap ). The step is the largest power of two the set holds now, at least STATIC_GROW_MIN_MB and at
most STATIC_GROW_QUANTUM_MB: a set about doubles while it is small, so a level reaches its size in a few growths and no
set is left more than twice what was asked of it, and from 256 MiB on it grows by 256 MiB as it did before the sets
started small. Every step is a multiple of both alignments.
==============
*/
int64 idVertexCache::StaticGrowTarget( cacheType_t type, int64 need ) const
{
	const int64 size = StaticSizeBytes( type );
	const int64 most = ( int64 )STATIC_GROW_QUANTUM_MB << 20;
	int64 step = ( int64 )STATIC_GROW_MIN_MB << 20;
	while( step < most && step * 2 <= size )
	{
		step *= 2;
	}
	return Min( StaticCapBytes( type ), ( need + step - 1 ) / step * step );
}

/*
==============
idVertexCache::CountStaleHandle
""")
wr(p, s)
print("ok")
