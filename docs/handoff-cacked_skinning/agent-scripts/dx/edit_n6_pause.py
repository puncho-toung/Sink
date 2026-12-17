"""edit_n6_pause.py : the director's two additions of 13:55.
N-6: shader debug data no longer follows the C++ configuration ( compileshaders.cmake, shaders/CMakeLists.txt ); it has a
     CMake option and a folder of its own, and the game loads from it with r_shaderDebugBlobs ( RenderProgs_NVRHI.cpp ).
(b): com_pauseInBackground ( Common.cpp ): 0 = a game that loses the focus is neither paused nor slowed
     ( win_wndproc.cpp, sdl_events.cpp )."""
import io
N = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo"
def rd(p): return io.open(p, "r", encoding="latin-1", newline="").read()
def wr(p, s): io.open(p, "w", encoding="latin-1", newline="").write(s)
def sub(s, a, b, n=1):
    a = a.replace("\n", "\r\n"); b = b.replace("\n", "\r\n")
    assert s.count(a) == n, (s.count(a), a[:90])
    return s.replace(a, b)

# ---------------------------------------------------------------- compileshaders.cmake
p = N + r"\compileshaders.cmake"; s = rd(p)
s = sub(s, """# generates a build target that will compile shaders for a given config file
#
# usage: compile_shaders(TARGET <generated build target name>
#                        CONFIG <shader-config-file>
#                        [DXIL <dxil-output-path>]
#                        [DXBC <dxbc-output-path>]
#                        [SPIRV_DXC <spirv-output-path>])

function(compile_shaders)
    set(options "")
    set(oneValueArgs TARGET CONFIG FOLDER DXIL DXBC SPIRV_DXC CFLAGS SHADER_INCLUDE_DIR)
""", """# Shader debug data ( D3-Sink, N-6 ). It used to follow the C++ configuration: $<CONFIG:Debug> passed --embedPDB or --PDB to
# the shader compiler and every other configuration --stripReflection, while all of them write the one folder
# ( base/renderprogs2 ). ShaderMake compiles a shader again only when its source is newer than its blob, so the blobs of
# the configuration that was built first stayed: after a Debug build a Release exe ran on blobs up to seven times larger,
# and no later build put that right. Every configuration now builds the same stripped blobs.
# Debug data has a switch of its own: with SHADER_DEBUG_DATA ON, compile_shaders also builds each set it is given a
# *_DEBUG folder for, with the flags Debug used to pass, into that folder ( base/renderprogs2_debug/<api> for the game's
# shaders ), and the game loads a shader from there with +set r_shaderDebugBlobs 1 ( renderer/NVRHI/RenderProgs_NVRHI.cpp ).
option(SHADER_DEBUG_DATA "Also build the game's shaders with debug data into base/renderprogs2_debug ( loaded with +set r_shaderDebugBlobs 1 )" OFF)

# generates a build target that will compile shaders for a given config file
#
# usage: compile_shaders(TARGET <generated build target name>
#                        CONFIG <shader-config-file>
#                        [DXIL <dxil-output-path>]
#                        [DXBC <dxbc-output-path>]
#                        [SPIRV_DXC <spirv-output-path>]
#                        [DXIL_DEBUG <path>] [DXBC_DEBUG <path>] [SPIRV_DXC_DEBUG <path>])	the same set with debug data, built with SHADER_DEBUG_DATA ON only

function(compile_shaders)
    set(options "")
    set(oneValueArgs TARGET CONFIG FOLDER DXIL DXBC SPIRV_DXC DXIL_DEBUG DXBC_DEBUG SPIRV_DXC_DEBUG CFLAGS SHADER_INCLUDE_DIR)
""")
# DXIL
s = sub(s, """        if (NOT params_CFLAGS)
            set(CFLAGS $<IF:$<CONFIG:Debug>,--embedPDB,--stripReflection> --shaderModel=6_0 -O3 --WX --matrixRowMajor)
        else()
            set(CFLAGS ${params_CFLAGS})
        endif()

        add_custom_command(TARGET ${params_TARGET} PRE_BUILD
                          COMMAND ShaderMake
								   --config=${params_CONFIG}
                                   --out=${params_DXIL}
                                   --platform=DXIL
                                   --binaryBlob
                                   --outputExt=.bin
                                   -I ${SHADER_INCLUDE_DIR}
                                   -D ${DEPTH_CONVENTION_DEFINE}
                                   ${CFLAGS}
                                   --compiler=${DXC_PATH})
    endif()
""", """        # the same flags in every configuration ( N-6, above ); the debug set's are what Debug used to pass
        if (NOT params_CFLAGS)
            set(CFLAGS --stripReflection --shaderModel=6_0 -O3 --WX --matrixRowMajor)
            set(CFLAGS_DEBUG --embedPDB --shaderModel=6_0 -O3 --WX --matrixRowMajor)
        else()
            set(CFLAGS ${params_CFLAGS})
            set(CFLAGS_DEBUG --embedPDB ${params_CFLAGS})
        endif()

        add_custom_command(TARGET ${params_TARGET} PRE_BUILD
                          COMMAND ShaderMake
								   --config=${params_CONFIG}
                                   --out=${params_DXIL}
                                   --platform=DXIL
                                   --binaryBlob
                                   --outputExt=.bin
                                   -I ${SHADER_INCLUDE_DIR}
                                   -D ${DEPTH_CONVENTION_DEFINE}
                                   ${CFLAGS}
                                   --compiler=${DXC_PATH})

        if (SHADER_DEBUG_DATA AND params_DXIL_DEBUG)
            add_custom_command(TARGET ${params_TARGET} PRE_BUILD
                              COMMAND ShaderMake
                                       --config=${params_CONFIG}
                                       --out=${params_DXIL_DEBUG}
                                       --platform=DXIL
                                       --binaryBlob
                                       --outputExt=.bin
                                       -I ${SHADER_INCLUDE_DIR}
                                       -D ${DEPTH_CONVENTION_DEFINE}
                                       ${CFLAGS_DEBUG}
                                       --compiler=${DXC_PATH})
        endif()
    endif()
""")
# DXBC
s = sub(s, """        if (NOT params_CFLAGS)
            set(CFLAGS $<IF:$<CONFIG:Debug>,--PDB,--stripReflection> --shaderModel=6_0 -O3 --WX --matrixRowMajor)
        else()
            set(CFLAGS ${params_CFLAGS})
        endif()

        add_custom_command(TARGET ${params_TARGET} PRE_BUILD
                          COMMAND ShaderMake
								   --config=${params_CONFIG}
                                   --out=${params_DXBC}
                                   --platform=DXBC
                                   --binaryBlob
                                   --outputExt=.bin
                                   -I ${SHADER_INCLUDE_DIR}
                                   -D ${DEPTH_CONVENTION_DEFINE}
                                   ${CFLAGS}
                                   --compiler=${FXC_PATH})
    endif()
""", """        if (NOT params_CFLAGS)
            set(CFLAGS --stripReflection --shaderModel=6_0 -O3 --WX --matrixRowMajor)
            set(CFLAGS_DEBUG --PDB --shaderModel=6_0 -O3 --WX --matrixRowMajor)
        else()
            set(CFLAGS ${params_CFLAGS})
            set(CFLAGS_DEBUG --PDB ${params_CFLAGS})
        endif()

        add_custom_command(TARGET ${params_TARGET} PRE_BUILD
                          COMMAND ShaderMake
								   --config=${params_CONFIG}
                                   --out=${params_DXBC}
                                   --platform=DXBC
                                   --binaryBlob
                                   --outputExt=.bin
                                   -I ${SHADER_INCLUDE_DIR}
                                   -D ${DEPTH_CONVENTION_DEFINE}
                                   ${CFLAGS}
                                   --compiler=${FXC_PATH})

        if (SHADER_DEBUG_DATA AND params_DXBC_DEBUG)
            add_custom_command(TARGET ${params_TARGET} PRE_BUILD
                              COMMAND ShaderMake
                                       --config=${params_CONFIG}
                                       --out=${params_DXBC_DEBUG}
                                       --platform=DXBC
                                       --binaryBlob
                                       --outputExt=.bin
                                       -I ${SHADER_INCLUDE_DIR}
                                       -D ${DEPTH_CONVENTION_DEFINE}
                                       ${CFLAGS_DEBUG}
                                       --compiler=${FXC_PATH})
        endif()
    endif()
""")
# SPIR-V
s = sub(s, """        if (NOT params_CFLAGS)
			set(CFLAGS $<IF:$<CONFIG:Debug>,--PDB,> --vulkanVersion=1.2 --shaderModel=6_0 -O3 --WX --matrixRowMajor --tRegShift=0 --sRegShift=128 --bRegShift=256 --uRegShift=384)
        else()
            set(CFLAGS ${params_CFLAGS})
        endif()

        add_custom_command(TARGET ${params_TARGET} PRE_BUILD
                          COMMAND ShaderMake
                                   --config=${params_CONFIG}
                                   --out=${params_SPIRV_DXC}
                                   --platform=SPIRV
                                   --binaryBlob
                                   --outputExt=.bin
                                   --retryCount=20				# SRS - allow 20 retries to recover from any macOS/linux command shell failures during multi-threaded compilation
                                   -I ${SHADER_INCLUDE_DIR}
                                   -D SPIRV
                                   -D ${DEPTH_CONVENTION_DEFINE}
                                   ${CFLAGS}
                                   --compiler=${DXC_SPIRV_PATH})
    endif()
""", """        if (NOT params_CFLAGS)
			set(CFLAGS --vulkanVersion=1.2 --shaderModel=6_0 -O3 --WX --matrixRowMajor --tRegShift=0 --sRegShift=128 --bRegShift=256 --uRegShift=384)
			set(CFLAGS_DEBUG --PDB ${CFLAGS})
        else()
            set(CFLAGS ${params_CFLAGS})
            set(CFLAGS_DEBUG --PDB ${params_CFLAGS})
        endif()

        add_custom_command(TARGET ${params_TARGET} PRE_BUILD
                          COMMAND ShaderMake
                                   --config=${params_CONFIG}
                                   --out=${params_SPIRV_DXC}
                                   --platform=SPIRV
                                   --binaryBlob
                                   --outputExt=.bin
                                   --retryCount=20				# SRS - allow 20 retries to recover from any macOS/linux command shell failures during multi-threaded compilation
                                   -I ${SHADER_INCLUDE_DIR}
                                   -D SPIRV
                                   -D ${DEPTH_CONVENTION_DEFINE}
                                   ${CFLAGS}
                                   --compiler=${DXC_SPIRV_PATH})

        if (SHADER_DEBUG_DATA AND params_SPIRV_DXC_DEBUG)
            add_custom_command(TARGET ${params_TARGET} PRE_BUILD
                              COMMAND ShaderMake
                                       --config=${params_CONFIG}
                                       --out=${params_SPIRV_DXC_DEBUG}
                                       --platform=SPIRV
                                       --binaryBlob
                                       --outputExt=.bin
                                       --retryCount=20
                                       -I ${SHADER_INCLUDE_DIR}
                                       -D SPIRV
                                       -D ${DEPTH_CONVENTION_DEFINE}
                                       ${CFLAGS_DEBUG}
                                       --compiler=${DXC_SPIRV_PATH})
        endif()
    endif()
""")
# compile_shaders_all_platforms: an optional base for the debug set
s = sub(s, """function(compile_shaders_all_platforms)
    set(options "")
    set(oneValueArgs TARGET CONFIG FOLDER OUTPUT_BASE CFLAGS)
""", """function(compile_shaders_all_platforms)
    set(options "")
    # OUTPUT_BASE_DEBUG: where the same set with debug data goes when SHADER_DEBUG_DATA is ON ( N-6 ); without it none is built
    set(oneValueArgs TARGET CONFIG FOLDER OUTPUT_BASE OUTPUT_BASE_DEBUG CFLAGS)
""")
s = sub(s, """    compile_shaders(TARGET ${params_TARGET}
                    CONFIG ${params_CONFIG}
                    FOLDER ${params_FOLDER}
                    CFLAGS ${params_CFLAGS}
                    DXBC ${params_OUTPUT_BASE}/dxbc${DEPTH_CONVENTION_SUFFIX}
                    DXIL ${params_OUTPUT_BASE}/dxil${DEPTH_CONVENTION_SUFFIX}
                    SPIRV_DXC ${params_OUTPUT_BASE}/spirv${DEPTH_CONVENTION_SUFFIX}
                    SOURCES ${params_SOURCES})
""", """    if (params_OUTPUT_BASE_DEBUG)
        set(DEBUG_SETS DXBC_DEBUG ${params_OUTPUT_BASE_DEBUG}/dxbc${DEPTH_CONVENTION_SUFFIX}
                       DXIL_DEBUG ${params_OUTPUT_BASE_DEBUG}/dxil${DEPTH_CONVENTION_SUFFIX}
                       SPIRV_DXC_DEBUG ${params_OUTPUT_BASE_DEBUG}/spirv${DEPTH_CONVENTION_SUFFIX})
    else()
        set(DEBUG_SETS "")
    endif()

    compile_shaders(TARGET ${params_TARGET}
                    CONFIG ${params_CONFIG}
                    FOLDER ${params_FOLDER}
                    CFLAGS ${params_CFLAGS}
                    DXBC ${params_OUTPUT_BASE}/dxbc${DEPTH_CONVENTION_SUFFIX}
                    DXIL ${params_OUTPUT_BASE}/dxil${DEPTH_CONVENTION_SUFFIX}
                    SPIRV_DXC ${params_OUTPUT_BASE}/spirv${DEPTH_CONVENTION_SUFFIX}
                    ${DEBUG_SETS}
                    SOURCES ${params_SOURCES})
""")
wr(p, s)

# ---------------------------------------------------------------- shaders/CMakeLists.txt
p = N + r"\shaders\CMakeLists.txt"; s = rd(p)
s = sub(s, """    compile_shaders_all_platforms(
        TARGET Shaders
        CONFIG ${CMAKE_CURRENT_SOURCE_DIR}/shaders.cfg
        OUTPUT_BASE ${CMAKE_CURRENT_SOURCE_DIR}/../../content/renderprogs2
        SHADER_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${shaders}
    )
else()
    compile_shaders_all_platforms(
        TARGET Shaders
        CONFIG ${CMAKE_CURRENT_SOURCE_DIR}/shaders.cfg
        OUTPUT_BASE ${CMAKE_CURRENT_SOURCE_DIR}/../../base/renderprogs2 # This path scheme is a bit odd.
        SHADER_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${shaders}
    )
endif()
""", """    compile_shaders_all_platforms(
        TARGET Shaders
        CONFIG ${CMAKE_CURRENT_SOURCE_DIR}/shaders.cfg
        OUTPUT_BASE ${CMAKE_CURRENT_SOURCE_DIR}/../../content/renderprogs2
        OUTPUT_BASE_DEBUG ${CMAKE_CURRENT_SOURCE_DIR}/../../content/renderprogs2_debug	# N-6: built with SHADER_DEBUG_DATA ON only
        SHADER_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${shaders}
    )
else()
    compile_shaders_all_platforms(
        TARGET Shaders
        CONFIG ${CMAKE_CURRENT_SOURCE_DIR}/shaders.cfg
        OUTPUT_BASE ${CMAKE_CURRENT_SOURCE_DIR}/../../base/renderprogs2 # This path scheme is a bit odd.
        OUTPUT_BASE_DEBUG ${CMAKE_CURRENT_SOURCE_DIR}/../../base/renderprogs2_debug	# N-6: built with SHADER_DEBUG_DATA ON only
        SHADER_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${shaders}
    )
endif()
""")
s = sub(s, """    SPIRV_DXC ${BAKE_OUTPUT_BASE}/spirv${BAKE_DEPTH_SUFFIX}
    SHADER_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}
    SOURCES ${bakeshaders} ${CMAKE_CURRENT_SOURCE_DIR}/bake.cfg
)
""", """    SPIRV_DXC ${BAKE_OUTPUT_BASE}/spirv${BAKE_DEPTH_SUFFIX}
    SPIRV_DXC_DEBUG ${BAKE_OUTPUT_BASE}_debug/spirv${BAKE_DEPTH_SUFFIX}	# N-6: the game loads these by the same names
    SHADER_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}
    SOURCES ${bakeshaders} ${CMAKE_CURRENT_SOURCE_DIR}/bake.cfg
)
""")
s = sub(s, """    SPIRV_DXC ${BAKE_OUTPUT_BASE}/spirv${BAKE_DEPTH_SUFFIX}
    SHADER_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}
    SOURCES ${rtshaders} ${CMAKE_CURRENT_SOURCE_DIR}/rt.cfg
)
""", """    SPIRV_DXC ${BAKE_OUTPUT_BASE}/spirv${BAKE_DEPTH_SUFFIX}
    SPIRV_DXC_DEBUG ${BAKE_OUTPUT_BASE}_debug/spirv${BAKE_DEPTH_SUFFIX}	# N-6
    SHADER_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}
    SOURCES ${rtshaders} ${CMAKE_CURRENT_SOURCE_DIR}/rt.cfg
)
""")
wr(p, s)

# ---------------------------------------------------------------- RenderProgs_NVRHI.cpp
p = N + r"\renderer\NVRHI\RenderProgs_NVRHI.cpp"; s = rd(p)
s = sub(s, """/*
================================================================================================
R_ShaderBlobName

the file of a shader's blob for this build and API; empty for an API that has none
================================================================================================
*/
static idStr R_ShaderBlobName( const char* name, const char* stage )
{
	idStr adjustedName = name;
	adjustedName.StripFileExtension();
#if ID_REVERSED_Z
	// the reversed-Z blobs have their own directories ( compileshaders.cmake ), so a reversed build
	// given forward blobs stops at GetBytecode's missing-file FatalError instead of rendering wrong
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::D3D12 )
	{
		return idStr( "renderprogs2/dxil_rz/" ) + adjustedName + "." + stage + ".bin";
	}
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		return idStr( "renderprogs2/spirv_rz/" ) + adjustedName + "." + stage + ".bin";
	}
#else
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::D3D12 )
	{
		return idStr( "renderprogs2/dxil/" ) + adjustedName + "." + stage + ".bin";
	}
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		return idStr( "renderprogs2/spirv/" ) + adjustedName + "." + stage + ".bin";
	}
#endif
	return idStr();
}
""", """// N-6: the blobs with debug data ( a graphics debugger shows the HLSL with them ) are a set of their own, built with the
// CMake option SHADER_DEBUG_DATA into base/renderprogs2_debug ( compileshaders.cmake ): the blobs in renderprogs2 are the
// same in every C++ configuration. Read where a shader's file is named, at start and at every later load, so it is set on
// the command line and stays
idCVar r_shaderDebugBlobs( "r_shaderDebugBlobs", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_INIT | CVAR_NEW, "1 = load each shader from base/renderprogs2_debug ( built with the CMake option SHADER_DEBUG_DATA: the same code with debug data, for a graphics debugger ) where its file is there; a shader without one is loaded from renderprogs2 as always" );

/*
================================================================================================
R_ShaderBlobName

the file of a shader's blob for this build and API; empty for an API that has none
================================================================================================
*/
static idStr R_ShaderBlobName( const char* name, const char* stage )
{
	idStr adjustedName = name;
	adjustedName.StripFileExtension();
	const char* apiFolder = NULL;
#if ID_REVERSED_Z
	// the reversed-Z blobs have their own directories ( compileshaders.cmake ), so a reversed build
	// given forward blobs stops at GetBytecode's missing-file FatalError instead of rendering wrong
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::D3D12 )
	{
		apiFolder = "dxil_rz";
	}
	else if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		apiFolder = "spirv_rz";
	}
#else
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::D3D12 )
	{
		apiFolder = "dxil";
	}
	else if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		apiFolder = "spirv";
	}
#endif
	if( apiFolder == NULL )
	{
		return idStr();
	}
	const idStr file = idStr( apiFolder ) + "/" + adjustedName + "." + stage + ".bin";
	if( r_shaderDebugBlobs.GetBool() )
	{
		// N-6: the same file of the set with debug data, where it was built
		const idStr debugFile = idStr( "renderprogs2_debug/" ) + file;
		if( fileSystem->ReadFile( debugFile.c_str(), NULL, NULL ) > 0 )
		{
			return debugFile;
		}
		static bool told = false;
		if( !told )
		{
			told = true;
			common->Warning( "r_shaderDebugBlobs: no %s ( the set with debug data is built with the CMake option SHADER_DEBUG_DATA ); this shader and any other without one are loaded from renderprogs2", debugFile.c_str() );
		}
	}
	return idStr( "renderprogs2/" ) + file;
}
""")
wr(p, s)

# ---------------------------------------------------------------- Common.cpp
p = N + r"\framework\Common.cpp"; s = rd(p)
s = sub(s, """idCVar com_activeApp( "com_activeApp", "1", CVAR_BOOL | CVAR_SYSTEM | CVAR_NOCHEAT, "this is set to 0 if running in background" );
""", """idCVar com_activeApp( "com_activeApp", "1", CVAR_BOOL | CVAR_SYSTEM | CVAR_NOCHEAT, "this is set to 0 if running in background" );
// One definition for the window code of every platform ( sys/win32/win_wndproc.cpp, sys/sdl/sdl_events.cpp ). A game whose window
// loses the focus is paused ( com_pause 1 ) and its loop slowed to the background's 15 Hz ( com_activeApp 0 ): right for a
// player, wrong for a test rig that runs games side by side, where every game that starts takes the focus from the others
// and a cfg's frame waits then run on over a game that stands still. With 0 the loss of the focus is not passed on
idCVar com_pauseInBackground( "com_pauseInBackground", "1", CVAR_BOOL | CVAR_SYSTEM | CVAR_NOCHEAT, "1 = a game whose window loses the focus is paused and runs its loop at the background's 15 Hz until the focus is back ( com_pause and com_activeApp follow the window ), 0 = it runs on as if it had the focus ( its sound and its mouse still follow the window ): for test rigs that run several games side by side" );
""")
wr(p, s)

# ---------------------------------------------------------------- win_wndproc.cpp
p = N + r"\sys\win32\win_wndproc.cpp"; s = rd(p)
s = sub(s, """extern idCVar r_windowX;
extern idCVar r_windowY;
""", """extern idCVar com_pauseInBackground;		// framework/Common.cpp
extern idCVar r_windowX;
extern idCVar r_windowY;
""")
s = sub(s, """			// DG: set com_pause so game pauses when focus is lost
			// and continues when focus is regained
			cvarSystem->SetCVarBool( "com_pause", !win32.activeApp );
			cvarSystem->SetCVarBool( "com_activeApp", win32.activeApp );
			// DG end
""", """			// DG: set com_pause so game pauses when focus is lost
			// and continues when focus is regained
			// With com_pauseInBackground 0 the loss of the focus is not passed on: the game is neither paused nor slowed to
			// the background's 15 Hz and runs on as it did ( a test rig's games side by side ). Getting the focus is as it
			// was, and the sound's mute above and the mouse follow the window in either case
			if( win32.activeApp || com_pauseInBackground.GetBool() )
			{
				cvarSystem->SetCVarBool( "com_pause", !win32.activeApp );
				cvarSystem->SetCVarBool( "com_activeApp", win32.activeApp );
			}
			// DG end
""")
wr(p, s)

# ---------------------------------------------------------------- sdl_events.cpp ( not compiled on Windows )
p = N + r"\sys\sdl\sdl_events.cpp"; s = rd(p)
s = sub(s, """extern idCVar r_windowX;
extern idCVar r_windowY;
""", """extern idCVar com_pauseInBackground;		// framework/Common.cpp
extern idCVar r_windowX;
extern idCVar r_windowY;
""")
s = sub(s, """					case SDL_WINDOWEVENT_FOCUS_LOST:
						// DG: pause the game when focus is lost, that also un-grabs the input
						cvarSystem->SetCVarBool( "com_pause", true );
						cvarSystem->SetCVarBool( "com_activeApp", false );
						// DG end
						break;
""", """					case SDL_WINDOWEVENT_FOCUS_LOST:
						// DG: pause the game when focus is lost, that also un-grabs the input
						// With com_pauseInBackground 0 the loss of the focus is not passed on ( as in sys/win32/win_wndproc.cpp ):
						// the game is neither paused nor slowed to the background's 15 Hz
						if( com_pauseInBackground.GetBool() )
						{
							cvarSystem->SetCVarBool( "com_pause", true );
							cvarSystem->SetCVarBool( "com_activeApp", false );
						}
						// DG end
						break;
""")
wr(p, s)
print("ok")
