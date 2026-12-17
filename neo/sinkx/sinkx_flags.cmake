# Shared FP discipline for SinkX static library and external SinkX test executables.
# Ensures strict SSE2 IEEE-754 arithmetic with zero FMA contraction, associative math,
# or reciprocal estimates, matching M1-0 / SXR-2. Kept PRIVATE on sinkx so host targets
# (e.g. RBDoom3BFG PCH) are unaffected.

if( NOT TARGET sinkx_fp )
	add_library( sinkx_fp INTERFACE )
	if( MSVC )
		target_compile_options( sinkx_fp INTERFACE /fp:precise )
	else()
		target_compile_options( sinkx_fp INTERFACE
			-O2
			-march=x86-64
			-msse
			-msse2
			-mfpmath=sse
			-ffp-contract=off
			-fno-fast-math
			-fno-math-errno
			-fno-trapping-math
			-fno-associative-math
			-frounding-math
		)
	endif()
endif()
