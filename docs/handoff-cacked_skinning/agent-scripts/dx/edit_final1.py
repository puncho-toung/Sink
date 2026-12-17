"""edit_final1.py :
 - RenderBackend_NVRHI.cpp: the frame list's upload chunk on DX12 back to NVRHI's own ( the count showed nothing to fix );
 - PipelineCache.cpp: the keeper's warm-up makes its whole list before play ( no 3 s end ), and keeps the load screen and
   the session going while it does."""
import io
R = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo\renderer"
def rd(p): return io.open(p, "r", encoding="latin-1", newline="").read()
def wr(p, s): io.open(p, "w", encoding="latin-1", newline="").write(s)
def sub(s, a, b, n=1):
    a = a.replace("\n", "\r\n"); b = b.replace("\n", "\r\n")
    assert s.count(a) == n, (s.count(a), a[:90])
    return s.replace(a, b)

p = R + r"\NVRHI\RenderBackend_NVRHI.cpp"; s = rd(p)
s = sub(s, """			params.setUploadChunkSize( maxBufferSize );
		}
		else
		{
			// DX12: the frame's list had NVRHI's own upload chunk of 64 KiB: the frame's constants ( about half a megabyte )
			// went through eight of them, and every texture written in play that was larger got a buffer of its own. A
			// megabyte holds a frame's constants in one
			params.setUploadChunkSize( 1024 * 1024 );
		}
		commandList = deviceManager->GetDevice()->createCommandList( params );
""", """			params.setUploadChunkSize( maxBufferSize );
		}
		commandList = deviceManager->GetDevice()->createCommandList( params );
""")
wr(p, s)

p = R + r"\PipelineCache.cpp"; s = rd(p)
s = sub(s, """	int made = 0;
	int passedOver = 0;
	bool outOfTime = false;
	{
		idScopedCriticalSection lock( keeper.mutex );
		for( int i = 0; i < keeper.parts[KEPT_SHADER].Num(); i++ )
		{
			keptPart_t& part = keeper.parts[KEPT_SHADER][i];
			part.stale = part.stale && !part.object;
		}
""", """	int made = 0;
	int passedOver = 0;
	{
		idScopedCriticalSection lock( keeper.mutex );
		for( int i = 0; i < keeper.parts[KEPT_SHADER].Num(); i++ )
		{
			keptPart_t& part = keeper.parts[KEPT_SHADER][i];
			part.stale = part.stale && !part.object;
		}
""")
s = sub(s, """		idList<keeperFramebuffer_t> framebuffers;
		// the pipelines asked for most lately first: the time has an end
		for( int age = 0; age <= 10 && !outOfTime; age++ )
		{
			for( int i = 0; i < keeper.pipelines.Num() && !outOfTime; i++ )
			{
""", """		// Every pipeline of the list is made here, however long the driver takes: with the driver's own cache empty ( a
		// new driver, a new exe ) that is seconds, and what a time limit left over was made at its first draw instead, the
		// wait this list is kept to prevent ( measured with a 3 s limit: 19 pipelines left for play, 355 ms of waits in
		// draws, 259 ms in one frame ). The list is bounded: a pipeline no run has asked for in ten runs leaves it.
		// The pipelines asked for most lately first
		idList<keeperFramebuffer_t> framebuffers;
		for( int age = 0; age <= 10; age++ )
		{
			for( int i = 0; i < keeper.pipelines.Num(); i++ )
			{
""")
s = sub(s, """				if( p.object )
				{
					made++;
				}
				else
				{
					p.refused = true;		// not asked of the device again in this run
					passedOver++;
				}
				outOfTime = ( Sys_Microseconds() - start > 3000000 );	// the driver's own cache is cold: the rest at their first draws
			}
		}
	}
	DefaultMessageCallback::GetInstance().EndSoftErrors();
	warmingUp = false;

	if( made > 0 || passedOver > 0 )
	{
		common->Printf( "pipelines: the keeper made %d before play in %d ms, %d of its list passed over%s\\n", made, ( int )( ( Sys_Microseconds() - start ) / 1000 ), passedOver, outOfTime ? ", out of time" : "" );
	}
}
""", """				if( p.object )
				{
					made++;
				}
				else
				{
					p.refused = true;		// not asked of the device again in this run
					passedOver++;
				}

				// The load screen and the session, as every long loop of a level load keeps them going ( it does nothing
				// outside a level load, and by itself no more than every 50 ms ). Its frames ask the device for what
				// they draw with, so the lock is open and the device's errors are fatal again for that call, and the
				// lists may have grown when it comes back: nothing of an entry is held across it ( p is not used again )
				keeper.mutex.Unlock();
				DefaultMessageCallback::GetInstance().EndSoftErrors();
				common->UpdateLevelLoadPacifier();
				DefaultMessageCallback::GetInstance().BeginSoftErrors();
				keeper.mutex.Lock();
			}
		}
	}
	DefaultMessageCallback::GetInstance().EndSoftErrors();
	warmingUp = false;

	if( made > 0 || passedOver > 0 )
	{
		common->Printf( "pipelines: the keeper made %d before play in %d ms, %d of its list passed over\\n", made, ( int )( ( Sys_Microseconds() - start ) / 1000 ), passedOver );
	}
}
""")
wr(p, s)
print("ok")
