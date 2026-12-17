# one-off: the heat haze flag, R_SlowCreate's threshold, showAge's second column
nl = "\r\n"
N = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo"
def edit(p, pairs):
    s = open(N + p, encoding="latin-1", newline="").read()
    assert "\r\n" in s, p
    for old, new in pairs:
        old = old.replace("\n", nl); new = new.replace("\n", nl)
        assert s.count(old) == 1, (p, s.count(old), old[:90])
        s = s.replace(old, new)
    open(N + p, "w", encoding="latin-1", newline="").write(s)

edit(r"\renderer\RenderProgs.h", [
('''			builtin( true ),
			usesJoints( false ),
			vertexLayout( LAYOUT_UNKNOWN ),
			bindingLayoutType( BINDING_LAYOUT_DEFAULT ),
			inputLayout( nullptr ),
			bindingLayouts()
		{
		}

		idStr						name;
		int							vertexShaderIndex;
		int							fragmentShaderIndex;
		int							computeShaderIndex;
		bool						builtin;
		bool						usesJoints;
''', '''			builtin( true ),
			usesJoints( false ),
			builtInHeatHaze( false ),
			vertexLayout( LAYOUT_UNKNOWN ),
			bindingLayoutType( BINDING_LAYOUT_DEFAULT ),
			inputLayout( nullptr ),
			bindingLayouts()
		{
		}

		idStr						name;
		int							vertexShaderIndex;
		int							fragmentShaderIndex;
		int							computeShaderIndex;
		bool						builtin;
		bool						usesJoints;
		bool						builtInHeatHaze;	// its pixel shader is one of the three heat haze files: set by LoadProgram ( idRenderBackend::CurrentProgramIsBuiltInHeatHaze )
'''),
])

edit(r"\renderer\NVRHI\RenderProgs_NVRHI.cpp", [
('''	renderProg_t& prog = renderProgs[programIndex];
	prog.fragmentShaderIndex = fragmentShaderIndex;
	prog.vertexShaderIndex = vertexShaderIndex;
''', '''	renderProg_t& prog = renderProgs[programIndex];
	prog.fragmentShaderIndex = fragmentShaderIndex;
	prog.vertexShaderIndex = vertexShaderIndex;
	// asked for at every post-process stage's draw while particles distort ( CurrentProgramIsBuiltInHeatHaze ), where it
	// was three string compares each time: decided here, once for each program
	prog.builtInHeatHaze = false;
	if( fragmentShaderIndex >= 0 && fragmentShaderIndex < shaders.Num() )
	{
		const idStr& name = shaders[fragmentShaderIndex].name;
		prog.builtInHeatHaze = name.Icmp( "heathaze" ) == 0 || name.Icmp( "heatHazeWithMask" ) == 0 || name.Icmp( "heatHazeWithMaskAndVertex" ) == 0;
	}
'''),
])

edit(r"\renderer\RenderBackend.cpp", [
('''	const int fragIdx = renderProgManager.renderProgs[renderProgManager.currentIndex].fragmentShaderIndex;
	if( fragIdx < 0 || fragIdx >= renderProgManager.shaders.Num() )
	{
		return false;
	}
	const idStr& name = renderProgManager.shaders[fragIdx].name;
	return name.Icmp( "heathaze" ) == 0 || name.Icmp( "heatHazeWithMask" ) == 0 || name.Icmp( "heatHazeWithMaskAndVertex" ) == 0;
}''', '''	// by the pixel shader's file name, compared once when the program was loaded ( idRenderProgManager::LoadProgram )
#if defined( _DEBUG )
	{
		const int fragIdx = renderProgManager.renderProgs[renderProgManager.currentIndex].fragmentShaderIndex;
		bool byName = false;
		if( fragIdx >= 0 && fragIdx < renderProgManager.shaders.Num() )
		{
			const idStr& name = renderProgManager.shaders[fragIdx].name;
			byName = name.Icmp( "heathaze" ) == 0 || name.Icmp( "heatHazeWithMask" ) == 0 || name.Icmp( "heatHazeWithMaskAndVertex" ) == 0;
		}
		assert( byName == renderProgManager.renderProgs[renderProgManager.currentIndex].builtInHeatHaze );
	}
#endif
	return renderProgManager.renderProgs[renderProgManager.currentIndex].builtInHeatHaze;
}'''),
])

edit(r"\renderer\PipelineCache.cpp", [
('''	milliseconds = ( Sys_Microseconds() - startMicroSec ) * 0.001f;
	return milliseconds > 2.0f && tr.frameCount > tr.levelReadyFrame + 2;''', '''	milliseconds = ( Sys_Microseconds() - startMicroSec ) * 0.001f;
	// half a millisecond: a frame has about 14 ms from its refresh to the next for the CPU's and the GPU's work together,
	// and a wait of a millisecond or two, which the 2 ms this was did not name, makes a frame that was near the end late
	return milliseconds > 0.5f && tr.frameCount > tr.levelReadyFrame + 2;'''),
])
edit(r"\renderer\PipelineCache.h", [
('''// With developer 1 a pipeline or an image whose making held up a frame of play is named: true where more than 2 ms went by since
// the start and the level's first frames, whose hitch the load hides, are over''', '''// With developer 1 a pipeline or an image whose making held up a frame of play is named: true where more than half a millisecond
// went by since the start and the level's first frames, whose hitch the load hides, are over'''),
])

edit(r"\framework\common_frame.cpp", [
('''// the age of the input in the picture: from the start of the tic that a frame draws to the end of its Present
static uint64 drawnListGameStart;		// of the list the back end drew last; 0 once it was shown
static int64 showAge;
''', '''// the age of the input in the picture: from the start of the tic that a frame draws to the end of its Present.
// The end of a present is the picture only where the present waits for it: on D3D12, paced by the refresh, the wait in
// the present ends at the refresh that shows the frame, and showAgeToPicture says so in the CSV ( 1 ). In every other case
// ( Vulkan, r_swapInterval 0, a refresh rate that is no multiple of the tic rate ) the present returns before the GPU
// has drawn the frame, and the picture comes later by what this number does not hold
static uint64 drawnListGameStart;		// of the list the back end drew last; 0 once it was shown
static int64 showAge;
static bool showAgeToPicture;
'''),
('''			mapRowsFile->Printf( ",usShowAge" );
''', '''			mapRowsFile->Printf( ",usShowAge,showAgeToPicture" );
'''),
('''	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%lld", ( long long )showAge );
''', '''	length += idStr::snPrintf( row + length, sizeof( row ) - length, ",%lld,%d", ( long long )showAge, showAgeToPicture ? 1 : 0 );
'''),
('''			framePacing = renderSystem->GetFramePacing( paceRefreshes, paceRefreshesPerTic );
			framePacedLate = false;
''', '''			framePacing = renderSystem->GetFramePacing( paceRefreshes, paceRefreshesPerTic );
			showAgeToPicture = ( framePacing == FRAME_PACING_REFRESH );
			framePacedLate = false;
'''),
])
print("ok")
